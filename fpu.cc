/* 68040 FPU (68881 instruction set, all of it in "hardware", as qemu does, so
 * the 68040 floating-point software package is never entered).
 *
 * Extended precision is done as double, as DEC's FX!32 did for the x87: not
 * faithful to a 68040, but enough for nearly all software. Registers keep
 * the 80-bit format, but every value in them is a double. The arithmetic is
 * Berkeley SoftFloat-3's binary64 (the softfloat submodule: portable, so
 * the reference does not depend on the host's FPU or compiler), under the
 * FPCR's rounding mode; the FPCR's single precision (and the FS* forms)
 * round the double result to single. Every extended operand is rounded to a
 * double when it is loaded: FMOVE.X and an X-format source to nearest,
 * FMOVEM.X with the FPCR's rounding mode; neither touches the FPSR.
 *
 * NaNs follow the 68881 (MC68881UM sec. 4 / 6), applied here before SoftFloat
 * is called (SoftFloat never sees a NaN operand, so its NaN specialization
 * does not matter):
 *  - an operation with a NaN operand returns it, quieted (fraction MSB set),
 *    sign and payload kept; with two, the destination's; a signalling one
 *    sets SNAN;
 *  - an invalid operation (OPERR) returns the default NaN, all ones
 *    (0x7fffffffffffffff as a double);
 *  - conversions between extended, double and single keep the sign and the
 *    upper payload bits; loads keep a signalling NaN signalling (the
 *    operation that uses it quiets it).
 * Exception status: OPERR, OVFL, DZ and INEX2 from SoftFloat's flags; UNFL
 * when a rounding step's result is tiny (below the smallest normal, tininess
 * before rounding), exact or not -- the accrued AUNFL needs INEX2 as well.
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
extern "C" {
#include "softfloat.h"
}

bool cond_true(uint16_t sr, int cc);

enum : uint32_t {
  FPSR_N = 1u << 27, FPSR_Z = 1u << 26, FPSR_I = 1u << 25, FPSR_NAN = 1u << 24,
  FPSR_BSUN = 1u << 15, FPSR_SNAN = 1u << 14, FPSR_OPERR = 1u << 13, FPSR_OVFL = 1u << 12,
  FPSR_UNFL = 1u << 11, FPSR_DZ = 1u << 10, FPSR_INEX2 = 1u << 9, FPSR_INEX1 = 1u << 8,
  FPSR_A_IOP = 1u << 7, FPSR_A_OVFL = 1u << 6, FPSR_A_UNFL = 1u << 5, FPSR_A_DZ = 1u << 4,
  FPSR_A_INEX = 1u << 3,
};

/* ---------------------------------------------------------------------------
 * doubles as bit patterns
 * ------------------------------------------------------------------------- */

static const uint64_t D_SIGN = 0x8000000000000000ull, D_INF = 0x7ff0000000000000ull,
  D_QBIT = 0x0008000000000000ull, D_FRAC = 0x000fffffffffffffull, D_DNAN = 0x7fffffffffffffffull;
static bool d_nan(uint64_t x) { return (x & ~D_SIGN) > D_INF; }
static bool d_snan(uint64_t x) { return d_nan(x) && !(x & D_QBIT); }
static bool d_inf(uint64_t x) { return (x & ~D_SIGN) == D_INF; }
static bool d_zero(uint64_t x) { return (x & ~D_SIGN) == 0; }
static int d_exp(uint64_t x) { return (int)(x >> 52) & 0x7ff; }
static float64_t F(uint64_t x) { float64_t f; f.v = x; return f; }
static float32_t F32(uint32_t x) { float32_t f; f.v = x; return f; }
static uint64_t pow2(int k) { return (uint64_t)(0x3ff + k) << 52; }   /* 2^k, -1022 <= k <= 1023 */

/* ---------------------------------------------------------------------------
 * FPSR bookkeeping
 * ------------------------------------------------------------------------- */

static void set_cc(state_t &s, uint64_t r) {
  s.fpsr &= ~(FPSR_N | FPSR_Z | FPSR_I | FPSR_NAN);
  if (r & D_SIGN) s.fpsr |= FPSR_N;
  if (d_nan(r)) s.fpsr |= FPSR_NAN;
  else if (d_inf(r)) s.fpsr |= FPSR_I;
  else if (d_zero(r)) s.fpsr |= FPSR_Z;
}

