/*
 * SiteSentry fork: draws the OSD onto a raw RGB565 frame on the build computer, exactly as the
 * camera does, so the result can be looked at (osd_samples.py turns photos into frames and
 * back into PNGs). Not part of the firmware.
 *   osd_sample <in.rgb565> <out.rgb565> <width> <height> <middle text> <time text> [nobrand]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ss_osd.h"

int main(int argc, char **argv)
{
    if (argc < 7) { fprintf(stderr, "usage: osd_sample in out width height middle time [nobrand]\n"); return 2; }
    int w = atoi(argv[3]), h = atoi(argv[4]);
    size_t n = (size_t)w * (size_t)h;
    uint16_t *fb = malloc(n * 2);
    FILE *f = fopen(argv[1], "rb");
    if (!fb || !f || fread(fb, 2, n, f) != n) { fprintf(stderr, "cannot read %s\n", argv[1]); return 1; }
    fclose(f);
    ss_osd_text_t t;
    memset(&t, 0, sizeof(t));
    t.show_brand = !(argc > 7 && strcmp(argv[7], "nobrand") == 0);
    snprintf(t.middle, sizeof(t.middle), "%s", argv[5]);
    snprintf(t.time, sizeof(t.time), "%s", argv[6]);
    ss_osd_layout_t L;
    if (!ss_osd_draw_rgb565(fb, w, h, w, &t, &L)) { fprintf(stderr, "nothing drawn\n"); return 1; }
    printf("%dx%d: cell %d (font %d x%d), bar %d px from row %d, middle \"%s\"\n",
           w, h, L.cell, L.base, L.scale, L.bar_h, L.bar_y, L.middle);
    f = fopen(argv[2], "wb");
    if (!f || fwrite(fb, 2, n, f) != n) return 1;
    fclose(f);
    free(fb);
    return 0;
}
