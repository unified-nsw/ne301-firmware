/**
 * @file ss_rec_glue.c
 * @brief SiteSentry fork (us-v4.3.1-13): Recording mode on the camera. See ss_rec_glue.h and
 *        docs/SITESENTRY.md "Recording mode".
 *
 * Memory (only while the mode is recording; given back when it is not and the queue is empty):
 * the recorder's arena (8 MB from the PSRAM pool, halved down to 2 MB when the pool cannot spare
 * it; the clips buffer is not taken in this mode), a 2048 frame table (32 KB), the writer's
 * staging buffer (384 KB) and the open file's frame table (max_s x 40 frames x 8 bytes: 96 KB
 * at 300 s). The index takes 24 bytes a recording (grown as needed, 768 KB at most). An upload
 * takes its recording's frame table and moov (about 16 bytes a frame: 150 KB for 5 minutes) while
 * it runs. Fixed in PSRAM: the two task stacks (16 KB each since 9019), a 32 KB scratch buffer, the upload
 * requests (4, with their addresses) and results.
 */
#include "ss_rec_glue.h"
#include "ss_recfs.h"
#include "ss_service.h"
#include "ss_super_glue.h"
#include "ss_play_glue.h"           /* us-v4.3.1-18: a format stops playback first */
#include "Video/video_stream_hub.h"
#include "ai_service.h"
#include "http_client.h"
#include "ms_network.h"
#include "webhook_service.h"
#include "generic_file.h"
#include "sd_file.h"
#include "sd_guard.h"
#include "ss_sdfmt.h"
#include "storage.h"
#include "drtc.h"
#include "debug.h"
#include "cmsis_os2.h"
#include "Hal/mem.h"
#include "common_utils.h"
#include "mbedtls/sha256.h"
#include "rng.h"
#include "stm32n6xx_hal.h"   /* us-v4.3.1-21: the cycle counter for the upload's card time */
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>

#define REC_TASK_STACK       (16 * 1024)   /* 9019: was 8 KB, see test/stack_budget.py */
#define REC_ARENA_MB         8
#define REC_TAB              2048
#define REC_STAGE            (384u * 1024u)
#define REC_SCRATCH          (32u * 1024u)
#define REC_PEEK             32               /* frames taken from the queue per pass */
#define REC_PASS_MS          40
#define REC_CARD_CHECK_MS    1000
#define REC_SPACE_CHECK_MS   10000
#define REC_REPROBE_MS       60000
#define REC_ROOM_EVERY       (16u * 1024u * 1024u)
#define REC_RELEASE_MS       10000
#define REC_UPLOADS          4
#define REC_RESULTS          8
#define REC_PUT_TIMEOUT_MS   30000
#define REC_PAUSE_MAX_MS     30000
#define REC_RETRY_MIN_MS     15000u
#define REC_RETRY_MAX_MS     (5u * 60u * 1000u)
#define REC_URL_NO_CLOCK_MS  (10u * 60u * 1000u)
#define REC_URL_MARGIN_S     30
#define REC_STATE_PATH       "/ssrec.json"
#define CLOCK_VALID_FROM     1704067200ULL

typedef struct {
    bool used;
    char cmd_id[SS_REC_CMD_ID_LEN];
    ss_recup_cmd_t up;
    uint64_t url_until_ms;
    uint64_t next_try_ms;
    uint8_t net_failures;
} rec_req_t;

typedef struct {
    bool used;
    uint32_t serial;
    bool ok;
    char rec_id[SS_REC_ID_LEN];
    char cmd_id[SS_REC_CMD_ID_LEN];
    uint32_t bytes, duration_ms;
    char sha256[65];
    char reason[16];
    char detail[96];
    uint32_t upload_ms, card_ms;     /* us-v4.3.1-21: the PUT's time, and the part spent reading the card */
} rec_result_t;

typedef struct {
    volatile bool running;
    osThreadId_t wtask, utask;

    ss_recmode_cfg_t cfg;
    ss_rec_inputs_t in;
    bool have_in;

    /* the card */
    ss_sd_status_t sd;
    bool full_other;
    bool mounted;                    /* the card in the slot has been looked at */
    bool ix_ready;                   /* its journal is loaded */
    uint32_t sd_gen;
    uint64_t next_card_ms, next_space_ms, next_probe_ms;
    uint64_t total_b, free_b;
    char fs[8];
    ss_recindex_t ix;
    uint32_t last_card_id;           /* the card used last (kept on flash) */
    bool last_card_loaded;

    /* the recorder */
    ss_recq_t q;
    uint8_t *arena;
    ss_recq_entry_t *tab;
    uint32_t arena_cap;
    video_hub_subscriber_id_t sub;
    uint16_t width, height;
    volatile uint64_t last_frame_ms;
    uint64_t unwanted_since;
    bool warned_memory;

    /* the writer */
    ss_recw_t w;
    bool w_open;
    uint16_t w_file;
    uint16_t w_skip;                 /* a file that could not be started: its frames are passed over */
    uint32_t w_first_ts;
    ss_reckey_t w_key;
    uint8_t w_classes, w_peak;
    ss_rectrack_t track;
    uint32_t *t_sample, *t_ts;
    uint32_t t_cap;
    uint8_t *stage;
    uint32_t since_room;
    uint64_t next_blocks_ms;
    uint16_t boot_tag, seq;
    ss_soon_t close_soon;
    uint32_t recorded;
    char last[96];

    /* uploads */
    rec_req_t req[REC_UPLOADS];
    ss_recup_q_t uq;                 /* us-v4.3.1-21: the queue's order, replace and aliases (same slots as req) */
    rec_result_t res[REC_RESULTS];
    uint32_t next_serial;
    bool pinned_set;
    ss_reckey_t pinned;
    char up_id[SS_REC_ID_LEN];
    char up_cmd[SS_REC_CMD_ID_LEN];
    volatile uint64_t up_sent, up_total;
    volatile bool up_active;

    /* us-v4.3.1-18: the recording being played (play_recording) is not overwritten either */
    bool play_pinned_set;
    ss_reckey_t play_pinned;

    /* us-v4.3.1-16: format_sd (the index lock) */
    ss_fmt_t fmt;
    bool reset_pending;              /* recordings_reset: true until an upload with it is answered */
    const char *sd_said, *sd_why;    /* the last sitesentry.sd status and reason logged */
} rec_ctx_t;

#define REC_NVS_RESET   "ss_recrst"  /* us-v4.3.1-16: recordings_reset waiting (one byte) */
#define REC_FMT_LOCK_MS 10000u       /* the format waits this long for the card's lock */

static rec_ctx_t g_rec IN_PSRAM;
/* us-v4.3.1-17: the PSRAM section is NOLOAD and never zeroed, so after a warm restart (the
 * watchdog, a fault, an update) g_rec still holds the last start's bytes, or another build's.
 * 9016 kept "started" and the two locks in g_rec: ss_rec_start saw the old "started", skipped
 * its init, and the web page took a lock through an old pointer (the 2 Dec hard fault in
 * osMutexAcquire). Whether the recorder runs and its locks live in SRAM (.bss, zeroed at every
 * start); g_rec is only read once ss_rec_start has cleared it. */
static bool s_rec_started;
static osMutexId_t s_qmx;               /* the queue: held for a moment (the encoder's callback takes it) */
static osMutexId_t s_ixmx;              /* the index, the card's state, requests and results */
static uint8_t g_scratch[REC_SCRATCH] __attribute__((aligned(32))) IN_PSRAM;
static uint8_t g_uscratch[4096] __attribute__((aligned(32))) IN_PSRAM;
static uint8_t rec_wstack[REC_TASK_STACK] __attribute__((aligned(32))) IN_PSRAM;
static uint8_t rec_ustack[REC_TASK_STACK] __attribute__((aligned(32))) IN_PSRAM;
static rec_req_t g_job IN_PSRAM;     /* the request being sent (the upload task's own copy) */
_Static_assert(REC_UPLOADS == SS_RECUP_SLOTS, "the upload slots and the queue's slots are the same");
static ss_recup_cmd_t g_newup IN_PSRAM;                   /* a request being read (the index lock is held) */
static ss_recup_ended_t g_ended[SS_RECUP_SLOTS + 1] IN_PSRAM;   /* requests a replace ended (the index lock is held) */
static volatile int g_up_slot = -1;  /* the slot being sent, for body_read's cancel check */

static bool qlock(uint32_t ms) { return s_qmx && osMutexAcquire(s_qmx, ms) == osOK; }
static void qunlock(void) { osMutexRelease(s_qmx); }
static bool ilock(void) { return s_ixmx && osMutexAcquire(s_ixmx, osWaitForever) == osOK; }
/* 9015: the web page, the uploads and the SiteSentry task wait at most this long for the
 * recorder (a damaged card's index replay holds the index lock for minutes) */
#define REC_LOCK_OTHERS_MS 2000u
static bool ilock_for(uint32_t ms) { return s_ixmx && osMutexAcquire(s_ixmx, ms) == osOK; }
static volatile bool g_cfg_pending;      /* 9015: a setting the recorder takes at its next pass */
static ss_recmode_cfg_t g_cfg_next;
static void apply_config_locked(const ss_recmode_cfg_t *cfg);
static void iunlock(void) { osMutexRelease(s_ixmx); }

static uint32_t clock_now(void)
{
    uint64_t t = rtc_get_timeStamp();
    return t >= CLOCK_VALID_FROM && t < 0xffffffffULL ? (uint32_t)t : 0;
}

static void note(const char *what)
{
    snprintf(g_rec.last, sizeof(g_rec.last), "%s", what);
}

/* ---------- the card's file calls (CamThink's generic_file on FileX; every write flushes) ---------- */

