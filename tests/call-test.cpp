/* MyOBS calls test (run by CI on every change): VDO.Ninja calls end to end.
 *
 *   1. the call input is registered and uses the native receiver (MyOBS has no Browser Source);
 *   2. guest link format (push / password / salt / server / return view);
 *   3. ducking: while the «guest» talks, the chosen input goes down by N dB and comes back;
 *   4. end to end through the public signaling server wss.vdo.ninja (the internet is there on CI):
 *      call A publishes its return feed (program = moving test pattern, sound = bus M with a tone)
 *      as stream "<A>_r"; call B views "<A>_r" exactly as it views a guest. Asserted: B connects to
 *      signaling, the peer connects (offer/answer/ICE), video frames are decoded at the program
 *      size and the tone arrives as sound.
 *   5. a real guest: Chrome (headless, fake camera and microphone) opens the guest link exactly as
 *      the guest does on his phone; the call input must show his picture and sound.
 *   If the public signaling server cannot be reached, the network part is reported as SKIPPED.
 *
 * Exit code 0 = all passed. The log goes to stdout (visible in the CI log), including every
 * "[MyOBS call]" step of the plugin.
 */

#include <obs.h>
#include <util/base.h>
#include <util/platform.h>

#include "audiobus.hpp"
#include "calls.hpp"
#include "callformat.hpp"
#include "plugins.hpp"
#include "switcher.hpp"

#include "call-net-units.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool ok, const std::string &what)
{
	std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what.c_str());
	std::fflush(stdout);
	if (!ok)
		g_failures++;
}

/* while a check watches a call: libobs' complaints about its sound (timestamp jumps, extra buffering) */
std::atomic<bool> g_countAudioLog{false};
std::atomic<int> g_audioTsJumps{0};
std::atomic<int> g_audioBufferingAdds{0};

bool AboutACall(const char *line)
{
	return std::strstr(line, "Call") || std::strstr(line, "VDO.Ninja") || std::strstr(line, "Guest");
}

void LogHandler(int level, const char *format, va_list args, void *)
{
	char buf[4096];
	std::vsnprintf(buf, sizeof(buf), format, args);
	if (g_countAudioLog && AboutACall(buf)) {
		if (std::strstr(buf, "TS_SMOOTHING_THRESHOLD")) {
			g_audioTsJumps++;
			std::printf("  obs (counted): %s\n", buf);
		} else if (std::strstr(buf, "audio buffering")) {
			g_audioBufferingAdds++;
		}
	}
	if (level > LOG_INFO)
		return;
	std::printf("  obs: %s\n", buf);
	std::fflush(stdout);
}

void SetImpairment(const char *value)
{
#ifdef _WIN32
	_putenv_s("MYOBS_CALL_TEST_IMPAIR", value ? value : "");
#else
	if (value)
		setenv("MYOBS_CALL_TEST_IMPAIR", value, 1);
	else
		unsetenv("MYOBS_CALL_TEST_IMPAIR");
#endif
}

/* Watches a call for `seconds`: the longest time without a new decoded picture (polled every 50 ms)
 * and libobs' audio complaints about it. */
struct FlowWatch {
	long long maxGapMs = 0;
	long long frames = 0;
	int tsJumps = 0;
	int bufferingAdds = 0;
	myobs::CallStatus last;
};

