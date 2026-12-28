/* SPDX-License-Identifier: BSD-3-Clause */
#include "dafb.hh"

static const uint32_t WINDOW_MASK = 0xfff;

static uint32_t low_bytes(uint32_t v, int size) {
  return size >= 4 ? v : (v & ((1u << (8 * size)) - 1));
}

uint32_t dafb_t::read(uint32_t off, int size) {
  off &= WINDOW_MASK;
  uint32_t v = regs[off >> 2];
  if((off & ~3u) == SENSE) {
    /* A line is at ground if either end pulls it there (a 0 bit), and the
     * register shows such a line as a 1. */
    v = (~v | ~static_cast<uint32_t>(sense)) & 7;
  }
  return low_bytes(v, size);
}

void dafb_t::write(uint32_t off, int size, uint32_t v) {
  off &= WINDOW_MASK;
  v = low_bytes(v, size);

  /* The colour table is a byte port inside the word at 0x210, whose other
   * offsets are an ordinary register. */
  if(off == LUT) {
    lut[lut_index] = static_cast<uint8_t>(v);
    lut_index = (lut_index + 1) % sizeof(lut);
    return;
  }

  switch(off & ~3u)
    {
    case INTR_CLEAR:
      regs[INTR_STAT >> 2] &= ~static_cast<uint32_t>(INTR_VBL);
      break;
    case RESET:
      regs[INTR_STAT >> 2] &= ~static_cast<uint32_t>(INTR_VBL);
      lut_index = 0;
      break;
    default:
      regs[off >> 2] = v;
      break;
    }
}

void dafb_t::tick(uint64_t now) {
  if(now >= next_vbl) {
    regs[INTR_STAT >> 2] |= INTR_VBL;
    /* Skip the periods already past, and stay on multiples of VBL_NS. */
    next_vbl += ((now - next_vbl) / VBL_NS + 1) * VBL_NS;
  }
}

bool dafb_t::irq() const {
  return (regs[INTR_STAT >> 2] & regs[INTR_MASK >> 2] & INTR_VBL) != 0;
}

uint64_t dafb_t::next_event_ns() const {
  return next_vbl;
}
