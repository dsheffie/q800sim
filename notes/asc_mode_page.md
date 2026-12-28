# Rules, sources and guesses

Each rule is marked **documented**, **inferred** (follows from a document with some
reasoning) or **guess** (no document found; the reasoning is given so it can be tested).
Rule names appear in the code and in test.cc.

## Sources

| Key | Document |
|---|---|
| EASC | "Enhanced Apple Sound Chip (EASC)", register map in prose, dated 2012-12-15. <https://mirrors.apple2.org.za/www.bitsavers.org/pdf/apple/mac/mess/Enhanced_Apple_Sound_Chip_EASC.html>. **Provenance: a wiki page of the MESS emulator project** (footer `mess/driver_info/easc.txt`). It holds no source code and names no origin for its facts. It is the only register-level description found. |
| GUIDE | Apple, *Guide to the Macintosh Family Hardware*, 2nd ed., 1990. <https://archive.org/details/apple-guide-macintosh-family-hardware>. Describes the original ASC. |
| PB140 | Apple, PowerBook 140/170 Developer Note, "Sound interface", p. 30. <https://www.macdat.net/files/pdf/apple/developer_notes/powerbook_140_170.pdf> |
| Q700 | Apple, Quadra 700 Developer Note, pp. 17 and 45. Same site, `macintosh_quadra_700.pdf` |
| Q800 | Apple, Centris 610/650 and Quadra 800 Developer Note, "Sound" p. 11, "IOSB IC" p. 17. Same site, `macintosh_quadra800_centris610_650.pdf` |
| IM | Apple, *Inside Macintosh: Sound*, ch. 5 "Sound Components". <https://developer.apple.com/library/archive/documentation/mac/pdf/Sound/Sound_Components.pdf> |
| SCSI2 | X3T9.2/375R rev 10L. <https://t10.org/ftp/x3t9.2/drafts/s2/s2-r10l.pdf>. Page numbers are the printed ones. |
| HAWK | Seagate, Hawk 1 Family SCSI-2 Product Manual vol. 1 rev D, table 11.3.2-2, p. 46. <https://www.seagate.com/support/disc/manuals/scsi/38476d.pdf> |
| PIONEER | Pioneer, CD-ROM SCSI-2 Command Set v3.1, OB-U0077C, table 2-0A p. 10, sections 2.9.1, 2.9.5, 2.9.6. <http://bitsavers.informatik.uni-stuttgart.de/pdf/pioneer/cdrom/OB-U0077C_CD-ROM_SCSI-2_Command_Set_V3.1_19970626.pdf> |
| IFACE | INTERFACE.md, the contract, including its black-box observation of Mac OS |

One caution over everything below: Q800 says the Quadra 800's sound circuits are inside
the IOSB chip, "including separate sound buffers for input and output". No document found
says how IOSB differs from a discrete EASC, not even its version byte.

## Interface

- **I1** documented (IFACE): `on` false gives reads of 0, drops writes; survives reset().
- **I2** documented (IFACE): `s` is the whole state and can be copied.

## EASC

- **E1 Version, +800.** Documented (EASC): reads B0h, read-only. Whether IOSB returns the
  same value is unknown.
- **E2 Rate, +807.** Documented (EASC): hardwired to 03h. Sample rate 22257 Hz is from
  IFACE; GUIDE p. 438 says 22.255 kHz and its PWM section 22.2545 kHz.
- **E3 Mode, +801.** Documented (EASC): 0 stops and holds the last output sample, 1 runs;
  no wavetable mode (also PB140). Guesses: only bit 0 is kept; starting or stopping leaves
  the FIFOs alone (there is a separate clear bit, and a player needs to fill before it
  starts); on_sample is not called while stopped; the first sample leaves one period
  after the start.
- **E4 FIFO windows, +000 and +400.** Documented (EASC): any address in a window reads or
  writes that FIFO's next byte. Sizes: GUIDE p. 436 (two 1 KB buffers), IM (1K FIFO).
  Guesses: a CPU read removes the byte, raises no interrupt, and gives 80h when empty.
  Writes are accepted while stopped.
- **E5 Overflow, +802 bit 7.** Documented (EASC) as "set if engine overrun". Guesses: that
  means a write to a full FIFO; the byte is dropped; the flag stays until a FIFO clear;
  writes to +802 do nothing.
- **E6 Clear, +803 bit 7.** Documented (EASC) as a strobe. Guesses: it acts on the write,
  on both FIFOs, also drops a pending interrupt, needs no release, and reads as 0 (so a
  read-modify-write cannot clear twice).
- **E7 When interrupts are raised.** Documented for the ASC (GUIDE p. 95): when the
  buffers are half empty and when completely empty. EASC is "plug compatible" (PB140).
  Inferred: the event is the sample that leaves exactly 512, or 0, bytes, in either FIFO.
  CPU reads, clears and starting with little data raise nothing.
- **E8 Status, +804.** Documented (EASC): bit 0 A half, bit 1 A full/empty, bits 2 and 3
  the same for B. Inferred: the half bit is set at 512 bytes *or fewer*. EASC calls it
  "half full"; GUIDE's half *empty* interrupt settles the direction for playback. Guesses:
  the bits are live, not latched, and also valid while stopped; bit 1 is set both when
  full and when empty (the literal reading; bit 0 tells the two apart). *If a player
  misbehaves after filling a FIFO to 1024, suspect the full half of this rule.*
