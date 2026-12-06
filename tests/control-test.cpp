/* MyOBS control tests (no engine): project file save -> load round trip, the command bus,
 * the OSC parser and a real UDP OSC server driving the command bus.
 * Exit code 0 = all passed. */

#include "audiobus.hpp"
#include "commands.hpp"
#include "editkeys.hpp"
#include "midi.hpp"
#include "osc.hpp"
#include "projectdata.hpp"
#include "screenmap.hpp"
#include "switcher.hpp"
#include "titledoc.hpp"
#include "titles.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failed = 0;

void Check(bool ok, const std::string &what)
{
	std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what.c_str());
	std::fflush(stdout);
	if (!ok)
		g_failed++;
}

void TestProject()
{
	myobs::ProjectData p;
	p.Set("video/width", "1080");
	p.Set("video/height", "1920");
	p.Set("video/fpsNum", "50");
	p.Set("inputs/currentTab", myobs::JsonQuote("Камеры \"студия\"\\1\n"));
	const std::string list = "[\n    {\n        \"name\": \"Камера 1\",\n        \"volume\": 0.5,\n"
				 "        \"settings\": {\"file\": \"C:\\\\Видео\\\\клип.mp4\", \"loop\": true},\n"
				 "        \"devices\": []\n    },\n    {\"name\": \"😀 emoji\", \"x\": null}\n]";
	p.Set("inputs/list", list);
	p.Set("mixer/strips", "{}");
	p.Set("stream/targets", "[]");
	p.Set("loose", "-1.5e3");

	const std::filesystem::path dir = std::filesystem::temp_directory_path() / "myobs-control-test";
	std::filesystem::create_directories(dir);
	const std::filesystem::path file = dir / std::filesystem::path(u8"Проект тест.myobs");
	std::string err;
	const bool saved = p.Save(file, &err);
	Check(saved, "project: saved to a file with a Cyrillic name " + err);
	std::filesystem::path tmp = file; /* (path::string() throws on Windows for Cyrillic) */
	tmp += ".tmp";
	Check(!std::filesystem::exists(tmp), "project: no temporary file left");

	myobs::ProjectData q;
	const bool loaded = q.Load(file, &err);
	Check(loaded, "project: loaded back " + err);
	Check(q.values.size() == p.values.size(), "project: same number of keys after the round trip");
	bool same = true;
	auto squash = [](const std::string &s) {
		std::string o;
		for (char c : s)
			if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
				o += c;
		return o;
	};
	for (const auto &[k, v] : p.values)
		if (squash(q.Get(k, "<missing>")) != squash(v)) {
			same = false;
			std::printf("   differs: %s: %s | %s\n", k.c_str(), v.c_str(), q.Get(k, "<missing>").c_str());
		}
	Check(same, "project: every value equal after save -> load");
	std::string tab;
	Check(myobs::JsonUnquote(q.Get("inputs/currentTab"), tab) && tab == "Камеры \"студия\"\\1\n",
	      "project: text with quotes, backslash, newline and Cyrillic survives");

	const bool again = q.Save(file, &err);
	Check(again, "project: saved again over the existing file (autosave) " + err);
	/* save again: identical file (stable order, no growth of indentation) */
	const std::string a = p.ToJson(), b = q.ToJson();
	Check(a == b, "project: saving a loaded project gives the same file");

	myobs::ProjectData bad;
	const bool broken = bad.FromJson("{\"video\": {\"width\": }}", &err);
	Check(!broken, "project: broken JSON refused: " + err);
	Check(!bad.FromJson("{\"video\": {\"width\": 5}}", &err), "project: JSON without the MyOBS mark refused");
	Check(!bad.FromJson("[1,2]", &err), "project: not an object refused");
	Check(bad.FromJson("\xEF\xBB\xBF{\"myobs\":1,\"a\":{\"b\":\"\\u0416\\ud83d\\ude00\"}}", &err) &&
		      myobs::JsonUnquote(bad.Get("a/b"), tab) && tab == "Ж😀",
	      "project: BOM, \\u escapes and surrogate pairs read");
	p.RemoveGroup("inputs");
	Check(!p.Has("inputs/list") && !p.Has("inputs/currentTab") && p.Has("video/width"), "project: a group removed");
	std::filesystem::remove_all(dir);
}

