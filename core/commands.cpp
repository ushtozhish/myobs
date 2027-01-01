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

namespace {
using T = CommandParamType;
CommandParam P(const char *name, T type, bool optional = false)
{
	CommandParam p;
	p.name = name;
	p.type = type;
	p.optional = optional;
	return p;
}
CommandParam N(const char *name, T type, bool optional, double min, double max, double def)
{
	CommandParam p = P(name, type, optional);
	p.min = min;
	p.max = max;
	p.def = def;
	return p;
}
CommandParam C(const char *name, std::vector<std::string> choices, bool optional = false)
{
	CommandParam p = P(name, T::Choice, optional);
	p.choices = std::move(choices);
	return p;
}
/* names of parameters (translatable) */
const char *const kInput = QT_TRANSLATE_NOOP("Commands", "input");
const char *const kBus = QT_TRANSLATE_NOOP("Commands", "bus");
/* volume / bus move the fader: its top, +10 dB like a console (audiobus.hpp kFaderMaxDb); more level = gain (+40) */
constexpr double kFaderTopDb = 10.0;
const char *const kMs = QT_TRANSLATE_NOOP("Commands", "duration, ms");
const char *const kSec = QT_TRANSLATE_NOOP("Commands", "over, s");
const char *const kDb = QT_TRANSLATE_NOOP("Commands", "level, dB");
const char *const kState = QT_TRANSLATE_NOOP("Commands", "on / off / toggle");
const char *const kClip = QT_TRANSLATE_NOOP("Commands", "clip input (or preview / program)");
const char *const kPdf = QT_TRANSLATE_NOOP("Commands", "PDF input (none: the PDF in Preview, else on air)");
const char *const kEasing = QT_TRANSLATE_NOOP("Commands", "easing");
const char *const kUnmatched = QT_TRANSLATE_NOOP("Commands", "the rest (not in both)");
const char *const kOrder = QT_TRANSLATE_NOOP("Commands", "z-order");
const char *const kTime = QT_TRANSLATE_NOOP("Commands", "time: s, m:s, m:s:frames or f<frame>");
} // namespace

const std::vector<CommandCategory> &CommandCategories()
{
	static const std::vector<CommandCategory> list = {
		{"transitions", QT_TRANSLATE_NOOP("Commands", "Transitions")},
		{"inputs", QT_TRANSLATE_NOOP("Commands", "Inputs")},
		{"color", QT_TRANSLATE_NOOP("Commands", "Colour")},
		{"sound", QT_TRANSLATE_NOOP("Commands", "Sound")},
		{"overlays", QT_TRANSLATE_NOOP("Commands", "Overlays")},
		{"screens", QT_TRANSLATE_NOOP("Commands", "Screens")},
		{"clips", QT_TRANSLATE_NOOP("Commands", "Clips")},
		{"pdf", "PDF"},
		{"titles", QT_TRANSLATE_NOOP("Commands", "Titles and timers")},
		{"output", QT_TRANSLATE_NOOP("Commands", "Recording / Stream")},
		{"outputs", QT_TRANSLATE_NOOP("Commands", "Outputs")},
		{"calls", QT_TRANSLATE_NOOP("Commands", "Calls")},
		{"zoom", QT_TRANSLATE_NOOP("Commands", "Zoom")},
		{"triggers", QT_TRANSLATE_NOOP("Commands", "Triggers")},
		{"show", QT_TRANSLATE_NOOP("Commands", "Show control (OSC)")},
		{"multiview", QT_TRANSLATE_NOOP("Commands", "Multiview")},
		{"general", QT_TRANSLATE_NOOP("Commands", "General")},
	};
	return list;
}

