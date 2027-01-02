/* «Слои» window: the layers of an input (like vMix input layers), engine side core/layers.hpp.
 *
 * Left: the 10 slots (slot 1 lowest, 10 on top) - on / off, the input shown, its sound with the host,
 * up / down (z-order). Middle: a live picture of the composed input with the selected layer's frame:
 * drag inside = move, corner handles = size (aspect kept; Shift = free), side handles = width / height,
 * round handle above = rotation (Shift = 15° steps), mouse wheel = zoom, arrows = 1 px (Shift = 10).
 * Snapping to the frame's edges, centre and the safe areas (90 % action, 80 % title); Alt = no
 * snapping. Right: the same as numbers (centre X / Y, width / height %, rotation, crop, opacity,
 * transition when switched). Undo / redo (Ctrl+Z / Ctrl+Y). Every change goes on air live.
 * The row «Base» is the input's own picture (under all layers; its ▲ / ▼ move it up among them - a keyed clip over a
 * background in a layer under it, LayerSpec::level): the same tools plus mirror H / V;
 * the fit («Картинка в кадре»: fit / fill / stretch) applies first, this transform on top.
 * «Цвет» on a row: the colour panel (color_ui.hpp) on THAT layer only (Switcher::SetLayerGrade; after the
 * layer input's own grade; the input elsewhere unchanged); ◆ = the layer has its own grade; right click on
 * «Цвет»: copy / paste / reset. «Цвет» on the base row: the input's own grade. */
#pragma once

#include "color_ui.hpp"
#include "dialogfit.hpp"
#include "key_ui.hpp"
#include "face_ui.hpp"
#include "i18n.hpp"
#include "sourcegrab.hpp"

#include <obs.hpp>

#include "blank.hpp"
#include "studio.hpp"
#include "studio_panel.hpp"
#include "commands.hpp"
#include "layers.hpp"
#include "switcher.hpp"

#include <QCheckBox>
#include <QSettings>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QMenu>
#include <QPixmap>
#include <QPointer>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QShortcut>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <vector>

namespace layersui {

using Spec = myobs::LayerSpec;
constexpr int kBase = myobs::kMaxLayers; /* the «Base» row: the input's own picture */
using Specs = std::array<Spec, myobs::kMaxLayers + 1>; /* layers, then the base */
constexpr double kPi = 3.14159265358979323846;
inline QJsonArray ToJson(myobs::Switcher *sw, int index); /* project file: below */

inline Spec Get(myobs::Switcher *sw, int host, int slot)
{
	return slot == kBase ? sw->Base(host) : sw->Layer(host, slot);
}
inline bool Put(myobs::Switcher *sw, int host, int slot, const Spec &s)
{
	return slot == kBase ? sw->SetBase(host, s) : sw->SetLayer(host, slot, s);
}

/* the project's frame: the size of every layer's picture (a layer shows an input's whole frame) */
inline QSizeF ProjectSize()
{
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi) || !ovi.base_width || !ovi.base_height)
		return QSizeF(1920, 1080);
	return QSizeF(ovi.base_width, ovi.base_height);
}
/* where the layers of the host lie: the project's frame, or the canvas of a «Пустой» host (blank.hpp) */
inline QSizeF &HostCanvas()
{
	static QSizeF s;
	return s;
}
inline QSizeF CanvasSize()
{
	return HostCanvas().isValid() && !HostCanvas().isEmpty() ? HostCanvas() : ProjectSize();
}
inline void UseHost(obs_source_t *host)
{
	uint32_t w = 0, h = 0;
	myobs::BlankCanvas(host, w, h);
	HostCanvas() = w && h ? QSizeF(w, h) : QSizeF();
}

/* the layer's frame in canvas pixels: centre, half size, rotation */
struct Box {
	QPointF c;
	double hw = 0, hh = 0, rot = 0; /* rot in degrees, clockwise */
	double cw = 1, ch = 1;          /* cropped picture size before scale */

	static Box Of(const Spec &s)
	{
		const QSizeF cv = CanvasSize(), pic = ProjectSize();
		Box b;
		b.cw = std::max(1.0, pic.width() - s.cropL - s.cropR);
		b.ch = std::max(1.0, pic.height() - s.cropT - s.cropB);
		b.c = QPointF(s.x < 0 ? cv.width() / 2 : s.x, s.y < 0 ? cv.height() / 2 : s.y);
		b.hw = b.cw * s.scaleX / 2.0;
		b.hh = b.ch * s.scaleY / 2.0;
		b.rot = s.rotation;
		return b;
	}
	QPointF ToWorld(QPointF local) const
	{
		const double a = rot * kPi / 180.0, cs = std::cos(a), sn = std::sin(a);
		return c + QPointF(local.x() * cs - local.y() * sn, local.x() * sn + local.y() * cs);
	}
	QPointF ToLocal(QPointF world) const
	{
		const double a = -rot * kPi / 180.0, cs = std::cos(a), sn = std::sin(a);
		const QPointF d = world - c;
		return QPointF(d.x() * cs - d.y() * sn, d.x() * sn + d.y() * cs);
	}
	bool Contains(QPointF world) const
	{
		const QPointF l = ToLocal(world);
		return std::fabs(l.x()) <= hw && std::fabs(l.y()) <= hh;
	}
};

/* handle k: corners 0..3, sides 4..7 - its sign in the box's local frame */
inline QPointF HandleSign(int k)
{
	static const QPointF s[8] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}, {0, -1}, {1, 0}, {0, 1}, {-1, 0}};
	return s[k];
}

/* ---- the picture with the frame and handles ---- */

class LayerCanvas : public QWidget {
public:
	LayerCanvas(myobs::Switcher *sw, QWidget *parent) : QWidget(parent), sw_(sw)
	{
		setMinimumSize(480, 270);
		setMouseTracking(true);
		setFocusPolicy(Qt::StrongFocus);
		setProperty("myobsNavKeys", true); /* arrows move the selected layer, not the Preview clip */
		grab_ = new SourceGrab(this, 960, 540);
		grab_->onFrame = [this](const QImage &) { update(); };
		setToolTip(TR("Layers", "Drag the layer to move it, corners to resize (Shift: free proportions), sides to stretch, "
					"the round handle to rotate (Shift: 15° steps). Wheel: zoom. Arrows: 1 px (Shift: 10). Alt: no snapping."));
	}

	void SetHost(int host)
	{
		host_ = host;
		UseHost(sw_->InputSource(host));
		/* a «Пустой» host: its own canvas (the layers end at its edge), else the input's frame */
		grab_->SetSource(myobs::IsBlank(sw_->InputSource(host)) ? sw_->InputSource(host) : sw_->InputScene(host));
		const QSizeF cv = CanvasSize();
		const double k = std::min(960.0 / cv.width(), 540.0 / cv.height());
		grab_->SetSize((uint32_t)std::max(16.0, cv.width() * k), (uint32_t)std::max(16.0, cv.height() * k));
		update();
	}
	void SetSelected(int slot)
	{
		selected_ = slot;
		update();
	}
	int Selected() const { return selected_; }

	std::function<void()> beginEdit;                   /* before a drag changes a layer (undo) */
	std::function<void(int, const Spec &)> changed;    /* live: slot, new spec */
	std::function<void(int)> picked;                   /* a click chose another layer */
	std::function<void()> endEdit;

protected:
	QRectF PicRect() const
	{
		const QSizeF cv = CanvasSize();
		const double k = std::min((width() - 2.0) / cv.width(), (height() - 2.0) / cv.height());
		const QSizeF s(cv.width() * k, cv.height() * k);
		return QRectF(QPointF((width() - s.width()) / 2, (height() - s.height()) / 2), s);
	}
	double Scale() const { return PicRect().width() / CanvasSize().width(); }
	QPointF ToWidget(QPointF p) const { return PicRect().topLeft() + p * Scale(); }
	QPointF ToCanvas(QPointF w) const { return (w - PicRect().topLeft()) / Scale(); }

