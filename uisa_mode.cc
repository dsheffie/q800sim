/* --engine uisa: the uisa engine as the CPU, checked against the interpreter
 * (see uisa_mode.hh) */
#include "uisa_mode.hh"

#ifndef HAVE_UISA
uisa_mode_t *uisa_mode_t::create(state_t &, bool) { return nullptr; }
#else

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "cpu_int.hh"
#include "uisa_engine.h"
#include "uisa_machine.h"

using namespace uisa_model;

namespace {

/* physical addresses whose reads may have side effects (devices) */
bool is_io(uint32_t pa) { return pa >= 0x50000000u && pa < 0xf9000000u; }

struct acc_t { uint32_t pa; int size; uint32_t v; };

uint8_t byte_of(const acc_t &a, uint32_t pa) { return (uint8_t)(a.v >> (8 * (a.size - 1 - (pa - a.pa)))); }

/* The CPU's bus while checking: the machine, with device reads recorded so
 * the checker can replay them. */
struct log_bus_t : bus_t {
  bus_t *real = nullptr;
  bool on = false;
  std::vector<acc_t> reads;
  bool read(uint32_t pa, int size, uint32_t &v) override {
    bool ok = real->read(pa, size, v);
    if (on && ok && is_io(pa)) reads.push_back({pa, size, v});
    return ok;
  }
  bool write(uint32_t pa, int size, uint32_t v) override { return real->write(pa, size, v); }
  bool walk_write(uint32_t pa, int size, uint32_t v) override { return real->walk_write(pa, size, v); }
  int irq_level() override { return real->irq_level(); }
  int irq_ack(int level) override { return real->irq_ack(level); }
  void reset_devices() override { real->reset_devices(); }
  uint8_t *host_page(uint32_t pa) override { return real->host_page(pa); }
};

/* The checker's bus: memory as it was before the instruction (the engine's
 * stores are not performed yet), device reads from the engine's log, writes
 * captured, table-walk bit updates dropped (the engine's walks made them). */
struct replay_bus_t : bus_t {
  bus_t *real = nullptr;
  const std::vector<acc_t> *io = nullptr;
  size_t next = 0;
  std::vector<acc_t> writes;
  bool missing = false;
  uint32_t missing_pa = 0;
  bool read(uint32_t pa, int size, uint32_t &v) override {
    if (is_io(pa)) {
      for (size_t i = next; i < io->size(); i++)
        if ((*io)[i].pa == pa && (*io)[i].size == size) { v = (*io)[i].v; next = i + 1; return true; }
      if (!missing) missing_pa = pa;
      missing = true;
      v = 0;
      return true;
    }
    if (!real->read(pa, size, v)) return false;
    for (const acc_t &w : writes)                  /* this instruction's own writes */
      for (int i = 0; i < size; i++)
        if (pa + (uint32_t)i - w.pa < (uint32_t)w.size) {
          int sh = 8 * (size - 1 - i);
          v = (v & ~(0xffu << sh)) | ((uint32_t)byte_of(w, pa + i) << sh);
        }
    return true;
  }
  bool write(uint32_t pa, int size, uint32_t v) override { writes.push_back({pa, size, v}); return true; }
  bool walk_write(uint32_t, int, uint32_t) override { return true; }
  int irq_level() override { return 0; }
};

/* the engine's view of the machine: the CPU's MMU and bus */
struct host_t : EngineHost {
  state_t &s;
  explicit host_t(state_t &s_) : s(s_) {}
  bool read(int fc, uint32_t va, int n, uint32_t &v) override {
    try {
      v = mem_read(s, va, n, fc);
      return true;
    } catch (access_fault &) {
      return false;
    }
  }
  uint32_t probe(int fc, uint32_t va, bool write) override {
    uint32_t pa, mmusr = 0;
    mmu_translate(s, va, write, fc, pa, true, &mmusr);
    return mmusr;
  }
  void mmu_flush() override { s.tlb_flush(); }
};

void to_uisa(const state_t &s, uisa_m68k_state &u) {
  for (int i = 0; i < 8; i++) { u.r[i] = s.d[i]; u.r[8 + i] = s.a[i]; }
  u.pc = s.pc;
  u.sr = s.sr;
  const uint32_t ctl[UISA_CTL_NUM] = {s.vbr, s.sfc, s.dfc, s.cacr, s.tc, s.itt0, s.itt1, s.dtt0, s.dtt1,
                                      s.mmusr, s.urp, s.srp, s.usp, s.isp, s.msp};
  memcpy(u.ctl, ctl, sizeof ctl);
}

void from_uisa(const uisa_m68k_state &u, state_t &s) {
  for (int i = 0; i < 8; i++) { s.d[i] = u.r[i]; s.a[i] = u.r[8 + i]; }
  s.pc = u.pc;
  s.sr = u.sr;
  uint32_t *ctl[UISA_CTL_NUM] = {&s.vbr, &s.sfc, &s.dfc, &s.cacr, &s.tc, &s.itt0, &s.itt1, &s.dtt0, &s.dtt1,
                                 &s.mmusr, &s.urp, &s.srp, &s.usp, &s.isp, &s.msp};
  for (int i = 0; i < UISA_CTL_NUM; i++) *ctl[i] = u.ctl[i];
}

/* the architectural state an instruction can change (as in state_t::step) */
void copy_arch(state_t &dst, const state_t &src) {
  const char *ib = reinterpret_cast<const char *>(src.d), *fb = reinterpret_cast<const char *>(src.fp);
  size_t isz = reinterpret_cast<const char *>(&src.srp + 1) - ib;
  size_t fsz = reinterpret_cast<const char *>(&src.fpu_null + 1) - fb;
  memcpy(dst.d, ib, isz);
  memcpy(reinterpret_cast<char *>(dst.fp), fb, fsz);
  dst.stopped = src.stopped;
  dst.halted = src.halted;
  dst.icnt = src.icnt;
  dst.last_ipl = src.last_ipl;
}

const char *const CTL_NAMES[UISA_CTL_NUM] = {"vbr", "sfc", "dfc", "cacr", "tc", "itt0", "itt1", "dtt0", "dtt1",
                                             "mmusr", "urp", "srp", "usp", "isp", "msp"};

/* what the engine leaves to the interpreter, by the opword */
enum { P_ENGINE, P_FPU, P_STOP_RESET, P_TRACE, P_NUM };
const char *const P_NAMES[P_NUM] = {"engine", "fpu", "stop/reset", "trace"};
int policy(uint16_t op, uint16_t sr) {
  if (sr & (SR_T0 | SR_T1)) return P_TRACE;
  if ((op & 0xfe00) == 0xf200) return P_FPU;            /* coprocessor 1: FPU, FSAVE, FRESTORE */
  if (op == 0x4e70 || op == 0x4e72) return P_STOP_RESET;
  return P_ENGINE;
}

struct per_op_t { uint64_t n = 0; std::string why; };

class uisa_mode_impl : public uisa_mode_t {
public:
  uisa_mode_impl(state_t &cpu, bool check) : s(cpu), host(cpu), check(check) {
    if (const char *e = getenv("Q8_UISA_INJECT")) inject = strtoull(e, nullptr, 0);
    if (check) {
      lbus.real = s.bus;
      s.bus = &lbus;
      rbus.real = lbus.real;
      rbus.io = &lbus.reads;
      ref.bus = &rbus;
    }
  }
  ~uisa_mode_impl() override {
    if (check) s.bus = lbus.real;
  }

