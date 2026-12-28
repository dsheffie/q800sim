/* The Quadra 800 ESP (see esp.hh): qemu 8.2 hw/scsi/esp.c for a host without
 * a DMA engine, function for function. ss10sim's port supplied the shared
 * state machine; the pseudo-DMA paths (pdma callbacks, DRQ) follow qemu's
 * handling of dma_memory_read == NULL. qemu's esp.c is under the MIT license:
 * THIRD_PARTY.md. */
#include <algorithm>
#include <cstdio>
#include <cstring>
#include "esp.hh"

enum : uint8_t {
  ESP_TCLO = 0x0, ESP_TCMID = 0x1, ESP_FIFO = 0x2, ESP_CMD = 0x3, ESP_RSTAT = 0x4, ESP_WBUSID = 0x4,
  ESP_RINTR = 0x5, ESP_RSEQ = 0x6, ESP_RFLAGS = 0x7, ESP_WSYNO = 0x7, ESP_CFG1 = 0x8, ESP_WCCF = 0x9,
  ESP_WTEST = 0xa, ESP_CFG2 = 0xb, ESP_CFG3 = 0xc, ESP_RES3 = 0xd, ESP_TCHI = 0xe, ESP_RES4 = 0xf,
  CMD_DMA = 0x80, CMD_CMD = 0x7f,
  CMD_NOP = 0x00, CMD_FLUSH = 0x01, CMD_RESET = 0x02, CMD_BUSRESET = 0x03, CMD_TI = 0x10,
  CMD_ICCS = 0x11, CMD_MSGACC = 0x12, CMD_PAD = 0x18, CMD_SATN = 0x1a, CMD_RSTATN = 0x1b,
  CMD_SEL = 0x41, CMD_SELATN = 0x42, CMD_SELATNS = 0x43, CMD_ENSEL = 0x44, CMD_DISSEL = 0x45,
  STAT_DO = 0x00, STAT_DI = 0x01, STAT_CD = 0x02, STAT_ST = 0x03, STAT_MO = 0x06, STAT_MI = 0x07,
  STAT_PIO_MASK = 0x06, STAT_TC = 0x10, STAT_INT = 0x80,
  BUSID_DID = 0x07, INTR_IL = 0x40, INTR_FC = 0x08, INTR_BS = 0x10, INTR_DC = 0x20, INTR_RST = 0x80,
  SEQ_0 = 0x0, SEQ_MO = 0x1, SEQ_CD = 0x4, CFG1_RESREPT = 0x40, TCHI_FAS100A = 0x4
};
static const uint32_t ESP_FIFO_SZ = 16, ESP_CMDFIFO_SZ = 32;

static void fifo_push(std::vector<uint8_t> &f, uint32_t cap, uint8_t v) {
  if (f.size() < cap) f.push_back(v);   /* an overrun is dropped */
}
static uint8_t fifo_pop(std::vector<uint8_t> &f) {
  if (f.empty()) return 0;
  uint8_t v = f.front();
  f.erase(f.begin());
  return v;
}
static uint32_t fifo_pop_buf(std::vector<uint8_t> &f, uint8_t *dst, uint32_t n) {
  n = std::min<uint32_t>(n, (uint32_t)f.size());
  if (dst) std::copy(f.begin(), f.begin() + n, dst);
  f.erase(f.begin(), f.begin() + n);
  return n;
}

void esp_t::raise_irq() {
  if (!(rregs[ESP_RSTAT] & STAT_INT)) {
    rregs[ESP_RSTAT] |= STAT_INT;
    irq = true;
    if (irq_out) irq_out(true);
  }
}
void esp_t::lower_irq() {
  if (rregs[ESP_RSTAT] & STAT_INT) {
    rregs[ESP_RSTAT] &= ~STAT_INT;
    irq = false;
    if (irq_out) irq_out(false);
  }
}
void esp_t::raise_drq() { drq = true; if (drq_out) drq_out(true); }
void esp_t::lower_drq() { drq = false; if (drq_out) drq_out(false); }

