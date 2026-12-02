/**
 * @file ss_proto.h
 * @brief SiteSentry fork (patch 2): the portal's reply commands and the camera's acks.
 *
 * Pure: cJSON and the C library only, no RTOS and no hardware, so it is unit tested on the
 * build computer (Custom/Services/SiteSentry/test/proto_test.c).
 *
 * The portal answers each upload with   { "ok": true, "commands": [ { "id", "type", ... } ] }
 * (src/gateway/ne301/reply.ts in the portal; set_schedule and set_detect are new, see
 * docs/PORTAL-CHANGES.md). The camera:
 *  - checks every command against its own allowlist and limits (the same as the portal's
 *    src/commands/validate.ts), and never acts on anything else;
 *  - acts on each command id at most once, even when the portal sends it again (it resends a
 *    command up to three times until it sees the ack);
 *  - reports the outcome in the next upload, at the top level beside device_info:
 *      "ack_command_ids": ["id", ...],
 *      "failed_command_ids": [ { "id": "...", "reason": "..." }, ... ]
 *    and forgets an outcome only once an upload carrying it was answered with 2xx.
 */
#ifndef SS_PROTO_H
#define SS_PROTO_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"
#include "ss_arming.h"
#include "ss_osd.h"
#include "ss_power.h"
#include "ss_live.h"
#include "ss_wake.h"
#include "ss_venc.h"
#include "ss_image.h"
#include "ss_recmode.h"
#include "ss_recindex.h"
#include "ss_play.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SS_ID_LEN            64     /* a command id is 1 to 63 characters */
#define SS_REASON_LEN        64
#define SS_REPLY_MAX_COMMANDS 8     /* more in one reply are left for the next reply */
#define SS_REPLY_MAX_BYTES   8192   /* a reply body longer than this is not read */
#define SS_DONE_MAX          32     /* ids remembered as done, so a resend is not acted on again */
#define SS_PENDING_MAX       16     /* outcomes waiting to be reported */

typedef enum {
    SS_CMD_UNKNOWN = 0,
    SS_CMD_CAPTURE,
    SS_CMD_SET_CHECK_TIME,
    SS_CMD_SET_CONFIDENCE,
    SS_CMD_REBOOT,
    SS_CMD_UPLOAD_ORIGINAL,
    SS_CMD_SET_SCHEDULE,         /* patch 5 */
    SS_CMD_SET_DETECT,           /* patch 6 */
    SS_CMD_REPORT_HEALTH,        /* Lucas 2026-11-30: send a check-in with fresh health now */
    SS_CMD_SET_CHECKIN_INTERVAL, /* Lucas 2026-11-30: how often to check in */
    SS_CMD_LIVE_SNAPSHOTS,       /* Lucas 2026-11-30: a frame every few seconds, mains or solar */
    SS_CMD_SET_OSD,              /* Lucas 2026-11-30: the bar the camera burns into every photo */
    SS_CMD_SET_POWER,            /* Lucas 2026-11-30: power source override (auto, mains, battery; solar 9005) */
    SS_CMD_SET_CLIPS,            /* Lucas 2026-11-30: a short video clip with each detect burst */
    SS_CMD_LIVE_STREAM,          /* us-v4.3.1-6: live video (RTMP) only while someone watches (ss_live.h) */
    SS_CMD_SET_WAKE,             /* us-v4.3.1-8: instant wake, the wake server's settings (ss_wake.h) */
    SS_CMD_SET_VIDEO,            /* us-v4.3.1-10: live video quality, standard or hd (ss_venc.h) */
    SS_CMD_SET_IMAGE,            /* us-v4.3.1-11: white balance, anti-flicker, indoor or outdoor (ss_image.h) */
    SS_CMD_SET_RECORD_MODE,      /* us-v4.3.1-13: clips, recording or off (ss_recmode.h) */
    SS_CMD_UPLOAD_RECORDING,     /* us-v4.3.1-13: send one recording from the SD card (ss_recmode.h) */
    SS_CMD_FORMAT_SD,            /* us-v4.3.1-16: format the SD card (exFAT), no fields (ss_sdfmt.h) */
    SS_CMD_PLAY_RECORDING,       /* us-v4.3.1-18: play a recording from the SD card over the live video path (ss_play.h) */
    SS_CMD_STOP_PLAYBACK,        /* us-v4.3.1-18: stop it, no fields */
} ss_cmd_type_t;

