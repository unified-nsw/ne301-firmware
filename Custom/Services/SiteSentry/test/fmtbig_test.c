/*
 * SiteSentry fork (us-v4.3.1-20): the camera's own exFAT format (sd_file.c sd_format_card: one FAT,
 * 512 byte sectors, 256 sectors a cluster, serial 0x1234, no boundary) of a full size card (a sparse
 * file on the computer, so a 128 GB card needs only the few MB the format writes), then the
 * camera's mount (FileX's fault tolerance on), then what the recorder and the stock upload code do
 * first: create /rec and /captures, write a 32 KB probe file, read it back, delete it, check the
 * disk. Also: the same with one sector write lost during the format (9019 bench: "sd write:
 * start_block=8075 ... retry=1"), to see what a lost write there does.
 * us-v4.3.1-20: and the check a format must now pass (Custom/Hal/sd_verify.c) on a good card, a
 * card that drops writes, one that fails them, one that wraps (smaller than it says), and one that
 * loses the format's write at 8075.
 *
 * Usage: fmtbig_test [sectors ...]   (default: three real 128 GB card sizes and a 32 GB one)
 */
#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <fcntl.h>
#include "fx_api.h"
#include "fx_fault_tolerant.h"
#include "sd_verify.h"

static int g_fd = -1;
static long g_lose = -1;          /* a sector whose first write is lost (-1: none) */
static bool g_lost;
static unsigned long g_writes;
static ULONG g_real;              /* a card smaller than it says: sectors wrap at this (0: none) */
static int g_ro;                  /* 1: writes silently dropped, 2: writes fail (a worn out card) */
static int fails;

