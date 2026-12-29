/* The FPU: a 68040's, computing in extended precision. Registers hold 80 bits
 * and every result is rounded once, at the FPCR's precision or the
 * instruction's (FS* / FD*), whose exponent range applies too: fx80.hh.
 * Loads of single and double are exact, FMOVE.X and FMOVEM.X move the bits.
 * NaN operands follow the 68881's rules, applied here before the arithmetic;
 * the default NaN is all ones. UNFL is set for a result that is tiny before
 * rounding, exact or not. Denormalized and unnormalized extended operands,
 * which a 68040 gives to its software (vector 55), are computed here.
 *
 * The condition codes, quotient byte and the exception status / accrued bits
 * are maintained; enabled FP exception traps are not taken. The
 * transcendentals, FMOD / FREM and packed decimal trap to the system's
 * software, as on a 68040 (vectors 11 and 55), with the operands in the FSAVE
 * frame; FINT, FINTRZ, FSCALE, FGETEXP, FGETMAN and FMOVECR, which a 68040
 * traps too, are computed here.
 */
#include <cstdio>
#include <cstring>
#include "cpu_int.hh"

bool cond_true(uint16_t sr, int cc);

enum : uint32_t {
  FPSR_N = 1u << 27, FPSR_Z = 1u << 26, FPSR_I = 1u << 25, FPSR_NAN = 1u << 24,
  FPSR_BSUN = 1u << 15, FPSR_SNAN = 1u << 14, FPSR_OPERR = 1u << 13, FPSR_OVFL = 1u << 12,
  FPSR_UNFL = 1u << 11, FPSR_DZ = 1u << 10, FPSR_INEX2 = 1u << 9, FPSR_INEX1 = 1u << 8,
  FPSR_A_IOP = 1u << 7, FPSR_A_OVFL = 1u << 6, FPSR_A_UNFL = 1u << 5, FPSR_A_DZ = 1u << 4,
  FPSR_A_INEX = 1u << 3,
};

static const uint64_t X_QBIT = 1ull << 62;
static bool x_snan(const fpx_t &x) { return fx80::is_nan(x) && !(x.m & X_QBIT); }

/* ---------------------------------------------------------------------------
 * FPSR bookkeeping
 * ------------------------------------------------------------------------- */

static void set_cc(state_t &s, const fpx_t &r) {
  s.fpsr &= ~(FPSR_N | FPSR_Z | FPSR_I | FPSR_NAN);
  if (fx80::neg(r)) s.fpsr |= FPSR_N;
  if (fx80::is_nan(r)) s.fpsr |= FPSR_NAN;
  else if (fx80::is_inf(r)) s.fpsr |= FPSR_I;
  else if (fx80::is_zero(r)) s.fpsr |= FPSR_Z;
}

static void begin_op(state_t &s) {
  s.fpsr &= ~0xff00u;                     /* exception status is per instruction */
}
static int rmode(const state_t &s) { return (s.fpcr >> 4) & 3; }
static int rprec(const state_t &s) {      /* 0 extended, 1 single, 2 double */
  int p = (s.fpcr >> 6) & 3;
  return p == 3 ? 2 : p;                  /* (3 acts as double: FPSP round.S) */
}

static void end_op(state_t &s) {
  /* accrued bits */
  if (s.fpsr & (FPSR_BSUN | FPSR_SNAN | FPSR_OPERR)) s.fpsr |= FPSR_A_IOP;
  if (s.fpsr & FPSR_OVFL) s.fpsr |= FPSR_A_OVFL;
  if ((s.fpsr & FPSR_UNFL) && (s.fpsr & FPSR_INEX2)) s.fpsr |= FPSR_A_UNFL;
  if (s.fpsr & FPSR_DZ) s.fpsr |= FPSR_A_DZ;
  if (s.fpsr & (FPSR_INEX1 | FPSR_INEX2 | FPSR_OVFL)) s.fpsr |= FPSR_A_INEX;
}

/* NaN operands (the 68881's rules): one is returned, quieted */
static fpx_t nan1(state_t &s, fpx_t x) {
  if (x_snan(x)) s.fpsr |= FPSR_SNAN;
  x.m |= X_QBIT;
  return x;
}
static fpx_t nan2(state_t &s, const fpx_t &dst, const fpx_t &src) {
  if (x_snan(dst) || x_snan(src)) s.fpsr |= FPSR_SNAN;
  fpx_t r = fx80::is_nan(dst) ? dst : src;
  r.m |= X_QBIT;
  return r;
}

/* ---------------------------------------------------------------------------
 * operands
 * ------------------------------------------------------------------------- */

static const int fmt_size[8] = {4, 4, 12, 12, 2, 8, 1, 0};

