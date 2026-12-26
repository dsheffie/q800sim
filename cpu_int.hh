#ifndef __CPU_INT_HH__
#define __CPU_INT_HH__
/* internals shared by cpu.cc (memory, MMU, exceptions, the step loop),
 * ops.cc (the integer instructions) and fpu.cc */
#include "cpu.hh"

/* an access fault (bus error or MMU fault): the instruction is abandoned and
 * restarted after the handler returns, so register state goes back to the
 * snapshot taken at the start of the instruction */
struct access_fault {
  uint32_t addr;       /* the faulting address */
  uint16_t ssw;        /* 68040 special status word */
};

/* an exception raised by an instruction (illegal, privilege, TRAP, ...).
 * fmt 0: SR, PC, vector; fmt 2: + addr (the instruction address for traps);
 * fmt 3: + ea (FP post-instruction); fmt 4: + ea and the instruction PC. */
struct address_error { uint32_t target; };
struct insn_exc {
  int vec;
  uint32_t pc;         /* the PC to stack */
  int fmt;
  uint32_t addr;
};

/* SSW bits (68040 access error frame) */
enum : uint16_t {
  SSW_CP = 0x8000, SSW_CU = 0x4000, SSW_CT = 0x2000, SSW_CM = 0x1000,
  SSW_MA = 0x0800, SSW_ATC = 0x0400, SSW_LK = 0x0200, SSW_RW = 0x0100,
  SSW_SIZE_L = 0x0000, SSW_SIZE_B = 0x0020, SSW_SIZE_W = 0x0040, SSW_SIZE_LINE = 0x0060,
  SSW_TT_MOVE16 = 0x0008,   /* TT (4:3) = 01: a MOVE16 access */
};

/* function codes */
enum { FC_UDATA = 1, FC_UPROG = 2, FC_SDATA = 5, FC_SPROG = 6, FC_CPU = 7 };

/* the instruction being executed */
struct ctx_t {
  state_t &s;
  uint32_t ipc;        /* address of the opword */
  uint16_t op;
  uint32_t pc;         /* next extension word / next instruction */
  bool flow = false;   /* the instruction changed the flow (T0 trace) */
  /* an odd target is an address error, whether or not a conditional branch
   * is taken (the 68040); nothing of the instruction is done */
  void check_target(uint32_t a) { if (a & 1) throw address_error{a}; }
  void jump(uint32_t a) { check_target(a); pc = a; flow = true; }
  ctx_t(state_t &s_) : s(s_) {}
};

static inline bool super(const state_t &s) { return s.sr & SR_S; }
static inline int dfc(const state_t &s) { return super(s) ? FC_SDATA : FC_UDATA; }

/* memory through the MMU; size 1, 2 or 4; any alignment */
uint32_t mem_read(state_t &s, uint32_t va, int size, int fc);
void mem_write(state_t &s, uint32_t va, int size, uint32_t v, int fc);
static inline uint32_t rd(state_t &s, uint32_t va, int size) { return mem_read(s, va, size, dfc(s)); }
static inline void wr(state_t &s, uint32_t va, int size, uint32_t v) { mem_write(s, va, size, v, dfc(s)); }
uint16_t fetch16(ctx_t &c);
uint32_t fetch32(ctx_t &c);

/* MMU */
/* *cm: the 68040 cache mode of the translation (CM: 0 cachable write-through,
 * 1 cachable copyback, 2 noncachable serialized, 3 noncachable), or CM_NOMMU
 * with translation off and no TTR match */
static constexpr uint8_t CM_NOMMU = 4;
bool mmu_translate(state_t &s, uint32_t va, bool write, int fc, uint32_t &pa, bool probe, uint32_t *mmusr, bool *wok = nullptr, uint8_t *cm = nullptr);

/* SR with the stack-pointer switch */
void set_sr(state_t &s, uint16_t v);
uint16_t ccr(const state_t &s);

/* instructions */
void exec_insn(ctx_t &c);
void exec_fpu(ctx_t &c);
void exec_fsave(ctx_t &c, uint32_t ea);
void exec_frestore(ctx_t &c, uint32_t ea);

/* effective addresses */
struct ea_t {
  int kind;            /* 0 Dn, 1 An, 2 memory, 3 immediate */
  int reg;
  uint32_t addr;
  uint32_t imm;
};
enum { EA_D = 0, EA_A = 1, EA_M = 2, EA_I = 3 };
/* decode the EA in mode/reg for an operand of `size` bytes; (An)+ and -(An)
 * update An here */
ea_t decode_ea(ctx_t &c, int mode, int reg, int size);
uint32_t ea_read(ctx_t &c, const ea_t &e, int size);
void ea_write(ctx_t &c, const ea_t &e, int size, uint32_t v);

[[noreturn]] void raise(ctx_t &c, int vec);          /* fmt 0, PC = the instruction */
[[noreturn]] void raise_trap(ctx_t &c, int vec);     /* fmt 2, PC = the next instruction */

static inline uint32_t sext(uint32_t v, int size) {
  return size == 1 ? (uint32_t)(int8_t)v : size == 2 ? (uint32_t)(int16_t)v : v;
}
static inline uint32_t szmask(int size) {
  return size == 1 ? 0xffu : size == 2 ? 0xffffu : 0xffffffffu;
}
static inline uint32_t msb(int size) { return 1u << (size * 8 - 1); }

#endif
