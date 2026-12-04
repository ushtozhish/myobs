/* Clip: the on-air play mode and the off-air rule are two independent settings (plugins/myobs-clip;
 * included by myobs-tests.cpp after the other test headers).
 *
 * On air the play mode says HOW the clip plays (once, loop, ping-pong); off air the rule says WHETHER it plays:
 * «from the start» stands on the in point, «pause» stands where it left the air, «keep playing» runs in its play
 * mode. The play mode never makes it play off air; Preview never plays it; an explicit off-air play
 * (media/play) lasts until the clip goes on air. Frame checks on the clip's play head (get_clip_info), the
 * range is in 10 .. out 40 (31 frames, about a second), so a loop wraps and a ping-pong turns in the time looked at. */
#pragma once

namespace clipoff {

constexpr int kIn = 10, kOut = 40;

void Wait(int ms)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

/* the play head every 20 ms for ms */
std::vector<long long> Sample(obs_source_t *clip, int ms)
{
	std::vector<long long> f;
	const uint64_t end = os_gettime_ns() + (uint64_t)ms * 1000000ULL;
	while (os_gettime_ns() < end) {
		f.push_back(myobs::clip::Get(clip).frame);
		Wait(20);
	}
	return f;
}

std::string Text(const std::vector<long long> &f)
{
	std::string s;
	for (size_t i = 0; i < f.size() && i < 70; i++)
		s += std::to_string(f[i]) + " ";
	return s;
}

bool Inside(const std::vector<long long> &f)
{
	for (long long x : f)
		if (x < kIn || x > kOut)
			return false;
	return true;
}

/* forward loop: from near the out point back to near the in point */
int Wraps(const std::vector<long long> &f)
{
	int n = 0;
	for (size_t i = 1; i < f.size(); i++)
		if (f[i - 1] >= kOut - 5 && f[i] <= kIn + 5)
			n++;
	return n;
}

/* ping-pong: the direction turns near the out point and near the in point */
void Turns(const std::vector<long long> &f, int &hi, int &lo)
{
	hi = lo = 0;
	int dir = 0;
	for (size_t i = 1; i < f.size(); i++) {
		const long long d = f[i] - f[i - 1];
		if (d == 0)
			continue;
		const int nd = d > 0 ? 1 : -1;
		if (dir != 0 && nd != dir) {
			if (f[i - 1] >= kOut - 4)
				hi++;
			else if (f[i - 1] <= kIn + 4)
				lo++;
		}
		dir = nd;
	}
}

bool Still(obs_source_t *clip, int ms, long long &at)
{
	const std::vector<long long> f = Sample(clip, ms);
	at = f.empty() ? -1 : f.front();
	for (long long x : f)
		if (x != at)
			return false;
	return !f.empty() && !myobs::clip::Get(clip).playing;
}

struct Rig {
	obs_source_t *clip = nullptr;
	obs_source_t *other = nullptr;
	myobs::Switcher *sw = nullptr;
	int a = 0, b = 1; /* a: the other input (on air first), b: the clip */

	void ToAir(int input)
	{
		sw->SetPreview(input);
		sw->Cut();
		for (int i = 0; i < 100 && (sw->PendingRequests() || sw->Transitioning()); i++)
			Wait(10);
	}
	void OnAir() { ToAir(b); }
	void OffAir() { ToAir(a); }
};

obs_source_t *MakeOffAirClip(const std::string &path, int offair, int mode, bool loop)
{
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "file", path.c_str());
	obs_data_set_int(s, "offair", offair);
	obs_data_set_int(s, "play_mode", mode);
	obs_data_set_bool(s, "loop", loop);
	obs_data_set_int(s, "in_frame", kIn);
	obs_data_set_int(s, "out_frame", kOut);
	obs_source_t *c = obs_source_create_private("myobs_clip", "Off-air clip", s);
	obs_data_release(s);
	return c;
}

/* one clip, its own switcher: `body` runs with the clip off air (the other input on air), file open */
void WithClip(const std::string &path, int offair, int mode, bool loop, const std::function<void(Rig &)> &body)
{
	Rig r;
	r.clip = MakeOffAirClip(path, offair, mode, loop);
	r.other = MakeSoundInput(9, 0.0);
	{
		myobs::Switcher sw;
		r.sw = &sw;
		r.a = sw.AddInput(r.other, "other");
		r.b = sw.AddInput(r.clip, "clip");
		for (int i = 0; i < 100 && !myobs::clip::Get(r.clip).ok; i++)
			Wait(20);
		Wait(400);
		body(r);
		r.OffAir();
	}
	obs_source_release(r.other);
	obs_source_release(r.clip);
}

void Keys(const std::string &path);

