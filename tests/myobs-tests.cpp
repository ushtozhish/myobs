/* MyOBS automatic tests (run by CI on every change).
 *
 * The engine is checked end to end the same way the switch test checked OBS: a test source
 * stamps every frame with a code (16 black/white blocks = frame number), the program output
 * is read back through a raw video callback and every frame's code is verified.
 *
 * Tests:
 *   1. engine starts: libobs, D3D11 (on CI: the Microsoft software renderer), audio;
 *   2. pipeline: 2 seconds of output, every frame readable, codes strictly in order;
 *   3. plugins: all modules load, the «Клип» input (myobs_clip) is registered.
 *
 * Exit code 0 = all passed. The log goes to stdout (visible in the CI log).
 */

#include "srtla.hpp" /* first: winsock2 before any windows.h (bonding tests, srtla-tests.hpp) */
#include <obs.h>
#include <graphics/graphics.h>
#include <graphics/vec4.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}
#include <graphics/graphics.h>
#include <graphics/vec4.h>
#include <util/base.h>
#include <util/platform.h>

#include "slides.hpp"
#include "marker.hpp"
#include "plugins.hpp"
#include "crashreport.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <random>
#include <set>

#include "inputrecorder.hpp"
#include "recorder.hpp"
#include "rtmpsink.hpp"
#include "streamer.hpp"
#include "screenfeeds.hpp"
#include "multiview.hpp"
#include "switcher.hpp"
#include "blank.hpp"
#include "studio.hpp"
#include "colorsource.hpp"
#include "calls.hpp"
#include "callformat.hpp"
#include "stinger.hpp"
#include "clipcontrol.hpp"
#include "clipkeys.hpp"
#include "clipswap.hpp" /* MyOBS Encoder (encoder-tests.hpp): the source swap, the Encoder's engine */
#include "media.hpp"
#include "synth.hpp"
#include "transcode.hpp"
#include "colorgrade.hpp"
#include "keyer.hpp"
#include "aimatte.hpp"
#include "aisegment.hpp"
#include "face.hpp"
#include "audiofx.hpp"
#include "layers.hpp"
#include "interact.hpp"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <fstream>
#include "titles.hpp"
#include "titledoc.hpp"
#include "textraster.hpp"
#include "commands.hpp"
#include "projectdata.hpp"
#include "projectformat.hpp"
#include "../plugins/common/frameclock.hpp"
#include "triggers.hpp"
#include "osc.hpp"
#include "midi.hpp"
#include "ndiout.hpp"
#include "vcam.hpp"
#include "devices.hpp"
#include "../plugins/myobs-vcam/common/vcam-shm.hpp"
#include "../plugins/myobs-ndi/ndi-frame.hpp"
#include "../plugins/common/hwadapter.hpp"

#ifdef MYOBS_TEST_SRT
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif
#include <srt/srt.h>
#endif

namespace {

int g_failures = 0;

void Check(bool ok, const std::string &what)
{
	std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what.c_str());
	std::fflush(stdout);
	if (!ok)
		g_failures++;
}

void LogHandler(int level, const char *format, va_list args, void *)
{
	if (level > LOG_INFO)
		return;
	char buf[4096];
	std::vsnprintf(buf, sizeof(buf), format, args);
	std::printf("  obs: %s\n", buf);
	std::fflush(stdout); /* keep the log when a plugin crashes the process */
}

constexpr uint32_t kW = 640, kH = 360;

/* ---- test pattern source: async, one coded frame per tick ---- */

struct Pattern {
	obs_source_t *source;
	uint32_t id = 0; /* input number, bits 12-15 of the code */
	uint32_t counter = 0;
	float level = 0.0f; /* constant audio level (0 = no sound) */
	double audioDebt = 0.0;
	uint64_t audioFrames = 0;
	uint64_t audioStart = 0;
	std::vector<float> audio;
	std::vector<uint8_t> y, u, v;
};

void PatternAudio(Pattern *p, float seconds)
{
	if (p->level == 0.0f)
		return;
	if (!p->audioStart)
		p->audioStart = os_gettime_ns();
	p->audioDebt += seconds * 48000.0;
	const uint32_t n = (uint32_t)p->audioDebt;
	if (!n)
		return;
	p->audioDebt -= n;
	p->audio.assign(n, p->level);
	obs_source_audio a = {};
	a.speakers = SPEAKERS_STEREO;
	a.format = AUDIO_FORMAT_FLOAT_PLANAR;
	a.samples_per_sec = 48000;
	a.frames = n;
	a.data[0] = (const uint8_t *)p->audio.data();
	a.data[1] = (const uint8_t *)p->audio.data();
	a.timestamp = p->audioStart + p->audioFrames * 1000000000ULL / 48000;
	p->audioFrames += n;
	obs_source_output_audio(p->source, &a);
}

void PatternTick(void *data, float seconds)
{
	auto *p = static_cast<Pattern *>(data);
	PatternAudio(p, seconds);
	const int strip = kH / 9, bw = kW / 16;
	const uint32_t code = ((p->id & 0xF) << 12) | (p->counter & 0xFFF);
	for (int yy = 0; yy < strip; yy++)
		for (int x = 0; x < (int)kW; x++)
			p->y[(size_t)yy * kW + x] = ((code >> std::min(15, x / bw)) & 1) ? 235 : 16;

	obs_source_frame f = {};
	f.data[0] = p->y.data();
	f.data[1] = p->u.data();
	f.data[2] = p->v.data();
	f.linesize[0] = kW;
	f.linesize[1] = kW / 2;
	f.linesize[2] = kW / 2;
	f.width = kW;
	f.height = kH;
	f.format = VIDEO_FORMAT_I420;
	f.timestamp = os_gettime_ns();
	video_format_get_parameters_for_format(VIDEO_CS_709, VIDEO_RANGE_PARTIAL, VIDEO_FORMAT_I420, f.color_matrix,
					       f.color_range_min, f.color_range_max);
	obs_source_output_video(p->source, &f);
	p->counter++;
}

void RegisterPattern()
{
	obs_source_info info = {};
	info.id = "myobs_test_pattern";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO;
	info.get_name = [](void *) { return "Test pattern"; };
	info.create = [](obs_data_t *settings, obs_source_t *source) -> void * {
		auto *p = new Pattern{source};
		p->id = (uint32_t)obs_data_get_int(settings, "id");
		p->level = (float)obs_data_get_double(settings, "level");
		p->y.assign((size_t)kW * kH, 128);
		p->u.assign((size_t)kW * kH / 4, 128);
		p->v.assign((size_t)kW * kH / 4, 128);
		obs_source_set_async_unbuffered(source, true);
		return p;
	};
	info.destroy = [](void *data) { delete static_cast<Pattern *>(data); };
	info.video_tick = PatternTick;
	obs_register_source(&info);
}

/* ---- program output reader ---- */

std::mutex g_mutex;
std::vector<int> g_codes;
std::atomic<int> g_unreadable{0};

void OnFrame(void *, video_data *frame)
{
	const int y = kH / 18;
	int code = 0;
	bool clean = true;
	for (int b = 0; b < 16; b++) {
		const int x = (2 * b + 1) * (int)kW / 32;
		const uint8_t v = frame->data[0][(size_t)y * frame->linesize[0] + x];
		if (v > 126)
			code |= 1 << b;
		if (v > 60 && v < 190)
			clean = false;
	}
	if (!clean) {
		g_unreadable++;
		return;
	}
	std::lock_guard<std::mutex> lock(g_mutex);
	g_codes.push_back(code);
}

bool StartEngine()
{
	/* plugins keep their files here (the browser input needs an absolute profile folder) */
	char *exe = os_get_executable_path_ptr("");
	const std::string config = std::string(exe ? exe : "") + "test-plugin-config";
	bfree(exe);
	os_mkdirs(config.c_str());
	if (!obs_startup("en-US", config.c_str(), nullptr))
		return false;
	obs_video_info ovi = {};
	ovi.graphics_module = "libobs-d3d11";
	ovi.fps_num = 30;
	ovi.fps_den = 1;
	ovi.base_width = ovi.output_width = kW;
	ovi.base_height = ovi.output_height = kH;
	ovi.output_format = VIDEO_FORMAT_NV12;
	ovi.adapter = 0;
	ovi.gpu_conversion = true;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_PARTIAL;
	ovi.scale_type = OBS_SCALE_BICUBIC;
	const int video = obs_reset_video(&ovi);
	Check(video == OBS_VIDEO_SUCCESS, "video starts (obs_reset_video = " + std::to_string(video) + ")");
	if (video != OBS_VIDEO_SUCCESS)
		return false;
	obs_audio_info ai = {};
	ai.samples_per_sec = 48000;
	ai.speakers = SPEAKERS_STEREO;
	Check(obs_reset_audio(&ai), "audio starts");
	return true;
}

void TestPipeline()
{
	RegisterPattern();
	obs_source_t *src = obs_source_create("myobs_test_pattern", "pattern", nullptr, nullptr);
	Check(src != nullptr, "test pattern source created");
	if (!src)
		return;
	obs_set_output_source(0, src);

	video_scale_info conv = {};
	conv.format = VIDEO_FORMAT_I420;
	conv.width = kW;
	conv.height = kH;
	conv.range = VIDEO_RANGE_PARTIAL;
	conv.colorspace = VIDEO_CS_709;
	obs_add_raw_video_callback(&conv, OnFrame, nullptr);
	std::this_thread::sleep_for(std::chrono::seconds(3));
	obs_remove_raw_video_callback(OnFrame, nullptr);
	obs_set_output_source(0, nullptr);
	obs_source_release(src);

	std::vector<int> codes;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		codes = g_codes;
	}
	/* The first frames can precede the first pattern frame: skip until codes start. */
	size_t first = 0;
	while (first < codes.size() && codes[first] == 0)
		first++;
	int backwards = 0, repeats = 0, gaps = 0;
	for (size_t i = first + 1; i < codes.size(); i++) {
		const int d = codes[i] - codes[i - 1];
		if (d < 0)
			backwards++;
		else if (d == 0)
			repeats++;
		else if (d > 1)
			gaps++;
	}
	std::printf("  frames read %zu, unreadable %d, repeats %d, gaps %d, backwards %d\n", codes.size(),
		    g_unreadable.load(), repeats, gaps, backwards);
	Check(codes.size() - first >= 60, "program output delivers frames (" + std::to_string(codes.size()) + ")");
	Check(g_unreadable.load() == 0, "every output frame is clean (no blended or broken frames)");
	Check(backwards == 0, "frames never go back in time");
	/* On a CI machine without a GPU single repeats/gaps can come from timing; report them, fail only on many. */
	Check(repeats + gaps <= (int)(codes.size() / 20), "frame order steady (repeats+gaps within 5%)");
}

/* ---- switcher: CUT / Fade on the program output, checked frame by frame ---- */

struct Recorded {
	std::mutex m;
	std::vector<int> onAir; /* program input after each executed on-air change (CUT or fade end), in order */
	int executed = 0;
};

obs_source_t *MakeInput(int id)
{
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "id", id);
	obs_source_t *src = obs_source_create_private("myobs_test_pattern", ("input " + std::to_string(id)).c_str(), s);
	obs_data_release(s);
	return src;
}

/* Reads the program output while `drive` clicks, then checks: every clean frame shows an input that was
 * on air, inputs appear in exactly the order they went on air (no return of the old picture = no
 * "microplan"), no empty frames, and blended frames only while fades run. */
/* morph (Merge): its frames mix elements of both pictures - a frame whose input id is none of the
 * three (ids 1, 2, 4: any mix of two gives another id) counts as a blended frame */
void RunSwitchScenario(const char *title, bool fades, const std::function<void(myobs::Switcher &, std::mt19937 &)> &drive,
		       int expectedRequests, bool morph = false)
{
	const int ids[3] = {1, 2, morph ? 4 : 3};
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_codes.clear();
	}
	g_unreadable = 0;
	const uint32_t laggedBefore = obs_get_lagged_frames();

	obs_source_t *in[3] = {MakeInput(ids[0]), MakeInput(ids[1]), MakeInput(ids[2])};
	auto sw = std::make_unique<myobs::Switcher>();
	Recorded rec;
	sw->SetEventCallback([&rec, &ids](const myobs::Switcher::Event &e) {
		std::lock_guard<std::mutex> lock(rec.m);
		using K = myobs::Switcher::Event::Kind;
		if (e.kind == K::Cut || e.kind == K::FadeStart)
			rec.executed++;
		if (e.kind == K::Cut || e.kind == K::FadeEnd)
			rec.onAir.push_back(e.program >= 0 && e.program < 3 ? ids[e.program] : 0);
	});
	for (int i = 0; i < 3; i++)
		sw->AddInput(in[i], "Input " + std::to_string(i + 1));
	std::this_thread::sleep_for(std::chrono::milliseconds(500));

	video_scale_info conv = {};
	conv.format = VIDEO_FORMAT_I420;
	conv.width = kW;
	conv.height = kH;
	conv.range = VIDEO_RANGE_PARTIAL;
	conv.colorspace = VIDEO_CS_709;
	obs_add_raw_video_callback(&conv, OnFrame, nullptr);
	std::mt19937 rng(12345);
	drive(*sw, rng);
	/* let the queue drain and the last change reach the output */
	for (int i = 0; i < 300 && (sw->PendingRequests() || sw->Transitioning()); i++)
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	std::this_thread::sleep_for(std::chrono::milliseconds(400));
	obs_remove_raw_video_callback(OnFrame, nullptr);
	sw.reset();
	for (obs_source_t *s : in)
		obs_source_release(s);

	std::vector<int> codes;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		codes = g_codes;
	}
	std::vector<int> expected;
	int executed;
	{
		std::lock_guard<std::mutex> lock(rec.m);
		for (int id : rec.onAir)
			if (expected.empty() || expected.back() != id)
				expected.push_back(id);
		executed = rec.executed;
	}
	/* deduplicated input sequence seen on the output */
	std::vector<int> seen;
	int empty = 0, mixedIds = 0;
	for (int c : codes) {
		const int id = c >> 12;
		if (id != ids[0] && id != ids[1] && id != ids[2]) {
			if (morph)
				mixedIds++;
			else
				empty++;
			continue;
		}
		if (seen.empty() || seen.back() != id)
			seen.push_back(id);
	}
	/* seen must follow expected in order; segments may be missing only if the engine dropped frames */
	size_t j = 0;
	int foreign = 0, missing = 0;
	for (int id : seen) {
		size_t k = j;
		while (k < expected.size() && expected[k] != id)
			k++;
		if (k == expected.size()) {
			foreign++; /* an input appears that is not next on air: old picture came back */
			continue;
		}
		missing += (int)(k - j);
		j = k + 1;
	}
	const uint32_t lagged = obs_get_lagged_frames() - laggedBefore;
	std::printf("  [%s] frames %zu, on-air changes %zu, seen %zu, foreign %d, missing %d, empty %d, blended %d, "
		    "lagged %u, requests executed %d/%d\n",
		    title, codes.size(), expected.size(), seen.size(), foreign, missing, empty, g_unreadable.load() + mixedIds,
		    lagged, executed, expectedRequests);
	const std::string t = std::string(title) + ": ";
	Check(codes.size() >= 30, t + "output delivers frames");
	Check(foreign == 0, t + "no old or foreign picture after a switch (no microplan)");
	Check(empty == 0, t + "no empty frames");
	Check(fades || g_unreadable.load() == 0, t + "CUT gives clean frames (no blends)");
	Check(missing <= (int)lagged, t + "every switch reaches the output (missing only on dropped frames)");
	if (expectedRequests >= 0)
		Check(executed == expectedRequests, t + "every click executed exactly once (none lost)");
	else /* clicks during transitions: the last one wins, the ones it replaced never run */
		Check(executed >= 1 && executed <= -expectedRequests,
		      t + "clicks during a transition: the last one wins (executed " + std::to_string(executed) + " of " +
			      std::to_string(-expectedRequests) + " clicks)");
}

/* ---- sound on air: «в эфир», AFV, no sound leaking from the picture chain ---- */

std::mutex g_audioMutex;
std::vector<std::pair<uint64_t, double>> g_audioBlocks; /* (time, mean of channel 0) */

void OnAudio(void *, size_t, audio_data *data)
{
	if (!data || !data->data[0] || !data->frames)
		return;
	const float *f = (const float *)data->data[0];
	double sum = 0;
	for (uint32_t i = 0; i < data->frames; i++)
		sum += f[i];
	std::lock_guard<std::mutex> lock(g_audioMutex);
	g_audioBlocks.push_back({os_gettime_ns(), sum / data->frames});
}

/* waits for the sound to settle, then the mean level of the last 0.4 s */
double SettledLevel()
{
	std::this_thread::sleep_for(std::chrono::milliseconds(1500));
	const uint64_t from = os_gettime_ns() - 400000000ULL;
	std::lock_guard<std::mutex> lock(g_audioMutex);
	double sum = 0;
	int n = 0;
	for (auto &[t, v] : g_audioBlocks)
		if (t >= from) {
			sum += v;
			n++;
		}
	return n ? sum / n : -1.0;
}

/* like SettledLevel, but the median of the blocks: a few quiet blocks (a looping clip's restart, a block
 * the limiter is still catching) do not pull the level down */
double SettledLevelMedian()
{
	std::this_thread::sleep_for(std::chrono::milliseconds(1500));
	const uint64_t from = os_gettime_ns() - 400000000ULL;
	std::vector<double> v;
	{
		std::lock_guard<std::mutex> lock(g_audioMutex);
		for (auto &[t, x] : g_audioBlocks)
			if (t >= from)
				v.push_back(x);
	}
	if (v.empty())
		return -1.0;
	std::nth_element(v.begin(), v.begin() + (long)(v.size() / 2), v.end());
	return v[v.size() / 2];
}

obs_source_t *MakeSoundInput(int id, double level)
{
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "id", id);
	obs_data_set_double(s, "level", level);
	obs_source_t *src = obs_source_create_private("myobs_test_pattern", ("sound " + std::to_string(id)).c_str(), s);
	obs_data_release(s);
	return src;
}

