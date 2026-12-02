/**
 * @file ss_recfs.c
 * @brief SiteSentry fork (us-v4.3.1-13): Recording mode, the files on the SD card. Pure apart
 *        from the file calls it is given (ss_recfs_ops_t). See ss_recfs.h.
 */
#include "ss_recfs.h"
#include <string.h>
#include <stdio.h>

#define IDX_BATCH 256u      /* side file records written at once (2 KB) */

/* ---------- writing ---------- */

static int write_all(const ss_recfs_ops_t *o, void *fd, const void *buf, uint32_t n)
{
    if (n == 0) return 0;
    int r = o->write(o->ctx, fd, buf, n);
    return r == (int)n ? 0 : -1;
}

/* writes the side file records for the samples now wholly on the card */
static int write_idx(ss_recw_t *w, bool all)
{
    uint8_t rec[IDX_BATCH * SS_RECIDX_REC_BYTES];
    uint32_t n = 0;
    if (w->det_pending) {
        ss_recidx_detection_record(rec, w->det_classes, w->det_peak);
        n++;
        w->det_pending = false;
    }
    while (w->idx_done < w->track->count) {
        uint32_t i = w->idx_done;
        uint32_t sz = w->track->sample[i] & 0x7fffffffu;
        if (!all && SS_RECMP4_HEAD_BYTES + w->idx_payload + sz > w->written) break;
        ss_recidx_sample_record(rec + n * SS_RECIDX_REC_BYTES, sz, w->track->ts[i], (w->track->sample[i] & 0x80000000u) != 0);
        n++;
        w->idx_done++;
        w->idx_payload += sz;
        if (n == IDX_BATCH) {
            if (write_all(w->ops, w->idx, rec, n * SS_RECIDX_REC_BYTES) != 0) return -1;
            w->idx_bytes += n * SS_RECIDX_REC_BYTES;
            n = 0;
        }
    }
    if (n && write_all(w->ops, w->idx, rec, n * SS_RECIDX_REC_BYTES) != 0) return -1;
    w->idx_bytes += n * SS_RECIDX_REC_BYTES;
    return 0;
}

static int stage_write(ss_recw_t *w, uint32_t n)
{
    if (n == 0) return 0;
    if (write_all(w->ops, w->mp4, w->stage, n) != 0) { w->failed = true; return -1; }
    w->writes++;
    w->written += n;
    memmove(w->stage, w->stage + n, w->staged - n);
    w->staged -= n;
    if (write_idx(w, false) != 0) { w->failed = true; return -1; }
    return 0;
}

int ss_recw_flush(ss_recw_t *w, bool force)
{
    if (!w || w->failed) return -1;
    if (force) return stage_write(w, w->staged);
    if (w->staged < SS_RECW_FLUSH_AT) return 0;
    return stage_write(w, w->staged - (w->staged % SS_RECW_ALIGN));
}

int ss_recw_flush_blocks(ss_recw_t *w)
{
    if (!w || w->failed || !w->mp4) return -1;
    if (w->staged < SS_RECW_ALIGN) return 0;
    return stage_write(w, w->staged - (w->staged % SS_RECW_ALIGN));
}

/* the muxer's bytes into the staging buffer, written out in whole blocks when it fills */
static int stage_put(void *ctx, const void *p, size_t n)
{
    ss_recw_t *w = (ss_recw_t *)ctx;
    const uint8_t *b = (const uint8_t *)p;
    while (n) {
        if (w->failed) return -1;
        uint32_t room = w->stage_cap - w->staged;
        if (room == 0) {
            if (stage_write(w, w->staged - (w->staged % SS_RECW_ALIGN)) != 0) return -1;
            continue;
        }
        uint32_t k = n < room ? (uint32_t)n : room;
        memcpy(w->stage + w->staged, b, k);
        w->staged += k;
        b += k;
        n -= k;
    }
    return 0;
}

