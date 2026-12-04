/**
 * @file sd_verify.c
 * @brief SiteSentry fork (us-v4.3.1-20): the check a format must pass. See sd_verify.h.
 */
#include "sd_verify.h"
#include "fx_utility.h"
#include <string.h>

#define VFY_DIR   "sdcheck"
#define VFY_FILE  "sdcheck/probe.bin"

uint32_t sd_vfy_sum(const void *p, uint32_t n)
{
    const UCHAR *b = (const UCHAR *)p;
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

/* 512 bytes that differ for every sector and every run */
static void pattern(UCHAR *b, uint32_t seed, uint32_t where)
{
    uint32_t x = (seed ^ (where * 2654435761u)) | 1u;
    for (unsigned i = 0; i < 512u; i += 4) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        b[i] = (UCHAR)x; b[i + 1] = (UCHAR)(x >> 8); b[i + 2] = (UCHAR)(x >> 16); b[i + 3] = (UCHAR)(x >> 24);
    }
}

static int same(const UCHAR *b, uint32_t seed, uint32_t where)
{
    UCHAR want[16];
    uint32_t x = (seed ^ (where * 2654435761u)) | 1u;
    for (unsigned i = 0; i < 512u; i += 16) {
        for (unsigned j = 0; j < 16u; j += 4) {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            want[j] = (UCHAR)x; want[j + 1] = (UCHAR)(x >> 8); want[j + 2] = (UCHAR)(x >> 16); want[j + 3] = (UCHAR)(x >> 24);
        }
        if (memcmp(b + i, want, 16) != 0) return 0;
    }
    return 1;
}

static int cluster_free(FX_MEDIA *m, ULONG c)
{
#ifdef FX_ENABLE_EXFAT
    if (m->fx_media_FAT_type == FX_exFAT) {
        UCHAR st = 1;
        return _fx_utility_exFAT_cluster_state_get(m, c, &st) == FX_SUCCESS && st == FX_EXFAT_BITMAP_CLUSTER_FREE;
    }
#endif
    ULONG e = 1;
    return _fx_utility_FAT_entry_read(m, c, &e) == FX_SUCCESS && e == FX_FREE_CLUSTER;
}

/* a free cluster at or after `from` (searching at most 4096), 0 for none */
static ULONG free_from(FX_MEDIA *m, ULONG from)
{
    ULONG last = m->fx_media_total_clusters + 1u;   /* clusters are numbered from 2 */
    for (ULONG c = from, n = 0; c <= last && n < 4096u; c++, n++) if (cluster_free(m, c)) return c;
    return 0;
}

/* the same, searching backwards from `from` */
static ULONG free_back(FX_MEDIA *m, ULONG from)
{
    for (ULONG c = from, n = 0; c >= 2u && n < 4096u; c--, n++) if (cluster_free(m, c)) return c;
    return 0;
}

static int fail(sd_vfy_t *o, int step, UINT st)
{
    o->step = (uint8_t)step;
    o->status = st;
    return step;
}

/* the clusters tested: the first free one, a quarter, half, three quarters and the last of the
 * card, and the first one plus every power of two sectors (1 GB and up) that fits: a card that is
 * smaller than it says usually wraps at a power of two, so one of those lands on the first one */
static unsigned raw_points(FX_MEDIA *m, ULONG *cl, uint8_t *pct)
{
    ULONG total = m->fx_media_total_clusters;
    ULONG spc = m->fx_media_sectors_per_cluster;
    unsigned n = 0;
    ULONG first = free_from(m, 2u);
    if (!first) return 0;
    cl[n++] = first;
    ULONG q[3] = { 2u + total / 4u, 2u + total / 2u, 2u + (total / 4u) * 3u };
    for (unsigned i = 0; i < 3u; i++) { ULONG c = free_from(m, q[i]); if (!c) return 0; cl[n++] = c; }
    ULONG last = free_back(m, total + 1u);
    if (!last) return 0;
    cl[n++] = last;
    for (unsigned k = 21; k < 32u && n < SD_VFY_RAW_MAX; k++) {   /* 2^21 sectors: 1 GB */
        ULONG step = (ULONG)(1u << k) / spc;
        if (!step || (1u << k) % spc) continue;
        if (first + step > total + 1u || first + step < first) break;
        if (cluster_free(m, first + step)) cl[n++] = first + step;   /* in use: not tested */
    }
    for (unsigned i = 0; i < n; i++) pct[i] = (uint8_t)((uint64_t)(cl[i] - 2u) * 100u / total);
    return n;
}

