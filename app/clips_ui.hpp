/* Clips in the interface: the seek bar under PREVIEW (and the read-only one under PROGRAM), the
 * thin progress line on clip tiles, the play mode list and the clip commands (category «Клипы»).
 *
 * The bar works on the clip itself (core/clipcontrol.hpp): dragging the track moves the play head
 * frame by frame (the clip stands while dragged - no sound), the yellow brackets are the in / out
 * points (Resolume style), the buttons restart / step / play / set the points. Going on air
 * continues from where the head stands; off-air modes are kept (see plugins/myobs-clip). */
#pragma once

#include "i18n.hpp"
#include "glyphs.hpp"

#include <obs.hpp>

#include "clipcontrol.hpp"
#include "clipkeys.hpp"
#include "commands.hpp"
#include "switcher.hpp"

#include <QAbstractItemView>
#include <QComboBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <string>

namespace clipsui {

namespace clip = myobs::clip;

inline QString Tc(long long frame, double fps)
{
	return QString::fromStdString(clip::Timecode(frame, fps));
}

/* the time left as the operator reads it: −00:12 (seconds), frames only in the last second */
inline QString Left(double sec, double fps)
{
	return QString::fromUtf8("−") + Tc((long long)std::llround(sec * std::max(fps, 1.0)), fps);
}

/* the rule of the two clip settings, as the operator reads it (properties window, tile tool tips) */
inline QString OffAirRule()
{
	return TR("Clips", "The play mode works on air only. Off air the clip plays only with «Keep playing», or when you play it "
			   "yourself: ▶ under Preview, clip/play, media/play or a trigger — then it plays off air until it goes on air. "
			   "A clip sent to a screen plays there by the screen's own rule; an overlay on air is on air.");
}

/* the play modes as listed (once, loop, ping-pong, reverse, reverse loop) */
inline void FillModes(QComboBox *c)
{
	c->addItem(TR("Clips", "Once"));
	c->addItem(TR("Clips", "Loop"));
	c->addItem(TR("Clips", "Ping-pong"));
	c->addItem(TR("Clips", "Reverse"));
	c->addItem(TR("Clips", "Reverse loop"));
	c->setItemData(0, TR("Clips", "Plays from the in point to the out point and stops («video ended» triggers)"), Qt::ToolTipRole);
	c->setItemData(1, TR("Clips", "Plays between the in and out points again and again"), Qt::ToolTipRole);
	c->setItemData(2, TR("Clips", "Forward to the out point, back to the in point, forward again… (sound backwards too)"),
		       Qt::ToolTipRole);
	c->setItemData(3, TR("Clips", "Backwards from the out point to the in point and stops (sound backwards)"), Qt::ToolTipRole);
	c->setItemData(4, TR("Clips", "Backwards between the out and in points again and again"), Qt::ToolTipRole);
}
inline int ModeIndex(int mode, bool loop)
{
	return mode == clip::PingPong ? 2 : mode == clip::Reverse ? (loop ? 4 : 3) : (loop ? 1 : 0);
}
inline void ModeOf(int index, int &mode, bool &loop)
{
	static const int modes[5] = {clip::Forward, clip::Forward, clip::PingPong, clip::Reverse, clip::Reverse};
	static const bool loops[5] = {false, true, true, false, true};
	index = std::clamp(index, 0, 4);
	mode = modes[index];
	loop = loops[index];
}
inline QString LongGopTip(int gop)
{
	return TR("Clips", "Key frame every %1 frames (long GOP): backwards the clip decodes a whole GOP for each "
			   "piece and may stutter. For reverse and ping-pong export the file with a key frame every "
			   "10–25 frames.")
		.arg(gop);
}

/* ---- the thin progress line on a clip tile (under the picture) ---- */

class ProgressLine : public QWidget {
public:
	explicit ProgressLine(QWidget *parent) : QWidget(parent)
	{
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}
	void Set(double frac, bool red)
	{
		frac = std::clamp(frac, 0.0, 1.0);
		if (std::fabs(frac - frac_) < 0.002 && red == red_)
			return;
		frac_ = frac;
		red_ = red;
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.fillRect(rect(), QColor("#2a2d33"));
		p.fillRect(QRect(0, 0, (int)std::lround(width() * frac_), height()), red_ ? QColor("#ff3b30") : QColor("#f2b01e"));
	}

private:
	double frac_ = -1.0;
	bool red_ = false;
};

/* ---- the track: play head, played part, in / out brackets ---- */

class SeekTrack : public QWidget {
public:
	/* onAir: the Program bar - a drag only shows where it will go (a ghost head or bracket with the time);
	 * the clip jumps there when the mouse is let go; no wheel or arrow keys (a stray scroll would hold the
	 * clip on air); Esc while dragging cancels */
	SeekTrack(bool interactive, QColor accent, QWidget *parent, bool onAir = false)
		: QWidget(parent),
		  interactive_(interactive),
		  onAir_(onAir),
		  accent_(accent)
	{
		setMinimumHeight(30);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		if (interactive_) {
			setCursor(Qt::PointingHandCursor);
			setFocusPolicy(Qt::ClickFocus);
			setMouseTracking(true);
			if (onAir_)
				setToolTip(TR("Clips", "On air: drag the head or click — the clip jumps there when you let go (until then only the place and its time are shown)\n"
						       "Yellow brackets [ ] — in and out points: drag them, they change when you let go; double click — remove\n"
						       "I / O — in / out point at the current frame; Esc while dragging — cancel"));
			else
				setToolTip(TR("Clips", "Drag — move through the clip (the picture follows frame by frame, no sound)\n"
						       "Yellow brackets [ ] — in and out points: drag them; double click — remove\n"
						       "Wheel or ← → — one frame; I / O — in / out point at the current frame\n"
						       "On air the clip continues from where it stands"));
		}
	}
	QSize sizeHint() const override { return QSize(300, 30); }