void TestCommands()
{
	std::string name;
	myobs::CommandArgs args;
	Check(myobs::CommandBus::Parse("volume \"Камера 1\" -6.5 2", name, args) && name == "volume" && args.size() == 3 &&
		      !args[0].isNumber && args[0].text == "Камера 1" && args[1].isNumber && args[1].number == -6.5 &&
		      myobs::ArgInt(args, 2, 0) == 2,
	      "commands: text form parsed (quoted name, numbers)");
	Check(myobs::CommandBus::Parse("/myobs/record/toggle", name, args) && name == "record/toggle" && args.empty(),
	      "commands: OSC address form parsed");
	Check(myobs::CommandBus::FromAddress("/other/cut").empty(), "commands: foreign OSC address ignored");

	myobs::CommandBus bus;
	int cuts = 0;
	double fade = -1;
	bus.Register("cut", [&](const myobs::CommandArgs &) {
		cuts++;
		return true;
	});
	bus.Register("fade", [&](const myobs::CommandArgs &a) {
		fade = myobs::ArgNumber(a, 0, 500);
		return true;
	});
	Check(bus.RunLine("cut") && cuts == 1, "commands: cut runs its handler");
	Check(bus.RunLine("fade 1500") && fade == 1500, "commands: fade 1500 gets its argument");
	Check(!bus.RunLine("nothing 1"), "commands: unknown command refused");
	bool catalogOk = true;
	for (const myobs::CommandDef &d : myobs::CommandCatalog()) {
		std::string n;
		myobs::CommandArgs a;
		if (!myobs::CommandBus::Parse(d.example, n, a) || n != d.name) {
			catalogOk = false;
			std::printf("   bad example: %s\n", d.example.c_str());
		}
	}
	Check(catalogOk, "commands: every catalogue example parses to its command");
	/* metadata: known category, a display name, required parameters before optional ones, the
	 * example has at least the required parameters; FormatCommandLine is the inverse of Parse */
	bool metaOk = true;
	for (const myobs::CommandDef &d : myobs::CommandCatalog()) {
		bool known = false;
		for (const myobs::CommandCategory &c : myobs::CommandCategories())
			known = known || c.id == d.category;
		size_t required = 0;
		bool optionalSeen = false, order = true;
		for (const myobs::CommandParam &p : d.params) {
			if (p.optional)
				optionalSeen = true;
			else if (optionalSeen)
				order = false;
			else
				required++;
			if (p.type == myobs::CommandParamType::Choice && p.choices.empty())
				order = false;
		}
		std::string n;
		myobs::CommandArgs a;
		myobs::CommandBus::Parse(d.example, n, a);
		if (!known || d.display.empty() || !order || a.size() < required || myobs::FindCommandDef(d.name) != &d) {
			metaOk = false;
			std::printf("   bad metadata: %s\n", d.name.c_str());
		}
	}
	Check(metaOk, "commands: every command has a category, a display name and typed parameters");
	{ /* the Preview clip editing keys (core/editkeys.hpp): every default runs a catalogued command, keys unique */
		bool ok = true;
		std::set<std::string> keys;
		for (const myobs::editkeys::Key &k : myobs::editkeys::Defaults()) {
			std::string n;
			myobs::CommandArgs a;
			if (!myobs::CommandBus::Parse(k.command, n, a) || !myobs::FindCommandDef(n) || !keys.insert(k.key).second) {
				ok = false;
				std::printf("   bad edit key: %s -> %s\n", k.key, k.command);
			}
			/* never a key of the switcher's defaults (Ctrl+Space CUT, Return FADE, M MERGE, Escape, digits) */
			for (const char *taken : {"Ctrl+Space", "Return", "M", "Esc", "Ctrl+R"})
				if (std::strcmp(k.key, taken) == 0)
					ok = false;
		}
		using myobs::editkeys::NextJog;
		Check(ok, "edit keys: every default key runs a catalogued command, no key twice, none of the switcher's keys");
		Check(NextJog(0, 1) == 1 && NextJog(1, 1) == 2 && NextJog(4, 1) == 8 && NextJog(8, 1) == 8 && NextJog(2, -1) == -1 &&
			      NextJog(-1, -1) == -2 && NextJog(-8, -1) == -8 && NextJog(-2, 1) == 1 && NextJog(5, 0) == 0,
		      "edit keys: J / L speeds 1×, 2×, 4×, 8× and back to 1× on the other key");
	}
	{ /* «take»: the action's own transition > the input's own > the default (Switcher::ResolveTake) */
		using S = myobs::Switcher;
		using K = S::TakeKind;
		auto eq = [](S::TakeSpec t, K k, uint32_t ms) { return t.kind == k && t.ms == ms; };
		const S::TakeSpec none{}, fade800{K::Fade, 800}, merge0{K::Merge, 0}, cut{K::Cut, 0}, st2{K::Stinger2, 0}, fade0{K::Fade, 0};
		Check(eq(S::ResolveTake(none, none, cut), K::Cut, 0), "take: nothing set — the default (CUT)");
		Check(eq(S::ResolveTake(none, none, none), K::Cut, 0), "take: no default at all — CUT");
		Check(eq(S::ResolveTake(none, st2, fade800), K::Stinger2, 0), "take: the input's own transition before the default");
		Check(eq(S::ResolveTake(cut, st2, fade800), K::Cut, 0), "take: the action's own transition before the input's");
		Check(eq(S::ResolveTake(fade800, merge0, cut), K::Fade, 800), "take: the action's FADE 800 ms");
		Check(eq(S::ResolveTake(none, merge0, fade800), K::Merge, 800), "take: an input's MERGE without duration takes the default's duration");
		Check(eq(S::ResolveTake(fade0, none, cut), K::Fade, 500), "take: FADE without any duration — 500 ms");
		Check(eq(S::ResolveTake(none, merge0, cut), K::Merge, 1000), "take: MERGE without any duration — 1000 ms");
		Check(S::TakeKindFromName("stinger1") == K::Stinger1 && S::TakeKindFromName("default") == K::Default &&
			      S::TakeKindFromName(S::TakeKindName(K::Merge)) == K::Merge,
		      "take: transition names both ways");
		const myobs::CommandDef *p = myobs::FindCommandDef("program");
		Check(p && p->params.size() == 3 && p->params[1].type == myobs::CommandParamType::Choice && p->params[1].optional &&
			      p->params[2].type == myobs::CommandParamType::Ms,
		      "take: «program» has the optional parameters transition and duration (hot keys, MIDI)");
	}
	int sound = 0;
	for (const char *n : {"audio", "automix", "route", "bus/device", "solo", "volume", "bus", "bus/mute", "bus/solo", "headphones/source", "gain", "effect"})
		if (const myobs::CommandDef *d = myobs::FindCommandDef(n))
			sound += d->category == "sound";
	Check(sound == 12, "commands: the sound commands are in the category «Звук»");
	{
		const std::string line = myobs::FormatCommandLine("volume", {"Камера \"1\"", "-6", "2"});
		std::string n;
		myobs::CommandArgs a;
		Check(myobs::CommandBus::Parse(line, n, a) && n == "volume" && a.size() == 3 && a[0].text == "Камера \"1\"" &&
			      a[1].isNumber && a[1].number == -6,
		      "commands: FormatCommandLine quotes names and parses back (" + line + ")");
		Check(myobs::FormatCommandLine("fade", {"", ""}) == "fade" && myobs::FormatCommandLine("route", {"2", "A", "on"}) == "route 2 A on",
		      "commands: FormatCommandLine leaves out empty trailing values");
	}
}

