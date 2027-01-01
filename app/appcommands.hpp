/* The program's commands (core/commands.hpp): RegisterCommands() gives each its handler.
 * Buttons, hot keys, the menu, OSC (control.hpp) and the «OSC» page run them through
 * myobs::Commands(). Commands of other parts (stream, overlays) are registered by their code;
 * until then the «OSC» list shows them as not connected. */
#pragma once

#include "pdf_ui.hpp"
#include "i18n.hpp"

#include <obs.hpp>
#include <util/base.h>
#include <util/platform.h>

#include "commands.hpp"
#include "osc.hpp"
#include "inputs.hpp"
#include "overlays_ui.hpp"
#include "soundstate.hpp"
#include "keyer.hpp"

#include <QObject>
#include <QSettings>
#include <QString>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <string>

namespace control {

/* ---- smooth fader moves (volume / bus with «за N с») ---- */

class Ramps : public QObject {
public:
	static Ramps &Get()
	{
		static Ramps *r = new Ramps();
		return *r;
	}

	/* key: what moves; get/set: its linear level; the move goes in dB (as the ear hears) */
	void Start(const std::string &key, float target, double sec, std::function<float()> get,
		   std::function<void(float)> set)
	{
		if (sec <= 0.0) {
			ramps_.erase(key);
			set(target);
			return;
		}
		Ramp r;
		r.fromDb = Db(get());
		r.toDb = Db(target);
		r.target = target;
		r.start = os_gettime_ns();
		r.ns = (uint64_t)(sec * 1e9);
		r.set = std::move(set);
		ramps_[key] = std::move(r);
		if (!timer_.isActive())
			timer_.start();
	}
	void Cancel(const std::string &key) { ramps_.erase(key); }
	void Clear() { ramps_.clear(); }

private:
	struct Ramp {
		double fromDb = -96, toDb = 0;
		float target = 1.0f;
		uint64_t start = 0, ns = 1;
		std::function<void(float)> set;
	};
	static double Db(float mul) { return mul > 0.0000159f ? 20.0 * std::log10(mul) : -96.0; }

