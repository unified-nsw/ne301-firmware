#!/bin/sh
# SiteSentry fork: Recording mode must never hold up the encoder or detection. The video hub's
# callback (the encoder's thread) and the calls the capture gate makes only copy a frame or note a
# detection: no file call, no writer call, no waiting on the index lock. Everything that touches
# the card runs in the recording task. Usage: sh rec_sites.sh <repository root>
set -e
ROOT=$1
G="$ROOT/Custom/Services/SiteSentry/ss_rec_glue.c"
echo "== Recording mode: the encoder's callback and the gate never touch the card =="
fail=0
body() {  # the body of a function in ss_rec_glue.c
  awk -v f="$1" '$0 ~ "^[a-z].*[ *]" f "\\(" { on = 1 } on { print } on && /^}/ { exit }' "$G"
}
for fn in hub_frame ss_rec_detection ss_rec_watching ss_rec_set_inputs; do
  b=$(body "$fn")
  if [ -z "$b" ]; then echo "  FAIL  $fn not found"; fail=1; continue; fi
  if echo "$b" | grep -Eq 'disk_file_|ss_recw_|ss_recfs_|ss_recj_|op_[a-z]+\(|ilock\(|osDelay|http_client'; then
    echo "  FAIL  $fn touches the card, the index or the network"; fail=1
  else
    echo "  ok    $fn only copies or notes (no file call, no index lock, no wait)"
  fi
done
# the queue lock is only ever waited on for a moment from the encoder's side
if body hub_frame | grep -q 'qlock(20)'; then echo "  ok    hub_frame waits at most 20 ms for the queue, then drops the frame"; else echo "  FAIL  hub_frame waits longer"; fail=1; fi
if body ss_rec_detection | grep -q 'qlock(50)'; then echo "  ok    the gate waits at most 50 ms"; else echo "  FAIL  the gate waits longer"; fail=1; fi
# the writer works without the queue lock while it writes
if body write_step | awk '/qunlock\(\);/{n++} /ss_recw_frame/{ if (n < 1) bad = 1 } END { exit bad }'; then
  echo "  ok    write_step writes to the card with the queue unlocked"
else
  echo "  FAIL  write_step writes with the queue locked"; fail=1
fi
# us-v4.3.1-21: a replaced upload stops at its next piece, also while it waits out a burst
if body body_read | awk '/while \(ss_burst_active\(\)\)/{inl=1} inl && /up_cancelled\(\)/{ok=1} END { exit !ok }'; then
  echo "  ok    body_read stops a replaced upload inside the burst wait too"
else
  echo "  FAIL  body_read does not check for a replace inside the burst wait"; fail=1
fi
if [ $fail = 0 ]; then echo "All recording call-site checks passed"; fi
exit $fail
