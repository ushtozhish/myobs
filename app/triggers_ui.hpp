/* Trigger editor (right button on a tile → «Триггеры…», like vMix Input Settings → Triggers).
 *
 * Tab «<input>»: a section per event of the input - goes on air (transition in starts) / is on air (the
 * transition in finished) / goes off air / is off air, video ended, came into / left Preview, shown in /
 * taken off an overlay, guest joined / left (calls), timer at zero / N seconds left (titles), Zoom.
 * Tab «Глобальные триггеры»: recording / stream started / stopped (not of an input).
 * Every section: several actions in order, each with «вкл.», ▲▼, its kind, its parameters, «через» (s or
 * ms) and ×; «по цепочке» (vMix: each action waits for the one before plus its own delay); «▶ Тест»
 * fires the section now; «+ Действие» / «+ Команда».
 * Actions: the typed ones (volume with «как было» / «из тишины», go on air, screen, overlay, send to the
 * guest, sound route, layer) and «Команда» - any command of the registry with its typed parameters,
 * edited in the same function picker the hot key dialog uses (hotkeys::FunctionPicker, on the right),
 * so every command - also future ones - is a trigger action. «Копировать / Вставить» moves triggers
 * between inputs. JSON (de)serialisation: core/triggers.cpp (targets saved by input position). */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>

#include "audiowidgets.hpp"
#include "calls.hpp"
#include "hotkeys.hpp"
#include "program.hpp"
#include "layers.hpp"
#include "triggers.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QSplitter>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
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

inline std::vector<obs_source_t *> Sources(const std::vector<InputRef> &inputs)
{
	std::vector<obs_source_t *> out;
	for (const InputRef &r : inputs)
		out.push_back(r.source);
	return out;
}

/* project file: the same JSON the core writes and reads (core/triggers.cpp, shared with the tests) */
inline QJsonArray ToJson(const std::vector<myobs::Trigger> &triggers, const std::vector<InputRef> &inputs)
{
	const std::string json = myobs::TriggersToJson(triggers, Sources(inputs));
	return QJsonDocument::fromJson(QByteArray::fromStdString(json)).array();
}

inline std::vector<myobs::Trigger> FromJson(const QJsonArray &arr, const std::vector<InputRef> &inputs)
{
	return myobs::TriggersFromJson(QJsonDocument(arr).toJson(QJsonDocument::Compact).toStdString(), Sources(inputs));
}

/* «Копировать триггеры»: kept for this session (inputs by their position now) */
inline QString &Clipboard()
{
	static QString json;
	return json;
}
inline void Copy(const std::vector<myobs::Trigger> &triggers, const std::vector<InputRef> &inputs)
{
	Clipboard() = QString::fromStdString(myobs::TriggersToJson(triggers, Sources(inputs)));
}
inline bool CanPaste()
{
	return !Clipboard().isEmpty();
}
/* the copied triggers added to `triggers` (a section of the same event gets the actions) */
inline void PasteInto(std::vector<myobs::Trigger> &triggers, const std::vector<InputRef> &inputs, bool global = false)
{
	for (const myobs::Trigger &t : myobs::TriggersFromJson(Clipboard().toStdString(), Sources(inputs))) {
		if (myobs::IsGlobalEvent(t.event) != global)
			continue;
		auto it = std::find_if(triggers.begin(), triggers.end(), [&t](const myobs::Trigger &x) {
			return x.event == t.event && (t.event != myobs::TriggerEvent::TimerLeft || x.seconds == t.seconds);
		});
		if (it == triggers.end())
			triggers.push_back(t);
		else
			it->actions.insert(it->actions.end(), t.actions.begin(), t.actions.end());
	}
}

inline QString EventTitle(myobs::TriggerEvent e)
{
	using E = myobs::TriggerEvent;
	switch (e) {
	case E::OnAir: return TR("Triggers", "When it goes on air (the transition starts)");
	case E::OnAirEnd: return TR("Triggers", "When it is on air (the transition has finished)");
	case E::OffAir: return TR("Triggers", "When it goes off air (the transition starts)");
	case E::OffAirEnd: return TR("Triggers", "When it is off air (the transition has finished)");
	case E::VideoEnded: return TR("Triggers", "When the video has ended");
	case E::TimerZero: return TR("Triggers", "When the timer reaches zero");
	case E::TimerLeft: return TR("Triggers", "When the timer has N seconds left");
	case E::ZoomSpeaker: return TR("Zoom", "When the participant becomes the active speaker");
	case E::ZoomHand: return TR("Zoom", "When the participant raises a hand");
	case E::ZoomJoined: return TR("Zoom", "When the participant joins the meeting");
	case E::ZoomLeft: return TR("Zoom", "When the participant leaves the meeting");
	case E::PreviewIn: return TR("Triggers", "When it comes into Preview");
	case E::PreviewOut: return TR("Triggers", "When it leaves Preview");
	case E::GuestJoined: return TR("Triggers", "When the guest joins the call");
	case E::GuestLeft: return TR("Triggers", "When the guest leaves the call");
	case E::OverlayIn: return TR("Triggers", "When it is shown in an overlay");
	case E::OverlayOut: return TR("Triggers", "When it is taken off an overlay");
	case E::RecordStarted: return TR("Triggers", "When the recording starts");
	case E::RecordStopped: return TR("Triggers", "When the recording stops");
	case E::StreamStarted: return TR("Triggers", "When the stream starts");
	case E::StreamStopped: return TR("Triggers", "When the stream stops");
	}
	return {};
}

