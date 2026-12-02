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
 * it. Nothing is moved or cropped: the label covers part of the bottom rows of the picture, so
 * the photo keeps its size and the AI boxes keep their coordinates.
 *
 * Build 9003 (Lucas, 2026-11-30: "make the OSD smaller, and shown on the camera's web page
 * live view"): three sizes, small by default; the navy band only behind each piece of text
 * instead of the full width; and a cached strip (ss_osd_strip_*) so the live video stream can
 * carry the same label every frame cheaply, redrawing only the time once a second.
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

/** Text height: small about 2.75% of the picture's height, medium 3.75%, large 5% (9002). */
typedef enum {
    SS_OSD_SIZE_SMALL = 0,
    SS_OSD_SIZE_MEDIUM = 1,
    SS_OSD_SIZE_LARGE = 2,
} ss_osd_size_t;

#define SS_OSD_SIZE_DEFAULT SS_OSD_SIZE_SMALL

/** "small", "medium", "large" */
const char *ss_osd_size_name(ss_osd_size_t s);
bool ss_osd_size_parse(const char *s, ss_osd_size_t *out);

/** The settings (set_osd, or the camera's own web page). Names are already made drawable. */
typedef struct {
    bool enabled;                /* the label on photos (and the master switch for the live view) */
    bool show_logo;              /* the U logo and the word SiteSentry */
    bool show_time;
    char site_name[SS_OSD_NAME_BYTES];
    char camera_name[SS_OSD_NAME_BYTES];
    ss_osd_size_t size;          /* 9003 */
    bool live_view;              /* 9003: the same label on the live video stream (when enabled) */
} ss_osd_cfg_t;

/** The defaults: on, logo and time shown, no names (the device name stands in), small, and
 *  on the live view too. */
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
    ss_osd_size_t size;
} ss_osd_text_t;

/**
 * Builds the text: "Site, Camera"; just one of them when the other is empty; the device name
 * when both are empty (a camera not yet set up in the portal).
 */
void ss_osd_compose(const ss_osd_cfg_t *cfg, const char *device_name, const char *time_text,
                    ss_osd_text_t *out);

#define SS_OSD_BOX_MAX 3

/** A piece of the navy band: columns x to x + w - 1, rows bar_y to the bottom. */
typedef struct {
    int x, w;
} ss_osd_box_t;

/** Where everything goes on a photo of a given size. */
typedef struct {
    int base;                    /* font cell (20, 27, 30, 36 or 42) */
    int scale;                   /* integer scale, 1 to 3 */
    int cell;                    /* base * scale: text height in pixels */
    int bar_y, bar_h;            /* the label's rows: bar_y to the bottom */
    int box_n;                   /* the band, only behind the text: 1 to 3 pieces, left to right */
    ss_osd_box_t box[SS_OSD_BOX_MAX];
    int text_y;                  /* top of the text cells */
    int logo_x, logo_y, logo_w, logo_h;   /* logo_w 0: no logo */
    int brand_x, brand_w;        /* brand_w 0: no SiteSentry */
    int middle_x, middle_w;      /* middle_w 0: no middle text */
    char middle[SS_OSD_MIDDLE_BYTES];     /* the middle text as drawn (maybe cut with "...") */
    int time_x, time_w;          /* time_w 0: no time */
} ss_osd_layout_t;

/** Picks the font cell and scale for a photo height and a label size (whole-number scaling). */
void ss_osd_pick_size(int height, ss_osd_size_t size, int *base, int *scale);

/** Width in pixels of text at a font cell and scale. */
int ss_osd_text_width(const char *text, int base, int scale);

/**
 * Lays the label out. Returns false when the photo is too small for any of it (under 64 x 48).
 * When space is short: the middle text is cut with "...", then dropped; then the logo and the
 * word SiteSentry are dropped; the time is the last to go. The band is made of a piece behind
 * each part (left piece from the left edge, right piece to the right edge); pieces that would
 * touch are joined.
 */
bool ss_osd_layout(int width, int height, const ss_osd_text_t *text, ss_osd_layout_t *out);

/**
 * Draws the label into an RGB565 frame: the band (75% navy over the picture), then the logo
 * and the white text. fb holds height rows of stride pixels (stride >= width). Photos use this.
 * @return true when something was drawn; *layout (optional) gets the layout used
 */
