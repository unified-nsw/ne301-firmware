/**
 * @file ss_osd_glue.c
 * @brief SiteSentry fork: the camera side of the on-screen display. See ss_osd_glue.h.
 *
 * Where the settings come from: the SiteSentry service owns them (/sitesentry.json, "osd")
 * and hands them over with ss_osd_glue_set(). A wake from sleep takes its photo before the
 * services start, so the glue also keeps a copy in /sitesentry_osd.bin (a fixed binary
 * record with a checksum, read without parsing) and reads it on first use. A missing or
 * damaged file means the defaults: OSD on, device name, the camera's own time zone.
 */
#include "ss_osd_glue.h"
#include "storage.h"
#include "drtc.h"
#include "quick_storage.h"
#include "debug.h"
#include "tx_api.h"
#include "stm32n6xx_hal.h"
#include <string.h>
#include <stdio.h>

#define OSD_FILE      "/sitesentry_osd.bin"
#define OSD_FILE_TMP  "/sitesentry_osd.tmp"
#define OSD_MAGIC     0x4453534Fu   /* "OSSD" */
#define OSD_VERSION   1u
#define NAME_REFRESH_MS 60000u
#define SLOW_DRAW_MS  20u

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
    TX_RESTORE
    /* write the copy only when it changed: flash wears */
    if (!file_read(&have) || memcmp(PAYLOAD(&have), PAYLOAD(&want), PAYLOAD_LEN) != 0) file_write(&want);
}

/* a copy of the settings and the site's offset now, loading the saved copy on first use */
static void snapshot(ss_osd_cfg_t *cfg, int64_t now_s, int *offset_min)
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

static bool build_text(ss_osd_text_t *t, bool *enabled)
{
    ss_osd_cfg_t cfg;
    int64_t now_s = (int64_t)rtc_get_timeStamp();
    int offset = 0;
    snapshot(&cfg, now_s, &offset);
    char when[SS_OSD_TIME_BYTES];
    ss_osd_format_time_at(now_s, offset, when, sizeof(when));
    ss_osd_compose(&cfg, device_name(), when, t);
    if (enabled) *enabled = cfg.enabled;
    return true;
}

void ss_osd_glue_preview(ss_osd_text_t *out)
{
    if (out) build_text(out, NULL);
}

void ss_osd_draw_frame(uint8_t *fb, uint32_t width, uint32_t height, uint32_t bpp, bool is_rgb565)
{
    if (!fb || width == 0 || height == 0) return;
    if (!is_rgb565 || bpp != 2) {
        if (!s_logged) { LOG_SVC_WARN("SiteSentry OSD: frame is not RGB565, not drawn"); s_logged = true; }
        return;
    }
    uint64_t t0 = rtc_get_uptime_ms();
    ss_osd_text_t text;
    bool enabled = true;
    build_text(&text, &enabled);
    if (!enabled) return;
    ss_osd_layout_t L;
    if (!ss_osd_layout((int)width, (int)height, &text, &L)) return;
    /* DECISION: the frame buffers are in PSRAM, which the CPU caches (write-through by the
     * default memory map). Clean and invalidate the bar's rows first so the blend reads what
     * the camera wrote, and clean them after so a DMA reader (the JPEG path reads with the
     * CPU; the video encoder, if it shares this frame, by DMA) sees the bar. */
    uint8_t *bar = fb + (size_t)L.bar_y * width * 2u;
    int32_t bar_len = (int32_t)((size_t)L.bar_h * width * 2u);
    SCB_CleanInvalidateDCache_by_Addr((void *)bar, bar_len);
    ss_osd_draw_rgb565((uint16_t *)(void *)fb, (int)width, (int)height, (int)width, &text, NULL);
    SCB_CleanDCache_by_Addr((void *)bar, bar_len);
    uint64_t ms = rtc_get_uptime_ms() - t0;
    if (!s_logged || ms >= SLOW_DRAW_MS) {
        LOG_SVC_INFO("SiteSentry OSD: drawn on %lux%lu in %lu ms", (unsigned long)width,
                     (unsigned long)height, (unsigned long)ms);
        s_logged = true;
    }
}
