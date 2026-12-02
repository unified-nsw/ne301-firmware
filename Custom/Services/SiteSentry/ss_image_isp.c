/**
 * @file ss_image_isp.c
 * @brief SiteSentry fork (us-v4.3.1-11, -12): a set_image setting on the ISP's tuning. See ss_image_isp.h.
 */
#include "ss_image_isp.h"
#include <string.h>
#include <stdio.h>

int ss_image_iq_pick_profile(const ISP_IQParamTypeDef *iq, ss_wb_t wb)
{
    if (!iq) return -1;
    return ss_image_pick_profile(iq->AWBAlgo.referenceColorTemp, iq->AWBAlgo.ispGainR,
                                 iq->AWBAlgo.ispGainG, iq->AWBAlgo.ispGainB, wb);
}

bool ss_image_iq_awb_check(const ISP_IQParamTypeDef *iq, char *why, size_t why_len)
{
    if (!iq) return false;
    char labels[SS_IMAGE_PROFILES][32];
    for (int i = 0; i < SS_IMAGE_PROFILES; i++) {
        memcpy(labels[i], iq->AWBAlgo.label[i], sizeof(labels[i]) - 1);
        labels[i][sizeof(labels[i]) - 1] = '\0';
    }
    return ss_image_awb_check(iq->AWBAlgo.referenceColorTemp,
                              (const uint8_t (*)[3])iq->AWBAlgo.referenceRGB, (const char (*)[32])labels,
                              why, why_len);
}

static bool unreferenced(const ISP_AWBAlgoTypeDef *a, int i)
{
    return a->referenceRGB[i][0] == 0 && a->referenceRGB[i][1] == 0 && a->referenceRGB[i][2] == 0;
}

static int drop_unreferenced(ISP_AWBAlgoTypeDef *a, char *dropped, size_t dropped_len)
{
    int n = 0, keep = 0;
    while (n < SS_IMAGE_PROFILES && a->referenceColorTemp[n] != 0) n++;
    for (int i = 0; i < n; i++) {
        if (!unreferenced(a, i)) keep++;
    }
    if (keep == n || keep == 0) return 0;

    ISP_AWBAlgoTypeDef out = *a;
    size_t used = 0;
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (unreferenced(a, i)) {
            if (dropped && dropped_len > used + 1) {
                snprintf(dropped + used, dropped_len - used, "%s%.31s (%u K)", used ? ", " : "",
                         a->label[i], (unsigned)a->referenceColorTemp[i]);
                used = strlen(dropped);
            }
            continue;
        }
        memcpy(out.label[k], a->label[i], sizeof(out.label[k]));
        out.referenceColorTemp[k] = a->referenceColorTemp[i];
        out.ispGainR[k] = a->ispGainR[i];
        out.ispGainG[k] = a->ispGainG[i];
        out.ispGainB[k] = a->ispGainB[i];
        memcpy(out.coeff[k], a->coeff[i], sizeof(out.coeff[k]));
        memcpy(out.referenceRGB[k], a->referenceRGB[i], sizeof(out.referenceRGB[k]));
        k++;
    }
    for (; k < n; k++) {   /* the slots freed at the end, as ST's tables have them */
        memset(out.label[k], 0, sizeof(out.label[k]));
        snprintf(out.label[k], sizeof(out.label[k]), "Free slot");
        out.referenceColorTemp[k] = 0;
        out.ispGainR[k] = out.ispGainG[k] = out.ispGainB[k] = 0;
        memset(out.coeff[k], 0, sizeof(out.coeff[k]));
        memset(out.referenceRGB[k], 0, sizeof(out.referenceRGB[k]));
    }
    *a = out;
    return n - keep;
}

int ss_image_iq_awb_drop_unreferenced(ISP_IQParamTypeDef *iq, char *dropped, size_t dropped_len)
{
    if (dropped && dropped_len) dropped[0] = '\0';
    if (!iq) return 0;
    return drop_unreferenced(&iq->AWBAlgo, dropped, dropped_len);
}