void TestAudio()
{
	obs_source_t *in[3] = {MakeSoundInput(1, 0.1), MakeSoundInput(2, 0.2), MakeSoundInput(3, 0.4)};
	obs_add_raw_audio_callback(0, nullptr, OnAudio, nullptr);
	{
		myobs::Switcher sw;
		for (int i = 0; i < 3; i++)
			sw.AddInput(in[i], "Sound " + std::to_string(i + 1));
		auto expect = [](double want, const std::string &what) {
			const double got = SettledLevel();
			std::printf("  sound level %.3f (expected %.3f)\n", got, want);
			Check(std::fabs(got - want) < 0.02, what);
		};
		/* defaults: every input «в эфир» with AFV: only the program input sounds */
		expect(0.1, "sound: AFV - only the input on air sounds (input 1), no sound from the picture chain");
		sw.SetPreview(1);
		sw.Cut();
		expect(0.2, "sound: after CUT the sound follows the picture (input 2)");
		sw.SetAudioAfv(2, false);
		expect(0.6, "sound: input 3 without AFV sounds while off air (2 + 3)");
		sw.SetAudioOnAir(1, false);
		expect(0.4, "sound: «в эфир» off silences the program input (only 3)");
		sw.SetAudioOnAir(1, true);
		sw.SetPreview(0);
		sw.Fade(300);
		expect(0.5, "sound: after FADE the AFV sound moved with the picture (1 + 3)");
		Check(sw.HasAudio(0) && sw.AudioOnAir(0) && sw.AudioAfv(0) && !sw.AudioAfv(2), "sound: input sound state reads back");
	}
	{
		const double got = SettledLevel();
		std::printf("  sound level after the switcher is gone %.3f\n", got);
		Check(std::fabs(got) < 0.02, "sound: nothing sounds after the switcher is gone");
	}
	obs_remove_raw_audio_callback(0, OnAudio, nullptr);
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* ---- routing: buses (Мастер-стрим, A, B) and an audio device, all summed in the same tick ---- */

struct LevelMeter {
	std::mutex m;
	std::vector<std::pair<uint64_t, double>> blocks;
	void Add(const float *f, size_t n)
	{
		double sum = 0;
		for (size_t i = 0; i < n; i++)
			sum += f[i];
		std::lock_guard<std::mutex> lock(m);
		blocks.push_back({os_gettime_ns(), n ? sum / n : 0.0});
	}
	double Recent()
	{
		const uint64_t from = os_gettime_ns() - 400000000ULL;
		std::lock_guard<std::mutex> lock(m);
		double sum = 0;
		int n = 0;
		for (auto &[t, v] : blocks)
			if (t >= from) {
				sum += v;
				n++;
			}
		return n ? sum / n : -1.0;
	}
};

LevelMeter g_mix[3];
void OnMix(void *param, size_t, audio_data *data)
{
	if (data && data->data[0])
		static_cast<LevelMeter *>(param)->Add((const float *)data->data[0], data->frames);
}

/* stands in for an audio device: records what the router sends to it */
class MemorySink : public myobs::AudioSink {
public:
	LevelMeter meter, right;
	std::atomic<uint64_t> frames{0};
	void Push(const float *l, const float *r, size_t n) override
	{
		meter.Add(l, n);
		right.Add(r, n);
		frames += n;
	}
};

void TestRouting()
{
	obs_source_t *in[3] = {MakeSoundInput(1, 0.1), MakeSoundInput(2, 0.2), MakeSoundInput(3, 0.4)};
	for (int m = 0; m < 3; m++)
		obs_add_raw_audio_callback((size_t)m, nullptr, OnMix, &g_mix[m]);
	auto dev = std::make_shared<MemorySink>();
	{
		myobs::Switcher sw;
		for (int i = 0; i < 3; i++) {
			sw.AddInput(in[i], "Route " + std::to_string(i + 1));
			sw.SetAudioAfv(i, false); /* sound independent of the picture */
		}
		Check(sw.AudioRoutes(0) == 0x1, "routing: a new input goes to Мастер-стрим only (A and B by hand)");
		/* 1 -> Мастер-стрим, 2 -> A, 3 -> B */
		for (int i = 0; i < 3; i++)
			for (int b = 0; b < 3; b++)
				sw.SetAudioRoute(i, b, b == i);
		/* device: inputs 1 and 2 directly, bus B on top */
		sw.Audio().AddSink("dev", dev);
		sw.Audio().SetInputToSink(sw.InputSource(0), "dev", true);
		sw.Audio().SetInputToSink(sw.InputSource(1), "dev", true);
		sw.Audio().SetBusToSink(2, "dev", true);
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		auto expect = [](double got, double want, const char *what) {
			std::printf("  %-48s %.3f (expected %.3f)\n", what, got, want);
			Check(std::fabs(got - want) < 0.02, std::string("routing: ") + what);
		};
		expect(g_mix[0].Recent(), 0.1, "Мастер-стрим carries input 1 only");
		expect(g_mix[1].Recent(), 0.2, "bus A carries input 2 only");
		expect(g_mix[2].Recent(), 0.4, "bus B carries input 3 only");
		expect(dev->meter.Recent(), 0.7, "device sums inputs 1 + 2 and bus B exactly");
		sw.SetAudioRoute(0, 1, true);
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		expect(g_mix[1].Recent(), 0.3, "a second route adds input 1 to bus A");
		sw.Audio().SetInputToSink(sw.InputSource(1), "dev", false);
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		expect(dev->meter.Recent(), 0.5, "taking input 2 off the device leaves 1 + B");
		/* the device timeline: one engine tick of 1024 frames at 48 kHz, nothing lost */
		const uint64_t f0 = dev->frames.load();
		std::this_thread::sleep_for(std::chrono::milliseconds(2000));
		const double rate = (dev->frames.load() - f0) / 2.0;
		std::printf("  device receives %.0f frames/s\n", rate);
		Check(rate > 46000 && rate < 50000, "routing: the device gets a continuous 48 kHz stream");
	}
	for (int m = 0; m < 3; m++)
		obs_remove_raw_audio_callback((size_t)m, OnMix, &g_mix[m]);
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* ---- mixer: bus master level and mute, bus meters, destinations, PFL to the monitoring device ---- */

void TestMixer()
{
	obs_source_t *in[3] = {MakeSoundInput(1, 0.1), MakeSoundInput(2, 0.2), MakeSoundInput(3, 0.4)};
	for (int m = 0; m < 3; m++)
		obs_add_raw_audio_callback((size_t)m, nullptr, OnMix, &g_mix[m]);
	auto dev = std::make_shared<MemorySink>();  /* PA: gets bus M */
	auto mon = std::make_shared<MemorySink>();  /* operator's headphones: bus M, PFL device */
	auto call = std::make_shared<MemorySink>(); /* a call: «все звонки» from bus A */
	{
		myobs::Switcher sw;
		for (int i = 0; i < 3; i++) {
			sw.AddInput(in[i], "Mix " + std::to_string(i + 1));
			sw.SetAudioAfv(i, false);
		}
		/* 1 and 3 -> M, 2 -> A */
		sw.SetAudioRoute(1, 0, false);
		sw.SetAudioRoute(1, 1, true);
		myobs::AudioBus &a = sw.Audio();
		a.AddSink("dev", dev);
		a.AddSink("mon", mon);
		a.AddSink(std::string(myobs::kCallSinkPrefix) + "guest", call);
		a.SetBusToSink(0, "dev", true);
		a.SetBusToSink(0, "mon", true);
		a.SetBusToAllCalls(1, true);
		a.SetPflSink("mon");
		auto settle = []() { std::this_thread::sleep_for(std::chrono::milliseconds(1500)); };
		auto expect = [](double got, double want, const char *what) {
			std::printf("  %-58s %.3f (expected %.3f)\n", what, got, want);
			Check(std::fabs(got - want) < 0.02, std::string("mixer: ") + what);
		};
		settle();
		expect(g_mix[0].Recent(), 0.5, "bus M: inputs 1 + 3");
		expect(call->meter.Recent(), 0.2, "«все звонки»: the call gets bus A");

		a.SetBusLevel(0, 0.5f);
		float l = 0, r = 0;
		std::this_thread::sleep_for(std::chrono::milliseconds(300)); /* past the ramp */
		a.TakeBusPeak(0, l, r);
		settle();
		expect(g_mix[0].Recent(), 0.25, "bus M level 0.5: stream mix halves");
		expect(dev->meter.Recent(), 0.25, "bus M level 0.5: the device send halves too");
		a.TakeBusPeak(0, l, r);
		std::printf("  bus M meter peak %.3f / %.3f\n", l, r);
		Check(std::fabs(l - 0.25f) < 0.02f && std::fabs(r - 0.25f) < 0.02f, "mixer: bus meter shows the level after the bus fader");
		Check(std::fabs(a.BusLevel(0) - 0.5f) < 1e-6f, "mixer: bus level reads back");

		a.SetBusMute(1, true);
		settle();
		expect(g_mix[1].Recent(), 0.0, "bus A muted: its mix is silent");
		expect(call->meter.Recent(), 0.0, "bus A muted: the call hears nothing");
		Check(a.BusMute(1), "mixer: bus mute reads back");
		a.SetBusMute(1, false);
		settle();
		expect(g_mix[1].Recent(), 0.2, "bus A unmuted: back to input 2");

		/* PFL: input 3 at fader 0.5, then muted - the headphones hear it whole, only it */
		a.SetSoloMode(myobs::AudioBus::SoloMode::Pfl);
		obs_source_set_volume(sw.InputSource(2), 0.5f);
		settle();
		expect(mon->meter.Recent(), 0.15, "no PFL: headphones get bus M ((0.1 + 0.2) x 0.5)");
		a.SetPfl(sw.InputSource(2), true);
		Check(a.AnyPfl() && a.Pfl(sw.InputSource(2)), "mixer: PFL state reads back");
		settle();
		expect(mon->meter.Recent(), 0.4, "PFL input 3: headphones hear it before its fader");
		expect(dev->meter.Recent(), 0.15, "PFL does not touch the other devices");
		expect(g_mix[0].Recent(), 0.15, "PFL does not touch the stream");
		obs_source_set_muted(sw.InputSource(2), true);
		settle();
		expect(mon->meter.Recent(), 0.4, "PFL of a muted input still heard (pre-fade)");
		expect(g_mix[0].Recent(), 0.05, "muted input left the stream");
		a.SetPfl(sw.InputSource(0), true);
		settle();
		expect(mon->meter.Recent(), 0.5, "two inputs on PFL: both, before their faders");
		a.SetPfl(sw.InputSource(0), false);
		a.SetPfl(sw.InputSource(2), false);
		obs_source_set_muted(sw.InputSource(2), false);
		settle();
		Check(!a.AnyPfl(), "mixer: PFL off everywhere");
		expect(mon->meter.Recent(), 0.15, "PFL off: headphones back to bus M");

		a.SetBusToOutput(0, false);
		settle();
		expect(g_mix[0].Recent(), 0.0, "bus M not to «стрим и запись»: stream mix silent");
		expect(dev->meter.Recent(), 0.15, "... the device still gets bus M");
	}
	for (int m = 0; m < 3; m++)
		obs_remove_raw_audio_callback((size_t)m, OnMix, &g_mix[m]);
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* ---- mix-minus of a call: «Мастер минус гость» - the guest's return is the program without him, also
 * when he comes into Мастер through a bus with «M»; the stream keeps him ---- */
void TestMixMinus()
{
	obs_source_t *host = MakeSoundInput(1, 0.1), *guest = MakeSoundInput(2, 0.2), *music = MakeSoundInput(3, 0.05);
	obs_add_raw_audio_callback(0, nullptr, OnMix, &g_mix[0]);
	auto ret = std::make_shared<MemorySink>();
	{
		myobs::Switcher sw;
		sw.AddInput(host, "host");
		sw.AddInput(guest, "guest");
		sw.AddInput(music, "music");
		for (int i = 0; i < 3; i++)
			sw.SetAudioAfv(i, false);
		myobs::AudioBus &a = sw.Audio();
		const std::string id = std::string(myobs::kCallSinkPrefix) + "mm";
		a.AddSink(id, ret);
		a.SetBusToSink(0, id, true);
		a.SetSinkMinus(id, {guest});
		auto settle = []() { std::this_thread::sleep_for(std::chrono::milliseconds(1500)); };
		auto expect = [](double got, double want, const char *what) {
			std::printf("  %-62s %.3f (expected %.3f)\n", what, got, want);
			Check(std::fabs(got - want) < 0.02, std::string("mix-minus: ") + what);
		};
		settle();
		/* the first level after the start: audio buffering under the CI load can still be growing - wait up to 8 s */
		for (int i = 0; i < 40 && (std::fabs(g_mix[0].Recent() - 0.35) >= 0.02 || std::fabs(ret->meter.Recent() - 0.15) >= 0.02); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
		expect(g_mix[0].Recent(), 0.35, "the stream (Мастер): host + guest + music");
		expect(ret->meter.Recent(), 0.15, "the guest's return: Мастер minus the guest");
		/* the guest only through bus A with «M» (A at half level) */
		sw.SetAudioRoute(1, 0, false);
		sw.SetAudioRoute(1, 1, true);
		a.SetBusToMaster(1, true);
		a.SetBusLevel(1, 0.5f);
		settle();
		expect(g_mix[0].Recent(), 0.25, "guest through bus A (level 0.5, «M»): stream 0.1 + 0.1 + 0.05");
		expect(ret->meter.Recent(), 0.15, "... his return still without him");
		/* music also in bus A: the return keeps the music that comes through A */
		sw.SetAudioRoute(2, 0, false);
		sw.SetAudioRoute(2, 1, true);
		settle();
		expect(ret->meter.Recent(), 0.125, "music through bus A too: the return has host + music x 0.5");
		a.SetSinkMinus(id, {});
		settle();
		expect(ret->meter.Recent(), 0.225, "mix-minus off: the return is the whole Мастер");
		Check(a.SinkMinus(id).empty(), "mix-minus: the list reads back");
	}
	obs_remove_raw_audio_callback(0, OnMix, &g_mix[0]);
	for (obs_source_t *s : {host, guest, music})
		obs_source_release(s);
}

/* ---- headphones (monitoring device) and solo, like a console: Master by default; while anything
 * is soloed only the soloed inputs (AFL after the fader / PFL before it) and buses; the stream never
 * changes. The device id is a real WASAPI endpoint id, as the settings store it. ---- */

void TestHeadphones()
{
	obs_source_t *in[3] = {MakeSoundInput(1, 0.1), MakeSoundInput(2, 0.2), MakeSoundInput(3, 0.4)};
	obs_add_raw_audio_callback(0, nullptr, OnMix, &g_mix[0]);
	const std::string hpId = "{0.0.0.00000000}.{5f0b7a52-3c1d-4a8e-9b61-2e7c9d4f0a13}";
	auto hp = std::make_shared<MemorySink>();
	{
		myobs::Switcher sw;
		for (int i = 0; i < 3; i++) {
			sw.AddInput(in[i], "HP " + std::to_string(i + 1));
			sw.SetAudioAutomix(i, false);
		}
		/* 1 and 3 -> M, 2 -> A only */
		sw.SetAudioRoute(1, 0, false);
		sw.SetAudioRoute(1, 1, true);
		myobs::AudioBus &a = sw.Audio();
		a.AddSink(hpId, hp); /* the device as the mixer opens it (EnsureDevice) */
		a.SetHeadphonesSink(hpId);
		auto settle = []() { std::this_thread::sleep_for(std::chrono::milliseconds(1500)); };
		auto expect = [](double got, double want, const char *what) {
			std::printf("  %-62s %.3f (expected %.3f)\n", what, got, want);
			Check(std::fabs(got - want) < 0.02, std::string("headphones: ") + what);
		};
		settle();
		Check(a.MonitorBus() == 0 && !a.AnySolo(), "headphones: Master by default, nothing soloed");
		Check(a.GetSoloMode() == myobs::AudioBus::SoloMode::Afl, "headphones: solo is AFL by default (PFL chosen in the headphones menu)");
		expect(hp->meter.Recent(), 0.5, "nothing soloed: the headphones hear Master (1 + 3)");
		obs_source_set_volume(sw.InputSource(1), 0.5f);
		a.SetSoloMode(myobs::AudioBus::SoloMode::Afl);
		a.SetSolo(sw.InputSource(1), true);
		settle();
		expect(hp->meter.Recent(), 0.1, "solo AFL input 2 (fader 0.5): only it, after the fader");
		expect(g_mix[0].Recent(), 0.5, "solo does not change the stream");
		a.SetSoloMode(myobs::AudioBus::SoloMode::Pfl);
		settle();
		expect(hp->meter.Recent(), 0.2, "solo PFL input 2: before its fader");
		a.SetSolo(sw.InputSource(2), true); /* add */
		obs_source_set_muted(sw.InputSource(2), true);
		settle();
		expect(hp->meter.Recent(), 0.6, "PFL 2 + 3 (3 with its sound off): both, before fader and «Звук»");
		a.SetSoloMode(myobs::AudioBus::SoloMode::Afl);
		settle();
		expect(hp->meter.Recent(), 0.1, "AFL 2 + 3: input 3 with «Звук» off is silent");
		obs_source_set_muted(sw.InputSource(2), false);
		a.ClearSolo();
		a.SetBusSolo(1, true);
		settle();
		expect(hp->meter.Recent(), 0.1, "bus A solo: only bus A (input 2 at 0.5)");
		a.SetBusLevel(1, 0.5f);
		settle();
		expect(hp->meter.Recent(), 0.05, "bus A solo is after the bus fader");
		a.SetBusSolo(1, false);
		a.SetBusLevel(1, 1.0f);
		a.SetBusToMaster(1, true);
		settle();
		/* the engine's audio buffering grows under the CI load (a 0.533 read once): wait up to 8 s for the level */
		for (int i = 0; i < 40 && (std::fabs(g_mix[0].Recent() - 0.6) >= 0.02 || std::fabs(hp->meter.Recent() - 0.6) >= 0.02); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
		expect(g_mix[0].Recent(), 0.6, "bus A «M»: bus A also in Master (stream)");
		expect(hp->meter.Recent(), 0.6, "... and in the headphones");
		a.SetBusToMaster(1, false);
		a.SetHeadphonesLevel(0.5f);
		settle();
		expect(hp->meter.Recent(), 0.25, "headphones volume 0.5: only the headphones");
		expect(g_mix[0].Recent(), 0.5, "... the stream as it was");
		a.SetHeadphonesLevel(1.0f);
		a.SetMonitorBus(1);
		settle();
		expect(hp->meter.Recent(), 0.1, "headphones source bus A");
		a.SetMonitorBus(-1);
		settle();
		expect(hp->meter.Recent(), 0.0, "headphones source «nothing»");
		a.SetMonitorBus(0);

		/* input strip: trim, send level, balance */
		a.SetTrim(sw.InputSource(0), 2.0f);
		settle();
		expect(g_mix[0].Recent(), 0.6, "trim +6 dB on input 1: 0.2 + 0.4");
		a.SetTrim(sw.InputSource(0), 1.0f);
		a.SetSendLevel(sw.InputSource(2), 0, 0.5f);
		settle();
		expect(g_mix[0].Recent(), 0.3, "send of input 3 to M at 0.5: 0.1 + 0.2");
		a.SetSendLevel(sw.InputSource(2), 0, 1.0f);
		a.SetBalance(sw.InputSource(2), 1.0f);
		settle();
		expect(g_mix[0].Recent(), 0.1, "input 3 balance full right: the left channel has input 1 only");
		Check(std::fabs(hp->right.Recent() - 0.5) < 0.02, "headphones: balance keeps the right channel");
		a.SetBalance(sw.InputSource(2), 0.0f);

		/* fader at −∞: the meter still shows the signal before the fader, nothing goes to the mix;
		 * PFL solo still hears it in the headphones */
		obs_source_set_volume(sw.InputSource(2), 0.0f);
		settle();
		float pre[2], post[2];
		a.TakeInputLevels(sw.InputSource(2), pre, post);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		a.TakeInputLevels(sw.InputSource(2), pre, post);
		std::printf("  fader −∞: meter before the fader %.3f / %.3f, to the mix %.3f / %.3f\n", pre[0], pre[1], post[0], post[1]);
		Check(std::fabs(pre[0] - 0.4f) < 0.02f && std::fabs(pre[1] - 0.4f) < 0.02f, "meter: with the fader at −∞ the pre-fader layer shows the signal");
		Check(post[0] == 0.0f && post[1] == 0.0f, "meter: with the fader at −∞ nothing goes to the mix (post layer −∞)");
		a.SetSoloMode(myobs::AudioBus::SoloMode::Pfl);
		a.SetSolo(sw.InputSource(2), true);
		settle();
		expect(hp->meter.Recent(), 0.4, "PFL solo with the fader at −∞: the headphones hear the input");
		expect(g_mix[0].Recent(), 0.1, "... and the stream does not");
		a.ClearSolo();
		obs_source_set_volume(sw.InputSource(0), 0.5f);
		settle();
		a.TakeInputLevels(sw.InputSource(0), pre, post);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		a.TakeInputLevels(sw.InputSource(0), pre, post);
		Check(std::fabs(pre[0] - 0.1f) < 0.01f && std::fabs(post[0] - 0.05f) < 0.01f, "meter: fader −6 dB — pre 0.1, to the mix 0.05");

		/* headphones mode PFL: solo of an input with «Звук» off, the fader at −∞, Automix on and off air: the
		 * headphones get exactly its pre-fader signal (the grey meter layer), after its gain; Master none */
		a.SetSoloMode(myobs::AudioBus::SoloMode::Pfl);
		obs_source_t *const s3 = sw.InputSource(2);
		obs_source_set_volume(s3, 0.0f);
		obs_source_set_muted(s3, true);
		sw.SetAudioAutomix(2, true);
		Check(sw.Program() != 2, "PFL: input 3 is off air");
		settle();
		expect(g_mix[0].Recent(), 0.05, "input 3 off, −∞, off air: Master has only input 1 (0.1 x 0.5)");
		a.SetSolo(s3, true);
		settle();
		a.TakeInputLevels(s3, pre, post);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		a.TakeInputLevels(s3, pre, post);
		expect(hp->meter.Recent(), 0.4, "PFL: «Звук» off, fader −∞, off air - the headphones hear it");
		Check(std::fabs(hp->meter.Recent() - pre[0]) < 0.02, "PFL: the headphones get the level of the grey (pre-fader) meter");
		Check(post[0] == 0.0f, "PFL: its post-fader meter stays at −∞");
		expect(g_mix[0].Recent(), 0.05, "PFL: Master gets nothing of it");
		a.SetTrim(s3, 0.5f);
		settle();
		expect(hp->meter.Recent(), 0.2, "PFL is after the input's gain (trim −6 dB)");
		a.SetTrim(s3, 1.0f);
		a.ClearSolo();
		obs_source_set_muted(s3, false);
		sw.SetAudioAutomix(2, false);
		obs_source_set_volume(s3, 1.0f);
	}
	obs_remove_raw_audio_callback(0, OnMix, &g_mix[0]);
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* ---- automix: the sound follows the picture with fades over the transition time, never a cut ---- */

std::mutex g_capMutex;
std::vector<float> g_capture;
std::atomic<bool> g_capturing{false};
void OnCapture(void *, size_t, audio_data *data)
{
	if (!g_capturing || !data || !data->data[0])
		return;
	const float *f = (const float *)data->data[0];
	std::lock_guard<std::mutex> lock(g_capMutex);
	g_capture.insert(g_capture.end(), f, f + data->frames);
}

/* switch, capture 1.6 s of Master: largest sample step and how many samples lie between the levels */
void Transition(const char *what, const std::function<void()> &go, double from, double to, double minMs, double maxMs)
{
	{
		std::lock_guard<std::mutex> lock(g_capMutex);
		g_capture.clear();
	}
	g_capturing = true;
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	go();
	std::this_thread::sleep_for(std::chrono::milliseconds(1600));
	g_capturing = false;
	std::lock_guard<std::mutex> lock(g_capMutex);
	float maxStep = 0.0f;
	size_t between = 0;
	const double lo = std::min(from, to) + 0.02, hi = std::max(from, to) - 0.02;
	for (size_t i = 0; i < g_capture.size(); i++) {
		if (i)
			maxStep = std::max(maxStep, std::fabs(g_capture[i] - g_capture[i - 1]));
		if (g_capture[i] > lo && g_capture[i] < hi)
			between++;
	}
	const double ms = between / 48.0;
	/* the end level: the median of the last 10 ms (one sample can be the edge of a block the runner was late with) */
	float last = -1.0f;
	if (!g_capture.empty()) {
		std::vector<float> tail(g_capture.end() - (long)std::min<size_t>(480, g_capture.size()), g_capture.end());
		std::nth_element(tail.begin(), tail.begin() + (long)(tail.size() / 2), tail.end());
		last = tail[tail.size() / 2];
	}
	std::printf("  %-40s max step %.4f, ramp %.0f ms (expected %.0f..%.0f), end level %.3f\n", what, maxStep, ms, minMs, maxMs, last);
	Check(maxStep < 0.05f, std::string("automix: ") + what + ": no step > 0.05 (no click, no cut)");
	Check(ms >= minMs && ms <= maxMs, std::string("automix: ") + what + ": the sound moves over the transition time");
	Check(std::fabs(last - to) < 0.02, std::string("automix: ") + what + ": ends at the incoming input's level");
}

void TestAutomixFades()
{
	obs_source_t *in[2] = {MakeSoundInput(1, 0.05), MakeSoundInput(2, 0.8)};
	obs_add_raw_audio_callback(0, nullptr, OnCapture, nullptr);
	{
		myobs::Switcher sw;
		for (int i = 0; i < 2; i++)
			sw.AddInput(in[i], "AM " + std::to_string(i + 1)); /* automix on (default) */
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		Check(sw.CutRampMs() == 40, "automix: CUT ramp 40 ms by default");
		Transition("CUT 1 -> 2 (40 ms)", [&]() { sw.SetPreview(1); sw.Cut(); }, 0.05, 0.8, 25, 60);
		sw.SetCutRampMs(200);
		Transition("CUT 2 -> 1 (ramp set to 200 ms)", [&]() { sw.SetPreview(0); sw.Cut(); }, 0.8, 0.05, 160, 240);
		sw.SetCutRampMs(40);
		Transition("FADE 1 -> 2 over 500 ms", [&]() { sw.SetPreview(1); sw.Fade(500); }, 0.05, 0.8, 400, 600);
		Transition("MERGE 2 -> 1 over 800 ms", [&]() { sw.SetPreview(0); sw.Merge(800); }, 0.8, 0.05, 650, 950);
		sw.SetOverlayTransition(0, myobs::OverlayTransition::Cut, 0);
		Transition("overlay CUT: input 2 comes in", [&]() { sw.OverlayShow(0, 1); }, 0.05, 0.85, 25, 60);
		Transition("overlay CUT: input 2 goes away", [&]() { sw.OverlayHide(0); }, 0.85, 0.05, 25, 60);
	}
	obs_remove_raw_audio_callback(0, OnCapture, nullptr);
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* ---- triggers move the real fader: −40 dB on the fader, «как было» back to where it was ---- */

void TestTriggerFader()
{
	using A = myobs::TriggerAction;
	obs_source_t *in[2] = {MakeSoundInput(1, 0.1), MakeSoundInput(2, 0.2)};
	{
		myobs::Switcher sw;
		for (int i = 0; i < 2; i++)
			sw.AddInput(in[i], "TF" + std::to_string(i + 1));
		obs_source_t *studio = sw.InputSource(0);
		obs_source_set_volume(studio, 0.5f); /* the operator's fader: −6 dB */
		A down;
		down.target = studio;
		down.level = A::Level::Db;
		down.db = -40.0;
		down.rampSec = 0.5;
		A back;
		back.target = studio;
		back.level = A::Level::Restore;
		back.rampSec = 0.3;
		A route;
		route.kind = A::Kind::Route;
		route.target = studio;
		route.bus = 2;
		route.routeOn = true;
		sw.SetTriggers(1, {{myobs::TriggerEvent::OnAir, {down, route}}, {myobs::TriggerEvent::OffAir, {back}}});
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		sw.SetPreview(1);
		sw.Cut();
		/* the fader passes through the levels in between (the CI engine can be slow: poll) */
		bool between = false;
		for (int k = 0; k < 300 && !(between && !sw.Audio().VolumeRamping(studio)); k++) {
			const float m = obs_source_get_volume(studio);
			between = between || (m < 0.45f && m > 0.012f);
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		Check(between, "trigger fader: the fader moves through the levels in between (a ramp, not a jump)");
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		const float v = obs_source_get_volume(studio);
		std::printf("  fader after the trigger: %.5f (expected 0.01000 = -40 dB)\n", v);
		Check(std::fabs(v - 0.01f) < 1e-4f, "trigger fader: after a trigger to −40 dB the fader is at −40 dB");
		Check((sw.AudioRoutes(0) & 0x4u) != 0, "trigger «Маршрут звука»: the input went to bus B");
		sw.SetPreview(0);
		sw.Cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		Check(std::fabs(obs_source_get_volume(studio) - 0.5f) < 1e-4f, "trigger fader: «как было» puts the fader back to −6 dB");
		/* a hand on the fader stops the automation */
		sw.Audio().RampVolume(studio, 0.0f, 2000);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		obs_source_set_volume(studio, 0.8f);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		Check(!sw.Audio().VolumeRamping(studio) && std::fabs(obs_source_get_volume(studio) - 0.8f) < 1e-6f,
		      "trigger fader: moving the fader by hand stops the automation");
	}
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* ---- triggers: automatic sound when inputs go on / off air ---- */

double LevelNow(double windowSec = 0.25)
{
	const uint64_t from = os_gettime_ns() - (uint64_t)(windowSec * 1e9);
	std::lock_guard<std::mutex> lock(g_audioMutex);
	double sum = 0;
	int n = 0;
	for (auto &[t, v] : g_audioBlocks)
		if (t >= from) {
			sum += v;
			n++;
		}
	return n ? sum / n : -1.0;
}

void TestTriggers()
{
	using A = myobs::TriggerAction;
	obs_source_t *in[3] = {MakeSoundInput(1, 0.1), MakeSoundInput(2, 0.2), MakeSoundInput(3, 0.4)};
	obs_add_raw_audio_callback(0, nullptr, OnAudio, nullptr);
	{
		myobs::Switcher sw; /* 0 = studio, 1 = advert, 2 = video clip */
		for (int i = 0; i < 3; i++)
			sw.AddInput(in[i], "T" + std::to_string(i + 1));
		sw.SetAudioAfv(0, false); /* studio microphones always live (unless automation says otherwise) */
		obs_source_t *studio = sw.InputSource(0);

		/* advert: on air -> studio to silence over 1 s, advert as it is; after 2 s back to studio;
		 * off air -> studio back as it was over 0.5 s */
		myobs::Trigger advOn{myobs::TriggerEvent::OnAir, {}};
		A down;
		down.target = studio;
		down.level = A::Level::Off;
		down.rampSec = 1.0;
		advOn.actions.push_back(down);
		A back;
		back.kind = A::Kind::GoOnAir;
		back.target = studio;
		back.delaySec = 2.0;
		advOn.actions.push_back(back);
		myobs::Trigger advOff{myobs::TriggerEvent::OffAir, {}};
		A restore;
		restore.target = studio;
		restore.level = A::Level::Restore;
		restore.rampSec = 0.5;
		advOff.actions.push_back(restore);
		sw.SetTriggers(1, {advOn, advOff});

		/* clip: on air -> crossfade: studio out and the clip in from silence, both over 1 s */
		myobs::Trigger clipOn{myobs::TriggerEvent::OnAir, {}};
		clipOn.actions.push_back(down);
		A in1;
		in1.level = A::Level::Restore; /* target = the clip itself */
		in1.fromSilence = true;
		in1.rampSec = 1.0;
		clipOn.actions.push_back(in1);
		myobs::Trigger clipOff{myobs::TriggerEvent::OffAir, {}};
		clipOff.actions.push_back(restore);
		sw.SetTriggers(2, {clipOn, clipOff});

		auto expect = [](double got, double lo, double hi, const char *what) {
			std::printf("  %-58s %.3f (expected %.2f..%.2f)\n", what, got, lo, hi);
			Check(got >= lo && got <= hi, std::string("triggers: ") + what);
		};
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		expect(LevelNow(), 0.09, 0.11, "studio on air: studio only");

		sw.SetPreview(1);
		sw.Cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(1000)); /* audio path latency ~ tick buffering */
		const double mid = LevelNow(0.1);
		std::this_thread::sleep_for(std::chrono::milliseconds(900));
		expect(mid, 0.195, 0.3, "advert cut in: studio is fading out (between)");
		expect(LevelNow(0.15), 0.19, 0.21, "studio faded to silence, advert as it is");
		std::this_thread::sleep_for(std::chrono::milliseconds(2000));
		Check(sw.Program() == 0, "triggers: «через 2 с» the advert put the studio back on air");
		expect(LevelNow(), 0.09, 0.11, "advert off air: studio back as it was");

		sw.SetPreview(2);
		sw.Cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(1000));
		const double cross = LevelNow(0.1);
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		expect(cross, 0.12, 0.38, "clip cut in: crossfade under way (studio out, clip in)");
		expect(LevelNow(), 0.39, 0.41, "after the crossfade: clip only");
		sw.SetPreview(0);
		sw.Cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(1800));
		expect(LevelNow(), 0.09, 0.11, "back to studio: clip off (AFV), studio as it was");
	}
	obs_remove_raw_audio_callback(0, OnAudio, nullptr);
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* ---- «video ended» triggers: a clip that reports its end puts the next input on air and starts the
 * recording (the program's handler); fires once per end ---- */

std::atomic<int> g_mediaState{OBS_MEDIA_STATE_PLAYING};

void RegisterTestMedia()
{
	obs_source_info info = {};
	info.id = "myobs_test_media";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CONTROLLABLE_MEDIA;
	info.get_name = [](void *) { return "Test media"; };
	info.create = [](obs_data_t *, obs_source_t *) -> void * { return new int(0); };
	info.destroy = [](void *data) { delete static_cast<int *>(data); };
	info.get_width = [](void *) { return kW; };
	info.get_height = [](void *) { return kH; };
	info.video_render = [](void *, gs_effect_t *) {};
	info.media_get_state = [](void *) { return (obs_media_state)g_mediaState.load(); };
	obs_register_source(&info);
}

void TestVideoEnded()
{
	using A = myobs::TriggerAction;
	RegisterTestMedia();
	obs_source_t *cam = MakeInput(1);
	obs_source_t *clip = obs_source_create("myobs_test_media", "Clip", nullptr, nullptr);
	{
		myobs::Switcher sw;
		sw.AddInput(cam, "Camera");
		sw.AddInput(clip, "Clip");
		std::atomic<int> recordStarts{0}, recordInput{-1};
		sw.SetRecordHandler([&](A::RecordOp op, int index) {
			if (op == A::RecordOp::ProgramStart)
				recordStarts++;
			recordInput = index;
		});
		A back;
		back.kind = A::Kind::GoOnAir;
		back.target = cam;
		A rec;
		rec.kind = A::Kind::Record;
		rec.recordOp = A::RecordOp::ProgramStart;
		sw.SetTriggers(1, {{myobs::TriggerEvent::VideoEnded, {back, rec}}});
		g_mediaState = OBS_MEDIA_STATE_PLAYING;
		sw.SetPreview(1);
		sw.Cut();
		for (int i = 0; i < 100 && sw.Program() != 1; i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		Check(sw.Program() == 1, "video ended: the clip plays on air, nothing fires yet");
		g_mediaState = OBS_MEDIA_STATE_ENDED;
		for (int i = 0; i < 100 && sw.Program() != 0; i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		Check(sw.Program() == 0, "video ended: the trigger puts the camera back on air");
		Check(recordStarts == 1 && recordInput == 1, "video ended: the «Запись» action reaches the program's handler (its own input)");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		Check(recordStarts == 1, "video ended: fires once per end (not on every tick)");
		g_mediaState = OBS_MEDIA_STATE_PLAYING; /* played again (from the start) and ended again: fires again */
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		g_mediaState = OBS_MEDIA_STATE_ENDED;
		for (int i = 0; i < 100 && recordStarts < 2; i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		Check(recordStarts == 2, "video ended: a clip that ends again fires again");
		sw.SetRecordHandler(nullptr);
	}
	obs_source_release(clip);
	obs_source_release(cam);
}

/* ---- screen outputs: an input on a screen runs independently of the program ---- */

void TestScreens()
{
	obs_source_t *in[2] = {MakeInput(1), MakeInput(2)};
	{
		myobs::Switcher sw;
		sw.AddInput(in[0], "Studio");
		sw.AddInput(in[1], "Clip on screen");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		Check(obs_source_active(in[0]) && !obs_source_active(in[1]), "screens: only the program input is active at first");
		{
			myobs::ScreenFeeds screens;
			screens.Show("LED", myobs::ScreenFeeds::Kind::Input, sw.InputScene(1));
			screens.Show("Hall", myobs::ScreenFeeds::Kind::Input, sw.InputScene(1));
			Check(obs_source_active(in[1]), "screens: an input shown on a screen runs (active) while off air");
			Check(sw.Program() == 0, "screens: the program is not changed by a screen");
			screens.Show("LED", myobs::ScreenFeeds::Kind::Program);
			Check(obs_source_active(in[1]), "screens: still running while on the other screen");
			screens.Show("Hall", myobs::ScreenFeeds::Kind::Off);
			Check(!obs_source_active(in[1]), "screens: released when on no screen");
			screens.Show("Hall", myobs::ScreenFeeds::Kind::Input, sw.InputScene(0));
		}
		Check(obs_source_active(in[0]), "screens: the program input stays active after its screen is gone");
	}
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* ---- recording in the working codec: the file is decoded and checked frame by frame ---- */

struct FileReport {
	int videoFrames = 0, keyframes = 0, badKeyGap = 0, bFrames = 0, audioStreams = 0;
	int codesRead = 0, repeats = 0, gaps = 0, backwards = 0;
	double videoSec = 0, audioSec = 0;
	double audioLevel = 0; /* mean absolute sample of the first sound track */
	std::string error;
};

/* id: the input whose frame codes are expected (bits 12-15) */
FileReport InspectRecording(const std::string &path, int id = 1)
{
	FileReport r;
	AVFormatContext *fmt = nullptr;
	if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
		r.error = "cannot open";
		return r;
	}
	avformat_find_stream_info(fmt, nullptr);
	int vIdx = -1;
	std::vector<int> aIdx;
	for (unsigned i = 0; i < fmt->nb_streams; i++) {
		if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && vIdx < 0)
			vIdx = (int)i;
		if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
			aIdx.push_back((int)i);
	}
	r.audioStreams = (int)aIdx.size();
	if (vIdx < 0) {
		r.error = "no video";
		avformat_close_input(&fmt);
		return r;
	}
	const AVCodec *codec = avcodec_find_decoder(fmt->streams[vIdx]->codecpar->codec_id);
	AVCodecContext *dec = avcodec_alloc_context3(codec);
	avcodec_parameters_to_context(dec, fmt->streams[vIdx]->codecpar);
	avcodec_open2(dec, codec, nullptr);
	AVCodecContext *adec = nullptr;
	if (!aIdx.empty()) {
		const AVCodec *ac = avcodec_find_decoder(fmt->streams[aIdx[0]]->codecpar->codec_id);
		adec = ac ? avcodec_alloc_context3(ac) : nullptr;
		if (adec && (avcodec_parameters_to_context(adec, fmt->streams[aIdx[0]]->codecpar) < 0 ||
			     avcodec_open2(adec, ac, nullptr) < 0))
			avcodec_free_context(&adec);
	}
	double audioSum = 0.0;
	uint64_t audioSamples = 0;
	AVPacket *pkt = av_packet_alloc();
	AVFrame *frame = av_frame_alloc();
	int sinceKey = -1, lastCode = -1;
	int64_t vFirst = INT64_MIN, vLast = 0, aFirst = INT64_MIN, aLast = 0;
	auto take = [&](AVFrame *f) {
		r.videoFrames++;
		if (f->pict_type == AV_PICTURE_TYPE_B)
			r.bFrames++;
		const int y = (int)kH / 18;
		int code = 0;
		bool clean = true;
		for (int b = 0; b < 16; b++) {
			const int x = (2 * b + 1) * (int)kW / 32;
			const uint8_t v = f->data[0][(size_t)y * f->linesize[0] + x];
			if (v > 126)
				code |= 1 << b;
			if (v > 60 && v < 190)
				clean = false;
		}
		if (!clean || (code >> 12) != id)
			return;
		r.codesRead++;
		if (lastCode >= 0) {
			const int d = code - lastCode;
			if (d < 0)
				r.backwards++;
			else if (d == 0)
				r.repeats++;
			else if (d > 1)
				r.gaps++;
		}
		lastCode = code;
	};
	while (av_read_frame(fmt, pkt) >= 0) {
		if (pkt->stream_index == vIdx) {
			if (pkt->flags & AV_PKT_FLAG_KEY) {
				r.keyframes++;
				if (sinceKey >= 0 && sinceKey != 10)
					r.badKeyGap++;
				sinceKey = 1;
			} else if (sinceKey >= 0) {
				sinceKey++;
			}
			if (pkt->pts != AV_NOPTS_VALUE) {
				if (vFirst == INT64_MIN)
					vFirst = pkt->pts;
				vLast = std::max(vLast, pkt->pts + pkt->duration);
			}
			if (avcodec_send_packet(dec, pkt) >= 0)
				while (avcodec_receive_frame(dec, frame) >= 0)
					take(frame);
		} else if (!aIdx.empty() && pkt->stream_index == aIdx[0] && pkt->pts != AV_NOPTS_VALUE) {
			if (aFirst == INT64_MIN)
				aFirst = pkt->pts;
			aLast = std::max(aLast, pkt->pts + pkt->duration);
			if (adec && avcodec_send_packet(adec, pkt) >= 0)
				while (avcodec_receive_frame(adec, frame) >= 0) {
					if (frame->format == AV_SAMPLE_FMT_FLTP && frame->data[0])
						for (int i = 0; i < frame->nb_samples; i++)
							audioSum += std::fabs(((const float *)frame->data[0])[i]);
					audioSamples += (uint64_t)frame->nb_samples;
					av_frame_unref(frame);
				}
		}
		av_packet_unref(pkt);
	}
	avcodec_send_packet(dec, nullptr);
	while (avcodec_receive_frame(dec, frame) >= 0)
		take(frame);
	if (vFirst != INT64_MIN)
		r.videoSec = (vLast - vFirst) * av_q2d(fmt->streams[vIdx]->time_base);
	if (aFirst != INT64_MIN)
		r.audioSec = (aLast - aFirst) * av_q2d(fmt->streams[aIdx[0]]->time_base);
	r.audioLevel = audioSamples ? audioSum / (double)audioSamples : 0.0;
	av_frame_free(&frame);
	av_packet_free(&pkt);
	avcodec_free_context(&dec);
	if (adec)
		avcodec_free_context(&adec);
	avformat_close_input(&fmt);
	return r;
}

/* .mkv: FFmpeg's muxer; .mp4: OBS's hybrid MP4 (the default since 0.13) - the same checks of the file */
void TestRecording(const char *fileName = "record-test.mkv")
{
	const std::string kind = std::string(" [") + (std::strstr(fileName, ".mp4") ? "hybrid MP4" : "MKV") + "]";
	char *dir = os_get_executable_path_ptr("");
	const std::string path = std::string(dir ? dir : "") + fileName;
	bfree(dir);
	os_unlink(path.c_str());
	obs_source_t *in[2] = {MakeSoundInput(1, 0.1), MakeSoundInput(2, 0.2)};
	{
		myobs::Switcher sw;
		sw.AddInput(in[0], "Rec program");
		sw.AddInput(in[1], "Rec bus A");
		sw.SetAudioRoute(1, 0, false);
		sw.SetAudioRoute(1, 1, true);
		sw.SetAudioAfv(1, false);
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		myobs::Recorder rec;
		myobs::RecordSettings rs;
		rs.path = path;
		rs.audioTracks = 0x3; /* Мастер-стрим + A */
		const bool started = rec.Start(rs);
		std::printf("  recorder: %s, encoder %s %s\n", started ? "started" : "FAILED", rec.VideoEncoderId().c_str(),
			    rec.Error().c_str());
		Check(started, "recording: starts in the working codec" + kind);
		if (!started) {
			for (obs_source_t *s : in)
				obs_source_release(s);
			return;
		}
		std::this_thread::sleep_for(std::chrono::seconds(5));
		rec.Stop();
	}
	const FileReport r = InspectRecording(path);
	std::printf("  file: %d frames, %d key frames (bad gaps %d), B-frames %d, audio tracks %d, video %.2f s, "
		    "audio %.2f s, codes %d (repeats %d, gaps %d, backwards %d) %s\n",
		    r.videoFrames, r.keyframes, r.badKeyGap, r.bFrames, r.audioStreams, r.videoSec, r.audioSec,
		    r.codesRead, r.repeats, r.gaps, r.backwards, r.error.c_str());
	Check(r.error.empty() && r.videoFrames >= 120, "recording: the file has the program video (about 5 s)" + kind);
	Check(r.keyframes >= 10 && r.badKeyGap == 0, "recording: a key frame exactly every 10 frames" + kind);
	Check(r.bFrames == 0, "recording: no B-frames" + kind);
	Check(r.audioStreams == 2, "recording: two sound tracks (Мастер-стрим, A)" + kind);
	Check(std::fabs(r.audioSec - r.videoSec) < 0.15, "recording: sound and picture of equal length (in sync)" + kind);
	Check(r.codesRead >= r.videoFrames - 2 && r.backwards == 0, "recording: every frame is the program frame, in order" + kind);
	Check(r.repeats + r.gaps <= r.videoFrames / 20, "recording: no dropped or doubled frames (within 5% on CI)" + kind);
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* the recording in parts (Settings → Recording → «Split the recording»): a new file every so many MB, each a
 * playable file of its own, together the whole recording */
void TestRecordingSplit(const char *ext)
{
	const std::string kind = std::string(" [") + ext + "]";
	char *exe = os_get_executable_path_ptr("");
	const std::string dir = std::string(exe ? exe : "") + "split-test";
	bfree(exe);
	os_mkdirs(dir.c_str());
	std::vector<std::string> old;
	if (os_dir_t *d = os_opendir(dir.c_str())) {
		while (os_dirent *e = os_readdir(d))
			if (!e->directory)
				old.push_back(dir + "/" + e->d_name);
		os_closedir(d);
	}
	for (const std::string &f : old)
		os_unlink(f.c_str());
	const std::string path = dir + "/part." + ext;
	obs_source_t *in = MakeSoundInput(1, 0.1);
	{
		myobs::Switcher sw;
		sw.AddInput(in, "Split program");
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		myobs::Recorder rec;
		myobs::RecordSettings rs;
		rs.path = path;
		rs.splitMb = 6; /* 40 Mbit/s: a part every ~1.2 s */
		const bool started = rec.Start(rs);
		Check(started, "recording in parts: starts" + kind + " " + rec.Error());
		if (!started) {
			obs_source_release(in);
			return;
		}
		std::this_thread::sleep_for(std::chrono::seconds(6));
		rec.Stop();
	}
	obs_source_release(in);
	std::vector<std::string> parts;
	if (os_dir_t *d = os_opendir(dir.c_str())) {
		while (os_dirent *e = os_readdir(d))
			if (!e->directory)
				parts.push_back(dir + "/" + e->d_name);
		os_closedir(d);
	}
	int frames = 0, playable = 0;
	for (const std::string &f : parts) {
		const FileReport r = InspectRecording(f);
		std::printf("  part %s: %d frames, %d key frames, video %.2f s %s\n", f.c_str(), r.videoFrames, r.keyframes, r.videoSec, r.error.c_str());
		frames += r.videoFrames;
		playable += r.error.empty() && r.videoFrames > 0 && r.keyframes > 0 ? 1 : 0;
	}
	Check(parts.size() >= 3, "recording in parts: several files (" + std::to_string(parts.size()) + ")" + kind);
	Check(playable == (int)parts.size(), "recording in parts: each part plays on its own, from a key frame" + kind);
	Check(frames >= 140, "recording in parts: together the whole recording (" + std::to_string(frames) + " frames)" + kind);
}

/* ---- recording of one input on its own (● REC on a tile) ---- */

void TestInputRecording()
{
	char *dir = os_get_executable_path_ptr("");
	const std::string path = std::string(dir ? dir : "") + "input-record-test.mkv";
	bfree(dir);
	os_unlink(path.c_str());
	obs_source_t *in[2] = {MakeSoundInput(1, 0.1), MakeSoundInput(2, 0.2)};
	{
		myobs::Switcher sw;
		sw.AddInput(in[0], "On air");
		sw.AddInput(in[1], "Recorded off air"); /* AFV: silent in the program while off air */
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		myobs::InputRecorder rec(sw.Audio());
		myobs::RecordSettings rs;
		rs.path = path;
		const bool started = rec.Start(sw.InputScene(1), sw.InputSource(1), rs);
		std::printf("  input recorder: %s, encoder %s %s\n", started ? "started" : "FAILED",
			    rec.VideoEncoderId().c_str(), rec.Error().c_str());
		Check(started, "input recording: starts");
		if (started) {
			std::this_thread::sleep_for(std::chrono::seconds(4));
			Check(rec.Active(), "input recording: running");
			rec.Stop();
		}
		Check(sw.Program() == 0, "input recording: the program is not changed");
	}
	const FileReport r = InspectRecording(path, 2);
	std::printf("  input file: %d frames, %d key frames (bad gaps %d), audio tracks %d, video %.2f s, audio %.2f s, "
		    "sound level %.3f, codes %d (repeats %d, gaps %d, backwards %d) %s\n",
		    r.videoFrames, r.keyframes, r.badKeyGap, r.audioStreams, r.videoSec, r.audioSec, r.audioLevel, r.codesRead,
		    r.repeats, r.gaps, r.backwards, r.error.c_str());
	Check(r.error.empty() && r.videoFrames >= 90, "input recording: the file has the input's video (about 4 s)");
	Check(r.codesRead >= r.videoFrames - 2 && r.backwards == 0,
	      "input recording: every frame is the input's own picture (not the program), in order");
	Check(r.repeats + r.gaps <= r.videoFrames / 20, "input recording: no dropped or doubled frames (within 5% on CI)");
	Check(r.keyframes >= 8 && r.badKeyGap == 0, "input recording: a key frame every 10 frames");
	Check(r.audioStreams == 1, "input recording: one sound track (the input's own sound)");
	Check(std::fabs(r.audioSec - r.videoSec) < 0.25, "input recording: sound and picture of equal length");
	Check(r.audioLevel > 0.1 && r.audioLevel < 0.3,
	      "input recording: the input's sound is there while it is off air (level about 0.2)");
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* ---- overlays: 4 channels over the program, frame-exact like CUT ---- */

struct OverlayLog {
	std::mutex m;
	std::vector<std::pair<myobs::Switcher::Event::Kind, uint32_t>> events; /* kind, overlay pattern counter then */
};

/* reads the frame code (bits) of an RGBA picture's code strip; -1 if a block is not clean */
int CodeOf(const uint8_t *rgba, uint32_t linesize)
{
	const int y = kH / 18;
	int code = 0;
	for (int b = 0; b < 16; b++) {
		const int x = (2 * b + 1) * (int)kW / 32;
		const uint8_t v = rgba[(size_t)y * linesize + (size_t)x * 4];
		if (v > 60 && v < 190)
			return -1;
		if (v > 126)
			code |= 1 << b;
	}
	return code;
}

/* renders a source like a screen does and reads its code */
int RenderedCode(obs_source_t *source)
{
	int code = -2;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_stagesurf_t *stage = gs_stagesurface_create(kW, kH, GS_RGBA);
	if (tr && stage && gs_texrender_begin(tr, kW, kH)) {
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)kW, 0.0f, (float)kH, -100.0f, 100.0f);
		obs_source_video_render(source);
		gs_texrender_end(tr);
		gs_stage_texture(stage, gs_texrender_get_texture(tr));
		uint8_t *data = nullptr;
		uint32_t linesize = 0;
		if (gs_stagesurface_map(stage, &data, &linesize)) {
			code = CodeOf(data, linesize);
			gs_stagesurface_unmap(stage);
		}
	}
	if (stage)
		gs_stagesurface_destroy(stage);
	if (tr)
		gs_texrender_destroy(tr);
	obs_leave_graphics();
	return code;
}

void TestOverlays()
{
	using K = myobs::Switcher::Event::Kind;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_codes.clear();
	}
	g_unreadable = 0;
	obs_source_t *in[2] = {MakeInput(1), MakeInput(4)};
	auto *pattern = static_cast<Pattern *>(obs_obj_get_data(in[1]));
	OverlayLog log;
	{
		myobs::Switcher sw;
		sw.SetEventCallback([&](const myobs::Switcher::Event &e) {
			if (e.kind != K::OverlayIn && e.kind != K::OverlayOut && e.kind != K::OverlayGone)
				return;
			std::lock_guard<std::mutex> lock(log.m);
			log.events.push_back({e.kind, pattern ? pattern->counter : 0});
		});
		sw.AddInput(in[0], "Program");
		sw.AddInput(in[1], "Overlay");
		sw.SetOverlayTransition(0, myobs::OverlayTransition::Cut, 0);
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		Check(!obs_source_active(in[1]), "overlays: an input not shown is not active");

		video_scale_info conv = {};
		conv.format = VIDEO_FORMAT_I420;
		conv.width = kW;
		conv.height = kH;
		conv.range = VIDEO_RANGE_PARTIAL;
		conv.colorspace = VIDEO_CS_709;
		obs_add_raw_video_callback(&conv, OnFrame, nullptr);
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		/* 1. CUT in (by the tile button: toggle with the input), CUT out */
		sw.OverlayToggle(0, 1);
		std::this_thread::sleep_for(std::chrono::milliseconds(600));
		Check(sw.OverlayOnAir(0) && sw.OverlayInput(0) == 1, "overlays: channel 1 shows the input");
		Check(obs_source_active(in[1]), "overlays: the input shown in an overlay is active (clips play)");
		Check(sw.InOverlay(1) && !sw.RemoveInput(1), "overlays: an input shown in an overlay cannot be removed");
		const int clean = RenderedCode(sw.CleanProgram());
		std::printf("  clean program code %d (id %d)\n", clean, clean >> 12);
		Check(clean >= 0 && (clean >> 12) == 1, "overlays: «Program без наложений» shows the program without the overlay");
		sw.OverlayToggle(0, 1); /* the same button again: hide */
		std::this_thread::sleep_for(std::chrono::milliseconds(600));
		Check(!sw.OverlayOnAir(0) && sw.OverlayInput(0) == 1, "overlays: the same button hides it, the content stays");
		obs_remove_raw_video_callback(OnFrame, nullptr);
		std::vector<int> codes;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			codes = g_codes;
		}
		uint32_t inCounter = 0;
		{
			std::lock_guard<std::mutex> lock(log.m);
			for (auto &[k, c] : log.events)
				if (k == K::OverlayIn) {
					inCounter = c;
					break;
				}
		}
		std::vector<int> seen;
		int firstOverlay = -1;
		for (int c : codes) {
			const int id = c >> 12;
			if (id == 4 && firstOverlay < 0)
				firstOverlay = c & 0xFFF;
			if (seen.empty() || seen.back() != id)
				seen.push_back(id);
		}
		std::string seq;
		for (int id : seen)
			seq += std::to_string(id) + " ";
		std::printf("  overlay CUT: frames %zu, unreadable %d, sequence %s, asked at overlay frame %u, first shown %d\n",
			    codes.size(), g_unreadable.load(), seq.c_str(), inCounter, firstOverlay);
		Check(seen == std::vector<int>({1, 4, 1}), "overlays: CUT in and out - program, overlay, program (nothing else)");
		Check(g_unreadable.load() == 0, "overlays: CUT gives clean frames");
		/* the overlay's frame code at the tick it was asked: shown on that frame (its source delivers the
		 * frame it made in the previous tick) */
		Check(firstOverlay >= 0 && std::abs(firstOverlay - (int)inCounter) <= 1,
		      "overlays: shown on the frame tick it was asked (frame code within 1)");

		/* 2. FADE 300 ms (9 frames): blends only during the fade, then the overlay clean */
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_codes.clear();
		}
		g_unreadable = 0;
		sw.SetOverlayTransition(0, myobs::OverlayTransition::Fade, 300);
		obs_add_raw_video_callback(&conv, OnFrame, nullptr);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		sw.OverlayShow(0);
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		const int blendIn = g_unreadable.load();
		Check(sw.OverlayOnAir(0) && sw.OverlayDrawn(0), "overlays: FADE in done");
		sw.OverlayHide(0);
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		obs_remove_raw_video_callback(OnFrame, nullptr);
		const int blendOut = g_unreadable.load() - blendIn;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			codes = g_codes;
		}
		seen.clear();
		for (int c : codes)
			if (seen.empty() || seen.back() != (c >> 12))
				seen.push_back(c >> 12);
		seq.clear();
		for (int id : seen)
			seq += std::to_string(id) + " ";
		std::printf("  overlay FADE 300 ms: blended frames in %d, out %d, clean sequence %s\n", blendIn, blendOut,
			    seq.c_str());
		Check(blendIn >= 2 && blendIn <= 10 && blendOut >= 2 && blendOut <= 10,
		      "overlays: FADE blends only for its length (9 frames) in and out");
		Check(!seen.empty() && seen.front() == 1 && seen.back() == 1 &&
			      std::find(seen.begin(), seen.end(), 4) != seen.end(),
		      "overlays: FADE reaches the overlay and goes back to the program");
		Check(!sw.OverlayDrawn(0) && !obs_source_active(in[1]), "overlays: gone after the fade out, input released");

		/* 3. SLIDE and a program CUT under a shown overlay: the overlay stays on top */
		sw.SetOverlayTransition(2, myobs::OverlayTransition::Slide, 200);
		sw.OverlayShow(2, 1);
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		Check(sw.OverlayOnAir(2) && sw.OverlayDrawn(2), "overlays: SLIDE in channel 3");
		sw.OverlayHide(2);
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		Check(!sw.OverlayDrawn(2), "overlays: SLIDE out");
		int gone = 0;
		{
			std::lock_guard<std::mutex> lock(log.m);
			for (auto &[k, c] : log.events)
				gone += k == K::OverlayGone;
		}
		Check(gone >= 3, "overlays: every channel that went out reported it");
		/* the tile's buttons: one channel per input - 1 then 2 moves it, the same button again leaves it nowhere */
		sw.OverlayAssign(0, 1);
		std::this_thread::sleep_for(std::chrono::milliseconds(600));
		Check(sw.OverlayOnAir(0) && sw.OverlayInput(0) == 1, "overlay tile: button 1 puts the input in channel 1");
		sw.OverlayAssign(1, 1);
		std::this_thread::sleep_for(std::chrono::milliseconds(900));
		Check(sw.OverlayOnAir(1) && sw.OverlayInput(1) == 1 && !sw.OverlayOnAir(0) && sw.OverlayInput(0) == -1,
		      "overlay tile: button 2 moves it - channel 2 shows it, channel 1 empty (" + std::to_string(sw.OverlayInput(0)) + ")");
		sw.OverlayAssign(1, 1);
		std::this_thread::sleep_for(std::chrono::milliseconds(900));
		Check(!sw.OverlayOnAir(1) && sw.OverlayInput(1) == -1 && !sw.InOverlay(1),
		      "overlay tile: button 2 again takes it off and leaves no channel holding it");
		Check(sw.RemoveInput(1), "overlays: an input no longer shown can be removed");
		Check(sw.OverlayInput(0) == -1, "overlays: a removed input leaves its channel empty");
	}
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* overlay sound follows the overlay (AFV); triggers «Оверлей» */
void TestOverlaySound()
{
	using A = myobs::TriggerAction;
	obs_source_t *in[3] = {MakeSoundInput(1, 0.1), MakeSoundInput(2, 0.2), MakeSoundInput(3, 0.4)};
	obs_add_raw_audio_callback(0, nullptr, OnAudio, nullptr);
	{
		myobs::Switcher sw;
		for (int i = 0; i < 3; i++)
			sw.AddInput(in[i], "OV" + std::to_string(i + 1));
		auto expect = [](double got, double lo, double hi, const char *what) {
			std::printf("  %-58s %.3f (expected %.2f..%.2f)\n", what, got, lo, hi);
			Check(got >= lo && got <= hi, std::string("overlay sound: ") + what);
		};
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		expect(LevelNow(), 0.085, 0.115, "program only"); /* 0.1 ± float rounding of the mix (0.0899 once on CI) */
		sw.SetOverlayTransition(0, myobs::OverlayTransition::Fade, 500);
		sw.OverlayShow(0, 1);
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		expect(LevelNow(), 0.29, 0.31, "overlay shown: its sound comes in with it (AFV)");
		sw.OverlayHide(0);
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		expect(LevelNow(), 0.09, 0.11, "overlay hidden: its sound goes out with it");

		/* trigger: input 3 on air -> input 2 into overlay 2; off air -> overlay 2 hidden */
		A show;
		show.kind = A::Kind::Overlay;
		show.target = sw.InputSource(1);
		show.overlayChannel = 1;
		A hide = show;
		hide.overlayShow = false;
		sw.SetTriggers(2, {{myobs::TriggerEvent::OnAir, {show}}, {myobs::TriggerEvent::OffAir, {hide}}});
		sw.SetOverlayTransition(1, myobs::OverlayTransition::Cut, 0);
		sw.SetPreview(2);
		sw.Cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		Check(sw.OverlayOnAir(1) && sw.OverlayInput(1) == 1, "triggers: «Оверлей» shows the input in channel 2 on air");
		std::this_thread::sleep_for(std::chrono::milliseconds(1100));
		expect(LevelNow(), 0.59, 0.61, "input 3 on air with input 2 in the overlay");
		sw.SetPreview(0);
		sw.Cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		Check(!sw.OverlayOnAir(1), "triggers: off air the overlay is hidden");
	}
	obs_remove_raw_audio_callback(0, OnAudio, nullptr);
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* ---- chaos switching of real clips with sound (the «Клип» input, working codec files) ---- */

std::atomic<float> g_maxStep{0.0f};
std::atomic<float> g_lastSample{0.0f};
std::atomic<bool> g_stepArmed{false};
std::atomic<float> g_stepFrom{0}, g_stepTo{0};
std::atomic<uint64_t> g_stepAt{0};
std::atomic<int> g_stepIndex{0};
void OnAudioSteps(void *, size_t, audio_data *data)
{
	if (!data || !data->data[0])
		return;
	const float *f = (const float *)data->data[0];
	float last = g_lastSample.load(), maxStep = g_maxStep.load();
	for (uint32_t i = 0; i < data->frames; i++) {
		if (g_stepArmed && std::fabs(f[i] - last) > maxStep) {
			maxStep = std::fabs(f[i] - last);
			g_stepFrom = last;
			g_stepTo = f[i];
			g_stepAt = os_gettime_ns();
			g_stepIndex = (int)i;
		}
		last = f[i];
	}
	g_lastSample = last;
	g_maxStep = maxStep;
}

/* largest sample step inside the first audio track of a file, and where the sound starts */
void InspectClipAudio(const std::string &path, double &maxStep, int &firstLoud, int &stepAt, int &total)
{
	maxStep = 0;
	firstLoud = -1;
	stepAt = -1;
	total = 0;
	AVFormatContext *fmt = nullptr;
	if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0)
		return;
	avformat_find_stream_info(fmt, nullptr);
	int ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
	if (ai < 0) {
		avformat_close_input(&fmt);
		return;
	}
	const AVCodec *codec = avcodec_find_decoder(fmt->streams[ai]->codecpar->codec_id);
	AVCodecContext *dec = avcodec_alloc_context3(codec);
	avcodec_parameters_to_context(dec, fmt->streams[ai]->codecpar);
	avcodec_open2(dec, codec, nullptr);
	AVPacket *pkt = av_packet_alloc();
	AVFrame *fr = av_frame_alloc();
	float last = 0;
	auto take = [&]() {
		const float *d = (const float *)fr->data[0]; /* AAC decodes to float planar */
		for (int i = 0; i < fr->nb_samples; i++) {
			if (firstLoud < 0 && std::fabs(d[i]) > 0.05f)
				firstLoud = total;
			if (std::fabs(d[i] - last) > maxStep) {
				maxStep = std::fabs(d[i] - last);
				stepAt = total;
			}
			last = d[i];
			total++;
		}
	};
	while (av_read_frame(fmt, pkt) >= 0) {
		if (pkt->stream_index == ai && avcodec_send_packet(dec, pkt) >= 0)
			while (avcodec_receive_frame(dec, fr) >= 0)
				take();
		av_packet_unref(pkt);
	}
	av_frame_free(&fr);
	av_packet_free(&pkt);
	avcodec_free_context(&dec);
	avformat_close_input(&fmt);
}

/* records the test pattern of input `id` (sound level `level`) for `sec` seconds into `path` */
bool MakeClip(const std::string &path, int id, double level, int sec)
{
	os_unlink(path.c_str());
	obs_source_t *src = MakeSoundInput(id, level);
	bool ok = false;
	{
		myobs::Switcher sw;
		sw.AddInput(src, "clip source");
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		myobs::Recorder rec;
		myobs::RecordSettings rs;
		rs.path = path;
		ok = rec.Start(rs);
		std::this_thread::sleep_for(std::chrono::seconds(sec));
		rec.Stop();
	}
	obs_source_release(src);
	return ok && os_file_exists(path.c_str());
}

void TestClipChaos()
{
	if (!obs_source_get_display_name("myobs_clip")) {
		Check(false, "clip chaos: «Клип» input available");
		return;
	}
	char *dir = os_get_executable_path_ptr("");
	const std::string base = dir ? dir : "";
	bfree(dir);
	const double levels[3] = {0.1, 0.2, 0.3};
	std::string files[3];
	for (int i = 0; i < 3; i++) {
		files[i] = base + "chaos-clip-" + std::to_string(i + 1) + ".mkv";
		if (!MakeClip(files[i], i + 1, levels[i], 4)) {
			Check(false, "clip chaos: test clips recorded");
			return;
		}
	}
	Check(true, "clip chaos: three test clips recorded in the working codec");
	for (int i = 0; i < 3; i++) {
		double step;
		int first, at, total;
		InspectClipAudio(files[i], step, first, at, total);
		std::printf("  clip %d file sound: %d samples, sound starts at %d, largest step %.4f at sample %d\n", i + 1,
			    total, first, step, at);
	}

	obs_source_t *clips[3] = {};
	for (int i = 0; i < 3; i++) {
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "file", files[i].c_str());
		obs_data_set_bool(s, "loop", true);
		obs_data_set_int(s, "offair", 0); /* pause, continue from the same frame (vMix) */
		clips[i] = obs_source_create_private("myobs_clip", ("Chaos clip " + std::to_string(i + 1)).c_str(), s);
		obs_data_release(s);
	}
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_codes.clear();
	}
	g_unreadable = 0;
	g_maxStep = 0.0f;
	g_stepArmed = false;
	std::vector<int> onAir;
	std::mutex onAirMutex;
	struct Sw {
		uint64_t t;
		int kind, program;
	};
	std::vector<Sw> switches;
	{
		myobs::Switcher sw;
		sw.SetEventCallback([&](const myobs::Switcher::Event &e) {
			using K = myobs::Switcher::Event::Kind;
			{
				std::lock_guard<std::mutex> lock(onAirMutex);
				switches.push_back({os_gettime_ns(), (int)e.kind, e.program + 1});
			}
			if (e.kind == K::Cut || e.kind == K::FadeEnd) {
				std::lock_guard<std::mutex> lock(onAirMutex);
				onAir.push_back(e.program + 1);
			}
		});
		for (int i = 0; i < 3; i++)
			sw.AddInput(clips[i], "Clip " + std::to_string(i + 1));
		std::this_thread::sleep_for(std::chrono::milliseconds(1500)); /* clips open, buffers fill */

		video_scale_info conv = {};
		conv.format = VIDEO_FORMAT_I420;
		conv.width = kW;
		conv.height = kH;
		conv.range = VIDEO_RANGE_PARTIAL;
		conv.colorspace = VIDEO_CS_709;
		obs_add_raw_video_callback(&conv, OnFrame, nullptr);
		obs_add_raw_audio_callback(0, nullptr, OnAudioSteps, nullptr);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		g_stepArmed = true;
		myobs::AudioBus::SetDebugStep(0.05f);
		std::mt19937 rng(777);
		for (int i = 0; i < 60; i++) {
			sw.SetPreview((int)(rng() % 3));
			if (i % 5 == 4)
				sw.Fade(200);
			else
				sw.Cut();
			std::this_thread::sleep_for(std::chrono::milliseconds(30 + rng() % 220));
		}
		for (int i = 0; i < 200 && (sw.PendingRequests() || sw.Transitioning()); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		obs_remove_raw_video_callback(OnFrame, nullptr);
		obs_remove_raw_audio_callback(0, OnAudioSteps, nullptr);
		myobs::AudioBus::SetDebugStep(0.0f);
	}
	for (obs_source_t *c : clips)
		obs_source_release(c);

	std::vector<int> codes;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		codes = g_codes;
	}
	std::vector<int> expected;
	for (int id : onAir)
		if (expected.empty() || expected.back() != id)
			expected.push_back(id);
	std::vector<int> seen;
	int empty = 0, foreign = 0, backwards = 0;
	int lastFrame[4] = {-1, -1, -1, -1};
	/* the code of a clip's first frame: the pattern counter when the recording began (not 0) */
	int firstCode[4] = {0x1000, 0x1000, 0x1000, 0x1000};
	for (int c : codes) {
		const int id = c >> 12;
		if (id >= 1 && id <= 3)
			firstCode[id] = std::min(firstCode[id], c & 0xFFF);
	}
	int reported = 0;
	size_t j = 0;
	for (int c : codes) {
		const int id = c >> 12, fr = c & 0xFFF;
		if (id < 1 || id > 3) {
			empty++;
			continue;
		}
		if (seen.empty() || seen.back() != id) {
			seen.push_back(id);
			size_t k = j;
			while (k < expected.size() && expected[k] != id)
				k++;
			if (k == expected.size())
				foreign++;
			else
				j = k + 1;
		}
		/* within a clip the frame number only goes forward (a loop restarts near its first frame) */
		if (lastFrame[id] >= 0 && fr < lastFrame[id]) {
			const bool wrap = fr <= firstCode[id] + 15;
			if (!wrap)
				backwards++;
			if (reported++ < 12)
				std::printf("  clip %d frame %d -> %d (first frame %d): %s\n", id, lastFrame[id], fr, firstCode[id],
					    wrap ? "loop" : "BACK");
		}
		lastFrame[id] = fr;
	}
	std::printf("  [clip chaos] frames %zu, on-air changes %zu, seen %zu, foreign %d, empty %d, blended %d, "
		    "frame number back %d, largest sound step %.4f\n",
		    codes.size(), expected.size(), seen.size(), foreign, empty, g_unreadable.load(), backwards,
		    g_maxStep.load());
	Check(codes.size() > 100, "clip chaos: output delivers frames");
	Check(foreign == 0, "clip chaos: no old or foreign clip picture after a switch (no microplan)");
	Check(empty == 0, "clip chaos: no empty frames");
	Check(backwards == 0, "clip chaos: a clip continues from its own frame (never jumps back)");
	/* levels 0.1..0.3 with 10 ms ramps: an honest step is < 0.001; AAC adds a little */
	{
		/* where the largest step happened, relative to the switch events */
		const uint64_t at = g_stepAt.load();
		int64_t nearest = INT64_MAX;
		int kind = -1, prog = 0;
		for (const Sw &x : switches) {
			const int64_t d = (int64_t)at - (int64_t)x.t;
			if (d >= 0 && d < nearest) {
				nearest = d;
				kind = x.kind;
				prog = x.program;
			}
		}
		std::printf("  largest sound step %.4f -> %.4f (sample %d of its block), %.0f ms after event %d (program %d)\n",
			    g_stepFrom.load(), g_stepTo.load(), g_stepIndex.load(), nearest / 1e6, kind, prog);
	}
	char what[96];
	std::snprintf(what, sizeof(what), "clip chaos: no clicks in the sound (largest step %.4f, limit 0.05)",
		      g_maxStep.load());
	Check(g_maxStep.load() < 0.05f, what);
}

/* records like a camera or an editor exports: H.264 with B-frames and one key frame for the
 * whole clip (long GOP), into an MP4 */
bool MakeCameraClip(const std::string &path, int id, double level, int sec)
{
	os_unlink(path.c_str());
	obs_source_t *src = MakeSoundInput(id, level);
	bool ok = false;
	{
		myobs::Switcher sw;
		sw.AddInput(src, "camera clip source");
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		obs_data_t *vs = obs_data_create();
		obs_data_set_string(vs, "rate_control", "CRF");
		obs_data_set_int(vs, "crf", 23);
		obs_data_set_int(vs, "bf", 3);
		obs_data_set_string(vs, "preset", "veryfast");
		obs_data_set_string(vs, "profile", "high");
		obs_data_set_string(vs, "x264opts", "keyint=250 min-keyint=250 bframes=3 b-pyramid=normal scenecut=0");
		obs_encoder_t *venc = obs_video_encoder_create("obs_x264", "camera clip video", vs, nullptr);
		obs_data_release(vs);
		obs_data_t *as = obs_data_create();
		obs_data_set_int(as, "bitrate", 192);
		obs_encoder_t *aenc = obs_audio_encoder_create("ffmpeg_aac", "camera clip audio", as, 0, nullptr);
		obs_data_release(as);
		obs_data_t *os = obs_data_create();
		obs_data_set_string(os, "path", path.c_str());
		obs_output_t *out = obs_output_create("ffmpeg_muxer", "camera clip", os, nullptr);
		obs_data_release(os);
		if (venc && aenc && out) {
			obs_encoder_set_video(venc, obs_get_video());
			obs_encoder_set_audio(aenc, obs_get_audio());
			obs_output_set_video_encoder(out, venc);
			obs_output_set_audio_encoder(out, aenc, 0);
			ok = obs_output_start(out);
			if (ok) {
				std::this_thread::sleep_for(std::chrono::seconds(sec));
				obs_output_stop(out);
				for (int i = 0; i < 300 && obs_output_active(out); i++)
					std::this_thread::sleep_for(std::chrono::milliseconds(20));
			}
		}
		if (out)
			obs_output_release(out);
		if (venc)
			obs_encoder_release(venc);
		if (aenc)
			obs_encoder_release(aenc);
	}
	obs_source_release(src);
	return ok && os_file_exists(path.c_str());
}

/* what the file holds: frames by the container, frames really there, B-frame delay, key frames */
void DescribeVideo(const std::string &path)
{
	AVFormatContext *fmt = nullptr;
	if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0)
		return;
	avformat_find_stream_info(fmt, nullptr);
	const int vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
	if (vi >= 0) {
		AVStream *st = fmt->streams[vi];
		AVPacket *pkt = av_packet_alloc();
		long long packets = 0, keys = 0, reordered = 0;
		while (av_read_frame(fmt, pkt) >= 0) {
			if (pkt->stream_index == vi) {
				packets++;
				if (pkt->flags & AV_PKT_FLAG_KEY)
					keys++;
				if (pkt->pts != pkt->dts)
					reordered++;
			}
			av_packet_unref(pkt);
		}
		av_packet_free(&pkt);
		const AVRational r = av_guess_frame_rate(fmt, st, nullptr);
		std::printf("  %s: container frames %lld, packets %lld, key frames %lld, reordered %lld, delay %d, "
			    "%.3f fps, start %lld, duration %.3f s\n",
			    path.substr(path.find_last_of("/\\") + 1).c_str(), (long long)st->nb_frames, packets, keys,
			    reordered, st->codecpar->video_delay, av_q2d(r), (long long)st->start_time,
			    fmt->duration / (double)AV_TIME_BASE);
	}
	avformat_close_input(&fmt);
}

/* "shown N" from the clip's statistics: frames handed to the screen so far */
long long ClipShown(obs_source_t *clip)
{
	calldata_t cd = {};
	long long n = -1;
	if (proc_handler_call(obs_source_get_proc_handler(clip), "get_stats", &cd)) {
		const char *text = calldata_string(&cd, "text");
		const char *p = text ? std::strstr(text, ", shown ") : nullptr;
		if (p)
			n = std::atoll(p + std::strlen(", shown "));
	}
	calldata_free(&cd);
	return n;
}

/* Loop and replay of a clip as the operator uses it: MP4 files (the usual ones), on air.
 * loop on: the clip time wraps and the picture keeps moving; loop off: it ends; «Повтор»
 * switched on for an ended clip starts it again; rewound off air and put on air: it plays. */
/* Streaming: one encoder for the recording and the platforms; every platform reconnects on its own.
 * A local RTMP server (FFmpeg listen mode) is the platform that works, a closed port the one that
 * does not; the recording runs at the same time with the same encoder. */
void TestStreaming()
{
	char *dir = os_get_executable_path_ptr("");
	const std::string path = std::string(dir ? dir : "") + "stream-record-test.mkv";
	bfree(dir);
	os_unlink(path.c_str());
	obs_source_t *src = MakeSoundInput(1, 0.1);
	const bool sinkOk = myobs::RtmpSink::Available();
	std::printf("  local RTMP server (FFmpeg listen): %s\n", sinkOk ? "available" : "not in this FFmpeg build");
	myobs::RtmpSink sink;
	if (sinkOk)
		sink.Start(19350);
	{
		myobs::Switcher sw;
		sw.AddInput(src, "Stream program");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));

		myobs::RecordSettings rs;
		rs.path = path;
		rs.videoKbps = 4000;
		myobs::Recorder rec;
		const bool recStarted = rec.Start(rs);
		Check(recStarted, "streaming: the recording starts");

		myobs::Streamer st;
		st.SetRetryPolicy(300, 1.5, 1000);
		myobs::StreamSettings ss;
		ss.video.encoder = rs.videoEncoder;
		ss.video.preferNvenc = rs.preferNvenc;
		ss.video.rateControl = rs.rateControl;
		ss.video.kbps = rs.videoKbps;
		ss.video.quality = rs.quality;
		ss.video.preset = rs.preset;
		ss.video.keyintFrames = rs.keyframeEvery;
		st.SetSettings(ss);
		myobs::StreamTarget live{"local", "Local", "rtmp://127.0.0.1:19350/live", "test", 0};
		myobs::StreamTarget dead{"dead", "Dead", "rtmp://127.0.0.1:1/live", "nokey", 0};
		const bool liveOn = st.Start(live);
		const bool deadOn = st.Start(dead);
		Check(liveOn && deadOn, "streaming: two platforms switched on (" + st.Error() + ")");
		Check(recStarted && st.VideoEncoder("local") == rec.VideoEncoder() && st.VideoEncoder("dead") == rec.VideoEncoder(),
		      "streaming: one video encoder for the recording and both platforms (same settings)");

		/* other settings: an encoder of its own */
		{
			myobs::Streamer other;
			myobs::StreamSettings os2 = ss;
			os2.video.keyintFrames = 60;
			other.SetSettings(os2);
			other.Start({"own", "Own", "rtmp://127.0.0.1:1/own", "k", 0});
			Check(other.VideoEncoder("own") && other.VideoEncoder("own") != rec.VideoEncoder(),
			      "streaming: other settings (key frame 2 s) get an encoder of their own");
			other.StopAll();
		}

		int maxReconnects = 0;
		bool liveSeen = false;
		double kbps = 0;
		for (int i = 0; i < 80; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			for (const myobs::StreamStatus &s : st.Status()) {
				if (s.id == "dead")
					maxReconnects = std::max(maxReconnects, s.reconnects);
				if (s.id == "local" && s.state == myobs::StreamState::Live) {
					liveSeen = true;
					kbps = std::max(kbps, s.kbps);
				}
			}
		}
		for (const myobs::StreamStatus &s : st.Status())
			std::printf("  %s: %s, attempts %d, %.0f kbit/s, dropped %d/%d, congestion %.2f %s\n", s.name.c_str(),
				    myobs::StreamStateText(s.state), s.reconnects, s.kbps, s.dropped, s.total, s.congestion,
				    s.error.c_str());
		Check(maxReconnects >= 2, "streaming: the platform that cannot connect tries again and again (" +
						  std::to_string(maxReconnects) + " attempts)");
		Check(st.IsOn("dead"), "streaming: the failing platform stays switched on (keeps reconnecting)");
		if (sinkOk) {
			std::printf("  local server: %d connection(s), video %d (key %d), audio %d, %lld bytes\n",
				    sink.connections.load(), sink.videoPackets.load(), sink.keyframes.load(),
				    sink.audioPackets.load(), sink.bytes.load());
			Check(liveSeen && kbps > 100, "streaming: the working platform is live and its bitrate is measured (" +
							      std::to_string((int)kbps) + " kbit/s)");
			Check(sink.connections == 1, "streaming: the working platform never reconnected while the other failed");
			Check(sink.videoPackets >= 150 && sink.keyframes >= 10 && sink.audioPackets >= 100,
			      "streaming: the server gets the picture (about 8 s) and the sound");
			const int before = sink.videoPackets;
			st.Stop("dead");
			std::this_thread::sleep_for(std::chrono::milliseconds(1500));
			Check(!st.IsOn("dead") && st.IsOn("local") && sink.videoPackets > before + 20,
			      "streaming: one platform switched off, the other goes on");
		}
		st.StopAll();
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		Check(rec.Active(), "streaming: the recording goes on after the streams stop");
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		rec.Stop();
	}
	sink.Stop();
	const FileReport r = InspectRecording(path);
	std::printf("  file: %d frames, %d key frames (bad gaps %d), codes %d (repeats %d, gaps %d, backwards %d) %s\n",
		    r.videoFrames, r.keyframes, r.badKeyGap, r.codesRead, r.repeats, r.gaps, r.backwards, r.error.c_str());
	Check(r.error.empty() && r.videoFrames >= 200 && r.badKeyGap == 0 && r.backwards == 0 &&
		      r.repeats + r.gaps <= r.videoFrames / 20,
	      "streaming: the recording with the shared encoder is whole (key frame every 10, no gaps)");
	obs_source_release(src);
}

void TestClipLoop()
{
	if (!obs_source_get_display_name("myobs_clip"))
		return;
	char *dir = os_get_executable_path_ptr("");
	const std::string base = dir ? dir : "";
	bfree(dir);
	const std::string files[2] = {base + "loop-clip.mp4", base + "loop-clip-camera.mp4"};
	const char *kinds[2] = {"short GOP", "B-frames, long GOP"};
	if (!MakeClip(files[0], 4, 0.2, 2)) {
		Check(false, "clip loop: test clip (mp4) recorded");
		return;
	}
	const bool camera = MakeCameraClip(files[1], 6, 0.2, 2);
	Check(camera, "clip loop: camera-like test clip (mp4, B-frames, long GOP) recorded");
	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	const double fps = ovi.fps_den ? (double)ovi.fps_num / ovi.fps_den : 30.0;
	auto setLoop = [](obs_source_t *c, bool on) {
		obs_data_t *cur = obs_source_get_settings(c);
		obs_data_set_bool(cur, "loop", on);
		obs_source_update(c, cur);
		obs_data_release(cur);
	};
	auto wait = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
	for (int fi = 0; fi < (camera ? 2 : 1); fi++) {
		DescribeVideo(files[fi]);
		for (int mode = 0; mode < 3; mode++) {
			const std::string tag = std::string(kinds[fi]) + ", off-air mode " + std::to_string(mode);
			obs_data_t *s = obs_data_create();
			obs_data_set_string(s, "file", files[fi].c_str());
			obs_data_set_bool(s, "loop", true);
			obs_data_set_int(s, "offair", mode);
			obs_source_t *clip = obs_source_create_private("myobs_clip", "Loop clip", s);
			obs_data_release(s);
			obs_source_t *other = MakeSoundInput(5, 0.0);
			{
				myobs::Switcher sw;
				const int a = sw.AddInput(clip, "clip");
				const int b = sw.AddInput(other, "other");
				wait(800);
				sw.SetPreview(a);
				sw.Cut();
				const int64_t dur = obs_source_media_get_duration(clip);
				const long long shown0 = ClipShown(clip);
				int64_t last = -1, wraps = 0, maxT = 0;
				for (int i = 0; i < 100; i++) { /* 5 s */
					wait(50);
					const int64_t t = obs_source_media_get_time(clip);
					if (last >= 0 && t + 500 < last)
						wraps++;
					maxT = std::max(maxT, t);
					last = t;
				}
				const long long shown = ClipShown(clip) - shown0;
				std::printf("  clip loop (%s): duration %lld ms, wraps %lld, max time %lld, state %d, frames shown "
					    "%lld of ~%.0f\n",
					    tag.c_str(), (long long)dur, (long long)wraps, (long long)maxT,
					    (int)obs_source_media_get_state(clip), shown, fps * 5);
				Check(wraps >= 1 && maxT <= dur + 100, "clip loop (" + tag + "): «Повтор» starts the clip again");
				Check(shown >= (long long)(fps * 5 * 0.8),
				      "clip loop (" + tag + "): the picture keeps moving through the loop");

				/* loop off: plays to the end and stays there */
				setLoop(clip, false);
				wait(3000);
				const bool ended = obs_source_media_get_state(clip) == OBS_MEDIA_STATE_ENDED;
				Check(ended, "clip end (" + tag + "): without «Повтор» the clip ends");

				/* «Повтор» switched on for the ended clip on air: it plays again */
				setLoop(clip, true);
				wait(100);
				const int64_t l0 = obs_source_media_get_time(clip);
				const long long ls0 = ClipShown(clip);
				wait(800);
				const int64_t l1 = obs_source_media_get_time(clip);
				const long long ls1 = ClipShown(clip);
				std::printf("  clip loop on after the end (%s): time %lld -> %lld, frames shown %lld, state %d\n",
					    tag.c_str(), (long long)l0, (long long)l1, ls1 - ls0,
					    (int)obs_source_media_get_state(clip));
				Check(l1 > l0 + 400 && ls1 - ls0 >= (long long)(fps * 0.8 * 0.6),
				      "clip loop (" + tag + "): «Повтор» switched on for an ended clip plays it again");

				/* the user's case: ended, off air, rewound to the start, on air again: plays */
				setLoop(clip, false);
				wait(2600);
				const bool ended2 = obs_source_media_get_state(clip) == OBS_MEDIA_STATE_ENDED;
				sw.SetPreview(b);
				sw.Cut();
				wait(200);
				obs_source_media_set_time(clip, 0);
				wait(400);
				const int64_t tOff = obs_source_media_get_time(clip);
				sw.SetPreview(a);
				sw.Cut();
				wait(200);
				const int64_t t0 = obs_source_media_get_time(clip);
				const long long rs0 = ClipShown(clip);
				wait(700);
				const int64_t t1 = obs_source_media_get_time(clip);
				const long long rs1 = ClipShown(clip);
				std::printf("  clip replay (%s): ended %d, off air after rewind %lld, on air time %lld -> %lld, "
					    "frames shown %lld, state %d\n",
					    tag.c_str(), ended2 ? 1 : 0, (long long)tOff, (long long)t0, (long long)t1, rs1 - rs0,
					    (int)obs_source_media_get_state(clip));
				if (mode != 2)
					Check(tOff < 100, "clip replay (" + tag + "): rewound off air, the clip waits at the start");
				Check(ended2 && t1 > t0 + 400 && rs1 - rs0 >= (long long)(fps * 0.7 * 0.6),
				      "clip replay (" + tag + "): rewound to the start and put on air again, the clip plays");

				/* ended on air and rewound on air: plays on from the start */
				wait(2200);
				const bool ended3 = obs_source_media_get_state(clip) == OBS_MEDIA_STATE_ENDED;
				obs_source_media_set_time(clip, 0);
				wait(100);
				const int64_t r0 = obs_source_media_get_time(clip);
				wait(600);
				const int64_t r1 = obs_source_media_get_time(clip);
				std::printf("  clip rewind on air (%s): ended %d, time %lld -> %lld\n", tag.c_str(), ended3 ? 1 : 0,
					    (long long)r0, (long long)r1);
				Check(ended3 && r1 > r0 + 300,
				      "clip replay (" + tag + "): ended on air and rewound to the start, the clip plays");

				/* the user's case: the clip is also on a screen (still active there), ends on air, the program
				 * goes to another input and back: it plays again from the start, not stuck on its last frame */
				obs_source_inc_active(clip);
				wait(2600);
				const bool ended4 = obs_source_media_get_state(clip) == OBS_MEDIA_STATE_ENDED;
				sw.SetPreview(b);
				sw.Cut();
				wait(300);
				sw.SetPreview(a);
				sw.Cut();
				wait(200);
				const int64_t s0 = obs_source_media_get_time(clip);
				wait(600);
				const int64_t s1 = obs_source_media_get_time(clip);
				obs_source_dec_active(clip);
				std::printf("  clip back on air while on a screen (%s): ended %d, time %lld -> %lld\n", tag.c_str(),
					    ended4 ? 1 : 0, (long long)s0, (long long)s1);
				Check(ended4 && s0 < 700 && s1 > s0 + 300,
				      "clip replay (" + tag + "): ended while also on a screen, back to the program it plays from the start");

				/* «микроплан»: an ended clip taken to the program again (Preview and CUT at once, no time to
				 * prepare) must never show its old last frame on the program - the take waits until its start
				 * frame is on screen. And put in Preview, it stands on its start frame already. */
				{
					wait(2600); /* plays to its end on air */
					const bool ended5 = obs_source_media_get_state(clip) == OBS_MEDIA_STATE_ENDED;
					const long long lastFrame = myobs::clip::Shown(clip);
					sw.SetPreview(b);
					sw.Cut();
					wait(400);
					sw.SetPreview(a);
					sw.Cut();
					long long worst = -1, firstOnAir = -1;
					for (int i = 0; i < 60; i++) { /* 0.6 s */
						const bool onProgram = sw.Program() == a && !sw.Transitioning();
						const long long f = myobs::clip::Shown(clip);
						if (onProgram) {
							if (firstOnAir < 0)
								firstOnAir = f;
							worst = std::max(worst, f);
							if (f >= lastFrame - 2)
								break; /* the old frame on air */
						}
						wait(10);
					}
					const long long start = myobs::clip::Get(clip).InFrame();
					std::printf("  clip «микроплан» (%s): ended %d, last frame %lld, first frame on the program %lld (start %lld)\n",
						    tag.c_str(), ended5 ? 1 : 0, lastFrame, firstOnAir, start);
					const long long slack = myobs::clip::Get(clip).offair == 2 ? (long long)(fps * 0.3) : 3; /* «keep playing»: runs off air */
					Check(ended5 && firstOnAir >= 0 && firstOnAir <= start + slack && worst < lastFrame - 2,
					      "clip «микроплан» (" + tag + "): an ended clip cut back to the program shows its start frame first, never the old last frame");
					/* in Preview it already stands on the start (ended again, cut away, put in Preview) */
					wait(2600);
					sw.SetPreview(b);
					sw.Cut();
					wait(300);
					sw.SetPreview(a);
					wait(500);
					const long long pf = myobs::clip::Shown(clip);
					std::printf("  clip in Preview after its end (%s): frame %lld (start %lld)\n", tag.c_str(), pf, start);
					/* «keep playing» (2) plays on off air: from its start */
					const bool plays = myobs::clip::Get(clip).offair == 2;
					Check(plays ? pf <= start + (long long)(fps * 0.8) : pf <= start + 1,
					      "clip «микроплан» (" + tag + "): an ended clip put in Preview stands on its start frame");
					/* a new in point set in Preview: the clip stands on it and goes on air from it */
					const long long newIn = std::min(start + 20, myobs::clip::Get(clip).OutFrame() - 10);
					myobs::clip::SetInOut(clip, newIn, myobs::clip::Get(clip).out);
					wait(500);
					const long long pin = myobs::clip::Shown(clip);
					sw.Cut();
					long long firstIn = -1;
					for (int i = 0; i < 60 && firstIn < 0; i++) {
						if (sw.Program() == a && !sw.Transitioning())
							firstIn = myobs::clip::Shown(clip);
						wait(10);
					}
					std::printf("  clip new in point in Preview (%s): in %lld, Preview frame %lld, first on the program %lld\n", tag.c_str(),
						    newIn, pin, firstIn);
					Check(plays ? (firstIn >= newIn && firstIn <= newIn + (long long)(fps * 0.8))
						    : (pin == newIn && firstIn >= newIn && firstIn <= newIn + 3),
					      "clip «микроплан» (" + tag + "): a new in point set in Preview - the clip goes on air from it");
					myobs::clip::SetInOut(clip, 0, -1);
				}
			}
			obs_source_release(other);
			obs_source_release(clip);
		}
	}
}

/* ---- clip play head: in/out points, play modes, seek (the «Клип» input, frame-coded clips) ---- */

/* the frame code of every frame of a recorded clip, in play order (-1: unreadable) */
std::vector<int> ReadClipCodes(const std::string &path)
{
	std::vector<int> codes;
	AVFormatContext *fmt = nullptr;
	if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0)
		return codes;
	avformat_find_stream_info(fmt, nullptr);
	const int vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
	if (vi < 0) {
		avformat_close_input(&fmt);
		return codes;
	}
	const AVCodec *codec = avcodec_find_decoder(fmt->streams[vi]->codecpar->codec_id);
	AVCodecContext *dec = avcodec_alloc_context3(codec);
	avcodec_parameters_to_context(dec, fmt->streams[vi]->codecpar);
	avcodec_open2(dec, codec, nullptr);
	AVPacket *pkt = av_packet_alloc();
	AVFrame *f = av_frame_alloc();
	auto take = [&]() {
		const int y = (int)kH / 18;
		int code = 0;
		bool clean = true;
		for (int b = 0; b < 16; b++) {
			const uint8_t v = f->data[0][(size_t)y * f->linesize[0] + (2 * b + 1) * (int)kW / 32];
			if (v > 126)
				code |= 1 << b;
			if (v > 60 && v < 190)
				clean = false;
		}
		codes.push_back(clean ? code : -1);
	};
	while (av_read_frame(fmt, pkt) >= 0) {
		if (pkt->stream_index == vi && avcodec_send_packet(dec, pkt) >= 0)
			while (avcodec_receive_frame(dec, f) >= 0)
				take();
		av_packet_unref(pkt);
	}
	avcodec_send_packet(dec, nullptr);
	while (avcodec_receive_frame(dec, f) >= 0)
		take();
	av_frame_free(&f);
	av_packet_free(&pkt);
	avcodec_free_context(&dec);
	avformat_close_input(&fmt);
	return codes;
}

void TestClipModes()
{
	if (!obs_source_get_display_name("myobs_clip"))
		return;
	char *dir = os_get_executable_path_ptr("");
	const std::string path = std::string(dir ? dir : "") + "modes-clip.mkv";
	bfree(dir);
	if (!MakeClip(path, 7, 0.2, 3)) {
		Check(false, "clip modes: test clip recorded");
		return;
	}
	const std::vector<int> fileCodes = ReadClipCodes(path);
	std::map<int, int> indexOf; /* frame code -> frame number in the file */
	for (int i = 0; i < (int)fileCodes.size(); i++)
		if (fileCodes[i] >= 0 && !indexOf.count(fileCodes[i]))
			indexOf[fileCodes[i]] = i;
	std::printf("  [clip modes] test clip: %zu frames, %zu distinct codes\n", fileCodes.size(), indexOf.size());
	Check(fileCodes.size() >= 60 && indexOf.size() + 3 >= fileCodes.size(),
	      "clip modes: the frame-coded test clip reads back (" + std::to_string(fileCodes.size()) + " frames)");
	if (fileCodes.size() < 60)
		return;
	const int last = (int)fileCodes.size() - 1;

	video_scale_info conv = {};
	conv.format = VIDEO_FORMAT_I420;
	conv.width = kW;
	conv.height = kH;
	conv.range = VIDEO_RANGE_PARTIAL;
	conv.colorspace = VIDEO_CS_709;
	auto wait = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
	/* the clip frames the program showed during ms (other inputs and unreadable frames left out) */
	auto capture = [&](int ms, const std::function<void()> &act = {}) {
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_codes.clear();
		}
		if (act)
			act(); /* e.g. the CUT: its very first frame is captured */
		wait(ms);
		std::vector<int> frames;
		std::lock_guard<std::mutex> lock(g_mutex);
		for (int c : g_codes) {
			auto it = indexOf.find(c);
			if (it != indexOf.end())
				frames.push_back(it->second);
		}
		return frames;
	};
	auto show = [](const char *what, const std::vector<int> &f) {
		std::printf("  [clip modes] largest sound step so far %.4f (%.4f -> %.4f, sample %d of its block, %.0f ms ago)\n",
			    g_maxStep.load(), g_stepFrom.load(), g_stepTo.load(), g_stepIndex.load(),
			    g_stepAt.load() ? (os_gettime_ns() - g_stepAt.load()) / 1e6 : -1.0);
		std::string s;
		for (size_t i = 0; i < f.size() && i < 90; i++)
			s += std::to_string(f[i]) + " ";
		std::printf("  [clip modes] %s (%zu frames): %s\n", what, f.size(), s.c_str());
	};
	/* frames before the restart took effect (the previous mode) are left out: from the first start frame on */
	auto settle = [](std::vector<int> &f, int start) {
		auto it = std::find(f.begin(), f.end(), start);
		if (it != f.end())
			f.erase(f.begin(), it);
	};
	auto mode = [](obs_source_t *c, const char *name) {
		int m = 0;
		bool loop = false;
		myobs::clip::ParseMode(name, m, loop);
		myobs::clip::SetMode(c, m, loop);
	};

	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "file", path.c_str());
	obs_data_set_int(s, "offair", 0);
	obs_source_t *clip = obs_source_create_private("myobs_clip", "Modes clip", s);
	obs_data_release(s);
	obs_source_t *other = MakeSoundInput(5, 0.0);
	obs_add_raw_video_callback(&conv, OnFrame, nullptr);
	g_maxStep = 0.0f;
	g_stepArmed = false;
	obs_add_raw_audio_callback(0, nullptr, OnAudioSteps, nullptr);
	{
		myobs::Switcher sw;
		const int a = sw.AddInput(other, "other");
		const int b = sw.AddInput(clip, "clip");
		(void)a;
		wait(1000);
		myobs::clip::Info info = myobs::clip::Get(clip);
		/* the container may promise a frame more than it has (corrected once the end is decoded) */
		Check(info.ok && info.count >= (long long)fileCodes.size() && info.count <= (long long)fileCodes.size() + 1,
		      "clip modes: the clip reports its frames (" + std::to_string(info.count) + "), key frame every " +
			      std::to_string(info.gop));
		auto toAir = [&](int input) {
			sw.SetPreview(input);
			sw.Cut();
			for (int i = 0; i < 100 && (sw.PendingRequests() || sw.Transitioning()); i++)
				wait(10);
		};
		auto offAir = [&]() { toAir(a); };

		/* 1. in/out, once: starts on the in point, plays only to the out point, ends there */
		myobs::clip::SetInOut(clip, 20, 50);
		mode(clip, "once");
		myobs::clip::SeekFrame(clip, 20);
		wait(300);
		g_stepArmed = true; /* sound steps counted from here on */
		myobs::AudioBus::SetDebugStep(0.05f); /* the router logs every input's part of a step (where a click comes from) */
		const uint64_t armedAt = os_gettime_ns();
		std::vector<int> f = capture(1800, [&]() {
			toAir(b);
			std::printf("  [clip modes] on air %.0f ms after arming\n", (os_gettime_ns() - armedAt) / 1e6);
		});
		show("in 20, out 50, once", f);
		const auto [mn, mx] = f.empty() ? std::pair<int, int>{-1, -1}
					      : std::pair<int, int>{*std::min_element(f.begin(), f.end()), *std::max_element(f.begin(), f.end())};
		Check(!f.empty() && f.front() == 20 && mn >= 20 && mx <= 50 && f.back() == 50,
		      "clip in/out: plays from the in point to the out point only (first " + std::to_string(f.empty() ? -1 : f.front()) +
			      ", range " + std::to_string(mn) + "-" + std::to_string(mx) + ")");
		Check(obs_source_media_get_state(clip) == OBS_MEDIA_STATE_ENDED, "clip in/out: the clip ends at the out point");

		/* 2. loop inside in/out */
		mode(clip, "loop");
		myobs::clip::SetInOut(clip, 20, 40);
		obs_source_media_restart(clip);
		f = capture(2500);
		show("in 20, out 40, loop", f);
		int firstNew = -1; /* the first frame after the ended clip's last one (50) */
		for (int x : f)
			if (x != 50) {
				firstNew = x;
				break;
			}
		settle(f, 20);
		int wraps = 0, bad = 0, outside = 0;
		for (size_t i = 1; i < f.size(); i++) {
			const int d = f[i] - f[i - 1];
			if (f[i] < 20 || f[i] > 40)
				outside++;
			if (f[i - 1] >= 39 && f[i] <= 21)
				wraps++;
			else if (d < 0 || d > 2)
				bad++;
		}
		Check(firstNew == 20, "clip loop in in/out: started again, the clip starts on the in point (first new frame " +
						 std::to_string(firstNew) + ")");
		Check(wraps >= 2 && outside == 0 && bad <= (int)f.size() / 20,
		      "clip loop in in/out: wraps from the out point to the in point, never outside (wraps " + std::to_string(wraps) +
			      ", outside " + std::to_string(outside) + ", out of order " + std::to_string(bad) + ")");

		/* 3. ping-pong: ...n-1, n, n, n-1... (the turn frame at most twice), never outside */
		mode(clip, "pingpong");
		myobs::clip::SetInOut(clip, 10, 30);
		obs_source_media_restart(clip);
		f = capture(3500);
		show("in 10, out 30, ping-pong", f);
		settle(f, 10);
		int turnsHi = 0, turnsLo = 0, stall = 0, wrong = 0;
		outside = 0;
		int dirNow = 0, run = 1;
		for (size_t i = 1; i < f.size(); i++) {
			const int d = f[i] - f[i - 1];
			if (f[i] < 10 || f[i] > 30)
				outside++;
			run = d == 0 ? run + 1 : 1;
			if (run > 2)
				stall++;
			if (d == 0)
				continue;
			const int nd = d > 0 ? 1 : -1;
			if (dirNow != 0 && nd != dirNow) {
				if (f[i - 1] >= 29)
					turnsHi++;
				else if (f[i - 1] <= 11)
					turnsLo++;
				else
					wrong++; /* turned in the middle */
			}
			if (std::abs(d) > 2)
				wrong++;
			dirNow = nd;
		}
		Check(turnsHi >= 2 && turnsLo >= 2 && outside == 0 && wrong <= (int)f.size() / 20 && stall <= (int)f.size() / 20,
		      "clip ping-pong: forward and back between in and out (turns at out " + std::to_string(turnsHi) + ", at in " +
			      std::to_string(turnsLo) + ", wrong " + std::to_string(wrong) + ", stalls " + std::to_string(stall) + ")");

		/* 4. reverse in a loop over the whole clip (short GOP: decoded GOP by GOP) */
		myobs::clip::SetInOut(clip, 0, -1);
		mode(clip, "reverseloop");
		obs_source_media_restart(clip);
		const long long late0 = [&]() {
			calldata_t cd = {};
			long long n = 0;
			if (proc_handler_call(obs_source_get_proc_handler(clip), "get_stats", &cd)) {
				const char *t = calldata_string(&cd, "text");
				const char *p = t ? std::strstr(t, ", late ") : nullptr;
				n = p ? std::atoll(p + 7) : 0;
			}
			calldata_free(&cd);
			return n;
		}();
		f = capture(4500);
		show("reverse loop", f);
		settle(f, last);
		int down = 0, up = 0, rwraps = 0;
		for (size_t i = 1; i < f.size(); i++) {
			const int d = f[i] - f[i - 1];
			if (d < 0 && d >= -2)
				down++;
			else if (f[i - 1] <= 1 && f[i] >= last - 1)
				rwraps++;
			else if (d > 0)
				up++;
		}
		Check(down >= (int)f.size() * 8 / 10 && up <= (int)f.size() / 20 && rwraps >= 1,
		      "clip reverse: frames go backwards and wrap from the first frame to the last (back " + std::to_string(down) +
			      " of " + std::to_string(f.size()) + ", forward " + std::to_string(up) + ", wraps " + std::to_string(rwraps) + ")");
		calldata_t cd = {};
		proc_handler_call(obs_source_get_proc_handler(clip), "get_stats", &cd);
		std::printf("  [clip modes] reverse decoder: %s (late before %lld)\n", calldata_string(&cd, "text"), late0);
		calldata_free(&cd);

		/* 5. seek off air, then CUT: the program starts on the sought frame (both off-air modes) */
		for (int offairMode : {0, 1}) {
			obs_data_t *cur = obs_source_get_settings(clip);
			obs_data_set_int(cur, "offair", offairMode);
			obs_source_update(clip, cur);
			obs_data_release(cur);
			mode(clip, "once");
			offAir();
			wait(300);
			myobs::clip::SeekFrame(clip, 45);
			wait(400);
			const long long cued = myobs::clip::Get(clip).frame;
			f = capture(500, [&]() { toAir(b); });
			show(offairMode ? "seek 45 off air (mode «from the start»), CUT" : "seek 45 off air, CUT", f);
			Check(cued == 45 && !f.empty() && f.front() == 45 && f.size() > 3 && f[3] > 45,
			      "clip seek: sought frame 45 off air, CUT starts there and plays on (off-air mode " +
				      std::to_string(offairMode) + ", first " + std::to_string(f.empty() ? -1 : f.front()) + ")");
		}

		/* 6. the commands' time parsing and timecode */
		long long fr = -1;
		Check(myobs::clip::ParseTime("1.5", 30.0, fr) && fr == 45 && myobs::clip::ParseTime("0:01:15", 30.0, fr) && fr == 45 &&
			      myobs::clip::ParseTime("f12", 30.0, fr) && fr == 12 && !myobs::clip::ParseTime("abc", 30.0, fr) &&
			      myobs::clip::Timecode(45, 30.0) == "00:01:15",
		      "clip commands: times as seconds, m:s:frames and f<frame>; timecode mm:ss:ff");
		offAir();
		wait(300);
	}
	obs_remove_raw_audio_callback(0, OnAudioSteps, nullptr);
	obs_remove_raw_video_callback(OnFrame, nullptr);
	g_stepArmed = false;
	myobs::AudioBus::SetDebugStep(0.0f);
	char what[128];
	std::snprintf(what, sizeof(what), "clip modes: no clicks in ping-pong, reverse, loops and seeks (largest step %.4f, limit 0.05)",
		      g_maxStep.load());
	Check(g_maxStep.load() < 0.05f, what);
	obs_source_release(other);
	obs_source_release(clip);
}

