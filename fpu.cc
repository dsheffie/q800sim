/* 68040 FPU (68881 instruction set, all of it in "hardware", as qemu does, so
 * the 68040 floating-point software package is never entered).
 *
 * Extended precision is done as double, as DEC's FX!32 did for the x87: not
 * faithful to a 68040, but enough for nearly all software. Registers keep
 * the 80-bit format, but every value in them is a double: the arithmetic is
 * host double precision, and every load (FMOVE.X and FMOVEM.X included) is
 * rounded to a double. Exact for single- and double-precision work, not for
 * extended-precision intermediates. The condition codes, quotient byte and
 * the exception status/accrued bits are maintained; enabled FP exception
 * traps are not taken. */
#include <cfenv>
#include <cmath>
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

/* ---------------------------------------------------------------------------
 * extended <-> double
 * ------------------------------------------------------------------------- */

static double to_d(const fpx_t &x) {
  bool neg = x.se & 0x8000;
  int e = x.se & 0x7fff;
  double r;
  if (e == 0x7fff) r = (x.m << 1) ? NAN : INFINITY;
  else if (x.m == 0) r = 0.0;
  else r = ldexp((double)x.m, e - 16383 - 63);
  return neg ? -r : r;
}

static fpx_t from_d(double d) {
  fpx_t x;
  bool neg = std::signbit(d);
  if (std::isnan(d)) { x.se = 0x7fff; x.m = 0xffffffffffffffffull; return x; }
  if (std::isinf(d)) { x.se = (uint16_t)((neg ? 0x8000 : 0) | 0x7fff); x.m = 0; return x; }
  if (d == 0) { x.se = neg ? 0x8000 : 0; x.m = 0; return x; }
  int e;
  double f = frexp(fabs(d), &e);          /* 0.5 <= f < 1 */
  x.m = (uint64_t)ldexp(f, 64);
  x.se = (uint16_t)((neg ? 0x8000 : 0) | (uint16_t)(e - 1 + 16383));
  return x;
}

static uint32_t f2bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bits2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint64_t d2bits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static double bits2d(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }

/* ---------------------------------------------------------------------------
 * FPSR bookkeeping
 * ------------------------------------------------------------------------- */

static void set_cc(state_t &s, double r) {
  s.fpsr &= ~(FPSR_N | FPSR_Z | FPSR_I | FPSR_NAN);
  if (std::signbit(r)) s.fpsr |= FPSR_N;
  if (std::isnan(r)) s.fpsr |= FPSR_NAN;
  else if (std::isinf(r)) s.fpsr |= FPSR_I;
  else if (r == 0) s.fpsr |= FPSR_Z;
}

static void begin_op(state_t &s) {
  s.fpsr &= ~0xff00u;                     /* exception status is per instruction */
  std::feclearexcept(FE_ALL_EXCEPT);
  static const int modes[4] = {FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD};
  std::fesetround(modes[(s.fpcr >> 4) & 3]);
}

static void end_op(state_t &s) {
  int fe = std::fetestexcept(FE_ALL_EXCEPT);
  if (fe & FE_INVALID) s.fpsr |= FPSR_OPERR;
  if (fe & FE_OVERFLOW) s.fpsr |= FPSR_OVFL;
  if (fe & FE_UNDERFLOW) s.fpsr |= FPSR_UNFL;
  if (fe & FE_DIVBYZERO) s.fpsr |= FPSR_DZ;
  if (fe & FE_INEXACT) s.fpsr |= FPSR_INEX2;
  std::fesetround(FE_TONEAREST);
  /* accrued bits */
  if (s.fpsr & (FPSR_BSUN | FPSR_SNAN | FPSR_OPERR)) s.fpsr |= FPSR_A_IOP;
  if (s.fpsr & FPSR_OVFL) s.fpsr |= FPSR_A_OVFL;
  if ((s.fpsr & FPSR_UNFL) && (s.fpsr & FPSR_INEX2)) s.fpsr |= FPSR_A_UNFL;
  if (s.fpsr & FPSR_DZ) s.fpsr |= FPSR_A_DZ;
  if (s.fpsr & (FPSR_INEX1 | FPSR_INEX2 | FPSR_OVFL)) s.fpsr |= FPSR_A_INEX;
}

