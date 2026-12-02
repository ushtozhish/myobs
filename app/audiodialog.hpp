/* «Аудио настройки» of one input (the ⚙ on its mixer strip), vMix-like: gain (trim) before the fader,
 * balance, delay (lip-sync), the send level to each bus, and the effects (obs-filters: noise gate,
 * compressor, 3-band EQ, limiter; each with its own settings). Every change applies at once (ramped
 * in the router, no clicks) and is saved with the input (soundstate.hpp). Effects work on inputs whose
 * sound libobs queues (microphones, cameras, NDI, calls); a clip renders its sound itself. */
#pragma once

#include "i18n.hpp"

#include "audiowidgets.hpp"
#include "props.hpp"
#include "soundstate.hpp"
#include "switcher.hpp"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QVBoxLayout>

#include <functional>

namespace audiodlg {

class AudioSettingsDialog : public QDialog {
public:
	AudioSettingsDialog(myobs::Switcher *sw, obs_source_t *src, const QString &name, int busCount, std::function<void()> changed,
			    QWidget *parent)
		: QDialog(parent), sw_(sw), src_(src), changed_(std::move(changed))
	{
		setWindowTitle(TR("Sound", "Audio settings — %1").arg(name));
		setMinimumWidth(420);
		myobs::AudioBus &a = sw_->Audio();
		auto *v = new QVBoxLayout(this);
		auto *f = new QFormLayout();
		f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

		auto *gain = new QDoubleSpinBox(this);
		gain->setRange(-90.0, 24.0);
		gain->setDecimals(1);
		gain->setSingleStep(0.5);
		gain->setSuffix(TR("Sound", " dB"));
		gain->setSpecialValueText(QString::fromUtf8("−∞"));
		gain->setValue(sound::DbFromLin(a.Trim(src_)));
		gain->setToolTip(TR("Sound", "Gain (trim) before the fader: brings a quiet or loud source to a normal level; −∞…+24 dB."));
		connect(gain, &QDoubleSpinBox::valueChanged, this, [this](double db) {
			sw_->Audio().SetTrim(src_, sound::LinFromDb(db));
			Changed();
		});
		f->addRow(TR("Sound", "Gain (trim)"), gain);

		auto *bal = new QSlider(Qt::Horizontal, this);
		bal->setRange(-100, 100);
		bal->setValue((int)std::lround(a.Balance(src_) * 100.0f));
		bal->setToolTip(TR("Sound", "Balance: left −100, centre 0 (double click), right 100."));
		auto *balText = new QLabel(this);
		auto showBal = [balText](int p) {
			balText->setText(p == 0 ? TR("Sound", "centre") : p < 0 ? TR("Sound", "L %1").arg(-p) : TR("Sound", "R %1").arg(p));
		};
		showBal(bal->value());
		connect(bal, &QSlider::valueChanged, this, [this, showBal](int p) {
			showBal(p);
			sw_->Audio().SetBalance(src_, p / 100.0f);
			Changed();
		});
		auto *balRow = new QHBoxLayout();
		balRow->addWidget(bal, 1);
		balRow->addWidget(balText);
		auto *center = new QPushButton(TR("Sound", "Centre"), this);
		center->setToolTip(TR("Sound", "Balance to the centre"));
		connect(center, &QPushButton::clicked, bal, [bal]() { bal->setValue(0); });
		balRow->addWidget(center);
		f->addRow(TR("Sound", "Balance"), balRow);

		auto *delay = new QSpinBox(this);
		delay->setRange(0, 2000);
		delay->setSuffix(TR("Sound", " ms"));
		delay->setValue((int)(obs_source_get_sync_offset(src_) / 1000000));
		delay->setToolTip(TR("Sound", "Delay of the sound, for lip-sync with a picture that comes late (camera, NDI)."));
		connect(delay, &QSpinBox::valueChanged, this, [this](int ms) {
			obs_source_set_sync_offset(src_, (int64_t)ms * 1000000);
			Changed();
		});
		f->addRow(TR("Sound", "Delay"), delay);
		v->addLayout(f);

		auto *sends = new QGroupBox(TR("Sound", "Send level to the buses (0 dB — as the fader)"), this);
		auto *g = new QGridLayout(sends);
		for (int b = 0; b < busCount; b++) {
			auto *l = new QLabel(audioui::BusLetter(b), sends);
			auto *s = new QDoubleSpinBox(sends);
			s->setRange(-90.0, 10.0);
			s->setDecimals(1);
			s->setSuffix(TR("Sound", " dB"));
			s->setSpecialValueText(QString::fromUtf8("−∞"));
			s->setValue(sound::DbFromLin(a.SendLevel(src_, b)));
			s->setToolTip(TR("Sound", "How much of this input goes to bus %1 (the bus button must be on)").arg(audioui::BusLetter(b)));
			connect(s, &QDoubleSpinBox::valueChanged, this, [this, b](double db) {
				sw_->Audio().SetSendLevel(src_, b, sound::LinFromDb(db));
				Changed();
			});
			g->addWidget(l, b / 4, (b % 4) * 2);
			g->addWidget(s, b / 4, (b % 4) * 2 + 1);
		}
		v->addWidget(sends);

		auto *fx = new QGroupBox(TR("Sound", "Effects"), this);
		auto *fg = new QGridLayout(fx);
		int row = 0;
		for (const sound::Effect &e : sound::Effects()) {
			auto *on = new QCheckBox(i18n::TrCore(QString::fromUtf8(e.name), "Sound"), fx);
			on->setChecked(sound::EffectOn(src_, e));
			on->setToolTip(TR("Sound", "Turn the effect on or off"));
			connect(on, &QCheckBox::toggled, this, [this, &e](bool v) {
				sound::SetEffect(src_, e, v);
				Changed();
			});
			auto *set = new QPushButton(TR("Sound", "Settings…"), fx);
			set->setToolTip(TR("Sound", "Settings of this effect"));
			connect(set, &QPushButton::clicked, this, [this, &e, on]() {
				if (!sound::EffectOn(src_, e))
					on->setChecked(true); /* created and on */
				OBSSourceAutoRelease filter = sound::EffectFilter(src_, e);
				if (!filter)
					return;
				PropertiesDialog d(filter, i18n::TrCore(QString::fromUtf8(e.name), "Sound"), this);
				d.exec();
				Changed();
			});
			fg->addWidget(on, row, 0);
			fg->addWidget(set, row, 1);
			row++;
		}
		auto *note = new QLabel(TR("Sound", "Effects work on microphones, cameras, NDI and calls (a clip renders its sound itself)."), fx);
		note->setWordWrap(true);
		note->setObjectName("settingsNote");
		fg->addWidget(note, row, 0, 1, 2);
		v->addWidget(fx);

		auto *box = new QDialogButtonBox(QDialogButtonBox::Close, this);
		connect(box, &QDialogButtonBox::rejected, this, &QDialog::accept);
		v->addWidget(box);
	}

private:
	void Changed()
	{
		if (changed_)
			changed_();
	}
	myobs::Switcher *sw_;
	obs_source_t *src_;
	std::function<void()> changed_;
};

} // namespace audiodlg
