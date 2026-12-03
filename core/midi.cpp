#include "midi.hpp"

#include "audiobus.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace myobs::midi {

// ---- parser ----

int ShortLength(uint8_t status)
{
	if (status >= 0xF8)
		return 1; /* real time */
	if (status < 0x80)
		return 0;
	switch (status & 0xF0) {
	case 0xC0:
	case 0xD0:
		return 2;
	case 0xF0:
		return status == 0xF1 || status == 0xF3 ? 2 : status == 0xF2 ? 3 : status == 0xF6 ? 1 : 0;
	default:
		return 3;
	}
}

void Parser::Reset()
{
	status_ = 0;
	have_ = 0;
	skip_ = 0;
	sysex_ = false;
}

void Parser::Feed(const uint8_t *data, size_t size, std::vector<Message> &out)
{
	for (size_t i = 0; i < size; i++) {
		const uint8_t b = data[i];
		if (b >= 0xF8)
			continue; /* clock, start / stop, active sensing, reset: ignored, running status kept */
		if (b == 0xF0) {
			sysex_ = true;
			status_ = 0;
			continue;
		}
		if (b == 0xF7) {
			sysex_ = false;
			continue;
		}
		if (b >= 0xF1) { /* system common: its data is dropped, running status cleared */
			sysex_ = false;
			status_ = 0;
			have_ = 0;
			skip_ = ShortLength(b) - 1;
			if (skip_ < 0)
				skip_ = 0;
			continue;
		}
		if (b & 0x80) {
			sysex_ = false;
			status_ = b;
			have_ = 0;
			skip_ = 0;
			continue;
		}
		if (sysex_)
			continue;
		if (skip_ > 0) {
			skip_--;
			continue;
		}
		if (!status_)
			continue;
		data_[have_++] = b;
		const int need = ShortLength(status_) - 1;
		if (have_ < need)
			continue;
		have_ = 0;
		Message m;
		m.channel = status_ & 0x0F;
		switch (status_ & 0xF0) {
		case 0x80:
			m.type = Type::NoteOff;
			m.number = data_[0];
			m.value = data_[1];
			break;
		case 0x90:
			m.type = Type::NoteOn;
			m.number = data_[0];
			m.value = data_[1];
			break;
		case 0xB0:
			m.type = Type::CC;
			m.number = data_[0];
			m.value = data_[1];
			break;
		case 0xC0:
			m.type = Type::Program;
			m.number = data_[0];
			m.value = 127;
			break;
		case 0xE0:
			m.type = Type::PitchBend;
			m.value = data_[0] | (data_[1] << 7);
			break;
		default: /* aftertouch: not used */
			continue;
		}
		out.push_back(m);
	}
}

std::vector<uint8_t> Encode(const Message &m)
{
	const uint8_t ch = (uint8_t)(std::clamp(m.channel, 0, 15));
	const uint8_t n = (uint8_t)std::clamp(m.number, 0, 127);
	switch (m.type) {
	case Type::NoteOn:
		return {(uint8_t)(0x90 | ch), n, (uint8_t)std::clamp(m.value, 0, 127)};
	case Type::NoteOff:
		return {(uint8_t)(0x80 | ch), n, (uint8_t)std::clamp(m.value, 0, 127)};
	case Type::CC:
		return {(uint8_t)(0xB0 | ch), n, (uint8_t)std::clamp(m.value, 0, 127)};
	case Type::Program:
		return {(uint8_t)(0xC0 | ch), n};
	case Type::PitchBend: {
		const int v = std::clamp(m.value, 0, 16383);
		return {(uint8_t)(0xE0 | ch), (uint8_t)(v & 0x7F), (uint8_t)(v >> 7)};
	}
	default:
		return {};
	}
}

// ---- bindings ----

bool Binding::Matches(const std::string &dev, const Message &m) const
{
	if (!device.empty() && device != dev)
		return false;
	if (channel >= 0 && channel != m.channel)
		return false;
	switch (type) {
	case Type::NoteOn:
	case Type::NoteOff:
		return (m.type == Type::NoteOn || m.type == Type::NoteOff) && m.number == number;
	case Type::CC:
		return m.type == Type::CC && m.number == number;
	case Type::Program:
		return m.type == Type::Program && m.number == number;
	case Type::PitchBend:
		return m.type == Type::PitchBend;
	default:
		return false;
	}
}