static void begin_op(state_t &s) {
  s.fpsr &= ~0xff00u;                     /* exception status is per instruction */
  softfloat_exceptionFlags = 0;
  softfloat_roundingMode = (uint_fast8_t)((s.fpcr >> 4) & 3);   /* RN RZ RM RP: SoftFloat's order */
  softfloat_detectTininess = softfloat_tininess_beforeRounding;
}

static void end_op(state_t &s) {
  uint_fast8_t f = softfloat_exceptionFlags;
  if (f & softfloat_flag_invalid) s.fpsr |= FPSR_OPERR;
  if (f & softfloat_flag_overflow) s.fpsr |= FPSR_OVFL;
  if (f & softfloat_flag_underflow) s.fpsr |= FPSR_UNFL;
  if (f & softfloat_flag_infinite) s.fpsr |= FPSR_DZ;
  if (f & softfloat_flag_inexact) s.fpsr |= FPSR_INEX2;
  /* accrued bits */
  if (s.fpsr & (FPSR_BSUN | FPSR_SNAN | FPSR_OPERR)) s.fpsr |= FPSR_A_IOP;
  if (s.fpsr & FPSR_OVFL) s.fpsr |= FPSR_A_OVFL;
  if ((s.fpsr & FPSR_UNFL) && (s.fpsr & FPSR_INEX2)) s.fpsr |= FPSR_A_UNFL;
  if (s.fpsr & FPSR_DZ) s.fpsr |= FPSR_A_DZ;
  if (s.fpsr & (FPSR_INEX1 | FPSR_INEX2 | FPSR_OVFL)) s.fpsr |= FPSR_A_INEX;
}

/* UNFL for a rounding step's tiny result, exact ones included (SoftFloat
 * raises underflow only when the result is also inexact) */
static uint64_t tiny_d(state_t &s, float64_t r) {
  if (d_exp(r.v) == 0 && (r.v & D_FRAC)) s.fpsr |= FPSR_UNFL;
  return r.v;
}
static float32_t tiny_s(state_t &s, float32_t r) {
  if (((r.v >> 23) & 0xff) == 0 && (r.v & 0x7fffff)) s.fpsr |= FPSR_UNFL;
  return r;
}

/* NaN operands (the 68881's rules): one is returned, quieted */
static uint64_t nan1(state_t &s, uint64_t x) {
  if (d_snan(x)) s.fpsr |= FPSR_SNAN;
  return x | D_QBIT;
}
static uint64_t nan2(state_t &s, uint64_t dst, uint64_t src) {
  if (d_snan(dst) || d_snan(src)) s.fpsr |= FPSR_SNAN;
  return (d_nan(dst) ? dst : src) | D_QBIT;
}
/* a NaN SoftFloat made from non-NaN operands (an invalid operation): the
 * 68881's default NaN */
static uint64_t dnan(uint64_t r) { return d_nan(r) ? D_DNAN : r; }

/* round to the FPCR's precision, or a forced single/double one (a NaN is
 * left as it is) */
static uint64_t round_prec(state_t &s, uint64_t r, int prec) {
  if (prec != 1 || d_nan(r)) return r;
  return f32_to_f64(tiny_s(s, f64_to_f32(F(r)))).v;
}

/* ---------------------------------------------------------------------------
 * extended / single <-> double (no flags: loads and stores of operands)
 * ------------------------------------------------------------------------- */

/* an 80-bit image to a double, rounded once in mode rm (unnormals and
 * denormals normalized first; values far below the double range clamped to
 * one that rounds the same way). A NaN keeps its sign and its payload's
 * upper 52 bits (a payload only below them becomes 1: still a NaN) */
