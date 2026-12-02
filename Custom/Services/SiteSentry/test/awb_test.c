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
#include "iq_os04c10.inc"

/* ST's ISP_SVC_ISP_SetGain then GetGain: a gain through the shift and multiplier registers
 * (To_Shift_Multiplier and From_Shift_Multiplier, cut out of isp_services.c by the Makefile) */
uint32_t st_gain_through_registers(uint32_t factor);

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
static bool g_regs;                       /* the gain stage keeps what its registers can hold (OS04C10 tests) */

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
    (void)hIsp; g_gain = *p; g_gain_writes++;
    if (g_regs && g_gain.enable) {
        g_gain.ispGainR = st_gain_through_registers(p->ispGainR);
        g_gain.ispGainG = st_gain_through_registers(p->ispGainG);
        g_gain.ispGainB = st_gain_through_registers(p->ispGainB);
    }
    return ISP_OK;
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


/* ---------- us-v4.3.1-13: the tuning the bench camera really runs (OS04C10) ---------- */

/*
 * Bench, 1 Dec, build 9012: every sitesentry.image said awb "manual", awb_enabled false,
 * wb_profile null, ccm true; wb auto and daylight gave wb_gains [2.19, 1, 1.45] at 6500 K, office
 * and neutral [1.8, 1, 1.9] at 3800 K. Those are the OS04C10 tuning's D65 and TL84 profiles
 * (2.20/1/1.45 and 1.81/1/1.90) read back through the ISP's gain registers; no IMX335 profile has
 * 3800 K. Here the same tuning goes the camera's whole way: CamThink's table, the indoor snapshot
 * (camera_fill_isp_iq_scene), the set_image overlay, ISP_Start, ST's algorithm frame by frame, the
 * gain registers, and the fork's own report code (ss_image_report_wb, ss_image_report_json).
 */

/* camera_fill_isp_iq_scene(CAM_IQ_SCENE_INDOOR) on an OS04C10, then the overlay */
static ISP_IQParamTypeDef os_scene(ss_wb_t wb)
{
    ISP_IQParamTypeDef iq = ISP_IQParamCacheInit_OS04C10;
    iq.contrast.enable = 1;
    iq.contrast.coeff.LUM_0 = 50;   iq.contrast.coeff.LUM_32 = 80;  iq.contrast.coeff.LUM_64 = 94;
    iq.contrast.coeff.LUM_96 = 100; iq.contrast.coeff.LUM_128 = 100; iq.contrast.coeff.LUM_160 = 102;
    iq.contrast.coeff.LUM_192 = 110; iq.contrast.coeff.LUM_224 = 112; iq.contrast.coeff.LUM_256 = 120;
    iq.statAreaStatic.X0 = 109U; iq.statAreaStatic.Y0 = 92U;
    iq.statAreaStatic.XSize = 2418U; iq.statAreaStatic.YSize = 1329U;
    ss_image_cfg_t cfg;
    ss_image_defaults(&cfg);
    if (wb != SS_WB_AUTO) { cfg.wb = wb; cfg.wb_set = true; }
    ss_image_overlay_iq(&iq, &cfg);
    return iq;
}

static uint32_t g_ref_temp;   /* ISP_SVC_Misc_SetWBRefMode's note */

/* ISP_Init and ISP_Start (isp_core.c): the fixed gains and matrix only when the algorithm is off;
 * then the glue's note_wb_ref at the first frame */
static void camera_start_st(const ISP_IQParamTypeDef *tuning)
{
    camera_start(tuning);
    if (!g_iq.AWBAlgo.enable) {
        if (g_iq.ispGainStatic.enable) ISP_SVC_ISP_SetGain(NULL, &g_iq.ispGainStatic);
        if (g_iq.colorConvStatic.enable) ISP_SVC_ISP_SetColorConv(NULL, &g_iq.colorConvStatic);
    }
    g_ref_temp = ss_image_iq_note_temp(&g_iq);
}

/* ss_image_glue_report's reads, on the simulated ISP */
static ss_image_report_t os_report(ss_wb_t wb, ISP_StatusTypeDef last)
{
    ss_image_report_t r;
    memset(&r, 0, sizeof(r));
    r.isp_mode = 1;
    ss_image_defaults(&r.cfg);
    if (wb != SS_WB_AUTO) { r.cfg.wb = wb; r.cfg.wb_set = true; }
    r.running = true;
    r.lux = -1;
    ss_image_isp_now_t now;
    memset(&now, 0, sizeof(now));
    ISP_SVC_ISP_GetGain(NULL, &now.gain);
    now.ccm_on = g_ccm.enable;
    now.awb_error = last == ISP_ERR_AWB;
    now.awb_temp = Meta.colorTemp;
    now.ref_temp = g_iq.AWBAlgo.enable ? 0 : g_ref_temp;
    ss_image_report_wb(&r, &g_iq, &now);
    return r;
}