void TestOscParser()
{
	myobs::OscMessage m{"/myobs/volume", {myobs::CommandArg("Микрофон"), myobs::CommandArg(-6.5), myobs::CommandArg(3)}};
	const std::vector<uint8_t> data = myobs::EncodeOsc(m);
	Check(data.size() % 4 == 0, "osc: encoded message is 4-byte aligned");
	std::vector<myobs::OscMessage> out;
	Check(myobs::ParseOsc(data.data(), data.size(), out) && out.size() == 1 && out[0].address == m.address &&
		      out[0].args.size() == 3 && out[0].args[0].text == "Микрофон" &&
		      std::fabs(out[0].args[1].number + 6.5) < 1e-6 && out[0].args[2].number == 3,
	      "osc: message round trip (s f i)");

	/* a bundle with two messages, one with T and d arguments */
	std::vector<uint8_t> b = {'#', 'b', 'u', 'n', 'd', 'l', 'e', 0, 0, 0, 0, 0, 0, 0, 0, 1};
	auto add = [&b](const std::vector<uint8_t> &msg) {
		const uint32_t n = (uint32_t)msg.size();
		b.push_back((uint8_t)(n >> 24));
		b.push_back((uint8_t)(n >> 16));
		b.push_back((uint8_t)(n >> 8));
		b.push_back((uint8_t)n);
		b.insert(b.end(), msg.begin(), msg.end());
	};
	add(myobs::EncodeOsc({"/myobs/cut", {}}));
	std::vector<uint8_t> td = {'/', 'x', 0, 0, ',', 'T', 'd', 0};
	const double d = 2.25;
	uint64_t bits;
	std::memcpy(&bits, &d, 8);
	for (int i = 7; i >= 0; i--)
		td.push_back((uint8_t)(bits >> (i * 8)));
	add(td);
	out.clear();
	Check(myobs::ParseOsc(b.data(), b.size(), out) && out.size() == 2 && out[0].address == "/myobs/cut" &&
		      out[1].args.size() == 2 && out[1].args[0].number == 1 && out[1].args[1].number == 2.25,
	      "osc: bundle with two messages (T, d) read");

	out.clear();
	std::vector<uint8_t> broken = data;
	broken.resize(broken.size() - 3);
	Check(!myobs::ParseOsc(broken.data(), broken.size(), out), "osc: cut-off packet refused");
	const uint8_t junk[] = {'h', 'e', 'l', 'l', 'o', 0, 0, 0};
	Check(!myobs::ParseOsc(junk, sizeof(junk), out), "osc: packet without '/' refused");
}

