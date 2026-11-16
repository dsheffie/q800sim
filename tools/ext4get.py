#!/usr/bin/env python3
"""Minimal read-only ext2/3/4 reader: list a directory or copy a file out of
a filesystem inside a disk image (no host ext4 support needed).
  ext4get.py IMAGE OFFSET_BYTES ls /boot
  ext4get.py IMAGE OFFSET_BYTES get /boot/vmlinux-x OUTFILE"""
import struct, sys

class FS:
    def __init__(self, f, off):
        self.f, self.off = f, off
        sb = self.rd(1024, 1024)
        assert struct.unpack_from('<H', sb, 0x38)[0] == 0xef53, 'not ext'
        self.bs = 1024 << struct.unpack_from('<I', sb, 0x18)[0]
        self.ipg = struct.unpack_from('<I', sb, 0x28)[0]
        self.isz = struct.unpack_from('<H', sb, 0x58)[0]
        self.first = struct.unpack_from('<I', sb, 0x14)[0]
        incompat = struct.unpack_from('<I', sb, 0x60)[0]
        self.is64 = bool(incompat & 0x80)
        self.dsz = struct.unpack_from('<H', sb, 0xfe)[0] if self.is64 else 32
        self.gdt = (self.first + 1) * self.bs

    def rd(self, pos, n):
        self.f.seek(self.off + pos)
        return self.f.read(n)

    def inode(self, ino):
        g, i = divmod(ino - 1, self.ipg)
        gd = self.rd(self.gdt + g * self.dsz, self.dsz)
        tbl = struct.unpack_from('<I', gd, 8)[0]
        if self.is64 and self.dsz >= 64: tbl |= struct.unpack_from('<I', gd, 0x28)[0] << 32
        return self.rd(tbl * self.bs + i * self.isz, self.isz)

    def blocks(self, ino):
        """[(logical, physical, count)] for an inode"""
        flags = struct.unpack_from('<I', ino, 0x20)[0]
        blk = ino[0x28:0x28 + 60]
        if flags & 0x80000:
            out = []
            self._extents(blk, out)
            return out
        ptrs = struct.unpack_from('<15I', blk)
        out, per = [], self.bs // 4
        def ind(b, depth, lbase):
            if not b: return
            if depth == 0: out.append((lbase, b, 1)); return
            for k, p in enumerate(struct.unpack('<%dI' % per, self.rd(b * self.bs, self.bs))):
                ind(p, depth - 1, lbase + k * per ** (depth - 1))
        for k in range(12): ind(ptrs[k], 0, k)
        ind(ptrs[12], 1, 12); ind(ptrs[13], 2, 12 + per); ind(ptrs[14], 3, 12 + per + per * per)
        return out

    def _extents(self, node, out):
        magic, n, _, depth = struct.unpack_from('<HHHH', node, 0)
        assert magic == 0xf30a
        for k in range(n):
            e = node[12 + 12 * k: 24 + 12 * k]
            if depth == 0:
                lb, ln, hi, lo = struct.unpack('<IHHI', e)
                if ln > 32768: ln -= 32768          # uninitialized extent
                out.append((lb, (hi << 32) | lo, ln))
            else:
                lb, lo, hi, _ = struct.unpack('<IIHH', e)
                self._extents(self.rd(((hi << 32) | lo) * self.bs, self.bs), out)

    def data(self, ino):
        size = struct.unpack_from('<I', ino, 4)[0] | (struct.unpack_from('<I', ino, 0x6c)[0] << 32)
        if (struct.unpack_from('<H', ino, 0)[0] & 0xf000) == 0xa000 and size < 60:
            return ino[0x28:0x28 + size]            # fast symlink
        buf = bytearray(size)
        for lb, pb, n in self.blocks(ino):
            pos = lb * self.bs
            if pos >= size: continue
            chunk = self.rd(pb * self.bs, n * self.bs)[:size - pos]
            buf[pos:pos + len(chunk)] = chunk
        return bytes(buf)

    def entries(self, ino):
        d, p, out = self.data(self.inode(ino)), 0, {}
        while p + 8 <= len(d):
            i, rl, nl = struct.unpack_from('<IHB', d, p)
            if rl < 8: break
            if i: out[d[p + 8:p + 8 + nl].decode('latin-1')] = i
            p += rl
        return out

    def lookup(self, path):
        ino = 2
        for part in [x for x in path.split('/') if x]:
            ino = self.entries(ino)[part]
            raw = self.inode(ino)
            if (struct.unpack_from('<H', raw, 0)[0] & 0xf000) == 0xa000 and part != path.split('/')[-1]:
                raise SystemExit('symlink in path: ' + part)
        return ino

def main():
    img, off, cmd, path = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    fs = FS(open(img, 'rb'), off)
    ino = fs.lookup(path)
    if cmd == 'ls':
        for name, i in sorted(fs.entries(ino).items()):
            raw = fs.inode(i)
            mode = struct.unpack_from('<H', raw, 0)[0]
            sz = struct.unpack_from('<I', raw, 4)[0]
            extra = ' -> ' + fs.data(raw).decode() if (mode & 0xf000) == 0xa000 else ''
            print('%06o %10d %s%s' % (mode, sz, name, extra))
    elif cmd == 'get':
        open(sys.argv[5], 'wb').write(fs.data(fs.inode(ino)))

if __name__ == '__main__':
    main()
