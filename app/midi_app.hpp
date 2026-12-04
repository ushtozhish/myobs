/* MIDI control in the program (core/midi.hpp): the controller of the whole MIDI part.
 *
 * - Ports (midi_win.hpp) are looked at every second: a controller plugged in works at once, one pulled
 *   out is closed, plugged in again it is opened again; several controllers at once.
 * - Bindings «control -> function»: kept on this computer (QSettings «midi/bindings», JSON); with
 *   «Keep in the project too» also in the project (a project that has its own mapping uses it).
 *   Export / import as .json; presets for popular controllers.
 * - Feedback ~30 times a second: LEDs (tally of Program / Preview, on/off of Звук, Автомикс, solo,
 *   overlays, recording, stream), motor faders and LED rings follow the values (moved by the mouse,
 *   a trigger or another control).
 * - Monitor: the last incoming messages and what they did (midi/monitor). MIDI Learn (midi/learn): the
 *   next button pressed / fader moved in MyOBS + the next control moved on the controller = a binding.
 * - Commands: tbar <0..100> (T-bar of the switcher), midi/learn, midi/monitor. */
#pragma once

#include "i18n.hpp"

#include "appcommands.hpp"
#include "audiowidgets.hpp"
#include "midi.hpp"
#include "midi_win.hpp"
#include "project.hpp"
#include "soundstate.hpp"
#include "switcher.hpp"

#include <util/platform.h>

#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTimer>

#include <cmath>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace midiapp {

using myobs::midi::Binding;
using myobs::midi::Message;
using myobs::midi::Mode;
using myobs::midi::Type;

inline uint64_t NowMs()
{
	return os_gettime_ns() / 1000000ull;
}

/* ---- texts ---- */

inline QString NoteName(int n)
{
	static const char *k[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
	return QString("%1%2").arg(k[((n % 12) + 12) % 12]).arg(n / 12 - 1);
}

inline QString TypeText(Type t)
{
	switch (t) {
	case Type::NoteOn:
	case Type::NoteOff:
		return TR("Midi", "Note");
	case Type::CC:
		return "CC";
	case Type::PitchBend:
		return TR("Midi", "Pitch bend (14 bit)");
	case Type::Program:
		return TR("Midi", "Program change");
	default:
		return "—";
	}
}

/* «CC 7», «Note C4 (60)», «Pitch bend», «Program 5» */
inline QString ControlText(Type t, int number)
{
	switch (t) {
	case Type::NoteOn:
	case Type::NoteOff:
		return TR("Midi", "Note %1 (%2)").arg(NoteName(number)).arg(number);
	case Type::CC:
		return QString("CC %1").arg(number);
	case Type::PitchBend:
		return TR("Midi", "Pitch bend");
	case Type::Program:
		return TR("Midi", "Program %1").arg(number);
	default:
		return "—";
	}
}

inline QString ChannelText(int ch)
{
	return ch < 0 ? TR("Midi", "any") : QString::number(ch + 1);
}

inline QString MessageText(const Message &m)
{
	QString v;
	switch (m.type) {
	case Type::NoteOn:
		v = m.value ? TR("Midi", "on, velocity %1").arg(m.value) : TR("Midi", "off");
		break;
	case Type::NoteOff:
		v = TR("Midi", "off");
		break;
	case Type::CC:
		v = QString("= %1").arg(m.value);
		break;
	case Type::PitchBend:
		v = QString("= %1").arg(m.value);
		break;
	default:
		break;
	}
	return TR("Midi", "ch %1").arg(m.channel + 1) + "  " + ControlText(m.type, m.number) + (v.isEmpty() ? QString() : "  " + v);
}

inline QString ModeText(Mode m)
{
	switch (m) {
	case Mode::Trigger:
		return TR("Midi", "Trigger (on press)");
	case Mode::Toggle:
		return TR("Midi", "Toggle (on / off)");
	case Mode::Momentary:
		return TR("Midi", "Momentary (on while held)");
	case Mode::Absolute:
		return TR("Midi", "Absolute");
	case Mode::Takeover:
		return TR("Midi", "Soft takeover (no jumps)");
	case Mode::RelTwos:
		return TR("Midi", "Relative encoder: two's complement");
	case Mode::RelOffset:
		return TR("Midi", "Relative encoder: binary offset");
	case Mode::RelSign:
		return TR("Midi", "Relative encoder: sign-magnitude");
	}
	return {};
}

/* ---- JSON ---- */

inline QString TypeId(Type t)
{
	switch (t) {
	case Type::NoteOn:
	case Type::NoteOff:
		return "note";
	case Type::PitchBend:
		return "pitchbend";
	case Type::Program:
		return "program";
	default:
		return "cc";
	}
}

inline Type TypeFromId(const QString &s)
{
	return s == "note" ? Type::NoteOn : s == "pitchbend" ? Type::PitchBend : s == "program" ? Type::Program : Type::CC;
}

inline const QStringList &ModeIds()
{
	static const QStringList l = {"trigger", "toggle", "momentary", "absolute", "takeover", "relative-twos", "relative-offset", "relative-sign"};
	return l;
}

inline QJsonObject ToJson(const Binding &b)
{
	QJsonObject o{{"device", QString::fromStdString(b.device)},
		      {"type", TypeId(b.type)},
		      {"channel", b.channel + 1}, /* 1..16, 0 = any */
		      {"number", b.number},
		      {"command", QString::fromStdString(b.line)},
		      {"mode", ModeIds().value((int)b.mode)},
		      {"feedback", b.feedback}};
	if (b.Continuous()) {
		o["valueParam"] = b.valueParam;
		if (b.taper)
			o["taper"] = true;
		if (b.min != b.max) {
			o["min"] = b.min;
			o["max"] = b.max;
		}
		if (b.sensitivity != 1.0)
			o["sensitivity"] = b.sensitivity;
		if (b.feedbackLo != 0 || b.feedbackHi != 127) {
			o["feedbackLo"] = b.feedbackLo;
			o["feedbackHi"] = b.feedbackHi;
		}
	} else {
		o["on"] = b.onValue;
		o["off"] = b.offValue;
		o["preview"] = b.previewValue;
	}
	if (b.feedbackChannel >= 0)
		o["feedbackChannel"] = b.feedbackChannel + 1;
	if (b.feedbackNumber >= 0)
		o["feedbackNumber"] = b.feedbackNumber;
	return o;
}

inline Binding FromJson(const QJsonObject &o)
{
	Binding b;
	b.device = o.value("device").toString().toStdString();
	b.type = TypeFromId(o.value("type").toString());
	b.channel = std::clamp(o.value("channel").toInt(0), 0, 16) - 1;
	b.number = std::clamp(o.value("number").toInt(0), 0, 127);
	b.line = o.value("command").toString().trimmed().toStdString();
	const int mode = ModeIds().indexOf(o.value("mode").toString());
	b.valueParam = o.value("valueParam").toInt(-1);
	b.mode = mode >= 0 ? (Mode)mode : b.valueParam >= 0 ? Mode::Takeover : Mode::Trigger;
	b.taper = o.value("taper").toBool(false);
	b.min = o.value("min").toDouble(0.0);
	b.max = o.value("max").toDouble(0.0);
	b.sensitivity = o.value("sensitivity").toDouble(1.0);
	b.feedback = o.value("feedback").toBool(true);
	b.onValue = o.value("on").toInt(127);
	b.offValue = o.value("off").toInt(0);
	b.previewValue = o.value("preview").toInt(0);
	b.feedbackChannel = std::clamp(o.value("feedbackChannel").toInt(0), 0, 16) - 1;
	b.feedbackNumber = std::clamp(o.value("feedbackNumber").toInt(-1), -1, 127);
	b.feedbackLo = o.value("feedbackLo").toInt(0);
	b.feedbackHi = o.value("feedbackHi").toInt(127);
	return b;
}

inline QJsonArray ToJsonArray(const std::vector<Binding> &l)
{
	QJsonArray a;
	for (const Binding &b : l)
		a.append(ToJson(b));
	return a;
}

inline std::vector<Binding> FromJsonArray(const QJsonArray &a)
{
	std::vector<Binding> l;
	for (const QJsonValue &v : a) {
		Binding b = FromJson(v.toObject());
		if (!b.line.empty())
			l.push_back(b);
	}
	return l;
}

inline bool ExportFile(const std::vector<Binding> &l, const QString &path)
{
	QFile f(path);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
		return false;
	f.write(QJsonDocument(QJsonObject{{"myobsMidi", 1}, {"bindings", ToJsonArray(l)}}).toJson(QJsonDocument::Indented));
	return true;
}

inline bool ImportFile(const QString &path, std::vector<Binding> &out)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
		return false;
	const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
	if (!o.contains("myobsMidi") || !o.value("bindings").isArray())
		return false;
	out = FromJsonArray(o.value("bindings").toArray());
	return true;
}

