# ADB transceiver, keyboard and mouse: behavior and where each rule comes from

`Rn` is a rule a document states. `On` is a point the documents leave open, with the
choice made here. `adb.sv`, `adb_model.hh` and the bench use these names.

## Sources

| Tag | Document |
|---|---|
| G2 | Apple, *Guide to the Macintosh Family Hardware*, 2nd ed., 1990, chapters 2, 4, 8. <https://archive.org/details/apple-guide-macintosh-family-hardware> (OCR text) |
| G1 | The same chapter 8 in the earlier edition, scanned; used for figures and where the OCR of G2 is poor. <https://archive.org/details/macintosh-adb> |
| HW01 | Apple Technical Note HW01, *ADB - The Untold Story: Space Aliens Ate My Mouse*. <https://web.archive.org/web/20210321183851/https://developer.apple.com/library/archive/technotes/hw/hw_01.html> |
| IM | Apple, *Inside Macintosh: Devices*, chapter 5, ADB Manager. <https://developer.apple.com/library/archive/documentation/mac/pdf/Devices/ADB_Manager.pdf> |
| QA | Apple DTS Q&A Stack 4.0.5, "Devices & Hardware: Apple Desktop Bus". <https://spinsidemacintosh.neocities.org/qa405> |
| AN591 | Microchip AN591B, *Apple Desktop Bus*, 1997. Prose, tables and flowcharts only; not the listing in its appendix. <https://ww1.microchip.com/downloads/en/AppNotes/00591b.pdf> |
| BMOW | Big Mess o' Wires, "Understanding the ADB Service Request Signal", 2016 (captures described in prose; read as a summary). <https://www.bigmessowires.com/2016/03/30/understanding-the-adb-service-request-signal/> |
| 6522 | WDC W65C22 data sheet, shift register modes 011 and 111 (read as search excerpts). <https://www.westerndesigncenter.com/documentation/w65c22.pdf> |

Also read, with nothing taken that is not in the above: S. Lopaciuk, "Apple Desktop Bus
Protocol", 2021 (prose); the RetroTechWiki page "Apple Desktop Bus" (summary); the
Quadra 800/Centris developer note, which says nothing about the transceiver.

## Exposure to disallowed material

One web search returned a summary that paraphrased a Linux ADB driver, a mailing-list
patch and a QEMU commit message. No page behind it was opened. It said, in substance:
the interrupt line reports a bus timeout with the first (even) byte and a service
request with the first odd byte; software also reads it as end of packet; the byte
values 0x00 and 0xFF turn up at the end of a poll reply or on a timeout; a driver goes
from command to the even and odd states to idle.

- **O1 is affected.** The order chosen there, timeout then service request, is the one
  the summary gave. An argument from the documents alone follows in O1, but it was
  written after the summary had been seen, so it is not independent evidence.
- The byte values were not used: O2 rests on the idle level of the bus, and no 0x00
  is ever sent.
- The task statement itself listed the line's four meanings (timeout, service request,
  end of reply, autopoll data waiting) without saying which byte carries which.

## Transceiver

- **R1** The machine moves bytes through the VIA shift register; the transceiver drives
  the clock. G2 ch. 2 p. 75, Table 4-18 p. 179.
- **R2** States ST1:ST0: 0 start a new command, 1 data byte (even), 2 data byte (odd),
  3 idle; idle after reset. G2 Table 8-12 and text, p. 314.
- **R3** The machine puts the command in the shift register, then sets state 0. The VIA
  interrupts when the byte has been transferred. G2 p. 314.
- **R4** It then alternates states 1 and 2, one byte each. Listen: VIA to transceiver.
  Talk: transceiver to VIA. An interrupt follows every byte. G2 p. 314.
- **R5** After the last byte the machine sets state 0 (another command) or 3. G2 p. 314.
- **R6** In the VIA, eight external clocks set the SR flag, shifting in or out; shifting
  out rotates, so the register is unchanged after eight. 6522, modes 011 and 111.
- **R7** The interrupt line (port B bit 3, active low) says that "an ADB transaction is
  pending" (G2 ch. 4, p. 169) and goes to 0 for a service request (G2 pp. 325-326).
- **R8** State 0 aborts a partly executed command (G2 p. 314). A device that sees a new
  command before its Listen data drops the old one (G2 p. 316). A Listen therefore takes
  effect only at its second byte.