	Spec SpecOf(int slot) const { return Get(sw_, host_, slot); }

	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.fillRect(rect(), QColor("#0b0c0e"));
		const QRectF pic = PicRect();
		/* checkerboard under the transparent parts */
		const int cell = 12;
		g.save();
		g.setClipRect(pic);
		for (int y = 0; y < (int)pic.height() + cell; y += cell)
			for (int x = 0; x < (int)pic.width() + cell; x += cell)
				g.fillRect(QRectF(pic.left() + x, pic.top() + y, cell, cell), ((x / cell + y / cell) & 1) ? QColor("#2b2f33") : QColor("#24272b"));
		g.restore();
		const QImage &img = grab_->Last();
		if (!img.isNull()) {
			g.setRenderHint(QPainter::SmoothPixmapTransform);
			g.drawImage(pic, img);
		}
		g.setRenderHint(QPainter::Antialiasing);
		/* safe areas and the centre */
		QPen safe(QColor(255, 255, 255, 70), 1, Qt::DashLine);
		g.setPen(safe);
		g.setBrush(Qt::NoBrush);
		for (double m : {0.05, 0.10})
			g.drawRect(pic.adjusted(pic.width() * m, pic.height() * m, -pic.width() * m, -pic.height() * m));
		g.drawLine(QPointF(pic.center().x() - 8, pic.center().y()), QPointF(pic.center().x() + 8, pic.center().y()));
		g.drawLine(QPointF(pic.center().x(), pic.center().y() - 8), QPointF(pic.center().x(), pic.center().y() + 8));
		/* every layer's frame (the base too); the selected one with handles */
		for (int s = 0; s <= kBase; s++) {
			const Spec sp = SpecOf(s);
			if (!sp.input || s == selected_)
				continue;
			g.setPen(QPen(QColor(200, 205, 215, sp.visible ? 110 : 50), 1, Qt::DotLine));
			g.drawPolygon(Frame(Box::Of(sp)));
		}
		const Spec sel = selected_ >= 0 ? SpecOf(selected_) : Spec();
		if (sel.input) {
			const Box b = Box::Of(sel);
			const QColor accent("#ff9a3c");
			g.setPen(QPen(accent, 2));
			g.drawPolygon(Frame(b));
			const QPointF top = ToWidget(b.ToWorld(QPointF(0, -b.hh)));
			const QPointF rot = RotHandle(b);
			g.drawLine(top, rot);
			g.setBrush(QColor("#1b1d21"));
			for (int k = 0; k < 8; k++)
				g.drawRect(QRectF(HandlePos(b, k) - QPointF(5, 5), QSizeF(10, 10)));
			g.drawEllipse(rot, 6, 6);
			g.setPen(Qt::white);
			const QString name = QString::fromStdString(sw_->InputName(IndexOf(sel.input)));
			const QPointF tl = ToWidget(b.ToWorld(QPointF(-b.hw, -b.hh)));
			g.drawText(QRectF(tl + QPointF(4, 2), QSizeF(260, 18)), Qt::AlignLeft | Qt::AlignTop,
				   selected_ == kBase ? TR("Layers", "Base · %1").arg(name) : TR("Layers", "Layer %1 · %2").arg(selected_ + 1).arg(name));
		}
		/* snap guides of the running drag */
		g.setPen(QPen(QColor("#e040fb"), 1));
		for (double x : guideX_)
			g.drawLine(ToWidget(QPointF(x, 0)), ToWidget(QPointF(x, CanvasSize().height())));
		for (double y : guideY_)
			g.drawLine(ToWidget(QPointF(0, y)), ToWidget(QPointF(CanvasSize().width(), y)));
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		setFocus();
		if (e->button() != Qt::LeftButton)
			return;
		const QPointF m = e->position();
		const Spec sel = selected_ >= 0 ? SpecOf(selected_) : Spec();
		mode_ = Mode::None;
		if (sel.input) {
			const Box b = Box::Of(sel);
			if (QLineF(m, RotHandle(b)).length() <= 9) {
				mode_ = Mode::Rotate;
			} else {
				for (int k = 0; k < 8 && mode_ == Mode::None; k++)
					if (QLineF(m, HandlePos(b, k)).length() <= 9) {
						mode_ = Mode::Handle;
						handle_ = k;
					}
			}
			if (mode_ == Mode::None && b.Contains(ToCanvas(m)))
				mode_ = Mode::Move;
		}
		if (mode_ == Mode::None) { /* pick the top layer under the mouse (the base where it lies among them) */
			const int level = std::clamp(SpecOf(kBase).level, 0, myobs::kMaxLayers);
			for (int k = 0; k <= kBase; k++) {
				/* top down: slots 10..level+1, the base, slots level..1 */
				const int above = myobs::kMaxLayers - level;
				const int s = k < above ? myobs::kMaxLayers - 1 - k : k == above ? kBase : myobs::kMaxLayers - k;
				const Spec sp = SpecOf(s);
				if (sp.input && sp.visible && Box::Of(sp).Contains(ToCanvas(m))) {
					selected_ = s;
					if (picked)
						picked(s);
					mode_ = Mode::Move;
					break;
				}
			}
		}
		if (mode_ != Mode::None) {
			start_ = ToCanvas(m);
			startSpec_ = SpecOf(selected_);
			if (beginEdit)
				beginEdit();
		}
		update();
	}

	void mouseMoveEvent(QMouseEvent *e) override
	{
		const QPointF m = e->position();
		if (mode_ == Mode::None) {
			const Spec sel = selected_ >= 0 ? SpecOf(selected_) : Spec();
			Qt::CursorShape shape = Qt::ArrowCursor;
			if (sel.input) {
				const Box b = Box::Of(sel);
				if (QLineF(m, RotHandle(b)).length() <= 9)
					shape = Qt::CrossCursor;
				for (int k = 0; k < 8; k++)
					if (QLineF(m, HandlePos(b, k)).length() <= 9)
						shape = k < 4 ? ((k % 2) ? Qt::SizeBDiagCursor : Qt::SizeFDiagCursor) : (k % 2 ? Qt::SizeHorCursor : Qt::SizeVerCursor);
				if (shape == Qt::ArrowCursor && b.Contains(ToCanvas(m)))
					shape = Qt::SizeAllCursor;
			}
			setCursor(shape);
			return;
		}
		const bool snap = !(e->modifiers() & Qt::AltModifier);
		const bool shift = e->modifiers() & Qt::ShiftModifier;
		Spec s = startSpec_;
		const Box b0 = Box::Of(startSpec_);
		const QPointF p = ToCanvas(m);
		guideX_.clear();
		guideY_.clear();
		if (mode_ == Mode::Move) {
			QPointF c = b0.c + (p - start_);
			if (snap) {
				const QRectF bb = Bounds(b0, c);
				c.rx() += SnapDelta({bb.left(), c.x(), bb.right()}, XLines(), guideX_);
				c.ry() += SnapDelta({bb.top(), c.y(), bb.bottom()}, YLines(), guideY_);
			}
			s.x = (float)c.x();
			s.y = (float)c.y();
		} else if (mode_ == Mode::Rotate) {
			const QPointF d = p - b0.c;
			double a = std::atan2(d.y(), d.x()) * 180.0 / kPi + 90.0;
			while (a > 180.0)
				a -= 360.0;
			while (a <= -180.0)
				a += 360.0;
			if (shift)
				a = std::round(a / 15.0) * 15.0;
			else if (snap)
				for (double r : {-180.0, -90.0, 0.0, 90.0, 180.0})
					if (std::fabs(a - r) < 3.0)
						a = r;
			s.rotation = (float)a;
		} else if (mode_ == Mode::Handle) {
			const QPointF sg = HandleSign(handle_);
			const QPointF lm = b0.ToLocal(p);
			const QPointF fixed(-sg.x() * b0.hw, -sg.y() * b0.hh);
			double w = 2 * b0.hw, h = 2 * b0.hh;
			if (sg.x() != 0)
				w = std::max(4.0, sg.x() * (lm.x() - fixed.x()));
			if (sg.y() != 0)
				h = std::max(4.0, sg.y() * (lm.y() - fixed.y()));
			const bool corner = handle_ < 4;
			if (corner && !shift) { /* proportions kept */
				const double k = std::max(w / (2 * b0.hw), h / (2 * b0.hh));
				w = 2 * b0.hw * k;
				h = 2 * b0.hh * k;
			}
			if (snap && b0.rot == 0.0) { /* the moving edge to the guides */
				if (sg.x() != 0) {
					const double edge = b0.c.x() + fixed.x() + sg.x() * w;
					const double d = SnapDelta({edge}, XLines(), guideX_);
					const double nw = std::max(4.0, w + sg.x() * d);
					if (corner && !shift)
						h *= nw / w;
					w = nw;
				} else if (sg.y() != 0) {
					const double edge = b0.c.y() + fixed.y() + sg.y() * h;
					h = std::max(4.0, h + sg.y() * SnapDelta({edge}, YLines(), guideY_));
				}
			}
			const QPointF lc(sg.x() != 0 ? fixed.x() + sg.x() * w / 2 : 0.0, sg.y() != 0 ? fixed.y() + sg.y() * h / 2 : 0.0);
			const QPointF c = b0.ToWorld(lc);
			s.x = (float)c.x();
			s.y = (float)c.y();
			s.scaleX = (float)(w / b0.cw);
			s.scaleY = (float)(h / b0.ch);
		}
		if (changed)
			changed(selected_, s);
		update();
	}

	void mouseReleaseEvent(QMouseEvent *) override
	{
		if (mode_ != Mode::None && endEdit)
			endEdit();
		mode_ = Mode::None;
		guideX_.clear();
		guideY_.clear();
		update();
	}

	void wheelEvent(QWheelEvent *e) override
	{
		Spec s = selected_ >= 0 ? SpecOf(selected_) : Spec();
		if (!s.input)
			return;
		const double steps = e->angleDelta().y() / 120.0;
		const double k = std::pow((e->modifiers() & Qt::ControlModifier) ? 1.01 : 1.05, steps);
		if (beginEdit)
			beginEdit();
		s.scaleX = (float)std::clamp(s.scaleX * k, 0.01, 20.0);
		s.scaleY = (float)std::clamp(s.scaleY * k, 0.01, 20.0);
		if (changed)
			changed(selected_, s);
		if (endEdit)
			endEdit();
		update();
	}

	void keyPressEvent(QKeyEvent *e) override
	{
		Spec s = selected_ >= 0 ? SpecOf(selected_) : Spec();
		const int step = (e->modifiers() & Qt::ShiftModifier) ? 10 : 1;
		QPointF d;
		switch (e->key()) {
		case Qt::Key_Left: d = QPointF(-step, 0); break;
		case Qt::Key_Right: d = QPointF(step, 0); break;
		case Qt::Key_Up: d = QPointF(0, -step); break;
		case Qt::Key_Down: d = QPointF(0, step); break;
		default:
			QWidget::keyPressEvent(e);
			return;
		}
		if (!s.input)
			return;
		const Box b = Box::Of(s);
		if (beginEdit)
			beginEdit();
		s.x = (float)(b.c.x() + d.x());
		s.y = (float)(b.c.y() + d.y());
		if (changed)
			changed(selected_, s);
		if (endEdit)
			endEdit();
		update();
	}

