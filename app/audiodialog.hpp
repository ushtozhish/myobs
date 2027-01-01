/* «Аудио настройки» of one input (the ⚙ on its mixer strip) and «Обработка» of a bus (the ⚙ on a bus
 * strip), vMix-like. Input: gain (trim), balance, delay (lip-sync), the send level to each bus; both:
 * the processing (core/audiofx.hpp) in its fixed order gain -> noise gate -> parametric EQ ->
 * compressor -> limiter, the same for every input type (microphones, cameras, NDI, calls, Zoom,
 * browser, clips) and for the buses.
 *
 * The parametric EQ is drawn like SoundFlow's: a frequency response graph 20 Hz – 20 kHz (log),
 * ±24 dB, up to 8 bands as numbered points (drag = frequency and gain, Shift = fine, wheel = Q or the
 * slope of a cut, double click = add / remove, right click = type, on / off, delete); the selected band
 * has triangles at its sides (drag apart / together = Q) or, on a cut, above and below (drag = slope in
 * steps); the EQ's output gain (±24 dB) is the triangle on the right edge; the live spectrum before the
 * EQ (grey) and after the whole chain (coloured) behind the curve, presets, bypass, reset. Every value
 * is a knob or a slider (app/knob.hpp): the selected band's frequency / gain / Q, the EQ output, gate,
 * compressor and limiter (with their gain reduction meters), the gains (−∞…+40 dB) and sends. Every
 * change applies at once (smoothed in the DSP, no clicks) and is saved with the input or in the mixer
 * state (buses). */
#pragma once

#include "i18n.hpp"

#include "aec_ui.hpp"
#include <cstring>
#include "audiofx.hpp"
#include "audiowidgets.hpp"
#include "reverbview.hpp"
#include "knob.hpp"
#include "props.hpp"
#include "soundstate.hpp"
#include "switcher.hpp"
#include "keyer.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <array>
#include <cmath>
#include <complex>
#include <functional>
#include <memory>
#include <vector>

namespace audiodlg {

namespace fx = myobs::fx;

inline double SampleRate()
{
	obs_audio_info ai = {};
	return obs_get_audio_info(&ai) && ai.samples_per_sec ? (double)ai.samples_per_sec : 48000.0;
}

inline QColor BandColor(int i)
{
	static const QColor k[] = {QColor(175, 255, 78), QColor(77, 198, 255), QColor(255, 105, 105), QColor(160, 130, 255),
				   QColor(255, 190, 55),  QColor(70, 220, 170), QColor(255, 120, 210), QColor(120, 160, 255)};
	return k[i % 8];
}

inline QString TypeName(fx::BandType t)
{
	switch (t) {
	case fx::BandType::Bell:
		return TR("Sound", "Bell");
	case fx::BandType::LowShelf:
		return TR("Sound", "Low shelf");
	case fx::BandType::HighShelf:
		return TR("Sound", "High shelf");
	case fx::BandType::LowCut:
		return TR("Sound", "Low cut");
	case fx::BandType::HighCut:
		return TR("Sound", "High cut");
	case fx::BandType::Notch:
		return TR("Sound", "Notch");
	}
	return QString();
}
inline bool HasGain(fx::BandType t)
{
	return t == fx::BandType::Bell || t == fx::BandType::LowShelf || t == fx::BandType::HighShelf;
}
inline bool IsCut(fx::BandType t)
{
	return t == fx::BandType::LowCut || t == fx::BandType::HighCut;
}
inline QString FreqText(double f)
{
	return f >= 1000.0 ? TR("Sound", "%1 kHz").arg(QString::number(f / 1000.0, 'f', f >= 10000.0 ? 1 : 2))
			   : TR("Sound", "%1 Hz").arg(QString::number(f, 'f', 0));
}

/* every gain control (trim, bus gain, sends): −∞ (the bottom) … +40 dB, 0 dB by default */
inline knobui::Spec GainSpec()
{
	return {fx::kGainMinDb, fx::kGainMaxDb, 0.0, 1, TR("Sound", " dB"), false, 0.0, true, false, true};
}
inline double GainLin(double db)
{
	return db <= fx::kGainMinDb + 1e-9 ? 0.0 : std::pow(10.0, db / 20.0);
}

/* ---- in-place radix-2 FFT (the analyser) ---- */
inline void Fft(std::vector<std::complex<float>> &a)
{
	const size_t n = a.size();
	for (size_t i = 1, j = 0; i < n; i++) {
		size_t bit = n >> 1;
		for (; j & bit; bit >>= 1)
			j ^= bit;
		j ^= bit;
		if (i < j)
			std::swap(a[i], a[j]);
	}
	for (size_t len = 2; len <= n; len <<= 1) {
		const double ang = -2.0 * 3.14159265358979323846 / (double)len;
		const std::complex<float> wl((float)std::cos(ang), (float)std::sin(ang));
		for (size_t i = 0; i < n; i += len) {
			std::complex<float> w(1.0f, 0.0f);
			for (size_t k = 0; k < len / 2; k++) {
				const std::complex<float> u = a[i + k], v = a[i + k + len / 2] * w;
				a[i + k] = u + v;
				a[i + k + len / 2] = u - v;
				w *= wl;
			}
		}
	}
}

/* ---- gain reduction meter: a bar 0 … −24 dB with a held peak ---- */
class GrMeter : public QWidget {
public:
	explicit GrMeter(QWidget *parent, bool compact = false) : QWidget(parent), compact_(compact)
	{
		setMinimumHeight(compact ? 6 : fontMetrics().height() + 6);
		setMinimumWidth(compact ? 30 : 120);
		setToolTip(TR("Sound", "Gain reduction: how many dB the effect takes off now"));
	}
	void SetDb(float db)
	{
		db = std::min(0.0f, db);
		/* fast down, back up ~20 dB/s at 30 fps */
		shown_ = db < shown_ ? db : std::min(0.0f, shown_ + 0.7f);
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		const QRect r = rect();
		p.fillRect(r, QColor("#101114"));
		p.setPen(QColor("#3a3f47"));
		p.drawRect(r.adjusted(0, 0, -1, -1));
		const double k = std::min(1.0, -shown_ / 24.0);
		const int w = (int)std::lround((r.width() - 2) * k);
		if (w > 0)
			p.fillRect(QRect(r.right() - w, r.top() + 1, w, r.height() - 2), QColor("#e0a030"));
		if (!compact_) {
			p.setPen(QColor("#d8dade"));
			p.drawText(r.adjusted(4, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft,
				   TR("Sound", "Gain reduction %1 dB").arg(shown_ > -0.05f ? QString("0.0") : QString::fromUtf8("−") + QString::number(-shown_, 'f', 1)));
		}
	}

private:
	bool compact_;
	float shown_ = 0.0f;
};

/* ---- the EQ graph ---- */
class EqGraph : public QWidget {
public:
	EqGraph(fx::Params *p, QWidget *parent) : QWidget(parent), p_(p)
	{
		setMinimumSize(560, 260);
		setFocusPolicy(Qt::StrongFocus);
		setMouseTracking(true);
		setAttribute(Qt::WA_OpaquePaintEvent);
		setToolTip(TR("Sound", "Drag a point: frequency and gain (Shift — finer). The triangles beside the selected point: drag them apart or together — the width (Q); on a cut, the triangles above and below — its slope, step by step. Wheel: Q or the slope. The triangle on the right edge: the EQ's output gain. Double click: add a band / remove it. Right click: type, on / off, delete."));
		rate_ = SampleRate();
	}
	std::function<void()> onEdited;   /* a parameter changed (apply it) */
	std::function<void(int)> onSelect; /* the selected band changed */
	int Selected() const { return sel_; }
	void Select(int i)
	{
		sel_ = i;
		update();
		if (onSelect)
			onSelect(i);
	}
	bool showPre = true, showPost = true;

