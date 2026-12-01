/*
 * SiteSentry fork: host-side test for automatic white balance on the camera's own tuning
 * (us-v4.3.1-12). Not part of the firmware.
 *
 * Runs ST's automatic white balance exactly as the camera runs it, frame by frame: ST's own
 * ISP_Algo_AWB_Process (isp_algo.c, its state machine, statistics requests and anti-oscillation),
 * ISP_AWB_Init and ISP_AWB_GetConfig (isp_awb_algo.c) and ISP_SVC_Stats_EvaluateUp (cut out of
 * isp_services.c by the Makefile), all unchanged. Only the ISP hardware is simulated (isp_sim
 * below): the white balance gain stage, the colour matrix, the black level and the statistics block
 * at the down side of the pipeline (after black level and the gains, before the matrix, which is
 * what ST's EvaluateUp undoes).
 *
 * The tuning is the camera's IMX335 tuning, cut out of Appli/Core/Inc/isp_param_conf.h by the
 * Makefile, put through the fork's ss_image_overlay_iq as camera_fill_isp_iq_scene does for wb auto.
 *
 * The scenes are white (or grey) as the sensor sees it under each light, before the ISP: the
 * camera tuning's own reference colours for A, TL84 and D50 (CamThink's, from ST's MiniLBox), and
 * for D65, which the tuning has no reference colour for, ST's measured IMX335 daylight reference
 * (JudgeII "DAY", 6650 K). ST's JudgeII A and TL84 references are run too, as a second module's
 * measured whites. No colour number is made up here.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "ss_image.h"
#include "ss_image_isp.h"
#include "isp_services.h"
#include "isp_awb_algo.h"

#include "iq_camera.inc"
#include "iq_st_judge.inc"

static int failures = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("  FAIL  "); printf(__VA_ARGS__); printf("  (line %d)\n", __LINE__); } } while (0)

/* ---------- the simulated ISP ---------- */

extern ISP_AlgoTypeDef ISP_Algo_AWB;      /* isp_algo.c */
extern ISP_MetaTypeDef Meta;              /* isp_algo.c: the algorithm's colour temperature */

static ISP_IQParamTypeDef g_iq;           /* the ISP's tuning cache */
static ISP_ISPGainTypeDef g_gain;         /* the white balance gain stage */
static ISP_ColorConvTypeDef g_ccm;        /* the colour matrix */
static ISP_RestartStateTypeDef g_restart;
static uint8_t g_scene[3];                /* the scene's average R, G, B at the sensor (up side) */
static uint32_t g_gain_writes, g_ccm_writes;

static struct {
    bool pending;
    ISP_stat_ready_cb cb;
    ISP_AlgoTypeDef *algo;
    ISP_SVC_StatStateTypeDef *stats;
    uint32_t frames;
} g_req;

ISP_IQParamTypeDef *ISP_SVC_IQParam_Get(ISP_HandleTypeDef *hIsp) { (void)hIsp; return &g_iq; }
ISP_RestartStateTypeDef *ISP_SVC_GetRestartState(ISP_HandleTypeDef *hIsp) { (void)hIsp; return &g_restart; }

ISP_StatusTypeDef ISP_SVC_ISP_SetGain(ISP_HandleTypeDef *hIsp, ISP_ISPGainTypeDef *p)
{
    (void)hIsp; g_gain = *p; g_gain_writes++; return ISP_OK;
}
ISP_StatusTypeDef ISP_SVC_ISP_GetGain(ISP_HandleTypeDef *hIsp, ISP_ISPGainTypeDef *p) { (void)hIsp; *p = g_gain; return ISP_OK; }
ISP_StatusTypeDef ISP_SVC_ISP_SetColorConv(ISP_HandleTypeDef *hIsp, ISP_ColorConvTypeDef *p)
{
    (void)hIsp; g_ccm = *p; g_ccm_writes++; return ISP_OK;
}
ISP_StatusTypeDef ISP_SVC_ISP_GetColorConv(ISP_HandleTypeDef *hIsp, ISP_ColorConvTypeDef *p) { (void)hIsp; *p = g_ccm; return ISP_OK; }
ISP_StatusTypeDef ISP_SVC_ISP_GetBlackLevel(ISP_HandleTypeDef *hIsp, ISP_BlackLevelTypeDef *p)
{
    (void)hIsp; *p = g_iq.blackLevelStatic; return ISP_OK;
}

