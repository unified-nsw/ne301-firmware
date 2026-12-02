/*
 * SiteSentry fork (us-v4.3.1-18): host-side tests for play_recording (ss_play.c). Not part of the
 * firmware. The command, the state machine (connect, replace, stop, refusals, live view taking
 * over), the seek, the pacing and the detect burst rule, and reading recordings off a real
 * FileX disk (FAT32 and exFAT, recfs_fx.c) through the camera's own ss_recfs.c: whole recordings,
 * one cut short and recovered, and one still being written while it is read.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recfs_fx.h"
#include "ss_recfs.h"
#include "ss_play.h"
#include "ss_proto.h"

static int failures = 0, checks = 0;
static const char *current = "";
#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)
#define IT(name) current = name

static cJSON *J(const char *s) { cJSON *j = cJSON_Parse(s); if (!j) { printf("bad json in test: %s\n", s); exit(2); } return j; }

#define URL "rtmps://video.unifiedsec.com.au:1936/live"
#define KEY "cam42?user=cam&pass=tok123"
#define RID "20261202T031522Z_a3f10007"

/* ---------- the command ---------- */

static void test_parse(void)
{
    ss_play_cmd_t c;
    char why[128];
    cJSON *j;

    IT("a full play_recording is read");
    j = J("{\"type\":\"play_recording\",\"recording_id\":\"" RID "\",\"offset_ms\":12500,\"url\":\"" URL "\",\"key\":\"" KEY "\",\"duration_s\":120,\"speed\":1}");
    EXPECT(ss_parse_play_recording(j, &c, why, sizeof(why)));
    EXPECT(!c.stop && c.tls && c.offset_ms == 12500 && c.duration_s == 120);
    EXPECT(strcmp(c.recording_id, RID) == 0 && strcmp(c.url, URL) == 0 && strcmp(c.key, KEY) == 0);
    cJSON_Delete(j);

    IT("defaults: offset 0, 300 s, speed 1");
    j = J("{\"recording_id\":\"" RID "\",\"url\":\"rtmp://10.0.0.5/live\",\"key\":\"k\"}");
    EXPECT(ss_parse_play_recording(j, &c, why, sizeof(why)));
    EXPECT(!c.tls && c.offset_ms == 0 && c.duration_s == SS_PLAY_DURATION_DEFAULT_S);
    cJSON_Delete(j);

    IT("speed other than 1 is refused in plain words, with the recording id kept");
    j = J("{\"recording_id\":\"" RID "\",\"url\":\"" URL "\",\"key\":\"k\",\"speed\":2}");
    EXPECT(!ss_parse_play_recording(j, &c, why, sizeof(why)));
    EXPECT(strcmp(why, SS_PLAY_WHY_SPEED) == 0 && strcmp(c.recording_id, RID) == 0);
    cJSON_Delete(j);

    IT("bad fields are refused");
    const char *bad[] = {
        "{\"url\":\"" URL "\",\"key\":\"k\"}",
        "{\"recording_id\":\"nope\",\"url\":\"" URL "\",\"key\":\"k\"}",
        "{\"recording_id\":\"" RID "\",\"url\":\"http://x/live\",\"key\":\"k\"}",
        "{\"recording_id\":\"" RID "\",\"url\":\"" URL "\",\"key\":\"a/b\"}",
        "{\"recording_id\":\"" RID "\",\"url\":\"" URL "\",\"key\":\"k\",\"offset_ms\":-1}",
        "{\"recording_id\":\"" RID "\",\"url\":\"" URL "\",\"key\":\"k\",\"offset_ms\":1.5}",
        "{\"recording_id\":\"" RID "\",\"url\":\"" URL "\",\"key\":\"k\",\"duration_s\":29}",
        "{\"recording_id\":\"" RID "\",\"url\":\"" URL "\",\"key\":\"k\",\"duration_s\":601}",
        "{\"recording_id\":\"" RID "\",\"url\":\"" URL "\",\"key\":\"k\",\"speed\":\"1\"}",
        "[1]",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        j = J(bad[i]);
        why[0] = '\0';
        EXPECT(!ss_parse_play_recording(j, &c, why, sizeof(why)) && why[0]);
        cJSON_Delete(j);
    }

    IT("stop_playback");
    ss_parse_stop_playback(&c);
    EXPECT(c.stop);
}

/* ---------- the state machine ---------- */

static ss_play_cmd_t start_cmd(const char *rid, uint32_t off, const char *url, const char *key)
{
    ss_play_cmd_t c;
    memset(&c, 0, sizeof(c));
    snprintf(c.recording_id, sizeof(c.recording_id), "%s", rid);
    c.offset_ms = off;
    snprintf(c.url, sizeof(c.url), "%s", url);
    snprintf(c.key, sizeof(c.key), "%s", key);
    c.tls = strncmp(url, "rtmps", 5) == 0;
    c.duration_s = 300;
    return c;
}

static cJSON *status_of(const ss_play_t *p)
{
    cJSON *st = cJSON_CreateObject();
    ss_play_status_json(p, st);
    return st;
}

static const char *pb_str(cJSON *st, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(st, "playback"), k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static double pb_num(cJSON *st, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(st, "playback"), k);
    return cJSON_IsNumber(v) ? v->valuedouble : -1;
}