static void swap_profiles(ISP_AWBAlgoTypeDef *a, int i, int j)
{
    char label[ISP_AWB_PROFILE_ID_MAX_LENGTH];
    memcpy(label, a->label[i], sizeof(label));
    memcpy(a->label[i], a->label[j], sizeof(label));
    memcpy(a->label[j], label, sizeof(label));
    uint32_t t;
    t = a->referenceColorTemp[i]; a->referenceColorTemp[i] = a->referenceColorTemp[j]; a->referenceColorTemp[j] = t;
    t = a->ispGainR[i]; a->ispGainR[i] = a->ispGainR[j]; a->ispGainR[j] = t;
    t = a->ispGainG[i]; a->ispGainG[i] = a->ispGainG[j]; a->ispGainG[j] = t;
    t = a->ispGainB[i]; a->ispGainB[i] = a->ispGainB[j]; a->ispGainB[j] = t;
    int32_t c[3][3];
    memcpy(c, a->coeff[i], sizeof(c));
    memcpy(a->coeff[i], a->coeff[j], sizeof(c));
    memcpy(a->coeff[j], c, sizeof(c));
    uint8_t rgb[3];
    memcpy(rgb, a->referenceRGB[i], sizeof(rgb));
    memcpy(a->referenceRGB[i], a->referenceRGB[j], sizeof(rgb));
    memcpy(a->referenceRGB[j], rgb, sizeof(rgb));
}

int ss_image_iq_awb_auto(ISP_IQParamTypeDef *iq, char *why, size_t why_len)
{
    if (why && why_len) why[0] = '\0';
    if (!iq) return -1;
    ISP_AWBAlgoTypeDef a = iq->AWBAlgo;
    (void)drop_unreferenced(&a, NULL, 0);
    int n = 0;
    while (n < SS_IMAGE_PROFILES && a.referenceColorTemp[n] != 0) n++;
    /* rising colour temperature (a stable insertion sort: equal ones keep their order) */
    for (int i = 1; i < n; i++) {
        for (int j = i; j > 0 && a.referenceColorTemp[j - 1] > a.referenceColorTemp[j]; j--) swap_profiles(&a, j - 1, j);
    }
    char labels[SS_IMAGE_PROFILES][32];
    for (int i = 0; i < SS_IMAGE_PROFILES; i++) {
        memcpy(labels[i], a.label[i], sizeof(labels[i]) - 1);
        labels[i][sizeof(labels[i]) - 1] = '\0';
    }
    if (!ss_image_awb_check(a.referenceColorTemp, (const uint8_t (*)[3])a.referenceRGB, (const char (*)[32])labels,
                            why, why_len)) {
        return -1;
    }
    a.enable = 1;
    iq->AWBAlgo = a;
    return n;
}

/* a + (b - a) * permille / 1000, rounded to the nearest */
static int64_t mix(int64_t a, int64_t b, uint32_t permille)
{
    int64_t d = (b - a) * (int64_t)permille;
    return a + (d >= 0 ? (d + 500) / 1000 : -((-d + 500) / 1000));
}

bool ss_image_wb_preset(const ISP_AWBAlgoTypeDef *a, ss_wb_t wb, ISP_ISPGainTypeDef *gain,
                        ISP_ColorConvTypeDef *ccm, ss_image_wb_fix_t *fix)
{
    uint32_t want = ss_wb_target_k(wb);
    if (!a || want == 0) return false;
    /* the usable profiles in rising colour temperature (the first of equal ones) */
    int idx[SS_IMAGE_PROFILES];
    int n = 0;
    for (int i = 0; i < SS_IMAGE_PROFILES && a->referenceColorTemp[i] != 0; i++) {
        if (a->ispGainR[i] == 0 || a->ispGainG[i] == 0 || a->ispGainB[i] == 0) continue;
        int k = n++;
        while (k > 0 && a->referenceColorTemp[idx[k - 1]] > a->referenceColorTemp[i]) { idx[k] = idx[k - 1]; k--; }
        idx[k] = i;
    }
    if (n == 0) return false;

    ss_image_wb_fix_t f = { .lo = idx[0], .hi = -1, .permille = 0, .temp = 0 };
    for (int k = 0; k < n; k++) {
        uint32_t t = a->referenceColorTemp[idx[k]];
        if (want <= t) { f.lo = idx[k]; break; }            /* on it, or below the warmest */
        f.lo = idx[k];                                        /* above it: the next one decides */
        if (k + 1 < n && want < a->referenceColorTemp[idx[k + 1]]) {
            uint32_t t_hi = a->referenceColorTemp[idx[k + 1]];
            /* the share of the cooler one in mired: (1/t - 1/want) / (1/t - 1/t_hi) */
            uint64_t num = (uint64_t)(want - t) * t_hi * 1000u;
            uint64_t den = (uint64_t)want * (t_hi - t);
            uint32_t pm = (uint32_t)((num + den / 2u) / den);
            if (pm >= 1000u) { f.lo = idx[k + 1]; }
            else if (pm > 0u) { f.hi = idx[k + 1]; f.permille = pm; }
            break;
        }
    }
    f.temp = f.hi < 0 ? a->referenceColorTemp[f.lo] : want;

    if (gain) {
        gain->enable = 1;
        if (f.hi < 0) {
            gain->ispGainR = a->ispGainR[f.lo];
            gain->ispGainG = a->ispGainG[f.lo];
            gain->ispGainB = a->ispGainB[f.lo];
        } else {
            gain->ispGainR = (uint32_t)mix(a->ispGainR[f.lo], a->ispGainR[f.hi], f.permille);
            gain->ispGainG = (uint32_t)mix(a->ispGainG[f.lo], a->ispGainG[f.hi], f.permille);
            gain->ispGainB = (uint32_t)mix(a->ispGainB[f.lo], a->ispGainB[f.hi], f.permille);
        }
    }
    if (ccm) {
        ccm->enable = 1;
        for (int r = 0; r < 3; r++) {
            for (int c = 0; c < 3; c++) {
                ccm->coeff[r][c] = f.hi < 0 ? a->coeff[f.lo][r][c]
                                            : (int32_t)mix(a->coeff[f.lo][r][c], a->coeff[f.hi][r][c], f.permille);
            }
        }
    }
    if (fix) *fix = f;
    return true;
}

