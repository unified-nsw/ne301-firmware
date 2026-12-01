#!/bin/sh
# SiteSentry fork (us-v4.3.1-9): instant wake end to end against NanoMQ, the wake server the portal
# chose (0.25.7). The camera's own MQTT client, TLS layer and wake code (wake_e2e.c), as in
# wake_e2e.sh, against NanoMQ over TLS with a test CA, set up as the portal sets it up: a password
# per camera, each user allowed to subscribe to ss/${username}/wake only (read only), the portal
# allowed to publish, and a local plain listener for the portal's publisher.
#  1. connects; 2. a wrong key; 3. another camera's topic (NanoMQ answers SUBACK 0x87);
#  4. wakes and check-ins; 5. valgrind; 6. the server goes away and comes back;
#  7. a refused login that reuses the camera's client id (NanoMQ 0.25.7 drops the camera's
#     connection for it: the camera must come back by itself); 8. the key in no output.
# Usage: sh wake_nanomq.sh <wake_e2e binary> <work dir> <nanomq binary, or empty to skip>.
# NanoMQ 0.25.7 for Linux amd64: the release's nanomq-0.25.7-linux-amd64.deb, sha256
# eb2ecf53c7f95474b8e82c5ae69802f39361a9b7b421c571d205611c98e83d50 (its bin/nanomq runs from
# wherever the package is unpacked: dpkg-deb -x).
BIN=$1
DIR=$2
NMQ=$3
if [ -z "$NMQ" ] || [ ! -x "$NMQ" ] || ! command -v mosquitto_sub >/dev/null 2>&1; then
  echo "== Instant wake against NanoMQ: skipped (set NANOMQ=<path to nanomq 0.25.7>; needs mosquitto-clients) =="
  exit 0
fi
set -e
rm -rf "$DIR"
mkdir -p "$DIR"
cd "$DIR"
openssl req -x509 -newkey rsa:2048 -nodes -keyout ca.key -out ca.pem -days 30 -subj "/CN=SiteSentry wake test CA" 2>/dev/null
openssl req -newkey rsa:2048 -nodes -keyout srv.key -out srv.csr -subj "/CN=localhost" 2>/dev/null
printf "subjectAltName=DNS:localhost\n" > srv.cnf
openssl x509 -req -in srv.csr -CA ca.pem -CAkey ca.key -CAcreateserial -out srv.pem -days 30 -extfile srv.cnf 2>/dev/null
set +e

CAM=6f1c2a7e-0b3d-4c55-9a71-3c2e8d9f1a20
CAM2=0b9d1e44-7c2f-4e8a-b1d3-5a6c7e8f9012
KEY=$(head -c 32 /dev/urandom | base64 | tr '+/' '-_' | tr -d '=\n')
KEY2=$(head -c 32 /dev/urandom | base64 | tr '+/' '-_' | tr -d '=\n')
PKEY=$(head -c 24 /dev/urandom | base64 | tr '+/' '-_' | tr -d '=\n')
TOPIC="ss/$CAM/wake"
P=48983; PP=48986; PW=48989
cat > pwd.conf <<EOF
"$CAM": "$KEY"
"$CAM2": "$KEY2"
"portal": "$PKEY"
EOF
cat > acl.conf <<'EOF'
rules = [
  {"permit": "allow", "username": "portal", "action": "publish", "topics": ["ss/+/wake"]}
  {"permit": "allow", "username": "#", "action": "subscribe", "topics": ["ss/${username}/wake"]}
  {"permit": "deny"}
]
EOF
chmod 600 pwd.conf acl.conf
cat > nanomq.conf <<EOF
mqtt { max_packet_size = 1MB, keepalive_multiplier = 1.25 }
listeners.tcp { bind = "127.0.0.1:$PP" }
listeners.ssl {
  bind = "127.0.0.1:$P"
  keyfile = "$DIR/srv.key"
  certfile = "$DIR/srv.pem"
  cacertfile = "$DIR/ca.pem"
  verify_peer = false
  fail_if_no_peer_cert = false
}
listeners.wss { bind = "127.0.0.1:$PW/mqtt" }
log { to = [file], level = info, dir = "$DIR", file = "nanomq.log" }
auth {
  allow_anonymous = false
  no_match = deny
  deny_action = ignore
  password = {include "$DIR/pwd.conf"}
  acl = {include "$DIR/acl.conf"}
}
EOF
start_broker() { "$NMQ" start --conf "$DIR/nanomq.conf" > "$DIR/run.out" 2>&1 & echo $! > "$DIR/nanomq.pid"; sleep 1.5; }
stop_broker() { [ -s "$DIR/nanomq.pid" ] && kill "$(cat "$DIR/nanomq.pid")" 2>/dev/null; sleep 0.5; }
start_broker
echo "== Instant wake against NanoMQ ($NMQ) =="
fail=0
: > all.txt
: > counts.txt
run() {  # title, args...
  t=$1; shift
  echo "== $t =="
  if "$BIN" "$@" > out.txt 2> err.txt; then :; else fail=1; fi
  cat out.txt; cat out.txt err.txt >> all.txt
  sed -n 's/.*(\([0-9]*\) checks passed).*/\1/p' out.txt >> counts.txt
  grep -q "checks FAILED" out.txt && grep '^\[cam' err.txt | tail -5
  return 0
}
run "NanoMQ: connects (TLS, name check, MQTT 3.1.1)" connect "$DIR/ca.pem" localhost $P "$CAM" "$KEY" "$TOPIC" connected
# NanoMQ 0.25.7 closes the connection on a wrong password without a CONNACK, so the camera can
# only say the connection was refused (mosquitto answers CONNACK 5: "refused the camera's login")
run "NanoMQ: a wrong wake key" connect "$DIR/ca.pem" localhost $P "$CAM" "$KEY2" "$TOPIC" "the wake server refused the connection"
run "NanoMQ: another camera's topic (SUBACK 0x87)" connect "$DIR/ca.pem" localhost $P "$CAM" "$KEY" "ss/$CAM2/wake" "the wake server refused the camera's topic"
if grep -q "acl deny subscribe clientid \[$CAM\].*ss/$CAM2/wake" nanomq.log; then
  echo "  ok    NanoMQ's log: acl deny subscribe for the other camera's topic"; echo 1 >> counts.txt
