/**
 * @file ss_clip_glue.c
 * @brief SiteSentry fork: alarm clips on the camera. See ss_clip_glue.h, ss_clip.h (the rules,
 *        host tested) and docs/SITESENTRY.md "Alarm clips".
 *
 * Memory: the rolling buffer (the "arena", max_mb, default 4 MB) and a 512 frame table come from
 * the PSRAM pool only while clips are on and detect mode is looking; they are given back when it
 * stops. The clip list (8 clips, with their upload addresses) and the task stack are static, in
 * PSRAM.
 */
#include "ss_clip_glue.h"
#include "ss_clip.h"
#include "ss_mp4.h"
#include "ss_service.h"
#include "ss_super_glue.h"
#include "Video/video_stream_hub.h"
#include "ai_service.h"
#include "http_client.h"
#include "ms_network.h"
#include "webhook_service.h"
#include "generic_file.h"
#include "sd_file.h"
#include "storage.h"
#include "drtc.h"
#include "debug.h"
#include "cmsis_os2.h"
#include "Hal/mem.h"
#include "common_utils.h"
#include "mbedtls/sha256.h"
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>

#define CLIP_DIR             "/clips"
#define CLIP_TASK_STACK      (16 * 1024)   /* 9019: was 8 KB, see test/stack_budget.py */
#define CLIP_TAB             512             /* frames: 15 s at 30 fps plus a GOP of lead-in */
#define CLIP_NO_VIDEO_MS     5000            /* a recording with no frame for this long is given up */
#define CLIP_RELEASE_MS      10000           /* the buffer is given back this long after it stops being wanted */
#define CLIP_PUT_TIMEOUT_MS  30000
#define CLIP_PAUSE_MAX_MS    30000           /* an upload waits at most this long for a burst, then tries later */
#define CLIP_FLASH_MIN_FREE  (8u * 1024u * 1024u)     /* photos need the flash more than clips do */
#define CLIP_SD_MIN_FREE     (256u * 1024u * 1024u)
#define CLIP_HOUSEKEEP_MS    60000
#define CLIP_WRITE_CHUNK     4096

typedef struct {
    uint8_t fs;
    char base[48];
} clip_del_t;

typedef struct {
    volatile bool running;
    osThreadId_t task;

    ss_clips_cfg_t cfg;
    volatile bool standby_wanted;
    uint64_t unwanted_since;

    /* the recorder */
    ss_rec_t rec;
    uint8_t *arena;
    uint32_t arena_cap;
    ss_rec_entry_t *tab;
    video_hub_subscriber_id_t sub;
    int rec_idx;                    /* the clip list slot being recorded, -1 */
    bool rec_named;
    char rec_pending_id[SS_ID_LEN]; /* named while every slot was taken */
    int64_t rec_ts;
    volatile uint64_t last_frame_ms;
    uint16_t width, height;
    bool warned_no_memory;

    /* the clips held */
    ss_clips_t list;
    clip_del_t del[SS_CLIP_MAX];
    uint8_t del_count;
    bool scanned;
    uint32_t sd_gen;                /* the SD card's mount count when it was last read */
    uint64_t next_housekeep_ms;
    uint32_t recorded, uploaded;
    char last[96];                  /* the last thing that happened, for the web page */
} clip_ctx_t;

static clip_ctx_t g_clip IN_PSRAM;
/* us-v4.3.1-17: g_clip is in PSRAM, which is never zeroed (NOLOAD): after a warm restart it holds
 * the last start's bytes. Whether clips run and their lock live in SRAM (.bss, zeroed at every
 * start), so a web request before ss_clip_start, or after a restart, never takes a stale lock. */
static bool s_clip_started;
static osMutexId_t s_clip_mx;
static ss_mp4_frame_t g_frames[CLIP_TAB] IN_PSRAM;
static ss_clip_t g_put IN_PSRAM;     /* the clip being uploaded (a copy, the task's own) */
static ss_clip_t g_tmp IN_PSRAM;     /* a clip record being read or written (the task's own) */
static char g_scan_buf[4097] IN_PSRAM;
static uint8_t clip_task_stack[CLIP_TASK_STACK] __attribute__((aligned(32))) IN_PSRAM;

static bool lock(void)
{
    return s_clip_mx && osMutexAcquire(s_clip_mx, osWaitForever) == osOK;
}

static void unlock(void)
{
    osMutexRelease(s_clip_mx);
}

static int64_t clock_now(void)
{
    uint64_t t = rtc_get_timeStamp();
    return t >= 1704067200ULL ? (int64_t)t : 0;
}

static void note(const char *what)
{
    snprintf(g_clip.last, sizeof(g_clip.last), "%s", what);
}

static void clip_path(char *out, size_t n, const char *base, const char *ext)
{
    snprintf(out, n, CLIP_DIR "/%s.%s", base, ext);
}

static const char *fs_name(uint8_t fs)
{
    return fs == FS_SD ? "SD card" : "flash";
}

/* ---------- files ---------- */

static void delete_files(uint8_t fs, const char *image_id)
{
    char base[48], path[96];
    ss_clip_base_name(image_id, base, sizeof(base));
    clip_path(path, sizeof(path), base, "mp4");
    (void)disk_file_remove((FS_Type_t)fs, path);
    clip_path(path, sizeof(path), base, "json");
    (void)disk_file_remove((FS_Type_t)fs, path);
}