/* round to the FPCR's precision, or a forced single/double one */
static double round_prec(double r, int prec) {
  if (prec == 1) return (double)(float)r;
  return r;
}

/* ---------------------------------------------------------------------------
 * operands
 * ------------------------------------------------------------------------- */

static const int fmt_size[8] = {4, 4, 12, 12, 2, 8, 1, 0};

/* packed decimal (12 bytes): sign/exp sign, 3 exponent digits, 17 mantissa digits */
static double unpack_decimal(const uint8_t *p) {
  char buf[64];
  int n = 0;
  if (p[0] & 0x80) buf[n++] = '-';
  buf[n++] = (char)('0' + (p[3] & 0xf));
  buf[n++] = '.';
  for (int i = 4; i < 12; i++) { buf[n++] = (char)('0' + (p[i] >> 4)); buf[n++] = (char)('0' + (p[i] & 0xf)); }
  buf[n++] = 'e';
  if (p[0] & 0x40) buf[n++] = '-';
  buf[n++] = (char)('0' + (p[0] & 0xf));
  buf[n++] = (char)('0' + (p[1] >> 4));
  buf[n++] = (char)('0' + (p[1] & 0xf));
  buf[n] = 0;
  if ((p[0] & 0x7f) == 0x7f && (p[1] & 0xff) == 0xff) return NAN;
  return strtod(buf, nullptr);
}

static void pack_decimal(double d, int k, uint8_t *p) {
  memset(p, 0, 12);
  if (std::isnan(d) || std::isinf(d)) {
    p[0] = 0x7f; p[1] = 0xff;
    if (std::isnan(d)) memset(p + 4, 0xff, 8);
    if (std::signbit(d)) p[0] |= 0x80;
    return;
  }
  int digits = k > 0 ? (k > 17 ? 17 : k) : 17;
  char buf[64];
  snprintf(buf, sizeof buf, "%.*e", digits - 1, fabs(d));
  /* d.ddddde[+-]xx */
  int exp10 = atoi(strchr(buf, 'e') + 1);
  if (std::signbit(d)) p[0] |= 0x80;
  if (exp10 < 0) { p[0] |= 0x40; exp10 = -exp10; }
  p[0] |= (uint8_t)((exp10 / 100) % 10);
  p[1] = (uint8_t)((((exp10 / 10) % 10) << 4) | (exp10 % 10));
  p[3] = (uint8_t)(buf[0] - '0');
  int di = 0;
  for (const char *q = buf + 2; *q && *q != 'e' && di < 16; q++, di++) {
    int v = *q - '0';
    if (di & 1) p[4 + di / 2] |= (uint8_t)v; else p[4 + di / 2] = (uint8_t)(v << 4);
  }
}

static double load_src(ctx_t &c, int fmt, int mode, int reg) {
  state_t &s = c.s;
  int size = fmt_size[fmt];
  if (mode == 0) {                        /* Dn: L, S, W, B only */
    uint32_t v = s.d[reg];
    switch (fmt) {
      case 0: return (double)(int32_t)v;
      case 1: return (double)bits2f(v);
      case 4: return (double)(int16_t)v;
      case 6: return (double)(int8_t)v;
    }
    raise(c, VEC_LINE_F);
  }
  if (mode == 1) raise(c, VEC_LINE_F);
  if (mode == 7 && reg == 4) {            /* immediate */
    uint8_t b[12];
    for (int i = 0; i < size; i += 2) { uint16_t w = fetch16(c); b[i] = (uint8_t)(w >> 8); b[i + 1] = (uint8_t)w; }
    if (fmt == 6) { b[0] = b[1]; }
    auto be = [&](int o, int n) { uint64_t v = 0; for (int i = 0; i < n; i++) v = (v << 8) | b[o + i]; return v; };
    switch (fmt) {
      case 0: return (double)(int32_t)be(0, 4);
      case 1: return (double)bits2f((uint32_t)be(0, 4));
      case 2: { fpx_t x; x.se = (uint16_t)be(0, 2); x.m = be(4, 8); return to_d(x); }
      case 3: return unpack_decimal(b);
      case 4: return (double)(int16_t)be(0, 2);
      case 5: return bits2d(be(0, 8));
      case 6: return (double)(int8_t)b[0];
    }
  }
  ea_t e = decode_ea(c, mode, reg, size == 12 ? 12 : size);
  uint32_t a = e.addr;
  switch (fmt) {
    case 0: return (double)(int32_t)rd(s, a, 4);
    case 1: return (double)bits2f(rd(s, a, 4));
    case 2: { fpx_t x; x.se = (uint16_t)(rd(s, a, 4) >> 16); x.m = ((uint64_t)rd(s, a + 4, 4) << 32) | rd(s, a + 8, 4); return to_d(x); }
    case 3: { uint8_t b[12]; for (int i = 0; i < 12; i++) b[i] = (uint8_t)rd(s, a + i, 1); return unpack_decimal(b); }
    case 4: return (double)(int16_t)rd(s, a, 2);
    case 5: return bits2d(((uint64_t)rd(s, a, 4) << 32) | rd(s, a + 4, 4));
    case 6: return (double)(int8_t)rd(s, a, 1);
  }
  raise(c, VEC_LINE_F);
}