/* the source operand; ea: its address (0: a register or immediate); a packed
 * decimal one (format 3) goes to pk */
static fpx_t load_src(ctx_t &c, int fmt, int mode, int reg, uint32_t &ea, uint32_t pk[3]) {
  state_t &s = c.s;
  int size = fmt_size[fmt];
  if (mode == 0) {                        /* Dn: L, S, W, B only */
    uint32_t v = s.d[reg];
    switch (fmt) {
      case 0: return fx80::from_i32((int32_t)v);
      case 1: return fx80::from_s(v);
      case 4: return fx80::from_i32((int16_t)v);
      case 6: return fx80::from_i32((int8_t)v);
    }
    raise(c, VEC_LINE_F);
  }
  if (mode == 1 || (mode == 7 && reg > 4)) raise(c, VEC_LINE_F);
  if (mode == 7 && reg == 4) {            /* immediate */
    uint8_t b[12];
    for (int i = 0; i < size; i += 2) { uint16_t w = fetch16(c); b[i] = (uint8_t)(w >> 8); b[i + 1] = (uint8_t)w; }
    if (fmt == 6) { b[0] = b[1]; }
    auto be = [&](int o, int n) { uint64_t v = 0; for (int i = 0; i < n; i++) v = (v << 8) | b[o + i]; return v; };
    switch (fmt) {
      case 0: return fx80::from_i32((int32_t)be(0, 4));
      case 1: return fx80::from_s((uint32_t)be(0, 4));
      case 2: { fpx_t x; x.se = (uint16_t)be(0, 2); x.m = be(4, 8); return x; }
      case 3: for (int i = 0; i < 3; i++) pk[i] = (uint32_t)be(4 * i, 4); return fpx_t();
      case 4: return fx80::from_i32((int16_t)be(0, 2));
      case 5: return fx80::from_d(be(0, 8));
      case 6: return fx80::from_i32((int8_t)b[0]);
    }
  }
  ea_t e = decode_ea(c, mode, reg, size == 12 ? 12 : size);
  uint32_t a = ea = e.addr;
  switch (fmt) {
    case 0: return fx80::from_i32((int32_t)rd(s, a, 4));
    case 1: return fx80::from_s(rd(s, a, 4));
    case 2: { fpx_t x; x.se = (uint16_t)(rd(s, a, 4) >> 16); x.m = ((uint64_t)rd(s, a + 4, 4) << 32) | rd(s, a + 8, 4); return x; }
    case 3: for (int i = 0; i < 3; i++) pk[i] = rd(s, a + 4 * i, 4); return fpx_t();
    case 4: return fx80::from_i32((int16_t)rd(s, a, 2));
    case 5: { uint64_t hi = rd(s, a, 4); return fx80::from_d((hi << 32) | rd(s, a + 4, 4)); }
    case 6: return fx80::from_i32((int8_t)rd(s, a, 1));
  }
  raise(c, VEC_LINE_F);
}

/* round to an integer the FPCR's way and saturate (OPERR on overflow); a NaN
 * writes the top bits of its (quieted) significand: OPERR for a quiet one,
 * SNAN for a signalling one (MC68881UM 6.1.2 / 6.1.3) */
static int64_t to_int(state_t &s, const fpx_t &v, int64_t lo, int64_t hi, int bits) {
  if (fx80::is_nan(v)) {
    if (!x_snan(v)) s.fpsr |= FPSR_OPERR;
    return (int64_t)(nan1(s, v).m >> (64 - bits));
  }
  uint32_t fl = 0;
  fpx_t r = fx80::rint(v, rmode(s), fl);
  int e = fx80::expo(r) - 16383;          /* |r| < 2^(e + 1), normalized */
  int64_t n = 0;
  if (e >= 32) n = fx80::neg(r) ? INT64_MIN : INT64_MAX;   /* an infinity too */
  else if (r.m) n = (int64_t)(r.m >> (63 - e)) * (fx80::neg(r) ? -1 : 1);
  if (n < lo || n > hi) {                 /* OPERR alone */
    s.fpsr |= FPSR_OPERR;
    return n < lo ? lo : hi;
  }
  s.fpsr |= fl;
  return n;
}

