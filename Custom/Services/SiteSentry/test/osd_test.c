/*
 * SiteSentry fork: host-side tests for ss_osd.c (the on-screen display burned into photos)
 * and the set_osd command in ss_proto.c. Not part of the firmware.
 *
 * Covers: the text (names, the device name standing in, unsupported characters, length caps),
 * the time (site time from the stored offset rules across both daylight saving changes,
 * the camera's own zone, "Time not set"), the layout at every resolution the camera uploads
 * at and every size, the drawing (only the bar is touched, the band colour, any stride), the
 * cached strip for the live stream (exactly a full redraw, time ticking, only the time
 * redrawn), frames never labelled twice, the AI's buffer untouched, and the cost.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ss_osd.h"
#include "ss_proto.h"
#include "tz_fixtures.h"

static int failures = 0, checks = 0;
static const char *current = "";
#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)
#define IT(name) current = name

static char buf[128];

static const char *san(const char *in, size_t max)
{
    ss_osd_sanitize(in, buf, sizeof(buf), max);
    return buf;
}

static void test_sanitize(void)
{
    IT("plain ASCII is kept, outer spaces are dropped");
    EXPECT(strcmp(san("Test Yard", 40), "Test Yard") == 0);
    EXPECT(strcmp(san("   Gate 3  ", 40), "Gate 3") == 0);
    EXPECT(strcmp(san("", 40), "") == 0);
    EXPECT(strcmp(san("    ", 40), "") == 0);
    EXPECT(ss_osd_sanitize(NULL, buf, sizeof(buf), 40) == 0 && buf[0] == '\0');

    IT("every character the font cannot draw becomes one '?' (per character, not per byte)");
    EXPECT(strcmp(san("Caf\xC3\xA9", 40), "Caf?") == 0);                    /* e acute, 2 bytes */
    EXPECT(strcmp(san("\xE2\x80\x94 dash", 40), "? dash") == 0);            /* a long dash, 3 bytes */
    EXPECT(strcmp(san("Yard \xF0\x9F\x93\xB7", 40), "Yard ?") == 0);       /* an emoji, 4 bytes */
    EXPECT(strcmp(san("\xE6\x9D\xB1\xE4\xBA\xAC", 40), "??") == 0);         /* two CJK characters */
    EXPECT(strcmp(san("tab\there\nnew", 40), "tab?here?new") == 0);        /* control characters */
    EXPECT(strcmp(san("a\x7f" "b", 40), "a?b") == 0);                        /* DEL */

    IT("broken UTF-8 never swallows good characters after it");
    EXPECT(strcmp(san("\xC3" "AB", 40), "?AB") == 0);                        /* lead byte, no follower */
    EXPECT(strcmp(san("\x80\x80Z", 40), "??Z") == 0);                        /* stray continuations */
    EXPECT(strcmp(san("\xE2\x80Z", 40), "?" "?Z") == 0);                     /* cut short */
    EXPECT(strcmp(san("\xC0\xAF", 40), "??") == 0);                          /* overlong form */
    EXPECT(strcmp(san("\xF5\x80\x80\x80", 40), "????") == 0);                /* beyond Unicode */

    IT("a long name is cut to the cap, ending with three full stops");
    const char *longn = "Newcastle Container Terminal North Gate Loading Dock";
    EXPECT(strlen(san(longn, 40)) == 40);
    EXPECT(strcmp(buf + 37, "...") == 0);
    EXPECT(strcmp(san(longn, 40), "Newcastle Container Terminal North Gate...") != 0);
    EXPECT(strncmp(buf, "Newcastle Container Terminal North Gate", 37) == 0);
    EXPECT(strcmp(san("abcdefghij", 10), "abcdefghij") == 0);              /* exactly the cap: kept */
    EXPECT(strcmp(san("abcdefghijk", 10), "abcdefg...") == 0);
    EXPECT(strcmp(san("abcdef, hijk", 10), "abcdef...") == 0);             /* no ", ..." */
    EXPECT(strcmp(san("abcdef  hijk", 10), "abcdef...") == 0);             /* no "  ..." */
    EXPECT(strcmp(san("abcdefghij     ", 10), "abcdefghij") == 0);         /* only spaces past the cap */
    EXPECT(strcmp(san("\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9", 10), "???????...") == 0);

    IT("never writes past the buffer");
    char small[6];
    memset(small, 'Z', sizeof(small));
    ss_osd_sanitize("abcdefghijklmnop", small, sizeof(small), 40);
    EXPECT(strcmp(small, "ab...") == 0);
    ss_osd_sanitize("abc", small, sizeof(small), 40);
    EXPECT(strcmp(small, "abc") == 0);
}

static void test_time(void)
{
    char t[SS_OSD_TIME_BYTES];
    IT("site time from the stored offset rules, with seconds (Lucas's example)");
    ss_osd_format_time(1795995105, &TZ_SYDNEY, 0, t, sizeof(t));
    EXPECT(strcmp(t, "Mon 30 Nov 2026 10:31:45") == 0);

    IT("daylight saving ends in Sydney (Sun 5 Apr 2026, 3 am back to 2 am)");
    ss_osd_format_time(1775318399, &TZ_SYDNEY, 0, t, sizeof(t));
    EXPECT(strcmp(t, "Sun 05 Apr 2026 02:59:59") == 0);
    ss_osd_format_time(1775318400, &TZ_SYDNEY, 0, t, sizeof(t));
    EXPECT(strcmp(t, "Sun 05 Apr 2026 02:00:00") == 0);

    IT("daylight saving starts in Sydney (Sun 4 Oct 2026, 2 am forward to 3 am)");
    ss_osd_format_time(1791043199, &TZ_SYDNEY, 0, t, sizeof(t));
    EXPECT(strcmp(t, "Sun 04 Oct 2026 01:59:59") == 0);
    ss_osd_format_time(1791043200, &TZ_SYDNEY, 0, t, sizeof(t));
    EXPECT(strcmp(t, "Sun 04 Oct 2026 03:00:00") == 0);

    IT("half-hour zones and the northern hemisphere");
    ss_osd_format_time(1775314799, &TZ_LORD_HOWE, 0, t, sizeof(t));      /* Lord Howe goes back half an hour */
    EXPECT(strcmp(t, "Sun 05 Apr 2026 01:59:59") == 0);
    ss_osd_format_time(1775314800, &TZ_LORD_HOWE, 0, t, sizeof(t));
    EXPECT(strcmp(t, "Sun 05 Apr 2026 01:30:00") == 0);
    ss_osd_format_time(1795852931, &TZ_NEW_YORK, 0, t, sizeof(t));
    EXPECT(strcmp(t, "Sat 28 Nov 2026 03:02:11") == 0);

    IT("no schedule: the camera's own time zone (whole hours on the NE301)");
    ss_osd_format_time(1795852931, NULL, 0, t, sizeof(t));
    EXPECT(strcmp(t, "Sat 28 Nov 2026 08:02:11") == 0);
    ss_osd_format_time(1795852931, NULL, 10 * 60, t, sizeof(t));
    EXPECT(strcmp(t, "Sat 28 Nov 2026 18:02:11") == 0);
    ss_tz_t empty;
    memset(&empty, 0, sizeof(empty));
    ss_osd_format_time(1795852931, &empty, 8 * 60, t, sizeof(t));
    EXPECT(strcmp(t, "Sat 28 Nov 2026 16:02:11") == 0);

    IT("a clock that was never set prints Time not set, not a wrong date");
    ss_osd_format_time(0, &TZ_SYDNEY, 0, t, sizeof(t));
    EXPECT(strcmp(t, "Time not set") == 0);
    ss_osd_format_time(946684800, NULL, 600, t, sizeof(t));                 /* 2000: a reset RTC */
    EXPECT(strcmp(t, "Time not set") == 0);
    ss_osd_format_time(1704067199, NULL, 0, t, sizeof(t));
    EXPECT(strcmp(t, "Time not set") == 0);
    ss_osd_format_time(1704067200, NULL, 0, t, sizeof(t));
    EXPECT(strcmp(t, "Mon 01 Jan 2024 00:00:00") == 0);
}

