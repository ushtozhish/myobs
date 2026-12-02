// MyOBS Zoom Bridge - the helper process between MyOBS and a Zoom meeting.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 MyOBS contributors. See bridges/zoom/LICENSE.
//
//   myobs-zoom-bridge.exe --session <id> [--mock] [--log <file>]
//
// MyOBS starts it with the session id of its pipe and shared memory (myobs_zoom_ipc.h). The bridge
// connects to the pipe, answers «hello», and then does what MyOBS asks: authorise the SDK, join or
// host the meeting, put participants' video and sound into the input blocks, send the return feed.
// It exits when MyOBS closes the pipe (MyOBS also keeps it in a job object that ends with MyOBS).
#include "backend.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <mmsystem.h>
#else
#include <unistd.h>
#endif

namespace myobs_zoom {
namespace {

#ifdef _WIN32
constexpr UINT kWmPipe = WM_APP + 1;
#endif

struct SlotData {
	std::unique_ptr<MediaBlock> block;
	std::mutex m;
	uint32_t user = 0;
	enum class Audio { None, Isolated, Mixed } audio = Audio::Isolated;
	uint64_t samples = 0; // running sample number written
	int resolution = 1080;
};

class Bridge final : public Host {
public:
	Bridge(std::string session, std::unique_ptr<Backend> backend, FILE *log)
		: session_(std::move(session)), backend_(std::move(backend)), log_(log)
	{
		for (auto &s : slots_)
			s = std::make_unique<SlotData>();
	}

	int Run()
	{
#ifdef _WIN32
		mainThread_ = GetCurrentThreadId();
		MSG dummy;
		PeekMessageW(&dummy, nullptr, WM_USER, WM_USER, PM_NOREMOVE); /* the thread's message queue */
#endif
		if (!pipe_.Connect(Pipe::PipeName(session_), 10000)) {
			Log("no pipe to MyOBS");
			return 2;
		}
		std::string error;
		if (!backend_->Start(this, error)) {
			Msg m("hello");
			m.Set("version", kProtocolVersion).Set("backend", backend_->Name()).Set("error", error);
			pipe_.Send(m);
			Log("backend did not start: " + error);
			return 3;
		}
		reader_ = std::thread([this]() { ReadLoop(); });
		while (running_) {
#ifdef _WIN32
			/* the SDK works through this thread's Windows messages */
			MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
			MSG msg;
			while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
				if (msg.message == kWmPipe && msg.hwnd == nullptr) {
					Drain();
					continue;
				}
				if (msg.message == WM_QUIT)
					running_ = false;
				TranslateMessage(&msg);
				DispatchMessageW(&msg);
			}
#else
			{
				std::unique_lock<std::mutex> lock(queueMutex_);
				wake_.wait_for(lock, std::chrono::milliseconds(20), [this]() { return !queue_.empty(); });
			}
#endif
			Drain();
			backend_->Tick();
		}
		backend_->Leave();
		backend_->Stop();
		StopReturn();
		pipe_.Close();
		if (reader_.joinable())
			reader_.join();
		return 0;
	}

	/* ---- Host ---- */

	void Send(const Msg &m) override { pipe_.Send(m); }

	void Log(const std::string &text) override
	{
		if (log_) {
			std::fprintf(log_, "%s\n", text.c_str());
			std::fflush(log_);
		}
		if (pipe_.Open())
			pipe_.Send(Msg("log").Set("text", text));
	}

	void Video(int slot, const uint8_t *y, const uint8_t *u, const uint8_t *v, uint32_t strideY, uint32_t strideU, uint32_t strideV,
		   uint32_t width, uint32_t height, uint64_t timestampNs, uint32_t code, uint32_t user, bool fullRange) override
	{
		if (slot < 0 || slot >= kMaxSlots)
			return;
		SlotData &s = *slots_[slot];
		std::lock_guard<std::mutex> lock(s.m);
		if (!s.block || s.user != user)
			return;
		const uint8_t *planes[3] = {y, u, v};
		const uint32_t ls[3] = {strideY, strideU, strideV};
		s.block->WriteVideo(kI420, width, height, planes, ls, timestampNs, code, user, fullRange);
	}

	void SlotState(int slot, uint32_t user, const char *state, uint32_t width, uint32_t height) override
	{
		Msg m("slot");
		m.Set("slot", slot).Set("user", user).Set("state", state).Set("width", width).Set("height", height);
		Send(m);
	}

