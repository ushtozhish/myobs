/* MyOBS mixer panel (like vMix), docked on the right of the main window.
 *
 * Opened / closed by «Микшер»; 📌 pins it (docked, takes its room); unpinned it is a window of its own (title
 * bar, moved and resized, onto any monitor, over the main window or not: «On top»), its place remembered. Top: Мастер (bus M), buses A, B (up to 6): stereo meter after the
 * bus fader, big fader, MUTE and the destination (стрим и запись / audio devices / a call / all calls).
 * Below: a channel strip for every input with sound - name, stereo meter, big fader in dB (the same
 * value as the tile fader: both are the source's volume), «Звук» (on = the sound goes: the source's mute
 * inverted), PFL (pre-fade listen on the monitoring device, Настройки → Звук), bus buttons M/A/B..,
 * «Автомикс» (the sound follows the picture). Many channels go into narrow strips in rows.
 * Filters: Все / Звук в шины / Камеры / Мики / Звонки / Медиа.
 *
 * State is kept under «mixer/…» in the settings (bus levels, mutes, destinations, panel open/pinned,
 * filter, bus count); the per-input fader / mute / routes are saved with the inputs. */
#pragma once

#include "i18n.hpp"

#include "audiodialog.hpp"
#include "audiowidgets.hpp"
#include "commands.hpp"
#include "soundstate.hpp"
#include "devices.hpp"
#include "inputs.hpp"
#include "glyphs.hpp"
#include "switcher.hpp"

#include <QApplication>
#include <QButtonGroup>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

#include <cstring>
#include <functional>
#include <vector>

namespace mixerui {

inline const char *kMixerStyle = R"(
QFrame#mixerPanel { background: #121417; border-left: 1px solid #2c3036; }
QLabel#mixerTitle { color: #e4e6ea; font-size: 13px; font-weight: bold; letter-spacing: 1px; }
QLabel#mixerHint { color: #f28c1e; font-size: 11px; }
QPushButton#mixFilter { background: #1b1d21; color: #9aa0a8; border: 1px solid #2c3036; padding: 3px 8px; font-size: 11px; }
QPushButton#mixFilter:checked { background: #2a2e34; color: #e4e6ea; border-bottom: 2px solid #f28c1e; }
QPushButton#mixTool { background: #1b1d21; border: 1px solid #2c3036; padding: 2px 6px; min-width: 22px; }
QPushButton#mixTool:checked { background: #4a2c0c; border-color: #f28c1e; }
QFrame#busArea { background: #16181c; border-bottom: 1px solid #2c3036; }
QFrame#busStrip { background: #1d2024; border: 1px solid #2c3036; border-top: 3px solid #5b616b; }
QFrame#busStrip[bus="0"] { border-top-color: #e0312b; }
QFrame#busStrip[bus="1"] { border-top-color: #3a8ee6; }
QFrame#busStrip[bus="2"] { border-top-color: #3fb950; }
QFrame#busStrip[bus="3"] { border-top-color: #b56ce0; }
QFrame#busStrip[bus="4"] { border-top-color: #e0c13a; }
QFrame#busStrip[bus="5"] { border-top-color: #36c2c2; }
QLabel#busName { color: #e4e6ea; font-weight: bold; font-size: 12px; }
QFrame#chStrip { background: #1b1e22; border: 1px solid #2a2e34; border-top: 3px solid #2a2e34; }
QFrame#chStrip[state="program"] { border-top-color: #e0312b; background: #221a1a; }
QFrame#chStrip[state="preview"] { border-top-color: #f28c1e; }
QLabel#chName { color: #e4e6ea; font-size: 11px; font-weight: bold; }
QLabel#chType { color: #7d838c; font-size: 10px; }
QPushButton#mute, QPushButton#chAudio, QPushButton#pfl, QPushButton#bus, QPushButton#chAfv, QPushButton#busSolo, QPushButton#busM {
  padding: 0; font-size: 10px; font-weight: bold; color: #8a8f97; background: #16181b; border: 1px solid #3a3f47; min-height: 20px; }
QPushButton#mute:checked { background: #e0312b; border-color: #ff5a4f; color: #fff; }
QPushButton#chAudio { color: #ff6b5a; border-color: #7a2a26; }
QPushButton#chAudio:checked { background: #1f6f35; border-color: #3fb950; color: #fff; }
QPushButton#chCog { padding: 0; font-size: 10px; color: #8a8f97; background: #16181b; border: 1px solid #3a3f47; min-height: 0; }
QPushButton#busSolo:checked { background: #f28c1e; border-color: #ffb35c; color: #1b1d21; }
QPushButton#busM:checked { background: #c0392b; border-color: #e0312b; color: #fff; }
QLabel#hpLamp { background: #1d2024; color: #c9ccd1; border: 1px solid #3a3f47; padding: 1px 6px; font-size: 11px; }
QLabel#hpLamp[solo="true"] { background: #4a2c0c; color: #ffb35c; border-color: #f28c1e; font-weight: bold; }
QLabel#hpLamp[warn="true"] { background: #5a1714; color: #fff; border-color: #e0312b; font-weight: bold; }
QPushButton#pfl:checked { background: #f28c1e; border-color: #ffb35c; color: #1b1d21; }
QPushButton#bus:checked { background: #3a8ee6; border-color: #6fb0f5; color: #fff; }
QPushButton#bus[bus="0"]:checked { background: #c0392b; border-color: #e0312b; }
QPushButton#chAfv:checked { background: #4a2c0c; border-color: #f28c1e; color: #fff; }
QPushButton#dest { background: #16181b; border: 1px solid #3a3f47; padding: 0; text-align: left; }
QLabel#destText { color: #c9ccd1; font-size: 10px; }
QScrollArea#chScroll, QWidget#chHost { background: #121417; }
QFrame#chStrip[narrow="true"] QLabel#chName { font-size: 10px; }
QFrame#chStrip[narrow="true"] QPushButton { font-size: 9px; }
)";

/* A push button whose text wraps onto more lines instead of being cut (the button grows). */
class WrapButton : public QPushButton {
public:
	explicit WrapButton(QWidget *parent) : QPushButton(parent)
	{
		label_ = new QLabel(this);
		label_->setObjectName("destText");
		label_->setWordWrap(true);
		label_->setAttribute(Qt::WA_TransparentForMouseEvents);
		auto *l = new QHBoxLayout(this);
		l->setContentsMargins(5, 3, 5, 3);
		l->addWidget(label_);
		setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
	}
	void SetText(const QString &t)
	{
		label_->setText(t);
		updateGeometry();
	}
	QSize sizeHint() const override
	{
		const int w = std::max(40, width() - 10);
		return QSize(QPushButton::sizeHint().width(), label_->heightForWidth(w) + 8);
	}
	QSize minimumSizeHint() const override { return QSize(40, sizeHint().height()); }
	bool hasHeightForWidth() const override { return true; }
	int heightForWidth(int w) const override { return label_->heightForWidth(std::max(30, w - 10)) + 8; }

private:
	QLabel *label_ = nullptr;
};

