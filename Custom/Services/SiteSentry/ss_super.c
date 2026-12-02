/**
 * @file ss_super.c
 * @brief SiteSentry fork (us-v4.3.1-13): hang recovery, the parts that decide things. Pure.
 *        See ss_super.h.
 */
#include "ss_super.h"
#include <string.h>
#include <stdio.h>

static uint32_t crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}

const char *ss_sup_task_name(ss_sup_task_t t)
{
    switch (t) {
    case SS_SUP_SITESENTRY: return "sitesentry";
    case SS_SUP_WEBHOOK: return "webhook";
    case SS_SUP_VIDEO_CLIPS: return "video_clips";
    case SS_SUP_VIDEO_REC: return "video_recording";
    case SS_SUP_NETWORK: return "network";
    case SS_SUP_WAKE: return "wake";
    default: return "none";
    }
}

uint32_t ss_sup_limit_ms(ss_sup_task_t t, uint8_t k)
{
    uint32_t base;
    switch (t) {
    case SS_SUP_SITESENTRY: base = SS_SUP_LIMIT_SITESENTRY_MS; break;
    case SS_SUP_WEBHOOK: base = SS_SUP_LIMIT_WEBHOOK_MS; break;
    case SS_SUP_VIDEO_CLIPS:
    case SS_SUP_VIDEO_REC: base = SS_SUP_LIMIT_VIDEO_MS; break;
    case SS_SUP_NETWORK: base = SS_SUP_LIMIT_NETWORK_MS; break;
    case SS_SUP_WAKE: base = SS_SUP_LIMIT_WAKE_MS; break;
    default: return 0;
    }
    /* DECISION: after two restarts in a row a limit doubles, after three it is four times as long:
     * a task that is only slow on this site gets room, a truly stuck one still restarts the camera */
    return k >= 3 ? base * 4u : k == 2 ? base * 2u : base;
}

uint32_t ss_sup_checkin_limit_ms(uint8_t k)
{
    static const uint32_t limits[3] = { SS_SUP_CHECKIN_MS, 3u * SS_SUP_CHECKIN_MS, 9u * SS_SUP_CHECKIN_MS };
    return k < 3 ? limits[k] : 0;
}

void ss_sup_beat(ss_sup_beats_t *b, ss_sup_task_t t, uint32_t now_ms)
{
    if (b && t < SS_SUP_TASKS) b->slot[t].last_ms = now_ms;
}