ISP_StatusTypeDef ISP_SVC_Stats_GetNext(ISP_HandleTypeDef *hIsp, ISP_stat_ready_cb callback, ISP_AlgoTypeDef *pAlgo,
                                        ISP_SVC_StatStateTypeDef *pStats, ISP_SVC_StatLocation location,
                                        ISP_SVC_StatType type, uint32_t frameDelay)
{
    (void)hIsp; (void)location; (void)type;
    g_req.pending = true;
    g_req.cb = callback;
    g_req.algo = pAlgo;
    g_req.stats = pStats;
    g_req.frames = frameDelay ? frameDelay : 1;
    return ISP_OK;
}

/* the statistics block at the down side: after black level and the white balance gains */
static uint8_t down_of(uint8_t up, uint8_t black, bool bl_on, bool gain_on, uint32_t gain)
{
    double v = up;
    if (bl_on) v = v > black ? v - black : 0;
    if (gain_on) v = v * gain / ISP_GAIN_PRECISION_FACTOR;
    if (v > 255) v = 255;
    return (uint8_t)lround(v);
}

/* one frame: statistics delivered when due, then ST's algorithm, as ISP_BackgroundProcess does */
static ISP_StatusTypeDef frame(ISP_HandleTypeDef *h)
{
    if (g_req.pending && --g_req.frames == 0) {
        const ISP_BlackLevelTypeDef *bl = &g_iq.blackLevelStatic;
        ISP_StatisticsTypeDef *d = &g_req.stats->down;
        memset(d, 0, sizeof(*d));
        d->averageR = down_of(g_scene[0], bl->BLCR, bl->enable, g_gain.enable, g_gain.ispGainR);
        d->averageG = down_of(g_scene[1], bl->BLCG, bl->enable, g_gain.enable, g_gain.ispGainG);
        d->averageB = down_of(g_scene[2], bl->BLCB, bl->enable, g_gain.enable, g_gain.ispGainB);
        g_req.pending = false;
        g_req.cb(g_req.algo);
    }
    return ISP_Algo_AWB.Process(h, &ISP_Algo_AWB);
}

/* the rest of isp_algo.c (exposure, bad pixels, lux) is not run here */
#define NOT_RUN(name) do { printf("  FAIL  %s called\n", name); exit(2); } while (0)
ISP_StatusTypeDef ISP_SVC_ISP_GetBadPixel(ISP_HandleTypeDef *h, ISP_BadPixelTypeDef *p) { (void)h; (void)p; NOT_RUN("GetBadPixel"); }
ISP_StatusTypeDef ISP_SVC_ISP_SetBadPixel(ISP_HandleTypeDef *h, ISP_BadPixelTypeDef *p) { (void)h; (void)p; NOT_RUN("SetBadPixel"); }
int32_t ISP_SVC_Misc_GetEstimatedLux(ISP_HandleTypeDef *h, uint8_t l) { (void)h; (void)l; NOT_RUN("GetEstimatedLux"); }
uint32_t ISP_SVC_Misc_GetMainFrameId(ISP_HandleTypeDef *h) { (void)h; NOT_RUN("GetMainFrameId"); }
bool ISP_SVC_Misc_IsGammaEnabled(ISP_HandleTypeDef *h, uint32_t p) { (void)h; (void)p; NOT_RUN("IsGammaEnabled"); }
ISP_StatusTypeDef ISP_SVC_Sensor_GetExposure(ISP_HandleTypeDef *h, ISP_SensorExposureTypeDef *p) { (void)h; (void)p; NOT_RUN("GetExposure"); }
ISP_StatusTypeDef ISP_SVC_Sensor_SetExposure(ISP_HandleTypeDef *h, ISP_SensorExposureTypeDef *p) { (void)h; (void)p; NOT_RUN("SetExposure"); }
ISP_StatusTypeDef ISP_SVC_Sensor_GetGain(ISP_HandleTypeDef *h, ISP_SensorGainTypeDef *p) { (void)h; (void)p; NOT_RUN("GetGain"); }
ISP_StatusTypeDef ISP_SVC_Sensor_SetGain(ISP_HandleTypeDef *h, ISP_SensorGainTypeDef *p) { (void)h; (void)p; NOT_RUN("SetGain"); }
ISP_StatusTypeDef ISP_SVC_Sensor_GetInfo(ISP_HandleTypeDef *h, ISP_SensorInfoTypeDef *p) { (void)h; (void)p; NOT_RUN("GetInfo"); }
uint8_t ISP_SVC_Stats_WeightedAverageL(const ISP_ExternalStatsTypeDef *e) { (void)e; NOT_RUN("WeightedAverageL"); }
void isp_ae_init(ISP_HandleTypeDef *h) { (void)h; NOT_RUN("isp_ae_init"); }
void isp_ae_get_new_exposure(uint32_t lux, uint32_t L, uint32_t *e, uint32_t *g, uint32_t ce, uint32_t cg)
{
    (void)lux; (void)L; (void)e; (void)g; (void)ce; (void)cg; NOT_RUN("isp_ae_get_new_exposure");
}

