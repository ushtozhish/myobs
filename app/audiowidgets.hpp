/* MyOBS sound widgets, shared by the input tiles and the mixer panel.
 *
 * InputAudio  - meter source of one input (stereo peaks before the fader and to the mix, polled once per
 *               window tick).
 * FaderWidget - the one fader used everywhere: a wide handle, drag anywhere on the track (the value
 *               moves relative to the mouse, never jumps), wheel = 1 dB steps, double click = 0 dB,
 *               Ctrl = fine, dB scale and the value in dB. Automation (triggers, «volume ... за N с»)
 *               moves the fader itself (the source's volume), so the handle always shows the level.
 * StereoMeter - two bars -60..0 dBFS with peak hold; for inputs two layers: grey = the signal before the
 *               fader, coloured = what goes to the mix. */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>

#include "audiobus.hpp"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSettings>
#include <QWheelEvent>
#include <QWidget>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <vector>

namespace audioui {

constexpr double kMinDb = -90.0; /* at or below: -inf (silence) */
constexpr double kMaxDb = 10.0;

inline double DbFromLin(double lin)
{
	return lin <= 0.0 ? kMinDb : std::max(kMinDb, 20.0 * std::log10(lin));
}
inline double LinFromDb(double db)
{
	return db <= kMinDb + 0.01 ? 0.0 : std::pow(10.0, db / 20.0);
}
inline QString DbText(double db)
{
	if (db <= kMinDb + 0.01)
		return QString::fromUtf8("−∞");
	const QString t = QString::number(std::fabs(db) < 0.05 ? 0.0 : db, 'f', 1);
	return db > 0.04 ? "+" + t : t.startsWith('-') ? QString::fromUtf8("−") + t.mid(1) : t;
}

/* the «PFL» button of an input (mixer strip and tile) */
inline QString PflTip()
{
	return TR("Mixer", "PFL: listen to the channel in the headphones (the broadcast does not change). PFL (default): the channel's own signal before the fader — heard also with «Audio» off, the fader at −∞ and the input off air (the grey meter). Click — only this channel; Ctrl+click or right click — add it to the channels already on PFL. AFL (after the fader) instead: Settings → Sound.");
}

/* Buses: M (Мастер-стрим), A … G - how many the operator uses (3..8, the mixer's ⚙ menu) */
inline QString BusLetter(int b)
{
	static const char *k[] = {"M", "A", "B", "C", "D", "E", "F", "G"};
	return b >= 0 && b < 8 ? QString(k[b]) : QString::number(b);
}
inline int BusCount()
{
	return std::clamp(QSettings().value("mixer/busCount", 3).toInt(), 3, (int)myobs::kMaxBuses);
}

/* Console taper: position 0..1 along the fader <-> dB. 0 dB sits at 3/4 of the travel. */
struct TaperPoint {
	double pos, db;
};
inline const TaperPoint *Taper(int &n)
{
	static const TaperPoint t[] = {{0.0, kMinDb}, {0.04, -60}, {0.14, -40}, {0.25, -30}, {0.38, -20},
				       {0.54, -10},   {0.645, -5}, {0.75, 0},   {0.875, 5},  {1.0, kMaxDb}};
	n = (int)(sizeof(t) / sizeof(t[0]));
	return t;
}
inline double PosFromDb(double db)
{
	return myobs::FaderPosFromDb(db); /* the same taper as the fader automation (core/audiobus.hpp) */
}
inline double DbFromPos(double p)
{
	return myobs::FaderDbFromPos(p);
}

/* ---- meter source of one input: two layers from the router (core/audiobus.hpp) ----
 * pre  = the input's own signal after trim, before the fader (moves also with the fader at −∞);
 * post = what goes to the mix: after the fader, «Звук», automix and balance. */

class InputAudio {
public:
	InputAudio(obs_source_t *source, myobs::AudioBus *bus) : source_(source), bus_(bus) {}
	/* once per window tick: the highest peaks since the last poll, dBFS */
	void Poll()
	{
		float pre[2], post[2];
		bus_->TakeInputLevels(source_, pre, post);
		for (int c = 0; c < 2; c++) {
			pre_[c] = pre[c] > 0.0f ? 20.0f * std::log10(pre[c]) : -100.0f;
			db_[c] = post[c] > 0.0f ? 20.0f * std::log10(post[c]) : -100.0f;
		}
	}
	float Db(int c) const { return db_[c]; }     /* to the mix */
	float PreDb(int c) const { return pre_[c]; } /* before the fader */
	obs_source_t *Source() const { return source_; }

private:
	obs_source_t *source_ = nullptr;
	myobs::AudioBus *bus_ = nullptr;
	float db_[2] = {-100.0f, -100.0f};
	float pre_[2] = {-100.0f, -100.0f};
};

/* ---- stereo meter ---- */

class StereoMeter : public QWidget {
public:
	explicit StereoMeter(QWidget *parent, int width = 12) : QWidget(parent)
	{
		setFixedWidth(width);
		setMinimumHeight(30);
		setAttribute(Qt::WA_OpaquePaintEvent);
	}
	/* levels in dBFS as they go to the buses; gain: what the router applies on top of the fader
	 * (AFV, triggers): the bars move with it */
	void SetLevels(float dbL, float dbR, float gain = 1.0f)
	{
		const float g = std::clamp(gain, 0.0f, 4.0f);
		const float add = g > 0.0f ? 20.0f * std::log10(g) : -200.0f;
		const float in[2] = {dbL + add, dbR + add};
		for (int c = 0; c < 2; c++) {
			shown_[c] = std::max(in[c], shown_[c] - 1.6f); /* ~40 dB/s fall at 25 Hz */
			if (in[c] >= hold_[c]) {
				hold_[c] = in[c];
				holdTicks_[c] = 38; /* 1.5 s */
			} else if (--holdTicks_[c] <= 0) {
				hold_[c] = std::max(hold_[c] - 1.2f, shown_[c]);
			}
		}
		update();
	}
	/* inputs: two layers — grey = the signal before the fader, coloured = what goes to the mix; each
	 * with its own peak hold */
	void SetLevels2(float preL, float preR, float postL, float postR)
	{
		const float in[2] = {preL, preR};
		for (int c = 0; c < 2; c++) {
			preShown_[c] = std::max(in[c], preShown_[c] - 1.6f);
			if (in[c] >= preHold_[c]) {
				preHold_[c] = in[c];
				preHoldTicks_[c] = 38;
			} else if (--preHoldTicks_[c] <= 0) {
				preHold_[c] = std::max(preHold_[c] - 1.2f, preShown_[c]);
			}
		}
		twoLayers_ = true;
		SetLevels(postL, postR);
	}
	void SetDim(bool dim)
	{
		if (dim_ != dim) {
			dim_ = dim;
			update();
		}
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.fillRect(rect(), QColor("#0b0c0e"));
		const int h = height();
		auto y = [h](float db) { return (int)std::lround(h * (1.0 - (std::clamp(db, -60.0f, 0.0f) + 60.0) / 60.0)); };
		const int gap = width() >= 8 ? 1 : 0;
		const int bw = (width() - gap) / 2;
		const int y18 = y(-18.0f), y6 = y(-6.0f);
		const QColor low = dim_ ? QColor("#2c4a33") : QColor("#3fb950");
		const QColor mid = dim_ ? QColor("#4a4425") : QColor("#e0c13a");
		const QColor high = dim_ ? QColor("#4a2522") : QColor("#e0312b");
		for (int c = 0; c < 2; c++) {
			const int x = c * (bw + gap);
			/* unlit segments: the scale is readable when silent */
			g.fillRect(QRect(x, 0, bw, h), QColor("#16181b"));
			if (twoLayers_ && preShown_[c] > -60.0f) { /* the signal before the fader: grey */
				const int pt = y(preShown_[c]);
				g.fillRect(QRect(x, pt, bw, h - pt), QColor("#3a3f47"));
			}
			if (twoLayers_ && preHold_[c] > -60.0f)
				g.fillRect(QRect(x, std::min(y(preHold_[c]), h - 2), bw, 2), QColor("#7d838c"));
			const int top = y(shown_[c]);
			if (top < h && shown_[c] > -60.0f) {
				const int a = std::max(top, y18);
				g.fillRect(QRect(x, a, bw, h - a), low);
				if (top < y18) {
					const int b = std::max(top, y6);
					g.fillRect(QRect(x, b, bw, y18 - b), mid);
				}
				if (top < y6)
					g.fillRect(QRect(x, top, bw, y6 - top), high);
			}
			if (hold_[c] > -60.0f)
				g.fillRect(QRect(x, std::min(y(hold_[c]), h - 2), bw, 2), hold_[c] > -6.0f ? high : QColor("#d8dade"));
		}
		/* segment lines every 3 dB look like a real meter */
		g.setPen(QColor(11, 12, 14, 150));
		for (int db = -57; db < 0; db += 3)
			g.drawLine(0, y((float)db), width(), y((float)db));
	}

private:
	float shown_[2] = {-100.0f, -100.0f};
	float hold_[2] = {-100.0f, -100.0f};
	int holdTicks_[2] = {0, 0};
	bool dim_ = false;
	bool twoLayers_ = false;
	float preShown_[2] = {-100.0f, -100.0f};
	float preHold_[2] = {-100.0f, -100.0f};
	int preHoldTicks_[2] = {0, 0};
};

/* ---- the fader ---- */

class FaderWidget : public QWidget {
public:
	enum class Size { Big, Compact };

