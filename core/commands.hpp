// MyOBS command bus: every operator action is a named command with arguments.
//
// Buttons, hot keys, triggers and remote control (OSC, see osc.hpp) all run the same commands,
// so a show can be driven from any of them the same way. The program registers a handler for
// each command it can do (app code, on the UI thread); Run() calls it.
//
// Names are paths: "cut", "fade", "record/toggle". OSC address = "/myobs/" + name.
// Text form (tests, logs, the settings list): name and arguments separated by spaces,
// "quoted text" for names with spaces:  fade 1500   volume "Камера 1" -6 2
// Inputs are given by number (1 = first input) or by name.
#pragma once

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace myobs {

struct CommandArg {
	bool isNumber = false;
	double number = 0.0;
	std::string text; // the number as text for numbers

	CommandArg() = default;
	CommandArg(double v);
	CommandArg(int v) : CommandArg((double)v) {}
	CommandArg(const char *s) : text(s) {}
	CommandArg(std::string s) : text(std::move(s)) {}
};
using CommandArgs = std::vector<CommandArg>;

// argument i as a number / an integer / text, with a default when it is missing or not a number
double ArgNumber(const CommandArgs &a, size_t i, double def);
int ArgInt(const CommandArgs &a, size_t i, int def);
std::string ArgText(const CommandArgs &a, size_t i, const std::string &def = "");

// ---- command metadata (hot key dialog, trigger editors, the «Управление» list) ----
//
// Every command has a category (vMix-like groups of the hot key dialog), a short display name and
// its positional parameters with types, so a UI can offer the right editor for each (input list,
// bus list, number of ms, dB, on/off/toggle...) and build the command line with FormatCommandLine.
// All texts are English; the program shows them translated (context "Commands", i18n::TrCore).
enum class CommandParamType {
	Input,   // input: number from 1 or name
	Bus,     // bus: M (Мастер), A..G; "none" where the command allows it
	Ms,      // duration in milliseconds
	Seconds, // duration in seconds (ramps «за N с»)
	Db,      // level in dB (-inf allowed as "-inf")
	Channel, // overlay channel 1..4
	Screen,  // screen output number from 1
	Device,  // bus destination: an audio device (name or id), "stream" or "calls"
	OnOff,   // on | off | toggle (missing = toggle)
	Choice,  // one of CommandParam::choices
	Number,  // any number (min..max)
	Text,    // free text (platform id, tab name...)
};

struct CommandParam {
	std::string name;                 // "input", "bus", "ms" (English, translatable)
	CommandParamType type = CommandParamType::Text;
	bool optional = false;            // may be left out (then the command's default applies)
	std::vector<std::string> choices; // Choice: the words allowed (first = default)
	double min = 0.0, max = 0.0;      // Number / Ms / Seconds / Db: range (min == max: no limit)
	double def = 0.0;                 // suggested value for numbers
};

struct CommandCategory {
	std::string id;    // "transitions", "inputs", "sound", "overlays", "screens", "clips", "output",
	                   // "calls", "triggers", "multiview", "general"
	std::string title; // "Transitions" (English, translatable; ru «Переходы»)
};

struct CommandDef {
	std::string name;  // "fade"
	std::string args;  // "[ms]"
	std::string title; // what it does (English; the program shows it translated, context "Commands")
	std::string example; // "fade 1500"
	std::string category = "general";  // CommandCategory::id
	std::string display;                // short name for lists: "FADE" (English, translatable)
	std::vector<CommandParam> params;   // positional, in the order of the command line
};

// Every command the program knows (the settings list shows them all), with metadata.
const std::vector<CommandDef> &CommandCatalog();
// The categories in the order a UI lists them.
const std::vector<CommandCategory> &CommandCategories();
// nullptr if the name is not in the catalogue
const CommandDef *FindCommandDef(const std::string &name);
// "volume \"Камера 1\" -6 2": name and the values in parameter order; empty trailing values are left
// out, values with spaces or quotes are quoted (the inverse of CommandBus::Parse).
std::string FormatCommandLine(const std::string &name, const std::vector<std::string> &values);

class CommandBus {
public:
	// Returns false when the command cannot be done (bad arguments, nothing to act on).
	using Handler = std::function<bool(const CommandArgs &)>;
	// (name, args, ok) after every Run, on the thread that ran it
	using Listener = std::function<void(const std::string &, const CommandArgs &, bool)>;

	void Register(const std::string &name, Handler handler); // replaces an earlier one
	void Unregister(const std::string &name);
	void Clear();
	bool Has(const std::string &name) const;

	// false: unknown command, no handler, or the handler refused
	bool Run(const std::string &name, const CommandArgs &args = {});
	// "fade 1500", "/myobs/fade 1500", "volume \"Камера 1\" -6"
	bool RunLine(const std::string &line);

	void SetListener(Listener listener);
	// more listeners (MIDI Learn: «the next thing the operator does»); returns an id for RemoveObserver
	int AddObserver(Listener listener);
	void RemoveObserver(int id);

	// "name arg arg" -> name and args (false if empty)
	static bool Parse(const std::string &line, std::string &name, CommandArgs &args);
	// OSC address -> command name ("/myobs/record/toggle" -> "record/toggle"; "" if not ours)
	static std::string FromAddress(const std::string &address);
	static std::string ToAddress(const std::string &name) { return "/myobs/" + name; }

private:
	mutable std::mutex mutex_;
	std::map<std::string, Handler> handlers_;
	Listener listener_;
	std::map<int, Listener> observers_;
	int nextObserver_ = 1;
};

// the program's bus
CommandBus &Commands();

} // namespace myobs