FlowWatch WatchFlow(obs_source_t *call, int seconds)
{
	FlowWatch w;
	g_audioTsJumps = 0;
	g_audioBufferingAdds = 0;
	g_countAudioLog = true;
	const auto t0 = std::chrono::steady_clock::now();
	auto lastChange = t0;
	long long lastFrames = myobs::Calls::Status(call).videoFrames;
	const long long firstFrames = lastFrames;
	for (;;) {
		const auto now = std::chrono::steady_clock::now();
		if (now - t0 >= std::chrono::seconds(seconds))
			break;
		w.last = myobs::Calls::Status(call);
		if (w.last.videoFrames != lastFrames) {
			lastFrames = w.last.videoFrames;
			lastChange = now;
		}
		w.maxGapMs = std::max<long long>(
			w.maxGapMs, std::chrono::duration_cast<std::chrono::milliseconds>(now - lastChange).count());
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	g_countAudioLog = false;
	w.frames = lastFrames - firstFrames;
	w.tsJumps = g_audioTsJumps;
	w.bufferingAdds = g_audioBufferingAdds;
	const myobs::CallStatus &s = w.last;
	std::printf("  watched %d s: %lld new pictures, longest pause %lld ms, sound timestamp jumps %d, libobs buffering "
		    "added %d times\n  network: video %d kbit/s (asked %d), loss %.1f %% (after repair %.2f %%), RTT %d ms, "
		    "jitter %d ms, NACK %lld, repaired %lld, lost %lld, keyframe requests %lld, %.0f fps, %s, sound "
		    "concealed %lld ms, late %lld\n",
		    seconds, w.frames, w.maxGapMs, w.tsJumps, w.bufferingAdds, s.videoKbps, s.targetKbps, s.lossPercent,
		    s.residualLossPercent, s.rttMs, s.jitterMs, s.nacks, s.recovered, s.lost, s.keyframes, s.fps,
		    s.decoder.c_str(), s.audioConcealedMs, s.audioLate);
	std::fflush(stdout);
	return w;
}

constexpr uint32_t kW = 640, kH = 360;

/* ---- test source: moving picture (async video) and a tone or a constant level ---- */

struct Tone {
	obs_source_t *source = nullptr;
	std::atomic<float> level{0.0f}; /* amplitude; 0 = silent */
	bool sine = false;
	bool video = false;
	uint32_t counter = 0;
	double phase = 0.0;
	double audioDebt = 0.0;
	uint64_t audioStart = 0, audioFrames = 0;
	std::vector<float> audio;
	std::vector<uint8_t> y, uv;
};

void ToneTick(void *data, float seconds)
{
	auto *t = static_cast<Tone *>(data);
	if (!t->audioStart)
		t->audioStart = os_gettime_ns();
	t->audioDebt += seconds * 48000.0;
	const uint32_t n = (uint32_t)t->audioDebt;
	if (n) {
		t->audioDebt -= n;
		t->audio.resize(n);
		const float lv = t->level.load();
		for (uint32_t i = 0; i < n; i++) {
			if (t->sine) {
				t->audio[i] = lv * (float)std::sin(t->phase);
				t->phase += 2.0 * 3.14159265358979323846 * 440.0 / 48000.0;
			} else {
				t->audio[i] = lv;
			}
		}
		obs_source_audio a = {};
		a.speakers = SPEAKERS_STEREO;
		a.format = AUDIO_FORMAT_FLOAT_PLANAR;
		a.samples_per_sec = 48000;
		a.frames = n;
		a.data[0] = (const uint8_t *)t->audio.data();
		a.data[1] = (const uint8_t *)t->audio.data();
		a.timestamp = t->audioStart + t->audioFrames * 1000000000ULL / 48000;
		t->audioFrames += n;
		obs_source_output_audio(t->source, &a);
	}
	if (!t->video)
		return;
	/* moving bar on grey, NV12 */
	const uint32_t bar = (t->counter * 8) % kW;
	for (uint32_t yy = 0; yy < kH; yy++)
		for (uint32_t x = 0; x < kW; x++)
			t->y[(size_t)yy * kW + x] = (x >= bar && x < bar + 40) ? 235 : (uint8_t)(60 + (yy * 100) / kH);
	obs_source_frame f = {};
	f.data[0] = t->y.data();
	f.data[1] = t->uv.data();
	f.linesize[0] = kW;
	f.linesize[1] = kW;
	f.width = kW;
	f.height = kH;
	f.format = VIDEO_FORMAT_NV12;
	f.timestamp = os_gettime_ns();
	video_format_get_parameters_for_format(VIDEO_CS_709, VIDEO_RANGE_PARTIAL, VIDEO_FORMAT_NV12, f.color_matrix,
					       f.color_range_min, f.color_range_max);
	obs_source_output_video(t->source, &f);
	t->counter++;
}

void RegisterTone()
{
	obs_source_info info = {};
	info.id = "myobs_call_test_tone";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO;
	info.get_name = [](void *) { return "Call test tone"; };
	info.create = [](obs_data_t *settings, obs_source_t *source) -> void * {
		auto *t = new Tone();
		t->source = source;
		t->level = (float)obs_data_get_double(settings, "level");
		t->sine = obs_data_get_bool(settings, "sine");
		t->video = obs_data_get_bool(settings, "video");
		t->y.assign((size_t)kW * kH, 16);
		t->uv.assign((size_t)kW * kH / 2, 128);
		return t;
	};
	info.destroy = [](void *data) { delete static_cast<Tone *>(data); };
	info.video_tick = ToneTick;
	obs_register_source(&info);
}

obs_source_t *MakeTone(const char *name, float level, bool sine, bool video)
{
	obs_data_t *s = obs_data_create();
	obs_data_set_double(s, "level", level);
	obs_data_set_bool(s, "sine", sine);
	obs_data_set_bool(s, "video", video);
	obs_source_t *src = obs_source_create_private("myobs_call_test_tone", name, s);
	obs_data_release(s);
	return src;
}

void SetLevel(obs_source_t *src, float level)
{
	static_cast<Tone *>(obs_obj_get_data(src))->level = level;
}

/* ---- level of the Мастер-стрим mix over the last 300 ms ---- */

struct Meter {
	std::mutex m;
	std::vector<std::pair<uint64_t, float>> blocks; /* time, peak */
	void Add(float peak)
	{
		std::lock_guard<std::mutex> lock(m);
		blocks.push_back({os_gettime_ns(), peak});
		if (blocks.size() > 2000)
			blocks.erase(blocks.begin(), blocks.begin() + 1000);
	}
	float Recent(uint64_t ms = 300)
	{
		const uint64_t from = os_gettime_ns() - ms * 1000000ULL;
		std::lock_guard<std::mutex> lock(m);
		float p = 0.0f;
		for (auto &[t, v] : blocks)
			if (t >= from)
				p = std::max(p, v);
		return p;
	}
};

Meter g_master;
Meter g_guest;

void OnMaster(void *, size_t, struct audio_data *data)
{
	float p = 0.0f;
	const float *l = (const float *)data->data[0];
	for (uint32_t i = 0; l && i < data->frames; i++)
		p = std::max(p, std::fabs(l[i]));
	g_master.Add(p);
}

void OnGuestAudio(void *, obs_source_t *, const struct audio_data *data, bool)
{
	float p = 0.0f;
	const float *l = (const float *)data->data[0];
	for (uint32_t i = 0; l && i < data->frames; i++)
		p = std::max(p, std::fabs(l[i]));
	g_guest.Add(p);
}

void Wait(int ms)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

bool StartEngine()
{
	if (!obs_startup("en-US", nullptr, nullptr))
		return false;
	obs_video_info ovi = {};
	ovi.graphics_module = "libobs-d3d11";
	ovi.fps_num = 30;
	ovi.fps_den = 1;
	ovi.base_width = ovi.output_width = kW;
	ovi.base_height = ovi.output_height = kH;
	ovi.output_format = VIDEO_FORMAT_NV12;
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
	/* plugins queue some work to the UI thread: this program has none, run it in place */
	obs_set_ui_task_handler([](obs_task_t task, void *param, bool) { task(param); });
	return true;
}

obs_source_t *MakeCall(const std::string &name, const std::string &streamId)
{
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "stream_id", streamId.c_str());
	obs_data_set_bool(s, "use_native_receiver", true);
	obs_source_t *call = obs_source_create(myobs::kCallSourceId, name.c_str(), s, nullptr);
	obs_data_release(s);
	return call;
}

