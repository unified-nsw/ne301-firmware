/*
 * SiteSentry fork: host-side tests for live video quality (us-v4.3.1-10), the pure part
 * (ss_venc.c): set_video, the encoder's settings for standard and hd, the output buffer size,
 * the QP-floor ladder going up and coming back down (with a simulated encoder, CamThink's
 * five-hour failure of 2026-09-03 included), and the numbers in sitesentry.video and the log.
 * Not part of the firmware.
 */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "ss_venc.h"
#include "ss_proto.h"

static int failures = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("  FAIL  "); printf(__VA_ARGS__); printf("  (line %d)\n", __LINE__); } } while (0)

/* ---------- set_video ---------- */

static bool parse_cmd(const char *json, ss_command_t *c)
{
    cJSON *o = cJSON_Parse(json);
    bool ok = ss_parse_command(o, c);
    cJSON_Delete(o);
    return ok;
}

static void test_set_video(void)
{
    printf("== set_video: reading the command ==\n");
    ss_command_t c;

    CHECK(parse_cmd("{\"id\":\"v1\",\"type\":\"set_video\",\"quality\":\"hd\"}", &c), "has an id");
    CHECK(c.type == SS_CMD_SET_VIDEO && c.valid && c.u.video == SS_VIDEO_HD, "hd");
    CHECK(parse_cmd("{\"id\":\"v2\",\"type\":\"set_video\",\"quality\":\"standard\"}", &c), "has an id");
    CHECK(c.type == SS_CMD_SET_VIDEO && c.valid && c.u.video == SS_VIDEO_STANDARD, "standard");
    CHECK(parse_cmd("{\"id\":\"v3\",\"type\":\"set_video\",\"quality\":\"hd\",\"extra\":1}", &c) && c.valid,
          "an unknown extra field is ignored, as for the other commands");

    const char *bad[] = {
        "{\"id\":\"b\",\"type\":\"set_video\"}",
        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":null}",
        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":\"HD\"}",
        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":\"Standard\"}",
        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":\" hd\"}",
        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":\"hd \"}",
        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":\"\"}",
        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":\"1080p\"}",
        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":\"high\"}",
        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":1}",
        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":true}",
        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":[\"hd\"]}",
        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":{\"v\":\"hd\"}}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(parse_cmd(bad[i], &c) && c.type == SS_CMD_SET_VIDEO && !c.valid &&
              strcmp(c.reason, "quality must be standard or hd") == 0, "refused: %s (%s)", bad[i], c.reason);
    }
    CHECK(!parse_cmd("{\"type\":\"set_video\",\"quality\":\"hd\"}", &c), "no id: skipped (cannot be acked)");
    CHECK(parse_cmd("{\"id\":\"b\",\"type\":\"set_videos\",\"quality\":\"hd\"}", &c) && !c.valid &&
          strcmp(c.reason, "unknown command") == 0, "a near miss of the name is an unknown command");

    /* in a reply, beside other commands */
    const char *reply = "{\"ok\":true,\"commands\":[{\"id\":\"a\",\"type\":\"report_health\"},"
                        "{\"id\":\"b\",\"type\":\"set_video\",\"quality\":\"hd\"}]}";
    ss_command_t cmds[4];
    int n = ss_parse_reply(reply, strlen(reply), cmds, 4);
    CHECK(n == 2 && cmds[1].type == SS_CMD_SET_VIDEO && cmds[1].valid && cmds[1].u.video == SS_VIDEO_HD, "in a reply");

    /* the saved copy, as ss_service.c writes and reads it */
    char why[SS_REASON_LEN];
    ss_video_quality_t q = SS_VIDEO_HD;
    cJSON *o = cJSON_Parse("{\"quality\":\"standard\"}");
    CHECK(ss_parse_video(o, &q, why, sizeof(why)) && q == SS_VIDEO_STANDARD, "saved copy standard");
    cJSON_Delete(o);
    o = cJSON_Parse("{\"quality\":\"hd\"}");
    CHECK(ss_parse_video(o, &q, why, sizeof(why)) && q == SS_VIDEO_HD, "saved copy hd");
    cJSON_Delete(o);
    o = cJSON_Parse("[]");
    CHECK(!ss_parse_video(o, &q, why, sizeof(why)) && q == SS_VIDEO_STANDARD &&
          strcmp(why, "video settings are not an object") == 0, "a damaged saved copy falls back to standard");
    cJSON_Delete(o);
    CHECK(!ss_parse_video(NULL, &q, why, sizeof(why)) && q == SS_VIDEO_STANDARD, "no saved copy: standard");
    CHECK(strcmp(ss_video_quality_name(SS_VIDEO_STANDARD), "standard") == 0, "name standard");
    CHECK(strcmp(ss_video_quality_name(SS_VIDEO_HD), "hd") == 0, "name hd");
    CHECK(strcmp(ss_video_quality_name((ss_video_quality_t)7), "standard") == 0, "a bad value reads as standard");
    CHECK(strlen("quality must be standard or hd") < SS_REASON_LEN, "the reason fits a failed_command_ids reason");
}

/* ---------- the encoder's settings ---------- */

