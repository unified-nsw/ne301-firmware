/*
 * SiteSentry fork: host-side tests for image colour and exposure (us-v4.3.1-11): set_image, the
 * presets matched to the white balance profiles of the tuning the camera really uses, the copy kept
 * in NVS, the setting applied to the tuning, sitesentry.image and the log line.
 *
 * Built against ST's own ISP header (isp_core.h, through isp_shim/ for the two board headers) and
 * the tuning tables cut out of the repository by the Makefile:
 *   build/iq_camera.inc   Appli/Core/Inc/isp_param_conf.h, ISP_IQParamCacheInit_IMX335 (the camera's)
 *   build/iq_st_judge.inc, build/iq_st_minilbox.inc   ST's two IMX335 reference tunings
 * and linked with ST's own automatic white balance (isp_awb_algo.c) and exposure control
 * (isp_ae_algo.c), unchanged, so the two findings in docs/SITESENTRY.md ("Image colour and
 * exposure (9011)") are shown by ST's code on the camera's numbers:
 *   1. ISP_AWB_Init refuses the camera's tuning (ISP_ERR_AWB): the automatic white balance never
 *      starts, so no white balance is applied at all.
 *   2. the exposure control never sets an exposure longer than one frame at 30 fps.
 * us-v4.3.1-12: wb auto now gives the automatic white balance only the measured profiles
 * (A, TL84, D50), which ST's ISP_AWB_Init accepts; the presets and the custom tuning are as in 9011.
 * awb_test.c runs ST's algorithm frame by frame on it. Not part of the firmware.
 */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "ss_image.h"
#include "ss_image_isp.h"
#include "ss_proto.h"
#include "isp_services.h"
#include "isp_awb_algo.h"
#include "isp_ae_algo.h"

#include "iq_camera.inc"
#include "iq_st_judge.inc"
#include "iq_st_minilbox.inc"

static int failures = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("  FAIL  "); printf(__VA_ARGS__); printf("  (line %d)\n", __LINE__); } } while (0)

/* ---------- ST's exposure control needs the ISP's tuning cache: the one function it calls ---------- */

static ISP_IQParamTypeDef g_iq_cache;
ISP_IQParamTypeDef *ISP_SVC_IQParam_Get(ISP_HandleTypeDef *hIsp)
{
    (void)hIsp;
    return &g_iq_cache;
}

/* ---------- set_image ---------- */

static bool parse_cmd(const char *json, ss_command_t *c)
{
    cJSON *o = cJSON_Parse(json);
    bool ok = ss_parse_command(o, c);
    cJSON_Delete(o);
    return ok;
}

static void refused(const char *json, const char *why, int line)
{
    ss_command_t c;
    bool ok = parse_cmd(json, &c);
    checks++;
    if (!(ok && c.type == SS_CMD_SET_IMAGE && !c.valid && strcmp(c.reason, why) == 0)) {
        failures++;
        printf("  FAIL  refused %s: got \"%s\", want \"%s\"  (line %d)\n", json, c.reason, why, line);
    }
}
#define REFUSED(json, why) refused(json, why, __LINE__)

