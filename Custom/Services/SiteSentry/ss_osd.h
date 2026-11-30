/**
 * @file ss_osd.h
 * @brief SiteSentry fork: the on-screen display (OSD) burned into every photo.
 *
 * Lucas, 2026-11-30: the camera draws the overlay, not the portal. A bar along the bottom of
 * the photo: the red U logo and "SiteSentry" on the left, the site and camera names in the
 * middle, the date and time the photo was taken (site time, with seconds) on the right.
 *
 * Pure: the C library and ss_arming.c only, no RTOS, no hardware, no allocation, so the text,
 * the layout and the drawing are tested on a computer (test/osd_test.c). The camera side
 * (where the frame comes from, the clock, the stored settings) is in ss_osd_glue.c.
 *
 * The frame is drawn into in place, before it is JPEG encoded: RGB565, one 16-bit word per
 * pixel (red in the top 5 bits), rows of `stride` pixels, as the camera's DCMIPP pipe 1 writes
 * it. Nothing is moved or cropped: the bar covers the bottom rows of the picture, so the
 * photo keeps its size and the AI boxes keep their coordinates.
 */
#ifndef SS_OSD_H
#define SS_OSD_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "ss_arming.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SS_OSD_NAME_MAX      40     /* characters kept from a site or camera name */
#define SS_OSD_NAME_BYTES    (SS_OSD_NAME_MAX + 1)
#define SS_OSD_DEVICE_BYTES  64
#define SS_OSD_MIDDLE_BYTES  (2 * SS_OSD_NAME_MAX + 8)
#define SS_OSD_TIME_BYTES    32
#define SS_OSD_BRAND         "SiteSentry"
#define SS_OSD_TIME_NOT_SET  "Time not set"

/** The settings (set_osd, or the camera's own web page). Names are already made drawable. */
typedef struct {
    bool enabled;
    bool show_logo;              /* the U logo and the word SiteSentry */
    bool show_time;
    char site_name[SS_OSD_NAME_BYTES];
    char camera_name[SS_OSD_NAME_BYTES];
} ss_osd_cfg_t;

/** The defaults: on, logo and time shown, no names (the device name stands in). */
void ss_osd_defaults(ss_osd_cfg_t *cfg);

/**
 * Makes a UTF-8 string drawable: ASCII 32 to 126 are kept, every other character (one '?'
 * per character, not per byte; a broken byte is one '?') becomes '?'. Leading and trailing
 * spaces are dropped. More than max_chars characters are cut to fit with "..." (three full
 * stops) at the end. out_size must be at least max_chars + 1.
 * @return the length written
 */
size_t ss_osd_sanitize(const char *utf8, char *out, size_t out_size, size_t max_chars);

/**
 * The time text: "Mon 30 Nov 2026 10:31:45" in the site's time, or "Time not set" when the
 * camera's clock was never set (before 2024).
 * @param utc_s        the moment the photo was taken (seconds since 1970 UTC)
 * @param tz           the site's offset rules from set_schedule, or NULL
 * @param fallback_min the camera's own time zone in minutes, used when tz is NULL or empty
 */
void ss_osd_format_time(int64_t utc_s, const ss_tz_t *tz, int fallback_min, char *out, size_t n);

/** The same, with the offset already known (minutes ahead of UTC). */
void ss_osd_format_time_at(int64_t utc_s, int offset_min, char *out, size_t n);

/** The three pieces of text, ready to draw. */
typedef struct {
    bool show_brand;             /* logo and SiteSentry */
    char middle[SS_OSD_MIDDLE_BYTES];
    char time[SS_OSD_TIME_BYTES];   /* empty: no time shown */
} ss_osd_text_t;

/**
 * Builds the text: "Site, Camera"; just one of them when the other is empty; the device name
 * when both are empty (a camera not yet set up in the portal).
 */
void ss_osd_compose(const ss_osd_cfg_t *cfg, const char *device_name, const char *time_text,
                    ss_osd_text_t *out);

/** Where everything goes on a photo of a given size. */
typedef struct {
    int base;                    /* font cell (27 or 36) */
    int scale;                   /* integer scale, 1 to 3 */
    int cell;                    /* base * scale: text height in pixels */
    int bar_y, bar_h;            /* the band: rows bar_y to the bottom */
    int text_y;                  /* top of the text cells */
    int logo_x, logo_y, logo_w, logo_h;   /* logo_w 0: no logo */
    int brand_x, brand_w;        /* brand_w 0: no SiteSentry */
    int middle_x, middle_w;      /* middle_w 0: no middle text */
    char middle[SS_OSD_MIDDLE_BYTES];     /* the middle text as drawn (maybe cut with "...") */
    int time_x, time_w;          /* time_w 0: no time */
} ss_osd_layout_t;

/** Picks the font size for a photo height: about 5% of the height, whole-number scaling. */
void ss_osd_pick_size(int height, int *base, int *scale);

/** Width in pixels of text at a font cell and scale. */
int ss_osd_text_width(const char *text, int base, int scale);

/**
 * Lays the bar out. Returns false when the photo is too small for any of it (under 64 x 48).
 * When space is short: the middle text is cut with "...", then dropped; then the logo and the
 * word SiteSentry are dropped; the time is the last to go.
 */
bool ss_osd_layout(int width, int height, const ss_osd_text_t *text, ss_osd_layout_t *out);

/**
 * Draws the bar into an RGB565 frame: the band (75% navy over the picture), then the logo
 * and the white text. fb holds height rows of stride pixels (stride >= width).
 * @return true when something was drawn; *layout (optional) gets the layout used
 */
bool ss_osd_draw_rgb565(uint16_t *fb, int width, int height, int stride, const ss_osd_text_t *text,
                        ss_osd_layout_t *layout);

#ifdef __cplusplus
}
#endif

#endif /* SS_OSD_H */
