/* Settings → «Проект»: exact frame rates, «Вертикальный», «Вписывание по умолчанию», saving the format, the clip
 * clock at 29.97 / 59.94 over 10 minutes, and «Запуск» of the NDI / SRT outputs (core/projectformat.hpp,
 * plugins/common/frameclock.hpp). Included by myobs-tests.cpp after the other test headers. */
#pragma once

/* projectformat.hpp, frameclock.hpp: included on top of myobs-tests.cpp (outside its namespace) */

namespace projtest {

using namespace myobs::projfmt;

/* ---- CPU only ---- */

void TestRates()
{
	const Rate r2997 = RateFromNumber(29.97), r5994 = RateFromNumber(59.94), r23 = RateFromNumber(23.976);
	Check(r2997.num == 30000 && r2997.den == 1001, "project: 29.97 is exactly 30000/1001");
	Check(r5994.num == 60000 && r5994.den == 1001, "project: 59.94 is exactly 60000/1001");
	Check(r23.num == 24000 && r23.den == 1001, "project: 23.976 is exactly 24000/1001");
	Check(Rates().size() == 9 && RateIndex(24, 1) >= 0 && RateIndex(48, 1) >= 0 && RateIndex(25, 1) >= 0 && RateIndex(30, 1) >= 0 &&
		      RateIndex(50, 1) >= 0 && RateIndex(60, 1) >= 0 && RateIndex(30000, 1001) >= 0 && RateIndex(60000, 1001) >= 0 &&
		      RateIndex(24000, 1001) >= 0,
	      "project: the list has 23.976, 24, 25, 29.97, 30, 48, 50, 59.94, 60");
	Check(RateFromNumber(50.0).num == 50 && RateFromNumber(50.0).den == 1, "project: whole rates stay whole");
	Check(std::fabs(FrameSeconds(30000, 1001) - 1001.0 / 30000.0) < 1e-15, "project: one 29.97 frame = 1001/30000 s");
}

/* the play head of a clip as plugins/myobs-clip moves it (Course::Step / FrameOf): `ticks` engine ticks of a
 * project at num/den, a clip at clipNum/clipDen; how many ticks showed another frame than the exact one */
int ClipMisses(uint32_t num, uint32_t den, uint32_t clipNum, uint32_t clipDen, double minutes, bool exactClock, double *endError = nullptr)
{
	const double clipFps = (double)clipNum / clipDen;
	const uint64_t ticks = (uint64_t)(minutes * 60.0 * num / den);
	const float raw = myobs::frameclock::EngineTick(num, den);
	double pos = 0.0;
	int misses = 0;
	for (uint64_t k = 0; k < ticks; k++) {
		const int64_t shown = (int64_t)std::floor(pos * clipFps + 1e-6);
		/* exact: the frame whose time span holds k project frames (integer maths) */
		const int64_t exact = (int64_t)((k * (uint64_t)den * clipNum) / ((uint64_t)num * clipDen));
		if (shown != exact)
			misses++;
		pos += exactClock ? myobs::frameclock::TickSeconds(raw, num, den) : (double)raw;
	}
	if (endError)
		*endError = std::fabs(pos - (double)ticks * den / num);
	return misses;
}

void ClipClock()
{
	double err = 0.0;
	const int raw = ClipMisses(30000, 1001, 30000, 1001, 10.0, false);
	const int m2997 = ClipMisses(30000, 1001, 30000, 1001, 10.0, true, &err);
	std::printf("   clip clock 29.97, 10 min: %d wrong frame(s) with libobs' float tick, %d with the exact one, end error %.3g s\n", raw,
		    m2997, err);
	Check(m2997 == 0 && err < 1e-6, "clip: a 29.97 clip in a 29.97 project plays 10 minutes frame by frame, no error builds up");
	const int m5994 = ClipMisses(60000, 1001, 30000, 1001, 10.0, true, &err);
	Check(m5994 == 0 && err < 1e-6, "clip: a 29.97 clip in a 59.94 project: every frame twice for 10 minutes, no drift");
	const int m2398 = ClipMisses(24000, 1001, 24000, 1001, 10.0, true, &err);
	Check(m2398 == 0 && err < 1e-6, "clip: 23.976 for 10 minutes, no error");
	int other = 0;
	for (const Rate &r : Rates())
		other += ClipMisses(r.num, r.den, r.num, r.den, 2.0, true);
	Check(other == 0, "clip: every project rate of the list plays its own rate frame by frame");
	/* a tick that is not a whole number of frames (a stall of 1.5 frames) is left as it is */
	const float odd = (float)(1.5 * 1001.0 / 30000.0);
	Check(std::fabs(myobs::frameclock::TickSeconds(odd, 30000, 1001) - odd) < 1e-9, "clip: a tick of no whole frames is passed on as it is");
	Check(std::fabs(myobs::frameclock::TickSeconds(myobs::frameclock::EngineTick(30000, 1001, 3), 30000, 1001) - 3 * 1001.0 / 30000.0) < 1e-12,
	      "clip: a late tick of 3 frames is 3 exact frames");
	/* sound follows the head: samples of 10 minutes at 48 kHz */
	double pos = 0.0;
	const float raw2997 = myobs::frameclock::EngineTick(30000, 1001);
	const uint64_t ticks = 600ull * 30000 / 1001;
	for (uint64_t k = 0; k < ticks; k++)
		pos += myobs::frameclock::TickSeconds(raw2997, 30000, 1001);
	const int64_t samples = (int64_t)std::floor(pos * 48000.0 + 1e-6);
	const int64_t exact = (int64_t)(ticks * 1001 * 48000 / 30000);
	Check(samples == exact, "clip: the sound of 10 minutes at 29.97 is exactly " + std::to_string(exact) + " samples (" + std::to_string(samples) + ")");
}

void FormatAndSaving()
{
	Format f;
	f.width = 1920;
	f.height = 1080;
	f.fpsNum = 30000;
	f.fpsDen = 1001;
	const Format v = Turned(f);
	Check(v.width == 1080 && v.height == 1920 && v.Vertical() && v.fpsNum == 30000, "«Vertical»: 1920×1080 becomes 1080×1920, same rate");
	Check(Turned(Turned(f)).width == 1920, "«Vertical» twice: back to 1920×1080");
	const Format c = Turned(Format{1280, 720, 50, 1});
	Check(c.width == 720 && c.height == 1280, "«Vertical»: any size (1280×720 -> 720×1280)");
	Check(Oriented(f, true).height == 1920 && Oriented(v, true).height == 1920 && Oriented(v, false).width == 1920,
	      "«Vertical» on / off sets the orientation whatever the size was");

	/* saved in the project file and read back (the program uses the same ReadFormat / WriteFormat) */
	myobs::ProjectData p;
	WriteFormat(v, [&p](const char *key, double n) { p.Set(key, std::to_string(std::llround(n))); });
	p.Set(kDefaultFitKey, myobs::JsonQuote("fill"));
	const std::filesystem::path dir = std::filesystem::temp_directory_path() / "myobs-project-format";
	std::filesystem::create_directories(dir);
	const std::filesystem::path file = dir / "format.myobs";
	std::string err;
	Check(p.Save(file, &err), "project format: saved " + err);
	myobs::ProjectData q;
	Check(q.Load(file, &err), "project format: loaded " + err);
	auto get = [&q](const char *key) -> std::optional<double> {
		if (!q.Has(key))
			return std::nullopt;
		return std::stod(q.Get(key));
	};
	const Format back = ReadFormat(get);
	std::string fit;
	myobs::JsonUnquote(q.Get(kDefaultFitKey), fit);
	Check(back.width == 1080 && back.height == 1920 && back.fpsNum == 30000 && back.fpsDen == 1001 && ValidFit(fit) == "fill",
	      "project format: 1080×1920 at 30000/1001 and «Fill» by default come back after save -> load");
	myobs::ProjectData old; /* an older project: only video/fps */
	old.Set("video/width", "1920");
	old.Set("video/height", "1080");
	old.Set("video/fps", "60");
	const Format o = ReadFormat([&old](const char *key) -> std::optional<double> {
		if (!old.Has(key))
			return std::nullopt;
		return std::stod(old.Get(key));
	});
	Check(o.fpsNum == 60 && o.fpsDen == 1, "project format: an older project with video/fps = 60 reads as 60/1");
	Check(ValidFit("nonsense") == "fit" && ValidFit("stretch") == "stretch", "default fit: an unknown value is «Fit»");
	std::filesystem::remove_all(dir);

	/* hand-placed positions on a turned canvas: the same place relative to the frame, the centre stays */
	Check(MapPos(-1.0f, 1920, 1080) < 0.0f, "new canvas: a layer «in the centre» stays in the centre");
	Check(std::fabs(MapPos(1440.0f, 1920, 1080) - 810.0f) < 0.01f && std::fabs(MapPos(270.0f, 1080, 1920) - 480.0f) < 0.01f,
	      "new canvas: a layer at 3/4 of the width stays at 3/4, at 1/4 of the height at 1/4");
	Check(MapCrop(192, 1920, 1080) == 108 && MapCrop(0, 1920, 1080) == 0, "new canvas: crops keep their share of the frame");
}

void OutputStart()
{
	struct Case {
		StartMode mode;
		const char *name;
		ShowEvent on, off;
	};
	/* each mode starts and stops with its own event only */
	const ShowEvent all[] = {ShowEvent::ProgramStarted, ShowEvent::LiveStarted, ShowEvent::LiveStopped, ShowEvent::RecordStarted,
				 ShowEvent::RecordStopped};
	int wrong = 0;
	for (ShowEvent e : all) {
		wrong += StartAction(StartMode::Manual, e) != 0;
		wrong += StartAction(StartMode::WithProgram, e) != (e == ShowEvent::ProgramStarted ? 1 : 0);
		wrong += StartAction(StartMode::WithLive, e) != (e == ShowEvent::LiveStarted ? 1 : e == ShowEvent::LiveStopped ? -1 : 0);
		wrong += StartAction(StartMode::WithRecord, e) != (e == ShowEvent::RecordStarted ? 1 : e == ShowEvent::RecordStopped ? -1 : 0);
	}
	Check(wrong == 0, "outputs «Start»: by hand - nothing; when MyOBS starts - at the start; with «Live» / «Record» - start and stop with it");

	/* the window polls live / recording: the events come once, in order; an output of each mode follows them */
	ShowEvents ev;
	bool liveOut = false, recOut = false, progOut = false, manualOut = false;
	auto apply = [&](const std::vector<ShowEvent> &es) {
		for (ShowEvent e : es) {
			auto step = [e](StartMode m, bool &on) {
				const int a = StartAction(m, e);
				if (a > 0)
					on = true;
				if (a < 0)
					on = false;
			};
			step(StartMode::WithLive, liveOut);
			step(StartMode::WithRecord, recOut);
			step(StartMode::WithProgram, progOut);
			step(StartMode::Manual, manualOut);
		}
	};
	apply(ev.Update(false, false));
	Check(!liveOut && !recOut, "outputs «Start»: nothing runs while nothing runs");
	apply(ev.Update(false, true));
	Check(recOut && !liveOut, "outputs «Start»: «with Record» starts with the recording, «with Live» does not");
	apply(ev.Update(true, true));
	apply(ev.Update(true, true)); /* polled again: no second start */
	Check(recOut && liveOut, "outputs «Start»: «with Live» starts with the stream");
	apply(ev.Update(true, false));
	Check(!recOut && liveOut, "outputs «Start»: the recording stops - «with Record» stops, «with Live» goes on");
	apply(ev.Update(false, false));
	Check(!recOut && !liveOut && !progOut && !manualOut, "outputs «Start»: the stream stops - «with Live» stops; manual ones never moved");

	/* saved settings: the key «start», older ones only the check box «autostart» */
	Check(StartModeFrom("", true) == StartMode::WithProgram, "outputs: an older output with «With the program» checked loads as «When MyOBS starts»");
	Check(StartModeFrom("", false) == StartMode::Manual, "outputs: an older output without it loads as «By hand»");
	bool round = true;
	for (StartMode m : {StartMode::Manual, StartMode::WithProgram, StartMode::WithLive, StartMode::WithRecord})
		round = round && StartModeFrom(StartModeKey(m), m == StartMode::WithProgram) == m && StartModeFrom(StartModeKey(m), true) == m;
	Check(round, "outputs: every «Start» mode is saved and read back (the key wins over the old flag)");
}

void Cpu()
{
	TestRates();
	ClipClock();
	FormatAndSaving();
	OutputStart();
}

/* ---- the engine: a new format (as at the start of MyOBS) ---- */

bool Reset(uint32_t w, uint32_t h, uint32_t num, uint32_t den)
{
	obs_video_info ovi = {};
	ovi.graphics_module = "libobs-d3d11";
	ovi.fps_num = num;
	ovi.fps_den = den;
	ovi.base_width = ovi.output_width = w;
	ovi.base_height = ovi.output_height = h;
	ovi.output_format = VIDEO_FORMAT_NV12;
	ovi.adapter = 0;
	ovi.gpu_conversion = true;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_PARTIAL;
	ovi.scale_type = OBS_SCALE_BICUBIC;
	const int r = obs_reset_video(&ovi);
	if (r != OBS_VIDEO_SUCCESS)
		std::printf("   obs_reset_video(%ux%u %u/%u) = %d\n", w, h, num, den, r);
	return r == OBS_VIDEO_SUCCESS;
}

obs_sceneitem_t *FirstItem(obs_scene_t *scene)
{
	obs_sceneitem_t *found = nullptr;
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
			*static_cast<obs_sceneitem_t **>(p) = it;
			return false;
		},
		&found);
	return found;
}