/* ---- storage: this computer, or the project when it keeps its own ---- */

inline bool InProject()
{
	return proj::Store().value("midi/inProject", false).toBool();
}

inline std::vector<Binding> LoadBindings()
{
	if (InProject() && proj::Store().contains("midi/bindings"))
		return FromJsonArray(proj::Store().json("midi/bindings").toArray());
	const QByteArray text = QSettings().value("midi/bindings").toString().toUtf8();
	return FromJsonArray(QJsonDocument::fromJson(text).array());
}

inline void SaveBindings(const std::vector<Binding> &l, bool inProject)
{
	QSettings().setValue("midi/bindings", QString::fromUtf8(QJsonDocument(ToJsonArray(l)).toJson(QJsonDocument::Compact)));
	proj::Store().setValue("midi/inProject", inProject);
	if (inProject)
		proj::Store().setJson("midi/bindings", ToJsonArray(l));
	else
		proj::Store().remove("midi/bindings");
}

inline std::set<std::string> DisabledDevices()
{
	std::set<std::string> s;
	for (const QString &n : QSettings().value("midi/disabled").toStringList())
		s.insert(n.toStdString());
	return s;
}

inline void SetDeviceEnabled(const std::string &name, bool on)
{
	QStringList l = QSettings().value("midi/disabled").toStringList();
	l.removeAll(QString::fromStdString(name));
	if (!on)
		l << QString::fromStdString(name);
	QSettings().setValue("midi/disabled", l);
}

/* ---- presets ---- */

struct Preset {
	QString id;
	QString title;  /* «Behringer X-Touch Mini» */
	QString match;  /* part of the port name it is found by */
	QString note;   /* what to set on the controller */
	std::function<std::vector<Binding>()> make;
};

namespace preset {
inline Binding Button(Type t, int ch, int n, const std::string &line, Mode m = Mode::Trigger)
{
	Binding b;
	b.type = t;
	b.channel = ch;
	b.number = n;
	b.line = line;
	b.mode = m;
	return b;
}
inline Binding Fader(int ch, int cc, const std::string &line, int valueParam)
{
	Binding b = myobs::midi::Suggest(line, valueParam, Type::CC);
	b.channel = ch;
	b.number = cc;
	return b;
}
inline std::string In(int i)
{
	return std::to_string(i);
}
} // namespace preset

