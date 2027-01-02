/* «Кей» window: Chroma Key / Luma Key of an input (core/keyer.hpp) with garbage and holdout masks.
 *
 * Left: the input's picture (Картинка = as it comes into the key, Матт = white stays / black goes, Наложение =
 * the result over a checkerboard), zoom (wheel) and pan (middle button, Space + drag, right drag), the
 * eyedropper (click or a rectangle: the average colour of the background) and the masks drawn right on the
 * picture. Right: knobs (knobui::Knob: drag, Shift finer, double click resets, a click on the number types it),
 * presets, copy / paste, the masks list.
 *
 * Mask editing (as in the operator's RM Mapper): «+ Garbage» / «+ Holdout» then click point after point (drag
 * while placing = a Bezier point with handles), click the first point or Enter to close. Drag a point or a
 * handle (Alt: the two handles apart), click a line to add a point there (the shape is kept), double click a
 * point - Bezier / straight, right click or Delete - remove it, points snap to the frame's edges (Ctrl: no
 * snap), Shift - finer. Ctrl+Z / Ctrl+Y undo every change of the key.
 *
 * «Метки ИИ» (AI marks): click an object on the picture - Segment Anything (core/aisegment.hpp) finds its mask once
 * (a still camera) and the key keeps it (green) or removes it (red) in every frame; Ctrl+click - remove, Shift+click -
 * one more point of the selected object, Alt+click - «not this» for it, right click on a mark - delete it.
 *
 * The picture comes from the engine (KeyGrab, ~15 fps, read back a frame later): never a native display. */
#pragma once

#include "i18n.hpp"
#include "knob.hpp"

#include <obs.hpp>
#include <graphics/graphics.h>
#include <graphics/vec4.h>

#include "commands.hpp"
#include "keyer.hpp"
#include "aimatte.hpp"
#include "aisegment.hpp"
#include "switcher.hpp"

#include <thread>

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QElapsedTimer>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <mutex>
#include <vector>

namespace keyui {

/* ---- copy / paste of a key (all inputs) ---- */

inline myobs::Key &Clip()
{
	static myobs::Key k;
	return k;
}
inline bool &HasClip()
{
	static bool has = false;
	return has;
}

/* user presets (all projects): name -> key JSON (masks are not part of a preset) */
inline QJsonObject UserPresets()
{
	return QJsonDocument::fromJson(QSettings().value("key/presets").toByteArray()).object();
}
inline void SaveUserPresets(const QJsonObject &o)
{
	QSettings().setValue("key/presets", QJsonDocument(o).toJson(QJsonDocument::Compact));
}

/* ---- the picture: the input as it comes into the key and the view (matte or result) ---- */

class KeyGrab : public QObject {
public:
	explicit KeyGrab(QObject *parent) : QObject(parent) { obs_add_main_rendered_callback(Rendered, this); }
	~KeyGrab() override
	{
		obs_remove_main_rendered_callback(Rendered, this);
		obs_enter_graphics();
		for (int i = 0; i < 2; i++) {
			if (tr_[i])
				gs_texrender_destroy(tr_[i]);
			for (int k = 0; k < 2; k++)
				if (stage_[i][k])
					gs_stagesurface_destroy(stage_[i][k]);
		}
		obs_leave_graphics();
	}

	/* UI thread; nullptr = nothing (the window is closed) */
	void SetSource(obs_source_t *source)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		weak_ = OBSGetWeakRef(source);
		ready_[0] = ready_[1] = false;
	}
	void SetView(myobs::KeyView v)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		view_ = v;
	}
	/* the window shows the source picture itself (view «Picture», the overlay of a key that is off): it is
	 * read every frame; otherwise a few times a second (for the eyedropper) */
	void SetSourceShown(bool on)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		sourceShown_ = on;
	}

	/* UI thread: the source picture and the view, premultiplied RGBA */
	std::function<void(const QImage &, const QImage &)> onFrame;

private:
	static void Rendered(void *param) { static_cast<KeyGrab *>(param)->Render(); }

	/* Every engine frame, as smooth as the other monitors: the pictures are drawn and copied to a staging
	 * surface, and the one staged a frame earlier is read (two surfaces each, taking turns: reading never
	 * waits for the GPU). A new picture goes to the window only when it has taken the last one. */
	void Render()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		frame_++;
		const int cur = (int)(frame_ & 1), prev = cur ^ 1;
		const bool wantSrc = sourceShown_ || frame_ % 6 == 0;
		if (!pending_.load() && ready_[prev]) {
			QImage imgs[2];
			for (int i = 0; i < 2; i++) {
				if (i == 0 && !srcStaged_[prev]) {
					imgs[0] = lastSrc_;
					continue;
				}
				uint8_t *data = nullptr;
				uint32_t linesize = 0;
				gs_stagesurf_t *st = stage_[i][prev];
				if (st && gs_stagesurface_map(st, &data, &linesize)) {
					imgs[i] = QImage(data, (int)gs_stagesurface_get_width(st), (int)gs_stagesurface_get_height(st), (int)linesize,
							 QImage::Format_RGBA8888_Premultiplied)
							  .copy();
					gs_stagesurface_unmap(st);
				}
			}
			if (srcStaged_[prev])
				lastSrc_ = imgs[0];
			ready_[prev] = false;
			if (!imgs[0].isNull() || !imgs[1].isNull()) {
				pending_ = true;
				QPointer<KeyGrab> self(this);
				QMetaObject::invokeMethod(
					this,
					[self, a = imgs[0], b = imgs[1]]() {
						if (!self)
							return;
						self->pending_ = false;
						if (self->onFrame && !a.isNull())
							self->onFrame(a, b);
					},
					Qt::QueuedConnection);
			}
		}
		ready_[cur] = false;
		OBSSource source = OBSGetStrongRef(weak_);
		if (!source)
			return;
		const uint32_t sw = obs_source_get_width(source), sh = obs_source_get_height(source);
		if (!sw || !sh)
			return;
		const double scale = std::min(1.0, 720.0 / std::max(sw, sh));
		const uint32_t w = std::max(16u, (uint32_t)std::lround(sw * scale)), h = std::max(16u, (uint32_t)std::lround(sh * scale));
		const myobs::KeyView views[2] = {myobs::KeyView::Source, view_};
		for (int i = 0; i < 2; i++) {
			if (i == 0 && !wantSrc)
				continue;
			if (!tr_[i])
				tr_[i] = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
			gs_stagesurf_t *&st = stage_[i][cur];
			if (st && (gs_stagesurface_get_width(st) != w || gs_stagesurface_get_height(st) != h)) {
				gs_stagesurface_destroy(st);
				st = nullptr;
			}
			if (!st)
				st = gs_stagesurface_create(w, h, GS_RGBA);
			gs_texrender_reset(tr_[i]);
			if (!st || !gs_texrender_begin(tr_[i], w, h))
				return;
			vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			myobs::DrawKeyView(source, views[i], w, h);
			gs_texrender_end(tr_[i]);
			gs_stage_texture(st, gs_texrender_get_texture(tr_[i]));
		}
		srcStaged_[cur] = wantSrc;
		ready_[cur] = true;
	}

	std::mutex mutex_;
	OBSWeakSource weak_;
	myobs::KeyView view_ = myobs::KeyView::Result;
	bool sourceShown_ = false;
	uint64_t frame_ = 0;
	bool ready_[2] = {};     // slot staged and not read yet
	bool srcStaged_[2] = {}; // the source picture was staged in that slot
	QImage lastSrc_;         // the last source picture read (between its reads)
	std::atomic<bool> pending_{false};
	gs_texrender_t *tr_[2] = {};
	gs_stagesurf_t *stage_[2][2] = {};
};

/* ---- the canvas: picture, zoom / pan, eyedropper, masks ---- */

class KeyCanvas : public QWidget {
public:
	enum class Mode { Source = 0, Matte = 1, Overlay = 2 };

	explicit KeyCanvas(QWidget *parent) : QWidget(parent)
	{
		setObjectName("keyCanvas");
		setMinimumSize(480, 300);
		setMouseTracking(true);
		setFocusPolicy(Qt::StrongFocus);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	}

	std::function<void()> begin;                                   /* before a mask edit (undo) */
	std::function<void(const std::vector<myobs::KeyMask> &)> changed; /* masks changed */
	std::function<void()> selection;                               /* another mask / point selected */
	std::function<void(float, float, float)> picked;               /* eyedropper: sRGB 0..1 */
	std::function<void()> pickDone;                                /* the eyedropper ended */

	void SetImages(const QImage &src, const QImage &view)
	{
		src_ = src;
		view_ = view;
		frames_++;
		update();
	}
	uint64_t Frames() const { return frames_; } /* pictures that came from the engine (the demo waits for them) */
	const QImage &SourceImage() const { return src_; }
	const QImage &ViewImage() const { return view_; }
	void SetMode(Mode m, bool composite)
	{
		mode_ = m;
		composite_ = composite;
		update();
	}
	void SetMasks(const std::vector<myobs::KeyMask> &m)
	{
		masks_ = m;
		if (selMask_ >= (int)masks_.size())
			selMask_ = -1;
		if (selMask_ < 0 || selPoint_ >= (int)masks_[(size_t)selMask_].points.size())
			selPoint_ = -1;
		if (selMask_ < 0)
			drawing_ = false;
		update();
	}
	const std::vector<myobs::KeyMask> &Masks() const { return masks_; }
	int SelectedMask() const { return selMask_; }
	int SelectedPoint() const { return selPoint_; }
	bool Drawing() const { return drawing_; }
	void SelectMask(int i)
	{
		if (i != selMask_)
			drawing_ = false;
		selMask_ = i >= 0 && i < (int)masks_.size() ? i : -1;
		selPoint_ = -1;
		update();
	}
	void SelectPoint(int i)
	{
		selPoint_ = selMask_ >= 0 && i >= 0 && i < (int)masks_[(size_t)selMask_].points.size() ? i : -1;
		update();
	}
	void SetPicking(bool on)
	{
		picking_ = on;
		setCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
		update();
	}
	bool Picking() const { return picking_; }

	/* ---- «Метки ИИ»: clicks mark objects for the network (the window finds their masks) ---- */
	std::function<void(float, float, Qt::KeyboardModifiers)> marked; /* a click on the picture (0..1) */
	std::function<void(int, int)> markRemoved;                        /* right click on a mark: object, mark */
	void SetMarking(bool on)
	{
		marking_ = on;
		if (on)
			picking_ = false;
		setCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
		update();
	}
	bool Marking() const { return marking_; }
	void SetObjects(const std::vector<myobs::KeyObject> &objects, int selected)
	{
		bool same = objects.size() == objects_.size();
		for (size_t i = 0; same && i < objects.size(); i++)
			same = objects[i].enabled == objects_[i].enabled && objects[i].remove == objects_[i].remove && objects[i].mask == objects_[i].mask;
		objects_ = objects;
		selObject_ = selected;
		if (!same)
			tint_ = ObjectTint(objects_);
		update();
	}
	/* the masks of the objects as one picture: green kept, red removed */
	static QImage ObjectTint(const std::vector<myobs::KeyObject> &objects)
	{
		uint32_t w = 0, h = 0;
		for (const auto &o : objects)
			if (o.maskW * o.maskH > w * h) {
				w = o.maskW;
				h = o.maskH;
			}
		if (!myobs::KeyHasObjects(objects) || !w || !h)
			return QImage();
		std::vector<float> keep, rem;
		myobs::RasterKeyObjects(objects, (int)w, (int)h, keep, rem);
		QImage img((int)w, (int)h, QImage::Format_ARGB32_Premultiplied);
		for (uint32_t y = 0; y < h; y++) {
			auto *row = reinterpret_cast<QRgb *>(img.scanLine((int)y));
			for (uint32_t x = 0; x < w; x++) {
				const size_t i = (size_t)y * w + x;
				const float r = rem.empty() ? 0.0f : rem[i], k = keep.empty() ? 0.0f : keep[i] * (1.0f - r);
				const float a = std::clamp(0.45f * (k + r), 0.0f, 1.0f);
				row[x] = qRgba((int)(255 * r * 0.45f), (int)(208 * k * 0.45f), (int)(122 * k * 0.45f), (int)(255 * a));
			}
		}
		return img;
	}

	/* a new mask: the next clicks place its points */
	void StartMask(myobs::MaskKind kind, const QString &name)
	{
		if (begin)
			begin();
		myobs::KeyMask m;
		m.kind = kind;
		m.name = name.toStdString();
		masks_.push_back(m);
		selMask_ = (int)masks_.size() - 1;
		selPoint_ = -1;
		drawing_ = true;
		SetPicking(false);
		Emit();
		if (selection)
			selection();
		setFocus();
	}
	void FinishMask()
	{
		if (!drawing_)
			return;
		drawing_ = false;
		update();
		if (selection)
			selection();
	}
	/* the selected point: Bezier (handles from its neighbours when it has none) or straight */
	void SetPointCurve(bool curve)
	{
		if (selMask_ < 0 || selPoint_ < 0)
			return;
		if (begin)
			begin();
		ToggleCurve(selMask_, selPoint_, curve);
		Emit();
	}
	void DeletePoint()
	{
		if (selMask_ < 0 || selPoint_ < 0)
			return;
		if (begin)
			begin();
		auto &pts = masks_[(size_t)selMask_].points;
		pts.erase(pts.begin() + selPoint_);
		selPoint_ = pts.empty() ? -1 : std::min(selPoint_, (int)pts.size() - 1);
		Emit();
		if (selection)
			selection();
	}
	void Fit()
	{
		zoom_ = 1.0;
		pan_ = QPointF();
		update();
	}
	void SetZoom(double z)
	{
		zoom_ = std::clamp(z, 0.25, 32.0);
		update();
	}
	double Zoom() const { return zoom_; }
	std::function<void()> zoomed;