bool Binding::SameControl(const Binding &o) const
{
	auto kind = [](Type t) { return t == Type::NoteOff ? Type::NoteOn : t; };
	return device == o.device && kind(type) == kind(o.type) && channel == o.channel &&
	       (type == Type::PitchBend || number == o.number);
}

bool IsRelative(Mode m)
{
	return m == Mode::RelTwos || m == Mode::RelOffset || m == Mode::RelSign;
}

int RelativeDelta(Mode m, int v)
{
	v &= 0x7F;
	switch (m) {
	case Mode::RelTwos:
		return v < 64 ? v : v - 128;
	case Mode::RelOffset:
		return v - 64;
	case Mode::RelSign:
		return v & 0x40 ? -(v & 0x3F) : (v & 0x3F);
	default:
		return 0;
	}
}

double Normalized(const Message &m)
{
	if (m.type == Type::PitchBend)
		return std::clamp(m.value / 16383.0, 0.0, 1.0);
	if (m.type == Type::Program)
		return std::clamp(m.number / 127.0, 0.0, 1.0);
	return std::clamp(m.value / 127.0, 0.0, 1.0);
}

namespace {
const CommandParam *ValueParamDef(const Binding &b)
{
	std::string name;
	CommandArgs args;
	if (b.valueParam < 0 || !CommandBus::Parse(b.line, name, args))
		return nullptr;
	const CommandDef *d = FindCommandDef(name);
	return d && b.valueParam < (int)d->params.size() ? &d->params[b.valueParam] : nullptr;
}

std::string Num(double v, bool whole)
{
	char buf[64];
	if (whole)
		std::snprintf(buf, sizeof(buf), "%lld", (long long)std::llround(v));
	else
		std::snprintf(buf, sizeof(buf), "%.4f", v); /* 14-bit pitch bend keeps its steps */
	std::string s = buf;
	if (!whole && s.find('.') != std::string::npos) {
		while (!s.empty() && s.back() == '0')
			s.pop_back();
		if (!s.empty() && s.back() == '.')
			s.pop_back();
	}
	return s == "-0" ? "0" : s;
}
} // namespace

void ValueRange(const Binding &b, double &lo, double &hi)
{
	if (b.min != b.max) {
		lo = b.min;
		hi = b.max;
		return;
	}
	const CommandParam *p = ValueParamDef(b);
	if (p && p->min != p->max) {
		lo = p->min;
		hi = p->max;
		return;
	}
	lo = 0.0;
	hi = 1.0;
}

double ToValue(const Binding &b, double norm)
{
	norm = std::clamp(norm, 0.0, 1.0);
	if (b.taper)
		return FaderDbFromPos(norm);
	double lo, hi;
	ValueRange(b, lo, hi);
	return lo + (hi - lo) * norm;
}

double ToNorm(const Binding &b, double value)
{
	if (b.taper)
		return std::isinf(value) && value < 0 ? 0.0 : FaderPosFromDb(value);
	double lo, hi;
	ValueRange(b, lo, hi);
	return hi != lo ? std::clamp((value - lo) / (hi - lo), 0.0, 1.0) : 0.0;
}

std::string LineWithValue(const Binding &b, double value)
{
	std::string name;
	CommandArgs args;
	if (!CommandBus::Parse(b.line, name, args) || b.valueParam < 0)
		return b.line;
	const CommandDef *d = FindCommandDef(name);
	std::vector<std::string> values;
	for (const CommandArg &a : args)
		values.push_back(a.text);
	while ((int)values.size() <= b.valueParam) {
		const size_t i = values.size();
		const CommandParam *p = d && i < d->params.size() ? &d->params[i] : nullptr;
		values.push_back(p ? (p->type == CommandParamType::OnOff ? "toggle" : !p->choices.empty() ? p->choices[0] : Num(p->def, false)) : "0");
	}
	const CommandParam *p = d && b.valueParam < (int)d->params.size() ? &d->params[b.valueParam] : nullptr;
	const bool whole = p && (p->type == CommandParamType::Ms || p->type == CommandParamType::Channel ||
				 p->type == CommandParamType::Screen || StepCommand(b.line));
	values[b.valueParam] = Num(value, whole);
	return FormatCommandLine(name, values);
}

