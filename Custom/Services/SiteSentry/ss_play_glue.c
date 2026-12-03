/**
 * @file ss_play_glue.c
 * @brief SiteSentry fork (us-v4.3.1-18): playing a recording from the SD card. See ss_play_glue.h
 *        and docs/SITESENTRY.md "Playing a recording (9018)".
 *
 * Every wait here is bounded:
 *   - the reader task's loop waits on its semaphore for at most PLAY_POLL_MS (20 ms; 200 ms idle);
 *   - this file's lock is held only around a few field copies; every take is bounded (PLAY_LOCK_MS);
 *   - the recorder's index lock is taken through ss_rec_play_pin and friends (at most 2 s);
 *   - card reads go through FileX and CamThink's SD driver, whose transfers time out (sd_file.c)
 *     and whose stuck card is seen by the supervisor (SS_SUP_CARD_MAX_MS); one read is one frame;
 *   - the RTMP queue is never waited on: a full queue (4 frames ahead) or a connect in progress
 *     answers busy at once (the service lock is tried for at most 20 ms), and the frame is kept
 *     and offered again on the next pass;
 *   - the parameter sets are offered for at most PLAY_START_MS, then playback fails;
 *   - a recording still being written is read again at most once a second, and playback ends
 *     when it has not grown for PLAY_OPEN_IDLE_MS;
 *   - the lease (duration_s) ends everything, checked by the live video task every 250 ms.
 * The reader runs at osPriorityLow (the recording upload task's), below the SiteSentry task, the
 * webhook task, the web server, the recorder's writer and the supervisor, so it can never take
 * the processor from them; while a detect burst runs it sends nothing.
 */
#include "ss_play_glue.h"
#include "ss_play.h"
#include "ss_live_glue.h"
#include "ss_rec_glue.h"
#include "ss_recfs.h"
#include "ss_service.h"
#include "rtmp_service.h"
#include "drtc.h"
#include "debug.h"
#include "cmsis_os2.h"
#include "Hal/mem.h"
#include "common_utils.h"
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>

#define PLAY_TASK_STACK      (16 * 1024)   /* 9019: was 8 KB, see test/stack_budget.py */
#define PLAY_POLL_MS         20
#define PLAY_IDLE_MS         200
#define PLAY_HOLD_MS         50
#define PLAY_LOCK_MS         200
#define PLAY_POS_EVERY_MS    250
#define PLAY_START_MS        5000
#define PLAY_REREAD_MS       1000
#define PLAY_OPEN_IDLE_MS    10000
#define PLAY_AWAY_MS         3000
#define PLAY_MIN_BUF         (64u * 1024u)
#define PLAY_MAX_BUF         (768u * 1024u)    /* RTMP_MAX_FRAME_SIZE */
#define PLAY_BAD_FRAMES_MAX  30

/* us-v4.3.1-17 lesson: the PSRAM section is never zeroed; the lock, the flags and whether the
 * task runs are in SRAM (.bss), the bigger state in PSRAM is cleared at every start */
static struct {
    osMutexId_t mx;
    osSemaphoreId_t wake;
    osThreadId_t task;
    volatile bool running;
    volatile bool has_file;      /* the reader holds a recording open and pinned */
} g_pl;

static ss_play_t g_state IN_PSRAM;
static ss_play_job_t g_pjob IN_PSRAM;     /* the address being connected to; wiped after use */
static uint8_t play_stack[PLAY_TASK_STACK] __attribute__((aligned(32))) IN_PSRAM;
static uint8_t g_pscratch[4096] __attribute__((aligned(32))) IN_PSRAM;

