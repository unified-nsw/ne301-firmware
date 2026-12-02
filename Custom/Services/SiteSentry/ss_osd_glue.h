/**
 * @file ss_osd_glue.h
 * @brief SiteSentry fork: the camera side of the on-screen display (OSD). See ss_osd.h.
 *
 * ss_osd_draw_frame() is called by every capture path just before the JPEG encoder reads the
 * frame: device_service_camera_capture() and _capture_fast() (Custom/Services/Device) and the
 * quick snapshot on a wake from sleep (Custom/Hal/Quick_Bootstrap). ss_osd_draw_live() is
 * called by the camera node of the video pipeline (Custom/Core/Video/video_camera_node.c)
 * before each frame goes to the H.264 encoder. The AI never sees the label: in image mode and
 * in video mode it reads DCMIPP pipe 2, a separate buffer the ISP fills from the same sensor
 * frame; the label is drawn into pipe 1 only.
 *
 * Plain C types only, so the HAL can include it.
 */
#ifndef SS_OSD_GLUE_H
#define SS_OSD_GLUE_H

#include <stdint.h>
#include <stdbool.h>
#include "ss_osd.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Draws the photo label into a frame in place (when the label is on). Only RGB565 frames
 * (bpp 2, is_rgb565 true) are drawn on; anything else is left alone. Safe from any task,
 * including the quick snapshot thread that runs before the services start (the settings are
 * then read from a small file the SiteSentry service keeps, /sitesentry_osd.bin).
 * have_id and frame_id: the camera buffer's frame id, when the buffer came with one. Such a
 * buffer may be shared with the live stream; if the stream labelled it already it is not
 * labelled again (9003).
 */
void ss_osd_draw_frame(uint8_t *fb, uint32_t width, uint32_t height, uint32_t bpp, bool is_rgb565,
                       bool have_id, uint32_t frame_id);

/**
 * 9003: the same label on a frame of the live video stream (the camera's web page live view,
 * and RTSP and RTMP, which share that stream), just before the H.264 encoder reads it.
 * Called by the camera node for every frame; draws when the label and "live_view" are on.
 * Drawn from a cached strip: the text is rebuilt once a second, the rest is a band blend and
 * a copy of the ink. Logs its real cost per frame after the first 300 frames of a live view.
 * One caller thread only (the camera pipeline's).
 */
void ss_osd_draw_live(uint8_t *fb, uint32_t width, uint32_t height, uint32_t bpp, bool is_rgb565,
                      uint32_t frame_id);

/**
 * The SiteSentry service gives the glue the settings and the site's offset rules (tz NULL:
 * no schedule, the camera's own time zone is used) whenever they load or change. The glue keeps
 * a copy for the capture paths and writes it to /sitesentry_osd.bin when it differs.
 */
void ss_osd_glue_set(const ss_osd_cfg_t *cfg, const ss_tz_t *tz);

/** The text the next photo would carry, for the camera's web page. */
void ss_osd_glue_preview(ss_osd_text_t *out);

/**
 * us-v4.3.1-13: the label on top of the AI boxes. Called by the camera node's AI drawing, just
 * before and after the boxes (same thread as ss_osd_draw_live): keeps the label's rows (bar_y to
 * the bottom) and puts them back, so the boxes stop at the label and the label (drawn after, or
 * already drawn by a photo) is exactly as drawn. begin returns false (and end does nothing) while
 * the live view has no label.
 */
bool ss_osd_live_boxes_begin(uint8_t *fb, uint32_t width, uint32_t height, uint32_t bpp, bool is_rgb565);
void ss_osd_live_boxes_end(uint8_t *fb, uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif

#endif /* SS_OSD_GLUE_H */
