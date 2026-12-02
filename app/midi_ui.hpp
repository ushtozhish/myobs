/* MIDI windows: Settings → MIDI (devices with activity LEDs, the bindings, presets, import / export),
 * the binding dialog (control + function from the catalogue + mode + feedback), the MIDI monitor and
 * the MIDI Learn panel. The logic is in midi_app.hpp and core/midi.hpp. */
#pragma once

#include "i18n.hpp"

#include "hotkeys.hpp"
#include "midi_app.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <functional>
#include <vector>

namespace midiui {

using midiapp::Binding;
using midiapp::Controller;
using myobs::midi::Message;
using myobs::midi::Mode;
using myobs::midi::Type;

inline QString DeviceText(const std::string &d)
{
	return d.empty() ? TR("Midi", "any device") : QString::fromStdString(d);
}

/* «X-TOUCH MINI · ch 11 · CC 1» */
inline QString BindingControl(const Binding &b)
{
	return DeviceText(b.device) + "  ·  " + TR("Midi", "ch %1").arg(midiapp::ChannelText(b.channel)) + "  ·  " +
	       midiapp::ControlText(b.type, b.number);
}

/* parameters column extra: what the control does */
inline QString BindingExtra(const Binding &b)
{
	QString t;
	if (b.Continuous()) {
		const myobs::CommandDef *d = nullptr;
		std::string name;
		myobs::CommandArgs a;
		if (myobs::CommandBus::Parse(b.line, name, a))
			d = myobs::FindCommandDef(name);
		const QString param = d && b.valueParam < (int)d->params.size() ? TR("Commands", d->params[b.valueParam].name.c_str()) : QString();
		t = TR("Midi", "%1 ← the control").arg(param);
	}
	t += (t.isEmpty() ? "" : ", ") + midiapp::ModeText(b.mode);
	return t;
}

/* ---- the binding dialog ---- */

class BindingDialog : public QDialog {
public:
	BindingDialog(QWidget *parent, const Binding *editing) : QDialog(parent)
	{
		setWindowTitle(editing ? TR("Midi", "Edit MIDI control") : TR("Midi", "Add MIDI control"));
		setObjectName("settingsDialog");
		if (parent)
			setStyleSheet(parent->window()->styleSheet());
		auto *root = new QVBoxLayout(this);

		/* the control: device, type, channel, number, Learn */
		auto *ctl = new QGroupBox(TR("Midi", "Control on the controller"), this);
		auto *cg = new QHBoxLayout(ctl);
		device_ = new QComboBox(ctl);
		device_->setEditable(true);
		device_->addItem(TR("Midi", "any device"), QString());
		for (const auto &d : Controller::Get().Devices())
			device_->addItem(QString::fromStdString(d.name), QString::fromStdString(d.name));
		device_->setMinimumContentsLength(14);
		device_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		type_ = new QComboBox(ctl);
		for (Type t : {Type::CC, Type::NoteOn, Type::PitchBend, Type::Program})
			type_->addItem(midiapp::TypeText(t), (int)t);
		channel_ = new QComboBox(ctl);
		channel_->addItem(TR("Midi", "any"), -1);
		for (int c = 0; c < 16; c++)
			channel_->addItem(QString::number(c + 1), c);
		number_ = new QSpinBox(ctl);
		number_->setRange(0, 127);
		learn_ = new QPushButton(TR("Midi", "Learn: move the control"), ctl);
		learn_->setCheckable(true);
		learn_->setAutoDefault(false);
		learn_->setToolTip(TR("Midi", "Press, then press the button or move the fader / knob on the controller"));
		cg->addWidget(new QLabel(TR("Midi", "Device:"), ctl));
		cg->addWidget(device_, 2);
		cg->addWidget(type_);
		cg->addWidget(new QLabel(TR("Midi", "Channel:"), ctl));
		cg->addWidget(channel_);
		cg->addWidget(new QLabel(TR("Midi", "No.:"), ctl));
		cg->addWidget(number_);
		cg->addWidget(learn_);
		root->addWidget(ctl);

		picker_ = new hotkeys::FunctionPicker(this);
		picker_->onChanged = [this]() { UpdateState(); };
		root->addWidget(picker_, 1);

		/* how it acts and the feedback */
		auto *opts = new QGroupBox(TR("Midi", "How it acts"), this);
		auto *of = new QFormLayout(opts);
		of->setRowWrapPolicy(QFormLayout::WrapLongRows);
		mode_ = new QComboBox(opts);
		of->addRow(TR("Midi", "Mode:"), mode_);
		rangeRow_ = new QWidget(opts);
		auto *rr = new QHBoxLayout(rangeRow_);
		rr->setContentsMargins(0, 0, 0, 0);
		taper_ = new QCheckBox(TR("Midi", "console fader travel (0 dB at 3/4)"), rangeRow_);
		min_ = new QDoubleSpinBox(rangeRow_);
		max_ = new QDoubleSpinBox(rangeRow_);
		for (QDoubleSpinBox *s : {min_, max_}) {
			s->setRange(-1000, 100000);
			s->setDecimals(1);
		}
		rr->addWidget(taper_);
		rr->addWidget(new QLabel(TR("Midi", "from"), rangeRow_));
		rr->addWidget(min_);
		rr->addWidget(new QLabel(TR("Midi", "to"), rangeRow_));
		rr->addWidget(max_);
		rr->addStretch(1);
		connect(taper_, &QCheckBox::toggled, this, [this]() { UpdateState(); });
		of->addRow(TR("Midi", "Value range:"), rangeRow_);
		sens_ = new QDoubleSpinBox(opts);
		sens_->setRange(0.1, 50);
		sens_->setDecimals(1);
		sens_->setValue(1.0);
		sens_->setToolTip(TR("Midi", "Relative encoders: steps of 1/127 per tick (clip jog: frames per tick)"));
		of->addRow(TR("Midi", "Encoder speed:"), sens_);
		feedback_ = new QCheckBox(TR("Midi", "Send the state back to the controller (LEDs: tally, on / off; motor faders, LED rings)"), opts);
		of->addRow(feedback_);
		fbRow_ = new QWidget(opts);
		auto *fr = new QHBoxLayout(fbRow_);
		fr->setContentsMargins(0, 0, 0, 0);
		onV_ = new QSpinBox(fbRow_);
		offV_ = new QSpinBox(fbRow_);
		pvV_ = new QSpinBox(fbRow_);
		for (QSpinBox *s : {onV_, offV_, pvV_})
			s->setRange(0, 127);
		onLabel_ = new QLabel(TR("Midi", "on:"), fbRow_);
		offLabel_ = new QLabel(TR("Midi", "off:"), fbRow_);
		pvLabel_ = new QLabel(TR("Midi", "in Preview:"), fbRow_);
		fr->addWidget(onLabel_);
		fr->addWidget(onV_);
		fr->addWidget(offLabel_);
		fr->addWidget(offV_);
		fr->addWidget(pvLabel_);
		fr->addWidget(pvV_);
		fr->addStretch(1);
		of->addRow(TR("Midi", "LED values:"), fbRow_);
		auto *where = new QWidget(opts);
		auto *wr = new QHBoxLayout(where);
		wr->setContentsMargins(0, 0, 0, 0);
		fbChannel_ = new QComboBox(where);
		fbChannel_->addItem(TR("Midi", "as the control"), -1);
		for (int c = 0; c < 16; c++)
			fbChannel_->addItem(QString::number(c + 1), c);
		fbNumber_ = new QSpinBox(where);
		fbNumber_->setRange(-1, 127);
		fbNumber_->setSpecialValueText(TR("Midi", "as the control"));
		wr->addWidget(new QLabel(TR("Midi", "channel"), where));
		wr->addWidget(fbChannel_);
		wr->addWidget(new QLabel(TR("Midi", "note / CC"), where));
		wr->addWidget(fbNumber_);
		wr->addStretch(1);
		of->addRow(TR("Midi", "Feedback to:"), where);
		root->addWidget(opts);

		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
		ok_ = bb->button(QDialogButtonBox::Ok);
		ok_->setText(TR("Settings", "OK"));
		bb->button(QDialogButtonBox::Cancel)->setText(TR("Settings", "Cancel"));
		for (QAbstractButton *b : bb->buttons())
			if (auto *pb = qobject_cast<QPushButton *>(b))
				pb->setAutoDefault(false);
		connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
		connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
		root->addWidget(bb);

		connect(type_, &QComboBox::currentIndexChanged, this, [this]() {
			picker_->SetValueMode(Fader());
			UpdateState();
		});
		connect(feedback_, &QCheckBox::toggled, this, [this]() { UpdateState(); });
		connect(learn_, &QPushButton::toggled, this, [this](bool on) { Capture(on); });
		listener_ = Controller::Get().Listen([this]() { Captured(); });

		Binding b = editing ? *editing : Binding();
		if (!editing) {
			b.type = Type::NoteOn;
			b.line = "cut";
		}
		Set(b);
		resize(880, 760);
	}