uint32_t esp_t::get_tc() const { return rregs[ESP_TCLO] | (rregs[ESP_TCMID] << 8) | (rregs[ESP_TCHI] << 16); }
void esp_t::set_tc(uint32_t v) {
  rregs[ESP_TCLO] = (uint8_t)v;
  rregs[ESP_TCMID] = (uint8_t)(v >> 8);
  rregs[ESP_TCHI] = (uint8_t)(v >> 16);
}

int esp_t::select() {
  uint32_t target = wregs[ESP_WBUSID] & BUSID_DID;
  ti_size = 0;
  fifo.clear();
  if (!scsi[target]) {                    /* selection timeout */
    cur_tgt = -1;
    connected = false;
    rregs[ESP_RSTAT] = 0;
    rregs[ESP_RINTR] = INTR_DC;
    rregs[ESP_RSEQ] = SEQ_0;
    if (sel_timeout_model && now) {
      uint32_t stimreg = wregs[ESP_RINTR] ? wregs[ESP_RINTR] : 0x100, ccf = (wregs[ESP_WCCF] & 7) ? (wregs[ESP_WCCF] & 7) : 8;
      sel_due = now() + (uint64_t)stimreg * 8192 * ccf * 40;
    } else {
      raise_irq();
    }
    return -1;
  }
  cur_tgt = (int32_t)target;
  connected = true;
  identified = false;
  rregs[ESP_RINTR] |= INTR_FC;
  rregs[ESP_RSEQ] = SEQ_CD;
  return 0;
}

int32_t esp_t::get_cmd(uint32_t maxlen) {
  uint8_t buf[ESP_CMDFIFO_SZ];
  if (req_active) req_cancel();
  if (dma) {
    /* no DMA engine: the message/command bytes come through the PDMA window */
    if (std::min(get_tc(), maxlen) == 0) return 0;
    if (select() < 0) { cmdfifo.clear(); return -1; }
    raise_drq();
    cmdfifo.clear();
    return 0;
  }
  uint32_t dmalen = std::min<uint32_t>((uint32_t)fifo.size(), maxlen);
  if (dmalen == 0) return 0;
  uint32_t n = fifo_pop_buf(fifo, buf, dmalen);
  n = std::min<uint32_t>(ESP_CMDFIFO_SZ - (uint32_t)cmdfifo.size(), n);
  cmdfifo.insert(cmdfifo.end(), buf, buf + n);
  if (select() < 0) { cmdfifo.clear(); return -1; }
  return (int32_t)dmalen;
}

void esp_t::do_command_phase() {
  uint32_t cmdlen = (uint32_t)cmdfifo.size();
  if (cmdlen == 0 || cur_tgt < 0) return;
  uint8_t buf[ESP_CMDFIFO_SZ] = {0};
  fifo_pop_buf(cmdfifo, buf, cmdlen);
  req_active = true;
  req_sent = false;
  async_len = 0;
  uint32_t l = identified ? lun : (uint32_t)(buf[1] >> 5);
  int32_t datalen = scsi[cur_tgt]->send(l, buf, cmdlen, req);
  if (datalen == 0) command_complete();
  ti_size = datalen;
  cmdfifo.clear();
  if (datalen != 0) {
    rregs[ESP_RSTAT] = STAT_TC;
    rregs[ESP_RSEQ] = SEQ_CD;
    ti_cmd = 0;
    set_tc(0);
    if (datalen > 0) {
      data_in_ready = false;
      rregs[ESP_RSTAT] |= STAT_DI;
    } else {
      rregs[ESP_RSTAT] |= STAT_DO;
      rregs[ESP_RINTR] |= INTR_BS | INTR_FC;
      raise_irq();
    }
    req_continue();
  }
}

void esp_t::do_message_phase() {
  if (cmdfifo_cdb_offset) {
    uint8_t message = fifo_pop(cmdfifo);
    lun = message & 7;                    /* IDENTIFY */
    identified = true;
    cmdfifo_cdb_offset--;
  }
  if (cmdfifo_cdb_offset) {               /* extended messages are ignored */
    uint32_t len = std::min<uint32_t>(cmdfifo_cdb_offset, (uint32_t)cmdfifo.size());
    fifo_pop_buf(cmdfifo, nullptr, len);
    cmdfifo_cdb_offset = 0;
  }
}

void esp_t::do_cmd_phase() {
  do_message_phase();
  do_command_phase();
}

