#include "commands.hpp"
#include "messages.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace myobs {

CommandArg::CommandArg(double v) : isNumber(true), number(v)
{
	char buf[64];
	if (std::fabs(v - std::round(v)) < 1e-9 && std::fabs(v) < 1e15)
		std::snprintf(buf, sizeof(buf), "%.0f", v);
	else
		std::snprintf(buf, sizeof(buf), "%g", v);
	text = buf;
}

double ArgNumber(const CommandArgs &a, size_t i, double def)
{
	if (i >= a.size())
		return def;
	if (a[i].isNumber)
		return a[i].number;
	const char *s = a[i].text.c_str();
	char *end = nullptr;
	const double v = std::strtod(s, &end);
	return end != s && *end == 0 ? v : def;
}

int ArgInt(const CommandArgs &a, size_t i, int def)
{
	const double v = ArgNumber(a, i, std::nan(""));
	return std::isnan(v) ? def : (int)std::lround(v);
}

std::string ArgText(const CommandArgs &a, size_t i, const std::string &def)
{
	return i < a.size() ? a[i].text : def;
}

const std::vector<CommandDef> &CommandCatalog()
{
	static const std::vector<CommandDef> list = {
		{"cut", "", QT_TRANSLATE_NOOP("Commands", "CUT: Preview to air"), "cut"},
		{"fade", QT_TRANSLATE_NOOP("Commands", "[ms]"), QT_TRANSLATE_NOOP("Commands", "FADE: Preview to air with a transition (no number — the duration from the window)"), "fade 1500"},
		{"merge", "[ms]", "MERGE: Preview to air with the Merge transition (no number: the length set next to the button)",
		 "merge 1000"},
		{"stinger", "<1|2> [input]", "Stinger 1 / 2: Preview (or the input) to air under the stinger video", "stinger 1"},
		{"preview", QT_TRANSLATE_NOOP("Commands", "<input>"), QT_TRANSLATE_NOOP("Commands", "Input to Preview (a number from 1 or a name)"), "preview 3"},
		{"program", QT_TRANSLATE_NOOP("Commands", "<input>"), QT_TRANSLATE_NOOP("Commands", "Input straight to air (CUT)"), "program 3"},
		{"program/fade", QT_TRANSLATE_NOOP("Commands", "<input> [ms]"), QT_TRANSLATE_NOOP("Commands", "Input to air with a FADE transition"), "program/fade 3 1000"},
		{"program/merge", "<input> [ms]", "Input to air with the Merge transition", "program/merge 3 1000"},
		{"record/start", "", QT_TRANSLATE_NOOP("Commands", "Recording: start"), "record/start"},
		{"record/stop", "", QT_TRANSLATE_NOOP("Commands", "Recording: stop"), "record/stop"},
		{"record/toggle", "", QT_TRANSLATE_NOOP("Commands", "Recording: start / stop"), "record/toggle"},
		{"stream/start", QT_TRANSLATE_NOOP("Commands", "[platform]"), QT_TRANSLATE_NOOP("Commands", "Stream: start (all platforms or one)"), "stream/start"},
		{"stream/stop", QT_TRANSLATE_NOOP("Commands", "[platform]"), QT_TRANSLATE_NOOP("Commands", "Stream: stop (all platforms or one)"), "stream/stop"},
		{"stream/toggle", "", QT_TRANSLATE_NOOP("Commands", "Stream: start / stop"), "stream/toggle"},
		{"overlay", QT_TRANSLATE_NOOP("Commands", "<channel 1–4> show|hide|toggle [input] | input <input> | transition cut|fade|slide [ms]"),
		 QT_TRANSLATE_NOOP("Commands", "Overlay: show / take off / which input / transition"), "overlay 1 toggle 5"},
		{"record/input", QT_TRANSLATE_NOOP("Commands", "<input> [1|0]"), QT_TRANSLATE_NOOP("Commands", "Separate recording of an input (● REC on the tile): start / stop"), "record/input 2"},
		{"screen", QT_TRANSLATE_NOOP("Commands", "<screen> off|program|clean|preview|<input>"), QT_TRANSLATE_NOOP("Commands", "What a screen shows (screen number from 1)"),
		 "screen 2 program"},
		{"screens/off", "", QT_TRANSLATE_NOOP("Commands", "Turn off all screens"), "screens/off"},
		{"volume", QT_TRANSLATE_NOOP("Commands", "<input> <dB> [over s]"), QT_TRANSLATE_NOOP("Commands", "Input volume in dB (fader), smoothly over N seconds"), QT_TRANSLATE_NOOP("Commands", "volume \"Microphone\" -6 2")},
		{"mute", QT_TRANSLATE_NOOP("Commands", "<input> [1|0]"), QT_TRANSLATE_NOOP("Commands", "Mute / unmute an input (no number — toggle)"), "mute 2 1"},
		{"bus", QT_TRANSLATE_NOOP("Commands", "<M|A|B…|number 0–5> <dB> [over s]"), QT_TRANSLATE_NOOP("Commands", "Bus volume (M or 0 — Master stream), smoothly over N seconds"),
		 "bus A -10"},
		{"bus/mute", QT_TRANSLATE_NOOP("Commands", "<M|A|B…|number 0–5> [1|0]"), QT_TRANSLATE_NOOP("Commands", "Mute / unmute a bus (no number — toggle)"), "bus/mute B 1"},
		{"pfl", QT_TRANSLATE_NOOP("Commands", "<input> [1|0]"), QT_TRANSLATE_NOOP("Commands", "Input PFL: pre-fade listen on the monitoring device (no number — toggle)"),
		 QT_TRANSLATE_NOOP("Commands", "pfl \"Microphone 1\" 1")},
		{"pfl/off", "", QT_TRANSLATE_NOOP("Commands", "Turn PFL off on all inputs"), "pfl/off"},
		{"route", QT_TRANSLATE_NOOP("Commands", "<input> <M|A|B…> [1|0]"), QT_TRANSLATE_NOOP("Commands", "Send the input sound to a bus / take it off the bus (buttons M A B on the tile)"),
		 "route 2 A 1"},
		{"afv", QT_TRANSLATE_NOOP("Commands", "<input> [1|0]"), QT_TRANSLATE_NOOP("Commands", "Input AFV: sound only while the input is on air (no number — toggle)"), "afv 3 0"},
		{"mixer", "[1|0]", QT_TRANSLATE_NOOP("Commands", "Show / hide the mixer panel"), "mixer 1"},
		{"multiview", "[1|0]", QT_TRANSLATE_NOOP("Commands", "Show / hide the multiview window"), "multiview 1"},
		{"trigger", QT_TRANSLATE_NOOP("Commands", "<input> onair|offair|ended"), QT_TRANSLATE_NOOP("Commands", "Run the input triggers: as on going on air / off air / at the end of the video"),
		 "trigger 4 onair"},
		{"browser/refresh", "<input>", "Browser input: load its page again (without the cache)", "browser/refresh 5"},
		{"tab", QT_TRANSLATE_NOOP("Commands", "<tab>"), QT_TRANSLATE_NOOP("Commands", "Open an inputs tab (name or number, 0 — «All»)"), QT_TRANSLATE_NOOP("Commands", "tab Cameras")},
	};
	return list;
}

