// MyOBS MIDI control: any MIDI controller drives the show through the command bus (commands.hpp).
//
// Layers (each testable without hardware):
//  - Parser: MIDI bytes -> messages (running status; clock, active sensing and other real-time bytes
//    ignored; SysEx and system common skipped). Encode(): a message -> bytes for MIDI out.
//  - Binding: one control of a controller (device, CC / Note / Pitch bend 14-bit / Program change,
//    channel, number) -> a command line of the catalogue. A button runs it (trigger / toggle / momentary);
//    a fader or knob puts its value into one numeric parameter of it (valueParam): «volume 3 <dB>»,
//    «bus A <dB>», «headphones/volume <dB>», «tbar <0..100>», «gain 2 <dB>», «balance 2 <−100..100>»,
//    «clip/step preview <frames>». Faders: absolute, soft takeover (pickup, no jumps) or relative
//    encoders (two's complement / binary offset / sign-magnitude).
//  - Engine: matches incoming messages against the bindings and runs the commands; computes the
//    feedback to the controller (LEDs: tally, on/off state; motor faders and LED rings follow the
//    value, whoever moved it) and sends what changed.
//  - DeviceLayer / DeviceManager: the operating system's MIDI ports behind an interface (Windows: winmm,
//    app/midi_win.hpp); the manager opens every input that appears and closes the ones that go (hot
//    plug, several devices at once), pairs each input with its output for feedback.
//
// Threads: the device layer calls its sink on its own thread; the program hands the bytes to the UI
// thread, where Parser and Engine run (they are not locked).
#pragma once

#include "commands.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace myobs::midi {

enum class Type { None = 0, NoteOn, NoteOff, CC, PitchBend, Program };

struct Message {
	Type type = Type::None;
	int channel = 0; // 0..15
	int number = 0;  // note / controller / program number (0 for pitch bend)
	int value = 0;   // velocity / CC value 0..127, pitch bend 0..16383 (8192 = centre)
};

class Parser {
public:
	// bytes of a stream (running status allowed) -> complete messages appended to `out`
	void Feed(const uint8_t *data, size_t size, std::vector<Message> &out);
	void Reset();

private:
	uint8_t status_ = 0; // running status (channel messages only)
	uint8_t data_[2] = {};
	int have_ = 0;
	int skip_ = 0;       // data bytes of a system common message still to drop
	bool sysex_ = false;
};

// bytes of one short message (empty for Type::None)
std::vector<uint8_t> Encode(const Message &m);
// length of a short message from its status byte (1..3); 0 for SysEx / undefined
int ShortLength(uint8_t status);

// ---- bindings ----

// How a control acts. Buttons: Trigger (press runs the command), Toggle (press: on, next press: off -
// the command's on/off parameter, or the command again), Momentary (on while held, off on release).
// Faders / knobs: Absolute, Takeover (soft takeover: the control acts only after it passes the
// program's value - no jump), relative encoders: TwosComplement (1..63 up, 127..65 down), BinaryOffset
// (64 = no move), SignMagnitude (bit 6 = down).
enum class Mode { Trigger = 0, Toggle, Momentary, Absolute, Takeover, RelTwos, RelOffset, RelSign };

struct Binding {
	std::string device;     // input port name; empty = any device
	Type type = Type::CC;   // NoteOn = the note (on and off); NoteOff is not used here
	int channel = -1;       // 0..15, -1 = any
	int number = 0;         // note / CC / program (ignored for pitch bend)
	std::string line;       // command line: "cut", "program 3", "volume 3 0"
	int valueParam = -1;    // >= 0: the control's value goes into this parameter (a fader / knob)
	double min = 0.0, max = 0.0; // range of that parameter (min == max: the parameter's own range)
	bool taper = false;     // a dB parameter along the console fader travel (0 dB at 3/4)
	Mode mode = Mode::Trigger;
	double sensitivity = 1.0; // relative encoders: steps of 1/127 per tick (clip/step: frames per tick)
	bool feedback = true;   // send the state back (LED / motor fader / LED ring)
	int onValue = 127, offValue = 0, previewValue = 0; // LED values: on / off / input in Preview (tally)
	int feedbackChannel = -1; // channel of the feedback; -1 = the binding's (or 1 when «any»)
	int feedbackNumber = -1;  // note / CC of the feedback; -1 = the binding's (some controllers take LEDs elsewhere)
	int feedbackLo = 0, feedbackHi = 127; // faders: the value range sent back (an LED ring of 13 LEDs: 1..13)

	bool Continuous() const { return valueParam >= 0; }
	bool Matches(const std::string &dev, const Message &m) const;
	bool SameControl(const Binding &o) const; // same device, type, channel and number
};