	/* the analyser frame: mono samples before the EQ and after the chain */
	void Feed(const std::vector<float> &pre, const std::vector<float> &post)
	{
		Spectrum(pre, preDb_);
		Spectrum(post, postDb_);
		update();
	}
	void ClearSpectrum()
	{
		preDb_.clear();
		postDb_.clear();
		update();
	}

protected:
	QRectF Plot() const
	{
		const int left = fontMetrics().horizontalAdvance("-24") + 10, bottom = fontMetrics().height() + 8;
		return QRectF(left, 6, width() - left - 8, height() - 6 - bottom);
	}
	double XOf(double f) const
	{
		const QRectF r = Plot();
		return r.left() + r.width() * std::log(f / 20.0) / std::log(1000.0);
	}
	double FOf(double x) const
	{
		const QRectF r = Plot();
		return std::clamp(20.0 * std::pow(1000.0, (x - r.left()) / r.width()), 20.0, 20000.0);
	}
	double YOf(double db) const
	{
		const QRectF r = Plot();
		return r.top() + r.height() * (kRange - db) / (2.0 * kRange);
	}
	double DbOf(double y) const
	{
		const QRectF r = Plot();
		return std::clamp(kRange - (y - r.top()) / r.height() * 2.0 * kRange, -kRange, kRange);
	}
	double SpecY(double db) const /* the analyser: 0 … −90 dBFS over the whole height */
	{
		const QRectF r = Plot();
		return r.top() + r.height() * std::clamp(-db / 90.0, 0.0, 1.0);
	}
	QPointF PointOf(int i) const
	{
		const fx::Band &b = p_->band[(size_t)i];
		const double db = HasGain(b.type) ? b.gain : 0.0;
		return QPointF(XOf(b.freq), YOf(db));
	}
	int Hit(const QPointF &pos) const
	{
		for (int i = p_->bands - 1; i >= 0; i--)
			if (QLineF(PointOf(i), pos).length() <= kDot)
				return i;
		return -1;
	}
	/* the handles of the selected band, as in SoundFlow: two triangles left and right at the distance of
	 * its width (Q) - drag them apart (wider, lower Q) or together (narrower); on a cut a triangle above
	 * and one below - drag up / down for the slope, step by step */
	static double QRadius(double q) { return 72.0 / std::sqrt(std::max(0.1, q)); }
	static int SlopeIndex(int slope) { return slope >= 48 ? 2 : slope >= 24 ? 1 : 0; }
	enum Handle { None = 0, QLeft = -1, QRight = 1, SlopeUp = 2, SlopeDown = 3, Output = 4 };
	QPointF SlopeHandle(bool up) const
	{
		const QPointF c = PointOf(sel_);
		return up ? QPointF(c.x(), c.y() - kDot - 10) : QPointF(c.x(), c.y() + kDot + 10);
	}
	QPointF OutputHandle() const
	{
		const QRectF r = Plot();
		return QPointF(r.right() - 7, YOf(std::clamp(p_->eqOutput, -kRange, kRange)));
	}
	int HitHandle(const QPointF &pos) const
	{
		if (QLineF(OutputHandle(), pos).length() <= 10.0)
			return Output;
		if (sel_ < 0 || sel_ >= p_->bands)
			return None;
		const fx::Band &b = p_->band[(size_t)sel_];
		const QPointF c = PointOf(sel_);
		if (IsCut(b.type)) {
			if (QLineF(SlopeHandle(true), pos).length() <= 9.0)
				return SlopeUp;
			if (QLineF(SlopeHandle(false), pos).length() <= 9.0)
				return SlopeDown;
			return None;
		}
		const double r = QRadius(b.q);
		if (std::fabs(pos.y() - c.y()) > 10.0)
			return None;
		if (std::fabs(pos.x() - (c.x() - r - 3)) <= 10.0)
			return QLeft;
		if (std::fabs(pos.x() - (c.x() + r + 3)) <= 10.0)
			return QRight;
		return None;
	}
	void DrawQHandles(QPainter &p, const QPointF &c, double q, const QColor &col) const
	{
		const double r = QRadius(q);
		QColor line = col;
		line.setAlpha(130);
		p.setPen(QPen(line, 1.0, Qt::DotLine));
		p.drawLine(QPointF(c.x() - r, c.y()), QPointF(c.x() + r, c.y()));
		p.setPen(Qt::NoPen);
		p.setBrush(col);
		const double x = c.x(), y = c.y();
		p.drawPolygon(QPolygonF({QPointF(x - r - 8, y), QPointF(x - r + 2, y - 7), QPointF(x - r + 2, y + 7)}));
		p.drawPolygon(QPolygonF({QPointF(x + r + 8, y), QPointF(x + r - 2, y - 7), QPointF(x + r - 2, y + 7)}));
		p.setBrush(Qt::NoBrush);
	}
	void DrawSlopeHandles(QPainter &p, const QColor &col) const
	{
		const QPointF u = SlopeHandle(true), d = SlopeHandle(false);
		p.setPen(Qt::NoPen);
		p.setBrush(col);
		p.drawPolygon(QPolygonF({QPointF(u.x(), u.y() - 5), QPointF(u.x() - 6, u.y() + 3), QPointF(u.x() + 6, u.y() + 3)}));
		p.drawPolygon(QPolygonF({QPointF(d.x(), d.y() + 5), QPointF(d.x() - 6, d.y() - 3), QPointF(d.x() + 6, d.y() - 3)}));
		p.setBrush(Qt::NoBrush);
	}

	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.fillRect(rect(), QColor("#0e0f14"));
		const QRectF r = Plot();
		p.setRenderHint(QPainter::Antialiasing, false);
		/* grid: decades and dB lines */
		const QColor minor(255, 255, 255, 22), major(255, 255, 255, 55), text(125, 135, 145);
		p.setPen(text);
		for (double f : {20.0, 30.0, 40.0, 50.0, 60.0, 70.0, 80.0, 90.0, 100.0, 200.0, 300.0, 400.0, 500.0, 600.0, 700.0, 800.0, 900.0, 1000.0,
				 2000.0, 3000.0, 4000.0, 5000.0, 6000.0, 7000.0, 8000.0, 9000.0, 10000.0, 20000.0}) {
			const double x = std::round(XOf(f)) + 0.5;
			const bool big = f == 20.0 || f == 100.0 || f == 1000.0 || f == 10000.0 || f == 20000.0;
			p.setPen(big ? major : minor);
			p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
		}
		p.setPen(text);
		for (double f : {20.0, 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0, 20000.0}) {
			const QString t = f >= 1000.0 ? QString::number(f / 1000.0) + "k" : QString::number(f);
			const double x = XOf(f);
			const int w = fontMetrics().horizontalAdvance(t);
			p.drawText(QPointF(std::clamp(x - w / 2.0, r.left(), r.right() - w), r.bottom() + fontMetrics().ascent() + 4), t);
		}
		for (int db = -24; db <= 24; db += 6) {
			const double y = std::round(YOf(db)) + 0.5;
			p.setPen(db == 0 ? major : minor);
			p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
			p.setPen(text);
			const QString t = db > 0 ? "+" + QString::number(db) : QString::number(db);
			p.drawText(QRectF(0, y - 8, r.left() - 5, 16), Qt::AlignRight | Qt::AlignVCenter, t);
		}
		p.setPen(QColor("#3a3f47"));
		p.drawRect(r);
		p.setClipRect(r);
		p.setRenderHint(QPainter::Antialiasing, true);

		/* the analyser behind the curve */
		auto spec = [&](const std::vector<float> &db, const QColor &fill, const QColor &line) {
			if (db.size() < 2)
				return;
			QPainterPath path;
			path.moveTo(r.left(), r.bottom());
			for (size_t i = 0; i < db.size(); i++)
				path.lineTo(r.left() + (double)i, SpecY(db[i]));
			path.lineTo(r.left() + (double)db.size() - 1, r.bottom());
			path.closeSubpath();
			p.fillPath(path, fill);
			p.setPen(QPen(line, 1.0));
			p.drawPath(path);
		};
		if (showPre)
			spec(preDb_, QColor(150, 160, 175, 40), QColor(150, 160, 175, 90));
		if (showPost)
			spec(postDb_, QColor(77, 160, 255, 45), QColor(120, 190, 255, 150));

		/* bands, then the total curve */
		const bool eqOn = p_->eqOn && !p_->bypass;
		const int n = (int)r.width();
		for (int i = 0; i < p_->bands; i++) {
			const fx::Band &b = p_->band[(size_t)i];
			if (!b.on)
				continue;
			QPainterPath path;
			for (int x = 0; x <= n; x += 2) {
				const double y = YOf(std::clamp(fx::BandDb(b, FOf(r.left() + x), rate_), -kRange - 6, kRange + 6));
				if (x == 0)
					path.moveTo(r.left() + x, y);
				else
					path.lineTo(r.left() + x, y);
			}
			QColor c = BandColor(i);
			c.setAlpha(i == sel_ ? 170 : 70);
			if (i == sel_) {
				QPainterPath fill = path;
				fill.lineTo(r.right(), YOf(0));
				fill.lineTo(r.left(), YOf(0));
				fill.closeSubpath();
				QColor f = BandColor(i);
				f.setAlpha(28);
				p.fillPath(fill, f);
			}
			p.setPen(QPen(c, 1.0));
			p.drawPath(path);
		}
		QPainterPath total;
		for (int x = 0; x <= n; x++) {
			fx::Params q = *p_;
			q.eqOn = true;
			q.bypass = false;
			const double db = std::clamp(fx::EqDb(q, FOf(r.left() + x), rate_), -kRange - 6, kRange + 6);
			if (x == 0)
				total.moveTo(r.left() + x, YOf(db));
			else
				total.lineTo(r.left() + x, YOf(db));
		}
		p.setPen(QPen(eqOn ? QColor(194, 255, 56) : QColor(120, 125, 135), 2.0));
		p.drawPath(total);