/* one action as text: «Command · Overlay · channel 1, show», «Go to air · Camera 1, after 2 s» */
inline QString ActionText(const myobs::TriggerAction &a, const std::vector<InputRef> &inputs)
{
	using A = myobs::TriggerAction;
	QString t;
	const int target = a.target ? IndexOf(inputs, a.target) : -1;
	const QString who = target >= 0 ? inputs[target].name : TR("Triggers", "this input");
	switch (a.kind) {
	case A::Kind::Command: {
		std::vector<std::string> v = a.values;
		for (size_t i = 0; i < v.size(); i++)
			if (i < a.valueInputs.size() && a.valueInputs[i]) {
				const int at = IndexOf(inputs, a.valueInputs[i]);
				v[i] = at >= 0 ? std::to_string(at + 1) : std::string();
			}
		t = hotkeys::Describe(QString::fromStdString(myobs::FormatCommandLine(a.command, v)));
		t.replace(QStringLiteral("@self"), TR("Triggers", "this input"));
		break;
	}
	case A::Kind::Volume: t = TR("Triggers", "Sound: volume") + " · " + who; break;
	case A::Kind::GoOnAir: t = TR("Triggers", "Go to air") + " · " + who; break;
	case A::Kind::ShowScreen: t = TR("Triggers", "Screen: show") + " · " + who; break;
	case A::Kind::Overlay: t = TR("Triggers", "Overlay") + QString(" %1 · ").arg(a.overlayChannel + 1) + who; break;
	case A::Kind::Record: t = TR("Triggers", "Recording"); break;
	case A::Kind::SendToGuest: t = TR("Triggers", "Send to the guest") + " · " + who; break;
	case A::Kind::Route: t = TR("Triggers", "Sound route") + " · " + who; break;
	case A::Kind::Layer: t = TR("Triggers", "Layer") + QString(" %1 · ").arg(a.layer + 1) + who; break;
	case A::Kind::OverlaysOff: {
		QStringList chs;
		for (int ch = 0; ch < myobs::kOverlayChannels; ch++)
			if (a.overlayMask & (1u << ch))
				chs << QString::number(ch + 1);
		t = TR("Triggers", "Overlays off") + " · " + ((a.overlayMask & 0xF) == 0xF ? TR("Triggers", "all") : chs.join(", "));
		break;
	}
	}
	if (a.delaySec > 0.0)
		t += a.delaySec < 1.0 ? TR("Triggers", ", after %1 ms").arg(std::lround(a.delaySec * 1000.0))
				      : TR("Triggers", ", after %1 s").arg(a.delaySec);
	if (!a.enabled)
		t += TR("Triggers", " (off)");
	return t;
}

/* the tile's ⚡: number of actions and the list «event → actions» */
inline int ActionCount(const std::vector<myobs::Trigger> &triggers)
{
	int n = 0;
	for (const myobs::Trigger &t : triggers)
		n += (int)t.actions.size();
	return n;
}

inline QString EventTitle(myobs::TriggerEvent e);
inline QString Tooltip(const std::vector<myobs::Trigger> &triggers, const std::vector<InputRef> &inputs)
{
	QStringList lines;
	for (const myobs::Trigger &t : triggers) {
		if (t.actions.empty())
			continue;
		QString head = EventTitle(t.event);
		if (t.event == myobs::TriggerEvent::TimerLeft)
			head = TR("Triggers", "When the timer has %1 s left").arg(t.seconds);
		lines << "<b>" + head.toHtmlEscaped() + "</b>";
		for (const myobs::TriggerAction &a : t.actions)
			lines << "&nbsp;&nbsp;→ " + ActionText(a, inputs).toHtmlEscaped();
	}
	return lines.join("<br>");
}

/* tile menu «При выходе в эфир убирать оверлеи»: the channels of the first «Overlays off» action of
 * «on air» (0 = none) / set them (0 removes the action) */
inline uint32_t OnAirOverlayMask(const std::vector<myobs::Trigger> &triggers)
{
	for (const myobs::Trigger &t : triggers)
		if (t.event == myobs::TriggerEvent::OnAir)
			for (const myobs::TriggerAction &a : t.actions)
				if (a.kind == myobs::TriggerAction::Kind::OverlaysOff && a.enabled)
					return a.overlayMask & 0xF;
	return 0;
}
inline void SetOnAirOverlayMask(std::vector<myobs::Trigger> &triggers, uint32_t mask)
{
	using A = myobs::TriggerAction;
	for (myobs::Trigger &t : triggers)
		if (t.event == myobs::TriggerEvent::OnAir)
			for (auto it = t.actions.begin(); it != t.actions.end(); ++it)
				if (it->kind == A::Kind::OverlaysOff) {
					if (mask) {
						it->overlayMask = mask;
						it->enabled = true;
					} else {
						t.actions.erase(it);
					}
					triggers.erase(std::remove_if(triggers.begin(), triggers.end(),
								      [](const myobs::Trigger &x) { return x.actions.empty(); }),
						       triggers.end());
					return;
				}
	if (!mask)
		return;
	A a;
	a.kind = A::Kind::OverlaysOff;
	a.overlayMask = mask;
	for (myobs::Trigger &t : triggers)
		if (t.event == myobs::TriggerEvent::OnAir) {
			t.actions.insert(t.actions.begin(), a);
			return;
		}
	triggers.push_back({myobs::TriggerEvent::OnAir, {a}});
}

struct Options {
	bool media = false; /* a clip or an audio file: «video ended» */
	bool timer = false; /* a title with a timer */
	bool zoom = false;  /* a Zoom input */
	bool call = false;  /* a call input: guest joined / left */
	/* «▶ Тест»: run these actions now (input tab: as the input's event; global: no input) */
	std::function<void(const myobs::Trigger &)> testFire;
	std::function<void(const myobs::Trigger &)> testFireGlobal;
};

/* ---- one tab: the sections of events, the function picker on the right ---- */

/* The command of an action: its text wraps onto more lines instead of being cut (the button grows). */
class CommandButton : public QPushButton {
public:
	CommandButton(const QString &text, bool selected, QWidget *parent) : QPushButton(parent)
	{
		label_ = new QLabel(text, this);
		label_->setWordWrap(true);
		label_->setAttribute(Qt::WA_TransparentForMouseEvents);
		label_->setStyleSheet(selected ? "font-weight: bold; background: transparent;" : "background: transparent;");
		auto *l = new QHBoxLayout(this);
		l->setContentsMargins(8, 3, 8, 3);
		l->addWidget(label_);
		setStyleSheet(selected ? "QPushButton { border: 2px solid #3d8bfd; }" : QString());
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
	}
	void setText(const QString &t)
	{
		label_->setText(t);
		updateGeometry();
	}
	QString text() const { return label_->text(); }
	QSize sizeHint() const override
	{
		return QSize(std::max(200, label_->sizeHint().width() + 16), heightForWidth(std::max(200, width())));
	}
	QSize minimumSizeHint() const override { return QSize(200, heightForWidth(std::max(200, width()))); }
	bool hasHeightForWidth() const override { return true; }
	int heightForWidth(int w) const override
	{
		return std::max(QPushButton::sizeHint().height(), label_->heightForWidth(std::max(40, w - 16)) + 6);
	}

private:
	QLabel *label_ = nullptr;
};

