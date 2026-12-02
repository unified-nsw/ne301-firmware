/**
 * @file ss_sdfmt.h
 * @brief SiteSentry fork (us-v4.3.1-16): formatting the SD card from the portal (format_sd) or the
 *        camera's own page. The rules: when a format is refused, its states, its result in plain
 *        words. Pure (no HAL, no RTOS), host tested in test/sdfmt_test.c. The format itself runs
 *        on the recorder's writer task (ss_rec_glue.c), never in the reply path or the web task.
 */
#ifndef SS_SDFMT_H
#define SS_SDFMT_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SS_FMT_ID_LEN      64u        /* a command id, as SS_ID_LEN */
#define SS_FMT_REASON_LEN  64u        /* as SS_REASON_LEN: the command's failure reason */
#define SS_FMT_MAX_MS      600000u    /* the supervisor restarts a format running longer than this */

typedef enum { SS_FMT_IDLE = 0, SS_FMT_QUEUED, SS_FMT_RUNNING, SS_FMT_DONE } ss_fmt_state_t;

typedef struct {
    uint8_t state;                    /* ss_fmt_state_t */
    bool by_web;                      /* started from the camera's own page (no command id) */
    bool ok;
    bool ran;                         /* a format ran since start-up (sitesentry.sd.format) */
    char id[SS_FMT_ID_LEN];
    char reason[SS_FMT_REASON_LEN];
    uint32_t since_ms;
} ss_fmt_t;

typedef struct {
    bool card_in;                     /* a card in the slot */
    bool recovery;                    /* the supervisor's recovery state */
    bool rec_upload;                  /* a recording upload is running */
    bool ready;                       /* the recorder's task runs */
} ss_fmt_check_t;

/** Asks for a format (id "" from the web page). NULL: queued, or *dup when the same command id is
 *  already queued, running or done and not yet collected (do nothing). Otherwise the reason it is
 *  refused (the command fails with it). */
const char *ss_fmt_request(ss_fmt_t *f, const char *id, const ss_fmt_check_t *k, uint32_t now, bool *dup);
/** The worker: true when a format is queued (it is now running). */
bool ss_fmt_take(ss_fmt_t *f, uint32_t now);
/** The worker: the format ended with sd_format_guarded's result (sd_fmt_rc_t) and FileX's code. */
void ss_fmt_finish(ss_fmt_t *f, int rc, uint32_t code);
/** The SiteSentry task: once per format that ended, its command id ("" from the web page), result
 *  and reason; the state goes back to idle. */
bool ss_fmt_collect(ss_fmt_t *f, char *id, size_t idn, bool *ok, char *reason, size_t rn);
/** Queued or running. */
bool ss_fmt_active(const ss_fmt_t *f);
/** The plain reason for an sd_format_guarded result (NULL for OK). */
void ss_fmt_reason(int rc, uint32_t code, char *out, size_t n);
/** At start-up, a format command id was kept (the camera restarted before its result was
 *  recorded): the failure reason, by whether the card's guard found the format cut. */
const char *ss_fmt_restart_reason(bool cut);
/* What sitesentry.sd says about the card, before the recorder's own view (ok, full, read only). */
typedef enum { SS_SDV_RECORDER = 0, SS_SDV_FORMATTING, SS_SDV_ERROR, SS_SDV_BUSY } ss_sdv_t;
typedef struct {
    bool formatting;                  /* a format queued or running */
    bool card_in;                     /* the card detect pin */
    bool open;                        /* the file system is open */
    int info_rc;                      /* sd_get_disk_info: 0, -1 not open, -2 space unreadable, -3 held */
    const char *problem;              /* the card's guard (sd_problem_text), NULL none */
} ss_sdv_in_t;
/** The status, and *reason (a constant, NULL for SS_SDV_RECORDER: the recorder's reason is used). */
ss_sdv_t ss_sd_view(const ss_sdv_in_t *in, const char **reason);
/** The name sent in sitesentry.sd.status for the first three (NULL for SS_SDV_RECORDER). */
const char *ss_sdv_name(ss_sdv_t v);

/** recordings_reset after an upload: still pending unless an upload carrying it was answered and no
 *  format is running (a format that started after it deletes the card again). */
bool ss_fmt_reset_after_upload(bool pending, bool sent_reset, bool fmt_active);

/** The supervisor: a format running this long is stalled. */
bool ss_fmt_late(uint32_t running_ms);

#ifdef __cplusplus
}
#endif

#endif /* SS_SDFMT_H */
