/*
 * SiteSentry fork: host-side tests for Recording mode on a real file system: the camera's own
 * FileX (Middlewares/ST/filex) on a RAM disk formatted FAT32 and exFAT (recfs_fx.c), through
 * ss_recfs.c exactly as the camera calls it. Not part of the firmware.
 *
 *   recfs_test                     writing, power cuts at every few sector writes and the
 *                                  recovery, the journal, making room, the card check, card swaps
 *   recfs_test <stream.h264> <dir> also records a real H.264 stream through the camera's recorder
 *                                  and writer and writes, for ffprobe and ffmpeg (rec_mp4.sh): the
 *                                  card files, the uploads made from them, and one cut and recovered
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recfs_fx.h"
#include "ss_recfs.h"
#include "ss_recmode.h"

static int failures = 0, checks = 0;
static const char *current = "";
#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)
#define IT(name) current = name

/* ---------- frames that look like the camera's (30 a second, a key frame every second) ---------- */

static const uint8_t SPS[] = { 0x67, 0x42, 0xc0, 0x33, 0xda, 0x01, 0x40, 0x16, 0xe8 };
static const uint8_t PPS[] = { 0x68, 0xce, 0x3c, 0x80 };

static uint32_t frame_payload(uint32_t i) { return (i % 30 == 0) ? 24000 + (i % 7) * 100 : 2500 + (i * 37) % 3000; }

static uint32_t gen_frame(uint8_t *out, uint32_t i)
{
    uint32_t n = 0;
    static const uint8_t sc[4] = { 0, 0, 0, 1 };
    bool key = i % 30 == 0;
    if (key) {
        memcpy(out + n, sc, 4); n += 4; memcpy(out + n, SPS, sizeof(SPS)); n += sizeof(SPS);
        memcpy(out + n, sc, 4); n += 4; memcpy(out + n, PPS, sizeof(PPS)); n += sizeof(PPS);
    }
    memcpy(out + n, sc, 4); n += 4;
    out[n++] = key ? 0x65 : 0x41;
    uint32_t x = i * 2654435761u + 1;
    for (uint32_t k = 0; k < frame_payload(i); k++) { x = x * 1103515245u + 12345u; out[n++] = (uint8_t)((x >> 16) | 0x80); }
    return n;
}

static uint8_t g_frame[64 * 1024];
static int64_t g_frames_at_cut = -1;   /* frames handed to the writer when the power was cut */

/* ---------- the camera's buffers ---------- */

#define TRACK_CAP 20000
static uint32_t t_sample[TRACK_CAP], t_ts[TRACK_CAP];
static uint8_t stage[SS_RECW_STAGE_MIN + 64 * 1024];
static uint8_t scratch[SS_RECW_STAGE_MIN];

static void *grow(void *old, size_t bytes) { return realloc(old, bytes); }

typedef struct {
    fxdisk_t d;
    ss_recfs_ops_t ops;
    ss_recindex_t ix;
    ss_rectrack_t track;
} cam_t;

static bool cam_new(cam_t *c, uint32_t mb, bool exfat)
{
    memset(c, 0, sizeof(*c));
    if (!fxdisk_new(&c->d, mb, exfat)) return false;
    fxdisk_ops(&c->d, &c->ops);
    ss_recindex_init(&c->ix, NULL, 0, grow);
    ss_rectrack_init(&c->track, t_sample, t_ts, TRACK_CAP);
    return true;
}

static bool cam_from_image(cam_t *c, const uint8_t *img, uint32_t sectors, bool exfat)
{
    memset(c, 0, sizeof(*c));
    if (!fxdisk_open_image(&c->d, img, sectors, exfat)) return false;
    fxdisk_ops(&c->d, &c->ops);
    ss_recindex_init(&c->ix, NULL, 0, grow);
    ss_rectrack_init(&c->track, t_sample, t_ts, TRACK_CAP);
    return true;
}

static void cam_free(cam_t *c)
{
    fxdisk_close(&c->d);
    fxdisk_free(&c->d);
    free(c->ix.e);
    c->ix.e = NULL;
}

static int cam_boot(cam_t *c, ss_recboot_t *b)
{
    return ss_recfs_boot(&c->ops, &c->ix, 0xc0ffee00u, &c->track, scratch, sizeof(scratch), b);
}

/* one recording of n frames starting at frame `from`; returns 0 when kept */
static int cam_record(cam_t *c, const ss_reckey_t *k, uint32_t from, uint32_t n, ss_recent_t *out, ss_recw_t *wout)
{
    ss_recw_t w;
    c->track.width = 1280;
    c->track.height = 720;
    c->track.created_unix = k->start;
    uint32_t len = gen_frame(g_frame, from - from % 30);
    ss_rectrack_set_params(&c->track, g_frame, len);
    if (ss_recfs_begin(&w, &c->ops, &c->ix, k, &c->track, stage, sizeof(stage)) != 0) {
        if (getenv("RECFS_DEBUG")) printf("  dbg: begin failed\n");
        return -1;
    }
    bool aligned = true;
    for (uint32_t i = 0; i < n; i++) {
        len = gen_frame(g_frame, from + i);
        if (c->d.cut_done && g_frames_at_cut < 0) g_frames_at_cut = i;
        int fr = ss_recw_frame(&w, g_frame, len, i * 33u, (from + i) % 30 == 0);
        if (fr >= 0 && i % 30 == 29) fr = ss_recw_flush_blocks(&w);   /* the camera does this once a second */
        if (c->d.cut_done && g_frames_at_cut < 0) g_frames_at_cut = i + 1;
        if (fr < 0) break;
        if (w.written % SS_RECW_ALIGN != 0) aligned = false;
        if (i == n / 2) ss_recw_detection(&w, SS_REC_CLASS_PERSON | SS_REC_CLASS_VEHICLE, 88);
        else if (i == 1) ss_recw_detection(&w, SS_REC_CLASS_PERSON, 61);
    }
    if (wout) *wout = w;
    if (!aligned) { printf("  writes not aligned\n"); return -2; }
    int r = ss_recfs_end(&w, &c->ix, out);
    if (r != 0 && getenv("RECFS_DEBUG")) printf("  dbg: end failed, failed %d writes %u\n", w.failed, w.writes);
    return r;
}