class EventsEditor : public QWidget {
public:
	using A = myobs::TriggerAction;
	using E = myobs::TriggerEvent;
	struct Group {
		E event;
		int seconds = 10;
		bool chain = false;
		std::vector<A> actions;
	};

	EventsEditor(QWidget *parent, std::vector<E> events, const std::vector<myobs::Trigger> &triggers,
		     const std::vector<InputRef> &inputs, const std::vector<std::pair<QString, QString>> &screens, bool global,
		     std::function<bool(E)> shown, std::function<void(const myobs::Trigger &)> testFire)
		: QWidget(parent), events_(std::move(events)), inputs_(inputs), screens_(screens), global_(global),
		  shown_(std::move(shown)), testFire_(std::move(testFire))
	{
		Load(triggers);
		auto *root = new QHBoxLayout(this);
		root->setContentsMargins(0, 0, 0, 0);
		auto *split = new QSplitter(Qt::Horizontal, this);
		root->addWidget(split);
		auto *scroll = new QScrollArea(split);
		scroll->setWidgetResizable(true);
		host_ = new QWidget(scroll);
		scroll->setWidget(host_);
		list_ = new QVBoxLayout(host_);
		list_->setSpacing(4);

		auto *side = new QFrame(split);
		side->setObjectName("triggerPicker");
		side->setFrameShape(QFrame::StyledPanel);
		auto *sv = new QVBoxLayout(side);
		pickerTitle_ = new QLabel(side);
		pickerTitle_->setWordWrap(true);
		pickerTitle_->setStyleSheet("font-weight: bold;");
		sv->addWidget(pickerTitle_);
		picker_ = new hotkeys::FunctionPicker(side);
		picker_->setObjectName("triggerFunctionPicker");
		picker_->SetSelfInput(global_ ? QString() : TR("Triggers", "— this input (of the trigger)"));
		picker_->SetLiveChanges(true);
		picker_->onChanged = [this]() {
			if (!loading_)
				Commit();
		};
		sv->addWidget(picker_, 1);
		if (auto *cats = picker_->findChild<QListWidget *>("hkCategories")) /* the functions get the room */
		{
			/* exactly the width of the longest category: a min..max range left the splitter's slot wider than the
			 * list (an empty gap) and the function names were cut */
			cats->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
			cats->setFixedWidth(cats->sizeHintForColumn(0) + 2 * cats->frameWidth() + 12);
		}
		if (auto *fns = picker_->findChild<QListWidget *>("hkFunctions")) /* long names wrap, never a sideways cut */
			fns->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		split->addWidget(scroll);
		split->addWidget(side);
		split->setStretchFactor(0, 3);
		split->setStretchFactor(1, 2);
		split->setSizes({640, 400});
		Rebuild();
		/* the first command action is selected: the picker shows it */
		for (size_t g = 0; g < groups_.size() && sel_.first < 0; g++)
			for (size_t k = 0; k < groups_[g].actions.size(); k++)
				if (groups_[g].actions[k].kind == A::Kind::Command) {
					Select((int)g, (int)k);
					break;
				}
		UpdatePicker();
	}

	std::vector<myobs::Trigger> Result()
	{
		Commit();
		std::vector<myobs::Trigger> out;
		for (const Group &g : groups_)
			if (!g.actions.empty())
				out.push_back({g.event, g.actions, g.seconds, g.chain});
		return out;
	}

	void Paste()
	{
		Commit();
		std::vector<myobs::Trigger> t = Result();
		PasteInto(t, inputs_, global_);
		sel_ = {-1, -1};
		Load(t);
		QueueRebuild();
	}

private:
	void Load(const std::vector<myobs::Trigger> &triggers)
	{
		groups_.clear();
		for (E ev : events_)
			if (ev != E::TimerLeft)
				groups_.push_back({ev, 10, false, {}});
		for (const myobs::Trigger &t : triggers) {
			Group *g = nullptr;
			for (Group &x : groups_)
				if (x.event == t.event && (t.event != E::TimerLeft || x.seconds == t.seconds))
					g = &x;
			if (!g) {
				groups_.push_back({t.event, t.seconds, t.chain, {}});
				g = &groups_.back();
			}
			g->chain = g->chain || t.chain;
			g->actions.insert(g->actions.end(), t.actions.begin(), t.actions.end());
		}
		if (std::find(events_.begin(), events_.end(), E::TimerLeft) != events_.end() && shown_(E::TimerLeft) &&
		    std::none_of(groups_.begin(), groups_.end(), [](const Group &x) { return x.event == E::TimerLeft; }))
			groups_.push_back({E::TimerLeft, 10, false, {}});
		/* sections in the order of events_ */
		std::stable_sort(groups_.begin(), groups_.end(), [this](const Group &a, const Group &b) {
			auto pos = [this](E e) { return std::find(events_.begin(), events_.end(), e) - events_.begin(); };
			return pos(a.event) < pos(b.event);
		});
	}

	void QueueRebuild()
	{
		QMetaObject::invokeMethod(this, [this]() { Rebuild(); }, Qt::QueuedConnection);
	}

	A *Selected()
	{
		if (sel_.first < 0 || sel_.first >= (int)groups_.size() || sel_.second < 0 ||
		    sel_.second >= (int)groups_[sel_.first].actions.size())
			return nullptr;
		A *a = &groups_[sel_.first].actions[sel_.second];
		return a->kind == A::Kind::Command ? a : nullptr;
	}

	/* the picker -> the selected command action */
	void Commit()
	{
		A *a = Selected();
		if (!a || loading_)
			return;
		std::string name;
		myobs::CommandArgs args;
		if (!myobs::CommandBus::Parse(picker_->Line().toStdString(), name, args))
			return;
		a->command = name;
		a->values.clear();
		a->valueInputs.clear();
		const myobs::CommandDef *d = myobs::FindCommandDef(name);
		for (size_t i = 0; i < args.size(); i++) {
			const std::string v = args[i].text;
			obs_source_t *in = nullptr;
			if (d && i < d->params.size() && d->params[i].type == myobs::CommandParamType::Input && v != myobs::kSelfInput) {
				bool ok = false;
				const int n = QString::fromStdString(v).toInt(&ok);
				if (ok && n >= 1 && n <= (int)inputs_.size())
					in = inputs_[n - 1].source;
				for (const InputRef &r : inputs_)
					if (!in && r.name == QString::fromStdString(v))
						in = r.source;
			}
			a->values.push_back(v);
			a->valueInputs.push_back(in);
		}
		if (commandButton_)
			commandButton_->setText(CommandText(*a));
	}

