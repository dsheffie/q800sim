#ifndef __CPU_HH__
#define __CPU_HH__
#include <cstdint>
#include <cstdio>
#include <map>
#include <unordered_map>
#include <string>

/* Motorola 68040 golden ISS: a plain interpreter, written for clarity (it is
 * the reference the uisa engine and the RTL are checked against), not speed.
 *
 * Every instruction is decoded from its opword each time it runs. Address
 * translation goes through a TLB that behaves like the 68040's ATC (flushed by
 * PFLUSH and by writes to TC, URP, SRP and the TT registers; a write re-walks
 * the tables unless the page's M bit is already set). An access
 * fault on a read restarts the instruction, so register changes are made on a
 * copy of the architectural state and committed only when the instruction
 * completes; a fault on a write follows the 68040's posted-write model (the
 * instruction completes and the write is reported in WB3 of the format 7
 * frame). */

/* physical bus: RAM, ROM and devices (the machine). A false return is a bus
 * error. */
class bus_t {
public:
  virtual ~bus_t() {}
  virtual bool read(uint32_t pa, int size, uint32_t &v) = 0;
  virtual bool write(uint32_t pa, int size, uint32_t v) = 0;
  /* highest pending interrupt level (0 = none) and its vector at acknowledge
   * (-1 = autovector) */
  virtual int irq_level() = 0;
  virtual int irq_ack(int level) { (void)level; return -1; }
  /* the RESET instruction */
  virtual void reset_devices() {}
  /* host memory behind a 4 KiB physical page that is plain RAM (cached in
   * the TLB so hits skip the bus), or nullptr */
  virtual uint8_t *host_page(uint32_t pa) { (void)pa; return nullptr; }
  /* a used/modified-bit update by the table walk (a checker's replay bus
   * keeps these apart from the instruction's own stores) */
  virtual bool walk_write(uint32_t pa, int size, uint32_t v) { return write(pa, size, v); }
};

/* exception vectors */
enum {
  VEC_RESET_SP = 0, VEC_RESET_PC = 1, VEC_ACCESS = 2, VEC_ADDRESS = 3, VEC_ILLEGAL = 4,
  VEC_ZERO_DIV = 5, VEC_CHK = 6, VEC_TRAPV = 7, VEC_PRIV = 8, VEC_TRACE = 9,
  VEC_LINE_A = 10, VEC_LINE_F = 11, VEC_FORMAT = 14, VEC_UNINIT = 15, VEC_SPURIOUS = 24,
  VEC_AUTO = 24, VEC_TRAP0 = 32, VEC_FP_BSUN = 48, VEC_FP_INEX = 49, VEC_FP_DZ = 50,
  VEC_FP_UNFL = 51, VEC_FP_OPERR = 52, VEC_FP_OVFL = 53, VEC_FP_SNAN = 54,
  VEC_FP_UNIMP = 55
};

/* SR bits */
enum : uint16_t {
  SR_C = 0x0001, SR_V = 0x0002, SR_Z = 0x0004, SR_N = 0x0008, SR_X = 0x0010,
  SR_I = 0x0700, SR_M = 0x1000, SR_S = 0x2000, SR_T0 = 0x4000, SR_T1 = 0x8000
};

/* 80-bit extended value of an FP register */
struct fpx_t {
  uint16_t se = 0;     /* sign and 15-bit exponent */
  uint64_t m = 0;      /* explicit-integer-bit mantissa */
};

