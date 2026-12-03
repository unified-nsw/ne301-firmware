#!/bin/sh
# SiteSentry fork (us-v4.3.1-19): 9017 stopped on a stack overflow (STKOF) in the recorder's task
# when a format began: sd_format_card had an FX_MEDIA (about 11 KB) on its stack and the task had
# 8 KB. Checks the firmware's own sources. Usage: sh stack_sites.sh <root>
# The full check, frame by frame from the App's call graph, is stack_budget.py (needs the ARM build).
ROOT=$1
SS="$ROOT/Custom/Services/SiteSentry"
SD="$ROOT/Custom/Hal/sd_file.c"
fail=0
ok() { echo "  ok    $1"; }
bad() { echo "  FAIL  $1"; fail=1; }
body() { awk -v s="$2" '$0 ~ s {on=1} on{print} on&&/^}/{exit}' "$1"; }
size() { # the bytes of "#define NAME (a * b)" in a file
  sed -n "s/^#define $2 *(\([0-9]*\) *\* *\([0-9]*\)).*/\1 \2/p" "$1" | awk '{print $1*$2}'
}
echo "== Task stacks: the format and every SiteSentry task =="
if body "$SD" '^static int sd_format_card\\(uint32_t \\*code\\)$' | grep -qE '^[[:space:]]+FX_MEDIA[[:space:]]+[a-z_]+;'; then
  bad "sd_format_card keeps an FX_MEDIA on the stack (9017's fault)"
else ok "sd_format_card keeps no FX_MEDIA on the stack (it formats in the card's own block)"; fi
if body "$SD" '^static int sd_format_card\\(uint32_t \\*code\\)$' | grep -q 'fmt_media = &g_sd.sdio_disk'; then
  ok "the format works in the card's own media block, cleared before and after"
else bad "the format does not use the card's own media block"; fi
check() { # file macro minimum what
  n=$(size "$1" "$2")
  if [ -n "$n" ] && [ "$n" -ge "$3" ]; then ok "$4: $2 is $n bytes (at least $3)"; else bad "$4: $2 is ${n:-missing} bytes (needs $3)"; fi
}
check "$SS/ss_rec_glue.c" REC_TASK_STACK 16384 "ss_rec and ss_recup (card writes, the format, uploads)"
check "$SS/ss_play_glue.c" PLAY_TASK_STACK 16384 "ss_play (card reads)"
check "$SS/ss_clip_glue.c" CLIP_TASK_STACK 16384 "ss_clip (clip files on the card)"
check "$SS/ss_wake_glue.c" WAKE_TASK_STACK 16384 "ss_wake (the network's state)"
check "$SS/ss_service.c" SS_TASK_STACK 24576 "sitesentry (detect, check-ins)"
check "$SS/ss_live_glue.c" LIVE_TASK_STACK 16384 "ss_live (the RTMP connect)"
psram=0
for f in ss_rec_glue.c ss_play_glue.c ss_clip_glue.c ss_wake_glue.c ss_service.c ss_live_glue.c; do
  if grep -E '^static uint8_t [a-z_]*stack[a-z_]*\[[A-Z_]+\].*IN_PSRAM;' "$SS/$f" >/dev/null; then :; else bad "$f: the task stack is not in PSRAM"; psram=1; fi
done
[ $psram = 0 ] && ok "the larger stacks are all in PSRAM (no internal RAM used)"
sf=0
for t in sitesentry webhook_push ss_super ss_clip ss_rec ss_recup ss_wake ss_live ss_play web_server encTask tcpip_thread; do
  if body "$SS/ss_super_glue.c" '^void ss_super_add_to_status' | grep -q "\"$t\""; then :; else bad "the check-in's stack_free has no $t"; sf=1; fi
done
[ $sf = 0 ] && ok "every check-in carries sitesentry.stack_free for all 12 tasks"
if [ $fail = 0 ]; then echo "All stack source checks passed"; fi
exit $fail