/* «Send OSC» in plain words: the value types round trip through the command line, the device presets have the
 * documented ports and addresses, a line of the form (device by IP:port, command, value) arrives typed */
void TestOscForm()
{
	using T = myobs::OscValueType;
	struct Case {
		T type;
		std::string value, word;
	} cases[] = {{T::None, "", ""}, {T::Int, "5", "i:5"}, {T::Float, "0.5", "f:0.5"}, {T::Text, "two words", "s:two words"},
		     {T::OnOff, "on", "true"}, {T::OnOff, "off", "false"}, {T::Words, "1 0.5", "1 0.5"}};
	bool round = true;
	for (const Case &c : cases) {
		const std::string w = myobs::OscValueWord(c.type, c.value);
		std::string back;
		const T t = myobs::ParseOscValue(w, back);
		const std::string want = c.type == T::OnOff ? w : c.value;
		if (w != c.word || t != c.type || back != want) {
			round = false;
			std::printf("   value %d «%s»: word «%s», back %d «%s»\n", (int)c.type, c.value.c_str(), w.c_str(), (int)t, back.c_str());
		}
	}
	std::string v;
	round = round && myobs::ParseOscValue("1", v) == T::Int && myobs::ParseOscValue("0.25", v) == T::Float &&
		myobs::ParseOscValue("hello", v) == T::Text && myobs::ParseOscValue("T", v) == T::OnOff;
	Check(round, "osc form: value types (none, number, fraction, text, on/off, several) round trip through the command line");
	const myobs::OscDevicePreset *res = myobs::FindOscDevicePreset("resolume"), *qlab = myobs::FindOscDevicePreset("qlab"),
				     *comp = myobs::FindOscDevicePreset("companion");
	Check(res && res->port == 7000 && std::string(res->examples[0].address) == "/composition/layers/1/clips/1/connect" &&
		      std::string(res->examples[1].address) == "/composition/layers/1/video/opacity" && res->examples[1].type == T::Float,
	      "osc form: Resolume Arena preset - port 7000, clip connect 1, layer opacity 0.5");
	Check(qlab && qlab->port == 53000 && std::string(qlab->examples[0].address) == "/go" && qlab->examples[0].type == T::None,
	      "osc form: QLab preset - port 53000, /go without a value");
	Check(comp && comp->port == 12321 && std::string(comp->examples[0].address).rfind("/location/", 0) == 0,
	      "osc form: Companion preset - port 12321, /location/<page>/<row>/<column>/press");
	bool addresses = true;
	for (const myobs::OscDevicePreset &p : myobs::OscDevicePresets())
		for (const myobs::OscExample &e : p.examples)
			addresses = addresses && e.address[0] == '/' && std::string(e.address).find(' ') == std::string::npos;
	Check(addresses, "osc form: every example command is an OSC address");
	/* the line the form builds */
	const std::string line = myobs::FormatCommandLine("osc/send", {"127.0.0.1:7000", "/composition/layers/1/video/opacity",
								       myobs::OscValueWord(T::Float, "0.5")});
	std::string name;
	myobs::CommandArgs args;
	myobs::CommandBus::Parse(line, name, args);
	Check(name == "osc/send" && args.size() == 3 && args[0].text == "127.0.0.1:7000" && args[2].text == "f:0.5",
	      "osc form: the line «" + line + "» parses back to device, command and value");
}

