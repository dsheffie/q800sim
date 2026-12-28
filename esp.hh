#ifndef __ESP_HH__
#define __ESP_HH__
#include <cstdint>
#include <functional>
#include <vector>
#include "scsi.hh"

/* The Quadra 800's 53C96 ESP: qemu 8.2 hw/scsi/esp.c as the q800 machine
 * configures it, with no DMA engine (dma_memory_read/write NULL). Every DMA
 * command moves its bytes through the FIFO, and the CPU moves them between the
 * FIFO and memory through the pseudo-DMA window (0x50010100), paced by DRQ
 * (VIA2 CA2); the chip's interrupt is VIA2 CB2. Registers are 16 bytes apart.
 * Built from ss10sim's port of the DMA host (esp.cc there), with qemu's PDMA
 * callbacks reimplemented. Targets complete synchronously.
 * qemu's esp.c is under the MIT license: THIRD_PARTY.md. */
class esp_t {
public:
  scsi_dev_t *scsi[8] = {nullptr};
  std::function<void(bool)> irq_out, drq_out;

  uint8_t read(uint32_t reg);
  void write(uint32_t reg, uint8_t v);
  uint32_t pdma_read(int size);
  void pdma_write(int size, uint32_t v);
  bool irq = false, drq = false;
  /* selection timeout: the time the chip spends selecting an absent target
   * before its disconnect interrupt (timeout register x 8192 x CCF clocks of
   * 40 ns); 0 = interrupt at once (the direct Linux boot). now() is the
   * machine's virtual time. */
  bool sel_timeout_model = false;
  std::function<uint64_t()> now;
  uint64_t sel_due = UINT64_MAX;
  /* connected to a target (initiator state): from a successful selection to
   * the disconnect after MESSAGE ACCEPTED. With sel_timeout_model, initiator
   * commands while disconnected raise an illegal-command interrupt, as the
   * chip does (Mac OS's SCSIComplete after a failed select depends on it). */
  bool connected = false;
  void tick(uint64_t t) { if (t >= sel_due) { sel_due = UINT64_MAX; raise_irq(); } }
  uint64_t next_event_ns() const { return sel_due; }
  template <class A> void ckpt(A &x) {
    x.io(rregs); x.io(wregs); x.io(fifo); x.io(cmdfifo); x.io(tchi_written); x.io(ti_size); x.io(status);
    x.io(dma); x.io(do_cmd); x.io(data_in_ready); x.io(ti_cmd); x.io(cmdfifo_cdb_offset); x.io(lun);
    x.io(identified); x.io(cur_tgt); x.io(req_active); x.io(req_sent);
    x.io(req.buf); x.io(req.status); x.io(req.is_write); x.io(req.wr_lba); x.io(req.is_mode_select); x.io(req.ms10);
    x.io(async_off); x.io(async_len); x.io(pdma_cb); x.io(irq); x.io(drq);
    for (scsi_dev_t *d : scsi)
      if (d) { x.io(d->sense); x.io(d->unit_attention); x.io(d->bs); x.io(d->power_on_bs); }
  }

private:
  enum pdma_cb_t { PDMA_NONE, PDMA_SATN, PDMA_SEL, PDMA_SATNS, PDMA_WRITE_RESPONSE, PDMA_DO_DMA };
  uint8_t rregs[16] = {0}, wregs[16] = {0};
  std::vector<uint8_t> fifo;       /* 16-byte data FIFO */
  std::vector<uint8_t> cmdfifo;    /* 32-byte message + command FIFO */
  bool tchi_written = false;
  int32_t ti_size = 0;             /* data still to move: > 0 in, < 0 out */
  uint8_t status = 0;
  bool dma = false;                /* the current command is a DMA command */
  bool do_cmd = false;             /* FIFO/PDMA writes collect message or command bytes */
  bool data_in_ready = false;
  uint8_t ti_cmd = 0;
  uint32_t cmdfifo_cdb_offset = 0;
  uint8_t lun = 0;
  bool identified = false;
  int32_t cur_tgt = -1;
  bool req_active = false, req_sent = false;
  scsi_req_t req;
  uint32_t async_off = 0, async_len = 0;
  pdma_cb_t pdma_cb = PDMA_NONE;

  void raise_irq();
  void lower_irq();
  void raise_drq();
  void lower_drq();
  void run_pdma_cb();
  uint32_t get_tc() const;
  void set_tc(uint32_t v);
  int select();
  int32_t get_cmd(uint32_t maxlen);
  void do_command_phase();
  void do_message_phase();
  void do_cmd_phase();
  void handle_satn();
  void handle_s_without_atn();
  void handle_satn_stop();
  void write_response();
  void write_response_done();
  void dma_done();
  void do_dma();
  void do_dma_pdma_cb();
  void do_nodma();
  void req_cancel();
  void req_continue();
  void command_complete();
  void transfer_data(uint32_t len);
  void handle_ti();
  void hard_reset();
  void soft_reset();
  void bus_reset();
};

#endif
