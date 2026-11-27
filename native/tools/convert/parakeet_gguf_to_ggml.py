"""Convert a Parakeet TDT GGUF file (another ggml runtime's format) into the
ggml format of whisper.cpp's Parakeet code (the one native/ loads).

The tensor mapping is not written by hand: it is derived by VALUE from a pair
of files holding the same model in both formats (our ggml-parakeet-tdt-0.6b-v3
f16 .bin and the GGUF of the same v3 weights). Every tensor of our file must
match exactly one GGUF tensor whose values, after a reshape, an axis
permutation or an LSTM gate reorder, are bit-identical; otherwise the script
stops and lists what did not match. The derived mapping is then applied to
another GGUF of the same architecture (e.g. Moondream's parakeet-ultra), and
everything that is not a weight (hyperparameters, mel filterbank, window, TDT
durations, vocabulary) is copied from the template file after checking that
the two GGUFs agree on tokenizer and frontend metadata. GGUF tensors that are
not mapped (Ultra's voice-activity head "vad.*") are reported and dropped.

  python parakeet_gguf_to_ggml.py map      TEMPLATE.bin TEMPLATE.gguf MAPPING.json
  python parakeet_gguf_to_ggml.py convert  TEMPLATE.bin TEMPLATE.gguf SOURCE.gguf MAPPING.json OUT.bin [--f32]
  python parakeet_gguf_to_ggml.py compare  A.bin B.bin

Needs numpy and gguf (.tools/venv-ort has both).
"""
import hashlib
import itertools
import json
import struct
import sys

import numpy as np
import gguf

N_HPARAMS = 15  # ints after the magic (see whisper.cpp models/convert-parakeet-to-ggml.py)
GGML_TYPES = {0: np.float32, 1: np.float16}

# GGUF metadata that must agree between the template GGUF and the source GGUF
# (else the template's tokenizer/frontend would not fit the source weights).
# Training bookkeeping the runtime loads but never reads (BatchNorm's
# num_batches_tracked counter: parakeet.cpp creates the tensor and uses it
# nowhere). The GGUF files do not carry it; the template's bytes are kept.
TEMPLATE_ONLY_SUFFIXES = (".num_batches_tracked",)

MUST_MATCH = [
    "tokenizer.ggml.tokens", "tokenizer.ggml.blank_token_id", "stt.parakeet.encoder.n_layers",
    "stt.parakeet.encoder.d_model", "stt.parakeet.encoder.n_heads", "stt.parakeet.encoder.d_ff",
    "stt.parakeet.encoder.conv_kernel", "stt.parakeet.encoder.subsampling_factor",
    "stt.parakeet.encoder.subsampling_channels", "stt.parakeet.predictor.hidden",
    "stt.parakeet.predictor.n_layers", "stt.parakeet.predictor.vocab", "stt.parakeet.joint.hidden",
    "stt.parakeet.joint.num_extra_outputs", "stt.parakeet.tdt.durations", "stt.parakeet.tdt.max_symbols",
    "stt.frontend.type", "stt.frontend.num_mels", "stt.frontend.sample_rate", "stt.frontend.n_fft",
    "stt.frontend.win_length", "stt.frontend.hop_length", "stt.frontend.window", "stt.frontend.normalize",
    "stt.frontend.pre_emphasis", "stt.frontend.f_min", "stt.frontend.f_max",
]


def read_ggml(path):
    """Returns (preamble_bytes, tensors); tensors: list of dicts with name,
    shape (numpy order), ftype, header bytes, data offset."""
    with open(path, "rb") as f:
        buf = f.read()
    off = 0

    def take(fmt):
        nonlocal off
        v = struct.unpack_from(fmt, buf, off)
        off += struct.calcsize(fmt)
        return v

    (magic,) = take("<I")
    if magic != 0x67676D6C:
        raise SystemExit(f"{path}: not a ggml file")
    hp = take(f"<{N_HPARAMS}i")
    n_vocab, n_mels_hp, n_tdt = hp[0], hp[5], hp[13]
    n_mel, n_fb = take("<ii")
    off += 4 * n_mel * n_fb
    (n_window,) = take("<i")
    off += 4 * n_window
    off += 4 * n_tdt
    (n_tokens,) = take("<i")
    for _ in range(n_tokens):
        (ln,) = take("<i")
        off += ln
    preamble = buf[:off]
    tensors = []
    while off < len(buf):
        start = off
        n_dims, name_len, ftype = take("<iii")
        ne = take(f"<{n_dims}i")
        name = buf[off:off + name_len].decode("utf-8")
        off += name_len
        shape = tuple(reversed(ne))
        if ftype not in GGML_TYPES:
            raise SystemExit(f"{path}: tensor {name} has type {ftype} (only f32/f16 templates supported)")
        nbytes = int(np.prod(shape)) * np.dtype(GGML_TYPES[ftype]).itemsize
        tensors.append({"name": name, "shape": shape, "ftype": ftype, "header": buf[start:off], "offset": off,
                        "nbytes": nbytes})
        off += nbytes
    return {"buf": buf, "preamble": preamble, "hparams": hp, "n_vocab": n_vocab, "n_mels": n_mels_hp,
            "tensors": tensors}


