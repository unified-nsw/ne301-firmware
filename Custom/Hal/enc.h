#ifndef ENC_H
#define ENC_H

#include <stddef.h>
#include <stdint.h>
#include "cmsis_os2.h"
#include "dev_manager.h"
#include "aicam_error.h"
#include "h264encapi.h"
#include "jpegencapi.h"
#include "ss_venc.h"   /* SiteSentry fork (us-v4.3.1-10): video quality, buffer size, ladder, numbers */

#define USE_H264_VENC  1

#define VENC_ALLOCATOR_SIZE (4 * 1024 * 1024)

#define VENC_DEFAULT_WIDTH 1280
#define VENC_DEFAULT_HEIGHT 720
#define VENC_DEFAULT_FPS 30
#ifdef ISP_MW_TUNING_TOOL_SUPPORT
#define VENC_DEFAULT_INPUT_TYPE H264ENC_RGB888
#define VENC_DEFAULT_BPP 4
#else
#define VENC_DEFAULT_INPUT_TYPE H264ENC_RGB565
#define VENC_DEFAULT_BPP 2
#endif
#define VENC_DEFAULT_RATE_CTRL_QP 25
/* SiteSentry fork (us-v4.3.1-10): was 292 KB. A noisy key frame at 1280x720 did not fit, and an
 * overflow makes the library throw the frame away and force the next one to be a key frame with the
 * rate control unchanged, so every frame after it overflowed too until CamThink's QP-floor escape
 * raised the floor. Now the encoder's worst frame at the largest picture it is given fits (400 bytes a
 * macroblock and 2 KB of headers, ss_venc.h): 1,445,888 bytes at 1280x720, in PSRAM. */
#define VENC_MAX_WIDTH  SS_VENC_WIDTH
#define VENC_MAX_HEIGHT SS_VENC_HEIGHT
#define VENC_OUT_BUFFER_SIZE (SS_VENC_OUT_BYTES(VENC_MAX_WIDTH, VENC_MAX_HEIGHT) + ENC_FRAME_HEADER_SIZE)

#define ENC_FRAME_HEADER_SIZE (1*64)
enum {
    VENC_RATE_CTRL_QP_CONSTANT,
    VENC_RATE_CTRL_VBR,
};

typedef enum {
    ENC_CMD_GET_STATE        = ENC_CMD_BASE,
    ENC_CMD_SET_PARAM,
    ENC_CMD_GET_PARAM,
    ENC_CMD_INPUT_BUFFER,
    ENC_CMD_OUTPUT_BUFFER,
    ENC_CMD_OUTPUT_FRAME,
} ENC_CMD_E;

typedef enum {
    ENC_STOP = 0,
    ENC_IDLE,
    ENC_PROCESSING,
    ENC_COMPLETE,
} ENC_STATE_E;

typedef struct {
    H264EncOut frame_info;
    uint8_t *frame_buffer;  //base buffer pointer.header + data
    uint32_t header_size;
    uint32_t data_size;//venc size
} enc_out_frame_t;
typedef struct {
    int width;
    int height;
    int fps;
    JpegEncFrameType input_type;
    int bpp;
    int rate_ctrl_mode;
    int rate_ctrl_dq;
} enc_param_t;
typedef struct {
    bool is_init;
    ENC_STATE_E state;
    device_t *dev;
    osMutexId_t mtx_id;
    osSemaphoreId_t sem_id;
    osThreadId_t enc_processId;
    osMutexId_t state_mtx;   // protect state and pointer
    osMutexId_t hw_mtx;      // protect hardware/codec long time operation
    osSemaphoreId_t sem_work; // task work notification (producer->consumer)
    osEventFlagsId_t evt_flags;  
    enc_param_t params;
    uint8_t *in_buffer;
    enc_out_frame_t out_frame;
    int is_intra_force;
    int startup_failures;    /* (unused since us-v4.3.1-10: the run is in ladder) */
    int qp_floor;            /* QP floor in force; 0 = configured quality */
    /* SiteSentry fork (us-v4.3.1-10) */
    ss_venc_ladder_t ladder; /* the QP-floor ladder, up and back down (ss_venc.h) */
    ss_venc_stats_t stats;   /* the last second's numbers */
    ss_venc_profile_t profile;  /* the profile the codec was started with */
    ss_video_quality_t quality; /* and its name */
    uint32_t target_bitrate;
} enc_t;

int enc_register(void);
int enc_unregister(void);

/**
 * SiteSentry fork (us-v4.3.1-10): the live video quality (set_video). Kept for the next encoder
 * start; while the encoder runs it is restarted cleanly with it before its next frame (a new key
 * frame with SPS and PPS, the same picture size). Safe to call at any time, from any task.
 */
void enc_set_video_quality(ss_video_quality_t q);
ss_video_quality_t enc_get_video_quality(void);

/**
 * SiteSentry fork (us-v4.3.1-10): the encoder's numbers (sitesentry.video). r->running is false
 * while the encoder is stopped. Waits at most 200 ms for a frame being encoded.
 */
void enc_get_video_report(ss_venc_report_t *r);
#endif