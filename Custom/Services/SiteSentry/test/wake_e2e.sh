#!/bin/sh
# SiteSentry fork: instant wake (us-v4.3.1-8) end to end on the build computer.
# The camera's own MQTT client, TLS layer and wake code (wake_e2e.c) against mosquitto over TLS,
# set up as the contract asks of the wake server: a password per camera, each camera allowed to
# subscribe to its own topic only (ss/<username>/wake), the portal allowed to publish, and a local
# plain listener for the portal's publisher. A test CA stands in for Let's Encrypt.
#  1. connects: TLS with the name check, MQTT 3.1.1, keepalive 60, client id and user the camera id
#  2. refusals in words: wrong key, another camera's topic, unknown root, wrong host name, no server
#  3. wakes: the time from the portal's publish to the check-in, bursts, a wake during a check-in,
#     payloads, another camera's topic, memory, set_wake off
#  4. the broker goes away and comes back: lost, the 5 s back-off, connected again
#  5. the wake key is in no output and no broker log
# Usage: sh wake_e2e.sh <wake_e2e binary> <work dir>. Skipped without mosquitto.
BIN=$1
DIR=$2
HERE=$(cd "$(dirname "$0")" && pwd)
if ! command -v mosquitto >/dev/null 2>&1 || ! command -v mosquitto_passwd >/dev/null 2>&1; then
  echo "== Instant wake end to end: skipped (needs mosquitto and mosquitto_passwd) =="
  exit 0
fi
set -e
rm -rf "$DIR"
mkdir -p "$DIR"
cd "$DIR"
openssl req -x509 -newkey rsa:2048 -nodes -keyout ca.key -out ca.pem -days 30 -subj "/CN=SiteSentry wake test CA" 2>/dev/null
openssl req -x509 -newkey rsa:2048 -nodes -keyout other.key -out other.pem -days 30 -subj "/CN=Other CA" 2>/dev/null
mk() {  # name, CA, host name on the certificate
  openssl req -newkey rsa:2048 -nodes -keyout "$1.key" -out "$1.csr" -subj "/CN=$3" 2>/dev/null
  printf "subjectAltName=DNS:%s\n" "$3" > "$1.cnf"
  openssl x509 -req -in "$1.csr" -CA "$2.pem" -CAkey "$2.key" -CAcreateserial -out "$1.pem" -days 30 -extfile "$1.cnf" 2>/dev/null
}
mk srv ca localhost
mk srv-other other localhost
mk srv-name ca wake.test
set +e

CAM=6f1c2a7e-0b3d-4c55-9a71-3c2e8d9f1a20
CAM2=0b9d1e44-7c2f-4e8a-b1d3-5a6c7e8f9012
KEY=$(head -c 32 /dev/urandom | base64 | tr '+/' '-_' | tr -d '=\n')
KEY2=$(head -c 32 /dev/urandom | base64 | tr '+/' '-_' | tr -d '=\n')
PKEY=$(head -c 24 /dev/urandom | base64 | tr '+/' '-_' | tr -d '=\n')
TOPIC="ss/$CAM/wake"
mosquitto_passwd -c -b passwd "$CAM" "$KEY" 2>/dev/null
mosquitto_passwd -b passwd "$CAM2" "$KEY2" 2>/dev/null
mosquitto_passwd -b passwd portal "$PKEY" 2>/dev/null
cat > acl <<EOF
user portal
topic write ss/+/wake

pattern read ss/%u/wake
EOF
P=48883; PO=48884; PN=48885; PP=48886; PL=48887; PF=48888
conf() {  # file, log, listeners...
  {
    echo "per_listener_settings false"
    echo "allow_anonymous false"
    echo "password_file $DIR/passwd"
    echo "acl_file $DIR/acl"
    echo "persistence false"
    echo "log_dest file $2"
    echo "log_type all"
    echo "connection_messages true"
    # as root, mosquitto would change to its own user, which cannot read this folder
    [ "$(id -u)" = 0 ] && echo "user root"
  } > "$1"
}
listener() {  # file, port, cert name
  printf "\nlistener %s 127.0.0.1\ncertfile %s/%s.pem\nkeyfile %s/%s.key\n" "$2" "$DIR" "$3" "$DIR" "$3" >> "$1"
}
conf main.conf "$DIR/mosquitto.log"
listener main.conf $P srv
listener main.conf $PO srv-other
listener main.conf $PN srv-name
printf "\nlistener %s 127.0.0.1\n" $PP >> main.conf
conf lost.conf "$DIR/mosquitto-lost.log"
echo "pid_file $DIR/lost.pid" >> lost.conf
listener lost.conf $PL srv
chmod 600 passwd acl
mosquitto -c main.conf -d
sleep 1
if ! grep -q "Opening ipv4 listen socket on port $PP" mosquitto.log; then
  echo "== Instant wake end to end: mosquitto did not start =="; cat mosquitto.log; exit 1
fi
fail=0
run() {  # title, args...
  t=$1; shift
  echo "== $t =="
  if "$BIN" "$@" > out.txt 2> err.txt; then :; else fail=1; fi
  cat out.txt; cat out.txt err.txt >> all.txt
  grep "checks passed\|checks FAILED" out.txt | sed -n 's/.*(\([0-9]*\) checks passed).*/\1/p' >> counts.txt
  grep -q "checks FAILED" out.txt && grep '^\[cam' err.txt | tail -5
  return 0
}
run "Instant wake: connects (TLS, name check, MQTT 3.1.1)" connect "$DIR/ca.pem" localhost $P "$CAM" "$KEY" "$TOPIC" connected
echo "== Instant wake: what the wake server saw =="
line=$(grep "New client connected" mosquitto.log | grep "as $CAM " | head -1)
case "$line" in
  *"(p2, c1, k60, u'$CAM')"*) echo "  ok    the server saw MQTT 3.1.1, clean session, keepalive 60, client id and user the camera id"; echo 1 >> counts.txt ;;
  *) echo "  FAIL  the server saw: $line"; fail=1 ;;
