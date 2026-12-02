/**
 * @file ss_osd.c
 * @brief SiteSentry fork: the OSD bar burned into every photo. Pure (no RTOS, no hardware).
 *        See ss_osd.h and docs/SITESENTRY.md "On-screen display".
 *
 * Cost: the band is one pass over its pieces of the bottom rows, two pixels per 32-bit word with
 * shifts and masks only; the text and logo touch only their own pixels. The live stream uses
 * the cached strip (no font decoding per frame). Measured on the build computer by
 * test/osd_test.c; see docs/SITESENTRY.md for the camera.
 */
#include "ss_osd.h"
#include "ss_osd_assets.h"
#include <string.h>
#include <stdio.h>

/* ---------- settings and text ---------- */

void ss_osd_defaults(ss_osd_cfg_t *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->enabled = true;
    cfg->show_logo = true;
    cfg->show_time = true;
    cfg->size = SS_OSD_SIZE_DEFAULT;
    cfg->live_view = true;
}

const char *ss_osd_size_name(ss_osd_size_t s)
{
    return s == SS_OSD_SIZE_LARGE ? "large" : s == SS_OSD_SIZE_MEDIUM ? "medium" : "small";
}

bool ss_osd_size_parse(const char *s, ss_osd_size_t *out)
{
    if (!s || !out) return false;
    if (strcmp(s, "small") == 0) *out = SS_OSD_SIZE_SMALL;
    else if (strcmp(s, "medium") == 0) *out = SS_OSD_SIZE_MEDIUM;
    else if (strcmp(s, "large") == 0) *out = SS_OSD_SIZE_LARGE;
    else return false;
    return true;
}

/* one UTF-8 character at s (s[0] != 0): its drawable form, and how many bytes it used */
static char next_char(const unsigned char *s, size_t *used)
{
    unsigned char b = s[0];
    *used = 1;
    if (b < 0x80) return (b >= 32 && b <= 126) ? (char)b : '?';
    int more = (b >= 0xC2 && b <= 0xDF) ? 1 : (b >= 0xE0 && b <= 0xEF) ? 2 : (b >= 0xF0 && b <= 0xF4) ? 3 : -1;
    if (more < 0) return '?';                       /* a stray continuation or a bad lead byte */
    for (int i = 1; i <= more; i++) {
        if (s[i] < 0x80 || s[i] > 0xBF) return '?';  /* broken: only the lead byte is used up */
    }
    *used = (size_t)more + 1;
    return '?';                                     /* a whole character the font cannot draw */
}

static void trim_end(char *s, size_t *n, const char *drop)
{
    while (*n > 0 && strchr(drop, s[*n - 1])) s[--(*n)] = '\0';
}

size_t ss_osd_sanitize(const char *utf8, char *out, size_t out_size, size_t max_chars)
{
    if (!out || out_size == 0) return 0;
    out[0] = '\0';
    if (!utf8) return 0;
    if (max_chars > out_size - 1) max_chars = out_size - 1;
    const unsigned char *s = (const unsigned char *)utf8;
    size_t n = 0;
    bool started = false, more = false;
    while (*s) {
        size_t used;
        char c = next_char(s, &used);
        s += used;
        if (!started && c == ' ') continue;          /* leading spaces */
        started = true;
        if (n < max_chars) out[n++] = c;
        else if (c != ' ') { more = true; break; }   /* only spaces past the end still fit */
    }
    out[n] = '\0';
    if (more && max_chars >= 4) {
        n = max_chars - 3;
        out[n] = '\0';
        trim_end(out, &n, " ,");
        memcpy(out + n, "...", 4);
        n += 3;
        return n;
    }
    trim_end(out, &n, " ");
    return n;
}

static const char *const k_days[7] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
static const char *const k_months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

/* the camera's clock is trusted from 2024-01-01 on (as for the arming rule) */
#define SS_OSD_CLOCK_VALID_FROM 1704067200LL

