/*
 * SiteSentry fork: host-side tests for Recording mode, the pure parts (ss_recmode.c,
 * ss_recmp4.c, ss_recindex.c, set_record_mode and upload_recording in ss_proto.c). Not part of
 * the firmware. The files on a real FileX disk are tested by recfs_test.c.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ss_recmode.h"
#include "ss_recmp4.h"
#include "ss_recindex.h"
#include "ss_proto.h"

static int failures = 0, checks = 0;
static const char *current = "";
#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)
#define IT(name) current = name

static cJSON *J(const char *s) { return cJSON_Parse(s); }

/* ---------- 1. the commands ---------- */

static void test_commands(void)
{
    printf("== set_record_mode and upload_recording ==\n");
    ss_recmode_cfg_t c;
    char why[64];
    cJSON *j;

    IT("set_record_mode defaults");
    j = J("{\"mode\":\"recording\"}");
    EXPECT(ss_parse_record_mode(j, &c, why, sizeof(why)) && c.mode == SS_RECMODE_RECORDING && c.pre_s == 2 && c.post_s == 5 && c.max_s == 300);
    cJSON_Delete(j);
    IT("set_record_mode every field");
    j = J("{\"mode\":\"clips\",\"pre_s\":0,\"post_s\":30,\"max_s\":600}");
    EXPECT(ss_parse_record_mode(j, &c, why, sizeof(why)) && c.mode == SS_RECMODE_CLIPS && c.pre_s == 0 && c.post_s == 30 && c.max_s == 600);
    cJSON_Delete(j);
    j = J("{\"mode\":\"off\",\"pre_s\":3,\"post_s\":2,\"max_s\":30}");
    EXPECT(ss_parse_record_mode(j, &c, why, sizeof(why)) && c.mode == SS_RECMODE_OFF && c.pre_s == 3 && c.post_s == 2 && c.max_s == 30);
    cJSON_Delete(j);
    IT("set_record_mode refusals");
    static const struct { const char *json, *why; } bad[] = {
        { "{}", "mode must be off, clips or recording" },
        { "{\"mode\":\"Recording\"}", "mode must be off, clips or recording" },
        { "{\"mode\":1}", "mode must be off, clips or recording" },
        { "{\"mode\":\"recording\",\"pre_s\":4}", "pre_s must be 0 to 3" },
        { "{\"mode\":\"recording\",\"pre_s\":1.5}", "pre_s must be 0 to 3" },
        { "{\"mode\":\"recording\",\"post_s\":1}", "post_s must be 2 to 30" },
        { "{\"mode\":\"recording\",\"post_s\":31}", "post_s must be 2 to 30" },
        { "{\"mode\":\"recording\",\"max_s\":29}", "max_s must be 30 to 600" },
        { "{\"mode\":\"recording\",\"max_s\":601}", "max_s must be 30 to 600" },
        { "{\"mode\":\"recording\",\"max_s\":\"300\"}", "max_s must be 30 to 600" },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        j = J(bad[i].json);
        why[0] = 0;
        EXPECT(!ss_parse_record_mode(j, &c, why, sizeof(why)) && strcmp(why, bad[i].why) == 0);
        cJSON_Delete(j);
    }
    IT("names");
    EXPECT(strcmp(ss_recmode_name(SS_RECMODE_OFF), "off") == 0 && strcmp(ss_recmode_name(SS_RECMODE_CLIPS), "clips") == 0 &&
           strcmp(ss_recmode_name(SS_RECMODE_RECORDING), "recording") == 0);

    IT("refusals: power, Full speed, the card");
    EXPECT(ss_recmode_refusal(SS_RECMODE_OFF, SS_POWER_BATTERY, false, SS_SD_MISSING, false) == NULL);
    EXPECT(ss_recmode_refusal(SS_RECMODE_RECORDING, SS_POWER_MAINS, true, SS_SD_OK, true) == NULL);
    EXPECT(ss_recmode_refusal(SS_RECMODE_RECORDING, SS_POWER_SOLAR, true, SS_SD_FULL_CYCLING, true) == NULL);
    EXPECT(strcmp(ss_recmode_refusal(SS_RECMODE_RECORDING, SS_POWER_BATTERY, true, SS_SD_OK, true), SS_REC_WHY_BATTERY) == 0);
    EXPECT(strcmp(ss_recmode_refusal(SS_RECMODE_RECORDING, SS_POWER_UNKNOWN, true, SS_SD_OK, true), SS_REC_WHY_BATTERY) == 0);
    EXPECT(strcmp(ss_recmode_refusal(SS_RECMODE_RECORDING, SS_POWER_MAINS, false, SS_SD_OK, true), SS_REC_WHY_LOW_POWER) == 0);
    EXPECT(strcmp(ss_recmode_refusal(SS_RECMODE_RECORDING, SS_POWER_MAINS, true, SS_SD_MISSING, false), "no SD card") == 0);
    EXPECT(strcmp(ss_recmode_refusal(SS_RECMODE_RECORDING, SS_POWER_MAINS, true, SS_SD_UNKNOWN, false), "no SD card") == 0);
    EXPECT(ss_recmode_refusal(SS_RECMODE_RECORDING, SS_POWER_MAINS, true, SS_SD_UNKNOWN, true) == NULL);
    EXPECT(strncmp(ss_recmode_refusal(SS_RECMODE_RECORDING, SS_POWER_MAINS, true, SS_SD_READ_ONLY, true), "no SD card", 10) == 0);
    EXPECT(strncmp(ss_recmode_refusal(SS_RECMODE_RECORDING, SS_POWER_MAINS, true, SS_SD_ERROR, true), "no SD card", 10) == 0);
    EXPECT(strcmp(ss_recmode_refusal(SS_RECMODE_CLIPS, SS_POWER_BATTERY, true, SS_SD_MISSING, false), SS_REC_WHY_CLIPS_BATTERY) == 0);
    EXPECT(ss_recmode_refusal(SS_RECMODE_CLIPS, SS_POWER_MAINS, false, SS_SD_MISSING, false) == NULL);
    IT("every refusal fits the ack's 63 characters");
    EXPECT(strlen(SS_REC_WHY_BATTERY) <= 63 && strlen(SS_REC_WHY_CLIPS_BATTERY) <= 63 && strlen(SS_REC_WHY_LOW_POWER) <= 63 &&
           strlen(SS_REC_WHY_NO_CARD) <= 63 && strlen(SS_REC_WHY_CARD_BAD) <= 63);

    IT("the commands in a reply");
    const char *reply = "{\"ok\":true,\"commands\":["
        "{\"id\":\"c1\",\"type\":\"set_record_mode\",\"mode\":\"recording\",\"post_s\":10},"
        "{\"id\":\"c2\",\"type\":\"set_record_mode\",\"mode\":\"tape\"},"
        "{\"id\":\"c3\",\"type\":\"upload_recording\",\"recording_id\":\"20261202T031522Z_a3f10007\","
        "\"url\":\"https://x.supabase.co/storage/v1/object/upload/sign/media/r.mp4?token=abc\","
        "\"headers\":{\"x-upsert\":\"true\"},\"expires_at\":1796000000,\"max_bytes\":167772160},"
        "{\"id\":\"c4\",\"type\":\"upload_recording\",\"recording_id\":\"r\",\"url\":\"http://x/y\"},"
        "{\"id\":\"c5\",\"type\":\"upload_recording\",\"url\":\"https://x/y\"}]}";
    ss_command_t cmds[8];
    int n = ss_parse_reply(reply, strlen(reply), cmds, 8);
    EXPECT(n == 5);
    EXPECT(cmds[0].type == SS_CMD_SET_RECORD_MODE && cmds[0].valid && cmds[0].u.record_mode.mode == SS_RECMODE_RECORDING &&
           cmds[0].u.record_mode.post_s == 10);
    EXPECT(cmds[1].type == SS_CMD_SET_RECORD_MODE && !cmds[1].valid && strcmp(cmds[1].reason, "mode must be off, clips or recording") == 0);
    EXPECT(cmds[2].type == SS_CMD_UPLOAD_RECORDING && cmds[2].valid && strcmp(cmds[2].u.upload_recording.recording_id, "20261202T031522Z_a3f10007") == 0);
    EXPECT(cmds[3].type == SS_CMD_UPLOAD_RECORDING && !cmds[3].valid && strcmp(cmds[3].reason, "url must be https://") == 0);
    EXPECT(cmds[4].type == SS_CMD_UPLOAD_RECORDING && !cmds[4].valid && strcmp(cmds[4].reason, "recording_id must be a recording's id") == 0);
    IT("a command stays small: the URL is read again from the reply");
    EXPECT(sizeof(ss_command_t) < 1100);

    IT("upload_recording read in full");
    ss_recup_cmd_t *u = (ss_recup_cmd_t *)calloc(1, sizeof(*u));
    j = J("{\"recording_id\":\"20261202T031522Z_a3f10007\",\"url\":\"https://x.supabase.co/a?token=1\","
          "\"headers\":{\"x-upsert\":\"true\",\"cache-control\":\"max-age=3600\"},\"expires_at\":1796000000,\"max_bytes\":1000}");
    EXPECT(ss_parse_upload_recording(j, u, why, sizeof(why)) && u->header_count == 2 && strcmp(u->headers[1].name, "cache-control") == 0 &&
           u->expires_at == 1796000000 && u->max_bytes == 1000 && strcmp(u->url, "https://x.supabase.co/a?token=1") == 0);
    cJSON_Delete(j);
    static const struct { const char *json, *why; } ubad[] = {
        { "{\"recording_id\":\"a\",\"url\":\"https://x/y\",\"headers\":{\"Content-Type\":\"x\"}}", "a header the camera cannot send" },
        { "{\"recording_id\":\"a\",\"url\":\"https://x/y\",\"headers\":{\"a\":\"1\",\"b\":\"1\",\"c\":\"1\",\"d\":\"1\",\"e\":\"1\"}}", "at most 4 headers" },
        { "{\"recording_id\":\"a\",\"url\":\"https://x/y\",\"headers\":[]}", "headers must be an object" },
        { "{\"recording_id\":\"a\",\"url\":\"https://x/y\",\"expires_at\":\"soon\"}", "expires_at must be seconds since 1970" },
        { "{\"recording_id\":\"a\",\"url\":\"https://x/y\",\"max_bytes\":0}", "max_bytes must be a size in bytes" },
        { "{\"recording_id\":\"a b\",\"url\":\"https://x/y\"}", "recording_id must be a recording's id" },
        { "{\"recording_id\":\"a\",\"url\":\"https://\"}", "url must be https://" },
        { "{\"recording_id\":\"a\",\"url\":\"https://x/y\",\"replace\":1}", "replace must be true or false" },
        { "{\"recording_id\":\"a\",\"url\":\"https://x/y\",\"replace\":\"yes\"}", "replace must be true or false" },
    };
    for (size_t i = 0; i < sizeof(ubad) / sizeof(ubad[0]); i++) {
        j = J(ubad[i].json);
        why[0] = 0;
        EXPECT(!ss_parse_upload_recording(j, u, why, sizeof(why)) && strcmp(why, ubad[i].why) == 0);
        cJSON_Delete(j);
    }
    IT("replace: optional, true or false");
    j = J("{\"recording_id\":\"a\",\"url\":\"https://x/y\",\"replace\":true}");
    EXPECT(ss_parse_upload_recording(j, u, why, sizeof(why)) && u->replace);
    cJSON_Delete(j);
    j = J("{\"recording_id\":\"a\",\"url\":\"https://x/y\",\"replace\":false}");
    EXPECT(ss_parse_upload_recording(j, u, why, sizeof(why)) && !u->replace);
    cJSON_Delete(j);
    j = J("{\"recording_id\":\"a\",\"url\":\"https://x/y\",\"replace\":null}");
    EXPECT(ss_parse_upload_recording(j, u, why, sizeof(why)) && !u->replace);
    cJSON_Delete(j);
    j = J("{\"recording_id\":\"a\",\"url\":\"https://x/y\"}");
    EXPECT(ss_parse_upload_recording(j, u, why, sizeof(why)) && !u->replace);
    cJSON_Delete(j);
    free(u);
}

