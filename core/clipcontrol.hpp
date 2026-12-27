// MyOBS «Клип» input control: play head, in/out points and play modes of a myobs_clip source.
//
// The seek bar, the clip commands (category «Клипы») and the tests use these helpers; the clip
// itself does the work (plugins/myobs-clip: procs get_clip_info, seek_frame, step, scrub and the
// settings in_frame, out_frame, play_mode, loop - saved with the project as the input's settings).
#pragma once

#include <obs.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace myobs::clip {

enum Mode { Forward = 0, PingPong = 1, Reverse = 2 };

struct Info {
	bool ok = false;      // a clip with its file open
	long long frame = 0;  // frame on screen (file order, from 0)
	long long count = 0;  // frames in the file
	double fps = 0.0;
	long long in = 0;     // in point (first frame played)
	long long out = -1;   // out point (last frame played), -1 = the end of the file
	int mode = Forward;
	bool loop = false;
	bool playing = false;
	bool ended = false;
	bool scrubbing = false;
	bool back = false; // the head goes backwards now (reverse, ping-pong on its way back)
	int gop = 0; // frames between key frames
	bool onAir = false;      // shown on air now (program, overlay or layer on air, a screen bus, an output)
	int offair = 0;          // the off-air rule: 0 pause, 1 from the start, 2 keep playing
	bool offAirPlay = false; // played off air by the operator (▶, media/play, a trigger) until it goes on air
	double shuttle = 0.0;    // J / L shuttle speed off air (0: none, < 0 backwards)

	long long Last() const { return count > 0 ? count - 1 : 0; }
	long long OutFrame() const { return out < 0 ? Last() : std::min(out, Last()); }
	long long InFrame() const { return std::min(in, Last()); }
	bool LongGop() const { return gop > 30; }
	bool WillEnd() const { return mode != PingPong && !loop; }
	// what is left to play to the end of the range in the direction it goes now (seconds): the
	// end (once), the next wrap (loop) or the next turn (ping-pong)
	double Remaining() const
	{
		if (fps <= 0.0)
			return 0.0;
		const long long left = back ? frame - InFrame() : OutFrame() - frame;
		return (double)std::max(0LL, left + 1) / fps;
	}
};

// «Аудиофайл» input (mp3 / wav / flac / aac / m4a / ogg): libobs' media source with the file, sound only;
// on air it plays from the start, off air it stops (unless played off air: Switcher::PlayOffAir).
constexpr const char *kAudioFileSourceId = "ffmpeg_source";
constexpr const char *kAudioFileFilter = "*.mp3 *.wav *.flac *.aac *.m4a *.ogg *.opus *.wma *.aiff *.aif";
inline obs_data_t *AudioFileSettings(const char *path) // new reference
{
	obs_data_t *s = obs_data_create();
	obs_data_set_bool(s, "is_local_file", true);
	obs_data_set_string(s, "local_file", path);
	obs_data_set_bool(s, "looping", false);
	obs_data_set_bool(s, "restart_on_activate", true);
	obs_data_set_bool(s, "close_when_inactive", false);
	obs_data_set_bool(s, "clear_on_media_end", true);
	obs_data_set_bool(s, "hw_decode", false);
	return s;
}

// A 16-bit stereo WAV (demo, tests): `seconds` of a sine of `hz` at `level` (0..1); hz 0 = a constant level.
inline bool WriteWav(const char *path, double seconds, double level, double hz, int rate = 48000)
{
	FILE *f = std::fopen(path, "wb");
	if (!f)
		return false;
	const uint32_t frames = (uint32_t)(seconds * rate), bytes = frames * 4;
	auto u32 = [f](uint32_t v) { std::fwrite(&v, 4, 1, f); };
	auto u16 = [f](uint16_t v) { std::fwrite(&v, 2, 1, f); };
	std::fwrite("RIFF", 1, 4, f);
	u32(36 + bytes);
	std::fwrite("WAVEfmt ", 1, 8, f);
	u32(16);
	u16(1);
	u16(2);
	u32((uint32_t)rate);
	u32((uint32_t)rate * 4);
	u16(4);
	u16(16);
	std::fwrite("data", 1, 4, f);
	u32(bytes);
	for (uint32_t i = 0; i < frames; i++) {
		const double v = hz > 0.0 ? level * std::sin(2.0 * 3.14159265358979 * hz * i / rate) : level;
		const int16_t x = (int16_t)std::lround(std::clamp(v, -1.0, 1.0) * 32767.0);
		std::fwrite(&x, 2, 1, f);
		std::fwrite(&x, 2, 1, f);
	}
	return std::fclose(f) == 0;
}

inline bool IsClip(obs_source_t *s)
{
	const char *id = s ? obs_source_get_unversioned_id(s) : nullptr;
	return id && std::strcmp(id, "myobs_clip") == 0;
}

/* the jump the clip would make going on air, made now (start frame decoded before the program shows it);
 * true if it jumped */