/* the AVCC bytes of frames from..from+n-1, as they should be in the mdat */
static uint8_t *expected_payload(uint32_t from, uint32_t n, uint64_t *len)
{
    uint64_t total = 0;
    for (uint32_t i = 0; i < n; i++) total += 4 + 1 + frame_payload(from + i);
    uint8_t *p = malloc(total);
    uint64_t at = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t l = gen_frame(g_frame, from + i);
        uint32_t pos = 0, nl;
        const uint8_t *nal;
        while (ss_h264_next_nal(g_frame, l, &pos, &nal, &nl)) {
            uint8_t t = nal[0] & 0x1f;
            if (t == 7 || t == 8) continue;
            p[at++] = (uint8_t)(nl >> 24); p[at++] = (uint8_t)(nl >> 16); p[at++] = (uint8_t)(nl >> 8); p[at++] = (uint8_t)nl;
            memcpy(p + at, nal, nl);
            at += nl;
        }
    }
    *len = at;
    return p;
}

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

/* reads a whole file off the disk */
static uint8_t *slurp(cam_t *c, const char *path, uint32_t *len)
{
    uint32_t sz = 0;
    if (c->ops.size(c->ops.ctx, path, &sz) != 0) return NULL;
    void *fd = c->ops.open(c->ops.ctx, path, "r");
    if (!fd) return NULL;
    uint8_t *p = malloc(sz + 1);
    int n = c->ops.read(c->ops.ctx, fd, p, sz);
    c->ops.close(c->ops.ctx, fd);
    if (n != (int)sz) { free(p); return NULL; }
    *len = sz;
    return p;
}

/* the top level boxes of a file: names into `order` (4 letters each), false when they do not add up */
static bool boxes(const uint8_t *p, uint32_t len, char *order, size_t order_len)
{
    uint32_t at = 0;
    order[0] = '\0';
    while (at + 8 <= len) {
        uint32_t sz = be32(p + at);
        if (sz < 8 || at + sz > len) return false;
        strncat(order, (const char *)p + at + 4, 4 < order_len - strlen(order) - 1 ? 4 : 0);
        at += sz;
    }
    return at == len;
}

/* the upload made from the card, as ss_rec_glue.c sends it */
static uint8_t *upload_bytes(cam_t *c, const ss_reckey_t *k, uint32_t *len)
{
    if (!ss_recfs_load_track(&c->ops, k, &c->track, scratch, sizeof(scratch))) return NULL;
    uint32_t hs = ss_recmp4_faststart_head_size(&c->track);
    uint8_t *head = malloc(hs);
    ss_recsrc_t src;
    if (ss_recsrc_open(&src, &c->ops, k, &c->track, head, hs) != 0) { free(head); return NULL; }
    uint8_t *out = malloc(src.total);
    uint32_t got = 0;
    int n;
    while ((n = ss_recsrc_read(&src, out + got, 8192)) > 0) got += (uint32_t)n;
    ss_recsrc_close(&src);
    free(head);
    if (n < 0 || got != src.total) { free(out); return NULL; }
    *len = got;
    return out;
}

/* ---------- 1. writing ---------- */

static void test_write(bool exfat)
{
    printf("== Writing a recording (%s) ==\n", exfat ? "exFAT" : "FAT32");
    cam_t c;
    IT("a fresh card gets a journal");
    EXPECT(cam_new(&c, 96, exfat));
    ss_recboot_t b;
    EXPECT(cam_boot(&c, &b) == 0 && b.new_card && c.ix.card_id == 0xc0ffee00u);
    IT("a 30 s recording: 900 frames, written in whole 32 KB blocks");
    ss_reckey_t k = { 1796181322u, 0xa3f1, 1 };
    ss_recent_t e;
    ss_recw_t w;
    uint64_t sw0 = c.d.sector_writes;
    EXPECT(cam_record(&c, &k, 0, 900, &e, &w) == 0);
    EXPECT(e.duration_ms == 900 * 33 && e.width == 1280 && e.height == 720 && e.classes == 3 && e.peak_pct == 88);
    uint64_t exp_len;
    uint8_t *exp = expected_payload(0, 900, &exp_len);
    printf("  %.1f MB of frames in %u writes (%.0f KB each), %llu sector writes\n", exp_len / 1048576.0, w.writes,
           exp_len / 1024.0 / w.writes, (unsigned long long)(c.d.sector_writes - sw0));
    EXPECT(w.writes >= exp_len / (SS_RECW_FLUSH_AT + SS_RECW_ALIGN) && w.writes <= 30 + exp_len / SS_RECW_FLUSH_AT + 3);
    IT("the card file: ftyp, mdat, moov; the mdat holds exactly the frames");
    char mp4[64], idx[64];
    ss_reckey_paths(&k, NULL, mp4, idx, sizeof(mp4));
    uint32_t len = 0;
    uint8_t *f = slurp(&c, mp4, &len);
    char order[64];
    EXPECT(f && boxes(f, len, order, sizeof(order)) && strcmp(order, "ftypmdatmoov") == 0);
    EXPECT(f && be32(f + 32) == 8 + exp_len && memcmp(f + 40, exp, exp_len) == 0);
    IT("the side file: a header and 8 bytes a frame, plus the detections");
    uint32_t ilen = 0;
    uint8_t *ib = slurp(&c, idx, &ilen);
    EXPECT(ib && ilen == 512 + 900 * 8 + 2 * 8);
    free(ib);
    IT("the upload: ftyp, moov, mdat, the same size, the same frames");
    uint32_t ulen = 0;
    uint8_t *u = upload_bytes(&c, &k, &ulen);
    EXPECT(u && ulen == len && ulen == e.bytes && boxes(u, ulen, order, sizeof(order)) && strcmp(order, "ftypmoovmdat") == 0);
    uint32_t ms = ss_recmp4_moov_size(&c.track);
    EXPECT(u && memcmp(u + 32 + ms + 8, exp, exp_len) == 0);
    IT("the journal says it is closed, with its facts");
    ss_recindex_t ix2;
    ss_recindex_init(&ix2, NULL, 0, grow);
    ss_recj_load_t st;
    EXPECT(ss_recj_load(&c.ops, &ix2, scratch, sizeof(scratch), &st) == 0 && st.found && st.bad == 0 && ix2.count == 1 &&
           ix2.e[0].flags == 0 && ix2.e[0].bytes == e.bytes && ix2.e[0].duration_ms == e.duration_ms && ix2.card_id == 0xc0ffee00u);
    free(ix2.e);
    free(f);
    free(u);
    free(exp);
    cam_free(&c);
}

