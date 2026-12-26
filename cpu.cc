#include <algorithm>
#include <vector>
/* 68040 ISS: memory access through the MMU, exception processing, interrupts
 * and the per-instruction step. The instructions are in ops.cc and fpu.cc. */
#include <cstdlib>
#include <cstring>
#include "cpu_int.hh"

/* ---------------------------------------------------------------------------
 * MMU (68040: TC.E enables translation, TC.P selects 8K pages; the
 * transparent-translation registers are checked first). Translations are
 * cached in the TLB (cpu.hh), flushed where the 68040 flushes its ATC.
 * ------------------------------------------------------------------------- */

static bool tt_match(uint32_t tt, uint32_t va, bool sup) {
  if (!(tt & 0x8000)) return false;
  uint32_t base = tt >> 24, mask = (tt >> 16) & 0xff;
  if (((va >> 24) & ~mask & 0xff) != (base & ~mask & 0xff)) return false;
  uint32_t sf = (tt >> 13) & 3;           /* 0 user only, 1 supervisor only, 2/3 both */
  if (sf == 0 && sup) return false;
  if (sf == 1 && !sup) return false;
  return true;
}

static uint32_t phys_rd32(state_t &s, uint32_t pa, bool &berr) {
  uint32_t v = 0;
  if (!s.bus->read(pa, 4, v)) berr = true;
  return v;
}
static void phys_wr32(state_t &s, uint32_t pa, uint32_t v) {
  s.bus->walk_write(pa, 4, v);
}

/* Translate va. False on a fault (invalid descriptor, write protect,
 * supervisor-only page, or a bus error during the walk). With probe set
 * (PTEST), no used/modified bits are written and *mmusr gets the 68040 MMUSR. */
/* *wok: the translation also allows writes with no further table update
 * (writable, and the page's M bit already set) */
bool mmu_translate(state_t &s, uint32_t va, bool write, int fc, uint32_t &pa, bool probe, uint32_t *mmusr, bool *wok, uint8_t *cm) {
  bool sup = fc & 4, insn = (fc & 3) == 2;
  uint32_t tt0 = insn ? s.itt0 : s.dtt0, tt1 = insn ? s.itt1 : s.dtt1;
  if (tt_match(tt0, va, sup) || tt_match(tt1, va, sup)) {
    uint32_t tt = tt_match(tt0, va, sup) ? tt0 : tt1;
    pa = va;
    if (mmusr) *mmusr = (va & 0xfffff000) | 0x2 | 0x1 | (tt & 0x4) | (tt & 0x60) | (tt & 0x300);
    if (wok) *wok = !(tt & 0x4);
    if (cm) *cm = (uint8_t)((tt >> 5) & 3);
    return !(write && (tt & 0x4));
  }
  if (!(s.tc & 0x8000)) {
    pa = va;
    if (mmusr) *mmusr = 0;
    if (wok) *wok = true;
    if (cm) *cm = CM_NOMMU;
    return true;
  }
  bool p8k = s.tc & 0x4000, berr = false, wp = false;
  uint32_t root = (sup ? s.srp : s.urp) & 0xfffffe00;
  uint32_t ra = root + ((va >> 25) & 0x7f) * 4;
  uint32_t rdsc = phys_rd32(s, ra, berr);
  if (berr || (rdsc & 3) < 2) goto fault;
  wp |= rdsc & 4;
  if (!probe && !(rdsc & 8)) phys_wr32(s, ra, rdsc | 8);
  {
    uint32_t pta = (rdsc & 0xfffffe00) + ((va >> 18) & 0x7f) * 4;
    uint32_t pdsc = phys_rd32(s, pta, berr);
    if (berr || (pdsc & 3) < 2) goto fault;
    wp |= pdsc & 4;
    if (!probe && !(pdsc & 8)) phys_wr32(s, pta, pdsc | 8);
    uint32_t pga = p8k ? (pdsc & 0xffffff80) + ((va >> 13) & 0x1f) * 4 : (pdsc & 0xffffff00) + ((va >> 12) & 0x3f) * 4;
    uint32_t pg = phys_rd32(s, pga, berr);
    if (!berr && (pg & 3) == 2) {          /* indirect */
      pga = pg & 0xfffffffc;
      pg = phys_rd32(s, pga, berr);
    }
    if (berr || (pg & 3) == 0 || (pg & 3) == 2) goto fault;
    wp |= pg & 4;
    uint32_t pmask = p8k ? 0xffffe000 : 0xfffff000;
    if (mmusr)
      *mmusr = (pg & pmask) | (pg & 0x7e4) | 0x1;  /* G U1 U0 S CM M W, R */
    if ((pg & 0x80) && !sup) return false;     /* supervisor only */
    if (write && wp) return false;
    if (!probe) {
      uint32_t npg = pg | 8 | (write ? 0x10 : 0);
      if (npg != pg) phys_wr32(s, pga, npg);
    }
    pa = (pg & pmask) | (va & ~pmask);
    if (wok) *wok = !wp && (write || (pg & 0x10));
    if (cm) *cm = (uint8_t)((pg >> 5) & 3);
    return true;
  }
fault:
  if (mmusr) *mmusr = berr ? 0x800 : 0;
  return false;
}