	Ramps()
	{
		timer_.setInterval(20);
		connect(&timer_, &QTimer::timeout, this, [this]() { Step(); });
	}
	void Step()
	{
		const uint64_t now = os_gettime_ns();
		for (auto it = ramps_.begin(); it != ramps_.end();) {
			Ramp &r = it->second;
			const double t = std::min(1.0, (double)(now - r.start) / (double)r.ns);
			if (t >= 1.0) {
				r.set(r.target);
				it = ramps_.erase(it);
				continue;
			}
			const double db = r.fromDb + (r.toDb - r.fromDb) * t;
			r.set(db <= -95.9 ? 0.0f : (float)std::pow(10.0, db / 20.0));
			++it;
		}
		if (ramps_.empty())
			timer_.stop();
	}
	QTimer timer_;
	std::map<std::string, Ramp> ramps_;
};

/* ---- the commands ---- */

/* input by number from 1 or by name (exact, then any case); -1 if none */
inline int FindInput(myobs::Switcher *sw, const myobs::CommandArgs &a, size_t i)
{
	if (i >= a.size())
		return -1;
	if (a[i].isNumber) {
		const int n = (int)std::lround(a[i].number) - 1;
		return n >= 0 && n < sw->InputCount() ? n : -1;
	}
	const QString name = QString::fromStdString(a[i].text).trimmed();
	for (int k = 0; k < sw->InputCount(); k++)
		if (QString::fromStdString(sw->InputName(k)) == name)
			return k;
	for (int k = 0; k < sw->InputCount(); k++)
		if (QString::fromStdString(sw->InputName(k)).compare(name, Qt::CaseInsensitive) == 0)
			return k;
	bool isNumber = false;
	const int n = name.toInt(&isNumber) - 1;
	return isNumber && n >= 0 && n < sw->InputCount() ? n : -1;
}

/* bus by letter (M, A, B, ...) or number 0-5 (0 = Мастер-стрим); -1 if none */
inline int FindBus(const myobs::CommandArgs &a, size_t i)
{
	if (i >= a.size())
		return -1;
	if (a[i].isNumber) {
		const int n = (int)std::lround(a[i].number);
		return n >= 0 && n < myobs::kMaxBuses ? n : -1;
	}
	const QString t = QString::fromStdString(a[i].text).trimmed().toUpper();
	if (t == "M" || t == "MASTER" || t == "М")
		return 0;
	if (t.size() == 1 && t[0] >= 'A' && t[0] < QChar('A' + myobs::kMaxBuses - 1))
		return t[0].unicode() - 'A' + 1;
	return -1;
}

/* 1 / 0 / toggle */
inline bool Flag(const myobs::CommandArgs &a, size_t i, bool current)
{
	if (i >= a.size())
		return !current;
	const QString t = QString::fromStdString(a[i].text).trimmed().toLower();
	if (t == "on" || t == "true" || t == "1" || t == "вкл")
		return true;
	if (t == "off" || t == "false" || t == "0" || t == "выкл")
		return false;
	if (t == "toggle")
		return !current;
	return myobs::ArgNumber(a, i, current ? 1 : 0) != 0;
}

/* an audio output device by id, exact name, or a part of the name; "" if none */
inline QString FindDevice(const QString &dest)
{
	const std::vector<myobs::AudioDeviceInfo> list = myobs::ListOutputDevices();
	for (const myobs::AudioDeviceInfo &d : list)
		if (QString::fromStdString(d.id) == dest)
			return dest;
	for (const myobs::AudioDeviceInfo &d : list)
		if (QString::fromStdString(d.name).compare(dest, Qt::CaseInsensitive) == 0)
			return QString::fromStdString(d.id);
	for (const myobs::AudioDeviceInfo &d : list) /* «Speakers» for «Speakers (Realtek(R) Audio)» */
		if (QString::fromStdString(d.name).contains(dest, Qt::CaseInsensitive))
			return QString::fromStdString(d.id);
	return QString();
}

/* mixer/… bit masks per bus (the mixer panel keeps the same keys) */
inline void SetBusBit(const char *key, int bus, bool on, bool def)
{
	uint32_t m = (uint32_t)QSettings().value(key, def ? 0xff : 0).toInt();
	m = on ? (m | (1u << bus)) : (m & ~(1u << bus));
	QSettings().setValue(key, (int)m);
}

struct Context {
	myobs::Switcher *sw = nullptr;
	InputsPanel *inputs = nullptr;
	std::function<uint32_t()> fadeMs; /* the FADE time set in the window */
};

inline void RegisterCommands(const Context &c)
{
	using myobs::CommandArgs;
	myobs::CommandBus &bus = myobs::Commands();
	myobs::Switcher *sw = c.sw;
	InputsPanel *inputs = c.inputs;
	auto fadeMs = c.fadeMs;

	/* layers and colour of inputs (layers_ui.hpp, color_ui.hpp) */
	auto find = [sw](const CommandArgs &a, size_t i) { return FindInput(sw, a, i); };
	auto save = [inputs]() {
		if (inputs)
			inputs->ScheduleSave();
	};
	layersui::RegisterCommands(sw, find, save);
	colorui::RegisterCommands(sw, find, save);
	keyui::RegisterCommands(sw, find, save);
	faceui::RegisterCommands(sw, find, save);

	bus.Register("cut", [sw](const CommandArgs &) {
		sw->Cut();
		return true;
	});
	bus.Register("fade", [sw, fadeMs](const CommandArgs &a) {
		const int ms = myobs::ArgInt(a, 0, fadeMs ? (int)fadeMs() : 500);
		sw->Fade((uint32_t)std::clamp(ms, 1, 60000));
		return true;
	});
	/* merge [ms] [linear|inout|out|overshoot] [fade|cut|after] [keep|reorder]: without a number the length
	 * set next to the MERGE button; the words in any order, what is not given comes from the MERGE settings */
	auto merge = [sw](const CommandArgs &a, size_t from) {
		int ms = transui::MergeMs();
		myobs::MergeOptions o = sw->MergeDefaults();
		bool own = false;
		for (size_t k = from; k < a.size(); k++) {
			const std::string w = QString::fromStdString(a[k].text).trimmed().toLower().toStdString();
			if (myobs::ArgInt(a, k, -1) > 0)
				ms = myobs::ArgInt(a, k, ms);
			else if (myobs::MergeEasingFromName(w, o.easing) || myobs::MergeUnmatchedFromName(w, o.unmatched))
				own = true;
			else if (w == "reorder" || w == "keep") {
				o.reorderFirst = w == "reorder";
				own = true;
			} else if (!w.empty())
				return false;
		}
		ms = std::clamp(ms, 1, 60000);
		if (own)
			sw->Merge((uint32_t)ms, o);
		else
			sw->Merge((uint32_t)ms);
		return true;
	};
	bus.Register("merge", [merge](const CommandArgs &a) { return merge(a, 0); });
	bus.Register("program/merge", [sw, merge](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		if (i < 0)
			return false;
		sw->SetPreview(i);
		return merge(a, 1);
	});
	/* stinger <1|2> [input]: preview (or the input) to air under the stinger; no file = CUT */
	bus.Register("stinger", [sw](const CommandArgs &a) {
		const int slot = myobs::ArgInt(a, 0, 1) - 1;
		if (slot < 0 || slot >= myobs::kStingerSlots)
			return false;
		if (a.size() > 1) {
			const int i = FindInput(sw, a, 1);
			if (i < 0)
				return false;
			sw->SetPreview(i);
		}
		sw->Stinger(slot);
		return true;
	});
	bus.Register("browser/refresh", [sw, inputs](const CommandArgs &a) {
		return inputs->RefreshBrowserInput(FindInput(sw, a, 0));
	});
	bus.Register("browser/interact", [sw, inputs](const CommandArgs &a) {
		return inputs->InteractBrowserInput(FindInput(sw, a, 0));
	});
	bus.Register("preview", [sw](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		if (i < 0)
			return false;
		sw->SetPreview(i);
		return true;
	});
	bus.Register("program", [sw](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		if (i < 0)
			return false;
		if (i == sw->Program() && !sw->Transitioning() && !sw->PendingRequests())
			return true; /* already on air (a second click on its picture): preview stays as it is */
		/* program <input> [default|cut|fade|merge|stinger1|stinger2] [ms]: own transition > the input's > default */
		myobs::Switcher::TakeSpec own;
		own.kind = myobs::Switcher::TakeKindFromName(QString::fromStdString(myobs::ArgText(a, 1)).trimmed().toLower().toStdString());
		own.ms = (uint32_t)std::clamp(myobs::ArgInt(a, 2, 0), 0, 60000);
		return sw->Take(i, own);
	});
	/* transition/default <cut|fade|merge|stinger1|stinger2> [ms]: «Переход по умолчанию» */
	bus.Register("transition/default", [sw](const CommandArgs &a) {
		myobs::Switcher::TakeSpec s;
		s.kind = myobs::Switcher::TakeKindFromName(QString::fromStdString(myobs::ArgText(a, 0)).trimmed().toLower().toStdString());
		if (s.kind == myobs::Switcher::TakeKind::Default)
			return false;
		s.ms = (uint32_t)std::clamp(myobs::ArgInt(a, 1, (int)sw->DefaultTake().ms), 0, 60000);
		takeui::SaveDefault(sw, s);
		return true;
	});
	/* take [cut|fade|merge|stinger1|stinger2] [ms]: Preview to air with the default transition («Переход по
	 * умолчанию») or the one given - the TAKE of the multiview window */
	bus.Register("take", [sw](const CommandArgs &a) {
		const int pv = sw->Preview();
		if (pv < 0 || (pv == sw->Program() && !sw->Transitioning() && !sw->PendingRequests()))
			return false;
		myobs::Switcher::TakeSpec own;
		own.kind = myobs::Switcher::TakeKindFromName(QString::fromStdString(myobs::ArgText(a, 0)).trimmed().toLower().toStdString());
		if (own.kind == myobs::Switcher::TakeKind::Default)
			own = sw->DefaultTake();
		else
			own.ms = (uint32_t)std::clamp(myobs::ArgInt(a, 1, 0), 0, 60000);
		return sw->Take(pv, own);
	});
	bus.Register("program/fade", [sw, fadeMs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		if (i < 0)
			return false;
		sw->SetPreview(i);
		sw->Fade((uint32_t)std::clamp(myobs::ArgInt(a, 1, fadeMs ? (int)fadeMs() : 500), 1, 60000));
		return true;
	});
	bus.Register("record/toggle", [inputs](const CommandArgs &) {
		inputs->ToggleRecording();
		return true;
	});
	bus.Register("record/start", [inputs](const CommandArgs &) {
		if (!inputs->Recording())
			inputs->ToggleRecording();
		return true;
	});
	bus.Register("record/stop", [inputs](const CommandArgs &) {
		if (inputs->Recording())
			inputs->ToggleRecording();
		return true;
	});
	/* streaming (streams.hpp): all platforms, or one by its id */
	bus.Register("stream/start", [inputs](const CommandArgs &a) {
		if (!inputs->Streams())
			return false;
		if (a.empty())
			inputs->Streams()->StartAll();
		else
			inputs->Streams()->StartOne(QString::fromStdString(a[0].text));
		return true;
	});
	bus.Register("stream/stop", [inputs](const CommandArgs &a) {
		if (!inputs->Streams())
			return false;
		if (a.empty())
			inputs->Streams()->StopAll();
		else
			inputs->Streams()->StopOne(QString::fromStdString(a[0].text));
		return true;
	});
	bus.Register("stream/toggle", [inputs](const CommandArgs &) {
		if (!inputs->Streams())
			return false;
		inputs->Streams()->ToggleAll();
		return true;
	});
	/* overlays: overlay <channel 1-4> show|hide|toggle [input] | input <input> | transition cut|fade|slide [ms] */
	bus.Register("overlay", [sw](const CommandArgs &a) {
		const int ch = myobs::ArgInt(a, 0, 0) - 1;
		if (ch < 0 || ch >= myobs::kOverlayChannels)
			return false;
		const QString op = QString::fromStdString(myobs::ArgText(a, 1, "toggle")).trimmed().toLower();
		const bool hasInput = a.size() > 2;
		const int i = hasInput ? FindInput(sw, a, 2) : -1;
		if (hasInput && i < 0 && op != "transition")
			return false;
		if (op == "show" || op == "on" || op == "показать") {
			if (i < 0 && sw->OverlayInput(ch) < 0)
				return false;
			sw->OverlayShow(ch, i);
		} else if (op == "hide" || op == "off" || op == "убрать") {
			sw->OverlayHide(ch);
		} else if (op == "toggle") {
			if (i < 0 && sw->OverlayInput(ch) < 0)
				return false;
			sw->OverlayToggle(ch, i);
		} else if (op == "assign" || op == "one") { /* a tile's button: the input in this channel only */
			if (i < 0)
				return false;
			sw->OverlayAssign(ch, i);
		} else if (op == "input") {
			if (i < 0)
				return false;
			sw->OverlaySetInput(ch, i);
		} else if (op == "transition") {
			const QString t = QString::fromStdString(myobs::ArgText(a, 2, "fade")).trimmed().toLower();
			const myobs::OverlayTransition tr = t == "cut"     ? myobs::OverlayTransition::Cut
							    : t == "slide" ? myobs::OverlayTransition::Slide
									   : myobs::OverlayTransition::Fade;
			sw->SetOverlayTransition(ch, tr, (uint32_t)std::clamp(myobs::ArgInt(a, 3, (int)sw->OverlayMs(ch)), 1, 60000));
			overlaysui::SaveSettings(sw, ch);
			return true;
		} else {
			return false;
		}
		if (i >= 0)
			overlaysui::SaveSettings(sw, ch, i);
		return true;
	});
	/* overlay/preview <channel> [input] [on|off|toggle]: the channel over PREVIEW only (vMix: right click) */
	bus.Register("overlay/preview", [sw](const CommandArgs &a) {
		const int ch = myobs::ArgInt(a, 0, 0) - 1;
		if (ch < 0 || ch >= myobs::kOverlayChannels)
			return false;
		auto stateOf = [](const std::string &text) {
			const QString w = QString::fromStdString(text).trimmed().toLower();
			return w == "on" ? 1 : w == "off" ? 0 : w == "toggle" || w.isEmpty() ? 2 : -1;
		};
		int index = -1, op = 2;
		size_t next = 1;
		if (a.size() > 1) {
			const std::string w = myobs::ArgText(a, 1, "");
			if (stateOf(w) >= 0 && !QString::fromStdString(w).trimmed().isEmpty()) {
				op = stateOf(w); /* overlay/preview 2 on */
				next = a.size();
			} else {
				if (!QString::fromStdString(w).trimmed().isEmpty()) {
					index = FindInput(sw, a, 1);
					if (index < 0)
						return false;
				}
				next = 2;
			}
		}
		if (a.size() > next) {
			op = stateOf(myobs::ArgText(a, next, "toggle"));
			if (op < 0)
				return false;
		}
		return sw->OverlayPreview(ch, index, op);
	});
	/* input/move <input> <position>: like dragging its tile (numbers = positions, like vMix MoveInput) */
	bus.Register("input/move", [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		const int to = std::clamp(myobs::ArgInt(a, 1, 0), 1, std::max(1, sw->InputCount())) - 1;
		if (i < 0 || !inputs)
			return false;
		return i == to || inputs->MoveInput(i, to);
	});
	bus.Register("record/input", [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		if (i < 0)
			return false;
		return inputs->SetInputRecording(i, Flag(a, 1, inputs->InputRecording(i)));
	});
	bus.Register("screens/off", [inputs](const CommandArgs &) {
		inputs->ScreensOff();
		return true;
	});
	bus.Register("screen", [sw, inputs](const CommandArgs &a) {
		const int n = myobs::ArgInt(a, 0, -1);
		const QString what = QString::fromStdString(myobs::ArgText(a, 1));
		return inputs->Screens() && inputs->Screens()->SetByNumber(n, what, FindInput(sw, a, 1));
	});
	/* screen/input <n> <input>: an input on a screen (the picker offers the input list) */
	bus.Register("screen/input", [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 1);
		return i >= 0 && inputs->Screens() && inputs->Screens()->SetByNumber(myobs::ArgInt(a, 0, -1), QString::number(i + 1), i);
	});
	/* screen buses (screens.hpp): screen/send <n> [input|preview] [default|cut|fade|merge] [ms]
	 * [default|restart|continue|offair] - the words may come in any order after the input; a number after
	 * the transition is its length */
	bus.Register("screen/send", [sw, inputs](const CommandArgs &a) {
		ScreenOutputs *out = inputs->Screens();
		const int n = myobs::ArgInt(a, 0, 0) - 1;
		if (!out || n < 0 || n >= myobs::ScreenBuses::kMax)
			return false;
		int input = sw->Preview();
		myobs::ScreenTransition tr = ScreenOutputs::DefaultTransition(n);
		uint32_t ms = ScreenOutputs::DefaultMs(n);
		myobs::ScreenPlay play = ScreenOutputs::DefaultPlay(n);
		for (size_t i = 1; i < a.size(); i++) {
			const std::string w = QString::fromStdString(a[i].text).trimmed().toLower().toStdString();
			myobs::ScreenTransition t;
			myobs::ScreenPlay p;
			if (w.empty() || w == "default")
				continue;
			if (i == 1 && w == "preview")
				input = sw->Preview();
			else if (i == 1 && w == "program")
				input = sw->Program();
			else if (myobs::ScreenTransitionFromName(w, t)) {
				tr = t;
			} else if (myobs::ScreenPlayFromName(w, p))
				play = p;
			else if (i > 1 && a[i].isNumber && a[i].number > 0)
				ms = (uint32_t)std::clamp(a[i].number, 1.0, 60000.0);
			else if (i == 1) {
				input = FindInput(sw, a, 1);
				if (input < 0)
					return false;
			} else
				return false;
		}
		if (input < 0)
			return false;
		QString note;
		const auto r = out->Send(n, input, tr, ms, play, &note);
		if (!note.isEmpty() && inputs->ScreenStrip())
			inputs->ScreenStrip()->Note(note);
		return r == myobs::ScreenBuses::SendResult::Ok || r == myobs::ScreenBuses::SendResult::RestartsProgram;
	});
	bus.Register("screen/fade", [](const CommandArgs &a) {
		const int n = myobs::ArgInt(a, 0, 0);
		const int ms = myobs::ArgInt(a, 1, n >= 1 ? (int)ScreenOutputs::DefaultMs(n - 1) : 500);
		return myobs::Commands().Run("screen/send", {n, "preview", "fade", std::max(1, ms)});
	});
	bus.Register("screen/black", [inputs](const CommandArgs &a) {
		const int n = myobs::ArgInt(a, 0, 0) - 1;
		return inputs->Screens() && inputs->Screens()->Black(n, (uint32_t)std::max(0, myobs::ArgInt(a, 1, 0)));
	});
	bus.Register("screen/sound", [inputs](const CommandArgs &a) {
		const int n = myobs::ArgInt(a, 0, 0) - 1;
		if (!inputs->Screens() || n < 0 || n >= myobs::ScreenBuses::kMax || a.size() < 2)
			return false;
		const QString w = QString::fromStdString(a[1].text).trimmed().toLower();
		int b = -1;
		if (w != "off" && w != QString::fromUtf8("выкл")) {
			b = FindBus(a, 1);
			if (b < 0)
				return false;
		}
		inputs->Screens()->SetSound(n, b);
		return true;
	});
	/* screen/ontop <n> [on|off|toggle], screen/cursor <n> [on|off|toggle] (on = the cursor is shown) */
	bus.Register("screen/ontop", [inputs](const CommandArgs &a) {
		return inputs->Screens() && inputs->Screens()->SetOptionByNumber(myobs::ArgInt(a, 0, -1), QString::fromStdString(myobs::ArgText(a, 1)), true);
	});
	bus.Register("screen/cursor", [inputs](const CommandArgs &a) {
		return inputs->Screens() && inputs->Screens()->SetOptionByNumber(myobs::ArgInt(a, 0, -1), QString::fromStdString(myobs::ArgText(a, 1)), false);
	});
	bus.Register("volume", [sw](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		const double db = myobs::ArgNumber(a, 1, std::nan(""));
		if (i < 0 || std::isnan(db))
			return false;
		OBSSourceAutoRelease src = obs_source_get_ref(sw->InputSource(i));
		if (!src)
			return false;
		const float target = (std::isinf(db) && db < 0) || db <= -89.99 ? 0.0f : (float)std::pow(10.0, std::min(db, myobs::kFaderMaxDb) / 20.0);
		/* the fader itself moves (engine, a step per audio tick), as with triggers */
		sw->Audio().RampVolume(src, target, (uint32_t)(std::clamp(myobs::ArgNumber(a, 2, 0.0), 0.0, 600.0) * 1000.0));
		return true;
	});
	/* audio <input> [on|off|toggle]: the «Звук» button (on = the sound goes; the source's mute inverted) */
	bus.Register("audio", [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		obs_source_t *src = i >= 0 ? sw->InputSource(i) : nullptr;
		if (!src)
			return false;
		obs_source_set_muted(src, !Flag(a, 1, !obs_source_muted(src)));
		inputs->ScheduleSave();
		return true;
	});
	/* channels <input> stereo|left|right|swap|mono: the input's channels block (a stereo mic with one live side) */
	bus.Register("channels", [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		obs_source_t *src = i >= 0 ? sw->InputSource(i) : nullptr;
		myobs::fx::ChannelMode m;
		if (!src || a.size() < 2 || !myobs::fx::ChannelModeFromKey(myobs::ArgText(a, 1).c_str(), m))
			return false;
		auto chain = myobs::fx::InputChain(src);
		myobs::fx::Params p = chain->Get();
		p.channels = m;
		chain->Set(p);
		inputs->ScheduleSave();
		return true;
	});
	/* reverb <input> on|off|toggle|<preset> [mix 0..100]: the input's reverb */
	bus.Register("reverb", [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		obs_source_t *src = i >= 0 ? sw->InputSource(i) : nullptr;
		if (!src || a.size() < 2)
			return false;
		auto chain = myobs::fx::InputChain(src);
		myobs::fx::Params p = chain->Get();
		const std::string w = myobs::ArgText(a, 1);
		if (w == "on" || w == "off" || w == "toggle")
			p.revOn = w == "on" ? true : w == "off" ? false : !p.revOn;
		else if (myobs::fx::ReverbPreset(w.c_str(), p))
			p.revOn = true;
		else
			return false;
		if (a.size() > 2)
			p.revMix = std::clamp(myobs::ArgNumber(a, 2, p.revMix * 100.0) / 100.0, 0.0, 1.0);
		chain->Set(p);
		inputs->ScheduleSave();
		return true;
	});
	/* mute <input> [1|0]: older name (saved hot keys, OSC set-ups), not in the catalogue any more */
	bus.Register("mute", [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		obs_source_t *src = i >= 0 ? sw->InputSource(i) : nullptr;
		if (!src)
			return false;
		obs_source_set_muted(src, Flag(a, 1, obs_source_muted(src)));
		inputs->ScheduleSave();
		return true;
	});
	bus.Register("bus", [sw](const CommandArgs &a) {
		const int b = FindBus(a, 0);
		const double db = myobs::ArgNumber(a, 1, std::nan(""));
		if (b < 0 || std::isnan(db))
			return false;
		const float target = std::isinf(db) && db < 0 ? 0.0f : (float)std::pow(10.0, std::min(db, myobs::kFaderMaxDb) / 20.0);
		Ramps::Get().Start("bus:" + std::to_string(b), target, myobs::ArgNumber(a, 2, 0.0),
				   [sw, b]() { return sw->Audio().BusLevel(b); },
				   [sw, b](float v) { sw->Audio().SetBusLevel(b, v); });
		return true;
	});
	bus.Register("bus/mute", [sw](const CommandArgs &a) {
		const int b = FindBus(a, 0);
		if (b < 0)
			return false;
		sw->Audio().SetBusMute(b, Flag(a, 1, sw->Audio().BusMute(b)));
		return true;
	});
	bus.Register("pfl", [sw](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		obs_source_t *src = i >= 0 ? sw->InputSource(i) : nullptr;
		if (!src || !myobs::SourceHasAudio(src))
			return false;
		sw->Audio().SetPfl(src, Flag(a, 1, sw->Audio().Pfl(src)));
		return true;
	});
	bus.Register("pfl/off", [sw](const CommandArgs &) { /* older name of solo/off */
		sw->Audio().ClearSolo();
		return true;
	});
	/* solo <input> [on|off|toggle|add]: on / toggle = only this one (like a click on S), add = with the others */
	bus.Register("solo", [sw](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		obs_source_t *src = i >= 0 ? sw->InputSource(i) : nullptr;
		if (!src || !myobs::SourceHasAudio(src))
			return false;
		myobs::AudioBus &au = sw->Audio();
		const QString op = QString::fromStdString(myobs::ArgText(a, 1, "toggle")).trimmed().toLower();
		if (op == "add") {
			au.SetSolo(src, true);
			return true;
		}
		const bool on = Flag(a, 1, au.Solo(src));
		if (on && op != "add") { /* exclusive */
			au.ClearSolo();
			au.SetSolo(src, true);
		} else {
			au.SetSolo(src, false);
		}
		return true;
	});
	bus.Register("solo/off", [sw](const CommandArgs &) {
		sw->Audio().ClearSolo();
		return true;
	});
	bus.Register("bus/solo", [sw](const CommandArgs &a) {
		const int b = FindBus(a, 0);
		if (b < 0)
			return false;
		sw->Audio().SetBusSolo(b, Flag(a, 1, sw->Audio().BusSolo(b)));
		return true;
	});
	bus.Register("bus/master", [sw](const CommandArgs &a) {
		const int b = FindBus(a, 0);
		if (b < 1)
			return false;
		const bool on = Flag(a, 1, sw->Audio().BusToMaster(b));
		sw->Audio().SetBusToMaster(b, on);
		SetBusBit("mixer/busToMaster", b, on, false);
		return true;
	});
	bus.Register("headphones/source", [sw](const CommandArgs &a) {
		const QString t = QString::fromStdString(myobs::ArgText(a, 0)).trimmed().toLower();
		const int b = t == "none" || t == "off" || t == "-1" ? -1 : FindBus(a, 0);
		if (b < 0 && t != "none" && t != "off" && t != "-1")
			return false;
		sound::SetHeadphonesSource(b);
		sw->Audio().SetMonitorBus(b);
		return true;
	});
	bus.Register("headphones/volume", [sw](const CommandArgs &a) {
		const double db = myobs::ArgNumber(a, 0, std::nan(""));
		if (std::isnan(db))
			return false;
		sound::SetHeadphonesDb(std::clamp(db, -90.0, 10.0));
		Ramps::Get().Start("headphones", sound::LinFromDb(std::clamp(db, -90.0, 10.0)), myobs::ArgNumber(a, 1, 0.0),
				   [sw]() { return sw->Audio().HeadphonesLevel(); },
				   [sw](float v) { sw->Audio().SetHeadphonesLevel(v); });
		return true;
	});
	bus.Register("headphones/device", [sw, inputs](const CommandArgs &a) {
		const QString dest = QString::fromStdString(myobs::ArgText(a, 0)).trimmed();
		const bool none = dest.isEmpty() || dest.compare("none", Qt::CaseInsensitive) == 0;
		const QString id = none ? QString() : FindDevice(dest);
		if (!none && id.isEmpty())
			return false;
		sound::SetHeadphonesDevice(id);
		if (!id.isEmpty())
			inputs->EnsureDevice(id);
		sw->Audio().SetPflSink(id.toStdString());
		return true;
	});
	auto inputSrc = [sw](const CommandArgs &a) -> obs_source_t * {
		const int i = FindInput(sw, a, 0);
		obs_source_t *src = i >= 0 ? sw->InputSource(i) : nullptr;
		return src && myobs::SourceHasAudio(src) ? src : nullptr;
	};
	bus.Register("gain", [sw, inputs, inputSrc](const CommandArgs &a) {
		obs_source_t *src = inputSrc(a);
		const double db = myobs::ArgNumber(a, 1, std::nan(""));
		if (!src || std::isnan(db))
			return false;
		sw->Audio().SetTrim(src, sound::LinFromDb(std::min(db, myobs::fx::kGainMaxDb)));
		inputs->ScheduleSave();
		return true;
	});
	bus.Register("balance", [sw, inputs, inputSrc](const CommandArgs &a) {
		obs_source_t *src = inputSrc(a);
		const double p = myobs::ArgNumber(a, 1, std::nan(""));
		if (!src || std::isnan(p))
			return false;
		sw->Audio().SetBalance(src, (float)std::clamp(p / 100.0, -1.0, 1.0));
		inputs->ScheduleSave();
		return true;
	});
	bus.Register("send", [sw, inputs, inputSrc](const CommandArgs &a) {
		obs_source_t *src = inputSrc(a);
		const int b = FindBus(a, 1);
		const double db = myobs::ArgNumber(a, 2, std::nan(""));
		if (!src || b < 0 || std::isnan(db))
			return false;
		sw->Audio().SetSendLevel(src, b, sound::LinFromDb(std::min(db, myobs::fx::kGainMaxDb)));
		inputs->ScheduleSave();
		return true;
	});
	bus.Register("delay", [inputs, inputSrc](const CommandArgs &a) {
		obs_source_t *src = inputSrc(a);
		const double ms = myobs::ArgNumber(a, 1, std::nan(""));
		if (!src || std::isnan(ms))
			return false;
		myobs::SetInputSoundDelayNs(src, (int64_t)(std::clamp(ms, 0.0, 2000.0) * 1e6)); /* + the AI key's share */
		inputs->ScheduleSave();
		return true;
	});
	bus.Register("effect", [inputs, inputSrc](const CommandArgs &a) {
		obs_source_t *src = inputSrc(a);
		const sound::Effect *e = sound::FindEffect(QString::fromStdString(myobs::ArgText(a, 1)));
		if (!src || !e)
			return false;
		if (!sound::SetEffect(src, *e, Flag(a, 2, sound::EffectOn(src, *e))))
			return false;
		inputs->ScheduleSave();
		return true;
	});
	/* aec <input> [on|off|toggle]: echo cancellation of the input (aec.hpp; its reference stays as set) */
	bus.Register("aec", [inputs, inputSrc](const CommandArgs &a) {
		obs_source_t *src = inputSrc(a);
		if (!src || !myobs::aec::Available())
			return false;
		myobs::fx::InputChain(src); /* the canceller is forgotten with the input */
		auto e = myobs::aec::ForInput(src);
		myobs::aec::Settings s = e->Get();
		s.on = Flag(a, 1, s.on);
		e->Set(s);
		inputs->ScheduleSave();
		return true;
	});
	bus.Register("bus/gain", [sw](const CommandArgs &a) {
		const int b = FindBus(a, 0);
		const double db = myobs::ArgNumber(a, 1, std::nan(""));
		if (b < 0 || std::isnan(db))
			return false;
		sw->Audio().BusFx(b)->SetTrim(sound::LinFromDb(std::min(db, myobs::fx::kGainMaxDb)));
		sound::SaveBusFx(sw->Audio());
		return true;
	});
	bus.Register("bus/fx", [sw](const CommandArgs &a) {
		const int b = FindBus(a, 0);
		if (b < 0)
			return false;
		auto chain = sw->Audio().BusFx(b);
		const QString key = QString::fromStdString(myobs::ArgText(a, 1));
		if (key.compare("all", Qt::CaseInsensitive) == 0) {
			myobs::fx::Params p = chain->Get();
			p.bypass = !Flag(a, 2, !p.bypass);
			chain->Set(p);
		} else {
			const sound::Effect *e = sound::FindEffect(key);
			if (!e)
				return false;
			sound::SetChainEffect(*chain, *e, Flag(a, 2, sound::ChainEffectOn(*chain, *e)));
		}
		sound::SaveBusFx(sw->Audio());
		return true;
	});
	bus.Register("route", [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		const int b = FindBus(a, 1);
		if (i < 0 || b < 0 || !sw->HasAudio(i))
			return false;
		inputs->SetInputRoute(i, b, Flag(a, 2, inputs->InputRoute(i, b)));
		return true;
	});
	/* automix <input> [on|off|toggle]: the «Автомикс» button (sound follows the picture); afv = older name */
	auto automix = [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		if (i < 0 || !sw->HasAudio(i))
			return false;
		inputs->SetInputAutomix(i, Flag(a, 1, inputs->InputAutomix(i)));
		return true;
	};
	bus.Register("automix", automix);
	bus.Register("afv", automix);
	/* call/quality <input> <low|medium|high|max>: what the guest is asked to send (calls) */
	bus.Register("call/quality", [sw](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		obs_source_t *src = i >= 0 ? sw->InputSource(i) : nullptr;
		const int q = myobs::Calls::QualityFromText(myobs::ArgText(a, 1, "medium"));
		if (!src || !myobs::Calls::IsCall(src) || q < 0)
			return false;
		myobs::Calls::SetQuality(src, q);
		return true;
	});
	/* call/return <call> <source> [input|screen]: what the guest sees (live; the link and connection stay) */
	bus.Register("call/return", [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		obs_source_t *call = i >= 0 ? sw->InputSource(i) : nullptr;
		if (!call || !myobs::Calls::IsCall(call))
			return false;
		using V = myobs::ReturnVideo;
		myobs::CallReturn r = myobs::Calls::Get().Return(call);
		r.video = true;
		r.input = nullptr;
		r.screen = 0;
		int v = myobs::Calls::ReturnVideoFromText(myobs::ArgText(a, 1));
		if (v < 0) { /* «call/return 5 2»: an input straight away */
			const int j = FindInput(sw, a, 1);
			if (j < 0)
				return false;
			v = (int)V::Input;
			r.input = sw->InputSource(j);
		} else if (v == (int)V::Input) {
			const int j = FindInput(sw, a, 2);
			if (j < 0)
				return false;
			r.input = sw->InputSource(j);
		} else if (v == (int)V::Screen) {
			const int n = myobs::ArgInt(a, 2, 1);
			if (n < 1 || n > myobs::ScreenBuses::kMax)
				return false;
			r.screen = n - 1;
		}
		if (v == (int)V::Input && (!r.input || r.input == call))
			return false;
		r.source = (V)v;
		myobs::Calls::Get().SetReturn(call, r);
		myobs::Calls::SaveReturnSettings(call, r);
		myobs::Calls::Get().Update();
		if (inputs)
			inputs->CallSettingsChanged();
		return true;
	});
	/* call/sound <call> <bus|none> [minus|full]: what the guest hears (short crossfade) */
	bus.Register("call/sound", [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		obs_source_t *call = i >= 0 ? sw->InputSource(i) : nullptr;
		if (!call || !myobs::Calls::IsCall(call))
			return false;
		const QString what = QString::fromStdString(myobs::ArgText(a, 1)).trimmed().toLower();
		const bool none = what == "none" || what == "off" || what == "silence";
		const int b = none ? myobs::kGuestBusNone : FindBus(a, 1);
		if (!none && b < 0)
			return false;
		const QString mix = QString::fromStdString(myobs::ArgText(a, 2, "minus")).trimmed().toLower();
		if (mix != "minus" && mix != "full")
			return false;
		callsui::SetSound(call, b < 0 ? -1 : callsui::SoundKey(b, mix == "minus"), callsui::Ctx{});
		if (inputs)
			inputs->CallSettingsChanged();
		return true;
	});
	/* call/format <call> <format> [fill|fit]: the guest's format (asked on his page, kept by the program) */
	bus.Register("call/format", [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		obs_source_t *call = i >= 0 ? sw->InputSource(i) : nullptr;
		const int f = myobs::GuestFormatFromText(myobs::ArgText(a, 1));
		if (!call || !myobs::Calls::IsCall(call) || f < 0)
			return false;
		myobs::GuestFit fit = myobs::CallGuestFit(call);
		if (a.size() > 2) {
			const QString t = QString::fromStdString(myobs::ArgText(a, 2)).trimmed().toLower();
			if (t != "fill" && t != "fit")
				return false;
			fit = t == "fit" ? myobs::GuestFit::Fit : myobs::GuestFit::Fill;
		}
		myobs::SetCallGuestFormat(call, (myobs::GuestFormat)f, fit);
		if (inputs)
			inputs->CallSettingsChanged();
		return true;
	});
	/* call/copylink <input>: the guest link to the clipboard */
	bus.Register("call/copylink", [sw](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		obs_source_t *src = i >= 0 ? sw->InputSource(i) : nullptr;
		if (!src || !myobs::Calls::IsCall(src))
			return false;
		const QString link = callsui::Link(src);
		if (link.isEmpty())
			return false;
		QGuiApplication::clipboard()->setText(link);
		return true;
	});
	/* bus/device <bus> <device|stream|calls> [on|off|toggle]: where a bus goes (the mixer's «→» menu) */
	bus.Register("bus/device", [sw, inputs](const CommandArgs &a) {
		const int b = FindBus(a, 0);
		const QString dest = QString::fromStdString(myobs::ArgText(a, 1)).trimmed();
		if (b < 0 || dest.isEmpty())
			return false;
		myobs::AudioBus &audio = sw->Audio();
		const QString lower = dest.toLower();
		if (lower == "stream" || lower == "record" || lower == "output") {
			const bool on = Flag(a, 2, audio.BusToOutput(b));
			audio.SetBusToOutput(b, on);
			SetBusBit("mixer/busOutput", b, on, true);
			return true;
		}
		if (lower == "calls" || lower == "allcalls") {
			const bool on = Flag(a, 2, audio.BusToAllCalls(b));
			audio.SetBusToAllCalls(b, on);
			SetBusBit("mixer/busAllCalls", b, on, false);
			return true;
		}
		const QString id = FindDevice(dest);
		if (id.isEmpty())
			return false;
		inputs->SetBusDeviceSend(b, id, Flag(a, 2, inputs->BusDeviceSend(b, id)));
		return true;
	});
	bus.Register("trigger", [sw](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		myobs::TriggerEvent ev;
		if (i < 0 || !myobs::TriggerEventFromWord(myobs::ArgText(a, 1, "onair"), ev) || myobs::IsGlobalEvent(ev))
			return false;
		return sw->FireInputTriggers(i, ev);
	});
	bus.Register("trigger/global", [sw](const CommandArgs &a) {
		myobs::TriggerEvent ev;
		if (!myobs::TriggerEventFromWord(myobs::ArgText(a, 0), ev) || !myobs::IsGlobalEvent(ev))
			return false;
		return sw->FireGlobalTriggers(ev);
	});
	bus.Register("triggers/global", [inputs](const CommandArgs &) {
		QMetaObject::invokeMethod(inputs, [inputs]() { inputs->OpenGlobalTriggers(); }, Qt::QueuedConnection);
		return true;
	});
	bus.Register("triggers/edit", [sw, inputs](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		if (i < 0)
			return false;
		QMetaObject::invokeMethod(inputs, [inputs, i]() { inputs->OpenTriggers(i); }, Qt::QueuedConnection);
		return true;
	});
	/* media/play|pause|stop|restart|toggle <input> (off air), overlay/off [all|1–4] */
	myobs::RegisterMediaCommands(sw);
	/* pdf/next|prev|first|last|page (the «PDF» input, pdf_ui.hpp) */
	pdfui::RegisterCommands(sw);
	/* osc/send <target> <address> [args…] (show control, core/osc.hpp) */
	myobs::RegisterOscCommands();
	/* titles and timers (titles_ui.hpp) */
	/* studio <input> <angle> [speed]: the «3D студия» camera (core/studio.hpp) */
	bus.Register("studio", [sw](const CommandArgs &a) {
		const int i = FindInput(sw, a, 0);
		obs_source_t *src = i >= 0 ? sw->InputSource(i) : nullptr;
		if (!src || !myobs::IsStudio(src) || a.size() < 2)
			return false;
		const std::string word = a[1].isNumber ? std::to_string(std::lround(a[1].number)) : a[1].text;
		const int angle = myobs::StudioAngleFromText(myobs::StudioTemplateOf(src), word, myobs::StudioAngleOf(src));
		/* no speed given (a hot key of a studio's angle button): the speed chosen on the studio's panel */
		myobs::StudioSpeed speed = (myobs::StudioSpeed)std::clamp(QSettings().value("studio/speed", 2).toInt(), 0, 3);
		if (a.size() > 2 && !myobs::StudioSpeedFromName(myobs::ArgText(a, 2), speed))
			return false;
		return angle >= 0 && myobs::SetStudioAngle(src, angle, myobs::StudioSpeedMs(speed));
	});
	bus.Register("timer", [sw](const CommandArgs &a) { return titlesui::TimerCommand(sw, FindInput(sw, a, 0), a); });
	bus.Register("title", [sw](const CommandArgs &a) { return titlesui::TitleCommand(sw, FindInput(sw, a, 0), a); });
	bus.Register("title/set", [sw](const CommandArgs &a) { return titlesui::FieldCommand(sw, FindInput(sw, a, 0), a); });
	bus.Register("title/next", [sw](const CommandArgs &a) { return titlesui::RowCommand(sw, FindInput(sw, a, 0), "next"); });
	bus.Register("title/prev", [sw](const CommandArgs &a) { return titlesui::RowCommand(sw, FindInput(sw, a, 0), "prev"); });
	bus.Register("title/row", [sw](const CommandArgs &a) { return titlesui::RowCommand(sw, FindInput(sw, a, 0), myobs::ArgText(a, 1, "next")); });
	bus.Register("tab", [inputs](const CommandArgs &a) {
		const QString name = QString::fromStdString(myobs::ArgText(a, 0, "0"));
		return inputs->SelectTab(name == "Все" || name.compare("all", Qt::CaseInsensitive) == 0 || name == TR("Inputs", "All") ? QString("0")
															  : name);
	});
	clipsui::RegisterCommands(sw); /* category «Клипы»: play, pause, seek, in / out, mode */
	zoomui::RegisterCommands(sw); /* category «Zoom»: join / leave, participant, sound, return feed, chat */
	bus.SetListener([](const std::string &name, const CommandArgs &a, bool ok) {
		std::string line = name;
		for (const myobs::CommandArg &x : a)
			line += x.isNumber ? " " + x.text : " \"" + x.text + "\"";
		blog(ok ? LOG_DEBUG : LOG_WARNING, "command %s%s", line.c_str(), ok ? "" : " - not done");
	});
}

} // namespace control