/* gives a clip up: its files go, and the portal is told why (mutex not held). With only_id,
 * only if the slot still holds that clip (an upload runs without the mutex; the slot may have
 * been confirmed and reused meanwhile). */
static void give_up_id(int idx, const char *only_id, const char *reason)
{
    uint8_t fs = 0;
    char id[SS_ID_LEN] = { 0 };
    if (!lock()) return;
    if (idx >= 0 && idx < SS_CLIP_MAX && g_clip.list.c[idx].state != SS_CLIP_FREE &&
        (!only_id || strcmp(g_clip.list.c[idx].image_id, only_id) == 0)) {
        fs = g_clip.list.c[idx].fs;
        memcpy(id, g_clip.list.c[idx].image_id, sizeof(id));
        bool had_file = g_clip.list.c[idx].state != SS_CLIP_RECORDING;
        ss_clips_lose(&g_clip.list, idx, reason);
        unlock();
        if (had_file) delete_files(fs, id);
        LOG_SVC_WARN("SiteSentry clip %s given up: %s", id, reason);
        return;
    }
    unlock();
}

static void give_up(int idx, const char *reason)
{
    give_up_id(idx, NULL, reason);
}

static bool write_record(const ss_clip_t *c)
{
    cJSON *j = ss_clip_to_json(c);
    char *text = j ? cJSON_PrintUnformatted(j) : NULL;
    cJSON_Delete(j);
    if (!text) return false;
    char base[48], tmp[96], path[96];
    ss_clip_base_name(c->image_id, base, sizeof(base));
    clip_path(tmp, sizeof(tmp), base, "jtmp");
    clip_path(path, sizeof(path), base, "json");
    bool ok = false;
    size_t len = strlen(text);
    void *fd = disk_file_fopen((FS_Type_t)c->fs, tmp, "w");
    if (fd) {
        ok = disk_file_fwrite((FS_Type_t)c->fs, fd, text, len) == (int)len;
        disk_file_fclose((FS_Type_t)c->fs, fd);
        if (ok) {
            (void)disk_file_remove((FS_Type_t)c->fs, path);
            ok = disk_file_rename((FS_Type_t)c->fs, tmp, path) == 0;
        }
        if (!ok) (void)disk_file_remove((FS_Type_t)c->fs, tmp);
    }
    cJSON_free(text);
    return ok;
}

static bool fs_free_bytes(uint8_t fs, uint64_t *free_b)
{
    if (fs == FS_SD) {
        sd_disk_info_t i;
        if (sd_get_disk_info(&i) != 0) return false;
        *free_b = (uint64_t)i.free_KBytes * 1024u;
        return true;
    }
    storage_disk_info_t i;
    if (storage_get_disk_info(&i) != 0 || !i.mounted) return false;
    *free_b = (uint64_t)i.free_KBytes * 1024u;
    return true;
}

/* reads the clips kept on one file system back into the list (after a restart) */
static void scan_fs(uint8_t fs)
{
    void *dd = disk_file_opendir((FS_Type_t)fs, CLIP_DIR);
    if (!dd) return;
    /* the readdir entry layout of both file systems (as upload_coordinator.c) */
    struct { uint8_t type; uint8_t pad[3]; uint32_t size; char name[256]; uint32_t mtime; char short_name[14]; } e;
    char path[300];
    int kept = 0, removed = 0;
    while (disk_file_readdir((FS_Type_t)fs, dd, (char *)&e) > 0) {
        size_t n = strlen(e.name);
        if (e.name[0] == '.' || n < 5) continue;
        snprintf(path, sizeof(path), CLIP_DIR "/%s", e.name);
        if (strcmp(e.name + n - 4, ".tmp") == 0 || (n > 5 && strcmp(e.name + n - 5, ".jtmp") == 0)) {
            (void)disk_file_remove((FS_Type_t)fs, path);   /* a write cut short by a restart */
            removed++;
            continue;
        }
        if (n < 6 || strcmp(e.name + n - 5, ".json") != 0) continue;
        struct stat st = { 0 };
        if (disk_file_stat((FS_Type_t)fs, path, &st) != 0 || st.st_size <= 0 || st.st_size > 4096) continue;
        void *fd = disk_file_fopen((FS_Type_t)fs, path, "r");
        int rn = fd ? disk_file_fread((FS_Type_t)fs, fd, g_scan_buf, (size_t)st.st_size) : -1;
        if (fd) disk_file_fclose((FS_Type_t)fs, fd);
        cJSON *j = rn > 0 ? cJSON_ParseWithLength(g_scan_buf, (size_t)rn) : NULL;
        ss_clip_t *cp = &g_tmp;
        bool ok = j && ss_clip_from_json(j, cp) && cp->fs == fs;
        cJSON_Delete(j);
        char mp4[96], base[48];
        if (ok) {
            ss_clip_base_name(cp->image_id, base, sizeof(base));
            clip_path(mp4, sizeof(mp4), base, "mp4");
            struct stat ms = { 0 };
            ok = disk_file_stat((FS_Type_t)fs, mp4, &ms) == 0 && (uint32_t)ms.st_size == cp->bytes;
        }
        if (!ok) {
            /* a record without its file (or a damaged one): nothing to upload */
            (void)disk_file_remove((FS_Type_t)fs, path);
            removed++;
            continue;
        }
        if (!lock()) break;
        int idx = ss_clips_find(&g_clip.list, cp->image_id);
        if (idx < 0) idx = ss_clips_add_recording(&g_clip.list, cp->image_id, cp->ts);
        if (idx >= 0) {
            uint32_t seq = g_clip.list.c[idx].seq;
            g_clip.list.c[idx] = *cp;
            g_clip.list.c[idx].seq = seq;
            kept++;
        }
        unlock();
        if (idx < 0) {
            /* more clips than slots (a card from another camera, say): leave the rest alone */
            break;
        }
    }
    disk_file_closedir((FS_Type_t)fs, dd);
    if (kept || removed) LOG_SVC_INFO("SiteSentry clips: %d kept on the %s from before the restart, %d leftovers removed",
                                      kept, fs_name(fs), removed);
}

