/*
 * SiteSentry fork (us-v4.3.1-14): host-side tests only. Damaged SD cards against the camera's own
 * FileX (Middlewares/ST/filex), built for the computer twice: as 9013 and 9014 build it (exFAT,
 * fault tolerance compiled in and turned on at every open) and as 9012 and stock build it (no
 * fault tolerance). Each damaged card is opened and then used as the camera uses a card (space,
 * a walk of every folder, every file read to its end, a photo written, a file deleted, renamed,
 * a folder made), in a child process with a time limit, so a loop in FileX shows as "HANG"
 * instead of hanging the test.
 *
 * Bench, 2 Dec: after 9013's restart loop the bench camera on 9012 also stopped 14 to 18 s after
 * every start, on the card 9013 had used (fault tolerance turned on, then a brown-out).
 *
 * CARDFAULT_PATCHED=0 runs with FileX as 9013 shipped it (no loop bounds) for the record; the
 * default is the camera's FileX as built.
 */
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>
#include "fx_api.h"
#include "fx_utility.h"
#include "sd_guard.h"
#ifdef FX_ENABLE_FAULT_TOLERANT
#include "fx_fault_tolerant.h"
#define BUILD_NAME "fault tolerance on (9013, 9014)"
#else
#define BUILD_NAME "no fault tolerance (stock, 9012)"
#endif

VOID _fx_ram_driver(FX_MEDIA *media_ptr);

#define SECTORS   (64u * 2048u)          /* a 64 MB card */
#define LIMIT_S   8                      /* far more than any of this takes on a computer */

static int failures = 0, checks = 0;
static uint8_t *g_disk;
static uint8_t *g_snap;                  /* the card as it was at a cut */
static uint32_t g_writes, g_cut_at;
static UCHAR g_cache[512 * 8];
static uint8_t g_ft[3072] __attribute__((unused));   /* FX_FAULT_TOLERANT_MINIMAL_BUFFER_SIZE, as sd_file.c */

/* a card that stops answering after `g_dead_from` block requests: each request then costs the
 * camera's 1 s time-out (simulated) and fails; with the guard on, the camera's sd_file.c rule */
static uint32_t g_requests, g_dead_from;
static uint64_t g_sim_ms;
static bool g_guard_on;
static sd_guard_io_t g_guard;

static VOID drv(FX_MEDIA *m)
{
    UINT req = m->fx_media_driver_request;
    if (g_dead_from && (req == FX_DRIVER_READ || req == FX_DRIVER_WRITE || req == FX_DRIVER_BOOT_READ || req == FX_DRIVER_BOOT_WRITE) &&
        ++g_requests > g_dead_from) {
        if (!(g_guard_on && g_guard.dead)) {
            g_sim_ms += 1000u;   /* the DMA wait's time-out */
            if (g_guard_on) sd_guard_io(&g_guard, false);
        }
        m->fx_media_driver_status = FX_IO_ERROR;
        return;
    }
    if ((req == FX_DRIVER_WRITE || req == FX_DRIVER_BOOT_WRITE) && g_cut_at) {
        /* one sector at a time, so a cut can fall inside a multi-sector write */
        ULONG first = m->fx_media_driver_logical_sector, n = m->fx_media_driver_sectors;
        UCHAR *buf = m->fx_media_driver_buffer;
        if (req == FX_DRIVER_BOOT_WRITE) n = 1;
        for (ULONG i = 0; i < n; i++) {
            if (++g_writes == g_cut_at && !g_snap) {
                g_snap = malloc((size_t)SECTORS * 512u);
                memcpy(g_snap, g_disk, (size_t)SECTORS * 512u);
            }
            m->fx_media_driver_logical_sector = first + i;
            m->fx_media_driver_sectors = 1;
            m->fx_media_driver_buffer = buf + (size_t)i * 512u;
            _fx_ram_driver(m);
        }
        m->fx_media_driver_logical_sector = first;
        m->fx_media_driver_sectors = n;
        m->fx_media_driver_buffer = buf;
        m->fx_media_driver_status = FX_SUCCESS;
        return;
    }
    _fx_ram_driver(m);
}

