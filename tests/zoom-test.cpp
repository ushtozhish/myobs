/* MyOBS Zoom tests: the bridge protocol end to end with the mock bridge (run by CI on every change).
 *
 *   1. units: the SDK JWT (HMAC-SHA256 against RFC 4231), invite links, the JSON lines;
 *   2. the bridge: myobs-zoom-bridge-mock.exe started by the client; authorisation, joining by link,
 *      participants appear, each input shows its participant (by name, «first free» pinned, active
 *      speaker), its pictures arrive in order and its sound is continuous (isolated and mixed), the
 *      return feed reaches the bridge in order without gaps, events (joined, left, speaker, hand,
 *      chat), and a bridge crash: the inputs show «no link with Zoom», the bridge starts again,
 *      joins again and the pictures come back;
 *   3. engine (with libobs): the «Zoom» input renders its participant on the program output frame
 *      by frame in order, its sound reaches the engine, the return picture (program) reaches the bridge.
 *
 * Exit code 0 = all passed.
 */
#include "zoomclient.hpp"
#include "myobs_zoom_ipc.h"
#include "jwt.h"

#ifdef MYOBS_ZOOM_TEST_ENGINE
#include <obs.h>
#include <util/platform.h>
#include "zoombridge.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace z = myobs::zoom;
using myobs_zoom::Msg;

int g_failures = 0;

void Check(bool ok, const std::string &what)
{
	std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what.c_str());
	std::fflush(stdout);
	if (!ok)
		g_failures++;
}

