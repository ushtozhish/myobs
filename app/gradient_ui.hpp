/* The colour field and the gradient editor shared by the title editor (titles_ui.hpp) and the «Цвет»
 * input (colorinput_ui.hpp); the gradient engine is core/gradient.hpp.
 *
 * ColorField - a swatch (the colour dialog, with transparency), the opacity slider (knob.hpp, a number can
 * be typed) and, if asked, a screen eyedropper. GradientEditor - type, angle knob, length / radius, the box
 * with handles, the colour stops (2..8, each with its opacity). */
#pragma once

#include "i18n.hpp"
#include "knob.hpp"

#include "gradient.hpp"

#include <QApplication>
#include <QColorDialog>
#include <QComboBox>
#include <QCursor>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QWidget>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

namespace gradui {

inline QColor FromAbgr(long long v)
{
	const uint32_t c = (uint32_t)v;
	return QColor((int)(c & 0xFF), (int)((c >> 8) & 0xFF), (int)((c >> 16) & 0xFF), (int)((c >> 24) & 0xFF));
}

inline long long ToAbgr(const QColor &c)
{
	return (long long)(((uint32_t)c.alpha() << 24) | ((uint32_t)c.blue() << 16) | ((uint32_t)c.green() << 8) | (uint32_t)c.red());
}

/* the screen eyedropper: every monitor's picture as it is now, frozen in a window over it; a magnifier
 * follows the mouse, a click takes that pixel's colour, Esc or a right click cancels */
class ScreenPicker : public QWidget {
public:
	static void Pick(std::function<void(const QColor &)> done)
	{
		auto shared = std::make_shared<std::vector<QPointer<ScreenPicker>>>();
		auto finish = std::make_shared<std::function<void(const QColor &)>>(std::move(done));
		for (QScreen *s : QGuiApplication::screens()) {
			auto *w = new ScreenPicker(s, shared, finish);
			shared->push_back(w);
		}
		for (auto &w : *shared)
			if (w) {
				w->show();
				w->raise();
				w->activateWindow();
			}
	}

protected:
	ScreenPicker(QScreen *screen, std::shared_ptr<std::vector<QPointer<ScreenPicker>>> all,
		     std::shared_ptr<std::function<void(const QColor &)>> done)
		: QWidget(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool), all_(std::move(all)), done_(std::move(done))
	{
		setAttribute(Qt::WA_DeleteOnClose);
		setMouseTracking(true);
		setCursor(Qt::CrossCursor);
		setFocusPolicy(Qt::StrongFocus);
		shot_ = screen->grabWindow(0).toImage();
		setGeometry(screen->geometry());
	}
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.drawImage(rect(), shot_);
		if (!rect().contains(mouse_))
			return;
		/* the magnifier: 11 x 11 pixels around the mouse, the hex value under it */
		const QColor c = At(mouse_);
		constexpr int cells = 11, cell = 10;
		const int box = cells * cell;
		QPoint at = mouse_ + QPoint(24, 24);
		if (at.x() + box > width())
			at.setX(mouse_.x() - 24 - box);
		if (at.y() + box + 26 > height())
			at.setY(mouse_.y() - 24 - box - 26);
		const QPoint src = ImagePoint(mouse_);
		p.setRenderHint(QPainter::Antialiasing, false);
		for (int y = 0; y < cells; y++)
			for (int x = 0; x < cells; x++) {
				const QPoint q = src + QPoint(x - cells / 2, y - cells / 2);
				const QColor k = shot_.rect().contains(q) ? shot_.pixelColor(q) : QColor(Qt::black);
				p.fillRect(at.x() + x * cell, at.y() + y * cell, cell, cell, k);
			}
		p.setPen(QPen(QColor("#ffffff"), 1));
		p.drawRect(at.x() + (cells / 2) * cell, at.y() + (cells / 2) * cell, cell - 1, cell - 1);
		p.setPen(QPen(QColor("#0e0f11"), 2));
		p.drawRect(QRect(at, QSize(box, box)));
		const QRect label(at.x(), at.y() + box, box, 26);
		p.fillRect(label, QColor("#1c1f23"));
		p.fillRect(QRect(label.x() + 4, label.y() + 5, 16, 16), c);
		p.setPen(QColor("#e8eaed"));
		p.drawText(label.adjusted(24, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, c.name().toUpper());
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		mouse_ = e->position().toPoint();
		update();
	}
	void mousePressEvent(QMouseEvent *e) override
	{
		if (e->button() == Qt::LeftButton)
			Finish(At(e->position().toPoint()));
		else
			Finish(QColor());
	}
	void keyPressEvent(QKeyEvent *e) override
	{
		if (e->key() == Qt::Key_Escape)
			Finish(QColor());
	}

private:
	QPoint ImagePoint(QPoint p) const
	{
		const double sx = width() > 0 ? (double)shot_.width() / width() : 1.0, sy = height() > 0 ? (double)shot_.height() / height() : 1.0;
		return QPoint((int)std::floor(p.x() * sx), (int)std::floor(p.y() * sy));
	}
	QColor At(QPoint p) const
	{
		const QPoint q = ImagePoint(p);
		QColor c = shot_.rect().contains(q) ? shot_.pixelColor(q) : QColor();
		if (c.isValid())
			c.setAlpha(255);
		return c;
	}
	void Finish(const QColor &c)
	{
		auto done = done_;
		for (auto &w : *all_)
			if (w)
				w->close();
		if (done && *done && c.isValid())
			(*done)(c);
	}
	QImage shot_;
	QPoint mouse_{-1, -1};
	std::shared_ptr<std::vector<QPointer<ScreenPicker>>> all_;
	std::shared_ptr<std::function<void(const QColor &)>> done_;
};

/* a colour with its opacity: the swatch opens the colour dialog (with transparency); the opacity slider
 * (drag, wheel, or type the number) right here; with `eyedropper` a button takes a colour from the screen
 * (the opacity stays) */
class ColorField : public QWidget {
public:
	ColorField(const QColor &c, QWidget *parent, bool eyedropper = false) : QWidget(parent), color_(c)
	{
		auto *h = new QHBoxLayout(this);
		h->setContentsMargins(0, 0, 0, 0);
		h->setSpacing(6);
		swatch_ = new QPushButton(this);
		swatch_->setObjectName("colorSwatch");
		swatch_->setToolTip(TR("Titles", "Choose the colour (the dialog also has the transparency)"));
		swatch_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
		swatch_->setIconSize(QSize(30, 16));
		h->addWidget(swatch_);
		if (eyedropper) {
			pick_ = new QPushButton(TR("ColorInput", "Eyedropper"), this);
			pick_->setObjectName("colorEyedropper");
			pick_->setToolTip(TR("ColorInput", "Take a colour from anywhere on the screen: click the pixel (Esc — cancel)"));
			pick_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
			h->addWidget(pick_);
			connect(pick_, &QPushButton::clicked, this, [this]() {
				QPointer<ColorField> self(this);
				ScreenPicker::Pick([self](const QColor &picked) {
					if (!self)
						return;
					QColor c = picked;
					c.setAlpha(self->color_.alpha()); /* the opacity stays */
					self->SetColor(c);
					self->Changed();
				});
			});
		}
		const QString tip = TR("Titles", "Opacity: 100 % — solid, 50 % — half transparent, 0 % — invisible");
		knobui::Spec spec;
		spec.lo = 0.0;
		spec.hi = 100.0;
		spec.def = 100.0;
		spec.dec = 0;
		spec.unit = TR("Titles", " %");
		opacity_ = new knobui::Knob(TR("Titles", "Opacity"), spec, this, knobui::Look::Slider);
		opacity_->setObjectName("colorOpacity");
		opacity_->FaceWidget()->setMinimumWidth(90);
		opacity_->SetToolTip(tip);
		h->addWidget(opacity_, 1);
		connect(swatch_, &QPushButton::clicked, this, [this]() {
			const QColor c = QColorDialog::getColor(color_, this, TR("Titles", "Colour"),
								QColorDialog::ShowAlphaChannel | QColorDialog::DontUseNativeDialog);
			if (c.isValid() && c != color_) {
				color_ = c;
				Sync();
				Changed();
			}
		});
		opacity_->onChanged = [this](double v) { SetPct((int)std::lround(v)); };
		Sync();
	}
	std::function<void(const QColor &)> onChanged;
	void SetColor(const QColor &c)
	{
		color_ = c;
		Sync();
	}
	QColor Color() const { return color_; }
	knobui::Knob *OpacityKnob() const { return opacity_; }

private:
	int Pct() const { return (int)std::lround(color_.alpha() * 100.0 / 255.0); }
	void SetPct(int v)
	{
		if (v == Pct())
			return;
		color_.setAlpha((int)std::lround(v * 255.0 / 100.0));
		Sync();
		Changed();
	}
	void Changed()
	{
		if (onChanged)
			onChanged(color_);
	}
	void Sync()
	{
		opacity_->SetValue(Pct());
		const qreal dpr = devicePixelRatioF();
		QPixmap px(QSize(30, 16) * dpr);
		px.setDevicePixelRatio(dpr);
		{
			QPainter g(&px);
			for (int y = 0; y < 16; y += 4)
				for (int x = 0; x < 30; x += 4)
					g.fillRect(x, y, 4, 4, ((x / 4 + y / 4) & 1) ? QColor("#9aa0a6") : QColor("#dfe2e5"));
			g.fillRect(0, 0, 30, 16, color_);
			g.setPen(QColor("#0e0f11"));
			g.drawRect(QRectF(0.5, 0.5, 29, 15));
		}
		swatch_->setIcon(QIcon(px));
		swatch_->setText(color_.name().toUpper());
	}
	QColor color_;
	QPushButton *swatch_ = nullptr, *pick_ = nullptr;
	knobui::Knob *opacity_ = nullptr;
};

/* the checkerboard of transparent parts */
inline void Checker(QPainter &g, const QRectF &r, int cell = 8)
{
	g.save();
	g.setClipRect(r);
	g.fillRect(r, QColor("#2b3033"));
	for (int y = 0; y < r.height(); y += cell)
		for (int x = ((y / cell) & 1) * cell; x < r.width(); x += 2 * cell)
			g.fillRect(QRectF(r.x() + x, r.y() + y, cell, cell), QColor("#3a3f45"));
	g.restore();
}

/* the gradient drawn on the CPU (the same maths as the GPU) into an image w x h, premultiplied */
inline QImage GradientImage(const myobs::Gradient &g, int w, int h, float boxW, float boxH)
{
	QImage img(std::max(1, w), std::max(1, h), QImage::Format_RGBA8888_Premultiplied);
	constexpr int n = 256;
	float ramp[n * 4];
	myobs::GradientRamp(g, n, ramp);
	for (int y = 0; y < img.height(); y++) {
		uchar *line = img.scanLine(y);
		for (int x = 0; x < img.width(); x++) {
			const float t = myobs::GradientT(g, (x + 0.5f) * boxW / img.width(), (y + 0.5f) * boxH / img.height(), boxW, boxH);
			const int k = std::clamp((int)std::lround(t * (n - 1)), 0, n - 1);
			for (int c = 0; c < 4; c++)
				line[x * 4 + c] = (uchar)std::clamp((int)std::lround(ramp[k * 4 + c] * 255.0f), 0, 255);
		}
	}
	return img;
}

/* the box with its gradient and handles: the centre (drag), the direction / size (drag the end point);
 * Shift — the angle in 15° steps */
class GradientArea : public QWidget {
public:
	GradientArea(myobs::Gradient *g, QWidget *parent) : QWidget(parent), g_(g)
	{
		setMinimumHeight(130);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setMouseTracking(true);
		setToolTip(TR("Titles", "Drag the round handle — the centre; the square handle — the direction and length (radius). "
					"Shift — angle in 15° steps. Double click — back to the middle."));
	}
	std::function<void()> onChanged;
	void SetBoxAspect(float a)
	{
		aspect_ = std::clamp(a, 0.3f, 5.0f);
		update();
	}

protected:
	QRectF Box() const
	{
		const qreal w = width() - 24, h = height() - 24;
		qreal bw = w, bh = w / aspect_;
		if (bh > h) {
			bh = h;
			bw = h * aspect_;
		}
		return QRectF((width() - bw) / 2, (height() - bh) / 2, bw, bh);
	}
	QPointF Centre() const
	{
		const QRectF b = Box();
		return QPointF(b.x() + g_->cx * b.width(), b.y() + g_->cy * b.height());
	}
	QPointF End() const
	{
		const QRectF b = Box();
		const QPointF c = Centre();
		const qreal rad = qDegreesToRadians((qreal)g_->angle);
		const QPointF d(std::cos(rad), -std::sin(rad));
		switch (g_->type) {
		case myobs::GradientType::Linear: {
			const qreal len = g_->scale * (std::fabs(b.width() * d.x()) + std::fabs(b.height() * d.y()));
			return c + d * len / 2;
		}
		case myobs::GradientType::Conic:
			return c + d * std::min(b.width(), b.height()) * 0.4;
		default:
			return c + QPointF(g_->scale * b.width() / 2, 0);
		}
	}
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing, true);
		const QRectF b = Box();
		Checker(p, b);
		const qreal dpr = devicePixelRatioF();
		QImage img = GradientImage(*g_, (int)std::lround(b.width() * dpr), (int)std::lround(b.height() * dpr), (float)b.width(), (float)b.height());
		img.setDevicePixelRatio(dpr);
		p.drawImage(b.topLeft(), img);
		p.setPen(QPen(QColor("#5c6168"), 1));
		p.setBrush(Qt::NoBrush);
		p.drawRect(b.adjusted(-0.5, -0.5, 0.5, 0.5));
		const QPointF c = Centre(), e = End();
		if (g_->type == myobs::GradientType::Linear) {
			const QPointF s = c - (e - c);
			p.setPen(QPen(QColor(0, 0, 0, 160), 3));
			p.drawLine(s, e);
			p.setPen(QPen(QColor("#ffffff"), 1.5));
			p.drawLine(s, e);
			p.setBrush(QColor("#ffffff"));
			p.setPen(QPen(QColor("#111"), 1));
			p.drawEllipse(s, 3.5, 3.5);
		} else {
			p.setPen(QPen(QColor(255, 255, 255, 200), 1.5, Qt::DashLine));
			p.drawLine(c, e);
		}
		p.setPen(QPen(QColor("#111"), 1.5));
		p.setBrush(QColor("#ffffff"));
		p.drawEllipse(c, 7, 7);
		p.setBrush(QColor("#3a8ee6"));
		p.drawRect(QRectF(e.x() - 6, e.y() - 6, 12, 12));
	}
	void mousePressEvent(QMouseEvent *ev) override
	{
		const QPointF pos = ev->position();
		const auto dist = [](QPointF a, QPointF b) { return std::hypot(a.x() - b.x(), a.y() - b.y()); };
		drag_ = dist(pos, End()) <= 10 ? 2 : dist(pos, Centre()) <= 11 ? 1 : 0;
		if (!drag_ && Box().contains(pos))
			drag_ = 1, Move(ev);
	}
	void mouseMoveEvent(QMouseEvent *ev) override
	{
		if (drag_) {
			Move(ev);
			return;
		}
		const QPointF pos = ev->position();
		const bool over = std::hypot(pos.x() - End().x(), pos.y() - End().y()) <= 10 ||
				  std::hypot(pos.x() - Centre().x(), pos.y() - Centre().y()) <= 11;
		setCursor(over ? Qt::SizeAllCursor : Qt::ArrowCursor);
	}
	void mouseReleaseEvent(QMouseEvent *) override { drag_ = 0; }
	void mouseDoubleClickEvent(QMouseEvent *) override
	{
		g_->cx = g_->cy = 0.5f;
		Changed();
	}

