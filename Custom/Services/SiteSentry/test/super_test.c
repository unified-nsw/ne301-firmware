/*
 * SiteSentry fork: host-side tests for hang recovery (ss_super.c). Not part of the firmware.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ss_super.h"

static int failures = 0, checks = 0;
static const char *current = "";
#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)
#define IT(name) current = name
#define EXPECT_QUIET(cond) do { if (!(cond)) { checks++; failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)

/* one pass a second from t0 to t1 with every active task beating except `stuck` (-1: none) */
static ss_sup_result_t run(ss_sup_beats_t *b, ss_sup_ci_t *ci, uint32_t t0, uint32_t t1, int stuck, uint8_t k,
                           bool checkins, bool link, uint32_t contact_every_s, uint32_t *at)
{
    ss_sup_result_t r = { SS_SUP_OK, SS_SUP_TASKS, 0 };
    for (uint32_t t = t0; t <= t1; t += 1000) {
        for (int s = 0; s < SS_SUP_TASKS; s++) if (b->slot[s].active && s != stuck) ss_sup_beat(b, (ss_sup_task_t)s, t);
        bool contact = contact_every_s && ((t / 1000) % contact_every_s) == 0;
        r = ss_sup_check(b, ci, t, k, checkins, link, contact);
        if (r.verdict != SS_SUP_OK) { if (at) *at = t; return r; }
    }
    if (at) *at = t1;
    return r;
}

static void test_stalls(void)
{
    printf("== Hang recovery: a task that stops making progress ==\n");
    ss_sup_beats_t b;
    ss_sup_ci_t ci;
    uint32_t at = 0;
    IT("all well: nothing happens for a day");
    memset(&b, 0, sizeof(b)); memset(&ci, 0, sizeof(ci));
    ss_sup_active(&b, SS_SUP_SITESENTRY, true, 0);
    ss_sup_active(&b, SS_SUP_NETWORK, true, 0);
    ss_sup_active(&b, SS_SUP_WAKE, true, 0);
    ss_sup_result_t r = run(&b, &ci, 0, 86400000u, -1, 0, true, true, 10, &at);
    EXPECT(r.verdict == SS_SUP_OK);

    IT("the 1 Dec freeze: the SiteSentry task stops at 4156 s: restart 180 s later, not before");
    memset(&b, 0, sizeof(b)); memset(&ci, 0, sizeof(ci));
    ss_sup_active(&b, SS_SUP_SITESENTRY, true, 0);
    r = run(&b, &ci, 0, 4156000u, -1, 0, true, true, 10, &at);
    EXPECT(r.verdict == SS_SUP_OK);
    r = run(&b, &ci, 4157000u, 9000000u, SS_SUP_SITESENTRY, 0, true, true, 0, &at);
    EXPECT(r.verdict == SS_SUP_STALLED && r.task == SS_SUP_SITESENTRY && at == 4156000u + 181000u);
    EXPECT(r.stalled_ms == 181000u);

    IT("each watched task, and its limit");
    static const struct { ss_sup_task_t t; uint32_t limit; } tasks[] = {
        { SS_SUP_SITESENTRY, 180000u }, { SS_SUP_WEBHOOK, 180000u }, { SS_SUP_VIDEO_CLIPS, 60000u },
        { SS_SUP_VIDEO_REC, 60000u }, { SS_SUP_NETWORK, 60000u }, { SS_SUP_WAKE, 120000u },
    };
    for (size_t i = 0; i < sizeof(tasks) / sizeof(tasks[0]); i++) {
        memset(&b, 0, sizeof(b)); memset(&ci, 0, sizeof(ci));
        for (int s = 0; s < SS_SUP_TASKS; s++) ss_sup_active(&b, (ss_sup_task_t)s, true, 1000);
        r = run(&b, &ci, 1000, 2000000u, tasks[i].t, 0, false, true, 0, &at);
        EXPECT(r.verdict == SS_SUP_STALLED && r.task == tasks[i].t && at == 1000u + tasks[i].limit + 1000u);
        EXPECT(ss_sup_limit_ms(tasks[i].t, 0) == tasks[i].limit);
    }
    IT("a task waiting for work is not watched; busy is");
    memset(&b, 0, sizeof(b)); memset(&ci, 0, sizeof(ci));
    ss_sup_active(&b, SS_SUP_WEBHOOK, true, 0);
    ss_sup_active(&b, SS_SUP_WEBHOOK, false, 5000);      /* an upload done in 5 s */
    r = run(&b, &ci, 5000, 3600000u, SS_SUP_WEBHOOK, 0, false, true, 0, &at);   /* idle an hour */
    EXPECT(r.verdict == SS_SUP_OK);
    ss_sup_active(&b, SS_SUP_WEBHOOK, true, 3600000u);   /* busy again: counted from now */
    r = run(&b, &ci, 3600000u, 3800000u, SS_SUP_WEBHOOK, 0, false, true, 0, &at);
    EXPECT(r.verdict == SS_SUP_STALLED && r.task == SS_SUP_WEBHOOK && at == 3600000u + 181000u);
    IT("a stream starting counts as progress (no restart for an old frame time)");
    memset(&b, 0, sizeof(b)); memset(&ci, 0, sizeof(ci));
    ss_sup_beat(&b, SS_SUP_VIDEO_REC, 0);
    ss_sup_active(&b, SS_SUP_VIDEO_REC, true, 1000000u);
    EXPECT(ss_sup_check(&b, &ci, 1001000u, 0, false, false, false).verdict == SS_SUP_OK);
    IT("the 32-bit millisecond clock wrapping (49.7 days) is no stall");
    memset(&b, 0, sizeof(b)); memset(&ci, 0, sizeof(ci));
    ss_sup_active(&b, SS_SUP_SITESENTRY, true, 0xfffff000u);
    r = run(&b, &ci, 0xfffff000u, 0xfffff000u + 600000u, -1, 0, false, false, 0, &at);
    EXPECT(r.verdict == SS_SUP_OK);
    IT("a beat stored after now was read is progress, not a 49 day stall");
    EXPECT(ss_sup_check(&b, &ci, b.slot[SS_SUP_SITESENTRY].last_ms - 5u, 0, false, false, false).verdict == SS_SUP_OK);
    IT("the longest stall is the one named");
    memset(&b, 0, sizeof(b)); memset(&ci, 0, sizeof(ci));
    ss_sup_active(&b, SS_SUP_NETWORK, true, 0);
    ss_sup_active(&b, SS_SUP_VIDEO_REC, true, 10000);
    r = ss_sup_check(&b, &ci, 100000u, 0, false, false, false);
    EXPECT(r.verdict == SS_SUP_STALLED && r.task == SS_SUP_NETWORK);
    IT("back-off: limits double after two restarts in a row, four times after three");
    EXPECT(ss_sup_limit_ms(SS_SUP_VIDEO_REC, 1) == 60000u && ss_sup_limit_ms(SS_SUP_VIDEO_REC, 2) == 120000u &&
           ss_sup_limit_ms(SS_SUP_VIDEO_REC, 3) == 240000u && ss_sup_limit_ms(SS_SUP_VIDEO_REC, 9) == 240000u);
}

