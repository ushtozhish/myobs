/* MyOBS inputs panel.
 *
 * Tiles: live thumbnail, number, type, name; stereo meter and fader (the same fader as the mixer
 * panel, kept in sync through the source's volume) for inputs with sound; «🔊 Звук на плитках» hides them.
 * Click on the picture = straight on air (CUT; with «Защита эфира» only a double click), click on the
 * name = Preview, right button = menu (properties, rename, triggers, tab, remove).
 * Row under the picture: overlay buttons 1–4 (put this input into overlay channel N and show it;
 * again = hide), ● REC (record this input on its own, core/inputrecorder.hpp), ⚡ (lit when the
 * input has triggers; opens the trigger editor). Overlay bar (overlays_ui.hpp) next to CUT / FADE.
 * Tabs: «Все» plus own colour-coded tabs; an input belongs to one tab or none.
 * CUT / FADE with the fade length. New inputs come from the one «+ Источники ▴» menu of the bottom strip
 * (15 items, «Пустой» first); the old row «+ Клип / + Картинка / …» is gone (docs LAYOUT 2026-12-05).
 * Sound per input: fader, routing «кубики» M / A / B (buses Мастер-стрим, A, B), «Автомикс» (the
 * sound follows the picture on air) and «Звук» (on / off: the source's mute inverted). «Микшер»: the whole routing matrix - inputs and buses to buses and to every
 * audio device (devices appear by themselves), with a delay per device.
 * Inputs, their sound settings and the tabs are saved and restored between starts. */
#pragma once

#include <util/platform.h>
#include "slides.hpp"
#include <QSet>
#include <QHash>
#include <optional>
#include <thread>
#include "pdf_ui.hpp"
#include "i18n.hpp"

#include <obs.hpp>

#include "audiowidgets.hpp"
#include "devices.hpp"
#include "display.hpp"
#include "props.hpp"
#include "calls_ui.hpp"
#include "zoom_ui.hpp"
#include "blank.hpp"
#include "studio.hpp"
#include "studio_panel.hpp"
#include "switcher.hpp"
#include "osc.hpp"
#include "osc_ui.hpp"
#include "thumbs.hpp"
#include "recorder.hpp"
#include "streams.hpp"
#include "outputs_ui.hpp"
#include "appconfig.hpp"
#include "screens.hpp"
#include "soundstate.hpp"
#include "clips_ui.hpp"
#include "layers_ui.hpp"
#include "color_ui.hpp"
#include "key_ui.hpp"
#include "face_ui.hpp"

#include <QDateTime>
#include <QSignalBlocker>
#include <QThread>
#include <QDir>
#include <QDesktopServices>
#include <QStandardPaths>
#include <QUrl>
#include <QRandomGenerator>
#include <QClipboard>
#include <QPointer>
#include <QTimer>
#include <QFrame>
#include "triggers_ui.hpp"
#include "commands.hpp"
#include "inputrecorder.hpp"
#include "overlays_ui.hpp"
#include "transitions_ui.hpp"
#include "take_ui.hpp"
#include "multiview_ui.hpp"
#include "titles_ui.hpp"
#include "colorinput_ui.hpp"
#include "audiodialog.hpp"
#include "browser_ui.hpp"
#include "encoder_ui.hpp" /* MyOBS Encoder: «Encode to the working codec…», codec badge, source swap */

#include <QApplication>
#include <QGuiApplication>
#include <QScreen>
#include <QScrollBar>
#include "glyphs.hpp"

#include <QAction>
#include <QActionGroup>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QCursor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QProcess>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStyle>
#include <QTabBar>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <vector>

using audioui::InputAudio;

/* ---- one tile ---- */

/* the input tabs: each tab's whole header in its colour (the «Все» tab plain), the text readable on it; while a
 * tile is dragged over a tab it is lit (a drop there puts the input into that tab) */
class ColorTabBar : public QTabBar {
public:
	using QTabBar::QTabBar;
	void SetTabColor(int i, const QColor &c)
	{
		setTabData(i, c.isValid() ? QVariant(c) : QVariant());
		update();
	}
	void SetDropHover(int i)
	{
		if (i != hover_) {
			hover_ = i;
			update();
		}
	}
	int DropHover() const { return hover_; }

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing, true);
		for (int i = 0; i < count(); i++) {
			const QRect r = tabRect(i).adjusted(0, 0, -2, 0);
			const QVariant v = tabData(i);
			const bool sel = i == currentIndex();
			QColor bg = v.canConvert<QColor>() && v.value<QColor>().isValid() ? v.value<QColor>() : QColor(sel ? "#2a2e34" : "#1b1d21");
			const bool coloured = v.canConvert<QColor>() && v.value<QColor>().isValid();
			if (coloured && !sel)
				bg = bg.darker(135);
			p.setPen(Qt::NoPen);
			p.setBrush(bg);
			p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, 0), 3, 3);
			if (i == hover_) { /* a tile over it: a drop goes into this tab */
				p.setBrush(Qt::NoBrush);
				p.setPen(QPen(QColor("#ffffff"), 2));
				p.drawRoundedRect(QRectF(r).adjusted(1, 1, -1, -1), 3, 3);
			} else {
				p.setBrush(Qt::NoBrush);
				p.setPen(QPen(sel ? QColor("#f2f2f2") : QColor("#2c3036"), sel ? 1.5 : 1));
				p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, 0), 3, 3);
			}
			if (sel) /* the selected tab: a bright line under it */
				p.fillRect(QRect(r.left() + 2, r.bottom() - 2, r.width() - 4, 3), coloured ? QColor("#ffffff") : QColor("#f28c1e"));
			const double lum = 0.2126 * bg.redF() + 0.7152 * bg.greenF() + 0.0722 * bg.blueF();
			p.setPen(coloured ? (lum > 0.55 ? QColor("#111111") : QColor("#ffffff")) : QColor(sel ? "#ffffff" : "#c9ccd1"));
			QFont f = font();
			f.setBold(sel);
			p.setFont(f);
			p.drawText(r, Qt::AlignCenter, tabText(i));
		}
	}
	QSize tabSizeHint(int index) const override
	{
		QSize s = QTabBar::tabSizeHint(index);
		QFont f = font();
		f.setBold(true); /* room for the bold text of the selected tab */
		s.setWidth(std::max(s.width(), QFontMetrics(f).horizontalAdvance(tabText(index)) + 30));
		return s;
	}

private:
	int hover_ = -1;
};

class InputTile : public QFrame {
public:
	static constexpr int kThumbW = 208, kThumbH = 117;
	/* every card the same width, also when alone: border 2+2, margins 4+4, thumbnail, gap 4, meter 8 */
	static constexpr int kTileW = kThumbW + 26;
	/* vertical project (9:16): the picture 9:16, the sound column (fader, meter) on its right, the name
	 * at the bottom; every card the same width: border 2+2, margins 4+4, thumbnail, gap 4, column */
	static constexpr int kVThumbW = 117, kVThumbH = 208, kVSoundW = 46;
	static constexpr int kVTileW = kVThumbW + kVSoundW + 16;
	static bool Vertical()
	{
		obs_video_info ovi = {};
		return obs_get_video_info(&ovi) && ovi.base_height > ovi.base_width;
	}
	static int TileW() { return Vertical() ? kVTileW : kTileW; }
	/* room for the number and name lines */
	int TextW() const { return vertical_ ? kVTileW - 12 : kThumbW; }

	InputTile(int index, obs_source_t *scene, bool hasAudio, QWidget *parent)
		: QFrame(parent),
		  index_(index),
		  scene_(scene)
	{
		setObjectName("tile");
		setCursor(Qt::PointingHandCursor);
		vertical_ = Vertical();
		busCount_ = audioui::BusCount();
		setFixedWidth(vertical_ ? kVTileW : kTileW);
		setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
		if (vertical_) {
			BuildVertical(scene, hasAudio);
			return;
		}
		auto *outer = new QHBoxLayout(this);
		outer_ = outer;
		outer->setContentsMargins(4, 4, 4, 4);
		outer->setSpacing(4);
		auto *left = new QVBoxLayout();
		rows_ = left;
		left->setSpacing(3);
		thumb_ = new SourceDisplay(SourceDisplay::Mode::Thumbnail, this);
		thumb_->setFixedSize(kThumbW, kThumbH);
		thumb_->SetSource(scene);
		thumb_->installEventFilter(this);
		left->addWidget(thumb_);
		left->addLayout(ToolsRow(false));
		number_ = new QLabel(this);
		number_->setObjectName("tileNumber");
		left->addLayout(NumberRow());
		name_ = new QLabel(this);
		name_->setObjectName("tileName");
		left->addWidget(name_);
		if (hasAudio) {
			/* the fader over the whole card width (easy to grab), the buttons under it */
			sound_ = new QWidget(this);
			auto *col = new QVBoxLayout(sound_);
			col->setContentsMargins(0, 0, 0, 0);
			col->setSpacing(3);
			fader_ = new audioui::FaderWidget(Qt::Horizontal, audioui::FaderWidget::Size::Compact, sound_);
			col->addWidget(fader_);
			auto *row = new QHBoxLayout();
			/* every bus the operator uses (3..6): compact when there are more than three */
			const bool compact = busCount_ > 3;
			row->setSpacing(compact ? 2 : 4);
			BusButtons(row, compact ? 18 : 22);
			SoundButtons(row);
			col->addLayout(row);
			left->addWidget(sound_);
		}
		outer->addLayout(left);
		if (hasAudio) {
			meter_ = new audioui::StereoMeter(this, 8);
			outer->addWidget(meter_);
		} else {
			outer->addSpacing(8); /* every card the same width */
		}
		setToolTip(TR("Inputs", "Click on the name — to Preview\nRight click — menu: properties, triggers, tab, delete") + "\n" + DragTip());
		thumb_->setToolTip(PictureTip());
	}
	~InputTile() override
	{
		if (dragging_) { /* rebuilt while dragged: the drag ends without a move */
			QGuiApplication::restoreOverrideCursor();
			if (onDragEnd)
				onDragEnd(index_, QPoint(), false);
		}
	}

	/* A click on the tile = to Preview at once; a double click on the picture = to air with the input's
	 * own or the default transition. «Одинарный клик — сразу в эфир» (tile menu, off by default, kept on
	 * this computer): one click on the picture takes it to air. */
	static bool ClickToAir() { return QSettings().value("tiles/clickToAir", false).toBool(); }
	static QString PictureTip()
	{
		return ClickToAir() ? TR("Inputs", "Click on the picture — straight to air (its own or the default transition)")
				    : TR("Inputs", "Click — to Preview; double click on the picture — to air (its own or the default transition)") + "\n" + DragTip();
	}
	/* «Одинарный клик — сразу в эфир»: the picture takes the input to air on the press, so only the name bar drags */
	static QString DragTip()
	{
		return ClickToAir() ? TR("Inputs", "Drag by the name — move the tile (the input's number changes, its triggers, layers and screens stay with it)")
				    : TR("Inputs", "Drag — move the tile (the input's number changes, its triggers, layers and screens stay with it)");
	}

	/* overlay buttons: content = this input is in channel ch; onAir = shown there now */
	void SetOverlay(int ch, bool content, bool onAir, bool preview = false)
	{
		overlaysui::SetFlag(ov_[ch], "content", content && !onAir);
		overlaysui::SetFlag(ov_[ch], "onair", content && onAir);
		overlaysui::SetFlag(ov_[ch], "preview", preview); /* this input in the channel in PREVIEW */
	}
	/* saving: the recording was stopped, its file is being finished (the button waits) */
	void SetRecording(bool on, const QString &time, bool saving = false)
	{
		overlaysui::SetFlag(rec_, "rec", on);
		overlaysui::SetFlag(rec_, "saving", saving && !on);
		const QString text = on ? QString::fromUtf8("● ") + time : saving ? TR("Inputs", "saving…") : QString::fromUtf8("● REC");
		if (rec_->text() != text) {
			rec_->setText(text);
			rec_->setToolTip(saving && !on ? TR("Inputs", "The separate recording file is being finished and closed — wait a second")
						       : recTip_);
		}
		rec_->setEnabled(on || !saving);
	}
	/* an extra row under the name (titles: ✎ text, timer buttons) */
	/* a panel on the card's right (the «3D студия» controls): the card two cards wide */
	void AddSide(QWidget *w, int width)
	{
		if (!outer_ || vertical_)
			return;
		w->setFixedWidth(width);
		outer_->addWidget(w);
		setFixedWidth(kTileW + 4 + width);
	}
	void AddRow(QWidget *w)
	{
		if (rows_ && name_)
			rows_->insertWidget(rows_->indexOf(name_) + 1, w);
	}
	void SetHasTriggers(bool has) { overlaysui::SetFlag(trig_, "has", has); }
	/* ⚡ with the number of actions (⚡3) and the list «event → actions» in its tooltip */
	int TriggerCount() const { return trigCount_; }
	void SetTriggers(int count, const QString &list)
	{
		trigCount_ = count;
		overlaysui::SetFlag(trig_, "has", count > 0);
		const QString text = count > 0 ? QString::fromUtf8("\u26A1\uFE0E%1").arg(count) : QString::fromUtf8("\u26A1\uFE0E");
		if (trig_->text() != text) {
			trig_->setText(text);
			trig_->setMinimumWidth(std::max(24, trig_->fontMetrics().horizontalAdvance(text) + 10));
		}
		const QString tip = count > 0 ? TR("Inputs", "Triggers of this input (click — editor):") + "<br>" + list
					      : TR("Inputs", "Input triggers (lit — the input has triggers). Click — trigger editor.");
		if (trig_->toolTip() != tip)
			trig_->setToolTip(tip);
	}

	/* clip tiles: four play mode buttons like Resolume (▶| once, ◀ backwards, loop, ping-pong; the lit ones
	 * are the mode, «backwards» + «loop» = backwards in a loop; right click — the list), the in / out badge,
	 * the off-air mode, «♪» while it plays off air. mode: once|loop|pingpong|reverse|reverseloop */
	void SetClipInfo(const QString &mode, bool inOut, int offair, bool playingOffAir)
	{
		if (!clipRow_) {
			clipRow_ = new QWidget(this);
			auto *h = new QHBoxLayout(clipRow_);
			h->setContentsMargins(0, 0, 0, 0);
			h->setSpacing(3);
			const glyphs::G icon[4] = {glyphs::G::PlayOnce, glyphs::G::Reverse, glyphs::G::Loop, glyphs::G::PingPong};
			for (int k = 0; k < 4; k++) {
				auto *b = new QPushButton(clipRow_);
				b->setObjectName("tileClipMode");
				b->setProperty("mode", ClipButtonWord(k));
				b->setCheckable(true);
				b->setFixedSize(20, 20); /* logical px: 20 at 100 %, scaled by Qt at 125 / 150 % */
				b->setIcon(glyphs::IconOnOff(icon[k], QColor("#8a8f97"), QColor("#ffffff")));
				b->setIconSize(QSize(12, 12));
				b->setToolTip(ClipButtonTip(k));
				b->setAccessibleName(ClipButtonName(k));
				b->setContextMenuPolicy(Qt::CustomContextMenu);
				connect(b, &QPushButton::clicked, this, [this, k]() {
					const QString next = ClipModeAfter(clipModeWord_, k);
					SyncClipButtons(clipModeWord_); /* lit by the clip's real mode (Refresh shows the new one) */
					myobs::Commands().Run("clip/mode", {index_ + 1, next.toStdString()});
				});
				connect(b, &QWidget::customContextMenuRequested, this, [this]() {
					QMenu menu(this);
					for (const QString &w : {QString("once"), QString("reverse"), QString("loop"), QString("reverseloop"), QString("pingpong")}) {
						QAction *a = menu.addAction(ClipModeTip(w));
						a->setCheckable(true);
						a->setChecked(w == clipModeWord_);
						connect(a, &QAction::triggered, this, [this, w]() { myobs::Commands().Run("clip/mode", {index_ + 1, w.toStdString()}); });
					}
					menu.exec(QCursor::pos());
				});
				h->addWidget(b);
				clipModes_[k] = b;
			}
			h->addSpacing(3);
			clipInOut_ = new QLabel("[ ]", clipRow_);
			clipInOut_->setObjectName("tileBadge");
			clipInOut_->setToolTip(TR("Inputs", "In / out points are set: the clip plays only between them"));
			h->addWidget(clipInOut_);
			clipOffAir_ = new QLabel(clipRow_);
			clipOffAir_->setObjectName("tileBadge");
			h->addWidget(clipOffAir_);
			clipLive_ = new QLabel(QString::fromUtf8("\u266A ") + TR("Inputs", "off air"), clipRow_);
			clipLive_->setObjectName("tileBadgeLive");
			clipLive_->setStyleSheet("color: #34c759; font-weight: bold;");
			clipLive_->setToolTip(TR("Inputs", "Plays off air: its sound is live in its buses, the picture is not on air (media/stop ends it)"));
			h->addWidget(clipLive_);
			h->addStretch(1);
			AddRow(clipRow_);
		}
		for (QPushButton *b : clipModes_) /* an audio file: only «♪ off air» */
			b->setVisible(!mode.isEmpty());
		clipOffAir_->setVisible(!mode.isEmpty());
		clipModeWord_ = mode;
		SyncClipButtons(mode);
		clipInOut_->setVisible(inOut);
		if (offair != clipOffAirMode_) {
			clipOffAirMode_ = offair;
			clipOffAir_->setText(offair == 1 ? QString::fromUtf8("\u23EE") : offair == 2 ? QString::fromUtf8("\u25B6\u25B6") : QString::fromUtf8("\u23F8"));
			clipOffAir_->setToolTip((offair == 1   ? TR("Inputs", "Off air: back to the start (waits on the first frame)")
						 : offair == 2 ? TR("Inputs", "Off air: keeps playing")
							       : TR("Inputs", "Off air: pauses and resumes where it stopped")) +
						"\n\n" + clipsui::OffAirRule());
		}
		clipLive_->setVisible(playingOffAir);
	}
	/* the four buttons: 0 once, 1 backwards, 2 loop, 3 ping-pong */
	static const char *ClipButtonWord(int k) { return k == 0 ? "once" : k == 1 ? "reverse" : k == 2 ? "loop" : "pingpong"; }
	/* which buttons are lit for a mode */
	static bool ClipButtonLit(const QString &mode, int k)
	{
		switch (k) {
		case 0:
			return mode == "once";
		case 1:
			return mode == "reverse" || mode == "reverseloop";
		case 2:
			return mode == "loop" || mode == "reverseloop";
		default:
			return mode == "pingpong";
		}
	}
	/* the mode after a click on button k: «backwards» and «loop» combine (backwards in a loop), a click on a
	 * lit one of them takes it away; «once» and «ping-pong» set their mode */
	static QString ClipModeAfter(const QString &mode, int k)
	{
		const bool rev = mode == "reverse" || mode == "reverseloop", loop = mode == "loop" || mode == "reverseloop";
		if (k == 1)
			return rev ? (loop ? "loop" : "once") : (loop ? "reverseloop" : "reverse");
		if (k == 2)
			return loop ? (rev ? "reverse" : "once") : (rev ? "reverseloop" : "loop");
		return k == 0 ? "once" : "pingpong";
	}
	void SyncClipButtons(const QString &mode)
	{
		for (int k = 0; k < 4; k++)
			if (clipModes_[k] && clipModes_[k]->isChecked() != ClipButtonLit(mode, k)) {
				const QSignalBlocker block(clipModes_[k]);
				clipModes_[k]->setChecked(ClipButtonLit(mode, k));
			}
	}
	static QString ClipButtonName(int k)
	{
		return k == 0 ? TR("Inputs", "Forward once") : k == 1 ? TR("Inputs", "Backwards") : k == 2 ? TR("Inputs", "Loop") : TR("Inputs", "Ping-pong");
	}
	static QString ClipButtonTip(int k)
	{
		/* the mode on air only: off air the clip follows its off-air rule (the badge next to the icons) */
		return TR("Inputs", "On-air mode") + QString::fromUtf8(" — ") +
		       (k == 0   ? TR("Inputs", "Forward once: plays to the end and stops on the last frame")
			: k == 1 ? TR("Inputs", "Backwards: plays from the end to the start. Together with «Loop» — backwards in a loop")
			: k == 2 ? TR("Inputs", "Loop: starts again after the end. Together with «Backwards» — backwards in a loop")
				 : TR("Inputs", "Ping-pong: forward, then back, again and again")) +
		       "\n" + TR("Inputs", "Off air it does not play this way: the off-air rule decides (the badge on the right).");
	}
	static QString ClipModeTip(const QString &w)
	{
		return w == "loop"	    ? TR("Inputs", "in a loop")
		       : w == "pingpong"    ? TR("Inputs", "forward and back")
		       : w == "reverse"     ? TR("Inputs", "backwards once")
		       : w == "reverseloop" ? TR("Inputs", "backwards in a loop")
					    : TR("Inputs", "once to the end");
	}
	QString ClipMode() const { return clipModeWord_; } /* demo checks */
	/* screen tally (screens.hpp «Экраны»): a blue «S2» badge per screen bus that shows this input */
	/* shown: the screens whose picture goes somewhere (a monitor, an output); on the others the input waits */
	void SetScreens(uint32_t mask, uint32_t shown = ~0u)
	{
		if (mask == screensMask_ && (shown & mask) == screensShown_)
			return;
		screensMask_ = mask;
		screensShown_ = shown & mask;
		QStringList s, waiting;
		for (int i = 0; i < 32; i++)
			if (mask & (1u << i)) {
				s << QString("S%1").arg(i + 1);
				if (!(shown & (1u << i)))
					waiting << QString("S%1").arg(i + 1);
			}
		screens_->setText(s.join(' '));
		QString tip = TR("Inputs", "On screen %1 (own switching of the screen, strip «Screens»)").arg(s.join(", "));
		if (!waiting.isEmpty())
			tip += "\n" + TR("Inputs", "Screen %1 is shown nowhere (no monitor, no output): the input waits there off air "
						   "and goes on air when the screen is shown.").arg(waiting.join(", "));
		screens_->setToolTip(tip);
		/* pale when no screen of the badge is shown anywhere */
		screensui::SetFlag(screens_, "idle", mask != 0 && screensShown_ == 0);
		screens_->setVisible(mask != 0);
		if (!type_.isEmpty()) /* the number line makes room for the badge */
			number_->setText(number_->fontMetrics().elidedText(QString("%1  ·  %2").arg(index_ + 1).arg(type_), Qt::ElideRight,
									   TextW() - (mask ? screens_->sizeHint().width() + 4 : 0)));
	}

	void SetText(const QString &type, const QString &name, const QColor &tabColor)
	{
		/* each label's own font (style sheet sizes): the text never runs past the card */
		number_->ensurePolished();
		name_->ensurePolished();
		type_ = type;
		number_->setText(number_->fontMetrics().elidedText(QString("%1  ·  %2").arg(index_ + 1).arg(type),
								 Qt::ElideRight, TextW() - (screensMask_ ? screens_->sizeHint().width() + 4 : 0)));
		name_->setText(name_->fontMetrics().elidedText(name, Qt::ElideMiddle, TextW()));
		name_->setToolTip(name);
		tabColor_ = tabColor;
	}

	/* a clip: thin progress line under the picture (frac < 0: none) and the time left after the type,
	 * red in the last 10 seconds */
	void SetClipTime(double frac, const QString &left, bool red)
	{
		if (frac < 0.0) {
			if (progress_)
				progress_->hide();
			return;
		}
		if (!progress_)
			progress_ = new clipsui::ProgressLine(this);
		const QPoint at = thumb_->mapTo(this, QPoint(0, thumb_->height()));
		const QRect g(at.x(), at.y() + 1, thumb_->width(), 3);
		if (progress_->geometry() != g)
			progress_->setGeometry(g);
		progress_->Set(frac, red);
		if (!progress_->isVisible())
			progress_->show();
		const QString text = number_->fontMetrics().elidedText(QString("%1  ·  %2  ·  %3").arg(index_ + 1).arg(type_, left),
								       Qt::ElideRight, TextW());
		if (number_->text() != text)
			number_->setText(text);
		if (red != clipRed_) {
			clipRed_ = red;
			number_->setStyleSheet(red ? "color: #ff3b30;" : "");
		}
	}

