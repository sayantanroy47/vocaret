"""Resumable downloader with size + SHA-256 verification.

usage: python bench/fetch.py <dest_path> <url> <expected_bytes> [<expected_sha256>]
Downloads via curl to <dest>.part (resumes with -C -), verifies size and
sha256 (if given), then renames to <dest>. Prints JSON result on stdout.
"""
import hashlib, json, os, subprocess, sys

CURL = "curl"


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def fetch(dest, url, expected_bytes=None, expected_sha=None):
    dest = os.path.abspath(dest)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    if os.path.exists(dest) and (expected_bytes is None or os.path.getsize(dest) == expected_bytes):
        status = "skipped_existing"
    else:
        part = dest + ".part"
        cmd = [CURL, "-L", "--fail", "-C", "-", "-sS", "-o", part, url]
        r = subprocess.run(cmd)
        if r.returncode != 0:
            return {"file": os.path.basename(dest), "error": f"curl exit {r.returncode}"}
        if expected_bytes is not None and os.path.getsize(part) != expected_bytes:
            return {"file": os.path.basename(dest), "error": f"size {os.path.getsize(part)} != {expected_bytes}"}
        os.replace(part, dest)
        status = "downloaded"
    digest = sha256(dest)
    res = {"file": os.path.basename(dest), "status": status, "bytes": os.path.getsize(dest), "sha256": digest}
    if expected_sha is not None:
        res["sha256_expected"] = expected_sha
        res["sha256_verified"] = digest == expected_sha
    return res


if __name__ == "__main__":
    a = sys.argv[1:]
    out = fetch(a[0], a[1], int(a[2]) if len(a) > 2 and a[2] else None, a[3] if len(a) > 3 else None)
    print(json.dumps(out))
