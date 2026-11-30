/**
 * @file ss_clip.h
 * @brief SiteSentry fork: alarm clips (Lucas, 2026-11-30: "playback of events"). The parts
 *        that decide things, kept pure (cJSON and the C library only) so they are unit tested on
 *        the build computer (test/clip_test.c):
 *
 *  1. The recorder: a rolling buffer of encoded H.264 frames from the live stream. While the
 *     camera waits ("standby") it keeps the last few seconds, always starting at a key frame.
 *     When a detect burst starts it keeps everything from a key frame at least pre_ms before
 *     the trigger until post_ms after it, then stops ("done") so the frames can be written out.
 *  2. The clip list: every clip the camera holds, from recording to "the portal has it", with
 *     the rules for asking the portal for an upload address (a one-time signed upload URL),
 *     retrying, backing off, giving up, and making room.
 *  3. The wire: what an upload or check-in says about clips (clips_waiting, clip_done,
 *     clips_lost), and the portal's clip_upload reply field.
 *
 * The firmware side (the video hub subscription, files, the HTTPS PUT) is ss_clip_glue.c.
 */
#ifndef SS_CLIP_H
#define SS_CLIP_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"
#include "ss_mp4.h"
#include "ss_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- 1. the recorder ---------- */

typedef enum {
    SS_REC_IDLE = 0,     /* not keeping anything */
    SS_REC_STANDBY,      /* keeping the last pre_ms (or more, up to a key frame) */
    SS_REC_RECORDING,    /* a clip is being recorded: keeping everything */
    SS_REC_DONE,         /* the clip is complete; frames are left alone until reset */
} ss_rec_state_t;

typedef struct {
    uint32_t off;        /* where its bytes start in the arena */
    uint32_t size;
    uint32_t ts_ms;
    uint8_t key;
} ss_rec_entry_t;

typedef enum {
    SS_REC_END_NONE = 0,
    SS_REC_END_TIME,     /* reached post_ms after the trigger: the normal end */
    SS_REC_END_BYTES,    /* the arena (max_mb) is full: a shorter clip */
    SS_REC_END_FRAMES,   /* the frame table is full: a shorter clip */
} ss_rec_end_t;

typedef struct {
    uint8_t *arena;
    uint32_t cap;
    ss_rec_entry_t *tab;
    uint16_t tab_cap;
    uint16_t first;      /* index in tab of the oldest frame */
    uint16_t count;
    ss_rec_state_t state;
    uint32_t pre_ms;
    uint32_t post_ms;
    uint32_t trigger_ms;
    uint32_t end_ms;
    bool end_set;        /* end_ms known (false until the first frame of an empty recording) */
    ss_rec_end_t ended;
    uint32_t dropped_while_recording;   /* frames that did not fit (never in standby) */
} ss_rec_t;

void ss_rec_init(ss_rec_t *r, uint8_t *arena, uint32_t cap, ss_rec_entry_t *tab, uint16_t tab_cap);
/** Back to standby (pre-roll) or idle, forgetting every frame. */
void ss_rec_reset(ss_rec_t *r, bool standby, uint32_t pre_ms);
/**
 * Starts a clip at now_ms: keeps from the latest key frame at or before now_ms - pre_ms (or the
 * oldest held) and records until now_ms + post_ms. From idle (or standby with nothing held yet)
 * the clip starts at the next key frame and lasts post_ms from it. False when a clip is
 * already being recorded or waiting to be written (the new burst shares it).
 */
bool ss_rec_trigger(ss_rec_t *r, uint32_t now_ms, uint32_t pre_ms, uint32_t post_ms);
/**
 * One encoded frame from the stream. Copies it into the arena when it is wanted. Returns the
 * state after it (SS_REC_DONE once the clip is complete).
 */
ss_rec_state_t ss_rec_push(ss_rec_t *r, const uint8_t *data, uint32_t size, uint32_t ts_ms, bool key);
/** The frames held, oldest first, for the muxer (pointers into the arena). */
uint32_t ss_rec_frames(const ss_rec_t *r, ss_mp4_frame_t *out, uint32_t max);
/** Bytes held now. */
uint32_t ss_rec_bytes(const ss_rec_t *r);
/** Milliseconds from the first frame held to the last. */
uint32_t ss_rec_span_ms(const ss_rec_t *r);

/* ---------- 2. the clip list ---------- */