static void *op_open(void *ctx, const char *path, const char *mode) { (void)ctx; return disk_file_fopen(FS_SD, path, mode); }
static int op_close(void *ctx, void *fd) { (void)ctx; return disk_file_fclose(FS_SD, fd); }
static int op_write(void *ctx, void *fd, const void *buf, uint32_t n) { (void)ctx; return disk_file_fwrite(FS_SD, fd, buf, n); }
static int op_read(void *ctx, void *fd, void *buf, uint32_t n) { (void)ctx; return disk_file_fread(FS_SD, fd, buf, n); }
static int op_seek(void *ctx, void *fd, uint32_t off) { (void)ctx; return disk_file_fseek(FS_SD, fd, (long)off, SEEK_SET) == 0 ? 0 : -1; }
static int op_remove(void *ctx, const char *path) { (void)ctx; return disk_file_remove(FS_SD, path); }
static int op_rename(void *ctx, const char *a, const char *b) { (void)ctx; return disk_file_rename(FS_SD, a, b); }
static int op_mkdir(void *ctx, const char *path) { (void)ctx; return disk_file_mkdir(FS_SD, path); }
static int op_size(void *ctx, const char *path, uint32_t *out)
{
    (void)ctx;
    struct stat st = { 0 };
    if (disk_file_stat(FS_SD, path, &st) != 0) return -1;
    if (out) *out = (uint32_t)st.st_size;
    return 0;
}
static int op_space(void *ctx, uint64_t *total, uint64_t *free_b)
{
    (void)ctx;
    sd_disk_info_t i;
    if (sd_get_disk_info(&i) != 0) return -1;
    if (total) *total = (uint64_t)i.total_KBytes * 1024u;
    if (free_b) *free_b = (uint64_t)i.free_KBytes * 1024u;
    return 0;
}

static const ss_recfs_ops_t g_ops = {
    NULL, op_open, op_close, op_write, op_read, op_seek, op_remove, op_rename, op_size, op_mkdir, op_space,
};

static void *grow(void *old, size_t bytes)
{
    return hal_mem_realloc_large(old, bytes);
}

/* ---------- the card used last (a small file on the camera's flash) ---------- */

static void last_card_load(void)
{
    if (g_rec.last_card_loaded) return;
    g_rec.last_card_loaded = true;
    char buf[64] = { 0 };
    void *fd = flash_lfs_fopen(REC_STATE_PATH, "r");
    if (!fd) return;
    int n = flash_lfs_fread(fd, buf, sizeof(buf) - 1);
    flash_lfs_fclose(fd);
    if (n <= 0) return;
    cJSON *j = cJSON_ParseWithLength(buf, (size_t)n);
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(j, "card");
    if (cJSON_IsNumber(c) && c->valuedouble >= 0 && c->valuedouble <= 4294967295.0) g_rec.last_card_id = (uint32_t)c->valuedouble;
    cJSON_Delete(j);
}

static void last_card_save(uint32_t id)
{
    char buf[48];
    int n = snprintf(buf, sizeof(buf), "{\"card\":%lu}", (unsigned long)id);
    void *fd = flash_lfs_fopen(REC_STATE_PATH ".tmp", "w");
    if (!fd) return;
    int w = flash_lfs_fwrite(fd, buf, (size_t)n);
    flash_lfs_fclose(fd);
    if (w == n) (void)flash_lfs_rename(REC_STATE_PATH ".tmp", REC_STATE_PATH);
    g_rec.last_card_id = id;
}

static uint32_t random32(void)
{
    uint32_t r = 0;
    if (HAL_RNG_GenerateRandomNumber(&hrng, &r) != HAL_OK || r == 0) r = (uint32_t)rtc_get_uptime_ms() * 2654435761u | 1u;
    return r;
}

/* ---------- the recorder (the hub callback runs in the encoder's thread: a copy, nothing more) ---------- */

static aicam_result_t hub_frame(const video_hub_frame_t *f, void *user)
{
    (void)user;
    if (!f || !f->data || f->size == 0) return AICAM_OK;
    if (!qlock(20)) return AICAM_OK;
    uint64_t now = rtc_get_uptime_ms();
    ss_recq_push(&g_rec.q, f->data, f->size, (uint32_t)now, f->is_keyframe ? true : false);
    g_rec.last_frame_ms = now;
    ss_super_beat(SS_SUP_VIDEO_REC);   /* hang recovery: the encoder is delivering */
    if (f->width && f->height) { g_rec.width = (uint16_t)f->width; g_rec.height = (uint16_t)f->height; }
    qunlock();
    return AICAM_OK;
}

static void subscribe(bool want)
{
    if (want && g_rec.sub == VIDEO_HUB_INVALID_SUBSCRIBER_ID) {
        if (!video_hub_is_initialized() || !ai_pipeline_is_initialized()) return;
        g_rec.sub = video_hub_subscribe(VIDEO_HUB_SUBSCRIBER_RECORD, hub_frame, NULL, NULL);
        if (g_rec.sub != VIDEO_HUB_INVALID_SUBSCRIBER_ID) {
            LOG_SVC_INFO("SiteSentry recording: following the live stream");
            ss_super_busy(SS_SUP_VIDEO_REC, true);
        }
    } else if (!want && g_rec.sub != VIDEO_HUB_INVALID_SUBSCRIBER_ID) {
        video_hub_unsubscribe(g_rec.sub);
        g_rec.sub = VIDEO_HUB_INVALID_SUBSCRIBER_ID;
        ss_super_busy(SS_SUP_VIDEO_REC, false);
        LOG_SVC_INFO("SiteSentry recording: stopped following the live stream");
    }
}

static void free_memory(void)
{
    if (g_rec.arena) { hal_mem_free(g_rec.arena); g_rec.arena = NULL; }
    if (g_rec.tab) { hal_mem_free(g_rec.tab); g_rec.tab = NULL; }
    if (g_rec.stage) { hal_mem_free(g_rec.stage); g_rec.stage = NULL; }
    if (g_rec.t_sample) { hal_mem_free(g_rec.t_sample); g_rec.t_sample = NULL; }
    if (g_rec.t_ts) { hal_mem_free(g_rec.t_ts); g_rec.t_ts = NULL; }
    g_rec.arena_cap = 0;
    ss_recq_init(&g_rec.q, NULL, 0, NULL, 0);
}

/* the recorder's memory, from the PSRAM pool (writer task; the queue lock is held) */
static bool get_memory(void)
{
    if (g_rec.arena) return true;
    uint32_t cap = (uint32_t)g_rec.cfg.max_s * 40u + 256u;
    g_rec.tab = (ss_recq_entry_t *)hal_mem_alloc_large(sizeof(ss_recq_entry_t) * REC_TAB);
    g_rec.stage = (uint8_t *)hal_mem_alloc_aligned(REC_STAGE, 32, MEM_LARGE);
    g_rec.t_sample = (uint32_t *)hal_mem_alloc_large(cap * sizeof(uint32_t));
    g_rec.t_ts = (uint32_t *)hal_mem_alloc_large(cap * sizeof(uint32_t));
    uint32_t want = REC_ARENA_MB * 1024u * 1024u;
    while (g_rec.tab && g_rec.stage && g_rec.t_sample && g_rec.t_ts && want >= 2u * 1024u * 1024u) {
        g_rec.arena = (uint8_t *)hal_mem_alloc_large(want);
        if (g_rec.arena) break;
        want /= 2;
    }
    if (!g_rec.arena) {
        free_memory();
        return false;
    }
    g_rec.arena_cap = want;
    g_rec.t_cap = cap;
    ss_recq_init(&g_rec.q, g_rec.arena, want, g_rec.tab, REC_TAB);
    ss_recq_config(&g_rec.q, (uint32_t)g_rec.cfg.pre_s * 1000u, (uint32_t)g_rec.cfg.post_s * 1000u,
                   (uint32_t)g_rec.cfg.max_s * 1000u, SS_REC_FILE_MAX_BYTES - 1024u * 1024u);
    ss_rectrack_init(&g_rec.track, g_rec.t_sample, g_rec.t_ts, cap);
    uint32_t total = 0, used = 0;
    (void)hal_mem_get_info(&total, &used, MEM_LARGE);
    LOG_SVC_INFO("SiteSentry recording: %lu KB for the pre-roll and write queue, %lu KB for the writer (PSRAM pool %lu KB used of %lu KB)",
                 (unsigned long)(want / 1024u), (unsigned long)((REC_STAGE + cap * 8u + REC_TAB * sizeof(ss_recq_entry_t)) / 1024u),
                 (unsigned long)(used / 1024u), (unsigned long)(total / 1024u));
    return true;
}

/* ---------- the card ---------- */

static bool card_ok(void)
{
    return g_rec.sd == SS_SD_OK || g_rec.sd == SS_SD_FULL_CYCLING;
}

static void writer_abort(const char *why)
{
    if (!g_rec.w_open) return;
    ss_recw_abort(&g_rec.w);
    g_rec.w_open = false;
    g_rec.w_skip = g_rec.w_file;
    LOG_SVC_WARN("SiteSentry recording: %s; the recording is kept up to here and finished when the card is back", why);
}