/* ---------- 2. power cuts ---------- */

typedef struct { uint32_t none, whole, cut, gone, bad, lost_cluster; uint32_t max_lost_frames; uint32_t points; } cut_stats_t;

static void power_cut_run(bool exfat, uint32_t frames, uint32_t points, cut_stats_t *st)
{
    /* how many sector writes the whole thing takes */
    cam_t c;
    cam_new(&c, 64, exfat);
    cam_boot(&c, NULL);
    ss_reckey_t k0 = { 1796181000u, 0xa3f1, 1 };
    ss_recent_t e;
    cam_record(&c, &k0, 0, 60, &e, NULL);            /* one recording already on the card */
    uint64_t from = c.d.sector_writes;
    ss_reckey_t k = { 1796181322u, 0xa3f1, 2 };
    cam_record(&c, &k, 300, frames, &e, NULL);
    uint64_t to = c.d.sector_writes;
    cam_free(&c);
    uint64_t exp_len;
    uint8_t *exp = expected_payload(300, frames, &exp_len);
    memset(st, 0, sizeof(*st));
    if (points == 0) points = (uint32_t)(to - from - 1);   /* every sector write */
    st->points = points + 1;
    uint32_t last_recovered = 0;
    for (uint32_t p = 0; p <= points; p++) {
        uint64_t cut = from + 1 + (to - from - 1) * p / points;
        if (getenv("RECFS_CUT_AT") && cut - from != (uint64_t)atoi(getenv("RECFS_CUT_AT"))) continue;
        cam_new(&c, 64, exfat);
        cam_boot(&c, NULL);
        cam_record(&c, &k0, 0, 60, &e, NULL);
        c.d.cut_at = cut;
        g_frames_at_cut = -1;
        cam_record(&c, &k, 300, frames, &e, NULL);
        int64_t at_cut = g_frames_at_cut < 0 ? frames : g_frames_at_cut;
        if (!c.d.cut_done) { st->bad++; cam_free(&c); continue; }
        uint8_t *img = c.d.cut_image;
        c.d.cut_image = NULL;
        uint32_t sectors = c.d.sectors;
        cam_free(&c);
        /* the camera starts again on the card as the cut left it */
        cam_t r;
        if (!cam_from_image(&r, img, sectors, exfat)) { st->bad++; free(img); printf("  cut at %llu: the card does not open\n", (unsigned long long)cut); continue; }
        free(img);
        /* FileX's own media check, with the card as FileX opened it (the fault tolerance's log
         * replayed): the FAT, the directories and every file agree */
        unsigned long chk = fxdisk_check(&r.d);
        /* exFAT: a cut can leave one cluster marked used by no file (FileX's code 4, lost
         * cluster): space, not data; counted, and everything else must still hold */
        bool lost = chk == FX_LOST_CLUSTER_ERROR;
        if (lost) { st->lost_cluster++; chk = 0; }
        if (chk != 0) {
            st->bad++;
            printf("  cut at sector write %llu: FileX's media check finds the card damaged (%lx)\n", (unsigned long long)(cut - from), chk);
            cam_free(&r);
            continue;
        }
        ss_recboot_t b;
        if (cam_boot(&r, &b) != 0) { st->bad++; cam_free(&r); continue; }
        /* the first recording is untouched */
        int32_t i0 = ss_recindex_find(&r.ix, &k0);
        bool ok = i0 >= 0 && r.ix.e[i0].flags == 0;
        int32_t i = ss_recindex_find(&r.ix, &k);
        uint32_t got = 0;
        if (i < 0) {
            st->none++;                                   /* cut before its OPEN reached the card */
        } else if (r.ix.e[i].flags & SS_RECE_GONE) {
            st->gone++;
            char mp4[64];
            ss_reckey_paths(&k, NULL, mp4, NULL, sizeof(mp4));
            uint32_t sz;
            ok = ok && r.ops.size(r.ops.ctx, mp4, &sz) != 0;   /* its files are removed */
        } else {
            ok = ok && !(r.ix.e[i].flags & SS_RECE_OPEN);
            if (r.ix.e[i].flags & SS_RECE_CUT) st->cut++; else st->whole++;
            /* what is kept plays: whole boxes, the frames exactly as recorded, an upload made from it */
            uint32_t ulen = 0;
            uint8_t *u = upload_bytes(&r, &k, &ulen);
            got = r.track.count;
            char order[64];
            ok = ok && u && boxes(u, ulen, order, sizeof(order)) && strcmp(order, "ftypmoovmdat") == 0 && ulen == r.ix.e[i].bytes;
            uint32_t ms = ss_recmp4_moov_size(&r.track);
            ok = ok && u && r.track.payload <= exp_len && memcmp(u + 32 + ms + 8, exp, r.track.payload) == 0;
            char mp4[64];
            ss_reckey_paths(&k, NULL, mp4, NULL, sizeof(mp4));
            uint32_t clen = 0;
            uint8_t *cf = slurp(&r, mp4, &clen);
            ok = ok && cf && boxes(cf, clen, order, sizeof(order)) && strcmp(order, "ftypmdatmoov") == 0;
            if (getenv("RECFS_DEBUG")) {
                char o1[64] = "", o2[64] = "";
                bool b1 = u && boxes(u, ulen, o1, sizeof(o1)), b2 = cf && boxes(cf, clen, o2, sizeof(o2));
                printf("  dbg cut %llu: flags %02x ulen %u bytes %u payload %llu upload %d %s card %d %s len %u same %d\n",
                       (unsigned long long)(cut - from), r.ix.e[i].flags, ulen, r.ix.e[i].bytes, (unsigned long long)r.track.payload,
                       b1, o1, b2, o2, clen, u ? memcmp(u + 32 + ms + 8, exp, r.track.payload) == 0 : -1);
            }
            free(cf);
            free(u);
            if (at_cut - (int64_t)got > (int64_t)st->max_lost_frames) st->max_lost_frames = (uint32_t)(at_cut - got);
            if (getenv("RECFS_VERBOSE")) printf("  cut %llu/%llu: kept %u of %lld frames\n", (unsigned long long)(cut - from), (unsigned long long)(to - from), got, (long long)at_cut);
            if (got + 30 < last_recovered) ok = false;    /* a later cut never keeps much less */
            last_recovered = got;
        }
        /* a second start finds nothing to do, and the card takes a new recording */
        const char *why = ok ? NULL : "the recording kept";
        ss_recboot_t b2;
        if (ok && !(cam_boot(&r, &b2) == 0 && b2.recovered == 0 && b2.dropped == 0 && b2.whole == 0 && b2.load.bad == 0)) {
            ok = false;
            why = "the second start";
        }
        ss_reckey_t k3 = { 1796182000u, 0xbeef, 1 };
        if (ok && cam_record(&r, &k3, 0, 45, &e, NULL) != 0) { ok = false; why = "a new recording after it"; }
        unsigned long chk2 = ok ? fxdisk_check(&r.d) : 0;
        if (lost && chk2 == FX_LOST_CLUSTER_ERROR) chk2 = 0;
        if (chk2 != 0) { ok = false; why = "FileX's media check after the new recording"; if (getenv("RECFS_DEBUG")) printf("  dbg check %lx\n", chk2); }
        if (!ok) { st->bad++; printf("  cut at sector write %llu of %llu: not right (kept %u frames): %s\n",
                                     (unsigned long long)(cut - from), (unsigned long long)(to - from), got, why); }
        cam_free(&r);
    }
    free(exp);
}

