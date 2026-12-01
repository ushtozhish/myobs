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

struct CommandDef {
	std::string name;  // "fade"
	std::string args;  // "[ms]"
	std::string title; // what it does (English; the program shows it translated, context "Commands")
	std::string example; // "fade 1500"
};

// Every command the program knows (the settings list shows them all).
const std::vector<CommandDef> &CommandCatalog();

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

	// "name arg arg" -> name and args (false if empty)
	static bool Parse(const std::string &line, std::string &name, CommandArgs &args);
	// OSC address -> command name ("/myobs/record/toggle" -> "record/toggle"; "" if not ours)
	static std::string FromAddress(const std::string &address);
	static std::string ToAddress(const std::string &name) { return "/myobs/" + name; }

private:
	mutable std::mutex mutex_;
	std::map<std::string, Handler> handlers_;
	Listener listener_;
};

// the program's bus
CommandBus &Commands();

} // namespace myobs