static void test_state(void)
{
    ss_play_t p;
    ss_play_job_t job;
    ss_play_cmd_t c;
    uint32_t have = 0, off = 0;
    char rid[32];
    cJSON *st;

    IT("off before anything: playback.state off");
    ss_play_init(&p);
    st = status_of(&p);
    EXPECT(pb_str(st, "state") && strcmp(pb_str(st, "state"), "off") == 0);
    cJSON_Delete(st);

    IT("start: starting, connect with the address, then the reader loads the recording");
    c = start_cmd(RID, 5000, URL, KEY);
    ss_play_request(&p, &c, 1000);
    EXPECT(p.state == SS_PLAY_STARTING && ss_play_take_notify(&p));
    EXPECT(ss_play_step(&p, 1100, NULL, SS_LIVE_LINK_NONE, &job) == SS_PLAY_DO_CONNECT);
    EXPECT(strcmp(job.url, URL) == 0 && strcmp(job.key, KEY) == 0 && job.gen == p.gen);
    EXPECT(ss_play_step(&p, 1200, NULL, SS_LIVE_LINK_CONNECTING, &job) == SS_PLAY_DO_NOTHING);
    ss_play_connected(&p, job.gen, true, NULL);
    EXPECT(p.state == SS_PLAY_STARTING);
    EXPECT(ss_play_take_file(&p, &have, rid, sizeof(rid), &off) && strcmp(rid, RID) == 0 && off == 5000);
    EXPECT(!ss_play_take_file(&p, &have, rid, sizeof(rid), &off));
    ss_play_info_t info = { .duration_ms = 30000, .width = 1280, .height = 720, .fps = 30, .start_ms = 4000 };
    ss_play_loaded(&p, have, true, &info, NULL);
    EXPECT(p.state == SS_PLAY_PLAYING && p.position_ms == 4000 && ss_play_take_notify(&p));
    ss_play_position(&p, have, 7000);
    st = status_of(&p);
    EXPECT(strcmp(pb_str(st, "state"), "playing") == 0 && strcmp(pb_str(st, "recording_id"), RID) == 0);
    EXPECT(pb_num(st, "position_ms") == 7000 && pb_num(st, "duration_ms") == 30000);
    EXPECT(pb_num(st, "width") == 1280 && pb_num(st, "height") == 720 && pb_num(st, "fps") == 30);
    EXPECT(pb_str(st, "reason") == NULL);
    cJSON_Delete(st);

    IT("replace with the same address: no reconnect, the reader loads the new recording");
    uint32_t gen = p.gen;
    c = start_cmd("20261202T031822Z_a3f10008", 0, URL, KEY);
    ss_play_request(&p, &c, 2000);
    EXPECT(p.gen == gen && p.state == SS_PLAY_STARTING);
    EXPECT(ss_play_step(&p, 2100, NULL, SS_LIVE_LINK_UP, &job) == SS_PLAY_DO_NOTHING);
    EXPECT(ss_play_take_file(&p, &have, rid, sizeof(rid), &off) && strcmp(rid, "20261202T031822Z_a3f10008") == 0 && off == 0);
    uint32_t old_have = have - 1;
    ss_play_position(&p, old_have, 99999);   /* the old recording's reader is stale: ignored */
    EXPECT(p.position_ms == 0);
    info.start_ms = 0;
    ss_play_loaded(&p, have, true, &info, NULL);
    EXPECT(p.state == SS_PLAY_PLAYING);

    IT("seek in the same recording (a new offset) is a new load too");
    c = start_cmd("20261202T031822Z_a3f10008", 20000, URL, KEY);
    ss_play_request(&p, &c, 2500);
    EXPECT(ss_play_take_file(&p, &have, rid, sizeof(rid), &off) && off == 20000 && p.gen == gen);

    IT("replace with another address: reconnect");
    c = start_cmd(RID, 0, "rtmps://video2.unifiedsec.com.au/live", KEY);
    ss_play_request(&p, &c, 3000);
    EXPECT(p.gen != gen);
    EXPECT(ss_play_step(&p, 3100, NULL, SS_LIVE_LINK_UP, &job) == SS_PLAY_DO_CONNECT && strstr(job.url, "video2"));
    ss_play_connected(&p, gen, false, "stale");   /* the old gen's result is ignored */
    EXPECT(p.want && p.state == SS_PLAY_STARTING);

    IT("end of the recording: ended with the reason, then the push is stopped");
    ss_play_connected(&p, p.gen, true, NULL);
    EXPECT(ss_play_take_file(&p, &have, rid, sizeof(rid), &off));
    ss_play_loaded(&p, have, true, &info, NULL);
    ss_play_finished(&p, have, false, SS_PLAY_WHY_END);
    EXPECT(p.state == SS_PLAY_ENDED && !p.want && ss_play_take_notify(&p));
    EXPECT(p.url[0] == '\0' && p.key[0] == '\0');
    EXPECT(ss_play_step(&p, 3200, NULL, SS_LIVE_LINK_UP, &job) == SS_PLAY_DO_DISCONNECT);
    EXPECT(ss_play_step(&p, 3300, NULL, SS_LIVE_LINK_NONE, &job) == SS_PLAY_DO_NOTHING);
    st = status_of(&p);
    EXPECT(strcmp(pb_str(st, "state"), "ended") == 0 && strcmp(pb_str(st, "reason"), SS_PLAY_WHY_END) == 0);
    cJSON_Delete(st);

    IT("stop_playback: off and disconnected");
    c = start_cmd(RID, 0, URL, KEY);
    ss_play_request(&p, &c, 4000);
    EXPECT(ss_play_step(&p, 4100, NULL, SS_LIVE_LINK_NONE, &job) == SS_PLAY_DO_CONNECT);
    ss_play_cmd_t stop;
    ss_parse_stop_playback(&stop);
    uint32_t fgen = p.fgen;
    ss_play_request(&p, &stop, 4200);
    EXPECT(p.state == SS_PLAY_OFF && !p.want && p.fgen != fgen && p.key[0] == '\0');
    EXPECT(ss_play_step(&p, 4300, NULL, SS_LIVE_LINK_UP, &job) == SS_PLAY_DO_DISCONNECT);

    IT("a refused play_recording is failed in sitesentry.playback, with its recording and reason");
    c = start_cmd(RID, 0, URL, KEY);
    ss_play_request(&p, &c, 5000);
    (void)ss_play_step(&p, 5100, NULL, SS_LIVE_LINK_NONE, &job);
    ss_play_refuse(&p, "20261202T040000Z_a3f10009", SS_PLAY_WHY_GONE);
    EXPECT(p.state == SS_PLAY_FAILED && !p.want && ss_play_take_notify(&p));
    st = status_of(&p);
    EXPECT(strcmp(pb_str(st, "state"), "failed") == 0 && strcmp(pb_str(st, "reason"), SS_PLAY_WHY_GONE) == 0);
    EXPECT(strcmp(pb_str(st, "recording_id"), "20261202T040000Z_a3f10009") == 0);
    cJSON_Delete(st);
    EXPECT(ss_play_step(&p, 5200, NULL, SS_LIVE_LINK_UP, &job) == SS_PLAY_DO_DISCONNECT);

    IT("refusals for every reason in the contract are plain and short");
    const char *whys[] = { SS_LIVE_WHY_BATTERY, SS_LIVE_WHY_LOW_POWER, SS_PLAY_WHY_RECOVERY, SS_PLAY_WHY_SAFE_MODE,
                           SS_PLAY_WHY_NO_CARD, SS_PLAY_WHY_CARD, SS_PLAY_WHY_GONE, SS_PLAY_WHY_FORMAT, SS_LIVE_WHY_INSTALLER,
                           SS_PLAY_WHY_SPEED, SS_PLAY_WHY_NOT_READY, SS_PLAY_WHY_DAMAGED, SS_PLAY_WHY_MEMORY };
    for (size_t i = 0; i < sizeof(whys) / sizeof(whys[0]); i++) {
        ss_play_refuse(&p, RID, whys[i]);
        st = status_of(&p);
        EXPECT(strcmp(pb_str(st, "reason"), whys[i]) == 0 && strlen(whys[i]) < 64);
        cJSON_Delete(st);
    }

    IT("live view starting takes the push: playback ended, live view started");
    c = start_cmd(RID, 0, URL, KEY);
    ss_play_request(&p, &c, 6000);
    (void)ss_play_step(&p, 6100, NULL, SS_LIVE_LINK_NONE, &job);
    ss_play_preempt(&p, SS_PLAY_WHY_LIVE);
    EXPECT(p.state == SS_PLAY_ENDED && strcmp(p.reason, SS_PLAY_WHY_LIVE) == 0);
    /* the push is live view's now: playback's link is none, nothing to do */
    EXPECT(ss_play_step(&p, 6200, NULL, SS_LIVE_LINK_NONE, &job) == SS_PLAY_DO_NOTHING);
    ss_play_preempt(&p, SS_PLAY_WHY_LIVE);   /* nothing playing: no change */
    EXPECT(p.state == SS_PLAY_ENDED);

    IT("the lease runs out: ended");
    c = start_cmd(RID, 0, URL, KEY);
    c.duration_s = 30;
    ss_play_request(&p, &c, 7000);
    (void)ss_play_step(&p, 7100, NULL, SS_LIVE_LINK_NONE, &job);
    EXPECT(ss_play_step(&p, 7000 + 29999, NULL, SS_LIVE_LINK_UP, &job) == SS_PLAY_DO_NOTHING);
    EXPECT(ss_play_step(&p, 7000 + 30000, NULL, SS_LIVE_LINK_UP, &job) == SS_PLAY_DO_DISCONNECT);
    EXPECT(p.state == SS_PLAY_ENDED && strcmp(p.reason, SS_PLAY_WHY_TIME) == 0);

    IT("the power gate closes: failed; the link lost: failed; stopped on the web page: failed");
    c = start_cmd(RID, 0, URL, KEY);
    ss_play_request(&p, &c, 8000);
    (void)ss_play_step(&p, 8100, NULL, SS_LIVE_LINK_NONE, &job);
    EXPECT(ss_play_step(&p, 8200, SS_LIVE_WHY_BATTERY, SS_LIVE_LINK_UP, &job) == SS_PLAY_DO_DISCONNECT);
    EXPECT(p.state == SS_PLAY_FAILED && strcmp(p.reason, SS_LIVE_WHY_BATTERY) == 0);
    ss_play_request(&p, &c, 9000);
    (void)ss_play_step(&p, 9100, NULL, SS_LIVE_LINK_NONE, &job);
    EXPECT(ss_play_step(&p, 9200, NULL, SS_LIVE_LINK_LOST, &job) == SS_PLAY_DO_DISCONNECT && p.state == SS_PLAY_FAILED);
    ss_play_request(&p, &c, 10000);
    (void)ss_play_step(&p, 10100, NULL, SS_LIVE_LINK_NONE, &job);
    EXPECT(ss_play_step(&p, 10200, NULL, SS_LIVE_LINK_NONE, &job) == SS_PLAY_DO_NOTHING && p.state == SS_PLAY_FAILED);
    EXPECT(strcmp(p.reason, SS_PLAY_WHY_STOPPED) == 0);

    IT("a connect that fails: failed with the reason");
    ss_play_request(&p, &c, 11000);
    (void)ss_play_step(&p, 11100, NULL, SS_LIVE_LINK_NONE, &job);
    ss_play_connected(&p, job.gen, false, SS_LIVE_WHY_REFUSED);
    EXPECT(p.state == SS_PLAY_FAILED && strcmp(p.reason, SS_LIVE_WHY_REFUSED) == 0);

    IT("a recording that cannot be read: failed with the reader's reason");
    ss_play_request(&p, &c, 12000);
    (void)ss_play_step(&p, 12100, NULL, SS_LIVE_LINK_NONE, &job);
    EXPECT(ss_play_take_file(&p, &have, rid, sizeof(rid), &off));
    ss_play_loaded(&p, have, false, NULL, SS_PLAY_WHY_DAMAGED);
    EXPECT(p.state == SS_PLAY_FAILED && strcmp(p.reason, SS_PLAY_WHY_DAMAGED) == 0);
}

