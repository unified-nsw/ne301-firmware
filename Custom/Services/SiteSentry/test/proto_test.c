/*
 * SiteSentry fork: host-side tests for ss_proto.c (patch 2: reply commands and acks).
 * Not part of the firmware. Uses the firmware's own cJSON.
 *
 * The command shapes are the portal's (src/gateway/ne301/reply.ts), and the limits are the
 * portal's (src/commands/validate.ts): the camera must refuse whatever the portal would refuse.
 */
#include <stdio.h>
#include <string.h>
#include "ss_proto.h"

static int failures = 0, checks = 0;
static const char *current = "";
#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)
#define IT(name) current = name

static int parse(const char *body, ss_command_t *out)
{
    return ss_parse_reply(body, strlen(body), out, SS_REPLY_MAX_COMMANDS);
}

static void test_reply_shapes(void)
{
    ss_command_t c[SS_REPLY_MAX_COMMANDS];

    IT("a stock-style reply, an empty body or rubbish gives no commands");
    EXPECT(parse("{\"ok\":true,\"commands\":[]}", c) == 0);
    EXPECT(parse("{\"ok\":true}", c) == 0);
    EXPECT(parse("OK", c) == 0);
    EXPECT(parse("", c) == 0);
    EXPECT(parse("{\"commands\":{\"id\":\"a\"}}", c) == 0);
    EXPECT(ss_parse_reply(NULL, 10, c, 8) == 0);

    IT("reads the portal's capture and set_check_time examples (DESIGN.md)");
    EXPECT(parse("{ \"ok\": true, \"commands\": [ { \"id\": \"6f1c\", \"type\": \"capture\", \"count\": 2 },"
                 " { \"id\": \"a93d\", \"type\": \"set_check_time\", \"time\": \"06:00\" } ] }", c) == 2);
    EXPECT(strcmp(c[0].id, "6f1c") == 0 && c[0].type == SS_CMD_CAPTURE && c[0].valid && c[0].u.capture_count == 2);
    EXPECT(strcmp(c[1].id, "a93d") == 0 && c[1].type == SS_CMD_SET_CHECK_TIME && c[1].valid && c[1].u.check_minute == 360);

    IT("skips a command it could not acknowledge (no id, empty id, id too long, not a string)");
    char longid[200];
    memset(longid, 'x', 64);
    longid[64] = '\0';
    char body[400];
    snprintf(body, sizeof(body), "{\"commands\":[{\"type\":\"reboot\"},{\"id\":\"\",\"type\":\"reboot\"},{\"id\":\"%s\",\"type\":\"reboot\"},{\"id\":5,\"type\":\"reboot\"},\"x\",{\"id\":\"ok1\",\"type\":\"reboot\"}]}", longid);
    EXPECT(parse(body, c) == 1 && strcmp(c[0].id, "ok1") == 0 && c[0].type == SS_CMD_REBOOT && c[0].valid);
    memset(longid, 'y', 63);
    longid[63] = '\0';
    snprintf(body, sizeof(body), "{\"commands\":[{\"id\":\"%s\",\"type\":\"reboot\"}]}", longid);
    EXPECT(parse(body, c) == 1 && strlen(c[0].id) == 63);

    IT("reads no more than the limit in one reply");
    EXPECT(ss_parse_reply("{\"commands\":[{\"id\":\"1\",\"type\":\"reboot\"},{\"id\":\"2\",\"type\":\"reboot\"},{\"id\":\"3\",\"type\":\"reboot\"}]}",
                          120, c, 2) == 2);
}