else echo "  FAIL  no acl deny in NanoMQ's log"; fail=1; fi
run "NanoMQ: wakes and check-ins" wakes "$DIR/ca.pem" localhost $P "$CAM" "$KEY" "$TOPIC" $PP portal "$PKEY"
if command -v valgrind >/dev/null 2>&1; then
  echo "== NanoMQ: nothing lost and no memory errors (valgrind) =="
  valgrind --leak-check=full --errors-for-leak-kinds=definite,indirect --error-exitcode=9 \
    "$BIN" rounds "$DIR/ca.pem" localhost $P "$CAM" "$KEY" "$TOPIC" $PP portal "$PKEY" > out.txt 2> vg.txt
  vr=$?
  cat out.txt; cat out.txt >> all.txt; grep -v '^==' vg.txt >> all.txt
  sed -n 's/.*(\([0-9]*\) checks passed).*/\1/p' out.txt >> counts.txt
  lost=$(grep "definitely lost:" vg.txt | sed 's/.*lost: //'); errs=$(grep "ERROR SUMMARY" vg.txt | sed 's/.*SUMMARY: //')
  if [ $vr = 0 ]; then echo "  ok    valgrind: definitely lost $lost; $errs"; echo 1 >> counts.txt
  else echo "  FAIL  valgrind (exit $vr): definitely lost $lost; $errs"; fail=1; fi
fi
export WAKE_BROKER_STOP="kill \$(cat $DIR/nanomq.pid) && sleep 0.3"
export WAKE_BROKER_START="sh -c '\"$NMQ\" start --conf \"$DIR/nanomq.conf\" > \"$DIR/run2.out\" 2>&1 & echo \$! > \"$DIR/nanomq.pid\"'"
run "NanoMQ: the wake server goes away and comes back" lost "$DIR/ca.pem" localhost $P "$CAM" "$KEY" "$TOPIC"
sleep 1
export WAKE_INTRUDER="mosquitto_sub -h localhost -p $P --cafile $DIR/ca.pem -u $CAM -P not-the-key-0123456789 -i $CAM -t x -C 1 -W 2 >/dev/null 2>&1"
run "NanoMQ: a refused login with the camera's client id (known limit)" takeover "$DIR/ca.pem" localhost $P "$CAM" "$KEY" "$TOPIC"
stop_broker

echo "== NanoMQ: the wake key in no output and no broker log =="
leak=0
for k in "$KEY" "$KEY2" "$PKEY"; do
  part=$(printf %s "$k" | cut -c1-12)
  if grep -q -- "$part" all.txt nanomq.log 2>/dev/null; then leak=1; fi
done
if [ $leak = 0 ]; then echo "  ok    no part of any key in $(wc -l < all.txt) lines of camera output or NanoMQ's log"; echo 1 >> counts.txt
else echo "  FAIL  a key appears in the output"; fail=1; fi

total=$(awk '{s+=$1} END {print s+0}' counts.txt)
if [ $fail = 0 ]; then echo "All $total instant wake checks against NanoMQ passed"; else echo "Instant wake checks against NanoMQ FAILED"; fi
exit $fail
