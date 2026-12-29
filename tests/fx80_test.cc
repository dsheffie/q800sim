/* fx80.hh against the host's x87 (every precision; the range where the two
 * formats agree), against the host's float and double (their whole range), and
 * by identities where only the 68881's format exists */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cfenv>
#include <cmath>
#include "../fx80.hh"
using namespace fx80;
static uint64_t st;
static uint64_t rnd() { st ^= st << 13; st ^= st >> 7; st ^= st << 17; return st * 0x2545f4914f6cdd1dull; }
static long double to_ld(const num_t &x) { long double r = 0; uint64_t m = x.m; if(special(x) and !(m << 1)) { m = 1ull << 63; } memcpy(&r, &m, 8); memcpy((char *)&r + 8, &x.se, 2); return r; }
static num_t of_ld(long double v) { num_t r; memcpy(&r.m, &v, 8); memcpy(&r.se, (char *)&v + 8, 2); if(special(r) and !(r.m << 1)) { r.m = 0; } return r; }
static void cw(int prec, int mode) { static const int pc[3] = {3, 0, 2}, rc[4] = {0, 3, 1, 2}; uint16_t w = 0x3f | (pc[prec] << 8) | (rc[mode] << 10); __asm__ volatile("fldcw %0" :: "m"(w)); }
static uint32_t sw() { uint16_t w; __asm__ volatile("fnstsw %0; fnclex" : "=a"(w)); return ((w & 1) ? F_OPERR : 0) | ((w & 4) ? F_DZ : 0) | ((w & 8) ? F_OVFL : 0) | ((w & 32) ? F_INEX2 : 0); }
static uint64_t sig() {
  uint64_t m = rnd();
  switch(rnd() & 7)
    {
    case 0: m = ~0ull << (rnd() & 63); break;
    case 1: m = 1ull << 63; break;
    case 2: m &= ~0ull << 40; break;
    case 3: m &= ~0ull << 11; break;
    case 4: m = (1ull << 63) | (1ull << (rnd() & 63)); break;
    case 5: m = ~(1ull << (rnd() & 63)); break;
    default: break;
    }
  return m | (1ull << 63);
}
static num_t gen(int lo, int hi) {
  unsigned k = rnd() & 63;
  if(k == 0) { return zero(rnd() & 1); }
  if(k == 1) { return inf(rnd() & 1); }
  return mk(rnd() & 1, lo + (int)(rnd() % (hi - lo + 1)), sig());
}
static long bad = 0;
/* the flags as an IEEE machine has them: every overflow is inexact */
static uint32_t hostf(uint32_t f) { return (f & ~F_UNFL) | ((f & F_OVFL) ? (uint32_t)F_INEX2 : 0); }
static void fail(const char *w, const num_t &a, const num_t &b, int p, int m, const num_t &r, uint32_t f, const num_t &q, uint32_t g) {
  if(bad++ < 12) { printf("FAIL %s p%d m%d %04x.%016llx %04x.%016llx -> %04x.%016llx %x want %04x.%016llx %x\n", w, p, m, a.se, (unsigned long long)a.m, b.se, (unsigned long long)b.m, r.se, (unsigned long long)r.m, f, q.se, (unsigned long long)q.m, g); }
}
static bool same(const num_t &a, const num_t &b) { return a.se == b.se && a.m == b.m; }
template<typename T, typename U> static void ieee(long n, int prec, int EB, int FB) {
  static const int rc[4] = {FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD};
  for(long i = 0; i < n; i++) {
    U x = (U)rnd(), y = (U)rnd();
    const U em = ((U)1 << EB) - 1;
    /* near the ends of the range half the time */
    if(rnd() & 1) { x &= ~(em << FB); x |= (U)((rnd() & 1) ? rnd() % 40 : em - 1 - rnd() % 40) << FB; }
    if(rnd() & 1) { y &= ~(em << FB); y |= (U)((rnd() & 1) ? rnd() % 40 : em / 2 + rnd() % 40) << FB; }
    if(((x >> FB) & em) == em or ((y >> FB) & em) == em) { continue; }
    volatile T a, b, r; memcpy((void *)&a, &x, sizeof x); memcpy((void *)&b, &y, sizeof y);
    int m = rnd() & 3, op = rnd() % 5; uint32_t f = 0; num_t p = from_ieee(x, EB, FB), q = from_ieee(y, EB, FB), z;
    fesetround(rc[m]); feclearexcept(FE_ALL_EXCEPT);
    switch(op)
      {
      case 0: r = a + b; z = add(p, q, prec, m, f); break;
      case 1: r = a - b; z = sub(p, q, prec, m, f); break;
      case 2: r = a * b; z = mul(p, q, prec, m, f); break;
      case 3: r = a / b; z = div(p, q, prec, m, f); break;
      default: r = std::sqrt((T)a); z = sqrt(p, prec, m, f); break;
      }
    int e = fetestexcept(FE_ALL_EXCEPT);
    uint32_t g = ((e & FE_INVALID) ? F_OPERR : 0) | ((e & FE_DIVBYZERO) ? F_DZ : 0) | ((e & FE_OVERFLOW) ? F_OVFL : 0) | ((e & FE_INEXACT) ? F_INEX2 : 0);
    U w; memcpy(&w, (void *)&r, sizeof w);
    if(is_nan(z)) { if(r == r) { fail("ieee nan", p, q, prec, m, z, f, zero(0), g); } continue; }
    if((U)to_ieee(z, EB, FB) != w or hostf(f) != g) { num_t v = from_ieee(w, EB, FB); fail("ieee", p, q, prec, op * 10 + m, z, f, v, g); }
  }
  fesetround(FE_TONEAREST);
}
int main(int c, char **v) {
  st = c > 1 ? strtoull(v[1], 0, 0) * 0x9e3779b97f4a7c15ull + 1 : 1;
  long n = c > 2 ? atol(v[2]) : 4000000;
  /* the x87: results of exponent 1 and up, inside the precision's range */
  for(long i = 0; i < n; i++) {
    int p = rnd() % 3, m = rnd() & 3, op = rnd() % 6; uint32_t f = 0;
    int lo = p == 0 ? 1 : p == 1 ? 16383 - 60 : 16383 - 500, hi = p == 0 ? 0x7ffe : p == 1 ? 16383 + 60 : 16383 + 500;
    num_t a = gen(lo, hi), b = gen(lo, hi), r, q;
    if((rnd() & 1) and !special(a) and a.m) { int e = expo(a) + (int)(rnd() % 140) - 70; if(e >= lo and e <= hi) { b = mk(rnd() & 1, e, (rnd() & 3) ? sig() : a.m); } }
    volatile long double x = to_ld(a), y = to_ld(b), z = 0;
    cw(p, m); sw();
    switch(op)
      {
      case 0: z = x + y; r = add(a, b, p, m, f); break;
      case 1: z = x - y; r = sub(a, b, p, m, f); break;
      case 2: z = x * y; r = mul(a, b, p, m, f); break;
      case 3: z = x / y; r = div(a, b, p, m, f); break;
      case 4: { long double t = x; __asm__ volatile("fsqrt" : "+t"(t)); z = t; r = sqrt(a, p, m, f); break; }
      default: { long double t = x; __asm__ volatile("frndint" : "+t"(t)); z = t; r = rint(a, m, f); break; }
      }
    uint32_t g = sw(); cw(0, 0);
    q = of_ld(z);
    if(is_nan(q)) { q = DNAN; }
    if(!special(q) and expo(q) == 0 and q.m) { continue; }   /* an x87 denormal: another format */
    if(!special(r) and expo(r) == 0 and r.m) { continue; }
    if(!special(q) and q.m == 0 and (f & F_UNFL)) { continue; }
    if(!same(r, q) or hostf(f) != g) { fail("x87", a, b, p, op * 10 + m, r, f, q, g); }
  }
  ieee<float, uint32_t>(n, P_S, 8, 23);
  ieee<double, uint64_t>(n, P_D, 11, 52);
  /* the 68881's bottom end: scaling both operands up by 2^k must scale the
   * exact result (sums there are exact); products against a shifted-up product
   * rounded at the denormal's place */
  for(long i = 0; i < n; i++) {
    int m = rnd() & 3; uint32_t f = 0, g = 0;
    num_t a = mk(rnd() & 1, rnd() % 3, rnd()), b = mk(rnd() & 1, rnd() % 3, rnd());
    if(!a.m or !b.m) { continue; }
    num_t r = add(a, b, P_X, m, f), u = add(scale(a, 200, P_X, m, g), scale(b, 200, P_X, m, g), P_X, m, g);
    /* (a sum above the grid of exponent 0 may round; scale the result down) */
    if(u.m) { uint32_t h = 0; num_t w = scale(u, -200, P_X, m, h); if(!same(r, w) or ((f ^ (g | h)) & F_INEX2)) { fail("low add", a, b, 0, m, r, f, w, g | h); } }
    f = 0;
    int ea = 8000 + rnd() % 400, eb = 16383 - ea - (int)(rnd() % 80);
    a = mk(rnd() & 1, ea, sig()); b = mk(rnd() & 1, eb, sig());
    r = mul(a, b, P_X, m, f);
    u128 full = (u128)a.m * b.m; int e = ea + eb - 16383;   /* value = full 2^(e - 16383 - 126) */
    int sh = 126 - 63 - e;                                  /* bits below 2^(-16383 - 63) */
    if(e < -1 or (e == -1 and !(full >> 127))) {
      u128 q = sh > 127 ? 0 : full >> sh, rem = sh > 127 ? 1 : full & (((u128)1 << sh) - 1); bool s = neg(a) != neg(b);
      u128 half = (u128)1 << ((sh > 127 ? 127 : sh) - 1); if(sh == 128) { rem = full; half = (u128)1 << 127; }
      bool up = m == RN ? (sh <= 128 and (rem > half or (rem == half and (q & 1)))) : m == RM ? (s and rem) : m == RP ? (!s and rem) : false;
      q += up; num_t w = mk(s, 0, (uint64_t)q);
      if((q >> 64) == 0 and (!same(r, w) or !(f & F_UNFL) or !!(f & F_INEX2) != !!rem)) { fail("low mul", a, b, 0, m, r, f, w, rem ? F_INEX2 : 0); }
    }
  }
  printf("fx80: %ld failures\n", bad);
  return bad != 0;
}