int ss_recw_open(ss_recw_t *w, const ss_recfs_ops_t *ops, const ss_reckey_t *key, ss_rectrack_t *track,
                 uint8_t *stage, uint32_t stage_cap)
{
    if (!w || !ops || !key || !track || !stage || stage_cap < SS_RECW_STAGE_MIN) return -1;
    memset(w, 0, sizeof(*w));
    w->ops = ops;
    w->key = *key;
    w->track = track;
    w->stage = stage;
    w->stage_cap = stage_cap;
    ss_rectrack_clear(track);
    char dir[SS_REC_PATH_MAX], mp4[SS_REC_PATH_MAX], idx[SS_REC_PATH_MAX];
    ss_reckey_paths(key, dir, mp4, idx, sizeof(dir));
    uint32_t sz;
    if (ops->size(ops->ctx, SS_REC_DIR, &sz) != 0) (void)ops->mkdir(ops->ctx, SS_REC_DIR);
    if (ops->size(ops->ctx, dir, &sz) != 0) (void)ops->mkdir(ops->ctx, dir);
    w->idx = ops->open(ops->ctx, idx, "w");
    if (!w->idx) return -1;
    uint8_t hdr[SS_RECIDX_HEADER_BYTES];
    ss_recidx_header(track, key->tag, key->seq, hdr);
    if (write_all(ops, w->idx, hdr, sizeof(hdr)) != 0) { ops->close(ops->ctx, w->idx); w->idx = NULL; return -1; }
    w->idx_bytes = SS_RECIDX_HEADER_BYTES;
    w->mp4 = ops->open(ops->ctx, mp4, "w");
    if (!w->mp4) { ops->close(ops->ctx, w->idx); w->idx = NULL; return -1; }
    /* ftyp and an mdat that runs to the end of the file until it is closed */
    ss_recmp4_ftyp(w->stage);
    ss_recmp4_mdat_header(w->stage + SS_RECMP4_FTYP_BYTES, 0);
    w->staged = SS_RECMP4_HEAD_BYTES;
    return 0;
}

int ss_recw_frame(ss_recw_t *w, const uint8_t *frame, uint32_t len, uint32_t ts_ms, bool key)
{
    if (!w || w->failed || !w->mp4) return -1;
    if (w->track->count >= w->track->cap) return -2;
    int64_t n = ss_recmp4_emit_avcc(frame, len, stage_put, w);
    if (n < 0) return -1;
    if (n == 0) return 1;
    if (!ss_rectrack_add(w->track, (uint32_t)n, ts_ms, key)) return -1;
    return ss_recw_flush(w, false);
}

void ss_recw_detection(ss_recw_t *w, uint8_t classes, uint8_t peak_pct)
{
    if (!w || !w->track) return;
    if ((w->track->classes | classes) == w->track->classes && peak_pct <= w->track->peak_pct) return;
    w->track->classes |= classes;
    if (peak_pct > w->track->peak_pct) w->track->peak_pct = peak_pct;
    w->det_classes = w->track->classes;
    w->det_peak = w->track->peak_pct;
    w->det_pending = true;
}

void ss_recw_abort(ss_recw_t *w)
{
    if (!w) return;
    if (w->mp4) w->ops->close(w->ops->ctx, w->mp4);
    if (w->idx) w->ops->close(w->ops->ctx, w->idx);
    w->mp4 = w->idx = NULL;
    w->failed = true;
}

int ss_recw_close(ss_recw_t *w, ss_recent_t *out)
{
    if (!w || !w->mp4) return -1;
    if (w->failed || stage_write(w, w->staged) != 0 || write_idx(w, true) != 0) { ss_recw_abort(w); return -1; }
    const ss_rectrack_t *t = w->track;
    if (t->count == 0) { ss_recw_abort(w); return -1; }
    /* the moov at the end, then the mdat's size: a cut between the two leaves a file that is
     * recovered (ss_recfs_recover) exactly as if it had been cut while recording */
    if (ss_recmp4_write_moov(t, SS_RECMP4_HEAD_BYTES, stage_put, w) != SS_MP4_OK || stage_write(w, w->staged) != 0) {
        ss_recw_abort(w);
        return -1;
    }
    uint8_t mh[8];
    ss_recmp4_mdat_header(mh, (uint32_t)(8u + t->payload));
    if (w->ops->seek(w->ops->ctx, w->mp4, SS_RECMP4_FTYP_BYTES) != 0 || write_all(w->ops, w->mp4, mh, 4) != 0) {
        ss_recw_abort(w);
        return -1;
    }
    int r1 = w->ops->close(w->ops->ctx, w->mp4);
    int r2 = w->ops->close(w->ops->ctx, w->idx);
    w->mp4 = w->idx = NULL;
    if (r1 != 0 || r2 != 0) { w->failed = true; return -1; }
    if (out) {
        memset(out, 0, sizeof(*out));
        out->start = w->key.start;
        out->tag = w->key.tag;
        out->seq = w->key.seq;
        out->duration_ms = ss_rectrack_duration_ms(t);
        out->bytes = (uint32_t)ss_recmp4_faststart_size(t);
        out->width = t->width;
        out->height = t->height;
        out->classes = t->classes;
        out->peak_pct = t->peak_pct;
    }
    return 0;
}