void ss_osd_format_time_at(int64_t utc_s, int offset_min, char *out, size_t n)
{
    if (!out || n == 0) return;
    if (utc_s < SS_OSD_CLOCK_VALID_FROM) {
        snprintf(out, n, "%s", SS_OSD_TIME_NOT_SET);
        return;
    }
    static const ss_tz_t k_utc;   /* no rules: offset 0; the site's offset is added first */
    ss_local_t p;
    ss_local_parts(&k_utc, (utc_s + (int64_t)offset_min * 60) * 1000, &p);
    if (p.weekday < 0 || p.weekday > 6 || p.month < 1 || p.month > 12) {
        snprintf(out, n, "%s", SS_OSD_TIME_NOT_SET);
        return;
    }
    snprintf(out, n, "%s %02d %s %04d %02d:%02d:%02d", k_days[p.weekday], p.day, k_months[p.month - 1],
             p.year, p.hour, p.minute, p.second);
}

void ss_osd_format_time(int64_t utc_s, const ss_tz_t *tz, int fallback_min, char *out, size_t n)
{
    int off = (tz && tz->count > 0) ? ss_offset_min(tz, utc_s * 1000) : fallback_min;
    ss_osd_format_time_at(utc_s, off, out, n);
}

void ss_osd_compose(const ss_osd_cfg_t *cfg, const char *device_name, const char *time_text,
                    ss_osd_text_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    ss_osd_cfg_t d;
    if (!cfg) { ss_osd_defaults(&d); cfg = &d; }
    out->show_brand = cfg->show_logo;
    out->size = cfg->size;
    const char *site = cfg->site_name, *cam = cfg->camera_name;
    const int m = SS_OSD_NAME_MAX;   /* the names are already drawable; this only bounds them */
    if (site[0] && cam[0]) snprintf(out->middle, sizeof(out->middle), "%.*s, %.*s", m, site, m, cam);
    else if (site[0] || cam[0]) snprintf(out->middle, sizeof(out->middle), "%.*s", m, site[0] ? site : cam);
    else ss_osd_sanitize(device_name, out->middle, sizeof(out->middle), SS_OSD_NAME_MAX);
    if (cfg->show_time && time_text) snprintf(out->time, sizeof(out->time), "%s", time_text);
}

/* ---------- fonts ---------- */

typedef struct {
    int cell;
    const uint8_t *w;
    const uint16_t *off;
    const uint8_t *bits;
    int logo_w, logo_h;
    const uint8_t *logo;
} font_t;

#define FONT(n) { n, ss_osd_glyph_w_##n, ss_osd_glyph_off_##n, ss_osd_glyph_bits_##n, \
                  SS_OSD_LOGO_W_##n, SS_OSD_LOGO_H_##n, ss_osd_logo_##n }
static const font_t k_fonts[] = { FONT(20), FONT(27), FONT(30), FONT(36), FONT(42) };
#define FONT_COUNT ((int)(sizeof(k_fonts) / sizeof(k_fonts[0])))

static const font_t *font_of(int base)
{
    for (int i = 0; i < FONT_COUNT; i++) if (k_fonts[i].cell == base) return &k_fonts[i];
    return &k_fonts[0];
}

static int glyph_index(char c)
{
    unsigned char u = (unsigned char)c;
    return (u >= 32 && u <= 126) ? u - 32 : '?' - 32;
}

