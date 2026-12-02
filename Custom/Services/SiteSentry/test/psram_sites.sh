#!/bin/sh
# SiteSentry fork (us-v4.3.1-17): nothing the web page reaches before a service starts may be read
# from PSRAM (never zeroed). Checks the firmware's own sources. Usage: sh psram_sites.sh <repository root>
set -e
ROOT=$1
SS="$ROOT/Custom/Services/SiteSentry"
fail=0
echo "== Start-up flags and locks are in SRAM, and bad lock pointers are refused =="
if grep -nE 'g_rec\.(started|qmx|ixmx)|g_clip\.(started|mutex)' "$SS/ss_rec_glue.c" "$SS/ss_clip_glue.c"; then
  echo "  FAIL  a start flag or lock is still read from the PSRAM context"; fail=1
else
  echo "  ok    no start flag or lock is read from g_rec or g_clip"
fi
for v in "static bool s_rec_started;" "static osMutexId_t s_qmx;" "static osMutexId_t s_ixmx;"; do
  if grep -qF "$v" "$SS/ss_rec_glue.c"; then echo "  ok    ss_rec_glue.c: $v (SRAM)"; else echo "  FAIL  ss_rec_glue.c: $v missing"; fail=1; fi
done
for v in "static bool s_clip_started;" "static osMutexId_t s_clip_mx;"; do
  if grep -qF "$v" "$SS/ss_clip_glue.c"; then echo "  ok    ss_clip_glue.c: $v (SRAM)"; else echo "  FAIL  ss_clip_glue.c: $v missing"; fail=1; fi
done
if grep -nE '^static (bool|osMutexId_t) s_(rec_started|qmx|ixmx|clip_started|clip_mx).*IN_PSRAM' "$SS/ss_rec_glue.c" "$SS/ss_clip_glue.c"; then
  echo "  FAIL  a start flag or lock was put in PSRAM"; fail=1
fi
if awk '/^void ss_clip_status_json/{on=1} on{print} on&&/^}/{exit}' "$SS/ss_clip_glue.c" | grep -q 's_clip_started'; then
  echo "  ok    ss_clip_status_json checks that clips started before it locks"
else
  echo "  FAIL  ss_clip_status_json locks without checking that clips started"; fail=1
fi
OS2="$ROOT/Middlewares/ST/cmsis_rtos_threadx/cmsis_os2.c"
n=$(grep -c 'rtos2_mutex_ptr_ok(mutex_id, __builtin_return_address(0))' "$OS2" || true)
if [ "$n" = 2 ]; then echo "  ok    osMutexAcquire and osMutexRelease refuse a pointer outside RAM (and keep its caller)"; else echo "  FAIL  the RAM check is in $n of the 2 lock calls"; fail=1; fi
IT="$ROOT/Appli/Core/Src/stm32n6xx_it.c"
for h in hardfault_body memmanage_body busfault_body securefault_body nmi_body; do
  if grep -q "b $h" "$IT"; then echo "  ok    $h: breadcrumb, then restart at once"; else echo "  FAIL  $h missing"; fail=1; fi
done
if awk '/static void fault_restart/{on=1} on{print} on&&/^}/{exit}' "$IT" | grep -q 'NVIC_SystemReset'; then
  echo "  ok    the fault handlers restart with NVIC_SystemReset after the breadcrumb (no 16 s spin)"
else
  echo "  FAIL  the fault handlers do not restart at once"; fail=1
fi
if [ $fail = 0 ]; then echo "All PSRAM and fault handler source checks passed"; fi
exit $fail