static void test_set_image(void)
{
    printf("== set_image: reading the command ==\n");
    ss_command_t c;

    const char *wbs[] = { "auto", "warm", "office", "neutral", "daylight" };
    for (int i = 0; i < 5; i++) {
        char j[128];
        snprintf(j, sizeof(j), "{\"id\":\"w%d\",\"type\":\"set_image\",\"wb\":\"%s\"}", i, wbs[i]);
        CHECK(parse_cmd(j, &c) && c.valid && c.type == SS_CMD_SET_IMAGE && c.u.image.has_wb &&
              c.u.image.wb == (ss_wb_t)i && !c.u.image.has_flicker && !c.u.image.has_scene, "wb %s alone", wbs[i]);
        CHECK(strcmp(ss_wb_name((ss_wb_t)i), wbs[i]) == 0, "name of %s", wbs[i]);
    }
    const char *afs[] = { "off", "50", "60" };
    const uint32_t hz[] = { 0, 50, 60 };
    for (int i = 0; i < 3; i++) {
        char j[128];
        snprintf(j, sizeof(j), "{\"id\":\"f%d\",\"type\":\"set_image\",\"anti_flicker\":\"%s\"}", i, afs[i]);
        CHECK(parse_cmd(j, &c) && c.valid && c.u.image.has_flicker && c.u.image.flicker == (ss_flicker_t)i &&
              !c.u.image.has_wb && !c.u.image.has_scene, "anti_flicker %s alone", afs[i]);
        CHECK(ss_flicker_hz((ss_flicker_t)i) == hz[i] && strcmp(ss_flicker_name((ss_flicker_t)i), afs[i]) == 0,
              "anti_flicker %s is %u Hz", afs[i], (unsigned)hz[i]);
    }
    CHECK(parse_cmd("{\"id\":\"s1\",\"type\":\"set_image\",\"scene\":\"indoor\"}", &c) && c.valid &&
          c.u.image.has_scene && c.u.image.scene == SS_SCENE_INDOOR && (int)c.u.image.scene == 1 &&
          !c.u.image.has_wb && !c.u.image.has_flicker, "scene indoor alone, isp_mode 1");
    CHECK(parse_cmd("{\"id\":\"s2\",\"type\":\"set_image\",\"scene\":\"outdoor\"}", &c) && c.valid &&
          c.u.image.has_scene && c.u.image.scene == SS_SCENE_OUTDOOR && (int)c.u.image.scene == 0,
          "scene outdoor alone, isp_mode 0");
    CHECK(parse_cmd("{\"id\":\"a\",\"type\":\"set_image\",\"wb\":\"office\",\"anti_flicker\":\"50\",\"scene\":\"indoor\"}", &c) &&
          c.valid && c.u.image.has_wb && c.u.image.has_flicker && c.u.image.has_scene && c.u.image.wb == SS_WB_OFFICE &&
          c.u.image.flicker == SS_FLICKER_50 && c.u.image.scene == SS_SCENE_INDOOR, "all three together");
    CHECK(parse_cmd("{\"id\":\"x\",\"type\":\"set_image\",\"wb\":\"warm\",\"extra\":1}", &c) && c.valid,
          "an unknown extra field is ignored, as for the other commands");

    REFUSED("{\"id\":\"b\",\"type\":\"set_image\"}", SS_IMAGE_WHY_EMPTY);
    REFUSED("{\"id\":\"b\",\"type\":\"set_image\",\"other\":true}", SS_IMAGE_WHY_EMPTY);
    const char *bad_wb[] = { "null", "\"\"", "\"Auto\"", "\"OFFICE\"", "\"office \"", "\" warm\"", "\"cool\"",
                             "\"fluorescent\"", "\"4000\"", "4000", "true", "[\"office\"]", "{\"v\":\"office\"}",
                             "\"A\"", "\"TL84\"", "\"D65\"" };
    for (size_t i = 0; i < sizeof(bad_wb) / sizeof(bad_wb[0]); i++) {
        char j[160];
        snprintf(j, sizeof(j), "{\"id\":\"b\",\"type\":\"set_image\",\"wb\":%s}", bad_wb[i]);
        REFUSED(j, SS_IMAGE_WHY_WB);
    }
    const char *bad_af[] = { "null", "\"\"", "50", "60", "0", "false", "true", "\"Off\"", "\"50Hz\"", "\"50 \"",
                             "\"100\"", "\"auto\"", "[\"50\"]" };
    for (size_t i = 0; i < sizeof(bad_af) / sizeof(bad_af[0]); i++) {
        char j[160];
        snprintf(j, sizeof(j), "{\"id\":\"b\",\"type\":\"set_image\",\"anti_flicker\":%s}", bad_af[i]);
        REFUSED(j, SS_IMAGE_WHY_FLICKER);
    }
    const char *bad_sc[] = { "null", "\"\"", "\"Indoor\"", "\"custom\"", "0", "1", "255", "\"night\"", "[\"indoor\"]" };
    for (size_t i = 0; i < sizeof(bad_sc) / sizeof(bad_sc[0]); i++) {
        char j[160];
        snprintf(j, sizeof(j), "{\"id\":\"b\",\"type\":\"set_image\",\"scene\":%s}", bad_sc[i]);
        REFUSED(j, SS_IMAGE_WHY_SCENE);
    }
    const char *mx[] = { "\"smooth\"", "\"auto\"", "null", "33", "\"\"" };
    for (size_t i = 0; i < sizeof(mx) / sizeof(mx[0]); i++) {
        char j[160];
        snprintf(j, sizeof(j), "{\"id\":\"b\",\"type\":\"set_image\",\"wb\":\"office\",\"max_exposure\":%s}", mx[i]);
        REFUSED(j, SS_IMAGE_WHY_MAX_EXPOSURE);
    }
    REFUSED("{\"id\":\"b\",\"type\":\"set_image\",\"max_exposure\":\"smooth\"}", SS_IMAGE_WHY_MAX_EXPOSURE);
    /* all or nothing: one bad field refuses the lot */
    CHECK(parse_cmd("{\"id\":\"b\",\"type\":\"set_image\",\"wb\":\"office\",\"anti_flicker\":\"55\"}", &c) &&
          !c.valid && strcmp(c.reason, SS_IMAGE_WHY_FLICKER) == 0, "a good wb with a bad anti_flicker: refused whole");
    CHECK(!parse_cmd("{\"type\":\"set_image\",\"wb\":\"office\"}", &c), "no id: skipped (cannot be acked)");
    CHECK(parse_cmd("{\"id\":\"b\",\"type\":\"set_images\",\"wb\":\"office\"}", &c) && !c.valid &&
          strcmp(c.reason, "unknown command") == 0, "a near miss of the name is an unknown command");

    const char *whys[] = { SS_IMAGE_WHY_NOT_OBJECT, SS_IMAGE_WHY_EMPTY, SS_IMAGE_WHY_WB, SS_IMAGE_WHY_FLICKER,
                           SS_IMAGE_WHY_SCENE, SS_IMAGE_WHY_MAX_EXPOSURE, SS_IMAGE_WHY_CUSTOM, SS_IMAGE_WHY_NO_PROFILE,
                           SS_IMAGE_WHY_READ, SS_IMAGE_WHY_SAVE, SS_IMAGE_WHY_SCENE_FAILED };
    for (size_t i = 0; i < sizeof(whys) / sizeof(whys[0]); i++) {
        CHECK(strlen(whys[i]) < SS_REASON_LEN, "reason fits the ledger untruncated: %s", whys[i]);
        CHECK(strstr(whys[i], "\xe2\x80\x94") == NULL && strstr(whys[i], "\xe2\x80\x93") == NULL, "no dashes: %s", whys[i]);
    }

    const char *reply = "{\"ok\":true,\"commands\":[{\"id\":\"a\",\"type\":\"report_health\"},"
                        "{\"id\":\"b\",\"type\":\"set_image\",\"wb\":\"daylight\",\"anti_flicker\":\"off\"}]}";
    ss_command_t cmds[4];
    int n = ss_parse_reply(reply, strlen(reply), cmds, 4);
    CHECK(n == 2 && cmds[1].type == SS_CMD_SET_IMAGE && cmds[1].valid && cmds[1].u.image.wb == SS_WB_DAYLIGHT &&
          cmds[1].u.image.flicker == SS_FLICKER_OFF, "in a reply");

    char why[SS_REASON_LEN];
    ss_image_cmd_t ic;
    cJSON *o = cJSON_Parse("[]");
    CHECK(!ss_parse_image(o, &ic, why, sizeof(why)) && strcmp(why, SS_IMAGE_WHY_NOT_OBJECT) == 0, "not an object");
    cJSON_Delete(o);

    ss_isp_mode_name(0);
    CHECK(strcmp(ss_isp_mode_name(0), "outdoor") == 0 && strcmp(ss_isp_mode_name(1), "indoor") == 0 &&
          strcmp(ss_isp_mode_name(255), "custom") == 0 && strcmp(ss_isp_mode_name(7), "unknown") == 0, "isp_mode names");
}

/* ---------- partial update and the copy in NVS ---------- */