	~BindingDialog() override
	{
		Capture(false);
		Controller::Get().Unlisten(listener_);
	}

	void Set(const Binding &b)
	{
		loading_ = true;
		int at = device_->findData(QString::fromStdString(b.device));
		if (at < 0) {
			device_->addItem(QString::fromStdString(b.device), QString::fromStdString(b.device));
			at = device_->count() - 1;
		}
		device_->setCurrentIndex(at);
		type_->setCurrentIndex(std::max(0, type_->findData((int)(b.type == Type::NoteOff ? Type::NoteOn : b.type))));
		channel_->setCurrentIndex(std::max(0, channel_->findData(b.channel)));
		number_->setValue(b.number);
		picker_->SetValueMode(Fader());
		picker_->ChooseLine(QString::fromStdString(b.line), b.valueParam);
		taper_->setChecked(b.taper);
		min_->setValue(b.min);
		max_->setValue(b.max);
		sens_->setValue(b.sensitivity);
		feedback_->setChecked(b.feedback);
		onV_->setValue(b.onValue);
		offV_->setValue(b.offValue);
		pvV_->setValue(b.previewValue);
		fbChannel_->setCurrentIndex(std::max(0, fbChannel_->findData(b.feedbackChannel)));
		fbNumber_->setValue(b.feedbackNumber);
		fbLo_ = b.feedbackLo;
		fbHi_ = b.feedbackHi;
		loading_ = false;
		modesForFader_ = Fader() && picker_->ValueParam() >= 0;
		lastFn_ = picker_->Current();
		lastVp_ = picker_->ValueParam();
		FillModes(b.mode);
		UpdateState();
	}