	FaderWidget(Qt::Orientation o, Size size, QWidget *parent) : QWidget(parent), o_(o), size_(size)
	{
		setFocusPolicy(Qt::WheelFocus);
		setCursor(o == Qt::Vertical ? Qt::SizeVerCursor : Qt::SizeHorCursor);
		setToolTip(TR("Mixer", "Drag anywhere on the strip (no jump) · wheel — ±1 dB · double click — 0 dB · Ctrl — fine"));
		if (o == Qt::Vertical) {
			setMinimumSize(size == Size::Big ? 52 : 34, size == Size::Big ? 90 : 70);
			setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
		} else {
			setMinimumSize(90, 22);
			setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		}
	}

	/* from outside (sync with libobs, the other fader): ignored while the user drags */
	void SetDb(double db)
	{
		if (drag_)
			return;
		db = std::clamp(db, kMinDb, kMaxDb);
		if (std::fabs(db - db_) > 1e-4) {
			db_ = db;
			update();
		}
	}
	double Db() const { return db_; }
	double Linear() const { return LinFromDb(db_); }
	bool Dragging() const { return drag_; }
	void SetAccent(const QColor &c)
	{
		accent_ = c;
		update();
	}
	QSize sizeHint() const override
	{
		return o_ == Qt::Vertical ? QSize(size_ == Size::Big ? 52 : 38, 200) : QSize(140, 22);
	}