static void test_saved(void)
{
    printf("== set_image: partial update and the copy kept in NVS ==\n");
    ss_image_cfg_t cfg, back;
    ss_image_defaults(&cfg);
    CHECK(cfg.wb == SS_WB_AUTO && !cfg.wb_set && cfg.flicker == SS_FLICKER_50 && !cfg.flicker_set,
          "never set: wb auto (as stock), anti_flicker 50 (Australia)");

    char buf[SS_IMAGE_SAVED_MAX];
    CHECK(ss_image_saved_format(&cfg, buf, sizeof(buf)) == 0 && buf[0] == '\0', "nothing set: nothing kept");
    CHECK(ss_image_saved_parse("", &back) && !back.wb_set && !back.flicker_set && back.flicker == SS_FLICKER_50,
          "an empty copy reads as never set");
    CHECK(ss_image_saved_parse(NULL, &back) && back.flicker == SS_FLICKER_50, "no copy reads as never set");

    ss_image_cmd_t cmd = { .has_wb = true, .wb = SS_WB_OFFICE };
    ss_image_merge(&cfg, &cmd);
    CHECK(cfg.wb == SS_WB_OFFICE && cfg.wb_set && !cfg.flicker_set && cfg.flicker == SS_FLICKER_50,
          "wb alone leaves anti_flicker at its default and unset");
    CHECK(ss_image_saved_format(&cfg, buf, sizeof(buf)) > 0 && strcmp(buf, "wb=office") == 0, "kept: %s", buf);
    memset(&cmd, 0, sizeof(cmd));
    cmd.has_flicker = true; cmd.flicker = SS_FLICKER_OFF;
    ss_image_merge(&cfg, &cmd);
    CHECK(cfg.wb == SS_WB_OFFICE && cfg.flicker == SS_FLICKER_OFF && cfg.flicker_set,
          "anti_flicker alone keeps the wb");
    CHECK(ss_image_saved_format(&cfg, buf, sizeof(buf)) > 0 && strcmp(buf, "wb=office;anti_flicker=off") == 0, "kept: %s", buf);
    memset(&cmd, 0, sizeof(cmd));
    cmd.has_scene = true; cmd.scene = SS_SCENE_OUTDOOR;
    ss_image_cfg_t before = cfg;
    ss_image_merge(&cfg, &cmd);
    CHECK(memcmp(&before, &cfg, sizeof(cfg)) == 0, "scene alone changes neither (it is the stock isp_mode)");

    /* every combination round trips */
    int rt = 0;
    for (int w = -1; w < SS_WB_COUNT; w++) {
        for (int f = -1; f < 3; f++) {
            ss_image_defaults(&cfg);
            if (w >= 0) { cfg.wb = (ss_wb_t)w; cfg.wb_set = true; }
            if (f >= 0) { cfg.flicker = (ss_flicker_t)f; cfg.flicker_set = true; }
            size_t len = ss_image_saved_format(&cfg, buf, sizeof(buf));
            bool ok = ss_image_saved_parse(buf, &back);
            CHECK(ok && memcmp(&cfg, &back, sizeof(cfg)) == 0 && (len > 0 || (w < 0 && f < 0)),
                  "round trip wb %d flicker %d: \"%s\"", w, f, buf);
            CHECK(len < sizeof(buf), "fits the NVS value");
            rt++;
        }
    }
    CHECK(rt == 24, "24 combinations");

    /* damaged copies: what can be read counts, the rest is the default */
    CHECK(!ss_image_saved_parse("wb=sunny;anti_flicker=60", &back) && !back.wb_set && back.wb == SS_WB_AUTO &&
          back.flicker_set && back.flicker == SS_FLICKER_60, "a bad wb keeps the good anti_flicker");
    CHECK(!ss_image_saved_parse("wb=warm;anti_flicker=55", &back) && back.wb_set && back.wb == SS_WB_WARM &&
          !back.flicker_set && back.flicker == SS_FLICKER_50, "a bad anti_flicker falls back to 50");
    CHECK(!ss_image_saved_parse("garbage", &back) && !back.wb_set && !back.flicker_set, "garbage reads as never set");
    CHECK(!ss_image_saved_parse("max=1;wb=neutral", &back) && back.wb == SS_WB_NEUTRAL, "an unknown field is skipped");
    CHECK(ss_image_saved_parse("wb=daylight;", &back) && back.wb == SS_WB_DAYLIGHT, "a trailing separator is fine");
    CHECK(!ss_image_saved_parse("wb=xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx", &back) && !back.wb_set,
          "an over-long field is skipped");
    char tiny[6];
    ss_image_defaults(&cfg); cfg.wb_set = true; cfg.wb = SS_WB_DAYLIGHT;
    CHECK(ss_image_saved_format(&cfg, tiny, sizeof(tiny)) == 0 && tiny[0] == '\0', "too small a buffer gives nothing");
}

/* ---------- the tunings ---------- */

static const char *label(const ISP_IQParamTypeDef *iq, int p)
{
    return p < 0 ? "(none)" : iq->AWBAlgo.label[p];
}