/* FMOVE FPn,<ea> */
static void store_dst(ctx_t &c, int fmt, int mode, int reg, fpx_t v) {
  state_t &s = c.s;
  begin_op(s);
  uint32_t w32 = 0, fl = 0;
  uint64_t w64 = 0;
  bool have32 = true;
  switch (fmt) {
    case 0: w32 = (uint32_t)to_int(s, v, INT32_MIN, INT32_MAX, 32); break;
    case 4: w32 = (uint32_t)(uint16_t)to_int(s, v, INT16_MIN, INT16_MAX, 16); break;
    case 6: w32 = (uint32_t)(uint8_t)to_int(s, v, INT8_MIN, INT8_MAX, 8); break;
    default: {                            /* single, double, extended; a NaN truncated */
      int prec = fmt == 1 ? fx80::P_S : fmt == 5 ? fx80::P_D : fx80::P_X;
      if (fx80::is_nan(v)) v = nan1(s, v);
      else v = fx80::round(v, prec, prec, rmode(s), fl);   /* (an unnormal is normalized) */
      have32 = fmt == 1;
      if (fmt == 1) w32 = fx80::to_s(v);
      else w64 = fx80::to_d(v);
      break;
    }
  }
  s.fpsr |= fl;
  end_op(s);
  if (mode == 0) {
    if (!have32) raise(c, VEC_LINE_F);
    int size = fmt_size[fmt];
    s.d[reg] = size == 4 ? w32 : (s.d[reg] & ~szmask(size)) | w32;
    return;
  }
  if (mode == 1 || (mode == 7 && reg >= 2)) raise(c, VEC_LINE_F);
  int size = fmt_size[fmt];
  ea_t e = decode_ea(c, mode, reg, size);
  uint32_t a = e.addr;
  if (have32) { wr(s, a, size, w32); return; }
  if (fmt == 5) { wr(s, a, 4, (uint32_t)(w64 >> 32)); wr(s, a + 4, 4, (uint32_t)w64); return; }
  wr(s, a, 4, (uint32_t)v.se << 16); wr(s, a + 4, 4, (uint32_t)(v.m >> 32)); wr(s, a + 8, 4, (uint32_t)v.m);
}

/* FMOVECR's constants (FPSP's get_op.S and smovecr.S): truncated, and what is
 * added to round to nearest and up; then rounded again to the FPCR's
 * precision, as there. Other offsets are zero */
static fpx_t rom_constant(int off, int prec, int mode, uint32_t &fl) {
  static const struct { int off; uint16_t se; uint64_t m; int rn, rp; bool inex; } tbl[] = {
    {0x00, 0x4000, 0xc90fdaa22168c234ull, 1, 1, true},   /* pi */
    {0x0b, 0x3ffd, 0x9a209a84fbcff798ull, 0, 1, true},   /* log10(2) */
    {0x0c, 0x4000, 0xadf85458a2bb4a9aull, 0, 1, true},   /* e */
    {0x0d, 0x3fff, 0xb8aa3b295c17f0bbull, 1, 1, true},   /* log2(e) */
    {0x0e, 0x3ffd, 0xde5bd8a937287195ull, 0, 0, false},   /* log10(e), which Motorola calls exact */
    {0x30, 0x3ffe, 0xb17217f7d1cf79abull, 1, 1, true},   /* ln(2) */
    {0x31, 0x4000, 0x935d8dddaaa8ac16ull, 1, 1, true},   /* ln(10) */
    {0x32, 0x3fff, 0x8000000000000000ull, 0, 0, false},   /* 1e0 */
    {0x33, 0x4002, 0xa000000000000000ull, 0, 0, false},
    {0x34, 0x4005, 0xc800000000000000ull, 0, 0, false},
    {0x35, 0x400c, 0x9c40000000000000ull, 0, 0, false},
    {0x36, 0x4019, 0xbebc200000000000ull, 0, 0, false},
    {0x37, 0x4034, 0x8e1bc9bf04000000ull, 0, 0, false},   /* 1e16 */
    {0x38, 0x4069, 0x9dc5ada82b70b59dull, 1, 1, true},
    {0x39, 0x40d3, 0xc2781f49ffcfa6d5ull, 0, 1, true},
    {0x3a, 0x41a8, 0x93ba47c980e98cdfull, 1, 1, true},
    {0x3b, 0x4351, 0xaa7eebfb9df9de8dull, 1, 1, true},
    {0x3c, 0x46a3, 0xe319a0aea60e91c6ull, 1, 1, true},
    {0x3d, 0x4d48, 0xc976758681750c17ull, 0, 1, true},
    {0x3e, 0x5a92, 0x9e8b3b5dc53d5de5ull, 0, 1, true},
    {0x3f, 0x7525, 0xc46052028a20979aull, 1, 1, true},   /* 1e4096 */
  };
  for (auto &k : tbl) {
    if (k.off != off) continue;
    fpx_t r;
    r.se = k.se;
    r.m = k.m + (mode == fx80::RN ? k.rn : mode == fx80::RP ? k.rp : 0);
    if (k.inex) fl |= FPSR_INEX2;
    return fx80::round(r, prec, fx80::P_X, mode, fl);
  }
  return fpx_t();
}