  void step() override {
    if (s.halted || s.service_interrupt() || s.stopped) return;
    uint32_t opw;
    int pfc = super(s) ? FC_SPROG : FC_UPROG;
    if (!host.read(pfc, s.pc, 2, opw)) { n_interp_fault++; s.exec_one(); return; }
    uint16_t op = (uint16_t)opw;
    int p = policy(op, s.sr);
    if (p != P_ENGINE) { n_policy[p]++; s.exec_one(); return; }
    uisa_m68k_state u;
    to_uisa(s, u);
    if (check) { lbus.reads.clear(); lbus.on = true; }
    int st = engine_step(op, u, host, res);
    if (check) lbus.on = false;
    if (st == E_FAULT) {
      n_fault++;
      if (res.pnr_violation) pnr(op, res.pnr_mpc, res.pnr_fault_mpc, "load");
      s.exec_one();
      return;
    }
    if (st == E_FALLBACK) {
      n_fallback++;
      per_op_t &f = fallback[op];
      if (!f.n++) f.why = std::string(R_NAMES[res.fail]) + (res.why.empty() ? "" : ": " + res.why);
      s.exec_one();
      return;
    }
    for (const EngineStore &w : res.stores)
      if (!writable(w)) {
        n_store_fault++;
        if (res.store_after_pnr(w)) pnr(op, res.pnr_mpc, 0, "store");
        s.exec_one();
        return;
      }
    n_kind[res.kind]++;
    uops += res.uops;
    uops_kind[res.kind] += res.uops;
    len_hist[res.kind][std::min(res.ilen, 24u)]++;
    if (res.full_ext) n_full_ext++;
    if (res.raised) n_exc++;
    if (inject && n_checked + 1 == inject) {    /* checker self-test: corrupt one result */
      u.r[0] ^= 0x10000;
      if (!res.stores.empty()) res.stores[0].value ^= 1;
    }
    if (check && !check_insn(op, u)) return;
    commit(u);
  }