void esp_t::handle_satn() {
  pdma_cb = PDMA_SATN;
  int32_t cmdlen = get_cmd(ESP_CMDFIFO_SZ);
  if (cmdlen > 0) {
    cmdfifo_cdb_offset = 1;
    do_cmd = false;
    do_cmd_phase();
  } else if (cmdlen == 0) {
    do_cmd = true;
    rregs[ESP_RSEQ] = SEQ_CD;
    rregs[ESP_RSTAT] = STAT_CD;
  }
}

void esp_t::handle_s_without_atn() {
  pdma_cb = PDMA_SEL;
  int32_t cmdlen = get_cmd(ESP_CMDFIFO_SZ);
  if (cmdlen > 0) {
    cmdfifo_cdb_offset = 0;
    do_cmd = false;
    do_cmd_phase();
  } else if (cmdlen == 0) {
    do_cmd = true;
    rregs[ESP_RSEQ] = SEQ_CD;
    rregs[ESP_RSTAT] = STAT_CD;
  }
}

void esp_t::handle_satn_stop() {
  pdma_cb = PDMA_SATNS;
  int32_t cmdlen = get_cmd(1);
  if (cmdlen > 0) {
    do_cmd = true;
    cmdfifo_cdb_offset = 1;
    rregs[ESP_RSTAT] = STAT_MO;
    rregs[ESP_RINTR] |= INTR_BS | INTR_FC;
    rregs[ESP_RSEQ] = SEQ_MO;
    raise_irq();
  } else if (cmdlen == 0) {
    do_cmd = true;
    rregs[ESP_RSEQ] = SEQ_MO;
    rregs[ESP_RSTAT] = STAT_MO;
  }
}

/* status and message in (COMMAND COMPLETE), through the FIFO */
void esp_t::write_response() {
  fifo.clear();
  fifo_push(fifo, ESP_FIFO_SZ, status);
  fifo_push(fifo, ESP_FIFO_SZ, 0);
  if (dma) {
    pdma_cb = PDMA_WRITE_RESPONSE;
    raise_drq();
    return;
  }
  rregs[ESP_RFLAGS] = 2;
  raise_irq();
}

void esp_t::write_response_done() {
  rregs[ESP_RSTAT] = STAT_TC | STAT_ST;
  rregs[ESP_RINTR] |= INTR_BS | INTR_FC;
  rregs[ESP_RSEQ] = SEQ_CD;
  raise_irq();
}

void esp_t::dma_done() {
  rregs[ESP_RSTAT] |= STAT_TC;
  rregs[ESP_RINTR] |= INTR_BS;
  rregs[ESP_RFLAGS] = 0;
  set_tc(0);
  raise_irq();
}

void esp_t::do_dma() {
  bool to_device = (rregs[ESP_RSTAT] & 7) == STAT_DO;
  uint32_t len = get_tc();
  if (do_cmd) {                           /* message out / command bytes via PDMA */
    pdma_cb = PDMA_DO_DMA;
    raise_drq();
    return;
  }
  if (!req_active || async_len == 0) return;   /* defer until data is available */
  len = std::min(len, async_len);
  if (to_device) {
    pdma_cb = PDMA_DO_DMA;
    raise_drq();
    return;
  }
  /* data in: page the device's data into the FIFO for the CPU */
  if (!fifo.empty()) set_tc(get_tc() - (uint32_t)fifo.size());
  len = std::min<uint32_t>(len, ESP_FIFO_SZ - (uint32_t)fifo.size());
  fifo.insert(fifo.end(), req.buf.begin() + async_off, req.buf.begin() + async_off + len);
  async_off += len;
  async_len -= len;
  ti_size -= (int32_t)len;
  set_tc(get_tc() - len);
  pdma_cb = PDMA_DO_DMA;
  raise_drq();
  rregs[ESP_RSTAT] |= STAT_TC;
}

