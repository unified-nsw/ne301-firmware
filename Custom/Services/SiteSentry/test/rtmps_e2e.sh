#!/bin/sh
# SiteSentry fork: rtmps:// and rtmp:// for live video (us-v4.3.1-6), on the build computer.
# The camera's own RTMP code (librtmp with the fork's TLS hook, CamThink's publisher, ss_rtmps.c,
# mbedTLS) publishes a real H.264 stream shaped like the camera's (1280x720, 30 fps, baseline,
# a key frame every second) with a portal style stream key, at real time:
#  1. certificate checks against openssl s_server (right name and root, wrong name, IP address,
#     unknown root, checks off, unreadable roots);
#  2. rtmp:// to ffmpeg as an RTMP server;
#  3. rtmps:// to the same through a TLS front (tls_proxy.py; MediaMTX's rtmps listener is the
#     same thing), with an ECDSA server certificate under an RSA root, like Let's Encrypt's;
#  4. rtmps:// refused: an unknown root, and the right server reached by IP address.
# The received streams are read by ffprobe and decoded; every frame must match the source.
# Usage: sh rtmps_e2e.sh <rtmps_test binary> <work dir>
set -e
BIN=$1
DIR=$2
mkdir -p "$DIR"
if [ ! -s "$DIR/srv.pem" ]; then
  ( cd "$DIR" && \
    openssl req -x509 -newkey rsa:2048 -nodes -keyout ca.key -out ca.pem -days 30 -subj "/CN=SiteSentry test CA" 2>/dev/null && \
    openssl req -x509 -newkey rsa:2048 -nodes -keyout other.key -out other.pem -days 30 -subj "/CN=Other CA" 2>/dev/null && \
    openssl ecparam -name prime256v1 -genkey -noout -out srv.key && \
    openssl req -new -key srv.key -out srv.csr -subj "/CN=localhost" 2>/dev/null && \
    printf "subjectAltName=DNS:localhost\n" > ext.cnf && \
    openssl x509 -req -in srv.csr -CA ca.pem -CAkey ca.key -CAcreateserial -out srv.pem -days 30 -extfile ext.cnf 2>/dev/null )
fi
fail=0
KEY='cam-7f3a?user=cam&pass=0123456789abcdef'

echo "== RTMPS: certificate checks =="
openssl s_server -accept 48444 -cert "$DIR/srv.pem" -key "$DIR/srv.key" -quiet -naccept 6 >/dev/null 2>&1 &
sleep 1
if "$BIN" certs "$DIR/ca.pem" "$DIR/other.pem" 48444 > "$DIR/certs.log" 2>&1; then :; else fail=1; fi
sed -n '2,$p' "$DIR/certs.log"
wait 2>/dev/null || true

if ! command -v ffmpeg >/dev/null 2>&1 || ! command -v ffprobe >/dev/null 2>&1 || ! command -v python3 >/dev/null 2>&1; then
  echo "== RTMP and RTMPS publishing: skipped (needs ffmpeg, ffprobe and python3) =="
  exit $fail
fi
echo "== RTMP and RTMPS publishing, the camera's code to an RTMP server =="
if [ ! -s "$DIR/cam.h264" ]; then
  ffmpeg -hide_banner -loglevel error -y -f lavfi -i testsrc2=size=1280x720:rate=30 -t 6 \
    -c:v libx264 -profile:v baseline -pix_fmt yuv420p -g 30 -keyint_min 30 -sc_threshold 0 -bf 0 -refs 1 \
    -b:v 1800k -maxrate 2200k -bufsize 2000k -x264-params repeat-headers=1 -f h264 "$DIR/cam.h264"
fi
ffmpeg -v error -i "$DIR/cam.h264" -frames:v 150 -f framemd5 - | grep -v '^#' | awk -F, '{print $6}' > "$DIR/src.md5"

