/**
 * @file ss_checkin.c
 * @brief SiteSentry fork: when the next check-in is due. Pure. See ss_checkin.h.
 */
#include "ss_checkin.h"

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
    if (!in->wanted || in->guard_tripped || !in->stays_awake) return false;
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