/* ---------------------------------------------------------------------------
 * the arithmetic
 * ------------------------------------------------------------------------- */

/* the operations a 68040 leaves to software, and the undefined ones */
static bool op_unimp(int op) {
  switch (op)
    {
    case 0x02: case 0x06: case 0x08: case 0x09: case 0x0a: case 0x0c: case 0x0d: case 0x0e:
    case 0x0f: case 0x10: case 0x11: case 0x12: case 0x14: case 0x15: case 0x16: case 0x19:
    case 0x1c: case 0x1d: case 0x21: case 0x25:
      return true;
    default:
      return op >= 0x30 && op <= 0x37;    /* FSINCOS */
    }
}
static bool op_undef(int op) {
  if (op & 0x40) {
    op = (op == 0x41 || op == 0x45) ? 0x04 : (op & 0x3b);
    if (op_unimp(op) || op == 0x03 || op >= 0x38) return true;   /* no FS* / FD* form of those */
  }
  return op == 0x05 || op == 0x07 || op == 0x0b || op == 0x13 || op == 0x17 || op == 0x1b ||
         (op >= 0x29 && op <= 0x2f) || op == 0x39 || op > 0x3a;
}

static bool dyadic(int op) {
  return (op >= 0x20 && op <= 0x28) || op == 0x38;
}

static void arith(ctx_t &c, uint16_t ext, const fpx_t &src) {
  state_t &s = c.s;
  int op = ext & 0x7f, dreg = (ext >> 7) & 7;
  const fpx_t dst = s.fp[dreg];
  fpx_t r;
  int prec = rprec(s), rm = rmode(s);
  if (op & 0x40) {                        /* FS* / FD* forms */
    prec = (op & 4) ? 2 : 1;
    op = (op == 0x41 || op == 0x45) ? 0x04 : (op & 0x3b);   /* FSSQRT / FDSQRT: FSQRT */
  }
  bool store = op != 0x38 && op != 0x3a;
  /* NaN operands (MC68881UM 4.5.4): no rounding precision, no other flag */
  if (dyadic(op) ? (fx80::is_nan(dst) || fx80::is_nan(src)) : fx80::is_nan(src)) {
    r = dyadic(op) ? nan2(s, dst, src) : nan1(s, src);
    if (store) s.fp[dreg] = r;
    set_cc(s, r);
    if (op == 0x38) s.fpsr &= ~FPSR_I;
    return;
  }
  uint32_t fl = 0, none = 0;
  switch (op) {
    case 0x00: r = fx80::round(src, prec, prec, rm, fl); break;            /* FMOVE */
    case 0x01: case 0x03:                                                 /* FINT, FINTRZ */
      r = fx80::rint(src, op == 0x03 ? (int)fx80::RZ : rm, fl);   /* (extended, whatever the FPCR says: FPSP) */
      break;
    case 0x04: r = fx80::sqrt(src, prec, rm, fl); break;                   /* FSQRT */
    case 0x18: r = src; r.se &= 0x7fff; r = fx80::round(r, prec, prec, rm, fl); break;   /* FABS */
    case 0x1a: r = fx80::round(fx80::negate(src), prec, prec, rm, fl); break;            /* FNEG */
    case 0x1e: case 0x1f:                                                 /* FGETEXP, FGETMAN */
      if (fx80::is_inf(src)) { fl |= FPSR_OPERR; r = fx80::DNAN; }
      else if (fx80::is_zero(src)) r = fx80::zero(fx80::neg(src));
      else {
        int e;
        uint64_t m;
        fx80::unpack(src, e, m);
        r = op == 0x1e ? fx80::from_i32(e - 16383) : fx80::mk(fx80::neg(src), 16383, m);
      }                                   /* (extended too) */
      break;
    case 0x20: r = fx80::div(dst, src, prec, rm, fl); break;               /* FDIV */
    case 0x22: r = fx80::add(dst, src, prec, rm, fl); break;               /* FADD */
    case 0x23: r = fx80::mul(dst, src, prec, rm, fl); break;               /* FMUL */
    case 0x28: r = fx80::sub(dst, src, prec, rm, fl); break;               /* FSUB */
    case 0x24: r = fx80::sgldiv(dst, src, rm, fl); break;                  /* FSGLDIV */
    case 0x27: r = fx80::sglmul(dst, src, rm, fl); break;                  /* FSGLMUL */
    case 0x26:                                                            /* FSCALE */
      if (fx80::is_inf(src)) { fl |= FPSR_OPERR; r = fx80::DNAN; }
      else if (fx80::is_inf(dst) || fx80::is_zero(dst)) r = dst;
      else {
        /* the source chopped to an integer, no flag; |src| >= 2^14 always
         * over- or underflows */
        fpx_t t = fx80::rint(src, fx80::RZ, none);
        int e = fx80::expo(t) - 16383, n = 0;
        if (e >= 14) n = 1 << 16;
        else if (t.m) n = (int)(t.m >> (63 - e));
        r = fx80::scale(dst, fx80::neg(src) ? -n : n, prec, rm, fl);
      }
      break;
    case 0x38:                                                            /* FCMP: dst - src */
      /* the sign and zero of dst - src only: no flags; equal ones
       * give a plain zero, but infinities and zeros keep the sign */
      if (fx80::is_inf(dst) && fx80::is_inf(src) && fx80::neg(dst) == fx80::neg(src)) r = fx80::zero(fx80::neg(dst));
      else r = fx80::sub(dst, src, fx80::P_X, rm, none);
      if (fx80::is_zero(r)) r = fx80::zero(fx80::neg(dst) && (dst.m == 0 || fx80::special(dst)));
      break;
    case 0x3a: r = src; break;                                            /* FTST */
  }
  s.fpsr |= fl;
  if (store) s.fp[dreg] = r;
  set_cc(s, r);
  if (op == 0x38) s.fpsr &= ~FPSR_I;
}