inline const std::vector<Preset> &Presets()
{
	using namespace preset;
	static const std::vector<Preset> list = {
		{"xtouch-mini", "Behringer X-Touch Mini", "X-TOUCH MINI",
		 TR("Midi", "Standard mode (not MC), layer A on channel 11. Knobs: faders of inputs 1–8 (the LED rings show the level), knob push: sound on / off, upper buttons: Preview 1–8, lower buttons: Program 1–8 (LEDs: tally), fader: T-bar. Layer B: knobs — gain of inputs 1–8, fader — Master."),
		 []() {
			 std::vector<Binding> l;
			 const int ch = 10;
			 for (int i = 0; i < 8; i++) {
				 Binding k = Fader(ch, 1 + i, "volume " + In(i + 1) + " 0", 1);
				 k.mode = Mode::Absolute; /* the ring shows the value: no jump */
				 k.feedbackNumber = 9 + i;
				 k.feedbackLo = 1;
				 k.feedbackHi = 13;
				 l.push_back(k);
				 Binding push = Button(Type::NoteOn, ch, i, "audio " + In(i + 1), Mode::Toggle);
				 push.feedback = false; /* the knob push has no LED */
				 l.push_back(push);
				 Binding pv = Button(Type::NoteOn, ch, 8 + i, "preview " + In(i + 1));
				 pv.onValue = 1;
				 pv.feedbackNumber = i; /* the LEDs of the upper row: notes 0..7 */
				 l.push_back(pv);
				 Binding pg = Button(Type::NoteOn, ch, 16 + i, "program " + In(i + 1));
				 pg.onValue = 1;
				 pg.previewValue = 2; /* blinking: in Preview */
				 pg.feedbackNumber = 8 + i;
				 l.push_back(pg);
				 Binding g = Fader(ch, 11 + i, "gain " + In(i + 1) + " 0", 1);
				 g.feedback = false;
				 l.push_back(g);
			 }
			 Binding t = Fader(ch, 9, "tbar 0", 0);
			 t.mode = Mode::Absolute;
			 t.feedback = false;
			 l.push_back(t);
			 Binding m = Fader(ch, 10, "bus M 0", 1);
			 m.feedback = false;
			 l.push_back(m);
			 return l;
		 }},
		{"nanokontrol2", "Korg nanoKONTROL2", "nanoKONTROL2",
		 TR("Midi", "CC mode, channel 1. Faders: inputs 1–8 (soft takeover), knobs: gain, S: Preview, M: sound on / off, R: Program, ▶ FADE, ■ CUT, ● recording, cycle: MERGE. For the LEDs set «LED Mode: External» in KORG KONTROL Editor."),
		 []() {
			 std::vector<Binding> l;
			 const int ch = 0;
			 for (int i = 0; i < 8; i++) {
				 Binding f = Fader(ch, i, "volume " + In(i + 1) + " 0", 1);
				 f.feedback = false;
				 l.push_back(f);
				 Binding g = Fader(ch, 16 + i, "gain " + In(i + 1) + " 0", 1);
				 g.feedback = false;
				 l.push_back(g);
				 l.push_back(Button(Type::CC, ch, 32 + i, "preview " + In(i + 1)));
				 l.push_back(Button(Type::CC, ch, 48 + i, "audio " + In(i + 1), Mode::Toggle));
				 l.push_back(Button(Type::CC, ch, 64 + i, "program " + In(i + 1)));
			 }
			 l.push_back(Button(Type::CC, ch, 41, "fade"));
			 l.push_back(Button(Type::CC, ch, 42, "cut"));
			 l.push_back(Button(Type::CC, ch, 45, "record/toggle", Mode::Toggle));
			 l.push_back(Button(Type::CC, ch, 46, "merge"));
			 return l;
		 }},
		{"xtouch-mini-mv", TR("Midi", "Multiview desk · Behringer X-Touch Mini"), "X-TOUCH MINI",
		 TR("Midi", "«Multiview desk»: the switching of the multiview window. Standard mode (not MC), layer A on channel 11. Upper buttons: Preview 1–8, lower buttons: Program 1–8 (LEDs: tally, blinking = in Preview), fader: T-bar (soft takeover). Knob pushes: 1 CUT, 2 FADE, 3 MERGE, 4 Stinger 1, 5 Stinger 2 as the default transition, 7 CUT, 8 TAKE."),
		 []() {
			 std::vector<Binding> l;
			 const int ch = 10;
			 for (int i = 0; i < 8; i++) {
				 Binding pv = Button(Type::NoteOn, ch, 8 + i, "preview " + In(i + 1));
				 pv.onValue = 1;
				 pv.feedbackNumber = i; /* the LEDs of the upper row: notes 0..7 */
				 l.push_back(pv);
				 Binding pg = Button(Type::NoteOn, ch, 16 + i, "program " + In(i + 1));
				 pg.onValue = 1;
				 pg.previewValue = 2; /* blinking: in Preview */
				 pg.feedbackNumber = 8 + i;
				 l.push_back(pg);
			 }
			 const char *kinds[5] = {"cut", "fade", "merge", "stinger1", "stinger2"};
			 for (int k = 0; k < 5; k++) {
				 Binding d = Button(Type::NoteOn, ch, k, std::string("transition/default ") + kinds[k]);
				 d.feedback = false; /* the knob push has no LED */
				 l.push_back(d);
			 }
			 Binding cut = Button(Type::NoteOn, ch, 6, "cut");
			 cut.feedback = false;
			 l.push_back(cut);
			 Binding take = Button(Type::NoteOn, ch, 7, "take");
			 take.feedback = false;
			 l.push_back(take);
			 Binding t = Fader(ch, 9, "tbar 0", 0); /* soft takeover: after a take the bar rests at the other end */
			 l.push_back(t);
			 return l;
		 }},
		{"nanokontrol2-mv", TR("Midi", "Multiview desk · Korg nanoKONTROL2"), "nanoKONTROL2",
		 TR("Midi", "«Multiview desk»: the switching of the multiview window. CC mode, channel 1. S buttons: Preview 1–8, M buttons: Program 1–8 (LEDs: tally; «LED Mode: External» in KORG KONTROL Editor), fader 1: T-bar (soft takeover). ■ CUT, ▶ TAKE, default transition: ◀◀ CUT, ▶▶ FADE, cycle MERGE, ● Stinger 1, marker ◀ Stinger 2."),
		 []() {
			 std::vector<Binding> l;
			 const int ch = 0;
			 for (int i = 0; i < 8; i++) {
				 l.push_back(Button(Type::CC, ch, 32 + i, "preview " + In(i + 1)));
				 Binding pg = Button(Type::CC, ch, 48 + i, "program " + In(i + 1));
				 pg.previewValue = 0; /* one LED: on air only */
				 l.push_back(pg);
			 }
			 Binding t = Fader(ch, 0, "tbar 0", 0);
			 t.feedback = false; /* no motor */
			 l.push_back(t);
			 l.push_back(Button(Type::CC, ch, 42, "cut"));
			 l.push_back(Button(Type::CC, ch, 41, "take"));
			 l.push_back(Button(Type::CC, ch, 43, "transition/default cut"));
			 l.push_back(Button(Type::CC, ch, 44, "transition/default fade"));
			 l.push_back(Button(Type::CC, ch, 46, "transition/default merge"));
			 l.push_back(Button(Type::CC, ch, 45, "transition/default stinger1"));
			 l.push_back(Button(Type::CC, ch, 61, "transition/default stinger2"));
			 return l;
		 }},
		{"midimix", "Akai MIDImix", "MIDI Mix",
		 TR("Midi", "Channel 1. Faders: inputs 1–8, master fader: Master, upper knobs: gain, middle knobs: balance, MUTE: sound on / off, REC ARM: Program (LED = on air), SHIFT+MUTE (solo): Preview, BANK ◀ / ▶: CUT / FADE, SOLO: solo off."),
		 []() {
			 std::vector<Binding> l;
			 const int ch = 0;
			 static const int knob[8] = {16, 20, 24, 28, 46, 50, 54, 58};
			 for (int i = 0; i < 8; i++) {
				 Binding f = Fader(ch, knob[i] + 3, "volume " + In(i + 1) + " 0", 1);
				 f.feedback = false;
				 l.push_back(f);
				 Binding g = Fader(ch, knob[i], "gain " + In(i + 1) + " 0", 1);
				 g.feedback = false;
				 l.push_back(g);
				 Binding p = Fader(ch, knob[i] + 1, "balance " + In(i + 1) + " 0", 1);
				 p.feedback = false;
				 l.push_back(p);
				 l.push_back(Button(Type::NoteOn, ch, 1 + 3 * i, "audio " + In(i + 1), Mode::Toggle));
				 l.push_back(Button(Type::NoteOn, ch, 2 + 3 * i, "preview " + In(i + 1)));
				 l.push_back(Button(Type::NoteOn, ch, 3 + 3 * i, "program " + In(i + 1)));
			 }
			 Binding m = Fader(ch, 62, "bus M 0", 1);
			 m.feedback = false;
			 l.push_back(m);
			 l.push_back(Button(Type::NoteOn, ch, 25, "cut"));
			 l.push_back(Button(Type::NoteOn, ch, 26, "fade"));
			 Binding solo = Button(Type::NoteOn, ch, 27, "solo/off");
			 solo.feedback = false;
			 l.push_back(solo);
			 return l;
		 }},
		{"apcmini-mk2", "Akai APC mini mk2", "APC mini mk2",
		 TR("Midi", "Faders 1–8: inputs 1–8, fader 9: Master. Pads, bottom row: Program 1–8 (red on air, green in Preview), second row: Preview 1–8 (green), third row: sound on / off (yellow), fourth row: overlays 1–4, solo 1–4. Track buttons: automix 1–8, scene buttons: CUT, FADE, MERGE, Stinger 1, Stinger 2, recording, stream, all screens off."),
		 []() {
			 std::vector<Binding> l;
			 const int ch = 0;
			 const int full = 6; /* pads: channel 7 = 100 % brightness, velocity = colour */
			 for (int i = 0; i < 8; i++) {
				 Binding f = Fader(ch, 48 + i, "volume " + In(i + 1) + " 0", 1);
				 f.feedback = false;
				 l.push_back(f);
				 Binding pg = Button(Type::NoteOn, ch, i, "program " + In(i + 1));
				 pg.onValue = 5;       /* red */
				 pg.previewValue = 21; /* green */
				 pg.feedbackChannel = full;
				 l.push_back(pg);
				 Binding pv = Button(Type::NoteOn, ch, 8 + i, "preview " + In(i + 1));
				 pv.onValue = 21;
				 pv.feedbackChannel = full;
				 l.push_back(pv);
				 Binding a = Button(Type::NoteOn, ch, 16 + i, "audio " + In(i + 1), Mode::Toggle);
				 a.onValue = 13; /* yellow */
				 a.feedbackChannel = full;
				 l.push_back(a);
				 Binding am = Button(Type::NoteOn, ch, 100 + i, "automix " + In(i + 1), Mode::Toggle);
				 am.onValue = 1;
				 l.push_back(am);
			 }
			 for (int c = 0; c < 4; c++) {
				 Binding o = Button(Type::NoteOn, ch, 24 + c, "overlay " + std::to_string(c + 1) + " toggle");
				 o.onValue = 45; /* blue */
				 o.feedbackChannel = full;
				 l.push_back(o);
				 Binding s = Button(Type::NoteOn, ch, 28 + c, "solo " + In(c + 1), Mode::Toggle);
				 s.onValue = 9; /* orange */
				 s.feedbackChannel = full;
				 l.push_back(s);
			 }
			 Binding m = Fader(ch, 56, "bus M 0", 1);
			 m.feedback = false;
			 l.push_back(m);
			 const char *scene[8] = {"cut", "fade", "merge", "stinger 1", "stinger 2", "record/toggle", "stream/toggle", "screens/off"};
			 for (int k = 0; k < 8; k++) {
				 Binding b = Button(Type::NoteOn, ch, 112 + k, scene[k], k == 5 || k == 6 ? Mode::Toggle : Mode::Trigger);
				 b.onValue = 1;
				 l.push_back(b);
			 }
			 return l;
		 }},
	};
	return list;
}

