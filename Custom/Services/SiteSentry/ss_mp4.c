/**
 * @file ss_mp4.c
 * @brief SiteSentry fork: alarm clips, H.264 frames to a fast start MP4. Pure (C library only).
 *        See ss_mp4.h. Box layouts follow ISO/IEC 14496-12 and 14496-15 (avcC).
 */
#include "ss_mp4.h"
#include <string.h>

#define NAL_SPS 7
#define NAL_PPS 8
#define NAL_AUD 9

/* seconds from 1904 (the MP4 epoch) to 1970 */
#define MP4_EPOCH_OFFSET 2082844800ULL

#define MOVIE_TIMESCALE 1000u
#define DEFAULT_FRAME_MS 33u
#define MAX_FRAME_MS 1000u

/* ---------- Annex B ---------- */

bool ss_h264_next_nal(const uint8_t *b, uint32_t len, uint32_t *pos, const uint8_t **nal, uint32_t *nal_len)
{
    if (!b || !pos || !nal || !nal_len) return false;
    uint32_t i = *pos;
    /* find a start code 00 00 01 (a four byte one is 00 plus this) */
    while (i + 3 <= len && !(b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1)) i++;
    if (i + 3 > len) { *pos = len; return false; }
    uint32_t start = i + 3;
    uint32_t j = start;
    while (j + 3 <= len && !(b[j] == 0 && b[j + 1] == 0 && b[j + 2] == 1)) j++;
    uint32_t end = (j + 3 <= len) ? j : len;
    *pos = end;
    while (end > start && b[end - 1] == 0) end--;   /* trailing zeros belong to no NAL unit */
    if (end <= start) return ss_h264_next_nal(b, len, pos, nal, nal_len);
    *nal = b + start;
    *nal_len = end - start;
    return true;
}

static bool keep_nal(const uint8_t *nal)
{
    uint8_t t = nal[0] & 0x1f;
    return t != NAL_SPS && t != NAL_PPS && t != NAL_AUD;
}

uint32_t ss_mp4_sample_size(const uint8_t *frame, uint32_t len)
{
    uint32_t pos = 0, n = 0, total = 0;
    const uint8_t *nal;
    while (ss_h264_next_nal(frame, len, &pos, &nal, &n)) {
        if (keep_nal(nal)) total += 4 + n;
    }
    return total;
}

static bool find_params(const uint8_t *frame, uint32_t len, const uint8_t **sps, uint32_t *sps_len,
                        const uint8_t **pps, uint32_t *pps_len)
{
    uint32_t pos = 0, n = 0;
    const uint8_t *nal;
    *sps = *pps = NULL;
    *sps_len = *pps_len = 0;
    while (ss_h264_next_nal(frame, len, &pos, &nal, &n)) {
        uint8_t t = nal[0] & 0x1f;
        if (t == NAL_SPS && !*sps && n >= 4 && n <= 0xffff) { *sps = nal; *sps_len = n; }
        else if (t == NAL_PPS && !*pps && n >= 1 && n <= 0xffff) { *pps = nal; *pps_len = n; }
    }
    return *sps && *pps;
}

/* ---------- a small buffered writer ---------- */

typedef struct {
    ss_mp4_write_fn fn;
    void *ctx;
    uint8_t buf[512];
    size_t used;
    uint64_t total;
    bool failed;
} bw_t;

static void bw_flush(bw_t *w)
{
    if (w->used && !w->failed && w->fn(w->ctx, w->buf, w->used) != 0) w->failed = true;
    w->used = 0;
}

static void bw_bytes(bw_t *w, const void *p, size_t n)
{
    if (w->failed) return;
    w->total += n;
    if (n > sizeof(w->buf) / 2) {
        bw_flush(w);
        if (!w->failed && w->fn(w->ctx, p, n) != 0) w->failed = true;
        return;
    }
    if (w->used + n > sizeof(w->buf)) bw_flush(w);
    memcpy(w->buf + w->used, p, n);
    w->used += n;
}