private:
	enum class Mode { None, Move, Handle, Rotate };

	int IndexOf(obs_source_t *src) const
	{
		for (int i = 0; i < sw_->InputCount(); i++)
			if (sw_->InputSource(i) == src)
				return i;
		return -1;
	}
	QPolygonF Frame(const Box &b) const
	{
		QPolygonF poly;
		for (int k = 0; k < 4; k++) {
			const QPointF sg = HandleSign(k);
			poly << ToWidget(b.ToWorld(QPointF(sg.x() * b.hw, sg.y() * b.hh)));
		}
		return poly;
	}
	QPointF HandlePos(const Box &b, int k) const
	{
		const QPointF sg = HandleSign(k);
		return ToWidget(b.ToWorld(QPointF(sg.x() * b.hw, sg.y() * b.hh)));
	}
	QPointF RotHandle(const Box &b) const { return ToWidget(b.ToWorld(QPointF(0, -b.hh - 28.0 / Scale()))); }
	/* bounding box of the frame moved to centre c */
	static QRectF Bounds(const Box &b, QPointF c)
	{
		Box m = b;
		m.c = c;
		QRectF r;
		for (int k = 0; k < 4; k++) {
			const QPointF sg = HandleSign(k);
			const QPointF p = m.ToWorld(QPointF(sg.x() * b.hw, sg.y() * b.hh));
			r = k == 0 ? QRectF(p, QSizeF(0, 0)) : r.united(QRectF(p, QSizeF(0, 0)));
		}
		return r;
	}
	static std::vector<double> XLines()
	{
		const double w = CanvasSize().width();
		return {0.0, w * 0.05, w * 0.10, w / 2, w * 0.90, w * 0.95, w};
	}
	static std::vector<double> YLines()
	{
		const double h = CanvasSize().height();
		return {0.0, h * 0.05, h * 0.10, h / 2, h * 0.90, h * 0.95, h};
	}
	/* the smallest move (within 8 screen px) that puts one of `values` on one of `lines` */
	double SnapDelta(std::vector<double> values, const std::vector<double> &lines, std::vector<double> &guides) const
	{
		const double limit = 8.0 / Scale();
		double best = limit + 1, delta = 0.0, line = 0.0;
		for (double v : values)
			for (double l : lines)
				if (std::fabs(l - v) < best) {
					best = std::fabs(l - v);
					delta = l - v;
					line = l;
				}
		if (best > limit)
			return 0.0;
		guides.push_back(line);
		return delta;
	}

	myobs::Switcher *sw_;
	SourceGrab *grab_ = nullptr;
	int host_ = -1;
	int selected_ = 0;
	Mode mode_ = Mode::None;
	int handle_ = 0;
	QPointF start_;
	Spec startSpec_;
	std::vector<double> guideX_, guideY_;
};

/* ---- the window ---- */

class LayersWindow : public QDialog {
public:
	std::function<void()> studioChanged; /* a studio's template or screens changed here: the tiles are rebuilt */

