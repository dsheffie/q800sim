#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <unistd.h>
#include "q800.hh"

static const uint32_t IO_BASE = 0x50000000, IO_END = 0x54000000, IO_SLICE = 0x40000;
static const uint32_t ROM_BASE = 0x40800000, ROM_ALIAS = 0x40000000, ROM_SIZE = 0x100000;
static const uint32_t MACHINE_ID_ADDR = 0x5ffffffc, MACHINE_ID = 0xa55a2bad;

q800_t::q800_t(state_t *c, uint32_t ram_mb, uint32_t rtc_seconds)
    : cpu(c), ram_size(ram_mb << 20), via1(rtc_seconds) {
  ram = (uint8_t *)calloc(ram_size, 1);
  via1.lowmem = ram;
  esp.irq_out = [this](bool v) { via2.set_scsi_irq(v); };
  esp.drq_out = [this](bool v) { via2.set_scsi_drq(v); };
  esp.now = [this]() { return now_ns(); };
  sonic.dma = [this](uint32_t pa, void *buf, uint32_t len, bool to_mem) {
    uint8_t *b = (uint8_t *)buf;
    for (uint32_t i = 0; i < len; i++, pa++) {
      if (pa >= ram_size) { if (!to_mem) b[i] = 0; continue; }
      if (to_mem) ram[pa] = b[i]; else b[i] = ram[pa];
    }
  };
  sonic.tx_out = [this](const uint8_t *f, uint32_t len) { if (net) net->send(f, len); };
}

bool q800_t::attach_scsi(int id, bool cdrom, const std::string &path) {
  if (id < 0 || id > 7 || esp.scsi[id]) return false;
  scsi_dev_t *d = new scsi_dev_t(cdrom ? scsi_dev_t::type_t::cdrom : scsi_dev_t::type_t::disk, path);
  if (!d->ok()) { delete d; return false; }
  esp.scsi[id] = d;
  scsi_paths[id] = path;
  return true;
}

q800_t::~q800_t() { free(ram); }

static uint32_t be(const uint8_t *p, int size) {
  uint32_t v = 0;
  for (int i = 0; i < size; i++) v = (v << 8) | p[i];
  return v;
}
static void put_be(uint8_t *p, int size, uint32_t v) {
  for (int i = size - 1; i >= 0; i--) { p[i] = (uint8_t)v; v >>= 8; }
}

void q800_t::be_put32(uint32_t pa, uint32_t v) { put_be(ram + pa, 4, v); }

/* Q8_IOLOG=1: report the first access to each unmodeled I/O byte offset */
static bool iolog = getenv("Q8_IOLOG") != nullptr;
/* Q8_VIALOG=1: every VIA1 register access */
static bool vialog = getenv("Q8_VIALOG") != nullptr;
/* Q8_ESPLOG=1: every ESP register access (not the pseudo-DMA window) */
static bool esplog = getenv("Q8_ESPLOG") != nullptr;
static void log_unmodeled(const char *what, uint32_t off, uint32_t v, uint32_t pc, uint64_t icnt) {
  static std::set<uint32_t> seen;
  if (iolog && seen.insert(off).second)
    fprintf(stderr, "unmodeled I/O %s +%05x = %02x (pc %08x, icnt %llu)\n", what, off, v, pc, (unsigned long long)icnt);
}