static UINT open_card(FX_MEDIA *m, bool ft)
{
    memset(m, 0, sizeof(*m));
    UINT s = fx_media_open(m, "SD", drv, g_disk, g_cache, sizeof(g_cache));
    if (s != FX_SUCCESS) return s;
#ifdef FX_ENABLE_FAULT_TOLERANT
    if (ft) {
        s = fx_fault_tolerant_enable(m, g_ft, sizeof(g_ft));
        if (s != FX_SUCCESS) { fx_media_close(m); return 0x1000 | s; }
    }
#else
    (void)ft;
#endif
    return FX_SUCCESS;
}

static void put_file(FX_MEDIA *m, const char *path, uint32_t bytes, uint8_t fill)
{
    static uint8_t buf[4096];
    memset(buf, fill, sizeof(buf));
    FX_FILE f;
    fx_file_delete(m, (CHAR *)path);
    if (fx_file_create(m, (CHAR *)path) != FX_SUCCESS) return;
    if (fx_file_open(m, &f, (CHAR *)path, FX_OPEN_FOR_WRITE) != FX_SUCCESS) return;
    fx_file_seek(&f, f.fx_file_current_file_size);
    for (uint32_t w = 0; w < bytes; w += sizeof(buf)) fx_file_write(&f, buf, bytes - w < sizeof(buf) ? bytes - w : sizeof(buf));
    fx_file_close(&f);
    fx_media_flush(m);
}

static void append_file(FX_MEDIA *m, const char *path, uint32_t bytes)
{
    static uint8_t buf[4096];
    FX_FILE f;
    if (fx_file_open(m, &f, (CHAR *)path, FX_OPEN_FOR_WRITE) != FX_SUCCESS) return;
    fx_file_seek(&f, f.fx_file_current_file_size);
    for (uint32_t w = 0; w < bytes; w += sizeof(buf)) fx_file_write(&f, buf, sizeof(buf));
    fx_file_close(&f);
    fx_media_flush(m);
}

/* a card as the camera leaves one: photos, a recording folder, a day's folder with long names,
 * one file in pieces (so exFAT keeps a FAT chain for it) */
static void make_card(bool exfat)
{
    memset(g_disk, 0, (size_t)SECTORS * 512u);
    FX_MEDIA m;
    memset(&m, 0, sizeof(m));
    UINT s = exfat ? fx_media_exFAT_format(&m, _fx_ram_driver, g_disk, g_cache, sizeof(g_cache), "SD", 1, 0, SECTORS, 512, 64, 0x1234, 0)
                   : fx_media_format(&m, _fx_ram_driver, g_disk, g_cache, sizeof(g_cache), "SD", 2, 32, 0, SECTORS, 512, 1, 1, 1);
    if (s != FX_SUCCESS) { printf("format failed %u\n", s); exit(2); }
    if (open_card(&m, false) != FX_SUCCESS) { printf("open failed\n"); exit(2); }
    fx_directory_create(&m, "photos");
    fx_directory_create(&m, "rec");
    fx_directory_create(&m, "rec/20261202");
    char p[96];
    for (int i = 0; i < 12; i++) {
        snprintf(p, sizeof(p), "photos/IMG_20261202_0050%02d_person_detected.jpg", i);
        put_file(&m, p, 60000u + (uint32_t)i * 1000u, (uint8_t)i);
    }
    put_file(&m, "rec/20261202/20261202T004500Z_a3f10007.mp4", 300000u, 0x11);
    put_file(&m, "rec/journal.bin", 4096u, 0x22);
    put_file(&m, "pieces.bin", 40000u, 0x33);
    put_file(&m, "between.bin", 40000u, 0x44);
    append_file(&m, "pieces.bin", 80000u);     /* now in two pieces */
    fx_media_close(&m);
}

static ULONG first_cluster(FX_MEDIA *m, const char *path, bool dir)
{
    if (dir) {
        FX_LOCAL_PATH lp;
        if (fx_directory_local_path_set(m, &lp, (CHAR *)path) != FX_SUCCESS) return 0;
        ULONG c = m->fx_media_default_path.fx_path_directory.fx_dir_entry_cluster;
        (void)c;
        c = lp.fx_path_directory.fx_dir_entry_cluster;
        fx_directory_local_path_clear(m);
        return c;
    }
    FX_FILE f;
    if (fx_file_open(m, &f, (CHAR *)path, FX_OPEN_FOR_READ) != FX_SUCCESS) return 0;
    ULONG c = f.fx_file_first_physical_cluster;
    fx_file_close(&f);
    return c;
}