/* ---------- running it ---------- */

#define FRAMES 300

typedef struct {
    ISP_StatusTypeDef last;   /* the algorithm's result on the last frame */
    int errors;               /* frames it returned an error */
    int settled;              /* the frame from which the gains, matrix and estimate stopped changing; -1 never set */
    uint32_t temp;
    ISP_ISPGainTypeDef gain;
    ISP_ColorConvTypeDef ccm;
} run_t;

/* camera start in auto: ISP_Start leaves the gain stage and matrix off for the algorithm */
static void camera_start(const ISP_IQParamTypeDef *tuning)
{
    g_iq = *tuning;
    memset(&g_gain, 0, sizeof(g_gain));
    memset(&g_ccm, 0, sizeof(g_ccm));
    memset(&g_restart, 0, sizeof(g_restart));
    memset(&g_req, 0, sizeof(g_req));
    memset(&Meta, 0, sizeof(Meta));
    g_gain_writes = g_ccm_writes = 0;
    ISP_HandleTypeDef h;
    memset(&h, 0, sizeof(h));
    /* ISP_Algo_AWB_Process keeps static state across starts; an "off" frame resets it, as the
     * camera's own stop and start cycle does */
    uint8_t en = g_iq.AWBAlgo.enable;
    g_iq.AWBAlgo.enable = 0;
    ISP_Algo_AWB.Process(&h, &ISP_Algo_AWB);
    g_iq.AWBAlgo.enable = en;
    ISP_Algo_AWB.Init(&h, &ISP_Algo_AWB);
}

static run_t run(const uint8_t scene[3], int frames)
{
    ISP_HandleTypeDef h;
    memset(&h, 0, sizeof(h));
    memcpy(g_scene, scene, 3);
    run_t r = { .last = ISP_OK, .errors = 0, .settled = -1 };
    ISP_ISPGainTypeDef pg = g_gain;
    ISP_ColorConvTypeDef pc = g_ccm;
    uint32_t pt = Meta.colorTemp;
    for (int f = 0; f < frames; f++) {
        r.last = frame(&h);
        if (r.last != ISP_OK) r.errors++;
        if (memcmp(&pg, &g_gain, sizeof(pg)) != 0 || memcmp(&pc, &g_ccm, sizeof(pc)) != 0 || pt != Meta.colorTemp) {
            r.settled = f + 1;
            pg = g_gain; pc = g_ccm; pt = Meta.colorTemp;
        }
    }
    r.temp = Meta.colorTemp;
    r.gain = g_gain;
    r.ccm = g_ccm;
    return r;
}