  void report(FILE *f) override {
    uint64_t eng = 0;
    for (int k = 0; k < K_NUM; k++) eng += n_kind[k];
    uint64_t pol = 0;
    for (int p = 1; p < P_NUM; p++) pol += n_policy[p];
    uint64_t total = eng + pol + n_fallback + n_fault + n_store_fault + n_interp_fault;
    fprintf(f, "uisa engine: %llu instructions; %.2f%% on uisa (pla %llu, sequencer %llu, millicode %llu; %.2f uops each)\n",
            (unsigned long long)total, total ? 100.0 * eng / total : 0.0, (unsigned long long)n_kind[K_PLA],
            (unsigned long long)n_kind[K_SEQUENCER], (unsigned long long)n_kind[K_MILLICODE],
            eng ? (double)uops / eng : 0.0);
    fprintf(f, "  uops per instruction:");
    for (int k : {K_PLA, K_SEQUENCER, K_MILLICODE})
      fprintf(f, " %s %.2f (%.1f%% of uops)", engine_kind_name(k), n_kind[k] ? (double)uops_kind[k] / n_kind[k] : 0.0,
              uops ? 100.0 * uops_kind[k] / uops : 0.0);
    fprintf(f, "\n");
    fprintf(f, "  on the interpreter: fallback %llu, fault %llu, store fault %llu, opword fault %llu",
            (unsigned long long)n_fallback, (unsigned long long)n_fault, (unsigned long long)n_store_fault,
            (unsigned long long)n_interp_fault);
    for (int p = 1; p < P_NUM; p++) fprintf(f, ", %s %llu", P_NAMES[p], (unsigned long long)n_policy[p]);
    fprintf(f, "\n  exceptions taken in millicode: %llu\n", (unsigned long long)n_exc);
    if (check)
      fprintf(f, "  checked against the interpreter: %llu, mismatches %llu\n", (unsigned long long)n_checked,
              (unsigned long long)n_mismatch);
    report_lengths(f, eng);
    fprintf(f, "  point-of-no-return violations (a fault after a millicode routine's first guest-visible write): %llu\n",
            (unsigned long long)n_pnr);
    print_top(f, "fallbacks", fallback);
    print_top(f, "point-of-no-return violations", pnr_ops);
    if (check) print_top(f, "mismatches", mismatch);
  }

private:
  state_t &s;
  host_t host;
  bool check;
  EngineResult res;
  log_bus_t lbus;
  replay_bus_t rbus;
  state_t ref;                    /* the interpreter, for checking */
  uint64_t ref_gen = ~0ull;
  uint64_t inject = 0;            /* Q8_UISA_INJECT: the checked instruction to corrupt */
  uint64_t n_kind[K_NUM] = {}, n_policy[P_NUM] = {}, uops = 0, n_exc = 0;
  uint64_t uops_kind[K_NUM] = {};  /* PLA uops (and trap millicode), sequencer uops, millicode words */
  uint64_t len_hist[K_NUM][25] = {}, n_full_ext = 0;   /* instruction length in bytes, by flow kind */
  uint64_t n_fallback = 0, n_fault = 0, n_store_fault = 0, n_interp_fault = 0;
  uint64_t n_checked = 0, n_mismatch = 0, n_pnr = 0;
  std::map<uint16_t, per_op_t> pnr_ops;

