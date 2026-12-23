# render q800sim's Q8_SCREENSHOT dump (P.vram, P.dafb) to a PNG
# usage: macshot.py P out.png [depth stride offset width height]
import sys, struct, zlib
p, out = sys.argv[1], sys.argv[2]
depth, stride, off, w, h = [int(x, 0) for x in (sys.argv[3:8] if len(sys.argv) >= 8 else ['8', '1024', '0x1000', '640', '480'])]
vram = open(p + '.vram', 'rb').read()
d = open(p + '.dafb', 'rb').read()
lut = d[:768]
rows = []
for y in range(h):
    row = bytearray(b'\0')
    base = off + y * stride
    for x in range(w):
        bit = x * depth
        byte = vram[base + bit // 8]
        idx = (byte >> (8 - depth - bit % 8)) & ((1 << depth) - 1)
        if depth < 8:
            idx = idx * (255 // ((1 << depth) - 1))
        row += lut[idx * 3: idx * 3 + 3]
    rows.append(bytes(row))
raw = b''.join(rows)
def chunk(t, b):
    return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b) & 0xffffffff)
png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')
open(out, 'wb').write(png)