/* ---------- reading the side file ---------- */

static bool read_track(const ss_recfs_ops_t *ops, const char *idx_path, ss_rectrack_t *t, uint8_t *scratch, uint32_t cap,
                       uint16_t *tag, uint16_t *seq)
{
    void *fd = ops->open(ops->ctx, idx_path, "r");
    if (!fd) return false;
    bool ok = ops->read(ops->ctx, fd, scratch, SS_RECIDX_HEADER_BYTES) == (int)SS_RECIDX_HEADER_BYTES &&
              ss_recidx_read_header(scratch, t, tag, seq);
    uint32_t chunk = (cap / SS_RECIDX_REC_BYTES) * SS_RECIDX_REC_BYTES;
    while (ok) {
        int n = ops->read(ops->ctx, fd, scratch, chunk);
        if (n <= 0) break;
        uint32_t whole = (uint32_t)n - ((uint32_t)n % SS_RECIDX_REC_BYTES);
        if (!ss_recidx_read_records(t, scratch, whole)) break;   /* the rest cannot be trusted */
        if ((uint32_t)n < chunk) break;
    }
    ops->close(ops->ctx, fd);
    return ok;
}

bool ss_recfs_load_track(const ss_recfs_ops_t *ops, const ss_reckey_t *key, ss_rectrack_t *t, uint8_t *scratch, uint32_t cap)
{
    if (!ops || !key || !t || !scratch || cap < SS_RECIDX_HEADER_BYTES) return false;
    char mp4[SS_REC_PATH_MAX], idx[SS_REC_PATH_MAX];
    ss_reckey_paths(key, NULL, mp4, idx, sizeof(mp4));
    uint16_t tag = 0, seq = 0;
    uint32_t sz = 0;
    if (!read_track(ops, idx, t, scratch, cap, &tag, &seq) || tag != key->tag || seq != key->seq) return false;
    if (ops->size(ops->ctx, mp4, &sz) != 0) return false;
    if (t->count == 0 || (uint64_t)SS_RECMP4_HEAD_BYTES + t->payload > sz) return false;
    return true;
}

void ss_recfs_remove(const ss_recfs_ops_t *ops, const ss_reckey_t *key)
{
    char mp4[SS_REC_PATH_MAX], idx[SS_REC_PATH_MAX];
    ss_reckey_paths(key, NULL, mp4, idx, sizeof(mp4));
    (void)ops->remove(ops->ctx, mp4);
    (void)ops->remove(ops->ctx, idx);
}

/* writes to an open file through the scratch buffer (for the moov of a recovered file) */
typedef struct {
    const ss_recfs_ops_t *ops;
    void *fd;
    uint8_t *buf;
    uint32_t cap, used;
    bool failed;
} sink_t;

static int sink_put(void *ctx, const void *p, size_t n)
{
    sink_t *s = (sink_t *)ctx;
    const uint8_t *b = (const uint8_t *)p;
    while (n && !s->failed) {
        if (s->used == s->cap) {
            if (write_all(s->ops, s->fd, s->buf, s->used) != 0) s->failed = true;
            s->used = 0;
            continue;
        }
        uint32_t k = (uint32_t)(n < s->cap - s->used ? n : s->cap - s->used);
        memcpy(s->buf + s->used, b, k);
        s->used += k;
        b += k;
        n -= k;
    }
    return s->failed ? -1 : 0;
}