/* byte-wide devices: compose wider accesses from byte accesses */
bool q800_t::io_read(uint32_t off, int size, uint32_t &v) {
  irq_dirty = true;
  if (off >= 0xe000 && off < 0xe040 && (off & 0x3f) + size <= 0x40) {
    uint32_t r = 0;
    for (int i = 0; i < size; i++) r = (r << 8) | djmemc[(off & 0x3f) + i];
    v = r;
    return true;
  }
  if (off >= 0x14000 && off < 0x16000 && asc.s.on) {   /* ASC: byte registers and FIFOs */
    uint32_t r = 0;
    for (int i = 0; i < size; i++) r = (r << 8) | asc.read(off - 0x14000 + i, now_ns());
    v = r;
    return true;
  }
  if (off >= 0x10100 && off < 0x10200) { v = esp.pdma_read(size); return true; }   /* ESP pseudo-DMA */
  if (off >= 0xa000 && off < 0xa100) {     /* SONIC: 16-bit registers in the low half of longwords */
    uint32_t r = sonic.read((off >> 2) & 0x3f);
    if (size == 4) v = r;
    else if (size == 2) v = (off & 2) ? r : 0;
    else v = (off & 3) == 2 ? r >> 8 : (off & 3) == 3 ? (r & 0xff) : 0;
    return true;
  }
  if (off >= 0x8000 && off < 0x9000) {     /* SONIC MAC address PROM */
    uint32_t r = 0;
    for (int i = 0; i < size; i++) r = (r << 8) | sonic.prom((off & 0xfff) + i);
    v = r;
    return true;
  }
  if (size > 1) {
    uint32_t r = 0, b;
    for (int i = 0; i < size; i++) {
      if (!io_read(off + i, 1, b)) return false;
      r = (r << 8) | b;
    }
    v = r;
    return true;
  }
  uint64_t now = now_ns();
  if (off < 0x2000) {
    v = via1.read(off, now);
    if (vialog) fprintf(stderr, "via1 rd r%x = %02x pc %08x icnt %llu\n", (off >> 9) & 15, v, cpu->pc, (unsigned long long)cpu->icnt);
    return true;
  }
  if (off < 0x4000) { v = via2.read(off - 0x2000, now); return true; }
  if (off >= 0xc000 && off < 0xc008) { v = scc.read(off - 0xc000); return true; }
  if (off >= 0xc020 && off < 0xc028) { v = scc.read(off - 0xc020); return true; }
  if (off >= 0x10000 && off < 0x10100) {
    v = esp.read((off >> 4) & 15);
    if (esplog) fprintf(stderr, "esp rd r%x = %02x pc %08x icnt %llu\n", (off >> 4) & 15, v, cpu->pc, (unsigned long long)cpu->icnt);
    return true;
  }
  /* SONIC, ASC, SWIM, DJMEMC, IOSB: not modeled yet */
  v = 0;
  log_unmodeled("read", off, v, cpu->pc, cpu->icnt);
  return true;
}

bool q800_t::io_write(uint32_t off, int size, uint32_t v) {
  irq_dirty = true;
  if (off >= 0xe000 && off < 0xe040 && (off & 0x3f) + size <= 0x40) {
    for (int i = 0; i < size; i++) djmemc[(off & 0x3f) + i] = (uint8_t)(v >> (8 * (size - 1 - i)));
    return true;
  }
  if (off >= 0x14000 && off < 0x16000 && asc.s.on) {
    for (int i = 0; i < size; i++) asc.write(off - 0x14000 + i, (uint8_t)(v >> (8 * (size - 1 - i))), now_ns());
    return true;
  }
  if (off >= 0x10100 && off < 0x10200) { esp.pdma_write(size, v); return true; }
  if (off >= 0xa000 && off < 0xa100) {
    if (size == 4 || (size == 2 && (off & 2))) sonic.write((off >> 2) & 0x3f, (uint16_t)v);
    return true;                           /* byte and upper-half writes: ignored */
  }
  if (off >= 0x8000 && off < 0x9000) return true;
  if (size > 1) {
    for (int i = 0; i < size; i++)
      if (!io_write(off + i, 1, (v >> (8 * (size - 1 - i))) & 0xff)) return false;
    return true;
  }
  uint64_t now = now_ns();
  if (off < 0x2000) {
    if (vialog) fprintf(stderr, "via1 wr r%x = %02x pc %08x icnt %llu\n", (off >> 9) & 15, v, cpu->pc, (unsigned long long)cpu->icnt);
    via1.write(off, (uint8_t)v, now);
    return true;
  }
  if (off < 0x4000) { via2.write(off - 0x2000, (uint8_t)v, now); return true; }
  if (off >= 0xc000 && off < 0xc008) { scc.write(off - 0xc000, (uint8_t)v); return true; }
  if (off >= 0xc020 && off < 0xc028) { scc.write(off - 0xc020, (uint8_t)v); return true; }
  if (off >= 0x10000 && off < 0x10100) {
    if (esplog) fprintf(stderr, "esp wr r%x = %02x pc %08x icnt %llu\n", (off >> 4) & 15, v, cpu->pc, (unsigned long long)cpu->icnt);
    esp.write((off >> 4) & 15, (uint8_t)v);
    return true;
  }
  log_unmodeled("write", off, v, cpu->pc, cpu->icnt);
  return true;
}

