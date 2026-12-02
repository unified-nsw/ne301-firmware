/**
 * @file ss_wake.h
 * @brief SiteSentry fork (us-v4.3.1-8): instant wake, the pure part.
 *
 * Lucas, 2026-12-01 (the shared contract, docs/PORTAL-CHANGES.md section 15): a mains or solar
 * camera keeps one MQTT-over-TLS connection to the portal's wake server and subscribes to its own
 * topic, ss/<camera_id>/wake. A message there carries no command and no data: it only means
 * "check in now", and the camera checks in through its normal check-in path (the authenticated
 * HTTPS upload), where every command still arrives. A forged wake can at worst cause one extra
 * check-in.
 *
 * The portal sets it up with the reply command
 *
 *   { "type": "set_wake", "enabled": true, "host": "video.unifiedsec.com.au", "port": 8883,
 *     "username": "<camera_id>", "password": "<wake key>", "topic": "ss/<camera_id>/wake" }
 *   { "type": "set_wake", "enabled": false }
 *
 * This file holds everything that needs no RTOS and no hardware, so it is tested on the build
 * computer (test/wake_test.c): the command and its limits, the masking of the wake key for logs,
 * the power gate, the connection state reported to the portal (sitesentry.wake and wake_reason),
 * the reconnect back-off, and the coalescing of wakes into check-ins. The MQTT client itself is
 * CamThink's own (Custom/Hal/Network/mqtt_client, ss_wake_link.c); the task, storage and calls
 * into the rest of the camera are in ss_wake_glue.c.
 */
#ifndef SS_WAKE_H
#define SS_WAKE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"
#include "ss_power.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- the command (set_wake) ---------- */

#define SS_WAKE_HOST_MAX      100    /* bytes, a lower case DNS name */
#define SS_WAKE_USER_MAX      128    /* bytes, printable ASCII, no space */
#define SS_WAKE_TOPIC_MAX     128    /* bytes, printable ASCII, no space, no + or # */
#define SS_WAKE_PASS_MIN      16     /* bytes, URL safe characters */
#define SS_WAKE_PASS_MAX      128

typedef struct {
    bool enabled;
    uint16_t port;
    char host[SS_WAKE_HOST_MAX + 1];
    char username[SS_WAKE_USER_MAX + 1];
    char password[SS_WAKE_PASS_MAX + 1];   /* the wake key: never logged, wiped after use */
    char topic[SS_WAKE_TOPIC_MAX + 1];
} ss_wake_cfg_t;

/* the refusal reasons (each under 64 characters, the camera's limit for a command reason) */
#define SS_WAKE_BAD_ENABLED   "enabled must be true or false"
#define SS_WAKE_BAD_HOST      "host must be a lower case DNS name, at most 100 bytes"
#define SS_WAKE_BAD_PORT      "port must be 1 to 65535"
#define SS_WAKE_BAD_USER      "username must be 1 to 128 printable characters, no space"
#define SS_WAKE_BAD_PASS      "password must be 16 to 128 URL safe characters"
#define SS_WAKE_BAD_TOPIC     "topic must be 1 to 128 printable characters, no space, + or #"

/**
 * Reads a set_wake payload. enabled (true or false) is required. With enabled true, host, port,
 * username, password and topic are all required and checked:
 *  - host: a lower case DNS name (labels of a-z, 0-9 and "-", not starting or ending with "-",
 *    joined by "."), at most 100 bytes; a name whose last label is all digits (an IP address) is
 *    refused, as the certificate check needs a name;
 *  - port: a whole number 1 to 65535;
 *  - username and topic: 1 to 128 bytes of printable ASCII (0x21 to 0x7E, so no space); the topic
 *    has no "+" or "#" (no wildcards);
 *  - password: 16 to 128 bytes of URL safe characters: A-Z, a-z, 0-9, "-", "_", "." and "~"
 *    (RFC 3986 unreserved; base64url and hex are both inside it).
 * With enabled false nothing else is read. saved: the camera's own saved copy, which has no
 * password (the wake key is kept apart, see ss_wake_glue.c), so the password is not required.
 * Returns false with a reason (one of SS_WAKE_BAD_*).
 */
bool ss_parse_wake(const cJSON *obj, bool saved, ss_wake_cfg_t *out, char *reason, size_t reason_len);

/** The single checks, also used by the tests. */
bool ss_wake_host_ok(const char *host);
bool ss_wake_text_ok(const char *s, size_t max);          /* username: 1..max printable, no space */
bool ss_wake_topic_ok(const char *topic);
bool ss_wake_pass_ok(const char *pass);

/** The saved copy for /sitesentry.json: everything except the password. */
cJSON *ss_wake_to_json(const ss_wake_cfg_t *c);

/** True when two settings would make the same connection (the password included). */
bool ss_wake_same(const ss_wake_cfg_t *a, const ss_wake_cfg_t *b);

