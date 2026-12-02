// MyOBS Zoom Bridge - the mock meeting: synthetic participants, no Zoom needed.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 MyOBS contributors. See bridges/zoom/LICENSE.
//
// Same protocol as the real bridge, so MyOBS, its tests and its demo screenshots run without the
// Zoom SDK. The meeting: three participants with their own colour and tone, a fourth who comes and
// goes, the active speaker changes every 4 s, a hand goes up and down, chat messages come. Every
// picture carries a frame code (16 black / white blocks in the top 16 rows: participant number in
// bits 12-15, frame counter in bits 0-11; also in the frame header), every sound chunk its running
// sample number, so the tests check order and continuity. «mock» messages drive it by hand.
#include "backend.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace myobs_zoom {
namespace {

constexpr double kPi = 3.14159265358979323846;

struct Person {
	uint32_t user;
	std::string name;
	uint8_t y, u, v;  // background colour
	double tone;      // Hz
	bool present = false;
	bool hand = false;
	bool video = true;
	bool muted = false;
	bool host = false;
	bool self = false;
	int order = 0;
	double phase = 0.0;
};

class MockBackend final : public Backend {
public:
	std::string Name() const override { return "mock"; }
	std::string Version() const override { return "mock 1"; }

	bool Start(Host *host, std::string &) override
	{
		host_ = host;
		people_ = {
			{16778240, "Анна Смирнова", 120, 110, 160, 330.0},
			{16779264, "Борис Ким", 105, 150, 100, 440.0},
			{16780288, "Вика Ли", 130, 165, 120, 550.0},
			{16781312, "Гость из Алматы", 115, 120, 140, 660.0},
		};
		people_[0].host = true;
		media_ = std::thread([this]() { MediaLoop(); });
		return true;
	}

	void Auth(const std::string &clientId, const std::string &) override
	{
		Msg m("auth");
		m.Set("ok", true).Set("error", clientId.empty() ? "mock: no Client ID needed" : "");
		host_->Send(m);
	}

	void Join(const JoinRequest &r) override
	{
		if (state_ != "idle" && state_ != "ended" && state_ != "failed")
			Leave();
		if (r.meeting.empty() || r.meeting == "0") {
			Status("failed", "no meeting number", 1);
			return;
		}
		meeting_ = r.meeting;
		selfName_ = r.name.empty() ? "MyOBS" : r.name;
		hostMode_ = r.host;
		Status("joining");
		joinAt_ = Now() + 0.4;
	}

	void Leave() override
	{
		if (state_ == "in_meeting" || state_ == "joining") {
			std::lock_guard<std::mutex> lock(m_);
			for (Person &p : people_)
				if (p.present) {
					p.present = false;
					host_->Send(Msg("left").Set("user", p.user).Set("name", p.name));
				}
			speaker_ = 0;
		}
		joinAt_ = 0;
		Status("idle");
	}

	void Subscribe(int slot, uint32_t user, int resolution) override
	{
		std::lock_guard<std::mutex> lock(m_);
		Sub &s = subs_[slot];
		s.user = user;
		s.resolution = resolution;
		s.counter = 0;
		const Person *p = FindLocked(user);
		const bool ok = p && p->present && p->video;
		const auto [w, h] = Size(resolution);
		host_->SlotState(slot, user, user == 0 ? "waiting" : ok ? "ok" : "no_video", ok ? w : 0, ok ? h : 0);
	}

	void Unsubscribe(int slot) override
	{
		std::lock_guard<std::mutex> lock(m_);
		subs_.erase(slot);
	}

	void SetReturn(bool video, bool audio) override
	{
		returnVideo_ = video;
		returnAudio_ = audio;
		if (video)
			host_->Send(Msg("return_format").Set("width", 1280).Set("height", 720).Set("fps", 30));
	}

	void ReturnVideo(const FrameCopy &) override {}  /* counted by the host (return_stats) */
	void ReturnAudio(const AudioCopy &) override {}

	void SendChat(const std::string &text) override
	{
		host_->Send(Msg("chat").Set("user", 1000).Set("name", selfName_).Set("text", text).Set("time", (long long)std::time(nullptr)));
	}

