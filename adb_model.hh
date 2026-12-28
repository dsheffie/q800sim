/* Written from Apple's Guide to the Macintosh Family Hardware, Technical Note
 * HW01 and Inside Macintosh; behavior cross-referenced with QEMU (PROVENANCE.md). */
/* SPDX-License-Identifier: BSD-3-Clause
 *
 * Macintosh ADB transceiver, keyboard and mouse: the C++ twin of adb.sv.
 * "Rn" and "On" are the rules and open points of notes/adb.md.
 *
 * All four std::function members must be set before use.  A real VIA ignores
 * what the transceiver sends while its shift register is shifting out, and
 * only the caller knows the VIA's present mode: it must drop poll()'s write to
 * sr in that case (O9). */
#ifndef __ADB_MODEL_HH__
#define __ADB_MODEL_HH__

#include <cstdint>
#include <functional>

class adb_model_t {
public:
  static constexpr int BYTE_TICKS = 627;   // 8 bit cells of 100 us, R20
  static constexpr int POLL_TICKS = 8617;  // 11 ms, R21

  std::function<bool(uint8_t &code)> key;
  std::function<bool(int &dx, int &dy, bool &down)> mouse;
  std::function<bool()> key_waits, mouse_waits;

  adb_model_t() {
    reset();
  }

  void reset() {
    cmd = 0;
    poll_valid = 0;
    poll_addr = 0;
    idle = 1;
    idx = 0;
    timer = POLL_TICKS;
    hold = 0xff;
    srq = 0;
    out = 0xff;
    low = 0;
    load = 1;
    due = 0;
    reset_devices();
  }

  // one 783360 Hz tick; true: a byte is finished, set the SR flag
  bool tick() {
    if(timer == 0) {
      return false;
    }
    timer--;
    if(timer != 0) {
      return false;
    }
    due = 1;
    if(not idle) {
      return true;
    }
    /* the repeated Talk: only say that an answer or a service request waits.
     * The report stays in the device until the machine comes for it (R19) */
    timer = POLL_TICKS;
    bool found = is_talk() and (key_replies() or mouse_replies() or service_request());
    out = cmd;
    load = found;
    low = found;
    return found;
  }

  // hands over what the last tick() finished
  void poll(uint8_t &sr, bool &int_line) {
    if(due) {
      if(load) {
        sr = static_cast<uint8_t>(out);
      }
      int_line = not low;
      due = 0;
    }
  }

  // the machine changed ST1:ST0
  void state(int st, bool sr_out, uint8_t &sr, bool &int_line) {
    // an undriven line reads as ones (O8)
    int in = sr_out ? sr : 0xff;
    int byte = idx;
    idle = st == 3;
    timer = idle ? POLL_TICKS : BYTE_TICKS;
    load = idle or not sr_out;
    idx = 0;
    out = 0xff;
    low = 0;
    due = 0;
    int_line = true;
    if(st == 0) {
      command(in);
    }
    else if(idle) {
      cmd = poll_valid ? ((poll_addr << 4) | 0xc) : 0;
    }
    else {
      data(byte, in);
    }
  }

  template<class A> void ckpt(A &x) {
    x.io(cmd);
    x.io(poll_valid);
    x.io(poll_addr);
    x.io(idle);
    x.io(idx);
    x.io(timer);
    x.io(hold);
    x.io(srq);
    x.io(out);
    x.io(low);
    x.io(load);
    x.io(due);
    x.io(k_addr);
    x.io(k_en);
    x.io(k_id);
    x.io(m_addr);
    x.io(m_en);
    x.io(m_id);
    x.io(m_lost);
    x.io(leds);
    x.io(mods);
  }

private:
  // transceiver
  int cmd;         // command the data states belong to; idle: the repeated Talk
  int poll_valid;  // a Talk has been sent since reset
  int poll_addr;   // address of the last Talk
  int idle;
  int idx;         // data byte: 0, 1, 2 = any later one
  int timer;
  int hold;        // Listen: the first byte; Talk: the second
  int srq;
  int out;         // byte to deliver
  int low;         // interrupt line low with it
  int load;
  int due;         // tick() finished a byte that poll() has not delivered
  // keyboard
  int k_addr, k_en, k_id;
  // mouse; m_lost: it lost its last collision
  int m_addr, m_en, m_id, m_lost;
  int leds;
  int mods;        // keyboard register 2 bits 14:6, in place, 0 = down

  bool is_talk() const {
    return ((cmd >> 2) & 3) == 3;
  }
  bool is_listen() const {
    return ((cmd >> 2) & 3) == 2;
  }
  // R10: register 0 answers only with news; registers 2 and 3 always answer
  bool key_replies() {
    int r = cmd & 3;
    return is_talk() and (cmd >> 4) == k_addr and
      (r == 2 or r == 3 or (r == 0 and key_waits()));
  }
  bool mouse_replies() {
    int r = cmd & 3;
    return is_talk() and (cmd >> 4) == m_addr and
      (r == 3 or (r == 0 and mouse_waits()));
  }
  // R15: only a device that is not the one addressed asks for service
  bool service_request() {
    return (k_en and (cmd >> 4) != k_addr and key_waits()) or
      (m_en and (cmd >> 4) != m_addr and mouse_waits());
  }