/**
 * The settings for a log line, with the wake key hidden:
 * "mqtts://<username>:***@<host>:<port> topic <topic>". Never holds any part of the password.
 */
void ss_wake_describe(const ss_wake_cfg_t *c, char *out, size_t out_len);

/** Wipes a secret so it does not linger in memory (volatile: not optimised away). */
void ss_wake_wipe(void *p, size_t n);

/* ---------- the power gate ---------- */

#define SS_WAKE_WHY_BATTERY   "the camera is on battery power, instant wake needs mains or solar power"
#define SS_WAKE_WHY_LOW_POWER "the camera is in low power mode, set Power mode to Full speed"
#define SS_WAKE_WHY_SAFE      "the camera is in safe mode after restarting several times"
#define SS_WAKE_WHY_HELD            "off for this start: the camera restarted while connecting instant wake last time"
#define SS_WAKE_WHY_RECOVERY        "off while the camera recovers after restarting in a loop"
#define SS_WAKE_WHY_WEBHOOK   "the camera's webhook is not set up"
#define SS_WAKE_WHY_KEY       "the wake key is missing on the camera, send set_wake again"

/**
 * Whether the camera may hold the wake connection now. NULL when allowed, else the reason
 * reported as wake_reason. DECISION (brief: "battery cameras do not use it"): mains or solar
 * power after the override, and Power mode "Full speed" (in Low power the camera sleeps as soon
 * as its wake-up task is done). Not in safe mode (the start-up guard turns new work off), not
 * without a webhook (a wake could not be answered with a check-in), and not without the key.
 */
const char *ss_wake_gate(ss_power_t effective, bool stays_awake, bool safe_mode, bool webhook_on, bool have_key);

/* ---------- the state reported to the portal (sitesentry.wake) ---------- */

typedef enum {
    SS_WAKE_OFF = 0,        /* not set up (or set_wake enabled false) */
    SS_WAKE_CONNECTING,     /* first try after it was set up, the camera started or the gate opened */
    SS_WAKE_CONNECTED,      /* connected and subscribed to its topic */
    SS_WAKE_FAILED,         /* not connected; wake_reason says why. Retries go on in the background */
} ss_wake_state_t;

/** "off", "connecting", "connected", "failed" */
const char *ss_wake_state_name(ss_wake_state_t s);

/* wake_reason: at most 100 characters (the contract's limit) */
#define SS_WAKE_REASON_MAX    100
#define SS_WAKE_REASON_LEN    (SS_WAKE_REASON_MAX + 1)

/* reasons from the connection (ss_wake_link.c) */
#define SS_WAKE_WHY_UNREACHED "could not reach the wake server"
#define SS_WAKE_WHY_CERT      "the wake server's certificate was refused"
#define SS_WAKE_WHY_LOGIN     "the wake server refused the camera's login"
#define SS_WAKE_WHY_REFUSED   "the wake server refused the connection"
#define SS_WAKE_WHY_TOPIC     "the wake server refused the camera's topic"
#define SS_WAKE_WHY_NO_ANSWER "the wake server did not answer"
#define SS_WAKE_WHY_LOST      "the connection to the wake server was lost"
#define SS_WAKE_WHY_MEMORY    "not enough memory on the camera for instant wake"
#define SS_WAKE_WHY_FAILED    "instant wake could not start"

/**
 * A SUBACK return code that refuses the subscription: 0x80 or above. MQTT 3.1.1 has only 0x80
 * ("failure"); MQTT 5 reason codes 0x80 and up are all refusals, and some brokers send those on
 * 3.1.1 too (NanoMQ 0.25.7 answers a subscription its access list refuses with 0x87, "not
 * authorized"). 0x00 to 0x02 are the granted QoS.
 */
bool ss_wake_suback_refused(uint8_t code);

/** What the MQTT connection is doing, as the glue sees it. */
typedef enum {
    SS_WAKE_LINK_NONE = 0,      /* no client running */
    SS_WAKE_LINK_CONNECTING,    /* client started, not yet subscribed */
    SS_WAKE_LINK_UP,            /* connected and subscribed */
    SS_WAKE_LINK_DOWN,          /* the client gave up on this try (with a reason) */
} ss_wake_link_t;

typedef enum {
    SS_WAKE_DO_NOTHING = 0,
    SS_WAKE_DO_CONNECT,         /* stop any client, then start a fresh one with the settings now */
    SS_WAKE_DO_DISCONNECT,      /* stop the client (and free its memory) */
} ss_wake_do_t;

/* the reconnect back-off (contract): 5 s, 10 s, 30 s, then every 60 s */
#define SS_WAKE_BACKOFF_1_MS        5000u
#define SS_WAKE_BACKOFF_2_MS        10000u
#define SS_WAKE_BACKOFF_3_MS        30000u
#define SS_WAKE_BACKOFF_MAX_MS      60000u
/* DECISION: the back-off starts again only once a connection has stayed up this long (one
 * keepalive), so a server that accepts and drops at once is not hammered every 5 seconds */