	/* a PDF: ◀ page / pages ▶ at the end of the number line (the buttons turn the page in place, on air
	 * too); an unreadable file - its reason instead */
	void SetPdf(int page, int count, const QString &error)
	{
		if (!pdfPage_) {
			number_->setSizePolicy(QSizePolicy::Ignored, number_->sizePolicy().verticalPolicy());
			auto mk = [this](const QString &text, int delta, const QString &tip) {
				auto *b = new QPushButton(text, this);
				b->setObjectName("tilePdf");
				b->setFixedSize(20, 18);
				b->setFocusPolicy(Qt::NoFocus);
				b->setToolTip(tip);
				connect(b, &QPushButton::clicked, this, [this, delta]() {
					if (onPdfStep)
						onPdfStep(index_, delta);
				});
				return b;
			};
			pdfPrev_ = mk(QString::fromUtf8("\u25C0"), -1, TR("Inputs", "Previous page (command pdf/prev)"));
			pdfNext_ = mk(QString::fromUtf8("\u25B6"), 1, TR("Inputs", "Next page (command pdf/next)"));
			pdfPage_ = new QLabel(this);
			pdfPage_->setObjectName("tilePdfPage");
			pdfPage_->setAlignment(Qt::AlignCenter);
			const int at = numberRow_ ? numberRow_->indexOf(screens_) : -1;
			if (numberRow_ && at >= 0) {
				numberRow_->insertWidget(at, pdfNext_);
				numberRow_->insertWidget(at, pdfPage_);
				numberRow_->insertWidget(at, pdfPrev_);
			}
		}
		const QString text = count > 0 ? QString("%1 / %2").arg(page).arg(count)
				     : error == "converting" ? TR("Inputs", "converting…")
				     : error.startsWith("slides:") ? TR("Inputs", "not converted")
				     : error == "password" ? TR("Inputs", "password")
				     : error.isEmpty() ? QString::fromUtf8("\u2026") : TR("Inputs", "not readable");
		if (pdfPage_->text() != text)
			pdfPage_->setText(text);
		pdfPage_->setToolTip(count > 0 ? TR("Inputs", "Page %1 of %2").arg(page).arg(count)
				     : error == "converting" ? TR("Inputs", "The presentation is being turned into pages (PowerPoint or LibreOffice)")
				     : error.startsWith("slides:") ? TR("Inputs", "The presentation could not be turned into pages: %1").arg(error.mid(7))
				     : error == "password" ? TR("Inputs", "The PDF is protected by a password: save it without one")
				     : error.isEmpty() ? QString() : TR("Inputs", "The file is not a readable PDF"));
		pdfPrev_->setEnabled(count > 0 && page > 1);
		pdfNext_->setEnabled(count > 0 && page < count);
	}

	/* a short state after the type (calls: «ждём гостя», «гость на связи»), coloured; details in the tooltip */
	void SetStatus(const QString &status, const QColor &color, const QString &tip)
	{
		const QString text = QString("%1  ·  %2  ·  %3").arg(index_ + 1).arg(type_, status);
		const QString shown = number_->fontMetrics().elidedText(text, Qt::ElideRight, TextW());
		if (number_->text() != shown)
			number_->setText(shown);
		number_->setStyleSheet(QString("color: %1;").arg(color.name()));
		number_->setToolTip(tip);
	}

	void SetState(bool program, bool preview)
	{
		const char *state = program ? "program" : preview ? "preview" : "idle";
		if (state_ == state)
			return;
		state_ = state;
		setProperty("state", state);
		style()->unpolish(this);
		style()->polish(this);
		update();
	}

	void Sync(bool visible) { thumb_->Sync(visible); }
	QWidget *Thumb() const { return thumb_; }
	obs_source_t *Scene() const { return scene_; }
	int Index() const { return index_; }
	audioui::FaderWidget *Fader() const { return fader_; }
	QPushButton *Cube(int bus) const { return bus >= 0 && bus < myobs::kMaxBuses ? cubes_[bus] : nullptr; }
	int BusCount() const { return busCount_; }
	/* «Автомикс» (sound follows the picture) and «Звук» (on = the sound goes, lit green), vMix-like;
	 * the buttons are as wide as their text */
	void SoundButtons(QHBoxLayout *row)
	{
		afv_ = new QPushButton(TR("Inputs", "Automix"), sound_);
		afv_->setObjectName("afv");
		afv_->setCheckable(true);
		afv_->setFixedHeight(20);
		afv_->ensurePolished();
		afv_->setMinimumWidth(afv_->fontMetrics().horizontalAdvance(afv_->text()) + 10);
		afv_->setToolTip(TR("Inputs", "Automix (auto mixing): on — the input's sound follows its picture: it comes in smoothly when the input goes on air and goes away when it leaves. Off — the sound does not depend on the picture (the operator or triggers handle it)."));
		row->addWidget(afv_);
		row->addStretch(1);
		mute_ = new QPushButton(TR("Inputs", "Audio"), sound_);
		mute_->setObjectName("tileMute");
		mute_->setCheckable(true);
		mute_->setFixedHeight(20);
		mute_->ensurePolished();
		mute_->setMinimumWidth(mute_->fontMetrics().horizontalAdvance(mute_->text()) + 12);
		mute_->setToolTip(TR("Inputs", "Audio: lit green — the input's sound goes to its buses; off — the input is silent (same as «Audio» in the mixer)."));
		row->addWidget(mute_);
	}

	QPushButton *Automix() const { return afv_; }
	QPushButton *AudioOn() const { return mute_; } /* «Звук»: checked = the sound goes (not muted) */
	audioui::StereoMeter *Meter() const { return meter_; }
	/* «🔊 Звук на плитках»: the fader row and the meter; the card keeps its width */
	void ShowSound(bool on)
	{
		if (sound_)
			sound_->setVisible(on);
		if (meter_) {
			QSizePolicy sp = meter_->sizePolicy();
			sp.setRetainSizeWhenHidden(true);
			meter_->setSizePolicy(sp);
			meter_->setVisible(on);
		}
		if (vertical_ && fader_) { /* the column keeps its width */
			QSizePolicy sp = fader_->sizePolicy();
			sp.setRetainSizeWhenHidden(true);
			fader_->setSizePolicy(sp);
			fader_->setVisible(on);
		}
	}

	std::function<void(int)> onClick, onPicture, onMenu, onRecord, onTriggers;
	/* browser inputs: Alt + double click on the picture = «Взаимодействие» (nullptr for other inputs) */
	std::function<void(int)> onInteract;
	std::function<void(int, int)> onOverlay;
	std::function<void(int, int)> onOverlayPreview; /* right click on 1–4: the channel in PREVIEW (vMix) */
	std::function<void(int, int)> onPdfStep;        /* ◀ ▶ of a PDF input: (input, pages) */
	/* dragging the tile (input index, cursor in global coordinates); onDragEnd: drop = released over the tiles */
	std::function<void(int, QPoint)> onDragMove;
	std::function<void(int, QPoint, bool)> onDragEnd;
	bool Dragging() const { return dragging_; }

protected:
	void paintEvent(QPaintEvent *e) override
	{
		QFrame::paintEvent(e);
		if (tabColor_.isValid()) { /* tab colour: a stripe along the bottom edge */
			QPainter g(this);
			g.fillRect(QRect(2, height() - 5, width() - 4, 3), tabColor_);
		}
	}
	/* the picture: straight on air (or by a double click with «Защита эфира»); right button = menu */
	bool eventFilter(QObject *obj, QEvent *e) override
	{
		if (obj == thumb_) {
			if (e->type() == QEvent::MouseMove)
				return DragMove(static_cast<QMouseEvent *>(e));
			if (e->type() == QEvent::MouseButtonRelease)
				return DragRelease(static_cast<QMouseEvent *>(e));
			if (e->type() != QEvent::MouseButtonPress && e->type() != QEvent::MouseButtonDblClick)
				return false;
			auto *me = static_cast<QMouseEvent *>(e);
			/* a drag starts after a few pixels with the button held; a double click never drags */
			pressed_ = e->type() == QEvent::MouseButtonPress && me->button() == Qt::LeftButton && !ClickToAir() &&
				   !(me->modifiers() & Qt::AltModifier);
			pressGlobal_ = me->globalPosition().toPoint();
			if (me->button() == Qt::RightButton) {
				if (e->type() == QEvent::MouseButtonPress && onMenu)
					onMenu(index_);
			} else if (me->button() == Qt::LeftButton) {
				/* the first click acts at once (Preview); the second of a double click takes it to air */
				const bool dbl = e->type() == QEvent::MouseButtonDblClick;
				if (onInteract && (me->modifiers() & Qt::AltModifier)) {
					if (dbl) /* Alt: neither Preview nor air, the page's «Взаимодействие» */
						onInteract(index_);
				} else if (ClickToAir()) {
					if (!dbl && onPicture)
						onPicture(index_);
				} else if (!dbl) {
					if (onClick)
						onClick(index_);
				} else if (onPicture) {
					onPicture(index_);
				}
			}
			return true;
		}
		return QFrame::eventFilter(obj, e);
	}
	/* the rest of the card (name bar): Preview; held and moved: drag */
	void mousePressEvent(QMouseEvent *e) override
	{
		pressed_ = e->button() == Qt::LeftButton;
		pressGlobal_ = e->globalPosition().toPoint();
		if (e->button() == Qt::LeftButton && onClick)
			onClick(index_);
		else if (e->button() == Qt::RightButton && onMenu)
			onMenu(index_);
	}
	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		mousePressEvent(e);
		pressed_ = false;
	}
	void mouseMoveEvent(QMouseEvent *e) override { DragMove(e); }
	void mouseReleaseEvent(QMouseEvent *e) override { DragRelease(e); }

private:
	/* true while the move belongs to a drag */
	bool DragMove(QMouseEvent *e)
	{
		if (!pressed_ || !(e->buttons() & Qt::LeftButton))
			return false;
		const QPoint gp = e->globalPosition().toPoint();
		if (!dragging_) {
			if ((gp - pressGlobal_).manhattanLength() < std::max(6, QApplication::startDragDistance()))
				return false;
			dragging_ = true;
			overlaysui::SetFlag(this, "dragging", true);
			QGuiApplication::setOverrideCursor(Qt::ClosedHandCursor);
		}
		if (onDragMove)
			onDragMove(index_, gp);
		return true;
	}
	bool DragRelease(QMouseEvent *e)
	{
		const bool was = dragging_;
		pressed_ = dragging_ = false;
		if (!was)
			return false;
		QGuiApplication::restoreOverrideCursor();
		overlaysui::SetFlag(this, "dragging", false);
		if (onDragEnd)
			onDragEnd(index_, e->globalPosition().toPoint(), e->button() == Qt::LeftButton);
		return true;
	}

	/* the bus buttons M, A, B, ... (as many as the mixer uses) */
	void BusButtons(QHBoxLayout *row, int w)
	{
		for (int b = 0; b < busCount_; b++) {
			cubes_[b] = new QPushButton(audioui::BusLetter(b), sound_);
			cubes_[b]->setObjectName("cube");
			cubes_[b]->setCheckable(true);
			cubes_[b]->setFixedSize(w, 20);
			cubes_[b]->setToolTip(b == 0 ? TR("Inputs", "Bus M «Master stream»: stream and program recording")
						     : TR("Inputs", "Bus %1").arg(audioui::BusLetter(b)));
			row->addWidget(cubes_[b]);
		}
	}

	/* under the picture: overlays 1-4, own recording, triggers (9:16: recording on a line of its own) */
	/* the number line with the screen badge on its right */
	QLayout *NumberRow()
	{
		auto *row = new QHBoxLayout();
		numberRow_ = row;
		row->setSpacing(4);
		row->addWidget(number_, 1);
		screens_ = new QLabel(this);
		screens_->setObjectName("tileScreens");
		screens_->hide();
		row->addWidget(screens_, 0, Qt::AlignVCenter);
		return row;
	}

	QLayout *ToolsRow(bool vertical)
	{
		auto *tools = new QHBoxLayout();
		tools->setSpacing(3);
		for (int ch = 0; ch < 4; ch++) {
			ov_[ch] = new QPushButton(QString::number(ch + 1), this);
			ov_[ch]->setObjectName("tileOv");
			ov_[ch]->setProperty("ch", ch + 1); /* the colour of overlay channel ch (overlays_ui.hpp) */
			ov_[ch]->setFixedSize(21, 20);
			ov_[ch]->setToolTip(TR("Inputs", "Overlay %1: show this input over the program (it leaves the other overlays: one overlay per input); again — take it off.\nRight click — it plays in overlay %1 in PREVIEW only (yellow), as it will come on air, again and again; again — out of PREVIEW.\nTransition and duration — Shift + right click on the cube %1 of the same colour right of the transitions.")
						    .arg(ch + 1));
			connect(ov_[ch], &QPushButton::clicked, this, [this, ch]() {
				if (onOverlay)
					onOverlay(index_, ch);
			});
			ov_[ch]->setContextMenuPolicy(Qt::CustomContextMenu);
			connect(ov_[ch], &QPushButton::customContextMenuRequested, this, [this, ch]() {
				if (onOverlayPreview)
					onOverlayPreview(index_, ch);
			});
			tools->addWidget(ov_[ch]);
		}
		tools->addStretch(1);
		QHBoxLayout *recRow = tools;
		if (vertical) { /* 9:16 card: no room for all in one line */
			recRow = new QHBoxLayout();
			recRow->setSpacing(3);
		}
		rec_ = new QPushButton(QString::fromUtf8("● REC"), this);
		rec_->setObjectName("tileRec");
		rec_->setFixedHeight(20);
		rec_->ensurePolished(); /* the style sheet's font (10 px bold) */
		rec_->setMinimumWidth(std::max(rec_->fontMetrics().horizontalAdvance(QString::fromUtf8("● 00:00:00")),
					       rec_->fontMetrics().horizontalAdvance(TR("Inputs", "saving…"))) +
				      8);
		recTip_ = TR("Inputs", "Separate recording of this input (its picture and sound) into the recordings folder.\nCodec and bitrate — as for the program recording (File → Settings → Recording).");
		rec_->setToolTip(recTip_);
		connect(rec_, &QPushButton::clicked, this, [this]() {
			if (onRecord)
				onRecord(index_);
		});
		recRow->addWidget(rec_);
		if (vertical)
			recRow->addStretch(1);
		/* the symbol in its text form (not the colour emoji): dim when off, lit when on */
		trig_ = new QPushButton(QString::fromUtf8("\u26A1\uFE0E"), this);
		trig_->setObjectName("tileTrig");
		{
			QFont f = trig_->font();
			f.setFamilies({"Segoe UI Symbol", f.family()});
			trig_->setFont(f);
		}
		trig_->setFixedHeight(20);
		trig_->setMinimumWidth(24);
		trig_->setToolTip(TR("Inputs", "Input triggers (lit — the input has triggers). Click — trigger editor."));
		connect(trig_, &QPushButton::clicked, this, [this]() {
			if (onTriggers)
				onTriggers(index_);
		});
		tools->addWidget(trig_);
		if (!vertical)
			return tools;
		auto *both = new QVBoxLayout();
		both->setSpacing(3);
		both->addLayout(tools);
		both->addLayout(recRow);
		return both;
	}

	/* 9:16: [picture | fader + meter] / tools / bus buttons / number / name */
	void BuildVertical(obs_source_t *scene, bool hasAudio)
	{
		auto *outer = new QVBoxLayout(this);
		rows_ = outer;
		outer->setContentsMargins(4, 4, 4, 4);
		outer->setSpacing(3);
		auto *top = new QHBoxLayout();
		top->setSpacing(4);
		thumb_ = new SourceDisplay(SourceDisplay::Mode::Thumbnail, this);
		thumb_->setFixedSize(kVThumbW, kVThumbH);
		thumb_->SetSource(scene);
		thumb_->installEventFilter(this);
		top->addWidget(thumb_);
		auto *column = new QWidget(this);
		column->setFixedSize(kVSoundW, kVThumbH);
		auto *cl = new QHBoxLayout(column);
		cl->setContentsMargins(0, 0, 0, 0);
		cl->setSpacing(4);
		if (hasAudio) {
			fader_ = new audioui::FaderWidget(Qt::Vertical, audioui::FaderWidget::Size::Compact, column);
			cl->addWidget(fader_, 1);
			meter_ = new audioui::StereoMeter(column, 8);
			cl->addWidget(meter_);
		}
		top->addWidget(column);
		outer->addLayout(top);
		outer->addLayout(ToolsRow(true));
		if (hasAudio) {
			sound_ = new QWidget(this);
			/* up to three buses: one line with AFV and MUTE; more: the bus buttons on a line of their own */
			auto *lines = new QVBoxLayout(sound_);
			lines->setContentsMargins(0, 0, 0, 0);
			lines->setSpacing(3);
			QHBoxLayout *row = new QHBoxLayout();
			row->setSpacing(3);
			if (busCount_ > 3) {
				auto *busLine = new QHBoxLayout();
				busLine->setSpacing(2);
				BusButtons(busLine, 20);
				busLine->addStretch(1);
				lines->addLayout(busLine);
			} else {
				BusButtons(row, 20);
			}
			lines->addLayout(row);
			SoundButtons(row);
			outer->addWidget(sound_);
		}
		number_ = new QLabel(this);
		number_->setObjectName("tileNumber");
		outer->addLayout(NumberRow());
		name_ = new QLabel(this);
		name_->setObjectName("tileName");
		outer->addWidget(name_);
		setToolTip(TR("Inputs", "Click on the name — to Preview\nRight click — menu: properties, triggers, tab, delete") + "\n" + DragTip());
		thumb_->setToolTip(PictureTip());
	}

	bool vertical_ = false;
	int index_;
	obs_source_t *scene_;
	SourceDisplay *thumb_ = nullptr;
	QLabel *number_ = nullptr;
	QLabel *screens_ = nullptr; // screen tally badge
	QHBoxLayout *numberRow_ = nullptr;                    // the number line (the PDF buttons go into it)
	QPushButton *pdfPrev_ = nullptr, *pdfNext_ = nullptr; // a PDF input: ◀ ▶
	QLabel *pdfPage_ = nullptr;                           // a PDF input: «3 / 12»
	uint32_t screensMask_ = 0;
	uint32_t screensShown_ = 0; // of screensMask_: the screens shown somewhere
	clipsui::ProgressLine *progress_ = nullptr; /* clips: under the picture */
	bool clipRed_ = false;
	QLabel *name_ = nullptr;
	QWidget *sound_ = nullptr;
	QVBoxLayout *rows_ = nullptr; /* the card's column (AddRow) */
	QHBoxLayout *outer_ = nullptr; /* the card: its column, the meter, a side panel (AddSide) */
	audioui::FaderWidget *fader_ = nullptr;
	QPushButton *cubes_[myobs::kMaxBuses] = {};
	int busCount_ = 3;
	QPushButton *afv_ = nullptr;
	QPushButton *mute_ = nullptr;
	QPushButton *ov_[4] = {};
	QPushButton *rec_ = nullptr;
	QString recTip_;
	QPushButton *trig_ = nullptr;
	QWidget *clipRow_ = nullptr;
	QPushButton *clipModes_[4] = {};
	QLabel *clipInOut_ = nullptr, *clipOffAir_ = nullptr, *clipLive_ = nullptr;
	QString clipModeWord_;
	int clipOffAirMode_ = -1;
	int trigCount_ = -1;
	bool pressed_ = false, dragging_ = false; /* left button held on the tile / moved far enough: a drag */
	QPoint pressGlobal_;
	audioui::StereoMeter *meter_ = nullptr;
	QColor tabColor_;
	QString type_;
	const char *state_ = "";
};

/* ---- a row of widgets that wraps onto further rows when there is no room (Qt's flow layout) ---- */

class FlowLayout : public QLayout {
public:
	FlowLayout(QWidget *parent, int spacing) : QLayout(parent), spacing_(spacing)
	{
		setContentsMargins(0, 0, 0, 0);
	}
	~FlowLayout() override
	{
		while (QLayoutItem *item = takeAt(0))
			delete item;
	}
	/* an empty gap between groups of buttons */
	void addSpacing(int w)
	{
		auto *gap = new QWidget(parentWidget());
		gap->setObjectName("flowGap");
		gap->setFixedSize(w, 1);
		addWidget(gap);
	}
	/* the last widget of the layout, pushed to the right edge of its row (a new row when it does not fit) */
	void addRightWidget(QWidget *w)
	{
		addWidget(w);
		right_ = items_.back();
	}
	void addItem(QLayoutItem *item) override { items_.push_back(item); }
	int count() const override { return (int)items_.size(); }
	QLayoutItem *itemAt(int i) const override { return i >= 0 && i < count() ? items_[i] : nullptr; }
	QLayoutItem *takeAt(int i) override
	{
		if (i < 0 || i >= count())
			return nullptr;
		QLayoutItem *item = items_[i];
		items_.erase(items_.begin() + i);
		if (item == right_)
			right_ = nullptr;
		return item;
	}
	Qt::Orientations expandingDirections() const override { return {}; }
	bool hasHeightForWidth() const override { return true; }
	int heightForWidth(int w) const override { return Arrange(QRect(0, 0, w, 0), false); }
	void setGeometry(const QRect &r) override
	{
		QLayout::setGeometry(r);
		const int h = Arrange(r, true);
		/* the rows it needs at this width are its minimum height: a parent layout never squeezes the
		 * lower rows under the next widget (at 150 % a whole row of buttons was hidden under the tabs) */
		if (QWidget *p = parentWidget(); p && p->minimumHeight() != h) {
			QPointer<QWidget> guard(p);
			QTimer::singleShot(0, p, [guard, h]() {
				if (guard && guard->minimumHeight() != h)
					guard->setMinimumHeight(h);
			});
		}
	}
	QSize sizeHint() const override { return minimumSize(); }
	QSize minimumSize() const override
	{
		QSize s;
		for (QLayoutItem *item : items_)
			s = s.expandedTo(item->minimumSize());
		const QMargins m = contentsMargins();
		return s + QSize(m.left() + m.right(), m.top() + m.bottom());
	}

private:
	int Arrange(const QRect &r, bool apply) const
	{
		const QMargins m = contentsMargins();
		const QRect area = r.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
		int x = area.x(), y = area.y(), rowH = 0;
		/* a row is centred vertically on its tallest item */
		std::vector<std::pair<QLayoutItem *, QPoint>> row;
		auto flush = [&]() {
			for (auto &it : row) {
				const QSize sz = it.first->sizeHint();
				if (apply)
					it.first->setGeometry(QRect(QPoint(it.second.x(), it.second.y() + (rowH - sz.height()) / 2), sz));
			}
			row.clear();
		};
		for (QLayoutItem *item : items_) {
			if (item->isEmpty())
				continue;
			const bool gap = item->widget() && item->widget()->objectName() == "flowGap";
			if (gap && x == area.x())
				continue; /* no gap at the start of a row */
			const QSize sz = item->sizeHint();
			if (x > area.x() && x + sz.width() > area.right() + 1) {
				if (gap)
					continue; /* nor at the end of one */
				flush();
				x = area.x();
				y += rowH + spacing_;
				rowH = 0;
			}
			if (item == right_) /* at the right edge of the row */
				x = std::max(x, area.right() + 1 - sz.width());
			row.push_back({item, QPoint(x, y)});
			x += sz.width() + spacing_;
			rowH = std::max(rowH, sz.height());
		}
		flush();
		return y + rowH - r.y() + m.bottom();
	}

	std::vector<QLayoutItem *> items_;
	QLayoutItem *right_ = nullptr;
	int spacing_;
};

/* ---- panel ---- */