size_t ss_image_wb_fix_label(const ISP_AWBAlgoTypeDef *a, const ss_image_wb_fix_t *fix, char *buf, size_t len)
{
    if (!buf || len == 0) return 0;
    buf[0] = '\0';
    if (!a || !fix || fix->lo < 0 || fix->lo >= SS_IMAGE_PROFILES) return 0;
    int n;
    if (fix->hi < 0 || fix->hi >= SS_IMAGE_PROFILES) {
        n = snprintf(buf, len, "%.31s", a->label[fix->lo]);
    } else {
        n = snprintf(buf, len, "%.15s+%.15s", a->label[fix->lo], a->label[fix->hi]);
    }
    if (n < 0) { buf[0] = '\0'; return 0; }
    return (size_t)n < len ? (size_t)n : len - 1;
}

bool ss_image_iq_manual_fix(const ISP_IQParamTypeDef *iq, ss_image_wb_fix_t *fix)
{
    if (!iq || iq->AWBAlgo.enable || !iq->ispGainStatic.enable || !iq->colorConvStatic.enable) return false;
    int p = ss_image_iq_manual_profile(iq);
    if (p >= 0) {
        if (fix) { fix->lo = p; fix->hi = -1; fix->permille = 0; fix->temp = iq->AWBAlgo.referenceColorTemp[p]; }
        return true;
    }
    for (int wb = SS_WB_AUTO + 1; wb < SS_WB_COUNT; wb++) {
        ISP_ISPGainTypeDef g;
        ISP_ColorConvTypeDef cc;
        ss_image_wb_fix_t f;
        if (!ss_image_wb_preset(&iq->AWBAlgo, (ss_wb_t)wb, &g, &cc, &f) || f.hi < 0) continue;
        if (g.ispGainR == iq->ispGainStatic.ispGainR && g.ispGainG == iq->ispGainStatic.ispGainG &&
            g.ispGainB == iq->ispGainStatic.ispGainB &&
            memcmp(cc.coeff, iq->colorConvStatic.coeff, sizeof(cc.coeff)) == 0) {
            if (fix) *fix = f;
            return true;
        }
    }
    return false;
}

int ss_image_overlay_iq(ISP_IQParamTypeDef *iq, const ss_image_cfg_t *cfg)
{
    if (!iq || !cfg) return -1;

    iq->AECAlgo.antiFlickerFreq = (ISP_AntiFlickerTypeDef)ss_flicker_hz(cfg->flicker);

    if (cfg->wb == SS_WB_AUTO) {
        /* us-v4.3.1-13: the automatic white balance on, with a list ST's code starts with, on
         * whichever tuning the sensor has (docs/SITESENTRY.md, 9013) */
        (void)ss_image_iq_awb_auto(iq, NULL, 0);
        return -1;
    }
    ISP_ISPGainTypeDef g;
    ISP_ColorConvTypeDef cc;
    ss_image_wb_fix_t f;
    if (!ss_image_wb_preset(&iq->AWBAlgo, cfg->wb, &g, &cc, &f)) return -1;

    /* as ISP_SetWBRefMode(hIsp, 0, temp) in isp_core.c, but in the tuning, so ISP_Start applies it */
    iq->AWBAlgo.enable = 0;
    iq->ispGainStatic = g;
    iq->colorConvStatic = cc;
    return f.lo;
}