	std::function<void(double db)> onChanged; /* the user moved it */
	std::function<void()> onReleased;         /* end of a gesture: save */

protected:
	/* track geometry along the travel: [a, b] in pixels, where the handle's centre runs */
	int HandleLen() const { return o_ == Qt::Vertical ? (size_ == Size::Big ? 26 : 22) : 16; }
	int ValueBox() const { return o_ == Qt::Vertical ? 16 : 42; }
	int TravelA() const { return o_ == Qt::Vertical ? HandleLen() / 2 + 2 : HandleLen() / 2 + 1; }
	int TravelB() const
	{
		return o_ == Qt::Vertical ? height() - ValueBox() - HandleLen() / 2 - 2 : width() - ValueBox() - HandleLen() / 2 - 2;
	}
	int Pixel(double pos) const
	{
		const int a = TravelA(), b = TravelB();
		return o_ == Qt::Vertical ? (int)std::lround(b - (b - a) * pos) : (int)std::lround(a + (b - a) * pos);
	}
	int Travel() const { return std::max(1, TravelB() - TravelA()); }

	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.setRenderHint(QPainter::Antialiasing, true);
		const bool vert = o_ == Qt::Vertical;
		const double pos = PosFromDb(db_);
		const int hp = Pixel(pos);
		const bool compact = size_ == Size::Compact;
		QFont small = font();
		small.setPixelSize(9);
		g.setFont(small);