void CommandBus::Register(const std::string &name, Handler handler)
{
	std::lock_guard<std::mutex> lock(mutex_);
	handlers_[name] = std::move(handler);
}

void CommandBus::Unregister(const std::string &name)
{
	std::lock_guard<std::mutex> lock(mutex_);
	handlers_.erase(name);
}

void CommandBus::Clear()
{
	std::lock_guard<std::mutex> lock(mutex_);
	handlers_.clear();
	listener_ = nullptr;
}

bool CommandBus::Has(const std::string &name) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return handlers_.count(name) != 0;
}

void CommandBus::SetListener(Listener listener)
{
	std::lock_guard<std::mutex> lock(mutex_);
	listener_ = std::move(listener);
}

bool CommandBus::Run(const std::string &name, const CommandArgs &args)
{
	Handler h;
	Listener l;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		auto it = handlers_.find(name);
		if (it != handlers_.end())
			h = it->second;
		l = listener_;
	}
	const bool ok = h ? h(args) : false;
	if (l)
		l(name, args, ok);
	return ok;
}

bool CommandBus::RunLine(const std::string &line)
{
	std::string name;
	CommandArgs args;
	if (!Parse(line, name, args))
		return false;
	return Run(name, args);
}

std::string CommandBus::FromAddress(const std::string &address)
{
	static const std::string prefix = "/myobs/";
	if (address.compare(0, prefix.size(), prefix) != 0 || address.size() == prefix.size())
		return "";
	std::string name = address.substr(prefix.size());
	while (!name.empty() && name.back() == '/')
		name.pop_back();
	return name;
}

bool CommandBus::Parse(const std::string &line, std::string &name, CommandArgs &args)
{
	name.clear();
	args.clear();
	std::vector<std::pair<std::string, bool>> words; // (text, quoted)
	size_t p = 0;
	while (p < line.size()) {
		while (p < line.size() && (line[p] == ' ' || line[p] == '\t' || line[p] == '\r' || line[p] == '\n'))
			p++;
		if (p >= line.size())
			break;
		std::string w;
		if (line[p] == '"') {
			p++;
			while (p < line.size() && line[p] != '"') {
				if (line[p] == '\\' && p + 1 < line.size())
					p++;
				w += line[p++];
			}
			p++;
			words.push_back({w, true});
		} else {
			while (p < line.size() && line[p] != ' ' && line[p] != '\t' && line[p] != '\r' && line[p] != '\n')
				w += line[p++];
			words.push_back({w, false});
		}
	}
	if (words.empty())
		return false;
	name = words[0].first;
	if (name.size() > 1 && name[0] == '/') {
		name = FromAddress(name);
		if (name.empty())
			return false;
	}
	for (size_t i = 1; i < words.size(); i++) {
		const std::string &w = words[i].first;
		if (!words[i].second) {
			const char *s = w.c_str();
			char *end = nullptr;
			const double v = std::strtod(s, &end);
			if (end != s && *end == 0) {
				CommandArg a(v);
				a.text = w;
				args.push_back(a);
				continue;
			}
		}
		args.emplace_back(w);
	}
	return !name.empty();
}

CommandBus &Commands()
{
	static CommandBus bus;
	return bus;
}

} // namespace myobs
