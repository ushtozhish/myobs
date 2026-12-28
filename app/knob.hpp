/* Knobs and sliders for the sound settings («Аудио настройки», «Обработка»): a value you turn with the
 * mouse instead of a bare number field.
 *
 * knobui::Knob - one value with a title, the control and its number:
 *   Look::Dial   - a round knob (title above, the number below): drag up / down (right / left too),
 *   Look::Slider - a horizontal slider (the number on its right; the title, if any, on its left): drag along
 *                  it, a click beside the handle moves it there.
 * Both: Shift (or Ctrl) - finer, wheel - small steps (Shift finer), double click or right click - the default value,
 * arrows / Page Up / Page Down with the focus, a click on the number - type a value (Enter). The number is
 * never cut: its field is as wide as the widest value; the title wraps.
 * Scales: linear, logarithmic (frequency, Q, times; `logOffset` for ranges from 0); `minusInf` shows the
 * bottom of a gain as −∞. */
#pragma once

#include "i18n.hpp"

#include <QFocusEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <functional>

namespace knobui {

enum class Look { Dial, Slider };

struct Spec {
	double lo = 0.0, hi = 1.0, def = 0.0;
	int dec = 1;            /* decimals shown and kept */
	QString unit;           /* " dB", " ms", ":1" (with its space) */
	bool log = false;       /* logarithmic travel */
	double logOffset = 0.0; /* log travel of (v + offset): ranges that start at 0 */
	bool minusInf = false;  /* the bottom shows −∞ (silence) */
	bool kilo = false;      /* frequency: 1000 and up as kHz */
	bool sign = false;      /* "+" before positive values */
};

class Knob;

namespace detail {

/* the control itself: the round knob or the slider track */
class Face : public QWidget {
public:
	Face(Knob *k, Look look, QWidget *parent) : QWidget(parent), k_(k), look_(look)
	{
		setFocusPolicy(Qt::StrongFocus);
		/* the knob moves with the arrows and Page up / down: the hot keys of those keys stand back while it
		 * has the focus (settings.hpp HotkeyManager::NavigationFocus) */
		setProperty("myobsNavKeys", true);
		setCursor(look == Look::Dial ? Qt::SizeVerCursor : Qt::SizeHorCursor);
		if (look == Look::Dial) {
			setFixedSize(kDial, kDial);
		} else {
			setMinimumWidth(140);
			setFixedHeight(std::max(22, fontMetrics().height() + 6));
			setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		}
	}
	static constexpr int kDial = 46;

protected:
	void paintEvent(QPaintEvent *) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *) override { dragging_ = false; }
	void mouseDoubleClickEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void focusInEvent(QFocusEvent *e) override
	{
		QWidget::focusInEvent(e);
		update();
	}
	void focusOutEvent(QFocusEvent *e) override
	{
		QWidget::focusOutEvent(e);
		update();
	}

private:
	QRectF Track() const
	{
		const double h = 4.0;
		return QRectF(kHandle / 2.0 + 1, height() / 2.0 - h / 2.0, width() - kHandle - 2, h);
	}
	static constexpr int kHandle = 12;
	Knob *k_;
	Look look_;
	bool dragging_ = false;
	QPointF last_;
	double t_ = 0.0; /* the travel while dragging (not rounded: slow drags still move) */
};

/* the number: shows the value, a click selects it for typing */
class Number : public QLineEdit {
public:
	using QLineEdit::QLineEdit;
	std::function<void()> onDone;

protected:
	void focusInEvent(QFocusEvent *e) override
	{
		QLineEdit::focusInEvent(e);
		QMetaObject::invokeMethod(this, [this]() { selectAll(); }, Qt::QueuedConnection);
	}
	void keyPressEvent(QKeyEvent *e) override
	{
		if (e->key() == Qt::Key_Escape) { /* back to the value, no change */
			if (onDone)
				onDone();
			clearFocus();
			return;
		}
		QLineEdit::keyPressEvent(e);
	}
};

} // namespace detail