/* ---------- the upload queue: replace (us-v4.3.1-21) ---------- */

static bool ended_has(const ss_recup_ended_t *e, int n, const char *cmd)
{
    for (int i = 0; i < n; i++) for (int k = 0; k < e[i].n; k++) if (strcmp(e[i].cmd[k], cmd) == 0) return true;
    return false;
}

static void test_upload_queue(void)
{
    printf("== upload_recording queue: replace, aliases, order ==\n");
    ss_recup_q_t q;
    ss_recup_ended_t ended[SS_RECUP_SLOTS], one;
    int slot, n;
    bool ready[SS_RECUP_SLOTS] = { true, true, true, true };

    IT("without replace: queued in arrival order, as before");
    ss_recup_q_init(&q);
    EXPECT(ss_recup_admit(&q, "d1", "R1", false, &slot, ended, 4, &n) == SS_RECUP_NEW && slot == 0 && n == 0);
    EXPECT(ss_recup_admit(&q, "d2", "R2", false, &slot, ended, 4, &n) == SS_RECUP_NEW && slot == 1);
    EXPECT(ss_recup_admit(&q, "d1", "R1", false, &slot, ended, 4, &n) == SS_RECUP_DUPLICATE);
    ss_recup_end(&q, 0, &one);   /* d1 sent */
    EXPECT(one.n == 1 && strcmp(one.cmd[0], "d1") == 0 && strcmp(one.rec_id, "R1") == 0 && one.slot == 0);
    EXPECT(ss_recup_admit(&q, "d3", "R3", false, &slot, ended, 4, &n) == SS_RECUP_NEW && slot == 0);
    EXPECT(ss_recup_pick(&q, ready) == 1);   /* d2 came first, though d3 has the lower slot */
    EXPECT(ss_recup_admit(&q, "d4", "R4", false, &slot, ended, 4, &n) == SS_RECUP_NEW);
    EXPECT(ss_recup_admit(&q, "d5", "R5", false, &slot, ended, 4, &n) == SS_RECUP_NEW);
    EXPECT(ss_recup_admit(&q, "d6", "R6", false, &slot, ended, 4, &n) == SS_RECUP_FULL);

    IT("replace goes before waiting downloads");
    ss_recup_q_init(&q);
    ss_recup_admit(&q, "d1", "R1", false, &slot, ended, 4, &n);
    ss_recup_admit(&q, "d2", "R2", false, &slot, ended, 4, &n);
    EXPECT(ss_recup_admit(&q, "p1", "R9", true, &slot, ended, 4, &n) == SS_RECUP_NEW && slot == 2 && n == 0);
    EXPECT(ss_recup_pick(&q, ready) == 2);
    bool not_ready[SS_RECUP_SLOTS] = { true, true, false, true };
    EXPECT(ss_recup_pick(&q, not_ready) == 0);   /* waiting out a retry: the others go meanwhile */

    IT("a download in flight is never cut");
    ss_recup_q_init(&q);
    ss_recup_admit(&q, "d1", "R1", false, &slot, ended, 4, &n);
    q.s[0].in_flight = true;
    EXPECT(ss_recup_admit(&q, "p1", "R2", true, &slot, ended, 4, &n) == SS_RECUP_NEW && n == 0 && !q.s[0].cancel);
    EXPECT(ss_recup_pick(&q, ready) == slot);

    IT("a newer replace ends the waiting one at once and cuts the one in flight");
    ss_recup_q_init(&q);
    ss_recup_admit(&q, "p1", "R1", true, &slot, ended, 4, &n);
    q.s[slot].in_flight = true;
    int p1 = slot;
    ss_recup_admit(&q, "d1", "R7", false, &slot, ended, 4, &n);
    EXPECT(ss_recup_admit(&q, "p2", "R2", true, &slot, ended, 4, &n) == SS_RECUP_NEW && n == 0);
    EXPECT(q.s[p1].cancel && q.s[p1].used);   /* still there: the sender reports it when it stops */
    int p2 = slot;
    EXPECT(ss_recup_pick(&q, ready) == p2);
    EXPECT(ss_recup_admit(&q, "p3", "R3", true, &slot, ended, 4, &n) == SS_RECUP_NEW && n == 1);
    EXPECT(ended_has(ended, n, "p2") && ended[0].slot == p2 && strcmp(ended[0].rec_id, "R2") == 0);
    EXPECT(slot == p2 && strcmp(q.s[p2].cmd_id, "p3") == 0);   /* p3 takes the slot p2 left */
    EXPECT(ss_recup_pick(&q, ready) == slot);   /* p3, not the cut p1 nor the download */
    ss_recup_end(&q, p1, &one);                  /* the sender stopped p1 */
    EXPECT(one.n == 1 && strcmp(one.cmd[0], "p1") == 0);
    EXPECT(q.s[1].used && strcmp(q.s[1].cmd_id, "d1") == 0);   /* the download is untouched */

    IT("the same recording asked for again: joined, not restarted, same result");
    ss_recup_q_init(&q);
    ss_recup_admit(&q, "p1", "R1", true, &slot, ended, 4, &n);
    q.s[slot].in_flight = true;
    p1 = slot;
    EXPECT(ss_recup_admit(&q, "p2", "R1", true, &slot, ended, 4, &n) == SS_RECUP_ALIAS && slot == p1 && n == 0 && !q.s[p1].cancel);
    EXPECT(ss_recup_admit(&q, "p2", "R1", true, &slot, ended, 4, &n) == SS_RECUP_DUPLICATE);
    EXPECT(ss_recup_admit(&q, "p3", "R1", true, &slot, ended, 4, &n) == SS_RECUP_ALIAS);
    EXPECT(ss_recup_admit(&q, "p4", "R1", true, &slot, ended, 4, &n) == SS_RECUP_ALIAS);
    EXPECT(ss_recup_admit(&q, "p5", "R1", true, &slot, ended, 4, &n) == SS_RECUP_ALIAS && n == 1 && ended[0].slot == -1 &&
           ended[0].n == 1 && strcmp(ended[0].cmd[0], "p2") == 0);   /* the oldest alias is told */
    ss_recup_end(&q, p1, &one);
    EXPECT(one.n == 4 && strcmp(one.cmd[0], "p1") == 0 && strcmp(one.cmd[1], "p3") == 0 && strcmp(one.cmd[3], "p5") == 0);
    for (int i = 0; i < SS_RECUP_SLOTS; i++) EXPECT(!q.s[i].used);

    IT("the same recording without replace queues as before");
    ss_recup_q_init(&q);
    ss_recup_admit(&q, "p1", "R1", true, &slot, ended, 4, &n);
    EXPECT(ss_recup_admit(&q, "d1", "R1", false, &slot, ended, 4, &n) == SS_RECUP_NEW && slot == 1);
    EXPECT(ss_recup_admit(&q, "p1", "R1", false, &slot, ended, 4, &n) == SS_RECUP_DUPLICATE);

    IT("a replace for the recording being cut starts it again");
    ss_recup_q_init(&q);
    ss_recup_admit(&q, "p1", "R1", true, &slot, ended, 4, &n);
    q.s[0].in_flight = true;
    ss_recup_admit(&q, "p2", "R2", true, &slot, ended, 4, &n);
    EXPECT(q.s[0].cancel);
    EXPECT(ss_recup_admit(&q, "p3", "R1", true, &slot, ended, 4, &n) == SS_RECUP_NEW && slot == 1 && n == 1 && ended_has(ended, n, "p2"));

    IT("a replace with the queue full of downloads still ends earlier replaces first");
    ss_recup_q_init(&q);
    ss_recup_admit(&q, "p1", "R1", true, &slot, ended, 4, &n);
    ss_recup_admit(&q, "d1", "R2", false, &slot, ended, 4, &n);
    ss_recup_admit(&q, "d2", "R3", false, &slot, ended, 4, &n);
    ss_recup_admit(&q, "d3", "R4", false, &slot, ended, 4, &n);
    EXPECT(ss_recup_admit(&q, "p2", "R5", true, &slot, ended, 4, &n) == SS_RECUP_NEW && slot == 0 && n == 1);
    EXPECT(ss_recup_admit(&q, "p3", "R6", true, &slot, ended, 4, &n) == SS_RECUP_NEW && slot == 0 && n == 1 && ended_has(ended, n, "p2"));
    EXPECT(ss_recup_admit(&q, "d4", "R7", false, &slot, ended, 4, &n) == SS_RECUP_FULL);

    IT("nonsense");
    EXPECT(ss_recup_admit(NULL, "a", "b", true, &slot, ended, 4, &n) == SS_RECUP_FULL);
    EXPECT(ss_recup_pick(NULL, ready) == -1 && ss_recup_pick(&q, NULL) == -1);
}