static void test_power_cuts(bool exfat)
{
    printf("== Power cuts while recording (%s) ==\n", exfat ? "exFAT" : "FAT32");
    cut_stats_t st;
    IT("a cut at any sector write: the card opens, the recording plays up to the cut or is reported gone");
    /* RECFS_CUTS=0: a cut at every single sector write (about 4,400 to 5,200 each; about an hour) */
    uint32_t points = 240;
    if (getenv("RECFS_CUTS")) points = (uint32_t)atoi(getenv("RECFS_CUTS"));
    power_cut_run(exfat, 450, points, &st);
    printf("  %u cuts across a 15 s recording: %u before it began, %u whole, %u cut short and recovered, %u gone; "
           "at most %u frames (%.1f s) handed to the writer were lost at a cut\n", st.points, st.none, st.whole, st.cut, st.gone, st.max_lost_frames, st.max_lost_frames / 30.0);
    if (st.lost_cluster) printf("  %u cuts left one cluster marked used by no file (space only; FileX's media check, lost cluster)\n", st.lost_cluster);
    EXPECT(st.bad == 0);
    EXPECT(st.cut > st.points * 6 / 10);
    EXPECT(st.whole > 0);
    EXPECT(st.max_lost_frames <= 30 + 15);   /* a second (the block flush) and a 32 KB block */
}

/* ---------- 3. the journal ---------- */