class Knob : public QWidget {
public:
	Knob(const QString &title, const Spec &spec, QWidget *parent, Look look = Look::Dial) : QWidget(parent), s_(spec), look_(look)
	{
		v_ = std::clamp(s_.def, s_.lo, s_.hi);
		face_ = new detail::Face(this, look, this);
		num_ = new detail::Number(this);
		num_->setObjectName("knobValue");
		num_->setAlignment(Qt::AlignCenter);
		int w = 0;
		const double eps = std::pow(10.0, -s_.dec);
		for (double v : {s_.lo, s_.lo + eps, s_.hi, s_.hi - eps, s_.def, (s_.lo + s_.hi) / 2.0, VOf(0.5), 9999.0})
			w = std::max(w, num_->fontMetrics().horizontalAdvance(Text(std::clamp(v, s_.lo, s_.hi)) + "8"));
		num_->setMinimumWidth(w + 14);
		num_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
		num_->setFixedWidth(w + 14);
		num_->setToolTip(TR("Knob", "Click and type a value, Enter — apply"));
		num_->onDone = [this]() { ShowNumber(); };
		connect(num_, &QLineEdit::editingFinished, this, [this]() {
			double v = 0.0;
			if (Parse(num_->text(), v))
				Change(v);
			ShowNumber();
		});
		if (look == Look::Dial) {
			auto *v = new QVBoxLayout(this);
			v->setContentsMargins(2, 0, 2, 0);
			v->setSpacing(2);
			if (!title.isEmpty()) {
				title_ = new QLabel(title, this);
				title_->setAlignment(Qt::AlignHCenter | Qt::AlignBottom);
				title_->setWordWrap(true);
				v->addWidget(title_, 1);
			}
			v->addWidget(face_, 0, Qt::AlignHCenter);
			v->addWidget(num_, 0, Qt::AlignHCenter);
		} else {
			auto *h = new QHBoxLayout(this);
			h->setContentsMargins(0, 0, 0, 0);
			if (!title.isEmpty()) {
				title_ = new QLabel(title, this);
				title_->setWordWrap(true);
				h->addWidget(title_);
			}
			h->addWidget(face_, 1);
			h->addWidget(num_);
		}
		const QString hint = look == Look::Dial ? TR("Knob", "Drag up / down (Shift — finer), wheel, double click — %1")
							: TR("Knob", "Drag along (Shift — finer), wheel, double click — %1");
		face_->setToolTip((title.isEmpty() ? QString() : title + "\n") + hint.arg(Text(s_.def)));
		ShowNumber();
	}

	std::function<void(double)> onChanged; /* the operator changed the value */

	double Value() const { return v_; }
	/* sets the value without onChanged (the program's own updates) */
	void SetValue(double v)
	{
		v_ = Snap(v);
		ShowNumber();
		face_->update();
	}
	void SetToolTip(const QString &t)
	{
		if (title_)
			title_->setToolTip(t);
		face_->setToolTip(t + "\n" + face_->toolTip().section('\n', -1));
	}
	const Spec &GetSpec() const { return s_; }
	QWidget *FaceWidget() const { return face_; }
	QLineEdit *NumberField() const { return num_; }

	/* travel 0..1 <-> value */
	double TOf(double v) const
	{
		v = std::clamp(v, s_.lo, s_.hi);
		if (s_.hi <= s_.lo)
			return 0.0;
		if (s_.log) {
			const double a = s_.lo + s_.logOffset, b = s_.hi + s_.logOffset;
			return std::log((v + s_.logOffset) / a) / std::log(b / a);
		}
		return (v - s_.lo) / (s_.hi - s_.lo);
	}
	double VOf(double t) const
	{
		t = std::clamp(t, 0.0, 1.0);
		if (s_.log) {
			const double a = s_.lo + s_.logOffset, b = s_.hi + s_.logOffset;
			return a * std::pow(b / a, t) - s_.logOffset;
		}
		return s_.lo + (s_.hi - s_.lo) * t;
	}
	QString Text(double v) const
	{
		if (s_.minusInf && v <= s_.lo + 1e-9)
			return QString::fromUtf8("−∞");
		if (s_.kilo && v >= 1000.0)
			return TR("Knob", "%1 kHz").arg(QString::number(v / 1000.0, 'f', v >= 10000.0 ? 1 : 2));
		const double r = std::pow(10.0, s_.dec);
		double x = std::round(v * r) / r;
		if (x == 0.0)
			x = 0.0; /* no "-0" */
		QString t = QString::number(x, 'f', s_.dec);
		if (t.startsWith('-'))
			t = QString::fromUtf8("−") + t.mid(1);
		else if (s_.sign && x > 0.0)
			t = "+" + t;
		return t + s_.unit;
	}
	/* the operator's text: "6", "-6 dB", "−6", "3.2k", "3,2 kHz", "-inf" */
	bool Parse(QString t, double &out) const
	{
		t = t.trimmed().toLower();
		t.replace(QString::fromUtf8("−"), "-").replace(',', '.');
		if (t.contains(QString::fromUtf8("∞")) || t.contains("inf")) {
			out = s_.lo;
			return true;
		}
		double mul = 1.0;
		QString num;
		for (QChar c : t) {
			if (c.isDigit() || c == '.' || c == '-' || c == '+')
				num += c;
			else if (!num.isEmpty())
				break;
		}
		const QString rest = t.mid(t.indexOf(num) + num.size()).trimmed();
		if (s_.kilo && (rest.startsWith('k') || rest.startsWith(QString::fromUtf8("к"))))
			mul = 1000.0;
		bool ok = false;
		const double v = num.toDouble(&ok);
		if (!ok)
			return false;
		out = v * mul;
		return true;
	}