	/* eyedropper over a frame rectangle (0..1): the average colour of the source picture */
	bool PickRect(QRectF n)
	{
		if (src_.isNull())
			return false;
		n = n.normalized();
		const int w = src_.width(), h = src_.height();
		int x0 = std::clamp((int)std::floor(n.left() * w), 0, w - 1), y0 = std::clamp((int)std::floor(n.top() * h), 0, h - 1);
		int x1 = std::clamp((int)std::ceil(n.right() * w), x0 + 1, w), y1 = std::clamp((int)std::ceil(n.bottom() * h), y0 + 1, h);
		if (x1 - x0 < 5) { /* a click: 5 x 5 around it */
			const int c = (x0 + x1) / 2;
			x0 = std::max(0, c - 2);
			x1 = std::min(w, c + 3);
		}
		if (y1 - y0 < 5) {
			const int c = (y0 + y1) / 2;
			y0 = std::max(0, c - 2);
			y1 = std::min(h, c + 3);
		}
		double sum[3] = {0, 0, 0}, n2 = 0;
		for (int y = y0; y < y1; y++) {
			const uchar *row = src_.constScanLine(y);
			for (int x = x0; x < x1; x++) {
				const uchar *p = row + x * 4;
				if (p[3] < 8)
					continue;
				for (int c = 0; c < 3; c++)
					sum[c] += p[c] / (double)p[3];
				n2++;
			}
		}
		if (n2 <= 0)
			return false;
		if (picked)
			picked((float)std::clamp(sum[0] / n2, 0.0, 1.0), (float)std::clamp(sum[1] / n2, 0.0, 1.0), (float)std::clamp(sum[2] / n2, 0.0, 1.0));
		return true;
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.fillRect(rect(), QColor("#0d0f12"));
		const QRectF pic = Pic();
		p.save();
		p.setClipRect(pic.intersected(QRectF(rect())));
		const QImage &img = mode_ == Mode::Source ? src_ : view_;
		if (mode_ == Mode::Overlay) {
			const int cell = 12;
			for (int y = (int)pic.top(), row = 0; y < pic.bottom(); y += cell, row++)
				for (int x = (int)pic.left(), col = 0; x < pic.right(); x += cell, col++)
					p.fillRect(QRect(x, y, cell, cell), ((row + col) & 1) ? QColor("#5d6168") : QColor("#3c3f45"));
		}
		p.setRenderHint(QPainter::SmoothPixmapTransform, zoom_ < 3.0);
		if (mode_ == Mode::Overlay && composite_ && !src_.isNull() && !view_.isNull()) {
			/* key off: the source with the matte as its alpha (what it will look like) */
			p.drawImage(pic, Composite());
		} else if (!img.isNull()) {
			p.drawImage(pic, img);
		} else {
			p.setPen(QColor("#8a8f97"));
			p.drawText(rect(), Qt::AlignCenter, TR("Key", "No picture yet"));
		}
		if (marking_)
			DrawObjects(p, pic);
		p.restore();
		p.setPen(QPen(QColor("#2c3036"), 1));
		p.setBrush(Qt::NoBrush);
		p.drawRect(pic);
		p.setRenderHint(QPainter::Antialiasing, true);
		for (int i = 0; i < (int)masks_.size(); i++)
			DrawMask(p, i);
		if (pickDrag_) {
			p.setPen(QPen(Qt::white, 1, Qt::DashLine));
			p.setBrush(Qt::NoBrush);
			p.drawRect(QRectF(pressW_, lastW_).normalized());
		}
		if (drawing_ && selMask_ >= 0 && !masks_[(size_t)selMask_].points.empty() && underMouse() && drag_ == Drag::None) {
			const auto &pt = masks_[(size_t)selMask_].points.back();
			p.setPen(QPen(QColor(255, 255, 255, 160), 1, Qt::DashLine));
			p.drawLine(ToW(pt.x, pt.y), mapFromGlobal(QCursor::pos()));
		}
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		setFocus();
		const QPointF w = e->position();
		pressW_ = lastW_ = w;
		moved_ = false;
		if (e->button() == Qt::MiddleButton || (e->button() == Qt::LeftButton && space_)) {
			drag_ = Drag::Pan;
			return;
		}
		if (marking_ && e->button() == Qt::LeftButton) { /* «Метки ИИ»: a mark */
			const QPointF n = ToN(w);
			if (n.x() >= 0.0 && n.x() <= 1.0 && n.y() >= 0.0 && n.y() <= 1.0 && marked)
				marked((float)n.x(), (float)n.y(), e->modifiers());
			return;
		}
		if (marking_ && e->button() == Qt::RightButton) {
			int o, k;
			if (HitMark(w, o, k)) {
				if (markRemoved)
					markRemoved(o, k);
				return;
			}
		}
		if (picking_ && e->button() == Qt::LeftButton) {
			pickDrag_ = true;
			drag_ = Drag::Pick;
			return;
		}
		if (e->button() == Qt::RightButton) {
			int m, pt;
			if (HitPoint(w, m, pt)) {
				selMask_ = m;
				selPoint_ = pt;
				DeletePoint();
				return;
			}
			drag_ = Drag::Pan;
			return;
		}
		if (e->button() != Qt::LeftButton)
			return;
		/* handles of the selected point / mask first, then points, then lines */
		int hm, hp;
		bool hout;
		if (HitHandle(w, hm, hp, hout)) {
			Begin();
			selPoint_ = hp;
			drag_ = hout ? Drag::HandleOut : Drag::HandleIn;
			return;
		}
		int m, pt;
		if (HitPoint(w, m, pt)) {
			if (drawing_ && m == selMask_ && pt == 0 && masks_[(size_t)m].points.size() >= 3) {
				FinishMask(); /* the first point clicked: the outline is closed */
				return;
			}
			if (m != selMask_)
				drawing_ = false;
			selMask_ = m;
			selPoint_ = pt;
			Begin();
			if (e->modifiers() & Qt::AltModifier) { /* pull new handles out of the point */
				masks_[(size_t)m].points[(size_t)pt].curve = true;
				drag_ = Drag::NewHandle;
			} else {
				drag_ = Drag::Point;
				startPt_ = masks_[(size_t)m].points[(size_t)pt];
			}
			if (selection)
				selection();
			update();
			return;
		}
		if (drawing_ && selMask_ >= 0) { /* the next point of the new mask (drag: its handles) */
			Begin();
			myobs::KeyPoint q;
			const QPointF n = Snap(ToN(w), e->modifiers());
			q.x = (float)n.x();
			q.y = (float)n.y();
			masks_[(size_t)selMask_].points.push_back(q);
			selPoint_ = (int)masks_[(size_t)selMask_].points.size() - 1;
			drag_ = Drag::NewHandle;
			Emit();
			if (selection)
				selection();
			return;
		}
		int sm, seg;
		float t;
		if (HitSegment(w, sm, seg, t)) { /* a point on the line, the shape kept */
			Begin();
			selMask_ = sm;
			selPoint_ = Insert(sm, seg, t);
			drag_ = Drag::Point;
			startPt_ = masks_[(size_t)sm].points[(size_t)selPoint_];
			Emit();
			if (selection)
				selection();
			return;
		}
		/* inside an outline: that mask; elsewhere nothing selected */
		int inside = -1;
		const QPointF n = ToN(w);
		for (int i = (int)masks_.size() - 1; i >= 0 && inside < 0; i--)
			if (Path(i, false).contains(w) || (masks_[(size_t)i].points.size() >= 3 && Contains(i, n)))
				inside = i;
		if (inside != selMask_ || selPoint_ >= 0) {
			selMask_ = inside;
			selPoint_ = -1;
			if (selection)
				selection();
		}
		drag_ = Drag::Pan; /* an empty place: drag pans */
		update();
	}

	void mouseMoveEvent(QMouseEvent *e) override
	{
		const QPointF w = e->position();
		const QPointF d = w - lastW_;
		if ((w - pressW_).manhattanLength() > 3)
			moved_ = true;
		const bool fine = e->modifiers() & Qt::ShiftModifier;
		switch (drag_) {
		case Drag::Pan:
			pan_ += d;
			update();
			break;
		case Drag::Pick:
			lastW_ = w;
			update();
			return;
		case Drag::Point: {
			auto &q = masks_[(size_t)selMask_].points[(size_t)selPoint_];
			const QPointF start = ToW(startPt_.x, startPt_.y);
			QPointF target = start + (w - pressW_) * (fine ? 0.25 : 1.0);
			const QPointF n = Snap(ToN(target), e->modifiers());
			q.x = (float)n.x();
			q.y = (float)n.y();
			Emit();
			break;
		}
		case Drag::HandleIn:
		case Drag::HandleOut:
		case Drag::NewHandle: {
			auto &q = masks_[(size_t)selMask_].points[(size_t)selPoint_];
			const QPointF n = ToN(w);
			float hx = (float)(n.x() - q.x), hy = (float)(n.y() - q.y);
			if (fine) { /* finer: the handle moves a quarter of the mouse */
				const QPointF prev = drag_ == Drag::HandleIn ? QPointF(q.inX, q.inY) : QPointF(q.outX, q.outY);
				const QPointF dn = (ToN(w) - ToN(lastW_)) * 0.25;
				hx = (float)(prev.x() + dn.x());
				hy = (float)(prev.y() + dn.y());
			}
			if (drag_ == Drag::NewHandle && (w - pressW_).manhattanLength() < 4)
				break;
			q.curve = true;
			const bool apart = e->modifiers() & Qt::AltModifier && drag_ != Drag::NewHandle;
			if (drag_ == Drag::HandleIn) {
				q.inX = hx;
				q.inY = hy;
				if (!apart)
					Mirror(q.inX, q.inY, q.outX, q.outY);
			} else {
				q.outX = hx;
				q.outY = hy;
				if (!apart || drag_ == Drag::NewHandle) {
					if (drag_ == Drag::NewHandle) {
						q.inX = -hx;
						q.inY = -hy;
					} else {
						Mirror(q.outX, q.outY, q.inX, q.inY);
					}
				}
			}
			Emit();
			break;
		}
		case Drag::None: {
			int m, pt, s;
			bool out;
			float t;
			if (picking_ || marking_)
				setCursor(Qt::CrossCursor);
			else if (HitHandle(w, m, pt, out) || HitPoint(w, m, pt))
				setCursor(Qt::SizeAllCursor);
			else if (!drawing_ && HitSegment(w, m, s, t))
				setCursor(Qt::PointingHandCursor);
			else
				setCursor(drawing_ ? Qt::CrossCursor : Qt::ArrowCursor);
			if (drawing_)
				update();
			break;
		}
		}
		lastW_ = w;
	}

	void mouseReleaseEvent(QMouseEvent *) override
	{
		if (drag_ == Drag::Pick) {
			pickDrag_ = false;
			const QRectF r(ToN(pressW_), ToN(lastW_));
			PickRect(moved_ ? r : QRectF(ToN(pressW_), QSizeF(0, 0)));
			SetPicking(false);
			if (pickDone)
				pickDone();
		}
		drag_ = Drag::None;
		update();
	}

	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		int m, pt;
		if (!picking_ && HitPoint(e->position(), m, pt)) {
			selMask_ = m;
			selPoint_ = pt;
			if (begin)
				begin();
			ToggleCurve(m, pt, !masks_[(size_t)m].points[(size_t)pt].curve);
			Emit();
			if (selection)
				selection();
			return;
		}
		if (drawing_) {
			FinishMask();
			return;
		}
		QWidget::mouseDoubleClickEvent(e);
	}

	void wheelEvent(QWheelEvent *e) override
	{
		const QPointF at = e->position();
		const QPointF before = ToN(at);
		const double steps = e->angleDelta().y() / 120.0;
		zoom_ = std::clamp(zoom_ * std::pow(1.15, steps), 0.25, 32.0);
		pan_ += at - ToW((float)before.x(), (float)before.y());
		update();
		if (zoomed)
			zoomed();
	}

	void keyPressEvent(QKeyEvent *e) override
	{
		if (e->key() == Qt::Key_Space && !e->isAutoRepeat()) {
			space_ = true;
			setCursor(Qt::OpenHandCursor);
			return;
		}
		if (e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) {
			DeletePoint();
			return;
		}
		if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter || e->key() == Qt::Key_Escape) {
			if (picking_) {
				SetPicking(false);
				if (pickDone)
					pickDone();
				return;
			}
			if (drawing_) {
				FinishMask();
				return;
			}
		}
		QWidget::keyPressEvent(e);
	}
	void keyReleaseEvent(QKeyEvent *e) override
	{
		if (e->key() == Qt::Key_Space && !e->isAutoRepeat()) {
			space_ = false;
			setCursor(picking_ ? Qt::CrossCursor : Qt::ArrowCursor);
			return;
		}
		QWidget::keyReleaseEvent(e);
	}

