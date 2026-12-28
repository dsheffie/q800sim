#ifndef __ESCC_HH__
#define __ESCC_HH__
#include <cstdint>
#include <deque>
#include <functional>

/* Zilog 85C30 ESCC, register-compatible with qemu's escc.c (from ss10sim,
 * without its Sun keyboard and mouse). On the Quadra the two channels are
 * laid out with the bits swapped relative to a Sun: +0 B control, +2 A
 * control, +4 B data, +6 A data. chn[0] = B, chn[1] = A; channel A (the modem
 * port, Linux ttyS0) is the console. qemu's escc.c is under the MIT license:
 * THIRD_PARTY.md. */
class escc_t {
public:
  struct chn_t {
    uint8_t wregs[16] = {0};
    uint8_t rregs[16] = {0};
    uint32_t reg = 0;
    uint8_t rx = 0, tx = 0;
    bool rxint = false, txint = false;
    bool rxint_under_svc = false, txint_under_svc = false;
  };
  chn_t chn[2];
  bool irq = false;
  std::deque<uint8_t> console_in;   /* bytes waiting for channel A's receiver */
  std::function<void(uint8_t)> on_tx;   /* every byte channel A transmits */

  escc_t();
  template <class A> void ckpt(A &x) { x.io(chn); x.io(irq); x.io(console_in); }
  uint8_t read(uint32_t off);
  void write(uint32_t off, uint8_t v);
  void poll();                      /* feed console input when the receiver is free */

private:
  bool irq_chn(int c) const;
  void update_irq();
  void set_txint(int c);
  void set_rxint(int c);
  void clr_txint(int c);
  void clr_rxint(int c);
  bool can_receive(int c) const;
  void receive(int c, uint8_t v);
  void soft_reset(int c);
  void hard_reset(int c);
};

#endif
