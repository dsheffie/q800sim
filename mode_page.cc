/* SPDX-License-Identifier: BSD-3-Clause */
/* Written from the SCSI-2 draft X3T9.2/375R and drive manuals; behavior
 * cross-referenced with QEMU (PROVENANCE.md). */
/* Mode pages of a plain SCSI-2 disk and CD-ROM drive.  Layouts are from the
 * SCSI-2 draft, X3T9.2/375R rev 10L; rule names (M..) refer to notes/asc_mode_page.md. */
#include "mode_page.hh"

/* The disk has no real geometry, so claim a round one.  Heads and sectors are
 * fixed and the cylinder count follows from the capacity. */
static const uint32_t HEADS = 8;
static const uint32_t SECTORS_PER_TRACK = 64;
static const uint32_t MAX_CYLINDERS = 0xffffff;
static const uint32_t ROTATION_RPM = 5400;

/* CD sectors pass at 75 per second; a data sector holds 2048 user bytes. */
static const uint32_t CD_SECTORS_PER_SECOND = 75;
static const uint32_t CD_DATA_SECTOR = 2048;

static void put16(uint8_t *p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}

static void put24(uint8_t *p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 16);
  put16(p + 1, v);
}

/* Length byte of each page the device has; 0 for the others. */
static uint8_t page_length(bool disk, uint8_t page) {
  switch(page)
    {
    case 0x01: return disk ? 0x0a : 0x06; /* error recovery */
    case 0x02: return 0x0e;               /* disconnect-reconnect */
    case 0x03: return disk ? 0x16 : 0;    /* format device */
    case 0x04: return disk ? 0x16 : 0;    /* rigid disk geometry */
    case 0x08: return disk ? 0x0a : 0;    /* caching */
    case 0x0a: return disk ? 0x06 : 0;    /* control */
    case 0x0d: return disk ? 0 : 0x06;    /* CD-ROM parameters */
    case 0x0e: return disk ? 0 : 0x0e;    /* CD-ROM audio control */
    default:   return 0;
    }
}

static void disk_body(uint8_t page, uint64_t nblocks, uint32_t block_size, uint8_t *p) {
  /* Round up: a partial last cylinder still has to exist. */
  const uint64_t per_cylinder = HEADS * SECTORS_PER_TRACK;
  uint64_t cylinders = nblocks / per_cylinder + (nblocks % per_cylinder != 0);
  if(cylinders > MAX_CYLINDERS) {
    cylinders = MAX_CYLINDERS;
  }
  const uint32_t cyl = static_cast<uint32_t>(cylinders);

  switch(page)
    {
    case 0x01:
      p[2] = 0xc0;          /* AWRE, ARRE: bad blocks are remapped silently */
      p[3] = 8;             /* read retries */
      p[8] = 8;             /* write retries */
      put16(p + 10, 0xffff); /* recovery time limit, ms: the longest */
      break;
    case 0x03:
      /* All defect-handling fields stay zero: one zone, target-specific spares. */
      put16(p + 10, SECTORS_PER_TRACK);
      put16(p + 12, block_size);
      put16(p + 14, 1);     /* interleave */
      p[20] = 0x40;         /* HSEC: hard sectored; RMB clear: fixed medium */
      break;
    case 0x04:
      put24(p + 2, cyl);
      p[5] = HEADS;
      put24(p + 6, cyl);    /* a start equal to the count means never */
      put24(p + 9, cyl);
      put16(p + 20, ROTATION_RPM);
      break;
    default:
      /* 02h: no limits, the target decides.  08h: writes reach the medium
       * before GOOD (WCE 0) and no prefetch is promised.  0Ah: restricted
       * reordering, no event notification.  All of that is encoded as zero. */
      break;
    }
}

static void cdrom_body(uint8_t page, uint32_t block_size, uint8_t *p) {
  switch(page)
    {
    case 0x01:
      p[3] = 8;             /* read retries; byte 2 zero: full recovery */
      break;
    case 0x0d:
      p[3] = 0x0d;          /* hold the track for 8 minutes */
      put16(p + 4, 60);     /* seconds per minute */
      put16(p + 6, CD_SECTORS_PER_SECOND);
      break;
    case 0x0e:
      {
        /* A disc sector may be served as several smaller blocks. */
        const bool split = block_size != 0 && block_size < CD_DATA_SECTOR;
        const uint32_t blocks_per_sector = split ? CD_DATA_SECTOR / block_size : 1;
        p[2] = 0x04;        /* Immed: PLAY AUDIO completes once started */
        p[5] = 0x80;        /* APRVal, multiplier 1 */
        put16(p + 6, CD_SECTORS_PER_SECOND * blocks_per_sector);
        p[8] = 0x01;        /* port 0 plays channel 0 at full level */
        p[9] = 0xff;
        p[10] = 0x02;       /* port 1 plays channel 1 at full level */
        p[11] = 0xff;
        break;
      }
    default:
      break;
    }
}