static ULONG last_cluster(FX_MEDIA *m, ULONG c)
{
    ULONG next = 0;
    for (ULONG i = 0; i < m->fx_media_total_clusters; i++) {
        if (_fx_utility_FAT_entry_read(m, c, &next) != FX_SUCCESS) break;
        if (next < 2 || next >= m->fx_media_fat_reserved) break;
        c = next;
    }
    return c;
}

typedef enum {
    D_NONE = 0, D_LOOP, D_LOOP_SELF, D_CROSS, D_DIR_PAST_END, D_DIR_LOOP, D_ROOT_LOOP, D_FILE_PAST_END, D_BITMAP_FREE, D_BITMAP_USED,
    D_FT_LEFT, D_FT_CUT_LOG, D_FT_GARBAGE_START, D_FT_LOG_SIZE,
} damage_t;

static const char *damage_name(damage_t d)
{
    static const char *const n[] = { "whole card", "a file's chain loops back to its start", "a cluster pointing to itself",
        "two files share clusters (cross-linked)", "a folder's chain points past the end of the FAT",
        "a folder's chain loops", "the root folder's chain loops", "a file's chain points past the end of the FAT",
        "exFAT bitmap: a file's clusters marked free", "exFAT bitmap: every free cluster marked used",
        "a fault tolerant log left by a cut (brown-out mid-delete)", "the fault tolerant log itself cut mid-write",
        "the boot sector's log cluster points past the end", "the log's size field damaged" };
    return n[d];
}

/* returns false when the damage does not apply to this file system */
static bool damage(damage_t d, bool exfat)
{
    FX_MEDIA m;
    if (open_card(&m, false) != FX_SUCCESS) return false;
    ULONG pieces = first_cluster(&m, "pieces.bin", false), between = first_cluster(&m, "between.bin", false);
    ULONG day = first_cluster(&m, "rec/20261202", true);
    bool ok = true;
    switch (d) {
    case D_NONE: break;
    case D_LOOP: _fx_utility_FAT_entry_write(&m, last_cluster(&m, pieces), pieces); break;
    case D_LOOP_SELF: _fx_utility_FAT_entry_write(&m, pieces, pieces); break;
    case D_CROSS: _fx_utility_FAT_entry_write(&m, last_cluster(&m, between), pieces + 1); break;
    case D_DIR_PAST_END: _fx_utility_FAT_entry_write(&m, day, m.fx_media_total_clusters + 50u); break;
    case D_DIR_LOOP: _fx_utility_FAT_entry_write(&m, day, day); break;
    case D_ROOT_LOOP:
        if (exfat || !m.fx_media_root_cluster_32) { ok = exfat; if (exfat) _fx_utility_FAT_entry_write(&m, m.fx_media_root_cluster_32, m.fx_media_root_cluster_32); }
        else _fx_utility_FAT_entry_write(&m, m.fx_media_root_cluster_32, m.fx_media_root_cluster_32);
        break;
    case D_FILE_PAST_END: _fx_utility_FAT_entry_write(&m, pieces, m.fx_media_total_clusters + 1000u); break;
#ifdef FX_ENABLE_EXFAT
    case D_BITMAP_FREE:
        if (!exfat) { ok = false; break; }
        for (ULONG c = between; c < between + 8; c++) _fx_utility_exFAT_cluster_state_set(&m, c, FX_EXFAT_BITMAP_CLUSTER_FREE);
        break;
    case D_BITMAP_USED:
        if (!exfat) { ok = false; break; }
        for (ULONG c = 2; c < m.fx_media_total_clusters + 2; c++) _fx_utility_exFAT_cluster_state_set(&m, c, FX_EXFAT_BITMAP_CLUSTER_OCCUPIED);
        break;
#endif
    default: ok = false; break;
    }
    _fx_utility_FAT_flush(&m);
    fx_media_flush(&m);
    fx_media_close(&m);
    return ok;
}

