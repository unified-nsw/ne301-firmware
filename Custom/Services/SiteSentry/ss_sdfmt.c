/**
 * @file ss_sdfmt.c
 * @brief SiteSentry fork (us-v4.3.1-16): formatting the SD card. Pure. See ss_sdfmt.h.
 */
#include "ss_sdfmt.h"
#include "sd_guard.h"
#include <stdio.h>
#include <string.h>

const char *ss_fmt_request(ss_fmt_t *f, const char *id, const ss_fmt_check_t *k, uint32_t now, bool *dup)
{
    if (dup) *dup = false;
    if (!f || !k) return "busy: the card is in use, try again";
    if (!id) id = "";
    if (f->state != SS_FMT_IDLE) {
        if (id[0] && strcmp(f->id, id) == 0) { if (dup) *dup = true; return NULL; }
        return "busy: a format is already running";
    }
    if (!k->ready) return "busy: the card is in use, try again";
    if (!k->card_in) return "no card: there is no SD card in the camera";
    if (k->recovery) return "busy: the camera is in recovery, try in 10 minutes";
    if (k->rec_upload) return "busy: a recording upload is running";
    memset(f->id, 0, sizeof(f->id));
    snprintf(f->id, sizeof(f->id), "%s", id);
    f->by_web = id[0] == '\0';
    f->reason[0] = '\0';
    f->ok = false;
    f->since_ms = now;
    f->state = SS_FMT_QUEUED;
    f->ran = true;
    return NULL;
}

bool ss_fmt_take(ss_fmt_t *f, uint32_t now)
{
    if (!f || f->state != SS_FMT_QUEUED) return false;
    f->state = SS_FMT_RUNNING;
    f->since_ms = now;
    return true;
}

void ss_fmt_reason(int rc, uint32_t code, char *out, size_t n)
{
    if (!out || !n) return;
    switch (rc) {
    case SD_FMT_OK: out[0] = '\0'; break;
    case SD_FMT_NO_CARD: snprintf(out, n, "no card: there is no SD card in the camera"); break;
    case SD_FMT_NO_ANSWER: snprintf(out, n, "the card does not answer"); break;
    /* us-v4.3.1-20: FileX's I/O error in a format is a write (or read) that failed all three of
     * the driver's tries; said in words */
    case SD_FMT_FAILED:
        if (code == 0x90u) snprintf(out, n, "format failed: a write did not take after 3 tries (FileX 0x90)");
        else snprintf(out, n, "format failed (FileX 0x%02lX)", (unsigned long)code);
        break;
    case SD_FMT_VERIFY_FAILED: {
        /* us-v4.3.1-20: formatted and opened, but the card failed its check (sd_verify.h) */
        sd_vfy_t v;
        sd_vfy_from_code(code, &v);
        if (v.status) snprintf(out, n, "card failed its check (%s, FileX 0x%02lX): replace it", sd_vfy_step_text(v.step), (unsigned long)v.status);
        else snprintf(out, n, "card failed its check (%s: wrong data): replace it", sd_vfy_step_text(v.step));
        break;
    }
    case SD_FMT_OPEN_FAILED: snprintf(out, n, "formatted, but it could not be opened 0x%02lX", (unsigned long)code); break;
    default: snprintf(out, n, "busy: the card is in use, try again"); break;
    }
}

void ss_fmt_finish(ss_fmt_t *f, int rc, uint32_t code)
{
    if (!f || f->state != SS_FMT_RUNNING) return;
    f->ok = rc == SD_FMT_OK;
    ss_fmt_reason(rc, code, f->reason, sizeof(f->reason));
    f->state = SS_FMT_DONE;
}

bool ss_fmt_collect(ss_fmt_t *f, char *id, size_t idn, bool *ok, char *reason, size_t rn)
{
    if (!f || f->state != SS_FMT_DONE) return false;
    if (id && idn) snprintf(id, idn, "%s", f->id);
    if (ok) *ok = f->ok;
    if (reason && rn) snprintf(reason, rn, "%s", f->reason);
    f->state = SS_FMT_IDLE;
    return true;
}

bool ss_fmt_active(const ss_fmt_t *f)
{
    return f && (f->state == SS_FMT_QUEUED || f->state == SS_FMT_RUNNING);
}

const char *ss_fmt_restart_reason(bool cut)
{
    return cut ? "the camera restarted during the format; card left alone"
               : "the camera restarted; the format's result is not known";
}

bool ss_fmt_late(uint32_t running_ms)
{
    return running_ms > SS_FMT_MAX_MS;
}

ss_sdv_t ss_sd_view(const ss_sdv_in_t *in, const char **reason)
{
    const char *r = NULL;
    ss_sdv_t v = SS_SDV_RECORDER;
    if (!in) {
        /* nothing known: the recorder's view */
    } else if (in->formatting) {
        v = SS_SDV_FORMATTING; r = "the SD card is being formatted";
    } else if (in->card_in && in->problem) {
        v = SS_SDV_ERROR; r = in->problem;
    } else if (!in->card_in) {
        /* missing: the recorder says so */
    } else if (!in->open) {
        v = SS_SDV_ERROR; r = "the SD card is in the slot but could not be read; format it";
    } else if (in->info_rc == -3) {
        v = SS_SDV_BUSY; r = "another task has held the SD card for more than 2 s";
    } else if (in->info_rc != 0) {
        v = SS_SDV_ERROR; r = "the SD card opened, but its free space could not be read; format it";
    }
    if (reason) *reason = r;
    return v;
}

const char *ss_sdv_name(ss_sdv_t v)
{
    switch (v) {
    case SS_SDV_FORMATTING: return "formatting";
    case SS_SDV_ERROR: return "error";
    case SS_SDV_BUSY: return "busy";
    default: return NULL;
    }
}

bool ss_fmt_reset_after_upload(bool pending, bool sent_reset, bool fmt_active)
{
    return pending && !(sent_reset && !fmt_active);
}