	void SetSource(obs_source_t *s)
	{
		if (s != source_.Get()) {
			if (drag_ == Drag::Head && source_ && !onAir_)
				clip::Scrub(source_, false);
			drag_ = Drag::None;
			pending_ = -1;
			source_ = s;
			update();
		}
	}
	void SetInfo(const clip::Info &i)
	{
		if (i.frame == info_.frame && i.in == info_.in && i.out == info_.out && i.count == info_.count &&
		    i.mode == info_.mode && i.ok == info_.ok)
			return;
		info_ = i;
		update();
	}
	obs_source_t *Source() const { return source_; }

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		const QRectF all = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor("#15171b"));
		p.drawRect(all);
		if (!info_.ok || info_.count <= 0)
			return;
		const QRectF bar(kPad, 9, width() - 2 * kPad, height() - 15);
		const double xIn = X(info_.InFrame()), xOut = X(info_.OutFrame() + 1), xHead = X(info_.frame) + Fw() / 2;
		p.fillRect(bar, QColor("#24272d"));                                       /* outside the range */
		p.fillRect(QRectF(xIn, bar.top(), xOut - xIn, bar.height()), QColor("#3a404a")); /* in the range */
		/* played part of the range (backwards: from the out point) */
		QColor played = accent_;
		played.setAlpha(170);
		if (info_.mode == clip::Reverse)
			p.fillRect(QRectF(xHead, bar.top(), xOut - xHead, bar.height()), played);
		else
			p.fillRect(QRectF(xIn, bar.top(), xHead - xIn, bar.height()), played);
		/* in / out brackets */
		const QColor y("#ffd34d");
		auto bracket = [&](double x, int dir) { /* dir +1: [ (opens to the right), -1: ] */
			p.fillRect(QRectF(x - (dir > 0 ? 0 : 3), 3, 3, height() - 6), y);
			p.fillRect(QRectF(dir > 0 ? x : x - 8, 3, 8, 3), y);
			p.fillRect(QRectF(dir > 0 ? x : x - 8, height() - 6, 8, 3), y);
		};
		bracket(xIn, 1);
		bracket(xOut, -1);
		/* play head */
		p.fillRect(QRectF(xHead - 1, 2, 2, height() - 4), Qt::white);
		QPainterPath tri;
		tri.moveTo(xHead - 5, 1);
		tri.lineTo(xHead + 5, 1);
		tri.lineTo(xHead, 7);
		tri.closeSubpath();
		p.setBrush(Qt::white);
		p.drawPath(tri);
		/* on air, while dragging: where the head or the bracket will go, and its time */
		if (onAir_ && drag_ != Drag::None && pending_ >= 0) {
			const double gx = drag_ == Drag::Head ? X(pending_) + Fw() / 2 : X(pending_);
			const QColor g = drag_ == Drag::Head ? QColor("#7fd3ff") : QColor("#ffd34d");
			p.setPen(QPen(g, 2, Qt::DashLine));
			p.drawLine(QPointF(gx, 1), QPointF(gx, height() - 1));
			const long long f = drag_ == Drag::Out ? std::max(0LL, pending_ - 1) : pending_;
			const QString t = Tc(f, info_.fps);
			QFont fnt = font();
			fnt.setBold(true);
			p.setFont(fnt);
			const QFontMetrics fm(fnt);
			const int tw = fm.horizontalAdvance(t) + 8;
			const double tx = std::clamp(gx + 6, 0.0, (double)width() - tw);
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 200));
			p.drawRect(QRectF(tx, 9, tw, fm.height()));
			p.setPen(g);
			p.drawText(QRectF(tx, 9, tw, fm.height()), Qt::AlignCenter, t);
		}
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		if (!interactive_ || !source_ || !info_.ok || e->button() != Qt::LeftButton)
			return;
		const double x = e->position().x();
		const double dIn = std::fabs(x - X(info_.InFrame())), dOut = std::fabs(x - X(info_.OutFrame() + 1));
		if (std::min(dIn, dOut) <= kGrab) {
			drag_ = dIn < dOut || (dIn == dOut && x < X(info_.InFrame())) ? Drag::In : Drag::Out;
			MoveBracket(x);
			return;
		}
		drag_ = Drag::Head;
		if (onAir_) {
			pending_ = FrameAt(x);
			update();
			return;
		}
		clip::Scrub(source_, true);
		clip::SeekFrame(source_, FrameAt(x));
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (!interactive_ || !info_.ok)
			return;
		const double x = e->position().x();
		if (drag_ == Drag::None) {
			const bool onBracket = std::fabs(x - X(info_.InFrame())) <= kGrab || std::fabs(x - X(info_.OutFrame() + 1)) <= kGrab;
			setCursor(onBracket ? Qt::SizeHorCursor : Qt::PointingHandCursor);
			return;
		}
		if (!source_)
			return;
		if (drag_ == Drag::Head) {
			if (onAir_) {
				pending_ = FrameAt(x);
				update();
			} else {
				clip::SeekFrame(source_, FrameAt(x));
			}
		} else {
			MoveBracket(x);
		}
	}
	void mouseReleaseEvent(QMouseEvent *) override
	{
		if (onAir_ && source_ && pending_ >= 0) {
			if (drag_ == Drag::Head)
				clip::SeekFrame(source_, pending_); /* the clip goes on playing from there */
			else if (drag_ != Drag::None)
				ApplyBracket(pending_);
		} else if (drag_ == Drag::Head && source_ && !onAir_) {
			clip::Scrub(source_, false);
		}
		drag_ = Drag::None;
		pending_ = -1;
		update();
	}
	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		if (!interactive_ || !source_ || !info_.ok)
			return;
		const double x = e->position().x();
		if (std::fabs(x - X(info_.InFrame())) <= kGrab)
			clip::SetIn(source_, -1);
		else if (std::fabs(x - X(info_.OutFrame() + 1)) <= kGrab)
			clip::SetOut(source_, -1);
	}
	void wheelEvent(QWheelEvent *e) override
	{
		if (!interactive_ || !source_ || onAir_) /* on air: a stray scroll must not hold the clip */
			return;
		const int d = e->angleDelta().y() + e->angleDelta().x();
		if (d)
			clip::Step(source_, d > 0 ? 1 : -1);
		e->accept();
	}
	void keyPressEvent(QKeyEvent *e) override
	{
		if (!interactive_ || !source_) {
			QWidget::keyPressEvent(e);
			return;
		}
		if (onAir_ && e->key() == Qt::Key_Escape && drag_ != Drag::None) { /* cancel the drag */
			drag_ = Drag::None;
			pending_ = -1;
			update();
			e->accept();
			return;
		}
		if (onAir_ && (e->key() == Qt::Key_Left || e->key() == Qt::Key_Right)) { /* steps: the -1 / +1 buttons */
			QWidget::keyPressEvent(e);
			return;
		}
		switch (e->key()) {
		case Qt::Key_I:
			clip::SetIn(source_, clip::Get(source_).frame);
			break;
		case Qt::Key_O:
			clip::SetOut(source_, clip::Get(source_).frame);
			break;
		case Qt::Key_Left:
			clip::Step(source_, -1);
			break;
		case Qt::Key_Right:
			clip::Step(source_, 1);
			break;
		default:
			QWidget::keyPressEvent(e);
			return;
		}
		e->accept();
	}

