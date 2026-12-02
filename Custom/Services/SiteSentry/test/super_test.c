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
    char d[400];
    ss_hang_detail(&h, d, sizeof(d));
    printf("  detail: %s\n", d);
    EXPECT(strstr(d, "webhook made no progress for 181 s") && strstr(d, "restart 1 in a row") && strstr(d, "PSRAM 31744 KB") &&
           strstr(d, "webhook_pus 1200") == NULL && strstr(d, "webhook_push 1200") && strstr(d, "not answered 190 s") &&
           strstr(d, "encoder running") && strstr(d, "wake connected"));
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

int main(void)
{
    test_stalls();
    test_checkins();
    test_report();
    if (failures) { printf("%d of %d hang recovery checks FAILED\n", failures, checks); return 1; }
    printf("All %d hang recovery checks passed\n", checks);
    return 0;
}