private:
	void Move(QMouseEvent *ev)
	{
		const QRectF b = Box();
		const QPointF pos = ev->position();
		if (drag_ == 1) {
			g_->cx = (float)std::clamp((pos.x() - b.x()) / b.width(), 0.0, 1.0);
			g_->cy = (float)std::clamp((pos.y() - b.y()) / b.height(), 0.0, 1.0);
		} else {
			const QPointF v = pos - Centre();
			if (g_->type == myobs::GradientType::Linear || g_->type == myobs::GradientType::Conic) {
				if (std::hypot(v.x(), v.y()) < 3)
					return;
				qreal a = qRadiansToDegrees(std::atan2(-v.y(), v.x()));
				if (ev->modifiers() & Qt::ShiftModifier)
					a = std::round(a / 15.0) * 15.0;
				g_->angle = (float)std::fmod(a + 360.0, 360.0);
				if (g_->type == myobs::GradientType::Linear) {
					const qreal rad = qDegreesToRadians((qreal)g_->angle);
					const qreal full = std::fabs(b.width() * std::cos(rad)) + std::fabs(b.height() * std::sin(rad));
					g_->scale = (float)std::clamp(2.0 * std::hypot(v.x(), v.y()) / std::max<qreal>(1, full), 0.05, 10.0);
				}
			} else {
				g_->scale = (float)std::clamp(2.0 * std::fabs(v.x()) / b.width(), 0.05, 10.0);
			}
		}
		Changed();
	}
	void Changed()
	{
		update();
		if (onChanged)
			onChanged();
	}
	myobs::Gradient *g_;
	float aspect_ = 3.0f;
	int drag_ = 0;
};

