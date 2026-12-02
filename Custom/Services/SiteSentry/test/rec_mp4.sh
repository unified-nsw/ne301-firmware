#!/bin/sh
# SiteSentry fork: Recording mode on a real H.264 stream. A 60 second stream shaped like the
# camera's encoder output (1280x720, 30 frames a second, baseline profile, one reference frame, an
# IDR with SPS and PPS every second, Annex B, about 2 Mbit/s: set_video standard) goes through the
# camera's own recorder (ss_recmode.c) and writer (ss_recfs.c) onto FileX on an exFAT RAM disk:
# someone in view from 8 s to 44 s (a 30 s cap here, so it rolls), and again at 52 s with a power
# cut 4 s into that recording. Checked with ffprobe and ffmpeg: the card files (moov at the end),
# the uploads made from them (index first), and the recording cut short and recovered; every frame
# of every file must decode to exactly the source's frame.
# Usage: sh rec_mp4.sh <recfs_test binary> <work dir>
set -e
BIN=$1
DIR=$2
if ! command -v ffmpeg >/dev/null 2>&1 || ! command -v ffprobe >/dev/null 2>&1; then
  echo "== Recordings on real H.264: skipped (ffmpeg and ffprobe not installed) =="
  exit 0
fi
mkdir -p "$DIR"
if [ ! -s "$DIR/cam60.h264" ]; then
  ffmpeg -hide_banner -loglevel error -y -f lavfi -i testsrc2=size=1280x720:rate=30 -t 60 \
    -c:v libx264 -profile:v baseline -pix_fmt yuv420p -g 30 -keyint_min 30 -sc_threshold 0 -bf 0 -refs 1 \
    -b:v 2000k -maxrate 2400k -bufsize 2000k -x264-params repeat-headers=1 -f h264 "$DIR/cam60.h264"
fi
"$BIN" "$DIR/cam60.h264" "$DIR"
echo "== Recordings on real H.264 (ffmpeg, ffprobe) =="
fail=0
check() {  # file first_frame frames seconds boxes
  f="$DIR/$1.mp4"
  info=$(ffprobe </dev/null -v error -select_streams v:0 -show_entries stream=codec_name,width,height,nb_frames:format=duration -of default=nw=1 "$f")
  codec=$(echo "$info" | sed -n 's/^codec_name=//p'); w=$(echo "$info" | sed -n 's/^width=//p'); h=$(echo "$info" | sed -n 's/^height=//p')
  n=$(echo "$info" | sed -n 's/^nb_frames=//p'); d=$(echo "$info" | sed -n 's/^duration=//p')
  order=$(ffprobe </dev/null -v trace "$f" 2>&1 | grep -o "type:'[a-z]*' parent:'root'" | sed "s/ parent:'root'//; s/type://; s/'//g" | tr '\n' ' ' | sed 's/ $//')
  if ! ffmpeg -nostdin -v error -i "$f" -f null - 2>"$DIR/$1.err" || [ -s "$DIR/$1.err" ]; then echo "  FAIL  $1 does not decode cleanly"; cat "$DIR/$1.err"; fail=1; fi
  ok=$(awk -v d="$d" -v want="$4" 'BEGIN { x = d - want; if (x < 0) x = -x; print (x <= 0.05) ? 1 : 0 }')
  ffmpeg -nostdin -v error -i "$f" -f framemd5 - | grep -v '^#' | awk -F, '{print $6}' > "$DIR/$1.md5"
  last=$(($2 + $3 - 1))
  ffmpeg -nostdin -v error -i "$DIR/cam60.h264" -vf "select='between(n\,$2\,$last)'" -fps_mode passthrough -f framemd5 - | grep -v '^#' | awk -F, '{print $6}' > "$DIR/$1.src.md5"
  same=0; cmp -s "$DIR/$1.md5" "$DIR/$1.src.md5" && same=1
  if [ "$codec" = h264 ] && [ "$w" = 1280 ] && [ "$h" = 720 ] && [ "$n" = "$3" ] && [ "$ok" = 1 ] && [ "$order" = "$5" ] && [ $same = 1 ]; then
    echo "  ok    $1: h264 ${w}x${h}, $n frames, ${d} s, boxes $order, decodes with no errors, every frame the source's $2 to $last"
  else
    echo "  FAIL  $1: $codec ${w}x${h} $n frames (want $3) ${d} s (want $4), boxes $order (want $5), same frames $same"; fail=1
  fi
}
while read -r name first frames secs; do
  if [ "$name" = cut ]; then
    check cut_card "$first" "$frames" "$secs" "ftyp mdat moov"
    check cut_upload "$first" "$frames" "$secs" "ftyp moov mdat"
  else
    check "${name}_card" "$first" "$frames" "$secs" "ftyp mdat moov"
    check "${name}_upload" "$first" "$frames" "$secs" "ftyp moov mdat"
  fi
done < "$DIR/manifest.txt"
lines=$(wc -l < "$DIR/manifest.txt")
if [ "$lines" -ne 3 ]; then echo "  FAIL  expected two recordings and one cut, got $lines"; fail=1; fi
# the upload and the card file hold the same bytes, the index moved to the front
for r in rec1 rec2; do
  a=$(stat -c %s "$DIR/${r}_card.mp4"); b=$(stat -c %s "$DIR/${r}_upload.mp4")
  if [ "$a" = "$b" ]; then echo "  ok    $r: the upload is the card file's size ($a bytes), the index first"; else echo "  FAIL  $r: $a vs $b bytes"; fail=1; fi
done
if [ $fail = 0 ]; then echo "All real H.264 recording checks passed"; fi
exit $fail