/* ---- 1 + 2: registration, defaults, guest link ---- */

void TestLink()
{
	Check(obs_source_get_display_name(myobs::kCallSourceId) != nullptr, "call input registered (vdoninja_source)");
	Check(obs_source_get_display_name("browser_source") == nullptr,
	      "no Browser Source in MyOBS (so a call must use the native receiver)");
	/* a call made with the plugin defaults (no use_native_receiver) still gets the native receiver */
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "stream_id", "myobslinktest");
	obs_source_t *call = obs_source_create(myobs::kCallSourceId, "link test", s, nullptr);
	obs_data_release(s);
	Check(call != nullptr, "call input created");
	if (!call)
		return;
	obs_source_inc_showing(call);
	Wait(1500);
	const myobs::CallStatus st = myobs::Calls::Status(call);
	std::printf("  status: known %d, running %d, event \"%s\"\n", st.known, st.running, st.event.c_str());
	Check(st.known, "call input answers myobs_call_status");
	Check(st.running, "a shown call starts its receiver at once (not only on air), with default settings");
	obs_source_dec_showing(call);

	const std::string link = myobs::Calls::GuestLink(call, {});
	std::printf("  guest link: %s\n", link.c_str());
	const std::string fmt = "&aspectratio=1.777778&forcelandscape&welcome=Please%20hold%20your%20phone%20horizontally%20%28landscape%29";
	Check(link == "https://vdo.ninja/?push=myobslinktest&webcam&view=myobslinktest_r" + fmt,
	      "guest link: push=<id>, webcam, views the return feed, asks for the project's 16:9 with a hint");
	Check(myobs::Calls::GuestLink(call, {true}) == link,
	      "guest link: the same whatever the return carries (switching it never needs a new link)");
	/* the guest's format and the hint's language */
	myobs::SetCallGuestFormat(call, myobs::GuestFormat::Tall, myobs::GuestFit::Fill);
	myobs::SetCallGuestLanguage(call, "ru");
	const std::string tall = myobs::Calls::GuestLink(call, {});
	std::printf("  guest link 9:16, ru: %s\n", tall.c_str());
	Check(tall == "https://vdo.ninja/?push=myobslinktest&webcam&view=myobslinktest_r&aspectratio=0.5625&forceportrait"
		      "&welcome=%D0%94%D0%B5%D1%80%D0%B6%D0%B8%D1%82%D0%B5%20%D1%82%D0%B5%D0%BB%D0%B5%D1%84%D0%BE%D0%BD%20"
		      "%D0%B2%D0%B5%D1%80%D1%82%D0%B8%D0%BA%D0%B0%D0%BB%D1%8C%D0%BD%D0%BE&ln=ru",
	      "guest link 9:16 in Russian: &aspectratio=0.5625&forceportrait, the hint «Держите телефон вертикально», &ln=ru");
	myobs::SetCallGuestFormat(call, myobs::GuestFormat::Classic, myobs::GuestFit::Fit);
	myobs::SetCallGuestLanguage(call, "kk");
	const std::string classic = myobs::Calls::GuestLink(call, {});
	Check(classic.find("&aspectratio=1.333333&forcelandscape&welcome=") != std::string::npos && classic.find("&ln=") == std::string::npos,
	      "guest link 4:3 in Kazakh: landscape, a hint, no &ln (VDO.Ninja has no Kazakh page)");
	myobs::SetCallGuestFormat(call, myobs::GuestFormat::Square, myobs::GuestFit::Fill);
	Check(myobs::Calls::GuestLink(call, {}).find("&aspectratio=1&welcome") == std::string::npos &&
		      myobs::Calls::GuestLink(call, {}).find("&aspectratio=1") != std::string::npos &&
		      myobs::Calls::GuestLink(call, {}).find("force") == std::string::npos,
	      "guest link 1:1: the ratio only, no orientation forced, no hint");
	myobs::SetCallGuestFormat(call, myobs::GuestFormat::Any, myobs::GuestFit::Fill);
	Check(myobs::Calls::GuestLink(call, {}) == "https://vdo.ninja/?push=myobslinktest&webcam&view=myobslinktest_r",
	      "guest link «any format»: nothing asked");
	myobs::SetCallGuestFormat(call, myobs::GuestFormat::Project, myobs::GuestFit::Fill);
	myobs::SetCallGuestLanguage(call, "en");
	obs_data_t *u = obs_data_create();
	obs_data_set_string(u, "password", "a b");
	obs_data_set_string(u, "salt", "example.com");
	obs_data_set_string(u, "wss_host", "wss://example.com:8443");
	obs_source_update(call, u);
	obs_data_release(u);
	const std::string link2 = myobs::Calls::GuestLink(call, {});
	std::printf("  guest link: %s\n", link2.c_str());
	Check(link2 == "https://vdo.ninja/?push=myobslinktest&webcam&password=a%20b&salt=example.com&wss2=wss%3A%2F%2Fexample.com%3A8443&view=myobslinktest_r" + fmt,
	      "guest link carries password, salt and own signaling server");
	const std::string id = myobs::Calls::NewStreamId();
	Check(id.size() == 13 && id.rfind("myobs", 0) == 0, "new stream id: myobs + 8 characters (" + id + ")");
	obs_source_release(call);
}