/* the stops: the gradient bar with a marker per stop. Click — choose, drag — move, double click on the
 * bar — a new stop there */
class GradientBar : public QWidget {
public:
	GradientBar(myobs::Gradient *g, QWidget *parent) : QWidget(parent), g_(g)
	{
		setMinimumHeight(54);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setToolTip(TR("Titles", "Colour stops: click a marker to choose it, drag it to move. Double click on the bar — a new stop."));
	}
	std::function<void()> onChanged;   /* the stops changed */
	std::function<void()> onSelected;  /* another stop chosen */
	int selected = 0;

protected:
	QRectF Bar() const { return QRectF(10, 4, width() - 20, 26); }
	qreal X(float pos) const { return Bar().x() + pos * Bar().width(); }
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing, true);
		const QRectF bar = Bar();
		Checker(p, bar, 6);
		myobs::Gradient lin = *g_;
		lin.type = myobs::GradientType::Linear;
		lin.angle = 0.0f;
		lin.cx = lin.cy = 0.5f;
		lin.scale = 1.0f;
		const qreal dpr = devicePixelRatioF();
		QImage img = GradientImage(lin, (int)std::lround(bar.width() * dpr), 1, (float)bar.width(), 1.0f);
		p.drawImage(bar, img);
		p.setPen(QPen(QColor("#5c6168"), 1));
		p.setBrush(Qt::NoBrush);
		p.drawRect(bar.adjusted(-0.5, -0.5, 0.5, 0.5));
		for (int i = 0; i < (int)g_->stops.size(); i++) {
			const qreal x = X(g_->stops[i].pos);
			const bool sel = i == selected;
			QPainterPath tri;
			tri.moveTo(x, bar.bottom() + 1);
			tri.lineTo(x - 7, bar.bottom() + 9);
			tri.lineTo(x + 7, bar.bottom() + 9);
			tri.closeSubpath();
			p.setPen(QPen(sel ? QColor("#f28c1e") : QColor("#c9ccd1"), sel ? 2 : 1));
			p.setBrush(sel ? QColor("#f28c1e") : QColor("#c9ccd1"));
			p.drawPath(tri);
			const QRectF sq(x - 7, bar.bottom() + 9, 14, 13);
			Checker(p, sq, 4);
			p.fillRect(sq, titlesui_Color(g_->stops[i].color));
			p.setBrush(Qt::NoBrush);
			p.drawRect(sq);
		}
	}
	int Hit(QPointF pos) const
	{
		int best = -1;
		qreal bestD = 9;
		for (int i = 0; i < (int)g_->stops.size(); i++) {
			const qreal d = std::fabs(pos.x() - X(g_->stops[i].pos));
			if (d <= bestD && pos.y() >= Bar().bottom() - 4) {
				bestD = d;
				best = i;
			}
		}
		return best;
	}
	void mousePressEvent(QMouseEvent *ev) override
	{
		const int i = Hit(ev->position());
		if (i >= 0) {
			selected = i;
			dragging_ = true;
			update();
			if (onSelected)
				onSelected();
		}
	}
	void mouseMoveEvent(QMouseEvent *ev) override
	{
		if (!dragging_ || selected < 0 || selected >= (int)g_->stops.size())
			return;
		g_->stops[selected].pos = (float)std::clamp((ev->position().x() - Bar().x()) / Bar().width(), 0.0, 1.0);
		Resort();
		update();
		if (onChanged)
			onChanged();
		if (onSelected)
			onSelected();
	}
	void mouseReleaseEvent(QMouseEvent *) override { dragging_ = false; }
	void mouseDoubleClickEvent(QMouseEvent *ev) override
	{
		if ((int)g_->stops.size() >= myobs::kMaxGradientStops || !Bar().adjusted(0, 0, 0, 4).contains(ev->position()))
			return;
		const float pos = (float)std::clamp((ev->position().x() - Bar().x()) / Bar().width(), 0.0, 1.0);
		AddAt(pos);
	}