		/* the EQ's output gain: a triangle on the right edge (drag up / down) and its level */
		{
			const QPointF o = OutputHandle();
			const QColor oc = eqOn ? QColor(194, 255, 56) : QColor(120, 125, 135);
			if (std::fabs(p_->eqOutput) > 0.05) {
				QColor l = oc;
				l.setAlpha(90);
				p.setPen(QPen(l, 1.0, Qt::DashLine));
				p.drawLine(QPointF(r.left(), o.y()), QPointF(r.right(), o.y()));
			}
			p.setPen(Qt::NoPen);
			p.setBrush(handle_ == Output || hoverHandle_ == Output ? QColor(Qt::white) : oc);
			p.drawPolygon(QPolygonF({QPointF(o.x() - 7, o.y()), QPointF(o.x() + 6, o.y() - 7), QPointF(o.x() + 6, o.y() + 7)}));
			p.setBrush(Qt::NoBrush);
		}
		/* the selected band's handles: width (Q) or slope */
		if (sel_ >= 0 && sel_ < p_->bands) {
			const fx::Band &b = p_->band[(size_t)sel_];
			const QColor col = b.on ? BandColor(sel_) : QColor(150, 155, 165);
			if (IsCut(b.type))
				DrawSlopeHandles(p, col);
			else
				DrawQHandles(p, PointOf(sel_), b.q, col);
		}

		/* the points: numbered squares */
		p.setRenderHint(QPainter::Antialiasing, false);
		QFont f = font();
		f.setBold(true);
		p.setFont(f);
		for (int i = 0; i < p_->bands; i++) {
			const fx::Band &b = p_->band[(size_t)i];
			const QPointF c = PointOf(i);
			const QRectF sq(c.x() - kDot, c.y() - kDot, 2 * kDot, 2 * kDot);
			const QColor col = b.on ? BandColor(i) : QColor(90, 95, 105);
			p.fillRect(sq, col);
			if (i == sel_) {
				p.setPen(QPen(Qt::white, 2));
				p.drawRect(sq.adjusted(-2, -2, 2, 2));
			}
			p.setPen(QColor("#0e0f14"));
			p.drawText(sq, Qt::AlignCenter, QString::number(i + 1));
		}
		/* the selected band's numbers */
		if (sel_ >= 0 && sel_ < p_->bands) {
			const fx::Band &b = p_->band[(size_t)sel_];
			QString t = QString("%1  %2  %3").arg(sel_ + 1).arg(TypeName(b.type), FreqText(b.freq));
			if (HasGain(b.type))
				t += "  " + audioui::DbText(b.gain) + TR("Sound", " dB");
			if (IsCut(b.type))
				t += "  " + TR("Sound", "%1 dB/oct").arg(b.slope);
			if (!IsCut(b.type) || b.slope == 12)
				t += "  Q " + QString::number(b.q, 'f', 2);
			const QPointF c = PointOf(sel_);
			const int w = p.fontMetrics().horizontalAdvance(t) + 16, h = p.fontMetrics().height() + 6; /* the bold font it is drawn with */
			const double gap = IsCut(b.type) ? 22.0 : 8.0; /* above the slope triangle */
			QRectF box(c.x() - w / 2.0, c.y() - kDot - h - gap, w, h);
			if (box.top() < r.top() + 2)
				box.moveTop(c.y() + kDot + gap);
			box.moveLeft(std::clamp(box.left(), r.left() + 2, r.right() - w - 2));
			p.fillRect(box, QColor(30, 32, 39, 235));
			p.setPen(QColor("#3a3f47"));
			p.drawRect(box);
			p.setPen(QColor("#e4e6ea"));
			p.drawText(box, Qt::AlignCenter, t);
		}
		{ /* the output gain's value: last, on top of everything, in the top right corner */
			p.setFont(font());
			const QString ot = TR("Sound", "Out %1 dB").arg(audioui::DbText(p_->eqOutput));
			const int tw = fontMetrics().horizontalAdvance(ot);
			const QRectF tb(r.right() - 16 - tw - 10, r.top() + 3, tw + 10, fontMetrics().height() + 4);
			p.fillRect(tb, QColor(14, 15, 20));
			p.setPen(QColor("#3a3f47"));
			p.drawRect(tb);
			p.setPen(eqOn ? QColor(194, 255, 56) : QColor(150, 155, 165));
			p.drawText(tb, Qt::AlignCenter, ot);
		}
		p.setClipping(false);
		if (p_->bands == 0) {
			p.setPen(text);
			p.setFont(font());
			p.drawText(r, Qt::AlignCenter, TR("Sound", "Double click on the graph to add a band"));
		}
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		if (e->button() != Qt::LeftButton)
			return;
		last_ = start_ = e->position();
		travel_ = QPointF();
		const int hh = HitHandle(e->position());
		const int h = hh == None ? Hit(e->position()) : -1;
		if (hh != None && (h < 0 || hh == Output)) {
			handle_ = hh;
			drag_ = hh == Output ? -1 : sel_;
			if (drag_ >= 0) {
				startQ_ = p_->band[(size_t)drag_].q;
				startSlope_ = SlopeIndex(p_->band[(size_t)drag_].slope);
			}
			startOut_ = p_->eqOutput;
			update();
			return;
		}
		handle_ = None;
		Select(h);
		drag_ = h;
		if (h >= 0)
			startSlope_ = SlopeIndex(p_->band[(size_t)h].slope);
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (!(e->buttons() & Qt::LeftButton) || (drag_ < 0 && handle_ != Output)) {
			const int hh = HitHandle(e->position());
			if (hh != hoverHandle_) {
				hoverHandle_ = hh;
				update();
			}
			setCursor(hh == QLeft || hh == QRight	 ? Qt::SizeHorCursor
				  : hh == SlopeUp || hh == SlopeDown || hh == Output ? Qt::SizeVerCursor
				  : Hit(e->position()) >= 0			 ? Qt::SizeAllCursor
										 : Qt::ArrowCursor);
			return;
		}
		const double k = (e->modifiers() & Qt::ShiftModifier) ? 0.2 : 1.0;
		const QPointF d = (e->position() - last_) * k;
		last_ = e->position();
		travel_ += d;
		static const int slopes[] = {12, 24, 48};
		if (handle_ == Output) {
			const double perDb = Plot().height() / (2.0 * kRange);
			p_->eqOutput = std::clamp(std::round((startOut_ - travel_.y() / perDb) * 10.0) / 10.0, -fx::kEqOutputDb, fx::kEqOutputDb);
			p_->eqOn = true;
			Edited();
			return;
		}
		fx::Band &b = p_->band[(size_t)drag_];
		if (handle_ == QLeft || handle_ == QRight) {
			const double dist = std::max(12.0, QRadius(startQ_) + handle_ * travel_.x());
			b.q = std::clamp(std::round(std::pow(72.0 / dist, 2.0) * 100.0) / 100.0, 0.1, 18.0);
			Edited();
			return;
		}
		if (handle_ == SlopeUp || handle_ == SlopeDown) { /* down = steeper, up = gentler; a step every 28 px */
			b.slope = slopes[std::clamp(startSlope_ + (int)std::lround(travel_.y() / 28.0), 0, 2)];
			Edited();
			return;
		}
		const QPointF c = PointOf(drag_) + d;
		b.freq = std::clamp(FOf(c.x()), 20.0, 20000.0);
		if (HasGain(b.type))
			b.gain = std::round(DbOf(c.y()) * 10.0) / 10.0;
		else if (IsCut(b.type)) /* a cut has no gain: up / down is its slope, as with its triangles */
			b.slope = slopes[std::clamp(startSlope_ + (int)std::lround(travel_.y() / 28.0), 0, 2)];
		Edited();
	}
	void mouseReleaseEvent(QMouseEvent *) override
	{
		drag_ = -1;
		handle_ = None;
		update();
	}
	void leaveEvent(QEvent *) override
	{
		if (hoverHandle_ != None) {
			hoverHandle_ = None;
			update();
		}
	}
	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		if (e->button() != Qt::LeftButton)
			return;
		const int hh = HitHandle(e->position());
		if (hh == Output) { /* the output gain back to 0 dB */
			p_->eqOutput = 0.0;
			Edited();
			return;
		}
		if (hh != None)
			return;
		const int h = Hit(e->position());
		if (h >= 0) {
			Remove(h);
			return;
		}
		if (p_->bands >= fx::kMaxBands)
			return;
		fx::Band b;
		b.type = fx::BandType::Bell;
		b.freq = FOf(e->position().x());
		b.gain = std::round(DbOf(e->position().y()) * 10.0) / 10.0;
		b.q = 1.0;
		p_->band[(size_t)p_->bands++] = b;
		p_->eqOn = true;
		Select(p_->bands - 1);
		Edited();
	}
	void wheelEvent(QWheelEvent *e) override
	{
		int i = Hit(e->position());
		if (i < 0)
			i = sel_;
		if (i < 0 || i >= p_->bands) {
			e->ignore();
			return;
		}
		const int steps = e->angleDelta().y() > 0 ? 1 : e->angleDelta().y() < 0 ? -1 : 0;
		if (!steps)
			return;
		fx::Band &b = p_->band[(size_t)i];
		if (IsCut(b.type)) {
			static const int slopes[] = {12, 24, 48};
			int k = b.slope >= 48 ? 2 : b.slope >= 24 ? 1 : 0;
			k = std::clamp(k + steps, 0, 2);
			b.slope = slopes[k];
		} else {
			b.q = std::clamp(b.q * std::pow((e->modifiers() & Qt::ShiftModifier) ? 1.03 : 1.15, steps), 0.1, 18.0);
		}
		if (i != sel_)
			Select(i);
		Edited();
		e->accept();
	}
	void contextMenuEvent(QContextMenuEvent *e) override
	{
		const int h = Hit(e->pos());
		if (h < 0)
			return;
		Select(h);
		fx::Band &b = p_->band[(size_t)h];
		QMenu m(this);
		std::vector<std::pair<QAction *, fx::BandType>> types;
		for (int t = 0; t <= (int)fx::BandType::Notch; t++) {
			QAction *a = m.addAction(TypeName((fx::BandType)t));
			a->setCheckable(true);
			a->setChecked(b.type == (fx::BandType)t);
			types.push_back({a, (fx::BandType)t});
		}
		m.addSeparator();
		QAction *on = m.addAction(TR("Sound", "Band on"));
		on->setCheckable(true);
		on->setChecked(b.on);
		QAction *zero = m.addAction(TR("Sound", "Gain to 0 dB"));
		QAction *del = m.addAction(TR("Sound", "Delete the band"));
		QAction *got = m.exec(e->globalPos());
		if (!got)
			return;
		if (got == del) {
			Remove(h);
			return;
		}
		if (got == on)
			b.on = on->isChecked();
		else if (got == zero)
			b.gain = 0.0;
		for (auto &[a, t] : types)
			if (a == got)
				b.type = t;
		Edited();
	}
	void keyPressEvent(QKeyEvent *e) override
	{
		if ((e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) && sel_ >= 0) {
			Remove(sel_);
			return;
		}
		QWidget::keyPressEvent(e);
	}

private:
	static constexpr double kRange = 24.0;
	static constexpr double kDot = 8.0;