private:
	enum class Drag { None, Head, In, Out };
	static constexpr double kPad = 8.0, kGrab = 7.0;

	double Fw() const { return info_.count > 0 ? (width() - 2 * kPad) / (double)info_.count : 0.0; }
	double X(long long frame) const { return kPad + frame * Fw(); }
	long long FrameAt(double x) const
	{
		if (info_.count <= 0)
			return 0;
		return std::clamp((long long)std::floor((x - kPad) / std::max(Fw(), 1e-9)), 0LL, info_.count - 1);
	}
	void MoveBracket(double x)
	{
		/* the bracket stands on the edge between two frames */
		const long long edge = std::clamp((long long)std::llround((x - kPad) / std::max(Fw(), 1e-9)), 0LL, info_.count);
		if (onAir_) { /* shown only; it changes when the mouse is let go */
			pending_ = drag_ == Drag::In ? std::min(edge, info_.OutFrame()) : std::max(edge, info_.InFrame() + 1);
			update();
			return;
		}
		ApplyBracket(edge);
	}
	void ApplyBracket(long long edge)
	{
		if (drag_ == Drag::In) {
			clip::SetInOut(source_, std::min(edge, info_.OutFrame()), info_.out);
		} else {
			const long long out = std::max(edge - 1, info_.InFrame());
			clip::SetInOut(source_, info_.in, out >= info_.Last() ? -1 : out);
		}
		info_ = clip::Get(source_);
		update();
	}

	bool interactive_;
	bool onAir_ = false;
	long long pending_ = -1; // on air, while dragging: the frame (head) or edge (bracket) it will go to
	QColor accent_;
	OBSSource source_;
	clip::Info info_;
	Drag drag_ = Drag::None;
};