static void test_journal(bool exfat)
{
    printf("== The journal on the card (%s) ==\n", exfat ? "exFAT" : "FAT32");
    cam_t c;
    cam_new(&c, 64, exfat);
    cam_boot(&c, NULL);
    ss_recent_t e;
    IT("recordings, acknowledgements and gones survive a restart");
    for (uint16_t i = 0; i < 40; i++) {
        ss_reckey_t k = { 1796181000u + i * 20u, 0x1111, i };
        EXPECT(cam_record(&c, &k, 0, 31, &e, NULL) == 0);
    }
    ss_rec_sent_t sent;
    cJSON *root = cJSON_CreateObject();
    ss_recindex_add_to_upload(&c.ix, root, &sent);
    cJSON_Delete(root);
    static uint8_t jr[2 * SS_REC_REPORT_MAX * SS_RECJ_BYTES];
    uint32_t nj = ss_recindex_confirm(&c.ix, &sent, jr, 2 * SS_REC_REPORT_MAX);
    EXPECT(nj == 40 && ss_recj_append(&c.ops, jr, nj) == 0);
    ss_reckey_t g = { 1796181000u, 0x1111, 0 };
    ss_recfs_gone(&c.ops, &c.ix, &g, SS_RECGONE_MISSING);
    ss_recindex_t ix2;
    ss_recindex_init(&ix2, NULL, 0, grow);
    ss_recj_load_t st;
    EXPECT(ss_recj_load(&c.ops, &ix2, scratch, sizeof(scratch), &st) == 0 && st.records == 1 + 40 * 2 + 40 + 1 && st.bad == 0);
    ss_recspan_t sp;
    ss_recindex_span(&ix2, &sp);
    EXPECT(sp.count == 39 && sp.unreported == 0 && sp.gone_unreported == 1 && sp.oldest == 1796181020u);
    IT("rewritten in one go, the same index");
    EXPECT(ss_recj_rewrite(&c.ops, &ix2, scratch, sizeof(scratch)) == 0);
    ss_recindex_t ix3;
    ss_recindex_init(&ix3, NULL, 0, grow);
    EXPECT(ss_recj_load(&c.ops, &ix3, scratch, sizeof(scratch), &st) == 0 && st.records == 1 + 40 && st.bad == 0);
    ss_recspan_t sp3;
    ss_recindex_span(&ix3, &sp3);
    EXPECT(sp3.count == sp.count && sp3.gone_unreported == 1 && sp3.unreported == 0 && ix3.card_id == 0xc0ffee00u);
    IT("a cut during the rewrite leaves the old journal or the new one, never neither");
    uint64_t from = c.d.sector_writes;
    ss_recj_rewrite(&c.ops, &ix2, scratch, sizeof(scratch));
    uint64_t to = c.d.sector_writes;
    uint8_t *img0 = malloc((size_t)c.d.sectors * 512u);
    uint32_t sectors = c.d.sectors;
    bool ok = true;
    /* re-run from a copy of the card before the rewrite, cut at every sector write of it */
    cam_free(&c);
    for (uint64_t cut = 1; cut <= to - from && ok; cut++) {
        cam_t r;
        cam_new(&r, 64, exfat);
        cam_boot(&r, NULL);
        for (uint16_t i = 0; i < 40; i++) {
            ss_reckey_t k = { 1796181000u + i * 20u, 0x1111, i };
            cam_record(&r, &k, 0, 31, &e, NULL);
        }
        ss_recj_append(&r.ops, jr, nj);
        ss_recfs_gone(&r.ops, &r.ix, &g, SS_RECGONE_MISSING);
        r.d.cut_at = r.d.sector_writes + cut;
        ss_recj_rewrite(&r.ops, &ix2, scratch, sizeof(scratch));
        if (!r.d.cut_done) { cam_free(&r); continue; }
        memcpy(img0, r.d.cut_image, (size_t)sectors * 512u);
        cam_free(&r);
        cam_t a;
        if (!cam_from_image(&a, img0, sectors, exfat)) { ok = false; break; }
        ss_recspan_t s4;
        ok = cam_boot(&a, NULL) == 0;
        ss_recindex_span(&a.ix, &s4);
        ok = ok && s4.count == 39 && s4.unreported == 0 && s4.gone_unreported == 1;
        if (!ok) printf("  cut at rewrite sector write %llu: count %u\n", (unsigned long long)cut, s4.count);
        cam_free(&a);
    }
    EXPECT(ok);
    printf("  the rewrite cut at each of its %llu sector writes: the index always came back whole\n", (unsigned long long)(to - from));
    free(img0);
    IT("a damaged record is skipped and the journal rewritten");
    cam_new(&c, 64, exfat);
    cam_boot(&c, NULL);
    for (uint16_t i = 0; i < 3; i++) {
        ss_reckey_t k = { 1796181000u + i * 20u, 0x2222, i };
        cam_record(&c, &k, 0, 31, &e, NULL);
    }
    {
        uint8_t junk[SS_RECJ_BYTES];
        memset(junk, 0x5a, sizeof(junk));
        ss_recj_append(&c.ops, junk, 1);
        uint8_t part[20] = { 0 };
        void *fd = c.ops.open(c.ops.ctx, SS_REC_JOURNAL, "a");
        c.ops.write(c.ops.ctx, fd, part, sizeof(part));
        c.ops.close(c.ops.ctx, fd);
    }
    ss_recboot_t b;
    EXPECT(cam_boot(&c, &b) == 0 && b.load.bad == 1 && b.load.rewrite && b.rewritten && ss_recindex_live(&c.ix) == 3);
    EXPECT(cam_boot(&c, &b) == 0 && b.load.bad == 0 && !b.load.rewrite && ss_recindex_live(&c.ix) == 3);
    free(ix2.e);
    free(ix3.e);
    cam_free(&c);
}

/* ---------- 4. making room ---------- */

