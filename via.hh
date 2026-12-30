#ifndef __VIA_HH__
#define __VIA_HH__
#include <cstdint>
#include "adb_model.hh"
#include "rtc_model.hh"

/* MOS 6522 VIA as used in the Quadra 800: registers 0x200 apart, clocked at
 * 783360 Hz. Time is the machine's virtual time in ns. The timer model
 * follows qemu's mos6522.c: T1 counts latch, latch-1, ..., 0, 0xffff, latch
 * (a period of latch + 2 cycles) when free-running. mos6522.c is under the MIT
 * license: THIRD_PARTY.md. */
class via_t {
public:
  static constexpr uint64_t FREQ = 783360;
  enum { IFR_CA2 = 0x01, IFR_CA1 = 0x02, IFR_SR = 0x04, IFR_CB2 = 0x08, IFR_CB1 = 0x10,
         IFR_T2 = 0x20, IFR_T1 = 0x40 };

  virtual ~via_t() {}
  uint8_t read(uint32_t off, uint64_t now);
  void write(uint32_t off, uint8_t v, uint64_t now);
  /* bring the timer flags up to date; true if the IRQ output is asserted */
  bool update(uint64_t now);
  void set_flag(uint8_t f) { ifr |= f; }
  /* virtual time of the next timer flag (UINT64_MAX if none) */
  virtual uint64_t next_event_ns() const;
  template <class A> void ckpt_base(A &x) {
    x.io(a); x.io(b); x.io(dira); x.io(dirb); x.io(sr); x.io(acr); x.io(pcr); x.io(ifr); x.io(ier); x.io(t);
  }

protected:
  uint8_t a = 0, b = 0, dira = 0, dirb = 0, sr = 0, acr = 0, pcr = 0, ifr = 0, ier = 0;
  struct timer_t {
    uint16_t latch = 0xffff;
    uint16_t value = 0;       /* counter at load_cycle */
    uint64_t load_cycle = 0;
    uint64_t next_irq = UINT64_MAX;   /* cycle at which the flag sets */
  } t[2];

  static uint64_t cycles(uint64_t ns) { return (uint64_t)((unsigned __int128)ns * FREQ / 1000000000ull); }
  uint16_t counter(int n, uint64_t cyc) const;
  void load(int n, uint64_t cyc);
  void schedule(int n, uint64_t cyc);

  /* port hooks: the value a read returns, and a write's side effects */
  virtual uint8_t port_a_read() { return a; }
  virtual uint8_t port_b_read() { return b; }
  virtual void port_b_written(uint8_t old) { (void)old; }
  virtual void sr_access(bool write) { (void)write; }
  virtual void tick(uint64_t now) { (void)now; }
  /* the IFR as read (VIA2 shows SCSI DRQ live) */
  virtual uint8_t ifr_view() { return ifr; }
};

/* VIA1: RTC/PRAM, ADB, the 60 Hz (CA1) and 1 Hz (CA2) ticks, CPU ID bits */
class via1_t : public via_t {
public:
  via1_t(uint32_t rtc_seconds);
  bool auxmode() const { return b & 0x40; }
  /* a ROM boot starts from a real reset: port B all inputs (the direct Linux
   * boot keeps the outputs the ROM would have set up) */
  void rom_reset() { dirb = 0; adb_byte_ns = 800000; }
  /* ADB bus time: a state change's shift-register interrupt comes this long
   * later (about a byte at 10 kbit/s); 0 = at once (the direct Linux boot) */
  uint64_t adb_byte_ns = 0;
  uint64_t adb_sr_due = UINT64_MAX;
  uint64_t next_event_ns() const override;
  template <class A> void ckpt(A &x) {
    ckpt_base(x);
    rtc.ckpt(x); x.io(next_60hz); x.io(next_1hz);
    x.io(now_ns); x.io(adb_cmd); x.io(adb_byte);
  }
  rtc_model_t rtc;
  uint8_t (&pram)[256] = rtc.pram;

protected:
  uint8_t port_a_read() override;
  void port_b_written(uint8_t old) override;
  void sr_access(bool write) override;
  void tick(uint64_t now) override;

private:
  uint64_t next_60hz = 0, next_1hz = 0;
  uint64_t now_ns = 0;
  /* ADB with no devices: the last command, and which of its data bytes is next
   * (2 = any later one) */
  uint8_t adb_cmd = 0, adb_byte = 0;
  void adb_state_change(int state);
  /* --adb: an ADB bus with a keyboard (2, handler 2) and a mouse (3,
   * handler 1), adb_model.hh.
   * A/UX needs them: with no keyboard its console (/dev/syscon) fails to
   * open and init loops. Off, every command times out as on an empty bus. */
public:
  bool adb_devices = false;
  /* scripted input (--adb-script): the mouse heads for (mouse_tx, mouse_ty),
   * stepping by the distance from the cursor Mac OS reports in low memory
   * (Mouse, 0x830), so its acceleration doesn't matter; button and keys as
   * given. lowmem points at guest RAM (not state). */
  const uint8_t *lowmem = nullptr;
  bool mouse_seek = false, mouse_btn = false, mouse_btn_sent = false;
  int mouse_tx = 0, mouse_ty = 0;
  uint8_t keyq[64] = {0};
  int keyq_n = 0;
  void key_push(uint8_t code) { if (keyq_n < 64) keyq[keyq_n++] = code; }
  bool mouse_at_target() const;
  template <class A> void ckpt_adb(A &x) { x.io(adb_devices); x.io(adb_cyc); adb.ckpt(x); }
private:
  adb_model_t adb;
  uint64_t adb_cyc = 0;       /* the 783360 Hz ticks the model has had */
  void adb_connect();
  bool mouse_has_data() const;
  int mouse_read(uint8_t *obuf);
};

/* VIA2: NuBus slot interrupts (port A, active low), SCSI DRQ (CA2) and IRQ
 * (CB2), power off (port B bit 2) */
class via2_t : public via_t {
public:
  via2_t() { a = 0x7f; }
  template <class A> void ckpt(A &x) { ckpt_base(x); x.io(power_off); x.io(scsi_irq); x.io(scsi_drq); }
  bool power_off = false;
  void set_scsi_irq(bool v) { if (v && !scsi_irq) ifr |= IFR_CB2; scsi_irq = v; }
  void set_scsi_drq(bool v) { if (v && !scsi_drq) ifr |= IFR_CA2; scsi_drq = v; }
  uint8_t ifr_view() override { return (uint8_t)((ifr & ~IFR_CA2) | (scsi_drq ? IFR_CA2 : 0)); }
  /* NuBus slot lines: bit n low = slot 9+n (bit 6 internal video) asserting */
  void set_nubus(int n, bool asserted);

protected:
  void port_b_written(uint8_t old) override;

private:
  bool scsi_irq = false, scsi_drq = false;
};

#endif