#define SS_CLIP_MAX            8      /* clips held at once (SD); fewer on flash, below */
#define SS_CLIP_MAX_ON_FLASH   3
#define SS_CLIP_LOST_MAX       8
#define SS_CLIP_URL_MAX        1536   /* a Supabase signed upload URL is about 400 to 700 characters */
#define SS_CLIP_HEADERS_MAX    4
#define SS_CLIP_HEADER_NAME    40
#define SS_CLIP_HEADER_VALUE   256
/* SS_CLIP_REPORT_MAX (clips listed in one upload, in each list) is in ss_proto.h */
#define SS_CLIP_REFUSALS_MAX   5      /* the server refused the PUT this many times: give up */
#define SS_CLIP_MAX_AGE_S      (7u * 24u * 3600u)   /* not uploaded within a week: give up */
#define SS_CLIP_URL_NO_CLOCK_MS (10u * 60u * 1000u) /* how long a URL is used when the clock is not set */
#define SS_CLIP_URL_MARGIN_S   30     /* stop using a URL this long before it expires */
#define SS_CLIP_RETRY_MIN_MS   15000u
#define SS_CLIP_RETRY_MAX_MS   (5u * 60u * 1000u)

typedef enum {
    SS_CLIP_FREE = 0,
    SS_CLIP_RECORDING,   /* in the recorder, not written yet */
    SS_CLIP_READY,       /* written; needs an upload URL from the portal */
    SS_CLIP_HAVE_URL,    /* has a URL; the PUT is due at next_try_ms */
    SS_CLIP_UPLOADED,    /* the PUT was answered 2xx: report clip_done until the portal confirms */
} ss_clip_state_t;

typedef struct {
    char name[SS_CLIP_HEADER_NAME];
    char value[SS_CLIP_HEADER_VALUE];
} ss_clip_header_t;

typedef struct {
    ss_clip_state_t state;
    uint32_t seq;                 /* order of arrival (ties in ts) */
    char image_id[SS_ID_LEN];     /* the burst's first photo: the event it belongs to */
    uint8_t fs;                   /* where the file is: 0 the camera's flash, 1 the SD card */
    int64_t ts;                   /* when the burst started, seconds since 1970 (0: clock not set) */
    uint32_t duration_ms;
    uint32_t bytes;
    uint16_t width, height;
    char sha256[65];
    uint8_t refusals;             /* PUTs the server refused (4xx or 5xx) */
    uint8_t net_failures;         /* PUTs that did not get an answer, in a row (backoff) */
    uint64_t next_try_ms;         /* uptime */
    /* the portal's upload address: kept in memory only, never written to flash */
    char upload_id[SS_ID_LEN];
    char url[SS_CLIP_URL_MAX];
    ss_clip_header_t headers[SS_CLIP_HEADERS_MAX];
    uint8_t header_count;
    uint64_t url_until_ms;        /* uptime after which the URL is not used */
    uint32_t max_bytes;
    bool offered_while_recording;
} ss_clip_t;

typedef struct {
    char image_id[SS_ID_LEN];
    char reason[SS_REASON_LEN];
} ss_clip_lost_t;

typedef struct {
    ss_clip_t c[SS_CLIP_MAX];
    ss_clip_lost_t lost[SS_CLIP_LOST_MAX];
    uint8_t lost_count;
    uint32_t next_seq;
} ss_clips_t;

void ss_clips_init(ss_clips_t *l);
/** A new clip being recorded. Returns its index, or -1 when every slot is taken. */
int ss_clips_add_recording(ss_clips_t *l, const char *image_id, int64_t ts);
int ss_clips_find(const ss_clips_t *l, const char *image_id);
/** Holds on to the reason a clip will never come, to report it (clips_lost); frees the slot. */
void ss_clips_lose(ss_clips_t *l, int idx, const char *reason);
/** As ss_clips_lose for a clip that never got a slot (or whose slot is gone). */
void ss_clips_lose_id(ss_clips_t *l, const char *image_id, const char *reason);
/** Clips held on one file system (fs 0 flash, 1 SD), and their bytes. */
uint32_t ss_clips_count_on(const ss_clips_t *l, uint8_t fs, uint64_t *bytes);
/**
 * The clip to remove to make room on fs: the oldest written one (READY, HAVE_URL or
 * UPLOADED) there. -1 if none. DECISION: oldest first, like the SD card's own rule in
 * DESIGN.md ("overwriting the oldest first"); the newest alarm matters most.
 */
int ss_clips_oldest_on(const ss_clips_t *l, uint8_t fs);
/** True for a written clip older than SS_CLIP_MAX_AGE_S (only when the clock is set): give it up. */
bool ss_clip_too_old(const ss_clip_t *c, int64_t now_unix);

