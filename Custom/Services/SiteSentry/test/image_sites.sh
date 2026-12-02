#!/bin/sh
# SiteSentry fork (us-v4.3.1-12, -13): the white balance profile list is changed (unmeasured profiles
# left out, the rest in colour temperature order, the algorithm on, for wb auto) only on the built-in indoor and outdoor tunings, never on the installer's
# custom tuning. The change is made only inside ss_image_overlay_iq and ss_image_glue_overlay, which
# only camera_fill_isp_iq_scene calls, and the custom tuning never goes through that.
# Not part of the firmware.
#   sh image_sites.sh <repository root>
ROOT=${1:-../../../..}
fail() { echo "  FAIL  $1"; exit 1; }
echo "== Where the white balance list is changed (built-in tunings only) =="
drop=$(grep -rn "ss_image_iq_awb_drop_unreferenced(\|ss_image_iq_awb_auto(" "$ROOT/Custom" --include=*.c | grep -v "/test/" | grep -v "ss_image_isp.c:.*^int ")
echo "$drop" | sed 's#^.*/Custom/#  Custom/#; s#:[^:]*$##'
echo "$drop" | grep -v "SiteSentry/ss_image_isp.c\|SiteSentry/ss_image_glue.c" | grep -q . && fail "the list is changed outside ss_image_isp.c and ss_image_glue.c"
ov=$(grep -rn "ss_image_overlay_iq(\|ss_image_glue_overlay(" "$ROOT/Custom" --include=*.c | grep -v "/test/" | grep -v "SiteSentry/ss_image_isp.c\|SiteSentry/ss_image_glue.c")
echo "$ov" | sed 's#^.*/Custom/#  Custom/#; s#:[^:]*$##'
n=$(echo "$ov" | grep -c .)
[ "$n" = 1 ] || fail "expected one call outside the image files, found $n"
echo "$ov" | grep -q "Custom/Hal/camera.c" || fail "the overlay is not called from camera.c"
# that one call is inside camera_fill_isp_iq_scene
fn=$(awk '/^void camera_fill_isp_iq_scene\(/{f=1} f&&/ss_image_glue_overlay\(/{print "in"; exit} f&&/^}/{exit}' "$ROOT/Custom/Hal/camera.c")
[ "$fn" = in ] || fail "the overlay is not inside camera_fill_isp_iq_scene"
# the custom tuning's branches build the tuning without camera_fill_isp_iq_scene
ds="$ROOT/Custom/Services/Device/device_service.c"
c=$(awk '/IMAGE_ISP_MODE_CUSTOM && g_device_service.isp_config.valid\)/{f=1} f{print} f&&/} else {/{exit}' "$ds")
echo "$c" | grep -q "json_config_config_to_isp_param" || fail "device_service: the custom branch was not found"
echo "$c" | grep -q "camera_fill_isp_iq_scene" && fail "device_service: the custom tuning goes through camera_fill_isp_iq_scene"
qs="$ROOT/Custom/Hal/Quick_Bootstrap/quick_storage.c"
c=$(awk '/if \(isp_mode == QS_IMAGE_ISP_MODE_CUSTOM\) \{/{f=1} f{print} f&&/return AICAM_OK;/{exit}' "$qs")
echo "$c" | grep -q "qs_isp_config_to_iq_param" || fail "quick_storage: the custom branch was not found"
echo "$c" | grep -q "camera_fill_isp_iq_scene" && fail "quick_storage: the custom tuning goes through camera_fill_isp_iq_scene"
echo "The list is changed only in camera_fill_isp_iq_scene; both custom tuning paths bypass it"