	LayersWindow(myobs::Switcher *sw, std::function<void()> saved, QWidget *parent)
		: QDialog(parent), sw_(sw), saved_(std::move(saved))
	{
		setObjectName("layersWindow");
		setWindowTitle(TR("Layers", "Layers"));
		auto *root = new QVBoxLayout(this);
		auto *top = new QHBoxLayout();
		top->addWidget(new QLabel(TR("Layers", "Input:"), this));
		host_ = new QComboBox(this);
		host_->setToolTip(TR("Layers", "The input whose layers are edited: its picture with the layers is what goes to Preview, Program, tiles, screens and recordings"));
		top->addWidget(host_, 1);
		undoBtn_ = new QPushButton(TR("Layers", "↶ Undo"), this);
		redoBtn_ = new QPushButton(TR("Layers", "↷ Redo"), this);
		undoBtn_->setToolTip("Ctrl+Z");
		redoBtn_->setToolTip("Ctrl+Y / Ctrl+Shift+Z");
		top->addWidget(undoBtn_);
		top->addWidget(redoBtn_);
		root->addLayout(top);
		/* «3D студия»: the camera's angles (like vMix's virtual set thumbnails) and its speed */
		studioBar_ = new QWidget(this);
		studioBar_->setObjectName("studioBar");
		auto *sb = new QHBoxLayout(studioBar_);
		sb->setContentsMargins(0, 0, 0, 0);
		sb->addWidget(new QLabel(TR("Layers", "Studio camera:"), studioBar_));
		studioAngles_ = new QHBoxLayout();
		sb->addLayout(studioAngles_);
		sb->addSpacing(12);
		sb->addWidget(new QLabel(TR("Layers", "Speed:"), studioBar_));
		studioSpeed_ = new QComboBox(studioBar_);
		studioSpeed_->setObjectName("studioSpeed");
		studioSpeed_->addItem(TR("Inputs", "Cut"));
		studioSpeed_->addItem(TR("Inputs", "Fast"));
		studioSpeed_->addItem(TR("Inputs", "Medium"));
		studioSpeed_->addItem(TR("Inputs", "Slow"));
		studioSpeed_->setCurrentIndex(std::clamp(QSettings().value("studio/speed", 2).toInt(), 0, 3));
		studioSpeed_->setToolTip(TR("Layers", "How the camera flies to the chosen angle (as vMix's C / F / M / S)"));
		connect(studioSpeed_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [](int i) { QSettings().setValue("studio/speed", i); });
		sb->addWidget(studioSpeed_);
		sb->addStretch(1);
		studioBar_->setVisible(false);
		root->addWidget(studioBar_);

		auto *mid = new QHBoxLayout();
		/* slots */
		auto *slotsBox = new QWidget(this);
		auto *grid = new QGridLayout(slotsBox);
		grid_ = grid;
		grid->setContentsMargins(0, 0, 0, 0);
		grid->setVerticalSpacing(3);
		auto header = [&](int col, const QString &t, const QString &tip) {
			auto *l = new QLabel(QString("<b>%1</b>").arg(t), slotsBox);
			l->setToolTip(tip);
			grid->addWidget(l, 0, col);
		};
		header(0, "#", TR("Layers", "Layer number: 1 lowest, 10 on top"));
		header(1, TR("Layers", "On"), TR("Layers", "The layer is shown (switched with its transition)"));
		header(2, TR("Layers", "Input"), TR("Layers", "The input shown in this layer: graphics with transparency (PNG, MOV with alpha, browser, title) or any other input"));
		header(3, "🔊", TR("Layers", "The layer's sound goes with this input (on air together with it)"));
		header(6, TR("Layers", "Colour"), TR("Layers", "Colour correction of the layer only (inside this input, after the layer input's own grade). "
							    "◆ = the layer has its own grade. Right click: copy / paste / reset"));
		header(8, TR("Layers", "Key"), TR("Layers", "Chroma / Luma Key of the layer's input (everywhere this input is shown)"));
		header(9, TR("Layers", "Face"), TR("Layers", "Face effects of the layer's input: beauty and masks following the faces (everywhere this input is shown)"));
		for (int s = myobs::kMaxLayers - 1; s >= 0; s--) {
			const int row = myobs::kMaxLayers - s;
			Row &r = rows_[s];
			r.pick = new QPushButton(QString::number(s + 1), slotsBox);
			r.pick->setCheckable(true);
			r.pick->setMinimumWidth(r.pick->fontMetrics().horizontalAdvance("10") + 24); /* «10» never cut */
			r.pick->setToolTip(TR("Layers", "Select layer %1 for editing").arg(s + 1));
			r.on = new QCheckBox(slotsBox);
			r.input = new QComboBox(slotsBox);
			r.input->setMinimumWidth(170);
			r.input->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
			r.sound = new QCheckBox(slotsBox);
			r.up = new QPushButton("▲", slotsBox);
			r.down = new QPushButton("▼", slotsBox);
			r.up->setToolTip(TR("Layers", "Higher (over the next layer)"));
			r.down->setToolTip(TR("Layers", "Lower (under the layer below)"));
			r.color = new QPushButton(TR("Layers", "Colour"), slotsBox);
			r.color->setObjectName(QString("layerColor%1").arg(s + 1));
			r.color->setToolTip(TR("Layers", "Colour correction of layer %1 only: Lift / Gamma / Gain / Offset, curves, LUT, scopes. "
							 "The layer's input elsewhere is not changed. Right click: copy / paste / reset").arg(s + 1));
			r.color->setContextMenuPolicy(Qt::CustomContextMenu);
			r.badge = new QLabel(slotsBox);
			r.badge->setStyleSheet("color: #ff9a3c; font-weight: bold;");
			r.badge->setToolTip(TR("Layers", "This layer has its own colour correction"));
			r.badge->setMinimumWidth(r.badge->fontMetrics().horizontalAdvance("◆") + 4);
			grid->addWidget(r.pick, row, 0);
			grid->addWidget(r.on, row, 1, Qt::AlignCenter);
			grid->addWidget(r.input, row, 2);
			grid->addWidget(r.sound, row, 3, Qt::AlignCenter);
			grid->addWidget(r.up, row, 4);
			grid->addWidget(r.down, row, 5);
			grid->addWidget(r.color, row, 6);
			grid->addWidget(r.badge, row, 7, Qt::AlignCenter);
			r.key = new QPushButton(TR("Layers", "Key…"), slotsBox);
			r.key->setToolTip(TR("Layers", "Chroma / Luma Key of the layer's input (a green-screen camera, graphics on black): what is keyed shows this input under it"));
			grid->addWidget(r.key, row, 8);
			connect(r.key, &QPushButton::clicked, this, [this, s]() { OpenKey(IndexOf(sw_->Layer(host(), s).input)); });
			r.face = new QPushButton(TR("Layers", "Face…"), slotsBox);
			r.face->setToolTip(TR("Layers", "Face effects of the layer's input: smoother skin, bigger eyes, masks - following the faces"));
			grid->addWidget(r.face, row, 9);
			connect(r.face, &QPushButton::clicked, this, [this, s]() { OpenFace(IndexOf(sw_->Layer(host(), s).input)); });
			connect(r.color, &QPushButton::clicked, this, [this, s]() { OpenLayerColor(s); });
			connect(r.color, &QPushButton::customContextMenuRequested, this, [this, s](const QPoint &at) { ColorMenu(s, rows_[s].color->mapToGlobal(at)); });
			connect(r.pick, &QPushButton::clicked, this, [this, s]() { Select(s); });
			connect(r.on, &QCheckBox::toggled, this, [this, s](bool on) {
				if (filling_)
					return;
				Snapshot();
				sw_->SetLayerVisible(host(), s, on);
				Changed();
			});
			connect(r.sound, &QCheckBox::toggled, this, [this, s](bool on) {
				if (filling_)
					return;
				Spec sp = sw_->Layer(host(), s);
				Snapshot();
				sp.sound = on;
				sw_->SetLayer(host(), s, sp);
				Changed();
			});
			connect(r.input, &QComboBox::currentIndexChanged, this, [this, s]() { InputChosen(s); });
			connect(r.up, &QPushButton::clicked, this, [this, s]() { Move(s, s + 1); });
			connect(r.down, &QPushButton::clicked, this, [this, s]() { Move(s, s - 1); });
		}
		/* the base: the input's own picture, under every layer */
		basePick_ = new QPushButton(TR("Layers", "Base"), slotsBox);
		basePick_->setObjectName("layersBase");
		basePick_->setCheckable(true);
		basePick_->setToolTip(TR("Layers", "The input's own picture under all layers: move, scale, crop, rotate, mirror it like a layer "
						     "(«Picture in the frame» fit / fill / stretch applies first)"));
		baseName_ = new QLabel(slotsBox);
		baseName_->setWordWrap(true);
		baseOn_ = new QCheckBox(slotsBox);
		baseOn_->setChecked(true);
		baseOn_->setEnabled(false);
		baseUp_ = new QPushButton("▲", slotsBox);
		baseDown_ = new QPushButton("▼", slotsBox);
		baseUp_->setObjectName("layersBaseUp");
		baseDown_->setObjectName("layersBaseDown");
		baseUp_->setToolTip(TR("Layers", "The input's own picture one layer higher: the layer it passes goes under it "
						 "(key the input, then put a background in a layer under it)"));
		baseDown_->setToolTip(TR("Layers", "The input's own picture one layer lower"));
		baseColor_ = new QPushButton(TR("Layers", "Colour"), slotsBox);
		baseColor_->setToolTip(TR("Layers", "Colour correction of the input itself (everywhere it is shown)"));
		baseKey_ = new QPushButton(TR("Layers", "Key…"), slotsBox);
		baseKey_->setToolTip(TR("Layers", "Chroma / Luma Key of the input itself"));
		auto *baseKey = baseKey_;
		baseFace_ = new QPushButton(TR("Layers", "Face…"), slotsBox);
		baseFace_->setToolTip(TR("Layers", "Face effects of the input itself: beauty and masks following the faces"));
		connect(baseFace_, &QPushButton::clicked, this, [this]() { OpenFace(host()); });
		connect(baseUp_, &QPushButton::clicked, this, [this]() { MoveBase(+1); });
		connect(baseDown_, &QPushButton::clicked, this, [this]() { MoveBase(-1); });
		PlaceRows(0);
		connect(baseKey, &QPushButton::clicked, this, [this]() { OpenKey(host()); });
		connect(baseColor_, &QPushButton::clicked, this, [this]() {
			if (auto *p = Panel())
				p->Open(host());
		});
		connect(basePick_, &QPushButton::clicked, this, [this]() { Select(kBase); });
		grid->setRowStretch(myobs::kMaxLayers + 2, 1);
		mid->addWidget(slotsBox);

		canvas_ = new LayerCanvas(sw_, this);
		canvas_->beginEdit = [this]() { Snapshot(); };
		canvas_->changed = [this](int slot, const Spec &s) {
			Put(sw_, host(), slot, s);
			FillFields();
			Changed();
		};
		canvas_->picked = [this](int s) { Select(s); };
		mid->addWidget(canvas_, 1);

		/* numbers of the selected layer */
		auto *fieldsBox = new QWidget(this);
		auto *form = new QFormLayout(fieldsBox);
		form->setContentsMargins(0, 0, 0, 0);
		selTitle_ = new QLabel(fieldsBox);
		selTitle_->setWordWrap(true);
		form->addRow(selTitle_);
		/* a studio's layer (background, screen, presenter, desk): where it stands in the set, not a flat move */
		objBox_ = new QWidget(fieldsBox);
		objBox_->setObjectName("studioObjectBox");
		objLay_ = new QVBoxLayout(objBox_);
		objLay_->setContentsMargins(0, 0, 0, 0);
		objBox_->setVisible(false);
		form->addRow(objBox_);
		form_ = form;
		auto spin = [&](double min, double max, double step, int dec, const QString &suffix) {
			auto *b = new QDoubleSpinBox(fieldsBox);
			b->setRange(min, max);
			b->setSingleStep(step);
			b->setDecimals(dec);
			b->setSuffix(suffix);
			b->setKeyboardTracking(false);
			b->setMinimumWidth(110);
			connect(b, &QDoubleSpinBox::valueChanged, this, [this]() { FieldsChanged(); });
			return b;
		};
		const QSizeF cv = CanvasSize();
		x_ = spin(-cv.width() * 4, cv.width() * 5, 1, 1, TR("Layers", " px"));
		y_ = spin(-cv.height() * 4, cv.height() * 5, 1, 1, TR("Layers", " px"));
		w_ = spin(1, 2000, 1, 1, " %");
		h_ = spin(1, 2000, 1, 1, " %");
		lock_ = new QCheckBox(TR("Layers", "keep proportions"), fieldsBox);
		lock_->setChecked(true);
		rot_ = spin(-180, 180, 1, 1, "°");
		cropL_ = spin(0, cv.width(), 1, 0, TR("Layers", " px"));
		cropT_ = spin(0, cv.height(), 1, 0, TR("Layers", " px"));
		cropR_ = spin(0, cv.width(), 1, 0, TR("Layers", " px"));
		cropB_ = spin(0, cv.height(), 1, 0, TR("Layers", " px"));
		opacity_ = spin(0, 100, 5, 0, " %");
		flipH_ = new QPushButton(TR("Layers", "⇆ Mirror"), fieldsBox);
		flipV_ = new QPushButton(TR("Layers", "⇅ Mirror"), fieldsBox);
		for (QPushButton *b : {flipH_, flipV_}) {
			b->setCheckable(true);
			connect(b, &QPushButton::toggled, this, [this]() { FieldsChanged(); });
		}
		flipH_->setToolTip(TR("Layers", "Mirror left-right (the base picture)"));
		flipV_->setToolTip(TR("Layers", "Mirror upside down (the base picture)"));
		auto *flips = new QHBoxLayout();
		flips->addWidget(flipH_);
		flips->addWidget(flipV_);
		trans_ = new QComboBox(fieldsBox);
		trans_->addItem("CUT", (int)Spec::Transition::Cut);
		trans_->addItem("FADE", (int)Spec::Transition::Fade);
		trans_->setToolTip(TR("Layers", "How the layer comes in and goes away when it is switched on / off (button, hot key, trigger)"));
		connect(trans_, &QComboBox::currentIndexChanged, this, [this]() { FieldsChanged(); });
		ms_ = new QSpinBox(fieldsBox);
		ms_->setRange(0, 10000);
		ms_->setSingleStep(100);
		ms_->setSuffix(TR("Layers", " ms"));
		ms_->setKeyboardTracking(false);
		connect(ms_, &QSpinBox::valueChanged, this, [this]() { FieldsChanged(); });
		form->addRow(TR("Layers", "Centre X"), x_);
		form->addRow(TR("Layers", "Centre Y"), y_);
		form->addRow(TR("Layers", "Width"), w_);
		form->addRow(TR("Layers", "Height"), h_);
		form->addRow(QString(), lock_);
		form->addRow(TR("Layers", "Rotation"), rot_);
		form->addRow(TR("Layers", "Crop left"), cropL_);
		form->addRow(TR("Layers", "Crop top"), cropT_);
		form->addRow(TR("Layers", "Crop right"), cropR_);
		form->addRow(TR("Layers", "Crop bottom"), cropB_);
		form->addRow(TR("Layers", "Opacity"), opacity_);
		form->addRow(TR("Layers", "Mirror"), flips);
		form->addRow(TR("Layers", "Transition"), trans_);
		form->addRow(TR("Layers", "Duration"), ms_);
		auto *full = new QPushButton(TR("Layers", "Full frame"), fieldsBox);
		full->setToolTip(TR("Layers", "Position, size, rotation and crop back to the whole frame"));
		connect(full, &QPushButton::clicked, this, [this]() {
			Spec s = Get(sw_, host(), canvas_->Selected());
			if (!s.input)
				return;
			Snapshot();
			Spec d;
			s.x = d.x;
			s.y = d.y;
			s.scaleX = s.scaleY = 1.0f;
			s.rotation = 0.0f;
			s.cropL = s.cropT = s.cropR = s.cropB = 0;
			s.flipH = s.flipV = false;
			Put(sw_, host(), canvas_->Selected(), s);
			FillFields();
			Changed();
		});
		auto *centre = new QPushButton(TR("Layers", "To the centre"), fieldsBox);
		connect(centre, &QPushButton::clicked, this, [this]() {
			Spec s = Get(sw_, host(), canvas_->Selected());
			if (!s.input)
				return;
			Snapshot();
			s.x = s.y = -1.0f;
			Put(sw_, host(), canvas_->Selected(), s);
			FillFields();
			Changed();
		});
		form->addRow(full);
		form->addRow(centre);
		flatRows_ = {x_, y_, w_, h_, lock_, rot_, cropL_, cropT_, cropR_, cropB_, full, centre};
		flipsRow_ = flips;
		mid->addWidget(fieldsBox);
		/* «3D студия»: the same as the tile's panel (template, what is where, «Set up the studio…») and every
		 * background and reflection setting */
		studioSide_ = new QScrollArea(this);
		studioSide_->setObjectName("studioSide");
		studioSide_->setWidgetResizable(true);
		studioSide_->setFrameShape(QFrame::NoFrame);
		studioSide_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		studioSide_->setFixedWidth(330);
		studioSide_->setVisible(false);
		mid->addWidget(studioSide_);
		root->addLayout(mid, 1);

		auto *hint = new QLabel(TR("Layers", "Mouse: drag = move, corners = size (Shift: free), sides = stretch, round handle = rotate, "
					     "wheel = zoom; Alt = no snapping. Commands: layer <input> <1–10> on | off | toggle | set <input> | clear."),
					this);
		hint->setWordWrap(true);
		hint->setObjectName("dimHint");
		root->addWidget(hint);
		auto *closeBtn = new QPushButton(TR("Layers", "Close"), this);
		connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
		auto *bottom = new QHBoxLayout();
		bottom->addStretch(1);
		bottom->addWidget(closeBtn);
		root->addLayout(bottom);

		connect(host_, &QComboBox::currentIndexChanged, this, [this]() {
			if (filling_)
				return;
			undo_.clear();
			redo_.clear();
			canvas_->SetHost(host());
			FillAll();
		});
		connect(undoBtn_, &QPushButton::clicked, this, [this]() { UndoRedo(undo_, redo_); });
		connect(redoBtn_, &QPushButton::clicked, this, [this]() { UndoRedo(redo_, undo_); });
		new QShortcut(QKeySequence::Undo, this, [this]() { UndoRedo(undo_, redo_); });
		new QShortcut(QKeySequence::Redo, this, [this]() { UndoRedo(redo_, undo_); });
		new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Y), this, [this]() { UndoRedo(redo_, undo_); });
		burst_.setSingleShot(true);
		burst_.setInterval(700);
		auto *timer = new QTimer(this);
		timer->setInterval(250); /* commands, triggers and hot keys change layers too */
		connect(timer, &QTimer::timeout, this, [this]() {
			if (isVisible() && !burst_.isActive())
				Refresh();
		});
		timer->start();
		resize(1320, 640);
	}

	/* opens on an input (index) */
	void Open(int index)
	{
		FillHosts(index);
		canvas_->SetHost(host());
		undo_.clear();
		redo_.clear();
		int first = kBase; /* no layers: the base picture */
		for (int s = 0; s < myobs::kMaxLayers; s++)
			if (sw_->Layer(host(), s).input) {
				first = s;
				break;
			}
		Select(first);
		FillAll();
		show();
		raise();
		activateWindow();
	}

	int host() const { return host_->currentData().toInt(); }
	void SelectBase() { Select(kBase); }

	/* the colour panel on one layer of the host (only there) */
	void OpenLayerColor(int slot)
	{
		if (slot < 0 || slot >= myobs::kMaxLayers || !sw_->Layer(host(), slot).input)
			return;
		Select(slot);
		if (auto *p = Panel())
			p->OpenLayer(host(), slot);
	}

	/* the rows read from outside (the demo of the layer colour lives in main.cpp) */
	void RefreshRows() { FillAll(); }
	bool RowGraded(int slot) const
	{
		return slot >= 0 && slot < myobs::kMaxLayers && rows_[slot].badge && !rows_[slot].badge->text().isEmpty() &&
		       rows_[slot].color && rows_[slot].color->isEnabled();
	}