/* ---------------------------------------------------------------------------
 * FMOVE/FMOVEM of the control registers and FMOVEM of the data registers
 * ------------------------------------------------------------------------- */

static uint32_t ctl_read(state_t &s, int which) {
  return which == 4 ? s.fpcr : which == 2 ? s.fpsr : s.fpiar;
}
static void ctl_write(state_t &s, int which, uint32_t v) {
  if (which == 4) s.fpcr = v & 0xfff0;
  else if (which == 2) s.fpsr = v & 0x0ffffff8;
  else s.fpiar = v;
}

static void fmovem_ctl(ctx_t &c, uint16_t ext) {
  state_t &s = c.s;
  int mode = (c.op >> 3) & 7, reg = c.op & 7;
  int list = (ext >> 10) & 7;
  bool to_mem = ext & 0x2000;
  int n = __builtin_popcount(list);
  if (n == 0 || (mode == 7 && reg > 4)) raise(c, VEC_LINE_F);
  if (mode == 0 || mode == 1) {
    if (n != 1 || (mode == 1 && list != 1)) raise(c, VEC_LINE_F);
    uint32_t &r = mode == 0 ? s.d[reg] : s.a[reg];
    if (to_mem) r = ctl_read(s, list);
    else ctl_write(s, list, r);
    return;
  }
  if (mode == 7 && reg == 4) {
    if (to_mem) raise(c, VEC_LINE_F);
    for (int w = 4; w >= 1; w >>= 1)
      if (list & w) ctl_write(s, w, fetch32(c));
    return;
  }
  uint32_t a;
  if (mode == 4) { s.a[reg] -= 4 * n; a = s.a[reg]; }
  else if (mode == 3) { a = s.a[reg]; s.a[reg] += 4 * n; }
  else a = decode_ea(c, mode, reg, 4).addr;
  for (int w = 4; w >= 1; w >>= 1) {
    if (!(list & w)) continue;
    if (to_mem) wr(s, a, 4, ctl_read(s, w));
    else ctl_write(s, w, rd(s, a, 4));
    a += 4;
  }
}

static void fmovem_data(ctx_t &c, uint16_t ext) {
  state_t &s = c.s;
  int mode = (c.op >> 3) & 7, reg = c.op & 7;
  bool to_mem = ext & 0x2000;
  int lmode = (ext >> 11) & 3;            /* 0 static predec, 1 dynamic predec, 2 static, 3 dynamic */
  uint8_t list = (lmode & 1) ? (uint8_t)s.d[(ext >> 4) & 7] : (uint8_t)ext;
  if (mode == 0 || mode == 1 || (mode == 7 && reg >= 4)) raise(c, VEC_LINE_F);
  int n = __builtin_popcount(list);
  uint32_t a;
  if (mode == 4) {
    if (!to_mem) raise(c, VEC_LINE_F);
    s.a[reg] -= 12 * n;
    a = s.a[reg];
    uint8_t rl = 0;                       /* predecrement lists have FP7 in bit 0 */
    for (int i = 0; i < 8; i++) if (list & (1 << i)) rl |= (uint8_t)(0x80 >> i);
    list = rl;
  } else if (mode == 3) {
    a = s.a[reg];
    s.a[reg] += 12 * n;
  } else {
    a = decode_ea(c, mode, reg, 4).addr;
  }
  for (int r = 0; r < 8; r++) {
    if (!(list & (0x80 >> r))) continue;
    if (to_mem) {
      wr(s, a, 4, (uint32_t)s.fp[r].se << 16);
      wr(s, a + 4, 4, (uint32_t)(s.fp[r].m >> 32));
      wr(s, a + 8, 4, (uint32_t)s.fp[r].m);
    } else {
      /* the bits as they are; the FPSR is not touched */
      s.fp[r].se = (uint16_t)(rd(s, a, 4) >> 16);
      s.fp[r].m = ((uint64_t)rd(s, a + 4, 4) << 32) | rd(s, a + 8, 4);
    }
    a += 12;
  }
}