static void print_run(const char *what, const uint8_t s[3], const run_t *r)
{
    printf("  %-34s R %2u G %2u B %2u  R/B %4u: ", what, s[0], s[1], s[2], (unsigned)(1000u * s[0] / s[2]));
    if (!r->gain.enable) { printf("no white balance (gains off, %d errors)\n", r->errors); return; }
    printf("%u K by frame %d, gains %.2f %.2f %.2f, matrix [%.3f %.3f %.3f; %.3f %.3f %.3f; %.3f %.3f %.3f]\n",
           (unsigned)r->temp, r->settled,
           r->gain.ispGainR / 1e8, r->gain.ispGainG / 1e8, r->gain.ispGainB / 1e8,
           r->ccm.coeff[0][0] / 1e8, r->ccm.coeff[0][1] / 1e8, r->ccm.coeff[0][2] / 1e8,
           r->ccm.coeff[1][0] / 1e8, r->ccm.coeff[1][1] / 1e8, r->ccm.coeff[1][2] / 1e8,
           r->ccm.coeff[2][0] / 1e8, r->ccm.coeff[2][1] / 1e8, r->ccm.coeff[2][2] / 1e8);
}

static bool is_profile(const run_t *r, const ISP_AWBAlgoTypeDef *a, int p)
{
    return r->gain.enable && r->ccm.enable && r->temp == a->referenceColorTemp[p] &&
           r->gain.ispGainR == a->ispGainR[p] && r->gain.ispGainG == a->ispGainG[p] &&
           r->gain.ispGainB == a->ispGainB[p] && memcmp(r->ccm.coeff, a->coeff[p], sizeof(r->ccm.coeff)) == 0;
}

/* ---------- the tests ---------- */

static ISP_IQParamTypeDef tuning_auto(void)
{
    /* camera_fill_isp_iq_scene for wb auto, never set: the built-in tuning through the overlay */
    ISP_IQParamTypeDef iq = ISP_IQParamCacheInit_IMX335;
    ss_image_cfg_t cfg;
    ss_image_defaults(&cfg);
    ss_image_overlay_iq(&iq, &cfg);
    return iq;
}

static void test_before(void)
{
    printf("== 9011: the camera's tuning as it was, ST's algorithm frame by frame ==\n");
    camera_start(&ISP_IQParamCacheInit_IMX335);
    const uint8_t tl84[3] = { 49, 65, 34 };
    run_t r = run(tl84, FRAMES);
    print_run("TL84-lit white, 9011", tl84, &r);
    CHECK(r.last == ISP_ERR_AWB && r.errors == FRAMES, "ISP_ERR_AWB (210) on every one of %d frames (got %d, %d)",
          FRAMES, r.last, r.errors);
    CHECK(!g_gain.enable && !g_ccm.enable && g_gain_writes == 0 && g_ccm_writes == 0 && Meta.colorTemp == 0,
          "no gains and no matrix ever written: the sensor's own colours");
}

