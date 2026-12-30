/* 68040 integer instructions, decoded from the opword every time. */
#include "cpu_int.hh"

/* ---------------------------------------------------------------------------
 * Effective addresses
 * ------------------------------------------------------------------------- */

/* brief or full extension word; base = An or the PC of the extension word */
static uint32_t index_ea(ctx_t &c, uint32_t base, bool base_is_pc) {
  (void)base_is_pc;
  uint16_t ext = fetch16(c);
  int xr = (ext >> 12) & 15;
  uint32_t x = xr < 8 ? c.s.d[xr] : c.s.a[xr - 8];
  if (!(ext & 0x800)) x = (uint32_t)(int16_t)x;
  x <<= (ext >> 9) & 3;
  if (!(ext & 0x100)) return base + x + (uint32_t)(int8_t)(ext & 0xff);
  /* full format */
  if (ext & 0x80) base = 0;                       /* BS */
  if (ext & 0x40) x = 0;                          /* IS */
  uint32_t bd = 0;
  switch ((ext >> 4) & 3) {
    case 0: raise(c, VEC_ILLEGAL);
    case 1: bd = 0; break;
    case 2: bd = (uint32_t)(int16_t)fetch16(c); break;
    case 3: bd = fetch32(c); break;
  }
  int iis = ext & 7;
  if ((ext & 0x40) && iis > 3) raise(c, VEC_ILLEGAL);
  if (iis == 0) return base + bd + x;
  uint32_t od = 0;
  switch (iis & 3) {
    case 0: raise(c, VEC_ILLEGAL);
    case 1: od = 0; break;
    case 2: od = (uint32_t)(int16_t)fetch16(c); break;
    case 3: od = fetch32(c); break;
  }
  if (iis & 4) return rd(c.s, base + bd, 4) + x + od;   /* post-indexed */
  return rd(c.s, base + bd + x, 4) + od;                /* pre-indexed */
}

ea_t decode_ea(ctx_t &c, int mode, int reg, int size) {
  ea_t e{EA_M, reg, 0, 0};
  state_t &s = c.s;
  switch (mode) {
    case 0: e.kind = EA_D; return e;
    case 1: e.kind = EA_A; return e;
    case 2: e.addr = s.a[reg]; return e;
    case 3: e.addr = s.a[reg]; s.a[reg] += (size == 1 && reg == 7) ? 2 : size; return e;
    case 4: s.a[reg] -= (size == 1 && reg == 7) ? 2 : size; e.addr = s.a[reg]; return e;
    case 5: e.addr = s.a[reg] + (uint32_t)(int16_t)fetch16(c); return e;
    case 6: e.addr = index_ea(c, s.a[reg], false); return e;
  }
  switch (reg) {
    case 0: e.addr = (uint32_t)(int16_t)fetch16(c); return e;
    case 1: e.addr = fetch32(c); return e;
    case 2: { uint32_t b = c.pc; e.addr = b + (uint32_t)(int16_t)fetch16(c); return e; }
    case 3: { uint32_t b = c.pc; e.addr = index_ea(c, b, true); return e; }
    case 4:
      e.kind = EA_I;
      if (size == 1) e.imm = fetch16(c) & 0xff;
      else if (size == 2) e.imm = fetch16(c);
      else e.imm = fetch32(c);
      return e;
  }
  raise(c, VEC_ILLEGAL);
}

uint32_t ea_read(ctx_t &c, const ea_t &e, int size) {
  switch (e.kind) {
    case EA_D: return c.s.d[e.reg] & szmask(size);
    case EA_A: return c.s.a[e.reg] & szmask(size);
    case EA_I: return e.imm;
  }
  return rd(c.s, e.addr, size);
}

void ea_write(ctx_t &c, const ea_t &e, int size, uint32_t v) {
  switch (e.kind) {
    case EA_D: c.s.d[e.reg] = (c.s.d[e.reg] & ~szmask(size)) | (v & szmask(size)); return;
    case EA_A: c.s.a[e.reg] = v; return;
    case EA_I: raise(c, VEC_ILLEGAL);
  }
  wr(c.s, e.addr, size, v & szmask(size));
}

/* addressing-mode classes */
static bool is_data_alterable(int mode, int reg) { return mode != 1 && (mode != 7 || reg < 2); }
static bool is_mem_alterable(int mode, int reg) { return mode >= 2 && (mode != 7 || reg < 2); }
static bool is_control(int mode, int reg) {
  return mode == 2 || mode == 5 || mode == 6 || (mode == 7 && reg <= 3);
}
static bool is_valid(int mode, int reg) { return mode != 7 || reg <= 4; }
static bool is_data(int mode, int reg) { return mode != 1 && is_valid(mode, reg); }

/* ---------------------------------------------------------------------------
 * Flags
 * ------------------------------------------------------------------------- */

static inline void setf(state_t &s, uint16_t mask, bool v) {
  s.sr = v ? (s.sr | mask) : (s.sr & ~mask);
}
static inline bool fx(const state_t &s) { return s.sr & SR_X; }

/* N and Z from r, V and C cleared */
static void logic_flags(state_t &s, uint32_t r, int size) {
  r &= szmask(size);
  s.sr &= ~(SR_N | SR_Z | SR_V | SR_C);
  if (r & msb(size)) s.sr |= SR_N;
  if (r == 0) s.sr |= SR_Z;
}

static uint32_t do_add(state_t &s, uint32_t d, uint32_t src, int size, bool x, bool addx) {
  uint32_t m = szmask(size);
  d &= m; src &= m;
  uint64_t r64 = (uint64_t)d + src + (x ? 1 : 0);
  uint32_t r = (uint32_t)r64 & m;
  bool carry = (r64 >> (size * 8)) & 1;
  bool v = ((d ^ r) & (src ^ r)) & msb(size);
  setf(s, SR_C | SR_X, carry);
  setf(s, SR_V, v);
  setf(s, SR_N, r & msb(size));
  if (addx) { if (r) s.sr &= ~SR_Z; } else setf(s, SR_Z, r == 0);
  return r;
}

/* d - src (- x); cmp leaves X alone */
static uint32_t do_sub(state_t &s, uint32_t d, uint32_t src, int size, bool x, bool subx, bool cmp) {
  uint32_t m = szmask(size);
  d &= m; src &= m;
  uint64_t r64 = (uint64_t)d - src - (x ? 1 : 0);
  uint32_t r = (uint32_t)r64 & m;
  bool borrow = (r64 >> (size * 8)) & 1;
  bool v = ((d ^ src) & (d ^ r)) & msb(size);
  setf(s, SR_C, borrow);
  if (!cmp) setf(s, SR_X, borrow);
  setf(s, SR_V, v);
  setf(s, SR_N, r & msb(size));
  if (subx) { if (r) s.sr &= ~SR_Z; } else setf(s, SR_Z, r == 0);
  return r;
}

bool cond_true(uint16_t sr, int cc) {
  bool c = sr & SR_C, v = sr & SR_V, z = sr & SR_Z, n = sr & SR_N;
  switch (cc & 15) {
    case 0: return true;
    case 1: return false;
    case 2: return !c && !z;
    case 3: return c || z;
    case 4: return !c;
    case 5: return c;
    case 6: return !z;
    case 7: return z;
    case 8: return !v;
    case 9: return v;
    case 10: return !n;
    case 11: return n;
    case 12: return n == v;
    case 13: return n != v;
    case 14: return !z && n == v;
    default: return z || n != v;
  }
}

static int size_from(int bits) { return bits == 0 ? 1 : bits == 1 ? 2 : bits == 2 ? 4 : 0; }

static void need_super(ctx_t &c) { if (!super(c.s)) raise(c, VEC_PRIV); }

/* ---------------------------------------------------------------------------
 * Line 0: immediates, bit operations, MOVEP, CAS, CAS2, CMP2/CHK2, MOVES
 * ------------------------------------------------------------------------- */