void ss_sup_card(ss_sup_beats_t *b, bool busy, uint32_t now_ms)
{
    if (!b) return;
    /* several card users at once (the SD task's mount, the recorder's index): counted */
    if (busy) {
        if (__atomic_fetch_add(&b->card_busy, 1, __ATOMIC_ACQ_REL) == 0) b->card_since = now_ms;
    } else {
        uint8_t was = __atomic_load_n(&b->card_busy, __ATOMIC_ACQUIRE);
        while (was && !__atomic_compare_exchange_n(&b->card_busy, &was, (uint8_t)(was - 1), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { }
        if (was == 1) {
            b->card_end = now_ms;
            b->card_ended = 1;
        }
    }
}

void ss_sup_active(ss_sup_beats_t *b, ss_sup_task_t t, bool on, uint32_t now_ms)
{
    if (!b || t >= SS_SUP_TASKS) return;
    if (on && !b->slot[t].active) b->slot[t].last_ms = now_ms;
    b->slot[t].active = on ? 1 : 0;
}

ss_sup_result_t ss_sup_check(const ss_sup_beats_t *b, ss_sup_ci_t *ci, uint32_t now, uint8_t k,
                             bool checkins_on, bool link_up, bool contact)
{
    ss_sup_result_t r = { SS_SUP_OK, SS_SUP_TASKS, 0 };
    /* DECISION (9014): while the card is mounted, recovered or formatted (5 minutes at most) a task
     * waiting on it is not judged, and its wait counts as progress up to the end */
    bool card = b && b->card_busy && now - b->card_since <= SS_SUP_CARD_MAX_MS;
    if (b && !card) {
        for (int t = 0; t < SS_SUP_TASKS; t++) {
            if (!b->slot[t].active) continue;
            uint32_t from = b->slot[t].last_ms;
            if (b->card_ended && (int32_t)(b->card_end - from) > 0) from = b->card_end;
            uint32_t idle = now - from;
            if ((int32_t)idle < 0) continue;   /* a beat after "now" was read: progress */
            if (idle > ss_sup_limit_ms((ss_sup_task_t)t, k) && idle > r.stalled_ms) {
                r.verdict = SS_SUP_STALLED;
                r.task = (ss_sup_task_t)t;
                r.stalled_ms = idle;
            }
        }
        if (r.verdict != SS_SUP_OK) return r;
    }
    if (!ci) return r;
    uint32_t limit = ss_sup_checkin_limit_ms(k);
    if (!checkins_on || !link_up || limit == 0) {
        ci->on_prev = checkins_on;
        ci->link_prev = link_up;
        ci->since_ms = now;
        return r;
    }
    /* counted from the later of: check-ins coming on, the link coming up, the last answer */
    if (!ci->on_prev || !ci->link_prev || contact) ci->since_ms = now;
    ci->on_prev = ci->link_prev = true;
    if (now - ci->since_ms >= limit) {
        r.verdict = SS_SUP_NO_CHECKIN;
        r.stalled_ms = now - ci->since_ms;
    }
    return r;
}

bool ss_wdg_feed_ok(uint32_t now, bool supervised, uint32_t last_pass)
{
    if (!supervised || now < SS_WDG_BOOT_GRACE_MS) return true;
    uint32_t ago = now - last_pass;
    return (int32_t)ago < 0 || ago <= SS_WDG_PASS_MAX_MS;
}

/* ---------- the report ---------- */

const char *ss_restart_name(ss_restart_t r)
{
    switch (r) {
    case SS_RESTART_STALLED: return "task_stalled";
    case SS_RESTART_NO_CHECKIN: return "no_checkin";
    case SS_RESTART_WATCHDOG: return "watchdog";
    case SS_RESTART_BROWNOUT: return "brownout";
    case SS_RESTART_LOCKUP: return "lockup";
    case SS_RESTART_TEST: return "test";
    default: return "none";
    }
}

void ss_hang_seal(ss_hang_t *h)
{
    if (!h) return;
    h->magic = SS_HANG_MAGIC;
    h->version = 1;
    h->crc = crc32((const uint8_t *)h, offsetof(ss_hang_t, crc));
}

bool ss_hang_valid(const ss_hang_t *h)
{
    if (!h || h->magic != SS_HANG_MAGIC || h->version != 1) return false;
    if (h->reason == SS_RESTART_NONE || h->reason > SS_RESTART_TEST) return false;
    return h->crc == crc32((const uint8_t *)h, offsetof(ss_hang_t, crc));
}

static const char *state_word(uint8_t s, const char *const *words, uint8_t n)
{
    return s < n ? words[s] : "unknown";
}

void ss_hang_detail(const ss_hang_t *h, char *out, size_t n)
{
    if (!out || !n) return;
    out[0] = '\0';
    if (!h) return;
    size_t at = 0;
#define PUT(...) do { if (at < n) { int w = snprintf(out + at, n - at, __VA_ARGS__); if (w > 0) at += (size_t)w; } } while (0)
    if (h->reason == SS_RESTART_STALLED || h->reason == SS_RESTART_TEST) {
        PUT("%s made no progress for %lu s", ss_sup_task_name((ss_sup_task_t)h->task), (unsigned long)h->stalled_s);
    } else if (h->reason == SS_RESTART_NO_CHECKIN) {
        PUT("no check-in answered for %lu s with the network up", (unsigned long)h->stalled_s);
    }
    PUT("; restart %u in a row", h->restarts_in_row);
    PUT("; free: RAM %lu KB, PSRAM %lu KB", (unsigned long)(h->heap_free / 1024u), (unsigned long)(h->psram_free / 1024u));
    PUT("; stack free low marks:");
    for (int i = 0; i < SS_HANG_STACKS; i++) {
        if (!h->stack_name[i][0]) continue;
        char name[13];
        memcpy(name, h->stack_name[i], 12);
        name[12] = '\0';
        PUT(" %s %lu", name, (unsigned long)h->stack_free[i]);
    }
    if (h->checkin_ok == 0xff || h->checkin_ago_s == 0xffffffffu) PUT("; no check-in since the start");
    else PUT("; last check-in %s %lu s before", h->checkin_ok ? "answered" : "not answered", (unsigned long)h->checkin_ago_s);
    static const char *const on_off[] = { "stopped", "running" };
    static const char *const clips[] = { "off", "on", "paused_on_battery", "paused_low_battery" };
    static const char *const live[] = { "off", "starting", "on", "failed" };
    static const char *const wake[] = { "off", "connecting", "connected", "failed" };
    static const char *const rec[] = { "off", "standby", "recording" };
    PUT("; encoder %s, clips %s, live %s, wake %s, recorder %s", state_word(h->enc_running, on_off, 2),
        state_word(h->clips_state, clips, 4), state_word(h->live_state, live, 4), state_word(h->wake_state, wake, 4),
        state_word(h->rec_state, rec, 3));
#undef PUT
}

ss_restart_t ss_restart_from_flags(bool iwdg, bool wwdg, bool brownout, bool lockup)
{
    if (brownout) return SS_RESTART_BROWNOUT;
    if (lockup) return SS_RESTART_LOCKUP;
    if (iwdg || wwdg) return SS_RESTART_WATCHDOG;
    return SS_RESTART_NONE;
}

cJSON *ss_last_restart_json(ss_restart_t reason, const ss_hang_t *h)
{
    if (reason == SS_RESTART_NONE) return NULL;
    cJSON *j = cJSON_CreateObject();
    if (!j) return NULL;
    cJSON_AddStringToObject(j, "reason", ss_restart_name(reason));
    if (h) {
        cJSON_AddNumberToObject(j, "at_uptime_s", h->uptime_s);
        char d[400];
        ss_hang_detail(h, d, sizeof(d));
        cJSON_AddStringToObject(j, "detail", d);
    } else {
        cJSON_AddNullToObject(j, "at_uptime_s");
        const char *d = reason == SS_RESTART_WATCHDOG
                            ? "the hardware watchdog restarted the camera: the supervisor itself stopped, or a fault stopped the processor"
                        : reason == SS_RESTART_BROWNOUT ? "the supply voltage dropped too low (brown-out)"
                                                        : "the processor locked up";
        cJSON_AddStringToObject(j, "detail", d);
    }
    return j;
}

uint8_t ss_loop_count_after_start(uint8_t count, ss_restart_t why)
{
    switch (why) {
    case SS_RESTART_WATCHDOG:
    case SS_RESTART_LOCKUP:
    case SS_RESTART_STALLED:
    case SS_RESTART_NO_CHECKIN:
    case SS_RESTART_TEST:
        return count < 250 ? (uint8_t)(count + 1) : count;
    default:
        return count;   /* brown-out, power-on, reset pin, reboot, firmware update */
    }
}

bool ss_loop_recovery(uint8_t count)
{
    return count >= SS_LOOP_LIMIT;
}

uint8_t ss_loop_after_clean(uint8_t count)
{
    return ss_loop_recovery(count) ? (uint8_t)(SS_LOOP_LIMIT - 1) : 0;
}

void ss_last_restart_add_loop(cJSON *j, uint8_t in_row, bool recovery)
{
    if (!j) return;
    cJSON_AddNumberToObject(j, "restarts_in_row", in_row);
    cJSON_AddBoolToObject(j, "recovery", recovery);
}

cJSON *ss_recovery_json(uint8_t count, uint32_t up_ms)
{
    if (!ss_loop_recovery(count)) return NULL;
    cJSON *j = cJSON_CreateObject();
    if (!j) return NULL;
    cJSON_AddNumberToObject(j, "restarts_in_row", count);
    cJSON_AddNumberToObject(j, "clears_in_s", up_ms >= SS_LOOP_CLEAN_MS ? 0 : (SS_LOOP_CLEAN_MS - up_ms + 999u) / 1000u);
    cJSON_AddStringToObject(j, "detail", "restarted by the watchdog or a fault twice or more in a row: recording, clips and the "
                                         "SD card are off and the watchdog is fed as before 9013; check-ins and the web page "
                                         "work; it ends after 10 minutes without a restart");
    return j;
}

ss_restart_t ss_restart_from_rsr(uint32_t rsr)
{
    bool por = (rsr & SS_RSR_PORRST) != 0;
    return ss_restart_from_flags((rsr & SS_RSR_IWDGRST) != 0, (rsr & SS_RSR_WWDGRST) != 0,
                                 (rsr & SS_RSR_BORRST) != 0 && !por, (rsr & SS_RSR_LCKRST) != 0);
}

const char *ss_reset_cause_name(uint32_t rsr)
{
    if (rsr & SS_RSR_PORRST) return "power_on";
    if (rsr & SS_RSR_BORRST) return "brownout";
    if (rsr & SS_RSR_LCKRST) return "lockup";
    if (rsr & (SS_RSR_IWDGRST | SS_RSR_WWDGRST)) return "watchdog";
    if (rsr & SS_RSR_SFTRST) return "software";
    if (rsr & SS_RSR_LPWRRST) return "low_power";
    if (rsr & SS_RSR_PINRST) return "reset_pin";
    return "unknown";
}

bool ss_slot_confirm_due(uint32_t up_ms, bool contacted, bool recovery, bool supervisor_ok)
{
    if (recovery || !supervisor_ok) return false;
    if (up_ms >= SS_SLOT_CONFIRM_ALONE_MS) return true;
    return contacted && up_ms >= SS_SLOT_CONFIRM_MS;
}

cJSON *ss_rollback_json(const char *from_version, const char *to_version, ss_restart_t cause)
{
    cJSON *j = cJSON_CreateObject();
    if (!j) return NULL;
    const char *from = from_version && from_version[0] ? from_version : "unknown";
    const char *to = to_version && to_version[0] ? to_version : "unknown";
    cJSON_AddStringToObject(j, "reason", "rolled_back");
    cJSON_AddStringToObject(j, "from_version", from);
    cJSON_AddStringToObject(j, "to_version", to);
    cJSON_AddStringToObject(j, "cause", cause == SS_RESTART_NONE ? "none" : ss_restart_name(cause));
    cJSON_AddNullToObject(j, "at_uptime_s");
    char d[200];
    snprintf(d, sizeof(d), "firmware %s did not stay up for three starts in a row, so the camera went back to %s by itself",
             from, to);
    cJSON_AddStringToObject(j, "detail", d);
    return j;
}
