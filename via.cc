#include <cstdio>
#include <cstdlib>
#include "via.hh"

/* ---------------------------------------------------------------------------
 * 6522 core (after qemu's mos6522.c, MIT license: THIRD_PARTY.md)
 * ------------------------------------------------------------------------- */

uint16_t via_t::counter(int n, uint64_t cyc) const {
  const timer_t &tm = t[n];
  uint64_t d = cyc - tm.load_cycle;
  bool cont = n == 0 && (acr & 0xc0) == 0x40;
  if (!cont || d <= (uint64_t)tm.value + 1) return (uint16_t)(tm.value - d);
  uint64_t e = d - ((uint64_t)tm.value + 2), period = (uint64_t)tm.latch + 2;
  return (uint16_t)(tm.latch - (e % period));
}

/* the flag sets when the counter goes from 0 to 0xffff */
void via_t::schedule(int n, uint64_t cyc) {
  timer_t &tm = t[n];
  tm.next_irq = tm.load_cycle + tm.value + 1;
  if (n == 0 && (acr & 0xc0) == 0x40) {
    uint64_t period = (uint64_t)tm.latch + 2;
    while (tm.next_irq <= cyc) tm.next_irq += period;
  } else if (tm.next_irq <= cyc) {
    tm.next_irq = UINT64_MAX;            /* one-shot already expired */
  }
}

void via_t::load(int n, uint64_t cyc) {
  t[n].value = t[n].latch;
  t[n].load_cycle = cyc;
  schedule(n, cyc);
}

uint64_t via_t::next_event_ns() const {
  uint64_t c = t[0].next_irq < t[1].next_irq ? t[0].next_irq : t[1].next_irq;
  if (c == UINT64_MAX) return UINT64_MAX;
  return (uint64_t)(((unsigned __int128)c * 1000000000ull + FREQ - 1) / FREQ);
}

uint64_t via1_t::next_event_ns() const {
  uint64_t n = via_t::next_event_ns();
  if (next_60hz < n) n = next_60hz;
  if (next_1hz < n) n = next_1hz;
  if (adb_sr_due < n) n = adb_sr_due;
  return n;
}

bool via_t::update(uint64_t now) {
  uint64_t cyc = cycles(now);
  for (int n = 0; n < 2; n++) {
    timer_t &tm = t[n];
    if (tm.next_irq > cyc) continue;
    ifr |= n == 0 ? IFR_T1 : IFR_T2;
    if (n == 0 && (acr & 0xc0) == 0x40) {
      uint64_t period = (uint64_t)tm.latch + 2;
      while (tm.next_irq <= cyc) tm.next_irq += period;
    } else {
      tm.next_irq = UINT64_MAX;
    }
  }
  tick(now);
  return (ifr & ier & 0x7f) != 0;
}

static bool c2_independent(uint8_t field) { return field & 1; }

uint8_t via_t::read(uint32_t off, uint64_t now) {
  update(now);
  uint64_t cyc = cycles(now);
  switch ((off >> 9) & 15) {
    case 0x0:
      ifr &= ~IFR_CB1;
      if (!c2_independent((pcr >> 5) & 7)) ifr &= ~IFR_CB2;
      return port_b_read();
    case 0x1:
      ifr &= ~IFR_CA1;
      if (!c2_independent((pcr >> 1) & 7)) ifr &= ~IFR_CA2;
      return port_a_read();
    case 0xf: return port_a_read();
    case 0x2: return dirb;
    case 0x3: return dira;
    case 0x4: ifr &= ~IFR_T1; return (uint8_t)counter(0, cyc);
    case 0x5: return (uint8_t)(counter(0, cyc) >> 8);
    case 0x6: return (uint8_t)t[0].latch;
    case 0x7: return (uint8_t)(t[0].latch >> 8);
    case 0x8: ifr &= ~IFR_T2; return (uint8_t)counter(1, cyc);
    case 0x9: return (uint8_t)(counter(1, cyc) >> 8);
    case 0xa: ifr &= ~IFR_SR; sr_access(false); return sr;
    case 0xb: return acr;
    case 0xc: return pcr;
    case 0xd: { uint8_t f = ifr_view(); return (uint8_t)(f | ((f & ier & 0x7f) ? 0x80 : 0)); }
    case 0xe: return (uint8_t)(ier | 0x80);
  }
  return 0;
}