static int raw_check(FX_MEDIA *m, UCHAR *buf, uint32_t seed, sd_vfy_t *o)
{
    ULONG total = m->fx_media_total_clusters;
    ULONG spc = m->fx_media_sectors_per_cluster;
    if (total < 8u || spc == 0) return fail(o, SD_VFY_NO_SPACE, FX_SUCCESS);
    ULONG cl[SD_VFY_RAW_MAX];
    uint8_t pct[SD_VFY_RAW_MAX];
    unsigned np = raw_points(m, cl, pct);
    if (np < SD_VFY_RAW_POINTS) return fail(o, SD_VFY_NO_SPACE, FX_SUCCESS);
    /* the last sector of each cluster: all written before any is read back */
    ULONG sec[SD_VFY_RAW_MAX];
    for (unsigned i = 0; i < np; i++) {
        sec[i] = m->fx_media_data_sector_start + (cl[i] - 2u) * spc + spc - 1u;
        o->pct = pct[i];
        o->sector = sec[i];
        pattern(buf, seed, sec[i]);
        UINT st = fx_media_write(m, sec[i], buf);
        if (st != FX_SUCCESS) return fail(o, SD_VFY_RAW_WRITE, st);
    }
    o->pct = 0;
    o->sector = 0;
    UINT st = fx_media_flush(m);
    if (st == FX_SUCCESS) st = fx_media_cache_invalidate(m);
    if (st != FX_SUCCESS) return fail(o, SD_VFY_FLUSH, st);
    for (unsigned i = 0; i < np; i++) {
        o->pct = pct[i];
        o->sector = sec[i];
        memset(buf, 0, 512);
        st = fx_media_read(m, sec[i], buf);
        if (st != FX_SUCCESS) return fail(o, SD_VFY_RAW_READ, st);
        if (!same(buf, seed, sec[i])) return fail(o, SD_VFY_RAW_COMPARE, FX_SUCCESS);
    }
    /* cleared again (free space; tidy, not needed) */
    memset(buf, 0, 512);
    for (unsigned i = 0; i < np; i++) {
        o->pct = pct[i];
        o->sector = sec[i];
        st = fx_media_write(m, sec[i], buf);
        if (st != FX_SUCCESS) return fail(o, SD_VFY_RAW_WRITE, st);
    }
    o->pct = 0;
    o->sector = 0;
    st = fx_media_flush(m);
    if (st != FX_SUCCESS) return fail(o, SD_VFY_FLUSH, st);
    return SD_VFY_OK;
}