static void test_limits(void)
{
    ss_command_t c[SS_REPLY_MAX_COMMANDS];
    IT("capture: count 1 to 3, whole numbers only (CAPTURE_MAX)");
    EXPECT(parse("{\"commands\":[{\"id\":\"a\",\"type\":\"capture\",\"count\":1},{\"id\":\"b\",\"type\":\"capture\",\"count\":3},"
                 "{\"id\":\"c\",\"type\":\"capture\",\"count\":0},{\"id\":\"d\",\"type\":\"capture\",\"count\":4},"
                 "{\"id\":\"e\",\"type\":\"capture\",\"count\":1.5},{\"id\":\"f\",\"type\":\"capture\",\"count\":\"2\"},"
                 "{\"id\":\"g\",\"type\":\"capture\"}]}", c) == 7);
    EXPECT(c[0].valid && c[0].u.capture_count == 1);
    EXPECT(c[1].valid && c[1].u.capture_count == 3);
    for (int i = 2; i < 7; i++) EXPECT(!c[i].valid && strcmp(c[i].reason, "count must be 1 to 3") == 0);

    IT("set_check_time: HH:MM from 00:00 to 23:59");
    EXPECT(parse("{\"commands\":[{\"id\":\"a\",\"type\":\"set_check_time\",\"time\":\"00:00\"},{\"id\":\"b\",\"type\":\"set_check_time\",\"time\":\" 23:59 \"},"
                 "{\"id\":\"c\",\"type\":\"set_check_time\",\"time\":\"24:00\"},{\"id\":\"d\",\"type\":\"set_check_time\",\"time\":\"6:00\"},"
                 "{\"id\":\"e\",\"type\":\"set_check_time\",\"time\":\"06:60\"},{\"id\":\"f\",\"type\":\"set_check_time\",\"time\":600}]}", c) == 6);
    EXPECT(c[0].valid && c[0].u.check_minute == 0);
    EXPECT(c[1].valid && c[1].u.check_minute == 1439);
    for (int i = 2; i < 6; i++) EXPECT(!c[i].valid && strcmp(c[i].reason, "time must be HH:MM") == 0);

    IT("set_confidence: 0.30 to 0.90 after rounding to whole percent (CONFIDENCE_MIN, CONFIDENCE_MAX)");
    EXPECT(parse("{\"commands\":[{\"id\":\"a\",\"type\":\"set_confidence\",\"confidence\":0.3},{\"id\":\"b\",\"type\":\"set_confidence\",\"confidence\":0.9},"
                 "{\"id\":\"c\",\"type\":\"set_confidence\",\"confidence\":0.555},{\"id\":\"d\",\"type\":\"set_confidence\",\"confidence\":0.29},"
                 "{\"id\":\"e\",\"type\":\"set_confidence\",\"confidence\":0.91},{\"id\":\"f\",\"type\":\"set_confidence\",\"confidence\":\"0.5\"},"
                 "{\"id\":\"g\",\"type\":\"set_confidence\",\"confidence\":0.295},{\"id\":\"h\",\"type\":\"set_confidence\",\"confidence\":60}]}", c) == 8);
    EXPECT(c[0].valid && c[0].u.confidence_pct == 30);
    EXPECT(c[1].valid && c[1].u.confidence_pct == 90);
    EXPECT(c[2].valid && c[2].u.confidence_pct == 56);
    EXPECT(!c[3].valid && !c[4].valid && !c[5].valid && !c[7].valid);
    EXPECT(c[6].valid && c[6].u.confidence_pct == 30);   /* 0.295 rounds to 0.30, as Math.round does */

    IT("upload_original is refused for now, unknown types are refused, nothing else is acted on");
    EXPECT(parse("{\"commands\":[{\"id\":\"a\",\"type\":\"upload_original\",\"image_id\":\"x\"},{\"id\":\"b\",\"type\":\"erase_everything\"},{\"id\":\"c\"}]}", c) == 3);
    EXPECT(c[0].type == SS_CMD_UPLOAD_ORIGINAL && !c[0].valid && strcmp(c[0].reason, "not supported yet") == 0);
    EXPECT(c[1].type == SS_CMD_UNKNOWN && !c[1].valid && strcmp(c[1].reason, "unknown command") == 0);
    EXPECT(c[2].type == SS_CMD_UNKNOWN && !c[2].valid);
    IT("format_sd is known from us-v4.3.1-16 (it was the example of an unknown type before)");
    EXPECT(parse("{\"commands\":[{\"id\":\"f\",\"type\":\"format_sd\"}]}", c) == 1 && c[0].valid && c[0].type == SS_CMD_FORMAT_SD);
}