/* ---------- the recorder (the hub callback runs in the encoder's thread: quick) ---------- */

static aicam_result_t hub_frame(const video_hub_frame_t *f, void *user)
{
    (void)user;
    if (!f || !f->data || f->size == 0) return AICAM_OK;
    if (osMutexAcquire(s_clip_mx, 20) != osOK) return AICAM_OK;
    if (g_clip.rec.state == SS_REC_STANDBY || g_clip.rec.state == SS_REC_RECORDING) {
        uint64_t now = rtc_get_uptime_ms();
        ss_rec_push(&g_clip.rec, f->data, f->size, (uint32_t)now, f->is_keyframe ? true : false);
        g_clip.last_frame_ms = now;
        ss_super_beat(SS_SUP_VIDEO_CLIPS);   /* us-v4.3.1-13: the encoder is delivering */
        if (f->width && f->height) { g_clip.width = (uint16_t)f->width; g_clip.height = (uint16_t)f->height; }
    }
    osMutexRelease(s_clip_mx);
    return AICAM_OK;
}

/* the buffer, from the PSRAM pool: max_mb, or less if the pool cannot spare it (task, mutex held) */
static bool arena_get_locked(void)
{
    if (g_clip.arena) return true;
    if (!g_clip.tab) {
        g_clip.tab = (ss_rec_entry_t *)hal_mem_alloc_large(sizeof(ss_rec_entry_t) * CLIP_TAB);
        if (!g_clip.tab) return false;
    }
    uint32_t want = (uint32_t)g_clip.cfg.max_mb * 1024u * 1024u;
    while (want >= 1024u * 1024u) {
        g_clip.arena = (uint8_t *)hal_mem_alloc_large(want);
        if (g_clip.arena) break;
        want /= 2;
    }
    if (!g_clip.arena) {
        hal_mem_free(g_clip.tab);
        g_clip.tab = NULL;
        return false;
    }
    g_clip.arena_cap = want;
    ss_rec_init(&g_clip.rec, g_clip.arena, want, g_clip.tab, CLIP_TAB);
    ss_rec_reset(&g_clip.rec, g_clip.cfg.pre_s > 0, (uint32_t)g_clip.cfg.pre_s * 1000u);
    uint32_t total = 0, used = 0;
    (void)hal_mem_get_info(&total, &used, MEM_LARGE);
    LOG_SVC_INFO("SiteSentry clips: %lu KB kept for the rolling buffer (PSRAM pool %lu KB used of %lu KB)",
                 (unsigned long)(want / 1024u), (unsigned long)(used / 1024u), (unsigned long)(total / 1024u));
    return true;
}

static void arena_free_locked(void)
{
    ss_rec_reset(&g_clip.rec, false, 0);
    if (g_clip.arena) { hal_mem_free(g_clip.arena); g_clip.arena = NULL; }
    if (g_clip.tab) { hal_mem_free(g_clip.tab); g_clip.tab = NULL; }
    g_clip.arena_cap = 0;
    ss_rec_init(&g_clip.rec, NULL, 0, NULL, 0);
}

static void subscribe(bool want)
{
    if (want && g_clip.sub == VIDEO_HUB_INVALID_SUBSCRIBER_ID) {
        if (!video_hub_is_initialized() || !ai_pipeline_is_initialized()) return;
        g_clip.sub = video_hub_subscribe(VIDEO_HUB_SUBSCRIBER_RECORD, hub_frame, NULL, NULL);
        if (g_clip.sub != VIDEO_HUB_INVALID_SUBSCRIBER_ID) {
            LOG_SVC_INFO("SiteSentry clips: following the live stream");
            ss_super_busy(SS_SUP_VIDEO_CLIPS, true);   /* us-v4.3.1-13: frames are now expected */
        }
    } else if (!want && g_clip.sub != VIDEO_HUB_INVALID_SUBSCRIBER_ID) {
        video_hub_unsubscribe(g_clip.sub);
        g_clip.sub = VIDEO_HUB_INVALID_SUBSCRIBER_ID;
        ss_super_busy(SS_SUP_VIDEO_CLIPS, false);
        LOG_SVC_INFO("SiteSentry clips: stopped following the live stream");
    }
}

/* ---------- writing a clip out ---------- */

typedef struct {
    FS_Type_t fs;
    void *fd;
    mbedtls_sha256_context sha;
    uint8_t buf[CLIP_WRITE_CHUNK];
    size_t used;
    bool failed;
} file_out_t;

static int out_flush(file_out_t *o)
{
    if (o->used && !o->failed) {
        if (disk_file_fwrite(o->fs, o->fd, o->buf, o->used) != (int)o->used) o->failed = true;
    }
    o->used = 0;
    return o->failed ? -1 : 0;
}