static void test_profiles(void)
{
    printf("== the presets on the camera's IMX335 tuning (Appli/Core/Inc/isp_param_conf.h) ==\n");
    const ISP_IQParamTypeDef *iq = &ISP_IQParamCacheInit_IMX335;
    /* the table as the build uses it */
    CHECK(iq->AWBAlgo.enable == 1, "automatic white balance is on in the tuning");
    const char *labels[] = { "A", "TL84", "D50", "D65" };
    const uint32_t temps[] = { 2856, 4000, 5000, 6500 };
    for (int i = 0; i < 4; i++) {
        CHECK(strcmp(iq->AWBAlgo.label[i], labels[i]) == 0 && iq->AWBAlgo.referenceColorTemp[i] == temps[i],
              "profile %d is %s %u K", i, labels[i], (unsigned)temps[i]);
    }
    CHECK(iq->AWBAlgo.referenceColorTemp[4] == 0, "the fifth slot is free");
    CHECK(iq->AECAlgo.antiFlickerFreq == ANTIFLICKER_NONE, "the tuning has no anti-flicker (CamThink's)");

    const ss_wb_t wb[] = { SS_WB_WARM, SS_WB_OFFICE, SS_WB_NEUTRAL, SS_WB_DAYLIGHT };
    for (int i = 0; i < 4; i++) {
        int p = ss_image_iq_pick_profile(iq, wb[i]);
        CHECK(p == i, "%s uses %s (%u K, wanted about %u K)", ss_wb_name(wb[i]), label(iq, p),
              p >= 0 ? (unsigned)iq->AWBAlgo.referenceColorTemp[p] : 0u, (unsigned)ss_wb_target_k(wb[i]));
    }
    CHECK(ss_image_iq_pick_profile(iq, SS_WB_AUTO) == -1, "auto picks no profile");
    /* the D50 and D65 profiles share a colour matrix; only their gains differ */
    CHECK(memcmp(iq->AWBAlgo.coeff[2], iq->AWBAlgo.coeff[3], sizeof(iq->AWBAlgo.coeff[2])) == 0 &&
          iq->AWBAlgo.ispGainB[2] != iq->AWBAlgo.ispGainB[3], "D50 and D65: one matrix, two sets of gains");

    printf("== the presets on ST's two IMX335 reference tunings (three profiles each) ==\n");
    const ISP_IQParamTypeDef *j = &IQ_ST_JUDGE, *m = &IQ_ST_MINILBOX;
    /* JudgeII: 2810, 4015, 6650 K. MiniLBox: 2665, 3750, 6140 K */
    CHECK(ss_image_iq_pick_profile(j, SS_WB_WARM) == 0 && ss_image_iq_pick_profile(j, SS_WB_OFFICE) == 1 &&
          ss_image_iq_pick_profile(j, SS_WB_NEUTRAL) == 1 && ss_image_iq_pick_profile(j, SS_WB_DAYLIGHT) == 2,
          "JudgeII: warm A, office TL84, neutral TL84 (4015 is nearer 5000 than 6650), daylight DAY");
    CHECK(ss_image_iq_pick_profile(m, SS_WB_WARM) == 0 && ss_image_iq_pick_profile(m, SS_WB_OFFICE) == 1 &&
          ss_image_iq_pick_profile(m, SS_WB_NEUTRAL) == 2 && ss_image_iq_pick_profile(m, SS_WB_DAYLIGHT) == 2,
          "MiniLBox: warm A, office TL84, neutral D65 (6140 is nearer 5000 than 3750), daylight D65");

    /* the rules themselves */
    uint32_t t[5] = { 3000, 5000, 0, 6500, 0 }, g[5] = { 1, 1, 1, 1, 1 }, z[5] = { 1, 0, 1, 1, 1 };
    CHECK(ss_image_pick_profile(t, g, g, g, SS_WB_DAYLIGHT) == 1, "the list ends at the first free slot");
    CHECK(ss_image_pick_profile(t, z, g, g, SS_WB_DAYLIGHT) == 0, "a profile with no gains is skipped");
    uint32_t tie[5] = { 3500, 4500, 0, 0, 0 };
    CHECK(ss_image_pick_profile(tie, g, g, g, SS_WB_OFFICE) == 0, "a tie goes to the first");
    uint32_t none[5] = { 0 };
    CHECK(ss_image_pick_profile(none, g, g, g, SS_WB_OFFICE) == -1, "no profiles: none");
}

static void test_awb_check(void)
{
    printf("== why automatic white balance never starts: ST's ISP_AWB_Init on the camera's tuning ==\n");
    ISP_AWBAlgoTypeDef a = ISP_IQParamCacheInit_IMX335.AWBAlgo;
    ISP_StatusTypeDef st = ISP_AWB_Init(&a);
    CHECK(st == ISP_ERR_AWB, "ST's own code refuses the camera's tuning (got %d, ISP_ERR_AWB is %d)", st, ISP_ERR_AWB);
    char why[64];
    CHECK(!ss_image_iq_awb_check(&ISP_IQParamCacheInit_IMX335, why, sizeof(why)) &&
          strcmp(why, "profile D65 (6500 K) has no reference colour") == 0, "the fork's check says why: %s", why);

    /* the check agrees with ST's on ST's own tables (both start) */
    a = IQ_ST_JUDGE.AWBAlgo;
    CHECK(ISP_AWB_Init(&a) == ISP_OK && ss_image_iq_awb_check(&IQ_ST_JUDGE, why, sizeof(why)), "JudgeII starts");
    a = IQ_ST_MINILBOX.AWBAlgo;
    CHECK(ISP_AWB_Init(&a) == ISP_OK && ss_image_iq_awb_check(&IQ_ST_MINILBOX, why, sizeof(why)), "MiniLBox starts");

    /* and on changed copies */
    ISP_IQParamTypeDef iq = ISP_IQParamCacheInit_IMX335;
    iq.AWBAlgo.referenceColorTemp[3] = 0;   /* end the list at D50: the proposal in docs/SITESENTRY.md */
    a = iq.AWBAlgo;
    CHECK(ISP_AWB_Init(&a) == ISP_OK && ss_image_iq_awb_check(&iq, why, sizeof(why)),
          "ending the list at D50 (no tuning number changed) lets it start");
    iq = ISP_IQParamCacheInit_IMX335;
    iq.AWBAlgo.referenceRGB[1][2] = 60;     /* TL84 bluer than D50: out of order */
    iq.AWBAlgo.referenceColorTemp[3] = 0;
    a = iq.AWBAlgo;
    CHECK(ISP_AWB_Init(&a) == ISP_ERR_AWB && !ss_image_iq_awb_check(&iq, why, sizeof(why)) &&
          strcmp(why, "profiles 1 and 2 are not in colour order") == 0, "out of order: both refuse (%s)", why);
    memset(&iq.AWBAlgo, 0, sizeof(iq.AWBAlgo));
    CHECK(!ss_image_iq_awb_check(&iq, why, sizeof(why)) && strcmp(why, "the tuning has no white balance profiles") == 0,
          "no profiles: %s", why);

    /* what the automatic white balance would choose if it could start (the proposal's evidence):
     * the scene's red to blue ratio, from the statistics before the ISP's gains, placed between the
     * profiles' reference colours. A scene lit like the TL84 reference lands on TL84 (4000 K), not
     * on A: when it runs, it does not pick the incandescent profile for 4000 K light. */
    iq = ISP_IQParamCacheInit_IMX335;
    iq.AWBAlgo.referenceColorTemp[3] = 0;
    a = iq.AWBAlgo;
    ISP_AWB_Init(&a);
    struct { uint8_t r, g, b; uint32_t want; } sc[] = {
        { 61, 66, 27, 2856 }, { 49, 65, 34, 4000 }, { 39, 66, 42, 5000 }, { 30, 66, 50, 5000 }, { 70, 66, 25, 2856 },
    };
    for (size_t i = 0; i < sizeof(sc) / sizeof(sc[0]); i++) {
        ISP_StatisticsTypeDef s = { 0 };
        s.averageR = sc[i].r; s.averageG = sc[i].g; s.averageB = sc[i].b;
        ISP_ColorConvTypeDef cc; ISP_ISPGainTypeDef gn; uint32_t temp = 0;
        CHECK(ISP_AWB_GetConfig(&s, &cc, &gn, &temp) == ISP_OK && temp == sc[i].want,
              "R %u G %u B %u: %u K (want %u)", sc[i].r, sc[i].g, sc[i].b, (unsigned)temp, (unsigned)sc[i].want);
    }
    {
        ISP_StatisticsTypeDef s = { 0 };
        s.averageR = 55; s.averageG = 66; s.averageB = 30;   /* between A and TL84 */
        ISP_ColorConvTypeDef cc; ISP_ISPGainTypeDef gn; uint32_t temp = 0;
        ISP_AWB_GetConfig(&s, &cc, &gn, &temp);
        CHECK(temp > 2856 && temp < 4000, "between A and TL84 it blends: %u K", (unsigned)temp);
    }
}