void Run()
{
	if (!obs_source_get_display_name("myobs_clip"))
		return;
	char *dir = os_get_executable_path_ptr("");
	const std::string path = std::string(dir ? dir : "") + "offair-clip.mkv";
	bfree(dir);
	if (!MakeClip(path, 8, 0.2, 3)) {
		Check(false, "clip off air: test clip recorded");
		return;
	}
	using myobs::clip::Get;
	const int F = myobs::clip::Forward, P = myobs::clip::PingPong;
	long long at = -1;

	/* 1. «from the start» + loop: the user's case */
	WithClip(path, 1, F, true, [&](Rig &r) {
		const bool still = Still(r.clip, 700, at);
		Check(still && at == kIn, "clip «from the start» + loop: off air it stands on the in point (frame " + std::to_string(at) + ")");
		r.sw->SetPreview(r.b);
		Wait(200);
		const bool pvStill = Still(r.clip, 700, at);
		Check(pvStill && at == kIn && !Get(r.clip).onAir, "clip «from the start» + loop: in Preview it does not play (frame " + std::to_string(at) + ")");
		for (int round = 1; round <= 2; round++) {
			const std::string n = std::to_string(round);
			r.OnAir();
			const std::vector<long long> f = Sample(r.clip, 2600);
			std::printf("  [clip off air] from the start + loop, on air %d: %s\n", round, Text(f).c_str());
			Check(!f.empty() && f.front() <= kIn + 4 && Inside(f) && Wraps(f) >= 1,
			      "clip «from the start» + loop: on air " + n + " starts on the in point and loops through the out point (first " +
				      std::to_string(f.empty() ? -1 : f.front()) + ", wraps " + std::to_string(Wraps(f)) + ")");
			r.OffAir();
			Wait(150);
			const bool back = Still(r.clip, 700, at);
			Check(back && at == kIn, "clip «from the start» + loop: off air " + n + " back on the in point and still (frame " + std::to_string(at) + ")");
		}
		/* the bug's other road: played off air (media/play), then on air and off air again */
		r.sw->PlayOffAir(r.b, myobs::Switcher::MediaOp::Play);
		const std::vector<long long> pf = Sample(r.clip, 700);
		Check(pf.size() > 2 && pf.back() != pf.front() && r.sw->PlayingOffAir(r.b),
		      "clip «from the start» + loop: media/play plays it off air (explicit) - " + Text(pf));
		r.OnAir();
		const std::vector<long long> f = Sample(r.clip, 400);
		Check(!f.empty() && f.front() <= kIn + 4, "clip «from the start» + loop: after an off-air play, on air starts on the in point (first " +
								  std::to_string(f.empty() ? -1 : f.front()) + ")");
		r.OffAir();
		Wait(150);
		const bool back = Still(r.clip, 700, at);
		Check(back && at == kIn && !r.sw->PlayingOffAir(r.b) && !Get(r.clip).offAirPlay,
		      "clip «from the start» + loop: the off-air play ended on air - off air again it stands on the in point (frame " + std::to_string(at) + ")");
		/* media/play asked while on air leaves nothing behind */
		r.OnAir();
		r.sw->PlayOffAir(r.b, myobs::Switcher::MediaOp::Play);
		Wait(300);
		r.OffAir();
		Wait(150);
		const bool back2 = Still(r.clip, 700, at);
		Check(back2 && at == kIn && !r.sw->PlayingOffAir(r.b),
		      "clip «from the start» + loop: media/play on air - off air it still stands on the in point (frame " + std::to_string(at) + ")");
	});

	/* 2. «pause» + loop: stands off air, continues from the same frame */
	WithClip(path, 0, F, true, [&](Rig &r) {
		const bool still = Still(r.clip, 600, at);
		Check(still, "clip «pause» + loop: off air it does not play (frame " + std::to_string(at) + ")");
		r.sw->SetPreview(r.b);
		Wait(200);
		Check(Still(r.clip, 600, at), "clip «pause» + loop: in Preview it does not play (frame " + std::to_string(at) + ")");
		r.OnAir();
		Wait(700);
		r.OffAir();
		Wait(150);
		long long left = -1;
		const bool paused = Still(r.clip, 700, left);
		Check(paused && left > kIn, "clip «pause» + loop: off air it stands on the last frame (" + std::to_string(left) + ")");
		r.OnAir();
		const std::vector<long long> f = Sample(r.clip, 1600);
		std::printf("  [clip off air] pause + loop, on air again from %lld: %s\n", left, Text(f).c_str());
		const long long d = f.empty() ? 99 : (f.front() - left + (kOut - kIn + 1)) % (kOut - kIn + 1);
		Check(!f.empty() && d <= 4 && Inside(f) && Wraps(f) >= 1,
		      "clip «pause» + loop: on air it continues from the same frame and loops (first " + std::to_string(f.empty() ? -1 : f.front()) + ")");
	});

	/* 3. «keep playing» + loop: a constant loop, also off air */
	WithClip(path, 2, F, true, [&](Rig &r) {
		const std::vector<long long> f = Sample(r.clip, 2600);
		std::printf("  [clip off air] keep playing + loop, off air: %s\n", Text(f).c_str());
		Check(Inside(f) && Wraps(f) >= 1 && Get(r.clip).playing,
		      "clip «keep playing» + loop: off air the frame grows and wraps (wraps " + std::to_string(Wraps(f)) + ")");
	});

	/* 4. ping-pong */
	WithClip(path, 1, P, true, [&](Rig &r) {
		Check(Still(r.clip, 600, at) && at == kIn, "clip «from the start» + ping-pong: off air it stands on the in point (" + std::to_string(at) + ")");
		r.OnAir();
		const std::vector<long long> f = Sample(r.clip, 2800);
		int hi = 0, lo = 0;
		Turns(f, hi, lo);
		std::printf("  [clip off air] from the start + ping-pong, on air: %s\n", Text(f).c_str());
		Check(!f.empty() && f.front() <= kIn + 4 && Inside(f) && hi >= 1 && lo >= 1,
		      "clip «from the start» + ping-pong: on air from the in point, turns at both ends (" + std::to_string(hi) + "/" + std::to_string(lo) + ")");
		r.OffAir();
		Wait(150);
		Check(Still(r.clip, 700, at) && at == kIn, "clip «from the start» + ping-pong: off air back on the in point (" + std::to_string(at) + ")");
	});
	WithClip(path, 0, P, true, [&](Rig &r) {
		Check(Still(r.clip, 600, at), "clip «pause» + ping-pong: off air it does not play");
		r.OnAir();
		Wait(600);
		r.OffAir();
		Wait(150);
		long long left = -1;
		Check(Still(r.clip, 600, left), "clip «pause» + ping-pong: off air it stands (" + std::to_string(left) + ")");
		r.OnAir();
		const std::vector<long long> f = Sample(r.clip, 500);
		Check(!f.empty() && std::llabs(f.front() - left) <= 4 && f.back() != f.front(),
		      "clip «pause» + ping-pong: on air it goes on from the same frame (" + std::to_string(left) + " -> " + Text(f) + ")");
	});
	WithClip(path, 2, P, true, [&](Rig &r) {
		const std::vector<long long> f = Sample(r.clip, 2800);
		int hi = 0, lo = 0;
		Turns(f, hi, lo);
		Check(Inside(f) && hi >= 1 && lo >= 1, "clip «keep playing» + ping-pong: off air it plays and turns (" + std::to_string(hi) + "/" +
								std::to_string(lo) + ")");
	});

	/* 5. once */
	WithClip(path, 1, F, false, [&](Rig &r) {
		Check(Still(r.clip, 600, at) && at == kIn, "clip «from the start» + once: off air it stands on the in point (" + std::to_string(at) + ")");
		r.OnAir();
		const std::vector<long long> f = Sample(r.clip, 1700);
		Check(!f.empty() && f.front() <= kIn + 4 && f.back() == kOut && Get(r.clip).ended,
		      "clip «from the start» + once: on air from the in point to the out point, ends there - " + Text(f));
		r.OffAir();
		Wait(150);
		Check(Still(r.clip, 600, at) && at == kIn && !Get(r.clip).ended,
		      "clip «from the start» + once: off air back on the in point, ready (" + std::to_string(at) + ")");
		r.OnAir();
		const std::vector<long long> g = Sample(r.clip, 500);
		Check(!g.empty() && g.front() <= kIn + 4 && g.back() > g.front(), "clip «from the start» + once: on air again it plays from the in point");
	});
	WithClip(path, 0, F, false, [&](Rig &r) {
		Check(Still(r.clip, 600, at), "clip «pause» + once: off air it does not play");
		r.OnAir();
		Wait(500);
		r.OffAir();
		Wait(150);
		long long left = -1;
		Check(Still(r.clip, 600, left) && left > kIn && left < kOut, "clip «pause» + once: off air it stands mid-way (" + std::to_string(left) + ")");
		r.OnAir();
		const std::vector<long long> f = Sample(r.clip, 400);
		Check(!f.empty() && std::llabs(f.front() - left) <= 4 && f.back() > f.front(),
		      "clip «pause» + once: on air it goes on from the same frame (" + std::to_string(left) + " -> " + Text(f) + ")");
	});
	WithClip(path, 2, F, false, [&](Rig &r) {
		const std::vector<long long> f = Sample(r.clip, 1700);
		Check(!f.empty() && f.back() == kOut && f.back() > f.front() && Get(r.clip).ended,
		      "clip «keep playing» + once: off air it plays to the out point and ends - " + Text(f));
	});

	/* 6. the rule switched to «from the start» while off air: the clip goes to its start at once */
	WithClip(path, 2, F, true, [&](Rig &r) {
		Wait(500);
		obs_data_t *s = obs_source_get_settings(r.clip);
		obs_data_set_int(s, "offair", 1);
		obs_source_update(r.clip, s);
		obs_data_release(s);
		Wait(200);
		Check(Still(r.clip, 600, at) && at == kIn, "clip: «keep playing» -> «from the start» off air - it stands on the in point at once (" +
								 std::to_string(at) + ")");
	});

	Keys(path);
}