static int out_write(void *ctx, const void *p, size_t n)
{
    file_out_t *o = (file_out_t *)ctx;
    const uint8_t *b = (const uint8_t *)p;
    mbedtls_sha256_update(&o->sha, b, n);
    while (n && !o->failed) {
        size_t k = sizeof(o->buf) - o->used;
        if (k > n) k = n;
        memcpy(o->buf + o->used, b, k);
        o->used += k;
        b += k;
        n -= k;
        if (o->used == sizeof(o->buf) && out_flush(o) != 0) return -1;
    }
    return o->failed ? -1 : 0;
}

static file_out_t g_out IN_PSRAM;

/* makes room on fs for a clip of about need bytes; false when there is none to be had */
static bool make_room(uint8_t fs, uint64_t need)
{
    uint32_t limit = fs == FS_SD ? SS_CLIP_MAX : SS_CLIP_MAX_ON_FLASH;
    uint64_t min_free = fs == FS_SD ? CLIP_SD_MIN_FREE : CLIP_FLASH_MIN_FREE;
    for (int round = 0; round < SS_CLIP_MAX + 1; round++) {
        uint64_t free_b = 0;
        if (!fs_free_bytes(fs, &free_b)) return false;
        uint32_t count = 0;
        int victim = -1;
        if (lock()) {
            count = ss_clips_count_on(&g_clip.list, fs, NULL);
            victim = ss_clips_oldest_on(&g_clip.list, fs);
            unlock();
        }
        if (count < limit && free_b >= need + min_free) return true;
        if (victim < 0) return false;
        give_up(victim, "removed to make room for a newer clip");
    }
    return false;
}

static void finalize(void)
{
    uint32_t n = 0;
    int idx = -1;
    char pending[SS_ID_LEN] = { 0 };
    ss_rec_end_t ended = SS_REC_END_NONE;
    uint32_t held = 0;
    if (!lock()) return;
    n = ss_rec_frames(&g_clip.rec, g_frames, CLIP_TAB);
    ended = g_clip.rec.ended;
    held = ss_rec_bytes(&g_clip.rec);
    idx = g_clip.rec_idx;
    memcpy(pending, g_clip.rec_pending_id, sizeof(pending));
    int64_t ts = g_clip.rec_ts;
    uint16_t w = g_clip.width ? g_clip.width : 1280, h = g_clip.height ? g_clip.height : 720;
    unlock();
    uint64_t t0 = rtc_get_uptime_ms();

    if (idx < 0 && pending[0]) {
        /* every slot was taken when the burst started: the oldest clip makes way */
        int victim = -1;
        if (lock()) {
            victim = ss_clips_oldest_on(&g_clip.list, FS_SD);
            int vf = ss_clips_oldest_on(&g_clip.list, FS_FLASH);
            if (victim < 0 || (vf >= 0 && g_clip.list.c[vf].ts < g_clip.list.c[victim].ts)) victim = vf;
            unlock();
        }
        if (victim >= 0) give_up(victim, "removed to make room for a newer clip");
        if (lock()) { idx = ss_clips_add_recording(&g_clip.list, pending, ts); unlock(); }
        if (idx < 0) { if (lock()) { ss_clips_lose_id(&g_clip.list, pending, "too many clips waiting on the camera"); unlock(); } }
    }
    if (idx < 0) {
        if (!pending[0]) LOG_SVC_WARN("SiteSentry clip: recorded but no photo of the burst was named, not kept");
        goto reset;
    }
    if (n == 0) { give_up(idx, "no video was recorded"); goto reset; }

    {
        uint8_t fs = sd_is_media_open() ? FS_SD : FS_FLASH;
        struct stat st = { 0 };
        if (disk_file_stat((FS_Type_t)fs, CLIP_DIR, &st) != 0) (void)disk_file_mkdir((FS_Type_t)fs, CLIP_DIR);
        if (!make_room(fs, (uint64_t)held + 64u * 1024u)) {
            give_up(idx, fs == FS_SD ? "no room for the clip on the SD card" : "no room for the clip on the camera's flash");
            goto reset;
        }
        char id[SS_ID_LEN], base[48], tmp[96], path[96];
        if (!lock()) goto reset;
        memcpy(id, g_clip.list.c[idx].image_id, sizeof(id));
        unlock();
        ss_clip_base_name(id, base, sizeof(base));
        clip_path(tmp, sizeof(tmp), base, "tmp");
        clip_path(path, sizeof(path), base, "mp4");

        memset(&g_out, 0, sizeof(g_out));
        g_out.fs = (FS_Type_t)fs;
        g_out.fd = disk_file_fopen((FS_Type_t)fs, tmp, "w");
        if (!g_out.fd) { give_up(idx, "could not save the clip on the camera"); goto reset; }
        mbedtls_sha256_init(&g_out.sha);
        mbedtls_sha256_starts(&g_out.sha, 0);
        ss_mp4_params_t p = { w, h, ts > 0 ? (uint64_t)ts : 0 };
        ss_mp4_info_t info;
        int rc = ss_mp4_write(g_frames, n, &p, out_write, &g_out, &info);
        if (rc == SS_MP4_OK && out_flush(&g_out) != 0) rc = SS_MP4_ERR_WRITE;
        uint8_t digest[32];
        mbedtls_sha256_finish(&g_out.sha, digest);
        mbedtls_sha256_free(&g_out.sha);
        disk_file_fclose((FS_Type_t)fs, g_out.fd);
        if (rc == SS_MP4_OK) {
            (void)disk_file_remove((FS_Type_t)fs, path);
            if (disk_file_rename((FS_Type_t)fs, tmp, path) != 0) rc = SS_MP4_ERR_WRITE;
        }
        if (rc != SS_MP4_OK) {
            (void)disk_file_remove((FS_Type_t)fs, tmp);
            char why[SS_REASON_LEN];
            snprintf(why, sizeof(why), "could not save the clip on the %s (%d)", fs_name(fs), rc);
            give_up(idx, why);
            goto reset;
        }
        if (!lock()) goto reset;
        ss_clip_t *c = &g_clip.list.c[idx];
        c->fs = fs;
        c->bytes = (uint32_t)info.bytes;
        c->duration_ms = info.duration_ms;
        c->width = w;
        c->height = h;
        for (int k = 0; k < 32; k++) snprintf(c->sha256 + 2 * k, 3, "%02x", digest[k]);
        ss_clips_written(&g_clip.list, idx, rtc_get_uptime_ms());
        g_tmp = *c;
        g_clip.recorded++;
        unlock();
        if (!write_record(&g_tmp)) {
            give_up(idx, "could not save the clip's record on the camera");
            goto reset;
        }
        char msg[96];
        snprintf(msg, sizeof(msg), "Clip recorded: %lu.%lu s, %lu KB, on the %s",
                 (unsigned long)(info.duration_ms / 1000u), (unsigned long)((info.duration_ms % 1000u) / 100u),
                 (unsigned long)(info.bytes / 1024u), fs_name(fs));
        if (lock()) { note(msg); unlock(); }
        LOG_SVC_INFO("SiteSentry clip %s: %lu frames, %lu ms, %lu bytes (%s), profile %u level %u, written to the %s in %lu ms",
                     id, (unsigned long)info.samples, (unsigned long)info.duration_ms, (unsigned long)info.bytes,
                     ended == SS_REC_END_TIME ? "full length" : "cut short at the size limit",
                     info.profile, info.level, fs_name(fs), (unsigned long)(rtc_get_uptime_ms() - t0));
        ss_service_checkin_soon();   /* so the portal hears "ready" (and sends the address) at once */
    }

reset:
    if (lock()) {
        bool standby = g_clip.standby_wanted && g_clip.cfg.enabled && g_clip.cfg.pre_s > 0 && g_clip.arena;
        ss_rec_reset(&g_clip.rec, standby, (uint32_t)g_clip.cfg.pre_s * 1000u);
        g_clip.rec_idx = -1;
        g_clip.rec_named = false;
        g_clip.rec_pending_id[0] = '\0';
        unlock();
    }
}