	Binding Result() const
	{
		Binding b;
		b.device = device_->currentIndex() >= 0 && device_->currentText() == device_->itemText(device_->currentIndex())
				   ? device_->currentData().toString().toStdString()
				   : device_->currentText().trimmed().toStdString();
		b.type = (Type)type_->currentData().toInt();
		b.channel = channel_->currentData().toInt();
		b.number = b.type == Type::PitchBend ? 0 : number_->value();
		b.valueParam = Fader() ? picker_->ValueParam() : -1;
		b.line = picker_->Line().toStdString();
		b.mode = (Mode)mode_->currentData().toInt();
		b.taper = taper_->isChecked();
		b.min = b.taper ? 0.0 : min_->value();
		b.max = b.taper ? 0.0 : max_->value();
		b.sensitivity = sens_->value();
		b.feedback = feedback_->isChecked();
		b.onValue = onV_->value();
		b.offValue = offV_->value();
		b.previewValue = pvV_->value();
		b.feedbackChannel = fbChannel_->currentData().toInt();
		b.feedbackNumber = fbNumber_->value();
		b.feedbackLo = fbLo_;
		b.feedbackHi = fbHi_;
		return b;
	}

	/* demo: show it as if Learn waits for the control */
	void DemoLearn() { learn_->setChecked(true); }

private:
	bool Fader() const
	{
		const Type t = (Type)type_->currentData().toInt();
		return t == Type::CC || t == Type::PitchBend;
	}

	void FillModes(Mode keep)
	{
		const bool fader = Fader() && picker_->ValueParam() >= 0;
		std::vector<Mode> modes = fader ? std::vector<Mode>{Mode::Takeover, Mode::Absolute, Mode::RelTwos, Mode::RelOffset, Mode::RelSign}
						: std::vector<Mode>{Mode::Trigger, Mode::Toggle, Mode::Momentary};
		const QSignalBlocker block(mode_);
		mode_->clear();
		for (Mode m : modes)
			mode_->addItem(midiapp::ModeText(m), (int)m);
		const int at = mode_->findData((int)keep);
		mode_->setCurrentIndex(at >= 0 ? at : 0);
	}

	void UpdateState()
	{
		if (loading_ || !mode_ || !ok_)
			return;
		const bool fader = Fader() && picker_->ValueParam() >= 0;
		const QString fn = picker_->Current();
		const int vp = picker_->ValueParam();
		if (fader != modesForFader_ || fn != lastFn_ || vp != lastVp_) {
			/* another function or value: what suits it (taper for dB, the range, the mode) */
			modesForFader_ = fader;
			lastFn_ = fn;
			lastVp_ = vp;
			const Binding s = myobs::midi::Suggest(picker_->Line().toStdString(), fader ? vp : -1, (Type)type_->currentData().toInt());
			FillModes(s.mode);
			if (fader) {
				taper_->setChecked(s.taper);
				double lo = 0, hi = 1;
				myobs::midi::ValueRange(s, lo, hi);
				min_->setValue(lo);
				max_->setValue(hi);
			}
		}
		rangeRow_->setEnabled(fader);
		min_->setEnabled(fader && !taper_->isChecked());
		max_->setEnabled(fader && !taper_->isChecked());
		sens_->setEnabled(fader);
		fbRow_->setEnabled(feedback_->isChecked() && !fader);
		ok_->setEnabled(!fn.isEmpty());
	}