static void test_mode_switch(void)
{
    printf("== Mode switching: clips, recording, off ==\n");
    ss_recmode_t m = SS_RECMODE_OFF;
    bool clips = false;
    IT("recording turns clips off");
    clips = true; m = SS_RECMODE_CLIPS;
    ss_recmode_switch(&m, &clips, SS_RECMODE_RECORDING);
    EXPECT(m == SS_RECMODE_RECORDING && !clips);
    IT("clips turns recording off");
    ss_recmode_switch(&m, &clips, SS_RECMODE_CLIPS);
    EXPECT(m == SS_RECMODE_CLIPS && clips);
    IT("off turns both off");
    ss_recmode_switch(&m, &clips, SS_RECMODE_OFF);
    EXPECT(m == SS_RECMODE_OFF && !clips);
    IT("set_clips on means clips mode; off leaves recording alone");
    m = SS_RECMODE_RECORDING;
    ss_recmode_on_set_clips(&m, false);
    EXPECT(m == SS_RECMODE_RECORDING);
    ss_recmode_on_set_clips(&m, true);
    EXPECT(m == SS_RECMODE_CLIPS);
    ss_recmode_on_set_clips(&m, false);
    EXPECT(m == SS_RECMODE_OFF);
    IT("at start-up: the saved mode, or clips from before 9013");
    EXPECT(ss_recmode_initial(true, SS_RECMODE_RECORDING, true) == SS_RECMODE_RECORDING);
    EXPECT(ss_recmode_initial(false, SS_RECMODE_OFF, true) == SS_RECMODE_CLIPS);
    EXPECT(ss_recmode_initial(false, SS_RECMODE_OFF, false) == SS_RECMODE_OFF);

    IT("wanted and the state reported");
    ss_rec_inputs_t in = { SS_RECMODE_RECORDING, true, false, true, SS_POWER_MAINS, false, false, 1, false, SS_SD_OK, false };
    EXPECT(ss_rec_wanted(&in) && strcmp(ss_rec_state(&in), "waiting") == 0);
    in.recording = true;
    EXPECT(strcmp(ss_rec_state(&in), "recording") == 0);
    in.recording = false;
    in.sd = SS_SD_FULL_CYCLING;
    EXPECT(ss_rec_wanted(&in));
    in.sd = SS_SD_MISSING;
    EXPECT(!ss_rec_wanted(&in) && strcmp(ss_rec_state(&in), "no_card") == 0);
    in.sd = SS_SD_READ_ONLY;
    EXPECT(!ss_rec_wanted(&in) && strcmp(ss_rec_state(&in), "card_error") == 0);
    in.sd = SS_SD_UNKNOWN;
    EXPECT(!ss_rec_wanted(&in) && strcmp(ss_rec_state(&in), "checking_card") == 0);
    in.sd = SS_SD_OK;
    in.armed = 0;
    EXPECT(!ss_rec_wanted(&in) && strcmp(ss_rec_state(&in), "disarmed") == 0);
    in.record_while_disarmed = true;
    EXPECT(ss_rec_wanted(&in));
    in.armed = -1; in.record_while_disarmed = false;
    EXPECT(ss_rec_wanted(&in));   /* no schedule: counted as armed, as detect mode */
    in.power = SS_POWER_BATTERY;
    EXPECT(!ss_rec_wanted(&in) && strcmp(ss_rec_state(&in), "paused_on_battery") == 0);
    in.power = SS_POWER_SOLAR; in.low_battery = true;
    EXPECT(!ss_rec_wanted(&in) && strcmp(ss_rec_state(&in), "paused_low_battery") == 0);
    in.low_battery = false; in.stays_awake = false;
    EXPECT(!ss_rec_wanted(&in) && strcmp(ss_rec_state(&in), "paused_low_power") == 0);
    in.stays_awake = true; in.detect_on = false;
    EXPECT(!ss_rec_wanted(&in) && strcmp(ss_rec_state(&in), "detect_off") == 0);
    in.detect_on = true; in.safe_mode = true;
    EXPECT(!ss_rec_wanted(&in) && strcmp(ss_rec_state(&in), "safe_mode") == 0);
    in.safe_mode = false; in.live = true;
    EXPECT(!ss_rec_wanted(&in) && strcmp(ss_rec_state(&in), "paused_live") == 0);
    in.live = false; in.mode = SS_RECMODE_CLIPS;
    EXPECT(!ss_rec_wanted(&in) && strcmp(ss_rec_state(&in), "off") == 0);
    IT("SD status names and reasons");
    EXPECT(strcmp(ss_sd_status_name(SS_SD_OK), "ok") == 0 && strcmp(ss_sd_status_name(SS_SD_MISSING), "missing") == 0 &&
           strcmp(ss_sd_status_name(SS_SD_ERROR), "error") == 0 && strcmp(ss_sd_status_name(SS_SD_READ_ONLY), "read_only") == 0 &&
           strcmp(ss_sd_status_name(SS_SD_FULL_CYCLING), "full_cycling") == 0);
    EXPECT(ss_sd_status_reason(SS_SD_OK, false) == NULL && ss_sd_status_reason(SS_SD_MISSING, false) != NULL &&
           strstr(ss_sd_status_reason(SS_SD_ERROR, true), "did not make") != NULL);
}