/* ---------- frames, seek and pacing ---------- */

static uint32_t S[4000], T[4000];

static void track_of(ss_rectrack_t *t, uint32_t n, uint32_t first_key)
{
    ss_rectrack_init(t, S, T, 4000);
    for (uint32_t i = 0; i < n; i++) ss_rectrack_add(t, 1000 + i, i * 1000u / 30u, i >= first_key && (i - first_key) % 30 == 0);
}

static void test_frames(void)
{
    ss_rectrack_t t;
    IT("seek: the last key frame at or before the offset (one a second)");
    track_of(&t, 900, 0);
    EXPECT(ss_play_seek(&t, 0) == 0);
    EXPECT(ss_play_seek(&t, 999) == 0);
    EXPECT(ss_play_seek(&t, 1000) == 30);
    EXPECT(ss_play_seek(&t, 15500) == 450);
    EXPECT(ss_play_seek(&t, 10u * 60u * 1000u) == 870);   /* past the end: the last key frame */
    IT("seek: a track that does not start with a key frame starts at the first one");
    track_of(&t, 100, 7);
    EXPECT(ss_play_seek(&t, 0) == 7);
    EXPECT(ss_play_seek(&t, 1300) == 37);
    track_of(&t, 10, 50);   /* no key frame at all */
    EXPECT(ss_play_seek(&t, 0) == t.count);

    IT("frame rate, offsets, the largest frame");
    track_of(&t, 900, 0);
    EXPECT(ss_play_fps(&t) == 30);
    EXPECT(ss_play_offset_of(&t, 0) == SS_RECMP4_HEAD_BYTES);
    EXPECT(ss_play_offset_of(&t, 3) == SS_RECMP4_HEAD_BYTES + 1000 + 1001 + 1002);
    EXPECT(ss_play_max_frame(&t) == 1899);

    IT("MP4 sample to Annex B in place, several NAL units");
    uint8_t f[] = { 0, 0, 0, 2, 0x06, 0xaa, 0, 0, 0, 3, 0x65, 1, 2 };
    EXPECT(ss_play_to_annexb(f, sizeof(f)) == 0);
    uint8_t want[] = { 0, 0, 0, 1, 0x06, 0xaa, 0, 0, 0, 1, 0x65, 1, 2 };
    EXPECT(memcmp(f, want, sizeof(f)) == 0);
    uint8_t bad1[] = { 0, 0, 0, 9, 0x65, 1 };
    EXPECT(ss_play_to_annexb(bad1, sizeof(bad1)) == -1);
    uint8_t bad2[] = { 0, 0, 0, 1, 0x65, 0, 0 };
    EXPECT(ss_play_to_annexb(bad2, sizeof(bad2)) == -1);
    uint8_t bad3[] = { 0, 0, 0, 0, 0x65 };
    EXPECT(ss_play_to_annexb(bad3, sizeof(bad3)) == -1);
}