static void bitop(ctx_t &c, int type, uint32_t bit, int mode, int reg) {
  state_t &s = c.s;
  if (mode == 0) {
    bit &= 31;
    uint32_t v = s.d[reg];
    setf(s, SR_Z, !((v >> bit) & 1));
    switch (type) {
      case 1: v ^= 1u << bit; break;
      case 2: v &= ~(1u << bit); break;
      case 3: v |= 1u << bit; break;
    }
    s.d[reg] = v;
    return;
  }
  if (type == 0 ? !is_data(mode, reg) : !is_data_alterable(mode, reg)) raise(c, VEC_ILLEGAL);
  bit &= 7;
  ea_t e = decode_ea(c, mode, reg, 1);
  uint32_t v = ea_read(c, e, 1);
  setf(s, SR_Z, !((v >> bit) & 1));
  if (type == 0) return;
  switch (type) {
    case 1: v ^= 1u << bit; break;
    case 2: v &= ~(1u << bit); break;
    case 3: v |= 1u << bit; break;
  }
  ea_write(c, e, 1, v);
}

static void cmp2_chk2(ctx_t &c, int size) {
  state_t &s = c.s;
  uint16_t ext = fetch16(c);
  int mode = (c.op >> 3) & 7, reg = c.op & 7;
  if (!is_control(mode, reg)) raise(c, VEC_ILLEGAL);
  ea_t e = decode_ea(c, mode, reg, size);
  uint32_t lo = rd(s, e.addr, size), hi = rd(s, e.addr + size, size);
  int rn = (ext >> 12) & 15;
  uint32_t v = rn < 8 ? s.d[rn] : s.a[rn - 8];
  bool out;
  if (rn >= 8) {                         /* An: bounds sign-extended, 32-bit compare */
    int32_t l = (int32_t)sext(lo, size), h = (int32_t)sext(hi, size), x = (int32_t)v;
    if (l <= h) out = x < l || x > h;
    else out = x > h && x < l;
    setf(s, SR_Z, x == l || x == h);
  } else {
    uint32_t m = szmask(size);
    lo &= m; hi &= m; v &= m;
    if (lo <= hi) out = v < lo || v > hi;
    else out = v > hi && v < lo;
    setf(s, SR_Z, v == lo || v == hi);
  }
  setf(s, SR_C, out);
  if (out && (ext & 0x800)) raise_trap(c, VEC_CHK);
}

static void cas(ctx_t &c, int size) {
  state_t &s = c.s;
  uint16_t ext = fetch16(c);
  int mode = (c.op >> 3) & 7, reg = c.op & 7;
  if (!is_mem_alterable(mode, reg)) raise(c, VEC_ILLEGAL);
  int dc = ext & 7, du = (ext >> 6) & 7;
  ea_t e = decode_ea(c, mode, reg, size);
  uint32_t v = ea_read(c, e, size);
  do_sub(s, v, s.d[dc], size, false, false, true);
  if (s.sr & SR_Z) ea_write(c, e, size, s.d[du]);
  else s.d[dc] = (s.d[dc] & ~szmask(size)) | v;
}

static void cas2(ctx_t &c, int size) {
  state_t &s = c.s;
  uint16_t e1 = fetch16(c), e2 = fetch16(c);
  int rn1 = (e1 >> 12) & 15, rn2 = (e2 >> 12) & 15;
  uint32_t a1 = rn1 < 8 ? s.d[rn1] : s.a[rn1 - 8], a2 = rn2 < 8 ? s.d[rn2] : s.a[rn2 - 8];
  int dc1 = e1 & 7, du1 = (e1 >> 6) & 7, dc2 = e2 & 7, du2 = (e2 >> 6) & 7;
  uint32_t v1 = rd(s, a1, size), v2 = rd(s, a2, size);
  do_sub(s, v1, s.d[dc1], size, false, false, true);
  if (s.sr & SR_Z) {
    do_sub(s, v2, s.d[dc2], size, false, false, true);
    if (s.sr & SR_Z) {
      wr(s, a1, size, s.d[du1]);
      wr(s, a2, size, s.d[du2]);
      return;
    }
  }
  uint32_t m = szmask(size);
  s.d[dc1] = size == 4 ? v1 : (s.d[dc1] & ~m) | v1;
  s.d[dc2] = size == 4 ? v2 : (s.d[dc2] & ~m) | v2;
}

static void moves(ctx_t &c, int size) {
  state_t &s = c.s;
  int mode = (c.op >> 3) & 7, reg = c.op & 7;
  if (!is_mem_alterable(mode, reg)) raise(c, VEC_ILLEGAL);   /* an invalid EA is illegal before privileged */
  need_super(c);
  uint16_t ext = fetch16(c);
  int rn = (ext >> 12) & 15;
  if (ext & 0x800) {                     /* Rn -> <ea> */
    uint32_t v = rn < 8 ? s.d[rn] : s.a[rn - 8];
    ea_t e = decode_ea(c, mode, reg, size);
    mem_write(s, e.addr, size, v & szmask(size), (int)(s.dfc & 7));
  } else {
    ea_t e = decode_ea(c, mode, reg, size);
    uint32_t v = mem_read(s, e.addr, size, (int)(s.sfc & 7));
    if (rn < 8) s.d[rn] = (s.d[rn] & ~szmask(size)) | v;
    else s.a[rn - 8] = sext(v, size);
  }
}

static void movep(ctx_t &c) {
  state_t &s = c.s;
  int dn = (c.op >> 9) & 7, an = c.op & 7, opm = (c.op >> 6) & 7;
  uint32_t a = s.a[an] + (uint32_t)(int16_t)fetch16(c);
  switch (opm) {
    case 4: s.d[dn] = (s.d[dn] & 0xffff0000) | (rd(s, a, 1) << 8) | rd(s, a + 2, 1); break;
    case 5: s.d[dn] = (rd(s, a, 1) << 24) | (rd(s, a + 2, 1) << 16) | (rd(s, a + 4, 1) << 8) | rd(s, a + 6, 1); break;
    case 6: wr(s, a, 1, s.d[dn] >> 8); wr(s, a + 2, 1, s.d[dn]); break;
    case 7:
      wr(s, a, 1, s.d[dn] >> 24); wr(s, a + 2, 1, s.d[dn] >> 16);
      wr(s, a + 4, 1, s.d[dn] >> 8); wr(s, a + 6, 1, s.d[dn]);
      break;
  }
}

