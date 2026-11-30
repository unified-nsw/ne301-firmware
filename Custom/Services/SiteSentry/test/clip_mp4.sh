#!/bin/sh
# SiteSentry fork: alarm clips made on the build computer from a real H.264 stream, shaped like
# the camera's own encoder output (1280x720, 30 frames a second, baseline profile, one
# reference frame, an IDR with SPS and PPS every second, Annex B, about 1.8 Mbit/s), fed through
# the camera's own recorder and muxer (clip_test), then checked with ffprobe and decoded with
# ffmpeg. The clip's frames must decode to exactly the source's frames.
# Usage: sh clip_mp4.sh <clip_test binary> <work dir>
set -e
BIN=$1
DIR=$2
if ! command -v ffmpeg >/dev/null 2>&1 || ! command -v ffprobe >/dev/null 2>&1; then
  echo "== Alarm clips on real H.264: skipped (ffmpeg and ffprobe not installed) =="
  exit 0
fi
echo "== Alarm clips on real H.264 (ffmpeg, ffprobe) =="
mkdir -p "$DIR"
if [ ! -s "$DIR/cam.h264" ]; then
  ffmpeg -hide_banner -loglevel error -y -f lavfi -i testsrc2=size=1280x720:rate=30 -t 25 \
    -c:v libx264 -profile:v baseline -pix_fmt yuv420p -g 30 -keyint_min 30 -sc_threshold 0 -bf 0 -refs 1 \
    -b:v 1800k -maxrate 2200k -bufsize 2000k -x264-params repeat-headers=1 -f h264 "$DIR/cam.h264"
fi
"$BIN" "$DIR/cam.h264" "$DIR"
fail=0
check() {  # file frames min_s max_s
  f="$DIR/$1.mp4"
  info=$(ffprobe -v error -select_streams v:0 -show_entries stream=codec_name,width,height,nb_frames:format=duration,format_name -of default=nw=1 "$f")
  codec=$(echo "$info" | sed -n 's/^codec_name=//p'); w=$(echo "$info" | sed -n 's/^width=//p'); h=$(echo "$info" | sed -n 's/^height=//p')
  n=$(echo "$info" | sed -n 's/^nb_frames=//p'); d=$(echo "$info" | sed -n 's/^duration=//p')
  first=$(ffprobe -v trace "$f" 2>&1 | grep -o "type:'[a-z]*'" | sed -n '1,2p' | tr -d "\n")
  if ! ffmpeg -v error -i "$f" -f null - 2>"$DIR/$1.err" || [ -s "$DIR/$1.err" ]; then echo "  FAIL  $1 does not decode cleanly"; cat "$DIR/$1.err"; fail=1; fi
  ok=$(awk -v d="$d" -v lo="$3" -v hi="$4" 'BEGIN { print (d >= lo && d <= hi) ? 1 : 0 }')
  if [ "$codec" = h264 ] && [ "$w" = 1280 ] && [ "$h" = 720 ] && [ "$n" = "$2" ] && [ "$ok" = 1 ] && [ "$first" = "type:'ftyp'type:'moov'" ]; then
    echo "  ok    $1: h264 ${w}x${h}, $n frames, ${d} s, index first (ftyp, moov), decodes with no errors"
  else
    echo "  FAIL  $1: $codec ${w}x${h} $n frames ${d} s, boxes $first"; fail=1
  fi
}
check clip_default 300 9.9 10.1
check clip_no_lead_in 300 9.9 10.1
check clip_15s 450 14.9 15.1
check clip_1mb 136 4.0 5.0
# the default clip starts at the key frame 2 s before the trigger (frame 60) and is 300 frames
ffmpeg -v error -i "$DIR/clip_default.mp4" -f framemd5 - | grep -v '^#' | awk -F, '{print $6}' > "$DIR/a.md5"
ffmpeg -v error -i "$DIR/cam.h264" -vf "select='between(n\,60\,359)'" -fps_mode passthrough -f framemd5 - | grep -v '^#' | awk -F, '{print $6}' > "$DIR/b.md5"
if cmp -s "$DIR/a.md5" "$DIR/b.md5" && [ "$(wc -l < "$DIR/a.md5")" = 300 ]; then
  echo "  ok    clip_default: all 300 frames decode to exactly the source's frames 60 to 359"
else
  echo "  FAIL  clip_default: frames differ from the source"; fail=1
fi
if [ $fail = 0 ]; then echo "All real H.264 clip checks passed"; fi
exit $fail
