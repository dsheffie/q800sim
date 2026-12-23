/* instruction disassembly for traces, through capstone */
#include <capstone/capstone.h>
#include "cpu_int.hh"

std::string state_t::disasm(uint32_t addr, int *len) {
  static csh handle = 0;
  static bool init = false;
  if (!init) {
    if (cs_open(CS_ARCH_M68K, (cs_mode)(CS_MODE_BIG_ENDIAN | CS_MODE_M68K_040), &handle) != CS_ERR_OK) return "?";
    init = true;
  }
  /* read up to 22 bytes without side effects (no faults, no U/M bits) */
  uint8_t buf[22];
  int n = 0;
  for (; n < 22; n++) {
    uint32_t pa, v;
    int fc = (sr & SR_S) ? FC_SPROG : FC_UPROG;
    if (!mmu_translate(*this, addr + n, false, fc, pa, true, nullptr)) break;
    if (!bus->read(pa, 1, v)) break;
    buf[n] = (uint8_t)v;
  }
  cs_insn *insn;
  size_t cnt = cs_disasm(handle, buf, n, addr, 1, &insn);
  if (len) *len = cnt ? (int)insn[0].size : 2;
  if (cnt == 0) return "(bad)";
  std::string r = std::string(insn[0].mnemonic) + " " + insn[0].op_str;
  cs_free(insn, cnt);
  return r;
}