/* ---------- 2. the recorder ---------- */

static const uint8_t SPS[] = { 0x67, 0x42, 0xc0, 0x33, 0xda, 0x01, 0x40, 0x16, 0xe8 };
static const uint8_t SPS2[] = { 0x67, 0x42, 0xc0, 0x33, 0xda, 0x01, 0x40, 0x16, 0xe9 };
static const uint8_t PPS[] = { 0x68, 0xce, 0x3c, 0x80 };

static uint32_t fake_frame(uint8_t *out, bool key, uint32_t payload, uint8_t fill, const uint8_t *sps)
{
    uint32_t n = 0;
    static const uint8_t sc[4] = { 0, 0, 0, 1 };
    if (key) {
        memcpy(out + n, sc, 4); n += 4; memcpy(out + n, sps ? sps : SPS, sizeof(SPS)); n += sizeof(SPS);
        memcpy(out + n, sc, 4); n += 4; memcpy(out + n, PPS, sizeof(PPS)); n += sizeof(PPS);
    }
    memcpy(out + n, sc, 4); n += 4;
    out[n++] = key ? 0x65 : 0x41;
    for (uint32_t i = 0; i < payload; i++) out[n++] = (uint8_t)(fill | 0x80);
    return n;
}

#define ARENA (256 * 1024)
#define TAB 512
static uint8_t arena[ARENA];
static ss_recq_entry_t tab[TAB];

/* 10 frames a second here (100 ms apart), a key frame every 10 (1 s) */
static uint32_t g_frame = 0;
static void push(ss_recq_t *q, uint32_t count, uint32_t payload)
{
    uint8_t f[8192];
    for (uint32_t i = 0; i < count; i++, g_frame++) {
        bool key = g_frame % 10 == 0;
        uint32_t n = fake_frame(f, key, payload, (uint8_t)g_frame, NULL);
        ss_recq_push(q, f, n, g_frame * 100u, key);
    }
}

/* the writer: takes every decided frame, notes which file each went to */
typedef struct { uint16_t file; uint32_t first_ts, last_ts, frames; bool closed; ss_recq_end_t why; uint8_t classes, peak; } wfile_t;
static wfile_t wf[64];
static int wf_count = 0;
static uint32_t discarded = 0;

static void drain(ss_recq_t *q)
{
    uint16_t n = q->decided;
    for (uint16_t k = 0; k < n; k++) {
        const ss_recq_entry_t *e = ss_recq_peek(q, k);
        if (e->file == SS_RECQ_DISCARD) { discarded++; continue; }
        wfile_t *w = (wf_count > 0 && wf[wf_count - 1].file == e->file) ? &wf[wf_count - 1] : NULL;
        if (!w) {
            w = &wf[wf_count++];
            memset(w, 0, sizeof(*w));
            w->file = e->file;
            w->first_ts = e->ts_ms;
        }
        w->last_ts = e->ts_ms;
        w->frames++;
    }
    ss_recq_release(q, n);
    for (int i = 0; i < wf_count; i++) {
        const ss_recq_file_t *f = ss_recq_file(q, wf[i].file);
        if (f && f->closed && ss_recq_file_drained(q, wf[i].file)) { wf[i].closed = true; wf[i].why = f->why; }
        if (f) { wf[i].classes = f->classes; wf[i].peak = f->peak_pct; }
    }
}

static void reset_writer(void) { wf_count = 0; discarded = 0; memset(wf, 0, sizeof(wf)); }

