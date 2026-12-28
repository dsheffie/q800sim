/* SPDX-License-Identifier: BSD-3-Clause */
/* Written from the SCSI-2 draft X3T9.2/375R and drive manuals; behavior
 * cross-referenced with QEMU (PROVENANCE.md). */
#ifndef __MODE_PAGE_HH__
#define __MODE_PAGE_HH__

#include <cstdint>

/* Writes one MODE SENSE page (code, length, body) at p, which must be zeroed.
 * Returns its size in bytes, 0 if the device has no such page.
 * disk: a fixed disk, else a CD-ROM.  pc: 0 current, 1 changeable, 2 default. */
uint32_t mode_page(bool disk, uint8_t page, uint8_t pc, uint64_t nblocks,
                   uint32_t block_size, uint8_t *p);

enum class mode_sense_status { ok, invalid_field, saving_not_supported };

/* Builds the parameter data for the MODE SENSE command in cdb.
 * disk: a fixed disk, else a CD-ROM.  out: 1024 zeroed bytes.
 * *len: the full length of the data, 0 on an error.  The caller cuts it to the
 * allocation length and raises the check conditions. */
mode_sense_status mode_sense(bool disk, bool writable, uint64_t nblocks,
                             uint32_t block_size, const uint8_t *cdb,
                             uint8_t *out, uint32_t *len);

#endif