void ss_osd_pick_size(int height, ss_osd_size_t size, int *base, int *scale)
{
    /* DECISION (9003, Lucas: "make the OSD smaller"): the text is a share of the photo's
     * height, so it reads the same at every resolution. Small (the default) 2.75%: 20 px at
     * 720p, 30 at 1080p, 42 at 1520p. Medium 3.75%: 27, 42, 54. Large 5%, as in 9002: 36, 54,
     * 72. The nearest drawn cell times a whole number, a cell drawn at its own size counting
     * 2 px nearer than a scaled one (scaling doubles pixels, so it looks blocky); a tie goes
     * to the smaller. Worked in hundredths of a pixel. */
    int pct100 = size == SS_OSD_SIZE_LARGE ? 500 : size == SS_OSD_SIZE_MEDIUM ? 375 : 275;
    int target = height * pct100 / 100;   /* hundredths of a pixel */
    int best_b = 20, best_s = 1, best_c = 0, best_d = 1 << 30;
    for (int s = 1; s <= 3; s++) {
        for (int i = 0; i < FONT_COUNT; i++) {
            int c = k_fonts[i].cell * s;
            int d = c * 100 > target ? c * 100 - target : target - c * 100;
            if (s > 1) d += 200;
            if (d < best_d || (d == best_d && c < best_c)) {
                best_d = d; best_b = k_fonts[i].cell; best_s = s; best_c = c;
            }
        }
    }
    if (base) *base = best_b;
    if (scale) *scale = best_s;
}

int ss_osd_text_width(const char *text, int base, int scale)
{
    if (!text) return 0;
    const font_t *f = font_of(base);
    int w = 0;
    for (const char *p = text; *p; p++) w += f->w[glyph_index(*p)];
    return w * scale;
}

/* ---------- layout ---------- */

/* the longest start of text that fits avail pixels with "..." after it (trailing spaces and
 * commas dropped first); "" when not even "..." fits */
static void fit_with_ellipsis(const char *text, int base, int scale, int avail, char *out, size_t n)
{
    size_t len = strlen(text);
    if (len >= n) len = n - 1;
    int dots = ss_osd_text_width("...", base, scale);
    out[0] = '\0';
    if (dots > avail) return;
    const font_t *f = font_of(base);
    int w = 0;
    size_t keep = 0;
    for (size_t i = 0; i < len; i++) {
        int gw = f->w[glyph_index(text[i])] * scale;
        if (w + gw + dots > avail) break;
        w += gw;
        keep = i + 1;
    }
    memcpy(out, text, keep);
    out[keep] = '\0';
    trim_end(out, &keep, " ,");
    memcpy(out + keep, "...", 4);
}