	void Remove(int i)
	{
		for (int k = i; k + 1 < p_->bands; k++)
			p_->band[(size_t)k] = p_->band[(size_t)k + 1];
		p_->bands--;
		Select(std::min(i, p_->bands - 1));
		Edited();
	}
	void Edited()
	{
		update();
		if (onEdited)
			onEdited();
	}
	/* one value per plot column: the loudest FFT bin there (dBFS), falling back slowly */
	void Spectrum(const std::vector<float> &x, std::vector<float> &out)
	{
		const size_t n = x.size();
		if (n < 64)
			return;
		std::vector<std::complex<float>> a(n);
		double wsum = 0.0;
		for (size_t i = 0; i < n; i++) {
			const double w = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * (double)i / (double)(n - 1));
			wsum += w;
			a[i] = std::complex<float>((float)(x[i] * w), 0.0f);
		}
		Fft(a);
		const QRectF r = Plot();
		const int cols = std::max(2, (int)r.width());
		std::vector<float> now((size_t)cols, -120.0f);
		const double binHz = rate_ / (double)n;
		for (int c = 0; c < cols; c++) {
			const double f0 = FOf(r.left() + c - 0.5), f1 = FOf(r.left() + c + 0.5);
			double m = 0.0;
			if ((f1 - f0) / binHz < 1.5) { /* narrower than a bin (the lows): between the two nearest bins */
				const double pos = std::clamp(FOf(r.left() + c) / binHz, 1.0, (double)(n / 2 - 2));
				const size_t k = (size_t)pos;
				const double t = pos - (double)k;
				m = std::abs(a[k]) * (1.0 - t) + std::abs(a[k + 1]) * t;
			} else {
				const size_t b0 = (size_t)std::max(1.0, std::floor(f0 / binHz));
				const size_t b1 = std::min((size_t)std::ceil(f1 / binHz), n / 2 - 1);
				for (size_t b = b0; b <= b1; b++)
					m = std::max(m, (double)std::abs(a[b]));
			}
			now[(size_t)c] = (float)(20.0 * std::log10(std::max(1e-9, m * 2.0 / wsum)));
		}
		if (out.size() != now.size())
			out = now;
		for (size_t i = 0; i < now.size(); i++)
			out[i] = std::max(now[i], out[i] - 1.5f);
	}

	fx::Params *p_;
	double rate_ = 48000.0;
	int sel_ = -1, drag_ = -1;
	int handle_ = None, hoverHandle_ = None, startSlope_ = 0;
	double startQ_ = 1.0, startOut_ = 0.0;
	QPointF last_, start_, travel_;
	std::vector<float> preDb_, postDb_;
};

