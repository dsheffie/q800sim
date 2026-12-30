/* Written from Inside Macintosh Volume III (1985), "The Real-Time Clock", and
 * the prose of "New Timepiece for a Classic Mac, Part 1" (quantulum.co.uk);
 * notes/rtc.md has the source of each rule.
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * The Macintosh clock chip with 256 bytes of parameter RAM (343-0042). */
#ifndef __RTC_MODEL_HH__
#define __RTC_MODEL_HH__

#include <cstdint>

class rtc_model_t {
public:
  uint8_t pram[256] = {0};

  explicit rtc_model_t(uint32_t seconds) : base(seconds) {}

  /* the levels of the three lines after a change; enb_n is active low */
  void set_lines(bool enb_n, bool clk, bool data, uint64_t now_ns) {
    bool rise = clk and not last_clk;
    bool fall = last_clk and not clk;
    last_clk = clk;
    if(enb_n) {
      expect(COMMAND);
      return;
    }
    if(phase == READ_DATA) {
      /* the host reads a bit while the clock is low, so it changes on the fall */
      if(fall) {
        out = shift & 0x80;
        shift = static_cast<uint8_t>(shift << 1);
        nbits++;
      }
      if(rise and nbits == 8) {
        expect(COMMAND);
      }
    }
    else if(rise) {
      shift = static_cast<uint8_t>((shift << 1) | (data ? 1 : 0));
      nbits++;
      if(nbits == 8) {
        byte_received(now_ns);
      }
    }
  }

  /* the chip lets go of the data line except while it sends */
  bool driving() const { return phase == READ_DATA and nbits != 0; }
  bool data_out() const { return out; }

  template <class A> void ckpt(A &x) {
    x.io(pram); x.io(base); x.io(write_protect); x.io(last_clk); x.io(out);
    x.io(phase); x.io(shift); x.io(nbits); x.io(cmd);
  }

private:
  enum phase_t : uint8_t { COMMAND, EXT_ADDRESS, WRITE_DATA, READ_DATA };

  uint32_t base;               /* the count at simulated time 0 */
  bool write_protect = false;
  bool last_clk = false;
  bool out = false;            /* the bit being sent */
  phase_t phase = COMMAND;
  uint8_t shift = 0;
  uint8_t nbits = 0;
  uint16_t cmd = 0;            /* the command; an extended one has two bytes */

  void expect(phase_t p) {
    phase = p;
    nbits = 0;
  }

  /* z0111aaa: the top three bits of a PRAM address, the rest follow */
  static bool is_extended(uint8_t c) { return (c & 0x78) == 0x38; }

  uint32_t seconds(uint64_t now_ns) const {
    return base + static_cast<uint32_t>(now_ns / 1000000000ull);
  }

  void byte_received(uint64_t now_ns) {
    if(phase == COMMAND) {
      cmd = shift;
      if(is_extended(shift)) {
        expect(EXT_ADDRESS);
      }
      else {
        start_data(shift & 0x80, now_ns);
      }
    }
    else if(phase == EXT_ADDRESS) {
      bool read = cmd & 0x80;
      cmd = static_cast<uint16_t>((cmd << 8) | shift);
      start_data(read, now_ns);
    }
    else {
      write_register(shift, now_ns);
      expect(COMMAND);
    }
  }

  void start_data(bool read, uint64_t now_ns) {
    expect(read ? READ_DATA : WRITE_DATA);
    if(read) {
      shift = read_register(now_ns);
    }
  }

  /* Bits 6:2 of the last command byte are the register number. An extended
   * command puts three more bits above it. */
  bool extended() const { return cmd > 0xff; }
  uint8_t address() const {
    uint8_t low = (cmd >> 2) & 0x1f;
    return extended() ? static_cast<uint8_t>(((cmd >> 3) & 0xe0) | low) : low;
  }
  /* Registers $08-$0B and $10-$1F are the original 20 bytes, at the same
   * addresses in the 256. */
  bool is_pram() const {
    uint8_t r = address();
    return extended() or r >= 0x10 or (r & 0x1c) == 0x08;
  }

  uint8_t read_register(uint64_t now_ns) const {
    uint8_t r = address();
    if(is_pram()) {
      return pram[r];
    }
    if(r < 8) {
      return static_cast<uint8_t>(seconds(now_ns) >> (8 * (r & 3)));
    }
    return 0xff;               /* write-only: as the pulled-up line reads */
  }

  void write_register(uint8_t v, uint64_t now_ns) {
    uint8_t r = address();
    if(not extended() and r == 0x0d) {
      write_protect = v & 0x80;
    }
    else if(write_protect) {
      return;
    }
    else if(is_pram()) {
      pram[r] = v;
    }
    else if(r < 8) {
      int sh = 8 * (r & 3);
      uint32_t now = seconds(now_ns);
      base += ((now & ~(0xffu << sh)) | (static_cast<uint32_t>(v) << sh)) - now;
    }
    /* $0C, the test register: accepted, but its test modes are not modeled */
  }
};

#endif