#define SS_WAKE_STABLE_MS           60000u
/* DECISION: a try that has not reached "subscribed" in this time is given up and retried */
#define SS_WAKE_TRY_TIMEOUT_MS      30000u
/* DECISION: the first try after the camera starts waits as long as the first check-in, so the
 * network has had time to come up (ss_checkin.h SS_CHECKIN_FIRST_DELAY_MS) */
#define SS_WAKE_FIRST_DELAY_MS      15000u

/** The wait after `failures` failed tries in a row (1 or more). */
uint32_t ss_wake_backoff_ms(uint32_t failures);

typedef struct {
    ss_wake_state_t state;
    char reason[SS_WAKE_REASON_LEN];   /* when failed */
    uint32_t failures;                 /* tries in a row that did not stay up */
    uint64_t next_try_ms;              /* uptime of the next try */
    uint64_t not_before_ms;            /* no try before this uptime (the first delay after a start) */
    uint64_t try_started_ms;           /* uptime the running try started (0: none) */
    uint64_t up_since_ms;              /* uptime the connection came up (0: not up) */
    uint32_t used_gen;                 /* the settings generation last acted on (0: none yet) */
    bool active;                       /* a client was started and not yet stopped */
    bool notify;                       /* changed in a way the portal should hear at once */
} ss_wake_t;

/** At start: not_before_ms is the uptime of the first allowed try. */
void ss_wake_init(ss_wake_t *w, uint64_t not_before_ms);

/**
 * One pass of the worker. enabled and gen: the settings now (gen goes up whenever they change);
 * gate: ss_wake_gate() now (NULL when allowed); link and link_reason: what the client is doing.
 * Returns what to do. Rules:
 *  - not enabled: off, and the client is stopped;
 *  - gate closed: failed with the gate's reason, the client is stopped, and the next try is at
 *    once when the gate opens;
 *  - new settings: the client is started afresh (state connecting);
 *  - up: connected (once it has stayed up SS_WAKE_STABLE_MS the back-off starts again);
 *  - a try that went down, or did not come up in SS_WAKE_TRY_TIMEOUT_MS: failed with the reason
 *    (a connection that was up: SS_WAKE_WHY_LOST), the client is stopped (its memory freed), and
 *    the next try is after ss_wake_backoff_ms(). While retrying the state stays failed with the
 *    last reason (it does not flicker to connecting).
 */
ss_wake_do_t ss_wake_step(ss_wake_t *w, uint64_t now_ms, bool enabled, uint32_t gen, const char *gate,
                          ss_wake_link_t link, const char *link_reason);

/**
 * True once after a change the portal should hear at once: to connected, to failed (or a new
 * reason while failed), and away from connected (DECISION: the portal holds a connected camera
 * at the slow check-in interval, so it must hear at once when that stops).
 */
bool ss_wake_take_notify(ss_wake_t *w);

/**
 * The certificate reason with a hint from the verify flags (ss_tls_why, at most two reasons):
 * "the wake server's certificate was refused (not from a trusted root)". At most 100 characters.
 */
void ss_wake_cert_reason(uint32_t verify_flags, char *out, size_t n);

/* ---------- coalescing wakes into check-ins ---------- */

/* contract: a wake is answered with a check-in within 1 second, at most one every 2 seconds */
#define SS_WAKE_MIN_GAP_MS          2000u

/**
 * Wakes are counted by the MQTT client's task (a sequence number that only goes up); the
 * SiteSentry task, which sends every check-in, follows them here. A burst of wakes becomes one
 * check-in; a wake that arrives while a check-in is being sent gets one more check-in after it,
 * no sooner than SS_WAKE_MIN_GAP_MS after the start of the one before. Any check-in counts
 * (a regular one as well): it fetches whatever the portal had queued when it was sent.
 */
typedef struct {
    uint32_t seen_seq;       /* the wake sequence number already covered */
    bool pending;            /* a wake is waiting for a check-in */
    bool have_last;
    uint64_t last_start_ms;  /* uptime of the start of the last check-in */
    uint64_t heard_ms;       /* uptime the oldest waiting wake was noticed (for the log) */
} ss_wake_coalesce_t;

void ss_wake_coalesce_init(ss_wake_coalesce_t *c, uint32_t seq);
/** Called on every pass with the wake sequence number now: true when a check-in is due for a wake. */
bool ss_wake_coalesce_due(ss_wake_coalesce_t *c, uint64_t now_ms, uint32_t seq);
/** A check-in (any) starts now; seq is the wake sequence number read just before it. */
void ss_wake_coalesce_started(ss_wake_coalesce_t *c, uint64_t now_ms, uint32_t seq);

#ifdef __cplusplus
}
#endif

#endif /* SS_WAKE_H */