const std::vector<CommandDef> &CommandCatalog()
{
	static const std::vector<CommandDef> list = {
		{"cut", "", QT_TRANSLATE_NOOP("Commands", "CUT: Preview to air"), "cut", "transitions", "CUT", {}},
		{"fade", QT_TRANSLATE_NOOP("Commands", "[ms]"), QT_TRANSLATE_NOOP("Commands", "FADE: Preview to air with a transition (no number — the duration from the window)"), "fade 1500",
		 "transitions", "FADE", {N(kMs, T::Ms, true, 1, 60000, 500)}},
		{"merge", QT_TRANSLATE_NOOP("Commands", "[ms] [linear|inout|out|overshoot] [fade|cut|after] [keep|reorder]"),
		 QT_TRANSLATE_NOOP("Commands", "MERGE: Preview to air; what is in both pictures moves to its new place, the rest fades (no number: the length next to the button; easing, what the rest does and the z-order: from the MERGE settings unless given)"),
		 "merge 1000 overshoot", "transitions", "MERGE",
		 {N(kMs, T::Ms, true, 1, 60000, 1000), C(kEasing, {"linear", "inout", "out", "overshoot"}, true),
		  C(kUnmatched, {"fade", "cut", "after"}, true), C(kOrder, {"keep", "reorder"}, true)}},
		{"tbar", QT_TRANSLATE_NOOP("Commands", "<0–100>"),
		 QT_TRANSLATE_NOOP("Commands", "T-bar: manual transition by a fader (0 — Program, 100 — Preview on air; at the end the transition is done, the bar goes back the other way next time)"),
		 "tbar 50", "transitions", QT_TRANSLATE_NOOP("Commands", "T-bar position"),
		 {N(QT_TRANSLATE_NOOP("Commands", "position, %"), T::Number, false, 0, 100, 0)}},
		{"stinger", "<1|2> [input]", "Stinger 1 / 2: Preview (or the input) to air under the stinger video", "stinger 1",
		 "transitions", QT_TRANSLATE_NOOP("Commands", "Stinger"), {C(QT_TRANSLATE_NOOP("Commands", "stinger"), {"1", "2"}), P(kInput, T::Input, true)}},
		{"program", QT_TRANSLATE_NOOP("Commands", "<input> [default|cut|fade|merge|stinger1|stinger2] [ms]"),
		 QT_TRANSLATE_NOOP("Commands", "Input to air: with the transition given, else the input's own, else the default transition"), "program 3 fade 800",
		 "transitions", QT_TRANSLATE_NOOP("Commands", "Input to air"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "transition"), {"default", "cut", "fade", "merge", "stinger1", "stinger2"}, true),
		  N(kMs, T::Ms, true, 1, 60000, 500)}},
		{"take", QT_TRANSLATE_NOOP("Commands", "[cut|fade|merge|stinger1|stinger2] [ms]"),
		 QT_TRANSLATE_NOOP("Commands", "TAKE: Preview to air with the default transition (or the one given)"), "take", "transitions", "TAKE",
		 {C(QT_TRANSLATE_NOOP("Commands", "transition"), {"cut", "fade", "merge", "stinger1", "stinger2"}, true), N(kMs, T::Ms, true, 1, 60000, 500)}},
		{"transition/default", QT_TRANSLATE_NOOP("Commands", "<cut|fade|merge|stinger1|stinger2> [ms]"),
		 QT_TRANSLATE_NOOP("Commands", "Default transition: how inputs go to air when the action does not say (tile double click, «input to air»)"),
		 "transition/default fade 800", "transitions", QT_TRANSLATE_NOOP("Commands", "Default transition"),
		 {C(QT_TRANSLATE_NOOP("Commands", "transition"), {"cut", "fade", "merge", "stinger1", "stinger2"}), N(kMs, T::Ms, true, 1, 60000, 500)}},
		{"program/fade", QT_TRANSLATE_NOOP("Commands", "<input> [ms]"), QT_TRANSLATE_NOOP("Commands", "Input to air with a FADE transition"), "program/fade 3 1000",
		 "transitions", QT_TRANSLATE_NOOP("Commands", "Input to air (FADE)"), {P(kInput, T::Input), N(kMs, T::Ms, true, 1, 60000, 500)}},
		{"program/merge", QT_TRANSLATE_NOOP("Commands", "<input> [ms] [linear|inout|out|overshoot] [fade|cut|after] [keep|reorder]"),
		 QT_TRANSLATE_NOOP("Commands", "Input to air with the MERGE transition"), "program/merge 3 1000",
		 "transitions", QT_TRANSLATE_NOOP("Commands", "Input to air (MERGE)"),
		 {P(kInput, T::Input), N(kMs, T::Ms, true, 1, 60000, 1000), C(kEasing, {"linear", "inout", "out", "overshoot"}, true),
		  C(kUnmatched, {"fade", "cut", "after"}, true), C(kOrder, {"keep", "reorder"}, true)}},
		{"preview", QT_TRANSLATE_NOOP("Commands", "<input>"), QT_TRANSLATE_NOOP("Commands", "Input to Preview (a number from 1 or a name)"), "preview 3",
		 "inputs", QT_TRANSLATE_NOOP("Commands", "Input to Preview"), {P(kInput, T::Input)}},
		{"input/move", QT_TRANSLATE_NOOP("Commands", "<input> <position from 1>"),
		 QT_TRANSLATE_NOOP("Commands", "Move an input to another place (like dragging its tile): the numbers of the inputs change, its triggers, layers and screens stay with it"),
		 "input/move 5 1", "inputs", QT_TRANSLATE_NOOP("Commands", "Move input"),
		 {P(kInput, T::Input), N(QT_TRANSLATE_NOOP("Commands", "new position"), T::Number, false, 1, 999, 1)}},
		{"browser/refresh", "<input>", "Browser input: load its page again (without the cache)", "browser/refresh 5",
		 "inputs", QT_TRANSLATE_NOOP("Commands", "Browser: reload"), {P(kInput, T::Input)}},
		{"browser/interact", QT_TRANSLATE_NOOP("Commands", "<input>"), QT_TRANSLATE_NOOP("Commands", "Browser input: open the window to work with its page (mouse, keyboard)"),
		 "browser/interact 5", "inputs", QT_TRANSLATE_NOOP("Commands", "Browser: interact"), {P(kInput, T::Input)}},
		{"record/start", "", QT_TRANSLATE_NOOP("Commands", "Recording: start"), "record/start", "output", QT_TRANSLATE_NOOP("Commands", "Recording: start"), {}},
		{"record/stop", "", QT_TRANSLATE_NOOP("Commands", "Recording: stop"), "record/stop", "output", QT_TRANSLATE_NOOP("Commands", "Recording: stop"), {}},
		{"record/toggle", "", QT_TRANSLATE_NOOP("Commands", "Recording: start / stop"), "record/toggle", "output", QT_TRANSLATE_NOOP("Commands", "Recording: start / stop"), {}},
		{"stream/start", QT_TRANSLATE_NOOP("Commands", "[platform]"), QT_TRANSLATE_NOOP("Commands", "Stream: start (all platforms or one)"), "stream/start",
		 "output", QT_TRANSLATE_NOOP("Commands", "Stream: start"), {P(QT_TRANSLATE_NOOP("Commands", "platform"), T::Text, true)}},
		{"stream/stop", QT_TRANSLATE_NOOP("Commands", "[platform]"), QT_TRANSLATE_NOOP("Commands", "Stream: stop (all platforms or one)"), "stream/stop",
		 "output", QT_TRANSLATE_NOOP("Commands", "Stream: stop"), {P(QT_TRANSLATE_NOOP("Commands", "platform"), T::Text, true)}},
		{"stream/toggle", "", QT_TRANSLATE_NOOP("Commands", "Stream: start / stop"), "stream/toggle", "output", QT_TRANSLATE_NOOP("Commands", "Stream: start / stop"), {}},
		{"ndi/start", QT_TRANSLATE_NOOP("Commands", "[name]"), QT_TRANSLATE_NOOP("Commands", "NDI output: start (one by its name, or all)"), "ndi/start \"MyOBS Program\"",
		 "outputs", QT_TRANSLATE_NOOP("Commands", "NDI: start"), {P(QT_TRANSLATE_NOOP("Commands", "NDI output"), T::Text, true)}},
		{"ndi/stop", QT_TRANSLATE_NOOP("Commands", "[name]"), QT_TRANSLATE_NOOP("Commands", "NDI output: stop (one by its name, or all)"), "ndi/stop \"MyOBS Program\"",
		 "outputs", QT_TRANSLATE_NOOP("Commands", "NDI: stop"), {P(QT_TRANSLATE_NOOP("Commands", "NDI output"), T::Text, true)}},
		{"srt/start", QT_TRANSLATE_NOOP("Commands", "[name]"), QT_TRANSLATE_NOOP("Commands", "SRT output: start (one by its name, or all SRT outputs)"), "srt/start \"SRT output\"",
		 "outputs", QT_TRANSLATE_NOOP("Commands", "SRT: start"), {P(QT_TRANSLATE_NOOP("Commands", "SRT output"), T::Text, true)}},
		{"srt/stop", QT_TRANSLATE_NOOP("Commands", "[name]"), QT_TRANSLATE_NOOP("Commands", "SRT output: stop (one by its name, or all SRT outputs)"), "srt/stop \"SRT output\"",
		 "outputs", QT_TRANSLATE_NOOP("Commands", "SRT: stop"), {P(QT_TRANSLATE_NOOP("Commands", "SRT output"), T::Text, true)}},
		{"vcam/start", "", QT_TRANSLATE_NOOP("Commands", "Virtual camera «MyOBS Camera»: start"), "vcam/start", "outputs",
		 QT_TRANSLATE_NOOP("Commands", "Virtual camera: start"), {}},
		{"vcam/stop", "", QT_TRANSLATE_NOOP("Commands", "Virtual camera: stop (the camera shows «camera stopped»)"), "vcam/stop", "outputs",
		 QT_TRANSLATE_NOOP("Commands", "Virtual camera: stop"), {}},
		{"vcam/toggle", "", QT_TRANSLATE_NOOP("Commands", "Virtual camera: start / stop"), "vcam/toggle", "outputs",
		 QT_TRANSLATE_NOOP("Commands", "Virtual camera: start / stop"), {}},
		{"vcam/source", QT_TRANSLATE_NOOP("Commands", "<picture> [screen | input]"),
		 QT_TRANSLATE_NOOP("Commands", "Virtual camera: what it shows - program, clean (without overlays), preview, multiview, screen N, input N"),
		 "vcam/source input 3", "outputs", QT_TRANSLATE_NOOP("Commands", "Virtual camera: picture"),
		 {C(QT_TRANSLATE_NOOP("Commands", "picture"), {"program", "clean", "preview", "multiview", "screen", "input"}),
		  P(QT_TRANSLATE_NOOP("Commands", "screen or input"), T::Text, true)}},
		{"input/reconnect", QT_TRANSLATE_NOOP("Commands", "<input>"), QT_TRANSLATE_NOOP("Commands", "Network input (SRT / URL): drop the connection and connect again"), "input/reconnect 4",
		 "outputs", QT_TRANSLATE_NOOP("Commands", "Input: reconnect"), {P(kInput, T::Input)}},
		{"bond/start", "", QT_TRANSLATE_NOOP("Commands", "Bonding server: start the broadcast to the platforms"), "bond/start", "outputs",
		 QT_TRANSLATE_NOOP("Commands", "Bonding server: start broadcast"), {}},
		{"bond/stop", "", QT_TRANSLATE_NOOP("Commands", "Bonding server: stop the broadcast to the platforms"), "bond/stop", "outputs",
		 QT_TRANSLATE_NOOP("Commands", "Bonding server: stop broadcast"), {}},
		{"bond/platform", QT_TRANSLATE_NOOP("Commands", "<platform> [on|off|toggle]"),
		 QT_TRANSLATE_NOOP("Commands", "Bonding server: send to one platform or not (by its name)"), "bond/platform YouTube off", "outputs",
		 QT_TRANSLATE_NOOP("Commands", "Bonding server: platform"), {P(QT_TRANSLATE_NOOP("Commands", "platform"), T::Text), P(kState, T::OnOff, true)}},
		{"record/input", QT_TRANSLATE_NOOP("Commands", "<input> [1|0]"), QT_TRANSLATE_NOOP("Commands", "Separate recording of an input (● REC on the tile): start / stop"), "record/input 2",
		 "output", QT_TRANSLATE_NOOP("Commands", "Input recording"), {P(kInput, T::Input), P(kState, T::OnOff, true)}},
		{"overlay", QT_TRANSLATE_NOOP("Commands", "<channel 1–4> show|hide|toggle [input] | assign <input> | input <input> | transition cut|fade|slide [ms]"),
		 QT_TRANSLATE_NOOP("Commands", "Overlay: show / take off / which input / transition"), "overlay 1 toggle 5",
		 "overlays", QT_TRANSLATE_NOOP("Commands", "Overlay"),
		 {N(QT_TRANSLATE_NOOP("Commands", "channel"), T::Channel, false, 1, 4, 1), C(QT_TRANSLATE_NOOP("Commands", "action"), {"toggle", "show", "hide", "assign", "input"}),
		  P(kInput, T::Input, true)}},
		{"screen", QT_TRANSLATE_NOOP("Commands", "<screen> off|program|clean|preview|<input>"), QT_TRANSLATE_NOOP("Commands", "What a screen shows (screen number from 1)"),
		 "screen 2 program", "screens", QT_TRANSLATE_NOOP("Commands", "Screen shows"),
		 {N(QT_TRANSLATE_NOOP("Commands", "screen"), T::Screen, false, 1, 16, 1), P(QT_TRANSLATE_NOOP("Commands", "what: off, program, clean, preview or an input"), T::Text)}},
		{"osc/send", QT_TRANSLATE_NOOP("Commands", "<device | IP:port> <command> [value]"),
		 QT_TRANSLATE_NOOP("Commands", "Send an OSC command to another program (Resolume, QLab, Companion, a lighting desk). Example: Resolume, 127.0.0.1 port 7000, /composition/layers/1/clips/1/connect, value 1."),
		 "osc/send 127.0.0.1:7000 /composition/layers/1/clips/1/connect i:1", "show", QT_TRANSLATE_NOOP("Commands", "Send OSC"),
		 {P(QT_TRANSLATE_NOOP("Commands", "device or IP:port"), T::Text), P(QT_TRANSLATE_NOOP("Commands", "command (OSC address)"), T::Text),
		  P(QT_TRANSLATE_NOOP("Commands", "value"), T::Text, true)}},
		{"overlay/preview", QT_TRANSLATE_NOOP("Commands", "<channel 1–4> [input] [on|off|toggle]"),
		 QT_TRANSLATE_NOOP("Commands", "Overlay in PREVIEW (right click on the overlay cube): the channel over the Preview picture as it would be on air, not on air. A transition of the program never takes it on air - only a left click on the cube (or «overlay N show») does"),
		 "overlay/preview 1 toggle", "overlays", QT_TRANSLATE_NOOP("Commands", "Overlay in Preview"),
		 {N(QT_TRANSLATE_NOOP("Commands", "channel"), T::Channel, false, 1, 4, 1), P(kInput, T::Input, true), P(kState, T::OnOff, true)}},
		{"overlay/off", QT_TRANSLATE_NOOP("Commands", "[all|1–4]"),
		 QT_TRANSLATE_NOOP("Commands", "Take off all overlays (all) or one channel, each with its own out transition"), "overlay/off all", "overlays",
		 QT_TRANSLATE_NOOP("Commands", "Overlays off"), {C(QT_TRANSLATE_NOOP("Commands", "channel"), {"all", "1", "2", "3", "4"}, true)}},
		{"screen/input", QT_TRANSLATE_NOOP("Commands", "<screen> <input>"), QT_TRANSLATE_NOOP("Commands", "A screen shows an input (a clip, a picture, a camera…)"),
		 "screen/input 2 5", "screens", QT_TRANSLATE_NOOP("Commands", "Screen shows input"),
		 {N(QT_TRANSLATE_NOOP("Commands", "screen"), T::Screen, false, 1, 16, 1), P(kInput, T::Input)}},
		{"screen/ontop", QT_TRANSLATE_NOOP("Commands", "<screen> [on|off|toggle]"), QT_TRANSLATE_NOOP("Commands", "A screen output always on top of all windows: on / off"),
		 "screen/ontop 2 on", "screens", QT_TRANSLATE_NOOP("Commands", "Screen always on top"),
		 {N(QT_TRANSLATE_NOOP("Commands", "screen"), T::Screen, false, 1, 16, 1), P(kState, T::OnOff, true)}},
		{"screen/cursor", QT_TRANSLATE_NOOP("Commands", "<screen> [on|off|toggle]"), QT_TRANSLATE_NOOP("Commands", "Mouse cursor over a screen output: shown (on) / hidden (off)"),
		 "screen/cursor 2 off", "screens", QT_TRANSLATE_NOOP("Commands", "Screen cursor"),
		 {N(QT_TRANSLATE_NOOP("Commands", "screen"), T::Screen, false, 1, 16, 1), P(kState, T::OnOff, true)}},
		{"screens/off", "", QT_TRANSLATE_NOOP("Commands", "Turn off all screens"), "screens/off", "screens", QT_TRANSLATE_NOOP("Commands", "All screens off"), {}},
		{"screen/send", QT_TRANSLATE_NOOP("Commands", "<screen> [input|preview] [default|cut|fade|merge] [ms] [default|restart|continue|offair]"),
		 QT_TRANSLATE_NOOP("Commands", "Send Preview (or an input) to a screen with its own transition, never touching the program; the clip starts playing there (from the start, from where it is, or as its off-air mode says)"),
		 "screen/send 2 preview fade 800 restart", "screens", QT_TRANSLATE_NOOP("Commands", "Send to screen"),
		 {N(QT_TRANSLATE_NOOP("Commands", "screen"), T::Screen, false, 1, 8, 1), P(QT_TRANSLATE_NOOP("Commands", "input (or preview)"), T::Input, true),
		  C(QT_TRANSLATE_NOOP("Commands", "transition"), {"default", "cut", "fade", "merge"}, true), N(kMs, T::Ms, true, 1, 60000, 500),
		  C(QT_TRANSLATE_NOOP("Commands", "play"), {"default", "restart", "continue", "offair"}, true)}},
		{"screen/fade", QT_TRANSLATE_NOOP("Commands", "<screen> <ms>"), QT_TRANSLATE_NOOP("Commands", "Send Preview to a screen with a FADE of this length"),
		 "screen/fade 2 1000", "screens", QT_TRANSLATE_NOOP("Commands", "Preview to screen (FADE)"),
		 {N(QT_TRANSLATE_NOOP("Commands", "screen"), T::Screen, false, 1, 8, 1), N(kMs, T::Ms, false, 1, 60000, 500)}},
		{"screen/black", QT_TRANSLATE_NOOP("Commands", "<screen> [ms]"), QT_TRANSLATE_NOOP("Commands", "A screen to black (with a fade of this length; no number — at once)"),
		 "screen/black 2 500", "screens", QT_TRANSLATE_NOOP("Commands", "Screen to black"),
		 {N(QT_TRANSLATE_NOOP("Commands", "screen"), T::Screen, false, 1, 8, 1), N(kMs, T::Ms, true, 1, 60000, 500)}},
		{"screen/sound", QT_TRANSLATE_NOOP("Commands", "<screen> off|M|A|B|C|D|E|F|G"),
		 QT_TRANSLATE_NOOP("Commands", "Sound of what a screen shows: silent (off) or into a bus, e.g. the hall PA on bus B"),
		 "screen/sound 2 B", "screens", QT_TRANSLATE_NOOP("Commands", "Screen sound"),
		 {N(QT_TRANSLATE_NOOP("Commands", "screen"), T::Screen, false, 1, 8, 1),
		  C(kBus, {"off", "M", "A", "B", "C", "D", "E", "F", "G"})}},
		{"volume", QT_TRANSLATE_NOOP("Commands", "<input> <dB> [over s]"), QT_TRANSLATE_NOOP("Commands", "Input volume in dB (fader), smoothly over N seconds"), QT_TRANSLATE_NOOP("Commands", "volume \"Microphone\" -6 2"),
		 "sound", QT_TRANSLATE_NOOP("Commands", "Input volume (fader)"), {P(kInput, T::Input), N(kDb, T::Db, false, -96, kFaderTopDb, 0), N(kSec, T::Seconds, true, 0, 600, 0)}},
		{"audio", QT_TRANSLATE_NOOP("Commands", "<input> [on|off|toggle]"), QT_TRANSLATE_NOOP("Commands", "Input sound on / off (the «Audio» button; no word — toggle)"), "audio 2 off",
		 "sound", QT_TRANSLATE_NOOP("Commands", "Audio on / off"), {P(kInput, T::Input), P(kState, T::OnOff, true)}},
		{"channels", QT_TRANSLATE_NOOP("Commands", "<input> stereo|left|right|swap|mono"),
		 QT_TRANSLATE_NOOP("Commands", "The input's channels: as they come, the left or the right in both, swapped, or mono"), "channels 7 left", "sound",
		 QT_TRANSLATE_NOOP("Commands", "Channels of an input"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "channels"), {"stereo", "left", "right", "swap", "mono"})}},
		{"reverb", QT_TRANSLATE_NOOP("Commands", "<input> on|off|toggle|room|studio|hall|plate|church [mix 0–100]"),
		 QT_TRANSLATE_NOOP("Commands", "The input's reverb: on / off, or a preset (it turns it on); the mix in %"), "reverb 7 hall 30", "sound",
		 QT_TRANSLATE_NOOP("Commands", "Reverb of an input"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "reverb"), {"on", "off", "toggle", "room", "studio", "hall", "plate", "church"}),
		  N(QT_TRANSLATE_NOOP("Commands", "mix, %"), T::Number, true, 0, 100, 25)}},
		{"automix", QT_TRANSLATE_NOOP("Commands", "<input> [on|off|toggle]"),
		 QT_TRANSLATE_NOOP("Commands", "Input auto mixing: on — its sound follows the picture (comes in when it goes on air, goes away when it leaves); off — the sound does not depend on the picture"),
		 "automix 3 on", "sound", QT_TRANSLATE_NOOP("Commands", "Auto mixing on / off"), {P(kInput, T::Input), P(kState, T::OnOff, true)}},
		{"route", QT_TRANSLATE_NOOP("Commands", "<input> <M|A|B…> [on|off|toggle]"), QT_TRANSLATE_NOOP("Commands", "Send the input sound to a bus / take it off the bus (buttons M A B on the tile)"),
		 "route 2 A on", "sound", QT_TRANSLATE_NOOP("Commands", "Input to bus"), {P(kInput, T::Input), P(kBus, T::Bus), P(kState, T::OnOff, true)}},
		{"bus", QT_TRANSLATE_NOOP("Commands", "<M|A|B…|number 0–7> <dB> [over s]"), QT_TRANSLATE_NOOP("Commands", "Bus volume (M or 0 — Master stream), smoothly over N seconds"),
		 "bus A -10", "sound", QT_TRANSLATE_NOOP("Commands", "Bus volume"), {P(kBus, T::Bus), N(kDb, T::Db, false, -96, kFaderTopDb, 0), N(kSec, T::Seconds, true, 0, 600, 0)}},
		{"bus/mute", QT_TRANSLATE_NOOP("Commands", "<M|A|B…|number 0–7> [1|0]"), QT_TRANSLATE_NOOP("Commands", "Mute / unmute a bus (no number — toggle)"), "bus/mute B 1",
		 "sound", QT_TRANSLATE_NOOP("Commands", "Bus mute"), {P(kBus, T::Bus), P(kState, T::OnOff, true)}},
		{"bus/device", QT_TRANSLATE_NOOP("Commands", "<M|A|B…> <device|stream|calls> [on|off|toggle]"),
		 QT_TRANSLATE_NOOP("Commands", "Where a bus goes: an audio device (its name or id), «stream» (stream and recording) or «calls» (all calls): on / off"),
		 "bus/device A \"Speakers\" on", "sound", QT_TRANSLATE_NOOP("Commands", "Bus to device"),
		 {P(kBus, T::Bus), P(QT_TRANSLATE_NOOP("Commands", "destination"), T::Device), P(kState, T::OnOff, true)}},
		{"solo", QT_TRANSLATE_NOOP("Commands", "<input> [on|off|toggle|add]"),
		 QT_TRANSLATE_NOOP("Commands", "Solo: listen to the input in the headphones (on / toggle — only this one, add — together with those already soloed, off); the broadcast does not change"),
		 "solo 2 add", "sound", QT_TRANSLATE_NOOP("Commands", "Solo (headphones)"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "solo"), {"toggle", "on", "off", "add"}, true)}},
		{"solo/off", "", QT_TRANSLATE_NOOP("Commands", "Solo off on all inputs and buses: the headphones hear their source again"), "solo/off", "sound",
		 QT_TRANSLATE_NOOP("Commands", "Solo off everywhere"), {}},
		{"bus/solo", QT_TRANSLATE_NOOP("Commands", "<M|A|B…> [on|off|toggle]"), QT_TRANSLATE_NOOP("Commands", "Solo a bus: listen to it alone in the headphones (after its fader)"),
		 "bus/solo A on", "sound", QT_TRANSLATE_NOOP("Commands", "Bus solo"), {P(kBus, T::Bus), P(kState, T::OnOff, true)}},
		{"bus/master", QT_TRANSLATE_NOOP("Commands", "<A|B…> [on|off|toggle]"), QT_TRANSLATE_NOOP("Commands", "Bus «M» button: the bus is also mixed into Master (and the headphones)"),
		 "bus/master B on", "sound", QT_TRANSLATE_NOOP("Commands", "Bus into Master"), {P(kBus, T::Bus), P(kState, T::OnOff, true)}},
		{"headphones/source", QT_TRANSLATE_NOOP("Commands", "<M|A|B…|none>"), QT_TRANSLATE_NOOP("Commands", "What the headphones hear while nothing is soloed: Master, a bus or nothing"),
		 "headphones/source M", "sound", QT_TRANSLATE_NOOP("Commands", "Headphones: source"), {P(kBus, T::Bus)}},
		{"headphones/volume", QT_TRANSLATE_NOOP("Commands", "<dB> [over s]"), QT_TRANSLATE_NOOP("Commands", "Headphones volume in dB"), "headphones/volume -6",
		 "sound", QT_TRANSLATE_NOOP("Commands", "Headphones: volume"), {N(kDb, T::Db, false, -90, 10, 0), N(kSec, T::Seconds, true, 0, 600, 0)}},
		{"headphones/device", QT_TRANSLATE_NOOP("Commands", "<device|none>"), QT_TRANSLATE_NOOP("Commands", "Headphones: which sound device (its name or id; none — no headphones)"),
		 "headphones/device \"Headphones\"", "sound", QT_TRANSLATE_NOOP("Commands", "Headphones: device"), {P(QT_TRANSLATE_NOOP("Commands", "device"), T::Device)}},
		{"gain", QT_TRANSLATE_NOOP("Commands", "<input> <dB>"), QT_TRANSLATE_NOOP("Commands", "Input gain (trim) before the fader, −∞…+40 dB"), "gain 2 6",
		 "sound", QT_TRANSLATE_NOOP("Commands", "Input gain (trim)"), {P(kInput, T::Input), N(kDb, T::Db, false, -90, 40, 0)}},
		{"balance", QT_TRANSLATE_NOOP("Commands", "<input> <−100…100>"), QT_TRANSLATE_NOOP("Commands", "Input balance: −100 left, 0 centre, 100 right"), "balance 2 -30",
		 "sound", QT_TRANSLATE_NOOP("Commands", "Input balance"), {P(kInput, T::Input), N(QT_TRANSLATE_NOOP("Commands", "balance"), T::Number, false, -100, 100, 0)}},
		{"send", QT_TRANSLATE_NOOP("Commands", "<input> <M|A|B…> <dB>"), QT_TRANSLATE_NOOP("Commands", "Send level of an input to one bus (0 dB — as the fader)"), "send 2 A -6",
		 "sound", QT_TRANSLATE_NOOP("Commands", "Send level to a bus"), {P(kInput, T::Input), P(kBus, T::Bus), N(kDb, T::Db, false, -90, 40, 0)}},
		{"delay", QT_TRANSLATE_NOOP("Commands", "<input> <ms>"), QT_TRANSLATE_NOOP("Commands", "Delay of the input sound in ms (lip-sync with the picture)"), "delay 2 120",
		 "sound", QT_TRANSLATE_NOOP("Commands", "Sound delay"), {P(kInput, T::Input), N(kMs, T::Ms, false, 0, 2000, 0)}},
		{"effect", QT_TRANSLATE_NOOP("Commands", "<input> gate|compressor|eq|limiter [on|off|toggle]"),
		 QT_TRANSLATE_NOOP("Commands", "Input sound processing on / off: noise gate, parametric EQ, compressor, limiter"), "effect 2 gate on",
		 "sound", QT_TRANSLATE_NOOP("Commands", "Effect on / off"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "effect"), {"gate", "compressor", "eq", "limiter"}), P(kState, T::OnOff, true)}},
		{"aec", QT_TRANSLATE_NOOP("Commands", "<input> [on|off|toggle]"),
		 QT_TRANSLATE_NOOP("Commands", "Echo cancellation of a microphone on / off: removes from it what the speakers play (its reference is set in the input's audio settings)"),
		 "aec 1 on", "sound", QT_TRANSLATE_NOOP("Commands", "Echo cancellation"), {P(kInput, T::Input), P(kState, T::OnOff, true)}},
		{"bus/gain", QT_TRANSLATE_NOOP("Commands", "<M|A|B…> <dB>"), QT_TRANSLATE_NOOP("Commands", "Gain of a bus (or Master) before its processing and its fader, −∞…+40 dB"),
		 "bus/gain M 3", "sound", QT_TRANSLATE_NOOP("Commands", "Bus gain"), {P(kBus, T::Bus), N(kDb, T::Db, false, -90, 40, 0)}},
		{"bus/fx", QT_TRANSLATE_NOOP("Commands", "<M|A|B…> gate|compressor|eq|limiter|all [on|off|toggle]"),
		 QT_TRANSLATE_NOOP("Commands", "Bus processing on / off: noise gate, parametric EQ, compressor, limiter (all — the whole processing, bypass)"),
		 "bus/fx M limiter on", "sound", QT_TRANSLATE_NOOP("Commands", "Bus effect on / off"),
		 {P(kBus, T::Bus), C(QT_TRANSLATE_NOOP("Commands", "effect"), {"gate", "compressor", "eq", "limiter", "all"}), P(kState, T::OnOff, true)}},
		{"mixer", "[1|0]", QT_TRANSLATE_NOOP("Commands", "Show / hide the mixer panel"), "mixer 1", "sound", QT_TRANSLATE_NOOP("Commands", "Mixer panel"), {P(kState, T::OnOff, true)}},
		{"multiview", "[1|0]", QT_TRANSLATE_NOOP("Commands", "Show / hide the multiview window"), "multiview 1", "multiview", QT_TRANSLATE_NOOP("Commands", "Multiview window"), {P(kState, T::OnOff, true)}},
		/* clips (the «Клип» input; the input may also be «preview» or «program»: the clip there; none: Preview) */
		{"clip/play", QT_TRANSLATE_NOOP("Commands", "[input]"), QT_TRANSLATE_NOOP("Commands", "Clip: play (off air too: it plays off air until it goes on air, then its off-air rule applies again)"),
		 "clip/play preview", "clips", QT_TRANSLATE_NOOP("Commands", "Clip: play"), {P(kClip, T::Input, true)}},
		{"clip/pause", QT_TRANSLATE_NOOP("Commands", "[input]"), QT_TRANSLATE_NOOP("Commands", "Clip: pause"), "clip/pause program", "clips",
		 QT_TRANSLATE_NOOP("Commands", "Clip: pause"), {P(kClip, T::Input, true)}},
		{"clip/toggle", QT_TRANSLATE_NOOP("Commands", "[input]"), QT_TRANSLATE_NOOP("Commands", "Clip: play / pause"), "clip/toggle 3", "clips",
		 QT_TRANSLATE_NOOP("Commands", "Clip: play / pause"), {P(kClip, T::Input, true)}},
		{"clip/restart", QT_TRANSLATE_NOOP("Commands", "[input]"), QT_TRANSLATE_NOOP("Commands", "Clip: from the start (the in point; reverse — the out point)"), "clip/restart 3",
		 "clips", QT_TRANSLATE_NOOP("Commands", "Clip: restart"), {P(kClip, T::Input, true)}},
		{"clip/seek", QT_TRANSLATE_NOOP("Commands", "<input> <time>"),
		 QT_TRANSLATE_NOOP("Commands", "Clip: go to a time — seconds (12.5), m:s (1:02), m:s:frames (0:12:05) or a frame (f250)"), "clip/seek preview 12.5",
		 "clips", QT_TRANSLATE_NOOP("Commands", "Clip: go to time"), {P(kClip, T::Input), P(kTime, T::Text)}},
		{"clip/step", QT_TRANSLATE_NOOP("Commands", "<input> <frames>"), QT_TRANSLATE_NOOP("Commands", "Clip: frames back (-1) or forward (1); the clip pauses"), "clip/step preview 1",
		 "clips", QT_TRANSLATE_NOOP("Commands", "Clip: step frames"), {P(kClip, T::Input), N(QT_TRANSLATE_NOOP("Commands", "frames"), T::Number, false, -1000, 1000, 1)}},
		{"clip/in", QT_TRANSLATE_NOOP("Commands", "[input] [set|clear|<time>]"),
		 QT_TRANSLATE_NOOP("Commands", "Clip in point: at the current frame (set), removed (clear) or at a time"), "clip/in preview set",
		 "clips", QT_TRANSLATE_NOOP("Commands", "Clip: in point"), {P(kClip, T::Input, true), C(QT_TRANSLATE_NOOP("Commands", "action"), {"set", "clear"}, true)}},
		{"clip/out", QT_TRANSLATE_NOOP("Commands", "[input] [set|clear|<time>]"),
		 QT_TRANSLATE_NOOP("Commands", "Clip out point: at the current frame (set), removed (clear) or at a time"), "clip/out preview set",
		 "clips", QT_TRANSLATE_NOOP("Commands", "Clip: out point"), {P(kClip, T::Input, true), C(QT_TRANSLATE_NOOP("Commands", "action"), {"set", "clear"}, true)}},
		{"clip/mode", QT_TRANSLATE_NOOP("Commands", "<input> once|loop|pingpong|reverse|reverseloop"),
		 QT_TRANSLATE_NOOP("Commands", "Clip play mode: once, loop, ping-pong (forward and back), reverse once, reverse in a loop"), "clip/mode 3 pingpong",
		 "clips", QT_TRANSLATE_NOOP("Commands", "Clip: play mode"),
		 {P(kClip, T::Input), C(QT_TRANSLATE_NOOP("Commands", "mode"), {"once", "loop", "pingpong", "reverse", "reverseloop"})}},
		/* editing keys on the clip in PREVIEW (core/clipkeys.hpp, default keys core/editkeys.hpp): never on air */
		{"clip/jog", "back|stop|forward|toggle",
		 QT_TRANSLATE_NOOP("Commands", "Preview clip: play backwards (J) / stop (K) / forward (L), again — faster; toggle — play / pause. Never on air"),
		 "clip/jog forward", "clips", QT_TRANSLATE_NOOP("Commands", "Preview clip: J / K / L"),
		 {C(QT_TRANSLATE_NOOP("Commands", "direction"), {"back", "stop", "forward", "toggle"})}},
		{"clip/nudge", QT_TRANSLATE_NOOP("Commands", "<frames>"), QT_TRANSLATE_NOOP("Commands", "Preview clip: frames back (-1, -10) or forward (1, 10). Never on air"),
		 "clip/nudge -10", "clips", QT_TRANSLATE_NOOP("Commands", "Preview clip: step frames"),
		 {N(QT_TRANSLATE_NOOP("Commands", "frames"), T::Number, false, -1000, 1000, 1)}},
		{"clip/mark", "in|out", QT_TRANSLATE_NOOP("Commands", "Preview clip: in / out point at the current frame (I / O). Never on air"),
		 "clip/mark in", "clips", QT_TRANSLATE_NOOP("Commands", "Preview clip: set in / out"), {C(QT_TRANSLATE_NOOP("Commands", "point"), {"in", "out"})}},
		{"clip/unmark", "in|out", QT_TRANSLATE_NOOP("Commands", "Preview clip: remove the in / out point (Alt+I / Alt+O). Never on air"),
		 "clip/unmark out", "clips", QT_TRANSLATE_NOOP("Commands", "Preview clip: remove in / out"), {C(QT_TRANSLATE_NOOP("Commands", "point"), {"in", "out"})}},
		{"clip/goto", "in|out", QT_TRANSLATE_NOOP("Commands", "Preview clip: to the in / out point (Home / End). Never on air"),
		 "clip/goto in", "clips", QT_TRANSLATE_NOOP("Commands", "Preview clip: go to in / out"), {C(QT_TRANSLATE_NOOP("Commands", "point"), {"in", "out"})}},
		/* off-air playback (Switcher::PlayOffAir): a clip or an audio file sounds in its buses, its picture
		 * not on air, until stopped or its end */
		{"media/play", QT_TRANSLATE_NOOP("Commands", "<input>"),
		 QT_TRANSLATE_NOOP("Commands", "Play off air: a clip or an audio file plays without going on air; its sound is live in its buses (Automix does not silence it) until it is stopped or ends"),
		 "media/play 6", "clips", QT_TRANSLATE_NOOP("Commands", "Play off air"), {P(kInput, T::Input)}},
		{"media/pause", QT_TRANSLATE_NOOP("Commands", "<input>"), QT_TRANSLATE_NOOP("Commands", "Pause a clip or an audio file (played off air: stays live, silent)"),
		 "media/pause 6", "clips", QT_TRANSLATE_NOOP("Commands", "Pause off air"), {P(kInput, T::Input)}},
		{"media/stop", QT_TRANSLATE_NOOP("Commands", "<input>"),
		 QT_TRANSLATE_NOOP("Commands", "Stop a clip or an audio file played off air: back to the start, its sound follows Automix again"),
		 "media/stop 6", "clips", QT_TRANSLATE_NOOP("Commands", "Stop off air"), {P(kInput, T::Input)}},
		{"media/restart", QT_TRANSLATE_NOOP("Commands", "<input>"), QT_TRANSLATE_NOOP("Commands", "Play off air from the start"),
		 "media/restart 6", "clips", QT_TRANSLATE_NOOP("Commands", "Restart off air"), {P(kInput, T::Input)}},
		/* the «PDF» input's pages (app/pdf_ui.hpp; a presentation clicker sends Page Down / Page Up) */
		{"pdf/next", QT_TRANSLATE_NOOP("Commands", "[input]"), QT_TRANSLATE_NOOP("Commands", "PDF: the next page"), "pdf/next",
		 "pdf", QT_TRANSLATE_NOOP("Commands", "PDF: next page"), {P(kPdf, T::Input, true)}},
		{"pdf/prev", QT_TRANSLATE_NOOP("Commands", "[input]"), QT_TRANSLATE_NOOP("Commands", "PDF: the previous page"), "pdf/prev",
		 "pdf", QT_TRANSLATE_NOOP("Commands", "PDF: previous page"), {P(kPdf, T::Input, true)}},
		{"pdf/first", QT_TRANSLATE_NOOP("Commands", "[input]"), QT_TRANSLATE_NOOP("Commands", "PDF: the first page"), "pdf/first 5",
		 "pdf", QT_TRANSLATE_NOOP("Commands", "PDF: first page"), {P(kPdf, T::Input, true)}},
		{"pdf/last", QT_TRANSLATE_NOOP("Commands", "[input]"), QT_TRANSLATE_NOOP("Commands", "PDF: the last page"), "pdf/last 5",
		 "pdf", QT_TRANSLATE_NOOP("Commands", "PDF: last page"), {P(kPdf, T::Input, true)}},
		{"pdf/page", QT_TRANSLATE_NOOP("Commands", "<page> [input]"), QT_TRANSLATE_NOOP("Commands", "PDF: to a page by its number"), "pdf/page 3",
		 "pdf", QT_TRANSLATE_NOOP("Commands", "PDF: go to page"),
		 {N(QT_TRANSLATE_NOOP("Commands", "page"), T::Number, false, 1, 100000, 1), P(kPdf, T::Input, true)}},
		{"media/toggle", QT_TRANSLATE_NOOP("Commands", "<input>"), QT_TRANSLATE_NOOP("Commands", "Play off air / pause"),
		 "media/toggle 6", "clips", QT_TRANSLATE_NOOP("Commands", "Play / pause off air"), {P(kInput, T::Input)}},
		{"call/quality", QT_TRANSLATE_NOOP("Commands", "<input> low|medium|high|max"),
		 QT_TRANSLATE_NOOP("Commands", "Guest quality of a call: the largest picture and bit rate asked from the guest (the program adapts below it to his network)"),
		 "call/quality 5 medium", "calls", QT_TRANSLATE_NOOP("Commands", "Guest quality"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "quality"), {"medium", "low", "high", "max"})}},
		{"call/return", QT_TRANSLATE_NOOP("Commands", "<call> program|clean|preview|multiview|input|screen|black [input or screen]"),
		 QT_TRANSLATE_NOOP("Commands", "What a call's guest sees: the program, the program without overlays, the preview, the multiview, any input, what a screen shows, or black. Changes at once during the call (the link and the connection stay)"),
		 "call/return 5 input 2", "calls", QT_TRANSLATE_NOOP("Commands", "Video to the guest"),
		 {P(QT_TRANSLATE_NOOP("Commands", "call"), T::Input),
		  C(QT_TRANSLATE_NOOP("Commands", "source"), {"clean", "program", "preview", "multiview", "input", "screen", "black"}),
		  P(QT_TRANSLATE_NOOP("Commands", "input or screen number"), T::Text, true)}},
		{"call/sound", QT_TRANSLATE_NOOP("Commands", "<call> <bus|none> [minus|full]"),
		 QT_TRANSLATE_NOOP("Commands", "What a call's guest hears: a bus (M, A…) without himself (minus, the default) or as it is (full), or silence (none). A short crossfade, the connection stays"),
		 "call/sound 5 M minus", "calls", QT_TRANSLATE_NOOP("Commands", "Sound to the guest"),
		 {P(QT_TRANSLATE_NOOP("Commands", "call"), T::Input), P(kBus, T::Bus), C(QT_TRANSLATE_NOOP("Commands", "mix"), {"minus", "full"}, true)}},
		{"call/format", QT_TRANSLATE_NOOP("Commands", "<call> project|16:9|9:16|4:3|1:1|any [fill|fit]"),
		 QT_TRANSLATE_NOOP("Commands", "Format of a call's guest: asked on his page and kept by the program (fill = crop, fit = bands)"),
		 "call/format 5 16:9 fill", "calls", QT_TRANSLATE_NOOP("Commands", "Guest format"),
		 {P(QT_TRANSLATE_NOOP("Commands", "call"), T::Input), C(QT_TRANSLATE_NOOP("Commands", "format"), {"project", "16:9", "9:16", "4:3", "1:1", "any"}),
		  C(QT_TRANSLATE_NOOP("Commands", "picture"), {"fill", "fit"}, true)}},
		{"call/copylink", QT_TRANSLATE_NOOP("Commands", "<input>"),
		 QT_TRANSLATE_NOOP("Commands", "Copy the guest link of a call to the clipboard"), "call/copylink 5", "calls",
		 QT_TRANSLATE_NOOP("Commands", "Copy guest link"), {P(kInput, T::Input)}},
		{"trigger", QT_TRANSLATE_NOOP("Commands", "<input> onair|onairend|offair|offairend|ended|zero|preview|unpreview|overlayin|overlayout|guestin|guestout|speaker|hand|joined|left"),
		 QT_TRANSLATE_NOOP("Commands", "Run the input triggers of one event now (on air, on air finished, off air, video ended, timer at zero, Preview, overlay, guest, Zoom)"),
		 "trigger 4 onair", "triggers", QT_TRANSLATE_NOOP("Commands", "Run triggers"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "event"), {"onair", "onairend", "offair", "offairend", "ended", "zero", "preview", "unpreview",
										   "overlayin", "overlayout", "guestin", "guestout", "speaker", "hand", "joined", "left"})}},
		{"trigger/global", QT_TRANSLATE_NOOP("Commands", "recordstart|recordstop|streamstart|streamstop"),
		 QT_TRANSLATE_NOOP("Commands", "Run the global triggers of one event now (recording / stream started or stopped)"), "trigger/global recordstart", "triggers",
		 QT_TRANSLATE_NOOP("Commands", "Run global triggers"),
		 {C(QT_TRANSLATE_NOOP("Commands", "event"), {"recordstart", "recordstop", "streamstart", "streamstop"})}},
		{"triggers/global", "", QT_TRANSLATE_NOOP("Commands", "Open the global triggers (recording / stream started or stopped)"), "triggers/global", "triggers",
		 QT_TRANSLATE_NOOP("Commands", "Global triggers window"), {}},
		{"triggers/edit", QT_TRANSLATE_NOOP("Commands", "<input>"), QT_TRANSLATE_NOOP("Commands", "Open the trigger editor of an input"), "triggers/edit 3", "triggers",
		 QT_TRANSLATE_NOOP("Commands", "Trigger editor"), {P(kInput, T::Input)}},
		/* Zoom (zoombridge.hpp, app/zoom_ui.hpp) */
		{"zoom/join", QT_TRANSLATE_NOOP("Commands", "[link or meeting ID] [password]"),
		 QT_TRANSLATE_NOOP("Commands", "Zoom: join the meeting (without a link: the meeting set in the Zoom window, or host it)"),
		 "zoom/join https://zoom.us/j/85012345678?pwd=abc", "zoom", QT_TRANSLATE_NOOP("Commands", "Zoom: join"),
		 {P(QT_TRANSLATE_NOOP("Commands", "link or meeting ID"), T::Text, true), P(QT_TRANSLATE_NOOP("Commands", "password"), T::Text, true)}},
		{"zoom/leave", "", QT_TRANSLATE_NOOP("Commands", "Zoom: leave the meeting"), "zoom/leave", "zoom", QT_TRANSLATE_NOOP("Commands", "Zoom: leave"), {}},
		{"zoom/participant", QT_TRANSLATE_NOOP("Commands", "<input> <name|first|speaker>"),
		 QT_TRANSLATE_NOOP("Commands", "Zoom input: the participant it shows — by name, the first free one, or the active speaker"),
		 "zoom/participant 5 \"Anna Smirnova\"", "zoom", QT_TRANSLATE_NOOP("Commands", "Zoom: participant"),
		 {P(kInput, T::Input), P(QT_TRANSLATE_NOOP("Commands", "participant (name, first, speaker)"), T::Text)}},
		{"zoom/audio", QT_TRANSLATE_NOOP("Commands", "<input> isolated|mixed|none"),
		 QT_TRANSLATE_NOOP("Commands", "Zoom input sound: the participant's own (isolated), the whole meeting (mixed) or none"),
		 "zoom/audio 5 isolated", "zoom", QT_TRANSLATE_NOOP("Commands", "Zoom: sound"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "sound"), {"isolated", "mixed", "none"})}},
		{"zoom/return", QT_TRANSLATE_NOOP("Commands", "program|clean|preview|multiview|none|input <input>"),
		 QT_TRANSLATE_NOOP("Commands", "Zoom return picture: what the meeting sees from MyOBS"), "zoom/return program", "zoom",
		 QT_TRANSLATE_NOOP("Commands", "Zoom: return picture"),
		 {C(QT_TRANSLATE_NOOP("Commands", "picture"), {"program", "clean", "preview", "multiview", "input", "none"}), P(kInput, T::Input, true)}},
		{"zoom/return/audio", QT_TRANSLATE_NOOP("Commands", "<bus|none>"),
		 QT_TRANSLATE_NOOP("Commands", "Zoom return sound: the bus the meeting hears (mix-minus: the Zoom inputs leave that bus)"),
		 "zoom/return/audio A", "zoom", QT_TRANSLATE_NOOP("Commands", "Zoom: return sound"), {P(kBus, T::Bus)}},
		{"zoom/chat", QT_TRANSLATE_NOOP("Commands", "<title input> [message number]"),
		 QT_TRANSLATE_NOOP("Commands", "Zoom chat to a title: the last chat message (or message N) becomes the title's text, its author the second line"),
		 "zoom/chat 4", "zoom", QT_TRANSLATE_NOOP("Commands", "Zoom: chat to title"),
		 {P(kInput, T::Input), N(QT_TRANSLATE_NOOP("Commands", "message number"), T::Number, true, 0, 200, 0)}},
		{"zoom/window", "", QT_TRANSLATE_NOOP("Commands", "Open the Zoom window (meeting, participants, return feed, chat)"), "zoom/window", "zoom",
		 QT_TRANSLATE_NOOP("Commands", "Zoom window"), {}},
		{"timer", QT_TRANSLATE_NOOP("Commands", "<input> start|pause|toggle|reset|set <time>|add <s>"),
		 QT_TRANSLATE_NOOP("Commands", "Timer of a title input: start / pause / reset / set a time (05:00; for «to a time of day» 19:00) / add seconds (−10 takes away)"),
		 "timer 5 add 10", "titles", QT_TRANSLATE_NOOP("Commands", "Timer"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "action"), {"toggle", "start", "pause", "reset", "set", "add"}),
		  P(QT_TRANSLATE_NOOP("Commands", "time or seconds"), T::Text, true)}},
		{"title", QT_TRANSLATE_NOOP("Commands", "<input> in|out|toggle|text <title> [subtitle]"),
		 QT_TRANSLATE_NOOP("Commands", "Title: play its in / out animation, or a new text (changes smoothly on air)"),
		 QT_TRANSLATE_NOOP("Commands", "title 4 text \"Anna Ivanova\" \"Director\""), "titles", QT_TRANSLATE_NOOP("Commands", "Title"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "action"), {"toggle", "in", "out", "text"}),
		  P(QT_TRANSLATE_NOOP("Commands", "title"), T::Text, true), P(QT_TRANSLATE_NOOP("Commands", "subtitle"), T::Text, true)}},
		{"title/set", QT_TRANSLATE_NOOP("Commands", "<input> <field> <text>"),
		 QT_TRANSLATE_NOOP("Commands", "A data field of a title (made in the Title Designer) gets a new text: the field by its name or number from 1; changes smoothly on air"),
		 QT_TRANSLATE_NOOP("Commands", "title/set 4 Name \"Anna Ivanova\""), "titles", QT_TRANSLATE_NOOP("Commands", "Title: field text"),
		 {P(kInput, T::Input), P(QT_TRANSLATE_NOOP("Commands", "field"), T::Text), P(QT_TRANSLATE_NOOP("Commands", "text"), T::Text, true)}},
		{"title/next", QT_TRANSLATE_NOOP("Commands", "<input>"),
		 QT_TRANSLATE_NOOP("Commands", "The next row of a title's data list (names typed in or read from a CSV file): all its fields at once"),
		 "title/next 4", "titles", QT_TRANSLATE_NOOP("Commands", "Title: next row"), {P(kInput, T::Input)}},
		{"title/prev", QT_TRANSLATE_NOOP("Commands", "<input>"),
		 QT_TRANSLATE_NOOP("Commands", "The previous row of a title's data list"), "title/prev 4", "titles",
		 QT_TRANSLATE_NOOP("Commands", "Title: previous row"), {P(kInput, T::Input)}},
		{"title/row", QT_TRANSLATE_NOOP("Commands", "<input> <row from 1|first|last>"),
		 QT_TRANSLATE_NOOP("Commands", "A row of a title's data list by its number"), "title/row 4 3", "titles",
		 QT_TRANSLATE_NOOP("Commands", "Title: data row"), {P(kInput, T::Input), P(QT_TRANSLATE_NOOP("Commands", "row"), T::Text)}},
		{"studio", QT_TRANSLATE_NOOP("Commands", "<input> wide|<screen 1–4>|presenter|next|prev [cut|fast|medium|slow]"),
		 QT_TRANSLATE_NOOP("Commands", "3D studio camera: fly to the wide shot, a screen or the presenter (the speed as vMix's C / F / M / S; medium if not given)"),
		 "studio 5 2 fast", "inputs", QT_TRANSLATE_NOOP("Commands", "3D studio: camera"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "angle"), {"wide", "1", "2", "3", "4", "presenter", "next", "prev"}),
		  C(QT_TRANSLATE_NOOP("Commands", "speed"), {"medium", "fast", "slow", "cut"}, true)}},
		{"layer", QT_TRANSLATE_NOOP("Commands", "<input> <layer 1–10> [on|off|toggle|set <input>|clear]"),
		 QT_TRANSLATE_NOOP("Commands", "A layer of the input (an input shown over its picture): on / off / toggle with the layer's transition, set another input into the layer, clear the layer"),
		 "layer 1 2 toggle", "inputs", QT_TRANSLATE_NOOP("Commands", "Layer"),
		 {P(kInput, T::Input), N(QT_TRANSLATE_NOOP("Commands", "layer"), T::Number, false, 1, 10, 1),
		  C(QT_TRANSLATE_NOOP("Commands", "action"), {"toggle", "on", "off", "set", "clear"}, true),
		  P(QT_TRANSLATE_NOOP("Commands", "input for «set»"), T::Input, true)}},
		{"color", QT_TRANSLATE_NOOP("Commands", "<input> preset <name> | bypass [on|off|toggle] | reset"),
		 QT_TRANSLATE_NOOP("Commands", "Colour correction of the input: apply a saved preset, bypass (the picture before the grade) on / off, or reset"),
		 "color 1 preset Warm", "color", QT_TRANSLATE_NOOP("Commands", "Colour correction"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "action"), {"preset", "bypass", "reset"}),
		  P(QT_TRANSLATE_NOOP("Commands", "preset name, or on / off / toggle for bypass"), T::Text, true)}},
		{"layercolor", QT_TRANSLATE_NOOP("Commands", "<input> <layer 1–10> preset <name> | bypass [on|off|toggle] | reset"),
		 QT_TRANSLATE_NOOP("Commands", "Colour correction of ONE layer of the input (only there; the layer's input elsewhere is not changed): apply a saved preset, bypass on / off, or reset"),
		 "layercolor 1 2 bypass toggle", "color", QT_TRANSLATE_NOOP("Commands", "Layer colour correction"),
		 {P(kInput, T::Input), N(QT_TRANSLATE_NOOP("Commands", "layer"), T::Number, false, 1, 10, 1),
		  C(QT_TRANSLATE_NOOP("Commands", "action"), {"preset", "bypass", "reset"}),
		  P(QT_TRANSLATE_NOOP("Commands", "preset name, or on / off / toggle for bypass"), T::Text, true)}},
		{"key", QT_TRANSLATE_NOOP("Commands", "<input> [on|off|toggle] | preset <name> | remove"),
		 QT_TRANSLATE_NOOP("Commands", "Key of the input (Chroma / Luma Key): on / off / toggle, apply a preset (Green screen, Blue screen, Luma: white background, Luma: black background or your own), remove"),
		 "key 1 toggle", "color", QT_TRANSLATE_NOOP("Commands", "Key"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "action"), {"toggle", "on", "off", "preset", "remove"}, true),
		  P(QT_TRANSLATE_NOOP("Commands", "preset name"), T::Text, true)}},
		{"face", QT_TRANSLATE_NOOP("Commands", "<input> [on|off|toggle] | mask <none|sunglasses|carnival|cat|crown|moustache|medical> | remove"),
		 QT_TRANSLATE_NOOP("Commands", "Face effects of the input (beauty and masks following the faces): on / off / toggle, choose a mask, remove"),
		 "face 1 mask sunglasses", "color", QT_TRANSLATE_NOOP("Commands", "Face"),
		 {P(kInput, T::Input), C(QT_TRANSLATE_NOOP("Commands", "action"), {"toggle", "on", "off", "mask", "remove"}, true),
		  C(QT_TRANSLATE_NOOP("Commands", "mask"), {"none", "sunglasses", "carnival", "cat", "crown", "moustache", "medical"}, true)}},
		{"midi/learn", "", QT_TRANSLATE_NOOP("Commands", "MIDI Learn: click a button or move a fader in MyOBS, then press or move the control on the MIDI controller"),
		 "midi/learn", "general", QT_TRANSLATE_NOOP("Commands", "MIDI Learn"), {}},
		{"midi/monitor", "", QT_TRANSLATE_NOOP("Commands", "MIDI monitor: a window with every incoming MIDI message (for setting up a controller)"),
		 "midi/monitor", "general", QT_TRANSLATE_NOOP("Commands", "MIDI monitor"), {}},
		{"tab", QT_TRANSLATE_NOOP("Commands", "<tab>"), QT_TRANSLATE_NOOP("Commands", "Open an inputs tab (name or number, 0 — «All»)"), QT_TRANSLATE_NOOP("Commands", "tab Cameras"),
		 "general", QT_TRANSLATE_NOOP("Commands", "Inputs tab"), {P(QT_TRANSLATE_NOOP("Commands", "tab"), T::Text)}},
	};
	return list;
}