	/* the operator's change: kept, shown, reported */
	void Change(double v)
	{
		const double s = Snap(v);
		if (s == v_)
			return;
		v_ = s;
		ShowNumber();
		face_->update();
		if (onChanged)
			onChanged(v_);
	}

private:
	double Snap(double v) const
	{
		v = std::clamp(v, s_.lo, s_.hi);
		const double r = std::pow(10.0, s_.dec);
		return std::clamp(std::round(v * r) / r, s_.lo, s_.hi);
	}
	void ShowNumber()
	{
		if (!num_->hasFocus())
			num_->setText(Text(v_));
	}

	Spec s_;
	Look look_;
	double v_ = 0.0;
	detail::Face *face_ = nullptr;
	detail::Number *num_ = nullptr;
	QLabel *title_ = nullptr;
};

namespace detail {

inline void Face::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);
	const double t = k_->TOf(k_->Value());
	const Spec &s = k_->GetSpec();
	/* the arc starts at the bottom of the range, or at 0 / the default for ranges around it */
	const double origin = s.lo < 0.0 && s.hi > 0.0 ? k_->TOf(0.0) : 0.0;
	const QColor track("#3a3f47"), fill(isEnabled() ? QColor("#e08a2e") : QColor("#5a5f67")), face("#1c1f24");
	const QColor mark = isEnabled() ? QColor("#e4e6ea") : QColor("#5a5f67");
	if (look_ == Look::Dial) {
		const double m = 4.0, side = std::min(width(), height()) - 2 * m;
		const QRectF arc((width() - side) / 2.0, (height() - side) / 2.0, side, side);
		/* 270° of travel: from 225° (bottom left) clockwise to -45° (bottom right) */
		const double a0 = 225.0, span = -270.0;
		p.setPen(QPen(track, 3.0, Qt::SolidLine, Qt::FlatCap));
		p.drawArc(arc, (int)(a0 * 16), (int)(span * 16));
		p.setPen(QPen(fill, 3.0, Qt::SolidLine, Qt::FlatCap));
		const double from = a0 + span * origin, to = a0 + span * t;
		p.drawArc(arc, (int)(from * 16), (int)((to - from) * 16));
		const QRectF body = arc.adjusted(6, 6, -6, -6);
		p.setPen(QPen(hasFocus() ? QColor("#e08a2e") : track, 1.0));
		p.setBrush(face);
		p.drawEllipse(body);
		const double ang = (a0 + span * t) * 3.14159265358979323846 / 180.0;
		const QPointF c = body.center();
		const double r = body.width() / 2.0;
		p.setPen(QPen(mark, 2.0, Qt::SolidLine, Qt::RoundCap));
		p.drawLine(c + QPointF(std::cos(ang), -std::sin(ang)) * r * 0.25, c + QPointF(std::cos(ang), -std::sin(ang)) * (r - 2.0));
		return;
	}
	const QRectF tr = Track();
	p.setPen(Qt::NoPen);
	p.setBrush(track);
	p.drawRect(tr);
	const double x0 = tr.left() + tr.width() * origin, x1 = tr.left() + tr.width() * t;
	p.setBrush(fill);
	p.drawRect(QRectF(QPointF(std::min(x0, x1), tr.top()), QPointF(std::max(x0, x1), tr.bottom())));
	if (origin > 0.0) { /* the 0 mark */
		p.setBrush(QColor("#7a808a"));
		p.drawRect(QRectF(x0 - 0.5, tr.top() - 4, 1.0, tr.height() + 8));
	}
	const QRectF h(x1 - kHandle / 2.0, 2, kHandle, height() - 4);
	p.setBrush(face);
	p.setPen(QPen(hasFocus() ? QColor("#e08a2e") : QColor("#7a808a"), 1.0));
	p.drawRect(h);
	p.setPen(QPen(mark, 2.0));
	p.drawLine(QPointF(x1, h.top() + 3), QPointF(x1, h.bottom() - 3));
}