/* after each PDMA access: move the next piece between the FIFO and the request */
void esp_t::do_dma_pdma_cb() {
  bool to_device = (rregs[ESP_RSTAT] & 7) == STAT_DO;
  if (do_cmd) {
    ti_size = 0;
    if ((rregs[ESP_RSTAT] & 7) == STAT_CD) {
      if (cmdfifo_cdb_offset == cmdfifo.size()) return;   /* no command yet */
      do_cmd = false;
      do_cmd_phase();
    } else {                              /* extra message out bytes: then the command phase */
      cmdfifo_cdb_offset = (uint32_t)cmdfifo.size();
      rregs[ESP_RSTAT] = (uint8_t)((rregs[ESP_RSTAT] & ~7) | STAT_CD);
      rregs[ESP_RSEQ] = SEQ_CD;
      rregs[ESP_RINTR] |= INTR_BS;
      raise_irq();
    }
    return;
  }
  if (!req_active) return;
  if (to_device) {
    uint32_t len = std::min<uint32_t>(async_len, ESP_FIFO_SZ);
    len = std::min<uint32_t>(len, (uint32_t)fifo.size());
    uint32_t n = fifo_pop_buf(fifo, req.buf.data() + async_off, len);
    async_off += n;
    async_len -= n;
    ti_size += (int32_t)n;
    if (async_len == 0) {
      req_continue();
      return;
    }
    if (get_tc() == 0) {
      lower_drq();
      dma_done();
    }
    return;
  }
  if (async_len == 0) {                   /* the SCSI layer has the rest */
    req_continue();
    data_in_ready = false;
    return;
  }
  if (get_tc() != 0) {                    /* refill the FIFO */
    uint32_t len = std::min(async_len, get_tc());
    len = std::min<uint32_t>(len, ESP_FIFO_SZ - (uint32_t)fifo.size());
    fifo.insert(fifo.end(), req.buf.begin() + async_off, req.buf.begin() + async_off + len);
    async_off += len;
    async_len -= len;
    ti_size -= (int32_t)len;
    set_tc(get_tc() - len);
    if (get_tc() == 0) rregs[ESP_RSTAT] |= STAT_TC;
    return;
  }
  lower_drq();                            /* a partially filled buffer: complete now */
  dma_done();
}

void esp_t::run_pdma_cb() {
  switch (pdma_cb) {
    case PDMA_SATN:
      if (!get_tc() && !cmdfifo.empty()) { cmdfifo_cdb_offset = 1; do_cmd = false; do_cmd_phase(); }
      break;
    case PDMA_SEL:
      if (!get_tc() && !cmdfifo.empty()) { cmdfifo_cdb_offset = 0; do_cmd = false; do_cmd_phase(); }
      break;
    case PDMA_SATNS:
      if (!get_tc() && !cmdfifo.empty()) {
        do_cmd = true;
        cmdfifo_cdb_offset = 1;
        rregs[ESP_RSTAT] = STAT_MO;
        rregs[ESP_RINTR] |= INTR_BS | INTR_FC;
        rregs[ESP_RSEQ] = SEQ_MO;
        raise_irq();
      }
      break;
    case PDMA_WRITE_RESPONSE: write_response_done(); break;
    case PDMA_DO_DMA: do_dma_pdma_cb(); break;
    case PDMA_NONE: break;
  }
}

void esp_t::do_nodma() {
  bool to_device = (rregs[ESP_RSTAT] & 7) == STAT_DO;
  if (do_cmd) {
    ti_size = 0;
    if ((rregs[ESP_RSTAT] & 7) == STAT_CD) {
      if (cmdfifo_cdb_offset == cmdfifo.size()) return;
      do_cmd = false;
      do_cmd_phase();
    } else {
      cmdfifo_cdb_offset = (uint32_t)cmdfifo.size();
      rregs[ESP_RSTAT] = STAT_TC | STAT_CD;
      rregs[ESP_RSEQ] = SEQ_CD;
      rregs[ESP_RINTR] |= INTR_BS;
      raise_irq();
    }
    return;
  }
  if (!req_active || async_len == 0) return;
  if (to_device) {
    uint32_t len = std::min<uint32_t>(async_len, ESP_FIFO_SZ);
    len = std::min<uint32_t>(len, (uint32_t)fifo.size());
    fifo_pop_buf(fifo, req.buf.data() + async_off, len);
    async_off += len;
    async_len -= len;
    ti_size += (int32_t)len;
  } else if (fifo.empty()) {
    fifo.push_back(req.buf[async_off]);
    async_off++;
    async_len--;
    ti_size--;
  }
  if (async_len == 0) {
    req_continue();
    return;
  }
  rregs[ESP_RINTR] |= INTR_BS;
  raise_irq();
}