/* ---- a clip's own sound goes through its effects and its delay (like every other input) ---- */
void TestClipEffects()
{
	if (!obs_source_get_display_name("myobs_clip"))
		return;
	myobs::LoadPlugins({"obs-filters"});
	if (!obs_source_get_display_name("gain_filter")) {
		Check(false, "clip effects: obs-filters loaded (gain filter)");
		return;
	}
	char *dir = os_get_executable_path_ptr("");
	const std::string path = std::string(dir ? dir : "") + "fx-clip.mkv";
	bfree(dir);
	if (!MakeClip(path, 9, 0.2, 3)) {
		Check(false, "clip effects: test clip recorded");
		return;
	}
	auto wait = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "file", path.c_str());
	obs_data_set_int(s, "offair", 1); /* off air it waits at the start: every CUT starts the same */
	obs_data_set_bool(s, "loop", true);
	obs_source_t *clip = obs_source_create_private("myobs_clip", "Effects clip", s);
	obs_data_release(s);
	obs_source_t *other = MakeSoundInput(6, 0.0);
	obs_add_raw_audio_callback(0, nullptr, OnAudio, nullptr);
	{
		myobs::Switcher sw;
		const int a = sw.AddInput(other, "other");
		const int b = sw.AddInput(clip, "clip");
		wait(800);
		sw.SetPreview(b);
		sw.Cut();
		const double plain = SettledLevel();
		std::printf("  clip effects: level %.3f without effects\n", plain);
		Check(std::fabs(plain - 0.2) < 0.03, "clip effects: the clip sounds on air");
		/* the processing of a clip (the router runs it on the clip's own sound, before its fader) */
		{
			auto chain = myobs::fx::InputChain(clip);
			Check(chain != nullptr, "clip effects: a clip has its processing chain");
			sw.Audio().SetTrim(clip, 10.0f); /* +20 dB: 0.2 -> 2.0 */
			myobs::fx::Params p = chain->Get();
			p.limOn = true;
			p.limCeiling = -1.0;
			chain->Set(p);
			const double lim = SettledLevelMedian();
			std::printf("  clip effects: gain +20 dB and limiter -1 dBFS: level %.4f (%.2f dBFS)\n", lim, 20.0 * std::log10(std::max(1e-9, lim)));
			Check(std::fabs(20.0 * std::log10(std::max(1e-9, lim)) + 1.0) < 0.1, "clip effects: gain +20 dB, limiter -1 dBFS: the clip comes out at -1 dBFS (±0.1)");
			sw.Audio().SetTrim(clip, 1.0f);
			p.limOn = false;
			p.eqOn = true;
			p.bands = 1;
			p.band[0] = myobs::fx::Band{true, myobs::fx::BandType::LowShelf, 300.0, 6.0, 0.707, 12};
			chain->Set(p);
			const double eq = SettledLevel();
			const double want = 0.2 * std::pow(10.0, myobs::fx::BandDb(p.band[0], 1.0, 48000.0) / 20.0);
			std::printf("  clip effects: low shelf +6 dB: level %.4f (analytic %.4f)\n", eq, want);
			Check(std::fabs(20.0 * std::log10(std::max(1e-9, eq) / want)) < 0.2, "clip effects: the EQ works on a clip (low shelf +6 dB as computed)");
			chain->Set(myobs::fx::Params());
			const double off = SettledLevel();
			Check(std::fabs(off - 0.2) < 0.03, "clip effects: processing off - the clip sounds as before");
		}

		/* delay: how long after a CUT the sound comes, without and with 300 ms */
		auto onset = [&]() -> double {
			sw.SetPreview(a);
			sw.Cut();
			wait(900);
			const uint64_t t0 = os_gettime_ns();
			sw.SetPreview(b);
			sw.Cut();
			wait(1500);
			std::lock_guard<std::mutex> lock(g_audioMutex);
			for (auto &[t, v] : g_audioBlocks)
				if (t >= t0 && v > 0.1)
					return (double)(t - t0) / 1e6;
			return -1.0;
		};
		const double d0 = onset();
		obs_source_set_sync_offset(clip, 300 * 1000000LL);
		wait(200);
		const double d1 = onset();
		std::printf("  clip effects: sound %.0f ms after the CUT, with a 300 ms delay %.0f ms\n", d0, d1);
		Check(d0 >= 0 && d1 >= 0 && d1 - d0 > 230 && d1 - d0 < 370, "clip effects: the delay («Задержка») delays the clip's sound");
		obs_source_set_sync_offset(clip, 0);

		/* PFL of the clip (its sound renders itself): «Звук» off and the fader at −∞ - the headphones
		 * still hear it before the fader, the program nothing */
		auto hp = std::make_shared<MemorySink>();
		myobs::AudioBus &au = sw.Audio();
		au.AddSink("pfl-clip", hp);
		au.SetHeadphonesSink("pfl-clip");
		au.SetMonitorBus(-1);
		au.SetSoloMode(myobs::AudioBus::SoloMode::Pfl);
		obs_source_set_muted(clip, true);
		obs_source_set_volume(clip, 0.0f);
		au.SetSolo(clip, true);
		const double prog = SettledLevel();
		/* the 3 s test clip loops with soft edges: the best 400 ms window over 1.5 s */
		double heard = 0.0;
		for (int k = 0; k < 10; k++) {
			wait(150);
			heard = std::max(heard, hp->meter.Recent());
		}
		std::printf("  clip PFL: headphones %.3f, program %.3f\n", heard, prog);
		Check(std::fabs(heard - 0.2) < 0.03, "clip PFL: muted at −∞, the headphones hear the clip before its fader");
		Check(prog < 0.01, "clip PFL: the program gets nothing of the muted clip");
		au.ClearSolo();
		au.SetSoloMode(myobs::AudioBus::SoloMode::Afl);
		au.SetHeadphonesSink("");
		au.RemoveSink("pfl-clip");
		obs_source_set_muted(clip, false);
		obs_source_set_volume(clip, 1.0f);
	}
	obs_remove_raw_audio_callback(0, OnAudio, nullptr);
	obs_source_release(other);
	obs_source_release(clip);
}