/* ---------- uploading ---------- */

typedef struct {
    FS_Type_t fs;
    void *fd;
    mbedtls_sha256_context sha;
    bool gave_way;
} body_in_t;

static body_in_t g_in IN_PSRAM;

static int body_read(void *ctx, uint8_t *buf, int len)
{
    body_in_t *in = (body_in_t *)ctx;
    /* DECISION: a burst's photos go first. While one is being taken and uploaded, the clip
     * waits (the connection stays open); after CLIP_PAUSE_MAX_MS it gives up and tries later. */
    uint32_t waited = 0;
    while (ss_burst_active()) {
        if (waited >= CLIP_PAUSE_MAX_MS) { in->gave_way = true; return -1; }
        osDelay(100);
        waited += 100;
    }
    int n = disk_file_fread(in->fs, in->fd, buf, (size_t)len);
    if (n > 0) mbedtls_sha256_update(&in->sha, buf, (size_t)n);
    return n;
}

static void upload(int idx)
{
    if (!lock()) return;
    g_put = g_clip.list.c[idx];
    unlock();

    char base[48], path[96];
    ss_clip_base_name(g_put.image_id, base, sizeof(base));
    clip_path(path, sizeof(path), base, "mp4");
    struct stat st = { 0 };
    if (disk_file_stat((FS_Type_t)g_put.fs, path, &st) != 0 || (uint32_t)st.st_size != g_put.bytes) {
        give_up_id(idx, g_put.image_id, g_put.fs == FS_SD ? "the clip file is missing (SD card removed?)" : "the clip file is missing");
        return;
    }
    memset(&g_in, 0, sizeof(g_in));
    g_in.fs = (FS_Type_t)g_put.fs;
    g_in.fd = disk_file_fopen(g_in.fs, path, "r");
    if (!g_in.fd) {
        give_up_id(idx, g_put.image_id, "the clip file could not be read");
        return;
    }
    mbedtls_sha256_init(&g_in.sha);
    mbedtls_sha256_starts(&g_in.sha, 0);

    network_tls_config_t tls;
    webhook_service_clip_tls(&tls);
    http_client_config_t cfg = {
        .url = g_put.url,
        .method = HTTP_METHOD_PUT,
        .content_type = "video/mp4",
        .timeout_ms = CLIP_PUT_TIMEOUT_MS,
        .tls_config = (const http_client_tls_config_t *)&tls,
    };
    uint64_t t0 = rtc_get_uptime_ms();
    int status = 0;
    http_client_handle_t client = http_client_init(&cfg);
    if (client) {
        /* the portal's headers only: never the camera's own webhook secret */
        for (int k = 0; k < g_put.header_count; k++) {
            http_client_set_header(client, g_put.headers[k].name, g_put.headers[k].value);
        }
        http_client_set_body_reader(client, body_read, &g_in, (int)g_put.bytes);
        int ret = http_client_perform(client);
        if (ret == 0) {
            status = http_client_get_status_code(client);
            if (status < 200 || status >= 300) {
                char why[160] = { 0 };
                int r = http_client_read(client, why, sizeof(why) - 1);
                if (r > 0) why[r] = '\0';
                for (int k = 0; why[k]; k++) if (why[k] == '\r' || why[k] == '\n') why[k] = ' ';
                LOG_SVC_WARN("SiteSentry clip %s: Storage answered %d: %s", g_put.image_id, status, why);
            }
        } else {
            LOG_SVC_WARN("SiteSentry clip %s: upload not answered (%d)%s", g_put.image_id, ret,
                         g_in.gave_way ? ", gave way to a detect burst" : "");
        }
        http_client_cleanup(client);
    }
    uint8_t digest[32];
    char hex[65];
    mbedtls_sha256_finish(&g_in.sha, digest);
    mbedtls_sha256_free(&g_in.sha);
    disk_file_fclose(g_in.fs, g_in.fd);
    for (int k = 0; k < 32; k++) snprintf(hex + 2 * k, 3, "%02x", digest[k]);
    if (status >= 200 && status < 300 && strcmp(hex, g_put.sha256) != 0) {
        /* the file changed on the card since it was written: what arrived is not the clip */
        give_up_id(idx, g_put.image_id, "the clip file on the camera is damaged");
        return;
    }

    char why[SS_REASON_LEN];
    bool gave_up_now = false;
    bool persist = false;
    if (!lock()) return;
    ss_clip_t *c = &g_clip.list.c[idx];
    if (c->state == SS_CLIP_HAVE_URL && strcmp(c->upload_id, g_put.upload_id) == 0) {
        gave_up_now = ss_clips_put_result(&g_clip.list, idx, status, rtc_get_uptime_ms(), why, sizeof(why));
        if (c->state == SS_CLIP_UPLOADED) {
            g_tmp = *c;
            persist = true;
            g_clip.uploaded++;
            char msg[96];
            snprintf(msg, sizeof(msg), "Clip uploaded: %lu KB in %lu s",
                     (unsigned long)(c->bytes / 1024u), (unsigned long)((rtc_get_uptime_ms() - t0) / 1000u));
            note(msg);
        }
    }
    unlock();
    if (persist) {
        LOG_SVC_INFO("SiteSentry clip %s uploaded (%lu bytes in %lu ms)", g_tmp.image_id, (unsigned long)g_tmp.bytes,
                     (unsigned long)(rtc_get_uptime_ms() - t0));
        (void)write_record(&g_tmp);   /* "uploaded": clip_done is sent again after a restart */
        ss_service_checkin_soon();   /* clip_done reaches the portal now, not at the next check-in */
    }
    if (gave_up_now) give_up_id(idx, g_put.image_id, why);
}