static void test_compose(void)
{
    ss_osd_cfg_t c;
    ss_osd_text_t t;
    IT("defaults: on, logo and time, the device name standing in for the names");
    ss_osd_defaults(&c);
    EXPECT(c.enabled && c.show_logo && c.show_time && !c.site_name[0] && !c.camera_name[0]);
    EXPECT(c.size == SS_OSD_SIZE_SMALL && c.live_view);
    ss_osd_compose(&c, "NE301-278C51", "Mon 30 Nov 2026 10:31:45", &t);
    EXPECT(t.show_brand && strcmp(t.middle, "NE301-278C51") == 0 && strcmp(t.time, "Mon 30 Nov 2026 10:31:45") == 0);
    ss_osd_compose(NULL, "NE301", "x", &t);
    EXPECT(strcmp(t.middle, "NE301") == 0);

    IT("site and camera names");
    strcpy(c.site_name, "Test Yard");
    strcpy(c.camera_name, "Sim Camera");
    ss_osd_compose(&c, "NE301-278C51", "T", &t);
    EXPECT(strcmp(t.middle, "Test Yard, Sim Camera") == 0);
    c.camera_name[0] = '\0';
    ss_osd_compose(&c, "NE301-278C51", "T", &t);
    EXPECT(strcmp(t.middle, "Test Yard") == 0);
    strcpy(c.camera_name, "Gate");
    c.site_name[0] = '\0';
    ss_osd_compose(&c, "NE301-278C51", "T", &t);
    EXPECT(strcmp(t.middle, "Gate") == 0);

    IT("show_time and show_logo off");
    c.show_time = false;
    c.show_logo = false;
    ss_osd_compose(&c, "NE301", "T", &t);
    EXPECT(!t.show_brand && t.time[0] == '\0');

    IT("an odd device name is made drawable too");
    ss_osd_defaults(&c);
    ss_osd_compose(&c, "Cam\xC3\xA9ra", "T", &t);
    EXPECT(strcmp(t.middle, "Cam?ra") == 0);
}

static ss_osd_text_t text_sized(const char *middle, const char *time_text, bool brand, ss_osd_size_t size)
{
    ss_osd_text_t t;
    memset(&t, 0, sizeof(t));
    t.show_brand = brand;
    t.size = size;
    snprintf(t.middle, sizeof(t.middle), "%s", middle);
    snprintf(t.time, sizeof(t.time), "%s", time_text);
    return t;
}

static ss_osd_text_t text_of(const char *middle, const char *time_text, bool brand)
{
    return text_sized(middle, time_text, brand, SS_OSD_SIZE_SMALL);
}

static bool inside(int x, int w, int width)
{
    return x >= 0 && w >= 0 && x + w <= width;
}

/* nothing overlaps: logo < brand < middle < time, all on the photo */
static bool ordered(const ss_osd_layout_t *L, int width)
{
    int end = 0;
    if (L->logo_w) { if (!inside(L->logo_x, L->logo_w, width) || L->logo_x < end) return false; end = L->logo_x + L->logo_w; }
    if (L->brand_w) { if (!inside(L->brand_x, L->brand_w, width) || L->brand_x < end) return false; end = L->brand_x + L->brand_w; }
    if (L->middle_w) { if (!inside(L->middle_x, L->middle_w, width) || L->middle_x < end) return false; end = L->middle_x + L->middle_w; }
    if (L->time_w) { if (!inside(L->time_x, L->time_w, width) || L->time_x < end) return false; }
    return true;
}