/* ---- the processing panel: EQ (graph + selected band) and gate / compressor / limiter ---- */
class FxPanel : public QWidget {
public:
	FxPanel(std::shared_ptr<fx::Chain> chain, std::function<void()> changed, QWidget *parent)
		: QWidget(parent), chain_(std::move(chain)), changed_(std::move(changed))
	{
		p_ = chain_->Get();
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(0, 0, 0, 0);

		/* the channels: what reaches the left and the right (a stereo mic with one live side), their phase -
		 * first in the processing (an input's window puts this row at its very top, ChannelsRow) */
		{
			chanRow_ = new QWidget(this);
			auto *row = new QHBoxLayout(chanRow_);
			row->setContentsMargins(0, 0, 0, 0);
			auto *cl = new QLabel(QString("<b>%1</b>").arg(TR("Sound", "Channels").toHtmlEscaped()), this);
			row->addWidget(cl);
			chanMode_ = new QComboBox(this);
			chanMode_->setObjectName("fxChannels");
			chanMode_->addItem(TR("Sound", "Stereo (as it comes)"), (int)fx::ChannelMode::Stereo);
			chanMode_->addItem(TR("Sound", "Left to both"), (int)fx::ChannelMode::LeftBoth);
			chanMode_->addItem(TR("Sound", "Right to both"), (int)fx::ChannelMode::RightBoth);
			chanMode_->addItem(TR("Sound", "Swap left and right"), (int)fx::ChannelMode::Swap);
			chanMode_->addItem(TR("Sound", "Mono (left + right)"), (int)fx::ChannelMode::Mono);
			chanMode_->setToolTip(TR("Sound", "First in the processing: a mic set up as stereo with only one side live - «Left to both» puts its sound in both channels. Works even with «Bypass all»."));
			connect(chanMode_, QOverload<int>::of(&QComboBox::activated), this, [this](int i) {
				p_.channels = (fx::ChannelMode)chanMode_->itemData(i).toInt();
				Apply();
			});
			row->addWidget(chanMode_);
			invL_ = new QCheckBox(TR("Sound", "Phase L ⟲"), this);
			invR_ = new QCheckBox(TR("Sound", "Phase R ⟲"), this);
			invL_->setToolTip(TR("Sound", "Invert the left channel's phase (two mics cancelling each other)"));
			invR_->setToolTip(TR("Sound", "Invert the right channel's phase"));
			connect(invL_, &QCheckBox::toggled, this, [this](bool b) {
				if (syncing_)
					return;
				p_.invertL = b;
				Apply();
			});
			connect(invR_, &QCheckBox::toggled, this, [this](bool b) {
				if (syncing_)
					return;
				p_.invertR = b;
				Apply();
			});
			row->addWidget(invL_);
			row->addWidget(invR_);
			row->addStretch(1);
			v->addWidget(chanRow_);
		}

		/* the EQ */
		auto *eqBox = new QGroupBox(TR("Sound", "Parametric EQ"), this);
		auto *ev = new QVBoxLayout(eqBox);
		auto *bar = new QHBoxLayout();
		eqOn_ = new QCheckBox(TR("Sound", "EQ on"), eqBox);
		eqOn_->setToolTip(TR("Sound", "The EQ on or off (the bands are kept)"));
		connect(eqOn_, &QCheckBox::toggled, this, [this](bool on) {
			p_.eqOn = on;
			Apply();
		});
		bar->addWidget(eqOn_);
		bar->addSpacing(8);
		bar->addWidget(new QLabel(TR("Sound", "Preset"), eqBox));
		preset_ = new QComboBox(eqBox);
		preset_->addItem(TR("Sound", "— choose —"), "");
		preset_->addItem(TR("Sound", "Voice"), "voice");
		preset_->addItem(TR("Sound", "Music"), "music");
		preset_->addItem(TR("Sound", "Phone cut"), "phone");
		preset_->addItem(TR("Sound", "Flat (no bands)"), "flat");
		preset_->setToolTip(TR("Sound", "Ready band sets: they replace the bands"));
		connect(preset_, &QComboBox::activated, this, [this](int i) {
			const QString k = preset_->itemData(i).toString();
			if (k.isEmpty())
				return;
			fx::EqPreset(k.toLatin1().constData(), p_);
			graph_->Select(p_.bands > 0 ? 0 : -1);
			Apply();
			preset_->setCurrentIndex(0);
		});
		bar->addWidget(preset_);
		bar->addSpacing(8);
		auto *pre = new QCheckBox(TR("Sound", "Spectrum before"), eqBox);
		pre->setChecked(true);
		pre->setToolTip(TR("Sound", "The analyser: the sound before the EQ (grey)"));
		auto *post = new QCheckBox(TR("Sound", "after"), eqBox);
		post->setChecked(true);
		post->setToolTip(TR("Sound", "The analyser: the sound after the whole processing (blue)"));
		bar->addWidget(pre);
		bar->addWidget(post);
		bar->addStretch(1);
		bypass_ = new QPushButton(TR("Sound", "Bypass all"), eqBox);
		bypass_->setCheckable(true);
		bypass_->setToolTip(TR("Sound", "Every effect off at once to compare (the gain stays); press again — back"));
		connect(bypass_, &QPushButton::toggled, this, [this](bool on) {
			p_.bypass = on;
			Apply();
		});
		bar->addWidget(bypass_);
		auto *reset = new QPushButton(TR("Sound", "Reset"), eqBox);
		reset->setToolTip(TR("Sound", "Every effect off and to its defaults, no EQ bands (the gain stays)"));
		connect(reset, &QPushButton::clicked, this, [this]() {
			const double trim = p_.trim;
			p_ = fx::Params();
			p_.trim = trim;
			graph_->Select(-1);
			Apply();
		});
		bar->addWidget(reset);
		ev->addLayout(bar);

		graph_ = new EqGraph(&p_, eqBox);
		graph_->onEdited = [this]() { Apply(); };
		graph_->onSelect = [this](int) { ShowBand(); };
		connect(pre, &QCheckBox::toggled, this, [this](bool on) {
			graph_->showPre = on;
			graph_->update();
		});
		connect(post, &QCheckBox::toggled, this, [this](bool on) {
			graph_->showPost = on;
			graph_->update();
		});
		ev->addWidget(graph_, 1);

		/* the bands: a button each (select), then the selected band's numbers */
		auto *bandRow = new QHBoxLayout();
		bandRow->addWidget(new QLabel(TR("Sound", "Band"), eqBox));
		for (int i = 0; i < fx::kMaxBands; i++) {
			auto *b = new QPushButton(QString::number(i + 1), eqBox);
			b->setCheckable(true);
			b->setMinimumWidth(fontMetrics().horizontalAdvance("88") + 14);
			b->setToolTip(TR("Sound", "Select band %1").arg(i + 1));
			connect(b, &QPushButton::clicked, this, [this, i]() { graph_->Select(i < p_.bands ? i : -1); });
			bandBtns_[(size_t)i] = b;
			bandRow->addWidget(b);
		}
		auto *add = new QPushButton(TR("Sound", "+ Band"), eqBox);
		add->setToolTip(TR("Sound", "Add a band (bell at 1 kHz); also: double click on the graph"));
		connect(add, &QPushButton::clicked, this, [this]() {
			if (p_.bands >= fx::kMaxBands)
				return;
			p_.band[(size_t)p_.bands++] = fx::Band{true, fx::BandType::Bell, 1000.0, 0.0, 1.0, 12};
			p_.eqOn = true;
			graph_->Select(p_.bands - 1);
			Apply();
		});
		bandRow->addWidget(add);
		bandRow->addStretch(1);
		ev->addLayout(bandRow);

		/* the selected band: on, type, then knobs (frequency, gain, Q), the slope of a cut; on the right
		 * the EQ's output gain */
		auto *edit = new QHBoxLayout();
		auto *typeCol = new QVBoxLayout();
		bandOn_ = new QCheckBox(TR("Sound", "Band on"), eqBox);
		bandOn_->setToolTip(TR("Sound", "This band on or off"));
		type_ = new QComboBox(eqBox);
		for (int t = 0; t <= (int)fx::BandType::Notch; t++)
			type_->addItem(TypeName((fx::BandType)t), t);
		type_->setToolTip(TR("Sound", "Type of the band"));
		slope_ = new QComboBox(eqBox);
		for (int s : {12, 24, 48})
			slope_->addItem(TR("Sound", "%1 dB/oct").arg(s), s);
		slope_->setToolTip(TR("Sound", "Slope of a cut; also: drag the triangles above and below its point"));
		typeCol->addStretch(1);
		typeCol->addWidget(bandOn_);
		typeCol->addWidget(type_);
		typeCol->addWidget(slope_);
		typeCol->addStretch(1);
		edit->addLayout(typeCol);
		freq_ = new knobui::Knob(TR("Sound", "Frequency"), {20.0, 20000.0, 1000.0, 0, TR("Sound", " Hz"), true, 0.0, false, true}, eqBox);
		gain_ = new knobui::Knob(TR("Sound", "Gain"), {-24.0, 24.0, 0.0, 1, TR("Sound", " dB"), false, 0.0, false, false, true}, eqBox);
		q_ = new knobui::Knob(TR("Sound", "Width (Q)"), {0.1, 18.0, 0.707, 2, QString(), true}, eqBox);
		q_->SetToolTip(TR("Sound", "Width of the band: a low Q is wide, a high Q narrow; also: drag the triangles beside its point"));
		edit->addWidget(freq_);
		edit->addWidget(gain_);
		edit->addWidget(q_);
		edit->addStretch(1);
		auto *del = new QPushButton(TR("Sound", "Delete the band"), eqBox);
		del->setToolTip(TR("Sound", "Delete the selected band"));
		auto *delCol = new QVBoxLayout();
		delCol->addStretch(1);
		delCol->addWidget(del);
		delCol->addStretch(1);
		edit->addLayout(delCol);
		auto *sep = new QFrame(eqBox);
		sep->setFrameShape(QFrame::VLine);
		sep->setStyleSheet("color: #3a3f47;");
		edit->addWidget(sep);
		out_ = new knobui::Knob(TR("Sound", "EQ output"), {-fx::kEqOutputDb, fx::kEqOutputDb, 0.0, 1, TR("Sound", " dB"), false, 0.0, false, false, true},
					eqBox);
		out_->SetToolTip(TR("Sound", "Output gain of the EQ, after its bands (±24 dB); also: the triangle on the graph's right edge"));
		edit->addWidget(out_);
		ev->addLayout(edit);
		auto band = [this]() -> fx::Band * {
			const int s = graph_->Selected();
			return s >= 0 && s < p_.bands ? &p_.band[(size_t)s] : nullptr;
		};
		connect(bandOn_, &QCheckBox::toggled, this, [this, band](bool on) {
			if (fx::Band *b = band(); b && !syncing_) {
				b->on = on;
				Apply();
			}
		});
		connect(type_, &QComboBox::activated, this, [this, band](int i) {
			if (fx::Band *b = band()) {
				b->type = (fx::BandType)type_->itemData(i).toInt();
				Apply();
			}
		});
		freq_->onChanged = [this, band](double v) {
			if (fx::Band *b = band()) {
				b->freq = v;
				Apply();
			}
		};
		gain_->onChanged = [this, band](double v) {
			if (fx::Band *b = band()) {
				b->gain = v;
				Apply();
			}
		};
		q_->onChanged = [this, band](double v) {
			if (fx::Band *b = band()) {
				b->q = v;
				Apply();
			}
		};
		out_->onChanged = [this](double v) {
			p_.eqOutput = v;
			if (v != 0.0)
				p_.eqOn = true;
			Apply();
		};
		connect(slope_, &QComboBox::activated, this, [this, band](int i) {
			if (fx::Band *b = band()) {
				b->slope = slope_->itemData(i).toInt();
				Apply();
			}
		});
		connect(del, &QPushButton::clicked, this, [this]() {
			const int s = graph_->Selected();
			if (s < 0 || s >= p_.bands)
				return;
			for (int k = s; k + 1 < p_.bands; k++)
				p_.band[(size_t)k] = p_.band[(size_t)k + 1];
			p_.bands--;
			graph_->Select(std::min(s, p_.bands - 1));
			Apply();
		});
		v->addWidget(eqBox, 1);

		/* dynamics: in the order of the chain around the EQ; knobs, then the gain reduction meter */
		auto *dyn = new QHBoxLayout();
		{
			auto *f = Group(dyn, TR("Sound", "Noise gate (before the EQ)"),
					TR("Sound", "Closes the channel while the sound is below the threshold (room noise, hum between phrases)"), &gateOn_,
					&fx::Params::gateOn);
			KnobAt(f, 0, 0, TR("Sound", "Threshold"), {-90, 0, -50, 1, TR("Sound", " dBFS")}, &fx::Params::gateThreshold);
			KnobAt(f, 0, 1, TR("Sound", "Attack"), {0.05, 200, 1, 2, TR("Sound", " ms"), true}, &fx::Params::gateAttack);
			KnobAt(f, 0, 2, TR("Sound", "Hold"), {0, 2000, 80, 0, TR("Sound", " ms"), true, 10.0}, &fx::Params::gateHold);
			KnobAt(f, 1, 0, TR("Sound", "Release"), {1, 5000, 150, 0, TR("Sound", " ms"), true}, &fx::Params::gateRelease);
			KnobAt(f, 1, 1, TR("Sound", "Range"), {-90, 0, -60, 1, TR("Sound", " dB")}, &fx::Params::gateRange);
			gGr_ = new GrMeter(f->parentWidget());
			f->addWidget(gGr_, 2, 0, 1, 3);
		}
		{
			auto *f = Group(dyn, TR("Sound", "Compressor"), TR("Sound", "Evens out the level: above the threshold the sound grows by 1/ratio"),
					&compOn_, &fx::Params::compOn);
			KnobAt(f, 0, 0, TR("Sound", "Threshold"), {-60, 0, -18, 1, TR("Sound", " dBFS")}, &fx::Params::compThreshold);
			KnobAt(f, 0, 1, TR("Sound", "Ratio"), {1, 50, 3, 1, QString(":1"), true}, &fx::Params::compRatio);
			KnobAt(f, 0, 2, TR("Sound", "Knee"), {0, 24, 6, 1, TR("Sound", " dB")}, &fx::Params::compKnee);
			KnobAt(f, 1, 0, TR("Sound", "Attack"), {0.05, 500, 10, 2, TR("Sound", " ms"), true}, &fx::Params::compAttack);
			KnobAt(f, 1, 1, TR("Sound", "Release"), {5, 5000, 120, 0, TR("Sound", " ms"), true}, &fx::Params::compRelease);
			KnobAt(f, 1, 2, TR("Sound", "Makeup"), {-12, fx::kGainMaxDb, 0, 1, TR("Sound", " dB"), false, 0.0, false, false, true},
			       &fx::Params::compMakeup);
			cGr_ = new GrMeter(f->parentWidget());
			f->addWidget(cGr_, 2, 0, 1, 3);
		}
		{
			auto *f = Group(dyn, TR("Sound", "Reverb"), TR("Sound", "A room around the sound: size, tail, pre-delay, dullness, width and how much of it"),
					&revOn_, &fx::Params::revOn);
			KnobAt(f, 0, 0, TR("Sound", "Room"), {0, 1, 0.5, 2, QString()}, &fx::Params::revRoom);
			KnobAt(f, 0, 1, TR("Sound", "Decay"), {0.2, 10, 1.6, 1, TR("Sound", " s"), true}, &fx::Params::revDecay);
			KnobAt(f, 0, 2, TR("Sound", "Pre-delay"), {0, 200, 15, 0, TR("Sound", " ms")}, &fx::Params::revPreDelay);
			KnobAt(f, 1, 0, TR("Sound", "Dull"), {0, 1, 0.4, 2, QString()}, &fx::Params::revDamp);
			KnobAt(f, 1, 1, TR("Sound", "Width"), {0, 1, 1.0, 2, QString()}, &fx::Params::revWidth);
			KnobAt(f, 1, 2, TR("Sound", "Dry / Wet"), {0, 1, 0.25, 2, QString()}, &fx::Params::revMix);
			revView_ = new fxui::ReverbView(f->parentWidget());
			f->addWidget(revView_, 2, 0, 1, 3);
			revSolo_ = new QPushButton(TR("Sound", "Only the effect"), f->parentWidget());
			revSolo_->setObjectName("fxReverbSolo");
			revSolo_->setCheckable(true);
			revSolo_->setToolTip(TR("Sound", "Hear the reverb alone (as Dry / Wet at 1) to set its room and tail; off - back to your mix. "
							 "Not saved: the next start plays your mix"));
			revSolo_->setStyleSheet("QPushButton:checked { background: #f28c1e; color: #111; border: 1px solid #f28c1e; font-weight: bold; }");
			connect(revSolo_, &QPushButton::toggled, this, [this](bool on) {
				if (syncing_)
					return;
				p_.revSolo = on;
				if (on)
					p_.revOn = true;
				Apply();
			});
			f->addWidget(revSolo_, 3, 0, 1, 3);
			revPreset_ = new QComboBox(f->parentWidget());
			revPreset_->setObjectName("fxReverbPreset");
			revPreset_->addItem(TR("Sound", "— own —"), "");
			revPreset_->addItem(TR("Sound", "Small room"), "room");
			revPreset_->addItem(TR("Sound", "Studio"), "studio");
			revPreset_->addItem(TR("Sound", "Hall"), "hall");
			revPreset_->addItem(TR("Sound", "Plate"), "plate");
			revPreset_->addItem(TR("Sound", "Church"), "church");
			connect(revPreset_, QOverload<int>::of(&QComboBox::activated), this, [this](int i) {
				const QString k = revPreset_->itemData(i).toString();
				if (k.isEmpty())
					return;
				fx::ReverbPreset(k.toLatin1().constData(), p_);
				p_.revOn = true;
				Apply();
			});
			f->addWidget(revPreset_, 4, 0, 1, 3);
		}
		{
			auto *f = Group(dyn, TR("Sound", "Limiter (last)"),
					TR("Sound", "Brickwall with look-ahead: the sound never goes above the ceiling, whatever the gain"), &limOn_,
					&fx::Params::limOn);
			KnobAt(f, 0, 0, TR("Sound", "Ceiling"), {-30, 0, -1, 1, TR("Sound", " dBFS")}, &fx::Params::limCeiling);
			KnobAt(f, 0, 1, TR("Sound", "Release"), {1, 2000, 60, 0, TR("Sound", " ms"), true}, &fx::Params::limRelease);
			KnobAt(f, 0, 2, TR("Sound", "Look-ahead"), {1, 5, 2, 1, TR("Sound", " ms")}, &fx::Params::limLookahead);
			f->setRowStretch(1, 1);
			lGr_ = new GrMeter(f->parentWidget());
			f->addWidget(lGr_, 2, 0, 1, 3);
		}
		v->addLayout(dyn);
		auto *order = new QLabel(TR("Sound", "Order: channels → gain → echo cancellation → noise gate → EQ → compressor → reverb → limiter → fader"), this);
		order->setObjectName("settingsNote");
		order->setWordWrap(true);
		v->addWidget(order);

		Sync();
		chain_->SetAnalyser(true);
		timer_ = new QTimer(this);
		connect(timer_, &QTimer::timeout, this, [this]() { Tick(); });
		timer_->start(33);
	}
	~FxPanel() override { chain_->SetAnalyser(false); }