const CommandDef *FindCommandDef(const std::string &name)
{
	for (const CommandDef &d : CommandCatalog())
		if (d.name == name)
			return &d;
	return nullptr;
}

std::string FormatCommandLine(const std::string &name, const std::vector<std::string> &values)
{
	size_t n = values.size();
	while (n > 0 && values[n - 1].empty())
		n--;
	std::string line = name;
	for (size_t i = 0; i < n; i++) {
		const std::string &v = values[i];
		bool quote = v.empty();
		for (char c : v)
			quote = quote || c == ' ' || c == '\t' || c == '"' || c == '\\';
		if (!quote) {
			line += " " + v;
			continue;
		}
		line += " \"";
		for (char c : v) {
			if (c == '"' || c == '\\')
				line += '\\';
			line += c;
		}
		line += "\"";
	}
	return line;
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
	observers_.clear();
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

int CommandBus::AddObserver(Listener listener)
{
	std::lock_guard<std::mutex> lock(mutex_);
	const int id = nextObserver_++;
	observers_[id] = std::move(listener);
	return id;
}

void CommandBus::RemoveObserver(int id)
{
	std::lock_guard<std::mutex> lock(mutex_);
	observers_.erase(id);
}

bool CommandBus::Run(const std::string &name, const CommandArgs &args)
{
	Handler h;
	Listener l;
	std::vector<Listener> more;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		auto it = handlers_.find(name);
		if (it != handlers_.end())
			h = it->second;
		l = listener_;
		for (auto &[id, o] : observers_)
			more.push_back(o);
	}
	const bool ok = h ? h(args) : false;
	if (l)
		l(name, args, ok);
	for (const Listener &o : more)
		o(name, args, ok);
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