static void test_layout(void)
{
    ss_osd_layout_t L;
    ss_osd_text_t t = text_of("Test Yard, Sim Camera", "Mon 30 Nov 2026 10:31:45", true);
    /* text height per size: small (default), medium, large (= 9002) */
    static const struct { int w, h, cell[3], bar[3]; } res[] = {
        { 1280, 720,  { 20, 27, 36 }, { 26, 35, 48 } },   /* every normal capture, live snapshot and the live stream */
        { 1920, 1080, { 30, 42, 54 }, { 40, 56, 72 } },   /* wake-up capture, fast capture resolution 1 */
        { 2688, 1520, { 42, 54, 72 }, { 56, 72, 96 } },   /* wake-up capture, fast capture resolution 2 */
        { 640, 480,   { 20, 20, 27 }, { 26, 26, 35 } },
        { 960, 540,   { 20, 20, 27 }, { 26, 26, 35 } },
    };
    for (size_t i = 0; i < sizeof(res) / sizeof(res[0]); i++) for (int z = 0; z < 3; z++) {
        IT("layout at every upload resolution and size: all parts in order, inside the band");
        t.size = (ss_osd_size_t)z;
        EXPECT(ss_osd_layout(res[i].w, res[i].h, &t, &L));
        EXPECT(L.cell == res[i].cell[z]);
        EXPECT(L.bar_h == res[i].bar[z]);
        EXPECT(L.bar_y + L.bar_h == res[i].h);
        if (res[i].h >= 720) EXPECT(L.bar_h * 100 <= res[i].h * (z == 0 ? 4 : z == 1 ? 6 : 8));   /* 3.6%, 5.2%, 6.7% at 720p */
        EXPECT(L.text_y >= L.bar_y && L.text_y + L.cell <= res[i].h);
        EXPECT(L.logo_y >= L.bar_y && L.logo_y + L.logo_h <= res[i].h);
        EXPECT(ordered(&L, res[i].w));
        if (res[i].w >= 1280) {
            EXPECT(L.logo_w > 0 && L.brand_w > 0 && L.time_w > 0);
            EXPECT(strcmp(L.middle, "Test Yard, Sim Camera") == 0);
            /* the band only behind the text: three pieces, apart, at the edges, covering
             * every part with a margin, and well under the full width */
            int margin = L.cell / 3, covered = 0;
            EXPECT(L.box_n == 3);
            EXPECT(L.box[0].x == 0 && L.box[2].x + L.box[2].w == res[i].w);
            for (int k = 0; k < L.box_n; k++) covered += L.box[k].w;
            for (int k = 1; k < L.box_n; k++) EXPECT(L.box[k].x > L.box[k - 1].x + L.box[k - 1].w);
            EXPECT(L.box[0].x + L.box[0].w >= L.brand_x + L.brand_w + margin && L.logo_x >= margin);
            EXPECT(L.box[1].x <= L.middle_x - margin && L.box[1].x + L.box[1].w >= L.middle_x + L.middle_w + margin);
            EXPECT(L.box[2].x <= L.time_x - margin);
            EXPECT(covered * 100 < res[i].w * (z == 0 ? 55 : z == 1 ? 75 : 95));   /* small: about half the width */
        }
    }
    t.size = SS_OSD_SIZE_SMALL;

    IT("a long middle fills the gap: the pieces join only if they would touch, never overlap");
    ss_osd_text_t lt0 = text_of("Newcastle Container Terminal North Gate, Loading Dock Camera 3 East", "Sun 05 Apr 2026 02:59:59", true);
    EXPECT(ss_osd_layout(1280, 720, &lt0, &L));
    for (int k = 1; k < L.box_n; k++) EXPECT(L.box[k].x > L.box[k - 1].x + L.box[k - 1].w);
    ss_osd_text_t only = text_of("", "Mon 30 Nov 2026 10:31:45", false);
    EXPECT(ss_osd_layout(1280, 720, &only, &L) && L.box_n == 1 && L.box[0].x + L.box[0].w == 1280);
    ss_osd_text_t none = text_of("", "", false);
    EXPECT(ss_osd_layout(1280, 720, &none, &L) && L.box_n == 0);

    IT("size names");
    ss_osd_size_t sz;
    EXPECT(ss_osd_size_parse("small", &sz) && sz == SS_OSD_SIZE_SMALL);
    EXPECT(ss_osd_size_parse("medium", &sz) && sz == SS_OSD_SIZE_MEDIUM);
    EXPECT(ss_osd_size_parse("large", &sz) && sz == SS_OSD_SIZE_LARGE);
    EXPECT(!ss_osd_size_parse("Large", &sz) && !ss_osd_size_parse("tiny", &sz) && !ss_osd_size_parse(NULL, &sz));
    EXPECT(strcmp(ss_osd_size_name(SS_OSD_SIZE_MEDIUM), "medium") == 0 && strcmp(ss_osd_size_name(SS_OSD_SIZE_DEFAULT), "small") == 0);

    IT("digits all have one width, so the time keeps its width as it ticks");
    for (int base = 20; base <= 42; base++) {
        if (base != 20 && base != 27 && base != 30 && base != 36 && base != 42) continue;
        int w0 = ss_osd_text_width("0", base, 1);
        for (char d = '1'; d <= '9'; d++) { char one[2] = { d, 0 }; EXPECT(ss_osd_text_width(one, base, 1) == w0); }
        EXPECT(ss_osd_text_width("Mon 30 Nov 2026 10:31:45", base, 1) == ss_osd_text_width("Mon 30 Nov 2026 18:08:08", base, 1));
    }

    IT("large is exactly 9002's size; drawn cells are used at their own size where they fit");
    int b, s;
    ss_osd_pick_size(720, SS_OSD_SIZE_LARGE, &b, &s);
    EXPECT(b == 36 && s == 1);
    ss_osd_pick_size(1080, SS_OSD_SIZE_LARGE, &b, &s);
    EXPECT(b == 27 && s == 2);
    ss_osd_pick_size(1520, SS_OSD_SIZE_LARGE, &b, &s);
    EXPECT(b == 36 && s == 2);
    ss_osd_pick_size(2160, SS_OSD_SIZE_LARGE, &b, &s);
    EXPECT(b * s == 108);
    ss_osd_pick_size(1080, SS_OSD_SIZE_MEDIUM, &b, &s);
    EXPECT(b == 42 && s == 1);               /* not 20 doubled */
    ss_osd_pick_size(720, SS_OSD_SIZE_SMALL, &b, &s);
    EXPECT(b == 20 && s == 1);
    IT("small is noticeably smaller: 2.5 to 3% of the height at every upload resolution");
    static const int hs[] = { 720, 1080, 1520 };
    for (int i = 0; i < 3; i++) {
        ss_osd_pick_size(hs[i], SS_OSD_SIZE_SMALL, &b, &s);
        EXPECT(b * s * 1000 >= hs[i] * 25 && b * s * 1000 <= hs[i] * 30);
    }

    IT("a long middle is cut to fit with three full stops, and never runs into the time (large)");
    ss_osd_text_t lt = text_sized("Newcastle Container Terminal North Gate, Loading Dock Camera 3 East",
                               "Sun 05 Apr 2026 02:59:59", true, SS_OSD_SIZE_LARGE);
    EXPECT(ss_osd_layout(1280, 720, &lt, &L));
    size_t n = strlen(L.middle);
    EXPECT(n > 10 && strcmp(L.middle + n - 3, "...") == 0);
    EXPECT(strncmp(L.middle, "Newcastle Container", 19) == 0);
    EXPECT(L.middle[n - 4] != ' ' && L.middle[n - 4] != ',');
    EXPECT(ordered(&L, 1280));
    EXPECT(L.middle_x + L.middle_w < L.time_x);
    EXPECT(ss_osd_layout(2688, 1520, &lt, &L) && ordered(&L, 2688));

    IT("a middle cut right after a comma drops the comma");
    ss_osd_text_t ct = text_sized("Gate, Gate, Gate, Gate, Gate, Gate, Gate, Gate, Gate, Gate", "Mon 30 Nov 2026 10:31:45", true, SS_OSD_SIZE_LARGE);
    EXPECT(ss_osd_layout(1280, 720, &ct, &L));
    n = strlen(L.middle);
    EXPECT(n > 3 && strcmp(L.middle + n - 3, "...") == 0 && L.middle[n - 4] != ',' && L.middle[n - 4] != ' ');

    IT("without the logo the middle has more room");
    ss_osd_layout_t with, without;
    ss_osd_text_t nb = lt;
    nb.show_brand = false;
    ss_osd_layout(1280, 720, &lt, &with);
    ss_osd_layout(1280, 720, &nb, &without);
    EXPECT(without.logo_w == 0 && without.brand_w == 0 && strlen(without.middle) > strlen(with.middle));

    IT("no time: the middle can use the right side too");
    ss_osd_text_t nt = text_of("Test Yard, Sim Camera", "", true);
    EXPECT(ss_osd_layout(1280, 720, &nt, &L) && L.time_w == 0 && L.middle_w > 0 && ordered(&L, 1280));

    IT("Time not set fits like a time");
    ss_osd_text_t ns = text_of("NE301-278C51", "Time not set", true);
    EXPECT(ss_osd_layout(1280, 720, &ns, &L) && L.time_w > 0 && strcmp(L.middle, "NE301-278C51") == 0);

    IT("narrow photos drop the middle, then the brand, and keep the time (large text)");
    t.size = SS_OSD_SIZE_LARGE;
    EXPECT(ss_osd_layout(900, 720, &t, &L) && ordered(&L, 900) && L.time_w > 0 && L.brand_w > 0);
    EXPECT(ss_osd_layout(640, 720, &t, &L) && ordered(&L, 640) && L.time_w > 0 && L.brand_w == 0 && L.logo_w == 0);
    EXPECT(ss_osd_layout(480, 720, &t, &L) && ordered(&L, 480) && L.time_w == 0);   /* too wide even alone */
    EXPECT(ss_osd_layout(200, 240, &t, &L) && ordered(&L, 200));
    for (int k = 0; k < L.box_n; k++) EXPECT(L.box[k].x >= 0 && L.box[k].x + L.box[k].w <= 200);

    t.size = SS_OSD_SIZE_SMALL;
    IT("too small for anything: nothing is drawn");
    EXPECT(!ss_osd_layout(63, 480, &t, &L));
    EXPECT(!ss_osd_layout(640, 47, &t, &L));
    EXPECT(!ss_osd_layout(640, 480, NULL, &L));
}

/* a frame filled with a pattern, so any stray write shows */
static uint16_t *frame(int w, int h, int stride)
{
    uint16_t *fb = malloc((size_t)stride * (size_t)h * 2 + 4);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < stride; x++) fb[(size_t)y * stride + x] = (uint16_t)(x * 31 + y * 7);
    return fb;
}

static void test_draw(void)
{
    ss_osd_text_t t = text_of("Test Yard, Sim Camera", "Mon 30 Nov 2026 10:31:45", true);
    ss_osd_layout_t L;

    IT("draws only the bar: every row above it and the padding past the width are untouched");
    int w = 1280, h = 720, stride = 1296;
    uint16_t *fb = frame(w, h, stride);
    uint16_t *ref = frame(w, h, stride);
    EXPECT(ss_osd_draw_rgb565(fb, w, h, stride, &t, &L));
    EXPECT(memcmp(fb, ref, (size_t)L.bar_y * stride * 2) == 0);
    bool pad_ok = true, bar_changed = true;
    for (int y = L.bar_y; y < h; y++) {
        for (int x = w; x < stride; x++) if (fb[(size_t)y * stride + x] != ref[(size_t)y * stride + x]) pad_ok = false;
        if (fb[(size_t)y * stride] == ref[(size_t)y * stride]) bar_changed = false;
    }
    EXPECT(pad_ok && bar_changed);

    IT("the band is a quarter of the picture plus three quarters of navy");
    uint16_t white = 0xFFFF, black = 0x0000;
    uint16_t *one = calloc((size_t)w * h, 2);
    ss_osd_text_t blank = text_of("", "1", false);   /* one piece of band, at the right edge */
    for (int i = 0; i < w * h; i++) one[i] = white;
    ss_osd_draw_rgb565(one, w, h, w, &blank, &L);
    EXPECT(one[(size_t)h * w - 1] == (uint16_t)((7u << 11 | 15u << 5 | 7u) + 0x08A5));
    EXPECT(one[(size_t)(h - 1) * w] == white);        /* outside the band: the picture as it was */
    for (int i = 0; i < w * h; i++) one[i] = black;
    ss_osd_draw_rgb565(one, w, h, w, &blank, &L);
    EXPECT(one[(size_t)h * w - 1] == 0x08A5);
    EXPECT(one[(size_t)(L.bar_y - 1) * w + w - 1] == 0);

    IT("text is white and the logo is red, both inside the bar");
    for (int i = 0; i < w * h; i++) one[i] = black;
    ss_osd_draw_rgb565(one, w, h, w, &t, &L);
    int whites = 0, reds = 0, outside = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint16_t p = one[(size_t)y * w + x];
            if (p == 0xFFFF) { whites++; if (y < L.bar_y) outside++; }
            if ((p >> 11) > 20 && ((p >> 5) & 63) < 20) { reds++; if (x >= L.logo_x + L.logo_w || y < L.logo_y) outside++; }
        }
    EXPECT(whites > 1000 && reds > 100 && outside == 0);

    IT("any stride and an odd start address are handled (no stray writes)");
    for (int st = 641; st <= 644; st++) {
        uint16_t *raw = frame(640, 480, st + 1);
        uint16_t *refr = frame(640, 480, st + 1);
        EXPECT(ss_osd_draw_rgb565(raw + 1, 640, 480, st, &t, &L));
        EXPECT(raw[0] == refr[0]);
        free(raw);
        free(refr);
    }

    IT("refuses a stride narrower than the width, and NULL");
    EXPECT(!ss_osd_draw_rgb565(fb, w, h, w - 1, &t, &L));
    EXPECT(!ss_osd_draw_rgb565(NULL, w, h, w, &t, &L));
    free(fb);
    free(ref);
    free(one);
}