int ss_image_iq_manual_profile(const ISP_IQParamTypeDef *iq)
{
    if (!iq || iq->AWBAlgo.enable) return -1;
    if (!iq->ispGainStatic.enable || !iq->colorConvStatic.enable) return -1;
    for (int i = 0; i < SS_IMAGE_PROFILES && iq->AWBAlgo.referenceColorTemp[i] != 0; i++) {
        if (iq->ispGainStatic.ispGainR == iq->AWBAlgo.ispGainR[i] &&
            iq->ispGainStatic.ispGainG == iq->AWBAlgo.ispGainG[i] &&
            iq->ispGainStatic.ispGainB == iq->AWBAlgo.ispGainB[i] &&
            memcmp(iq->colorConvStatic.coeff, iq->AWBAlgo.coeff[i], sizeof(iq->colorConvStatic.coeff)) == 0) {
            return i;
        }
    }
    return -1;
}

uint32_t ss_image_iq_note_temp(const ISP_IQParamTypeDef *iq)
{
    ss_image_wb_fix_t f;
    return ss_image_iq_manual_fix(iq, &f) ? f.temp : 0;
}

void ss_image_report_wb(ss_image_report_t *r, const ISP_IQParamTypeDef *iq, const ss_image_isp_now_t *now)
{
    if (!r || !iq || !now) return;
    r->profile = -1;
    r->profile_label[0] = '\0';
    r->color_temp = 0;
    r->awb_problem[0] = '\0';
    r->awb_enabled = iq->AWBAlgo.enable != 0;
    r->awb_ok = ss_image_iq_awb_check(iq, r->awb_problem, sizeof(r->awb_problem));
    /* us-v4.3.1-12: and ST's algorithm agrees (its error is in the ISP's status every frame) */
    if (r->awb_ok && r->awb_enabled && now->awb_error) {
        r->awb_ok = false;
        snprintf(r->awb_problem, sizeof(r->awb_problem), "the ISP refused its tuning");
    }
    r->flicker_hz = (uint32_t)iq->AECAlgo.antiFlickerFreq;

    r->gain_on = now->gain.enable != 0;
    r->gain_r = r->gain_on ? now->gain.ispGainR : 0;
    r->gain_g = r->gain_on ? now->gain.ispGainG : 0;
    r->gain_b = r->gain_on ? now->gain.ispGainB : 0;
    r->ccm_on = now->ccm_on;

    const ISP_AWBAlgoTypeDef *a = &iq->AWBAlgo;
    ss_image_wb_fix_t f = { .lo = -1, .hi = -1, .permille = 0, .temp = 0 };
    if (!r->awb_enabled) {
        /* manual. us-v4.3.1-13: the gains read back went through the ISP's registers (1/128
         * steps), so they are compared with the tuning's as the registers hold them; 9012 compared
         * them as they are, never matched, and reported wb_profile null. First the tuning's fixed
         * white balance (a preset, from the first frame), when the gain stage holds it; */
        if (r->gain_on && ss_image_iq_manual_fix(iq, &f) &&
            (r->gain_r != ss_image_gain_in_isp(iq->ispGainStatic.ispGainR) ||
             r->gain_g != ss_image_gain_in_isp(iq->ispGainStatic.ispGainG) ||
             r->gain_b != ss_image_gain_in_isp(iq->ispGainStatic.ispGainB))) {
            f.lo = -1;
        }
        /* then a profile the gain stage holds (ST's page, ISP_SetWBRefMode) */
        for (int i = 0; f.lo < 0 && r->gain_on && i < SS_IMAGE_PROFILES && a->referenceColorTemp[i] != 0; i++) {
            if (r->gain_r == ss_image_gain_in_isp(a->ispGainR[i]) && r->gain_g == ss_image_gain_in_isp(a->ispGainG[i]) &&
                r->gain_b == ss_image_gain_in_isp(a->ispGainB[i])) {
                f.lo = i; f.hi = -1; f.permille = 0; f.temp = a->referenceColorTemp[i];
            }
        }
        r->color_temp = f.lo >= 0 ? f.temp : now->ref_temp;
    } else if (r->awb_ok) {
        r->color_temp = now->awb_temp;
        for (int i = 0; r->color_temp && i < SS_IMAGE_PROFILES && a->referenceColorTemp[i] != 0; i++) {
            if (a->referenceColorTemp[i] == r->color_temp) { f.lo = i; break; }
        }
    }
    r->profile = f.lo;
    if (f.lo >= 0) ss_image_wb_fix_label(a, &f, r->profile_label, sizeof(r->profile_label));
}