private:
	enum class Drag { None, Pan, Pick, Point, HandleIn, HandleOut, NewHandle };

	QSizeF PicSize() const
	{
		const QImage &i = !src_.isNull() ? src_ : view_;
		return i.isNull() ? QSizeF(16, 9) : QSizeF(i.size());
	}
	QRectF Pic() const
	{
		const QRectF area = QRectF(rect()).adjusted(6, 6, -6, -6);
		QSizeF s = PicSize();
		s.scale(area.size(), Qt::KeepAspectRatio);
		s *= zoom_;
		const QPointF c = area.center() + pan_;
		return QRectF(c.x() - s.width() / 2, c.y() - s.height() / 2, s.width(), s.height());
	}
	QPointF ToW(float x, float y) const
	{
		const QRectF r = Pic();
		return QPointF(r.left() + x * r.width(), r.top() + y * r.height());
	}
	QPointF ToN(QPointF w) const
	{
		const QRectF r = Pic();
		return QPointF((w.x() - r.left()) / std::max(1.0, r.width()), (w.y() - r.top()) / std::max(1.0, r.height()));
	}
	/* points snap to the frame's edges (a garbage mask usually runs along them); Ctrl: no snapping */
	QPointF Snap(QPointF n, Qt::KeyboardModifiers mods) const
	{
		if (mods & Qt::ControlModifier)
			return n;
		const QRectF r = Pic();
		const double sx = 8.0 / std::max(1.0, r.width()), sy = 8.0 / std::max(1.0, r.height());
		for (double edge : {0.0, 1.0}) {
			if (std::fabs(n.x() - edge) < sx)
				n.setX(edge);
			if (std::fabs(n.y() - edge) < sy)
				n.setY(edge);
		}
		return n;
	}
	static void Mirror(float hx, float hy, float &ox, float &oy)
	{
		/* the other handle on the same line, its own length kept (a smooth point) */
		const float len = std::hypot(hx, hy), other = std::hypot(ox, oy);
		if (len < 1e-6f)
			return;
		const float l = other > 1e-6f ? other : len;
		ox = -hx / len * l;
		oy = -hy / len * l;
	}
	void Begin()
	{
		if (begin)
			begin();
	}
	void Emit()
	{
		update();
		if (changed)
			changed(masks_);
	}
	void ToggleCurve(int m, int i, bool curve)
	{
		auto &pts = masks_[(size_t)m].points;
		auto &q = pts[(size_t)i];
		q.curve = curve;
		if (curve && std::hypot(q.outX, q.outY) < 1e-5f && pts.size() >= 2) {
			const auto &prev = pts[(size_t)(i + pts.size() - 1) % pts.size()], &next = pts[(size_t)(i + 1) % pts.size()];
			q.outX = (next.x - prev.x) / 6.0f;
			q.outY = (next.y - prev.y) / 6.0f;
			q.inX = -q.outX;
			q.inY = -q.outY;
		}
	}
	/* de Casteljau: a point at t on segment seg, the outline unchanged; returns its index */
	int Insert(int m, int seg, float t)
	{
		auto &pts = masks_[(size_t)m].points;
		const int n = (int)pts.size();
		myobs::KeyPoint &a = pts[(size_t)seg];
		myobs::KeyPoint &b = pts[(size_t)(seg + 1) % n];
		myobs::KeyPoint q;
		if (!a.curve && !b.curve) {
			q.x = a.x + (b.x - a.x) * t;
			q.y = a.y + (b.y - a.y) * t;
		} else {
			const QPointF p0(a.x, a.y), p1 = p0 + (a.curve ? QPointF(a.outX, a.outY) : QPointF());
			const QPointF p3(b.x, b.y), p2 = p3 + (b.curve ? QPointF(b.inX, b.inY) : QPointF());
			auto lerp = [t](QPointF u, QPointF v) { return u + (v - u) * t; };
			const QPointF q0 = lerp(p0, p1), q1 = lerp(p1, p2), q2 = lerp(p2, p3);
			const QPointF r0 = lerp(q0, q1), r1 = lerp(q1, q2), s = lerp(r0, r1);
			if (a.curve) {
				a.outX = (float)(q0.x() - p0.x());
				a.outY = (float)(q0.y() - p0.y());
			}
			if (b.curve) {
				b.inX = (float)(q2.x() - p3.x());
				b.inY = (float)(q2.y() - p3.y());
			}
			q.x = (float)s.x();
			q.y = (float)s.y();
			q.inX = (float)(r0.x() - s.x());
			q.inY = (float)(r0.y() - s.y());
			q.outX = (float)(r1.x() - s.x());
			q.outY = (float)(r1.y() - s.y());
			q.curve = true;
		}
		pts.insert(pts.begin() + seg + 1, q);
		return seg + 1;
	}
	QPainterPath Path(int m, bool open) const
	{
		QPainterPath path;
		const auto &pts = masks_[(size_t)m].points;
		const int n = (int)pts.size();
		if (n == 0)
			return path;
		path.moveTo(ToW(pts[0].x, pts[0].y));
		const int segs = open ? n - 1 : n;
		for (int i = 0; i < segs; i++) {
			const auto &a = pts[(size_t)i], &b = pts[(size_t)(i + 1) % n];
			if (!a.curve && !b.curve)
				path.lineTo(ToW(b.x, b.y));
			else
				path.cubicTo(ToW(a.x + (a.curve ? a.outX : 0), a.y + (a.curve ? a.outY : 0)), ToW(b.x + (b.curve ? b.inX : 0), b.y + (b.curve ? b.inY : 0)),
					     ToW(b.x, b.y));
		}
		if (!open)
			path.closeSubpath();
		return path;
	}
	bool Contains(int m, QPointF n) const
	{
		const auto poly = myobs::KeyMaskOutline(masks_[(size_t)m], 1000, 1000, 1.0f);
		bool in = false;
		for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
			const double xi = poly[i].first / 1000, yi = poly[i].second / 1000, xj = poly[j].first / 1000, yj = poly[j].second / 1000;
			if ((yi > n.y()) != (yj > n.y()) && n.x() < (xj - xi) * (n.y() - yi) / (yj - yi) + xi)
				in = !in;
		}
		return in;
	}
	bool HitPoint(QPointF w, int &m, int &pt) const
	{
		double best = 8.0;
		m = pt = -1;
		for (int i = 0; i < (int)masks_.size(); i++)
			for (int k = 0; k < (int)masks_[(size_t)i].points.size(); k++) {
				const auto &q = masks_[(size_t)i].points[(size_t)k];
				const double d = QLineF(w, ToW(q.x, q.y)).length() - (i == selMask_ ? 1.0 : 0.0);
				if (d < best) {
					best = d;
					m = i;
					pt = k;
				}
			}
		return m >= 0;
	}
	/* handles are shown (and taken) for the curve points of the selected mask */
	bool HitHandle(QPointF w, int &m, int &pt, bool &out) const
	{
		m = pt = -1;
		if (selMask_ < 0)
			return false;
		double best = 7.0;
		const auto &pts = masks_[(size_t)selMask_].points;
		for (int k = 0; k < (int)pts.size(); k++) {
			const auto &q = pts[(size_t)k];
			if (!q.curve)
				continue;
			for (int o = 0; o < 2; o++) {
				const QPointF h = o ? ToW(q.x + q.outX, q.y + q.outY) : ToW(q.x + q.inX, q.y + q.inY);
				const double d = QLineF(w, h).length();
				if (d < best) {
					best = d;
					m = selMask_;
					pt = k;
					out = o == 1;
				}
			}
		}
		return m >= 0;
	}
	bool HitSegment(QPointF w, int &m, int &seg, float &t) const
	{
		double best = 6.0;
		m = seg = -1;
		for (int i = 0; i < (int)masks_.size(); i++) {
			const auto &pts = masks_[(size_t)i].points;
			const int n = (int)pts.size();
			if (n < 2 || (drawing_ && i == selMask_))
				continue;
			for (int s = 0; s < n; s++) {
				QPointF prev = ToW(pts[(size_t)s].x, pts[(size_t)s].y);
				for (int k = 1; k <= 32; k++) {
					float x, y;
					myobs::KeySegmentPoint(pts[(size_t)s], pts[(size_t)(s + 1) % n], k / 32.0f, x, y);
					const QPointF cur = ToW(x, y);
					/* distance to the small chord */
					const QPointF d = cur - prev;
					const double len2 = d.x() * d.x() + d.y() * d.y();
					double u = len2 > 0 ? ((w - prev).x() * d.x() + (w - prev).y() * d.y()) / len2 : 0.0;
					u = std::clamp(u, 0.0, 1.0);
					const double dist = QLineF(w, prev + d * u).length();
					if (dist < best) {
						best = dist;
						m = i;
						seg = s;
						t = std::clamp((k - 1 + (float)u) / 32.0f, 0.02f, 0.98f);
					}
					prev = cur;
				}
			}
		}
		return m >= 0;
	}
	QImage Composite() const
	{
		QImage out = src_.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
		const QImage matte = view_.scaled(out.size()).convertToFormat(QImage::Format_RGBA8888);
		for (int y = 0; y < out.height(); y++) {
			uchar *o = out.scanLine(y);
			const uchar *m = matte.constScanLine(y);
			for (int x = 0; x < out.width(); x++)
				for (int c = 0; c < 4; c++)
					o[x * 4 + c] = (uchar)(o[x * 4 + c] * m[x * 4] / 255);
		}
		return out;
	}
	void DrawMask(QPainter &p, int i)
	{
		const myobs::KeyMask &m = masks_[(size_t)i];
		if (m.points.empty())
			return;
		const bool sel = i == selMask_;
		const QColor col = !m.enabled ? QColor("#8a8f97") : m.kind == myobs::MaskKind::Holdout ? QColor("#3ad07a") : QColor("#ff5a4f");
		const bool open = sel && drawing_;
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(QColor(0, 0, 0, 170), sel ? 4 : 3));
		p.drawPath(Path(i, open));
		p.setPen(QPen(col, sel ? 2 : 1.4, m.enabled ? (m.invert ? Qt::DashLine : Qt::SolidLine) : Qt::DotLine));
		p.drawPath(Path(i, open));
		if (!sel)
			return;
		p.setRenderHint(QPainter::Antialiasing, false);
		for (int k = 0; k < (int)m.points.size(); k++) {
			const auto &q = m.points[(size_t)k];
			const QPointF c = ToW(q.x, q.y);
			if (q.curve) {
				for (const QPointF &h : {ToW(q.x + q.inX, q.y + q.inY), ToW(q.x + q.outX, q.y + q.outY)}) {
					p.setPen(QPen(QColor(255, 255, 255, 190), 1));
					p.drawLine(c, h);
					p.setPen(QPen(Qt::black, 1));
					p.setBrush(QColor("#f2c14e"));
					p.drawRect(QRectF(h.x() - 3.5, h.y() - 3.5, 7, 7));
				}
			}
			const double s = k == selPoint_ ? 10 : 8;
			p.setPen(QPen(Qt::black, 1));
			p.setBrush(k == selPoint_ ? QColor(Qt::white) : col);
			if (q.curve) { /* a Bezier point: a diamond, a straight one: a square */
				QPolygonF d;
				d << QPointF(c.x(), c.y() - s * 0.7) << QPointF(c.x() + s * 0.7, c.y()) << QPointF(c.x(), c.y() + s * 0.7) << QPointF(c.x() - s * 0.7, c.y());
				p.drawPolygon(d);
			} else {
				p.drawRect(QRectF(c.x() - s / 2, c.y() - s / 2, s, s));
			}
		}
		p.setRenderHint(QPainter::Antialiasing, true);
	}

	/* «Метки ИИ»: the objects' masks tinted over the picture and their marks */
	void DrawObjects(QPainter &p, const QRectF &pic)
	{
		if (!tint_.isNull())
			p.drawImage(pic, tint_);
		p.setRenderHint(QPainter::Antialiasing, true);
		for (int i = 0; i < (int)objects_.size(); i++) {
			const myobs::KeyObject &o = objects_[(size_t)i];
			const QColor col = !o.enabled ? QColor("#8a8f97") : o.remove ? QColor("#ff5a4f") : QColor("#3ad07a");
			const bool sel = i == selObject_;
			for (const myobs::KeyMark &m : o.marks) {
				const QPointF c = ToW(m.x, m.y);
				const double r = sel ? 7.0 : 5.5;
				p.setPen(QPen(sel ? QColor(Qt::white) : QColor(Qt::black), sel ? 2.0 : 1.2));
				p.setBrush(m.positive ? col : QColor(0, 0, 0, 160));
				p.drawEllipse(c, r, r);
				p.setPen(QPen(m.positive ? QColor(Qt::black) : col, 1.6));
				p.drawLine(QPointF(c.x() - r * 0.5, c.y()), QPointF(c.x() + r * 0.5, c.y()));
				if (m.positive && !o.remove)
					p.drawLine(QPointF(c.x(), c.y() - r * 0.5), QPointF(c.x(), c.y() + r * 0.5));
			}
		}
	}
	bool HitMark(QPointF w, int &object, int &mark) const
	{
		double best = 10.0;
		object = mark = -1;
		for (int i = 0; i < (int)objects_.size(); i++)
			for (int k = 0; k < (int)objects_[(size_t)i].marks.size(); k++) {
				const auto &m = objects_[(size_t)i].marks[(size_t)k];
				const double d = std::hypot(ToW(m.x, m.y).x() - w.x(), ToW(m.x, m.y).y() - w.y());
				if (d < best) {
					best = d;
					object = i;
					mark = k;
				}
			}
		return object >= 0;
	}
	std::vector<myobs::KeyObject> objects_;
	QImage tint_;
	int selObject_ = -1;
	bool marking_ = false;

	QImage src_, view_;
	Mode mode_ = Mode::Overlay;
	bool composite_ = false;
	std::vector<myobs::KeyMask> masks_;
	int selMask_ = -1, selPoint_ = -1;
	bool drawing_ = false, picking_ = false, pickDrag_ = false, space_ = false, moved_ = false;
	double zoom_ = 1.0;
	uint64_t frames_ = 0;
	QPointF pan_;
	Drag drag_ = Drag::None;
	QPointF pressW_, lastW_;
	myobs::KeyPoint startPt_;
};

/* ---- the window ---- */