std::string LineWithState(const std::string &line, bool on, bool *hasState)
{
	std::string name;
	CommandArgs args;
	if (hasState)
		*hasState = false;
	if (!CommandBus::Parse(line, name, args))
		return line;
	const CommandDef *d = FindCommandDef(name);
	if (!d)
		return line;
	for (size_t i = 0; i < d->params.size(); i++) {
		const CommandParam &p = d->params[i];
		const bool onOff = p.type == CommandParamType::OnOff ||
				   (p.type == CommandParamType::Choice && std::count(p.choices.begin(), p.choices.end(), "on") &&
				    std::count(p.choices.begin(), p.choices.end(), "off"));
		if (!onOff)
			continue;
		std::vector<std::string> values;
		for (const CommandArg &a : args)
			values.push_back(a.text);
		/* the parameters before it must be given (an input): otherwise the line cannot carry the word */
		if (values.size() < i)
			return line;
		values.resize(std::max(values.size(), i + 1));
		values[i] = on ? "on" : "off";
		if (hasState)
			*hasState = true;
		return FormatCommandLine(name, values);
	}
	return line;
}

bool StepCommand(const std::string &line)
{
	return line.rfind("clip/step", 0) == 0;
}

Binding Suggest(const std::string &line, int valueParam, Type type)
{
	Binding b;
	b.type = type;
	b.line = line;
	b.valueParam = valueParam;
	std::string name;
	CommandArgs args;
	CommandBus::Parse(line, name, args);
	if (valueParam < 0) {
		b.mode = Mode::Trigger;
		bool st = false;
		LineWithState(line, true, &st);
		/* a command with on / off (audio, automix, solo...): a button toggles it, its LED shows it */
		if (st)
			b.mode = Mode::Toggle;
		return b;
	}
	b.mode = Mode::Takeover;
	const CommandDef *d = FindCommandDef(name);
	const CommandParam *p = d && valueParam < (int)d->params.size() ? &d->params[valueParam] : nullptr;
	if (p && p->type == CommandParamType::Db) {
		if (name == "gain" || name == "bus/gain") { /* every gain: up to +40 dB, the middle = 0 dB */
			b.min = -40.0;
			b.max = 40.0;
		} else {
			b.taper = true;
		}
	}
	if (name == "clip/step") {
		b.mode = Mode::RelTwos;
		b.feedback = false;
	}
	return b;
}

// ---- engine ----

void Engine::SetBindings(std::vector<Binding> b)
{
	bindings_ = std::move(b);
	rt_.assign(bindings_.size(), Runtime());
	sent_.clear();
}

bool Engine::Run(const std::string &line) const
{
	return host_.run ? host_.run(line) : Commands().RunLine(line);
}

std::optional<double> Engine::State(const Binding &b) const
{
	if (!host_.state)
		return std::nullopt;
	std::string name;
	CommandArgs args;
	if (!CommandBus::Parse(b.line, name, args))
		return std::nullopt;
	return host_.state(name, args, b.valueParam);
}

int Engine::Handle(const std::string &device, const Message &m, uint64_t nowMs)
{
	if (onMessage)
		onMessage(device, m);
	if (learning || m.type == Type::None)
		return 0;
	int acted = 0;
	for (size_t i = 0; i < bindings_.size(); i++) {
		const Binding &b = bindings_[i];
		if (!b.Matches(device, m))
			continue;
		acted++;
		rt_[i].touched = nowMs;
		if (b.Continuous()) {
			Move(i, m, nowMs);
			continue;
		}
		bool down = false;
		switch (m.type) {
		case Type::NoteOn:
			down = m.value > 0;
			break;
		case Type::NoteOff:
			down = false;
			break;
		case Type::Program:
			down = true;
			break;
		case Type::PitchBend:
			down = m.value > 8192 + 2048;
			break;
		default:
			down = m.value >= 64;
			break;
		}
		if (m.type == Type::Program) {
			Press(i, true);
			rt_[i].pressed = false;
			continue;
		}
		if (down == rt_[i].pressed)
			continue; /* a CC button sends its value again: only the edges count */
		Press(i, down);
	}
	return acted;
}

void Engine::Press(size_t i, bool down)
{
	const Binding &b = bindings_[i];
	Runtime &r = rt_[i];
	r.pressed = down;
	switch (b.mode) {
	case Mode::Toggle: {
		if (!down)
			return;
		const std::optional<double> st = State(b);
		const bool on = st ? *st >= 0.5 && *st < 1.5 : r.toggled;
		bool has = false;
		const std::string line = LineWithState(b.line, !on, &has);
		Run(line);
		r.toggled = !on;
		return;
	}
	case Mode::Momentary: {
		bool has = false;
		const std::string line = LineWithState(b.line, down, &has);
		if (down || has)
			Run(line);
		r.toggled = down;
		return;
	}
	default:
		if (down)
			Run(b.line);
		return;
	}
}