private:
	struct Row {
		QPushButton *pick = nullptr;
		QCheckBox *on = nullptr;
		QComboBox *input = nullptr;
		QCheckBox *sound = nullptr;
		QPushButton *up = nullptr, *down = nullptr;
		QPushButton *color = nullptr;
		QLabel *badge = nullptr;
		QPushButton *key = nullptr; /* «Кей…» of the layer's input */
		QPushButton *face = nullptr; /* «Лицо…» of the layer's input */
	};

	/* the program's colour panel (the one the tiles open), made here when none is open yet */
	colorui::ColorPanel *Panel()
	{
		if (!colorui::ColorPanel::Instance())
			new colorui::ColorPanel(sw_, saved_, parentWidget() ? parentWidget() : this);
		return colorui::ColorPanel::Instance();
	}
	void ColorMenu(int slot, QPoint at)
	{
		if (!sw_->Layer(host(), slot).input)
			return;
		QMenu menu(this);
		QAction *open = menu.addAction(TR("Layers", "Colour of the layer…"));
		QAction *copy = menu.addAction(TR("Layers", "Copy colour"));
		QAction *paste = menu.addAction(TR("Layers", "Paste colour"));
		QAction *reset = menu.addAction(TR("Layers", "Reset colour"));
		paste->setEnabled(colorui::HasClip());
		reset->setEnabled(sw_->HasLayerGrade(host(), slot));
		QAction *got = menu.exec(at);
		if (got == open) {
			OpenLayerColor(slot);
		} else if (got == copy) {
			colorui::Clip() = sw_->LayerGrade(host(), slot);
			colorui::Clip().bypass = false;
			colorui::HasClip() = true;
		} else if (got == paste && colorui::HasClip()) {
			sw_->SetLayerGrade(host(), slot, colorui::Clip());
		} else if (got == reset) {
			sw_->SetLayerGrade(host(), slot, myobs::Grade());
		} else {
			return;
		}
		FillAll();
		Changed();
	}

	Specs Current() const
	{
		Specs s;
		for (int i = 0; i <= kBase; i++)
			s[i] = Get(sw_, host(), i);
		return s;
	}
	/* before a change: the state goes on the undo stack (one entry per burst of changes) */
	void Snapshot()
	{
		if (burst_.isActive()) {
			burst_.start();
			return;
		}
		undo_.push_back(Current());
		if (undo_.size() > 100)
			undo_.erase(undo_.begin());
		redo_.clear();
		burst_.start();
		UpdateUndo();
	}
	void UndoRedo(std::vector<Specs> &from, std::vector<Specs> &to)
	{
		if (from.empty())
			return;
		burst_.stop();
		to.push_back(Current());
		const Specs s = from.back();
		from.pop_back();
		for (int i = 0; i <= kBase; i++)
			Put(sw_, host(), i, s[i]);
		FillAll();
		Changed();
	}
	void UpdateUndo()
	{
		undoBtn_->setEnabled(!undo_.empty());
		redoBtn_->setEnabled(!redo_.empty());
	}
	void Changed()
	{
		canvas_->update();
		if (saved_)
			saved_();
	}
	void FillHosts(int select)
	{
		filling_ = true;
		host_->clear();
		for (int i = 0; i < sw_->InputCount(); i++)
			host_->addItem(QString("%1  %2").arg(i + 1).arg(QString::fromStdString(sw_->InputName(i))), i);
		host_->setCurrentIndex(std::max(0, host_->findData(select)));
		filling_ = false;
		hostsSig_ = HostsSignature();
	}
	QString HostsSignature() const
	{
		QString s;
		for (int i = 0; i < sw_->InputCount(); i++)
			s += QString::fromStdString(sw_->InputName(i)) + "\n";
		return s;
	}
	int IndexOf(obs_source_t *src) const
	{
		for (int i = 0; i < sw_->InputCount(); i++)
			if (sw_->InputSource(i) == src)
				return i;
		return -1;
	}
	void OpenFace(int input)
	{
		if (input < 0)
			return;
		if (!faceui::FaceWindow::Instance())
			new faceui::FaceWindow(sw_, saved_, parentWidget() ? parentWidget() : this);
		faceui::FaceWindow::Instance()->Open(input);
	}
	void OpenKey(int input)
	{
		if (input < 0)
			return;
		if (!keyui::KeyWindow::Instance())
			new keyui::KeyWindow(sw_, saved_, parentWidget() ? parentWidget() : this);
		keyui::KeyWindow::Instance()->Open(input);
	}
	/* what the slots show now: refilled only when it changed (an open list is not closed under the mouse) */
	QString StateSignature() const
	{
		QString s = QString::number(host()) + "|" + QString::number(canvas_->Selected()) + "|";
		for (int i = 0; i <= kBase; i++) {
			const Spec sp = Get(sw_, host(), i);
			s += QString("%1,%2,%3,%4,%5,%6,%7,%8,%9,").arg(sp.cropL).arg(sp.cropT).arg(sp.cropR).arg(sp.cropB).arg((int)sp.flipH).arg((int)sp.flipV).arg(0).arg(0).arg(0);
			s += QString("%1,%2,%3,%4,%5,%6,%7,%8,%9;")
				     .arg((quintptr)sp.input)
				     .arg((int)sp.visible)
				     .arg((int)sp.sound)
				     .arg(sp.x)
				     .arg(sp.y)
				     .arg(sp.scaleX)
				     .arg(sp.scaleY)
				     .arg(sp.rotation)
				     .arg(sp.opacity);
			if (i < myobs::kMaxLayers)
				s += sw_->HasLayerGrade(host(), i) ? "c;" : "-;";
			else
				s += QString("L%1;").arg(sp.level);
		}
		return s;
	}
	void Refresh()
	{
		if (HostsSignature() == hostsSig_ && StateSignature() == stateSig_)
			return;
		if (HostsSignature() != hostsSig_) { /* inputs added, removed or renamed */
			obs_source_t *keep = sw_->InputSource(host());
			const int at = IndexOf(keep);
			if (at < 0) {
				close();
				return;
			}
			FillHosts(at);
			canvas_->SetHost(host());
		}
		FillAll();
	}
	void FillAll()
	{
		filling_ = true;
		setWindowTitle(TR("Layers", "Layers — %1").arg(QString::fromStdString(sw_->InputName(host()))));
		for (int s = 0; s < myobs::kMaxLayers; s++) {
			Row &r = rows_[s];
			const Spec sp = sw_->Layer(host(), s);
			r.input->clear();
			r.input->addItem(TR("Layers", "— empty —"), -1);
			for (int i = 0; i < sw_->InputCount(); i++)
				if (i != host() && (sw_->CanBeLayer(host(), i) || sw_->InputSource(i) == sp.input))
					r.input->addItem(QString("%1  %2").arg(i + 1).arg(QString::fromStdString(sw_->InputName(i))), i);
			r.input->setCurrentIndex(std::max(0, r.input->findData(sp.input ? IndexOf(sp.input) : -1)));
			r.on->setChecked(sp.input && sp.visible);
			r.on->setEnabled(sp.input != nullptr);
			r.sound->setChecked(sp.input && sp.sound);
			r.sound->setEnabled(sp.input != nullptr);
			r.up->setEnabled(s + 1 < myobs::kMaxLayers);
			r.down->setEnabled(s > 0);
			r.color->setEnabled(sp.input != nullptr);
			r.key->setEnabled(sp.input != nullptr);
			r.key->setStyleSheet(sp.input && myobs::HasInputKey(sp.input) && !myobs::InputKey(sp.input).bypass ? "QPushButton { border-color: #3ea85c; }" : QString());
			r.face->setEnabled(sp.input != nullptr);
			r.face->setStyleSheet(sp.input && myobs::HasInputFace(sp.input) && !myobs::InputFace(sp.input).bypass ? "QPushButton { border-color: #3ea85c; }" : QString());
			const bool graded = sp.input && sw_->HasLayerGrade(host(), s);
			r.badge->setText(graded ? "◆" : QString());
			r.color->setStyleSheet(graded ? "QPushButton { border-color: #ff9a3c; }" : QString());
			r.pick->setChecked(s == canvas_->Selected());
		}
		basePick_->setChecked(canvas_->Selected() == kBase);
		/* a «Пустой» input: its canvas is the base (placed in the frame by «Картинка в кадре») */
		const bool blankHost = myobs::IsBlank(sw_->InputSource(host()));
		basePick_->setEnabled(!blankHost);
		baseName_->setText(TR("Layers", "%1 (the input itself)").arg(QString::fromStdString(sw_->InputName(host()))));
		const int level = blankHost ? 0 : sw_->Base(host()).level;
		PlaceRows(level);
		baseUp_->setEnabled(!blankHost && level < myobs::kMaxLayers);
		FillStudio();
		baseDown_->setEnabled(!blankHost && level > 0);
		filling_ = false;
		FillFields();
		UpdateUndo();
		canvas_->update();
		stateSig_ = StateSignature();
	}
	void FillFields()
	{
		filling_ = true;
		const int s = canvas_->Selected();
		const Spec sp = Get(sw_, host(), s);
		const Box b = Box::Of(sp);
		const bool has = sp.input != nullptr, base = s == kBase;
		if (base)
			selTitle_->setText(TR("Layers", "<b>Base</b> · %1 — the input's own picture: «Picture in the frame» (fit / fill / stretch) first, "
							"this on top").arg(QString::fromStdString(sw_->InputName(host()))));
		else
			selTitle_->setText(has ? TR("Layers", "<b>Layer %1</b> · %2").arg(s + 1).arg(QString::fromStdString(sw_->InputName(IndexOf(sp.input))))
					       : TR("Layers", "<b>Layer %1</b> · empty — choose an input on the left").arg(s + 1));
		for (QWidget *w : std::initializer_list<QWidget *>{x_, y_, w_, h_, lock_, rot_, cropL_, cropT_, cropR_, cropB_, opacity_, trans_, ms_})
			w->setEnabled(has);
		trans_->setEnabled(has && !base);
		flipH_->setEnabled(base);
		flipV_->setEnabled(base);
		flipH_->setChecked(sp.flipH);
		flipV_->setChecked(sp.flipV);
		x_->setValue(b.c.x());
		y_->setValue(b.c.y());
		w_->setValue(sp.scaleX * 100.0);
		h_->setValue(sp.scaleY * 100.0);
		rot_->setValue(sp.rotation);
		cropL_->setValue(sp.cropL);
		cropT_->setValue(sp.cropT);
		cropR_->setValue(sp.cropR);
		cropB_->setValue(sp.cropB);
		opacity_->setValue(sp.opacity * 100.0);
		trans_->setCurrentIndex(std::max(0, trans_->findData((int)sp.transition)));
		ms_->setValue((int)sp.ms);
		ms_->setEnabled(has && !base && sp.transition == Spec::Transition::Fade);
		FillStudioObject(s);
		filling_ = false;
	}
	/* a studio's own layer selected: its place in the set (left / right, up / down, depth, size, turn) instead of
	 * the flat move / size / crop, which a studio does not use for it */
	void FillStudioObject(int s)
	{
		obs_source_t *src = sw_->InputSource(host());
		const int tmpl = src ? myobs::StudioTemplateOf(src) : -1;
		const bool isBg = tmpl >= 0 && s == myobs::kStudioBgSlot;
		const int obj = tmpl >= 0 && s >= 0 && s < myobs::kMaxLayers ? myobs::StudioSlotObject(tmpl, s) : -1;
		const bool studioObj = isBg || obj >= 0;
		for (QWidget *w : flatRows_)
			form_->setRowVisible(w, !studioObj);
		form_->setRowVisible(flipsRow_, !studioObj);
		objBox_->setVisible(studioObj);
		const int want = !studioObj ? -100 : isBg ? -1 : obj;
		if (want == objFor_ && host() == objHost_ && tmpl == objTmpl_)
			return;
		objFor_ = want;
		objHost_ = host();
		objTmpl_ = tmpl;
		while (QLayoutItem *it = objLay_->takeAt(0)) {
			delete it->widget();
			delete it;
		}
		if (!studioObj || !src)
			return;
		auto *head = new QLabel(TR("Layers", "<b>Where it stands in the studio</b>"), objBox_);
		objLay_->addWidget(head);
		if (isBg && myobs::StudioIsPhotoSet(tmpl)) {
			auto *l = new QLabel(TR("Layers", "The background of a photo studio is the studio itself: the screens, the presenter and the desk stand on it."), objBox_);
			l->setWordWrap(true);
			l->setObjectName("hint");
			objLay_->addWidget(l);
			return;
		}
		auto *tune = new studioui::StudioTune(src, isBg ? -1 : obj, objBox_, studioui::StudioTune::ObjectTag{});
		tune->onChanged = [this]() { Changed(); };
		objLay_->addWidget(tune);
		auto *hint = new QLabel(TR("Layers", "The same as dragging it in «Set up the studio…» (the objects' mode)."), objBox_);
		hint->setWordWrap(true);
		hint->setObjectName("hint");
		objLay_->addWidget(hint);
	}
	void FieldsChanged()
	{
		if (filling_)
			return;
		const int slot = canvas_->Selected();
		Spec s = Get(sw_, host(), slot);
		if (!s.input)
			return;
		Snapshot();
		const double oldW = s.scaleX * 100.0, oldH = s.scaleY * 100.0;
		double nw = w_->value(), nh = h_->value();
		if (lock_->isChecked()) { /* the one that was changed leads */
			if (std::fabs(nw - oldW) > 1e-6 && oldW > 0)
				nh = oldH * nw / oldW;
			else if (std::fabs(nh - oldH) > 1e-6 && oldH > 0)
				nw = oldW * nh / oldH;
		}
		s.x = (float)x_->value();
		s.y = (float)y_->value();
		s.scaleX = (float)(nw / 100.0);
		s.scaleY = (float)(nh / 100.0);
		s.rotation = (float)rot_->value();
		s.cropL = (int)cropL_->value();
		s.cropT = (int)cropT_->value();
		s.cropR = (int)cropR_->value();
		s.cropB = (int)cropB_->value();
		s.opacity = (float)(opacity_->value() / 100.0);
		s.transition = (Spec::Transition)trans_->currentData().toInt();
		s.ms = (uint32_t)ms_->value();
		if (slot == kBase) {
			s.flipH = flipH_->isChecked();
			s.flipV = flipV_->isChecked();
		}
		Put(sw_, host(), slot, s);
		FillFields();
		Changed();
	}
	void Select(int s)
	{
		canvas_->SetSelected(s);
		for (int i = 0; i < myobs::kMaxLayers; i++)
			rows_[i].pick->setChecked(i == s);
		basePick_->setChecked(s == kBase);
		FillFields();
	}
	void InputChosen(int slot)
	{
		if (filling_)
			return;
		const int i = rows_[slot].input->currentData().toInt();
		Spec s = sw_->Layer(host(), slot);
		Snapshot();
		if (i < 0) {
			sw_->SetLayer(host(), slot, Spec());
		} else {
			if (!s.input)
				s = Spec(); /* a new layer: the whole frame, on */
			s.input = sw_->InputSource(i);
			if (!sw_->SetLayer(host(), slot, s))
				QMessageBox::information(this, "MyOBS",
							 TR("Layers", "This input cannot be a layer here: it is this input itself or it already shows this input in its own layers."));
		}
		Select(slot);
		FillAll();
		Changed();
	}
	void Move(int from, int to)
	{
		if (to < 0 || to >= myobs::kMaxLayers)
			return;
		Snapshot();
		sw_->MoveLayer(host(), from, to);
		if (canvas_->Selected() == from)
			Select(to);
		FillAll();
		Changed();
	}

	myobs::Switcher *sw_;
	std::function<void()> saved_;
	QComboBox *host_ = nullptr;
	QPushButton *undoBtn_ = nullptr, *redoBtn_ = nullptr;
	LayerCanvas *canvas_ = nullptr;
	Row rows_[myobs::kMaxLayers];
	QWidget *studioBar_ = nullptr;
	QHBoxLayout *studioAngles_ = nullptr;
	QComboBox *studioSpeed_ = nullptr;
	std::vector<QPushButton *> studioBtns_;
	int studioTmpl_ = -2;
	QScrollArea *studioSide_ = nullptr;
	int sideFor_ = -1, sideTmpl_ = -2;
	bool sidePending_ = false;
	/* the side panel of a studio input, rebuilt when the input or its template changes (later: it may be
	 * the panel's own control that changed it) */
	void BuildStudioSide()
	{
		sidePending_ = false;
		obs_source_t *src = sw_->InputSource(host());
		const int tmpl = src ? myobs::StudioTemplateOf(src) : -1;
		sideFor_ = host();
		sideTmpl_ = tmpl;
		studioSide_->setVisible(tmpl >= 0);
		if (tmpl < 0) {
			delete studioSide_->takeWidget();
			return;
		}
		auto *panel = new studioui::StudioPanel(sw_, host(), nullptr, true);
		panel->onSave = [this]() { Changed(); };
		panel->onSettings = [this]() {
			Changed();
			if (studioChanged)
				studioChanged();
		};
		delete studioSide_->takeWidget();
		studioSide_->setWidget(panel);
	}
	/* the studio's angle buttons (rebuilt with the template), the one the camera is at checked; the rows named by role */
	void FillStudio()
	{
		obs_source_t *src = sw_->InputSource(host());
		const int tmpl = src ? myobs::StudioTemplateOf(src) : -1;
		studioBar_->setVisible(tmpl >= 0);
		if (tmpl != studioTmpl_) {
			studioTmpl_ = tmpl;
			for (QPushButton *b : studioBtns_)
				b->deleteLater();
			studioBtns_.clear();
			for (int a = 0; tmpl >= 0 && a < myobs::StudioAngleCount(tmpl); a++) {
				auto *b = new QPushButton(i18n::TrCore(QString::fromStdString(myobs::StudioAngleName(tmpl, a))), studioBar_);
				b->setObjectName(QString("studioAngle%1").arg(a));
				b->setCheckable(true);
				b->setToolTip(TR("Layers", "The camera flies here (command: studio <input> %1 [cut|fast|medium|slow])").arg(a));
				connect(b, &QPushButton::clicked, this, [this, a]() {
					static const char *speeds[4] = {"cut", "fast", "medium", "slow"};
					myobs::Commands().Run("studio", {host() + 1, a, speeds[std::clamp(studioSpeed_->currentIndex(), 0, 3)]});
					FillStudio();
				});
				studioAngles_->addWidget(b);
				studioBtns_.push_back(b);
			}
		}
		if ((host() != sideFor_ || tmpl != sideTmpl_) && !sidePending_) {
			sidePending_ = true;
			QMetaObject::invokeMethod(this, [this]() { BuildStudioSide(); }, Qt::QueuedConnection);
		}
		const int at = src ? myobs::StudioAngleOf(src) : -1;
		for (int a = 0; a < (int)studioBtns_.size(); a++)
			studioBtns_[a]->setChecked(a == at);
		for (int s = 0; s < myobs::kMaxLayers; s++) {
			const QString role = tmpl >= 0 ? i18n::TrCore(QString::fromStdString(myobs::StudioSlotRole(tmpl, s))) : QString();
			rows_[s].pick->setText(role.isEmpty() ? QString::number(s + 1) : QString("%1 · %2").arg(s + 1).arg(role));
		}
	}
	QGridLayout *grid_ = nullptr;
	QCheckBox *baseOn_ = nullptr;
	QPushButton *baseUp_ = nullptr, *baseDown_ = nullptr, *baseKey_ = nullptr, *baseFace_ = nullptr;
	int placedLevel_ = -1;
	/* the rows top to bottom as drawn: slots 10..level+1, the input itself, slots level..1 */
	void PlaceRows(int level)
	{
		if (level == placedLevel_ || !grid_)
			return;
		placedLevel_ = level;
		auto put = [this](QWidget *w, int row, int col, int span = 1, Qt::Alignment a = {}) {
			grid_->removeWidget(w);
			grid_->addWidget(w, row, col, 1, span, a);
		};
		int row = 1;
		for (int s = myobs::kMaxLayers; s >= 0; s--) {
			if (s == level) {
				put(basePick_, row, 0);
				put(baseOn_, row, 1, 1, Qt::AlignCenter);
				put(baseName_, row, 2, 2);
				put(baseUp_, row, 4);
				put(baseDown_, row, 5);
				put(baseColor_, row, 6);
				put(baseKey_, row, 8);
				put(baseFace_, row, 9);
				row++;
			}
			if (s == 0)
				break;
			Row &r = rows_[s - 1];
			put(r.pick, row, 0);
			put(r.on, row, 1, 1, Qt::AlignCenter);
			put(r.input, row, 2);
			put(r.sound, row, 3, 1, Qt::AlignCenter);
			put(r.up, row, 4);
			put(r.down, row, 5);
			put(r.color, row, 6);
			put(r.badge, row, 7, 1, Qt::AlignCenter);
			put(r.key, row, 8);
			put(r.face, row, 9);
			row++;
		}
	}
	void MoveBase(int step)
	{
		if (myobs::IsBlank(sw_->InputSource(host())))
			return;
		Spec b = sw_->Base(host());
		const int to = std::clamp(b.level + step, 0, myobs::kMaxLayers);
		if (to == b.level)
			return;
		Snapshot();
		b.level = to;
		sw_->SetBase(host(), b);
		FillAll();
		Changed();
	}
	QLabel *selTitle_ = nullptr;
	QFormLayout *form_ = nullptr;
	QWidget *objBox_ = nullptr;
	QVBoxLayout *objLay_ = nullptr;
	std::vector<QWidget *> flatRows_;
	QLayout *flipsRow_ = nullptr;
	int objFor_ = -100, objHost_ = -1, objTmpl_ = -2;
	QDoubleSpinBox *x_ = nullptr, *y_ = nullptr, *w_ = nullptr, *h_ = nullptr, *rot_ = nullptr;
	QDoubleSpinBox *cropL_ = nullptr, *cropT_ = nullptr, *cropR_ = nullptr, *cropB_ = nullptr, *opacity_ = nullptr;
	QCheckBox *lock_ = nullptr;
	QPushButton *flipH_ = nullptr, *flipV_ = nullptr, *basePick_ = nullptr, *baseColor_ = nullptr;
	QLabel *baseName_ = nullptr;
	QComboBox *trans_ = nullptr;
	QSpinBox *ms_ = nullptr;
	std::vector<Specs> undo_, redo_;
	QTimer burst_;
	bool filling_ = false;
	QString hostsSig_, stateSig_;
};