	/* the line with input numbers as they are now, for the picker and the text */
	std::vector<std::string> ValuesNow(const A &a) const
	{
		std::vector<std::string> v = a.values;
		for (size_t i = 0; i < v.size(); i++)
			if (i < a.valueInputs.size() && a.valueInputs[i]) {
				const int at = IndexOf(inputs_, a.valueInputs[i]);
				v[i] = at >= 0 ? std::to_string(at + 1) : std::string();
			}
		return v;
	}

	QString CommandText(const A &a) const
	{
		if (a.command.empty())
			return TR("Triggers", "Command: choose a function →");
		QString t = hotkeys::Describe(QString::fromStdString(myobs::FormatCommandLine(a.command, ValuesNow(a))));
		t.replace(QStringLiteral("@self"), TR("Triggers", "this input"));
		return t;
	}

	void Select(int g, int k)
	{
		Commit();
		sel_ = {g, k};
		UpdatePicker();
		QueueRebuild(); /* the highlight */
	}

	void UpdatePicker()
	{
		A *a = Selected();
		picker_->setEnabled(a != nullptr);
		if (!a) {
			pickerTitle_->setText(TR("Triggers", "Command: click a «Command» action on the left (or «+ Command») to choose its function and parameters here."));
			return;
		}
		pickerTitle_->setText(TR("Triggers", "Command of the action %1 · %2").arg(sel_.second + 1).arg(EventTitle(groups_[sel_.first].event)));
		loading_ = true;
		if (!a->command.empty())
			picker_->Choose(QString::fromStdString(a->command), ValuesNow(*a));
		loading_ = false;
		Commit(); /* a new action takes the function shown */
	}

	QWidget *DelayWidget(A *a)
	{
		auto *w = new QWidget(host_);
		auto *h = new QHBoxLayout(w);
		h->setContentsMargins(0, 0, 0, 0);
		h->setSpacing(2);
		auto *spin = new QDoubleSpinBox(w);
		auto *unit = new QComboBox(w);
		unit->addItem(TR("Triggers", "s"), 1000);
		unit->addItem(TR("Triggers", "ms"), 1);
		const bool ms = a->delaySec > 0.0 && a->delaySec < 1.0;
		unit->setCurrentIndex(ms ? 1 : 0);
		spin->setPrefix(TR("Triggers", "after "));
		auto apply = [spin, unit, a]() {
			const bool inMs = unit->currentData().toInt() == 1;
			const QSignalBlocker b(spin);
			spin->setDecimals(inMs ? 0 : 2);
			spin->setRange(0.0, inMs ? 3600000.0 : 3600.0);
			spin->setSingleStep(inMs ? 100.0 : 0.5);
			spin->setValue(inMs ? a->delaySec * 1000.0 : a->delaySec);
		};
		apply();
		spin->setToolTip(TR("Triggers", "Delay before the action (from the event; «one after another»: from the action before)"));
		h->addWidget(spin, 1);
		h->addWidget(unit);
		QObject::connect(unit, &QComboBox::currentIndexChanged, w, apply);
		QObject::connect(spin, &QDoubleSpinBox::valueChanged, w, [a, unit](double v) {
			a->delaySec = unit->currentData().toInt() == 1 ? v / 1000.0 : v;
		});
		return w;
	}

