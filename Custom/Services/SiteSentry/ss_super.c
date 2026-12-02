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
    if (b && t < SS_SUP_TASKS) {
        b->slot[t].last_ms = now_ms;
        b->slot[t].beaten = 1;
    }
}

uint32_t ss_sup_task_limit_ms(ss_sup_task_t t, uint8_t k, bool beaten, bool recovery)
{
    /* DECISION (9015): the back-off for restarts in a row is for a task that works but is slow on
     * this site. A task that has never completed a pass since the start is not slow, it is stuck:
     * the plain limit, so a firmware that hangs from the start restarts in 3 minutes and FSBL rolls
     * it back after three starts (9014 gave such a task 6 then 12 minutes) */
    uint32_t limit = ss_sup_limit_ms(t, beaten ? k : 0);
    return recovery ? limit * 2u : limit;
}

ss_sup_result_t ss_sup_check_recovery(const ss_sup_beats_t *b, uint32_t now)
{
    ss_sup_result_t r = { SS_SUP_OK, SS_SUP_TASKS, 0 };
    if (!b) return r;
    const ss_sup_slot_t *s = &b->slot[SS_SUP_SITESENTRY];
    if (!s->active) return r;
    uint32_t idle = now - s->last_ms;
    if ((int32_t)idle < 0) return r;
    if (idle > ss_sup_task_limit_ms(SS_SUP_SITESENTRY, 0, s->beaten != 0, true)) {
        r.verdict = SS_SUP_STALLED;
        r.task = SS_SUP_SITESENTRY;
        r.stalled_ms = idle;
    }
    return r;
}

uint32_t ss_sup_attempt_limit_ms(uint32_t interval_s)
{
    uint32_t base = interval_s > SS_SUP_ATTEMPT_BACKOFF_MAX_S ? interval_s : SS_SUP_ATTEMPT_BACKOFF_MAX_S;
    if (base > 86400u) base = 86400u;
    return 2u * base * 1000u + SS_SUP_ATTEMPT_SLACK_MS;
}

uint32_t ss_sup_attempt_late_ms(const ss_sup_attempt_t *a, uint32_t link_since_ms, bool link_up, uint32_t now)
{
    if (!a || !a->expected || !link_up) return 0;
    /* counted from the latest of: check-ins becoming expected, the link coming up, the last try */
    uint32_t from = a->expected_since_ms;
    if ((int32_t)(link_since_ms - from) > 0) from = link_since_ms;
    if (a->last_try_ms && (int32_t)(a->last_try_ms - from) > 0) from = a->last_try_ms;
    uint32_t waited = now - from;
    if ((int32_t)waited < 0) return 0;
    uint32_t limit = ss_sup_attempt_limit_ms(a->interval_s);
    return waited > limit ? waited : 0;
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
            if (idle > ss_sup_task_limit_ms((ss_sup_task_t)t, k, b->slot[t].beaten != 0, false) && idle > r.stalled_ms) {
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
    case SS_RESTART_NO_ATTEMPT: return "checkin_not_attempted";
    case SS_RESTART_FAULT: return "fault";
    default: return "none";
    }
}

void ss_hang_seal(ss_hang_t *h)
{
    if (!h) return;
    h->magic = SS_HANG_MAGIC;
    h->version = SS_HANG_VERSION;
    h->crc = crc32((const uint8_t *)h, offsetof(ss_hang_t, crc));
}