public:
	/* a new stop at pos with the colour the gradient has there */
	void AddAt(float pos)
	{
		if ((int)g_->stops.size() >= myobs::kMaxGradientStops)
			return;
		constexpr int n = 256;
		float ramp[n * 4];
		myobs::GradientRamp(*g_, n, ramp);
		const int k = std::clamp((int)std::lround(pos * (n - 1)), 0, n - 1);
		const float a = ramp[k * 4 + 3];
		auto un = [a](float v) { return a > 0.0f ? std::clamp(v / a, 0.0f, 1.0f) : 0.0f; };
		const uint32_t c = ((uint32_t)std::lround(a * 255) << 24) | ((uint32_t)std::lround(un(ramp[k * 4 + 2]) * 255) << 16) |
				   ((uint32_t)std::lround(un(ramp[k * 4 + 1]) * 255) << 8) | (uint32_t)std::lround(un(ramp[k * 4]) * 255);
		g_->stops.push_back({pos, c});
		selected = (int)g_->stops.size() - 1;
		Resort();
		update();
		if (onChanged)
			onChanged();
		if (onSelected)
			onSelected();
	}
	void Resort()
	{
		if (selected < 0 || selected >= (int)g_->stops.size())
			return;
		const myobs::GradientStop cur = g_->stops[selected];
		std::stable_sort(g_->stops.begin(), g_->stops.end(), [](const myobs::GradientStop &a, const myobs::GradientStop &b) { return a.pos < b.pos; });
		for (int i = 0; i < (int)g_->stops.size(); i++)
			if (g_->stops[i].pos == cur.pos && g_->stops[i].color == cur.color)
				selected = i;
	}