	void Capture(bool on)
	{
		if (capturing_ == on)
			return;
		capturing_ = on;
		Controller::Get().Engine().learning = on || Controller::Get().LearnState().active;
		seen_ = Controller::Get().Log().size();
		if (learn_->isChecked() != on) {
			const QSignalBlocker block(learn_);
			learn_->setChecked(on);
		}
		learn_->setText(on ? TR("Midi", "Move the control now…") : TR("Midi", "Learn: move the control"));
	}

	void Captured()
	{
		if (!capturing_)
			return;
		const auto &log = Controller::Get().Log();
		if (log.size() == seen_)
			return;
		const auto &l = log.back();
		seen_ = log.size();
		if (l.m.type == Type::NoteOff || (l.m.type == Type::NoteOn && l.m.value == 0))
			return; /* the release of a button */
		int at = device_->findData(l.device);
		if (at < 0) {
			device_->addItem(l.device, l.device);
			at = device_->count() - 1;
		}
		device_->setCurrentIndex(at);
		type_->setCurrentIndex(std::max(0, type_->findData((int)l.m.type)));
		channel_->setCurrentIndex(std::max(0, channel_->findData(l.m.channel)));
		number_->setValue(l.m.number);
		Capture(false);
	}

	QComboBox *device_ = nullptr, *type_ = nullptr, *channel_ = nullptr, *mode_ = nullptr, *fbChannel_ = nullptr;
	QSpinBox *number_ = nullptr, *onV_ = nullptr, *offV_ = nullptr, *pvV_ = nullptr, *fbNumber_ = nullptr;
	QDoubleSpinBox *min_ = nullptr, *max_ = nullptr, *sens_ = nullptr;
	QCheckBox *taper_ = nullptr, *feedback_ = nullptr;
	QLabel *onLabel_ = nullptr, *offLabel_ = nullptr, *pvLabel_ = nullptr;
	QWidget *rangeRow_ = nullptr, *fbRow_ = nullptr;
	QPushButton *learn_ = nullptr, *ok_ = nullptr;
	hotkeys::FunctionPicker *picker_ = nullptr;
	int fbLo_ = 0, fbHi_ = 127;
	bool loading_ = false, capturing_ = false, modesForFader_ = false;
	QString lastFn_;
	int lastVp_ = -1;
	size_t seen_ = 0;
	int listener_ = 0;
};

/* ---- the MIDI monitor ---- */

class Monitor : public QDialog {
public:
	explicit Monitor(QWidget *parent) : QDialog(parent)
	{
		setWindowTitle(TR("Midi", "MIDI monitor — MyOBS"));
		setObjectName("settingsDialog");
		setAttribute(Qt::WA_DeleteOnClose);
		setProperty("myobsHotkeys", false);
		auto *v = new QVBoxLayout(this);
		auto *note = new QLabel(TR("Midi", "Every message from the MIDI controllers (clock and active sensing are not shown) and the functions it ran. Use it to set up a controller."), this);
		note->setWordWrap(true);
		note->setObjectName("settingsNote");
		v->addWidget(note);
		text_ = new QPlainTextEdit(this);
		text_->setObjectName("midiMonitor");
		text_->setReadOnly(true);
		text_->setMaximumBlockCount(2000);
		text_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
		text_->setLineWrapMode(QPlainTextEdit::NoWrap);
		v->addWidget(text_, 1);
		auto *row = new QHBoxLayout();
		pause_ = new QPushButton(TR("Midi", "Pause"), this);
		pause_->setCheckable(true);
		auto *clear = new QPushButton(TR("Midi", "Clear"), this);
		auto *close = new QPushButton(TR("Settings", "Close"), this);
		for (QPushButton *b : {pause_, clear, close})
			b->setAutoDefault(false);
		connect(clear, &QPushButton::clicked, this, [this]() {
			text_->clear();
			Controller::Get().ClearLog();
			shown_ = 0;
		});
		connect(close, &QPushButton::clicked, this, &QDialog::close);
		row->addWidget(pause_);
		row->addWidget(clear);
		row->addStretch(1);
		row->addWidget(close);
		v->addLayout(row);
		for (const auto &l : Controller::Get().Log())
			Append(l);
		shown_ = Controller::Get().Log().size();
		listener_ = Controller::Get().Listen([this]() { Update(); });
		resize(760, 460);
	}
	~Monitor() override { Controller::Get().Unlisten(listener_); }

private:
	void Update()
	{
		const auto &log = Controller::Get().Log();
		if (pause_->isChecked()) {
			shown_ = log.size();
			return;
		}
		if (shown_ > log.size())
			shown_ = 0;
		/* the log keeps 1000 lines: what came since the last look */
		const size_t from = log.size() >= 1000 && shown_ == log.size() ? log.size() : shown_;
		for (size_t i = from; i < log.size(); i++)
			Append(log[i]);
		shown_ = log.size();
	}