bool ss_osd_layout(int width, int height, const ss_osd_text_t *text, ss_osd_layout_t *L)
{
    if (!L) return false;
    memset(L, 0, sizeof(*L));
    if (!text || width < 64 || height < 48) return false;
    ss_osd_pick_size(height, text->size, &L->base, &L->scale);
    const font_t *f = font_of(L->base);
    L->cell = L->base * L->scale;
    int pad = L->cell / 6;
    if (pad < 2) pad = 2;
    L->bar_h = L->cell + 2 * pad;
    if (L->bar_h > height / 3) return false;
    L->bar_y = height - L->bar_h;
    L->text_y = L->bar_y + pad;
    int margin = L->cell / 3;
    /* a cell between the parts, so the band's pieces (margin either side) stay apart */
    int gap = L->cell;

    /* right: the time */
    int time_w = text->time[0] ? ss_osd_text_width(text->time, L->base, L->scale) : 0;
    /* left: the logo and SiteSentry */
    int logo_w = 0, logo_h = 0, brand_w = 0, logo_gap = 0;
    if (text->show_brand) {
        logo_w = f->logo_w * L->scale;
        logo_h = f->logo_h * L->scale;
        logo_gap = L->cell / 4;
        brand_w = ss_osd_text_width(SS_OSD_BRAND, L->base, L->scale);
    }
    int left_w = text->show_brand ? logo_w + logo_gap + brand_w : 0;

    /* DECISION: when the photo is too narrow, drop the brand before the time */
    if (left_w && margin + left_w + gap + time_w + margin > width) left_w = 0;
    if (time_w && margin + time_w + margin > width) time_w = 0;

    int x = margin;
    if (left_w) {
        L->logo_x = x;
        L->logo_w = logo_w;
        L->logo_h = logo_h;
        L->logo_y = L->bar_y + (L->bar_h - logo_h) / 2;
        L->brand_x = x + logo_w + logo_gap;
        L->brand_w = brand_w;
        x += left_w + gap;
    }
    int right = width - margin;
    if (time_w) {
        L->time_w = time_w;
        L->time_x = right - time_w;
        right = L->time_x - gap;
    }

    /* middle: centred in the space left, cut with "..." when it does not fit */
    int avail = right - x;
    if (text->middle[0] && avail > 0) {
        int mw = ss_osd_text_width(text->middle, L->base, L->scale);
        if (mw <= avail) snprintf(L->middle, sizeof(L->middle), "%s", text->middle);
        else fit_with_ellipsis(text->middle, L->base, L->scale, avail, L->middle, sizeof(L->middle));
        if (L->middle[0]) {
            L->middle_w = ss_osd_text_width(L->middle, L->base, L->scale);
            L->middle_x = x + (avail - L->middle_w) / 2;
        }
    }

    /* DECISION (9003): the band only behind the text, not the full width, so less of the
     * picture is covered. The left piece runs from the left edge and the right piece to the
     * right edge; a margin of band either side of the text keeps it readable on any picture. */
    ss_osd_box_t want[SS_OSD_BOX_MAX];
    int n = 0;
    if (L->logo_w) want[n++] = (ss_osd_box_t){ 0, L->brand_x + L->brand_w + margin };
    if (L->middle_w) want[n++] = (ss_osd_box_t){ L->middle_x - margin, L->middle_w + 2 * margin };
    if (L->time_w) want[n++] = (ss_osd_box_t){ L->time_x - margin, width - (L->time_x - margin) };
    for (int i = 0; i < n; i++) {
        int x0 = want[i].x < 0 ? 0 : want[i].x;
        int x1 = want[i].x + want[i].w > width ? width : want[i].x + want[i].w;
        if (x1 <= x0) continue;
        if (L->box_n && x0 <= L->box[L->box_n - 1].x + L->box[L->box_n - 1].w) {
            ss_osd_box_t *b = &L->box[L->box_n - 1];   /* touching: one piece */
            if (x1 > b->x + b->w) b->w = x1 - b->x;
        } else {
            L->box[L->box_n++] = (ss_osd_box_t){ x0, x1 - x0 };
        }
    }
    return true;
}

/* ---------- drawing (RGB565) ---------- */

/* the band: a quarter of the picture plus three quarters of navy #0F1F3D. In RGB565 navy is
 * (1, 7, 7); three quarters of it, rounded, is (1, 5, 5). A quarter of any pixel is at most
 * (7, 15, 7), so the sum never carries into the next colour. */
#define BAND_MASK16   0x39E7u
#define BAND_NAVY16   ((1u << 11) | (5u << 5) | 5u)

static void draw_band(uint16_t *fb, int x0, int width, int stride, int y0, int y1)
{
    const uint32_t mask32 = (BAND_MASK16 << 16) | BAND_MASK16;
    const uint32_t navy32 = (BAND_NAVY16 << 16) | BAND_NAVY16;
    for (int y = y0; y < y1; y++) {
        uint16_t *p = fb + (size_t)y * (size_t)stride + x0;
        int x = 0;
        if (((uintptr_t)p & 3u) && width > 0) { p[0] = (uint16_t)(((p[0] >> 2) & BAND_MASK16) + BAND_NAVY16); x = 1; }
        uint32_t *q = (uint32_t *)(void *)(p + x);
        int pairs = (width - x) / 2;
        for (int i = 0; i < pairs; i++) q[i] = ((q[i] >> 2) & mask32) + navy32;
        x += pairs * 2;
        if (x < width) p[x] = (uint16_t)(((p[x] >> 2) & BAND_MASK16) + BAND_NAVY16);
    }
}

