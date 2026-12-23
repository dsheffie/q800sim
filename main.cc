/* q800sim: a functional Macintosh Quadra 800 (68040) simulator */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <algorithm>
#include <deque>
#include <string>
#include <vector>
#include <unistd.h>
#include "q800.hh"
#include "uisa_mode.hh"
#include "cpu_int.hh"
void mix_report(FILE *f);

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
          "  --quiet-buserr     don't log bus errors\n"
          "  --adb              a keyboard and mouse on ADB (A/UX needs them for\n"
          "                     its console)\n"
          "  --asc              the Apple Sound Chip (EASC): FIFOs that drain at\n"
          "                     22257 Hz with their interrupts, no audio output\n"
          "  --adb-script F     with --adb: input at instruction counts, lines\n"
          "                     'ICNT move X Y' (head the cursor there), 'ICNT down',\n"
          "                     'ICNT up', 'ICNT key HEX' (an ADB keycode; | 0x80 =\n"
          "                     release), 'ICNT shot PATH' (Q8_SCREENSHOT-style dump)\n"
          "  --net              Ethernet through user-mode NAT (libslirp): DHCP,\n"
          "                     DNS and outbound connections from the guest\n"
          "  --exc-log FILE     log every exception and interrupt\n"
          "  --engine E         execute on 'interp' (the 68040 interpreter, default)\n"
          "                     or 'uisa' (uisa PLA flows and millicode, with the\n"
          "                     interpreter for what uisa cannot run yet)\n"
          "  --uisa-check[=stop]  with --engine uisa: check every uisa instruction\n"
          "                     against the interpreter before committing it;\n"
          "                     '=stop' ends the run at the first mismatch\n"
          "  --scsi-disk ID:FILE   a disk image at SCSI ID (repeatable)\n"
          "  --scsi-cdrom ID:FILE  a CD-ROM image at SCSI ID (repeatable)\n"
          "  --checkpoint-at N     save a checkpoint at instruction N (repeatable)\n"
          "  --checkpoint-out F    checkpoint file name (default ckpt.q8; N is appended)\n"
          "  --restore F           start from a checkpoint (same --ram; attach the\n"
          "                        F.scsiN disk images it saved)\n"
          "  --console-script F    drive the console: lines 'expect TEXT' / 'send TEXT'\n"
          "                        (\\r \\n \\t \\e escapes) / 'wait N' (instructions) /\n"
          "                        'quit' (end the run)\n");
  exit(1);
}