static void line0(ctx_t &c) {
  state_t &s = c.s;
  uint16_t op = c.op;
  int mode = (op >> 3) & 7, reg = op & 7;
  if ((op & 0xf138) == 0x0108) { movep(c); return; }
  if (op & 0x100) {                      /* dynamic bit op */
    bitop(c, (op >> 6) & 3, s.d[(op >> 9) & 7], mode, reg);
    return;
  }
  int top = (op >> 9) & 7, szb = (op >> 6) & 3;
  if (top == 4) {                        /* static bit op */
    uint32_t bit = fetch16(c) & 0xff;
    if (mode == 7 && reg == 4) raise(c, VEC_ILLEGAL);
    bitop(c, szb, bit, mode, reg);
    return;
  }
  if (szb == 3) {
    switch (top) {
      case 0: case 1: case 2: cmp2_chk2(c, size_from(top)); return;
      case 5: case 6: case 7:
        if (top >= 6 && (op & 0x3f) == 0x3c) { cas2(c, top == 6 ? 2 : 4); return; }
        cas(c, size_from(top - 5));
        return;
    }
    raise(c, VEC_ILLEGAL);
  }
  if (top == 7) { moves(c, size_from(szb)); return; }
  int size = size_from(szb);
  /* ORI/ANDI/EORI to CCR/SR */
  if (mode == 7 && reg == 4 && (top == 0 || top == 1 || top == 5)) {
    uint16_t imm = fetch16(c);
    if (szb == 0) {
      uint16_t v = ccr(s), i = imm & 0x1f;
      v = top == 0 ? (v | i) : top == 1 ? (v & i) : (v ^ i);
      s.sr = (uint16_t)((s.sr & 0xff00) | v);
      return;
    }
    if (szb == 1) {
      need_super(c);
      uint16_t v = s.sr;
      v = top == 0 ? (v | imm) : top == 1 ? (v & imm) : (v ^ imm);
      set_sr(s, v);
      return;
    }
    raise(c, VEC_ILLEGAL);
  }
  uint32_t imm = size == 4 ? fetch32(c) : size == 2 ? fetch16(c) : fetch16(c) & 0xff;
  if (top == 6) {                        /* CMPI: PC-relative allowed */
    if (mode == 1 || !is_valid(mode, reg) || (mode == 7 && reg == 4)) raise(c, VEC_ILLEGAL);
    ea_t e = decode_ea(c, mode, reg, size);
    do_sub(s, ea_read(c, e, size), imm, size, false, false, true);
    return;
  }
  if (!is_data_alterable(mode, reg)) raise(c, VEC_ILLEGAL);
  ea_t e = decode_ea(c, mode, reg, size);
  uint32_t v = ea_read(c, e, size), r;
  switch (top) {
    case 0: r = v | imm; logic_flags(s, r, size); break;
    case 1: r = v & imm; logic_flags(s, r, size); break;
    case 2: r = do_sub(s, v, imm, size, false, false, false); break;
    case 3: r = do_add(s, v, imm, size, false, false); break;
    case 5: r = v ^ imm; logic_flags(s, r, size); break;
    default: raise(c, VEC_ILLEGAL);
  }
  ea_write(c, e, size, r);
}

/* ---------------------------------------------------------------------------
 * Lines 1-3: MOVE, MOVEA
 * ------------------------------------------------------------------------- */

static void move(ctx_t &c) {
  state_t &s = c.s;
  uint16_t op = c.op;
  int size = (op >> 12) == 1 ? 1 : (op >> 12) == 3 ? 2 : 4;
  int smode = (op >> 3) & 7, sreg = op & 7, dmode = (op >> 6) & 7, dreg = (op >> 9) & 7;
  if (!is_valid(smode, sreg) || (size == 1 && smode == 1)) raise(c, VEC_ILLEGAL);
  if (dmode == 1) {                      /* MOVEA */
    if (size == 1) raise(c, VEC_ILLEGAL);
    ea_t se = decode_ea(c, smode, sreg, size);
    s.a[dreg] = sext(ea_read(c, se, size), size);
    return;
  }
  if (!is_data_alterable(dmode, dreg)) raise(c, VEC_ILLEGAL);
  ea_t se = decode_ea(c, smode, sreg, size);
  uint32_t v = ea_read(c, se, size);
  ea_t de = decode_ea(c, dmode, dreg, size);
  logic_flags(s, v, size);
  ea_write(c, de, size, v);
}

/* ---------------------------------------------------------------------------
 * Line 4
 * ------------------------------------------------------------------------- */

static void push32(state_t &s, uint32_t v) { s.a[7] -= 4; wr(s, s.a[7], 4, v); }
static uint32_t pop32(state_t &s) { uint32_t v = rd(s, s.a[7], 4); s.a[7] += 4; return v; }

static uint8_t bcd_add(state_t &s, uint8_t d, uint8_t src) {
  int x = fx(s) ? 1 : 0;
  int lo = (d & 0xf) + (src & 0xf) + x;
  int r = (d & 0xf0) + (src & 0xf0) + lo;
  if (lo > 9) r += 6;
  bool carry = r > 0x99;
  if (carry) r += 0x60;
  setf(s, SR_C | SR_X, carry);
  if (r & 0xff) s.sr &= ~SR_Z;
  setf(s, SR_N, r & 0x80);
  s.sr &= ~SR_V;
  return (uint8_t)r;
}

static uint8_t bcd_sub(state_t &s, uint8_t d, uint8_t src) {
  int x = fx(s) ? 1 : 0;
  int lo = (d & 0xf) - (src & 0xf) - x;
  int r = (d & 0xf0) - (src & 0xf0) + lo;
  if (lo < 0) r -= 6;
  bool borrow = r < 0;
  if (borrow) r -= 0x60;
  setf(s, SR_C | SR_X, borrow);
  if (r & 0xff) s.sr &= ~SR_Z;
  setf(s, SR_N, r & 0x80);
  s.sr &= ~SR_V;
  return (uint8_t)r;
}

static void movem(ctx_t &c) {
  state_t &s = c.s;
  uint16_t op = c.op;
  int size = (op & 0x40) ? 4 : 2, mode = (op >> 3) & 7, reg = op & 7;
  uint16_t list = fetch16(c);
  bool to_regs = op & 0x400;
  if (!to_regs) {
    if (mode == 4) {                     /* -(An): list bit 0 = A7 .. bit 15 = D0 */
      uint32_t a = s.a[reg];
      uint32_t init = a - size;          /* 68020+: An stored as initial value - size */
      for (int i = 0; i < 16; i++) {
        if (!(list & (1 << i))) continue;
        int r = 15 - i;
        a -= size;
        uint32_t v = r < 8 ? s.d[r] : (r - 8 == reg ? init : s.a[r - 8]);
        wr(s, a, size, v);
      }
      s.a[reg] = a;
      return;
    }
    if (!is_control(mode, reg) || (mode == 7 && reg >= 2)) raise(c, VEC_ILLEGAL);
    ea_t e = decode_ea(c, mode, reg, size);
    uint32_t a = e.addr;
    for (int r = 0; r < 16; r++) {
      if (!(list & (1 << r))) continue;
      wr(s, a, size, r < 8 ? s.d[r] : s.a[r - 8]);
      a += size;
    }
    return;
  }
  if (!(mode == 3 || is_control(mode, reg))) raise(c, VEC_ILLEGAL);
  uint32_t a = mode == 3 ? s.a[reg] : decode_ea(c, mode, reg, size).addr;
  uint32_t vals[16];
  for (int r = 0; r < 16; r++) {
    if (!(list & (1 << r))) continue;
    vals[r] = sext(rd(s, a, size), size);
    a += size;
  }
  for (int r = 0; r < 16; r++) {
    if (!(list & (1 << r))) continue;
    if (r < 8) s.d[r] = vals[r]; else s.a[r - 8] = vals[r];
  }
  if (mode == 3) s.a[reg] = a;
}

static void mull(ctx_t &c) {
  state_t &s = c.s;
  uint16_t ext = fetch16(c);
  int mode = (c.op >> 3) & 7, reg = c.op & 7;
  if (!is_data(mode, reg)) raise(c, VEC_ILLEGAL);
  ea_t e = decode_ea(c, mode, reg, 4);
  uint32_t src = ea_read(c, e, 4);
  int dl = (ext >> 12) & 7, dh = ext & 7;
  bool sgn = ext & 0x800, wide = ext & 0x400;
  uint64_t p = sgn ? (uint64_t)((int64_t)(int32_t)s.d[dl] * (int64_t)(int32_t)src) : (uint64_t)s.d[dl] * src;
  s.sr &= ~(SR_N | SR_Z | SR_V | SR_C);
  if (wide) {
    s.d[dl] = (uint32_t)p;
    s.d[dh] = (uint32_t)(p >> 32);
    setf(s, SR_N, p >> 63);
    setf(s, SR_Z, p == 0);
  } else {
    uint32_t lo = (uint32_t)p;
    s.d[dl] = lo;
    setf(s, SR_N, lo >> 31);
    setf(s, SR_Z, lo == 0);
    setf(s, SR_V, sgn ? (int64_t)p != (int64_t)(int32_t)lo : (p >> 32) != 0);
  }
}