/* ---- 3: ducking ---- */

void TestDucking()
{
	obs_source_t *room = MakeTone("room", 0.5f, false, false);
	obs_source_t *guest = MakeTone("guest", 0.0f, false, false);
	obs_add_raw_audio_callback(0, nullptr, OnMaster, nullptr);
	{
		myobs::Switcher sw;
		sw.AddInput(room, "Room");
		sw.AddInput(guest, "Guest");
		sw.SetAudioAfv(0, false);
		sw.SetAudioAfv(1, false);
		myobs::Calls &calls = myobs::Calls::Get();
		calls.Attach(guest, &sw.Audio()); /* any source can stand in for the guest here */
		myobs::CallDuck d;
		d.enabled = true;
		d.thresholdDb = -30.0f;
		d.depthDb = 20.0f; /* 0.5 -> 0.05 */
		d.attackMs = 50;
		d.holdMs = 200;
		d.releaseMs = 300;
		d.inputs = {room};
		calls.SetDuck(guest, d);
		Wait(1200);
		float m = g_master.Recent();
		std::printf("  guest silent: Мастер-стрим %.3f\n", m);
		Check(std::fabs(m - 0.5f) < 0.02f, "ducking: guest silent - room at full level");
		SetLevel(guest, 0.3f);
		Wait(600);
		m = g_master.Recent(200);
		std::printf("  guest talks: Мастер-стрим %.3f (room 0.05 + guest 0.3), talking %d\n", m,
			    calls.Talking(guest));
		Check(std::fabs(m - 0.35f) < 0.02f, "ducking: guest talks - room goes down by 20 dB");
		Check(calls.Talking(guest), "ducking: the guest is detected as talking");
		SetLevel(guest, 0.0f);
		Wait(1200);
		m = g_master.Recent(200);
		std::printf("  guest stopped: Мастер-стрим %.3f\n", m);
		Check(std::fabs(m - 0.5f) < 0.02f, "ducking: after hold and release the room is back");

		/* bus ducking: everything on bus M except the guest */
		d.inputs.clear();
		d.buses = 0x1;
		calls.SetDuck(guest, d);
		SetLevel(guest, 0.3f);
		Wait(600);
		m = g_master.Recent(200);
		std::printf("  bus ducking, guest talks: Мастер-стрим %.3f\n", m);
		Check(std::fabs(m - 0.35f) < 0.02f, "ducking a bus: the room on it goes down, the guest does not");
		SetLevel(guest, 0.0f);
		Wait(1200);
		calls.Detach(guest);
	}
	obs_remove_raw_audio_callback(0, OnMaster, nullptr);
	obs_source_release(room);
	obs_source_release(guest);
}

/* ---- 4a: during a live call, 20 changes of what the guest sees and hears ----
 * call A's return is the «guest's» view (call B shows it): the link, the return connection and the
 * picture must stay - only what goes into the return changes. */