static int file_check(FX_MEDIA *m, UCHAR *buf, uint32_t seed, sd_vfy_t *o)
{
    static FX_FILE f;   /* one format at a time (the card's lock is held); off the task's stack */
    UINT st;
    memset(&f, 0, sizeof(f));
    /* a test folder left by a check cut short goes first */
    (void)fx_file_delete(m, VFY_FILE);
    (void)fx_directory_delete(m, VFY_DIR);
    st = fx_directory_create(m, VFY_DIR);
    if (st != FX_SUCCESS) return fail(o, SD_VFY_DIR_CREATE, st);
    st = fx_file_create(m, VFY_FILE);
    if (st != FX_SUCCESS) return fail(o, SD_VFY_FILE_CREATE, st);
    st = fx_file_open(m, &f, VFY_FILE, FX_OPEN_FOR_WRITE);
    if (st != FX_SUCCESS) return fail(o, SD_VFY_FILE_CREATE, st);
    for (uint32_t i = 0; i < SD_VFY_FILE_BLOCKS; i++) {
        pattern(buf, seed ^ 0x5A5A5A5Au, i);
        st = fx_file_write(&f, buf, 512);
        if (st != FX_SUCCESS) { (void)fx_file_close(&f); return fail(o, SD_VFY_FILE_WRITE, st); }
    }
    st = fx_file_close(&f);
    if (st != FX_SUCCESS) return fail(o, SD_VFY_FILE_WRITE, st);
    st = fx_media_flush(m);
    if (st == FX_SUCCESS) st = fx_media_cache_invalidate(m);
    if (st != FX_SUCCESS) return fail(o, SD_VFY_FLUSH, st);
    memset(&f, 0, sizeof(f));
    st = fx_file_open(m, &f, VFY_FILE, FX_OPEN_FOR_READ);
    if (st != FX_SUCCESS) return fail(o, SD_VFY_FILE_READ, st);
    for (uint32_t i = 0; i < SD_VFY_FILE_BLOCKS; i++) {
        ULONG got = 0;
        memset(buf, 0, 512);
        st = fx_file_read(&f, buf, 512, &got);
        if (st != FX_SUCCESS || got != 512u) {
            (void)fx_file_close(&f);
            return fail(o, SD_VFY_FILE_READ, st != FX_SUCCESS ? st : FX_END_OF_FILE);
        }
        if (!same(buf, seed ^ 0x5A5A5A5Au, i)) { (void)fx_file_close(&f); return fail(o, SD_VFY_FILE_COMPARE, FX_SUCCESS); }
    }
    (void)fx_file_close(&f);
    st = fx_file_delete(m, VFY_FILE);
    if (st != FX_SUCCESS) return fail(o, SD_VFY_FILE_DELETE, st);
    st = fx_directory_delete(m, VFY_DIR);
    if (st != FX_SUCCESS) return fail(o, SD_VFY_DIR_DELETE, st);
    st = fx_media_flush(m);
    if (st != FX_SUCCESS) return fail(o, SD_VFY_FLUSH, st);
    return SD_VFY_OK;
}

int sd_verify_volume(FX_MEDIA *m, UCHAR *buf, uint32_t seed, sd_vfy_t *out)
{
    sd_vfy_t local;
    sd_vfy_t *o = out ? out : &local;
    memset(o, 0, sizeof(*o));
    if (!m || !buf) return fail(o, SD_VFY_RAW_WRITE, FX_PTR_ERROR);
    int r = raw_check(m, buf, seed, o);
    if (r != SD_VFY_OK) return r;
    o->pct = 0;
    o->sector = 0;
    return file_check(m, buf, seed, o);
}

int sd_verify_blocks(FX_MEDIA *m, UCHAR *buf, const uint32_t *blocks, const uint32_t *sums, uint32_t n, sd_vfy_t *out)
{
    sd_vfy_t local;
    sd_vfy_t *o = out ? out : &local;
    memset(o, 0, sizeof(*o));
    if (!n) return SD_VFY_OK;
    if (!m || !buf || !blocks || !sums) return fail(o, SD_VFY_RAW_READ, FX_PTR_ERROR);
    UINT st = fx_media_cache_invalidate(m);
    if (st != FX_SUCCESS) return fail(o, SD_VFY_FLUSH, st);
    for (uint32_t i = 0; i < n; i++) {
        o->sector = blocks[i];
        if (blocks[i] < m->fx_media_hidden_sectors) return fail(o, SD_VFY_RETRY_COMPARE, FX_SECTOR_INVALID);
        memset(buf, 0, 512);
        st = fx_media_read(m, blocks[i] - m->fx_media_hidden_sectors, buf);
        if (st != FX_SUCCESS) return fail(o, SD_VFY_RAW_READ, st);
        if (sd_vfy_sum(buf, 512) != sums[i]) return fail(o, SD_VFY_RETRY_COMPARE, FX_SUCCESS);
    }
    o->sector = 0;
    return SD_VFY_OK;
}
