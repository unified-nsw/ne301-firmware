/*
 * SiteSentry fork: host-side tests for ss_checkin.c (when a check-in is due). Not part of the
 * firmware.
 *
 * The bench bug (build 9002, 2026-11-30): the camera started on battery, Lucas set Power source
 * to Mains, set_checkin_interval (mains 10 s, battery 86400 s) arrived, and no check-in came
 * for minutes. These tests drive the same decision the camera's loop makes, one pass every
 * 200 ms of simulated time, through that sequence and the others the coordinator listed.
 */
#include <stdio.h>
#include <string.h>
#include "ss_checkin.h"

static int failures = 0, checks = 0;
static const char *current = "";
#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)
#define IT(name) current = name

/* the camera, simulated */
typedef struct {
    uint64_t now;                /* uptime in ms */
    ss_checkin_state_t st;
    ss_checkin_in_t in;
    bool portal_up;              /* check-ins get a 2xx */
    bool cfg_enabled, cfg_received, have_schedule, detect;
    int sent;                    /* check-ins sent */
    uint64_t sent_at[512];
} cam_t;

static void cam_init(cam_t *c)
{
    memset(c, 0, sizeof(*c));
    c->now = 5000;                         /* the task starts a few seconds after power on */
    c->in.started_ms = c->now;
    c->in.webhook_enabled = true;
    c->in.stays_awake = true;              /* Power mode Full speed */
    c->in.power = SS_POWER_BATTERY;        /* the bench camera: hardware says battery */
    c->in.mains_s = 10;
    c->in.battery_s = 1800;
    c->portal_up = true;
}

/* one pass of the loop, as ss_task does it */
static void pass(cam_t *c)
{
    c->in.wanted = ss_checkins_wanted(c->cfg_enabled, c->cfg_received, c->have_schedule, c->detect);
    if (ss_checkin_due(&c->st, &c->in, c->now, NULL)) {
        c->in.asked = false;
        uint64_t after = c->now + 300;     /* the POST takes a moment */
        ss_checkin_sent(&c->st, c->portal_up, after);
        if (c->portal_up) c->in.last_contact_ms = after;
        if (c->sent < 512) c->sent_at[c->sent] = after;
        c->sent++;
    }
}

/* run for ms of simulated time */
static void run(cam_t *c, uint64_t ms)
{
    uint64_t end = c->now + ms;
    while (c->now < end) { pass(c); c->now += 200; }
}

/* a photo upload the portal answered (a detect burst, a web photo) */
static void photo(cam_t *c)
{
    c->in.last_contact_ms = c->now;
}

static int sent_between(const cam_t *c, uint64_t from, uint64_t to)
{
    int n = 0;
    for (int i = 0; i < c->sent && i < 512; i++) if (c->sent_at[i] >= from && c->sent_at[i] < to) n++;
    return n;
}

static void test_bench_sequence(void)
{
    cam_t c;
    cam_init(&c);
    IT("the bench: started on battery with a schedule, checks in once after the start delay");
    c.have_schedule = true;
    run(&c, 60000);
    EXPECT(c.sent == 1);
    EXPECT(c.sent_at[0] >= 5000 + SS_CHECKIN_FIRST_DELAY_MS && c.sent_at[0] < 5000 + SS_CHECKIN_FIRST_DELAY_MS + 1000);

    IT("set_checkin_interval (mains 10, battery 86400, enabled) and set_detect arrive in a reply");
    c.cfg_enabled = true;
    c.cfg_received = true;
    c.in.battery_s = 86400;
    c.detect = true;
    photo(&c);
    run(&c, 60000);
    EXPECT(c.sent == 1);                     /* still on battery: one a day */

    IT("Lucas sets Power source to Mains on the web page: check-ins every 10 s start at once");
    c.in.power = SS_POWER_MAINS;             /* the override, as ss_health_power_source() gives it */
    c.in.asked = true;                       /* the web page change asks for one straight away */
    uint64_t t0 = c.now;
    run(&c, 2000);
    EXPECT(c.sent == 2);                     /* within 2 seconds of the change */
    run(&c, 60000 - 2000);
    int n = sent_between(&c, t0, t0 + 60000);
    EXPECT(n >= 6 && n <= 7);                /* about every 10 s */

    IT("without the web page asking, a power change alone still starts them within one interval");
    cam_t d;
    cam_init(&d);
    d.cfg_enabled = d.cfg_received = true;
    d.in.battery_s = 86400;
    run(&d, 30000);
    EXPECT(d.sent == 1);
    d.in.power = SS_POWER_MAINS;
    uint64_t t1 = d.now;
    run(&d, 11000);
    EXPECT(d.sent >= 2 && d.sent_at[1] - t1 <= 1000);   /* the last one was over 10 s ago: at once */

    IT("detect bursts in between push the next check-in back, never stop them");
    photo(&c);
    uint64_t t2 = c.now;
    int before = c.sent;
    run(&c, 9000);
    EXPECT(c.sent == before);                /* the photo counted as a check-in */
    run(&c, 2000);
    EXPECT(c.sent == before + 1 && c.sent_at[before] >= t2 + 10000);
}

