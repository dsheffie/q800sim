/* SPDX-License-Identifier: BSD-3-Clause
 *
 * Drives the clock chip and the empty ADB bus through VIA1's registers, in
 * the order Inside Macintosh III-37 gives. */
#include <cstdio>
#include "../ckpt.hh"
#include "../via.hh"

enum { ORB = 0 << 9, DDRB = 2 << 9, SR = 10 << 9, ACR = 11 << 9, IFR = 13 << 9 };
enum { DATA = 1, CLK = 2, ENB = 4, ADB_LINE = 8, SR_FLAG = 4 };

static const uint32_t BASE = 0xa1b2c3fe;
static const uint64_t SEC = 1000000000ull;
static uint64_t g_now = 0;
static int g_fails = 0;

static void check(const char *what, uint32_t got, uint32_t want) {
  if(got != want) {
    fprintf(stderr, "FAIL %s: got %x want %x\n", what, got, want);
    g_fails++;
  }
}

static void set_b(via1_t &v, uint8_t mask, uint8_t val) {
  uint8_t b = v.read(ORB, g_now);
  v.write(ORB, static_cast<uint8_t>((b & ~mask) | val), g_now);
}

static void begin(via1_t &v) {
  v.write(DDRB, 0xf7, g_now);
  set_b(v, ENB | CLK, 0);
}
static void end(via1_t &v) {
  set_b(v, ENB, ENB);
}
static void send(via1_t &v, uint8_t x, int bits = 8) {
  v.write(DDRB, 0xf7, g_now);
  for(int i = 7; i >= 8 - bits; i--) {
    set_b(v, CLK, 0);
    set_b(v, DATA, (x >> i) & 1);
    set_b(v, CLK, CLK);
  }
}
static uint8_t receive(via1_t &v) {
  uint8_t x = 0;
  v.write(DDRB, 0xf6, g_now);
  for(int i = 0; i < 8; i++) {
    set_b(v, CLK, 0);
    x = static_cast<uint8_t>((x << 1) | (v.read(ORB, g_now) & DATA));
    set_b(v, CLK, CLK);
  }
  return x;
}

static void wr(via1_t &v, uint8_t cmd, uint8_t x) {
  begin(v);
  send(v, cmd);
  send(v, x);
  end(v);
}
static uint8_t rd(via1_t &v, uint8_t cmd) {
  begin(v);
  send(v, cmd | 0x80);
  uint8_t x = receive(v);
  end(v);
  return x;
}
static void ext_send(via1_t &v, uint8_t rw, uint8_t a) {
  begin(v);
  send(v, static_cast<uint8_t>(rw | 0x38 | (a >> 5)));
  send(v, static_cast<uint8_t>((a & 0x1f) << 2));
}
static void ext_wr(via1_t &v, uint8_t a, uint8_t x) {
  ext_send(v, 0, a);
  send(v, x);
  end(v);
}
static uint8_t ext_rd(via1_t &v, uint8_t a) {
  ext_send(v, 0x80, a);
  uint8_t x = receive(v);
  end(v);
  return x;
}
static uint32_t rd_seconds(via1_t &v) {
  return static_cast<uint32_t>(rd(v, 0x01) | (rd(v, 0x05) << 8) | (rd(v, 0x09) << 16)) |
    (static_cast<uint32_t>(rd(v, 0x0d)) << 24);
}

/* the original 20 bytes: command byte and address in the 256 */
static uint8_t old_cmd(int i) {
  return static_cast<uint8_t>(i < 16 ? (0x41 | (i << 2)) : (0x21 | ((i - 16) << 2)));
}
static uint8_t old_addr(int i) {
  return static_cast<uint8_t>(i < 16 ? 0x10 + i : 0x08 + (i - 16));
}

static void test_seconds() {
  g_now = 0;
  via1_t v(BASE);
  check("seconds at 0", rd_seconds(v), BASE);
  g_now = SEC - 1;
  check("seconds just before 1 s", rd_seconds(v), BASE);
  g_now = 3 * SEC;
  check("seconds carry between bytes", rd_seconds(v), BASE + 3);
  check("mirror at register 4", rd(v, 0x11), (BASE + 3) & 0xff);
  wr(v, 0x01, 0x44);
  wr(v, 0x05, 0x33);
  wr(v, 0x09, 0x22);
  wr(v, 0x0d, 0x11);
  check("seconds written", rd_seconds(v), 0x11223344);
  g_now += 10 * SEC;
  check("seconds run on", rd_seconds(v), 0x1122334e);
  wr(v, 0x35, 0x80);
  wr(v, 0x01, 0);
  check("seconds protected", rd_seconds(v), 0x1122334e);
}

static void test_pram() {
  g_now = 0;
  via1_t v(BASE);
  for(int a = 0; a < 256; a++) {
    ext_wr(v, static_cast<uint8_t>(a), static_cast<uint8_t>(a ^ 0x5a));
  }
  for(int a = 0; a < 256; a++) {
    check("extended read", ext_rd(v, static_cast<uint8_t>(a)), a ^ 0x5a);
    check("pram member", v.pram[a], a ^ 0x5a);
  }
  check("extended writes leave the clock alone", rd_seconds(v), BASE);
  for(int i = 0; i < 20; i++) {
    check("old read", rd(v, old_cmd(i)), old_addr(i) ^ 0x5a);
    wr(v, old_cmd(i), static_cast<uint8_t>(0xc0 + i));
    check("old write, extended read", ext_rd(v, old_addr(i)), 0xc0 + i);
  }
  check("byte $07 untouched", v.pram[0x07], 0x07 ^ 0x5a);
  check("byte $0C untouched", v.pram[0x0c], 0x0c ^ 0x5a);
  check("byte $20 untouched", v.pram[0x20], 0x20 ^ 0x5a);
}