/* ---- the bar under a monitor ---- */

class ClipBar : public QWidget {
public:
	/* preview: everything; program: position, time left (big, red in the last 10 s), mode */
	ClipBar(bool preview, QWidget *parent) : QWidget(parent), preview_(preview)
	{
		setObjectName(preview ? "clipBarPreview" : "clipBarProgram");
		auto *outer = new QVBoxLayout(this);
		outer->setContentsMargins(0, 0, 0, 0);
		stack_ = new QStackedWidget(this);
		outer->addWidget(stack_);
		if (preview)
			PreviewBar() = this; /* the editing keys (clip/jog, clip/nudge …) write their notes here */
		/* no caption in the main window while there is no clip (only a tooltip) */
		empty_ = new QLabel(stack_);
		empty_->setToolTip(preview ? TR("Clips", "Seek bar: put a clip into Preview") : TR("Clips", "No clip on air"));
		empty_->setAlignment(Qt::AlignCenter);
		empty_->setWordWrap(true);
		empty_->setStyleSheet("color:#6b7280;");
		stack_->addWidget(empty_);

		auto *page = new QWidget(stack_);
		auto *v = new QVBoxLayout(page);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(3);
		track_ = new SeekTrack(true, preview ? QColor("#f28c1e") : QColor("#e0312b"), page, !preview);
		v->addWidget(track_);
		auto *row = new QHBoxLayout();
		row->setSpacing(4);
		{ /* the same controls under Preview and Program (on air they act on the clip on air) */
			auto button = [&](const QString &text, const QString &tip, auto fn) {
				auto *b = new QPushButton(text, page);
				b->setObjectName("clipButton");
				b->setStyleSheet("QPushButton#clipButton { font-size: 14px; font-weight: bold; padding: 2px 8px; }");
				b->setToolTip(tip);
				b->setFocusPolicy(Qt::NoFocus);
				b->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
				connect(b, &QPushButton::clicked, this, [this, fn]() {
					if (obs_source_t *s = track_->Source())
						fn(s);
					Refresh();
				});
				row->addWidget(b);
				return b;
			};
			glyphs::Set(button(QString(), TR("Clips", "From the start (in point; reverse — out point)"),
					   [](obs_source_t *s) { obs_source_media_restart(s); }),
				    glyphs::G::ToStart, 14, QColor("#d8dade"));
			button("-1", TR("Clips", "One frame back (pauses)"), [](obs_source_t *s) { clip::Step(s, -1); });
			play_ = button(QString(), TR("Clips", "Play / pause"), [](obs_source_t *s) {
				const clip::Info i = clip::Get(s);
				obs_source_media_play_pause(s, i.playing);
			});
			glyphs::Set(play_, glyphs::G::Play, 14, QColor("#d8dade"));
			button("+1", TR("Clips", "One frame forward (pauses)"), [](obs_source_t *s) { clip::Step(s, 1); });
			button("[", TR("Clips", "In point at the current frame (key I on the track)"),
			       [](obs_source_t *s) { clip::SetIn(s, clip::Get(s).frame); });
			button("]", TR("Clips", "Out point at the current frame (key O on the track)"),
			       [](obs_source_t *s) { clip::SetOut(s, clip::Get(s).frame); });
			button(QString::fromUtf8("[ ✕ ]"), TR("Clips", "Remove the in and out points (the whole clip plays)"),
			       [](obs_source_t *s) { clip::SetInOut(s, 0, -1); });
			mode_ = new QComboBox(page);
			mode_->setFocusPolicy(Qt::NoFocus);
			FillModes(mode_);
			mode_->setToolTip(TR("Clips", "Play mode"));
			connect(mode_, &QComboBox::activated, this, [this](int index) {
				int m;
				bool loop;
				ModeOf(index, m, loop);
				if (obs_source_t *s = track_->Source())
					clip::SetMode(s, m, loop);
			});
			row->addWidget(mode_);
		}
		gop_ = new QLabel(QString::fromUtf8("⚠ GOP"), page);
		gop_->setStyleSheet("color:#f2b01e;");
		gop_->hide();
		row->addWidget(gop_);
		note_ = new QLabel(page);
		note_->setStyleSheet("color:#f2b01e; font-weight: bold;");
		note_->setWordWrap(true);
		note_->hide();
		row->addWidget(note_, 1);
		noteTimer_ = new QTimer(this);
		noteTimer_->setSingleShot(true);
		connect(noteTimer_, &QTimer::timeout, note_, &QLabel::hide);
		row->addStretch(1);
		/* the times: at the end of the buttons row, or on a line of their own when the bar is narrow */
		timeBox_ = new QWidget(page);
		auto *tb = new QHBoxLayout(timeBox_);
		tb->setContentsMargins(0, 0, 0, 0);
		tb->setSpacing(6);
		tb->addStretch(1);
		time_ = new QLabel(timeBox_);
		time_->setStyleSheet("color:#c9d1d9; font-family: Consolas, monospace;");
		time_->setToolTip(TR("Clips", "Current position / length of the clip (minutes:seconds:frames)"));
		tb->addWidget(time_);
		left_ = new QLabel(timeBox_);
		left_->setToolTip(TR("Clips", "Time left to the out point (red in the last 10 seconds)"));
		tb->addWidget(left_);
		row_ = row;
		page_ = v;
		row->addWidget(timeBox_);
		v->addLayout(row);
		stack_->addWidget(page);
		SetLeftStyle(false);
		time_->setText("00:00:00 / 00:00:00");
		left_->setText(QString::fromUtf8("−00:00:00"));
	}