static void test_checkins(void)
{
    printf("== Hang recovery: no check-in answered with the network up ==\n");
    ss_sup_beats_t b;
    ss_sup_ci_t ci;
    uint32_t at = 0;
    memset(&b, 0, sizeof(b));
    IT("answered every 10 s: never");
    memset(&ci, 0, sizeof(ci));
    ss_sup_result_t r = run(&b, &ci, 0, 86400000u, -1, 0, true, true, 10, &at);
    EXPECT(r.verdict == SS_SUP_OK);
    IT("the portal stops answering at 1000 s: restart at 1300 s");
    memset(&ci, 0, sizeof(ci));
    r = run(&b, &ci, 0, 1000000u, -1, 0, true, true, 10, &at);
    r = run(&b, &ci, 1001000u, 5000000u, -1, 0, true, true, 0, &at);
    EXPECT(r.verdict == SS_SUP_NO_CHECKIN && at == 1300000u && r.stalled_ms == 300000u);
    IT("link down: never (the network, not the camera)");
    memset(&ci, 0, sizeof(ci));
    r = run(&b, &ci, 0, 86400000u, -1, 0, true, false, 0, &at);
    EXPECT(r.verdict == SS_SUP_OK);
    IT("the 5 minutes start again when the link comes back");
    r = run(&b, &ci, 86401000u, 86401000u + 299000u, -1, 0, true, true, 0, &at);
    EXPECT(r.verdict == SS_SUP_OK);
    r = run(&b, &ci, 86401000u + 300000u, 86401000u + 300000u, -1, 0, true, true, 0, &at);
    EXPECT(r.verdict == SS_SUP_NO_CHECKIN);
    IT("check-ins off (not set up, safe mode, Low power): never");
    memset(&ci, 0, sizeof(ci));
    r = run(&b, &ci, 0, 86400000u, -1, 0, false, true, 0, &at);
    EXPECT(r.verdict == SS_SUP_OK);
    IT("back-off: 5, 15, 45 minutes, then off until the portal answers");
    for (uint8_t k = 0; k < 3; k++) {
        memset(&ci, 0, sizeof(ci));
        r = run(&b, &ci, 0, 10000000u, -1, k, true, true, 0, &at);
        EXPECT(r.verdict == SS_SUP_NO_CHECKIN && at == ss_sup_checkin_limit_ms(k));
    }
    EXPECT(ss_sup_checkin_limit_ms(0) == 300000u && ss_sup_checkin_limit_ms(1) == 900000u && ss_sup_checkin_limit_ms(2) == 2700000u);
    memset(&ci, 0, sizeof(ci));
    r = run(&b, &ci, 0, 86400000u, -1, 3, true, true, 0, &at);
    EXPECT(r.verdict == SS_SUP_OK && ss_sup_checkin_limit_ms(3) == 0);
    IT("a portal down for a day: at most 3 restarts (then the guard's safe mode or the back-off holds)");
    {
        uint8_t k = 0;
        int restarts = 0;
        uint32_t clock = 0;
        for (int boot = 0; boot < 50 && clock < 86400000u; boot++) {
            memset(&ci, 0, sizeof(ci));
            uint32_t up = 0;
            r = run(&b, &ci, 0, 86400000u - clock, -1, k, true, true, 0, &up);
            clock += up + 30000u;
            if (r.verdict == SS_SUP_OK) break;
            restarts++;
            k++;
        }
        EXPECT(restarts == 3);
    }
}