static void divl(ctx_t &c) {
  state_t &s = c.s;
  uint16_t ext = fetch16(c);
  int mode = (c.op >> 3) & 7, reg = c.op & 7;
  if (!is_data(mode, reg)) raise(c, VEC_ILLEGAL);
  ea_t e = decode_ea(c, mode, reg, 4);
  uint32_t src = ea_read(c, e, 4);
  int dq = (ext >> 12) & 7, dr = ext & 7;
  bool sgn = ext & 0x800, wide = ext & 0x400;
  if (src == 0) {
    s.sr &= ~SR_C;
    raise_trap(c, VEC_ZERO_DIV);
  }
  bool ovf = false;
  uint32_t q = 0, r = 0;
  if (sgn) {
    int64_t a = wide ? (int64_t)(((uint64_t)s.d[dr] << 32) | s.d[dq]) : (int64_t)(int32_t)s.d[dq];
    int64_t d = (int32_t)src;
    if (a == INT64_MIN && d == -1) ovf = true;
    else {
      int64_t qq = a / d, rr = a % d;
      if (qq > INT32_MAX || qq < INT32_MIN) ovf = true;
      else { q = (uint32_t)qq; r = (uint32_t)rr; }
    }
  } else {
    uint64_t a = wide ? (((uint64_t)s.d[dr] << 32) | s.d[dq]) : s.d[dq];
    uint64_t qq = a / src, rr = a % src;
    if (qq > 0xffffffffull) ovf = true;
    else { q = (uint32_t)qq; r = (uint32_t)rr; }
  }
  s.sr &= ~SR_C;
  if (ovf) { s.sr |= SR_V; return; }
  s.sr &= ~(SR_N | SR_Z | SR_V);
  setf(s, SR_N, q >> 31);
  setf(s, SR_Z, q == 0);
  if (dr != dq) s.d[dr] = r;
  s.d[dq] = q;
}

static uint32_t *ctl_reg(state_t &s, uint16_t code) {
  switch (code) {
    case 0x000: return &s.sfc;
    case 0x001: return &s.dfc;
    case 0x002: return &s.cacr;
    case 0x003: return &s.tc;
    case 0x004: return &s.itt0;
    case 0x005: return &s.itt1;
    case 0x006: return &s.dtt0;
    case 0x007: return &s.dtt1;
    case 0x800: return &s.usp;
    case 0x801: return &s.vbr;
    case 0x803: return &s.msp;
    case 0x804: return &s.isp;
    case 0x805: return &s.mmusr;
    case 0x806: return &s.urp;
    case 0x807: return &s.srp;
  }
  return nullptr;
}

static void movec(ctx_t &c) {
  state_t &s = c.s;
  need_super(c);
  uint16_t ext = fetch16(c);
  uint16_t code = ext & 0xfff;
  int rn = (ext >> 12) & 15;
  uint32_t *p = ctl_reg(s, code);
  if (!p) raise(c, VEC_ILLEGAL);
  /* the active stack pointer is a7 */
  bool active = (code == 0x803 && (s.sr & SR_M)) || (code == 0x804 && !(s.sr & SR_M));
  if (code == 0x800 && !super(s)) active = true;
  if (c.op & 1) {
    uint32_t v = rn < 8 ? s.d[rn] : s.a[rn - 8];
    switch (code) {
      case 0x000: case 0x001: v &= 7; break;
      case 0x002: v &= 0x80008000; break;
      case 0x003: v &= 0xc000; break;
      case 0x004: case 0x005: case 0x006: case 0x007: v &= 0xffffe364; break;
      case 0x805: break;
      case 0x806: case 0x807: v &= 0xfffffe00; break;
    }
    if (active) s.a[7] = v; else *p = v;
    if ((code >= 0x003 && code <= 0x007) || code == 0x806 || code == 0x807) s.tlb_flush();
  } else {
    uint32_t v = active ? s.a[7] : *p;
    if (rn < 8) s.d[rn] = v; else s.a[rn - 8] = v;
  }
}

static void rte(ctx_t &c) {
  state_t &s = c.s;
  need_super(c);
  for (;;) {
    uint32_t sp = s.a[7];
    uint16_t nsr = (uint16_t)rd(s, sp, 2);
    uint32_t npc = rd(s, sp + 2, 4);
    uint16_t fv = (uint16_t)rd(s, sp + 6, 2);
    int fmt = fv >> 12, len;
    bool ct = false;
    uint32_t ea = 0;
    switch (fmt) {
      case 0: case 1: len = 8; break;
      case 2: case 3: len = 12; break;
      case 4: len = 16; break;
      case 7:
        len = 60;
        ct = rd(s, sp + 12, 2) & 0x2000;   /* SSW.CT: continue a trace, of the instruction at EA */
        if (ct) ea = rd(s, sp + 8, 4);
        break;
      default: raise(c, VEC_FORMAT);
    }
    if (fmt != 1) c.check_target(npc);
    s.a[7] = sp + len;
    set_sr(s, nsr);
    c.jump(npc);
    if (ct) throw insn_exc{VEC_TRACE, npc, 2, ea};
    if (fmt != 1) return;                /* throwaway: continue on the new stack */
  }
}

static void ext_insn(ctx_t &c) {
  state_t &s = c.s;
  int reg = c.op & 7, opm = (c.op >> 6) & 7;
  uint32_t v = s.d[reg];
  if (opm == 2) { v = (v & 0xffff0000) | ((uint32_t)(int8_t)v & 0xffff); logic_flags(s, v, 2); }
  else if (opm == 3) { v = (uint32_t)(int16_t)v; logic_flags(s, v, 4); }
  else { v = (uint32_t)(int8_t)v; logic_flags(s, v, 4); }
  s.d[reg] = v;
}