/* a frame that looks like a photo: smooth gradients plus noise, different for each seed */
static void photo_like(uint16_t *fb, int w, int h, int stride, unsigned seed)
{
    uint32_t r = seed * 2654435761u + 1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < stride; x++) {
            r = r * 1664525u + 1013904223u;
            int R = ((x * 31) / (w ? w : 1) + (int)(r >> 29)) & 31;
            int G = ((y * 63) / (h ? h : 1) + (int)(r >> 26 & 7)) & 63;
            int B = ((x + y + (int)seed * 7) >> 4) & 31;
            fb[(size_t)y * stride + x] = (uint16_t)(R << 11 | G << 5 | B);
        }
}

static void test_strip(void)
{
    static const int res[][2] = { { 1280, 720 }, { 1920, 1080 }, { 2688, 1520 }, { 640, 480 } };
    static const char *mids[] = { "Test Yard, Sim Camera", "NE301-278C51",
                                  "Newcastle Container Terminal North Gate, Loading Dock Camera 3 East", "" };
    for (int ri = 0; ri < 4; ri++) for (int z = 0; z < 3; z++) for (int mi = 0; mi < 4; mi++) for (int brand = 0; brand < 2; brand++) {
        int w = res[ri][0], h = res[ri][1];
        IT("the cached strip on a frame is exactly a full redraw (every size, resolution, text)");
        ss_osd_text_t t = text_sized(mids[mi], mi == 3 ? "Time not set" : "Mon 30 Nov 2026 10:31:45", brand, (ss_osd_size_t)z);
        size_t need = ss_osd_strip_bytes(w, h, (ss_osd_size_t)z);
        uint8_t *map = malloc(need);
        ss_osd_strip_t st;
        ss_osd_strip_init(&st, map, need);
        EXPECT(ss_osd_strip_prepare(&st, w, h, &t));
        uint16_t *a = malloc((size_t)w * h * 2), *b = malloc((size_t)w * h * 2);
        for (unsigned seed = 1; seed <= 2; seed++) {     /* two different frames, one strip */
            photo_like(a, w, h, w, seed + (unsigned)ri * 10);
            memcpy(b, a, (size_t)w * h * 2);
            ss_osd_draw_rgb565(a, w, h, w, &t, NULL);
            ss_osd_strip_apply(&st, b, w);
            EXPECT(memcmp(a, b, (size_t)w * h * 2) == 0);
        }
        EXPECT(st.full_builds == 1 && st.time_builds == 0);
        free(a); free(b); free(map);
    }

    IT("time ticking: once a second only the time is redrawn, and the frame still matches a full redraw");
    int w = 1280, h = 720;
    size_t need = ss_osd_strip_bytes(w, h, SS_OSD_SIZE_SMALL);
    EXPECT(need == (size_t)26 * 1280);
    uint8_t *map = malloc(need);
    ss_osd_strip_t st;
    ss_osd_strip_init(&st, map, need);
    uint16_t *a = malloc((size_t)w * h * 2), *b = malloc((size_t)w * h * 2);
    int64_t t0 = 1795995105;   /* Mon 30 Nov 2026 10:31:45 in Sydney */
    bool all_match = true;
    for (int sec = 0; sec < 130; sec++) {               /* over two minute changes */
        char when[SS_OSD_TIME_BYTES];
        ss_osd_format_time(t0 + sec, &TZ_SYDNEY, 0, when, sizeof(when));
        ss_osd_text_t t = text_of("Test Yard, Sim Camera", when, true);
        for (int f = 0; f < 3; f++) {                    /* a few frames within the second */
            EXPECT(ss_osd_strip_prepare(&st, w, h, &t));
            photo_like(a, w, h, w, (unsigned)(sec * 3 + f));
            memcpy(b, a, (size_t)w * h * 2);
            ss_osd_draw_rgb565(a, w, h, w, &t, NULL);
            ss_osd_strip_apply(&st, b, w);
            if (memcmp(a, b, (size_t)w * h * 2) != 0) all_match = false;
        }
    }
    EXPECT(all_match);
    EXPECT(st.full_builds == 1);
    EXPECT(st.time_builds == 129);
    EXPECT(strcmp(st.time, "Mon 30 Nov 2026 10:33:54") == 0);

    IT("a settings change (size, names, logo) rebuilds the whole strip");
    ss_osd_text_t t2 = text_of("Other Site, Gate", "Mon 30 Nov 2026 10:33:54", true);
    EXPECT(ss_osd_strip_prepare(&st, w, h, &t2) && st.full_builds == 2);
    t2.show_brand = false;
    EXPECT(ss_osd_strip_prepare(&st, w, h, &t2) && st.full_builds == 3);
    t2.size = SS_OSD_SIZE_LARGE;
    EXPECT(!ss_osd_strip_prepare(&st, w, h, &t2) && !st.valid);   /* the map is too small for large */
    uint8_t *big = malloc(ss_osd_strip_bytes(w, h, SS_OSD_SIZE_LARGE));
    ss_osd_strip_init(&st, big, ss_osd_strip_bytes(w, h, SS_OSD_SIZE_LARGE));
    EXPECT(ss_osd_strip_prepare(&st, w, h, &t2) && st.valid && st.L.cell == 36);
    photo_like(a, w, h, w, 99);
    memcpy(b, a, (size_t)w * h * 2);
    ss_osd_draw_rgb565(a, w, h, w, &t2, NULL);
    ss_osd_strip_apply(&st, b, w);
    EXPECT(memcmp(a, b, (size_t)w * h * 2) == 0);

    IT("the strip only touches the band's pieces of the bottom rows");
    photo_like(a, w, h, w, 5);
    memcpy(b, a, (size_t)w * h * 2);
    ss_osd_strip_apply(&st, b, w);
    bool ok = memcmp(a, b, (size_t)st.L.bar_y * w * 2) == 0;
    for (int y = st.L.bar_y; y < h; y++)
        for (int x = 0; x < w; x++) {
            bool in = false;
            for (int k = 0; k < st.L.box_n; k++) if (x >= st.L.box[k].x && x < st.L.box[k].x + st.L.box[k].w) in = true;
            if (!in && a[(size_t)y * w + x] != b[(size_t)y * w + x]) ok = false;
        }
    EXPECT(ok);

    IT("an invalid strip, a NULL frame or a narrow stride draws nothing");
    ss_osd_strip_t empty;
    ss_osd_strip_init(&empty, NULL, 0);
    EXPECT(!ss_osd_strip_prepare(&empty, w, h, &t2));
    memcpy(b, a, (size_t)w * h * 2);
    ss_osd_strip_apply(&empty, b, w);
    ss_osd_strip_apply(&st, NULL, w);
    ss_osd_strip_apply(&st, b, w - 1);
    EXPECT(memcmp(a, b, (size_t)w * h * 2) == 0);
    EXPECT(ss_osd_strip_bytes(40, 40, SS_OSD_SIZE_SMALL) == 0);
    free(a); free(b); free(map); free(big);
}