/* ---------------------------------------------------------------------------
 * Memory access
 * ------------------------------------------------------------------------- */

[[noreturn]] static void fault(uint32_t va, bool write, int size, int fc, bool atc, bool ma) {
  uint16_t ssw = (uint16_t)(fc & 7);
  ssw |= size == 1 ? SSW_SIZE_B : size == 2 ? SSW_SIZE_W : SSW_SIZE_L;
  if (!write) ssw |= SSW_RW;
  if (atc) ssw |= SSW_ATC;
  if (ma) ssw |= SSW_MA;
  throw access_fault{va, ssw};
}

/* one access that does not cross a page */
static uint32_t access1(state_t &s, uint32_t va, int size, int fc, bool write, uint32_t v, int fsize, bool ma) {
  uint32_t tag = (va & ~0xfffu) | 8 | (uint32_t)(fc & 7);
  state_t::tlb_e &e = s.tlb[((va >> 12) ^ ((uint32_t)(fc & 3) << 8)) & (state_t::TLB_N - 1)];
  if (e.tag != tag || (write && !e.wok)) {
    uint32_t tpa;
    bool wok = false;
    uint8_t cm = CM_NOMMU;
    if (!mmu_translate(s, va, write, fc, tpa, false, nullptr, &wok, &cm)) fault(va, write, fsize, fc, true, ma);
    e.tag = tag;
    e.wok = wok;
    e.cm = cm;
    e.pa = tpa & ~0xfffu;
    e.host = s.bus->host_page(e.pa);
  }
  uint32_t off = va & 0xfff;
  if (!write && (fc & 3) != 2) {         /* data loads, by cache mode (Q8_LDSTATS) */
    state_t::ld_stats_t &st = s.ld_stats;
    const int k = !(s.cacr & 0x80000000u) ? 5 : e.cm;   /* 5: CACR.DE off */
    st.n[k][e.host ? 0 : 1]++;
    if (!e.host) st.dev_pages[e.pa]++;
  }
  if (s.ldstats && (fc & 3) != 2) {      /* uncached-by-PC prediction study */
    const bool uc = !(s.cacr & 0x80000000u) || e.cm == 2 || e.cm == 3;
    const uint32_t idx = s.cur_nacc < 127 ? s.cur_nacc : 127;
    s.cur_nacc++;
    const uint64_t keys[2] = {s.cur_ipc, ((uint64_t)s.cur_ipc << 8) | (write ? 0x80u : 0u) | idx};
    for (int k = 0; k < 2; k++) {
      uint8_t &t = s.ucp.tab[k][keys[k]];
      if (!(t & 4)) s.ucp.cold[k][uc]++;
      else {
        s.ucp.pred[k][0][uc][t & 1]++;          /* last outcome */
        s.ucp.pred[k][1][uc][(t >> 1) & 1]++;   /* ever uncached (sticky) */
      }
      t = (uint8_t)(4 | (uc ? 3 : (t & 2)));
    }
    (uc ? s.ucp.mixed_uc : s.ucp.mixed_c)[s.cur_ipc]++;
  }
  if (e.host) {                          /* plain RAM: no bus call */
    uint8_t *p = e.host + off;
    if (write) {
      for (int i = size - 1; i >= 0; i--) { p[i] = (uint8_t)v; v >>= 8; }
      return 0;
    }
    uint32_t r = 0;
    for (int i = 0; i < size; i++) r = (r << 8) | p[i];
    return r;
  }
  uint32_t pa = e.pa | off;
  if (write) {
    if (!s.bus->write(pa, size, v)) fault(va, write, fsize, fc, false, ma);
    return 0;
  }
  uint32_t r = 0;
  if (!s.bus->read(pa, size, r)) fault(va, write, fsize, fc, false, ma);
  return r;
}

