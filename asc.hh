/* SPDX-License-Identifier: BSD-3-Clause */
/* Written from Apple's documents and the MESS wiki's description of the EASC;
 * behavior cross-referenced with QEMU (PROVENANCE.md). */
/* Apple's Enhanced Apple Sound Chip (EASC), playback side.  Written from
 * published descriptions; notes/asc_mode_page.md gives the source, or the reasoning where
 * there is none, for every rule (E..) named here. */
#ifndef __ASC_HH__
#define __ASC_HH__

#include <cstdint>
#include <functional>

struct asc_t {
  static constexpr uint32_t FIFO_BYTES = 1024;
  static constexpr uint32_t HALF_FIFO = FIFO_BYTES / 2;
  static constexpr uint32_t SAMPLE_HZ = 22257;
  /* Samples between interrupts while the chip runs with nothing to play (E12). */
  static constexpr uint32_t IDLE_SAMPLES = HALF_FIFO;

  struct channel_t {
    uint8_t data[FIFO_BYTES];
    uint32_t rd;      /* next byte to play */
    uint32_t count;   /* bytes held */
    uint8_t last;     /* the sample now on the output */
    bool pending;     /* an interrupt event nobody has acknowledged */
    uint8_t ext[0x20]; /* extended registers as written, +0xf00 or +0xf20 */
  };

  struct state_t {
    bool on;
    bool irq;
    bool running;     /* mode register */
    bool overflow;
    uint8_t volume;
    uint8_t play_rec; /* +0x80a, held only */
    uint8_t test;     /* +0x80f, held only */
    uint32_t idle;    /* samples output since both FIFOs ran dry */
    uint64_t base_ns; /* sample k of this second is due at base + (k+1)/rate */
    uint32_t sample;
    channel_t ch[2];  /* A left, B right */
  };

  state_t s{};
  std::function<void(int16_t, int16_t)> on_sample;

  asc_t() {
    reset();
  }
  void reset();
  uint8_t read(uint32_t off, uint64_t now);
  void write(uint32_t off, uint8_t v, uint64_t now);
  void tick(uint64_t now);
  uint64_t next_event_ns() const;

private:
  uint64_t due_ns(uint64_t samples_ahead) const;
  uint8_t status() const;
  uint8_t read_ext(uint32_t c, uint32_t reg) const;
  void clear_fifos();
  void update_irq();
  void play_one();
  void emit() const;
};

#endif
