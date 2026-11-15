# q800sim

A functional Macintosh Quadra 800 (68040) full-system simulator: a plain,
readable 68040 interpreter meant to be the golden reference for the
[uisa](https://github.com/dsheffie/uisa) micro-engine and its RTL, plus the
Quadra 800 machine around it. It follows the shape of
[ss10sim](https://github.com/dsheffie/ss10sim): the address map and device
behavior follow qemu's `q800` machine (reimplemented, not copied), so runs can
be diffed against `qemu-system-m68k -M q800`.

No ISS speed optimizations: every instruction is decoded from its opword each
time it runs, and the MMU walks the tables on every access (no ATC).

## Status

- CPU: the 68040 integer instruction set, the 68040 MMU (table walk,
  transparent translation, PTEST), exceptions with 68040 frames (access faults
  restart the instruction, as qemu does), interrupts, STOP, trace (T1).
- FPU: the whole 68881 instruction set in "hardware" (as qemu does, so the
  68040 FPSP is never entered), with the arithmetic in host double precision
  for now: exact for single/double work, not for extended intermediates
  (SoftFloat floatx80 to come).
- Machine: RAM, ROM, the mirrored I/O window, the glue's interrupt levels,
  VIA1 (timers, 60 Hz/1 Hz ticks, RTC/PRAM, ADB with no devices), VIA2, the
  SCC (console on channel A), the 53C96 ESP SCSI controller with pseudo-DMA
  and SCSI-2 disk / CD-ROM targets (from ss10sim), the built-in video's VRAM,
  direct Linux boot with qemu's bootinfo records.
- Not yet: SONIC Ethernet (port from interp_mips `jazz`), the video's
  declaration ROM and a display window, ASC, SWIM; the uisa engine.

## Build and run

```sh
make
./q800sim --kernel vmlinux --initrd initrd.gz --append "console=ttyS0" \
  --scsi-disk 0:disk.img --scsi-cdrom 3:debian.iso
./q800sim --rom MacROM.bin       # a real Quadra 800 ROM (not in this repo)
```

Needs capstone (for trace disassembly). `tests/selftest.cc` is a smoke test of
the interpreter on hand-encoded programs.