static void line4(ctx_t &c) {
  state_t &s = c.s;
  uint16_t op = c.op;
  int mode = (op >> 3) & 7, reg = op & 7;
  int szb = (op >> 6) & 3;

  if ((op & 0xf1c0) == 0x41c0) {         /* LEA (EXTB.L is 0x49c0 with mode 0) */
    if ((op & 0xfff8) == 0x49c0) { ext_insn(c); return; }
    if (!is_control(mode, reg)) raise(c, VEC_ILLEGAL);
    s.a[(op >> 9) & 7] = decode_ea(c, mode, reg, 4).addr;
    return;
  }
  if ((op & 0xf140) == 0x4100) {         /* CHK.W (0x4180) / CHK.L (0x4100) */
    int size = (op & 0x80) ? 2 : 4;
    if (!is_data(mode, reg)) raise(c, VEC_ILLEGAL);
    ea_t e = decode_ea(c, mode, reg, size);
    int32_t bound = (int32_t)sext(ea_read(c, e, size), size);
    int32_t v = (int32_t)sext(s.d[(op >> 9) & 7], size);
    s.sr &= ~(SR_Z | SR_V | SR_C);
    if (v == 0) s.sr |= SR_Z;
    if (v < 0) { s.sr |= SR_N; raise_trap(c, VEC_CHK); }
    if (v > bound) { s.sr &= ~SR_N; raise_trap(c, VEC_CHK); }
    return;
  }
  switch (op & 0xffc0) {
    case 0x40c0:                         /* MOVE from SR */
      if (!is_data_alterable(mode, reg)) raise(c, VEC_ILLEGAL);   /* an invalid EA is illegal before privileged */
      need_super(c);
      { ea_t e = decode_ea(c, mode, reg, 2); ea_write(c, e, 2, s.sr); }
      return;
    case 0x42c0:                         /* MOVE from CCR */
      if (!is_data_alterable(mode, reg)) raise(c, VEC_ILLEGAL);
      { ea_t e = decode_ea(c, mode, reg, 2); ea_write(c, e, 2, ccr(s)); }
      return;
    case 0x44c0:                         /* MOVE to CCR */
      if (!is_data(mode, reg)) raise(c, VEC_ILLEGAL);
      { ea_t e = decode_ea(c, mode, reg, 2); s.sr = (uint16_t)((s.sr & 0xff00) | (ea_read(c, e, 2) & 0x1f)); }
      return;
    case 0x46c0:                         /* MOVE to SR */
      if (!is_data(mode, reg)) raise(c, VEC_ILLEGAL);   /* an invalid EA is illegal before privileged */
      need_super(c);
      { ea_t e = decode_ea(c, mode, reg, 2); set_sr(s, (uint16_t)ea_read(c, e, 2)); }
      return;
    case 0x4800:
      if (mode == 1) {                   /* LINK.L */
        int32_t d = (int32_t)fetch32(c);
        push32(s, s.a[reg]);
        s.a[reg] = s.a[7];
        s.a[7] += (uint32_t)d;
        return;
      }
      if (!is_data_alterable(mode, reg)) raise(c, VEC_ILLEGAL);
      {                                  /* NBCD */
        ea_t e = decode_ea(c, mode, reg, 1);
        uint8_t v = (uint8_t)ea_read(c, e, 1);
        ea_write(c, e, 1, bcd_sub(s, 0, v));
      }
      return;
    case 0x4840:
      if (mode == 0) {                   /* SWAP */
        uint32_t v = (s.d[reg] << 16) | (s.d[reg] >> 16);
        s.d[reg] = v;
        logic_flags(s, v, 4);
        return;
      }
      if (mode == 1) raise(c, VEC_ILLEGAL);   /* BKPT: illegal on the 68040 */
      if (!is_control(mode, reg)) raise(c, VEC_ILLEGAL);
      { uint32_t a = decode_ea(c, mode, reg, 4).addr; push32(s, a); }   /* PEA */
      return;
    case 0x4880: case 0x48c0:
      if (mode == 0) { ext_insn(c); return; }
      movem(c);
      return;
    case 0x4ac0:
      if (op == 0x4afc) raise(c, VEC_ILLEGAL);  /* ILLEGAL */
      if (!is_data_alterable(mode, reg)) raise(c, VEC_ILLEGAL);
      {                                  /* TAS */
        ea_t e = decode_ea(c, mode, reg, 1);
        uint32_t v = ea_read(c, e, 1);
        logic_flags(s, v, 1);
        ea_write(c, e, 1, v | 0x80);
      }
      return;
    case 0x4c00: mull(c); return;
    case 0x4c40: divl(c); return;
    case 0x4c80: case 0x4cc0: movem(c); return;
    case 0x4e80:                         /* JSR */
      if (!is_control(mode, reg)) raise(c, VEC_ILLEGAL);
      { uint32_t a = decode_ea(c, mode, reg, 4).addr; c.check_target(a); push32(s, c.pc); c.jump(a); }
      return;
    case 0x4ec0:                         /* JMP */
      if (!is_control(mode, reg)) raise(c, VEC_ILLEGAL);
      c.jump(decode_ea(c, mode, reg, 4).addr);
      return;
  }
  if ((op & 0xff00) == 0x4e00 && (op & 0xf0) >= 0x40 && (op & 0xc0) == 0x40) {
    switch (op & 0xfff8) {
      case 0x4e40: case 0x4e48:          /* TRAP #n */
        throw insn_exc{VEC_TRAP0 + (op & 15), c.pc, 0, 0};
      case 0x4e50: {                     /* LINK.W */
        int32_t d = (int16_t)fetch16(c);
        push32(s, s.a[reg]);
        s.a[reg] = s.a[7];
        s.a[7] += (uint32_t)d;
        return;
      }
      case 0x4e58:                       /* UNLK */
        s.a[7] = s.a[reg];
        s.a[reg] = pop32(s);
        return;
      case 0x4e60: need_super(c); s.usp = s.a[reg]; return;   /* MOVE An,USP */
      case 0x4e68: need_super(c); s.a[reg] = s.usp; return;   /* MOVE USP,An */
    }
    switch (op) {
      case 0x4e70: need_super(c); s.bus->reset_devices(); return;   /* RESET */
      case 0x4e71: return;                                          /* NOP */
      case 0x4e72: {                                                /* STOP */
        uint16_t v = fetch16(c);
        need_super(c);
        set_sr(s, v);
        s.stopped = true;
        return;
      }
      case 0x4e73: rte(c); return;
      case 0x4e74: {                                                /* RTD */
        int32_t d = (int16_t)fetch16(c);
        c.jump(pop32(s));
        s.a[7] += (uint32_t)d;
        return;
      }
      case 0x4e75: c.jump(pop32(s)); return;                         /* RTS */
      case 0x4e76: if (s.sr & SR_V) raise_trap(c, VEC_TRAPV); return;
      case 0x4e77: {                                                /* RTR */
        uint16_t v = (uint16_t)rd(s, s.a[7], 2);
        s.a[7] += 2;
        s.sr = (uint16_t)((s.sr & 0xff00) | (v & 0x1f));
        c.jump(pop32(s));
        return;
      }
      case 0x4e7a: case 0x4e7b: movec(c); return;
    }
    raise(c, VEC_ILLEGAL);
  }
  if (szb == 3) raise(c, VEC_ILLEGAL);
  /* only NEGX, CLR, NEG, NOT and TST are left: any other opword is illegal,
   * raised at decode before the EA's (An)+ / -(An) touches the register */
  switch (op & 0xff00) {
    case 0x4000: case 0x4200: case 0x4400: case 0x4600: case 0x4a00: break;
    default: raise(c, VEC_ILLEGAL);
  }
  int size = size_from(szb);
  if (!is_data_alterable(mode, reg)) {
    if ((op & 0xff00) == 0x4a00 && is_valid(mode, reg) && !(size == 1 && mode == 1)) {
      ea_t e = decode_ea(c, mode, reg, size);   /* TST: any mode on the 68020+ */
      logic_flags(s, ea_read(c, e, size), size);
      return;
    }
    raise(c, VEC_ILLEGAL);
  }
  ea_t e = decode_ea(c, mode, reg, size);
  switch (op & 0xff00) {
    case 0x4000: ea_write(c, e, size, do_sub(s, 0, ea_read(c, e, size), size, fx(s), true, false)); return;  /* NEGX */
    case 0x4200: ea_write(c, e, size, 0); logic_flags(s, 0, size); return;             /* CLR */
    case 0x4400: ea_write(c, e, size, do_sub(s, 0, ea_read(c, e, size), size, false, false, false)); return; /* NEG */
    case 0x4600: { uint32_t v = ~ea_read(c, e, size); logic_flags(s, v, size); ea_write(c, e, size, v); return; } /* NOT */
    case 0x4a00: logic_flags(s, ea_read(c, e, size), size); return;                                          /* TST */
  }
  raise(c, VEC_ILLEGAL);
}

/* ---------------------------------------------------------------------------
 * Line 5: ADDQ, SUBQ, Scc, DBcc, TRAPcc
 * ------------------------------------------------------------------------- */

static void line5(ctx_t &c) {
  state_t &s = c.s;
  uint16_t op = c.op;
  int mode = (op >> 3) & 7, reg = op & 7, cc = (op >> 8) & 15;
  if (((op >> 6) & 3) == 3) {
    if (mode == 1) {                     /* DBcc */
      int16_t d = (int16_t)fetch16(c);
      c.check_target(c.ipc + 2 + (uint32_t)(int32_t)d);
      if (cond_true(s.sr, cc)) return;
      uint16_t cnt = (uint16_t)(s.d[reg] - 1);
      s.d[reg] = (s.d[reg] & 0xffff0000) | cnt;
      if (cnt != 0xffff) c.jump(c.ipc + 2 + (uint32_t)(int32_t)d);
      return;
    }
    if (mode == 7 && reg >= 2 && reg <= 4) {   /* TRAPcc */
      if (reg == 2) fetch16(c);
      if (reg == 3) fetch32(c);
      if (cond_true(s.sr, cc)) raise_trap(c, VEC_TRAPV);
      return;
    }
    if (!is_data_alterable(mode, reg)) raise(c, VEC_ILLEGAL);
    ea_t e = decode_ea(c, mode, reg, 1);   /* Scc */
    ea_write(c, e, 1, cond_true(s.sr, cc) ? 0xff : 0);
    return;
  }
  int size = size_from((op >> 6) & 3);
  uint32_t q = (op >> 9) & 7;
  if (q == 0) q = 8;
  if (mode == 1) {                       /* An: whole register, no flags */
    if (size == 1) raise(c, VEC_ILLEGAL);
    s.a[reg] += (op & 0x100) ? (uint32_t)-q : q;
    return;
  }
  if (!is_data_alterable(mode, reg)) raise(c, VEC_ILLEGAL);
  ea_t e = decode_ea(c, mode, reg, size);
  uint32_t v = ea_read(c, e, size);
  v = (op & 0x100) ? do_sub(s, v, q, size, false, false, false) : do_add(s, v, q, size, false, false);
  ea_write(c, e, size, v);
}