class KeyWindow : public QDialog {
public:
	KeyWindow(myobs::Switcher *sw, std::function<void()> saved, QWidget *parent) : QDialog(parent), sw_(sw), saved_(std::move(saved))
	{
		setObjectName("keyWindow");
		/* every toggle of the window (view, eyedropper, screen colour, marks…) shows when it is on */
		setStyleSheet("QPushButton:checked { background: #f28c1e; color: #111; border: 1px solid #f28c1e; font-weight: bold; }");
		if (!Instance())
			Instance() = this;
		auto *root = new QVBoxLayout(this);

		/* top: input, on / off, mode, presets, copy / paste, reset, remove */
		auto *top = new QHBoxLayout();
		top->addWidget(new QLabel(TR("Key", "Input:"), this));
		input_ = new QComboBox(this);
		input_->setMinimumWidth(180);
		top->addWidget(input_, 1);
		enabled_ = new QPushButton(TR("Key", "Key on"), this);
		enabled_->setObjectName("keyOn");
		enabled_->setCheckable(true);
		enabled_->setToolTip(TR("Key", "Off: the input goes everywhere without the key (the settings stay); the window still shows the matte"));
		enabled_->setStyleSheet("QPushButton:checked { background: #2f7d46; color: white; border: 1px solid #3ea85c; }");
		top->addWidget(enabled_);
		modeChroma_ = new QPushButton(TR("Key", "Chroma Key"), this);
		modeLuma_ = new QPushButton(TR("Key", "Luma Key"), this);
		modeAi_ = new QPushButton(TR("Key", "AI: person"), this);
		modeAi_->setObjectName("keyModeAi");
		modeChroma_->setToolTip(TR("Key", "Remove a coloured background (green / blue screen)"));
		modeLuma_->setToolTip(TR("Key", "Remove by brightness (a black or white background, graphics without alpha)"));
		modeAi_->setToolTip(TR("Key", "A neural network cuts the person out of any background - no green screen, no light: "
					      "a DJ filming himself with a phone, a guest at home. The video card does it (DirectML)"));
		auto *modes = new QButtonGroup(this);
		for (QPushButton *b : {modeChroma_, modeLuma_, modeAi_}) {
			b->setCheckable(true);
			/* the chosen mode must be seen at a glance */
			b->setStyleSheet("QPushButton:checked { background: #f28c1e; color: #111; border: 1px solid #f28c1e; font-weight: bold; }");
			modes->addButton(b);
			top->addWidget(b);
		}
		top->addSpacing(10);
		top->addWidget(new QLabel(TR("Key", "Preset:"), this));
		presets_ = new QComboBox(this);
		presets_->setMinimumWidth(170);
		presets_->setToolTip(TR("Key", "Ready keys and your own (all projects); the masks of the input stay"));
		top->addWidget(presets_);
		auto *apply = new QPushButton(TR("Key", "Apply"), this);
		auto *savePreset = new QPushButton(TR("Key", "Save as…"), this);
		auto *delPreset = new QPushButton(TR("Key", "Delete"), this);
		delPreset->setToolTip(TR("Key", "Delete your preset (the ready ones stay)"));
		top->addWidget(apply);
		top->addWidget(savePreset);
		top->addWidget(delPreset);
		root->addLayout(top);
		auto *top2 = new QHBoxLayout();
		auto *copy = new QPushButton(TR("Key", "Copy key"), this);
		paste_ = new QPushButton(TR("Key", "Paste key"), this);
		copy->setToolTip(TR("Key", "Copy the whole key with its masks to paste it on another input"));
		paste_->setToolTip(TR("Key", "Put the copied key on this input"));
		undo_ = new QPushButton(TR("Key", "↶ Undo"), this);
		redo_ = new QPushButton(TR("Key", "↷ Redo"), this);
		undo_->setToolTip("Ctrl+Z");
		redo_->setToolTip("Ctrl+Y / Ctrl+Shift+Z");
		auto *reset = new QPushButton(TR("Key", "Reset settings"), this);
		reset->setToolTip(TR("Key", "The key's settings back to the green screen preset; the masks stay"));
		auto *remove = new QPushButton(TR("Key", "Remove the key"), this);
		remove->setToolTip(TR("Key", "Take the key and its masks off the input"));
		for (QPushButton *b : {copy, paste_, undo_, redo_, reset, remove})
			top2->addWidget(b);
		top2->addStretch(1);
		status_ = new QLabel(this);
		status_->setWordWrap(true);
		status_->setObjectName("keyStatus");
		top2->addWidget(status_, 2);
		root->addLayout(top2);

		/* middle: the picture | the settings */
		auto *mid = new QHBoxLayout();
		auto *left = new QVBoxLayout();
		auto *viewBar = new QHBoxLayout();
		viewSource_ = new QPushButton(TR("Key", "Picture"), this);
		viewMatte_ = new QPushButton(TR("Key", "Matte"), this);
		viewOverlay_ = new QPushButton(TR("Key", "Overlay"), this);
		viewSource_->setToolTip(TR("Key", "The input as it comes into the key"));
		viewMatte_->setToolTip(TR("Key", "The matte: white stays, black is removed, grey is partly transparent"));
		viewOverlay_->setToolTip(TR("Key", "The result over a checkerboard"));
		auto *views = new QButtonGroup(this);
		for (QPushButton *b : {viewSource_, viewMatte_, viewOverlay_}) {
			b->setCheckable(true);
			views->addButton(b);
			viewBar->addWidget(b);
		}
		viewOverlay_->setChecked(true);
		viewBar->addSpacing(10);
		pick_ = new QPushButton(TR("Key", "Eyedropper"), this);
		pick_->setObjectName("keyPick");
		pick_->setCheckable(true);
		pick_->setToolTip(TR("Key", "Click the background or drag a rectangle over it: its average colour becomes the key colour"));
		viewBar->addWidget(pick_);
		viewBar->addStretch(1);
		auto *fit = new QPushButton(TR("Key", "Fit"), this);
		auto *z100 = new QPushButton("100 %", this);
		zoomLabel_ = new QLabel(this);
		zoomLabel_->setMinimumWidth(zoomLabel_->fontMetrics().horizontalAdvance("3200 %") + 6);
		viewBar->addWidget(fit);
		viewBar->addWidget(z100);
		viewBar->addWidget(zoomLabel_);
		left->addLayout(viewBar);
		canvas_ = new KeyCanvas(this);
		left->addWidget(canvas_, 1);
		auto *help = new QLabel(TR("Key", "Wheel — zoom, middle button / Space / right button + drag — move. Masks: click points, drag while placing — a curve, "
						  "click the first point or Enter — close. Drag points and handles (Alt — handles apart), click a line — new point, "
						  "double click — curve / straight, right click or Delete — remove, Shift — finer, Ctrl — no snapping to the edges."),
					this);
		help->setWordWrap(true);
		help->setStyleSheet("color: #8a8f97;");
		left->addWidget(help);
		mid->addLayout(left, 1);

		auto *panel = new QWidget(this);
		auto *pv = new QVBoxLayout(panel);
		pv->setContentsMargins(0, 0, 4, 0);
		auto section = [&](const QString &t) {
			auto *l = new QLabel(QString("<b>%1</b>").arg(t.toHtmlEscaped()), panel);
			l->setWordWrap(true);
			pv->addWidget(l);
			return l;
		};
		using knobui::Knob;
		using knobui::Spec;
		auto knob = [&](QGridLayout *g, int col, const QString &title, Spec s, std::function<void(myobs::Key &, double)> set, const QString &tip) {
			auto *k = new Knob(title, s, panel);
			if (!tip.isEmpty())
				k->SetToolTip(tip);
			k->onChanged = [this, set](double v) { Change([&](myobs::Key &key) { set(key, v); }); };
			g->addWidget(k, 0, col);
			return k;
		};
		const myobs::Key def;
		/* chroma */
		chromaBox_ = new QWidget(panel);
		auto *cb = new QVBoxLayout(chromaBox_);
		cb->setContentsMargins(0, 0, 0, 0);
		auto *ct = new QLabel(QString("<b>%1</b>").arg(TR("Key", "Chroma Key").toHtmlEscaped()), chromaBox_);
		cb->addWidget(ct);
		auto *colourRow = new QHBoxLayout();
		colourRow->addWidget(new QLabel(TR("Key", "Background colour:"), chromaBox_));
		screen_ = new QPushButton(chromaBox_);
		screen_->setObjectName("keyScreenColour");
		screen_->setMinimumSize(56, 26);
		screen_->setToolTip(TR("Key", "The colour that is removed. Click to choose it; or the eyedropper on the picture"));
		colourRow->addWidget(screen_);
		screenHex_ = new QLabel(chromaBox_);
		colourRow->addWidget(screenHex_);
		auto *pick2 = new QPushButton(TR("Key", "Eyedropper"), chromaBox_);
		pick2->setToolTip(pick_->toolTip());
		colourRow->addWidget(pick2);
		colourRow->addStretch(1);
		cb->addLayout(colourRow);
		auto *cg = new QGridLayout();
		range_ = knob(cg, 0, TR("Key", "Range"), Spec{0, 100, def.range * 100, 0, " %"}, [](myobs::Key &k, double v) { k.range = (float)(v / 100); },
			      TR("Key", "How far from the background colour still counts as background: more — more is removed"));
		soft_ = knob(cg, 1, TR("Key", "Softness"), Spec{0, 100, def.softness * 100, 0, " %"}, [](myobs::Key &k, double v) { k.softness = (float)(v / 100); },
			     TR("Key", "Width of the soft transition at the edges (hair, motion blur)"));
		gain_ = knob(cg, 2, TR("Key", "Strength"), Spec{0, 400, def.gain * 100, 0, " %"}, [](myobs::Key &k, double v) { k.gain = (float)(v / 100); },
			     TR("Key", "Screen gain: more — shadows and dark parts of the background go too"));
		balance_ = knob(cg, 3, TR("Key", "Balance"), Spec{0, 200, def.balance * 100, 0, " %"}, [](myobs::Key &k, double v) { k.balance = (float)(v / 100); },
				TR("Key", "Protects colours of other hues (yellow, cyan, skin): more — safer, less — more of the background's neighbours removed"));
		noise_ = knob(cg, 4, TR("Key", "Noise"), Spec{0, 100, def.noise * 100, 0, " %"}, [](myobs::Key &k, double v) { k.noise = (float)(v / 100); },
			      TR("Key", "The matte is taken from the pixel together with its neighbours: the compression noise of a camera or a stream does not "
					"reach the edge (0 — the pixel alone, the sharpest matte)"));
		cb->addLayout(cg);
		auto *st = new QLabel(QString("<b>%1</b>").arg(TR("Key", "Spill (reflections of the background)").toHtmlEscaped()), chromaBox_);
		st->setWordWrap(true);
		cb->addWidget(st);
		auto *sg = new QGridLayout();
		spill_ = knob(sg, 0, TR("Key", "Suppression"), Spec{0, 100, def.spill * 100, 0, " %"}, [](myobs::Key &k, double v) { k.spill = (float)(v / 100); },
			      TR("Key", "Removes the background's colour reflected on the edges, hair and skin"));
		spillLuma_ = knob(sg, 2, TR("Key", "Brightness"), Spec{0, 150, def.spillLuma * 100, 0, " %"},
				  [](myobs::Key &k, double v) { k.spillLuma = (float)(v / 100); },
				  TR("Key", "Brightness where the reflection was removed: 100 % — kept as it was (the face does not go dark), less — the plain "
					    "subtraction of the background's colour, more — brighter"));
		auto *toneBox = new QVBoxLayout();
		auto *toneTitle = new QLabel(TR("Key", "Replacement tone"), chromaBox_);
		toneTitle->setWordWrap(true);
		toneBox->addWidget(toneTitle);
		auto *toneRow = new QHBoxLayout();
		tone_ = new QPushButton(chromaBox_);
		tone_->setMinimumSize(56, 26);
		tone_->setToolTip(TR("Key", "What replaces the removed reflection: grey — neutral (brightness kept), or a tone (skin, warm light)"));
		auto *neutral = new QPushButton(TR("Key", "Neutral"), chromaBox_);
		toneRow->addWidget(tone_);
		toneRow->addWidget(neutral);
		toneBox->addLayout(toneRow);
		toneBox->addStretch(1);
		sg->addLayout(toneBox, 0, 1);
		sg->setColumnStretch(3, 1);
		cb->addLayout(sg);
		pv->addWidget(chromaBox_);
		/* luma */
		lumaBox_ = new QWidget(panel);
		auto *lb = new QVBoxLayout(lumaBox_);
		lb->setContentsMargins(0, 0, 0, 0);
		lb->addWidget(new QLabel(QString("<b>%1</b>").arg(TR("Key", "Luma Key").toHtmlEscaped()), lumaBox_));
		auto *lg = new QGridLayout();
		lumaThr_ = knob(lg, 0, TR("Key", "Threshold"), Spec{0, 100, def.lumaThreshold * 100, 1, " %"},
				[](myobs::Key &k, double v) { k.lumaThreshold = (float)(v / 100); }, TR("Key", "Brightness (Y') where the picture starts to stay"));
		lumaSoft_ = knob(lg, 1, TR("Key", "Softness"), Spec{0, 100, def.lumaSoftness * 100, 1, " %"},
				 [](myobs::Key &k, double v) { k.lumaSoftness = (float)(v / 100); }, TR("Key", "Width of the soft transition around the threshold"));
		lumaInv_ = new QCheckBox(TR("Key", "Invert (remove the bright part)"), lumaBox_);
		lumaInv_->setToolTip(TR("Key", "Off: dark is removed (black background). On: bright is removed (white background)"));
		lg->addWidget(lumaInv_, 0, 2);
		lg->setColumnStretch(3, 1);
		lb->addLayout(lg);
		pv->addWidget(lumaBox_);
		/* AI: person */
		aiBox_ = new QWidget(panel);
		auto *ab = new QVBoxLayout(aiBox_);
		ab->setContentsMargins(0, 0, 0, 0);
		ab->addWidget(new QLabel(QString("<b>%1</b>").arg(TR("Key", "AI: person").toHtmlEscaped()), aiBox_));
		auto *aq = new QHBoxLayout();
		aq->addWidget(new QLabel(TR("Key", "Accuracy:"), aiBox_));
		aiQuality_ = new QComboBox(aiBox_);
		aiQuality_->setObjectName("keyAiQuality");
		for (int q = 0; q < 3; q++)
			aiQuality_->addItem(TR("Core", myobs::AiQualityName((myobs::AiQuality)q)), q);
		aiQuality_->setToolTip(TR("Key", "How big a picture the network looks at: finer edges (hair, fingers) cost the video card more. "
						  "«Accurate» is right for most; «Fast» for a weak card"));
		aq->addWidget(aiQuality_);
		aq->addStretch(1);
		ab->addLayout(aq);
		aiStatus_ = new QLabel(aiBox_);
		aiStatus_->setObjectName("keyAiStatus");
		aiStatus_->setWordWrap(true);
		ab->addWidget(aiStatus_);
		auto *aiHint = new QLabel(TR("Key", "The picture goes out late by the network's time (1-2 frames) so the matte sits exactly on it. "
						 "A desk or a DJ console: a «+ Holdout» mask around it. Shrink / grow, blur and clip below clean the edge."),
					  aiBox_);
		aiHint->setWordWrap(true);
		ab->addWidget(aiHint);
		pv->addWidget(aiBox_);
		connect(aiQuality_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int i) {
			if (filling_)
				return;
			const int q = aiQuality_->itemData(i).toInt();
			Change([q](myobs::Key &k) { k.aiQuality = q; });
		});
		aiTimer_ = new QTimer(this);
		aiTimer_->setInterval(500);
		connect(aiTimer_, &QTimer::timeout, this, [this]() { UpdateAiStatus(); });
		aiTimer_->start();
		/* matte */
		section(TR("Key", "Matte"));
		auto *mg = new QGridLayout();
		choke_ = knob(mg, 0, TR("Key", "Shrink / grow"), Spec{-50, 50, 0, 1, TR("Key", " px"), false, 0, false, false, true},
			      [](myobs::Key &k, double v) { k.choke = (float)v; }, TR("Key", "− shrinks the matte (cuts a fringe), + grows it; pixels of a 1080-line picture"));
		blur_ = knob(mg, 1, TR("Key", "Edge blur"), Spec{0, 50, 0, 1, TR("Key", " px")}, [](myobs::Key &k, double v) { k.blur = (float)v; },
			     TR("Key", "Softens the matte's edge; pixels of a 1080-line picture"));
		clipB_ = knob(mg, 2, TR("Key", "Clip black"), Spec{0, 100, 0, 1, " %"}, [](myobs::Key &k, double v) { k.clipBlack = (float)(v / 100); },
			      TR("Key", "Cleans the background: matte values below this become fully transparent"));
		clipW_ = knob(mg, 3, TR("Key", "Clip white"), Spec{0, 100, 100, 1, " %"}, [](myobs::Key &k, double v) { k.clipWhite = (float)(v / 100); },
			      TR("Key", "Cleans the object: matte values above this become fully opaque"));
		pv->addLayout(mg);
		/* masks */
		section(TR("Key", "Masks"));
		auto *maskBtns = new QHBoxLayout();
		auto *addG = new QPushButton(TR("Key", "+ Garbage"), panel);
		auto *addH = new QPushButton(TR("Key", "+ Holdout"), panel);
		addG->setObjectName("keyAddGarbage");
		addG->setToolTip(TR("Key", "Garbage mask: what is inside is cut out (a light stand, the edge of the screen). Then click its points on the picture"));
		addH->setToolTip(TR("Key", "Holdout mask: what is inside is protected from the key (a green logo, a part of the clothes). Then click its points on the picture"));
		delMask_ = new QPushButton(TR("Key", "Delete mask"), panel);
		maskBtns->addWidget(addG);
		maskBtns->addWidget(addH);
		maskBtns->addWidget(delMask_);
		maskBtns->addStretch(1);
		pv->addLayout(maskBtns);
		masks_ = new QListWidget(panel);
		masks_->setMinimumHeight(84);
		masks_->setMaximumHeight(130);
		pv->addWidget(masks_);
		maskProps_ = new QWidget(panel);
		auto *mp = new QGridLayout(maskProps_);
		mp->setContentsMargins(0, 0, 0, 0);
		kind_ = new QComboBox(maskProps_);
		kind_->addItem(TR("Key", "Garbage — cut out"), 0);
		kind_->addItem(TR("Key", "Holdout — protect"), 1);
		combine_ = new QComboBox(maskProps_);
		combine_->addItem(TR("Key", "Add"), false);
		combine_->addItem(TR("Key", "Subtract"), true);
		combine_->setToolTip(TR("Key", "With the masks of its kind above it in the list: add its area or cut it out of them"));
		invert_ = new QCheckBox(TR("Key", "Invert"), maskProps_);
		invert_->setToolTip(TR("Key", "The outside of the outline instead of the inside"));
		maskOn_ = new QCheckBox(TR("Key", "On"), maskProps_);
		feather_ = new Knob(TR("Key", "Feather"), Spec{0, 200, 0, 1, TR("Key", " px")}, maskProps_, knobui::Look::Slider);
		feather_->SetToolTip(TR("Key", "Width of the mask's soft edge; pixels of a 1080-line picture"));
		auto *pointLabel = new QLabel(TR("Key", "Point:"), maskProps_);
		curve_ = new QPushButton(TR("Key", "Bezier"), maskProps_);
		straight_ = new QPushButton(TR("Key", "Straight"), maskProps_);
		curve_->setToolTip(TR("Key", "A smooth point with handles (double click on the point)"));
		straight_->setToolTip(TR("Key", "A corner: straight lines to its neighbours"));
		curve_->setCheckable(true);
		straight_->setCheckable(true);
		auto *pts = new QButtonGroup(this);
		pts->addButton(curve_);
		pts->addButton(straight_);
		delPoint_ = new QPushButton(TR("Key", "Delete point"), maskProps_);
		finish_ = new QPushButton(TR("Key", "Close the outline"), maskProps_);
		finish_->setToolTip("Enter");
		mp->addWidget(kind_, 0, 0, 1, 2);
		mp->addWidget(combine_, 0, 2);
		mp->addWidget(invert_, 1, 0);
		mp->addWidget(maskOn_, 1, 1);
		mp->addWidget(finish_, 1, 2);
		mp->addWidget(feather_, 2, 0, 1, 3);
		auto *pr = new QHBoxLayout();
		pr->addWidget(pointLabel);
		pr->addWidget(curve_);
		pr->addWidget(straight_);
		pr->addWidget(delPoint_);
		pr->addStretch(1);
		mp->addLayout(pr, 3, 0, 1, 3);
		pv->addWidget(maskProps_);
		BuildMarks(panel, pv, section);
		pv->addStretch(1);
		auto *scroll = new QScrollArea(this);
		scroll_ = scroll;
		scroll->setWidget(panel);
		scroll->setWidgetResizable(true);
		scroll->setFrameShape(QFrame::NoFrame);
		scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		panel->adjustSize();
		scroll->setMinimumWidth(std::max(430, panel->sizeHint().width() + 24));
		mid->addWidget(scroll);
		root->addLayout(mid, 1);