/* ---- sound processing (core/audiofx.hpp): gain -> gate -> parametric EQ -> compressor -> limiter on
 * inputs and buses ---- */

/* the DSP alone: EQ against the analytic response, compressor static curve, gate, limiter, no clicks */
void TestFxDsp()
{
	using namespace myobs::fx;
	const double R = 48000.0;
	bool rawPeak = false; /* the limiter: the real sample peak */
	auto run = [&](Chain &c, double amp, double freq, double sec, double *peak, double *maxStep, float *last) {
		const size_t N = 1024;
		std::vector<float> l(N), r(N);
		float *d[2] = {l.data(), r.data()};
		static double ph = 0.0;
		double pk = 0.0, ms = 0.0, sq = 0.0;
		size_t nsq = 0;
		const size_t total = (size_t)(sec * R);
		for (size_t done = 0; done < total; done += N) {
			for (size_t i = 0; i < N; i++) {
				l[i] = r[i] = (float)(freq > 0.0 ? amp * std::sin(ph) : amp);
				ph += 2.0 * 3.14159265358979323846 * freq / R;
			}
			c.Process(d, 2, N, R);
			for (size_t i = 0; i < N; i++) {
				if (done > total / 2) {
					pk = std::max(pk, (double)std::fabs(l[i]));
					sq += (double)l[i] * l[i];
					nsq++;
				}
				if (last) {
					ms = std::max(ms, (double)std::fabs(l[i] - *last));
					*last = l[i];
				}
			}
		}
		if (peak) /* a sine: its amplitude from the RMS (sample peaks miss the top); DC: the peak */
			*peak = freq > 0.0 && nsq && !rawPeak ? std::sqrt(2.0 * sq / (double)nsq) : pk;
		if (maxStep)
			*maxStep = ms;
	};
	/* EQ: a sine through the bands vs the analytic response of their biquads */
	Params eq;
	eq.eqOn = true;
	eq.bands = 4;
	eq.band[0] = {true, BandType::LowCut, 60.0, 0.0, 0.707, 24};
	eq.band[1] = {true, BandType::Bell, 1000.0, 6.0, 1.4, 12};
	eq.band[2] = {true, BandType::HighShelf, 8000.0, -4.0, 0.707, 12};
	eq.band[3] = {true, BandType::Notch, 3150.0, 0.0, 4.0, 12};
	bool eqOk = true;
	for (double f : {100.0, 440.0, 1000.0, 2000.0, 5000.0, 12000.0}) {
		Chain c;
		c.Set(eq);
		double pk = 0.0;
		run(c, 0.1, f, 1.0, &pk, nullptr, nullptr);
		const double got = 20.0 * std::log10(pk / 0.1), want = EqDb(eq, f, R);
		std::printf("  fx EQ %6.0f Hz: measured %+7.3f dB, analytic %+7.3f dB\n", f, got, want);
		eqOk = eqOk && std::fabs(got - want) < 0.1;
	}
	Check(eqOk, "fx: the EQ (low cut 24 dB/oct, bell, high shelf, notch) matches the analytic response within 0.1 dB");
	Check(std::fabs(BandDb(eq.band[1], 1000.0, R) - 6.0) < 0.01, "fx: a bell has its gain at its centre");
	Check(std::fabs(BandDb(eq.band[0], 60.0, R) + 3.01) < 0.05, "fx: a Butterworth low cut is -3 dB at its frequency");
	{ /* 48 dB/oct: one octave below the cut ~ -48 dB */
		Band b{true, BandType::LowCut, 1000.0, 0.0, 0.707, 48};
		const double oct = BandDb(b, 500.0, R);
		std::printf("  fx low cut 48 dB/oct: %.1f dB one octave below\n", oct);
		Check(oct < -44.0 && oct > -52.0, "fx: a 48 dB/oct cut falls ~48 dB in the first octave");
	}
	/* compressor: the static curve (steady levels) */
	bool compOk = true;
	for (double lv : {-40.0, -20.0, -15.0, -10.0, -3.0}) {
		Chain c;
		Params p;
		p.compOn = true;
		p.compThreshold = -18.0;
		p.compRatio = 4.0;
		p.compKnee = 6.0;
		p.compMakeup = 2.0;
		c.Set(p);
		double pk = 0.0;
		run(c, std::pow(10.0, lv / 20.0), 0.0, 1.5, &pk, nullptr, nullptr);
		const double got = 20.0 * std::log10(pk), want = lv + CompressorGainDb(lv, -18.0, 4.0, 6.0) + 2.0;
		std::printf("  fx compressor in %+6.1f dBFS: out %+7.2f, curve %+7.2f\n", lv, got, want);
		compOk = compOk && std::fabs(got - want) < 0.1;
	}
	Check(compOk, "fx: the compressor follows its static curve (threshold -18, 4:1, knee 6, makeup +2) within 0.1 dB");
	{ /* gate */
		Chain c;
		Params p;
		p.gateOn = true;
		p.gateThreshold = -40.0;
		p.gateRange = -60.0;
		c.Set(p);
		double below = 0.0, above = 0.0;
		run(c, 0.003, 0.0, 3.0, &below, nullptr, nullptr); /* -50 dBFS */
		run(c, 0.1, 0.0, 1.0, &above, nullptr, nullptr);
		std::printf("  fx gate: -50 dBFS -> %.1f dBFS, -20 dBFS -> %.1f dBFS\n", 20.0 * std::log10(below + 1e-12), 20.0 * std::log10(above));
		Check(20.0 * std::log10(below + 1e-12) < -100.0, "fx: the gate closes below its threshold (range -60 dB)");
		Check(std::fabs(above - 0.1) < 0.001, "fx: the gate opens above its threshold");
	}
	{ /* limiter on sines: +20 dB into -1 dBFS */
		rawPeak = true;
		bool ok = true;
		for (double f : {100.0, 1000.0, 9000.0, 15000.0}) {
			Chain c;
			Params p;
			p.trim = 10.0;
			p.limOn = true;
			p.limCeiling = -1.0;
			c.Set(p);
			c.SetTrim(p.trim);
			double pk = 0.0;
			run(c, 0.5, f, 1.0, &pk, nullptr, nullptr);
			std::printf("  fx limiter %5.0f Hz, +20 dB: peak %.3f dBFS\n", f, 20.0 * std::log10(pk));
			ok = ok && 20.0 * std::log10(pk) <= -0.9;
		}
		Check(ok, "fx: the limiter keeps +20 dB sines under its -1 dBFS ceiling");
		/* every gain goes to +40 dB: the trim (and the compressor's makeup) at the top, the limiter still
		 * holds its ceiling (a -6 dBFS sine at +40 dB = +34 dBFS into it) */
		ok = true;
		for (double f : {100.0, 1000.0, 9000.0, 15000.0})
			for (double ceil : {-1.0, -6.0}) {
				Chain c;
				Params p;
				p.limOn = true;
				p.limCeiling = ceil;
				p.compOn = f == 1000.0;
				p.compThreshold = -10.0;
				p.compRatio = 2.0;
				p.compMakeup = kGainMaxDb;
				c.Set(p);
				c.SetTrim(kGainMaxLin);
				double pk = 0.0;
				run(c, 0.5, f, 1.0, &pk, nullptr, nullptr);
				std::printf("  fx limiter %5.0f Hz, +40 dB%s, ceiling %.0f: peak %.3f dBFS\n", f, p.compOn ? " (+40 makeup)" : "", ceil,
					    20.0 * std::log10(pk));
				ok = ok && 20.0 * std::log10(pk) <= ceil + 0.1;
			}
		Check(ok, "fx: at +40 dB of gain (and +40 dB makeup) the limiter keeps the peak at its ceiling");
		rawPeak = false;
		Chain c;
		c.SetTrim(1000.0);
		Params p;
		p.compMakeup = 99.0;
		p.eqOutput = 99.0;
		p.Clamp();
		Check(std::fabs(c.Trim() - 100.0) < 1e-9 && p.compMakeup == kGainMaxDb && p.eqOutput == kEqOutputDb,
		      "fx: the gain goes up to +40 dB (x100) and no further; makeup +40, EQ output +24 at most");
	}
	{ /* the EQ's output gain: after the bands, ±24 dB, in the analytic curve too */
		bool ok = true;
		for (double out : {6.0, -12.0, 24.0}) {
			Chain c;
			Params p = eq;
			p.eqOutput = out;
			c.Set(p);
			double pk = 0.0;
			run(c, 0.01, 1000.0, 1.0, &pk, nullptr, nullptr);
			const double got = 20.0 * std::log10(pk / 0.01), want = EqDb(p, 1000.0, R);
			std::printf("  fx EQ output %+5.1f dB: measured %+7.3f dB at 1 kHz, analytic %+7.3f dB\n", out, got, want);
			ok = ok && std::fabs(got - want) < 0.1 && std::fabs(want - EqDb(eq, 1000.0, R) - out) < 1e-9;
		}
		Check(ok, "fx: the EQ's output gain adds to the bands (measured = analytic within 0.1 dB)");
		Chain c;
		Params p;
		p.eqOn = true;
		p.eqOutput = -6.0;
		c.Set(p);
		double pk = 0.0;
		run(c, 0.2, 0.0, 0.5, &pk, nullptr, nullptr);
		Check(std::fabs(20.0 * std::log10(pk / 0.2) + 6.0) < 0.05 && c.Active(), "fx: the EQ's output gain works with no bands (and counts as an effect)");
		p.eqOn = false;
		c.Set(p);
		run(c, 0.2, 0.0, 0.5, &pk, nullptr, nullptr);
		Check(std::fabs(pk - 0.2) < 1e-4, "fx: with the EQ off its output gain is off too");
	}
	{ /* no clicks: every parameter changed while a steady signal plays */
		Chain c;
		Params p;
		c.Set(p);
		float last = 0.3f;
		double step = 0.0, worst = 0.0;
		run(c, 0.3, 0.0, 0.2, nullptr, &step, &last);
		std::mt19937 rng(7);
		std::uniform_real_distribution<double> u(0.0, 1.0);
		for (int k = 0; k < 60; k++) {
			p.trim = std::pow(10.0, (u(rng) * 24.0 - 6.0) / 20.0);
			p.gateOn = u(rng) < 0.5;
			p.gateThreshold = -70.0;
			p.eqOn = u(rng) < 0.7;
			p.bands = 1 + (int)(u(rng) * 7.99);
			for (int b = 0; b < p.bands; b++) {
				Band &bb = p.band[(size_t)b];
				bb.on = u(rng) < 0.8;
				bb.type = u(rng) < 0.5 ? BandType::Bell : u(rng) < 0.5 ? BandType::LowShelf : BandType::HighShelf;
				bb.freq = 20.0 * std::pow(1000.0, u(rng));
				bb.gain = u(rng) * 24.0 - 12.0;
				bb.q = 0.3 + u(rng) * 3.0;
			}
			p.compOn = u(rng) < 0.6;
			p.compThreshold = -30.0 + u(rng) * 20.0;
			p.compMakeup = u(rng) * 6.0;
			p.limOn = u(rng) < 0.6;
			p.limCeiling = -6.0 + u(rng) * 5.0;
			p.limLookahead = 1.0 + u(rng) * 4.0;
			p.bypass = u(rng) < 0.1;
			p.eqOutput = u(rng) * 12.0 - 6.0; /* the output gain moves too (on top of a gain up to +18 dB) */
			c.Set(p);
			c.SetTrim(p.trim);
			run(c, 0.3, 0.0, 0.05 + u(rng) * 0.1, nullptr, &step, &last);
			worst = std::max(worst, step);
		}
		std::printf("  fx: 60 random parameter changes on a steady signal, largest step %.4f\n", worst);
		Check(worst < 0.05, "fx: no clicks on parameter changes (largest step < 0.05)");
	}
}