/* ---- project file: the layers of an input (inputs by position in the saved list) ---- */

inline QJsonArray ToJson(myobs::Switcher *sw, int index)
{
	QJsonArray arr;
	for (int s = 0; s < myobs::kMaxLayers; s++) {
		const Spec sp = sw->Layer(index, s);
		if (!sp.input)
			continue;
		int at = -1;
		for (int i = 0; i < sw->InputCount(); i++)
			if (sw->InputSource(i) == sp.input)
				at = i;
		QJsonObject o;
		o["slot"] = s;
		o["input"] = at;
		o["visible"] = sp.visible;
		o["x"] = sp.x;
		o["y"] = sp.y;
		o["scaleX"] = sp.scaleX;
		o["scaleY"] = sp.scaleY;
		o["rotation"] = sp.rotation;
		o["crop"] = QJsonArray{sp.cropL, sp.cropT, sp.cropR, sp.cropB};
		o["opacity"] = sp.opacity;
		o["sound"] = sp.sound;
		o["transition"] = (int)sp.transition;
		o["ms"] = (int)sp.ms;
		if (sw->HasLayerGrade(index, s)) /* the layer's own colour (this layer only) */
			o["grade"] = QJsonDocument::fromJson(QByteArray::fromStdString(myobs::GradeToJson(sw->LayerGrade(index, s)))).object();
		arr.append(o);
	}
	const Spec b = sw->Base(index); /* the base picture's transform */
	if (!b.IsIdentityTransform() || b.opacity < 0.999f || b.level > 0) {
		QJsonObject o;
		o["base"] = true;
		o["level"] = b.level; /* layer slots under the input's own picture */
		o["x"] = b.x;
		o["y"] = b.y;
		o["scaleX"] = b.scaleX;
		o["scaleY"] = b.scaleY;
		o["rotation"] = b.rotation;
		o["crop"] = QJsonArray{b.cropL, b.cropT, b.cropR, b.cropB};
		o["opacity"] = b.opacity;
		o["flipH"] = b.flipH;
		o["flipV"] = b.flipV;
		arr.append(o);
	}
	return arr;
}