inline bool PrepareAir(obs_source_t *s, bool offAirOnly)
{
	if (!IsClip(s))
		return false;
	calldata_t cd = {};
	calldata_set_bool(&cd, "off_air_only", offAirOnly);
	bool jumped = false;
	if (proc_handler_call(obs_source_get_proc_handler(s), "prepare_air", &cd))
		jumped = calldata_bool(&cd, "jumped");
	calldata_free(&cd);
	return jumped;
}

/* the frame on screen (last handed to OBS), -1 none */
inline long long Shown(obs_source_t *s)
{
	if (!IsClip(s))
		return -1;
	calldata_t cd = {};
	long long f = -1;
	if (proc_handler_call(obs_source_get_proc_handler(s), "get_shown", &cd))
		f = calldata_int(&cd, "frame");
	calldata_free(&cd);
	return f;
}

/* the frame the clip's play head stands on is on screen */
inline bool FrameReady(obs_source_t *s)
{
	if (!IsClip(s))
		return true;
	calldata_t cd = {};
	bool ready = true;
	if (proc_handler_call(obs_source_get_proc_handler(s), "frame_ready", &cd))
		ready = calldata_bool(&cd, "ready");
	calldata_free(&cd);
	return ready;
}

inline Info Get(obs_source_t *s)
{
	Info i;
	if (!IsClip(s))
		return i;
	calldata_t cd = {};
	if (proc_handler_call(obs_source_get_proc_handler(s), "get_clip_info", &cd)) {
		i.frame = calldata_int(&cd, "frame");
		i.count = calldata_int(&cd, "count");
		i.fps = calldata_float(&cd, "fps");
		i.in = calldata_int(&cd, "in");
		i.out = calldata_int(&cd, "out");
		i.mode = (int)calldata_int(&cd, "mode");
		i.loop = calldata_bool(&cd, "loop");
		i.playing = calldata_bool(&cd, "playing");
		i.ended = calldata_bool(&cd, "ended");
		i.gop = (int)calldata_int(&cd, "gop");
		i.scrubbing = calldata_bool(&cd, "scrubbing");
		i.back = calldata_bool(&cd, "back");
		i.onAir = calldata_bool(&cd, "on_air");
		i.offair = (int)calldata_int(&cd, "offair");
		i.offAirPlay = calldata_bool(&cd, "offair_play");
		i.shuttle = calldata_float(&cd, "shuttle");
		i.ok = i.fps > 0.0;
	}
	calldata_free(&cd);
	return i;
}

inline void SeekFrame(obs_source_t *s, long long frame)
{
	if (!IsClip(s))
		return;
	calldata_t cd = {};
	calldata_set_int(&cd, "frame", frame);
	proc_handler_call(obs_source_get_proc_handler(s), "seek_frame", &cd);
	calldata_free(&cd);
}

inline void Step(obs_source_t *s, long long frames)
{
	if (!IsClip(s))
		return;
	calldata_t cd = {};
	calldata_set_int(&cd, "frames", frames);
	proc_handler_call(obs_source_get_proc_handler(s), "step", &cd);
	calldata_free(&cd);
}

// «Играть вне эфира» (Switcher::PlayOffAir): the clip plays while off air, whatever its off-air mode, until
// it goes on air (then its play mode rules, and after it its off-air rule again; asked while on air: nothing
// is left behind). Play: from where it is (an ended clip from the start); Restart: from the start; Stop: back
// to the start, paused off air (on air it plays as usual); Release: the clip ended - its off-air mode applies.
enum class OffAirOp { Play = 0, Restart = 1, Stop = 2, Release = 3 };
inline void OffAirPlay(obs_source_t *s, OffAirOp op)
{
	if (!IsClip(s))
		return;
	calldata_t cd = {};
	calldata_set_int(&cd, "op", (long long)op);
	proc_handler_call(obs_source_get_proc_handler(s), "offair_play", &cd);
	calldata_free(&cd);
}

// J / L shuttle off air: speed in times the normal rate (< 0 backwards, 0 stops); the clip ignores it on air
inline void Shuttle(obs_source_t *s, double speed)
{
	if (!IsClip(s))
		return;
	calldata_t cd = {};
	calldata_set_float(&cd, "speed", speed);
	proc_handler_call(obs_source_get_proc_handler(s), "shuttle", &cd);
	calldata_free(&cd);
}

inline void Scrub(obs_source_t *s, bool on)
{
	if (!IsClip(s))
		return;
	calldata_t cd = {};
	calldata_set_bool(&cd, "on", on);
	proc_handler_call(obs_source_get_proc_handler(s), "scrub", &cd);
	calldata_free(&cd);
}