inline QPushButton *SmallToggle(const QString &text, const char *object, const QString &tip, QWidget *parent)
{
	auto *b = new QPushButton(text, parent);
	b->setObjectName(object);
	b->setCheckable(true);
	b->setToolTip(tip);
	b->setFocusPolicy(Qt::NoFocus);
	b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	b->setMinimumWidth(b->fontMetrics().horizontalAdvance(text) + 6);
	return b;
}

inline void Repolish(QWidget *w)
{
	w->style()->unpolish(w);
	w->style()->polish(w);
	w->update();
}

/* ---- one input ---- */

/* «FX»: the input's or bus's processing (gate, EQ, compressor, limiter) has an effect on */
inline QLabel *FxBadge(QWidget *parent)
{
	auto *l = new QLabel("FX", parent);
	l->setObjectName("fxBadge");
	l->setAlignment(Qt::AlignCenter);
	l->setStyleSheet("QLabel#fxBadge { color: #0e0f14; background: #e0a030; font-weight: bold; padding: 0 2px; }");
	l->setToolTip(TR("Mixer", "Processing on (gate, EQ, compressor or limiter): ⚙ to change it"));
	l->setVisible(false);
	return l;
}

class ChannelStrip : public QFrame {
public:
	static constexpr int kWide = 86, kNarrow = 62;

	ChannelStrip(InputsPanel *ip, myobs::Switcher *sw, const InputsPanel::SoundChannel &ch, bool narrow, int busCount,
		     QWidget *parent)
		: QFrame(parent),
		  ip_(ip),
		  sw_(sw),
		  index_(ch.index),
		  source_(ch.source),
		  audio_(ch.audio),
		  type_(ch.type),
		  name_(ch.name),
		  busCount_(busCount)
	{
		setObjectName("chStrip");
		setProperty("narrow", narrow);
		setFixedWidth(narrow ? kNarrow : kWide);
		setToolTip(QString("%1 · %2 — %3").arg(ch.index + 1).arg(InputsPanel::TypeName(ch.type), ch.name));
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(3, 3, 3, 4);
		v->setSpacing(3);
		/* narrow: the number only (the type is in the tooltip) */
		auto *type = new QLabel(narrow ? QString::number(ch.index + 1)
					       : QString("%1 · %2").arg(ch.index + 1).arg(InputsPanel::TypeName(ch.type)),
					this);
		type->setObjectName("chType");
		type->ensurePolished();
		/* room left of ⚙ (about 24 px with the spacing): elided there, whole in the tooltip */
		type->setText(type->fontMetrics().elidedText(type->text(), Qt::ElideRight, width() - 8 - 26));
		auto *name = new QLabel(this);
		name->setObjectName("chName");
		name->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
		name->setToolTip(ch.name);
		name->ensurePolished();
		name->setText(TwoLines(ch.name, name->fontMetrics(), width() - 8));
		name->setFixedHeight(name->fontMetrics().lineSpacing() * 2 + 2);
		type->setAlignment(Qt::AlignHCenter);
		head_ = new QHBoxLayout(); /* the number / type, and ⚙ (audio settings) on its right */
		head_->setSpacing(2);
		head_->addWidget(type, 1);
		v->addLayout(head_);
		v->addWidget(name);

		auto *mid = new QHBoxLayout();
		mid->setSpacing(3);
		meter_ = new audioui::StereoMeter(this, narrow ? 9 : 11);
		fader_ = new audioui::FaderWidget(Qt::Vertical,
						 narrow ? audioui::FaderWidget::Size::Compact : audioui::FaderWidget::Size::Big, this);
		fader_->onChanged = [this](double db) { obs_source_set_volume(source_, (float)audioui::LinFromDb(db)); };
		fader_->onReleased = [this]() { ip_->ScheduleSave(); };
		mid->addWidget(meter_);
		mid->addWidget(fader_, 1);
		v->addLayout(mid, 1);

		mute_ = SmallToggle(TR("Mixer", "Audio"), "chAudio",
				    TR("Mixer", "Audio: lit green — the input's sound goes to its buses; off — the input is silent (same as «Audio» on the tile)."), this);
		pfl_ = SmallToggle("S", "pfl",
				   TR("Mixer", "Solo: listen to the channel in the headphones (does not change the broadcast). Click — only this channel; Ctrl+click or right click — add it to the channels already soloed. AFL (after the fader) or PFL (before it): Settings → Sound."), this);
		pfl_->setContextMenuPolicy(Qt::CustomContextMenu);
		auto *mp = new QHBoxLayout();
		mp->setSpacing(2);
		if (narrow)
			for (QPushButton *b : {mute_, pfl_})
				b->setMinimumWidth(10);
		mp->addWidget(mute_);
		mp->addWidget(pfl_);
		v->addLayout(mp);
		connect(mute_, &QPushButton::toggled, this, [this](bool on) {
			obs_source_set_muted(source_, !on);
			ip_->ScheduleSave();
		});
		/* click: this one alone (again: off); Ctrl+click / right click: add to or take from the solo set */
		connect(pfl_, &QPushButton::clicked, this, [this]() {
			const bool add = QApplication::keyboardModifiers() & Qt::ControlModifier;
			SoloClick(add);
		});
		connect(pfl_, &QWidget::customContextMenuRequested, this, [this]() { SoloClick(true); });

		auto *buses = new QGridLayout();
		buses->setSpacing(2);
		for (int b = 0; b < busCount_; b++) {
			auto *btn = SmallToggle(audioui::BusLetter(b), "bus",
						b == 0 ? TR("Mixer", "Send the input's sound to bus M «Master» (stream and program recording)")
						       : TR("Mixer", "Send the input's sound to bus %1").arg(audioui::BusLetter(b)),
						this);
			btn->setProperty("bus", b);
			btn->setMinimumWidth(12);
			connect(btn, &QPushButton::toggled, this, [this, b](bool on) { ip_->SetInputRoute(index_, b, on); });
			buses->addWidget(btn, b / 3, b % 3);
			busBtns_.push_back(btn);
		}
		v->addLayout(buses);
		afv_ = SmallToggle(TR("Mixer", "Automix"), "chAfv",
				   TR("Mixer", "Automix (auto mixing): on — the input's sound follows its picture: it comes in smoothly when the input goes on air and goes away when it leaves. Off — the sound does not depend on the picture."), this);
		connect(afv_, &QPushButton::toggled, this, [this](bool on) { ip_->SetInputAutomix(index_, on); });
		v->addWidget(afv_);
		auto *cog = new QPushButton(this);
		cog->setObjectName("chCog");
		glyphs::Set(cog, glyphs::G::Gear, 11, QColor("#a3a8b0"));
		cog->setFocusPolicy(Qt::NoFocus);
		cog->setToolTip(TR("Mixer", "Audio settings: gain (trim), balance, delay, send levels to the buses, processing (gate, parametric EQ, compressor, limiter)"));
		cog->setFixedSize(narrow ? 16 : 20, 16);
		connect(cog, &QPushButton::clicked, this, [this]() {
			audiodlg::AudioSettingsDialog d(sw_, source_, name_, busCount_, [this]() { ip_->ScheduleSave(); }, this);
			d.exec();
		});
		fx_ = FxBadge(this);
		head_->addWidget(fx_);
		head_->addWidget(cog);
		Refresh(-1, -1);
	}