static uint64_t to_d(const fpx_t &x, int rm) {
  uint64_t sign = (x.se & 0x8000) ? D_SIGN : 0;
  int e = x.se & 0x7fff;
  if (e == 0x7fff) {
    if (!(x.m << 1)) return sign | D_INF;
    uint64_t f = (x.m >> 11) & D_FRAC;
    return sign | D_INF | (f ? f : 1);
  }
  if (x.m == 0) return sign;
  int lz = __builtin_clzll(x.m);
  uint64_t m = x.m << lz;
  int ex = e - lz;
  if (ex < 1) { ex = 1; m = 1ull << 63; }
  extFloat80_t a;
  a.signExp = (uint16_t)((x.se & 0x8000) | ex);
  a.signif = m;
  uint_fast8_t f = softfloat_exceptionFlags, mode = softfloat_roundingMode;
  softfloat_roundingMode = (uint_fast8_t)rm;
  uint64_t r = extF80_to_f64(a).v;
  softfloat_exceptionFlags = f;
  softfloat_roundingMode = mode;
  return r;
}

/* a double to the 80-bit format, exactly (a NaN's fraction is its upper
 * payload, zeros below) */
static fpx_t from_d(uint64_t d) {
  fpx_t x;
  uint16_t sg = (d & D_SIGN) ? 0x8000 : 0;
  int e = d_exp(d);
  uint64_t f = d & D_FRAC;
  if (e == 0x7ff) { x.se = (uint16_t)(sg | 0x7fff); x.m = f ? (1ull << 63) | (f << 11) : 0; return x; }
  if (e == 0 && f == 0) { x.se = sg; x.m = 0; return x; }
  if (e != 0) { x.se = (uint16_t)(sg | (e - 1023 + 16383)); x.m = (1ull << 63) | (f << 11); return x; }
  int lz = __builtin_clzll(f);
  x.m = f << lz;
  x.se = (uint16_t)(sg | (16383 - 1011 - lz));
  return x;
}

/* single to double, exactly (a signalling NaN stays signalling) */
static uint64_t s_to_d(uint32_t v) {
  if ((v & 0x7f800000u) == 0x7f800000u && (v & 0x7fffff))
    return ((uint64_t)(v >> 31) << 63) | D_INF | ((uint64_t)(v & 0x7fffff) << 29);
  uint_fast8_t f = softfloat_exceptionFlags;
  uint64_t r = f32_to_f64(F32(v)).v;
  softfloat_exceptionFlags = f;
  return r;
}

static uint64_t i_to_d(int32_t v) { return i32_to_f64(v).v; }

/* ---------------------------------------------------------------------------
 * operands
 * ------------------------------------------------------------------------- */

static const int fmt_size[8] = {4, 4, 12, 12, 2, 8, 1, 0};

/* the source operand; ea: its address (0: a register or immediate); a packed
 * decimal one (format 3) goes to pk */
static uint64_t load_src(ctx_t &c, int fmt, int mode, int reg, uint32_t &ea, uint32_t pk[3]) {
  state_t &s = c.s;
  int size = fmt_size[fmt];
  if (mode == 0) {                        /* Dn: L, S, W, B only */
    uint32_t v = s.d[reg];
    switch (fmt) {
      case 0: return i_to_d((int32_t)v);
      case 1: return s_to_d(v);
      case 4: return i_to_d((int16_t)v);
      case 6: return i_to_d((int8_t)v);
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
      case 0: return i_to_d((int32_t)be(0, 4));
      case 1: return s_to_d((uint32_t)be(0, 4));
      case 2: { fpx_t x; x.se = (uint16_t)be(0, 2); x.m = be(4, 8); return to_d(x, 0); }
      case 3: for (int i = 0; i < 3; i++) pk[i] = (uint32_t)be(4 * i, 4); return 0;
      case 4: return i_to_d((int16_t)be(0, 2));
      case 5: return be(0, 8);
      case 6: return i_to_d((int8_t)b[0]);
    }
  }
  ea_t e = decode_ea(c, mode, reg, size == 12 ? 12 : size);
  uint32_t a = ea = e.addr;
  switch (fmt) {
    case 0: return i_to_d((int32_t)rd(s, a, 4));
    case 1: return s_to_d(rd(s, a, 4));
    case 2: { fpx_t x; x.se = (uint16_t)(rd(s, a, 4) >> 16); x.m = ((uint64_t)rd(s, a + 4, 4) << 32) | rd(s, a + 8, 4); return to_d(x, 0); }
    case 3: for (int i = 0; i < 3; i++) pk[i] = rd(s, a + 4 * i, 4); return 0;
    case 4: return i_to_d((int16_t)rd(s, a, 2));
    case 5: return ((uint64_t)rd(s, a, 4) << 32) | rd(s, a + 4, 4);
    case 6: return i_to_d((int8_t)rd(s, a, 1));
  }
  raise(c, VEC_LINE_F);
}