static void test_os04c10_numbers(void)
{
    printf("== the bench's numbers are the OS04C10 tuning's, through the gain registers ==\n");
    const ISP_AWBAlgoTypeDef *a = &ISP_IQParamCacheInit_OS04C10.AWBAlgo;
    /* the report's rounding: (gain + 500000) / 1000000 hundredths */
    #define REPORTED(g) ((double)((st_gain_through_registers(g) + 500000u) / 1000000u) / 100.0)
    CHECK(REPORTED(a->ispGainR[0]) == 2.19 && REPORTED(a->ispGainG[0]) == 1.0 && REPORTED(a->ispGainB[0]) == 1.45 &&
          a->referenceColorTemp[0] == 6500, "D65 2.20/1/1.45 reads back as [2.19, 1, 1.45] at 6500 K, as on the bench");
    CHECK(REPORTED(a->ispGainR[1]) == 1.8 && REPORTED(a->ispGainG[1]) == 1.0 && REPORTED(a->ispGainB[1]) == 1.9 &&
          a->referenceColorTemp[1] == 3800, "TL84 1.81/1/1.90 reads back as [1.8, 1, 1.9] at 3800 K, as on the bench");
    CHECK(ISP_IQParamCacheInit_OS04C10.AWBAlgo.enable == 0 && ISP_IQParamCacheInit_OS04C10.ispGainStatic.enable == 1 &&
          ISP_IQParamCacheInit_OS04C10.ispGainStatic.ispGainR == a->ispGainR[0] &&
          ISP_IQParamCacheInit_OS04C10.ispGainStatic.ispGainB == a->ispGainB[0],
          "CamThink's OS04C10 table: automatic white balance off, fixed on D65");
    for (int i = 0; i < 4; i++) {
        const ISP_AWBAlgoTypeDef *imx = &ISP_IQParamCacheInit_IMX335.AWBAlgo;
        CHECK(imx->referenceColorTemp[i] != 3800, "no IMX335 profile is 3800 K (%s %u K)", imx->label[i],
              (unsigned)imx->referenceColorTemp[i]);
    }
    /* ST's own check on CamThink's order (D65, TL84, A): red to blue rises, so ISP_AWB_Init refuses it */
    ISP_AWBAlgoTypeDef raw = *a;
    raw.enable = 1;
    CHECK(ISP_AWB_Init(&raw) == ISP_ERR_AWB, "the table as CamThink lists it: ISP_AWB_Init refuses it (order)");
}

