/* MIDI control with the engine (core/midi.hpp + the switcher): included by myobs-tests.cpp inside its
 * anonymous namespace (uses Check, MakeSoundInput). No MIDI device on CI: the bytes a controller would
 * send go through the parser and the engine, which run the commands of the command bus - registered
 * here as the program registers them (appcommands.hpp: volume moves the real fader, cut, tbar).
 *
 *   - a CC moves the input fader (obs_source volume) along the console taper,
 *   - a note fires CUT,
 *   - a 14-bit pitch bend is the T-bar: a manual FADE that follows the bar, finishes at the other end,
 *     is cancelled back at the rest end, and is finished by a CUT pressed during it. */

namespace midie {

template <typename F> bool WaitFor(F f, int ms = 2000)
{
	for (int i = 0; i < ms / 10; i++) {
		if (f())
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return f();
}

void Feed(myobs::midi::Engine &e, myobs::midi::Parser &p, std::vector<uint8_t> bytes)
{
	std::vector<myobs::midi::Message> msgs;
	p.Feed(bytes.data(), bytes.size(), msgs);
	for (const auto &m : msgs)
		e.Handle("Test controller", m, os_gettime_ns() / 1000000);
}

void Run()
{
	using namespace myobs::midi;
	obs_source_t *in[2] = {MakeSoundInput(1, 0.1), MakeSoundInput(2, 0.2)};
	{
		myobs::Switcher sw;
		sw.AddInput(in[0], "MIDI 1");
		sw.AddInput(in[1], "MIDI 2");
		auto &bus = myobs::Commands();
		bus.Register("volume", [&sw](const myobs::CommandArgs &a) {
			const int i = myobs::ArgInt(a, 0, 0) - 1;
			const double db = myobs::ArgNumber(a, 1, std::nan(""));
			obs_source_t *src = sw.InputSource(i);
			if (!src || std::isnan(db))
				return false;
			const float target = db <= -89.99 ? 0.0f : (float)std::pow(10.0, std::min(db, 20.0) / 20.0);
			sw.Audio().RampVolume(src, target, 0);
			return true;
		});
		bus.Register("cut", [&sw](const myobs::CommandArgs &) {
			sw.Cut();
			return true;
		});
		bus.Register("tbar", [&sw](const myobs::CommandArgs &a) {
			sw.SetTBar((float)std::clamp(myobs::ArgNumber(a, 0, 0.0) / 100.0, 0.0, 1.0));
			return true;
		});
		sw.SetPreview(0);
		sw.Cut();
		WaitFor([&]() { return sw.Program() == 0; });
		sw.SetPreview(1);
		WaitFor([&]() { return sw.Preview() == 1; });

		Binding fader = Suggest("volume 1 0", 1, Type::CC);
		fader.mode = Mode::Absolute;
		fader.number = 7;
		Binding cut = Suggest("cut", -1, Type::NoteOn);
		cut.number = 60;
		Binding tbar = Suggest("tbar 0", 0, Type::PitchBend);
		tbar.mode = Mode::Absolute;
		Engine e;
		e.SetBindings({fader, cut, tbar});
		Parser p;

		/* 1. CC 7 = 64 on channel 1 moves input 1's fader */
		obs_source_set_volume(sw.InputSource(0), 1.0f);
		Feed(e, p, {0xB0, 7, 64});
		const float want = (float)std::pow(10.0, myobs::FaderDbFromPos(64 / 127.0) / 20.0);
		const bool moved = WaitFor([&]() { return std::fabs(obs_source_get_volume(sw.InputSource(0)) - want) < want * 0.002f; });
		std::printf("  MIDI CC 7 = 64 -> fader %.5f (expected %.5f, %.2f dB)\n", obs_source_get_volume(sw.InputSource(0)), want,
			    myobs::FaderDbFromPos(64 / 127.0));
		Check(moved, "midi: a CC moves the input fader (the source's volume) along the console taper");
		/* running status: the next values without a status byte */
		Feed(e, p, {7, 0xF8, 0});
		Check(WaitFor([&]() { return obs_source_get_volume(sw.InputSource(0)) == 0.0f; }), "midi: CC 0 (running status, clock between) = fader at -inf");

		/* 2. a note fires CUT */
		Feed(e, p, {0x90, 60, 127, 0x80, 60, 0});
		const bool cutDone = WaitFor([&]() { return sw.Program() == 1 && sw.Preview() == 0; });
		Check(cutDone, "midi: a note on fires CUT (Preview on air)");

		/* 3. T-bar by a 14-bit pitch bend: Program 2, Preview 1 */
		Feed(e, p, {0xE0, 0x00, 0x40}); /* 8192: the middle */
		const bool half = WaitFor([&]() { return sw.ManualTransition() && std::fabs(sw.FadeLevel() - 0.5f) < 0.01f; });
		std::printf("  T-bar at 50 %%: manual %d, level %.4f, program %d\n", (int)sw.ManualTransition(), sw.FadeLevel(), sw.Program());
		Check(half && sw.Program() == 1, "T-bar: the pitch bend at the middle holds a FADE at 50 % (still Program 2)");
		Feed(e, p, {0xE0, 0x20, 0x1F}); /* 4000 */
		const bool follows = WaitFor([&]() { return std::fabs(sw.FadeLevel() - 4000.0f / 16383.0f) < 0.005f; });
		Check(follows && sw.ManualTransition(), "T-bar: the transition follows the bar back down (24 %)");
		Feed(e, p, {0xE0, 0x7F, 0x7F}); /* the other end */
		const bool done = WaitFor([&]() { return !sw.ManualTransition() && sw.Program() == 0 && sw.Preview() == 1; });
		Check(done && sw.TBarRest() == 1.0f && !sw.Transitioning(), "T-bar: at the other end the transition is done, the bar rests there");
		/* back down halfway and up again: cancelled, nothing changes */
		Feed(e, p, {0xE0, 0x28, 0x46}); /* 9000: level 0.45 from the top */
		const bool started = WaitFor([&]() { return sw.ManualTransition() && std::fabs(sw.FadeLevel() - (1.0f - 9000.0f / 16383.0f)) < 0.01f; });
		Check(started, "T-bar: from its rest at the top the next transition goes down");
		Feed(e, p, {0xE0, 0x7F, 0x7F});
		const bool cancelled = WaitFor([&]() { return !sw.ManualTransition() && !sw.Transitioning(); });
		Check(cancelled && sw.Program() == 0 && sw.Preview() == 1, "T-bar: back at its rest end the transition is cancelled (Program unchanged)");
		/* CUT during a manual transition finishes it */
		Feed(e, p, {0xE0, 0x00, 0x20}); /* 4096: level 0.75 */
		WaitFor([&]() { return sw.ManualTransition(); });
		Feed(e, p, {0x90, 60, 100, 0x90, 60, 0});
		const bool finished = WaitFor([&]() { return !sw.Transitioning() && sw.Program() == 1; });
		Check(finished && !sw.ManualTransition(), "T-bar: CUT pressed during the manual transition finishes it");
		bus.Unregister("volume");
		bus.Unregister("cut");
		bus.Unregister("tbar");
	}
	for (obs_source_t *s : in)
		obs_source_release(s);
}

} // namespace midie