static void test_room(bool exfat)
{
    printf("== The card full: the oldest overwritten (%s) ==\n", exfat ? "exFAT" : "FAT32");
    cam_t c;
    cam_new(&c, 64, exfat);
    cam_boot(&c, NULL);
    ss_recent_t e;
    uint64_t total = 0, free_b = 0;
    c.ops.space(c.ops.ctx, &total, &free_b);
    const uint64_t keep = 12u * 1024u * 1024u;
    IT("recording on and on keeps the free space, removing the oldest first");
    uint32_t made = 0, removed = 0;
    bool order_ok = true, free_ok = true;
    for (uint16_t i = 0; i < 60; i++) {
        int r = ss_recfs_make_room(&c.ops, &c.ix, keep + 3u * 1024u * 1024u, NULL);
        if (r < 0) break;
        removed += (uint32_t)r;
        ss_reckey_t k = { 1796181000u + i * 60u, 0x3333, i };
        if (cam_record(&c, &k, 0, 300, &e, NULL) != 0) break;
        made++;
        c.ops.space(c.ops.ctx, &total, &free_b);
        if (free_b < keep) free_ok = false;
        /* every recording kept is newer than every one removed */
        uint32_t oldest_kept = 0xffffffffu, newest_gone = 0;
        for (uint32_t j = 0; j < c.ix.count; j++) {
            if (c.ix.e[j].flags & SS_RECE_GONE) { if (c.ix.e[j].start > newest_gone) newest_gone = c.ix.e[j].start; }
            else if (c.ix.e[j].start < oldest_kept) oldest_kept = c.ix.e[j].start;
        }
        if (newest_gone && newest_gone > oldest_kept) order_ok = false;
    }
    printf("  %u recordings of 10 s (%.1f MB each) on a %llu MB card: %u overwritten, %u kept\n", made, e.bytes / 1048576.0,
           (unsigned long long)(total >> 20), removed, ss_recindex_live(&c.ix));
    EXPECT(made == 60 && removed > 20 && order_ok && free_ok);
    IT("after all that overwriting FileX's media check finds the card whole (no cluster lost)");
    EXPECT(fxdisk_check(&c.d) == 0);
    IT("a file made and removed 200 times gives back every cluster (FileX's exFAT delete with the fault tolerance, patched)");
    {
        uint64_t f0 = 0, f1 = 0;
        static uint8_t junk[40000];
        c.ops.space(c.ops.ctx, &total, &f0);
        for (int n = 0; n < 200; n++) {
            void *fd = c.ops.open(c.ops.ctx, "/rec/churn.bin", "w");
            if (fd) { (void)c.ops.write(c.ops.ctx, fd, junk, sizeof(junk)); c.ops.close(c.ops.ctx, fd); }
            (void)c.ops.remove(c.ops.ctx, "/rec/churn.bin");
        }
        c.ops.space(c.ops.ctx, &total, &f1);
        EXPECT(f1 == f0 && fxdisk_check(&c.d) == 0);
    }
    IT("the removed ones are reported gone, and their files are gone");
    cJSON *root = cJSON_CreateObject();
    ss_rec_sent_t sent;
    ss_recindex_add_to_upload(&c.ix, root, &sent);
    EXPECT(cJSON_GetArraySize(cJSON_GetObjectItem(root, "recordings_gone")) == (int)(removed < 50 ? removed : 50));
    cJSON_Delete(root);
    ss_reckey_t first = { 1796181000u, 0x3333, 0 };
    char mp4[64];
    ss_reckey_paths(&first, NULL, mp4, NULL, sizeof(mp4));
    uint32_t sz;
    EXPECT(c.ops.size(c.ops.ctx, mp4, &sz) != 0);
    IT("the one being uploaded is never removed");
    int32_t o = ss_recindex_oldest(&c.ix, NULL);
    ss_reckey_t pin = { c.ix.e[o].start, c.ix.e[o].tag, c.ix.e[o].seq };
    c.ops.space(c.ops.ctx, &total, &free_b);
    EXPECT(ss_recfs_make_room(&c.ops, &c.ix, free_b + 1, &pin) == 1);
    int32_t pi = ss_recindex_find(&c.ix, &pin);
    EXPECT(pi >= 0 && !(c.ix.e[pi].flags & SS_RECE_GONE));
    IT("a card full of other files: nothing more can be removed");
    EXPECT(ss_recfs_make_room(&c.ops, &c.ix, total, &pin) == -1);
    IT("the reserve: 5% of the card, at least 64 MB");
    EXPECT(ss_recfs_reserve(128ull << 30) == (128ull << 30) / 20 && ss_recfs_reserve(512ull << 20) == 64ull << 20);
    cam_free(&c);
}

/* ---------- 5. the card check, card swaps, the index's limit ---------- */

static void test_card(bool exfat)
{
    printf("== The card: check, worn out, failing, swapped (%s) ==\n", exfat ? "exFAT" : "FAT32");
    cam_t c;
    cam_new(&c, 64, exfat);
    IT("a good card");
    EXPECT(ss_recfs_probe(&c.ops, scratch, sizeof(scratch)) == SS_SD_OK);
    uint32_t sz;
    EXPECT(c.ops.size(c.ops.ctx, SS_REC_DIR "/probe.tmp", &sz) != 0);
    IT("a card that refuses writes (worn out): read only");
    c.d.write_protect = true;
    EXPECT(ss_recfs_probe(&c.ops, scratch, sizeof(scratch)) == SS_SD_READ_ONLY);
    IT("a card that cannot be read: error");
    c.d.write_protect = false;
    c.d.fail_reads = true;
    ss_sd_status_t s = ss_recfs_probe(&c.ops, scratch, sizeof(scratch));
    EXPECT(s == SS_SD_ERROR || s == SS_SD_READ_ONLY);
    c.d.fail_reads = false;
    cam_free(&c);

    IT("a write failing mid-recording keeps what reached the card");
    cam_new(&c, 64, exfat);
    cam_boot(&c, NULL);
    ss_reckey_t k = { 1796181322u, 0x4444, 1 };
    ss_recw_t w;
    c.track.width = 1280; c.track.height = 720; c.track.created_unix = k.start;
    uint32_t len = gen_frame(g_frame, 0);
    ss_rectrack_set_params(&c.track, g_frame, len);
    EXPECT(ss_recfs_begin(&w, &c.ops, &c.ix, &k, &c.track, stage, sizeof(stage)) == 0);
    for (uint32_t i = 0; i < 300; i++) {
        if (i == 200) c.d.write_protect = true;
        len = gen_frame(g_frame, i);
        if (ss_recw_frame(&w, g_frame, len, i * 33u, i % 30 == 0) < 0) break;
    }
    c.d.write_protect = false;   /* the card answers again (a glitch) */
    ss_recent_t e;
    EXPECT(ss_recfs_end(&w, &c.ix, &e) == 0 && (e.flags & SS_RECE_CUT) && e.duration_ms > 3000 && e.duration_ms < 200 * 33);
    cam_free(&c);

    IT("card swap: each card brings its own index and id");
    cam_t a, b;
    cam_new(&a, 64, exfat);
    cam_new(&b, 64, !exfat);
    ss_recfs_boot(&a.ops, &a.ix, 0xaaaa0001u, &a.track, scratch, sizeof(scratch), NULL);
    ss_recfs_boot(&b.ops, &b.ix, 0xbbbb0002u, &b.track, scratch, sizeof(scratch), NULL);
    ss_reckey_t ka = { 1796181000u, 0x5555, 1 }, kb = { 1796181500u, 0x5555, 2 };
    EXPECT(cam_record(&a, &ka, 0, 31, &e, NULL) == 0 && cam_record(&b, &kb, 0, 31, &e, NULL) == 0);
    ss_recindex_t ix;
    ss_recindex_init(&ix, NULL, 0, grow);
    ss_recboot_t bt;
    EXPECT(ss_recfs_boot(&b.ops, &ix, 0x1, &b.track, scratch, sizeof(scratch), &bt) == 0 && !bt.new_card &&
           ix.card_id == 0xbbbb0002u && ss_recindex_find(&ix, &kb) >= 0 && ss_recindex_find(&ix, &ka) < 0);
    EXPECT(ss_recfs_boot(&a.ops, &ix, 0x1, &a.track, scratch, sizeof(scratch), &bt) == 0 &&
           ix.card_id == 0xaaaa0001u && ss_recindex_find(&ix, &ka) >= 0 && ss_recindex_find(&ix, &kb) < 0);
    free(ix.e);
    cam_free(&a);
    cam_free(&b);
}

