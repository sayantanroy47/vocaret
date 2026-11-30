"""Degraded copies of an evaluation set, to measure what a poor recording costs.

For each variant a directory bench/data/<source>-<variant>/ is written with the same file
names and references as the source set:

  pink<snr>    stationary pink noise (fan, air conditioning) at <snr> dB below the speech
  babble<snr>  six other speakers of the same set talking at once, <snr> dB below the speech
  quiet<db>    the recording attenuated by <db> dB (a distant or badly set microphone)
  clip<db>     the recording amplified until its loud samples are <db> dB past full scale, then
               clipped (input gain too high)
  noiseonly    no speech at all, as long as the recording: fan noise, hiss, mains hum or
               keyboard-like clicks at -70 to -30 dBFS (RMS). The reference is empty; any text
               is a false utterance.

The speech level is the mean power of the 20 ms frames within 30 dB of the loud frames (the
95th percentile), so leading and trailing silence does not count. Every file gets the same
noise on every run (the random generator is seeded from the file name).

Usage
  python bench/build_noisy.py [--sources en-large,de-large] [--limit 100]
                              [--variants pink20,pink10,babble10,quiet30,clip12]

Needs numpy and soundfile.
"""
import argparse, glob, os, re, shutil, sys, zlib

import numpy as np
import soundfile as sf

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, "data").replace("\\", "/")
SR = 16000
DEFAULT_VARIANTS = "pink20,pink10,babble10,quiet30,clip12,noiseonly"


def speech_power(x):
    frame = SR // 50
    n = len(x) // frame
    if n == 0:
        return float(np.mean(x ** 2)) if len(x) else 0.0
    p = np.mean(x[:n * frame].reshape(n, frame) ** 2, axis=1)
    loud = np.percentile(p, 95)
    active = p[p >= loud / 1000.0]  # within 30 dB
    return float(np.mean(active)) if len(active) else float(np.mean(p))


def pink(n, rng):
    spec = np.fft.rfft(rng.standard_normal(n))
    f = np.arange(len(spec), dtype=np.float64)
    f[0] = 1.0
    out = np.fft.irfft(spec / np.sqrt(f), n)
    return (out / (np.sqrt(np.mean(out ** 2)) + 1e-12)).astype(np.float32)


def babble(n, others, rng, voices=6):
    out = np.zeros(n, dtype=np.float32)
    for path in rng.choice(others, size=min(voices, len(others)), replace=False):
        y, sr = sf.read(str(path), dtype="float32")
        if sr != SR or len(y) == 0:
            continue
        y = y / (np.sqrt(speech_power(y)) + 1e-12)
        y = np.roll(np.resize(y, max(n, len(y))), int(rng.integers(0, len(y))))[:n]
        out += y
    return out / (np.sqrt(np.mean(out ** 2)) + 1e-12)


def mix(x, noise, snr_db):
    target = speech_power(x) / (10.0 ** (snr_db / 10.0))
    y = x + noise * np.sqrt(target)
    peak = float(np.max(np.abs(y)))
    return y / peak * 0.99 if peak > 0.99 else y  # scaled as a whole: the ratio stays


def noise_only(n, rng):
    """One of four noises, picked and levelled by the file's generator."""
    kind = int(rng.integers(0, 4))
    if kind == 0:
        y = pink(n, rng)
    elif kind == 1:
        y = rng.standard_normal(n).astype(np.float32)
    elif kind == 2:  # mains hum with harmonics, a little hiss
        t = np.arange(n) / SR
        f0 = 50.0 if rng.integers(0, 2) else 60.0
        y = sum(np.sin(2 * np.pi * f0 * k * t) / k for k in range(1, 6)) + 0.05 * rng.standard_normal(n)
    else:  # keyboard: short decaying bursts at random gaps over faint hiss
        y = 0.02 * rng.standard_normal(n)
        pos = 0
        while True:
            pos += int(rng.integers(SR // 20, SR // 4))
            if pos >= n:
                break
            burst = rng.standard_normal(SR // 100) * np.exp(-np.arange(SR // 100) / (SR / 2000.0))
            end = min(n, pos + len(burst))
            y[pos:end] += burst[:end - pos]
    y = np.asarray(y, dtype=np.float32)
    y /= np.sqrt(np.mean(y ** 2)) + 1e-12
    return y * 10.0 ** (float(rng.uniform(-70.0, -30.0)) / 20.0)


def degrade(x, variant, name, others):
    if variant == "noiseonly":
        return noise_only(len(x), np.random.default_rng(zlib.crc32(f"{variant}/{name}".encode())))
    m = re.fullmatch(r"(pink|babble|quiet|clip)(\d+)", variant)
    if not m:
        sys.exit(f"unknown variant '{variant}'")
    kind, db = m.group(1), int(m.group(2))
    rng = np.random.default_rng(zlib.crc32(f"{variant}/{name}".encode()))
    if kind == "pink":
        return mix(x, pink(len(x), rng), db)
    if kind == "babble":
        return mix(x, babble(len(x), others, rng), db)
    if kind == "quiet":
        return x * 10.0 ** (-db / 20.0)
    # The loud samples (99.9th percentile; a single click is not the level) end up <db> dB over.
    peak = float(np.percentile(np.abs(x), 99.9)) or 1.0
    return np.clip(x / peak * 10.0 ** (db / 20.0), -1.0, 1.0)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--sources", default="en-large,de-large", help="set directories under bench/data")
    ap.add_argument("--limit", type=int, default=100, help="evenly spaced files per source (0 = all)")
    ap.add_argument("--variants", default=DEFAULT_VARIANTS)
    a = ap.parse_args()
    variants = [v.strip() for v in a.variants.split(",") if v.strip()]
    for source in [s.strip() for s in a.sources.split(",") if s.strip()]:
        files = sorted(glob.glob(f"{DATA}/{source}/*.wav"))
        if not files:
            sys.exit(f"no files in {DATA}/{source}: build that set first")
        picks = files
        if a.limit and a.limit < len(files):
            picks = [files[int(i)] for i in np.linspace(0, len(files) - 1, a.limit).round().astype(int)]
        for variant in variants:
            out = f"{DATA}/{source}-{variant}"
            os.makedirs(out, exist_ok=True)
            for path in picks:
                name = os.path.basename(path)[:-4]
                x, sr = sf.read(path, dtype="float32")
                if sr != SR:
                    sys.exit(f"{path}: expected {SR} Hz")
                others = [f for f in files if f != path]
                sf.write(f"{out}/{name}.wav", np.clip(degrade(x, variant, name, others), -1.0, 1.0), SR,
                         subtype="PCM_16")
                if variant == "noiseonly":
                    open(f"{out}/{name}.txt", "w", encoding="utf-8").close()
                else:
                    shutil.copyfile(path[:-4] + ".txt", f"{out}/{name}.txt")
            print(f"{source}-{variant}: {len(picks)} files")


if __name__ == "__main__":
    main()