static void test_profiles(void)
{
    printf("== the encoder's settings for standard and hd ==\n");
    ss_venc_profile_t s, h;
    ss_venc_profile(SS_VIDEO_STANDARD, &s);
    ss_venc_profile(SS_VIDEO_HD, &h);
    CHECK(s.bitrate == 2000000u && h.bitrate == 4000000u, "2 and 4 Mbit/s");
    CHECK(s.qp_min == 18 && s.qp_max == 40 && h.qp_min == 18 && h.qp_max == 40, "QP 18 to 40 in both");
    CHECK(ss_venc_bitrate_for(&s, 1280, 720, 30) == 2000000u, "standard at 1280x720 30 fps");
    CHECK(ss_venc_bitrate_for(&h, 1280, 720, 30) == 4000000u, "hd at 1280x720 30 fps");
    CHECK(ss_venc_bitrate_for(&s, 1280, 720, 15) == 1000000u, "half the frames, half the bits");
    CHECK(ss_venc_bitrate_for(&s, 640, 360, 30) == 500000u, "a quarter of the pixels, a quarter of the bits");
    /* CamThink's rule, w * h * 2 * fps / 30, was 1,843,200 at 720p30: standard is 8.5% above it */
    uint32_t camthink = 1280u * 720u * 2u * 30u / 30u;
    CHECK(camthink == 1843200u && s.bitrate > camthink && s.bitrate < camthink * 11u / 10u, "standard is close to CamThink's rate");
    CHECK(ss_venc_bitrate_for(&s, 16, 16, 1) == 10000u, "clamped to the library's 10 kbit/s");
    CHECK(ss_venc_bitrate_for(&h, 4080, 4080, 60) == 60000000u, "clamped to the library's 60 Mbit/s");
    CHECK(ss_venc_bitrate_for(&s, 0, 720, 30) == 0 && ss_venc_bitrate_for(NULL, 1280, 720, 30) == 0, "nonsense gives 0");
    /* the configured first QP (25) is inside the range; the first rung (33) is under the cap */
    CHECK(25 >= s.qp_min && 25 <= s.qp_max, "VENC_DEFAULT_RATE_CTRL_QP 25 is inside 18 to 40");
    CHECK(25 + SS_VENC_LADDER_STEP_UP <= s.qp_max, "the first rung (33) is under the cap");
}

/* ---------- the output buffer ---------- */

static void test_buffer(void)
{
    printf("== the output buffer ==\n");
    CHECK(SS_VENC_MBS(1280, 720) == 3600u, "1280x720 is 3600 macroblocks");
    CHECK(SS_VENC_MBS(1920, 1080) == 8160u, "1920x1080 is 8160 macroblocks (1088 lines coded)");
    CHECK(SS_VENC_MBS(1281, 721) == 81u * 46u, "partial macroblocks count whole");
    CHECK(SS_VENC_MB_MAX_BYTES * 8u == 128u + 256u * 8u + 2u * 64u * 8u, "400 bytes = 128 + RawMbBits (H.264 A.3.1)");
    CHECK(ss_venc_out_buffer_bytes(1280, 720) == 1445888u, "1280x720: 1,445,888 bytes (%u)", ss_venc_out_buffer_bytes(1280, 720));
    CHECK(ss_venc_out_buffer_bytes(1920, 1080) == 3268608u, "1920x1080 would be 3,268,608 bytes (%u)", ss_venc_out_buffer_bytes(1920, 1080));
    static const uint8_t compile_time[SS_VENC_OUT_BYTES(1280, 720)];   /* a constant, as enc.c needs */
    CHECK(sizeof(compile_time) == 1445888u, "the macro is a compile-time constant");
    const uint32_t sizes[][2] = { {1280, 720}, {1920, 1080}, {640, 480}, {224, 224}, {2688, 1520}, {144, 96}, {4080, 4080} };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        uint32_t w = sizes[i][0], h = sizes[i][1];
        uint32_t b = ss_venc_out_buffer_bytes(w, h);
        uint32_t raw = SS_VENC_MBS(w, h) * 384u;   /* the 4:2:0 picture, the integration guide's advice */
        CHECK(b % 4096u == 0, "%ux%u: a whole number of 4 KB", w, h);
        CHECK(b >= SS_VENC_MBS(w, h) * 400u + 2048u, "%ux%u: the standard's limit and the headers fit", w, h);
        CHECK(b >= raw + raw / 24u, "%ux%u: more than the picture itself (%u >= %u)", w, h, b, raw);
        CHECK(b < SS_VENC_MBS(w, h) * 400u + 2048u + 4096u, "%ux%u: no more than 4 KB over", w, h);
    }
    CHECK(ss_venc_out_buffer_bytes(1280, 720) > 292u * 1024u * 4u, "about 5 times CamThink's 292 KB");
    /* libx264 key frames of 1280x720 measured on the build computer (bytes; main profile, no 8x8
     * transform, simple search, as close to the VC8000NanoE as libx264 goes). The worst possible
     * picture, uniform random noise, at the lowest QP CamThink allowed fits; a dim noisy wall at
     * QP 25 (CamThink's first frame) does not fit 292 KB. */
    const struct { const char *what; int qp; uint32_t bytes; } x264[] = {
        { "uniform noise", 10, 1361890 }, { "uniform noise", 20, 907563 }, { "uniform noise", 41, 249627 },
        { "dim wall, noise 16", 10, 771651 }, { "dim wall, noise 16", 25, 285204 }, { "dim wall, noise 10", 15, 470004 },
    };
    for (size_t i = 0; i < sizeof(x264) / sizeof(x264[0]); i++) {
        CHECK(x264[i].bytes < ss_venc_out_buffer_bytes(1280, 720) - 64u, "%s at QP %d (%u bytes) fits",
              x264[i].what, x264[i].qp, x264[i].bytes);
    }
    CHECK(x264[3].bytes > 292u * 1024u && x264[5].bytes > 292u * 1024u, "a dim noisy key frame at QP 10 to 15 did not fit 292 KB");
    /* H1 is less efficient than libx264; at QP 18 (the new floor of the range) the worst picture
     * has about 50% headroom over libx264's size */
    double q18 = 907563.0 * pow(2.0, 2.0 / 6.0);   /* QP 20 -> 18: 2^(2/6) more bits */
    CHECK(q18 * 1.25 < 1445888.0, "uniform noise at QP 18, 25%% worse than libx264 (%.0f), still fits", q18 * 1.25);
}

