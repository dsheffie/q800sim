#!/usr/bin/env python3
"""Symbolize addresses against a big-endian ELF32's symbol table.
Usage: sym.py vmlinux ADDR...   (hex addresses; prints symbol+offset)
       sym.py vmlinux -n NAME   (prints a symbol's address)"""
import bisect, struct, sys

def symbols(path):
    d = open(path, 'rb').read()
    shoff, = struct.unpack('>I', d[32:36])
    shentsize, shnum = struct.unpack('>HH', d[46:50])
    secs = [struct.unpack('>IIIIIIIIII', d[shoff + i * shentsize: shoff + i * shentsize + 40]) for i in range(shnum)]
    out = []
    for s in secs:
        if s[1] != 2:            # SHT_SYMTAB
            continue
        strtab = secs[s[6]]
        so, sz = s[4], s[5]
        for o in range(so, so + sz, 16):
            name, value, size, info, other, shndx = struct.unpack('>IIIBBH', d[o:o + 16])
            if (info & 0xf) not in (1, 2) or not value:    # objects and functions
                continue
            nb = strtab[4] + name
            out.append((value, d[nb:d.index(b'\0', nb)].decode()))
    out.sort()
    return out

def main():
    syms = symbols(sys.argv[1])
    if sys.argv[2] == '-n':
        for v, n in syms:
            if n == sys.argv[3]:
                print('%08x %s' % (v, n))
        return
    keys = [v for v, _ in syms]
    for a in sys.argv[2:]:
        x = int(a, 16)
        i = bisect.bisect_right(keys, x) - 1
        print('%08x %s+0x%x' % (x, syms[i][1], x - syms[i][0]) if i >= 0 else '%08x ?' % x)

main()
