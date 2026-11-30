"""Build the FLEURS sets under bench/data from the FLEURS test split (google/fleurs, CC-BY-4.0).

Selection: utterances with 4 s <= duration <= 20 s, sorted by FLEURS id, then
N evenly spaced picks (so speakers and topics are spread). Reference = raw_transcription
(casing and punctuation kept). Output: 16 kHz mono PCM_16 WAV + same-named UTF-8 .txt (one line).

  standard  en/ and de/ (40 picks each) and switch/ (20 EN+DE concatenations with 1.0 s of
            silence): small sets for comparing models quickly.
  large     en-large/ and de-large/ (--large N picks each, default 300). The standard sets
            hold about 900 reference words each, so one word is 0.1 point of WER; the
            large sets are for deciding whether a change to the engine is an improvement.

Usage
  python bench/build_fleurs.py --fetch                 # download the two parquet files (1.1 GB)
  python bench/build_fleurs.py [--sets standard,large] [--large 300]

The parquet files live in bench/data/.raw and can be deleted once the sets are built.
Needs numpy, pyarrow and soundfile.
"""
import argparse, io, json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "data").replace("\\", "/")
RAW = ROOT + "/.raw"
SR = 16000
N_STANDARD = 40
N_SWITCH = 20
URL = "https://huggingface.co/datasets/google/fleurs/resolve/refs%2Fconvert%2Fparquet/{config}/test/0000.parquet"
# lang -> (file in bench/data/.raw, FLEURS config, bytes, SHA-256)
PARQUET = {
    "en": ("fleurs_en_us_test.parquet", "en_us", 401722686,
           "6428a4d04d3aac29e16b45e039bb1470a8bd7aa334cf92f7984c9c520d1f234d"),
    "de": ("fleurs_de_de_test.parquet", "de_de", 726207372,
           "3b40c214cabd603f1ddbf3da0499f7780975d6c56b75240f07a8990dbb7a6c07"),
}


def fetch_parquet():
    sys.path.insert(0, HERE)
    import fetch  # noqa: E402
    ok = True
    for lang, (name, config, size, sha) in PARQUET.items():
        res = fetch.fetch(f"{RAW}/{name}", URL.format(config=config), size, sha)
        print(json.dumps(res))
        ok = ok and not res.get("error") and res.get("sha256_verified", False)
    if not ok:
        sys.exit("download failed or the file on the server changed (size or SHA-256 differs)")


def candidates(lang):
    """Every 4-20 s utterance of the test split with a transcription, sorted by FLEURS id."""
    import pyarrow.parquet as pq
    path = f"{RAW}/{PARQUET[lang][0]}"
    if not os.path.exists(path):
        sys.exit(f"{path} is missing: run  python bench/build_fleurs.py --fetch")
    pf = pq.ParquetFile(path)
    cands = []
    for batch in pf.iter_batches(batch_size=64, columns=["id", "num_samples", "raw_transcription", "audio"]):
        for r in batch.to_pylist():
            dur = r["num_samples"] / SR
            if 4.0 <= dur <= 20.0 and r["raw_transcription"]:
                cands.append(r)
    cands.sort(key=lambda r: r["id"])
    return cands


def pick(cands, n, lang):
    import numpy as np
    idx = np.linspace(0, len(cands) - 1, min(n, len(cands))).round().astype(int)
    picks, seen = [], set()
    for i in idx:
        if int(i) in seen:
            continue
        seen.add(int(i))
        picks.append(cands[int(i)])
    print(lang, "candidates in 4-20 s:", len(cands), "picked:", len(picks), file=sys.stderr)
    return picks


def to_pcm16_mono16k(audio_bytes):
    import soundfile as sf
    data, sr = sf.read(io.BytesIO(audio_bytes), dtype="float32", always_2d=True)
    data = data.mean(axis=1)
    if sr != SR:
        # FLEURS is already 16 kHz; refuse silently-wrong resampling.
        raise RuntimeError(f"unexpected sample rate {sr}")
    return data