static void u8(bw_t *w, uint8_t v) { bw_bytes(w, &v, 1); }
static void u16(bw_t *w, uint16_t v) { uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v }; bw_bytes(w, b, 2); }
static void u32(bw_t *w, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    bw_bytes(w, b, 4);
}
static void zeros(bw_t *w, size_t n) { while (n--) u8(w, 0); }
static void box(bw_t *w, uint32_t size, const char *type) { u32(w, size); bw_bytes(w, type, 4); }
static void fullbox(bw_t *w, uint32_t size, const char *type, uint8_t version, uint32_t flags)
{
    box(w, size, type);
    u32(w, ((uint32_t)version << 24) | (flags & 0xffffff));
}

static void matrix(bw_t *w)
{
    static const uint32_t m[9] = { 0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000 };
    for (int i = 0; i < 9; i++) u32(w, m[i]);
}

/* ---------- the frames that become samples ---------- */

typedef struct {
    const ss_mp4_frame_t *f;
    uint32_t count;
} frames_t;

static bool usable(const frames_t *fr, uint32_t i)
{
    return ss_mp4_sample_size(fr->f[i].data, fr->f[i].size) > 0;
}

static uint32_t next_usable(const frames_t *fr, uint32_t i)
{
    for (i++; i < fr->count; i++) if (usable(fr, i)) return i;
    return fr->count;
}

/* the duration of usable frame i in milliseconds; *prev carries the last one worked out */
static uint32_t frame_ms(const frames_t *fr, uint32_t i, uint32_t *prev)
{
    uint32_t nx = next_usable(fr, i);
    uint32_t d;
    if (nx < fr->count) {
        d = fr->f[nx].ts_ms - fr->f[i].ts_ms;   /* unsigned: wraps cleanly */
        if (d == 0) d = 1;
        if (d > MAX_FRAME_MS) d = MAX_FRAME_MS;
    } else {
        d = *prev ? *prev : DEFAULT_FRAME_MS;
    }
    *prev = d;
    return d;
}

typedef struct {
    uint32_t samples, keys, stts_entries;
    uint64_t mdat_payload;
    uint64_t duration_ticks;   /* in SS_MP4_TIMESCALE */
} stats_t;

static void count(const frames_t *fr, stats_t *s)
{
    memset(s, 0, sizeof(*s));
    uint32_t prev = 0, last_d = 0;
    for (uint32_t i = 0; i < fr->count; i++) {
        uint32_t sz = ss_mp4_sample_size(fr->f[i].data, fr->f[i].size);
        if (sz == 0) continue;
        uint32_t d = frame_ms(fr, i, &prev);
        s->samples++;
        if (fr->f[i].key) s->keys++;
        s->mdat_payload += sz;
        s->duration_ticks += (uint64_t)d * (SS_MP4_TIMESCALE / 1000u);
        if (s->stts_entries == 0 || d != last_d) s->stts_entries++;
        last_d = d;
    }
}

/* ---------- boxes ---------- */