	void Append(const Controller::LogLine &l)
	{
		QString line = l.time + "  " + l.device.leftJustified(24, ' ', true) + "  " + midiapp::MessageText(l.m);
		if (!l.actions.isEmpty())
			line += "   →  " + l.actions.join("  |  ");
		text_->appendPlainText(line);
	}

	QPlainTextEdit *text_ = nullptr;
	QPushButton *pause_ = nullptr;
	size_t shown_ = 0;
	int listener_ = 0;
};

/* ---- MIDI Learn: a small window over the program ---- */

class LearnPanel : public QDialog {
public:
	explicit LearnPanel(QWidget *parent) : QDialog(parent, Qt::Tool | Qt::WindowStaysOnTopHint)
	{
		setWindowTitle(TR("Midi", "MIDI Learn"));
		setObjectName("settingsDialog");
		setAttribute(Qt::WA_DeleteOnClose);
		setModal(false);
		auto *v = new QVBoxLayout(this);
		auto *how = new QLabel(TR("Midi", "1. Click a button or move a fader in MyOBS (a tile, CUT, a mixer fader, the T-bar…) — or choose a function.\n2. Press the button or move the fader / knob on the MIDI controller.\nThe order does not matter. Then the next one; «Done» when finished."), this);
		how->setWordWrap(true);
		v->addWidget(how);
		target_ = new QLabel(this);
		target_->setObjectName("learnTarget");
		target_->setWordWrap(true);
		control_ = new QLabel(this);
		control_->setObjectName("learnControl");
		control_->setWordWrap(true);
		last_ = new QLabel(this);
		last_->setObjectName("settingsWarn");
		last_->setWordWrap(true);
		v->addWidget(target_);
		v->addWidget(control_);
		v->addWidget(last_);
		auto *row = new QHBoxLayout();
		auto *choose = new QPushButton(TR("Midi", "Choose a function…"), this);
		auto *done = new QPushButton(TR("Midi", "Done"), this);
		for (QPushButton *b : {choose, done})
			b->setAutoDefault(false);
		connect(choose, &QPushButton::clicked, this, [this]() { ChooseFunction(); });
		connect(done, &QPushButton::clicked, this, &QDialog::close);
		row->addWidget(choose);
		row->addStretch(1);
		row->addWidget(done);
		v->addLayout(row);
		Controller::Get().BeginLearn();
		listener_ = Controller::Get().Listen([this]() { Update(); });
		Update();
		resize(520, 240);
	}

	~LearnPanel() override
	{
		Controller::Get().Unlisten(listener_);
		Controller::Get().EndLearn();
	}

private:
	void Update()
	{
		const Controller::Learn &st = Controller::Get().LearnState();
		target_->setText(st.haveTarget ? TR("Midi", "✔ Function: %1").arg(hotkeys::Describe(QString::fromStdString(st.line)) +
										 (st.valueParam >= 0 ? TR("Midi", " (fader)") : QString()))
					       : TR("Midi", "… Function: waiting for a click or a fader in MyOBS"));
		control_->setText(st.haveControl ? TR("Midi", "✔ Control: %1 · %2").arg(QString::fromStdString(st.device), midiapp::MessageText(st.control))
						 : TR("Midi", "… Control: waiting for the MIDI controller"));
		last_->setText(st.last);
		last_->setVisible(!st.last.isEmpty());
	}

	void ChooseFunction()
	{
		QDialog d(this);
		d.setWindowTitle(TR("Midi", "Choose a function"));
		d.setObjectName("settingsDialog");
		d.setStyleSheet(styleSheet());
		auto *v = new QVBoxLayout(&d);
		auto *fader = new QCheckBox(TR("Midi", "for a fader or a knob (a value comes from the control)"), &d);
		auto *picker = new hotkeys::FunctionPicker(&d);
		connect(fader, &QCheckBox::toggled, &d, [picker](bool on) { picker->SetValueMode(on); });
		v->addWidget(fader);
		v->addWidget(picker, 1);
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
		bb->button(QDialogButtonBox::Ok)->setText(TR("Settings", "OK"));
		bb->button(QDialogButtonBox::Cancel)->setText(TR("Settings", "Cancel"));
		connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
		connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
		v->addWidget(bb);
		d.resize(760, 560);
		if (d.exec() == QDialog::Accepted && !picker->Current().isEmpty())
			Controller::Get().LearnTarget(picker->Line().toStdString(), fader->isChecked() ? picker->ValueParam() : -1);
	}