	void Tick() override
	{
		const double t = Now();
		if (joinAt_ > 0 && t >= joinAt_) {
			joinAt_ = 0;
			start_ = t;
			nextEvent_ = 0;
			Status("in_meeting");
			{
				std::lock_guard<std::mutex> lock(m_);
				for (int i = 0; i < 3; i++)
					Arrive(people_[i]);
			}
			Speaker(people_[0].user);
		}
		if (state_ != "in_meeting" || manual_)
			return;
		/* the script: one event at a time, every second of the meeting */
		const int sec = (int)(t - start_);
		while (nextEvent_ <= sec) {
			Script(nextEvent_);
			nextEvent_++;
		}
	}

	void Mock(const Msg &m) override
	{
		const std::string a = m.Str("action");
		const uint32_t user = (uint32_t)m.Int("user");
		std::lock_guard<std::mutex> lock(m_);
		if (a == "manual") {
			manual_ = true;
		} else if (a == "auto") {
			manual_ = false;
		} else if (a == "join") {
			Person *p = FindLocked(user);
			if (!p && !m.Str("name").empty()) {
				people_.push_back({user, m.Str("name"), 110, 128, 128, 700.0 + 50.0 * people_.size()});
				p = &people_.back();
			}
			if (p && !p->present)
				Arrive(*p);
		} else if (a == "leave") {
			if (Person *p = FindLocked(user))
				Depart(*p);
		} else if (a == "speak") {
			SpeakerLocked(user);
		} else if (a == "hand") {
			if (Person *p = FindLocked(user))
				HandLocked(*p, m.Bool("raised", true));
		} else if (a == "video") {
			if (Person *p = FindLocked(user)) {
				p->video = m.Bool("on", true);
				Announce(*p);
			}
		} else if (a == "chat") {
			const Person *p = FindLocked(user);
			host_->Send(Msg("chat").Set("user", user).Set("name", p ? p->name : "?").Set("text", m.Str("text")).Set("time", (long long)std::time(nullptr)));
		}
	}

	void Stop() override
	{
		run_ = false;
		if (media_.joinable())
			media_.join();
	}

	~MockBackend() override { Stop(); }

private:
	struct Sub {
		uint32_t user = 0;
		int resolution = 1080;
		uint32_t counter = 0;
	};

	static double Now()
	{
		using namespace std::chrono;
		return duration<double>(steady_clock::now().time_since_epoch()).count();
	}

	static std::pair<uint32_t, uint32_t> Size(int resolution)
	{
		/* the mock draws at most 720p (CPU of the CI machine); 360p when asked */
		return resolution <= 360 ? std::make_pair(640u, 360u) : std::make_pair(1280u, 720u);
	}

	void Status(const std::string &state, const std::string &error = "", int code = 0)
	{
		state_ = state;
		live_ = state == "in_meeting";
		Msg m("status");
		m.Set("state", state).Set("meeting", meeting_).Set("host", hostMode_).Set("error", error).Set("code", code);
		m.Set("raw", state == "in_meeting" ? "ok" : "none");
		host_->Send(m);
	}

	Person *FindLocked(uint32_t user)
	{
		for (Person &p : people_)
			if (p.user == user)
				return &p;
		return nullptr;
	}

	void Announce(const Person &p)
	{
		Msg m("participant");
		m.Set("user", p.user).Set("name", p.name).Set("video", p.video).Set("muted", p.muted);
		m.Set("talking", p.user == speaker_).Set("hand", p.hand).Set("host", p.host).Set("self", p.self).Set("order", p.order);
		host_->Send(m);
		for (auto &[slot, s] : subs_)
			if (s.user == p.user) {
				const auto [w, h] = Size(s.resolution);
				host_->SlotState(slot, p.user, p.present ? (p.video ? "ok" : "no_video") : "waiting", w, h);
			}
	}

	void Arrive(Person &p)
	{
		p.present = true;
		p.order = ++order_;
		Announce(p);
	}

	void Depart(Person &p)
	{
		if (!p.present)
			return;
		p.present = false;
		p.hand = false;
		host_->Send(Msg("left").Set("user", p.user).Set("name", p.name));
		for (auto &[slot, s] : subs_)
			if (s.user == p.user)
				host_->SlotState(slot, p.user, "waiting");
		if (speaker_ == p.user)
			SpeakerLocked(0);
	}