int ss_mp4_write(const ss_mp4_frame_t *frames, uint32_t n, const ss_mp4_params_t *p,
                 ss_mp4_write_fn write, void *ctx, ss_mp4_info_t *info)
{
    if (info) memset(info, 0, sizeof(*info));
    if (!frames || n == 0 || !p || !write || p->width == 0 || p->height == 0) return SS_MP4_ERR_ARGS;
    if (!frames[0].key) return SS_MP4_ERR_NO_KEY;
    const uint8_t *sps, *pps;
    uint32_t sps_len, pps_len;
    if (!find_params(frames[0].data, frames[0].size, &sps, &sps_len, &pps, &pps_len)) return SS_MP4_ERR_NO_PARAMS;

    frames_t fr = { frames, n };
    stats_t s;
    count(&fr, &s);
    if (s.samples == 0) return SS_MP4_ERR_EMPTY;

    /* sizes, worked out before anything is written (the index comes first) */
    const uint32_t ftyp = 8 + 4 + 4 + 4 * 4;
    const uint32_t mvhd = 8 + 100;
    const uint32_t tkhd = 8 + 84;
    const uint32_t mdhd = 8 + 24;
    static const char handler_name[] = "SiteSentry clip";   /* with its NUL */
    const uint32_t hdlr = 8 + 24 + (uint32_t)sizeof(handler_name);
    const uint32_t vmhd = 8 + 12;
    const uint32_t dinf = 8 + (8 + 8 + 12);
    const uint32_t avcc = 8 + 11 + sps_len + pps_len;
    const uint32_t avc1 = 8 + 78 + avcc;
    const uint32_t stsd = 8 + 8 + avc1;
    const uint32_t stts = 8 + 8 + 8 * s.stts_entries;
    const uint32_t stss = 8 + 8 + 4 * s.keys;
    const uint32_t stsc = 8 + 8 + 12;
    const uint32_t stsz = 8 + 12 + 4 * s.samples;
    const uint32_t stco = 8 + 8 + 4;
    const uint32_t stbl = 8 + stsd + stts + stss + stsc + stsz + stco;
    const uint32_t minf = 8 + vmhd + dinf + stbl;
    const uint32_t mdia = 8 + mdhd + hdlr + minf;
    const uint32_t trak = 8 + tkhd + mdia;
    const uint32_t moov = 8 + mvhd + trak;
    const uint64_t mdat = 8 + s.mdat_payload;
    const uint64_t file = (uint64_t)ftyp + moov + mdat;
    if (file > 0xffffffffULL) return SS_MP4_ERR_TOO_BIG;
    const uint32_t data_offset = ftyp + moov + 8;

    const uint32_t movie_ms = (uint32_t)(s.duration_ticks / (SS_MP4_TIMESCALE / MOVIE_TIMESCALE));
    const uint32_t created = p->created_unix ? (uint32_t)(p->created_unix + MP4_EPOCH_OFFSET) : 0;

    bw_t w;
    memset(&w, 0, sizeof(w));
    w.fn = write;
    w.ctx = ctx;

    /* ftyp */
    box(&w, ftyp, "ftyp");
    bw_bytes(&w, "isom", 4);
    u32(&w, 0x200);
    bw_bytes(&w, "isomiso2avc1mp41", 16);

    /* moov */
    box(&w, moov, "moov");
    fullbox(&w, mvhd, "mvhd", 0, 0);
    u32(&w, created); u32(&w, created);
    u32(&w, MOVIE_TIMESCALE); u32(&w, movie_ms);
    u32(&w, 0x00010000);          /* rate 1.0 */
    u16(&w, 0x0100);              /* volume 1.0 */
    zeros(&w, 2 + 8);
    matrix(&w);
    zeros(&w, 24);
    u32(&w, 2);                   /* next track id */

    box(&w, trak, "trak");
    fullbox(&w, tkhd, "tkhd", 0, 0x3);   /* enabled, in the movie */
    u32(&w, created); u32(&w, created);
    u32(&w, 1);                   /* track id */
    zeros(&w, 4);
    u32(&w, movie_ms);
    zeros(&w, 8);
    u16(&w, 0); u16(&w, 0);       /* layer, alternate group */
    u16(&w, 0); zeros(&w, 2);     /* volume (video: 0) */
    matrix(&w);
    u32(&w, (uint32_t)p->width << 16);
    u32(&w, (uint32_t)p->height << 16);

    box(&w, mdia, "mdia");
    fullbox(&w, mdhd, "mdhd", 0, 0);
    u32(&w, created); u32(&w, created);
    u32(&w, SS_MP4_TIMESCALE);
    u32(&w, (uint32_t)s.duration_ticks);
    u16(&w, 0x55c4);              /* language "und" */
    u16(&w, 0);
    fullbox(&w, hdlr, "hdlr", 0, 0);
    u32(&w, 0);
    bw_bytes(&w, "vide", 4);
    zeros(&w, 12);
    bw_bytes(&w, handler_name, sizeof(handler_name));

    box(&w, minf, "minf");
    fullbox(&w, vmhd, "vmhd", 0, 1);
    zeros(&w, 8);
    box(&w, dinf, "dinf");
    fullbox(&w, 8 + 8 + 12, "dref", 0, 0);
    u32(&w, 1);
    fullbox(&w, 12, "url ", 0, 1);       /* the data is in this file */

    box(&w, stbl, "stbl");
    fullbox(&w, stsd, "stsd", 0, 0);
    u32(&w, 1);
    box(&w, avc1, "avc1");
    zeros(&w, 6);
    u16(&w, 1);                   /* data reference index */
    zeros(&w, 2 + 2 + 12);
    u16(&w, p->width); u16(&w, p->height);
    u32(&w, 0x00480000); u32(&w, 0x00480000);   /* 72 dpi */
    zeros(&w, 4);
    u16(&w, 1);                   /* frames per sample */
    zeros(&w, 32);                /* compressor name */
    u16(&w, 0x0018);              /* depth */
    u16(&w, 0xffff);
    box(&w, avcc, "avcC");
    u8(&w, 1);
    u8(&w, sps[1]); u8(&w, sps[2]); u8(&w, sps[3]);   /* profile, compatibility, level */
    u8(&w, 0xff);                 /* 4-byte NAL lengths */
    u8(&w, 0xe1);                 /* one SPS */
    u16(&w, (uint16_t)sps_len); bw_bytes(&w, sps, sps_len);
    u8(&w, 1);                    /* one PPS */
    u16(&w, (uint16_t)pps_len); bw_bytes(&w, pps, pps_len);

    /* stts: run lengths of equal durations */
    fullbox(&w, stts, "stts", 0, 0);
    u32(&w, s.stts_entries);
    {
        uint32_t prev = 0, run = 0, run_d = 0;
        for (uint32_t i = 0; i < n; i++) {
            if (!usable(&fr, i)) continue;
            uint32_t d = frame_ms(&fr, i, &prev);
            if (run && d == run_d) { run++; continue; }
            if (run) { u32(&w, run); u32(&w, run_d * (SS_MP4_TIMESCALE / 1000u)); }
            run = 1;
            run_d = d;
        }
        if (run) { u32(&w, run); u32(&w, run_d * (SS_MP4_TIMESCALE / 1000u)); }
    }
    /* stss: the key frames, numbered from 1 */
    fullbox(&w, stss, "stss", 0, 0);
    u32(&w, s.keys);
    {
        uint32_t k = 0;
        for (uint32_t i = 0; i < n; i++) {
            if (!usable(&fr, i)) continue;
            k++;
            if (frames[i].key) u32(&w, k);
        }
    }
    /* stsc: every sample in one chunk */
    fullbox(&w, stsc, "stsc", 0, 0);
    u32(&w, 1);
    u32(&w, 1); u32(&w, s.samples); u32(&w, 1);
    fullbox(&w, stsz, "stsz", 0, 0);
    u32(&w, 0);
    u32(&w, s.samples);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t sz = ss_mp4_sample_size(frames[i].data, frames[i].size);
        if (sz) u32(&w, sz);
    }
    fullbox(&w, stco, "stco", 0, 0);
    u32(&w, 1);
    u32(&w, data_offset);

    /* mdat: the samples, each NAL unit with a 4-byte length in place of its start code */
    u32(&w, (uint32_t)mdat);
    bw_bytes(&w, "mdat", 4);
    for (uint32_t i = 0; i < n && !w.failed; i++) {
        uint32_t pos = 0, nl = 0;
        const uint8_t *nal;
        while (ss_h264_next_nal(frames[i].data, frames[i].size, &pos, &nal, &nl)) {
            if (!keep_nal(nal)) continue;
            u32(&w, nl);
            bw_bytes(&w, nal, nl);
        }
    }
    bw_flush(&w);
    if (w.failed) return SS_MP4_ERR_WRITE;
    if (w.total != file) return SS_MP4_ERR_WRITE;   /* never: the sizes above are exact */

    if (info) {
        info->bytes = file;
        info->duration_ms = movie_ms;
        info->samples = s.samples;
        info->keyframes = s.keys;
        info->profile = sps[1];
        info->level = sps[3];
    }
    return SS_MP4_OK;
}
