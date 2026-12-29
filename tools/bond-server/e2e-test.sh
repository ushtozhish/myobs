#!/usr/bin/env bash
# End-to-end test of the MyOBS bonding server (CI, Linux), the whole chain as on a rented server:
#   FFmpeg (the field program, H.264 + AAC) -> SRTLA sender over 3 connections -> myobs-bond (bonding) ->
#   MediaMTX -> a platform (an RTMP server: FFmpeg listening) and the studio (SRT read with the passphrase).
# Checks: all 3 connections carry the stream, the platform gets it, a platform that cannot connect retries
# and reports why, the studio reads it, one connection going silent loses nothing, the platform is switched
# off and on through the settings file.
# SRT latency 1 s in the test (MyOBS uses 2 s for the field by default): room for a lost packet to be sent again
# over another connection when one goes silent.
# usage: e2e-test.sh <myobs-bond> <bond-sendtest> <mediamtx> <mediamtx.yml.in> <work dir>
set -u
BOND=$1 SEND=$2 MTX=$3 TPL=$4 W=$5
mkdir -p "$W" && cd "$W" || exit 1
PASS=testpass-e2e-123
FAILS=0
ok() { echo "[ OK ] $*"; }
fail() { echo "[FAIL] $*"; FAILS=$((FAILS + 1)); }
cleanup() { kill $(jobs -p) 2>/dev/null; sleep 1; kill -9 $(jobs -p) 2>/dev/null; }
trap cleanup EXIT

sed -e s/@API_PORT@/9997/ -e s/@RTSP_PORT@/8554/ -e s/@SRT_PORT@/8890/ -e "s/@PASSPHRASE@/$PASS/" "$TPL" > mediamtx.yml
"$MTX" mediamtx.yml > mediamtx.log 2>&1 &
cat > bond.conf <<EOF
bond_port=5000
srt_port=8890
api_port=9997
rtsp_port=8554
broadcast=1
log_every_s=5
platform=1	sink	Test RTMP	rtmp://127.0.0.1:19350/live/testkey
platform=1	dead	Closed port	rtmp://127.0.0.1:1/live/nokey
EOF
"$BOND" run --config "$W/bond.conf" --status "$W/status.json" --log "$W/bond.log" > bond.log 2>&1 &
sleep 2