/* plays a track in simulated time: returns frames sent; sends[] gets the time each went out */
static void test_pacing(void)
{
    ss_rectrack_t t;
    ss_play_cur_t c;
    uint32_t w;
    track_of(&t, 300, 0);

    IT("pacing: each frame goes out at its own time, real time");
    ss_play_cur_start(&c, &t, 0, 10000, 0);
    uint64_t now = 10000;
    uint32_t sent = 0, max_early = 0;
    while (sent < 300) {
        ss_play_tick_t k = ss_play_cur_tick(&c, now, false, &w);
        if (k == SS_PLAY_TICK_END) break;
        if (k == SS_PLAY_TICK_WAIT) { now += w; continue; }
        EXPECT(k == SS_PLAY_TICK_SEND);
        uint64_t due = 10000 + t.ts[c.next];
        if (now < due) max_early = 1;
        EXPECT(ss_play_cur_ts(&c) == t.ts[c.next]);
        ss_play_cur_sent(&c);
        sent++;
    }
    EXPECT(sent == 300 && max_early == 0);
    EXPECT(now - 10000 == t.ts[299]);
    EXPECT(ss_play_cur_tick(&c, now, false, &w) == SS_PLAY_TICK_END);
    EXPECT(c.next_off == ss_play_offset_of(&t, 300));

    IT("a seek starts at its key frame, stream times carry on from the last recording (only grow)");
    uint32_t base = ss_play_cur_next_base(&c);
    EXPECT(base == t.ts[299] + (t.ts[299] - t.ts[298]));
    ss_play_cur_start(&c, &t, ss_play_seek(&t, 5000), now, base);
    EXPECT(c.next == 150 && ss_play_cur_ts(&c) == base && ss_play_cur_pos(&c) == t.ts[150]);
    EXPECT(c.next_off == ss_play_offset_of(&t, 150));

    IT("alarm path wins: during a detect burst nothing goes out and the recording's clock stops");
    ss_play_cur_start(&c, &t, 0, 0, 0);
    now = 0;
    uint32_t in_burst = 0, holds = 0, frame_at_burst = 0, frame_after = 0;
    bool seen_after = false;
    sent = 0;
    /* a burst from 2 s to 9 s (photos and their uploads) */
    while (now < 20000) {
        bool burst = now >= 2000 && now < 9000;
        if (burst && !holds) frame_at_burst = c.next;
        ss_play_tick_t k = ss_play_cur_tick(&c, now, burst, &w);
        if (k == SS_PLAY_TICK_END) break;
        if (k == SS_PLAY_TICK_HOLD) { holds++; now += 20; continue; }
        if (k == SS_PLAY_TICK_WAIT) { now += w < 20 ? w : 20; continue; }
        if (burst) in_burst++;
        if (!burst && now >= 9000 && !seen_after) { seen_after = true; frame_after = c.next; }
        ss_play_cur_sent(&c);
        sent++;
        if (c.next >= t.count) break;
    }
    EXPECT(in_burst == 0);
    EXPECT(holds > 0 && c.held_ms >= 6980 && c.held_ms <= 7020);
    EXPECT(seen_after && frame_after == frame_at_burst);   /* carries on with the very next frame */
    EXPECT(sent == 300);
    /* the whole recording took its own length plus the burst */
    EXPECT(now >= t.ts[299] + 7000 - 20 && now <= t.ts[299] + 7000 + 40);

    IT("a frame more than 0.5 s late moves the clock on (no run of frames to catch up)");
    ss_play_cur_start(&c, &t, 0, 0, 0);
    EXPECT(ss_play_cur_tick(&c, 0, false, &w) == SS_PLAY_TICK_SEND);
    ss_play_cur_sent(&c);
    now = 3000;   /* the card or the link stalled for 3 s */
    EXPECT(ss_play_cur_tick(&c, now, false, &w) == SS_PLAY_TICK_SEND);
    ss_play_cur_sent(&c);
    /* the next frame is due one frame time later, not at once */
    EXPECT(ss_play_cur_tick(&c, now, false, &w) == SS_PLAY_TICK_WAIT && w >= 30 && w <= 36);
}

