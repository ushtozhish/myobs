/* «Эхоподавление» of an input (core/aec.hpp) in its «Аудио настройки» dialog: on / off, the reference
 * (what the speakers play: a bus, the headphones / monitoring device or an output device), the
 * strength, an extra delay of the reference, and a live view of what happens - the reference, the
 * microphone before and after, how much quieter the echo got, AEC3's ERLE and its delay estimate, and
 * whether echo is found now. Every change applies at once and is saved with the input. */
#pragma once

#include "i18n.hpp"

#include "aec.hpp"
#include "audiobus.hpp"
#include "audiofx.hpp"
#include "audiowidgets.hpp"
#include "devices.hpp"
#include "knob.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QTimer>
#include <QVBoxLayout>

#include <functional>
#include <memory>

namespace aecui {

/* the name of a reference key for the operator */
inline QString RefName(const std::string &key, int busCount)
{
	if (key == myobs::aec::kCallsRef)
		return TR("Sound", "Automatic: all call guests");
	if (key == myobs::aec::kHeadphonesRef)
		return TR("Sound", "Headphones / monitoring");
	for (int b = 0; b < busCount; b++)
		if (key == myobs::aec::BusRef(b))
			return b == 0 ? TR("Sound", "Bus to the hall: Master (M)") : TR("Sound", "Bus to the hall: %1").arg(audioui::BusLetter(b));
	if (key.rfind("dev:", 0) == 0) {
		const std::string id = key.substr(4);
		for (const myobs::AudioDeviceInfo &d : myobs::ListOutputDevices())
			if (d.id == id)
				return TR("Sound", "Output to the hall: %1").arg(QString::fromStdString(d.name));
		return TR("Sound", "Output to the hall: %1").arg(QString::fromStdString(id));
	}
	return QString::fromStdString(key);
}

class AecBox : public QGroupBox {
public:
	/* bus >= 0: the echo cancellation of that bus (its sum of everything but the calls), else of the input src */
	AecBox(myobs::AudioBus &a, obs_source_t *src, int busCount, std::function<void()> changed, QWidget *parent, int bus = -1)
		: QGroupBox(parent), a_(a), src_(src), bus_(bus), busCount_(busCount), changed_(std::move(changed)),
		  aec_(bus >= 0 ? myobs::aec::ForBus(bus) : (myobs::fx::InputChain(src), myobs::aec::ForInput(src)))
	{
		setObjectName("aecBox");
		s_ = aec_->Get();
		auto *v = new QVBoxLayout(this);
		auto *row = new QHBoxLayout();
		on_ = new QCheckBox(TR("Sound", "Echo cancellation"), this);
		QFont bold = on_->font();
		bold.setBold(true);
		on_->setFont(bold);
		on_->setToolTip(TR("Sound", "Removes from this microphone what the speakers play: a call guest who comes out of the studio speakers and back into the microphone no longer hears himself. Runs after the channels and the gain, before the gate and EQ."));
		row->addWidget(on_);
		row->addSpacing(8);
		auto *refLabel = new QLabel(TR("Sound", "What to cut out"), this);
		refLabel->setWordWrap(true);
		row->addWidget(refLabel);
		ref_ = new QComboBox(this);
		ref_->setToolTip(TR("Sound", "What the hall hears from the calls - it is cut out of this input. «Automatic: all call guests» - every call input at once, however many guests. Or the bus you send to the hall, or the output device the hall's sound plays from - when clips or music also play there and should be cut out too. It must not contain this input itself."));
		row->addWidget(ref_, 1);
		row->addSpacing(8);
		auto *strengthLabel = new QLabel(TR("Sound", "Strength"), this);
		row->addWidget(strengthLabel);
		strength_ = new QComboBox(this);
		strength_->addItem(TR("Sound", "Soft"), (int)myobs::aec::Strength::Soft);
		strength_->addItem(TR("Sound", "Normal"), (int)myobs::aec::Strength::Normal);
		strength_->addItem(TR("Sound", "High"), (int)myobs::aec::Strength::High);
		strength_->setToolTip(TR("Sound", "How hard the rest of the echo is suppressed. Soft: the studio voice stays most natural while both talk, a little of the echo's tail may pass. Normal: WebRTC's own tuning. High: the least echo, the studio voice may duck a little while the guest talks."));
		const bool strength = myobs::aec::StrengthAvailable();
		strengthLabel->setVisible(strength);
		strength_->setVisible(strength);
		row->addWidget(strength_);
		v->addLayout(row);

		auto *row2 = new QHBoxLayout();
		delay_ = new knobui::Knob(TR("Sound", "Extra delay of the reference"), {0.0, 1000.0, 0.0, 0, TR("Sound", " ms")}, this, knobui::Look::Slider);
		delay_->SetToolTip(TR("Sound", "The canceller finds the delay between the speakers and the microphone itself (up to about half a second). Only if the speakers play much later (a device with a large delay setting) add that here. Right click: 0."));
		row2->addWidget(delay_, 1);
		v->addLayout(row2);
		/* what it is for, in a sentence: it is not an effect on the voice */
		auto *what = new QLabel(bus_ >= 0 ? TR("Sound", "Turn it on for the bus you give to the guests. The microphones in the hall catch the guests' voices "
								     "from the speakers - they are cut out of this bus, and the guests do not hear themselves. The calls "
								     "themselves in this bus are not touched: the guests hear each other.")
						  : TR("Sound", "Turn it on for the sound you give to the guests (the speakers' microphones, the hall's sound from the desk / OB van). "
							     "The microphones in the hall catch the guests' voices from the speakers - here they are cut out, and the guests "
							     "do not hear themselves."),
					this);
		what->setObjectName("settingsNote");
		what->setWordWrap(true);
		what->setStyleSheet("color: #8a9099;");
		v->addWidget(what);

		live_ = new QLabel(this);
		live_->setObjectName("aecLive");
		live_->setWordWrap(true);
		live_->setTextFormat(Qt::RichText);
		v->addWidget(live_);
		warn_ = new QLabel(this);
		warn_->setObjectName("settingsNote");
		warn_->setWordWrap(true);
		warn_->setStyleSheet("color: #ffb347;");
		v->addWidget(warn_);
		lib_ = new QLabel(this);
		lib_->setObjectName("settingsNote");
		lib_->setWordWrap(true);
		lib_->setText(myobs::aec::Available()
				      ? TR("Sound", "Engine: %1 · 10 ms frames, adds 10 ms while on").arg(QString::fromLatin1(myobs::aec::LibraryName()))
				      : TR("Sound", "Echo cancellation is unavailable: this build of the program has no webrtc-audio-processing library."));
		v->addWidget(lib_);

		FillRefs();
		Sync();
		connect(on_, &QCheckBox::toggled, this, [this](bool b) {
			s_.on = b;
			Apply();
		});
		connect(ref_, &QComboBox::activated, this, [this](int i) {
			s_.ref = ref_->itemData(i).toString().toStdString();
			Apply();
		});
		connect(strength_, &QComboBox::activated, this, [this](int i) {
			s_.strength = (myobs::aec::Strength)strength_->itemData(i).toInt();
			Apply();
		});
		delay_->onChanged = [this](double ms) {
			s_.refDelayMs = ms;
			Apply();
		};
		if (!myobs::aec::Available())
			for (QWidget *w : std::initializer_list<QWidget *>{on_, ref_, strength_, delay_})
				w->setEnabled(false);
		auto *t = new QTimer(this);
		connect(t, &QTimer::timeout, this, [this]() { Tick(); });
		t->start(150);
		Tick();
	}

private:
	void FillRefs()
	{
		const QSignalBlocker b(ref_);
		ref_->clear();
		ref_->addItem(RefName(myobs::aec::kCallsRef, busCount_), QString::fromLatin1(myobs::aec::kCallsRef));
		ref_->addItem(RefName(myobs::aec::kHeadphonesRef, busCount_), QString::fromLatin1(myobs::aec::kHeadphonesRef));
		for (int bus = 0; bus < busCount_; bus++) {
			const std::string k = myobs::aec::BusRef(bus);
			ref_->addItem(RefName(k, busCount_), QString::fromStdString(k));
		}
		for (const myobs::AudioDeviceInfo &d : myobs::ListOutputDevices()) {
			const std::string k = myobs::aec::DeviceRef(d.id);
			ref_->addItem(TR("Sound", "Output to the hall: %1").arg(QString::fromStdString(d.name)), QString::fromStdString(k));
		}
		if (ref_->findData(QString::fromStdString(s_.ref)) < 0) /* a saved bus or device that is not there now */
			ref_->addItem(RefName(s_.ref, busCount_), QString::fromStdString(s_.ref));
	}
	void Sync()
	{
		const QSignalBlocker b1(on_), b2(ref_), b3(strength_);
		on_->setChecked(s_.on);
		ref_->setCurrentIndex(std::max(0, ref_->findData(QString::fromStdString(s_.ref))));
		strength_->setCurrentIndex(std::max(0, strength_->findData((int)s_.strength)));
		delay_->SetValue(s_.refDelayMs);
		Warn();
	}
	void Apply()
	{
		aec_->Set(s_);
		Warn();
		if (changed_)
			changed_();
	}
	/* the microphone itself goes to its reference: the canceller would chase its own voice */
	void Warn()
	{
		bool self = false;
		QString shared;
		if (bus_ >= 0) { /* a bus cannot cut out itself, nor a bus carrying the same voices (they would go too) */
			self = s_.ref == myobs::aec::BusRef(bus_);
			for (int b = 0; b < myobs::kMaxBuses && !self; b++)
				if (s_.ref == myobs::aec::BusRef(b))
					shared = QString::fromStdString(a_.SharedInput(b, bus_));
		} else {
			for (int b = 0; b < myobs::kMaxBuses; b++)
				if (s_.ref == myobs::aec::BusRef(b))
					self = (a_.Routes(src_) & (1u << b)) != 0;
			if (s_.ref.rfind("dev:", 0) == 0)
				self = a_.InputToSink(src_, s_.ref.substr(4));
		}
		if (s_.ref == myobs::aec::kCallsRef) /* the automatic reference is the guests alone: never this input */
			self = false;
		if (!shared.isEmpty() && s_.on) {
			warn_->setText(TR("Sound", "«%1» goes to both buses: its voice would be cut out of this one too. Take it out of the bus to the hall, or choose «Automatic: all call guests».").arg(shared));
			warn_->setVisible(true);
			return;
		}
		warn_->setText(self && s_.on ? TR("Sound", "This input itself goes to the chosen signal: choose the bus or device of the guest's sound without this input, otherwise the cancelling works worse.")
					    : QString());
		warn_->setVisible(self && s_.on);
	}
	void Tick()
	{
		if (++warnEvery_ % 7 == 0) /* the routing may change while the window is open: about once a second */
			Warn();
		if (!myobs::aec::Available()) {
			live_->setText(QString());
			return;
		}
		const myobs::aec::Stats st = aec_->GetStats();
		if (!st.running) {
			live_->setText(s_.on ? TR("Sound", "Waiting for the microphone's sound…") : TR("Sound", "Off: the microphone goes on unchanged."));
			return;
		}
		auto db = [](double v) { return v <= -119.0 ? QString::fromUtf8("−∞") : QString::number(v, 'f', 0); };
		QString state;
		if (st.refDb <= -50.0)
			state = QString("<span style='color:#8a9099'>%1</span>").arg(TR("Sound", "speakers silent"));
		else if (st.echo)
			state = QString("<b style='color:#ffb347'>%1</b>").arg(TR("Sound", "ECHO - cancelling"));
		else
			state = QString("<span style='color:#7fd67f'>%1</span>").arg(TR("Sound", "speakers playing, looking for the echo"));
		QString text = TR("Sound", "Reference %1 dBFS · microphone %2 → after %3 dBFS · echo quieter by %4 dB")
				       .arg(db(st.refDb), db(st.micDb), db(st.outDb), QString::number(st.reductionDb, 'f', 1));
		text += "<br>" + TR("Sound", "AEC3: ERLE %1 · delay %2 · %3")
					 .arg(st.erleDb >= 0.0 ? TR("Sound", "%1 dB").arg(QString::number(st.erleDb, 'f', 1)) : QString::fromUtf8("—"),
					      st.delayMs >= 0 ? TR("Sound", "%1 ms").arg(st.delayMs) : QString::fromUtf8("—"), state);
		live_->setText(text);
	}

	myobs::AudioBus &a_;
	obs_source_t *src_;
	int bus_ = -1;
	int warnEvery_ = 0;
	int busCount_;
	std::function<void()> changed_;
	std::shared_ptr<myobs::aec::Canceller> aec_;
	myobs::aec::Settings s_;
	QCheckBox *on_ = nullptr;
	QComboBox *ref_ = nullptr, *strength_ = nullptr;
	knobui::Knob *delay_ = nullptr;
	QLabel *live_ = nullptr, *warn_ = nullptr, *lib_ = nullptr;
};

} // namespace aecui