/* a card was put in (or found at start-up): its journal, its unfinished recordings, its check */
static void card_mounted(uint64_t now)
{
    uint32_t gen = sd_media_generation();
    bool has_rec = op_size(NULL, SS_REC_JOURNAL, NULL) == 0 || op_size(NULL, SS_REC_JOURNAL_TMP, NULL) == 0;
    if (!has_rec && g_rec.cfg.mode != SS_RECMODE_RECORDING) {
        /* not a recording card and not in recording mode: leave it alone (no folder is made) */
        g_rec.sd_gen = gen;
        g_rec.mounted = true;
        g_rec.ix_ready = false;
        g_rec.sd = SS_SD_OK;
        return;
    }
    ss_sd_status_t st = ss_recfs_probe(&g_ops, g_scratch, sizeof(g_scratch));
    if (st != SS_SD_OK) {
        g_rec.sd = st;
        g_rec.mounted = true;
        g_rec.ix_ready = false;
        g_rec.sd_gen = gen;
        g_rec.next_probe_ms = now + REC_REPROBE_MS;
        LOG_SVC_WARN("SiteSentry recording: the SD card failed its check (%s)", ss_sd_status_name(st));
        return;
    }
    /* the recordings of the card that was in before, to report gone if this is another card */
    uint32_t prev_card = g_rec.ix_ready ? g_rec.ix.card_id : 0;
    uint32_t nprev = 0;
    ss_reckey_t *prev = NULL;
    if (ilock()) {
        if (prev_card) {
            uint32_t live = ss_recindex_live(&g_rec.ix);
            prev = live ? (ss_reckey_t *)hal_mem_alloc_large(live * sizeof(ss_reckey_t)) : NULL;
            for (uint32_t i = 0; prev && i < g_rec.ix.count && nprev < live; i++) {
                const ss_recent_t *e = &g_rec.ix.e[i];
                if (e->flags & (SS_RECE_GONE | SS_RECE_REMOVED | SS_RECE_OPEN)) continue;
                prev[nprev].start = e->start; prev[nprev].tag = e->tag; prev[nprev].seq = e->seq;
                nprev++;
            }
        }
        ss_recboot_t b;
        ss_rectrack_t t;
        uint32_t *s = (uint32_t *)hal_mem_alloc_large(24064u * 4u), *ts = (uint32_t *)hal_mem_alloc_large(24064u * 4u);
        ss_rectrack_init(&t, s, ts, (s && ts) ? 24064u : 0);
        sd_card_busy(true);    /* 9014: replaying the index and finishing a cut recording is card work */
        int r = ss_recfs_boot(&g_ops, &g_rec.ix, random32(), &t, g_scratch, sizeof(g_scratch), &b);
        sd_card_busy(false);
        if (s) hal_mem_free(s);
        if (ts) hal_mem_free(ts);
        if (r != 0) {
            g_rec.sd = SS_SD_ERROR;
            g_rec.ix_ready = false;
            g_rec.next_probe_ms = now + REC_REPROBE_MS;
            LOG_SVC_WARN("SiteSentry recording: the SD card's index could not be read");
        } else {
            g_rec.ix_ready = true;
            g_rec.sd = SS_SD_OK;
            if (prev_card && prev_card != g_rec.ix.card_id) {
                /* another card: the old one's recordings are gone for the portal (not kept anywhere) */
                for (uint32_t k = 0; k < nprev; k++) {
                    int32_t i = ss_recindex_open(&g_rec.ix, &prev[k]);
                    if (i >= 0) { g_rec.ix.e[i].flags = SS_RECE_GONE; g_rec.ix.e[i].reason = SS_RECGONE_CARD; }
                }
                if (nprev) LOG_SVC_INFO("SiteSentry recording: another SD card, %lu recordings of the last one reported gone", (unsigned long)nprev);
            }
            last_card_load();
            if (g_rec.ix.card_id != g_rec.last_card_id) {
                /* not the card this camera used last: list all its recordings to the portal again */
                for (uint32_t i = 0; i < g_rec.ix.count; i++) g_rec.ix.e[i].flags &= (uint8_t)~SS_RECE_NEW_ACKED;
                last_card_save(g_rec.ix.card_id);
            }
            ss_recspan_t sp;
            ss_recindex_span(&g_rec.ix, &sp);
            LOG_SVC_INFO("SiteSentry recording: SD card %s %08lx, %lu recordings (%lu MB); %lu finished after a cut, %lu whole, %lu dropped%s",
                         b.new_card ? "new" : "known", (unsigned long)g_rec.ix.card_id, (unsigned long)sp.count,
                         (unsigned long)(sp.bytes >> 20), (unsigned long)b.recovered, (unsigned long)b.whole, (unsigned long)b.dropped,
                         b.rewritten ? ", journal rewritten" : "");
        }
        iunlock();
    }
    if (prev) hal_mem_free(prev);
    g_rec.sd_gen = gen;
    g_rec.mounted = true;
    g_rec.next_space_ms = 0;
    if (g_rec.sd == SS_SD_OK) ss_service_checkin_soon();   /* the portal sees the card's span at once */
}

static void card_step(uint64_t now)
{
    if (now < g_rec.next_card_ms) return;
    g_rec.next_card_ms = now + REC_CARD_CHECK_MS;
    if (!sd_is_media_open()) {
        if (g_rec.mounted || g_rec.sd != SS_SD_MISSING) {
            writer_abort("the SD card was taken out");
            g_rec.mounted = false;
            g_rec.sd = sd_is_detected() ? SS_SD_ERROR : SS_SD_MISSING;
            if (g_rec.sd == SS_SD_MISSING) LOG_SVC_WARN("SiteSentry recording: no SD card");
            ss_service_checkin_soon();
        }
        return;
    }
    if (!g_rec.mounted || sd_media_generation() != g_rec.sd_gen) {
        writer_abort("the SD card changed");
        card_mounted(now);
        return;
    }
    if (!g_rec.ix_ready && g_rec.cfg.mode == SS_RECMODE_RECORDING) {
        /* the mode was turned on with a card that has no recordings yet, or a check failed */
        if (g_rec.sd == SS_SD_OK || now >= g_rec.next_probe_ms) card_mounted(now);
        return;
    }
    if ((g_rec.sd == SS_SD_ERROR || g_rec.sd == SS_SD_READ_ONLY) && now >= g_rec.next_probe_ms) {
        /* a write failed, or the card was full of other files: look again once a minute */
        g_rec.next_probe_ms = now + REC_REPROBE_MS;
        ss_sd_status_t st = ss_recfs_probe(&g_ops, g_scratch, sizeof(g_scratch));
        if (st == SS_SD_OK) {
            g_rec.sd = SS_SD_OK;
            g_rec.next_space_ms = 0;
            LOG_SVC_INFO("SiteSentry recording: the SD card works again");
        } else {
            g_rec.sd = st;
        }
    }
    if (now >= g_rec.next_space_ms) {
        g_rec.next_space_ms = now + REC_SPACE_CHECK_MS;
        uint64_t total = 0, free_b = 0;
        sd_disk_info_t di;
        if (op_space(NULL, &total, &free_b) == 0) {
            g_rec.total_b = total;
            g_rec.free_b = free_b;
            if (sd_get_disk_info(&di) == 0) snprintf(g_rec.fs, sizeof(g_rec.fs), "%s", di.fs_type);
            if (card_ok()) {
                g_rec.sd = (g_rec.ix_ready && free_b < ss_recfs_reserve(total) + 2ull * SS_REC_FILE_MAX_BYTES) ? SS_SD_FULL_CYCLING : SS_SD_OK;
            }
        } else if (card_ok()) {
            g_rec.sd = SS_SD_ERROR;
            g_rec.next_probe_ms = now + REC_REPROBE_MS;
        }
    }
}

/* ---------- writing ---------- */

static void close_file(void)
{
    if (!g_rec.w_open) return;
    ss_recent_t e;
    memset(&e, 0, sizeof(e));
    int r = -1;
    uint64_t t0 = rtc_get_uptime_ms();
    if (ilock()) {
        ss_recw_detection(&g_rec.w, g_rec.w_classes, g_rec.w_peak);
        r = ss_recfs_end(&g_rec.w, &g_rec.ix, &e);
        iunlock();
    }
    g_rec.w_open = false;
    char id[32];
    ss_reckey_id(&g_rec.w_key, id, sizeof(id));
    if (r == 0) {
        g_rec.recorded++;
        char msg[96];
        snprintf(msg, sizeof(msg), "Recording saved: %lu s, %lu MB%s", (unsigned long)(e.duration_ms / 1000u),
                 (unsigned long)(e.bytes >> 20), (e.flags & SS_RECE_CUT) ? " (cut short)" : "");
        note(msg);
        LOG_SVC_INFO("SiteSentry recording %s: %lu frames, %lu ms, %lu bytes, %u writes, closed in %lu ms", id,
                     (unsigned long)g_rec.track.count, (unsigned long)e.duration_ms, (unsigned long)e.bytes, g_rec.w.writes,
                     (unsigned long)(rtc_get_uptime_ms() - t0));
        ss_soon_request(&g_rec.close_soon);
    } else {
        LOG_SVC_WARN("SiteSentry recording %s could not be saved on the SD card", id);
        g_rec.sd = SS_SD_ERROR;
        g_rec.next_probe_ms = rtc_get_uptime_ms() + REC_REPROBE_MS;
    }
}