static bool crosses(uint32_t va, int size) {
  return ((va & 0xfff) + (uint32_t)size) > 0x1000;
}

uint32_t mem_read(state_t &s, uint32_t va, int size, int fc) {
  if (!crosses(va, size)) return access1(s, va, size, fc, false, 0, size, false);
  uint32_t v = 0;
  for (int i = 0; i < size; i++) v = (v << 8) | access1(s, va + i, 1, fc, false, 0, size, i > 0);
  return v;
}

void mem_write(state_t &s, uint32_t va, int size, uint32_t v, int fc) {
  if (!crosses(va, size)) { access1(s, va, size, fc, true, v, size, false); return; }
  for (int i = 0; i < size; i++) access1(s, va + i, 1, fc, true, (v >> (8 * (size - 1 - i))) & 0xff, size, i > 0);
}

uint16_t fetch16(ctx_t &c) {
  uint32_t v = mem_read(c.s, c.pc, 2, super(c.s) ? FC_SPROG : FC_UPROG);
  c.pc += 2;
  return (uint16_t)v;
}

uint32_t fetch32(ctx_t &c) {
  uint32_t hi = fetch16(c);
  return (hi << 16) | fetch16(c);
}

/* ---------------------------------------------------------------------------
 * SR and stack pointers. a[7] is the active stack pointer; usp/isp/msp hold
 * the inactive ones (the active one's slot is stale).
 * ------------------------------------------------------------------------- */

uint16_t ccr(const state_t &s) { return s.sr & 0x1f; }

static uint32_t &sp_slot(state_t &s, uint16_t sr) {
  if (!(sr & SR_S)) return s.usp;
  return (sr & SR_M) ? s.msp : s.isp;
}

void set_sr(state_t &s, uint16_t v) {
  v &= 0xf71f;
  sp_slot(s, s.sr) = s.a[7];
  s.sr = v;
  s.a[7] = sp_slot(s, s.sr);
}

/* ---------------------------------------------------------------------------
 * Exceptions
 * ------------------------------------------------------------------------- */

[[noreturn]] void raise(ctx_t &c, int vec) { throw insn_exc{vec, c.ipc, 0, 0}; }
[[noreturn]] void raise_trap(ctx_t &c, int vec) { throw insn_exc{vec, c.pc, 2, c.ipc}; }

static void push16(state_t &s, uint16_t v) { s.a[7] -= 2; mem_write(s, s.a[7], 2, v, FC_SDATA); }
static void push32(state_t &s, uint32_t v) { s.a[7] -= 4; mem_write(s, s.a[7], 4, v, FC_SDATA); }

/* enter supervisor state and return the SR to stack */
static uint16_t exc_enter(state_t &s) {
  uint16_t old = s.sr;
  set_sr(s, (uint16_t)((s.sr | SR_S) & ~(SR_T0 | SR_T1)));
  return old;
}

static void exc_vector(state_t &s, int vec) {
  s.pc = mem_read(s, s.vbr + (uint32_t)vec * 4, 4, FC_SDATA);
  s.stopped = false;
}

/* frame for an instruction exception */
static void take_insn_exc(state_t &s, const insn_exc &e) {
  if (s.exc_log) fprintf(s.exc_log, "%llu: vector %d at %08x (stacked pc %08x, sr %04x)\n",
                         (unsigned long long)s.icnt, e.vec, e.addr ? e.addr : e.pc, e.pc, s.sr);
  uint16_t old = exc_enter(s);
  uint16_t fv = (uint16_t)((e.fmt << 12) | (e.vec * 4));
  if (e.fmt == 2 || e.fmt == 3) push32(s, e.addr);
  if (e.fmt == 4) { push32(s, e.addr); push32(s, e.pc); }   /* ea, then the faulting PC */
  push16(s, fv);
  push32(s, e.fmt == 4 ? e.addr : e.pc);
  push16(s, old);
  exc_vector(s, e.vec);
}

/* format 7 access error frame (30 words); the stacked PC is the faulting
 * instruction, which RTE restarts */