	QLabel *target_ = nullptr, *control_ = nullptr, *last_ = nullptr;
	int listener_ = 0;
};

/* ---- Settings → MIDI ---- */

class MidiPage : public QWidget {
public:
	explicit MidiPage(QWidget *parent) : QWidget(parent), list_(Controller::Get().Bindings())
	{
		auto *v = new QVBoxLayout(this);
		auto *note = new QLabel(TR("Midi", "Any MIDI controller can run the show: buttons — any function (switching, sound on / off, overlays, recording…), faders and knobs — input and bus faders, headphones, the T-bar, gain, balance, clip jog. Controllers plugged in while the program runs work at once. LEDs and motor faders show the state."), this);
		note->setWordWrap(true);
		note->setObjectName("settingsNote");
		v->addWidget(note);

		auto *devBox = new QGroupBox(TR("Midi", "Devices"), this);
		auto *dv = new QVBoxLayout(devBox);
		devices_ = new QTableWidget(0, 4, devBox);
		devices_->setObjectName("midiDevices");
		devices_->setHorizontalHeaderLabels({"", TR("Midi", "Device"), TR("Midi", "State"), TR("Midi", "Feedback (LEDs, motors)")});
		devices_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
		devices_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
		devices_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
		devices_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
		devices_->verticalHeader()->hide();
		devices_->setEditTriggers(QAbstractItemView::NoEditTriggers);
		devices_->setSelectionMode(QAbstractItemView::NoSelection);
		devices_->setMinimumHeight(96);
		devices_->setMaximumHeight(150);
		dv->addWidget(devices_);
		noDevices_ = new QLabel(TR("Midi", "No MIDI devices. Plug a controller in — it appears here by itself."), devBox);
		noDevices_->setObjectName("settingsNote");
		noDevices_->setWordWrap(true);
		dv->addWidget(noDevices_);
		v->addWidget(devBox);

		table_ = new QTableWidget(0, 4, this);
		table_->setObjectName("midiTable");
		table_->setHorizontalHeaderLabels({TR("Midi", "Control"), TR("Hotkeys", "Function"), TR("Hotkeys", "Parameters"), TR("Midi", "Feedback")});
		table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
		table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
		table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
		table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
		table_->verticalHeader()->hide();
		table_->setSelectionBehavior(QAbstractItemView::SelectRows);
		table_->setSelectionMode(QAbstractItemView::SingleSelection);
		table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
		table_->setWordWrap(true);
		table_->setMinimumHeight(220);
		connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) { Edit(row); });
		v->addWidget(table_, 1);