static void test_overlay(void)
{
    printf("== a setting applied to the tuning ==\n");
    const ss_wb_t wb[] = { SS_WB_WARM, SS_WB_OFFICE, SS_WB_NEUTRAL, SS_WB_DAYLIGHT };
    const ss_flicker_t fl[] = { SS_FLICKER_OFF, SS_FLICKER_50, SS_FLICKER_60 };
    for (int i = 0; i < 4; i++) {
        for (int f = 0; f < 3; f++) {
            ISP_IQParamTypeDef iq = ISP_IQParamCacheInit_IMX335;
            ss_image_cfg_t cfg; ss_image_defaults(&cfg);
            cfg.wb = wb[i]; cfg.wb_set = true; cfg.flicker = fl[f]; cfg.flicker_set = true;
            int p = ss_image_overlay_iq(&iq, &cfg);
            const ISP_AWBAlgoTypeDef *a = &ISP_IQParamCacheInit_IMX335.AWBAlgo;
            CHECK(p == i && iq.AWBAlgo.enable == 0 && iq.ispGainStatic.enable == 1 &&
                  iq.ispGainStatic.ispGainR == a->ispGainR[i] && iq.ispGainStatic.ispGainG == a->ispGainG[i] &&
                  iq.ispGainStatic.ispGainB == a->ispGainB[i] && iq.colorConvStatic.enable == 1 &&
                  memcmp(iq.colorConvStatic.coeff, a->coeff[i], sizeof(a->coeff[i])) == 0,
                  "%s: automatic off, %s's gains and matrix fixed", ss_wb_name(wb[i]), a->label[i]);
            CHECK((uint32_t)iq.AECAlgo.antiFlickerFreq == ss_flicker_hz(fl[f]), "anti_flicker %s", ss_flicker_name(fl[f]));
            CHECK(ss_image_iq_manual_profile(&iq) == i, "read back as %s", a->label[i]);
            /* nothing else in the tuning moves */
            ISP_IQParamTypeDef ref = ISP_IQParamCacheInit_IMX335;
            iq.AWBAlgo.enable = ref.AWBAlgo.enable;
            iq.ispGainStatic = ref.ispGainStatic;
            iq.colorConvStatic = ref.colorConvStatic;
            iq.AECAlgo.antiFlickerFreq = ref.AECAlgo.antiFlickerFreq;
            CHECK(memcmp(&iq, &ref, sizeof(iq)) == 0, "only white balance and anti-flicker change");
        }
    }
    ISP_IQParamTypeDef iq = ISP_IQParamCacheInit_IMX335;
    ss_image_cfg_t cfg; ss_image_defaults(&cfg);
    CHECK(ss_image_overlay_iq(&iq, &cfg) == -1 && iq.AWBAlgo.enable == 1 && iq.ispGainStatic.enable == 0 &&
          iq.colorConvStatic.enable == 0 && iq.AECAlgo.antiFlickerFreq == ANTIFLICKER_50HZ &&
          iq.AWBAlgo.referenceColorTemp[3] == 0,
          "never set: automatic white balance on (its list ending at D50, 9012), anti-flicker 50");
    CHECK(ss_image_iq_manual_profile(&iq) == -1, "auto reads back as no profile");

    /* grayscale (camera_apply_grayscale_iq) after a preset: not read back as a profile */
    cfg.wb = SS_WB_OFFICE; cfg.wb_set = true;
    ss_image_overlay_iq(&iq, &cfg);
    iq.colorConvStatic.coeff[0][0] = 29900000;
    CHECK(ss_image_iq_manual_profile(&iq) == -1, "grayscale's luma matrix is not a profile");

    /* a tuning with no profile for the preset: white balance left alone, anti-flicker still set */
    ISP_IQParamTypeDef bare = ISP_IQParamCacheInit_IMX335;
    memset(bare.AWBAlgo.referenceColorTemp, 0, sizeof(bare.AWBAlgo.referenceColorTemp));
    cfg.flicker = SS_FLICKER_60;
    CHECK(ss_image_overlay_iq(&bare, &cfg) == -1 && bare.AWBAlgo.enable == 1 && bare.AECAlgo.antiFlickerFreq == 60,
          "no profile: white balance untouched");
    CHECK(ss_image_overlay_iq(NULL, &cfg) == -1 && ss_image_overlay_iq(&bare, NULL) == -1, "NULLs");
}

/* ---------- us-v4.3.1-12: the list automatic white balance is given ---------- */

static bool same_profile(const ISP_AWBAlgoTypeDef *x, int i, const ISP_AWBAlgoTypeDef *y, int j)
{
    return strcmp(x->label[i], y->label[j]) == 0 && x->referenceColorTemp[i] == y->referenceColorTemp[j] &&
           x->ispGainR[i] == y->ispGainR[j] && x->ispGainG[i] == y->ispGainG[j] && x->ispGainB[i] == y->ispGainB[j] &&
           memcmp(x->coeff[i], y->coeff[j], sizeof(x->coeff[i])) == 0 &&
           memcmp(x->referenceRGB[i], y->referenceRGB[j], sizeof(x->referenceRGB[i])) == 0;
}