/* mix colour c into pixel p by a/den */
static inline uint16_t mix565(uint16_t p, uint16_t c, int a, int den)
{
    int pr = p >> 11, pg = (p >> 5) & 63, pb = p & 31;
    int cr = c >> 11, cg = (c >> 5) & 63, cb = c & 31;
    pr += (cr - pr) * a / den;
    pg += (cg - pg) * a / den;
    pb += (cb - pb) * a / den;
    return (uint16_t)((pr << 11) | (pg << 5) | pb);
}

static void fill_block(uint16_t *fb, int width, int height, int stride, int x, int y, int s,
                       uint16_t color, int a, int den)
{
    for (int dy = 0; dy < s; dy++) {
        int yy = y + dy;
        if (yy < 0 || yy >= height) continue;
        uint16_t *row = fb + (size_t)yy * (size_t)stride;
        for (int dx = 0; dx < s; dx++) {
            int xx = x + dx;
            if (xx < 0 || xx >= width) continue;
            row[xx] = (a >= den) ? color : mix565(row[xx], color, a, den);
        }
    }
}

#define WHITE565 0xFFFFu
/* brand red #E8192C (DESIGN.md tokens) in RGB565 */
#define RED565   (uint16_t)(((0xE8 >> 3) << 11) | ((0x19 >> 2) << 5) | (0x2C >> 3))

static int draw_text(uint16_t *fb, int width, int height, int stride, int x, int y,
                     const char *text, int base, int s)
{
    const font_t *f = font_of(base);
    for (const char *p = text; *p; p++) {
        int g = glyph_index(*p);
        int gw = f->w[g];
        int rowbytes = (gw + 3) / 4;
        const uint8_t *bits = f->bits + f->off[g];
        for (int r = 0; r < f->cell; r++) {
            const uint8_t *row = bits + r * rowbytes;
            for (int c = 0; c < gw; c++) {
                int a = (row[c >> 2] >> (6 - 2 * (c & 3))) & 3;
                if (a) fill_block(fb, width, height, stride, x + c * s, y + r * s, s, WHITE565, a, 3);
            }
        }
        x += gw * s;
    }
    return x;
}

static void draw_logo(uint16_t *fb, int width, int height, int stride, int x, int y, int base, int s)
{
    const font_t *f = font_of(base);
    int rowbytes = (f->logo_w + 1) / 2;
    for (int r = 0; r < f->logo_h; r++) {
        const uint8_t *row = f->logo + r * rowbytes;
        for (int c = 0; c < f->logo_w; c++) {
            int a = (c & 1) ? (row[c >> 1] & 15) : (row[c >> 1] >> 4);
            if (a) fill_block(fb, width, height, stride, x + c * s, y + r * s, s, RED565, a, 15);
        }
    }
}

bool ss_osd_draw_rgb565(uint16_t *fb, int width, int height, int stride, const ss_osd_text_t *text,
                        ss_osd_layout_t *layout)
{
    ss_osd_layout_t local;
    ss_osd_layout_t *L = layout ? layout : &local;
    if (!fb || stride < width || !ss_osd_layout(width, height, text, L)) return false;
    for (int i = 0; i < L->box_n; i++) draw_band(fb, L->box[i].x, L->box[i].w, stride, L->bar_y, height);
    if (L->logo_w) draw_logo(fb, width, height, stride, L->logo_x, L->logo_y, L->base, L->scale);
    if (L->brand_w) draw_text(fb, width, height, stride, L->brand_x, L->text_y, SS_OSD_BRAND, L->base, L->scale);
    if (L->middle_w) draw_text(fb, width, height, stride, L->middle_x, L->text_y, L->middle, L->base, L->scale);
    if (L->time_w) draw_text(fb, width, height, stride, L->time_x, L->text_y, text->time, L->base, L->scale);
    return true;
}

/* ---------- the cached strip (live video stream, 9003) ---------- */

/* map byte: 0 no ink; 1 to 3 white at a/3; 16 + (1 to 15) brand red at a/15 */
#define INK_RED 16

