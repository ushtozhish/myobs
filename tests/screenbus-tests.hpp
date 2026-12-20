/* Tests of the screen buses (core/screenfeeds.hpp ScreenBuses): every screen has a switcher of its own.
 * Included by myobs-tests.cpp inside its anonymous namespace (uses Check, MakeClip, ReadClipCodes,
 * MakeSoundInput, kW, kH).
 *
 * A frame-coded clip goes to screen 1 while the studio input stays on the program; the program output
 * and the screen's picture (read through a view of its own, frame by frame) are checked:
 *   - the program frames are never touched (studio only, every frame clean);
 * The screen is read on the graphics thread after every engine frame (OnRendered), the program through
 * its raw output; both carry the engine frame time, so frames of the same tick are compared.
 *   - FADE from black: blended frames over the fade length, brightness rising monotonically;
 *   - «restart» starts the clip at frame 0, «continue» goes on from where it paused;
 *   - the clip's sound goes only to the screen's bus (B), Master keeps the studio only;
 *   - ONE playback: the clip on screen then in an overlay on the program - the program shows exactly
 *     the screen's frames (same numbers, no restart, no pause); overlay off - the screen plays on with
 *     no stall; a «restart» send while it is on the program reports RestartsProgram. */

struct FrameLog {
	struct F {
		uint64_t ts;
		int code;
		bool clean;
		int y13; /* luma of block 13 (always white in the clip's codes: id 6) */
	};
	std::mutex m;
	std::vector<F> f;
	void Clear()
	{
		std::lock_guard<std::mutex> lock(m);
		f.clear();
	}
	std::vector<F> Take()
	{
		std::lock_guard<std::mutex> lock(m);
		return f;
	}
};

void OnLogFrame(void *param, video_data *frame)
{
	auto *log = static_cast<FrameLog *>(param);
	const int y = kH / 18;
	int code = 0;
	bool clean = true;
	int y13 = 0;
	for (int b = 0; b < 16; b++) {
		const int x = (2 * b + 1) * (int)kW / 32;
		const uint8_t v = frame->data[0][(size_t)y * frame->linesize[0] + x];
		if (b == 13)
			y13 = v;
		if (v > 126)
			code |= 1 << b;
		if (v > 60 && v < 190)
			clean = false;
	}
	std::lock_guard<std::mutex> lock(log->m);
	log->f.push_back({frame->timestamp, code, clean, y13});
}

/* the screen's picture, read on the graphics thread after every engine frame (a view's raw output needs an
 * encoder: libobs does not export its raw hook) - RGBA: black 0, white 255 */
struct ScreenReader {
	obs_source_t *source = nullptr;
	FrameLog *log = nullptr;
	gs_texrender_t *tr = nullptr;
	gs_stagesurf_t *stage = nullptr;
};
void OnRendered(void *param)
{
	auto *r = static_cast<ScreenReader *>(param);
	if (!r->tr)
		r->tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!r->stage)
		r->stage = gs_stagesurface_create(kW, kH, GS_RGBA);
	if (!r->tr || !r->stage)
		return;
	gs_texrender_reset(r->tr);
	if (!gs_texrender_begin(r->tr, kW, kH))
		return;
	vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)kW, 0.0f, (float)kH, -100.0f, 100.0f);
	obs_source_video_render(r->source);
	gs_texrender_end(r->tr);
	gs_stage_texture(r->stage, gs_texrender_get_texture(r->tr));
	uint8_t *data = nullptr;
	uint32_t linesize = 0;
	if (!gs_stagesurface_map(r->stage, &data, &linesize))
		return;
	const int y = kH / 18;
	int code = 0, y13 = 0;
	bool clean = true;
	for (int b = 0; b < 16; b++) {
		const int x = (2 * b + 1) * (int)kW / 32;
		const uint8_t v = data[(size_t)y * linesize + (size_t)x * 4 + 1]; /* green */
		if (b == 13)
			y13 = v;
		if (v > 127)
			code |= 1 << b;
		if (v > 50 && v < 205)
			clean = false;
	}
	gs_stagesurface_unmap(r->stage);
	std::lock_guard<std::mutex> lock(r->log->m);
	r->log->f.push_back({obs_get_video_frame_time(), code, clean, y13});
}

