/**
 * @file ss_play.h
 * @brief SiteSentry fork (us-v4.3.1-18): playing a recording from the SD card over the live
 *        video path (play_recording, stop_playback).
 *
 * Lucas, 2026-12-02: "client drags to event it starts playing, drags to another event it starts
 * playing that one ... we need to make this quicker". upload_recording sends the whole MP4 first
 * (up to 50 MB). Instead the camera reads the recording from the card one frame at a time, in
 * real time, and publishes it through the same RTMP push as live_stream (the video server, then
 * WebRTC to the browser), so the viewer sees it about as fast as live video.
 *
 *   start: { "type": "play_recording", "recording_id": "20261202T031522Z_a3f10007",
 *            "offset_ms": 0, "url": "rtmps://video.unifiedsec.com.au:1936/live",
 *            "key": "<camera_id>?user=cam&pass=<one-time token>", "duration_s": 300, "speed": 1 }
 *   stop:  { "type": "stop_playback" }
 *
 * A new play_recording replaces the one playing (seek, or another recording): with the same url
 * and key the connection is kept and the new frames follow at once; with another address it
 * reconnects. url and key are checked and kept exactly as live_stream's (memory only, never
 * logged in full). Reported in every check-in as sitesentry.playback (ss_play_status_json).
 *
 * Pure (cJSON and the C library, and the card's file calls through ss_recfs_ops_t), so the
 * command, the state machine, the seek, the pacing, the frame conversion and the card reads are
 * tested on the build computer (test/play_test.c, against FileX on a RAM disk while a recording
 * is being written). The camera side is ss_play_glue.c.
 */
#ifndef SS_PLAY_H
#define SS_PLAY_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"
#include "ss_live.h"
#include "ss_recmp4.h"
#include "ss_recfs.h"
#include "ss_recmode.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SS_PLAY_DURATION_MIN_S      30
#define SS_PLAY_DURATION_MAX_S      600
#define SS_PLAY_DURATION_DEFAULT_S  300
#define SS_PLAY_OFFSET_MAX_MS       (24u * 3600u * 1000u)
#define SS_PLAY_REASON_LEN          SS_LIVE_REASON_LEN
/* the queue the camera keeps filled ahead of the video server (frames) */
#define SS_PLAY_AHEAD_FRAMES        4
/* a frame this late is not caught up on: the clock moves with it (no burst of frames) */
#define SS_PLAY_LATE_MS             500u

/** A play_recording or stop_playback command as read from the reply. */
typedef struct {
    bool stop;                            /* stop_playback */
    bool tls;
    char recording_id[SS_REC_ID_LEN];
    uint32_t offset_ms;
    char url[SS_LIVE_URL_MAX + 1];
    char key[SS_LIVE_KEY_MAX + 1];
    uint16_t duration_s;
} ss_play_cmd_t;

/**
 * Reads a play_recording payload: recording_id (a recording id), offset_ms (whole number 0 to
 * 24 h, default 0), url and key (as live_stream), duration_s (30 to 600, default 300), speed
 * (only 1 in this version; default 1). recording_id is copied first, so a refused command still
 * says which recording it was for. Returns false with a reason.
 */
bool ss_parse_play_recording(const cJSON *obj, ss_play_cmd_t *out, char *reason, size_t reason_len);
/** stop_playback: no fields (any are ignored). */
void ss_parse_stop_playback(ss_play_cmd_t *out);

/* ---------- the state reported to the portal (sitesentry.playback) ---------- */

typedef enum {
    SS_PLAY_OFF = 0,        /* nothing asked for, or stopped by stop_playback */
    SS_PLAY_STARTING,       /* connecting, or reading the recording */
    SS_PLAY_PLAYING,        /* frames are going out */
    SS_PLAY_ENDED,          /* finished by itself; reason says why. Stays until the next command */
    SS_PLAY_FAILED,         /* refused or gave up; reason says why. Stays until the next command */
} ss_play_state_t;

/** "off", "starting", "playing", "ended", "failed" */
const char *ss_play_state_name(ss_play_state_t s);

typedef enum {
    SS_PLAY_DO_NOTHING = 0,
    SS_PLAY_DO_CONNECT,     /* stop any portal stream, then connect for playback to job */
    SS_PLAY_DO_DISCONNECT,  /* stop the playback stream (only that one) */
} ss_play_do_t;

/** What the recording being played is, once it is read (for the portal: a change of size or
 *  frame rate between two recordings is where the portal may reconnect its viewer). */
