/**
 * @file ss_proto.h
 * @brief SiteSentry fork (patch 2): the portal's reply commands and the camera's acks.
 *
 * Pure: cJSON and the C library only, no RTOS and no hardware, so it is unit tested on the
 * build computer (Custom/Services/SiteSentry/test/proto_test.c).
 *
 * The portal answers each upload with   { "ok": true, "commands": [ { "id", "type", ... } ] }
 * (src/gateway/ne301/reply.ts in the portal). The camera:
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
} ss_cmd_type_t;

typedef struct {
    char id[SS_ID_LEN];
    ss_cmd_type_t type;
    bool valid;                  /* false: refuse it, with reason */
    char reason[SS_REASON_LEN];
    union {
        uint8_t capture_count;   /* 1 to 3 */
        uint16_t check_minute;   /* minutes after midnight, camera's local time */
        uint8_t confidence_pct;  /* 30 to 90 */
    } u;
} ss_command_t;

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

/** The ids carried by one upload, so they can be cleared when it is answered 2xx. */
typedef struct {
    char ids[SS_PENDING_MAX][SS_ID_LEN];
    uint8_t count;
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