/* ---------- the task ---------- */

static void housekeep(uint64_t now)
{
    if (now < g_clip.next_housekeep_ms) return;
    g_clip.next_housekeep_ms = now + CLIP_HOUSEKEEP_MS;
    /* a card put in (or mounted late) after the start: read the clips on it */
    if (sd_is_media_open() && sd_media_generation() != g_clip.sd_gen) {
        g_clip.sd_gen = sd_media_generation();
        scan_fs(FS_SD);
    }
    int64_t t = clock_now();
    for (int i = 0; i < SS_CLIP_MAX; i++) {
        bool old = false;
        if (lock()) { old = ss_clip_too_old(&g_clip.list.c[i], t); unlock(); }
        if (old) give_up(i, "not uploaded within 7 days");
    }
}

static void clip_task(void *arg)
{
    (void)arg;
    LOG_SVC_INFO("SiteSentry clip task started");
    osDelay(3000);   /* let the file systems mount first */
    scan_fs(FS_FLASH);
    if (sd_is_media_open()) {
        g_clip.sd_gen = sd_media_generation();
        scan_fs(FS_SD);
    }
    g_clip.scanned = true;

    while (g_clip.running) {
        osDelay(200);
        uint64_t now = rtc_get_uptime_ms();

        /* files the webhook task asked to remove (confirmed or refused clips) */
        clip_del_t del[SS_CLIP_MAX];
        uint8_t ndel = 0;
        if (lock()) {
            ndel = g_clip.del_count;
            memcpy(del, g_clip.del, sizeof(del[0]) * ndel);
            g_clip.del_count = 0;
            unlock();
        }
        for (uint8_t k = 0; k < ndel; k++) delete_files(del[k].fs, del[k].base);

        /* the rolling buffer: kept while wanted, given back a while after */
        bool wanted = false, need_sub = false;
        ss_rec_state_t st = SS_REC_IDLE;
        bool stalled = false;
        if (lock()) {
            wanted = g_clip.standby_wanted && g_clip.cfg.enabled;
            if (wanted) {
                g_clip.unwanted_since = 0;
                if (!g_clip.arena && !arena_get_locked()) {
                    if (!g_clip.warned_no_memory) {
                        LOG_SVC_WARN("SiteSentry clips: not enough memory for the rolling buffer, clips are off for now");
                        note("Not enough memory for clips");
                        g_clip.warned_no_memory = true;
                    }
                } else {
                    g_clip.warned_no_memory = false;
                    if (g_clip.rec.state == SS_REC_IDLE && g_clip.cfg.pre_s > 0) {
                        ss_rec_reset(&g_clip.rec, true, (uint32_t)g_clip.cfg.pre_s * 1000u);
                    }
                }
            } else if (g_clip.arena && (g_clip.rec.state == SS_REC_STANDBY || g_clip.rec.state == SS_REC_IDLE)) {
                if (!g_clip.unwanted_since) g_clip.unwanted_since = now ? now : 1;
                if (now - g_clip.unwanted_since >= CLIP_RELEASE_MS) {
                    arena_free_locked();
                    LOG_SVC_INFO("SiteSentry clips: rolling buffer given back");
                } else if (g_clip.rec.state == SS_REC_STANDBY) {
                    ss_rec_reset(&g_clip.rec, false, 0);   /* stop keeping frames at once */
                }
            }
            st = g_clip.rec.state;
            need_sub = st == SS_REC_RECORDING || (st == SS_REC_STANDBY && wanted);
            stalled = st == SS_REC_RECORDING && now - g_clip.last_frame_ms > CLIP_NO_VIDEO_MS;
            unlock();
        }
        subscribe(need_sub);

        if (stalled) {
            int idx = -1;
            char pending[SS_ID_LEN] = { 0 };
            if (lock()) {
                idx = g_clip.rec_idx;
                memcpy(pending, g_clip.rec_pending_id, sizeof(pending));
                if (idx < 0 && pending[0]) ss_clips_lose_id(&g_clip.list, pending, "the camera's video stream did not start");
                g_clip.rec_idx = -1;
                g_clip.rec_named = false;
                g_clip.rec_pending_id[0] = '\0';
                ss_rec_reset(&g_clip.rec, wanted && g_clip.cfg.pre_s > 0 && g_clip.arena, (uint32_t)g_clip.cfg.pre_s * 1000u);
                unlock();
            }
            if (idx >= 0) give_up(idx, "the camera's video stream did not start");
            continue;
        }
        if (st == SS_REC_DONE) {
            finalize();
            continue;
        }

        housekeep(now);

        /* one upload at a time, newest first, never while a burst's photos are going */
        if (!g_clip.scanned || ss_burst_active() || !webhook_service_is_enabled()) continue;
        int idx = -1;
        if (lock()) { idx = ss_clips_next_put(&g_clip.list, now); unlock(); }
        if (idx >= 0) upload(idx);
    }
    subscribe(false);
    LOG_SVC_INFO("SiteSentry clip task exited");
}