void via_t::write(uint32_t off, uint8_t v, uint64_t now) {
  update(now);
  uint64_t cyc = cycles(now);
  switch ((off >> 9) & 15) {
    case 0x0: {
      uint8_t old = b;
      b = (uint8_t)((b & ~dirb) | (v & dirb));
      ifr &= ~IFR_CB1;
      if (!c2_independent((pcr >> 5) & 7)) ifr &= ~IFR_CB2;
      port_b_written(old);
      return;
    }
    case 0x1:
      ifr &= ~IFR_CA1;
      if (!c2_independent((pcr >> 1) & 7)) ifr &= ~IFR_CA2;
      a = (uint8_t)((a & ~dira) | (v & dira));
      return;
    case 0xf: a = (uint8_t)((a & ~dira) | (v & dira)); return;
    case 0x2: { uint8_t old = b; dirb = v; port_b_written(old); return; }
    case 0x3: dira = v; return;
    case 0x4: case 0x6: t[0].latch = (uint16_t)((t[0].latch & 0xff00) | v); return;
    case 0x5:
      t[0].latch = (uint16_t)((t[0].latch & 0xff) | (v << 8));
      ifr &= ~IFR_T1;
      load(0, cyc);
      return;
    case 0x7:
      t[0].latch = (uint16_t)((t[0].latch & 0xff) | (v << 8));
      ifr &= ~IFR_T1;
      return;
    case 0x8: t[1].latch = (uint16_t)((t[1].latch & 0xff00) | v); return;
    case 0x9:
      t[1].latch = (uint16_t)((t[1].latch & 0xff) | (v << 8));
      ifr &= ~IFR_T2;
      load(1, cyc);
      return;
    case 0xa: sr = v; ifr &= ~IFR_SR; sr_access(true); return;
    case 0xb:
      t[0].value = counter(0, cyc);      /* keep the count across a mode change */
      t[0].load_cycle = cyc;
      acr = v;
      schedule(0, cyc);
      return;
    case 0xc: pcr = v; return;
    case 0xd: ifr &= (uint8_t)~v; return;
    case 0xe:
      if (v & 0x80) ier |= v & 0x7f;
      else ier &= (uint8_t)~v;
      return;
  }
}

/* ---------------------------------------------------------------------------
 * VIA1
 * ------------------------------------------------------------------------- */

enum { RTC_DATA = 0x01, RTC_CLK = 0x02, RTC_ENB = 0x04, ADB_INT = 0x08 };

via1_t::via1_t(uint32_t rtc_seconds) : rtc(rtc_seconds) {
  b = 0x3c;           /* ADB idle, vADBInt high, RTC disabled */
  dirb = 0xff;
  next_60hz = 16625800;
  next_1hz = 1000000000;
  adb_connect();
}

/* the Quadra 800's CPU ID in port A (CPUID0 and CPUID2 set) */
uint8_t via1_t::port_a_read() { return (uint8_t)((a & ~0x56) | 0x12); }

void via1_t::tick(uint64_t now) {
  now_ns = now;
  while (now >= next_60hz) { ifr |= IFR_CA1; next_60hz += 16625800; }
  while (now >= next_1hz) { ifr |= IFR_CA2; next_1hz += 1000000000; }
  if (now >= adb_sr_due) { ifr |= IFR_SR; adb_sr_due = UINT64_MAX; }
  if (adb_devices) {
    for (uint64_t c = cycles(now); adb_cyc < c; adb_cyc++) {
      if (adb.tick()) ifr |= IFR_SR;
      uint8_t s = sr;
      bool line = b & ADB_INT;
      adb.poll(s, line);
      if (!(acr & 0x10)) sr = s;          /* not while it shifts out */
      b = (uint8_t)(line ? (b | ADB_INT) : (b & ~ADB_INT));
    }
  }
}

void via1_t::port_b_written(uint8_t old) {
  rtc.set_lines(b & RTC_ENB, b & RTC_CLK, b & RTC_DATA, now_ns);
  if(rtc.driving() and not (dirb & RTC_DATA)) {
    b = (uint8_t)(rtc.data_out() ? (b | RTC_DATA) : (b & ~RTC_DATA));
  }
  int ns = (b >> 4) & 3, os = (old >> 4) & 3;
  if (ns != os) {
    if (adb_devices) {
      static const bool adblog = getenv("Q8_ADBLOG") != nullptr;
      if (adblog) fprintf(stderr, "adb t=%llu %d->%d %s sr %02x line %d\n", (unsigned long long)now_ns, os, ns, (acr & 0x10) ? "out" : "in", sr, (b >> 3) & 1);
      bool line = true;
      adb.state(ns, acr & 0x10, sr, line);
      b = (uint8_t)(line ? (b | ADB_INT) : (b & ~ADB_INT));
    } else {
      adb_state_change(ns);
    }
  }
}