struct AbsMeter {
	std::mutex m;
	std::vector<std::pair<uint64_t, double>> blocks;
	double Recent(int ms = 400)
	{
		const uint64_t from = os_gettime_ns() - (uint64_t)ms * 1000000ULL;
		std::lock_guard<std::mutex> lock(m);
		double s = 0;
		int n = 0;
		for (auto &[t, v] : blocks)
			if (t >= from) {
				s += v;
				n++;
			}
		return n ? s / n : -1.0;
	}
};
void OnAbsMix(void *param, size_t, audio_data *data)
{
	if (!data || !data->data[0])
		return;
	const float *f = (const float *)data->data[0];
	double s = 0;
	for (uint32_t i = 0; i < data->frames; i++)
		s += std::fabs(f[i]);
	auto *m = static_cast<AbsMeter *>(param);
	std::lock_guard<std::mutex> lock(m->m);
	m->blocks.push_back({os_gettime_ns(), data->frames ? s / data->frames : 0.0});
}

void TestScreenBuses()
{
	if (!obs_source_get_display_name("myobs_clip")) {
		Check(false, "screen buses: «Клип» input available");
		return;
	}
	char *dir = os_get_executable_path_ptr("");
	const std::string path = std::string(dir ? dir : "") + "screen-clip.mkv";
	bfree(dir);
	if (!MakeClip(path, 6, 0.3, 5)) {
		Check(false, "screen buses: test clip recorded");
		return;
	}
	const std::vector<int> fileCodes = ReadClipCodes(path);
	std::map<int, int> indexOf;
	for (int i = 0; i < (int)fileCodes.size(); i++)
		if (fileCodes[i] >= 0 && !indexOf.count(fileCodes[i]))
			indexOf[fileCodes[i]] = i;
	std::printf("  [screen buses] test clip: %zu frames\n", fileCodes.size());
	if (fileCodes.size() < 100) {
		Check(false, "screen buses: the test clip reads back");
		return;
	}
	auto clipFrame = [&](const FrameLog::F &f) {
		if (!f.clean)
			return -1;
		auto it = indexOf.find(f.code);
		return it == indexOf.end() ? -1 : it->second;
	};
	auto wait = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
	auto list = [&](const char *what, const std::vector<FrameLog::F> &fs) {
		std::string s;
		for (size_t i = 0; i < fs.size() && i < 70; i++) {
			const int c = clipFrame(fs[i]);
			s += c >= 0 ? std::to_string(c) : fs[i].clean ? (fs[i].code ? "o" : "k") : "~" + std::to_string(fs[i].y13);
			s += " ";
		}
		std::printf("  [screen buses] %s (%zu): %s\n", what, fs.size(), s.c_str());
	};

	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "file", path.c_str());
	obs_data_set_int(s, "offair", 0); /* pause off air, go on from the same frame */
	obs_source_t *clip = obs_source_create_private("myobs_clip", "LED clip", s);
	obs_data_release(s);
	obs_source_t *studio = MakeSoundInput(1, 0.1);

	video_scale_info conv = {};
	conv.format = VIDEO_FORMAT_I420;
	conv.width = kW;
	conv.height = kH;
	conv.range = VIDEO_RANGE_PARTIAL;
	conv.colorspace = VIDEO_CS_709;
	FrameLog prog, scr;
	AbsMeter master, busB;
	obs_add_raw_audio_callback(0, nullptr, OnAbsMix, &master);
	obs_add_raw_audio_callback(2, nullptr, OnAbsMix, &busB);
	{
		myobs::Switcher sw;
		sw.AddInput(studio, "Studio (PTS)");
		sw.AddInput(clip, "LED clip");
		Check(sw.Program() == 0 || (wait(300), sw.Program() == 0), "screen buses: the studio is on the program");
		{
			myobs::ScreenBuses buses(&sw);
			buses.SetSoundBus(0, 2); /* the hall PA on bus B */
			ScreenReader reader;
			reader.source = buses.Source(0);
			reader.log = &scr;
			obs_add_main_rendered_callback(OnRendered, &reader);
			obs_add_raw_video_callback(&conv, OnLogFrame, &prog);
			wait(600);

			/* 1. FADE 500 ms from black, restart */
			scr.Clear();
			prog.Clear();
			const auto r1 = buses.Send(0, 1, myobs::ScreenTransition::Fade, 500, myobs::ScreenPlay::Restart);
			Check(r1 == myobs::ScreenBuses::SendResult::Ok, "screen buses: send accepted");
			wait(1500);
			{
				const auto fs = scr.Take();
				list("FADE from black, restart", fs);
				int blended = 0, down = 0, first = -1, firstAt = -1;
				int prevY = -1;
				int white = 255; /* the clip's white: the brightest of the last frames */
				if (fs.size() > 10) {
					white = 0;
					for (size_t i = fs.size() - 10; i < fs.size(); i++)
						white = std::max(white, fs[i].y13);
				}
				for (size_t i = 0; i < fs.size(); i++) {
					const auto &f = fs[i];
					if (f.y13 > 8 && f.y13 < white - 4) { /* between black and the clip's white (its codes read already late in the fade) */
						blended++;
						if (prevY >= 0 && f.y13 + 3 < prevY)
							down++;
						prevY = f.y13;
					}
					if (first < 0 && clipFrame(f) >= 0) {
						first = clipFrame(f);
						firstAt = (int)i;
					}
				}
				std::printf("  [screen buses] fade: %d blended frames (15 expected), %d going darker; first clean clip frame %d\n", blended, down, first);
				Check(blended >= 11 && blended <= 18, "screen buses: FADE 500 ms = ~15 blended frames on the screen (frame-exact, GPU)");
				Check(down == 0, "screen buses: the fade only gets brighter (monotonic)");
				Check(first >= 0 && first <= blended + 4, "screen buses: restart - the clip starts at frame 0 with the fade");
				int steps = 0, bad = 0;
				for (size_t i = (size_t)std::max(0, firstAt) + 1; i < fs.size(); i++) {
					const int a = clipFrame(fs[i - 1]), b = clipFrame(fs[i]);
					if (a < 0 || b < 0)
						continue;
					steps++;
					if (b - a < 0 || b - a > 2)
						bad++;
				}
				Check(steps >= 15 && bad <= 1, "screen buses: the clip plays on the screen frame by frame");
			}
			{
				const auto ps = prog.Take();
				int other = 0, unclean = 0;
				for (const auto &f : ps) {
					if (!f.clean)
						unclean++;
					else if ((f.code >> 12) != 1)
						other++;
				}
				std::printf("  [screen buses] program while sending: %zu frames, %d not the studio, %d unclean\n", ps.size(), other, unclean);
				Check(ps.size() >= 30 && other == 0 && unclean == 0, "screen buses: the program frames are unaffected by the screen");
			}
			const double m1 = master.Recent(), b1 = busB.Recent();
			std::printf("  [screen buses] sound: Master %.3f (studio 0.1 expected), bus B %.3f (the clip)\n", m1, b1);
			Check(b1 > 0.1, "screen buses: the clip's sound goes to the screen's bus (B)");
			Check(std::fabs(m1 - 0.1) < 0.04, "screen buses: Master keeps only the studio (the clip is off air)");

			/* 2. black (CUT): the clip leaves the screen and pauses (its off-air mode) */
			int paused = -1;
			for (const auto &f : scr.Take())
				if (clipFrame(f) >= 0)
					paused = clipFrame(f);
			buses.Black(0, 0);
			wait(1000);
			const double b2 = busB.Recent();
			std::printf("  [screen buses] black: bus B %.3f, the clip paused near frame %d\n", b2, paused);
			Check(b2 < 0.03, "screen buses: black - the bus is silent");
			Check(buses.Input(0) == -1, "screen buses: black - nothing on the screen");

			/* 3. CUT, continue: from where it paused */
			scr.Clear();
			buses.Send(0, 1, myobs::ScreenTransition::Cut, 0, myobs::ScreenPlay::Continue);
			wait(800);
			{
				const auto fs = scr.Take();
				list("CUT, continue", fs);
				int first = -1, last = -1;
				for (const auto &f : fs)
					if (clipFrame(f) >= 0) {
						if (first < 0)
							first = clipFrame(f);
						last = clipFrame(f);
					}
				std::printf("  [screen buses] continue: first frame %d (paused at %d), last %d\n", first, paused, last);
				Check(first >= 0 && std::abs(first - paused) <= 3, "screen buses: continue - the clip goes on from the frame it paused on");
				Check(last > first + 10, "screen buses: continue - it plays");
			}
			/* 4. restart while it is on the screen: back to frame 0 */
			scr.Clear();
			buses.Send(0, 1, myobs::ScreenTransition::Cut, 0, myobs::ScreenPlay::Restart);
			wait(600);
			{
				const auto fs = scr.Take();
				list("restart on the screen", fs);
				bool zero = false;
				for (const auto &f : fs)
					zero = zero || (clipFrame(f) >= 0 && clipFrame(f) <= 2);
				Check(zero, "screen buses: restart - the clip is back at frame 0");
			}

			/* 5. one playback: the clip on the screen goes into overlay 1 on the program */
			sw.SetOverlayTransition(0, myobs::OverlayTransition::Cut, 1);
			sw.OverlaySetInput(0, 1);
			scr.Clear();
			sw.OverlayShow(0);
			wait(300);
			prog.Clear();
			wait(1000);
			{
				const auto ps = prog.Take();
				auto fs = scr.Take();
				list("screen around overlay on", fs);
				list("program with the overlay", ps);
				std::map<uint64_t, int> byTs;
				for (const auto &f : fs)
					if (clipFrame(f) >= 0)
						byTs[f.ts] = clipFrame(f);
				int pairs = 0, same = 0, inScreen = 0, progClip = 0;
				std::set<int> screenSet;
				for (const auto &f : fs)
					if (clipFrame(f) >= 0)
						screenSet.insert(clipFrame(f));
				for (const auto &f : ps) {
					const int c = clipFrame(f);
					if (c < 0)
						continue;
					progClip++;
					inScreen += screenSet.count(c) ? 1 : 0;
					auto it = byTs.find(f.ts);
					if (it != byTs.end()) {
						pairs++;
						same += it->second == c ? 1 : 0;
					}
				}
				std::printf("  [screen buses] overlay: program clip frames %d, also on the screen %d; same-time pairs %d, equal %d\n", progClip,
					    inScreen, pairs, same);
				Check(progClip >= 20, "screen buses: the clip is on the program through the overlay");
				if (pairs >= 10)
					Check(same + 1 >= pairs, "screen buses: one playback - at the same engine frame the program and the screen show the same clip frame");
				else
					Check(inScreen + 2 >= progClip, "screen buses: one playback - the program shows the screen's frames");
				/* the screen around the moment the overlay came: no restart, no pause */
				int back = 0, stall = 0, run = 0;
				for (size_t i = 1; i < fs.size(); i++) {
					const int a = clipFrame(fs[i - 1]), b = clipFrame(fs[i]);
					if (a < 0 || b < 0)
						continue;
					back += b < a ? 1 : 0;
					run = b == a ? run + 1 : 0;
					stall = std::max(stall, run);
				}
				Check(back == 0 && stall <= 2, "screen buses: taking the clip into the overlay never restarts or pauses the screen");
			}
			/* overlay off: the program goes back to the studio, the screen plays on */
			scr.Clear();
			sw.OverlayHide(0);
			wait(1000);
			{
				const auto fs = scr.Take();
				list("screen after overlay off", fs);
				int back = 0, stall = 0, run = 0, first = -1, last = -1;
				for (size_t i = 0; i < fs.size(); i++) {
					const int b = clipFrame(fs[i]);
					if (b < 0)
						continue;
					if (first < 0)
						first = b;
					if (last >= 0) {
						back += b < last ? 1 : 0;
						run = b == last ? run + 1 : 0;
						stall = std::max(stall, run);
					}
					last = b;
				}
				std::printf("  [screen buses] overlay off: screen frames %d..%d, back %d, longest stall %d\n", first, last, back, stall);
				Check(first >= 0 && last - first >= 20 && back == 0 && stall <= 2,
				      "screen buses: overlay off - the clip keeps playing on the screen without a stall");
				Check(std::fabs(master.Recent() - 0.1) < 0.04, "screen buses: overlay off - Master back to the studio only");
			}
			/* a restart while the clip is on the program is reported (the window warns) */
			sw.OverlayShow(0);
			wait(200);
			Check(buses.Send(0, 1, myobs::ScreenTransition::Cut, 0, myobs::ScreenPlay::Restart) == myobs::ScreenBuses::SendResult::RestartsProgram,
			      "screen buses: «restart» of a clip visible on the program is reported");
			sw.OverlayHide(0);
			Check(buses.Send(0, 99, myobs::ScreenTransition::Cut, 0, myobs::ScreenPlay::Restart) == myobs::ScreenBuses::SendResult::BadInput,
			      "screen buses: a missing input is refused");
			wait(300);

			obs_remove_raw_video_callback(OnLogFrame, &prog);
			obs_remove_main_rendered_callback(OnRendered, &reader);
			obs_enter_graphics();
			if (reader.tr)
				gs_texrender_destroy(reader.tr);
			if (reader.stage)
				gs_stagesurface_destroy(reader.stage);
			obs_leave_graphics();
		}
		wait(200);
		Check(!obs_source_active(clip) || sw.Program() == 1, "screen buses: the clip is released when the screens are gone");

		/* a screen shown nowhere does not hold its input on air: the clip waits; looking at it in the
		 * multiview (LookSource) does not count; shown on a monitor / output (Source drawn) it plays */
		if (sw.Program() != 1) {
			myobs::ScreenBuses idle(&sw);
			idle.Send(0, 1, myobs::ScreenTransition::Cut, 0, myobs::ScreenPlay::Restart);
			wait(1200);
			const bool waits = !obs_source_active(clip) && !idle.Shown(0);
			ScreenReader look;
			look.source = idle.LookSource(0);
			look.log = &scr;
			obs_add_main_rendered_callback(OnRendered, &look);
			wait(1000);
			const bool lookWaits = !obs_source_active(clip) && !idle.Shown(0);
			const int64_t t0 = obs_source_media_get_time(clip);
			obs_remove_main_rendered_callback(OnRendered, &look);
			ScreenReader shown;
			shown.source = idle.Source(0);
			shown.log = &scr;
			obs_add_main_rendered_callback(OnRendered, &shown);
			wait(1000);
			const bool plays = obs_source_active(clip) && idle.Shown(0);
			const int64_t t1 = obs_source_media_get_time(clip);
			obs_remove_main_rendered_callback(OnRendered, &shown);
			wait(2500);
			const bool released = !obs_source_active(clip) && !idle.Shown(0);
			std::printf("  [screen buses] shown nowhere: waits %d, multiview look waits %d, shown plays %d (%lld -> %lld ms), not shown again released %d\n",
				    waits, lookWaits, plays, (long long)t0, (long long)t1, released);
			Check(waits, "screen buses: a screen shown nowhere keeps its clip off air");
			Check(lookWaits, "screen buses: the multiview's look at a screen does not put its clip on air");
			Check(plays && t1 > t0 + 400 && t0 < 300, "screen buses: shown on a monitor / output, the clip plays from the start");
			Check(released, "screen buses: shown nowhere again, the clip goes off air");
			obs_enter_graphics();
			for (ScreenReader *r : {&look, &shown}) {
				if (r->tr)
					gs_texrender_destroy(r->tr);
				if (r->stage)
					gs_stagesurface_destroy(r->stage);
			}
			obs_leave_graphics();
		}
	}
	obs_remove_raw_audio_callback(0, OnAbsMix, &master);
	obs_remove_raw_audio_callback(2, OnAbsMix, &busB);
	obs_source_release(clip);
	obs_source_release(studio);
}
