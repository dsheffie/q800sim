/* 68040 FPU. For now: FSAVE/FRESTORE (null and idle frames), FMOVE and
 * FMOVEM of the control registers, and FMOVEM of the data registers, which is
 * what a kernel needs to save and restore FP state. Arithmetic (extended
 * precision, to be built on SoftFloat) is not implemented yet and raises the
 * F-line exception. */
#include "cpu_int.hh"

static void mark_used(state_t &s) { s.fpu_null = false; }

static uint32_t ctl_read(state_t &s, int which) {
  return which == 4 ? s.fpcr : which == 2 ? s.fpsr : s.fpiar;
}
static void ctl_write(state_t &s, int which, uint32_t v) {
  if (which == 4) s.fpcr = v & 0xfff0;
  else if (which == 2) s.fpsr = v & 0x0ffffff8;
  else s.fpiar = v;
}

/* FMOVE/FMOVEM of FPCR (bit 12 of the list = 4), FPSR (2), FPIAR (1) */
static void fmovem_ctl(ctx_t &c, uint16_t ext) {
  state_t &s = c.s;
  int mode = (c.op >> 3) & 7, reg = c.op & 7;
  int list = (ext >> 10) & 7;
  bool to_mem = ext & 0x2000;
  int n = __builtin_popcount(list);
  if (n == 0) raise(c, VEC_LINE_F);
  if (mode == 0 || mode == 1) {           /* one register to/from Dn/An */
    if (n != 1 || (mode == 1 && list != 1)) raise(c, VEC_LINE_F);
    uint32_t &r = mode == 0 ? s.d[reg] : s.a[reg];
    if (to_mem) r = ctl_read(s, list);
    else ctl_write(s, list, r);
    mark_used(s);
    return;
  }
  if (mode == 7 && reg == 4) {            /* immediate */
    if (to_mem) raise(c, VEC_LINE_F);
    for (int w = 4; w >= 1; w >>= 1)
      if (list & w) ctl_write(s, w, fetch32(c));
    mark_used(s);
    return;
  }
  uint32_t a;
  if (mode == 4) {
    s.a[reg] -= 4 * n;
    a = s.a[reg];
  } else if (mode == 3) {
    a = s.a[reg];
    s.a[reg] += 4 * n;
  } else {
    a = decode_ea(c, mode, reg, 4).addr;
  }
  for (int w = 4; w >= 1; w >>= 1) {
    if (!(list & w)) continue;
    if (to_mem) wr(s, a, 4, ctl_read(s, w));
    else ctl_write(s, w, rd(s, a, 4));
    a += 4;
  }
  mark_used(s);
}

/* FMOVEM of FP0-FP7 as 12-byte extended values */
static void fmovem_data(ctx_t &c, uint16_t ext) {
  state_t &s = c.s;
  int mode = (c.op >> 3) & 7, reg = c.op & 7;
  bool to_mem = ext & 0x2000;
  int lmode = (ext >> 11) & 3;            /* 0 static predec, 1 dynamic predec, 2 static, 3 dynamic */
  uint8_t list = (lmode & 1) ? (uint8_t)s.d[(ext >> 4) & 7] : (uint8_t)ext;
  bool predec = !(lmode & 2);
  if (mode == 0 || mode == 1 || (mode == 7 && reg == 4)) raise(c, VEC_LINE_F);
  int n = __builtin_popcount(list);
  uint32_t a;
  if (mode == 4) {
    if (!predec || !to_mem) raise(c, VEC_LINE_F);
    s.a[reg] -= 12 * n;
    a = s.a[reg];
    /* predecrement lists have FP7 in bit 0 */
    uint8_t rl = 0;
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
      s.fp[r].se = (uint16_t)(rd(s, a, 4) >> 16);
      s.fp[r].m = ((uint64_t)rd(s, a + 4, 4) << 32) | rd(s, a + 8, 4);
    }
    a += 12;
  }
  mark_used(s);
}

void exec_fsave(ctx_t &c, uint32_t ea) {
  /* 68040: a null frame (one longword of zero) until the FPU has been used,
   * then an idle frame (version 0x41, size 0) */
  wr(c.s, ea, 4, c.s.fpu_null ? 0 : 0x41000000);
}

void exec_frestore(ctx_t &c, uint32_t ea) {
  uint32_t v = rd(c.s, ea, 4);
  if ((v >> 24) == 0) {                   /* null frame: reset the FPU */
    c.s.fpu_null = true;
    c.s.fpcr = c.s.fpsr = c.s.fpiar = 0;
    for (auto &f : c.s.fp) { f.se = 0x7fff; f.m = 0xffffffffffffffffull; }   /* NaN */
    return;
  }
  c.s.fpu_null = false;
}

void exec_fpu(ctx_t &c) {
  state_t &s = c.s;
  uint16_t op = c.op;
  int type = (op >> 6) & 7, mode = (op >> 3) & 7, reg = op & 7;
  if (type == 4 || type == 5) {           /* FSAVE / FRESTORE */
    if (!super(s)) raise(c, VEC_PRIV);
    uint32_t a;
    if (type == 4 && mode == 4) { s.a[reg] -= 4; a = s.a[reg]; }
    else if (type == 5 && mode == 3) { a = s.a[reg]; s.a[reg] += 4; }
    else a = decode_ea(c, mode, reg, 4).addr;
    if (type == 4) exec_fsave(c, a); else exec_frestore(c, a);
    return;
  }
  if (type == 0) {
    uint16_t ext = fetch16(c);
    int cls = ext >> 13;
    if (cls == 4 || cls == 5) { fmovem_ctl(c, ext); return; }
    if (cls == 6 || cls == 7) { fmovem_data(c, ext); return; }
  }
  raise(c, VEC_LINE_F);                   /* arithmetic, FBcc, FScc, ...: not yet */
}