/* a preset for one device: every binding on that port ("" = any device) */
inline std::vector<Binding> MakePreset(const Preset &p, const std::string &device)
{
	std::vector<Binding> l = p.make();
	for (Binding &b : l)
		b.device = device;
	return l;
}

/* ---- demo ports (CI screenshots: no MIDI device there) ---- */

class DemoPorts : public myobs::midi::DeviceLayer {
public:
	std::vector<std::string> Inputs() override { return {"X-TOUCH MINI", "APC mini mk2"}; }
	std::vector<std::string> Outputs() override { return {"Microsoft GS Wavetable Synth", "X-TOUCH MINI", "APC mini mk2"}; }
	bool OpenInput(const std::string &) override { return true; }
	void CloseInput(const std::string &) override {}
	bool OpenOutput(const std::string &) override { return true; }
	void CloseOutput(const std::string &) override {}
	bool Send(const std::string &, const std::vector<uint8_t> &) override { return true; }
};

/* ---- the controller ---- */

class Controller : public QObject {
public:
	static Controller &Get()
	{
		static Controller *c = new Controller();
		return *c;
	}

	struct LogLine {
		QString time;
		QString device;
		Message m;
		QStringList actions; /* command lines of the bindings it matched */
	};

	/* the program lends: the switcher and the state of recording / stream */
	void Start(myobs::Switcher *sw, std::function<bool()> recording, std::function<bool()> streaming)
	{
		sw_ = sw;
		recording_ = std::move(recording);
		streaming_ = std::move(streaming);
		myobs::midi::Engine::Host h;
		h.run = [this](const std::string &line) {
			running_++;
			const bool ok = myobs::Commands().RunLine(line);
			running_--;
			if (!ok)
				blog(LOG_WARNING, "MIDI: «%s» not done", line.c_str());
			return ok;
		};
		h.state = [this](const std::string &name, const myobs::CommandArgs &a, int vp) { return State(name, a, vp); };
		h.send = [this](const std::string &device, const std::vector<uint8_t> &bytes) {
			if (manager_)
				manager_->Send(device, bytes);
			if (onSend)
				onSend(device, bytes);
		};
		engine_.SetHost(h);
		engine_.SetBindings(LoadBindings());
		engine_.onMessage = [this](const std::string &device, const Message &m) { Seen(device, m); };
		layer_ = std::make_unique<midiwin::WinMidi>();
		blog(LOG_INFO, "MIDI: winmm ports, %d bindings", (int)engine_.Bindings().size());
		layer_->SetSink([this](const std::string &device, const uint8_t *data, size_t size) { Incoming(device, data, size); });
		manager_ = std::make_unique<myobs::midi::DeviceManager>(layer_.get());
		connect(&poll_, &QTimer::timeout, this, [this]() { PollDevices(); });
		poll_.start(1000);
		connect(&feedback_, &QTimer::timeout, this, [this]() { engine_.UpdateFeedback(NowMs()); });
		feedback_.start(33);
		connect(&learnPoll_, &QTimer::timeout, this, [this]() { LearnPoll(); });
		PollDevices();
	}