void Run()
{
	obs_video_info before = {};
	obs_get_video_info(&before);

	/* exact rates in the engine */
	for (const auto &[num, den] : std::vector<std::pair<uint32_t, uint32_t>>{{30000, 1001}, {60000, 1001}}) {
		if (!Reset(kW, kH, num, den)) {
			Check(false, "project: the engine takes " + std::to_string(num) + "/" + std::to_string(den));
			continue;
		}
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		Check(ovi.fps_num == num && ovi.fps_den == den && obs_get_frame_interval_ns() == 1000000000ull * den / num,
		      "project: " + std::string(num == 30000 ? "29.97" : "59.94") + " runs as fps_num " + std::to_string(ovi.fps_num) + " / fps_den " +
			      std::to_string(ovi.fps_den) + ", frame " + std::to_string(obs_get_frame_interval_ns()) + " ns");
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
	}

	/* «Вертикальный»: a centred input stays centred on the turned canvas */
	obs_source_t *in = MakeInput(7);
	{
		Reset(kW, kH, 25, 1);
		myobs::Switcher sw;
		sw.AddInput(in, "Centre");
		obs_source_t *in2 = MakeRect(0, 0, kW, kH, 0x00FF00); /* a synchronous picture: its size is known at once */
		sw.AddInput(in2, "Centre small");
		myobs::LayerSpec half; /* the base picture at half size, in the centre (x, y < 0) */
		half.input = in2;
		half.scaleX = half.scaleY = 0.5f;
		sw.SetBase(1, half);
		obs_transform_info t0 = {};
		obs_sceneitem_get_info2(FirstItem(obs_scene_from_source(sw.InputScene(1))), &t0);
		Check(std::fabs(t0.pos.x - kW / 2.0f) < 0.6f && std::fabs(t0.pos.y - kH / 2.0f) < 0.6f, "«Vertical»: before, the small input is in the centre");

		const bool turned = Reset(kH, kW, 25, 1); /* 640×360 -> 360×640 */
		Check(turned, "«Vertical»: the canvas turns to " + std::to_string(kH) + "×" + std::to_string(kW));
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		Check(ovi.base_width == kH && ovi.base_height == kW, "«Vertical»: the canvas is " + std::to_string(ovi.base_width) + "×" + std::to_string(ovi.base_height));
		sw.ApplyFit(0); /* as after a restart: every input is fitted into the new canvas */
		sw.ApplyFit(1);
		obs_sceneitem_t *item = FirstItem(obs_scene_from_source(sw.InputScene(0)));
		obs_transform_info t = {};
		obs_sceneitem_get_info2(item, &t);
		Check(t.bounds.x == (float)kH && t.bounds.y == (float)kW && t.pos.x == 0.0f && t.pos.y == 0.0f && t.bounds_alignment == OBS_ALIGN_CENTER,
		      "«Vertical»: the input is fitted into the whole turned canvas, in its centre");
		obs_transform_info t1 = {};
		obs_sceneitem_get_info2(FirstItem(obs_scene_from_source(sw.InputScene(1))), &t1);
		Check(std::fabs(t1.pos.x - kH / 2.0f) < 0.6f && std::fabs(t1.pos.y - kW / 2.0f) < 0.6f,
		      "«Vertical»: the small input in the centre stays in the centre (" + std::to_string(t1.pos.x) + ", " + std::to_string(t1.pos.y) + ")");

		/* «Вписывание по умолчанию»: a new input added with the default «Fill» (InputsPanel::Add sets it) */
		obs_data_t *s = obs_data_create();
		obs_data_set_int(s, "id", 9);
		obs_data_set_string(s, myobs::Switcher::kFitKey, ValidFit("fill").c_str());
		obs_source_t *in3 = obs_source_create_private("myobs_test_pattern", "new input", s);
		obs_data_release(s);
		sw.AddInput(in3, "New");
		obs_sceneitem_t *it3 = FirstItem(obs_scene_from_source(sw.InputScene(2)));
		Check(it3 && obs_sceneitem_get_bounds_type(it3) == OBS_BOUNDS_SCALE_OUTER && obs_sceneitem_get_bounds_crop(it3),
		      "default fit: a new input with «Fill» by default fills the frame and crops the edges");
		sw.RemoveInput(2);
		obs_source_release(in3);
		sw.RemoveInput(1);
		obs_source_release(in2);
	}
	obs_source_release(in);
	const bool back = Reset(before.base_width ? before.base_width : kW, before.base_height ? before.base_height : kH, before.fps_num ? before.fps_num : 30,
				before.fps_den ? before.fps_den : 1);
	Check(back, "project: the engine back to its test format");
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
}

} // namespace projtest