	void SoloClick(bool add)
	{
		const myobs::CommandArgs args = {index_ + 1, add ? (sw_->Audio().Solo(source_) ? "off" : "add") : "toggle"};
		myobs::Commands().Run("solo", args);
		Sync(pfl_, sw_->Audio().Solo(source_));
		if (onPfl)
			onPfl();
	}

	/* a name on two lines at most: whole words, a word too long is elided; the rest elided on line 2 */
	static QString TwoLines(const QString &name, const QFontMetrics &fm, int w)
	{
		const QStringList words = name.split(' ', Qt::SkipEmptyParts);
		if (words.isEmpty())
			return QString();
		QString line1 = words[0];
		int k = 1;
		if (fm.horizontalAdvance(line1) > w)
			line1 = fm.elidedText(line1, Qt::ElideRight, w);
		else
			while (k < words.size() && fm.horizontalAdvance(line1 + ' ' + words[k]) <= w)
				line1 += ' ' + words[k++];
		if (k >= words.size())
			return line1;
		return line1 + "\n" + fm.elidedText(QStringList(words.mid(k)).join(' '), Qt::ElideRight, w);
	}

	int Index() const { return index_; }
	const QString &Type() const { return type_; }
	obs_source_t *Source() const { return source_; }
	std::function<void()> onPfl;

	/* sound is going out now: not muted, routed, AFV / automation open */
	bool Active() const
	{
		return !obs_source_muted(source_) && obs_source_get_volume(source_) > 0.001f &&
		       sw_->Audio().Routes(source_) != 0 && sw_->Audio().MixGain(source_) > 0.001f;
	}

	void Refresh(int program, int preview)
	{
		const bool muted = obs_source_muted(source_);
		if (audio_)
			meter_->SetLevels2(audio_->PreDb(0), audio_->PreDb(1), audio_->Db(0), audio_->Db(1));
		meter_->SetDim(muted);
		fader_->SetDb(audioui::DbFromLin(obs_source_get_volume(source_)));
		Sync(mute_, !muted);
		Sync(pfl_, sw_->Audio().Pfl(source_));
		const uint32_t routes = sw_->Audio().Routes(source_);
		for (int b = 0; b < (int)busBtns_.size(); b++)
			Sync(busBtns_[b], (routes >> b) & 1u);
		Sync(afv_, sw_->Audio().Automix(source_));
		{
			auto chain = myobs::fx::FindInputChain(source_);
			const bool on = chain && chain->Active();
			if (fx_->isVisible() != on)
				fx_->setVisible(on);
		}
		const char *state = index_ == program ? "program" : index_ == preview ? "preview" : "idle";
		if (state_ != state) {
			state_ = state;
			setProperty("state", state);
			Repolish(this);
		}
	}

private:
	static void Sync(QPushButton *b, bool on)
	{
		if (b->isChecked() != on) {
			const QSignalBlocker block(b);
			b->setChecked(on);
		}
	}

	InputsPanel *ip_;
	myobs::Switcher *sw_;
	int index_;
	obs_source_t *source_;
	InputAudio *audio_;
	QString type_;
	QString name_;
	QHBoxLayout *head_ = nullptr;
	int busCount_;
	audioui::StereoMeter *meter_ = nullptr;
	audioui::FaderWidget *fader_ = nullptr;
	QPushButton *mute_ = nullptr, *pfl_ = nullptr, *afv_ = nullptr;
	QLabel *fx_ = nullptr;
	std::vector<QPushButton *> busBtns_;
	const char *state_ = "";
};

/* ---- bus state, kept under mixer/… ---- */

struct BusSettings {
	static QJsonArray Levels() { return QJsonDocument::fromJson(QSettings().value("mixer/busLevels").toByteArray()).array(); }
	static double LevelDb(int b)
	{
		const QJsonArray a = Levels();
		return b < a.size() ? a[b].toDouble(0.0) : 0.0;
	}
	static void SetLevelDb(int b, double db)
	{
		QJsonArray a = Levels();
		while (a.size() < myobs::kMaxBuses)
			a.append(0.0);
		a[b] = db;
		QSettings().setValue("mixer/busLevels", QJsonDocument(a).toJson(QJsonDocument::Compact));
	}
	static bool Bit(const char *key, int b, bool def)
	{
		return ((uint32_t)QSettings().value(key, def ? 0xff : 0).toInt() >> b) & 1u;
	}
	static void SetBit(const char *key, int b, bool on, bool def)
	{
		uint32_t m = (uint32_t)QSettings().value(key, def ? 0xff : 0).toInt();
		m = on ? (m | (1u << b)) : (m & ~(1u << b));
		QSettings().setValue(key, (int)m);
	}
	static QJsonObject Calls() { return QJsonDocument::fromJson(QSettings().value("mixer/busCalls").toByteArray()).object(); }
	static void SetCall(int b, const QString &id, bool on)
	{
		QJsonObject o = Calls();
		uint32_t m = (uint32_t)o[id].toInt(0);
		m = on ? (m | (1u << b)) : (m & ~(1u << b));
		o[id] = (int)m;
		QSettings().setValue("mixer/busCalls", QJsonDocument(o).toJson(QJsonDocument::Compact));
	}
};

/* ---- one bus ---- */

