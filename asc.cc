/* SPDX-License-Identifier: BSD-3-Clause */
/* Written from Apple's documents and the MESS wiki's description of the EASC;
 * behavior cross-referenced with QEMU (PROVENANCE.md). */
#include "asc.hh"

#include <algorithm>
#include <cstring>

static const uint64_t NS_PER_SECOND = 1000000000;
static const uint8_t SILENCE = 0x80; /* offset binary zero */

/* Chip registers. */
static const uint32_t REG_VERSION = 0x800;
static const uint32_t REG_MODE = 0x801;
static const uint32_t REG_OVERFLOW = 0x802;
static const uint32_t REG_CLEAR = 0x803;
static const uint32_t REG_STATUS = 0x804;
static const uint32_t REG_VOLUME = 0x806;
static const uint32_t REG_CLOCK = 0x807;
static const uint32_t REG_PLAY_REC = 0x80a;
static const uint32_t REG_TEST = 0x80f;
static const uint32_t REG_EXT = 0xf00;
static const uint32_t REG_EXT_END = 0xf40;

/* Extended registers, relative to their channel's block. */
static const uint32_t EXT_WRITE_PTR = 0x00;
static const uint32_t EXT_READ_PTR = 0x02;
static const uint32_t EXT_INCREMENT = 0x04;
static const uint32_t EXT_LEFT_VOL = 0x06;
static const uint32_t EXT_RIGHT_VOL = 0x07;
static const uint32_t EXT_FIFO_CTL = 0x08;
static const uint32_t EXT_IRQ_CTL = 0x09;
static const uint32_t EXT_FILTER = 0x10;
static const uint32_t FILTER_BYTES = 8;

static const uint8_t default_filter[FILTER_BYTES] = {
  0x00, 0x00, 0x00, 0x3c, 0xcc, 0x73, 0xc9, 0x62
};

void asc_t::reset() {
  const bool on = s.on;
  s = state_t{};
  s.on = on;
  s.volume = 0xe0;
  for(uint32_t c = 0; c < 2; c++) {
    channel_t &ch = s.ch[c];
    ch.last = SILENCE;
    /* Software written for the plain ASC never touches the extended
     * registers, so they must come up as stereo, full level, interrupting. */
    ch.ext[c == 0 ? EXT_LEFT_VOL : EXT_RIGHT_VOL] = 0xff;
    ch.ext[EXT_IRQ_CTL] = 1;
    memcpy(&ch.ext[EXT_FILTER], default_filter, FILTER_BYTES);
  }
}

/* When the given number of further samples will have been played.  Counting in
 * samples from the start of a second keeps the rate free of rounding drift. */
uint64_t asc_t::due_ns(uint64_t samples_ahead) const {
  return s.base_ns + (s.sample + samples_ahead) * NS_PER_SECOND / SAMPLE_HZ;
}

/* Bits 0 and 1 for A, 2 and 3 for B: down to half, and full or empty (E8). */
uint8_t asc_t::status() const {
  uint8_t v = 0;
  for(uint32_t c = 0; c < 2; c++) {
    const uint32_t count = s.ch[c].count;
    if(count <= HALF_FIFO) {
      v |= 1u << (2 * c);
    }
    if(count == 0 || count == FIFO_BYTES) {
      v |= 2u << (2 * c);
    }
  }
  return v;
}

void asc_t::update_irq() {
  s.irq = false;
  for(const channel_t &ch : s.ch) {
    if(ch.pending && (ch.ext[EXT_IRQ_CTL] & 1)) {
      s.irq = true;
    }
  }
}

void asc_t::clear_fifos() {
  for(channel_t &ch : s.ch) {
    ch.rd = 0;
    ch.count = 0;
    ch.pending = false;
  }
  s.overflow = false;
  s.idle = 0;
}

void asc_t::emit() const {
  int32_t out[2] = {0, 0};
  for(const channel_t &ch : s.ch) {
    /* Compressed data is not decoded; silence is kinder than noise (E15). */
    const bool compressed = (ch.ext[EXT_FIFO_CTL] & 0x80) != 0;
    const int32_t v = compressed ? 0 : (ch.last - SILENCE) * 256;
    out[0] += v * ch.ext[EXT_LEFT_VOL] / 255;
    out[1] += v * ch.ext[EXT_RIGHT_VOL] / 255;
  }
  for(int32_t &v : out) {
    v = std::clamp(v, -32768, 32767) * (s.volume >> 5) / 7;
  }
  on_sample(static_cast<int16_t>(out[0]), static_cast<int16_t>(out[1]));
}

void asc_t::play_one() {
  const bool was_dry = s.ch[0].count == 0 && s.ch[1].count == 0;
  for(channel_t &ch : s.ch) {
    if(ch.count == 0) {
      continue; /* the output holds the last sample (E11) */
    }
    ch.last = ch.data[ch.rd];
    ch.rd = (ch.rd + 1) % FIFO_BYTES;
    ch.count--;
    if(ch.count == HALF_FIFO || ch.count == 0) {
      ch.pending = true;
    }
  }
  /* Nothing left to cross a threshold, yet a player may still be waiting for
   * its next interrupt: keep the half-buffer rhythm going (E12). */
  if(was_dry) {
    s.idle++;
    if(s.idle == IDLE_SAMPLES) {
      s.idle = 0;
      s.ch[0].pending = true;
      s.ch[1].pending = true;
    }
  }
  if(on_sample) {
    emit();
  }
}