class InputsPanel : public QWidget {
public:
	explicit InputsPanel(myobs::Switcher *sw, QWidget *parent) : QWidget(parent), sw_(sw)
	{
		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(0, 0, 0, 0);
		root->setSpacing(6);

		/* ONE row under the monitors: the transitions on the left, the overlay cubes pushed to the right. A
		 * narrow window: whole groups go onto a second row (never into each other, never cut off) */
		auto *barHost = new QWidget(this);
		auto *bar = new FlowLayout(barHost, 6);
		auto *cut = new QPushButton("CUT", this);
		cut->setObjectName("cut");
		auto *fade = new QPushButton("FADE", this);
		fade->setObjectName("fade");
		fadeMs_ = new QSpinBox(this);
		fadeMs_->setRange(40, 10000);
		fadeMs_->setSingleStep(100);
		fadeMs_->setSuffix(TR("Inputs", " ms"));
		fadeMs_->setValue(proj::Store().value("switcher/fadeMs", 500).toInt());
		connect(fadeMs_, &QSpinBox::valueChanged, this, [](int v) { proj::Store().setValue("switcher/fadeMs", v); });
		/* Enter in the field gives the keys back to the switcher (Ctrl+Space = CUT, Enter = FADE, Space = clip play / pause) */
		connect(fadeMs_, &QSpinBox::editingFinished, this, [this]() {
			if (fadeMs_->hasFocus() && window())
				window()->setFocus(Qt::OtherFocusReason);
		});
		/* through the command bus, like hot keys and OSC (commands.hpp) */
		/* on the press of the mouse button: every click acts at once (pressbutton.hpp) */
		pressbtn::OnPress(cut, []() { myobs::Commands().Run("cut"); });
		pressbtn::OnPress(fade, [this]() { myobs::Commands().Run("fade", {fadeMs_->value()}); });
		bar->addWidget(cut);
		bar->addWidget(fade);
		bar->addWidget(fadeMs_);
		transBar_ = new transui::TransitionBar(sw_, this); /* MERGE, Stinger 1 / 2 */
		bar->addWidget(transBar_);
		bar->addSpacing(18);
		takeui::LoadDefault(sw_); /* «Переход по умолчанию» of the project */
		transui::LoadMergeSettings(sw_); /* MERGE: easing, the rest, z-order, T-bar */
		takeBar_ = new takeui::DefaultBar(sw_, this);
		bar->addWidget(takeBar_);
		/* «transition… / queued: N» right of «To air by default»: over the row, not in it (the cubes keep their
		 * place on the same row, nothing moves when it shows) - placed by PlaceStatus() */
		status_ = new QLabel(barHost);
		status_->setObjectName("switchStatus");
		status_->setAttribute(Qt::WA_TransparentForMouseEvents);
		status_->hide();
		encoder_ = new encoderui::Link(
			this, sw_,
			[this]() { /* the project's clips, with their tiles */
				std::vector<encoderui::ClipRef> list;
				for (int i = 0; i < (int)inputs_.size(); i++)
					if (inputs_[i].type == "clip" && myobs::clip::IsClip(inputs_[i].source)) {
						encoderui::ClipRef c{i, inputs_[i].source.Get(), inputs_[i].name, nullptr};
						for (size_t t = 0; t < tiles_.size() && t < tileInput_.size(); t++)
							if (tileInput_[t] == i)
								c.tile = tiles_[t];
						list.push_back(c);
					}
				return list;
			},
			[this]() { /* on air for the Encoder: recordings, streams, SRT outputs */
				myobs::enclink::Status st;
				st.record = Recording();
				for (int i = 0; i < (int)inputs_.size() && !st.record; i++)
					st.record = InputRecording(i);
				st.stream = Streams() && Streams()->AnyOn();
				st.outputs = outputsui::Srt() && outputsui::Srt()->AnyOn();
				return st;
			});
		encoder_->onSwapped = [this](int) { ScheduleSave(); };
		bar->addWidget(encoder_->Note());
		overlayBar_ = new overlaysui::OverlayBar(sw_, this); /* the cubes 1-4, at the right edge */
		bar->addRightWidget(overlayBar_);
		root->addWidget(barHost);

		/* «+ Источники ▴» (the strip of buttons at the bottom of the window): one compact column of every
		 * input type, opened upwards */
		addSources_ = new QPushButton(TR("Inputs", "+ Sources ▴"), this);
		addSources_->setObjectName("addSources");
		addSources_->setToolTip(TR("Inputs", "Add an input: blank, clip, image, PDF, colour, camera, DeckLink, NDI, SRT, URL, call, browser, screen, window or game capture, title, timer, audio file, microphone.\nOr drag files onto the window: clips, pictures, sound, PDF"));
		connect(addSources_, &QPushButton::clicked, this, [this]() { OpenAddMenu(); });
		auto item = [this](const QString &type, const QString &text, const QString &tip, std::function<void()> run) {
			addItems_.push_back({type, text, tip, std::move(run)});
		};
		item("blank", TR("Inputs", "Blank"), TR("Inputs", "A transparent input with a canvas of its own (the project's size or any other): put layers into it; on air it is fitted into the frame"),
		     [this]() { AddDevice("blank", TR("Inputs", "Blank")); });
		item("studio", TR("Inputs", "3D studio"),
		     TR("Inputs", "A virtual studio like vMix Virtual Set: a background, 1-4 screens in perspective and a presenter; "
				  "the camera flies from the wide shot to any screen and back. The inputs go into its layers"),
		     [this]() { AddDevice("studio", TR("Inputs", "3D studio")); });
		item("clip", TR("Inputs", "Clip"), QString(), [this]() { AddClipDialog(); });
		item("image", TR("Inputs", "Image"), QString(), [this]() { AddImageDialog(); });
		item("pdf", "PDF", TR("Inputs", "A PDF document page by page (a presentation, a script): ◀ ▶ on its tile, the commands pdf/next, pdf/prev, "
						"pdf/page for hot keys, MIDI and a presentation clicker"),
		     [this]() { AddPdfDialog(); });
		item("color", TR("Inputs", "Colour"), QString(), [this]() { AddColorDialog(); });
		item("camera", TR("Inputs", "Camera"), TR("Inputs", "Camera or capture card (DirectShow)"),
		     [this]() { AddDevice("camera", TR("Inputs", "Camera")); });
		item("decklink", "DeckLink", QString(), [this]() { AddDevice("decklink", "DeckLink"); });
		item("ndi", "NDI", QString(), [this]() { AddDevice("ndi", "NDI"); });
		item("srt", "SRT", TR("Inputs", "SRT stream from an encoder, a phone (Larix), vMix / OBS or a server: listener or caller, latency, passphrase; reconnects by itself"),
		     [this]() { AddDevice("srt", "SRT"); });
		item("url", "URL", TR("Inputs", "A network stream by its address: RTMP, RTSP (IP cameras), HLS, UDP, HTTP, SRT; reconnects by itself"),
		     [this]() { AddDevice("url", "URL"); });
		item("call", TR("Inputs", "Call"), TR("Inputs", "Direct call (VDO.Ninja): the guest joins with a link from a browser or phone"),
		     [this]() { AddDevice("call", TR("Inputs", "Call")); });
		if (zoomui::BridgeAvailable()) /* a build with the Zoom bridge only (docs/ZOOM_SETUP.md) */
			item("zoom", "Zoom", TR("Zoom", "A participant of a Zoom meeting: his clean picture (up to 1080p) and his own sound; "
							"the meeting, the return feed and the chat in the Zoom window"),
			     [this]() { AddZoom(); });
		item("browser", TR("Inputs", "Browser"), TR("Inputs", "A web page as an input (web graphics, overlays, widgets): URL, size, "
							   "frame rate, own CSS; its sound goes through the mixer"),
		     [this]() { AddDevice("browser", TR("Inputs", "Browser")); });
		item("screen", TR("Inputs", "Screen capture"), TR("Inputs", "A whole monitor of this computer, with the mouse pointer: a presentation, a program, a web page shown to the viewers"),
		     [this]() { AddDevice("screen", TR("Inputs", "Screen")); });
		item("window", TR("Inputs", "Window capture"), TR("Inputs", "One window of a program (only it, even when other windows cover it)"),
		     [this]() { AddDevice("window", TR("Inputs", "Window")); });
		if (obs_source_get_display_name("game_capture"))
			item("game", TR("Inputs", "Game capture"), TR("Inputs", "A game in full screen or a chosen game window (DirectX / OpenGL / Vulkan): smoother than the screen capture"),
			     [this]() { AddDevice("game", TR("Inputs", "Game")); });
		item("title", TR("Inputs", "Title"), TR("Inputs", "A title with transparency: lower third, name plate, caption, «LIVE» bug, clock — "
							       "templates, fonts, colours, box, in / out animation"),
		     [this]() { AddTitle("title"); });
		item("timer", TR("Inputs", "Timer"), TR("Inputs", "A countdown (to a duration or to a time of day), stopwatch or clock as a title; "
							       "«at zero» and «N seconds left» run triggers"),
		     [this]() { AddTitle("timer"); });
		item("audio", TR("Inputs", "Audio file"), TR("Inputs", "An audio file (mp3, wav, flac, aac, m4a): music or a jingle. On air it plays from the start; "
								   "a trigger or the command media/play plays it off air (its sound live in its buses)"),
		     [this]() { AddAudioDialog(); });
		item("mic", TR("Inputs", "Microphone"), TR("Inputs", "Microphone or sound card line input (sound only)"),
		     [this]() { AddDevice("mic", TR("Inputs", "Microphone")); });

		/* the buttons of the strip at the bottom of the window (main.cpp places them) */
		mixerBtn_ = new QPushButton(TR("Inputs", "Mixer"), this);
		mixerBtn_->setObjectName("mixerToggle");
		mixerBtn_->setCheckable(true);
		mixerBtn_->setToolTip(TR("Inputs", "Mixer panel on the right: master, buses A/B, channels of all inputs with sound"));
		connect(mixerBtn_, &QPushButton::toggled, this, [this](bool on) {
			if (onMixerToggled)
				onMixerToggled(on);
		});
		layersBtn_ = new QPushButton(TR("Inputs", "Layers"), this);
		layersBtn_->setToolTip(TR("Inputs", "Layers of the input in Preview: other inputs over its picture (graphics, titles, PNG / MOV with alpha, browser)"));
		connect(layersBtn_, &QPushButton::clicked, this, [this]() { OpenLayers(std::max(0, sw_->Preview())); });
		colorBtn_ = new QPushButton(TR("Inputs", "Colour"), this);
		colorBtn_->setToolTip(TR("Inputs", "Colour correction of the input in Preview: wheels, curves, LUT, scopes"));
		connect(colorBtn_, &QPushButton::clicked, this, [this]() { OpenColor(std::max(0, sw_->Preview())); });
		/* over the PROGRAM monitor (main.cpp places them): «● Запись» and «● Эфир ▾» */
		recordBtn_ = new appstreams::StateButton(TR("Inputs", "● Record"), this);
		recordBtn_->setObjectName("record");
		recordBtn_->setCheckable(true);
		recordTip_ = TR("Inputs", "Program recording. Codec, folder, tracks: File → Settings → Recording.\nRight click — sound tracks, folder and recording settings.");
		recordBtn_->setToolTip(recordTip_);
		recordBtn_->setContextMenuPolicy(Qt::CustomContextMenu);
		connect(recordBtn_, &QPushButton::toggled, this, [this](bool on) { ToggleRecord(on); });
		connect(recordBtn_, &QPushButton::customContextMenuRequested, this, [this]() { RecordMenu(); });
		streams_ = new appstreams::StreamControl(this); /* «● Эфир» and its «▾» (streams.hpp) */

		tabs_ = new ColorTabBar(this);
		tabs_->setObjectName("inputTabs");
		tabs_->setExpanding(false);
		tabs_->setDrawBase(false);
		tabs_->setContextMenuPolicy(Qt::CustomContextMenu);
		tabs_->setToolTip(TR("Inputs", "Right click — new tab, rename, colour, delete. Drag an input's tile onto a tab — it goes into that tab"));
		connect(tabs_, &QTabBar::currentChanged, this, [this](int) {
			if (restoringTabs_)
				return;
			proj::Store().setValue("inputs/currentTab", CurrentTab());
			RebuildTiles();
		});
		connect(tabs_, &QTabBar::customContextMenuRequested, this,
			[this](const QPoint &p) { TabMenu(tabs_->tabAt(p)); });
		/* the tabs row: on its right a small icon «Звук на плитках» (a speaker, no caption) */
		auto *tabsRow = new QHBoxLayout();
		tabsRow->setContentsMargins(0, 0, 0, 0);
		tabsRow->setSpacing(6);
		tabsRow->addWidget(tabs_, 1);
		tileSoundBtn_ = new QPushButton(this);
		tileSoundBtn_->setObjectName("tileSoundIcon");
		tileSoundBtn_->setIcon(glyphs::IconOnOff(glyphs::G::Speaker, QColor("#8a8f97"), QColor("#ffffff")));
		tileSoundBtn_->setIconSize(QSize(16, 16));
		tileSoundBtn_->setCheckable(true);
		tileSoundBtn_->setChecked(QSettings().value("mixer/tileSound", true).toBool());
		tileSoundBtn_->setToolTip(TR("Inputs", "Sound on tiles: show or hide the level and fader on the input tiles"));
		tileSoundBtn_->setAccessibleName(TR("Inputs", "Sound on tiles"));
		connect(tileSoundBtn_, &QPushButton::toggled, this, [this](bool on) {
			QSettings().setValue("mixer/tileSound", on);
			for (InputTile *t : tiles_)
				t->ShowSound(on);
		});
		tabsRow->addWidget(tileSoundBtn_, 0, Qt::AlignVCenter);
		root->addLayout(tabsRow);

		auto *scroll = new QScrollArea(this);
		scroll->setWidgetResizable(true);
		scroll->setFrameShape(QFrame::NoFrame);
		/* a window of its own: the tile pictures (native displays) are clipped to the tiles area by
		 * Windows itself, a tile scrolled half out never draws over the buttons below */
		scroll->viewport()->setAttribute(Qt::WA_NativeWindow);
		scroll_ = scroll;
		scroll->setMinimumHeight(60); /* at least a strip of tiles; a short window takes it from here */
		host_ = new QWidget(scroll);
		host_->setObjectName("tilesHost");
		grid_ = new QGridLayout(host_);
		grid_->setContentsMargins(0, 0, 0, 0);
		grid_->setSpacing(6);
		grid_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
		scroll->setWidget(host_);
		root->addWidget(scroll, 1);

		RestoreTabs();
		RestoreInputs();
		RestoreBusSends();
		/* stingers of the project: decoded in the background, the buttons show «loading…» */
		transui::StingerLoader::Get().SetSwitcher(sw_);
		transui::StingerLoader::Get().LoadAll();
		/* Zoom: triggers of the participants' events, mix-minus of the return bus, inputs from the window */
		zoomui::Hooks zh;
		zh.sw = sw_;
		zh.mixMinus = [this](int bus) {
			/* the meeting does not hear itself: its inputs leave the bus it gets; Мастер (the program)
			 * keeps them - the return is Мастер minus the Zoom inputs, computed by the router */
			std::vector<obs_source_t *> zoom;
			for (int i = 0; i < (int)inputs_.size(); i++)
				if (inputs_[i].type == "zoom") {
					zoom.push_back(inputs_[i].source);
					if (bus > 0)
						SetRoute(i, bus, false);
				}
			sw_->Audio().SetSinkMinus(myobs::kZoomSinkId, zoom);
			RebuildTiles();
		};
		zh.addInput = [this](const QString &participant) { AddZoom(participant); };
		zoomui::Init(zh);
		zoomui::ApplyReturn(sw_);
		/* what a call's return picture draws (graphics thread): a new reference or nothing */
		myobs::Calls::Get().SetFeedResolver([this, sw = sw_](myobs::ReturnVideo kind, obs_source_t *input, int screen) -> obs_source_t * {
			switch (kind) {
			case myobs::ReturnVideo::Program:
				return obs_get_output_source(0);
			case myobs::ReturnVideo::Clean:
				return obs_source_get_ref(sw->CleanProgram());
			case myobs::ReturnVideo::Preview:
				return sw->InputSceneRef(sw->Preview());
			case myobs::ReturnVideo::Multiview:
				return mvui::Source() ? obs_source_get_ref(mvui::Source()) : nullptr;
			case myobs::ReturnVideo::Input:
				for (int i = 0; input && i < sw->InputCount(); i++)
					if (sw->InputSource(i) == input)
						return sw->InputSceneRef(i);
				return nullptr;
			case myobs::ReturnVideo::Screen: /* what the screen bus shows now (its own switching) */
				if (screens_ && screens_->Buses())
					if (obs_source_t *b = screens_->Buses()->Source(screen))
						return obs_source_get_ref(b);
				return nullptr;
			case myobs::ReturnVideo::None:
				break;
			}
			return nullptr;
		});
		/* trigger «Send to the guest» (engine thread, already applied): kept in the project */
		sw_->SetGuestHandler([this](int callIndex, const myobs::TriggerAction &a) {
			QMetaObject::invokeMethod(this, [this, callIndex, a]() { GuestFeedApplied(callIndex, a); },
						  Qt::QueuedConnection);
		});
		/* trigger «Маршрут звука»: the engine changed a route; the tile, the mixer and the save follow */
		sw_->SetRouteHandler([this](int index, int bus, bool on) {
			QMetaObject::invokeMethod(this, [this, index, bus, on]() {
				if (index < 0 || index >= (int)inputs_.size())
					return;
				inputs_[index].routes = on ? (inputs_[index].routes | (1u << bus)) : (inputs_[index].routes & ~(1u << bus));
				ScheduleSave();
			}, Qt::QueuedConnection);
		});
		screens_ = std::make_unique<ScreenOutputs>(sw_, [this]() {
			QStringList n;
			for (const Input &in : inputs_)
				n << in.name;
			return n;
		});
		screens_->Restore();
		screens_->RestoreBuses();
		screenStrip_ = new screensui::Strip(screens_.get(), sw_, this); /* «Экраны ▴» of the strip at the bottom (main.cpp) */
		overlaysui::LoadSettings(sw_); /* channel transitions and contents (nothing comes on air) */
		takeui::LoadDefault(sw_);
		transui::LoadMergeSettings(sw_);
		/* trigger «Экран: показать» comes from the engine thread */
		sw_->SetScreenHandler([this](const std::string &screen, int index) {
			const QString id = QString::fromStdString(screen);
			QMetaObject::invokeMethod(this, [this, id, index]() { screens_->Set(id, ScreenOutputs::Kind::Input, index); },
						  Qt::QueuedConnection);
		});
		/* trigger action «Команда» (engine thread, after the tick): run on this thread like a hot key */
		sw_->SetCommandHandler([this](const std::string &line, uint64_t) {
			QMetaObject::invokeMethod(this, [line]() {
				if (!myobs::Commands().RunLine(line))
					blog(LOG_INFO, "trigger command refused: %s", line.c_str());
			}, Qt::QueuedConnection);
		});
		/* trigger «Запись» (engine thread): through the same commands as the buttons */
		sw_->SetRecordHandler([this](myobs::TriggerAction::RecordOp op, int index) {
			QMetaObject::invokeMethod(
				this,
				[op, index]() {
					using Op = myobs::TriggerAction::RecordOp;
					if (op == Op::ProgramStart)
						myobs::Commands().Run("record/start");
					else if (op == Op::ProgramStop)
						myobs::Commands().Run("record/stop");
					else
						myobs::Commands().Run("record/input", {index + 1, op == Op::InputStart ? 1 : 0});
				},
				Qt::QueuedConnection);
		});
		RebuildTiles();
	}

	~InputsPanel() override
	{
		sw_->SetScreenHandler(nullptr);
		sw_->SetRecordHandler(nullptr);
		sw_->SetGuestHandler(nullptr);
		sw_->SetRouteHandler(nullptr);
		sw_->SetCommandHandler(nullptr);
		transui::StingerLoader::Get().SetSwitcher(nullptr);
		myobs::Calls::Get().SetFeedResolver(nullptr);
		/* closing during a show: every file is finished before the engine goes (this waits) */
		inputRec_.clear(); /* per-input recordings: files closed */
		recorder_->Stop();
		for (QThread *t : stoppers_) { /* recordings stopped a moment ago: their files finish */
			t->wait();
			delete t; /* its connection (holding the recorder) goes with it */
		}
		stoppers_.clear();
		/* calls: return feeds stop, their sinks leave the router while both still exist */
		for (Input &in : inputs_)
			myobs::Calls::Get().Detach(in.source);
		delete dragGhost_; /* a window of its own */
		dragGhost_ = nullptr;
		screenStrip_ = nullptr;
		screens_.reset();
		for (InputTile *t : tiles_)
			delete t;
		tiles_.clear();
		Thumbs::Get().SetScenes({});
	}

	/* Window timer, 25 Hz: tile colours, meters, switch status. */
	void Refresh()
	{
		RefreshCalls();
		CheckGlobalEvents();
		const int program = sw_->Program(), preview = sw_->Preview();
		for (Input &in : inputs_)
			if (in.audio)
				in.audio->Poll(); /* once per tick: the tiles and the mixer show the same peaks */
		overlayBar_->Refresh();
		if (screenStrip_)
			screenStrip_->Refresh();
		int ovInput[myobs::kOverlayChannels], ovPreview[myobs::kOverlayChannels];
		bool ovOn[myobs::kOverlayChannels];
		for (int ch = 0; ch < myobs::kOverlayChannels; ch++) {
			ovInput[ch] = sw_->OverlayInput(ch);
			ovOn[ch] = sw_->OverlayOnAir(ch);
			ovPreview[ch] = sw_->OverlayPreviewInput(ch);
		}
		const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
		const auto refs = InputRefs();
		refreshN_++;
		for (size_t t = 0; t < tiles_.size(); t++) {
			const int i = tileInput_[t];
			InputTile *tile = tiles_[t];
			tile->SetState(i == program, i == preview);
			const Input &in = inputs_[i];
			for (int ch = 0; ch < myobs::kOverlayChannels; ch++)
				tile->SetOverlay(ch, ovInput[ch] == i, ovOn[ch], ovPreview[ch] == i);
			{
				auto it = inputRec_.find(in.source.Get());
				const bool rec = it != inputRec_.end() && it->second.rec->Active();
				tile->SetRecording(rec, rec ? Clock((nowMs - it->second.start) / 1000) : QString(),
						   savingInputs_.count(in.source.Get()) != 0);
			}
			{ /* ⚡N: the list in the tooltip, made again when the number changes or once a second */
				const std::vector<myobs::Trigger> trig = sw_->Triggers(i);
				const int count = triggersui::ActionCount(trig);
				if (count != tile->TriggerCount() || refreshN_ % 25 == 0)
					tile->SetTriggers(count, count ? triggersui::Tooltip(trig, refs) : QString());
			}
			if (in.type == "audio")
				tile->SetClipInfo(QString(), false, 1, sw_->PlayingOffAir(i));
			if (in.type == "pdf") {
				SlidesTick(in);
				const pdfui::Info pi = pdfui::Get(in.source);
				tile->SetPdf(pi.page, pi.count, SlidesState(in, pi));
			}
			tile->SetScreens(screens_ && screens_->Buses() ? screens_->Buses()->ScreensOf(i) : 0,
					 screens_ && screens_->Buses() ? screens_->Buses()->ShownMask() : ~0u);
			if (in.type == "clip") {
				const myobs::clip::Info ci = myobs::clip::Get(in.source);
				if (ci.ok) {
					OBSDataAutoRelease cs = obs_source_get_settings(in.source);
					const QString mode = ci.mode == myobs::clip::PingPong ? "pingpong"
							     : ci.mode == myobs::clip::Reverse ? (ci.loop ? "reverseloop" : "reverse")
							     : ci.loop ? "loop" : "once";
					tile->SetClipInfo(mode, ci.in > 0 || ci.out >= 0, (int)obs_data_get_int(cs, "offair"), sw_->PlayingOffAir(i));
					const long long a = ci.InFrame(), b = ci.OutFrame();
					const double span = (double)std::max(1LL, b - a);
					const double frac = ci.mode == myobs::clip::Reverse ? (b - ci.frame) / span : (ci.frame - a) / span;
					const double rem = ci.Remaining();
					tile->SetClipTime(frac, clipsui::Left(rem, ci.fps), rem < 10.0 && !ci.ended && ci.WillEnd());
				}
			}
			if (!tile->Meter() || !in.audio)
				continue;
			const bool muted = obs_source_muted(in.source);
			tile->Meter()->SetLevels2(in.audio->PreDb(0), in.audio->PreDb(1), in.audio->Db(0), in.audio->Db(1));
			tile->Meter()->SetDim(muted);
			if (tile->AudioOn()->isChecked() != !muted) {
				const QSignalBlocker block(tile->AudioOn());
				tile->AudioOn()->setChecked(!muted);
			}
			tile->Fader()->SetDb(audioui::DbFromLin(obs_source_get_volume(in.source)));
			tile->Fader()->SetAccent(muted ? QColor("#e0312b") : QColor());
			for (int b = 0; b < tile->BusCount(); b++)
				if (tile->Cube(b)->isChecked() != (((in.routes >> b) & 1u) != 0)) {
					const QSignalBlocker block(tile->Cube(b));
					tile->Cube(b)->setChecked((in.routes >> b) & 1u);
				}
			if (tile->Automix()->isChecked() != in.automix) {
				const QSignalBlocker block(tile->Automix());
				tile->Automix()->setChecked(in.automix);
			}
		}
		/* one word; recording: CUT's red and the time small beside it; the file being finished: «saving…» */
		if (recorder_->Active())
			recordBtn_->SetState("on", Clock((nowMs - recordStart_) / 1000));
		else if (savingProgram_ > 0)
			recordBtn_->SetState("on", TR("Inputs", "saving…"));
		else
			recordBtn_->SetState("", QString());
		{
			const QString tip = recorder_->Active() ? TR("Inputs", "Recording: %1").arg(Clock((nowMs - recordStart_) / 1000)) + "\n" + recordTip_
					    : savingProgram_ > 0    ? TR("Inputs", "● Saving…") + "\n" + recordTip_
								    : recordTip_;
			if (recordBtn_->toolTip() != tip)
				recordBtn_->setToolTip(tip);
		}
		const size_t pending = sw_->PendingRequests();
		status_->setText(sw_->Transitioning() ? TR("Inputs", "transition…") : pending ? TR("Inputs", "queued: %1").arg(pending) : "");
		PlaceStatus();
	}

	/* the switching status right after «To air by default» (on its row, between it and the cubes) */
	void PlaceStatus()
	{
		if (!status_ || !takeBar_)
			return;
		const bool show = !status_->text().isEmpty();
		if (show) {
			const QRect t = takeBar_->geometry();
			status_->adjustSize();
			const QPoint at(t.right() + 12, t.center().y() - status_->height() / 2);
			if (status_->pos() != at)
				status_->move(at);
			status_->raise();
		}
		if (status_->isVisible() != show)
			status_->setVisible(show);
	}