static int count(const cJSON *root, const char *name)
{
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(root, name);
    return a ? cJSON_GetArraySize(a) : -1;
}

static void test_ledger(void)
{
    ss_ledger_t l;
    ss_sent_t sent;
    ss_outcome_t o;
    ss_ledger_init(&l);

    IT("nothing to report adds nothing to the upload");
    cJSON *root = cJSON_CreateObject();
    ss_ledger_add_to_upload(&l, root, &sent);
    EXPECT(count(root, "ack_command_ids") == -1 && count(root, "failed_command_ids") == -1 && sent.count == 0);
    cJSON_Delete(root);

    IT("reports done and failed commands in the next upload, in the portal's shapes");
    ss_ledger_record(&l, "a", true, NULL);
    ss_ledger_record(&l, "b", false, "not supported yet");
    root = cJSON_CreateObject();
    ss_ledger_add_to_upload(&l, root, &sent);
    EXPECT(count(root, "ack_command_ids") == 1 && count(root, "failed_command_ids") == 1 && sent.count == 2);
    const cJSON *f = cJSON_GetArrayItem(cJSON_GetObjectItem(root, "failed_command_ids"), 0);
    EXPECT(strcmp(cJSON_GetObjectItem(f, "id")->valuestring, "b") == 0 && strcmp(cJSON_GetObjectItem(f, "reason")->valuestring, "not supported yet") == 0);
    EXPECT(strcmp(cJSON_GetArrayItem(cJSON_GetObjectItem(root, "ack_command_ids"), 0)->valuestring, "a") == 0);
    cJSON_Delete(root);

    IT("keeps reporting until an upload carrying the outcome is answered 2xx");
    EXPECT(l.pending_count == 2);
    ss_ledger_record(&l, "c", true, NULL);           /* arrives while the upload is in flight */
    ss_ledger_confirm(&l, &sent);
    EXPECT(l.pending_count == 1 && strcmp(l.pending[0].id, "c") == 0);

    IT("acts on each id once: a resent command is found as done and reported again, not redone");
    EXPECT(ss_ledger_done(&l, "a", &o) && o.ok);
    EXPECT(ss_ledger_done(&l, "b", &o) && !o.ok && strcmp(o.reason, "not supported yet") == 0);
    EXPECT(!ss_ledger_done(&l, "zzz", NULL));
    ss_ledger_report_again(&l, &o);
    EXPECT(l.pending_count == 2);
    ss_ledger_report_again(&l, &o);                  /* not twice */
    EXPECT(l.pending_count == 2);

    IT("remembers the last 32 ids, oldest forgotten first");
    ss_ledger_init(&l);
    char id[16];
    for (int i = 0; i < 40; i++) { snprintf(id, sizeof(id), "id%d", i); ss_ledger_record(&l, id, true, NULL); }
    EXPECT(!ss_ledger_done(&l, "id7", NULL) && ss_ledger_done(&l, "id8", NULL) && ss_ledger_done(&l, "id39", NULL));
    EXPECT(l.pending_count == SS_PENDING_MAX && strcmp(l.pending[0].id, "id24") == 0);

    IT("survives a save and load (a reboot or a sleep)");
    cJSON *saved = ss_ledger_to_json(&l);
    char *text = cJSON_PrintUnformatted(saved);
    cJSON_Delete(saved);
    ss_ledger_t back;
    cJSON *parsed = cJSON_Parse(text);
    ss_ledger_from_json(&back, parsed);
    cJSON_Delete(parsed);
    cJSON_free(text);
    EXPECT(back.done_count == 32 && back.pending_count == SS_PENDING_MAX);
    EXPECT(!ss_ledger_done(&back, "id7", NULL) && ss_ledger_done(&back, "id8", NULL) && ss_ledger_done(&back, "id39", NULL));
    /* the ring keeps forgetting the oldest after a load */
    ss_ledger_record(&back, "new", true, NULL);
    EXPECT(!ss_ledger_done(&back, "id8", NULL) && ss_ledger_done(&back, "id9", NULL) && ss_ledger_done(&back, "new", NULL));

    IT("a damaged saved file loads as empty rather than failing");
    ss_ledger_from_json(&back, NULL);
    EXPECT(back.done_count == 0 && back.pending_count == 0);
    parsed = cJSON_Parse("{\"done\":[{\"id\":7},{\"ok\":true},{\"id\":\"fine\",\"ok\":true}],\"pending\":\"x\"}");
    ss_ledger_from_json(&back, parsed);
    cJSON_Delete(parsed);
    EXPECT(back.done_count == 1 && ss_ledger_done(&back, "fine", NULL) && back.pending_count == 0);
}

