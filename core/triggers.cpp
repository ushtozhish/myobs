// MyOBS triggers: command actions, event words, project JSON (no Qt: the program and the tests share it).
#include "triggers.hpp"

#include "audiobus.hpp"
#include "commands.hpp"
#include "layers.hpp"
#include "program.hpp"
#include "projectdata.hpp"
#include "switcher.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <utility>

namespace myobs {

namespace {

struct EventWord {
	TriggerEvent event;
	const char *word;
};
const EventWord kWords[] = {
	{TriggerEvent::OnAir, "onair"},           {TriggerEvent::OffAir, "offair"},
	{TriggerEvent::VideoEnded, "ended"},      {TriggerEvent::TimerZero, "zero"},
	{TriggerEvent::ZoomSpeaker, "speaker"},   {TriggerEvent::ZoomHand, "hand"},
	{TriggerEvent::ZoomJoined, "joined"},     {TriggerEvent::ZoomLeft, "left"},
	{TriggerEvent::OnAirEnd, "onairend"},     {TriggerEvent::OffAirEnd, "offairend"},
	{TriggerEvent::PreviewIn, "preview"},     {TriggerEvent::PreviewOut, "unpreview"},
	{TriggerEvent::GuestJoined, "guestin"},   {TriggerEvent::GuestLeft, "guestout"},
	{TriggerEvent::OverlayIn, "overlayin"},   {TriggerEvent::OverlayOut, "overlayout"},
	{TriggerEvent::RecordStarted, "recordstart"}, {TriggerEvent::RecordStopped, "recordstop"},
	{TriggerEvent::StreamStarted, "streamstart"}, {TriggerEvent::StreamStopped, "streamstop"},
	{TriggerEvent::TitleIn, "titlein"},       {TriggerEvent::TitleOut, "titleout"},
};

/* ---- a small JSON reader (the project's values) ---- */

struct Json {
	enum class T { Null, Bool, Num, Str, Arr, Obj } t = T::Null;
	bool b = false;
	double n = 0.0;
	std::string s;
	std::vector<Json> a;
	std::vector<std::pair<std::string, Json>> o;

	const Json *Get(const char *key) const
	{
		for (const auto &kv : o)
			if (kv.first == key)
				return &kv.second;
		return nullptr;
	}
	double Num(const char *key, double def) const
	{
		const Json *v = Get(key);
		return v && v->t == T::Num ? v->n : v && v->t == T::Bool ? (v->b ? 1.0 : 0.0) : def;
	}
	int Int(const char *key, int def) const { return (int)std::lround(Num(key, def)); }
	bool Bool(const char *key, bool def) const
	{
		const Json *v = Get(key);
		return v && v->t == T::Bool ? v->b : v && v->t == T::Num ? v->n != 0.0 : def;
	}
	std::string Str(const char *key) const
	{
		const Json *v = Get(key);
		return v && v->t == T::Str ? v->s : std::string();
	}
};

struct Parser {
	const char *p, *end;
	bool ok = true;

