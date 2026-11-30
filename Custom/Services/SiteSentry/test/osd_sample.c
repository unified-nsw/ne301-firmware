/*
 * SiteSentry fork: draws the label onto a raw RGB565 frame on the build computer, exactly as
 * the camera does, so the result can be looked at (osd_samples.py turns photos into frames and
 * back into PNGs). Not part of the firmware.
 *   osd_sample <in.rgb565> <out.rgb565> <width> <height> <middle text> <time text>
 *              [small|medium|large] [photo|live] [nobrand]
 * "photo" uses the photo path (ss_osd_draw_rgb565), "live" the live stream's cached strip.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ss_osd.h"

int main(int argc, char **argv)
{
    if (argc < 7) {
        fprintf(stderr, "usage: osd_sample in out width height middle time [size] [photo|live] [nobrand]\n");
        return 2;
    }
    int w = atoi(argv[3]), h = atoi(argv[4]);
    size_t n = (size_t)w * (size_t)h;
    uint16_t *fb = malloc(n * 2);
    FILE *f = fopen(argv[1], "rb");
    if (!fb || !f || fread(fb, 2, n, f) != n) { fprintf(stderr, "cannot read %s\n", argv[1]); return 1; }
    fclose(f);
    ss_osd_text_t t;
    memset(&t, 0, sizeof(t));
    t.size = SS_OSD_SIZE_DEFAULT;
    if (argc > 7 && !ss_osd_size_parse(argv[7], &t.size)) { fprintf(stderr, "size must be small, medium or large\n"); return 2; }
    bool live = argc > 8 && strcmp(argv[8], "live") == 0;
    t.show_brand = !(argc > 9 && strcmp(argv[9], "nobrand") == 0);
    snprintf(t.middle, sizeof(t.middle), "%s", argv[5]);
    snprintf(t.time, sizeof(t.time), "%s", argv[6]);
    ss_osd_layout_t L;
    if (live) {
        size_t need = ss_osd_strip_bytes(w, h, t.size);
        uint8_t *map = malloc(need ? need : 1);
        ss_osd_strip_t st;
        ss_osd_strip_init(&st, map, need);
        if (!ss_osd_strip_prepare(&st, w, h, &t)) { fprintf(stderr, "nothing drawn\n"); return 1; }
        ss_osd_strip_apply(&st, fb, w);
        L = st.L;
        free(map);
    } else if (!ss_osd_draw_rgb565(fb, w, h, w, &t, &L)) {
        fprintf(stderr, "nothing drawn\n");
        return 1;
    }
    printf("%dx%d %s %s: cell %d (font %d x%d), bar %d px from row %d, %d band pieces, middle \"%s\"\n",
           w, h, ss_osd_size_name(t.size), live ? "live" : "photo", L.cell, L.base, L.scale, L.bar_h, L.bar_y,
           L.box_n, L.middle);
    f = fopen(argv[2], "wb");
    if (!f || fwrite(fb, 2, n, f) != n) return 1;
    fclose(f);
    free(fb);
    return 0;
}