		auto *row1 = new QHBoxLayout();
		auto *row2 = new QHBoxLayout();
		auto button = [this](const QString &text, QHBoxLayout *row) {
			auto *b = new QPushButton(text, this);
			b->setAutoDefault(false);
			row->addWidget(b);
			return b;
		};
		QPushButton *learn = button(TR("Midi", "MIDI Learn…"), row1);
		learn->setObjectName("midiLearn");
		learn->setToolTip(TR("Midi", "Click a button or move a fader in MyOBS, then the control on the controller"));
		connect(learn, &QPushButton::clicked, this, [this]() {
			if (onLearn)
				onLearn();
		});
		connect(button(TR("Hotkeys", "Add…"), row1), &QPushButton::clicked, this, [this]() { Add(); });
		connect(button(TR("Hotkeys", "Edit…"), row1), &QPushButton::clicked, this, [this]() { Edit(table_->currentRow()); });
		connect(button(TR("Hotkeys", "Remove"), row1), &QPushButton::clicked, this, [this]() { Remove(table_->currentRow()); });
		connect(button(TR("Midi", "Monitor…"), row1), &QPushButton::clicked, this, []() { myobs::Commands().Run("midi/monitor"); });
		row1->addStretch(1);
		QPushButton *presets = button(TR("Midi", "Preset for a controller…"), row2);
		connect(presets, &QPushButton::clicked, this, [this, presets]() { PresetMenu(presets); });
		connect(button(TR("Hotkeys", "Export…"), row2), &QPushButton::clicked, this, [this]() {
			const QString path = QFileDialog::getSaveFileName(this, TR("Midi", "Export the MIDI mapping"), "myobs-midi.json", TR("Midi", "MIDI mapping (*.json)"));
			if (!path.isEmpty() && !midiapp::ExportFile(list_, path))
				QMessageBox::warning(this, "MIDI", TR("Hotkeys", "The file could not be written."));
		});
		connect(button(TR("Hotkeys", "Import…"), row2), &QPushButton::clicked, this, [this]() {
			const QString path = QFileDialog::getOpenFileName(this, TR("Midi", "Import a MIDI mapping"), QString(), TR("Midi", "MIDI mapping (*.json)"));
			std::vector<Binding> l;
			if (path.isEmpty())
				return;
			if (!midiapp::ImportFile(path, l)) {
				QMessageBox::warning(this, "MIDI", TR("Midi", "This is not a MyOBS MIDI mapping file."));
				return;
			}
			list_ = l;
			Fill();
		});
		connect(button(TR("Midi", "Remove all"), row2), &QPushButton::clicked, this, [this]() {
			if (QMessageBox::question(this, "MIDI", TR("Midi", "Remove every MIDI binding?")) == QMessageBox::Yes) {
				list_.clear();
				Fill();
			}
		});
		row2->addStretch(1);
		v->addLayout(row1);
		v->addLayout(row2);
		inProject_ = new QCheckBox(TR("Midi", "Keep the mapping in the project too (a project with its own mapping uses it; otherwise the mapping of this computer)"), this);
		inProject_->setChecked(midiapp::InProject());
		v->addWidget(inProject_);
		Fill();
		FillDevices();
		listener_ = Controller::Get().Listen([this]() {
			if (Signature() != shown_)
				FillDevices();
		});
		connect(&leds_, &QTimer::timeout, this, [this]() { UpdateLeds(); });
		leds_.start(80);
	}
	~MidiPage() override { Controller::Get().Unlisten(listener_); }

	std::function<void()> onLearn;   /* save, close the settings, MIDI Learn over the program */
	std::function<void()> onChanged; /* the bindings changed (the hot keys table shows them) */

	void Save() { Controller::Get().SetBindings(list_, inProject_->isChecked()); }

	/* rows for the hot keys table */
	std::vector<hotkeys::ExternalRow> Rows() const
	{
		std::vector<hotkeys::ExternalRow> l;
		for (const Binding &b : list_)
			l.push_back({"MIDI", BindingControl(b), QString::fromStdString(b.line), b.Continuous() ? BindingExtra(b) : QString()});
		return l;
	}
	void Add()
	{
		BindingDialog d(this, nullptr);
		if (d.exec() == QDialog::Accepted)
			Put(d.Result());
	}
	void Edit(int row)
	{
		if (row < 0 || row >= (int)list_.size())
			return;
		BindingDialog d(this, &list_[row]);
		if (d.exec() == QDialog::Accepted) {
			list_.erase(list_.begin() + row);
			Put(d.Result());
		}
	}
	void Remove(int row)
	{
		if (row < 0 || row >= (int)list_.size())
			return;
		list_.erase(list_.begin() + row);
		Fill();
	}

	/* demo: a preset applied to a device, the add dialog */
	void DemoPreset(int index, const std::string &device)
	{
		list_ = midiapp::MakePreset(midiapp::Presets()[index], device);
		Fill();
	}
	BindingDialog *DemoDialog()
	{
		auto *d = new BindingDialog(this, list_.empty() ? nullptr : &list_[0]);
		d->setAttribute(Qt::WA_DeleteOnClose);
		return d;
	}