/* ---------- the API ---------- */

void ss_clip_start(void)
{
    if (s_clip_started) return;
    memset(&g_clip, 0, sizeof(g_clip));
    ss_clips_defaults(&g_clip.cfg);
    ss_clips_init(&g_clip.list);
    g_clip.sub = VIDEO_HUB_INVALID_SUBSCRIBER_ID;
    g_clip.rec_idx = -1;
    if (!s_clip_mx) s_clip_mx = osMutexNew(NULL);   /* kept over a stop and start */
    if (!s_clip_mx) { LOG_SVC_ERROR("SiteSentry clips: init failed"); return; }
    g_clip.running = true;
    osThreadAttr_t attr = {
        .name = "ss_clip",
        .stack_size = CLIP_TASK_STACK,
        .stack_mem = clip_task_stack,
        .priority = osPriorityLow,   /* below detection, check-ins and the photo uploads */
    };
    g_clip.task = osThreadNew(clip_task, NULL, &attr);
    if (!g_clip.task) {
        g_clip.running = false;
        LOG_SVC_ERROR("SiteSentry clips: task not started");
        return;
    }
    s_clip_started = true;
}

void ss_clip_stop(void)
{
    if (!s_clip_started) return;
    g_clip.running = false;
    osThreadJoin(g_clip.task);
    osThreadTerminate(g_clip.task);
    g_clip.task = NULL;
    if (lock()) { arena_free_locked(); unlock(); }
    s_clip_started = false;
}

void ss_clip_set_config(const ss_clips_cfg_t *cfg)
{
    if (!cfg || !s_clip_started || !lock()) return;
    bool resize = g_clip.cfg.max_mb != cfg->max_mb;
    g_clip.cfg = *cfg;
    if (g_clip.rec.state == SS_REC_STANDBY || g_clip.rec.state == SS_REC_IDLE) {
        if (resize || !cfg->enabled) arena_free_locked();   /* taken again at the new size when wanted */
        else ss_rec_reset(&g_clip.rec, cfg->pre_s > 0, (uint32_t)cfg->pre_s * 1000u);
    }
    unlock();
}

void ss_clip_set_standby(bool wanted)
{
    if (!s_clip_started) return;   /* 9017: g_clip only once started */
    g_clip.standby_wanted = wanted;
}

bool ss_clip_trigger(void)
{
    if (!s_clip_started || !g_clip.cfg.enabled || !lock()) return false;
    bool ok = false;
    if (g_clip.arena) {
        uint64_t now = rtc_get_uptime_ms();
        uint32_t pre = (uint32_t)g_clip.cfg.pre_s * 1000u;
        uint32_t post = ((uint32_t)g_clip.cfg.duration_s - g_clip.cfg.pre_s) * 1000u;
        ok = ss_rec_trigger(&g_clip.rec, (uint32_t)now, pre, post);
        if (ok) {
            g_clip.rec_idx = -1;
            g_clip.rec_named = false;
            g_clip.rec_pending_id[0] = '\0';
            g_clip.rec_ts = clock_now();
            g_clip.last_frame_ms = now;   /* the stall watchdog starts now */
        }
    }
    unlock();
    return ok;
}

