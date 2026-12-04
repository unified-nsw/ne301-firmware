#include "enc.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "stm32n6xx_hal.h"
#include "stm32n6xx_ll_venc.h"
#include "common_utils.h"
#include "ewl.h"
#include "camera.h"
#include "debug.h"
#include "mem.h"
#include "cmsis_os2.h"
#include "H264Instance.h"   /* SiteSentry fork (us-v4.3.1-21): the hardware QP sum */


#if !USE_H264_VENC
void JpegEnc_Trace(const char *msg)
{
    printf("%s \r\n", msg);
}

typedef struct jpegInfo_t
{
  uint32_t  frameSeqNum;
  uint32_t  frameHeader;
}jpegInfo_t;


typedef struct venc_jpeg_cfg_t
{
  JpegEncCfg                    cfgJpeg;
  jpegInfo_t                    cfgJpegInfo;
}venc_jpeg_cfg_t;

static JpegEncIn   jpegEncIn= {0};
static JpegEncOut  jpegEncOut= {0};
#endif

static uint8_t venc_out_buffer[VENC_OUT_BUFFER_SIZE] ALIGN_32 IN_PSRAM;

static enc_t g_enc = {0};

const osThreadAttr_t encTask_attributes = {
    .name = "encTask",
    .priority = (osPriority_t) osPriorityRealtime,
    .stack_size = 4 * 1024
};

static struct VENC_Context {
    H264EncInst hdl;
    JpegEncInst jdl;
    int is_sps_pps_done;
    int last_enc_ret;
    uint64_t pic_cnt;
    int gop_len;
    int fps;                    /* SiteSentry fork (us-v4.3.1-21): the rate control's tick rate */
    ss_venc_clock_t rc_clock;   /* real time between frames, in those ticks (ss_venc_clock_ticks) */
} VENC_Instance;

static uint32_t enc_now_ms(void);

#if !USE_H264_VENC
venc_jpeg_cfg_t hVencJpegPluginInstance={
	 .cfgJpeg.qLevel                           = 9,                                   // Quantization level (0 - 9)
//	 .cfgJpeg.inputWidth                       = 1920,                                // Number of pixels/line in input image
//	 .cfgJpeg.inputHeight                      = 1080,                                // Number of lines in input image
	 .cfgJpeg.frameType                        = JPEGENC_RGB565,                      // Input frame YUV / RGB format
//	 .cfgJpeg.codingWidth                      = 1920,                                // Width of encoded image
//	 .cfgJpeg.codingHeight                     = 1080,                                // Height of encoded image
	 .cfgJpeg.xOffset                          = 0,                                   // Pixels from top-left corner of input image
	 .cfgJpeg.yOffset                          = 0,                                   // to top-left corner of encoded image
	 .cfgJpeg.restartInterval                  = 0,                                   // Restart interval (MCU lines)
	 .cfgJpegInfo.frameHeader                  = 1,                                   // Enable/disable creation of frame headers 
	 .cfgJpegInfo.frameSeqNum                  = 1,                                   // Number of images to encode sequentially 0=Disabled
	 .cfgJpeg.rotation                         = JPEGENC_ROTATE_0,                    //  RGB to YUV conversion
	 .cfgJpeg.codingType                       = JPEGENC_WHOLE_FRAME,                 // Whole frame / restart interval
	 .cfgJpeg.codingMode                       = JPEGENC_420_MODE,                    //  4:2:0 / 4:2:2 coding
	 .cfgJpeg.unitsType                        = JPEGENC_DOTS_PER_INCH,               // Units for X & Y density in APP0
	 .cfgJpeg.markerType                       = JPEGENC_SINGLE_MARKER,               // Table marker type
	 .cfgJpeg.xDensity                         = 72,                                  // Horizontal pixel density
	 .cfgJpeg.yDensity                         = 72,                                  // Vertical pixel density
};
#endif

#pragma pack(2)
typedef struct _tagBITMAPINFOHEADER{
	unsigned long      biSize;
	long       biWidth;
	long       biHeight;
	unsigned short       biPlanes;
	unsigned short       biBitCount;
	unsigned long      biCompression;
	unsigned long      biSizeImage;
	long       biXPelsPerMeter;
	long       biYPelsPerMeter;
	unsigned long      biClrUsed;
	unsigned long      biClrImportant;
} T_BITMAPINFOHEADER;

typedef struct _tagBITMAPFILEHEADER {
	unsigned short    bfType;
	unsigned long   bfSize;
	unsigned short    bfReserved1;
	unsigned short    bfReserved2;
	unsigned long   bfOffBits;
} T_BITMAPFILEHEADER;
#pragma pack()

#if !USE_H264_VENC
static uint8_t encoder_jpeg_init(ENC_Conf_t *p_conf)
{
    int32_t  ret;

    hVencJpegPluginInstance.cfgJpeg.inputWidth = p_conf->width;
    hVencJpegPluginInstance.cfgJpeg.inputHeight = p_conf->height;
    hVencJpegPluginInstance.cfgJpeg.codingWidth = p_conf->width;
    hVencJpegPluginInstance.cfgJpeg.codingHeight = p_conf->height;
    
    hVencJpegPluginInstance.cfgJpeg.frameType    = (JpegEncFrameType)p_conf->type;
    
    
    ret = JpegEncInit(&hVencJpegPluginInstance.cfgJpeg, &VENC_Instance.jdl);
    if (ret != JPEGENC_OK)
    {
        printf("Error: JpegEncInit\n");
        return 0;
    }
    
    
    ret = JpegEncSetPictureSize(VENC_Instance.jdl, &hVencJpegPluginInstance.cfgJpeg);
    
    if(ret  != JPEGENC_OK)
    {
        printf("Error : JpegEncSetPictureSize \n");
        return 0;
    }
    memset(&jpegEncIn,0,sizeof(jpegEncIn));

    return 1;
}