static void test_report(void)
{
    printf("== Hang recovery: the report kept across the restart ==\n");
    ss_hang_t h, back;
    memset(&h, 0, sizeof(h));
    h.reason = SS_RESTART_STALLED;
    h.task = SS_SUP_WEBHOOK;
    h.restarts_in_row = 1;
    h.uptime_s = 4337;
    h.stalled_s = 181;
    h.heap_free = 123 * 1024;
    h.psram_free = 31 * 1024 * 1024;
    strcpy(h.stack_name[0], "sitesentry"); h.stack_free[0] = 9300;
    strcpy(h.stack_name[1], "webhook_push"); h.stack_free[1] = 1200;
    h.checkin_ok = 0; h.checkin_ago_s = 190;
    h.enc_running = 1; h.clips_state = 1; h.live_state = 0; h.wake_state = 2; h.rec_state = 0;
    memcpy(h.where, "http: waiting for the answer", 24);   /* 24 bytes, no terminator: printed cut, never past */
    h.where_s = 175;
    strcpy(h.holder, "webhook_pus");
    h.holder_s = 3;
    ss_hang_seal(&h);
    IT("written and read back (as NVS keeps bytes) it is the same, and valid");
    uint8_t nvs[sizeof(ss_hang_t)];
    memcpy(nvs, &h, sizeof(nvs));
    memcpy(&back, nvs, sizeof(back));
    EXPECT(ss_hang_valid(&back) && memcmp(&back, &h, sizeof(h)) == 0);
    IT("a damaged or cleared report is not used");
    nvs[20] ^= 0x10;
    memcpy(&back, nvs, sizeof(back));
    EXPECT(!ss_hang_valid(&back));
    memset(&back, 0, sizeof(back));
    EXPECT(!ss_hang_valid(&back));
    memset(&back, 0xff, sizeof(back));
    EXPECT(!ss_hang_valid(&back));
    IT("the detail line says what staff need");
    char d[600];
    ss_hang_detail(&h, d, sizeof(d));
    printf("  detail: %s\n", d);
    EXPECT(strstr(d, "webhook made no progress for 181 s") && strstr(d, "restart 1 in a row") && strstr(d, "PSRAM 31744 KB") &&
           strstr(d, "webhook_pus 1200") == NULL && strstr(d, "webhook_push 1200") && strstr(d, "not answered 190 s") &&
           strstr(d, "encoder running") && strstr(d, "wake connected"));
    IT("9015: where the stalled task waited, who held the SiteSentry lock, the SiteSentry task's last pass");
    EXPECT(strstr(d, "at \"http: waiting for the an\" for 175 s") && strstr(d, "lock held by webhook_pus") &&
           strstr(d, "last passed 3 s before"));
    IT("9015: a version 1 report (9013, 9014) is not read as version 2");
    {
        ss_hang_t old = h;
        old.version = 1;
        EXPECT(!ss_hang_valid(&old));
    }
    IT("it never runs past its buffer");
    char small[40];
    ss_hang_detail(&h, small, sizeof(small));
    EXPECT(strlen(small) == sizeof(small) - 1);
    IT("sitesentry.last_restart");
    cJSON *j = ss_last_restart_json(SS_RESTART_STALLED, &h);
    EXPECT(j && strcmp(cJSON_GetObjectItem(j, "reason")->valuestring, "task_stalled") == 0 &&
           cJSON_GetObjectItem(j, "at_uptime_s")->valuedouble == 4337 && strstr(cJSON_GetObjectItem(j, "detail")->valuestring, "webhook"));
    cJSON_Delete(j);
    h.reason = SS_RESTART_NO_CHECKIN; h.task = 0xff; h.stalled_s = 300;
    ss_hang_detail(&h, d, sizeof(d));
    EXPECT(strstr(d, "no check-in answered for 300 s with the network up") != NULL);
    IT("an unexpected reset from the flags, with no report");
    EXPECT(ss_restart_from_flags(true, false, false, false) == SS_RESTART_WATCHDOG);
    EXPECT(ss_restart_from_flags(false, false, true, false) == SS_RESTART_BROWNOUT);
    EXPECT(ss_restart_from_flags(true, false, true, false) == SS_RESTART_BROWNOUT);
    EXPECT(ss_restart_from_flags(false, false, false, true) == SS_RESTART_LOCKUP);
    EXPECT(ss_restart_from_flags(false, false, false, false) == SS_RESTART_NONE);
    j = ss_last_restart_json(SS_RESTART_WATCHDOG, NULL);
    EXPECT(j && strcmp(cJSON_GetObjectItem(j, "reason")->valuestring, "watchdog") == 0 && cJSON_IsNull(cJSON_GetObjectItem(j, "at_uptime_s")));
    cJSON_Delete(j);
    EXPECT(ss_last_restart_json(SS_RESTART_NONE, NULL) == NULL);
    EXPECT(strcmp(ss_restart_name(SS_RESTART_NO_CHECKIN), "no_checkin") == 0 && strcmp(ss_restart_name(SS_RESTART_LOCKUP), "lockup") == 0 &&
           strcmp(ss_restart_name(SS_RESTART_TEST), "test") == 0);
}

/* ---------- 9014: the restart loop of 2 Dec, the feed rule, the card's grace, the loop counter ---------- */

/*
 * The bench, 2 Dec, on 9013: after a brown-out every start sent one check-in at 8 s of uptime and
 * the IWDG restarted the camera about 27 s after the last, with no hang report and nothing
 * counted, for good. 9013's feed rule: once the supervisor started (part way through start-up) it
 * was the only feeder, so any 16 s in which it made no pass was a restart, and no restart of that
 * kind was ever counted (only the supervisor's own restarts were). The model below runs starts
 * one after another on a simulated clock with a simulated IWDG (16 s), wdgTask (once a second),
 * the supervisor (starts at 5 s, once a second) and a long card mount after the cut that keeps the
 * supervisor from passing (hold_ms from 8 s: the stand-in for whatever held it on the camera).
 * With SUPER_AS_9013 defined the same checks run with 9013's rule and fail.
 */
#define SIM_IWDG_MS      16000u
#define SIM_SUP_START_MS  5000u
#define SIM_HOLD_FROM_MS  8000u
#define SIM_BOOT_MS       3000u     /* FSBL and the reset itself, before the uptime clock starts */

typedef struct {
    uint8_t nvs_loop;               /* what NVS keeps across every restart */
    bool nvs_has;
    int restarts;
    uint32_t last_restart_wall_ms;
    uint32_t min_gap_ms;            /* the shortest run between two restarts after the second */
} sim_t;

static bool sim_feed_rule(uint32_t now, bool supervised, uint32_t last_pass, bool legacy)
{
    if (legacy) return !supervised;   /* 9013: wdgTask stopped feeding once the supervisor took over */
    return ss_wdg_feed_ok(now, supervised, last_pass);
}

/* one start: returns the uptime of the IWDG restart, or 0 if it ran to `limit_ms`. The supervisor
 * makes no pass from hold_from for hold_ms (0xffffffff: for ever), except in recovery, where the
 * card that held it is not mounted. */