static bool open_file(uint16_t file, const ss_recq_entry_t *e, uint64_t now)
{
    ss_reckey_t k;
    uint32_t t = clock_now();
    k.start = t ? t - (uint32_t)((uint32_t)now - e->ts_ms) / 1000u : 0;
    k.tag = g_rec.boot_tag;
    k.seq = (uint16_t)(++g_rec.seq % 10000u);
    ss_rectrack_t *tr = &g_rec.track;
    tr->width = g_rec.width ? g_rec.width : 1280;
    tr->height = g_rec.height ? g_rec.height : 720;
    tr->created_unix = k.start;
    if (!ss_rectrack_set_params(tr, g_rec.arena + e->off, e->size)) {
        LOG_SVC_WARN("SiteSentry recording: the first frame has no SPS and PPS, recording skipped");
        return false;
    }
    bool ok = false;
    if (ilock()) {
        uint64_t need = ss_recfs_reserve(g_rec.total_b) + SS_REC_FILE_MAX_BYTES;
        int removed = ss_recfs_make_room2(&g_ops, &g_rec.ix, need, g_rec.pinned_set ? &g_rec.pinned : NULL,
                                          g_rec.play_pinned_set ? &g_rec.play_pinned : NULL);
        if (removed < 0) {
            g_rec.full_other = true;
            g_rec.sd = SS_SD_ERROR;
            LOG_SVC_WARN("SiteSentry recording: the SD card is full of other files, nothing can be recorded");
        } else {
            g_rec.full_other = false;
            if (removed > 0) LOG_SVC_INFO("SiteSentry recording: %d oldest recordings overwritten to make room", removed);
            ok = ss_recfs_begin(&g_rec.w, &g_ops, &g_rec.ix, &k, tr, g_rec.stage, REC_STAGE) == 0;
        }
        iunlock();
    }
    if (!ok) return false;
    g_rec.w_open = true;
    g_rec.w_file = file;
    g_rec.w_first_ts = e->ts_ms;
    g_rec.w_key = k;
    g_rec.w_classes = g_rec.w_peak = 0;
    g_rec.since_room = 0;
    char id[32];
    ss_reckey_id(&k, id, sizeof(id));
    LOG_SVC_INFO("SiteSentry recording %s started", id);
    return true;
}

static void write_step(uint64_t now)
{
    ss_recq_entry_t batch[REC_PEEK];
    uint16_t n = 0;
    uint8_t classes = 0, peak = 0;
    if (!qlock(osWaitForever)) return;
    n = g_rec.q.decided < REC_PEEK ? g_rec.q.decided : REC_PEEK;
    for (uint16_t k = 0; k < n; k++) batch[k] = *ss_recq_peek(&g_rec.q, k);
    qunlock();
    for (uint16_t k = 0; k < n; k++) {
        const ss_recq_entry_t *e = &batch[k];
        if (e->file == SS_RECQ_DISCARD || e->file == g_rec.w_skip) continue;
        if (!g_rec.w_open || e->file != g_rec.w_file) {
            close_file();
            if (!card_ok() || !g_rec.ix_ready || !open_file(e->file, e, now)) { g_rec.w_skip = e->file; continue; }
        }
        int r = ss_recw_frame(&g_rec.w, g_rec.arena + e->off, e->size, e->ts_ms - g_rec.w_first_ts, e->key != 0);
        if (r < 0) {
            LOG_SVC_WARN("SiteSentry recording: writing to the SD card failed (%d)", r);
            close_file();   /* keeps what reached the card */
            g_rec.w_skip = e->file;
            continue;
        }
        g_rec.since_room += e->size;
        if (g_rec.since_room >= REC_ROOM_EVERY && ilock()) {
            g_rec.since_room = 0;
            (void)ss_recfs_make_room2(&g_ops, &g_rec.ix, ss_recfs_reserve(g_rec.total_b) + SS_REC_FILE_MAX_BYTES / 2u,
                                      g_rec.pinned_set ? &g_rec.pinned : NULL, g_rec.play_pinned_set ? &g_rec.play_pinned : NULL);
            iunlock();
        }
    }
    bool end = false;
    if (!qlock(osWaitForever)) return;
    ss_recq_release(&g_rec.q, n);
    if (g_rec.w_open) {
        const ss_recq_file_t *f = ss_recq_file(&g_rec.q, g_rec.w_file);
        if (f) { classes = f->classes; peak = f->peak_pct; }
        end = !f || (f->closed && ss_recq_file_drained(&g_rec.q, g_rec.w_file));
    }
    qunlock();
    if (g_rec.w_open && (classes != g_rec.w_classes || peak != g_rec.w_peak)) {
        g_rec.w_classes = classes;
        g_rec.w_peak = peak;
        ss_recw_detection(&g_rec.w, classes, peak);
    }
    if (end) close_file();
}

/* us-v4.3.1-16: format_sd, run here (the recorder's own task, the one that uses the card), never
 * in the reply path or the web task. sd_format_guarded waits at most 10 s for the card and tells
 * the supervisor the card is busy; a format running 10 minutes is restarted by the supervisor and
 * the card is then left alone (SD_STATE_FORMATTING) */
static void run_format(uint64_t now)
{
    if (!ilock_for(REC_LOCK_OTHERS_MS)) return;
    bool go = ss_fmt_take(&g_rec.fmt, (uint32_t)now);
    if (go) {
        uint8_t one = 1;
        g_rec.reset_pending = true;   /* everything on the card goes: the portal is told once */
        (void)storage_nvs_write(NVS_USER, REC_NVS_RESET, &one, sizeof(one));
    }
    iunlock();
    if (!go) return;
    LOG_SVC_WARN("SiteSentry: formatting the SD card (asked by the %s)", g_rec.fmt.by_web ? "camera's web page" : "portal");
    ss_service_checkin_soon();
    /* us-v4.3.1-18: playback lets go of the card first (it waits at most a few seconds) */
    ss_play_glue_card_away(SS_PLAY_WHY_FORMAT);
    writer_abort("the SD card is being formatted");
    uint32_t code = 0;
    int rc = sd_format_guarded(REC_FMT_LOCK_MS, &code);
    if (ilock()) {
        ss_recindex_clear(&g_rec.ix);
        g_rec.ix.card_id = 0;
        g_rec.ix_ready = false;
        g_rec.mounted = false;
        g_rec.sd = SS_SD_UNKNOWN;
        g_rec.total_b = g_rec.free_b = 0;
        g_rec.fs[0] = '\0';
        g_rec.next_card_ms = 0;
        ss_fmt_finish(&g_rec.fmt, rc, code);
        iunlock();
    }
    if (rc == SD_FMT_OK) LOG_SVC_INFO("SiteSentry: the SD card was formatted (exFAT) and opened");
    else LOG_SVC_WARN("SiteSentry: the SD card was not formatted: %s", g_rec.fmt.reason);
    ss_service_checkin_soon();
}

const char *ss_rec_format_request(const char *command_id, bool *dup)
{
    if (dup) *dup = false;
    if (!s_rec_started) return "busy: the card is in use, try again";
    ss_fmt_check_t k = { .card_in = sd_is_detected() != 0, .recovery = ss_super_recovery(),
                         .rec_upload = g_rec.up_active, .ready = g_rec.running };
    if (!ilock_for(REC_LOCK_OTHERS_MS)) return "busy: the card is in use, try again";
    const char *why = ss_fmt_request(&g_rec.fmt, command_id, &k, (uint32_t)rtc_get_uptime_ms(), dup);
    iunlock();
    if (!why && !(dup && *dup)) ss_service_checkin_soon();
    return why;
}

bool ss_rec_format_collect(char *id, size_t idn, bool *ok, char *reason, size_t rn)
{
    if (!s_rec_started || g_rec.fmt.state != SS_FMT_DONE || !ilock_for(REC_LOCK_OTHERS_MS)) return false;
    bool got = ss_fmt_collect(&g_rec.fmt, id, idn, ok, reason, rn);
    iunlock();
    return got;
}

static void writer_task(void *arg)
{
    (void)arg;
    LOG_SVC_INFO("SiteSentry recording task started");
    osDelay(3000);   /* let the card mount first */
    while (g_rec.running) {
        osDelay(REC_PASS_MS);
        uint64_t now = rtc_get_uptime_ms();
        if (g_rec.fmt.state == SS_FMT_QUEUED) run_format(now);   /* us-v4.3.1-16 */
        if (!ss_super_recovery()) card_step(now);   /* 9014: the card is left alone in recovery */

        bool rec_mode = g_rec.cfg.mode == SS_RECMODE_RECORDING;
        bool wanted = false, need_sub = false, empty = false;
        if (qlock(osWaitForever)) {
            if (g_cfg_pending) apply_config_locked((const ss_recmode_cfg_t *)&g_cfg_next);   /* 9015 */
            if (rec_mode && !g_rec.arena && !get_memory()) {
                if (!g_rec.warned_memory) {
                    LOG_SVC_WARN("SiteSentry recording: not enough memory for the recorder, nothing is recorded for now");
                    note("Not enough memory to record");
                    g_rec.warned_memory = true;
                }
            } else if (g_rec.arena) {
                g_rec.warned_memory = false;
            }
            ss_rec_inputs_t in = g_rec.in;
            in.mode = g_rec.cfg.mode;
            in.sd = g_rec.ix_ready ? g_rec.sd : (g_rec.sd == SS_SD_OK ? SS_SD_UNKNOWN : g_rec.sd);
            wanted = g_rec.have_in && g_rec.arena && ss_rec_wanted(&in);
            ss_recq_set_wanted(&g_rec.q, wanted);
            ss_recq_tick(&g_rec.q, (uint32_t)now);
            need_sub = g_rec.q.state != SS_RECQ_OFF;
            empty = g_rec.q.count == 0;
            qunlock();
        }
        subscribe(need_sub);
        if (g_rec.arena) write_step(now);
        /* once a second what is staged goes to the card in whole blocks, so a cut loses at most
         * about a second even when the scene is quiet and the bit rate low */
        if (g_rec.w_open && now >= g_rec.next_blocks_ms) {
            g_rec.next_blocks_ms = now + 1000u;
            if (ss_recw_flush_blocks(&g_rec.w) < 0) {
                LOG_SVC_WARN("SiteSentry recording: writing to the SD card failed");
                close_file();
            }
        }
        /* the memory goes back a while after recording stops being wanted and all is written */
        if (!rec_mode && g_rec.arena && empty && !g_rec.w_open) {
            if (!g_rec.unwanted_since) g_rec.unwanted_since = now ? now : 1;
            if (now - g_rec.unwanted_since >= REC_RELEASE_MS && qlock(osWaitForever)) {
                free_memory();
                qunlock();
                LOG_SVC_INFO("SiteSentry recording: memory given back");
            }
        } else {
            g_rec.unwanted_since = 0;
        }
        if (ss_soon_due(&g_rec.close_soon, now, SS_REC_CLOSE_CHECKIN_GAP_MS)) ss_service_checkin_soon();
    }
    close_file();
    subscribe(false);
    LOG_SVC_INFO("SiteSentry recording task exited");
}