int32_t encode_jpeg_frame(const void *pFrame2Encode, void *pOut, uint32_t szOut)
{
    int32_t ret=0;
    uint32_t *pOutpout;
    uint32_t  szOutpout;
    /* ATTENTION: the frame to encode must be in memory uncached */
    pOutpout = pOut;
    szOutpout = szOut;


    jpegEncIn.pOutBuf = (u8 *)pOutpout;
    jpegEncIn.busOutBuf = (uint32_t) pOutpout;
    jpegEncIn.outBufSize = szOutpout;

    jpegEncIn.busLum = (uint32_t)pFrame2Encode; 
    jpegEncIn.busCb = jpegEncIn.busLum + hVencJpegPluginInstance.cfgJpeg.inputWidth * hVencJpegPluginInstance.cfgJpeg.inputHeight;
    jpegEncIn.busCr = jpegEncIn.busCb + (hVencJpegPluginInstance.cfgJpeg.inputWidth/2) * (hVencJpegPluginInstance.cfgJpeg.inputHeight/2);
    jpegEncIn.frameHeader = hVencJpegPluginInstance.cfgJpegInfo.frameHeader;
    
    
    /* Loop until the frame is ready, seveal loop in case of slicing configuration */
    do
    {
        ret = JpegEncEncode(VENC_Instance.jdl, &jpegEncIn, &jpegEncOut, NULL, NULL);
        switch (ret)
        {
        case JPEGENC_RESTART_INTERVAL:
        case JPEGENC_FRAME_READY:
        return jpegEncOut.jfifSize;
        case JPEGENC_SYSTEM_ERROR:
        default:
        printf("Error: JpegEncEncode :%ld\r\n", ret);
        return 0;
        }
    }
    while (ret == JPEGENC_RESTART_INTERVAL);
    return 0;
}

static void encoder_jpeg_end(void)
{
    LL_VENC_DeInit();
    JpegEncRelease(&VENC_Instance.jdl);
}
#endif

static void VENC_H264_SetupConstantQp(H264EncRateCtrl *rate, int qp)
{
    rate->pictureRc = 0;
    rate->mbRc = 0;
    rate->pictureSkip = 0;
    rate->hrd = 0;
    rate->qpHdr = qp;
    rate->qpMin = qp;
    rate->qpMax = qp;
}

static void VENC_H264_SetupVbr(H264EncRateCtrl *rate, int bitrate, int gopLen, int qp, int qp_min, int qp_max)
{
    rate->pictureRc = 1;
    rate->mbRc = 1;
    rate->pictureSkip = 0;
    rate->hrd = 0;
    /* SiteSentry fork (us-v4.3.1-10): CamThink had qpMin 10 and qpMax 51; now the video quality
     * profile's (18 and 40, ss_venc.h). The first frame's QP stays inside them. */
    if (qp < qp_min) qp = qp_min;
    if (qp > qp_max) qp = qp_max;
    rate->qpHdr = qp;
    rate->qpMin = qp_min;
    rate->qpMax = qp_max;
    rate->gopLen = gopLen;
    rate->bitPerSecond = bitrate;
    rate->intraQpDelta = 0;
}

static int VENC_h264_AppendPadding(struct VENC_Context *p_ctx, uint8_t *p_out, size_t out_len, size_t *p_out_len)
{
    uint32_t out_addr = (uint32_t) p_out;
    int pad_size = 8 - (out_addr % 8);
    int pad_len = 0;

    *p_out_len = 0;

    /* No need of padding */
    if (out_addr % 8 == 0)
        return 0;

    /* adjust pad size */
    if (pad_size < 6)
        pad_size += 8;

    /* Do we add enought space for padding ? */
    if (pad_size > out_len)
        return -1;

    /* Ok now we add nal pad */
    p_out[pad_len++] = 0x00;
    p_out[pad_len++] = 0x00;
    p_out[pad_len++] = 0x00;
    p_out[pad_len++] = 0x01;
    p_out[pad_len++] = 0x2c; /* FIXME : adapt for nal_ref_idc ? */
    pad_size -= 5;
    while (pad_size--)
        p_out[pad_len++] = 0xff;

    *p_out_len = pad_len;

    return 0;
}

static int VENC_H264_EncodeStart(struct VENC_Context *p_ctx, uint8_t *p_out, size_t out_len, size_t *p_out_len)
{
    H264EncOut enc_out;
    H264EncIn enc_in;
    size_t start_len;
    size_t pad_len;
    int ret;

    enc_in.pOutBuf = (u32 *) p_out;
    enc_in.busOutBuf = (ptr_t) p_out;
    enc_in.outBufSize = out_len;
    ret = H264EncStrmStart(p_ctx->hdl, &enc_in, &enc_out);
    if (ret)
        return ret;

    start_len = enc_out.streamSize;
    ret = VENC_h264_AppendPadding(p_ctx, &p_out[start_len], out_len - start_len, &pad_len);
    if (ret)
        return ret;

    *p_out_len = start_len + pad_len;

    return 0;
}