bool IsRelative(Mode m);
// relative encoder value -> steps (+ up, − down)
int RelativeDelta(Mode m, int value);
// message value -> 0..1 (CC / velocity / 127, pitch bend / 16383)
double Normalized(const Message &m);
// the parameter's value range for a binding (binding range, else the parameter's, else 0..1)
void ValueRange(const Binding &b, double &lo, double &hi);
// 0..1 of the control <-> value of the parameter (taper: console fader dB)
double ToValue(const Binding &b, double norm);
double ToNorm(const Binding &b, double value);
// the command line with `value` in the binding's value parameter (missing parameters before it filled
// with their suggested values)
std::string LineWithValue(const Binding &b, double value);
// the command line with the on/off word of the command set (Toggle / Momentary); the line itself when
// the command has no such parameter
std::string LineWithState(const std::string &line, bool on, bool *hasState = nullptr);
// commands whose value is a step, not a position (relative encoders send steps: clip/step)
bool StepCommand(const std::string &line);
// a sensible way to bind a command (tests, Learn, presets): Db of volume / bus / headphones / send ->
// taper; gain -> −24..+24 dB; T-bar 0..100; buttons Trigger, faders Takeover
Binding Suggest(const std::string &line, int valueParam, Type type);

// ---- engine ----

class Engine {
public:
	// what the program lends: run a command line; the state of a command (a continuous binding: the
	// current value of its value parameter; a button: 0 off, 1 on / on air, 2 in Preview), nullopt when
	// unknown; send bytes to a device ("" = every output).
	struct Host {
		std::function<bool(const std::string &line)> run;
		std::function<std::optional<double>(const std::string &name, const CommandArgs &args, int valueParam)> state;
		std::function<void(const std::string &device, const std::vector<uint8_t> &bytes)> send;
	};

	void SetHost(Host h) { host_ = std::move(h); }
	void SetBindings(std::vector<Binding> b);
	const std::vector<Binding> &Bindings() const { return bindings_; }

	// an incoming message from a device; returns how many bindings it acted on. nowMs: a monotonic clock.
	int Handle(const std::string &device, const Message &m, uint64_t nowMs);
	// the feedback that changed since the last call is sent (call ~30 times a second)
	void UpdateFeedback(uint64_t nowMs);
	// send everything again at the next UpdateFeedback (a device came back)
	void ResetFeedback(const std::string &device = "");
	// last values sent (tests): key "device|type|channel|number" -> value
	const std::map<std::string, int> &SentFeedback() const { return sent_; }
	// soft takeover: whether the control has picked the value up (tests)
	bool PickedUp(size_t binding) const { return binding < rt_.size() && rt_[binding].picked; }

	// a message for monitor / Learn: every message before it is matched (also when nothing matches)
	std::function<void(const std::string &device, const Message &m)> onMessage;
	// while true, messages are only reported (MIDI Learn), not acted on
	bool learning = false;

	static constexpr uint64_t kEchoMs = 300; // no feedback to a control for this long after it moved

private:
	struct Runtime {
		bool picked = false;
		double lastHw = -1.0;   // last position of the control (0..1)
		double lastSent = -1.0; // last value it set (0..1)
		double value = -1.0;    // own value for relative controls without a state
		bool toggled = false;
		bool pressed = false;
		uint64_t touched = 0;
	};
	std::optional<double> State(const Binding &b) const;
	void Press(size_t i, bool down);
	void Move(size_t i, const Message &m, uint64_t nowMs);
	bool Run(const std::string &line) const;

	Host host_;
	std::vector<Binding> bindings_;
	std::vector<Runtime> rt_;
	std::map<std::string, int> sent_;
};

// ---- devices ----

class DeviceLayer {
public:
	// any thread: the device name and the bytes of one short message
	using Sink = std::function<void(const std::string &device, const uint8_t *data, size_t size)>;
	virtual ~DeviceLayer() = default;
	// names unique (a second device of the same name gets " #2")
	virtual std::vector<std::string> Inputs() = 0;
	virtual std::vector<std::string> Outputs() = 0;
	virtual bool OpenInput(const std::string &name) = 0;
	virtual void CloseInput(const std::string &name) = 0;
	virtual bool OpenOutput(const std::string &name) = 0;
	virtual void CloseOutput(const std::string &name) = 0;
	virtual bool Send(const std::string &output, const std::vector<uint8_t> &bytes) = 0;
	void SetSink(Sink s) { sink_ = std::move(s); }

protected:
	Sink sink_;
};

// the output that belongs to an input ("" if none): the same name, MIDIIN <-> MIDIOUT, or one name
// inside the other
std::string PairedOutput(const std::string &input, const std::vector<std::string> &outputs);

class DeviceManager {
public:
	struct Device {
		std::string name;
		std::string output; // paired output ("" = none)
		bool enabled = true;
		bool open = false;  // false while enabled: busy (another program has it) or failed
		bool outputOpen = false;
	};
	explicit DeviceManager(DeviceLayer *layer) : layer_(layer) {}
	~DeviceManager();
	// looks at the ports: opens new (and failed) ones, closes the ones gone; true when anything changed.
	// `disabled`: inputs the operator turned off.
	bool Poll(const std::set<std::string> &disabled = {});
	const std::vector<Device> &Devices() const { return devices_; }
	// to the output paired with `device` ("" = every open output)
	void Send(const std::string &device, const std::vector<uint8_t> &bytes);
	void CloseAll();
	// devices that appeared (or opened) at the last Poll: their feedback is sent again
	const std::vector<std::string> &Appeared() const { return appeared_; }

private:
	DeviceLayer *layer_;
	std::vector<Device> devices_;
	std::set<std::string> openOutputs_;
	std::vector<std::string> appeared_;
};

} // namespace myobs::midi