/* ---------- uploads ---------- */

/* us-v4.3.1-21: the timing of the upload that just finished, for its recording_done (index lock held) */
static uint32_t g_tm_upload_ms, g_tm_card_ms;

static void add_result_ids(const char *rec_id, const char *cmd_id, bool ok, uint32_t bytes, uint32_t duration, const char *sha,
                           const char *reason, const char *detail)
{
    /* the index lock is held */
    int slot = -1;
    uint32_t oldest = 0xffffffffu;
    for (int i = 0; i < REC_RESULTS; i++) {
        if (!g_rec.res[i].used) { slot = i; break; }
        if (g_rec.res[i].serial < oldest) { oldest = g_rec.res[i].serial; slot = i; }
    }
    rec_result_t *x = &g_rec.res[slot];
    memset(x, 0, sizeof(*x));
    x->used = true;
    x->serial = ++g_rec.next_serial;
    x->ok = ok;
    snprintf(x->rec_id, sizeof(x->rec_id), "%s", rec_id);
    snprintf(x->cmd_id, sizeof(x->cmd_id), "%s", cmd_id);
    x->bytes = bytes;
    x->duration_ms = duration;
    if (sha) snprintf(x->sha256, sizeof(x->sha256), "%s", sha);
    if (reason) snprintf(x->reason, sizeof(x->reason), "%s", reason);
    if (detail) snprintf(x->detail, sizeof(x->detail), "%s", detail);
    if (ok) { x->upload_ms = g_tm_upload_ms; x->card_ms = g_tm_card_ms; }
    if (ok) LOG_SVC_INFO("SiteSentry recording %s uploaded (%lu bytes)", x->rec_id, (unsigned long)bytes);
    else LOG_SVC_WARN("SiteSentry recording %s not uploaded: %s (%s)", x->rec_id, reason ? reason : "", detail ? detail : "");
}

/* us-v4.3.1-21: one result for each command id the request ended with (its own and its aliases) */
static void add_results(const ss_recup_ended_t *e, bool ok, uint32_t bytes, uint32_t duration, const char *sha,
                        const char *reason, const char *detail)
{
    for (uint8_t k = 0; k < e->n; k++) add_result_ids(e->rec_id, e->cmd[k], ok, bytes, duration, sha, reason, detail);
}

/* ends a slot's request with a result for every command id it had (the index lock is held) */
static void end_slot(int slot, bool ok, uint32_t bytes, uint32_t duration, const char *sha, const char *reason, const char *detail)
{
    ss_recup_ended_t *e = &g_ended[SS_RECUP_SLOTS];
    ss_recup_end(&g_rec.uq, slot, e);
    if (e->n == 0) {   /* not in the queue (cannot happen): still answer its command */
        e->n = 1;
        snprintf(e->rec_id, sizeof(e->rec_id), "%s", g_rec.req[slot].up.recording_id);
        snprintf(e->cmd[0], sizeof(e->cmd[0]), "%s", g_rec.req[slot].cmd_id);
    }
    add_results(e, ok, bytes, duration, sha, reason, detail);
    memset(&g_rec.req[slot], 0, sizeof(g_rec.req[slot]));
}

#define REPLACED_DETAIL "a newer upload replaced it"

static void fail_request(int slot, const char *reason, const char *detail)
{
    if (!ilock()) return;
    end_slot(slot, false, 0, 0, NULL, reason, detail);
    iunlock();
    ss_service_checkin_soon();
}

const char *ss_rec_upload_request(const char *command_id, const cJSON *raw)
{
    if (!s_rec_started || !command_id || !raw) return "recording is not running on this camera";
    if (!ilock_for(REC_LOCK_OTHERS_MS)) return "busy";   /* 9015: bounded (the webhook task) */
    char why[64];
    if (!ss_parse_upload_recording(raw, &g_newup, why, sizeof(why))) {
        iunlock();
        return "the upload address could not be read";
    }
    /* us-v4.3.1-21: the queue decides (ss_recup_admit): a duplicate, the same recording joined,
       earlier player uploads ended ("replaced"), or a new slot */
    int slot = -1, nend = 0;
    ss_recup_admit_t a = ss_recup_admit(&g_rec.uq, command_id, g_newup.recording_id, g_newup.replace, &slot,
                                        g_ended, SS_RECUP_SLOTS, &nend);
    for (int k = 0; k < nend; k++) {
        add_results(&g_ended[k], false, 0, 0, NULL, "replaced", REPLACED_DETAIL);
        if (g_ended[k].slot >= 0) memset(&g_rec.req[g_ended[k].slot], 0, sizeof(g_rec.req[0]));
    }
    bool cut = false;
    for (int i = 0; i < REC_UPLOADS; i++) if (g_rec.uq.s[i].used && g_rec.uq.s[i].cancel) cut = true;
    if (a != SS_RECUP_NEW) {
        iunlock();
        if (nend) ss_service_checkin_soon();
        if (a == SS_RECUP_FULL) return "busy: 4 recordings are already waiting to upload";
        if (a == SS_RECUP_ALIAS)
            LOG_SVC_INFO("SiteSentry recording %s: asked for again (%s), already on its way", g_newup.recording_id, command_id);
        return NULL;
    }
    rec_req_t *r = &g_rec.req[slot];
    memset(r, 0, sizeof(*r));
    r->up = g_newup;
    r->used = true;
    snprintf(r->cmd_id, sizeof(r->cmd_id), "%s", command_id);
    uint64_t now = rtc_get_uptime_ms();
    uint64_t use_ms = REC_URL_NO_CLOCK_MS;
    uint32_t t = clock_now();
    if (r->up.expires_at > 0 && t) {
        int64_t left = (r->up.expires_at - (int64_t)t - REC_URL_MARGIN_S) * 1000;
        if (left < 60000) left = 60000;
        if (left > 2 * 3600 * 1000) left = 2 * 3600 * 1000;
        use_ms = (uint64_t)left;
    }
    r->url_until_ms = now + use_ms;
    r->next_try_ms = now;
    bool replace = r->up.replace;
    iunlock();
    if (nend) ss_service_checkin_soon();
    LOG_SVC_INFO("SiteSentry recording %s: upload asked for%s%s", g_newup.recording_id, replace ? " (to watch)" : "",
                 cut ? ", the one being sent stops" : "");
    return NULL;
}

typedef struct {
    ss_recsrc_t src;
    mbedtls_sha256_context sha;
    bool gave_way;
    bool replaced;                   /* us-v4.3.1-21: stopped by a newer upload to watch */
    uint64_t card_cycles;            /* us-v4.3.1-21: time spent reading the card, in CPU cycles */
    uint32_t wait_ms;                /* and waiting out detect bursts */
} up_in_t;

/* us-v4.3.1-21: the CPU's cycle counter (read only, never reset), for the card's share of an upload */
static uint32_t up_cycles(void)
{
    static bool started;
    if (!started) {
        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
        DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
        started = true;
    }
    return DWT->CYCCNT;
}

/* us-v4.3.1-21: a newer replace request marked the one being sent (no lock: one flag read) */
static bool up_cancelled(void)
{
    int k = g_up_slot;
    return k >= 0 && k < SS_RECUP_SLOTS && g_rec.uq.s[k].cancel;
}

static up_in_t g_in IN_PSRAM;

static int body_read(void *ctx, uint8_t *buf, int len)
{
    up_in_t *in = (up_in_t *)ctx;
    /* DECISION: a burst's photos go first, as for clips: the recording waits (the connection
     * stays open); after 30 seconds it gives up and tries again later */
    uint32_t waited = 0;
    if (up_cancelled()) { in->replaced = true; return -1; }
    while (ss_burst_active()) {
        if (up_cancelled()) { in->replaced = true; return -1; }
        if (waited >= REC_PAUSE_MAX_MS) { in->gave_way = true; return -1; }
        osDelay(100);
        waited += 100;
        in->wait_ms += 100;
    }
    uint32_t c0 = up_cycles();
    int n = ss_recsrc_read(&in->src, buf, (uint32_t)len);
    in->card_cycles += (uint32_t)(up_cycles() - c0);
    if (n > 0) {
        mbedtls_sha256_update(&in->sha, buf, (size_t)n);
        g_rec.up_sent += (uint64_t)n;
    }
    return n;
}