		/* the groove */
		QRect groove;
		int scaleX = 0;
		if (vert) {
			/* big: scale on the left, groove on the right side; compact: groove in the middle */
			const int gx = compact ? width() / 2 : width() - 14;
			groove = QRect(gx - 2, TravelA(), 5, TravelB() - TravelA());
			scaleX = gx - 6;
		} else {
			groove = QRect(TravelA(), height() / 2 - 2, TravelB() - TravelA(), 4);
		}
		g.setPen(Qt::NoPen);
		g.setBrush(QColor("#0b0c0e"));
		g.drawRect(groove);
		/* fill up to the fader */
		auto fill = [&](int to, const QColor &c) {
			QRect r = groove;
			if (vert)
				r.setTop(to);
			else
				r.setRight(to);
			if (r.isValid())
				g.fillRect(r, c);
		};
		fill(hp, accent_.isValid() ? accent_.darker(150) : QColor("#5b616b"));

		/* scale */
		if (vert && !compact) {
			/* labels from 0 dB outwards, each only where it does not touch one already drawn */
			static const int marks[] = {0, 10, 5, -5, -10, -20, -30, -40, -60};
			std::vector<int> drawn;
			auto label = [&](int y, const QString &t, const QColor &c) {
				for (int d : drawn)
					if (std::abs(d - y) < 11)
						return;
				drawn.push_back(y);
				g.setPen(QColor("#6d737c"));
				g.drawLine(scaleX - 3, y, scaleX, y);
				g.setPen(c);
				g.drawText(QRect(0, y - 6, scaleX - 4, 12), Qt::AlignRight | Qt::AlignVCenter, t);
			};
			label(Pixel(0.0), QString::fromUtf8("−∞"), QColor("#6d737c"));
			for (int m : marks)
				label(Pixel(PosFromDb(m)),
				      m > 0 ? QString("+%1").arg(m) : m == 0 ? QString("0") : QString::fromUtf8("−%1").arg(-m),
				      m == 0 ? QColor("#c9ccd1") : QColor("#6d737c"));
		} else if (vert) {
			g.setPen(QColor("#4a4f57"));
			for (int m : {0, -10, -20, -40}) {
				const int y = Pixel(PosFromDb(m));
				g.drawLine(groove.left() - 5, y, groove.left() - 2, y);
			}
		} else {
			g.setPen(QColor("#4a4f57"));
			const int y = groove.bottom() + 3;
			for (int m : {-40, -20, -10, 0, 5}) {
				const int x = Pixel(PosFromDb(m));
				g.drawLine(x, groove.top() - 4, x, groove.top() - 2);
				g.drawLine(x, y, x, y + 2);
			}
		}

		/* the handle: wide and easy to see */
		QRect handle;
		if (vert) {
			if (compact)
				handle = QRect(3, hp - HandleLen() / 2, width() - 6, HandleLen());
			else /* centred on the groove */
				handle = QRect(groove.center().x() - 13, hp - HandleLen() / 2, 27, HandleLen());
		} else {
			handle = QRect(hp - HandleLen() / 2, 1, HandleLen(), height() - 2);
		}
		/* flat and crisp (no gradient, no rounding): light when grabbed or under the mouse */
		const bool hot = drag_ || hover_;
		g.setPen(QPen(QColor("#0b0c0e"), 1));
		g.setBrush(hot ? QColor("#dfe2e6") : QColor("#b4b9c0"));
		g.drawRect(QRectF(handle).adjusted(0.5, 0.5, -0.5, -0.5));
		/* centre line: the exact value */
		g.setPen(QPen(drag_ ? QColor("#f28c1e") : QColor("#1b1d21"), 2));
		if (vert)
			g.drawLine(handle.left() + 3, hp, handle.right() - 3, hp);
		else
			g.drawLine(hp, handle.top() + 3, hp, handle.bottom() - 3);