def write_set(picks, outdir, prefix):
    import soundfile as sf
    os.makedirs(outdir, exist_ok=True)
    manifest = []
    used = {}
    for r in picks:
        audio = to_pcm16_mono16k(r["audio"]["bytes"])
        # A FLEURS id is a sentence; several speakers read the same one.
        name = f"{prefix}-{r['id']:05d}"
        used[name] = used.get(name, 0) + 1
        if used[name] > 1:
            name += f"-{used[name]}"
        sf.write(os.path.join(outdir, name + ".wav"), audio, SR, subtype="PCM_16")
        text = " ".join(r["raw_transcription"].split())
        with open(os.path.join(outdir, name + ".txt"), "w", encoding="utf-8", newline="\n") as f:
            f.write(text + "\n")
        manifest.append({"name": name, "fleurs_id": r["id"], "seconds": round(len(audio) / SR, 3), "text": text})
    return manifest


def write_switch(m_en, m_de):
    """Pair the i-th EN pick with the i-th DE pick, alternating the order, 1.0 s of silence between."""
    import numpy as np
    import soundfile as sf
    os.makedirs(ROOT + "/switch", exist_ok=True)
    silence = np.zeros(SR, dtype=np.float32)
    sw = []
    for i in range(N_SWITCH):
        e_name, d_name = m_en[i]["name"], m_de[i]["name"]
        e_wav, _ = sf.read(f"{ROOT}/en/{e_name}.wav", dtype="float32")
        d_wav, _ = sf.read(f"{ROOT}/de/{d_name}.wav", dtype="float32")
        e_txt, d_txt = m_en[i]["text"], m_de[i]["text"]
        if i % 2 == 0:
            parts, langs, txt = [e_wav, silence, d_wav], "en,de", f"{e_txt} {d_txt}"
        else:
            parts, langs, txt = [d_wav, silence, e_wav], "de,en", f"{d_txt} {e_txt}"
        name = f"switch-{i:02d}"
        sf.write(f"{ROOT}/switch/{name}.wav", np.concatenate(parts), SR, subtype="PCM_16")
        with open(f"{ROOT}/switch/{name}.txt", "w", encoding="utf-8", newline="\n") as f:
            f.write(txt + "\n")
        with open(f"{ROOT}/switch/{name}.langs", "w", encoding="utf-8", newline="\n") as f:
            f.write(langs + "\n")
        sw.append({"name": name, "langs": langs, "sources": [e_name, d_name], "text": txt,
                   "seconds": round(sum(len(p) for p in parts) / SR, 3)})
    return sw


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fetch", action="store_true", help="download the parquet files into bench/data/.raw and exit")
    ap.add_argument("--sets", default="standard,large", help="comma list of: standard, large")
    ap.add_argument("--large", type=int, default=300, help="utterances per language in the large sets")
    a = ap.parse_args()
    if a.fetch:
        fetch_parquet()
        return
    sets = {s.strip() for s in a.sets.split(",") if s.strip()}
    unknown = sets - {"standard", "large"}
    if unknown:
        ap.error(f"unknown set(s): {', '.join(sorted(unknown))}")

    manifest_path = ROOT + "/manifest_fleurs.json"
    manifest = {}
    if os.path.exists(manifest_path):
        with open(manifest_path, encoding="utf-8") as f:
            manifest = json.load(f)

    cands = {lang: candidates(lang) for lang in ("en", "de")}
    if "standard" in sets:
        for lang in ("en", "de"):
            manifest[lang] = write_set(pick(cands[lang], N_STANDARD, lang), f"{ROOT}/{lang}", f"fleurs-{lang}")
        manifest["switch"] = write_switch(manifest["en"], manifest["de"])
    if "large" in sets:
        for lang in ("en", "de"):
            manifest[f"{lang}-large"] = write_set(pick(cands[lang], a.large, lang), f"{ROOT}/{lang}-large",
                                                  f"fleurs-{lang}")
    with open(manifest_path, "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=1)
    for label, m in manifest.items():
        words = sum(len(x["text"].split()) for x in m)
        print(label, len(m), "files,", round(sum(x["seconds"] for x in m) / 60, 2), "min,", words, "words")


if __name__ == "__main__":
    main()
