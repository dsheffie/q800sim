/* SPDX-License-Identifier: BSD-3-Clause */
/* Register model of DAFB, the built-in video controller of the Quadra 800: the
 * monitor sense lines, the vertical blank interrupt and the colour table.  The
 * other registers only hold what was written.  Written from a description of the
 * behaviour; behavior cross-referenced with QEMU's macfb. */
#ifndef __DAFB_HH__
#define __DAFB_HH__

#include <cstdint>

class dafb_t {
public:
  /* byte offsets in the 4 KB window */
  enum {
    VADDR1 = 0x0,
    VADDR2 = 0x4,
    CTRL1 = 0x8,
    CTRL2 = 0xc,
    SENSE = 0x1c,
    INTR_MASK = 0x104,
    INTR_STAT = 0x108,
    INTR_CLEAR = 0x10c,
    RESET = 0x200,
    LUT = 0x213
  };
  enum { INTR_VBL = 0x4 };
  static constexpr uint64_t VBL_NS = 16625800;   /* about 60.15 Hz */

  uint32_t read(uint32_t off, int size);
  void write(uint32_t off, int size, uint32_t v);
  /* Brings the model up to simulated time now, in ns. */
  void tick(uint64_t now);
  bool irq() const;
  uint64_t next_event_ns() const;

  template <class A> void ckpt(A &x) {
    x.io(regs);
    x.io(next_vbl);
    x.io(lut);
    x.io(lut_index);
  }

  uint32_t regs[0x400] = {};
  uint8_t lut[768] = {};     /* 256 entries of R, G, B */
  uint32_t lut_index = 0;    /* next byte of lut to write */
  /* The monitor's code, a 0 for each line it ties to ground.  6 is an Apple
   * 13-inch RGB.  Not checkpointed: it is configuration, not state. */
  uint8_t sense = 6;

private:
  uint64_t next_vbl = VBL_NS;
};

#endif