		auto *bottom = new QHBoxLayout();
		bottom->addStretch(1);
		auto *closeBtn = new QPushButton(TR("Key", "Close"), this);
		connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
		bottom->addWidget(closeBtn);
		root->addLayout(bottom);

		grab_ = new KeyGrab(this);
		grab_->onFrame = [this](const QImage &src, const QImage &view) {
			if (isVisible())
				canvas_->SetImages(src, view);
		};

		/* connections */
		connect(input_, &QComboBox::currentIndexChanged, this, [this]() {
			if (!filling_)
				Load();
		});
		connect(enabled_, &QPushButton::toggled, this, [this](bool on) {
			if (filling_)
				return;
			Change([on](myobs::Key &k) { k.bypass = !on; });
		});
		connect(modeChroma_, &QPushButton::clicked, this, [this]() { Change([](myobs::Key &k) { k.mode = myobs::KeyMode::Chroma; }); });
		connect(modeLuma_, &QPushButton::clicked, this, [this]() { Change([](myobs::Key &k) { k.mode = myobs::KeyMode::Luma; }); });
		connect(modeAi_, &QPushButton::clicked, this, [this]() { Change([](myobs::Key &k) { k.mode = myobs::KeyMode::Ai; }); });
		for (QPushButton *b : {viewSource_, viewMatte_, viewOverlay_})
			connect(b, &QPushButton::clicked, this, [this]() { ViewChanged(); });
		auto startPick = [this](bool on) {
			canvas_->SetPicking(on);
			pick_->setChecked(on);
			if (on && viewMatte_->isChecked()) { /* the background is picked on the picture itself */
				viewSource_->setChecked(true);
				ViewChanged();
			}
			canvas_->setFocus();
		};
		connect(pick_, &QPushButton::toggled, this, startPick);
		connect(pick_, &QPushButton::toggled, this, [this](bool on) {
			if (on && marks_ && marks_->isChecked())
				marks_->setChecked(false);
		});
		connect(pick2, &QPushButton::clicked, this, [startPick]() { startPick(true); });
		canvas_->pickDone = [this]() {
			const QSignalBlocker b(pick_);
			pick_->setChecked(false);
		};
		canvas_->picked = [this](float r, float g, float b) {
			Change([r, g, b](myobs::Key &k) {
				k.mode = myobs::KeyMode::Chroma;
				k.screen[0] = r;
				k.screen[1] = g;
				k.screen[2] = b;
			});
		};
		connect(screen_, &QPushButton::clicked, this, [this]() {
			const QColor c = QColorDialog::getColor(ToQ(key_.screen), this, TR("Key", "Background colour"));
			if (c.isValid())
				Change([c](myobs::Key &k) {
					k.screen[0] = (float)c.redF();
					k.screen[1] = (float)c.greenF();
					k.screen[2] = (float)c.blueF();
				});
		});
		connect(tone_, &QPushButton::clicked, this, [this]() {
			const QColor c = QColorDialog::getColor(ToQ(key_.spillTone), this, TR("Key", "Replacement tone"));
			if (c.isValid())
				Change([c](myobs::Key &k) {
					k.spillTone[0] = (float)c.redF();
					k.spillTone[1] = (float)c.greenF();
					k.spillTone[2] = (float)c.blueF();
				});
		});
		connect(neutral, &QPushButton::clicked, this, [this]() { Change([](myobs::Key &k) { std::fill(k.spillTone, k.spillTone + 3, 0.5f); }); });
		connect(lumaInv_, &QCheckBox::toggled, this, [this](bool on) {
			if (!filling_)
				Change([on](myobs::Key &k) { k.lumaInvert = on; });
		});
		connect(fit, &QPushButton::clicked, this, [this]() {
			canvas_->Fit();
			ShowZoom();
		});
		connect(z100, &QPushButton::clicked, this, [this]() {
			/* one picture pixel per screen pixel */
			const QImage &img = canvas_->SourceImage();
			obs_source_t *s = Source();
			const double full = s ? obs_source_get_width(s) : (img.isNull() ? 1920 : img.width());
			QSizeF fitted = img.isNull() ? QSizeF(16, 9) : QSizeF(img.size());
			fitted.scale(QSizeF(canvas_->size()) - QSizeF(12, 12), Qt::KeepAspectRatio);
			canvas_->SetZoom(full / std::max(1.0, fitted.width() * canvas_->devicePixelRatioF()));
			ShowZoom();
		});
		canvas_->zoomed = [this]() { ShowZoom(); };
		canvas_->begin = [this]() { Snapshot(); };
		canvas_->changed = [this](const std::vector<myobs::KeyMask> &m) {
			key_.masks = m;
			editing_.start();
			ScheduleApply();
			FillMasks();
		};
		canvas_->selection = [this]() {
			FillMasks();
			if (canvas_->SelectedMask() >= 0)
				scroll_->ensureWidgetVisible(maskProps_, 0, 0);
		};
		connect(masks_, &QListWidget::currentRowChanged, this, [this](int row) {
			if (filling_)
				return;
			canvas_->SelectMask(row);
			FillMasks();
		});
		connect(addG, &QPushButton::clicked, this, [this]() { NewMask(myobs::MaskKind::Garbage); });
		connect(addH, &QPushButton::clicked, this, [this]() { NewMask(myobs::MaskKind::Holdout); });
		connect(delMask_, &QPushButton::clicked, this, [this]() {
			const int m = canvas_->SelectedMask();
			if (m < 0)
				return;
			Change([m](myobs::Key &k) { k.masks.erase(k.masks.begin() + m); });
		});
		auto maskEdit = [this](std::function<void(myobs::KeyMask &)> f) {
			const int m = canvas_->SelectedMask();
			if (m < 0 || filling_)
				return;
			Change([m, f](myobs::Key &k) {
				if (m < (int)k.masks.size())
					f(k.masks[(size_t)m]);
			});
		};
		connect(kind_, &QComboBox::currentIndexChanged, this, [this, maskEdit]() {
			const int v = kind_->currentData().toInt();
			maskEdit([v](myobs::KeyMask &m) { m.kind = v == 1 ? myobs::MaskKind::Holdout : myobs::MaskKind::Garbage; });
		});
		connect(combine_, &QComboBox::currentIndexChanged, this, [this, maskEdit]() {
			const bool sub = combine_->currentData().toBool();
			maskEdit([sub](myobs::KeyMask &m) { m.subtract = sub; });
		});
		connect(invert_, &QCheckBox::toggled, this, [maskEdit](bool on) { maskEdit([on](myobs::KeyMask &m) { m.invert = on; }); });
		connect(maskOn_, &QCheckBox::toggled, this, [maskEdit](bool on) { maskEdit([on](myobs::KeyMask &m) { m.enabled = on; }); });
		feather_->onChanged = [maskEdit](double v) { maskEdit([v](myobs::KeyMask &m) { m.feather = (float)v; }); };
		connect(curve_, &QPushButton::clicked, this, [this]() { canvas_->SetPointCurve(true); });
		connect(straight_, &QPushButton::clicked, this, [this]() { canvas_->SetPointCurve(false); });
		connect(delPoint_, &QPushButton::clicked, this, [this]() { canvas_->DeletePoint(); });
		connect(finish_, &QPushButton::clicked, this, [this]() { canvas_->FinishMask(); });
		connect(copy, &QPushButton::clicked, this, [this]() {
			Clip() = key_;
			Clip().bypass = false;
			HasClip() = true;
			QApplication::clipboard()->setText(QString::fromStdString(myobs::KeyToJson(Clip())));
			paste_->setEnabled(true);
		});
		connect(paste_, &QPushButton::clicked, this, [this]() {
			if (!HasClip())
				return;
			const bool off = key_.bypass;
			Change([off](myobs::Key &k) {
				k = Clip();
				k.bypass = off;
			});
		});
		connect(reset, &QPushButton::clicked, this, [this]() {
			Change([](myobs::Key &k) {
				myobs::Key fresh = myobs::KeyPreset(0);
				fresh.masks = k.masks;
				fresh.objects = k.objects;
				fresh.bypass = k.bypass;
				k = fresh;
			});
		});
		connect(remove, &QPushButton::clicked, this, [this]() {
			Snapshot();
			myobs::RemoveInputKey(Source());
			key_ = myobs::KeyPreset(0);
			key_.bypass = true;
			Fill();
			if (saved_)
				saved_();
		});
		connect(apply, &QPushButton::clicked, this, [this]() { ApplyPreset(); });
		connect(savePreset, &QPushButton::clicked, this, [this]() {
			bool ok = false;
			const QString name = QInputDialog::getText(this, TR("Key", "Save preset"), TR("Key", "Preset name:"), QLineEdit::Normal, QString(), &ok).trimmed();
			if (!ok || name.isEmpty())
				return;
			myobs::Key k = key_;
			k.masks.clear();
			k.objects.clear();
			k.bypass = false;
			QJsonObject p = UserPresets();
			p[name] = QString::fromStdString(myobs::KeyToJson(k));
			SaveUserPresets(p);
			FillPresets(name);
		});
		connect(delPreset, &QPushButton::clicked, this, [this]() {
			if (presets_->currentData().toInt() >= 0)
				return;
			QJsonObject p = UserPresets();
			p.remove(presets_->currentText());
			SaveUserPresets(p);
			FillPresets(QString());
		});
		connect(undo_, &QPushButton::clicked, this, [this]() { Undo(); });
		connect(redo_, &QPushButton::clicked, this, [this]() { Redo(); });
		auto *zs = new QShortcut(QKeySequence::Undo, this);
		connect(zs, &QShortcut::activated, this, [this]() { Undo(); });
		auto *ys = new QShortcut(QKeySequence::Redo, this);
		connect(ys, &QShortcut::activated, this, [this]() { Redo(); });

		applyTimer_.setSingleShot(true);
		applyTimer_.setInterval(30); /* masks while dragging: at most ~30 applies a second */
		connect(&applyTimer_, &QTimer::timeout, this, [this]() { ApplyNow(); });
		editing_.setSingleShot(true);
		editing_.setInterval(600);
		auto *timer = new QTimer(this);
		timer->setInterval(300); /* commands change keys too (key on / off, preset) */
		connect(timer, &QTimer::timeout, this, [this]() {
			if (!isVisible())
				return;
			if (Signature() != inputsSig_ && extra_.isEmpty()) {
				obs_source_t *keep = Source();
				FillInputs(keep);
				if (!Source())
					close();
				Load();
				return;
			}
			if (!editing_.isActive() && !applyTimer_.isActive() && myobs::HasInputKey(Source())) {
				const myobs::Key now = myobs::InputKey(Source());
				if (myobs::KeyToJson(now) != myobs::KeyToJson(key_)) {
					key_ = now;
					Fill();
				}
			}
			ShowStatus();
		});
		timer->start();
		resize(1360, 860);
	}

	~KeyWindow() override
	{
		if (Instance() == this)
			Instance() = nullptr;
	}

	static KeyWindow *&Instance()
	{
		static KeyWindow *w = nullptr;
		return w;
	}

	/* the input number - 1 */
	void Open(int index)
	{
		extra_.clear();
		extraSource_ = nullptr;
		FillInputs(sw_->InputSource(index));
		Opened();
	}
	/* any source (the demo: a picture that is not an input) */
	void OpenSource(obs_source_t *source, const QString &name)
	{
		extraSource_ = OBSGetWeakRef(source);
		extra_ = name;
		filling_ = true;
		input_->clear();
		input_->addItem(name, -2);
		filling_ = false;
		Opened();
	}
	int CurrentInput() const { return input_->currentData().toInt(); }
	obs_source_t *Source() const
	{
		const int i = input_->currentData().toInt();
		if (i == -2) {
			OBSSource s = OBSGetStrongRef(extraSource_);
			return s; /* the caller keeps its own reference (the demo) */
		}
		return i >= 0 && i < sw_->InputCount() ? sw_->InputSource(i) : nullptr;
	}

	/* the demo and tests drive the window like the operator */
	KeyCanvas *Canvas() const { return canvas_; }
	void SetView(int v)
	{
		(v == 0 ? viewSource_ : v == 1 ? viewMatte_ : viewOverlay_)->setChecked(true);
		ViewChanged();
	}
	void SetKey(const myobs::Key &k)
	{
		Change([&k](myobs::Key &key) { key = k; });
		ApplyNow();
	}
	const myobs::Key &CurrentKey() const { return key_; }
	void SelectMaskPoint(int mask, int point)
	{
		canvas_->SelectMask(mask);
		canvas_->SelectPoint(point);
		FillMasks();
		scroll_->ensureWidgetVisible(maskProps_, 0, 0); /* the masks part of the settings in sight */
	}