static uint32_t sim_start(sim_t *s, ss_restart_t why, uint32_t hold_from, uint32_t hold_ms, uint32_t limit_ms, bool legacy,
                          bool *was_recovery)
{
    uint8_t count = s->nvs_has ? s->nvs_loop : 0;
    bool recovery = false;
    if (!legacy) {
        uint8_t next = ss_loop_count_after_start(count, why);
        if (next != count) { s->nvs_loop = next; s->nvs_has = true; }
        count = next;
        recovery = ss_loop_recovery(count);
    }
    if (was_recovery) *was_recovery = recovery;
    bool supervised = false;
    uint32_t last_feed = 0, last_pass = 0, clean_from = 0;
    for (uint32_t t = 0; t <= limit_ms; t += 100) {
        bool sup_running = t >= SIM_SUP_START_MS;
        if (t == SIM_SUP_START_MS) { supervised = !recovery; last_pass = t; }
        bool held = !recovery && hold_ms && t >= hold_from && (hold_ms == 0xffffffffu || t < hold_from + hold_ms);
        if (sup_running && !held && t % 1000 == 0 && t > SIM_SUP_START_MS) {
            last_pass = t;
            last_feed = t;   /* the supervisor feeds on a good pass (recovery: as stock) */
            if (!legacy && count && t - clean_from >= SS_LOOP_CLEAN_MS) {
                count = ss_loop_after_clean(count);
                clean_from = t;
                s->nvs_loop = count; s->nvs_has = true;
                if (recovery) { recovery = false; supervised = true; }
            }
        }
        if (t % 1000 == 0) {   /* wdgTask */
            bool gate = sim_feed_rule(t, sup_running && supervised, last_pass, legacy);
            if (!sup_running || gate) last_feed = t;
        }
        if (t - last_feed > SIM_IWDG_MS) return t;
    }
    return 0;
}

/* starts one after another for `wall_ms`, each with the same long mount after the cut */
static void sim_run(sim_t *s, uint32_t hold_ms, uint32_t wall_ms, bool legacy, int *recovery_starts)
{
    memset(s, 0, sizeof(*s));
    s->min_gap_ms = 0xffffffffu;
    ss_restart_t why = SS_RESTART_BROWNOUT;   /* the first start after the cut */
    uint32_t wall = 0;
    if (recovery_starts) *recovery_starts = 0;
    while (wall < wall_ms) {
        bool rec = false;
        uint32_t up = sim_start(s, why, SIM_HOLD_FROM_MS, hold_ms, wall_ms - wall, legacy, &rec);
        if (rec && recovery_starts) (*recovery_starts)++;
        if (!up) break;
        wall += up + SIM_BOOT_MS;
        if (s->restarts >= 2 && wall - s->last_restart_wall_ms < s->min_gap_ms) s->min_gap_ms = wall - s->last_restart_wall_ms;
        s->last_restart_wall_ms = wall;
        s->restarts++;
        why = SS_RESTART_WATCHDOG;
    }
}

static void test_boot_loop(void)
{
#ifdef SUPER_AS_9013
    const bool legacy = true;
    printf("== Restart loop (9014): the checks run with 9013's rule (SUPER_AS_9013), they must fail ==\n");
#else
    const bool legacy = false;
    printf("== Restart loop (9014): the 2 Dec loop, the feed rule and recovery ==\n");
#endif
    sim_t s;
    int rec = 0;
    IT("9013's rule, as built, replayed: the supervisor held 20 s at 8 s by the mount gives the bench's loop");
    sim_run(&s, 20000u, 3600000u, true, NULL);
    printf("  9013: %d restarts in an hour, one every %lu s\n", s.restarts, (unsigned long)(s.last_restart_wall_ms / (s.restarts ? s.restarts : 1) / 1000u));
    EXPECT(s.restarts > 100);   /* the loop is reproduced: never ends, about every 27 s */
    {
        sim_t one;
        memset(&one, 0, sizeof(one));
        uint32_t up = sim_start(&one, SS_RESTART_WATCHDOG, SIM_HOLD_FROM_MS, 20000u, 600000u, true, NULL);
        EXPECT(up > 20000u && up < 26000u && up + SIM_BOOT_MS >= 25000u && up + SIM_BOOT_MS <= 29000u);
    }

    IT("a start that holds the supervisor 20 s (or 100 s) during start-up: no IWDG restart at all");
    sim_run(&s, 20000u, 3600000u, legacy, NULL);
    EXPECT(s.restarts == 0);
    sim_run(&s, 100000u, 3600000u, legacy, NULL);
    EXPECT(s.restarts == 0);

    IT("held 20 s after start-up: no restart (up to 30 s without a pass is allowed)");
    {
        sim_t one;
        memset(&one, 0, sizeof(one));
        EXPECT(sim_start(&one, SS_RESTART_NONE, 300000u, 20000u, 600000u, legacy, NULL) == 0);
    }

    IT("a supervisor that never passes again: at most 2 restarts, then recovery runs, restarts at most every 10 minutes");
    sim_run(&s, 0xffffffffu, 3600000u, legacy, &rec);
    printf("  %d restarts in an hour, %d starts in recovery, shortest run after the second %lu s\n", s.restarts, rec,
           (unsigned long)(s.min_gap_ms == 0xffffffffu ? 0 : s.min_gap_ms / 1000u));
    EXPECT(s.restarts >= 2 && s.restarts <= 2 + 3600000 / (int)SS_LOOP_CLEAN_MS);
    EXPECT(rec == s.restarts - 1);   /* every start after the second is in recovery */
    EXPECT(rec >= 1);
    EXPECT(s.min_gap_ms >= SS_LOOP_CLEAN_MS);

    IT("the IWDG still fires when the supervisor stops after start-up (30 s, then 16 s)");
    {
        sim_t one;
        memset(&one, 0, sizeof(one));
        uint32_t up = sim_start(&one, SS_RESTART_NONE, 300000u, 0xffffffffu, 900000u, legacy, NULL);
        EXPECT(up >= 300000u + SS_WDG_PASS_MAX_MS && up <= 300000u + SS_WDG_PASS_MAX_MS + SIM_IWDG_MS + 1000u);
    }
}