/* ---------------------------------------------------------------------------
 * Line 6: Bcc, BRA, BSR
 * ------------------------------------------------------------------------- */

static void line6(ctx_t &c) {
  state_t &s = c.s;
  int cc = (c.op >> 8) & 15;
  int32_t d = (int8_t)(c.op & 0xff);
  uint32_t base = c.ipc + 2;
  if (d == 0) d = (int16_t)fetch16(c);
  else if (d == -1) d = (int32_t)fetch32(c);
  if (cc == 1) {                         /* BSR */
    c.check_target(base + (uint32_t)d);
    push32(s, c.pc);
    c.jump(base + (uint32_t)d);
    return;
  }
  c.check_target(base + (uint32_t)d);
  if (cond_true(s.sr, cc)) c.jump(base + (uint32_t)d);
}

/* ---------------------------------------------------------------------------
 * Lines 8, 9, B, C, D: OR/SUB/CMP/EOR/AND/ADD and friends
 * ------------------------------------------------------------------------- */

static void divw(ctx_t &c, bool sgn) {
  state_t &s = c.s;
  int mode = (c.op >> 3) & 7, reg = c.op & 7, dn = (c.op >> 9) & 7;
  if (!is_data(mode, reg)) raise(c, VEC_ILLEGAL);
  ea_t e = decode_ea(c, mode, reg, 2);
  uint32_t src = ea_read(c, e, 2);
  if (src == 0) { s.sr &= ~SR_C; raise_trap(c, VEC_ZERO_DIV); }
  uint32_t a = s.d[dn];
  s.sr &= ~SR_C;
  if (sgn) {
    int32_t d = (int16_t)src;
    if ((int32_t)a == INT32_MIN && d == -1) { s.sr |= SR_V; return; }
    int32_t q = (int32_t)a / d, r = (int32_t)a % d;
    if (q > 32767 || q < -32768) { s.sr |= SR_V; return; }
    s.d[dn] = ((uint32_t)(r & 0xffff) << 16) | (uint32_t)(q & 0xffff);
    s.sr &= ~(SR_N | SR_Z | SR_V);
    setf(s, SR_N, q & 0x8000);
    setf(s, SR_Z, q == 0);
  } else {
    uint32_t q = a / src, r = a % src;
    if (q > 0xffff) { s.sr |= SR_V; return; }
    s.d[dn] = (r << 16) | q;
    s.sr &= ~(SR_N | SR_Z | SR_V);
    setf(s, SR_N, q & 0x8000);
    setf(s, SR_Z, q == 0);
  }
}

static void mulw(ctx_t &c, bool sgn) {
  state_t &s = c.s;
  int mode = (c.op >> 3) & 7, reg = c.op & 7, dn = (c.op >> 9) & 7;
  if (!is_data(mode, reg)) raise(c, VEC_ILLEGAL);
  ea_t e = decode_ea(c, mode, reg, 2);
  uint32_t src = ea_read(c, e, 2);
  uint32_t r = sgn ? (uint32_t)((int32_t)(int16_t)s.d[dn] * (int32_t)(int16_t)src)
                   : (s.d[dn] & 0xffff) * src;
  s.d[dn] = r;
  logic_flags(s, r, 4);
}

/* ABCD/SBCD/ADDX/SUBX: Dy,Dx or -(Ay),-(Ax) */
static void xop(ctx_t &c, int size, int kind) {
  state_t &s = c.s;
  int rx = (c.op >> 9) & 7, ry = c.op & 7;
  uint32_t src, dst, addr = 0;
  bool mem = c.op & 8;
  if (mem) {
    s.a[ry] -= (size == 1 && ry == 7) ? 2 : size;
    src = rd(s, s.a[ry], size);
    s.a[rx] -= (size == 1 && rx == 7) ? 2 : size;
    addr = s.a[rx];
    dst = rd(s, addr, size);
  } else {
    src = s.d[ry] & szmask(size);
    dst = s.d[rx] & szmask(size);
  }
  uint32_t r;
  switch (kind) {
    case 0: r = bcd_add(s, (uint8_t)dst, (uint8_t)src); break;
    case 1: r = bcd_sub(s, (uint8_t)dst, (uint8_t)src); break;
    case 2: r = do_add(s, dst, src, size, fx(s), true); break;
    default: r = do_sub(s, dst, src, size, fx(s), true, false); break;
  }
  if (mem) wr(s, addr, size, r);
  else s.d[rx] = (s.d[rx] & ~szmask(size)) | (r & szmask(size));
}

static void pack_unpk(ctx_t &c, bool unpk) {
  state_t &s = c.s;
  int rx = (c.op >> 9) & 7, ry = c.op & 7;
  uint16_t adj = fetch16(c);
  bool mem = c.op & 8;
  if (!unpk) {
    uint32_t v;
    if (mem) {
      s.a[ry] -= 2;
      v = rd(s, s.a[ry], 2);
    } else v = s.d[ry] & 0xffff;
    v = (v + adj) & 0xffff;
    uint8_t r = (uint8_t)(((v >> 4) & 0xf0) | (v & 0xf));
    if (mem) { s.a[rx] -= (rx == 7) ? 2 : 1; wr(s, s.a[rx], 1, r); }
    else s.d[rx] = (s.d[rx] & ~0xffu) | r;
  } else {
    uint32_t v;
    if (mem) { s.a[ry] -= (ry == 7) ? 2 : 1; v = rd(s, s.a[ry], 1); }
    else v = s.d[ry] & 0xff;
    uint16_t r = (uint16_t)((((v << 4) & 0xf00) | (v & 0xf)) + adj);
    if (mem) { s.a[rx] -= 2; wr(s, s.a[rx], 2, r); }
    else s.d[rx] = (s.d[rx] & ~0xffffu) | r;
  }
}

static void exg(ctx_t &c) {
  state_t &s = c.s;
  int rx = (c.op >> 9) & 7, ry = c.op & 7, opm = (c.op >> 3) & 0x1f;
  uint32_t t;
  switch (opm) {
    case 0x08: t = s.d[rx]; s.d[rx] = s.d[ry]; s.d[ry] = t; return;
    case 0x09: t = s.a[rx]; s.a[rx] = s.a[ry]; s.a[ry] = t; return;
    case 0x11: t = s.d[rx]; s.d[rx] = s.a[ry]; s.a[ry] = t; return;
  }
  raise(c, VEC_ILLEGAL);
}

