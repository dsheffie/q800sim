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

#endif