	static QString Clock(qint64 sec)
	{
		return QString("%1:%2:%3")
			.arg(sec / 3600, 2, 10, QChar('0'))
			.arg(sec / 60 % 60, 2, 10, QChar('0'))
			.arg(sec % 60, 2, 10, QChar('0'));
	}

	/* per-input recording (● REC on a tile, command «record/input») */
	bool InputRecording(int i) const
	{
		if (i < 0 || i >= (int)inputs_.size())
			return false;
		auto it = inputRec_.find(inputs_[i].source.Get());
		return it != inputRec_.end() && it->second.rec->Active();
	}
	bool SetInputRecording(int i, bool on)
	{
		if (i < 0 || i >= (int)inputs_.size())
			return false;
		obs_source_t *src = inputs_[i].source;
		if (!on) {
			StopInputRecording(src);
			Refresh();
			return true;
		}
		if (InputRecording(i))
			return true;
		myobs::RecordSettings rs = appcfg::LoadRecord(); /* codec, bitrate, container as the program recording */
		const QFileInfo fi(QString::fromStdString(rs.path));
		QString name = inputs_[i].name;
		for (const QChar c : QString("<>:\"/\\|?*"))
			name.replace(c, '_');
		const QString base = fi.absolutePath() + "/" + fi.completeBaseName() + "_" + name;
		QString path = base + "." + fi.suffix();
		for (int n = 2; QFileInfo::exists(path); n++)
			path = base + QString("_%1.").arg(n) + fi.suffix();
		rs.path = QDir::toNativeSeparators(path).toStdString();
		auto rec = std::make_shared<myobs::InputRecorder>(sw_->Audio());
		if (!rec->Start(sw_->InputScene(i), src, rs)) {
			QMessageBox::warning(this, "MyOBS", TR("Inputs", "Recording of input «%1» did not start: %2")
								    .arg(inputs_[i].name, i18n::TrCore(rec->Error())));
			return false;
		}
		inputRec_[src] = {std::move(rec), QDateTime::currentMSecsSinceEpoch()};
		Refresh();
		return true;
	}

	/* «Слои» and «Цвет» windows (one of each, they switch between inputs) */
	void OpenLayers(int index)
	{
		if (index < 0 || index >= (int)inputs_.size())
			return;
		if (!layersWin_) {
			layersWin_ = new layersui::LayersWindow(sw_, [this]() { ScheduleSave(); }, window());
			layersWin_->studioChanged = [this]() { QMetaObject::invokeMethod(this, [this]() { RebuildTiles(); }, Qt::QueuedConnection); };
		}
		layersWin_->Open(index);
	}
	void OpenColor(int index)
	{
		if (index < 0 || index >= (int)inputs_.size())
			return;
		if (!colorWin_)
			colorWin_ = new colorui::ColorPanel(sw_, [this]() { ScheduleSave(); }, window());
		colorWin_->Open(index);
	}
	QWidget *LayersWin() const { return layersWin_; }
	QWidget *ColorWin() const { return colorWin_; }
	/* «Кей» window (one, it switches between inputs) */
	void OpenKey(int index)
	{
		if (index < 0 || index >= (int)inputs_.size())
			return;
		if (!keyui::KeyWindow::Instance())
			new keyui::KeyWindow(sw_, [this]() { ScheduleSave(); }, window());
		keyui::KeyWindow::Instance()->Open(index);
	}
	/* «Лицо» window (one, it switches between inputs) */
	void OpenFace(int index)
	{
		if (index < 0 || index >= (int)inputs_.size())
			return;
		if (!faceui::FaceWindow::Instance())
			new faceui::FaceWindow(sw_, [this]() { ScheduleSave(); }, window());
		faceui::FaceWindow::Instance()->Open(index);
	}

	void OpenTriggers(int index)
	{
		if (index >= 0 && index < (int)inputs_.size())
			EditTriggers(index);
	}

	void OpenProperties(int index)
	{
		if (index >= 0 && index < (int)inputs_.size())
			Properties(index);
	}

	/* titles: «Изменить текст»; the editor at its «Таймер» tab */
	void OpenTitleText(int index) { EditTitleText(index); }
	void OpenTimerProperties(int index) { OpenTitleTab(index, 3); }
	void OpenTitleTab(int index, int tab)
	{
		if (index < 0 || index >= (int)inputs_.size() || !myobs::IsTitle(inputs_[index].source))
			return;
		titlesui::TitleEditor d(inputs_[index].source, TR("Inputs", "Properties — %1").arg(inputs_[index].name), this);
		d.ShowTab(tab);
		if (d.exec() == QDialog::Accepted)
			SaveInputs();
	}

	/* command «browser/interact»: the window to work with the page; false if the input is not a browser */
	bool InteractBrowserInput(int index)
	{
		if (index < 0 || index >= (int)inputs_.size() || inputs_[index].type != "browser")
			return false;
		return browserui::Open(inputs_[index].source, inputs_[index].name, window()) != nullptr;
	}

	/* the browser source of an input (nullptr: not a browser) - the PREVIEW monitor's Ctrl + mouse */
	obs_source_t *BrowserSource(int index) const
	{
		if (index < 0 || index >= (int)inputs_.size() || inputs_[index].type != "browser")
			return nullptr;
		return inputs_[index].source;
	}

	/* command «browser/refresh»: false if the input is not a browser */
	bool RefreshBrowserInput(int index)
	{
		if (index < 0 || index >= (int)inputs_.size() || inputs_[index].type != "browser")
			return false;
		RefreshBrowser(index);
		return true;
	}
	transui::TransitionBar *TransitionBar() const { return transBar_; }

	/* menu and hot keys (settings.hpp) */
	void ToggleRecording() { recordBtn_->toggle(); }
	bool Recording() const { return recorder_->Active(); }
	/* a stopped recording whose file is still being finished (in the background) */
	bool RecordingSaving() const { return savingProgram_ > 0 || !savingInputs_.empty(); }
	/* the mixer's number of buses changed: the tiles get their bus buttons anew */
	void BusesChanged()
	{
		QMetaObject::invokeMethod(this, [this]() { RebuildTiles(); }, Qt::QueuedConnection);
	}
	void ScreensOff() { screens_->AllOff(); }
	ScreenOutputs *Screens() { return screens_.get(); }
	screensui::Strip *ScreenStrip() { return screenStrip_; }
	/* the buttons main.cpp places: the strip at the bottom and the corner over PROGRAM */
	QPushButton *AddSourcesButton() const { return addSources_; }
	QPushButton *LayersButton() const { return layersBtn_; }
	QPushButton *ColorButton() const { return colorBtn_; }
	QPushButton *TileSoundButton() const { return tileSoundBtn_; }
	appstreams::StateButton *RecordButton() const { return recordBtn_; }
	overlaysui::OverlayBar *Overlays() const { return overlayBar_; }

	/* «+ Источники ▴»: one column, opened upwards from the button (downwards when there is no room above) */
	QMenu *BuildAddMenu(QWidget *parent)
	{
		auto *menu = new QMenu(parent);
		menu->setObjectName("addSourcesMenu");
		menu->setToolTipsVisible(true);
		for (const AddItem &it : addItems_) {
			QAction *a = menu->addAction(it.text);
			a->setData(it.type);
			if (!it.tip.isEmpty())
				a->setToolTip(it.tip);
			connect(a, &QAction::triggered, this, [run = it.run]() { run(); });
		}
		return menu;
	}
	void OpenAddMenu()
	{
		QMenu *menu = BuildAddMenu(this);
		menu->setAttribute(Qt::WA_DeleteOnClose);
		const QSize sz = menu->sizeHint();
		const QPoint top = addSources_->mapToGlobal(QPoint(0, 0));
		QScreen *screen = addSources_->screen();
		const bool above = !screen || top.y() - sz.height() >= screen->availableGeometry().top();
		menu->popup(above ? top - QPoint(0, sz.height()) : addSources_->mapToGlobal(QPoint(0, addSources_->height())));
	}
	/* demo: the files the «+ Источники» items take instead of asking (no file dialog of Windows to close) */
	std::function<QStringList(const QString &type)> demoFiles;
	/* demo: an input added by the menu check goes again */
	void DemoRemove(int index)
	{
		if (index >= 0 && index < (int)inputs_.size())
			Remove(index);
	}
	/* «Аналитика»: the recorder and the type of an input («Камера», «Клип», ...) */
	const myobs::Recorder &RecorderState() const { return *recorder_; }
	QString InputType(int i) const { return i >= 0 && i < (int)inputs_.size() ? inputs_[i].type : QString(); }
	/* the project file takes the latest state (fader positions, ...) before it is saved */
	void SaveState()
	{
		SaveTabs();
		SaveInputs();
	}
	std::function<void()> onRecordSettings;
	appstreams::StreamControl *Streams() const { return streams_; }

	/* Demo / screenshots: tile thumbnail widgets with their scenes; select a tab by name. */
	std::vector<std::pair<QWidget *, obs_source_t *>> ThumbTargets() const
	{
		std::vector<std::pair<QWidget *, obs_source_t *>> out;
		for (InputTile *t : tiles_)
			out.push_back({t->Thumb(), t->Scene()});
		return out;
	}
	/* by name or by number (0 = «Все») */
	bool SelectTab(const QString &name)
	{
		bool isNumber = false;
		const int n = name.toInt(&isNumber);
		for (int i = 0; i < tabs_->count(); i++)
			if (tabs_->tabText(i) == name || (isNumber && i == n)) {
				tabs_->setCurrentIndex(i);
				return true;
			}
		return false;
	}

	/* ---- the mixer panel (mixer.hpp) works on the inputs through these ---- */
	struct SoundChannel {
		int index;
		QString name, type;
		obs_source_t *source;
		InputAudio *audio;
		uint32_t routes;
		bool automix;
	};
	std::vector<SoundChannel> SoundChannels() const
	{
		std::vector<SoundChannel> out;
		for (int i = 0; i < (int)inputs_.size(); i++)
			if (inputs_[i].audio)
				out.push_back({i, inputs_[i].name, inputs_[i].type, inputs_[i].source, inputs_[i].audio.get(),
					       inputs_[i].routes, inputs_[i].automix});
		return out;
	}
	static QString TypeName(const QString &type) { return TypeTitle(type); }
	void SetInputRoute(int i, int bus, bool on)
	{
		if (i >= 0 && i < (int)inputs_.size())
			SetRoute(i, bus, on);
	}
	bool InputRoute(int i, int bus) const
	{
		return i >= 0 && i < (int)inputs_.size() && bus >= 0 && bus < myobs::kMaxBuses && ((inputs_[i].routes >> bus) & 1u);
	}
	/* «Автомикс» (vMix «Auto mixing»): the input's sound follows its picture on air */
	bool InputAutomix(int i) const { return i >= 0 && i < (int)inputs_.size() && inputs_[i].automix; }
	void SetInputAutomix(int i, bool on)
	{
		if (i < 0 || i >= (int)inputs_.size())
			return;
		inputs_[i].automix = on;
		sw_->SetAudioAutomix(i, on);
		SaveInputs();
	}
	/* volume / mute changed: saved a moment later (a wheel or a drag gives many changes) */
	void ScheduleSave()
	{
		if (!saveTimer_) {
			saveTimer_ = new QTimer(this);
			saveTimer_->setSingleShot(true);
			saveTimer_->setInterval(400);
			connect(saveTimer_, &QTimer::timeout, this, [this]() { SaveInputs(); });
		}
		saveTimer_->start();
	}
	void OpenRouting() { MixerDialog(); }
	void EnsureDevice(const QString &id) { EnsureSink(id); }
	void SetBusDeviceSend(int bus, const QString &id, bool on) { SetBusDevice(bus, id, on); }
	bool BusDeviceSend(int bus, const QString &id) const { return ((uint32_t)BusSends()[id].toInt(0) >> bus) & 1u; }
	void SetMixerButton(bool on)
	{
		const QSignalBlocker block(mixerBtn_);
		mixerBtn_->setChecked(on);
	}
	QWidget *MixerButton() const { return mixerBtn_; }
	std::function<void(bool)> onMixerToggled;
	std::function<void()> onInputsChanged; /* inputs added / removed / renamed */

	/* demo: an input with its own source type */
	/* the crash test (stress.hpp): an input added like the operator adds one; true when it is there */
	bool AddStressInput(const QString &type, const QString &name, obs_data_t *settings, const QString &sourceId)
	{
		return Add(type, name, settings, QString(), 1.0, 0x1, false, true, {}, sourceId);
	}

	/* an SRT input made elsewhere (Settings → «Бондинг»: the stream of the bonding server), on the current tab */
	bool AddSrtInput(const QString &name, obs_data_t *settings)
	{
		return Add("srt", name, settings, CurrentTab(), 1.0, 0x1, true, true);
	}

	void AddDemoInput(const QString &type, const QString &name, const QString &sourceId, obs_data_t *settings, bool automix)
	{
		Add(type, name, settings, QString(), 1.0, 0x1, automix, true, {}, sourceId);
	}

	/* demo check of Settings → Project «Вписывание по умолчанию»: a new input gets it, a restored one keeps its own;
	 * the input is taken away again. Returns the new input's «Картинка в кадре». */
	QString DemoDefaultFit(const QString &fit)
	{
		const QString was = appcfg::DefaultFit();
		appcfg::SetDefaultFit(fit);
		OBSDataAutoRelease s = obs_data_create();
		QString got;
		if (Add("color", "Default fit test", s, QString(), 1.0, 0x1, false, true)) {
			const int index = (int)inputs_.size() - 1;
			OBSDataAutoRelease now = obs_source_get_settings(inputs_[index].source);
			got = QString::fromUtf8(obs_data_get_string(now, myobs::Switcher::kFitKey));
			Remove(index);
		}
		appcfg::SetDefaultFit(was);
		return got;
	}

	/* Window timer, 2 Hz: keep tile displays bound to their windows. */
	void SyncDisplays(bool visible)
	{
		for (InputTile *t : tiles_)
			t->Sync(visible);
	}

protected:
	void resizeEvent(QResizeEvent *e) override
	{
		QWidget::resizeEvent(e);
		if (Columns() != columns_)
			RebuildTiles();
	}

private:
	struct Input {
		QString type; // clip | image | color
		QString name;
		QString tab; // empty = no tab
		uint32_t routes = 0x1; // buses: bit 0 = Мастер-стрим, A, B (new inputs: Мастер-стрим only)
		QStringList devices;   // audio devices this input is sent to
		bool automix = true;   // «Автомикс»: the sound follows the picture (saved as "automix"; older "afv")
		OBSSourceAutoRelease source;
		std::unique_ptr<InputAudio> audio;
		QString sourceId; // a source type other than the type's own (demo)
	};
	struct Tab {
		QString name;
		QColor color;
	};

	static QString TypeTitle(const QString &type)
	{
		return type == "clip"       ? TR("Inputs", "Clip")
		       : type == "blank"    ? TR("Inputs", "Blank")
		       : type == "studio"   ? TR("Inputs", "3D studio")
		       : type == "image"    ? TR("Inputs", "Image")
		       : type == "pdf"      ? QString("PDF")
		       : type == "color"    ? TR("Inputs", "Colour")
		       : type == "camera"   ? TR("Inputs", "Camera")
		       : type == "decklink" ? "DeckLink"
		       : type == "ndi"      ? "NDI"
		       : type == "srt"      ? "SRT"
		       : type == "url"      ? "URL"
		       : type == "call"     ? TR("Inputs", "Call")
		       : type == "zoom"     ? QString("Zoom")
		       : type == "mic"      ? TR("Inputs", "Microphone")
		       : type == "browser"  ? TR("Inputs", "Browser")
		       : type == "screen"   ? TR("Inputs", "Screen capture")
		       : type == "window"   ? TR("Inputs", "Window capture")
		       : type == "game"     ? TR("Inputs", "Game capture")
		       : type == "title"    ? TR("Inputs", "Title")
		       : type == "audio"    ? TR("Inputs", "Audio file")
		       : type == "timer"    ? TR("Inputs", "Timer")
					    : type;
	}

	static const char *SourceId(const QString &type)
	{
		return type == "clip"       ? "myobs_clip"
		       : type == "blank" || type == "studio" ? myobs::kBlankSourceId
		       : type == "image"    ? "image_source"
		       : type == "pdf"      ? pdfui::kSourceId
		       : type == "color"    ? myobs::kColorSourceId
		       : type == "camera"   ? "dshow_input"
		       : type == "decklink" ? "decklink-input"
		       : type == "ndi"      ? "myobs_ndi"
		       : type == "srt" || type == "url" ? "myobs_net"
		       : type == "call"     ? "vdoninja_source"
		       : type == "zoom"     ? myobs::kZoomSourceId
		       : type == "mic"      ? "wasapi_input_capture"
		       : type == "browser"  ? "browser_source"
		       : type == "screen"   ? "monitor_capture"
		       : type == "window"   ? "window_capture"
		       : type == "game"     ? "game_capture"
		       : type == "audio"    ? myobs::clip::kAudioFileSourceId
		       : type == "title" || type == "timer" ? myobs::kTitleSourceId
					    : "color_source_v3";
	}

	int Columns() const { return std::max(1, (width() - 4 + 6) / (InputTile::TileW() + 6)); }

	QString CurrentTab() const
	{
		const int i = tabs_->currentIndex();
		return i <= 0 ? QString() : tabs_->tabText(i);
	}

	QColor TabColor(const QString &name) const
	{
		for (const Tab &t : tabList_)
			if (t.name == name)
				return t.color;
		return QColor();
	}

	bool Add(const QString &type, const QString &name, obs_data_t *settings, const QString &tab, double volume,
		 uint32_t routes, bool automix, bool save = true, const QStringList &devices = {}, const QString &sourceId = {})
	{
		const QByteArray id = sourceId.isEmpty() ? QByteArray(SourceId(type)) : sourceId.toUtf8();
		/* a NEW input: «Картинка в кадре» = the project's «Вписывание по умолчанию» (Settings → Project) */
		if (!restoring_ && settings && !obs_data_has_user_value(settings, myobs::Switcher::kFitKey))
			obs_data_set_string(settings, myobs::Switcher::kFitKey, appcfg::DefaultFit().toUtf8().constData());
		OBSSourceAutoRelease src = obs_source_create(id.constData(), name.toUtf8().constData(), settings, nullptr);
		if (!src) {
			QMessageBox::warning(this, "MyOBS", TR("Inputs", "Could not create input «%1».").arg(name));
			return false;
		}
		obs_source_set_volume(src, (float)volume);
		const bool hasAudio = myobs::SourceHasAudio(src);
		const int index = sw_->AddInput(src, name.toStdString());
		for (int b = 0; b < myobs::kMaxBuses; b++)
			sw_->SetAudioRoute(index, b, (routes >> b) & 1u);
		for (const QString &d : devices) {
			EnsureSink(d);
			sw_->Audio().SetInputToSink(sw_->InputSource(index), d.toStdString(), true);
		}
		sw_->SetAudioAutomix(index, automix);
		if (type == "zoom" && myobs::IsZoom(src)) { /* the bridge runs; the router has the «Zoom» return sink */
			myobs::ZoomAttachAudio(&sw_->Audio());
			zoomui::EnsureStarted();
		}
		if (type == "call" && myobs::Calls::IsCall(src)) { /* guest meter (ducking), return sink in the router */
			myobs::Calls::Get().Attach(src, &sw_->Audio());
			callsui::Apply(src, CallInputList());
		}
		Input in{type, name, tab, routes, devices, automix, std::move(src), nullptr, sourceId};
		if (hasAudio)
			in.audio = std::make_unique<InputAudio>(in.source, &sw_->Audio());
		inputs_.push_back(std::move(in));
		if (save) {
			RebuildTiles();
			SaveInputs();
		}
		return true;
	}

	void AddFiles(const QString &type, const QStringList &files)
	{
		for (const QString &f : files) {
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_string(s, "file", f.toUtf8().constData());
			Add(type, QFileInfo(f).completeBaseName(), s, CurrentTab(), 1.0, 0x1, true);
		}
	}

	void AddClipDialog()
	{
		const QStringList files = demoFiles ? demoFiles("clip") : QFileDialog::getOpenFileNames(
			this, TR("Inputs", "Clips"), QSettings().value("paths/clips").toString(),
			TR("Inputs", "Video (*.mp4 *.mov *.mkv *.avi *.mxf *.m4v *.ts *.mts *.webm);;All files (*.*)"));
		if (!files.isEmpty())
			QSettings().setValue("paths/clips", QFileInfo(files.first()).absolutePath());
		AddFiles("clip", files);
	}

	/* «+ Аудиофайл»: sound only (music, jingles); played by triggers / media/play also off air */
	void AddAudioDialog()
	{
		const QStringList files = demoFiles ? demoFiles("audio") : QFileDialog::getOpenFileNames(
			this, TR("Inputs", "Audio files"), QSettings().value("paths/audio").toString(),
			TR("Inputs", "Audio (%1);;All files (*.*)").arg(QString::fromLatin1(myobs::clip::kAudioFileFilter)));
		if (!files.isEmpty())
			QSettings().setValue("paths/audio", QFileInfo(files.first()).absolutePath());
		for (const QString &f : files) {
			OBSDataAutoRelease st = myobs::clip::AudioFileSettings(f.toUtf8().constData());
			Add("audio", QFileInfo(f).completeBaseName(), st, CurrentTab(), 1.0, 0x1, true);
		}
	}

	void AddImageDialog()
	{
		const QStringList files = demoFiles ? demoFiles("image") : QFileDialog::getOpenFileNames(
			this, TR("Inputs", "Images"), QSettings().value("paths/images").toString(),
			TR("Inputs", "Images (*.png *.jpg *.jpeg *.bmp *.tga *.gif *.webp);;All files (*.*)"));
		if (!files.isEmpty())
			QSettings().setValue("paths/images", QFileInfo(files.first()).absolutePath());
		AddFiles("image", files);
	}

public:
	/* what a dropped file becomes: "clip", "image", "audio", "pdf"; empty - not taken */
	static QString DropType(const QString &file)
	{
		const QString ext = QFileInfo(file).suffix().toLower();
		static const QStringList video = {"mp4", "mov", "mkv", "avi", "mxf", "m4v", "ts", "mts", "m2ts", "webm", "wmv", "flv", "mpg", "mpeg"};
		static const QStringList image = {"png", "jpg", "jpeg", "bmp", "tga", "gif", "webp", "psd", "jxr"};
		if (video.contains(ext))
			return "clip";
		if (image.contains(ext))
			return "image";
		if (ext == "pdf")
			return "pdf";
		if (myobs::slides::IsPresentation(file.toStdString()))
			return "slides";
		if (QString::fromLatin1(myobs::clip::kAudioFileFilter).split(' ').contains("*." + ext))
			return "audio";
		return {};
	}

	/* files dropped onto the window: each its own input of its kind, in the current tab; returns the index of
	 * the last one added (-1: none), the names of the files not taken in `skipped` */
	int AddDropped(const QStringList &files, QStringList *skipped = nullptr)
	{
		int last = -1;
		for (const QString &f : files) {
			const QString type = DropType(f);
			if (type.isEmpty() || !QFileInfo(f).isFile()) {
				if (skipped)
					*skipped << QFileInfo(f).fileName();
				continue;
			}
			if (type == "slides") {
				if (AddSlides(f))
					last = (int)inputs_.size() - 1;
				continue;
			}
			OBSDataAutoRelease st = type == "audio" ? myobs::clip::AudioFileSettings(f.toUtf8().constData()) : obs_data_create();
			if (type != "audio")
				obs_data_set_string(st, "file", f.toUtf8().constData());
			if (Add(type, QFileInfo(f).completeBaseName(), st, CurrentTab(), 1.0, 0x1, true))
				last = (int)inputs_.size() - 1;
		}
		return last;
	}

	/* ---- presentations (.pptx, .ppt, .odp …): a PDF input whose pages come from the presentation turned into a
	 * PDF by PowerPoint or LibreOffice (core/slides). Settings: "slides_source" the presentation,
	 * "slides_stamp" its change time the PDF was made from, "file" that PDF (kept in the program's data
	 * folder). The presentation saved again - the PDF is made again, the page stays. ---- */
	bool AddSlides(const QString &path)
	{
		if (!demoFiles && SlidesConverters().powerPoint == false && SlidesConverters().libreOffice.empty()) {
			QMessageBox box(QMessageBox::Information, "MyOBS",
					TR("Inputs", "To show a presentation MyOBS turns it into a PDF with PowerPoint or with the free LibreOffice, "
						     "and neither is on this computer.\n\nInstall LibreOffice, then add the presentation again. "
						     "Or save it as PDF yourself (in PowerPoint: File → Save As → PDF) and add the PDF."),
					QMessageBox::Close, this);
			QPushButton *get = box.addButton(TR("Inputs", "Download LibreOffice"), QMessageBox::AcceptRole);
			box.exec();
			if (box.clickedButton() == get)
				QDesktopServices::openUrl(QUrl("https://www.libreoffice.org/download/download-libreoffice/"));
			slidesConverters_.reset(); /* looked for again next time (installed meanwhile) */
			return false;
		}
		OBSDataAutoRelease st = obs_data_create();
		obs_data_set_string(st, "file", "");
		obs_data_set_string(st, "slides_source", path.toUtf8().constData());
		obs_data_set_int(st, "slides_stamp", 0);
		if (!Add("pdf", QFileInfo(path).completeBaseName(), st, CurrentTab(), 1.0, 0x1, true))
			return false;
		StartSlides(inputs_.back().source, path);
		return true;
	}

private:
	const myobs::slides::Converters &SlidesConverters()
	{
		if (!slidesConverters_)
			slidesConverters_ = myobs::slides::Find();
		return *slidesConverters_;
	}