/* sources: the saved list's inputs as restored (nullptr where one could not be made) */
inline void FromJson(myobs::Switcher *sw, int index, const QJsonArray &arr, const std::vector<obs_source_t *> &sources)
{
	for (const auto &v : arr) {
		const QJsonObject o = v.toObject();
		if (o["base"].toBool()) {
			Spec b;
			b.x = (float)o["x"].toDouble(-1);
			b.y = (float)o["y"].toDouble(-1);
			b.scaleX = (float)o["scaleX"].toDouble(1);
			b.scaleY = (float)o["scaleY"].toDouble(1);
			b.rotation = (float)o["rotation"].toDouble(0);
			const QJsonArray c = o["crop"].toArray();
			if (c.size() == 4) {
				b.cropL = c[0].toInt();
				b.cropT = c[1].toInt();
				b.cropR = c[2].toInt();
				b.cropB = c[3].toInt();
			}
			b.opacity = (float)o["opacity"].toDouble(1);
			b.flipH = o["flipH"].toBool();
			b.flipV = o["flipV"].toBool();
			b.level = std::clamp(o["level"].toInt(0), 0, myobs::kMaxLayers);
			sw->SetBase(index, b);
			continue;
		}
		const int slot = o["slot"].toInt(-1), at = o["input"].toInt(-1);
		if (slot < 0 || slot >= myobs::kMaxLayers || at < 0 || at >= (int)sources.size() || !sources[at])
			continue;
		Spec sp;
		sp.input = sources[at];
		sp.visible = o["visible"].toBool(true);
		sp.x = (float)o["x"].toDouble(-1);
		sp.y = (float)o["y"].toDouble(-1);
		sp.scaleX = (float)o["scaleX"].toDouble(1);
		sp.scaleY = (float)o["scaleY"].toDouble(1);
		sp.rotation = (float)o["rotation"].toDouble(0);
		const QJsonArray c = o["crop"].toArray();
		if (c.size() == 4) {
			sp.cropL = c[0].toInt();
			sp.cropT = c[1].toInt();
			sp.cropR = c[2].toInt();
			sp.cropB = c[3].toInt();
		}
		sp.opacity = (float)o["opacity"].toDouble(1);
		sp.sound = o["sound"].toBool(true);
		sp.transition = (Spec::Transition)std::clamp(o["transition"].toInt(1), 0, 1);
		sp.ms = (uint32_t)std::max(0, o["ms"].toInt(300));
		if (!sw->SetLayer(index, slot, sp))
			blog(LOG_WARNING, "[MyOBS Layers] layer %d of input %d not restored (recursion or no input)", slot + 1, index + 1);
		else if (o["grade"].isObject())
			sw->SetLayerGrade(index, slot, myobs::GradeFromJson(QJsonDocument(o["grade"].toObject()).toJson(QJsonDocument::Compact).toStdString()));
	}
}