	/* demo: two controllers that are not there */
	void UseDemoPorts()
	{
		if (manager_)
			manager_->CloseAll();
		layer_ = std::make_unique<DemoPorts>();
		manager_ = std::make_unique<myobs::midi::DeviceManager>(layer_.get());
		PollDevices();
	}

	void Stop()
	{
		poll_.stop();
		feedback_.stop();
		learnPoll_.stop();
		if (manager_)
			manager_->CloseAll();
		manager_.reset();
		layer_.reset();
		sw_ = nullptr;
	}

	myobs::midi::Engine &Engine() { return engine_; }
	const std::vector<Binding> &Bindings() const { return engine_.Bindings(); }
	void SetBindings(const std::vector<Binding> &l, bool inProject)
	{
		SaveBindings(l, inProject);
		engine_.SetBindings(l);
		Notify();
	}
	/* settings / an import: the engine takes them without saving (OK / Apply saves) */
	void Reload()
	{
		engine_.SetBindings(LoadBindings());
		Notify();
	}

	std::vector<myobs::midi::DeviceManager::Device> Devices() const
	{
		return manager_ ? manager_->Devices() : std::vector<myobs::midi::DeviceManager::Device>();
	}
	/* when the device last sent anything (ms, NowMs), 0 = never */
	uint64_t LastActivity(const std::string &device) const
	{
		auto it = activity_.find(device);
		return it == activity_.end() ? 0 : it->second;
	}
	void SetDeviceEnabled(const std::string &name, bool on)
	{
		midiapp::SetDeviceEnabled(name, on);
		PollDevices();
	}

