/* The reverb's picture in the sound window: what a click turns into.
 *
 * The dry click at 0 (its height: how much of the original stays), then the reverb's own answer to it computed
 * by the same lines as the processor (fx::ReverbImpulse): the gap of the pre-delay, the early reflections, the
 * tail dying away - its level in dB, scaled by the mix - and where the tail has fallen by 60 dB (its length).
 * Redrawn a moment after a knob moves. */
#pragma once

#include "audiofx.hpp"
#include "i18n.hpp"

#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <vector>

namespace fxui {

namespace fx = myobs::fx;

class ReverbView : public QWidget {
public:
	explicit ReverbView(QWidget *parent) : QWidget(parent)
	{
		setObjectName("fxReverbView");
		setMinimumHeight(118);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setToolTip(TR("Sound", "What a click turns into: the original (white, at 0), the pause of the pre-delay, the first "
				       "reflections and the tail dying away (orange, its level in dB), where the tail has fallen by 60 dB"));
		timer_.setSingleShot(true);
		timer_.setInterval(80);
		connect(&timer_, &QTimer::timeout, this, [this]() { Compute(); });
	}
	/* the knobs now: the picture follows a moment later */
	void Set(const fx::Params &p)
	{
		const bool same = p.revRoom == p_.revRoom && p.revDecay == p_.revDecay && p.revPreDelay == p_.revPreDelay &&
				  p.revDamp == p_.revDamp && p.revWidth == p_.revWidth && p.revMix == p_.revMix && p.revSolo == p_.revSolo &&
				  p.revOn == p_.revOn && have_;
		p_ = p;
		if (!same)
			timer_.start();
	}
	QSize sizeHint() const override { return QSize(260, 118); }

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.setRenderHint(QPainter::Antialiasing);
		const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -16);
		g.fillRect(rect(), QColor(18, 20, 24));
		const double span = Span();
		auto X = [&](double t) { return r.left() + 6 + (r.width() - 8) * t / span; };
		auto Y = [&](double db) { return r.top() + r.height() * std::clamp(-db / 60.0, 0.0, 1.0); };
		/* the grid: -20 / -40 / -60 dB, the seconds */
		g.setPen(QColor(48, 52, 60));
		for (int db = -20; db >= -60; db -= 20)
			g.drawLine(QPointF(r.left(), Y(db)), QPointF(r.right(), Y(db)));
		QFont f = font();
		f.setPointSizeF(std::max(7.0, f.pointSizeF() - 1.5));
		g.setFont(f);
		const double step = span > 6 ? 2.0 : span > 2.5 ? 1.0 : span > 1.2 ? 0.5 : 0.2;
		for (double t = 0; t <= span + 1e-6; t += step) {
			g.setPen(QColor(48, 52, 60));
			g.drawLine(QPointF(X(t), r.top()), QPointF(X(t), r.bottom()));
			g.setPen(QColor(130, 136, 146));
			g.drawText(QRectF(X(t) - 20, r.bottom() + 1, 40, 14), Qt::AlignCenter, QString::number(t, 'g', 2) + TR("Sound", " s"));
		}
		const double mix = p_.revSolo ? 1.0 : std::clamp(p_.revMix, 0.0, 1.0);
		const double wetDb = mix > 0 ? 20.0 * std::log10(mix) : -200.0, dryDb = mix < 1 ? 20.0 * std::log10(1.0 - mix) : -200.0;
		/* the tail */
		if (have_ && !env_.empty() && p_.revOn) {
			QPainterPath path;
			path.moveTo(X(0), r.bottom());
			for (size_t i = 0; i < env_.size(); i++) {
				const double t = (i + 0.5) * binSec_;
				if (t > span)
					break;
				path.lineTo(X(t), Y(env_[i] + wetDb));
			}
			path.lineTo(X(std::min(span, env_.size() * binSec_)), r.bottom());
			path.closeSubpath();
			QLinearGradient grad(r.topLeft(), r.topRight());
			grad.setColorAt(0, QColor(242, 140, 30, 220));
			grad.setColorAt(1, QColor(242, 140, 30, 90));
			g.fillPath(path, grad);
			/* the length of the tail: -60 dB after the pre-delay */
			const double tail = p_.revPreDelay / 1000.0 + p_.revDecay;
			if (tail <= span) {
				g.setPen(QPen(QColor(255, 200, 120), 1, Qt::DashLine));
				g.drawLine(QPointF(X(tail), r.top()), QPointF(X(tail), r.bottom()));
				g.setPen(QColor(255, 200, 120));
				const QString tx = TR("Sound", "tail %1 s").arg(p_.revDecay, 0, 'f', 1);
				const double tw = g.fontMetrics().horizontalAdvance(tx) + 4;
				g.drawText(QRectF(std::min(X(tail) + 3, r.right() - tw), r.top() + 2, tw, 14), Qt::AlignLeft, tx);
			}
			/* the pre-delay */
			if (p_.revPreDelay >= 1) {
				g.setPen(QColor(150, 190, 255));
				const double x0 = X(0), x1 = X(p_.revPreDelay / 1000.0);
				g.drawLine(QPointF(x0, r.bottom() - 4), QPointF(x1, r.bottom() - 4));
				g.drawText(QRectF(x0 + 2, r.bottom() - 18, 120, 14), Qt::AlignLeft, TR("Sound", "pre-delay %1 ms").arg(p_.revPreDelay, 0, 'f', 0));
			}
		} else if (!p_.revOn) {
			g.setPen(QColor(130, 136, 146));
			g.drawText(r, Qt::AlignCenter, TR("Sound", "Reverb off"));
		}
		/* the original: a click at 0 */
		g.setPen(QPen(QColor(235, 238, 242), 3));
		g.drawLine(QPointF(X(0), r.bottom()), QPointF(X(0), Y(dryDb)));
		g.setPen(QColor(235, 238, 242));
		g.drawText(QRectF(X(0) + 4, r.top() + 2, 110, 14), Qt::AlignLeft,
			   p_.revSolo ? TR("Sound", "only the effect") : TR("Sound", "original %1 %").arg((1.0 - mix) * 100.0, 0, 'f', 0));
	}