static void take_access_fault(state_t &s, const access_fault &f, uint32_t ipc) {
  if (s.exc_log) fprintf(s.exc_log, "%llu: access fault at %08x: address %08x ssw %04x\n",
                         (unsigned long long)s.icnt, ipc, f.addr, f.ssw);
  uint16_t old = exc_enter(s);
  /* 60 bytes; from the top of the frame down: PD3..PD1, WB1D/PD0, WB1A,
   * WB2D, WB2A, WB3D, WB3A, FA, WB1S, WB2S, WB3S, SSW, EA, format/vector,
   * PC, SR */
  for (int i = 0; i < 4; i++) push32(s, 0);      /* PD3, PD2, PD1, PD0 (= WB1D) */
  push32(s, 0);                                  /* WB1A */
  push32(s, 0); push32(s, 0);                    /* WB2D, WB2A */
  push32(s, 0); push32(s, f.addr);               /* WB3D, WB3A */
  push32(s, f.addr);                             /* FA */
  push16(s, 0); push16(s, 0); push16(s, 0);      /* WB1S, WB2S, WB3S */
  push16(s, f.ssw);
  push32(s, f.addr);                             /* EA */
  push16(s, (uint16_t)(0x7000 | VEC_ACCESS * 4));
  push32(s, ipc);
  push16(s, old);
  exc_vector(s, VEC_ACCESS);
}

static void take_interrupt(state_t &s, int level) {
  int vec = s.bus->irq_ack(level);
  if (vec < 0) vec = VEC_AUTO + level;
  if (s.exc_log) fprintf(s.exc_log, "%llu: interrupt level %d at %08x\n", (unsigned long long)s.icnt, level, s.pc);
  uint16_t old = exc_enter(s);
  push16(s, (uint16_t)(vec * 4));
  push32(s, s.pc);
  push16(s, old);
  if (s.sr & SR_M) {                             /* throwaway frame on the ISP */
    set_sr(s, (uint16_t)(s.sr & ~SR_M));
    push16(s, (uint16_t)(0x1000 | vec * 4));
    push32(s, s.pc);
    push16(s, (uint16_t)(old | SR_S));           /* S set: RTE goes on to the master stack */
  }
  s.sr = (uint16_t)((s.sr & ~SR_I) | (level << 8));
  exc_vector(s, vec);
}

/* ---------------------------------------------------------------------------
 * Step
 * ------------------------------------------------------------------------- */

void state_t::reset() {
  sr = SR_S | SR_I;
  vbr = 0;
  tc = itt0 = itt1 = dtt0 = dtt1 = 0;
  cacr = 0;
  fpu_null = true;
  fpcr = fpsr = fpiar = 0;
  stopped = halted = false;
  tlb_flush();
  a[7] = mem_read(*this, 0, 4, FC_SPROG);
  pc = mem_read(*this, 4, 4, FC_SPROG);
}

/* Q8_MIX=1: the instruction mix (classes of interest for the uisa core), by
 * opword, printed at exit by mix_report() */
static bool mix_on = getenv("Q8_MIX") != nullptr;
enum { MX_ALL, MX_ROM, MX_USER, MX_LINEA, MX_LINEF_FPU, MX_FSAVE_FRESTORE, MX_MOVE16, MX_CINV_CPUSH, MX_PFLUSH,
       MX_PTEST, MX_LINEF_OTHER, MX_MOVEC, MX_RTE, MX_STOP, MX_TRAP, MX_MOVEM, MX_BITFIELD, MX_CAS, MX_CAS2,
       MX_MOVES, MX_MULL_DIVL, MX_MOVEP, MX_CHK2_CMP2, MX_PACK_UNPK, MX_BCC_L, MX_TAS, MX_SR_MOVES, MX_RESET, MX_N };
static const char *const mix_name[MX_N] = {"instructions", "fetched from ROM (pc 0x408xxxxx / 0x400xxxxx)", "user mode",
  "line A (A-traps)", "FPU (cpid 1 general/branch/move)", "FSAVE / FRESTORE", "MOVE16", "CINV / CPUSH", "PFLUSH", "PTEST",
  "other line F", "MOVEC", "RTE", "STOP", "TRAP #n", "MOVEM", "bit field", "CAS", "CAS2", "MOVES", "MULx.L / DIVx.L",
  "MOVEP", "CHK2 / CMP2", "PACK / UNPK", "Bcc/BRA/BSR .L", "TAS", "MOVE to/from SR / CCR", "RESET"};
