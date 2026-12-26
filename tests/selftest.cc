/* hand-encoded 68040 programs on a flat RAM bus: a smoke test of the ISS */
#include <cstdio>
#include <cstring>
#include <vector>
#include "../cpu.hh"

class flat_bus : public bus_t {
public:
  std::vector<uint8_t> m = std::vector<uint8_t>(1 << 20);
  bool read(uint32_t pa, int size, uint32_t &v) override {
    if (pa + size > m.size()) return false;
    v = 0;
    for (int i = 0; i < size; i++) v = (v << 8) | m[pa + i];
    return true;
  }
  bool write(uint32_t pa, int size, uint32_t v) override {
    if (pa + size > m.size()) return false;
    for (int i = size - 1; i >= 0; i--) { m[pa + i] = (uint8_t)v; v >>= 8; }
    return true;
  }
  int irq_level() override { return 0; }
  void put16(uint32_t a, uint16_t v) { m[a] = v >> 8; m[a + 1] = (uint8_t)v; }
  void put32(uint32_t a, uint32_t v) { put16(a, v >> 16); put16(a + 2, (uint16_t)v); }
};

static int fails = 0;
static void check(const char *name, uint32_t got, uint32_t want) {
  if (got != want) { printf("FAIL %s: got %08x want %08x\n", name, got, want); fails++; }
}

/* run words at 0x1000 with SSP 0x8000 until STOP (or a limit) */
static void run(flat_bus &b, state_t &s, const std::vector<uint16_t> &code) {
  std::fill(b.m.begin(), b.m.end(), 0);
  b.put32(0, 0x8000);
  b.put32(4, 0x1000);
  for (size_t i = 0; i < code.size(); i++) b.put16(0x1000 + 2 * (uint32_t)i, code[i]);
  s = state_t();
  s.bus = &b;
  s.reset();
  for (int i = 0; i < 100000 && !s.stopped && !s.halted; i++) s.step();
  if (!s.stopped) { printf("FAIL: program did not reach STOP (pc %08x)\n", s.pc); fails++; }
}