/* a set_schedule the way the portal sends it: Monday to Friday 8:00am to 5:00pm, re-arm 8:00pm,
 * Sydney, with the October 2026 change to daylight saving in the rules */
static const char *SCHEDULE =
    "{\"commands\":[{\"id\":\"s1\",\"type\":\"set_schedule\",\"hours_enabled\":true,"
    "\"days\":["
    "{\"day\":0,\"open\":true,\"opens\":\"08:00\",\"closes\":\"17:00\",\"rearm_at\":\"20:00\"},"
    "{\"day\":1,\"open\":true,\"opens\":\"08:00\",\"closes\":\"17:00\",\"rearm_at\":\"20:00\"},"
    "{\"day\":2,\"open\":true,\"opens\":\"08:00\",\"closes\":\"17:00\",\"rearm_at\":\"20:00\"},"
    "{\"day\":3,\"open\":true,\"opens\":\"08:00\",\"closes\":\"17:00\",\"rearm_at\":\"20:00\"},"
    "{\"day\":4,\"open\":true,\"opens\":\"08:00\",\"closes\":\"17:00\",\"rearm_at\":\"20:00\"},"
    "{\"day\":5,\"open\":false,\"opens\":\"08:00\",\"closes\":\"17:00\",\"rearm_at\":\"17:00\"},"
    "{\"day\":6,\"open\":false,\"opens\":\"08:00\",\"closes\":\"17:00\",\"rearm_at\":null}],"
    "\"pressed\":{\"armed\":false,\"at\":1791363600},"
    "\"tz\":{\"zone\":\"Australia/Sydney\",\"offsets\":[{\"from\":1775318400,\"offset_min\":600},{\"from\":1791043200,\"offset_min\":660}],"
    "\"valid_until\":1806768000}}]}";

static int64_t at(int y, int mo, int d, int h, int mi, int off_min)
{
    return ss_days_from_civil(y, mo, d) * SS_DAY_MS + ((int64_t)h * 60 + mi - off_min) * SS_MIN_MS;
}

