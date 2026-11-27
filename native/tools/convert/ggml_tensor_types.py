"""List the tensor types of a Parakeet ggml file (any quantisation):
python ggml_tensor_types.py FILE.bin [name-substring]"""
import struct
import sys
from collections import Counter

# ggml type id -> (block elements, block bytes)
TYPES = {0: ("f32", 1, 4), 1: ("f16", 1, 2), 2: ("q4_0", 32, 18), 3: ("q4_1", 32, 20), 6: ("q5_0", 32, 22),
         7: ("q5_1", 32, 24), 8: ("q8_0", 32, 34), 10: ("q2_K", 256, 84), 11: ("q3_K", 256, 110),
         12: ("q4_K", 256, 144), 13: ("q5_K", 256, 176), 14: ("q6_K", 256, 210)}


def tensors(path):
    buf = open(path, "rb").read()
    off = 4 + 15 * 4
    n_mel, n_fb = struct.unpack_from("<ii", buf, off)
    off += 8 + 4 * n_mel * n_fb
    (n_window,) = struct.unpack_from("<i", buf, off)
    off += 4 + 4 * n_window
    off += 4 * struct.unpack_from("<15i", buf, 4)[13]
    (n_tok,) = struct.unpack_from("<i", buf, off)
    off += 4
    for _ in range(n_tok):
        (ln,) = struct.unpack_from("<i", buf, off)
        off += 4 + ln
    while off < len(buf):
        n_dims, name_len, ttype = struct.unpack_from("<iii", buf, off)
        off += 12
        ne = struct.unpack_from(f"<{n_dims}i", buf, off)
        off += 4 * n_dims
        name = buf[off:off + name_len].decode()
        off += name_len
        tname, be, bb = TYPES[ttype]
        n = 1
        for d in ne:
            n *= d
        off += n // be * bb
        yield name, tname, ne


if __name__ == "__main__":
    flt = sys.argv[2] if len(sys.argv) > 2 else None
    c = Counter()
    for name, t, ne in tensors(sys.argv[1]):
        c[t] += 1
        if flt and flt in name:
            print(name, t, ne)
    print(dict(c))