/* ---------- the ladder: unit steps ---------- */

static ss_venc_ladder_event_t feed(ss_venc_ladder_t *l, ss_venc_frame_t r, int n)
{
    ss_venc_ladder_event_t last = SS_VENC_LADDER_SAME;
    for (int i = 0; i < n; i++) {
        ss_venc_ladder_event_t e = ss_venc_ladder_frame(l, r);
        if (e != SS_VENC_LADDER_SAME) last = e;
    }
    return last;
}

static void test_ladder_steps(void)
{
    printf("== the QP-floor ladder: up ==\n");
    ss_venc_ladder_t l;
    ss_venc_ladder_init(&l, 25, 18, 30);
    CHECK(l.floor == 0 && l.hold_s == 60, "starts with no floor and a 60 s hold");
    CHECK(feed(&l, SS_VENC_FRAME_OVERFLOW, 29) == SS_VENC_LADDER_SAME && l.floor == 0, "29 overflows: nothing");
    CHECK(ss_venc_ladder_frame(&l, SS_VENC_FRAME_OVERFLOW) == SS_VENC_LADDER_RAISED && l.floor == 33, "the 30th: 25 + 8 = 33");
    CHECK(feed(&l, SS_VENC_FRAME_OVERFLOW, 30) == SS_VENC_LADDER_RAISED && l.floor == 41, "30 more: 41");
    CHECK(feed(&l, SS_VENC_FRAME_OVERFLOW, 30) == SS_VENC_LADDER_RAISED && l.floor == 49, "30 more: 49");
    CHECK(feed(&l, SS_VENC_FRAME_OVERFLOW, 30) == SS_VENC_LADDER_RAISED && l.floor == 51, "30 more: 51, the top");
    CHECK(feed(&l, SS_VENC_FRAME_OVERFLOW, 30) == SS_VENC_LADDER_TOP && l.floor == 51, "30 more: exhausted, said");
    CHECK(feed(&l, SS_VENC_FRAME_OVERFLOW, 300) == SS_VENC_LADDER_SAME && l.floor == 51, "and said only once");
    CHECK(l.raises == 4 && l.overflows == 450, "counted: 4 raises, 450 overflows (%lu, %lu)", (unsigned long)l.raises, (unsigned long)l.overflows);

    /* other failures neither advance nor reset the run (CamThink's rule) */
    ss_venc_ladder_init(&l, 25, 18, 30);
    feed(&l, SS_VENC_FRAME_OVERFLOW, 20);
    feed(&l, SS_VENC_FRAME_ERROR, 50);
    CHECK(l.floor == 0 && l.errors == 50, "hardware timeouts alone raise nothing");
    CHECK(feed(&l, SS_VENC_FRAME_OVERFLOW, 10) == SS_VENC_LADDER_RAISED && l.floor == 33,
          "20 overflows, 50 timeouts, 10 overflows: one run of 30");
    ss_venc_ladder_init(&l, 25, 18, 30);
    feed(&l, SS_VENC_FRAME_OVERFLOW, 29);
    ss_venc_ladder_frame(&l, SS_VENC_FRAME_OK);
    CHECK(feed(&l, SS_VENC_FRAME_OVERFLOW, 29) == SS_VENC_LADDER_SAME && l.floor == 0, "a good frame resets the run");
    ss_venc_ladder_init(&l, 25, 18, 30);
    CHECK(feed(&l, SS_VENC_FRAME_ERROR, 100000) == SS_VENC_LADDER_SAME && l.floor == 0, "timeouts never raise it");

    printf("== the QP-floor ladder: back down ==\n");
    ss_venc_ladder_init(&l, 25, 18, 30);
    feed(&l, SS_VENC_FRAME_OVERFLOW, 30);
    CHECK(l.floor == 33, "raised to 33");
    CHECK(feed(&l, SS_VENC_FRAME_OK, 1799) == SS_VENC_LADDER_SAME && l.floor == 33, "59.97 s clean: still 33");
    CHECK(ss_venc_ladder_frame(&l, SS_VENC_FRAME_OK) == SS_VENC_LADDER_PROBE && l.floor == 29 && l.probing,
          "60 s clean: 29, a probe");
    CHECK(feed(&l, SS_VENC_FRAME_OK, 1800) == SS_VENC_LADDER_PROBE && l.floor == 25, "60 s more: 25");
    CHECK(feed(&l, SS_VENC_FRAME_OK, 1800) == SS_VENC_LADDER_PROBE && l.floor == 21, "60 s more: 21");
    CHECK(feed(&l, SS_VENC_FRAME_OK, 1800) == SS_VENC_LADDER_PROBE && l.floor == 0, "60 s more: none (17 is under the minimum 18)");
    CHECK(feed(&l, SS_VENC_FRAME_OK, 1800) == SS_VENC_LADDER_SAME && l.floor == 0 && !l.probing && l.hold_s == 60,
          "60 s more: the probe of none held, nothing more to do");
    CHECK(feed(&l, SS_VENC_FRAME_OK, 100000) == SS_VENC_LADDER_SAME && l.floor == 0, "stays off");
    CHECK(l.probes == 4 && l.failed_probes == 0, "4 probes, none failed");

    /* a failed probe: back to the floor that ran clean, and wait twice as long */
    ss_venc_ladder_init(&l, 25, 18, 30);
    feed(&l, SS_VENC_FRAME_OVERFLOW, 30);
    feed(&l, SS_VENC_FRAME_OK, 1800);
    CHECK(l.floor == 29 && l.probing, "probing 29");
    CHECK(feed(&l, SS_VENC_FRAME_OK, 25) == SS_VENC_LADDER_SAME, "a few good P frames first");
    CHECK(feed(&l, SS_VENC_FRAME_OVERFLOW, 4) == SS_VENC_LADDER_SAME && l.floor == 29, "4 overflows: still 29");
    CHECK(ss_venc_ladder_frame(&l, SS_VENC_FRAME_OVERFLOW) == SS_VENC_LADDER_BACK && l.floor == 33 && !l.probing,
          "the 5th: back to 33");
    CHECK(l.hold_s == 120 && l.failed_probes == 1, "the next probe waits 120 s");
    CHECK(feed(&l, SS_VENC_FRAME_OK, 3599) == SS_VENC_LADDER_SAME && l.floor == 33, "119.97 s: still 33");
    CHECK(ss_venc_ladder_frame(&l, SS_VENC_FRAME_OK) == SS_VENC_LADDER_PROBE && l.floor == 29, "120 s: probe 29 again");
    /* timeouts during a probe do not end it */
    feed(&l, SS_VENC_FRAME_OVERFLOW, 3);
    feed(&l, SS_VENC_FRAME_ERROR, 10);
    CHECK(feed(&l, SS_VENC_FRAME_OVERFLOW, 1) == SS_VENC_LADDER_SAME && l.floor == 29, "3 overflows, timeouts, 1: 4 in the run");
    CHECK(ss_venc_ladder_frame(&l, SS_VENC_FRAME_OVERFLOW) == SS_VENC_LADDER_BACK && l.hold_s == 240, "5: back, 240 s");
    /* the hold is capped at 32 minutes */
    for (int i = 0; i < 10; i++) {
        feed(&l, SS_VENC_FRAME_OK, l.hold_s * 30);
        feed(&l, SS_VENC_FRAME_OVERFLOW, 5);
    }
    CHECK(l.hold_s == SS_VENC_HOLD_MAX_S && l.floor == 33, "capped at 1920 s (%lu)", (unsigned long)l.hold_s);
    /* a probe that holds halves the wait */
    feed(&l, SS_VENC_FRAME_OK, l.hold_s * 30);
    CHECK(l.floor == 29 && l.probing, "probing 29 after 32 minutes");
    CHECK(feed(&l, SS_VENC_FRAME_OK, 1920 * 30) == SS_VENC_LADDER_PROBE && l.floor == 25 && l.hold_s == 960,
          "29 held: 25 is probed, and the next hold is 16 minutes (%lu)", (unsigned long)l.hold_s);

    /* an overflow run at a floor that ran clean climbs, as CamThink's */
    ss_venc_ladder_init(&l, 25, 18, 30);
    feed(&l, SS_VENC_FRAME_OVERFLOW, 30);
    feed(&l, SS_VENC_FRAME_OK, 100);
    CHECK(feed(&l, SS_VENC_FRAME_OVERFLOW, 30) == SS_VENC_LADDER_RAISED && l.floor == 41, "not probing: 30 more raise to 41");
    /* the encoder refused a floor: the ladder follows what is in force */
    ss_venc_ladder_set(&l, 33);
    CHECK(l.floor == 33 && l.good_floor == 33 && !l.probing && l.ok_run == 0, "set back to 33");
    /* fps 0 is read as 30 */
    ss_venc_ladder_init(&l, 25, 18, 0);
    CHECK(l.fps == 30, "fps 0 reads as 30");
}

