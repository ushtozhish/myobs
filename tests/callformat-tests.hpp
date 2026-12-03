/* Calls: the guest's format (core/callformat.*) and what the guest gets back (Calls return: picture
 * from any input / screen, sound with mix-minus, live changes without clicks), on the engine.
 * Included by myobs-tests.cpp (uses its Check, ReadSource, MakeInput, MakeSoundInput, kW / kH). */
#pragma once

#include "callformat.hpp"

namespace callfmt {

/* a «guest» picture of any size: top third red, middle green, bottom third blue (like a phone held
 * upright); answers myobs_call_rotation like a call input */
struct Portrait {
	obs_source_t *self = nullptr;
	std::atomic<uint32_t> w{1080}, h{1920};
	std::atomic<int> rotation{0};
};

void RegisterPortrait()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = "myobs_test_portrait";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
	info.get_name = [](void *) { return "Test portrait"; };
	info.create = [](obs_data_t *, obs_source_t *source) -> void * {
		auto *p = new Portrait();
		p->self = source;
		proc_handler_add(obs_source_get_proc_handler(source), "void myobs_call_rotation(out int rotation)",
				 [](void *data, calldata_t *cd) { calldata_set_int(cd, "rotation", static_cast<Portrait *>(data)->rotation.load()); }, p);
		return p;
	};
	info.destroy = [](void *data) { delete static_cast<Portrait *>(data); };
	info.get_width = [](void *data) { return static_cast<Portrait *>(data)->w.load(); };
	info.get_height = [](void *data) { return static_cast<Portrait *>(data)->h.load(); };
	info.video_render = [](void *data, gs_effect_t *) {
		auto *p = static_cast<Portrait *>(data);
		const uint32_t w = p->w, h = p->h;
		if (!w || !h)
			return;
		gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
		gs_eparam_t *color = gs_effect_get_param_by_name(solid, "color");
		const uint32_t colors[3] = {0xFF0000FF, 0xFF00FF00, 0xFFFF0000}; /* ABGR: red, green, blue */
		for (int band = 0; band < 3; band++) {
			vec4 c;
			vec4_from_rgba(&c, colors[band]);
			gs_effect_set_vec4(color, &c);
			gs_matrix_push();
			gs_matrix_translate3f(0.0f, (float)(h * band / 3), 0.0f);
			while (gs_effect_loop(solid, "Solid"))
				gs_draw_sprite(nullptr, 0, w, h / 3 + (band == 2 ? h % 3 : 0));
			gs_matrix_pop();
		}
	};
	obs_register_source(&info);
}

/* the colour at a point: 'R', 'G', 'B', 'K' (black / transparent), '?' */
char ColorAt(const std::vector<uint8_t> &px, uint32_t stride, uint32_t x, uint32_t y)
{
	if (px.empty())
		return '?';
	const uint8_t *p = &px[(size_t)y * stride + (size_t)x * 4];
	const int r = p[0], g = p[1], b = p[2], a = p[3];
	if (a < 40 || (r < 40 && g < 40 && b < 40))
		return 'K';
	if (r > 180 && g < 80 && b < 80)
		return 'R';
	if (g > 180 && r < 80 && b < 80)
		return 'G';
	if (b > 180 && r < 80 && g < 80)
		return 'B';
	return '?';
}

std::string Row(const std::vector<uint8_t> &px, uint32_t stride, uint32_t w, uint32_t y)
{
	std::string s;
	for (int i = 0; i < 9; i++)
		s += ColorAt(px, stride, std::min(w - 1, (uint32_t)(w * (2 * i + 1) / 18)), y);
	return s;
}

