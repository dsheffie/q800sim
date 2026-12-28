#!/usr/bin/env python3
"""cd2hd.py IMAGE DONOR: make an Apple CD image boot as a writable 512-byte-block SCSI
disk (--scsi-disk), in place.  Run it on a copy (cp -c), never on the original.

Why an Apple CD image stalls on a gray screen when served as a disk:
  * Block 0 (the driver descriptor) is written for a drive in 2048-byte mode:
    sbBlkSize 2048, ddBlock 16 in 2048-byte units.  The ROM reads ddBlock as a
    512-byte block, lands on the CD's second (2048-byte) partition map instead of
    a driver, and gives up.
  * The CD's own driver does not work on a 512-byte disk either: pointed at it,
    the ROM loads and runs it, but it never mounts the HFS volume.
  * The CD's HFS partition entry is not marked writable, so even mounted the
    volume is locked.

The fix takes a 512-byte hard-disk driver from DONOR, any Apple-partitioned 512-byte
disk with an Apple_Driver partition (for example an A/UX disk image), and:
  1. copies its driver partition's entry (type, status, boot size, checksum) over
     the CD's driver entry in the 512-byte map, keeping the CD's start and size,
  2. copies its driver code into the CD's driver partition,
  3. rewrites block 0 for 512-byte blocks pointing at that driver,
  4. marks the HFS partition writable (the CD's entry has status 0x97, without
     bit 5; the driver then reports the volume locked) and clears the lock bits
     in its master directory block.
"""
import os, struct, sys


def pmap(f):
    """the 512-byte partition map: list of (block, entry bytes)"""
    out, i, n = [], 1, 1
    while i <= n:
        f.seek(i * 512)
        e = f.read(512)
        if e[:2] != b'PM':
            sys.exit(f'block {i}: no 512-byte partition map entry')
        n = struct.unpack('>I', e[4:8])[0]
        out.append((i, bytearray(e)))
        i += 1
    return out


def ptype(e):
    return e[48:80].split(b'\0')[0]


def start_size(e):
    return struct.unpack('>II', e[8:16])


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    path, donor = sys.argv[1], sys.argv[2]
    with open(donor, 'rb') as g:
        b0 = g.read(512)
        if b0[:2] != b'ER' or struct.unpack('>H', b0[2:4])[0] != 512:
            sys.exit(f'{donor}: not a 512-byte Apple-partitioned disk')
        ddblock = struct.unpack('>I', b0[18:22])[0]   # the one block 0 has the ROM load
        drv = [e for _, e in pmap(g) if ptype(e).startswith(b'Apple_Driver')
               and start_size(e)[0] == ddblock]
        if not drv:
            sys.exit(f'{donor}: no Apple_Driver partition at block {ddblock}')
        dent = drv[0]
        dstart, dsize = start_size(dent)
        g.seek(dstart * 512)
        dcode = g.read(dsize * 512)
    boot_size = struct.unpack('>I', dent[96:100])[0]
    boot_blocks = (boot_size + 511) // 512

    with open(path, 'r+b') as f:
        blk0 = bytearray(f.read(512))
        if blk0[:2] != b'ER':
            sys.exit(f'{path}: no driver descriptor (ER) in block 0')
        m = pmap(f)
        cdrv = [(i, e) for i, e in m if ptype(e).startswith(b'Apple_Driver')]
        if not cdrv or not any(ptype(e) == b'Apple_HFS' for _, e in m):
            sys.exit(f'{path}: need an Apple_Driver and an Apple_HFS partition')
        ci, ce = cdrv[0]
        cstart, csize = start_size(ce)
        if dsize > csize:
            sys.exit(f'donor driver ({dsize} blocks) does not fit ({csize} blocks)')

        new = bytearray(dent)
        new[4:16] = ce[4:16]              # map count, start, size stay the CD's
        f.seek(ci * 512)
        f.write(new)
        f.seek(cstart * 512)
        f.write(dcode)

        nblocks = os.fstat(f.fileno()).st_size // 512
        blk0[2:512] = bytes(510)
        struct.pack_into('>HI', blk0, 2, 512, nblocks)
        struct.pack_into('>HIHH', blk0, 16, 1, cstart, boot_blocks, 1)
        f.seek(0)
        f.write(blk0)

        hi, he = [(i, e) for i, e in m if ptype(e) == b'Apple_HFS'][0]
        status = struct.unpack('>I', he[88:92])[0]
        struct.pack_into('>I', he, 88, status | 0x20)
        f.seek(hi * 512)
        f.write(he)

        hstart, _ = start_size(he)
        mdb = hstart * 512 + 1024
        f.seek(mdb)
        sig, atrb = struct.unpack('>H8xH', f.read(12))
        if sig != 0x4244:
            sys.exit(f'{path}: no HFS master directory block at {mdb}')
        f.seek(mdb + 10)
        f.write(struct.pack('>H', atrb & ~0x8080))   # software and hardware lock
    print(f'{path}: {ptype(dent).decode()} from {donor} at block {cstart} '
          f'({boot_size} bytes), block 0 now 512-byte blocks ({nblocks}), '
          f'HFS status {status:#x} -> {status | 0x20:#x}, '
          f'attributes {atrb:#06x} -> {atrb & ~0x8080:#06x}')


main()