	static QString SlidesCacheDir()
	{
		const QString d = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/slides";
		QDir().mkpath(d);
		return d;
	}

	/* the presentation into a PDF on a worker thread; the input gets it when it is made */
	void StartSlides(obs_source_t *src, const QString &presentation)
	{
		const QString key = QString::fromUtf8(obs_source_get_uuid(src));
		if (slidesBusy_.contains(key))
			return;
		slidesBusy_.insert(key);
		slidesError_.remove(key);
		const std::string in = presentation.toStdString();
		const std::string pdf = myobs::slides::CachedPdf(SlidesCacheDir().toStdString(), in);
		QPointer<InputsPanel> self(this);
		obs_weak_source_t *w = obs_source_get_weak_source(src); /* a reference for the thread, released on the way back */
		std::thread([self, w, in, pdf, key]() {
			myobs::slides::Result r;
			const int64_t stamp = myobs::slides::Stamp(in);
			if (os_file_exists(pdf.c_str()))
				r.ok = true; /* made before from this very version (the name holds its time) */
			else
				r = myobs::slides::Convert(in, pdf);
			blog(r.ok ? LOG_INFO : LOG_WARNING, "[MyOBS slides] %s → %s: %s (%s)", in.c_str(), pdf.c_str(), r.ok ? "ok" : "failed",
			     r.used == myobs::slides::Converter::PowerPoint ? "PowerPoint" : r.used == myobs::slides::Converter::LibreOffice ? "LibreOffice" : r.error.c_str());
			QMetaObject::invokeMethod(qApp, [self, w, r, pdf, stamp, key]() {
				OBSSourceAutoRelease s = obs_weak_source_get_source(w);
				obs_weak_source_release(w);
				if (!self)
					return;
				self->slidesBusy_.remove(key);
				if (!s)
					return;
				if (!r.ok) {
					self->slidesError_[key] = QString::fromStdString(r.error);
					return;
				}
				OBSDataAutoRelease st = obs_data_create();
				obs_data_set_string(st, "file", pdf.c_str());
				obs_data_set_int(st, "slides_stamp", stamp);
				obs_source_update(s, st);
			});
		}).detach();
	}

	/* every refresh of a presentation's tile (at most every 2 s): saved again, or its PDF gone (another
	 * computer, the data folder cleared) - made again */
	void SlidesTick(const Input &in)
	{
		OBSDataAutoRelease s = obs_source_get_settings(in.source);
		const QString src = QString::fromUtf8(obs_data_get_string(s, "slides_source"));
		if (src.isEmpty())
			return;
		const QString key = QString::fromUtf8(obs_source_get_uuid(in.source));
		qint64 &last = slidesChecked_[key];
		const qint64 now = QDateTime::currentMSecsSinceEpoch();
		if (now - last < 2000 || slidesBusy_.contains(key))
			return;
		last = now;
		const std::string pdf = obs_data_get_string(s, "file");
		const int64_t stamp = myobs::slides::Stamp(src.toStdString());
		if (stamp == 0)
			return; /* the presentation is not there: the PDF made before stays */
		if (pdf.empty() || !os_file_exists(pdf.c_str()) || stamp != obs_data_get_int(s, "slides_stamp")) {
			if (slidesError_.contains(key) && stamp == slidesErrorStamp_.value(key))
				return; /* failed on this version: not again until it changes */
			slidesErrorStamp_[key] = stamp;
			StartSlides(in.source, src);
		}
	}

	/* the tile's note for a presentation: converting, or why not */
	QString SlidesState(const Input &in, const pdfui::Info &pi) const
	{
		const QString key = QString::fromUtf8(obs_source_get_uuid(in.source));
		if (slidesBusy_.contains(key) && pi.count == 0)
			return "converting";
		if (slidesError_.contains(key) && pi.count == 0)
			return "slides:" + slidesError_.value(key);
		return QString::fromStdString(pi.error);
	}

	std::optional<myobs::slides::Converters> slidesConverters_;
	QSet<QString> slidesBusy_;
	QHash<QString, QString> slidesError_;
	QHash<QString, int64_t> slidesErrorStamp_;
	QHash<QString, qint64> slidesChecked_;

private:
	void AddPdfDialog()
	{
		const QStringList files = demoFiles ? demoFiles("pdf") : QFileDialog::getOpenFileNames(
			this, "PDF", QSettings().value("paths/pdf").toString(),
			TR("Inputs", "PDF and presentations (*.pdf *.pptx *.ppt *.pptm *.ppsx *.pps *.potx *.odp);;All files (*.*)"));
		if (!files.isEmpty())
			QSettings().setValue("paths/pdf", QFileInfo(files.first()).absolutePath());
		QStringList pdfs;
		for (const QString &f : files) {
			if (myobs::slides::IsPresentation(f.toStdString()))
				AddSlides(f);
			else
				pdfs << f;
		}
		AddFiles("pdf", pdfs);
	}

	/* «+ Цвет»: a colour input (the colour used last), then its window (colorinput_ui.hpp); Cancel on
	 * creation removes it again; OK names it by its colour */
	void AddColorDialog()
	{
		OBSDataAutoRelease s = obs_data_create();
		colorinputui::NewSettings(s);
		if (!Add("color", TR("Inputs", "Colour"), s, CurrentTab(), 1.0, 0x1, true, false))
			return;
		const int index = (int)inputs_.size() - 1;
		Input &in = inputs_[index];
		const QString name = colorinputui::AutoName(in.source);
		in.name = name;
		obs_source_set_name(in.source, name.toUtf8().constData());
		if (demoFiles) {
			RebuildTiles();
			SaveInputs();
			return;
		}
		colorinputui::ColorDialog d(in.source, TR("Inputs", "Properties — %1").arg(name), this);
		if (d.exec() == QDialog::Accepted) {
			Input &done = inputs_[index];
			done.name = colorinputui::AutoName(done.source);
			obs_source_set_name(done.source, done.name.toUtf8().constData());
			RebuildTiles();
			SaveInputs();
		} else if (sw_->RemoveInput(index)) {
			ClearTiles();
			inputs_.erase(inputs_.begin() + index);
			RebuildTiles();
			SaveInputs();
		}
	}

	/* Live device input: created, then its settings dialog; Cancel on creation removes it again. */
	/* «+ Титр» / «+ Таймер»: a title of the first template (a timer: the countdown), then its editor;
	 * Cancel on creation removes it again */
	void AddTitle(const QString &type)
	{
		int n = 1;
		for (const Input &in : inputs_)
			if (in.type == type)
				n++;
		OBSDataAutoRelease s = obs_data_create();
		if (type == "timer") {
			myobs::ApplyTitleTemplate(s, "countdown");
			obs_data_set_string(s, "title", "{timer}");
			obs_data_set_string(s, "subtitle", "");
		} else {
			myobs::ApplyTitleTemplate(s, "lower_modern");
			obs_data_set_string(s, "title", TR("Titles", "Name Surname").toUtf8().constData());
			obs_data_set_string(s, "subtitle", TR("Titles", "Position").toUtf8().constData());
		}
		const QString name = QString("%1 %2").arg(TypeTitle(type)).arg(n);
		if (!Add(type, name, s, CurrentTab(), 1.0, 0x1, true, false))
			return;
		const int index = (int)inputs_.size() - 1;
		titlesui::TitleEditor d(inputs_[index].source, TR("Inputs", "Properties — %1").arg(name), this);
		if (type == "timer")
			d.ShowTab(3);
		if (d.exec() == QDialog::Accepted) {
			RebuildTiles();
			SaveInputs();
		} else if (sw_->RemoveInput(index)) {
			ClearTiles();
			inputs_.erase(inputs_.begin() + index);
			RebuildTiles();
			SaveInputs();
		}
	}

	/* «Изменить текст» of a title (tile button, menu) */
	void EditTitleText(int index)
	{
		if (index < 0 || index >= (int)inputs_.size() || !myobs::IsTitle(inputs_[index].source))
			return;
		titlesui::QuickEdit(this, inputs_[index].source, inputs_[index].name);
		SaveInputs(); /* also after Cancel: «Применить» may have changed it */
	}

	void AddDevice(const QString &type, const QString &base)
	{
		if (!obs_source_get_display_name(SourceId(type))) {
			QMessageBox::warning(this, "MyOBS",
					     type == "decklink"
						     ? TR("Inputs", "DeckLink is unavailable: the Blackmagic Desktop Video driver is not installed.")
						     : TR("Inputs", "The module of input «%1» is not loaded.").arg(TypeTitle(type)));
			return;
		}
		int n = 1;
		for (const Input &in : inputs_)
			if (in.type == type)
				n++;
		OBSDataAutoRelease s = obs_data_create();
		if (type == "call") { /* a ready call: its own stream id, the guest only opens the link */
			obs_data_set_string(s, "stream_id", myobs::Calls::NewStreamId().c_str());
			obs_data_set_bool(s, "use_native_receiver", true); /* calls use their own receiver */
			/* what the guest gets back, chosen right away in the call's window: the program, Мастер minus him */
			obs_data_set_bool(s, "myobs_return_video", true);
			obs_data_set_int(s, "myobs_return_source", (int)myobs::ReturnVideo::Program);
			obs_data_set_int(s, "myobs_return_bus", 0);
			obs_data_set_bool(s, "myobs_return_minus", true);
		}
		if (type == "srt") { /* a listener on its own port: 9000, 9001, … (the sender calls in) */
			obs_data_set_string(s, "proto", "srt");
			obs_data_set_string(s, "mode", "listener");
			obs_data_set_int(s, "port", 8999 + n);
		}
		if (type == "url")
			obs_data_set_string(s, "proto", "url");
		if (type == "studio") /* two screens and a presenter, the blue set; layers 2 / 3 = the screens */
			obs_data_set_string(s, "studio", "two");
		if (type == "screen") { /* the main monitor with the pointer; the method Windows picks (DXGI / WGC) */
			obs_data_set_bool(s, "capture_cursor", true);
			obs_data_set_int(s, "method", 0);
		}
		if (type == "window")
			obs_data_set_bool(s, "cursor", true);
		if (type == "game") /* any full-screen game; a chosen window in the properties */
			obs_data_set_string(s, "capture_mode", "any_fullscreen");
		if (type == "browser") { /* the canvas size and rate, sound through the mixer, keeps running */
			obs_video_info ovi = {};
			obs_get_video_info(&ovi);
			obs_data_set_string(s, "url", "https://obsproject.com/browser-source");
			obs_data_set_int(s, "width", ovi.base_width ? ovi.base_width : 1920);
			obs_data_set_int(s, "height", ovi.base_height ? ovi.base_height : 1080);
			obs_data_set_bool(s, "fps_custom", true);
			obs_data_set_int(s, "fps", ovi.fps_den ? std::clamp((int)std::lround((double)ovi.fps_num / ovi.fps_den), 1, 60) : 30);
			obs_data_set_bool(s, "reroute_audio", true);
			obs_data_set_bool(s, "shutdown", false);
			obs_data_set_bool(s, "restart_when_active", false);
		}
		/* a microphone is live by itself (no picture to follow) */
		if (!Add(type, QString("%1 %2").arg(base).arg(n), s, CurrentTab(), 1.0, 0x1, type != "mic", false))
			return;
		const int index = (int)inputs_.size() - 1;
		PropertiesDialog d(inputs_[index].source, TR("Inputs", "Properties — %1").arg(inputs_[index].name), this,
				   PropsOptions(type));
		d.onFit = [this, index]() { sw_->ApplyFit(index); };
		if (type == "call")
			AddCallHeader(d, inputs_[index].source);
		if (type == "browser")
			AddBrowserHeader(d, index);
		if (d.exec() == QDialog::Accepted) {
			RefreshAudio(index);
			RebuildTiles();
			SaveInputs();
		} else if (sw_->RemoveInput(index)) {
			ClearTiles();
			myobs::Calls::Get().Detach(inputs_[index].source); /* no-op for other inputs */
			inputs_.erase(inputs_.begin() + index);
			RebuildTiles();
			SaveInputs();
		}
	}

	/* ---- Zoom: an input shows one participant (zoom_ui.hpp); the meeting is set in the Zoom window ---- */

public:
	/* the tiles area scrolls so that the tile of this input is in sight (the tile of the current tab) */
	void ScrollToInput(int index)
	{
		for (size_t t = 0; t < tiles_.size() && t < tileInput_.size(); t++)
			if (tileInput_[t] == index && scroll_) {
				scroll_->ensureWidgetVisible(tiles_[t], 0, 0);
				return;
			}
	}

	void AddZoom(const QString &participant = {})
	{
		int n = 1;
		for (const Input &in : inputs_)
			if (in.type == "zoom")
				n++;
		OBSDataAutoRelease s = obs_data_create();
		obs_data_set_string(s, "participant", participant.toUtf8().constData());
		const QString name = participant.isEmpty() ? QString("Zoom %1").arg(n) : QString("Zoom: %1").arg(participant);
		if (!Add("zoom", name, s, CurrentTab(), 1.0, 0x1, true))
			return;
		if (myobs::zoom::Client::Get().GetStatus().meeting != myobs::zoom::Meeting::InMeeting && !demo_)
			zoomui::OpenWindow(this);
	}
	void SetDemo(bool on) { demo_ = on; }

private:
	bool demo_ = false;
	obs_source_t *demoCall_ = nullptr; /* DemoDialogs: a call made only for its window */

	/* ---- calls (VDO.Ninja): the guest opens a link in the browser, the call input receives it ---- */

	void AddCallHeader(PropertiesDialog &d, obs_source_t *source)
	{
		auto *refresh = new std::function<void()>();
		QWidget *box = callsui::LinkBox(&d, source, CallCtx(), refresh);
		d.AddHeader(box, [refresh]() { (*refresh)(); });
		QObject::connect(box, &QObject::destroyed, [refresh]() { delete refresh; });
		/* Cancel: the settings come back, and with them what the call does (return, sound, format) */
		d.onRejected = [this, source]() { callsui::Apply(source, CallInputList()); };
	}

	/* calls: the plugin's technical fields folded under «Дополнительно», the call's own fit instead */
	static PropertiesDialog::Options PropsOptions(const QString &type)
	{
		PropertiesDialog::Options o;
		if (type == "call") {
			o.advanced = true;
			o.fit = false;
			o.note = TR("Calls", "Connection settings of the call. The program fills them in itself; change them only for your own server or a TURN relay.");
		}
		return o;
	}

	/* what a call can show its guest: inputs, screens (and what each screen shows now) */
	callsui::Ctx CallCtx()
	{
		callsui::Ctx c;
		c.inputs = CallInputList();
		c.screens = std::clamp((int)QGuiApplication::screens().size(), 4, (int)myobs::ScreenBuses::kMax);
		myobs::ScreenBuses *buses = screens_ ? screens_->Buses() : nullptr;
		myobs::Switcher *sw = sw_;
		std::vector<QString> names;
		for (const Input &in : inputs_)
			names.push_back(in.name);
		c.screenText = [buses, names](int n) {
			const int shown = buses ? buses->Input(n) : -1;
			return shown >= 0 && shown < (int)names.size() ? TR("Calls", "Screen %1 — %2").arg(n + 1).arg(names[(size_t)shown])
								       : TR("Calls", "Screen %1").arg(n + 1);
		};
		(void)sw;
		c.changed = [this]() { SaveInputs(); };
		return c;
	}

	/* inputs by name, for the call settings (ducking targets) */
	callsui::InputList CallInputList() const
	{
		callsui::InputList list;
		for (const Input &in : inputs_)
			list.push_back({in.name, in.source.Get()});
		return list;
	}

	void CallDucking(int index)
	{
		if (callsui::DuckDialog(this, inputs_[index].source, CallInputList()))
			SaveInputs();
	}

	void CallReturn(int index)
	{
		/* mix-minus is the router's (the guest stays in every bus, the stream keeps him) */
		if (callsui::ReturnDialog(this, inputs_[index].source, CallCtx()))
			SaveInputs();
	}

	/* trigger «Send to the guest» was applied by the engine: the call keeps it (project), the mixer
	 * shows the bus going to the call, and the call itself leaves the bus it hears (mix-minus) */
	void GuestFeedApplied(int callIndex, const myobs::TriggerAction &a)
	{
		if (callIndex < 0 || callIndex >= (int)inputs_.size() || !myobs::Calls::IsCall(inputs_[callIndex].source))
			return;
		obs_source_t *call = inputs_[callIndex].source;
		const myobs::CallReturn r = myobs::Calls::Get().Return(call);
		myobs::Calls::SaveReturnSettings(call, r);
		if (a.guestBus != myobs::kGuestBusKeep) {
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_int(s, "myobs_return_bus", a.guestBus >= 0 ? a.guestBus : myobs::kGuestBusNone);
			obs_source_update(call, s);
			const std::string sink = myobs::Calls::SinkId(call);
			for (int b = 0; b < myobs::kMaxBuses; b++)
				callsui::SaveBusToCall(b, QString::fromStdString(sink), sw_->Audio().BusToSink(b, sink));
			if (a.guestBus > 0) /* Мастер keeps the guest: his return is Мастер minus him */
				SetRoute(callIndex, a.guestBus, false);
		}
		myobs::Calls::Get().Update();
		SaveInputs();
	}

	/* browser input: load the page again, without the cache (its own button «refreshnocache») */
	void RefreshBrowser(int index) { browserui::Refresh(inputs_[index].source); }

	/* browser properties: «Взаимодействие…» on top (log in on the page, close a banner) */
	void AddBrowserHeader(PropertiesDialog &d, int index)
	{
		auto *box = new QWidget(&d);
		auto *row = new QHBoxLayout(box);
		row->setContentsMargins(0, 0, 0, 4);
		auto *b = new QPushButton(TR("Browser", "🖱 Interact with the page…"), box);
		b->setObjectName("browserInteractButton");
		glyphs::Lead(b, glyphs::G::Pointer, QColor("#d8dade"));
		b->setToolTip(TR("Browser", "Click, scroll and type on the page: log in, press play, close a cookie banner"));
		auto *r = new QPushButton(TR("Browser", "⟳ Refresh"), box);
		r->setToolTip(TR("Browser", "Load the page again, without the cache (command browser/refresh)"));
		glyphs::Lead(r, glyphs::G::Refresh, QColor("#d8dade"));
		row->addWidget(b);
		row->addWidget(r);
		row->addStretch(1);
		obs_source_t *src = inputs_[index].source;
		const QString name = inputs_[index].name;
		connect(b, &QPushButton::clicked, &d, [src, name, &d]() { browserui::Open(src, name, &d); });
		connect(r, &QPushButton::clicked, &d, [src]() { browserui::Refresh(src); });
		d.AddHeader(box, nullptr);
	}

	void CopyCallLink(int index)
	{
		QGuiApplication::clipboard()->setText(callsui::Link(inputs_[index].source));
	}

	/* A device may get or lose sound after its settings change. */
	void RefreshAudio(int index)
	{
		Input &in = inputs_[index];
		const bool hasAudio = myobs::SourceHasAudio(in.source);
		if (hasAudio && !in.audio) {
			ClearTiles();
			in.audio = std::make_unique<InputAudio>(in.source, &sw_->Audio());
			RebuildTiles();
		}
	}

	void ClearTiles()
	{
		for (InputTile *t : tiles_)
			delete t;
		tiles_.clear();
		tileInput_.clear();
	}