/* the ALU lines: 8 OR, 9 SUB, B CMP/EOR, C AND, D ADD */
static void alu_line(ctx_t &c) {
  state_t &s = c.s;
  uint16_t op = c.op;
  int line = op >> 12, opm = (op >> 6) & 7, mode = (op >> 3) & 7, reg = op & 7, dn = (op >> 9) & 7;

  if (line == 8) {
    if (opm == 3) { divw(c, false); return; }
    if (opm == 7) { divw(c, true); return; }
    if ((op & 0x1f0) == 0x100) { xop(c, 1, 1); return; }      /* SBCD */
    if ((op & 0x1f0) == 0x140) { pack_unpk(c, false); return; }
    if ((op & 0x1f0) == 0x180) { pack_unpk(c, true); return; }
  }
  if (line == 0xc) {
    if (opm == 3) { mulw(c, false); return; }
    if (opm == 7) { mulw(c, true); return; }
    if ((op & 0x1f0) == 0x100) { xop(c, 1, 0); return; }      /* ABCD */
    if ((op & 0x130) == 0x100) { exg(c); return; }
  }
  if (line == 9 || line == 0xd || line == 0xb) {
    if (opm == 3 || opm == 7) {          /* SUBA / ADDA / CMPA */
      int size = opm == 3 ? 2 : 4;
      if (!is_valid(mode, reg)) raise(c, VEC_ILLEGAL);
      ea_t e = decode_ea(c, mode, reg, size);
      uint32_t v = sext(ea_read(c, e, size), size);
      if (line == 0xb) do_sub(s, s.a[dn], v, 4, false, false, true);
      else if (line == 9) s.a[dn] -= v;
      else s.a[dn] += v;
      return;
    }
  }
  int size = size_from(opm & 3);
  if ((line == 9 || line == 0xd) && (op & 0x130) == 0x100) {   /* SUBX / ADDX */
    xop(c, size, line == 0xd ? 2 : 3);
    return;
  }
  if (line == 0xb && opm >= 4 && mode == 1) {                  /* CMPM (Ay)+,(Ax)+ */
    uint32_t src = rd(s, s.a[reg], size);
    s.a[reg] += (size == 1 && reg == 7) ? 2 : size;
    uint32_t dst = rd(s, s.a[dn], size);
    s.a[dn] += (size == 1 && dn == 7) ? 2 : size;
    do_sub(s, dst, src, size, false, false, true);
    return;
  }
  bool to_ea = opm & 4;
  if (line == 0xb && !to_ea) {           /* CMP <ea>,Dn */
    if (!is_valid(mode, reg) || (size == 1 && mode == 1)) raise(c, VEC_ILLEGAL);
    ea_t e = decode_ea(c, mode, reg, size);
    do_sub(s, s.d[dn], ea_read(c, e, size), size, false, false, true);
    return;
  }
  if (!to_ea) {                          /* <ea>,Dn */
    bool logic = line == 8 || line == 0xc;
    if (!is_valid(mode, reg) || (mode == 1 && (logic || size == 1))) raise(c, VEC_ILLEGAL);
    ea_t e = decode_ea(c, mode, reg, size);
    uint32_t src = ea_read(c, e, size), d = s.d[dn], r;
    switch (line) {
      case 8: r = d | src; logic_flags(s, r, size); break;
      case 0xc: r = d & src; logic_flags(s, r, size); break;
      case 9: r = do_sub(s, d, src, size, false, false, false); break;
      default: r = do_add(s, d, src, size, false, false); break;
    }
    s.d[dn] = (d & ~szmask(size)) | (r & szmask(size));
    return;
  }
  /* Dn,<ea> (EOR is always this form) */
  if (line == 0xb ? !is_data_alterable(mode, reg) : !is_mem_alterable(mode, reg)) raise(c, VEC_ILLEGAL);
  ea_t e = decode_ea(c, mode, reg, size);
  uint32_t d = ea_read(c, e, size), src = s.d[dn], r;
  switch (line) {
    case 8: r = d | src; logic_flags(s, r, size); break;
    case 0xc: r = d & src; logic_flags(s, r, size); break;
    case 0xb: r = d ^ src; logic_flags(s, r, size); break;
    case 9: r = do_sub(s, d, src, size, false, false, false); break;
    default: r = do_add(s, d, src, size, false, false); break;
  }
  ea_write(c, e, size, r);
}

/* ---------------------------------------------------------------------------
 * Line E: shifts, rotates, bit fields
 * ------------------------------------------------------------------------- */

/* type 0 AS, 1 LS, 2 ROX, 3 RO */
static uint32_t shift(state_t &s, int type, bool left, uint32_t v, int count, int size) {
  uint32_t m = szmask(size), top = msb(size);
  v &= m;
  bool c = false, x = fx(s), vflag = false;
  for (int i = 0; i < count; i++) {
    bool out;
    if (left) {
      out = v & top;
      uint32_t in = type == 2 ? (x ? 1 : 0) : type == 3 ? (out ? 1 : 0) : 0;
      uint32_t nv = ((v << 1) | in) & m;
      if (type == 0 && ((nv ^ v) & top)) vflag = true;   /* ASL: the sign changed */
      v = nv;
    } else {
      out = v & 1;
      uint32_t in = type == 0 ? (v & top) : type == 2 ? (x ? top : 0) : type == 3 ? (out ? top : 0) : 0;
      v = ((v >> 1) | in) & m;
    }
    c = out;
    if (type == 2) x = out;
  }
  s.sr &= ~(SR_N | SR_Z | SR_V | SR_C);
  if (count == 0) {
    if (type == 2 && fx(s)) s.sr |= SR_C;  /* ROXd by 0: C = X */
  } else {
    if (c) s.sr |= SR_C;
    if (vflag) s.sr |= SR_V;
    if (type == 2) setf(s, SR_X, x);
    else if (type != 3) setf(s, SR_X, c);  /* RO leaves X alone */
  }
  if (v & top) s.sr |= SR_N;
  if (v == 0) s.sr |= SR_Z;
  return v;
}

static void bitfield(ctx_t &c) {
  state_t &s = c.s;
  uint16_t op = c.op;
  int kind = (op >> 8) & 7, mode = (op >> 3) & 7, reg = op & 7;
  /* 0 BFTST 1 BFEXTU 2 BFCHG 3 BFEXTS 4 BFCLR 5 BFFFO 6 BFSET 7 BFINS */
  uint16_t ext = fetch16(c);
  int32_t off = (ext & 0x800) ? (int32_t)s.d[(ext >> 6) & 7] : (ext >> 6) & 31;
  int w = (ext & 0x20) ? (int)(s.d[ext & 7] & 31) : (ext & 31);
  if (w == 0) w = 32;
  int dx = (ext >> 12) & 7;
  bool write = kind == 2 || kind == 4 || kind == 6 || kind == 7;
  if (mode == 1 || !is_valid(mode, reg) || (mode == 7 && reg == 4)) raise(c, VEC_ILLEGAL);
  if (mode != 0 && (write ? !is_control(mode, reg) || (mode == 7 && reg >= 2) : !is_control(mode, reg)))
    raise(c, VEC_ILLEGAL);
  uint64_t fmask = (w == 32) ? 0xffffffffull : ((1ull << w) - 1);
  uint32_t field;
  uint64_t cont = 0;
  int sh = 0, nbytes = 0;
  uint32_t addr = 0;
  if (mode == 0) {
    int o = off & 31;
    uint32_t v = s.d[reg];
    uint32_t rot = o ? (v << o) | (v >> (32 - o)) : v;
    field = (uint32_t)(rot >> (32 - w)) & (uint32_t)fmask;
  } else {
    ea_t e = decode_ea(c, mode, reg, 1);
    addr = e.addr + (uint32_t)(off >> 3);
    int bo = off & 7;
    nbytes = (bo + w + 7) >> 3;
    for (int i = 0; i < nbytes; i++) cont = (cont << 8) | rd(s, addr + i, 1);
    sh = nbytes * 8 - bo - w;
    field = (uint32_t)((cont >> sh) & fmask);
  }
  s.sr &= ~(SR_N | SR_Z | SR_V | SR_C);
  if (field & (1u << (w - 1))) s.sr |= SR_N;
  if (field == 0) s.sr |= SR_Z;
  uint32_t nf = field;
  switch (kind) {
    case 0: return;
    case 1: s.d[dx] = field; return;
    case 3: s.d[dx] = w == 32 ? field : (uint32_t)((int32_t)(field << (32 - w)) >> (32 - w)); return;
    case 5: {
      int n = 0;
      while (n < w && !(field & (1u << (w - 1 - n)))) n++;
      s.d[dx] = (uint32_t)off + (uint32_t)n;
      return;
    }
    case 2: nf = ~field; break;
    case 4: nf = 0; break;
    case 6: nf = 0xffffffff; break;
    case 7:
      nf = s.d[dx];
      s.sr &= ~(SR_N | SR_Z);
      if (nf & (1u << (w - 1)) & (uint32_t)fmask) s.sr |= SR_N;
      if ((nf & (uint32_t)fmask) == 0) s.sr |= SR_Z;
      break;
  }
  nf &= (uint32_t)fmask;
  if (mode == 0) {
    int o = off & 31;
    uint32_t v = s.d[reg];
    uint32_t mm = (uint32_t)(fmask << (32 - w));   /* field mask at the top */
    uint32_t rot = o ? (v << o) | (v >> (32 - o)) : v;
    rot = (rot & ~mm) | (nf << (32 - w));
    s.d[reg] = o ? (rot >> o) | (rot << (32 - o)) : rot;
    return;
  }
  /* The field can cross into a page that is not writable, and the fault
   * restarts the instruction: BFCHG would flip the bytes already stored back.
   * So take that fault before any byte changes, by storing one back as it is.
   * BFCLR, BFSET and BFINS come to the same bytes again; as in the uisa flows
   * they check only where a routine runs them (a register offset or width, or
   * a field of 5 bytes). */
  if (kind == 2 || (ext & 0x820) || nbytes == 5) {
    for (int i = 0; i < nbytes; i++) {
      uint32_t pa;
      if ((i == 0 || ((addr + i) & 0xfff) == 0) && !mmu_translate(s, addr + i, true, dfc(s), pa, true, nullptr))
        wr(s, addr + i, 1, (uint32_t)(cont >> (8 * (nbytes - 1 - i))) & 0xff);
    }
  }
  cont = (cont & ~(fmask << sh)) | ((uint64_t)nf << sh);
  for (int i = 0; i < nbytes; i++) wr(s, addr + i, 1, (uint32_t)(cont >> (8 * (nbytes - 1 - i))) & 0xff);
}