protected:
	void hideEvent(QHideEvent *e) override
	{
		ApplyNow();
		grab_->SetSource(nullptr);
		SegUnload(); /* the window closed: the marks network goes, the masks stay */
		QDialog::hideEvent(e);
	}
	void showEvent(QShowEvent *e) override
	{
		grab_->SetSource(Source());
		QDialog::showEvent(e);
	}

private:
	static QColor ToQ(const float c[3])
	{
		return QColor::fromRgbF(std::clamp(c[0], 0.0f, 1.0f), std::clamp(c[1], 0.0f, 1.0f), std::clamp(c[2], 0.0f, 1.0f));
	}
	QString Signature() const
	{
		QString s;
		for (int i = 0; i < sw_->InputCount(); i++)
			s += QString::fromStdString(sw_->InputName(i)) + "\n";
		return s;
	}
	void FillInputs(obs_source_t *select)
	{
		filling_ = true;
		input_->clear();
		for (int i = 0; i < sw_->InputCount(); i++) {
			input_->addItem(QString("%1  %2").arg(i + 1).arg(QString::fromStdString(sw_->InputName(i))), i);
			if (sw_->InputSource(i) == select)
				input_->setCurrentIndex(input_->count() - 1);
		}
		filling_ = false;
		inputsSig_ = Signature();
	}
	void FillPresets(const QString &select)
	{
		presets_->clear();
		for (int i = 0; i < myobs::kKeyPresets; i++)
			presets_->addItem(QCoreApplication::translate("Core", myobs::KeyPresetName(i)), i);
		const QJsonObject p = UserPresets();
		for (auto it = p.begin(); it != p.end(); ++it)
			presets_->addItem(it.key(), -1);
		if (!select.isEmpty())
			presets_->setCurrentIndex(std::max(0, presets_->findText(select)));
	}
	void ApplyPreset()
	{
		const int which = presets_->currentData().toInt();
		myobs::Key p;
		if (which >= 0) {
			p = myobs::KeyPreset(which);
		} else {
			const QJsonObject u = UserPresets();
			if (!u.contains(presets_->currentText()))
				return;
			p = myobs::KeyFromJson(u[presets_->currentText()].toString().toStdString());
		}
		Change([&p](myobs::Key &k) {
			const auto masks = k.masks;
			const auto objects = k.objects;
			const bool off = k.bypass;
			k = p;
			k.masks = masks;
			k.objects = objects;
			k.bypass = off;
		});
	}
	void Opened()
	{
		FillPresets(QString());
		Load();
		show();
		raise();
		activateWindow();
	}
	void Load()
	{
		obs_source_t *s = Source();
		has_ = myobs::HasInputKey(s);
		key_ = has_ ? myobs::InputKey(s) : myobs::KeyPreset(0);
		if (!has_)
			key_.bypass = true; /* a new key starts off: the picture on air changes only when switched on */
		undo_stack_.clear();
		redo_stack_.clear();
		grab_->SetSource(isVisible() ? s : nullptr);
		setWindowTitle(TR("Key", "Key — %1").arg(extra_.isEmpty() ? input_->currentText().section("  ", 1) : extra_));
		canvas_->SelectMask(-1);
		canvas_->Fit();
		SegForget();
		Fill();
		ViewChanged();
		ShowZoom();
	}
	void Fill()
	{
		filling_ = true;
		enabled_->setChecked(!key_.bypass);
		modeChroma_->setChecked(key_.mode == myobs::KeyMode::Chroma);
		modeLuma_->setChecked(key_.mode == myobs::KeyMode::Luma);
		modeAi_->setChecked(key_.mode == myobs::KeyMode::Ai);
		chromaBox_->setVisible(key_.mode == myobs::KeyMode::Chroma);
		lumaBox_->setVisible(key_.mode == myobs::KeyMode::Luma);
		aiBox_->setVisible(key_.mode == myobs::KeyMode::Ai);
		aiQuality_->setCurrentIndex(std::clamp(key_.aiQuality, 0, 2));
		UpdateAiStatus();
		auto swatch = [](QPushButton *b, const float c[3]) {
			const QColor q = ToQ(c);
			b->setStyleSheet(QString("QPushButton { background: %1; border: 1px solid #5a5f67; }").arg(q.name()));
		};
		swatch(screen_, key_.screen);
		swatch(tone_, key_.spillTone);
		screenHex_->setText(ToQ(key_.screen).name().toUpper());
		range_->SetValue(key_.range * 100);
		soft_->SetValue(key_.softness * 100);
		gain_->SetValue(key_.gain * 100);
		balance_->SetValue(key_.balance * 100);
		spill_->SetValue(key_.spill * 100);
		spillLuma_->SetValue(key_.spillLuma * 100);
		noise_->SetValue(key_.noise * 100);
		lumaThr_->SetValue(key_.lumaThreshold * 100);
		lumaSoft_->SetValue(key_.lumaSoftness * 100);
		lumaInv_->setChecked(key_.lumaInvert);
		choke_->SetValue(key_.choke);
		blur_->SetValue(key_.blur);
		clipB_->SetValue(key_.clipBlack * 100);
		clipW_->SetValue(key_.clipWhite * 100);
		paste_->setEnabled(HasClip());
		filling_ = false;
		canvas_->SetMasks(key_.masks);
		FillMasks();
		FillObjects();
		undo_->setEnabled(!undo_stack_.empty());
		redo_->setEnabled(!redo_stack_.empty());
		ShowStatus();
	}
	void FillMasks()
	{
		filling_ = true;
		const auto &ms = canvas_->Masks();
		masks_->clear();
		for (size_t i = 0; i < ms.size(); i++) {
			const myobs::KeyMask &m = ms[i];
			QString t = (m.kind == myobs::MaskKind::Holdout ? TR("Key", "Holdout") : TR("Key", "Garbage")) + " · " + QString::fromStdString(m.name);
			if (m.points.size() < 3)
				t += TR("Key", " (place at least 3 points)");
			if (!m.enabled)
				t += TR("Key", " (off)");
			auto *it = new QListWidgetItem(t, masks_);
			it->setForeground(m.kind == myobs::MaskKind::Holdout ? QColor("#3ad07a") : QColor("#ff7a70"));
		}
		const int sel = canvas_->SelectedMask();
		masks_->setCurrentRow(sel);
		const bool has = sel >= 0 && sel < (int)ms.size();
		maskProps_->setEnabled(has);
		delMask_->setEnabled(has);
		if (has) {
			const myobs::KeyMask &m = ms[(size_t)sel];
			kind_->setCurrentIndex(m.kind == myobs::MaskKind::Holdout ? 1 : 0);
			combine_->setCurrentIndex(m.subtract ? 1 : 0);
			invert_->setChecked(m.invert);
			maskOn_->setChecked(m.enabled);
			feather_->SetValue(m.feather);
			const int pt = canvas_->SelectedPoint();
			const bool point = pt >= 0 && pt < (int)m.points.size();
			curve_->setEnabled(point);
			straight_->setEnabled(point);
			delPoint_->setEnabled(point);
			curve_->setChecked(point && m.points[(size_t)pt].curve);
			straight_->setChecked(point && !m.points[(size_t)pt].curve);
			finish_->setEnabled(canvas_->Drawing());
		}
		filling_ = false;
	}
	void NewMask(myobs::MaskKind kind)
	{
		if (marks_ && marks_->isChecked())
			marks_->setChecked(false);
		int n = 1;
		for (const auto &m : key_.masks)
			n += m.kind == kind;
		canvas_->StartMask(kind, (kind == myobs::MaskKind::Holdout ? TR("Key", "Holdout %1") : TR("Key", "Garbage %1")).arg(n));
	}
	void ViewChanged()
	{
		const int v = viewSource_->isChecked() ? 0 : viewMatte_->isChecked() ? 1 : 2;
		/* the overlay of a key that is off: the source with the matte (the result on air is the input as is) */
		const bool composite = v == 2 && key_.bypass && myobs::HasInputKey(Source());
		canvas_->SetMode((KeyCanvas::Mode)v, composite);
		grab_->SetView(v == 1 || composite ? myobs::KeyView::Matte : myobs::KeyView::Result);
		grab_->SetSourceShown(v == 0 || composite);
	}
	void ShowZoom() { zoomLabel_->setText(QString("%1 %").arg(std::lround(canvas_->Zoom() * 100))); }
	void ShowStatus()
	{
		QString t;
		if (!myobs::HasInputKey(Source()))
			t = TR("Key", "No key on this input yet: any change creates it (switched off until «Key on»).");
		else if (key_.bypass)
			t = TR("Key", "The key is off: the input goes on air without it. The window shows the matte.");
		if (status_->text() != t)
			status_->setText(t);
		status_->setStyleSheet(key_.bypass ? "color: #e0b31e;" : "color: #8a8f97;");
	}
	void Snapshot()
	{
		undo_stack_.push_back(key_);
		if (undo_stack_.size() > 200)
			undo_stack_.erase(undo_stack_.begin());
		redo_stack_.clear();
		undo_->setEnabled(true);
		redo_->setEnabled(false);
	}
	/* one change of the key: undo step (a series of knob moves = one step), apply, save */
	void Change(const std::function<void(myobs::Key &)> &f)
	{
		if (filling_)
			return;
		if (!editing_.isActive())
			Snapshot();
		editing_.start();
		const myobs::KeyMode mode = key_.mode;
		const bool off = key_.bypass;
		f(key_);
		Fill();
		if (mode != key_.mode || off != key_.bypass)
			ViewChanged();
		ScheduleApply();
	}
	void ScheduleApply()
	{
		if (!applyTimer_.isActive())
			applyTimer_.start();
	}
	void ApplyNow()
	{
		applyTimer_.stop();
		obs_source_t *s = Source();
		if (!s)
			return;
		if (!myobs::HasInputKey(s) && !dirtyNew())
			return;
		const bool created = !myobs::HasInputKey(s);
		myobs::SetInputKey(s, key_);
		if (created)
			ViewChanged();
		if (saved_)
			saved_();
	}
	bool dirtyNew() const { return !undo_stack_.empty(); }
	void Undo()
	{
		if (undo_stack_.empty())
			return;
		redo_stack_.push_back(key_);
		key_ = undo_stack_.back();
		undo_stack_.pop_back();
		editing_.stop();
		SegRestate();
		Fill();
		ViewChanged();
		ApplyNow();
	}
	void Redo()
	{
		if (redo_stack_.empty())
			return;
		undo_stack_.push_back(key_);
		key_ = redo_stack_.back();
		redo_stack_.pop_back();
		editing_.stop();
		SegRestate();
		Fill();
		ViewChanged();
		ApplyNow();
	}

	myobs::Switcher *sw_;
	std::function<void()> saved_;
	myobs::Key key_;
	bool has_ = false;
	std::vector<myobs::Key> undo_stack_, redo_stack_;
	QComboBox *input_ = nullptr, *presets_ = nullptr, *kind_ = nullptr, *combine_ = nullptr;
	QPushButton *enabled_ = nullptr, *modeChroma_ = nullptr, *modeLuma_ = nullptr, *paste_ = nullptr, *undo_ = nullptr, *redo_ = nullptr;
	QPushButton *modeAi_ = nullptr;
	QWidget *aiBox_ = nullptr;
	QComboBox *aiQuality_ = nullptr;
	QLabel *aiStatus_ = nullptr;
	QTimer *aiTimer_ = nullptr;

	/* what the network does now: where it runs, its time, or why it does not */
	void UpdateAiStatus()
	{
		if (!aiStatus_ || !aiBox_->isVisible())
			return;
		QString t;
		std::string why;
		if (!myobs::AiAvailable(&why)) {
			t = TR("Key", "The network is not available: %1").arg(QString::fromStdString(why));
		} else {
			myobs::AiStatus s;
			obs_source_t *src = Source();
			if (!src || !myobs::InputAiStatus(src, s))
				t = TR("Key", "The network starts with the first frame of the input.");
			else if (!s.ready)
				t = s.error.empty() ? TR("Key", "Loading the network…") : TR("Key", "The network could not start: %1").arg(QString::fromStdString(s.error));
			else
				t = TR("Key", "%1 · %2 ms a frame · %3 frames a second · skipped %4")
					    .arg(s.gpu ? TR("Key", "Video card (DirectML)") : TR("Key", "Processor (no DirectX 12 video card)"))
					    .arg(s.ms, 0, 'f', 1)
					    .arg(s.fps, 0, 'f', 0)
					    .arg((qulonglong)s.dropped) +
				    "\n" + TR("Key", "The picture is %1 ms late - the sound of this input waits as long (on top of its own delay)")
						     .arg(myobs::InputAiAudioDelayNs(src) / 1000000);
		}
		if (aiStatus_->text() != t)
			aiStatus_->setText(t);
	}
	/* ---- «Метки ИИ» (AI marks): objects picked by clicks, masks by Segment Anything (core/aisegment.hpp) ---- */
public:
	/* the demo and tests click like the operator */
	void MarkAt(float x, float y, Qt::KeyboardModifiers mods) { OnMark(x, y, mods); }
	void SetMarking(bool on)
	{
		if (marks_)
			marks_->setChecked(on);
	}
	bool SegBusy() const { return seg_ && (segWant_ || !segPending_.empty() || seg_->Status().busy); }
	QString SegStatusText() const { return segStatus_ ? segStatus_->text() : QString(); }