	void RebuildTiles()
	{
		ClearTiles();
		columns_ = Columns();
		const QString tab = CurrentTab();
		std::vector<obs_source_t *> scenes;
		int n = 0;
		for (int i = 0; i < (int)inputs_.size(); i++) {
			Input &in = inputs_[i];
			if (!tab.isEmpty() && in.tab != tab)
				continue;
			obs_source_t *scene = sw_->InputScene(i);
			scenes.push_back(scene);
			auto *t = new InputTile(i, scene, in.audio != nullptr, host_);
			t->SetText(TypeTitle(in.type), in.name, TabColor(in.tab));
			t->onClick = [](int idx) { myobs::Commands().Run("preview", {idx + 1}); };
			t->onPicture = [](int idx) { myobs::Commands().Run("program", {idx + 1}); };
			t->onOverlay = [](int idx, int ch) { myobs::Commands().Run("overlay", {ch + 1, "assign", idx + 1}); };
			t->onOverlayPreview = [](int idx, int ch) { myobs::Commands().Run("overlay/preview", {ch + 1, idx + 1, "toggle"}); };
			t->onPdfStep = [this](int idx, int delta) { myobs::Commands().Run(delta > 0 ? "pdf/next" : "pdf/prev", {idx + 1}); };
			t->onRecord = [this](int idx) {
				QMetaObject::invokeMethod(this, [this, idx]() { SetInputRecording(idx, !InputRecording(idx)); },
							  Qt::QueuedConnection);
			};
			t->onTriggers = [this](int idx) {
				QMetaObject::invokeMethod(this, [this, idx]() { EditTriggers(idx); }, Qt::QueuedConnection);
			};
			if (in.type == "browser")
				t->onInteract = [this](int idx) {
					QMetaObject::invokeMethod(this, [this, idx]() { InteractBrowserInput(idx); }, Qt::QueuedConnection);
				};
			t->onDragMove = [this](int idx, QPoint gp) { DragMove(idx, gp); };
			t->onDragEnd = [this](int idx, QPoint gp, bool drop) { DragEnd(idx, gp, drop); };
			t->onMenu = [this](int idx) {
				/* the menu may rebuild the tiles: run it after this event is done */
				QMetaObject::invokeMethod(this, [this, idx]() { Menu(idx); }, Qt::QueuedConnection);
			};
			if (in.audio) {
				t->Fader()->SetDb(audioui::DbFromLin(obs_source_get_volume(in.source)));
				for (int b = 0; b < t->BusCount(); b++) {
					t->Cube(b)->setChecked((in.routes >> b) & 1u);
					connect(t->Cube(b), &QPushButton::toggled, this, [this, i, b](bool v) { SetRoute(i, b, v); });
				}
				t->Automix()->setChecked(in.automix);
				obs_source_t *src = in.source;
				t->Fader()->onChanged = [src](double db) { obs_source_set_volume(src, (float)audioui::LinFromDb(db)); };
				t->Fader()->onReleased = [this]() { ScheduleSave(); };
				connect(t->Automix(), &QPushButton::toggled, this, [this, i](bool v) { SetInputAutomix(i, v); });
				t->AudioOn()->setChecked(!obs_source_muted(src));
				connect(t->AudioOn(), &QPushButton::toggled, this, [this, src](bool v) {
					obs_source_set_muted(src, !v);
					ScheduleSave();
				});
				t->ShowSound(tileSoundBtn_->isChecked());
			}
			if (myobs::IsTitle(in.source)) { /* ✎ text; timers: ▶/⏸ ↺ −10 +10 */
				auto *row = new titlesui::TileRow(in.source, myobs::TitleHasTimer(in.source), t);
				row->input = i;
				row->onEdit = [this, i]() {
					QMetaObject::invokeMethod(this, [this, i]() { EditTitleText(i); }, Qt::QueuedConnection);
				};
				t->AddRow(row);
			}
			int span = 1;
			if (myobs::IsStudio(in.source) && !InputTile::Vertical() && columns_ >= 2) {
				/* «3D студия»: its controls on the right - the card takes two places */
				auto *panel = new studioui::StudioPanel(sw_, i, t);
				panel->onSave = [this]() { ScheduleSave(); };
				panel->onSettings = [this]() {
					ScheduleSave();
					QMetaObject::invokeMethod(this, [this]() { RebuildTiles(); }, Qt::QueuedConnection);
				};
				const int gap = grid_->horizontalSpacing() >= 0 ? grid_->horizontalSpacing() : 6;
				t->AddSide(panel, InputTile::kTileW + gap - 4);
				if (n % columns_ == columns_ - 1)
					n++; /* no room for two at the end of the row: it starts the next one */
				span = 2;
			}
			grid_->addWidget(t, n / columns_, n % columns_, 1, span, Qt::AlignLeft | Qt::AlignTop);
			n += span - 1;
			tiles_.push_back(t);
			tileInput_.push_back(i);
			n++;
		}
		Thumbs::Get().SetScenes(scenes);
		Refresh();
		if (onInputsChanged)
			onInputsChanged();
	}

public:
	/* ---- order of the inputs (tile drag, command input/move) ----
	 * The number of an input is its position (like vMix): the tiles, the multiview and a number in a command
	 * line (hot keys, MIDI, OSC) follow the new order. What holds the input itself follows it: triggers (also
	 * their command values), layers, overlays, screens and screen buses, calls' return pictures, NDI outputs
	 * (by name). The input on air is not touched (no CUT, no restart). */
	bool MoveInput(int from, int to)
	{
		const int n = (int)inputs_.size();
		if (from < 0 || from >= n || to < 0 || to >= n || from == to || !sw_->MoveInput(from, to))
			return false;
		auto at = [from, to](int i) { return myobs::Switcher::MovedIndex(i, from, to); };
		/* the «Слои» / «Цвет» windows keep showing their input (they hold it by its number) */
		const int layersAt = layersWin_ && layersWin_->isVisible() ? at(layersWin_->host()) : -1;
		const int colorAt = colorWin_ && colorWin_->isVisible() ? at(colorWin_->CurrentInput()) : -1;
		ClearTiles();
		if (from < to)
			std::rotate(inputs_.begin() + from, inputs_.begin() + from + 1, inputs_.begin() + to + 1);
		else
			std::rotate(inputs_.begin() + to, inputs_.begin() + from, inputs_.begin() + from + 1);
		screens_->InputMoved(at);
		for (int ch = 0; ch < myobs::kOverlayChannels; ch++) /* overlay contents are saved by position */
			overlaysui::SaveSettings(sw_, ch);
		if (layersAt >= 0)
			layersWin_->Open(layersAt);
		if (colorAt >= 0)
			colorWin_->Open(colorAt);
		RebuildTiles();
		SaveInputs();
		blog(LOG_INFO, "[MyOBS] input %d moved to %d", from + 1, to + 1);
		return true;
	}
	/* the drop place under the cursor: slot k = before the k-th tile shown (k = count: after the last); -1 = none.
	 * marker: where the insertion line goes (host coordinates) */
	int DropSlot(const QPoint &global, QRect *marker) const
	{
		if (tiles_.empty() || !scroll_)
			return -1;
		QWidget *vp = scroll_->viewport();
		if (!vp->rect().adjusted(-24, -24, 24, 24).contains(vp->mapFromGlobal(global)))
			return -1; /* released away from the tiles: no move */
		const QPoint p = host_->mapFromGlobal(global);
		int best = -1;
		long long bestD = 0;
		for (int t = 0; t < (int)tiles_.size(); t++) {
			const QRect g = tiles_[t]->geometry();
			const int dx = p.x() < g.left() ? g.left() - p.x() : p.x() > g.right() ? p.x() - g.right() : 0;
			const int dy = p.y() < g.top() ? g.top() - p.y() : p.y() > g.bottom() ? p.y() - g.bottom() : 0;
			const long long d = (long long)dy * 8 + dx; /* the row under the cursor first */
			if (best < 0 || d < bestD) {
				best = t;
				bestD = d;
			}
		}
		const QRect g = tiles_[best]->geometry();
		const bool after = p.x() > g.center().x();
		if (marker) {
			const int gap = grid_->horizontalSpacing() >= 0 ? grid_->horizontalSpacing() : 6;
			const int x = after ? g.right() + 1 + gap / 2 - 2 : g.left() - gap / 2 - 2;
			*marker = QRect(x, g.top(), 4, g.height());
		}
		return best + (after ? 1 : 0);
	}
	/* the input's new position for a drop at `slot` (-1: no move) */
	int DropTarget(int from, int slot) const
	{
		const int n = (int)tiles_.size();
		if (slot < 0 || n == 0)
			return -1;
		const int g = tileInput_[std::min(slot, n - 1)];
		if (g == from)
			return -1;
		if (slot < n) /* before the input g */
			return from < g ? g - 1 : g;
		return from < g ? g : g + 1; /* after the last one shown */
	}
	void DragMove(int from, const QPoint &global)
	{
		if (!dropMarker_) {
			dropMarker_ = new QFrame(host_);
			dropMarker_->setObjectName("dropMarker");
			dropMarker_->setAttribute(Qt::WA_TransparentForMouseEvents);
		}
		if (!dragGhost_) {
			dragGhost_ = new QLabel(nullptr, Qt::ToolTip | Qt::FramelessWindowHint);
			dragGhost_->setObjectName("dragGhost");
			dragGhost_->setAttribute(Qt::WA_TransparentForMouseEvents);
			dragGhost_->setAttribute(Qt::WA_ShowWithoutActivating);
			dragGhost_->setStyleSheet(overlaysui::kStyle);
		}
		if (from >= 0 && from < (int)inputs_.size()) {
			const QString text = QString("%1  ·  %2").arg(from + 1).arg(inputs_[from].name);
			if (dragGhost_->text() != text) {
				dragGhost_->setText(text);
				dragGhost_->adjustSize();
			}
		}
		dragGhost_->move(global + QPoint(16, 12));
		tabs_->SetDropHover(TabDropAt(global));
		if (!dragGhost_->isVisible())
			dragGhost_->show();
		/* near the top / bottom of the tiles area: it scrolls */
		QWidget *vp = scroll_->viewport();
		const QPoint v = vp->mapFromGlobal(global);
		if (QScrollBar *bar = scroll_->verticalScrollBar()) {
			if (v.y() < 28)
				bar->setValue(bar->value() - 24);
			else if (v.y() > vp->height() - 28)
				bar->setValue(bar->value() + 24);
		}
		QRect r;
		const int slot = DropSlot(global, &r);
		if (DropTarget(from, slot) < 0) {
			dropMarker_->hide();
			return;
		}
		dropMarker_->setGeometry(r);
		dropMarker_->raise();
		dropMarker_->show();
	}
	/* the tab under a point while a tile is dragged (not «Все»): -1 = none */
	int TabDropAt(const QPoint &global) const
	{
		const QPoint p = tabs_->mapFromGlobal(global);
		const int t = tabs_->rect().contains(p) ? tabs_->tabAt(p) : -1;
		return t > 0 ? t : -1;
	}
	void DragEnd(int from, const QPoint &global, bool drop)
	{
		if (dropMarker_)
			dropMarker_->hide();
		if (dragGhost_)
			dragGhost_->hide();
		tabs_->SetDropHover(-1);
		if (const int tab = drop ? TabDropAt(global) : -1; tab > 0 && from >= 0 && from < (int)inputs_.size()) {
			/* dropped on a tab: the input goes into it (its tiles rebuilt after this event) */
			const QString name = tab - 1 < (int)tabList_.size() ? tabList_[tab - 1].name : QString();
			if (!name.isEmpty())
				QMetaObject::invokeMethod(this, [this, from, name]() { SetInputTab(from, name); }, Qt::QueuedConnection);
			return;
		}
		const int to = drop ? DropTarget(from, DropSlot(global, nullptr)) : -1;
		if (to < 0)
			return;
		/* the tile that is dragged goes in the rebuild: after its event */
		QMetaObject::invokeMethod(this, [this, from, to]() { MoveInput(from, to); }, Qt::QueuedConnection);
	}
	/* demo: a drag of tile `from` dropped on the place before tile `beforeTile` (or after the last: -1), with
	 * mouse events like the operator's (press, moves, release on the name bar); returns the input's new index */
	int DemoDrag(int fromInput, int beforeTile, QImage *during = nullptr, bool *markerShown = nullptr)
	{
		InputTile *src = nullptr;
		for (InputTile *t : tiles_)
			if (t->Index() == fromInput)
				src = t;
		if (!src || tiles_.empty())
			return -1;
		InputTile *dst = beforeTile >= 0 && beforeTile < (int)tiles_.size() ? tiles_[beforeTile] : tiles_.back();
		QLabel *nameBar = src->findChild<QLabel *>("tileName");
		/* where on the tile the mouse holds it (the name bar), in the tile's coordinates */
		const int holdY = nameBar ? nameBar->mapTo(src, nameBar->rect().center()).y() : src->height() - 8;
		const int holdX = nameBar ? nameBar->mapTo(src, nameBar->rect().center()).x() : src->width() / 2;
		/* the held point in the middle of the tiles area: a tile can be taller than the area (a low screen at
		 * 150 %), and a point in the top / bottom 28 px scrolls the tiles while dragging (the drop place moved
		 * away: no move or a wrong place) */
		auto centre = [this, src, holdY]() {
			if (QScrollBar *bar = scroll_->verticalScrollBar()) {
				const int y = src->mapTo(host_, QPoint(0, holdY)).y();
				bar->setValue(std::clamp(y - scroll_->viewport()->height() / 2, bar->minimum(), bar->maximum()));
				QApplication::processEvents();
			}
		};
		centre();
		auto send = [src](QEvent::Type type, const QPoint &g, Qt::MouseButton b, Qt::MouseButtons held) {
			QMouseEvent e(type, QPointF(src->mapFromGlobal(g)), QPointF(g), b, held, Qt::NoModifier);
			QApplication::sendEvent(src, &e);
		};
		const std::string name = inputs_[fromInput].name.toStdString();
		send(QEvent::MouseButtonPress, src->mapToGlobal(QPoint(holdX, holdY)), Qt::LeftButton, Qt::LeftButton);
		QApplication::processEvents(); /* the press put the input in Preview: whatever that refreshes, before the moves */
		centre();
		/* points from the widgets' places now (never from places before an event that may scroll) */
		const QPoint press = src->mapToGlobal(QPoint(holdX, holdY));
		auto dropAt = [dst, src, holdY, beforeTile, this]() {
			const int y = dst->mapFromGlobal(src->mapToGlobal(QPoint(0, holdY))).y();
			const bool before = beforeTile >= 0 && beforeTile < (int)tiles_.size();
			return dst->mapToGlobal(QPoint(before ? 12 : dst->width() - 12, std::clamp(y, 8, dst->height() - 8)));
		};
		for (int k = 1; k <= 8; k++)
			send(QEvent::MouseMove, press + (dropAt() - press) * k / 8, Qt::NoButton, Qt::LeftButton);
		const QPoint drop = dropAt();
		send(QEvent::MouseMove, drop, Qt::NoButton, Qt::LeftButton);
		if (markerShown)
			*markerShown = DropMarkerShown() && dragGhost_ && dragGhost_->isVisible();
		if (during)
			*during = scroll_->grab().toImage();
		send(QEvent::MouseButtonRelease, drop, Qt::LeftButton, Qt::NoButton);
		QApplication::processEvents(); /* the queued move */
		for (int i = 0; i < (int)inputs_.size(); i++)
			if (inputs_[i].name.toStdString() == name)
				return i;
		return -1;
	}
	bool DropMarkerShown() const { return dropMarker_ && dropMarker_->isVisible(); }
	/* demo: a click on the name bar of an input's tile that moves 3 px (less than a drag): press + move + release */
	bool DemoClick(int input)
	{
		for (InputTile *t : tiles_)
			if (t->Index() == input) {
				QLabel *nameBar = t->findChild<QLabel *>("tileName");
				const QPoint g = nameBar ? nameBar->mapToGlobal(nameBar->rect().center()) : t->mapToGlobal(t->rect().center());
				for (auto [type, at, b, held] : {std::tuple{QEvent::MouseButtonPress, g, Qt::LeftButton, Qt::MouseButtons(Qt::LeftButton)},
								 std::tuple{QEvent::MouseMove, g + QPoint(3, 0), Qt::NoButton, Qt::MouseButtons(Qt::LeftButton)},
								 std::tuple{QEvent::MouseButtonRelease, g + QPoint(3, 0), Qt::LeftButton, Qt::MouseButtons(Qt::NoButton)}}) {
					QMouseEvent e(type, QPointF(t->mapFromGlobal(at)), QPointF(at), b, held, Qt::NoModifier);
					QApplication::sendEvent(t, &e);
				}
				const bool dragged = t->Dragging();
				QApplication::processEvents();
				return !dragged;
			}
		return false;
	}

private:
	/* the file an input plays or shows (clip, picture, audio file, PDF, a browser input's local page); empty for
	 * live sources */
	static QString SourceFile(const Input &in)
	{
		OBSDataAutoRelease s = obs_source_get_settings(in.source);
		if (!s)
			return {};
		QString f;
		if (in.type == "pdf" && *obs_data_get_string(s, "slides_source"))
			f = QString::fromUtf8(obs_data_get_string(s, "slides_source")); /* a presentation: the .pptx, not its PDF */
		else if (in.type == "clip" || in.type == "image" || in.type == "pdf")
			f = QString::fromUtf8(obs_data_get_string(s, "file"));
		else if (in.type == "audio" || (in.type == "browser" && obs_data_get_bool(s, "is_local_file")))
			f = QString::fromUtf8(obs_data_get_string(s, "local_file"));
		return f.trimmed();
	}

	/* a web address to open in the browser: a browser input's page, a URL input's http(s) address */
	static QString SourceUrl(const Input &in)
	{
		OBSDataAutoRelease s = obs_source_get_settings(in.source);
		if (!s)
			return {};
		QString u;
		if (in.type == "browser" && !obs_data_get_bool(s, "is_local_file"))
			u = QString::fromUtf8(obs_data_get_string(s, "url"));
		else if (in.type == "url")
			u = QString::fromUtf8(obs_data_get_string(s, "url"));
		u = u.trimmed();
		return u.startsWith("http://", Qt::CaseInsensitive) || u.startsWith("https://", Qt::CaseInsensitive) ? u : QString();
	}

	/* Explorer with the file selected; a file that is gone - its folder, if that is still there */
	void ShowInFolder(const QString &file)
	{
		const QFileInfo fi(file);
		if (!fi.exists()) {
			if (fi.absoluteDir().exists()) {
				QDesktopServices::openUrl(QUrl::fromLocalFile(fi.absolutePath()));
				return;
			}
			QMessageBox::warning(this, "MyOBS", TR("Inputs", "The file is not there any more:\n%1").arg(QDir::toNativeSeparators(file)));
			return;
		}
#ifdef _WIN32
		QProcess p;
		p.setProgram("explorer.exe");
		p.setNativeArguments("/select,\"" + QDir::toNativeSeparators(fi.absoluteFilePath()) + "\"");
		p.startDetached();
#else
		QDesktopServices::openUrl(QUrl::fromLocalFile(fi.absolutePath()));
#endif
	}

	void Menu(int index)
	{
		if (index < 0 || index >= (int)inputs_.size())
			return;
		QMenu menu(this);
		QAction *props = menu.addAction(TR("Inputs", "Properties…"));
		QAction *rename = menu.addAction(TR("Inputs", "Rename…"));
		QAction *trig = menu.addAction(TR("Inputs", "Triggers…"));
		/* quick triggers: «on air: overlays off» (an «Overlays off» action of «on air»), copy / paste */
		QMenu *trigMenu = menu.addMenu(TR("Inputs", "On air: take overlays off"));
		const uint32_t ovMask = triggersui::OnAirOverlayMask(sw_->Triggers(index));
		QAction *ovNone = trigMenu->addAction(TR("Inputs", "Do not take off"));
		ovNone->setCheckable(true);
		ovNone->setChecked(ovMask == 0);
		QAction *ovAll = trigMenu->addAction(TR("Inputs", "All overlays"));
		ovAll->setCheckable(true);
		ovAll->setChecked(ovMask == 0xF);
		trigMenu->addSeparator();
		QAction *ovOne[myobs::kOverlayChannels];
		for (int ch = 0; ch < myobs::kOverlayChannels; ch++) {
			ovOne[ch] = trigMenu->addAction(TR("Inputs", "Overlay %1").arg(ch + 1));
			ovOne[ch]->setCheckable(true);
			ovOne[ch]->setChecked(ovMask & (1u << ch));
		}
		QAction *oscOnAir = menu.addAction(TR("Inputs", "On air: send OSC…"));
		oscOnAir->setToolTip(TR("Inputs", "Show control: when this input goes on air, an OSC message goes to a target (Resolume, QLab, a lighting desk)"));
		QAction *trigCopy = menu.addAction(TR("Inputs", "Copy triggers"));
		trigCopy->setEnabled(!sw_->Triggers(index).empty());
		QAction *trigPaste = menu.addAction(TR("Inputs", "Paste triggers"));
		trigPaste->setEnabled(triggersui::CanPaste());
		const int nLayers = sw_->LayerCount(index);
		QAction *layersAct = menu.addAction(nLayers ? TR("Inputs", "Layers… (%1)").arg(nLayers) : TR("Inputs", "Layers…"));
		QAction *colorAct = menu.addAction(myobs::HasInputGrade(inputs_[index].source) && !myobs::InputGrade(inputs_[index].source).IsIdentity()
							   ? TR("Inputs", "Colour… (graded)")
							   : TR("Inputs", "Colour…"));
		QAction *keyAct = menu.addAction(myobs::HasInputKey(inputs_[index].source) && !myobs::InputKey(inputs_[index].source).bypass
							 ? TR("Inputs", "Key… (on)")
							 : TR("Inputs", "Key…"));
		keyAct->setToolTip(TR("Inputs", "Chroma Key / Luma Key of the input with garbage and holdout masks"));
		QAction *faceAct = menu.addAction(myobs::HasInputFace(inputs_[index].source) && !myobs::InputFace(inputs_[index].source).bypass
							  ? TR("Inputs", "Face… (on)")
							  : TR("Inputs", "Face…"));
		faceAct->setToolTip(TR("Inputs", "Face effects as in video calls: smoother skin, even tone, bigger eyes, masks - following the faces"));
		QAction *isoRec = menu.addAction(InputRecording(index) ? TR("Inputs", "Stop the separate recording of the input")
								       : TR("Inputs", "Record this input separately (● REC)"));
		QMenu *ovMenu = menu.addMenu(TR("Inputs", "To overlay"));
		QAction *ovActs[myobs::kOverlayChannels];
		for (int ch = 0; ch < myobs::kOverlayChannels; ch++) {
			const bool on = sw_->OverlayInput(ch) == index && sw_->OverlayOnAir(ch);
			ovActs[ch] = ovMenu->addAction(on ? TR("Inputs", "Take off overlay %1").arg(ch + 1)
							  : TR("Inputs", "Show in overlay %1").arg(ch + 1));
		}
		QMenu *tabMenu = menu.addMenu(TR("Inputs", "Tab"));
		auto *group = new QActionGroup(tabMenu);
		QAction *none = tabMenu->addAction(TR("Inputs", "No tab"));
		none->setCheckable(true);
		none->setChecked(inputs_[index].tab.isEmpty());
		group->addAction(none);
		std::vector<std::pair<QAction *, QString>> tabActions;
		for (const Tab &t : tabList_) {
			QAction *a = tabMenu->addAction(t.name);
			a->setCheckable(true);
			a->setChecked(inputs_[index].tab == t.name);
			group->addAction(a);
			tabActions.push_back({a, t.name});
		}
		tabMenu->addSeparator();
		QAction *newTab = tabMenu->addAction(TR("Inputs", "New tab…"));
		QAction *callLink = nullptr, *callDuck = nullptr, *callReturn = nullptr;
		if (inputs_[index].type == "call" && myobs::Calls::IsCall(inputs_[index].source)) {
			menu.addSection(TR("Inputs", "Call"));
			callLink = menu.addAction(TR("Inputs", "Copy the guest link"));
			callDuck = menu.addAction(TR("Inputs", "Room ducking while the guest talks…"));
			callReturn = menu.addAction(TR("Inputs", "Return feed to the guest (sound and picture)…"));
			callsui::AddReturnMenus(&menu, inputs_[index].source, CallCtx());
		}
		QAction *titleText = nullptr, *titleInOut = nullptr, *timerToggle = nullptr, *timerReset = nullptr, *timerSet = nullptr,
			*timerPlus = nullptr, *timerMinus = nullptr;
		if (myobs::IsTitle(inputs_[index].source)) {
			menu.addSection(TR("Inputs", "Title"));
			titleText = menu.addAction(TR("Inputs", "Change the text…"));
			titleInOut = menu.addAction(myobs::TitleShown(inputs_[index].source) ? TR("Inputs", "Play the out animation (stays on air, hidden)")
											       : TR("Inputs", "Play the in animation"));
			if (myobs::TitleHasTimer(inputs_[index].source)) {
				myobs::TimerInfo info;
				myobs::TitleTimerGet(inputs_[index].source, info);
				menu.addSection(TR("Inputs", "Timer — %1").arg(QString::fromStdString(info.text)));
				timerToggle = menu.addAction(info.running ? TR("Inputs", "Pause") : TR("Inputs", "Start"));
				timerReset = menu.addAction(TR("Inputs", "Reset"));
				timerSet = menu.addAction(TR("Inputs", "Set the time…"));
				timerPlus = menu.addAction(TR("Inputs", "+10 seconds"));
				timerMinus = menu.addAction(TR("Inputs", "−10 seconds"));
			}
		}
		std::vector<std::pair<QAction *, int>> studioAngles;
		std::vector<std::pair<QAction *, int>> studioSpeeds;
		QAction *studioLayers = nullptr;
		if (myobs::IsStudio(inputs_[index].source)) {
			obs_source_t *st = inputs_[index].source;
			const int tmpl = myobs::StudioTemplateOf(st);
			menu.addSection(TR("Inputs", "3D studio camera"));
			for (int a = 0; a < myobs::StudioAngleCount(tmpl); a++) {
				QAction *act = menu.addAction(i18n::TrCore(QString::fromStdString(myobs::StudioAngleName(tmpl, a))));
				act->setCheckable(true);
				act->setChecked(myobs::StudioAngleOf(st) == a);
				studioAngles.push_back({act, a});
			}
			QMenu *speed = menu.addMenu(TR("Inputs", "Camera speed"));
			const int cur = QSettings().value("studio/speed", 2).toInt();
			const char *names[4] = {QT_TRANSLATE_NOOP("Inputs", "Cut"), QT_TRANSLATE_NOOP("Inputs", "Fast"), QT_TRANSLATE_NOOP("Inputs", "Medium"),
						QT_TRANSLATE_NOOP("Inputs", "Slow")};
			for (int k = 0; k < 4; k++) {
				QAction *act = speed->addAction(TR("Inputs", names[k]));
				act->setCheckable(true);
				act->setChecked(cur == k);
				studioSpeeds.push_back({act, k});
			}
			studioLayers = menu.addAction(TR("Inputs", "What is on the screens (layers)…"));
		}
		zoomui::InputMenu zoomMenu;
		if (myobs::IsZoom(inputs_[index].source))
			zoomMenu.Build(&menu, inputs_[index].source);
		QAction *browserRefresh = nullptr, *browserInteract = nullptr;
		if (inputs_[index].type == "browser") {
			menu.addSection(TR("Inputs", "Browser"));
			browserInteract = menu.addAction(TR("Browser", "Interact with the page… (Alt + double click)"));
			browserRefresh = menu.addAction(TR("Inputs", "Refresh the page"));
		}
		QAction *netReconnect = nullptr;
		if (outputsui::IsNet(inputs_[index].source)) {
			menu.addSection(TR("Inputs", "Network stream"));
			netReconnect = menu.addAction(TR("Inputs", "Reconnect"));
			netReconnect->setToolTip(outputsui::NetDetail(outputsui::NetStats(inputs_[index].source)));
		}
		/* where the input comes from: its file in Explorer, its web address in the browser */
		QAction *showFile = nullptr, *openUrl = nullptr;
		const QString file = SourceFile(inputs_[index]), url = SourceUrl(inputs_[index]);
		if (!file.isEmpty() || !url.isEmpty())
			menu.addSection(TR("Inputs", "Source"));
		if (!file.isEmpty()) {
			showFile = menu.addAction(TR("Inputs", "Show in folder"));
			showFile->setToolTip(QDir::toNativeSeparators(file));
		}
		if (!url.isEmpty()) {
			openUrl = menu.addAction(TR("Inputs", "Open in the browser"));
			openUrl->setToolTip(url);
		}
		QAction *ndiOut = menu.addAction(TR("Inputs", "NDI out (this input as an NDI source)"));
		ndiOut->setCheckable(true);
		ndiOut->setChecked(outputsui::Ndi() && outputsui::Ndi()->InputOn(inputs_[index].name));
		ndiOut->setEnabled(outputsui::Ndi() != nullptr);
		menu.addSeparator();
		takeui::InputMenu take;
		take.Build(&menu, inputs_[index].source, sw_, index);
		encoder_->BuildMenu(&menu, index, inputs_[index].type);
		QAction *protect = menu.addAction(TR("Inputs", "One click on the picture — straight to air"));
		protect->setCheckable(true);
		protect->setChecked(InputTile::ClickToAir());
		menu.addSeparator();
		QAction *remove = menu.addAction(TR("Inputs", "Delete"));
		QAction *chosen = menu.exec(QCursor::pos());
		if (!chosen)
			return;
		for (const auto &[act, a] : studioAngles)
			if (chosen == act) {
				static const char *speeds[4] = {"cut", "fast", "medium", "slow"};
				myobs::Commands().Run("studio", {index + 1, a, speeds[std::clamp(QSettings().value("studio/speed", 2).toInt(), 0, 3)]});
				return;
			}
		for (const auto &[act, k] : studioSpeeds)
			if (chosen == act) {
				QSettings().setValue("studio/speed", k);
				return;
			}
		if (chosen == ovNone || chosen == ovAll || std::find(std::begin(ovOne), std::end(ovOne), chosen) != std::end(ovOne)) {
			uint32_t m = chosen == ovNone ? 0u : chosen == ovAll ? 0xFu : ovMask;
			for (int ch = 0; ch < myobs::kOverlayChannels; ch++)
				if (chosen == ovOne[ch])
					m ^= 1u << ch;
			std::vector<myobs::Trigger> t = sw_->Triggers(index);
			triggersui::SetOnAirOverlayMask(t, m);
			sw_->SetTriggers(index, t);
			SaveInputs();
			return;
		}
		if (chosen == oscOnAir) {
			AddOscOnAir(index);
			return;
		}
		if (chosen == trigCopy) {
			triggersui::Copy(sw_->Triggers(index), InputRefs());
			return;
		}
		if (chosen == trigPaste) {
			std::vector<myobs::Trigger> t = sw_->Triggers(index);
			triggersui::PasteInto(t, InputRefs());
			sw_->SetTriggers(index, t);
			SaveInputs();
			return;
		}
		for (int ch = 0; ch < myobs::kOverlayChannels; ch++)
			if (chosen == ovActs[ch]) {
				myobs::Commands().Run("overlay", {ch + 1, "toggle", index + 1});
				return;
			}
		if (zoomMenu.Handle(chosen, this)) {
			ScheduleSave(); /* kept in the input's settings */
			return;
		}
		if (take.Handle(chosen, this)) {
			ScheduleSave(); /* kept in the input's settings */
			return;
		}
		if (encoder_->Handle(chosen))
			return;
		if (netReconnect && chosen == netReconnect) {
			myobs::Commands().Run("input/reconnect", {index + 1});
			return;
		}
		if (showFile && chosen == showFile) {
			ShowInFolder(file);
			return;
		}
		if (openUrl && chosen == openUrl) {
			QDesktopServices::openUrl(QUrl(url));
			return;
		}
		if (chosen == ndiOut) {
			QString e;
			if (outputsui::Ndi() && !outputsui::Ndi()->ToggleInput(inputs_[index].name, &e))
				QMessageBox::warning(this, "MyOBS", TR("Inputs", "NDI out did not start: %1").arg(e));
			return;
		}
		if (chosen == protect) {
			QSettings().setValue("tiles/clickToAir", protect->isChecked());
			RebuildTiles(); /* tooltips */
		} else if (chosen == isoRec) {
			SetInputRecording(index, !InputRecording(index));
		} else if (chosen == props) {
			Properties(index);
		} else if (callLink && chosen == callLink) {
			CopyCallLink(index);
		} else if (callDuck && chosen == callDuck) {
			CallDucking(index);
		} else if (callReturn && chosen == callReturn) {
			CallReturn(index);
		} else if (browserRefresh && chosen == browserRefresh) {
			RefreshBrowser(index);
		} else if (browserInteract && chosen == browserInteract) {
			InteractBrowserInput(index);
		} else if (titleText && chosen == titleText) {
			EditTitleText(index);
		} else if (titleInOut && chosen == titleInOut) {
			myobs::Commands().Run("title", {index + 1, "toggle"});
		} else if (timerToggle && chosen == timerToggle) {
			myobs::Commands().Run("timer", {index + 1, "toggle"});
		} else if (timerReset && chosen == timerReset) {
			myobs::Commands().Run("timer", {index + 1, "reset"});
		} else if (timerPlus && chosen == timerPlus) {
			myobs::Commands().Run("timer", {index + 1, "add", 10});
		} else if (timerMinus && chosen == timerMinus) {
			myobs::Commands().Run("timer", {index + 1, "add", -10});
		} else if (timerSet && chosen == timerSet) {
			bool ok = false;
			const QString v = QInputDialog::getText(this, TR("Inputs", "Timer"), TR("Inputs", "Time (mm:ss, hh:mm:ss; for «to a time of day» — 19:00):"),
								QLineEdit::Normal, QString(), &ok);
			if (ok && !myobs::Commands().Run("timer", {index + 1, "set", v.trimmed().toStdString()}))
				QMessageBox::warning(this, "MyOBS", TR("Inputs", "«%1» is not a time.").arg(v));
		} else if (studioLayers && chosen == studioLayers) {
			OpenLayers(index);
		} else if (chosen == trig) {
			EditTriggers(index);
		} else if (chosen == layersAct) {
			OpenLayers(index);
		} else if (chosen == colorAct) {
			OpenColor(index);
		} else if (chosen == keyAct) {
			OpenKey(index);
		} else if (chosen == faceAct) {
			OpenFace(index);
		} else if (chosen == rename) {
			Rename(index);
		} else if (chosen == remove) {
			Remove(index);
		} else if (chosen == none) {
			SetInputTab(index, QString());
		} else if (chosen == newTab) {
			const QString name = AddTab();
			if (!name.isEmpty())
				SetInputTab(index, name);
		} else {
			for (auto &[a, name] : tabActions)
				if (a == chosen)
					SetInputTab(index, name);
		}
	}