/* ---------- 6. a real H.264 stream (for rec_mp4.sh) ---------- */

typedef struct { const uint8_t *p; uint32_t n; bool key; } au_t;

static int split_frames(const uint8_t *s, uint32_t len, au_t *out, int max)
{
    int n = 0;
    uint32_t i = 0, cur = 0;
    bool open = false, has_vcl = false, key = false;
    for (;;) {
        uint32_t j = i;
        while (j + 4 <= len && !(s[j] == 0 && s[j + 1] == 0 && s[j + 2] == 1)) j++;
        bool end = j + 4 > len;
        uint32_t sc = end ? len : ((j > 0 && s[j - 1] == 0) ? j - 1 : j);
        uint8_t t = end ? 0 : (s[j + 3] & 0x1f);
        bool vcl = !end && (t == 1 || t == 5);
        bool mb0 = vcl && (s[j + 4] & 0x80);
        if (has_vcl && (end || !vcl || mb0)) {
            if (n < max) { out[n].p = s + cur; out[n].n = sc - cur; out[n].key = key; n++; }
            open = has_vcl = key = false;
        }
        if (end) break;
        if (!open) { cur = sc; open = true; }
        if (vcl) { has_vcl = true; if (t == 5) key = true; }
        i = j + 3;
    }
    return n;
}

/* the camera's path: the stream into the recorder's queue (hub callback), the writer task taking
 * decided frames into files, detections from the detect loop once a second while someone is in view */