	EqGraph *Graph() const { return graph_; }
	fx::Params &P() { return p_; }
	/* applies p_ to the chain (keeps the gain set elsewhere) */
	void Apply()
	{
		p_.trim = chain_->Trim();
		chain_->Set(p_);
		Sync();
		graph_->update();
		if (changed_)
			changed_();
	}
	/* the row of the channels (an input's window moves it to its top: first in the processing) */
	QWidget *ChannelsRow() const { return chanRow_; }
	void Reload()
	{
		p_ = chain_->Get();
		Sync();
		graph_->update();
	}

protected:
	/* the window closed: «Only the effect» does not stay on by itself */
	void hideEvent(QHideEvent *e) override
	{
		if (p_.revSolo) {
			p_.revSolo = false;
			Apply();
		}
		QWidget::hideEvent(e);
	}

private:
	/* a box of one effect: its on / off check box as the title row, then a grid of knobs */
	QGridLayout *Group(QHBoxLayout *row, const QString &title, const QString &tip, QCheckBox **on, bool fx::Params::*field)
	{
		auto *box = new QGroupBox(this);
		box->setToolTip(tip);
		auto *v = new QVBoxLayout(box);
		auto *c = new QCheckBox(title, box);
		QFont f = c->font();
		f.setBold(true);
		c->setFont(f);
		c->setToolTip(tip);
		connect(c, &QCheckBox::toggled, this, [this, field](bool b) {
			if (syncing_)
				return;
			p_.*field = b;
			Apply();
		});
		*on = c;
		v->addWidget(c);
		auto *g = new QGridLayout();
		g->setHorizontalSpacing(6);
		g->setVerticalSpacing(4);
		v->addLayout(g, 1);
		row->addWidget(box, 1);
		return g;
	}
	knobui::Knob *KnobAt(QGridLayout *g, int row, int col, const QString &title, const knobui::Spec &spec, double fx::Params::*field)
	{
		auto *k = new knobui::Knob(title, spec, g->parentWidget());
		k->onChanged = [this, field](double v) {
			p_.*field = v;
			Apply();
		};
		g->addWidget(k, row, col, Qt::AlignHCenter | Qt::AlignBottom);
		knobs_.push_back({k, field});
		return k;
	}
	void ShowBand()
	{
		const bool was = syncing_;
		syncing_ = true;
		const int s = graph_->Selected();
		const bool have = s >= 0 && s < p_.bands;
		for (QWidget *w : std::initializer_list<QWidget *>{bandOn_, type_, freq_, gain_, q_, slope_})
			w->setEnabled(have);
		for (int i = 0; i < fx::kMaxBands; i++) {
			QPushButton *b = bandBtns_[(size_t)i];
			b->setVisible(i < p_.bands);
			b->setChecked(i == s);
			const QColor c = i < p_.bands && p_.band[(size_t)i].on ? BandColor(i) : QColor(90, 95, 105);
			b->setStyleSheet(QString("QPushButton { color: %1; font-weight: bold; }").arg(c.name()));
		}
		if (have) {
			const fx::Band &b = p_.band[(size_t)s];
			bandOn_->setChecked(b.on);
			type_->setCurrentIndex((int)b.type);
			freq_->SetValue(b.freq);
			gain_->SetValue(b.gain);
			q_->SetValue(b.q);
			slope_->setCurrentIndex(b.slope >= 48 ? 2 : b.slope >= 24 ? 1 : 0);
			gain_->setEnabled(HasGain(b.type));
			slope_->setEnabled(IsCut(b.type));
			q_->setEnabled(!IsCut(b.type) || b.slope == 12);
		}
		syncing_ = was;
	}
	void Sync()
	{
		syncing_ = true;
		const QSignalBlocker b1(eqOn_), b2(bypass_), b3(gateOn_), b4(compOn_), b5(limOn_), b6(revOn_), b7(chanMode_), b8(invL_), b9(invR_);
		revOn_->setChecked(p_.revOn);
		chanMode_->setCurrentIndex(std::max(0, chanMode_->findData((int)p_.channels)));
		invL_->setChecked(p_.invertL);
		invR_->setChecked(p_.invertR);
		eqOn_->setChecked(p_.eqOn);
		bypass_->setChecked(p_.bypass);
		gateOn_->setChecked(p_.gateOn);
		compOn_->setChecked(p_.compOn);
		limOn_->setChecked(p_.limOn);
		for (auto &[k, field] : knobs_)
			k->SetValue(p_.*field);
		out_->SetValue(p_.eqOutput);
		{ /* the preset the knobs are at (or «own»), the solo, the picture of the tail */
			const QSignalBlocker b(revPreset_), b2(revSolo_);
			revPreset_->setCurrentIndex(std::max(0, revPreset_->findData(QString::fromLatin1(fx::ReverbPresetOf(p_)))));
			revSolo_->setChecked(p_.revSolo);
			revView_->Set(p_);
		}
		ShowBand();
		syncing_ = false;
	}
	void Tick()
	{
		float g = 0, c = 0, l = 0;
		chain_->Reduction(g, c, l);
		gGr_->SetDb(g);
		cGr_->SetDb(c);
		lGr_->SetDb(l);
		std::vector<float> pre, post;
		if (chain_->Spectrum(pre, post, 4096))
			graph_->Feed(pre, post);
	}