/* round to an integer the FPCR's way and saturate (OPERR on overflow); a NaN
 * writes the top bits of its (quieted) significand: OPERR for a quiet one,
 * SNAN for a signalling one (MC68881UM 6.1.2 / 6.1.3) */
static int64_t to_int(state_t &s, uint64_t v, int64_t lo, int64_t hi, int bits) {
  if (d_nan(v)) {
    if (!d_snan(v)) s.fpsr |= FPSR_OPERR;
    fpx_t x = from_d(nan1(s, v));
    return (int64_t)(x.m >> (64 - bits));
  }
  bool neg = v & D_SIGN;
  if (d_inf(v) || d_exp(v) >= 1023 + 62) {   /* |v| >= 2^62: integral, out of range */
    s.fpsr |= FPSR_OPERR;
    return neg ? lo : hi;
  }
  float64_t r = f64_roundToInt(F(v), softfloat_roundingMode, true);   /* INEX2 when it changed */
  int64_t n = f64_to_i64(r, softfloat_round_minMag, false);           /* exact */
  if (n < lo) { s.fpsr |= FPSR_OPERR; return lo; }
  if (n > hi) { s.fpsr |= FPSR_OPERR; return hi; }
  return n;
}

/* FMOVE FPn,<ea> */
static void store_dst(ctx_t &c, int fmt, int mode, int reg, uint64_t v) {
  state_t &s = c.s;
  begin_op(s);
  uint32_t w32 = 0;
  bool have32 = true;
  switch (fmt) {
    case 0: w32 = (uint32_t)to_int(s, v, INT32_MIN, INT32_MAX, 32); break;
    case 1:
      if (d_nan(v)) {                     /* truncated: sign and upper payload, quieted */
        uint64_t q = nan1(s, v);
        w32 = (uint32_t)((q >> 63) << 31) | 0x7f800000u | (uint32_t)((q & D_FRAC) >> 29);
      } else {
        w32 = tiny_s(s, f64_to_f32(F(v))).v;
      }
      break;
    case 4: w32 = (uint32_t)(uint16_t)to_int(s, v, INT16_MIN, INT16_MAX, 16); break;
    case 6: w32 = (uint32_t)(uint8_t)to_int(s, v, INT8_MIN, INT8_MAX, 8); break;
    default:
      have32 = false;
      if ((fmt == 2 || fmt == 5) && d_nan(v)) v = nan1(s, v);
      break;
  }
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
  if (fmt == 5) { wr(s, a, 4, (uint32_t)(v >> 32)); wr(s, a + 4, 4, (uint32_t)v); return; }
  fpx_t x = from_d(v);                    /* extended */
  wr(s, a, 4, (uint32_t)x.se << 16); wr(s, a + 4, 4, (uint32_t)(x.m >> 32)); wr(s, a + 8, 4, (uint32_t)x.m);
}

/* FMOVECR constants (68881 ROM offsets): the nearest doubles */
static uint64_t rom_constant(int off) {
  switch (off) {
    case 0x00: return 0x400921fb54442d18ull;   /* pi */
    case 0x0b: return 0x3fd34413509f79ffull;   /* log10(2) */
    case 0x0c: return 0x4005bf0a8b145769ull;   /* e */
    case 0x0d: return 0x3ff71547652b82feull;   /* log2(e) */
    case 0x0e: return 0x3fdbcb7b1526e50eull;   /* log10(e) */
    case 0x0f: return 0;                       /* 0.0 */
    case 0x30: return 0x3fe62e42fefa39efull;   /* ln(2) */
    case 0x31: return 0x40026bb1bbb55516ull;   /* ln(10) */
    case 0x32: return 0x3ff0000000000000ull;   /* 1e0 */
    case 0x33: return 0x4024000000000000ull;
    case 0x34: return 0x4059000000000000ull;
    case 0x35: return 0x40c3880000000000ull;
    case 0x36: return 0x4197d78400000000ull;
    case 0x37: return 0x4341c37937e08000ull;   /* 1e16 */
    case 0x38: return 0x4693b8b5b5056e17ull;
    case 0x39: return 0x4d384f03e93ff9f5ull;
    case 0x3a: return 0x5a827748f9301d32ull;
    case 0x3b: return 0x75154fdd7f73bf3cull;   /* 1e256 */
    case 0x3c: case 0x3d: case 0x3e: case 0x3f: return D_INF;   /* 1e512.. overflow a double */
  }
  return 0;
}