void Engine::Move(size_t i, const Message &m, uint64_t)
{
	const Binding &b = bindings_[i];
	Runtime &r = rt_[i];
	if (IsRelative(b.mode)) {
		const int delta = m.type == Type::CC ? RelativeDelta(b.mode, m.value) : 0;
		if (!delta)
			return;
		if (StepCommand(b.line)) { /* jog: the steps themselves */
			Run(LineWithValue(b, delta * std::max(1.0, std::round(b.sensitivity))));
			return;
		}
		const std::optional<double> st = State(b);
		double base = st ? ToNorm(b, *st) : r.value >= 0.0 ? r.value : ToNorm(b, 0.0);
		/* the program has not moved it since: continue from where this control left it (taper rounding) */
		if (r.value >= 0.0 && r.lastSent >= 0.0 && std::fabs(base - r.lastSent) < 0.01)
			base = r.value;
		const double norm = std::clamp(base + delta * std::max(0.05, b.sensitivity) / 127.0, 0.0, 1.0);
		r.value = norm;
		r.lastSent = norm;
		Run(LineWithValue(b, ToValue(b, norm)));
		return;
	}
	const double v = Normalized(m);
	if (b.mode == Mode::Takeover) {
		const std::optional<double> st = State(b);
		if (st) {
			const double cur = ToNorm(b, *st);
			/* moved by something else (mouse, trigger, another control): pick it up again */
			if (r.picked && r.lastSent >= 0.0 && std::fabs(cur - r.lastSent) > 0.02)
				r.picked = false;
			if (!r.picked) {
				const bool near = std::fabs(v - cur) <= 0.03;
				const bool crossed = r.lastHw >= 0.0 && (r.lastHw - cur) * (v - cur) <= 0.0;
				r.lastHw = v;
				if (!near && !crossed)
					return; /* not yet: no jump */
				r.picked = true;
			}
		}
	}
	r.lastHw = v;
	r.lastSent = v;
	r.value = v;
	Run(LineWithValue(b, ToValue(b, v)));
}

void Engine::ResetFeedback(const std::string &device)
{
	if (device.empty()) {
		sent_.clear();
		return;
	}
	for (auto it = sent_.begin(); it != sent_.end();)
		if (it->first.compare(0, device.size() + 1, device + "|") == 0)
			it = sent_.erase(it);
		else
			++it;
}

void Engine::UpdateFeedback(uint64_t nowMs)
{
	for (size_t i = 0; i < bindings_.size(); i++) {
		const Binding &b = bindings_[i];
		if (!b.feedback || b.type == Type::Program || b.type == Type::None)
			continue;
		int out = -1;
		if (b.Continuous()) {
			if (StepCommand(b.line))
				continue;
			const std::optional<double> st = State(b);
			if (!st)
				continue;
			const double norm = ToNorm(b, *st);
			out = b.type == Type::PitchBend ? (int)std::lround(norm * 16383.0)
							: (int)std::lround(b.feedbackLo + norm * (b.feedbackHi - b.feedbackLo));
		} else {
			const std::optional<double> st = State(b);
			int lamp = -1;
			if (st)
				lamp = (int)std::lround(*st);
			else if (b.mode == Mode::Toggle || b.mode == Mode::Momentary)
				lamp = rt_[i].toggled ? 1 : 0;
			if (lamp < 0)
				continue;
			out = lamp == 1 ? b.onValue : lamp == 2 ? b.previewValue : b.offValue;
		}
		const int ch = b.feedbackChannel >= 0 ? b.feedbackChannel : b.channel >= 0 ? b.channel : 0;
		Message m;
		m.type = b.type == Type::NoteOff ? Type::NoteOn : b.type;
		m.channel = ch;
		m.number = b.feedbackNumber >= 0 ? b.feedbackNumber : b.number;
		m.value = out;
		const std::string key = b.device + "|" + std::to_string((int)m.type) + "|" + std::to_string(ch) + "|" +
					(m.type == Type::PitchBend ? std::string("0") : std::to_string(m.number));
		auto it = sent_.find(key);
		/* a control just moved by hand: its own value is not sent back (motor faders would fight the hand) */
		if (b.Continuous() && rt_[i].touched && nowMs - rt_[i].touched < kEchoMs) {
			sent_[key] = out;
			continue;
		}
		if (it != sent_.end() && it->second == out)
			continue;
		sent_[key] = out;
		if (b.Continuous() && b.mode == Mode::Takeover)
			rt_[i].lastHw = -1.0; /* a motor fader / LED ring now shows the value */
		if (host_.send)
			host_.send(b.device, Encode(m));
	}
}