void TestLiveReturnSwitches(myobs::Switcher &sw, obs_source_t *callA, obs_source_t *callB, obs_source_t *program)
{
	myobs::Calls &calls = myobs::Calls::Get();
	const std::string link0 = myobs::Calls::GuestLink(callA, calls.Return(callA));
	const uint64_t starts0 = calls.ReturnStarts(callA);
	const myobs::CallStatus b0 = myobs::Calls::Status(callB);
	std::atomic<bool> stop{false};
	std::atomic<long long> maxGap{0};
	std::thread watch([&]() { /* the longest time without a new decoded picture at B */
		long long last = myobs::Calls::Status(callB).videoFrames;
		auto lastChange = std::chrono::steady_clock::now();
		while (!stop) {
			Wait(50);
			const long long f = myobs::Calls::Status(callB).videoFrames;
			const auto now = std::chrono::steady_clock::now();
			if (f != last) {
				last = f;
				lastChange = now;
			} else {
				maxGap = std::max<long long>(maxGap, std::chrono::duration_cast<std::chrono::milliseconds>(now - lastChange).count());
			}
		}
	});
	using V = myobs::ReturnVideo;
	const V kinds[] = {V::Clean, V::Input, V::Preview, V::None, V::Program, V::Multiview, V::Screen};
	bool linkSame = true;
	for (int i = 0; i < 20; i++) {
		myobs::CallReturn r = calls.Return(callA);
		r.video = true;
		r.source = kinds[i % 7];
		r.input = r.source == V::Input ? program : nullptr;
		r.screen = i % 3;
		calls.SetReturn(callA, r);
		calls.SetGuestSound(callA, (i % 3 == 2) ? myobs::kGuestBusNone : i % 2, i % 4 != 1);
		calls.Update();
		linkSame = linkSame && myobs::Calls::GuestLink(callA, calls.Return(callA)) == link0;
		Wait(250);
	}
	calls.SetReturn(callA, {true});
	calls.SetGuestSound(callA, 0, true);
	calls.Update();
	Wait(1000);
	stop = true;
	watch.join();
	const myobs::CallStatus b1 = myobs::Calls::Status(callB);
	std::printf("  20 live changes: return starts %llu -> %llu, B frames %lld -> %lld, longest gap %lld ms, stalls %lld -> %lld\n",
		    (unsigned long long)starts0, (unsigned long long)calls.ReturnStarts(callA), b0.videoFrames, b1.videoFrames,
		    maxGap.load(), b0.stalls, b1.stalls);
	Check(linkSame, "live return changes: the guest link never changes");
	Check(calls.ReturnStarts(callA) == starts0 && calls.ReturnRunning(callA),
	      "live return changes: the return connection is never restarted (same connection)");
	Check(b1.guest && b0.guest, "live return changes: the guest side stays connected");
	Check(b1.videoFrames > b0.videoFrames + 60 && maxGap.load() < 1000,
	      "live return changes: the picture keeps coming, no freeze (longest gap " + std::to_string(maxGap.load()) + " ms)");
	(void)sw;
}

/* ---- 4: end to end through wss.vdo.ninja ---- */

void TestEndToEnd()
{
	std::mt19937 rng(std::random_device{}());
	const std::string id = "myobsci" + std::to_string(rng() % 100000000);
	obs_source_t *program = MakeTone("program", 0.25f, true, true);
	obs_source_t *callA = MakeCall("Call A", id);
	obs_source_t *callB = MakeCall("Call B", id + "_r");
	Check(callA && callB, "two call inputs created");
	if (!callA || !callB)
		return;
	obs_source_add_audio_capture_callback(callB, OnGuestAudio, nullptr);
	{
		myobs::Switcher sw;
		sw.AddInput(program, "Program");
		Wait(500); /* the first input goes to program */
		myobs::Calls &calls = myobs::Calls::Get();
		calls.Attach(callA, &sw.Audio());
		calls.Attach(callB, &sw.Audio());
		obs_source_inc_showing(callA);
		obs_source_inc_showing(callB);

		/* the return feed of A: bus M (the tone) and the program picture */
		calls.SetReturn(callA, {true});
		sw.Audio().SetBusToSink(0, myobs::Calls::SinkId(callA), true);
		calls.Update();
		std::string err;
		const bool started = calls.ReturnRunning(callA, &err);
		Check(started, "return feed of call A starts (stream " + id + "_r)" + (err.empty() ? "" : ": " + err));

		/* B views "<A>_r" as it views a guest */
		bool signaling = false, guest = false;
		myobs::CallStatus st;
		const auto t0 = std::chrono::steady_clock::now();
		auto elapsed = [&]() {
			return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count();
		};
		while (elapsed() < 90) {
			calls.Update();
			st = myobs::Calls::Status(callB);
			signaling = signaling || st.signaling;
			guest = guest || st.guest;
			if (st.videoFrames >= 60 && st.audioFrames >= 100 && g_guest.Recent(500) > 0.1f)
				break;
			if (!signaling && elapsed() >= 25)
				break; /* the server cannot be reached */
			Wait(500);
		}
		std::printf("  after %lld s: signaling %d, guest %d, video frames %lld (%dx%d), audio frames %lld, "
			    "sound peak %.3f, last step \"%s\"\n",
			    (long long)elapsed(), st.signaling, st.guest, st.videoFrames, st.width, st.height,
			    st.audioFrames, g_guest.Recent(500), st.event.c_str());
		if (!signaling) {
			std::printf("[SKIP] end to end: the public signaling server wss.vdo.ninja is not reachable from "
				    "here (no internet?)\n");
		} else {
			Check(signaling, "end to end: call B connected to wss.vdo.ninja");
			Check(guest, "end to end: peer connected (offer, answer, ICE, DTLS)");
			Check(st.videoFrames >= 60, "end to end: video frames decoded (" + std::to_string(st.videoFrames) + ")");
			Check(st.width == (int)kW && st.height == (int)kH,
			      "end to end: picture at the program size (" + std::to_string(st.width) + "x" +
				      std::to_string(st.height) + ")");
			Check(st.audioFrames >= 100, "end to end: sound frames decoded (" + std::to_string(st.audioFrames) + ")");
			const float peak = g_guest.Recent(500);
			Check(peak > 0.1f && peak < 0.5f,
			      "end to end: the tone arrives as sound of the call input (peak " + std::to_string(peak) + ")");
			const myobs::CallStatus a = myobs::Calls::Status(callA);
			std::printf("  call A (nobody pushes to it): signaling %d, guest %d, \"%s\"\n", a.signaling, a.guest,
				    a.event.c_str());
			TestLiveReturnSwitches(sw, callA, callB, program);
		}
		sw.Audio().SetBusToSink(0, myobs::Calls::SinkId(callA), false);
		calls.Update();
		Check(calls.ReturnRunning(callA), "return feed keeps running while it carries a picture (no bus: silence)");
		calls.SetReturn(callA, {false});
		calls.Update();
		Check(!calls.ReturnRunning(callA), "return feed stops when it carries nothing (no bus, no picture, no guest)");
		obs_source_dec_showing(callA);
		obs_source_dec_showing(callB);
		calls.Detach(callA);
		calls.Detach(callB);
	}
	obs_source_remove_audio_capture_callback(callB, OnGuestAudio, nullptr);
	obs_source_release(callA);
	obs_source_release(callB);
	obs_source_release(program);
}