static void test_scenes(void)
{
    printf("== 9012: wb auto on the camera's tuning, ST's algorithm frame by frame (%d frames each) ==\n", FRAMES);
    const ISP_IQParamTypeDef iq = tuning_auto();
    const ISP_AWBAlgoTypeDef *a = &iq.AWBAlgo;
    const ISP_AWBAlgoTypeDef *full = &ISP_IQParamCacheInit_IMX335.AWBAlgo;

    struct { const char *what; uint8_t rgb[3]; int profile; uint32_t lo, hi; } sc[] = {
        /* the tuning's own reference whites: each lands exactly on its profile */
        { "A 2856 K (tuning's reference)",    { 61, 66, 27 }, 0, 2856, 2856 },
        { "TL84 4000 K (tuning's reference)", { 49, 65, 34 }, 1, 4000, 4000 },
        { "D50 5000 K (tuning's reference)",  { 39, 66, 42 }, 2, 5000, 5000 },
        /* D65: no reference in the tuning; ST's measured IMX335 daylight white is bluer than D50's,
         * so the algorithm stays on its last profile, D50 */
        { "D65 (ST JudgeII DAY 6650 K)",      { 38, 68, 49 }, 2, 5000, 5000 },
        /* a second module's measured whites (ST JudgeII): blended between the profiles */
        { "A (ST JudgeII 2810 K)",            { 61, 65, 30 }, -1, 2857, 3999 },
        { "TL84 (ST JudgeII 4015 K)",         { 46, 68, 37 }, -1, 4001, 4999 },
    };
    for (size_t i = 0; i < sizeof(sc) / sizeof(sc[0]); i++) {
        camera_start(&iq);
        run_t r = run(sc[i].rgb, FRAMES);
        print_run(sc[i].what, sc[i].rgb, &r);
        CHECK(r.last == ISP_OK && r.errors == 0, "%s: starts with no error (%d errors)", sc[i].what, r.errors);
        CHECK(r.gain.enable && r.ccm.enable, "%s: gains and matrix on", sc[i].what);
        CHECK(r.settled > 0 && r.settled <= 10, "%s: settled by frame %d (at most 10)", sc[i].what, r.settled);
        CHECK(r.temp >= sc[i].lo && r.temp <= sc[i].hi, "%s: %u K in %u to %u", sc[i].what, (unsigned)r.temp,
              (unsigned)sc[i].lo, (unsigned)sc[i].hi);
        if (sc[i].profile >= 0) {
            CHECK(is_profile(&r, a, sc[i].profile) && is_profile(&r, full, sc[i].profile),
                  "%s: exactly CamThink's %s gains and matrix", sc[i].what, full->label[sc[i].profile]);
        } else {
            CHECK(r.gain.ispGainR > a->ispGainR[0] && r.gain.ispGainR < a->ispGainR[2] &&
                  r.gain.ispGainB < a->ispGainB[0] && r.gain.ispGainB > a->ispGainB[2],
                  "%s: gains between CamThink's profiles", sc[i].what);
        }
        /* converged: the next 300 frames change nothing and write nothing */
        uint32_t gw = g_gain_writes, cw = g_ccm_writes;
        run_t more = run(sc[i].rgb, FRAMES);
        CHECK(more.settled == -1 && g_gain_writes == gw && g_ccm_writes == cw && more.temp == r.temp,
              "%s: stays put (no change, no write, over %d more frames)", sc[i].what, FRAMES);
    }

    /* the same scene a little darker or brighter (the exposure control keeps it near its target):
     * the estimate moves a little, never to another end of the range */
    printf("  -- the TL84 and D50 whites 20%% darker and brighter (black level 12 included, as the sensor gives it) --\n");
    const uint8_t base[2][3] = { { 49, 65, 34 }, { 39, 66, 42 } };
    for (int b = 0; b < 2; b++) {
        for (int k = -1; k <= 1; k += 2) {
            uint8_t s[3];
            for (int c = 0; c < 3; c++) s[c] = (uint8_t)lround(12 + (base[b][c] - 12) * (1.0 + 0.2 * k));
            camera_start(&iq);
            run_t r = run(s, FRAMES);
            print_run(b == 0 ? (k < 0 ? "TL84 white, 20% darker" : "TL84 white, 20% brighter")
                             : (k < 0 ? "D50 white, 20% darker" : "D50 white, 20% brighter"), s, &r);
            uint32_t want = b == 0 ? 4000 : 5000;
            CHECK(r.errors == 0 && r.settled > 0 && r.settled <= 10 && abs((int)r.temp - (int)want) <= 400,
                  "within 400 K of %u (%u)", (unsigned)want, (unsigned)r.temp);
        }
    }
}