	std::shared_ptr<fx::Chain> chain_;
	std::function<void()> changed_;
	fx::Params p_;
	bool syncing_ = false;
	EqGraph *graph_ = nullptr;
	QCheckBox *eqOn_ = nullptr, *bandOn_ = nullptr, *gateOn_ = nullptr, *compOn_ = nullptr, *limOn_ = nullptr;
	QCheckBox *revOn_ = nullptr, *invL_ = nullptr, *invR_ = nullptr;
	QComboBox *chanMode_ = nullptr, *revPreset_ = nullptr;
	QWidget *chanRow_ = nullptr;
	QPushButton *revSolo_ = nullptr;
	fxui::ReverbView *revView_ = nullptr;
	QComboBox *preset_ = nullptr, *type_ = nullptr, *slope_ = nullptr;
	QPushButton *bypass_ = nullptr;
	std::array<QPushButton *, fx::kMaxBands> bandBtns_{};
	knobui::Knob *freq_ = nullptr, *gain_ = nullptr, *q_ = nullptr, *out_ = nullptr;
	GrMeter *gGr_ = nullptr, *cGr_ = nullptr, *lGr_ = nullptr;
	std::vector<std::pair<knobui::Knob *, double fx::Params::*>> knobs_;
	QTimer *timer_ = nullptr;
};