  void reset_devices() {
    k_addr = 2;
    k_en = 1;
    k_id = 2;
    m_addr = 3;
    m_en = 1;
    m_id = 1;
    m_lost = 0;
    leds = 7;
    mods = 0x7fc0;
  }

  void command(int in) {
    cmd = in;
    if(is_talk()) {
      poll_valid = 1;
      poll_addr = in >> 4;
    }
    bool send_reset = (in & 0xf) == 0, flush = (in & 0xf) == 1;
    // R17: a waiting report is dropped as if it had been sent
    if((send_reset or (flush and (in >> 4) == k_addr)) and key_waits()) {
      take_key();
    }
    if((send_reset or (flush and (in >> 4) == m_addr)) and mouse_waits()) {
      take_mouse();
    }
    if(send_reset) {
      reset_devices();
    }
  }

  void data(int byte, int in) {
    idx = (byte == 0) ? 1 : 2;
    if(byte == 0) {
      srq = service_request();
      bool k = key_replies(), m = mouse_replies();
      // two devices at one address: the keyboard wins (O12); no device: ones
      int reply = k ? key_register() : m ? mouse_register() : 0xffff;
      if(m) {
        m_lost = k;
      }
      hold = is_listen() ? in : (reply & 0xff);
      out = reply >> 8;
      low = not is_listen() and not k and not m;
    }
    else if(byte == 1) {
      if(is_listen()) {
        listen(in);
      }
      else {
        out = hold;
      }
      low = srq;
    }
    else {
      low = not is_listen();
    }
  }

  void listen(int lo) {
    int r = cmd & 3;
    bool k = (cmd >> 4) == k_addr, m = (cmd >> 4) == m_addr;
    if(r == 2 and k) {
      leds = lo & 7;
    }
    if(r == 3 and k) {
      set_register3(lo, false, k_addr, k_en, k_id, 2, 3);
    }
    if(r == 3 and m) {
      set_register3(lo, m_lost, m_addr, m_en, m_id, 1, 2);
    }
  }

  // R14: id_a and id_b are the handler IDs the device knows
  void set_register3(int lo, bool lost, int &addr, int &en, int &id, int id_a, int id_b) {
    if(lo == 0x00 or (lo == 0xfe and not lost)) {
      addr = hold & 0xf;
    }
    if(lo == 0x00) {
      en = (hold >> 5) & 1;
    }
    if(lo == id_a or lo == id_b) {
      id = lo;
    }
  }

  // takes the key from the host and keeps register 2 in step with it
  int take_key() {
    uint8_t code = 0;
    key(code);
    int c = code & 0x7f, bit = 0;
    switch(c)
      {
      case 0x33: bit = 1 << 14; break;             // Delete
      case 0x39: bit = 1 << 13; break;             // Caps Lock
      case 0x7f: bit = 1 << 12; break;             // Reset
      case 0x36: case 0x7d: bit = 1 << 11; break;  // Control
      case 0x38: case 0x7b: bit = 1 << 10; break;  // Shift
      case 0x3a: case 0x7c: bit = 1 << 9; break;   // Option
      case 0x37: bit = 1 << 8; break;              // Command
      case 0x47: bit = 1 << 7; break;              // Num Lock/Clear
      case 0x6b: bit = 1 << 6; break;              // Scroll Lock
      default: break;
      }
    mods = (code & 0x80) ? (mods | bit) : (mods & ~bit);
    return code;
  }

  int take_mouse() {
    int dx = 0, dy = 0;
    bool down = false;
    mouse(dx, dy, down);
    // seven bits a direction: saturate rather than turn the motion around
    dx = dx < -64 ? -64 : dx > 63 ? 63 : dx;
    dy = dy < -64 ? -64 : dy > 63 ? 63 : dy;
    return (down ? 0 : 0x8000) | ((dy & 0x7f) << 8) | 0x80 | (dx & 0x7f);
  }

  int key_register() {
    int r = cmd & 3;
    if(r == 0) {
      int code = take_key(), up = code & 0x80, c = code & 0x7f;
      // R11: the reset key fills both halves; else no second key is $FF (O10)
      int second = (c == 0x7f) ? code : 0xff;
      // R12: handler ID 3 tells the right modifier keys from the left ones
      if(k_id != 3) {
        c = (c == 0x7b) ? 0x38 : (c == 0x7c) ? 0x3a : (c == 0x7d) ? 0x36 : c;
      }
      return ((up | c) << 8) | second;
    }
    if(r == 2) {
      return 0x8038 | mods | leds;
    }
    return register3(k_en, k_addr, k_id);
  }

  int mouse_register() {
    return (cmd & 3) == 0 ? take_mouse() : register3(m_en, m_addr, m_id);
  }

  static int register3(int en, int addr, int id) {
    return 0x4000 | (en << 13) | (addr << 8) | id;
  }
};

#endif
