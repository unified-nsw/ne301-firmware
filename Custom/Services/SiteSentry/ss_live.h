/**
 * @file ss_live.h
 * @brief SiteSentry fork (us-v4.3.1-6): live video on demand, the reply command live_stream.
 *
 * Lucas, 2026-11-30: the stock RTMP push (Application Management, RTMP) streams all the time
 * once switched on. Bench: the camera streamed to our MediaMTX server and WebRTC playback had
 * about 1 s of delay. live_stream lets the portal start a stream only while someone watches:
 *
 *   start: { "type": "live_stream", "url": "rtmps://video.unifiedsec.com.au:1936/live",
 *            "key": "<camera_id>?user=cam&pass=<one-time token>", "duration_s": 120 }
 *   stop:  { "type": "live_stream", "stop": true }
 *
 * The URL and key are kept in memory only: never written to flash (the installer's own RTMP
 * settings are never touched) and never logged in full (ss_live_mask).
 *
 * Pure (cJSON and the C library only, no RTOS, no hardware), so the command, the masking, the
 * power gate and the state machine (timer, replace, stop) are tested on the build computer
 * (test/live_test.c). The camera side is ss_live_glue.c.
 */
#ifndef SS_LIVE_H
#define SS_LIVE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"
#include "ss_power.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SS_LIVE_URL_MAX          200    /* bytes, "rtmps://host:port/app" */
#define SS_LIVE_KEY_MAX          255    /* bytes, "<camera_id>?user=cam&pass=<token>" */
#define SS_STREAM_DURATION_MIN_S   30
#define SS_STREAM_DURATION_MAX_S   600
#define SS_STREAM_DURATION_DEFAULT_S 120
/* live_stream_reason: up to 127 characters (was 64 until us-v4.3.1-6; the portal takes 200).
 * The certificate reason with its hint is the longest, under 100. */
#define SS_LIVE_REASON_LEN       128
/* url + "/" + key, and room for the masked form */
#define SS_LIVE_FULL_MAX         (SS_LIVE_URL_MAX + 1 + SS_LIVE_KEY_MAX + 1)

/** A live_stream command as read from the reply. */
typedef struct {
    bool stop;                           /* true: stop a running stream (url and key not read) */
    bool tls;                            /* rtmps:// */
    char url[SS_LIVE_URL_MAX + 1];
    char key[SS_LIVE_KEY_MAX + 1];
    uint16_t duration_s;
} ss_live_stream_cmd_t;

/**
 * Reads a live_stream payload. Start: url (rtmp:// or rtmps://, host[:port]/app, nothing
 * else), key (1 to 255 printable ASCII characters, no space and no "/"), duration_s (whole
 * number 30 to 600, default 120). Stop: "stop": true. Returns false with a reason.
 */
bool ss_parse_live_stream(const cJSON *obj, ss_live_stream_cmd_t *out, char *reason, size_t reason_len);

/** The URL check alone (also used by the tests): rtmp:// or rtmps://, host[:port]/app. */
bool ss_live_url_ok(const char *url, bool *tls);
/** The key check alone: 1 to 255 printable ASCII characters, no space, no "/". */
bool ss_live_key_ok(const char *key);

/**
 * The stream address for a log line, with its secrets hidden: url + "/" + key, where the key's
 * query values are replaced by "***" (all but "user"), and a key with no query (a stock style
 * stream key, itself the secret) is replaced by "***" as a whole. Never NULL; out is always
 * terminated.
 */
void ss_live_mask(const char *url, const char *key, char *out, size_t out_len);

/**
 * The power gate, the same as detect mode's: mains or solar power (after the override), and
 * Power mode "Full speed". NULL when allowed, else the reason the portal sees.
 */
const char *ss_live_gate(ss_power_t effective, bool stays_awake);

/* ---------- the state reported to the portal (sitesentry.live_stream) ---------- */

typedef enum {
    SS_LIVE_OFF = 0,        /* no stream */
    SS_LIVE_STARTING,       /* connecting (or reconnecting after a drop) */
    SS_LIVE_ON,             /* streaming */
    SS_LIVE_FAILED,         /* gave up; reason says why. Stays until the next live_stream */
} ss_live_state_t;

/** "off", "starting", "on", "failed" */
const char *ss_live_state_name(ss_live_state_t s);