	/* the width the bar needs with everything on one line */
	int WideWidth() const
	{
		/* measured now: the texts change (mode name, times) */
		const int row = row_->sizeHint().width(), times = timeBox_->sizeHint().width();
		return (compact_ ? row + times + row_->spacing() : row) + 8;
	}
	/* narrow: the times go to a line of their own (nothing is ever cut off) */
	void SetCompact(bool on)
	{
		if (on == compact_)
			return;
		compact_ = on;
		if (on) {
			row_->removeWidget(timeBox_);
			page_->addWidget(timeBox_);
		} else {
			page_->removeWidget(timeBox_);
			row_->addWidget(timeBox_);
		}
		stack_->setMinimumHeight(0);
		updateGeometry();
	}
	int NeededWidth() const
	{
		return compact_ ? std::max(row_->sizeHint().width(), timeBox_->sizeHint().width()) + 8 : WideWidth();
	}

	/* the input in this monitor (any type; the bar shows itself for clips) */
	void SetSource(obs_source_t *s)
	{
		if (!clip::IsClip(s))
			s = nullptr;
		track_->SetSource(s);
		Refresh();
	}

	void Refresh()
	{
		obs_source_t *s = track_->Source();
		const clip::Info i = clip::Get(s);
		stack_->setCurrentIndex(s ? 1 : 0);
		if (!s)
			return;
		track_->SetInfo(i);
		const QString t = i.ok ? Tc(i.frame, i.fps) + " / " + Tc(i.count, i.fps) : QString("--:--:-- / --:--:--");
		if (time_->text() != t)
			time_->setText(t);
		const double rem = i.Remaining();
		const QString l = i.ok ? Left(rem, i.fps) : QString();
		if (left_->text() != l)
			left_->setText(l);
		/* red: the clip will end (once, reverse once) within 10 s; repeating modes never end */
		SetLeftStyle(i.ok && rem < 10.0 && !i.ended && i.WillEnd());
		const bool longGop = i.ok && i.LongGop() && i.mode != clip::Forward;
		if (gop_->isVisible() != longGop) {
			gop_->setVisible(longGop);
			gop_->setToolTip(LongGopTip(i.gop));
		}
		if (play_) {
			if (playShown_ != (int)i.playing) {
				playShown_ = (int)i.playing;
				glyphs::Set(play_, i.playing ? glyphs::G::Pause : glyphs::G::Play, 14, QColor("#d8dade"));
			}
		}
		if (mode_ && !mode_->view()->isVisible()) {
			const int mi = ModeIndex(i.mode, i.loop);
			if (mode_->currentIndex() != mi) {
				const QSignalBlocker block(mode_);
				mode_->setCurrentIndex(mi);
			}
		}
		if (modeText_) {
			const QString m = ModeName(i);
			if (modeText_->text() != m)
				modeText_->setText(m);
		}
	}

