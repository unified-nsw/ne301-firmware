/**
 * @file ss_recmode.h
 * @brief SiteSentry fork (us-v4.3.1-13): Recording mode, the parts that decide things.
 *
 * Lucas, 2026-12-02 (docs/PORTAL-CHANGES.md section 19): each camera has a mode, set by staff:
 * clips (an alarm clip uploaded per detect burst, 9004), recording (new: detection-driven
 * recordings kept on the SD card, uploaded only when someone asks to play one) or off.
 *
 * Pure (cJSON and the C library only, no RTOS and no hardware), so every rule is tested on the
 * build computer (test/rec_test.c):
 *
 *  1. set_record_mode and upload_recording: the commands, their limits and refusals.
 *  2. The recorder: a queue of encoded H.264 frames from the live stream, in one memory arena.
 *     While the camera waits ("standby") it is the pre-roll: the last pre_s seconds, from a key
 *     frame. A detection starts a recording at the latest key frame at least pre_s before it;
 *     every later detection extends it; it stops post_s after the last one; at max_s it rolls
 *     into a new file at a key frame. Frames decided for a file wait in the same arena until
 *     the writer task has put them on the card (the bounded queue). When the writer falls
 *     behind and the arena is full, new frames are dropped up to the next key frame, counted.
 *  3. Two small rules for check-ins: a rate limit (a check-in when a recording closes) and the
 *     power source watch (decision 229: a check-in at once when mains power goes or comes back).
 *
 * The files on the card (ss_recmp4.h, ss_recfs.h), the index (ss_recindex.h) and the camera
 * side (ss_rec_glue.c) are separate.
 */
#ifndef SS_RECMODE_H
#define SS_RECMODE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"
#include "ss_power.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- 1. the commands ---------- */

typedef enum {
    SS_RECMODE_OFF = 0,
    SS_RECMODE_CLIPS,
    SS_RECMODE_RECORDING,
} ss_recmode_t;

#define SS_REC_PRE_DEFAULT_S    2
#define SS_REC_PRE_MAX_S        3
#define SS_REC_POST_DEFAULT_S   5
#define SS_REC_POST_MIN_S       2
#define SS_REC_POST_MAX_S       30
#define SS_REC_MAX_DEFAULT_S    300
#define SS_REC_MAX_MIN_S        30
#define SS_REC_MAX_MAX_S        600

typedef struct {
    ss_recmode_t mode;
    uint8_t pre_s;               /* seconds kept before the first detection */
    uint8_t post_s;              /* seconds recorded after the last detection */
    uint16_t max_s;              /* longest file; a longer recording rolls into a new file */
} ss_recmode_cfg_t;

/** "off", "clips", "recording" */
const char *ss_recmode_name(ss_recmode_t m);
void ss_recmode_defaults(ss_recmode_cfg_t *c);
/**
 * Reads a set_record_mode payload (also the saved copy): mode (required: off, clips,
 * recording), pre_s 0 to 3 (2), post_s 2 to 30 (5), max_s 30 to 600 (300), whole numbers.
 */
bool ss_parse_record_mode(const cJSON *obj, ss_recmode_cfg_t *out, char *reason, size_t reason_len);

/** The SD card as the recorder sees it (sitesentry.sd.status). */
typedef enum {
    SS_SD_UNKNOWN = 0,           /* not looked at yet (just started) */
    SS_SD_OK,
    SS_SD_MISSING,
    SS_SD_ERROR,
    SS_SD_READ_ONLY,
    SS_SD_FULL_CYCLING,          /* ok, and full: the oldest recordings are being overwritten */
} ss_sd_status_t;

/** "ok", "missing", "error", "read_only", "full_cycling" ("ok" for unknown) */
const char *ss_sd_status_name(ss_sd_status_t s);
/** The plain reason for staff, or NULL when ok. */
const char *ss_sd_status_reason(ss_sd_status_t s, bool full_of_other_files);

/* refusal wording (at most 63 characters: the ack's reason field) */
#define SS_REC_WHY_BATTERY    "the camera is on battery power, recording needs mains power"
#define SS_REC_WHY_CLIPS_BATTERY "the camera is on battery power, clips need mains power"
#define SS_REC_WHY_LOW_POWER  "the camera is in low power mode, set Power mode to Full speed"
#define SS_REC_WHY_NO_CARD    "no SD card"
#define SS_REC_WHY_CARD_BAD   "no SD card: the card in the camera cannot be written"

/**
 * Whether set_record_mode is refused, and why (NULL: accepted). Off is always accepted. Clips
 * and recording need mains or solar power (after the override); recording also needs Power mode
 * Full speed and a card that can be written. SS_SD_UNKNOWN (the card not checked yet) is
 * accepted when a card is in (card_in).
 */