size_t ss_osd_strip_bytes(int width, int height, ss_osd_size_t size)
{
    ss_osd_text_t t;
    memset(&t, 0, sizeof(t));
    t.size = size;
    ss_osd_layout_t L;
    if (!ss_osd_layout(width, height, &t, &L)) return 0;
    return (size_t)L.bar_h * (size_t)width;
}

void ss_osd_strip_init(ss_osd_strip_t *s, uint8_t *map, size_t map_size)
{
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->map = map;
    s->map_size = map_size;
}

/* the same blocks fill_block() covers, as ink in the map (rows relative to the bar) */
static void ink_block(ss_osd_strip_t *s, int x, int y, int sc, uint8_t v)
{
    const ss_osd_layout_t *L = &s->L;
    for (int dy = 0; dy < sc; dy++) {
        int yy = y + dy;
        if (yy < L->bar_y || yy >= s->height) continue;
        uint8_t *row = s->map + (size_t)(yy - L->bar_y) * (size_t)s->width;
        for (int dx = 0; dx < sc; dx++) {
            int xx = x + dx;
            if (xx < 0 || xx >= s->width) continue;
            row[xx] = v;
        }
    }
}

static void ink_text(ss_osd_strip_t *s, int x, int y, const char *text)
{
    const ss_osd_layout_t *L = &s->L;
    const font_t *f = font_of(L->base);
    int sc = L->scale;
    for (const char *p = text; *p; p++) {
        int g = glyph_index(*p);
        int gw = f->w[g];
        int rowbytes = (gw + 3) / 4;
        const uint8_t *bits = f->bits + f->off[g];
        for (int r = 0; r < f->cell; r++) {
            const uint8_t *row = bits + r * rowbytes;
            for (int c = 0; c < gw; c++) {
                int a = (row[c >> 2] >> (6 - 2 * (c & 3))) & 3;
                if (a) ink_block(s, x + c * sc, y + r * sc, sc, (uint8_t)a);
            }
        }
        x += gw * sc;
    }
}

static void ink_logo(ss_osd_strip_t *s)
{
    const ss_osd_layout_t *L = &s->L;
    const font_t *f = font_of(L->base);
    int rowbytes = (f->logo_w + 1) / 2;
    for (int r = 0; r < f->logo_h; r++) {
        const uint8_t *row = f->logo + r * rowbytes;
        for (int c = 0; c < f->logo_w; c++) {
            int a = (c & 1) ? (row[c >> 1] & 15) : (row[c >> 1] >> 4);
            if (a) ink_block(s, L->logo_x + c * L->scale, L->logo_y + r * L->scale, L->scale, (uint8_t)(INK_RED + a));
        }
    }
}

bool ss_osd_strip_prepare(ss_osd_strip_t *s, int width, int height, const ss_osd_text_t *text)
{
    if (!s || !text) return false;
    ss_osd_layout_t L;
    if (!s->map || !ss_osd_layout(width, height, text, &L) ||
        (size_t)L.bar_h * (size_t)width > s->map_size) {
        s->valid = false;
        return false;
    }
    bool same = s->valid && s->width == width && s->height == height && memcmp(&L, &s->L, sizeof(L)) == 0;
    if (same && strcmp(s->time, text->time) == 0) return true;   /* nothing changed */
    if (same) {
        /* only the time text changed (digits all have one width, so the layout did not):
         * clear its columns and draw it again */
        for (int r = 0; r < L.bar_h; r++) memset(s->map + (size_t)r * width + L.time_x, 0, (size_t)L.time_w);
        ink_text(s, L.time_x, L.text_y, text->time);
        snprintf(s->time, sizeof(s->time), "%s", text->time);
        s->time_builds++;
        return true;
    }
    s->L = L;
    s->width = width;
    s->height = height;
    memset(s->map, 0, (size_t)L.bar_h * (size_t)width);
    if (L.logo_w) ink_logo(s);
    if (L.brand_w) ink_text(s, L.brand_x, L.text_y, SS_OSD_BRAND);
    if (L.middle_w) ink_text(s, L.middle_x, L.text_y, L.middle);
    if (L.time_w) ink_text(s, L.time_x, L.text_y, text->time);
    snprintf(s->time, sizeof(s->time), "%s", L.time_w ? text->time : "");
    s->valid = true;
    s->full_builds++;
    return true;
}