void TestPure()
{
	using namespace ::myobs;
	uint32_t w = 0, h = 0;
	GuestFrameSize(GuestFormat::Project, 1920, 1080, 1080, 1920, &w, &h);
	Check(w == 1920 && h == 1080, "guest format: «as the project» = the canvas, whatever the guest sends");
	GuestFrameSize(GuestFormat::Tall, 1920, 1080, 1920, 1080, &w, &h);
	Check(w == 608 && h == 1080, "guest format: 9:16 in a 16:9 project = 608x1080 (" + std::to_string(w) + "x" + std::to_string(h) + ")");
	GuestFrameSize(GuestFormat::Classic, 1920, 1080, 0, 0, &w, &h);
	Check(w == 1440 && h == 1080, "guest format: 4:3 = 1440x1080");
	GuestFrameSize(GuestFormat::Any, 1920, 1080, 720, 1280, &w, &h);
	Check(w == 720 && h == 1280, "guest format: «any» = as the guest sends");
	/* 1080x1920 into 16:9: fill crops the middle 607.5 rows, fit puts a 607.5 px wide picture in the middle */
	FitGeometry f = FitFrame(1080, 1920, 1920, 1080, GuestFit::Fill);
	Check(std::fabs(f.sh - 607.5) < 0.01 && std::fabs(f.sy - 656.25) < 0.01 && f.dw == 1920 && f.dh == 1080,
	      "fill: 1080x1920 -> 16:9 takes the centre (rows 656..1264), the whole frame filled");
	f = FitFrame(1080, 1920, 1920, 1080, GuestFit::Fit);
	Check(std::fabs(f.dw - 607.5) < 0.01 && std::fabs(f.dx - 656.25) < 0.01 && f.sw == 1080 && f.sh == 1920,
	      "fit: 1080x1920 -> 16:9 whole picture 607.5 px wide in the middle, bands on the sides");
	Check(FormatMismatch(1080, 1920, 0, 16.0 / 9.0) == GuestMismatch::HoldsPortrait, "mark: a portrait picture for 16:9 = «holds the phone vertically»");
	Check(FormatMismatch(1920, 1080, 0, 9.0 / 16.0) == GuestMismatch::HoldsLandscape, "mark: a landscape picture for 9:16 = «holds it horizontally»");
	Check(FormatMismatch(1280, 720, 0, 16.0 / 9.0) == GuestMismatch::None && FormatMismatch(1920, 1088, 0, 16.0 / 9.0) == GuestMismatch::None,
	      "mark: none for the right format (also 1920x1088)");
	Check(FormatMismatch(1080, 1920, 90, 16.0 / 9.0) == GuestMismatch::None, "mark: none when the page asks to turn the portrait picture (forcelandscape)");
	Check(FormatMismatch(640, 480, 0, 16.0 / 9.0) == GuestMismatch::OtherShape, "mark: 4:3 for 16:9 = another shape");
	Check(FormatMismatch(0, 0, 0, 16.0 / 9.0) == GuestMismatch::None && FormatMismatch(1080, 1920, 0, 0.0) == GuestMismatch::None,
	      "mark: none without a picture or for «any»");
	Check(GuestFormatLinkParams(GuestFormat::Wide, 1920, 1080, "en").rfind("&aspectratio=1.777778&forcelandscape&welcome=", 0) == 0,
	      "link: 16:9 asks &aspectratio=1.777778&forcelandscape and a hint");
	Check(GuestFormatLinkParams(GuestFormat::Project, 1080, 1920, "ru").rfind("&aspectratio=0.5625&forceportrait&welcome=", 0) == 0,
	      "link: a 9:16 project asks &aspectratio=0.5625&forceportrait");
	Check(GuestFormatLinkParams(GuestFormat::Any, 1920, 1080, "ru").empty(), "link: «any» asks nothing");
	Check(GuestHint(GuestFormat::Wide, 0, 0, "kk") == "Телефонды көлденең ұстаңыз" && GuestHint(GuestFormat::Wide, 0, 0, "ru") == "Держите телефон горизонтально",
	      "hint: Kazakh and Russian texts");
	Check(GuestFormatFromText("16x9") == 1 && GuestFormatFromText("9:16") == 2 && GuestFormatFromText("project") == 0 &&
		      GuestFormatFromText("any") == 5 && GuestFormatFromText("2:1") == -1,
	      "format names for the command call/format");
	/* the CPU reference on a 1080x1920 picture */
	std::vector<uint8_t> src(1080u * 1920u * 4u);
	for (uint32_t y = 0; y < 1920; y++)
		for (uint32_t x = 0; x < 1080; x++) {
			uint8_t *p = &src[((size_t)y * 1080 + x) * 4];
			p[0] = y < 640 ? 255 : 0;
			p[1] = y >= 640 && y < 1280 ? 255 : 0;
			p[2] = y >= 1280 ? 255 : 0;
			p[3] = 255;
		}
	const auto fill = FitPictureCpu(src.data(), 1080, 1920, 1080 * 4, 0, 192, 108, GuestFit::Fill);
	const auto fit = FitPictureCpu(src.data(), 1080, 1920, 1080 * 4, 0, 192, 108, GuestFit::Fit);
	const auto turned = FitPictureCpu(src.data(), 1080, 1920, 1080 * 4, 90, 192, 108, GuestFit::Fill);
	Check(Row(fill, 192 * 4, 192, 2) == "GGGGGGGGG" && Row(fill, 192 * 4, 192, 105) == "GGGGGGGGG", "CPU fill: only the green middle");
	Check(Row(fit, 192 * 4, 192, 2) == "KKKRRRKKK" && Row(fit, 192 * 4, 192, 54) == "KKKGGGKKK" && Row(fit, 192 * 4, 192, 105) == "KKKBBBKKK",
	      "CPU fit: the whole picture in the middle, bands on the sides (" + Row(fit, 192 * 4, 192, 2) + ")");
	Check(Row(turned, 192 * 4, 192, 54) == "BBBGGGRRR", "CPU turned 90° clockwise: the top (red) on the right (" + Row(turned, 192 * 4, 192, 54) + ")");
}