static void lineE(ctx_t &c) {
  state_t &s = c.s;
  uint16_t op = c.op;
  if ((op & 0xf8c0) == 0xe8c0) { bitfield(c); return; }
  if (((op >> 6) & 3) == 3) {            /* memory, word, by 1 */
    int mode = (op >> 3) & 7, reg = op & 7;
    if (op & 0x800) raise(c, VEC_ILLEGAL);
    if (!is_mem_alterable(mode, reg)) raise(c, VEC_ILLEGAL);
    ea_t e = decode_ea(c, mode, reg, 2);
    uint32_t v = ea_read(c, e, 2);
    v = shift(s, (op >> 9) & 3, op & 0x100, v, 1, 2);
    ea_write(c, e, 2, v);
    return;
  }
  int size = size_from((op >> 6) & 3), reg = op & 7;
  int cnt = (op >> 9) & 7;
  int count = (op & 0x20) ? (int)(s.d[cnt] & 63) : (cnt ? cnt : 8);
  uint32_t v = shift(s, (op >> 3) & 3, op & 0x100, s.d[reg], count, size);
  s.d[reg] = (s.d[reg] & ~szmask(size)) | v;
}

/* ---------------------------------------------------------------------------
 * Line F: FPU, CINV/CPUSH, PFLUSH, PTEST, MOVE16
 * ------------------------------------------------------------------------- */

/* MOVE16 (68040 UM section 1 note 7, M68000PRM MOVE16): the 16-byte line
 * holding the source address to the line holding the destination address
 * (the low 4 bits of both are ignored).  (Ax)+,(Ay)+ with Ax = Ay is MOVE16
 * (Ax),(Ay)+: the line is copied over itself and the register is
 * incremented once.  The postincrements follow the copy, so an access fault
 * restarts the instruction with the registers untouched.  A fault reports a
 * MOVE16 line transfer (SSW TT = 01, SIZE = line; RW set on the read side,
 * clear on the write side) at the instruction's effective address for that
 * side (FA, as the 68040's "initial address for the access"). */
static void move16_copy(state_t &s, uint32_t src, uint32_t dst) {
  uint32_t buf[4];
  uint32_t side = src;
  try {
    for (int i = 0; i < 4; i++) buf[i] = rd(s, (src & ~15u) + 4 * i, 4);
    side = dst;
    for (int i = 0; i < 4; i++) wr(s, (dst & ~15u) + 4 * i, 4, buf[i]);
  } catch (access_fault &f) {
    f.ssw = (uint16_t)((f.ssw & ~0x0078u) | SSW_SIZE_LINE | SSW_TT_MOVE16);
    f.addr = side;
    throw;
  }
}

static void move16(ctx_t &c) {
  state_t &s = c.s;
  uint16_t op = c.op;
  if ((op & 0xfff8) == 0xf620) {         /* (Ax)+,(Ay)+ */
    uint16_t ext = fetch16(c);
    if (!(ext & 0x8000)) raise(c, VEC_LINE_F);
    int ax = op & 7, ay = (ext >> 12) & 7;
    move16_copy(s, s.a[ax], s.a[ay]);
    s.a[ax] += 16;
    if (ay != ax) s.a[ay] += 16;
    return;
  }
  uint32_t absa = fetch32(c);
  int ay = op & 7, k = (op >> 3) & 3;
  /* 0: (Ay)+,xxx  1: xxx,(Ay)+  2: (Ay),xxx  3: xxx,(Ay) */
  if (k == 0 || k == 2) move16_copy(s, s.a[ay], absa);
  else move16_copy(s, absa, s.a[ay]);
  if (k < 2) s.a[ay] += 16;
}

static void lineF(ctx_t &c) {
  state_t &s = c.s;
  uint16_t op = c.op;
  int cpid = (op >> 9) & 7;
  if (cpid == 1) { exec_fpu(c); return; }
  if ((op & 0xff00) == 0xf400) { need_super(c); return; }     /* CINV/CPUSH: no caches modeled */
  if ((op & 0xffe0) == 0xf500) { need_super(c); s.tlb_flush(); return; }   /* PFLUSH (all forms flush everything) */
  if ((op & 0xffd8) == 0xf548) {                              /* PTESTW / PTESTR (An) */
    need_super(c);
    uint32_t va = s.a[op & 7], pa, mmusr = 0;
    bool w = !(op & 0x20);
    mmu_translate(s, va, w, (int)(s.dfc & 7), pa, true, &mmusr);
    s.mmusr = mmusr;
    return;
  }
  if ((op & 0xffe0) == 0xf600 || (op & 0xfff8) == 0xf620) { move16(c); return; }
  raise(c, VEC_LINE_F);
}

/* ---------------------------------------------------------------------------
 * Dispatch
 * ------------------------------------------------------------------------- */

void exec_insn(ctx_t &c) {
  switch (c.op >> 12) {
    case 0x0: line0(c); break;
    case 0x1: case 0x2: case 0x3: move(c); break;
    case 0x4: line4(c); break;
    case 0x5: line5(c); break;
    case 0x6: line6(c); break;
    case 0x7:
      if (c.op & 0x100) raise(c, VEC_ILLEGAL);
      c.s.d[(c.op >> 9) & 7] = (uint32_t)(int8_t)(c.op & 0xff);   /* MOVEQ */
      logic_flags(c.s, c.s.d[(c.op >> 9) & 7], 4);
      break;
    case 0xa: raise(c, VEC_LINE_A);
    case 0xe: lineE(c); break;
    case 0xf: lineF(c); break;
    default: alu_line(c); break;
  }
  c.s.pc = c.pc;
}