/* the editing keys on the Preview clip (core/clipkeys.hpp, default keys core/editkeys.hpp): frame steps, I / O on
 * the right frames, J / K / L, and nothing at all on a clip that is on air */
void Keys(const std::string &path)
{
	using namespace myobs::clipkeys;
	using myobs::clip::Get;
	WithClip(path, 1, myobs::clip::Forward, true, [&](Rig &r) {
		r.sw->SetPreview(r.b);
		Wait(300);
		const myobs::Switcher &sw = *r.sw;
		const bool steps = Nudge(sw, 1) == Result::Done && Get(r.clip).frame == kIn + 1 && Nudge(sw, 10) == Result::Done &&
				   Get(r.clip).frame == kIn + 11 && Nudge(sw, -1) == Result::Done && Get(r.clip).frame == kIn + 10;
		Check(steps, "clip keys: → / Shift+→ / ← step 1, 10, -1 frames on the Preview clip (frame " + std::to_string(Get(r.clip).frame) + ")");
		Wait(400);
		Check(Get(r.clip).frame == kIn + 10 && !Get(r.clip).playing, "clip keys: after a step the Preview clip stands");
		Mark(sw, true);
		Nudge(sw, 10);
		Mark(sw, false);
		myobs::clip::Info i = Get(r.clip);
		Check(i.in == kIn + 10 && i.out == kIn + 20, "clip keys: I / O set the in / out points on the current frames (" + std::to_string(i.in) +
								     " / " + std::to_string(i.out) + ")");
		GoTo(sw, true);
		const long long atIn = Get(r.clip).frame;
		GoTo(sw, false);
		const long long atOut = Get(r.clip).frame;
		Check(atIn == kIn + 10 && atOut == kIn + 20, "clip keys: Home / End go to the in / out point (" + std::to_string(atIn) + " / " +
								     std::to_string(atOut) + ")");
		Mark(sw, true, true);
		Mark(sw, false, true);
		i = Get(r.clip);
		Check(i.in == 0 && i.out == -1, "clip keys: Alt+I / Alt+O remove the points");
		GoTo(sw, true);
		DoJog(sw, Jog::Forward);
		const double s1 = Get(r.clip).shuttle;
		const std::vector<long long> f = Sample(r.clip, 500);
		DoJog(sw, Jog::Forward);
		const double s2 = Get(r.clip).shuttle;
		DoJog(sw, Jog::Stop);
		Wait(100);
		long long stopAt = -1;
		const bool stopped = Still(r.clip, 400, stopAt);
		Check(s1 == 1.0 && s2 == 2.0 && f.size() > 2 && f.back() > f.front() && stopped,
		      "clip keys: L plays forward, L again 2×, K stops (" + Text(f) + "-> " + std::to_string(stopAt) + ")");
		DoJog(sw, Jog::Back);
		const std::vector<long long> b = Sample(r.clip, 300);
		DoJog(sw, Jog::Stop);
		Check(Get(r.clip).shuttle == 0.0 && b.size() > 2 && b.back() < b.front(), "clip keys: J plays backwards (" + Text(b) + ")");

		/* the same clip on air (and in Preview): the keys do nothing */
		myobs::clip::SetInOut(r.clip, kIn, kOut);
		r.OnAir();
		r.sw->SetPreview(r.b);
		Wait(300);
		const myobs::clip::Info before = Get(r.clip);
		const bool refused = Nudge(sw, 5) == Result::OnAir && Mark(sw, true) == Result::OnAir && Mark(sw, false, true) == Result::OnAir &&
				     GoTo(sw, false) == Result::OnAir && DoJog(sw, Jog::Stop) == Result::OnAir && DoJog(sw, Jog::Back) == Result::OnAir;
		Wait(300);
		const myobs::clip::Info after = Get(r.clip);
		Check(refused && after.in == before.in && after.out == before.out && after.playing && after.shuttle == 0.0,
		      "clip keys: a clip on air (also in Preview) - every key refused, points and play untouched");
	});
}

} // namespace clipoff