/* ---------- the ladder with a simulated encoder ---------- */

/*
 * A still scene, as the camera's: a key frame every 30 frames, small P frames, and a rate control
 * that wants rc_qp. A frame's size halves for every 6 QP. An overflow throws the frame away and,
 * as H264EncStrmEncode does with one reference frame, makes the next frame a key frame with the
 * rate control unchanged, so it is the same size again: once one overflows, every one does until
 * the floor changes.
 */
typedef struct {
    double key_kb_q25;      /* a key frame at QP 25 */
    double p_kb_q25;
    int rc_qp;              /* what the rate control wants (a still scene with bits to spare: low) */
    uint32_t buf;           /* output buffer, bytes */
} scene_t;

typedef enum { POL_NEW = 0, POL_STICKY, POL_RESTORE_FIRST } policy_t;

typedef struct {
    uint64_t frames, lost;
    uint32_t longest_lost_run_after_first;
    uint32_t probes, failed_probes, raises;
    int floor;
    uint64_t floor_zero_at;    /* frame the floor last became 0 (0 if never) */
    uint64_t below_good;       /* frames encoded below the floor that ran clean */
    uint64_t first_raise_at;   /* frame of the first raise (0: none) */
    uint64_t run_start;        /* frame where the current run of lost frames began */
} sim_t;

static int frame_qp(const scene_t *sc, int floor, int qp_min, int qp_max)
{
    int lo = qp_min > floor ? qp_min : floor;
    int hi = qp_max > floor ? qp_max : floor;
    int q = sc->rc_qp;
    if (q < lo) q = lo;
    if (q > hi) q = hi;
    return q;
}

static double frame_bytes(const scene_t *sc, int qp, bool key)
{
    double kb = (key ? sc->key_kb_q25 : sc->p_kb_q25) * pow(2.0, -(qp - 25) / 6.0);
    return kb * 1024.0;
}