static void test_recorder(void)
{
    printf("== The recorder: pre-roll, start, extend, stop, cap, roll, drops ==\n");
    ss_recq_t q;

    IT("off keeps nothing");
    ss_recq_init(&q, arena, ARENA, tab, TAB);
    ss_recq_config(&q, 2000, 5000, 300000, 0);
    g_frame = 0;
    push(&q, 30, 100);
    EXPECT(q.count == 0);

    IT("standby keeps the last pre_s from a key frame");
    ss_recq_set_wanted(&q, true);
    g_frame = 5;
    push(&q, 5, 100);                 /* frames 5..9, no key frame yet */
    EXPECT(q.count == 0);
    push(&q, 60, 100);                /* 10..69: t 1000 .. 6900 */
    EXPECT(q.state == SS_RECQ_STANDBY && q.decided == 0);
    EXPECT(q.tab[q.first].key && q.tab[q.first].ts_ms == 4000);   /* latest key at or before 4900 */
    EXPECT(q.count == 30);

    IT("a detection starts from the key frame at least pre_s before it");
    reset_writer();
    ss_recq_detect(&q, 6950, SS_REC_CLASS_PERSON, 81);
    EXPECT(q.state == SS_RECQ_RECORDING && q.decided == q.count);
    drain(&q);
    EXPECT(wf_count == 1 && wf[0].first_ts == 4000 && wf[0].classes == SS_REC_CLASS_PERSON && wf[0].peak == 81);
    EXPECT(discarded == 0);

    IT("it extends while detections continue and stops post_s after the last");
    for (int s = 0; s < 6; s++) {                         /* detections every second for 6 s */
        push(&q, 10, 100);
        ss_recq_detect(&q, g_frame * 100u, SS_REC_CLASS_VEHICLE, 60);
        drain(&q);
    }
    uint32_t last_det = (g_frame) * 100u;
    EXPECT(q.state == SS_RECQ_RECORDING && !wf[0].closed);
    push(&q, 49, 100);                                    /* 4.9 s more: still recording */
    drain(&q);
    EXPECT(q.state == SS_RECQ_RECORDING && !wf[0].closed);
    push(&q, 2, 100);                                     /* passes last + 5 s */
    drain(&q);
    EXPECT(q.state == SS_RECQ_STANDBY && wf[0].closed && wf[0].why == SS_RECQ_END_QUIET);
    EXPECT(wf[0].last_ts < last_det + 5000 && wf[0].last_ts >= last_det + 4900);
    EXPECT(wf[0].classes == (SS_REC_CLASS_PERSON | SS_REC_CLASS_VEHICLE) && wf[0].peak == 81);
    EXPECT(wf_count == 1);

    IT("after it ends the pre-roll starts again at the next key frame");
    push(&q, 25, 100);
    EXPECT(q.decided == 0 && q.count > 0 && q.tab[q.first].key);

    IT("the cap: a long recording rolls into a new file at a key frame, no gap");
    ss_recq_init(&q, arena, ARENA, tab, TAB);
    ss_recq_config(&q, 2000, 5000, 30000, 0);
    ss_recq_set_wanted(&q, true);
    reset_writer();
    g_frame = 0;
    push(&q, 30, 50);
    ss_recq_detect(&q, g_frame * 100u, SS_REC_CLASS_PERSON, 70);
    for (int s = 0; s < 75; s++) {                        /* someone in view for 75 s */
        push(&q, 10, 50);
        ss_recq_detect(&q, g_frame * 100u, SS_REC_CLASS_PERSON, 70);
        drain(&q);
    }
    push(&q, 80, 50);
    drain(&q);
    EXPECT(wf_count == 3);
    EXPECT(wf[0].closed && wf[0].why == SS_RECQ_END_MAX && wf[1].closed && wf[1].why == SS_RECQ_END_MAX);
    EXPECT(wf[2].closed && wf[2].why == SS_RECQ_END_QUIET);
    for (int i = 0; i < 2; i++) {
        uint32_t len = wf[i].last_ts - wf[i].first_ts + 100;
        EXPECT(len <= 30000 && len >= 29000);              /* at most max_s, a whole number of GOPs */
        EXPECT(wf[i + 1].first_ts == wf[i].last_ts + 100);  /* the next file starts at the next frame */
        EXPECT(wf[i + 1].first_ts % 1000 == 0);             /* on a key frame */
    }
    EXPECT(wf[1].classes == SS_REC_CLASS_PERSON && wf[1].peak == 70);   /* carried into the new file */

    IT("the size limit rolls before it is passed");
    ss_recq_init(&q, arena, ARENA, tab, TAB);
    ss_recq_config(&q, 2000, 5000, 300000, 20000);
    ss_recq_set_wanted(&q, true);
    reset_writer();
    g_frame = 0;
    push(&q, 20, 1000);
    for (int s = 0; s < 10; s++) {
        ss_recq_detect(&q, g_frame * 100u, SS_REC_CLASS_PERSON, 70);
        push(&q, 10, 1000);
        drain(&q);
    }
    EXPECT(wf_count >= 4);
    bool under = true;
    for (int i = 0; i < wf_count; i++) {
        const ss_recq_file_t *f = ss_recq_file(&q, wf[i].file);
        if (f && f->bytes > 20000) under = false;
        if (i < wf_count - 1 && !(wf[i].closed && wf[i].why == SS_RECQ_END_BYTES)) under = false;
    }
    EXPECT(under);

    IT("new encoder settings (set_video) roll the file at the key frame");
    ss_recq_init(&q, arena, ARENA, tab, TAB);
    ss_recq_config(&q, 2000, 5000, 300000, 0);
    ss_recq_set_wanted(&q, true);
    reset_writer();
    g_frame = 0;
    push(&q, 20, 100);
    ss_recq_detect(&q, g_frame * 100u, SS_REC_CLASS_PERSON, 70);
    push(&q, 5, 100);
    {
        uint8_t f[512];
        uint32_t n = fake_frame(f, true, 100, 1, SPS2);
        ss_recq_push(&q, f, n, g_frame * 100u, true);
        g_frame++;
    }
    push(&q, 4, 100);
    drain(&q);
    EXPECT(wf_count == 2 && wf[0].closed && wf[0].why == SS_RECQ_END_PARAMS && wf[1].first_ts == 2500);

    IT("no pre-roll (pre_s 0 or a stream just started): from the next key frame");
    ss_recq_init(&q, arena, ARENA, tab, TAB);
    ss_recq_config(&q, 0, 5000, 300000, 0);
    ss_recq_set_wanted(&q, true);
    reset_writer();
    g_frame = 3;
    ss_recq_detect(&q, 300, SS_REC_CLASS_PERSON, 50);
    push(&q, 7, 100);                                     /* 3..9: no key frame */
    drain(&q);
    EXPECT(wf_count == 0 && q.state == SS_RECQ_RECORDING);
    push(&q, 5, 100);
    drain(&q);
    EXPECT(wf_count == 1 && wf[0].first_ts == 1000 && wf[0].classes == SS_REC_CLASS_PERSON);

    IT("the writer falls behind: frames dropped to the next key frame, counted, file goes on");
    ss_recq_init(&q, arena, 20000, tab, TAB);
    ss_recq_config(&q, 2000, 5000, 300000, 0);
    ss_recq_set_wanted(&q, true);
    reset_writer();
    g_frame = 0;
    push(&q, 10, 100);
    ss_recq_detect(&q, 1000, SS_REC_CLASS_PERSON, 50);
    for (int s = 0; s < 30; s++) {                        /* 30 s with no writer: the arena fills */
        push(&q, 10, 100);
        ss_recq_detect(&q, g_frame * 100u, SS_REC_CLASS_PERSON, 50);
    }
    EXPECT(q.dropped > 0);
    drain(&q);
    uint32_t dropped_then = q.dropped;
    ss_recq_detect(&q, g_frame * 100u, SS_REC_CLASS_PERSON, 50);
    push(&q, 15, 100);
    drain(&q);
    EXPECT(q.dropped == dropped_then);                    /* room again: nothing more dropped */
    {
        /* after a drop the next frame written is a key frame */
        bool key_after_gap = true;
        ss_recq_init(&q, arena, 20000, tab, TAB);
        ss_recq_config(&q, 2000, 5000, 300000, 0);
        ss_recq_set_wanted(&q, true);
        g_frame = 0;
        push(&q, 10, 100);
        ss_recq_detect(&q, 1000, SS_REC_CLASS_PERSON, 50);
        uint32_t prev_ts = 0;
        bool first = true;
        for (int s = 0; s < 200; s++) {
            push(&q, 1, 100);
            if (s % 7 == 0) {                              /* a slow writer, every 0.7 s */
                for (uint16_t k = 0; k < q.decided; k++) {
                    const ss_recq_entry_t *e = ss_recq_peek(&q, k);
                    if (e->file == SS_RECQ_DISCARD) continue;
                    if (!first && e->ts_ms != prev_ts + 100 && !e->key) key_after_gap = false;
                    prev_ts = e->ts_ms;
                    first = false;
                }
                ss_recq_release(&q, q.decided);
            }
            if (s % 10 == 0) ss_recq_detect(&q, g_frame * 100u, SS_REC_CLASS_PERSON, 50);
        }
        EXPECT(key_after_gap);
    }

    IT("not wanted any more: the recording ends, the decided frames stay for the writer");
    ss_recq_init(&q, arena, ARENA, tab, TAB);
    ss_recq_config(&q, 2000, 5000, 300000, 0);
    ss_recq_set_wanted(&q, true);
    reset_writer();
    g_frame = 0;
    push(&q, 30, 100);
    ss_recq_detect(&q, 2900, SS_REC_CLASS_PERSON, 50);
    push(&q, 10, 100);
    uint16_t held = q.decided;
    ss_recq_set_wanted(&q, false);
    EXPECT(q.state == SS_RECQ_OFF && q.decided == held && q.count == held);
    push(&q, 10, 100);
    EXPECT(q.count == held);
    drain(&q);
    EXPECT(wf_count == 1 && wf[0].closed && wf[0].why == SS_RECQ_END_STOPPED && q.count == 0);

    IT("the stream stops: the clock ends the recording");
    ss_recq_init(&q, arena, ARENA, tab, TAB);
    ss_recq_config(&q, 2000, 5000, 300000, 0);
    ss_recq_set_wanted(&q, true);
    reset_writer();
    g_frame = 0;
    push(&q, 30, 100);
    ss_recq_detect(&q, 2900, SS_REC_CLASS_PERSON, 50);
    ss_recq_tick(&q, 2900 + 5000);
    EXPECT(q.state == SS_RECQ_RECORDING);
    ss_recq_tick(&q, 2900 + 6000);
    drain(&q);
    EXPECT(q.state == SS_RECQ_STANDBY && wf_count == 1 && wf[0].closed);

    IT("a writer slower than one recording: the next one's pre-roll waits behind it");
    ss_recq_init(&q, arena, ARENA, tab, TAB);
    ss_recq_config(&q, 2000, 2000, 300000, 0);
    ss_recq_set_wanted(&q, true);
    reset_writer();
    g_frame = 0;
    push(&q, 30, 100);
    ss_recq_detect(&q, 2950, SS_REC_CLASS_PERSON, 50);
    push(&q, 25, 100);                                    /* ends at 4950 + ... */
    EXPECT(q.state == SS_RECQ_STANDBY);
    push(&q, 40, 100);                                    /* pre-roll grows behind the unwritten file */
    ss_recq_detect(&q, g_frame * 100u, SS_REC_CLASS_VEHICLE, 90);
    push(&q, 30, 100);
    drain(&q);
    EXPECT(wf_count == 2 && wf[0].closed && wf[1].closed);
    EXPECT(wf[1].first_ts % 1000 == 0 && wf[1].first_ts <= (g_frame - 30) * 100u - 2000 + 100 &&
           wf[1].first_ts >= (g_frame - 30) * 100u - 3000);
    EXPECT(discarded > 0 && wf[1].classes == SS_REC_CLASS_VEHICLE);

    IT("classes of the stock labels");
    EXPECT(ss_rec_class_of("person") == SS_REC_CLASS_PERSON && ss_rec_class_of("car") == SS_REC_CLASS_VEHICLE &&
           ss_rec_class_of("truck") == SS_REC_CLASS_VEHICLE && ss_rec_class_of("bus") == SS_REC_CLASS_VEHICLE &&
           ss_rec_class_of("motorcycle") == SS_REC_CLASS_VEHICLE && ss_rec_class_of("bicycle") == SS_REC_CLASS_VEHICLE &&
           ss_rec_class_of("dog") == 0 && ss_rec_class_of(NULL) == 0);
}