static void test_os04c10_bench(void)
{
    printf("== set_image on the OS04C10, the bench session again (4000 K LED panels: the tuning's TL84 white) ==\n");
    g_regs = true;
    const uint8_t panel[3] = { 47, 71, 43 };   /* the OS04C10 tuning's own TL84 (3800 K) reference */
    const ss_wb_t seq[] = { SS_WB_AUTO, SS_WB_DAYLIGHT, SS_WB_NEUTRAL, SS_WB_OFFICE, SS_WB_WARM };
    uint32_t gains[5][3];
    uint32_t temps[5];
    for (int i = 0; i < 5; i++) {
        ss_wb_t wb = seq[i];
        ISP_IQParamTypeDef iq = os_scene(wb);
        camera_start_st(&iq);
        run_t rr = run(panel, FRAMES);
        ss_image_report_t r = os_report(wb, rr.last);
        cJSON *o = cJSON_CreateObject();
        ss_image_report_json(o, &r);
        cJSON *img = cJSON_GetObjectItem(o, "image");
        char *line = cJSON_PrintUnformatted(img);
        printf("  wb %-8s %s\n", ss_wb_name(wb), line);
        cJSON_free(line);
        cJSON_Delete(o);
        gains[i][0] = r.gain_r; gains[i][1] = r.gain_g; gains[i][2] = r.gain_b;
        temps[i] = r.color_temp;

        /* the report says what the ISP does */
        CHECK(r.awb_enabled == (g_iq.AWBAlgo.enable != 0), "%s: awb_enabled is the ISP's", ss_wb_name(wb));
        CHECK(r.gain_on && r.gain_r == g_gain.ispGainR && r.gain_g == g_gain.ispGainG && r.gain_b == g_gain.ispGainB,
              "%s: wb_gains are the gain stage's", ss_wb_name(wb));
        CHECK(r.profile >= 0 && r.profile_label[0], "%s: wb_profile named (not null)", ss_wb_name(wb));
        if (wb == SS_WB_AUTO) {
            CHECK(r.awb_enabled && r.awb_ok && rr.errors == 0, "auto: ST's automatic white balance runs (%d errors)",
                  rr.errors);
            CHECK(r.color_temp == 3800 && strcmp(r.profile_label, "TL84") == 0 &&
                  r.gain_r == st_gain_through_registers(181000000) && r.gain_b == st_gain_through_registers(190000000),
                  "auto under the TL84 white: TL84, 3800 K (%s, %u K)", r.profile_label, (unsigned)r.color_temp);
        } else {
            CHECK(!r.awb_enabled, "%s: manual", ss_wb_name(wb));
            CHECK(r.color_temp == ss_wb_target_k(wb) || (wb == SS_WB_DAYLIGHT && r.color_temp == 6500),
                  "%s: %u K, the preset's (%u K)", ss_wb_name(wb), (unsigned)r.color_temp,
                  (unsigned)ss_wb_target_k(wb));
            CHECK(g_ref_temp == r.color_temp, "%s: ST's GET /api/v1/isp/awb shows the same %u K", ss_wb_name(wb),
                  (unsigned)g_ref_temp);
        }
    }
    CHECK(gains[1][0] == st_gain_through_registers(220000000) && gains[1][2] == st_gain_through_registers(145000000) &&
          temps[1] == 6500, "daylight: D65 exactly, as before");
    for (int i = 1; i < 5; i++) {
        for (int j = i + 1; j < 5; j++) {
            CHECK(memcmp(gains[i], gains[j], sizeof(gains[i])) != 0 && temps[i] != temps[j],
                  "%s and %s are different white balances", ss_wb_name(seq[i]), ss_wb_name(seq[j]));
        }
    }
    /* colder presets need less red and more blue */
    CHECK(gains[4][0] < gains[3][0] && gains[3][0] < gains[2][0] && gains[2][0] < gains[1][0] &&
          gains[4][2] > gains[3][2] && gains[3][2] > gains[2][2] && gains[2][2] > gains[1][2],
          "warm, office, neutral, daylight: red gain rises and blue falls in that order");
    g_regs = false;
}

static void test_os04c10_auto(void)
{
    printf("== wb auto on the OS04C10, ST's algorithm frame by frame (%d frames each) ==\n", FRAMES);
    g_regs = true;
    const ISP_AWBAlgoTypeDef *full = &ISP_IQParamCacheInit_OS04C10.AWBAlgo;
    const ISP_IQParamTypeDef iq = os_scene(SS_WB_AUTO);
    CHECK(iq.AWBAlgo.enable == 1, "the auto tuning has the automatic white balance on");
    struct { const char *what; int prof; } sc[] = { { "A 2500 K", 2 }, { "TL84 3800 K", 1 }, { "D65 6500 K", 0 } };
    for (size_t i = 0; i < 3; i++) {
        const uint8_t *s = full->referenceRGB[sc[i].prof];
        camera_start_st(&iq);
        run_t r = run(s, FRAMES);
        print_run(sc[i].what, s, &r);
        CHECK(r.errors == 0 && r.settled > 0 && r.settled <= 10, "%s: starts, settles by frame %d", sc[i].what,
              r.settled);
        CHECK(r.temp == full->referenceColorTemp[sc[i].prof] && r.ccm.enable &&
              memcmp(r.ccm.coeff, full->coeff[sc[i].prof], sizeof(r.ccm.coeff)) == 0 &&
              r.gain.ispGainR == st_gain_through_registers(full->ispGainR[sc[i].prof]) &&
              r.gain.ispGainB == st_gain_through_registers(full->ispGainB[sc[i].prof]),
              "%s: CamThink's own %s gains and matrix (%u K)", sc[i].what, full->label[sc[i].prof], (unsigned)r.temp);
    }

    printf("  -- a preset, then set_image wb auto on the running camera (camera_apply_isp_iq_runtime) --\n");
    for (int k = 1; k < SS_WB_COUNT; k++) {
        ISP_IQParamTypeDef pre = os_scene((ss_wb_t)k);
        camera_start_st(&pre);
        run((const uint8_t *)full->referenceRGB[2], 30);
        /* the hot-swap's "back to automatic" branch: gains and matrix off, the auto list, reconfigure */
        ISP_ISPGainTypeDef off_gain = { 0 };
        ISP_ColorConvTypeDef off_ccm = { 0 };
        ISP_SVC_ISP_SetGain(NULL, &off_gain);
        ISP_SVC_ISP_SetColorConv(NULL, &off_ccm);
        g_iq.ispGainStatic = iq.ispGainStatic;
        g_iq.colorConvStatic = iq.colorConvStatic;
        g_iq.AWBAlgo = iq.AWBAlgo;
        CHECK(pre.AWBAlgo.enable == 0 && iq.AWBAlgo.enable, "%s to auto: takes the hot-swap's way back",
              ss_wb_name((ss_wb_t)k));
        g_iq.AWBAlgo.enable = ISP_AWB_ENABLE_RECONFIGURE;
        run_t r = run(full->referenceRGB[1], 60);
        ss_image_report_t rep = os_report(SS_WB_AUTO, r.last);
        printf("  from %-8s under TL84: %u K by frame %d, report awb_enabled %d, wb_profile %s\n",
               ss_wb_name((ss_wb_t)k), (unsigned)r.temp, r.settled, rep.awb_enabled,
               rep.profile >= 0 ? rep.profile_label : "null");
        CHECK(r.errors == 0 && abs((int)r.temp - 3800) <= 100 && rep.awb_enabled && rep.awb_ok,
              "from %s back to auto: TL84 (%u K), reported auto", ss_wb_name((ss_wb_t)k), (unsigned)r.temp);
    }
    g_regs = false;
}