inline void Face::mousePressEvent(QMouseEvent *e)
{
	if (e->button() == Qt::RightButton) { /* the program's rule: right click = back to the default */
		k_->Change(k_->GetSpec().def);
		e->accept();
		return;
	}
	if (e->button() != Qt::LeftButton)
		return;
	setFocus(Qt::MouseFocusReason);
	dragging_ = true;
	last_ = e->position();
	t_ = k_->TOf(k_->Value());
	if (look_ == Look::Slider) { /* beside the handle: jump there, then drag */
		const QRectF tr = Track();
		const double hx = tr.left() + tr.width() * t_;
		if (std::fabs(e->position().x() - hx) > kHandle / 2.0 + 2) {
			t_ = std::clamp((e->position().x() - tr.left()) / tr.width(), 0.0, 1.0);
			k_->Change(k_->VOf(t_));
		}
	}
}

inline void Face::mouseMoveEvent(QMouseEvent *e)
{
	if (!dragging_ || !(e->buttons() & Qt::LeftButton))
		return;
	const QPointF d = e->position() - last_;
	last_ = e->position();
	const bool fine = e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier);
	double dt;
	if (look_ == Look::Dial)
		dt = (-d.y() + d.x()) / 220.0; /* the whole range over ~220 px */
	else
		dt = d.x() / std::max(20.0, Track().width());
	t_ = std::clamp(t_ + dt * (fine ? 0.1 : 1.0), 0.0, 1.0);
	k_->Change(k_->VOf(t_));
}

inline void Face::mouseDoubleClickEvent(QMouseEvent *e)
{
	if (e->button() == Qt::LeftButton)
		k_->Change(k_->GetSpec().def);
}

inline void Face::wheelEvent(QWheelEvent *e)
{
	const int dy = e->angleDelta().y() != 0 ? e->angleDelta().y() : e->angleDelta().x();
	if (dy == 0) {
		e->ignore();
		return;
	}
	const bool fine = e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier);
	const double step = (fine ? 0.002 : 0.01) * dy / 120.0;
	double t = std::clamp(k_->TOf(k_->Value()) + step, 0.0, 1.0);
	/* a step must change the shown value (rounding) */
	const double before = k_->Value();
	k_->Change(k_->VOf(t));
	for (int i = 0; i < 50 && k_->Value() == before && t > 0.0 && t < 1.0; i++) {
		t = std::clamp(t + step, 0.0, 1.0);
		k_->Change(k_->VOf(t));
	}
	e->accept();
}

inline void Face::keyPressEvent(QKeyEvent *e)
{
	double step = 0.0;
	switch (e->key()) {
	case Qt::Key_Up:
	case Qt::Key_Right:
		step = 0.01;
		break;
	case Qt::Key_Down:
	case Qt::Key_Left:
		step = -0.01;
		break;
	case Qt::Key_PageUp:
		step = 0.1;
		break;
	case Qt::Key_PageDown:
		step = -0.1;
		break;
	default:
		QWidget::keyPressEvent(e);
		return;
	}
	if (e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier))
		step *= 0.2;
	k_->Change(k_->VOf(k_->TOf(k_->Value()) + step));
}

} // namespace detail

} // namespace knobui