static int real_stream(const char *path, const char *dir)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("  cannot open %s\n", path); return -1; }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *s = malloc((size_t)len);
    if (fread(s, 1, (size_t)len, f) != (size_t)len) { fclose(f); free(s); return -1; }
    fclose(f);
    static au_t au[8000];
    int n = split_frames(s, (uint32_t)len, au, 8000);
    printf("== Recording a real H.264 stream (%d frames) on exFAT ==\n", n);

    cam_t c;
    cam_new(&c, 256, true);
    cam_boot(&c, NULL);
    uint32_t cap = 8u * 1024u * 1024u;
    uint8_t *arena = malloc(cap);
    static ss_recq_entry_t tab[2048];
    ss_recq_t q;
    ss_recq_init(&q, arena, cap, tab, 2048);
    /* pre 2 s, post 5 s, max 30 s (so the stream's 60 s gives a roll) */
    ss_recq_config(&q, 2000, 5000, 30000, SS_REC_FILE_MAX_BYTES);
    ss_recq_set_wanted(&q, true);
    ss_recw_t w;
    uint16_t open_file = 0;
    uint32_t file_first_ts = 0;
    int files = 0;
    FILE *man = NULL;
    char mpath[512];
    snprintf(mpath, sizeof(mpath), "%s/manifest.txt", dir);
    man = fopen(mpath, "w");
    ss_reckey_t keys[8];
    uint32_t first_frame[8], frame_count[8];
    int frame_index_of_ts[8000];
    (void)frame_index_of_ts;
    int cut_at_frame = -1;
    for (int i = 0; i < n; i++) {
        uint32_t ts = 100000u + (uint32_t)((uint64_t)i * 1000u / 30u);
        /* someone walks in at 8 s and stays in view until 44 s: a detection each second */
        if (((i >= 240 && i <= 1320) || (i >= 1560 && i <= 1700)) && i % 30 == 15) ss_recq_detect(&q, ts, (i < 900) ? SS_REC_CLASS_PERSON : SS_REC_CLASS_VEHICLE, (uint8_t)(60 + i % 30));
        ss_recq_push(&q, au[i].p, au[i].n, ts, au[i].key);
        /* the writer task */
        uint16_t nd = q.decided;
        for (uint16_t k = 0; k < nd; k++) {
            const ss_recq_entry_t *e = ss_recq_peek(&q, k);
            if (e->file == SS_RECQ_DISCARD) continue;
            if (e->file != open_file) {
                if (open_file) {
                    ss_recent_t facts;
                    if (ss_recfs_end(&w, &c.ix, &facts) != 0) printf("  close failed\n");
                    files++;
                }
                const ss_recq_file_t *qf = ss_recq_file(&q, e->file);
                file_first_ts = qf->first_ts_ms;
                keys[files].start = 1796181322u + (file_first_ts - 100000u) / 1000u;
                keys[files].tag = 0xa3f1;
                keys[files].seq = (uint16_t)(files + 1);
                first_frame[files] = (uint32_t)(((uint64_t)(file_first_ts - 100000u) * 30u + 999u) / 1000u);
                frame_count[files] = 0;
                c.track.width = 1280; c.track.height = 720; c.track.created_unix = keys[files].start;
                ss_rectrack_set_params(&c.track, q.arena + e->off, e->size);
                if (ss_recfs_begin(&w, &c.ops, &c.ix, &keys[files], &c.track, stage, sizeof(stage)) != 0) { printf("  begin failed\n"); return -1; }
                open_file = e->file;
            }
            if (ss_recw_frame(&w, q.arena + e->off, e->size, e->ts_ms - file_first_ts, e->key) < 0) { printf("  write failed\n"); return -1; }
            const ss_recq_file_t *qf = ss_recq_file(&q, e->file);
            if (qf) ss_recw_detection(&w, qf->classes, qf->peak_pct);
            frame_count[files]++;
        }
        ss_recq_release(&q, nd);
        if (open_file && i % 30 == 0 && ss_recw_flush_blocks(&w) < 0) printf("  block flush failed\n");   /* once a second */
        if (open_file) {
            const ss_recq_file_t *qf = ss_recq_file(&q, open_file);
            if (qf && qf->closed && ss_recq_file_drained(&q, open_file)) {
                ss_recent_t facts;
                if (ss_recfs_end(&w, &c.ix, &facts) != 0) printf("  close failed\n");
                files++;
                open_file = 0;
            }
        }
        /* the third recording: a power cut 4 s into it (the card copied as it was) */
        if (files == 2 && open_file && frame_count[2] == 120 && cut_at_frame < 0) { c.d.cut_at = c.d.sector_writes + 1; cut_at_frame = i; }
    }
    (void)cut_at_frame;
    int rc = 0;
    for (int fi = 0; fi < files; fi++) {
        char id[32], mp4[64], out[600];
        ss_reckey_id(&keys[fi], id, sizeof(id));
        ss_reckey_paths(&keys[fi], NULL, mp4, NULL, sizeof(mp4));
        int32_t ie = ss_recindex_find(&c.ix, &keys[fi]);
        snprintf(out, sizeof(out), "%s/rec%d_card.mp4", dir, fi + 1);
        if (!fxdisk_export(&c.d, mp4, out)) rc = -1;
        uint32_t ulen = 0;
        uint8_t *u = upload_bytes(&c, &keys[fi], &ulen);
        snprintf(out, sizeof(out), "%s/rec%d_upload.mp4", dir, fi + 1);
        FILE *uf = fopen(out, "wb");
        if (!u || !uf || fwrite(u, 1, ulen, uf) != ulen) rc = -1;
        if (uf) fclose(uf);
        free(u);
        printf("  rec%d %s: frames %u to %u of the stream, %.2f s, %.2f MB, classes %u, peak %u%%\n", fi + 1, id, first_frame[fi],
               first_frame[fi] + frame_count[fi] - 1, c.ix.e[ie].duration_ms / 1000.0, c.ix.e[ie].bytes / 1048576.0,
               c.ix.e[ie].classes, c.ix.e[ie].peak_pct);
        if (man) fprintf(man, "rec%d %u %u %.3f\n", fi + 1, first_frame[fi], frame_count[fi], c.ix.e[ie].duration_ms / 1000.0);
    }
    /* the recording that was cut: start the camera on the copy and send what it kept */
    if (c.d.cut_done) {
        cam_t r;
        cam_from_image(&r, c.d.cut_image, c.d.sectors, true);
        ss_recboot_t b;
        cam_boot(&r, &b);
        int32_t ie = ss_recindex_find(&r.ix, &keys[2]);
        if (ie < 0 || !(r.ix.e[ie].flags & SS_RECE_CUT) || b.recovered != 1) { printf("  the cut recording was not recovered\n"); rc = -1; }
        else {
            char mp4[64], out[600];
            ss_reckey_paths(&keys[2], NULL, mp4, NULL, sizeof(mp4));
            snprintf(out, sizeof(out), "%s/cut_card.mp4", dir);
            fxdisk_export(&r.d, mp4, out);
            uint32_t ulen = 0;
            uint8_t *u = upload_bytes(&r, &keys[2], &ulen);
            snprintf(out, sizeof(out), "%s/cut_upload.mp4", dir);
            FILE *uf = fopen(out, "wb");
            if (!u || !uf || fwrite(u, 1, ulen, uf) != ulen) rc = -1;
            if (uf) fclose(uf);
            printf("  cut: the third recording, cut by a power cut 4 s in, recovered with %u frames, %.2f s, %.2f MB\n",
                   r.track.count, r.ix.e[ie].duration_ms / 1000.0, ulen / 1048576.0);
            if (man) fprintf(man, "cut %u %u %.3f\n", first_frame[2], r.track.count, r.ix.e[ie].duration_ms / 1000.0);
            free(u);
        }
        cam_free(&r);
    }
    if (man) fclose(man);
    printf("  dropped frames: %u (the writer never fell behind)\n", q.dropped);
    if (q.dropped) rc = -1;
    free(arena);
    free(s);
    cam_free(&c);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc >= 3) {
        IT("a real stream recorded, uploaded, cut and recovered");
        EXPECT(real_stream(argv[1], argv[2]) == 0);
    } else {
        for (int fs = 0; fs < 2; fs++) {
            bool exfat = fs == 1;
            if (getenv("RECFS_ONLY_CUTS")) { test_power_cuts(exfat); continue; }
            test_write(exfat);
            test_power_cuts(exfat);
            test_journal(exfat);
            test_room(exfat);
            test_card(exfat);
        }
    }
    if (failures) {
        printf("%d of %d recording file checks FAILED\n", failures, checks);
        return 1;
    }
    printf("All %d recording file checks passed\n", checks);
    return 0;
}
