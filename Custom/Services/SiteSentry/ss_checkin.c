/**
 * @file ss_checkin.c
 * @brief SiteSentry fork: when the next check-in is due. Pure. See ss_checkin.h.
 */
#include "ss_checkin.h"
#include <string.h>

bool ss_checkins_wanted(bool cfg_enabled, bool cfg_received, bool have_schedule, bool detect_enabled)
{
    if (cfg_received && !cfg_enabled) return false;   /* turned off on purpose */
    return cfg_enabled || have_schedule || detect_enabled;
}

uint32_t ss_checkin_wait_s(uint32_t interval_s, uint32_t failures)
{
    if (failures == 0) return interval_s;
    uint64_t w = (uint64_t)interval_s << (failures < 6 ? failures : 6);
    if (w > SS_CHECKIN_BACKOFF_MAX_S) w = SS_CHECKIN_BACKOFF_MAX_S;
    if (w < interval_s) w = interval_s;   /* a battery interval longer than 5 minutes stays as it is */
    return (uint32_t)w;
}

bool ss_checkin_due(const ss_checkin_state_t *s, const ss_checkin_in_t *in, uint64_t now_ms,
                    uint32_t *interval_s)
{
    if (!s || !in) return false;
    uint32_t iv = ss_power_checkin_interval_s(in->power, in->mains_s, in->battery_s);
    if (interval_s) *interval_s = iv;
    if (!in->webhook_enabled) return false;
    if (in->asked) return true;
    /* 9014: safe mode is not an input here, so it can never stop check-ins */
    if (!in->wanted || !in->stays_awake) return false;
    if (now_ms < in->started_ms + SS_CHECKIN_FIRST_DELAY_MS) return false;

    /* any upload answered 2xx is as good as a check-in (it carried the acks and brought the
     * commands), and it also shows the network is back, so the back-off starts again */
    uint64_t base = s->last_try_ms;
    uint32_t failures = s->failures;
    if (in->last_contact_ms > base) { base = in->last_contact_ms; failures = 0; }
    if (base == 0) return true;
    uint64_t wait_ms = (uint64_t)ss_checkin_wait_s(iv, failures) * 1000u;
    return now_ms >= base + wait_ms;
}

void ss_checkin_sent(ss_checkin_state_t *s, bool ok, uint64_t now_ms)
{
    if (!s) return;
    s->last_try_ms = now_ms ? now_ms : 1;
    if (ok) s->failures = 0;
    else if (s->failures < 16) s->failures++;
}

bool ss_guard_start(ss_guard_t *g, bool counts)
{
    if (!g || !counts) return false;
    if (g->starts >= SS_GUARD_LIMIT) {
        g->tripped = true;
        return false;
    }
    g->starts++;
    return true;
}

bool ss_guard_step(ss_guard_t *g, uint64_t up_ms)
{
    if (!g || g->cleared || up_ms < SS_GUARD_STABLE_MS) return false;
    g->cleared = true;
    g->tripped = false;
    if (g->starts == 0) return false;
    g->starts = 0;
    return true;
}

uint32_t ss_guard_starts_on_load(uint32_t saved, const char *saved_fw, const char *fw)
{
    if (!saved_fw || !fw || strcmp(saved_fw, fw) != 0) return 0;
    return saved;
}

const char *ss_safe_mode_reason(bool guard_tripped, bool recovery)
{
    if (recovery) return "restart_loop";
    if (guard_tripped) return "unstable_starts";
    return NULL;
}

const char *ss_safe_mode_detail(bool guard_tripped, bool recovery)
{
    if (recovery) {
        return "the camera restarted by itself twice or more in a row, so recording, clips, the SD card and instant "
               "wake are off until it has stayed up 10 minutes; detect mode, check-ins and the web page carry on";
    }
    if (guard_tripped) {
        return "the camera restarted three times in a row soon after starting, so detect, recording, clips and instant wake "
               "are off until it has stayed up 10 minutes (or the portal sends set_detect or set_schedule); check-ins carry on";
    }
    return NULL;
}