static int VENC_H264_EncodeFrame(struct VENC_Context *p_ctx, uint8_t *p_in, uint8_t *p_out, size_t out_len,
                            size_t *p_out_len, int is_intra_force, H264EncOut *p_enc_out)
{
    H264EncIn enc_in;
    int ret;

    /* In both N6_VENC_INPUT_YUV2 and N6_VENC_INPUT_RGB565 only busLuma is used */
    enc_in.busLuma = (ptr_t) p_in;
    enc_in.busChromaU = 0;
    enc_in.busChromaV = 0;
    enc_in.pOutBuf = (u32 *) p_out;
    enc_in.busOutBuf = (ptr_t) p_out;
    enc_in.outBufSize = out_len;
    enc_in.codingType = (p_ctx->pic_cnt % (p_ctx->gop_len + 1) == 0) ? H264ENC_INTRA_FRAME : H264ENC_PREDICTED_FRAME;
    enc_in.codingType = is_intra_force ? H264ENC_INTRA_FRAME : enc_in.codingType;
    /* SiteSentry fork (us-v4.3.1-21): the real time since the last frame. CamThink gave one tick
       (1/30 s) a P frame and none a key frame, so at 9 real frames a second the rate control
       believed 30 and allowed a third of the budget a frame: QP sat at qp_max under the target.
       See ss_venc_clock_ticks (the first frame after the codec starts gets 0). */
    enc_in.timeIncrement = ss_venc_clock_ticks(&p_ctx->rc_clock, enc_now_ms(), (uint16_t)p_ctx->fps);
    enc_in.ipf = H264ENC_REFERENCE_AND_REFRESH; /* FIXME : can be H264ENC_NO_REFERENCE_NO_REFRESH in I only mode */
    enc_in.ltrf = H264ENC_REFERENCE;
    enc_in.lineBufWrCnt = 0;
    enc_in.sendAUD = 0;

    ret = H264EncStrmEncode(p_ctx->hdl, &enc_in, p_enc_out, NULL, NULL, NULL);
    if (ret != H264ENC_FRAME_READY) {
        /* H264ENC_HW_TIMEOUT (-11) = ASIC_STATUS_HW_TIMEOUT (0x040, VENC_SWREG1
         * bit6) set by the VENC SILICON itself — NOT the EWL 500ms SW wait
         * (EWL_TIMEOUT=500UL): dur is a few~tens of ms, so EWLWaitHwRdy returned OK
         * (timeout IRQ delivered) and EncAsicCheckStatus then read the HW-set 0x040.
         *
         * This is ST errata ES0620 §2.7.1 ("VENC hardware self-reset after internal
         * timeout is unstable"): the VENC has an internal crash/timeout detector; on
         * a pipeline fault it sets 0x040 and attempts a self-reset that is unstable
         * and can deadlock the VENC (not recoverable even by async HW reset). The
         * documented workaround = handle the timeout in SOFTWARE, not the HW
         * self-reset — which we do: timeout IRQ is enabled (ENCH1_TIMEOUT_INTERRUPT)
         * so EWLWaitHwRdy wakes, EncAsicCheckStatus reads 0x040, we stop/release the
         * HW and restart next frame. Hence self-recovering (1 dropped frame), NOT a
         * permanent hang.
         *
         * NOT a frame-time ceiling: a frame can trip it at 9ms (the VENC aborted
         * mid-encode — the frame never completed), while healthy frames run ~14-19ms
         * to FRAME_READY. A total-time ceiling would trip those healthy frames every
         * time; it does not. The watchdog has no threshold register (HEncIntTimeout
         * is only an IRQ enable) so it can't be widened — and shouldn't be: widening
         * would just mask a real crash as a silent hang.
         *
         * Empirically content-sensitive: STATIC scenes fail often, MOVING scenes
         * basically never. That rules out PSRAM bandwidth contention (a moving frame
         * writes more recon + bitstream = MORE bus traffic yet fails less; CSI2/NPU/
         * CPU traffic doesn't change with the scene). The fault is VENC-internal, on
         * near-static / skip-heavy P-frame paths the silicon mishandles. Silicon bug,
         * no root cure. Mitigations to TEST (change what the VENC encodes): shorten
         * the IDR interval (more I-frames -> dodge the inter/SKIP crash path); or
         * lower resolution. Raising ai inference_interval_ms was the old (overturned)
         * bandwidth theory — harmless but doesn't target this. */
        // return ret;
        /* The caller collapses every failure to -1, which makes an output
           buffer overflow indistinguishable from a hardware timeout in the
           log. Keep the real code for the escalation line, which fires at
           most three times per session. */
        p_ctx->last_enc_ret = ret;
        return -1;
    }

    p_ctx->pic_cnt++;
    *p_out_len = p_enc_out->streamSize;

    return 0;
}

static int VENC_H264_Encode(enc_t *enc)
{
    struct VENC_Context *p_ctx = &VENC_Instance;
    size_t start_len = 0;
    size_t frame_len;
    int ret;

    uint8_t *p_out = enc->out_frame.frame_buffer + enc->out_frame.header_size;
    /* SiteSentry fork (us-v4.3.1-10): the stream goes after the 64 byte header, so the room for it
     * is the buffer less the header. CamThink passed the whole buffer size, which let the encoder
     * write up to 64 bytes past the end of the buffer on its largest frames. */
    size_t room = VENC_OUT_BUFFER_SIZE - enc->out_frame.header_size;
    if (!p_ctx->is_sps_pps_done)
    {
        ret = VENC_H264_EncodeStart(p_ctx, p_out, room, &start_len);
        if (ret)
            return ret;
        p_ctx->is_sps_pps_done = 1;
    }

    p_out += start_len;
    ret = VENC_H264_EncodeFrame(p_ctx, enc->in_buffer, p_out, room - start_len, &frame_len, enc->is_intra_force, &enc->out_frame.frame_info);
    if (ret)
        return ret;

    enc->out_frame.data_size = start_len + frame_len;
    SCB_InvalidateDCache_by_Addr((uint32_t *)enc->out_frame.frame_buffer, enc->out_frame.data_size + enc->out_frame.header_size);
    return 0;
}

static int ENC_H264_Init(enc_t *enc)
{
    LOG_DRV_DEBUG("ENC_H264_Init \r\n");
    struct VENC_Context *p_ctx = &VENC_Instance;
    H264EncPreProcessingCfg cfg;
    H264EncCodingCtrl ctrl;
    H264EncConfig config;
    H264EncRateCtrl rate;
    int target_bitrate;
    int ret = H264ENC_OK;

    memset(&config, 0, sizeof(config));
    memset(&VENC_Instance, 0, sizeof(VENC_Instance));
    p_ctx->gop_len = enc->params.fps - 1;
    p_ctx->fps = enc->params.fps;   /* rc_clock starts again (the memset above) */
    /* init encoder */
    config.streamType = H264ENC_BYTE_STREAM;
    config.viewMode = H264ENC_BASE_VIEW_SINGLE_BUFFER;
    config.level = H264ENC_LEVEL_5_1;
    config.width = enc->params.width;
    config.height = enc->params.height;
    config.frameRateNum = enc->params.fps;
    config.frameRateDenom = 1;
    config.refFrameAmount = 1;
    ret = H264EncInit(&config, &p_ctx->hdl);
    if(ret != H264ENC_OK){
        return ret;
    }

    /* setup source format */
    ret = H264EncGetPreProcessing(p_ctx->hdl, &cfg);
    if(ret != H264ENC_OK){
        return ret;
    }
    cfg.inputType = enc->params.input_type;
    ret = H264EncSetPreProcessing(p_ctx->hdl, &cfg);
    if(ret != H264ENC_OK){
        return ret;
    }

    /* setup coding ctrl */
    ret = H264EncGetCodingCtrl(p_ctx->hdl, &ctrl);
    if(ret != H264ENC_OK){
        return ret;
    }
    ctrl.idrHeader = 1;
    ret = H264EncSetCodingCtrl(p_ctx->hdl, &ctrl);
    if(ret != H264ENC_OK){
        return ret;
    }

    /* setup rate ctrl */
    ret = H264EncGetRateCtrl(p_ctx->hdl, &rate);
    if(ret != H264ENC_OK){
        return ret;
    }
    /* SiteSentry fork (us-v4.3.1-10): the video quality profile's rate (2 or 4 Mbit/s at 1280x720
     * and 30 fps, scaled by pixels a second). CamThink's was w * h * 2 * fps / 30, 1.84 Mbit/s. */
    ss_venc_profile(enc->quality, &enc->profile);
    target_bitrate = (int)ss_venc_bitrate_for(&enc->profile, enc->params.width, enc->params.height, enc->params.fps);
    enc->target_bitrate = (uint32_t)target_bitrate;
    if (ss_venc_out_buffer_bytes(enc->params.width, enc->params.height) > VENC_OUT_BUFFER_SIZE - ENC_FRAME_HEADER_SIZE) {
        LOG_DRV_WARN("encoder %dx%d: its worst frame may not fit the %u byte output buffer\r\n",
                     enc->params.width, enc->params.height, (unsigned)(VENC_OUT_BUFFER_SIZE - ENC_FRAME_HEADER_SIZE));
    }
    if (enc->params.rate_ctrl_mode == VENC_RATE_CTRL_QP_CONSTANT)
    {
        VENC_H264_SetupConstantQp(&rate, enc->params.rate_ctrl_dq);
        enc->profile.qp_min = (uint8_t)enc->params.rate_ctrl_dq;
        enc->profile.qp_max = (uint8_t)enc->params.rate_ctrl_dq;
    } else if (enc->params.rate_ctrl_mode == VENC_RATE_CTRL_VBR)
    {
        VENC_H264_SetupVbr(&rate, target_bitrate, enc->params.fps, enc->params.rate_ctrl_dq,
                           enc->profile.qp_min, enc->profile.qp_max);
    } else
    {
        return H264ENC_INVALID_ARGUMENT;
    }
    ret = H264EncSetRateCtrl(p_ctx->hdl, &rate);
    if(ret != H264ENC_OK){
        return ret;
    }

    LOG_DRV_DEBUG("ENC_H264_Init end\r\n");
    return ret;
}

