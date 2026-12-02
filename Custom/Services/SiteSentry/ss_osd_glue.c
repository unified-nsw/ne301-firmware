/**
 * @file ss_osd_glue.c
 * @brief SiteSentry fork: the camera side of the on-screen display. See ss_osd_glue.h.
 *
 * Where the settings come from: the SiteSentry service owns them (/sitesentry.json, "osd")
 * and hands them over with ss_osd_glue_set(). A wake from sleep takes its photo before the
 * services start, so the glue also keeps a copy in /sitesentry_osd.bin (a fixed binary
 * record with a checksum, read without parsing) and reads it on first use. A missing or
 * damaged file means the defaults: OSD on, device name, the camera's own time zone.
 *
 * 9003: the same label on the live video stream (ss_osd_draw_live, called by the camera node
 * for every frame it hands to the H.264 encoder), drawn from a cached strip. A photo and the
 * stream can hold the same camera buffer at once; a small table of the frames already
 * labelled makes sure a frame is never labelled twice, whoever gets to it first.
 */
#include "ss_osd_glue.h"
#include "storage.h"
#include "drtc.h"
#include "quick_storage.h"
#include "debug.h"
#include "tx_api.h"
#include "stm32n6xx_hal.h"
#include "buffer_mgr.h"
#include "cmsis_os2.h"
#include <string.h>
#include <stdio.h>

#define OSD_FILE      "/sitesentry_osd.bin"
#define OSD_FILE_TMP  "/sitesentry_osd.tmp"
#define OSD_MAGIC     0x4453534Fu   /* "OSSD" */
#define OSD_VERSION   2u            /* 9003: size and live_view added (a version 1 copy means the defaults) */
#define NAME_REFRESH_MS 60000u
#define SLOW_DRAW_MS  20u
#define LIVE_SLOW_US  5000u         /* a live frame label taking this long is logged */
#define LIVE_REPORT_FRAMES 300u     /* the live cost is logged after this many frames (about 10 s) */
#define LIVE_GAP_MS   3000u         /* frames this far apart: a new live view session */
#define MARK_WAIT_MS  100u          /* how long a second user of a frame waits for the label */

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t size;
    uint32_t sum;           /* FNV-1a of everything after this field */
    ss_osd_cfg_t cfg;
    uint32_t have_tz;
    ss_tz_t tz;
} osd_file_t;

static struct {
    bool loaded;
    ss_osd_cfg_t cfg;
    bool have_tz;
    ss_tz_t tz;
} s_osd;

static volatile uint32_t s_gen = 1;   /* bumped whenever the settings change */
static char s_name[SS_OSD_DEVICE_BYTES];
static uint64_t s_name_at;
static bool s_logged;