// in / out points by frame (-1 clears); the out point is never before the in point
// the clip takes in / out / mode at once (proc), the settings keep them (project)
inline void ApplyRange(obs_source_t *s, long long in, long long out, int mode, bool loop)
{
	in = std::max(0LL, in);
	out = out < 0 ? -1 : std::max(out, in);
	calldata_t cd = {};
	calldata_set_int(&cd, "in", in);
	calldata_set_int(&cd, "out", out);
	calldata_set_int(&cd, "mode", std::clamp(mode, 0, 2));
	calldata_set_bool(&cd, "loop", loop);
	proc_handler_call(obs_source_get_proc_handler(s), "set_range", &cd);
	calldata_free(&cd);
	obs_data_t *d = obs_source_get_settings(s);
	obs_data_set_int(d, "in_frame", in);
	obs_data_set_int(d, "out_frame", out);
	obs_data_set_int(d, "play_mode", std::clamp(mode, 0, 2));
	obs_data_set_bool(d, "loop", loop);
	obs_source_update(s, d);
	obs_data_release(d);
}

inline void SetInOut(obs_source_t *s, long long in, long long out)
{
	if (!IsClip(s))
		return;
	const Info i = Get(s);
	ApplyRange(s, in, out, i.mode, i.loop);
}

inline void SetIn(obs_source_t *s, long long frame)
{
	const Info i = Get(s);
	long long out = i.out;
	if (frame >= 0 && out >= 0 && out < frame)
		out = -1; // an in point after the out point: the out point goes
	SetInOut(s, frame < 0 ? 0 : frame, out);
}

inline void SetOut(obs_source_t *s, long long frame)
{
	const Info i = Get(s);
	long long in = i.in;
	if (frame >= 0 && frame < in)
		in = 0; // an out point before the in point: the in point goes
	SetInOut(s, in, frame);
}

inline void SetMode(obs_source_t *s, int mode, bool loop)
{
	if (!IsClip(s))
		return;
	const Info i = Get(s);
	ApplyRange(s, i.in, i.out, mode, loop);
}

// once | loop | pingpong | reverse | reverseloop (also Russian words); false if unknown
inline bool ParseMode(std::string t, int &mode, bool &loop)
{
	for (char &c : t)
		c = (char)std::tolower((unsigned char)c);
	t.erase(std::remove_if(t.begin(), t.end(), [](char c) { return c == '-' || c == '_' || c == ' '; }), t.end());
	if (t == "once" || t == "forward" || t == "одинраз") {
		mode = Forward;
		loop = false;
	} else if (t == "loop" || t == "repeat" || t == "повтор") {
		mode = Forward;
		loop = true;
	} else if (t == "pingpong" || t == "пингпонг") {
		mode = PingPong;
		loop = true;
	} else if (t == "reverse" || t == "реверс") {
		mode = Reverse;
		loop = false;
	} else if (t == "reverseloop" || t == "реверсповтор") {
		mode = Reverse;
		loop = true;
	} else {
		return false;
	}
	return true;
}

inline const char *ModeName(int mode, bool loop)
{
	return mode == PingPong ? "pingpong" : mode == Reverse ? (loop ? "reverseloop" : "reverse") : (loop ? "loop" : "once");
}

// a time as the operator writes it -> frame: "12.5" (seconds), "1:02" (m:s), "0:01:02:12"
// (h:m:s:frames), "f250" (a frame number); false if it is not a time
inline bool ParseTime(const std::string &text, double fps, long long &frame)
{
	if (fps <= 0.0 || text.empty())
		return false;
	if (text[0] == 'f' || text[0] == 'F') {
		char *end = nullptr;
		const long long f = std::strtoll(text.c_str() + 1, &end, 10);
		if (!end || *end || end == text.c_str() + 1)
			return false;
		frame = std::max(0LL, f);
		return true;
	}
	double parts[4] = {};
	int n = 0;
	const char *p = text.c_str();
	while (*p && n < 4) {
		char *end = nullptr;
		const double v = std::strtod(p, &end);
		if (end == p)
			return false;
		parts[n++] = v;
		p = end;
		if (*p == ':')
			p++;
		else if (*p)
			return false;
	}
	if (*p || n == 0)
		return false;
	double sec = 0.0;
	if (n == 1)
		sec = parts[0];
	else if (n == 2)
		sec = parts[0] * 60 + parts[1];
	else if (n == 3)
		sec = parts[0] * 60 + parts[1] + parts[2] / fps; // m:s:frames
	else
		sec = parts[0] * 3600 + parts[1] * 60 + parts[2] + parts[3] / fps;
	frame = std::max(0LL, (long long)std::floor(sec * fps + 1e-6));
	return true;
}

// frame -> "hh:mm:ss:ff" (hours only when there are any)
inline std::string Timecode(long long frame, double fps)
{
	if (fps <= 0.0)
		return "--:--:--";
	const long long r = std::max(1LL, std::llround(fps));
	frame = std::max(0LL, frame);
	const long long totalSec = (long long)std::floor(frame / fps + 1e-9);
	const long long ff = frame - (long long)std::llround(totalSec * fps);
	const long long h = totalSec / 3600, m = totalSec / 60 % 60, s = totalSec % 60;
	char buf[48];
	if (h > 0)
		std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld:%02lld", h, m, s, std::clamp(ff, 0LL, r - 1));
	else
		std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld", m, s, std::clamp(ff, 0LL, r - 1));
	return buf;
}

} // namespace myobs::clip
