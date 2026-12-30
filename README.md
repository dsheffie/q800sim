# q800sim

A functional Macintosh Quadra 800 (68040) full-system simulator: a plain,
readable 68040 interpreter meant to be the golden reference for the
[uisa](https://github.com/dsheffie/uisa) micro-engine and its RTL, plus the
Quadra 800 machine around it. It follows the shape of
[ss10sim](https://github.com/dsheffie/ss10sim): the address map and device
behavior follow qemu's `q800` machine, some of it ported from qemu's sources
(`THIRD_PARTY.md`), so runs can be diffed against `qemu-system-m68k -M q800`.

No ISS speed optimizations beyond what the 68040 itself has: every instruction
is decoded from its opword each time it runs; translations are cached in a
TLB that behaves like the 68040's ATC.

## Status

- CPU: the 68040 integer instruction set, the 68040 MMU (table walk,
  transparent translation, PTEST), exceptions with 68040 frames (access faults
  restart the instruction, as qemu does), interrupts, STOP, trace (T1).
- FPU: as a 68040's, the transcendentals, FMOD / FREM and packed decimal trap
  to the system's software (vectors 11 and 55, with FSAVE's frames), which
  Linux and the Mac ROM bring. The rest is in "hardware", in extended
  precision (`fx80.hh`), rounded as the FPCR or the instruction says.
- Machine: RAM, ROM, the mirrored I/O window, the glue's interrupt levels,
  VIA1 (timers, 60 Hz/1 Hz ticks, RTC/PRAM, ADB), VIA2, the
  SCC (console on channel A), the 53C96 ESP SCSI controller with pseudo-DMA
  and SCSI-2 disk / CD-ROM targets (from ss10sim), the built-in video's VRAM,
  direct Linux boot with qemu's bootinfo records.
- SONIC Ethernet (DP83932) with a libslirp user-mode NAT backend (`--net`).
- Checkpoints (`--checkpoint-at`, `--restore`), console scripts.
- The uisa engine as a second execution mode (below).
- The Apple Sound Chip (`--asc`; no audio output) and an ADB keyboard and mouse
  with scripted input (`--adb`, `--adb-script`).
- Not yet: a display window, SWIM.

## Execution engines

`--engine interp` (the default) runs the 68040 interpreter. `--engine uisa`
runs guest instructions as uisa code instead: the PLA micro-op flows, the
MOVEM sequencer and millicode from a [uisa](https://github.com/dsheffie/uisa)
checkout (`UISA=../uisa` in the Makefile; run `make` there first to generate
its tables). uisa's loads go through this machine's MMU and bus, its stores
are held back until the instruction completes, and its exceptions are taken
in uisa millicode. Interrupts, access faults, the FPU, STOP/RESET, trace mode
and millicode operations with no routine yet run on the interpreter; the
report at exit counts each.

`--uisa-check` checks every instruction uisa runs against the interpreter
before committing it. The interpreter reruns the instruction on a replay bus:
RAM as it was before the instruction, device reads served from uisa's own
device reads (so no device sees an access twice), writes captured. Registers,
SR, PC, control registers and the bytes stored are compared. On a mismatch
the interpreter's result is committed, so the run stays correct while uisa
bugs are reported; `--uisa-check=stop` ends the run at the first one.
`Q8_UISA_INJECT=N` corrupts the Nth checked result, to test the checker.

## Build and run

```sh
make
./q800sim --kernel vmlinux --initrd initrd.gz --append "console=ttyS0" \
  --scsi-disk 0:disk.img --scsi-cdrom 3:debian.iso
./q800sim --rom MacROM.bin       # a real Quadra 800 ROM (not in this repo)
./q800sim --kernel vmlinux ... --engine uisa --uisa-check
```

Needs capstone (for trace disassembly). `tests/selftest.cc` is a smoke test of
the interpreter on hand-encoded programs.

## Acknowledgments
We have no Quadra 800.  Most of what this simulator knows about one, beyond the
manuals, was learned by other people, who spent years with the real hardware and
shared the results.  Thank you to:

- **QEMU's Quadra 800 machine** and its authors, above all Laurent Vivier and Mark
  Cave-Ayland, with Hervé Poussineau, Fabrice Bellard, Jocelyn Mayer and Paul Brook
  (CodeSourcery) for the devices in it.  The memory map, the interrupt wiring and
  the SCSI, serial and VIA models follow theirs, and it was the reference for
  how the ADB, Ethernet, sound and video hardware behaves.
- **Previous** (Andreas Grabher and contributors), and the emulators its 68040 comes
  from: **WinUAE** and UAE (Toni Wilen, Herman ten Brugge, Peter Keunecke), **Hatari**,
  and **ARAnyM** (Milan Jurik), a reference for the 68040's behavior.
- The **MESS** and **MAME** projects, whose wiki documents the EASC sound chip.
- Al Kossow and **bitsavers.org**, with its mirrors, for the scanned National
  Semiconductor and Pioneer manuals and the EASC page; the **Internet Archive** for
  Apple's *Guide to the Macintosh Family Hardware* and old technical notes; and
  **macdat.net** for Apple's developer notes.
- Steve Chamberlin (*Big Mess o' Wires*) for writing up the ADB service request.
- John R. Hauser for **Berkeley SoftFloat**, the FPU's arithmetic until it moved to extended precision.
- Rich Felker and the **musl** developers; the **libslirp** and **Capstone** developers.
- The **Linux/m68k** and **Debian** m68k developers, whose systems we boot and test with.

`THIRD_PARTY.md` lists the code taken from others, with its licenses, and
`PROVENANCE.md` says how the rest was written.
