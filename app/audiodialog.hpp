/* «Аудио настройки» of one input (the ⚙ on its mixer strip) and «Обработка» of a bus (the ⚙ on a bus
 * strip), vMix-like. Input: gain (trim), balance, delay (lip-sync), the send level to each bus; both:
 * the processing (core/audiofx.hpp) in its fixed order gain -> noise gate -> parametric EQ ->
 * compressor -> limiter, the same for every input type (microphones, cameras, NDI, calls, Zoom,
 * browser, clips) and for the buses.
 *
 * The parametric EQ is drawn like SoundFlow's: a frequency response graph 20 Hz – 20 kHz (log),
 * ±24 dB, up to 8 bands as numbered points (drag = frequency and gain, Shift = fine, wheel = Q or the
 * slope of a cut, double click = add / remove, right click = type, on / off, delete), the live spectrum
 * before the EQ (grey) and after the whole chain (coloured) behind the curve, presets, bypass, reset;
 * the selected band's numbers below the graph. Gate, compressor and limiter with their gain reduction
 * meters. Every change applies at once (smoothed in the DSP, no clicks) and is saved with the input or
 * in the mixer state (buses). */
#pragma once

#include "i18n.hpp"

#include "audiofx.hpp"
#include "audiowidgets.hpp"
#include "props.hpp"
#include "soundstate.hpp"
#include "switcher.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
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
				   TR("Sound", "GR %1 dB").arg(shown_ > -0.05f ? QString("0.0") : QString::fromUtf8("−") + QString::number(-shown_, 'f', 1)));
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
		setToolTip(TR("Sound", "Drag a point: frequency and gain (Shift — finer). Wheel: width (Q), on a cut — its slope. Double click: add a band / remove it. Right click: type, on / off, delete."));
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
			const int w = fontMetrics().horizontalAdvance(t) + 14, h = fontMetrics().height() + 6;
			QRectF box(c.x() - w / 2.0, c.y() - kDot - h - 8, w, h);
			if (box.top() < r.top() + 2)
				box.moveTop(c.y() + kDot + 8);
			box.moveLeft(std::clamp(box.left(), r.left() + 2, r.right() - w - 2));
			p.fillRect(box, QColor(30, 32, 39, 235));
			p.setPen(QColor("#3a3f47"));
			p.drawRect(box);
			p.setPen(QColor("#e4e6ea"));
			p.drawText(box, Qt::AlignCenter, t);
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
		const int h = Hit(e->position());
		if (e->button() == Qt::LeftButton) {
			Select(h);
			drag_ = h;
			last_ = e->position();
		}
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (drag_ < 0 || !(e->buttons() & Qt::LeftButton)) {
			setCursor(Hit(e->position()) >= 0 ? Qt::SizeAllCursor : Qt::ArrowCursor);
			return;
		}
		fx::Band &b = p_->band[(size_t)drag_];
		const double k = (e->modifiers() & Qt::ShiftModifier) ? 0.2 : 1.0;
		const QPointF d = (e->position() - last_) * k;
		last_ = e->position();
		const QPointF c = PointOf(drag_) + d;
		b.freq = std::clamp(FOf(c.x()), 20.0, 20000.0);
		if (HasGain(b.type))
			b.gain = std::round(DbOf(c.y()) * 10.0) / 10.0;
		Edited();
	}
	void mouseReleaseEvent(QMouseEvent *) override { drag_ = -1; }
	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		if (e->button() != Qt::LeftButton)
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
	QPointF last_;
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

		auto *edit = new QHBoxLayout();
		bandOn_ = new QCheckBox(TR("Sound", "On"), eqBox);
		bandOn_->setToolTip(TR("Sound", "This band on or off"));
		type_ = new QComboBox(eqBox);
		for (int t = 0; t <= (int)fx::BandType::Notch; t++)
			type_->addItem(TypeName((fx::BandType)t), t);
		freq_ = Spin(eqBox, 20.0, 20000.0, 0, 1.0, TR("Sound", " Hz"));
		gain_ = Spin(eqBox, -24.0, 24.0, 1, 0.5, TR("Sound", " dB"));
		q_ = Spin(eqBox, 0.1, 18.0, 2, 0.05, QString());
		slope_ = new QComboBox(eqBox);
		for (int s : {12, 24, 48})
			slope_->addItem(TR("Sound", "%1 dB/oct").arg(s), s);
		auto *del = new QPushButton(TR("Sound", "Delete"), eqBox);
		del->setToolTip(TR("Sound", "Delete the selected band"));
		edit->addWidget(bandOn_);
		edit->addWidget(new QLabel(TR("Sound", "Type"), eqBox));
		edit->addWidget(type_);
		edit->addWidget(new QLabel(TR("Sound", "Frequency"), eqBox));
		edit->addWidget(freq_);
		edit->addWidget(new QLabel(TR("Sound", "Gain"), eqBox));
		edit->addWidget(gain_);
		edit->addWidget(new QLabel("Q", eqBox));
		edit->addWidget(q_);
		edit->addWidget(new QLabel(TR("Sound", "Slope"), eqBox));
		edit->addWidget(slope_);
		edit->addStretch(1);
		edit->addWidget(del);
		ev->addLayout(edit);
		auto band = [this]() -> fx::Band * {
			const int s = graph_->Selected();
			return s >= 0 && s < p_.bands ? &p_.band[(size_t)s] : nullptr;
		};
		connect(bandOn_, &QCheckBox::toggled, this, [this, band](bool on) {
			if (fx::Band *b = band()) {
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
		connect(freq_, &QDoubleSpinBox::valueChanged, this, [this, band](double v) {
			if (fx::Band *b = band(); b && !syncing_) {
				b->freq = v;
				Apply();
			}
		});
		connect(gain_, &QDoubleSpinBox::valueChanged, this, [this, band](double v) {
			if (fx::Band *b = band(); b && !syncing_) {
				b->gain = v;
				Apply();
			}
		});
		connect(q_, &QDoubleSpinBox::valueChanged, this, [this, band](double v) {
			if (fx::Band *b = band(); b && !syncing_) {
				b->q = v;
				Apply();
			}
		});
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

		/* dynamics: in the order of the chain around the EQ */
		auto *dyn = new QHBoxLayout();
		{
			gate_ = new QGroupBox(TR("Sound", "Noise gate (before the EQ)"), this);
			gate_->setCheckable(true);
			gate_->setToolTip(TR("Sound", "Closes the channel while the sound is below the threshold (room noise, hum between phrases)"));
			auto *f = new QFormLayout(gate_);
			f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
			gThr_ = Row(f, TR("Sound", "Threshold"), -90, 0, 1, TR("Sound", " dBFS"), &fx::Params::gateThreshold);
			gAtt_ = Row(f, TR("Sound", "Attack"), 0.05, 200, 2, TR("Sound", " ms"), &fx::Params::gateAttack);
			gHold_ = Row(f, TR("Sound", "Hold"), 0, 2000, 0, TR("Sound", " ms"), &fx::Params::gateHold);
			gRel_ = Row(f, TR("Sound", "Release"), 1, 5000, 0, TR("Sound", " ms"), &fx::Params::gateRelease);
			gRange_ = Row(f, TR("Sound", "Range"), -90, 0, 1, TR("Sound", " dB"), &fx::Params::gateRange);
			gGr_ = new GrMeter(gate_);
			f->addRow(gGr_);
			connect(gate_, &QGroupBox::toggled, this, [this](bool on) {
				p_.gateOn = on;
				Apply();
			});
			dyn->addWidget(gate_, 1);
		}
		{
			comp_ = new QGroupBox(TR("Sound", "Compressor"), this);
			comp_->setCheckable(true);
			comp_->setToolTip(TR("Sound", "Evens out the level: above the threshold the sound grows by 1/ratio"));
			auto *f = new QFormLayout(comp_);
			f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
			cThr_ = Row(f, TR("Sound", "Threshold"), -60, 0, 1, TR("Sound", " dBFS"), &fx::Params::compThreshold);
			cRatio_ = Row(f, TR("Sound", "Ratio"), 1, 50, 1, QString(":1"), &fx::Params::compRatio);
			cAtt_ = Row(f, TR("Sound", "Attack"), 0.05, 500, 2, TR("Sound", " ms"), &fx::Params::compAttack);
			cRel_ = Row(f, TR("Sound", "Release"), 5, 5000, 0, TR("Sound", " ms"), &fx::Params::compRelease);
			cKnee_ = Row(f, TR("Sound", "Knee"), 0, 24, 1, TR("Sound", " dB"), &fx::Params::compKnee);
			cMake_ = Row(f, TR("Sound", "Makeup"), -12, 24, 1, TR("Sound", " dB"), &fx::Params::compMakeup);
			cGr_ = new GrMeter(comp_);
			f->addRow(cGr_);
			connect(comp_, &QGroupBox::toggled, this, [this](bool on) {
				p_.compOn = on;
				Apply();
			});
			dyn->addWidget(comp_, 1);
		}
		{
			lim_ = new QGroupBox(TR("Sound", "Limiter (last)"), this);
			lim_->setCheckable(true);
			lim_->setToolTip(TR("Sound", "Brickwall with look-ahead: the sound never goes above the ceiling, whatever the gain"));
			auto *f = new QFormLayout(lim_);
			f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
			lCeil_ = Row(f, TR("Sound", "Ceiling"), -30, 0, 1, TR("Sound", " dBFS"), &fx::Params::limCeiling);
			lRel_ = Row(f, TR("Sound", "Release"), 1, 2000, 0, TR("Sound", " ms"), &fx::Params::limRelease);
			lLook_ = Row(f, TR("Sound", "Look-ahead"), 1, 5, 1, TR("Sound", " ms"), &fx::Params::limLookahead);
			lGr_ = new GrMeter(lim_);
			f->addRow(lGr_);
			connect(lim_, &QGroupBox::toggled, this, [this](bool on) {
				p_.limOn = on;
				Apply();
			});
			dyn->addWidget(lim_, 1);
		}
		v->addLayout(dyn);
		auto *order = new QLabel(TR("Sound", "Order: gain → noise gate → EQ → compressor → limiter → fader"), this);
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
	void Reload()
	{
		p_ = chain_->Get();
		Sync();
		graph_->update();
	}

private:
	QDoubleSpinBox *Spin(QWidget *parent, double lo, double hi, int dec, double step, const QString &suffix)
	{
		auto *s = new QDoubleSpinBox(parent);
		s->setRange(lo, hi);
		s->setDecimals(dec);
		s->setSingleStep(step);
		s->setSuffix(suffix);
		s->setKeyboardTracking(false);
		return s;
	}
	QDoubleSpinBox *Row(QFormLayout *f, const QString &label, double lo, double hi, int dec, const QString &suffix,
			    double fx::Params::*field)
	{
		auto *s = Spin(f->parentWidget(), lo, hi, dec, dec >= 2 ? 0.1 : dec == 1 ? 0.5 : 10.0, suffix);
		connect(s, &QDoubleSpinBox::valueChanged, this, [this, field](double v) {
			if (syncing_)
				return;
			p_.*field = v;
			Apply();
		});
		f->addRow(label, s);
		fields_.push_back({s, field});
		return s;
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
			freq_->setValue(b.freq);
			gain_->setValue(b.gain);
			q_->setValue(b.q);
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
		const QSignalBlocker b1(eqOn_), b2(bypass_), b3(gate_), b4(comp_), b5(lim_);
		eqOn_->setChecked(p_.eqOn);
		bypass_->setChecked(p_.bypass);
		gate_->setChecked(p_.gateOn);
		comp_->setChecked(p_.compOn);
		lim_->setChecked(p_.limOn);
		for (auto &[s, field] : fields_)
			if (!s->hasFocus())
				s->setValue(p_.*field);
		/* a checkable group box disables its fields while off: keep them editable */
		for (auto &[s, field] : fields_)
			s->setEnabled(true);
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
	QCheckBox *eqOn_ = nullptr, *bandOn_ = nullptr;
	QComboBox *preset_ = nullptr, *type_ = nullptr, *slope_ = nullptr;
	QPushButton *bypass_ = nullptr;
	std::array<QPushButton *, fx::kMaxBands> bandBtns_{};
	QDoubleSpinBox *freq_ = nullptr, *gain_ = nullptr, *q_ = nullptr;
	QGroupBox *gate_ = nullptr, *comp_ = nullptr, *lim_ = nullptr;
	QDoubleSpinBox *gThr_, *gAtt_, *gHold_, *gRel_, *gRange_, *cThr_, *cRatio_, *cAtt_, *cRel_, *cKnee_, *cMake_, *lCeil_, *lRel_, *lLook_;
	GrMeter *gGr_ = nullptr, *cGr_ = nullptr, *lGr_ = nullptr;
	std::vector<std::pair<QDoubleSpinBox *, double fx::Params::*>> fields_;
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
		top->addLayout(f, 1);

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
		top->addWidget(sends, 1);
		v->addLayout(top);

		panel_ = new FxPanel(myobs::fx::InputChain(src_), [this]() { Changed(); }, this);
		v->addWidget(panel_, 1);

		auto *box = new QDialogButtonBox(QDialogButtonBox::Close, this);
		connect(box, &QDialogButtonBox::rejected, this, &QDialog::accept);
		v->addWidget(box);
		resize(980, 820);
	}
	FxPanel *Panel() const { return panel_; }

private:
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
		auto *gain = new QDoubleSpinBox(this);
		gain->setRange(-90.0, 24.0);
		gain->setDecimals(1);
		gain->setSingleStep(0.5);
		gain->setSuffix(TR("Sound", " dB"));
		gain->setSpecialValueText(QString::fromUtf8("−∞"));
		gain->setValue(sound::DbFromLin(a.BusFx(bus)->Trim()));
		gain->setToolTip(TR("Sound", "Gain of the bus sum before its processing and its fader"));
		connect(gain, &QDoubleSpinBox::valueChanged, this, [this](double db) {
			a_.BusFx(bus_)->SetTrim(sound::LinFromDb(db));
			sound::SaveBusFx(a_);
		});
		f->addRow(TR("Sound", "Gain"), gain);
		v->addLayout(f);
		auto *note = new QLabel(TR("Sound", "Works on everything the bus feeds: stream and recording, devices, calls (a call's return without the guest is processed the same way)."), this);
		note->setObjectName("settingsNote");
		note->setWordWrap(true);
		v->addWidget(note);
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

/* demo screenshots: the host microphone with a voice EQ, gate, compressor and limiter, its dialog with
 * the live spectrum; then the Master's processing (a limiter for the stream) */
inline void DemoShots(myobs::Switcher *sw, const QString &dir, QWidget *parent)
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
	if (!mic)
		return;
	auto chain = fx::InputChain(mic);
	fx::Params p = chain->Get();
	fx::EqPreset("voice", p);
	p.band[1].gain = -4.0;
	p.band[(size_t)p.bands++] = fx::Band{true, fx::BandType::Notch, 6300.0, 0.0, 6.0, 12};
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
	QTimer::singleShot(3000, d, [d, dir, sw, parent]() {
		d->grab().save(dir + "/36_audio_fx.png");
		blog(LOG_INFO, "demo screenshot 36_audio_fx.png");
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
		QTimer::singleShot(2500, b, [b, dir]() {
			b->grab().save(dir + "/37_bus_fx.png");
			blog(LOG_INFO, "demo screenshot 37_bus_fx.png");
			b->close();
		});
	});
}

} // namespace audiodlg