class BusStrip : public QFrame {
public:
	BusStrip(InputsPanel *ip, myobs::Switcher *sw, int bus, std::function<QString(const QString &)> callName,
		 QWidget *parent)
		: QFrame(parent),
		  ip_(ip),
		  sw_(sw),
		  bus_(bus),
		  callName_(std::move(callName))
	{
		setObjectName("busStrip");
		setProperty("bus", bus);
		setFixedWidth(92);
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		v->setSpacing(4);
		auto *name = new QLabel(bus == 0 ? TR("Mixer", "MASTER") : TR("Mixer", "BUS ") + audioui::BusLetter(bus), this);
		name->setObjectName("busName");
		name->setAlignment(Qt::AlignHCenter);
		name->setToolTip(bus == 0 ? TR("Mixer", "Bus M «Master stream»: what goes to the stream and the program recording")
					  : TR("Mixer", "Bus ") + audioui::BusLetter(bus));
		v->addWidget(name);
		/* the bus processing: FX badge, gain reduction, ⚙ «Обработка» */
		auto *fxRow = new QHBoxLayout();
		fxRow->setSpacing(2);
		fx_ = FxBadge(this);
		gr_ = new audiodlg::GrMeter(this, true);
		gr_->setToolTip(TR("Mixer", "Gain reduction of the bus processing (compressor, limiter, gate)"));
		auto *cog = new QPushButton(QString::fromUtf8("⚙"), this);
		cog->setObjectName("chCog");
		cog->setFocusPolicy(Qt::NoFocus);
		cog->setToolTip(TR("Mixer", "Processing of the bus: gain, gate, parametric EQ, compressor, limiter (before the bus fader)"));
		cog->setFixedSize(20, 16);
		connect(cog, &QPushButton::clicked, this, [this]() {
			audiodlg::BusFxDialog d(sw_->Audio(), bus_, this);
			d.exec();
		});
		fxRow->addWidget(fx_);
		fxRow->addWidget(gr_, 1);
		fxRow->addWidget(cog);
		v->addLayout(fxRow);
		auto *mid = new QHBoxLayout();
		mid->setSpacing(4);
		meter_ = new audioui::StereoMeter(this, 18);
		fader_ = new audioui::FaderWidget(Qt::Vertical, audioui::FaderWidget::Size::Big, this);
		fader_->setFixedWidth(58);
		fader_->SetDb(BusSettings::LevelDb(bus));
		fader_->onChanged = [this](double db) { sw_->Audio().SetBusLevel(bus_, (float)audioui::LinFromDb(db)); };
		fader_->onReleased = [this]() { BusSettings::SetLevelDb(bus_, fader_->Db()); };
		mid->addStretch(1);
		mid->addWidget(meter_);
		mid->addWidget(fader_);
		mid->addStretch(1);
		v->addLayout(mid, 1);
		mute_ = SmallToggle(TR("Mixer", "Audio"), "chAudio",
				    TR("Mixer", "Audio of the whole bus: lit green — the bus sounds; off — silent everywhere it goes (stream, devices, calls)."), this);
		connect(mute_, &QPushButton::toggled, this, [this](bool on) {
			sw_->Audio().SetBusMute(bus_, !on);
			BusSettings::SetBit("mixer/busMutes", bus_, !on, false);
		});
		solo_ = SmallToggle("S", "busSolo", TR("Mixer", "Solo: listen to this bus alone in the headphones (after its fader); the broadcast does not change."), this);
		connect(solo_, &QPushButton::toggled, this, [this](bool on) { sw_->Audio().SetBusSolo(bus_, on); });
		/* «Звук» on a row of its own, S and M below it: every button wide enough to hit at once */
		v->addWidget(mute_);
		auto *row = new QHBoxLayout();
		row->setSpacing(2);
		row->addWidget(solo_, 1);
		if (bus > 0) {
			master_ = SmallToggle("M", "busM", TR("Mixer", "«M»: mix this bus into Master too (so the stream and the headphones hear it)."), this);
			connect(master_, &QPushButton::toggled, this, [this](bool on) {
				sw_->Audio().SetBusToMaster(bus_, on);
				BusSettings::SetBit("mixer/busToMaster", bus_, on, false);
			});
			row->addWidget(master_, 1);
		}
		v->addLayout(row);
		dest_ = new WrapButton(this);
		dest_->setObjectName("dest");
		dest_->setToolTip(TR("Mixer", "Where the bus goes: stream and recording, sound devices, calls"));
		connect(dest_, &QPushButton::clicked, this, [this]() { DestMenu(); });
		v->addWidget(dest_);
		UpdateDest();
	}

	void Refresh()
	{
		float l = 0.0f, r = 0.0f;
		sw_->Audio().TakeBusPeak(bus_, l, r);
		meter_->SetLevels((float)audioui::DbFromLin(l), (float)audioui::DbFromLin(r));
		const bool muted = sw_->Audio().BusMute(bus_);
		meter_->SetDim(muted);
		auto sync = [](QPushButton *b, bool on) {
			if (b && b->isChecked() != on) {
				const QSignalBlocker block(b);
				b->setChecked(on);
			}
		};
		sync(mute_, !muted);
		sync(solo_, sw_->Audio().BusSolo(bus_));
		sync(master_, sw_->Audio().BusToMaster(bus_));
		fader_->SetDb(audioui::DbFromLin(sw_->Audio().BusLevel(bus_)));
		{
			auto chain = sw_->Audio().BusFx(bus_);
			const bool on = chain->Active();
			if (fx_->isVisible() != on)
				fx_->setVisible(on);
			float g = 0, c = 0, l = 0;
			chain->Reduction(g, c, l);
			gr_->SetDb(std::min({g, c, l}));
		}
		if (++tick_ % 25 == 0) /* calls come and go */
			UpdateDest();
	}

	void UpdateDest()
	{
		QStringList parts;
		myobs::AudioBus &a = sw_->Audio();
		if (a.BusToOutput(bus_) && bus_ < myobs::kOutputMixes)
			parts << TR("Mixer", "Stream and recording");
		for (const myobs::AudioDeviceInfo &d : Devices())
			if (ip_->BusDeviceSend(bus_, QString::fromStdString(d.id)))
				parts << QString::fromStdString(d.name);
		if (a.BusToAllCalls(bus_))
			parts << TR("Mixer", "All calls");
		else
			for (const QString &id : CallIds())
				if (a.BusToSink(bus_, id.toStdString()))
					parts << callName_(id);
		const QString text = parts.isEmpty() ? TR("Mixer", "— nowhere —") : parts.size() > 2 ? TR("Mixer", "%1 and %2 more").arg(parts[0]).arg(parts.size() - 1) : parts.join(", ");
		if (text != shown_) {
			shown_ = text;
			dest_->SetText(QString::fromUtf8("→ ") + text);
			dest_->setToolTip(TR("Mixer", "Where the bus goes:\n") + (parts.isEmpty() ? TR("Mixer", "nowhere") : parts.join("\n")));
		}
	}

private:
	static const std::vector<myobs::AudioDeviceInfo> &Devices()
	{
		static std::vector<myobs::AudioDeviceInfo> cache;
		static qint64 at = 0;
		const qint64 now = QDateTime::currentMSecsSinceEpoch();
		if (now - at > 5000) {
			cache = myobs::ListOutputDevices();
			at = now;
		}
		return cache;
	}
	QStringList CallIds() const
	{
		QStringList ids;
		for (const std::string &id : sw_->Audio().SinkIds())
			if (id.rfind(myobs::kCallSinkPrefix, 0) == 0)
				ids << QString::fromStdString(id);
		return ids;
	}

