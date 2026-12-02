/* Trigger editor of an input (right button on a tile → «Триггеры…»), after the concept sketch:
 * sections «Когда уходит в эфир», «Когда уходит из эфира» and, for clips, «Когда видео закончилось»,
 * with rows of actions:
 *   [Действие] [Цель] [Значение / экран / переход] [из тишины] [за, с] [через, с] [×]
 * Also JSON (de)serialisation; targets are saved by input position. */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>


#include "audiowidgets.hpp"
#include "calls.hpp"
#include "program.hpp"
#include "layers.hpp"
#include "triggers.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <vector>

namespace triggersui {

struct InputRef {
	QString name;
	obs_source_t *source;
};

inline int IndexOf(const std::vector<InputRef> &inputs, obs_source_t *s)
{
	for (size_t i = 0; i < inputs.size(); i++)
		if (inputs[i].source == s)
			return (int)i;
	return -1;
}

inline QJsonArray ToJson(const std::vector<myobs::Trigger> &triggers, const std::vector<InputRef> &inputs)
{
	QJsonArray arr;
	for (const myobs::Trigger &t : triggers) {
		QJsonArray actions;
		for (const myobs::TriggerAction &a : t.actions) {
			QJsonObject o;
			o["kind"] = (int)a.kind;
			o["target"] = a.target ? IndexOf(inputs, a.target) : -1;
			o["level"] = (int)a.level;
			o["db"] = a.db;
			o["fromSilence"] = a.fromSilence;
			o["ramp"] = a.rampSec;
			o["delay"] = a.delaySec;
			o["transitionMs"] = (int)a.transitionMs;
			o["screen"] = QString::fromStdString(a.screen);
			o["overlayChannel"] = a.overlayChannel;
			o["overlayShow"] = a.overlayShow;
			o["recordOp"] = (int)a.recordOp;
			o["airTransition"] = (int)a.airTransition;
			o["guestVideo"] = (int)a.guestVideo;
			o["guestInput"] = a.guestInput ? IndexOf(inputs, a.guestInput) : -1;
			o["guestBus"] = a.guestBus;
			o["bus"] = a.bus;
			o["routeOn"] = a.routeOn;
			o["layer"] = a.layer;
			o["layerOp"] = (int)a.layerOp;
			actions.append(o);
		}
		arr.append(QJsonObject{{"event", (int)t.event}, {"actions", actions}, {"seconds", t.seconds}});
	}
	return arr;
}

inline std::vector<myobs::Trigger> FromJson(const QJsonArray &arr, const std::vector<InputRef> &inputs)
{
	std::vector<myobs::Trigger> out;
	for (const auto &v : arr) {
		const QJsonObject t = v.toObject();
		myobs::Trigger trig;
		trig.event = (myobs::TriggerEvent)std::clamp(t["event"].toInt(), 0, myobs::kTriggerEvents - 1);
		trig.seconds = std::max(1, t["seconds"].toInt(10));
		for (const auto &av : t["actions"].toArray()) {
			const QJsonObject o = av.toObject();
			myobs::TriggerAction a;
			a.kind = (myobs::TriggerAction::Kind)o["kind"].toInt();
			const int target = o["target"].toInt(-1);
			a.target = target >= 0 && target < (int)inputs.size() ? inputs[target].source : nullptr;
			if (target >= 0 && !a.target)
				continue; /* the target input is gone */
			a.level = (myobs::TriggerAction::Level)o["level"].toInt();
			a.db = o["db"].toDouble();
			a.fromSilence = o["fromSilence"].toBool();
			a.rampSec = o["ramp"].toDouble(1.0);
			a.delaySec = o["delay"].toDouble(0.0);
			a.transitionMs = (uint32_t)o["transitionMs"].toInt(0);
			a.screen = o["screen"].toString().toStdString();
			a.overlayChannel = std::clamp(o["overlayChannel"].toInt(0), 0, myobs::kOverlayChannels - 1);
			a.overlayShow = o["overlayShow"].toBool(true);
			a.recordOp = (myobs::TriggerAction::RecordOp)std::clamp(o["recordOp"].toInt(0), 0, 3);
			a.airTransition = (myobs::TriggerAction::AirTransition)std::clamp(o["airTransition"].toInt(0), 0, 6);
			a.guestVideo = (myobs::ReturnVideo)std::clamp(o["guestVideo"].toInt(0), 0, 5);
			const int gi = o["guestInput"].toInt(-1);
			a.guestInput = gi >= 0 && gi < (int)inputs.size() ? inputs[gi].source : nullptr;
			a.guestBus = std::clamp(o["guestBus"].toInt(myobs::kGuestBusKeep), myobs::kGuestBusNone, myobs::kMaxBuses - 1);
			a.bus = std::clamp(o["bus"].toInt(0), 0, myobs::kMaxBuses - 1);
			a.routeOn = o["routeOn"].toBool(true);
			a.layer = std::clamp(o["layer"].toInt(0), 0, myobs::kMaxLayers - 1);
			a.layerOp = (myobs::TriggerAction::LayerOp)std::clamp(o["layerOp"].toInt(2), 0, 2);
			if (a.kind == myobs::TriggerAction::Kind::SendToGuest && a.guestVideo == myobs::ReturnVideo::Input && !a.guestInput)
				a.guestVideo = myobs::ReturnVideo::None; /* the input sent to the guest is gone */
			trig.actions.push_back(a);
		}
		out.push_back(trig);
	}
	return out;
}

/* Edits `triggers` in place; returns true on OK. screens: (id, title). media: the input is a clip
 * (the «video ended» section is shown). timer: the input shows a timer (the sections «timer at zero»
 * and «N seconds left», several of the latter with their own N). */
inline bool Edit(QWidget *parent, const QString &inputName, std::vector<myobs::Trigger> &triggers,
		 const std::vector<InputRef> &inputs, const std::vector<std::pair<QString, QString>> &screens,
		 bool media = false, bool timer = false, bool zoom = false)
{
	using A = myobs::TriggerAction;
	using E = myobs::TriggerEvent;
	/* working copy: one group per event (TimerLeft: one per number of seconds) */
	struct Group {
		E event;
		int seconds = 10;
		std::vector<A> actions;
	};
	std::vector<Group> groups;
	for (int ev = 0; ev < myobs::kTriggerEvents; ev++)
		if ((E)ev != E::TimerLeft)
			groups.push_back({(E)ev, 10, {}});
	for (const myobs::Trigger &t : triggers) {
		Group *g = nullptr;
		for (Group &x : groups)
			if (x.event == t.event && (t.event != E::TimerLeft || x.seconds == t.seconds))
				g = &x;
		if (!g) {
			groups.push_back({t.event, t.seconds, {}});
			g = &groups.back();
		}
		g->actions.insert(g->actions.end(), t.actions.begin(), t.actions.end());
	}
	if (timer && std::none_of(groups.begin(), groups.end(), [](const Group &x) { return x.event == E::TimerLeft; }))
		groups.push_back({E::TimerLeft, 10, {}});

	QDialog d(parent);
	d.setWindowTitle(TR("Triggers", "Triggers — %1").arg(inputName));
	auto *root = new QVBoxLayout(&d);
	auto *scroll = new QScrollArea(&d);
	scroll->setWidgetResizable(true);
	auto *host = new QWidget(scroll);
	scroll->setWidget(host);
	root->addWidget(scroll, 1);
	auto *grid = new QGridLayout(host);
	grid->setHorizontalSpacing(6);

	std::function<void()> rebuild;
	rebuild = [&]() {
		while (QLayoutItem *item = grid->takeAt(0)) {
			if (item->widget())
				item->widget()->deleteLater();
			delete item;
		}
		int row = 0;
		const QString titles[myobs::kTriggerEvents] = {TR("Triggers", "When it goes on air"), TR("Triggers", "When it goes off air"),
								   TR("Triggers", "When the video has ended"), TR("Triggers", "When the timer reaches zero"),
								   TR("Triggers", "When the timer has N seconds left"),
								   TR("Zoom", "When the participant becomes the active speaker"),
								   TR("Zoom", "When the participant raises a hand"),
								   TR("Zoom", "When the participant joins the meeting"),
								   TR("Zoom", "When the participant leaves the meeting")};
		for (size_t g = 0; g < groups.size(); g++) {
			const E ev = groups[g].event;
			if (ev == E::VideoEnded && !media && groups[g].actions.empty())
				continue; /* only clips end */
			if ((ev == E::TimerZero || ev == E::TimerLeft) && !timer && groups[g].actions.empty())
				continue; /* only titles with a timer count */
			if ((ev == E::ZoomSpeaker || ev == E::ZoomHand || ev == E::ZoomJoined || ev == E::ZoomLeft) && !zoom &&
			    groups[g].actions.empty())
				continue; /* only Zoom inputs have participants */
			if (ev == E::TimerLeft) { /* «Когда осталось [10] с» */
				auto *head = new QWidget(host);
				auto *hl = new QHBoxLayout(head);
				hl->setContentsMargins(0, 0, 0, 0);
				hl->addWidget(new QLabel(QString("<b>%1</b>").arg(TR("Triggers", "When the timer has")), head));
				auto *sec = new QSpinBox(head);
				sec->setRange(1, 86400);
				sec->setSuffix(TR("Triggers", " s left"));
				sec->setValue(groups[g].seconds);
				sec->setToolTip(TR("Triggers", "Fires on the frame the timer reaches this many seconds left (also with «to a time of day»)"));
				hl->addWidget(sec);
				hl->addStretch(1);
				QObject::connect(sec, &QSpinBox::valueChanged, &d, [&, g](int v) { groups[g].seconds = v; });
				grid->addWidget(head, row, 0, 1, 4);
				auto *more = new QPushButton(TR("Triggers", "+ Another «seconds left»"), host);
				more->setToolTip(TR("Triggers", "One more moment before zero with its own actions (e.g. 60 s and 10 s)"));
				grid->addWidget(more, row, 4, 1, 2);
				QObject::connect(more, &QPushButton::clicked, &d, [&]() {
					groups.push_back({E::TimerLeft, 5, {}});
					QMetaObject::invokeMethod(&d, [&]() { rebuild(); }, Qt::QueuedConnection);
				});
			} else {
				auto *title = new QLabel(QString("<b>%1</b>").arg(titles[(int)ev]), host);
				grid->addWidget(title, row, 0, 1, 4);
			}
			auto *add = new QPushButton(TR("Triggers", "+ Action"), host);
			grid->addWidget(add, row, 6, 1, 2);
			QObject::connect(add, &QPushButton::clicked, &d, [&, g]() {
				groups[g].actions.push_back(A{});
				QMetaObject::invokeMethod(&d, [&]() { rebuild(); }, Qt::QueuedConnection);
			});
			row++;
			for (size_t k = 0; k < groups[g].actions.size(); k++) {
				A *a = &groups[g].actions[k];
				auto *kind = new QComboBox(host);
				kind->addItem(TR("Triggers", "Sound: volume"), (int)A::Kind::Volume);
				kind->addItem(TR("Triggers", "Go to air"), (int)A::Kind::GoOnAir);
				kind->addItem(TR("Triggers", "Screen: show"), (int)A::Kind::ShowScreen);
				kind->addItem(TR("Triggers", "Overlay"), (int)A::Kind::Overlay);
				kind->addItem(TR("Triggers", "Recording"), (int)A::Kind::Record);
				kind->addItem(TR("Triggers", "Send to the guest"), (int)A::Kind::SendToGuest);
				kind->addItem(TR("Triggers", "Sound route"), (int)A::Kind::Route);
				kind->addItem(TR("Triggers", "Layer"), (int)A::Kind::Layer);
				kind->setCurrentIndex(kind->findData((int)a->kind));
				auto *target = new QComboBox(host);
				target->addItem(TR("Triggers", "this input"), -1);
				for (size_t i = 0; i < inputs.size(); i++)
					target->addItem(inputs[i].name, (int)i);
				target->setCurrentIndex(std::max(0, target->findData(a->target ? IndexOf(inputs, a->target) : -1)));
				grid->addWidget(kind, row, 0);
				grid->addWidget(target, row, 1);
				QObject::connect(kind, &QComboBox::currentIndexChanged, &d, [&, a, kind]() {
					a->kind = (A::Kind)kind->currentData().toInt();
					QMetaObject::invokeMethod(&d, [&]() { rebuild(); }, Qt::QueuedConnection);
				});
				QObject::connect(target, &QComboBox::currentIndexChanged, &d, [a, target, &inputs]() {
					const int i = target->currentData().toInt();
					a->target = i >= 0 ? inputs[i].source : nullptr;
				});
				if (a->kind == A::Kind::Volume) {
					auto *level = new QComboBox(host);
					level->addItem(TR("Triggers", "off (−∞)"), (int)A::Level::Off);
					level->addItem(TR("Triggers", "as it was"), (int)A::Level::Restore);
					level->addItem(TR("Triggers", "level, dB"), (int)A::Level::Db);
					level->setCurrentIndex(level->findData((int)a->level));
					auto *db = new QDoubleSpinBox(host);
					db->setRange(-60.0, 12.0);
					db->setSuffix(TR("Triggers", " dB"));
					db->setValue(a->db);
					db->setEnabled(a->level == A::Level::Db);
					auto *fromSilence = new QCheckBox(TR("Triggers", "from silence"), host);
					fromSilence->setChecked(a->fromSilence);
					fromSilence->setToolTip(TR("Triggers", "Start from silence: the input fades in"));
					auto *ramp = new QDoubleSpinBox(host);
					ramp->setRange(0.0, 60.0);
					ramp->setSingleStep(0.5);
					ramp->setPrefix(TR("Triggers", "over "));
					ramp->setSuffix(TR("Triggers", " s"));
					ramp->setValue(a->rampSec);
					grid->addWidget(level, row, 2);
					grid->addWidget(db, row, 3);
					grid->addWidget(fromSilence, row, 4);
					grid->addWidget(ramp, row, 5);
					QObject::connect(level, &QComboBox::currentIndexChanged, &d, [a, level, db]() {
						a->level = (A::Level)level->currentData().toInt();
						db->setEnabled(a->level == A::Level::Db);
					});
					QObject::connect(db, &QDoubleSpinBox::valueChanged, &d, [a](double v) { a->db = v; });
					QObject::connect(fromSilence, &QCheckBox::toggled, &d, [a](bool v) { a->fromSilence = v; });
					QObject::connect(ramp, &QDoubleSpinBox::valueChanged, &d, [a](double v) { a->rampSec = v; });
				} else if (a->kind == A::Kind::GoOnAir) {
					using T = A::AirTransition;
					if (a->airTransition == T::Auto) /* older projects: FADE with a length, else CUT */
						a->airTransition = a->transitionMs ? T::Fade : T::Cut;
					auto *how = new QComboBox(host);
					how->addItem(TR("Triggers", "Default"), (int)T::Default); /* the input's own, else the program's default */
					how->addItem("CUT", (int)T::Cut);
					how->addItem("FADE", (int)T::Fade);
					how->addItem("MERGE", (int)T::Merge);
					how->addItem(TR("Triggers", "Stinger 1"), (int)T::Stinger1);
					how->addItem(TR("Triggers", "Stinger 2"), (int)T::Stinger2);
					how->setCurrentIndex(std::max(0, how->findData((int)a->airTransition)));
					how->setToolTip(TR("Triggers", "How the target goes on air; a stinger uses its own file and cut "
								       "point (⚙ next to the stinger buttons)"));
					auto *tr = new QSpinBox(host);
					tr->setRange(40, 10000);
					tr->setSingleStep(100);
					tr->setSuffix(TR("Triggers", " ms"));
					const bool timed = a->airTransition == T::Fade || a->airTransition == T::Merge;
					if (timed && !a->transitionMs)
						a->transitionMs = a->airTransition == T::Merge ? 1000 : 500;
					tr->setValue(a->transitionMs ? (int)a->transitionMs : 500);
					tr->setEnabled(timed);
					grid->addWidget(how, row, 2);
					grid->addWidget(tr, row, 3);
					QObject::connect(how, &QComboBox::currentIndexChanged, &d, [a, how, tr]() {
						a->airTransition = (A::AirTransition)how->currentData().toInt();
						const bool timedNow = a->airTransition == T::Fade || a->airTransition == T::Merge;
						tr->setEnabled(timedNow);
						a->transitionMs = timedNow ? (uint32_t)tr->value() : 0;
					});
					QObject::connect(tr, &QSpinBox::valueChanged, &d, [a](int v) {
						if (a->airTransition == T::Fade || a->airTransition == T::Merge)
							a->transitionMs = (uint32_t)v;
					});
				} else if (a->kind == A::Kind::SendToGuest) {
					/* «Цель» is the call; what it gets back: picture and sound */
					if (!a->target || !myobs::Calls::IsCall(a->target))
						for (const InputRef &r : inputs)
							if (myobs::Calls::IsCall(r.source)) {
								a->target = r.source;
								target->setCurrentIndex(std::max(0, target->findData(IndexOf(inputs, r.source))));
								break;
							}
					target->setToolTip(TR("Triggers", "The call (guest) that gets this return"));
					using V = myobs::ReturnVideo;
					auto *video = new QComboBox(host);
					video->addItem(TR("Triggers", "picture: program"), (int)V::Program);
					video->addItem(TR("Triggers", "picture: program without overlays"), (int)V::Clean);
					video->addItem(TR("Triggers", "picture: preview"), (int)V::Preview);
					video->addItem(TR("Triggers", "picture: multiview"), (int)V::Multiview);
					for (size_t i = 0; i < inputs.size(); i++)
						video->addItem(TR("Triggers", "picture: %1").arg(inputs[i].name), 100 + (int)i);
					video->addItem(TR("Triggers", "picture: none"), (int)V::None);
					const int vcur = a->guestVideo == V::Input ? 100 + IndexOf(inputs, a->guestInput) : (int)a->guestVideo;
					video->setCurrentIndex(std::max(0, video->findData(vcur)));
					video->setToolTip(TR("Triggers", "What the guest sees. The guest's link must carry a picture "
									 "(«Return to the guest» of the call: picture on)."));
					auto *bus = new QComboBox(host);
					bus->addItem(TR("Triggers", "sound: as it is"), myobs::kGuestBusKeep);
					for (int b = 0; b < audioui::BusCount(); b++)
						bus->addItem(b == 0 ? TR("Triggers", "sound: Master") : TR("Triggers", "sound: bus %1").arg(audioui::BusLetter(b)), b);
					bus->addItem(TR("Triggers", "sound: none"), myobs::kGuestBusNone);
					bus->setCurrentIndex(std::max(0, bus->findData(a->guestBus)));
					bus->setToolTip(TR("Triggers", "What the guest hears (the call itself is taken off that bus: mix-minus)"));
					grid->addWidget(video, row, 2, 1, 2);
					grid->addWidget(bus, row, 4, 1, 2);
					QObject::connect(video, &QComboBox::currentIndexChanged, &d, [a, video, &inputs]() {
						const int v = video->currentData().toInt();
						if (v >= 100) {
							a->guestVideo = V::Input;
							a->guestInput = inputs[(size_t)(v - 100)].source;
						} else {
							a->guestVideo = (V)v;
							a->guestInput = nullptr;
						}
					});
					QObject::connect(bus, &QComboBox::currentIndexChanged, &d,
							 [a, bus]() { a->guestBus = bus->currentData().toInt(); });
				} else if (a->kind == A::Kind::Overlay) {
					auto *channel = new QComboBox(host);
					for (int ch = 0; ch < myobs::kOverlayChannels; ch++)
						channel->addItem(TR("Triggers", "channel %1").arg(ch + 1), ch);
					channel->setCurrentIndex(std::clamp(a->overlayChannel, 0, myobs::kOverlayChannels - 1));
					auto *op = new QComboBox(host);
					op->addItem(TR("Triggers", "show the target"), true);
					op->addItem(TR("Triggers", "take off"), false);
					op->setCurrentIndex(a->overlayShow ? 0 : 1);
					op->setToolTip(TR("Triggers", "«show the target» puts the input from «Target» into the channel and shows it; «take off» takes the channel off (the target does not matter). The transition is a channel setting."));
					grid->addWidget(channel, row, 2);
					grid->addWidget(op, row, 3);
					QObject::connect(channel, &QComboBox::currentIndexChanged, &d,
							 [a, channel]() { a->overlayChannel = channel->currentData().toInt(); });
					QObject::connect(op, &QComboBox::currentIndexChanged, &d,
							 [a, op]() { a->overlayShow = op->currentData().toBool(); });
				} else if (a->kind == A::Kind::Layer) {
					auto *layer = new QComboBox(host);
					for (int s = 0; s < myobs::kMaxLayers; s++)
						layer->addItem(TR("Triggers", "layer %1").arg(s + 1), s);
					layer->setCurrentIndex(std::clamp(a->layer, 0, myobs::kMaxLayers - 1));
					auto *op = new QComboBox(host);
					op->addItem(TR("Triggers", "on"), (int)A::LayerOp::On);
					op->addItem(TR("Triggers", "off"), (int)A::LayerOp::Off);
					op->addItem(TR("Triggers", "toggle"), (int)A::LayerOp::Toggle);
					op->setCurrentIndex(std::max(0, op->findData((int)a->layerOp)));
					op->setToolTip(TR("Triggers", "A layer of the input from «Target» (Layers window) comes in or goes away with the layer's own transition"));
					grid->addWidget(layer, row, 2);
					grid->addWidget(op, row, 3);
					QObject::connect(layer, &QComboBox::currentIndexChanged, &d, [a, layer]() { a->layer = layer->currentData().toInt(); });
					QObject::connect(op, &QComboBox::currentIndexChanged, &d,
							 [a, op]() { a->layerOp = (A::LayerOp)op->currentData().toInt(); });
				} else if (a->kind == A::Kind::Route) {
					auto *bus = new QComboBox(host);
					for (int b = 0; b < audioui::BusCount(); b++)
						bus->addItem(b == 0 ? TR("Triggers", "to bus M (Master)") : TR("Triggers", "to bus %1").arg(audioui::BusLetter(b)), b);
					bus->setCurrentIndex(std::max(0, bus->findData(a->bus)));
					auto *op = new QComboBox(host);
					op->addItem(TR("Triggers", "on"), true);
					op->addItem(TR("Triggers", "off"), false);
					op->setCurrentIndex(a->routeOn ? 0 : 1);
					op->setToolTip(TR("Triggers", "The sound of the input from «Target» goes to the bus (on) or is taken off it (off) — like the M / A / B buttons"));
					grid->addWidget(bus, row, 2);
					grid->addWidget(op, row, 3);
					QObject::connect(bus, &QComboBox::currentIndexChanged, &d, [a, bus]() { a->bus = bus->currentData().toInt(); });
					QObject::connect(op, &QComboBox::currentIndexChanged, &d, [a, op]() { a->routeOn = op->currentData().toBool(); });
				} else if (a->kind == A::Kind::Record) {
					auto *op = new QComboBox(host);
					op->addItem(TR("Triggers", "program recording: start"), (int)A::RecordOp::ProgramStart);
					op->addItem(TR("Triggers", "program recording: stop"), (int)A::RecordOp::ProgramStop);
					op->addItem(TR("Triggers", "separate recording of the target: start"), (int)A::RecordOp::InputStart);
					op->addItem(TR("Triggers", "separate recording of the target: stop"), (int)A::RecordOp::InputStop);
					op->setCurrentIndex(std::max(0, op->findData((int)a->recordOp)));
					op->setToolTip(TR("Triggers", "Program recording (the «● Record» button) or the separate recording of the input from «Target» (● REC on the tile)"));
					grid->addWidget(op, row, 2, 1, 2);
					QObject::connect(op, &QComboBox::currentIndexChanged, &d,
							 [a, op]() { a->recordOp = (A::RecordOp)op->currentData().toInt(); });
				} else {
					auto *screen = new QComboBox(host);
					for (auto &[id, name] : screens)
						screen->addItem(name, id);
					screen->setCurrentIndex(std::max(0, screen->findData(QString::fromStdString(a->screen))));
					if (a->screen.empty() && screen->count())
						a->screen = screen->currentData().toString().toStdString();
					grid->addWidget(screen, row, 2, 1, 2);
					QObject::connect(screen, &QComboBox::currentIndexChanged, &d, [a, screen]() {
						a->screen = screen->currentData().toString().toStdString();
					});
				}
				auto *delay = new QDoubleSpinBox(host);
				delay->setRange(0.0, 3600.0);
				delay->setSingleStep(0.5);
				delay->setPrefix(TR("Triggers", "after "));
				delay->setSuffix(TR("Triggers", " s"));
				delay->setValue(a->delaySec);
				grid->addWidget(delay, row, 6);
				QObject::connect(delay, &QDoubleSpinBox::valueChanged, &d, [a](double v) { a->delaySec = v; });
				auto *del = new QPushButton("×", host);
				del->setStyleSheet("padding: 2px 8px;"); /* the window's button padding would hide the × */
				del->setToolTip(TR("Triggers", "Delete the action"));
				grid->addWidget(del, row, 7);
				QObject::connect(del, &QPushButton::clicked, &d, [&, g, k]() {
					groups[g].actions.erase(groups[g].actions.begin() + (long)k);
					QMetaObject::invokeMethod(&d, [&]() { rebuild(); }, Qt::QueuedConnection);
				});
				row++;
			}
			row++;
		}
		grid->setRowStretch(row, 1);
	};
	rebuild();

	auto *hint = new QLabel(TR("Triggers", "«as it was» brings the volume back to the input fader; triggers do not move the fader."), &d);
	hint->setWordWrap(true);
	root->addWidget(hint);
	auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
	QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
	QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
	root->addWidget(bb);
	d.resize(900, 460);
	if (d.exec() != QDialog::Accepted)
		return false;
	triggers.clear();
	for (const Group &g : groups)
		if (!g.actions.empty())
			triggers.push_back({g.event, g.actions, g.seconds});
	return true;
}

} // namespace triggersui