static void test_schedule(void)
{
    ss_command_t c[SS_REPLY_MAX_COMMANDS];
    IT("reads a full set_schedule and the camera then arms and disarms by it");
    EXPECT(parse(SCHEDULE, c) == 1 && c[0].type == SS_CMD_SET_SCHEDULE && c[0].valid);
    const ss_schedule_t *s = &c[0].u.schedule.schedule;
    EXPECT(!c[0].u.schedule.clear && s->hours_enabled && s->tz.count == 2 && c[0].u.schedule.valid_until_ms == 1806768000000LL);
    EXPECT(s->days[0].present && s->days[0].is_open && s->days[0].opens == 480 && s->days[0].closes == 1020 && s->days[0].rearm == 1200);
    EXPECT(s->days[5].present && !s->days[5].is_open && s->days[5].rearm == 1020 && s->days[6].rearm == -1);
    EXPECT(s->has_press && !s->press_armed && s->press_at_ms == 1791363600000LL);
    /* the press: Disarm on Wed 7 Oct 2026 at 8:00pm AEDT, exactly at the re-arm time (the clocks
     * went forward on Sun 4 Oct, so this also checks the second offset rule is used) */
    EXPECT(ss_is_armed_at(s, at(2026, 10, 7, 21, 0, 660)) == false);         /* the press wins over the re-arm */
    EXPECT(ss_is_armed_at(s, at(2026, 10, 8, 7, 59, 660)) == false);         /* still the press overnight */
    EXPECT(ss_is_armed_at(s, at(2026, 10, 8, 17, 0, 660)) == true);          /* the hours arm it at 5pm */
    EXPECT(ss_is_armed_at(s, at(2026, 10, 9, 10, 40, 660)) == false);        /* Friday, open */
    EXPECT(ss_is_armed_at(s, at(2026, 10, 12, 12, 0, 660)) == false);        /* Monday, open */
    EXPECT(ss_is_armed_at(s, at(2026, 10, 12, 21, 0, 660)) == true);         /* Monday night */

    IT("clear forgets the schedule");
    EXPECT(parse("{\"commands\":[{\"id\":\"c\",\"type\":\"set_schedule\",\"clear\":true}]}", c) == 1 && c[0].valid && c[0].u.schedule.clear);

    IT("refuses a schedule it cannot read, saying why");
    struct { const char *json; const char *why; } bad[] = {
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_schedule\",\"days\":[],\"tz\":{\"offsets\":[{\"from\":1775318400,\"offset_min\":600}],\"valid_until\":1806768000}}]}", "hours_enabled must be true or false" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_schedule\",\"hours_enabled\":true,\"days\":[{\"day\":7,\"open\":true}],\"tz\":{\"offsets\":[{\"from\":1775318400,\"offset_min\":600}],\"valid_until\":1806768000}}]}", "each day needs a day number 0 (Monday) to 6" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_schedule\",\"hours_enabled\":true,\"days\":[{\"day\":1,\"open\":true},{\"day\":1,\"open\":false}],\"tz\":{\"offsets\":[{\"from\":1775318400,\"offset_min\":600}],\"valid_until\":1806768000}}]}", "a day is listed twice" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_schedule\",\"hours_enabled\":true,\"days\":[],\"tz\":{\"offsets\":[],\"valid_until\":1806768000}}]}", "tz.offsets must hold 1 to 32 rules" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_schedule\",\"hours_enabled\":true,\"days\":[],\"tz\":{\"offsets\":[{\"from\":1775318400,\"offset_min\":900}],\"valid_until\":1806768000}}]}", "each tz rule needs from (seconds) and offset_min (-720 to 840)" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_schedule\",\"hours_enabled\":true,\"days\":[],\"tz\":{\"offsets\":[{\"from\":1791043200,\"offset_min\":660},{\"from\":1775318400,\"offset_min\":600}],\"valid_until\":1806768000}}]}", "tz rules must be in time order" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_schedule\",\"hours_enabled\":true,\"days\":[],\"tz\":{\"offsets\":[{\"from\":1775318400,\"offset_min\":600}]}}]}", "tz.valid_until must be seconds since 1970" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_schedule\",\"hours_enabled\":true,\"days\":[],\"pressed\":{\"armed\":true},\"tz\":{\"offsets\":[{\"from\":1775318400,\"offset_min\":600}],\"valid_until\":1806768000}}]}", "pressed needs armed and at (seconds since 1970)" },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        int n = parse(bad[i].json, c);
        EXPECT(n == 1 && !c[0].valid && strcmp(c[0].reason, bad[i].why) == 0);
        if (n == 1 && strcmp(c[0].reason, bad[i].why) != 0) printf("        got \"%s\"\n", c[0].reason);
    }

    IT("a day with unreadable times is kept and read as closed (as the portal's rule does)");
    EXPECT(parse("{\"commands\":[{\"id\":\"u\",\"type\":\"set_schedule\",\"hours_enabled\":true,\"days\":[{\"day\":0,\"open\":true,\"opens\":\"8am\",\"closes\":\"17:00\"}],"
                 "\"tz\":{\"offsets\":[{\"from\":1775318400,\"offset_min\":600}],\"valid_until\":1806768000}}]}", c) == 1 && c[0].valid);
    EXPECT(c[0].u.schedule.schedule.days[0].opens == -1);
    EXPECT(ss_is_armed_at(&c[0].u.schedule.schedule, at(2026, 11, 30, 12, 0, 660)) == true);
}

