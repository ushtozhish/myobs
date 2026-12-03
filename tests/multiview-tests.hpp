/* The interactive multiview (core/multiview.hpp, app/multiview_ui.hpp): included by myobs-tests.cpp inside its
 * anonymous namespace (uses Check, MakeInput). The window's mouse and T-bar run commands of the command bus;
 * here they are registered as the program registers them (appcommands.hpp: program, preview, take; midi_app.hpp:
 * tbar), so the same paths run without a window:
 *
 *   - hit testing: a point of the window (letterboxed picture, 16:9 and 9:16, Windows scaling 150 %) lands on
 *     the right input tile; Preview / Program, the bands and the screen tiles do nothing,
 *   - left click = «program N»: to air with the default transition (FADE here: a real fade runs),
 *   - right click = «preview N»: Preview only, Program untouched,
 *   - T-bar dragged in steps («tbar»): a manual FADE also when the default is CUT, done at 100 %,
 *   - MIDI (the «Мультивью-пульт» layout): a note = input to air, a CC sweep on the soft-takeover fader moves the
 *     T-bar to the end (transition done), tally LEDs and the fader feedback follow. */

namespace mvtest {

template <typename F> bool WaitFor(F f, int ms = 3000)
{
	for (int i = 0; i < ms / 5; i++) {
		if (f())
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	return f();
}

/* a canvas point -> a point of a view (Qt logical units) that shows the multiview letterboxed */
void CanvasToView(double x, double y, uint32_t baseW, uint32_t baseH, uint32_t cx, uint32_t cy, double r, double &lx, double &ly)
{
	const myobs::interact::Box b = myobs::interact::Letterbox(cx, cy, baseW, baseH);
	uint32_t cw = 0, ch = 0;
	myobs::Multiview::CanvasSize(baseW, baseH, cw, ch);
	lx = (b.x + x * b.w / cw) / r;
	ly = (b.y + y * b.h / ch) / r;
}

/* every tile's centre (and points near its corners) in a view of lw x lh logical units at scale r -> its input */
bool HitsAll(uint32_t baseW, uint32_t baseH, int lw, int lh, double r, int n, std::string &why)
{
	using MV = myobs::Multiview;
	uint32_t cw = 0, ch = 0;
	MV::CanvasSize(baseW, baseH, cw, ch);
	std::vector<int> shown;
	for (int i = 0; i < n; i++)
		shown.push_back(i == 1 ? 2 * n : i); /* the second tile is input 2n: inputs without a picture have no tile */
	const MV::Layout l = MV::MakeLayout(cw, ch, n + 1); /* + one screen tile */
	const uint32_t cx = (uint32_t)std::lround(lw * r), cy = (uint32_t)std::lround(lh * r);
	auto slot = [&](double x, double y) {
		double lx = 0, ly = 0, vx = 0, vy = 0;
		CanvasToView(x, y, baseW, baseH, cx, cy, r, lx, ly);
		if (!MV::ViewToCanvas(lx, ly, r, r, cx, cy, baseW, baseH, vx, vy))
			return MV::kNone - 1;
		return MV::HitTest(l, shown, 1, vx, vy);
	};
	for (int k = 0; k < n; k++) {
		const MV::Rect &t = l.tiles[k];
		const double in = std::max(2.0, t.w * 0.04);
		const double pts[5][2] = {{t.x + t.w / 2.0, t.y + t.h / 2.0}, {t.x + in, t.y + in}, {t.x + t.w - in, t.y + in},
					  {t.x + in, t.y + t.h - in}, {t.x + t.w - in, t.y + t.h - in}};
		for (const auto &p : pts) {
			const int s = slot(p[0], p[1]);
			if (s != shown[k]) {
				why = "tile " + std::to_string(k) + " at " + std::to_string((int)p[0]) + "," + std::to_string((int)p[1]) + " -> " + std::to_string(s);
				return false;
			}
		}
	}
	const MV::Rect &st = l.tiles[n];
	if (slot(st.x + st.w / 2.0, st.y + st.h / 2.0) != MV::kScreenSlot) {
		why = "screen tile";
		return false;
	}
	if (slot(l.preview.x + l.preview.w / 2.0, l.preview.y + l.preview.h / 2.0) != MV::kPreview ||
	    slot(l.program.x + l.program.w / 2.0, l.program.y + l.program.h / 2.0) != MV::kProgram) {
		why = "Preview / Program";
		return false;
	}
	return true;
}

void Run()
{
	using MV = myobs::Multiview;
	{ /* ---- hit testing ---- */
		std::string why;
		Check(HitsAll(1920, 1080, 1280, 720, 1.0, 8, why), "multiview click: 16:9, 8 inputs, 100 % - every tile hit is its input " + why);
		Check(HitsAll(1920, 1080, 1100, 760, 1.5, 13, why), "multiview click: 16:9 in a taller window (bands top/bottom), 150 % - every tile " + why);
		Check(HitsAll(1080, 1920, 900, 700, 1.5, 11, why), "multiview click: 9:16 letterboxed in a wide window, 150 % - every tile " + why);
		Check(HitsAll(1080, 1920, 405, 720, 1.25, 30, why), "multiview click: 9:16, 30 inputs, 125 % " + why);
		/* the bands around a letterboxed picture and the space between cells: nothing */
		double x = 0, y = 0;
		const bool band = MV::ViewToCanvas(10, 350, 1.5, 1.5, 1350, 1050, 1080, 1920, x, y); /* 9:16 in 900x700: bands left and right */
		Check(!band, "multiview click: a click in the band beside a letterboxed picture does nothing");
		const MV::Layout l = MV::MakeLayout(1920, 1080, 4); /* 4 tiles: one row in the middle of the lower half */
		Check(MV::HitTest(l, {0, 1, 2, 3}, 0, 5, l.tiles[0].y + 5) == MV::kNone || l.tiles[0].x <= 5,
		      "multiview click: beside the tile row nothing is hit");
		Check(MV::ClickCommand(3, false) == "program 4" && MV::ClickCommand(3, true) == "preview 4" && MV::ClickCommand(MV::kPreview, false).empty() &&
			      MV::ClickCommand(MV::kProgram, true).empty() && MV::ClickCommand(MV::kScreenSlot, false).empty() && MV::ClickCommand(MV::kNone, false).empty(),
		      "multiview click: left = «program N», right = «preview N», Preview / Program / screen tiles / nothing = no command");
	}

	obs_source_t *in[3] = {MakeInput(1), MakeInput(2), MakeInput(3)};
	{
		myobs::Switcher sw;
		sw.AddInput(in[0], "Cam 1");
		sw.AddInput(in[1], "Cam 2");
		sw.AddInput(in[2], "Clip");
		auto &bus = myobs::Commands();
		auto input = [&sw](const myobs::CommandArgs &a) {
			const int i = myobs::ArgInt(a, 0, 0) - 1;
			return i >= 0 && i < sw.InputCount() ? i : -1;
		};
		bus.Register("program", [&sw, input](const myobs::CommandArgs &a) { /* appcommands.hpp «program» */
			const int i = input(a);
			if (i < 0)
				return false;
			if (i == sw.Program() && !sw.Transitioning() && !sw.PendingRequests())
				return true;
			return sw.Take(i, myobs::Switcher::TakeSpec());
		});
		bus.Register("preview", [&sw, input](const myobs::CommandArgs &a) {
			const int i = input(a);
			if (i < 0)
				return false;
			sw.SetPreview(i);
			return true;
		});
		bus.Register("tbar", [&sw](const myobs::CommandArgs &a) { /* midi_app.hpp «tbar» */
			const double p = myobs::ArgNumber(a, 0, std::nan(""));
			if (std::isnan(p))
				return false;
			sw.SetTBar((float)std::clamp(p / 100.0, 0.0, 1.0));
			return true;
		});
		auto click = [](int slot, bool right) { /* mvui::Interact::Click */
			const std::string line = MV::ClickCommand(slot, right);
			return !line.empty() && myobs::Commands().RunLine(line);
		};
		sw.SetPreview(0);
		sw.Cut();
		WaitFor([&]() { return sw.Program() == 0; });

		/* left click on input 3's tile: to air with the default transition (FADE 400 ms) */
		sw.SetDefaultTake({myobs::Switcher::TakeKind::Fade, 400});
		click(2, false);
		float seen = 0.0f;
		const bool fading = WaitFor([&]() {
			seen = std::max(seen, sw.FadeLevel());
			return sw.Transitioning() && sw.FadeLevel() > 0.05f && sw.FadeLevel() < 0.95f;
		});
		const bool aired = WaitFor([&]() { return sw.Program() == 2 && !sw.Transitioning(); });
		std::printf("  multiview left click: fade seen %d (level up to %.2f), program %d, preview %d\n", (int)fading, seen, sw.Program(), sw.Preview());
		Check(fading && aired && sw.Preview() == 0, "multiview: left click on a tile = to air with the default transition (a FADE ran, input 3 on air)");

		/* right click on input 2's tile: Preview only */
		click(1, true);
		const bool pv = WaitFor([&]() { return sw.Preview() == 1; });
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		Check(pv && sw.Program() == 2 && !sw.Transitioning(), "multiview: right click on a tile = to Preview only (Program unchanged)");
		Check(!click(MV::kProgram, false) && !click(MV::kPreview, true) && sw.Program() == 2 && sw.Preview() == 1,
		      "multiview: clicks on Program / Preview do nothing");

		/* T-bar by the mouse in steps: a manual FADE although the default is CUT; done at 100 % */
		sw.SetDefaultTake({myobs::Switcher::TakeKind::Cut, 0});
		bool follows = true;
		for (int p = 10; p <= 90; p += 10) {
			bus.RunLine("tbar " + std::to_string(p));
			const bool ok = WaitFor([&]() { return sw.ManualTransition() && std::fabs(sw.FadeLevel() - p / 100.0f) < 0.011f; });
			if (!ok || sw.Program() != 2) {
				std::printf("  T-bar step %d: manual %d level %.3f program %d\n", p, (int)sw.ManualTransition(), sw.FadeLevel(), sw.Program());
				follows = false;
			}
		}
		Check(follows, "multiview T-bar: dragged in steps the manual FADE follows the bar (default CUT does not matter)");
		bus.RunLine("tbar 100");
		const bool done = WaitFor([&]() { return !sw.ManualTransition() && !sw.Transitioning() && sw.Program() == 1 && sw.Preview() == 2; });
		Check(done && sw.TBarRest() == 1.0f, "multiview T-bar: at 100 % the transition is done (Preview on air), the bar rests at the end");
		/* from the end half back and back again: cancelled */
		bus.RunLine("tbar 60");
		WaitFor([&]() { return sw.ManualTransition(); });
		bus.RunLine("tbar 100");
		const bool cancelled = WaitFor([&]() { return !sw.ManualTransition() && !sw.Transitioning(); });
		Check(cancelled && sw.Program() == 1, "multiview T-bar: back at its rest end the transition is cancelled");

		/* ---- MIDI: the «Мультивью-пульт» layout (X-Touch Mini, layer A, channel 11) ---- */
		using namespace myobs::midi;
		std::vector<Binding> b;
		for (int i = 0; i < 3; i++) {
			Binding p = Suggest("preview " + std::to_string(i + 1), -1, Type::NoteOn);
			p.channel = 10;
			p.number = 8 + i;
			p.onValue = 1;
			p.feedbackNumber = i;
			b.push_back(p);
			Binding g = Suggest("program " + std::to_string(i + 1), -1, Type::NoteOn);
			g.channel = 10;
			g.number = 16 + i;
			g.onValue = 1;
			g.previewValue = 2;
			g.feedbackNumber = 8 + i;
			b.push_back(g);
		}
		Binding fader = Suggest("tbar 0", 0, Type::CC);
		fader.channel = 10;
		fader.number = 9;
		b.push_back(fader);
		Engine e;
		Engine::Host h;
		h.run = [](const std::string &line) { return myobs::Commands().RunLine(line); };
		h.state = [&sw](const std::string &name, const myobs::CommandArgs &a, int vp) -> std::optional<double> {
			if (vp >= 0)
				return name == "tbar" ? std::optional<double>(sw.TBarTarget() * 100.0) : std::nullopt; /* as midi_app.hpp */
			const int k = myobs::ArgInt(a, 0, 0) - 1;
			if (name == "program")
				return k == sw.Program() ? 1.0 : k == sw.Preview() ? 2.0 : 0.0;
			if (name == "preview")
				return k == sw.Preview() ? 1.0 : 0.0;
			return std::nullopt;
		};
		h.send = [](const std::string &, const std::vector<uint8_t> &) {};
		e.SetHost(h);
		e.SetBindings(b);
		Parser parser;
		uint64_t now = 100000;
		auto feed = [&](std::vector<uint8_t> bytes) {
			std::vector<Message> msgs;
			parser.Feed(bytes.data(), bytes.size(), msgs);
			for (const Message &m : msgs)
				e.Handle("X-TOUCH MINI", m, now += 20);
		};
		/* lower button 1 (note 16) = input 1 to air (default CUT) */
		feed({0x9A, 16, 127, 0x8A, 16, 0});
		const bool noted = WaitFor([&]() { return sw.Program() == 0 && !sw.Transitioning(); });
		Check(noted, "multiview MIDI: a note of the lower row puts its input to air (program 1)");
		feed({0x9A, 9, 127, 0x8A, 9, 0}); /* upper button 2 = input 2 to Preview */
		WaitFor([&]() { return sw.Preview() == 1; });
		e.UpdateFeedback(now += 1000);
		const auto &sent = e.SentFeedback();
		auto led = [&](int note) {
			auto it = sent.find("|1|10|" + std::to_string(note));
			return it == sent.end() ? -1 : it->second;
		};
		std::printf("  MIDI tally: program LEDs %d %d %d, preview LEDs %d %d %d\n", led(8), led(9), led(10), led(0), led(1), led(2));
		Check(led(8) == 1 && led(9) == 2 && led(10) == 0 && led(1) == 1 && led(0) == 0,
		      "multiview MIDI: tally LEDs - program row lit on air (blinking in Preview), preview row lit in Preview");
		/* the fader: the bar rests at the top (100) after the last take: soft takeover picks it up there, then a sweep down */
		const float restBefore = sw.TBarRest();
		const int from = restBefore >= 0.5f ? 127 : 0, to = 127 - from;
		bool mid = false;
		for (int v = from; from > to ? v >= to : v <= to; v += from > to ? -4 : 4) {
			feed({0xBA, 9, (uint8_t)v});
			std::this_thread::sleep_for(std::chrono::milliseconds(8));
			if (sw.ManualTransition() && sw.FadeLevel() > 0.3f && sw.FadeLevel() < 0.7f)
				mid = true;
		}
		feed({0xBA, 9, (uint8_t)to});
		/* as after TAKE (vMix): the former Program (input 1) is in Preview, and stays there */
		const bool swept = WaitFor([&]() { return !sw.ManualTransition() && !sw.Transitioning() && sw.Program() == 1 && sw.Preview() == 0; });
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		const bool stays = sw.Program() == 1 && sw.Preview() == 0 && !sw.PendingRequests();
		std::printf("  MIDI T-bar sweep %d -> %d: mid-way seen %d, program %d, preview %d, manual %d, transitioning %d, bar %.3f rest %.0f\n", from, to,
			    (int)mid, sw.Program(), sw.Preview(), (int)sw.ManualTransition(), (int)sw.Transitioning(), sw.TBar(), sw.TBarRest());
		Check(mid && swept && stays,
		      "multiview MIDI: a CC sweep on the T-bar fader (soft takeover) runs a manual FADE and completes it, the former Program in Preview");
		/* motor fader / LED ring: follows the on-screen T-bar */
		bus.RunLine("tbar 30");
		WaitFor([&]() { return std::fabs(sw.TBar() - 0.3f) < 0.001f; });
		e.UpdateFeedback(now += 1000);
		auto fb = e.SentFeedback().find("|3|10|9");
		const int fv = fb == e.SentFeedback().end() ? -1 : fb->second;
		Check(fv == (int)std::lround(0.3 * 127), "multiview MIDI: the fader feedback follows the on-screen T-bar (" + std::to_string(fv) + ")");
		bus.RunLine(sw.TBarRest() >= 0.5f ? "tbar 100" : "tbar 0");
		WaitFor([&]() { return !sw.ManualTransition(); });

		bus.Unregister("program");
		bus.Unregister("preview");
		bus.Unregister("tbar");
	}
	for (obs_source_t *s : in)
		obs_source_release(s);
}

} // namespace mvtest
