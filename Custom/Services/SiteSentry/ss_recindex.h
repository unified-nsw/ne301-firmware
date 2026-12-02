/**
 * @file ss_recindex.h
 * @brief SiteSentry fork (us-v4.3.1-13): Recording mode, the index of the recordings on the SD
 *        card. Pure (cJSON and the C library only), tested on the build computer
 *        (test/rec_test.c, and against FileX itself in test/recfs_test.c).
 *
 * A recording's id is its start time and a per-start counter, like the photos' image ids:
 *   "20261202T031522Z_a3f10007": start 2026-12-02 03:15:22 UTC, boot tag a3f1, counter 0007
 * ("00000000T000000Z_..." when the camera's clock was not set). Stable and unique per camera.
 *
 * DECISION: the card holds its own index, a journal (/rec/index.log): fixed 64 byte records,
 * each with a CRC, only ever appended (opened, closed, gone, acknowledged), read back at start-up
 * and whenever a card is put in, and rewritten in one go (to a new file, then renamed) when it has
 * grown to twice what it describes. So the index survives restarts, power cuts and card swaps
 * with the card it describes; a damaged or half-written record is skipped. In memory each
 * recording takes 24 bytes (32768 at most: 768 KB, from the PSRAM pool, grown as needed).
 */
#ifndef SS_RECINDEX_H
#define SS_RECINDEX_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t start;              /* seconds since 1970 (0: the clock was not set) */
    uint16_t tag;                /* random per start-up */
    uint16_t seq;                /* 0 to 9999 */
} ss_reckey_t;

#define SS_REC_DIR        "/rec"
#define SS_REC_JOURNAL    "/rec/index.log"
#define SS_REC_JOURNAL_TMP "/rec/index.tmp"
#define SS_REC_PATH_MAX   64

/** "20261202T031522Z_a3f10007" (out at least 26 bytes) */
void ss_reckey_id(const ss_reckey_t *k, char *out, size_t n);
bool ss_reckey_parse(const char *id, ss_reckey_t *k);
bool ss_reckey_eq(const ss_reckey_t *a, const ss_reckey_t *b);
/** "/rec/20261202" (UTC day), "/rec/20261202/<id>.mp4", "/rec/20261202/<id>.idx" */
void ss_reckey_paths(const ss_reckey_t *k, char *dir, char *mp4, char *idx, size_t n);
/** "2026-12-02T03:15:22Z" (out at least 21 bytes) */
void ss_rec_iso(uint32_t unix_s, char *out, size_t n);

/* ---------- the index in memory ---------- */

#define SS_RECE_OPEN       0x01  /* being recorded, or cut short and not recovered yet */
#define SS_RECE_NEW_ACKED  0x02  /* the portal has it in recordings_new */
#define SS_RECE_GONE       0x04  /* overwritten or lost: listed in recordings_gone */
#define SS_RECE_CUT        0x08  /* recovered after a power cut or a pulled card: shorter */
#define SS_RECE_REMOVED    0x80  /* gone and acknowledged: a hole, compacted away */

typedef enum {
    SS_RECGONE_NONE = 0,
    SS_RECGONE_OVERWRITTEN,      /* the card was full: the oldest made room */
    SS_RECGONE_TOO_MANY,         /* the index was full (SS_RECINDEX_LIMIT) */
    SS_RECGONE_CUT,              /* cut short before any frame reached the card */
    SS_RECGONE_MISSING,          /* its files are not on the card (or damaged) */
    SS_RECGONE_CARD,             /* the card was replaced by another one */
    SS_RECGONE_WRITE,            /* the card failed while it was being written */
} ss_recgone_t;

const char *ss_recgone_text(ss_recgone_t r);

typedef struct {
    uint32_t start;
    uint16_t tag, seq;
    uint32_t duration_ms;
    uint32_t bytes;              /* the MP4 the portal receives (ftyp, moov, mdat) */
    uint16_t width, height;
    uint8_t classes, peak_pct;
    uint8_t flags;
    uint8_t reason;              /* ss_recgone_t when GONE */
} ss_recent_t;

#define SS_RECINDEX_LIMIT 32768u

typedef struct {
    ss_recent_t *e;
    uint32_t count;              /* entries, holes included, in the order they were opened */
    uint32_t cap;
    uint32_t limit;              /* SS_RECINDEX_LIMIT, smaller in tests */
    uint32_t holes;
    /* grows e to bytes (realloc-like); NULL: fixed capacity */
    void *(*grow)(void *old, size_t bytes);
    uint32_t card_id;            /* the card's own random id (its journal's first record) */
} ss_recindex_t;

