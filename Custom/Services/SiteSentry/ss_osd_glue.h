/**
 * @file ss_osd_glue.h
 * @brief SiteSentry fork: the camera side of the on-screen display (OSD). See ss_osd.h.
 *
 * ss_osd_draw_frame() is called by every capture path just before the JPEG encoder reads the
 * frame: device_service_camera_capture() and _capture_fast() (Custom/Services/Device) and the
 * quick snapshot on a wake from sleep (Custom/Hal/Quick_Bootstrap). The AI never sees the
 * bar: it reads DCMIPP pipe 2, a separate buffer the ISP fills from the same sensor frame.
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
 * Draws the OSD bar into a frame in place (when the OSD is on). Only RGB565 frames
 * (bpp 2, is_rgb565 true) are drawn on; anything else is left alone. Safe from any task,
 * including the quick snapshot thread that runs before the services start (the settings are
 * then read from a small file the SiteSentry service keeps, /sitesentry_osd.bin).
 */
void ss_osd_draw_frame(uint8_t *fb, uint32_t width, uint32_t height, uint32_t bpp, bool is_rgb565);

/**
 * The SiteSentry service gives the glue the settings and the site's offset rules (tz NULL:
 * no schedule, the camera's own time zone is used) whenever they load or change. The glue keeps
 * a copy for the capture paths and writes it to /sitesentry_osd.bin when it differs.
 */
void ss_osd_glue_set(const ss_osd_cfg_t *cfg, const ss_tz_t *tz);

/** The text the next photo would carry, for the camera's web page. */
void ss_osd_glue_preview(ss_osd_text_t *out);

#ifdef __cplusplus
}
#endif

#endif /* SS_OSD_GLUE_H */