	/* calls: return feeds follow the mixer's bus destinations; call state on the tiles (~2 Hz) */
	void RefreshCalls()
	{
		const qint64 now = QDateTime::currentMSecsSinceEpoch();
		if (now - callsRefreshedAt_ < 500)
			return;
		callsRefreshedAt_ = now;
		myobs::Calls::Get().Update();
		myobs::ZoomUpdate(); /* the return feed follows the meeting */
		for (int i = 0; i < (int)inputs_.size(); i++) /* the guest joined / left: the call's triggers */
			if (inputs_[i].type == "call" && myobs::Calls::IsCall(inputs_[i].source)) {
				const bool there = myobs::Calls::Status(inputs_[i].source).guest;
				auto it = guestThere_.find(inputs_[i].source.Get());
				if (it != guestThere_.end() && it->second != there)
					sw_->FireInputTriggers(i, there ? myobs::TriggerEvent::GuestJoined : myobs::TriggerEvent::GuestLeft);
				guestThere_[inputs_[i].source.Get()] = there;
			}
		for (size_t t = 0; t < tiles_.size(); t++) {
			const Input &in = inputs_[tileInput_[t]];
			if (in.type == "zoom" && myobs::IsZoom(in.source)) {
				QString tip;
				QColor color;
				const QString text = zoomui::StatusText(in.source, &tip, &color);
				tiles_[t]->SetStatus(text, color, tip);
				continue;
			}
			if ((in.type == "srt" || in.type == "url") && outputsui::IsNet(in.source)) { /* bitrate, RTT, state */
				QString tip;
				QColor color;
				const QString text = outputsui::NetStatusText(in.source, &tip, &color);
				tiles_[t]->SetStatus(text, color, tip);
				continue;
			}
			if (in.type != "call" || !myobs::Calls::IsCall(in.source))
				continue;
			QString tip;
			QColor color;
			QString text = callsui::StatusText(in.source, &tip, &color);
			QString wtip;
			if (const QString wrong = callsui::MismatchText(in.source, &wtip); !wrong.isEmpty()) {
				text = wrong; /* the guest holds the phone the wrong way: the first thing the tile says */
				color = QColor("#e0312b");
				tip = wtip + "\n\n" + tip;
			}
			tiles_[t]->SetStatus(text, color, tip);
		}
	}

	void SetInputTab(int index, const QString &tab)
	{
		inputs_[index].tab = tab;
		RebuildTiles();
		SaveInputs();
	}

	void Rename(int index)
	{
		bool ok = false;
		const QString name =
			QInputDialog::getText(this, TR("Inputs", "Rename"), TR("Inputs", "Name"), QLineEdit::Normal, inputs_[index].name, &ok)
				.trimmed();
		if (!ok || name.isEmpty())
			return;
		if (outputsui::Ndi()) /* its own NDI output follows the name */
			outputsui::Ndi()->RenameInput(inputs_[index].name, name);
		inputs_[index].name = name;
		obs_source_set_name(inputs_[index].source, name.toUtf8().constData());
		for (obs_source_t *call : myobs::Calls::Get().List()) { /* a call showing it keeps it under the new name */
			const myobs::CallReturn r = myobs::Calls::Get().Return(call);
			if (r.source == myobs::ReturnVideo::Input && r.input == inputs_[index].source.Get())
				myobs::Calls::SaveReturnSettings(call, r);
		}
		RebuildTiles();
		SaveInputs();
	}

	void Properties(int index)
	{
		Input &in = inputs_[index];
		if (in.type == "zoom") {
			zoomui::OpenWindow(this);
			return;
		}
		OBSDataAutoRelease s = obs_source_get_settings(in.source);
		if (in.type == "color" && myobs::IsColorSource(in.source)) { /* solid / gradient (colorinput_ui.hpp) */
			colorinputui::ColorDialog d(in.source, TR("Inputs", "Properties — %1").arg(in.name), this);
			if (d.exec() == QDialog::Accepted)
				SaveInputs();
			return;
		}
		if (myobs::IsTitle(in.source)) {
			titlesui::TitleEditor d(in.source, TR("Inputs", "Properties — %1").arg(in.name), this);
			if (d.exec() == QDialog::Accepted) {
				RebuildTiles(); /* a timer may have come or gone: its buttons */
				SaveInputs();
			}
			return;
		}
		if (in.type != "clip" && in.type != "image") {
			PropertiesDialog pd(in.source, TR("Inputs", "Properties — %1").arg(in.name), this, PropsOptions(in.type));
			pd.onFit = [this, index]() { sw_->ApplyFit(index); };
			if (in.type == "call")
				AddCallHeader(pd, in.source);
			if (in.type == "browser")
				AddBrowserHeader(pd, index);
			if (pd.exec() == QDialog::Accepted) {
				RefreshAudio(index);
				SaveInputs();
			}
			return;
		}
		QDialog d(this);
		d.setWindowTitle(TR("Inputs", "Properties — %1").arg(in.name));
		d.setMinimumWidth(520);
		auto *f = new QFormLayout(&d);
		auto *file = new QLineEdit(QString::fromUtf8(obs_data_get_string(s, "file")), &d);
		auto *browse = new QPushButton(TR("Inputs", "Browse…"), &d);
		auto *row = new QHBoxLayout();
		row->addWidget(file, 1);
		row->addWidget(browse);
		f->addRow(TR("Inputs", "File"), row);
		connect(browse, &QPushButton::clicked, &d, [&]() {
			const QString p = QFileDialog::getOpenFileName(&d, TR("Inputs", "File"), QFileInfo(file->text()).absolutePath());
			if (!p.isEmpty())
				file->setText(p);
		});
		QComboBox *offair = nullptr;
		QComboBox *playMode = nullptr;
		QLineEdit *inEdit = nullptr, *outEdit = nullptr;
		if (in.type == "clip") {
			/* two independent rules: HOW it plays on air, WHETHER it plays off air (plugins/myobs-clip) */
			auto section = [&](const QString &title) {
				auto *h = new QLabel(title, &d);
				h->setStyleSheet("font-weight: bold; margin-top: 6px;");
				h->setWordWrap(true);
				f->addRow(h);
			};
			auto hint = [&](const QString &text) {
				auto *l = new QLabel(text, &d);
				l->setWordWrap(true);
				l->setStyleSheet("color: #8a8f97;");
				f->addRow("", l);
			};
			section(TR("Inputs", "On air"));
			playMode = new QComboBox(&d);
			clipsui::FillModes(playMode);
			playMode->setCurrentIndex(clipsui::ModeIndex((int)obs_data_get_int(s, "play_mode"), obs_data_get_bool(s, "loop")));
			playMode->setToolTip(TR("Inputs", "On-air mode: how the clip plays while it is on air (the four icons on the tile)"));
			f->addRow(RowLabel(TR("Inputs", "On air: play mode"), &d), playMode);
			section(TR("Inputs", "Off air"));
			offair = new QComboBox(&d);
			offair->addItem(TR("Inputs", "From the start when going on air"), 1);
			offair->addItem(TR("Inputs", "Pause, continue from the same frame"), 0);
			offair->addItem(TR("Inputs", "Keep playing"), 2);
			offair->setItemData(0, TR("Inputs", "Off air: back to the start (waits on the first frame)"), Qt::ToolTipRole);
			offair->setItemData(1, TR("Inputs", "Off air: pauses and resumes where it stopped"), Qt::ToolTipRole);
			offair->setItemData(2, TR("Inputs", "Off air: keeps playing"), Qt::ToolTipRole);
			offair->setCurrentIndex(std::max(0, offair->findData((int)obs_data_get_int(s, "offair"))));
			offair->setToolTip(clipsui::OffAirRule());
			f->addRow(RowLabel(TR("Inputs", "Off air: the clip"), &d), offair);
			hint(clipsui::OffAirRule());
			/* in / out points: times as the seek bar shows them (minutes:seconds:frames), empty = none */
			const myobs::clip::Info ci = myobs::clip::Get(in.source);
			const double fps = ci.ok ? ci.fps : 0.0;
			auto pointRow = [&](QLineEdit *&edit, long long frame, bool isIn) {
				edit = new QLineEdit(&d);
				edit->setPlaceholderText(isIn ? TR("Clips", "the start") : TR("Clips", "the end"));
				if (fps > 0.0 && (isIn ? frame > 0 : frame >= 0))
					edit->setText(clipsui::Tc(frame, fps));
				edit->setToolTip(TR("Clips", "Seconds (12.5), m:s (1:02), m:s:frames (0:12:05) or a frame (f250); empty — none"));
				auto *row = new QHBoxLayout();
				row->addWidget(edit, 1);
				auto *now = new QPushButton(TR("Clips", "Current frame"), &d);
				now->setEnabled(fps > 0.0);
				connect(now, &QPushButton::clicked, &d, [edit, src = in.source.Get(), fps]() {
					edit->setText(clipsui::Tc(myobs::clip::Get(src).frame, fps));
				});
				auto *clear = new QPushButton(TR("Clips", "Remove"), &d);
				connect(clear, &QPushButton::clicked, &d, [edit]() { edit->clear(); });
				row->addWidget(now);
				row->addWidget(clear);
				f->addRow(isIn ? TR("Clips", "In point") : TR("Clips", "Out point"), row);
			};
			pointRow(inEdit, obs_data_get_int(s, "in_frame"), true);
			pointRow(outEdit, obs_data_get_int(s, "out_frame"), false);
			if (ci.ok && ci.LongGop()) {
				auto *warn = new QLabel(QString::fromUtf8("⚠ ") + clipsui::LongGopTip(ci.gop), &d);
				warn->setWordWrap(true);
				warn->setStyleSheet("color:#f2b01e;");
				f->addRow("", warn);
			}
		}
		QComboBox *fit = FitCombo(&d, s); /* fit / fill / stretch in the frame (props.hpp) */
		f->addRow(TR("Properties", "Picture in the frame"), fit);
		QComboBox *decodeOn = nullptr;
		if (in.type == "clip") { /* which graphics card decodes the clip (H.264 / HEVC) */
			decodeOn = DecodeOnCombo(&d, s);
			f->addRow(RowLabel(TR("Plugins", "Decode video on"), &d), decodeOn);
			auto *cross = new QLabel(TR("Properties", "Another graphics card than the one that draws the program: every frame is copied through memory (a little more load)."), &d);
			cross->setWordWrap(true);
			cross->setStyleSheet("color: #8a8f97;");
			f->addRow("", cross);
			auto update = [decodeOn, cross]() { cross->setVisible(myobs::hw::CrossesCards(decodeOn->currentData().toInt())); };
			update();
			connect(decodeOn, &QComboBox::currentIndexChanged, cross, update);
		}
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
		f->addRow(bb);
		connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
		connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
		if (d.exec() != QDialog::Accepted)
			return;
		obs_data_set_string(s, myobs::Switcher::kFitKey, fit->currentData().toString().toUtf8().constData());
		obs_data_set_string(s, "file", file->text().toUtf8().constData());
		if (offair)
			obs_data_set_int(s, "offair", offair->currentData().toInt());
		if (decodeOn)
			obs_data_set_int(s, myobs::hw::kSetting, decodeOn->currentData().toInt());
		if (playMode) {
			int mode = 0;
			bool loopOn = false;
			clipsui::ModeOf(playMode->currentIndex(), mode, loopOn);
			obs_data_set_int(s, "play_mode", mode);
			obs_data_set_bool(s, "loop", loopOn);
			const myobs::clip::Info ci = myobs::clip::Get(in.source);
			long long inF = 0, outF = -1;
			if (ci.ok && !inEdit->text().trimmed().isEmpty() &&
			    !myobs::clip::ParseTime(inEdit->text().trimmed().toStdString(), ci.fps, inF))
				inF = obs_data_get_int(s, "in_frame");
			if (ci.ok && !outEdit->text().trimmed().isEmpty() &&
			    !myobs::clip::ParseTime(outEdit->text().trimmed().toStdString(), ci.fps, outF))
				outF = obs_data_get_int(s, "out_frame");
			if (!ci.ok) { /* the file is not open: the points stay as they were */
				inF = obs_data_get_int(s, "in_frame");
				outF = obs_data_get_int(s, "out_frame");
			}
			obs_data_set_int(s, "in_frame", std::max(0LL, inF));
			obs_data_set_int(s, "out_frame", outF < 0 ? -1 : std::max(outF, inF));
		}
		obs_source_update(in.source, s);
		sw_->ApplyFit(index);
		SaveInputs();
	}

	void Remove(int index)
	{
		if (!sw_->RemoveInput(index)) {
			QMessageBox::information(this, "MyOBS",
						 TR("Inputs", "The input is on air, in a transition or in an overlay now — it cannot be deleted."));
			return;
		}
		StopInputRecording(inputs_[index].source.Get()); /* its own recording ends (file finished in the background) */
		/* a guest who saw this input: the program without overlays from the next frame (no black, no reconnection) */
		myobs::Calls::Get().InputRemoved(inputs_[index].source.Get());
		ClearTiles(); /* tiles use the input's audio and display: drop them first */
		myobs::Calls::Get().Detach(inputs_[index].source); /* a call: its return feed and sink go too */
		inputs_.erase(inputs_.begin() + index);
		screens_->InputRemoved(index);
		for (int ch = 0; ch < myobs::kOverlayChannels; ch++) /* overlay contents by position */
			overlaysui::SaveSettings(sw_, ch);
		RebuildTiles();
		SaveInputs();
	}

	/* ---- recording ---- */

	/* Stops in a thread of its own (the file is finished there), then done() in the window. The
	 * thread holds what it stops; the window never waits. At exit the panel waits for them all. */
	void StopInBackground(std::function<void()> stop, std::function<void()> done)
	{
		QThread *t = QThread::create(std::move(stop));
		stoppers_.push_back(t);
		connect(t, &QThread::finished, this, [this, t, done]() {
			stoppers_.erase(std::remove(stoppers_.begin(), stoppers_.end(), t), stoppers_.end());
			t->deleteLater();
			if (done)
				done();
		});
		t->start();
	}

	void StopInputRecording(obs_source_t *src)
	{
		auto it = inputRec_.find(src);
		if (it == inputRec_.end())
			return;
		std::shared_ptr<myobs::InputRecorder> rec = std::move(it->second.rec);
		inputRec_.erase(it);
		savingInputs_[src]++;
		/* the recorder holds its own reference to the input: the pointer stays valid as a key */
		StopInBackground([rec]() { rec->Stop(); }, [this, src]() {
			auto s = savingInputs_.find(src);
			if (s != savingInputs_.end() && --s->second <= 0)
				savingInputs_.erase(s);
			Refresh();
		});
	}

	static QString RecordFolder()
	{
		return appcfg::RecordFolder();
	}

	void ToggleRecord(bool on)
	{
		if (!on) {
			/* never wait in the window during a show: the file is finished in the background */
			std::shared_ptr<myobs::Recorder> old = std::move(recorder_);
			recorder_ = std::make_shared<myobs::Recorder>();
			savingProgram_++;
			recordBtn_->SetState("on", TR("Inputs", "saving…"));
			StopInBackground([old]() { old->Stop(); }, [this]() {
				savingProgram_--;
				Refresh();
			});
			return;
		}
		const myobs::RecordSettings rs = appcfg::LoadRecord(); /* Файл → Настройки → Запись */
		if (!recorder_->Start(rs)) {
			QMessageBox::warning(this, "MyOBS",
					     TR("Inputs", "Recording did not start: %1").arg(i18n::TrCore(recorder_->Error())));
			const QSignalBlocker block(recordBtn_);
			recordBtn_->setChecked(false);
			return;
		}
		recordStart_ = QDateTime::currentMSecsSinceEpoch();
	}

	void RecordMenu()
	{
		QMenu menu(this);
		const uint32_t tracks = (uint32_t)proj::Store().value("record/tracks", 1).toInt();
		const QString names[3] = {TR("Inputs", "Track: Master stream"), TR("Inputs", "Track: bus A"), TR("Inputs", "Track: bus B")};
		QAction *acts[3];
		for (int b = 0; b < 3; b++) {
			acts[b] = menu.addAction(names[b]);
			acts[b]->setCheckable(true);
			acts[b]->setChecked((tracks >> b) & 1u);
			acts[b]->setEnabled(!recorder_->Active());
		}
		menu.addSeparator();
		QAction *folder = menu.addAction(TR("Inputs", "Recordings folder: ") + RecordFolder());
		QAction *open = menu.addAction(TR("Inputs", "Open folder"));
		menu.addSeparator();
		QAction *all = menu.addAction(TR("Inputs", "All recording settings…"));
		QAction *chosen = menu.exec(QCursor::pos());
		if (chosen == all && onRecordSettings) {
			onRecordSettings();
			return;
		}
		if (!chosen)
			return;
		for (int b = 0; b < 3; b++)
			if (chosen == acts[b]) {
				uint32_t t = chosen->isChecked() ? (tracks | (1u << b)) : (tracks & ~(1u << b));
				if (!t)
					t = 1; /* at least one track */
				proj::Store().setValue("record/tracks", (int)t);
			}
		if (chosen == folder) {
			const QString dir = QFileDialog::getExistingDirectory(this, TR("Inputs", "Recordings folder"), RecordFolder());
			if (!dir.isEmpty())
				proj::Store().setValue("record/folder", dir);
		} else if (chosen == open) {
			QDir().mkpath(RecordFolder());
			QDesktopServices::openUrl(QUrl::fromLocalFile(RecordFolder()));
		}
	}

	/* ---- triggers ---- */

	std::vector<triggersui::InputRef> InputRefs() const
	{
		std::vector<triggersui::InputRef> refs;
		for (int i = 0; i < (int)inputs_.size(); i++)
			refs.push_back({inputs_[i].name, sw_->InputSource(i)});
		return refs;
	}

	/* screens for «Экран: показать» and screen outputs: (id, title) */
	static std::vector<std::pair<QString, QString>> ScreenList()
	{
		std::vector<std::pair<QString, QString>> out; /* numbered as in Windows, like the strip «Экраны» */
		std::vector<myobs::screenmap::Monitor> list;
		const QString main = ScreenOutputs::MainScreenName();
		for (const monitors::Screen &sc : monitors::List()) /* ids = Windows device names (app/monitors.hpp) */
			list.push_back({sc.id.toStdString(), sc.model.toStdString(), sc.widthPx, sc.heightPx, sc.id == main});
		myobs::screenmap::Routing r;
		r.SetMonitors(std::move(list));
		for (const auto &m : r.Monitors())
			out.push_back({QString::fromStdString(m.id), ScreenOutputs::MonitorLabel(m)});
		return out;
	}

	/* tile menu «On air: send OSC…»: a command action osc/send in «goes on air» */
	void AddOscOnAir(int index)
	{
		QDialog d(this);
		d.setWindowTitle(TR("Inputs", "On air: send OSC — %1").arg(inputs_[index].name));
		auto *v = new QVBoxLayout(&d);
		auto *form = new oscui::SendForm(&d);
		form->SetValues({"127.0.0.1:7000", "/composition/layers/1/clips/1/connect", "i:1"});
		v->addWidget(form);
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
		v->addWidget(bb);
		connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
		connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
		d.resize(620, 0);
		if (d.exec() != QDialog::Accepted || form->Values()[1].empty())
			return;
		myobs::TriggerAction a;
		a.kind = myobs::TriggerAction::Kind::Command;
		a.command = "osc/send";
		a.values = form->Values();
		a.valueInputs = {nullptr, nullptr, nullptr};
		std::vector<myobs::Trigger> t = sw_->Triggers(index);
		bool added = false;
		for (myobs::Trigger &tr : t)
			if (tr.event == myobs::TriggerEvent::OnAir && !added) {
				tr.actions.push_back(a);
				added = true;
			}
		if (!added)
			t.push_back({myobs::TriggerEvent::OnAir, {a}});
		sw_->SetTriggers(index, t);
		SaveInputs();
	}