	/* the Preview bar (the editing keys' notes) */
	static QPointer<ClipBar> &PreviewBar()
	{
		static QPointer<ClipBar> bar;
		return bar;
	}

	/* a short note in the bar for 3 s (e.g. «the clip is on air: the keys do nothing») */
	void Note(const QString &text)
	{
		if (!note_)
			return;
		note_->setText(text);
		note_->setToolTip(text);
		note_->show();
		noteTimer_->start(3000);
	}

	static QString ModeName(const clip::Info &i)
	{
		switch (ModeIndex(i.mode, i.loop)) {
		case 1:
			return TR("Clips", "Loop");
		case 2:
			return TR("Clips", "Ping-pong");
		case 3:
			return TR("Clips", "Reverse");
		case 4:
			return TR("Clips", "Reverse loop");
		default:
			return TR("Clips", "Once");
		}
	}

private:
	void SetLeftStyle(bool red)
	{
		if (red == red_ && !left_->styleSheet().isEmpty())
			return;
		red_ = red;
		left_->setStyleSheet(QString("font-family: Consolas, monospace; font-weight: bold; font-size: %1px; color: %2;")
					     .arg(preview_ ? 15 : 19)
					     .arg(red ? "#ff3b30" : "#e6edf3"));
	}

	bool preview_;
	bool red_ = false;
	QStackedWidget *stack_ = nullptr;
	QLabel *empty_ = nullptr;
	SeekTrack *track_ = nullptr;
	QPushButton *play_ = nullptr;
	int playShown_ = -1;
	QComboBox *mode_ = nullptr;
	QLabel *modeText_ = nullptr;
	QLabel *gop_ = nullptr;
	QLabel *note_ = nullptr;
	QTimer *noteTimer_ = nullptr;
	QLabel *time_ = nullptr;
	QLabel *left_ = nullptr;
	QWidget *timeBox_ = nullptr;
	QHBoxLayout *row_ = nullptr;
	QVBoxLayout *page_ = nullptr;
	bool compact_ = false;
};