/* the mix 0 (stream) and a device: level (mean of the last 0.4 s), peak and the largest sample step */
struct FxProbe {
	std::mutex m;
	std::vector<std::pair<uint64_t, double>> blocks;
	float last = 0.0f;
	double peak = 0.0, step = 0.0;
	void Add(const float *f, size_t n)
	{
		std::lock_guard<std::mutex> lock(m);
		double sum = 0.0;
		for (size_t i = 0; i < n; i++) {
			sum += f[i];
			peak = std::max(peak, (double)std::fabs(f[i]));
			step = std::max(step, (double)std::fabs(f[i] - last));
			last = f[i];
		}
		blocks.push_back({os_gettime_ns(), n ? sum / (double)n : 0.0});
	}
	void ResetPeaks()
	{
		std::lock_guard<std::mutex> lock(m);
		peak = step = 0.0;
	}
	double Level()
	{
		const uint64_t from = os_gettime_ns() - 400000000ULL;
		std::lock_guard<std::mutex> lock(m);
		double sum = 0.0;
		int n = 0;
		for (auto &[t, v] : blocks)
			if (t >= from) {
				sum += v;
				n++;
			}
		return n ? sum / n : -1.0;
	}
};
FxProbe g_fxMix;
void OnFxMix(void *, size_t, audio_data *data)
{
	if (data && data->data[0])
		g_fxMix.Add((const float *)data->data[0], data->frames);
}
class ProbeSink : public myobs::AudioSink {
public:
	FxProbe probe;
	void Push(const float *l, const float *, size_t n) override { probe.Add(l, n); }
};

/* the channels block and the reverb (core/audiofx) */
void TestFxRouteReverb()
{
	using namespace myobs::fx;
	{ /* the preset the knobs are at; the picture's answer to a click: the pre-delay, then a tail falling ~60 dB in its decay */
		Params q;
		ReverbPreset("hall", q);
		const bool named = std::string(ReverbPresetOf(q)) == "hall";
		q.revMix = 0.31;
		Check(named && std::string(ReverbPresetOf(q)).empty(), "reverb: the preset is recognised from the knobs, a turned knob is «own»");
		q.revDecay = 2.0;
		q.revPreDelay = 30;
		std::vector<float> il, ir;
		ReverbImpulse(q, 22050.0, 3.0, il, ir);
		size_t first = il.size();
		for (size_t i = 0; i < il.size() && first == il.size(); i++)
			if (std::fabs(il[i]) > 1e-9f)
				first = i;
		auto db = [&](double a, double z) {
			double e = 0;
			size_t n = 0;
			for (size_t i = (size_t)(a * 22050); i < (size_t)(z * 22050) && i < il.size(); i++, n++)
				e += (double)il[i] * il[i];
			return 10.0 * std::log10(e / std::max<size_t>(1, n) + 1e-30);
		};
		const double early = db(0.05, 0.15), late = db(2.0, 2.1);
		std::printf("  reverb click: first at %.1f ms, %.1f dB early, %.1f dB after 2 s\n", first / 22.05, early, late);
		Check(first / 22.05 >= 30.0 && first / 22.05 < 80.0, "reverb picture: nothing before the pre-delay, the first reflection soon after");
		Check(early - late > 45.0 && early - late < 85.0, "reverb picture: the tail falls about 60 dB in its decay time");
	}
	const double R = 48000.0;
	const size_t N = 480;
	std::vector<float> l(N), r(N);
	float *d[2] = {l.data(), r.data()};
	auto fill = [&](double al, double ar) {
		for (size_t i = 0; i < N; i++) {
			l[i] = (float)(al * std::sin(2.0 * 3.14159265358979 * 440.0 * i / R));
			r[i] = (float)(ar * std::sin(2.0 * 3.14159265358979 * 440.0 * i / R));
		}
	};
	auto rms = [&](const std::vector<float> &v) {
		double s = 0.0;
		for (float x : v)
			s += (double)x * x;
		return std::sqrt(s / (double)v.size());
	};
	{
		Chain c;
		Params p = c.Get();
		p.channels = ChannelMode::LeftBoth;
		c.Set(p);
		fill(0.5, 0.0); /* a stereo mic with only the left side live */
		for (int k = 0; k < 4; k++) {
			fill(0.5, 0.0);
			c.Process(d, 2, N, R);
		}
		Check(std::fabs(rms(l) - rms(r)) < 1e-4 && rms(r) > 0.3, "fx channels: left to both - the right gets the left (" + std::to_string(rms(r)) + ")");
		p.channels = ChannelMode::Swap;
		c.Set(p);
		fill(0.5, 0.0);
		c.Process(d, 2, N, R);
		Check(rms(l) < 1e-6 && rms(r) > 0.3, "fx channels: swap - the left goes right");
		p.channels = ChannelMode::Mono;
		p.invertR = true;
		c.Set(p);
		fill(0.5, 0.0);
		c.Process(d, 2, N, R);
		Check(std::fabs(l[100] + r[100]) < 1e-6 && std::fabs(l[100]) > 0.01, "fx channels: mono sum, the right's phase inverted");
		p.bypass = true; /* «all effects off» does not undo the routing: it fixes the signal */
		p.channels = ChannelMode::RightBoth;
		p.invertR = false;
		c.Set(p);
		fill(0.0, 0.4);
		c.Process(d, 2, N, R);
		Check(rms(l) > 0.25, "fx channels: the routing stays with the effects bypassed");
		ChannelMode m;
		Check(ChannelModeFromKey("left", m) && m == ChannelMode::LeftBoth && std::string(ChannelModeKey(ChannelMode::Swap)) == "swap", "fx channels: keys");
	}
	{
		/* reverb: an impulse gets a tail lasting about its decay; off = dry */
		Check(std::fabs(20.0 * std::log10(std::pow(ReverbFeedback(0.03, 2.0), 2.0 / 0.03)) + 60.0) < 0.01, "fx reverb: the feedback for an RT60 is 60 dB down after it");
		Chain c;
		Params p = c.Get();
		p.revOn = true;
		p.revDecay = 1.0;
		p.revMix = 1.0;
		p.revPreDelay = 0.0;
		c.Set(p);
		double early = 0.0, later = 0.0, late = 0.0;
		for (int blk = 0; blk < 300; blk++) { /* 3 s */
			std::fill(l.begin(), l.end(), 0.0f);
			std::fill(r.begin(), r.end(), 0.0f);
			if (blk == 5)
				l[0] = r[0] = 1.0f;
			c.Process(d, 2, N, R);
			const double e = rms(l) + rms(r);
			if (blk >= 6 && blk < 16)
				early += e;
			else if (blk >= 55 && blk < 65)
				later += e;
			else if (blk >= 205 && blk < 215)
				late += e;
		}
		const double dropDb = 20.0 * std::log10((later + 1e-12) / (early + 1e-12));
		std::printf("  reverb: early %.2e, after 0.5 s %.2e (%.1f dB), after 2 s %.2e\n", early, later, dropDb, late);
		Check(early > 1e-4, "fx reverb: an impulse makes reflections");
		Check(dropDb < -12.0 && dropDb > -60.0, "fx reverb: the tail fades over its decay (" + std::to_string(dropDb) + " dB after 0.5 s)");
		Check(late < early * 1e-2, "fx reverb: 2 s later (decay 1 s) the tail is gone");
		Params q;
		Check(ReverbPreset("hall", q) && q.revDecay > 2.0 && !ReverbPreset("nope", q), "fx reverb: presets");
	}
}