typedef struct {
    uint32_t duration_ms;
    uint16_t width, height;
    uint8_t fps;
    uint32_t start_ms;      /* where it really starts: the key frame at or before offset_ms */
    bool open;              /* still being recorded: it plays up to what is on the card */
} ss_play_info_t;

typedef struct {
    ss_play_state_t state;
    char reason[SS_PLAY_REASON_LEN];
    char recording_id[SS_REC_ID_LEN];
    bool want;                           /* the portal wants playback now */
    /* the connection (as ss_live_t) */
    uint32_t gen, sent_gen;
    uint64_t until_ms;
    bool tls;
    char url[SS_LIVE_URL_MAX + 1];
    char key[SS_LIVE_KEY_MAX + 1];
    /* the recording: bumped by every play_recording (the reader loads it afresh) */
    uint32_t fgen;
    uint32_t offset_ms;
    ss_play_info_t info;
    uint32_t position_ms;
    bool notify;                         /* check in now (started, ended, failed) */
} ss_play_t;

typedef struct {
    uint32_t gen;
    bool tls;
    char url[SS_LIVE_URL_MAX + 1];
    char key[SS_LIVE_KEY_MAX + 1];
} ss_play_job_t;

void ss_play_init(ss_play_t *p);

/**
 * An accepted play_recording or stop_playback. Start: keeps the recording, offset and address and
 * (re)starts the lease (duration_s from now). The same address as the one playing keeps the
 * connection (only the recording changes); another one reconnects. Stop: off, address wiped.
 */
void ss_play_request(ss_play_t *p, const ss_play_cmd_t *c, uint64_t now_ms);

/**
 * A refused play_recording: failed with the reason (and the recording it was for), and whatever
 * was playing stops. The portal sees it in sitesentry.playback as well as in failed_command_ids.
 */
void ss_play_refuse(ss_play_t *p, const char *recording_id, const char *reason);

/** Something else took the video push (live_stream started): ended with reason. */
void ss_play_preempt(ss_play_t *p, const char *reason);

/**
 * One pass of the connection worker (the live video task): what to do now. gate is the power gate
 * now (NULL when allowed); link what the RTMP push is doing for playback (SS_LIVE_LINK_NONE when
 * the push is not playback's). On SS_PLAY_DO_CONNECT, job gets the address (wiped after use).
 */
ss_play_do_t ss_play_step(ss_play_t *p, uint64_t now_ms, const char *gate, ss_live_link_t link, ss_play_job_t *job);
/** The worker's connect for job gen ended. A stale gen is ignored. */
void ss_play_connected(ss_play_t *p, uint32_t gen, bool ok, const char *reason);

/** The reader: the recording to load now, when fgen differs from *have (then *have = fgen). */
bool ss_play_take_file(ss_play_t *p, uint32_t *have, char *recording_id, size_t idn, uint32_t *offset_ms);
/** The reader loaded recording fgen (ok: playing from info->start_ms) or could not (failed). */
void ss_play_loaded(ss_play_t *p, uint32_t fgen, bool ok, const ss_play_info_t *info, const char *reason);
/** The reader's position in recording fgen (ms from the recording's start). */
void ss_play_position(ss_play_t *p, uint32_t fgen, uint32_t position_ms);
/** Recording fgen came to its end (ended) or could not go on (failed, when failed is true). */
void ss_play_finished(ss_play_t *p, uint32_t fgen, bool failed, const char *reason);

/** True once after a change the portal should hear about at once. */
bool ss_play_take_notify(ss_play_t *p);

/**
 * sitesentry.playback: { "state", "recording_id", "position_ms", "duration_ms", "width",
 * "height", "fps", "reason" } ("reason" only when ended or failed; nothing is added while off
 * with no recording).
 */
void ss_play_status_json(const ss_play_t *p, cJSON *sitesentry);

/* ---------- the recording's frames ---------- */

/** The frame to start from: the last key frame at or before offset_ms (the first key frame when
 *  none is before it); t->count when the track has no key frame. */
uint32_t ss_play_seek(const ss_rectrack_t *t, uint32_t offset_ms);
/** The frame rate from the track's times (rounded; 0 with fewer than two frames). */
uint8_t ss_play_fps(const ss_rectrack_t *t);
/** Byte offset in the .mp4 of frame i (the frames before it added up). */
uint64_t ss_play_offset_of(const ss_rectrack_t *t, uint32_t i);
/** The largest frame in the track (bytes). */
uint32_t ss_play_max_frame(const ss_rectrack_t *t);
/**
 * An MP4 sample (4 byte big-endian NAL lengths) made into Annex B in place (each length becomes
 * 00 00 00 01). Returns 0, or -1 when the lengths do not add up to len (a damaged frame).
 */
