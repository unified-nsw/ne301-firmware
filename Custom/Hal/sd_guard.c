/**
 * @file sd_guard.c
 * @brief SiteSentry fork (us-v4.3.1-14): the SD card's guard. Pure. See sd_guard.h.
 */
#include "sd_guard.h"
#include <stddef.h>
#include <string.h>

const char *sd_problem_reason(sd_problem_t p)
{
    switch (p) {
    case SD_PROBLEM_DEAD:
        return "the SD card stopped answering (read or write errors); photos are kept on the camera instead. "
               "Format it on the camera or on a computer (exFAT), or replace it";
    case SD_PROBLEM_MOUNT_CUT:
        return "the camera restarted while opening the SD card, so it is left alone; take it out and put it back "
               "to try again, or format it (exFAT)";
    case SD_PROBLEM_STUCK:
        return "an SD card operation took too long and the camera restarted, so the card is left alone; take it "
               "out and put it back to try again, or format it (exFAT)";
    case SD_PROBLEM_OPEN_FAILED:
        return "the SD card could not be opened (damaged, or not FAT32 or exFAT); format it on the camera or on a "
               "computer (exFAT)";
    case SD_PROBLEM_FORMAT_CUT:
        return "the camera restarted while formatting the SD card, so it is left alone; format it again";
    case SD_PROBLEM_FORMAT_FAILED:
        return "the SD card could not be formatted; replace it";
    case SD_PROBLEM_RECOVERY:
        return "not used while the camera is in recovery after restarting in a loop; it is opened after 10 "
               "minutes without a restart";
    default:
        return NULL;
    }
}

uint8_t sd_guard_boot(uint8_t state, bool *hold, sd_problem_t *why)
{
    bool h = false;
    sd_problem_t w = SD_PROBLEM_NONE;
    uint8_t keep = state;
    if (state == SD_STATE_MOUNTING) {
        h = true; w = SD_PROBLEM_MOUNT_CUT; keep = SD_STATE_LEFT_ALONE;
    } else if (state == SD_STATE_LEFT_ALONE) {
        h = true; w = SD_PROBLEM_MOUNT_CUT;
    } else if (state == SD_STATE_FORMATTING) {
        h = true; w = SD_PROBLEM_FORMAT_CUT;   /* us-v4.3.1-16: kept until a format or the card is taken out */
    } else if (state == SD_STATE_STUCK) {
        h = true; w = SD_PROBLEM_STUCK;   /* left alone after a stuck operation */
    } else {
        keep = SD_STATE_OK;               /* 0, or 0xff (never written) */
    }
    if (hold) *hold = h;
    if (why) *why = w;
    return keep;
}

bool sd_guard_io(sd_guard_io_t *g, bool ok)
{
    if (!g) return false;
    if (ok) { if (!g->dead) g->fails = 0; return false; }
    if (g->fails < 0xffffffffu) g->fails++;
    if (!g->dead && g->fails >= SD_GUARD_FAIL_LIMIT) { g->dead = true; return true; }
    return false;
}

void sd_guard_io_reset(sd_guard_io_t *g)
{
    if (g) { g->fails = 0; g->dead = false; }
}

bool sd_guard_stuck(uint32_t since_ms, uint32_t now_ms)
{
    return since_ms != 0 && (uint32_t)(now_ms - since_ms) > SD_GUARD_OP_LIMIT_MS;
}

/* us-v4.3.1-20: the format's check (sd_verify.h) */
static const char *const k_steps[SD_VFY_STEPS] = {
    "passed", "raw write", "raw read", "raw read back", "folder create", "file create",
    "file write", "flush", "file read", "file read back", "file delete", "folder delete", "no free space",
    "retried write",
};

const char *sd_vfy_step_text(int step)
{
    return step >= 0 && step < (int)SD_VFY_STEPS ? k_steps[step] : "check";
}

uint32_t sd_vfy_code(const sd_vfy_t *v)
{
    if (!v) return 0;
    return (v->status & 0xFFu) | ((uint32_t)v->step << 8) | ((uint32_t)v->pct << 16);
}

void sd_vfy_from_code(uint32_t code, sd_vfy_t *v)
{
    if (!v) return;
    memset(v, 0, sizeof(*v));
    v->status = code & 0xFFu;
    v->step = (uint8_t)((code >> 8) & 0xFFu);
    v->pct = (uint8_t)((code >> 16) & 0xFFu);
}