#ifdef FX_ENABLE_FAULT_TOLERANT
/* a cut part way through a delete with the fault tolerance on: the card as a brown-out leaves it */
static bool ft_damage(damage_t d)
{
    FX_MEDIA m;
    if (open_card(&m, true) != FX_SUCCESS) return false;   /* makes the log cluster, as 9013 did */
    fx_media_flush(&m);
    if (d == D_FT_GARBAGE_START || d == D_FT_LOG_SIZE) {
        ULONG start = m.fx_media_fault_tolerant_start_cluster;
        ULONG64 sector = (ULONG64)(start - 2) * m.fx_media_sectors_per_cluster + m.fx_media_data_sector_start;
        fx_media_close(&m);
        if (d == D_FT_GARBAGE_START) {
            /* the boot sector's pointer to the log */
            uint8_t *bs = g_disk;
            bs[FX_FAULT_TOLERANT_BOOT_INDEX + 0] = 0xf0; bs[FX_FAULT_TOLERANT_BOOT_INDEX + 1] = 0xff;
            bs[FX_FAULT_TOLERANT_BOOT_INDEX + 2] = 0xff; bs[FX_FAULT_TOLERANT_BOOT_INDEX + 3] = 0x0f;
        } else {
            uint8_t *log = g_disk + sector * 512u;
            log[4] = 0xff; log[5] = 0xff;   /* total size */
        }
        return true;
    }
    g_writes = 0;
    g_cut_at = 0;
    /* count the writes of a delete, then do it again on a fresh copy and cut it part way */
    uint8_t *before = malloc((size_t)SECTORS * 512u);
    memcpy(before, g_disk, (size_t)SECTORS * 512u);
    g_cut_at = 0xffffffffu;
    fx_file_delete(&m, "pieces.bin");
    fx_media_flush(&m);
    uint32_t total = g_writes;
    fx_media_close(&m);
    memcpy(g_disk, before, (size_t)SECTORS * 512u);
    if (open_card(&m, true) != FX_SUCCESS) { free(before); return false; }
    g_writes = 0;
    g_cut_at = d == D_FT_CUT_LOG ? 2 : (total > 4 ? total / 2 : 2);
    if (g_snap) { free(g_snap); g_snap = NULL; }
    ULONG start = m.fx_media_fault_tolerant_start_cluster;
    ULONG64 sector = (ULONG64)(start - 2) * m.fx_media_sectors_per_cluster + m.fx_media_data_sector_start;
    fx_file_delete(&m, "pieces.bin");
    fx_media_flush(&m);
    fx_media_close(&m);
    g_cut_at = 0;
    if (g_snap) {
        if (d == D_FT_CUT_LOG) {
            /* and the log's last sector half written */
            memset(g_snap + sector * 512u + 300u, 0xa5, 212u);
        }
        memcpy(g_disk, g_snap, (size_t)SECTORS * 512u);
        free(g_snap);
        g_snap = NULL;
    }
    free(before);
    return true;
}
#endif

/* what the camera does with a card, stock and SiteSentry: every FileX call it makes */
static void walk(FX_MEDIA *m, const char *dir, int depth, int *files)
{
    if (depth > 4) return;
    CHAR name[FX_MAX_LONG_NAME_LEN];
    UINT attr;
    ULONG size;
    char saved[256];
    if (fx_directory_default_set(m, (CHAR *)dir) != FX_SUCCESS) return;
    char names[64][FX_MAX_LONG_NAME_LEN];
    int is_dir[64], n = 0;
    UINT s = fx_directory_first_full_entry_find(m, name, &attr, &size, NULL, NULL, NULL, NULL, NULL, NULL);
    while (s == FX_SUCCESS && n < 64) {
        if (strcmp(name, ".") && strcmp(name, "..")) {
            snprintf(names[n], sizeof(names[n]), "%s", name);
            is_dir[n] = (attr & FX_DIRECTORY) != 0;
            n++;
        }
        s = fx_directory_next_full_entry_find(m, name, &attr, &size, NULL, NULL, NULL, NULL, NULL, NULL);
    }
    for (int i = 0; i < n; i++) {
        snprintf(saved, sizeof(saved), "%s/%s", strcmp(dir, "/") ? dir : "", names[i]);
        if (is_dir[i]) { walk(m, saved, depth + 1, files); fx_directory_default_set(m, (CHAR *)dir); continue; }
        FX_FILE f;
        if (fx_file_open(m, &f, names[i], FX_OPEN_FOR_READ) == FX_SUCCESS) {
            static uint8_t buf[8192];
            ULONG got = 0;
            while (fx_file_read(&f, buf, sizeof(buf), &got) == FX_SUCCESS && got) { }
            fx_file_close(&f);
            (*files)++;
        }
    }
}