static void test_os04c10_parts(void)
{
    printf("== the parts: register rounding, the auto list, the presets, the report ==\n");
    /* ss_image_gain_in_isp is ST's own conversion */
    int bad = 0;
    for (uint32_t g = 0; g <= 800000000u; g += 997u * 1009u) {
        if (ss_image_gain_in_isp(g) != st_gain_through_registers(g)) bad++;
    }
    const uint32_t edge[] = { 0, 1, 78125, 100000000, 199999999, 200000000, 218750000, 220000000, 245000000, 799999999 };
    for (size_t i = 0; i < sizeof(edge) / sizeof(edge[0]); i++) {
        if (ss_image_gain_in_isp(edge[i]) != st_gain_through_registers(edge[i])) bad++;
    }
    CHECK(bad == 0, "ss_image_gain_in_isp matches ST's To_Shift_Multiplier and From_Shift_Multiplier (%d differ)", bad);

    /* the auto list on the OS04C10: all three measured profiles, warmest first, the algorithm on */
    const ISP_AWBAlgoTypeDef *full = &ISP_IQParamCacheInit_OS04C10.AWBAlgo;
    ISP_IQParamTypeDef iq = ISP_IQParamCacheInit_OS04C10;
    char why[64];
    CHECK(ss_image_iq_awb_auto(&iq, why, sizeof(why)) == 3 && why[0] == '\0' && iq.AWBAlgo.enable == 1,
          "OS04C10: three profiles, on (%s)", why);
    const ISP_AWBAlgoTypeDef *a = &iq.AWBAlgo;
    const int from[3] = { 2, 1, 0 };
    for (int i = 0; i < 3; i++) {
        CHECK(strcmp(a->label[i], full->label[from[i]]) == 0 && a->referenceColorTemp[i] == full->referenceColorTemp[from[i]] &&
              a->ispGainR[i] == full->ispGainR[from[i]] && a->ispGainB[i] == full->ispGainB[from[i]] &&
              memcmp(a->coeff[i], full->coeff[from[i]], sizeof(a->coeff[i])) == 0 &&
              memcmp(a->referenceRGB[i], full->referenceRGB[from[i]], 3) == 0,
              "slot %d is CamThink's %s, whole", i, full->label[from[i]]);
    }
    ISP_AWBAlgoTypeDef chk = iq.AWBAlgo;
    CHECK(ISP_AWB_Init(&chk) == ISP_OK, "ST's ISP_AWB_Init accepts it");
    ISP_IQParamTypeDef again = iq;
    CHECK(ss_image_iq_awb_auto(&again, why, sizeof(why)) == 3 && memcmp(&again, &iq, sizeof(iq)) == 0, "a second time: the same");
    /* nothing else in the tuning moves */
    ISP_IQParamTypeDef rest = iq;
    rest.AWBAlgo = ISP_IQParamCacheInit_OS04C10.AWBAlgo;
    CHECK(memcmp(&rest, &ISP_IQParamCacheInit_OS04C10, sizeof(rest)) == 0, "only the white balance list and its switch change");

    /* the IMX335: what 9012 gave (D65 out, A, TL84, D50), now with the switch on as it already was */
    ISP_IQParamTypeDef imx = ISP_IQParamCacheInit_IMX335, imx12 = ISP_IQParamCacheInit_IMX335;
    ss_image_iq_awb_drop_unreferenced(&imx12, NULL, 0);
    CHECK(ss_image_iq_awb_auto(&imx, why, sizeof(why)) == 3 && memcmp(&imx, &imx12, sizeof(imx)) == 0,
          "IMX335: exactly 9012's list");

    /* a list ST would still refuse: left exactly as it was */
    ISP_IQParamTypeDef badl = ISP_IQParamCacheInit_OS04C10;
    badl.AWBAlgo.referenceRGB[1][0] = 30;   /* TL84's red to blue now below D65's */
    ISP_IQParamTypeDef before = badl;
    CHECK(ss_image_iq_awb_auto(&badl, why, sizeof(why)) == -1 && memcmp(&badl, &before, sizeof(badl)) == 0 &&
          strstr(why, "colour order"), "a list ST refuses: untouched, and why (%s)", why);
    ISP_IQParamTypeDef none = ISP_IQParamCacheInit_OS04C10;
    memset(none.AWBAlgo.referenceRGB, 0, sizeof(none.AWBAlgo.referenceRGB));
    before = none;
    CHECK(ss_image_iq_awb_auto(&none, why, sizeof(why)) == -1 && memcmp(&none, &before, sizeof(none)) == 0,
          "no measured profile: untouched (%s)", why);
    CHECK(ss_image_iq_awb_auto(NULL, why, sizeof(why)) == -1, "NULL");

    /* the presets */
    struct { ss_wb_t wb; int lo, hi; uint32_t pm, temp; const char *label; } want[] = {
        { SS_WB_WARM,     2, 1, 359, 2850, "A+TL84" },
        { SS_WB_OFFICE,   1, 0, 120, 4000, "TL84+D65" },
        { SS_WB_NEUTRAL,  1, 0, 578, 5000, "TL84+D65" },
        { SS_WB_DAYLIGHT, 0, -1, 0, 6500, "D65" },
    };
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        ISP_ISPGainTypeDef g;
        ISP_ColorConvTypeDef cc;
        ss_image_wb_fix_t f;
        char label[32];
        bool ok = ss_image_wb_preset(full, want[i].wb, &g, &cc, &f);
        ss_image_wb_fix_label(full, &f, label, sizeof(label));
        printf("  %-8s %-9s %u K, %3u per mille, gains %.4f %.4f %.4f\n", ss_wb_name(want[i].wb), label,
               (unsigned)f.temp, (unsigned)f.permille, g.ispGainR / 1e8, g.ispGainG / 1e8, g.ispGainB / 1e8);
        CHECK(ok && f.lo == want[i].lo && f.hi == want[i].hi && f.permille == want[i].pm && f.temp == want[i].temp &&
              strcmp(label, want[i].label) == 0 && g.enable && cc.enable,
              "%s: %s at %u K", ss_wb_name(want[i].wb), want[i].label, (unsigned)want[i].temp);
        if (want[i].hi >= 0) {
            int lo = want[i].lo, hi = want[i].hi;
            CHECK(g.ispGainR > full->ispGainR[lo] && g.ispGainR < full->ispGainR[hi] &&
                  g.ispGainB < full->ispGainB[lo] && g.ispGainB > full->ispGainB[hi] && g.ispGainG == 100000000,
                  "%s: gains between %s's and %s's", ss_wb_name(want[i].wb), full->label[lo], full->label[hi]);
            bool between = true;
            for (int r = 0; r < 3; r++) {
                for (int c = 0; c < 3; c++) {
                    int32_t x = full->coeff[lo][r][c], y = full->coeff[hi][r][c], v = cc.coeff[r][c];
                    if (v < (x < y ? x : y) || v > (x < y ? y : x)) between = false;
                }
            }
            CHECK(between, "%s: every matrix coefficient between the two", ss_wb_name(want[i].wb));
        } else {
            CHECK(g.ispGainR == full->ispGainR[want[i].lo] && g.ispGainB == full->ispGainB[want[i].lo] &&
                  memcmp(cc.coeff, full->coeff[want[i].lo], sizeof(cc.coeff)) == 0, "%s: the profile as it is",
                  ss_wb_name(want[i].wb));
        }
        /* the tuning reads back as this preset */
        ISP_IQParamTypeDef t = os_scene(want[i].wb);
        ss_image_wb_fix_t back;
        CHECK(ss_image_iq_manual_fix(&t, &back) && back.lo == f.lo && back.hi == f.hi && back.temp == f.temp &&
              ss_image_iq_note_temp(&t) == want[i].temp, "%s: read back from the tuning", ss_wb_name(want[i].wb));
    }
    ss_image_wb_fix_t f;
    CHECK(!ss_image_wb_preset(full, SS_WB_AUTO, NULL, NULL, &f) && !ss_image_wb_preset(NULL, SS_WB_OFFICE, NULL, NULL, &f),
          "auto and NULL: none");
    ISP_IQParamTypeDef au = os_scene(SS_WB_AUTO);
    CHECK(!ss_image_iq_manual_fix(&au, &f) && ss_image_iq_note_temp(&au) == 0, "auto: no fixed white balance");
    ISP_IQParamTypeDef gray = os_scene(SS_WB_OFFICE);
    gray.colorConvStatic.coeff[0][0] = 29900000;
    CHECK(!ss_image_iq_manual_fix(&gray, &f), "grayscale's matrix: no preset");

    /* the IMX335 presets are 9011's exactly: each on one profile */
    for (int wb = SS_WB_WARM; wb < SS_WB_COUNT; wb++) {
        const ISP_AWBAlgoTypeDef *im = &ISP_IQParamCacheInit_IMX335.AWBAlgo;
        ss_image_wb_fix_t fi;
        ss_image_wb_preset(im, (ss_wb_t)wb, NULL, NULL, &fi);
        CHECK(fi.hi == -1 && fi.lo == ss_image_pick_profile(im->referenceColorTemp, im->ispGainR, im->ispGainG, im->ispGainB,
                                                            (ss_wb_t)wb),
              "IMX335 %s: %s, as 9011", ss_wb_name((ss_wb_t)wb), im->label[fi.lo]);
    }

    /* the report: a gain set on ST's page to a profile reads as that profile; anything else as none */
    g_regs = true;
    ISP_IQParamTypeDef off = os_scene(SS_WB_DAYLIGHT);
    camera_start_st(&off);
    ISP_ISPGainTypeDef tl = { .enable = 1, .ispGainR = full->ispGainR[1], .ispGainG = full->ispGainG[1], .ispGainB = full->ispGainB[1] };
    ISP_SVC_ISP_SetGain(NULL, &tl);
    g_ref_temp = 3800;
    ss_image_report_t r = os_report(SS_WB_DAYLIGHT, ISP_OK);
    CHECK(r.profile == 1 && strcmp(r.profile_label, "TL84") == 0 && r.color_temp == 3800,
          "gains changed behind the preset's back to TL84's: TL84 (%s)", r.profile_label);
    ISP_ISPGainTypeDef odd = { .enable = 1, .ispGainR = 150000000, .ispGainG = 100000000, .ispGainB = 150000000 };
    ISP_SVC_ISP_SetGain(NULL, &odd);
    g_ref_temp = 0;
    r = os_report(SS_WB_DAYLIGHT, ISP_OK);
    CHECK(r.profile == -1 && r.color_temp == 0, "gains set by hand: wb_profile null, no colour temperature");
    g_regs = false;

    r.sensor[0] = '\0';
    cJSON *o = cJSON_CreateObject();
    ss_image_report_json(o, &r);
    char *js = cJSON_PrintUnformatted(o);
    CHECK(!strstr(js, "\"sensor\""), "no sensor name: no field");
    cJSON_free(js);
    cJSON_Delete(o);
    snprintf(r.sensor, sizeof(r.sensor), "OS04C10");
    o = cJSON_CreateObject();
    ss_image_report_json(o, &r);
    js = cJSON_PrintUnformatted(o);
    CHECK(strstr(js, "\"isp_mode\":\"indoor\",\"sensor\":\"OS04C10\""), "the sensor named: %s", js);
    cJSON_free(js);
    cJSON_Delete(o);
}

int main(void)
{
    test_before();
    test_scenes();
    test_changes();
    test_os04c10_numbers();
    test_os04c10_bench();
    test_os04c10_auto();
    test_os04c10_parts();
    if (failures) printf("%d of %d white balance checks FAILED\n", failures, checks);
    else printf("All %d white balance checks passed\n", checks);
    return failures ? 1 : 0;
}
