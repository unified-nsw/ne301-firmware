/**
 * @file ss_image_isp.c
 * @brief SiteSentry fork (us-v4.3.1-11): a set_image setting on the ISP's tuning. See ss_image_isp.h.
 */
#include "ss_image_isp.h"
#include <string.h>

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

int ss_image_overlay_iq(ISP_IQParamTypeDef *iq, const ss_image_cfg_t *cfg)
{
    if (!iq || !cfg) return -1;

    iq->AECAlgo.antiFlickerFreq = (ISP_AntiFlickerTypeDef)ss_flicker_hz(cfg->flicker);

    if (cfg->wb == SS_WB_AUTO) return -1;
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