int main() {
  flat_bus b;
  state_t s;
  /* arithmetic and a DBF loop */
  run(b, s, {0x7005, 0x7203, 0xd081,            /* moveq #5,d0; moveq #3,d1; add.l d1,d0 */
             0x7400, 0x7609,                    /* moveq #0,d2; moveq #9,d3 */
             0x5282, 0x51cb, 0xfffc,            /* loop: addq.l #1,d2; dbf d3,loop */
             0x4e72, 0x2700});                  /* stop #$2700 */
  check("add", s.d[0], 8);
  check("dbf count", s.d[2], 10);
  check("dbf reg", s.d[3], 0xffff);
  /* MOVEM round trip, MULU.L, DIVU.L */
  run(b, s, {0x7011, 0x7222, 0x7433,            /* moveq #$11,d0; #$22,d1; #$33,d2 */
             0x48e7, 0xe000,                    /* movem.l d0-d2,-(sp) */
             0x7000, 0x7200, 0x7400,            /* clear */
             0x4cdf, 0x0007,                    /* movem.l (sp)+,d0-d2 */
             0x263c, 0x0001, 0x0000,            /* move.l #$10000,d3 */
             0x4c03, 0x3000,                    /* mulu.l d3,d3 (32-bit: overflow) */
             0x283c, 0x0000, 0x0064,            /* move.l #100,d4 */
             0x7a07,                            /* moveq #7,d5 */
             0x4c45, 0x4006,                    /* divu.l d5,d6:d4 -> d4 = 14, d6 = 2 */
             0x4e72, 0x2700});
  check("movem d0", s.d[0], 0x11);
  check("movem d2", s.d[2], 0x33);
  check("movem sp", s.a[7], 0x8000);
  check("mulu.l", s.d[3], 0);
  check("divu.l q", s.d[4], 14);
  check("divu.l r", s.d[6], 2);
  /* TRAP #1 to a handler that sets d7 and returns with RTE */
  {
    std::vector<uint16_t> code = {0x4e41, 0x7e01, 0x4e72, 0x2700};   /* trap #1; moveq #1,d7; stop */
    std::fill(b.m.begin(), b.m.end(), 0);
    b.put32(0, 0x8000);
    b.put32(4, 0x1000);
    for (size_t i = 0; i < code.size(); i++) b.put16(0x1000 + 2 * (uint32_t)i, code[i]);
    b.put32(33 * 4, 0x1100);
    b.put16(0x1100, 0x7c2a);               /* moveq #42,d6 */
    b.put16(0x1102, 0x4e73);               /* rte */
    s = state_t(); s.bus = &b; s.reset();
    for (int i = 0; i < 100 && !s.stopped; i++) s.step();
    check("trap handler", s.d[6], 42);
    check("after rte", s.d[7], 1);
    check("sp after rte", s.a[7], 0x8000);
  }
  /* trace: the handler counts in d7 and adds up the traced addresses in d6 */
  {
    auto trace = [&](uint16_t sr, uint32_t n, uint32_t sum) {
      std::vector<uint16_t> code = {0x46fc, sr,          /* 1000: move #sr,sr */
                                    0x7001,              /* 1004: moveq #1,d0 */
                                    0x6602,              /* 1006: bne.s 100a (taken) */
                                    0x7002,              /* 1008: */
                                    0x6702,              /* 100a: beq.s 100e (not taken) */
                                    0x4e71,              /* 100c: nop */
                                    0x4e41,              /* 100e: trap #1 (no trace on a 68040) */
                                    0x46fc, 0x2700,      /* 1010: move #$2700,sr */
                                    0x4e72, 0x2700};     /* 1014: stop #$2700 */
      std::fill(b.m.begin(), b.m.end(), 0);
      b.put32(0, 0x8000);
      b.put32(4, 0x1000);
      for (size_t i = 0; i < code.size(); i++) b.put16(0x1000 + 2 * (uint32_t)i, code[i]);
      b.put32(33 * 4, 0x1100);
      b.put16(0x1100, 0x4e73);             /* rte */
      b.put32(9 * 4, 0x1200);
      const uint16_t h[] = {0x5287, 0xdcaf, 0x0008, 0x4e73};   /* addq.l #1,d7; add.l 8(sp),d6; rte */
      for (int i = 0; i < 4; i++) b.put16(0x1200 + 2 * i, h[i]);
      s = state_t(); s.bus = &b; s.reset();
      for (int i = 0; i < 1000 && !s.stopped; i++) s.step();
      check("trace count", s.d[7], n);
      check("trace addresses", s.d[6], sum);
      check("trace sp", s.a[7], 0x8000);
    };
    trace(0xa700, 5, 0x1004 + 0x1006 + 0x100a + 0x100c + 0x1010);
    trace(0x6700, 3, 0x1006 + 0x100c + 0x1010);
    trace(0x2700, 0, 0);
  }
  /* address error: an odd target, by an instruction at 1006 (after moveq #3,d0
   * and lea 0x6001.w,a0); the handler takes the frame's pc, address and format */
  {
    auto odd = [&](const char *name, std::vector<uint16_t> insn, uint32_t target) {
      std::vector<uint16_t> code = {0x7003, 0x41f8, 0x6001};
      code.insert(code.end(), insn.begin(), insn.end());
      std::fill(b.m.begin(), b.m.end(), 0);
      b.put32(0, 0x7000);
      b.put32(4, 0x1000);
      for (size_t i = 0; i < code.size(); i++) b.put16(0x1000 + 2 * (uint32_t)i, code[i]);
      b.put16(0x7000, 0x2000); b.put32(0x7002, 0x6001); b.put16(0x7006, 0);   /* a format 0 frame */
      b.put32(3 * 4, 0x1200);
      const uint16_t h[] = {0x222f, 2, 0x242f, 8, 0x362f, 6, 0x4e72, 0x2700};
      for (int i = 0; i < 8; i++) b.put16(0x1200 + 2 * i, h[i]);
      s = state_t(); s.bus = &b; s.reset();
      for (int i = 0; i < 20 && !s.stopped; i++) s.step();
      check(name, s.d[1], 0x1006);
      check(name, s.d[2], target & ~1u);
      check(name, s.d[3], 0x200c);
      check(name, s.a[7], 0x7000 - 12);
      check(name, s.d[0], 3);
    };
    odd("bra odd", {0x6000, 0x0101}, 0x1109);
    odd("beq odd (not taken)", {0x6700, 0x0101}, 0x1109);
    odd("bsr odd", {0x6100, 0x0101}, 0x1109);
    odd("dbf odd", {0x51c8, 0x0101}, 0x1109);
    odd("jmp odd", {0x4ed0}, 0x6001);
    odd("jsr odd", {0x4e90}, 0x6001);
    odd("rte odd", {0x4e73}, 0x6001);
    odd("fbf odd", {0xf280, 0x0101}, 0x1109);
    odd("fdbf odd", {0xf248, 0x0000, 0x0101}, 0x110b);
  }
  /* bit field extract and shifts */
  run(b, s, {0x203c, 0x1234, 0x5678,            /* move.l #$12345678,d0 */
             0xe9c0, 0x1208,                    /* bfextu d0{8:8},d1 -> $34 */
             0x2400, 0xe18a,                    /* move.l d0,d2; lsl.l #8,d2 */
             0x2600, 0xe09b,                    /* move.l d0,d3; ror.l #8,d3 */
             0x4e72, 0x2700});
  check("bfextu", s.d[1], 0x34);
  check("lsl", s.d[2], 0x34567800);
  check("ror", s.d[3], 0x78123456);
  printf("selftest: %d failures\n", fails);
  return fails != 0;
}