	void TypedParams(A *a, QComboBox *target, QHBoxLayout *line)
	{
		if (a->kind == A::Kind::Volume) {
			auto *level = new QComboBox(host_);
			level->addItem(TR("Triggers", "off (−∞)"), (int)A::Level::Off);
			level->addItem(TR("Triggers", "as it was"), (int)A::Level::Restore);
			level->addItem(TR("Triggers", "level, dB"), (int)A::Level::Db);
			level->setCurrentIndex(level->findData((int)a->level));
			auto *db = new QDoubleSpinBox(host_);
			db->setRange(-60.0, 12.0);
			db->setSuffix(TR("Triggers", " dB"));
			db->setValue(a->db);
			db->setEnabled(a->level == A::Level::Db);
			auto *fromSilence = new QCheckBox(TR("Triggers", "from silence"), host_);
			fromSilence->setChecked(a->fromSilence);
			fromSilence->setToolTip(TR("Triggers", "Start from silence: the input fades in"));
			auto *ramp = new QDoubleSpinBox(host_);
			ramp->setRange(0.0, 60.0);
			ramp->setSingleStep(0.5);
			ramp->setPrefix(TR("Triggers", "over "));
			ramp->setSuffix(TR("Triggers", " s"));
			ramp->setValue(a->rampSec);
			line->addWidget(level);
			line->addWidget(db);
			line->addWidget(fromSilence);
			line->addWidget(ramp);
			QObject::connect(level, &QComboBox::currentIndexChanged, this, [a, level, db]() {
				a->level = (A::Level)level->currentData().toInt();
				db->setEnabled(a->level == A::Level::Db);
			});
			QObject::connect(db, &QDoubleSpinBox::valueChanged, this, [a](double v) { a->db = v; });
			QObject::connect(fromSilence, &QCheckBox::toggled, this, [a](bool v) { a->fromSilence = v; });
			QObject::connect(ramp, &QDoubleSpinBox::valueChanged, this, [a](double v) { a->rampSec = v; });
		} else if (a->kind == A::Kind::GoOnAir) {
			using T = A::AirTransition;
			if (a->airTransition == T::Auto) /* older projects: FADE with a length, else CUT */
				a->airTransition = a->transitionMs ? T::Fade : T::Cut;
			auto *how = new QComboBox(host_);
			how->addItem(TR("Triggers", "Default"), (int)T::Default);
			how->addItem("CUT", (int)T::Cut);
			how->addItem("FADE", (int)T::Fade);
			how->addItem("MERGE", (int)T::Merge);
			how->addItem(TR("Triggers", "Stinger 1"), (int)T::Stinger1);
			how->addItem(TR("Triggers", "Stinger 2"), (int)T::Stinger2);
			how->setCurrentIndex(std::max(0, how->findData((int)a->airTransition)));
			how->setToolTip(TR("Triggers", "How the target goes on air; a stinger uses its own file and cut "
						       "point (⚙ next to the stinger buttons)"));
			auto *tr = new QSpinBox(host_);
			tr->setRange(40, 10000);
			tr->setSingleStep(100);
			tr->setSuffix(TR("Triggers", " ms"));
			const bool timed = a->airTransition == T::Fade || a->airTransition == T::Merge;
			if (timed && !a->transitionMs)
				a->transitionMs = a->airTransition == T::Merge ? 1000 : 500;
			tr->setValue(a->transitionMs ? (int)a->transitionMs : 500);
			tr->setEnabled(timed);
			line->addWidget(how);
			line->addWidget(tr);
			QObject::connect(how, &QComboBox::currentIndexChanged, this, [a, how, tr]() {
				a->airTransition = (A::AirTransition)how->currentData().toInt();
				const bool timedNow = a->airTransition == T::Fade || a->airTransition == T::Merge;
				tr->setEnabled(timedNow);
				a->transitionMs = timedNow ? (uint32_t)tr->value() : 0;
			});
			QObject::connect(tr, &QSpinBox::valueChanged, this, [a](int v) {
				if (a->airTransition == T::Fade || a->airTransition == T::Merge)
					a->transitionMs = (uint32_t)v;
			});
		} else if (a->kind == A::Kind::SendToGuest) {
			if (!a->target || !myobs::Calls::IsCall(a->target))
				for (const InputRef &r : inputs_)
					if (myobs::Calls::IsCall(r.source)) {
						a->target = r.source;
						target->setCurrentIndex(std::max(0, target->findData(IndexOf(inputs_, r.source))));
						break;
					}
			target->setToolTip(TR("Triggers", "The call (guest) that gets this return"));
			using V = myobs::ReturnVideo;
			auto *video = new QComboBox(host_);
			video->addItem(TR("Triggers", "picture: program"), (int)V::Program);
			video->addItem(TR("Triggers", "picture: program without overlays"), (int)V::Clean);
			video->addItem(TR("Triggers", "picture: preview"), (int)V::Preview);
			video->addItem(TR("Triggers", "picture: multiview"), (int)V::Multiview);
			for (size_t i = 0; i < inputs_.size(); i++)
				video->addItem(TR("Triggers", "picture: %1").arg(inputs_[i].name), 100 + (int)i);
			video->addItem(TR("Triggers", "picture: none"), (int)V::None);
			const int vcur = a->guestVideo == V::Input ? 100 + IndexOf(inputs_, a->guestInput) : (int)a->guestVideo;
			video->setCurrentIndex(std::max(0, video->findData(vcur)));
			video->setToolTip(TR("Triggers", "What the guest sees. The guest's link must carry a picture "
							 "(«Return to the guest» of the call: picture on)."));
			auto *bus = new QComboBox(host_);
			bus->addItem(TR("Triggers", "sound: as it is"), myobs::kGuestBusKeep);
			for (int b = 0; b < audioui::BusCount(); b++)
				bus->addItem(b == 0 ? TR("Triggers", "sound: Master") : TR("Triggers", "sound: bus %1").arg(audioui::BusLetter(b)), b);
			bus->addItem(TR("Triggers", "sound: none"), myobs::kGuestBusNone);
			bus->setCurrentIndex(std::max(0, bus->findData(a->guestBus)));
			bus->setToolTip(TR("Triggers", "What the guest hears (the call itself is taken off that bus: mix-minus)"));
			line->addWidget(video);
			line->addWidget(bus);
			const auto *inputs = &inputs_;
			QObject::connect(video, &QComboBox::currentIndexChanged, this, [a, video, inputs]() {
				const int v = video->currentData().toInt();
				if (v >= 100) {
					a->guestVideo = V::Input;
					a->guestInput = (*inputs)[(size_t)(v - 100)].source;
				} else {
					a->guestVideo = (V)v;
					a->guestInput = nullptr;
				}
			});
			QObject::connect(bus, &QComboBox::currentIndexChanged, this, [a, bus]() { a->guestBus = bus->currentData().toInt(); });
		} else if (a->kind == A::Kind::Overlay) {
			auto *channel = new QComboBox(host_);
			for (int ch = 0; ch < myobs::kOverlayChannels; ch++)
				channel->addItem(TR("Triggers", "channel %1").arg(ch + 1), ch);
			channel->setCurrentIndex(std::clamp(a->overlayChannel, 0, myobs::kOverlayChannels - 1));
			auto *op = new QComboBox(host_);
			op->addItem(TR("Triggers", "show the target"), true);
			op->addItem(TR("Triggers", "take off"), false);
			op->setCurrentIndex(a->overlayShow ? 0 : 1);
			op->setToolTip(TR("Triggers", "«show the target» puts the input from «Target» into the channel and shows it; «take off» takes the channel off (the target does not matter). The transition is a channel setting."));
			line->addWidget(channel);
			line->addWidget(op);
			QObject::connect(channel, &QComboBox::currentIndexChanged, this, [a, channel]() { a->overlayChannel = channel->currentData().toInt(); });
			QObject::connect(op, &QComboBox::currentIndexChanged, this, [a, op]() { a->overlayShow = op->currentData().toBool(); });
		} else if (a->kind == A::Kind::OverlaysOff) {
			/* «Убрать оверлеи»: all / the chosen channels, each with its own out transition */
			auto *box = new QWidget(host_);
			auto *bl = new QHBoxLayout(box);
			bl->setContentsMargins(0, 0, 0, 0);
			auto *all = new QCheckBox(TR("Triggers", "all"), box);
			all->setChecked((a->overlayMask & 0xF) == 0xF);
			bl->addWidget(all);
			std::vector<QCheckBox *> chs;
			for (int ch = 0; ch < myobs::kOverlayChannels; ch++) {
				auto *c = new QCheckBox(QString::number(ch + 1), box);
				c->setChecked(a->overlayMask & (1u << ch));
				c->setToolTip(TR("Triggers", "Overlay channel %1").arg(ch + 1));
				bl->addWidget(c);
				chs.push_back(c);
			}
			box->setToolTip(TR("Triggers", "These overlay channels go out, each with its own out transition"));
			line->addWidget(box);
			auto sync = [a, chs, all]() {
				uint32_t m = 0;
				for (size_t i = 0; i < chs.size(); i++)
					if (chs[i]->isChecked())
						m |= 1u << i;
				a->overlayMask = m;
				const QSignalBlocker b(all);
				all->setChecked(m == 0xF);
			};
			for (QCheckBox *c : chs)
				QObject::connect(c, &QCheckBox::toggled, this, sync);
			QObject::connect(all, &QCheckBox::toggled, this, [chs, sync](bool on) {
				for (QCheckBox *c : chs) {
					const QSignalBlocker b(c);
					c->setChecked(on);
				}
				sync();
			});
		} else if (a->kind == A::Kind::Layer) {
			auto *layer = new QComboBox(host_);
			for (int s = 0; s < myobs::kMaxLayers; s++)
				layer->addItem(TR("Triggers", "layer %1").arg(s + 1), s);
			layer->setCurrentIndex(std::clamp(a->layer, 0, myobs::kMaxLayers - 1));
			auto *op = new QComboBox(host_);
			op->addItem(TR("Triggers", "on"), (int)A::LayerOp::On);
			op->addItem(TR("Triggers", "off"), (int)A::LayerOp::Off);
			op->addItem(TR("Triggers", "toggle"), (int)A::LayerOp::Toggle);
			op->setCurrentIndex(std::max(0, op->findData((int)a->layerOp)));
			op->setToolTip(TR("Triggers", "A layer of the input from «Target» (Layers window) comes in or goes away with the layer's own transition"));
			line->addWidget(layer);
			line->addWidget(op);
			QObject::connect(layer, &QComboBox::currentIndexChanged, this, [a, layer]() { a->layer = layer->currentData().toInt(); });
			QObject::connect(op, &QComboBox::currentIndexChanged, this, [a, op]() { a->layerOp = (A::LayerOp)op->currentData().toInt(); });
		} else if (a->kind == A::Kind::Route) {
			auto *bus = new QComboBox(host_);
			for (int b = 0; b < audioui::BusCount(); b++)
				bus->addItem(b == 0 ? TR("Triggers", "to bus M (Master)") : TR("Triggers", "to bus %1").arg(audioui::BusLetter(b)), b);
			bus->setCurrentIndex(std::max(0, bus->findData(a->bus)));
			auto *op = new QComboBox(host_);
			op->addItem(TR("Triggers", "on"), true);
			op->addItem(TR("Triggers", "off"), false);
			op->setCurrentIndex(a->routeOn ? 0 : 1);
			op->setToolTip(TR("Triggers", "The sound of the input from «Target» goes to the bus (on) or is taken off it (off) — like the M / A / B buttons"));
			line->addWidget(bus);
			line->addWidget(op);
			QObject::connect(bus, &QComboBox::currentIndexChanged, this, [a, bus]() { a->bus = bus->currentData().toInt(); });
			QObject::connect(op, &QComboBox::currentIndexChanged, this, [a, op]() { a->routeOn = op->currentData().toBool(); });
		} else if (a->kind == A::Kind::Record) { /* older projects only (now a command) */
			auto *op = new QComboBox(host_);
			op->addItem(TR("Triggers", "program recording: start"), (int)A::RecordOp::ProgramStart);
			op->addItem(TR("Triggers", "program recording: stop"), (int)A::RecordOp::ProgramStop);
			op->addItem(TR("Triggers", "separate recording of the target: start"), (int)A::RecordOp::InputStart);
			op->addItem(TR("Triggers", "separate recording of the target: stop"), (int)A::RecordOp::InputStop);
			op->setCurrentIndex(std::max(0, op->findData((int)a->recordOp)));
			line->addWidget(op);
			QObject::connect(op, &QComboBox::currentIndexChanged, this, [a, op]() { a->recordOp = (A::RecordOp)op->currentData().toInt(); });
		} else if (a->kind == A::Kind::ShowScreen) {
			auto *screen = new QComboBox(host_);
			for (auto &[id, name] : screens_)
				screen->addItem(name, id);
			screen->setCurrentIndex(std::max(0, screen->findData(QString::fromStdString(a->screen))));
			if (a->screen.empty() && screen->count())
				a->screen = screen->currentData().toString().toStdString();
			line->addWidget(screen);
			QObject::connect(screen, &QComboBox::currentIndexChanged, this,
					 [a, screen]() { a->screen = screen->currentData().toString().toStdString(); });
		}
	}