static void test_changes(void)
{
    printf("== the light changes while the camera runs ==\n");
    const ISP_IQParamTypeDef iq = tuning_auto();
    const ISP_AWBAlgoTypeDef *a = &iq.AWBAlgo;
    const uint8_t A[3] = { 61, 66, 27 }, T[3] = { 49, 65, 34 }, D50[3] = { 39, 66, 42 }, D65[3] = { 38, 68, 49 };
    struct { const char *what; const uint8_t *s; int p; } seq[] = {
        { "office (TL84)", T, 1 }, { "lamp (A)", A, 0 }, { "daylight (D65)", D65, 2 }, { "D50", D50, 2 }, { "office again", T, 1 },
    };
    camera_start(&iq);
    for (size_t i = 0; i < sizeof(seq) / sizeof(seq[0]); i++) {
        run_t r = run(seq[i].s, 60);
        printf("  then %-16s %u K by frame %d of 60\n", seq[i].what, (unsigned)r.temp, r.settled);
        /* from a fresh start the first statistics come with the gains off, so the estimate is
         * exact; with another light's gains already on, ST's EvaluateUp undoes them in whole
         * numbers (uint8), which can move the red to blue ratio by a step or two: within 100 K */
        CHECK(r.errors == 0 && r.gain.enable && abs((int)r.temp - (int)a->referenceColorTemp[seq[i].p]) <= 100 &&
              (r.settled == -1 || r.settled <= 10), "%s: %s (%u K) within 10 frames, %u K", seq[i].what,
              a->label[seq[i].p], (unsigned)a->referenceColorTemp[seq[i].p], (unsigned)r.temp);
    }

    printf("== back to auto from a preset (the hot-swap's ISP_AWB_ENABLE_RECONFIGURE) ==\n");
    /* the camera ran on the office preset: TL84's gains and matrix in the ISP, algorithm off */
    for (int start = 0; start < 4; start++) {
        g_iq = iq;
        g_iq.AWBAlgo.enable = 0;
        ISP_HandleTypeDef h;
        memset(&h, 0, sizeof(h));
        ISP_Algo_AWB.Process(&h, &ISP_Algo_AWB);           /* a frame with it off */
        const ISP_AWBAlgoTypeDef *full = &ISP_IQParamCacheInit_IMX335.AWBAlgo;
        g_gain.enable = 1;
        g_gain.ispGainR = full->ispGainR[start]; g_gain.ispGainG = full->ispGainG[start]; g_gain.ispGainB = full->ispGainB[start];
        g_ccm.enable = 1;
        memcpy(g_ccm.coeff, full->coeff[start], sizeof(g_ccm.coeff));
        /* camera_apply_isp_iq_runtime: gains and matrix off, the auto list, reconfigure */
        memset(&g_gain, 0, sizeof(g_gain));
        memset(&g_ccm, 0, sizeof(g_ccm));
        g_iq.AWBAlgo = iq.AWBAlgo;
        g_iq.AWBAlgo.enable = ISP_AWB_ENABLE_RECONFIGURE;
        run_t r = run(A, 60);
        printf("  from the %s preset, under A light: %u K by frame %d\n", full->label[start], (unsigned)r.temp, r.settled);
        CHECK(r.errors == 0 && is_profile(&r, a, 0) && r.settled <= 10, "from %s back to auto: A within 10 frames",
              full->label[start]);
        CHECK(g_iq.AWBAlgo.enable == 1, "the algorithm marks itself on again");
    }

    printf("== profile list changed while in auto (the hot-swap reconfigures, gains left on) ==\n");
    camera_start(&iq);
    run_t r0 = run(T, 30);
    g_iq.AWBAlgo = iq.AWBAlgo;
    g_iq.AWBAlgo.enable = ISP_AWB_ENABLE_RECONFIGURE;   /* gains stay as they are */
    run_t r1 = run(T, 60);
    printf("  TL84 light, reconfigured with TL84's gains still on: %u K by frame %d\n", (unsigned)r1.temp, r1.settled);
    CHECK(r0.temp == 4000 && r1.errors == 0 && r1.gain.enable && abs((int)r1.temp - 4000) <= 100 && r1.settled <= 10,
          "EvaluateUp undoes the gains: still TL84 within 100 K (%u K)", (unsigned)r1.temp);
}

int main(void)
{
    test_before();
    test_scenes();
    test_changes();
    if (failures) printf("%d of %d white balance checks FAILED\n", failures, checks);
    else printf("All %d white balance checks passed\n", checks);
    return failures ? 1 : 0;
}