static void test_checkin_rules(void)
{
    printf("== Check-ins: a recording closed, the power source changed (decision 229) ==\n");
    ss_soon_t s;
    memset(&s, 0, sizeof(s));
    IT("a request goes at once the first time");
    EXPECT(!ss_soon_due(&s, 1000, 10000));
    ss_soon_request(&s);
    EXPECT(ss_soon_due(&s, 1000, 10000) && !ss_soon_due(&s, 1001, 10000));
    IT("within the gap it waits, then goes once");
    ss_soon_request(&s);
    ss_soon_request(&s);
    EXPECT(!ss_soon_due(&s, 5000, 10000));
    EXPECT(ss_soon_due(&s, 11000, 10000) && !ss_soon_due(&s, 30000, 10000));

    ss_powerwatch_t w;
    ss_powerwatch_init(&w);
    IT("the first reading only sets the starting point; unknown is ignored");
    EXPECT(!ss_powerwatch_step(&w, SS_POWER_UNKNOWN));
    EXPECT(!ss_powerwatch_step(&w, SS_POWER_MAINS));
    EXPECT(!ss_powerwatch_step(&w, SS_POWER_MAINS));
    IT("mains cut: battery twice in a row is a change, once");
    EXPECT(!ss_powerwatch_step(&w, SS_POWER_BATTERY));
    EXPECT(ss_powerwatch_step(&w, SS_POWER_BATTERY));
    EXPECT(!ss_powerwatch_step(&w, SS_POWER_BATTERY));
    IT("a single odd reading is not a change");
    EXPECT(!ss_powerwatch_step(&w, SS_POWER_MAINS));
    EXPECT(!ss_powerwatch_step(&w, SS_POWER_BATTERY));
    EXPECT(!ss_powerwatch_step(&w, SS_POWER_UNKNOWN));
    IT("mains back");
    EXPECT(!ss_powerwatch_step(&w, SS_POWER_MAINS));
    EXPECT(ss_powerwatch_step(&w, SS_POWER_MAINS));
    IT("a flapping supply is limited to one check-in per 30 s");
    ss_soon_t p;
    memset(&p, 0, sizeof(p));
    int sent = 0;
    ss_power_t seq[] = { SS_POWER_BATTERY, SS_POWER_BATTERY, SS_POWER_MAINS, SS_POWER_MAINS };
    for (uint64_t t = 0; t < 60000; t += 2000) {
        if (ss_powerwatch_step(&w, seq[(t / 2000) % 4])) ss_soon_request(&p);
        if (ss_soon_due(&p, t, SS_POWER_CHECKIN_GAP_MS)) sent++;
    }
    EXPECT(sent == 2);
}

/* ---------- 3. the MP4 and the side file ---------- */