esac
if grep "$CAM" mosquitto.log | grep -q "ss/$CAM/wake"; then echo "  ok    subscribed to its own topic only"; echo 1 >> counts.txt
else echo "  FAIL  no subscription in the broker log"; fail=1; fi

run "Instant wake: a wrong wake key" connect "$DIR/ca.pem" localhost $P "$CAM" "${KEY2}" "$TOPIC" "the wake server refused the camera's login"
run "Instant wake: another camera's topic (mosquitto's access list)" foreign "$DIR/ca.pem" localhost $P "$CAM" "$KEY" "ss/$CAM2/wake" $PP portal "$PKEY"
for code in 80 87 8F 00 01 02; do
  python3 "$HERE/wake_fake_broker.py" $PF "$DIR/srv.pem" "$DIR/srv.key" $code &
  sleep 1
  case $code in
    8*) run "Instant wake: a server that refuses the subscription (SUBACK 0x$code)" connect "$DIR/ca.pem" localhost $PF "$CAM" "$KEY" "$TOPIC" "the wake server refused the camera's topic" ;;
    *)  run "Instant wake: a server that grants the subscription (SUBACK 0x$code)" connect "$DIR/ca.pem" localhost $PF "$CAM" "$KEY" "$TOPIC" connected ;;
  esac
  wait
done
run "Instant wake: a certificate from an unknown root" connect "$DIR/ca.pem" localhost $PO "$CAM" "$KEY" "$TOPIC" "the wake server's certificate was refused (not from a trusted root)"
run "Instant wake: a certificate for another name" connect "$DIR/ca.pem" localhost $PN "$CAM" "$KEY" "$TOPIC" "the wake server's certificate was refused (wrong host name)"
run "Instant wake: no server" connect "$DIR/ca.pem" localhost 48899 "$CAM" "$KEY" "$TOPIC" "could not reach the wake server"
run "Instant wake: wakes and check-ins" wakes "$DIR/ca.pem" localhost $P "$CAM" "$KEY" "$TOPIC" $PP portal "$PKEY"

if command -v valgrind >/dev/null 2>&1; then
  echo "== Instant wake: nothing lost and no memory errors (valgrind) =="
  valgrind --leak-check=full --errors-for-leak-kinds=definite,indirect --error-exitcode=9 \
    "$BIN" rounds "$DIR/ca.pem" localhost $P "$CAM" "$KEY" "$TOPIC" $PP portal "$PKEY" > out.txt 2> vg.txt
  vr=$?
  cat out.txt; cat out.txt >> all.txt; grep -v '^==' vg.txt >> all.txt
  grep "checks passed" out.txt | sed -n 's/.*(\([0-9]*\) checks passed).*/\1/p' >> counts.txt
  lost=$(grep "definitely lost:" vg.txt | sed 's/.*lost: //'); errs=$(grep "ERROR SUMMARY" vg.txt | sed 's/.*SUMMARY: //')
  if [ $vr = 0 ]; then echo "  ok    valgrind: definitely lost $lost; $errs"; echo 1 >> counts.txt
  else echo "  FAIL  valgrind (exit $vr): definitely lost $lost; $errs"; fail=1; fi
else
  echo "== Instant wake: valgrind not installed, leak check skipped =="
fi

mosquitto -c lost.conf -d
sleep 1
export WAKE_BROKER_STOP="kill \$(cat $DIR/lost.pid) && sleep 0.2"
export WAKE_BROKER_START="mosquitto -c $DIR/lost.conf -d"
run "Instant wake: the wake server goes away and comes back" lost "$DIR/ca.pem" localhost $PL "$CAM" "$KEY" "$TOPIC"
export WAKE_INTRUDER="mosquitto_sub -h localhost -p $P --cafile $DIR/ca.pem -u $CAM -P not-the-key-0123456789 -i $CAM -t x -C 1 -W 2 >/dev/null 2>&1"
run "Instant wake: a refused login with the camera's client id" takeover "$DIR/ca.pem" localhost $P "$CAM" "$KEY" "$TOPIC"
[ -s lost.pid ] && kill "$(cat lost.pid)" 2>/dev/null
pkill -f "mosquitto -c main.conf" 2>/dev/null

echo "== Instant wake: the wake key in no output and no broker log =="
leak=0
for k in "$KEY" "$KEY2" "$PKEY"; do
  part=$(printf %s "$k" | cut -c1-12)
  if grep -q -- "$part" all.txt mosquitto.log mosquitto-lost.log 2>/dev/null; then leak=1; fi
done
if [ $leak = 0 ]; then echo "  ok    no part of any key in $(wc -l < all.txt) lines of camera output or the broker logs"; echo 1 >> counts.txt
else echo "  FAIL  a key appears in the output"; fail=1; fi

total=$(awk '{s+=$1} END {print s+0}' counts.txt)
if [ $fail = 0 ]; then echo "All $total instant wake end to end checks passed"; else echo "Instant wake end to end checks FAILED"; fi
exit $fail