ss_recover_t ss_recfs_recover(const ss_recfs_ops_t *ops, const ss_reckey_t *key, ss_rectrack_t *t,
                              uint8_t *scratch, uint32_t cap, ss_recent_t *out)
{
    if (!ops || !key || !t || !scratch || cap < SS_RECIDX_HEADER_BYTES) return SS_RECOVER_ERROR;
    char mp4[SS_REC_PATH_MAX], idx[SS_REC_PATH_MAX];
    ss_reckey_paths(key, NULL, mp4, idx, sizeof(mp4));
    uint32_t mp4_size = 0, idx_size = 0;
    bool have_mp4 = ops->size(ops->ctx, mp4, &mp4_size) == 0;
    bool have_idx = ops->size(ops->ctx, idx, &idx_size) == 0;
    uint16_t tag = 0, seq = 0;
    if (!have_mp4 || !have_idx || !read_track(ops, idx, t, scratch, cap, &tag, &seq) || tag != key->tag ||
        seq != key->seq || mp4_size < SS_RECMP4_HEAD_BYTES) {
        ss_recfs_remove(ops, key);
        return SS_RECOVER_GONE;
    }
    /* the head of the .mp4: was it finished before the cut? */
    void *fd = ops->open(ops->ctx, mp4, "r");
    if (!fd) return SS_RECOVER_ERROR;
    uint8_t head[SS_RECMP4_HEAD_BYTES];
    int n = ops->read(ops->ctx, fd, head, sizeof(head));
    ops->close(ops->ctx, fd);
    if (n != (int)sizeof(head)) return SS_RECOVER_ERROR;
    uint32_t mdat = ((uint32_t)head[32] << 24) | ((uint32_t)head[33] << 16) | ((uint32_t)head[34] << 8) | head[35];
    uint8_t ftyp[SS_RECMP4_FTYP_BYTES];
    ss_recmp4_ftyp(ftyp);
    if (memcmp(head, ftyp, sizeof(ftyp)) != 0 || memcmp(head + 36, "mdat", 4) != 0) {
        ss_recfs_remove(ops, key);
        return SS_RECOVER_GONE;
    }
    ss_recover_t result = SS_RECOVER_OK;
    bool whole = mdat != 0 && mdat == 8u + t->payload &&
                 (uint64_t)mp4_size == SS_RECMP4_HEAD_BYTES + t->payload + ss_recmp4_moov_size(t);
    if (!whole) {
        (void)ss_rectrack_fit(t, mp4_size - SS_RECMP4_HEAD_BYTES);
        if (t->count == 0) {
            ss_recfs_remove(ops, key);
            return SS_RECOVER_GONE;
        }
        fd = ops->open(ops->ctx, mp4, "r+");
        if (!fd) return SS_RECOVER_ERROR;
        sink_t s = { ops, fd, scratch, cap, 0, false };
        bool ok = ops->seek(ops->ctx, fd, mp4_size) == 0 &&
                  ss_recmp4_write_moov(t, SS_RECMP4_HEAD_BYTES, sink_put, &s) == SS_MP4_OK &&
                  !s.failed && write_all(ops, fd, s.buf, s.used) == 0;
        if (ok) {
            /* the mdat runs to where the moov starts: any part frame at the cut stays inside it, unused */
            uint8_t mh[8];
            ss_recmp4_mdat_header(mh, mp4_size - SS_RECMP4_FTYP_BYTES);
            ok = ops->seek(ops->ctx, fd, SS_RECMP4_FTYP_BYTES) == 0 && write_all(ops, fd, mh, 4) == 0;
        }
        if (ops->close(ops->ctx, fd) != 0) ok = false;
        if (!ok) return SS_RECOVER_ERROR;
        result = SS_RECOVER_CUT;
    }
    if (out) {
        memset(out, 0, sizeof(*out));
        out->start = key->start;
        out->tag = key->tag;
        out->seq = key->seq;
        out->duration_ms = ss_rectrack_duration_ms(t);
        out->bytes = (uint32_t)ss_recmp4_faststart_size(t);
        out->width = t->width;
        out->height = t->height;
        out->classes = t->classes;
        out->peak_pct = t->peak_pct;
        out->flags = result == SS_RECOVER_CUT ? SS_RECE_CUT : 0;
    }
    return result;
}

