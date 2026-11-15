/* q800sim: a functional Macintosh Quadra 800 (68040) simulator */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include "q800.hh"

static void usage() {
  fprintf(stderr,
          "usage: q800sim [options]\n"
          "  --kernel FILE      Linux kernel ELF (direct boot, no ROM)\n"
          "  --initrd FILE      initial ramdisk\n"
          "  --append STR       kernel command line\n"
          "  --rom FILE         Quadra 800 ROM image (1 MiB)\n"
          "  --ram MB           RAM size (default 128)\n"
          "  -m N               stop after N instructions\n"
          "  --trace FILE       per-instruction trace\n"
          "  --trace-from N     start the trace at instruction N\n"
          "  --ns-per-insn N    virtual time per instruction (default 40)\n"
          "  --rtc SECS         RTC seconds since 1904 (default: host time)\n"
          "  --quiet-buserr     don't log bus errors\n");
  exit(1);
}

int main(int argc, char **argv) {
  std::string kernel, initrd, append, rom, trace_path;
  uint32_t ram_mb = 128;
  uint64_t max_insns = UINT64_MAX, trace_from = 0, ns_per_insn = 40;
  uint32_t rtc = (uint32_t)time(nullptr) + 2082844800u;   /* 1904 epoch */
  bool quiet_berr = false;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto next = [&]() -> std::string { if (i + 1 >= argc) usage(); return argv[++i]; };
    if (a == "--kernel") kernel = next();
    else if (a == "--initrd") initrd = next();
    else if (a == "--append") append = next();
    else if (a == "--rom") rom = next();
    else if (a == "--ram") ram_mb = (uint32_t)strtoul(next().c_str(), nullptr, 0);
    else if (a == "-m") max_insns = strtoull(next().c_str(), nullptr, 0);
    else if (a == "--trace") trace_path = next();
    else if (a == "--trace-from") trace_from = strtoull(next().c_str(), nullptr, 0);
    else if (a == "--ns-per-insn") ns_per_insn = strtoull(next().c_str(), nullptr, 0);
    else if (a == "--rtc") rtc = (uint32_t)strtoul(next().c_str(), nullptr, 0);
    else if (a == "--quiet-buserr") quiet_berr = true;
    else usage();
  }
  if (kernel.empty() == rom.empty()) {
    fprintf(stderr, "give exactly one of --kernel and --rom\n");
    usage();
  }

  state_t cpu;
  q800_t m(&cpu, ram_mb, rtc);
  m.ns_per_insn = ns_per_insn;
  m.trace_unmapped = !quiet_berr;
  cpu.bus = &m;
  if (!rom.empty() && !m.load_rom(rom)) { fprintf(stderr, "can't load ROM %s\n", rom.c_str()); return 1; }
  if (!kernel.empty() && !m.load_linux(kernel, initrd, append)) return 1;
  FILE *trace = nullptr;
  if (!trace_path.empty()) {
    trace = fopen(trace_path.c_str(), "w");
    if (!trace) { perror(trace_path.c_str()); return 1; }
  }
  cpu.reset();

  fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
  while (cpu.icnt < max_insns && !cpu.halted && !m.powered_off()) {
    if (trace && cpu.icnt == trace_from) cpu.trace = trace;
    if ((cpu.icnt & 0xffff) == 0) {       /* console input */
      char buf[64];
      ssize_t n = ::read(0, buf, sizeof buf);
      for (ssize_t j = 0; j < n; j++) m.scc.console_in.push_back((uint8_t)(buf[j] == '\n' ? '\r' : buf[j]));
    }
    if (cpu.stopped) {
      m.idle_tick(64);                    /* let time pass until an interrupt */
      cpu.step();
      continue;
    }
    cpu.step();
  }
  fflush(stdout);
  fprintf(stderr, "\n%llu instructions%s%s\n", (unsigned long long)cpu.icnt,
          cpu.halted ? ", halted" : "", m.powered_off() ? ", powered off" : "");
  if (cpu.halted) cpu.dump(stderr);
  if (trace) fclose(trace);
  return cpu.halted ? 2 : 0;
}
