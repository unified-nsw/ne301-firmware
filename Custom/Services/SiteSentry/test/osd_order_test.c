/*
 * SiteSentry fork: host-side test for the label on top of the AI boxes (us-v4.3.1-13): the order
 * the camera node draws in (keep the label's rows, the boxes, put the rows back, the label), on a
 * synthetic 1280x720 RGB565 frame, with the camera's own label code (ss_osd.c). Not part of the
 * firmware. Also prints the label's rows at 1280x720 for each size (docs/PORTAL-CHANGES.md 20b).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ss_osd.h"

static int failures = 0, checks = 0;
static const char *current = "";
#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)
#define IT(name) current = name

#define W 1280
#define H 720

static void picture(uint16_t *fb)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) fb[y * W + x] = (uint16_t)(((x * 31 / W) << 11) | ((y * 63 / H) << 5) | ((x + y) & 31));
}

/* an AI box as CamThink's drawer makes it: a 3 pixel green outline and a filled caption bar above */
static void box(uint16_t *fb, int x0, int y0, int x1, int y1)
{
    const uint16_t green = 0x07e0, black = 0x0000;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            bool edge = x - x0 < 3 || x1 - x < 3 || y - y0 < 3 || y1 - y < 3;
            if (edge && y >= 0 && y < H && x >= 0 && x < W) fb[y * W + x] = green;
        }
    for (int y = y0 - 20; y < y0; y++)
        for (int x = x0; x < x0 + 120; x++) if (y >= 0 && y < H && x < W) fb[y * W + x] = black;
}

static bool rows_equal(const uint16_t *a, const uint16_t *b, int y0, int y1)
{
    return memcmp(a + (size_t)y0 * W, b + (size_t)y0 * W, (size_t)(y1 - y0) * W * 2u) == 0;
}

int main(void)
{
    printf("== The label on top of the AI boxes (us-v4.3.1-13) ==\n");
    static uint16_t ref[W * H], fb[W * H], saved[W * H];
    static const ss_osd_size_t sizes[] = { SS_OSD_SIZE_SMALL, SS_OSD_SIZE_MEDIUM, SS_OSD_SIZE_LARGE };
    for (size_t si = 0; si < 3; si++) {
        ss_osd_cfg_t cfg;
        ss_osd_defaults(&cfg);
        cfg.size = sizes[si];
        snprintf(cfg.site_name, sizeof(cfg.site_name), "Test Yard");
        snprintf(cfg.camera_name, sizeof(cfg.camera_name), "Gate Camera");
        ss_osd_text_t text;
        ss_osd_compose(&cfg, "NE301", "02 Dec 2026 14:15:22", &text);
        size_t mb = ss_osd_strip_bytes(W, H, cfg.size);
        uint8_t *map = malloc(mb);
        ss_osd_strip_t strip;
        ss_osd_strip_init(&strip, map, mb);
        EXPECT(ss_osd_strip_prepare(&strip, W, H, &text));
        int bar_y = strip.L.bar_y;
        printf("  %s at %dx%d: the label's rows are %d to %d (%d rows, the bottom %.1f%% of the picture), the whole width; "
               "text %d px high from row %d\n", ss_osd_size_name(cfg.size), W, H, bar_y, H - 1, H - bar_y,
               100.0 * (H - bar_y) / H, strip.L.cell, strip.L.text_y);
        EXPECT(strip.L.bar_y + strip.L.bar_h == H);

        /* the label alone: what the band must look like */
        picture(ref);
        ss_osd_strip_apply(&strip, ref, W);

        IT("the live stream: rows kept, boxes, rows back, label: the label's rows exactly as the label drew them");
        picture(fb);
        ss_osd_rows_save(fb, W, W, bar_y, H, saved);
        box(fb, 300, 250, 700, H - 1);             /* a person walking out of the bottom of the picture */
        box(fb, 900, bar_y - 30, 1100, bar_y + 40);  /* a box straddling the top of the label */
        ss_osd_rows_restore(fb, W, W, bar_y, H, saved);
        ss_osd_strip_apply(&strip, fb, W);
        EXPECT(rows_equal(fb, ref, bar_y, H));
        IT("the boxes stay above the label");
        EXPECT(fb[300 * W + 301] == 0x07e0 && fb[(bar_y - 1) * W + 301] == 0x07e0 && fb[(bar_y - 2) * W + 901] == 0x07e0);
        EXPECT(!rows_equal(fb, ref, 0, bar_y));

        IT("a frame a photo labelled first (the live label then skipped): its label untouched by the boxes");
        picture(fb);
        ss_osd_strip_apply(&strip, fb, W);          /* the photo's label */
        ss_osd_rows_save(fb, W, W, bar_y, H, saved);
        box(fb, 300, 250, 700, H - 1);
        ss_osd_rows_restore(fb, W, W, bar_y, H, saved);
        EXPECT(rows_equal(fb, ref, bar_y, H));

        IT("without the rows kept (9012's order on a photo-labelled frame) the boxes cover the label");
        picture(fb);
        ss_osd_strip_apply(&strip, fb, W);
        box(fb, 300, 250, 700, H - 1);
        EXPECT(!rows_equal(fb, ref, bar_y, H));
        IT("rows sizes");
        EXPECT(ss_osd_rows_bytes(W, bar_y, H) == (size_t)W * (size_t)(H - bar_y) * 2u && ss_osd_rows_bytes(W, H, H) == 0);
        free(map);
    }
    if (failures) { printf("%d of %d label order checks FAILED\n", failures, checks); return 1; }
    printf("All %d label order checks passed\n", checks);
    return 0;
}