	void Rebuild()
	{
		commandButton_ = nullptr;
		while (QLayoutItem *item = list_->takeAt(0)) {
			if (item->widget())
				item->widget()->deleteLater();
			delete item;
		}
		for (size_t g = 0; g < groups_.size(); g++) {
			Group &grp = groups_[g];
			const E ev = grp.event;
			if (!shown_(ev) && grp.actions.empty())
				continue;
			/* header: title, «one after another», «▶ Test», «+ Action», «+ Command» */
			auto *head = new QWidget(host_);
			head->setObjectName("triggerSection");
			auto *hv = new QVBoxLayout(head);
			hv->setContentsMargins(0, 8, 0, 0);
			hv->setSpacing(3);
			auto *hl = new QHBoxLayout();
			hv->addLayout(hl);
			if (ev == E::TimerLeft) { /* «Когда осталось [10] с» */
				hl->addWidget(new QLabel(QString("<b>%1</b>").arg(TR("Triggers", "When the timer has")), head));
				auto *sec = new QSpinBox(head);
				sec->setRange(1, 86400);
				sec->setSuffix(TR("Triggers", " s left"));
				sec->setValue(grp.seconds);
				sec->setToolTip(TR("Triggers", "Fires on the frame the timer reaches this many seconds left (also with «to a time of day»)"));
				hl->addWidget(sec);
				QObject::connect(sec, &QSpinBox::valueChanged, this, [this, g](int v) { groups_[g].seconds = v; });
				auto *more = new QPushButton(TR("Triggers", "+ Another «seconds left»"), head);
				more->setToolTip(TR("Triggers", "One more moment before zero with its own actions (e.g. 60 s and 10 s)"));
				hl->addWidget(more);
				QObject::connect(more, &QPushButton::clicked, this, [this]() {
					Commit();
					groups_.push_back({E::TimerLeft, 5, false, {}});
					QueueRebuild();
				});
			} else {
				auto *title = new QLabel(QString("<b>%1</b>").arg(EventTitle(ev)), head);
				title->setWordWrap(true);
				hl->addWidget(title, 1);
			}
			hl->addStretch(0);
			hl = new QHBoxLayout(); /* the section's buttons on a line of their own (narrow windows) */
			hv->addLayout(hl);
			hl->addSpacing(22);
			auto *chain = new QCheckBox(TR("Triggers", "one after another"), head);
			chain->setChecked(grp.chain);
			chain->setToolTip(TR("Triggers", "Like vMix: each action waits for the one before it plus its own delay. Off: every delay counts from the event."));
			hl->addWidget(chain);
			QObject::connect(chain, &QCheckBox::toggled, this, [this, g](bool on) { groups_[g].chain = on; });
			auto *test = new QPushButton(TR("Triggers", "▶ Test"), head);
			test->setToolTip(TR("Triggers", "Run the actions of this section now (with their delays), as if the event happened"));
			test->setEnabled(!grp.actions.empty() && testFire_ != nullptr);
			hl->addWidget(test);
			QObject::connect(test, &QPushButton::clicked, this, [this, g]() {
				Commit();
				if (testFire_)
					testFire_({groups_[g].event, groups_[g].actions, groups_[g].seconds, groups_[g].chain});
			});
			auto *add = new QPushButton(TR("Triggers", "+ Action"), head);
			hl->addWidget(add);
			QObject::connect(add, &QPushButton::clicked, this, [this, g]() {
				Commit();
				A a;
				if (global_) { /* a global trigger has no input of its own: a command */
					a.kind = A::Kind::Command;
				}
				groups_[g].actions.push_back(a);
				if (a.kind == A::Kind::Command)
					Select((int)g, (int)groups_[g].actions.size() - 1);
				QueueRebuild();
			});
			auto *addCmd = new QPushButton(TR("Triggers", "+ Command"), head);
			addCmd->setToolTip(TR("Triggers", "Any function of MyOBS (the same list as the hot keys) with its parameters"));
			hl->addWidget(addCmd);
			QObject::connect(addCmd, &QPushButton::clicked, this, [this, g]() {
				Commit();
				A a;
				a.kind = A::Kind::Command;
				a.command = "media/play";
				a.values = {myobs::kSelfInput};
				a.valueInputs = {nullptr};
				if (global_) {
					a.command = "cut";
					a.values.clear();
					a.valueInputs.clear();
				}
				groups_[g].actions.push_back(a);
				Select((int)g, (int)groups_[g].actions.size() - 1);
			});
			hl->addStretch(1);
			list_->addWidget(head);

			for (size_t k = 0; k < grp.actions.size(); k++) {
				A *a = &grp.actions[k];
				const bool selected = sel_.first == (int)g && sel_.second == (int)k;
				/* line 1: on, number, ▲▼, kind, target / command, delay, ×; line 2: the parameters */
				auto *rowW = new QWidget(host_);
				auto *rv = new QVBoxLayout(rowW);
				rv->setContentsMargins(0, 0, 0, 0);
				rv->setSpacing(2);
				auto *line1 = new QHBoxLayout();
				line1->setSpacing(4);
				auto *line2 = new QHBoxLayout();
				line2->setSpacing(4);
				line2->addSpacing(64);
				rv->addLayout(line1);
				rv->addLayout(line2);
				auto *on = new QCheckBox(host_);
				on->setChecked(a->enabled);
				on->setToolTip(TR("Triggers", "On: the action runs. Off: kept, does not run."));
				line1->addWidget(on);
				QObject::connect(on, &QCheckBox::toggled, this, [a](bool v) { a->enabled = v; });
				auto *num = new QLabel(QString::number(k + 1) + ".", host_);
				line1->addWidget(num);
				auto *move = new QWidget(host_);
				auto *ml = new QHBoxLayout(move);
				ml->setContentsMargins(0, 0, 0, 0);
				ml->setSpacing(0);
				auto *up = new QPushButton("▲", move);
				auto *down = new QPushButton("▼", move);
				for (QPushButton *b : {up, down}) {
					b->setStyleSheet("padding: 2px 5px;");
					ml->addWidget(b);
				}
				up->setToolTip(TR("Triggers", "Earlier in the list"));
				down->setToolTip(TR("Triggers", "Later in the list"));
				up->setEnabled(k > 0);
				down->setEnabled(k + 1 < grp.actions.size());
				line1->addWidget(move);
				auto moveBy = [this, g, k](int d) {
					Commit();
					auto &v = groups_[g].actions;
					const size_t to = k + (size_t)d;
					std::swap(v[k], v[to]);
					if (sel_.first == (int)g && (sel_.second == (int)k || sel_.second == (int)to))
						sel_.second = sel_.second == (int)k ? (int)to : (int)k;
					QueueRebuild();
				};
				QObject::connect(up, &QPushButton::clicked, this, [moveBy]() { moveBy(-1); });
				QObject::connect(down, &QPushButton::clicked, this, [moveBy]() { moveBy(1); });

				auto *kind = new QComboBox(host_);
				kind->addItem(TR("Triggers", "Command"), (int)A::Kind::Command);
				if (!global_) {
					kind->addItem(TR("Triggers", "Sound: volume"), (int)A::Kind::Volume);
					kind->addItem(TR("Triggers", "Go to air"), (int)A::Kind::GoOnAir);
					kind->addItem(TR("Triggers", "Screen: show"), (int)A::Kind::ShowScreen);
					kind->addItem(TR("Triggers", "Overlay"), (int)A::Kind::Overlay);
					kind->addItem(TR("Triggers", "Overlays off"), (int)A::Kind::OverlaysOff);
					kind->addItem(TR("Triggers", "Send to the guest"), (int)A::Kind::SendToGuest);
					kind->addItem(TR("Triggers", "Sound route"), (int)A::Kind::Route);
					kind->addItem(TR("Triggers", "Layer"), (int)A::Kind::Layer);
					if (a->kind == A::Kind::Record)
						kind->addItem(TR("Triggers", "Recording"), (int)A::Kind::Record);
				}
				kind->setCurrentIndex(std::max(0, kind->findData((int)a->kind)));
				line1->addWidget(kind);
				QObject::connect(kind, &QComboBox::currentIndexChanged, this, [this, a, kind, g, k]() {
					Commit();
					a->kind = (A::Kind)kind->currentData().toInt();
					if (a->kind == A::Kind::Command) {
						Select((int)g, (int)k);
						return;
					}
					QueueRebuild();
				});
				if (a->kind == A::Kind::Command) {
					auto *cmd = new CommandButton(CommandText(*a), selected, host_);
					cmd->setObjectName(selected ? "triggerCommandSelected" : "triggerCommand");
					cmd->setToolTip(TR("Triggers", "Click: edit the function and its parameters on the right"));
					line1->addWidget(cmd, 1);
					if (selected)
						commandButton_ = cmd;
					QObject::connect(cmd, &QPushButton::clicked, this, [this, g, k]() { Select((int)g, (int)k); });
				} else {
					auto *target = new QComboBox(host_);
					target->addItem(TR("Triggers", "this input"), -1);
					for (size_t i = 0; i < inputs_.size(); i++)
						target->addItem(inputs_[i].name, (int)i);
					target->setCurrentIndex(std::max(0, target->findData(a->target ? IndexOf(inputs_, a->target) : -1)));
					target->setEnabled(a->kind != A::Kind::OverlaysOff); /* channels, not an input */
					line1->addWidget(target, 1);
					const auto *inputs = &inputs_;
					QObject::connect(target, &QComboBox::currentIndexChanged, this, [a, target, inputs]() {
						const int i = target->currentData().toInt();
						a->target = i >= 0 ? (*inputs)[(size_t)i].source : nullptr;
					});
					TypedParams(a, target, line2);
				}
				line1->addWidget(DelayWidget(a));
				auto *del = new QPushButton("×", host_);
				del->setStyleSheet("padding: 2px 8px;"); /* the window's button padding would hide the × */
				del->setToolTip(TR("Triggers", "Delete the action"));
				line1->addWidget(del);
				QObject::connect(del, &QPushButton::clicked, this, [this, g, k]() {
					Commit();
					groups_[g].actions.erase(groups_[g].actions.begin() + (long)k);
					if (sel_.first == (int)g) {
						if (sel_.second == (int)k)
							sel_ = {-1, -1};
						else if (sel_.second > (int)k)
							sel_.second--;
					}
					UpdatePicker();
					QueueRebuild();
				});
				line2->addStretch(1);
				list_->addWidget(rowW);
			}
		}
		list_->addStretch(1);
	}

