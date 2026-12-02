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

typedef enum {
    SD_PROBLEM_NONE = 0,
    SD_PROBLEM_DEAD,                         /* stopped answering */
    SD_PROBLEM_MOUNT_CUT,                    /* the camera restarted while opening it */
    SD_PROBLEM_STUCK,                        /* an operation took too long and the camera restarted */
    SD_PROBLEM_OPEN_FAILED,                  /* FileX could not open it */
    SD_PROBLEM_RECOVERY,                     /* the camera's recovery state holds it back */
} sd_problem_t;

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