/* command «layer» (core/commands.hpp): layer <input> <1–10> [on|off|toggle|set <input>|clear] */
inline void RegisterCommands(myobs::Switcher *sw, std::function<int(const myobs::CommandArgs &, size_t)> findInput,
			     std::function<void()> saved)
{
	myobs::Commands().Register("layer", [sw, findInput, saved](const myobs::CommandArgs &a) {
		const int i = findInput(a, 0);
		const int slot = myobs::ArgInt(a, 1, 0) - 1;
		if (i < 0 || slot < 0 || slot >= myobs::kMaxLayers)
			return false;
		const QString what = QString::fromStdString(myobs::ArgText(a, 2, "toggle")).toLower();
		bool ok = false;
		if (what == "set") {
			const int l = findInput(a, 3);
			if (l < 0)
				return false;
			Spec s = sw->Layer(i, slot);
			if (!s.input)
				s = Spec();
			s.input = sw->InputSource(l);
			ok = sw->SetLayer(i, slot, s);
		} else if (what == "clear") {
			sw->ClearLayer(i, slot);
			ok = true;
		} else if (what == "on" || what == "1" || what == "true") {
			ok = sw->SetLayerVisible(i, slot, true);
		} else if (what == "off" || what == "0" || what == "false") {
			ok = sw->SetLayerVisible(i, slot, false);
		} else if (what == "toggle") {
			ok = sw->ToggleLayer(i, slot);
		}
		if (ok && saved)
			saved();
		return ok;
	});
}

} // namespace layersui