bool ss_osd_draw_rgb565(uint16_t *fb, int width, int height, int stride, const ss_osd_text_t *text,
                        ss_osd_layout_t *layout);

/* ---------- the cached strip, for the live video stream (9003) ---------- */

/**
 * The label pre-rendered once as a map of its ink (which pixel gets how much white or red),
 * so a video frame only needs the band blend and the ink pixels: no font decoding per frame.
 * The map is rebuilt only when the layout changes; when only the time text changes (once a
 * second) only the time's columns are redrawn. Applying the strip gives exactly the pixels of
 * ss_osd_draw_rgb565() on the same frame (host tested).
 */
typedef struct {
    bool valid;
    int width, height;
    ss_osd_layout_t L;
    char time[SS_OSD_TIME_BYTES];
    uint8_t *map;                /* bar_h rows of width bytes; owned by the caller */
    size_t map_size;
    uint32_t full_builds;        /* counters, for the tests and the log */
    uint32_t time_builds;
} ss_osd_strip_t;

/** Bytes of map needed for a frame size and label size (0 when nothing would be drawn). */
size_t ss_osd_strip_bytes(int width, int height, ss_osd_size_t size);

/** Starts an empty strip on a map buffer the caller owns. */
void ss_osd_strip_init(ss_osd_strip_t *s, uint8_t *map, size_t map_size);

/**
 * Brings the strip up to date for this frame size and text, redrawing only what changed.
 * @return false when nothing is to be drawn (too small) or the map is too small
 */
bool ss_osd_strip_prepare(ss_osd_strip_t *s, int width, int height, const ss_osd_text_t *text);

/** Puts the prepared label on a frame of the strip's size (rows of stride pixels). */
void ss_osd_strip_apply(const ss_osd_strip_t *s, uint16_t *fb, int stride);

/* ---------- us-v4.3.1-13: the label on top of the AI boxes ---------- */

/**
 * Lucas, 2 Dec: the label sits on top of everything. The live stream's AI boxes (CamThink's
 * ai_draw_results, drawn by the DMA2D) are drawn on the frame before the label; a frame a photo
 * labelled first is not labelled again (it is blended, so twice would darken it), so the boxes
 * could cover that label. The camera keeps the label's rows (bar_y to the bottom, the whole width)
 * as they were before the boxes and puts them back after, then labels: the boxes stop at the top
 * of the label's rows and the label's pixels are exactly what the label drew, whichever path
 * labelled the frame. Rows only, one copy each way, and only on frames that have boxes.
 */
size_t ss_osd_rows_bytes(int width, int bar_y, int height);
void ss_osd_rows_save(const uint16_t *fb, int stride, int width, int bar_y, int height, uint16_t *out);
void ss_osd_rows_restore(uint16_t *fb, int stride, int width, int bar_y, int height, const uint16_t *in);

/* ---------- frames already labelled (9003) ---------- */

/**
 * A photo and the live stream can hold the same camera buffer at once (the camera hands the
 * latest frame to everyone who asks). Both draw the same label, so the first to claim a frame
 * draws it and the other leaves it alone: a frame is never labelled twice. Frames are told
 * apart by buffer and frame id (a buffer is refilled with a new id). Not thread safe on its
 * own: the camera side calls it with interrupts off.
 */
#define SS_OSD_MARKS 8
enum { SS_OSD_MARK_YOURS = 0, SS_OSD_MARK_DRAWING = 1, SS_OSD_MARK_DONE = 2 };

typedef struct {
    struct { const void *fb; uint32_t frame_id; uint8_t state; } m[SS_OSD_MARKS];
    uint32_t next;
} ss_osd_marks_t;

/**
 * Claims a frame. SS_OSD_MARK_YOURS: draw it, then call ss_osd_mark_done(*slot).
 * SS_OSD_MARK_DRAWING: someone else is drawing it now (wait for DONE, do not draw).
 * SS_OSD_MARK_DONE: already labelled, do not draw.
 */
int ss_osd_mark_claim(ss_osd_marks_t *t, const void *fb, uint32_t frame_id, int *slot);
void ss_osd_mark_done(ss_osd_marks_t *t, int slot);

#ifdef __cplusplus
}
#endif

#endif /* SS_OSD_H */