	void HandLocked(Person &p, bool raised)
	{
		if (p.hand == raised)
			return;
		p.hand = raised;
		host_->Send(Msg("hand").Set("user", p.user).Set("raised", raised));
		Announce(p);
	}

	void SpeakerLocked(uint32_t user)
	{
		if (speaker_ == user)
			return;
		const uint32_t old = speaker_;
		speaker_ = user;
		host_->Send(Msg("speaker").Set("user", user));
		for (Person &p : people_)
			if (p.present && (p.user == old || p.user == user))
				Announce(p);
	}

	void Speaker(uint32_t user)
	{
		std::lock_guard<std::mutex> lock(m_);
		SpeakerLocked(user);
	}

	/* 40-second cycle: speakers every 4 s, a hand at 8..14 s, a guest from 6 to 26 s, chat at 10 and 30 s */
	void Script(int sec)
	{
		std::lock_guard<std::mutex> lock(m_);
		const int c = sec % 40;
		if (sec > 0 && c % 4 == 0) {
			std::vector<uint32_t> present;
			for (const Person &p : people_)
				if (p.present)
					present.push_back(p.user);
			if (!present.empty())
				SpeakerLocked(present[(size_t)(sec / 4) % present.size()]);
		}
		if (c == 6)
			Arrive(people_[3]);
		if (c == 26)
			Depart(people_[3]);
		if (c == 8)
			HandLocked(people_[1], true);
		if (c == 14)
			HandLocked(people_[1], false);
		if (c == 10 || c == 30) {
			const Person &p = people_[c == 10 ? 0 : 2];
			host_->Send(Msg("chat").Set("user", p.user).Set("name", p.name)
					    .Set("text", c == 10 ? "Добрый вечер! Вопрос к гостю студии: когда выйдет второй сезон?"
								 : "Спасибо за эфир, всё отлично видно и слышно")
					    .Set("time", (long long)std::time(nullptr)));
		}
	}

	/* ---- pictures and sound, 30 frames / 100 sound chunks a second ---- */

	void Draw(const Person &p, uint32_t w, uint32_t h, uint32_t code, uint32_t frame)
	{
		const uint32_t cw = w / 2, ch = h / 2;
		const uint64_t key = (uint64_t)p.user << 32 | (uint64_t)w << 16 | h;
		std::vector<uint8_t> &base = bases_[key];
		if (base.size() != (size_t)w * h) { /* a person: head and shoulders, lighter than the background */
			base.assign((size_t)w * h, p.y);
			const double cx = w * 0.5, cy = h * 0.46, r = h * 0.17;
			for (uint32_t yy = 0; yy < h; yy++)
				for (uint32_t xx = 0; xx < w; xx++) {
					const double dx = xx - cx, dy = yy - cy;
					const bool head = dx * dx + dy * dy < r * r;
					const double sx = (xx - cx) / (h * 0.36), sy = (yy - h * 1.02) / (h * 0.36);
					const bool body = sx * sx + sy * sy < 1.0;
					if (head || body)
						base[(size_t)yy * w + xx] = (uint8_t)std::min(235, p.y + (head ? 70 : 45));
				}
		}
		y_ = base;
		u_.assign((size_t)cw * ch, p.u);
		v_.assign((size_t)cw * ch, p.v);
		const bool talking = p.user == speaker_;
		/* a slow light sweep: the picture moves */
		const uint32_t bx = (frame * 6) % w;
		for (uint32_t yy = 16; yy < h; yy++)
			for (uint32_t xx = bx; xx < std::min(w, bx + w / 40); xx++)
				y_[(size_t)yy * w + xx] = (uint8_t)std::min(235, y_[(size_t)yy * w + xx] + 25);
		/* talking: a green frame; hand raised: a yellow square */
		auto box = [&](uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint8_t Y, uint8_t U, uint8_t V) {
			for (uint32_t yy = y0; yy < y1 && yy < h; yy++)
				for (uint32_t xx = x0; xx < x1 && xx < w; xx++) {
					y_[(size_t)yy * w + xx] = Y;
					u_[(size_t)(yy / 2) * cw + xx / 2] = U;
					v_[(size_t)(yy / 2) * cw + xx / 2] = V;
				}
		};
		if (talking) {
			const uint32_t b = h / 60 * 2;
			box(0, 16, w, 16 + b, 150, 54, 34);
			box(0, h - b, w, h, 150, 54, 34);
			box(0, 16, b, h, 150, 54, 34);
			box(w - b, 16, w, h, 150, 54, 34);
		}
		if (p.hand)
			box(w - h / 6, h / 10, w - h / 12, h / 10 + h / 12, 210, 16, 146);
		/* the frame code in the top 16 rows */
		const uint32_t bw = w / 16;
		for (uint32_t yy = 0; yy < 16; yy++)
			for (uint32_t xx = 0; xx < w; xx++)
				y_[(size_t)yy * w + xx] = ((code >> std::min(15u, xx / bw)) & 1) ? 235 : 16;
		for (uint32_t yy = 0; yy < 8; yy++)
			for (uint32_t xx = 0; xx < cw; xx++) {
				u_[(size_t)yy * cw + xx] = 128;
				v_[(size_t)yy * cw + xx] = 128;
			}
	}