void ss_clip_name(const char *image_id)
{
    if (!s_clip_started || !image_id || !lock()) return;
    if ((g_clip.rec.state == SS_REC_RECORDING || g_clip.rec.state == SS_REC_DONE) && !g_clip.rec_named) {
        g_clip.rec_named = true;
        g_clip.rec_idx = ss_clips_add_recording(&g_clip.list, image_id, g_clip.rec_ts);
        if (g_clip.rec_idx < 0) snprintf(g_clip.rec_pending_id, sizeof(g_clip.rec_pending_id), "%s", image_id);
    }
    unlock();
}

void ss_clip_build_upload(cJSON *root, ss_clip_sent_t *sent)
{
    if (sent) memset(sent, 0, sizeof(*sent));
    if (!s_clip_started || !root || !lock()) return;
    ss_clips_add_to_upload(&g_clip.list, root, sent);
    if (g_clip.rec_pending_id[0] && !cJSON_GetObjectItemCaseSensitive(root, "clips_waiting")) {
        /* the burst's clip, before it has a slot */
        cJSON *arr = cJSON_AddArrayToObject(root, "clips_waiting");
        cJSON *e = arr ? cJSON_CreateObject() : NULL;
        if (e) {
            cJSON_AddStringToObject(e, "image_id", g_clip.rec_pending_id);
            cJSON_AddStringToObject(e, "state", "recording");
            cJSON_AddItemToArray(arr, e);
        }
    }
    unlock();
}

static void queue_delete_locked(int idx)
{
    if (g_clip.del_count >= SS_CLIP_MAX) return;   /* never: one per slot; a leftover goes at the next restart's scan */
    clip_del_t *d = &g_clip.del[g_clip.del_count++];
    d->fs = g_clip.list.c[idx].fs;
    ss_clip_base_name(g_clip.list.c[idx].image_id, d->base, sizeof(d->base));
}

static ss_clip_offer_t g_offers[2] IN_PSRAM;

void ss_clip_upload_done(const char *body, size_t len, const ss_clip_sent_t *sent)
{
    if (!s_clip_started) return;
    int n = 0;
    if (body && len && strstr(body, "\"clip_upload\"")) n = ss_clips_parse_offers(body, len, g_offers, 2);
    if (!lock()) return;
    uint64_t now = rtc_get_uptime_ms();
    int64_t t = clock_now();
    for (int k = 0; k < n; k++) {
        ss_offer_result_t r = ss_clips_apply_offer(&g_clip.list, &g_offers[k], now, t);
        int idx = ss_clips_offer_index(&g_clip.list, &g_offers[k]);
        if (r == SS_OFFER_UNKNOWN) {
            ss_clips_lose_id(&g_clip.list, g_offers[k].image_id, "the camera does not have this clip");
        } else if (r == SS_OFFER_TOO_BIG && idx >= 0) {
            queue_delete_locked(idx);
            ss_clips_lose(&g_clip.list, idx, "the clip is bigger than the portal allows");
        } else if (r == SS_OFFER_TAKEN) {
            LOG_SVC_INFO("SiteSentry clip %s: upload address received", g_offers[k].image_id);
        }
    }
    int rm[SS_CLIP_REPORT_MAX];
    int m = sent ? ss_clips_confirm(&g_clip.list, sent, rm, SS_CLIP_REPORT_MAX) : 0;
    for (int k = 0; k < m; k++) {
        LOG_SVC_INFO("SiteSentry clip %s: the portal has it, removed from the camera", g_clip.list.c[rm[k]].image_id);
        queue_delete_locked(rm[k]);
        ss_clips_free(&g_clip.list, rm[k]);
    }
    unlock();
}

void ss_clip_status_json(cJSON *obj)
{
    if (!obj || !s_clip_started || !lock()) return;   /* 9017: never before ss_clip_start */
    cJSON_AddBoolToObject(obj, "enabled", g_clip.cfg.enabled);
    cJSON_AddNumberToObject(obj, "duration_s", g_clip.cfg.duration_s);
    cJSON_AddNumberToObject(obj, "pre_s", g_clip.cfg.pre_s);
    cJSON_AddNumberToObject(obj, "max_mb", g_clip.cfg.max_mb);
    int waiting = 0, recording = 0;
    for (int i = 0; i < SS_CLIP_MAX; i++) {
        ss_clip_state_t s = g_clip.list.c[i].state;
        if (s == SS_CLIP_RECORDING) recording++;
        else if (s != SS_CLIP_FREE) waiting++;
    }
    cJSON_AddBoolToObject(obj, "ready", g_clip.arena != NULL);
    cJSON_AddBoolToObject(obj, "recording", recording > 0);
    cJSON_AddNumberToObject(obj, "waiting", waiting);
    cJSON_AddNumberToObject(obj, "recorded", g_clip.recorded);
    cJSON_AddNumberToObject(obj, "uploaded", g_clip.uploaded);
    cJSON_AddStringToObject(obj, "last", g_clip.last);
    unlock();
}