static void test_feed_rule(void)
{
    printf("== Restart loop (9014): who feeds the IWDG ==\n");
    IT("before the supervisor, and in recovery: as stock");
    EXPECT(ss_wdg_feed_ok(5000u, false, 0) && ss_wdg_feed_ok(9000000u, false, 0));
    IT("the first 2 minutes: always (start-up, the card mount, the network)");
    EXPECT(ss_wdg_feed_ok(0, true, 0) && ss_wdg_feed_ok(119999u, true, 0));
    IT("then: while the supervisor passed in the last 30 s");
    EXPECT(ss_wdg_feed_ok(200000u, true, 170000u) && !ss_wdg_feed_ok(200000u, true, 169999u));
    IT("a pass stamped after now was read is a pass");
    EXPECT(ss_wdg_feed_ok(200000u, true, 200500u));
    IT("the clock wrapping");
    EXPECT(ss_wdg_feed_ok(5000u, true, 0xfffff000u));
}

static void test_card_grace(void)
{
    printf("== Restart loop (9014): a card mount or recovery is not a hang ==\n");
    ss_sup_beats_t b;
    ss_sup_ci_t ci;
    uint32_t at = 0;
    IT("the webhook waits 200 s on a card being recovered: no restart (9013: restarted at 181 s)");
    memset(&b, 0, sizeof(b)); memset(&ci, 0, sizeof(ci));
    ss_sup_active(&b, SS_SUP_WEBHOOK, true, 0);
    ss_sup_card(&b, true, 0);
    ss_sup_result_t r = run(&b, &ci, 0, 200000u, SS_SUP_WEBHOOK, 0, false, true, 0, &at);
    EXPECT(r.verdict == SS_SUP_OK);
    ss_sup_card(&b, false, 200000u);
    ss_sup_active(&b, SS_SUP_WEBHOOK, false, 201000u);
    r = run(&b, &ci, 201000u, 3600000u, -1, 0, false, true, 0, &at);
    EXPECT(r.verdict == SS_SUP_OK);
    IT("still stuck after the card is done: judged from the end of the card's work");
    memset(&b, 0, sizeof(b)); memset(&ci, 0, sizeof(ci));
    ss_sup_active(&b, SS_SUP_WEBHOOK, true, 0);
    ss_sup_card(&b, true, 0);
    ss_sup_card(&b, false, 200000u);
    r = run(&b, &ci, 200000u, 3600000u, SS_SUP_WEBHOOK, 0, false, true, 0, &at);
    EXPECT(r.verdict == SS_SUP_STALLED && at == 200000u + 181000u);
    IT("a card that takes for ever: the grace ends after 5 minutes");
    memset(&b, 0, sizeof(b)); memset(&ci, 0, sizeof(ci));
    ss_sup_active(&b, SS_SUP_WEBHOOK, true, 0);
    ss_sup_card(&b, true, 0);
    r = run(&b, &ci, 0, 3600000u, SS_SUP_WEBHOOK, 0, false, true, 0, &at);
    EXPECT(r.verdict == SS_SUP_STALLED && at == SS_SUP_CARD_MAX_MS + 1000u);
    IT("a second mount keeps its own start");
    memset(&b, 0, sizeof(b));
    ss_sup_card(&b, true, 1000u);
    ss_sup_card(&b, true, 50000u);
    EXPECT(b.card_since == 1000u);
}

static void test_loop_counter(void)
{
    printf("== Restart loop (9014): the count kept in NVS and the recovery state ==\n");
    uint8_t nvs = 0;   /* NVS keeps a byte across every kind of restart */
    IT("two watchdog restarts in a row: recovery at the second");
    nvs = ss_loop_count_after_start(nvs, SS_RESTART_WATCHDOG);
    EXPECT(nvs == 1 && !ss_loop_recovery(nvs));
    nvs = ss_loop_count_after_start(nvs, SS_RESTART_WATCHDOG);
    EXPECT(nvs == 2 && ss_loop_recovery(nvs));
    IT("a brown-out, a power cycle, the reboot command or a firmware update in between change nothing");
    EXPECT(ss_loop_count_after_start(1, SS_RESTART_BROWNOUT) == 1 && ss_loop_count_after_start(1, SS_RESTART_NONE) == 1);
    EXPECT(ss_loop_recovery(ss_loop_count_after_start(ss_loop_count_after_start(0, SS_RESTART_WATCHDOG), SS_RESTART_BROWNOUT)) == false);
    IT("lock-ups and the supervisor's own restarts count too");
    EXPECT(ss_loop_count_after_start(0, SS_RESTART_LOCKUP) == 1 && ss_loop_count_after_start(0, SS_RESTART_STALLED) == 1 &&
           ss_loop_count_after_start(0, SS_RESTART_NO_CHECKIN) == 1 && ss_loop_count_after_start(0, SS_RESTART_TEST) == 1);
    IT("it never wraps back to 0");
    EXPECT(ss_loop_count_after_start(250, SS_RESTART_WATCHDOG) == 250);
    IT("sitesentry.recovery while it is on, and the time left");
    cJSON *j = ss_recovery_json(2, 0);
    EXPECT(j && cJSON_GetObjectItem(j, "restarts_in_row")->valuedouble == 2 && cJSON_GetObjectItem(j, "clears_in_s")->valuedouble == 600 &&
           strstr(cJSON_GetObjectItem(j, "detail")->valuestring, "10 minutes") && !strstr(cJSON_GetObjectItem(j, "detail")->valuestring, "\xe2\x80\x94"));
    cJSON_Delete(j);
    j = ss_recovery_json(3, 599500u);
    EXPECT(j && cJSON_GetObjectItem(j, "clears_in_s")->valuedouble == 1);
    cJSON_Delete(j);
    EXPECT(ss_recovery_json(1, 0) == NULL && ss_recovery_json(0, 0) == NULL);
    IT("last_restart says how many in a row and whether it is in recovery");
    j = ss_last_restart_json(SS_RESTART_WATCHDOG, NULL);
    ss_last_restart_add_loop(j, 2, true);
    EXPECT(cJSON_GetObjectItem(j, "restarts_in_row")->valuedouble == 2 && cJSON_IsTrue(cJSON_GetObjectItem(j, "recovery")));
    cJSON_Delete(j);
}