	triggersui::Options TriggerOptions(int index) const
	{
		triggersui::Options o;
		if (index >= 0) {
			o.media = inputs_[index].type == "clip" || inputs_[index].type == "audio";
			o.timer = myobs::TitleHasTimer(inputs_[index].source);
			o.title = myobs::IsTitle(inputs_[index].source);
			o.zoom = myobs::IsZoom(inputs_[index].source);
			o.call = inputs_[index].type == "call";
		}
		obs_source_t *self = index >= 0 ? inputs_[index].source.Get() : nullptr;
		o.testFire = [this, self](const myobs::Trigger &t) {
			for (int i = 0; i < (int)inputs_.size(); i++)
				if (inputs_[i].source.Get() == self)
					sw_->TestFire(i, t);
		};
		o.testFireGlobal = [this](const myobs::Trigger &t) { sw_->TestFire(-1, t); };
		return o;
	}

	/* index < 0: only the global triggers; globalFirst: open on their tab */
	void EditTriggers(int index, bool globalFirst = false)
	{
		std::vector<myobs::Trigger> t = index >= 0 ? sw_->Triggers(index) : std::vector<myobs::Trigger>();
		std::vector<myobs::Trigger> g = sw_->GlobalTriggers();
		if (!triggersui::Edit(this, index >= 0 ? inputs_[index].name : QString(), t, &g, InputRefs(), ScreenList(),
				      TriggerOptions(index), globalFirst))
			return;
		if (index >= 0)
			sw_->SetTriggers(index, t);
		sw_->SetGlobalTriggers(g);
		SaveInputs();
	}

public:
	void OpenGlobalTriggers() { EditTriggers(-1, true); }
	void CallSettingsChanged() { SaveInputs(); } /* a command changed a call (return, sound, format): the project keeps it */

	/* demo checks: the windows the operator opens - a new call («+ Звонок»), the properties of every input
	 * type of the show, audio settings, a title - built as he opens them; the caller shows, checks and
	 * deletes them, then calls DemoDone (the call made here goes away) */
	std::vector<std::pair<QString, QDialog *>> DemoDialogs()
	{
		std::vector<std::pair<QString, QDialog *>> out;
		if (obs_source_get_display_name(myobs::kCallSourceId)) {
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_string(s, "stream_id", myobs::Calls::NewStreamId().c_str());
			obs_data_set_bool(s, "use_native_receiver", true);
			obs_data_set_bool(s, "myobs_return_video", true);
			obs_data_set_int(s, "myobs_return_source", (int)myobs::ReturnVideo::Program);
			obs_data_set_int(s, "myobs_return_bus", 0);
			obs_data_set_bool(s, "myobs_return_minus", true);
			demoCall_ = obs_source_create_private(myobs::kCallSourceId, "Call 2", s);
			if (demoCall_ && myobs::Calls::IsCall(demoCall_)) {
				myobs::Calls::Get().Attach(demoCall_, &sw_->Audio());
				callsui::Apply(demoCall_, CallInputList());
				auto *d = new PropertiesDialog(demoCall_, TR("Inputs", "Properties — %1").arg(TR("Inputs", "Call") + " 2"), this,
							       PropsOptions("call"));
				AddCallHeader(*d, demoCall_);
				out.push_back({"call", d});
			}
		}
		QStringList seen;
		for (const Input &in : inputs_) {
			if (seen.contains(in.type) || in.type == "clip" || in.type == "image" || in.type == "color" || in.type == "zoom" ||
			    in.type == "call")
				continue;
			seen << in.type;
			QDialog *d = nullptr;
			if (myobs::IsTitle(in.source))
				d = new titlesui::TitleEditor(in.source, TR("Inputs", "Properties — %1").arg(in.name), this);
			else
				d = new PropertiesDialog(in.source, TR("Inputs", "Properties — %1").arg(in.name), this, PropsOptions(in.type));
			out.push_back({in.type.isEmpty() ? QString("input") : in.type, d});
		}
		for (int i = 0; i < (int)inputs_.size(); i++)
			if (inputs_[i].audio) {
				out.push_back({"audiosettings", new audiodlg::AudioSettingsDialog(sw_, inputs_[i].source, inputs_[i].name,
											   audioui::BusCount(), nullptr, this)});
				break;
			}
		for (auto &d : colorinputui::DemoDialogs(this)) /* «Цвет»: solid and gradient */
			out.push_back(d);
		for (auto &d : titlesui::DesignerDemoDialogs(this)) /* Title Designer: layers, properties, time line */
			out.push_back(d);
		return out;
	}
	void DemoDone()
	{
		if (!demoCall_)
			return;
		myobs::Calls::Get().Detach(demoCall_);
		obs_source_release(demoCall_);
		demoCall_ = nullptr;
	}

	/* Settings → Project «Применить ко всем входам»: «Картинка в кадре» of every input; how many changed */
	int SetFitAll(const QString &fit)
	{
		int n = 0;
		for (int i = 0; i < (int)inputs_.size(); i++) {
			OBSDataAutoRelease s = obs_source_get_settings(inputs_[i].source);
			if (QString::fromUtf8(obs_data_get_string(s, myobs::Switcher::kFitKey)) == fit)
				continue;
			obs_data_set_string(s, myobs::Switcher::kFitKey, fit.toUtf8().constData());
			obs_source_update(inputs_[i].source, s);
			sw_->ApplyFit(i);
			n++;
		}
		if (n)
			SaveInputs();
		return n;
	}

	/* recording / stream started or stopped: the global triggers (polled by the window timer) */
	void CheckGlobalEvents()
	{
		const bool rec = Recording(), live = streams_ && streams_->AnyOn();
		if (rec != wasRecording_)
			sw_->FireGlobalTriggers(rec ? myobs::TriggerEvent::RecordStarted : myobs::TriggerEvent::RecordStopped);
		if (live != wasStreaming_)
			sw_->FireGlobalTriggers(live ? myobs::TriggerEvent::StreamStarted : myobs::TriggerEvent::StreamStopped);
		wasRecording_ = rec;
		wasStreaming_ = live;
		outputsui::FollowShow(live, rec); /* NDI / SRT outputs «with Live» / «with Recording» */
	}

private:

	/* ---- sound routing ---- */

	static uint32_t RoutesFrom(const QJsonObject &o)
	{
		if (o.contains("routes"))
			return (uint32_t)o["routes"].toInt(0x1);
		/* older saves: «ЭФИР» button = Мастер-стрим */
		return o["audioOnAir"].toBool(true) ? 0x1u : 0x0u;
	}

	void SetRoute(int i, int bus, bool on)
	{
		inputs_[i].routes = on ? (inputs_[i].routes | (1u << bus)) : (inputs_[i].routes & ~(1u << bus));
		sw_->SetAudioRoute(i, bus, on);
		SaveInputs();
	}

	double DeviceDelay(const QString &id) const
	{
		return QJsonDocument::fromJson(proj::Store().value("audio/deviceDelay").toByteArray()).object()[id].toDouble(40.0);
	}

	void SetDeviceDelay(const QString &id, double ms)
	{
		QJsonObject o = QJsonDocument::fromJson(proj::Store().value("audio/deviceDelay").toByteArray()).object();
		o[id] = ms;
		proj::Store().setValue("audio/deviceDelay", QJsonDocument(o).toJson(QJsonDocument::Compact));
		auto it = sinks_.find(id);
		if (it != sinks_.end())
			it->second->SetDelayMs(ms);
	}

	/* a device is opened the first time something is sent to it */
	void EnsureSink(const QString &id)
	{
		if (sinks_.count(id))
			return;
		auto sink = std::make_shared<myobs::DeviceSink>(id.toStdString(), DeviceDelay(id));
		sinks_[id] = sink;
		sw_->Audio().AddSink(id.toStdString(), sink);
	}

	void SetInputDevice(int i, const QString &id, bool on)
	{
		if (on) {
			EnsureSink(id);
			if (!inputs_[i].devices.contains(id))
				inputs_[i].devices << id;
		} else {
			inputs_[i].devices.removeAll(id);
		}
		sw_->Audio().SetInputToSink(sw_->InputSource(i), id.toStdString(), on);
		SaveInputs();
	}

	QJsonObject BusSends() const
	{
		return QJsonDocument::fromJson(proj::Store().value("audio/busToDevice").toByteArray()).object();
	}

	void SetBusDevice(int bus, const QString &id, bool on)
	{
		if (on)
			EnsureSink(id);
		sw_->Audio().SetBusToSink(bus, id.toStdString(), on);
		QJsonObject o = BusSends();
		uint32_t mask = (uint32_t)o[id].toInt(0);
		mask = on ? (mask | (1u << bus)) : (mask & ~(1u << bus));
		o[id] = (int)mask;
		proj::Store().setValue("audio/busToDevice", QJsonDocument(o).toJson(QJsonDocument::Compact));
	}

	void RestoreBusSends()
	{
		const QJsonObject o = BusSends();
		for (auto it = o.begin(); it != o.end(); ++it) {
			const uint32_t mask = (uint32_t)it.value().toInt(0);
			if (!mask)
				continue;
			EnsureSink(it.key());
			for (int b = 0; b < myobs::kMaxBuses; b++)
				if (mask & (1u << b))
					sw_->Audio().SetBusToSink(b, it.key().toStdString(), true);
		}
	}

	/* «Микшер»: routing matrix with cubes. Rows: inputs with sound, then the buses.
	 * Columns: buses M / A / B, then every playback device (each device appears by itself). */
	void MixerDialog()
	{
		const std::vector<myobs::AudioDeviceInfo> devices = myobs::ListOutputDevices();
		QDialog d(this);
		d.setWindowTitle(TR("Inputs", "Mixer — sound routing"));
		auto *root = new QVBoxLayout(&d);
		auto *scroll = new QScrollArea(&d);
		scroll->setWidgetResizable(true);
		auto *host = new QWidget(scroll);
		auto *grid = new QGridLayout(host);
		grid->setHorizontalSpacing(6);
		grid->setVerticalSpacing(4);
		scroll->setWidget(host);
		root->addWidget(scroll, 1);
		const int busCount = audioui::BusCount();
		const int devCol0 = 1 + busCount;
		/* headers */
		for (int b = 0; b < busCount; b++) {
			auto *h = new QLabel(b == 0 ? TR("Inputs", "M\nMaster stream") : audioui::BusLetter(b), host);
			h->setAlignment(Qt::AlignCenter);
			grid->addWidget(h, 0, 1 + b);
		}
		for (size_t k = 0; k < devices.size(); k++) {
			const QString id = QString::fromStdString(devices[k].id);
			auto *box = new QWidget(host);
			auto *v = new QVBoxLayout(box);
			v->setContentsMargins(0, 0, 0, 0);
			auto *name = new QLabel(QString::fromStdString(devices[k].name), box);
			name->setWordWrap(true);
			name->setMaximumWidth(140);
			name->setAlignment(Qt::AlignCenter);
			auto *delay = new QSpinBox(box);
			delay->setRange(10, 1000);
			delay->setSuffix(TR("Inputs", " ms"));
			delay->setValue((int)DeviceDelay(id));
			delay->setToolTip(TR("Inputs", "Device delay: lines up the room sound with the screens"));
			connect(delay, &QSpinBox::valueChanged, this, [this, id](int v) { SetDeviceDelay(id, v); });
			v->addWidget(name);
			v->addWidget(delay);
			grid->addWidget(box, 0, devCol0 + (int)k);
		}
		auto cube = [&](bool on, auto onToggle) {
			auto *c = new QPushButton(host);
			c->setObjectName("cube");
			c->setCheckable(true);
			c->setChecked(on);
			c->setFixedSize(26, 26);
			connect(c, &QPushButton::toggled, this, onToggle);
			return c;
		};
		int row = 1;
		for (int i = 0; i < (int)inputs_.size(); i++) {
			if (!inputs_[i].audio)
				continue;
			grid->addWidget(new QLabel(inputs_[i].name, host), row, 0);
			for (int b = 0; b < busCount; b++)
				grid->addWidget(cube((inputs_[i].routes >> b) & 1u, [this, i, b](bool v) {
							SetRoute(i, b, v);
							RebuildTiles();
						}),
						row, 1 + b, Qt::AlignCenter);
			for (size_t k = 0; k < devices.size(); k++) {
				const QString id = QString::fromStdString(devices[k].id);
				grid->addWidget(cube(inputs_[i].devices.contains(id),
						     [this, i, id](bool v) { SetInputDevice(i, id, v); }),
						row, devCol0 + (int)k, Qt::AlignCenter);
			}
			row++;
		}
		auto *sep = new QLabel(TR("Inputs", "Buses → devices"), host);
		sep->setObjectName("mixerSection");
		grid->addWidget(sep, row++, 0, 1, devCol0);
		const QJsonObject sends = BusSends();
		for (int b = 0; b < busCount; b++) {
			grid->addWidget(new QLabel(b == 0 ? TR("Inputs", "Bus M (Master stream)") : TR("Inputs", "Bus ") + audioui::BusLetter(b), host),
					row, 0);
			for (size_t k = 0; k < devices.size(); k++) {
				const QString id = QString::fromStdString(devices[k].id);
				const bool on = ((uint32_t)sends[id].toInt(0) >> b) & 1u;
				grid->addWidget(cube(on, [this, b, id](bool v) { SetBusDevice(b, id, v); }), row,
						devCol0 + (int)k, Qt::AlignCenter);
			}
			row++;
		}
		if (devices.empty())
			grid->addWidget(new QLabel(TR("Inputs", "No sound output devices found."), host), row++, 0, 1, devCol0);
		grid->setRowStretch(row, 1);
		grid->setColumnStretch(devCol0 + (int)devices.size(), 1);
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Close, &d);
		connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
		root->addWidget(bb);
		d.resize(820, 480);
		d.exec();
	}

	/* ---- tabs ---- */

	QString AddTab()
	{
		bool ok = false;
		const QString name =
			QInputDialog::getText(this, TR("Inputs", "New tab"), TR("Inputs", "Name"), QLineEdit::Normal, QString(), &ok).trimmed();
		if (!ok || name.isEmpty() || name == TR("Inputs", "All"))
			return QString();
		for (const Tab &t : tabList_)
			if (t.name == name)
				return name;
		static const char *palette[] = {"#f28c1e", "#3a8ee6", "#3fb950", "#b56ce0", "#e0c13a", "#36c2c2"};
		tabList_.push_back({name, QColor(palette[tabList_.size() % 6])});
		SaveTabs();
		FillTabBar(name);
		return name;
	}

	void TabMenu(int index)
	{
		QMenu menu(this);
		QAction *add = menu.addAction(TR("Inputs", "New tab…"));
		QAction *rename = nullptr, *color = nullptr, *remove = nullptr;
		if (index > 0) {
			menu.addSeparator();
			rename = menu.addAction(TR("Inputs", "Rename…"));
			color = menu.addAction(TR("Inputs", "Colour…"));
			remove = menu.addAction(TR("Inputs", "Delete the tab (the inputs stay)"));
		}
		QAction *chosen = menu.exec(QCursor::pos());
		if (!chosen)
			return;
		if (chosen == add) {
			AddTab();
			return;
		}
		Tab &tab = tabList_[index - 1];
		const QString old = tab.name;
		QString select = old;
		if (chosen == rename) {
			bool ok = false;
			const QString name =
				QInputDialog::getText(this, TR("Inputs", "Rename the tab"), TR("Inputs", "Name"), QLineEdit::Normal, old, &ok)
					.trimmed();
			if (!ok || name.isEmpty() || name == TR("Inputs", "All"))
				return;
			tab.name = name;
			for (Input &in : inputs_)
				if (in.tab == old)
					in.tab = name;
			select = name;
		} else if (chosen == color) {
			const QColor c = QColorDialog::getColor(tab.color, this, TR("Inputs", "Tab colour"));
			if (!c.isValid())
				return;
			tab.color = c;
		} else if (chosen == remove) {
			for (Input &in : inputs_)
				if (in.tab == old)
					in.tab.clear();
			tabList_.erase(tabList_.begin() + (index - 1));
			select.clear();
		}
		SaveTabs();
		SaveInputs();
		FillTabBar(select);
	}

	/* Fills the tab bar, selects `select` (empty = «Все») and rebuilds the tiles. */
	void FillTabBar(const QString &select)
	{
		restoringTabs_ = true;
		while (tabs_->count())
			tabs_->removeTab(0);
		tabs_->addTab(TR("Inputs", "All"));
		int sel = 0;
		for (const Tab &t : tabList_) {
			const int i = tabs_->addTab(t.name);
			tabs_->SetTabColor(i, t.color);
			if (t.name == select)
				sel = i;
		}
		tabs_->setCurrentIndex(sel);
		restoringTabs_ = false;
		proj::Store().setValue("inputs/currentTab", CurrentTab());
		RebuildTiles();
	}

	void SaveTabs()
	{
		QJsonArray arr;
		for (const Tab &t : tabList_)
			arr.append(QJsonObject{{"name", t.name}, {"color", t.color.name()}});
		proj::Store().setValue("inputs/tabs", QJsonDocument(arr).toJson(QJsonDocument::Compact));
	}

	void RestoreTabs()
	{
		const QJsonArray arr = QJsonDocument::fromJson(proj::Store().value("inputs/tabs").toByteArray()).array();
		for (const auto &v : arr)
			tabList_.push_back({v.toObject()["name"].toString(), QColor(v.toObject()["color"].toString())});
		restoringTabs_ = true;
		tabs_->addTab(TR("Inputs", "All"));
		const QString current = proj::Store().value("inputs/currentTab").toString();
		for (const Tab &t : tabList_) {
			const int i = tabs_->addTab(t.name);
			tabs_->SetTabColor(i, t.color);
			if (t.name == current)
				tabs_->setCurrentIndex(i);
		}
		restoringTabs_ = false;
	}

	/* ---- inputs ---- */

	void SaveInputs()
	{
		QJsonArray arr;
		const auto refs = InputRefs();
		for (int i = 0; i < (int)inputs_.size(); i++) {
			const Input &in = inputs_[i];
			OBSDataAutoRelease s = obs_source_get_settings(in.source);
			QJsonObject o;
			o["type"] = in.type;
			o["name"] = in.name;
			o["tab"] = in.tab;
			o["volume"] = (double)obs_source_get_volume(in.source);
			o["routes"] = (int)in.routes;
			o["triggers"] = triggersui::ToJson(sw_->Triggers(i), refs);
			if (const QJsonArray layers = layersui::ToJson(sw_, i); !layers.isEmpty()) /* layers and the base transform */
				o["layers"] = layers;
			const QJsonObject grade = colorui::ToJson(in.source);
			if (!grade.isEmpty())
				o["grade"] = grade;
			if (const QJsonObject key = keyui::ToJson(in.source); !key.isEmpty())
				o["key"] = key;
			if (const QJsonObject face = faceui::ToJson(in.source); !face.isEmpty())
				o["face"] = face;
			o["devices"] = QJsonArray::fromStringList(in.devices);
			o["automix"] = in.automix;
			if (in.audio)
				o["sound"] = sound::InputToJson(sw_->Audio(), in.source);
			o["muted"] = obs_source_muted(in.source);
			if (!in.sourceId.isEmpty())
				o["sourceId"] = in.sourceId;
			o["settings"] = QJsonDocument::fromJson(QByteArray(obs_data_get_json(s))).object();
			arr.append(o);
		}
		proj::Store().setValue("inputs/list", QJsonDocument(arr).toJson(QJsonDocument::Compact));
		proj::Store().setValue("triggers/global", QJsonDocument(triggersui::ToJson(sw_->GlobalTriggers(), refs)).toJson(QJsonDocument::Compact));
	}

	void RestoreInputs()
	{
		const QJsonArray arr = QJsonDocument::fromJson(proj::Store().value("inputs/list").toByteArray()).array();
		/* saved position -> input as restored (null if it could not be created): trigger targets
		 * are saved by position */
		std::vector<triggersui::InputRef> saved;
		std::vector<std::pair<int, QJsonArray>> triggers; /* (restored index, triggers) */
		std::vector<std::pair<int, QJsonArray>> layers;   /* (restored index, layers) */
		restoring_ = true; /* saved inputs keep their own «Картинка в кадре» */
		for (const auto &v : arr) {
			const QJsonObject o = v.toObject();
			const QByteArray json = QJsonDocument(o["settings"].toObject()).toJson(QJsonDocument::Compact);
			OBSDataAutoRelease s = obs_data_create_from_json(json.constData());
			if (Add(o["type"].toString(), o["name"].toString(), s, o["tab"].toString(), o["volume"].toDouble(1.0),
				RoutesFrom(o), o.contains("automix") ? o["automix"].toBool(true) : o["afv"].toBool(true), false, o["devices"].toVariant().toStringList(),
				o["sourceId"].toString())) {
				const int index = (int)inputs_.size() - 1;
				obs_source_set_muted(inputs_[index].source, o["muted"].toBool(false));
				sound::InputFromJson(sw_->Audio(), inputs_[index].source, o["sound"].toObject());
				colorui::FromJson(inputs_[index].source, o["grade"].toObject());
				keyui::FromJson(inputs_[index].source, o["key"].toObject());
				faceui::FromJson(inputs_[index].source, o["face"].toObject());
				saved.push_back({o["name"].toString(), sw_->InputSource(index)});
				triggers.push_back({index, o["triggers"].toArray()});
				if (o.contains("layers"))
					layers.push_back({index, o["layers"].toArray()});
			} else {
				saved.push_back({o["name"].toString(), nullptr});
			}
		}
		restoring_ = false;
		for (auto &[index, json] : triggers)
			sw_->SetTriggers(index, triggersui::FromJson(json, saved));
		sw_->SetGlobalTriggers(triggersui::FromJson(QJsonDocument::fromJson(proj::Store().value("triggers/global").toByteArray()).array(), saved));
		{ /* layers: the inputs they show exist now */
			std::vector<obs_source_t *> bySaved;
			for (const auto &r : saved)
				bySaved.push_back(r.source);
			for (auto &[index, json] : layers)
				layersui::FromJson(sw_, index, json, bySaved);
		}
		for (const Input &in : inputs_) /* ducking targets of calls exist now */
			if (in.type == "call" && myobs::Calls::IsCall(in.source))
				callsui::Apply(in.source, CallInputList());
	}

	myobs::Switcher *sw_;
	unsigned refreshN_ = 0;
	bool restoring_ = false; /* RestoreInputs: inputs of the project, not new ones */
	bool wasRecording_ = false, wasStreaming_ = false;
	std::map<obs_source_t *, bool> guestThere_; /* calls: the guest was connected (GuestJoined / GuestLeft) */
	std::vector<Input> inputs_;
	std::vector<Tab> tabList_;
	std::vector<InputTile *> tiles_;
	std::vector<int> tileInput_;
	ColorTabBar *tabs_ = nullptr;
	QWidget *host_ = nullptr;
	QGridLayout *grid_ = nullptr;
	QSpinBox *fadeMs_ = nullptr;
	QLabel *status_ = nullptr;
	encoderui::Link *encoder_ = nullptr; /* MyOBS Encoder (encoder_ui.hpp) */
	int columns_ = 0;
	std::map<QString, std::shared_ptr<myobs::DeviceSink>> sinks_;
	std::unique_ptr<ScreenOutputs> screens_;
	std::shared_ptr<myobs::Recorder> recorder_ = std::make_shared<myobs::Recorder>();
	struct InputRec {
		std::shared_ptr<myobs::InputRecorder> rec;
		qint64 start = 0;
	};
	std::map<obs_source_t *, InputRec> inputRec_; /* per-input recordings by input */
	std::vector<QThread *> stoppers_;            /* recordings being finished in the background */
	int savingProgram_ = 0;
	std::map<obs_source_t *, int> savingInputs_;
	transui::TransitionBar *transBar_ = nullptr;
	layersui::LayersWindow *layersWin_ = nullptr;
	colorui::ColorPanel *colorWin_ = nullptr;
	takeui::DefaultBar *takeBar_ = nullptr;
	QScrollArea *scroll_ = nullptr; /* the tiles area */
	QPushButton *addSources_ = nullptr; /* «+ Источники ▴» */
	struct AddItem {
		QString type, text, tip;
		std::function<void()> run;
	};
	std::vector<AddItem> addItems_; /* its menu: Клип … Микрофон */
	QPushButton *layersBtn_ = nullptr, *colorBtn_ = nullptr;
	QString recordTip_;
	overlaysui::OverlayBar *overlayBar_ = nullptr;
	screensui::Strip *screenStrip_ = nullptr;
	appstreams::StateButton *recordBtn_ = nullptr;
	appstreams::StreamControl *streams_ = nullptr;
	QPushButton *mixerBtn_ = nullptr;
	QPushButton *tileSoundBtn_ = nullptr;
	QTimer *saveTimer_ = nullptr;
	qint64 recordStart_ = 0;
	bool restoringTabs_ = false;
	qint64 callsRefreshedAt_ = 0;
	QFrame *dropMarker_ = nullptr; /* tile drag: the insertion line */
	QLabel *dragGhost_ = nullptr;  /* tile drag: «N · name» at the cursor */
};