	std::vector<E> events_;
	std::vector<Group> groups_;
	const std::vector<InputRef> &inputs_;
	const std::vector<std::pair<QString, QString>> &screens_;
	bool global_ = false;
	std::function<bool(E)> shown_;
	std::function<void(const myobs::Trigger &)> testFire_;
	QWidget *host_ = nullptr;
	QVBoxLayout *list_ = nullptr;
	hotkeys::FunctionPicker *picker_ = nullptr;
	QLabel *pickerTitle_ = nullptr;
	CommandButton *commandButton_ = nullptr;
	std::pair<int, int> sel_{-1, -1};
	bool loading_ = false;
};

inline std::vector<myobs::TriggerEvent> InputEvents()
{
	using E = myobs::TriggerEvent;
	return {E::OnAir, E::OnAirEnd, E::OffAir, E::OffAirEnd, E::VideoEnded, E::PreviewIn, E::PreviewOut, E::OverlayIn, E::OverlayOut,
		E::GuestJoined, E::GuestLeft, E::TimerZero, E::TimerLeft, E::ZoomSpeaker, E::ZoomHand, E::ZoomJoined, E::ZoomLeft};
}

inline std::vector<myobs::TriggerEvent> GlobalEvents()
{
	using E = myobs::TriggerEvent;
	return {E::RecordStarted, E::RecordStopped, E::StreamStarted, E::StreamStopped};
}