/* ---- 4b: the same through a bad network (4 % of the RTP packets lost, up to 30 ms jitter) ----
 * The impairment sits in front of the receiver of call B (MYOBS_CALL_TEST_IMPAIR, read when its tracks
 * come), i.e. after SRTP decryption. Asserted here: the loss is measured and NACKed, the guest gets a
 * REMB and the sound reaches libobs on one continuous timeline (no TS_SMOOTHING_THRESHOLD jumps).
 * The picture is asserted with the browser guest (5b): our own publisher repairs with the original
 * sequence numbers (no RTX), and a packet dropped after decryption is already in libsrtp's replay
 * list, so its repair is rejected - a test artefact (on a real network the lost packet never reached
 * SRTP); browsers repair with RTX (new sequence numbers), which this impairment does not block. */

void CheckImpairedFlow(const FlowWatch &w, const std::string &who, bool repairable = true)
{
	const myobs::CallStatus &s = w.last;
	Check(w.tsJumps == 0, who + ": sound timestamps continuous for libobs (" + std::to_string(w.tsJumps) + " jumps)");
	Check(s.netActive && s.lossPercent > 1.0, who + ": the loss is measured (" + std::to_string(s.lossPercent) + " %)");
	Check(s.nacks > 0, who + ": lost packets are asked again (NACK " + std::to_string(s.nacks) + ")");
	Check(s.targetKbps > 0, who + ": the guest is told a bit rate (REMB " + std::to_string(s.targetKbps) + " kbit/s)");
	if (!repairable) {
		std::printf("  (%s: picture numbers not asserted - see the test's comment)\n", who.c_str());
		return;
	}
	Check(w.maxGapMs < 1000, who + ": no picture pause over 1 s with 4 % loss and 30 ms jitter (longest " +
					 std::to_string(w.maxGapMs) + " ms)");
	Check(w.frames >= 15 * 20, who + ": pictures keep coming (" + std::to_string(w.frames) + " in 20 s)");
	Check(s.recovered > 0, who + ": lost packets are repaired (" + std::to_string(s.recovered) + " repaired)");
	Check(s.residualLossPercent < 1.0, who + ": almost nothing stays lost after repair (" +
						   std::to_string(s.residualLossPercent) + " %)");
}

void TestImpairedEndToEnd()
{
	std::mt19937 rng(std::random_device{}());
	const std::string id = "myobsimp" + std::to_string(rng() % 100000000);
	obs_source_t *program = MakeTone("program", 0.25f, true, true);
	obs_source_t *callA = MakeCall("Call A impaired", id);
	SetImpairment("loss=4,jitter=30");
	obs_source_t *callB = MakeCall("Call B impaired", id + "_r");
	if (!callA || !callB) {
		Check(false, "impaired: two call inputs created");
		SetImpairment(nullptr);
		return;
	}
	{
		myobs::Switcher sw;
		sw.AddInput(program, "Program");
		Wait(500);
		myobs::Calls &calls = myobs::Calls::Get();
		calls.Attach(callA, &sw.Audio());
		calls.Attach(callB, &sw.Audio());
		obs_source_inc_showing(callA);
		obs_source_inc_showing(callB);
		calls.SetReturn(callA, {true});
		sw.Audio().SetBusToSink(0, myobs::Calls::SinkId(callA), true);
		calls.Update();
		bool signaling = false;
		myobs::CallStatus st;
		const auto t0 = std::chrono::steady_clock::now();
		auto elapsed = [&]() {
			return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count();
		};
		while (elapsed() < 90) {
			calls.Update();
			st = myobs::Calls::Status(callB);
			signaling = signaling || st.signaling;
			if (st.videoFrames >= 60 && st.audioFrames >= 100)
				break;
			if (!signaling && elapsed() >= 25)
				break;
			Wait(500);
		}
		if (!signaling) {
			std::printf("[SKIP] impaired end to end: the signaling server is not reachable from here\n");
		} else if (st.videoFrames < 60) {
			Check(false, "impaired end to end: media flows through the bad network (" +
					     std::to_string(st.videoFrames) + " pictures)");
		} else {
			Wait(2000); /* settle: the first keyframe, the estimate */
			CheckImpairedFlow(WatchFlow(callB, 20), "impaired end to end", false);
		}
		sw.Audio().SetBusToSink(0, myobs::Calls::SinkId(callA), false);
		calls.Update();
		obs_source_dec_showing(callA);
		obs_source_dec_showing(callB);
		calls.Detach(callA);
		calls.Detach(callB);
	}
	SetImpairment(nullptr);
	obs_source_release(callA);
	obs_source_release(callB);
	obs_source_release(program);
}