/* round to an integer the FPCR's way and saturate (OPERR on overflow) */
static int64_t to_int(state_t &s, double v, int64_t lo, int64_t hi) {
  if (std::isnan(v)) { s.fpsr |= FPSR_OPERR; return hi; }
  double r = std::nearbyint(v);
  if (r != v) s.fpsr |= FPSR_INEX2;
  if (r < (double)lo) { s.fpsr |= FPSR_OPERR; return lo; }
  if (r > (double)hi) { s.fpsr |= FPSR_OPERR; return hi; }
  return (int64_t)r;
}

/* FMOVE FPn,<ea> */
static void store_dst(ctx_t &c, int fmt, int mode, int reg, int k, double v) {
  state_t &s = c.s;
  begin_op(s);
  uint32_t w32 = 0;
  bool have32 = true;
  switch (fmt) {
    case 0: w32 = (uint32_t)to_int(s, v, INT32_MIN, INT32_MAX); break;
    case 1: w32 = f2bits((float)v); break;
    case 4: w32 = (uint32_t)(uint16_t)to_int(s, v, INT16_MIN, INT16_MAX); break;
    case 6: w32 = (uint32_t)(uint8_t)to_int(s, v, INT8_MIN, INT8_MAX); break;
    default: have32 = false; break;
  }
  uint32_t fpsr_keep = s.fpsr;
  end_op(s);
  s.fpsr |= fpsr_keep & 0xff00;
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
  if (fmt == 5) { uint64_t b = d2bits(v); wr(s, a, 4, (uint32_t)(b >> 32)); wr(s, a + 4, 4, (uint32_t)b); return; }
  if (fmt == 2) { fpx_t x = from_d(v); wr(s, a, 4, (uint32_t)x.se << 16); wr(s, a + 4, 4, (uint32_t)(x.m >> 32)); wr(s, a + 8, 4, (uint32_t)x.m); return; }
  uint8_t b[12];
  pack_decimal(v, k, b);
  for (int i = 0; i < 12; i++) wr(s, a + i, 1, b[i]);
}

/* FMOVECR constants (68881 ROM offsets) */
static double rom_constant(int off) {
  switch (off) {
    case 0x00: return M_PI;
    case 0x0b: return log10(2.0);
    case 0x0c: return M_E;
    case 0x0d: return M_LOG2E;
    case 0x0e: return M_LOG10E;
    case 0x0f: return 0.0;
    case 0x30: return M_LN2;
    case 0x31: return M_LN10;
    case 0x32: return 1e0;
    case 0x33: return 1e1;
    case 0x34: return 1e2;
    case 0x35: return 1e4;
    case 0x36: return 1e8;
    case 0x37: return 1e16;
    case 0x38: return 1e32;
    case 0x39: return 1e64;
    case 0x3a: return 1e128;
    case 0x3b: return 1e256;
    case 0x3c: case 0x3d: case 0x3e: case 0x3f: return INFINITY;   /* 1e512.. overflow a double */
  }
  return 0.0;
}

/* ---------------------------------------------------------------------------
 * the arithmetic
 * ------------------------------------------------------------------------- */

