/* MIDI control without a device (core/midi.hpp): included by control-test.cpp inside its anonymous
 * namespace (uses Check). The device layer is an interface, so the tests feed messages and ports
 * directly: parser (running status, clock, SysEx, 14-bit pitch bend), relative encoders, soft takeover,
 * buttons (trigger / toggle / momentary, CC edges), feedback (tally, motor faders, echo), hot plug. */

/* (its headers are included at the top of control-test.cpp: audiobus.hpp, midi.hpp, map, optional, set) */

namespace midit {

using namespace myobs::midi;

std::vector<Message> Parse(const std::vector<uint8_t> &bytes)
{
	Parser p;
	std::vector<Message> out;
	p.Feed(bytes.data(), bytes.size(), out);
	return out;
}

/* the value given to a command line's parameter i (text) */
std::string Arg(const std::string &line, size_t i)
{
	std::string name;
	myobs::CommandArgs a;
	myobs::CommandBus::Parse(line, name, a);
	return i < a.size() ? a[i].text : "";
}
double ArgD(const std::string &line, size_t i)
{
	return std::atof(Arg(line, i).c_str());
}

struct Fake {
	std::vector<std::string> ran;
	std::map<std::string, double> state; /* "name args" (without the value) -> value */
	std::vector<std::pair<std::string, std::vector<uint8_t>>> sent;
	Engine e;
	Fake()
	{
		Engine::Host h;
		h.run = [this](const std::string &line) {
			ran.push_back(line);
			return true;
		};
		h.state = [this](const std::string &name, const myobs::CommandArgs &a, int vp) -> std::optional<double> {
			std::string key = name;
			for (size_t i = 0; i < a.size() && (vp < 0 || (int)i < vp); i++)
				key += " " + a[i].text;
			auto it = state.find(key);
			return it == state.end() ? std::nullopt : std::optional<double>(it->second);
		};
		h.send = [this](const std::string &d, const std::vector<uint8_t> &b) { sent.push_back({d, b}); };
		e.SetHost(h);
	}
	Message Cc(int n, int v, int ch = 0) { return {Type::CC, ch, n, v}; }
	Message Note(int n, int v, int ch = 0) { return {v ? Type::NoteOn : Type::NoteOff, ch, n, v}; }
};

void TestParser()
{
	/* running status: one status byte, three CC messages; clock bytes in between are ignored */
	auto m = Parse({0xB0, 7, 100, 0xF8, 8, 50, 0xFE, 9, 0, 0xF8});
	Check(m.size() == 3 && m[0].type == Type::CC && m[0].number == 7 && m[0].value == 100 && m[1].number == 8 && m[1].value == 50 &&
		      m[2].number == 9 && m[2].value == 0,
	      "midi parser: running status, clock (F8) and active sensing (FE) ignored, even inside a message");
	/* clock inside a message: F8 between the data bytes */
	m = Parse({0x91, 60, 0xF8, 127});
	Check(m.size() == 1 && m[0].type == Type::NoteOn && m[0].channel == 1 && m[0].number == 60 && m[0].value == 127,
	      "midi parser: a real-time byte between data bytes does not break the message");
	/* SysEx and system common skipped */
	m = Parse({0xF0, 0x47, 0x7F, 0x29, 0x60, 0xF7, 0xF2, 0x10, 0x20, 0x90, 64, 0});
	Check(m.size() == 1 && m[0].type == Type::NoteOn && m[0].value == 0, "midi parser: SysEx and song position skipped; note on velocity 0");
	/* pitch bend 14 bit: LSB first */
	m = Parse({0xE2, 0x00, 0x40, 0xE2, 0x7F, 0x7F, 0xE2, 0x00, 0x00, 0xE2, 0x01, 0x00});
	Check(m.size() == 4 && m[0].value == 8192 && m[1].value == 16383 && m[2].value == 0 && m[3].value == 1 && m[0].channel == 2,
	      "midi parser: pitch bend 14 bit (8192 centre, 0..16383, the lowest bit kept)");
	m = Parse({0xC3, 5, 0x83, 60, 64});
	Check(m.size() == 2 && m[0].type == Type::Program && m[0].number == 5 && m[1].type == Type::NoteOff,
	      "midi parser: program change (one data byte), note off");
	/* encode -> parse round trip */
	bool same = true;
	for (const Message &x : {Message{Type::CC, 15, 127, 1}, Message{Type::NoteOn, 9, 36, 100}, Message{Type::PitchBend, 0, 0, 12345},
				 Message{Type::Program, 4, 7, 127}}) {
		const std::vector<uint8_t> b = Encode(x);
		auto y = Parse(b);
		same = same && y.size() == 1 && y[0].type == x.type && y[0].channel == x.channel && y[0].value == x.value &&
		       (x.type == Type::PitchBend || y[0].number == x.number);
	}
	Check(same, "midi: Encode -> Parser round trip (CC, note, pitch bend, program)");
}

void TestRelative()
{
	Check(RelativeDelta(Mode::RelTwos, 1) == 1 && RelativeDelta(Mode::RelTwos, 127) == -1 && RelativeDelta(Mode::RelTwos, 65) == -63 &&
		      RelativeDelta(Mode::RelTwos, 3) == 3,
	      "midi relative: two's complement (1 up, 127 down, 65 = -63)");
	Check(RelativeDelta(Mode::RelOffset, 64) == 0 && RelativeDelta(Mode::RelOffset, 65) == 1 && RelativeDelta(Mode::RelOffset, 60) == -4,
	      "midi relative: binary offset (64 = still)");
	Check(RelativeDelta(Mode::RelSign, 1) == 1 && RelativeDelta(Mode::RelSign, 65) == -1 && RelativeDelta(Mode::RelSign, 70) == -6,
	      "midi relative: sign-magnitude (bit 6 = down)");

	/* an encoder moves the fader from where the program has it */
	Fake f;
	Binding b = Suggest("volume 2 0", 1, Type::CC);
	b.mode = Mode::RelTwos;
	b.number = 16;
	f.e.SetBindings({b});
	f.state["volume 2"] = 0.0; /* 0 dB = 3/4 of the travel */
	f.e.Handle("X", f.Cc(16, 5), 0);
	const double up = f.ran.empty() ? -99 : ArgD(f.ran.back(), 1);
	f.state["volume 2"] = up; /* the program's fader is there now */
	f.e.Handle("X", f.Cc(16, 123), 10); /* 5 down */
	const double down = f.ran.size() < 2 ? 99 : ArgD(f.ran.back(), 1);
	std::printf("   encoder: 0 dB +5 steps -> %.2f dB, then -5 -> %.2f dB\n", up, down);
	Check(f.ran.size() == 2 && up > 0.3 && up < 3.0 && std::fabs(down) < 0.3, "midi relative: the encoder steps the fader up and back from its value");
	/* jog: steps themselves */
	Fake j;
	Binding jog = Suggest("clip/step preview 1", 1, Type::CC);
	jog.number = 20;
	j.e.SetBindings({jog});
	j.e.Handle("X", j.Cc(20, 127), 0);
	j.e.Handle("X", j.Cc(20, 2), 0);
	Check(j.ran.size() == 2 && j.ran[0] == "clip/step preview -1" && j.ran[1] == "clip/step preview 2", "midi relative: clip jog sends frames (-1, +2)");
}

void TestButtons()
{
	Fake f;
	std::vector<Binding> l;
	l.push_back(Suggest("cut", -1, Type::NoteOn));
	l.back().number = 60;
	l.push_back(Suggest("audio 2", -1, Type::NoteOn)); /* toggle */
	l.back().number = 61;
	Binding mom = Suggest("solo 3", -1, Type::NoteOn);
	mom.mode = Mode::Momentary;
	mom.number = 62;
	l.push_back(mom);
	Binding cc = Suggest("program 4", -1, Type::CC);
	cc.number = 70;
	l.push_back(cc);
	Binding pc = Suggest("preview 5", -1, Type::Program);
	pc.number = 9;
	l.push_back(pc);
	f.e.SetBindings(l);
	Check(l[1].mode == Mode::Toggle, "midi: a command with on / off is a toggle button by default");

	f.e.Handle("X", f.Note(60, 100), 0);
	f.e.Handle("X", f.Note(60, 0), 0);
	Check(f.ran == std::vector<std::string>({"cut"}), "midi note: note on runs CUT once, note off nothing");
	f.ran.clear();
	f.state["audio 2"] = 1.0; /* sound is on */
	f.e.Handle("X", f.Note(61, 127), 0);
	f.e.Handle("X", f.Note(61, 0), 0);
	f.state["audio 2"] = 0.0;
	f.e.Handle("X", f.Note(61, 127), 0);
	Check(f.ran == std::vector<std::string>({"audio 2 off", "audio 2 on"}), "midi toggle: from the program's state (on -> off -> on)");
	f.ran.clear();
	f.e.Handle("X", f.Note(62, 127), 0);
	f.e.Handle("X", f.Note(62, 0), 0);
	Check(f.ran == std::vector<std::string>({"solo 3 on", "solo 3 off"}), "midi momentary: on while held, off on release");
	f.ran.clear();
	f.e.Handle("X", f.Cc(70, 127), 0);
	f.e.Handle("X", f.Cc(70, 127), 0); /* the same value again: no new press */
	f.e.Handle("X", f.Cc(70, 0), 0);
	f.e.Handle("X", f.Cc(70, 127), 0);
	Check(f.ran == std::vector<std::string>({"program 4", "program 4"}), "midi CC button: only the press edges run it");
	f.ran.clear();
	f.e.Handle("X", Message{Type::Program, 0, 9, 127}, 0);
	f.e.Handle("X", Message{Type::Program, 0, 8, 127}, 0);
	Check(f.ran == std::vector<std::string>({"preview 5"}), "midi program change: its number runs its function");
	/* device and channel filters */
	f.ran.clear();
	Binding only = Suggest("fade", -1, Type::NoteOn);
	only.device = "APC";
	only.channel = 3;
	only.number = 1;
	f.e.SetBindings({only});
	f.e.Handle("X", f.Note(1, 127, 3), 0);
	f.e.Handle("APC", f.Note(1, 127, 2), 0);
	f.e.Handle("APC", f.Note(1, 127, 3), 0);
	Check(f.ran == std::vector<std::string>({"fade"}), "midi: a binding of one device and channel ignores the others");
	f.e.learning = true;
	f.e.Handle("APC", f.Note(1, 0, 3), 0);
	f.e.Handle("APC", f.Note(1, 127, 3), 0);
	Check(f.ran.size() == 1, "midi: while learning nothing runs");
}

void TestFaders()
{
	/* absolute CC -> input fader along the console travel; pitch bend 14 bit -> T-bar */
	Fake f;
	Binding vol = Suggest("volume 3 0", 1, Type::CC);
	vol.mode = Mode::Absolute;
	vol.number = 7;
	Binding tb = Suggest("tbar 0", 0, Type::PitchBend);
	tb.mode = Mode::Absolute;
	f.e.SetBindings({vol, tb});
	Check(vol.taper && tb.Continuous(), "midi: a volume fader goes along the console taper");
	f.e.Handle("X", f.Cc(7, 127), 0);
	f.e.Handle("X", f.Cc(7, 0), 0);
	f.e.Handle("X", f.Cc(7, 95), 0);
	const double top = ArgD(f.ran[0], 1), mid = ArgD(f.ran[2], 1);
	std::printf("   CC 127 -> %s, CC 0 -> %s, CC 95 -> %s\n", f.ran[0].c_str(), f.ran[1].c_str(), f.ran[2].c_str());
	Check(f.ran.size() == 3 && Arg(f.ran[0], 0) == "3" && std::fabs(top - 10.0) < 0.01 && ArgD(f.ran[1], 1) <= -89.9 &&
		      std::fabs(mid - myobs::FaderDbFromPos(95 / 127.0)) < 0.01 && std::fabs(mid) < 0.5,
	      "midi CC: 127 = +10 dB, 0 = -inf, 95 = about 0 dB (3/4 of the travel)");
	f.ran.clear();
	f.e.Handle("X", Message{Type::PitchBend, 0, 0, 16383}, 0);
	f.e.Handle("X", Message{Type::PitchBend, 0, 0, 8192}, 0);
	f.e.Handle("X", Message{Type::PitchBend, 0, 0, 1}, 0);
	std::printf("   pitch bend 16383 -> %s, 8192 -> %s, 1 -> %s\n", f.ran[0].c_str(), f.ran[1].c_str(), f.ran[2].c_str());
	Check(f.ran.size() == 3 && ArgD(f.ran[0], 0) == 100.0 && std::fabs(ArgD(f.ran[1], 0) - 50.0) < 0.01 && ArgD(f.ran[2], 0) > 0.0 &&
		      ArgD(f.ran[2], 0) < 0.01,
	      "midi pitch bend: 14 bit resolution (16383 = 100 %, 8192 = 50 %, 1 = 0.006 %)");

	/* soft takeover: the program's fader is at -6 dB; the controller's fader comes from below */
	Fake t;
	Binding so = Suggest("volume 1 0", 1, Type::CC);
	so.number = 1;
	t.e.SetBindings({so});
	t.state["volume 1"] = -6.0;
	const double at = myobs::FaderPosFromDb(-6.0) * 127.0; /* ~82 */
	t.e.Handle("X", t.Cc(1, 10), 0);
	t.e.Handle("X", t.Cc(1, 40), 0);
	Check(t.ran.empty() && !t.e.PickedUp(0), "midi soft takeover: far from the program's value the fader does nothing (no jump)");
	t.e.Handle("X", t.Cc(1, (int)at + 6), 0); /* passes the value */
	Check(t.ran.size() == 1 && t.e.PickedUp(0), "midi soft takeover: picks the fader up when it passes the value");
	t.state["volume 1"] = ArgD(t.ran.back(), 1);
	t.e.Handle("X", t.Cc(1, (int)at + 8), 0);
	Check(t.ran.size() == 2, "midi soft takeover: then follows the fader");
	t.state["volume 1"] = -40.0; /* a trigger / the mouse moved the fader */
	t.e.Handle("X", t.Cc(1, (int)at + 9), 0);
	Check(t.ran.size() == 2 && !t.e.PickedUp(0), "midi soft takeover: after the program moved the fader it must be picked up again");
	t.e.Handle("X", t.Cc(1, (int)(myobs::FaderPosFromDb(-40.0) * 127.0)), 0);
	Check(t.ran.size() == 3, "midi soft takeover: picked up again near the new value");
}

void TestFeedback()
{
	Fake f;
	Binding pg = Suggest("program 1", -1, Type::NoteOn);
	pg.device = "APC";
	pg.number = 0;
	pg.onValue = 5;
	pg.previewValue = 21;
	pg.feedbackChannel = 6;
	Binding vol = Suggest("volume 1 0", 1, Type::CC);
	vol.device = "APC";
	vol.number = 48;
	vol.mode = Mode::Absolute; /* a motor fader */
	Binding ring = vol;
	ring.number = 1;
	ring.feedbackNumber = 9;
	ring.feedbackLo = 1;
	ring.feedbackHi = 13;
	f.e.SetBindings({pg, vol, ring});
	f.state["program 1"] = 2.0; /* in Preview */
	f.state["volume 1"] = 0.0;
	f.e.UpdateFeedback(1000);
	auto has = [&](std::vector<uint8_t> want) {
		for (auto &[d, b] : f.sent)
			if (b == want && d == "APC")
				return true;
		return false;
	};
	Check(has({0x96, 0, 21}), "midi feedback: tally Preview = its colour on the feedback channel (APC mini mk2: ch 7, green)");
	Check(has({0xB0, 48, 95}), "midi feedback: the motor fader goes to 0 dB (95)");
	Check(has({0xB0, 9, 10}), "midi feedback: an LED ring of 13 LEDs gets 1..13 on its own CC");
	const size_t n = f.sent.size();
	f.e.UpdateFeedback(1033);
	Check(f.sent.size() == n, "midi feedback: nothing is sent again while nothing changed");
	f.state["program 1"] = 1.0;
	f.state["volume 1"] = -90.0; /* a trigger pulled it down */
	f.e.UpdateFeedback(1066);
	Check(has({0x96, 0, 5}) && has({0xB0, 48, 0}), "midi feedback: on air = red; the fader follows a move made by the program");
	/* a fader moved by hand: its own value is not echoed while it moves */
	f.sent.clear();
	f.e.Handle("APC", f.Cc(48, 100), 2000);
	Check(!f.ran.empty(), "midi: the motor fader moved by hand sets the fader");
	f.state["volume 1"] = (f.ran.empty() ? 0.0 : ArgD(f.ran.back(), 1)) - 0.4; /* rounding in the program */
	f.e.UpdateFeedback(2010);
	bool echoed = false;
	for (auto &[d, b] : f.sent)
		echoed = echoed || (b.size() == 3 && b[0] == 0xB0 && b[1] == 48);
	Check(!echoed, "midi feedback: no echo to a fader that is being moved");
	f.e.ResetFeedback();
	f.e.UpdateFeedback(3000);
	Check(has({0x96, 0, 5}), "midi feedback: sent again after a device came back");
}

/* a device layer in memory: ports that come and go */
struct FakePorts : DeviceLayer {
	std::vector<std::string> ins, outs;
	std::set<std::string> busy, openIn, openOut;
	int opens = 0, closes = 0;
	std::vector<std::pair<std::string, std::vector<uint8_t>>> sent;
	std::vector<std::string> Inputs() override { return ins; }
	std::vector<std::string> Outputs() override { return outs; }
	bool OpenInput(const std::string &n) override
	{
		if (busy.count(n))
			return false;
		openIn.insert(n);
		opens++;
		return true;
	}
	void CloseInput(const std::string &n) override
	{
		openIn.erase(n);
		closes++;
	}
	bool OpenOutput(const std::string &n) override
	{
		openOut.insert(n);
		return true;
	}
	void CloseOutput(const std::string &n) override { openOut.erase(n); }
	bool Send(const std::string &o, const std::vector<uint8_t> &b) override
	{
		sent.push_back({o, b});
		return true;
	}
	void Message(const std::string &dev, std::vector<uint8_t> b)
	{
		if (sink_)
			sink_(dev, b.data(), b.size());
	}
};

void TestHotPlug()
{
	Check(PairedOutput("MIDIIN2 (APC mini mk2)", {"Microsoft GS Wavetable Synth", "APC mini mk2", "MIDIOUT2 (APC mini mk2)"}) ==
		      "MIDIOUT2 (APC mini mk2)",
	      "midi: MIDIIN2 (…) is paired with MIDIOUT2 (…)");
	Check(PairedOutput("X-TOUCH MINI", {"Microsoft GS Wavetable Synth", "X-TOUCH MINI"}) == "X-TOUCH MINI" &&
		      PairedOutput("nanoKONTROL2", {"Microsoft GS Wavetable Synth"}).empty(),
	      "midi: an input is paired with its output of the same name, none if there is none");
	FakePorts ports;
	std::vector<std::string> got;
	ports.SetSink([&](const std::string &d, const uint8_t *b, size_t n) { got.push_back(d + ":" + std::to_string(n) + ":" + std::to_string(b[0])); });
	DeviceManager m(&ports);
	ports.ins = {"nanoKONTROL2", "X-TOUCH MINI"};
	ports.outs = {"nanoKONTROL2", "X-TOUCH MINI"};
	Check(m.Poll() && ports.openIn.size() == 2 && ports.openOut.size() == 2 && m.Appeared().size() == 2,
	      "midi hot plug: two devices at once, both opened with their outputs");
	Check(!m.Poll(), "midi hot plug: nothing changed, nothing done");
	ports.Message("X-TOUCH MINI", {0xB0, 1, 2});
	Check(got.size() == 1 && got[0] == "X-TOUCH MINI:3:176", "midi: a device's message reaches the sink with its name");
	m.Send("nanoKONTROL2", {0xB0, 0, 127});
	m.Send("", {0x90, 1, 1});
	Check(ports.sent.size() == 3 && ports.sent[0].first == "nanoKONTROL2", "midi: feedback goes to the device's own output (or to all)");
	ports.ins = {"X-TOUCH MINI"}; /* pulled out */
	ports.outs = {"X-TOUCH MINI"};
	Check(m.Poll() && ports.openIn.size() == 1 && !ports.openIn.count("nanoKONTROL2") && !ports.openOut.count("nanoKONTROL2") &&
		      m.Devices().size() == 1,
	      "midi hot plug: a device pulled out is closed");
	ports.ins = {"X-TOUCH MINI", "nanoKONTROL2"}; /* back */
	ports.outs = {"X-TOUCH MINI", "nanoKONTROL2"};
	Check(m.Poll() && ports.openIn.count("nanoKONTROL2") && m.Appeared() == std::vector<std::string>({"nanoKONTROL2"}),
	      "midi hot plug: plugged in again, it is opened again (its feedback is sent again)");
	ports.ins.push_back("APC mini mk2");
	ports.busy.insert("APC mini mk2");
	m.Poll();
	bool busyShown = false;
	for (const auto &d : m.Devices())
		busyShown = busyShown || (d.name == "APC mini mk2" && !d.open && d.enabled);
	Check(busyShown, "midi: a device another program holds is listed as not open");
	ports.busy.clear();
	m.Poll();
	Check(ports.openIn.count("APC mini mk2") == 1, "midi: a busy device is opened when it is free");
	m.Poll({"X-TOUCH MINI"});
	Check(!ports.openIn.count("X-TOUCH MINI"), "midi: a device turned off by the operator is closed");
	m.CloseAll();
	Check(ports.openIn.empty() && ports.openOut.empty(), "midi: everything closed at the end");
}

void TestLines()
{
	Check(LineWithState("audio 3", true) == "audio 3 on" && LineWithState("automix 2 toggle", false) == "automix 2 off" &&
		      LineWithState("solo 4", true) == "solo 4 on" && LineWithState("cut", true) == "cut",
	      "midi: on / off put into the command's state parameter");
	Binding b = Suggest("volume \"Камера 1\" 0", 1, Type::CC);
	Check(LineWithValue(b, -6.5) == "volume \"Камера 1\" -6.5", "midi: the value replaces the parameter; names with spaces stay quoted");
	Binding g = Suggest("gain 2 0", 1, Type::CC);
	Check(!g.taper && g.min == -40.0 && g.max == 40.0 && std::fabs(ToValue(g, 0.5)) < 1e-9, "midi: gain -40..+40 dB, the middle = 0 dB");
	Binding bg = Suggest("bus/gain M 0", 1, Type::CC);
	Check(!bg.taper && bg.min == -40.0 && bg.max == 40.0, "midi: bus gain -40..+40 dB");
	Binding bal = Suggest("balance 2 0", 1, Type::CC);
	Check(std::fabs(ToValue(bal, 0.0) + 100.0) < 1e-9 && std::fabs(ToNorm(bal, 0.0) - 0.5) < 1e-9, "midi: balance -100..100 from the command's range");
	Binding hp = Suggest("headphones/volume 0", 0, Type::CC);
	Check(hp.taper && LineWithValue(hp, -3).rfind("headphones/volume -3", 0) == 0, "midi: headphones volume on the fader taper");
	Binding tb = Suggest("tbar", 0, Type::PitchBend);
	Check(LineWithValue(tb, 25) == "tbar 25", "midi: T-bar 0..100");
}

void Run()
{
	TestParser();
	TestRelative();
	TestButtons();
	TestFaders();
	TestFeedback();
	TestHotPlug();
	TestLines();
}

} // namespace midit