bool ss_hang_valid(const ss_hang_t *h)
{
    if (!h || h->magic != SS_HANG_MAGIC || h->version != SS_HANG_VERSION) return false;
    if (h->reason == SS_RESTART_NONE || h->reason > SS_RESTART_NO_ATTEMPT) return false;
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
    } else if (h->reason == SS_RESTART_NO_ATTEMPT) {
        PUT("check-ins were due but none was attempted for %lu s", (unsigned long)h->stalled_s);
    }
    /* 9015: where the stalled task was, and who held the SiteSentry lock */
    if (h->where[0]) {
        char wh[25];
        memcpy(wh, h->where, 24);
        wh[24] = '\0';
        PUT("; at \"%s\" for %lu s", wh, (unsigned long)h->where_s);
    }
    if (h->holder[0]) {
        char o[13];
        memcpy(o, h->holder, 12);
        o[12] = '\0';
        PUT("; SiteSentry lock held by %s", o);
    }
    if (h->holder_s != 0xffffffffu) PUT("; SiteSentry task last passed %lu s before", (unsigned long)h->holder_s);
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
        char d[600];
        ss_hang_detail(h, d, sizeof(d));
        cJSON_AddStringToObject(j, "detail", d);
    } else {
        cJSON_AddNullToObject(j, "at_uptime_s");
        const char *d = reason == SS_RESTART_WATCHDOG
                            ? "the hardware watchdog restarted the camera: the supervisor itself stopped, or a fault stopped the processor"
                        : reason == SS_RESTART_FAULT
                            ? "a fault stopped the processor and the camera restarted at once (the breadcrumb says where)"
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
    case SS_RESTART_FAULT:   /* us-v4.3.1-17 */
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

bool ss_slot_confirm_due(uint32_t up_ms, bool contacted, bool recovery, bool supervisor_ok,
                         bool sitesentry_ok, bool checkins_ok, bool checkins_expected)
{
    if (recovery || !supervisor_ok) return false;
    /* DECISION (9015): never while the SiteSentry task is not passing its loop or due check-ins
     * are not being attempted (9014 confirmed after 30 minutes on the supervisor's word alone) */
    if (!sitesentry_ok || !checkins_ok) return false;
    if (contacted) return up_ms >= SS_SLOT_CONFIRM_MS;
    /* DECISION (9015): with check-ins expected, one must have been answered: a firmware that cannot
     * reach the portal stays unconfirmed, so FSBL can still roll it back if it restarts */
    if (checkins_expected) return false;
    return up_ms >= SS_SLOT_CONFIRM_ALONE_MS;
}

bool ss_slot_sitesentry_ok(const ss_sup_slot_t *s, uint32_t now)
{
    if (!s || !s->beaten) return false;
    uint32_t idle = now - s->last_ms;
    return (int32_t)idle < 0 || idle <= SS_SLOT_SITESENTRY_IDLE_MS;
}

/* ---------- 9015: the breadcrumb in the RTC backup registers ---------- */

bool ss_crumb_valid(const ss_crumb_t *c)
{
    return c && c->magic == SS_CRUMB_MAGIC;
}

void ss_crumb_to_words(const ss_crumb_t *c, uint32_t w[SS_CRUMB_WORDS])
{
    memset(w, 0, SS_CRUMB_WORDS * sizeof(uint32_t));
    if (!c) return;
    w[0] = c->magic; w[1] = c->up_s; w[2] = c->wdg_s; w[3] = c->sup_s;
    memcpy(&w[4], c->hog, 16);
    w[8] = c->info; w[9] = c->fault_cfsr; w[10] = c->fault_pc; w[11] = c->fault_lr;
    w[12] = c->fault_bfar; w[13] = c->fault_mmfar; w[14] = c->fault_hfsr;
    w[15] = c->r0; w[16] = c->r1; w[17] = c->r2; w[18] = c->r3; w[19] = c->r12;
}

void ss_crumb_from_words(ss_crumb_t *c, const uint32_t w[SS_CRUMB_WORDS])
{
    if (!c) return;
    memset(c, 0, sizeof(*c));
    c->magic = w[0]; c->up_s = w[1]; c->wdg_s = w[2]; c->sup_s = w[3];
    memcpy(c->hog, &w[4], 16);
    c->info = w[8]; c->fault_cfsr = w[9]; c->fault_pc = w[10]; c->fault_lr = w[11];
    c->fault_bfar = w[12]; c->fault_mmfar = w[13]; c->fault_hfsr = w[14];
    c->r0 = w[15]; c->r1 = w[16]; c->r2 = w[17]; c->r3 = w[18]; c->r12 = w[19];
}

bool ss_crumb_is_fault(const ss_crumb_t *c)
{
    return ss_crumb_valid(c) && (c->info & (1u << 24)) != 0;
}

bool ss_crumb_fault_in(const ss_crumb_t *c, const char *task)
{
    if (!ss_crumb_is_fault(c) || !task) return false;
    char name[17];
    memcpy(name, c->hog, 16);
    name[16] = '\0';
    return strcmp(name, task) == 0;
}

ss_restart_t ss_restart_with_crumb(ss_restart_t from_flags, const ss_crumb_t *c)
{
    if (!ss_crumb_is_fault(c)) return from_flags;
    if (from_flags == SS_RESTART_NONE || from_flags == SS_RESTART_WATCHDOG || from_flags == SS_RESTART_LOCKUP) return SS_RESTART_FAULT;
    return from_flags;   /* a brown-out or the like after it */
}

int ss_split_lines(const char *text, size_t max, void (*put)(const char *line, size_t len, void *ctx), void *ctx)
{
    if (!text || !put || max < 8) return 0;
    int lines = 0;
    size_t len = strlen(text);
    for (size_t at = 0; at < len;) {
        while (at < len && text[at] == ' ') at++;
        if (at >= len) break;
        size_t take = len - at;
        if (take > max) {
            take = max;
            for (size_t i = max; i > max / 3; i--) {
                if (text[at + i - 1] == ';') { take = i; break; }
            }
        }
        size_t out = take;
        while (out > 0 && (text[at + out - 1] == ';' || text[at + out - 1] == ' ')) out--;
        if (out) { put(text + at, out, ctx); lines++; }
        at += take;
    }
    return lines;
}

int ss_decide_turn(volatile int *state)
{
    int expected = 0;
    if (__atomic_compare_exchange_n((int *)state, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return SS_DECIDE_MINE;
    return expected == 2 ? SS_DECIDE_DONE : SS_DECIDE_WAIT;
}

static const char *fault_name(uint32_t kind)
{
    switch (kind) {
    case SS_FAULT_HARD: return "a hard fault";
    case SS_FAULT_MEM: return "a memory fault";
    case SS_FAULT_BUS: return "a bus fault";
    case SS_FAULT_NMI: return "an NMI";
    case SS_FAULT_SECURE: return "a secure fault";
    default: return "a fault";
    }
}

void ss_crumb_detail(const ss_crumb_t *c, char *out, size_t n)
{
    if (!out || !n) return;
    out[0] = '\0';
    if (!ss_crumb_valid(c)) return;
    size_t at = 0;
    char name[17];
    memcpy(name, c->hog, 16);
    name[16] = '\0';
    PUT("before the restart: up %lu s", (unsigned long)c->up_s);
    if (c->wdg_s) PUT("; wdgTask last ran at %lu s", (unsigned long)c->wdg_s);
    else PUT("; wdgTask had not run");
    if (c->sup_s) PUT(", the supervisor last passed at %lu s", (unsigned long)c->sup_s);
    if (c->info & (1u << 24)) {
        /* us-v4.3.1-17: every register in groups cut at "; ", so each fits a log line */
        PUT("; %s stopped the processor in %s", fault_name((c->info >> 16) & 0xffu), name[0] ? name : "an interrupt");
        PUT("; pc 0x%08lx lr 0x%08lx", (unsigned long)c->fault_pc, (unsigned long)c->fault_lr);
        PUT("; cfsr 0x%08lx hfsr 0x%08lx bfar 0x%08lx mmfar 0x%08lx", (unsigned long)c->fault_cfsr, (unsigned long)c->fault_hfsr,
            (unsigned long)c->fault_bfar, (unsigned long)c->fault_mmfar);
        PUT("; r0 0x%08lx r1 0x%08lx r2 0x%08lx r3 0x%08lx r12 0x%08lx", (unsigned long)c->r0, (unsigned long)c->r1,
            (unsigned long)c->r2, (unsigned long)c->r3, (unsigned long)c->r12);
    } else if (name[0]) {
        PUT("; wdgTask kept from running for %lu s while %s (priority %lu) was ready above it", (unsigned long)((c->info >> 8) & 0xffu),
            name, (unsigned long)(c->info & 0xffu));
    } else if (c->wdg_s && c->up_s >= c->wdg_s + 3u) {
        PUT("; no task was seen above wdgTask: interrupts or the scheduler stopped");
    }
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
#undef PUT