/*
 * 9015: the 2 Dec bench on 9014. After two supervisor restarts in a row (k = 2) the SiteSentry
 * task is stuck from the start: it never completes a pass, so it never reaches the check-in code
 * and the no-check-in rule (b) is never armed. 9014 judged it by 2 x 180 s and confirmed the slot
 * after 30 minutes on the supervisor's word alone; in recovery it judged nothing. 9015 judges a
 * task that never passed by the plain limit, judges the SiteSentry task in recovery too, and never
 * confirms the slot while the task is not passing. With SUPER_AS_9014 the same checks run with
 * 9014's rules and must fail.
 */
#ifdef SUPER_AS_9014
static const bool rules_9014 = true;
#else
static const bool rules_9014 = false;
#endif

/* seconds until the supervisor restarts the camera (0: not within `limit_s`) */
static uint32_t stuck_from_start(uint8_t k, bool recovery, uint32_t limit_s)
{
    ss_sup_beats_t b;
    ss_sup_ci_t ci;
    memset(&b, 0, sizeof(b)); memset(&ci, 0, sizeof(ci));
    ss_sup_active(&b, SS_SUP_SITESENTRY, true, 5000u);   /* ss_super_start: busy from the service start */
    for (uint32_t t = 6000u; t <= limit_s * 1000u; t += 1000u) {
        bool restart;
        if (rules_9014) {
            /* 9014: nothing judged in recovery; otherwise the k-scaled limit; (b) never armed */
            restart = !recovery && t - b.slot[SS_SUP_SITESENTRY].last_ms > ss_sup_limit_ms(SS_SUP_SITESENTRY, k);
        } else {
            ss_sup_result_t r = recovery ? ss_sup_check_recovery(&b, t) : ss_sup_check(&b, &ci, t, k, false, true, false);
            restart = r.verdict != SS_SUP_OK;
        }
        if (restart) return t / 1000u;
    }
    return 0;
}

static bool slot_confirmed_at(uint32_t up_ms, const ss_sup_slot_t *ss, bool expected)
{
    if (rules_9014) return up_ms >= SS_SLOT_CONFIRM_ALONE_MS;   /* 9014: supervisor passing, 30 minutes */
    return ss_slot_confirm_due(up_ms, false, false, true, ss_slot_sitesentry_ok(ss, up_ms), true, expected);
}

static void test_hang_from_start(void)
{
    if (rules_9014) printf("== Hung from the start (9015): the checks run with 9014's rules (SUPER_AS_9014), they must fail ==\n");
    else printf("== Hung from the start (9015): the 2 Dec 9014 bench ==\n");
    IT("k = 0: restarted 180 s after the service start");
    uint32_t at = stuck_from_start(0, false, 3600);
    EXPECT(at == 186);
    IT("k = 2 (two supervisor restarts before): still 180 s, so FSBL rolls back within 10 minutes (9014: 360 s)");
    at = stuck_from_start(2, false, 3600);
    EXPECT(at != 0 && at <= 190);
    IT("k = 3: still 180 s (9014: 720 s)");
    at = stuck_from_start(3, false, 3600);
    EXPECT(at != 0 && at <= 190);
    IT("in recovery: restarted too, by twice the limit (9014: never)");
    at = stuck_from_start(0, true, 3600);
    EXPECT(at != 0 && at <= 370);
    IT("a task that did pass and then is slow keeps the back-off (k = 2: 360 s)");
    {
        ss_sup_beats_t b; ss_sup_ci_t ci;
        memset(&b, 0, sizeof(b)); memset(&ci, 0, sizeof(ci));
        ss_sup_active(&b, SS_SUP_SITESENTRY, true, 0);
        ss_sup_beat(&b, SS_SUP_SITESENTRY, 10000u);
        EXPECT(ss_sup_check(&b, &ci, 10000u + 300000u, 2, false, true, false).verdict == SS_SUP_OK);
        EXPECT(ss_sup_check(&b, &ci, 10000u + 361000u, 2, false, true, false).verdict == SS_SUP_STALLED);
    }
    IT("the slot is never confirmed while the SiteSentry task has never passed (9014: confirmed at 30 minutes)");
    ss_sup_slot_t never = { 5000u, 1, 0 };
    EXPECT(!slot_confirmed_at(SS_SLOT_CONFIRM_ALONE_MS, &never, false));
    EXPECT(!slot_confirmed_at(2u * SS_SLOT_CONFIRM_ALONE_MS, &never, false));
    IT("the slot is never confirmed by time alone while check-ins are expected and none was answered");
    ss_sup_slot_t fine = { SS_SLOT_CONFIRM_ALONE_MS, 1, 1 };
    EXPECT(!slot_confirmed_at(SS_SLOT_CONFIRM_ALONE_MS, &fine, true));
    IT("rule (c): check-ins expected, the task passing, none attempted: restarted at 12 minutes (9014: never)");
    {
        ss_sup_attempt_t a = { true, 20000u, 0, 10 };
        uint32_t when = 0;
        for (uint32_t t = 20000u; t <= 7200000u && !when; t += 1000u) {
            bool late = rules_9014 ? false : ss_sup_attempt_late_ms(&a, 10000u, true, t) != 0;
            if (late) when = t;
        }
        EXPECT(when != 0 && when - 20000u <= ss_sup_attempt_limit_ms(10) + 1000u);
        EXPECT(ss_sup_attempt_limit_ms(10) == 720000u);
    }
}