/* run n frames of scene sc; the ladder (or an old policy) and its state carry over between calls */
static void simulate(sim_t *st, ss_venc_ladder_t *l, policy_t pol, const scene_t *sc, uint64_t n, int qp_min, int qp_max)
{
    static bool forced = true;     /* the first frame of a stream is a key frame */
    static uint64_t pic = 0;
    static uint32_t lost_run = 0;
    static int sticky_floor = 0, sticky_fail = 0;
    if (st->frames == 0) { forced = true; pic = 0; lost_run = 0; sticky_floor = 0; sticky_fail = 0; }
    for (uint64_t i = 0; i < n; i++) {
        int floor = (pol == POL_NEW) ? l->floor : sticky_floor;
        bool key = forced || (pic % 30 == 0);
        int qp = frame_qp(sc, floor, qp_min, qp_max);
        bool over = frame_bytes(sc, qp, key) > (double)sc->buf;
        st->frames++;
        if (over) {
            st->lost++;
            if (lost_run == 0) st->run_start = st->frames;
            lost_run++;
            forced = true;
        } else {
            if (st->first_raise_at && st->run_start > st->first_raise_at && lost_run > st->longest_lost_run_after_first)
                st->longest_lost_run_after_first = lost_run;
            lost_run = 0;
            forced = false;
            pic++;
        }
        if (pol == POL_NEW) {
            ss_venc_ladder_event_t e = ss_venc_ladder_frame(l, over ? SS_VENC_FRAME_OVERFLOW : SS_VENC_FRAME_OK);
            if (e == SS_VENC_LADDER_PROBE) {
                st->probes++;
                if (l->floor == 0) st->floor_zero_at = st->frames;
            }
            if (e == SS_VENC_LADDER_BACK) st->failed_probes++;
            if (e == SS_VENC_LADDER_RAISED && st->raises++ == 0) st->first_raise_at = st->frames;
            if (l->probing && l->floor < l->good_floor) st->below_good++;
            st->floor = l->floor;
        } else {
            /* CamThink's escape before (POL_RESTORE_FIRST, #46) and after (POL_STICKY, #50) */
            if (!over) {
                sticky_fail = 0;
                if (pol == POL_RESTORE_FIRST) sticky_floor = 0;
            } else if (++sticky_fail >= 30) {
                sticky_fail = 0;
                int next = (sticky_floor ? sticky_floor : 25) + 8;
                if (next > 51) next = 51;
                if (next > sticky_floor) { sticky_floor = next; st->raises++; }
            }
            st->floor = sticky_floor;
        }
    }
}

static void test_ladder_sim(void)
{
    printf("== the QP-floor ladder with a simulated encoder ==\n");
    const uint64_t fps = 30, five_h = 5ull * 3600ull * fps;
    /* CamThink 2026-09-03: a scene whose key frames do not fit 292 KB below QP 32 (600 KB at
     * QP 25), and a rate control that wants QP 20 (still, bits to spare) */
    scene_t heavy = { 600.0, 6.0, 20, 292u * 1024u };

    sim_t a = {0}, b = {0}, c = {0};
    ss_venc_ladder_t l;
    simulate(&a, NULL, POL_RESTORE_FIRST, &heavy, five_h, 10, 51);
    printf("        CamThink before #50 (floor lowered on the first good frame): %llu of %llu frames lost (%.1f%%)\n",
           (unsigned long long)a.lost, (unsigned long long)a.frames, 100.0 * a.lost / a.frames);
    /* every key frame fails 30 times before one gets through at 33, then the floor is dropped
     * again: a second of video lost for every second shown, for as long as the scene lasts */
    CHECK(a.lost * 100 >= a.frames * 45, "the old failure is reproduced: about half of five hours lost");
    simulate(&b, NULL, POL_STICKY, &heavy, five_h, 10, 51);
    printf("        CamThink after #50 (floor held for the session): %llu frames lost, floor %d\n",
           (unsigned long long)b.lost, b.floor);
    CHECK(b.lost == 30 && b.floor == 33, "sticky: 30 frames lost, then 33 for good");

    ss_venc_ladder_init(&l, 25, 10, 30);   /* CamThink's qpMin 10 and the 292 KB buffer: only the ladder changes */
    simulate(&c, &l, POL_NEW, &heavy, five_h, 10, 51);
    printf("        this ladder, same scene and buffer: %llu frames lost (%.4f%%), %u probes, %u failed, floor %d\n",
           (unsigned long long)c.lost, 100.0 * c.lost / c.frames, c.probes, c.failed_probes, c.floor);
    CHECK(c.lost <= 30 + 5ull * c.failed_probes, "lost: the first 30, then at most 5 per failed probe");
    CHECK(c.lost < 120, "under 120 frames in five hours (%llu)", (unsigned long long)c.lost);
    CHECK(c.failed_probes <= 6 + (5 * 60 - 63) / 32 + 1, "probes back off: 1, 2, 4, 8, 16, then every 32 min (%u)", c.failed_probes);
    CHECK(c.longest_lost_run_after_first <= SS_VENC_PROBE_RUN, "after the first rung, never more than 5 frames lost in a row (%u)",
          c.longest_lost_run_after_first);
    CHECK(c.floor == 33 || c.floor == 29, "ends on the floor that works (33) or probing below it (%d)", c.floor);

    /* the same scene with this release's buffer and range: nothing overflows at all */
    sim_t d = {0};
    scene_t heavy_new = heavy;
    heavy_new.buf = ss_venc_out_buffer_bytes(1280, 720) - 64u;
    ss_venc_ladder_init(&l, 25, 18, 30);
    simulate(&d, &l, POL_NEW, &heavy_new, five_h, 18, 40);
    CHECK(d.lost == 0 && d.floor == 0 && d.raises == 0, "with the new buffer: no overflow, the ladder never starts");

    /* the scene gets lighter (lights on): the floor comes all the way back down */
    sim_t e = {0};
    scene_t light = { 100.0, 2.0, 22, 292u * 1024u };
    ss_venc_ladder_init(&l, 25, 18, 30);
    simulate(&e, &l, POL_NEW, &heavy, 10ull * 60ull * fps, 18, 40);   /* 10 minutes heavy */
    uint32_t hold_then = l.hold_s;
    uint64_t start = e.frames;
    simulate(&e, &l, POL_NEW, &light, 3ull * 3600ull * fps, 18, 40);
    double mins = e.floor_zero_at ? (double)(e.floor_zero_at - start) / fps / 60.0 : -1.0;
    printf("        heavy for 10 minutes, then light: floor back to none after %.1f minutes (hold was %lu s)\n",
           mins, (unsigned long)hold_then);
    CHECK(e.floor == 0 && e.floor_zero_at > start, "back to no floor");
    CHECK(mins > 0 && mins <= 4.0 * hold_then / 60.0 + 1.0, "within four holds of the light scene starting");

    /* a scene that fits from QP 29: the floor settles there, probing 25 now and then */
    sim_t f = {0};
    scene_t mid = { 450.0, 4.0, 20, 292u * 1024u };   /* fits from 25 + 6 * log2(450 / 292) = 28.7 */
    ss_venc_ladder_init(&l, 25, 18, 30);
    simulate(&f, &l, POL_NEW, &mid, 24ull * 3600ull * fps, 18, 40);
    printf("        a scene that fits from QP 29, 24 hours: %llu frames lost, %u probes, %u failed, floor %d\n",
           (unsigned long long)f.lost, f.probes, f.failed_probes, f.floor);
    CHECK(f.floor == 29 || f.floor == 25, "settles at 29 (or probing 25) (%d)", f.floor);
    CHECK(f.lost <= 30 + 5ull * f.failed_probes && f.lost < 400, "lost frames bounded (%llu)", (unsigned long long)f.lost);
    CHECK(f.below_good <= 5ull * f.failed_probes + f.probes * 30ull * 1920ull, "below the good floor only while probing");

    /* hardware timeouts on top (the VENC errata, static scenes): the ladder does not move for them */
    ss_venc_ladder_init(&l, 25, 18, 30);
    for (int i = 0; i < 100000; i++) ss_venc_ladder_frame(&l, (i % 7 == 0) ? SS_VENC_FRAME_ERROR : SS_VENC_FRAME_OK);
    CHECK(l.floor == 0 && l.raises == 0 && l.errors > 14000, "one frame in 7 timing out raises nothing");
}