def ggml_array(g, t):
    return np.frombuffer(g["buf"], dtype=GGML_TYPES[t["ftype"]], count=int(np.prod(t["shape"])),
                         offset=t["offset"]).reshape(t["shape"])


def field_bytes(reader, key):
    f = reader.fields.get(key)
    if f is None:
        return None
    return b"".join(bytes(f.parts[i]) for i in f.data)


def sorted_hash(a):
    flat = np.sort(np.ascontiguousarray(a, dtype=np.float32).ravel())
    return hashlib.sha1(flat.tobytes()).hexdigest()


def name_score(a, b):
    import re
    ta = set(re.split(r"[^0-9A-Za-z]+", a))
    tb = set(re.split(r"[^0-9A-Za-z]+", b))
    return len(ta & tb) + 3 * len({x for x in ta & tb if x.isdigit()})


def gate_perms():
    return list(itertools.permutations(range(4)))


def apply_transform(src, tr, shape):
    """src: GGUF numpy array; tr: transform dict; shape: target numpy shape."""
    a = np.asarray(src)
    if tr["kind"] == "reshape":
        return a.reshape(shape)
    if tr["kind"] == "transpose":
        return a.transpose(tr["axes"]).reshape(shape)
    if tr["kind"] == "gates":
        b = a.transpose(tr["axes"]).reshape(shape) if tr.get("axes") else a.reshape(shape)
        h = shape[0] // 4
        parts = [b[i * h:(i + 1) * h] for i in range(4)]
        return np.concatenate([parts[i] for i in tr["order"]], axis=0)
    raise ValueError(tr)


def find_transform(src, dst):
    """Exact (bit-level, compared in the destination dtype) layout transform."""
    shape = dst.shape
    cands = [{"kind": "reshape"}]
    for axes in itertools.permutations(range(np.asarray(src).ndim)):
        if list(axes) != sorted(axes):
            cands.append({"kind": "transpose", "axes": list(axes)})
    if len(shape) >= 1 and shape[0] % 4 == 0:
        for order in gate_perms():
            if list(order) != [0, 1, 2, 3]:
                cands.append({"kind": "gates", "order": list(order)})
                for axes in itertools.permutations(range(np.asarray(src).ndim)):
                    if list(axes) != sorted(axes):
                        cands.append({"kind": "gates", "order": list(order), "axes": list(axes)})
    for tr in cands:
        try:
            v = apply_transform(src, tr, shape)
        except ValueError:
            continue
        if np.array_equal(v.astype(dst.dtype), dst):
            return tr
    return None


def cmd_map(template_bin, template_gguf, out_json):
    g = read_ggml(template_bin)
    r = gguf.GGUFReader(template_gguf)
    by_hash = {}
    for t in r.tensors:
        by_hash.setdefault(sorted_hash(t.data), []).append(t)
    used, mapping, problems, ambiguous = set(), [], [], []
    template_only = []
    for t in g["tensors"]:
        if t["name"].endswith(TEMPLATE_ONLY_SUFFIXES):
            template_only.append(t["name"])
            continue
        dst = ggml_array(g, t)
        cands = by_hash.get(sorted_hash(dst), [])
        # f16 template vs f32 source (or the reverse): compare after casting.
        if not cands:
            for gt in r.tensors:
                if gt.name in used or int(np.prod(gt.data.shape)) != dst.size:
                    continue
                if sorted_hash(np.asarray(gt.data).astype(dst.dtype)) == sorted_hash(dst):
                    cands.append(gt)
        found = None
        free = [c for c in cands if c.name not in used]
        if len(free) > 1:
            # Several GGUF tensors hold these exact values (e.g. identical
            # norms): prefer the one whose name shares the most tokens (layer
            # index, "linear1", ...), and record it so `convert` can check
            # the candidates are also identical in the source file.
            free.sort(key=lambda c: -name_score(t["name"], c.name))
            ambiguous.append({"ggml": t["name"], "candidates": [c.name for c in free]})
        for gt in free:
            tr = find_transform(gt.data, dst)
            if tr is not None:
                found = (gt, tr)
                break
        if not found:
            problems.append(f"{t['name']} {t['shape']} ftype {t['ftype']}: no exact match "
                            f"({len(cands)} value candidate(s): {[c.name for c in cands]})")
            continue
        used.add(found[0].name)
        mapping.append({"ggml": t["name"], "gguf": found[0].name, "transform": found[1],
                        "gguf_type": found[0].tensor_type.name, "ggml_ftype": t["ftype"]})
    unmapped = [t.name for t in r.tensors if t.name not in used]
    if problems:
        print("MAPPING NOT EXACT:")
        for p in problems:
            print("  " + p)
        raise SystemExit(1)
    with open(out_json, "w", encoding="utf-8") as f:
        json.dump({"template_bin": template_bin, "template_gguf": template_gguf, "tensors": mapping,
                   "unmapped_gguf": unmapped, "ambiguous": ambiguous, "template_only": template_only}, f,
                  indent=1)
    kinds = {}
    for m in mapping:
        kinds[m["transform"]["kind"]] = kinds.get(m["transform"]["kind"], 0) + 1
    print(f"mapped {len(mapping)} tensors exactly ({kinds}); value-ambiguous: {len(ambiguous)}; "
          f"kept from template (unused by the runtime): {len(template_only)}; unmapped GGUF tensors: {unmapped}")