	const std::deque<LogLine> &Log() const { return log_; }
	void ClearLog()
	{
		log_.clear();
		Notify();
	}

	/* as if a device sent it (demo, tests) */
	void Feed(const std::string &device, const Message &m)
	{
		activity_[device] = NowMs();
		engine_.Handle(device, m, NowMs());
	}

	/* listeners (pages, the monitor, the Learn panel): something changed (log, devices, bindings) */
	int Listen(std::function<void()> f)
	{
		listeners_[++nextListener_] = std::move(f);
		return nextListener_;
	}
	void Unlisten(int id) { listeners_.erase(id); }

	/* windows (midi_ui.hpp) */
	std::function<void()> openLearn, openMonitor;
	/* tests / demo: every message sent to a controller */
	std::function<void(const std::string &, const std::vector<uint8_t> &)> onSend;

	/* ---- MIDI Learn ---- */
	struct Learn {
		bool active = false;
		bool haveControl = false;
		std::string device;
		Message control;
		bool haveTarget = false;
		std::string line;
		int valueParam = -1;
		QString last; /* «Learned: …» */
	};
	const Learn &LearnState() const { return learn_; }

	void BeginLearn()
	{
		learn_ = Learn();
		learn_.active = true;
		engine_.learning = true;
		TakeSnapshot();
		if (observer_ == 0)
			observer_ = myobs::Commands().AddObserver([this](const std::string &name, const myobs::CommandArgs &a, bool ok) {
				/* runs on the thread of the command: only UI-thread commands (clicks) count */
				if (!ok || running_ || QThread::currentThread() != thread())
					return;
				if (name == "midi/learn" || name == "midi/monitor" || name == "tbar")
					return;
				std::vector<std::string> v;
				for (const myobs::CommandArg &x : a)
					v.push_back(x.text);
				LearnTarget(myobs::FormatCommandLine(name, v), -1);
			});
		learnPoll_.start(100);
		Notify();
	}

	void EndLearn()
	{
		learn_.active = false;
		engine_.learning = false;
		learnPoll_.stop();
		if (observer_) {
			myobs::Commands().RemoveObserver(observer_);
			observer_ = 0;
		}
		Notify();
	}

	/* the target chosen by hand (the Learn panel's «or choose a function») */
	void LearnTarget(const std::string &line, int valueParam)
	{
		if (!learn_.active)
			return;
		learn_.haveTarget = true;
		learn_.line = line;
		learn_.valueParam = valueParam;
		TryLearn();
		Notify();
	}

	/* the binding made of a control and a target (also the binding dialog's «Learn» button) */
	static Binding Make(const std::string &device, const Message &m, const std::string &line, int valueParam)
	{
		const bool fader = valueParam >= 0 && (m.type == Type::CC || m.type == Type::PitchBend);
		Binding b = myobs::midi::Suggest(line, fader ? valueParam : -1, m.type == Type::NoteOff ? Type::NoteOn : m.type);
		b.device = device;
		b.channel = m.channel;
		b.number = m.type == Type::PitchBend ? 0 : m.number;
		if (!fader && valueParam >= 0) /* a button for a fader target: the value as it is in the line */
			b.valueParam = -1;
		return b;
	}

	/* a binding replaces the one of the same control (one function per control) */
	static void Put(std::vector<Binding> &l, const Binding &b)
	{
		l.erase(std::remove_if(l.begin(), l.end(), [&](const Binding &x) { return x.SameControl(b); }), l.end());
		l.push_back(b);
	}

private:
	Controller() = default;

	void Notify()
	{
		auto copy = listeners_;
		for (auto &[id, f] : copy)
			if (f)
				f();
	}

	void PollDevices()
	{
		if (!manager_)
			return;
		if (manager_->Poll(DisabledDevices())) {
			if (!manager_->Appeared().empty())
				engine_.ResetFeedback(); /* a controller came (back): its LEDs and faders are set again */
			for (const std::string &d : manager_->Appeared())
				blog(LOG_INFO, "MIDI: %s connected", d.c_str());
			Notify();
		}
	}