/* on the engine: a regular (queued) input and the buses */
void TestSoundFx()
{
	using namespace myobs::fx;
	auto settle = []() { std::this_thread::sleep_for(std::chrono::milliseconds(1500)); };
	auto dbfs = [](double v) { return 20.0 * std::log10(std::max(1e-9, std::fabs(v))); };
	obs_source_t *mic = MakeSoundInput(1, 0.5), *other = MakeSoundInput(2, 0.2), *guest = MakeSoundInput(3, 0.6);
	obs_add_raw_audio_callback(0, nullptr, OnFxMix, nullptr);
	auto dev = std::make_shared<ProbeSink>();
	auto ret = std::make_shared<ProbeSink>();
	{
		myobs::Switcher sw;
		sw.AddInput(mic, "fx mic");
		sw.AddInput(other, "fx other");
		sw.AddInput(guest, "fx guest");
		for (int i = 0; i < 3; i++)
			sw.SetAudioAfv(i, false);
		myobs::AudioBus &a = sw.Audio();
		sw.SetAudioRoute(1, 0, false);
		sw.SetAudioRoute(2, 0, false);
		settle();
		std::printf("  fx: mic alone %.4f\n", g_fxMix.Level());
		Check(std::fabs(g_fxMix.Level() - 0.5) < 0.02, "fx: a regular input sounds as it is with no processing");

		/* the operator's case: gain +20 dB, limiter on - the limiter sees the gain (it is before it) */
		auto chain = InputChain(mic);
		a.SetTrim(mic, 10.0f);
		Params p = chain->Get();
		p.limOn = true;
		p.limCeiling = -1.0;
		chain->Set(p);
		settle();
		g_fxMix.ResetPeaks();
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		std::printf("  fx: mic +20 dB with the limiter at -1 dBFS: level %.2f dBFS, peak %.2f dBFS\n", dbfs(g_fxMix.Level()), dbfs(g_fxMix.peak));
		Check(std::fabs(dbfs(g_fxMix.Level()) + 1.0) < 0.1 && dbfs(g_fxMix.peak) <= -0.9,
		      "fx: gain +20 dB and limiter -1 dBFS on a regular input: the output peak stays at -1 dBFS (±0.1)");
		float pre[2], post[2];
		a.TakeInputLevels(mic, pre, post);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		a.TakeInputLevels(mic, pre, post);
		Check(std::fabs(dbfs(pre[0]) + 1.0) < 0.15, "fx: the input's meter shows the sound after its processing");
		float gg, gc, gl;
		chain->Reduction(gg, gc, gl);
		std::printf("  fx: limiter gain reduction %.2f dB\n", gl);
		Check(gl < -14.0 && gl > -16.0, "fx: the limiter's gain reduction meter shows its work (5.0 -> 0.891: ~ -15 dB)");

		/* the top of the gain: +40 dB (0.5 -> 50 = +34 dBFS) - the limiter still holds -1 dBFS */
		a.SetTrim(mic, 100.0f);
		Check(std::fabs(a.Trim(mic) - 100.0f) < 1e-3, "fx: an input's gain goes up to +40 dB");
		settle();
		g_fxMix.ResetPeaks();
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		std::printf("  fx: mic +40 dB with the limiter at -1 dBFS: level %.2f dBFS, peak %.2f dBFS\n", dbfs(g_fxMix.Level()), dbfs(g_fxMix.peak));
		Check(std::fabs(dbfs(g_fxMix.Level()) + 1.0) < 0.1 && dbfs(g_fxMix.peak) <= -0.9,
		      "fx: gain +40 dB and limiter -1 dBFS on a regular input: the output peak stays at -1 dBFS (±0.1)");
		a.SetSendLevel(mic, 1, 100.0f);
		Check(std::fabs(a.SendLevel(mic, 1) - 100.0f) < 1e-3, "fx: a send to a bus goes up to +40 dB");
		a.SetSendLevel(mic, 1, 1.0f);
		a.SetTrim(mic, 10.0f);

		/* compressor and EQ on the regular input (steady level 0.5 = -6 dBFS) */
		a.SetTrim(mic, 1.0f);
		p.limOn = false;
		p.compOn = true;
		p.compThreshold = -18.0;
		p.compRatio = 4.0;
		p.compKnee = 6.0;
		chain->Set(p);
		settle();
		std::printf("  fx: compressor on -6 dBFS: %.2f dBFS (curve %.2f)\n", dbfs(g_fxMix.Level()), -6.02 + CompressorGainDb(-6.02, -18.0, 4.0, 6.0));
		Check(std::fabs(dbfs(g_fxMix.Level()) - (-6.02 + CompressorGainDb(-6.02, -18.0, 4.0, 6.0))) < 0.15, "fx: the compressor on a regular input follows its curve");
		p.compOn = false;
		p.eqOn = true;
		p.bands = 1;
		p.band[0] = Band{true, BandType::LowShelf, 300.0, 6.0, 0.707, 12};
		chain->Set(p);
		settle();
		const double want = 0.5 * std::pow(10.0, BandDb(p.band[0], 1.0, 48000.0) / 20.0);
		std::printf("  fx: low shelf +6 dB: %.4f (analytic %.4f)\n", g_fxMix.Level(), want);
		Check(std::fabs(dbfs(g_fxMix.Level() / want)) < 0.1, "fx: the EQ on a regular input gives its analytic response (±0.1 dB)");
		p.eqOn = false;
		p.gateOn = true;
		p.gateThreshold = -3.0; /* above the input: closes */
		chain->Set(p);
		settle();
		Check(std::fabs(g_fxMix.Level()) < 0.001, "fx: the gate closes a regular input below its threshold");
		chain->Set(Params());
		settle();

		/* no clicks on the stream while the processing of the input changes */
		g_fxMix.ResetPeaks();
		std::mt19937 rng(3);
		std::uniform_real_distribution<double> u(0.0, 1.0);
		for (int k = 0; k < 20; k++) {
			Params q;
			q.trim = std::pow(10.0, (u(rng) * 12.0 - 6.0) / 20.0);
			q.eqOn = u(rng) < 0.7;
			q.bands = 2;
			q.band[0] = Band{true, BandType::LowShelf, 50.0 + u(rng) * 500.0, u(rng) * 12.0 - 6.0, 0.707, 12};
			q.band[1] = Band{u(rng) < 0.5, BandType::Bell, 1000.0, 3.0, 1.0, 12};
			q.compOn = u(rng) < 0.5;
			q.limOn = u(rng) < 0.5;
			q.limCeiling = -3.0;
			chain->Set(q);
			a.SetTrim(mic, (float)q.trim);
			std::this_thread::sleep_for(std::chrono::milliseconds(60));
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		std::printf("  fx: 20 changes on air, largest step of the stream %.4f\n", g_fxMix.step);
		Check(g_fxMix.step < 0.05, "fx: no clicks on the stream while an input's processing changes (step < 0.05)");
		chain->Set(Params());

		/* the Master's limiter: a hot mix stays under the ceiling in the stream */
		sw.SetAudioRoute(1, 0, true);
		a.SetTrim(mic, 2.0f); /* 1.0 + 0.2 */
		auto master = a.BusFx(0);
		Params m;
		m.limOn = true;
		m.limCeiling = -1.0;
		master->Set(m);
		settle();
		g_fxMix.ResetPeaks();
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		std::printf("  fx: Master limiter, mix 1.2 in: stream %.2f dBFS, peak %.2f dBFS\n", dbfs(g_fxMix.Level()), dbfs(g_fxMix.peak));
		Check(dbfs(g_fxMix.peak) <= -0.9 && std::fabs(dbfs(g_fxMix.Level()) + 1.0) < 0.1, "fx: limiter on Master: the stream mix peak stays at the ceiling");
		Check(master->Active(), "fx: the Master's processing reads as active (FX badge)");

		/* mix-minus with the Master processed: the guest's return is the processed program without him */
		const std::string id = std::string(myobs::kCallSinkPrefix) + "fx";
		a.AddSink(id, ret);
		a.SetBusToSink(0, id, true);
		a.SetSinkMinus(id, {guest});
		a.SetTrim(mic, 0.6f); /* host 0.3 */
		a.SetTrim(guest, 2.0f); /* guest 1.2: «limited Master minus the guest» would go negative */
		sw.SetAudioRoute(1, 0, false);
		sw.SetAudioRoute(2, 0, true); /* Master 1.5 -> 0.891 */
		settle();
		std::printf("  fx: Master limited %.4f, the guest's return %.4f (expected 0.3)\n", g_fxMix.Level(), ret->probe.Level());
		Check(std::fabs(ret->probe.Level() - 0.3) < 0.01, "fx: mix-minus with Master processing: the return has the host only, the guest fully out");
		a.SetSinkMinus(id, {});
		a.RemoveSink(id);
		a.SetTrim(guest, 1.0f);
		master->Set(Params());

		/* a bus's EQ reaches a device it feeds */
		sw.SetAudioRoute(2, 0, false);
		sw.SetAudioRoute(1, 1, true); /* other (0.2) -> bus A */
		a.AddSink("fxdev", dev);
		a.SetBusToSink(1, "fxdev", true);
		settle();
		const double before = dev->probe.Level();
		Params be;
		be.eqOn = true;
		be.bands = 1;
		be.band[0] = Band{true, BandType::LowShelf, 200.0, 6.0, 0.707, 12};
		a.BusFx(1)->Set(be);
		settle();
		const double after = dev->probe.Level(), wantDev = 0.2 * std::pow(10.0, BandDb(be.band[0], 1.0, 48000.0) / 20.0);
		std::printf("  fx: device on bus A %.4f, with the bus EQ %.4f (analytic %.4f)\n", before, after, wantDev);
		Check(std::fabs(before - 0.2) < 0.01 && std::fabs(dbfs(after / wantDev)) < 0.1, "fx: a bus EQ is applied to the device the bus feeds");
		a.BusFx(1)->Set(Params());
		a.RemoveSink("fxdev");
	}
	obs_remove_raw_audio_callback(0, OnFxMix, nullptr);
	for (obs_source_t *s : {mic, other, guest})
		obs_source_release(s);
}

void TestRemoveInput()
{
	obs_source_t *in[3] = {MakeInput(1), MakeInput(2), MakeInput(3)};
	{
		myobs::Switcher sw;
		for (int i = 0; i < 3; i++)
			sw.AddInput(in[i], "Input " + std::to_string(i + 1));
		sw.SetPreview(2);
		for (int i = 0; i < 100 && (sw.Program() != 0 || sw.Preview() != 2); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		Check(!sw.RemoveInput(0), "remove input: the input on air cannot be removed");
		Check(sw.RemoveInput(1), "remove input: an input off air is removed");
		Check(sw.InputCount() == 2 && sw.Program() == 0 && sw.Preview() == 1 && sw.InputName(1) == "Input 3",
		      "remove input: program and preview keep pointing at the same inputs");
	}
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* ---- fit of an input in the frame: fit / fill (cropped) / stretch, from the input's settings ---- */
void TestFitMode()
{
	obs_source_t *in = MakeInput(1);
	{
		myobs::Switcher sw;
		sw.AddInput(in, "Fit");
		obs_scene_t *scene = obs_scene_from_source(sw.InputScene(0));
		auto item = [scene, in]() {
			obs_sceneitem_t *found = nullptr;
			obs_scene_enum_items(
				scene,
				[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
					*static_cast<obs_sceneitem_t **>(p) = it;
					return false;
				},
				&found);
			(void)in;
			return found;
		};
		Check(item() && obs_sceneitem_get_bounds_type(item()) == OBS_BOUNDS_SCALE_INNER, "fit: a new input is fitted whole into the frame");
		auto set = [in](const char *mode) {
			obs_data_t *s = obs_source_get_settings(in);
			obs_data_set_string(s, myobs::Switcher::kFitKey, mode);
			obs_source_update(in, s);
			obs_data_release(s);
		};
		set("fill");
		sw.ApplyFit(0);
		Check(obs_sceneitem_get_bounds_type(item()) == OBS_BOUNDS_SCALE_OUTER && obs_sceneitem_get_bounds_crop(item()),
		      "fit: «fill» fills the frame and crops what is outside");
		set("stretch");
		sw.ApplyFit(0);
		Check(obs_sceneitem_get_bounds_type(item()) == OBS_BOUNDS_STRETCH && !obs_sceneitem_get_bounds_crop(item()),
		      "fit: «stretch» fills the frame out of proportion");
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		vec2 b;
		obs_sceneitem_get_bounds(item(), &b);
		Check((uint32_t)b.x == ovi.base_width && (uint32_t)b.y == ovi.base_height, "fit: the bounds are the whole canvas");
		set("fit");
		sw.ApplyFit(0);
		Check(obs_sceneitem_get_bounds_type(item()) == OBS_BOUNDS_SCALE_INNER, "fit: back to «fit»");
	}
	obs_source_release(in);
}

/* ---- multiview: Preview + Program + input tiles with tally borders, composed on the GPU ---- */

/* renders a source into a w x h RGBA picture (graphics context of the test thread) */
std::vector<uint8_t> ReadSource(obs_source_t *source, uint32_t w, uint32_t h, uint32_t &stride)
{
	std::vector<uint8_t> out;
	stride = w * 4;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_stagesurf_t *stage = gs_stagesurface_create(w, h, GS_RGBA);
	if (tr && stage && gs_texrender_begin(tr, w, h)) {
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		obs_source_video_render(source);
		gs_texrender_end(tr);
		gs_stage_texture(stage, gs_texrender_get_texture(tr));
		uint8_t *data = nullptr;
		uint32_t linesize = 0;
		if (gs_stagesurface_map(stage, &data, &linesize)) {
			stride = linesize;
			out.assign(data, data + (size_t)linesize * h);
			gs_stagesurface_unmap(stage);
		}
	}
	if (stage)
		gs_stagesurface_destroy(stage);
	if (tr)
		gs_texrender_destroy(tr);
	obs_leave_graphics();
	return out;
}

void TestMultiview()
{
	using MV = myobs::Multiview;
	/* layouts: 16:9 and 9:16, many inputs - everything inside the canvas, tiles of the project format */
	auto layoutOk = [](uint32_t w, uint32_t h, int n) {
		const MV::Layout l = MV::MakeLayout(w, h, n);
		if ((int)l.tiles.size() != n)
			return false;
		for (size_t i = 0; i < l.tiles.size(); i++) {
			const MV::Rect &r = l.tiles[i];
			if (r.x < 0 || r.y < l.preview.h || r.x + r.w > (int)w || r.y + r.h > (int)h || r.w <= 0)
				return false;
			if (std::abs(r.w * (int)h - r.h * (int)w) > (int)std::max(w, h)) /* same aspect as the canvas */
				return false;
			for (size_t k = 0; k < i; k++) {
				const MV::Rect &o = l.tiles[k];
				if (r.x < o.x + o.w && o.x < r.x + r.w && r.y < o.y + o.h && o.y < r.y + r.h)
					return false;
			}
		}
		return l.preview.w == (int)w / 2 && l.program.x == (int)w / 2 && l.preview.h == (int)h / 2;
	};
	Check(layoutOk(1920, 1080, 8) && layoutOk(1920, 1080, 24) && layoutOk(1920, 1080, 1),
	      "multiview: 16:9 layout - Preview and Program on top, tiles below, inside the canvas, no overlaps");
	Check(layoutOk(1080, 1920, 8) && layoutOk(1080, 1920, 11) && layoutOk(1080, 1920, 30),
	      "multiview: 9:16 layout - vertical tiles, inside the canvas, no overlaps");

	obs_source_t *in[3] = {MakeInput(1), MakeInput(2), MakeInput(3)};
	{
		myobs::Switcher sw;
		sw.AddInput(in[0], "Studio");
		sw.AddInput(in[1], "Guest");
		sw.AddInput(in[2], "Clip");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		sw.SetPreview(1);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		MV mv(&sw);
		Check(mv.Source() != nullptr, "multiview: source created");
		/* a name: a white bar */
		mv.SetLabel(MV::kProgram, 80, 20, std::vector<uint8_t>(80 * 20 * 4, 255));
		uint32_t cw = 0, ch = 0;
		MV::CanvasSize(kW, kH, cw, ch);
		const MV::Layout l = MV::MakeLayout(cw, ch, 3);
		uint32_t stride = 0;
		std::vector<uint8_t> px = ReadSource(mv.Source(), kW, kH, stride);
		Check(!px.empty(), "multiview: picture read back");
		if (px.empty()) {
			obs_source_release(in[0]);
			obs_source_release(in[1]);
			obs_source_release(in[2]);
			return;
		}
		auto at = [&](int x, int y, int c) { return (int)px[(size_t)y * stride + (size_t)x * 4 + c]; };
		auto bright = [&](const MV::Rect &r) { /* average of the middle of a cell */
			int sum = 0, cnt = 0;
			for (int y = r.y + r.h / 3; y < r.y + 2 * r.h / 3; y += 2)
				for (int x = r.x + r.w / 3; x < r.x + 2 * r.w / 3; x += 2) {
					sum += at(x, y, 0) + at(x, y, 1) + at(x, y, 2);
					cnt += 3;
				}
			return cnt ? sum / cnt : 0;
		};
		auto describe = [&](int x, int y) {
			return " (" + std::to_string(at(x, y, 0)) + "," + std::to_string(at(x, y, 1)) + "," + std::to_string(at(x, y, 2)) + ")";
		};
		const int pgB = bright(l.program), pvB = bright(l.preview), t0 = bright(l.tiles[0]), t2 = bright(l.tiles[2]);
		Check(pgB > 60, "multiview: Program shows the program picture (not black, " + std::to_string(pgB) + ")");
		Check(pvB > 60, "multiview: Preview shows the preview input (not black, " + std::to_string(pvB) + ")");
		Check(t0 > 60 && t2 > 60, "multiview: input tiles show their inputs (" + std::to_string(t0) + ", " + std::to_string(t2) + ")");
		const int gap = std::max(1, (int)ch / 540);
		auto border = [&](int i) { return std::make_pair(l.tiles[i].x + gap, l.tiles[i].y + l.tiles[i].h / 2); };
		auto [x0, y0] = border(0);
		auto [x1, y1] = border(1);
		auto [x2, y2] = border(2);
		Check(at(x0, y0, 0) > 170 && at(x0, y0, 1) < 90 && at(x0, y0, 2) < 90,
		      "multiview: the input on air has a red border" + describe(x0, y0));
		Check(at(x1, y1, 0) > 170 && at(x1, y1, 1) > 100 && at(x1, y1, 1) < 190 && at(x1, y1, 2) < 90,
		      "multiview: the input in Preview has an orange border" + describe(x1, y1));
		Check(at(x2, y2, 0) < 120, "multiview: other inputs have no tally border" + describe(x2, y2));
		const int px0 = l.program.x + gap, py0 = l.program.y + l.program.h / 2;
		Check(at(px0, py0, 0) > 170 && at(px0, py0, 1) < 90, "multiview: Program framed red" + describe(px0, py0));
		bool label = false;
		for (int y = l.program.y + l.program.h * 3 / 4; y < l.program.y + l.program.h && !label; y++)
			for (int x = l.program.x + l.program.w / 3; x < l.program.x + 2 * l.program.w / 3; x++)
				if (at(x, y, 0) > 240 && at(x, y, 1) > 240 && at(x, y, 2) > 240) {
					label = true;
					break;
				}
		Check(label, "multiview: the name is drawn at the bottom of its cell");
		/* tally follows the switch */
		sw.Cut(); /* Guest on air, Studio to Preview */
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		px = ReadSource(mv.Source(), kW, kH, stride);
		Check(!px.empty() && at(x1, y1, 0) > 170 && at(x1, y1, 1) < 90 && at(x0, y0, 1) > 100,
		      "multiview: after CUT the tally borders follow (new on-air red, old one orange)" + describe(x1, y1));
		const MV::Stats st = mv.GetStats();
		Check(st.composed >= 2 && st.width == cw, "multiview: composed " + std::to_string(st.composed) + " times");
	}
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* ---- Merge: a FADE with a zoom / move morph, frame-exact like FADE ---- */

void TestMerge()
{
	using K = myobs::Switcher::Event::Kind;
	/* 1. one Merge of 500 ms = 15 frames at 30 fps: the transition takes exactly 15 engine frames,
	 *    the output shows mixed frames only in between, then the incoming input clean */
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_codes.clear();
	}
	g_unreadable = 0;
	obs_source_t *in[2] = {MakeInput(1), MakeInput(2)};
	std::mutex m;
	uint64_t startFrame = 0, endFrame = 0;
	std::vector<float> levels;
	{
		myobs::Switcher sw;
		sw.SetEventCallback([&](const myobs::Switcher::Event &e) {
			std::lock_guard<std::mutex> lock(m);
			if (e.kind == K::FadeStart)
				startFrame = e.frame;
			if (e.kind == K::FadeEnd)
				endFrame = e.frame;
		});
		sw.AddInput(in[0], "A");
		sw.AddInput(in[1], "B");
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		video_scale_info conv = {};
		conv.format = VIDEO_FORMAT_I420;
		conv.width = kW;
		conv.height = kH;
		conv.range = VIDEO_RANGE_PARTIAL;
		conv.colorspace = VIDEO_CS_709;
		obs_add_raw_video_callback(&conv, OnFrame, nullptr);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		sw.SetPreview(1);
		sw.Merge(500);
		for (int i = 0; i < 100 && (sw.PendingRequests() || sw.Transitioning() || levels.empty()); i++) {
			const float l = sw.FadeLevel();
			if (l > 0.0f && (levels.empty() || levels.back() != l))
				levels.push_back(l);
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		while (sw.Transitioning())
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		obs_remove_raw_video_callback(OnFrame, nullptr);
		Check(sw.Program() == 1 && sw.Preview() == 0, "merge: B on air, A to preview (like FADE)");
	}
	for (obs_source_t *s : in)
		obs_source_release(s);
	std::vector<int> codes;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		codes = g_codes;
	}
	/* a Merge frame mixes elements of both pictures: ids other than 1 and 2 are mixed frames too */
	std::vector<int> seen;
	int mixedIds = 0;
	for (int c : codes) {
		const int id = c >> 12;
		if (id != 1 && id != 2) {
			mixedIds++;
			continue;
		}
		if (seen.empty() || seen.back() != id)
			seen.push_back(id);
	}
	const int mixed = g_unreadable.load() + mixedIds;
	std::printf("  merge 500 ms: engine frames %llu (expected 15), mixed output frames %d, levels sampled %zu, "
		    "clean sequence %zu ids\n",
		    (unsigned long long)(endFrame - startFrame), mixed, levels.size(), seen.size());
	Check(endFrame - startFrame == 15, "merge: 500 ms at 30 fps takes exactly 15 frames (frame-exact)");
	/* t = 0 is A itself, the last mixed frame is t = 14/15; the first and last steps can read clean */
	Check(mixed >= 8 && mixed <= 15, "merge: mixed frames only during the transition (8..15 of 15)");
	Check(seen == std::vector<int>({1, 2}), "merge: A, then B clean, nothing else");
	bool rising = true;
	for (size_t i = 1; i < levels.size(); i++)
		rising = rising && levels[i] > levels[i - 1];
	Check(rising && !levels.empty(), "merge: the morph advances every frame");

	/* 2. merges with clicks during them: queued, never lost, no old picture after a switch */
	RunSwitchScenario("merge + clicks", true, [](myobs::Switcher &sw, std::mt19937 &rng) {
		for (int i = 0; i < 10; i++) {
			sw.SetPreview((int)(rng() % 3));
			sw.Merge(400);
			std::this_thread::sleep_for(std::chrono::milliseconds(60 + rng() % 120));
			if (i % 3 == 0)
				sw.Cut();
			std::this_thread::sleep_for(std::chrono::milliseconds(150 + rng() % 300));
		}
	}, -15, true);
}

/* ---- stinger: a video with alpha over the switch, CUT at its cut point ---- */

/* frame code in the second strip (rows kH/9 .. 2kH/9), the first strip stays the input's */
int SecondCode(const uint8_t *y, int linesize)
{
	const int row = 3 * (int)kH / 18;
	int code = 0;
	for (int b = 0; b < 16; b++) {
		const int x = (2 * b + 1) * (int)kW / 32;
		const uint8_t v = y[(size_t)row * linesize + x];
		if (v > 60 && v < 190)
			return -1; /* grey: no stinger frame there */
		if (v > 126)
			code |= 1 << b;
	}
	return code;
}

std::mutex g_pairMutex;
std::vector<std::pair<int, int>> g_pairs; /* (input code, stinger code or -1) per output frame */

void OnFramePair(void *, video_data *frame)
{
	const int y = kH / 18;
	int code = 0;
	for (int b = 0; b < 16; b++) {
		const int x = (2 * b + 1) * (int)kW / 32;
		const uint8_t v = frame->data[0][(size_t)y * frame->linesize[0] + x];
		if (v > 60 && v < 190) {
			code = -1;
			break;
		}
		if (v > 126)
			code |= 1 << b;
	}
	const int st = SecondCode(frame->data[0], (int)frame->linesize[0]);
	std::lock_guard<std::mutex> lock(g_pairMutex);
	g_pairs.push_back({code, st});
}

/* Writes a stinger: `frames` RGBA frames at 30 fps, transparent except the second strip, which
 * carries the code 0xA000 | frame; sound: a constant level (0 = none). Tries the containers and
 * codecs an FFmpeg build has: rawvideo RGBA in NUT / Matroska, or ProRes 4444 in MOV (prores = true). */
bool MakeStinger(const std::string &path, int frames, float level, bool prores, std::string &how)
{
	os_unlink(path.c_str());
	const char *fmtName = prores ? "mov" : nullptr;
	const AVOutputFormat *ofmt = nullptr;
	if (prores)
		ofmt = av_guess_format("mov", nullptr, nullptr);
	else
		for (const char *n : {"nut", "matroska"})
			if ((ofmt = av_guess_format(n, nullptr, nullptr)) != nullptr) {
				fmtName = n;
				break;
			}
	const AVCodec *vc = prores ? avcodec_find_encoder_by_name("prores_ks") : avcodec_find_encoder(AV_CODEC_ID_RAWVIDEO);
	const AVCodec *ac = level > 0 ? avcodec_find_encoder(AV_CODEC_ID_PCM_S16LE) : nullptr;
	if (!ofmt || !vc || (level > 0 && !ac)) {
		how = std::string("not available: ") + (!ofmt ? "container " : "") + (!vc ? "video encoder " : "") +
		      (level > 0 && !ac ? "pcm encoder" : "");
		return false;
	}
	how = std::string(fmtName) + " / " + vc->name + (ac ? std::string(" + ") + ac->name : "");
	AVFormatContext *oc = nullptr;
	if (avformat_alloc_output_context2(&oc, ofmt, nullptr, path.c_str()) < 0)
		return false;
	AVStream *vs = avformat_new_stream(oc, nullptr);
	AVCodecContext *v = avcodec_alloc_context3(vc);
	v->width = kW;
	v->height = kH;
	v->time_base = {1, 30};
	v->framerate = {30, 1};
	v->pix_fmt = prores ? AV_PIX_FMT_YUVA444P10LE : AV_PIX_FMT_RGBA;
	if (prores) {
		av_opt_set(v->priv_data, "profile", "4444", 0);
		av_opt_set_int(v->priv_data, "alpha_bits", 16, 0);
	}
	if (oc->oformat->flags & AVFMT_GLOBALHEADER)
		v->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	bool ok = avcodec_open2(v, vc, nullptr) >= 0;
	if (ok) {
		avcodec_parameters_from_context(vs->codecpar, v);
		vs->time_base = v->time_base;
	}
	AVStream *as = nullptr;
	AVCodecContext *a = nullptr;
	if (ok && ac) {
		as = avformat_new_stream(oc, nullptr);
		a = avcodec_alloc_context3(ac);
		a->sample_rate = 48000;
		a->sample_fmt = AV_SAMPLE_FMT_S16;
		AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
		av_channel_layout_copy(&a->ch_layout, &stereo);
		a->time_base = {1, 48000};
		if (oc->oformat->flags & AVFMT_GLOBALHEADER)
			a->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
		ok = avcodec_open2(a, ac, nullptr) >= 0;
		if (ok) {
			avcodec_parameters_from_context(as->codecpar, a);
			as->time_base = a->time_base;
		}
	}
	ok = ok && avio_open(&oc->pb, path.c_str(), AVIO_FLAG_WRITE) >= 0 && avformat_write_header(oc, nullptr) >= 0;
	AVPacket *pkt = av_packet_alloc();
	auto drain = [&](AVCodecContext *ctx, AVStream *st) {
		while (avcodec_receive_packet(ctx, pkt) >= 0) {
			av_packet_rescale_ts(pkt, ctx->time_base, st->time_base);
			pkt->stream_index = st->index;
			av_interleaved_write_frame(oc, pkt);
		}
	};
	AVFrame *f = av_frame_alloc();
	SwsContext *sws = nullptr;
	const int strip = kH / 9, bw = kW / 16;
	std::vector<uint8_t> rgba((size_t)kW * kH * 4);
	for (int i = 0; ok && i < frames; i++) {
		std::fill(rgba.begin(), rgba.end(), 0);
		const uint32_t code = 0xA000u | (uint32_t)i;
		for (int yy = strip; yy < 2 * strip; yy++)
			for (int x = 0; x < (int)kW; x++) {
				uint8_t *px = &rgba[((size_t)yy * kW + x) * 4];
				const uint8_t val = ((code >> std::min(15, x / bw)) & 1) ? 255 : 0;
				px[0] = px[1] = px[2] = val;
				px[3] = 255;
			}
		f->format = v->pix_fmt;
		f->width = kW;
		f->height = kH;
		av_frame_get_buffer(f, 0);
		if (prores) {
			sws = sws_getCachedContext(sws, kW, kH, AV_PIX_FMT_RGBA, kW, kH, AV_PIX_FMT_YUVA444P10LE, SWS_POINT,
						   nullptr, nullptr, nullptr);
			const uint8_t *src[4] = {rgba.data(), nullptr, nullptr, nullptr};
			int stride[4] = {(int)kW * 4, 0, 0, 0};
			sws_scale(sws, src, stride, 0, kH, f->data, f->linesize);
		} else {
			for (uint32_t yy = 0; yy < kH; yy++)
				std::memcpy(f->data[0] + (size_t)yy * f->linesize[0], &rgba[(size_t)yy * kW * 4], kW * 4);
		}
		f->pts = i;
		if (avcodec_send_frame(v, f) >= 0)
			drain(v, vs);
		av_frame_unref(f);
	}
	if (ok && a) { /* the sound: as long as the picture */
		const int total = frames * 48000 / 30;
		const int16_t sample = (int16_t)(level * 32767.0f);
		for (int done = 0; done < total;) {
			const int n = std::min(1024, total - done);
			f->format = AV_SAMPLE_FMT_S16;
			f->nb_samples = n;
			AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
			av_channel_layout_copy(&f->ch_layout, &stereo);
			f->sample_rate = 48000;
			av_frame_get_buffer(f, 0);
			auto *d = (int16_t *)f->data[0];
			for (int k = 0; k < n * 2; k++)
				d[k] = sample;
			f->pts = done;
			if (avcodec_send_frame(a, f) >= 0)
				drain(a, as);
			av_frame_unref(f);
			done += n;
		}
		avcodec_send_frame(a, nullptr);
		drain(a, as);
	}
	if (ok) {
		avcodec_send_frame(v, nullptr);
		drain(v, vs);
		av_write_trailer(oc);
	}
	sws_freeContext(sws);
	av_frame_free(&f);
	av_packet_free(&pkt);
	avcodec_free_context(&v);
	avcodec_free_context(&a);
	if (oc->pb)
		avio_closep(&oc->pb);
	avformat_free_context(oc);
	return ok && os_file_exists(path.c_str());
}

void TestStinger()
{
	using K = myobs::Switcher::Event::Kind;
	constexpr int kFrames = 45; /* 1.5 s at 30 fps */
	constexpr int kCutFrame = 20;
	char *dir = os_get_executable_path_ptr("");
	const std::string path = std::string(dir ? dir : "") + "myobs-test-stinger.nut";
	bfree(dir);
	std::string how;
	const bool made = MakeStinger(path, kFrames, 0.25f, false, how);
	std::printf("  stinger file %s (%s)\n", path.c_str(), how.c_str());
	Check(made, "stinger: test file written (" + how + ")");
	if (!made)
		return;
	std::string error;
	auto clip = myobs::LoadStinger(path, kW, kH, 48000, 30.0, &error);
	Check(clip && (int)clip->frames.size() == kFrames && clip->alpha, "stinger: decoded with alpha, every frame (" +
	      std::to_string(clip ? clip->frames.size() : 0) + " frames)" + (error.empty() ? "" : ", " + error));
	Check(clip && clip->audio[0].size() >= 70000, "stinger: its sound decoded (" +
	      std::to_string(clip ? clip->audio[0].size() : 0) + " samples)");
	if (!clip || clip->frames.empty())
		return;
	/* ProRes 4444 in MOV (alpha through the real codec), when the FFmpeg build can write it */
	{
		const std::string prores = path.substr(0, path.size() - 4) + ".mov";
		std::string how2;
		if (MakeStinger(prores, 6, 0.0f, true, how2)) {
			auto p = myobs::LoadStinger(prores, kW, kH, 48000, 30.0, nullptr);
			bool codes = p && p->frames.size() == 6;
			for (size_t i = 0; codes && i < p->frames.size(); i++) { /* code strip opaque, the rest transparent */
				const uint8_t *px = p->frames[i].data();
				const size_t row = 3 * kH / 18, top = kH / 18;
				codes = px[(row * kW + kW / 64) * 4 + 3] > 250 && px[(top * kW + kW / 64) * 4 + 3] < 5;
			}
			Check(codes && p->alpha, "stinger: ProRes 4444 with alpha decoded (" + how2 + ")");
		} else {
			std::printf("  ProRes 4444 test skipped: %s\n", how2.c_str());
		}
		os_unlink(prores.c_str());
	}

	{
		std::lock_guard<std::mutex> lock(g_pairMutex);
		g_pairs.clear();
	}
	obs_source_t *in[2] = {MakeInput(1), MakeInput(2)};
	std::mutex m;
	uint64_t startFrame = 0, cutFrame = 0, endFrame = 0;
	obs_add_raw_audio_callback(0, nullptr, OnAudio, nullptr);
	double during = 0.0, after = 1.0;
	{
		myobs::Switcher sw;
		sw.SetEventCallback([&](const myobs::Switcher::Event &e) {
			std::lock_guard<std::mutex> lock(m);
			if (e.kind == K::StingerStart)
				startFrame = e.frame;
			if (e.kind == K::Cut && startFrame && !cutFrame)
				cutFrame = e.frame;
			if (e.kind == K::StingerEnd)
				endFrame = e.frame;
		});
		sw.AddInput(in[0], "A");
		sw.AddInput(in[1], "B");
		sw.SetStinger(0, clip, kCutFrame * 1000 / 30 + 1, true);
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		video_scale_info conv = {};
		conv.format = VIDEO_FORMAT_I420;
		conv.width = kW;
		conv.height = kH;
		conv.range = VIDEO_RANGE_PARTIAL;
		conv.colorspace = VIDEO_CS_709;
		obs_add_raw_video_callback(&conv, OnFramePair, nullptr);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		sw.SetPreview(1);
		sw.Stinger(0);
		sw.Cut(); /* a click during the stinger waits for its end */
		std::this_thread::sleep_for(std::chrono::milliseconds(900));
		during = LevelNow(0.4);
		while (sw.Transitioning())
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		std::this_thread::sleep_for(std::chrono::milliseconds(1200));
		after = LevelNow(0.4);
		obs_remove_raw_video_callback(OnFramePair, nullptr);
		Check(sw.Program() == 0, "stinger: the click during the stinger ran after it (A back on air)");
		/* a slot without a clip does a CUT */
		sw.SetPreview(1);
		sw.Stinger(1);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		Check(sw.Program() == 1, "stinger: an empty stinger slot cuts");
	}
	obs_remove_raw_audio_callback(0, OnAudio, nullptr);
	for (obs_source_t *s : in)
		obs_source_release(s);
	os_unlink(path.c_str());

	std::vector<std::pair<int, int>> pairs;
	{
		std::lock_guard<std::mutex> lock(g_pairMutex);
		pairs = g_pairs;
	}
	int stingerFrames = 0, wrongSide = 0, outOfOrder = 0, unreadable = 0, last = -1;
	std::vector<bool> shown(kFrames, false);
	for (auto &[code, st] : pairs) {
		if (st < 0 || (st >> 12) != 0xA)
			continue;
		const int f = st & 0xFFF;
		stingerFrames++;
		if (f < kFrames)
			shown[f] = true;
		if (f <= last)
			outOfOrder++;
		last = f;
		if (code < 0) {
			unreadable++;
			continue;
		}
		const int id = code >> 12;
		if ((f < kCutFrame && id != 1) || (f >= kCutFrame && id != 2))
			wrongSide++;
	}
	int distinct = 0;
	for (bool b : shown)
		distinct += b;
	std::printf("  stinger: engine frames start->cut %llu, start->end %llu; output frames with the stinger %d "
		    "(distinct %d of %d), cut on the wrong side %d, out of order %d, input unreadable %d; sound during "
		    "%.3f, after %.3f\n",
		    (unsigned long long)(cutFrame - startFrame), (unsigned long long)(endFrame - startFrame), stingerFrames,
		    distinct, kFrames, wrongSide, outOfOrder, unreadable, during, after);
	Check(cutFrame - startFrame == kCutFrame, "stinger: the CUT runs on the cut point's frame (frame-exact)");
	Check(endFrame - startFrame == kFrames, "stinger: it lasts exactly its frames");
	Check(distinct >= kFrames - 2 && outOfOrder == 0, "stinger: its frames are drawn on top, in order");
	Check(wrongSide == 0 && unreadable == 0,
	      "stinger: under frame N < cut the old input, from the cut frame on the new one (frame codes)");
	Check(during > 0.2 && during < 0.3, "stinger: its sound plays into Мастер-стрим");
	Check(std::fabs(after) < 0.02, "stinger: its sound stops with it");
}

/* ---- trigger «что отправить гостю»: the call's return picture and sound ---- */

void TestGuestFeed()
{
	using A = myobs::TriggerAction;
	if (!obs_source_get_display_name(myobs::kCallSourceId)) {
		Check(false, "guest feed: call input registered");
		return;
	}
	obs_data_t *cs = obs_data_create();
	obs_data_set_string(cs, "stream_id", "myobstestfeed");
	obs_source_t *call = obs_source_create_private(myobs::kCallSourceId, "call", cs);
	obs_data_release(cs);
	obs_source_t *studio = MakeInput(1);
	obs_source_t *cam = MakeInput(3);
	{
		myobs::Switcher sw;
		sw.AddInput(studio, "Studio"); /* on air */
		sw.AddInput(cam, "Camera");
		sw.AddInput(call, "Guest");
		std::this_thread::sleep_for(std::chrono::milliseconds(400)); /* the studio is on air before the triggers */
		myobs::Calls &calls = myobs::Calls::Get();
		calls.Attach(call, &sw.Audio());
		calls.SetReturn(call, {true});
		const std::string sink = myobs::Calls::SinkId(call);
		std::atomic<int> handled{0};
		sw.SetGuestHandler([&](int index, const A &) {
			if (index == 2)
				handled++;
		});
		/* studio's triggers: on air -> the guest sees the preview and hears bus A only */
		myobs::Trigger t{myobs::TriggerEvent::OnAir, {}};
		A a;
		a.kind = A::Kind::SendToGuest;
		a.target = call;
		a.guestVideo = myobs::ReturnVideo::Preview;
		a.guestBus = 1;
		t.actions.push_back(a);
		A b = a; /* off air -> one input (the camera), no sound */
		b.guestVideo = myobs::ReturnVideo::Input;
		b.guestInput = cam;
		b.guestBus = myobs::kGuestBusNone;
		sw.SetTriggers(0, {t, myobs::Trigger{myobs::TriggerEvent::OffAir, {b}}});
		sw.Audio().SetBusToSink(0, sink, true);
		/* the triggers run on an engine tick: wait for the handler (called after the feed was applied), not a time */
		auto waitHandled = [&](int n) {
			for (int i = 0; i < 1000 && handled.load() < n; i++)
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			return handled.load() >= n;
		};
		sw.FireInputTriggers(0, myobs::TriggerEvent::OnAir);
		const bool first = waitHandled(1);
		myobs::CallReturn r = calls.Return(call);
		std::printf("  guest feed: handled %d, picture %s, video %d\n", handled.load(),
			    myobs::Calls::ReturnVideoName(r.source).c_str(), (int)r.video);
		Check(first && handled == 1 && r.source == myobs::ReturnVideo::Preview && r.video,
		      "guest feed: trigger sets the return picture (preview)");
		Check(!sw.Audio().BusToSink(0, sink) && sw.Audio().BusToSink(1, sink) && calls.ReturnBuses(call) == 0x2,
		      "guest feed: trigger sets the return sound (only bus A)");
		sw.FireInputTriggers(0, myobs::TriggerEvent::OffAir);
		const bool second = waitHandled(2);
		r = calls.Return(call);
		Check(second && r.source == myobs::ReturnVideo::Input && r.input == cam && calls.ReturnBuses(call) == 0,
		      "guest feed: second trigger - one input, no sound");
		Check(obs_source_active(cam), "guest feed: the input sent to the guest (not on air) is kept running");
		/* what the return picture draws: the resolver gives the input; the program by default */
		calls.SetFeedResolver(nullptr);
		obs_source_t *p = calls.ResolveFeed(myobs::ReturnVideo::Program, nullptr);
		Check(p != nullptr, "guest feed: the program picture is there for the return");
		obs_source_release(p);
		calls.SetReturn(call, {false});
		Check(!obs_source_active(cam), "guest feed: picture off - the input is let go");
		calls.Detach(call);
	}
	obs_source_release(cam);
	obs_source_release(studio);
	obs_source_release(call);
}

/* ---- browser input (obs-browser, CEF): a page with a colour, rendered ---- */

void TestBrowser()
{
	if (!obs_source_get_display_name("browser_source")) {
		Check(false, "browser input registered (obs-browser)");
		return;
	}
	Check(true, "browser input registered (obs-browser)");
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "url",
			    "data:text/html,<html><body style='margin:0;background:rgb(255,0,0)'></body></html>");
	obs_data_set_int(s, "width", kW);
	obs_data_set_int(s, "height", kH);
	obs_data_set_bool(s, "fps_custom", true);
	obs_data_set_int(s, "fps", 30);
	obs_data_set_bool(s, "reroute_audio", true);
	obs_data_set_string(s, "css", "body { background-color: rgb(0, 0, 255) !important; }");
	obs_source_t *b = obs_source_create_private("browser_source", "browser", s);
	obs_data_release(s);
	{
		myobs::Switcher sw;
		sw.AddInput(b, "Web");
		/* the first page can take seconds (the browser process starts) */
		uint32_t stride = 0;
		std::vector<uint8_t> px;
		bool blue = false;
		for (int i = 0; i < 60 && !blue; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
			px = ReadSource(b, kW, kH, stride);
			if (px.empty())
				continue;
			const uint8_t *c = &px[(size_t)(kH / 2) * stride + (kW / 2) * 4];
			blue = c[2] > 200 && c[0] < 60 && c[1] < 60;
			if (i % 10 == 9)
				std::printf("  browser: centre pixel %u %u %u %u after %d s\n", c[0], c[1], c[2], c[3], (i + 1) / 2);
		}
		Check(blue, "browser input renders the page with the custom CSS (blue)");
		Check(myobs::SourceHasAudio(b), "browser input sound goes through the router (reroute_audio)");
	}
	obs_source_release(b);
}

void TestSwitcher()
{
	/* 1. Steady CUTs: one every 4-8 frames. */
	RunSwitchScenario("cut steady", false, [](myobs::Switcher &sw, std::mt19937 &rng) {
		for (int i = 0; i < 40; i++) {
			sw.SetPreview((int)(rng() % 3));
			sw.Cut();
			std::this_thread::sleep_for(std::chrono::milliseconds(130 + rng() % 140));
		}
	}, 41 /* + the first input taken to program at start */);
	/* 2. Chaos: bursts of clicks faster than frames. */
	RunSwitchScenario("cut chaos", false, [](myobs::Switcher &sw, std::mt19937 &rng) {
		for (int i = 0; i < 80; i++) {
			sw.SetPreview((int)(rng() % 3));
			sw.Cut();
			std::this_thread::sleep_for(std::chrono::milliseconds(rng() % 40));
		}
	}, 81);
	/* 3. Fades with clicks during the fade: they wait for the fade end, the last one wins. */
	RunSwitchScenario("fade + clicks", true, [](myobs::Switcher &sw, std::mt19937 &rng) {
		for (int i = 0; i < 12; i++) {
			sw.SetPreview((int)(rng() % 3));
			sw.Fade(300);
			std::this_thread::sleep_for(std::chrono::milliseconds(60 + rng() % 120));
			if (i % 3 == 0)
				sw.Cut(); /* during the fade */
			std::this_thread::sleep_for(std::chrono::milliseconds(150 + rng() % 300));
		}
	}, -17);

	/* 4. «the last click wins»: during a long FADE three takes are clicked - only the last one runs,
	 * right after the fade, with its own transition */
	{
		obs_source_t *in[3] = {MakeInput(1), MakeInput(2), MakeInput(3)};
		myobs::Switcher sw;
		std::vector<std::pair<int, int>> runs; /* (kind: 0 cut, 1 fade start), program after */
		std::mutex m;
		sw.SetEventCallback([&](const myobs::Switcher::Event &e) {
			using K = myobs::Switcher::Event::Kind;
			std::lock_guard<std::mutex> lock(m);
			if (e.kind == K::Cut)
				runs.push_back({0, e.program});
			else if (e.kind == K::FadeStart)
				runs.push_back({1, e.preview});
		});
		for (int i = 0; i < 3; i++)
			sw.AddInput(in[i], "Input " + std::to_string(i + 1));
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		{
			std::lock_guard<std::mutex> lock(m);
			runs.clear();
		}
		sw.SetPreview(1);
		sw.Fade(1000);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		sw.Take(2, {myobs::Switcher::TakeKind::Cut, 0});
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		sw.Take(0, {myobs::Switcher::TakeKind::Cut, 0});
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		sw.Take(2, {myobs::Switcher::TakeKind::Fade, 300});
		for (int i = 0; i < 200 && (sw.PendingRequests() || sw.Transitioning()); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		std::lock_guard<std::mutex> lock(m);
		std::printf("  last click wins: %zu on-air changes, program %d\n", runs.size(), sw.Program());
		Check(runs.size() == 2 && runs[1].first == 1 && sw.Program() == 2,
		      "switcher: clicks during a transition - the last one wins (only it runs after the fade, with its FADE)");
		for (obs_source_t *s : in)
			obs_source_release(s);
	}
}

/* ---- titles and timers (titles.hpp): the «Титр» input renders with alpha; its timer counts on the
 * engine's frame clock and fires «timer at zero» / «N seconds left» on the exact tick ---- */

/* a source rendered like a screen does, as RGBA (premultiplied) kW x kH */
std::vector<uint8_t> RenderRGBA(obs_source_t *source)
{
	std::vector<uint8_t> out;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_stagesurf_t *stage = gs_stagesurface_create(kW, kH, GS_RGBA);
	if (tr && stage && gs_texrender_begin(tr, kW, kH)) {
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)kW, 0.0f, (float)kH, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(source);
		gs_blend_state_pop();
		gs_texrender_end(tr);
		gs_stage_texture(stage, gs_texrender_get_texture(tr));
		uint8_t *data = nullptr;
		uint32_t linesize = 0;
		if (gs_stagesurface_map(stage, &data, &linesize)) {
			out.resize((size_t)kW * kH * 4);
			for (uint32_t y = 0; y < kH; y++)
				std::memcpy(&out[(size_t)y * kW * 4], data + (size_t)y * linesize, (size_t)kW * 4);
			gs_stagesurface_unmap(stage);
		}
	}
	if (stage)
		gs_stagesurface_destroy(stage);
	if (tr)
		gs_texrender_destroy(tr);
	obs_leave_graphics();
	return out;
}

const uint8_t *Px(const std::vector<uint8_t> &img, int x, int y)
{
	static const uint8_t none[4] = {};
	if (img.empty() || x < 0 || y < 0 || x >= (int)kW || y >= (int)kH)
		return none;
	return &img[((size_t)y * kW + x) * 4];
}

obs_source_t *MakeTitle(const char *tpl, const char *title, const char *subtitle, const std::function<void(obs_data_t *)> &more = {})
{
	obs_data_t *s = obs_data_create();
	myobs::ApplyTitleTemplate(s, tpl);
	obs_data_set_string(s, "title", title);
	obs_data_set_string(s, "subtitle", subtitle);
	if (more)
		more(s);
	obs_source_t *src = obs_source_create_private(myobs::kTitleSourceId, title, s);
	obs_data_release(s);
	return src;
}

void TestTitles()
{
	myobs::LoadPlugins({"obs-text", "text-freetype2"});
	myobs::RegisterTitleSource();
	const std::string module = myobs::TitleTextModule();
	std::printf("  titles: text module %s\n", module.empty() ? "NONE" : module.c_str());
	Check(!module.empty(), "titles: a text module (obs-text / text-freetype2) draws the title texts");
	Check(obs_source_get_display_name(myobs::kTitleSourceId) != nullptr, "titles: «Титр» input registered (myobs_title)");

	/* a lower third, no animation: box (dark, opaque - new titles), red accent bar, white text, the rest clear */
	obs_source_t *title = MakeTitle("lower_modern", "MyOBS Title", "Lower third", [](obs_data_t *s) {
		obs_data_set_int(s, "anim_in", 0);
		obs_data_set_int(s, "anim_out", 0);
	});
	const int left = (int)(kW * 0.05), bottom = (int)(kH * 0.95);
	/* the text sources are made on the title's first ticks (graphics thread): a loaded CI machine can
	 * take a while for those (seen: more than 3 s on a busy runner); the picture is read again until the
	 * text is there (at most 9 s) */
	std::vector<uint8_t> img;
	int boxPx = 0, textPx = 0, maxX = 0, waited = 0;
	for (int attempt = 0; attempt < 30; attempt++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(attempt ? 300 : 400)); /* ticks: texts and layout */
		waited += attempt ? 300 : 400;
		img = RenderRGBA(title);
		if (img.empty())
			continue;
		boxPx = textPx = maxX = 0;
		for (int y = (int)(kH * 0.6); y < bottom; y++)
			for (int x = left; x < (int)kW; x++) {
				const uint8_t *p = Px(img, x, y);
				if (p[3] >= 250 && p[0] < 60 && p[1] < 60)
					boxPx++, maxX = std::max(maxX, x);
				if (p[3] > 240 && p[0] > 200 && p[1] > 200 && p[2] > 200)
					textPx++;
			}
		if (module.empty() || textPx > 60)
			break;
	}
	Check(!img.empty(), "titles: the title renders");
	if (img.empty())
		return;
	const uint8_t *corner = Px(img, kW - 10, 10);
	Check(corner[3] == 0, "titles: outside the plate the picture is transparent (alpha 0)");
	const uint8_t *accent = Px(img, left + 1, bottom - 3);
	std::printf("  accent pixel RGBA %d %d %d %d\n", accent[0], accent[1], accent[2], accent[3]);
	Check(accent[3] > 240 && accent[0] > 180 && accent[1] < 90, "titles: the accent bar is solid red");
	std::printf("  box pixels %d (to x %d), text pixels %d, after %d ms\n", boxPx, maxX, textPx, waited);
	Check(boxPx > 500, "titles: a new title's box is opaque (alpha 100 %) and dark");
	Check(module.empty() || textPx > 60, "titles: the title text is drawn (white, opaque)");
	Check(maxX > left + 60 && maxX < (int)kW - 10, "titles: the box is as wide as its text (not the whole width)");

	/* over a program: the overlay shows the plate, the program picture stays readable around it */
	{
		myobs::Switcher sw;
		obs_source_t *cam = MakeInput(1);
		sw.AddInput(cam, "camera");
		const int ti = sw.AddInput(title, "title");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		sw.OverlayShow(0, ti);
		std::this_thread::sleep_for(std::chrono::milliseconds(900));
		obs_source_t *program = obs_get_output_source(0);
		const int code = program ? RenderedCode(program) : -2;
		const std::vector<uint8_t> over = program ? RenderRGBA(program) : std::vector<uint8_t>();
		if (program)
			obs_source_release(program);
		Check(code >= 0 && (code >> 12) == 1, "titles: over the program the camera stays readable (alpha)");
		const uint8_t *a = Px(over, left + 1, bottom - 3);
		Check(a[0] > 180 && a[1] < 90, "titles: the plate is on the program picture");
		Check(obs_source_active(title), "titles: the title in an overlay is active (animations run)");
		sw.OverlayHide(0);
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		obs_source_release(cam);
	}

	/* in animation: a slow fade (2 s) starts when the title goes on air */
	{
		obs_data_t *s = obs_source_get_settings(title);
		obs_data_set_int(s, "anim_in", 1);
		obs_data_set_int(s, "anim_out", 1);
		obs_data_set_int(s, "anim_ms", 2000);
		obs_source_update(title, s);
		obs_data_release(s);
		myobs::Switcher sw;
		obs_source_t *cam = MakeInput(2);
		sw.AddInput(cam, "camera");
		const int ti = sw.AddInput(title, "title");
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		sw.OverlayShow(0, ti); /* the overlay channel's own fade is 0.5 s */
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		const int early = Px(RenderRGBA(title), left + 1, bottom - 3)[3];
		std::this_thread::sleep_for(std::chrono::milliseconds(2300));
		const int late = Px(RenderRGBA(title), left + 1, bottom - 3)[3];
		std::printf("  fade in: alpha %d after 0.4 s, %d after 2.7 s\n", early, late);
		Check(early < 200 && late > 240, "titles: the in animation (fade 2 s) plays when it goes on air");
		/* hide: the title plays its out animation, then the channel goes */
		sw.OverlayHide(0);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		Check(sw.OverlayDrawn(0) && !sw.OverlayOnAir(0), "titles: overlay off - the title plays its out animation first");
		std::this_thread::sleep_for(std::chrono::milliseconds(2500));
		Check(!sw.OverlayDrawn(0), "titles: after its out animation the overlay channel is empty");
		obs_source_release(cam);
	}
	obs_source_release(title);
}

/* the box: its opacity, the gradient (type, direction, centre), placing by dragging. A box 800 x 200
 * (1080-line units) without texts in the middle of the canvas, no accent, no rounding. */
void TestTitleBackground()
{
	auto make = [](const std::function<void(obs_data_t *)> &more) {
		return MakeTitle("lower_modern", "", "", [&](obs_data_t *s) {
			obs_data_set_int(s, "anim_in", 0);
			obs_data_set_int(s, "anim_out", 0);
			obs_data_set_int(s, "position", 3);
			obs_data_set_bool(s, "accent", false);
			obs_data_set_int(s, "box_radius", 0);
			obs_data_set_int(s, "box_width", 800);
			obs_data_set_int(s, "box_padding", 100);
			if (more)
				more(s);
		});
	};
	struct Shot {
		std::vector<uint8_t> img;
		float x = 0, y = 0, w = 0, h = 0;
	};
	auto shoot = [](obs_source_t *t) {
		Shot r;
		for (int i = 0; i < 10; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			myobs::TitleBoxRect(t, r.x, r.y, r.w, r.h);
			if (r.w > 50 && r.h > 20)
				break;
		}
		r.img = RenderRGBA(t);
		return r;
	};
	/* at (fx, fy) of the box, 0..1 */
	auto at = [](const Shot &s, float fx, float fy) { return Px(s.img, (int)(s.x + fx * s.w), (int)(s.y + fy * s.h)); };
	auto luma = [](const uint8_t *p) { return (p[0] + p[1] + p[2]) / 3; };

	/* new titles: the background is opaque */
	{
		obs_source_t *t = make({});
		const Shot s = shoot(t);
		std::printf("  box %.0f,%.0f %.0fx%.0f; alpha in the box %d\n", s.x, s.y, s.w, s.h, at(s, 0.5f, 0.5f)[3]);
		Check(s.w > 100 && at(s, 0.5f, 0.5f)[3] == 255 && at(s, 0.1f, 0.2f)[3] == 255,
		      "title box: a new title's background is opaque (alpha 255)");
		obs_source_release(t);
	}
	/* opacity 100 % / 50 % of the box colour */
	for (int pct : {100, 50}) {
		obs_source_t *t = make([pct](obs_data_t *s) {
			const uint32_t a = (uint32_t)std::lround(pct * 255.0 / 100.0);
			obs_data_set_int(s, "box_color", (long long)((a << 24) | 0x00FFFFFFu));
		});
		const Shot s = shoot(t);
		const uint8_t *p = at(s, 0.5f, 0.5f);
		std::printf("  box colour opacity %d %%: RGBA %d %d %d %d\n", pct, p[0], p[1], p[2], p[3]);
		if (pct == 100)
			Check(p[3] == 255 && p[0] >= 250, "title box: opacity 100 % - the pixels are opaque");
		else
			Check(p[3] >= 120 && p[3] <= 136 && std::abs((int)p[0] - (int)p[3]) <= 3,
			      "title box: opacity 50 % - the pixels are half transparent (premultiplied)");
		obs_source_release(t);
	}
	/* linear gradient black -> white: 0° left to right, 90° bottom to top */
	auto linear = [&](float angle) {
		return make([angle](obs_data_t *s) {
			obs_data_set_bool(s, "box_gradient", true);
			myobs::TitleGradient g;
			g.type = myobs::GradientType::Linear;
			g.angle = angle;
			g.stops = {{0.0f, 0xFF000000}, {1.0f, 0xFFFFFFFF}};
			myobs::WriteTitleGradient(s, g);
		});
	};
	{
		obs_source_t *t = linear(0.0f);
		const Shot s = shoot(t);
		const int l = luma(at(s, 0.1f, 0.5f)), m = luma(at(s, 0.5f, 0.5f)), r = luma(at(s, 0.9f, 0.5f));
		const int top = luma(at(s, 0.5f, 0.15f)), bottom = luma(at(s, 0.5f, 0.85f));
		std::printf("  linear 0°: left %d, middle %d, right %d; top %d, bottom %d; alpha %d\n", l, m, r, top, bottom, at(s, 0.5f, 0.5f)[3]);
		Check(l < m - 60 && m < r - 60 && std::abs(top - bottom) <= 3 && std::abs(m - 128) <= 12,
		      "title gradient: linear 0° goes left (dark) to right (light), the same top to bottom");
		Check(at(s, 0.1f, 0.5f)[3] == 255 && at(s, 0.9f, 0.5f)[3] == 255, "title gradient: opaque stops stay opaque (dithering keeps alpha)");
		obs_source_release(t);
	}
	/* dithering: a gentle gradient (8 code values over the box) has no flat bands of one value */
	{
		obs_source_t *t = make([](obs_data_t *s) {
			obs_data_set_bool(s, "box_gradient", true);
			myobs::TitleGradient g;
			g.stops = {{0.0f, 0xFF404040}, {1.0f, 0xFF484848}};
			myobs::WriteTitleGradient(s, g);
		});
		const Shot s = shoot(t);
		int maxRun = 0, run = 0, last = -1, lo = 255, hi = 0;
		const int y = (int)(s.y + s.h * 0.5f);
		for (int x = (int)s.x + 2; x < (int)(s.x + s.w) - 2; x++) {
			const int v = Px(s.img, x, y)[0];
			run = v == last ? run + 1 : 1;
			last = v;
			maxRun = std::max(maxRun, run);
			lo = std::min(lo, v);
			hi = std::max(hi, v);
		}
		std::printf("  dithering: values %d..%d, longest run of one value %d px over %.0f px (bands would be ~%.0f)\n", lo, hi, maxRun, s.w, s.w / 8);
		Check(lo >= 0x3E && hi <= 0x4A && maxRun < s.w / 16, "title gradient: dithered - no flat bands in a gentle gradient");
		obs_source_release(t);
	}
	{
		obs_source_t *t = linear(90.0f);
		const Shot s = shoot(t);
		const int l = luma(at(s, 0.1f, 0.5f)), r = luma(at(s, 0.9f, 0.5f));
		const int top = luma(at(s, 0.5f, 0.1f)), bottom = luma(at(s, 0.5f, 0.9f));
		std::printf("  linear 90°: left %d, right %d; top %d, bottom %d\n", l, r, top, bottom);
		Check(bottom < top - 100 && std::abs(l - r) <= 3, "title gradient: linear 90° goes bottom (dark) to top (light)");
		obs_source_release(t);
	}
	/* radial: white centre -> black edge, and the other way */
	for (int inv = 0; inv < 2; inv++) {
		obs_source_t *t = make([inv](obs_data_t *s) {
			obs_data_set_bool(s, "box_gradient", true);
			myobs::TitleGradient g;
			g.type = myobs::GradientType::Radial;
			g.cx = 0.3f;
			g.cy = 0.5f;
			g.stops = {{0.0f, inv ? 0xFF000000u : 0xFFFFFFFFu}, {1.0f, inv ? 0xFFFFFFFFu : 0xFF000000u}};
			myobs::WriteTitleGradient(s, g);
		});
		const Shot s = shoot(t);
		const int c = luma(at(s, 0.3f, 0.5f)), e = luma(at(s, 0.95f, 0.5f)), mid = luma(at(s, 0.6f, 0.5f));
		std::printf("  radial (%s centre at 30 %%): centre %d, between %d, edge %d\n", inv ? "dark" : "light", c, mid, e);
		if (!inv)
			Check(c > 230 && e < 40 && mid < c && mid > e, "title gradient: radial - the centre (where set) is light, the edge dark");
		else
			Check(c < 25 && e > 215 && mid > c && mid < e, "title gradient: radial reversed - the centre is dark, the edge light");
		obs_source_release(t);
	}
	/* CPU maths = GPU: the editor's picture */
	{
		myobs::TitleGradient g;
		g.angle = 90.0f;
		Check(myobs::TitleGradientT(g, 50, 99, 100, 100) < 0.05f && myobs::TitleGradientT(g, 50, 0, 100, 100) > 0.95f,
		      "title gradient: CPU maths - 90° from bottom (0) to top (1)");
		obs_data_t *d = obs_data_create();
		obs_data_set_int(d, "box_color", 0xFF112233);
		obs_data_set_int(d, "box_color2", 0xFF445566);
		const myobs::TitleGradient old = myobs::ReadTitleGradient(d);
		Check(old.stops.size() == 2 && old.stops[0].color == 0xFF112233 && old.stops[1].color == 0xFF445566 && old.type == myobs::GradientType::Linear &&
			      old.angle == 0.0f,
		      "title gradient: a title saved before (no stops) keeps its box colour -> second colour left to right");
		g.stops = {{0.0f, 0x80FF0000}, {0.4f, 0xFF00FF00}, {1.0f, 0xFF0000FF}};
		g.type = myobs::GradientType::Conic;
		myobs::WriteTitleGradient(d, g);
		const myobs::TitleGradient back = myobs::ReadTitleGradient(d);
		Check(back.stops.size() == 3 && back.stops[1].color == 0xFF00FF00 && std::fabs(back.stops[1].pos - 0.4f) < 1e-4f &&
			      back.type == myobs::GradientType::Conic && back.angle == 90.0f,
		      "title gradient: type, angle and stops (colour + opacity + position) are saved and read back");
		obs_data_release(d);
	}
	/* placing by dragging: the drag maths gives the offsets, the box is drawn there */
	{
		obs_source_t *t = make({});
		const Shot s0 = shoot(t);
		uint32_t cw = 1920, ch = 1080;
		obs_video_info ovi = {};
		if (obs_get_video_info(&ovi))
			cw = ovi.base_width, ch = ovi.base_height;
		myobs::TitleDragStart st;
		st.boxX = s0.x;
		st.boxY = s0.y;
		st.boxW = s0.w;
		st.boxH = s0.h;
		st.cw = cw;
		st.ch = ch;
		/* drag 60 px right and 3 px down with Shift: only right */
		const myobs::TitleDragResult r = myobs::TitleDragMove(st, 60.0f, 3.0f, 0.0f, true);
		const float scale = (float)std::min(cw, ch) / 1080.0f;
		Check(r.offsetY == 0 && std::abs(r.offsetX - (int)std::lround(60.0f / scale)) <= 1, "title drag: Shift keeps one axis; offsets in 1080-line px");
		/* near the left safe area (5 %): snaps there */
		const myobs::TitleDragResult sn = myobs::TitleDragMove(st, cw * 0.05f + 3.0f - st.boxX, 0.0f, 8.0f, false);
		Check(std::fabs(sn.boxX - cw * 0.05f) <= 1.0f && std::fabs(sn.snapX - cw * 0.05f) < 0.01f, "title drag: the box snaps to the safe area (90 %)");
		obs_data_t *d = obs_source_get_settings(t);
		obs_data_set_int(d, "offset_x", r.offsetX);
		obs_data_set_int(d, "offset_y", r.offsetY);
		obs_source_update(t, d);
		obs_data_release(d);
		const Shot s1 = shoot(t);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		const Shot s2 = shoot(t);
		const int leftOld = (int)s0.x + 2, newLeft = (int)std::lround(s0.x + r.offsetX * scale);
		std::printf("  drag: box x %.0f -> %.0f (expected %d); pixel at old left alpha %d, at new left %d\n", s0.x, s2.x, newLeft,
			    Px(s2.img, leftOld, (int)(s0.y + s0.h / 2))[3], Px(s2.img, newLeft + 2, (int)(s0.y + s0.h / 2))[3]);
		Check(std::fabs(s2.x - newLeft) <= 1.0f && Px(s2.img, leftOld, (int)(s0.y + s0.h / 2))[3] == 0 &&
			      Px(s2.img, newLeft + 2, (int)(s0.y + s0.h / 2))[3] == 255,
		      "title drag: the saved offsets move the drawn box (pixels)");
		(void)s1;
		obs_source_release(t);
	}
}

struct TimerProbe {
	std::atomic<uint64_t> prevFrame{0}, curFrame{0};
	std::atomic<double> prevWall{0}, curWall{0};
};
TimerProbe g_probe;

double WallNow()
{
	return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count() / 1e6;
}

/* registered after the switcher: libobs calls it first in every tick (callbacks run newest first) */
void ProbeTick(void *, float)
{
	g_probe.prevFrame = g_probe.curFrame.load();
	g_probe.curFrame = obs_get_video_frame_time();
	g_probe.prevWall = g_probe.curWall.load();
	g_probe.curWall = WallNow();
}

void TestTimers()
{
	using A = myobs::TriggerAction;
	Check(myobs::ParseTimerTime("05:00") == 300.0 && myobs::ParseTimerTime("1:02:03") == 3723.0 &&
		      myobs::ParseTimerTime("90") == 90.0 && myobs::ParseTimerTime("ab") < 0,
	      "timers: times are read (05:00, 1:02:03, 90)");
	Check(myobs::FormatTimer(299.2, 0, true) == "05:00" && myobs::FormatTimer(0.01, 0, true) == "00:01" &&
		      myobs::FormatTimer(3725, 0, true) == "1:02:05" && myobs::FormatTimer(65, 2, false) == "00:01:05",
	      "timers: a countdown shows the second it is in (00:01 until zero)");
	const double interval = 1.0 / 30.0;
	obs_source_t *a = MakeInput(1), *b = MakeInput(2), *music = MakeSoundInput(3, 0.3);
	obs_source_t *timer = MakeTitle("countdown", "{timer}", "", [](obs_data_t *s) {
		obs_data_set_int(s, "timer_mode", 0);
		obs_data_set_double(s, "timer_duration", 2.0);
		obs_data_set_int(s, "anim_in", 0);
		obs_data_set_int(s, "anim_out", 0);
	});
	{
		myobs::Switcher sw; /* 0 = countdown picture, 1 = studio camera, 2 = timer (overlay 1), 3 = music */
		sw.AddInput(a, "countdown screen");
		const int cam = sw.AddInput(b, "studio");
		const int ti = sw.AddInput(timer, "timer");
		const int mu = sw.AddInput(music, "music");
		sw.SetAudioAutomix(mu, false);
		obs_add_tick_callback(ProbeTick, nullptr);
		std::atomic<uint64_t> fadeAt{0}, fadePrev{0}, leftAt{0}, leftPrev{0};
		std::atomic<int> recordStarts{0}, leftCount{0};
		sw.SetEventCallback([&](const myobs::Switcher::Event &e) {
			if (e.kind == myobs::Switcher::Event::Kind::FadeStart && !fadeAt) {
				fadeAt = g_probe.curFrame.load();
				fadePrev = g_probe.prevFrame.load();
			}
		});
		sw.SetRecordHandler([&](A::RecordOp op, int) {
			if (op == A::RecordOp::ProgramStart)
				recordStarts++;
			if (op == A::RecordOp::InputStart && !leftAt) {
				leftAt = g_probe.curFrame.load();
				leftPrev = g_probe.prevFrame.load();
				leftCount++;
			}
		});
		/* the operator's example: at zero the studio camera goes on air with FADE, the countdown overlay
		 * goes, the music fades out, the recording starts; 1 s before: a mark (input recording) */
		myobs::Trigger zero{myobs::TriggerEvent::TimerZero, {}};
		A air;
		air.kind = A::Kind::GoOnAir;
		air.target = b;
		air.airTransition = A::AirTransition::Fade;
		air.transitionMs = 300;
		zero.actions.push_back(air);
		A hide;
		hide.kind = A::Kind::Overlay;
		hide.overlayChannel = 0;
		hide.overlayShow = false;
		zero.actions.push_back(hide);
		A fadeOut;
		fadeOut.kind = A::Kind::Volume;
		fadeOut.target = music;
		fadeOut.level = A::Level::Off;
		fadeOut.rampSec = 1.0;
		zero.actions.push_back(fadeOut);
		A rec;
		rec.kind = A::Kind::Record;
		rec.recordOp = A::RecordOp::ProgramStart;
		zero.actions.push_back(rec);
		myobs::Trigger left{myobs::TriggerEvent::TimerLeft, {}};
		left.seconds = 1;
		A mark;
		mark.kind = A::Kind::Record;
		mark.recordOp = A::RecordOp::InputStart;
		left.actions.push_back(mark);
		sw.SetTriggers(ti, {zero, left});
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		sw.OverlayShow(0, ti);
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		Check(sw.Program() == 0 && sw.OverlayOnAir(0), "timers: countdown picture on air, the timer in overlay 1");
		Check(myobs::TitleTimerControl(timer, myobs::TimerOp::Start), "timers: start");
		std::this_thread::sleep_for(std::chrono::milliseconds(3200));
		myobs::TimerInfo info;
		myobs::TitleTimerGet(timer, info);
		const double zeroSec = (double)(fadeAt.load() - info.startNs) / 1e9, prevSec = (double)(fadePrev.load() - info.startNs) / 1e9;
		std::printf("  zero: FADE on the tick %.4f s after the start (previous tick %.4f s), «1 s left» %.4f s\n", zeroSec,
			    prevSec, (double)(leftAt.load() - info.startNs) / 1e9);
		Check(info.startNs != 0 && fadeAt != 0, "timers: at zero the trigger chain ran (FADE started)");
		Check(zeroSec >= 2.0 - 1e-6 && prevSec < 2.0 - 1e-6 && zeroSec < 2.0 + interval + 0.002,
		      "timers: zero falls on the first tick at 2.000 s (within one frame)");
		const double leftSec = (double)(leftAt.load() - info.startNs) / 1e9, leftPrevSec = (double)(leftPrev.load() - info.startNs) / 1e9;
		Check(leftCount == 1 && leftSec >= 1.0 - 1e-6 && leftPrevSec < 1.0 - 1e-6,
		      "timers: «1 s left» fires once, on the tick the timer reaches 0:01");
		Check(sw.Program() == cam, "timers: the studio camera is on air after the FADE");
		Check(!sw.OverlayOnAir(0), "timers: the countdown overlay is taken off");
		Check(recordStarts == 1, "timers: the recording starts (once)");
		Check(info.finished && !info.running && info.text == "00:00", "timers: the timer stops at 00:00");
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		std::printf("  music fader %.3f\n", obs_source_get_volume(music));
		Check(obs_source_get_volume(music) < 0.02f, "timers: the music faded out");

		/* pause / resume: the time stands still while paused, zero comes later by the pause */
		myobs::TitleTimerControl(timer, myobs::TimerOp::Set, 2.0);
		fadeAt = 0;
		recordStarts = 0;
		sw.SetPreview(0);
		sw.Cut();
		myobs::TitleTimerControl(timer, myobs::TimerOp::Start);
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		myobs::TitleTimerControl(timer, myobs::TimerOp::Pause);
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		myobs::TimerInfo p1, p2;
		myobs::TitleTimerGet(timer, p1);
		std::this_thread::sleep_for(std::chrono::milliseconds(600));
		myobs::TitleTimerGet(timer, p2);
		Check(!p1.running && p1.remaining == p2.remaining && p1.remaining > 1.0 && p1.remaining < 1.5,
		      "timers: paused - the time stands still");
		Check(recordStarts == 0, "timers: paused - nothing fires");
		myobs::TitleTimerControl(timer, myobs::TimerOp::Start);
		std::this_thread::sleep_for(std::chrono::milliseconds(2000));
		myobs::TimerInfo p3;
		myobs::TitleTimerGet(timer, p3);
		const double total = (double)(fadeAt.load() - p3.startNs) / 1e9;
		std::printf("  after a pause: zero %.4f s after the start, counted %.4f s\n", total, p3.elapsed);
		Check(recordStarts == 1 && p3.elapsed >= 2.0 - 1e-6 && p3.elapsed < 2.0 + interval + 0.002,
		      "timers: after the pause zero comes when 2 s were counted (within one frame)");
		Check(total > 2.6, "timers: the pause is not counted (zero later by the pause)");

		/* ±10 s and set */
		myobs::TitleTimerControl(timer, myobs::TimerOp::Set, 60.0);
		myobs::TitleTimerControl(timer, myobs::TimerOp::Add, 10.0);
		myobs::TimerInfo q;
		myobs::TitleTimerGet(timer, q);
		Check(std::fabs(q.remaining - 70.0) < 1e-6 && q.text == "01:10", "timers: set 60 s, +10 s = 01:10");
		myobs::TitleTimerControl(timer, myobs::TimerOp::Add, -15.0);
		myobs::TitleTimerGet(timer, q);
		Check(std::fabs(q.remaining - 55.0) < 1e-6, "timers: −15 s");
		myobs::TitleTimerControl(timer, myobs::TimerOp::Reset);
		myobs::TitleTimerGet(timer, q);
		Check(std::fabs(q.remaining - 60.0) < 1e-6 && !q.running, "timers: reset to its duration, stopped");

		/* to a time of day: fires on the first tick at the wall-clock time */
		const double target = std::floor(WallNow()) + 3.0;
		const time_t tt = (time_t)target;
		tm lt = {};
#ifdef _WIN32
		localtime_s(&lt, &tt);
#else
		localtime_r(&tt, &lt);
#endif
		char hms[16];
		std::snprintf(hms, sizeof(hms), "%02d:%02d:%02d", lt.tm_hour, lt.tm_min, lt.tm_sec);
		/* the time on the frame clock: both clocks read at the same moment */
		const double targetNs = (double)os_gettime_ns() + (target - WallNow()) * 1e9;
		std::atomic<uint64_t> frameAt{0}, framePrev{0};
		sw.SetRecordHandler([&](A::RecordOp op, int) {
			if (op == A::RecordOp::ProgramStop && frameAt == 0) {
				frameAt = obs_get_video_frame_time(); /* the trigger runs on the tick that fired it */
				/* the tick before (the probe runs after the switcher in a tick, unless it ran first) */
				framePrev = g_probe.curFrame.load() == frameAt.load() ? g_probe.prevFrame.load() : g_probe.curFrame.load();
			}
		});
		myobs::Trigger wall{myobs::TriggerEvent::TimerZero, {}};
		A stop;
		stop.kind = A::Kind::Record;
		stop.recordOp = A::RecordOp::ProgramStop;
		wall.actions.push_back(stop);
		sw.SetTriggers(ti, {wall});
		obs_data_t *s = obs_source_get_settings(timer);
		obs_data_set_int(s, "timer_mode", 1);
		obs_data_set_string(s, "timer_target", hms);
		obs_data_set_int(s, "timer_tz", 99);
		obs_source_update(timer, s);
		obs_data_release(s);
		std::this_thread::sleep_for(std::chrono::milliseconds(4000));
		const double late = frameAt ? ((double)frameAt.load() - targetNs) / 1e9 : -99.0;
		const double before = framePrev ? ((double)framePrev.load() - targetNs) / 1e9 : -99.0;
		std::printf("  to %s: fired on the frame %+.4f s from the time (the tick before %+.4f s)\n", hms, late, before);
		/* the first frame at or after the time: not before it, and the tick before was before it (2 ms
		 * for reading the two clocks) */
		Check(frameAt != 0 && late >= -0.002 && before < 0.002,
		      "timers: «to a time of day» fires on the first frame at that time");
		obs_remove_tick_callback(ProbeTick, nullptr);
	}
	for (obs_source_t *s : {a, b, music, timer})
		obs_source_release(s);
}

void TestPlugins()
{
	myobs::LoadPlugins({"obs-transitions", "win-dshow", "decklink", "image-source", "obs-ffmpeg", "obs-x264",
			    "obs-outputs", "rtmp-services", "obs-browser"});
	const char *name = obs_source_get_display_name("myobs_clip");
	Check(name != nullptr, "«Клип» input registered (myobs_clip)");
	Check(obs_source_get_display_name("dshow_input") != nullptr, "camera / capture card input registered (dshow_input)");
	/* DeckLink starts only with Blackmagic Desktop Video drivers installed (not on CI): report, do not fail. */
	std::printf("  DeckLink input: %s\n", obs_source_get_display_name("decklink-input") ? "available" : "not available (no Blackmagic drivers)");
	Check(obs_source_get_display_name("image_source") != nullptr, "image input registered");
	Check(obs_source_get_display_name("myobs_ndi") != nullptr, "NDI input registered (myobs_ndi)");
	Check(obs_source_get_display_name("vdoninja_source") != nullptr, "call input registered (vdoninja_source)");
	Check(obs_source_get_display_name("color_source_v3") != nullptr, "colour input registered");
}


#include "video-tests.hpp" /* layers and colour correction */
#include "midi-tests.hpp" /* MIDI control: CC -> fader, note -> CUT, T-bar */
#include "multiview-tests.hpp" /* the interactive multiview: hit testing, clicks, T-bar, MIDI desk */
#include "trigger-tests.hpp" /* triggers: command actions, events, project, overlays off, off-air audio */
#include "reorder-tests.hpp" /* inputs reordered (tile drag): numbers = positions, the input on air uninterrupted */
#include "screenbus-tests.hpp" /* screen buses: own switching per screen, one playback with the program */
#include "browser-tests.hpp" /* the browser input's «Взаимодействие»: mapping, click / key / wheel reach the page */
#include "io-tests.hpp" /* SRT output / input loopback, NDI output (frame path, loopback when the runtime is there) */
#include "callformat-tests.hpp" /* calls: the guest's format (crop / fit, turned phone), return picture and sound */
#include "clipoffair-tests.hpp" /* clips: the on-air play mode and the off-air rule are independent */
#include "colorinput-tests.hpp" /* the «Цвет» input: solid, opacity, gradients by pixels, saved, older projects */
#include "keyer-tests.hpp" /* the keyer: chroma / luma key, despill, masks, order with the colour, cost */
#include "face-tests.hpp" /* «Лицо»: face tracking, beauty, masks (synthetic points through the test hook), the networks on CPU */
#include "project-tests.hpp" /* Settings → «Проект»: exact rates, «Вертикальный», default fit, the clip clock, outputs «Запуск» */
#include "encoder-tests.hpp" /* MyOBS Encoder: its files seek at once in the «Клип» input; the source swap waits for the air */
#include "titledesigner-tests.hpp" /* Title Designer: frames of the In, Out before off air, fields, rows, files, Kazakh */
#include "pdf-tests.hpp" /* the «PDF» input: pages drawn, turned by the procedures, clamped, kept, a broken file */
#include "slides-tests.hpp" /* presentations: by extension, the PDF per version, LibreOffice → PDF → the PDF input */
#include "vcam-tests.hpp" /* the virtual camera: picture by commands, placeholder, sync test, sound minus the call */
#include "marker-tests.hpp" /* the crash test's marker: id + frame in picture and sound, read back, FADEs */
#include "srtla-tests.hpp" /* bonding: SRT over several connections (protocol, engine output -> input's bonding server) */
#include "abr-tests.hpp" /* adaptive bitrate: the controller on a modelled connection (CPU) */

/* every engine test by name: MYOBS_TESTS=Name,Name runs only those (isolating a crash), MYOBS_TESTS_SKIP=Name skips */
struct NamedTest {
	const char *name;
	void (*run)();
};

bool Listed(const char *env, const char *name)
{
	const char *v = std::getenv(env);
	if (!v || !*v)
		return false;
	const std::string list = std::string(",") + v + ",";
	return list.find(std::string(",") + name + ",") != std::string::npos;
}

} // namespace