int ss_play_to_annexb(uint8_t *buf, uint32_t len);

/* ---------- pacing ---------- */

typedef enum {
    SS_PLAY_TICK_SEND = 0,  /* frame cur->next is due now */
    SS_PLAY_TICK_WAIT,      /* not yet: *wait_ms */
    SS_PLAY_TICK_HOLD,      /* a detect burst: nothing goes out, the clock stops */
    SS_PLAY_TICK_END,       /* no more frames in the track */
} ss_play_tick_t;

typedef struct {
    const ss_rectrack_t *t;
    uint32_t first, next;
    uint64_t next_off;       /* byte offset of frame next in the .mp4 */
    uint64_t t0_ms;          /* when frame first is due (uptime) */
    uint32_t ts_base;        /* the stream time of frame first */
    bool holding;
    uint64_t hold_since;
    uint32_t held_ms;        /* in all (for the log and the tests) */
    uint32_t sent;
} ss_play_cur_t;

/** Starts at frame `first` now; ts_base: the stream time it goes out with (stream times only grow). */
void ss_play_cur_start(ss_play_cur_t *c, const ss_rectrack_t *t, uint32_t first, uint64_t now_ms, uint32_t ts_base);
/** The track grew (a recording still being written was read again): the frames go on. */
void ss_play_cur_track(ss_play_cur_t *c, const ss_rectrack_t *t);
/**
 * What to do now. burst: a detect burst is running (alarm photos go first: nothing is sent and
 * the clock is stopped until it ends, so the recording carries on where it was). A frame more
 * than SS_PLAY_LATE_MS late moves the clock on instead of sending a run of frames at once.
 */
ss_play_tick_t ss_play_cur_tick(ss_play_cur_t *c, uint64_t now_ms, bool burst, uint32_t *wait_ms);
/** The stream time for frame next. */
uint32_t ss_play_cur_ts(const ss_play_cur_t *c);
/** Where frame next is in the recording (ms from its start). */
uint32_t ss_play_cur_pos(const ss_play_cur_t *c);
/** Frame next went out. */
void ss_play_cur_sent(ss_play_cur_t *c);
/** The stream time to start the next recording at (just after the last frame sent). */
uint32_t ss_play_cur_next_base(const ss_play_cur_t *c);

/* ---------- reading the card ---------- */

typedef struct {
    const ss_recfs_ops_t *ops;
    void *fd;
} ss_play_src_t;

/** Opens the recording's .mp4 for reading. 0 or < 0. */
int ss_play_src_open(ss_play_src_t *s, const ss_recfs_ops_t *ops, const ss_reckey_t *key);
/** Reads n bytes at off. 0, or < 0 (a short read is an error). */
int ss_play_src_read(ss_play_src_t *s, uint64_t off, uint8_t *buf, uint32_t n);
void ss_play_src_close(ss_play_src_t *s);

/* plain reasons (each under 64 characters) */
#define SS_PLAY_WHY_NO_CARD     "there is no SD card in the camera"
#define SS_PLAY_WHY_CARD        "the SD card cannot be read"
#define SS_PLAY_WHY_GONE        "the camera no longer has this recording"
#define SS_PLAY_WHY_DAMAGED     "the recording is damaged on the SD card"
#define SS_PLAY_WHY_READ        "the recording could not be read from the SD card"
#define SS_PLAY_WHY_FORMAT      "the SD card is being formatted"
#define SS_PLAY_WHY_RECOVERY    "the camera is in recovery, recordings are off for now"
#define SS_PLAY_WHY_SAFE_MODE   "the camera is in safe mode"
#define SS_PLAY_WHY_NOT_READY   "recordings are not running on this camera"
#define SS_PLAY_WHY_MEMORY      "not enough memory on the camera to play it"
#define SS_PLAY_WHY_SPEED       "only normal speed (1) is supported"
#define SS_PLAY_WHY_END         "the end of the recording"
#define SS_PLAY_WHY_END_OPEN    "the recording was still being made"
#define SS_PLAY_WHY_TIME        "the playback time ran out"
#define SS_PLAY_WHY_LIVE        "live view started"
#define SS_PLAY_WHY_SERVER      "the video server did not take the recording"
#define SS_PLAY_WHY_STOPPED     "the stream was stopped on the camera"

#ifdef __cplusplus
}
#endif

#endif /* SS_PLAY_H */
