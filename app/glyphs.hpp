/* Small button icons drawn by the program (vector, crisp at 100 / 125 / 150 / 200 %): no Unicode symbols
 * or emoji that a Windows font may lack (they showed as empty boxes). The colour follows the button's
 * palette (text colour; the disabled text colour when disabled), so the theme's contrast stays. */
#pragma once

#include <QAbstractButton>
#include <QIcon>
#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointer>
#include <QtMath>

#include <cmath>

namespace glyphs {

constexpr qreal kPi = 3.14159265358979323846;

enum class G { Play, Pause, Reset, ToStart, Gear, Pin, Headphones, Pencil, Record, Speaker, Refresh, Pointer };

/* draws the glyph into the square r with colour c */
inline void Draw(QPainter &p, G g, const QRectF &r, const QColor &c)
{
	p.save();
	p.setRenderHint(QPainter::Antialiasing, true);
	const qreal s = std::min(r.width(), r.height());
	const QPointF o(r.center().x() - s / 2, r.center().y() - s / 2);
	auto P = [&](qreal x, qreal y) { return QPointF(o.x() + x * s, o.y() + y * s); }; /* x, y in 0..1 */
	const qreal lw = std::max<qreal>(1.2, s * 0.11);
	QPen pen(c, lw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
	p.setPen(Qt::NoPen);
	p.setBrush(c);
	switch (g) {
	case G::Play: {
		QPainterPath path;
		path.moveTo(P(0.24, 0.14));
		path.lineTo(P(0.84, 0.5));
		path.lineTo(P(0.24, 0.86));
		path.closeSubpath();
		p.drawPath(path);
		break;
	}
	case G::Pause:
		p.drawRoundedRect(QRectF(P(0.22, 0.16), P(0.42, 0.84)), s * 0.03, s * 0.03);
		p.drawRoundedRect(QRectF(P(0.58, 0.16), P(0.78, 0.84)), s * 0.03, s * 0.03);
		break;
	case G::ToStart: {
		p.drawRect(QRectF(P(0.18, 0.18), P(0.30, 0.82)));
		QPainterPath path;
		path.moveTo(P(0.84, 0.16));
		path.lineTo(P(0.32, 0.5));
		path.lineTo(P(0.84, 0.84));
		path.closeSubpath();
		p.drawPath(path);
		break;
	}
	case G::Reset:
	case G::Refresh: {
		/* an arc with an arrow head: Reset turns anticlockwise, Refresh clockwise */
		const bool ccw = g == G::Reset;
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		const QRectF arc(P(0.18, 0.18), P(0.82, 0.82));
		const int start = ccw ? 110 : 70, span = ccw ? 280 : -280; /* degrees (Qt: counter-clockwise, 0 = 3 o'clock) */
		p.drawArc(arc, start * 16, span * 16);
		const qreal end = qDegreesToRadians((qreal)(start + span));
		const QPointF tip(arc.center().x() + arc.width() / 2 * std::cos(end), arc.center().y() - arc.height() / 2 * std::sin(end));
		/* tangent direction of travel at the end */
		const qreal dir = end + (ccw ? kPi / 2 : -kPi / 2);
		const QPointF d(std::cos(dir), -std::sin(dir));
		const QPointF n(-d.y(), d.x());
		const qreal h = s * 0.24;
		QPainterPath head;
		head.moveTo(tip + d * h * 0.6);
		head.lineTo(tip - d * h * 0.5 + n * h * 0.6);
		head.lineTo(tip - d * h * 0.5 - n * h * 0.6);
		head.closeSubpath();
		p.setPen(Qt::NoPen);
		p.setBrush(c);
		p.drawPath(head);
		break;
	}
	case G::Gear: {
		QPainterPath gear;
		const QPointF ctr = P(0.5, 0.5);
		const int teeth = 8;
		for (int i = 0; i < teeth * 2; i++) {
			const qreal a0 = (i - 0.5) * kPi / teeth, a1 = (i + 0.5) * kPi / teeth;
			const qreal rr = (i % 2 == 0 ? 0.46 : 0.34) * s;
			const QPointF p0 = ctr + QPointF(std::cos(a0), std::sin(a0)) * rr, p1 = ctr + QPointF(std::cos(a1), std::sin(a1)) * rr;
			if (i == 0)
				gear.moveTo(p0);
			else
				gear.lineTo(p0);
			gear.lineTo(p1);
		}
		gear.closeSubpath();
		QPainterPath hole;
		hole.addEllipse(ctr, s * 0.14, s * 0.14);
		p.drawPath(gear.subtracted(hole));
		break;
	}
	case G::Pin: {
		QPainterPath head;
		head.addEllipse(QRectF(P(0.30, 0.08), P(0.70, 0.48)));
		p.drawPath(head);
		p.drawRect(QRectF(P(0.24, 0.44), P(0.76, 0.54)));
		p.setPen(pen);
		p.drawLine(P(0.5, 0.54), P(0.5, 0.92));
		break;
	}
	case G::Headphones: {
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		p.drawArc(QRectF(P(0.16, 0.14), P(0.84, 0.82)), 0, 180 * 16);
		p.setPen(Qt::NoPen);
		p.setBrush(c);
		p.drawRoundedRect(QRectF(P(0.12, 0.50), P(0.32, 0.88)), s * 0.05, s * 0.05);
		p.drawRoundedRect(QRectF(P(0.68, 0.50), P(0.88, 0.88)), s * 0.05, s * 0.05);
		break;
	}
	case G::Pencil: {
		QPainterPath body;
		body.moveTo(P(0.66, 0.12));
		body.lineTo(P(0.88, 0.34));
		body.lineTo(P(0.36, 0.86));
		body.lineTo(P(0.14, 0.86));
		body.lineTo(P(0.14, 0.64));
		body.closeSubpath();
		p.drawPath(body);
		break;
	}
	case G::Record:
		p.drawEllipse(P(0.5, 0.5), s * 0.3, s * 0.3);
		break;
	case G::Speaker: {
		QPainterPath sp;
		sp.moveTo(P(0.10, 0.38));
		sp.lineTo(P(0.28, 0.38));
		sp.lineTo(P(0.52, 0.16));
		sp.lineTo(P(0.52, 0.84));
		sp.lineTo(P(0.28, 0.62));
		sp.lineTo(P(0.10, 0.62));
		sp.closeSubpath();
		p.drawPath(sp);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		p.drawArc(QRectF(P(0.40, 0.30), P(0.80, 0.70)), -50 * 16, 100 * 16);
		p.drawArc(QRectF(P(0.36, 0.14), P(0.96, 0.86)), -50 * 16, 100 * 16);
		break;
	}
	case G::Pointer: {
		QPainterPath arrow;
		arrow.moveTo(P(0.22, 0.08));
		arrow.lineTo(P(0.78, 0.58));
		arrow.lineTo(P(0.52, 0.60));
		arrow.lineTo(P(0.66, 0.90));
		arrow.lineTo(P(0.54, 0.95));
		arrow.lineTo(P(0.40, 0.65));
		arrow.lineTo(P(0.22, 0.82));
		arrow.closeSubpath();
		p.drawPath(arrow);
		break;
	}
	}
	p.restore();
}

/* an icon engine: painted at whatever size and pixel ratio Qt asks for */
class Engine : public QIconEngine {
public:
	Engine(G g, QColor normal, QColor disabled) : g_(g), normal_(normal), disabled_(disabled) {}
	void paint(QPainter *p, const QRect &rect, QIcon::Mode mode, QIcon::State) override
	{
		Draw(*p, g_, QRectF(rect), mode == QIcon::Disabled ? disabled_ : normal_);
	}
	QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override
	{
		return scaledPixmap(size, mode, state, 1.0);
	}
	QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state, qreal scale) override
	{
		const QSize px = (QSizeF(size) * scale).toSize();
		QPixmap pm(px);
		pm.fill(Qt::transparent);
		{
			QPainter p(&pm);
			paint(&p, QRect(QPoint(0, 0), px), mode, state);
		}
		pm.setDevicePixelRatio(scale);
		return pm;
	}
	QIconEngine *clone() const override { return new Engine(g_, normal_, disabled_); }

private:
	G g_;
	QColor normal_, disabled_;
};

inline QIcon Icon(G g, const QColor &c, const QColor &disabled = QColor("#5c6168"))
{
	return QIcon(new Engine(g, c, disabled));
}

/* the button shows the glyph (no text), in its text colour; size = the icon's side in logical px */
inline void Set(QAbstractButton *b, G g, int size = 12, const QColor &color = QColor())
{
	b->ensurePolished();
	const QColor c = color.isValid() ? color : b->palette().color(QPalette::ButtonText);
	b->setText(QString());
	b->setIcon(Icon(g, c));
	b->setIconSize(QSize(size, size));
}

/* a text button whose (translated) text starts with a symbol: the symbol goes, a drawn icon comes */
inline void Lead(QAbstractButton *b, G g, const QColor &color, int size = 13)
{
	QString t = b->text();
	const int sp = t.indexOf(QLatin1Char(' '));
	if (sp > 0 && sp <= 3 && !t.at(0).isLetterOrNumber())
		t = t.mid(sp + 1);
	b->setText(t);
	b->setIcon(Icon(g, color));
	b->setIconSize(QSize(size, size));
}

} // namespace glyphs