/* ---------- reading recordings off a real FileX disk ---------- */

static const uint8_t SPS[] = { 0x67, 0x42, 0xc0, 0x33, 0xda, 0x01, 0x40, 0x16, 0xe8 };
static const uint8_t PPS[] = { 0x68, 0xce, 0x3c, 0x80 };
static uint32_t frame_payload(uint32_t i) { return (i % 30 == 0) ? 24000 + (i % 7) * 100 : 2500 + (i * 37) % 3000; }

static uint32_t gen_frame(uint8_t *out, uint32_t i, bool params)
{
    uint32_t n = 0;
    static const uint8_t sc[4] = { 0, 0, 0, 1 };
    bool key = i % 30 == 0;
    if (key && params) {
        memcpy(out + n, sc, 4); n += 4; memcpy(out + n, SPS, sizeof(SPS)); n += sizeof(SPS);
        memcpy(out + n, sc, 4); n += 4; memcpy(out + n, PPS, sizeof(PPS)); n += sizeof(PPS);
    }
    memcpy(out + n, sc, 4); n += 4;
    out[n++] = key ? 0x65 : 0x41;
    uint32_t x = i * 2654435761u + 1;
    for (uint32_t k = 0; k < frame_payload(i); k++) { x = x * 1103515245u + 12345u; out[n++] = (uint8_t)((x >> 16) | 0x80); }
    return n;
}

static uint8_t g_frame[64 * 1024], g_want[64 * 1024], g_buf[64 * 1024];
#define TRACK_CAP 20000
static uint32_t w_sample[TRACK_CAP], w_ts[TRACK_CAP], r_sample[TRACK_CAP], r_ts[TRACK_CAP];
static uint8_t stage[SS_RECW_STAGE_MIN + 64 * 1024];
static uint8_t scratch[SS_RECW_STAGE_MIN];
static void *grow(void *old, size_t bytes) { return realloc(old, bytes); }

typedef struct {
    fxdisk_t d;
    ss_recfs_ops_t ops;
    ss_recindex_t ix;
    ss_rectrack_t wt;      /* the writer's */
    ss_rectrack_t rt;      /* playback's */
} cam_t;

static bool cam_new(cam_t *c, bool exfat)
{
    memset(c, 0, sizeof(*c));
    if (!fxdisk_new(&c->d, 64, exfat)) return false;
    fxdisk_ops(&c->d, &c->ops);
    ss_recindex_init(&c->ix, NULL, 0, grow);
    ss_rectrack_init(&c->wt, w_sample, w_ts, TRACK_CAP);
    ss_rectrack_init(&c->rt, r_sample, r_ts, TRACK_CAP);
    ss_recboot_t b;
    return ss_recfs_boot(&c->ops, &c->ix, 0xc0ffee00u, &c->wt, scratch, sizeof(scratch), &b) == 0;
}

static void cam_free(cam_t *c)
{
    fxdisk_close(&c->d);
    fxdisk_free(&c->d);
    free(c->ix.e);
}

static int rec_begin(cam_t *c, ss_recw_t *w, const ss_reckey_t *k)
{
    c->wt.width = 1280;
    c->wt.height = 720;
    c->wt.created_unix = k->start;
    uint32_t len = gen_frame(g_frame, 0, true);
    ss_rectrack_set_params(&c->wt, g_frame, len);
    return ss_recfs_begin(w, &c->ops, &c->ix, k, &c->wt, stage, sizeof(stage));
}

static void rec_frames(ss_recw_t *w, uint32_t from, uint32_t n)
{
    for (uint32_t i = from; i < from + n; i++) {
        uint32_t len = gen_frame(g_frame, i, true);
        (void)ss_recw_frame(w, g_frame, len, i * 33u, i % 30 == 0);
        if (i % 30 == 29) (void)ss_recw_flush_blocks(w);   /* once a second, as the camera */
    }
}