private:
	fx::Params p_;
	std::vector<float> env_; /* dB of each bin of the reverb's answer, its loudest = 0 dB */
	double binSec_ = 0.01;
	bool have_ = false;
	QTimer timer_;

	double Span() const { return std::max(0.5, (p_.revPreDelay / 1000.0 + p_.revDecay) * 1.2); }

	void Compute()
	{
		const double rate = 22050.0, span = Span();
		std::vector<float> l, rr;
		fx::ReverbImpulse(p_, rate, span, l, rr);
		const int bins = std::max(40, width() - 8);
		binSec_ = span / bins;
		const size_t per = std::max<size_t>(1, (size_t)(binSec_ * rate));
		env_.assign((size_t)bins, -200.0f);
		double peak = 1e-12;
		std::vector<double> e((size_t)bins, 0.0);
		for (int b = 0; b < bins; b++) {
			double s = 0.0;
			const size_t a = (size_t)b * per, z = std::min(l.size(), a + per);
			for (size_t i = a; i < z; i++)
				s += 0.5 * ((double)l[i] * l[i] + (double)rr[i] * rr[i]);
			e[(size_t)b] = z > a ? std::sqrt(s / (double)(z - a)) : 0.0;
			peak = std::max(peak, e[(size_t)b]);
		}
		for (int b = 0; b < bins; b++)
			env_[(size_t)b] = (float)(e[(size_t)b] > 0 ? 20.0 * std::log10(e[(size_t)b] / peak) : -200.0);
		have_ = true;
		update();
	}
};

} // namespace fxui