void ss_osd_strip_apply(const ss_osd_strip_t *s, uint16_t *fb, int stride)
{
    if (!s || !s->valid || !fb || stride < s->width) return;
    const ss_osd_layout_t *L = &s->L;
    for (int i = 0; i < L->box_n; i++) {
        int x0 = L->box[i].x, x1 = L->box[i].x + L->box[i].w;
        draw_band(fb, x0, L->box[i].w, stride, L->bar_y, s->height);
        for (int r = 0; r < L->bar_h; r++) {
            const uint8_t *m = s->map + (size_t)r * (size_t)s->width;
            uint16_t *row = fb + (size_t)(L->bar_y + r) * (size_t)stride;
            int x = x0;
            while (x < x1) {
                if (x + 4 <= x1) {   /* most of the band has no ink: skip four at a time */
                    uint32_t q;
                    memcpy(&q, m + x, 4);
                    if (!q) { x += 4; continue; }
                }
                uint8_t v = m[x];
                if (v) {
                    if (v < INK_RED) row[x] = (v >= 3) ? WHITE565 : mix565(row[x], WHITE565, v, 3);
                    else { int a = v - INK_RED; row[x] = (a >= 15) ? RED565 : mix565(row[x], RED565, a, 15); }
                }
                x++;
            }
        }
    }
}

/* ---------- frames already labelled (9003) ---------- */

int ss_osd_mark_claim(ss_osd_marks_t *t, const void *fb, uint32_t frame_id, int *slot)
{
    int got = -1, state = SS_OSD_MARK_YOURS;
    for (int i = 0; i < SS_OSD_MARKS; i++) {
        if (t->m[i].fb != fb || !t->m[i].state) continue;
        if (t->m[i].frame_id == frame_id) { got = i; state = t->m[i].state; break; }
        t->m[i].state = 0;   /* this buffer holds a newer frame now */
    }
    if (got < 0) {
        got = (int)(t->next++ % SS_OSD_MARKS);
        t->m[got].fb = fb;
        t->m[got].frame_id = frame_id;
        t->m[got].state = SS_OSD_MARK_DRAWING;
    }
    if (slot) *slot = got;
    return state;
}

void ss_osd_mark_done(ss_osd_marks_t *t, int slot)
{
    if (t && slot >= 0 && slot < SS_OSD_MARKS) t->m[slot].state = SS_OSD_MARK_DONE;
}

/* ---------- us-v4.3.1-13: the label on top of the AI boxes ---------- */

size_t ss_osd_rows_bytes(int width, int bar_y, int height)
{
    if (width <= 0 || bar_y < 0 || bar_y >= height) return 0;
    return (size_t)width * (size_t)(height - bar_y) * 2u;
}

void ss_osd_rows_save(const uint16_t *fb, int stride, int width, int bar_y, int height, uint16_t *out)
{
    if (!fb || !out || width <= 0 || bar_y < 0 || bar_y >= height) return;
    for (int y = bar_y; y < height; y++) memcpy(out + (size_t)(y - bar_y) * width, fb + (size_t)y * stride, (size_t)width * 2u);
}

void ss_osd_rows_restore(uint16_t *fb, int stride, int width, int bar_y, int height, const uint16_t *in)
{
    if (!fb || !in || width <= 0 || bar_y < 0 || bar_y >= height) return;
    for (int y = bar_y; y < height; y++) memcpy(fb + (size_t)y * stride, in + (size_t)(y - bar_y) * width, (size_t)width * 2u);
}