/* ---------------------------------------------------------------------------
 * FSAVE / FRESTORE, conditions
 * ------------------------------------------------------------------------- */

/* fp_pend */
enum : uint32_t {
  FPP_UNIMP = 1,       /* an unimplemented operation (vector 11): a 52-byte frame */
  FPP_BUSY = 2,        /* an unsupported data type (vector 55): a 100-byte frame */
  FPP_PACKED = 4       /* fp_opnd is a packed decimal source */
};

static void set_ext(uint32_t w[3], const fpx_t &x) {
  w[0] = (uint32_t)x.se << 16;
  w[1] = (uint32_t)(x.m >> 32);
  w[2] = (uint32_t)x.m;
}

/* an operand's tag in bits 31:29: 0 normal, 1 zero, 2 infinity, 3 NaN, 4
 * denormalized or unnormalized */
static uint32_t ftag(const uint32_t x[3]) {
  if ((x[0] & 0x7fff0000) == 0x7fff0000) return ((x[1] << 1) | x[2]) ? 3u << 29 : 2u << 29;
  if (!(x[1] | x[2])) return 1u << 29;
  return (x[1] >> 31) ? 0 : 4u << 29;
}

uint32_t fsave_size(const state_t &s) {
  return (s.fp_pend & FPP_BUSY) ? 100 : (s.fp_pend & FPP_UNIMP) ? 52 : 4;
}

/* Null until the FPU has been used, then idle; after an unimplemented
 * operation or data type the 68040's frame for it, revision $41. The last 48
 * bytes of both, and the names, are fpsp.h's. */
void exec_fsave(ctx_t &c, uint32_t ea) {
  state_t &s = c.s;
  uint32_t n = fsave_size(s) / 4, f[25] = {0};
  f[0] = s.fpu_null ? 0 : 0x41000000 | ((n - 1) * 4) << 16;
  if (n > 1) {
    uint32_t *e = f + n;                  /* the end of the frame */
    uint32_t cmd = s.fp_cmd, *et = e - 3, *fpt = e - 6;
    bool out = (cmd >> 13) == 3, packed = s.fp_pend & FPP_PACKED;
    if (n == 25) e[-15] = s.fpiar;        /* FPIARCU */
    e[-12] = ((cmd & 0x3c3) | ((cmd & 0x38) >> 1) | ((cmd & 4) << 3)) << 16;   /* CMDREG3B */
    e[-9] = cmd << 16;                    /* CMDREG1B */
    if (packed) {
      fpt[2] = s.fp_opnd[0];              /* its first word is in FPTEMP */
      e[-10] = 7u << 29;                  /* STAG */
    } else {
      et[0] = s.fp_opnd[0];
      e[-10] = ftag(s.fp_opnd);
    }
    et[1] = s.fp_opnd[1];
    et[2] = s.fp_opnd[2];
    if (!out) {
      e[-8] = ftag(s.fp_dst);             /* DTAG */
      if (!packed) memcpy(fpt, s.fp_dst, sizeof s.fp_dst);
    }
    e[-7] = (packed || out ? 1u << 26 : 0) | (out ? 1u << 20 : 0);   /* E1, T */
  }
  for (uint32_t i = 0; i < n; i++) wr(s, ea + 4 * i, 4, f[i]);
  s.fp_pend = 0;
}

/* the frame's size, or 0 for one that is not a 68040's (a format error) */
uint32_t frestore_size(uint32_t v) {
  uint32_t n = (v >> 16) & 0xff;
  if ((v >> 24) == 0) return 4;
  return ((v >> 24) == 0x41 && (n == 0 || n == 0x30 || n == 0x60)) ? 4 + n : 0;
}

/* An unimplemented or busy frame is what the next FSAVE reports again (a
 * task switch before the handler's own FSAVE); a busy frame that software has
 * marked (CU_SAVEPC $FE) resumes its operation, with the source operand
 * the software converted to extended. */