void esp_t::req_cancel() {
  req_active = false;
  cur_tgt = -1;
  async_len = 0;
}

void esp_t::req_continue() {
  if (!req_active) return;
  if (!req_sent && !req.buf.empty()) {
    req_sent = true;
    async_off = 0;
    transfer_data((uint32_t)req.buf.size());
    return;
  }
  if (cur_tgt >= 0 && scsi[cur_tgt] && ti_size <= 0 && (rregs[ESP_RSTAT] & 7) == STAT_DO)
    scsi[cur_tgt]->finish_out(req);
  command_complete();
}

void esp_t::command_complete() {
  bool to_device = (rregs[ESP_RSTAT] & 7) == STAT_DO;
  if (dma || to_device) ti_size = 0;      /* non-DMA data in leaves its last byte in the FIFO */
  async_len = 0;
  status = req.status;
  if (ti_size == 0) {
    rregs[ESP_RSTAT] = STAT_TC | STAT_ST;
    dma_done();
  }
  req_active = false;
  cur_tgt = -1;
}

void esp_t::transfer_data(uint32_t len) {
  bool to_device = (rregs[ESP_RSTAT] & 7) == STAT_DO;
  uint32_t dmalen = get_tc();
  async_len = len;
  if (!to_device && !data_in_ready) {     /* the first data in: command completion */
    data_in_ready = true;
    rregs[ESP_RSTAT] |= STAT_TC;
    rregs[ESP_RINTR] |= INTR_BS;
    raise_irq();
  }
  if (ti_cmd == 0) return;                /* the next TI moves it */
  if (ti_cmd == (CMD_TI | CMD_DMA)) {
    if (dmalen) do_dma();
    else if (ti_size <= 0) { dma_done(); lower_drq(); }
  } else if (ti_cmd == CMD_TI) {
    do_nodma();
  }
}

void esp_t::handle_ti() {
  ti_cmd = rregs[ESP_CMD];
  if (dma) {
    rregs[ESP_RSTAT] &= ~STAT_TC;
    do_dma();
  } else {
    do_nodma();
  }
}

void esp_t::hard_reset() {
  memset(rregs, 0, sizeof rregs);
  memset(wregs, 0, sizeof wregs);
  tchi_written = false;
  ti_size = 0;
  async_len = 0;
  fifo.clear();
  cmdfifo.clear();
  dma = false;
  do_cmd = false;
  pdma_cb = PDMA_NONE;
  rregs[ESP_CFG1] = 7;
}

void esp_t::soft_reset() {
  sel_due = UINT64_MAX;
  connected = false;
  irq = false;
  if (irq_out) irq_out(false);
  lower_drq();
  hard_reset();
}

void esp_t::bus_reset() {
  connected = false;
  for (scsi_dev_t *d : scsi)
    if (d) d->reset();
}

uint8_t esp_t::read(uint32_t reg) {
  uint8_t v;
  switch (reg) {
    case ESP_FIFO:
      if ((rregs[ESP_RSTAT] & 7) == STAT_DI) {
        if (ti_size) do_nodma();
        else rregs[ESP_RSTAT] = STAT_TC | STAT_ST;   /* the last byte: status phase */
      }
      rregs[ESP_FIFO] = fifo_pop(fifo);
      v = rregs[ESP_FIFO];
      break;
    case ESP_RINTR:
      v = rregs[ESP_RINTR];
      rregs[ESP_RINTR] = 0;
      rregs[ESP_RSTAT] &= ~STAT_TC;
      lower_irq();
      break;
    case ESP_TCHI:
      v = tchi_written ? rregs[ESP_TCHI] : TCHI_FAS100A;
      break;
    case ESP_RFLAGS:
      v = (uint8_t)fifo.size();
      break;
    default:
      v = rregs[reg];
      break;
  }
  return v;
}

