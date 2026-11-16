#ifndef __UISA_MODE_HH__
#define __UISA_MODE_HH__
#include <cstdio>
#include "cpu.hh"

/* --engine uisa: guest instructions run on the uisa engine (PLA micro-op
 * flows, the MOVEM sequencer and millicode, from ../uisa) against this
 * machine's MMU and bus, instead of on the interpreter.
 *
 * Interrupts, access faults, and instructions the engine cannot run yet (the
 * FPU, STOP, RESET, trace mode, millicode operations with no routine) go to
 * the interpreter.
 *
 * With checking on, every instruction the engine runs is also run on the
 * interpreter (the raw execution model) before anything is committed, on a
 * replay bus: RAM reads see memory as it was before the instruction, device
 * reads are served from the engine's own device reads (so no device sees an
 * access twice), and writes are captured. Registers, SR, PC, control
 * registers and the bytes stored are compared. On a mismatch the
 * interpreter's result is committed, so the run stays correct and the uisa
 * bug is reported. */
class uisa_mode_t {
public:
  static uisa_mode_t *create(state_t &cpu, bool check);   /* nullptr if built without uisa */
  virtual ~uisa_mode_t() {}
  virtual void step() = 0;                 /* in place of cpu.step() */
  virtual void report(FILE *f) = 0;
  /* stop the run at the first mismatch (--uisa-check=stop) */
  bool stop_on_mismatch = false;
  bool stopped_on_mismatch = false;
  int max_reports = 40;                    /* mismatch details printed */
};

#endif