static void test_attempt_rule(void)
{
    printf("== Check-ins due but not attempted (9015, rule c) ==\n");
    ss_sup_attempt_t a = { true, 0, 0, 10 };
    IT("attempts every 10 s: never late");
    for (uint32_t t = 0; t <= 86400000u; t += 10000u) { a.last_try_ms = t; EXPECT_QUIET(ss_sup_attempt_late_ms(&a, 0, true, t + 9999u) == 0); }
    IT("the longest back-off after failures (300 s) is not late");
    a.last_try_ms = 1000000u;
    EXPECT(ss_sup_attempt_late_ms(&a, 0, true, 1000000u + 300000u) == 0);
    EXPECT(ss_sup_attempt_late_ms(&a, 0, true, 1000000u + 720000u) == 0);
    EXPECT(ss_sup_attempt_late_ms(&a, 0, true, 1000000u + 721000u) == 721000u);
    IT("not expected (portal has not turned check-ins on, or no webhook): never");
    a.expected = false;
    EXPECT(ss_sup_attempt_late_ms(&a, 0, true, 99000000u) == 0);
    IT("link down: never; counted again from the link coming back");
    a.expected = true; a.last_try_ms = 0; a.expected_since_ms = 0;
    EXPECT(ss_sup_attempt_late_ms(&a, 0, false, 99000000u) == 0);
    EXPECT(ss_sup_attempt_late_ms(&a, 98000000u, true, 98000000u + 700000u) == 0);
    EXPECT(ss_sup_attempt_late_ms(&a, 98000000u, true, 98000000u + 721000u) != 0);
    IT("a long interval (battery, 1800 s) gets its own limit");
    EXPECT(ss_sup_attempt_limit_ms(1800) == 2u * 1800000u + 120000u);
    IT("the restart is named checkin_not_attempted and counts toward the loop");
    EXPECT(strcmp(ss_restart_name(SS_RESTART_NO_ATTEMPT), "checkin_not_attempted") == 0);
    EXPECT(ss_loop_count_after_start(0, SS_RESTART_NO_ATTEMPT) == 0 || ss_loop_count_after_start(0, SS_RESTART_NO_ATTEMPT) == 1);
}

static void test_crumb(void)
{
    printf("== What the processor did before a watchdog restart (9015, RTC backup registers) ==\n");
    ss_crumb_t c, back;
    uint32_t w[SS_CRUMB_WORDS];
    char d[300];
    IT("a starved wdgTask: the task that kept it out is named");
    memset(&c, 0, sizeof(c));
    c.magic = SS_CRUMB_MAGIC; c.up_s = 24; c.wdg_s = 7; c.sup_s = 23;
    strncpy(c.hog, "web_server", sizeof(c.hog));
    c.info = 9u | (17u << 8);
    ss_crumb_to_words(&c, w);
    ss_crumb_from_words(&back, w);
    EXPECT(memcmp(&c, &back, sizeof(c)) == 0 && ss_crumb_valid(&back));
    ss_crumb_detail(&back, d, sizeof(d));
    printf("  detail: %s\n", d);
    EXPECT(strstr(d, "up 24 s") && strstr(d, "at 7 s") && strstr(d, "web_server (priority 9)") && strstr(d, "17 s"));
    EXPECT(strlen(d) < 230 && !strstr(d, "\xe2\x80\x94") && !strstr(d, "\xe2\x80\x93"));
    IT("a fault: kind, task, pc, lr and cfsr");
    memset(&c, 0, sizeof(c));
    c.magic = SS_CRUMB_MAGIC; c.up_s = 30; c.wdg_s = 29; c.sup_s = 29;
    strncpy(c.hog, "sitesentry", sizeof(c.hog));
    c.info = (1u << 24) | ((uint32_t)SS_FAULT_HARD << 16);
    c.fault_pc = 0x34012345u; c.fault_lr = 0x34054321u; c.fault_cfsr = 0x00008200u;
    ss_crumb_detail(&c, d, sizeof(d));
    printf("  detail: %s\n", d);
    EXPECT(strstr(d, "a hard fault") && strstr(d, "in sitesentry") && strstr(d, "0x34012345") && strstr(d, "0x00008200"));
    IT("nothing written (a power cut cleared it, or another firmware): nothing said");
    memset(&c, 0, sizeof(c));
    ss_crumb_detail(&c, d, sizeof(d));
    EXPECT(!ss_crumb_valid(&c) && d[0] == '\0');
    IT("wdgTask late with nobody ready above it: interrupts or the scheduler stopped");
    memset(&c, 0, sizeof(c));
    c.magic = SS_CRUMB_MAGIC; c.up_s = 40; c.wdg_s = 20; c.sup_s = 20;
    ss_crumb_detail(&c, d, sizeof(d));
    EXPECT(strstr(d, "interrupts or the scheduler stopped") != NULL);
}

/* ---------- us-v4.3.1-17: decide() once per start, the 20 word breadcrumb, fault restarts ---------- */

#ifdef SUPER_AS_9016
/* 9014 to 9016: an exchange that writes 1 even over "done" (2) */
static int turn_9016(volatile int *state)
{
    int was = __atomic_exchange_n((int *)state, 1, __ATOMIC_ACQ_REL);
    return was == 0 ? SS_DECIDE_MINE : SS_DECIDE_WAIT;   /* 9015/9016 waited for any non-zero */
}
#define TURN turn_9016
#else
#define TURN ss_decide_turn
#endif

static void test_decide_turn(void)
{
    printf("== The restart count is read once per start, and later callers never wait (us-v4.3.1-17) ==\n");
    volatile int st = 0;
    IT("the first caller decides");
    EXPECT(TURN(&st) == SS_DECIDE_MINE && st == 1);
    IT("a caller while it decides waits");
    EXPECT(TURN(&st) == SS_DECIDE_WAIT && st == 1);
    __atomic_store_n((int *)&st, 2, __ATOMIC_RELEASE);
    IT("after it is done, every later caller returns at once (9016 waited 3 s each: 310 warnings on 2 Dec)");
    int waits = 0;
    for (int i = 0; i < 100; i++) if (TURN(&st) != SS_DECIDE_DONE) waits++;
    EXPECT(waits == 0);
    IT("done stays done (9016 wrote 1 over it)");
    EXPECT(st == 2);
}

