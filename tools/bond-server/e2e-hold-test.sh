#!/usr/bin/env bash
# End-to-end test of «Keep the broadcast through drops» (myobs-bond hold=1, hold.hpp), as on a rented server:
#   the field program (FFmpeg, SRT) -> MediaMTX «live» -> myobs-bond's decoder / pump / encoder -> «out» ->
#   a platform (an RTMP server: FFmpeg listening, recording).
# The field program runs 12 s, goes away for 12 s (every connection silent, the field computer restarting…),
# then comes back. The platform must get one unbroken stream the whole time: the live picture, then the frozen
# frame, after 3 s the slate (a red picture here), then the live picture again - no gap, the same connection.
# usage: e2e-hold-test.sh <myobs-bond> <mediamtx> <mediamtx.yml.in> <work dir>
set -u
BOND=$1 MTX=$2 TPL=$3 W=$4
mkdir -p "$W" && cd "$W" || exit 1
PASS=testpass-hold-123
FAILS=0
ok() { echo "[ OK ] $*"; }
fail() { echo "[FAIL] $*"; FAILS=$((FAILS + 1)); }
cleanup() { kill $(jobs -p) 2>/dev/null; sleep 1; kill -9 $(jobs -p) 2>/dev/null; }
trap cleanup EXIT

sed -e s/@API_PORT@/9997/ -e s/@RTSP_PORT@/8554/ -e s/@SRT_PORT@/8890/ -e "s/@PASSPHRASE@/$PASS/" "$TPL" > mediamtx.yml
"$MTX" mediamtx.yml > mediamtx.log 2>&1 &
# the slate: a plain red picture (easy to find in the recording)
ffmpeg -hide_banner -loglevel error -f lavfi -i color=c=0xE01010:s=1280x720 -frames:v 1 -y slate.png
cat > bond.conf <<EOF
bond_port=5000
srt_port=8890
api_port=9997
rtsp_port=8554
broadcast=1
hold=1
hold_size=1280x720
hold_fps=30/1
hold_kbps=2000
hold_preset=ultrafast
slate=1
log_every_s=5
platform=1	sink	Test RTMP	rtmp://127.0.0.1:19350/live/testkey
EOF
"$BOND" run --config "$W/bond.conf" --status "$W/status.json" --log "$W/journal.log" > bond.log 2>&1 &
sleep 2

field() { # $1: seconds; a moving test picture with a tone
	timeout $(($1 + 15)) ffmpeg -hide_banner -loglevel error -re -f lavfi -i testsrc2=size=1280x720:rate=30 -f lavfi -i sine=frequency=1000:sample_rate=48000 \
		-t "$1" -c:v libx264 -preset veryfast -tune zerolatency -g 60 -b:v 2500k -c:a aac -b:a 128k \
		-f mpegts "srt://127.0.0.1:8890?streamid=publish:live&passphrase=$PASS&latency=1000000&pkt_size=1316"
}

# the platform: an RTMP server recording 36 s of what it gets (it joins while the held stream already runs)
(timeout 70 ffmpeg -hide_banner -loglevel error -listen 1 -i rtmp://127.0.0.1:19350/live/testkey -t 36 -c copy -y sink.flv) > sink.log 2>&1 &

field 14 > field1.log 2>&1 # 0…14 s (the platform joins after a few seconds)
sleep 6
cp status.json status-held.json 2>/dev/null
echo "status while the stream is away:"; cat status-held.json
sleep 7 # 14 s away in all
field 14 > field2.log 2>&1 &
for i in $(seq 1 24); do # live again within 12 s (a key frame, the decoder's probe; a busy runner is slower)
	sleep 0.5
	grep -q '"hold":{"on":true,"running":true,"live":true' status.json && break
done
echo "  live again after the stream came back: ~$((i / 2)) s"
cp status.json status-back.json 2>/dev/null
echo "status after it came back:"; cat status-back.json
sleep $((18 - i / 2))

probe() { ffprobe -v error -select_streams v:0 -show_entries packet=dts_time -of csv=p=0 sink.flv 2>/dev/null | tr -d '\r' | sort -g; }
frames=$(probe | wc -l)
span=$(probe | awk 'NR==1{f=$1} {l=$1} END{printf "%.1f", l-f}')
gap=$(probe | awk 'NR>1{d=$1-p; if(d>m)m=d} {p=$1} END{printf "%d", m*1000}')
echo "  the platform got ${frames} frames over ${span} s, largest gap ${gap} ms"
[ "${frames:-0}" -ge 900 ] && ok "the platform got ${frames} frames (≥ 900 of ~1080 in 36 s)" || fail "the platform got ${frames:-0} frames"
[ "${gap:-9999}" -le 200 ] && ok "no gap on the platform across a 14 s drop (largest ${gap} ms)" || fail "a gap of ${gap} ms on the platform"
[ "$(grep -c 'rtmp' sink.log)" -eq 0 ] && ok "one RTMP connection the whole time (the platform never saw it break)" || fail "the platform's connection: $(cat sink.log)"
ffprobe -v error -select_streams a:0 -show_entries stream=codec_name -of csv=p=0 sink.flv 2>/dev/null | grep -q aac && ok "sound on the platform" || fail "no sound on the platform"

# the pictures, one a second: red = the slate, else the test picture (live) or its frozen frame
ffmpeg -hide_banner -loglevel error -i sink.flv -vf "fps=1,scale=1:1" -f rawvideo -pix_fmt rgb24 - 2>/dev/null | od -An -tu1 -w3 -v > colors.txt
seq=$(awk '{ if ($1 > 170 && $2 < 70 && $3 < 70) printf "R"; else printf "." }' colors.txt)
echo "  the platform second by second (R = slate): $seq"
reds=$(echo -n "$seq" | tr -cd 'R' | wc -c)
[ "$reds" -ge 5 ] && ok "the slate was shown while the stream stayed away ($reds s)" || fail "the slate was not shown ($reds s)"
echo "$seq" | grep -q 'R\.\+$' && ok "the live picture came back after the slate" || fail "the live picture did not come back"
echo "$seq" | grep -q '^\.\+R' && ok "the live picture before the drop" || fail "no live picture before the drop"

grep -q '"hold":{"on":true,"running":true,"live":false' status-held.json && ok "the status: held while away" || fail "the status while away: $(grep -o '"hold":{[^}]*}' status-held.json)"
grep -q '"hold":{"on":true,"running":true,"live":true' status-back.json && ok "the status: live again" || fail "the status after: $(grep -o '"hold":{[^}]*}' status-back.json)"
grep -q 'EVENT the stream dropped' journal.log && ok "the journal notes the drop" || fail "no drop in the journal"
grep -q 'EVENT the live picture is back' journal.log && ok "the journal notes the return" || fail "no return in the journal"
grep -q 'testkey' status-held.json journal.log && fail "the stream key is shown" || ok "the stream key is not shown"
echo "--- journal"; cat journal.log
echo "--- myobs-bond"; tail -20 bond.log
echo "--- mediamtx"; tail -20 mediamtx.log
echo "--- sink"; cat sink.log
if [ "$FAILS" -eq 0 ]; then echo "PASSED: 0 failure(s)"; exit 0; fi
echo "FAILED: $FAILS failure(s)"; exit 1
