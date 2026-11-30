#!/bin/sh
# SiteSentry fork: the label is drawn only where the firmware means it to be, and never on the
# AI's pipe 2. Exactly four call sites: the two capture paths, the quick snapshot, and the live
# stream's camera node (on its pipe 1 buffer). Not part of the firmware.
#   sh osd_sites.sh <repository root>
ROOT=${1:-../../../..}
echo "== Where the label is drawn (pipe 1 only) =="
sites=$(grep -rn "ss_osd_draw_frame(\|ss_osd_draw_live(" "$ROOT/Custom" --include=*.c | grep -v "Custom/Services/SiteSentry/")
echo "$sites" | sed 's#^.*/Custom/#  Custom/#; s#:[^:]*$##'
n=$(echo "$sites" | grep -c .)
if [ "$n" != 4 ]; then echo "  FAIL  expected 4 call sites, found $n"; exit 1; fi
for want in "Device/device_service.c" "Quick_Bootstrap/quick_snapshot.c" "Video/video_camera_node.c"; do
  echo "$sites" | grep -q "$want" || { echo "  FAIL  no call site in $want"; exit 1; }
done
if echo "$sites" | grep -qi "pipe2\|input_frame_buffer"; then echo "  FAIL  a pipe 2 buffer is labelled"; exit 1; fi
# the live view's label is drawn on the camera node's own frame, which comes from pipe 1
node="$ROOT/Custom/Core/Video/video_camera_node.c"
grep -q "ss_osd_draw_live(data->current_buffer" "$node" || { echo "  FAIL  the live label is not drawn on the node's frame"; exit 1; }
grep -q "CAM_CMD_GET_PIPE1_BUFFER_WITH_FRAME_ID" "$node" || { echo "  FAIL  the camera node no longer reads pipe 1"; exit 1; }
if grep -q "CAM_CMD_GET_PIPE2" "$node"; then echo "  FAIL  the camera node reads pipe 2"; exit 1; fi
echo "All 4 label call sites are on pipe 1"