void esp_t::write(uint32_t reg, uint8_t v) {
  switch (reg) {
    case ESP_TCHI:
      tchi_written = true;
      /* fall through */
    case ESP_TCLO: case ESP_TCMID:
      rregs[ESP_RSTAT] &= ~STAT_TC;
      break;
    case ESP_FIFO:
      if (do_cmd) {
        fifo_push(cmdfifo, ESP_CMDFIFO_SZ, v);
        if (rregs[ESP_CMD] == CMD_TI) {
          rregs[ESP_RINTR] |= INTR_BS;
          raise_irq();
        }
      } else {
        fifo_push(fifo, ESP_FIFO_SZ, v);
      }
      break;
    case ESP_CMD:
      rregs[reg] = v;
      if (v & CMD_DMA) {
        dma = true;
        uint32_t stc = wregs[ESP_TCLO] | (wregs[ESP_TCMID] << 8) | (wregs[ESP_TCHI] << 16);
        set_tc(stc == 0 ? 0x10000 : stc);
      } else {
        dma = false;
      }
      if (sel_timeout_model && !connected) {
        uint8_t c = v & CMD_CMD;
        if (c == CMD_TI || c == CMD_ICCS || c == CMD_MSGACC || c == CMD_PAD || c == CMD_SATN || c == CMD_RSTATN) {
          rregs[ESP_RINTR] |= INTR_IL;
          raise_irq();
          break;
        }
      }
      switch (v & CMD_CMD) {
        case CMD_NOP: break;
        case CMD_FLUSH: fifo.clear(); break;
        case CMD_RESET: soft_reset(); break;
        case CMD_BUSRESET:
          bus_reset();
          if (!(wregs[ESP_CFG1] & CFG1_RESREPT)) {
            rregs[ESP_RINTR] |= INTR_RST;
            raise_irq();
          }
          break;
        case CMD_TI: handle_ti(); break;
        case CMD_ICCS:
          write_response();
          rregs[ESP_RINTR] |= INTR_FC;
          rregs[ESP_RSTAT] |= STAT_MI;
          break;
        case CMD_MSGACC:
          connected = false;
          rregs[ESP_RINTR] |= INTR_DC;
          rregs[ESP_RSEQ] = 0;
          rregs[ESP_RFLAGS] = 0;
          raise_irq();
          break;
        case CMD_PAD:
          rregs[ESP_RSTAT] = STAT_TC;
          rregs[ESP_RINTR] |= INTR_FC;
          rregs[ESP_RSEQ] = 0;
          break;
        case CMD_SATN: case CMD_RSTATN: break;
        case CMD_SEL: handle_s_without_atn(); break;
        case CMD_SELATN: handle_satn(); break;
        case CMD_SELATNS: handle_satn_stop(); break;
        case CMD_ENSEL: rregs[ESP_RINTR] = 0; break;
        case CMD_DISSEL: rregs[ESP_RINTR] = 0; raise_irq(); break;
        default: fprintf(stderr, "esp: unhandled command 0x%02x\n", v); break;
      }
      break;
    case ESP_WBUSID: case ESP_RINTR: case ESP_RSEQ: case ESP_WSYNO:
      break;
    case ESP_CFG1: case ESP_CFG2: case ESP_CFG3: case ESP_RES3: case ESP_RES4:
      rregs[reg] = v;
      break;
    case ESP_WCCF: case ESP_WTEST:
      break;
    default:
      return;
  }
  wregs[reg] = v;
}

/* the pseudo-DMA window: bytes or big-endian words */
uint32_t esp_t::pdma_read(int size) {
  uint32_t v = 0;
  for (int i = 0; i < size; i++) {
    uint8_t b = do_cmd ? fifo_pop(cmdfifo) : fifo_pop(fifo);
    v = (v << 8) | b;
  }
  if (fifo.size() < 2) run_pdma_cb();
  return v;
}

void esp_t::pdma_write(int size, uint32_t v) {
  for (int i = size - 1; i >= 0; i--) {
    uint32_t dmalen = get_tc();
    if (dmalen == 0) break;
    uint8_t b = (uint8_t)(v >> (8 * i));
    if (do_cmd) fifo_push(cmdfifo, ESP_CMDFIFO_SZ, b);
    else fifo_push(fifo, ESP_FIFO_SZ, b);
    set_tc(dmalen - 1);
  }
  run_pdma_cb();
}