	void Audio(uint32_t user, const float *interleaved, uint32_t frames, uint32_t channels, uint32_t sampleRate,
		   uint64_t timestampNs) override
	{
		if (!frames || !channels || channels > kAudioMaxChannels)
			return;
		for (auto &sp : slots_) {
			SlotData &s = *sp;
			std::lock_guard<std::mutex> lock(s.m);
			if (!s.block)
				continue;
			const bool want = user == 0 ? s.audio == SlotData::Audio::Mixed
						    : s.audio == SlotData::Audio::Isolated && s.user == user && user != 0;
			if (!want)
				continue;
			uint32_t done = 0;
			while (done < frames) {
				const uint32_t n = std::min(frames - done, kAudioMaxFrames);
				planar_.resize((size_t)n * channels);
				for (uint32_t c = 0; c < channels; c++)
					for (uint32_t i = 0; i < n; i++)
						planar_[(size_t)c * n + i] = interleaved[(size_t)(done + i) * channels + c];
				const float *planes[kAudioMaxChannels] = {planar_.data(), channels > 1 ? planar_.data() + n : nullptr};
				const uint64_t ts = timestampNs + (uint64_t)done * 1000000000ULL / sampleRate;
				s.block->WriteAudio(planes, channels, n, sampleRate, ts, s.samples, user);
				s.samples += n;
				done += n;
			}
		}
	}

private:
	void ReadLoop()
	{
		std::string line;
		for (;;) {
			const int r = pipe_.ReadLine(line, 500);
			if (r < 0)
				break;
			if (r == 0)
				continue;
			Msg m;
			if (!Msg::Parse(line, m)) {
				Log("bad message: " + line.substr(0, 200));
				continue;
			}
			{
				std::lock_guard<std::mutex> lock(queueMutex_);
				queue_.push_back(std::move(m));
			}
			Wake();
		}
		/* MyOBS has gone: leave and exit */
		{
			std::lock_guard<std::mutex> lock(queueMutex_);
			queue_.push_back(Msg("bye"));
		}
		Wake();
	}

	void Wake()
	{
#ifdef _WIN32
		PostThreadMessageW(mainThread_, kWmPipe, 0, 0);
#else
		wake_.notify_one();
#endif
	}

	void Drain()
	{
		for (;;) {
			Msg m;
			{
				std::lock_guard<std::mutex> lock(queueMutex_);
				if (queue_.empty())
					return;
				m = std::move(queue_.front());
				queue_.pop_front();
			}
			Handle(m);
		}
	}

	void Handle(const Msg &m)
	{
		const std::string t = m.Type();
		if (t == "hello") {
			Msg r("hello");
			r.Set("version", kProtocolVersion).Set("backend", backend_->Name()).Set("sdk_version", backend_->Version());
#ifdef _WIN32
			r.Set("pid", (unsigned)GetCurrentProcessId());
#else
			r.Set("pid", (unsigned)getpid());
#endif
			Send(r);
		} else if (t == "auth") {
			backend_->Auth(m.Str("client_id"), m.Str("client_secret"));
		} else if (t == "join") {
			JoinRequest j;
			j.meeting = m.Str("meeting");
			j.password = m.Str("password");
			j.name = m.Str("name", "MyOBS");
			j.zak = m.Str("zak");
			j.obf = m.Str("obf");
			j.host = m.Bool("host");
			j.capture = m.Str("capture", "recording");
			j.sampleRate = (int)m.Int("sample_rate", 48000);
			backend_->Join(j);
		} else if (t == "leave") {
			backend_->Leave();
		} else if (t == "subscribe") {
			const int slot = (int)m.Int("slot", -1);
			if (slot < 0 || slot >= kMaxSlots)
				return;
			SlotData &s = *slots_[slot];
			const uint32_t user = (uint32_t)m.Int("user");
			const std::string audio = m.Str("audio", "isolated");
			const int res = (int)m.Int("resolution", 1080);
			{
				std::lock_guard<std::mutex> lock(s.m);
				if (!s.block) {
					s.block = std::make_unique<MediaBlock>();
					if (!s.block->Open(MediaBlock::MappingName(session_, "in" + std::to_string(slot)))) {
						s.block.reset();
						Log("slot " + std::to_string(slot) + ": shared memory not found");
					}
				}
				s.user = user;
				s.audio = audio == "mixed" ? SlotData::Audio::Mixed : audio == "none" ? SlotData::Audio::None
												 : SlotData::Audio::Isolated;
				s.resolution = res;
			}
			backend_->Subscribe(slot, user, res);
		} else if (t == "unsubscribe") {
			const int slot = (int)m.Int("slot", -1);
			if (slot < 0 || slot >= kMaxSlots)
				return;
			backend_->Unsubscribe(slot);
			SlotData &s = *slots_[slot];
			std::lock_guard<std::mutex> lock(s.m);
			s.block.reset();
			s.user = 0;
		} else if (t == "return") {
			const bool video = m.Bool("video"), audio = m.Bool("audio");
			if (video || audio)
				StartReturn();
			else
				StopReturn();
			backend_->SetReturn(video, audio);
		} else if (t == "chat_send") {
			backend_->SendChat(m.Str("text"));
		} else if (t == "mock") {
			if (m.Str("action") == "crash") {
				Log("mock: crash on request");
#ifdef _WIN32
				TerminateProcess(GetCurrentProcess(), 3);
#else
				_exit(3);
#endif
			}
			backend_->Mock(m);
		} else if (t == "bye") {
			running_ = false;
		}
	}

