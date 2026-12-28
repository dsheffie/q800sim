/* Zilog 85C30 ESCC (see escc.hh); the state machine follows qemu's escc.c,
 * reimplemented in ss10sim and carried over here. qemu's is under the MIT
 * license: THIRD_PARTY.md. */
#include <cstdio>
#include "escc.hh"

enum { W_CMD = 0, W_INTR = 1, W_IVEC = 2, W_RXCTRL = 3, W_TXCTRL1 = 4, W_TXCTRL2 = 5,
       W_SYNC1 = 6, W_SYNC2 = 7, W_TXBUF = 8, W_MINTR = 9, W_MISC1 = 10, W_CLOCK = 11,
       W_BRGLO = 12, W_BRGHI = 13, W_MISC2 = 14, W_EXTINT = 15 };
enum { R_STATUS = 0, R_SPEC = 1, R_IVEC = 2, R_INTR = 3, R_IVEC2 = 4, R_TXCTRL1 = 5,
       R_BC = 6, R_RXBUF = 8, R_RXCTRL = 9, R_MISC = 10, R_MISC1 = 11, R_BRGLO = 12,
       R_BRGHI = 13, R_MISC1I = 14, R_EXTINT = 15 };

static const uint8_t STATUS_RXAV = 0x01, STATUS_TXEMPTY = 0x04, STATUS_DCD = 0x08;
static const uint8_t STATUS_SYNC = 0x10, STATUS_CTS = 0x20, STATUS_TXUNDRN = 0x40, STATUS_BRK = 0x80;
static const uint8_t SPEC_ALLSENT = 0x01, SPEC_BITS8 = 0x06;
static const uint8_t INTR_TXINT = 0x02, INTR_PAR_SPEC = 0x04, INTR_RXMODEMSK = 0x18;
static const uint8_t INTR_RXINT1ST = 0x08, INTR_RXINTALL = 0x10, INTR_WTRQ_TXRX = 0x20;
static const uint8_t INTR_TXINTB = 0x02, INTR_RXINTB = 0x04, INTR_TXINTA = 0x10, INTR_RXINTA = 0x20;
static const uint8_t MINTR_VIS = 0x01, MINTR_NV = 0x02, MINTR_STATUSHI = 0x10, MINTR_SOFTIACK = 0x20;
static const uint8_t MINTR_RST_MASK = 0xc0, MINTR_RST_B = 0x40, MINTR_RST_A = 0x80;
static const uint8_t IVEC_TXINTB = 0x00, IVEC_LONOINT = 0x06, IVEC_LORXINTA = 0x0c, IVEC_LORXINTB = 0x04;
static const uint8_t IVEC_LOTXINTA = 0x08, IVEC_HINOINT = 0x60, IVEC_HIRXINTA = 0x30, IVEC_HIRXINTB = 0x20;
static const uint8_t IVEC_HITXINTA = 0x10;
static const uint8_t EXTINT_BRKINT = 0x80;
static const int CHN_B = 0, CHN_A = 1;

escc_t::escc_t() {
  for (int c = 0; c < 2; c++) {
    hard_reset(c);
    chn[c].rregs[R_STATUS] |= STATUS_TXEMPTY | STATUS_DCD | STATUS_CTS;
  }
}

bool escc_t::irq_chn(int c) const {
  const chn_t &s = chn[c];
  uint8_t rxmode = s.wregs[W_INTR] & INTR_RXMODEMSK;
  return ((s.wregs[W_INTR] & INTR_TXINT) && s.txint) ||
         ((rxmode == INTR_RXINT1ST || rxmode == INTR_RXINTALL) && s.rxint) ||
         ((s.wregs[W_EXTINT] & EXTINT_BRKINT) && (s.rregs[R_STATUS] & STATUS_BRK));
}

void escc_t::update_irq() { irq = irq_chn(0) || irq_chn(1); }