  /* a fault after the routine's point of no return: the 68k instruction
   * could not be restarted on hardware (here the interpreter reruns it) */
  void pnr(uint16_t op, uint32_t commit_mpc, uint32_t fault_mpc, const char *what) {
    n_pnr++;
    per_op_t &p = pnr_ops[op];
    char b[128];
    if (fault_mpc) snprintf(b, sizeof b, "%s fault at millicode %05x after a guest write at %05x", what, fault_mpc, commit_mpc);
    else snprintf(b, sizeof b, "%s fault after a guest write at millicode %05x", what, commit_mpc);
    if (!p.n++) p.why = b;
    if (n_pnr <= 20)
      fprintf(stderr, "uisa point of no return: insn %llu pc %08x op %04x [%s]: %s\n", (unsigned long long)s.icnt,
              s.pc, op, s.disasm(s.pc).c_str(), b);
  }
  std::map<uint16_t, per_op_t> fallback, mismatch;

  void report_lengths(FILE *f, uint64_t eng) {
    if (!eng) return;
    fprintf(f, "  instruction length (uisa instructions, extension words included):\n");
    fprintf(f, "    bytes %12s %7s %7s %12s %12s %12s\n", "count", "%", "cum %", "pla", "sequencer", "millicode");
    uint64_t cum = 0, bytes = 0, within[25] = {};
    for (unsigned n = 0; n < 25; n++) {
      uint64_t c = len_hist[K_PLA][n] + len_hist[K_SEQUENCER][n] + len_hist[K_MILLICODE][n];
      cum += c;
      bytes += c * n;
      within[n] = cum;
      if (!c) continue;
      fprintf(f, "    %5u %12llu %6.2f%% %6.2f%% %12llu %12llu %12llu\n", n, (unsigned long long)c, 100.0 * c / eng,
              100.0 * cum / eng, (unsigned long long)len_hist[K_PLA][n], (unsigned long long)len_hist[K_SEQUENCER][n],
              (unsigned long long)len_hist[K_MILLICODE][n]);
    }
    fprintf(f, "    mean %.2f bytes; within a 4/6/8/10-byte window: %.2f%% / %.2f%% / %.2f%% / %.2f%%\n",
            (double)bytes / eng, 100.0 * within[4] / eng, 100.0 * within[6] / eng, 100.0 * within[8] / eng,
            100.0 * within[10] / eng);
    fprintf(f, "    lengthened by a full-format index extension word: %llu (%.4f%%)\n", (unsigned long long)n_full_ext,
            100.0 * n_full_ext / eng);
  }

  static void print_top(FILE *f, const char *what, const std::map<uint16_t, per_op_t> &m) {
    if (m.empty()) return;
    std::vector<std::pair<uint64_t, uint16_t>> v;
    for (auto &kv : m) v.push_back({kv.second.n, kv.first});
    std::sort(v.rbegin(), v.rend());
    fprintf(f, "  top %s by opword:\n", what);
    for (size_t i = 0; i < v.size() && i < 15; i++)
      fprintf(f, "    %04x %10llu  %s\n", v[i].second, (unsigned long long)v[i].first, m.at(v[i].second).why.c_str());
  }

  /* a store's pages translate for writing (without touching the tables) */
  bool writable(const EngineStore &w) {
    uint32_t pa;
    if (!mmu_translate(s, w.addr, true, w.fc, pa, true, nullptr)) return false;
    uint32_t last = w.addr + w.size - 1;
    if ((last ^ w.addr) & ~0xfffu) return mmu_translate(s, last, true, w.fc, pa, true, nullptr);
    return true;
  }

  void commit(const uisa_m68k_state &u) {
    for (const EngineStore &w : res.stores) {
      try {
        mem_write(s, w.addr, w.size, w.value, w.fc);
      } catch (access_fault &) {
        n_store_fault++;                         /* a bus error on a device write */
      }
    }
    bool mmu = u.ctl[UISA_CTL_TC] != s.tc || u.ctl[UISA_CTL_URP] != s.urp || u.ctl[UISA_CTL_SRP] != s.srp ||
               u.ctl[UISA_CTL_ITT0] != s.itt0 || u.ctl[UISA_CTL_ITT1] != s.itt1 ||
               u.ctl[UISA_CTL_DTT0] != s.dtt0 || u.ctl[UISA_CTL_DTT1] != s.dtt1;
    from_uisa(u, s);
    if (mmu) s.tlb_flush();
    s.icnt++;
  }