static void test_marks(void)
{
    ss_osd_marks_t m;
    memset(&m, 0, sizeof(m));
    int fb1 = 0, fb2 = 0, slot, slot2;
    IT("no double drawing: the stream labels a frame first, then a photo of that frame does not");
    EXPECT(ss_osd_mark_claim(&m, &fb1, 100, &slot) == SS_OSD_MARK_YOURS);
    EXPECT(ss_osd_mark_claim(&m, &fb1, 100, &slot2) == SS_OSD_MARK_DRAWING && slot2 == slot);   /* still drawing: wait */
    ss_osd_mark_done(&m, slot);
    EXPECT(ss_osd_mark_claim(&m, &fb1, 100, &slot2) == SS_OSD_MARK_DONE);
    IT("a photo labels first, then the stream does not");
    EXPECT(ss_osd_mark_claim(&m, &fb2, 101, &slot) == SS_OSD_MARK_YOURS);
    ss_osd_mark_done(&m, slot);
    EXPECT(ss_osd_mark_claim(&m, &fb2, 101, &slot) == SS_OSD_MARK_DONE);
    IT("the same buffer refilled with a new frame is labelled again");
    EXPECT(ss_osd_mark_claim(&m, &fb1, 103, &slot) == SS_OSD_MARK_YOURS);
    ss_osd_mark_done(&m, slot);
    EXPECT(ss_osd_mark_claim(&m, &fb1, 100, &slot) == SS_OSD_MARK_YOURS);   /* the old entry was dropped */
    ss_osd_mark_done(&m, slot);
    IT("a stream of frames through three buffers: each frame labelled exactly once by two users");
    int bufs[3] = { 0, 0, 0 };
    int drawn = 0, skipped = 0;
    for (uint32_t id = 200; id < 260; id++) {
        int *fb = &bufs[id % 3];
        for (int user = 0; user < 2; user++) {
            int st = ss_osd_mark_claim(&m, fb, id, &slot);
            if (st == SS_OSD_MARK_YOURS) { drawn++; ss_osd_mark_done(&m, slot); } else skipped++;
        }
    }
    EXPECT(drawn == 60 && skipped == 60);
    IT("drawing twice really would show (so the check matters): the band darkens");
    int w = 640, h = 480;
    uint16_t *a = malloc((size_t)w * h * 2), *b = malloc((size_t)w * h * 2);
    photo_like(a, w, h, w, 3);
    memcpy(b, a, (size_t)w * h * 2);
    ss_osd_text_t t = text_of("Test Yard", "Mon 30 Nov 2026 10:31:45", true);
    ss_osd_draw_rgb565(a, w, h, w, &t, NULL);
    ss_osd_draw_rgb565(b, w, h, w, &t, NULL);
    ss_osd_draw_rgb565(b, w, h, w, &t, NULL);
    EXPECT(memcmp(a, b, (size_t)w * h * 2) != 0);
    free(a); free(b);
}