	void MediaLoop()
	{
		using namespace std::chrono;
		const auto t0 = steady_clock::now();
		uint64_t videoTicks = 0, audioTicks = 0;
		std::vector<float> one(480), mix(480);
		while (run_) {
			const double elapsed = duration<double>(steady_clock::now() - t0).count();
			if (live_) {
				while ((double)audioTicks / 100.0 <= elapsed) { /* 10 ms of sound */
					const uint64_t ts = NowNs();
					std::fill(mix.begin(), mix.end(), 0.0f);
					std::lock_guard<std::mutex> lock(m_);
					for (Person &p : people_) {
						if (!p.present)
							continue;
						const double amp = p.user == speaker_ ? 0.25 : 0.03;
						for (size_t i = 0; i < one.size(); i++) {
							one[i] = (float)(amp * std::sin(p.phase));
							p.phase += 2.0 * kPi * p.tone / 48000.0;
							if (p.phase > 2.0 * kPi)
								p.phase -= 2.0 * kPi;
							mix[i] += one[i];
						}
						host_->Audio(p.user, one.data(), (uint32_t)one.size(), 1, 48000, ts);
					}
					host_->Audio(0, mix.data(), (uint32_t)mix.size(), 1, 48000, ts);
					audioTicks++;
				}
				if ((double)videoTicks / 30.0 <= elapsed) {
					const uint64_t ts = NowNs();
					std::lock_guard<std::mutex> lock(m_);
					for (auto &[slot, s] : subs_) {
						const Person *p = FindLocked(s.user);
						if (!p || !p->present || !p->video)
							continue;
						const auto [w, h] = Size(s.resolution);
						const uint32_t index = (uint32_t)(p - people_.data()) + 1;
						const uint32_t code = ((index & 0xF) << 12) | (s.counter & 0xFFF);
						Draw(*p, w, h, code, s.counter);
						s.counter++;
						host_->Video(slot, y_.data(), u_.data(), v_.data(), w, w / 2, w / 2, w, h, ts, code, p->user, false);
					}
					videoTicks++;
					while ((double)videoTicks / 30.0 <= elapsed) /* behind: drop, do not catch up */
						videoTicks++;
				}
			} else {
				audioTicks = (uint64_t)(elapsed * 100.0) + 1;
				videoTicks = (uint64_t)(elapsed * 30.0) + 1;
			}
			std::this_thread::sleep_for(milliseconds(2));
		}
	}

	Host *host_ = nullptr;
	std::mutex m_;
	std::vector<Person> people_;
	std::map<int, Sub> subs_;
	std::atomic<bool> run_{true};
	std::thread media_;
	std::string state_ = "idle";
	std::atomic<bool> live_{false};
	std::string meeting_, selfName_ = "MyOBS";
	bool hostMode_ = false;
	bool manual_ = false;
	bool returnVideo_ = false, returnAudio_ = false;
	double joinAt_ = 0, start_ = 0;
	int nextEvent_ = 0;
	int order_ = 0;
	uint32_t speaker_ = 0;
	std::vector<uint8_t> y_, u_, v_;
	std::map<uint64_t, std::vector<uint8_t>> bases_;
};

} // namespace

std::unique_ptr<Backend> MakeMockBackend()
{
	return std::make_unique<MockBackend>();
}

} // namespace myobs_zoom