/* ---------- the numbers ---------- */

static void test_stats(void)
{
    printf("== the numbers: sitesentry.video and the log line ==\n");
    ss_venc_stats_t s;
    ss_venc_report_t r;
    uint32_t t = 1000;
    ss_venc_stats_reset(&s, t);
    bool second = false;
    /* 30 frames a second, 8333 bytes each (2 Mbit/s), QP 28 and 29 alternately */
    for (int i = 1; i <= 30; i++) second = ss_venc_stats_frame(&s, t + (uint32_t)(i * 1000 / 30), 8333, (i % 2) ? 28 : 29);
    CHECK(second && s.windows == 1, "a second ended on the 30th frame");
    CHECK(s.fps == 30 && s.kbps == 1999, "30 fps, 1999 kbit/s (%u, %lu)", s.fps, (unsigned long)s.kbps);
    CHECK(s.qp_avg_x10 == 285, "QP average 28.5 (%u)", s.qp_avg_x10);

    memset(&r, 0, sizeof(r));
    r.running = true; r.quality = SS_VIDEO_HD; r.width = 1280; r.height = 720; r.target_kbps = 4000;
    r.qp_min = 18; r.qp_max = 40; r.qp_floor = 0; r.overflows = 2; r.errors = 5;
    ss_venc_report_fill(&s, t + 1500, &r);
    CHECK(r.fresh && r.fps == 30 && r.kbps == 1999 && r.qp_avg_x10 == 285, "fresh half a second later");

    cJSON *st = cJSON_CreateObject();
    ss_venc_report_json(st, &r);
    char *txt = cJSON_PrintUnformatted(st);
    printf("        %s\n", txt);
    CHECK(strcmp(txt, "{\"video\":{\"quality\":\"hd\",\"width\":1280,\"height\":720,\"fps\":30,\"kbps\":1999,"
                      "\"target_kbps\":4000,\"qp_avg\":28.5,\"qp_min\":18,\"qp_max\":40,\"qp_floor\":0,"
                      "\"overflows\":2,\"errors\":5,\"camera_fps\":null,\"camera_lost\":null,\"encode_ms\":0,"
                      "\"p\":{\"frames\":30,\"qp\":28.5,\"qp_blocks\":null,\"kb\":8.3},"
                      "\"i\":{\"qp\":null,\"qp_blocks\":null,\"kb\":null}}}") == 0, "the JSON, exactly");
    cJSON_free(txt);
    cJSON_Delete(st);

    char line[320];
    ss_venc_report_line(&r, line, sizeof(line));
    printf("        %s\n", line);
    CHECK(strcmp(line, "video hd 1280x720 30 fps (camera 0, lost 0) 1999 kbit/s (target 4000) qp avg 28.5, "
                       "p qp 28.5 8333 B, key qp 0 0 B, encode 0.0 ms, range 18 to 40, floor 0, "
                       "overflows 2, other errors 5") == 0, "the log line, exactly");
    CHECK(strchr(line, '\xe2') == NULL, "no dashes or other non-ASCII in the log line");

    /* stale: no second ended in the last 3 s (the encoder is starved) */
    ss_venc_report_fill(&s, t + 1000 + 3001, &r);
    CHECK(!r.fresh && r.fps == 0 && r.kbps == 0, "stale after 3 s");
    st = cJSON_CreateObject();
    ss_venc_report_json(st, &r);
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(st, "video");
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(v, "qp_avg")), "qp_avg null when stale");
    CHECK(cJSON_GetObjectItemCaseSensitive(v, "fps")->valueint == 0 && cJSON_GetObjectItemCaseSensitive(v, "kbps")->valueint == 0,
          "fps and kbps 0 when stale");
    CHECK(cJSON_GetObjectItemCaseSensitive(v, "qp_floor") && cJSON_GetObjectItemCaseSensitive(v, "overflows"),
          "the floor and the counts are still there");
    cJSON_Delete(st);
    ss_venc_report_line(&r, line, sizeof(line));
    CHECK(strstr(line, " 0 fps (camera 0, lost 0) 0 kbit/s") && strstr(line, "qp avg none"), "stale log line: %s", line);

    /* nothing while the encoder is stopped */
    r.running = false;
    st = cJSON_CreateObject();
    ss_venc_report_json(st, &r);
    CHECK(cJSON_GetObjectItemCaseSensitive(st, "video") == NULL, "no video object while stopped");
    cJSON_Delete(st);
    ss_venc_report_line(&r, line, sizeof(line));
    CHECK(strcmp(line, "video off") == 0, "log line while stopped");

    /* failures still end the second; a second with only failures has 0 fps and is not fresh */
    ss_venc_stats_reset(&s, 0);
    for (int i = 1; i <= 29; i++) ss_venc_stats_fail(&s, (uint32_t)(i * 33));
    CHECK(!s.have, "under a second: nothing yet");
    CHECK(ss_venc_stats_fail(&s, 1000) && s.have && s.fps == 0 && s.kbps == 0, "a second of failures: 0 fps");
    ss_venc_report_fill(&s, 1100, &r);
    CHECK(!r.fresh, "a second with no frames is not fresh (qp_avg null)");

    /* the millisecond tick wraps (osKernelGetTickCount, every 49.7 days) */
    ss_venc_stats_reset(&s, 0xFFFFFE00u);
    for (int i = 1; i <= 30; i++) second = ss_venc_stats_frame(&s, 0xFFFFFE00u + (uint32_t)(i * 1000 / 30), 16666, 31);
    CHECK(second && s.fps == 30 && s.kbps == 3999 && s.qp_avg_x10 == 310, "across the wrap: 30 fps, 3999 kbit/s, QP 31.0");
    ss_venc_report_fill(&s, 0x00000400u, &r);
    CHECK(r.fresh, "fresh across the wrap");

    /* a slow second (the encoder fell behind): the rate is per real time */
    ss_venc_stats_reset(&s, 0);
    for (int i = 1; i <= 15; i++) ss_venc_stats_frame(&s, (uint32_t)(i * 66), 20000, 30);
    ss_venc_stats_frame(&s, 2000, 20000, 30);
    CHECK(s.fps == 8 && s.kbps == 1280, "16 frames over 2 s: 8 fps, 1280 kbit/s (%u, %lu)", s.fps, (unsigned long)s.kbps);
}