static void test_interval_change(void)
{
    cam_t c;
    cam_init(&c);
    c.in.power = SS_POWER_MAINS;
    c.cfg_enabled = c.cfg_received = true;
    run(&c, 20000);
    IT("interval change while running: 10 s to 60 s takes effect from the last check-in");
    c.in.mains_s = 60;
    uint64_t t0 = c.now;
    run(&c, 180000);
    int n = sent_between(&c, t0, t0 + 180000);
    EXPECT(n == 3);
    IT("60 s back to 5 s: the next one comes within 5 s, not a minute later");
    c.in.mains_s = 5;
    uint64_t t1 = c.now;
    int before = c.sent;
    run(&c, 5400);
    EXPECT(c.sent == before + 1 && c.sent_at[before] - t1 <= 5400);
    run(&c, 30000);
    n = sent_between(&c, t1, t1 + 35400);
    EXPECT(n >= 6 && n <= 8);
    IT("enabled false stops them on the next pass; true starts them again");
    c.cfg_enabled = false;
    int stop = c.sent;
    run(&c, 60000);
    EXPECT(c.sent == stop);
    c.cfg_enabled = true;
    uint64_t t2 = c.now;
    run(&c, 6000);
    EXPECT(c.sent >= stop + 1 && c.sent_at[stop] - t2 <= 1000);
}

static void test_detect_and_disarmed(void)
{
    cam_t c;
    cam_init(&c);
    c.in.power = SS_POWER_MAINS;
    c.have_schedule = true;                  /* the site's schedule: armed or disarmed, either way */
    run(&c, 20000);
    IT("detect mode on and off while check-ins run: they carry on at the same pace");
    uint64_t t0 = c.now;
    c.detect = true;
    run(&c, 30000);
    c.detect = false;
    run(&c, 30000);
    c.detect = true;
    run(&c, 30000);
    int n = sent_between(&c, t0, t0 + 90000);
    EXPECT(n >= 8 && n <= 10);

    IT("disarmed and detect quiet (no photos for an hour): check-ins every 10 s, so an Arm press arrives");
    /* arming is not an input at all: nothing in the decision can stop check-ins while disarmed */
    uint64_t t1 = c.now;
    run(&c, 3600000);
    n = sent_between(&c, t1, t1 + 3600000);
    EXPECT(n >= 340 && n <= 361);

    IT("only a set_checkin_interval with enabled false turns them off when a schedule is set");
    EXPECT(ss_checkins_wanted(false, false, true, false));
    EXPECT(ss_checkins_wanted(false, false, false, true));
    EXPECT(ss_checkins_wanted(true, true, false, false));
    EXPECT(!ss_checkins_wanted(false, true, true, true));
    EXPECT(!ss_checkins_wanted(false, false, false, false));   /* not set up in the portal yet */
}