bool q800_t::read(uint32_t pa, int size, uint32_t &v) {
  if (pa < 0x40000000) {
    v = pa + size <= ram_size ? be(ram + pa, size) : 0;
    return true;
  }
  if ((pa >= ROM_BASE && pa < ROM_BASE + ROM_SIZE) || (pa >= ROM_ALIAS && pa < ROM_ALIAS + ROM_SIZE)) {
    uint32_t off = pa & (ROM_SIZE - 1);
    if (off + size <= rom.size()) { v = be(rom.data() + off, size); return true; }
    v = 0;
    return !rom.empty() || fake_rom;
  }
  if (pa >= IO_BASE && pa < IO_END) return io_read(pa & (IO_SLICE - 1), size, v);
  if (pa == MACHINE_ID_ADDR && size == 4) { v = MACHINE_ID; return true; }
  if (pa >= VRAM_BASE && pa + size <= VRAM_BASE + VRAM_SIZE) { v = be(vram.data() + (pa - VRAM_BASE), size); return true; }
  if (pa >= DAFB_BASE && pa < DAFB_BASE + 0x1000) { v = dafb.read(pa - DAFB_BASE, size); return true; }
  if (trace_unmapped) fprintf(stderr, "bus error: read %d at %08x (pc %08x)\n", size, pa, cpu->pc);
  return false;
}

static uint32_t watch_pa = [] { const char *w = getenv("Q8_WATCH"); return w ? (uint32_t)strtoul(w, nullptr, 16) : 0xffffffffu; }();

bool q800_t::write(uint32_t pa, int size, uint32_t v) {
  if (watch_pa != 0xffffffffu && pa <= watch_pa && watch_pa < pa + size)
    fprintf(stderr, "watch: write %d of %08x at %08x, pc %08x, icnt %llu\n", size, v, pa, cpu->pc, (unsigned long long)cpu->icnt);
  if (pa < 0x40000000) {
    if (pa + size <= ram_size) put_be(ram + pa, size, v);
    return true;
  }
  if ((pa >= ROM_BASE && pa < ROM_BASE + ROM_SIZE) || (pa >= ROM_ALIAS && pa < ROM_ALIAS + ROM_SIZE))
    return !rom.empty() || fake_rom;      /* read-only */
  if (pa >= IO_BASE && pa < IO_END) return io_write(pa & (IO_SLICE - 1), size, v);
  if (pa == MACHINE_ID_ADDR) return true;
  if (pa >= VRAM_BASE && pa + size <= VRAM_BASE + VRAM_SIZE) { put_be(vram.data() + (pa - VRAM_BASE), size, v); return true; }
  if (pa >= DAFB_BASE && pa < DAFB_BASE + 0x1000) { dafb.write(pa - DAFB_BASE, size, v); irq_dirty = true; return true; }
  if (trace_unmapped) fprintf(stderr, "bus error: write %d at %08x (pc %08x)\n", size, pa, cpu->pc);
  return false;
}

bool q800_t::screenshot(const std::string &path) {
  FILE *f = fopen((path + ".vram").c_str(), "wb");
  if (!f) return false;
  fwrite(vram.data(), 1, vram.size(), f);
  fclose(f);
  f = fopen((path + ".dafb").c_str(), "wb");
  if (!f) return false;
  fwrite(dafb.lut, 1, sizeof dafb.lut, f);
  fwrite(dafb.regs, 1, sizeof dafb.regs, f);
  fclose(f);
  return true;
}

void q800_t::enable_net() {
  if (!net) net = new net_t();
}

/* every millisecond of guest time: service host sockets, and hand waiting
 * frames to the SONIC while its receiver is on */
void q800_t::service_net(uint64_t now) {
  if (now - last_net_poll < 1000000) return;
  last_net_poll = now;
  net->poll(0);
  while (!net->rx.empty() && sonic.can_receive()) {
    std::vector<uint8_t> f = std::move(net->rx.front());
    net->rx.pop_front();
    sonic.receive(f.data(), (uint32_t)f.size());
  }
}

int q800_t::irq_level() {
  uint64_t now = now_ns();
  if (!irq_dirty && now < irq_recheck_ns) return irq_cached;
  irq_dirty = false;
  irq_cached = irq_compute(now);
  uint64_t ev = now + 100000;
  ev = std::min(ev, via1.next_event_ns());
  ev = std::min(ev, via2.next_event_ns());
  ev = std::min(ev, sonic.next_event_ns());
  ev = std::min(ev, dafb.next_event_ns());
  ev = std::min(ev, esp.next_event_ns());
  ev = std::min(ev, asc.next_event_ns());
  irq_recheck_ns = ev;
  return irq_cached;
}

