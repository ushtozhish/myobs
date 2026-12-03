/* Triggers (included by myobs-tests.cpp): command actions in order at the right ticks, chained delays,
 * transition-end / Preview events, the project file round trip of command actions, «Убрать оверлеи»,
 * and an audio file played off air by a trigger while its picture is not on air. */
#pragma once


namespace trig {

struct Fired {
	std::string line;
	uint64_t frame;
};

struct Log {
	std::mutex m;
	std::vector<Fired> fired;
	std::atomic<uint64_t> cutFrame{0}, fadeStart{0}, fadeEnd{0};
	void Add(const std::string &l, uint64_t f)
	{
		std::lock_guard<std::mutex> lock(m);
		fired.push_back({l, f});
	}
	std::vector<Fired> Take()
	{
		std::lock_guard<std::mutex> lock(m);
		std::vector<Fired> out;
		out.swap(fired);
		return out;
	}
};

::myobs::TriggerAction Cmd(const std::string &name, std::vector<std::string> values, double delay, obs_source_t *in0 = nullptr)
{
	::myobs::TriggerAction a;
	a.kind = ::myobs::TriggerAction::Kind::Command;
	a.command = name;
	a.values = std::move(values);
	a.valueInputs.assign(a.values.size(), nullptr);
	if (in0 && !a.valueInputs.empty())
		a.valueInputs[0] = in0;
	a.delaySec = delay;
	return a;
}

const Fired *Find(const std::vector<Fired> &v, const std::string &line)
{
	for (const Fired &f : v)
		if (f.line == line)
			return &f;
	return nullptr;
}

void Wait(const std::function<bool()> &done, int ms)
{
	for (int i = 0; i < ms / 10 && !done(); i++)
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

/* 3 commands with delays fire in list order at their ticks; a disabled one never; «@self» = the input */
void TestCommandOrder()
{
	obs_source_t *in[3] = {MakeInput(1), MakeInput(2), MakeInput(3)};
	{
		::myobs::Switcher sw;
		Log log;
		for (int i = 0; i < 3; i++)
			sw.AddInput(in[i], "Cmd " + std::to_string(i + 1));
		sw.SetCommandHandler([&log](const std::string &l, uint64_t f) { log.Add(l, f); });
		sw.SetEventCallback([&log](const ::myobs::Switcher::Event &e) {
			if (e.kind == ::myobs::Switcher::Event::Kind::Cut)
				log.cutFrame = e.frame;
			if (e.kind == ::myobs::Switcher::Event::Kind::FadeStart)
				log.fadeStart = e.frame;
			if (e.kind == ::myobs::Switcher::Event::Kind::FadeEnd)
				log.fadeEnd = e.frame;
		});
		::myobs::Trigger t{::myobs::TriggerEvent::OnAir, {}};
		t.actions.push_back(Cmd("test/a", {::myobs::kSelfInput}, 0.0));
		t.actions.push_back(Cmd("test/b", {"x"}, 0.2));
		t.actions.push_back(Cmd("test/c", {"1"}, 0.5, in[2])); /* input value: its number when it runs */
		::myobs::TriggerAction off = Cmd("test/off", {}, 0.1);
		off.enabled = false;
		t.actions.push_back(off);
		::myobs::Trigger end{::myobs::TriggerEvent::OnAirEnd, {Cmd("test/end", {}, 0.0)}};
		::myobs::Trigger offEnd{::myobs::TriggerEvent::OffAirEnd, {Cmd("test/offend", {}, 0.0)}};
		sw.SetTriggers(1, {t, end});
		sw.SetTriggers(0, {offEnd});
		sw.SetTriggers(2, {{::myobs::TriggerEvent::PreviewIn, {Cmd("test/preview", {}, 0.0)}},
				   {::myobs::TriggerEvent::PreviewOut, {Cmd("test/unpreview", {}, 0.0)}}});
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		log.Take();
		sw.SetPreview(1);
		sw.Cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(1200));
		std::vector<Fired> f = log.Take();
		for (const Fired &x : f)
			std::printf("  fired «%s» at frame %llu (CUT at %llu)\n", x.line.c_str(), (unsigned long long)x.frame,
				    (unsigned long long)log.cutFrame.load());
		const Fired *a = Find(f, "test/a 2"), *b = Find(f, "test/b x"), *c = Find(f, "test/c 3");
		Check(a && b && c, "triggers: three command actions fire («@self» = the input, input values by number)");
		Check(!Find(f, "test/off"), "triggers: a disabled action does not fire");
		if (a && b && c) {
			Check(a < b && b < c, "triggers: the commands run in list order");
			const long long da = (long long)(a->frame - log.cutFrame), db = (long long)(b->frame - a->frame),
				       dc = (long long)(c->frame - a->frame);
			std::printf("  ticks: first +%lld after the CUT, second +%lld, third +%lld (30 fps: 6, 15)\n", da, db, dc);
			Check(da >= 0 && da <= 1, "triggers: no delay = the CUT's own tick");
			Check(db >= 4 && db <= 8, "triggers: 200 ms later = 6 ticks later");
			Check(dc >= 13 && dc <= 17, "triggers: 500 ms later = 15 ticks later");
		}
		const Fired *e = Find(f, "test/end"), *oe = Find(f, "test/offend");
		Check(e && oe && a && e->frame == a->frame, "triggers: a CUT is finished on its frame (on air / off air «finished» fire with it)");

		/* FADE: «off air» fires at its start, «off air finished» at its end (input 2 is on air now) */
		sw.SetTriggers(1, {{::myobs::TriggerEvent::OffAirEnd, {Cmd("test/fadeend", {}, 0.0)}},
				   {::myobs::TriggerEvent::OffAir, {Cmd("test/fadestart", {}, 0.0)}}});
		log.fadeStart = log.fadeEnd = 0;
		sw.SetPreview(0);
		sw.Fade(600);
		Wait([&log]() { return log.fadeEnd > log.fadeStart && log.fadeStart; }, 3000);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		f = log.Take();
		const Fired *fs = Find(f, "test/fadestart"), *fe = Find(f, "test/fadeend");
		Check(fs && fe, "triggers: off air (start) and off air finished (end) of a FADE fire");
		if (fs && fe)
			std::printf("  FADE 600 ms: start trigger at %llu, end trigger at %llu\n", (unsigned long long)fs->frame,
				    (unsigned long long)fe->frame);
		Check(fs && fe && fe->frame >= fs->frame + 14, "triggers: «off air finished» fires when the fade is over (~18 ticks later)");

		/* Preview in / out of input 3 */
		sw.SetPreview(2);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		sw.SetPreview(1);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		f = log.Take();
		Check(Find(f, "test/preview") && Find(f, "test/unpreview"), "triggers: came into / left Preview fire");

		/* chained delays (vMix): 0 + 0.2 + 0.3 -> the third 0.5 s after the first */
		::myobs::Trigger chain{::myobs::TriggerEvent::OnAir, {Cmd("ch/a", {}, 0.0), Cmd("ch/b", {}, 0.2), Cmd("ch/c", {}, 0.3)}};
		chain.chain = true;
		sw.TestFire(1, chain);
		std::this_thread::sleep_for(std::chrono::milliseconds(900));
		f = log.Take();
		const Fired *ca = Find(f, "ch/a"), *cc = Find(f, "ch/c");
		Check(ca && cc && cc->frame - ca->frame >= 13 && cc->frame - ca->frame <= 17,
		      "triggers: «one after another»: delays add up (0.2 + 0.3 = 15 ticks); «Test» fires a section");
		sw.SetCommandHandler(nullptr);
		sw.SetEventCallback(nullptr);
	}
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* a command action with its parameters survives the project file; an older «Запись» becomes a command */
void TestCommandProject()
{
	obs_source_t *in[2] = {MakeInput(1), MakeInput(2)};
	const std::vector<obs_source_t *> inputs = {in[0], in[1]};
	using A = ::myobs::TriggerAction;
	::myobs::Trigger t{::myobs::TriggerEvent::OnAirEnd, {}};
	t.chain = true;
	A v = Cmd("volume", {"2", "-6", "2"}, 0.25, in[1]);
	v.enabled = false;
	t.actions.push_back(v);
	t.actions.push_back(Cmd("screen/input", {"1", ::myobs::kSelfInput}, 1.5));
	A ov;
	ov.kind = A::Kind::OverlaysOff;
	ov.overlayMask = 0x5;
	t.actions.push_back(ov);
	A rec;
	rec.kind = A::Kind::Record;
	rec.recordOp = A::RecordOp::InputStart;
	rec.target = in[0];
	t.actions.push_back(rec);
	const std::string json = ::myobs::TriggersToJson({t}, inputs);
	::myobs::ProjectData p;
	p.Set("triggers/global", json);
	const std::filesystem::path file = std::filesystem::temp_directory_path() / "myobs-trigger-test.myobs";
	std::string err;
	Check(p.Save(file, &err), "trigger project: saved (" + err + ")");
	::myobs::ProjectData q;
	Check(q.Load(file, &err), "trigger project: loaded (" + err + ")");
	const std::vector<::myobs::Trigger> back = ::myobs::TriggersFromJson(q.Get("triggers/global"), inputs);
	{
		std::error_code ec;
		std::filesystem::remove(file, ec);
	}
	bool ok = back.size() == 1 && back[0].event == ::myobs::TriggerEvent::OnAirEnd && back[0].chain && back[0].actions.size() == 4;
	if (ok) {
		const A &a = back[0].actions[0];
		ok = a.kind == A::Kind::Command && a.command == "volume" && !a.enabled && std::fabs(a.delaySec - 0.25) < 1e-9 &&
		     a.values == std::vector<std::string>{"2", "-6", "2"} && a.valueInputs.size() == 3 && a.valueInputs[0] == in[1] &&
		     !a.valueInputs[1];
		auto indexOf = [&inputs](obs_source_t *s) {
			for (size_t i = 0; i < inputs.size(); i++)
				if (inputs[i] == s)
					return (int)i;
			return -1;
		};
		/* the inputs swapped places in the project: the command follows its input */
		const std::string line = ::myobs::ActionCommandLine(a, [&](obs_source_t *s) { return 1 - indexOf(s); }, 0);
		std::printf("  command after the round trip: %s; inputs swapped: %s\n", ::myobs::ActionCommandLine(a, indexOf, 0).c_str(), line.c_str());
		ok = ok && ::myobs::ActionCommandLine(a, indexOf, 0) == "volume 2 -6 2" && line == "volume 1 -6 2";
		const A &s = back[0].actions[1];
		ok = ok && s.command == "screen/input" && ::myobs::ActionCommandLine(s, indexOf, 1) == "screen/input 1 2" &&
		     std::fabs(s.delaySec - 1.5) < 1e-9;
		ok = ok && back[0].actions[2].kind == A::Kind::OverlaysOff && back[0].actions[2].overlayMask == 0x5;
		const A &r = back[0].actions[3];
		ok = ok && r.kind == A::Kind::Command && ::myobs::ActionCommandLine(r, indexOf, 1) == "record/input 1 on";
	}
	Check(ok, "trigger project: a command action with its parameters (input, dB, s), delay, «enabled», chain, «overlays off» "
		  "round-trip through the project file; «Запись» of older projects becomes record/input");
	/* an input of a command is gone: the action is dropped, the rest stays */
	const std::vector<::myobs::Trigger> gone = ::myobs::TriggersFromJson(json, {in[0]});
	Check(gone.size() == 1 && gone[0].actions.size() == 3, "trigger project: an action whose input is gone is dropped");
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* «Убрать оверлеи»: overlays 1 and 3 on; input X on air with «all» -> both go out (with their
 * transitions); with «only 1» -> 3 stays; command overlay/off */
void TestOverlaysOff()
{
	using A = ::myobs::TriggerAction;
	obs_source_t *in[4] = {MakeInput(1), MakeInput(2), MakeInput(3), MakeInput(4)};
	{
		::myobs::Switcher sw;
		for (int i = 0; i < 4; i++)
			sw.AddInput(in[i], "Ov " + std::to_string(i + 1));
		std::mutex m;
		std::map<int, uint64_t> outAt, goneAt;
		sw.SetEventCallback([&](const ::myobs::Switcher::Event &e) {
			std::lock_guard<std::mutex> lock(m);
			if (e.kind == ::myobs::Switcher::Event::Kind::OverlayOut)
				outAt[e.channel] = e.frame;
			if (e.kind == ::myobs::Switcher::Event::Kind::OverlayGone)
				goneAt[e.channel] = e.frame;
		});
		sw.SetOverlayTransition(0, ::myobs::OverlayTransition::Fade, 400);
		sw.SetOverlayTransition(2, ::myobs::OverlayTransition::Fade, 400);
		auto showBoth = [&]() {
			sw.OverlayShow(0, 1);
			sw.OverlayShow(2, 2);
			Wait([&]() { return sw.OverlayOnAir(0) && sw.OverlayOnAir(2); }, 2000);
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
			std::lock_guard<std::mutex> lock(m);
			outAt.clear();
			goneAt.clear();
		};
		A off;
		off.kind = A::Kind::OverlaysOff;
		off.overlayMask = 0xF;
		sw.SetTriggers(3, {{::myobs::TriggerEvent::OnAir, {off}}});
		showBoth();
		sw.SetPreview(3);
		sw.Cut();
		Wait([&]() { return !sw.OverlayDrawn(0) && !sw.OverlayDrawn(2); }, 3000);
		{
			std::lock_guard<std::mutex> lock(m);
			Check(!sw.OverlayOnAir(0) && !sw.OverlayOnAir(2), "overlays off: «all» takes overlays 1 and 3 off when the input goes on air");
			const bool faded = outAt.count(0) && goneAt.count(0) && goneAt[0] >= outAt[0] + 8 && outAt.count(2) && goneAt.count(2) &&
					   goneAt[2] >= outAt[2] + 8;
			std::printf("  channel 1 out at %llu, gone at %llu\n", (unsigned long long)outAt[0], (unsigned long long)goneAt[0]);
			Check(faded, "overlays off: each goes with its own out transition (FADE 400 ms = 12 ticks)");
		}
		sw.SetPreview(0);
		sw.Cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		off.overlayMask = 0x1;
		sw.SetTriggers(3, {{::myobs::TriggerEvent::OnAir, {off}}});
		showBoth();
		sw.SetPreview(3);
		sw.Cut();
		Wait([&]() { return !sw.OverlayDrawn(0); }, 3000);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		Check(!sw.OverlayOnAir(0) && sw.OverlayOnAir(2), "overlays off: «only 1» takes overlay 1 off, overlay 3 stays");
		::myobs::RegisterMediaCommands(&sw);
		Check(::myobs::Commands().RunLine("overlay/off 3"), "overlays off: command overlay/off 3");
		Wait([&]() { return !sw.OverlayOnAir(2); }, 2000);
		Check(!sw.OverlayOnAir(2), "overlays off: overlay/off 3 takes channel 3 off");
		for (const char *n : {"media/play", "media/pause", "media/stop", "media/restart", "media/toggle", "overlay/off"})
			::myobs::Commands().Unregister(n);
		sw.SetEventCallback(nullptr);
	}
	for (obs_source_t *s : in)
		obs_source_release(s);
}

/* an audio file is fired by a trigger together with a picture going on air: its sound reaches Master,
 * its picture is not on air (Automix would silence it otherwise); media/stop gives it back */
void TestOffAirAudio()
{
	const std::string wav = (std::filesystem::temp_directory_path() / "myobs-offair-test.wav").string();
	Check(::myobs::clip::WriteWav(wav.c_str(), 8.0, 0.3, 0.0), "off air: test audio file written");
	obs_data_t *st = ::myobs::clip::AudioFileSettings(wav.c_str());
	obs_source_t *music = obs_source_create_private(::myobs::clip::kAudioFileSourceId, "Music", st);
	obs_data_release(st);
	Check(music != nullptr, "off air: «audio file» input (media source) created");
	if (!music)
		return;
	obs_source_t *cam = MakeInput(1), *pic = MakeInput(2);
	obs_add_raw_audio_callback(0, nullptr, OnAudio, nullptr);
	{
		::myobs::Switcher sw;
		sw.AddInput(cam, "Camera");
		sw.AddInput(pic, "Placeholder");
		sw.AddInput(music, "Music");
		::myobs::RegisterMediaCommands(&sw);
		sw.SetCommandHandler([](const std::string &line, uint64_t) { ::myobs::Commands().RunLine(line); });
		sw.SetTriggers(1, {{::myobs::TriggerEvent::OnAir, {Cmd("media/play", {"3"}, 0.0, music)}}});
		Check(sw.AudioAutomix(2), "off air: the audio file has Automix on (off air it would be silent)");
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		const double before = LevelNow();
		std::printf("  Master before: %.3f\n", before);
		Check(before >= -0.01 && before < 0.02, "off air: the audio file is silent before");
		sw.SetPreview(1);
		sw.Cut();
		Wait([&sw]() { return sw.PlayingOffAir(2); }, 2000);
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		const double during = LevelNow();
		std::printf("  Master while the placeholder is on air and the music plays off air: %.3f (state %d)\n", during,
			    (int)obs_source_media_get_state(music));
		Check(sw.Program() == 1 && sw.PlayingOffAir(2), "off air: the trigger started the audio file, the placeholder is on air");
		Check(during > 0.27 && during < 0.33, "off air: its sound reaches Master while its picture is not on air");
		/* the multiview opened (it draws every input, in its window and on screens): the audio file goes on, it
		 * never starts again from the beginning */
		auto multiviewKeepsPlaying = [&](const char *what) {
			const int64_t t0 = obs_source_media_get_time(music);
			{
				::myobs::Multiview mv(&sw);
				uint32_t stride = 0;
				for (int k = 0; k < 8; k++) {
					ReadSource(mv.Source(), kW, kH, stride);
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
				}
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			const int64_t t1 = obs_source_media_get_time(music);
			std::printf("  audio file %s with the multiview open: %lld ms -> %lld ms (state %d)\n", what, (long long)t0,
				    (long long)t1, (int)obs_source_media_get_state(music));
			return t1 >= t0 + 700 && obs_source_media_get_state(music) == OBS_MEDIA_STATE_PLAYING;
		};
		Check(multiviewKeepsPlaying("played off air") && sw.PlayingOffAir(2),
		      "off air: the multiview opened does not start the audio file again (it plays on)");
		::myobs::Commands().RunLine("media/stop 3");
		std::this_thread::sleep_for(std::chrono::milliseconds(1200));
		const double after = LevelNow();
		std::printf("  Master after media/stop: %.3f\n", after);
		Check(!sw.PlayingOffAir(2) && after < 0.02, "off air: media/stop ends it, Automix silences it again");
		/* on air (it starts from the beginning when it goes on air), then the multiview: it plays on */
		sw.SetPreview(2);
		sw.Cut();
		Wait([&sw]() { return sw.Program() == 2 && !sw.Transitioning(); }, 2000);
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		Check(multiviewKeepsPlaying("on air"), "on air: the multiview opened does not start the audio file again (it plays on)");
		sw.SetPreview(0);
		sw.Cut();
		Wait([&sw]() { return sw.Program() == 0 && !sw.Transitioning(); }, 2000);
		sw.SetCommandHandler(nullptr);
		for (const char *n : {"media/play", "media/pause", "media/stop", "media/restart", "media/toggle", "overlay/off"})
			::myobs::Commands().Unregister(n);
	}
	obs_remove_raw_audio_callback(0, OnAudio, nullptr);
	obs_source_release(music);
	obs_source_release(cam);
	obs_source_release(pic);
	std::error_code ec; /* the media source may still hold the file (deferred destroy): no throw */
	std::filesystem::remove(wav, ec);
}

/* show control: a trigger with osc/send fires when the input goes on air */
void TestOscTrigger()
{
	std::mutex mu;
	std::vector<std::string> got;
	::myobs::OscServer listener;
	uint16_t port = 0;
	for (uint16_t p = 18200; p < 18250 && !port; p++)
		if (listener.Start(p, [&](const ::myobs::OscMessage &m, const std::string &) {
			    std::lock_guard<std::mutex> lock(mu);
			    got.push_back(::myobs::OscToText(m));
		    }))
			port = p;
	Check(port != 0, "osc trigger: a local UDP socket listens");
	if (!port)
		return;
	obs_source_t *in[2] = {MakeInput(1), MakeInput(2)};
	{
		::myobs::Switcher sw;
		sw.AddInput(in[0], "Camera");
		sw.AddInput(in[1], "PTS");
		::myobs::RegisterOscCommands();
		sw.SetCommandHandler([](const std::string &line, uint64_t) { ::myobs::Commands().RunLine(line); });
		sw.SetTriggers(1, {{::myobs::TriggerEvent::OnAir,
				    {Cmd("osc/send", {"127.0.0.1:" + std::to_string(port), "/composition/columns/3/connect", "1"}, 0.0)}}});
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		Check(got.empty(), "osc trigger: nothing sent before");
		sw.SetPreview(1);
		sw.Cut();
		Wait([&]() {
			std::lock_guard<std::mutex> lock(mu);
			return !got.empty();
		}, 2000);
		std::lock_guard<std::mutex> lock(mu);
		Check(got.size() == 1 && got[0] == "/composition/columns/3/connect 1",
		      "osc trigger: «goes on air» sends /composition/columns/3/connect 1 (" + (got.empty() ? std::string("nothing") : got[0]) + ")");
		sw.SetCommandHandler(nullptr);
		::myobs::Commands().Unregister("osc/send");
	}
	listener.Stop();
	for (obs_source_t *s : in)
		obs_source_release(s);
}

inline void Run()
{
	TestOscTrigger();
	TestCommandOrder();
	TestCommandProject();
	TestOverlaysOff();
	TestOffAirAudio();
}

} // namespace trig
