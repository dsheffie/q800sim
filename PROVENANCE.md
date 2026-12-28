# Where the ADB, clock, Ethernet, sound and mode page code came from

Until December 2026 q800sim had ports of QEMU's GPL and LGPL code for these
parts (`mac_via.c`'s ADB transceiver and clock chip, `dp8393x.c`, `asc.c`, `scsi-disk.c`'s MODE SENSE
command and mode pages), and wombat33's `rtl/adb.sv` followed the first of them.  They
have been replaced, not edited, and the old versions are not in this repository: in its
history, each of these files first appears with its replacement.
The DAFB video model, which was modeled on QEMU's GPL `macfb.c` without sharing text
with it, was replaced as well.

## Bootstrap code and final code
Two kinds of code here have different jobs, and different rules about their source.

- **Bootstrap code** exists to bring up and debug the RTL: simulator device models,
  reference models for lockstep checks, testbenches and test programs.  It may come
  from anywhere its license allows, ports of other simulators included, since what
  matters is a trustworthy reference early on.  It keeps its original license and
  credit (`THIRD_PARTY.md`), and it is not part of the SoC.
- **Final code** is what the SoC is made of: wombat33's `rtl/` and `f2/design/`, and
  the m68k core.  It is our own work, or under a BSD or MIT style license with its
  notices kept.  It holds no GPL or LGPL code.

A bootstrap model can be the reference that final code is checked against.  Final code
is not translated from a GPL or LGPL model: it is written from documents, and its
header then says "behavior cross-referenced with" the simulator.  Two blocks follow
permissively licensed emulators and say so in their headers: `rtl/via6522.sv` (QEMU's
`mos6522.c`, MIT) and `rtl/ncr53c94.sv` (MAME's `ncr53c90.cpp`, BSD-3-Clause).

Final devices are designed for one purpose and to be read.  They do what this machine
needs, without parameters, modes or hooks for other machines or other versions of a
chip.  Emulator device models are often frameworks; that shape stays out of the RTL.
This is about devices.  Generic building blocks, such as `rtl/mem_arbiter.sv`, may be
parameterized.

wombat33's host program is in between.  On the F2 card it serves the devices that are
not in RTL yet (serial, Ethernet, sound, video registers, SCSI disks) with q800sim's
models, so those models ship with a working system although they are not in the SoC.
They are held to the final rule where we can; a model that is not makes the host
program, but not the RTL, subject to its license.

The first versions described above were bootstrap code.  `rtl/adb.sv` should not have
followed one, which is why it was replaced.

## How the replacements were written
AI agents (Claude) wrote them, each in an empty directory, from a description of the
block's inputs and outputs and from public documents.  They were told not to open
emulator, driver, operating system or other cores' source, or our older versions.
That was an instruction, not a technical barrier; each reported what it had seen.
The descriptions of the interfaces, and the code that connects the replacements to
the rest, were written by a session that had read QEMU's code.

| Part | Main sources |
|---|---|
| ADB: `adb_model.hh`, `rtl/adb.sv` | Guide to the Macintosh Family Hardware; Technical Note HW01; Inside Macintosh: Devices; Microchip AN591 (prose) |
| Clock and parameter RAM: `rtc_model.hh` | Inside Macintosh, volumes II and III; Guide to the Macintosh Family Hardware; "New Timepiece for a Classic Mac" (quantulum.co.uk, prose) |
| Ethernet: `sonic.cc`, `sonic.hh` | National's DP83932B data sheet, AN-746, DP83934 and DP83936 data sheets |
| Sound: `asc.cc`, `asc.hh` | Guide to the Macintosh Family Hardware; Inside Macintosh: Sound; Apple developer notes; the MESS project wiki's prose page on the EASC (the register map) |
| MODE SENSE: `mode_page.cc` | SCSI-2 draft X3T9.2/375R; Seagate and Pioneer product manuals |
| Video: `dafb.cc`, `dafb.hh` | A description of the registers' behavior written by the session that had read QEMU's code; no document describes this chip's registers to us |

## What was not clean
- Web search summaries, which the agents did not ask for, paraphrased emulator and
  driver material.  None of the pages behind them was opened.
  - ADB: a summary said which byte carries which meaning of the interrupt line
    (timeout, then service request).  No permitted document says it, and the code
    uses that order.
  - Sound: a summary listed some register meanings of QEMU's model.  The wiki page
    has the same ones and is the source cited.
  - Clock: a summary said that Linux's extended command has two bytes with a
    scattered address.  The article cited above has the same layout.
  - Ethernet: a summary named the chip revisions Linux tells apart.  Not used.
- The only document for the clock's extended command is that article, whose author
  says he learned it from an emulator and then watched a real one with a logic analyzer.
- The brief for the sound chip said that Mac OS hangs if no interrupt comes while the
  FIFOs are empty.  We knew that from a comment in QEMU's `asc.c`.
- A language model may have seen such code in training; that cannot be ruled out.

The disk and CD-ROM commands in `scsi.cc` other than MODE SENSE are our own code, but
their behavior follows QEMU's `scsi-disk.c` (LGPL), which was read when they were written.

## What is a guess
q800sim's `notes/` mark what no document settles.  The main ones: the byte that comes
with an ADB autopoll notice, and when a report leaves the device; when the sound chip
raises and clears its interrupt; the Ethernet chip's revision number (0).  They were
checked by running software on them, not against a real machine.

Two QEMU workarounds were left out on purpose: raising the ADB interrupt line when
the interrupt mode changes, and answering an autopoll with an unread reply for older
Linux kernels.