/* OSC out (show control): «osc/send» to a target, typed arguments, read back by a local UDP socket */
void TestOscSend()
{
	std::mutex mu;
	std::vector<myobs::OscMessage> got;
	myobs::OscServer listener;
	uint16_t port = 0;
	for (uint16_t p = 18100; p < 18150 && !port; p++)
		if (listener.Start(p, [&](const myobs::OscMessage &m, const std::string &) {
			    std::lock_guard<std::mutex> lock(mu);
			    got.push_back(m);
		    }))
			port = p;
	Check(port != 0, "osc send: a local UDP socket listens");
	if (!port)
		return;
	myobs::SetOscTargets({{"Resolume", "127.0.0.1", port}});
	myobs::RegisterOscCommands();
	const bool ok1 = myobs::Commands().RunLine("osc/send Resolume /composition/columns/3/connect 1");
	const bool ok2 = myobs::Commands().RunLine("osc/send 127.0.0.1:" + std::to_string(port) + " /cue/go \"i:7 f:2 0.25 true false hello\" \"s:two words\"");
	const bool bad = !myobs::Commands().RunLine("osc/send Nobody /x 1") && !myobs::Commands().RunLine("osc/send Resolume noslash 1");
	for (int i = 0; i < 100; i++) {
		{
			std::lock_guard<std::mutex> lock(mu);
			if (got.size() >= 2)
				break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	listener.Stop();
	std::lock_guard<std::mutex> lock(mu);
	Check(ok1 && ok2 && bad, "osc send: the command sends to a target by name and by host:port; unknown target / bad address refused");
	bool first = got.size() >= 1 && got[0].address == "/composition/columns/3/connect" && got[0].args.size() == 1 && got[0].types == "i" &&
		     got[0].args[0].number == 1.0;
	bool second = got.size() >= 2 && got[1].address == "/cue/go" && got[1].types == "iffTFss" && got[1].args.size() == 7 &&
		      got[1].args[0].number == 7.0 && got[1].args[1].number == 2.0 && std::fabs(got[1].args[2].number - 0.25) < 1e-6 &&
		      got[1].args[5].text == "hello" && got[1].args[6].text == "two words";
	if (got.size() >= 2)
		std::printf("   received: %s | %s (types %s)\n", myobs::OscToText(got[0]).c_str(), myobs::OscToText(got[1]).c_str(), got[1].types.c_str());
	Check(first, "osc send: address and an int argument arrive");
	Check(second, "osc send: typed arguments arrive (int, float, float, true, false, string, string with spaces)");
	bool logged = false;
	for (const std::string &l : myobs::OscLogRecent())
		logged = logged || l.find("/cue/go") != std::string::npos;
	Check(logged, "osc send: the monitor lists the messages");
	myobs::Commands().Unregister("osc/send");
}

void TestOscServer()
{
	myobs::CommandBus bus;
	std::mutex mu;
	std::vector<std::string> ran;
	auto note = [&](const std::string &s) {
		std::lock_guard<std::mutex> lock(mu);
		ran.push_back(s);
	};
	bus.Register("cut", [&](const myobs::CommandArgs &) {
		note("cut");
		return true;
	});
	bus.Register("fade", [&](const myobs::CommandArgs &a) {
		note("fade " + std::to_string(myobs::ArgInt(a, 0, -1)));
		return true;
	});
	bus.Register("program", [&](const myobs::CommandArgs &a) {
		note("program " + std::to_string(myobs::ArgInt(a, 0, -1)));
		return true;
	});
	bus.Register("volume", [&](const myobs::CommandArgs &a) {
		char buf[128];
		std::snprintf(buf, sizeof(buf), "volume %s %.1f", myobs::ArgText(a, 0).c_str(), myobs::ArgNumber(a, 1, 99));
		note(buf);
		return true;
	});
	bus.Register("record/toggle", [&](const myobs::CommandArgs &) {
		note("record/toggle");
		return true;
	});

	myobs::OscServer server;
	uint16_t port = 0;
	for (uint16_t p = 18000; p < 18050 && !port; p++)
		if (server.Start(p, [&bus](const myobs::OscMessage &m, const std::string &) {
			    bus.Run(myobs::CommandBus::FromAddress(m.address), m.args);
		    }))
			port = p;
	Check(port != 0, "osc server: listens on a UDP port (" + std::to_string(port) + ")");
	if (!port)
		return;

	/* a second server on the same port must refuse with a clear reason */
	myobs::OscServer second;
	const bool refused = !second.Start(port, nullptr);
	Check(refused && !second.Error().empty(), "osc server: busy port reported (" + second.Error() + ")");

	const std::vector<myobs::OscMessage> sent = {
		{"/myobs/cut", {}},
		{"/myobs/fade", {myobs::CommandArg(1500)}},
		{"/myobs/program", {myobs::CommandArg(3)}},
		{"/myobs/volume", {myobs::CommandArg("Камера 1"), myobs::CommandArg(-6.0)}},
		{"/myobs/record/toggle", {}},
	};
	for (const myobs::OscMessage &m : sent) {
		Check(myobs::OscServer::Send("127.0.0.1", port, m), "osc server: sent " + m.address);
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	const std::vector<std::string> want = {"cut", "fade 1500", "program 3", "volume Камера 1 -6.0", "record/toggle"};
	for (int i = 0; i < 100; i++) {
		{
			std::lock_guard<std::mutex> lock(mu);
			if (ran.size() >= want.size())
				break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	{
		std::lock_guard<std::mutex> lock(mu);
		Check(ran == want, "osc server: every UDP message ran its command, in order, with its arguments");
		for (const std::string &s : ran)
			std::printf("   ran: %s\n", s.c_str());
	}
	Check(server.Received() == want.size(), "osc server: message count");
	server.Stop();
	Check(!server.Running(), "osc server: stops");
	Check(second.Start(port, nullptr), "osc server: the port is free again after Stop");
}

#include "midi-unit.hpp" /* MIDI control: parser, mapping, soft takeover, feedback, hot plug */
#include "screenmap-unit.hpp" /* which monitor shows which screen bus (numbers as in Windows) */
#include "titledoc-unit.hpp" /* Title Designer: document, curves, presets, player frames, data rows, templates */

} // namespace

int main()
{
	TestProject();
	TestCommands();
	TestOscParser();
	TestOscServer();
	TestOscSend();
	TestOscForm();
	midit::Run();
	TestScreenMap();
	tdunit::Run();
	std::printf(g_failed ? "control tests: %d FAILED\n" : "control tests: all passed\n", g_failed);
	return g_failed ? 1 : 0;
}