private:
	static QColor titlesui_Color(uint32_t c) { return QColor((int)(c & 0xFF), (int)((c >> 8) & 0xFF), (int)((c >> 16) & 0xFF), (int)((c >> 24) & 0xFF)); }
	myobs::Gradient *g_;
	bool dragging_ = false;
};

/* the whole gradient editor: type, angle (dial + number), size, the box with handles, the stops */
class GradientEditor : public QWidget {
public:
	explicit GradientEditor(QWidget *parent) : QWidget(parent)
	{
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(8);
		auto *f = new QFormLayout();
		f->setRowWrapPolicy(QFormLayout::WrapLongRows);
		type_ = new QComboBox(this);
		type_->addItem(TR("Titles", "linear"), 0);
		type_->addItem(TR("Titles", "radial (from the centre)"), 1);
		type_->addItem(TR("Titles", "diamond"), 2);
		type_->addItem(TR("Titles", "conic (around the centre)"), 3);
		f->addRow(TR("Titles", "Gradient type"), type_);
		/* the angle: a knob (drag, wheel, double click — 0°, or type the number) */
		auto *angleRow = new QHBoxLayout();
		knobui::Spec as;
		as.lo = 0.0;
		as.hi = 359.0;
		as.def = 0.0;
		as.dec = 0;
		as.unit = TR("Titles", " °");
		angle_ = new knobui::Knob(QString(), as, this, knobui::Look::Dial);
		angle_->setObjectName("gradientAngle");
		angle_->SetToolTip(TR("Titles", "Direction: 0° — left to right, 90° — bottom to top, 180° — right to left, 270° — top to bottom"));
		angleRow->addWidget(angle_);
		angleRow->addStretch(1);
		angleLabel_ = new QLabel(TR("Titles", "Angle"), this);
		f->addRow(angleLabel_, angleRow);
		knobui::Spec ss;
		ss.lo = 5.0;
		ss.hi = 1000.0;
		ss.def = 100.0;
		ss.dec = 0;
		ss.log = true;
		ss.unit = TR("Titles", " %");
		scale_ = new knobui::Knob(QString(), ss, this, knobui::Look::Slider);
		scale_->setObjectName("gradientScale");
		scale_->SetToolTip(TR("Titles", "Linear: the length of the transition (100 % — across the whole box). Radial, diamond: the radius (100 % — to the box edges)."));
		scaleLabel_ = new QLabel(TR("Titles", "Length / radius"), this);
		f->addRow(scaleLabel_, scale_);
		v->addLayout(f);
		area_ = new GradientArea(&g_, this);
		v->addWidget(area_);
		bar_ = new GradientBar(&g_, this);
		v->addWidget(bar_);
		auto *stopF = new QFormLayout();
		stopF->setRowWrapPolicy(QFormLayout::WrapLongRows);
		stopColor_ = new ColorField(QColor(Qt::black), this, true);
		stopF->addRow(TR("Titles", "Stop colour"), stopColor_);
		knobui::Spec ps;
		ps.lo = 0.0;
		ps.hi = 100.0;
		ps.def = 50.0;
		ps.dec = 0;
		ps.unit = TR("Titles", " %");
		pos_ = new knobui::Knob(QString(), ps, this, knobui::Look::Slider);
		pos_->setObjectName("gradientStopPos");
		pos_->SetToolTip(TR("Titles", "Where the stop is on the bar: 0 % — the start, 100 % — the end"));
		stopF->addRow(TR("Titles", "Stop position"), pos_);
		v->addLayout(stopF);
		auto *btns = new QHBoxLayout();
		add_ = new QPushButton(TR("Titles", "+ Stop"), this);
		add_->setToolTip(TR("Titles", "A new colour stop in the middle of the widest gap (up to 8)"));
		remove_ = new QPushButton(TR("Titles", "Remove the stop"), this);
		remove_->setToolTip(TR("Titles", "Remove the chosen stop (at least two stay)"));
		auto *reverse = new QPushButton(TR("Titles", "Reverse"), this);
		reverse->setToolTip(TR("Titles", "The colours in the opposite order"));
		btns->addWidget(add_);
		btns->addWidget(remove_);
		btns->addWidget(reverse);
		btns->addStretch(1);
		v->addLayout(btns);

		connect(type_, &QComboBox::currentIndexChanged, this, [this]() {
			g_.type = (myobs::GradientType)type_->currentData().toInt();
			Changed();
		});
		angle_->onChanged = [this](double a) {
			g_.angle = (float)a;
			Changed();
		};
		scale_->onChanged = [this](double s) {
			g_.scale = (float)(s / 100.0);
			Changed();
		};
		area_->onChanged = [this]() { Changed(false); };
		bar_->onChanged = [this]() { Changed(false); };
		bar_->onSelected = [this]() { SyncStop(); };
		stopColor_->onChanged = [this](const QColor &c) {
			if (Sel()) {
				Sel()->color = (uint32_t)ToAbgrLocal(c);
				Changed();
			}
		};
		pos_->onChanged = [this](double p) {
			if (Sel()) {
				Sel()->pos = (float)(p / 100.0);
				bar_->Resort();
				Changed();
			}
		};
		connect(add_, &QPushButton::clicked, this, [this]() {
			/* the middle of the widest gap */
			float best = -1.0f, at = 0.5f;
			for (size_t i = 1; i < g_.stops.size(); i++)
				if (g_.stops[i].pos - g_.stops[i - 1].pos > best) {
					best = g_.stops[i].pos - g_.stops[i - 1].pos;
					at = (g_.stops[i].pos + g_.stops[i - 1].pos) / 2;
				}
			bar_->AddAt(at);
		});
		connect(remove_, &QPushButton::clicked, this, [this]() {
			if (g_.stops.size() <= 2 || !Sel())
				return;
			g_.stops.erase(g_.stops.begin() + bar_->selected);
			bar_->selected = std::min(bar_->selected, (int)g_.stops.size() - 1);
			Changed();
		});
		connect(reverse, &QPushButton::clicked, this, [this]() {
			for (auto &s : g_.stops)
				s.pos = 1.0f - s.pos;
			std::reverse(g_.stops.begin(), g_.stops.end());
			bar_->selected = (int)g_.stops.size() - 1 - bar_->selected;
			Changed();
		});
	}
	std::function<void(const myobs::Gradient &)> onChanged;
	void SetGradient(const myobs::Gradient &g)
	{
		g_ = g;
		bar_->selected = std::clamp(bar_->selected, 0, (int)g_.stops.size() - 1);
		Sync();
	}
	void SetBoxAspect(float a) { area_->SetBoxAspect(a); }
	const myobs::Gradient &Gradient() const { return g_; }

private:
	static long long ToAbgrLocal(const QColor &c)
	{
		return (long long)(((uint32_t)c.alpha() << 24) | ((uint32_t)c.blue() << 16) | ((uint32_t)c.green() << 8) | (uint32_t)c.red());
	}
	myobs::GradientStop *Sel()
	{
		return bar_->selected >= 0 && bar_->selected < (int)g_.stops.size() ? &g_.stops[bar_->selected] : nullptr;
	}
	void Changed(bool sync = true)
	{
		if (sync)
			Sync();
		else
			SyncControls();
		area_->update();
		bar_->update();
		if (onChanged)
			onChanged(g_);
	}
	void SyncStop()
	{
		if (myobs::GradientStop *s = Sel()) {
			pos_->SetValue(std::round(s->pos * 100.0));
			const uint32_t c = s->color;
			stopColor_->SetColor(QColor((int)(c & 0xFF), (int)((c >> 8) & 0xFF), (int)((c >> 16) & 0xFF), (int)((c >> 24) & 0xFF)));
		}
		remove_->setEnabled(g_.stops.size() > 2);
		add_->setEnabled((int)g_.stops.size() < myobs::kMaxGradientStops);
	}
	void SyncControls()
	{
		QSignalBlocker b1(type_);
		type_->setCurrentIndex(std::max(0, type_->findData((int)g_.type)));
		angle_->SetValue((int)std::lround(g_.angle) % 360);
		scale_->SetValue(std::round(g_.scale * 100.0));
		const bool angled = g_.type == myobs::GradientType::Linear || g_.type == myobs::GradientType::Conic;
		angle_->setEnabled(angled);
		angleLabel_->setEnabled(angled);
		const bool sized = g_.type != myobs::GradientType::Conic;
		scale_->setEnabled(sized);
		scaleLabel_->setEnabled(sized);
		SyncStop();
	}
	void Sync()
	{
		SyncControls();
		area_->update();
		bar_->update();
	}
	myobs::Gradient g_;
	QComboBox *type_ = nullptr;
	knobui::Knob *angle_ = nullptr, *scale_ = nullptr, *pos_ = nullptr;
	QLabel *angleLabel_ = nullptr, *scaleLabel_ = nullptr;
	GradientArea *area_ = nullptr;
	GradientBar *bar_ = nullptr;
	ColorField *stopColor_ = nullptr;
	QPushButton *add_ = nullptr, *remove_ = nullptr;
};

} // namespace gradui
