# Clock chip and parameter RAM: behavior and where each rule comes from

For `rtc_model.hh`, and the no-device ADB case in `via.cc`.

## Documents

| Tag | Document |
|---|---|
| IM3 | Apple, *Inside Macintosh* Volume III, 1985, "The Real-Time Clock", pp. III-36 to III-38. <https://vintageapple.org/inside_o/pdf/Inside_Macintosh_Volume_III_1985.pdf> |
| IM85 | The February 1985 draft of the same chapter, used to check the scan of the command table. <https://archive.org/details/bitsavers_applemacInre198502_22173505> |
| IM2 | *Inside Macintosh* Volume II, 1985, chapter 13, from p. II-369. <https://vintageapple.org/inside_o/pdf/Inside_Macintosh_Volume_II_1985.pdf> |
| G2 | Apple, *Guide to the Macintosh Family Hardware*, 2nd ed., 1990, pp. 77 and 144-145. <https://archive.org/details/apple-guide-macintosh-family-hardware> |
| QB | "New Timepiece for a Classic Mac, Part 1", hobbyist write-up. Read as a prose summary with the listings left out. <https://www.quantulum.co.uk/blog/new-timepiece-for-a-classic-mac-part-1/> |
| XP | "Extended PRAM", okmij.org: a map of the 256 bytes found by watching the ROM traps. <https://okmij.org/ftp/xPRAM.html> |

Volume V (vintageapple.org) was searched and has nothing on the chip's protocol.
Apple's books do not describe the extended command. QB is the only source for it
here, and its author says he learned it from an open-source emulated RTC, then
checked it with a logic analyzer.

## Sourced behavior

| Behavior | Source |
|---|---|
| Data, clock, enable on VIA1 port B bits 0, 1, 2; enable active low | IM3 III-37, G2 Table 3-11 |
| High-order bit first, eight-bit groups | IM3 III-37 |
| Host sets a bit with the clock low, then raises the clock: the chip samples on the rise | IM3 III-37 (order of steps) |
| On a read the host lowers the clock, then reads: a new bit appears on each fall, the first on the fall after the command | IM3 III-37 (order of steps) |
| Raising enable aborts; a write of fewer than eight bits has no effect | IM3 III-37, III-38 |
| Bit 7 of a command: 1 read, 0 write | IM3 III-37 |
| Command table: seconds 0-3 (lowest byte first), test, write-protect, `z010aa01`, `z1aaaa01` | IM3 III-38, IM85 |
| Write-protect bit 7 set: no other register can be written, parameter RAM included; clear: all can | IM3 III-38 |
| Seconds since midnight, January 1, 1904, wrapping in 2040 | IM2 chapter 13, G2 p. 77 |
| Seconds registers can be written; the count goes on from there | IM3 III-38 |
| 256 bytes of parameter RAM | G2 p. 144 |
| Registers 4-7 mirror seconds 0-3 | QB |
| Extended command: registers $0E/$0F, i.e. `z0111aaa` with address bits 7:5, then a byte with address bits 4:0 in its bits 6:2, then the data | QB |
| Same read/write bit in the extended form; other bits of the second byte unused | QB |
| The original 20 bytes are at the same addresses in both forms | QB; XP |

**Where the original 20 bytes are.** Bits 6:2 of `z1aaaa01` are $10-$1F and of
`z010aa01` $08-$0B. QB says both forms reach them at the same addresses, so IM3's
bytes $00-$0F are at $10-$1F and $10-$13 at $08-$0B. XP agrees independently: its map
has 4 bytes at $08 that look like the last 4 of the regular PRAM and 16 at $10 that
look like the first 16.

**Conflicts between sources.** IM3 is followed in both.
- QB says write-protect bit 7 = 0 means protected. IM3 says 1.
- QB says the last two command bits are 10. IM3 says 01.

## Not found in a document: chosen here

- The last two bits of an ordinary command are ignored, not checked.
- The write takes effect at the clock rise of its eighth data bit.
- A seconds byte is taken when its read command ends. Writing one replaces that byte of
  the current count and does not restart the second under way.
- Write protect covers the extended writes too (IM3 says "any other register", before
  the extended form existed).
- Write protect is off in a new machine. PRAM is zero.
- After a transfer, with enable still low, the chip waits for another command.
- The chip stops driving at the clock rise after the eighth bit it sends. The VIA bit
  then keeps its last value; the pull-up QB mentions is not modeled.
- Reading the write-only registers gives $FF.
- The test register is accepted (if not protected) and has no effect. IM3 says bits 7:6
  disturb counting, but not how.
- The one-second interrupt stays where it was, in `via1_t::tick`; writing the seconds
  does not move it.

## ADB with no devices

From `adb.md`: line high with a command (its table of states); after a Talk, line low
with the first byte and from the third on, high with the second (O1); $FF as data (O2);
line high throughout a Listen; no flag on entering idle (O15); a change of state cancels
the flag still due; no autopoll notice, as nothing can answer. O1 is an open point
there, not a documented fact, so it is no firmer here.

One difference from O16: the line and the shift register change with the state, ahead
of the flag, not together with it. Software that waits for the flag sees no difference.

## Exposure to disallowed material

No source file of an emulator or OS driver was opened. Indirect exposure:

- Two web searches returned links to Linux and QEMU source and short summaries that
  mentioned them. The summaries said that Linux encodes the extended command as two
  bytes with the address scattered over them, with details from MAME/MESS, and that QEMU
  had fixed its decoding of PRAM and seconds commands. They gave no bit layout beyond
  QB's. None of those links was opened.
- QB's knowledge of the extended command comes from an emulated RTC (above).
- XP holds short listings that call the ROM traps `_ReadXPRam`/`_WriteXPRam`. A few lines
  were seen; they do not touch the chip and nothing was taken from them.
- The author is a language model, whose general training may have included such code.
  Nothing was knowingly reproduced from it.