| State entered | Byte goes | SR flag | Interrupt line with the flag |
|---|---|---|---|
| 0 | VIA to transceiver | after one byte time | high |
| 1, 2 after Listen | VIA to transceiver | after one byte time | O1 |
| 1, 2 after Talk | transceiver to VIA | after one byte time | O1 |
| 3 | none | only on an autopoll notice (R19) | low |

## Commands

- **R9** Command byte: address in bits 7:4; bits 3:0 = 0000 SendReset (address ignored),
  0001 Flush, 10rr Listen, 11rr Talk, the rest reserved. G2 Table 8-13, p. 315.
- **R10** Talk: a device with nothing to send stays silent, but must answer register 3
  (G2 ch. 8, "Talk command"). Register 0 answers only with new data (HW01
  "Autopolling"; IM p. 5-18). Keyboard register 2 always answers: the documented way to
  set the LEDs reads it first (QA, "Using the LEDs"; IM, sample code). Registers that a
  device does not have stay silent.
- **R17** Flush clears one device's waiting input (G2 p. 316; IM p. 5-8). SendReset
  returns every device to its power-on state and clears its service request (G2 p. 316),
  with default address and handler ID (HW01 "Bus Initialization").
- **R18** Reserved commands do nothing.

## Keyboard (Apple Extended Keyboard, address 2)

- **R11** Register 0: bit 15 first key up, 14:8 its code, 7 second key up, 6:0 its code.
  G2 Table 8-10, p. 309. The reset key sends $7F7F down and $FFFF up. HW01 "Apple
  Keyboard Protocol"; G1 Figure 8-6.
- **R12** Handler ID 2 after reset, 3 also accepted. Under 3 the right Shift, Option and
  Control keys send $7B, $7C, $7D; under 2 they send the left codes $38, $3A, $36. G1
  Figure 8-6 and Table 8-7. Register 2: bits 14:6 = Delete, Caps Lock, Reset, Control,
  Shift, Option, Command, Num Lock/Clear, Scroll Lock (0 = down); bits 2:0 = LEDs
  (0 = on), the only bits a Listen changes. G2 Table 8-11, p. 310. Key codes from G1
  Figure 8-6; Scroll Lock is taken to be F14 ($6B), see O13.

## Register 3 and service request

- **R13** Bit 15 = 0, 14 exceptional event (1 if unused), 13 service request enable,
  12 = 0, 11:8 address, 7:0 handler ID. G2 Table 8-15, p. 322; IM Table 5-2. The enable
  is 1 after reset: BMOW's capture shows $62 and $69 as first bytes.
- **R14** Listen register 3, by handler ID in the data (G2 Table 8-17, p. 324; IM Table
  5-4): $FF self-test; $FE take the address if no collision was detected; $FD take it if
  the activator is pressed; $00 take address and enable bit. None of these is stored. Any
  other ID is stored if the device knows it and ignored if not (IM p. 5-12; HW01
  "Default addresses and handler IDs"). The collision flag clears at the next clean
  reply (G2 p. 324, "ADB collision detection").
- **R15** A device with data asks for service in the stop bit of any command not
  addressed to it, until it is served; bit 13 enables this. G2 ch. 8 "Service Request
  signal" and p. 326; AN591 "Command Routine" for "not addressed to it". HW01 differs: it
  would also let the addressed device ask if data is left. The next command or poll shows
  the request in either case.

## Mouse (Apple Standard Mouse, address 3)

- **R16** Register 0: bit 15 = 0 button down, 14:8 Y counts (positive down), 7 = 1,
  6:0 X counts (positive right). G1 Table 8-3. Handler ID 1 after reset (100 counts per
  inch), 2 also accepted (200). G1, note after Table 8-3. The counts come from the host
  and are not scaled by the handler ID. The extended protocol, ID 4, is refused.

## Autopoll and time

- **R19** In idle the transceiver repeats the last Talk by itself, every 11 ms (G2
  p. 314, pp. 325-326). When a device answers, the VIA's SR flag is set (G2 ch. 8 "ADB
  communications"); on a service request the interrupt line goes low (same place). The
  machine then fetches the reply through states 1 and 2 as for any Talk.
- **R20** Bit cell 100 us (G2 Table 8-14, p. 319), eight bits = 800 us = 626.7 ticks of
  783360 Hz: `BYTE_TICKS` = 627. See O14.
- **R21** 11 ms = 8616.96 ticks: `POLL_TICKS` = 8617. HW01 mentions up to 150 polls a
  second on other hosts.

## Open points

The first six decide whether real Mac software works. **None is confirmed by a
document, and none has been tried with a Mac ROM.**