static uint64_t mix_n[MX_N];
static uint64_t atrap_n[0x1000];
static void mix_count(uint32_t pc, uint16_t op, bool user) {
  mix_n[MX_ALL]++;
  if ((pc & 0xfff00000) == 0x40800000 || (pc & 0xfff00000) == 0x40000000) mix_n[MX_ROM]++;
  if (user) mix_n[MX_USER]++;
  int k = -1;
  switch (op >> 12) {
    case 0xa: k = MX_LINEA; atrap_n[op & 0xfff]++; break;
    case 0xf:
      if ((op & 0xff80) == 0xf300) k = MX_FSAVE_FRESTORE;
      else if ((op & 0xfe00) == 0xf200) k = MX_LINEF_FPU;
      else if ((op & 0xffc0) == 0xf600) k = MX_MOVE16;
      else if ((op & 0xff00) == 0xf400) k = MX_CINV_CPUSH;
      else if ((op & 0xffe0) == 0xf500) k = MX_PFLUSH;
      else if ((op & 0xffd8) == 0xf548) k = MX_PTEST;
      else k = MX_LINEF_OTHER;
      break;
    case 0x4:
      if (op == 0x4e7a || op == 0x4e7b) k = MX_MOVEC;
      else if (op == 0x4e73) k = MX_RTE;
      else if (op == 0x4e72) k = MX_STOP;
      else if (op == 0x4e70) k = MX_RESET;
      else if ((op & 0xfff0) == 0x4e40) k = MX_TRAP;
      else if ((op & 0xfb80) == 0x4880 && (op & 0x38) != 0) k = MX_MOVEM;
      else if ((op & 0xff80) == 0x4c00) k = MX_MULL_DIVL;
      else if ((op & 0xffc0) == 0x4ac0 && op != 0x4afc) k = MX_TAS;
      else if ((op & 0xffc0) == 0x40c0 || (op & 0xffc0) == 0x46c0 || (op & 0xffc0) == 0x44c0 || (op & 0xffc0) == 0x42c0) k = MX_SR_MOVES;
      break;
    case 0xe: if ((op & 0xf8c0) == 0xe8c0) k = MX_BITFIELD; break;
    case 0x0:
      if (op == 0x0cfc || op == 0x0efc) k = MX_CAS2;
      else if ((op & 0xf9c0) == 0x08c0 && (op & 0x0600)) k = MX_CAS;
      else if ((op & 0xff00) == 0x0e00) k = MX_MOVES;
      else if ((op & 0xf138) == 0x0108) k = MX_MOVEP;
      else if ((op & 0xf9c0) == 0x00c0) k = MX_CHK2_CMP2;
      break;
    case 0x8: if ((op & 0xf1f0) == 0x8140 || (op & 0xf1f0) == 0x8180) k = MX_PACK_UNPK; break;
    case 0x6: if ((op & 0xff) == 0xff) k = MX_BCC_L; break;
  }
  if (k >= 0) mix_n[k]++;
}
void mix_report(FILE *f) {
  if (!mix_on) return;
  fprintf(f, "instruction mix (Q8_MIX):\n");
  for (int k = 0; k < MX_N; k++)
    fprintf(f, "  %-48s %14llu  %9.4f%%\n", mix_name[k], (unsigned long long)mix_n[k],
            100.0 * (double)mix_n[k] / (double)(mix_n[MX_ALL] ? mix_n[MX_ALL] : 1));
  std::vector<std::pair<uint64_t, int>> t;
  for (int i = 0; i < 0x1000; i++) if (atrap_n[i]) t.push_back({atrap_n[i], i});
  std::sort(t.rbegin(), t.rend());
  fprintf(f, "  distinct A-traps %zu; top:", t.size());
  for (size_t i = 0; i < t.size() && i < 16; i++) fprintf(f, " A%03x:%llu", t[i].second, (unsigned long long)t[i].first);
  fprintf(f, "\n");
}

void state_t::step() {
  if (halted || service_interrupt() || stopped) return;
  exec_one();
}

bool state_t::service_interrupt() {
  cur_ipc = 0;                          /* Q8_LDSTATS: frame pushes are not an instruction's */
  if (trace_pend && !halted) {          /* before any interrupt, and out of a STOP */
    trace_pend = false;
    try {
      take_insn_exc(*this, insn_exc{VEC_TRACE, pc, 2, trace_ipc});
    } catch (access_fault &) {
      halted = true;
    }
    return true;
  }
  int lvl = bus->irq_level();
  bool nmi = lvl == 7 && last_ipl != 7;
  last_ipl = lvl;
  if (lvl > (int)((sr >> 8) & 7) || nmi) {
    try {
      take_interrupt(*this, lvl);
    } catch (access_fault &) {
      halted = true;
    }
    return true;
  }
  return false;
}

/* The instructions trace on change of flow (T0) takes though they do not
 * jump: those that synchronize the 68040's pipeline (as Previous's list) --
 * SR writes, MOVE An,USP, NOP, MOVEC Rn,Rc, CAS, CAS2, MOVES, CINV / CPUSH,
 * PFLUSH, PTEST.  Not STOP. */