		/* value */
		QFont vf = font();
		vf.setPixelSize(compact && !vert ? 10 : 11);
		vf.setBold(true);
		g.setFont(vf);
		g.setPen(drag_ ? QColor("#f28c1e") : db_ > 0.05 ? QColor("#e0c13a") : QColor("#d8dade"));
		const QString text = DbText(db_);
		if (vert)
			g.drawText(QRect(0, height() - ValueBox(), width(), ValueBox()), Qt::AlignCenter, text);
		else
			g.drawText(QRect(width() - ValueBox(), 0, ValueBox(), height()), Qt::AlignRight | Qt::AlignVCenter, text);
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		if (e->button() != Qt::LeftButton) {
			QWidget::mousePressEvent(e);
			return;
		}
		drag_ = true;
		Anchor(e);
		update();
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (!drag_)
			return;
		const bool fine = e->modifiers() & Qt::ControlModifier;
		if (fine != fine_) /* Ctrl pressed or released mid-drag: continue from here, no jump */
			Anchor(e);
		const double d = (o_ == Qt::Vertical ? (anchorPx_ - e->position().y()) : (e->position().x() - anchorPx_)) /
				 (double)Travel();
		Set(DbFromPos(std::clamp(anchorPos_ + d * (fine_ ? 0.1 : 1.0), 0.0, 1.0)));
	}
	void mouseReleaseEvent(QMouseEvent *e) override
	{
		if (e->button() == Qt::LeftButton && drag_) {
			drag_ = false;
			update();
			if (onReleased)
				onReleased();
		}
	}
	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		if (e->button() != Qt::LeftButton)
			return;
		drag_ = false;
		Set(0.0);
		if (onReleased)
			onReleased();
	}
	void wheelEvent(QWheelEvent *e) override
	{
		const int steps = e->angleDelta().y() != 0 ? e->angleDelta().y() : e->angleDelta().x();
		if (!steps)
			return;
		const double step = (e->modifiers() & Qt::ControlModifier) ? 0.1 : 1.0;
		double db = db_ <= kMinDb + 0.01 ? (steps > 0 ? -61.0 : kMinDb) : db_;
		db += step * steps / 120.0;
		if (db < -60.0)
			db = steps > 0 ? -60.0 : kMinDb;
		Set(std::round(db * 10.0) / 10.0);
		if (onReleased)
			onReleased();
		e->accept();
	}
	void keyPressEvent(QKeyEvent *e) override
	{
		const double step = (e->modifiers() & Qt::ControlModifier) ? 0.1 : 1.0;
		if (e->key() == Qt::Key_Up || e->key() == Qt::Key_Right)
			Set(std::max(-60.0, db_) + step);
		else if (e->key() == Qt::Key_Down || e->key() == Qt::Key_Left)
			Set(db_ - step < -60.0 ? kMinDb : db_ - step);
		else if (e->key() == Qt::Key_0)
			Set(0.0);
		else
			return QWidget::keyPressEvent(e);
		if (onReleased)
			onReleased();
	}
	void enterEvent(QEnterEvent *) override
	{
		hover_ = true;
		update();
	}
	void leaveEvent(QEvent *) override
	{
		hover_ = false;
		update();
	}

private:
	void Anchor(QMouseEvent *e)
	{
		fine_ = e->modifiers() & Qt::ControlModifier;
		anchorPx_ = o_ == Qt::Vertical ? e->position().y() : e->position().x();
		anchorPos_ = PosFromDb(db_);
	}
	void Set(double db)
	{
		db = std::clamp(db, kMinDb, kMaxDb);
		if (std::fabs(db - db_) < 1e-6)
			return;
		db_ = db;
		update();
		if (onChanged)
			onChanged(db_);
	}

	Qt::Orientation o_;
	Size size_;
	double db_ = 0.0;
	bool drag_ = false, fine_ = false, hover_ = false;
	double anchorPx_ = 0.0, anchorPos_ = 0.0;
	QColor accent_;
};

} // namespace audioui