static int use_card(bool ft)
{
    FX_MEDIA m;
    UINT s = open_card(&m, ft);
    if (s != FX_SUCCESS) return 100;   /* refused: the camera carries on without it */
    ULONG64 avail = 0;
    fx_media_extended_space_available(&m, &avail);
    int files = 0;
    walk(&m, "/", 0, &files);
    fx_directory_default_set(&m, "/");
    put_file(&m, "photos/IMG_20261202_010000_person_detected.jpg", 120000u, 0x55);   /* a photo kept on the card */
    fx_file_delete(&m, "pieces.bin");                                               /* clips and the photo cache delete */
    fx_file_delete(&m, "between.bin");
    fx_file_rename(&m, "rec/journal.bin", "rec/journal.old");
    fx_directory_create(&m, "rec/20261203");
    put_file(&m, "rec/20261203/probe.bin", 32768u, 0x66);                           /* the recorder's card check */
    fx_media_flush(&m);
    fx_media_close(&m);
    return 0;
}

/* in a child, with a time limit: 0 used, 100 refused, -1 hung, -2 crashed */
static int try_card(bool ft, const uint8_t *image)
{
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        memcpy(g_disk, image, (size_t)SECTORS * 512u);
        alarm(LIMIT_S);
        _exit(use_card(ft));
    }
    int st = 0;
    waitpid(p, &st, 0);
    if (WIFSIGNALED(st)) return WTERMSIG(st) == SIGALRM ? -1 : -2;
    return WEXITSTATUS(st);
}

/* the dead card: open, then the card stops answering part way through the camera's use of it */
static uint64_t dead_card_ms(bool exfat, bool guard, uint32_t dead_from)
{
    make_card(exfat);
    g_requests = 0; g_dead_from = dead_from; g_sim_ms = 0; g_guard_on = guard;
    sd_guard_io_reset(&g_guard);
    for (int i = 0; i < 100; i++) use_card(false);   /* the camera keeps trying: a photo every few seconds */
    g_dead_from = 0;
    return g_sim_ms;
}

static void test_guard(void)
{
    printf("== The card's guard (sd_guard.c) ==\n");
    bool hold = false;
    sd_problem_t why = SD_PROBLEM_NONE;
    checks++; if (sd_guard_boot(SD_STATE_OK, &hold, &why) != SD_STATE_OK || hold) { failures++; printf("  FAIL  a clean card is opened\n"); }
    checks++; if (sd_guard_boot(0xff, &hold, &why) != SD_STATE_OK || hold) { failures++; printf("  FAIL  never written: opened\n"); }
    checks++; if (sd_guard_boot(SD_STATE_MOUNTING, &hold, &why) != SD_STATE_LEFT_ALONE || !hold || why != SD_PROBLEM_MOUNT_CUT) { failures++; printf("  FAIL  a start cut during the open leaves the card alone\n"); }
    checks++; if (sd_guard_boot(SD_STATE_LEFT_ALONE, &hold, &why) != SD_STATE_LEFT_ALONE || !hold) { failures++; printf("  FAIL  left alone stays left alone\n"); }
    checks++; if (sd_guard_boot(SD_STATE_STUCK, &hold, &why) != SD_STATE_STUCK || !hold || why != SD_PROBLEM_STUCK) { failures++; printf("  FAIL  stuck: left alone\n"); }
    sd_guard_io_t g;
    sd_guard_io_reset(&g);
    bool died = false;
    for (unsigned i = 0; i < SD_GUARD_FAIL_LIMIT; i++) died = sd_guard_io(&g, false);
    checks++; if (!died || !g.dead) { failures++; printf("  FAIL  %u failures in a row: dead\n", SD_GUARD_FAIL_LIMIT); }
    sd_guard_io_reset(&g);
    for (unsigned i = 0; i < 100; i++) { sd_guard_io(&g, false); sd_guard_io(&g, i % 2 == 0); }
    checks++; if (g.dead) { failures++; printf("  FAIL  failures between successes: not dead\n"); }
    checks++; if (sd_guard_stuck(0, 999999u) || sd_guard_stuck(1000u, 21000u) || !sd_guard_stuck(1000u, 21001u) || !sd_guard_stuck(0xfffff000u, 30000u)) { failures++; printf("  FAIL  stuck after 20 s\n"); }
    for (int p = SD_PROBLEM_DEAD; p <= SD_PROBLEM_RECOVERY; p++) {
        const char *r = sd_problem_reason((sd_problem_t)p);
        checks++; if (!r || strstr(r, "\xe2\x80\x94") || strstr(r, "\xe2\x80\x93")) { failures++; printf("  FAIL  a plain reason for %d\n", p); }
    }
    checks++; if (sd_problem_reason(SD_PROBLEM_NONE) != NULL) { failures++; printf("  FAIL  no reason when fine\n"); }
    for (int fs = 0; fs < 2; fs++) {
        uint64_t stock = dead_card_ms(fs == 1, false, 400u), guarded = dead_card_ms(fs == 1, true, 400u);
        printf("  %s  %s card that stops answering: stock waits %llu s in time-outs over 100 uses, with the guard %llu s\n",
               guarded <= (uint64_t)SD_GUARD_FAIL_LIMIT * 1000u && stock > 5u * guarded ? "ok  " : "FAIL", fs ? "exFAT" : "FAT32",
               (unsigned long long)(stock / 1000u), (unsigned long long)(guarded / 1000u));
        checks++;
        if (!(guarded <= (uint64_t)SD_GUARD_FAIL_LIMIT * 1000u && stock > 5u * guarded)) failures++;
    }
}