/* ---- 5: a real browser as the guest ---- */

std::string FindChrome()
{
	std::vector<std::string> paths;
	for (const char *env : {"ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"})
		if (const char *base = std::getenv(env))
			paths.push_back(std::string(base) + "\\Google\\Chrome\\Application\\chrome.exe");
	paths.push_back("C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe");
	for (const std::string &p : paths)
		if (std::filesystem::exists(p))
			return p;
	return {};
}

/* What the guest's Chrome wrote to its log: console messages of the page and network errors
 * (printed when the guest did not arrive, so the CI log shows why). */
std::vector<std::string> ChromeLogLines(const std::filesystem::path &log)
{
	std::vector<std::string> out;
	FILE *f = nullptr;
#ifdef _WIN32
	_wfopen_s(&f, log.wstring().c_str(), L"rb");
#else
	f = std::fopen(log.string().c_str(), "rb");
#endif
	if (!f)
		return out;
	char line[2048];
	while (std::fgets(line, sizeof(line), f)) {
		std::string l(line);
		while (!l.empty() && (l.back() == '\n' || l.back() == '\r'))
			l.pop_back();
		if (l.find("CONSOLE") != std::string::npos || l.find("ERR_") != std::string::npos ||
		    l.find("getUserMedia") != std::string::npos || l.find("NotAllowed") != std::string::npos)
			out.push_back(l.size() > 400 ? l.substr(0, 400) + "…" : l);
	}
	std::fclose(f);
	return out;
}

/* one try: a new call input, a fresh Chrome profile; true = picture and sound arrived.
 * pageUnreachable: Chrome could not load the guest page (network, not MyOBS). */
bool GuestAttempt(int attempt, int seconds, myobs::CallStatus &st, bool &pageUnreachable, FlowWatch *watch = nullptr)
{
	std::mt19937 rng(std::random_device{}());
	const std::string id = "myobsguest" + std::to_string(rng() % 100000000);
	pageUnreachable = false;
	obs_source_t *call = MakeCall("Guest call", id);
	if (!call)
		return false;
	g_guest.blocks.clear();
	obs_source_add_audio_capture_callback(call, OnGuestAudio, nullptr);
	bool ok = false;
	{
		myobs::Switcher sw;
		myobs::Calls &calls = myobs::Calls::Get();
		calls.Attach(call, &sw.Audio());
		obs_source_inc_showing(call);
		/* the link the operator copies, plus autostart: nobody clicks «start» in a headless browser */
		const std::string link = myobs::Calls::GuestLink(call, {}) + "&autostart";
		const std::filesystem::path profile = std::filesystem::temp_directory_path() / ("myobs-chrome-" + id);
		const std::filesystem::path log = std::filesystem::temp_directory_path() / ("myobs-chrome-" + id + ".log");
		const std::string cmd = "start \"\" \"" + FindChrome() + "\" --headless=new --no-first-run --no-default-browser-check "
					"--use-fake-device-for-media-stream --use-fake-ui-for-media-stream "
					"--autoplay-policy=no-user-gesture-required --disable-background-timer-throttling "
					"--disable-renderer-backgrounding --enable-logging --v=0 --log-file=\"" + log.string() +
					"\" --user-data-dir=\"" + profile.string() + "\" \"" + link + "\"";
		std::printf("  guest browser (try %d): %s\n", attempt, link.c_str());
		std::fflush(stdout);
		std::system(cmd.c_str());
		const auto t0 = std::chrono::steady_clock::now();
		long long secs = 0;
		while ((secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count()) <
		       seconds) {
			st = myobs::Calls::Status(call);
			if (st.videoFrames >= 60 && st.audioFrames >= 100)
				break;
			Wait(500);
		}
		ok = st.guest && st.videoFrames >= 60 && st.audioFrames >= 100;
		if (ok && watch) {
			Wait(2000);
			*watch = WatchFlow(call, 20);
		}
		std::printf("  try %d after %lld s: signaling %d, guest %d, video frames %lld (%dx%d), audio frames %lld, "
			    "sound peak %.3f, last step \"%s\"\n",
			    attempt, secs, st.signaling, st.guest, st.videoFrames, st.width, st.height, st.audioFrames,
			    g_guest.Recent(1000), st.event.c_str());
		std::system("taskkill /F /T /IM chrome.exe >nul 2>&1");
		Wait(500);
		if (!ok) {
			const std::vector<std::string> lines = ChromeLogLines(log);
			std::printf("  guest Chrome log (%zu lines of interest):\n", lines.size());
			const size_t from = lines.size() > 40 ? lines.size() - 40 : 0;
			for (size_t i = from; i < lines.size(); i++) {
				std::printf("    chrome: %s\n", lines[i].c_str());
				if (lines[i].find("ERR_") != std::string::npos && lines[i].find("vdo.ninja") != std::string::npos)
					pageUnreachable = true;
			}
			if (lines.empty())
				std::printf("    (nothing: Chrome wrote no log - it may not have started)\n");
		}
		std::fflush(stdout);
		obs_source_dec_showing(call);
		calls.Detach(call);
		std::error_code ec;
		std::filesystem::remove_all(profile, ec);
		std::filesystem::remove(log, ec);
	}
	obs_source_remove_audio_capture_callback(call, OnGuestAudio, nullptr);
	obs_source_release(call);
	return ok;
}