void asc_t::tick(uint64_t now) {
  if(!s.on || !s.running) {
    return;
  }
  while(due_ns(1) <= now) {
    play_one();
    s.sample++;
    if(s.sample == SAMPLE_HZ) {
      s.sample = 0;
      s.base_ns += NS_PER_SECOND;
    }
  }
  update_irq();
}

/* Samples only matter to the outside when they can raise the interrupt, so
 * the owner need not wake for each one. */
uint64_t asc_t::next_event_ns() const {
  if(!s.on || !s.running) {
    return UINT64_MAX;
  }
  uint32_t ahead = IDLE_SAMPLES - s.idle;
  if(s.ch[0].count != 0 || s.ch[1].count != 0) {
    ahead = FIFO_BYTES;
    for(const channel_t &ch : s.ch) {
      if(ch.count > HALF_FIFO) {
        ahead = std::min(ahead, ch.count - HALF_FIFO);
      }
      else if(ch.count != 0) {
        ahead = std::min(ahead, ch.count);
      }
    }
  }
  return due_ns(ahead);
}

uint8_t asc_t::read_ext(uint32_t c, uint32_t reg) const {
  const channel_t &ch = s.ch[c];
  const uint32_t wr = (ch.rd + ch.count) % FIFO_BYTES;
  switch(reg)
    {
    case EXT_WRITE_PTR:     return static_cast<uint8_t>(wr >> 8);
    case EXT_WRITE_PTR + 1: return static_cast<uint8_t>(wr);
    case EXT_READ_PTR:      return static_cast<uint8_t>(ch.rd >> 8);
    case EXT_READ_PTR + 1:  return static_cast<uint8_t>(ch.rd);
    default:                return ch.ext[reg];
    }
}

uint8_t asc_t::read(uint32_t off, uint64_t now) {
  if(!s.on) {
    return 0;
  }
  tick(now);
  off &= 0xfff;
  if(off < REG_VERSION) {
    /* Any address in the window takes the FIFO's next byte. */
    channel_t &ch = s.ch[off / FIFO_BYTES];
    if(ch.count == 0) {
      return SILENCE;
    }
    const uint8_t v = ch.data[ch.rd];
    ch.rd = (ch.rd + 1) % FIFO_BYTES;
    ch.count--;
    return v;
  }
  if(off >= REG_EXT && off < REG_EXT_END) {
    return read_ext((off - REG_EXT) / 0x20, off % 0x20);
  }
  switch(off)
    {
    case REG_VERSION:  return 0xb0;
    case REG_MODE:     return s.running ? 1 : 0;
    case REG_OVERFLOW: return s.overflow ? 0x80 : 0;
    case REG_STATUS:
      {
        /* Reading acknowledges the interrupt; the bits stay live (E9). */
        const uint8_t v = status();
        s.ch[0].pending = false;
        s.ch[1].pending = false;
        update_irq();
        return v;
      }
    case REG_VOLUME:   return s.volume;
    case REG_CLOCK:    return 0x03;
    case REG_PLAY_REC: return s.play_rec;
    case REG_TEST:     return s.test;
    default:           return 0;
    }
}

void asc_t::write(uint32_t off, uint8_t v, uint64_t now) {
  if(!s.on) {
    return;
  }
  tick(now);
  off &= 0xfff;
  if(off < REG_VERSION) {
    channel_t &ch = s.ch[off / FIFO_BYTES];
    if(ch.count == FIFO_BYTES) {
      s.overflow = true;
      return;
    }
    ch.data[(ch.rd + ch.count) % FIFO_BYTES] = v;
    ch.count++;
    s.idle = 0;
    if(ch.count > HALF_FIFO) {
      ch.pending = false; /* it has been refilled, so the request is met */
      update_irq();
    }
    return;
  }
  if(off >= REG_EXT && off < REG_EXT_END) {
    const uint32_t reg = off % 0x20;
    if(reg >= EXT_INCREMENT) {
      s.ch[(off - REG_EXT) / 0x20].ext[reg] = v;
      update_irq();
    }
    return;
  }
  switch(off)
    {
    case REG_MODE:
      if((v & 1) && !s.running) {
        s.base_ns = now;
        s.sample = 0;
        s.idle = 0;
      }
      s.running = (v & 1) != 0;
      break;
    case REG_CLEAR:
      if(v & 0x80) {
        clear_fifos();
        update_irq();
      }
      break;
    case REG_VOLUME:
      s.volume = v & 0xe0;
      break;
    case REG_PLAY_REC:
      s.play_rec = v;
      break;
    case REG_TEST:
      s.test = v;
      break;
    default:
      break;
    }
}