	void DestMenu()
	{
		QMenu menu(this);
		myobs::AudioBus &a = sw_->Audio();
		QAction *out = menu.addAction(TR("Mixer", "Stream and recording"));
		out->setCheckable(true);
		out->setChecked(a.BusToOutput(bus_));
		if (bus_ >= myobs::kOutputMixes) { /* libobs has 6 mixes: buses G and later go to devices and calls */
			out->setEnabled(false);
			out->setText(TR("Mixer", "Stream and recording (buses M…E only)"));
		}
		menu.addSection(TR("Mixer", "Sound devices"));
		std::vector<std::pair<QAction *, QString>> devs;
		for (const myobs::AudioDeviceInfo &d : myobs::ListOutputDevices()) {
			const QString id = QString::fromStdString(d.id);
			QAction *act = menu.addAction(QString::fromStdString(d.name));
			act->setCheckable(true);
			act->setChecked(ip_->BusDeviceSend(bus_, id));
			devs.push_back({act, id});
		}
		if (devs.empty())
			menu.addAction(TR("Mixer", "no output devices"))->setEnabled(false);
		menu.addSection(TR("Mixer", "Calls"));
		QAction *all = menu.addAction(TR("Mixer", "All calls"));
		all->setCheckable(true);
		all->setChecked(a.BusToAllCalls(bus_));
		std::vector<std::pair<QAction *, QString>> calls;
		for (const QString &id : CallIds()) {
			QAction *act = menu.addAction(callName_(id));
			act->setCheckable(true);
			act->setChecked(a.BusToSink(bus_, id.toStdString()));
			calls.push_back({act, id});
		}
		if (calls.empty())
			menu.addAction(TR("Mixer", "no active calls"))->setEnabled(false);
		QAction *chosen = menu.exec(dest_->mapToGlobal(QPoint(0, dest_->height())));
		if (!chosen)
			return;
		if (chosen == out) {
			a.SetBusToOutput(bus_, out->isChecked());
			BusSettings::SetBit("mixer/busOutput", bus_, out->isChecked(), true);
		} else if (chosen == all) {
			a.SetBusToAllCalls(bus_, all->isChecked());
			BusSettings::SetBit("mixer/busAllCalls", bus_, all->isChecked(), false);
		}
		for (auto &[act, id] : devs)
			if (act == chosen)
				ip_->SetBusDeviceSend(bus_, id, act->isChecked());
		for (auto &[act, id] : calls)
			if (act == chosen) {
				a.SetBusToSink(bus_, id.toStdString(), act->isChecked());
				BusSettings::SetCall(bus_, id, act->isChecked());
			}
		UpdateDest();
	}

	InputsPanel *ip_;
	myobs::Switcher *sw_;
	int bus_;
	std::function<QString(const QString &)> callName_;
	audioui::StereoMeter *meter_ = nullptr;
	audioui::FaderWidget *fader_ = nullptr;
	QPushButton *mute_ = nullptr, *solo_ = nullptr, *master_ = nullptr;
	WrapButton *dest_ = nullptr;
	QString shown_;
	int tick_ = 0;
	QLabel *fx_ = nullptr;
	audiodlg::GrMeter *gr_ = nullptr;
};

/* ---- the panel ---- */

class MixerPanel : public QFrame {
public:
	enum Filter { All, Active, Cameras, Mics, Calls, Media };

	MixerPanel(InputsPanel *ip, myobs::Switcher *sw, QWidget *parent) : QFrame(parent), ip_(ip), sw_(sw)
	{
		setObjectName("mixerPanel");
		setAttribute(Qt::WA_StyledBackground);
		setStyleSheet(kMixerStyle);
		setMinimumWidth(340);
		callName = [](const QString &id) { return TR("Mixer", "Call ") + id.mid((int)std::strlen(myobs::kCallSinkPrefix)); };
		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(6, 6, 6, 6);
		root->setSpacing(6);

		/* header */
		auto *head = new QHBoxLayout();
		head->setSpacing(6);
		auto *title = new QLabel(TR("Mixer", "MIXER"), this);
		title->setObjectName("mixerTitle");
		head->addWidget(title);
		head->addStretch(1);
		auto *gear = new QPushButton(this);
		gear->setObjectName("mixTool");
		glyphs::Set(gear, glyphs::G::Gear, 14, QColor("#d8dade"));
		gear->setToolTip(TR("Mixer", "Number of buses, routing and devices, monitoring device"));
		connect(gear, &QPushButton::clicked, this, [this, gear]() { GearMenu(gear); });
		head->addWidget(gear);
		pin_ = new QPushButton(this);
		pin_->setObjectName("mixTool");
		glyphs::Set(pin_, glyphs::G::Pin, 14, QColor("#d8dade"));
		pin_->setCheckable(true);
		pin_->setChecked(QSettings().value("mixer/pinned", true).toBool());
		pin_->setToolTip(TR("Mixer", "Pin: the panel stays on the right of the main window and takes its place.\nUnpinned: a window of its own - move it by its title bar, resize it, put it on any monitor; its place is remembered."));
		/* unpinned: over the main window or an ordinary window (the main window may cover it) */
		onTop_ = new QPushButton(TR("Mixer", "On top"), this);
		onTop_->setObjectName("mixTool");
		onTop_->setCheckable(true);
		onTop_->setFocusPolicy(Qt::NoFocus);
		onTop_->setChecked(QSettings().value("mixer/floatOnTop", true).toBool());
		onTop_->setToolTip(TR("Mixer", "On: the mixer window stays over the MyOBS window. Off: an ordinary window, the MyOBS window may cover it."));
		onTop_->setVisible(!pin_->isChecked());
		connect(onTop_, &QPushButton::toggled, this, [this](bool on) {
			QSettings().setValue("mixer/floatOnTop", on);
			if (onFloatOnTop)
				onFloatOnTop(on);
		});
		head->addWidget(onTop_);
		connect(pin_, &QPushButton::toggled, this, [this](bool on) {
			QSettings().setValue("mixer/pinned", on);
			onTop_->setVisible(!on);
			if (onPinned)
				onPinned(on);
		});
		head->addWidget(pin_);
		auto *close = new QPushButton(QString::fromUtf8("✕"), this);
		close->setObjectName("mixTool");
		close->setToolTip(TR("Mixer", "Close the mixer (the «Mixer» button opens it again)"));
		connect(close, &QPushButton::clicked, this, [this]() {
			if (onClose)
				onClose();
		});
		head->addWidget(close);
		root->addLayout(head);

		/* the headphones: what they hear, their volume, device and source */
		auto *hp = new QHBoxLayout();
		hp->setSpacing(6);
		auto *hpBtn = new QPushButton(this);
		hpBtn->setObjectName("mixTool");
		glyphs::Set(hpBtn, glyphs::G::Headphones, 14, QColor("#d8dade"));
		hpBtn->setToolTip(TR("Mixer", "Headphones: device, what they hear when nothing is soloed, solo mode"));
		connect(hpBtn, &QPushButton::clicked, this, [this, hpBtn]() { HeadphonesMenu(hpBtn); });
		hp->addWidget(hpBtn);
		pflLamp_ = new QLabel(this);
		pflLamp_->setObjectName("hpLamp");
		pflLamp_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
		pflLamp_->setMinimumWidth(80);
		hp->addWidget(pflLamp_, 1);
		hpFader_ = new audioui::FaderWidget(Qt::Horizontal, audioui::FaderWidget::Size::Compact, this);
		hpFader_->setFixedWidth(150);
		hpFader_->setToolTip(TR("Mixer", "Headphones volume (only the headphones; the broadcast does not change)"));
		hpFader_->SetDb(sound::HeadphonesDb());
		hpFader_->onChanged = [this](double db) { sw_->Audio().SetHeadphonesLevel(sound::LinFromDb(db)); };
		hpFader_->onReleased = [this]() { sound::SetHeadphonesDb(hpFader_->Db()); };
		hp->addWidget(hpFader_);
		root->addLayout(hp);


		/* buses */
		busArea_ = new QFrame(this);
		busArea_->setObjectName("busArea");
		{ /* up to 8 buses: they scroll sideways when the panel is narrow */
			auto *bl = new QVBoxLayout(busArea_);
			bl->setContentsMargins(0, 0, 0, 0);
			auto *busScroll = new QScrollArea(busArea_);
			busScroll_ = busScroll;
			busScroll->setFrameShape(QFrame::NoFrame);
			busScroll->setWidgetResizable(true);
			busScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
			busScroll->setStyleSheet("QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }");
			auto *busHost = new QWidget(busScroll);
			busHost_ = busHost; /* its height = the bus area's (resizeEvent): sideways it scrolls; up / down only in a low window */
			busRow_ = new QHBoxLayout(busHost);
			busRow_->setContentsMargins(4, 4, 4, 4);
			busRow_->setSpacing(6);
			busScroll->setWidget(busHost);
			bl->addWidget(busScroll);
		}
		busArea_->setFixedHeight(300); /* adapted to the panel height in resizeEvent */
		busHost_->setFixedHeight(300 - style()->pixelMetric(QStyle::PM_ScrollBarExtent) - 2);
		root->addWidget(busArea_);

		/* filters */
		auto *filters = new QGridLayout(); /* two rows of three: the names are never cut (any DPI, any language) */
		filters->setSpacing(3);
		const QString names[] = {TR("Mixer", "All"), TR("Mixer", "To buses"), TR("Mixer", "Cameras"), TR("Mixer", "Mics"), TR("Mixer", "Calls"), TR("Mixer", "Media")};
		const QString tips[] = {TR("Mixer", "All inputs with sound"), TR("Mixer", "Only those whose sound goes to the buses now"),
					     TR("Mixer", "Cameras, DeckLink, NDI"), TR("Mixer", "Microphones and line inputs"), TR("Mixer", "Calls (VDO.Ninja)"),
					     TR("Mixer", "Clips and other media")};
		auto *group = new QButtonGroup(this);
		filter_ = QSettings().value("mixer/filter", 0).toInt();
		for (int f = 0; f < 6; f++) {
			auto *b = new QPushButton(names[f], this);
			b->setObjectName("mixFilter");
			b->setCheckable(true);
			b->setChecked(f == filter_);
			b->setToolTip(tips[f]);
			b->setFocusPolicy(Qt::NoFocus);
			group->addButton(b, f);
			b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
			b->setMinimumWidth(b->fontMetrics().horizontalAdvance(names[f]) + 18);
			filters->addWidget(b, f / 3, f % 3);
		}
		connect(group, &QButtonGroup::idClicked, this, [this](int f) {
			filter_ = f;
			QSettings().setValue("mixer/filter", f);
			Layout(true);
		});
		root->addLayout(filters);

		/* channels */
		scroll_ = new QScrollArea(this);
		scroll_->setObjectName("chScroll");
		scroll_->setWidgetResizable(true);
		scroll_->setFrameShape(QFrame::NoFrame);
		scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff); /* strips wrap into rows instead */
		host_ = new QWidget(scroll_);
		host_->setObjectName("chHost");
		grid_ = new QGridLayout(host_);
		grid_->setContentsMargins(0, 0, 0, 0);
		grid_->setSpacing(4);
		grid_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
		scroll_->setWidget(host_);
		empty_ = new QLabel(TR("Mixer", "No inputs with sound. Add a microphone, a camera with sound, a clip or a call."), host_);
		empty_->setObjectName("chType");
		empty_->setWordWrap(true);
		root->addWidget(scroll_, 1);