/* Edits `triggers` of an input (inputName; empty: only the global ones) and `global` (nullptr: no global
 * tab) in place; returns true on OK. screens: (id, title). globalFirst: open on the global tab. */
inline bool Edit(QWidget *parent, const QString &inputName, std::vector<myobs::Trigger> &triggers, std::vector<myobs::Trigger> *global,
		 const std::vector<InputRef> &inputs, const std::vector<std::pair<QString, QString>> &screens, const Options &opt,
		 bool globalFirst = false)
{
	using E = myobs::TriggerEvent;
	QDialog d(parent);
	d.setObjectName("triggersDialog");
	d.setWindowTitle(inputName.isEmpty() ? TR("Triggers", "Global triggers") : TR("Triggers", "Triggers — %1").arg(inputName));
	auto *root = new QVBoxLayout(&d);
	auto *tabs = new QTabWidget(&d);
	root->addWidget(tabs, 1);
	EventsEditor *own = nullptr, *glob = nullptr;
	if (!inputName.isEmpty()) {
		auto shown = [opt](E ev) {
			if (ev == E::VideoEnded)
				return opt.media;
			if (ev == E::TimerZero || ev == E::TimerLeft)
				return opt.timer;
			if (ev == E::ZoomSpeaker || ev == E::ZoomHand || ev == E::ZoomJoined || ev == E::ZoomLeft)
				return opt.zoom;
			if (ev == E::GuestJoined || ev == E::GuestLeft)
				return opt.call;
			return true;
		};
		own = new EventsEditor(tabs, InputEvents(), triggers, inputs, screens, false, shown, opt.testFire);
		tabs->addTab(own, inputName);
	}
	if (global) {
		glob = new EventsEditor(tabs, GlobalEvents(), *global, inputs, screens, true, [](E) { return true; }, opt.testFireGlobal);
		tabs->addTab(glob, TR("Triggers", "Global triggers"));
		if (globalFirst || !own)
			tabs->setCurrentWidget(glob);
	}

	auto *bottom = new QHBoxLayout();
	auto *copy = new QPushButton(TR("Triggers", "Copy triggers"), &d);
	copy->setToolTip(TR("Triggers", "Copy all triggers of this tab, to paste them into another input («Paste»)"));
	auto *paste = new QPushButton(TR("Triggers", "Paste triggers"), &d);
	paste->setToolTip(TR("Triggers", "Add the copied triggers to this tab (actions aimed at «this input» act on this one)"));
	paste->setEnabled(CanPaste());
	bottom->addWidget(copy);
	bottom->addWidget(paste);
	auto *hint = new QLabel(TR("Triggers", "«as it was» brings the fader back to where it was before the triggers moved it. «Command»: any function of the hot key list."), &d);
	hint->setWordWrap(true);
	bottom->addWidget(hint, 1);
	auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
	bottom->addWidget(bb);
	root->addLayout(bottom);
	auto current = [tabs]() { return static_cast<EventsEditor *>(tabs->currentWidget()); };
	QObject::connect(copy, &QPushButton::clicked, &d, [current, paste, &inputs]() {
		if (EventsEditor *e = current()) {
			Copy(e->Result(), inputs);
			paste->setEnabled(true);
		}
	});
	QObject::connect(paste, &QPushButton::clicked, &d, [current]() {
		if (EventsEditor *e = current())
			e->Paste();
	});
	QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
	QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
	d.resize(1360, 680);
	if (d.exec() != QDialog::Accepted)
		return false;
	if (own)
		triggers = own->Result();
	if (glob)
		*global = glob->Result();
	return true;
}

} // namespace triggersui