bool WaitFor(const std::function<bool()> &cond, int ms)
{
	const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	while (std::chrono::steady_clock::now() < end) {
		if (cond())
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	return cond();
}

std::string ExeDir()
{
#ifdef _WIN32
	wchar_t buf[MAX_PATH] = {};
	GetModuleFileNameW(nullptr, buf, MAX_PATH);
	std::string p = myobs_zoom::Utf8(buf);
	return p.substr(0, p.find_last_of("\\/") + 1);
#else
	return "./";
#endif
}

/* ---- 1. units ---- */

void TestUnits()
{
	using namespace myobs_zoom;
	Check(HexOf(HmacSha256("Jefe", "what do ya want for nothing?")) ==
		      "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843",
	      "HMAC-SHA256: RFC 4231 test case 2");
	Check(HexOf(HmacSha256(std::string(131, '\xaa'), "Test Using Larger Than Block-Size Key - Hash Key First")) ==
		      "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54",
	      "HMAC-SHA256: RFC 4231 test case 6 (long key)");
	const std::string jwt = MakeSdkJwt("abcClientId", "secret", 1767225600, 7200);
	const size_t d1 = jwt.find('.'), d2 = jwt.rfind('.');
	Check(d1 != std::string::npos && d2 > d1 && jwt.substr(0, d1) == Base64Url("{\"alg\":\"HS256\",\"typ\":\"JWT\"}"),
	      "SDK JWT: header HS256, three parts");
	Check(jwt.substr(d1 + 1, d2 - d1 - 1) ==
		      Base64Url("{\"appKey\":\"abcClientId\",\"sdkKey\":\"abcClientId\",\"iat\":1767225570,\"exp\":1767232770,\"tokenExp\":1767232770}"),
	      "SDK JWT: payload appKey, iat 30 s back, exp after 2 h");
	Check(jwt.substr(d2 + 1) == Base64Url(HmacSha256("secret", jwt.substr(0, d2))), "SDK JWT: signature of header.payload");

	std::string n, pw;
	Check(ParseMeetingLink("https://us02web.zoom.us/j/85012345678?pwd=AbC.1xYz&from=addon", n, pw) && n == "85012345678" &&
		      pw == "AbC.1xYz",
	      "invite link: meeting number and password");
	n.clear();
	pw.clear();
	Check(ParseMeetingLink("850 1234 5678", n, pw) && n == "85012345678" && pw.empty(), "meeting number with spaces");
	Check(!ParseMeetingLink("hello", n, pw), "not a meeting");

	Msg m("chat");
	m.Set("text", "Привет \"мир\"\n\\ ok").Set("n", 42).Set("on", true).Set("x", 0.5);
	Msg back;
	Check(Msg::Parse(m.ToJson(), back) && back.Str("text") == "Привет \"мир\"\n\\ ok" && back.Int("n") == 42 && back.Bool("on") &&
		      back.Num("x") == 0.5 && back.Type() == "chat",
	      "JSON line: round trip (text with quotes, new line, numbers, true)");
	Msg u;
	Check(Msg::Parse("{\"type\":\"x\",\"t\":\"\\u0410\\ud83d\\ude00\",\"z\":null}", u) && u.Str("t") == "А\xF0\x9F\x98\x80" &&
		      u.Has("z"),
	      "JSON line: \\u escapes and a surrogate pair");
	Check(!Msg::Parse("[1,2]", u) && !Msg::Parse("{\"a\":{\"b\":1}}", u), "JSON line: only flat objects");
}

/* ---- 2. the bridge ---- */

struct Seen {
	std::mutex m;
	std::vector<z::Event> events;
	bool Has(z::Event::Kind k, const std::function<bool(const z::Event &)> &f = {})
	{
		std::lock_guard<std::mutex> lock(m);
		for (const z::Event &e : events)
			if (e.kind == k && (!f || f(e)))
				return true;
		return false;
	}
	void Clear()
	{
		std::lock_guard<std::mutex> lock(m);
		events.clear();
	}
};

struct ReadResult {
	int frames = 0, backwards = 0, wrongPerson = 0, gaps = 0;
	uint64_t skipped = 0;
	uint64_t samples = 0;
	int audioGaps = 0, wrongUser = 0;
	uint32_t width = 0;
	float peak = 0;
};

/* reads a slot's block for `ms`: picture codes in order and of the person `index`, sound continuous */
ReadResult ReadSlot(int slot, uint32_t index, uint32_t audioUser, int ms)
{
	ReadResult r;
	myobs_zoom::MediaBlock *b = z::Client::Get().Block(slot);
	if (!b)
		return r;
	uint64_t vc = b->VideoEnd(), ac = b->AudioEnd();
	myobs_zoom::FrameCopy f;
	myobs_zoom::AudioCopy a;
	int last = -1;
	uint64_t next = 0;
	bool first = true;
	const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	while (std::chrono::steady_clock::now() < end) {
		b->Wait(50);
		while (b->ReadVideo(vc, f, &r.skipped)) {
			const int counter = (int)(f.code & 0xFFF);
			if ((f.code >> 12) != index)
				r.wrongPerson++;
			/* the code is also in the picture: the first block row */
			const int y = 8;
			uint32_t px = 0;
			for (int k = 0; k < 16; k++)
				if (f.Plane(0)[(size_t)y * f.linesize[0] + (2 * k + 1) * f.width / 32] > 126)
					px |= 1u << k;
			if (px != f.code)
				r.wrongPerson++;
			if (last >= 0 && counter <= last && last - counter < 2048)
				r.backwards++;
			else if (last >= 0 && counter > last + 1)
				r.gaps++;
			last = counter;
			r.frames++;
			r.width = f.width;
		}
		while (b->ReadAudio(ac, a)) {
			if (a.user != audioUser)
				r.wrongUser++;
			if (!first && a.firstSample != next)
				r.audioGaps++;
			first = false;
			next = a.firstSample + a.frames;
			r.samples += a.frames;
			for (float v : a.data)
				r.peak = std::max(r.peak, std::fabs(v));
		}
	}
	return r;
}

constexpr uint32_t kAnna = 16778240, kBoris = 16779264, kVika = 16780288;

void TestBridge(const std::string &bridgeExe)
{
	z::Client &c = z::Client::Get();
	c.SetLog([](bool warning, const std::string &t) { std::printf("  %s%s\n", warning ? "warning: " : "", t.c_str()); });
	Seen seen;
	const int listener = c.AddListener([&seen](const z::Event &e) {
		std::lock_guard<std::mutex> lock(seen.m);
		seen.events.push_back(e);
	});
	c.Configure(bridgeExe, true);
	c.Start();
	Check(WaitFor([&]() { return c.GetStatus().link == z::Link::Connected; }, 20000), "the mock bridge starts and connects");
	Check(c.GetStatus().backend == "mock", "the bridge says it is the mock");
	c.Send(Msg("mock").Set("action", "manual")); /* no scripted events: the test drives the meeting */
	c.SetCredentials("demoClientId", "demoSecret");
	Check(WaitFor([&]() { return c.GetStatus().authOk; }, 5000), "authorisation answered");

	const int s0 = c.AcquireSlot(), s1 = c.AcquireSlot();
	Check(s0 >= 0 && s1 >= 0 && s0 != s1 && c.Block(s0) && c.Block(s1), "two input slots with shared memory");
	c.SetSlotTarget(s0, "Вика Ли", z::AudioMode::Isolated, 720);
	c.SetSlotTarget(s1, "", z::AudioMode::Mixed, 360);
	z::JoinSettings j;
	j.meeting = "https://us02web.zoom.us/j/85012345678?pwd=abc";
	j.name = "MyOBS Studio";
	c.Join(j);
	Check(WaitFor([&]() { return c.GetStatus().meeting == z::Meeting::InMeeting; }, 5000), "joins the meeting by an invite link");
	Check(c.GetStatus().meetingId == "85012345678", "the meeting number taken from the link");
	Check(WaitFor([&]() { return c.Participants().size() == 3; }, 3000), "three participants appear");
	Check(WaitFor([&]() { return c.Slot(s0).user == kVika && c.Slot(s1).user == kAnna; }, 3000),
	      "input 1 shows «Вика Ли» by name, input 2 the first free participant (Анна)");
	Check(c.Slot(s1).target == "Анна Смирнова" &&
		      seen.Has(z::Event::Kind::SlotPinned, [&](const z::Event &e) { return e.slot == s1 && e.name == "Анна Смирнова"; }),
	      "«first free» is pinned to the participant's name");

	const ReadResult r0 = ReadSlot(s0, 3, kVika, 2500);
	std::printf("  input 1: %d frames %ux, backwards %d, gaps %d, skipped %llu, wrong %d; sound %llu samples, gaps %d, peak %.3f\n",
		    r0.frames, r0.width, r0.backwards, r0.gaps, (unsigned long long)r0.skipped, r0.wrongPerson, (unsigned long long)r0.samples,
		    r0.audioGaps, r0.peak);
	Check(r0.frames >= 50, "input 1: pictures arrive (" + std::to_string(r0.frames) + " in 2.5 s)");
	Check(r0.width == 1280, "input 1: 720p asked, 1280 wide");
	Check(r0.wrongPerson == 0, "input 1: every picture is Вика's (code in the header and in the picture)");
	Check(r0.backwards == 0, "input 1: pictures never go back");
	Check(r0.gaps <= r0.frames / 20, "input 1: pictures in order (gaps within 5 %)");
	Check(r0.samples >= 48000 * 2 && r0.audioGaps == 0 && r0.wrongUser == 0, "input 1: her own sound, continuous");
	const ReadResult r1 = ReadSlot(s1, 1, 0, 1500);
	Check(r1.frames >= 30 && r1.width == 640 && r1.wrongPerson == 0, "input 2: Анна at 360p");
	Check(r1.samples >= 48000 && r1.audioGaps == 0 && r1.wrongUser == 0, "input 2: the meeting's mixed sound, continuous");

	/* events */
	seen.Clear();
	c.Send(Msg("mock").Set("action", "join").Set("user", 99).Set("name", "Тест Тестов"));
	Check(WaitFor([&]() { return seen.Has(z::Event::Kind::Joined, [](const z::Event &e) { return e.user == 99 && e.name == "Тест Тестов"; }); }, 3000),
	      "event: participant joined");
	c.Send(Msg("mock").Set("action", "speak").Set("user", kBoris));
	Check(WaitFor([&]() { return seen.Has(z::Event::Kind::Speaker, [](const z::Event &e) { return e.user == kBoris; }); }, 3000) &&
		      c.GetStatus().speaker == kBoris,
	      "event: active speaker changed");
	c.Send(Msg("mock").Set("action", "hand").Set("user", kAnna).Set("raised", true));
	Check(WaitFor([&]() { return seen.Has(z::Event::Kind::Hand, [](const z::Event &e) { return e.user == kAnna && e.raised; }); }, 3000),
	      "event: hand raised");
	c.Send(Msg("mock").Set("action", "chat").Set("user", kAnna).Set("text", "Вопрос в эфир"));
	Check(WaitFor([&]() { return !c.Chat().empty() && c.Chat().back().text == "Вопрос в эфир" && c.Chat().back().name == "Анна Смирнова"; }, 3000),
	      "event: chat message");
	c.Send(Msg("mock").Set("action", "leave").Set("user", 99));
	Check(WaitFor([&]() { return seen.Has(z::Event::Kind::Left, [](const z::Event &e) { return e.user == 99; }); }, 3000),
	      "event: participant left");

	/* the active speaker as a target */
	const int s2 = c.AcquireSlot();
	c.SetSlotTarget(s2, z::kSpeaker, z::AudioMode::Isolated, 360);
	Check(WaitFor([&]() { return c.Slot(s2).user == kBoris; }, 3000), "input «active speaker» shows Борис");
	c.Send(Msg("mock").Set("action", "speak").Set("user", kAnna));
	Check(WaitFor([&]() { return c.Slot(s2).user == kAnna; }, 3000), "input «active speaker» follows to Анна");
	c.ReleaseSlot(s2);

	/* return feed: coded frames and continuous sound into block "ret" */
	myobs_zoom::MediaBlock *ret = c.ReturnBlock();
	Check(ret != nullptr, "return feed shared memory");
	c.SetReturn(true, true);
	if (ret) {
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		std::vector<uint8_t> y(1280 * 720, 100), uv(640 * 360, 128);
		std::vector<float> tone(480);
		const uint8_t *planes[3] = {y.data(), uv.data(), uv.data()};
		const uint32_t ls[3] = {1280, 640, 640};
		uint64_t samples = 0;
		for (int i = 0; i < 60; i++) {
			ret->WriteVideo(myobs_zoom::kI420, 1280, 720, planes, ls, myobs_zoom::NowNs(), (uint32_t)i + 1);
			for (int k = 0; k < 3; k++) { /* 30 ms of sound per frame (a bit more than real time) */
				for (size_t s = 0; s < tone.size(); s++)
					tone[s] = 0.2f * (float)std::sin((samples + s) * 0.05);
				const float *ap[2] = {tone.data(), tone.data()};
				ret->WriteAudio(ap, 2, 480, 48000, myobs_zoom::NowNs(), samples);
				samples += 480;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(33));
		}
		Check(WaitFor([&]() { return c.GetStatus().returnFrames >= 55 && c.GetStatus().returnChunks >= 170; }, 4000),
		      "return feed: pictures and sound reach the bridge (" + std::to_string(c.GetStatus().returnFrames) + " pictures, " +
			      std::to_string(c.GetStatus().returnChunks) + " chunks)");
		const z::Status st = c.GetStatus();
		Check(st.returnOutOfOrder == 0 && st.returnLastCode == 60, "return feed: pictures in order, the last one arrived");
		Check(st.returnAudioGaps == 0, "return feed: sound without gaps");
	}
	c.SetReturn(false, false);

	/* the bridge dies: «no link», it starts again, joins again, pictures come back */
	seen.Clear();
	c.Send(Msg("mock").Set("action", "crash"));
	Check(WaitFor([&]() { return c.GetStatus().link != z::Link::Connected; }, 5000), "bridge crash noticed");
	{
		const z::Status st = c.GetStatus();
		Check(!st.linkError.empty() && c.Slot(s0).user == 0, "after the crash: the reason is known, inputs show nobody (" + st.linkError + ")");
	}
	Check(WaitFor([&]() { return c.GetStatus().link == z::Link::Connected; }, 20000) && c.GetStatus().restarts >= 1,
	      "the bridge starts again and reconnects");
	Check(WaitFor([&]() { return c.GetStatus().meeting == z::Meeting::InMeeting; }, 8000), "joins the meeting again by itself");
	Check(WaitFor([&]() { return c.Slot(s0).user == kVika && c.Slot(s1).user == kAnna; }, 5000), "inputs get their participants back");
	const ReadResult again = ReadSlot(s0, 3, kVika, 1500);
	Check(again.frames >= 25 && again.wrongPerson == 0 && again.backwards == 0, "pictures of input 1 come again in order");

	c.Leave();
	Check(WaitFor([&]() { return c.GetStatus().meeting == z::Meeting::Idle && c.Participants().empty(); }, 5000),
	      "leaves the meeting: nobody left");
	c.ReleaseSlot(s0);
	c.ReleaseSlot(s1);
	c.RemoveListener(listener);
}

#ifdef MYOBS_ZOOM_TEST_ENGINE
/* ---- 3. engine ---- */

constexpr uint32_t kW = 640, kH = 360;
std::mutex g_mutex;
std::vector<uint32_t> g_codes;
std::atomic<int> g_unreadable{0};
std::atomic<uint64_t> g_audioFrames{0};

void OnFrame(void *, video_data *frame)
{
	uint32_t code = 0;
	bool clean = true;
	for (int b = 0; b < 16; b++) {
		const int x = (2 * b + 1) * (int)kW / 32;
		const uint8_t v = frame->data[0][(size_t)8 * frame->linesize[0] + x];
		if (v > 126)
			code |= 1u << b;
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

void OnAudio(void *, obs_source_t *, const struct audio_data *data, bool)
{
	g_audioFrames += data->frames;
}

void LogHandler(int level, const char *format, va_list args, void *)
{
	if (level > LOG_INFO)
		return;
	char buf[4096];
	std::vsnprintf(buf, sizeof(buf), format, args);
	std::printf("  obs: %s\n", buf);
	std::fflush(stdout);
}

bool StartEngine()
{
	char *exe = os_get_executable_path_ptr("");
	const std::string config = std::string(exe ? exe : "") + "zoom-test-config";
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
	ovi.gpu_conversion = true;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_PARTIAL;
	ovi.scale_type = OBS_SCALE_BICUBIC;
	if (obs_reset_video(&ovi) != OBS_VIDEO_SUCCESS)
		return false;
	obs_audio_info ai = {};
	ai.samples_per_sec = 48000;
	ai.speakers = SPEAKERS_STEREO;
	return obs_reset_audio(&ai);
}

void TestEngine(const std::string &bridgeExe)
{
	base_set_log_handler(LogHandler, nullptr);
	const bool engine = StartEngine();
	Check(engine, "engine starts (software D3D11 on CI)");
	if (!engine)
		return;
	z::Client &c = z::Client::Get();
	c.Configure(bridgeExe, true);
	c.Start();
	Check(WaitFor([&]() { return c.GetStatus().link == z::Link::Connected; }, 20000), "engine: bridge connected");
	c.Send(Msg("mock").Set("action", "manual"));
	z::JoinSettings j;
	j.meeting = "85012345678";
	c.Join(j);
	Check(WaitFor([&]() { return c.GetStatus().meeting == z::Meeting::InMeeting; }, 5000), "engine: in the meeting");

	myobs::RegisterZoomSource();
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "participant", "Борис Ким");
	obs_data_set_string(s, "audio", "isolated");
	obs_data_set_int(s, "resolution", 360); /* the mock draws 640x360: the canvas size, codes stay sharp */
	obs_source_t *src = obs_source_create(myobs::kZoomSourceId, "Zoom 1", s, nullptr);
	obs_data_release(s);
	obs_source_t *autoSrc = obs_source_create(myobs::kZoomSourceId, "Zoom 2", nullptr, nullptr);
	Check(src && autoSrc && myobs::IsZoom(src) && myobs::ZoomSlot(src) >= 0, "engine: «Zoom» inputs created with slots");
	if (!src || !autoSrc)
		return;
	obs_source_add_audio_capture_callback(src, OnAudio, nullptr);
	obs_set_output_source(0, src);
	std::this_thread::sleep_for(std::chrono::milliseconds(800));
	video_scale_info conv = {};
	conv.format = VIDEO_FORMAT_I420;
	conv.width = kW;
	conv.height = kH;
	conv.range = VIDEO_RANGE_PARTIAL;
	conv.colorspace = VIDEO_CS_709;
	g_audioFrames = 0;
	obs_add_raw_video_callback(&conv, OnFrame, nullptr);
	std::this_thread::sleep_for(std::chrono::seconds(3));
	obs_remove_raw_video_callback(OnFrame, nullptr);
	std::vector<uint32_t> codes;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		codes = g_codes;
	}
	int wrong = 0, backwards = 0, repeats = 0, gaps = 0;
	for (size_t i = 0; i < codes.size(); i++) {
		if ((codes[i] >> 12) != 2)
			wrong++;
		if (i) {
			const int d = (int)(codes[i] & 0xFFF) - (int)(codes[i - 1] & 0xFFF);
			if (d < 0 && d > -2048)
				backwards++;
			else if (d == 0)
				repeats++;
			else if (d > 1)
				gaps++;
		}
	}
	std::printf("  program: %zu frames, unreadable %d, wrong %d, backwards %d, repeats %d, gaps %d; sound %llu samples\n",
		    codes.size(), g_unreadable.load(), wrong, backwards, repeats, gaps, (unsigned long long)g_audioFrames.load());
	Check(codes.size() >= 60, "engine: the Zoom input is on the program output");
	Check(wrong == 0 && g_unreadable.load() == 0, "engine: every frame shows Борис (his code), no broken frames");
	Check(backwards == 0, "engine: frames never go back");
	Check(repeats + gaps <= (int)codes.size() / 10, "engine: frame order steady (repeats + gaps within 10 %)");
	Check(g_audioFrames.load() >= 48000 * 2, "engine: his sound reaches the engine");
	const myobs::ZoomInputStatus st = myobs::ZoomStatus(src);
	Check(st.zoom && st.linked && st.inMeeting && st.participant == "Борис Ким" && st.frames > 0, "engine: input status (linked, in the meeting, Борис)");
	obs_data_t *as = obs_source_get_settings(autoSrc);
	const std::string pinned = obs_data_get_string(as, "participant");
	obs_data_release(as);
	Check(pinned == "Анна Смирнова", "engine: the second input took the first free participant and keeps the name (" + pinned + ")");

	/* the return picture: the program, made by its own view, reaches the bridge */
	myobs::ZoomReturnSpec spec;
	spec.video = true;
	spec.source = myobs::ReturnVideo::Program;
	myobs::ZoomSetReturnSpec(spec);
	c.SetReturn(true, false);
	const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
	while (std::chrono::steady_clock::now() < end) {
		myobs::ZoomUpdate();
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	Check(myobs::ZoomReturnVideoRunning(), "engine: the return picture runs while in the meeting");
	Check(WaitFor([&]() { return c.GetStatus().returnFrames >= 30; }, 3000) && c.GetStatus().returnOutOfOrder == 0,
	      "engine: the program reaches the bridge as the return picture (" + std::to_string(c.GetStatus().returnFrames) + " frames)");
	myobs::ZoomSetReturnSpec(myobs::ZoomReturnSpec{false});
	myobs::ZoomUpdate();
	Check(!myobs::ZoomReturnVideoRunning(), "engine: the return picture stops when not wanted");

	obs_set_output_source(0, nullptr);
	obs_source_remove_audio_capture_callback(src, OnAudio, nullptr);
	obs_source_release(src);
	obs_source_release(autoSrc);
	myobs::ZoomShutdown();
	obs_shutdown();
}
#endif

} // namespace

int main()
{
	TestUnits();
	const std::string bridge = ExeDir() + "myobs-zoom-bridge-mock.exe";
	TestBridge(bridge);
	z::Client::Get().Stop();
#ifdef MYOBS_ZOOM_TEST_ENGINE
	TestEngine(bridge);
#endif
	std::printf("%s: %d failed\n", g_failures ? "ZOOM TESTS FAILED" : "zoom tests passed", g_failures);
	return g_failures ? 1 : 0;
}