/* the two bars, each under its monitor: as wide as the picture (at least as wide as its buttons need),
 * centred under it */
class ClipRow : public QWidget {
public:
	ClipRow(QWidget *previewMonitor, QWidget *programMonitor, QWidget *parent)
		: QWidget(parent),
		  pvMon_(previewMonitor),
		  pgMon_(programMonitor)
	{
		preview_ = new ClipBar(true, this);
		program_ = new ClipBar(false, this);
		setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
		setFixedHeight(std::max(preview_->sizeHint().height(), program_->sizeHint().height()));
	}
	void Refresh(obs_source_t *preview, obs_source_t *program)
	{
		preview_->SetSource(preview);
		program_->SetSource(program);
		Place();
	}
	ClipBar *PreviewBar() const { return preview_; }

protected:
	void resizeEvent(QResizeEvent *) override { Place(); }

private:
	void Place()
	{
		const int half = (width() - 8) / 2;
		/* one line when the half is wide enough, else the times on a second line */
		preview_->SetCompact(preview_->WideWidth() > half);
		program_->SetCompact(program_->WideWidth() > half);
		const int h = std::max(preview_->sizeHint().height(), program_->sizeHint().height());
		if (height() != h)
			setFixedHeight(h);
		auto put = [this, h](ClipBar *bar, QWidget *mon, int lo, int hi) {
			int x = lo, w = hi - lo;
			if (mon && mon->isVisible() && window()) {
				const QPoint at = mapFrom(window(), mon->mapTo(window(), QPoint(0, 0)));
				const int want = std::min(hi - lo, std::max(mon->width(), bar->NeededWidth()));
				x = std::clamp(at.x() + mon->width() / 2 - want / 2, lo, hi - want);
				w = want;
			}
			const QRect g(x, 0, w, h);
			if (bar->geometry() != g)
				bar->setGeometry(g);
		};
		put(preview_, pvMon_, 0, half);
		put(program_, pgMon_, width() - half, width());
	}

	QPointer<QWidget> pvMon_, pgMon_;
	ClipBar *preview_;
	ClipBar *program_;
};

/* ---- commands (category «Клипы») ---- */

/* the clip input of argument i: a number from 1, a name, «preview» / «program» (also missing = preview) */
inline obs_source_t *ClipArg(myobs::Switcher *sw, const myobs::CommandArgs &a, size_t i)
{
	int index = -1;
	if (i >= a.size()) {
		index = sw->Preview();
	} else if (a[i].isNumber) {
		index = (int)std::lround(a[i].number) - 1;
	} else {
		const QString name = QString::fromStdString(a[i].text).trimmed();
		if (name.isEmpty() || name.compare("preview", Qt::CaseInsensitive) == 0 || name == QString::fromUtf8("превью"))
			index = sw->Preview();
		else if (name.compare("program", Qt::CaseInsensitive) == 0 || name == QString::fromUtf8("эфир"))
			index = sw->Program();
		else {
			for (int k = 0; k < sw->InputCount() && index < 0; k++)
				if (QString::fromStdString(sw->InputName(k)) == name)
					index = k;
			for (int k = 0; k < sw->InputCount() && index < 0; k++)
				if (QString::fromStdString(sw->InputName(k)).compare(name, Qt::CaseInsensitive) == 0)
					index = k;
			bool isNumber = false;
			const int n = name.toInt(&isNumber) - 1;
			if (index < 0 && isNumber)
				index = n;
		}
	}
	if (index < 0 || index >= sw->InputCount())
		return nullptr;
	obs_source_t *s = sw->InputSource(index);
	return clip::IsClip(s) ? s : nullptr;
}

/* in / out point: set (current frame), clear, or a time */
inline bool InOutCommand(obs_source_t *s, const myobs::CommandArgs &a, bool in)
{
	const clip::Info i = clip::Get(s);
	if (!i.ok)
		return false;
	const std::string what = myobs::ArgText(a, 1, "set");
	long long frame = i.frame;
	if (what == "clear")
		frame = -1;
	else if (what != "set" && !clip::ParseTime(what, i.fps, frame))
		return false;
	if (in)
		clip::SetIn(s, frame);
	else
		clip::SetOut(s, frame);
	return true;
}

