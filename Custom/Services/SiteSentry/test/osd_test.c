/*
 * SiteSentry fork: host-side tests for ss_osd.c (the on-screen display burned into photos)
 * and the set_osd command in ss_proto.c. Not part of the firmware.
 *
 * Covers: the text (names, the device name standing in, unsupported characters, length caps),
 * the time (site time from the stored offset rules across both daylight saving changes,
 * the camera's own zone, "Time not set"), the layout at every resolution the camera uploads
 * at, the drawing (only the bar is touched, the band colour, any stride), and the cost.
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

static ss_osd_text_t text_of(const char *middle, const char *time_text, bool brand)
{
    ss_osd_text_t t;
    memset(&t, 0, sizeof(t));
    t.show_brand = brand;
    snprintf(t.middle, sizeof(t.middle), "%s", middle);
    snprintf(t.time, sizeof(t.time), "%s", time_text);
    return t;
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
    static const struct { int w, h, cell; } res[] = {
        { 1280, 720, 36 },    /* every normal capture and live snapshot */
        { 1920, 1080, 54 },   /* wake-up capture, fast capture resolution 1 */
        { 2688, 1520, 72 },   /* wake-up capture, fast capture resolution 2 */
        { 640, 480, 27 },
        { 960, 540, 27 },
    };
    for (size_t i = 0; i < sizeof(res) / sizeof(res[0]); i++) {
        IT("layout at every upload resolution: about 5% of the height, all parts in order");
        EXPECT(ss_osd_layout(res[i].w, res[i].h, &t, &L));
        EXPECT(L.cell == res[i].cell);
        EXPECT(L.bar_y + L.bar_h == res[i].h);
        EXPECT(L.bar_h * 100 <= res[i].h * 8);                 /* the bar is under 8% of the height */
        EXPECT(L.text_y >= L.bar_y && L.text_y + L.cell <= res[i].h);
        EXPECT(L.logo_y >= L.bar_y && L.logo_y + L.logo_h <= res[i].h);
        EXPECT(ordered(&L, res[i].w));
        if (res[i].w >= 1280) {
            EXPECT(L.logo_w > 0 && L.brand_w > 0 && L.time_w > 0);
            EXPECT(strcmp(L.middle, "Test Yard, Sim Camera") == 0);
        }
    }

    IT("the text height grows with the photo, in whole-number steps of two drawn sizes");
    int b, s;
    ss_osd_pick_size(720, &b, &s);
    EXPECT(b == 36 && s == 1);
    ss_osd_pick_size(1080, &b, &s);
    EXPECT(b == 27 && s == 2);
    ss_osd_pick_size(1520, &b, &s);
    EXPECT(b == 36 && s == 2);
    ss_osd_pick_size(2160, &b, &s);
    EXPECT(b * s == 108);

    IT("a long middle is cut to fit with three full stops, and never runs into the time");
    ss_osd_text_t lt = text_of("Newcastle Container Terminal North Gate, Loading Dock Camera 3 East",
                               "Sun 05 Apr 2026 02:59:59", true);
    EXPECT(ss_osd_layout(1280, 720, &lt, &L));
    size_t n = strlen(L.middle);
    EXPECT(n > 10 && strcmp(L.middle + n - 3, "...") == 0);
    EXPECT(strncmp(L.middle, "Newcastle Container", 19) == 0);
    EXPECT(L.middle[n - 4] != ' ' && L.middle[n - 4] != ',');
    EXPECT(ordered(&L, 1280));
    EXPECT(L.middle_x + L.middle_w < L.time_x);
    EXPECT(ss_osd_layout(2688, 1520, &lt, &L) && ordered(&L, 2688));

    IT("a middle cut right after a comma drops the comma");
    ss_osd_text_t ct = text_of("Gate, Gate, Gate, Gate, Gate, Gate, Gate, Gate, Gate, Gate", "Mon 30 Nov 2026 10:31:45", true);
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

    IT("narrow photos drop the middle, then the brand, and keep the time");
    EXPECT(ss_osd_layout(640, 480, &t, &L) && ordered(&L, 640) && L.time_w > 0);
    EXPECT(ss_osd_layout(480, 360, &t, &L) && ordered(&L, 480) && L.time_w > 0 && L.brand_w == 0 && L.logo_w == 0);
    EXPECT(ss_osd_layout(320, 240, &t, &L) && ordered(&L, 320) && L.time_w == 0);   /* too wide even alone */
    EXPECT(ss_osd_layout(200, 240, &t, &L) && ordered(&L, 200));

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
    ss_osd_text_t blank = text_of("", "", false);
    for (int i = 0; i < w * h; i++) one[i] = white;
    ss_osd_draw_rgb565(one, w, h, w, &blank, &L);
    EXPECT(one[(size_t)(h - 1) * w] == (uint16_t)((7u << 11 | 15u << 5 | 7u) + 0x08A5));
    for (int i = 0; i < w * h; i++) one[i] = black;
    ss_osd_draw_rgb565(one, w, h, w, &blank, &L);
    EXPECT(one[(size_t)(h - 1) * w] == 0x08A5);
    EXPECT(one[(size_t)(L.bar_y - 1) * w] == 0);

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

    IT("every gate, for every hardware reading and every override");
    const ss_power_override_t ov[3] = { SS_POWER_OVERRIDE_AUTO, SS_POWER_OVERRIDE_MAINS, SS_POWER_OVERRIDE_BATTERY };
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) {
        ss_power_t e = ss_power_effective(hw[i], ov[j]);
        bool mains = (ov[j] == SS_POWER_OVERRIDE_MAINS) || (ov[j] == SS_POWER_OVERRIDE_AUTO && hw[i] == SS_POWER_MAINS);
        EXPECT(ss_power_allows_detect(e) == mains);
        EXPECT(ss_power_allows_live(e) == mains);
        EXPECT(ss_power_counts_starts(e) == mains);
        EXPECT(ss_power_checkin_interval_s(e, 15, 900) == (mains ? 15u : 900u));
        EXPECT(ss_power_reports_battery(hw[i], ov[j]) == (hw[i] == SS_POWER_BATTERY && ov[j] != SS_POWER_OVERRIDE_MAINS));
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
    EXPECT(parse_osd("{\"id\":\"p-4\",\"type\":\"set_power\",\"power\":\"solar\"}", &c) == 1 && !c.valid);
    EXPECT(strcmp(c.reason, "power must be auto, mains or battery") == 0);
    EXPECT(parse_osd("{\"id\":\"p-5\",\"type\":\"set_power\"}", &c) == 1 && !c.valid);
    EXPECT(parse_osd("{\"id\":\"p-6\",\"type\":\"set_power\",\"power\":1}", &c) == 1 && !c.valid);
}

int main(void)
{
    printf("== On-screen display (OSD), set_osd, and the power override (set_power) ==\n");
    test_sanitize();
    test_time();
    test_compose();
    test_layout();
    test_draw();
    test_set_osd();
    test_power();
    test_cost();
    if (failures) printf("%d of %d OSD and power checks FAILED\n", failures, checks);
    else printf("All %d OSD and power checks passed\n", checks);
    return failures ? 1 : 0;
}