/* plays recording k as the camera's reader does (load, seek, then each frame read, made Annex B)
 * and checks every frame against what was recorded. Returns the frames played, -1 on a mismatch. */
static int play_check(cam_t *c, const ss_reckey_t *k, uint32_t offset_ms, uint32_t *first_out)
{
    ss_rectrack_init(&c->rt, r_sample, r_ts, TRACK_CAP);
    if (!ss_recfs_load_track(&c->ops, k, &c->rt, scratch, sizeof(scratch))) return -2;
    if (c->rt.sps_len != sizeof(SPS) || memcmp(c->rt.sps, SPS, sizeof(SPS)) != 0) return -3;
    if (c->rt.pps_len != sizeof(PPS) || memcmp(c->rt.pps, PPS, sizeof(PPS)) != 0) return -3;
    uint32_t first = ss_play_seek(&c->rt, offset_ms);
    if (first_out) *first_out = first;
    ss_play_src_t src;
    if (ss_play_src_open(&src, &c->ops, k) != 0) return -4;
    ss_play_cur_t cur;
    ss_play_cur_start(&cur, &c->rt, first, 0, 0);
    int played = 0;
    while (cur.next < c->rt.count) {
        uint32_t n = c->rt.sample[cur.next] & 0x7fffffffu;
        if (n > sizeof(g_buf) || ss_play_src_read(&src, cur.next_off, g_buf, n) != 0) { ss_play_src_close(&src); return -5; }
        if (ss_play_to_annexb(g_buf, n) != 0) { ss_play_src_close(&src); return -6; }
        uint32_t wl = gen_frame(g_want, cur.next, false);   /* the recorder keeps SPS and PPS out of the samples */
        if (wl != n || memcmp(g_want, g_buf, n) != 0) { ss_play_src_close(&src); return -7; }
        ss_play_cur_sent(&cur);
        played++;
    }
    ss_play_src_close(&src);
    return played;
}

static void test_card(bool exfat)
{
    cam_t c;
    char name[96];
    snprintf(name, sizeof(name), "card (%s): a whole recording plays frame for frame, from the start and after a seek", exfat ? "exFAT" : "FAT32");
    IT(name);
    if (!cam_new(&c, exfat)) { EXPECT(!"disk"); return; }
    ss_reckey_t k1 = { 1764645322u, 0xa3f1, 7 };
    ss_recw_t w;
    EXPECT(rec_begin(&c, &w, &k1) == 0);
    rec_frames(&w, 0, 300);
    ss_recent_t e;
    EXPECT(ss_recfs_end(&w, &c.ix, &e) == 0);
    uint32_t first = 0;
    EXPECT(play_check(&c, &k1, 0, &first) == 300 && first == 0);
    EXPECT(play_check(&c, &k1, 4321, &first) == 300 - 120 && first == 120);
    EXPECT(ss_play_fps(&c.rt) == 30 && c.rt.width == 1280 && c.rt.height == 720);

    snprintf(name, sizeof(name), "card (%s): a recording cut short (card pulled) and recovered plays up to the cut", exfat ? "exFAT" : "FAT32");
    IT(name);
    ss_reckey_t k2 = { 1764645622u, 0xa3f1, 8 };
    EXPECT(rec_begin(&c, &w, &k2) == 0);
    rec_frames(&w, 0, 200);   /* 180 frames reach the card in whole blocks once a second, the rest is staged */
    ss_recw_abort(&w);
    int before = play_check(&c, &k2, 0, NULL);   /* open, not yet recovered: what is on the card */
    EXPECT(before > 0 && before <= 200);
    ss_recent_t r;
    ss_rectrack_init(&c.wt, w_sample, w_ts, TRACK_CAP);
    ss_recover_t rv = ss_recfs_recover(&c.ops, &k2, &c.wt, scratch, sizeof(scratch), &r);
    EXPECT(rv == SS_RECOVER_CUT || rv == SS_RECOVER_OK);
    int after = play_check(&c, &k2, 0, NULL);
    EXPECT(after == before);
    EXPECT(play_check(&c, &k2, 3000, &first) == after - 90 && first == 90);

    snprintf(name, sizeof(name), "card (%s): a recording still being written plays while the recorder writes it", exfat ? "exFAT" : "FAT32");
    IT(name);
    ss_reckey_t k3 = { 1764645922u, 0xa3f1, 9 };
    EXPECT(rec_begin(&c, &w, &k3) == 0);
    rec_frames(&w, 0, 90);
    /* the reader opens it now, while the writer's file is open */
    ss_rectrack_init(&c.rt, r_sample, r_ts, TRACK_CAP);
    EXPECT(ss_recfs_load_track(&c.ops, &k3, &c.rt, scratch, sizeof(scratch)));
    uint32_t have = c.rt.count;
    EXPECT(have >= 60 && have <= 90);
    ss_play_src_t src;
    EXPECT(ss_play_src_open(&src, &c.ops, &k3) == 0);
    ss_play_cur_t cur;
    ss_play_cur_start(&cur, &c.rt, 0, 0, 0);
    bool same = true;
    uint32_t read_ok = 0;
    /* frames read one by one while the writer adds a second's worth between reads */
    uint32_t next_write = 90;
    while (cur.next < c.rt.count) {
        uint32_t n = c.rt.sample[cur.next] & 0x7fffffffu;
        if (ss_play_src_read(&src, cur.next_off, g_buf, n) != 0 || ss_play_to_annexb(g_buf, n) != 0) { same = false; break; }
        uint32_t wl = gen_frame(g_want, cur.next, false);
        if (wl != n || memcmp(g_want, g_buf, n) != 0) { same = false; break; }
        ss_play_cur_sent(&cur);
        read_ok++;
        if (cur.next % 10 == 0 && next_write < 600) { rec_frames(&w, next_write, 30); next_write += 30; }
    }
    EXPECT(same && read_ok == have);
    /* at the end of what it had: read the side file again (the camera does this for an open
     * recording) and carry on; the frames written meanwhile follow, the same bytes */
    ss_play_src_close(&src);
    ss_rectrack_init(&c.rt, r_sample, r_ts, TRACK_CAP);
    EXPECT(ss_recfs_load_track(&c.ops, &k3, &c.rt, scratch, sizeof(scratch)));
    EXPECT(c.rt.count > have);
    ss_play_cur_track(&cur, &c.rt);
    EXPECT(ss_play_src_open(&src, &c.ops, &k3) == 0);
    uint32_t more = 0;
    while (cur.next < c.rt.count) {
        uint32_t n = c.rt.sample[cur.next] & 0x7fffffffu;
        if (ss_play_src_read(&src, cur.next_off, g_buf, n) != 0 || ss_play_to_annexb(g_buf, n) != 0) { same = false; break; }
        uint32_t wl = gen_frame(g_want, cur.next, false);
        if (wl != n || memcmp(g_want, g_buf, n) != 0) { same = false; break; }
        ss_play_cur_sent(&cur);
        more++;
    }
    ss_play_src_close(&src);
    EXPECT(same && more > 0);
    /* the recorder was not disturbed: the recording closes whole and plays in full */
    EXPECT(ss_recfs_end(&w, &c.ix, &e) == 0);
    EXPECT(play_check(&c, &k3, 0, NULL) == (int)next_write);
    EXPECT(fxdisk_check(&c.d) == 0);

    snprintf(name, sizeof(name), "card (%s): a recording whose files are gone is refused, not read", exfat ? "exFAT" : "FAT32");
    IT(name);
    ss_recfs_remove(&c.ops, &k1);
    EXPECT(play_check(&c, &k1, 0, NULL) == -2);
    EXPECT(ss_play_src_open(&src, &c.ops, &k1) != 0);
    cam_free(&c);
}