static void arith(ctx_t &c, uint16_t ext, double src) {
  state_t &s = c.s;
  int op = ext & 0x7f, dreg = (ext >> 7) & 7;
  double dst = to_d(s.fp[dreg]), r = 0;
  int prec = (s.fpcr >> 6) & 3;           /* 0 extended, 1 single, 2 double */
  if (op & 0x40) {                        /* FS* / FD* forms */
    prec = (op & 4) ? 2 : 1;
    op &= 0x3b;
  }
  bool store = true;
  s.fpsr &= ~0x00ff0000u;                 /* quotient */
  switch (op) {
    case 0x00: r = src; break;                                /* FMOVE */
    case 0x01: r = std::nearbyint(src); break;                /* FINT */
    case 0x02: r = sinh(src); break;
    case 0x03: r = trunc(src); break;                         /* FINTRZ */
    case 0x04: r = sqrt(src); break;
    case 0x06: r = log1p(src); break;
    case 0x08: r = expm1(src); break;
    case 0x09: r = tanh(src); break;
    case 0x0a: r = atan(src); break;
    case 0x0c: r = asin(src); break;
    case 0x0d: r = atanh(src); break;
    case 0x0e: r = sin(src); break;
    case 0x0f: r = tan(src); break;
    case 0x10: r = exp(src); break;
    case 0x11: r = exp2(src); break;
    case 0x12: r = pow(10.0, src); break;
    case 0x14: r = log(src); break;
    case 0x15: r = log10(src); break;
    case 0x16: r = log2(src); break;
    case 0x18: r = fabs(src); break;
    case 0x19: r = cosh(src); break;
    case 0x1a: r = -src; break;
    case 0x1c: r = acos(src); break;
    case 0x1d: r = cos(src); break;
    case 0x1e:                                                /* FGETEXP */
      if (src == 0 || std::isinf(src) || std::isnan(src)) r = std::isinf(src) ? NAN : src;
      else r = (double)ilogb(src);
      break;
    case 0x1f:                                                /* FGETMAN */
      if (src == 0 || std::isinf(src) || std::isnan(src)) r = std::isinf(src) ? NAN : src;
      else r = scalbn(src, -ilogb(src));
      break;
    case 0x20: r = dst / src; break;
    case 0x21: case 0x25: {                                   /* FMOD, FREM */
      double q = op == 0x21 ? trunc(dst / src) : std::nearbyint(dst / src);
      r = op == 0x21 ? fmod(dst, src) : remainder(dst, src);
      if (!std::isnan(q)) {
        uint32_t qb = (uint32_t)fmod(fabs(q), 128.0) & 0x7f;
        if (std::signbit(q)) qb |= 0x80;
        s.fpsr |= qb << 16;
      }
      break;
    }
    case 0x22: r = dst + src; break;
    case 0x23: r = dst * src; break;
    case 0x24: r = (double)((float)dst / (float)src); break;  /* FSGLDIV */
    case 0x26: r = std::isnan(src) || std::isinf(src) ? NAN : scalbn(dst, (int)trunc(src)); break;
    case 0x27: r = (double)((float)dst * (float)src); break;  /* FSGLMUL */
    case 0x28: r = dst - src; break;
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
      s.fp[ext & 7] = from_d(round_prec(cos(src), prec));     /* FSINCOS */
      r = sin(src);
      break;
    case 0x38: r = dst - src; store = false;                  /* FCMP */
      if (std::isinf(dst) && std::isinf(src) && std::signbit(dst) == std::signbit(src)) r = std::signbit(dst) ? -0.0 : 0.0;
      break;
    case 0x3a: r = src; store = false; break;                 /* FTST */
    default: raise(c, VEC_LINE_F);
  }
  r = round_prec(r, prec);
  if (store) s.fp[dreg] = from_d(r);
  set_cc(s, r);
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
  if (n == 0) raise(c, VEC_LINE_F);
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
  if (mode == 0 || mode == 1 || (mode == 7 && reg == 4)) raise(c, VEC_LINE_F);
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
      /* extended precision is double here (see the top of the file): the
       * loaded value is rounded to a double, with the FPCR's rounding mode as
       * FMOVE.X does, so no FP register ever holds more than a double. The
       * FPSR is not touched (FMOVEM sets no exception bits). */
      fpx_t x;
      x.se = (uint16_t)(rd(s, a, 4) >> 16);
      x.m = ((uint64_t)rd(s, a + 4, 4) << 32) | rd(s, a + 8, 4);
      static const int modes[4] = {FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD};
      std::fesetround(modes[(s.fpcr >> 4) & 3]);
      s.fp[r] = from_d(to_d(x));
      std::fesetround(FE_TONEAREST);
    }
    a += 12;
  }
}