void TestFilter()
{
	using namespace ::myobs;
	RegisterPortrait();
	obs_source_t *src = obs_source_create("myobs_test_portrait", "guest portrait", nullptr, nullptr);
	auto *p = static_cast<Portrait *>(obs_obj_get_data(src));
	obs_source_inc_showing(src);
	SetCallGuestFormat(src, GuestFormat::Project, GuestFit::Fill);
	uint32_t stride = 0;
	Check(obs_source_get_width(src) == kW && obs_source_get_height(src) == kH,
	      "call format filter: a 1080x1920 guest gives the project's size " + std::to_string(obs_source_get_width(src)) + "x" +
		      std::to_string(obs_source_get_height(src)));
	auto px = ReadSource(src, kW, kH, stride);
	std::printf("  fill: top %s, middle %s, bottom %s\n", Row(px, stride, kW, 3).c_str(), Row(px, stride, kW, kH / 2).c_str(),
		    Row(px, stride, kW, kH - 4).c_str());
	Check(Row(px, stride, kW, 3) == "GGGGGGGGG" && Row(px, stride, kW, kH / 2) == "GGGGGGGGG" && Row(px, stride, kW, kH - 4) == "GGGGGGGGG",
	      "fill on the GPU: 1080x1920 -> 16:9 is the green centre over the whole frame");
	SetCallGuestFormat(src, GuestFormat::Project, GuestFit::Fit);
	px = ReadSource(src, kW, kH, stride);
	std::printf("  fit: top %s, middle %s, bottom %s\n", Row(px, stride, kW, 3).c_str(), Row(px, stride, kW, kH / 2).c_str(),
		    Row(px, stride, kW, kH - 4).c_str());
	Check(Row(px, stride, kW, 3) == "KKKRRRKKK" && Row(px, stride, kW, kH / 2) == "KKKGGGKKK" && Row(px, stride, kW, kH - 4) == "KKKBBBKKK",
	      "fit on the GPU: the whole 9:16 picture in the middle, black bands on the sides");
	/* the GPU against the CPU reference at the sample points */
	{
		std::vector<uint8_t> ref(1080u * 1920u * 4u);
		for (uint32_t y = 0; y < 1920; y++)
			for (uint32_t x = 0; x < 1080; x++) {
				uint8_t *q = &ref[((size_t)y * 1080 + x) * 4];
				q[0] = y < 640 ? 255 : 0;
				q[1] = y >= 640 && y < 1280 ? 255 : 0;
				q[2] = y >= 1280 ? 255 : 0;
				q[3] = 255;
			}
		const auto cpu = FitPictureCpu(ref.data(), 1080, 1920, 1080 * 4, 0, kW, kH, GuestFit::Fit);
		bool same = !px.empty();
		for (uint32_t y : {3u, kH / 4, kH / 2, 3 * kH / 4, kH - 4})
			same = same && Row(px, stride, kW, y) == Row(cpu, kW * 4, kW, y);
		Check(same, "fit on the GPU = the CPU reference");
	}
	/* the page asks to turn the picture (forcelandscape on a phone locked in portrait) */
	SetCallGuestFormat(src, GuestFormat::Project, GuestFit::Fill);
	p->rotation = 90;
	std::this_thread::sleep_for(std::chrono::milliseconds(600)); /* the filter polls the rotation */
	px = ReadSource(src, kW, kH, stride);
	std::printf("  turned 90: middle %s\n", Row(px, stride, kW, kH / 2).c_str());
	Check(Row(px, stride, kW, kH / 2) == "BBBGGGRRR", "rotate_video 90: the portrait picture turned clockwise fills 16:9 (top on the right)");
	p->rotation = 0;
	std::this_thread::sleep_for(std::chrono::milliseconds(600));
	/* the guest turns his phone again and again: same size, never a black or empty frame */
	bool sizeSame = true, neverBlack = true;
	for (int i = 0; i < 20; i++) {
		p->w = i % 2 ? 1920u : 1080u;
		p->h = i % 2 ? 1080u : 1920u;
		sizeSame = sizeSame && obs_source_get_width(src) == kW && obs_source_get_height(src) == kH;
		px = ReadSource(src, kW, kH, stride);
		neverBlack = neverBlack && ColorAt(px, stride, kW / 2, kH / 2) == 'G';
	}
	Check(sizeSame, "turning the phone 20 times: the call's size never changes (no re-created source, no jump)");
	Check(neverBlack, "turning the phone 20 times: never a black frame");
	/* between two pictures the guest's has no size: the last picture stays */
	const long long held0 = CallFormatHeldFrames(src);
	p->w = 0;
	p->h = 0;
	px = ReadSource(src, kW, kH, stride);
	Check(obs_source_get_width(src) == kW && ColorAt(px, stride, kW / 2, kH / 2) == 'G' && CallFormatHeldFrames(src) > held0,
	      "no guest picture for a moment: the last one is drawn (no black frame), the size stays");
	p->w = 1080;
	p->h = 1920;
	/* «any format»: the guest's own size */
	SetCallGuestFormat(src, GuestFormat::Any, GuestFit::Fill);
	Check(obs_source_get_width(src) == 1080 && obs_source_get_height(src) == 1920, "«any format»: the call is as the guest sends");
	SetCallGuestFormat(src, GuestFormat::Wide, GuestFit::Fill);
	int filters = 0;
	obs_source_enum_filters(
		src, [](obs_source_t *, obs_source_t *f, void *n) {
			if (std::strcmp(obs_source_get_id(f), kCallFormatFilterId) == 0)
				(*static_cast<int *>(n))++;
		},
		&filters);
	Check(filters == 1, "format changes reuse one filter (no new source)");
	obs_source_dec_showing(src);
	obs_source_release(src);
}

