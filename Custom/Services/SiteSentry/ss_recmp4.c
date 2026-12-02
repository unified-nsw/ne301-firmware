/**
 * @file ss_recmp4.c
 * @brief SiteSentry fork (us-v4.3.1-13): Recording mode, the MP4 of a recording (moov at the
 *        end on the card, index first in the upload) and its side file. Pure (C library only).
 *        Box layouts follow ISO/IEC 14496-12 and 14496-15, as ss_mp4.c.
 */
#include "ss_recmp4.h"
#include <string.h>

#define NAL_SPS 7
#define NAL_PPS 8
#define NAL_AUD 9
#define MP4_EPOCH_OFFSET 2082844800ULL
#define MOVIE_TIMESCALE  1000u
#define TICKS_PER_MS     (SS_MP4_TIMESCALE / 1000u)
#define DEFAULT_FRAME_MS 33u
#define MAX_FRAME_MS     60000u          /* a gap (dropped frames) is kept as it was, up to a minute */
#define KEY_BIT          0x80000000u
#define DET_MARK         0x5A000000u

/* ---------- little endian, CRC-32 ---------- */

void ss_rec_put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
uint32_t ss_rec_get32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
void ss_rec_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
uint16_t ss_rec_get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

uint32_t ss_rec_crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}

/* ---------- the track ---------- */

void ss_rectrack_init(ss_rectrack_t *t, uint32_t *sample_buf, uint32_t *ts_buf, uint32_t cap)
{
    if (!t) return;
    memset(t, 0, sizeof(*t));
    t->sample = sample_buf;
    t->ts = ts_buf;
    t->cap = cap;
}

void ss_rectrack_clear(ss_rectrack_t *t)
{
    if (!t) return;
    t->count = 0;
    t->payload = 0;
    t->classes = 0;
    t->peak_pct = 0;
}

bool ss_rectrack_add(ss_rectrack_t *t, uint32_t size, uint32_t ts_ms, bool key)
{
    if (!t || !t->sample || !t->ts || t->count >= t->cap || size == 0 || size >= KEY_BIT) return false;
    t->sample[t->count] = size | (key ? KEY_BIT : 0);
    t->ts[t->count] = ts_ms;
    t->count++;
    t->payload += size;
    return true;
}

bool ss_rectrack_set_params(ss_rectrack_t *t, const uint8_t *frame, uint32_t len)
{
    if (!t || !frame) return false;
    uint32_t pos = 0, n = 0;
    const uint8_t *nal;
    bool s = false, p = false;
    while (ss_h264_next_nal(frame, len, &pos, &nal, &n)) {
        uint8_t ty = nal[0] & 0x1f;
        if (ty == NAL_SPS && !s && n >= 4 && n <= SS_RECMP4_PARAM_MAX) { memcpy(t->sps, nal, n); t->sps_len = (uint16_t)n; s = true; }
        else if (ty == NAL_PPS && !p && n >= 1 && n <= SS_RECMP4_PARAM_MAX) { memcpy(t->pps, nal, n); t->pps_len = (uint16_t)n; p = true; }
    }
    return s && p;
}

static uint32_t size_of(const ss_rectrack_t *t, uint32_t i) { return t->sample[i] & ~KEY_BIT; }
static bool key_of(const ss_rectrack_t *t, uint32_t i) { return (t->sample[i] & KEY_BIT) != 0; }

/* each sample lasts until the next starts; the last as long as the one before */
static uint32_t dur_ms(const ss_rectrack_t *t, uint32_t i)
{
    uint32_t d;
    if (i + 1 < t->count) {
        d = t->ts[i + 1] - t->ts[i];
    } else if (i > 0) {
        d = t->ts[i] - t->ts[i - 1];
    } else {
        d = DEFAULT_FRAME_MS;
    }
    if (d == 0) d = 1;
    if (d > MAX_FRAME_MS) d = MAX_FRAME_MS;
    return d;
}

uint32_t ss_rectrack_duration_ms(const ss_rectrack_t *t)
{
    uint64_t ms = 0;
    if (!t) return 0;
    for (uint32_t i = 0; i < t->count; i++) ms += dur_ms(t, i);
    return ms > 0xffffffffu ? 0xffffffffu : (uint32_t)ms;
}