void escc_t::set_txint(int c) {
  chn_t &s = chn[c], &o = chn[c ^ 1];
  s.txint = true;
  if (s.rxint_under_svc) return;
  s.txint_under_svc = true;
  bool hi = s.wregs[W_MINTR] & MINTR_STATUSHI;
  if (c == CHN_A) {
    if (s.wregs[W_INTR] & INTR_TXINT) s.rregs[R_INTR] |= INTR_TXINTA;
    o.rregs[R_IVEC] = hi ? IVEC_HITXINTA : IVEC_LOTXINTA;
  } else {
    s.rregs[R_IVEC] = IVEC_TXINTB;
    if (s.wregs[W_INTR] & INTR_TXINT) o.rregs[R_INTR] |= INTR_TXINTB;
  }
  update_irq();
}

void escc_t::set_rxint(int c) {
  chn_t &s = chn[c], &o = chn[c ^ 1];
  bool hi = s.wregs[W_MINTR] & MINTR_STATUSHI;
  s.rxint = true;
  s.rxint_under_svc = true;
  if (c == CHN_A) {
    s.rregs[R_INTR] |= INTR_RXINTA;
    o.rregs[R_IVEC] = hi ? IVEC_HIRXINTA : IVEC_LORXINTA;
  } else {
    o.rregs[R_INTR] |= INTR_RXINTB;
    s.rregs[R_IVEC] = hi ? IVEC_HIRXINTB : IVEC_LORXINTB;
  }
  update_irq();
}

void escc_t::clr_txint(int c) {
  chn_t &s = chn[c], &o = chn[c ^ 1];
  bool hi = s.wregs[W_MINTR] & MINTR_STATUSHI;
  s.txint = false;
  s.txint_under_svc = false;
  if (c == CHN_A) {
    o.rregs[R_IVEC] = hi ? IVEC_HINOINT : IVEC_LONOINT;
    s.rregs[R_INTR] &= ~INTR_TXINTA;
  } else {
    o.rregs[R_INTR] &= ~INTR_TXINTB;
    s.rregs[R_IVEC] = hi ? IVEC_HINOINT : IVEC_LONOINT;
  }
  if (s.rxint) set_rxint(c);
  update_irq();
}

void escc_t::clr_rxint(int c) {
  chn_t &s = chn[c], &o = chn[c ^ 1];
  bool hi = s.wregs[W_MINTR] & MINTR_STATUSHI;
  s.rxint = false;
  s.rxint_under_svc = false;
  if (c == CHN_A) {
    o.rregs[R_IVEC] = hi ? IVEC_HINOINT : IVEC_LONOINT;
    s.rregs[R_INTR] &= ~INTR_RXINTA;
  } else {
    s.rregs[R_IVEC] = hi ? IVEC_HINOINT : IVEC_LONOINT;
    o.rregs[R_INTR] &= ~INTR_RXINTB;
  }
  if (s.txint) set_txint(c);
  update_irq();
}

bool escc_t::can_receive(int c) const {
  const chn_t &s = chn[c];
  return (s.wregs[W_RXCTRL] & 0x01) && !(s.rregs[R_STATUS] & STATUS_RXAV);
}

void escc_t::receive(int c, uint8_t v) {
  chn_t &s = chn[c];
  s.rregs[R_STATUS] |= STATUS_RXAV;
  s.rx = v;
  set_rxint(c);
}

void escc_t::poll() {
  if (!console_in.empty() && can_receive(CHN_A)) {
    receive(CHN_A, console_in.front());
    console_in.pop_front();
  }
}

void escc_t::soft_reset(int c) {
  chn_t &s = chn[c];
  s.reg = 0;
  s.rx = s.tx = 0;
  s.rxint = s.txint = false;
  s.rxint_under_svc = s.txint_under_svc = false;
  s.wregs[W_CMD] = 0;
  s.wregs[W_INTR] &= INTR_PAR_SPEC | INTR_WTRQ_TXRX;
  s.wregs[W_RXCTRL] &= ~0x01;
  s.wregs[W_TXCTRL1] |= 0x04;
  s.wregs[W_TXCTRL2] &= 0x01 | 0x60;
  s.wregs[W_MINTR] &= ~MINTR_SOFTIACK;
  s.wregs[W_MISC1] &= 0x60;
  s.wregs[W_MISC2] &= 0x01 | 0x02 | 0x40 | 0x80;
  s.wregs[W_MISC2] |= 0x20;
  s.wregs[W_EXTINT] = 0x08 | 0x10 | 0x20 | 0x40 | 0x80;
  s.rregs[R_STATUS] &= STATUS_DCD | STATUS_SYNC | STATUS_CTS | STATUS_BRK;
  s.rregs[R_STATUS] |= STATUS_TXEMPTY | STATUS_TXUNDRN;
  s.rregs[R_SPEC] &= SPEC_ALLSENT;
  s.rregs[R_SPEC] |= SPEC_BITS8;
  s.rregs[R_INTR] = 0;
  s.rregs[R_MISC] &= 0x40;
}