/* «Видео гостю»: any input, a screen; a deleted input -> program without overlays; saved and loaded */
void TestReturnChoices()
{
	using namespace ::myobs;
	if (!obs_source_get_display_name(kCallSourceId)) {
		Check(false, "return choices: call input registered");
		return;
	}
	obs_data_t *cs = obs_data_create();
	obs_data_set_string(cs, "stream_id", "myobstestret");
	obs_source_t *call = obs_source_create_private(kCallSourceId, "Guest", cs);
	obs_data_release(cs);
	obs_source_t *cam = MakeInput(5);
	obs_source_t *studio = MakeInput(6);
	{
		Switcher sw;
		sw.AddInput(studio, "Studio");
		sw.AddInput(cam, "Camera 5");
		sw.AddInput(call, "Guest");
		ScreenBuses screens(&sw);
		Calls &calls = Calls::Get();
		calls.Attach(call, &sw.Audio());
		calls.SetFeedResolver([&](ReturnVideo kind, obs_source_t *input, int screen) -> obs_source_t * {
			if (kind == ReturnVideo::Screen)
				return screens.Source(screen) ? obs_source_get_ref(screens.Source(screen)) : nullptr;
			if (kind == ReturnVideo::Input && input)
				return obs_source_get_ref(input);
			if (kind == ReturnVideo::Clean)
				return obs_source_get_ref(sw.CleanProgram());
			return nullptr;
		});
		CallReturn r;
		r.video = true;
		r.source = ReturnVideo::Input;
		r.input = cam;
		calls.SetReturn(call, r);
		Calls::SaveReturnSettings(call, r);
		Check(calls.Return(call).source == ReturnVideo::Input && calls.Return(call).input == cam && obs_source_active(cam),
		      "return: the guest sees one input (kept running)");
		r.source = ReturnVideo::Screen;
		r.input = nullptr;
		r.screen = 2;
		calls.SetReturn(call, r);
		obs_source_t *seen = calls.ResolveFeed(ReturnVideo::Screen, nullptr, 2);
		Check(calls.Return(call).source == ReturnVideo::Screen && calls.Return(call).screen == 2 && seen == screens.Source(2),
		      "return: the guest sees what screen 3 shows (its bus)");
		obs_source_release(seen);
		/* saved and loaded (the project keeps the call's settings) */
		Calls::SaveReturnSettings(call, r);
		CallReturn back = Calls::ReturnFromSettings(call, [&](const std::string &) { return nullptr; });
		Check(back.source == ReturnVideo::Screen && back.screen == 2 && back.video, "return: screen saved and loaded");
		r.source = ReturnVideo::Input;
		r.input = cam;
		r.screen = 0;
		calls.SetReturn(call, r);
		Calls::SaveReturnSettings(call, r);
		back = Calls::ReturnFromSettings(call, [&](const std::string &name) { return name == "input 5" ? cam : nullptr; });
		Check(back.source == ReturnVideo::Input && back.input == cam, "return: input saved by name and loaded");
		back = Calls::ReturnFromSettings(call, [&](const std::string &) { return nullptr; });
		Check(back.source == ReturnVideo::Clean && !back.input, "return: an input missing at load -> program without overlays");
		/* the chosen input is deleted: program without overlays, at once, the settings follow */
		const uint64_t starts = calls.ReturnStarts(call);
		Check(calls.InputRemoved(cam) == 1, "return: deleting the shown input moves the call");
		Check(calls.Return(call).source == ReturnVideo::Clean && !calls.Return(call).input,
		      "return: the guest of a deleted input sees the program without overlays");
		obs_source_t *clean = calls.ResolveFeed(ReturnVideo::Clean, nullptr, 0);
		Check(clean != nullptr, "return: the program without overlays is there to draw (no black frame)");
		obs_source_release(clean);
		obs_data_t *s = obs_source_get_settings(call);
		Check(obs_data_get_int(s, "myobs_return_source") == (int)ReturnVideo::Clean, "return: the project keeps «program without overlays»");
		obs_data_release(s);
		Check(calls.ReturnStarts(call) == starts, "return: the change never restarts the connection");
		/* names for the command call/return */
		Check(Calls::ReturnVideoFromText("screen") == (int)ReturnVideo::Screen && Calls::ReturnVideoFromText("black") == (int)ReturnVideo::None &&
			      Calls::ReturnVideoFromText("clean") == (int)ReturnVideo::Clean && Calls::ReturnVideoFromText("xyz") == -1,
		      "return: source names of call/return");
		/* «Звук гостю»: saved with the call, applied back */
		calls.SetGuestSound(call, 1, false);
		const std::string sink = Calls::SinkId(call);
		Check(sw.Audio().BusToSink(1, sink) && !sw.Audio().BusToSink(0, sink) && !sw.Audio().SinkMinusEnabled(sink) &&
			      calls.GuestSoundBus(call) == 1 && !calls.GuestSoundMinus(call),
		      "sound to the guest: bus A as it is");
		sw.Audio().SetBusToSink(1, sink, false);
		sw.Audio().SetSinkMinusEnabled(sink, true);
		Check(calls.ApplySavedGuestSound(call) && sw.Audio().BusToSink(1, sink) && !sw.Audio().SinkMinusEnabled(sink),
		      "sound to the guest: saved with the call and applied back (project load)");
		calls.SetGuestSound(call, kGuestBusNone, true);
		Check(calls.GuestSoundBus(call) == kGuestBusNone, "sound to the guest: silence");
		calls.SetFeedResolver(nullptr);
		calls.Detach(call);
	}
	obs_source_release(cam);
	obs_source_release(studio);
	obs_source_release(call);
}