/* ---------- the journal ---------- */

int ss_recj_append(const ss_recfs_ops_t *ops, const uint8_t *recs, uint32_t n)
{
    if (!ops || !recs || n == 0) return 0;
    void *fd = ops->open(ops->ctx, SS_REC_JOURNAL, "a");
    if (!fd) return -1;
    int r = write_all(ops, fd, recs, n * SS_RECJ_BYTES);
    if (ops->close(ops->ctx, fd) != 0) r = -1;
    return r;
}

int ss_recj_load(const ss_recfs_ops_t *ops, ss_recindex_t *ix, uint8_t *scratch, uint32_t cap, ss_recj_load_t *st)
{
    ss_recj_load_t local;
    if (!st) st = &local;
    memset(st, 0, sizeof(*st));
    if (!ops || !ix || !scratch || cap < SS_RECJ_BYTES) return -1;
    ss_recindex_clear(ix);
    uint32_t sz = 0, tsz = 0;
    bool log = ops->size(ops->ctx, SS_REC_JOURNAL, &sz) == 0;
    bool tmp = ops->size(ops->ctx, SS_REC_JOURNAL_TMP, &tsz) == 0;
    if (!log && tmp) {
        /* cut between removing the old journal and renaming the new one: the new one is whole */
        if (ops->rename(ops->ctx, SS_REC_JOURNAL_TMP, SS_REC_JOURNAL) != 0) return -1;
        log = ops->size(ops->ctx, SS_REC_JOURNAL, &sz) == 0;
    } else if (log && tmp) {
        (void)ops->remove(ops->ctx, SS_REC_JOURNAL_TMP);   /* a rewrite cut short: the old one stands */
    }
    if (!log) return 0;
    st->found = true;
    void *fd = ops->open(ops->ctx, SS_REC_JOURNAL, "r");
    if (!fd) return -1;
    uint32_t chunk = (cap / SS_RECJ_BYTES) * SS_RECJ_BYTES;
    for (;;) {
        int n = ops->read(ops->ctx, fd, scratch, chunk);
        if (n < 0) {
            /* a damaged part: keep what was read before it, and rewrite the journal from that */
            if (st->records == 0) { ops->close(ops->ctx, fd); return -1; }
            st->bad++;
            break;
        }
        if (n == 0) break;
        for (uint32_t off = 0; off + SS_RECJ_BYTES <= (uint32_t)n; off += SS_RECJ_BYTES) {
            st->records++;
            if (!ss_recj_apply(ix, scratch + off)) st->bad++;
        }
        if ((uint32_t)n < chunk) break;
    }
    ops->close(ops->ctx, fd);
    uint32_t live = ix->count - ix->holes;
    st->rewrite = (sz % SS_RECJ_BYTES) != 0 || st->bad > 0 || st->records > 2u * live + 1024u;
    ss_recindex_compact(ix);
    return 0;
}

int ss_recj_rewrite(const ss_recfs_ops_t *ops, const ss_recindex_t *ix, uint8_t *scratch, uint32_t cap)
{
    if (!ops || !ix || !scratch || cap < SS_RECJ_BYTES) return -1;
    void *fd = ops->open(ops->ctx, SS_REC_JOURNAL_TMP, "w");
    if (!fd) return -1;
    uint32_t per = cap / SS_RECJ_BYTES, n = 0;
    int r = 0;
    ss_recj_encode(scratch, SS_RECJ_CARD, NULL, ix->card_id);
    n = 1;
    for (uint32_t i = 0; i < ix->count && r == 0; i++) {
        const ss_recent_t *e = &ix->e[i];
        if (e->flags & SS_RECE_REMOVED) continue;
        ss_recj_encode(scratch + (size_t)n * SS_RECJ_BYTES, SS_RECJ_SNAP, e, ix->card_id);
        if (++n == per) { r = write_all(ops, fd, scratch, n * SS_RECJ_BYTES); n = 0; }
    }
    if (r == 0 && n) r = write_all(ops, fd, scratch, n * SS_RECJ_BYTES);
    if (ops->close(ops->ctx, fd) != 0) r = -1;
    if (r != 0) { (void)ops->remove(ops->ctx, SS_REC_JOURNAL_TMP); return -1; }
    (void)ops->remove(ops->ctx, SS_REC_JOURNAL);
    return ops->rename(ops->ctx, SS_REC_JOURNAL_TMP, SS_REC_JOURNAL) == 0 ? 0 : -1;
}