/*
 * QP-floor escape. While encStatus holds H264ENCSTAT_START_STREAM the
 * library forces every frame to INTRA and only a completed INTRA clears it
 * (H264EncApi.c:1921-1923, :2647); a re-init lands back in the same state.
 * So escape asks for a cheaper frame rather than retrying: the QP floor is
 * a hard clamp in the rate controller (H264RateControl.c:934).
 *
 * The floor only ever rises. Lowering it again on the first success put the
 * encoder straight back into the configuration that had just failed, and
 * cost five hours of capture on 2026-09-03. enc_start drops the floor and
 * re-inits the codec at the configured quality, so a session that needed
 * the escape keeps the floor that worked.
 *
 * SiteSentry fork (us-v4.3.1-10): the run, the rungs and the gate on the
 * return code are the same, now in ss_venc_ladder_frame (ss_venc.c, tested on
 * the build computer with a simulated encoder, CamThink's five-hour case
 * included). New: after 60 s with no overflow the floor comes down by 4 as a
 * probe; 5 overflows in a row put back the floor that ran clean and double
 * the wait before the next probe (up to 32 minutes). With the output buffer
 * now sized for the worst frame the ladder should not start at all; it stays
 * as the safety net.
 */

/* SiteSentry fork (us-v4.3.1-10): sets the floor (0 = none) inside the
 * profile's range: qpMin = max(profile min, floor), qpMax = max(profile max,
 * floor), qpHdr inside them (the setter refuses anything else). */
static int ENC_H264_SetQpFloor(enc_t *enc, int qp_floor)
{
    struct VENC_Context *p_ctx = &VENC_Instance;
    H264EncRateCtrl rate;
    int ret;

    ret = H264EncGetRateCtrl(p_ctx->hdl, &rate);
    if (ret != H264ENC_OK)
        return ret;

    int lo = enc->profile.qp_min;
    int hi = enc->profile.qp_max;
    if (qp_floor > lo) lo = qp_floor;
    if (qp_floor > hi) hi = qp_floor;
    rate.qpMin = lo;
    rate.qpMax = hi;
    if (rate.qpHdr < lo)
        rate.qpHdr = lo;
    if (rate.qpHdr > hi)
        rate.qpHdr = hi;

    return H264EncSetRateCtrl(p_ctx->hdl, &rate);
}

/* SiteSentry fork (us-v4.3.1-10) */
static volatile int g_quality_req = SS_VIDEO_STANDARD;

static uint32_t enc_now_ms(void)
{
    return (uint32_t)osKernelGetTickCount();   /* 1 ms ticks (tx_user.h) */
}

/* SiteSentry fork (us-v4.3.1-21): the encoder's own average QP over the blocks of the frame just
   coded, times 10, from the hardware's QP sum (register HEncQpSum, "QP Sum div2", hence the 2).
   0 when it is not known or reads outside 0 to 51. */
static uint16_t enc_last_qp_blocks_x10(void)
{
    const h264Instance_s *in = (const h264Instance_s *)VENC_Instance.hdl;
    if (in == NULL || in->rateControl.mbPerPic <= 0 || in->rateControl.qpSum <= 0) return 0;
    uint32_t v = (uint32_t)(((uint64_t)(uint32_t)in->rateControl.qpSum * 20u + (uint32_t)in->rateControl.mbPerPic / 2u)
                            / (uint32_t)in->rateControl.mbPerPic);
    return (v == 0 || v > 510u) ? 0 : (uint16_t)v;
}

/* the frame QP the rate control chose for the frame just encoded */
static uint8_t enc_last_qp(void)
{
    H264EncRateCtrl rate;
    if (H264EncGetRateCtrl(VENC_Instance.hdl, &rate) != H264ENC_OK) return 0;
    return (rate.qpHdr < 0) ? 0 : (uint8_t)rate.qpHdr;
}

static void enc_fill_report(enc_t *enc, ss_venc_report_t *r)
{
    r->quality = enc->quality;
    r->width = (uint16_t)enc->params.width;
    r->height = (uint16_t)enc->params.height;
    r->target_kbps = enc->target_bitrate / 1000u;
    r->qp_min = enc->profile.qp_min;
    r->qp_max = enc->profile.qp_max;
    r->qp_floor = enc->ladder.floor;
    r->overflows = enc->ladder.overflows;
    r->errors = enc->ladder.errors;
    ss_venc_report_fill(&enc->stats, enc_now_ms(), r);
}

/* call with hw_mtx held, right after ENC_H264_Init succeeded */
static void enc_session_reset(enc_t *enc)
{
    ss_venc_ladder_init(&enc->ladder, (uint8_t)enc->params.rate_ctrl_dq, enc->profile.qp_min, (uint16_t)enc->params.fps);
    ss_venc_stats_reset(&enc->stats, enc_now_ms());
    enc->qp_floor = 0;
    enc->startup_failures = 0;
}