/* ---------- patch 5: the site's arming schedule on the camera ---------- */

#define SS_TZ_MIN_OFFSET  (-720)   /* UTC-12:00 */
#define SS_TZ_MAX_OFFSET  840      /* UTC+14:00 */

typedef struct {
    bool clear;                  /* true: forget the schedule (the camera goes back to stock behaviour) */
    ss_schedule_t schedule;      /* hours, switch, latest press, offset rules */
    int64_t valid_until_ms;      /* after this the offset rules may be out of date */
} ss_schedule_cmd_t;

/* ---------- patch 6: detection-triggered uploads ---------- */

#define SS_DETECT_INTERVAL_DEFAULT_MS 1000
#define SS_DETECT_INTERVAL_MIN_MS     500
#define SS_DETECT_INTERVAL_MAX_MS     10000
#define SS_DETECT_BURST_DEFAULT       3
#define SS_DETECT_BURST_MAX           5
#define SS_DETECT_GAP_DEFAULT_MS      1000
#define SS_DETECT_GAP_MIN_MS          500
#define SS_DETECT_GAP_MAX_MS          5000
#define SS_DETECT_COOLDOWN_DEFAULT_S  30
#define SS_DETECT_COOLDOWN_MIN_S      5
#define SS_DETECT_COOLDOWN_MAX_S      600

typedef struct {
    bool enabled;                /* capture mode "detect": off by default */
    bool record_while_disarmed;  /* the per-camera "Record during business hours" tick box */
    uint16_t interval_ms;        /* time between looks (one photo plus one AI run each) */
    uint8_t burst;               /* photos per detection, the first one included */
    uint16_t burst_gap_ms;       /* time between photos of a burst */
    uint16_t cooldown_s;         /* quiet time after a burst */
} ss_detect_cfg_t;

/* ---------- check-ins and live snapshots (Lucas, 2026-11-30) ---------- */

#define SS_CHECKIN_MAINS_DEFAULT_S    10
#define SS_CHECKIN_MAINS_MIN_S        5
#define SS_CHECKIN_MAINS_MAX_S        3600
#define SS_CHECKIN_BATTERY_DEFAULT_S  1800
#define SS_CHECKIN_BATTERY_MIN_S      300
#define SS_CHECKIN_BATTERY_MAX_S      86400

typedef struct {
    bool enabled;                /* check-ins on even with no schedule and detect mode off */
    uint16_t mains_s;            /* on mains power */
    uint32_t battery_s;          /* on battery, while the camera is awake */
} ss_checkin_cfg_t;

#define SS_LIVE_INTERVAL_DEFAULT_S    2
#define SS_LIVE_INTERVAL_MIN_S        1
#define SS_LIVE_INTERVAL_MAX_S        10
#define SS_LIVE_DURATION_DEFAULT_S    60
#define SS_LIVE_DURATION_MAX_S        120

typedef struct {
    uint8_t interval_s;          /* time between frames */
    uint8_t duration_s;          /* how long; 0 stops a live view that is running */
} ss_live_cfg_t;

/* ---------- the on-screen display and the power override (Lucas, 2026-11-30) ---------- */

#define SS_OSD_NAME_MAX_BYTES 200   /* a name longer than this (in UTF-8 bytes) is refused */