- **E9 Clearing and enabling.** Interrupt enable at +F09 / +F29 bit 0 is documented (EASC)
  for the half-full interrupt. Everything else is a guess:
  - Reading +804 drops the interrupt line but does not change the bits. No document says
    how the line is released; a read is the one access every handler must make to learn
    which FIFO wants data.
  - Filling a FIFO above half also withdraws its own request.
  - The enable bit also gates the empty interrupt, no other enable being listed;
    otherwise software could not silence a running chip. An event is held while disabled.
  - Both enables are 1 after reset, since software for the older ASC cannot set them.
- **E10 Volume, +806.** Documented (EASC): top 3 bits only; GUIDE p. 437: a 3-bit value sets
  the output amplitude. IM: 8-bit offset binary samples. Per-channel left and right volume at
  +F06, +F07, +F26, +F27 are documented (EASC; PB140 "8-bit final amplitude scaling").
  Guesses: both scales are linear (n/7 and n/255); the two FIFOs are summed and clipped;
  reset values are volume 7, A left FFh, B right FFh, the crossed ones 0 (which is what
  makes A left and B right for older software). *If sound is silent or lopsided,
  suspect this: print what Mac OS writes to these four registers.*
- **E11 Running empty.** Guess: an empty FIFO holds its last sample, as mode 0 does. The
  FIFO sends its next real byte as soon as one arrives.
- **E12 Interrupts while running empty.** Guess, driven by IFACE: Mac OS leaves the chip
  running empty and hangs without a further interrupt. With both FIFOs empty the chip
  interrupts again every 512 sample periods (23 ms), as if its engine still stepped
  through the buffer. Chosen over "every sample", which would interrupt an idle machine
  22,257 times a second. Constant: `IDLE_SAMPLES`. If only one FIFO is empty there are no
  extra interrupts. The line is a level: if nobody reads +804 it just stays high, and an
  edge-triggered VIA input sees no new edge.
- **E13 Pointers, +F00..F03, +F20..F23.** Documented (EASC): write and read pointer, high
  then low. Inferred: 10-bit, live, start at 0 after a clear. Guess: read-only.
- **E14 Held but without effect.** +80A play/record and +80F test (documented in EASC, no
  recording here); +F04/F05 and +F24/F25 rate increments, whose number format is not
  documented (reset value 0 is a guess). **The chip always plays at 22257 Hz, so if Mac OS
  programs another rate, the pitch will be wrong.**
- **E15 CD-XA compressed data, +F08 and +F28 bit 7: unsupported.** EASC and PB140 mention
  it and EASC gives the filter constants (kept at +F10 and +F30 with those reset values),
  but not how blocks, range and filter codes are laid out in the FIFO. With the bit set,
  the FIFO drains at the normal pace (a guess) and is played as silence.
- **E16 Everything else** from +800 up reads 0 and ignores writes; offsets wrap at 4 KB.
  Guess. Four-voice (wavetable) mode is gone from this chip (EASC, PB140). Q700 p. 45 says
  chip *and software* together support the older modes, which does not contradict that.

## Mode pages

- **M1** Documented, SCSI2 8.2.10 p. 115 and 8.3.3 p. 148: header is PS, page code, length
  of what follows; fixed parameters are 0 in the changeable mask; code and length are the
  same for every pc. PS is 0 as nothing can be saved. Pages 00h and 3Fh return 0: "all
  pages" is for the caller to assemble, in ascending order. pc 3 (saved) is outside the
  contract: the caller must reject it with SAVING PARAMETERS NOT SUPPORTED, not by a 0
  from here (mode_page treats it as current).

Disk pages (allowed set: table 155 p. 210; HAWK has all of these):

- **M2 01h error recovery**, table 168. Chosen: AWRE and ARRE set, 8 retries, longest
  time limit. HAWK also reports FFFFh for the limit.
- **M3 02h disconnect-reconnect**, table 98 p. 152, both devices. Zero means no limits and
  that the target decides.
- **M4 03h format device**, table 163 p. 217. 64 sectors per track, block_size bytes per
  sector, interleave 1, hard sectored (table 164 forbids SSEC = HSEC = 0). No spares claimed.
- **M5 04h rigid disk geometry**, table 171 p. 229. 8 heads, cylinders = nblocks / 512 rounded
  up (so up to 511 more sectors than really exist), 5400 rpm (HAWK: 5411). Precompensation
  and reduced write current start at the cylinder count, which the standard defines as
  disabled. Capped at 24 bits.
- **M6 08h caching**, table 156 p. 210, the standard's 10-byte body. WCE 0, RCD 0, prefetch 0.
- **M7 0Ah control**, table 96 p. 150. All zero: restricted reordering, no event notification.

CD-ROM pages (allowed set: table 267 p. 328):

- **M8 01h read error recovery**, table 273 p. 331. Parameter 00h (full recovery), 8 retries.
- **M9 0Dh CD-ROM parameters**, table 271 p. 330. 60 and 75 are given by the standard; the
  8-minute timer is PIONEER's default.
- **M10 0Eh audio control**, table 268 p. 328. Immed set (a choice). 75 blocks per second at
  2048-byte blocks or larger, in proportion for smaller ones. Ports 0 and 1 play channels 0
  and 1 at FFh, as PIONEER does. SCSI2 note 191 recommends a default of at most 25 % *if*
  volume controls exist; here the volume cannot be changed, so a low one would be permanent.

Left out on purpose: 07h verify (add it if VERIFY is implemented; HAWK and PIONEER have
it), 0Bh, 0Ch, 09h; 2Ah capabilities, which SCSI-2 leaves vendor-specific and PIONEER
offers only on its newest model; and any Apple-specific vendor page.
