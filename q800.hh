#ifndef __Q800_HH__
#define __Q800_HH__
#include <cstdint>
#include <string>
#include <vector>
#include "cpu.hh"
#include "dafb.hh"
#include "asc.hh"
#include "escc.hh"
#include "esp.hh"
#include "net.hh"
#include "sonic.hh"
#include "via.hh"

/* Macintosh Quadra 800 physical address space and devices. The map and the
 * interrupt wiring follow qemu's q800 machine (hw/m68k/q800.c, q800-glue.c)
 * so the simulator can be diffed against
 *   qemu-system-m68k -M q800
 * (behavior re-implemented from qemu's sources, not copied):
 *   0x00000000  RAM (up to 1 GiB; unpopulated RAM space reads 0)
 *   0x40000000  ROM alias, 0x40800000 ROM (1 MiB)
 *   0x50000000  I/O, 256 KiB, mirrored through 0x53ffffff:
 *               +0x00000 VIA1  +0x02000 VIA2  +0x08000 SONIC PROM
 *               +0x0a000 SONIC +0x0c020 SCC   +0x0e000 DJMEMC
 *               +0x10000 ESP   +0x14000 ASC   +0x18000 IOSB  +0x1e000 SWIM
 *   0x5ffffffc  machine ID (0xa55a2bad)
 *   0xf9000000  NuBus slot 9: built-in video (VRAM, DAFB registers)
 *   0xfa000000+ the other NuBus slots (empty: bus errors)
 * Interrupt levels come from the glue: with VIA1 port B bit 6 low (the A/UX
 * table, which Linux selects) VIA1 is level 6, VIA2 2, SONIC 3, SCC 4, ASC 5;
 * with it high VIA1 is level 1 and SONIC and ASC go through VIA2. */
class q800_t : public bus_t {
public:
  q800_t(state_t *cpu, uint32_t ram_mb, uint32_t rtc_seconds);
  ~q800_t();

  bool read(uint32_t pa, int size, uint32_t &v) override;
  bool write(uint32_t pa, int size, uint32_t v) override;
  int irq_level() override;
  uint8_t *host_page(uint32_t pa) override;

  bool load_rom(const std::string &path);
  /* direct Linux boot (no ROM): kernel ELF, optional initrd, command line */
  bool load_linux(const std::string &kernel, const std::string &initrd, const std::string &append);

  uint64_t now_ns() const { return (cpu->icnt + idle) * ns_per_insn; }
  void idle_tick(uint64_t insns) { idle += insns; }
  /* while the CPU is stopped: advance time to the next device event */
  void idle_until_event() {
    irq_dirty = true;
    uint64_t now = now_ns(), ev = via1.next_event_ns(), e2 = via2.next_event_ns();
    if (e2 < ev) ev = e2;
    if (sonic.next_event_ns() < ev) ev = sonic.next_event_ns();
    if (dafb.next_event_ns() < ev) ev = dafb.next_event_ns();
    if (esp.next_event_ns() < ev) ev = esp.next_event_ns();
    if (net) {
      /* let host traffic in before skipping ahead, so that idle skipping
       * runs guest time no faster than about 16 ms per host ms */
      net->poll(1);
      if (!net->rx.empty()) { idle += 1; return; }
    }
    if (ev == UINT64_MAX || ev <= now) { idle += 1; return; }
    idle += (ev - now + ns_per_insn - 1) / ns_per_insn;
  }
  bool powered_off() const { return via2.power_off; }

  state_t *cpu;
  uint8_t *ram;
  uint32_t ram_size;
  std::vector<uint8_t> rom;
  /* built-in video (qemu's macfb in NuBus slot 9): VRAM at 0xf9000000, the
   * DAFB registers at 0xf9800000; 800x600x8, rows of 0x340 bytes, the
   * visible frame starting at VRAM offset 0xe00 */
  static constexpr uint32_t VRAM_BASE = 0xf9000000, VRAM_SIZE = 0x400000, DAFB_BASE = 0xf9800000;
  static constexpr uint32_t FB_OFFSET = 0xe00, FB_WIDTH = 800, FB_HEIGHT = 600, FB_STRIDE = 0x340;
  std::vector<uint8_t> vram = std::vector<uint8_t>(VRAM_SIZE);
  dafb_t dafb;
  /* the sound chip (--asc), and its interrupt line's last level (VIA2 CB1 is edge-triggered) */
  asc_t asc;
  bool asc_irq_prev = false;
  /* DJMEMC (I/O +0xe000): the memory controller's configuration registers,
   * a register file as qemu's hw/misc/djmemc.c. The ROM writes the bank
   * layout and TOP while sizing memory; A/UX reads TOP (+0x2c) for the RAM
   * size, and with 0 there it sizes no page-table pool and crashes. */
  uint8_t djmemc[0x40] = {0};
  /* Q8_SCREENSHOT=P: at exit, VRAM to P.vram, the colour table and the DAFB
   * registers to P.dafb (tools/macshot.py renders them) */
  bool screenshot(const std::string &path);
  bool fake_rom = false;
  escc_t scc;
  esp_t esp;
  sonic_t sonic;
  net_t *net = nullptr;        /* host network (--net), else frames are dropped */
  void enable_net();
  bool attach_scsi(int id, bool cdrom, const std::string &path);
  /* checkpoints: the CPU, RAM, video memory and every device; disk images
   * are cloned next to the checkpoint (FILE.scsiN), since writes go
   * straight to them */
  bool save_checkpoint(const std::string &path);
  bool restore_checkpoint(const std::string &path);
  std::vector<std::string> scsi_paths = std::vector<std::string>(8);
  via1_t via1;
  via2_t via2;
  uint64_t idle = 0;            /* instructions' worth of time spent stopped */
  uint64_t ns_per_insn = 40;    /* virtual time per instruction (25 MIPS) */
  bool trace_unmapped = true;

private:
  bool io_read(uint32_t off, int size, uint32_t &v);
  void service_net(uint64_t now);
  /* the interrupt level only changes at a device event or on an I/O access,
   * so it is recomputed only then (and at least every 100 us of guest time,
   * for console input and the network) */
  bool irq_dirty = true;
  int irq_cached = 0;
  uint64_t irq_recheck_ns = 0;
  int irq_compute(uint64_t now);
  uint64_t last_net_poll = 0;
  bool io_write(uint32_t off, int size, uint32_t v);
  void be_put32(uint32_t pa, uint32_t v);
};

#endif