class state_t {
public:
  /* architectural state */
  uint32_t d[8] = {0};
  uint32_t a[8] = {0};         /* a[7] is the active stack pointer */
  uint32_t usp = 0, isp = 0, msp = 0;   /* the inactive stack pointers */
  uint32_t pc = 0;
  uint16_t sr = SR_S | SR_I;   /* CCR included */
  uint32_t vbr = 0, sfc = 0, dfc = 0, cacr = 0;
  /* MMU */
  uint32_t tc = 0, itt0 = 0, itt1 = 0, dtt0 = 0, dtt1 = 0, mmusr = 0, urp = 0, srp = 0;
  /* FPU */
  fpx_t fp[8];
  uint32_t fpcr = 0, fpsr = 0, fpiar = 0;
  /* what the next FSAVE reports after an unimplemented operation or data type:
   * FPP_* and the command word, the source operand (extended or packed) and the
   * destination register's value. The next FP instruction clears fp_pend */
  uint32_t fp_pend = 0, fp_cmd = 0, fp_opnd[3] = {0}, fp_dst[3] = {0};
  bool fpu_null = true;        /* FSAVE produces a null frame until the FPU is used */

  bool stopped = false;        /* STOP: waiting for an interrupt */
  bool halted = false;         /* double fault */
  bool trace_pend = false;     /* the last instruction was traced: vector 9 is the next step */
  uint32_t trace_ipc = 0;      /* that instruction's address */
  uint64_t icnt = 0;           /* instructions executed */
  int last_ipl = 0;            /* the interrupt level last seen (level 7 is edge-triggered) */

  template <class A> void ckpt(A &x) {
    x.io(d); x.io(a); x.io(usp); x.io(isp); x.io(msp); x.io(pc); x.io(sr);
    x.io(vbr); x.io(sfc); x.io(dfc); x.io(cacr);
    x.io(tc); x.io(itt0); x.io(itt1); x.io(dtt0); x.io(dtt1); x.io(mmusr); x.io(urp); x.io(srp);
    x.io(fp); x.io(fpcr); x.io(fpsr); x.io(fpiar); x.io(fpu_null);
    x.io(stopped); x.io(halted); x.io(icnt); x.io(last_ipl);
  }

  /* TLB: direct-mapped, 4 KiB pages, tagged with the function code; not
   * architectural state (never checkpointed or restored by a fault) */
  struct tlb_e { uint32_t tag = 0; bool wok = false; uint8_t cm = 0; uint32_t pa = 0; uint8_t *host = nullptr; };
  /* data loads by cache mode (cpu_int.hh CM_*; 5 = data cache disabled in CACR)
   * and target (0 RAM, 1 device/other bus); device loads by physical page.
   * Statistics only (Q8_LDSTATS), not architectural. */
  struct ld_stats_t { uint64_t n[6][2] = {}; std::map<uint32_t, uint64_t> dev_pages; } ld_stats;
  /* Q8_LDSTATS: can the instruction's PC predict that a data access is
   * uncached?  Keys: [0] the PC alone, [1] the PC, load/store and the access's
   * index within the instruction.  Per key, the last outcome and whether it was
   * ever uncached.  pred[key][predictor][truth][predicted]; cold = first sight. */
  bool ldstats = false;
  uint32_t cur_ipc = 0, cur_nacc = 0;
  struct uc_pred_t {
    std::unordered_map<uint64_t, uint8_t> tab[2];
    uint64_t pred[2][2][2][2] = {}, cold[2][2] = {};
    std::unordered_map<uint32_t, uint64_t> mixed_uc, mixed_c;   /* by PC */
  } ucp;
  static constexpr int TLB_N = 1024;
  tlb_e tlb[TLB_N];
  uint64_t tlb_gen = 0;        /* counts flushes */
  void tlb_flush() { for (tlb_e &e : tlb) e.tag = 0; tlb_gen++; }

  bus_t *bus = nullptr;
  FILE *trace = nullptr;       /* per-instruction trace (--trace) */
  FILE *exc_log = nullptr;     /* one line per exception taken (--exc-log) */

  void reset();                /* load SSP and PC from vectors 0 and 1 */
  /* execute one instruction (or take a pending interrupt / trace exception) */
  void step();
  /* the parts of step(): take a pending interrupt (true if one was taken or
   * the CPU halted trying), and run one instruction on the interpreter */
  bool service_interrupt();
  void exec_one();
  std::string disasm(uint32_t addr, int *len = nullptr);
  void dump(FILE *f);
};

#endif