		RestoreBuses();
		RebuildBuses();
		Rebuild();
	}

	std::function<void()> onClose;
	std::function<void(bool)> onPinned;
	std::function<void(bool)> onFloatOnTop; /* unpinned window: over the main window or not */
	/* calls agent: the display name of a call sink («call:…»); default: its id */
	std::function<QString(const QString &)> callName;

	bool Pinned() const { return pin_->isChecked(); }
	void SetPinned(bool on) { pin_->setChecked(on); }

	/* the headphones (Настройки → Звук, 🎧): device opened, everything given to the router */
	void ApplyPflDevice()
	{
		const QString id = sound::HeadphonesDevice();
		if (!id.isEmpty())
			ip_->EnsureDevice(id);
		sound::ApplyEngine(sw_);
		if (hpFader_)
			hpFader_->SetDb(sound::HeadphonesDb());
		pflName_.clear();
		for (const myobs::AudioDeviceInfo &d : myobs::ListOutputDevices())
			if (QString::fromStdString(d.id) == id)
				pflName_ = QString::fromStdString(d.name);
		if (pflName_.isEmpty() && !id.isEmpty())
			pflName_ = TR("Mixer", "device not connected");
	}

	/* inputs changed: strips again */
	void Rebuild()
	{
		for (ChannelStrip *s : strips_)
			delete s;
		strips_.clear();
		channels_ = ip_->SoundChannels();
		Layout(true);
	}

	void RebuildBuses()
	{
		for (BusStrip *b : buses_)
			delete b;
		buses_.clear();
		while (QLayoutItem *it = busRow_->takeAt(0))
			delete it;
		for (int b = 0; b < audioui::BusCount(); b++) {
			auto *s = new BusStrip(ip_, sw_, b, [this](const QString &id) { return callName(id); }, busArea_);
			busRow_->addWidget(s);
			buses_.push_back(s);
		}
		busRow_->addStretch(1);
	}

	/* window timer, 25 Hz */
	void Refresh()
	{
		if (!isVisible())
			return;
		const int program = sw_->Program(), preview = sw_->Preview();
		for (ChannelStrip *s : strips_)
			s->Refresh(program, preview);
		for (BusStrip *b : buses_)
			b->Refresh();
		if (filter_ == Active && ++activeTick_ % 12 == 0)
			Layout(false); /* who is active changes */
		UpdateHeadphones();
		if (!hpFader_->Dragging())
			hpFader_->SetDb(sound::DbFromLin(sw_->Audio().HeadphonesLevel()));
	}

	/* the least the panel needs: everything at its minimum, the buses' area at kBusAreaMin (they scroll then) */
	QSize minimumSizeHint() const override
	{
		QSize s = QFrame::minimumSizeHint();
		if (busArea_)
			s.setHeight(s.height() - busArea_->minimumHeight() + kBusAreaMin);
		return s;
	}

