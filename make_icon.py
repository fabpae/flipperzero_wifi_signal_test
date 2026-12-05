import struct
import zlib

w = h = 10
rows = [
    "0011110000",
    "0100001000",
    "1001100100",
    "1010010100",
    "0010010000",
    "0010010000",
    "0001100000",
    "0001100000",
    "0011110000",
    "0001100000",
]

raw = b"".join(
    b"\x00" + bytes(int(r[i : i + 8].ljust(8, "0"), 2) for i in range(0, w, 8))
    for r in rows
)

def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

png = (
    b"\x89PNG\r\n\x1a\n"
    + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 1, 0, 0, 0, 0))
    + chunk(b"IDAT", zlib.compress(raw))
    + chunk(b"IEND", b"")
)

with open("wifi_10x10.png", "wb") as f:
    f.write(png)
print("OK: wifi_10x10.png erstellt")