static void ENC_DeInit()
{
    struct VENC_Context *p_ctx = &VENC_Instance;
    int ret;

    ret = H264EncRelease(p_ctx->hdl);
    if(ret != H264ENC_OK){
        LOG_DRV_ERROR("ENC_H264_DeInit error\r\n");
    }
    p_ctx->is_sps_pps_done = 0;
}

void *EWLmalloc(u32 n)
{
    void *res = hal_mem_alloc_fast(n);
    // printf("EWLmalloc size:%d  addr:0x%x\r\n",n, (int)res);
    assert(res);

    return res;
}

void EWLfree(void *p)
{
    hal_mem_free(p);
}

void *EWLcalloc(u32 n, u32 s)
{
    void *res = hal_mem_calloc_fast(n, s);
    // printf("EWLcalloc size:%d  addr:0x%x\r\n",n * s, (int)res);
    assert(res);

    return res;
}

void EWLPoolChoiceCb(uint8_t **pool_ptr, size_t *size)
{

}

void EWLPoolReleaseCb(uint8_t **pool_ptr)
{
    ;
}


#if !USE_H264_VENC
uint8_t * ENC_Jpeg_EncodeFrame(uint8_t *p_in, int *out_len)
{
    int ret;

    ret = encode_jpeg_frame(p_in, venc_out_buffer, VENC_OUT_BUFFER_SIZE);
    if(ret != 0){
        *out_len = ret;
        return venc_out_buffer;
    }else{
        *out_len = 0;
        return NULL;
    }
}
#endif

#define EVT_ENC_DONE    (1 << 0)  // encoder done event
#define EVT_ENC_ERROR   (1 << 1)  // encoder error event 


/**
 * @brief encoder process thread
 */
static void encProcess(void *argument)
{
    enc_t *enc = (enc_t *)argument;
    osThreadId_t tid = osThreadGetId();


    while (enc->is_init) {
        if (osSemaphoreAcquire(enc->sem_work, osWaitForever) != osOK) {
            LOG_DRV_WARN("[PROC T: %p] sem_work acquire failed\r\n", tid);
            continue;
        }

        /* check exit flag first */
        if (!enc->is_init) {
            break;
        }

        /* short lock: read and check if need to process */
        uint8_t *local_in = NULL;
        osMutexAcquire(enc->state_mtx, osWaitForever);
        if (enc->state == ENC_PROCESSING && enc->in_buffer != NULL && 
            enc->out_frame.frame_buffer != NULL) {
            local_in = enc->in_buffer;
        } else {
            LOG_DRV_WARN("[PROC T: %p] State=%d, skipping job.\r\n", tid, enc->state);
        }
        osMutexRelease(enc->state_mtx);

        if (local_in == NULL) {
            /* use event flags to notify (even if the task is invalid) */
            LOG_DRV_WARN("[PROC T: %p] Setting EVT_ENC_ERROR (NULL job).\r\n", tid);
            osEventFlagsSet(enc->evt_flags, EVT_ENC_ERROR);
            continue;
        }

        /* long time encoding call: use hw_mtx to protect */
        int encode_ret = 0;
        osMutexAcquire(enc->hw_mtx, osWaitForever);
        
#if USE_H264_VENC
        /* SiteSentry fork (us-v4.3.1-10): a new video quality restarts the
           codec cleanly here, between frames, with the hardware held: the next
           frame is a key frame with SPS and PPS, at the same picture size. */
        if (enc->quality != (ss_video_quality_t)g_quality_req) {
            ss_video_quality_t was = enc->quality;
            ENC_DeInit();
            enc->quality = (ss_video_quality_t)g_quality_req;
            if (ENC_H264_Init(enc) != H264ENC_OK) {
                LOG_DRV_ERROR("encoder restart for video quality %s failed, back to %s\r\n",
                              ss_video_quality_name(enc->quality), ss_video_quality_name(was));
                ENC_DeInit();
                enc->quality = was;
                g_quality_req = was;
                if (ENC_H264_Init(enc) != H264ENC_OK)
                    LOG_DRV_ERROR("encoder restart failed\r\n");
            } else {
                LOG_DRV_INFO("encoder restarted for video quality %s (%lu bit/s, qp %u to %u)\r\n",
                             ss_video_quality_name(enc->quality), (unsigned long)enc->target_bitrate,
                             (unsigned)enc->profile.qp_min, (unsigned)enc->profile.qp_max);
            }
            enc_session_reset(enc);
            enc->is_intra_force = 1;
        }

        uint32_t enc_t0 = enc_now_ms();
        encode_ret = VENC_H264_Encode(enc);
        uint32_t enc_t1 = enc_now_ms();

        /* QP-floor escape, up and back down (ss_venc_ladder_frame). Only
           H264ENC_OUTPUT_BUFFER_OVERFLOW counts: raising the floor only makes
           frames smaller, so a bus error, data error, timeout or reset is not
           a size problem and the ladder cannot clear it. On this SoC the
           common background failure is H264ENC_HW_TIMEOUT, so counting every
           return code would let a transient fault leave a recovered stream
           pinned at a raised floor. Other failure codes neither advance nor
           reset the run; only a successful encode does. */
        {
            uint32_t now = enc_t1;
            ss_venc_frame_t fr;
            bool second;
            if (encode_ret == 0) {
                fr = SS_VENC_FRAME_OK;
                ss_venc_frame_info_t fi = {
                    .bytes = enc->out_frame.data_size,
                    .qp = enc_last_qp(),
                    .qp_blocks_x10 = enc_last_qp_blocks_x10(),
                    .intra = (enc->out_frame.frame_info.codingType == H264ENC_INTRA_FRAME),
                    .enc_us = (enc_t1 - enc_t0) * 1000u,
                };
                second = ss_venc_stats_frame_info(&enc->stats, now, &fi);
            } else {
                fr = (VENC_Instance.last_enc_ret == H264ENC_OUTPUT_BUFFER_OVERFLOW) ? SS_VENC_FRAME_OVERFLOW
                                                                                    : SS_VENC_FRAME_ERROR;
                second = ss_venc_stats_fail(&enc->stats, now);
            }
            if (second) {   /* 9021: the camera's own count for that second */
                uint32_t cf = 0, cl = 0;
                camera_pipe1_counts(&cf, &cl);
                ss_venc_stats_camera(&enc->stats, cf, cl);
            }
            int was_floor = enc->ladder.floor;
            ss_venc_ladder_event_t ev = ss_venc_ladder_frame(&enc->ladder, fr);
            if (ev == SS_VENC_LADDER_TOP) {
                LOG_DRV_WARN("encoder failed %d consecutive frames (enc ret %d) with the QP floor at %d (ladder exhausted)\r\n",
                             SS_VENC_LADDER_RUN, VENC_Instance.last_enc_ret, was_floor);
            } else if (ev != SS_VENC_LADDER_SAME) {
                int qp_floor = enc->ladder.floor;
                if (ENC_H264_SetQpFloor(enc, qp_floor) == H264ENC_OK) {
                    enc->qp_floor = qp_floor;
                    if (ev == SS_VENC_LADDER_RAISED)
                        LOG_DRV_WARN("encoder failed %d consecutive frames (enc ret %d); QP floor raised to %d%s\r\n",
                                     SS_VENC_LADDER_RUN, VENC_Instance.last_enc_ret, qp_floor,
                                     (qp_floor == SS_VENC_QP_TOP) ? " (ladder exhausted)" : "");
                    else if (ev == SS_VENC_LADDER_PROBE)
                        LOG_DRV_INFO("encoder clean for %lu s; QP floor lowered from %d to %d (a probe)\r\n",
                                     (unsigned long)(enc->ladder.hold_s), was_floor, qp_floor);
                    else
                        LOG_DRV_WARN("encoder overflowed at QP floor %d; back to %d, next probe in %lu s\r\n",
                                     was_floor, qp_floor, (unsigned long)enc->ladder.hold_s);
                } else {
                    LOG_DRV_ERROR("encoder escape: QP floor %d rejected\r\n", qp_floor);
                    ss_venc_ladder_set(&enc->ladder, (uint8_t)was_floor);
                }
            }
            /* the same numbers as sitesentry.video, in the log every 30 seconds */
            if (second && (enc->stats.windows % 30u) == 0u) {
                ss_venc_report_t r = { .running = true };
                char line[320];
                enc_fill_report(enc, &r);
                ss_venc_report_line(&r, line, sizeof(line));
                LOG_DRV_INFO("%s\r\n", line);
            }
        }
#else
        encode_ret = encode_jpeg_frame(local_in, 
                                       enc->out_frame.frame_buffer + enc->out_frame.header_size,
                                       VENC_OUT_BUFFER_SIZE - enc->out_frame.header_size);
        if (encode_ret > 0) {
            enc->out_frame.data_size = encode_ret;
            encode_ret = 0; /* success */
        } else {
            encode_ret = -1; /* failed */
        }
#endif
        
        osMutexRelease(enc->hw_mtx);

        /* update state and notify through event flags */
        osMutexAcquire(enc->state_mtx, osWaitForever);
        if (encode_ret != 0) {
            enc->is_intra_force = 1;
            enc->out_frame.data_size = 0;
            enc->state = ENC_COMPLETE; /* even if failed, mark as complete */
        } else {
            enc->is_intra_force = 0;
            enc->state = ENC_COMPLETE;
        }
        osMutexRelease(enc->state_mtx);

        /* use event flags to notify the waiters */
        uint32_t flag_to_set = (encode_ret == 0) ? EVT_ENC_DONE : EVT_ENC_ERROR;
        osEventFlagsSet(enc->evt_flags, flag_to_set);
    }

    osThreadExit();
}