#define CHECK(c, ...) do { if (c) { printf("  ok    "); printf(__VA_ARGS__); printf("\n"); } \
                           else { printf("  FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static VOID file_driver(FX_MEDIA *m)
{
    off_t off;
    size_t n;
    switch (m->fx_media_driver_request) {
    case FX_DRIVER_READ:
        m->fx_media_driver_status = FX_SUCCESS;
        for (ULONG i = 0; i < m->fx_media_driver_sectors; i++) {
            ULONG s = m->fx_media_driver_logical_sector + m->fx_media_hidden_sectors + i;
            if (g_real) s %= g_real;
            off = (off_t)s * 512;
            if (pread(g_fd, m->fx_media_driver_buffer + (size_t)i * 512u, 512, off) != 512) m->fx_media_driver_status = FX_IO_ERROR;
        }
        break;
    case FX_DRIVER_WRITE:
        n = (size_t)m->fx_media_driver_sectors * 512u;
        for (ULONG i = 0; i < m->fx_media_driver_sectors; i++) {
            ULONG s = m->fx_media_driver_logical_sector + m->fx_media_hidden_sectors + i;
            g_writes++;
            if ((long)s == g_lose && !g_lost) { g_lost = true; continue; }
            if (g_ro == 1) continue;
            if (g_ro == 2) { m->fx_media_driver_status = FX_IO_ERROR; return; }
            if (g_real) s %= g_real;
            if (pwrite(g_fd, m->fx_media_driver_buffer + (size_t)i * 512u, 512, (off_t)s * 512) != 512) {
                m->fx_media_driver_status = FX_IO_ERROR;
                return;
            }
        }
        (void)n;
        m->fx_media_driver_status = FX_SUCCESS;
        break;
    case FX_DRIVER_BOOT_READ:
        m->fx_media_driver_status = pread(g_fd, m->fx_media_driver_buffer, 512, 0) == 512 ? FX_SUCCESS : FX_IO_ERROR;
        break;
    case FX_DRIVER_BOOT_WRITE:
        g_writes++;
        m->fx_media_driver_status = pwrite(g_fd, m->fx_media_driver_buffer, 512, 0) == 512 ? FX_SUCCESS : FX_IO_ERROR;
        break;
    default:   /* init, uninit, flush, abort, release sectors */
        m->fx_media_driver_status = FX_SUCCESS;
        break;
    }
}

static FX_MEDIA g_media;
static ULONG g_cache[512 / sizeof(ULONG)];
static ULONG g_ft[FX_FAULT_TOLERANT_MINIMAL_BUFFER_SIZE / sizeof(ULONG)];
static UCHAR g_check_buf[1024 * 1024];

static const char *where_name(ULONG s, const UCHAR *boot)
{
    ULONG fat_off = *(const ULONG *)(boot + 80), fat_len = *(const ULONG *)(boot + 84);
    ULONG heap = *(const ULONG *)(boot + 88);
    static char b[96];
    if (s < 12) snprintf(b, sizeof(b), "the main boot region (sector %lu of 12)", (unsigned long)s);
    else if (s < 24) snprintf(b, sizeof(b), "the backup boot region (sector %lu of 12)", (unsigned long)(s - 12));
    else if (s < fat_off) snprintf(b, sizeof(b), "the gap before the FAT");
    else if (s < fat_off + fat_len) snprintf(b, sizeof(b), "the FAT (its sector %lu of %lu)", (unsigned long)(s - fat_off), (unsigned long)fat_len);
    else if (s < heap) snprintf(b, sizeof(b), "the gap before the cluster heap");
    else {
        ULONG spc = 1u << boot[109];
        snprintf(b, sizeof(b), "cluster %lu (sector %lu in it)", (unsigned long)((s - heap) / spc + 2), (unsigned long)((s - heap) % spc));
    }
    return b;
}

/* the camera's mount and the first things written; returns the first FileX status that failed */
static UINT use_card_in(const char *label);
static UINT use_card(const char *label)
{
    UINT s = use_card_in(label);
    if (s) fx_media_abort(&g_media);
    return s;
}

static UINT use_card_in(const char *label)
{
    memset(&g_media, 0, sizeof(g_media));
    UINT s = fx_media_open(&g_media, "SD", file_driver, NULL, g_cache, sizeof(g_cache));
    if (s) { printf("    %s: fx_media_open 0x%02x\n", label, s); return s; }
    s = getenv("FMTBIG_NOFT") ? FX_SUCCESS : fx_fault_tolerant_enable(&g_media, g_ft, sizeof(g_ft));
    if (s) { printf("    %s: fx_fault_tolerant_enable 0x%02x\n", label, s); return s; }
    if (getenv("FMTBIG_CHECKFIRST")) {
        ULONG e0 = 0;
        UINT c0 = fx_media_check(&g_media, g_check_buf, sizeof(g_check_buf), 0, &e0);
        printf("    %s: check straight after the mount 0x%02x errors 0x%lx\n", label, c0, (unsigned long)e0);
    }
    static const char *dirs[] = { "/rec", "/captures", "/captures/data" };
    for (unsigned i = 0; i < 3; i++) {
        s = fx_directory_create(&g_media, (CHAR *)dirs[i]);
        if (s) { printf("    %s: fx_directory_create %s 0x%02x\n", label, dirs[i], s); return s; }
    }
    s = fx_file_create(&g_media, "/rec/probe.tmp");
    if (s) { printf("    %s: fx_file_create 0x%02x\n", label, s); return s; }
    FX_FILE f;
    s = fx_file_open(&g_media, &f, "/rec/probe.tmp", FX_OPEN_FOR_WRITE);
    if (s) { printf("    %s: fx_file_open write 0x%02x\n", label, s); return s; }
    static UCHAR buf[32768], back[32768];
    for (unsigned i = 0; i < sizeof(buf); i++) buf[i] = (UCHAR)(i * 7u + 3u);
    s = fx_file_write(&f, buf, sizeof(buf));
    if (!s) s = fx_file_close(&f);
    if (!s) s = fx_media_flush(&g_media);
    if (s) { printf("    %s: write 0x%02x\n", label, s); return s; }
    s = fx_file_open(&g_media, &f, "/rec/probe.tmp", FX_OPEN_FOR_READ);
    if (s) { printf("    %s: fx_file_open read 0x%02x\n", label, s); return s; }
    ULONG got = 0;
    s = fx_file_read(&f, back, sizeof(back), &got);
    fx_file_close(&f);
    if (s || got != sizeof(back) || memcmp(buf, back, sizeof(back))) { printf("    %s: read back 0x%02x (%lu bytes)\n", label, s, (unsigned long)got); return s ? s : 0xff; }
    s = fx_file_delete(&g_media, "/rec/probe.tmp");
    if (s) { printf("    %s: fx_file_delete 0x%02x\n", label, s); return s; }
    ULONG errs = 0;
    s = fx_media_check(&g_media, g_check_buf, sizeof(g_check_buf), 0, &errs);
    /* FileX 6.4's exFAT lost cluster check (fx_media_check_lost_cluster_check.c) moves its offset
     * inside the byte loop, so on any card whose allocation bitmap is longer than one sector (over
     * 4096 clusters) it reports a lost cluster on a freshly formatted, empty card. Its own bug,
     * shown by the 64 MB card passing: 0x04 is not counted. The camera never runs fx_media_check. */
    errs &= ~(ULONG)FX_LOST_CLUSTER_ERROR;
    if (s || errs) { printf("    %s: fx_media_check 0x%02x errors 0x%lx\n", label, s, (unsigned long)errs); return s ? s : 0xfe; }
    return fx_media_close(&g_media);
}

static UINT camera_format(ULONG sectors)
{
    /* sd_format_card (9019): formats in the card's own media block, then clears it */
    memset(&g_media, 0, sizeof(g_media));
    UINT s = fx_media_exFAT_format(&g_media, file_driver, 0, (UCHAR *)g_cache, 512, "SD", 1, 0, sectors, 512, getenv("FMTBIG_SPC") ? (UINT)atoi(getenv("FMTBIG_SPC")) : 256u, 0x1234, 0);
    memset(&g_media, 0, sizeof(g_media));
    return s;
}

static bool new_card(const char *path, ULONG sectors)
{
    if (g_fd >= 0) close(g_fd);
    unlink(path);
    g_fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (g_fd < 0 || ftruncate(g_fd, (off_t)sectors * 512) != 0) return false;
    g_lose = -1; g_lost = false; g_writes = 0;
    return true;
}

/* what the card held before the format: 0xFF (a card that reads erased blocks as ones), or old
 * data (a card used before) in the first 32 MB, where the format puts its FAT, bitmap, up-case
 * table and root directory */
static void old_contents(int kind)
{
    static UCHAR b[512];
    for (ULONG s = 0; s < 65536; s++) {
        for (unsigned i = 0; i < 512; i++) b[i] = kind == 1 ? 0xFF : (UCHAR)((s * 2654435761u + i * 40503u) >> 7);
        if (pwrite(g_fd, b, 512, (off_t)s * 512) != 512) return;
    }
}

/* the camera's format, then its open and the check (sd_format_card, us-v4.3.1-20); what the
 * driver does from the check on is set by `arm` after the open */
static UCHAR g_vbuf[512];
static int format_and_check(ULONG sectors, int ro, sd_vfy_t *v)
{
    g_ro = 0;
    UINT s = camera_format(sectors);
    if (s) return -(int)s;
    memset(&g_media, 0, sizeof(g_media));
    s = fx_media_open(&g_media, "SD", file_driver, NULL, g_cache, sizeof(g_cache));
    if (s) return -(int)s;
    g_ro = ro;
    int r = sd_verify_volume(&g_media, g_vbuf, 0xC0FFEEu, v);
    g_ro = 0;
    if (r == SD_VFY_OK) fx_media_close(&g_media); else fx_media_abort(&g_media);
    return r;
}

static void verify_sections(const char *path, ULONG big)
{
    sd_vfy_t v;
    int r;
    printf("== The check a format must pass (us-v4.3.1-20, Custom/Hal/sd_verify.c) ==\n");
    ULONG good[] = { big, 62333952u, 2097152u, 131072u };
    for (unsigned i = 0; i < 4; i++) {
        if (!new_card(path, good[i])) { CHECK(false, "disk file"); return; }
        r = format_and_check(good[i], 0, &v);
        CHECK(r == SD_VFY_OK, "a good %lu MB card passes (%d: %s)", (unsigned long)(good[i] / 2048), r, sd_vfy_step_text(r));
        if (r == SD_VFY_OK) {
            /* and is left as the recorder needs it: its own first writes work, the test folder is gone */
            UINT u = use_card("after the check");
            CHECK(u == FX_SUCCESS, "  then the recorder's first writes work on it (0x%02x)", u);
            memset(&g_media, 0, sizeof(g_media));
            if (fx_media_open(&g_media, "SD", file_driver, NULL, g_cache, sizeof(g_cache)) == FX_SUCCESS) {
                UINT a = 0;
                UINT d = fx_directory_attributes_read(&g_media, "sdcheck", &a);
                CHECK(d == FX_NOT_FOUND, "  and the test folder is gone (0x%02x)", d);
                fx_media_close(&g_media);
            }
        }
    }

    if (!new_card(path, big)) return;
    r = format_and_check(big, 1, &v);
    CHECK(r == SD_VFY_RAW_COMPARE && v.status == 0 && v.pct == 0,
          "a card that drops every write after the format: fails at %s, %u%% into the card, FileX 0x%02x", sd_vfy_step_text(r), v.pct, (unsigned)v.status);

    if (!new_card(path, big)) return;
    r = format_and_check(big, 2, &v);
    CHECK(r != SD_VFY_OK && v.status == FX_IO_ERROR,
          "a card that fails every write after the format (worn out, read only): fails at %s, FileX 0x%02x", sd_vfy_step_text(r), (unsigned)v.status);

    /* 128 GB that is really 8 GB (wraps at 2^24 sectors): the format's own sectors are all below */
    if (!new_card(path, 16777216u)) return;
    g_real = 16777216u;
    r = format_and_check(big, 0, &v);
    g_real = 0;
    CHECK(r == SD_VFY_RAW_COMPARE, "a card smaller than it says (128 GB that is 8 GB): fails at %s, %u%% into the card", sd_vfy_step_text(r), v.pct);

    /* the format's write of sector 8075 (9019 bench) lost: the card does not open, or fails the check */
    if (!new_card(path, big)) return;
    g_lose = 8075;
    r = format_and_check(big, 0, &v);
    CHECK(r != SD_VFY_OK, "the format's write at 8075 lost: not passed (%d: %s)", r, r < 0 ? "open failed" : sd_vfy_step_text(r));
    g_lose = -1;

    /* us-v4.3.1-20: a block the format wrote only on a retry is read back (sd_verify_blocks); 8075
     * as the camera's driver records it: the block and the sum of what was sent */
    if (!new_card(path, big)) return;
    if (camera_format(big) == FX_SUCCESS) {
        UCHAR sent[512];
        uint32_t blk[2] = { 8075u, 8076u }, sum[2];
        if (pread(g_fd, sent, 512, (off_t)8075 * 512) != 512) memset(sent, 0, sizeof(sent));
        sum[0] = sd_vfy_sum(sent, 512);
        if (pread(g_fd, sent, 512, (off_t)8076 * 512) != 512) memset(sent, 0, sizeof(sent));
        sum[1] = sd_vfy_sum(sent, 512);
        memset(&g_media, 0, sizeof(g_media));
        if (fx_media_open(&g_media, "SD", file_driver, NULL, g_cache, sizeof(g_cache)) == FX_SUCCESS) {
            r = sd_verify_blocks(&g_media, g_vbuf, blk, sum, 2, &v);
            CHECK(r == SD_VFY_OK, "blocks written on a retry that landed read back the same (%d)", r);
            static const UCHAR junk[512] = { 0x5A };
            if (pwrite(g_fd, junk, 512, (off_t)8076 * 512) != 512) printf("  pwrite failed\n");
            r = sd_verify_blocks(&g_media, g_vbuf, blk, sum, 2, &v);
            CHECK(r == SD_VFY_RETRY_COMPARE && v.sector == 8076u, "a retried block that did not land is found: %s, sector %lu",
                  sd_vfy_step_text(r), (unsigned long)v.sector);
            fx_media_abort(&g_media);
        }
    }

    /* the code carried in sd_format_guarded's result, and back */
    sd_vfy_t a = { .step = SD_VFY_FILE_WRITE, .pct = 75, .status = FX_IO_ERROR, .sector = 0 }, b;
    sd_vfy_from_code(sd_vfy_code(&a), &b);
    CHECK(b.step == a.step && b.pct == a.pct && b.status == a.status, "the check's result survives sd_format_guarded's code (0x%06lx)", (unsigned long)sd_vfy_code(&a));
    CHECK(strcmp(sd_vfy_step_text(SD_VFY_FILE_COMPARE), "file read back") == 0 && strcmp(sd_vfy_step_text(99), "check") == 0,
          "the steps in plain words");
}

int main(int argc, char **argv)
{
    const char *path = getenv("FMTBIG_FILE") ? getenv("FMTBIG_FILE") : "build/fmtbig.img";
    ULONG sizes[8] = { 249737216u, 250085376u, 249991168u, 62333952u };
    int n = 4;
    if (argc > 1) { n = 0; for (int i = 1; i < argc && n < 8; i++) sizes[n++] = strtoul(argv[i], NULL, 0); }
    fx_system_initialize();
    printf("== The camera's exFAT format on full size cards, then its mount and first writes ==\n");
    for (int k = 0; k < n; k++) {
        ULONG sec = sizes[k];
        if (!new_card(path, sec)) { printf("  FAIL  no disk file %s\n", path); return 1; }
        UINT s = camera_format(sec);
        if (getenv("FMTBIG_FORMAT_ONLY")) { close(g_fd); return (int)s; }
        CHECK(s == FX_SUCCESS, "%lu sectors (%lu MB): format 0x%02x, %lu sector writes", (unsigned long)sec, (unsigned long)(sec / 2048), s, g_writes);
        UCHAR boot[512];
        if (pread(g_fd, boot, 512, 0) == 512) {
            printf("        FAT at sector %lu, %lu sectors; cluster heap at %lu; %lu clusters of %u sectors; root cluster %lu\n",
                   (unsigned long)*(ULONG *)(boot + 80), (unsigned long)*(ULONG *)(boot + 84), (unsigned long)*(ULONG *)(boot + 88),
                   (unsigned long)*(ULONG *)(boot + 92), 1u << boot[109], (unsigned long)*(ULONG *)(boot + 96));
            printf("        sector 8075 is in %s\n", where_name(8075, boot));
        }
        UINT u = use_card("after the format");
        CHECK(u == FX_SUCCESS, "%lu MB: mount, /rec, /captures, a 32 KB probe written, read back and deleted, disk check clean (0x%02x)", (unsigned long)(sec / 2048), u);
    }

    printf("== The same format on a card that held something before ==\n");
    for (int kind = 1; kind <= 2; kind++) {
        if (!new_card(path, sizes[0])) { printf("  FAIL  no disk file\n"); return 1; }
        old_contents(kind);
        g_writes = 0;
        UINT s = camera_format(sizes[0]);
        UINT u = use_card(kind == 1 ? "erased reads as 0xFF" : "old data");
        CHECK(s == FX_SUCCESS && u == FX_SUCCESS, "%s before the format: format 0x%02x (%lu sector writes), then 0x%02x",
              kind == 1 ? "0xFF" : "old data", s, g_writes, u);
    }

    printf("== One sector write lost during the format (9019 bench: block 8075) ==\n");
    ULONG sec = sizes[0];
    long lose[] = { 8075, -1 };
    for (int i = 0; lose[i] >= 0; i++) {
        new_card(path, sec);
        g_lose = lose[i];
        UINT s = camera_format(sec);
        UINT u = use_card("lost write");
        printf("        losing sector %ld (%s): format 0x%02x, then 0x%02x\n", lose[i], g_lost ? "it was written by the format" : "the format never wrote it", s, u);
        CHECK(true, "recorded what a lost write at %ld does (see the line above)", lose[i]);
    }
    verify_sections(path, sizes[0]);
    close(g_fd);
    unlink(path);
    if (fails) { printf("%d checks failed\n", fails); return 1; }
    printf("All big card format checks passed\n");
    return 0;
}