uint8_t *q800_t::host_page(uint32_t pa) {
  if (watch_pa != 0xffffffffu) return nullptr;    /* Q8_WATCH sees every write */
  if (pa < 0x40000000 && pa + 0x1000 <= ram_size) return ram + pa;
  return nullptr;
}

int q800_t::irq_compute(uint64_t now) {
  bool v1 = via1.update(now), v2 = via2.update(now);
  scc.poll();
  bool sc = scc.irq;
  sonic.tick(now);
  if (net) service_net(now);
  bool en = sonic.irq();
  dafb.tick(now);
  esp.tick(now);
  asc.tick(now);
  bool as = asc.s.irq;
  via2.set_nubus(6, dafb.irq());          /* internal video: VIA2 in either table */
  if (!via1.auxmode()) {                  /* A/UX table */
    via2.set_nubus(0, false);
    v2 = via2.update(now);
    asc_irq_prev = as;
    if (v1) return 6;
    if (as) return 5;
    if (sc) return 4;
    if (en) return 3;
    if (v2) return 2;
    return 0;
  }
  via2.set_nubus(0, en);                  /* classic table: SONIC on NuBus slot 9 */
  if (as && !asc_irq_prev) via2.set_flag(0x10);   /* ASC: VIA2 CB1, on the rising edge */
  asc_irq_prev = as;
  v2 = via2.update(now);
  if (sc) return 4;
  if (v2) return 2;
  if (v1) return 1;
  return 0;
}

bool q800_t::load_rom(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  rom.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  if (rom.empty() || rom.size() > ROM_SIZE) return false;
  /* as qemu does at machine init: the reset SP and PC come from RAM 0 and 4,
   * seeded from the ROM's first two longwords */
  be_put32(0, be(rom.data(), 4));
  be_put32(4, ROM_BASE + be(rom.data() + 4, 4));
  via1.rom_reset();
  esp.sel_timeout_model = true;
  return true;
}

/* ---------------------------------------------------------------------------
 * Direct Linux boot
 * ------------------------------------------------------------------------- */