static void test_detect(void)
{
    ss_command_t c[SS_REPLY_MAX_COMMANDS];
    IT("set_detect: enabled is required, the rest default to 1 s, 3 photos, 1 s apart, 30 s quiet");
    EXPECT(parse("{\"commands\":[{\"id\":\"d\",\"type\":\"set_detect\",\"enabled\":true}]}", c) == 1 && c[0].valid);
    EXPECT(c[0].u.detect.enabled && !c[0].u.detect.record_while_disarmed && c[0].u.detect.interval_ms == 1000 &&
           c[0].u.detect.burst == 3 && c[0].u.detect.burst_gap_ms == 1000 && c[0].u.detect.cooldown_s == 30);
    EXPECT(parse("{\"commands\":[{\"id\":\"d\",\"type\":\"set_detect\",\"enabled\":false,\"record_while_disarmed\":true,\"interval_ms\":2000,\"burst\":1,\"burst_gap_ms\":500,\"cooldown_s\":600}]}", c) == 1 && c[0].valid);
    EXPECT(!c[0].u.detect.enabled && c[0].u.detect.record_while_disarmed && c[0].u.detect.interval_ms == 2000 &&
           c[0].u.detect.burst == 1 && c[0].u.detect.burst_gap_ms == 500 && c[0].u.detect.cooldown_s == 600);

    IT("set_detect: refuses values outside the safe limits");
    const char *bad[] = {
        "{\"commands\":[{\"id\":\"d\",\"type\":\"set_detect\"}]}",
        "{\"commands\":[{\"id\":\"d\",\"type\":\"set_detect\",\"enabled\":true,\"interval_ms\":100}]}",
        "{\"commands\":[{\"id\":\"d\",\"type\":\"set_detect\",\"enabled\":true,\"burst\":6}]}",
        "{\"commands\":[{\"id\":\"d\",\"type\":\"set_detect\",\"enabled\":true,\"burst_gap_ms\":100}]}",
        "{\"commands\":[{\"id\":\"d\",\"type\":\"set_detect\",\"enabled\":true,\"cooldown_s\":1}]}",
        "{\"commands\":[{\"id\":\"d\",\"type\":\"set_detect\",\"enabled\":\"yes\"}]}",
        "{\"commands\":[{\"id\":\"d\",\"type\":\"set_detect\",\"enabled\":true,\"record_while_disarmed\":1}]}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) EXPECT(parse(bad[i], c) == 1 && !c[0].valid && c[0].reason[0]);

    IT("only person and the vehicle labels count as a detection");
    const char *yes[] = { "person", "car", "truck", "bus", "motorcycle", "bicycle" };
    const char *no[] = { "dog", "cat", "bird", "train", "boat", "airplane", "Person", "", "unknown" };
    for (size_t i = 0; i < 6; i++) EXPECT(ss_is_target_label(yes[i]));
    for (size_t i = 0; i < sizeof(no) / sizeof(no[0]); i++) EXPECT(!ss_is_target_label(no[i]));
    EXPECT(!ss_is_target_label(NULL));
}

static void test_checkin_live(void)
{
    ss_command_t c[SS_REPLY_MAX_COMMANDS];
    IT("report_health needs no fields");
    EXPECT(parse("{\"commands\":[{\"id\":\"h\",\"type\":\"report_health\"}]}", c) == 1 && c[0].valid && c[0].type == SS_CMD_REPORT_HEALTH);

    IT("set_checkin_interval: turns check-ins on, defaults 10 s on mains and 30 minutes on battery");
    EXPECT(parse("{\"commands\":[{\"id\":\"i\",\"type\":\"set_checkin_interval\"}]}", c) == 1 && c[0].valid);
    EXPECT(c[0].u.checkin.enabled && c[0].u.checkin.mains_s == 10 && c[0].u.checkin.battery_s == 1800);
    EXPECT(parse("{\"commands\":[{\"id\":\"i\",\"type\":\"set_checkin_interval\",\"mains_s\":60,\"battery_s\":3600}]}", c) == 1 && c[0].valid);
    EXPECT(c[0].u.checkin.enabled && c[0].u.checkin.mains_s == 60 && c[0].u.checkin.battery_s == 3600);
    EXPECT(parse("{\"commands\":[{\"id\":\"i\",\"type\":\"set_checkin_interval\",\"enabled\":false}]}", c) == 1 && c[0].valid && !c[0].u.checkin.enabled);

    IT("set_checkin_interval: refuses values outside 5 s to 1 hour (mains) and 5 minutes to a day (battery)");
    EXPECT(parse("{\"commands\":[{\"id\":\"i\",\"type\":\"set_checkin_interval\",\"mains_s\":4}]}", c) == 1 && !c[0].valid && strcmp(c[0].reason, "mains_s must be 5 to 3600") == 0);
    EXPECT(parse("{\"commands\":[{\"id\":\"i\",\"type\":\"set_checkin_interval\",\"mains_s\":3601}]}", c) == 1 && !c[0].valid);
    EXPECT(parse("{\"commands\":[{\"id\":\"i\",\"type\":\"set_checkin_interval\",\"battery_s\":299}]}", c) == 1 && !c[0].valid && strcmp(c[0].reason, "battery_s must be 300 to 86400") == 0);
    EXPECT(parse("{\"commands\":[{\"id\":\"i\",\"type\":\"set_checkin_interval\",\"mains_s\":10.5}]}", c) == 1 && !c[0].valid);

    IT("live_snapshots: every 2 s for 60 s by default, 1 to 10 s apart, up to 120 s, 0 stops it");
    EXPECT(parse("{\"commands\":[{\"id\":\"l\",\"type\":\"live_snapshots\"}]}", c) == 1 && c[0].valid && c[0].u.live.interval_s == 2 && c[0].u.live.duration_s == 60);
    EXPECT(parse("{\"commands\":[{\"id\":\"l\",\"type\":\"live_snapshots\",\"interval_s\":1,\"duration_s\":120}]}", c) == 1 && c[0].valid && c[0].u.live.interval_s == 1 && c[0].u.live.duration_s == 120);
    EXPECT(parse("{\"commands\":[{\"id\":\"l\",\"type\":\"live_snapshots\",\"duration_s\":0}]}", c) == 1 && c[0].valid && c[0].u.live.duration_s == 0);
    EXPECT(parse("{\"commands\":[{\"id\":\"l\",\"type\":\"live_snapshots\",\"interval_s\":0}]}", c) == 1 && !c[0].valid && strcmp(c[0].reason, "interval_s must be 1 to 10") == 0);
    EXPECT(parse("{\"commands\":[{\"id\":\"l\",\"type\":\"live_snapshots\",\"interval_s\":11}]}", c) == 1 && !c[0].valid);
    EXPECT(parse("{\"commands\":[{\"id\":\"l\",\"type\":\"live_snapshots\",\"duration_s\":121}]}", c) == 1 && !c[0].valid && strcmp(c[0].reason, "duration_s must be 0 to 120") == 0);
}

int main(void)
{
    printf("== Reply commands and acks (patch 2), schedule (patch 5), detect mode (patch 6) ==\n");
    test_reply_shapes();
    test_limits();
    test_ledger();
    test_schedule();
    test_detect();
    test_checkin_live();
    if (failures) printf("%d of %d command checks FAILED\n", failures, checks);
    else printf("All %d command checks passed\n", checks);
    return failures ? 1 : 0;
}