private:
	template <class Section> void BuildMarks(QWidget *panel, QVBoxLayout *pv, Section &section)
	{
		section(TR("Key", "AI marks (objects)"));
		segOn_ = new QPushButton(panel);
		segOn_->setObjectName("keyMarksNet");
		segOn_->setCheckable(true);
		segOn_->setToolTip(TR("Key", "The network of the marks works only while it is on. Off: it leaves the video card and the processor; "
					     "the objects already found stay in the key. It turns on by itself when you mark or recalculate, "
					     "and off by itself 20 s after the last object was found"));
		segOn_->setStyleSheet("QPushButton:checked { background: #2f7d46; color: white; border: 1px solid #3ea85c; }");
		pv->addWidget(segOn_);
		SegOnText();
		marks_ = new QPushButton(TR("Key", "Mark objects on the picture"), panel);
		marks_->setObjectName("keyMarks");
		marks_->setCheckable(true);
		marks_->setToolTip(TR("Key", "Click an object: a neural network (Segment Anything) finds its outline once, and the key keeps it (green) "
					     "or removes it (red) in every frame. For a still camera"));
		marks_->setStyleSheet("QPushButton:checked { background: #2f5f7d; color: white; border: 1px solid #4a90c0; }");
		pv->addWidget(marks_);
		auto *help = new QLabel(TR("Key", "Click — keep this object (the person, a desk, a DJ console), Ctrl+click — remove it (a cupboard, someone behind). "
						  "Shift+click — one more point of the selected object, Alt+click — «not this» for it, right click on a mark — delete it."),
					panel);
		help->setWordWrap(true);
		help->setStyleSheet("color: #8a8f97;");
		pv->addWidget(help);
		objects_ = new QListWidget(panel);
		objects_->setObjectName("keyObjects");
		objects_->setMinimumHeight(70);
		objects_->setMaximumHeight(130);
		pv->addWidget(objects_);
		auto *row = new QGridLayout();
		objKind_ = new QPushButton(TR("Key", "Keep ↔ Remove"), panel);
		objKind_->setToolTip(TR("Key", "The selected object: kept (forced opaque) or removed (forced transparent)"));
		objDel_ = new QPushButton(TR("Key", "Delete object"), panel);
		objRecalc_ = new QPushButton(TR("Key", "Recalculate"), panel);
		objRecalc_->setObjectName("keyMarksRecalc");
		objRecalc_->setToolTip(TR("Key", "Take a new picture of the input and find every object again by its marks (after the camera or the scene moved)"));
		objClear_ = new QPushButton(TR("Key", "Clear all"), panel);
		objClear_->setToolTip(TR("Key", "Remove every object and its marks"));
		int c = 0;
		for (QPushButton *b : {objKind_, objDel_, objRecalc_, objClear_}) {
			b->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
			b->setMinimumWidth(0);
			row->addWidget(b, c / 2, c % 2);
			c++;
		}
		pv->addLayout(row);
		segStatus_ = new QLabel(panel);
		segStatus_->setObjectName("keyMarksStatus");
		segStatus_->setWordWrap(true);
		segStatus_->setStyleSheet("color: #8a8f97;");
		pv->addWidget(segStatus_);

		connect(marks_, &QPushButton::toggled, this, [this](bool on) {
			if (on) {
				if (pick_->isChecked())
					pick_->setChecked(false);
				canvas_->FinishMask();
				if (viewMatte_->isChecked()) { /* objects are picked on the picture itself */
					viewSource_->setChecked(true);
					ViewChanged();
				}
				SegEnsureImage(); /* the network looks at the picture while the operator aims */
			}
			canvas_->SetMarking(on);
			canvas_->setFocus();
			ShowSeg();
		});
		canvas_->marked = [this](float x, float y, Qt::KeyboardModifiers m) { OnMark(x, y, m); };
		canvas_->markRemoved = [this](int o, int k) {
			if (o < 0 || o >= (int)key_.objects.size() || k < 0 || k >= (int)key_.objects[(size_t)o].marks.size())
				return;
			/* the last point of the object: the object goes */
			auto rest = key_.objects[(size_t)o].marks;
			rest.erase(rest.begin() + k);
			const bool gone = std::none_of(rest.begin(), rest.end(), [](const myobs::KeyMark &m) { return m.positive; });
			Change([o, rest, gone](myobs::Key &key) {
				if (gone)
					key.objects.erase(key.objects.begin() + o);
				else
					key.objects[(size_t)o].marks = rest;
			});
			selObject_ = gone ? std::min(o, (int)key_.objects.size() - 1) : o;
			SegRestate();
			if (!gone)
				SegRequest(o);
			FillObjects();
		};
		connect(objects_, &QListWidget::currentRowChanged, this, [this](int r) {
			if (filling_)
				return;
			selObject_ = r;
			FillObjects();
		});
		connect(objects_, &QListWidget::itemChanged, this, [this](QListWidgetItem *it) {
			if (filling_)
				return;
			const int i = objects_->row(it);
			const bool on = it->checkState() == Qt::Checked;
			Change([i, on](myobs::Key &k) {
				if (i >= 0 && i < (int)k.objects.size())
					k.objects[(size_t)i].enabled = on;
			});
		});
		connect(objKind_, &QPushButton::clicked, this, [this]() {
			const int i = selObject_;
			Change([i](myobs::Key &k) {
				if (i >= 0 && i < (int)k.objects.size())
					k.objects[(size_t)i].remove = !k.objects[(size_t)i].remove;
			});
		});
		connect(objDel_, &QPushButton::clicked, this, [this]() {
			const int i = selObject_;
			if (i < 0 || i >= (int)key_.objects.size())
				return;
			Change([i](myobs::Key &k) { k.objects.erase(k.objects.begin() + i); });
			selObject_ = std::min(i, (int)key_.objects.size() - 1);
			SegRestate();
			FillObjects();
		});
		connect(objClear_, &QPushButton::clicked, this, [this]() {
			if (key_.objects.empty())
				return;
			Change([](myobs::Key &k) { k.objects.clear(); });
			selObject_ = -1;
			SegRestate();
			FillObjects();
		});
		connect(objRecalc_, &QPushButton::clicked, this, [this]() { SegRecalculate(); });
		connect(segOn_, &QPushButton::toggled, this, [this](bool on) {
			SegOnText();
			if (segOnSilent_)
				return;
			if (on)
				SegEnsureImage();
			else
				SegUnload();
			ShowSeg();
		});
		segTimer_ = new QTimer(this);
		segTimer_->setInterval(100);
		connect(segTimer_, &QTimer::timeout, this, [this]() { SegTick(); });
		segTimer_->start();
		ShowSeg();
	}

	void FillObjects()
	{
		if (!objects_)
			return;
		if (selObject_ >= (int)key_.objects.size())
			selObject_ = (int)key_.objects.size() - 1;
		filling_ = true;
		objects_->clear();
		for (size_t i = 0; i < key_.objects.size(); i++) {
			const myobs::KeyObject &o = key_.objects[i];
			int pos = 0, neg = 0;
			for (const auto &m : o.marks)
				(m.positive ? pos : neg)++;
			QString t = QString("%1 · %2").arg(o.remove ? TR("Key", "Remove") : TR("Key", "Keep"), QString::fromStdString(o.name));
			t += " · " + TR("Key", "points: %1").arg(pos);
			if (neg)
				t += " · " + TR("Key", "«not this»: %1").arg(neg);
			if (o.mask.empty())
				t += " · " + TR("Key", "searching…");
			auto *it = new QListWidgetItem(t, objects_);
			it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
			it->setCheckState(o.enabled ? Qt::Checked : Qt::Unchecked);
			it->setForeground(!o.enabled ? QColor("#8a8f97") : o.remove ? QColor("#ff7a70") : QColor("#3ad07a"));
		}
		objects_->setCurrentRow(selObject_);
		const bool has = selObject_ >= 0 && selObject_ < (int)key_.objects.size();
		objKind_->setEnabled(has);
		objDel_->setEnabled(has);
		objRecalc_->setEnabled(!key_.objects.empty());
		objClear_->setEnabled(!key_.objects.empty());
		filling_ = false;
		canvas_->SetObjects(key_.objects, selObject_);
	}

	/* a click on the picture: a new object, or a point of the selected one */
	void OnMark(float x, float y, Qt::KeyboardModifiers mods)
	{
		const bool toSelected = selObject_ >= 0 && selObject_ < (int)key_.objects.size() && (mods & (Qt::ShiftModifier | Qt::AltModifier));
		myobs::KeyMark m;
		m.x = std::clamp(x, 0.0f, 1.0f);
		m.y = std::clamp(y, 0.0f, 1.0f);
		m.positive = !(mods & Qt::AltModifier);
		if (!toSelected && !m.positive)
			return; /* «not this» belongs to an object */
		int idx = selObject_;
		if (toSelected) {
			Change([idx, m](myobs::Key &k) { k.objects[(size_t)idx].marks.push_back(m); });
		} else {
			const bool remove = mods & Qt::ControlModifier;
			int n = 1;
			for (const auto &o : key_.objects)
				n += o.remove == remove;
			myobs::KeyObject o;
			o.remove = remove;
			o.name = (remove ? TR("Key", "Object %1 (remove)") : TR("Key", "Object %1")).arg(n).toStdString();
			o.marks.push_back(m);
			Change([&o](myobs::Key &k) { k.objects.push_back(o); });
			idx = (int)key_.objects.size() - 1;
		}
		selObject_ = idx;
		FillObjects();
		SegRequest(idx);
	}

	/* the network, its picture of the input, the objects waiting for a mask */
	void SegEnsureImage()
	{
		SegSetOn(true);
		segIdle_.start();
		if (!seg_)
			seg_ = std::make_unique<myobs::AiSegmenter>();
		if (!segHave_ && !segWant_) {
			segWant_ = true;
			segWantSince_.start();
		}
	}
	void SegOnText()
	{
		if (segOn_)
			segOn_->setText(segOn_->isChecked() ? TR("Key", "Marks network: on") : TR("Key", "Marks network: off"));
	}
	void SegSetOn(bool on)
	{
		if (!segOn_ || segOn_->isChecked() == on)
			return;
		segOnSilent_ = true;
		segOn_->setChecked(on);
		segOnSilent_ = false;
	}
	/* the network out of the video card and the processor; the masks already found stay in the key */
	void SegUnload()
	{
		SegSetOn(false);
		if (marks_ && marks_->isChecked())
			marks_->setChecked(false);
		segGen_++;
		segHave_ = segWant_ = false;
		segPending_.clear();
		if (seg_) /* its thread may be in the middle of a picture (seconds on the processor): stopped aside */
			std::thread([s = std::move(seg_)]() mutable { s.reset(); }).detach();
		seg_.reset();
	}
	void SegRequest(int i)
	{
		if (std::find(segPending_.begin(), segPending_.end(), i) == segPending_.end())
			segPending_.push_back(i);
		SegEnsureImage();
		SegFlush();
		ShowSeg();
	}
	void SegFlush()
	{
		if (!segHave_ || !seg_)
			return;
		for (int i : segPending_) {
			if (i < 0 || i >= (int)key_.objects.size())
				continue;
			std::vector<myobs::SegPoint> pts;
			for (const myobs::KeyMark &m : key_.objects[(size_t)i].marks)
				pts.push_back({m.x, m.y, m.positive});
			if (pts.empty())
				continue;
			seg_->Request((segGen_ << 20) | (uint64_t)i, pts, segW_, segH_);
		}
		segPending_.clear();
	}
	/* another input: the picture the network saw is not this one */
	void SegForget()
	{
		segGen_++;
		segHave_ = segWant_ = false;
		segPending_.clear();
		selObject_ = -1;
	}
	/* the objects changed under the requests (undo, delete): their results are dropped, masks missing asked again */
	void SegRestate()
	{
		segGen_++;
		segPending_.clear();
		for (int i = 0; i < (int)key_.objects.size(); i++)
			if (key_.objects[(size_t)i].mask.empty())
				segPending_.push_back(i);
		if (!segPending_.empty()) {
			SegEnsureImage();
			SegFlush();
		}
	}
	void SegRecalculate()
	{
		segGen_++;
		segHave_ = false;
		SegEnsureImage();
		segPending_.clear();
		for (int i = 0; i < (int)key_.objects.size(); i++)
			segPending_.push_back(i);
		ShowSeg();
	}
	void SegTick()
	{
		if (!seg_ || !isVisible())
			return;
		if (SegBusy() || (marks_ && marks_->isChecked()))
			segIdle_.start();
		else if (segIdle_.isValid() && segIdle_.elapsed() > 20000) { /* nothing to find: the network goes */
			SegUnload();
			ShowSeg();
			return;
		}
		if (segWant_) {
			std::vector<uint8_t> rgba;
			uint32_t w = 0, h = 0;
			if (myobs::SnapshotKeyInput(Source(), rgba, w, h, 1024)) {
				seg_->SetImage(rgba.data(), w, h, w * 4);
				segW_ = w;
				segH_ = h;
				segHave_ = true;
				segWant_ = false;
				segError_.clear();
				SegFlush();
			} else if (segWantSince_.elapsed() > 6000) {
				segWant_ = false;
				segError_ = TR("Key", "No picture of the input: is it showing anything?");
			}
		}
		bool changed = false;
		myobs::SegResult r;
		while (seg_->Take(r)) {
			if ((r.id >> 20) != segGen_)
				continue;
			const int i = (int)(r.id & 0xFFFFF);
			if (!r.error.empty()) {
				segError_ = QString::fromStdString(r.error);
				continue;
			}
			if (i >= (int)key_.objects.size())
				continue;
			/* the mask is the result of the click that is already an undo step: no step of its own */
			myobs::KeyObject &o = key_.objects[(size_t)i];
			o.mask = std::move(r.mask);
			o.maskW = r.w;
			o.maskH = r.h;
			segError_.clear();
			changed = true;
		}
		if (changed) {
			FillObjects();
			ScheduleApply();
		}
		ShowSeg();
	}
	void ShowSeg()
	{
		if (!segStatus_)
			return;
		QString t;
		std::string why;
		if (!myobs::AiAvailable(&why)) {
			t = TR("Key", "The network is not available: %1").arg(QString::fromStdString(why));
		} else if (!seg_) {
			t = TR("Key", "Segment Anything 2.1 (Tiny) is off: it takes no video card and no processor. The objects already found stay in the key; the network loads with the next mark.");
		} else {
			const myobs::SegStatus s = seg_->Status();
			t = "Segment Anything 2.1 (Tiny)";
			if (s.ready)
				t += " · " + (s.gpu ? TR("Key", "Video card (DirectML)") : TR("Key", "Processor (no DirectX 12 video card)"));
			if (s.haveImage)
				t += "\n" + TR("Key", "Picture %1×%2 looked at in %3 ms · an object in %4 ms")
						    .arg(s.imageW)
						    .arg(s.imageH)
						    .arg(s.encodeMs, 0, 'f', 0)
						    .arg(s.decodeMs, 0, 'f', 0);
			if (segWant_)
				t += "\n" + TR("Key", "Taking a picture of the input…");
			else if (s.busy || !segPending_.empty())
				t += "\n" + (s.ready ? TR("Key", "Finding the object…") : TR("Key", "Loading the network…"));
			const QString err = !segError_.isEmpty() ? segError_ : QString::fromStdString(s.error);
			if (!err.isEmpty())
				t += "\n" + TR("Key", "Could not: %1").arg(err);
		}
		if (segStatus_->text() != t)
			segStatus_->setText(t);
	}

	QPushButton *marks_ = nullptr, *objKind_ = nullptr, *objDel_ = nullptr, *objRecalc_ = nullptr, *objClear_ = nullptr;
	QListWidget *objects_ = nullptr;
	QLabel *segStatus_ = nullptr;
	QTimer *segTimer_ = nullptr;
	std::unique_ptr<myobs::AiSegmenter> seg_;
	int selObject_ = -1;
	bool segHave_ = false, segWant_ = false;
	QElapsedTimer segWantSince_;
	QElapsedTimer segIdle_;
	QPushButton *segOn_ = nullptr;
	bool segOnSilent_ = false;
	uint32_t segW_ = 0, segH_ = 0;
	uint64_t segGen_ = 1;
	std::vector<int> segPending_;
	QString segError_;

	QPushButton *viewSource_ = nullptr, *viewMatte_ = nullptr, *viewOverlay_ = nullptr, *pick_ = nullptr, *screen_ = nullptr, *tone_ = nullptr;
	QPushButton *delMask_ = nullptr, *curve_ = nullptr, *straight_ = nullptr, *delPoint_ = nullptr, *finish_ = nullptr;
	QLabel *status_ = nullptr, *zoomLabel_ = nullptr, *screenHex_ = nullptr;
	QWidget *chromaBox_ = nullptr, *lumaBox_ = nullptr, *maskProps_ = nullptr;
	knobui::Knob *range_ = nullptr, *soft_ = nullptr, *gain_ = nullptr, *balance_ = nullptr, *spill_ = nullptr, *spillLuma_ = nullptr, *noise_ = nullptr;
	knobui::Knob *lumaThr_ = nullptr, *lumaSoft_ = nullptr;
	knobui::Knob *choke_ = nullptr, *blur_ = nullptr, *clipB_ = nullptr, *clipW_ = nullptr, *feather_ = nullptr;
	QCheckBox *lumaInv_ = nullptr, *invert_ = nullptr, *maskOn_ = nullptr;
	QListWidget *masks_ = nullptr;
	QScrollArea *scroll_ = nullptr;
	KeyCanvas *canvas_ = nullptr;
	KeyGrab *grab_ = nullptr;
	QTimer applyTimer_, editing_;
	QString inputsSig_, extra_;
	OBSWeakSource extraSource_;
	bool filling_ = false;
};