int main(void)
{
    fx_system_initialize();
    g_disk = calloc(SECTORS, 512u);
    uint8_t *image = malloc((size_t)SECTORS * 512u);
    int hangs = 0, crashes = 0;
    printf("== Damaged SD cards, FileX with %s ==\n", BUILD_NAME);
    for (int fs = 0; fs < 2; fs++) {
        bool exfat = fs == 1;
        for (int d = D_NONE; d <= D_FT_LOG_SIZE; d++) {
            make_card(exfat);
            bool ok;
            if (d >= D_FT_LEFT) {
#ifdef FX_ENABLE_FAULT_TOLERANT
                ok = ft_damage((damage_t)d);
#else
                continue;   /* made by the fault tolerant build; the stock build opens these images too (below) */
#endif
            } else {
                ok = damage((damage_t)d, exfat);
            }
            if (!ok) continue;
            memcpy(image, g_disk, (size_t)SECTORS * 512u);
            for (int ft = 0; ft < 2; ft++) {
#ifndef FX_ENABLE_FAULT_TOLERANT
                if (ft) continue;
#endif
                int r = try_card(ft == 1, image);
                checks++;
                const char *what = r == 0 ? "used" : r == 100 ? "refused at open (carried on without it)" : r == -1 ? "HANG" : "CRASH";
                printf("  %s  %-6s %-58s opened %s: %s\n", r < 0 ? "FAIL" : "ok  ", exfat ? "exFAT" : "FAT32", damage_name((damage_t)d),
                       ft ? "with the fault tolerance" : "as stock", what);
                if (r == -1) hangs++;
                if (r == -2) crashes++;
                if (r < 0) failures++;
                if (getenv("CARDFAULT_SAVE") && d >= D_FT_LEFT) {
                    char path[128];
                    snprintf(path, sizeof(path), "%s/%s_%d.img", getenv("CARDFAULT_SAVE"), exfat ? "exfat" : "fat32", d);
                    FILE *f = fopen(path, "wb");
                    if (f) { fwrite(image, 512u, SECTORS, f); fclose(f); }
                }
            }
        }
    }
    /* images made by the fault tolerant build, opened by the stock build (9012 after 9013) */
    const char *dir = getenv("CARDFAULT_LOAD");
    if (dir) {
        for (int fs = 0; fs < 2; fs++) {
            for (int d = D_FT_LEFT; d <= D_FT_LOG_SIZE; d++) {
                char path[128];
                snprintf(path, sizeof(path), "%s/%s_%d.img", dir, fs ? "exfat" : "fat32", d);
                FILE *f = fopen(path, "rb");
                if (!f) continue;
                size_t got = fread(image, 512u, SECTORS, f);
                fclose(f);
                if (got != SECTORS) continue;
                int r = try_card(false, image);
                checks++;
                const char *what = r == 0 ? "used" : r == 100 ? "refused at open (carried on without it)" : r == -1 ? "HANG" : "CRASH";
                printf("  %s  %-6s %-58s opened as stock: %s\n", r < 0 ? "FAIL" : "ok  ", fs ? "exFAT" : "FAT32", damage_name((damage_t)d), what);
                if (r == -1) hangs++;
                if (r == -2) crashes++;
                if (r < 0) failures++;
            }
        }
    }
    test_guard();
    if (failures) { printf("%d of %d damaged card checks FAILED (%d hangs, %d crashes)\n", failures, checks, hangs, crashes); return 1; }
    printf("All %d damaged card checks passed (no hang, no crash)\n", checks);
    return 0;
}