int ss_recj_start(const ss_recfs_ops_t *ops, ss_recindex_t *ix, uint32_t card_id)
{
    if (!ops || !ix) return -1;
    uint32_t sz;
    if (ops->size(ops->ctx, SS_REC_DIR, &sz) != 0 && ops->mkdir(ops->ctx, SS_REC_DIR) != 0) return -1;
    ss_recindex_clear(ix);
    ix->card_id = card_id;
    uint8_t rec[SS_RECJ_BYTES];
    ss_recj_encode(rec, SS_RECJ_CARD, NULL, card_id);
    void *fd = ops->open(ops->ctx, SS_REC_JOURNAL, "w");
    if (!fd) return -1;
    int r = write_all(ops, fd, rec, sizeof(rec));
    if (ops->close(ops->ctx, fd) != 0) r = -1;
    return r;
}

/* ---------- the flows ---------- */

static void append_one(const ss_recfs_ops_t *ops, ss_recj_type_t type, const ss_recent_t *e, uint32_t card_id)
{
    uint8_t rec[SS_RECJ_BYTES];
    ss_recj_encode(rec, type, e, card_id);
    (void)ss_recj_append(ops, rec, 1);
}

void ss_recfs_gone(const ss_recfs_ops_t *ops, ss_recindex_t *ix, const ss_reckey_t *key, ss_recgone_t why)
{
    if (!ops || !ix || !key) return;
    ss_recfs_remove(ops, key);
    int32_t i = ss_recindex_find(ix, key);
    if (i < 0) i = ss_recindex_open(ix, key);
    if (i < 0) return;
    ss_recent_t *e = &ix->e[i];
    e->flags = (uint8_t)((e->flags & ~SS_RECE_OPEN) | SS_RECE_GONE);
    e->reason = (uint8_t)why;
    append_one(ops, SS_RECJ_GONE, e, ix->card_id);
}

/* a recording's facts after it was finished or recovered (keeps what the portal acknowledged) */
static void set_closed(const ss_recfs_ops_t *ops, ss_recindex_t *ix, const ss_recent_t *facts)
{
    ss_reckey_t k = { facts->start, facts->tag, facts->seq };
    int32_t i = ss_recindex_find(ix, &k);
    if (i < 0) i = ss_recindex_open(ix, &k);
    if (i < 0) return;
    ss_recent_t *e = &ix->e[i];
    uint8_t keep = e->flags & SS_RECE_NEW_ACKED;
    *e = *facts;
    e->flags = (uint8_t)(keep | (facts->flags & SS_RECE_CUT));
    append_one(ops, SS_RECJ_CLOSE, e, ix->card_id);
}

int ss_recfs_boot(const ss_recfs_ops_t *ops, ss_recindex_t *ix, uint32_t new_card_id, ss_rectrack_t *track,
                  uint8_t *scratch, uint32_t cap, ss_recboot_t *out)
{
    ss_recboot_t local;
    if (!out) out = &local;
    memset(out, 0, sizeof(*out));
    if (!ops || !ix || !track || !scratch) return -1;
    if (ss_recj_load(ops, ix, scratch, cap, &out->load) != 0) return -1;
    if (!out->load.found) {
        out->new_card = true;
        return ss_recj_start(ops, ix, new_card_id);
    }
    for (uint32_t i = 0; i < ix->count; i++) {
        if (!(ix->e[i].flags & SS_RECE_OPEN) || (ix->e[i].flags & (SS_RECE_GONE | SS_RECE_REMOVED))) continue;
        ss_reckey_t k = { ix->e[i].start, ix->e[i].tag, ix->e[i].seq };
        ss_recent_t facts;
        switch (ss_recfs_recover(ops, &k, track, scratch, cap, &facts)) {
        case SS_RECOVER_OK: set_closed(ops, ix, &facts); out->whole++; break;
        case SS_RECOVER_CUT: set_closed(ops, ix, &facts); out->recovered++; break;
        case SS_RECOVER_GONE: ss_recfs_gone(ops, ix, &k, SS_RECGONE_CUT); out->dropped++; break;
        default: out->errors++; break;
        }
    }
    if (out->load.rewrite && out->errors == 0) out->rewritten = ss_recj_rewrite(ops, ix, scratch, cap) == 0;
    return 0;
}