int main(int argc, char **argv) {
  std::string adb_script, kernel, initrd, append, rom, trace_path, exc_path, script_path, restore, ckpt_out = "ckpt.q8";
  std::vector<uint64_t> ckpt_at;
  uint32_t ram_mb = 128;
  uint64_t max_insns = UINT64_MAX, trace_from = 0, ns_per_insn = 40;
  uint32_t rtc = (uint32_t)time(nullptr) + 2082844800u;   /* 1904 epoch */
  bool quiet_berr = false, adb = false, asc = false, net = false, use_uisa = false, uisa_check = false, uisa_stop = false;
  std::vector<std::pair<std::string, bool>> scsi;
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
    else if (a == "--adb") adb = true;
    else if (a == "--asc") asc = true;
    else if (a == "--adb-script") adb_script = next();
    else if (a == "--net") net = true;
    else if (a == "--engine") {
      std::string e = next();
      if (e == "uisa") use_uisa = true;
      else if (e != "interp") usage();
    }
    else if (a == "--uisa-check") uisa_check = true;
    else if (a == "--uisa-check=stop") uisa_check = uisa_stop = true;
    else if (a == "--exc-log") exc_path = next();
    else if (a == "--scsi-disk") scsi.push_back({next(), false});
    else if (a == "--scsi-cdrom") scsi.push_back({next(), true});
    else if (a == "--console-script") script_path = next();
    else if (a == "--checkpoint-at") ckpt_at.push_back(strtoull(next().c_str(), nullptr, 0));
    else if (a == "--checkpoint-out") ckpt_out = next();
    else if (a == "--restore") restore = next();
    else usage();
  }
  if (restore.empty() && kernel.empty() == rom.empty()) {
    fprintf(stderr, "give exactly one of --kernel, --rom and --restore\n");
    usage();
  }

  state_t cpu;
  q800_t m(&cpu, ram_mb, rtc);
  m.ns_per_insn = ns_per_insn;
  m.trace_unmapped = !quiet_berr;
  m.via1.adb_devices = adb;
  m.asc.s.on = asc;
  m.asc.reset();
  if (net) m.enable_net();
  cpu.bus = &m;
  if (!rom.empty() && !m.load_rom(rom)) { fprintf(stderr, "can't load ROM %s\n", rom.c_str()); return 1; }
  if (!kernel.empty() && !m.load_linux(kernel, initrd, append)) return 1;
  for (auto &d : scsi) {
    size_t c = d.first.find(':');
    int id = c == std::string::npos ? -1 : atoi(d.first.substr(0, c).c_str());
    if (id < 0 || !m.attach_scsi(id, d.second, d.first.substr(c + 1))) {
      fprintf(stderr, "can't attach SCSI %s\n", d.first.c_str());
      return 1;
    }
  }
  FILE *trace = nullptr;
  if (!trace_path.empty()) {
    trace = fopen(trace_path.c_str(), "w");
    if (!trace) { perror(trace_path.c_str()); return 1; }
  }
  if (!exc_path.empty()) cpu.exc_log = fopen(exc_path.c_str(), "w");
  if (!restore.empty()) {
    if (!m.restore_checkpoint(restore)) return 1;
    fprintf(stderr, "restored %s at instruction %llu\n", restore.c_str(), (unsigned long long)cpu.icnt);
  } else {
    cpu.reset();
  }
  cpu.ldstats = getenv("Q8_LDSTATS") != nullptr;
  if (const char *ds = getenv("Q8_DIS")) {     /* debugging: Q8_DIS=ADDR,N disassembles N instructions */
    uint32_t at = (uint32_t)strtoul(ds, nullptr, 16);
    const char *c = strchr(ds, ',');
    int n = c ? atoi(c + 1) : 32;
    for (int k = 0; k < n; k++) {
      int len;
      std::string t = cpu.disasm(at, &len);
      printf("%08x: %s\n", at, t.c_str());
      at += (uint32_t)len;
    }
    return 0;
  }
  uisa_mode_t *engine = nullptr;
  if (uisa_check && !use_uisa) { fprintf(stderr, "--uisa-check needs --engine uisa\n"); return 1; }
  if (use_uisa) {
    engine = uisa_mode_t::create(cpu, uisa_check);
    if (!engine) { fprintf(stderr, "this q800sim was built without uisa (see UISA in the Makefile)\n"); return 1; }
    engine->stop_on_mismatch = uisa_stop;
  }
  /* console script: wait for text in the console output, then type */
  std::vector<std::pair<std::string, std::string>> script;
  /* 'on TEXT => KEYS' rules: whenever TEXT shows up, type KEYS ondelay
   * instructions later; independent of the expect/send sequence */
  std::vector<std::pair<std::string, std::string>> rules;
  uint64_t rule_delay = 100000000;
  if (!script_path.empty()) {
    FILE *f = fopen(script_path.c_str(), "r");
    if (!f) { perror(script_path.c_str()); return 1; }
    char line[1024];
    while (fgets(line, sizeof line, f)) {
      std::string l = line;
      while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
      if (l.empty() || l[0] == '#') continue;
      size_t sp = l.find(' ');
      std::string op = l.substr(0, sp), arg = sp == std::string::npos ? "" : l.substr(sp + 1), un;
      for (size_t k = 0; k < arg.size(); k++) {
        if (arg[k] == '\\' && k + 3 < arg.size() && arg[k + 1] == 'x') {
          un += (char)strtol(arg.substr(k + 2, 2).c_str(), nullptr, 16);
          k += 3;
        } else if (arg[k] == '\\' && k + 1 < arg.size()) {
          char e = arg[++k];
          un += e == 'r' ? '\r' : e == 'n' ? '\n' : e == 't' ? '\t' : e == 'e' ? '\033' : e;
        } else un += arg[k];
      }
      if (op == "on") {
        size_t arrow = un.find(" => ");
        if (arrow == std::string::npos) { fprintf(stderr, "%s: 'on' needs TEXT => KEYS\n", script_path.c_str()); return 1; }
        rules.push_back({un.substr(0, arrow), un.substr(arrow + 4)});
        continue;
      }
      if (op == "ondelay") { rule_delay = strtoull(un.c_str(), nullptr, 0); continue; }
      script.push_back({op, un});
    }
    fclose(f);
  }
  size_t script_pc = 0;
  /* --adb-script: (icnt, op, args), in file order */
  struct adb_ev_t { uint64_t at; std::string op; int x, y; std::string path; };
  std::vector<adb_ev_t> adb_evs;
  if (!adb_script.empty()) {
    FILE *f = fopen(adb_script.c_str(), "r");
    if (!f) { perror(adb_script.c_str()); return 1; }
    char line[1024];
    while (fgets(line, sizeof line, f)) {
      char op[32] = "", p[900] = "";
      unsigned long long at;
      if (line[0] == '#' || sscanf(line, "%llu %31s %899[^\n]", &at, op, p) < 2) continue;
      adb_ev_t e{at, op, 0, 0, p};
      if (e.op == "move") sscanf(p, "%d %d", &e.x, &e.y);
      else if (e.op == "key") e.x = (int)strtol(p, nullptr, 16);
      else if (e.op != "down" && e.op != "up" && e.op != "shot") { fprintf(stderr, "%s: unknown op %s\n", adb_script.c_str(), op); return 1; }
      adb_evs.push_back(e);
    }
    fclose(f);
  }
  size_t adb_pc = 0;
  std::string seen, seen_on;
  std::deque<std::pair<uint64_t, std::string>> rule_sends;
  uint64_t wait_until = 0;
  /* 'expect' matches the console text with escape sequences and control
   * characters turned into a space and runs of spaces collapsed, since curses
   * UIs move the cursor (ESC[nC, ESC[r;cH) instead of printing blanks */
  int esc = 0;                        /* 0 text, 1 after ESC, 2 in CSI, 3 charset select */
  auto put_space = [&]() {
    if (!seen.empty() && seen.back() != ' ') seen += ' ';
    if (!seen_on.empty() && seen_on.back() != ' ') seen_on += ' ';
  };
  m.scc.on_tx = [&](uint8_t ch) {
    if (esc == 1) { esc = ch == '[' ? 2 : (ch == '(' || ch == ')') ? 3 : 0; return; }
    if (esc == 2) { if (ch >= 0x40 && ch <= 0x7e) esc = 0; return; }
    if (esc == 3) { esc = 0; return; }
    if (ch == 0x1b) { esc = 1; put_space(); return; }
    if (ch < 0x20 || ch == ' ') { put_space(); return; }
    seen += (char)ch;
    if (seen.size() > 65536) seen.erase(0, 32768);
    seen_on += (char)ch;
    if (seen_on.size() > 65536) seen_on.erase(0, 32768);
  };

  uint64_t next_ckpt = 0;              /* the earliest pending --checkpoint-at */
  size_t rule_max = 0;                 /* the longest 'on' text */
  for (auto &r : rules) rule_max = std::max(rule_max, r.first.size());
  fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
  bool guest_reset = false;
  /* Q8_PCSAMPLE=N: print the PC every N instructions (where is a ROM boot?) */
  uint64_t pc_sample = getenv("Q8_PCSAMPLE") ? strtoull(getenv("Q8_PCSAMPLE"), nullptr, 0) : 0;
  /* Q8_REGSAT=PC[,N]: print the registers the first N (default 4) times PC is reached */
  uint32_t regs_at = getenv("Q8_REGSAT") ? (uint32_t)strtoul(getenv("Q8_REGSAT"), nullptr, 16) : 1;
  int regs_left = getenv("Q8_REGSAT") && strchr(getenv("Q8_REGSAT"), ',') ? atoi(strchr(getenv("Q8_REGSAT"), ',') + 1) : 4;
  while (cpu.icnt < max_insns && !cpu.halted && !m.powered_off()) {
    /* direct boot has no ROM: Linux's reboot jumps to the ROM reset entry */
    if (m.fake_rom && (cpu.pc & 0xfff00000) == 0x40800000) { guest_reset = true; break; }
    if (trace && cpu.icnt == trace_from) cpu.trace = trace;
    if (cpu.pc == regs_at && regs_left > 0) {
      regs_left--;
      fprintf(stderr, "regsat %llu pc %08x sr %04x\n", (unsigned long long)cpu.icnt, cpu.pc, cpu.sr);
      for (int r = 0; r < 8; r++) fprintf(stderr, " d%d=%08x", r, cpu.d[r]);
      fprintf(stderr, "\n");
      for (int r = 0; r < 8; r++) fprintf(stderr, " a%d=%08x", r, cpu.a[r]);
      fprintf(stderr, "\n");
    }
    if (pc_sample && cpu.icnt % pc_sample == 0)
    {
      fprintf(stderr, "pcsample %llu pc %08x sr %04x\n", (unsigned long long)cpu.icnt, cpu.pc, cpu.sr);
      if (getenv("Q8_PCREGS")) {
        for (int r = 0; r < 8; r++) fprintf(stderr, " d%d=%08x", r, cpu.d[r]);
        fprintf(stderr, "\n");
        for (int r = 0; r < 8; r++) fprintf(stderr, " a%d=%08x", r, cpu.a[r]);
        fprintf(stderr, "\n");
      }
    }
    while (adb_pc < adb_evs.size() && cpu.icnt >= adb_evs[adb_pc].at) {
      adb_ev_t &e = adb_evs[adb_pc++];
      if (e.op == "move") { m.via1.mouse_seek = true; m.via1.mouse_tx = e.x; m.via1.mouse_ty = e.y; }
      else if (e.op == "down") m.via1.mouse_btn = true;
      else if (e.op == "up") m.via1.mouse_btn = false;
      else if (e.op == "key") m.via1.key_push((uint8_t)e.x);
      else if (e.op == "shot") m.screenshot(e.path);
      fprintf(stderr, "adb-script %llu %s\n", (unsigned long long)cpu.icnt, e.op.c_str());
    }
    if (cpu.icnt >= next_ckpt) {
      next_ckpt = UINT64_MAX;
      for (uint64_t &at : ckpt_at) {
        if (at && cpu.icnt >= at) { m.save_checkpoint(ckpt_out + "." + std::to_string(at)); at = 0; }
        if (at) next_ckpt = std::min(next_ckpt, at);
      }
    }
    if (!rules.empty() && (cpu.icnt & 0x3ff) == 0) {
      size_t best = std::string::npos, which = 0;
      for (size_t k = 0; k < rules.size(); k++) {
        size_t at = seen_on.find(rules[k].first);
        if (at != std::string::npos && (best == std::string::npos || at < best)) { best = at; which = k; }
      }
      if (best != std::string::npos) {
        seen_on.erase(0, best + rules[which].first.size());
        rule_sends.push_back({cpu.icnt + rule_delay, rules[which].second});
        fprintf(stderr, "[on: saw \"%s\" at %llu]\n", rules[which].first.c_str(), (unsigned long long)cpu.icnt);
      } else if (seen_on.size() >= rule_max) {
        seen_on.erase(0, seen_on.size() - (rule_max - 1));   /* keep only what could still start a match */
      }
      while (!rule_sends.empty() && cpu.icnt >= rule_sends.front().first) {
        for (char ch : rule_sends.front().second) m.scc.console_in.push_back((uint8_t)ch);
        rule_sends.pop_front();
      }
    }
    if (script_pc < script.size() && (cpu.icnt & 0x3ff) == 0) {
      auto &st = script[script_pc];
      if (st.first == "expect") {
        size_t at = seen.find(st.second);
        if (at != std::string::npos) {
          seen.erase(0, at + st.second.size());
          script_pc++;
          fprintf(stderr, "[script %zu: saw \"%s\" at %llu]\n", script_pc, st.second.c_str(), (unsigned long long)cpu.icnt);
        } else if (!st.second.empty() && seen.size() >= st.second.size()) {
          seen.erase(0, seen.size() - (st.second.size() - 1));
        }
      } else if (st.first == "send") {
        for (char ch : st.second) m.scc.console_in.push_back((uint8_t)ch);
        script_pc++;
      } else if (st.first == "wait") {
        if (!wait_until) wait_until = cpu.icnt + strtoull(st.second.c_str(), nullptr, 0);
        if (cpu.icnt >= wait_until) { wait_until = 0; script_pc++; }
      } else if (st.first == "quit") {
        fprintf(stderr, "[script %zu: quit at %llu]\n", script_pc + 1, (unsigned long long)cpu.icnt);
        break;
      } else {
        script_pc++;
      }
    }
    if ((cpu.icnt & 0xffff) == 0) {       /* console input */
      char buf[64];
      ssize_t n = ::read(0, buf, sizeof buf);
      for (ssize_t j = 0; j < n; j++) m.scc.console_in.push_back((uint8_t)(buf[j] == '\n' ? '\r' : buf[j]));
    }
    if (cpu.stopped) {
      m.idle_until_event();               /* let time pass until an interrupt */
      cpu.step();
      continue;
    }
    if (engine) {
      engine->step();
      if (engine->stopped_on_mismatch) break;
    } else {
      cpu.step();
    }
  }
  for (uint64_t at : ckpt_at)                /* due at the end of the run */
    if (at && cpu.icnt >= at) m.save_checkpoint(ckpt_out + "." + std::to_string(at));
  fflush(stdout);
  fprintf(stderr, "\n%llu instructions%s%s%s\n", (unsigned long long)cpu.icnt,
          cpu.halted ? ", halted" : "", m.powered_off() ? ", powered off" : "",
          guest_reset ? ", guest reset" : "");
  if (cpu.halted) cpu.dump(stderr);
  if (engine) { engine->report(stderr); delete engine; }
  if (getenv("Q8_LDSTATS")) {                 /* uncached prediction by PC */
    const state_t::uc_pred_t &u = cpu.ucp;
    static const char *const kn[2] = {"PC", "PC+ld/st+access index"}, *const pn[2] = {"last outcome", "ever uncached"};
    for (int k = 0; k < 2; k++) {
      fprintf(stderr, "uncached by %s: %zu keys, cold cached %llu uncached %llu\n", kn[k], u.tab[k].size(),
              (unsigned long long)u.cold[k][0], (unsigned long long)u.cold[k][1]);
      for (int p = 0; p < 2; p++) {
        const uint64_t tp = u.pred[k][p][1][1], fn = u.pred[k][p][1][0], fp = u.pred[k][p][0][1], tn = u.pred[k][p][0][0];
        fprintf(stderr, "  %-14s uncached: %llu predicted, %llu missed (%.4f%%); cached: %llu falsely predicted uncached (%.5f%% of cached)\n",
                pn[p], (unsigned long long)tp, (unsigned long long)fn, 100.0 * (double)fn / (double)((tp + fn) ? tp + fn : 1),
                (unsigned long long)fp, 100.0 * (double)fp / (double)((fp + tn) ? fp + tn : 1));
      }
    }
    std::vector<std::pair<uint64_t, uint32_t>> mx;
    for (const auto &kv : u.mixed_uc) {
      auto it = u.mixed_c.find(kv.first);
      if (it != u.mixed_c.end()) mx.push_back({kv.second, kv.first});
    }
    std::sort(mx.rbegin(), mx.rend());
    fprintf(stderr, "PCs with both cached and uncached accesses: %zu (of %zu that were ever uncached)\n", mx.size(), u.mixed_uc.size());
    for (size_t i = 0; i < mx.size() && i < 15; i++)
      fprintf(stderr, "  pc %08x: uncached %llu cached %llu  %s\n", mx[i].second, (unsigned long long)mx[i].first,
              (unsigned long long)u.mixed_c.at(mx[i].second), cpu.disasm(mx[i].second).c_str());
  }
  if (getenv("Q8_LDSTATS")) {                 /* data loads by 68040 cache mode */
    static const char *const cmn[6] = {"cachable write-through", "cachable copyback",
                                       "noncachable serialized", "noncachable",
                                       "MMU off, no TTR match", "CACR data cache off"};
    const state_t::ld_stats_t &st = cpu.ld_stats;
    uint64_t tot = 0;
    for (int k = 0; k < 6; k++) tot += st.n[k][0] + st.n[k][1];
    fprintf(stderr, "data loads: %llu\n", (unsigned long long)tot);
    for (int k = 0; k < 6; k++)
      if (st.n[k][0] + st.n[k][1])
        fprintf(stderr, "  %-24s RAM %12llu  device %10llu  (%.4f%% of loads)\n", cmn[k],
                (unsigned long long)st.n[k][0], (unsigned long long)st.n[k][1],
                100.0 * (double)(st.n[k][0] + st.n[k][1]) / (double)(tot ? tot : 1));
    std::vector<std::pair<uint64_t, uint32_t>> pg;
    for (const auto &kv : st.dev_pages) pg.push_back({kv.second, kv.first});
    std::sort(pg.rbegin(), pg.rend());
    for (size_t i = 0; i < pg.size() && i < 12; i++)
      fprintf(stderr, "  device page %08x: %llu loads\n", pg[i].second, (unsigned long long)pg[i].first);
  }
  if (const char *pk = getenv("Q8_PEEK")) {    /* debugging: translate a VA */
    uint32_t va = (uint32_t)strtoul(pk, nullptr, 16), pa = 0, mmusr = 0;
    bool ok = mmu_translate(cpu, va, false, FC_SDATA, pa, true, &mmusr);
    uint32_t v = 0;
    m.read(pa & ~3u, 4, v);
    fprintf(stderr, "peek %08x -> %s pa %08x mmusr %08x word %08x\n", va, ok ? "ok" : "FAULT", pa, mmusr, v);
  }
  if (const char *ss = getenv("Q8_SCREENSHOT")) m.screenshot(ss);
  mix_report(stderr);
  if (trace) fclose(trace);
  return cpu.halted ? 2 : 0;
}