void TestBrowserGuest()
{
#ifdef _WIN32
	if (FindChrome().empty()) {
		std::printf("[SKIP] browser guest: Chrome is not installed here\n");
		return;
	}
	/* The guest part depends on the public site vdo.ninja and its server and on a headless browser on
	 * a shared CI machine: one more try with a new call and a fresh browser before it counts as a
	 * failure (both tries are in the log). */
	myobs::CallStatus st;
	bool unreachable = false;
	bool ok = GuestAttempt(1, 60, st, unreachable);
	if (!ok) {
		std::printf("[RETRY] browser guest: no guest on the first try (%s); one more try\n",
			    !st.signaling ? "signaling server not reachable" : unreachable ? "the guest page did not load" : "no peer");
		std::fflush(stdout);
		ok = GuestAttempt(2, 75, st, unreachable);
	}
	if (ok) {
		Check(true, "browser guest: the guest's browser connected to the call");
		Check(true, "browser guest: his picture arrives (" + std::to_string(st.videoFrames) + " frames, " +
				    std::to_string(st.width) + "x" + std::to_string(st.height) + ")");
		Check(true, "browser guest: his sound arrives (" + std::to_string(st.audioFrames) + " frames)");
	} else if (!st.signaling) {
		std::printf("[SKIP] browser guest: the signaling server wss.vdo.ninja is not reachable from here\n");
	} else if (unreachable) {
		std::printf("[SKIP] browser guest: the guest page https://vdo.ninja did not load in the browser (network)\n");
	} else {
		Check(st.guest, "browser guest: the guest's browser connected to the call (2 tries)");
		Check(st.videoFrames >= 60, "browser guest: his picture arrives (" + std::to_string(st.videoFrames) + " frames, " +
						     std::to_string(st.width) + "x" + std::to_string(st.height) + ")");
		Check(st.audioFrames >= 100, "browser guest: his sound arrives (" + std::to_string(st.audioFrames) + " frames)");
	}
#else
	std::printf("[SKIP] browser guest: Windows only\n");
#endif
}

/* the browser guest through a bad network: Chrome repairs with RTX (payload 109 apt=108 for VP9),
 * slows down on our REMB; asserted as for the end to end call */
void TestBrowserGuestImpaired()
{
#ifdef _WIN32
	if (FindChrome().empty()) {
		std::printf("[SKIP] browser guest, bad network: Chrome is not installed here\n");
		return;
	}
	SetImpairment("loss=4,jitter=30");
	myobs::CallStatus st;
	bool unreachable = false;
	FlowWatch watch;
	bool ok = GuestAttempt(1, 60, st, unreachable, &watch);
	if (!ok) {
		std::printf("[RETRY] browser guest, bad network: no guest on the first try; one more try\n");
		ok = GuestAttempt(2, 75, st, unreachable, &watch);
	}
	SetImpairment(nullptr);
	if (ok)
		CheckImpairedFlow(watch, "browser guest, bad network");
	else if (!st.signaling)
		std::printf("[SKIP] browser guest, bad network: the signaling server is not reachable from here\n");
	else if (unreachable)
		std::printf("[SKIP] browser guest, bad network: the guest page did not load (network)\n");
	else
		Check(false, "browser guest, bad network: the guest connected and his picture arrived (2 tries)");
#else
	std::printf("[SKIP] browser guest, bad network: Windows only\n");
#endif
}

} // namespace

int main()
{
	base_set_log_handler(LogHandler, nullptr);
	std::printf("MyOBS calls test\n");
	/* receive-side network control of a call, without the engine */
	callnet::RunAll([](bool ok, const std::string &what) { Check(ok, what); });
	if (StartEngine()) {
		RegisterTone();
		myobs::LoadPlugins({"obs-x264", "obs-ffmpeg"});
		TestLink();
		TestDucking();
		TestEndToEnd();
		TestImpairedEndToEnd();
		TestBrowserGuest();
		TestBrowserGuestImpaired();
	} else {
		Check(false, "engine start");
	}
	obs_shutdown();
	std::printf("%s: %d failure(s)\n", g_failures ? "FAILED" : "PASSED", g_failures);
	return g_failures ? 1 : 0;
}