static bool t0_sync(uint16_t op) {
  if ((op & 0xffc0) == 0x46c0 || op == 0x007c || op == 0x027c || op == 0x0a7c) return true;
  if ((op & 0xfff8) == 0x4e60 || op == 0x4e71 || op == 0x4e7b) return true;
  if ((op & 0xf9c0) == 0x08c0 && (op & 0x0600)) return true;       /* CAS, CAS2 */
  if ((op & 0xff00) == 0x0e00 && (op & 0xc0) != 0xc0) return true; /* MOVES */
  return (op & 0xff00) == 0xf400 || (op & 0xffe0) == 0xf500 || (op & 0xffd8) == 0xf548;
}

void state_t::exec_one() {
  /* access faults restart the instruction: save the registers it may change
   * (the integer and control registers d..srp, and the FPU's fp..fpu_null
   * for line F) and put them back on a fault */
  char *ib = reinterpret_cast<char *>(d), *fb = reinterpret_cast<char *>(fp);
  const size_t isz = reinterpret_cast<char *>(&srp + 1) - ib, fsz = reinterpret_cast<char *>(&fpu_null + 1) - fb;
  char isnap[160], fsnap[192];
  static_assert(sizeof isnap >= 4 * 30, "snapshot size");
  bool fsaved = false;
  if (isz > sizeof isnap || fsz > sizeof fsnap) abort();
  memcpy(isnap, ib, isz);
  ctx_t c(*this);
  c.ipc = pc;
  c.pc = pc;
  cur_ipc = pc;
  cur_nacc = 0;
  const uint16_t tsr = sr;       /* the trace bits when the instruction starts */
  try {
    c.op = fetch16(c);
    if (mix_on) mix_count(c.ipc, c.op, !(sr & SR_S));
    if ((c.op >> 12) == 0xf) { memcpy(fsnap, fb, fsz); fsaved = true; }
    if (trace) fprintf(trace, "%08x: %04x  %s\n", c.ipc, c.op, disasm(c.ipc).c_str());
    exec_insn(c);
    icnt++;
    /* (not after an instruction that took an exception, TRAP and CHK
     * included: the 68040, unlike the 68020 and 68030) */
    if ((tsr & SR_T1) || ((tsr & SR_T0) && (c.flow || t0_sync(c.op)))) {
      trace_pend = true;
      trace_ipc = c.ipc;
    }
  } catch (access_fault &f) {
    memcpy(ib, isnap, isz);
    if (fsaved) memcpy(fb, fsnap, fsz);
    try {
      take_access_fault(*this, f, c.ipc);
    } catch (access_fault &) {
      halted = true;
      fprintf(stderr, "double fault at %08x (fault address %08x)\n", c.ipc, f.addr);
    }
  } catch (address_error &e) {
    memcpy(ib, isnap, isz);
    if (fsaved) memcpy(fb, fsnap, fsz);
    icnt++;
    try {
      take_insn_exc(*this, insn_exc{VEC_ADDRESS, c.ipc, 2, e.target & ~1u});
    } catch (access_fault &) {
      halted = true;
    }
  } catch (insn_exc &e) {
    /* the instruction's register effects before the exception are kept only
     * where the 68040 keeps them (TRAP/CHK/zero-divide set them up already);
     * an FP instruction that raises one as itself leaves the FPU as it was */
    if (fsaved && e.pc == c.ipc) memcpy(fb, fsnap, fsz);
    icnt++;
    try {
      take_insn_exc(*this, e);
    } catch (access_fault &) {
      halted = true;
      fprintf(stderr, "double fault taking vector %d at %08x\n", e.vec, c.ipc);
    }
  }
}

void state_t::dump(FILE *f) {
  for (int i = 0; i < 8; i++) fprintf(f, "d%d %08x%s", i, d[i], i == 3 || i == 7 ? "\n" : "  ");
  for (int i = 0; i < 8; i++) fprintf(f, "a%d %08x%s", i, a[i], i == 3 || i == 7 ? "\n" : "  ");
  fprintf(f, "pc %08x  sr %04x  usp %08x  isp %08x  msp %08x  vbr %08x\n", pc, sr, usp, isp, msp, vbr);
  fprintf(f, "tc %04x  urp %08x  srp %08x  dtt0 %08x  dtt1 %08x  itt0 %08x  itt1 %08x\n",
          tc, urp, srp, dtt0, dtt1, itt0, itt1);
}