/* ---------- the reply: play_recording and stop_playback as commands ---------- */

static void test_reply(void)
{
    ss_command_t cmds[4];
    IT("the reply's play_recording, stop_playback and a refused one");
    const char *body = "{\"commands\":["
        "{\"id\":\"c1\",\"type\":\"play_recording\",\"recording_id\":\"" RID "\",\"offset_ms\":3000,\"url\":\"" URL "\",\"key\":\"" KEY "\"},"
        "{\"id\":\"c2\",\"type\":\"stop_playback\"},"
        "{\"id\":\"c3\",\"type\":\"play_recording\",\"recording_id\":\"" RID "\",\"url\":\"" URL "\",\"key\":\"k\",\"speed\":4}]}";
    int n = ss_parse_reply(body, strlen(body), cmds, 4);
    EXPECT(n == 3);
    EXPECT(cmds[0].type == SS_CMD_PLAY_RECORDING && cmds[0].valid && cmds[0].u.play.offset_ms == 3000);
    EXPECT(strcmp(cmds[0].u.play.key, KEY) == 0);
    EXPECT(cmds[1].type == SS_CMD_STOP_PLAYBACK && cmds[1].valid && cmds[1].u.play.stop);
    EXPECT(cmds[2].type == SS_CMD_PLAY_RECORDING && !cmds[2].valid && strcmp(cmds[2].reason, SS_PLAY_WHY_SPEED) == 0);
    EXPECT(strcmp(cmds[2].u.play.recording_id, RID) == 0);   /* so sitesentry.playback can name it */
}

/* ---------- one RTMP push for live view and playback (the live video task's pass) ---------- */

/* The camera's live video task runs ss_live_step, then ss_play_step, on every pass, and is the
 * only caller of the push's start and stop (ss_live_glue.c, ss_play_glue.c). This is that pass
 * with a pretend push: who owns it, and how many starts and stops it saw. */
typedef enum { PUSH_NONE = 0, PUSH_LIVE, PUSH_PLAY } push_t;
static push_t g_push;
static int g_starts, g_stops;

static void push_stop(void) { if (g_push != PUSH_NONE) g_stops++; g_push = PUSH_NONE; }

static void worker_pass(ss_live_t *lv, ss_play_t *pl, uint64_t now)
{
    ss_live_job_t lj;
    ss_play_job_t pj;
    ss_live_link_t llink = g_push == PUSH_LIVE ? SS_LIVE_LINK_UP : SS_LIVE_LINK_NONE;
    ss_live_do_t ld = ss_live_step(lv, now, NULL, llink, &lj);
    if (ld == SS_LIVE_DO_CONNECT) { push_stop(); g_push = PUSH_LIVE; g_starts++; ss_live_result(lv, lj.gen, true, NULL); }
    else if (ld == SS_LIVE_DO_DISCONNECT && g_push == PUSH_LIVE) push_stop();
    ss_live_link_t plink = g_push == PUSH_PLAY ? SS_LIVE_LINK_UP : SS_LIVE_LINK_NONE;
    ss_play_do_t pd = ss_play_step(pl, now, NULL, plink, &pj);
    if (pd == SS_PLAY_DO_CONNECT) { push_stop(); g_push = PUSH_PLAY; g_starts++; ss_play_connected(pl, pj.gen, true, NULL); }
    else if (pd == SS_PLAY_DO_DISCONNECT && g_push == PUSH_PLAY) push_stop();
}