/** What the camera's RTMP push is doing for the portal's stream, as the glue sees it. */
typedef enum {
    SS_LIVE_LINK_NONE = 0,  /* no portal stream in the RTMP service */
    SS_LIVE_LINK_CONNECTING,/* connecting or reconnecting */
    SS_LIVE_LINK_UP,        /* streaming */
    SS_LIVE_LINK_LOST,      /* the RTMP service gave up (too many reconnects) */
} ss_live_link_t;

typedef enum {
    SS_LIVE_DO_NOTHING = 0,
    SS_LIVE_DO_CONNECT,     /* stop any portal stream, then connect to job (url, key) */
    SS_LIVE_DO_DISCONNECT,  /* stop the portal stream */
} ss_live_do_t;

typedef struct {
    uint32_t gen;
    bool tls;
    char url[SS_LIVE_URL_MAX + 1];
    char key[SS_LIVE_KEY_MAX + 1];
} ss_live_job_t;

typedef struct {
    ss_live_state_t state;
    char reason[SS_LIVE_REASON_LEN];   /* when failed */
    bool want;                         /* the portal wants a stream now */
    uint32_t gen;                      /* bumped by every start with a new address */
    uint32_t sent_gen;                 /* the start last handed to the worker */
    uint64_t until_ms;                 /* uptime when the stream stops by itself */
    bool tls;
    char url[SS_LIVE_URL_MAX + 1];
    char key[SS_LIVE_KEY_MAX + 1];
    bool notify;                       /* the state became on or failed: check in now */
} ss_live_t;

void ss_live_init(ss_live_t *l);

/**
 * A live_stream command (already checked and allowed by the gate). Start: keeps the URL and key
 * and (re)starts the timer: the stream stops duration_s after now. A start while a stream runs
 * replaces the URL and key (the worker reconnects); a start with the same URL and key only
 * restarts the timer. Stop: off, the worker disconnects, the address is wiped.
 */
void ss_live_request(ss_live_t *l, const ss_live_stream_cmd_t *c, uint64_t now_ms);

/**
 * One pass of the worker: what to do now. gate is ss_live_gate() now (NULL when allowed), link
 * what the RTMP service is doing for the portal. On SS_LIVE_DO_CONNECT, job gets the address
 * (the caller wipes it after use). Turns the stream off when its time is up, failed when the gate
 * closes or the link is lost.
 */
ss_live_do_t ss_live_step(ss_live_t *l, uint64_t now_ms, const char *gate, ss_live_link_t link, ss_live_job_t *job);

/** The worker's connect for job gen ended: ok, or failed with a reason. A stale gen is ignored. */
void ss_live_result(ss_live_t *l, uint32_t gen, bool ok, const char *reason);

/**
 * The certificate reason with a hint from the verify flags (ss_tls_why, at most two reasons):
 * "the video server's certificate was refused (not from a trusted root)". With no flags, just
 * SS_LIVE_WHY_CERT. out holds SS_LIVE_REASON_LEN.
 */
void ss_live_cert_reason(uint32_t verify_flags, char *out, size_t n);

/** True once after the state became on or failed (a check-in tells the portal at once). */
bool ss_live_take_notify(ss_live_t *l);

/* plain reasons (each under 64 characters) */
#define SS_LIVE_WHY_BATTERY    "the camera is on battery power, live video needs mains power"
#define SS_LIVE_WHY_LOW_POWER  "the camera is in low power mode, set Power mode to Full speed"
#define SS_LIVE_WHY_INSTALLER  "the installer's RTMP stream is on, switch it off on the camera"
#define SS_LIVE_WHY_UNREACHED  "could not reach the video server"
#define SS_LIVE_WHY_CERT       "the video server's certificate was refused"
#define SS_LIVE_WHY_REFUSED    "the video server refused the stream, check the stream key"
#define SS_LIVE_WHY_LOST       "the connection to the video server was lost"
#define SS_LIVE_WHY_MEMORY     "not enough memory on the camera for the stream"
#define SS_LIVE_WHY_VIDEO      "the camera's video stream did not start"
#define SS_LIVE_WHY_STOPPED    "the stream was stopped on the camera's web page"
#define SS_LIVE_WHY_FAILED     "the stream could not be started"

#ifdef __cplusplus
}
#endif

#endif /* SS_LIVE_H */