static void upload_one(int slot)
{
    if (!ilock()) return;
    g_job = g_rec.req[slot];
    g_rec.uq.s[slot].in_flight = true;   /* us-v4.3.1-21: a replace now cuts it instead of ending it */
    g_up_slot = slot;
    ss_reckey_t key;
    bool parsed = ss_reckey_parse(g_job.up.recording_id, &key);
    int32_t i = parsed && g_rec.ix_ready ? ss_recindex_find(&g_rec.ix, &key) : -1;
    const char *reason = NULL, *detail = NULL;
    if (!g_rec.mounted || g_rec.sd == SS_SD_MISSING) { reason = "no_card"; detail = "there is no SD card in the camera"; }
    else if (!g_rec.ix_ready) { reason = "card_error"; detail = "the SD card cannot be read"; }
    else if (i < 0 || (g_rec.ix.e[i].flags & (SS_RECE_GONE | SS_RECE_REMOVED))) { reason = "gone"; detail = "the camera no longer has this recording"; }
    else if (g_rec.ix.e[i].flags & SS_RECE_OPEN) { reason = "gone"; detail = "the recording is not finished"; }
    uint32_t duration = i >= 0 ? g_rec.ix.e[i].duration_ms : 0;
    if (!reason) { g_rec.pinned = key; g_rec.pinned_set = true; }
    iunlock();
    if (reason) { fail_request(slot, reason, detail); return; }

    /* the recording's frames from its side file */
    char mp4[SS_REC_PATH_MAX], idx[SS_REC_PATH_MAX];
    ss_reckey_paths(&key, NULL, mp4, idx, sizeof(mp4));
    uint32_t isz = 0;
    uint32_t cap = (op_size(NULL, idx, &isz) == 0 && isz > SS_RECIDX_HEADER_BYTES) ? (isz - SS_RECIDX_HEADER_BYTES) / 8u + 8u : 0;
    uint32_t *s = cap ? (uint32_t *)hal_mem_alloc_large(cap * 4u) : NULL;
    uint32_t *ts = cap ? (uint32_t *)hal_mem_alloc_large(cap * 4u) : NULL;
    uint8_t *head = NULL;
    ss_rectrack_t t;
    ss_rectrack_init(&t, s, ts, (s && ts) ? cap : 0);
    int status = 0;
    if (!s || !ts) {
        reason = cap ? "card_error" : "gone";
        detail = cap ? "not enough memory to read the recording" : "its files are missing on the card";
    } else if (!ss_recfs_load_track(&g_ops, &key, &t, g_uscratch, sizeof(g_uscratch))) {
        reason = "gone";
        detail = "its files are missing or damaged on the card";
        if (ilock()) { ss_recfs_gone(&g_ops, &g_rec.ix, &key, SS_RECGONE_MISSING); iunlock(); }
    } else if (g_job.up.max_bytes && ss_recmp4_faststart_size(&t) > g_job.up.max_bytes) {
        reason = "too_big";
        detail = "the recording is bigger than the portal allows";
    } else {
        uint32_t hs = ss_recmp4_faststart_head_size(&t);
        head = (uint8_t *)hal_mem_alloc_large(hs);
        if (!head || ss_recsrc_open(&g_in.src, &g_ops, &key, &t, head, hs) != 0) {
            reason = "card_error";
            detail = "the recording could not be read from the SD card";
        }
    }
    if (reason) {
        if (head) hal_mem_free(head);
        if (s) hal_mem_free(s);
        if (ts) hal_mem_free(ts);
        if (ilock()) { g_rec.pinned_set = false; iunlock(); }
        fail_request(slot, reason, detail);
        return;
    }

    g_in.gave_way = false;
    g_in.replaced = false;
    g_in.card_cycles = 0;
    g_in.wait_ms = 0;
    mbedtls_sha256_init(&g_in.sha);
    mbedtls_sha256_starts(&g_in.sha, 0);
    snprintf(g_rec.up_id, sizeof(g_rec.up_id), "%s", g_job.up.recording_id);
    snprintf(g_rec.up_cmd, sizeof(g_rec.up_cmd), "%s", g_job.cmd_id);
    g_rec.up_sent = 0;
    g_rec.up_total = g_in.src.total;
    g_rec.up_active = true;
    ss_service_checkin_soon();   /* the portal sees "uploading" and the size at once */

    network_tls_config_t tls;
    webhook_service_clip_tls(&tls);
    http_client_config_t cfg = {
        .url = g_job.up.url,
        .method = HTTP_METHOD_PUT,
        .content_type = "video/mp4",
        .timeout_ms = REC_PUT_TIMEOUT_MS,
        .tls_config = (const http_client_tls_config_t *)&tls,
    };
    uint64_t t0 = rtc_get_uptime_ms();
    http_client_handle_t client = http_client_init(&cfg);
    if (client) {
        /* the portal's headers only: never the camera's own webhook secret */
        for (int k = 0; k < g_job.up.header_count; k++) http_client_set_header(client, g_job.up.headers[k].name, g_job.up.headers[k].value);
        http_client_set_body_reader(client, body_read, &g_in, (int)g_in.src.total);
        int ret = http_client_perform(client);
        if (ret == 0) {
            status = http_client_get_status_code(client);
        } else {
            LOG_SVC_WARN("SiteSentry recording %s: upload not answered (%d) after %lu of %lu bytes%s", g_job.up.recording_id, ret,
                         (unsigned long)g_rec.up_sent, (unsigned long)g_in.src.total,
                         g_in.replaced ? ", stopped for a newer upload to watch" : g_in.gave_way ? ", gave way to a detect burst" : "");
        }
        http_client_cleanup(client);
    }
    ss_recsrc_close(&g_in.src);
    uint8_t digest[32];
    char hex[65];
    mbedtls_sha256_finish(&g_in.sha, digest);
    mbedtls_sha256_free(&g_in.sha);
    for (int k = 0; k < 32; k++) snprintf(hex + 2 * k, 3, "%02x", digest[k]);
    uint32_t total = (uint32_t)g_in.src.total;
    hal_mem_free(head);
    hal_mem_free(s);
    hal_mem_free(ts);
    g_rec.up_active = false;

    if (!ilock()) { g_up_slot = -1; return; }
    g_up_slot = -1;
    g_rec.pinned_set = false;
    rec_req_t *r = &g_rec.req[slot];
    if (!r->used || strcmp(r->cmd_id, g_job.cmd_id) != 0) { iunlock(); return; }
    uint64_t now = rtc_get_uptime_ms();
    if (status >= 200 && status < 300) {
        /* every byte had gone before a replace could cut it: it counts as uploaded */
        uint32_t ms = (uint32_t)(now - t0);
        uint32_t mhz = SystemCoreClock / 1000000u;
        uint32_t card_ms = mhz ? (uint32_t)(g_in.card_cycles / mhz / 1000u) : 0;
        uint32_t net_ms = ms > card_ms + g_in.wait_ms ? ms - card_ms - g_in.wait_ms : 1;
        LOG_SVC_INFO("SiteSentry recording %s: %lu bytes in %lu ms (reading the card %lu ms, waiting for bursts %lu ms, "
                     "the rest at %lu kbit/s)", r->up.recording_id, (unsigned long)total, (unsigned long)ms,
                     (unsigned long)card_ms, (unsigned long)g_in.wait_ms, (unsigned long)((uint64_t)total * 8u / net_ms));
        g_tm_upload_ms = ms;
        g_tm_card_ms = card_ms;
        end_slot(slot, true, total, duration, hex, NULL, NULL);
        g_tm_upload_ms = g_tm_card_ms = 0;
        iunlock();
        ss_service_checkin_soon();
    } else if (g_rec.uq.s[slot].cancel) {
        /* us-v4.3.1-21: a newer upload to watch replaced it: no retry */
        end_slot(slot, false, 0, 0, NULL, "replaced", REPLACED_DETAIL);
        iunlock();
        ss_service_checkin_soon();
    } else if (status > 0) {
        char d[96];
        snprintf(d, sizeof(d), "the server refused the upload (%d)", status);
        end_slot(slot, false, 0, 0, NULL, status == 413 ? "too_big" : "refused", d);
        iunlock();
        ss_service_checkin_soon();
    } else {
        /* DECISION: no answer: the same address is tried again from the start of the file (simpler
         * than resuming part way, and Storage keeps nothing of a PUT that did not finish), less and
         * less often, until the address runs out */
        if (r->net_failures < 16) r->net_failures++;
        uint64_t wait = (uint64_t)REC_RETRY_MIN_MS << (r->net_failures - 1 < 5 ? r->net_failures - 1 : 5);
        if (wait > REC_RETRY_MAX_MS) wait = REC_RETRY_MAX_MS;
        r->next_try_ms = now + wait;
        g_rec.uq.s[slot].in_flight = false;
        if (r->next_try_ms >= r->url_until_ms) {
            end_slot(slot, false, 0, 0, NULL, "expired", "the upload address expired before the camera could send it");
            iunlock();
            ss_service_checkin_soon();
            return;
        }
        iunlock();
    }
}

static void upload_task(void *arg)
{
    (void)arg;
    osDelay(4000);
    while (g_rec.running) {
        osDelay(300);
        if (ss_burst_active() || !webhook_service_is_enabled()) continue;
        int slot = -1;
        uint64_t now = rtc_get_uptime_ms();
        if (ilock()) {
            bool ready[REC_UPLOADS] = { false };
            for (int i = 0; i < REC_UPLOADS; i++) {
                rec_req_t *r = &g_rec.req[i];
                if (!r->used) continue;
                if (now >= r->url_until_ms) {
                    end_slot(i, false, 0, 0, NULL, "expired", "the upload address expired before the camera could send it");
                    continue;
                }
                ready[i] = now >= r->next_try_ms;
            }
            /* us-v4.3.1-21: uploads to watch first, then the oldest (was: the lowest slot) */
            slot = ss_recup_pick(&g_rec.uq, ready);
            iunlock();
        }
        if (slot >= 0) upload_one(slot);
    }
}

/* ---------- the API ---------- */