static bool read_file(const std::string &path, std::vector<uint8_t> &out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

/* the PT_LOAD segments of a big-endian 68k ELF32, at their physical addresses */
static bool load_elf(q800_t &m, const std::vector<uint8_t> &e, uint32_t &entry, uint32_t &high) {
  if (e.size() < 52 || memcmp(e.data(), "\177ELF", 4) || e[4] != 1 || e[5] != 2) return false;
  if (be(&e[18], 2) != 4) return false;   /* EM_68K */
  entry = be(&e[24], 4);
  uint32_t phoff = be(&e[28], 4), phentsize = be(&e[42], 2), phnum = be(&e[44], 2);
  high = 0;
  for (uint32_t i = 0; i < phnum; i++) {
    const uint8_t *ph = &e[phoff + i * phentsize];
    if (be(ph, 4) != 1) continue;         /* PT_LOAD */
    uint32_t off = be(ph + 4, 4), paddr = be(ph + 12, 4), filesz = be(ph + 16, 4), memsz = be(ph + 20, 4);
    if ((uint64_t)paddr + memsz > m.ram_size || (uint64_t)off + filesz > e.size()) return false;
    memcpy(m.ram + paddr, &e[off], filesz);
    memset(m.ram + paddr + filesz, 0, memsz - filesz);
    if (paddr + memsz > high) high = paddr + memsz;
  }
  return true;
}

enum {
  BI_LAST = 0x0000, BI_MACHTYPE = 0x0001, BI_CPUTYPE = 0x0002, BI_FPUTYPE = 0x0003, BI_MMUTYPE = 0x0004,
  BI_MEMCHUNK = 0x0005, BI_RAMDISK = 0x0006, BI_COMMAND_LINE = 0x0007, BI_RNG_SEED = 0x0008,
  BI_MAC_MODEL = 0x8000, BI_MAC_VADDR = 0x8001, BI_MAC_VDEPTH = 0x8002, BI_MAC_VROW = 0x8003,
  BI_MAC_VDIM = 0x8004, BI_MAC_SCCBASE = 0x8006, BI_MAC_MEMSIZE = 0x8009, BI_MAC_CPUID = 0x800a,
};
enum { MACH_MAC = 3, CPU_68040 = 4, FPU_68040 = 4, MMU_68040 = 4, CPUB_68040 = 2, MAC_MODEL_Q800 = 35 };

bool q800_t::load_linux(const std::string &kernel, const std::string &initrd, const std::string &append) {
  std::vector<uint8_t> k, rd;
  if (!read_file(kernel, k)) { fprintf(stderr, "can't read %s\n", kernel.c_str()); return false; }
  uint32_t entry, high;
  if (!load_elf(*this, k, entry, high)) { fprintf(stderr, "%s: not a loadable 68k ELF\n", kernel.c_str()); return false; }
  uint32_t rd_base = 0;
  if (!initrd.empty()) {
    if (!read_file(initrd, rd)) { fprintf(stderr, "can't read %s\n", initrd.c_str()); return false; }
    rd_base = (uint32_t)((ram_size - rd.size()) & ~0xfffu);
    memcpy(ram + rd_base, rd.data(), rd.size());
  }
  fake_rom = true;
  rom.assign(40, 0);

  /* bootinfo records, just past the kernel: tag, total size, data */
  uint32_t p = (high + 1) & ~1u;
  auto rec = [&](uint16_t tag, const std::vector<uint32_t> &words) {
    put_be(ram + p, 2, tag);
    put_be(ram + p + 2, 2, (uint32_t)(4 + 4 * words.size()));
    for (size_t i = 0; i < words.size(); i++) be_put32(p + 4 + 4 * (uint32_t)i, words[i]);
    p += 4 + 4 * (uint32_t)words.size();
  };
  rec(BI_MACHTYPE, {MACH_MAC});
  rec(BI_FPUTYPE, {FPU_68040});
  rec(BI_MMUTYPE, {MMU_68040});
  rec(BI_CPUTYPE, {CPU_68040});
  rec(BI_MAC_CPUID, {CPUB_68040});
  rec(BI_MAC_MODEL, {MAC_MODEL_Q800});
  rec(BI_MAC_MEMSIZE, {ram_size >> 20});
  rec(BI_MEMCHUNK, {0, ram_size});
  rec(BI_MAC_VADDR, {VRAM_BASE + FB_OFFSET});
  rec(BI_MAC_VDEPTH, {8});
  rec(BI_MAC_VDIM, {(FB_HEIGHT << 16) | FB_WIDTH});
  rec(BI_MAC_VROW, {FB_STRIDE});
  rec(BI_MAC_SCCBASE, {0x5000c020});
  if (!append.empty()) {
    uint32_t sz = (uint32_t)((4 + append.size() + 1 + 3) & ~3u);
    put_be(ram + p, 2, BI_COMMAND_LINE);
    put_be(ram + p + 2, 2, sz);
    memset(ram + p + 4, 0, sz - 4);
    memcpy(ram + p + 4, append.c_str(), append.size());
    p += sz;
  }
  {
    std::mt19937 rng(0x5eed);             /* deterministic runs */
    put_be(ram + p, 2, BI_RNG_SEED);
    put_be(ram + p + 2, 2, 40);
    put_be(ram + p + 4, 2, 32);
    for (int i = 0; i < 32; i++) ram[p + 6 + i] = (uint8_t)rng();
    p += 40;
  }
  if (!rd.empty()) rec(BI_RAMDISK, {rd_base, (uint32_t)rd.size()});
  rec(BI_LAST, {});

  be_put32(4, entry);                     /* the reset PC; SP comes from RAM 0 */
  return true;
}

/* ---------------------------------------------------------------------------
 * Checkpoints
 * ------------------------------------------------------------------------- */

#ifdef __APPLE__
#include <copyfile.h>
#else
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include "ckpt.hh"

/* Copy a disk image beside a checkpoint: an APFS clone on macOS; on Linux a
 * reflink where the file system has them, else a copy that keeps the holes. */
static int clone_disk(const char *src, const char *dst) {
#ifdef __APPLE__
  return copyfile(src, dst, nullptr, COPYFILE_CLONE | COPYFILE_ALL);
#else
  int in = open(src, O_RDONLY);
  if (in < 0) return -1;
  struct stat st;
  if (fstat(in, &st) != 0) { close(in); return -1; }
  int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
  if (out < 0) { close(in); return -1; }
  int rc = 0;
  if (ioctl(out, FICLONE, in) != 0) {
    off_t pos = 0;
    while (pos < st.st_size) {
      off_t data = lseek(in, pos, SEEK_DATA);
      if (data < 0) break;                       /* only a hole is left */
      off_t hole = lseek(in, data, SEEK_HOLE);
      if (hole < 0) hole = st.st_size;
      off_t i = data, o = data;
      while (i < hole) {
        ssize_t n = copy_file_range(in, &i, out, &o, (size_t)(hole - i), 0);
        if (n <= 0) { rc = -1; break; }
      }
      if (rc) break;
      pos = hole;
    }
    if (rc == 0 && ftruncate(out, st.st_size) != 0) rc = -1;
  }
  close(in);
  if (close(out) != 0) rc = -1;
  return rc;
#endif
}

static const uint32_t CKPT_MAGIC = 0x51383036;   /* "Q806": a pending trace and FP frame */
static const uint32_t CKPT_MAGIC_V5 = 0x51383035; /* "Q805": the ASC */
static const uint32_t CKPT_MAGIC_V4 = 0x51383034; /* "Q804": DJMEMC, ADB devices */
static const uint32_t CKPT_MAGIC_V3 = 0x51383033; /* "Q803": the DAFB model */
static const uint32_t CKPT_MAGIC_V2 = 0x51383032; /* "Q802": adds the SONIC */
static const uint32_t CKPT_MAGIC_V1 = 0x51383031; /* "Q801" */

template <class A> static void ckpt_machine(A &x, q800_t &m, uint32_t magic) {
  m.cpu->ckpt(x);
  uint32_t rs = m.ram_size;
  x.io(rs);
  if (rs != m.ram_size) throw std::runtime_error("RAM size differs from --ram");
  x.raw(m.ram, m.ram_size);
  x.io(m.vram);
  if (magic == CKPT_MAGIC || magic == CKPT_MAGIC_V5 || magic == CKPT_MAGIC_V4 || magic == CKPT_MAGIC_V3) { m.dafb.ckpt(x); x.io(m.via1.adb_byte_ns); x.io(m.via1.adb_sr_due); x.io(m.esp.sel_timeout_model); x.io(m.esp.sel_due); x.io(m.esp.connected); }
  else x.io(m.dafb.regs);
  x.io(m.rom);
  x.io(m.fake_rom);
  x.io(m.idle);
  x.io(m.ns_per_insn);
  m.scc.ckpt(x);
  m.via1.ckpt(x);
  m.via2.ckpt(x);
  m.esp.ckpt(x);
  if (magic != CKPT_MAGIC_V1) m.sonic.ckpt(x);
  if (magic == CKPT_MAGIC || magic == CKPT_MAGIC_V5 || magic == CKPT_MAGIC_V4) { x.io(m.djmemc); m.via1.ckpt_adb(x); }
  if (magic == CKPT_MAGIC || magic == CKPT_MAGIC_V5) { x.io(m.asc.s); x.io(m.asc_irq_prev); }
  if (magic == CKPT_MAGIC) { state_t &s = *m.cpu; x.io(s.trace_pend); x.io(s.trace_ipc); x.io(s.fp_pend); x.io(s.fp_cmd); x.io(s.fp_opnd); x.io(s.fp_dst); }
}

bool q800_t::save_checkpoint(const std::string &path) {
  FILE *f = fopen(path.c_str(), "wb");
  if (!f) { perror(path.c_str()); return false; }
  try {
    ckpt_out x(f);
    uint32_t magic = CKPT_MAGIC;
    x.io(magic);
    ckpt_machine(x, *this, magic);
  } catch (std::exception &e) {
    fprintf(stderr, "%s: %s\n", path.c_str(), e.what());
    fclose(f);
    return false;
  }
  fclose(f);
  for (int i = 0; i < 8; i++) {
    if (scsi_paths[i].empty()) continue;
    std::string dst = path + ".scsi" + std::to_string(i);
    unlink(dst.c_str());
    if (clone_disk(scsi_paths[i].c_str(), dst.c_str()) != 0)
      perror(dst.c_str());
  }
  fprintf(stderr, "checkpoint %s at instruction %llu\n", path.c_str(), (unsigned long long)cpu->icnt);
  return true;
}

bool q800_t::restore_checkpoint(const std::string &path) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) { perror(path.c_str()); return false; }
  try {
    ckpt_in x(f);
    uint32_t magic;
    x.io(magic);
    if (magic != CKPT_MAGIC && magic != CKPT_MAGIC_V5 && magic != CKPT_MAGIC_V4 && magic != CKPT_MAGIC_V3 && magic != CKPT_MAGIC_V2 && magic != CKPT_MAGIC_V1) throw std::runtime_error("not a q800sim checkpoint");
    ckpt_machine(x, *this, magic);
  } catch (std::exception &e) {
    fprintf(stderr, "%s: %s\n", path.c_str(), e.what());
    fclose(f);
    return false;
  }
  fclose(f);
  cpu->tlb_flush();
  irq_dirty = true;
  return true;
}