def tensor_header(t, ftype):
    n_dims = len(t["shape"])
    name = t["name"].encode("utf-8")
    return struct.pack("<iii", n_dims, len(name), ftype) + struct.pack(f"<{n_dims}i", *reversed(t["shape"])) + name


def cmd_convert(template_bin, template_gguf, source_gguf, map_json, out_bin, f32=False):
    """f32: every tensor as f32 (exact for f16 sources). Input for k-quants:
    whisper.cpp's parakeet-quantize keeps tensors it cannot k-quantise (rows
    of 640) in the input type, and the loader expects those as f32."""
    g = read_ggml(template_bin)
    rt = gguf.GGUFReader(template_gguf)
    rs = gguf.GGUFReader(source_gguf)
    bad = [k for k in MUST_MATCH if field_bytes(rt, k) != field_bytes(rs, k)]
    if bad:
        raise SystemExit(f"source GGUF disagrees with the template on: {bad}")
    with open(map_json, encoding="utf-8") as f:
        mp = json.load(f)
    src = {t.name: t for t in rs.tensors}
    by_ggml = {m["ggml"]: m for m in mp["tensors"]}
    # A value-ambiguous choice in the template is only safe if the candidates
    # are identical in the source as well.
    for amb in mp.get("ambiguous", []):
        first = np.asarray(src[amb["candidates"][0]].data)
        for c in amb["candidates"][1:]:
            other = np.asarray(src[c].data)
            if first.shape != other.shape or not np.array_equal(first, other):
                raise SystemExit(f"{amb['ggml']}: template candidates {amb['candidates']} differ in the source; "
                                 "the mapping is not determined by values")
    dropped = [n for n in src if n not in {m["gguf"] for m in mp["tensors"]}]
    preamble = bytearray(g["preamble"])
    if f32:
        struct.pack_into("<i", preamble, 4 + 6 * 4, 0)  # hparams ftype: f32
    with open(out_bin, "wb") as out:
        out.write(bytes(preamble))
        for t in g["tensors"]:
            if t["name"] in mp.get("template_only", []):
                if f32 and t["ftype"] != 0:
                    out.write(tensor_header(t, 0))
                    out.write(ggml_array(g, t).astype(np.float32).tobytes())
                else:
                    out.write(t["header"])
                    out.write(g["buf"][t["offset"]:t["offset"] + t["nbytes"]])
                continue
            m = by_ggml[t["name"]]
            st = src[m["gguf"]]
            if st.tensor_type.name != m["gguf_type"]:
                raise SystemExit(f"{m['gguf']}: type {st.tensor_type.name}, mapping expects {m['gguf_type']}")
            ftype = 0 if f32 else t["ftype"]
            v = apply_transform(st.data, m["transform"], t["shape"]).astype(GGML_TYPES[ftype])
            out.write(tensor_header(t, ftype) if ftype != t["ftype"] else t["header"])
            out.write(np.ascontiguousarray(v).tobytes())
    print(f"wrote {out_bin}: {len(g['tensors'])} tensors; dropped source tensors: {dropped}")


def cmd_compare(a_bin, b_bin):
    a, b = read_ggml(a_bin), read_ggml(b_bin)
    if a["preamble"] != b["preamble"]:
        print("preamble differs")
    diff = 0
    for ta, tb in zip(a["tensors"], b["tensors"]):
        if ta["header"] != tb["header"] or ggml_array(a, ta).tobytes() != ggml_array(b, tb).tobytes():
            diff += 1
            if diff <= 10:
                x, y = ggml_array(a, ta).astype(np.float32), ggml_array(b, tb).astype(np.float32)
                print(f"differs: {ta['name']} max abs diff {float(np.max(np.abs(x - y))) if x.shape == y.shape else 'shape'}")
    same = a["buf"] == b["buf"]
    print(f"{len(a['tensors'])} vs {len(b['tensors'])} tensors, {diff} differ; files byte-identical: {same}")
    return 0 if same else 1


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    cmd, args = sys.argv[1], sys.argv[2:]
    if cmd == "map" and len(args) == 3:
        cmd_map(*args)
    elif cmd == "convert" and len(args) in (5, 6) and (len(args) == 5 or args[5] == "--f32"):
        cmd_convert(*args[:5], f32=len(args) == 6)
    elif cmd == "compare" and len(args) == 2:
        raise SystemExit(cmd_compare(*args))
    else:
        raise SystemExit(__doc__)