/* ---- ADB: the model (adb_model.hh) and its input ---- */
void via1_t::adb_connect() {
  adb.key_waits = [this]() { return keyq_n != 0; };
  adb.key = [this](uint8_t &code) {
    if(not keyq_n) {
      return false;
    }
    code = keyq[0];
    for(int k = 1; k < keyq_n; k++) {
      keyq[k - 1] = keyq[k];
    }
    keyq_n--;
    return true;
  };
  adb.mouse_waits = [this]() { return mouse_has_data(); };
  adb.mouse = [this](int &dx, int &dy, bool &down) {
    uint8_t r[2];
    if(not mouse_read(r)) {
      return false;
    }
    down = not (r[0] & 0x80);
    dy = static_cast<int8_t>(r[0] << 1) >> 1;
    dx = static_cast<int8_t>(r[1] << 1) >> 1;
    return true;
  };
}

/* the cursor as Mac OS has it (low memory Mouse: v, h) */
static int lm16(const uint8_t *m, uint32_t a) { return (int16_t)((m[a] << 8) | m[a + 1]); }
bool via1_t::mouse_at_target() const {
  return !mouse_seek || !lowmem || (lm16(lowmem, 0x830) == mouse_ty && lm16(lowmem, 0x832) == mouse_tx);
}
bool via1_t::mouse_has_data() const { return mouse_btn != mouse_btn_sent || !mouse_at_target(); }
/* Talk R0 to the mouse: dy, dx (7-bit signed) with button-up in bit 7 */
int via1_t::mouse_read(uint8_t *obuf) {
  if (!mouse_has_data()) return 0;
  int dx = 0, dy = 0;
  if (!mouse_at_target()) {
    int ex = mouse_tx - lm16(lowmem, 0x832), ey = mouse_ty - lm16(lowmem, 0x830);
    auto step = [](int e) { int a = e < 0 ? -e : e, s = a / 3; if (s < 1) s = 1; if (s > 20) s = 20; if (s > a) s = a; return e < 0 ? -s : s; };
    dx = ex ? step(ex) : 0; dy = ey ? step(ey) : 0;
  }
  mouse_btn_sent = mouse_btn;
  obuf[0] = (uint8_t)((mouse_btn ? 0 : 0x80) | (dy & 0x7f));
  obuf[1] = (uint8_t)(0x80 | (dx & 0x7f));
  return 2;
}

/* ADB with no devices attached. The rules (Rn, On) are those of adb.md. The
 * interrupt line and sr take their values here, ahead of the flag. */
void via1_t::adb_state_change(int state) {
  bool sr_out = acr & 0x10;
  b |= ADB_INT;
  adb_sr_due = UINT64_MAX;               /* the byte under way is dropped */
  if(state == 3) {
    adb_byte = 0;
    return;                              /* idle moves no byte (O15) */
  }
  if(state == 0) {
    adb_cmd = sr_out ? sr : 0xff;        /* an undriven line reads as ones (O8) */
    adb_byte = 0;
  }
  else {
    /* nobody answers: low with the first byte says so, low from the third on
     * says the reply is over; the second would be a service request (O1) */
    bool listen = ((adb_cmd >> 2) & 3) == 2;
    if(not listen and adb_byte != 1) {
      b &= (uint8_t)~ADB_INT;
    }
    if(adb_byte < 2) {
      adb_byte++;
    }
    if(not sr_out) {
      sr = 0xff;                         /* the idle bus (O2) */
    }
  }
  if(adb_byte_ns) {
    adb_sr_due = now_ns + adb_byte_ns;
  }
  else {
    ifr |= IFR_SR;
  }
}

void via1_t::sr_access(bool write) { (void)write; }

/* ---------------------------------------------------------------------------
 * VIA2
 * ------------------------------------------------------------------------- */

void via2_t::set_nubus(int n, bool asserted) {
  uint8_t old = a & 0x7f;
  if (asserted) a &= (uint8_t)~(1 << n);
  else a |= (uint8_t)(1 << n);
  if (old == 0x7f && (a & 0x7f) != 0x7f) ifr |= IFR_CA1;   /* any slot: falling edge */
}

void via2_t::port_b_written(uint8_t old) {
  (void)old;
  if ((dirb & 0x04) && !(b & 0x04)) power_off = true;
}