	/* driver thread: to the UI thread */
	void Incoming(const std::string &device, const uint8_t *data, size_t size)
	{
		bool post = false;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			pending_.push_back({device, std::vector<uint8_t>(data, data + size)});
			post = !posted_;
			posted_ = true;
		}
		if (post)
			QMetaObject::invokeMethod(this, [this]() { Drain(); }, Qt::QueuedConnection);
	}

	void Drain()
	{
		std::vector<std::pair<std::string, std::vector<uint8_t>>> list;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			list.swap(pending_);
			posted_ = false;
		}
		const uint64_t now = NowMs();
		for (auto &[device, bytes] : list) {
			std::vector<Message> msgs;
			parsers_[device].Feed(bytes.data(), bytes.size(), msgs);
			for (const Message &m : msgs) {
				activity_[device] = now;
				engine_.Handle(device, m, now);
			}
		}
	}

	/* every message (engine): monitor, Learn */
	void Seen(const std::string &device, const Message &m)
	{
		LogLine l;
		l.time = QDateTime::currentDateTime().toString("HH:mm:ss.zzz");
		l.device = QString::fromStdString(device);
		l.m = m;
		if (!learn_.active)
			for (const Binding &b : engine_.Bindings())
				if (b.Matches(device, m)) /* a fader: with the value it gives (relative / takeover: as stored) */
					l.actions << QString::fromStdString(b.Continuous() && b.mode == Mode::Absolute
										    ? myobs::midi::LineWithValue(b, myobs::midi::ToValue(b, myobs::midi::Normalized(m)))
										    : b.line);
		log_.push_back(l);
		while (log_.size() > 1000)
			log_.pop_front();
		if (learn_.active) {
			const bool press = (m.type == Type::NoteOn && m.value > 0) || m.type == Type::CC || m.type == Type::PitchBend ||
					   m.type == Type::Program;
			if (press && !learn_.haveControl) {
				learn_.haveControl = true;
				learn_.device = device;
				learn_.control = m;
				TryLearn();
			}
		}
		Notify();
	}

	void TryLearn()
	{
		if (!learn_.haveControl || !learn_.haveTarget)
			return;
		const Message m = learn_.control;
		if (learn_.valueParam >= 0 && m.type != Type::CC && m.type != Type::PitchBend) {
			/* a button cannot move a fader: wait for a knob or a fader */
			learn_.haveControl = false;
			learn_.last = TR("Midi", "A fader in MyOBS needs a fader or a knob on the controller: move one.");
			return;
		}
		Binding b = Make(learn_.device, m, learn_.line, learn_.valueParam);
		std::vector<Binding> l = engine_.Bindings();
		Put(l, b);
		SetBindings(l, InProject());
		learn_.last = TR("Midi", "Learned: %1 · %2 → %3")
				      .arg(QString::fromStdString(b.device), ControlText(b.type, b.number), QString::fromStdString(b.line));
		blog(LOG_INFO, "MIDI Learn: %s ch %d %d -> %s", b.device.c_str(), b.channel + 1, b.number, b.line.c_str());
		learn_.haveControl = false;
		learn_.haveTarget = false;
		TakeSnapshot();
	}

	/* ---- Learn: a fader moved in MyOBS ---- */
	struct Snapshot {
		std::vector<float> volume, trim, balance;
		std::vector<float> bus;
		float headphones = 0, tbar = 0;
	};
	Snapshot Take() const
	{
		Snapshot s;
		if (!sw_)
			return s;
		for (int i = 0; i < sw_->InputCount(); i++) {
			obs_source_t *src = sw_->InputSource(i);
			s.volume.push_back(src ? obs_source_get_volume(src) : 0.0f);
			s.trim.push_back(src ? sw_->Audio().Trim(src) : 1.0f);
			s.balance.push_back(src ? sw_->Audio().Balance(src) : 0.0f);
		}
		for (int b = 0; b < myobs::kMaxBuses; b++)
			s.bus.push_back(sw_->Audio().BusLevel(b));
		s.headphones = sw_->Audio().HeadphonesLevel();
		s.tbar = sw_->TBar();
		return s;
	}
	void TakeSnapshot() { snap_ = Take(); }

	void LearnPoll()
	{
		if (!learn_.active || !sw_ || learn_.haveTarget)
			return;
		const Snapshot now = Take();
		auto db = [](float v) { return sound::DbFromLin(v); };
		auto moved = [&](float a, float b) { return std::fabs(db(a) - db(b)) > 0.5; };
		const size_t n = std::min(now.volume.size(), snap_.volume.size());
		for (size_t i = 0; i < n; i++) {
			const std::string in = std::to_string(i + 1);
			if (moved(now.volume[i], snap_.volume[i]))
				return LearnTarget("volume " + in + " 0", 1);
			if (moved(now.trim[i], snap_.trim[i]))
				return LearnTarget("gain " + in + " 0", 1);
			if (std::fabs(now.balance[i] - snap_.balance[i]) > 0.02f)
				return LearnTarget("balance " + in + " 0", 1);
		}
		for (size_t b = 0; b < now.bus.size() && b < snap_.bus.size(); b++)
			if (moved(now.bus[b], snap_.bus[b]))
				return LearnTarget("bus " + audioui::BusLetter((int)b).toStdString() + " 0", 1);
		if (moved(now.headphones, snap_.headphones))
			return LearnTarget("headphones/volume 0", 0);
		if (std::fabs(now.tbar - snap_.tbar) > 0.01f)
			return LearnTarget("tbar 0", 0);
	}

	/* ---- the state of a command, for the feedback ---- */
	std::optional<double> State(const std::string &name, const myobs::CommandArgs &a, int vp) const
	{
		myobs::Switcher *sw = sw_;
		if (!sw)
			return std::nullopt;
		auto input = [&](size_t i) -> obs_source_t * {
			const int k = control::FindInput(sw, a, i);
			return k >= 0 ? sw->InputSource(k) : nullptr;
		};
		auto dB = [](float lin) { return lin <= 0.0000316f ? -90.0 : 20.0 * std::log10((double)lin); };
		if (vp >= 0) {
			if (name == "volume") {
				obs_source_t *s = input(0);
				return s ? std::optional<double>(dB(obs_source_get_volume(s))) : std::nullopt;
			}
			if (name == "bus") {
				const int b = control::FindBus(a, 0);
				return b >= 0 ? std::optional<double>(dB(sw->Audio().BusLevel(b))) : std::nullopt;
			}
			if (name == "headphones/volume")
				return dB(sw->Audio().HeadphonesLevel());
			if (name == "tbar")
				return sw->TBarTarget() * 100.0; /* a fast fader is not lost before the engine frame takes it */
			if (name == "gain") {
				obs_source_t *s = input(0);
				return s ? std::optional<double>(dB(sw->Audio().Trim(s))) : std::nullopt;
			}
			if (name == "bus/gain") {
				const int b = control::FindBus(a, 0);
				return b >= 0 ? std::optional<double>(dB((float)sw->Audio().BusFx(b)->Trim())) : std::nullopt;
			}
			if (name == "balance") {
				obs_source_t *s = input(0);
				return s ? std::optional<double>(sw->Audio().Balance(s) * 100.0) : std::nullopt;
			}
			if (name == "send") {
				obs_source_t *s = input(0);
				const int b = control::FindBus(a, 1);
				return s && b >= 0 ? std::optional<double>(dB(sw->Audio().SendLevel(s, b))) : std::nullopt;
			}
			return std::nullopt;
		}
		/* buttons: 1 on / on air, 2 in Preview, 0 off */
		if (name == "program" || name == "program/fade" || name == "program/merge") {
			const int k = control::FindInput(sw, a, 0);
			if (k < 0)
				return std::nullopt;
			return k == sw->Program() ? 1.0 : k == sw->Preview() ? 2.0 : 0.0;
		}
		if (name == "preview") {
			const int k = control::FindInput(sw, a, 0);
			if (k < 0)
				return std::nullopt;
			return k == sw->Preview() ? 1.0 : 0.0;
		}
		if (name == "cut")
			return 0.0;
		if (name == "fade" || name == "merge" || name == "stinger")
			return sw->Transitioning() ? 1.0 : 0.0;
		if (name == "take") /* the multiview's TAKE: lit while the transition runs */
			return sw->Transitioning() ? 1.0 : 0.0;
		if (name == "transition/default") { /* lit: this is the default now */
			const auto k = myobs::Switcher::TakeKindFromName(QString::fromStdString(myobs::ArgText(a, 0)).trimmed().toLower().toStdString());
			return k != myobs::Switcher::TakeKind::Default && k == sw->DefaultTake().kind ? 1.0 : 0.0;
		}
		if (name == "audio") {
			obs_source_t *s = input(0);
			return s ? std::optional<double>(obs_source_muted(s) ? 0.0 : 1.0) : std::nullopt;
		}
		if (name == "automix") {
			const int k = control::FindInput(sw, a, 0);
			return k >= 0 ? std::optional<double>(sw->AudioAutomix(k) ? 1.0 : 0.0) : std::nullopt;
		}
		if (name == "solo") {
			obs_source_t *s = input(0);
			return s ? std::optional<double>(sw->Audio().Pfl(s) ? 1.0 : 0.0) : std::nullopt;
		}
		if (name == "route") {
			const int k = control::FindInput(sw, a, 0), b = control::FindBus(a, 1);
			return k >= 0 && b >= 0 ? std::optional<double>((sw->AudioRoutes(k) >> b) & 1u ? 1.0 : 0.0) : std::nullopt;
		}
		if (name == "bus/mute" || name == "bus/solo" || name == "bus/master") {
			const int b = control::FindBus(a, 0);
			if (b < 0)
				return std::nullopt;
			const bool on = name == "bus/mute" ? sw->Audio().BusMute(b) : name == "bus/solo" ? sw->Audio().BusSolo(b) : sw->Audio().BusToMaster(b);
			return on ? 1.0 : 0.0;
		}
		if (name == "overlay") {
			const int ch = myobs::ArgInt(a, 0, 0) - 1;
			if (ch < 0 || ch >= myobs::kOverlayChannels)
				return std::nullopt;
			const bool on = sw->OverlayOnAir(ch);
			const int k = a.size() > 2 ? control::FindInput(sw, a, 2) : -1;
			return on && (k < 0 || sw->OverlayInput(ch) == k) ? 1.0 : 0.0;
		}
		if (name == "overlay/preview") { /* lit while the channel is shown in PREVIEW */
			const int ch = myobs::ArgInt(a, 0, 0) - 1;
			if (ch < 0 || ch >= myobs::kOverlayChannels)
				return std::nullopt;
			return sw->OverlayPreviewInput(ch) >= 0 ? 1.0 : 0.0;
		}
		if (name.rfind("record/", 0) == 0 && name != "record/input")
			return recording_ && recording_() ? 1.0 : 0.0;
		if (name.rfind("stream/", 0) == 0)
			return streaming_ && streaming_() ? 1.0 : 0.0;
		return std::nullopt;
	}

	myobs::Switcher *sw_ = nullptr;
	std::function<bool()> recording_, streaming_;
	myobs::midi::Engine engine_;
	std::unique_ptr<myobs::midi::DeviceLayer> layer_;
	std::unique_ptr<myobs::midi::DeviceManager> manager_;
	std::map<std::string, myobs::midi::Parser> parsers_;
	std::map<std::string, uint64_t> activity_;
	std::deque<LogLine> log_;
	std::map<int, std::function<void()>> listeners_;
	int nextListener_ = 0;
	QTimer poll_, feedback_, learnPoll_;
	std::mutex mutex_;
	std::vector<std::pair<std::string, std::vector<uint8_t>>> pending_;
	bool posted_ = false;
	int running_ = 0;
	int observer_ = 0;
	Learn learn_;
	Snapshot snap_;
};

/* the commands of this part: tbar, midi/learn, midi/monitor */
inline void RegisterCommands(myobs::Switcher *sw)
{
	auto &bus = myobs::Commands();
	bus.Register("tbar", [sw](const myobs::CommandArgs &a) {
		const double p = myobs::ArgNumber(a, 0, std::nan(""));
		if (std::isnan(p))
			return false;
		sw->SetTBar((float)std::clamp(p / 100.0, 0.0, 1.0));
		return true;
	});
	bus.Register("midi/learn", [](const myobs::CommandArgs &) {
		if (!Controller::Get().openLearn)
			return false;
		Controller::Get().openLearn();
		return true;
	});
	bus.Register("midi/monitor", [](const myobs::CommandArgs &) {
		if (!Controller::Get().openMonitor)
			return false;
		Controller::Get().openMonitor();
		return true;
	});
}

} // namespace midiapp