/**
 * @brief start encoder
 */
static int enc_start(void *priv)
{
    enc_t *enc = (enc_t *)priv;
    if (!enc->is_init)
        return AICAM_ERROR_NOT_FOUND;

    osMutexAcquire(enc->state_mtx, osWaitForever);
    if (enc->state != ENC_STOP) {
        osMutexRelease(enc->state_mtx);
        return AICAM_OK;
    }
    enc->state = ENC_IDLE;
    enc->is_intra_force = 1;
    enc->startup_failures = 0;
    enc->qp_floor = 0;
    enc->quality = (ss_video_quality_t)g_quality_req;   /* SiteSentry fork (us-v4.3.1-10) */
    osMutexRelease(enc->state_mtx);

    /* hardware initialization */
    if (osMutexAcquire(enc->hw_mtx, 1000) != osOK) {
        LOG_DRV_ERROR("enc_start: hw_mtx timeout\r\n");
        return AICAM_ERROR_BUSY;
    }
#if USE_H264_VENC
    if (ENC_H264_Init(enc) != H264ENC_OK) {
        ENC_DeInit();
        osMutexRelease(enc->hw_mtx);
        return AICAM_ERROR;
    }
    enc_session_reset(enc);
    LOG_DRV_INFO("encoder started: %dx%d, video quality %s (%lu bit/s, qp %u to %u)\r\n",
                 enc->params.width, enc->params.height, ss_video_quality_name(enc->quality),
                 (unsigned long)enc->target_bitrate, (unsigned)enc->profile.qp_min, (unsigned)enc->profile.qp_max);
#else
    if (!encoder_jpeg_init(&enc->params)) {
        osMutexRelease(enc->hw_mtx);
        return AICAM_ERROR;
    }
#endif
    osMutexRelease(enc->hw_mtx);

    /* clear all event flags */
    osEventFlagsClear(enc->evt_flags, EVT_ENC_DONE | EVT_ENC_ERROR);

    return AICAM_OK;
}


/**
 * @brief stop encoder
 */
static int enc_stop(void *priv)
{
    enc_t *enc = (enc_t *)priv;
    if (!enc->is_init)
        return AICAM_ERROR_NOT_FOUND;

    osThreadId_t tid = osThreadGetId();
    osMutexAcquire(enc->state_mtx, osWaitForever);
    if (enc->state == ENC_STOP) {
        osMutexRelease(enc->state_mtx);
        return AICAM_OK;
    }
    enc->state = ENC_STOP;
    osMutexRelease(enc->state_mtx);

    /* wake up the threads that are waiting for events */
    osEventFlagsSet(enc->evt_flags, EVT_ENC_ERROR);

    /* wait for hw_mtx to safely call DeInit */
    if (osMutexAcquire(enc->hw_mtx, 5000) != osOK) {
        LOG_DRV_ERROR("[STOP T: %p] hw_mtx timeout! Cannot DeInit.\r\n", tid);
        return AICAM_ERROR_BUSY;
    }

#if USE_H264_VENC
    ENC_DeInit();
#else
    encoder_jpeg_end();
#endif
    osMutexRelease(enc->hw_mtx);

    return AICAM_OK;
}