static void test_gates_and_backoff(void)
{
    cam_t c;
    cam_init(&c);
    c.in.power = SS_POWER_MAINS;
    c.cfg_enabled = c.cfg_received = true;
    IT("nothing before the start delay, unless asked");
    run(&c, SS_CHECKIN_FIRST_DELAY_MS - 1000);
    EXPECT(c.sent == 0);
    c.in.asked = true;
    run(&c, 400);
    EXPECT(c.sent == 1);

    IT("Low power mode, safe mode, or no webhook: no regular check-ins");
    c.in.stays_awake = false;
    run(&c, 60000);
    EXPECT(c.sent == 1);
    IT("Check in now still works in Low power and safe mode");
    c.in.asked = true;
    c.in.guard_tripped = true;
    run(&c, 400);
    EXPECT(c.sent == 2);
    c.in.stays_awake = true;
    run(&c, 60000);
    EXPECT(c.sent == 2);
    c.in.guard_tripped = false;
    c.in.webhook_enabled = false;
    c.in.asked = true;
    run(&c, 60000);
    EXPECT(c.sent == 2);                     /* nowhere to send it: kept until the webhook is on */
    c.in.webhook_enabled = true;
    run(&c, 400);
    EXPECT(c.sent == 3);

    IT("the portal down: 20, 40, 80, 160, 300, 300 s apart; a photo getting through resets it");
    c.portal_up = false;
    int base = c.sent;
    run(&c, 2000000);
    int k = c.sent - base;
    EXPECT(k >= 8);
    uint64_t gaps[6];
    for (int i = 0; i < 6; i++) gaps[i] = c.sent_at[base + i + 1] - c.sent_at[base + i];
    EXPECT(gaps[0] >= 20000 && gaps[0] < 20500);
    EXPECT(gaps[1] >= 40000 && gaps[1] < 40500);
    EXPECT(gaps[2] >= 80000 && gaps[2] < 80500);
    EXPECT(gaps[3] >= 160000 && gaps[3] < 160500);
    EXPECT(gaps[4] >= 300000 && gaps[4] < 300500);
    EXPECT(gaps[5] >= 300000 && gaps[5] < 300500);
    c.portal_up = true;
    photo(&c);
    int b2 = c.sent;
    run(&c, 10600);
    EXPECT(c.sent == b2 + 1);

    IT("the wait: doubling, capped at 5 minutes, never shorter than a long battery interval");
    EXPECT(ss_checkin_wait_s(10, 0) == 10 && ss_checkin_wait_s(10, 1) == 20 && ss_checkin_wait_s(10, 5) == 300);
    EXPECT(ss_checkin_wait_s(10, 16) == 300);
    EXPECT(ss_checkin_wait_s(1800, 3) == 1800);
    EXPECT(ss_checkin_wait_s(86400, 1) == 86400);

    IT("the interval in force follows the power source");
    uint32_t iv = 0;
    ss_checkin_in_t in = c.in;
    in.power = SS_POWER_BATTERY;
    ss_checkin_due(&c.st, &in, c.now, &iv);
    EXPECT(iv == 1800);
    in.power = SS_POWER_MAINS;
    ss_checkin_due(&c.st, &in, c.now, &iv);
    EXPECT(iv == 10);
    in.power = SS_POWER_SOLAR;   /* 9005: solar checks in at the battery interval */
    ss_checkin_due(&c.st, &in, c.now, &iv);
    EXPECT(iv == 1800);
    EXPECT(!ss_checkin_due(NULL, &in, c.now, NULL) && !ss_checkin_due(&c.st, NULL, c.now, NULL));
}

/* 9005: a solar camera (set_power solar) with detect mode on, day and night */
static void test_solar(void)
{
    cam_t c;
    cam_init(&c);
    c.detect = true;
    c.in.power = SS_POWER_SOLAR;           /* as ss_health_power_source() gives it, day or night */
    IT("solar: one check-in after the start, then every 30 minutes, not every 10 seconds");
    run(&c, 60000);
    EXPECT(c.sent == 1);
    uint64_t t0 = c.sent_at[0];
    run(&c, (t0 + 1800000) - c.now - 1000);
    EXPECT(c.sent == 1);
    run(&c, 2000);
    EXPECT(c.sent == 2);
    IT("solar: a clips pause (or resume) asks for a check-in, which goes at once");
    run(&c, 60000);
    EXPECT(c.sent == 2);
    c.in.asked = true;
    run(&c, 400);
    EXPECT(c.sent == 3);
    run(&c, 600000);
    EXPECT(c.sent == 3);
    IT("solar to mains: 10 second check-ins start within one interval");
    c.in.power = SS_POWER_MAINS;
    run(&c, 10400);
    EXPECT(c.sent == 4);
    run(&c, 10000);
    EXPECT(c.sent == 5);
}

int main(void)
{
    printf("== Check-in schedule (bench fix, build 9003) ==\n");
    test_bench_sequence();
    test_interval_change();
    test_detect_and_disarmed();
    test_gates_and_backoff();
    test_solar();
    if (failures) printf("%d of %d check-in checks FAILED\n", failures, checks);
    else printf("All %d check-in checks passed\n", checks);
    return failures ? 1 : 0;
}