received() {  # name: the received file must hold exactly the source's first 150 frames
  f="$DIR/$1.flv"
  info=$(ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=codec_name,width,height,nb_read_frames -of default=nw=1 "$f" 2>/dev/null || true)
  codec=$(echo "$info" | sed -n 's/^codec_name=//p'); w=$(echo "$info" | sed -n 's/^width=//p')
  h=$(echo "$info" | sed -n 's/^height=//p'); n=$(echo "$info" | sed -n 's/^nb_read_frames=//p')
  ffmpeg -v error -i "$f" -f framemd5 - 2>/dev/null | grep -v '^#' | awk -F, '{print $6}' > "$DIR/$1.md5" || true
  if [ "$codec" = h264 ] && [ "$w" = 1280 ] && [ "$h" = 720 ] && [ "$n" = 150 ] && cmp -s "$DIR/$1.md5" "$DIR/src.md5"; then
    echo "  ok    $2: the server received h264 ${w}x${h}, $n frames, each the same as the source"
  else
    echo "  FAIL  $2: received '$codec' ${w}x${h}, $n frames"; fail=1
  fi
}

serve() {  # port file: ffmpeg as an RTMP server for one stream, writing what it receives
  rm -f "$DIR/$2.flv"
  timeout 40 ffmpeg -hide_banner -loglevel quiet -listen 1 -i "rtmp://127.0.0.1:$1/live/cam-7f3a" -c copy -f flv "$DIR/$2.flv" &
}

# 2. rtmp://
serve 19350 plain
sleep 1
if "$BIN" publish rtmp://localhost:19350/live "$KEY" "$DIR/ca.pem" "$DIR/cam.h264" 5 > "$DIR/plain.log" 2>&1; then :; else fail=1; fi
sed 's/^/  /' "$DIR/plain.log"
wait 2>/dev/null || true
received plain "rtmp://"

# 3. rtmps:// through a TLS front
serve 19351 tls
timeout 40 python3 -I tls_proxy.py 19443 "$DIR/srv.pem" "$DIR/srv.key" 19351 1 >/dev/null 2>&1 &
sleep 1.5
if "$BIN" publish rtmps://localhost:19443/live "$KEY" "$DIR/ca.pem" "$DIR/cam.h264" 5 > "$DIR/tls.log" 2>&1; then :; else fail=1; fi
sed 's/^/  /' "$DIR/tls.log"
wait 2>/dev/null || true
received tls "rtmps://"

# 4. refused: an unknown root, then the server's IP address instead of its name
timeout 20 python3 -I tls_proxy.py 19444 "$DIR/srv.pem" "$DIR/srv.key" 19352 2 >/dev/null 2>&1 &
sleep 1.5
set +e
"$BIN" publish rtmps://localhost:19444/live "$KEY" "$DIR/other.pem" "$DIR/cam.h264" 1 > "$DIR/refused1.log" 2>&1; r1=$?
"$BIN" publish rtmps://127.0.0.1:19444/live "$KEY" "$DIR/ca.pem" "$DIR/cam.h264" 1 > "$DIR/refused2.log" 2>&1; r2=$?
set -e
wait 2>/dev/null || true
if [ $r1 = 2 ] && grep -q "certificate refused" "$DIR/refused1.log" && grep -q "verify flags 0x8" "$DIR/refused1.log"; then
  echo "  ok    rtmps:// to a server under an unknown root: refused, nothing sent"
else echo "  FAIL  unknown root was not refused (exit $r1)"; cat "$DIR/refused1.log"; fail=1; fi
if [ $r2 = 2 ] && grep -q "certificate refused" "$DIR/refused2.log" && grep -q "verify flags 0x4" "$DIR/refused2.log"; then
  echo "  ok    rtmps:// to the right server by IP address: refused (the name must match)"
else echo "  FAIL  IP address was not refused (exit $r2)"; cat "$DIR/refused2.log"; fail=1; fi
if grep -q "0123456789abcdef" "$DIR/certs.log" "$DIR/plain.log" "$DIR/tls.log" "$DIR/refused1.log" "$DIR/refused2.log"; then
  echo "  FAIL  the stream password appears in the output"; fail=1
else echo "  ok    the stream password never appears in the output"; fi

if [ $fail = 0 ]; then echo "All RTMP and RTMPS checks passed"; fi
exit $fail