/* the reader's own (only the reader task touches these) */
typedef struct {
    uint32_t have;               /* the fgen taken */
    bool pending;                /* a recording to load */
    char pend_id[SS_REC_ID_LEN];
    uint32_t pend_off;
    uint32_t fgen;               /* the fgen of what is loaded */
    bool loaded, need_start, pinned, restarting;
    ss_reckey_t key;
    bool open;
    uint32_t index_ms;           /* the duration the index gave */
    ss_rectrack_t t;
    uint32_t *s, *ts;
    uint32_t cap;
    uint8_t *buf;
    uint32_t buf_cap;
    ss_play_src_t src;
    ss_play_cur_t cur;
    uint32_t session;
    uint32_t ts_next;            /* the stream time the next recording starts at */
    bool staged;                 /* buf holds frame cur.next, ready for the queue */
    uint32_t staged_len;
    bool skip_to_key;
    uint32_t bad;
    uint64_t start_since, pos_at, reread_at, grew_at;
} reader_t;

static reader_t g_r IN_PSRAM;

static bool lock(void) { return g_pl.mx && osMutexAcquire(g_pl.mx, PLAY_LOCK_MS) == osOK; }
static void unlock(void) { osMutexRelease(g_pl.mx); }

static void wipe(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

static void kick_reader(void)
{
    if (g_pl.wake) osSemaphoreRelease(g_pl.wake);
}

static void take_notify(void)
{
    bool n = false;
    if (lock()) { n = ss_play_take_notify(&g_state); unlock(); }
    if (n) ss_service_checkin_soon();
}

/* ---------- the reader ---------- */

static void free_track(void)
{
    if (g_r.s) hal_mem_free(g_r.s);
    if (g_r.ts) hal_mem_free(g_r.ts);
    g_r.s = g_r.ts = NULL;
    g_r.cap = 0;
    ss_rectrack_init(&g_r.t, NULL, NULL, 0);
}

static void release(void)
{
    ss_play_src_close(&g_r.src);
    free_track();
    if (g_r.buf) hal_mem_free(g_r.buf);
    g_r.buf = NULL;
    g_r.buf_cap = 0;
    if (g_r.pinned) ss_rec_play_unpin();
    g_r.pinned = false;
    g_r.loaded = false;
    g_r.staged = false;
    g_r.restarting = false;
    g_pl.has_file = false;
}

/* (re)reads the side file into fresh arrays sized from it; false when it cannot be read */
static bool load_track(void)
{
    const ss_recfs_ops_t *ops = ss_rec_card_ops();
    char mp4[SS_REC_PATH_MAX], idx[SS_REC_PATH_MAX];
    ss_reckey_paths(&g_r.key, NULL, mp4, idx, sizeof(mp4));
    uint32_t isz = 0;
    if (ops->size(ops->ctx, idx, &isz) != 0 || isz <= SS_RECIDX_HEADER_BYTES) return false;
    uint32_t cap = (isz - SS_RECIDX_HEADER_BYTES) / SS_RECIDX_REC_BYTES + 8u;
    uint32_t *s = (uint32_t *)hal_mem_alloc_large(cap * 4u);
    uint32_t *ts = (uint32_t *)hal_mem_alloc_large(cap * 4u);
    if (!s || !ts) {
        if (s) hal_mem_free(s);
        if (ts) hal_mem_free(ts);
        return false;
    }
    ss_rectrack_t t;
    ss_rectrack_init(&t, s, ts, cap);
    if (!ss_recfs_load_track(ops, &g_r.key, &t, g_pscratch, sizeof(g_pscratch))) {
        hal_mem_free(s);
        hal_mem_free(ts);
        return false;
    }
    free_track();
    g_r.s = s;
    g_r.ts = ts;
    g_r.cap = cap;
    g_r.t = t;
    return true;
}

static bool ensure_buf(uint32_t need)
{
    if (need <= g_r.buf_cap) return true;
    if (need > PLAY_MAX_BUF) return false;
    uint32_t cap = need < PLAY_MIN_BUF ? PLAY_MIN_BUF : need;
    uint8_t *b = (uint8_t *)hal_mem_alloc_large(cap);
    if (!b) return false;
    if (g_r.buf) hal_mem_free(g_r.buf);
    g_r.buf = b;
    g_r.buf_cap = cap;
    return true;
}

static void loaded(bool ok, const ss_play_info_t *info, const char *why)
{
    if (lock()) { ss_play_loaded(&g_state, g_r.fgen, ok, info, why); unlock(); }
    take_notify();
}

static void finished(bool failed, const char *why)
{
    if (lock()) { ss_play_finished(&g_state, g_r.fgen, failed, why); unlock(); }
    take_notify();
    ss_live_glue_kick();   /* the live video task stops the push */
}

/* loads the pending recording: pin, side file, .mp4 open, seek. false: failed (reported). */
static bool load_pending(void)
{
    g_r.pending = false;
    g_r.fgen = g_r.have;
    bool open = false;
    uint32_t dur = 0;
    const char *why = ss_rec_play_pin(g_r.pend_id, &g_r.key, &open, &dur, true);
    if (why) { loaded(false, NULL, why); return false; }
    g_r.pinned = true;
    g_r.open = open;
    g_r.index_ms = dur;
    g_pl.has_file = true;
    if (!load_track()) { why = SS_PLAY_WHY_DAMAGED; goto fail; }
    if (!ensure_buf(ss_play_max_frame(&g_r.t) + 16u)) { why = SS_PLAY_WHY_MEMORY; goto fail; }
    if (ss_play_src_open(&g_r.src, ss_rec_card_ops(), &g_r.key) != 0) { why = SS_PLAY_WHY_READ; goto fail; }
    g_r.loaded = true;
    g_r.need_start = true;
    g_r.start_since = rtc_get_uptime_ms();
    g_r.cur.next = ss_play_seek(&g_r.t, g_r.pend_off);
    if (g_r.cur.next >= g_r.t.count) { why = SS_PLAY_WHY_DAMAGED; goto fail; }
    g_r.bad = 0;
    g_r.skip_to_key = false;
    g_r.grew_at = g_r.reread_at = rtc_get_uptime_ms();
    return true;
fail:
    LOG_SVC_WARN("SiteSentry playback %s: %s", g_r.pend_id, why);
    release();
    loaded(false, NULL, why);
    return false;
}

/* (re)starts the stream at frame `from`: queue flushed, parameter sets, then frames from a key
 * frame. Returns 1 done, 0 try again shortly (queue or service busy), -1 failed (reported). */
static int start_at(uint32_t from, uint64_t now)
{
    aicam_result_t r = rtmp_service_playback_flush();
    if (r == AICAM_OK) r = rtmp_service_playback_params(g_r.t.sps, g_r.t.sps_len, g_r.t.pps, g_r.t.pps_len);
    if (r == AICAM_ERROR_BUSY) {
        if (now - g_r.start_since < PLAY_START_MS) return 0;
        r = AICAM_ERROR;
    }
    if (r != AICAM_OK) {
        if (!rtmp_service_is_playback_stream()) return 0;   /* the push went away: the live video task says why */
        release();
        finished(true, SS_PLAY_WHY_SERVER);
        return -1;
    }
    ss_play_cur_start(&g_r.cur, &g_r.t, from, now, g_r.ts_next);
    g_r.staged = false;
    g_r.skip_to_key = false;
    g_r.pos_at = 0;
    return 1;
}

static void report_position(uint64_t now, bool force)
{
    if (!force && now - g_r.pos_at < PLAY_POS_EVERY_MS) return;
    g_r.pos_at = now;
    uint32_t pos = ss_play_cur_pos(&g_r.cur);
    if (lock()) { ss_play_position(&g_state, g_r.fgen, pos); unlock(); }
}

/* a recording still being written: the side file again, at most once a second. true: more frames */
static bool reread(uint64_t now)
{
    if (now - g_r.reread_at < PLAY_REREAD_MS) return false;
    g_r.reread_at = now;
    uint32_t had = g_r.t.count;
    uint32_t next = g_r.cur.next;
    uint64_t off = g_r.cur.next_off;
    /* asked before the side file is read: once it says closed, this read has every frame */
    bool still = ss_rec_play_still_open(&g_r.key);
    ss_play_src_close(&g_r.src);
    bool ok = load_track() && ss_play_src_open(&g_r.src, ss_rec_card_ops(), &g_r.key) == 0;
    if (!still) g_r.open = false;
    if (!ok) return false;
    ss_play_cur_track(&g_r.cur, &g_r.t);
    g_r.cur.next = next;
    g_r.cur.next_off = off;
    (void)ensure_buf(ss_play_max_frame(&g_r.t) + 16u);
    if (g_r.t.count > had) { g_r.grew_at = now; return true; }
    return false;
}

/* one pass; returns how long to wait before the next */
static uint32_t reader_step(void)
{
    bool want = false, newfile = false;
    uint32_t fgen = 0;
    if (lock()) {
        want = g_state.want;
        fgen = g_state.fgen;
        newfile = ss_play_take_file(&g_state, &g_r.have, g_r.pend_id, sizeof(g_r.pend_id), &g_r.pend_off);
        unlock();
    } else {
        return PLAY_POLL_MS;
    }
    if (newfile) {
        release();
        g_r.pending = true;
    } else if (!want || (g_r.loaded && g_r.fgen != fgen)) {
        if (g_r.loaded || g_pl.has_file) release();
        g_r.pending = false;
        return PLAY_IDLE_MS;
    }
    if (!g_r.pending && !g_r.loaded) return PLAY_IDLE_MS;
    /* the connection is the live video task's: wait for it */
    if (!rtmp_service_is_playback_stream() || rtmp_service_get_stream_state() != RTMP_STREAM_STATE_STREAMING) return PLAY_POLL_MS;
    uint32_t sess = rtmp_service_playback_session();
    if (g_r.pending && !load_pending()) return PLAY_IDLE_MS;
    if (!g_r.loaded) return PLAY_IDLE_MS;

    uint64_t now = rtc_get_uptime_ms();
    if (g_r.need_start || sess != g_r.session) {
        /* first frames of this recording, or a new connection: from the key frame at or before
         * where it is */
        uint32_t from = g_r.need_start ? g_r.cur.next : ss_play_seek(&g_r.t, ss_play_cur_pos(&g_r.cur));
        if (!g_r.restarting) {
            g_r.restarting = true;
            if (!g_r.need_start) g_r.start_since = now;   /* a new connection: the parameter sets again */
        }
        int k = start_at(from, now);
        if (k <= 0) return PLAY_POLL_MS;
        g_r.restarting = false;
        g_r.session = sess;
        if (g_r.need_start) {
            g_r.need_start = false;
            ss_play_info_t info = { 0 };
            info.duration_ms = (!g_r.open && g_r.index_ms) ? g_r.index_ms : ss_rectrack_duration_ms(&g_r.t);
            info.width = g_r.t.width;
            info.height = g_r.t.height;
            info.fps = ss_play_fps(&g_r.t);
            info.start_ms = g_r.t.ts[from] - g_r.t.ts[0];
            info.open = g_r.open;
            loaded(true, &info, NULL);
            LOG_SVC_INFO("SiteSentry playback %s: playing from %lu ms (%ux%u, %u fps%s)", g_r.pend_id,
                         (unsigned long)info.start_ms, info.width, info.height, info.fps, g_r.open ? ", still recording" : "");
        }
    }

    for (int sent = 0; sent < SS_PLAY_AHEAD_FRAMES; sent++) {
        uint32_t wait = 0;
        now = rtc_get_uptime_ms();
        ss_play_tick_t k = ss_play_cur_tick(&g_r.cur, now, ss_burst_active() ? true : false, &wait);
        if (k == SS_PLAY_TICK_HOLD) return PLAY_HOLD_MS;
        if (k == SS_PLAY_TICK_WAIT) return wait < PLAY_POLL_MS ? (wait ? wait : 1) : PLAY_POLL_MS;
        if (k == SS_PLAY_TICK_END) {
            if (g_r.open) {
                if (reread(now)) continue;
                if (g_r.open && now - g_r.grew_at < PLAY_OPEN_IDLE_MS) return PLAY_IDLE_MS;
            }
            report_position(now, true);
            const char *why = g_r.open ? SS_PLAY_WHY_END_OPEN : SS_PLAY_WHY_END;
            LOG_SVC_INFO("SiteSentry playback %s: ended (%lu frames, held %lu ms for detect bursts)", g_r.pend_id,
                         (unsigned long)g_r.cur.sent, (unsigned long)g_r.cur.held_ms);
            g_r.ts_next = ss_play_cur_next_base(&g_r.cur);
            release();
            finished(false, why);
            return PLAY_IDLE_MS;
        }
        /* SEND: frame cur.next */
        uint32_t i = g_r.cur.next;
        uint32_t n = g_r.t.sample[i] & 0x7fffffffu;
        bool key = (g_r.t.sample[i] >> 31) != 0;
        if (g_r.skip_to_key && !key) { ss_play_cur_sent(&g_r.cur); continue; }
        g_r.skip_to_key = false;
        if (!g_r.staged) {
            if (n > PLAY_MAX_BUF) {
                /* larger than the RTMP queue takes: passed over to the next key frame */
                g_r.skip_to_key = true;
                ss_play_cur_sent(&g_r.cur);
                continue;
            }
            if (!ensure_buf(n)) {
                release();
                finished(true, SS_PLAY_WHY_MEMORY);
                return PLAY_IDLE_MS;
            }
            if (ss_play_src_read(&g_r.src, g_r.cur.next_off, g_r.buf, n) != 0) {
                LOG_SVC_WARN("SiteSentry playback %s: reading frame %lu failed", g_r.pend_id, (unsigned long)i);
                release();
                finished(true, SS_PLAY_WHY_READ);
                return PLAY_IDLE_MS;
            }
            if (ss_play_to_annexb(g_r.buf, n) != 0) {
                if (++g_r.bad > PLAY_BAD_FRAMES_MAX) {
                    release();
                    finished(true, SS_PLAY_WHY_DAMAGED);
                    return PLAY_IDLE_MS;
                }
                g_r.skip_to_key = true;
                ss_play_cur_sent(&g_r.cur);
                continue;
            }
            g_r.staged = true;
            g_r.staged_len = n;
        }
        aicam_result_t r = rtmp_service_playback_frame(g_r.buf, g_r.staged_len, key ? AICAM_TRUE : AICAM_FALSE, ss_play_cur_ts(&g_r.cur));
        if (r == AICAM_ERROR_BUSY) return 10;   /* the queue is 4 frames ahead: kept, offered again */
        if (r != AICAM_OK) { g_r.staged = false; return PLAY_POLL_MS; }   /* the push went away */
        g_r.staged = false;
        ss_play_cur_sent(&g_r.cur);
        g_r.ts_next = ss_play_cur_next_base(&g_r.cur);
        report_position(now, false);
    }
    return 1;
}

static void reader_task(void *arg)
{
    (void)arg;
    uint32_t wait = PLAY_IDLE_MS;
    while (g_pl.running) {
        (void)osSemaphoreAcquire(g_pl.wake, wait);
        if (!g_pl.running) break;
        wait = reader_step();
    }
    release();
}

/* ---------- the connection (run by the live video task) ---------- */

static ss_live_link_t play_link(void)
{
    if (!rtmp_service_is_playback_stream()) return SS_LIVE_LINK_NONE;
    switch (rtmp_service_get_stream_state()) {
    case RTMP_STREAM_STATE_STREAMING: return SS_LIVE_LINK_UP;
    case RTMP_STREAM_STATE_ERROR:     return SS_LIVE_LINK_LOST;
    case RTMP_STREAM_STATE_IDLE:      return SS_LIVE_LINK_NONE;
    default:                          return SS_LIVE_LINK_CONNECTING;
    }
}

void ss_play_glue_worker_pass(void)
{
    if (!g_pl.running) return;
    const char *gate = ss_service_play_gate();
    ss_live_link_t link = play_link();
    ss_play_do_t todo = SS_PLAY_DO_NOTHING;
    bool notify = false;
    char reason[SS_PLAY_REASON_LEN] = "";
    if (!lock()) return;
    todo = ss_play_step(&g_state, rtc_get_uptime_ms(), gate, link, &g_pjob);
    notify = ss_play_take_notify(&g_state);
    memcpy(reason, g_state.reason, sizeof(reason));
    unlock();
    if (notify) ss_service_checkin_soon();
    if (todo == SS_PLAY_DO_DISCONNECT) {
        if (rtmp_service_is_playback_stream()) (void)rtmp_service_stop_portal_stream();
        LOG_SVC_INFO("SiteSentry playback: stream stopped%s%s", reason[0] ? ": " : "", reason);
        kick_reader();
        return;
    }
    if (todo != SS_PLAY_DO_CONNECT) return;

    /* DECISION: one RTMP push, the latest command wins: whatever portal stream runs goes */
    (void)rtmp_service_stop_portal_stream();
    char masked[SS_LIVE_FULL_MAX];
    ss_live_mask(g_pjob.url, g_pjob.key, masked, sizeof(masked));
    const char *why = NULL;
    aicam_result_t r = AICAM_ERROR;
    if (ss_live_glue_installer_streaming()) {
        why = SS_LIVE_WHY_INSTALLER;
    } else {
        LOG_SVC_INFO("SiteSentry playback: connecting to %s", masked);
        rtmp_portal_result_t pr = RTMP_PORTAL_OTHER;
        uint32_t t0 = osKernelGetTickCount();
        r = rtmp_service_start_playback_stream(g_pjob.url, g_pjob.key, &pr);
        if (r == AICAM_OK) LOG_SVC_INFO("SiteSentry playback: connected in %lu ms", (unsigned long)(osKernelGetTickCount() - t0));
        else why = ss_live_glue_reason(pr, g_pjob.tls);
    }
    if (why) LOG_SVC_WARN("SiteSentry playback to %s failed: %s", masked, why);
    uint32_t gen = g_pjob.gen;
    wipe(&g_pjob, sizeof(g_pjob));
    if (lock()) {
        ss_play_connected(&g_state, gen, r == AICAM_OK, why);
        unlock();
    }
    take_notify();
    kick_reader();
}

/* ---------- the API ---------- */

void ss_play_glue_start(void)
{
    if (g_pl.running) return;
    if (!g_pl.mx) g_pl.mx = osMutexNew(NULL);
    if (!g_pl.wake) g_pl.wake = osSemaphoreNew(1, 0, NULL);
    if (!g_pl.mx || !g_pl.wake) {
        LOG_SVC_ERROR("SiteSentry: playback not started (no mutex)");
        return;
    }
    memset(&g_r, 0, sizeof(g_r));
    wipe(&g_pjob, sizeof(g_pjob));
    if (lock()) { ss_play_init(&g_state); unlock(); }
    g_pl.has_file = false;
    g_pl.running = true;
    osThreadAttr_t attr = {
        .name = "ss_play",
        .stack_size = PLAY_TASK_STACK,
        .stack_mem = play_stack,
        .priority = osPriorityLow,   /* below detection, check-ins, uploads, the web page and the recorder */
    };
    g_pl.task = osThreadNew(reader_task, NULL, &attr);
    if (!g_pl.task) {
        g_pl.running = false;
        LOG_SVC_ERROR("SiteSentry: playback task not started");
    }
}

void ss_play_glue_stop(void)
{
    if (!g_pl.running) return;
    g_pl.running = false;
    kick_reader();
    if (g_pl.task) {
        osThreadJoin(g_pl.task);
        osThreadTerminate(g_pl.task);
        g_pl.task = NULL;
    }
    if (rtmp_service_is_playback_stream()) (void)rtmp_service_stop_portal_stream();
    if (lock()) { ss_play_init(&g_state); unlock(); }
}

static void refuse_now(const char *recording_id, const char *why)
{
    char id[SS_REC_ID_LEN];
    snprintf(id, sizeof(id), "%s", recording_id ? recording_id : "");
    if (lock()) { ss_play_refuse(&g_state, id, why); unlock(); }
    take_notify();
    ss_live_glue_kick();
    kick_reader();
}

const char *ss_play_glue_command(ss_play_cmd_t *c)
{
    if (!c) return SS_LIVE_WHY_FAILED;
    const char *refuse = NULL;
    if (!g_pl.running) {
        refuse = SS_PLAY_WHY_NOT_READY;
    } else if (!c->stop) {
        refuse = ss_service_play_gate();
        /* DECISION: the installer's own stream wins, as for live_stream */
        if (!refuse && ss_live_glue_installer_streaming()) refuse = SS_LIVE_WHY_INSTALLER;
        /* the card and the recording, now, so the portal hears at once (at most 2 s) */
        if (!refuse) refuse = ss_rec_play_pin(c->recording_id, NULL, NULL, NULL, false);
    }
    if (refuse) {
        LOG_SVC_WARN("SiteSentry playback %s refused: %s", c->recording_id, refuse);
        refuse_now(c->recording_id, refuse);
    } else if (c->stop) {
        if (lock()) { ss_play_request(&g_state, c, rtc_get_uptime_ms()); unlock(); }
        LOG_SVC_INFO("SiteSentry playback: stop asked for");
        ss_live_glue_kick();
        kick_reader();
        ss_service_checkin_soon();
    } else {
        char masked[SS_LIVE_FULL_MAX];
        ss_live_mask(c->url, c->key, masked, sizeof(masked));
        ss_live_glue_preempt();   /* DECISION: the latest command wins: live view goes off */
        if (lock()) { ss_play_request(&g_state, c, rtc_get_uptime_ms()); unlock(); }
        take_notify();
        LOG_SVC_INFO("SiteSentry playback %s from %lu ms asked for, %s for %u s", c->recording_id,
                     (unsigned long)c->offset_ms, masked, (unsigned)c->duration_s);
        ss_live_glue_kick();
        kick_reader();
    }
    wipe(c->url, sizeof(c->url));
    wipe(c->key, sizeof(c->key));
    return refuse;
}

void ss_play_glue_refused(const char *recording_id, const char *reason)
{
    if (!g_pl.running) return;
    refuse_now(recording_id, reason);
}

void ss_play_glue_preempt(const char *reason)
{
    if (!g_pl.running) return;
    bool was = false;
    if (lock()) {
        was = g_state.want;
        ss_play_preempt(&g_state, reason);
        unlock();
    }
    if (!was) return;
    LOG_SVC_INFO("SiteSentry playback: ended, %s", reason);
    take_notify();
    kick_reader();
}

void ss_play_glue_card_away(const char *reason)
{
    if (!g_pl.running) return;
    bool was = false;
    char id[SS_REC_ID_LEN] = "";
    if (lock()) {
        was = g_state.want;
        if (was) {
            snprintf(id, sizeof(id), "%s", g_state.recording_id);
            ss_play_refuse(&g_state, id, reason);
        }
        unlock();
    }
    if (was) {
        take_notify();
        ss_live_glue_kick();
    }
    kick_reader();
    /* the reader lets go at its next pass (a frame read at most); bounded */
    for (uint32_t waited = 0; g_pl.has_file && waited < PLAY_AWAY_MS; waited += 20) osDelay(20);
    if (g_pl.has_file) LOG_SVC_WARN("SiteSentry playback: still reading the card after %u ms", PLAY_AWAY_MS);
}

void ss_play_glue_status(cJSON *st)
{
    if (!st) return;
    static ss_play_t snap IN_PSRAM;   /* the webhook task only; the address is wiped below */
    if (!lock()) return;     /* bounded: a check-in never waits on playback for more than 200 ms */
    snap = g_state;
    unlock();
    wipe(snap.url, sizeof(snap.url));
    wipe(snap.key, sizeof(snap.key));
    ss_play_status_json(&snap, st);
}