uint32_t ss_rectrack_fit(ss_rectrack_t *t, uint64_t available)
{
    if (!t) return 0;
    uint64_t used = 0;
    uint32_t keep = 0;
    while (keep < t->count && used + size_of(t, keep) <= available) used += size_of(t, keep++);
    uint32_t dropped = t->count - keep;
    t->count = keep;
    t->payload = used;
    return dropped;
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

/* ---------- boxes ---------- */

static const uint8_t FTYP[SS_RECMP4_FTYP_BYTES] = {
    0, 0, 0, 32, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm', 0, 0, 2, 0,
    'i', 's', 'o', 'm', 'i', 's', 'o', '2', 'a', 'v', 'c', '1', 'm', 'p', '4', '1'
};

void ss_recmp4_ftyp(uint8_t out[SS_RECMP4_FTYP_BYTES])
{
    memcpy(out, FTYP, sizeof(FTYP));
}

void ss_recmp4_mdat_header(uint8_t out[8], uint32_t size)
{
    out[0] = (uint8_t)(size >> 24); out[1] = (uint8_t)(size >> 16); out[2] = (uint8_t)(size >> 8); out[3] = (uint8_t)size;
    out[4] = 'm'; out[5] = 'd'; out[6] = 'a'; out[7] = 't';
}

typedef struct {
    uint32_t stts_entries, keys, chunks, stsc_entries;
    uint64_t ticks;
} counts_t;

/* a chunk starts at the first sample and at every key frame */
static bool chunk_start(const ss_rectrack_t *t, uint32_t i) { return i == 0 || key_of(t, i); }

static void count_track(const ss_rectrack_t *t, counts_t *c)
{
    memset(c, 0, sizeof(*c));
    uint32_t last_d = 0, in_chunk = 0, last_spc = 0;
    for (uint32_t i = 0; i < t->count; i++) {
        uint32_t d = dur_ms(t, i);
        if (c->stts_entries == 0 || d != last_d) c->stts_entries++;
        last_d = d;
        c->ticks += (uint64_t)d * TICKS_PER_MS;
        if (key_of(t, i)) c->keys++;
        if (chunk_start(t, i)) {
            if (i > 0) {
                if (c->stsc_entries == 0 || in_chunk != last_spc) c->stsc_entries++;
                last_spc = in_chunk;
            }
            c->chunks++;
            in_chunk = 0;
        }
        in_chunk++;
    }
    if (t->count) {
        if (c->stsc_entries == 0 || in_chunk != last_spc) c->stsc_entries++;
    }
}

static const char HANDLER[] = "SiteSentry recording";   /* with its NUL */

typedef struct {
    uint32_t moov, mvhd, trak, tkhd, mdia, mdhd, hdlr, minf, vmhd, dinf, stbl, stsd, avc1, avcc,
             stts, stss, stsc, stsz, stco;
} sizes_t;

static bool sizes(const ss_rectrack_t *t, const counts_t *c, sizes_t *s)
{
    if (!t || t->count == 0 || !t->sps_len || !t->pps_len || !t->width || !t->height) return false;
    s->mvhd = 8 + 100;
    s->tkhd = 8 + 84;
    s->mdhd = 8 + 24;
    s->hdlr = 8 + 24 + (uint32_t)sizeof(HANDLER);
    s->vmhd = 8 + 12;
    s->dinf = 8 + (8 + 8 + 12);
    s->avcc = 8 + 11 + t->sps_len + t->pps_len;
    s->avc1 = 8 + 78 + s->avcc;
    s->stsd = 8 + 8 + s->avc1;
    s->stts = 8 + 8 + 8 * c->stts_entries;
    s->stss = 8 + 8 + 4 * c->keys;
    s->stsc = 8 + 8 + 12 * c->stsc_entries;
    s->stsz = 8 + 12 + 4 * t->count;
    s->stco = 8 + 8 + 4 * c->chunks;
    s->stbl = 8 + s->stsd + s->stts + s->stss + s->stsc + s->stsz + s->stco;
    s->minf = 8 + s->vmhd + s->dinf + s->stbl;
    s->mdia = 8 + s->mdhd + s->hdlr + s->minf;
    s->trak = 8 + s->tkhd + s->mdia;
    s->moov = 8 + s->mvhd + s->trak;
    return true;
}

uint32_t ss_recmp4_moov_size(const ss_rectrack_t *t)
{
    counts_t c;
    sizes_t s;
    if (!t) return 0;
    count_track(t, &c);
    return sizes(t, &c, &s) ? s.moov : 0;
}

int ss_recmp4_write_moov(const ss_rectrack_t *t, uint32_t base, ss_mp4_write_fn fn, void *ctx)
{
    counts_t c;
    sizes_t s;
    if (!t || !fn) return SS_MP4_ERR_ARGS;
    if (t->count == 0) return SS_MP4_ERR_EMPTY;
    count_track(t, &c);
    if (!sizes(t, &c, &s)) return SS_MP4_ERR_NO_PARAMS;
    if ((uint64_t)base + t->payload > 0xffffffffULL) return SS_MP4_ERR_TOO_BIG;
    const uint32_t movie_ms = (uint32_t)(c.ticks / TICKS_PER_MS);
    const uint32_t created = t->created_unix ? (uint32_t)(t->created_unix + MP4_EPOCH_OFFSET) : 0;

    bw_t w;
    memset(&w, 0, sizeof(w));
    w.fn = fn;
    w.ctx = ctx;

    box(&w, s.moov, "moov");
    fullbox(&w, s.mvhd, "mvhd", 0, 0);
    u32(&w, created); u32(&w, created);
    u32(&w, MOVIE_TIMESCALE); u32(&w, movie_ms);
    u32(&w, 0x00010000);
    u16(&w, 0x0100);
    zeros(&w, 2 + 8);
    matrix(&w);
    zeros(&w, 24);
    u32(&w, 2);

    box(&w, s.trak, "trak");
    fullbox(&w, s.tkhd, "tkhd", 0, 0x3);
    u32(&w, created); u32(&w, created);
    u32(&w, 1);
    zeros(&w, 4);
    u32(&w, movie_ms);
    zeros(&w, 8);
    u16(&w, 0); u16(&w, 0);
    u16(&w, 0); zeros(&w, 2);
    matrix(&w);
    u32(&w, (uint32_t)t->width << 16);
    u32(&w, (uint32_t)t->height << 16);

    box(&w, s.mdia, "mdia");
    fullbox(&w, s.mdhd, "mdhd", 0, 0);
    u32(&w, created); u32(&w, created);
    u32(&w, SS_MP4_TIMESCALE);
    u32(&w, (uint32_t)c.ticks);
    u16(&w, 0x55c4);
    u16(&w, 0);
    fullbox(&w, s.hdlr, "hdlr", 0, 0);
    u32(&w, 0);
    bw_bytes(&w, "vide", 4);
    zeros(&w, 12);
    bw_bytes(&w, HANDLER, sizeof(HANDLER));

    box(&w, s.minf, "minf");
    fullbox(&w, s.vmhd, "vmhd", 0, 1);
    zeros(&w, 8);
    box(&w, s.dinf, "dinf");
    fullbox(&w, 8 + 8 + 12, "dref", 0, 0);
    u32(&w, 1);
    fullbox(&w, 12, "url ", 0, 1);

    box(&w, s.stbl, "stbl");
    fullbox(&w, s.stsd, "stsd", 0, 0);
    u32(&w, 1);
    box(&w, s.avc1, "avc1");
    zeros(&w, 6);
    u16(&w, 1);
    zeros(&w, 2 + 2 + 12);
    u16(&w, t->width); u16(&w, t->height);
    u32(&w, 0x00480000); u32(&w, 0x00480000);
    zeros(&w, 4);
    u16(&w, 1);
    zeros(&w, 32);
    u16(&w, 0x0018);
    u16(&w, 0xffff);
    box(&w, s.avcc, "avcC");
    u8(&w, 1);
    u8(&w, t->sps[1]); u8(&w, t->sps[2]); u8(&w, t->sps[3]);
    u8(&w, 0xff);
    u8(&w, 0xe1);
    u16(&w, t->sps_len); bw_bytes(&w, t->sps, t->sps_len);
    u8(&w, 1);
    u16(&w, t->pps_len); bw_bytes(&w, t->pps, t->pps_len);

    fullbox(&w, s.stts, "stts", 0, 0);
    u32(&w, c.stts_entries);
    {
        uint32_t run = 0, run_d = 0;
        for (uint32_t i = 0; i < t->count; i++) {
            uint32_t d = dur_ms(t, i);
            if (run && d == run_d) { run++; continue; }
            if (run) { u32(&w, run); u32(&w, run_d * TICKS_PER_MS); }
            run = 1;
            run_d = d;
        }
        if (run) { u32(&w, run); u32(&w, run_d * TICKS_PER_MS); }
    }
    fullbox(&w, s.stss, "stss", 0, 0);
    u32(&w, c.keys);
    for (uint32_t i = 0; i < t->count; i++) if (key_of(t, i)) u32(&w, i + 1);

    fullbox(&w, s.stsc, "stsc", 0, 0);
    u32(&w, c.stsc_entries);
    {
        uint32_t chunk = 0, in_chunk = 0, last_spc = 0;
        bool any = false;
        for (uint32_t i = 0; i < t->count; i++) {
            if (chunk_start(t, i)) {
                if (i > 0 && (!any || in_chunk != last_spc)) {
                    u32(&w, chunk); u32(&w, in_chunk); u32(&w, 1);
                    last_spc = in_chunk;
                    any = true;
                }
                chunk++;
                in_chunk = 0;
            }
            in_chunk++;
        }
        if (!any || in_chunk != last_spc) { u32(&w, chunk); u32(&w, in_chunk); u32(&w, 1); }
    }
    fullbox(&w, s.stsz, "stsz", 0, 0);
    u32(&w, 0);
    u32(&w, t->count);
    for (uint32_t i = 0; i < t->count; i++) u32(&w, size_of(t, i));

    fullbox(&w, s.stco, "stco", 0, 0);
    u32(&w, c.chunks);
    {
        uint64_t off = base;
        for (uint32_t i = 0; i < t->count; i++) {
            if (chunk_start(t, i)) u32(&w, (uint32_t)off);
            off += size_of(t, i);
        }
    }
    bw_flush(&w);
    if (w.failed) return SS_MP4_ERR_WRITE;
    if (w.total != s.moov) return SS_MP4_ERR_WRITE;   /* never: the sizes above are exact */
    return SS_MP4_OK;
}

uint32_t ss_recmp4_faststart_head_size(const ss_rectrack_t *t)
{
    uint32_t m = ss_recmp4_moov_size(t);
    return m ? SS_RECMP4_FTYP_BYTES + m + 8u : 0;
}

uint64_t ss_recmp4_faststart_size(const ss_rectrack_t *t)
{
    uint32_t h = ss_recmp4_faststart_head_size(t);
    return h ? (uint64_t)h + t->payload : 0;
}

int ss_recmp4_write_faststart_head(const ss_rectrack_t *t, ss_mp4_write_fn fn, void *ctx)
{
    uint32_t head = ss_recmp4_faststart_head_size(t);
    if (!head || !fn) return SS_MP4_ERR_ARGS;
    if (t->payload + 8u > 0xffffffffULL) return SS_MP4_ERR_TOO_BIG;
    if (fn(ctx, FTYP, sizeof(FTYP)) != 0) return SS_MP4_ERR_WRITE;
    int rc = ss_recmp4_write_moov(t, head, fn, ctx);
    if (rc != SS_MP4_OK) return rc;
    uint8_t mh[8];
    ss_recmp4_mdat_header(mh, (uint32_t)(t->payload + 8u));
    return fn(ctx, mh, 8) == 0 ? SS_MP4_OK : SS_MP4_ERR_WRITE;
}

int64_t ss_recmp4_emit_avcc(const uint8_t *frame, uint32_t len, ss_mp4_write_fn fn, void *ctx)
{
    if (!frame || !fn) return -1;
    uint32_t pos = 0, n = 0;
    const uint8_t *nal;
    int64_t total = 0;
    while (ss_h264_next_nal(frame, len, &pos, &nal, &n)) {
        uint8_t ty = nal[0] & 0x1f;
        if (ty == NAL_SPS || ty == NAL_PPS || ty == NAL_AUD) continue;
        uint8_t l[4] = { (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n };
        if (fn(ctx, l, 4) != 0 || fn(ctx, nal, n) != 0) return -1;
        total += 4 + n;
    }
    return total;
}

/* ---------- the side file ---------- */

void ss_recidx_header(const ss_rectrack_t *t, uint16_t tag, uint16_t seq, uint8_t out[SS_RECIDX_HEADER_BYTES])
{
    memset(out, 0, SS_RECIDX_HEADER_BYTES);
    ss_rec_put32(out + 0, SS_RECIDX_MAGIC);
    ss_rec_put32(out + 4, 1);
    ss_rec_put16(out + 8, t->width);
    ss_rec_put16(out + 10, t->height);
    ss_rec_put32(out + 12, t->created_unix);
    ss_rec_put16(out + 16, tag);
    ss_rec_put16(out + 18, seq);
    ss_rec_put32(out + 20, SS_RECMP4_HEAD_BYTES);
    ss_rec_put16(out + 24, t->sps_len);
    ss_rec_put16(out + 26, t->pps_len);
    memcpy(out + 28, t->sps, t->sps_len);
    memcpy(out + 28 + SS_RECMP4_PARAM_MAX, t->pps, t->pps_len);
    ss_rec_put32(out + SS_RECIDX_HEADER_BYTES - 4, ss_rec_crc32(out, SS_RECIDX_HEADER_BYTES - 4));
}

bool ss_recidx_read_header(const uint8_t in[SS_RECIDX_HEADER_BYTES], ss_rectrack_t *t, uint16_t *tag, uint16_t *seq)
{
    if (!in || !t) return false;
    if (ss_rec_get32(in) != SS_RECIDX_MAGIC || ss_rec_get32(in + 4) != 1) return false;
    if (ss_rec_get32(in + SS_RECIDX_HEADER_BYTES - 4) != ss_rec_crc32(in, SS_RECIDX_HEADER_BYTES - 4)) return false;
    uint16_t sl = ss_rec_get16(in + 24), pl = ss_rec_get16(in + 26);
    if (sl > SS_RECMP4_PARAM_MAX || pl > SS_RECMP4_PARAM_MAX || ss_rec_get32(in + 20) != SS_RECMP4_HEAD_BYTES) return false;
    ss_rectrack_clear(t);
    t->width = ss_rec_get16(in + 8);
    t->height = ss_rec_get16(in + 10);
    t->created_unix = ss_rec_get32(in + 12);
    if (tag) *tag = ss_rec_get16(in + 16);
    if (seq) *seq = ss_rec_get16(in + 18);
    t->sps_len = sl;
    t->pps_len = pl;
    memcpy(t->sps, in + 28, sl);
    memcpy(t->pps, in + 28 + SS_RECMP4_PARAM_MAX, pl);
    return true;
}

void ss_recidx_sample_record(uint8_t out[8], uint32_t size, uint32_t ts_ms, bool key)
{
    ss_rec_put32(out, (size & ~KEY_BIT) | (key ? KEY_BIT : 0));
    ss_rec_put32(out + 4, ts_ms);
}

void ss_recidx_detection_record(uint8_t out[8], uint8_t classes, uint8_t peak_pct)
{
    ss_rec_put32(out, 0);
    ss_rec_put32(out + 4, DET_MARK | ((uint32_t)peak_pct << 8) | classes);
}

bool ss_recidx_read_records(ss_rectrack_t *t, const uint8_t *buf, uint32_t len)
{
    if (!t || !buf) return false;
    for (uint32_t off = 0; off + SS_RECIDX_REC_BYTES <= len; off += SS_RECIDX_REC_BYTES) {
        uint32_t a = ss_rec_get32(buf + off), b = ss_rec_get32(buf + off + 4);
        if (a == 0) {
            if ((b & 0xff000000u) != DET_MARK) return false;
            t->classes |= (uint8_t)(b & 0xff);
            uint8_t peak = (uint8_t)((b >> 8) & 0xff);
            if (peak > 100) return false;
            if (peak > t->peak_pct) t->peak_pct = peak;
            continue;
        }
        uint32_t size = a & ~KEY_BIT;
        /* times only go forward, and the first sample is a key frame at time 0 */
        if (t->count == 0 && (!(a & KEY_BIT) || b != 0)) return false;
        if (t->count > 0 && b < t->ts[t->count - 1]) return false;
        if (!ss_rectrack_add(t, size, b, (a & KEY_BIT) != 0)) return false;
    }
    return true;
}
