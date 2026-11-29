"""Build bench/data/en and bench/data/de from FLEURS test parquet (google/fleurs, CC-BY-4.0).

Selection: utterances with 4 s <= duration <= 20 s, sorted by FLEURS id, then
N evenly spaced picks (so speakers/topics are spread). Reference = raw_transcription.
Output: 16 kHz mono PCM_16 WAV + same-named UTF-8 .txt (one line).
Also writes bench/data/switch/ (20 EN+DE concatenations with 1.0 s silence).
"""
import io, json, os, sys
import numpy as np
import pyarrow.parquet as pq
import soundfile as sf

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data").replace("\\", "/")
RAW = ROOT + "/.raw"
SR = 16000
N = 40

def select(path, lang):
    pf = pq.ParquetFile(path)
    cands = []
    for batch in pf.iter_batches(batch_size=64, columns=["id", "num_samples", "raw_transcription", "audio"]):
        for r in batch.to_pylist():
            dur = r["num_samples"] / SR
            if 4.0 <= dur <= 20.0 and r["raw_transcription"]:
                cands.append(r)
    cands.sort(key=lambda r: r["id"])
    idx = np.linspace(0, len(cands) - 1, N).round().astype(int)
    picks = []
    seen = set()
    for i in idx:
        if int(i) in seen:
            continue
        seen.add(int(i))
        picks.append(cands[int(i)])
    print(lang, "candidates in 4-20 s:", len(cands), "picked:", len(picks), file=sys.stderr)
    return picks

def to_pcm16_mono16k(audio_bytes):
    data, sr = sf.read(io.BytesIO(audio_bytes), dtype="float32", always_2d=True)
    data = data.mean(axis=1)
    if sr != SR:
        # FLEURS is already 16 kHz; refuse silently-wrong resampling.
        raise RuntimeError(f"unexpected sample rate {sr}")
    return data

def write_set(picks, lang, outdir, prefix):
    os.makedirs(outdir, exist_ok=True)
    manifest = []
    for r in picks:
        wav, _ = None, None
        audio = to_pcm16_mono16k(r["audio"]["bytes"])
        name = f"{prefix}-{r['id']:05d}"
        sf.write(os.path.join(outdir, name + ".wav"), audio, SR, subtype="PCM_16")
        text = " ".join(r["raw_transcription"].split())
        with open(os.path.join(outdir, name + ".txt"), "w", encoding="utf-8", newline="\n") as f:
            f.write(text + "\n")
        manifest.append({"name": name, "fleurs_id": r["id"], "seconds": round(len(audio) / SR, 3), "text": text})
    return manifest

def main():
    en = select(RAW + "/fleurs_en_us_test.parquet", "en")
    de = select(RAW + "/fleurs_de_de_test.parquet", "de")
    m_en = write_set(en, "en", ROOT + "/en", "fleurs-en")
    m_de = write_set(de, "de", ROOT + "/de", "fleurs-de")
    # switch set: pair i-th EN with i-th DE, alternate order, 1.0 s silence between
    os.makedirs(ROOT + "/switch", exist_ok=True)
    silence = np.zeros(SR, dtype=np.float32)
    sw = []
    for i in range(20):
        e_name, d_name = m_en[i]["name"], m_de[i]["name"]
        e_wav, _ = sf.read(f"{ROOT}/en/{e_name}.wav", dtype="float32")
        d_wav, _ = sf.read(f"{ROOT}/de/{d_name}.wav", dtype="float32")
        e_txt = m_en[i]["text"]; d_txt = m_de[i]["text"]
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
    with open(ROOT + "/manifest_fleurs.json", "w", encoding="utf-8") as f:
        json.dump({"en": m_en, "de": m_de, "switch": sw}, f, ensure_ascii=False, indent=1)
    for lbl, m in (("en", m_en), ("de", m_de), ("switch", sw)):
        print(lbl, len(m), "files,", round(sum(x["seconds"] for x in m) / 60, 2), "min")

if __name__ == "__main__":
    main()
