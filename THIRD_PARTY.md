# Third-party code

q800sim is under the BSD 3-Clause License (`LICENSE`).  Where the ADB, clock, Ethernet, sound,
SCSI MODE SENSE and DAFB video code came from is in `PROVENANCE.md`.

## Parts under the MIT license

These contain code ported from, or closely following, the sources named here, whose
copyright and permission notices apply to those parts.

| Here | From | Copyright |
|---|---|---|
| `esp.cc`, `esp.hh` | QEMU `hw/scsi/esp.c` | (c) 2005-2006 Fabrice Bellard; (c) 2012 Herve Poussineau; (c) 2023 Mark Cave-Ayland |
| `escc.cc`, `escc.hh` | QEMU `hw/char/escc.c` | (c) 2003-2005 Fabrice Bellard |
| `via.cc`, `via.hh`: the 6522 | QEMU `hw/misc/mos6522.c` | (c) 2004-2007 Fabrice Bellard; (c) 2007 Jocelyn Mayer; (c) 2018 Mark Cave-Ayland |
| `q800.cc`, `q800.hh`: the memory map and interrupt wiring | QEMU `hw/m68k/q800.c` | no copyright line in the file |

### The MIT license

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