	void Ws()
	{
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
			p++;
	}
	static void PutUtf8(std::string &out, unsigned cp)
	{
		if (cp < 0x80) {
			out += (char)cp;
		} else if (cp < 0x800) {
			out += (char)(0xC0 | (cp >> 6));
			out += (char)(0x80 | (cp & 0x3F));
		} else if (cp < 0x10000) {
			out += (char)(0xE0 | (cp >> 12));
			out += (char)(0x80 | ((cp >> 6) & 0x3F));
			out += (char)(0x80 | (cp & 0x3F));
		} else {
			out += (char)(0xF0 | (cp >> 18));
			out += (char)(0x80 | ((cp >> 12) & 0x3F));
			out += (char)(0x80 | ((cp >> 6) & 0x3F));
			out += (char)(0x80 | (cp & 0x3F));
		}
	}
	unsigned Hex4()
	{
		if (end - p < 4) {
			ok = false;
			return 0;
		}
		unsigned v = 0;
		for (int i = 0; i < 4; i++) {
			const char c = *p++;
			v <<= 4;
			if (c >= '0' && c <= '9')
				v |= (unsigned)(c - '0');
			else if (c >= 'a' && c <= 'f')
				v |= (unsigned)(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F')
				v |= (unsigned)(c - 'A' + 10);
			else
				ok = false;
		}
		return v;
	}
	std::string String()
	{
		std::string out;
		p++; /* " */
		while (p < end && *p != '"') {
			if (*p != '\\') {
				out += *p++;
				continue;
			}
			if (++p >= end)
				break;
			const char c = *p++;
			switch (c) {
			case 'n': out += '\n'; break;
			case 't': out += '\t'; break;
			case 'r': out += '\r'; break;
			case 'b': out += '\b'; break;
			case 'f': out += '\f'; break;
			case 'u': {
				unsigned cp = Hex4();
				if (cp >= 0xD800 && cp < 0xDC00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
					p += 2;
					const unsigned lo = Hex4();
					cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
				}
				PutUtf8(out, cp);
				break;
			}
			default: out += c; break;
			}
		}
		if (p < end)
			p++;
		else
			ok = false;
		return out;
	}
	Json Value(int depth = 0)
	{
		Json v;
		Ws();
		if (p >= end || depth > 64) {
			ok = false;
			return v;
		}
		if (*p == '{') {
			v.t = Json::T::Obj;
			p++;
			Ws();
			while (ok && p < end && *p != '}') {
				Ws();
				if (p >= end || *p != '"') {
					ok = false;
					break;
				}
				std::string key = String();
				Ws();
				if (p >= end || *p != ':') {
					ok = false;
					break;
				}
				p++;
				v.o.emplace_back(std::move(key), Value(depth + 1));
				Ws();
				if (p < end && *p == ',')
					p++;
				Ws();
			}
			if (p < end)
				p++;
		} else if (*p == '[') {
			v.t = Json::T::Arr;
			p++;
			Ws();
			while (ok && p < end && *p != ']') {
				v.a.push_back(Value(depth + 1));
				Ws();
				if (p < end && *p == ',')
					p++;
				Ws();
			}
			if (p < end)
				p++;
		} else if (*p == '"') {
			v.t = Json::T::Str;
			v.s = String();
		} else if (!std::strncmp(p, "true", std::min<size_t>(4, end - p)) && end - p >= 4) {
			v.t = Json::T::Bool;
			v.b = true;
			p += 4;
		} else if (end - p >= 5 && !std::strncmp(p, "false", 5)) {
			v.t = Json::T::Bool;
			p += 5;
		} else if (end - p >= 4 && !std::strncmp(p, "null", 4)) {
			p += 4;
		} else {
			std::string num;
			while (p < end && (std::strchr("+-.eE", *p) || (*p >= '0' && *p <= '9')))
				num += *p++;
			if (num.empty()) {
				ok = false;
				return v;
			}
			v.t = Json::T::Num;
			v.n = std::strtod(num.c_str(), nullptr);
		}
		return v;
	}
};

std::string Num(double v)
{
	char buf[64];
	if (!std::isfinite(v))
		v = 0.0;
	if (std::fabs(v - std::round(v)) < 1e-12 && std::fabs(v) < 1e15)
		std::snprintf(buf, sizeof(buf), "%.0f", v);
	else
		std::snprintf(buf, sizeof(buf), "%.10g", v);
	return buf;
}

int IndexIn(const std::vector<obs_source_t *> &inputs, obs_source_t *s)
{
	if (!s)
		return -1;
	for (size_t i = 0; i < inputs.size(); i++)
		if (inputs[i] == s)
			return (int)i;
	return -1;
}

} // namespace

const char *TriggerEventWord(TriggerEvent e)
{
	for (const EventWord &w : kWords)
		if (w.event == e)
			return w.word;
	return "";
}

bool TriggerEventFromWord(const std::string &word, TriggerEvent &out)
{
	std::string w;
	for (char c : word)
		w += (char)std::tolower((unsigned char)c);
	if (w == "on") {
		out = TriggerEvent::OnAir;
		return true;
	}
	if (w == "off") {
		out = TriggerEvent::OffAir;
		return true;
	}
	for (const EventWord &x : kWords)
		if (w == x.word) {
			out = x.event;
			return true;
		}
	return false;
}

std::string ActionCommandLine(const TriggerAction &a, const std::function<int(obs_source_t *)> &indexOf, int selfIndex)
{
	if (a.command.empty())
		return {};
	std::vector<std::string> values = a.values;
	for (size_t i = 0; i < values.size(); i++) {
		obs_source_t *in = i < a.valueInputs.size() ? a.valueInputs[i] : nullptr;
		if (in) {
			const int index = indexOf ? indexOf(in) : -1;
			if (index < 0)
				return {}; /* the input is gone */
			values[i] = std::to_string(index + 1);
		} else if (values[i] == kSelfInput) {
			if (selfIndex < 0)
				return {}; /* a global trigger has no input of its own */
			values[i] = std::to_string(selfIndex + 1);
		}
	}
	return FormatCommandLine(a.command, values);
}

std::string ActionSummary(const TriggerAction &a)
{
	using K = TriggerAction::Kind;
	switch (a.kind) {
	case K::Command: {
		std::vector<std::string> values = a.values;
		for (std::string &v : values)
			if (v == kSelfInput)
				v = "self";
		return FormatCommandLine(a.command, values);
	}
	case K::Volume: return "volume";
	case K::GoOnAir: return "go on air";
	case K::ShowScreen: return "screen";
	case K::Overlay: return "overlay";
	case K::Record: return "record";
	case K::SendToGuest: return "send to guest";
	case K::Route: return "route";
	case K::Layer: return "layer";
	case K::OverlaysOff: return "overlays off";
	}
	return {};
}

std::string TriggersToJson(const std::vector<Trigger> &triggers, const std::vector<obs_source_t *> &inputs)
{
	std::string out = "[";
	for (size_t t = 0; t < triggers.size(); t++) {
		const Trigger &tr = triggers[t];
		if (t)
			out += ",";
		out += "{\"event\":" + Num((int)tr.event) + ",\"seconds\":" + Num(tr.seconds) + ",\"chain\":" + (tr.chain ? "true" : "false") +
		       ",\"actions\":[";
		for (size_t k = 0; k < tr.actions.size(); k++) {
			const TriggerAction &a = tr.actions[k];
			if (k)
				out += ",";
			out += "{\"kind\":" + Num((int)a.kind);
			out += ",\"enabled\":" + std::string(a.enabled ? "true" : "false");
			out += ",\"target\":" + Num(a.target ? IndexIn(inputs, a.target) : -1);
			out += ",\"level\":" + Num((int)a.level);
			out += ",\"db\":" + Num(a.db);
			out += ",\"fromSilence\":" + std::string(a.fromSilence ? "true" : "false");
			out += ",\"ramp\":" + Num(a.rampSec);
			out += ",\"delay\":" + Num(a.delaySec);
			out += ",\"transitionMs\":" + Num(a.transitionMs);
			out += ",\"screen\":" + JsonQuote(a.screen);
			out += ",\"overlayChannel\":" + Num(a.overlayChannel);
			out += ",\"overlayShow\":" + std::string(a.overlayShow ? "true" : "false");
			out += ",\"recordOp\":" + Num((int)a.recordOp);
			out += ",\"airTransition\":" + Num((int)a.airTransition);
			out += ",\"guestVideo\":" + Num((int)a.guestVideo);
			out += ",\"guestInput\":" + Num(a.guestInput ? IndexIn(inputs, a.guestInput) : -1);
			out += ",\"guestBus\":" + Num(a.guestBus);
			out += ",\"bus\":" + Num(a.bus);
			out += ",\"routeOn\":" + std::string(a.routeOn ? "true" : "false");
			out += ",\"layer\":" + Num(a.layer);
			out += ",\"layerOp\":" + Num((int)a.layerOp);
			out += ",\"overlayMask\":" + Num(a.overlayMask);
			if (a.kind == TriggerAction::Kind::Command) {
				out += ",\"command\":" + JsonQuote(a.command) + ",\"values\":[";
				for (size_t i = 0; i < a.values.size(); i++)
					out += (i ? "," : "") + JsonQuote(a.values[i]);
				out += "],\"valueInputs\":[";
				for (size_t i = 0; i < a.values.size(); i++) {
					obs_source_t *in = i < a.valueInputs.size() ? a.valueInputs[i] : nullptr;
					out += (i ? "," : "") + Num(in ? IndexIn(inputs, in) : -1);
				}
				out += "]";
			}
			out += "}";
		}
		out += "]}";
	}
	out += "]";
	return out;
}

std::vector<Trigger> TriggersFromJson(const std::string &json, const std::vector<obs_source_t *> &inputs)
{
	std::vector<Trigger> out;
	Parser parser{json.data(), json.data() + json.size()};
	const Json root = parser.Value();
	if (root.t != Json::T::Arr)
		return out;
	auto inputAt = [&inputs](int i) -> obs_source_t * { return i >= 0 && i < (int)inputs.size() ? inputs[i] : nullptr; };
	using A = TriggerAction;
	for (const Json &t : root.a) {
		if (t.t != Json::T::Obj)
			continue;
		Trigger trig;
		trig.event = (TriggerEvent)std::clamp(t.Int("event", 0), 0, kTriggerEvents - 1);
		trig.seconds = std::max(1, t.Int("seconds", 10));
		trig.chain = t.Bool("chain", false);
		const Json *actions = t.Get("actions");
		if (actions)
			for (const Json &o : actions->a) {
				if (o.t != Json::T::Obj)
					continue;
				A a;
				a.kind = (A::Kind)std::clamp(o.Int("kind", 0), 0, (int)A::Kind::OverlaysOff);
				a.enabled = o.Bool("enabled", true);
				const int target = o.Int("target", -1);
				a.target = inputAt(target);
				if (target >= 0 && !a.target)
					continue; /* the target input is gone */
				a.level = (A::Level)std::clamp(o.Int("level", 0), 0, 2);
				a.db = o.Num("db", 0.0);
				a.fromSilence = o.Bool("fromSilence", false);
				a.rampSec = o.Num("ramp", 1.0);
				a.delaySec = std::max(0.0, o.Num("delay", 0.0));
				a.transitionMs = (uint32_t)std::max(0, o.Int("transitionMs", 0));
				a.screen = o.Str("screen");
				a.overlayChannel = std::clamp(o.Int("overlayChannel", 0), 0, kOverlayChannels - 1);
				a.overlayShow = o.Bool("overlayShow", true);
				a.recordOp = (A::RecordOp)std::clamp(o.Int("recordOp", 0), 0, 3);
				a.airTransition = (A::AirTransition)std::clamp(o.Int("airTransition", 0), 0, 6);
				a.guestVideo = (ReturnVideo)std::clamp(o.Int("guestVideo", 0), 0, 5);
				a.guestInput = inputAt(o.Int("guestInput", -1));
				a.guestBus = std::clamp(o.Int("guestBus", kGuestBusKeep), kGuestBusNone, kMaxBuses - 1);
				a.bus = std::clamp(o.Int("bus", 0), 0, kMaxBuses - 1);
				a.routeOn = o.Bool("routeOn", true);
				a.layer = std::clamp(o.Int("layer", 0), 0, kMaxLayers - 1);
				a.layerOp = (A::LayerOp)std::clamp(o.Int("layerOp", 2), 0, 2);
				a.overlayMask = (uint32_t)std::clamp(o.Int("overlayMask", 0xF), 0, 0xF);
				if (a.kind == A::Kind::SendToGuest && a.guestVideo == ReturnVideo::Input && !a.guestInput)
					a.guestVideo = ReturnVideo::None; /* the input sent to the guest is gone */
				if (a.kind == A::Kind::Command) {
					a.command = o.Str("command");
					const Json *values = o.Get("values");
					const Json *refs = o.Get("valueInputs");
					bool gone = a.command.empty();
					if (values)
						for (size_t i = 0; i < values->a.size(); i++) {
							a.values.push_back(values->a[i].t == Json::T::Str ? values->a[i].s : Num(values->a[i].n));
							const int ref = refs && i < refs->a.size() && refs->a[i].t == Json::T::Num ? (int)refs->a[i].n : -1;
							a.valueInputs.push_back(inputAt(ref));
							gone = gone || (ref >= 0 && !a.valueInputs.back());
						}
					if (gone)
						continue; /* an input of the command is gone */
				} else if (a.kind == A::Kind::Record) {
					/* «Запись» of older versions: now the command (the same the button runs) */
					a.kind = A::Kind::Command;
					switch (a.recordOp) {
					case A::RecordOp::ProgramStart: a.command = "record/start"; break;
					case A::RecordOp::ProgramStop: a.command = "record/stop"; break;
					case A::RecordOp::InputStart:
					case A::RecordOp::InputStop:
						a.command = "record/input";
						a.values = {a.target ? std::string("1") : std::string(kSelfInput),
							    a.recordOp == A::RecordOp::InputStart ? "on" : "off"};
						a.valueInputs = {a.target, nullptr};
						break;
					}
					a.target = nullptr;
				}
				trig.actions.push_back(std::move(a));
			}
		out.push_back(std::move(trig));
	}
	return out;
}

/* ---- off-air playback commands (category «Клипы»; the program and the tests) ---- */

namespace {

int FindMediaInput(Switcher *sw, const CommandArgs &a, size_t i)
{
	if (i >= a.size())
		return sw->Preview();
	if (a[i].isNumber)
		return (int)std::lround(a[i].number) - 1;
	const std::string &t = a[i].text;
	if (t == "preview")
		return sw->Preview();
	if (t == "program")
		return sw->Program();
	for (int k = 0; k < sw->InputCount(); k++)
		if (sw->InputName(k) == t)
			return k;
	char *end = nullptr;
	const long n = std::strtol(t.c_str(), &end, 10);
	return end != t.c_str() && *end == 0 ? (int)n - 1 : -1;
}

} // namespace

void RegisterMediaCommands(Switcher *sw)
{
	CommandBus &bus = Commands();
	const std::pair<const char *, Switcher::MediaOp> ops[] = {
		{"media/play", Switcher::MediaOp::Play},
		{"media/pause", Switcher::MediaOp::Pause},
		{"media/stop", Switcher::MediaOp::Stop},
		{"media/restart", Switcher::MediaOp::Restart},
		{"media/toggle", Switcher::MediaOp::Toggle},
	};
	for (const auto &[name, op] : ops) {
		const Switcher::MediaOp o = op;
		bus.Register(name, [sw, o](const CommandArgs &a) { return sw->PlayOffAir(FindMediaInput(sw, a, 0), o); });
	}
	/* overlay/off [all|1..4]: the channels go out with their own transitions */
	bus.Register("overlay/off", [sw](const CommandArgs &a) {
		const std::string w = ArgText(a, 0, "all");
		if (w == "all" || w.empty()) {
			for (int ch = 0; ch < kOverlayChannels; ch++)
				sw->OverlayHide(ch);
			return true;
		}
		const int ch = ArgInt(a, 0, 0) - 1;
		if (ch < 0 || ch >= kOverlayChannels)
			return false;
		sw->OverlayHide(ch);
		return true;
	});
}

} // namespace myobs