/* ---------- 9021: the rate control's clock ---------- */

static void test_clock(void)
{
    printf("== the rate control's clock: real time between frames ==\n");
    ss_venc_clock_t c;
    ss_venc_clock_reset(&c);
    CHECK(ss_venc_clock_ticks(&c, 5000, 30) == 0, "the first frame after a start gets 0");
    /* 30 real frames a second: one tick each, on average exactly 30 a second */
    uint32_t sum = 0, t = 5000;
    for (int i = 1; i <= 300; i++) sum += ss_venc_clock_ticks(&c, 5000 + (uint32_t)(i * 1000 / 30), 30);
    CHECK(sum == 300, "30 fps for 10 s: 300 ticks (%lu)", (unsigned long)sum);
    /* 9 real frames a second (the 9020 hd measurement): still 30 ticks a second, so the rate
       control's budget for a second of video is the bitrate, not a third of it */
    ss_venc_clock_reset(&c);
    t = 0;
    ss_venc_clock_ticks(&c, t, 30);
    sum = 0;
    for (int i = 1; i <= 90; i++) sum += ss_venc_clock_ticks(&c, (uint32_t)(i * 1000 / 9), 30);
    CHECK(sum == 300, "9 fps for 10 s: 300 ticks, not 90 (%lu)", (unsigned long)sum);
    CHECK(c.rem < 1000u, "the remainder stays under a tick");
    /* what that does to the per frame budget at 9 fps in hd: bitrate x ticks / 30 */
    uint32_t per_frame_old = 4000000u / 30u, per_frame_new = (uint32_t)((uint64_t)4000000u * sum / 30u / 90u);
    CHECK(per_frame_old == 133333u && per_frame_new == 444444u,
          "hd at 9 fps: 444 kbit a frame instead of 133 (%lu)", (unsigned long)per_frame_new);
    /* a long gap counts as 250 ms */
    ss_venc_clock_reset(&c);
    ss_venc_clock_ticks(&c, 1000, 30);
    CHECK(ss_venc_clock_ticks(&c, 61000, 30) == 7, "a minute's stall counts as 250 ms (7 ticks, 0.5 kept)");
    CHECK(ss_venc_clock_ticks(&c, 61017, 30) == 1, "then 17 ms plus the kept half: 1 tick");
    /* frames closer than a tick: 0 now, the time is kept */
    ss_venc_clock_reset(&c);
    ss_venc_clock_ticks(&c, 0, 30);
    CHECK(ss_venc_clock_ticks(&c, 10, 30) == 0 && ss_venc_clock_ticks(&c, 20, 30) == 0 &&
          ss_venc_clock_ticks(&c, 34, 30) == 1, "10, 10 and 14 ms: one tick at 34 ms");
    /* the tick wraps */
    ss_venc_clock_reset(&c);
    ss_venc_clock_ticks(&c, 0xFFFFFFF0u, 30);
    CHECK(ss_venc_clock_ticks(&c, 0x00000060u, 30) == 3, "across the wrap: 112 ms is 3 ticks");
    CHECK(ss_venc_clock_ticks(NULL, 1, 30) == 0 && ss_venc_clock_ticks(&c, 1, 0) == 0, "nonsense gives 0");
}