/* the key of an input in the project file (none = no key) */
inline QJsonObject ToJson(obs_source_t *input)
{
	if (!myobs::HasInputKey(input))
		return QJsonObject();
	return QJsonDocument::fromJson(QByteArray::fromStdString(myobs::KeyToJson(myobs::InputKey(input)))).object();
}
inline void FromJson(obs_source_t *input, const QJsonObject &o)
{
	if (o.isEmpty())
		return;
	myobs::SetInputKey(input, myobs::KeyFromJson(QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString()));
}

/* command «key» (core/commands.cpp): key <input> [on|off|toggle|preset <name>|remove] */
inline void RegisterCommands(myobs::Switcher *sw, std::function<int(const myobs::CommandArgs &, size_t)> findInput, std::function<void()> saved)
{
	myobs::Commands().Register("key", [sw, findInput, saved](const myobs::CommandArgs &a) {
		const int i = findInput(a, 0);
		if (i < 0)
			return false;
		obs_source_t *src = sw->InputSource(i);
		const QString what = QString::fromStdString(myobs::ArgText(a, 1)).toLower();
		myobs::Key k = myobs::HasInputKey(src) ? myobs::InputKey(src) : myobs::KeyPreset(0);
		if (what.isEmpty() || what == "toggle" || what == "on" || what == "off" || what == "1" || what == "0") {
			const bool on = what == "on" || what == "1" ? true : what == "off" || what == "0" ? false : k.bypass;
			if (!myobs::HasInputKey(src) && !on)
				return true;
			k.bypass = !on;
		} else if (what == "preset") {
			const QString name = QString::fromStdString(myobs::ArgText(a, 2));
			bool found = false;
			for (int p = 0; p < myobs::kKeyPresets && !found; p++)
				if (name.compare(myobs::KeyPresetName(p), Qt::CaseInsensitive) == 0 ||
				    name.compare(QCoreApplication::translate("Core", myobs::KeyPresetName(p)), Qt::CaseInsensitive) == 0 || name == QString::number(p + 1)) {
					myobs::Key p2 = myobs::KeyPreset(p);
					p2.masks = k.masks;
					p2.bypass = k.bypass;
					k = p2;
					found = true;
				}
			if (!found) {
				const QJsonObject u = UserPresets();
				if (!u.contains(name))
					return false;
				myobs::Key p2 = myobs::KeyFromJson(u[name].toString().toStdString());
				p2.masks = k.masks;
				p2.bypass = k.bypass;
				k = p2;
			}
		} else if (what == "remove") {
			myobs::RemoveInputKey(src);
			if (saved)
				saved();
			return true;
		} else {
			return false;
		}
		myobs::SetInputKey(src, k);
		if (saved)
			saved();
		return true;
	});
}

/* ---- demo (CI screenshots): a green-screen picture of our own, keyed in the window ---- */

namespace demo {

struct Pic {
	gs_texture_t *tex = nullptr;
	uint32_t w = 0, h = 0;
};

/* a presenter on a green screen: head, shoulders, a light stand at the right, an uneven screen */
inline QImage Picture(int w, int h)
{
	QImage img(w, h, QImage::Format_RGBA8888);
	QPainter p(&img);
	p.setRenderHint(QPainter::Antialiasing, true);
	for (int y = 0; y < h; y += 4) /* the screen a little darker at the bottom and the sides */
		for (int x = 0; x < w; x += 4) {
			const double fx = (x - w * 0.5) / w, fy = (double)y / h;
			const double k = 1.0 - 0.25 * fx * fx * 2.0 - 0.12 * fy;
			p.fillRect(x, y, 4, 4, QColor((int)(58 * k), (int)(170 * k), (int)(72 * k)));
		}
	/* the light stand (to be cut by a garbage mask) */
	p.fillRect(QRectF(w * 0.86, h * 0.10, w * 0.018, h * 0.90), QColor(70, 72, 76));
	p.fillRect(QRectF(w * 0.83, h * 0.08, w * 0.075, h * 0.06), QColor(40, 40, 44));
	/* shoulders and body */
	QPainterPath body;
	body.moveTo(w * 0.22, h);
	body.cubicTo(w * 0.24, h * 0.72, w * 0.33, h * 0.64, w * 0.5, h * 0.63);
	body.cubicTo(w * 0.67, h * 0.64, w * 0.76, h * 0.72, w * 0.78, h);
	body.closeSubpath();
	p.fillPath(body, QColor(38, 52, 92));
	/* neck and head */
	p.setBrush(QColor(206, 150, 120));
	p.setPen(Qt::NoPen);
	p.drawRect(QRectF(w * 0.465, h * 0.52, w * 0.07, h * 0.13));
	p.drawEllipse(QPointF(w * 0.5, h * 0.40), w * 0.085, h * 0.17);
	/* hair: a soft dark cap, partly transparent at its edge (mixed with the screen) */
	QRadialGradient hair(QPointF(w * 0.5, h * 0.33), w * 0.11);
	hair.setColorAt(0.0, QColor(48, 34, 26));
	hair.setColorAt(0.78, QColor(48, 34, 26));
	hair.setColorAt(1.0, QColor(48, 34, 26, 0));
	p.setBrush(hair);
	p.drawEllipse(QPointF(w * 0.5, h * 0.30), w * 0.11, h * 0.12);
	p.end();
	return img;
}

inline void Register()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = "myobs_key_demo";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS key demo"; };
	info.create = [](obs_data_t *, obs_source_t *) -> void * {
		auto *p = new Pic();
		p->w = 1280;
		p->h = 720;
		const QImage img = Picture((int)p->w, (int)p->h);
		obs_enter_graphics();
		const uint8_t *data = img.constBits();
		p->tex = gs_texture_create(p->w, p->h, GS_RGBA, 1, &data, 0);
		obs_leave_graphics();
		return p;
	};
	info.destroy = [](void *d) {
		auto *p = static_cast<Pic *>(d);
		obs_enter_graphics();
		if (p->tex)
			gs_texture_destroy(p->tex);
		obs_leave_graphics();
		delete p;
	};
	info.get_width = [](void *d) { return static_cast<Pic *>(d)->w; };
	info.get_height = [](void *d) { return static_cast<Pic *>(d)->h; };
	info.video_render = [](void *d, gs_effect_t *effect) {
		auto *p = static_cast<Pic *>(d);
		if (!p->tex)
			return;
		const bool previous = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(true);
		gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), p->tex);
		gs_draw_sprite(p->tex, 0, p->w, p->h);
		gs_enable_framebuffer_srgb(previous);
	};
	obs_register_source(&info);
}

inline void Wait(int ms)
{
	QElapsedTimer t;
	t.start();
	while (t.elapsed() < ms)
		QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
}

/* Waits for new pictures of the key from the engine (at most `ms`): the demo takes no longer than the
 * engine needs, and every screenshot and check sees a drawn picture. Three of them: a picture is read
 * back one grab after it was drawn, so the first one after a change still holds what was there before. */
inline bool WaitPictures(KeyWindow *w, int pictures, int ms = 6000)
{
	const uint64_t want = w->Canvas()->Frames() + (uint64_t)pictures;
	QElapsedTimer t;
	t.start();
	while (t.elapsed() < ms && w->Canvas()->Frames() < want)
		QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
	Wait(60); /* the picture is painted */
	return w->Canvas()->Frames() >= want;
}

/* look(window, name): the demo's own check of a window (every setting in sight, no text cut) and its
 * screenshot <tag>_dlg_<name>.png */
inline void Run(QWidget *parent, myobs::Switcher *sw, const std::function<void(QDialog *, const QString &)> &look,
		const std::function<void(bool, const QString &)> &check)
{
	Register();
	OBSSourceAutoRelease src = obs_source_create_private("myobs_key_demo", "Green screen (demo)", nullptr);
	if (!src) {
		check(false, "key demo: the green-screen picture");
		return;
	}
	auto *w = new KeyWindow(sw, nullptr, parent);
	w->OpenSource(src, TR("Demo", "Presenter on a green screen"));
	const bool pictures = WaitPictures(w, 3);
	check(pictures && !w->Canvas()->SourceImage().isNull(), "key window: the engine's picture in the window");
	/* the eyedropper over a rectangle of the screen, like the operator */
	const bool pickedOk = w->Canvas()->PickRect(QRectF(0.05, 0.10, 0.10, 0.20));
	myobs::Key k = w->CurrentKey();
	k.bypass = false;
	k.spill = 1.0f;
	k.clipBlack = 0.04f;
	w->SetKey(k);
	check(pickedOk && k.screen[1] > k.screen[0] + 0.2f && k.screen[1] > k.screen[2] + 0.2f,
	      QString("key window: the eyedropper took the green of the screen (%1)").arg(QColor::fromRgbF(k.screen[0], k.screen[1], k.screen[2]).name()));
	w->SetView(2);
	WaitPictures(w, 3);
	look(w, "key_overlay");
	w->SetView(1);
	WaitPictures(w, 3);
	look(w, "key_matte");
	{ /* the matte: the screen black, the presenter white */
		const QImage m = w->Canvas()->ViewImage();
		auto grey = [&m](double x, double y) { return m.isNull() ? -1 : qRed(m.pixel((int)(x * (m.width() - 1)), (int)(y * (m.height() - 1)))); };
		const int bg = grey(0.08, 0.5), face = grey(0.5, 0.42), shirt = grey(0.5, 0.85), stand = grey(0.866, 0.6);
		check(bg >= 0 && bg <= 12 && face >= 243 && shirt >= 243, QString("key window: the matte - screen %1, face %2, shirt %3 (0..255)").arg(bg).arg(face).arg(shirt));
		check(stand >= 200, QString("key window: the light stand is not green, it stays before its mask (%1)").arg(stand));
	}
	/* a garbage mask around the light stand: Bezier at the top, straight along the frame */
	myobs::Key withMask = w->CurrentKey();
	myobs::KeyMask m;
	m.name = TR("Demo", "Light stand").toStdString();
	m.feather = 6.0f;
	auto pt = [](float x, float y, bool curve = false, float ox = 0, float oy = 0) {
		myobs::KeyPoint q;
		q.x = x;
		q.y = y;
		q.curve = curve;
		q.outX = ox;
		q.outY = oy;
		q.inX = -ox;
		q.inY = -oy;
		return q;
	};
	m.points = {pt(0.80f, 1.0f), pt(0.80f, 0.12f), pt(0.865f, 0.03f, true, 0.04f, 0.0f), pt(0.93f, 0.12f), pt(0.93f, 1.0f)};
	withMask.masks.push_back(m);
	myobs::KeyMask hold;
	hold.kind = myobs::MaskKind::Holdout;
	hold.name = TR("Demo", "Logo on the desk").toStdString();
	hold.points = {pt(0.40f, 0.90f, true, 0.0f, -0.04f), pt(0.50f, 0.80f, true, 0.05f, 0.0f), pt(0.60f, 0.90f, true, 0.0f, 0.04f), pt(0.50f, 0.98f, true, -0.05f, 0.0f)};
	withMask.masks.push_back(hold);
	w->SetKey(withMask);
	w->SelectMaskPoint(0, 2);
	{
		/* the stand's pixel until the mask is in it (at most 10 s): how many pictures that takes depends on the
		 * runner - a slow one (150 %, software renderer) is still showing the matte of before after three */
		auto standNow = [w]() {
			const QImage mm = w->Canvas()->ViewImage();
			return mm.isNull() ? -1 : qRed(mm.pixel((int)(0.866 * (mm.width() - 1)), (int)(0.6 * (mm.height() - 1))));
		};
		WaitPictures(w, 3);
		int stand = standNow();
		QElapsedTimer t;
		t.start();
		while ((stand < 0 || stand > 12) && t.elapsed() < 10000) {
			WaitPictures(w, 1, 1000);
			stand = standNow();
		}
		check(stand >= 0 && stand <= 12, QString("key window: the garbage mask removes the light stand (%1)").arg(stand));
	}
	w->SetView(0); /* the masks with their points and handles on the picture */
	WaitPictures(w, 3);
	look(w, "key_mask");
	/* every knob's number fits its field */
	QStringList narrow;
	for (QLineEdit *e : w->findChildren<QLineEdit *>("knobValue"))
		if (e->isVisibleTo(w) && e->fontMetrics().horizontalAdvance(e->text()) > e->contentsRect().width() - 4)
			narrow << e->text();
	check(narrow.isEmpty(), "key window: every knob's number fits its field" + (narrow.isEmpty() ? QString() : ": " + narrow.join(", ")));
	const myobs::Key saved = myobs::InputKey(src);
	check(saved.masks.size() == 2 && !saved.bypass && myobs::KeyFromJson(myobs::KeyToJson(saved)).masks[0].points.size() == 5,
	      "key window: the key with its masks is on the picture and saves");
	w->close();
	delete w;
}

} // namespace demo

} // namespace keyui