const char *ss_recmode_refusal(ss_recmode_t mode, ss_power_t power, bool stays_awake, ss_sd_status_t sd, bool card_in);

/**
 * The mode and the clips switch move together (contract: switching to recording turns clip
 * uploads off and vice versa). set_record_mode: clips_enabled follows the mode (the clip length,
 * lead-in and size set_clips gave are kept).
 */
void ss_recmode_switch(ss_recmode_t *mode, bool *clips_enabled, ss_recmode_t to);
/** set_clips (or the web page's clips switch): on means mode clips; off leaves recording alone. */
void ss_recmode_on_set_clips(ss_recmode_t *mode, bool clips_enabled);
/** The mode at start-up: the saved one, or clips/off from the clip settings of a camera from before 9013. */
ss_recmode_t ss_recmode_initial(bool have_saved, ss_recmode_t saved, bool clips_enabled);

/** What recording depends on, read fresh on every pass of the SiteSentry task. */
typedef struct {
    ss_recmode_t mode;
    bool detect_on;              /* set_detect enabled */
    bool safe_mode;              /* the start-up guard tripped */
    bool stays_awake;            /* Power mode Full speed */
    ss_power_t power;            /* effective (override applied) */
    bool low_battery;            /* solar, battery low (the clips rule, 9005) */
    bool live;                   /* live snapshots running (the detect loop waits) */
    int armed;                   /* -1 no schedule, 0 disarmed, 1 armed */
    bool record_while_disarmed;
    ss_sd_status_t sd;
    bool recording;              /* a recording is being made now */
} ss_rec_inputs_t;

/** True while the pre-roll should be kept and detections recorded (the clips rule, plus the card). */
bool ss_rec_wanted(const ss_rec_inputs_t *in);
/**
 * sitesentry.recording.state: "off" (mode not recording), "recording", "waiting" (armed and
 * watching), "disarmed", "detect_off", "paused_on_battery", "paused_low_battery",
 * "paused_low_power", "safe_mode", "paused_live", "no_card", "card_error", "checking_card".
 */
const char *ss_rec_state(const ss_rec_inputs_t *in);

/* ---------- upload_recording ---------- */

#define SS_REC_ID_LEN          32     /* "20261202T031522Z_a3f10007" is 25 */
#define SS_REC_CMD_ID_LEN      64
#define SS_REC_URL_MAX         1536
#define SS_REC_HEADERS_MAX     4
#define SS_REC_HEADER_NAME     40
#define SS_REC_HEADER_VALUE    256

typedef struct {
    char name[SS_REC_HEADER_NAME];
    char value[SS_REC_HEADER_VALUE];
} ss_rec_header_t;

typedef struct {
    char recording_id[SS_REC_ID_LEN];
    char url[SS_REC_URL_MAX];
    ss_rec_header_t headers[SS_REC_HEADERS_MAX];
    uint8_t header_count;
    int64_t expires_at;          /* seconds since 1970, 0 when not given */
    uint32_t max_bytes;          /* 0 when not given */
    bool replace;                /* us-v4.3.1-21: the player's upload (ss_recup_admit) */
} ss_recup_cmd_t;

/**
 * Reads an upload_recording payload: recording_id (the recording, as listed in recordings_new;
 * the command's own "id" is the command id, as for every command), url (https only, used
 * exactly as given), headers (optional, at most 4, never one the camera sets itself),
 * expires_at and max_bytes (optional). Returns false with a reason.
 */
bool ss_parse_upload_recording(const cJSON *obj, ss_recup_cmd_t *out, char *reason, size_t reason_len);

/** What the reply's command list keeps of an upload_recording (the rest is read again when done). */
typedef struct {
    char recording_id[SS_REC_ID_LEN];
} ss_recup_ref_t;
/** Checks an upload_recording exactly as ss_parse_upload_recording and keeps only the recording id. */
bool ss_check_upload_recording(const cJSON *obj, ss_recup_ref_t *out, char *reason, size_t reason_len);

/* ---------- the upload queue (us-v4.3.1-21, "replace") ---------- */

/*
 * The waiting and in-flight upload_recording requests, by slot (the glue keeps each slot's URL
 * and headers beside it, same index). A request with "replace": true is the portal's player
 * asking for a recording to watch now:
 *  - every earlier replace request still waiting ends at once with the reason "replaced"; one
 *    in flight is marked cancel (the sender stops at its next piece and reports "replaced");
 *  - the same recording already waiting or in flight with replace is not started again: the new
 *    command id is added to it (an alias) and gets the same result;
 *  - replace requests are sent before the others; an upload in flight without replace (a
 *    download, evidence) is never cut.
 * Without replace a request queues as before. The same command id again is a duplicate.
 */
#define SS_RECUP_SLOTS     4
#define SS_RECUP_ALIASES   3