static int mem_put(void *ctx, const void *p, size_t n)
{
    uint8_t **w = (uint8_t **)ctx;
    memcpy(*w, p, n);
    *w += n;
    return 0;
}

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static void test_mp4(void)
{
    printf("== The recording's MP4 and side file ==\n");
    static uint32_t samp[2000], ts[2000];
    ss_rectrack_t t;
    ss_rectrack_init(&t, samp, ts, 2000);
    uint8_t f[512];
    uint32_t n = fake_frame(f, true, 100, 1, NULL);
    IT("parameter sets from a key frame");
    EXPECT(ss_rectrack_set_params(&t, f, n) && t.sps_len == sizeof(SPS) && t.pps_len == sizeof(PPS));
    t.width = 1280; t.height = 720; t.created_unix = 1796000000;
    IT("the moov needs samples");
    EXPECT(ss_recmp4_moov_size(&t) == 0);
    for (uint32_t i = 0; i < 900; i++) EXPECT(ss_rectrack_add(&t, 1000 + i % 7, i * 33u + (i % 3), i % 30 == 0));
    EXPECT(ss_rectrack_duration_ms(&t) > 29000 && ss_rectrack_duration_ms(&t) < 30100);
    IT("moov sizes and offsets: the card and the upload differ only in the chunk offsets");
    uint32_t ms = ss_recmp4_moov_size(&t);
    static uint8_t a[200000], b[200000];
    uint8_t *pa = a, *pb = b;
    EXPECT(ms > 900 * 4 && ss_recmp4_write_moov(&t, 40, mem_put, &pa) == SS_MP4_OK && (uint32_t)(pa - a) == ms);
    EXPECT(ss_recmp4_write_faststart_head(&t, mem_put, &pb) == SS_MP4_OK && (uint32_t)(pb - b) == 32 + ms + 8);
    EXPECT(ss_recmp4_faststart_head_size(&t) == 32 + ms + 8 && ss_recmp4_faststart_size(&t) == 32 + ms + 8 + t.payload);
    EXPECT(memcmp(b + 4, "ftyp", 4) == 0 && memcmp(b + 36, "moov", 4) == 0 && memcmp(b + 32 + ms + 4, "mdat", 4) == 0 &&
           be32(b + 32 + ms) == 8 + t.payload);
    uint32_t diff = 0;
    for (uint32_t i = 0; i < ms; i++) if (a[i] != b[32 + i]) diff++;
    EXPECT(diff > 0 && diff <= 30 * 4);                  /* only stco entries (30 chunks) */
    IT("one chunk per key frame interval");
    {
        uint8_t *stco = NULL;
        for (uint32_t i = 0; i + 8 < ms; i++) if (memcmp(a + i, "stco", 4) == 0) { stco = a + i; break; }
        EXPECT(stco && be32(stco + 8) == 30 && be32(stco + 12) == 40);
    }
    IT("fit drops the samples not wholly on the card");
    ss_rectrack_t t2 = t;
    static uint32_t s2[2000], ts2[2000];
    memcpy(s2, samp, sizeof(samp)); memcpy(ts2, ts, sizeof(ts));
    t2.sample = s2; t2.ts = ts2;
    uint64_t want = (samp[0] & 0x7fffffff) + (samp[1] & 0x7fffffff) + 10;
    EXPECT(ss_rectrack_fit(&t2, want) == 898 && t2.count == 2 && t2.payload == want - 10);

    IT("the side file: header and records round trip");
    uint8_t hdr[512];
    ss_recidx_header(&t, 0xa3f1, 7, hdr);
    ss_rectrack_t r;
    static uint32_t rs[2000], rt[2000];
    ss_rectrack_init(&r, rs, rt, 2000);
    uint16_t tag = 0, seq = 0;
    EXPECT(ss_recidx_read_header(hdr, &r, &tag, &seq) && tag == 0xa3f1 && seq == 7 && r.width == 1280 && r.height == 720 &&
           r.created_unix == 1796000000 && r.sps_len == t.sps_len && memcmp(r.sps, t.sps, t.sps_len) == 0);
    static uint8_t recs[2000 * 8 + 16];
    uint32_t k = 0;
    for (uint32_t i = 0; i < t.count; i++) {
        if (i == 400) { ss_recidx_detection_record(recs + k, SS_REC_CLASS_VEHICLE, 77); k += 8; }
        ss_recidx_sample_record(recs + k, t.sample[i] & 0x7fffffff, t.ts[i], (t.sample[i] >> 31) != 0);
        k += 8;
    }
    EXPECT(ss_recidx_read_records(&r, recs, k) && r.count == t.count && r.payload == t.payload &&
           r.classes == SS_REC_CLASS_VEHICLE && r.peak_pct == 77);
    EXPECT(ss_recmp4_moov_size(&r) == ms);
    IT("a damaged header is refused");
    hdr[100] ^= 1;
    EXPECT(!ss_recidx_read_header(hdr, &r, &tag, &seq));
    IT("a damaged record stops the reading there");
    ss_recidx_header(&t, 0xa3f1, 7, hdr);
    ss_recidx_read_header(hdr, &r, NULL, NULL);
    ss_rec_put32(recs + 8 * 500 + 4, 5);                  /* time goes backwards */
    EXPECT(!ss_recidx_read_records(&r, recs, k) && r.count < 500 && r.count > 400);
    IT("the first record must be a key frame at time 0");
    ss_recidx_read_header(hdr, &r, NULL, NULL);
    EXPECT(!ss_recidx_read_records(&r, recs + 8, 8));

    IT("Annex B to MP4 samples: SPS and PPS left out, 4 byte lengths");
    uint8_t out[600], *po = out;
    int64_t sz = ss_recmp4_emit_avcc(f, n, mem_put, &po);
    EXPECT(sz == 4 + 101 && out[4] == 0x65 && be32(out) == 101);
}

/* ---------- 4. the index ---------- */

static void *grow(void *old, size_t bytes) { return realloc(old, bytes); }