int ss_recfs_begin(ss_recw_t *w, const ss_recfs_ops_t *ops, ss_recindex_t *ix, const ss_reckey_t *key,
                   ss_rectrack_t *track, uint8_t *stage, uint32_t cap)
{
    if (!w || !ops || !ix || !key) return -1;
    int32_t i = ss_recindex_open(ix, key);
    if (i < 0) return -1;
    append_one(ops, SS_RECJ_OPEN, &ix->e[i], ix->card_id);
    if (ss_recw_open(w, ops, key, track, stage, cap) != 0) {
        ss_recw_abort(w);
        ss_recfs_gone(ops, ix, key, SS_RECGONE_WRITE);
        return -1;
    }
    return 0;
}

int ss_recfs_end(ss_recw_t *w, ss_recindex_t *ix, ss_recent_t *out)
{
    if (!w || !ix || !w->ops) return -1;
    const ss_recfs_ops_t *ops = w->ops;
    ss_recent_t facts;
    if (ss_recw_close(w, &facts) == 0) {
        set_closed(ops, ix, &facts);
        if (out) *out = facts;
        return 0;
    }
    /* the card failed while writing: keep what reached it, as after a power cut */
    switch (ss_recfs_recover(ops, &w->key, w->track, w->stage, w->stage_cap, &facts)) {
    case SS_RECOVER_OK:
    case SS_RECOVER_CUT:
        set_closed(ops, ix, &facts);
        if (out) *out = facts;
        return 0;
    case SS_RECOVER_GONE:
        ss_recfs_gone(ops, ix, &w->key, SS_RECGONE_WRITE);
        return -1;
    default:
        return -1;   /* left open: recovered when the card is next mounted */
    }
}

/* ---------- room ---------- */

uint64_t ss_recfs_reserve(uint64_t total)
{
    uint64_t r = total / 20u;
    if (r < 64ull * 1024u * 1024u) r = 64ull * 1024u * 1024u;
    return r;
}

int ss_recfs_make_room(const ss_recfs_ops_t *ops, ss_recindex_t *ix, uint64_t need_free, const ss_reckey_t *pinned)
{
    return ss_recfs_make_room2(ops, ix, need_free, pinned, NULL);
}

int ss_recfs_make_room2(const ss_recfs_ops_t *ops, ss_recindex_t *ix, uint64_t need_free, const ss_reckey_t *pin_a,
                        const ss_reckey_t *pin_b)
{
    int removed = 0;
    if (!ops || !ix) return -1;
    for (;;) {
        uint64_t total = 0, free_b = 0;
        if (ops->space(ops->ctx, &total, &free_b) != 0) return -1;
        if (free_b >= need_free) return removed;
        int32_t v = ss_recindex_oldest2(ix, pin_a, pin_b);
        if (v < 0) return -1;
        ss_recent_t *e = &ix->e[v];
        ss_reckey_t k = { e->start, e->tag, e->seq };
        ss_recfs_remove(ops, &k);
        e->flags = (uint8_t)((e->flags & ~SS_RECE_OPEN) | SS_RECE_GONE);
        e->reason = SS_RECGONE_OVERWRITTEN;
        uint8_t rec[SS_RECJ_BYTES];
        ss_recj_encode(rec, SS_RECJ_GONE, e, ix->card_id);
        (void)ss_recj_append(ops, rec, 1);
        removed++;
    }
}