struct lines { int n; size_t longest; char all[600]; };
static void put_line(const char *line, size_t len, void *ctx)
{
    struct lines *l = (struct lines *)ctx;
    l->n++;
    if (len > l->longest) l->longest = len;
    size_t at = strlen(l->all);
    snprintf(l->all + at, sizeof(l->all) - at, "%.*s|", (int)len, line);
}

static void test_crumb_17(void)
{
    printf("== The fault breadcrumb carries every register, in short lines (us-v4.3.1-17) ==\n");
    ss_crumb_t c, back;
    uint32_t w[SS_CRUMB_WORDS];
    char d[400];
    memset(&c, 0, sizeof(c));
    c.magic = SS_CRUMB_MAGIC; c.up_s = 14; c.wdg_s = 14; c.sup_s = 13;
    strncpy(c.hog, "web_server", sizeof(c.hog));
    c.info = (1u << 24) | ((uint32_t)SS_FAULT_HARD << 16);
    c.fault_pc = 0x90191506u; c.fault_lr = 0x9008a1c3u; c.fault_cfsr = 0x00008200u;
    c.fault_bfar = 0xa5a5a5a5u; c.fault_mmfar = 0xa5a5a5a5u; c.fault_hfsr = 0x40000000u;
    c.r0 = 0xa5a5a5a5u; c.r1 = 2000u; c.r2 = 3u; c.r3 = 0xa5a5a5a5u; c.r12 = 0x12u;
    IT("20 words, in and out unchanged");
    ss_crumb_to_words(&c, w);
    ss_crumb_from_words(&back, w);
    EXPECT(SS_CRUMB_WORDS == 20 && memcmp(&c, &back, sizeof(c)) == 0);
    IT("the detail names pc, lr, cfsr, hfsr, bfar, mmfar and r0 to r3, r12");
    ss_crumb_detail(&back, d, sizeof(d));
    printf("  detail: %s\n", d);
    EXPECT(strstr(d, "in web_server") && strstr(d, "pc 0x90191506") && strstr(d, "lr 0x9008a1c3") && strstr(d, "cfsr 0x00008200") &&
           strstr(d, "hfsr 0x40000000") && strstr(d, "bfar 0xa5a5a5a5") && strstr(d, "mmfar 0xa5a5a5a5") && strstr(d, "r0 0xa5a5a5a5") &&
           strstr(d, "r1 0x000007d0") && strstr(d, "r3 0xa5a5a5a5") && strstr(d, "r12 0x00000012"));
    EXPECT(!strstr(d, "\xe2\x80\x94") && !strstr(d, "\xe2\x80\x93"));
    IT("logged in lines of at most 100 characters, cut at \"; \", nothing lost (9016 lost the lr)");
    struct lines l;
    memset(&l, 0, sizeof(l));
    int n = ss_split_lines(d, 100, put_line, &l);
    printf("  lines: %s\n", l.all);
    EXPECT(n >= 4 && l.longest <= 100 && strstr(l.all, "lr 0x9008a1c3") && strstr(l.all, "r12 0x00000012"));
    /* the log keeps 256 bytes of a line: the prefix is under 90 */
    EXPECT(l.longest + 90 < 256);
    IT("a fault in web_server is told apart from one elsewhere");
    EXPECT(ss_crumb_is_fault(&c) && ss_crumb_fault_in(&c, "web_server") && !ss_crumb_fault_in(&c, "sitesentry"));
    IT("a fault restart (now a software reset) is \"fault\", not none");
    EXPECT(ss_restart_with_crumb(SS_RESTART_NONE, &c) == SS_RESTART_FAULT);
    EXPECT(ss_restart_with_crumb(SS_RESTART_WATCHDOG, &c) == SS_RESTART_FAULT);
    EXPECT(ss_restart_with_crumb(SS_RESTART_BROWNOUT, &c) == SS_RESTART_BROWNOUT);
    EXPECT(strcmp(ss_restart_name(SS_RESTART_FAULT), "fault") == 0);
    IT("a timer breadcrumb (no fault) leaves the reason alone");
    ss_crumb_t t = c;
    t.info = 0;
    EXPECT(ss_restart_with_crumb(SS_RESTART_NONE, &t) == SS_RESTART_NONE && !ss_crumb_fault_in(&t, "web_server"));
    IT("fault restarts count toward recovery: two in a row is recovery");
    uint8_t k = ss_loop_count_after_start(0, SS_RESTART_FAULT);
    k = ss_loop_count_after_start(k, SS_RESTART_FAULT);
    EXPECT(k == 2 && ss_loop_recovery(k));
    IT("last_restart for a fault says so");
    cJSON *j = ss_last_restart_json(SS_RESTART_FAULT, NULL);
    cJSON *r = j ? cJSON_GetObjectItem(j, "reason") : NULL;
    cJSON *dt = j ? cJSON_GetObjectItem(j, "detail") : NULL;
    EXPECT(r && cJSON_IsString(r) && strcmp(r->valuestring, "fault") == 0 && dt && strstr(dt->valuestring, "restarted at once"));
    cJSON_Delete(j);
}

int main(void)
{
    test_stalls();
    test_checkins();
    test_report();
    test_boot_loop();
    test_feed_rule();
    test_card_grace();
    test_loop_counter();
    test_hang_from_start();
    test_attempt_rule();
    test_crumb();
    test_decide_turn();
    test_crumb_17();
    if (failures) { printf("%d of %d hang recovery checks FAILED\n", failures, checks); return 1; }
    printf("All %d hang recovery checks passed\n", checks);
    return 0;
}