typedef struct {
    bool used;
    bool replace;
    bool in_flight;
    volatile bool cancel;        /* replaced while in flight: read by the sender without the lock */
    uint32_t seq;                /* arrival order */
    char rec_id[SS_REC_ID_LEN];
    char cmd_id[SS_REC_CMD_ID_LEN];
    uint8_t alias_n;
    char alias[SS_RECUP_ALIASES][SS_REC_CMD_ID_LEN];
} ss_recup_slot_t;

typedef struct {
    ss_recup_slot_t s[SS_RECUP_SLOTS];
    uint32_t next_seq;
} ss_recup_q_t;

typedef enum {
    SS_RECUP_NEW = 0,            /* a slot was taken (*slot) */
    SS_RECUP_DUPLICATE,          /* this command id is already there: nothing to do */
    SS_RECUP_ALIAS,              /* joined the same recording's replace request (*slot) */
    SS_RECUP_FULL,               /* no free slot */
} ss_recup_admit_t;

/* The ids a request ended with, to report: the command id first, then its aliases. */
typedef struct {
    int slot;                    /* the slot it held, -1 for an alias pushed out */
    char rec_id[SS_REC_ID_LEN];
    uint8_t n;
    char cmd[1 + SS_RECUP_ALIASES][SS_REC_CMD_ID_LEN];
} ss_recup_ended_t;

void ss_recup_q_init(ss_recup_q_t *q);
/* Admits a request. Replace requests it ends while waiting are cleared and listed in ended (up to
 * ended_cap; *ended_n of them); an alias pushed out of a full list is listed there too. */
ss_recup_admit_t ss_recup_admit(ss_recup_q_t *q, const char *cmd_id, const char *rec_id, bool replace, int *slot,
                                ss_recup_ended_t *ended, int ended_cap, int *ended_n);
/* The next slot to send among those ready[i] (time to try): replace first, then oldest. -1: none. */
int ss_recup_pick(const ss_recup_q_t *q, const bool ready[SS_RECUP_SLOTS]);
/* The slot's ids, for its results, and clears it. */
void ss_recup_end(ss_recup_q_t *q, int slot, ss_recup_ended_t *out);

/* ---------- 2. the recorder ---------- */

#define SS_REC_CLASS_PERSON   0x01
#define SS_REC_CLASS_VEHICLE  0x02

/**
 * The recording class of a COCO label: person; car, truck, bus, motorcycle and bicycle are
 * vehicle (the labels detect mode alerts on). 0 for anything else.
 */
uint8_t ss_rec_class_of(const char *label);
/** Adds the class names in mask to a JSON array: "person", "vehicle". */
void ss_rec_classes_json(cJSON *arr, uint8_t mask);

#define SS_RECQ_DISCARD  0xFFFFu      /* entry.file: not to be written */
#define SS_RECQ_FILES    16           /* files remembered (in flight at once is a few at most) */
#define SS_RECQ_PARAM_MAX 128         /* SPS or PPS bytes compared for a roll */

typedef enum {
    SS_RECQ_OFF = 0,          /* not wanted: frames are not kept */
    SS_RECQ_STANDBY,          /* the pre-roll */
    SS_RECQ_RECORDING,
} ss_recq_state_t;

typedef enum {
    SS_RECQ_END_NONE = 0,
    SS_RECQ_END_QUIET,        /* post_s after the last detection: the normal end */
    SS_RECQ_END_MAX,          /* max_s reached: rolled into a new file */
    SS_RECQ_END_BYTES,        /* the file size limit: rolled */
    SS_RECQ_END_PARAMS,       /* the encoder restarted with new settings (set_video): rolled */
    SS_RECQ_END_STOPPED,      /* recording stopped being wanted (disarmed, mode, power) */
} ss_recq_end_t;

typedef struct {
    uint32_t off;
    uint32_t size;
    uint32_t ts_ms;
    uint16_t file;            /* 0: not decided (pre-roll), SS_RECQ_DISCARD, else the file number */
    uint8_t key;
    uint8_t pad;
} ss_recq_entry_t;

typedef struct {
    uint16_t number;          /* 0: slot unused */
    bool closed;              /* no more frames will be added */
    ss_recq_end_t why;
    uint8_t classes;
    uint8_t peak_pct;
    uint32_t first_ts_ms;
    uint32_t last_ts_ms;
    uint32_t frames;
    uint32_t bytes;           /* Annex B bytes decided for it */
} ss_recq_file_t;