void escc_t::hard_reset(int c) {
  chn_t &s = chn[c];
  soft_reset(c);
  s.wregs[W_MINTR] &= MINTR_VIS | MINTR_NV;
  s.wregs[W_MINTR] |= MINTR_RST_B | MINTR_RST_A;
  s.wregs[W_MISC1] = 0;
  s.wregs[W_CLOCK] = 0x08;
  s.wregs[W_MISC2] &= 0x40 | 0x80;
  s.wregs[W_MISC2] |= 0x10 | 0x20;
}

/* Mac layout: bit 1 selects the channel (set = A), bit 2 data (set) or control */
uint8_t escc_t::read(uint32_t off) {
  int c = (off >> 1) & 1 ? CHN_A : CHN_B;
  chn_t &s = chn[c];
  if (!((off >> 2) & 1)) {
    uint8_t v = s.rregs[s.reg];
    s.reg = 0;
    return v;
  }
  s.rregs[R_STATUS] &= ~STATUS_RXAV;
  clr_rxint(c);
  return s.rx;
}

void escc_t::write(uint32_t off, uint8_t v) {
  int c = (off >> 1) & 1 ? CHN_A : CHN_B;
  chn_t &s = chn[c];
  if (!((off >> 2) & 1)) {
    uint32_t newreg = 0;
    switch (s.reg) {
      case W_CMD:
        newreg = v & 0x07;
        switch (v & 0x38) {
          case 0x08: newreg |= 0x08; break;          /* point high */
          case 0x28: clr_txint(c); break;            /* reset Tx int pending */
          case 0x38:                                 /* reset highest IUS */
            if (s.rxint_under_svc) {
              s.rxint_under_svc = false;
              if (s.txint) set_txint(c);
            } else if (s.txint_under_svc) {
              s.txint_under_svc = false;
            }
            update_irq();
            break;
        }
        break;
      case W_RXCTRL:
        s.wregs[s.reg] = v;
        if (v & 0x10) s.rregs[R_STATUS] |= STATUS_SYNC;
        break;
      case W_TXCTRL1:
        s.wregs[s.reg] = v;
        s.rregs[R_SPEC] |= SPEC_ALLSENT;
        break;
      case W_BRGLO: case W_BRGHI:
        s.wregs[s.reg] = v;
        s.rregs[s.reg] = v;
        break;
      case W_MINTR:
        switch (v & MINTR_RST_MASK) {
          case MINTR_RST_B: soft_reset(CHN_B); return;
          case MINTR_RST_A: soft_reset(CHN_A); return;
          case MINTR_RST_MASK: hard_reset(CHN_B); hard_reset(CHN_A); return;
        }
        break;
      default:
        s.wregs[s.reg] = v;
        break;
    }
    s.reg = (s.reg == 0) ? newreg : 0;
    return;
  }
  s.txint = false;
  update_irq();
  s.tx = v;
  if (s.wregs[W_TXCTRL2] & 0x08) {        /* Tx enabled */
    if (s.wregs[W_MISC2] & 0x10) {        /* local loopback */
      s.rx = s.tx;
      s.rregs[R_STATUS] |= STATUS_RXAV;
      set_rxint(c);
    } else if (c == CHN_A) {
      fputc(s.tx, stdout);
      fflush(stdout);
      if (on_tx) on_tx(s.tx);
    }
  }
  s.rregs[R_STATUS] |= STATUS_TXEMPTY;
  s.rregs[R_SPEC] |= SPEC_ALLSENT;
  set_txint(c);
}