/**
 * Reads a set_osd payload (also used to reload the saved copy): enabled, show_logo and
 * show_time (true or false, default true), site_name and camera_name (text, default empty;
 * made drawable and cut to SS_OSD_NAME_MAX characters), size and live_view (9003).
 */
bool ss_parse_osd(const cJSON *obj, ss_osd_cfg_t *out, char *reason, size_t reason_len);

/**
 * 9003: "size" ("small", "medium", "large") and "live_view" (true or false) are also read by
 * ss_parse_osd (defaults small and true), but unlike the other fields a set_osd that leaves
 * them out keeps what the camera had (they are often set on the camera's own web page). This
 * copies them from prev into cfg when obj does not carry them.
 */
void ss_osd_keep_unsent(const cJSON *obj, const ss_osd_cfg_t *prev, ss_osd_cfg_t *cfg);

/** Reads a set_power payload: "power": "auto", "mains", "battery" or "solar" (9005) (required). */
bool ss_parse_power(const cJSON *obj, ss_power_override_t *out, char *reason, size_t reason_len);

void ss_checkin_defaults(ss_checkin_cfg_t *c);
bool ss_parse_checkin(const cJSON *obj, ss_checkin_cfg_t *out, char *reason, size_t reason_len);
bool ss_parse_live(const cJSON *obj, ss_live_cfg_t *out, char *reason, size_t reason_len);

/* ---------- alarm clips (Lucas, 2026-11-30: "playback of events") ---------- */

#define SS_CLIPS_DURATION_DEFAULT_S 10
#define SS_CLIPS_DURATION_MIN_S     5
#define SS_CLIPS_DURATION_MAX_S     15
#define SS_CLIPS_PRE_DEFAULT_S      2
#define SS_CLIPS_PRE_MAX_S          3
#define SS_CLIPS_MAX_MB_DEFAULT     4
#define SS_CLIPS_MAX_MB_MIN         1
#define SS_CLIPS_MAX_MB_MAX         8

typedef struct {
    bool enabled;                /* off by default */
    uint8_t duration_s;          /* the whole clip, the lead-in included */
    uint8_t pre_s;               /* lead-in before the detection, from the rolling buffer */
    uint8_t max_mb;              /* the clip's size limit, and the memory kept for it */
} ss_clips_cfg_t;

void ss_clips_defaults(ss_clips_cfg_t *c);
/**
 * Reads a set_clips payload (also the saved copy): enabled (required), duration_s 5 to 15
 * (10), pre_s 0 to 3 (2), max_mb 1 to 8 (4).
 */
bool ss_parse_clips(const cJSON *obj, ss_clips_cfg_t *out, char *reason, size_t reason_len);

/** The default detect settings (off). */
void ss_detect_defaults(ss_detect_cfg_t *d);

/**
 * True for the stock COCO labels the intruder profile alerts on: person; car, truck, bus,
 * motorcycle, bicycle (the portal's src/gateway/ne301/classes.ts).
 */
bool ss_is_target_label(const char *label);

typedef struct {
    char id[SS_ID_LEN];
    ss_cmd_type_t type;
    bool valid;                  /* false: refuse it, with reason */
    char reason[SS_REASON_LEN];
    union {
        uint8_t capture_count;   /* 1 to 3 */
        uint16_t check_minute;   /* minutes after midnight, camera's local time */
        uint8_t confidence_pct;  /* 30 to 90 */
        ss_schedule_cmd_t schedule;
        ss_detect_cfg_t detect;
        ss_checkin_cfg_t checkin;
        ss_live_cfg_t live;
        ss_osd_cfg_t osd;
        ss_power_override_t power;
        ss_clips_cfg_t clips;
        ss_live_stream_cmd_t live_stream;   /* holds the stream key: wiped after use */
        ss_wake_cfg_t wake;                 /* holds the wake key: wiped after use */
        ss_video_quality_t video;           /* set_video */
        ss_image_cmd_t image;               /* set_image */
        ss_recmode_cfg_t record_mode;       /* set_record_mode */
        ss_recup_ref_t upload_recording;    /* upload_recording: the recording; the URL is read from the reply */
        ss_play_cmd_t play;                 /* play_recording, stop_playback: holds the stream key, wiped after use */
    } u;
} ss_command_t;