	/* the return feed: block "ret" read on a thread of its own, handed to the backend */
	void StartReturn()
	{
		if (returnThread_.joinable())
			return;
		returnRun_ = true;
		returnThread_ = std::thread([this]() {
			MediaBlock block;
			const std::string name = MediaBlock::MappingName(session_, "ret");
			uint64_t vCursor = 0, aCursor = 0, frames = 0, chunks = 0, outOfOrder = 0, gaps = 0, skipped = 0;
			uint32_t lastCode = 0;
			uint64_t nextSample = 0;
			bool firstAudio = true;
			auto lastStats = std::chrono::steady_clock::now();
			FrameCopy f;
			AudioCopy a;
			while (returnRun_) {
				if (!block.Valid()) {
					if (!block.Open(name)) {
						std::this_thread::sleep_for(std::chrono::milliseconds(100));
						continue;
					}
					vCursor = block.VideoEnd();
					aCursor = block.AudioEnd();
				}
				block.Wait(50);
				while (block.ReadVideo(vCursor, f, &skipped)) {
					if (f.code && lastCode && f.code <= lastCode)
						outOfOrder++;
					if (f.code)
						lastCode = f.code;
					frames++;
					backend_->ReturnVideo(f);
				}
				while (block.ReadAudio(aCursor, a)) {
					if (!firstAudio && a.firstSample != nextSample)
						gaps++;
					firstAudio = false;
					nextSample = a.firstSample + a.frames;
					chunks++;
					backend_->ReturnAudio(a);
				}
				const auto now = std::chrono::steady_clock::now();
				if (now - lastStats > std::chrono::milliseconds(500)) {
					lastStats = now;
					Msg s("return_stats");
					s.Set("video_frames", (unsigned long long)frames).Set("audio_chunks", (unsigned long long)chunks);
					s.Set("out_of_order", (unsigned long long)outOfOrder).Set("last_code", lastCode);
					s.Set("audio_gaps", (unsigned long long)gaps).Set("skipped", (unsigned long long)skipped);
					Send(s);
				}
			}
		});
	}

	void StopReturn()
	{
		returnRun_ = false;
		if (returnThread_.joinable())
			returnThread_.join();
	}

	std::string session_;
	std::unique_ptr<Backend> backend_;
	FILE *log_ = nullptr;
	Pipe pipe_;
#ifdef _WIN32
	DWORD mainThread_ = 0;
#else
	std::condition_variable wake_;
#endif
	std::atomic<bool> running_{true};
	std::thread reader_;
	std::mutex queueMutex_;
	std::deque<Msg> queue_;
	std::unique_ptr<SlotData> slots_[kMaxSlots];
	std::vector<float> planar_;
	std::thread returnThread_;
	std::atomic<bool> returnRun_{false};
};

} // namespace
} // namespace myobs_zoom

int main(int argc, char **argv)
{
	using namespace myobs_zoom;
	std::string session, logPath;
	bool mock = false;
	for (int i = 1; i < argc; i++) {
		const std::string a = argv[i];
		if (a == "--session" && i + 1 < argc)
			session = argv[++i];
		else if (a == "--log" && i + 1 < argc)
			logPath = argv[++i];
		else if (a == "--mock")
			mock = true;
		else if (a == "--version") {
			std::printf("MyOBS Zoom Bridge, protocol %d\n", kProtocolVersion);
			return 0;
		}
	}
	if (session.empty()) {
		std::fprintf(stderr, "usage: myobs-zoom-bridge --session <id> [--mock] [--log <file>]\n");
		return 1;
	}
	FILE *log = logPath.empty() ? nullptr : std::fopen(logPath.c_str(), "a");
#ifdef MYOBS_ZOOM_WITH_SDK
	std::unique_ptr<Backend> backend = mock ? MakeMockBackend() : MakeSdkBackend();
#else
	(void)mock;
	std::unique_ptr<Backend> backend = MakeMockBackend();
#endif
#ifdef _WIN32
	timeBeginPeriod(1);
#endif
	int code = 0;
	{
		Bridge bridge(session, std::move(backend), log);
		code = bridge.Run();
	}
#ifdef _WIN32
	timeEndPeriod(1);
#endif
	if (log)
		std::fclose(log);
	return code;
}