static void test_ai_pipe(void)
{
    IT("the AI's buffer (pipe 2, its own memory) is never touched, whatever is drawn on pipe 1");
    /* pipe 1 (1280x720 RGB565) and pipe 2 (256x256 RGB888) side by side in one block, as
     * the camera's buffer pool may place them */
    int w = 1280, h = 720;
    size_t p1 = (size_t)w * h * 2, p2 = 256u * 256u * 3u;
    uint8_t *mem = malloc(p1 + p2 + 64);
    uint16_t *pipe1 = (uint16_t *)(void *)mem;
    uint8_t *pipe2 = mem + p1;
    for (size_t i = 0; i < p2; i++) pipe2[i] = (uint8_t)(i * 7 + 3);
    uint8_t *ref = malloc(p2);
    memcpy(ref, pipe2, p2);
    for (int z = 0; z < 3; z++) {
        ss_osd_text_t t = text_sized("Test Yard, Sim Camera", "Mon 30 Nov 2026 10:31:45", true, (ss_osd_size_t)z);
        photo_like(pipe1, w, h, w, 7);
        ss_osd_draw_rgb565(pipe1, w, h, w, &t, NULL);
        size_t need = ss_osd_strip_bytes(w, h, (ss_osd_size_t)z);
        uint8_t *map = malloc(need);
        ss_osd_strip_t st;
        ss_osd_strip_init(&st, map, need);
        ss_osd_strip_prepare(&st, w, h, &t);
        ss_osd_strip_apply(&st, pipe1, w);
        free(map);
    }
    EXPECT(memcmp(pipe2, ref, p2) == 0);
    free(mem);
    free(ref);
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static void test_cost(void)
{
    ss_osd_text_t t = text_of("Newcastle Container Terminal, Gate 3", "Mon 30 Nov 2026 10:31:45", true);
    static const int res[][2] = { { 1280, 720 }, { 1920, 1080 }, { 2688, 1520 } };
    printf("  draw cost on this computer (one frame, best of 20):\n");
    for (int i = 0; i < 3; i++) {
        int w = res[i][0], h = res[i][1];
        uint16_t *fb = frame(w, h, w);
        double best = 1e9;
        ss_osd_layout_t L;
        for (int k = 0; k < 20; k++) {
            double t0 = now_ms();
            ss_osd_draw_rgb565(fb, w, h, w, &t, &L);
            double d = now_ms() - t0;
            if (d < best) best = d;
        }
        printf("    %4dx%-4d  bar %3d rows (%5.1f%% of the frame)  %.3f ms\n", w, h, L.bar_h,
               100.0 * L.bar_h / h, best);
        free(fb);
    }
    printf("  photo label, full redraw, per size (one frame, best of 20):\n");
    for (int i = 0; i < 3; i++) for (int z = 0; z < 3; z++) {
        int w = res[i][0], h = res[i][1];
        ss_osd_text_t tz = t;
        tz.size = (ss_osd_size_t)z;
        uint16_t *fb = frame(w, h, w);
        double best = 1e9;
        ss_osd_layout_t L;
        for (int k = 0; k < 20; k++) {
            double t0 = now_ms();
            ss_osd_draw_rgb565(fb, w, h, w, &tz, &L);
            double d = now_ms() - t0;
            if (d < best) best = d;
        }
        printf("    %4dx%-4d  %-6s  text %2d px, bar %2d rows  %.3f ms\n", w, h, ss_osd_size_name(tz.size), L.cell, L.bar_h, best);
        free(fb);
    }
    printf("  live stream 1280x720 at 30 frames a second, cached strip (mean of 3000 frames):\n");
    for (int z = 0; z < 3; z++) {
        int w = 1280, h = 720;
        ss_osd_text_t tz = t;
        tz.size = (ss_osd_size_t)z;
        size_t need = ss_osd_strip_bytes(w, h, tz.size);
        uint8_t *map = malloc(need);
        ss_osd_strip_t st;
        ss_osd_strip_init(&st, map, need);
        uint16_t *fb = frame(w, h, w);
        double tick = 0, apply = 0, full = 0;
        for (int f = 0; f < 3000; f++) {
            if (f % 30 == 0) {                       /* the time text changes once a second */
                snprintf(tz.time, sizeof(tz.time), "Mon 30 Nov 2026 10:%02d:%02d", 31 + f / 1800, (f / 30) % 60);
                double t0 = now_ms();
                ss_osd_strip_prepare(&st, w, h, &tz);
                tick += now_ms() - t0;
            }
            double t0 = now_ms();
            ss_osd_strip_apply(&st, fb, w);
            apply += now_ms() - t0;
        }
        for (int f = 0; f < 300; f++) {
            double t0 = now_ms();
            ss_osd_draw_rgb565(fb, w, h, w, &tz, NULL);
            full += now_ms() - t0;
        }
        printf("    %-6s  strip %5.1f KB  %.4f ms a frame (full redraw %.4f ms), time redraw %.4f ms once a second\n",
               ss_osd_size_name(tz.size), need / 1024.0, apply / 3000, full / 300, tick / 100);
        free(fb);
        free(map);
    }
}

static int parse_osd(const char *json, ss_command_t *c)
{
    char body[600];
    snprintf(body, sizeof(body), "{\"commands\":[%s]}", json);
    return ss_parse_reply(body, strlen(body), c, 1);
}

static void test_set_osd(void)
{
    ss_command_t c;
    IT("set_osd with everything");
    EXPECT(parse_osd("{\"id\":\"o-1\",\"type\":\"set_osd\",\"enabled\":true,\"site_name\":\"Test Yard\","
                     "\"camera_name\":\"Sim Camera\",\"show_logo\":true,\"show_time\":false}", &c) == 1);
    EXPECT(c.type == SS_CMD_SET_OSD && c.valid && c.u.osd.enabled && c.u.osd.show_logo && !c.u.osd.show_time);
    EXPECT(strcmp(c.u.osd.site_name, "Test Yard") == 0 && strcmp(c.u.osd.camera_name, "Sim Camera") == 0);

    IT("set_osd with nothing in it: on, with the defaults (enabled defaults to true)");
    EXPECT(parse_osd("{\"id\":\"o-2\",\"type\":\"set_osd\"}", &c) == 1);
    EXPECT(c.valid && c.u.osd.enabled && c.u.osd.show_logo && c.u.osd.show_time && !c.u.osd.site_name[0]);

    IT("turning it off");
    EXPECT(parse_osd("{\"id\":\"o-3\",\"type\":\"set_osd\",\"enabled\":false}", &c) == 1 && c.valid && !c.u.osd.enabled);

    IT("names are made drawable and capped, never refused for their content");
    EXPECT(parse_osd("{\"id\":\"o-4\",\"type\":\"set_osd\",\"site_name\":\"Caf\\u00e9 \\u2014 North\","
                     "\"camera_name\":\"  Gate 1  \"}", &c) == 1);
    EXPECT(c.valid && strcmp(c.u.osd.site_name, "Caf? ? North") == 0 && strcmp(c.u.osd.camera_name, "Gate 1") == 0);
    EXPECT(parse_osd("{\"id\":\"o-5\",\"type\":\"set_osd\",\"site_name\":\"0123456789012345678901234567890123456789XYZ\"}", &c) == 1);
    EXPECT(c.valid && strlen(c.u.osd.site_name) == SS_OSD_NAME_MAX && strcmp(c.u.osd.site_name + 37, "...") == 0);
    EXPECT(parse_osd("{\"id\":\"o-6\",\"type\":\"set_osd\",\"site_name\":null,\"camera_name\":\"\"}", &c) == 1 && c.valid);

    IT("refused: wrong types, and a name over 200 bytes");
    EXPECT(parse_osd("{\"id\":\"o-7\",\"type\":\"set_osd\",\"enabled\":\"yes\"}", &c) == 1 && !c.valid);
    EXPECT(strcmp(c.reason, "enabled must be true or false") == 0);
    EXPECT(parse_osd("{\"id\":\"o-8\",\"type\":\"set_osd\",\"show_logo\":1}", &c) == 1 && !c.valid);
    EXPECT(parse_osd("{\"id\":\"o-9\",\"type\":\"set_osd\",\"show_time\":null}", &c) == 1 && c.valid && c.u.osd.show_time);
    EXPECT(parse_osd("{\"id\":\"o-10\",\"type\":\"set_osd\",\"site_name\":5}", &c) == 1 && !c.valid);
    EXPECT(strcmp(c.reason, "site_name must be text") == 0);
    EXPECT(parse_osd("{\"id\":\"o-11\",\"type\":\"set_osd\",\"camera_name\":[\"a\"]}", &c) == 1 && !c.valid);
    char big[400];
    memset(big, 'a', 201);
    big[201] = '\0';
    char cmd[500];
    snprintf(cmd, sizeof(cmd), "{\"id\":\"o-12\",\"type\":\"set_osd\",\"site_name\":\"%s\"}", big);
    EXPECT(parse_osd(cmd, &c) == 1 && !c.valid);
    EXPECT(strcmp(c.reason, "site_name must be at most 200 bytes") == 0);

    IT("set_osd size and live_view (9003)");
    EXPECT(parse_osd("{\"id\":\"o-20\",\"type\":\"set_osd\",\"size\":\"large\",\"live_view\":false}", &c) == 1);
    EXPECT(c.valid && c.u.osd.size == SS_OSD_SIZE_LARGE && !c.u.osd.live_view);
    EXPECT(parse_osd("{\"id\":\"o-21\",\"type\":\"set_osd\",\"size\":\"medium\"}", &c) == 1 && c.valid && c.u.osd.size == SS_OSD_SIZE_MEDIUM);
    EXPECT(parse_osd("{\"id\":\"o-22\",\"type\":\"set_osd\",\"size\":\"huge\"}", &c) == 1 && !c.valid);
    EXPECT(strcmp(c.reason, "size must be small, medium or large") == 0);
    EXPECT(parse_osd("{\"id\":\"o-23\",\"type\":\"set_osd\",\"size\":2}", &c) == 1 && !c.valid);
    EXPECT(parse_osd("{\"id\":\"o-24\",\"type\":\"set_osd\",\"live_view\":\"no\"}", &c) == 1 && !c.valid);
    EXPECT(strcmp(c.reason, "live_view must be true or false") == 0);

    IT("size and live_view left out keep the camera's values; the other fields take their defaults");
    ss_osd_cfg_t prev;
    ss_osd_defaults(&prev);
    prev.size = SS_OSD_SIZE_LARGE;
    prev.live_view = false;
    prev.show_logo = false;
    cJSON *raw = cJSON_Parse("{\"site_name\":\"Yard\"}");
    ss_osd_cfg_t got;
    char why0[SS_REASON_LEN];
    EXPECT(ss_parse_osd(raw, &got, why0, sizeof(why0)));
    ss_osd_keep_unsent(raw, &prev, &got);
    EXPECT(got.size == SS_OSD_SIZE_LARGE && !got.live_view && got.show_logo && strcmp(got.site_name, "Yard") == 0);
    cJSON_Delete(raw);
    raw = cJSON_Parse("{\"size\":\"small\",\"live_view\":true}");
    EXPECT(ss_parse_osd(raw, &got, why0, sizeof(why0)));
    ss_osd_keep_unsent(raw, &prev, &got);
    EXPECT(got.size == SS_OSD_SIZE_SMALL && got.live_view);
    cJSON_Delete(raw);
    raw = cJSON_Parse("{\"size\":null,\"live_view\":null}");
    EXPECT(ss_parse_osd(raw, &got, why0, sizeof(why0)));
    ss_osd_keep_unsent(raw, &prev, &got);
    EXPECT(got.size == SS_OSD_SIZE_LARGE && !got.live_view);
    cJSON_Delete(raw);
    ss_osd_keep_unsent(NULL, &prev, &got);
    EXPECT(got.size == SS_OSD_SIZE_LARGE);

    IT("a 9002 saved copy (no size or live_view) reads back as small, on the live view");
    raw = cJSON_Parse("{\"enabled\":true,\"site_name\":\"Test Yard\"}");
    EXPECT(ss_parse_osd(raw, &got, why0, sizeof(why0)) && got.size == SS_OSD_SIZE_SMALL && got.live_view);
    cJSON_Delete(raw);

    IT("the saved copy reads back the same (it is re-read at start-up)");
    cJSON *o = cJSON_Parse("{\"enabled\":true,\"site_name\":\"Test Yard\",\"camera_name\":\"Sim Camera\",\"show_logo\":false}");
    ss_osd_cfg_t cfg;
    char why[SS_REASON_LEN];
    EXPECT(ss_parse_osd(o, &cfg, why, sizeof(why)) && cfg.enabled && !cfg.show_logo && cfg.show_time &&
           strcmp(cfg.camera_name, "Sim Camera") == 0);
    cJSON_Delete(o);
    EXPECT(!ss_parse_osd(NULL, &cfg, why, sizeof(why)));
}

static void test_power(void)
{
    const ss_power_t hw[3] = { SS_POWER_UNKNOWN, SS_POWER_BATTERY, SS_POWER_MAINS };
    IT("auto: the hardware decides, exactly as before");
    for (int i = 0; i < 3; i++) EXPECT(ss_power_effective(hw[i], SS_POWER_OVERRIDE_AUTO) == hw[i]);
    IT("mains and battery overrides win over whatever the hardware says");
    for (int i = 0; i < 3; i++) {
        EXPECT(ss_power_effective(hw[i], SS_POWER_OVERRIDE_MAINS) == SS_POWER_MAINS);
        EXPECT(ss_power_effective(hw[i], SS_POWER_OVERRIDE_BATTERY) == SS_POWER_BATTERY);
    }

    IT("the bench camera: no batteries, USB-C into the battery module (hardware says battery)");
    ss_power_t eff = ss_power_effective(SS_POWER_BATTERY, SS_POWER_OVERRIDE_AUTO);
    EXPECT(!ss_power_allows_detect(eff) && !ss_power_allows_live(eff) && !ss_power_counts_starts(eff));
    EXPECT(ss_power_checkin_interval_s(eff, 10, 1800) == 1800);
    EXPECT(ss_power_reports_battery(SS_POWER_BATTERY, SS_POWER_OVERRIDE_AUTO));
    eff = ss_power_effective(SS_POWER_BATTERY, SS_POWER_OVERRIDE_MAINS);
    EXPECT(ss_power_allows_detect(eff) && ss_power_allows_live(eff) && ss_power_counts_starts(eff));
    EXPECT(ss_power_checkin_interval_s(eff, 10, 1800) == 10);
    EXPECT(!ss_power_reports_battery(SS_POWER_BATTERY, SS_POWER_OVERRIDE_MAINS));   /* no meaningless reading */

    IT("a real mains camera forced to battery stops detect mode and live view");
    eff = ss_power_effective(SS_POWER_MAINS, SS_POWER_OVERRIDE_BATTERY);
    EXPECT(!ss_power_allows_detect(eff) && !ss_power_allows_live(eff) && !ss_power_counts_starts(eff));
    EXPECT(ss_power_checkin_interval_s(eff, 10, 1800) == 1800);
    EXPECT(!ss_power_reports_battery(SS_POWER_MAINS, SS_POWER_OVERRIDE_BATTERY));   /* the hardware has no reading */
    EXPECT(ss_power_reports_battery(SS_POWER_BATTERY, SS_POWER_OVERRIDE_BATTERY));

    IT("every gate, for every hardware reading and every override (solar from 9005)");
    const ss_power_override_t ov[4] = { SS_POWER_OVERRIDE_AUTO, SS_POWER_OVERRIDE_MAINS, SS_POWER_OVERRIDE_BATTERY,
                                        SS_POWER_OVERRIDE_SOLAR };
    for (int i = 0; i < 3; i++) for (int j = 0; j < 4; j++) {
        ss_power_t e = ss_power_effective(hw[i], ov[j]);
        bool solar = ov[j] == SS_POWER_OVERRIDE_SOLAR;
        bool mains = (ov[j] == SS_POWER_OVERRIDE_MAINS) || (ov[j] == SS_POWER_OVERRIDE_AUTO && hw[i] == SS_POWER_MAINS);
        EXPECT((e == SS_POWER_SOLAR) == solar);
        EXPECT(ss_power_allows_detect(e) == (mains || solar));
        EXPECT(ss_power_allows_live(e) == (mains || solar));
        EXPECT(ss_power_counts_starts(e) == (mains || solar));
        EXPECT(ss_power_checkin_interval_s(e, 15, 900) == (mains ? 15u : 900u));   /* solar: the battery interval */
        EXPECT(ss_power_reports_battery(hw[i], ov[j]) ==
               (solar || (hw[i] == SS_POWER_BATTERY && ov[j] != SS_POWER_OVERRIDE_MAINS)));
    }

    IT("names");
    ss_power_override_t o;
    EXPECT(ss_power_override_parse("mains", &o) && o == SS_POWER_OVERRIDE_MAINS);
    EXPECT(ss_power_override_parse("auto", &o) && o == SS_POWER_OVERRIDE_AUTO);
    EXPECT(ss_power_override_parse("battery", &o) && o == SS_POWER_OVERRIDE_BATTERY);
    EXPECT(!ss_power_override_parse("Mains", &o) && !ss_power_override_parse("", &o) && !ss_power_override_parse(NULL, &o));
    EXPECT(strcmp(ss_power_override_name(SS_POWER_OVERRIDE_BATTERY), "battery") == 0);
    EXPECT(ss_power_name(SS_POWER_UNKNOWN) == NULL && strcmp(ss_power_name(SS_POWER_MAINS), "mains") == 0);

    IT("set_power: allowlisted values only");
    ss_command_t c;
    EXPECT(parse_osd("{\"id\":\"p-1\",\"type\":\"set_power\",\"power\":\"mains\"}", &c) == 1);
    EXPECT(c.type == SS_CMD_SET_POWER && c.valid && c.u.power == SS_POWER_OVERRIDE_MAINS);
    EXPECT(parse_osd("{\"id\":\"p-2\",\"type\":\"set_power\",\"power\":\"auto\"}", &c) == 1 && c.valid && c.u.power == SS_POWER_OVERRIDE_AUTO);
    EXPECT(parse_osd("{\"id\":\"p-3\",\"type\":\"set_power\",\"power\":\"battery\"}", &c) == 1 && c.valid && c.u.power == SS_POWER_OVERRIDE_BATTERY);
    EXPECT(parse_osd("{\"id\":\"p-4\",\"type\":\"set_power\",\"power\":\"solar\"}", &c) == 1 && c.valid &&
           c.u.power == SS_POWER_OVERRIDE_SOLAR);   /* refused up to 9004, accepted from 9005 */
    EXPECT(parse_osd("{\"id\":\"p-7\",\"type\":\"set_power\",\"power\":\"Solar\"}", &c) == 1 && !c.valid);
    EXPECT(strcmp(c.reason, "power must be auto, mains, battery or solar") == 0);
    EXPECT(parse_osd("{\"id\":\"p-8\",\"type\":\"set_power\",\"power\":\"wind\"}", &c) == 1 && !c.valid);
    EXPECT(parse_osd("{\"id\":\"p-5\",\"type\":\"set_power\"}", &c) == 1 && !c.valid);
    EXPECT(parse_osd("{\"id\":\"p-6\",\"type\":\"set_power\",\"power\":1}", &c) == 1 && !c.valid);
}

/* 9005: the solar setting (Lucas, 2026-11-30) */
static void test_solar(void)
{
    IT("solar: names, and the hardware never gives solar on its own");
    ss_power_override_t o = SS_POWER_OVERRIDE_AUTO;
    EXPECT(ss_power_override_parse("solar", &o) && o == SS_POWER_OVERRIDE_SOLAR);
    EXPECT(strcmp(ss_power_override_name(SS_POWER_OVERRIDE_SOLAR), "solar") == 0);
    EXPECT(strcmp(ss_power_name(SS_POWER_SOLAR), "solar") == 0);
    EXPECT(!ss_power_override_parse("SOLAR", &o) && !ss_power_override_parse("solar ", &o));
    EXPECT(ss_power_effective(SS_POWER_SOLAR, SS_POWER_OVERRIDE_AUTO) == SS_POWER_UNKNOWN);
    EXPECT(ss_power_effective(SS_POWER_SOLAR, SS_POWER_OVERRIDE_MAINS) == SS_POWER_MAINS);

    IT("a solar camera by day (panel charging, hardware says mains) and at night (battery)");
    const ss_power_t day_night[3] = { SS_POWER_MAINS, SS_POWER_BATTERY, SS_POWER_UNKNOWN };
    for (int i = 0; i < 3; i++) {
        ss_power_t e = ss_power_effective(day_night[i], SS_POWER_OVERRIDE_SOLAR);
        EXPECT(e == SS_POWER_SOLAR);
        EXPECT(strcmp(ss_power_name(e), "solar") == 0);               /* health.power_source */
        EXPECT(ss_power_allows_detect(e));                            /* detect mode and clips: on at night */
        EXPECT(ss_power_allows_live(e));
        EXPECT(ss_power_counts_starts(e));
        EXPECT(ss_power_checkin_interval_s(e, 10, 1800) == 1800);     /* the battery interval */
        EXPECT(ss_power_checkin_interval_s(e, 10, 86400) == 86400);
        EXPECT(ss_power_reports_battery(day_night[i], SS_POWER_OVERRIDE_SOLAR));
    }
    IT("the same camera on auto loses detect mode at night (the reason for solar)");
    EXPECT(ss_power_allows_detect(ss_power_effective(SS_POWER_MAINS, SS_POWER_OVERRIDE_AUTO)));
    EXPECT(!ss_power_allows_detect(ss_power_effective(SS_POWER_BATTERY, SS_POWER_OVERRIDE_AUTO)));

    IT("the battery reading: believable levels only");
    EXPECT(ss_power_battery_reading(0, 3600) == 0);
    EXPECT(ss_power_battery_reading(55, 4920) == 55);
    EXPECT(ss_power_battery_reading(100, 6000) == 100);
    EXPECT(ss_power_battery_reading(255, 900) == -1);     /* the driver found no battery */
    EXPECT(ss_power_battery_reading(101, 6000) == -1);
    EXPECT(ss_power_battery_reading(0, 0) == -1);         /* before the driver's first measurement */
    EXPECT(ss_power_battery_reading(50, 2999) == -1 && ss_power_battery_reading(50, 6501) == -1);
    EXPECT(ss_power_battery_reading(50, 3000) == 50 && ss_power_battery_reading(50, 6500) == 50);

    IT("low battery: clips pause below 30%, resume at 40%, unchanged in between");
    EXPECT(SS_SOLAR_CLIPS_PAUSE_BELOW_PCT == 30 && SS_SOLAR_CLIPS_RESUME_AT_PCT == 40);
    const ss_power_override_t S = SS_POWER_OVERRIDE_SOLAR;
    EXPECT(!ss_power_clips_low_battery(false, S, 30));
    EXPECT(ss_power_clips_low_battery(false, S, 29));
    EXPECT(ss_power_clips_low_battery(false, S, 0));
    EXPECT(ss_power_clips_low_battery(true, S, 30));
    EXPECT(ss_power_clips_low_battery(true, S, 39));
    EXPECT(!ss_power_clips_low_battery(true, S, 40));
    EXPECT(!ss_power_clips_low_battery(true, S, 100));
    EXPECT(!ss_power_clips_low_battery(false, S, 35));
    for (int pct = 0; pct <= 100; pct++) {
        bool from_running = ss_power_clips_low_battery(false, S, pct);
        bool from_paused = ss_power_clips_low_battery(true, S, pct);
        EXPECT(from_running == (pct < 30));
        EXPECT(from_paused == (pct < 40));
    }

    IT("a night: the battery falls, clips pause once; the sun comes up, they resume once");
    const int night[] = { 62, 51, 44, 38, 31, 30, 29, 27, 31, 29, 33, 36, 39, 39, 40, 46, 39, 31, 30 };
    const bool want[] = { false, false, false, false, false, false, true, true, true, true, true, true, true, true,
                          false, false, false, false, false };
    bool paused = false;
    int changes = 0;
    for (size_t k = 0; k < sizeof(night) / sizeof(night[0]); k++) {
        bool next = ss_power_clips_low_battery(paused, S, night[k]);
        if (next != paused) changes++;
        paused = next;
        EXPECT(paused == want[k]);
    }
    EXPECT(changes == 2);   /* no flapping around either line */

    IT("an unreadable battery never pauses clips, and lifts a pause");
    EXPECT(!ss_power_clips_low_battery(false, S, -1));
    EXPECT(!ss_power_clips_low_battery(true, S, -1));
    EXPECT(!ss_power_clips_low_battery(true, S, ss_power_battery_reading(255, 0)));

    IT("only solar has the low battery pause");
    const ss_power_override_t others[3] = { SS_POWER_OVERRIDE_AUTO, SS_POWER_OVERRIDE_MAINS, SS_POWER_OVERRIDE_BATTERY };
    for (int j = 0; j < 3; j++) {
        EXPECT(!ss_power_clips_low_battery(false, others[j], 5));
        EXPECT(!ss_power_clips_low_battery(true, others[j], 5));   /* leaving solar lifts a pause */
    }

    IT("clips_state for the portal");
    EXPECT(strcmp(ss_power_clips_state(false, SS_POWER_SOLAR, false), "off") == 0);
    EXPECT(strcmp(ss_power_clips_state(false, SS_POWER_SOLAR, true), "off") == 0);
    EXPECT(strcmp(ss_power_clips_state(true, SS_POWER_SOLAR, false), "on") == 0);
    EXPECT(strcmp(ss_power_clips_state(true, SS_POWER_SOLAR, true), "paused_low_battery") == 0);
    EXPECT(strcmp(ss_power_clips_state(true, SS_POWER_MAINS, false), "on") == 0);
    EXPECT(strcmp(ss_power_clips_state(true, SS_POWER_BATTERY, false), "paused_on_battery") == 0);
    EXPECT(strcmp(ss_power_clips_state(true, SS_POWER_UNKNOWN, false), "paused_on_battery") == 0);
    EXPECT(strcmp(ss_power_clips_state(true, SS_POWER_BATTERY, true), "paused_on_battery") == 0);

    IT("kept like the other values: the state file's \"power\" object reads back");
    const char *saved[5] = { "{\"power\":\"solar\"}", "{\"power\":\"mains\"}", "{\"power\":\"battery\"}",
                             "{\"power\":\"auto\"}", "{\"power\":\"sun\"}" };
    const ss_power_override_t back[5] = { SS_POWER_OVERRIDE_SOLAR, SS_POWER_OVERRIDE_MAINS, SS_POWER_OVERRIDE_BATTERY,
                                          SS_POWER_OVERRIDE_AUTO, SS_POWER_OVERRIDE_AUTO };
    for (int k = 0; k < 5; k++) {
        cJSON *j = cJSON_Parse(saved[k]);
        char why[SS_REASON_LEN];
        ss_power_override_t r = SS_POWER_OVERRIDE_MAINS;
        bool ok = ss_parse_power(j, &r, why, sizeof(why));
        EXPECT(ok == (k < 4));
        EXPECT(r == back[k]);   /* an unknown value falls back to auto, as before */
        /* written as set_power_locked writes it, read back the same */
        cJSON *w = cJSON_CreateObject();
        cJSON_AddStringToObject(w, "power", ss_power_override_name(r));
        ss_power_override_t r2 = SS_POWER_OVERRIDE_MAINS;
        EXPECT(ss_parse_power(w, &r2, why, sizeof(why)) && r2 == r);
        cJSON_Delete(w);
        cJSON_Delete(j);
    }
    IT("the enum values saved before 9005 are unchanged");
    EXPECT(SS_POWER_OVERRIDE_AUTO == 0 && SS_POWER_OVERRIDE_MAINS == 1 && SS_POWER_OVERRIDE_BATTERY == 2 &&
           SS_POWER_OVERRIDE_SOLAR == 3);
    EXPECT(SS_POWER_UNKNOWN == 0 && SS_POWER_BATTERY == 1 && SS_POWER_MAINS == 2 && SS_POWER_SOLAR == 3);
}

int main(void)
{
    printf("== On-screen display (OSD), set_osd, and the power override (set_power) ==\n");
    test_sanitize();
    test_time();
    test_compose();
    test_layout();
    test_draw();
    test_strip();
    test_marks();
    test_ai_pipe();
    test_set_osd();
    test_power();
    test_solar();
    test_cost();
    if (failures) printf("%d of %d OSD and power checks FAILED\n", failures, checks);
    else printf("All %d OSD and power checks passed\n", checks);
    return failures ? 1 : 0;
}