static bool slot_free(const ISP_AWBAlgoTypeDef *a, int i)
{
    static const int32_t zero_ccm[3][3];
    static const uint8_t zero_rgb[3];
    return a->referenceColorTemp[i] == 0 && a->ispGainR[i] == 0 && a->ispGainG[i] == 0 && a->ispGainB[i] == 0 &&
           memcmp(a->coeff[i], zero_ccm, sizeof(zero_ccm)) == 0 && memcmp(a->referenceRGB[i], zero_rgb, 3) == 0;
}

static void test_auto_list(void)
{
    printf("== 9012: the profiles automatic white balance is given (wb auto, built-in tunings) ==\n");
    const ISP_IQParamTypeDef *cam = &ISP_IQParamCacheInit_IMX335;
    char dropped[48], why[64];

    /* the camera's tuning, as camera_fill_isp_iq_scene gives it for wb auto (never set) */
    ISP_IQParamTypeDef iq = *cam;
    ss_image_cfg_t cfg; ss_image_defaults(&cfg);
    CHECK(ss_image_overlay_iq(&iq, &cfg) == -1, "auto picks no profile");
    const ISP_AWBAlgoTypeDef *a = &iq.AWBAlgo;
    CHECK(same_profile(a, 0, &cam->AWBAlgo, 0) && same_profile(a, 1, &cam->AWBAlgo, 1) &&
          same_profile(a, 2, &cam->AWBAlgo, 2), "A, TL84 and D50 as CamThink has them, every number unchanged");
    CHECK(slot_free(a, 3) && strcmp(a->label[3], "Free slot") == 0, "D65's slot is a free slot: the list ends at D50");
    CHECK(slot_free(a, 4) && same_profile(a, 4, &cam->AWBAlgo, 4), "the fifth slot as it was");
    CHECK(a->enable == 1 && iq.ispGainStatic.enable == 0 && iq.colorConvStatic.enable == 0,
          "automatic white balance on, fixed gains and matrix off, as stock");
    ISP_AWBAlgoTypeDef st = *a;
    CHECK(ISP_AWB_Init(&st) == ISP_OK, "ST's ISP_AWB_Init accepts it (9011: ISP_ERR_AWB)");
    CHECK(ss_image_iq_awb_check(&iq, why, sizeof(why)) && why[0] == '\0', "the fork's check agrees: awb_ok true");
    /* nothing else in the tuning moves */
    ISP_IQParamTypeDef ref = *cam;
    ISP_IQParamTypeDef cmp = iq;
    cmp.AWBAlgo = ref.AWBAlgo;
    cmp.AECAlgo.antiFlickerFreq = ref.AECAlgo.antiFlickerFreq;
    CHECK(memcmp(&cmp, &ref, sizeof(cmp)) == 0, "only the white balance list and anti-flicker change");

    /* the function itself */
    iq = *cam;
    CHECK(ss_image_iq_awb_drop_unreferenced(&iq, dropped, sizeof(dropped)) == 1 && strcmp(dropped, "D65 (6500 K)") == 0,
          "one left out: \"%s\"", dropped);
    CHECK(ss_image_iq_awb_drop_unreferenced(&iq, dropped, sizeof(dropped)) == 0 && dropped[0] == '\0',
          "a second time: nothing more");
    ISP_IQParamTypeDef judge = IQ_ST_JUDGE, minil = IQ_ST_MINILBOX;
    CHECK(ss_image_iq_awb_drop_unreferenced(&judge, dropped, sizeof(dropped)) == 0 &&
          memcmp(&judge, &IQ_ST_JUDGE, sizeof(judge)) == 0 &&
          ss_image_iq_awb_drop_unreferenced(&minil, dropped, sizeof(dropped)) == 0 &&
          memcmp(&minil, &IQ_ST_MINILBOX, sizeof(minil)) == 0, "ST's two tunings (all measured): untouched");

    /* an unmeasured profile in the middle: taken out, the later ones move up */
    iq = *cam;
    memset(iq.AWBAlgo.referenceRGB[1], 0, 3);   /* TL84 unmeasured too */
    CHECK(ss_image_iq_awb_drop_unreferenced(&iq, dropped, sizeof(dropped)) == 2 &&
          strcmp(dropped, "TL84 (4000 K), D65 (6500 K)") == 0, "two left out: \"%s\"", dropped);
    CHECK(same_profile(&iq.AWBAlgo, 0, &cam->AWBAlgo, 0) && same_profile(&iq.AWBAlgo, 1, &cam->AWBAlgo, 2) &&
          slot_free(&iq.AWBAlgo, 2) && slot_free(&iq.AWBAlgo, 3), "A then D50, then free slots");
    st = iq.AWBAlgo;
    CHECK(ISP_AWB_Init(&st) == ISP_OK, "and ST's code starts on it");
    iq = *cam;
    uint32_t t4[5] = { 2856, 4000, 5000, 6500, 7500 };
    memcpy(iq.AWBAlgo.referenceColorTemp, t4, sizeof(t4));
    iq.AWBAlgo.ispGainR[4] = 1; iq.AWBAlgo.referenceRGB[4][0] = 30; iq.AWBAlgo.referenceRGB[4][1] = 66; iq.AWBAlgo.referenceRGB[4][2] = 60;
    snprintf(iq.AWBAlgo.label[4], 32, "X");
    CHECK(ss_image_iq_awb_drop_unreferenced(&iq, NULL, 0) == 1 && same_profile(&iq.AWBAlgo, 3, &cam->AWBAlgo, 3) == false &&
          iq.AWBAlgo.referenceColorTemp[3] == 7500 && strcmp(iq.AWBAlgo.label[3], "X") == 0 && slot_free(&iq.AWBAlgo, 4),
          "a profile after the unmeasured one moves up into its slot");

    /* what is not taken out */
    iq = *cam;
    iq.AWBAlgo.referenceRGB[3][0] = 40; iq.AWBAlgo.referenceRGB[3][2] = 30;   /* green missing: damaged, not unmeasured */
    CHECK(ss_image_iq_awb_drop_unreferenced(&iq, dropped, sizeof(dropped)) == 0 && iq.AWBAlgo.referenceColorTemp[3] == 6500,
          "a reference with one zero is not \"unmeasured\": kept");
    st = iq.AWBAlgo;
    CHECK(ISP_AWB_Init(&st) == ISP_ERR_AWB && !ss_image_iq_awb_check(&iq, why, sizeof(why)) &&
          strcmp(why, "profile D65 (6500 K) has no reference colour") == 0, "so it is still refused and reported: %s", why);
    iq = *cam;
    for (int i = 0; i < 5; i++) memset(iq.AWBAlgo.referenceRGB[i], 0, 3);
    ISP_IQParamTypeDef before = iq;
    CHECK(ss_image_iq_awb_drop_unreferenced(&iq, dropped, sizeof(dropped)) == 0 && memcmp(&iq, &before, sizeof(iq)) == 0,
          "none measured: left alone (reported as it is, not as \"no profiles\")");
    CHECK(!ss_image_iq_awb_check(&iq, why, sizeof(why)) && strcmp(why, "profile A (2856 K) has no reference colour") == 0,
          "%s", why);
    CHECK(ss_image_iq_awb_drop_unreferenced(NULL, dropped, sizeof(dropped)) == 0 && dropped[0] == '\0', "NULL");
    iq = *cam;
    char tiny[6];
    CHECK(ss_image_iq_awb_drop_unreferenced(&iq, tiny, sizeof(tiny)) == 1 && strlen(tiny) < sizeof(tiny),
          "a small buffer is cut short, not overrun");

    /* the presets keep every profile: daylight is still D65, as in 9011 */
    const ss_wb_t wb[] = { SS_WB_WARM, SS_WB_OFFICE, SS_WB_NEUTRAL, SS_WB_DAYLIGHT };
    for (int i = 0; i < 4; i++) {
        iq = *cam;
        ss_image_defaults(&cfg); cfg.wb = wb[i]; cfg.wb_set = true;
        int p = ss_image_overlay_iq(&iq, &cfg);
        CHECK(p == i && memcmp(&iq.AWBAlgo.label, &cam->AWBAlgo.label, sizeof(iq.AWBAlgo.label)) == 0 &&
              memcmp(iq.AWBAlgo.referenceColorTemp, cam->AWBAlgo.referenceColorTemp, sizeof(iq.AWBAlgo.referenceColorTemp)) == 0 &&
              memcmp(iq.AWBAlgo.referenceRGB, cam->AWBAlgo.referenceRGB, sizeof(iq.AWBAlgo.referenceRGB)) == 0,
              "%s: %s, every profile kept", ss_wb_name(wb[i]), cam->AWBAlgo.label[p < 0 ? 0 : p]);
    }
    iq = *cam;
    ss_image_defaults(&cfg); cfg.wb = SS_WB_DAYLIGHT; cfg.wb_set = true;
    ss_image_overlay_iq(&iq, &cfg);
    CHECK(iq.ispGainStatic.ispGainR == 245000000 && iq.ispGainStatic.ispGainB == 155000000 &&
          ss_image_iq_pick_profile(cam, SS_WB_DAYLIGHT) == 3, "daylight: D65's gains 2.45, 1.00, 1.55 as in 9011");

    /* the installer's custom tuning never goes through the overlay (image_sites.sh checks the
     * code): one saved from a 9011 camera, with D65 unmeasured, is still refused and reported */
    ISP_IQParamTypeDef custom = *cam;
    st = custom.AWBAlgo;
    CHECK(ISP_AWB_Init(&st) == ISP_ERR_AWB && !ss_image_iq_awb_check(&custom, why, sizeof(why)) &&
          strcmp(why, "profile D65 (6500 K) has no reference colour") == 0,
          "a custom tuning as it is: awb_ok false, \"%s\"", why);
}