static void test_index(void)
{
    printf("== The index: ids, journal records, recordings_new and recordings_gone ==\n");
    char id[32];
    ss_reckey_t k = { 1796181322u, 0xa3f1, 7 }, back;
    IT("an id from the start time and the counter, and back");
    ss_reckey_id(&k, id, sizeof(id));
    EXPECT(strcmp(id, "20261302T031522Z_a3f10007") != 0);
    char iso[24];
    ss_rec_iso(k.start, iso, sizeof(iso));
    EXPECT(strlen(id) == 25 && id[8] == 'T' && id[16] == '_');
    EXPECT(ss_reckey_parse(id, &back) && ss_reckey_eq(&k, &back));
    EXPECT(memcmp(id, iso, 4) == 0 && memcmp(id + 4, iso + 5, 2) == 0 && memcmp(id + 6, iso + 8, 2) == 0);
    {
        ss_reckey_t k2 = { 1764645322u, 0x00ff, 9999 };   /* 2025-12-02T03:15:22Z */
        ss_reckey_id(&k2, id, sizeof(id));
        EXPECT(strcmp(id, "20251202T031522Z_00ff9999") == 0);
        ss_rec_iso(k2.start, iso, sizeof(iso));
        EXPECT(strcmp(iso, "2025-12-02T03:15:22Z") == 0);
        ss_reckey_t k3 = { 951782400u, 1, 2 };            /* 2000-02-29 */
        ss_reckey_id(&k3, id, sizeof(id));
        EXPECT(strcmp(id, "20000229T000000Z_00010002") == 0 && ss_reckey_parse(id, &back) && ss_reckey_eq(&k3, &back));
    }
    IT("no clock: zeros, start 0");
    ss_reckey_t k0 = { 0, 0xbeef, 12 };
    ss_reckey_id(&k0, id, sizeof(id));
    EXPECT(strcmp(id, "00000000T000000Z_beef0012") == 0 && ss_reckey_parse(id, &back) && back.start == 0 && back.tag == 0xbeef);
    IT("ids that are not ids");
    EXPECT(!ss_reckey_parse("20261231T235960Z_a3f10007", &back));
    EXPECT(!ss_reckey_parse("20260231T000000Z_a3f10007", &back));
    EXPECT(!ss_reckey_parse("20261202T031522Z_A3F10007", &back));
    EXPECT(!ss_reckey_parse("20261202T031522Z_a3f1007", &back));
    EXPECT(!ss_reckey_parse("../../etc/passwd_00000000", &back));
    EXPECT(!ss_reckey_parse(NULL, &back));
    IT("paths by UTC day");
    char dir[64], mp4[64], idx[64];
    ss_reckey_t kp = { 1764645322u, 0x00ff, 9999 };
    ss_reckey_paths(&kp, dir, mp4, idx, 64);
    EXPECT(strcmp(dir, "/rec/20251202") == 0 && strcmp(mp4, "/rec/20251202/20251202T031522Z_00ff9999.mp4") == 0 &&
           strcmp(idx, "/rec/20251202/20251202T031522Z_00ff9999.idx") == 0);

    ss_recindex_t ix;
    ss_recindex_init(&ix, NULL, 0, grow);
    ix.card_id = 0x1234;
    IT("open, close, the span");
    for (uint16_t i = 0; i < 60; i++) {
        ss_reckey_t kk = { 1796000000u + i * 60u, 0xa3f1, i };
        int32_t at = ss_recindex_open(&ix, &kk);
        EXPECT(at == (int32_t)i);
        uint8_t rec[64];
        ss_recent_t e = { kk.start, kk.tag, kk.seq, 12000, 3000000 + i, 1280, 720,
                          (uint8_t)(i % 2 ? SS_REC_CLASS_PERSON : SS_REC_CLASS_VEHICLE), 80, 0, 0 };
        ss_recj_encode(rec, SS_RECJ_CLOSE, &e, ix.card_id);
        EXPECT(ss_recj_apply(&ix, rec));
    }
    {
        ss_reckey_t open_one = { 1796009999u, 0xa3f1, 99 };
        ss_recindex_open(&ix, &open_one);
    }
    ss_recspan_t sp;
    ss_recindex_span(&ix, &sp);
    EXPECT(sp.count == 60 && sp.oldest == 1796000000u && sp.newest == 1796000000u + 59 * 60 && sp.unreported == 60);
    IT("recordings_new: newest first, at most 50, open ones not listed");
    cJSON *root = cJSON_CreateObject();
    ss_rec_sent_t sent;
    ss_recindex_add_to_upload(&ix, root, &sent);
    cJSON *arr = cJSON_GetObjectItem(root, "recordings_new");
    EXPECT(cJSON_GetArraySize(arr) == 50 && sent.new_count == 50 && !cJSON_GetObjectItem(root, "recordings_gone"));
    cJSON *first = cJSON_GetArrayItem(arr, 0);
    ss_reckey_t k59 = { 1796000000u + 59 * 60u, 0xa3f1, 59 };
    ss_reckey_id(&k59, id, sizeof(id));
    EXPECT(strcmp(cJSON_GetObjectItem(first, "id")->valuestring, id) == 0);
    ss_rec_iso(k59.start, iso, sizeof(iso));
    EXPECT(strcmp(cJSON_GetObjectItem(first, "start")->valuestring, iso) == 0);
    EXPECT(cJSON_GetObjectItem(first, "duration_ms")->valuedouble == 12000 && cJSON_GetObjectItem(first, "bytes")->valuedouble == 3000059 &&
           cJSON_GetObjectItem(first, "width")->valuedouble == 1280 && cJSON_GetObjectItem(first, "height")->valuedouble == 720 &&
           cJSON_GetObjectItem(first, "peak_confidence")->valuedouble == 0.8);
    cJSON *cl = cJSON_GetObjectItem(first, "classes");
    EXPECT(cJSON_GetArraySize(cl) == 1 && strcmp(cJSON_GetArrayItem(cl, 0)->valuestring, "person") == 0);
    EXPECT(!cJSON_GetObjectItem(first, "cut_short"));
    cJSON_Delete(root);
    IT("acknowledged ones are not sent again, and the journal records it");
    static uint8_t jr[2 * SS_REC_REPORT_MAX * SS_RECJ_BYTES];
    uint32_t nj = ss_recindex_confirm(&ix, &sent, jr, 2 * SS_REC_REPORT_MAX);
    EXPECT(nj == 50 && jr[4] == SS_RECJ_ACK_NEW);
    root = cJSON_CreateObject();
    ss_recindex_add_to_upload(&ix, root, &sent);
    EXPECT(cJSON_GetArraySize(cJSON_GetObjectItem(root, "recordings_new")) == 10 && sent.new_count == 10);
    cJSON_Delete(root);
    ss_recindex_confirm(&ix, &sent, NULL, 0);
    root = cJSON_CreateObject();
    ss_recindex_add_to_upload(&ix, root, &sent);
    EXPECT(!cJSON_GetObjectItem(root, "recordings_new") && sent.new_count == 0);
    cJSON_Delete(root);

    IT("the oldest goes first; a pinned one (being uploaded) is skipped");
    ss_reckey_t k0p = { 1796000000u, 0xa3f1, 0 };
    EXPECT(ss_recindex_oldest(&ix, NULL) == 0 && ss_recindex_oldest(&ix, &k0p) == 1);
    IT("gone: listed until acknowledged, then removed");
    ss_recent_t ge = ix.e[0];
    ge.reason = SS_RECGONE_OVERWRITTEN;
    uint8_t rec[64];
    ss_recj_encode(rec, SS_RECJ_GONE, &ge, ix.card_id);
    EXPECT(ss_recj_apply(&ix, rec) && (ix.e[0].flags & SS_RECE_GONE));
    root = cJSON_CreateObject();
    ss_recindex_add_to_upload(&ix, root, &sent);
    arr = cJSON_GetObjectItem(root, "recordings_gone");
    ss_reckey_id(&k0p, id, sizeof(id));
    EXPECT(cJSON_GetArraySize(arr) == 1 && strcmp(cJSON_GetArrayItem(arr, 0)->valuestring, id) == 0 && sent.gone_count == 1);
    cJSON_Delete(root);
    nj = ss_recindex_confirm(&ix, &sent, jr, 4);
    EXPECT(nj == 1 && jr[4] == SS_RECJ_ACK_GONE && ss_recindex_find(&ix, &k0p) < 0);
    ss_recindex_span(&ix, &sp);
    EXPECT(sp.count == 59 && sp.oldest == 1796000060u);

    IT("the journal replayed rebuilds the same index; damaged records are skipped");
    ss_recindex_t ix2;
    ss_recindex_init(&ix2, NULL, 0, grow);
    uint8_t card[64];
    ss_recj_encode(card, SS_RECJ_CARD, NULL, 0x55aa);
    EXPECT(ss_recj_apply(&ix2, card) && ix2.card_id == 0x55aa);
    for (uint32_t i = 0; i < ix.count; i++) {
        if (ix.e[i].flags & SS_RECE_REMOVED) continue;
        ss_recj_encode(rec, SS_RECJ_SNAP, &ix.e[i], 0x55aa);
        EXPECT(ss_recj_apply(&ix2, rec));
    }
    EXPECT(ss_recindex_live(&ix2) == ss_recindex_live(&ix));
    ss_recj_encode(rec, SS_RECJ_CLOSE, &ix.e[5], 0x55aa);
    rec[20] ^= 0x40;
    EXPECT(!ss_recj_apply(&ix2, rec));
    rec[20] ^= 0x40;
    rec[0] = 0;
    EXPECT(!ss_recj_apply(&ix2, rec));
    IT("a cut-short recording says so");
    ss_recent_t cut = ix.e[3];
    cut.flags = SS_RECE_CUT;
    ss_recj_encode(rec, SS_RECJ_CLOSE, &cut, 1);
    ss_recj_apply(&ix2, rec);
    {
        ss_reckey_t kc = { cut.start, cut.tag, cut.seq };
        int32_t at = ss_recindex_find(&ix2, &kc);
        EXPECT(at >= 0 && (ix2.e[at].flags & SS_RECE_CUT));
        cJSON *j = ss_recent_json(&ix2.e[at]);
        EXPECT(cJSON_IsTrue(cJSON_GetObjectItem(j, "cut_short")));
        cJSON_Delete(j);
    }
    IT("no clock: start is null");
    {
        ss_recent_t nc = { 0, 0xbeef, 3, 5000, 100, 1280, 720, SS_REC_CLASS_PERSON | SS_REC_CLASS_VEHICLE, 55, 0, 0 };
        cJSON *j = ss_recent_json(&nc);
        EXPECT(cJSON_IsNull(cJSON_GetObjectItem(j, "start")) && cJSON_GetArraySize(cJSON_GetObjectItem(j, "classes")) == 2 &&
               strcmp(cJSON_GetObjectItem(j, "id")->valuestring, "00000000T000000Z_beef0003") == 0);
        cJSON_Delete(j);
    }
    IT("the index limit: no more than limit recordings");
    ss_recindex_t small;
    ss_recindex_init(&small, NULL, 0, grow);
    small.limit = 100;
    int32_t last = 0;
    for (uint16_t i = 0; i < 101; i++) { ss_reckey_t kk = { 1u + i, 1, i }; last = ss_recindex_open(&small, &kk); }
    EXPECT(last == -1 && small.count == 100);
    free(small.e);
    free(ix.e);
    free(ix2.e);
}

int main(void)
{
    test_commands();
    test_upload_queue();
    test_mode_switch();
    test_recorder();
    test_checkin_rules();
    test_mp4();
    test_index();
    if (failures) {
        printf("%d of %d recording checks FAILED\n", failures, checks);
        return 1;
    }
    printf("All %d recording checks passed\n", checks);
    return 0;
}