/* ---------- the portal's upload address (reply field clip_upload) ---------- */

typedef struct {
    char id[SS_ID_LEN];
    char image_id[SS_ID_LEN];
    char url[SS_CLIP_URL_MAX];
    ss_clip_header_t headers[SS_CLIP_HEADERS_MAX];
    uint8_t header_count;
    int64_t expires_at;           /* seconds since 1970; 0 not given */
    uint32_t max_bytes;           /* 0 not given */
} ss_clip_offer_t;

/**
 * Reads clip_upload from a reply body: one object, or an array of up to max objects. An entry
 * that is not usable (no id or image_id, not an https URL, a header it may not set) is left
 * out. Returns how many were read.
 */
int ss_clips_parse_offers(const char *body, size_t len, ss_clip_offer_t *out, int max);

typedef enum {
    SS_OFFER_TAKEN = 0,          /* the clip will be uploaded with it */
    SS_OFFER_UNKNOWN,            /* no clip with that image_id: reported as lost */
    SS_OFFER_TOO_BIG,            /* the clip is over max_bytes: given up, reported as lost */
    SS_OFFER_SAME,               /* the same address again: nothing changes */
} ss_offer_result_t;

/**
 * Applies an offer. now_unix is the camera's clock (0 or less when not set). A clip that was
 * already uploaded and is offered a new address is uploaded again (the portal did not find
 * it in Storage).
 */
ss_offer_result_t ss_clips_apply_offer(ss_clips_t *l, const ss_clip_offer_t *o, uint64_t now_ms, int64_t now_unix);
/** The index ss_clips_apply_offer acted on (-1 for SS_OFFER_UNKNOWN). */
int ss_clips_offer_index(const ss_clips_t *l, const ss_clip_offer_t *o);
/** A clip just written: READY, or straight to HAVE_URL when the portal sent its address while it was recording. */
void ss_clips_written(ss_clips_t *l, int idx, uint64_t now_ms);

/**
 * The clip whose PUT is due now (-1 if none). A URL that has run out sends its clip back to
 * READY (it is then listed so the portal sends a new one).
 */
int ss_clips_next_put(ss_clips_t *l, uint64_t now_ms);

/**
 * The PUT's outcome: status is the HTTP status, or 0 when there was no answer (no network,
 * a time-out, the PUT paused too long for a burst). Returns true when the clip should be given
 * up, with the reason: the caller deletes its file and calls ss_clips_lose.
 */
bool ss_clips_put_result(ss_clips_t *l, int idx, int status, uint64_t now_ms, char *reason, size_t reason_len);

/* ---------- what an upload says, and the portal's confirmation ---------- */

/* ss_clip_sent_t (the image ids one upload reported) is in ss_proto.h */

/**
 * Adds to an upload's JSON, only when there is something to say:
 *   "clips_waiting": [ { "image_id", "state": "recording"|"ready"|"uploading", "ts", "bytes", "duration_ms" } ]
 *   "clip_done":     [ { "id", "image_id", "bytes", "duration_ms", "sha256", "width", "height", "content_type" } ]
 *   "clips_lost":    [ { "image_id", "reason" } ]
 * at most SS_CLIP_REPORT_MAX in each, newest first.
 */
void ss_clips_add_to_upload(const ss_clips_t *l, cJSON *root, ss_clip_sent_t *sent);

/**
 * The upload carrying *sent was answered 2xx. Lost clips it reported are forgotten. Uploaded
 * clips it reported are done: their indexes go to remove[] (the caller deletes the files and
 * then calls ss_clips_free). Returns how many. A clip given a new address in the same reply is
 * not done (it is uploaded again).
 */
int ss_clips_confirm(ss_clips_t *l, const ss_clip_sent_t *sent, int *remove, int max);
void ss_clips_free(ss_clips_t *l, int idx);

/* ---------- the record kept beside each file (survives a restart) ---------- */

/** The clip's record as JSON (no URL: that is a short-lived secret and stays in memory). */
cJSON *ss_clip_to_json(const ss_clip_t *c);
/** Reads a record back; the clip comes back READY, or UPLOADED (clip_done is sent again). */
bool ss_clip_from_json(const cJSON *j, ss_clip_t *c);
/** The file name for a clip, from its image id: letters, digits, '-' and '_' kept, 40 at most. */
void ss_clip_base_name(const char *image_id, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif

#endif /* SS_CLIP_H */
