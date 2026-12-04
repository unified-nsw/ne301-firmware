/**
 * @file sd_verify.h
 * @brief SiteSentry fork (us-v4.3.1-20): the check a format must pass before it is "done".
 *
 * Bench, 3 Dec (9019): a 128 GB card formatted without an error from FileX (one write needed a
 * retry), opened, and then the recorder's first folder failed with FileX 0x08; after a restart the
 * card read but would not take a write. A format now counts as done only when the card, opened
 * again, has passed this check:
 *  1. raw: a test pattern written to free sectors spread over the whole card (the first free
 *     cluster, a quarter, half, three quarters, the last cluster, and the first plus each power
 *     of two from 1 GB), all written first, then read back with FileX's cache emptied, so a write
 *     the card dropped, or a card that is smaller than it says (a far sector lands on the first
 *     one), shows as a difference; then cleared;
 *  2. files: a folder made, a file made in it, written, read back and compared, the file and the
 *     folder deleted, the card flushed.
 * Uses FileX only (no HAL, no RTOS): host tested in Custom/Services/SiteSentry/test/fmtbig_test.c.
 * Run it before FileX's fault tolerance is switched on (the raw step writes sectors directly).
 */
#ifndef SD_VERIFY_H
#define SD_VERIFY_H

#include "fx_api.h"
#include "sd_guard.h"   /* the steps and the result (pure, for ss_sdfmt.c) */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** A 32-bit sum of n bytes (FNV-1a), to compare a block read back with what was written. */
uint32_t sd_vfy_sum(const void *p, uint32_t n);

/** us-v4.3.1-20 (9019 bench: the format's write of block 8075 failed its first try on both
 *  formats and only the retry was taken): each block the driver wrote only on a retry is read back
 *  (FileX's cache emptied first) and its sum compared with the sum of what was sent. blocks are
 *  card blocks (FileX's logical sector plus the hidden sectors). On a difference or a read error
 *  *out says SD_VFY_RETRY_COMPARE or SD_VFY_RAW_READ with the sector. */
int sd_verify_blocks(FX_MEDIA *m, UCHAR *buf, const uint32_t *blocks, const uint32_t *sums, uint32_t n, sd_vfy_t *out);

/** The check, on an opened card. buf: 512 bytes (aligned for the card's DMA). seed makes each
 *  run's patterns its own. Returns SD_VFY_OK or the failed step (also in *out). On a failure the
 *  card is left as it is: the caller closes it without writing (fx_media_abort). */
int sd_verify_volume(FX_MEDIA *m, UCHAR *buf, uint32_t seed, sd_vfy_t *out);

#ifdef __cplusplus
}
#endif

#endif /* SD_VERIFY_H */