  /* Run the instruction on the interpreter over the replay bus and compare.
   * On a mismatch, commit the interpreter's result and return false. */
  bool check_insn(uint16_t op, const uisa_m68k_state &u) {
    n_checked++;
    copy_arch(ref, s);
    if (ref_gen != s.tlb_gen) { ref.tlb_flush(); ref_gen = s.tlb_gen; }
    rbus.next = 0;
    rbus.writes.clear();
    rbus.missing = false;
    ref.exec_one();
    uisa_m68k_state r;
    to_uisa(ref, r);

    std::string diff;
    char b[160];
    for (int i = 0; i < 16; i++)
      if (u.r[i] != r.r[i]) {
        snprintf(b, sizeof b, " %c%d uisa %08x interp %08x;", i < 8 ? 'd' : 'a', i & 7, u.r[i], r.r[i]);
        diff += b;
      }
    if (u.pc != r.pc) { snprintf(b, sizeof b, " pc uisa %08x interp %08x;", u.pc, r.pc); diff += b; }
    if (u.sr != r.sr) { snprintf(b, sizeof b, " sr uisa %04x interp %04x;", u.sr, r.sr); diff += b; }
    for (int i = 0; i < UISA_CTL_NUM; i++)
      if (i != active_stack(r.sr) && u.ctl[i] != r.ctl[i]) {
        snprintf(b, sizeof b, " %s uisa %08x interp %08x;", CTL_NAMES[i], u.ctl[i], r.ctl[i]);
        diff += b;
      }
    std::map<uint32_t, uint8_t> eb, rb;
    for (const EngineStore &w : res.stores)
      for (int i = 0; i < w.size; i++) {
        uint32_t pa;
        mmu_translate(s, w.addr + i, true, w.fc, pa, true, nullptr);
        eb[pa] = (uint8_t)(w.value >> (8 * (w.size - 1 - i)));
      }
    for (const acc_t &w : rbus.writes)
      for (int i = 0; i < w.size; i++) rb[w.pa + i] = byte_of(w, w.pa + i);
    if (eb != rb) {
      snprintf(b, sizeof b, " stores: uisa %zu bytes, interp %zu bytes", eb.size(), rb.size());
      diff += b;
      auto ei = eb.begin(), ri = rb.begin();
      while (ei != eb.end() && ri != rb.end() && *ei == *ri) { ++ei; ++ri; }
      if (ei != eb.end() && ri != rb.end())
        snprintf(b, sizeof b, " (first difference: uisa @%08x=%02x, interp @%08x=%02x);", ei->first, ei->second, ri->first, ri->second);
      else if (ei != eb.end()) snprintf(b, sizeof b, " (uisa only @%08x=%02x);", ei->first, ei->second);
      else snprintf(b, sizeof b, " (interp only @%08x=%02x);", ri->first, ri->second);
      diff += b;
    }
    if (rbus.missing) { snprintf(b, sizeof b, " interp read device @%08x that uisa did not;", rbus.missing_pa); diff += b; }
    if (ref.halted) diff += " interp halted;";
    if (diff.empty()) return true;

    n_mismatch++;
    per_op_t &m = mismatch[op];
    if (!m.n++) m.why = diff.substr(1, 120);
    if ((int)n_mismatch <= max_reports) {
      uint16_t presr = s.sr;
      fprintf(stderr, "uisa mismatch #%llu at insn %llu pc %08x op %04x [%s] sr %04x %s%s:%s\n",
              (unsigned long long)n_mismatch, (unsigned long long)s.icnt, s.pc, op, s.disasm(s.pc).c_str(), presr,
              engine_kind_name(res.kind), res.raised ? " (exception)" : "", diff.c_str());
    }
    /* keep the run on the interpreter's result */
    for (const acc_t &w : rbus.writes) lbus.real->write(w.pa, w.size, w.v);
    copy_arch(s, ref);
    s.tlb_flush();
    if (stop_on_mismatch) stopped_on_mismatch = true;
    return false;
  }
};

}  // namespace

uisa_mode_t *uisa_mode_t::create(state_t &cpu, bool check) { return new uisa_mode_impl(cpu, check); }

#endif