/* ---------------------------------------------------------------------------
 * the operations SoftFloat has no function for, exactly in integers (the same
 * C as uisa's millicode/fpd_num.h: d_round_pack, d_sglmul, d_sgldiv)
 * ------------------------------------------------------------------------- */

/* sig * 2^(e - 63) (sig's leading one at bit 63), with sticky bits below
 * sig, rounded to nbits significant bits (24 or 53) -- fewer on the
 * subnormal grid below 2^-1022 -- in mode (the 68881's: RN RZ RM RP).
 * flags: OVFL, UNFL (tiny before rounding, exact or not), INEX2 */
static uint64_t d_round_pack(bool neg, int e, uint64_t sig, bool sticky, int nbits, int mode, uint32_t &fl) {
  uint64_t sign = neg ? D_SIGN : 0;
  int lsb = e - (nbits - 1);              /* the exponent of the kept LSB */
  if (lsb < -1074) lsb = -1074;
  int drop = lsb - (e - 63);              /* the bits of sig below it (>= 11) */
  uint64_t q, rem = 0;
  bool below = false;                     /* rem and the sticky bit are below half */
  if (drop > 64) { q = 0; below = true; }
  else if (drop == 64) { q = 0; rem = sig; }
  else { q = sig >> drop; rem = sig & ((1ull << drop) - 1); }
  uint64_t half = drop >= 64 ? (1ull << 63) : (1ull << (drop - 1));
  bool inexact = (drop > 64 ? sig != 0 : rem != 0) || sticky;
  bool up = false;
  if (inexact) {
    if (mode == 0) up = !below && (rem > half || (rem == half && (sticky || (q & 1))));
    else if (mode == 2) up = neg;
    else if (mode == 3) up = !neg;
  }
  q += up ? 1 : 0;
  if (e < -1022) fl |= FPSR_UNFL;
  if (inexact) fl |= FPSR_INEX2;
  if (q == 0) return sign;
  int p = 63 - __builtin_clzll(q);
  int E = lsb + p;
  if (E > 1023) {
    fl |= FPSR_OVFL | FPSR_INEX2;
    bool inf = mode == 0 || (mode == 2 && neg) || (mode == 3 && !neg);
    if (inf) return sign | D_INF;
    return sign | (0x7feull << 52) | ((((1ull << (nbits - 1)) - 1) << (53 - nbits)) & D_FRAC);
  }
  if (E < -1022) return sign | q;         /* subnormal (lsb == -1074) */
  uint64_t frac = p > 52 ? (q >> (p - 52)) : (q << (52 - p));
  return sign | ((uint64_t)(E + 1023) << 52) | (frac & D_FRAC);
}

/* a finite nonzero double's significand truncated to 24 bits (s24, leading
 * one at bit 23) and the exponent of that bit */
static void d_trunc24(uint64_t d, uint64_t &s24, int &e) {
  int x = d_exp(d);
  uint64_t m = (d & D_FRAC) | (1ull << 52);
  e = x - 1023;
  if (x == 0) {
    int lz = __builtin_clzll(d & D_FRAC);
    m = (d & D_FRAC) << (lz - 11);
    e = -1011 - lz;
  }
  s24 = m >> 29;
}

/* FSGLMUL / FSGLDIV (MC68881UM 4.5.5.2, 6.1.4): the operands' mantissas
 * truncated to single, the result's rounded to single, the exponent range a
 * double's here (extended on a 68881). Finite nonzero operands */