inline void RegisterCommands(myobs::Switcher *sw)
{
	using myobs::CommandArgs;
	myobs::CommandBus &bus = myobs::Commands();
	bus.Register("clip/play", [sw](const CommandArgs &a) {
		obs_source_t *s = ClipArg(sw, a, 0);
		if (s)
			obs_source_media_play_pause(s, false);
		return s != nullptr;
	});
	bus.Register("clip/pause", [sw](const CommandArgs &a) {
		obs_source_t *s = ClipArg(sw, a, 0);
		if (s)
			obs_source_media_play_pause(s, true);
		return s != nullptr;
	});
	bus.Register("clip/toggle", [sw](const CommandArgs &a) {
		obs_source_t *s = ClipArg(sw, a, 0);
		if (s)
			obs_source_media_play_pause(s, clip::Get(s).playing);
		return s != nullptr;
	});
	bus.Register("clip/restart", [sw](const CommandArgs &a) {
		obs_source_t *s = ClipArg(sw, a, 0);
		if (s)
			obs_source_media_restart(s);
		return s != nullptr;
	});
	bus.Register("clip/seek", [sw](const CommandArgs &a) {
		obs_source_t *s = ClipArg(sw, a, 0);
		const clip::Info i = clip::Get(s);
		long long frame = 0;
		if (!s || !i.ok || !clip::ParseTime(myobs::ArgText(a, 1), i.fps, frame))
			return false;
		clip::SeekFrame(s, frame);
		return true;
	});
	bus.Register("clip/step", [sw](const CommandArgs &a) {
		obs_source_t *s = ClipArg(sw, a, 0);
		if (s)
			clip::Step(s, myobs::ArgInt(a, 1, 1));
		return s != nullptr;
	});
	bus.Register("clip/in", [sw](const CommandArgs &a) {
		obs_source_t *s = ClipArg(sw, a, 0);
		return s && InOutCommand(s, a, true);
	});
	bus.Register("clip/out", [sw](const CommandArgs &a) {
		obs_source_t *s = ClipArg(sw, a, 0);
		return s && InOutCommand(s, a, false);
	});
	bus.Register("clip/mode", [sw](const CommandArgs &a) {
		obs_source_t *s = ClipArg(sw, a, 0);
		int mode = 0;
		bool loop = false;
		if (!s || !clip::ParseMode(myobs::ArgText(a, 1), mode, loop))
			return false;
		clip::SetMode(s, mode, loop);
		return true;
	});

	/* editing keys (J / K / L, arrows, I / O, Home / End; core/editkeys.hpp): the clip in PREVIEW only, never on air */
	namespace keys = myobs::clipkeys;
	auto done = [](keys::Result r) {
		if (r == keys::Result::OnAir) {
			if (ClipBar *bar = ClipBar::PreviewBar())
				bar->Note(TR("Clips", "The clip in Preview is on air too — the keys do not touch it"));
		}
		if (ClipBar *bar = ClipBar::PreviewBar())
			bar->Refresh();
		return r == keys::Result::Done;
	};
	bus.Register("clip/jog", [sw, done](const CommandArgs &a) {
		const std::string w = myobs::ArgText(a, 0, "toggle");
		const keys::Jog op = w == "back"      ? keys::Jog::Back
				     : w == "stop"    ? keys::Jog::Stop
				     : w == "forward" ? keys::Jog::Forward
						      : keys::Jog::Toggle;
		return done(keys::DoJog(*sw, op));
	});
	bus.Register("clip/nudge", [sw, done](const CommandArgs &a) { return done(keys::Nudge(*sw, myobs::ArgInt(a, 0, 1))); });
	bus.Register("clip/mark", [sw, done](const CommandArgs &a) { return done(keys::Mark(*sw, myobs::ArgText(a, 0, "in") != "out")); });
	bus.Register("clip/unmark", [sw, done](const CommandArgs &a) {
		return done(keys::Mark(*sw, myobs::ArgText(a, 0, "in") != "out", true));
	});
	bus.Register("clip/goto", [sw, done](const CommandArgs &a) { return done(keys::GoTo(*sw, myobs::ArgText(a, 0, "in") != "out")); });
}

} // namespace clipsui