/* ---------- ST's exposure control on the camera's tuning ---------- */

static void test_exposure(void)
{
    printf("== ST's exposure control never goes past one frame (isp_ae_algo.c, IMX335 at 30 fps) ==\n");
    ISP_HandleTypeDef h;
    memset(&h, 0, sizeof(h));
    /* cmw_imx335.c CMW_IMX335_GetSensorInfo and imx335_reg.h */
    h.sensorInfo.gain_min = 0;
    h.sensorInfo.gain_max = 72000;
    h.sensorInfo.again_max = 30000;
    h.sensorInfo.exposure_min = 8;
    h.sensorInfo.exposure_max = 33266;

    for (int f = 0; f < 3; f++) {
        g_iq_cache = ISP_IQParamCacheInit_IMX335;
        g_iq_cache.AECAlgo.antiFlickerFreq = f == 0 ? ANTIFLICKER_NONE : f == 1 ? ANTIFLICKER_50HZ : ANTIFLICKER_60HZ;
        g_iq_cache.AECAlgo.exposureTarget = (uint32_t)(ISP_IDEAL_TARGET_EXPOSURE * pow(2, 0.0));
        isp_ae_init(&h);
        uint32_t worst = 0, n = 0;
        bool multiples = true, gain_ok = true;
        /* from dark to bright, every luminance the statistics can report, from three starting points */
        const uint32_t luxes[] = { 1, 5, 20, 50, 100, 200, 400, 800, 1500, 5000, 20000 };
        const uint32_t starts[][2] = { { 8, 0 }, { 10000, 0 }, { 33266, 24000 } };
        for (size_t l = 0; l < sizeof(luxes) / sizeof(luxes[0]); l++) {
            for (uint32_t L = 0; L <= 255; L += 5) {
                for (size_t s = 0; s < 3; s++) {
                    uint32_t e = 0, g = 0;
                    isp_ae_get_new_exposure(luxes[l], L, &e, &g, starts[s][0], starts[s][1]);
                    n++;
                    if (e > worst) worst = e;
                    if (g > h.sensorInfo.gain_max) gain_ok = false;
                    uint32_t period = f == 1 ? 10000 : f == 2 ? 8333 : 0;
                    /* ST: an exposure over the flicker period is a whole number of periods, unless
                     * within 5% under the next one (isp_ae_compute_antiflcker) */
                    if (period && e > period && (e % period) != 0) {
                        uint32_t up = (1 + e / period) * period;
                        if (e < 0.95 * up) multiples = false;
                    }
                }
            }
        }
        CHECK(worst <= 33266 && !ss_image_exposure_limits_fps(worst, 30),
              "anti_flicker %s: the longest exposure of %u tries is %u us, inside one 33,333 us frame",
              f == 0 ? "off" : f == 1 ? "50" : "60", (unsigned)n, (unsigned)worst);
        CHECK(gain_ok, "the sensor gain stays inside the IMX335's 72 dB");
        if (f) CHECK(multiples, "anti-flicker: exposures over the period are whole periods");
    }
}