void ss_rec_start(void)
{
    if (s_rec_started) return;
    memset(&g_rec, 0, sizeof(g_rec));
    ss_recmode_defaults(&g_rec.cfg);
    g_rec.sub = VIDEO_HUB_INVALID_SUBSCRIBER_ID;
    g_rec.sd = SS_SD_UNKNOWN;
    g_rec.boot_tag = (uint16_t)(random32() & 0xffffu);
    if (!g_rec.boot_tag) g_rec.boot_tag = 1;
    ss_recindex_init(&g_rec.ix, NULL, 0, grow);
    uint8_t rst = 0;
    if (storage_nvs_read(NVS_USER, REC_NVS_RESET, &rst, sizeof(rst)) == (int)sizeof(rst) && rst == 1) g_rec.reset_pending = true;
    if (!s_qmx) s_qmx = osMutexNew(NULL);    /* kept over a stop and start */
    if (!s_ixmx) s_ixmx = osMutexNew(NULL);
    if (!s_qmx || !s_ixmx) { LOG_SVC_ERROR("SiteSentry recording: init failed"); return; }
    g_rec.running = true;
    osThreadAttr_t wa = { .name = "ss_rec", .stack_size = REC_TASK_STACK, .stack_mem = rec_wstack,
                          .priority = osPriorityLow2 };   /* above uploads, below detection and the encoder */
    osThreadAttr_t ua = { .name = "ss_recup", .stack_size = REC_TASK_STACK, .stack_mem = rec_ustack,
                          .priority = osPriorityLow };
    g_rec.wtask = osThreadNew(writer_task, NULL, &wa);
    g_rec.utask = osThreadNew(upload_task, NULL, &ua);
    if (!g_rec.wtask || !g_rec.utask) {
        g_rec.running = false;
        LOG_SVC_ERROR("SiteSentry recording: tasks not started");
        return;
    }
    s_rec_started = true;
}

void ss_rec_stop(void)
{
    if (!s_rec_started) return;
    g_rec.running = false;
    osThreadJoin(g_rec.wtask);
    osThreadTerminate(g_rec.wtask);
    osThreadJoin(g_rec.utask);
    osThreadTerminate(g_rec.utask);
    if (qlock(osWaitForever)) { free_memory(); qunlock(); }
    s_rec_started = false;
}

void ss_rec_set_config(const ss_recmode_cfg_t *cfg)
{
    if (!cfg || !s_rec_started) return;
    /* 9015: called with the SiteSentry lock held: never waits long; the writer takes it later */
    if (!qlock(REC_LOCK_OTHERS_MS)) {
        g_cfg_next = *cfg;
        g_cfg_pending = true;
        return;
    }
    apply_config_locked(cfg);
    qunlock();
}

static void apply_config_locked(const ss_recmode_cfg_t *cfg)
{
    g_cfg_pending = false;
    bool resize = g_rec.cfg.max_s != cfg->max_s;
    g_rec.cfg = *cfg;
    if (g_rec.arena) {
        ss_recq_config(&g_rec.q, (uint32_t)cfg->pre_s * 1000u, (uint32_t)cfg->post_s * 1000u, (uint32_t)cfg->max_s * 1000u,
                       SS_REC_FILE_MAX_BYTES - 1024u * 1024u);
        /* a longer max_s needs a bigger frame table: taken again once the queue is empty */
        if (resize && g_rec.q.count == 0 && !g_rec.w_open) free_memory();
    }
    LOG_SVC_INFO("SiteSentry: record mode %s (%us before, %us after, files up to %us)", ss_recmode_name(cfg->mode), cfg->pre_s,
                 cfg->post_s, cfg->max_s);
}

void ss_rec_set_inputs(const ss_rec_inputs_t *in)
{
    if (!in || !s_rec_started) return;
    if (qlock(REC_LOCK_OTHERS_MS)) {   /* 9015: bounded (the SiteSentry task) */
        g_rec.in = *in;
        g_rec.have_in = true;
        qunlock();
    }
}

void ss_rec_detection(uint8_t classes, uint8_t peak_pct)
{
    if (!s_rec_started || !classes || !qlock(50)) return;
    bool was = g_rec.q.state == SS_RECQ_RECORDING;
    ss_recq_detect(&g_rec.q, (uint32_t)rtc_get_uptime_ms(), classes, peak_pct);
    bool now = g_rec.q.state == SS_RECQ_RECORDING;
    qunlock();
    if (!was && now) LOG_SVC_INFO("SiteSentry recording: detection, recording from the pre-roll");
}

uint8_t ss_rec_state_code(void)
{
    return s_rec_started ? (uint8_t)g_rec.q.state : 0;
}

bool ss_rec_watching(void)
{
    return s_rec_started && g_rec.q.state != SS_RECQ_OFF;
}

ss_sd_status_t ss_rec_sd_status(bool *card_in)
{
    if (card_in) *card_in = sd_is_media_open() ? true : false;
    if (!sd_is_media_open()) return sd_is_detected() ? SS_SD_ERROR : SS_SD_MISSING;
    return s_rec_started && g_rec.mounted ? g_rec.sd : SS_SD_UNKNOWN;   /* 9017: g_rec only once started */
}

void ss_rec_build_upload(cJSON *root, ss_rec_sent_t *sent)
{
    if (sent) memset(sent, 0, sizeof(*sent));
    if (!s_rec_started || !root || !ilock_for(REC_LOCK_OTHERS_MS)) return;   /* 9015: bounded (uploads) */
    if (g_rec.ix_ready && g_rec.mounted && g_rec.sd != SS_SD_MISSING) ss_recindex_add_to_upload(&g_rec.ix, root, sent);
    if (g_rec.reset_pending) {   /* us-v4.3.1-16: the card was formatted: every recording is gone */
        cJSON_AddTrueToObject(root, "recordings_reset");
        if (sent) sent->reset = 1;
    }
    cJSON *done = NULL, *failed = NULL;
    for (int i = 0; i < REC_RESULTS; i++) {
        const rec_result_t *x = &g_rec.res[i];
        if (!x->used) continue;
        cJSON *e = cJSON_CreateObject();
        if (!e) break;
        cJSON_AddStringToObject(e, "id", x->rec_id);
        cJSON_AddStringToObject(e, "command_id", x->cmd_id);
        if (x->ok) {
            cJSON_AddNumberToObject(e, "bytes", x->bytes);
            cJSON_AddStringToObject(e, "sha256", x->sha256);
            cJSON_AddNumberToObject(e, "duration_ms", x->duration_ms);
            cJSON_AddStringToObject(e, "content_type", "video/mp4");
            if (x->upload_ms) {   /* us-v4.3.1-21: how long the PUT took, and the card's part of it */
                cJSON_AddNumberToObject(e, "upload_ms", x->upload_ms);
                cJSON_AddNumberToObject(e, "card_ms", x->card_ms);
            }
            if (!done) done = cJSON_AddArrayToObject(root, "recording_done");
            cJSON_AddItemToArray(done, e);
        } else {
            cJSON_AddStringToObject(e, "reason", x->reason);
            cJSON_AddStringToObject(e, "detail", x->detail);
            if (!failed) failed = cJSON_AddArrayToObject(root, "recording_failed");
            cJSON_AddItemToArray(failed, e);
        }
        if (sent && sent->result_count < SS_REC_RESULTS_MAX) sent->results[sent->result_count++] = x->serial;
        else break;
    }
    iunlock();
}

void ss_rec_upload_done(const ss_rec_sent_t *sent)
{
    if (!s_rec_started || !sent || !ilock_for(REC_LOCK_OTHERS_MS)) return;   /* 9015: bounded; sent again next time */
    static uint8_t jr[2 * SS_REC_REPORT_MAX * SS_RECJ_BYTES] IN_PSRAM;
    uint32_t n = ss_recindex_confirm(&g_rec.ix, sent, jr, 2 * SS_REC_REPORT_MAX);
    if (n && g_rec.ix_ready && g_rec.mounted && card_ok()) (void)ss_recj_append(&g_ops, jr, n);
    if (g_rec.reset_pending && !ss_fmt_reset_after_upload(true, sent->reset != 0, ss_fmt_active(&g_rec.fmt))) {   /* us-v4.3.1-16 */
        uint8_t zero = 0;
        g_rec.reset_pending = false;
        (void)storage_nvs_write(NVS_USER, REC_NVS_RESET, &zero, sizeof(zero));
    }
    for (uint8_t k = 0; k < sent->result_count; k++) {
        for (int i = 0; i < REC_RESULTS; i++) {
            if (g_rec.res[i].used && g_rec.res[i].serial == sent->results[k]) memset(&g_rec.res[i], 0, sizeof(g_rec.res[i]));
        }
    }
    iunlock();
}

bool ss_rec_has_status(void)
{
    /* 9014: a card the camera does not use (dead, left alone, held in recovery) is always reported */
    /* us-v4.3.1-16: always (record_mode and sd on every upload), so the portal sees why a card is not used */
    return s_rec_started;
}