ss_sd_status_t ss_recfs_probe(const ss_recfs_ops_t *ops, uint8_t *scratch, uint32_t cap)
{
    if (!ops || !scratch || cap < SS_RECW_ALIGN) return SS_SD_ERROR;
    static const char *probe = SS_REC_DIR "/probe.tmp";
    uint32_t sz;
    bool have_dir = ops->size(ops->ctx, SS_REC_DIR, &sz) == 0;
    if (!have_dir && ops->mkdir(ops->ctx, SS_REC_DIR) != 0) {
        /* nothing can be created: a card that still reads is read only */
        uint64_t total = 0, free_b = 0;
        return ops->space(ops->ctx, &total, &free_b) == 0 && total > 0 ? SS_SD_READ_ONLY : SS_SD_ERROR;
    }
    void *fd = ops->open(ops->ctx, probe, "w");
    if (!fd) return have_dir ? SS_SD_READ_ONLY : SS_SD_ERROR;
    for (uint32_t i = 0; i < SS_RECW_ALIGN; i++) scratch[i] = (uint8_t)(i * 7u + 3u);
    int w = ops->write(ops->ctx, fd, scratch, SS_RECW_ALIGN);
    int c = ops->close(ops->ctx, fd);
    if (w != (int)SS_RECW_ALIGN || c != 0) { (void)ops->remove(ops->ctx, probe); return SS_SD_READ_ONLY; }
    memset(scratch, 0, SS_RECW_ALIGN);
    fd = ops->open(ops->ctx, probe, "r");
    int r = fd ? ops->read(ops->ctx, fd, scratch, SS_RECW_ALIGN) : -1;
    if (fd) ops->close(ops->ctx, fd);
    bool same = r == (int)SS_RECW_ALIGN;
    for (uint32_t i = 0; same && i < SS_RECW_ALIGN; i++) if (scratch[i] != (uint8_t)(i * 7u + 3u)) same = false;
    if (ops->remove(ops->ctx, probe) != 0) return SS_SD_READ_ONLY;
    return same ? SS_SD_OK : SS_SD_ERROR;
}

/* ---------- reading back for upload ---------- */

typedef struct {
    uint8_t *buf;
    uint32_t cap, used;
} mem_t;

static int mem_put(void *ctx, const void *p, size_t n)
{
    mem_t *m = (mem_t *)ctx;
    if (m->used + n > m->cap) return -1;
    memcpy(m->buf + m->used, p, n);
    m->used += (uint32_t)n;
    return 0;
}

int ss_recsrc_open(ss_recsrc_t *src, const ss_recfs_ops_t *ops, const ss_reckey_t *key, const ss_rectrack_t *t,
                   uint8_t *head, uint32_t head_cap)
{
    if (!src || !ops || !key || !t || !head) return -1;
    memset(src, 0, sizeof(*src));
    uint32_t hs = ss_recmp4_faststart_head_size(t);
    if (!hs || hs > head_cap) return -1;
    mem_t m = { head, head_cap, 0 };
    if (ss_recmp4_write_faststart_head(t, mem_put, &m) != SS_MP4_OK || m.used != hs) return -1;
    char mp4[SS_REC_PATH_MAX];
    ss_reckey_paths(key, NULL, mp4, NULL, sizeof(mp4));
    src->fd = ops->open(ops->ctx, mp4, "r");
    if (!src->fd) return -1;
    if (ops->seek(ops->ctx, src->fd, SS_RECMP4_HEAD_BYTES) != 0) { ops->close(ops->ctx, src->fd); src->fd = NULL; return -1; }
    src->ops = ops;
    src->head = head;
    src->head_len = hs;
    src->payload_left = t->payload;
    src->total = (uint64_t)hs + t->payload;
    return 0;
}

int ss_recsrc_read(ss_recsrc_t *src, uint8_t *buf, uint32_t n)
{
    if (!src || !buf) return -1;
    uint32_t got = 0;
    if (src->head_pos < src->head_len) {
        uint32_t k = src->head_len - src->head_pos;
        if (k > n) k = n;
        memcpy(buf, src->head + src->head_pos, k);
        src->head_pos += k;
        got = k;
    }
    while (got < n && src->payload_left > 0) {
        uint32_t want = n - got;
        if (want > src->payload_left) want = (uint32_t)src->payload_left;
        int r = src->ops->read(src->ops->ctx, src->fd, buf + got, want);
        if (r <= 0) return -1;
        got += (uint32_t)r;
        src->payload_left -= (uint32_t)r;
    }
    return (int)got;
}

void ss_recsrc_close(ss_recsrc_t *src)
{
    if (!src) return;
    if (src->fd && src->ops) src->ops->close(src->ops->ctx, src->fd);
    src->fd = NULL;
}