static void test_frame_types(void)
{
    printf("== qp per frame type, encode time and the camera's count ==\n");
    ss_venc_stats_t s;
    ss_venc_report_t r;
    ss_venc_stats_reset(&s, 0);
    ss_venc_stats_camera(&s, 1000, 10);   /* a snapshot before any second: nothing yet */
    CHECK(!s.cam_have, "a first camera count is only a snapshot");
    /* one second: a key frame (QP 36, blocks 37.5, 60000 bytes) and 9 P frames (QP 40, 30000) */
    ss_venc_frame_info_t k = { .bytes = 60000, .qp = 36, .qp_blocks_x10 = 375, .intra = true, .enc_us = 19000 };
    ss_venc_stats_frame_info(&s, 100, &k);
    bool second = false;
    for (int i = 1; i <= 9; i++) {
        ss_venc_frame_info_t p = { .bytes = 30000, .qp = 40, .qp_blocks_x10 = (uint16_t)(i % 2 ? 400 : 410), .enc_us = 15000 };
        second = ss_venc_stats_frame_info(&s, (uint32_t)(100 + i * 100), &p);
    }
    CHECK(second && s.fps == 10, "10 frames in the second (%u)", s.fps);
    CHECK(s.p_frames == 9 && s.p_bytes == 30000 && s.p_qp_x10 == 400, "P: 9 frames, 30000 bytes, QP 40.0");
    CHECK(s.p_qpb_x10 == 404, "P blocks QP 40.4 (%u)", s.p_qpb_x10);
    CHECK(s.i_have && s.i_bytes == 60000 && s.i_qp == 36 && s.i_qpb_x10 == 375, "the last key frame");
    CHECK(s.enc_ms_x10 == 154, "encode 15.4 ms on average (%u)", s.enc_ms_x10);
    CHECK(s.qp_avg_x10 == 396, "qp_avg over all frames 39.6 (%u)", s.qp_avg_x10);
    /* the camera: 30 frames from the sensor in that second, 20 written over */
    ss_venc_stats_camera(&s, 1030, 30);
    CHECK(s.cam_have && s.cam_fps == 30 && s.cam_lost == 20, "camera 30 fps, 20 lost (%u, %u)", s.cam_fps, s.cam_lost);

    memset(&r, 0, sizeof(r));
    r.running = true; r.quality = SS_VIDEO_HD; r.width = 1280; r.height = 720; r.target_kbps = 4000;
    r.qp_min = 18; r.qp_max = 40;
    ss_venc_report_fill(&s, 1100, &r);
    cJSON *st = cJSON_CreateObject();
    ss_venc_report_json(st, &r);
    char *txt = cJSON_PrintUnformatted(st);
    printf("        %s\n", txt);
    CHECK(strstr(txt, "\"camera_fps\":30,\"camera_lost\":20,\"encode_ms\":15.4,"
                      "\"p\":{\"frames\":9,\"qp\":40,\"qp_blocks\":40.4,\"kb\":30},"
                      "\"i\":{\"qp\":36,\"qp_blocks\":37.5,\"kb\":60}") != NULL, "the new JSON fields");
    cJSON_free(txt);
    cJSON_Delete(st);

    /* the next second has no key frame: the last one is still reported */
    for (int i = 1; i <= 10; i++) {
        ss_venc_frame_info_t p = { .bytes = 20000, .qp = 35, .enc_us = 14000 };
        second = ss_venc_stats_frame_info(&s, (uint32_t)(1000 + i * 100), &p);
    }
    CHECK(second && s.p_frames == 10 && s.p_qpb_x10 == 0 && s.i_qp == 36, "P only: blocks QP unknown, key frame kept");
    ss_venc_stats_camera(&s, 1060, 30);
    CHECK(s.cam_fps == 30 && s.cam_lost == 0, "camera 30 fps, none lost");
    ss_venc_report_fill(&s, 2100, &r);
    st = cJSON_CreateObject();
    ss_venc_report_json(st, &r);
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(st, "video");
    const cJSON *p = cJSON_GetObjectItemCaseSensitive(v, "p");
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(p, "qp_blocks")), "unknown blocks QP is null");
    cJSON_Delete(st);

    /* stale: everything new is null */
    ss_venc_report_fill(&s, 9000, &r);
    st = cJSON_CreateObject();
    ss_venc_report_json(st, &r);
    v = cJSON_GetObjectItemCaseSensitive(st, "video");
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(v, "camera_fps")) &&
          cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(v, "encode_ms")) &&
          cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(v, "i"), "qp")),
          "stale: camera_fps, encode_ms and the key frame are null");
    cJSON_Delete(st);
    /* the camera count wraps */
    ss_venc_stats_reset(&s, 0);
    ss_venc_stats_camera(&s, 0xFFFFFFF0u, 0);
    for (int i = 1; i <= 30; i++) ss_venc_stats_frame(&s, (uint32_t)(i * 1000 / 30), 1000, 30);
    ss_venc_stats_camera(&s, 0x0000000Eu, 0);
    CHECK(s.cam_fps == 30, "the camera count across the wrap (%u)", s.cam_fps);
}

int main(void)
{
    test_set_video();
    test_profiles();
    test_buffer();
    test_ladder_steps();
    test_ladder_sim();
    test_stats();
    test_clock();
    test_frame_types();
    if (failures) {
        printf("%d of %d video quality checks FAILED\n", failures, checks);
        return 1;
    }
    printf("All %d video quality checks passed\n", checks);
    return 0;
}