static void live_cmd(ss_live_t *lv, ss_play_t *pl, bool stop, uint64_t now)
{
    ss_live_stream_cmd_t c;
    memset(&c, 0, sizeof(c));
    c.stop = stop;
    snprintf(c.url, sizeof(c.url), "%s", URL);
    snprintf(c.key, sizeof(c.key), "%s", KEY);
    c.tls = true;
    c.duration_s = 120;
    if (!stop) ss_play_preempt(pl, SS_PLAY_WHY_LIVE);   /* ss_live_glue_command */
    ss_live_request(lv, &c, now);
}

static void play_cmd(ss_live_t *lv, ss_play_t *pl, const char *rid, uint32_t off, uint64_t now)
{
    ss_play_cmd_t c = start_cmd(rid, off, URL, KEY);
    ss_live_stream_cmd_t stop;
    memset(&stop, 0, sizeof(stop));
    stop.stop = true;
    if (lv->want) ss_live_request(lv, &stop, now);   /* ss_live_glue_preempt */
    ss_play_request(pl, &c, now);
}

static void test_sharing(void)
{
    ss_live_t lv;
    ss_play_t pl;
    ss_live_init(&lv);
    ss_play_init(&pl);
    g_push = PUSH_NONE;
    g_starts = g_stops = 0;

    IT("sharing: live view on, then play_recording takes the push (live view off)");
    live_cmd(&lv, &pl, false, 1000);
    worker_pass(&lv, &pl, 1100);
    EXPECT(g_push == PUSH_LIVE && lv.state == SS_LIVE_ON);
    play_cmd(&lv, &pl, RID, 0, 2000);
    worker_pass(&lv, &pl, 2100);
    EXPECT(g_push == PUSH_PLAY && lv.state == SS_LIVE_OFF && pl.state == SS_PLAY_STARTING && pl.want);
    worker_pass(&lv, &pl, 2350);
    EXPECT(g_push == PUSH_PLAY && g_starts == 2 && g_stops == 1);

    IT("sharing: drag to another event: the push is kept (no new connect)");
    play_cmd(&lv, &pl, "20261202T031822Z_a3f10008", 0, 3000);
    worker_pass(&lv, &pl, 3100);
    worker_pass(&lv, &pl, 3350);
    EXPECT(g_push == PUSH_PLAY && g_starts == 2 && g_stops == 1);

    IT("sharing: live_stream during playback: playback ended (live view started), live view on");
    live_cmd(&lv, &pl, false, 4000);
    worker_pass(&lv, &pl, 4100);
    EXPECT(g_push == PUSH_LIVE && lv.state == SS_LIVE_ON);
    EXPECT(pl.state == SS_PLAY_ENDED && strcmp(pl.reason, SS_PLAY_WHY_LIVE) == 0);
    worker_pass(&lv, &pl, 4350);
    EXPECT(g_push == PUSH_LIVE && g_starts == 3 && g_stops == 2);   /* playback's pass never stops live view's push */

    IT("sharing: stop_playback while live view runs leaves live view alone");
    ss_play_cmd_t stop;
    ss_parse_stop_playback(&stop);
    ss_play_request(&pl, &stop, 5000);
    worker_pass(&lv, &pl, 5100);
    EXPECT(g_push == PUSH_LIVE && g_stops == 2);

    IT("sharing: live view stopped while playback plays leaves playback alone");
    play_cmd(&lv, &pl, RID, 0, 6000);
    worker_pass(&lv, &pl, 6100);
    EXPECT(g_push == PUSH_PLAY);
    live_cmd(&lv, &pl, true, 6200);   /* a stop is not a start: playback is not ended */
    worker_pass(&lv, &pl, 6300);
    EXPECT(g_push == PUSH_PLAY && pl.want);

    IT("sharing: playback ends at the end of the recording: the push stops, nothing else starts");
    uint32_t have = 0, off;
    char rid[32];
    EXPECT(ss_play_take_file(&pl, &have, rid, sizeof(rid), &off));
    ss_play_finished(&pl, have, false, SS_PLAY_WHY_END);
    worker_pass(&lv, &pl, 7000);
    EXPECT(g_push == PUSH_NONE && lv.state == SS_LIVE_OFF);
}

/* ---------- the recording being played is not overwritten ---------- */

static void test_pins(void)
{
    IT("making room passes over the recording being uploaded and the one being played");
    ss_recent_t e[4];
    ss_recindex_t ix;
    ss_recindex_init(&ix, e, 4, NULL);
    ss_reckey_t k[4];
    for (int i = 0; i < 4; i++) {
        k[i].start = 1764645322u + (uint32_t)i * 300u;
        k[i].tag = 0xa3f1;
        k[i].seq = (uint16_t)i;
        int32_t v = ss_recindex_open(&ix, &k[i]);
        EXPECT(v == i);
        ix.e[v].flags &= (uint8_t)~SS_RECE_OPEN;
    }
    EXPECT(ss_recindex_oldest2(&ix, NULL, NULL) == 0);
    EXPECT(ss_recindex_oldest2(&ix, &k[0], NULL) == 1);
    EXPECT(ss_recindex_oldest2(&ix, NULL, &k[0]) == 1);
    EXPECT(ss_recindex_oldest2(&ix, &k[0], &k[1]) == 2);
    EXPECT(ss_recindex_oldest(&ix, &k[0]) == 1);
}

int main(void)
{
    printf("== play_recording: command, state, seek, pacing, alarm path first, the card ==\n");
    test_parse();
    test_state();
    test_reply();
    test_sharing();
    test_pins();
    test_frames();
    test_pacing();
    test_card(false);
    test_card(true);
    if (failures) {
        printf("%d of %d play_recording checks FAILED\n", failures, checks);
        return 1;
    }
    printf("All %d play_recording checks passed\n", checks);
    return 0;
}
