/**
 * @file sd_guard.h
 * @brief SiteSentry fork (us-v4.3.1-14): the SD card's guard, the parts that decide things. Pure
 *        (no HAL, no RTOS), host tested in Custom/Services/SiteSentry/test/cardfault_test.c.
 *
 * Bench, 2 Dec: after a brown-out cut a write on the card 9013 had used, 9013 restarted every 27 s
 * and 9012 stopped 14 to 18 s after every start. Every card operation is now bounded:
 *  - I/O: each block read or write already waits at most 1 s; after SD_GUARD_FAIL_LIMIT failures
 *    in a row the card counts as dead and every later request fails at once, so a FileX walk over
 *    a card that no longer answers ends in milliseconds instead of a second per sector, for ever.
 *  - Mount: a mark kept in NVS while the card is opened (with FileX's fault tolerant log replayed);
 *    if the camera restarts before the open finishes, the next start leaves the card alone.
 *  - Any card operation held longer than SD_GUARD_OP_LIMIT_MS when the supervisor restarts the
 *    camera: the card is left alone at the next start too.
 * A card left alone is reported as sd "error" with a plain reason; taking it out and putting it
 * back (or a format) tries it again. Photos then go to flash, check-ins and the web page carry on.
 */
#ifndef SD_GUARD_H
#define SD_GUARD_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SD_GUARD_FAIL_LIMIT      8u          /* I/O failures in a row: the card is dead */
#define SD_GUARD_OP_LIMIT_MS     20000u      /* a card operation held this long is stuck */

/* the NVS byte "sd_state" */
#define SD_STATE_OK              0u
#define SD_STATE_MOUNTING        1u          /* set before the open, cleared after */
#define SD_STATE_LEFT_ALONE      2u          /* do not open this card again until it is taken out */
#define SD_STATE_STUCK           3u          /* the same, after a stuck operation */
#define SD_STATE_FORMATTING      4u          /* us-v4.3.1-16: set before a format, cleared after */

typedef enum {
    SD_PROBLEM_NONE = 0,
    SD_PROBLEM_DEAD,                         /* stopped answering */
    SD_PROBLEM_MOUNT_CUT,                    /* the camera restarted while opening it */
    SD_PROBLEM_STUCK,                        /* an operation took too long and the camera restarted */
    SD_PROBLEM_OPEN_FAILED,                  /* FileX could not open it */
    SD_PROBLEM_RECOVERY,                     /* the camera's recovery state holds it back */
    SD_PROBLEM_FORMAT_CUT,                   /* us-v4.3.1-16: the camera restarted while formatting it */
    SD_PROBLEM_FORMAT_FAILED,                /* us-v4.3.1-16: a format failed */
} sd_problem_t;

/* us-v4.3.1-16: the result of sd_format_guarded() */
typedef enum {
    SD_FMT_OK = 0,
    SD_FMT_NO_CARD,                          /* nothing in the slot */
    SD_FMT_NO_ANSWER,                        /* the card did not answer (no size) */
    SD_FMT_FAILED,                           /* FileX's format failed (code) */
    SD_FMT_OPEN_FAILED,                      /* formatted, but it could not be opened (code) */
    SD_FMT_BUSY,                             /* another task held the card */
    SD_FMT_NOT_READY,                        /* the card's task has not started */
    SD_FMT_VERIFY_FAILED,                    /* us-v4.3.1-20: formatted and opened, but the card failed
                                                its check (code: sd_vfy_code, sd_verify.h) */
} sd_fmt_rc_t;

/* us-v4.3.1-20: the check a format must pass (sd_verify.h), the parts ss_sdfmt.c needs */
/* the step that failed; keep the order (it is reported as a number too) */
typedef enum {
    SD_VFY_OK = 0,
    SD_VFY_RAW_WRITE,          /* writing a test sector */
    SD_VFY_RAW_READ,           /* reading a test sector back */
    SD_VFY_RAW_COMPARE,        /* a test sector read back different */
    SD_VFY_DIR_CREATE,         /* making the test folder */
    SD_VFY_FILE_CREATE,        /* making the test file */
    SD_VFY_FILE_WRITE,         /* writing the test file */
    SD_VFY_FLUSH,              /* flushing the card */
    SD_VFY_FILE_READ,          /* reading the test file back */
    SD_VFY_FILE_COMPARE,       /* the test file read back different */
    SD_VFY_FILE_DELETE,        /* deleting the test file */
    SD_VFY_DIR_DELETE,         /* deleting the test folder */
    SD_VFY_NO_SPACE,           /* no free cluster to test (a format leaves plenty) */
    SD_VFY_RETRY_COMPARE,      /* a block the format wrote only on a retry read back different */
    SD_VFY_STEPS
} sd_vfy_step_t;

#define SD_VFY_FILE_BLOCKS  64u   /* the test file: 64 blocks of 512 bytes (32 KB) */
#define SD_VFY_RAW_POINTS   5u    /* always tested: first, quarter, half, three quarters, last */
#define SD_VFY_RAW_MAX      16u   /* with the power of two points (a card smaller than it says) */

typedef struct {
    uint8_t step;              /* sd_vfy_step_t, SD_VFY_OK when it passed */
    uint8_t pct;               /* the raw steps: where on the card (0 to 100) */
    uint32_t status;           /* FileX's status (0 for a difference) */
    uint32_t sector;           /* the raw steps: the logical sector */
} sd_vfy_t;

/** The step in plain words, for the format's reason ("file write"). */
const char *sd_vfy_step_text(int step);

/** The code sd_format_guarded() returns with SD_FMT_VERIFY_FAILED: status | step<<8 | pct<<16
 *  (FileX statuses fit in a byte), and its parts. */
uint32_t sd_vfy_code(const sd_vfy_t *v);
void sd_vfy_from_code(uint32_t code, sd_vfy_t *v);

/** The plain reason for staff (sitesentry.sd.reason), NULL for none. */
const char *sd_problem_reason(sd_problem_t p);

/** At start-up, from the NVS byte: *hold is true when the card must be left alone; returns the
 *  byte to keep (a start that found MOUNTING: the last open was cut, now LEFT_ALONE). */
uint8_t sd_guard_boot(uint8_t state, bool *hold, sd_problem_t *why);

typedef struct {
    uint32_t fails;                          /* in a row */
    bool dead;
} sd_guard_io_t;

/** Each block request's result; true when the card has just been declared dead. */
bool sd_guard_io(sd_guard_io_t *g, bool ok);
/** A card taken out, put in, or formatted: it gets a fresh start. */
void sd_guard_io_reset(sd_guard_io_t *g);

/** True when an operation that has held the card since `since_ms` (0: none) is stuck. */
bool sd_guard_stuck(uint32_t since_ms, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* SD_GUARD_H */