typedef struct {
    uint8_t *arena;
    uint32_t cap;
    ss_recq_entry_t *tab;
    uint16_t tab_cap;
    uint16_t first;
    uint16_t count;
    uint16_t decided;         /* the oldest `decided` entries are decided (write or discard) */
    ss_recq_state_t state;
    uint32_t pre_ms, post_ms, max_ms;
    uint32_t roll_bytes;      /* a file is rolled before it would pass this */
    uint32_t last_det_ms;
    uint8_t det_classes;      /* the latest detection's classes and confidence (carried into a roll) */
    uint8_t det_peak;
    bool start_at_key;        /* recording, waiting for the first key frame (empty pre-roll) */
    bool skip_to_key;         /* frames were dropped: nothing more until a key frame */
    uint16_t file;            /* the file being recorded (valid while RECORDING) */
    uint16_t last_file;       /* the last number given out */
    uint32_t gop_ms;          /* the last key frame interval seen */
    uint32_t gop_bytes;       /* the bytes of the last whole GOP */
    uint32_t gop_acc_bytes;
    uint32_t last_key_ms;
    bool have_key;
    uint8_t sps[SS_RECQ_PARAM_MAX];
    uint8_t pps[SS_RECQ_PARAM_MAX];
    uint8_t sps_len, pps_len;
    uint32_t dropped;         /* frames dropped while recording (since start) */
    uint32_t dropped_standby; /* pre-roll frames that did not fit (writer behind) */
    ss_recq_file_t files[SS_RECQ_FILES];
} ss_recq_t;

void ss_recq_init(ss_recq_t *q, uint8_t *arena, uint32_t cap, ss_recq_entry_t *tab, uint16_t tab_cap);
/** pre, post and max in milliseconds; roll_bytes the file size limit (Annex B bytes). */
void ss_recq_config(ss_recq_t *q, uint32_t pre_ms, uint32_t post_ms, uint32_t max_ms, uint32_t roll_bytes);
/**
 * Wanted (armed or recording while disarmed, mains, the card writable...) or not. Not wanted
 * ends a recording (SS_RECQ_END_STOPPED) and forgets the pre-roll; frames already decided for a
 * file stay for the writer.
 */
void ss_recq_set_wanted(ss_recq_t *q, bool wanted);
/**
 * A detection at now_ms (classes from ss_rec_class_of, confidence 0 to 100). Starts a recording
 * from the pre-roll, or extends the one running. Ignored while off.
 */
void ss_recq_detect(ss_recq_t *q, uint32_t now_ms, uint8_t classes, uint8_t peak_pct);
/** One encoded frame (Annex B) from the stream; copied into the arena when it is wanted. */
void ss_recq_push(ss_recq_t *q, const uint8_t *data, uint32_t size, uint32_t ts_ms, bool key);
/** Ends the recording when no frame has come for a while (the stream stopped): call with now. */
void ss_recq_tick(ss_recq_t *q, uint32_t now_ms);

/* the writer's side */
/** The k-th oldest decided entry (k < q->decided). */
const ss_recq_entry_t *ss_recq_peek(const ss_recq_t *q, uint16_t k);
/** Frees the n oldest decided entries (written or discarded). */
void ss_recq_release(ss_recq_t *q, uint16_t n);
/** The file record for a number (NULL when it is not remembered). */
const ss_recq_file_t *ss_recq_file(const ss_recq_t *q, uint16_t number);
/** True when no decided frame of that file is still in the queue. */
bool ss_recq_file_drained(const ss_recq_t *q, uint16_t number);
/** Bytes held now (decided and pre-roll). */
uint32_t ss_recq_bytes(const ss_recq_t *q);

/* ---------- 3. check-in rules ---------- */

/** At most one check-in per min_gap_ms for one reason; a request inside the gap waits for it. */
typedef struct {
    uint64_t last_ms;
    bool ever;
    bool pending;
} ss_soon_t;
void ss_soon_request(ss_soon_t *s);
/** True (and the request is taken) when a requested check-in may go now. */
bool ss_soon_due(ss_soon_t *s, uint64_t now_ms, uint32_t min_gap_ms);

#define SS_REC_CLOSE_CHECKIN_GAP_MS  10000u   /* a recording closed: at most one check-in per 10 s */
#define SS_POWER_CHECKIN_GAP_MS      30000u   /* the power source changed: at most one per 30 s */
#define SS_POWER_WATCH_CONFIRM       2        /* readings in a row before a change counts */

/**
 * Decision 229: the power source the hardware reports (power_detected), watched for a change
 * between mains and battery. A reading of unknown is ignored; the first known reading only sets
 * the starting point; a change counts once SS_POWER_WATCH_CONFIRM readings in a row agree.
 */
typedef struct {
    ss_power_t settled;
    ss_power_t candidate;
    uint8_t seen;
} ss_powerwatch_t;
void ss_powerwatch_init(ss_powerwatch_t *w);
/** True when this reading confirms a change (mains to battery or back). */
bool ss_powerwatch_step(ss_powerwatch_t *w, ss_power_t detected);

#ifdef __cplusplus
}
#endif

#endif /* SS_RECMODE_H */