static uint64_t d_sglmul(uint64_t a, uint64_t b, int mode, uint32_t &fl) {
  uint64_t sa, sb;
  int ea, eb;
  d_trunc24(a, sa, ea);
  d_trunc24(b, sb, eb);
  uint64_t p = sa * sb;                   /* exact: 47 or 48 bits */
  int lz = __builtin_clzll(p);
  return d_round_pack(((a ^ b) & D_SIGN) != 0, ea + eb - 46 + (63 - lz), p << lz, false, 24, mode, fl);
}
static uint64_t d_sgldiv(uint64_t a, uint64_t b, int mode, uint32_t &fl) {
  uint64_t sa, sb;
  int ea, eb;
  d_trunc24(a, sa, ea);
  d_trunc24(b, sb, eb);
  uint64_t n = sa << 40;
  uint64_t q = n / sb, rem = n % sb;      /* 40 or 41 bits and a remainder */
  int lz = __builtin_clzll(q);
  return d_round_pack(((a ^ b) & D_SIGN) != 0, ea - eb - 40 + (63 - lz), q << lz, rem != 0, 24, mode, fl);
}

/* ilogb of a finite nonzero double */
static int d_ilogb(uint64_t d) {
  int e = d_exp(d);
  if (e) return e - 1023;
  return (63 - __builtin_clzll(d & D_FRAC)) - 1074;
}

/* FSCALE's dst * 2^n, rounded once (musl's scalbn steps, MIT license, THIRD_PARTY.md: the intermediate
 * products are exact, or far enough below the final one) */
static uint64_t sf_scalbn(state_t &s, uint64_t y, int n) {
  float64_t v = F(y);
  if (n > 1023) {
    v = f64_mul(v, F(pow2(1023)));
    n -= 1023;
    if (n > 1023) { v = f64_mul(v, F(pow2(1023))); n -= 1023; if (n > 1023) n = 1023; }
  } else if (n < -1022) {
    v = f64_mul(v, F(pow2(-969)));
    n += 969;
    if (n < -1022) { v = f64_mul(v, F(pow2(-969))); n += 969; if (n < -1022) n = -1022; }
  }
  return tiny_d(s, f64_mul(v, F(pow2(n))));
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
    if (op_unimp(op)) return true;        /* no FS* / FD* form of those */
  }
  return op == 0x05 || op == 0x07 || op == 0x0b || op == 0x13 || op == 0x17 || op == 0x1b ||
         (op >= 0x29 && op <= 0x2f) || op == 0x39 || op > 0x3a;
}

static bool dyadic(int op) {
  return (op >= 0x20 && op <= 0x28) || op == 0x38;
}