/**
 * Reads a set_schedule payload (also used to reload the saved copy). Fills *out and returns
 * true, or returns false with a reason. The payload is documented in docs/SITESENTRY.md.
 */
bool ss_parse_schedule(const cJSON *obj, ss_schedule_cmd_t *out, char *reason, size_t reason_len);

/** Reads a set_detect payload (also used to reload the saved copy). */
bool ss_parse_detect(const cJSON *obj, ss_detect_cfg_t *out, char *reason, size_t reason_len);

/**
 * Reads a reply body. Returns how many commands were written to out (at most max). A body
 * that is not JSON, or has no "commands" array, gives 0: that is a stock-style reply, not an
 * error. A command without a usable id is skipped (it could not be acknowledged anyway).
 */
int ss_parse_reply(const char *body, size_t len, ss_command_t *out, int max);

/** Checks one command object; fills *out. Returns false when it has no usable id. */
bool ss_parse_command(const cJSON *obj, ss_command_t *out);

/* ---------- outcomes and acks ---------- */

typedef struct {
    char id[SS_ID_LEN];
    bool ok;
    char reason[SS_REASON_LEN];
} ss_outcome_t;

typedef struct {
    ss_outcome_t done[SS_DONE_MAX];     /* ring, oldest overwritten */
    uint8_t done_count;
    uint8_t done_next;
    ss_outcome_t pending[SS_PENDING_MAX];
    uint8_t pending_count;
} ss_ledger_t;

/** Alarm clips: the image ids one upload reported in clip_done and clips_lost (ss_clip.h). */
#define SS_CLIP_REPORT_MAX 4
typedef struct {
    char done[SS_CLIP_REPORT_MAX][SS_ID_LEN];
    uint8_t done_count;
    char lost[SS_CLIP_REPORT_MAX][SS_ID_LEN];
    uint8_t lost_count;
} ss_clip_sent_t;

/** The ids carried by one upload, so they can be cleared when it is answered 2xx. */
typedef struct {
    char ids[SS_PENDING_MAX][SS_ID_LEN];
    uint8_t count;
    ss_clip_sent_t clips;        /* alarm clips reported in the same upload */
    ss_rec_sent_t rec;           /* us-v4.3.1-13: recordings reported in the same upload */
    bool last_restart;           /* us-v4.3.1-13: sitesentry.last_restart was in it */
} ss_sent_t;

void ss_ledger_init(ss_ledger_t *l);
/** True when this id was already done; *out (optional) gets its outcome. */
bool ss_ledger_done(const ss_ledger_t *l, const char *id, ss_outcome_t *out);
/** Records an outcome: remembered as done, and queued to be reported. */
void ss_ledger_record(ss_ledger_t *l, const char *id, bool ok, const char *reason);
/** Queues a known outcome to be reported again (the portal resent the command: it missed the ack). */
void ss_ledger_report_again(ss_ledger_t *l, const ss_outcome_t *o);
/** Adds ack_command_ids and failed_command_ids to an upload's JSON (only when there is something to say). */
void ss_ledger_add_to_upload(const ss_ledger_t *l, cJSON *root, ss_sent_t *sent);
/** The upload carrying these outcomes was answered 2xx: stop reporting them. */
void ss_ledger_confirm(ss_ledger_t *l, const ss_sent_t *sent);

/** Saves and loads the ledger (as a JSON object), for keeping it across a reboot or sleep. */
cJSON *ss_ledger_to_json(const ss_ledger_t *l);
void ss_ledger_from_json(ss_ledger_t *l, const cJSON *obj);

#ifdef __cplusplus
}
#endif

#endif /* SS_PROTO_H */