static void test_protect() {
  g_now = 0;
  via1_t v(BASE);
  wr(v, 0x31, 0x00);                    /* test register */
  wr(v, 0x41, 0x12);
  wr(v, 0x35, 0x80);
  wr(v, 0x41, 0x99);
  wr(v, 0x21, 0x99);
  ext_wr(v, 0x10, 0x99);
  ext_wr(v, 0xff, 0x99);
  wr(v, 0x31, 0xc0);
  check("protected, old form", rd(v, 0x41), 0x12);
  check("protected, old form $10", rd(v, 0x21), 0);
  check("protected, extended", ext_rd(v, 0xff), 0);
  wr(v, 0x35, 0x00);
  ext_wr(v, 0xff, 0x77);
  check("unprotected again", ext_rd(v, 0xff), 0x77);
  check("test register changed no PRAM", v.pram[0x0c], 0);
  check("protect register changed no PRAM", v.pram[0x0d], 0);
}

static void test_abandon() {
  g_now = 0;
  via1_t v(BASE);
  wr(v, 0x41, 0x12);
  begin(v);                             /* in the data byte */
  send(v, 0x41);
  send(v, 0xff, 7);
  end(v);
  check("write abandoned", rd(v, 0x41), 0x12);
  begin(v);                             /* in the command */
  send(v, 0x41, 5);
  end(v);
  check("command abandoned", rd(v, 0x41), 0x12);
  ext_send(v, 0, 0x10);                 /* before the data of an extended write */
  end(v);
  check("extended write abandoned", rd(v, 0x41), 0x12);
  begin(v);                             /* in a read */
  send(v, 0xc1);
  v.write(DDRB, 0xf6, g_now);
  set_b(v, CLK, 0);
  end(v);
  check("read abandoned", rd(v, 0x41), 0x12);
  set_b(v, CLK, 0);                     /* clocks with the chip disabled */
  send(v, 0x41);
  send(v, 0xee);
  check("disabled chip ignores clocks", v.pram[0x10], 0x12);
}

/* a checkpoint in the middle of a read carries on in another machine */
static void test_ckpt() {
  g_now = 5 * SEC;
  via1_t v(BASE), w(0);
  wr(v, 0x41, 0xa6);
  begin(v);
  send(v, 0xc1);
  FILE *f = tmpfile();
  if(f == nullptr) {
    check("tmpfile", 0, 1);
    return;
  }
  ckpt_out o(f);
  v.ckpt(o);
  rewind(f);
  ckpt_in i(f);
  w.ckpt(i);
  fclose(f);
  check("read across a checkpoint", receive(w), 0xa6);
  end(w);
  check("seconds across a checkpoint", rd_seconds(w), BASE + 5);
}

static void adb_state(via1_t &v, int st) {
  set_b(v, 0x30, static_cast<uint8_t>(st << 4));
}
/* waits for the byte; returns the interrupt line */
static bool adb_byte_done(via1_t &v) {
  if(v.adb_byte_ns) {
    check("no flag before the byte time", v.read(IFR, g_now + v.adb_byte_ns - 1) & SR_FLAG, 0);
    check("next event is the byte", v.next_event_ns() <= g_now + v.adb_byte_ns, 1);
    g_now += v.adb_byte_ns;
  }
  check("flag", v.read(IFR, g_now) & SR_FLAG, SR_FLAG);
  return v.read(ORB, g_now) & ADB_LINE;
}

static void test_adb(uint64_t byte_ns) {
  g_now = 0;
  via1_t v(BASE);
  v.adb_byte_ns = byte_ns;
  v.write(DDRB, 0xf7, g_now);
  v.write(ACR, 0x1c, g_now);            /* Talk 2, register 0 */
  v.write(SR, 0x2c, g_now);
  adb_state(v, 0);
  check("command accepted", adb_byte_done(v), 1);
  v.write(ACR, 0x0c, g_now);
  check("command unchanged", v.read(SR, g_now), 0x2c);
  static const bool line[3] = {false, true, false};
  for(int i = 0; i < 3; i++) {
    adb_state(v, 1 + (i & 1));
    check("Talk line", adb_byte_done(v), line[i]);
    check("Talk byte", v.read(SR, g_now), 0xff);
    check("reading sr clears the flag", v.read(IFR, g_now) & SR_FLAG, 0);
  }
  adb_state(v, 3);
  g_now += 2000000;
  check("idle: no flag", v.read(IFR, g_now) & SR_FLAG, 0);
  check("idle: line high", v.read(ORB, g_now) & ADB_LINE, ADB_LINE);

  v.write(ACR, 0x1c, g_now);            /* Listen 2, register 3 */
  v.write(SR, 0x2b, g_now);
  adb_state(v, 0);
  check("Listen accepted", adb_byte_done(v), 1);
  for(int i = 0; i < 2; i++) {
    v.write(SR, 0x55, g_now);
    adb_state(v, 1 + i);
    check("Listen line", adb_byte_done(v), 1);
    check("Listen byte kept", v.read(SR, g_now), 0x55);
  }
  adb_state(v, 3);
}

int main() {
  test_seconds();
  test_pram();
  test_protect();
  test_abandon();
  test_ckpt();
  test_adb(0);
  test_adb(800000);
  printf("%s\n", g_fails ? "FAILED" : "rtc_test: all passed");
  return g_fails != 0;
}