int main()
{
	crashreport::Install();
	base_set_log_handler(LogHandler, nullptr);
	std::setvbuf(stdout, nullptr, _IONBF, 0); /* a crash loses no line: the last step is always in the log */
	std::printf("MyOBS tests\n");
	TestColorMath(); /* CPU only */
	keytest::Math(); /* CPU only */
	facetest::Math(); /* CPU only: masks, settings, axes, the field, smoothing */
	TestInteractMapping(); /* CPU only */
	TestNdiFramePath(); /* CPU only */
	TestNdiAvSync(); /* CPU only: 10 minutes of engine time simulated */
	projtest::Cpu(); /* CPU only: rates, format save / load, the clip clock over 10 minutes, outputs «Запуск» */
	markertest::Cpu(); /* CPU only: the marker code and tone */
	abrtest::Cpu(); /* CPU only: the adaptive bitrate's decisions */
	static const NamedTest tests[] = {
		{"Pipeline", TestPipeline},
		{"Plugins", TestPlugins},
		{"HwAdapters", TestHwAdapters},
		{"Switcher", TestSwitcher},
		{"Merge", TestMerge},
		{"Stinger", TestStinger},
		{"RemoveInput", TestRemoveInput},
		{"Reorder", reorder::Run},
		{"FitMode", TestFitMode},
		{"callfmt", callfmt::Run},
		{"Audio", TestAudio},
		{"Routing", TestRouting},
		{"Mixer", TestMixer},
		{"MixMinus", TestMixMinus},
		{"Triggers", TestTriggers},
		{"Headphones", TestHeadphones},
		{"AutomixFades", TestAutomixFades},
		{"TriggerFader", TestTriggerFader},
		{"VideoEnded", TestVideoEnded},
		{"Screens", TestScreens},
		{"Overlays", TestOverlays},
		{"OverlaySound", TestOverlaySound},
		{"Multiview", TestMultiview},
		{"mvtest", mvtest::Run},
		{"Recording", [] { TestRecording(); }},
		{"Recording hybrid MP4", [] { TestRecording("record-test.mp4"); }},
		{"Recording in parts MP4", [] { TestRecordingSplit("mp4"); }},
		{"Recording in parts MKV", [] { TestRecordingSplit("mkv"); }},
		{"Pdf", pdftest::Run},
		{"Slides", slidestest::Run},
		{"Marker", markertest::Run},
		{"InputRecording", TestInputRecording},
		{"Streaming", TestStreaming},
		{"SrtOutput", TestSrtOutput},
		{"SrtLoopback", TestSrtLoopback},
		{"SrtlaProtocol", srtlatest::Protocol},
		{"SrtlaEngine", srtlatest::Engine},
		{"AdaptiveEngine", srtlatest::AdaptiveEngine},
		{"NdiLoopback", TestNdiLoopback},
		{"ClipLoop", TestClipLoop},
		{"ClipModes", TestClipModes},
		{"ClipOffAir", clipoff::Run},
		{"Encoder", enctest::Run},
		{"ScreenBuses", TestScreenBuses},
		{"FxDsp", TestFxDsp},
		{"FxRouteReverb", TestFxRouteReverb},
		{"SoundFx", TestSoundFx},
		{"ClipEffects", TestClipEffects},
		{"ClipChaos", TestClipChaos},
		{"GuestFeed", TestGuestFeed},
		{"Browser", TestBrowser},
		{"BrowserInteract", TestBrowserInteract},
		{"BrowserScrollHistory", TestBrowserScrollHistory},
		{"ColorGpu", TestColorGpu},
		{"ColorLutLive", TestColorLutLive},
		{"ColorFuzz", TestColorFuzz},
		{"Key", keytest::Run},
		{"KeyAi", keytest::Ai},
		{"KeyMarks", keytest::Marks},
		{"Face", facetest::Run},
		{"Layers", TestLayers},
		{"Blank", TestBlank},
		{"OverlayPreview", TestOverlayPreview},
		{"MergeLayers", TestMergeLayers},
		{"Studio", TestStudio},
		{"LayerGrade", TestLayerGrade},
		{"ColorZones", TestColorZones},
		{"BaseTransform", TestBaseTransform},
		{"Titles", TestTitles},
		{"TitleBackground", TestTitleBackground},
		{"TitleDesigner", tdtest::Run},
		{"ColorInput", colorin::Run},
		{"Timers", TestTimers},
		{"trig", trig::Run},
		{"midie", midie::Run},
		{"Vcam", vcamtest::Run},
		{"ProjectFormat", projtest::Run}, /* last: it resets the engine's format (29.97, 59.94, turned canvas) and back */
	};
	const char *only = std::getenv("MYOBS_TESTS");
	if (const char *reel = std::getenv("MYOBS_TITLE_REEL"); reel && *reel) { /* not the tests: the styles' frames */
		const int rc = StartEngine() ? tdtest::Reel(reel) : 1;
		obs_shutdown();
		return rc;
	}
	if (StartEngine()) {
		crashreport::Install(); /* again: a module of the engine may have put its own filter in place */
		for (const NamedTest &t : tests) {
			const bool base = &t - tests < 2; /* the pipeline and the plugins: every other test needs them */
			if (!base && ((only && *only && !Listed("MYOBS_TESTS", t.name)) || Listed("MYOBS_TESTS_SKIP", t.name)))
				continue;
			std::printf("  -- %s\n", t.name);
			t.run();
			/* the engine still makes frames: a test that left it stuck stops the run here (with every thread's
			 * stack), instead of every later test failing for it */
			const uint32_t f0 = obs_get_total_frames();
			bool ticking = false;
			for (int i = 0; i < 100 && !ticking; i++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(30));
				ticking = obs_get_total_frames() >= f0 + 3;
			}
			if (!ticking) {
				Check(false, std::string("the engine still renders frames after «") + t.name + "»");
				crashreport::DumpAllThreads((std::string("engine stalled after ") + t.name).c_str());
				std::printf("FAILED: %d failure(s) (the engine stalled, the rest not run)\n", g_failures);
#ifdef _WIN32
				TerminateProcess(GetCurrentProcess(), 1); /* no module unloading: a stuck engine cannot be shut down */
#endif
				std::_Exit(1);
			}
		}
	} else {
		Check(false, "engine start");
	}
	obs_shutdown();
	std::printf("%s: %d failure(s)\n", g_failures ? "FAILED" : "PASSED", g_failures);
	return g_failures ? 1 : 0;
}