/* ---------------------------------------------------------------------------
 * FSAVE / FRESTORE, conditions
 * ------------------------------------------------------------------------- */

void exec_fsave(ctx_t &c, uint32_t ea) {
  /* a null frame until the FPU has been used, then an idle frame */
  wr(c.s, ea, 4, c.s.fpu_null ? 0 : 0x41000000);
}

void exec_frestore(ctx_t &c, uint32_t ea) {
  uint32_t v = rd(c.s, ea, 4);
  if ((v >> 24) == 0) {                   /* null frame: reset the FPU */
    c.s.fpu_null = true;
    c.s.fpcr = c.s.fpsr = c.s.fpiar = 0;
    for (auto &f : c.s.fp) { f.se = 0x7fff; f.m = 0xffffffffffffffffull; }
    return;
  }
  c.s.fpu_null = false;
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
  if (type < 4) s.fpu_null = false;       /* FSAVE/FRESTORE don't count as use */
  switch (type) {
    case 0: {                             /* general */
      uint16_t ext = fetch16(c);
      int cls = ext >> 13;
      if (cls == 4 || cls == 5) { fmovem_ctl(c, ext); return; }
      if (cls == 6 || cls == 7) { fmovem_data(c, ext); return; }
      if (cls == 3) {                     /* FMOVE FPn,<ea> */
        s.fpiar = c.ipc;
        double v = to_d(s.fp[(ext >> 7) & 7]);
        int fmt = (ext >> 10) & 7;
        int k = ext & 0x7f;
        if (fmt == 7) { k = (int8_t)(s.d[(ext >> 4) & 7] << 1) >> 1; fmt = 3; }   /* dynamic k */
        else if (fmt == 3) k = (int8_t)(k << 1) >> 1;
        store_dst(c, fmt, mode, reg, k, v);
        return;
      }
      if (cls != 0 && cls != 2) raise(c, VEC_LINE_F);
      s.fpiar = c.ipc;
      if (cls == 2 && ((ext >> 10) & 7) == 7) {   /* FMOVECR */
        begin_op(s);
        double r = round_prec(rom_constant(ext & 0x7f), (s.fpcr >> 6) & 3);
        s.fp[(ext >> 7) & 7] = from_d(r);
        set_cc(s, r);
        end_op(s);
        return;
      }
      double src = cls == 0 ? to_d(s.fp[(ext >> 10) & 7]) : load_src(c, (ext >> 10) & 7, mode, reg);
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
        if (t) return;
        uint16_t cnt = (uint16_t)(s.d[reg] - 1);
        s.d[reg] = (s.d[reg] & 0xffff0000) | cnt;
        if (cnt != 0xffff) c.pc = c.ipc + 4 + (uint32_t)(int32_t)d;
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
      if (fcond(s, op & 0x3f)) c.pc = c.ipc + 2 + (uint32_t)d;
      return;
    }
    case 4: case 5: {                     /* FSAVE / FRESTORE */
      /* an invalid EA is illegal before privileged: FSAVE takes control
       * alterable or -(An), FRESTORE control or (An)+ */
      bool ctl = mode == 2 || mode == 5 || mode == 6 || (mode == 7 && reg <= (type == 4 ? 1 : 3));
      if (!(ctl || mode == (type == 4 ? 4 : 3))) raise(c, VEC_ILLEGAL);
      if (!super(s)) raise(c, VEC_PRIV);
      uint32_t a;
      if (type == 4 && mode == 4) { s.a[reg] -= 4; a = s.a[reg]; }
      else if (type == 5 && mode == 3) { a = s.a[reg]; s.a[reg] += 4; }
      else a = decode_ea(c, mode, reg, 4).addr;
      if (type == 4) exec_fsave(c, a); else exec_frestore(c, a);
      return;
    }
  }
  raise(c, VEC_LINE_F);
}