static uint32_t fnv1a(const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

#define PAYLOAD(f) ((const uint8_t *)(f) + offsetof(osd_file_t, cfg))
#define PAYLOAD_LEN (sizeof(osd_file_t) - offsetof(osd_file_t, cfg))

static bool file_read(osd_file_t *f)
{
    memset(f, 0, sizeof(*f));
    void *fd = flash_lfs_fopen(OSD_FILE, "r");
    if (!fd) return false;
    int n = flash_lfs_fread(fd, f, sizeof(*f));
    flash_lfs_fclose(fd);
    if (n != (int)sizeof(*f) || f->magic != OSD_MAGIC || f->version != OSD_VERSION ||
        f->size != sizeof(*f) || f->sum != fnv1a(PAYLOAD(f), PAYLOAD_LEN)) return false;
    /* never trust a string or a count from flash */
    f->cfg.site_name[SS_OSD_NAME_BYTES - 1] = '\0';
    f->cfg.camera_name[SS_OSD_NAME_BYTES - 1] = '\0';
    if (f->tz.count > SS_TZ_RULES_MAX) f->have_tz = 0;
    return true;
}

static void file_write(const osd_file_t *f)
{
    void *fd = flash_lfs_fopen(OSD_FILE_TMP, "w");
    if (!fd) { LOG_SVC_WARN("SiteSentry OSD: could not save the settings copy"); return; }
    int w = flash_lfs_fwrite(fd, f, sizeof(*f));
    flash_lfs_fclose(fd);
    if (w != (int)sizeof(*f) || flash_lfs_rename(OSD_FILE_TMP, OSD_FILE) != 0) {
        flash_lfs_remove(OSD_FILE_TMP);
        LOG_SVC_WARN("SiteSentry OSD: could not save the settings copy");
    }
}

static void fill_file(osd_file_t *f, const ss_osd_cfg_t *cfg, const ss_tz_t *tz)
{
    memset(f, 0, sizeof(*f));
    f->magic = OSD_MAGIC;
    f->version = OSD_VERSION;
    f->size = sizeof(*f);
    f->cfg = *cfg;
    if (tz && tz->count > 0) { f->have_tz = 1; f->tz = *tz; }
    f->sum = fnv1a(PAYLOAD(f), PAYLOAD_LEN);
}

void ss_osd_glue_set(const ss_osd_cfg_t *cfg, const ss_tz_t *tz)
{
    if (!cfg) return;
    static osd_file_t want, have;   /* only the SiteSentry service calls this, under its lock */
    fill_file(&want, cfg, tz);
    TX_INTERRUPT_SAVE_AREA
    TX_DISABLE
    s_osd.cfg = want.cfg;
    s_osd.have_tz = want.have_tz != 0;
    s_osd.tz = want.tz;
    s_osd.loaded = true;
    s_gen++;
    TX_RESTORE
    /* write the copy only when it changed: flash wears */
    if (!file_read(&have) || memcmp(PAYLOAD(&have), PAYLOAD(&want), PAYLOAD_LEN) != 0) file_write(&want);
}

/* a copy of the settings and the site's offset now, loading the saved copy on first use */
static void snapshot(ss_osd_cfg_t *cfg, int64_t now_s, int *offset_min, uint32_t *gen)
{
    if (!s_osd.loaded) {
        static osd_file_t f;   /* first use only; a second caller racing here reads the same file */
        bool ok = file_read(&f);
        TX_INTERRUPT_SAVE_AREA
        TX_DISABLE
        if (!s_osd.loaded) {
            if (ok) { s_osd.cfg = f.cfg; s_osd.have_tz = f.have_tz != 0; s_osd.tz = f.tz; }
            else { ss_osd_defaults(&s_osd.cfg); s_osd.have_tz = false; }
            s_osd.loaded = true;
        }
        TX_RESTORE
    }
    int own = rtc_get_timezone() * 60;   /* the camera's own zone: whole hours on the NE301 */
    TX_INTERRUPT_SAVE_AREA
    TX_DISABLE
    *cfg = s_osd.cfg;
    if (gen) *gen = s_gen;
    /* DECISION: the schedule's offset rules are used even after valid_until (the last known
     * offset beats the camera's own zone); the arming rule is what fails safe on expiry */
    *offset_min = s_osd.have_tz ? ss_offset_min(&s_osd.tz, now_s * 1000) : own;
    TX_RESTORE
}

/* the device name (Device information), read again at most once a minute */
static const char *device_name(void)
{
    uint64_t now = rtc_get_uptime_ms();
    if (!s_name[0] || now - s_name_at >= NAME_REFRESH_MS) {
        qs_device_info_t info;
        if (quick_storage_read_device_info(&info) == 0) {
            snprintf(s_name, sizeof(s_name), "%s", info.device_name);
        }
        s_name_at = now;
    }
    return s_name;
}

static void build_text(ss_osd_text_t *t, ss_osd_cfg_t *cfg_out, int64_t now_s, uint32_t *gen)
{
    ss_osd_cfg_t cfg;
    int offset = 0;
    snapshot(&cfg, now_s, &offset, gen);
    char when[SS_OSD_TIME_BYTES];
    ss_osd_format_time_at(now_s, offset, when, sizeof(when));
    ss_osd_compose(&cfg, device_name(), when, t);
    if (cfg_out) *cfg_out = cfg;
}

void ss_osd_glue_preview(ss_osd_text_t *out)
{
    if (out) build_text(out, NULL, (int64_t)rtc_get_timeStamp(), NULL);
}

/* ---------- frames already labelled (a photo and the stream can share a frame) ---------- */

static ss_osd_marks_t s_marks;
static volatile uint32_t s_double_skipped;   /* frames another user had already labelled */

/* true when the frame is ours to label; false when someone else labelled (or is labelling) it,
 * in which case this waits until they are done so the frame is never encoded half drawn */
static bool frame_is_ours(const uint8_t *fb, bool have_id, uint32_t frame_id, int *slot)
{
    *slot = -1;
    if (!have_id) return true;   /* a frame with no id is never shared (quick snapshot) */
    TX_INTERRUPT_SAVE_AREA
    TX_DISABLE
    int st = ss_osd_mark_claim(&s_marks, fb, frame_id, slot);
    TX_RESTORE
    if (st == SS_OSD_MARK_YOURS) return true;
    volatile uint8_t *state = &s_marks.m[*slot].state;
    for (uint32_t waited = 0; *state == SS_OSD_MARK_DRAWING && waited < MARK_WAIT_MS; waited++) osDelay(1);
    s_double_skipped++;
    *slot = -1;
    return false;
}

static void mark_done(int slot)
{
    TX_INTERRUPT_SAVE_AREA
    TX_DISABLE
    ss_osd_mark_done(&s_marks, slot);
    TX_RESTORE
}

/* the bar's rows: clean and invalidate before drawing, clean after (see ss_osd_draw_frame) */
static void cache_before(uint8_t *fb, uint32_t width, const ss_osd_layout_t *L)
{
    SCB_CleanInvalidateDCache_by_Addr((void *)(fb + (size_t)L->bar_y * width * 2u),
                                      (int32_t)((size_t)L->bar_h * width * 2u));
}

static void cache_after(uint8_t *fb, uint32_t width, const ss_osd_layout_t *L)
{
    SCB_CleanDCache_by_Addr((void *)(fb + (size_t)L->bar_y * width * 2u), (int32_t)((size_t)L->bar_h * width * 2u));
}

void ss_osd_draw_frame(uint8_t *fb, uint32_t width, uint32_t height, uint32_t bpp, bool is_rgb565,
                       bool have_id, uint32_t frame_id)
{
    if (!fb || width == 0 || height == 0) return;
    if (!is_rgb565 || bpp != 2) {
        if (!s_logged) { LOG_SVC_WARN("SiteSentry OSD: frame is not RGB565, not drawn"); s_logged = true; }
        return;
    }
    uint64_t t0 = rtc_get_uptime_ms();
    ss_osd_text_t text;
    ss_osd_cfg_t cfg;
    build_text(&text, &cfg, (int64_t)rtc_get_timeStamp(), NULL);
    if (!cfg.enabled) return;
    ss_osd_layout_t L;
    if (!ss_osd_layout((int)width, (int)height, &text, &L)) return;
    /* the live stream may have labelled this very frame already (it uses the same settings,
     * so it is the same label): never draw it twice */
    int slot;
    if (!frame_is_ours(fb, have_id, frame_id, &slot)) return;
    /* DECISION: the frame buffers are in PSRAM, which the CPU caches (write-through by the
     * default memory map). Clean and invalidate the bar's rows first so the blend reads what
     * the camera wrote, and clean them after so a DMA reader (the JPEG path reads with the
     * CPU; the video encoder, if it shares this frame, by DMA) sees the bar. */
    cache_before(fb, width, &L);
    ss_osd_draw_rgb565((uint16_t *)(void *)fb, (int)width, (int)height, (int)width, &text, NULL);
    cache_after(fb, width, &L);
    if (slot >= 0) mark_done(slot);
    uint64_t ms = rtc_get_uptime_ms() - t0;
    if (!s_logged || ms >= SLOW_DRAW_MS) {
        LOG_SVC_INFO("SiteSentry OSD: drawn on %lux%lu in %lu ms", (unsigned long)width,
                     (unsigned long)height, (unsigned long)ms);
        s_logged = true;
    }
}

/* ---------- the live video stream (9003) ---------- */

static struct {
    ss_osd_strip_t strip;
    uint8_t *map;
    size_t map_size;
    int64_t text_s;          /* the second the strip's time text is for */
    uint32_t gen;            /* the settings it was built from */
    ss_osd_size_t size;
    bool on;                 /* enabled and live_view, as of the last text build */
    bool alloc_failed;
    uint64_t last_frame_ms;
    uint32_t frames;
    uint64_t sum_cycles, max_cycles;
} s_live;

static uint32_t cycles_now(void)
{
    static bool started;
    if (!started) {
        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;   /* the cycle counter; read only, never reset */
        DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
        started = true;
    }
    return DWT->CYCCNT;
}

static uint32_t cycles_to_us(uint64_t c)
{
    uint32_t hz = SystemCoreClock ? SystemCoreClock : 800000000u;
    return (uint32_t)(c * 1000000u / hz);
}

void ss_osd_draw_live(uint8_t *fb, uint32_t width, uint32_t height, uint32_t bpp, bool is_rgb565,
                      uint32_t frame_id)
{
    if (!fb || width == 0 || height == 0 || !is_rgb565 || bpp != 2) return;
    uint32_t c0 = cycles_now();
    uint64_t now_ms = rtc_get_uptime_ms();
    if (s_live.last_frame_ms == 0 || now_ms - s_live.last_frame_ms >= LIVE_GAP_MS) {
        s_live.frames = 0;          /* a new live view session: measure it again */
        s_live.sum_cycles = s_live.max_cycles = 0;
    }
    s_live.last_frame_ms = now_ms;

    /* the text only changes once a second, or when the settings change */
    int64_t now_s = (int64_t)rtc_get_timeStamp();
    uint32_t gen = s_gen;
    static ss_osd_text_t text;   /* only the camera node's thread calls this */
    if (now_s != s_live.text_s || gen != s_live.gen) {   /* a failed build is tried again next second */
        ss_osd_cfg_t cfg;
        build_text(&text, &cfg, now_s, &gen);
        s_live.text_s = now_s;
        s_live.gen = gen;
        s_live.on = cfg.enabled && cfg.live_view;
        s_live.size = cfg.size;
        if (!s_live.on) { s_live.strip.valid = false; return; }
        size_t need = ss_osd_strip_bytes((int)width, (int)height, cfg.size);
        if (need == 0) { s_live.strip.valid = false; return; }
        if (need > s_live.map_size) {
            if (s_live.map) buffer_free(s_live.map);
            s_live.map = (uint8_t *)buffer_calloc(1, need);
            s_live.map_size = s_live.map ? need : 0;
            ss_osd_strip_init(&s_live.strip, s_live.map, s_live.map_size);
            if (!s_live.map && !s_live.alloc_failed) {
                LOG_SVC_WARN("SiteSentry OSD: no memory for the live view label (%lu bytes), live view shown without it",
                             (unsigned long)need);
                s_live.alloc_failed = true;
            }
        }
        if (!s_live.map) return;
        if (!ss_osd_strip_prepare(&s_live.strip, (int)width, (int)height, &text)) return;
    }
    if (!s_live.on || !s_live.strip.valid || s_live.strip.width != (int)width || s_live.strip.height != (int)height) {
        return;
    }

    int slot;
    if (!frame_is_ours(fb, true, frame_id, &slot)) return;   /* a photo labelled it already */
    cache_before(fb, width, &s_live.strip.L);
    ss_osd_strip_apply(&s_live.strip, (uint16_t *)(void *)fb, (int)width);
    cache_after(fb, width, &s_live.strip.L);
    if (slot >= 0) mark_done(slot);

    uint32_t c = cycles_now() - c0;
    s_live.sum_cycles += c;
    if (c > s_live.max_cycles) s_live.max_cycles = c;
    s_live.frames++;
    uint32_t us = cycles_to_us(c);
    if (s_live.frames == LIVE_REPORT_FRAMES) {
        LOG_SVC_INFO("SiteSentry OSD: live view %lux%lu (%s), label %lu us a frame on average, %lu us at most, "
                     "over %lu frames (%lu full redraws, %lu time redraws, %lu frames labelled by a photo)",
                     (unsigned long)width, (unsigned long)height, ss_osd_size_name(s_live.size),
                     (unsigned long)cycles_to_us(s_live.sum_cycles / s_live.frames),
                     (unsigned long)cycles_to_us(s_live.max_cycles), (unsigned long)s_live.frames,
                     (unsigned long)s_live.strip.full_builds, (unsigned long)s_live.strip.time_builds,
                     (unsigned long)s_double_skipped);
    } else if (us >= LIVE_SLOW_US) {
        LOG_SVC_INFO("SiteSentry OSD: live view label took %lu us", (unsigned long)us);
    }
}

/* ---------- us-v4.3.1-13: the label on top of the AI boxes (see ss_osd.h) ---------- */

static uint16_t *s_rows;
static size_t s_rows_size;
static bool s_rows_saved;
static int s_rows_y;

bool ss_osd_live_boxes_begin(uint8_t *fb, uint32_t width, uint32_t height, uint32_t bpp, bool is_rgb565)
{
    s_rows_saved = false;
    if (!fb || !is_rgb565 || bpp != 2) return false;
    /* the live label as the camera node last built it (this runs in the same thread) */
    if (!s_live.on || !s_live.strip.valid || s_live.strip.width != (int)width || s_live.strip.height != (int)height) return false;
    int y = s_live.strip.L.bar_y;
    size_t need = ss_osd_rows_bytes((int)width, y, (int)height);
    if (need == 0) return false;
    if (need > s_rows_size) {
        if (s_rows) buffer_free(s_rows);
        s_rows = (uint16_t *)buffer_calloc(1, need);
        s_rows_size = s_rows ? need : 0;
        if (!s_rows) return false;
    }
    /* what the camera (or a photo's label) left in the rows, read past the cache */
    SCB_CleanInvalidateDCache_by_Addr((void *)(fb + (size_t)y * width * 2u), (int32_t)need);
    ss_osd_rows_save((const uint16_t *)(void *)fb, (int)width, (int)width, y, (int)height, s_rows);
    s_rows_y = y;
    s_rows_saved = true;
    return true;
}

void ss_osd_live_boxes_end(uint8_t *fb, uint32_t width, uint32_t height)
{
    if (!s_rows_saved || !fb) return;
    s_rows_saved = false;
    size_t n = ss_osd_rows_bytes((int)width, s_rows_y, (int)height);
    /* the DMA2D drew the boxes in memory: drop any stale cached copy, write the rows back, and
     * clean them so the encoder (DMA) reads them */
    SCB_InvalidateDCache_by_Addr((void *)(fb + (size_t)s_rows_y * width * 2u), (int32_t)n);
    ss_osd_rows_restore((uint16_t *)(void *)fb, (int)width, (int)width, s_rows_y, (int)height, s_rows);
    SCB_CleanDCache_by_Addr((void *)(fb + (size_t)s_rows_y * width * 2u), (int32_t)n);
}
