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

int ss_image_iq_awb_drop_unreferenced(ISP_IQParamTypeDef *iq, char *dropped, size_t dropped_len)
{
    if (dropped && dropped_len) dropped[0] = '\0';
    if (!iq) return 0;
    ISP_AWBAlgoTypeDef *a = &iq->AWBAlgo;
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

int ss_image_overlay_iq(ISP_IQParamTypeDef *iq, const ss_image_cfg_t *cfg)
{
    if (!iq || !cfg) return -1;

    iq->AECAlgo.antiFlickerFreq = (ISP_AntiFlickerTypeDef)ss_flicker_hz(cfg->flicker);

    if (cfg->wb == SS_WB_AUTO) {
        /* us-v4.3.1-12: let the automatic white balance start (docs/SITESENTRY.md, 9012) */
        (void)ss_image_iq_awb_drop_unreferenced(iq, NULL, 0);
        return -1;
    }
    int p = ss_image_iq_pick_profile(iq, cfg->wb);
    if (p < 0) return -1;

    /* as ISP_SetWBRefMode(hIsp, 0, temp) in isp_core.c, but in the tuning, so ISP_Start applies it */
    iq->AWBAlgo.enable = 0;
    iq->ispGainStatic.enable = 1;
    iq->ispGainStatic.ispGainR = iq->AWBAlgo.ispGainR[p];
    iq->ispGainStatic.ispGainG = iq->AWBAlgo.ispGainG[p];
    iq->ispGainStatic.ispGainB = iq->AWBAlgo.ispGainB[p];
    iq->colorConvStatic.enable = 1;
    memcpy(iq->colorConvStatic.coeff, iq->AWBAlgo.coeff[p], sizeof(iq->colorConvStatic.coeff));
    return p;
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