void exec_frestore(ctx_t &c, uint32_t ea) {
  state_t &s = c.s;
  uint32_t v = rd(s, ea, 4);
  s.fp_pend = 0;
  if ((v >> 24) == 0) {                   /* null frame: reset the FPU */
    s.fpu_null = true;
    s.fpcr = s.fpsr = s.fpiar = 0;
    for (auto &f : s.fp) f = fx80::DNAN;
    return;
  }
  s.fpu_null = false;
  uint32_t n = frestore_size(v);
  if (n > 4 && !(n == 100 && rd(s, ea + 8, 1) == 0xfe)) {
    uint32_t end = ea + n;
    s.fp_cmd = rd(s, end - 36, 2);
    bool pk = (rd(s, end - 28, 4) & (1u << 26)) && (s.fp_cmd >> 13) != 3;
    for (int i = 0; i < 3; i++) {
      s.fp_dst[i] = rd(s, end - 24 + 4 * i, 4);
      s.fp_opnd[i] = rd(s, end - 12 + 4 * i, 4);
    }
    if (pk) s.fp_opnd[0] = s.fp_dst[2];
    s.fp_pend = (n == 100 ? FPP_BUSY : FPP_UNIMP) | (pk ? FPP_PACKED : 0);
  } else if (n == 100) {
    uint16_t cmd = (uint16_t)rd(s, ea + 64, 2);
    fpx_t x;
    x.se = (uint16_t)rd(s, ea + 88, 2);
    x.m = ((uint64_t)rd(s, ea + 92, 4) << 32) | rd(s, ea + 96, 4);
    if ((cmd & 0x7f) == 5) cmd ^= 1;      /* FSQRT, see unsupp() */
    begin_op(s);
    arith(c, cmd, x);
    end_op(s);
  }
}

/* an unimplemented operation: vector 11, format 2, past the instruction */
[[noreturn]] static void unimp(ctx_t &c, uint16_t cmd, bool packed, uint32_t ea) {
  set_ext(c.s.fp_dst, c.s.fp[(cmd >> 7) & 7]);
  c.s.fp_pend = FPP_UNIMP | (packed ? FPP_PACKED : 0);
  c.s.fp_cmd = cmd;
  throw insn_exc{VEC_LINE_F, c.pc, 2, ea};
}

/* packed decimal: vector 55, format 0 for a source and 3 for a destination.
 * A 68040 holds a source's until the next FP instruction; it is taken at once
 * here, with the same stacked PC when that instruction comes next. The frame
 * has FSQRT's command as 5 (FPSP looks at its low bit). */
[[noreturn]] static void unsupp(ctx_t &c, uint16_t cmd, uint32_t ea) {
  bool out = (cmd >> 13) == 3;
  set_ext(c.s.fp_dst, c.s.fp[(cmd >> 7) & 7]);
  c.s.fp_pend = FPP_BUSY | (out ? 0 : FPP_PACKED);
  c.s.fp_cmd = (cmd & 0x7f) == 4 && !out ? cmd | 1 : cmd;
  throw insn_exc{VEC_FP_UNIMP, c.pc, out ? 3 : 0, out ? ea : 0};
}

static bool fcond(state_t &s, int cc) {
  bool n = s.fpsr & FPSR_N, z = s.fpsr & FPSR_Z, nan = s.fpsr & FPSR_NAN;
  if ((cc & 0x10) && nan) s.fpsr |= FPSR_BSUN | FPSR_A_IOP;   /* signalling forms */
  switch (cc & 0xf) {
    case 0x0: return false;
    case 0x1: return z;
    case 0x2: return !(nan || z || n);
    case 0x3: return z || !(nan || n);
    case 0x4: return n && !(nan || z);
    case 0x5: return z || (n && !nan);
    case 0x6: return !(nan || z);
    case 0x7: return !nan;
    case 0x8: return nan;
    case 0x9: return nan || z;
    case 0xa: return nan || !(n || z);
    case 0xb: return nan || z || !n;
    case 0xc: return nan || (n && !z);
    case 0xd: return nan || z || n;
    case 0xe: return !z;
    default: return true;
  }
}