/* a sink that keeps the largest step between two samples (a click) */
class StepSink : public myobs::AudioSink {
public:
	std::atomic<bool> armed{false};
	std::atomic<float> maxStep{0.0f};
	std::atomic<int> clicks{0};
	float last = 0.0f;
	bool have = false;
	void Push(const float *l, const float *, size_t n) override
	{
		for (size_t i = 0; i < n; i++) {
			const float v = l ? l[i] : 0.0f;
			if (have && armed) {
				const float d = std::fabs(v - last);
				if (d > maxStep)
					maxStep = d;
				if (d > 0.05f)
					clicks++;
			}
			last = v;
			have = true;
		}
	}
};

/* the guest's sound switched 20 times live: bus, mix-minus on / off, silence - crossfaded, no click */
void TestSoundCrossfade()
{
	obs_source_t *mic = MakeSoundInput(21, 0.5), *other = MakeSoundInput(22, 0.2), *guest = MakeSoundInput(23, 0.3);
	auto probe = std::make_shared<StepSink>();
	{
		myobs::Switcher sw;
		sw.AddInput(mic, "xf mic");
		sw.AddInput(other, "xf other");
		sw.AddInput(guest, "xf guest");
		for (int i = 0; i < 3; i++)
			sw.SetAudioAfv(i, false);
		sw.SetAudioRoute(1, 0, false);
		sw.SetAudioRoute(1, 1, true); /* other: bus A only */
		myobs::AudioBus &a = sw.Audio();
		const std::string id = std::string(myobs::kCallSinkPrefix) + "xfade";
		a.AddSink(id, probe);
		a.SetSinkMinus(id, {guest});
		a.SetBusToSink(0, id, true);
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		probe->armed = true;
		for (int i = 0; i < 20; i++) {
			switch (i % 4) {
			case 0: /* Мастер as it is (0.8) */
				a.SetSinkMinusEnabled(id, false);
				break;
			case 1: /* bus A (0.2) */
				a.SetBusToSink(0, id, false);
				a.SetBusToSink(1, id, true);
				break;
			case 2: /* silence */
				a.SetBusToSink(1, id, false);
				break;
			default: /* Мастер minus the guest (0.5) */
				a.SetSinkMinusEnabled(id, true);
				a.SetBusToSink(0, id, true);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(120));
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		probe->armed = false;
		std::printf("  sound to the guest switched 20 times: largest step %.4f, steps over 0.05: %d\n", probe->maxStep.load(),
			    probe->clicks.load());
		Check(probe->clicks.load() <= 2, "sound to the guest switched live 20 times: crossfaded, no clicks (largest step " +
							  std::to_string(probe->maxStep.load()) + ")");
		a.RemoveSink(id);
	}
	obs_source_release(mic);
	obs_source_release(other);
	obs_source_release(guest);
}

void Run()
{
	std::printf("  -- call format: pure\n");
	TestPure();
	std::printf("  -- call format: filter on the GPU\n");
	TestFilter();
	std::printf("  -- call return: choices\n");
	TestReturnChoices();
	std::printf("  -- call return: sound crossfade\n");
	TestSoundCrossfade();
}

} // namespace callfmt