protected:
	void resizeEvent(QResizeEvent *e) override
	{
		QFrame::resizeEvent(e);
		/* buses take about a third of a tall panel, never less than a usable fader */
		/* (a strip needs ~300 px: title, meter, fader, «Звук», S / M, destination - less squeezed its buttons) */
		const int need = buses_.empty() ? 300 : std::max(300, buses_.front()->minimumSizeHint().height() + 12 + style()->pixelMetric(QStyle::PM_ScrollBarExtent));
		int busH = std::clamp(height() * 34 / 100, std::min(need, std::max(250, height() * 45 / 100)), std::max(340, need));
		/* a low window (a low screen at 150 %, the mixer as its own window): the rest of the panel keeps its
		 * minimum and the buses give way - they scroll up / down - so nothing goes below the window's edge */
		const int rest = QFrame::minimumSizeHint().height() - busArea_->minimumHeight();
		busH = std::max(kBusAreaMin, std::min(busH, height() - rest));
		const int ext = style()->pixelMetric(QStyle::PM_ScrollBarExtent);
		busArea_->setFixedHeight(busH);
		if (busHost_)
			busHost_->setFixedHeight(std::max(busH, need) - ext - 2);
		if (busScroll_)
			busScroll_->setVerticalScrollBarPolicy(need > busH ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
		if (isWindow()) { /* its own window: never smaller than that minimum (Qt keeps the size we set: the panel's minimum width) */
			const int least = minimumSizeHint().height();
			if (minimumHeight() != least)
				setMinimumHeight(least);
		}
		/* after the layout has given the channel area its new size */
		QTimer::singleShot(0, this, [this]() { Layout(false); });
	}

private:
	static int Category(const QString &type)
	{
		if (type == "camera" || type == "decklink" || type == "ndi" || type == "srt" || type == "url")
			return Cameras; /* network feeds are sources like cameras (filter «Камеры») */
		if (type == "mic")
			return Mics;
		if (type == "call")
			return Calls;
		return Media;
	}

	bool Visible(const InputsPanel::SoundChannel &ch) const
	{
		if (filter_ == All)
			return true;
		if (filter_ == Active)
			return !obs_source_muted(ch.source) && obs_source_get_volume(ch.source) > 0.001f &&
			       sw_->Audio().Routes(ch.source) != 0 && sw_->Audio().MixGain(ch.source) > 0.001f;
		return Category(ch.type) == filter_;
	}

	/* channels into the grid: one row of wide strips when they fit, otherwise narrow strips in rows */
	void Layout(bool force)
	{
		std::vector<int> shown;
		for (int k = 0; k < (int)channels_.size(); k++)
			if (Visible(channels_[k]))
				shown.push_back(k);
		/* room for the vertical scroll bar kept: rows never get wider than the panel */
		const int avail = std::max(100, std::min(scroll_->viewport()->width(),
							 scroll_->width() - style()->pixelMetric(QStyle::PM_ScrollBarExtent)) - 2);
		const int n = (int)shown.size();
		const bool narrow = n * (ChannelStrip::kWide + 4) > avail;
		const int w = (narrow ? ChannelStrip::kNarrow : ChannelStrip::kWide) + 4;
		const int perRow = std::max(1, avail / w);
		const int rows = std::max(1, (n + perRow - 1) / perRow);
		const int hAvail = std::max(200, scroll_->viewport()->height());
		/* rows share the height, each at least tall enough for a usable fader */
		/* a fader taller than ~0.5 m of travel helps nobody: a very tall panel leaves room below */
		const int stripH = std::min(620, rows == 1 ? hAvail : std::max(narrow ? 240 : 260, (hAvail - 4 * (rows - 1)) / rows));
		if (!force && shown == shownIdx_ && narrow == narrow_ && perRow == perRow_ && stripH == stripH_)
			return;
		const bool rebuild = force || narrow != narrow_ || shown != shownIdx_;
		shownIdx_ = shown;
		narrow_ = narrow;
		perRow_ = perRow;
		stripH_ = stripH;
		if (rebuild) {
			for (ChannelStrip *s : strips_)
				delete s;
			strips_.clear();
			const int busCount = audioui::BusCount();
			for (int k : shown) {
				auto *s = new ChannelStrip(ip_, sw_, channels_[k], narrow, busCount, host_);
				s->onPfl = [this]() { Refresh(); };
				strips_.push_back(s);
			}
		}
		while (grid_->count())
			delete grid_->takeAt(0);
		for (int i = 0; i < (int)strips_.size(); i++) {
			strips_[i]->setFixedHeight(stripH);
			grid_->addWidget(strips_[i], i / perRow, i % perRow);
			strips_[i]->show();
		}
		grid_->activate(); /* the host takes the height of all rows now (else rows overlap until the next layout pass) */
		empty_->setVisible(strips_.empty());
		if (strips_.empty()) {
			empty_->setText(channels_.empty() ? TR("Mixer", "No inputs with sound. Add a microphone, a camera with sound, a clip or a call.")
							  : TR("Mixer", "No inputs in this filter now."));
			grid_->addWidget(empty_, 0, 0);
		}
		const int program = sw_->Program(), preview = sw_->Preview();
		for (ChannelStrip *s : strips_)
			s->Refresh(program, preview);
	}

	void RestoreBuses()
	{
		myobs::AudioBus &a = sw_->Audio();
		const QJsonObject calls = BusSettings::Calls();
		for (int b = 0; b < myobs::kMaxBuses; b++) {
			a.SetBusLevel(b, (float)audioui::LinFromDb(BusSettings::LevelDb(b)));
			a.SetBusMute(b, BusSettings::Bit("mixer/busMutes", b, false));
			a.SetBusToOutput(b, BusSettings::Bit("mixer/busOutput", b, true));
			a.SetBusToAllCalls(b, BusSettings::Bit("mixer/busAllCalls", b, false));
		}
		/* sends to single calls: applied when the call's sink exists (calls agent), kept meanwhile */
		for (auto it = calls.begin(); it != calls.end(); ++it)
			for (int b = 0; b < myobs::kMaxBuses; b++)
				if (((uint32_t)it.value().toInt(0) >> b) & 1u)
					a.SetBusToSink(b, it.key().toStdString(), true);
		for (int b = 1; b < myobs::kMaxBuses; b++)
			a.SetBusToMaster(b, BusSettings::Bit("mixer/busToMaster", b, false));
		sound::RestoreBusFx(a);
		ApplyPflDevice();
	}

	/* «Наушники: Мастер» / «Соло: Камера 1, шина A» (lit) */
	void UpdateHeadphones()
	{
		myobs::AudioBus &a = sw_->Audio();
		const bool solo = a.AnySolo();
		QString text;
		if (solo) {
			QStringList names;
			for (const InputsPanel::SoundChannel &ch : channels_)
				if (a.Solo(ch.source))
					names << ch.name;
			for (int b = 0; b < myobs::kMaxBuses; b++)
				if (a.BusSolo(b))
					names << (b == 0 ? TR("Mixer", "Master") : TR("Mixer", "bus %1").arg(audioui::BusLetter(b)));
			text = TR("Mixer", "Solo (%1): %2").arg(a.GetSoloMode() == myobs::AudioBus::SoloMode::Afl ? "AFL" : "PFL", names.join(", "));
		} else {
			const int src = a.MonitorBus();
			text = TR("Mixer", "Headphones: %1")
				       .arg(src < 0 ? TR("Mixer", "nothing") : src == 0 ? TR("Mixer", "Master") : TR("Mixer", "bus %1").arg(audioui::BusLetter(src)));
		}
		/* solo without a headphones device: the label itself turns red (no line that appears and
		 * pushes the buses down - every button must stay where the operator's hand is) */
		const bool noDevice = solo && sound::HeadphonesDevice().isEmpty();
		QString tip = TR("Mixer", "What the headphones hear now. Device: %1").arg(pflName_.isEmpty() ? TR("Mixer", "none chosen") : pflName_);
		if (noDevice) {
			text = QString::fromUtf8("⚠ ") + text;
			tip += "\n" + TR("Mixer", "Solo is on, but no headphones device is chosen: 🎧 → Device, or File → Settings → Sound.");
		}
		if (text + tip != hpShown_) {
			hpShown_ = text + tip;
			pflLamp_->setText(pflLamp_->fontMetrics().elidedText(text, Qt::ElideRight, std::max(80, pflLamp_->width() - 12)));
			pflLamp_->setToolTip(text + "\n" + tip);
			if (pflLamp_->property("solo").toBool() != solo || pflLamp_->property("warn").toBool() != noDevice) {
				pflLamp_->setProperty("solo", solo);
				pflLamp_->setProperty("warn", noDevice);
				Repolish(pflLamp_);
			}
		}
	}

	void HeadphonesMenu(QWidget *anchor)
	{
		QMenu menu(this);
		QMenu *dev = menu.addMenu(TR("Mixer", "Device"));
		const QString cur = sound::HeadphonesDevice();
		std::vector<std::pair<QAction *, QString>> devs;
		QAction *none = dev->addAction(TR("Mixer", "None"));
		none->setCheckable(true);
		none->setChecked(cur.isEmpty());
		devs.push_back({none, QString()});
		for (const myobs::AudioDeviceInfo &d : myobs::ListOutputDevices()) {
			QAction *act = dev->addAction(QString::fromStdString(d.name));
			act->setCheckable(true);
			act->setChecked(QString::fromStdString(d.id) == cur);
			devs.push_back({act, QString::fromStdString(d.id)});
		}
		QMenu *srcMenu = menu.addMenu(TR("Mixer", "When nothing is soloed, hear"));
		std::vector<std::pair<QAction *, int>> srcs;
		for (int b = -1; b < audioui::BusCount(); b++) {
			QAction *act = srcMenu->addAction(b < 0 ? TR("Mixer", "Nothing") : b == 0 ? TR("Mixer", "Master") : TR("Mixer", "Bus %1").arg(audioui::BusLetter(b)));
			act->setCheckable(true);
			act->setChecked(sw_->Audio().MonitorBus() == b);
			srcs.push_back({act, b});
		}
		QMenu *mode = menu.addMenu(TR("Mixer", "Solo of a channel"));
		QAction *afl = mode->addAction(TR("Mixer", "AFL — after the fader (as the channel sounds)"));
		QAction *pfl = mode->addAction(TR("Mixer", "PFL — before the fader"));
		afl->setCheckable(true);
		pfl->setCheckable(true);
		afl->setChecked(sound::SoloAfl());
		pfl->setChecked(!sound::SoloAfl());
		QAction *off = menu.addAction(TR("Mixer", "Solo off everywhere"));
		off->setEnabled(sw_->Audio().AnySolo());
		QAction *chosen = menu.exec(anchor->mapToGlobal(QPoint(0, anchor->height())));
		if (!chosen)
			return;
		for (auto &[act, id] : devs)
			if (act == chosen)
				myobs::Commands().Run("headphones/device", {id.isEmpty() ? std::string("none") : id.toStdString()});
		for (auto &[act, b] : srcs)
			if (act == chosen)
				myobs::Commands().Run("headphones/source", {b < 0 ? std::string("none") : audioui::BusLetter(b).toStdString()});
		if (chosen == afl || chosen == pfl) {
			sound::SetSoloAfl(chosen == afl);
			sound::ApplyEngine(sw_);
		}
		if (chosen == off)
			myobs::Commands().Run("solo/off");
		ApplyPflDevice();
		hpShown_.clear();
	}

	void GearMenu(QWidget *anchor)
	{
		QMenu menu(this);
		QMenu *count = menu.addMenu(TR("Mixer", "Number of buses"));
		std::vector<std::pair<QAction *, int>> counts;
		for (int n = 3; n <= myobs::kMaxBuses; n++) {
			QStringList letters;
			for (int b = 0; b < n; b++)
				letters << audioui::BusLetter(b);
			QAction *a = count->addAction(QString("%1: %2").arg(n).arg(letters.join(", ")));
			a->setCheckable(true);
			a->setChecked(n == audioui::BusCount());
			counts.push_back({a, n});
		}
		QAction *routing = menu.addAction(TR("Mixer", "Routing and devices…"));
		QAction *settings = menu.addAction(TR("Mixer", "Headphones and solo…"));
		QAction *chosen = menu.exec(anchor->mapToGlobal(QPoint(0, anchor->height())));
		if (!chosen)
			return;
		if (chosen == routing)
			ip_->OpenRouting();
		else if (chosen == settings && onPflSettings)
			onPflSettings();
		for (auto &[a, n] : counts)
			if (a == chosen) {
				QSettings().setValue("mixer/busCount", n);
				RebuildBuses();
				Layout(true);
				ip_->BusesChanged(); /* the tiles show the bus buttons of every bus */
			}
	}

public:
	std::function<void()> onPflSettings; /* opens Настройки → Звук */

private:
	InputsPanel *ip_;
	myobs::Switcher *sw_;
	QLabel *pflLamp_ = nullptr, *empty_ = nullptr;
	audioui::FaderWidget *hpFader_ = nullptr;
	QString hpShown_;
	QPushButton *pin_ = nullptr;
	QPushButton *onTop_ = nullptr;
	QFrame *busArea_ = nullptr;
	QWidget *busHost_ = nullptr;
	QScrollArea *busScroll_ = nullptr;
	static constexpr int kBusAreaMin = 150; /* a low window: the buses' area at least this, its strips scroll */
	QHBoxLayout *busRow_ = nullptr;
	QScrollArea *scroll_ = nullptr;
	QWidget *host_ = nullptr;
	QGridLayout *grid_ = nullptr;
	std::vector<BusStrip *> buses_;
	std::vector<ChannelStrip *> strips_;
	std::vector<InputsPanel::SoundChannel> channels_;
	std::vector<int> shownIdx_;
	bool narrow_ = false;
	int perRow_ = 0, stripH_ = 0;
	int filter_ = All;
	int activeTick_ = 0;
	QString pflName_;
};

} // namespace mixerui