void ss_rec_status_json(cJSON *st)
{
    if (!st || !s_rec_started) return;
    cJSON_AddStringToObject(st, "record_mode", ss_recmode_name(g_rec.cfg.mode));
    ss_rec_inputs_t in;
    bool recording = false;
    uint32_t dropped = 0;
    if (qlock(REC_LOCK_OTHERS_MS)) {   /* 9015: bounded (the web page, the uploads) */
        in = g_rec.in;
        recording = g_rec.q.state == SS_RECQ_RECORDING;
        dropped = g_rec.q.dropped;
        qunlock();
    } else {
        memset(&in, 0, sizeof(in));
    }
    if (!ilock_for(REC_LOCK_OTHERS_MS)) {   /* 9015 */
        cJSON_AddStringToObject(st, "recording_busy", "the recorder is busy with the SD card");
        return;
    }
    in.mode = g_rec.cfg.mode;
    in.sd = g_rec.ix_ready ? g_rec.sd : (g_rec.sd == SS_SD_OK ? SS_SD_UNKNOWN : g_rec.sd);
    in.recording = recording;
    if (g_rec.cfg.mode == SS_RECMODE_RECORDING) {
        cJSON *r = cJSON_AddObjectToObject(st, "recording");
        if (r) {
            cJSON_AddStringToObject(r, "state", ss_rec_state(&in));
            cJSON_AddNumberToObject(r, "pre_s", g_rec.cfg.pre_s);
            cJSON_AddNumberToObject(r, "post_s", g_rec.cfg.post_s);
            cJSON_AddNumberToObject(r, "max_s", g_rec.cfg.max_s);
            cJSON_AddNumberToObject(r, "dropped_frames", dropped);
            cJSON_AddNumberToObject(r, "recorded", g_rec.recorded);
            cJSON_AddNumberToObject(r, "memory_kb", g_rec.arena_cap / 1024u);
        }
    }
    /* us-v4.3.1-16: sitesentry.sd on every upload: the guard's reason, a format, a busy card */
    cJSON *sd = cJSON_AddObjectToObject(st, "sd");
    if (sd) {
        sd_disk_info_t di;
        int dr = sd_get_disk_info(&di);
        ss_sdv_in_t vin = { .formatting = ss_fmt_active(&g_rec.fmt), .card_in = sd_is_detected() != 0,
                            .open = sd_is_media_open() != 0, .info_rc = dr, .problem = sd_problem_text() };
        const char *why = NULL;
        ss_sdv_t v = ss_sd_view(&vin, &why);
        const char *name = ss_sdv_name(v);
        ss_sd_status_t s = SS_SD_OK;
        if (!name) {
            s = ss_rec_sd_status(NULL);
            if (s == SS_SD_UNKNOWN) s = SS_SD_OK;
            name = ss_sd_status_name(s);
            why = ss_sd_status_reason(s, g_rec.full_other);
        }
        cJSON_AddStringToObject(sd, "status", name);
        if (why) cJSON_AddStringToObject(sd, "reason", why);
        if (name != g_rec.sd_said || why != g_rec.sd_why) {
            g_rec.sd_said = name;
            g_rec.sd_why = why;
            LOG_SVC_INFO("SiteSentry: SD card %s%s%s", name, why ? ": " : "", why ? why : "");
        }
        if (v == SS_SDV_RECORDER && s != SS_SD_MISSING) {
            uint64_t total = g_rec.total_b, free_b = g_rec.free_b;
            const char *fs = g_rec.fs;
            if (!total && dr == 0) { total = (uint64_t)di.total_KBytes << 10; free_b = (uint64_t)di.free_KBytes << 10; fs = di.fs_type; }
            if (total) {
                cJSON_AddNumberToObject(sd, "size_mb", (double)(total >> 20));
                cJSON_AddNumberToObject(sd, "free_mb", (double)(free_b >> 20));
                if (fs[0]) cJSON_AddStringToObject(sd, "fs", fs);
            }
        }
        ss_recspan_t sp;
        memset(&sp, 0, sizeof(sp));
        if (g_rec.ix_ready && v == SS_SDV_RECORDER && s != SS_SD_MISSING) ss_recindex_span(&g_rec.ix, &sp);
        char iso[24];
        if (sp.oldest) { ss_rec_iso(sp.oldest, iso, sizeof(iso)); cJSON_AddStringToObject(sd, "oldest", iso); }
        else cJSON_AddNullToObject(sd, "oldest");
        if (sp.newest) { ss_rec_iso(sp.newest, iso, sizeof(iso)); cJSON_AddStringToObject(sd, "newest", iso); }
        else cJSON_AddNullToObject(sd, "newest");
        cJSON_AddNumberToObject(sd, "count", sp.count);
        /* us-v4.3.1-20: failed block writes and reads since start-up, and the last FileX error with
         * its operation and path (9019: the recorder's card_error was FileX 0x08 on /rec/probe.tmp,
         * which only the log showed) */
        {
            uint32_t we = 0, re = 0;
            sd_fx_error_t fe;
            char hex[8];
            sd_get_errors(&we, &re, &fe);
            cJSON_AddNumberToObject(sd, "write_errors", we);
            cJSON_AddNumberToObject(sd, "read_errors", re);
            if (fe.status) {
                cJSON *e = cJSON_AddObjectToObject(sd, "last_fx_error");
                if (e) {
                    snprintf(hex, sizeof(hex), "0x%02lX", (unsigned long)(fe.status & 0xFFu));
                    cJSON_AddStringToObject(e, "code", hex);
                    cJSON_AddStringToObject(e, "op", fe.op);
                    cJSON_AddStringToObject(e, "path", fe.path);
                    cJSON_AddNumberToObject(e, "age_s", (double)(((uint32_t)rtc_get_uptime_ms() - fe.at_ms) / 1000u));
                    cJSON_AddNumberToObject(e, "count", fe.count);
                }
            }
        }
        if (g_rec.fmt.ran) {
            cJSON *f = cJSON_AddObjectToObject(sd, "format");
            if (f) {
                bool act = ss_fmt_active(&g_rec.fmt);
                cJSON_AddStringToObject(f, "state", act ? "running" : g_rec.fmt.ok ? "done" : "failed");
                cJSON_AddStringToObject(f, "by", g_rec.fmt.by_web ? "web" : "portal");
                if (act) cJSON_AddNumberToObject(f, "since_s", (double)(((uint32_t)rtc_get_uptime_ms() - g_rec.fmt.since_ms) / 1000u));
                else if (!g_rec.fmt.ok) cJSON_AddStringToObject(f, "reason", g_rec.fmt.reason);
                /* us-v4.3.1-20: failed write tries during the format, and the card's check */
                sd_format_result_t fr;
                sd_format_last(&fr);
                if (!act && fr.ran) {
                    cJSON_AddNumberToObject(f, "write_errors", fr.write_errors);
                    if (fr.checked && fr.check_step == SD_VFY_OK) cJSON_AddStringToObject(f, "check", "passed");
                    else if (fr.checked) {
                        cJSON *c = cJSON_AddObjectToObject(f, "check");
                        if (c) {
                            char hex[8];
                            snprintf(hex, sizeof(hex), "0x%02lX", (unsigned long)(fr.check_status & 0xFFu));
                            cJSON_AddStringToObject(c, "step", sd_vfy_step_text(fr.check_step));
                            cJSON_AddStringToObject(c, "fx_status", hex);
                            cJSON_AddNumberToObject(c, "at_pct", fr.check_pct);
                            cJSON_AddNumberToObject(c, "sector", fr.check_sector);
                        }
                    }
                }
            }
        }
    }
    if (g_rec.up_active) {
        cJSON *u = cJSON_AddObjectToObject(st, "recording_upload");
        if (u) {
            cJSON_AddStringToObject(u, "id", g_rec.up_id);
            cJSON_AddStringToObject(u, "command_id", g_rec.up_cmd);
            cJSON_AddNumberToObject(u, "sent_bytes", (double)g_rec.up_sent);
            cJSON_AddNumberToObject(u, "total_bytes", (double)g_rec.up_total);
        }
    }
    iunlock();
}

/* ---------- us-v4.3.1-18: playback (ss_play_glue.c) reads the card through these ---------- */

const ss_recfs_ops_t *ss_rec_card_ops(void)
{
    return &g_ops;
}

const char *ss_rec_play_pin(const char *recording_id, ss_reckey_t *key, bool *open, uint32_t *duration_ms, bool pin)
{
    if (open) *open = false;
    if (duration_ms) *duration_ms = 0;
    if (!s_rec_started || !g_rec.running) return SS_PLAY_WHY_NOT_READY;
    ss_reckey_t k;
    if (!recording_id || !ss_reckey_parse(recording_id, &k)) return SS_PLAY_WHY_GONE;
    if (!ilock_for(REC_LOCK_OTHERS_MS)) return SS_PLAY_WHY_CARD;   /* bounded: a damaged card's replay holds it */
    const char *why = NULL;
    int32_t i = g_rec.ix_ready ? ss_recindex_find(&g_rec.ix, &k) : -1;
    if (g_rec.fmt.state == SS_FMT_QUEUED || g_rec.fmt.state == SS_FMT_RUNNING) why = SS_PLAY_WHY_FORMAT;
    else if (!g_rec.mounted || g_rec.sd == SS_SD_MISSING) why = SS_PLAY_WHY_NO_CARD;
    else if (!g_rec.ix_ready) why = SS_PLAY_WHY_CARD;
    else if (i < 0 || (g_rec.ix.e[i].flags & (SS_RECE_GONE | SS_RECE_REMOVED))) why = SS_PLAY_WHY_GONE;
    if (!why) {
        if (pin) {
            g_rec.play_pinned = k;
            g_rec.play_pinned_set = true;
        }
        if (open) *open = (g_rec.ix.e[i].flags & SS_RECE_OPEN) != 0;
        if (duration_ms) *duration_ms = g_rec.ix.e[i].duration_ms;
        if (key) *key = k;
    }
    iunlock();
    return why;
}

bool ss_rec_play_still_open(const ss_reckey_t *key)
{
    bool open = false;
    if (!s_rec_started || !key || !ilock_for(REC_LOCK_OTHERS_MS)) return false;
    int32_t i = g_rec.ix_ready ? ss_recindex_find(&g_rec.ix, key) : -1;
    if (i >= 0) open = (g_rec.ix.e[i].flags & SS_RECE_OPEN) != 0;
    iunlock();
    return open;
}

void ss_rec_play_unpin(void)
{
    if (!s_rec_started) return;
    if (ilock_for(REC_LOCK_OTHERS_MS)) {
        g_rec.play_pinned_set = false;
        iunlock();
    } else {
        g_rec.play_pinned_set = false;   /* a bool: the worst is one pass that still skips it */
    }
}

bool ss_rec_format_busy(void)
{
    return s_rec_started && (g_rec.fmt.state == SS_FMT_QUEUED || g_rec.fmt.state == SS_FMT_RUNNING);
}
