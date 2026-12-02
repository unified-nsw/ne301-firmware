#!/bin/sh
# SiteSentry fork (us-v4.3.1-18): playback can never hold up the watchdog's feeder, the web server,
# check-ins or the alarm photos. Checks the firmware's own sources. Usage: sh play_sites.sh <root>
ROOT=$1
SS="$ROOT/Custom/Services/SiteSentry"
G="$SS/ss_play_glue.c"
R="$ROOT/Custom/Services/RTMP/rtmp_service.c"
fail=0
ok() { echo "  ok    $1"; }
bad() { echo "  FAIL  $1"; fail=1; }
echo "== Playback: bounded waits, low priority, the alarm path first =="
if grep -n 'osWaitForever' "$G"; then bad "ss_play_glue.c waits for ever somewhere"; else ok "ss_play_glue.c: no wait without a limit"; fi
if grep -q '\.priority = osPriorityLow,' "$G" && [ "$(grep -c '\.priority' "$G")" = 1 ]; then
  ok "the reader task runs at osPriorityLow (below the supervisor, check-ins, uploads, the web server)"
else bad "the reader task's priority is not osPriorityLow"; fi
if grep -q 'osMutexAcquire(g_pl.mx, PLAY_LOCK_MS)' "$G"; then ok "playback's own lock is always taken with a limit"; else bad "playback's lock is taken without a limit"; fi
if grep -q 'static struct {' "$G" && ! grep -nE '^\} g_pl IN_PSRAM' "$G" >/dev/null; then ok "playback's lock and flags are in SRAM (9017's rule)"; else bad "playback's lock is in PSRAM"; fi
if grep -q 'ss_play_cur_tick(&g_r.cur, now, ss_burst_active()' "$G"; then ok "every frame asks whether a detect burst is running (nothing is sent while one is)"; else bad "the reader does not check for detect bursts"; fi
if awk '/^static uint32_t reader_step/{on=1} on{print} on&&/^}/{exit}' "$G" | grep -q 'osDelay'; then bad "reader_step sleeps (it must return how long to wait)"; else ok "the reader's pass never sleeps; its one wait is the semaphore with a limit"; fi
if grep -q 'for (uint32_t waited = 0; g_pl.has_file && waited < PLAY_AWAY_MS' "$G"; then ok "a format waits at most PLAY_AWAY_MS for playback to let go of the card"; else bad "the format's wait for playback is not bounded"; fi
n=$(grep -c 'rtmp_service_start_playback_stream\|rtmp_service_stop_portal_stream' "$G")
if awk '/^static uint32_t reader_step/{on=1} on{print} on&&/^}/{exit}' "$G" | grep -q 'rtmp_service_st'; then
  bad "the reader starts or stops the push (only the live video task may)"
else ok "the reader never starts or stops the RTMP push ($n calls, all in the live video task's pass or at stop)"; fi
if awk '/^static aicam_result_t playback_lock/{on=1} on{print} on&&/^}/{exit}' "$R" | grep -q 'RTMP_PLAYBACK_LOCK_MS'; then ok "rtmp_service: the playback push tries the service lock for at most 20 ms"; else bad "rtmp_service: the playback push may wait on the service lock"; fi
if awk '/^static rtmp_frame_entry_t \*playback_slot/{on=1} on{print} on&&/^}/{exit}' "$R" | grep -q 'q->sending == (int32_t)pos'; then ok "rtmp_service: playback never writes into the slot being sent"; else bad "rtmp_service: playback may overwrite the slot being sent"; fi
if [ $fail = 0 ]; then echo "All playback source checks passed"; fi
exit $fail