- **O1 Which byte carries which meaning of the interrupt line.** No allowed source says.
  Choice: byte 0 low = nobody answered; byte 1 low = service request; byte 2 and later
  low = the reply is over. For a Listen, byte 0 and bytes from 2 on are high, byte 1
  shows a service request. Argument: one line can carry one fact per byte. Whether a
  reply exists must be known before its first byte is used. A register has at least two
  bytes, so "is there more" is first a question at the third. That leaves byte 1 for the
  service request. *Compromised, see "Exposure".*
- **O2 Bytes sent when there is no data** (timeout, past the end). Choice: $FF, since the
  idle bus is high (G2 ch. 8, Table 8-1: pulled up to +5 V).
- **O3 The line on an autopoll notice.** G2 gives the SR flag for data and the line for a
  service request; ch. 2 says a service request interrupts the CPU, and port B bit 3
  alone cannot. Choice: both together in both cases, following "transaction is pending"
  (R7). The machine tells them apart by O1.
- **O4 The byte delivered with a notice.** G2 says only that "ADB data" is received.
  Choice: the Talk command being repeated, which names the device. It is not a data
  byte: the reply starts afresh at state 1. If the ROM takes this byte as reply data,
  this is the thing to change.
- **O5 When a polled report leaves the device.** A real transceiver would hold it.
  Choice: it stays in the device until the machine enters state 1, and the notice repeats
  every period until then.
- **O6 What is polled.** G2 has "the last Talk command", HW01 and G2 pp. 325-326 have
  "Talk register 0". Choice: register 0 at the address of the last Talk, whatever its
  register. Repeating a Talk of register 2 or 3 would raise a notice at every poll, since
  those always answer. Before the first Talk nothing is polled, although G2 names address
  3 as the default active device: there it is the ADB Manager that sends the first Talk.
- **O7 Data of a Talk the machine abandons.** Choice: a report is taken only when the
  machine enters the first data state, so none is lost.
- **O8 State 0 or Listen data while the VIA shifts in.** Nothing drives the line. Choice:
  the transceiver reads $FF.
- **O9 Bytes sent while the VIA shifts out.** By R6 the register keeps its value.
  `adb.sv` checks `sr_out` in the cycle it would load. The C++ interface gives the mode
  only in `state()`, so the caller must drop `poll()`'s write to `sr` when its VIA is
  shifting out; otherwise a notice between the machine's write of a command and its
  change to state 0 would destroy the command.
- **O10 "No second key" in keyboard register 0.** Not defined. Choice: $FF. One key goes
  in each reply, as the host interface offers one at a time.
- **O11 Self-test and activator.** Self-test changes nothing; there is no activator, so
  $FD never moves a device.
- **O12 Collisions and the address field.** HW01 and IM ask for a random address in a
  Talk register 3 reply, to make collisions visible. BMOW's capture has the keyboard
  answering with its real address, 2, and the mouse with 9. Choice: the real address, and
  the keyboard always wins when both devices share one; the mouse keeps its data and its
  collision flag is set.
- **O13 Keyboard register 2 details.** Its key bits follow the keys as they are sent or
  flushed, not as they arrive from the host. Left and right keys share a bit, so
  releasing one of two held Shift keys shows Shift up. Reserved bits read 1. F14 as
  Scroll Lock is not stated for register 2. After SendReset all keys read as up.
- **O14 How long the machine waits for a byte.** The clock rate between transceiver and
  VIA is not published, and a command takes longer on the bus: 800 + 65 + 800 + 100 us,
  plus up to 260 us before the reply. Choice: every byte, command or data, takes the
  800 us of its eight bit cells.
- **O15 Flag on entering idle.** No byte moves, so none is raised.
- **O16 Line between bytes.** It goes high at every change of state and takes its new
  value with the next flag.
- **O17 Flush and the host's queue.** One waiting report is dropped per device; what the
  host has queued behind it is not reachable from here.

## Integration notes

- Commands and data act on the devices in the cycle ST changes; the machine sees the
  result with the flag. A change of ST before the flag cancels that flag. A `tick` in the
  same cycle as `change` is not counted.
- The interrupt line's register is outside the block and must come out of reset high.
- `ev_taken` resets to 0. If the host's `ev` is not reset with it, a stale report may
  appear once; a SendReset drops it.
- In C++, call `poll()` after every `tick()`: it delivers every byte, not only autopoll's.
  Mouse counts outside -64..63 saturate. All four `std::function` members must be set.