void ss_recindex_init(ss_recindex_t *ix, ss_recent_t *buf, uint32_t cap, void *(*grow)(void *, size_t));
/** Forgets every entry (keeps the memory). */
void ss_recindex_clear(ss_recindex_t *ix);
int32_t ss_recindex_find(const ss_recindex_t *ix, const ss_reckey_t *k);
/** A new recording (OPEN). -1 when the index is at its limit (make room first) or out of memory. */
int32_t ss_recindex_open(ss_recindex_t *ix, const ss_reckey_t *k);
/** Live (not gone, not removed) recordings, open ones included. */
uint32_t ss_recindex_live(const ss_recindex_t *ix);
/** Closed and kept: what the portal can play. */
typedef struct {
    uint32_t count;
    uint32_t oldest, newest;     /* start times (0 when the clock was not set for it) */
    uint64_t bytes;
    uint32_t unreported;         /* closed, not yet acknowledged in recordings_new */
    uint32_t gone_unreported;
} ss_recspan_t;
void ss_recindex_span(const ss_recindex_t *ix, ss_recspan_t *out);
/** The oldest closed recording that is not gone and not pinned (being uploaded); -1 if none. */
int32_t ss_recindex_oldest(const ss_recindex_t *ix, const ss_reckey_t *pinned);
/** us-v4.3.1-18: the same with two pins (an upload and a playback); either may be NULL. */
int32_t ss_recindex_oldest2(const ss_recindex_t *ix, const ss_reckey_t *pin_a, const ss_reckey_t *pin_b);
/** Removes the holes (call when nothing holds an index into the table). */
void ss_recindex_compact(ss_recindex_t *ix);

/* ---------- the journal (64 byte records) ---------- */

#define SS_RECJ_BYTES 64u
#define SS_RECJ_MAGIC 0x4a525353u    /* "SSRJ" */

typedef enum {
    SS_RECJ_CARD = 1,            /* first record: the card's id */
    SS_RECJ_OPEN,
    SS_RECJ_CLOSE,               /* the recording's facts */
    SS_RECJ_GONE,
    SS_RECJ_ACK_NEW,
    SS_RECJ_ACK_GONE,
    SS_RECJ_SNAP,                /* a whole entry with its flags (a rewritten journal) */
} ss_recj_type_t;

/** Encodes one record about entry e (or only its key, for OPEN and the acks). */
void ss_recj_encode(uint8_t out[SS_RECJ_BYTES], ss_recj_type_t type, const ss_recent_t *e, uint32_t card_id);
/**
 * Applies one record to the index. Returns false when the record is damaged (bad magic or CRC)
 * or does not fit (the index is full); the record is then skipped.
 */
bool ss_recj_apply(ss_recindex_t *ix, const uint8_t in[SS_RECJ_BYTES]);

/* ---------- what uploads and check-ins carry ---------- */

#define SS_REC_REPORT_MAX 50

#define SS_REC_RESULTS_MAX 4   /* recording_done and recording_failed waiting to be confirmed */

typedef struct {
    ss_reckey_t new_keys[SS_REC_REPORT_MAX];
    uint8_t new_count;
    ss_reckey_t gone_keys[SS_REC_REPORT_MAX];
    uint8_t gone_count;
    uint32_t results[SS_REC_RESULTS_MAX];   /* the camera's own numbers for the results it reported */
    uint8_t result_count;
    uint8_t reset;                          /* us-v4.3.1-16: recordings_reset was sent */
} ss_rec_sent_t;

/**
 * Adds "recordings_new" (closed, not acknowledged; newest first, at most SS_REC_REPORT_MAX) and
 * "recordings_gone" (ids, newest first, at most SS_REC_REPORT_MAX), only when not empty.
 */
void ss_recindex_add_to_upload(const ss_recindex_t *ix, cJSON *root, ss_rec_sent_t *sent);
/**
 * The upload carrying *sent was answered 2xx: its recordings are acknowledged. The journal
 * records to append go to out (room for 2 * SS_REC_REPORT_MAX); returns how many.
 */
uint32_t ss_recindex_confirm(ss_recindex_t *ix, const ss_rec_sent_t *sent, uint8_t *out, uint32_t out_max);

/** One recordings_new entry (also used by the tests). */
cJSON *ss_recent_json(const ss_recent_t *e);

#ifdef __cplusplus
}
#endif

#endif /* SS_RECINDEX_H */