private:
	void Put(const Binding &b)
	{
		Controller::Put(list_, b);
		Fill();
		for (int r = 0; r < (int)list_.size(); r++)
			if (list_[r].SameControl(b))
				table_->selectRow(r);
	}

	void Fill()
	{
		std::stable_sort(list_.begin(), list_.end(), [](const Binding &a, const Binding &b) {
			if (a.device != b.device)
				return a.device < b.device;
			if (a.type != b.type)
				return (int)a.type < (int)b.type;
			return a.number < b.number;
		});
		table_->setRowCount((int)list_.size());
		for (int r = 0; r < (int)list_.size(); r++) {
			const Binding &b = list_[r];
			QString fn, params;
			hotkeys::Describe(QString::fromStdString(b.line), &fn, &params);
			const QString extra = BindingExtra(b);
			auto *c = new QTableWidgetItem(BindingControl(b));
			c->setToolTip(QString::fromStdString(b.line));
			table_->setItem(r, 0, c);
			table_->setItem(r, 1, new QTableWidgetItem(fn));
			table_->setItem(r, 2, new QTableWidgetItem(params.isEmpty() ? extra : params + "  ·  " + extra));
			table_->setItem(r, 3, new QTableWidgetItem(b.feedback ? TR("Midi", "yes") : TR("Midi", "no")));
		}
		table_->resizeRowsToContents();
		if (onChanged)
			onChanged();
	}

	QString Signature() const
	{
		QString s;
		for (const auto &d : Controller::Get().Devices())
			s += QString::fromStdString(d.name + "|" + d.output) + QString("|%1%2%3;").arg(d.enabled).arg(d.open).arg(d.outputOpen);
		return s;
	}

	void FillDevices()
	{
		shown_ = Signature();
		const auto devs = Controller::Get().Devices();
		devices_->setRowCount((int)devs.size());
		for (int r = 0; r < (int)devs.size(); r++) {
			const auto &d = devs[r];
			auto *led = new QLabel(QString::fromUtf8("●"), devices_);
			led->setObjectName("midiLed");
			led->setAlignment(Qt::AlignCenter);
			led->setMinimumWidth(24);
			devices_->setCellWidget(r, 0, led);
			auto *use = new QCheckBox(QString::fromStdString(d.name), devices_);
			use->setChecked(d.enabled);
			use->setToolTip(TR("Midi", "Off: MyOBS does not use this device"));
			const std::string name = d.name;
			connect(use, &QCheckBox::toggled, this, [name](bool on) { Controller::Get().SetDeviceEnabled(name, on); });
			devices_->setCellWidget(r, 1, use);
			devices_->setItem(r, 2, new QTableWidgetItem(!d.enabled ? TR("Midi", "off") : d.open ? TR("Midi", "connected") : TR("Midi", "busy (another program?)")));
			devices_->setItem(r, 3, new QTableWidgetItem(d.outputOpen ? QString::fromStdString(d.output) : TR("Midi", "— (no MIDI out)")));
		}
		devices_->setVisible(!devs.empty());
		noDevices_->setVisible(devs.empty());
		UpdateLeds();
	}

	/* green while the device sends, dim when quiet, grey when not connected */
	void UpdateLeds()
	{
		const auto devs = Controller::Get().Devices();
		const uint64_t now = midiapp::NowMs();
		for (int r = 0; r < devices_->rowCount() && r < (int)devs.size(); r++) {
			auto *led = qobject_cast<QLabel *>(devices_->cellWidget(r, 0));
			if (!led)
				continue;
			const uint64_t at = Controller::Get().LastActivity(devs[r].name);
			const bool active = at && now - at < 150;
			const char *color = !devs[r].open ? "#555a62" : active ? "#3ce06a" : "#1f5a2e";
			const QString css = QString("color: %1; font-size: 16px;").arg(color);
			if (led->styleSheet() != css)
				led->setStyleSheet(css);
		}
	}

	void PresetMenu(QWidget *anchor)
	{
		QMenu menu(this);
		for (int i = 0; i < (int)midiapp::Presets().size(); i++) {
			const midiapp::Preset &p = midiapp::Presets()[i];
			QAction *a = menu.addAction(p.title);
			a->setToolTip(p.note);
			connect(a, &QAction::triggered, this, [this, i]() { ApplyPreset(i); });
		}
		menu.setToolTipsVisible(true);
		menu.exec(anchor->mapToGlobal(QPoint(0, anchor->height())));
	}

	void ApplyPreset(int index)
	{
		const midiapp::Preset &p = midiapp::Presets()[index];
		/* the device: one connected whose name has the controller's name, else «any device» */
		std::string device;
		for (const auto &d : Controller::Get().Devices())
			if (QString::fromStdString(d.name).contains(p.match, Qt::CaseInsensitive)) {
				device = d.name;
				break;
			}
		QMessageBox box(QMessageBox::Question, p.title,
				TR("Midi", "%1\n\nDevice: %2.\nAdd these bindings (a control already bound gets the preset's function)?").arg(p.note, DeviceText(device)),
				QMessageBox::Yes | QMessageBox::No, this);
		box.button(QMessageBox::Yes)->setText(TR("Midi", "Add"));
		box.button(QMessageBox::No)->setText(TR("Settings", "Cancel"));
		if (box.exec() != QMessageBox::Yes)
			return;
		for (const Binding &b : midiapp::MakePreset(p, device))
			Controller::Put(list_, b);
		Fill();
	}

	std::vector<Binding> list_;
	QTableWidget *devices_ = nullptr, *table_ = nullptr;
	QLabel *noDevices_ = nullptr;
	QCheckBox *inProject_ = nullptr;
	QString shown_;
	QTimer leds_;
	int listener_ = 0;
};

/* the windows of midi/learn and midi/monitor, over the main window */
inline void Install(QWidget *window, const QString &dialogStyle)
{
	static QPointer<LearnPanel> learn;
	static QPointer<Monitor> monitor;
	Controller::Get().openLearn = [window, dialogStyle]() {
		if (!learn) {
			learn = new LearnPanel(window);
			learn->setStyleSheet(dialogStyle);
			const QRect g = window->geometry();
			learn->move(g.right() - learn->width() - 40, g.top() + 80);
		}
		learn->show();
		learn->raise();
	};
	Controller::Get().openMonitor = [window, dialogStyle]() {
		if (!monitor) {
			monitor = new Monitor(window);
			monitor->setStyleSheet(dialogStyle);
		}
		monitor->show();
		monitor->raise();
		monitor->activateWindow();
	};
}

} // namespace midiui