# the platform: an RTMP server that records 12 s of what it gets (across the link drop at 9 s)
(timeout 40 ffmpeg -hide_banner -loglevel error -listen 1 -i rtmp://127.0.0.1:19350/live/testkey -t 12 -c copy -y sink.flv) > sink.log 2>&1 &

"$SEND" 127.0.0.1 5000 34 9 dead 20 > send.log 2>&1 &
for i in $(seq 1 50); do grep -q '^PORT ' send.log && break; sleep 0.1; done
PORT=$(awk '/^PORT /{print $2}' send.log)
[ -n "$PORT" ] && ok "sender up on local port $PORT" || fail "sender did not start: $(cat send.log)"

# the field program: 30 s of 720p30 with sound
timeout 45 ffmpeg -hide_banner -loglevel error -re -f lavfi -i testsrc2=size=1280x720:rate=30 -f lavfi -i sine=frequency=1000:sample_rate=48000 \
	-t 30 -c:v libx264 -preset veryfast -tune zerolatency -g 60 -b:v 2500k -c:a aac -b:a 128k \
	-f mpegts "srt://127.0.0.1:$PORT?streamid=publish:live&passphrase=$PASS&latency=1000000&pkt_size=1316" > field.log 2>&1 &

# the studio reads the stream (t≈8 s, 5 s)
(sleep 8; timeout 30 ffmpeg -hide_banner -loglevel error -i "srt://127.0.0.1:8890?streamid=read:live&passphrase=$PASS&latency=1000000" -t 5 -c copy -y studio.ts) > studio.log 2>&1 &
# a reader with a wrong passphrase must not get in
(sleep 9; timeout 8 ffmpeg -hide_banner -loglevel error -i "srt://127.0.0.1:8890?streamid=read:live&passphrase=wrong-pass-0000" -t 2 -c copy -y intruder.ts) > intruder.log 2>&1 &

sleep 10
cp status.json status-10s.json 2>/dev/null
echo "status at 10 s:"; cat status-10s.json
sleep 8
cp status.json status-22s.json 2>/dev/null
echo "status at 20 s:"; cat status-22s.json

# platform off through the settings file, then on again
sed -i 's/^platform=1\tsink/platform=0\tsink/' bond.conf
sleep 3
cp status.json status-off.json
sed -i 's/^platform=0\tsink/platform=1\tsink/' bond.conf
sleep 5
cp status.json status-on.json
sleep 5 # the field program ends

frames() { ffprobe -v error -count_packets -select_streams v:0 -show_entries stream=nb_read_packets -of csv=p=0 "$1" 2>/dev/null | tr -d '\r' | head -1 | tr -dc '0-9'; }
audio() { ffprobe -v error -select_streams a:0 -show_entries stream=codec_name -of csv=p=0 "$1" 2>/dev/null | tr -d '\r'; }

links=$(grep -o '"addr"' status-10s.json | wc -l)
[ "$links" -ge 3 ] && ok "all 3 connections reach the server ($links)" || fail "connections at the server: $links"
grep -q '"ready":true' status-10s.json && ok "the stream is on the server" || fail "the stream is not on the server"
grep -q '"id":"sink"[^}]*"state":"live"' status-10s.json && ok "the platform is live" || fail "the platform is not live"
grep -q '"id":"dead"[^}]*"state":"\(retrying\|connecting\)"' status-22s.json && ok "the closed platform retries" || fail "the closed platform does not retry"
grep -q '"id":"dead"[^}]*"error":"[^"]\+"' status-22s.json && ok "the closed platform reports why" || fail "no reason for the closed platform"
grep -q 'testkey' status-22s.json && fail "the stream key is shown in the status" || ok "the stream key is not shown in the status"
grep -q '"id":"sink"[^}]*"state":"off"' status-off.json && ok "platform switched off through the settings" || fail "platform not off"
grep -q '"id":"sink"[^}]*"state":"\(connecting\|live\|retrying\)"' status-on.json && ok "platform switched on again" || fail "platform not on again"

sf=$(frames sink.flv)
[ "${sf:-0}" -ge 300 ] && ok "the platform got ${sf} frames in 12 s (one connection died silently at 9 s)" || fail "the platform got ${sf:-0} frames (want >= 300 of 360)"
# where the largest gap is (seconds into the platform's recording)
ffprobe -v error -select_streams v:0 -show_entries packet=dts_time -of csv=p=0 sink.flv 2>/dev/null | tr -d '\r' | sort -g | awk 'NR==1{f=$1} NR>1 && p-f>=0.5{d=$1-p; if(d>m){m=d; at=p-f}} {p=$1} END{printf "  largest gap at %.2f s into the recording (the first 0.5 s, the platform joining, not counted)\n", at}'
gap=$(ffprobe -v error -select_streams v:0 -show_entries packet=dts_time -of csv=p=0 sink.flv 2>/dev/null | tr -d '\r' | sort -g | awk 'NR==1{f=$1} NR>1 && p-f>=0.5{d=$1-p; if(d>m)m=d} {p=$1} END{printf "%d", m*1000}')
span=$(ffprobe -v error -select_streams v:0 -show_entries packet=dts_time -of csv=p=0 sink.flv 2>/dev/null | tr -d '\r' | sort -g | awk 'NR==1{f=$1} {l=$1} END{printf "%.1f", l-f}')
echo "  platform recording: ${span} s of video, largest gap between frames ${gap} ms"
[ "${gap:-9999}" -le 150 ] && ok "no frame lost at the platform across the link drop (largest gap ${gap} ms)" || fail "a gap of ${gap} ms in the platform's video"
[ "$(audio sink.flv)" = "aac" ] && ok "the platform gets the sound (AAC)" || fail "no sound at the platform"
st=$(frames studio.ts)
[ "${st:-0}" -ge 80 ] && ok "the studio read ${st} frames in 5 s (≥ 80: a busy runner reads slower)" || fail "the studio read ${st:-0} frames"
it=$(frames intruder.ts)
[ "${it:-0}" -eq 0 ] && ok "a wrong passphrase gets nothing" || fail "a wrong passphrase read ${it} frames"
grep -q 'died silently' send.log && ok "link 2 died silently at 9 s" || fail "link 2 was not killed"
# the sender noticed by itself (by the 3rd once-a-second status line: the lines count whole seconds, a busy CI
# runner adds one; what matters on air - no frame lost - is checked above) and took it back when it worked again
st=$(awk '/died silently/{k=1; next} k && /^t=/{n++; if ($0 ~ /127\.0\.0\.2 [a-z]+ STALLED/ || $0 ~ /127\.0\.0\.2 down/) {print n; exit}}' send.log)
[ -n "$st" ] && [ "$st" -le 3 ] && ok "the sender noticed the silent connection by status line ${st}" || fail "the sender did not notice the silent connection within 3 s (${st:-never})"
last=$(grep '^t=' send.log | tail -1)
echo "$last" | grep -q '127\.0\.0\.2 up [0-9]' && ok "the connection is used again after it works again" || fail "the connection is not back: $last"

# the journal (a line every 5 s here, every minute on the server, and every event)
"$BOND" log --log "$W/bond.log" > journal.txt
states=$(grep -c ' STATE ' journal.txt)
[ "$states" -ge 5 ] && ok "the journal has its regular lines ($states)" || fail "the journal has $states regular lines"
grep -q 'EVENT platform «Test RTMP»: .* -> live' journal.txt && ok "the journal notes the platform going live" || fail "no «platform live» in the journal"
grep -q 'EVENT connection 127.0.0.2:[0-9]* went silent' journal.txt && ok "the journal notes the silent connection" || fail "no «connection went silent» in the journal"
grep -q 'memory MB: myobs-bond' journal.txt && ok "the journal notes the memory of the server's programs" || fail "no memory in the journal"
grep -q 'testkey' journal.txt && fail "the stream key is in the journal" || ok "the stream key is not in the journal"
echo "--- journal"; cat journal.txt
echo "--- sender"; tail -5 send.log
echo "--- myobs-bond"; tail -20 bond.log
echo "--- mediamtx"; tail -20 mediamtx.log
echo "--- sink"; cat sink.log
echo "--- studio"; cat studio.log
echo "--- field"; cat field.log
if [ "$FAILS" -eq 0 ]; then echo "PASSED: 0 failure(s)"; exit 0; fi
echo "FAILED: $FAILS failure(s)"; exit 1