/**
 * @brief IOCTL control
 */
static int enc_ioctl(void *priv, unsigned int cmd, unsigned char *ubuf, unsigned long arg)
{
    enc_t *enc = (enc_t *)priv;
    ENC_CMD_E enc_cmd = (ENC_CMD_E)cmd;
    int ret = AICAM_OK;
    osThreadId_t tid = osThreadGetId();

    if (!enc->is_init)
        return AICAM_ERROR_NOT_FOUND;

    switch (enc_cmd) {
        case ENC_CMD_GET_STATE:
            osMutexAcquire(enc->state_mtx, osWaitForever);
            *ubuf = enc->state;
            osMutexRelease(enc->state_mtx);
            ret = AICAM_OK;
            break;

        case ENC_CMD_SET_PARAM:
            if (arg != sizeof(enc_param_t)) {
                ret = AICAM_ERROR_INVALID_PARAM;
                break;
            }
            osMutexAcquire(enc->state_mtx, osWaitForever);
            memcpy(&enc->params, ubuf, sizeof(enc_param_t));
            osMutexRelease(enc->state_mtx);
            ret = AICAM_OK;
            break;

        case ENC_CMD_GET_PARAM:
            if (arg != sizeof(enc_param_t)) {
                ret = AICAM_ERROR_INVALID_PARAM;
                break;
            }
            osMutexAcquire(enc->state_mtx, osWaitForever);
            memcpy(ubuf, &enc->params, sizeof(enc_param_t));
            osMutexRelease(enc->state_mtx);
            ret = AICAM_OK;
            break;

        case ENC_CMD_INPUT_BUFFER:
            if (arg != enc->params.width * enc->params.height * enc->params.bpp) {
                ret = AICAM_ERROR_INVALID_PARAM;
                break;
            }
            osMutexAcquire(enc->state_mtx, osWaitForever);
            if (enc->state != ENC_IDLE && enc->state != ENC_COMPLETE) {
                osMutexRelease(enc->state_mtx);
                ret = AICAM_ERROR_BUSY;
                break;
            }
            
            /* clear old event flags */
            osEventFlagsClear(enc->evt_flags, EVT_ENC_DONE | EVT_ENC_ERROR);
            
            enc->in_buffer = ubuf;
            enc->state = ENC_PROCESSING;
            osMutexRelease(enc->state_mtx);
            
            /* notify the work thread */
            if (enc->sem_work != NULL) {
                osSemaphoreRelease(enc->sem_work);
            }
            ret = AICAM_OK;
            break;

        case ENC_CMD_OUTPUT_BUFFER: {
            
            /* fast path: check if already completed */
            osMutexAcquire(enc->state_mtx, osWaitForever);
            if (enc->state == ENC_COMPLETE) {
                *((unsigned char **)ubuf) = enc->out_frame.frame_buffer + 
                                            enc->out_frame.header_size;
                ret = enc->out_frame.data_size;
                osMutexRelease(enc->state_mtx);
                break;
            }
            
            if (enc->state != ENC_PROCESSING) {
                osMutexRelease(enc->state_mtx);
                ret = AICAM_ERROR_NOT_FOUND;
                break;
            }
            osMutexRelease(enc->state_mtx);

            /* use event flags to wait for completion */
            uint32_t flags = osEventFlagsWait(enc->evt_flags, 
                                              EVT_ENC_DONE | EVT_ENC_ERROR,
                                              osFlagsWaitAny,  /* any event trigger */
                                              1000);           /* 1 second timeout */
            
            if (flags == osFlagsErrorTimeout) {
                ret = AICAM_ERROR_TIMEOUT;
                break;
            }
            
            if (flags & osFlagsError) {
                LOG_DRV_WARN("[IOCTL T: %p] Event wait ERROR: 0x%x\r\n", tid, flags);
                ret = AICAM_ERROR;
                break;
            }

            /* check event type */
            if (flags & EVT_ENC_DONE) {
                osMutexAcquire(enc->state_mtx, osWaitForever);
                if (enc->state == ENC_COMPLETE && enc->out_frame.data_size > 0) {
                    *((unsigned char **)ubuf) = enc->out_frame.frame_buffer + 
                                                enc->out_frame.header_size;
                    ret = enc->out_frame.data_size;
                } else {
                    ret = AICAM_ERROR;
                }
                osMutexRelease(enc->state_mtx);
            } else if (flags & EVT_ENC_ERROR) {
                ret = AICAM_ERROR;
            }
            break;
        }

        case ENC_CMD_OUTPUT_FRAME: {
            /* fast path */
            osMutexAcquire(enc->state_mtx, osWaitForever);
            if (enc->state == ENC_COMPLETE) {
                memcpy(ubuf, &enc->out_frame, sizeof(enc_out_frame_t));
                osMutexRelease(enc->state_mtx);
                ret = AICAM_OK;
                break;
            }
            
            if (enc->state != ENC_PROCESSING) {
                osMutexRelease(enc->state_mtx);
                ret = AICAM_ERROR_NOT_FOUND;
                break;
            }
            osMutexRelease(enc->state_mtx);

            /* wait for event */
            uint32_t flags = osEventFlagsWait(enc->evt_flags,
                                              EVT_ENC_DONE | EVT_ENC_ERROR,
                                              osFlagsWaitAny,
                                              1000);
            
            if (flags == osFlagsErrorTimeout) {
                ret = AICAM_ERROR_TIMEOUT;
                break;
            }
            
            if (flags & osFlagsError) {
                ret = AICAM_ERROR;
                break;
            }

            if (flags & EVT_ENC_DONE) {
                osMutexAcquire(enc->state_mtx, osWaitForever);
                if (enc->state == ENC_COMPLETE) {
                    memcpy(ubuf, &enc->out_frame, sizeof(enc_out_frame_t));
                    ret = AICAM_OK;
                } else {
                    ret = AICAM_ERROR;
                }
                osMutexRelease(enc->state_mtx);
            } else {
                ret = AICAM_ERROR;
            }
            break;
        }

        default:
            ret = AICAM_ERROR_NOT_SUPPORTED;
            break;
    }

    return ret;
}


/**
 * @brief initialize encoder
 */