uint32_t mode_page(bool disk, uint8_t page, uint8_t pc, uint64_t nblocks,
                   uint32_t block_size, uint8_t *p) {
  const uint8_t length = page_length(disk, page);
  if(length == 0) {
    return 0;
  }
  /* PS (bit 7) stays clear: nothing can be saved. */
  p[0] = page;
  p[1] = length;
  /* In the changeable mask a zero bit is a fixed parameter, so the zeroed
   * body already says that nothing can be changed. */
  if(pc != 1) {
    if(disk) {
      disk_body(page, nblocks, block_size, p);
    }
    else {
      cdrom_body(page, block_size, p);
    }
  }
  return length + 2u;
}

/* The MODE SENSE commands around the pages: X3T9.2/375R rev 10L, 8.2.10, 8.2.11 and
 * 8.3.3; behavior cross-referenced with QEMU. */
static const uint8_t MODE_SENSE_10 = 0x5a;
static const uint8_t CDB1_DBD = 0x08;       /* disable block descriptors */
static const uint8_t PC_SAVED = 3;
static const uint8_t ALL_PAGES = 0x3f;
static const uint8_t DEV_WP = 0x80;         /* table 154, write protected */
static const uint32_t BLOCK_DESC_LEN = 8;

mode_sense_status mode_sense(bool disk, bool writable, uint64_t nblocks,
                             uint32_t block_size, const uint8_t *cdb,
                             uint8_t *out, uint32_t *len) {
  const bool ten = cdb[0] == MODE_SENSE_10;
  const bool dbd = (cdb[1] & CDB1_DBD) != 0;
  const uint8_t pc = cdb[2] >> 6;
  const uint8_t page = cdb[2] & 0x3f;
  const uint32_t header_len = ten ? 8 : 4;
  const uint32_t desc_len = (disk && !dbd && nblocks != 0) ? BLOCK_DESC_LEN : 0;
  const uint8_t dev_specific = (disk && !writable) ? DEV_WP : 0;

  *len = 0;
  if(pc == PC_SAVED) {
    return mode_sense_status::saving_not_supported;
  }

  uint32_t n = header_len;
  if(desc_len != 0) {
    /* Bytes 0 (density) and 4 (reserved) stay 0.  A count of 0 means "all the
     * remaining blocks", so it is also right for a count too big to state. */
    put24(out + n + 1, nblocks <= 0xffffff ? static_cast<uint32_t>(nblocks) : 0);
    put24(out + n + 5, block_size);
    n += desc_len;
  }

  if(page == ALL_PAGES) {
    for(uint8_t p = 1; p < ALL_PAGES; p++) {
      n += mode_page(disk, p, pc, nblocks, block_size, out + n);
    }
    /* Page 0 is vendor-specific, and the one page that goes out of order: last. */
    n += mode_page(disk, 0, pc, nblocks, block_size, out + n);
  }
  else {
    const uint32_t page_len = mode_page(disk, page, pc, nblocks, block_size, out + n);
    if(page_len == 0) {
      return mode_sense_status::invalid_field;
    }
    n += page_len;
  }

  /* The mode data length does not count itself.  Medium type stays 0. */
  if(ten) {
    out[0] = static_cast<uint8_t>((n - 2) >> 8);
    out[1] = static_cast<uint8_t>(n - 2);
    out[3] = dev_specific;
    out[7] = static_cast<uint8_t>(desc_len);
  }
  else {
    /* The one-byte length cannot describe more; 8.2.10 makes this an error. */
    if(n > 256) {
      return mode_sense_status::invalid_field;
    }
    out[0] = static_cast<uint8_t>(n - 1);
    out[2] = dev_specific;
    out[3] = static_cast<uint8_t>(desc_len);
  }
  *len = n;
  return mode_sense_status::ok;
}