/* ---------- the report ---------- */

static char *json_of(const ss_image_report_t *r)
{
    cJSON *st = cJSON_CreateObject();
    ss_image_report_json(st, r);
    char *s = cJSON_PrintUnformatted(st);
    cJSON_Delete(st);
    return s;
}

static void test_report(void)
{
    printf("== sitesentry.image and the log ==\n");
    CHECK(!ss_image_exposure_limits_fps(33333, 30) && ss_image_exposure_limits_fps(33334, 30) &&
          !ss_image_exposure_limits_fps(33266, 30) && ss_image_exposure_limits_fps(40000, 30) &&
          !ss_image_exposure_limits_fps(40000, 25) && !ss_image_exposure_limits_fps(1, 0), "exposure against one frame");

    ss_image_report_t r;
    memset(&r, 0, sizeof(r));
    r.isp_mode = 1; ss_image_defaults(&r.cfg);
    char *s = json_of(&r);
    CHECK(strcmp(s, "{\"image\":{\"isp_mode\":\"indoor\",\"wb\":\"auto\",\"anti_flicker\":\"50\",\"running\":false}}") == 0,
          "camera stopped: %s", s);
    cJSON_free(s);
    char line[256];
    ss_image_report_log(&r, line, sizeof(line));
    CHECK(strcmp(line, "image indoor, wb auto, anti_flicker 50 (camera not running)") == 0, "%s", line);

    /* the bench camera on 9011 before any set_image: auto, which cannot start */
    r.running = true; r.awb_enabled = true; r.awb_ok = false;
    snprintf(r.awb_problem, sizeof(r.awb_problem), "profile D65 (6500 K) has no reference colour");
    r.profile = -1; r.color_temp = 0; r.gain_on = false; r.ccm_on = false; r.flicker_hz = 50;
    r.exposure_us = 30000; r.exposure_max_us = 33266; r.gain_mdb = 12345; r.lux = 85; r.sensor_fps = 30;
    s = json_of(&r);
    CHECK(strcmp(s, "{\"image\":{\"isp_mode\":\"indoor\",\"wb\":\"auto\",\"anti_flicker\":\"50\",\"running\":true,"
                    "\"awb\":\"auto\",\"awb_enabled\":true,\"awb_ok\":false,"
                    "\"awb_problem\":\"profile D65 (6500 K) has no reference colour\",\"wb_profile\":null,"
                    "\"color_temp\":null,\"wb_gains\":null,\"ccm\":false,\"anti_flicker_now\":\"50\","
                    "\"exposure_us\":30000,\"exposure_max_us\":33266,\"gain_db\":12.3,\"lux\":85,\"sensor_fps\":30,"
                    "\"exposure_limits_fps\":false}}") == 0, "auto that cannot start: %s", s);
    cJSON_free(s);
    ss_image_report_log(&r, line, sizeof(line));
    CHECK(strcmp(line, "image indoor, wb auto (auto, not running), anti_flicker 50, exposure 30000 us of 33266, "
                       "gain 12.3 dB, lux 85, sensor 30 fps, exposure does not limit the frame rate") == 0, "%s", line);

    /* office preset */
    r.cfg.wb = SS_WB_OFFICE; r.cfg.wb_set = true; r.awb_enabled = false; r.awb_problem[0] = '\0';
    r.profile = 1; snprintf(r.profile_label, sizeof(r.profile_label), "TL84"); r.color_temp = 4000;
    r.gain_on = true; r.gain_r = 177000000; r.gain_g = 100000000; r.gain_b = 235000000; r.ccm_on = true;
    r.lux = -1; r.gain_mdb = 0;
    s = json_of(&r);
    CHECK(strcmp(s, "{\"image\":{\"isp_mode\":\"indoor\",\"wb\":\"office\",\"anti_flicker\":\"50\",\"running\":true,"
                    "\"awb\":\"manual\",\"awb_enabled\":false,\"wb_profile\":\"TL84\",\"color_temp\":4000,"
                    "\"wb_gains\":[1.77,1,2.35],\"ccm\":true,\"anti_flicker_now\":\"50\",\"exposure_us\":30000,"
                    "\"exposure_max_us\":33266,\"gain_db\":0,\"lux\":null,\"sensor_fps\":30,"
                    "\"exposure_limits_fps\":false}}") == 0, "office: %s", s);
    cJSON_free(s);
    ss_image_report_log(&r, line, sizeof(line));
    CHECK(strcmp(line, "image indoor, wb office (manual, TL84 4000 K), anti_flicker 50, exposure 30000 us of 33266, "
                       "gain 0.0 dB, lux -1, sensor 30 fps, exposure does not limit the frame rate") == 0, "%s", line);

    /* a custom tuning, auto that runs */
    r.isp_mode = 255; r.cfg.wb = SS_WB_AUTO; r.awb_enabled = true; r.awb_ok = true; r.profile = -1;
    r.color_temp = 4211; r.sensor_fps = 16; r.exposure_us = 66000;
    s = json_of(&r);
    CHECK(strstr(s, "\"isp_mode\":\"custom\"") && strstr(s, "\"awb_ok\":true") && !strstr(s, "awb_problem") &&
          strstr(s, "\"color_temp\":4211") && strstr(s, "\"sensor_fps\":16") && strstr(s, "\"exposure_limits_fps\":true"),
          "custom, auto running: %s", s);
    cJSON_free(s);
    ss_image_report_log(&r, line, sizeof(line));
    CHECK(strstr(line, "wb auto (auto, 4211 K)") && strstr(line, "exposure limits the frame rate"), "%s", line);
}

int main(void)
{
    test_set_image();
    test_saved();
    test_profiles();
    test_awb_check();
    test_overlay();
    test_auto_list();
    test_exposure();
    test_report();
    if (failures) printf("%d of %d image checks FAILED\n", failures, checks);
    else printf("All %d image checks passed\n", checks);
    return failures ? 1 : 0;
}