static void arith(ctx_t &c, uint16_t ext, uint64_t src) {
  state_t &s = c.s;
  int op = ext & 0x7f, dreg = (ext >> 7) & 7;
  uint64_t dst = to_d(s.fp[dreg], 0), r = 0;   /* (a register holds a double: exact) */
  int prec = (s.fpcr >> 6) & 3;           /* 0 extended, 1 single, 2 double */
  int rm = (s.fpcr >> 4) & 3;
  if (op & 0x40) {                        /* FS* / FD* forms */
    prec = (op & 4) ? 2 : 1;
    op = (op == 0x41 || op == 0x45) ? 0x04 : (op & 0x3b);   /* FSSQRT / FDSQRT: FSQRT */
  }
  bool store = op != 0x38 && op != 0x3a;
  /* NaN operands (MC68881UM 4.5.4): no rounding precision, no other flag */
  if (dyadic(op) ? (d_nan(dst) || d_nan(src)) : d_nan(src)) {
    r = dyadic(op) ? nan2(s, dst, src) : nan1(s, src);
    if (store) s.fp[dreg] = from_d(r);
    set_cc(s, r);
    if (op == 0x38) s.fpsr &= ~FPSR_I;
    return;
  }
  uint32_t fl = 0;                        /* the exactly computed operations' flags */
  switch (op) {
    case 0x00: r = src; break;                                            /* FMOVE */
    case 0x01: r = f64_roundToInt(F(src), (uint_fast8_t)rm, true).v; break;   /* FINT */
    case 0x03: r = f64_roundToInt(F(src), softfloat_round_minMag, true).v; break;   /* FINTRZ */
    case 0x04: r = dnan(f64_sqrt(F(src)).v); break;                     /* FSQRT */
    case 0x18: r = src & ~D_SIGN; break;                                  /* FABS */
    case 0x1a: r = src ^ D_SIGN; break;                                   /* FNEG */
    case 0x1e:                                                            /* FGETEXP */
      if (d_inf(src)) { s.fpsr |= FPSR_OPERR; r = D_DNAN; }
      else if (d_zero(src)) r = src;
      else r = i_to_d(d_ilogb(src));
      break;
    case 0x1f:                                                            /* FGETMAN */
      if (d_inf(src)) { s.fpsr |= FPSR_OPERR; r = D_DNAN; }
      else if (d_zero(src)) r = src;
      else {
        uint64_t f = src & D_FRAC;
        if (d_exp(src) == 0) f = (f << (__builtin_clzll(f) - 11)) & D_FRAC;
        r = (src & D_SIGN) | 0x3ff0000000000000ull | f;
      }
      break;
    case 0x20: r = dnan(tiny_d(s, f64_div(F(dst), F(src)))); break;     /* FDIV */
    case 0x22: r = dnan(tiny_d(s, f64_add(F(dst), F(src)))); break;     /* FADD */
    case 0x23: r = dnan(tiny_d(s, f64_mul(F(dst), F(src)))); break;     /* FMUL */
    case 0x28: r = dnan(tiny_d(s, f64_sub(F(dst), F(src)))); break;     /* FSUB */
    case 0x24: case 0x27: {                                               /* FSGLDIV, FSGLMUL */
      uint64_t sg = (dst ^ src) & D_SIGN;
      bool div = op == 0x24;
      bool zd = d_zero(dst), zs = d_zero(src), id = d_inf(dst), is = d_inf(src);
      if (div ? ((zd && zs) || (id && is)) : ((zd && is) || (id && zs))) { s.fpsr |= FPSR_OPERR; r = D_DNAN; }
      else if (div && zs) { s.fpsr |= FPSR_DZ; r = sg | D_INF; }
      else if (id || (!div && is)) r = sg | D_INF;
      else if (zd || zs || is) r = sg;
      else r = div ? d_sgldiv(dst, src, rm, fl) : d_sglmul(dst, src, rm, fl);
      break;
    }
    case 0x26:                                                            /* FSCALE */
      if (d_inf(src)) { s.fpsr |= FPSR_OPERR; r = D_DNAN; }
      else if (d_inf(dst) || d_zero(dst)) r = dst;
      else {
        /* the source chopped to an integer, no flag; |src| >= 2^14 always
         * over- or underflows */
        int n = 0, x = d_exp(src);
        if (x >= 1023 + 14) n = 1 << 14;
        else if (x >= 1023) n = (int)((((src & D_FRAC) | (1ull << 52))) >> (52 - (x - 1023)));
        if (src & D_SIGN) n = -n;
        r = sf_scalbn(s, dst, n);
      }
      break;
    case 0x38:                                                            /* FCMP: dst - src */
      if (d_inf(dst) && d_inf(src) && !((dst ^ src) & D_SIGN)) r = dst & D_SIGN;
      else {
        uint_fast8_t f = softfloat_exceptionFlags;
        r = f64_sub(F(dst), F(src)).v;    /* its sign and zero only: no flags */
        softfloat_exceptionFlags = f;
      }
      break;
    case 0x3a: r = src; break;                                            /* FTST */
  }
  s.fpsr |= fl;
  if (store) {
    r = round_prec(s, r, prec);
    s.fp[dreg] = from_d(r);
  }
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
       * loaded value is rounded to a double with the FPCR's rounding mode, so
       * no FP register ever holds more than a double. The FPSR is not touched
       * (FMOVEM sets no exception bits). */
      fpx_t x;
      x.se = (uint16_t)(rd(s, a, 4) >> 16);
      x.m = ((uint64_t)rd(s, a + 4, 4) << 32) | rd(s, a + 8, 4);
      s.fp[r] = from_d(to_d(x, (s.fpcr >> 4) & 3));   /* a NaN keeps its payload, signalling or not */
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

/* an operand's tag in bits 31:29: 0 normal, 1 zero, 2 infinity, 3 NaN (no
 * double is an extended denormal) */
static uint32_t ftag(const uint32_t x[3]) {
  if ((x[0] & 0x7fff0000) == 0x7fff0000) return ((x[1] << 1) | x[2]) ? 3u << 29 : 2u << 29;
  return (x[1] | x[2]) ? 0 : 1u << 29;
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

static void arith(ctx_t &c, uint16_t ext, uint64_t src);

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
    for (auto &f : s.fp) f = from_d(D_DNAN);   /* the default NaN, as a double holds it */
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
    arith(c, cmd, to_d(x, 0));
    end_op(s);
  }
}