static int enc_init(void *priv)
{
    enc_t *enc = (enc_t *)priv;

    /* create locks and synchronization primitives */
    enc->state_mtx = osMutexNew(NULL);
    enc->hw_mtx = osMutexNew(NULL);
    enc->sem_work = osSemaphoreNew(1, 0, NULL);  // max=1, init=0
    
    /* create event flags group  */
    enc->evt_flags = osEventFlagsNew(NULL);

    if (!enc->state_mtx || !enc->hw_mtx || !enc->sem_work || !enc->evt_flags) {
        LOG_DRV_ERROR("Failed to create OS resources\r\n");
        
        /* clean up created resources */
        if (enc->state_mtx) osMutexDelete(enc->state_mtx);
        if (enc->hw_mtx) osMutexDelete(enc->hw_mtx);
        if (enc->sem_work) osSemaphoreDelete(enc->sem_work);
        if (enc->evt_flags) osEventFlagsDelete(enc->evt_flags);
        
        return AICAM_ERROR;
    }

    /* initialize parameters */
    enc->params.width = VENC_DEFAULT_WIDTH;
    enc->params.height = VENC_DEFAULT_HEIGHT;
    enc->params.fps = VENC_DEFAULT_FPS;
    enc->params.input_type = VENC_DEFAULT_INPUT_TYPE;
    enc->params.bpp = VENC_DEFAULT_BPP;
    enc->params.rate_ctrl_mode = VENC_RATE_CTRL_VBR;
    enc->params.rate_ctrl_dq = VENC_DEFAULT_RATE_CTRL_QP;

    enc->in_buffer = NULL;
    enc->out_frame.frame_buffer = venc_out_buffer;
    enc->out_frame.header_size = ENC_FRAME_HEADER_SIZE;
    enc->out_frame.data_size = 0;

    osMutexAcquire(enc->state_mtx, osWaitForever);
    enc->state = ENC_STOP;
    osMutexRelease(enc->state_mtx);

    LL_VENC_Init();

    enc->is_init = true;
    enc->enc_processId = osThreadNew(encProcess, enc, &encTask_attributes);
    if (enc->enc_processId == NULL) {
        enc->is_init = false;
        
        /* clean up resources */
        osMutexDelete(enc->state_mtx);
        osMutexDelete(enc->hw_mtx);
        osSemaphoreDelete(enc->sem_work);
        osEventFlagsDelete(enc->evt_flags);
        
        return AICAM_ERROR;
    }
    
    return AICAM_OK;
}


/**
 * @brief deinitialize encoder
 */
static int enc_deinit(void *priv)
{
    enc_t *enc = (enc_t *)priv;

    if (!enc->is_init) {
        LOG_DRV_WARN("[DEINIT] Already de-inited.\r\n");
        return AICAM_OK;
    }

    /* mark thread as exited */
    enc->is_init = false;

    /* wake up all waiting threads */
    if (enc->sem_work != NULL) {
        osSemaphoreRelease(enc->sem_work);
    }
    
    /* set event flags to wake up ioctl waiters */
    if (enc->evt_flags != NULL) {
        osEventFlagsSet(enc->evt_flags, EVT_ENC_ERROR);
    }

    /* wait for thread to exit */
    if (enc->enc_processId != NULL) {
        osDelay(1000);  /* wait for 1 second */
        
        if (osThreadGetState(enc->enc_processId) != osThreadTerminated) {
            osThreadTerminate(enc->enc_processId);
        }
        enc->enc_processId = NULL;
    }

    /* release hardware resources */
    if (enc->state != ENC_STOP) {
#if USE_H264_VENC
        ENC_DeInit();
#else
        encoder_jpeg_end();
#endif
        enc->state = ENC_STOP;
    }

    /* delete all OS resources */
    if (enc->sem_work != NULL) {
        osSemaphoreDelete(enc->sem_work);
        enc->sem_work = NULL;
    }
    
    /* delete event flags group */
    if (enc->evt_flags != NULL) {
        osEventFlagsDelete(enc->evt_flags);
        enc->evt_flags = NULL;
    }
    
    if (enc->hw_mtx != NULL) {
        osMutexDelete(enc->hw_mtx);
        enc->hw_mtx = NULL;
    }
    
    if (enc->state_mtx != NULL) {
        osMutexDelete(enc->state_mtx);
        enc->state_mtx = NULL;
    }

    LL_VENC_DeInit();
    
    return AICAM_OK;
}


/* ---------- SiteSentry fork (us-v4.3.1-10) ---------- */

void enc_set_video_quality(ss_video_quality_t q)
{
    g_quality_req = (q == SS_VIDEO_HD) ? SS_VIDEO_HD : SS_VIDEO_STANDARD;
}

ss_video_quality_t enc_get_video_quality(void)
{
    return (ss_video_quality_t)g_quality_req;
}

void enc_get_video_report(ss_venc_report_t *r)
{
    if (!r) return;
    memset(r, 0, sizeof(*r));
    r->quality = (ss_video_quality_t)g_quality_req;
    enc_t *enc = &g_enc;
    if (!enc->is_init || !enc->hw_mtx || enc->state == ENC_STOP) return;
    if (osMutexAcquire(enc->hw_mtx, 200) != osOK) return;
    if (enc->state != ENC_STOP) {
        r->running = true;
        enc_fill_report(enc, r);
    }
    osMutexRelease(enc->hw_mtx);
}

/**
 * @brief register device
 */
int enc_register(void)
{
    static dev_ops_t enc_ops = {
        .init = enc_init,
        .deinit = enc_deinit,
        .start = enc_start,
        .stop = enc_stop,
        .ioctl = enc_ioctl
    };
    
    if (g_enc.is_init == true) {
        return AICAM_ERROR_BUSY;
    }
    
    device_t *dev = hal_mem_alloc_fast(sizeof(device_t));
    if (!dev) {
        LOG_DRV_ERROR("Failed to alloc device_t\r\n");
        return AICAM_ERROR;
    }
    
    g_enc.dev = dev;
    strcpy(dev->name, ENC_DEVICE_NAME);
    dev->type = DEV_TYPE_VIDEO;
    dev->ops = &enc_ops;
    dev->priv_data = &g_enc;

    device_register(g_enc.dev);
    return AICAM_OK;
}


/**
 * @brief unregister device
 */
int enc_unregister(void)
{
    if (g_enc.dev) {
        device_unregister(g_enc.dev);
        hal_mem_free(g_enc.dev);
        g_enc.dev = NULL;
    }
    return AICAM_OK;
}