/* ---- «Аудио настройки» of an input ---- */
class AudioSettingsDialog : public QDialog {
public:
	AudioSettingsDialog(myobs::Switcher *sw, obs_source_t *src, const QString &name, int busCount, std::function<void()> changed,
			    QWidget *parent)
		: QDialog(parent), sw_(sw), src_(src), changed_(std::move(changed))
	{
		setWindowTitle(TR("Sound", "Audio settings — %1").arg(name));
		myobs::AudioBus &a = sw_->Audio();
		auto *v = new QVBoxLayout(this);
		auto *top = new QHBoxLayout();
		auto *f = new QFormLayout();
		f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

		auto *gain = new knobui::Knob(QString(), GainSpec(), this, knobui::Look::Slider);
		gain->setObjectName("trimSlider");
		gain->SetValue(sound::DbFromLin(a.Trim(src_)));
		gain->SetToolTip(TR("Sound", "Gain (trim) before the fader: brings a quiet or loud source to a normal level; −∞…+40 dB."));
		gain->onChanged = [this](double db) {
			sw_->Audio().SetTrim(src_, GainLin(db));
			Changed();
		};
		f->addRow(TR("Sound", "Gain (trim)"), gain);

		auto *bal = new QSlider(Qt::Horizontal, this);
		bal->setRange(-100, 100);
		bal->setValue((int)std::lround(a.Balance(src_) * 100.0f));
		bal->setToolTip(TR("Sound", "Balance: left −100, centre 0, right 100."));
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

		auto *delay = new knobui::Knob(QString(), {0.0, 2000.0, 0.0, 0, TR("Sound", " ms")}, this, knobui::Look::Slider);
		delay->SetValue((double)(myobs::InputSoundDelayNs(src_) / 1000000)); /* without the AI key's share */
		delay->SetToolTip(TR("Sound", "Delay of the sound, for lip-sync with a picture that comes late (camera, NDI)."));
		delay->onChanged = [this](double ms) {
			myobs::SetInputSoundDelayNs(src_, (int64_t)std::llround(ms) * 1000000);
			Changed();
		};
		f->addRow(TR("Sound", "Delay"), delay);
		top->addLayout(f, 1);

		auto *sends = new QGroupBox(TR("Sound", "Send level to the buses (0 dB — as the fader)"), this);
		auto *g = new QGridLayout(sends);
		for (int b = 0; b < busCount; b++) {
			auto *s = new knobui::Knob(audioui::BusLetter(b), GainSpec(), sends);
			s->setObjectName("sendKnob");
			s->SetValue(sound::DbFromLin(a.SendLevel(src_, b)));
			s->SetToolTip(TR("Sound", "How much of this input goes to bus %1 (the bus button must be on)").arg(audioui::BusLetter(b)));
			s->onChanged = [this, b](double db) {
				sw_->Audio().SetSendLevel(src_, b, GainLin(db));
				Changed();
			};
			g->addWidget(s, b / 4, b % 4, Qt::AlignHCenter);
		}
		top->addWidget(sends, 1);
		v->addLayout(top);
		/* echo cancellation (aec_ui.hpp): after the channels and the gain, before the rest of the processing - only
		 * where a live microphone can come in (a mic, a camera, a capture card, NDI / SRT from a mixer), or where it
		 * was turned on before */
		if (EchoOn(src_)) /* echo cancellation is now set on the bus given to the guests; an input where it was on keeps it, to turn it off */
			v->addWidget(new aecui::AecBox(a, src_, busCount, [this]() { Changed(); }, this));

		panel_ = new FxPanel(myobs::fx::InputChain(src_), [this]() { Changed(); }, this);
		v->addWidget(panel_, 1);
		/* top to bottom as the sound goes: the channels first, then the gain, the echo cancellation, the effects */
		if (QWidget *ch = panel_->ChannelsRow())
			v->insertWidget(0, ch);

		auto *box = new QDialogButtonBox(QDialogButtonBox::Close, this);
		connect(box, &QDialogButtonBox::rejected, this, &QDialog::accept);
		v->addWidget(box);
		resize(980, 940);
	}
	FxPanel *Panel() const { return panel_; }

private:
	/* an input whose sound can be a live microphone in the room */
	static bool MicLike(obs_source_t *s)
	{
		const char *id = s ? obs_source_get_unversioned_id(s) : nullptr;
		if (!id)
			return false;
		static const char *kinds[] = {"wasapi_input_capture", "dshow_input", "decklink-input", "myobs_ndi", "myobs_net",
					      "coreaudio_input_capture", "pulse_input_capture", "alsa_input_capture", "av_capture_input"};
		for (const char *k : kinds)
			if (std::strcmp(id, k) == 0)
				return true;
		return false;
	}
	static bool EchoOn(obs_source_t *s)
	{
		const auto c = myobs::aec::FindInput(s);
		return c && c->Get().on;
	}
	void Changed()
	{
		if (changed_)
			changed_();
	}
	myobs::Switcher *sw_;
	obs_source_t *src_;
	std::function<void()> changed_;
	FxPanel *panel_ = nullptr;
};

/* ---- «Обработка» of a bus ---- */
class BusFxDialog : public QDialog {
public:
	BusFxDialog(myobs::AudioBus &a, int bus, QWidget *parent) : QDialog(parent), a_(a), bus_(bus)
	{
		setWindowTitle(bus == 0 ? TR("Sound", "Processing — Master") : TR("Sound", "Processing — bus %1").arg(audioui::BusLetter(bus)));
		auto *v = new QVBoxLayout(this);
		auto *f = new QFormLayout();
		auto *gain = new knobui::Knob(QString(), GainSpec(), this, knobui::Look::Slider);
		gain->setObjectName("busGainSlider");
		gain->SetValue(sound::DbFromLin(a.BusFx(bus)->Trim()));
		gain->SetToolTip(TR("Sound", "Gain of the bus sum before its processing and its fader; −∞…+40 dB"));
		gain->onChanged = [this](double db) {
			a_.BusFx(bus_)->SetTrim(GainLin(db));
			sound::SaveBusFx(a_);
		};
		f->addRow(TR("Sound", "Gain"), gain);
		v->addLayout(f);
		auto *note = new QLabel(TR("Sound", "Works on everything the bus feeds: stream and recording, devices, calls (a call's return without the guest is processed the same way)."), this);
		note->setObjectName("settingsNote");
		note->setWordWrap(true);
		v->addWidget(note);
		/* echo cancellation of the bus given to the guests (aec_ui.hpp): its sum of everything but the calls */
		if (bus > 0)
			v->addWidget(new aecui::AecBox(a, nullptr, myobs::kMaxBuses, [this]() { sound::SaveBusFx(a_); }, this, bus));
		panel_ = new FxPanel(a.BusFx(bus), [this]() { sound::SaveBusFx(a_); }, this);
		v->addWidget(panel_, 1);
		auto *box = new QDialogButtonBox(QDialogButtonBox::Close, this);
		connect(box, &QDialogButtonBox::rejected, this, &QDialog::accept);
		v->addWidget(box);
		resize(980, 760);
	}
	FxPanel *Panel() const { return panel_; }

private:
	myobs::AudioBus &a_;
	int bus_;
	FxPanel *panel_ = nullptr;
};

/* demo screenshots: the host microphone with a voice EQ (an output gain of +2 dB), gate, compressor and
 * limiter, its dialog with the live spectrum; then the Master's processing (a limiter for the stream).
 * `prefix` goes before the file names (dpi150_ ...); `inspect` sees each dialog before its screenshot (the
 * checks that nothing is cut); `done` runs after the last one. */
inline void DemoShots(myobs::Switcher *sw, const QString &dir, QWidget *parent, const QString &prefix = QString(),
		      std::function<void(QDialog *, const QString &)> inspect = {}, std::function<void()> done = {}, int waitMs = 3000)
{
	obs_source_t *mic = nullptr;
	QString micName;
	for (int i = 0; i < sw->InputCount() && !mic; i++)
		if (QString::fromStdString(sw->InputName(i)) == TR("Demo", "Host microphone")) {
			mic = sw->InputSource(i);
			micName = QString::fromStdString(sw->InputName(i));
		}
	if (!mic && sw->InputCount() > 0) {
		mic = sw->InputSource(0);
		micName = QString::fromStdString(sw->InputName(0));
	}
	if (!mic) {
		if (done)
			done();
		return;
	}
	auto chain = fx::InputChain(mic);
	fx::Params p = chain->Get();
	fx::EqPreset("voice", p);
	p.band[1].gain = -4.0;
	p.band[(size_t)p.bands++] = fx::Band{true, fx::BandType::Notch, 6300.0, 0.0, 6.0, 12};
	p.eqOutput = 2.0;
	p.gateOn = true;
	p.gateThreshold = -55.0;
	p.compOn = true;
	p.compThreshold = -26.0;
	p.compRatio = 3.0;
	p.compMakeup = 4.0;
	p.limOn = true;
	p.limCeiling = -1.0;
	chain->Set(p);
	auto *d = new AudioSettingsDialog(sw, mic, micName, 3, nullptr, parent);
	d->setAttribute(Qt::WA_DeleteOnClose);
	d->show();
	d->Panel()->Graph()->Select(2);
	QTimer::singleShot(waitMs, d, [d, dir, sw, parent, prefix, inspect, done, waitMs]() {
		if (inspect)
			inspect(d, "audio_fx");
		d->grab().save(dir + "/" + prefix + "36_audio_fx.png");
		blog(LOG_INFO, "demo screenshot %s36_audio_fx.png", prefix.toUtf8().constData());
		d->close();
		auto master = sw->Audio().BusFx(0);
		fx::Params m = master->Get();
		m.compOn = true;
		m.compThreshold = -14.0;
		m.compRatio = 2.0;
		m.limOn = true;
		m.limCeiling = -1.0;
		fx::EqPreset("music", m);
		master->Set(m);
		auto *b = new BusFxDialog(sw->Audio(), 0, parent);
		b->setAttribute(Qt::WA_DeleteOnClose);
		b->show();
		b->Panel()->Graph()->Select(0); /* a low cut: its slope triangles */
		QTimer::singleShot(waitMs * 5 / 6, b, [b, dir, prefix, inspect, done]() {
			if (inspect)
				inspect(b, "bus_fx");
			b->grab().save(dir + "/" + prefix + "37_bus_fx.png");
			blog(LOG_INFO, "demo screenshot %s37_bus_fx.png", prefix.toUtf8().constData());
			b->close();
			if (done)
				done();
		});
	});
}

} // namespace audiodlg