/* FSIN, FCOS, FTAN and FSINCOS of |x| >= 32: Motorola's package reduces from
 * 15 pi up itself, rounding to an integer by adding 2^63, which needs a 64-bit
 * significand where the registers here hold doubles.  So reduce the operand in
 * the frame, modulo 2 pi into [-pi, pi], with the 66-bit pi of the package
 * ($C90FDAA2 and $85A308D3, 34 bits lower).  From about 2^66 up nothing is
 * left of the operand (as on a 68881); 2^127 and more only stay in range. */
static bool op_trig(int op) { return op == 0x0e || op == 0x0f || op == 0x1d || (op & 0x78) == 0x30; }
static void trig_reduce(uint32_t x[3]) {
  int e = (int)((x[0] >> 16) & 0x7fff) - 16383;
  if (e < 5 || e == 16384) return;
  if (e > 127) e = 127;
  /* in units of 2^-63: |x| = m 2^e, 2 pi = p */
  const unsigned __int128 p = ((unsigned __int128)0xc90fdaa2u << 34) + 0x85a308d3u;
  unsigned __int128 r = ((uint64_t)x[1] << 32) | x[2];
  for (int i = 0; i < e; i++) {
    r <<= 1;
    if (r >= p) r -= p;
  }
  uint32_t sign = x[0] & 0x80000000;
  if (r > p - r) { r = p - r; sign ^= 0x80000000; }
  int k = 0;
  while (r >> 64) { r >>= 1; k++; }       /* at most one bit, below any register's */
  uint64_t m = (uint64_t)r;
  while (!(m >> 63)) { m <<= 1; k--; }
  x[0] = sign | (uint32_t)(16383 + k) << 16;
  x[1] = (uint32_t)(m >> 32);
  x[2] = (uint32_t)m;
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
        uint64_t v = to_d(s.fp[(ext >> 7) & 7], 0);
        int fmt = (ext >> 10) & 7;
        if (fmt == 3 || fmt == 7) {       /* packed, static or dynamic k */
          if (mode < 2 || (mode == 7 && reg >= 2)) raise(c, VEC_LINE_F);
          uint32_t ea = decode_ea(c, mode, reg, 12).addr;
          set_ext(s.fp_opnd, from_d(v));
          unsupp(c, ext, ea);
        }
        store_dst(c, fmt, mode, reg, v);
        return;
      }
      if (cls != 0 && cls != 2) raise(c, VEC_LINE_F);
      s.fpiar = c.ipc;
      if (cls == 2 && ((ext >> 10) & 7) == 7) {   /* FMOVECR */
        begin_op(s);
        uint64_t r = round_prec(s, rom_constant(ext & 0x7f), (s.fpcr >> 6) & 3);
        s.fp[(ext >> 7) & 7] = from_d(r);
        set_cc(s, r);
        end_op(s);
        return;
      }
      int opm = ext & 0x7f;
      if (op_undef(opm)) raise(c, VEC_LINE_F);
      bool packed = cls == 2 && ((ext >> 10) & 7) == 3;
      uint32_t ea = 0;
      uint64_t src = cls == 0 ? to_d(s.fp[(ext >> 10) & 7], 0) : load_src(c, (ext >> 10) & 7, mode, reg, ea, s.fp_opnd);
      if (op_unimp(opm)) {
        if (!packed) {
          set_ext(s.fp_opnd, from_d(src));
          if (op_trig(opm)) trig_reduce(s.fp_opnd);
        }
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