void exec_fpu(ctx_t &c) {
  state_t &s = c.s;
  uint16_t op = c.op;
  int type = (op >> 6) & 7, mode = (op >> 3) & 7, reg = op & 7;
  if (type < 4) { s.fpu_null = false; s.fp_pend = 0; }   /* FSAVE/FRESTORE don't count as use */
  switch (type) {
    case 0: {                             /* general */
      uint16_t ext = fetch16(c);
      int cls = ext >> 13;
      if (cls == 4 || cls == 5) { fmovem_ctl(c, ext); return; }
      if (cls == 6 || cls == 7) { fmovem_data(c, ext); return; }
      if (cls == 3) {                     /* FMOVE FPn,<ea> */
        s.fpiar = c.ipc;
        const fpx_t v = s.fp[(ext >> 7) & 7];
        int fmt = (ext >> 10) & 7;
        if (fmt == 3 || fmt == 7) {       /* packed, static or dynamic k */
          if (mode < 2 || (mode == 7 && reg >= 2)) raise(c, VEC_LINE_F);
          uint32_t ea = decode_ea(c, mode, reg, 12).addr;
          set_ext(s.fp_opnd, v);
          unsupp(c, ext, ea);
        }
        store_dst(c, fmt, mode, reg, v);
        return;
      }
      if (cls != 0 && cls != 2) raise(c, VEC_LINE_F);
      s.fpiar = c.ipc;
      if (cls == 2 && ((ext >> 10) & 7) == 7) {   /* FMOVECR */
        begin_op(s);
        uint32_t fl = 0;
        fpx_t r = rom_constant(ext & 0x7f, rprec(s), rmode(s), fl);
        s.fp[(ext >> 7) & 7] = r;
        s.fpsr |= fl;
        set_cc(s, r);
        end_op(s);
        return;
      }
      int opm = ext & 0x7f;
      if (op_undef(opm)) raise(c, VEC_LINE_F);
      bool packed = cls == 2 && ((ext >> 10) & 7) == 3;
      uint32_t ea = 0;
      const fpx_t src = cls == 0 ? s.fp[(ext >> 10) & 7] : load_src(c, (ext >> 10) & 7, mode, reg, ea, s.fp_opnd);
      if (op_unimp(opm)) {
        if (!packed) set_ext(s.fp_opnd, src);
        unimp(c, ext, packed, ea);
      }
      if (packed) unsupp(c, ext, ea);
      begin_op(s);
      arith(c, ext, src);
      end_op(s);
      return;
    }
    case 1: {                             /* FScc / FDBcc / FTRAPcc */
      uint16_t ext = fetch16(c);
      bool t = fcond(s, ext & 0x3f);
      if (mode == 1) {                    /* FDBcc */
        int16_t d = (int16_t)fetch16(c);
        c.check_target(c.ipc + 4 + (uint32_t)(int32_t)d);
        if (t) return;
        uint16_t cnt = (uint16_t)(s.d[reg] - 1);
        s.d[reg] = (s.d[reg] & 0xffff0000) | cnt;
        if (cnt != 0xffff) c.jump(c.ipc + 4 + (uint32_t)(int32_t)d);
        return;
      }
      if (mode == 7 && reg >= 2 && reg <= 4) {   /* FTRAPcc */
        if (reg == 2) fetch16(c);
        if (reg == 3) fetch32(c);
        if (t) raise_trap(c, VEC_TRAPV);
        return;
      }
      if (mode == 1 || (mode == 7 && reg >= 2)) raise(c, VEC_LINE_F);
      ea_t e = decode_ea(c, mode, reg, 1);
      ea_write(c, e, 1, t ? 0xff : 0);
      return;
    }
    case 2: case 3: {                     /* FBcc.W / FBcc.L (FNOP is FBF.W 0) */
      int32_t d = type == 2 ? (int16_t)fetch16(c) : (int32_t)fetch32(c);
      c.check_target(c.ipc + 2 + (uint32_t)d);
      if (fcond(s, op & 0x3f)) c.jump(c.ipc + 2 + (uint32_t)d);
      return;
    }
    case 4: case 5: {                     /* FSAVE / FRESTORE */
      /* an invalid EA is illegal before privileged: FSAVE takes control
       * alterable or -(An), FRESTORE control or (An)+ */
      bool ctl = mode == 2 || mode == 5 || mode == 6 || (mode == 7 && reg <= (type == 4 ? 1 : 3));
      if (!(ctl || mode == (type == 4 ? 4 : 3))) raise(c, VEC_ILLEGAL);
      if (!super(s)) raise(c, VEC_PRIV);
      uint32_t a;
      if (type == 4) {
        uint32_t n = fsave_size(s);
        if (mode == 4) { s.a[reg] -= n; a = s.a[reg]; }
        else a = decode_ea(c, mode, reg, 4).addr;
      } else {
        a = mode == 3 ? s.a[reg] : decode_ea(c, mode, reg, 4).addr;
        uint32_t n = frestore_size(rd(s, a, 4));
        if (n == 0) raise(c, VEC_FORMAT);
        if (mode == 3) s.a[reg] += n;
      }
      if (type == 4) exec_fsave(c, a); else exec_frestore(c, a);
      return;
    }
  }
  raise(c, VEC_LINE_F);
}