// ---- devices ----

namespace {
std::string Lower(std::string s)
{
	for (char &c : s)
		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
	return s;
}
} // namespace

std::string PairedOutput(const std::string &input, const std::vector<std::string> &outputs)
{
	for (const std::string &o : outputs)
		if (o == input)
			return o;
	std::string in = Lower(input);
	const size_t at = in.find("midiin");
	if (at != std::string::npos) {
		const std::string want = in.substr(0, at) + "midiout" + in.substr(at + 6);
		for (const std::string &o : outputs)
			if (Lower(o) == want)
				return o;
	}
	for (const std::string &o : outputs) {
		const std::string lo = Lower(o);
		if (!lo.empty() && (lo.find(in) != std::string::npos || in.find(lo) != std::string::npos))
			return o;
	}
	return "";
}

DeviceManager::~DeviceManager()
{
	CloseAll();
}

void DeviceManager::CloseAll()
{
	if (!layer_)
		return;
	for (Device &d : devices_)
		if (d.open) {
			layer_->CloseInput(d.name);
			d.open = false;
		}
	for (const std::string &o : openOutputs_)
		layer_->CloseOutput(o);
	openOutputs_.clear();
	for (Device &d : devices_)
		d.outputOpen = false;
}

bool DeviceManager::Poll(const std::set<std::string> &disabled)
{
	appeared_.clear();
	if (!layer_)
		return false;
	const std::vector<std::string> ins = layer_->Inputs();
	const std::vector<std::string> outs = layer_->Outputs();
	bool changed = false;
	/* gone: closed */
	for (auto it = devices_.begin(); it != devices_.end();) {
		if (std::find(ins.begin(), ins.end(), it->name) == ins.end()) {
			if (it->open)
				layer_->CloseInput(it->name);
			if (!it->output.empty() && openOutputs_.count(it->output)) {
				layer_->CloseOutput(it->output);
				openOutputs_.erase(it->output);
			}
			it = devices_.erase(it);
			changed = true;
		} else {
			++it;
		}
	}
	/* outputs gone */
	for (auto it = openOutputs_.begin(); it != openOutputs_.end();)
		if (std::find(outs.begin(), outs.end(), *it) == outs.end()) {
			layer_->CloseOutput(*it);
			it = openOutputs_.erase(it);
			changed = true;
		} else {
			++it;
		}
	for (const std::string &name : ins) {
		auto it = std::find_if(devices_.begin(), devices_.end(), [&](const Device &d) { return d.name == name; });
		if (it == devices_.end()) {
			Device d;
			d.name = name;
			devices_.push_back(d);
			it = devices_.end() - 1;
			changed = true;
		}
		Device &d = *it;
		const bool enabled = !disabled.count(name);
		if (enabled != d.enabled) {
			d.enabled = enabled;
			changed = true;
		}
		if (!enabled && d.open) {
			layer_->CloseInput(name);
			d.open = false;
			changed = true;
		}
		if (enabled && !d.open) {
			d.open = layer_->OpenInput(name); /* busy: tried again at the next look */
			if (d.open) {
				changed = true;
				appeared_.push_back(name);
			}
		}
		const std::string out = PairedOutput(name, outs);
		if (out != d.output) {
			d.output = out;
			changed = true;
		}
		if (enabled && !out.empty() && !openOutputs_.count(out) && layer_->OpenOutput(out)) {
			openOutputs_.insert(out);
			changed = true;
			if (std::find(appeared_.begin(), appeared_.end(), name) == appeared_.end())
				appeared_.push_back(name);
		}
		const bool outOpen = !out.empty() && openOutputs_.count(out);
		if (outOpen != d.outputOpen) {
			d.outputOpen = outOpen;
			changed = true;
		}
	}
	return changed;
}

void DeviceManager::Send(const std::string &device, const std::vector<uint8_t> &bytes)
{
	if (!layer_ || bytes.empty())
		return;
	for (const Device &d : devices_) {
		if (!d.enabled || !d.outputOpen || d.output.empty())
			continue;
		if (!device.empty() && d.name != device)
			continue;
		layer_->Send(d.output, bytes);
	}
}

} // namespace myobs::midi
