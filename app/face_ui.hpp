/* «Лицо» window: face effects of an input (core/face.hpp) - beauty and masks following the faces.
 *
 * Left: the picture (Результат = the input with the effect, До = as it comes in, До | После = both, split by a
 * line you drag), zoom (wheel) and pan (middle or right button drag), «Точки» - the points the networks found.
 * Right: beauty sliders (each resets on right click or double click), the masks, how many faces, on / off.
 * The status line: the networks, where they run (video card / processor), their time, faces found.
 * The picture comes from the engine (~every frame, read back a frame later), never a native display. */
#pragma once

#include "i18n.hpp"
#include "knob.hpp"

#include <obs.hpp>
#include <graphics/graphics.h>
#include <graphics/vec4.h>

#include "commands.hpp"
#include "face.hpp"
#include "key_ui.hpp" /* the demo's picture (keyui::demo) */
#include "switcher.hpp"

#include <QElapsedTimer>

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <mutex>
#include <vector>

namespace faceui {

/* ---- the picture from the engine ---- */

class FaceGrab : public QObject {
public:
	explicit FaceGrab(QObject *parent) : QObject(parent) { obs_add_main_rendered_callback(Rendered, this); }
	~FaceGrab() override
	{
		obs_remove_main_rendered_callback(Rendered, this);
		obs_enter_graphics();
		if (tr_)
			gs_texrender_destroy(tr_);
		for (gs_stagesurf_t *s : stage_)
			if (s)
				gs_stagesurface_destroy(s);
		obs_leave_graphics();
	}
	void SetSource(obs_source_t *source)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		weak_ = OBSGetWeakRef(source);
		ready_[0] = ready_[1] = false;
	}
	void SetView(myobs::FaceView v, float split)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		view_ = v;
		split_ = split;
	}
	std::function<void(const QImage &)> onFrame;

private:
	static void Rendered(void *param) { static_cast<FaceGrab *>(param)->Render(); }
	void Render()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		frame_++;
		const int cur = (int)(frame_ & 1), prev = cur ^ 1;
		if (!pending_.load() && ready_[prev] && stage_[prev]) {
			uint8_t *data = nullptr;
			uint32_t ls = 0;
			QImage img;
			if (gs_stagesurface_map(stage_[prev], &data, &ls)) {
				img = QImage(data, (int)gs_stagesurface_get_width(stage_[prev]), (int)gs_stagesurface_get_height(stage_[prev]), (int)ls,
					     QImage::Format_RGBA8888_Premultiplied)
					      .copy();
				gs_stagesurface_unmap(stage_[prev]);
			}
			ready_[prev] = false;
			if (!img.isNull()) {
				pending_ = true;
				QPointer<FaceGrab> self(this);
				QMetaObject::invokeMethod(
					this,
					[self, img]() {
						if (!self)
							return;
						self->pending_ = false;
						if (self->onFrame)
							self->onFrame(img);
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
		const double scale = std::min(1.0, 960.0 / std::max(sw, sh));
		const uint32_t w = std::max(16u, (uint32_t)std::lround(sw * scale)), h = std::max(16u, (uint32_t)std::lround(sh * scale));
		if (!tr_)
			tr_ = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		gs_stagesurf_t *&st = stage_[cur];
		if (st && (gs_stagesurface_get_width(st) != w || gs_stagesurface_get_height(st) != h)) {
			gs_stagesurface_destroy(st);
			st = nullptr;
		}
		if (!st)
			st = gs_stagesurface_create(w, h, GS_RGBA);
		gs_texrender_reset(tr_);
		if (!st || !gs_texrender_begin(tr_, w, h))
			return;
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		myobs::DrawFaceView(source, view_, w, h, split_);
		gs_texrender_end(tr_);
		gs_stage_texture(st, gs_texrender_get_texture(tr_));
		ready_[cur] = true;
	}

	std::mutex mutex_;
	OBSWeakSource weak_;
	myobs::FaceView view_ = myobs::FaceView::Result;
	float split_ = 0.5f;
	uint64_t frame_ = 0;
	bool ready_[2] = {};
	std::atomic<bool> pending_{false};
	gs_texrender_t *tr_ = nullptr;
	gs_stagesurf_t *stage_[2] = {};
};

/* ---- the canvas: picture, zoom / pan, the points, the split line ---- */

class FaceCanvas : public QWidget {
public:
	explicit FaceCanvas(QWidget *parent) : QWidget(parent)
	{
		setObjectName("faceCanvas");
		setMinimumSize(480, 300);
		setMouseTracking(true);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	}
	std::function<void(float)> splitMoved;
	std::function<void()> zoomChanged;

	void SetImage(const QImage &img)
	{
		img_ = img;
		frames_++;
		update();
	}
	uint64_t Frames() const { return frames_; }
	const QImage &Image() const { return img_; }
	void SetFaces(const std::vector<myobs::FaceShape> &faces, uint32_t w, uint32_t h)
	{
		faces_ = faces;
		srcW_ = w;
		srcH_ = h;
		update();
	}
	void SetShowPoints(bool on)
	{
		points_ = on;
		update();
	}
	void SetSplit(bool on, float at)
	{
		splitOn_ = on;
		split_ = at;
		update();
	}
	void Fit()
	{
		fit_ = true;
		update();
		if (zoomChanged)
			zoomChanged();
	}
	void Zoom100()
	{
		const QRectF r = Target();
		if (img_.isNull() || !srcW_)
			return;
		const double want = srcW_;
		zoom_ = want / std::max(1.0, r.width()) * zoom_;
		fit_ = false;
		update();
		if (zoomChanged)
			zoomChanged();
	}
	double ZoomPercent() const
	{
		const QRectF r = Target();
		return srcW_ ? r.width() / srcW_ * 100.0 : 100.0;
	}

protected:
	QRectF FitRect() const
	{
		const double iw = srcW_ ? srcW_ : std::max(1, img_.width()), ih = srcH_ ? srcH_ : std::max(1, img_.height());
		const double s = std::min(width() / iw, height() / ih);
		return QRectF((width() - iw * s) / 2.0, (height() - ih * s) / 2.0, iw * s, ih * s);
	}
	QRectF Target() const
	{
		const QRectF f = FitRect();
		if (fit_)
			return f;
		const double w = f.width() * zoom_, h = f.height() * zoom_;
		return QRectF(width() / 2.0 - w / 2.0 + pan_.x(), height() / 2.0 - h / 2.0 + pan_.y(), w, h);
	}
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.fillRect(rect(), QColor(24, 25, 28));
		const QRectF t = Target();
		if (!img_.isNull()) {
			p.setRenderHint(QPainter::SmoothPixmapTransform, true);
			p.drawImage(t, img_);
		} else {
			p.setPen(QColor(150, 150, 150));
			p.drawText(rect(), Qt::AlignCenter | Qt::TextWordWrap, TR("Face", "Waiting for the picture…"));
		}
		if (splitOn_) {
			const double x = t.left() + t.width() * split_;
			p.setPen(QPen(QColor(255, 255, 255, 220), 2));
			p.drawLine(QPointF(x, t.top()), QPointF(x, t.bottom()));
			p.setPen(Qt::white);
			p.drawText(QRectF(t.left() + 6, t.top() + 4, 200, 20), TR("Face", "Before"));
			p.drawText(QRectF(t.right() - 206, t.top() + 4, 200, 20), Qt::AlignRight, TR("Face", "After"));
		}
		if (points_ && srcW_ && srcH_) {
			const double sx = t.width() / srcW_, sy = t.height() / srcH_;
			p.setPen(Qt::NoPen);
			for (const myobs::FaceShape &f : faces_) {
				p.setBrush(QColor(80, 230, 140, 200));
				for (const myobs::FacePoint &q : f.pts)
					p.drawEllipse(QPointF(t.left() + q.x * sx, t.top() + q.y * sy), 1.3, 1.3);
				const myobs::FaceAxes a = myobs::FaceAxesOf(f);
				p.setPen(QPen(QColor(255, 120, 80), 2));
				const QPointF o(t.left() + a.ox * sx, t.top() + a.oy * sy);
				p.drawLine(o, o + QPointF(a.exx * sx, a.exy * sy));
				p.setPen(QPen(QColor(80, 160, 255), 2));
				p.drawLine(o, o + QPointF(a.eyx * sx, a.eyy * sy));
				p.setPen(Qt::NoPen);
			}
		}
	}
	void wheelEvent(QWheelEvent *e) override
	{
		const QRectF before = Target();
		const double k = e->angleDelta().y() > 0 ? 1.2 : 1.0 / 1.2;
		if (fit_) {
			zoom_ = 1.0;
			pan_ = QPointF();
			fit_ = false;
		}
		const double nz = std::clamp(zoom_ * k, 0.1, 40.0);
		/* the point under the mouse stays */
		const QPointF m = e->position();
		const QPointF rel((m.x() - before.left()) / before.width(), (m.y() - before.top()) / before.height());
		zoom_ = nz;
		const QRectF after = Target();
		pan_ += QPointF(m.x() - (after.left() + rel.x() * after.width()), m.y() - (after.top() + rel.y() * after.height()));
		update();
		if (zoomChanged)
			zoomChanged();
	}
	void mousePressEvent(QMouseEvent *e) override
	{
		last_ = e->position();
		if (e->button() == Qt::MiddleButton || e->button() == Qt::RightButton) {
			panning_ = true;
			if (fit_) {
				zoom_ = 1.0;
				pan_ = QPointF();
				fit_ = false;
			}
		} else if (e->button() == Qt::LeftButton && splitOn_) {
			dragSplit_ = true;
			MoveSplit(e->position().x());
		}
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (panning_) {
			pan_ += e->position() - last_;
			last_ = e->position();
			update();
		} else if (dragSplit_) {
			MoveSplit(e->position().x());
		}
		if (splitOn_) {
			const QRectF t = Target();
			const double x = t.left() + t.width() * split_;
			setCursor(std::fabs(e->position().x() - x) < 8 || dragSplit_ ? Qt::SplitHCursor : Qt::ArrowCursor);
		}
	}
	void mouseReleaseEvent(QMouseEvent *) override
	{
		panning_ = false;
		dragSplit_ = false;
	}
	void mouseDoubleClickEvent(QMouseEvent *) override { Fit(); }

private:
	void MoveSplit(double x)
	{
		const QRectF t = Target();
		split_ = (float)std::clamp((x - t.left()) / std::max(1.0, t.width()), 0.0, 1.0);
		update();
		if (splitMoved)
			splitMoved(split_);
	}
	QImage img_;
	uint64_t frames_ = 0;
	std::vector<myobs::FaceShape> faces_;
	uint32_t srcW_ = 0, srcH_ = 0;
	bool points_ = false, splitOn_ = false;
	float split_ = 0.5f;
	bool fit_ = true, panning_ = false, dragSplit_ = false;
	double zoom_ = 1.0;
	QPointF pan_, last_;
};

/* ---- the window ---- */

class FaceWindow : public QDialog {
public:
	FaceWindow(myobs::Switcher *sw, std::function<void()> saved, QWidget *parent) : QDialog(parent), sw_(sw), saved_(std::move(saved))
	{
		setObjectName("faceWindow");
		if (!Instance())
			Instance() = this;
		auto *root = new QVBoxLayout(this);

		auto *top = new QHBoxLayout();
		top->addWidget(new QLabel(TR("Face", "Input:"), this));
		input_ = new QComboBox(this);
		input_->setMinimumWidth(180);
		top->addWidget(input_, 1);
		enabled_ = new QPushButton(TR("Face", "Face effect on"), this);
		enabled_->setObjectName("faceOn");
		enabled_->setCheckable(true);
		enabled_->setToolTip(TR("Face", "Off: the input goes everywhere without the face effect (the settings stay); the window still shows it"));
		enabled_->setStyleSheet("QPushButton:checked { background: #2f7d46; color: white; border: 1px solid #3ea85c; }");
		top->addWidget(enabled_);
		auto *reset = new QPushButton(TR("Face", "Reset settings"), this);
		reset->setToolTip(TR("Face", "All settings back to their defaults; no mask"));
		auto *remove = new QPushButton(TR("Face", "Remove the effect"), this);
		remove->setToolTip(TR("Face", "Take the face effect off the input"));
		top->addWidget(reset);
		top->addWidget(remove);
		root->addLayout(top);
		status_ = new QLabel(this);
		status_->setObjectName("faceStatus");
		status_->setWordWrap(true);
		status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
		root->addWidget(status_);

		auto *mid = new QHBoxLayout();
		auto *left = new QVBoxLayout();
		auto *viewBar = new QHBoxLayout();
		viewResult_ = new QPushButton(TR("Face", "Result"), this);
		viewBefore_ = new QPushButton(TR("Face", "Before"), this);
		viewSplit_ = new QPushButton(TR("Face", "Before | After"), this);
		viewResult_->setToolTip(TR("Face", "The input with the face effect"));
		viewBefore_->setToolTip(TR("Face", "The input as it comes in, without the effect"));
		viewSplit_->setToolTip(TR("Face", "Before on the left, after on the right: drag the line"));
		auto *views = new QButtonGroup(this);
		for (QPushButton *b : {viewResult_, viewBefore_, viewSplit_}) {
			b->setCheckable(true);
			views->addButton(b);
			viewBar->addWidget(b);
		}
		viewResult_->setChecked(true);
		points_ = new QCheckBox(TR("Face", "Points"), this);
		points_->setToolTip(TR("Face", "Show the 468 points of every face the networks follow, and the face's axes"));
		viewBar->addSpacing(10);
		viewBar->addWidget(points_);
		viewBar->addStretch(1);
		auto *fit = new QPushButton(TR("Face", "Fit"), this);
		auto *z100 = new QPushButton("100 %", this);
		zoomLabel_ = new QLabel(this);
		zoomLabel_->setMinimumWidth(zoomLabel_->fontMetrics().horizontalAdvance("3200 %") + 6);
		viewBar->addWidget(fit);
		viewBar->addWidget(z100);
		viewBar->addWidget(zoomLabel_);
		left->addLayout(viewBar);
		canvas_ = new FaceCanvas(this);
		left->addWidget(canvas_, 1);
		auto *help = new QLabel(TR("Face", "Wheel — zoom, middle or right button + drag — move, double click — fit. "
						   "Every slider: right click or double click — its default."),
					this);
		help->setWordWrap(true);
		help->setStyleSheet("color: #8a8f97;");
		left->addWidget(help);
		mid->addLayout(left, 1);

		auto *panel = new QWidget(this);
		auto *pv = new QVBoxLayout(panel);
		pv->setContentsMargins(0, 0, 4, 0);
		auto title = [&](const QString &t) {
			auto *l = new QLabel(QString("<b>%1</b>").arg(t.toHtmlEscaped()), panel);
			l->setWordWrap(true);
			pv->addWidget(l);
		};
		using knobui::Knob;
		using knobui::Spec;
		const myobs::FaceFx def;
		auto knob = [&](const QString &name, float dv, std::function<void(myobs::FaceFx &, float)> set, const QString &tip) {
			auto *k = new Knob(name, Spec{0, 100, dv * 100.0, 0, " %"}, panel, knobui::Look::Slider);
			k->SetToolTip(tip);
			k->onChanged = [this, set](double v) { Change([&](myobs::FaceFx &fx) { set(fx, (float)(v / 100.0)); }); };
			pv->addWidget(k);
			return k;
		};
		title(TR("Face", "Beauty"));
		smooth_ = knob(TR("Face", "Skin smoothing"), def.smooth, [](myobs::FaceFx &f, float v) { f.smooth = v; },
			       TR("Face", "Smooths the skin only (the face without eyes, brows and lips, where the colour is skin): edges and hair stay sharp"));
		even_ = knob(TR("Face", "Even tone"), def.even, [](myobs::FaceFx &f, float v) { f.even = v; },
			     TR("Face", "Evens out the skin's colour: redness and blotches go, the brightness stays"));
		bright_ = knob(TR("Face", "Brightening"), def.bright, [](myobs::FaceFx &f, float v) { f.bright = v; },
			       TR("Face", "Lifts the face a little, as a soft light in front of it"));
		sharp_ = knob(TR("Face", "Sharper eyes"), def.eyeSharp, [](myobs::FaceFx &f, float v) { f.eyeSharp = v; },
			      TR("Face", "Sharpens the eyes only"));
		slim_ = knob(TR("Face", "Slimmer face"), def.slim, [](myobs::FaceFx &f, float v) { f.slim = v; },
			     TR("Face", "Pulls the cheeks and the jaw in a little (a smooth warp that follows the face)"));
		eyes_ = knob(TR("Face", "Bigger eyes"), def.eyes, [](myobs::FaceFx &f, float v) { f.eyes = v; },
			     TR("Face", "Enlarges the eyes a little (a smooth warp around each eye)"));
		auto *noBeauty = new QPushButton(TR("Face", "No beauty (all to 0)"), panel);
		noBeauty->setToolTip(TR("Face", "All beauty sliders to zero: only the mask stays"));
		pv->addWidget(noBeauty);
		pv->addSpacing(8);
		title(TR("Face", "Mask"));
		auto *mg = new QGridLayout();
		auto *maskGroup = new QButtonGroup(this);
		for (int i = 0; i < myobs::kFaceMaskKinds; i++) {
			auto *b = new QPushButton(QCoreApplication::translate("Core", myobs::FaceMaskName((myobs::FaceMaskKind)i)), panel);
			b->setCheckable(true);
			b->setObjectName(QString("faceMask_%1").arg(myobs::FaceMaskKey((myobs::FaceMaskKind)i)));
			b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
			b->setStyleSheet("QPushButton { text-align: center; padding: 4px; } QPushButton:checked { background: #35507a; color: white; }");
			maskGroup->addButton(b, i);
			maskButtons_.push_back(b);
			mg->addWidget(b, i / 2, i % 2);
		}
		pv->addLayout(mg);
		opacity_ = knob(TR("Face", "Mask opacity"), def.maskOpacity, [](myobs::FaceFx &f, float v) { f.maskOpacity = v; },
				TR("Face", "How solid the mask is"));
		pv->addSpacing(8);
		title(TR("Face", "Faces"));
		auto *fr = new QHBoxLayout();
		auto *fl = new QLabel(TR("Face", "Follow up to:"), panel);
		fl->setWordWrap(true);
		fr->addWidget(fl);
		maxFaces_ = new QComboBox(panel);
		for (int i = 1; i <= myobs::kMaxFaces; i++)
			maxFaces_->addItem(QString::number(i), i);
		maxFaces_->setToolTip(TR("Face", "How many faces get the effect (the largest ones). Each face costs one more pass of the network"));
		fr->addWidget(maxFaces_);
		fr->addStretch(1);
		pv->addLayout(fr);
		auto *about = new QLabel(TR("Face", "Networks: MediaPipe BlazeFace (finds faces) and Face Mesh, 468 points (follows them) - Google, Apache-2.0. "
						    "They run on the video card (DirectML) or the processor; the picture is not delayed."),
					 panel);
		about->setWordWrap(true);
		about->setStyleSheet("color: #8a8f97;");
		pv->addWidget(about);
		pv->addStretch(1);
		auto *scroll = new QScrollArea(this);
		scroll->setWidget(panel);
		scroll->setWidgetResizable(true);
		scroll->setMinimumWidth(380);
		scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		mid->addWidget(scroll);
		root->addLayout(mid, 1);

		grab_ = new FaceGrab(this);
		grab_->onFrame = [this](const QImage &img) { canvas_->SetImage(img); };
		canvas_->splitMoved = [this](float s) {
			split_ = s;
			grab_->SetView(View(), split_);
		};
		canvas_->zoomChanged = [this]() { zoomLabel_->setText(QString("%1 %").arg(std::lround(canvas_->ZoomPercent()))); };
		connect(fit, &QPushButton::clicked, this, [this]() { canvas_->Fit(); });
		connect(z100, &QPushButton::clicked, this, [this]() { canvas_->Zoom100(); });
		for (QPushButton *b : {viewResult_, viewBefore_, viewSplit_})
			connect(b, &QPushButton::toggled, this, [this](bool on) {
				if (on)
					ViewChanged();
			});
		connect(points_, &QCheckBox::toggled, this, [this](bool on) { canvas_->SetShowPoints(on); });
		connect(input_, &QComboBox::currentIndexChanged, this, [this]() {
			if (!filling_)
				Load();
		});
		connect(enabled_, &QPushButton::toggled, this, [this](bool on) {
			if (!filling_)
				Change([on](myobs::FaceFx &f) { f.bypass = !on; });
		});
		connect(reset, &QPushButton::clicked, this, [this]() {
			Change([](myobs::FaceFx &f) {
				const bool off = f.bypass;
				f = myobs::FaceFx();
				f.bypass = off;
			});
		});
		connect(noBeauty, &QPushButton::clicked, this, [this]() {
			Change([](myobs::FaceFx &f) { f.smooth = f.even = f.bright = f.eyeSharp = f.slim = f.eyes = 0.0f; });
		});
		connect(remove, &QPushButton::clicked, this, [this]() {
			if (obs_source_t *s = Source())
				myobs::RemoveInputFace(s);
			if (saved_)
				saved_();
			Load();
		});
		connect(maskGroup, &QButtonGroup::idClicked, this, [this](int id) { Change([id](myobs::FaceFx &f) { f.mask = (myobs::FaceMaskKind)id; }); });
		connect(maxFaces_, &QComboBox::currentIndexChanged, this, [this]() {
			if (!filling_)
				Change([this](myobs::FaceFx &f) { f.maxFaces = maxFaces_->currentData().toInt(); });
		});
		saveTimer_.setSingleShot(true);
		saveTimer_.setInterval(600);
		connect(&saveTimer_, &QTimer::timeout, this, [this]() {
			if (saved_)
				saved_();
		});
		statusTimer_.setInterval(400);
		connect(&statusTimer_, &QTimer::timeout, this, [this]() { Tick(); });
		resize(1360, 860);
	}
	~FaceWindow() override
	{
		if (Instance() == this)
			Instance() = nullptr;
	}
	static FaceWindow *&Instance()
	{
		static FaceWindow *w = nullptr;
		return w;
	}

	void Open(int index)
	{
		extraSource_ = nullptr;
		FillInputs(sw_->InputSource(index));
		Load();
		show();
		raise();
		activateWindow();
	}
	/* any source (the demo: a picture that is not an input) */
	void OpenSource(obs_source_t *source, const QString &name)
	{
		extraSource_ = OBSGetWeakRef(source);
		filling_ = true;
		input_->clear();
		input_->addItem("0  " + name, -2);
		filling_ = false;
		Load();
		show();
		raise();
	}
	obs_source_t *Source() const
	{
		const int i = input_->currentData().toInt();
		if (i == -2) {
			OBSSource s = OBSGetStrongRef(extraSource_);
			return s; /* the caller keeps its own reference (the demo) */
		}
		return i >= 0 && i < sw_->InputCount() ? sw_->InputSource(i) : nullptr;
	}
	/* tests / demo drive the window like the operator */
	FaceCanvas *Canvas() const { return canvas_; }
	const myobs::FaceFx &Current() const { return fx_; }
	void Set(const myobs::FaceFx &fx)
	{
		Change([&fx](myobs::FaceFx &f) { f = fx; });
	}
	void SetView(int v)
	{
		(v == 0 ? viewResult_ : v == 1 ? viewBefore_ : viewSplit_)->setChecked(true);
		ViewChanged();
	}
	QString StatusText() const { return status_->text(); }

protected:
	void hideEvent(QHideEvent *e) override
	{
		grab_->SetSource(nullptr);
		statusTimer_.stop();
		if (saveTimer_.isActive()) {
			saveTimer_.stop();
			if (saved_)
				saved_();
		}
		QDialog::hideEvent(e);
	}
	void showEvent(QShowEvent *e) override
	{
		grab_->SetSource(Source());
		statusTimer_.start();
		QDialog::showEvent(e);
	}

private:
	myobs::FaceView View() const
	{
		return viewBefore_->isChecked() ? myobs::FaceView::Before : viewSplit_->isChecked() ? myobs::FaceView::Split : myobs::FaceView::Result;
	}
	void ViewChanged()
	{
		grab_->SetView(View(), split_);
		canvas_->SetSplit(View() == myobs::FaceView::Split, split_);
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
	}
	void Load()
	{
		obs_source_t *s = Source();
		if (s && !myobs::HasInputFace(s)) { /* a new effect starts off: the picture on air changes only when switched on */
			myobs::FaceFx fx;
			fx.bypass = true;
			myobs::SetInputFace(s, fx);
		}
		fx_ = s ? myobs::InputFace(s) : myobs::FaceFx();
		grab_->SetSource(isVisible() ? s : nullptr);
		setWindowTitle(TR("Face", "Face — %1").arg(input_->currentText().section("  ", 1)));
		canvas_->Fit();
		Fill();
		Tick();
	}
	void Fill()
	{
		filling_ = true;
		enabled_->setChecked(!fx_.bypass);
		smooth_->SetValue(fx_.smooth * 100.0);
		even_->SetValue(fx_.even * 100.0);
		bright_->SetValue(fx_.bright * 100.0);
		sharp_->SetValue(fx_.eyeSharp * 100.0);
		slim_->SetValue(fx_.slim * 100.0);
		eyes_->SetValue(fx_.eyes * 100.0);
		opacity_->SetValue(fx_.maskOpacity * 100.0);
		for (int i = 0; i < (int)maskButtons_.size(); i++)
			maskButtons_[(size_t)i]->setChecked(i == (int)fx_.mask);
		maxFaces_->setCurrentIndex(std::clamp(fx_.maxFaces, 1, myobs::kMaxFaces) - 1);
		filling_ = false;
	}
	void Change(const std::function<void(myobs::FaceFx &)> &edit)
	{
		if (filling_)
			return;
		edit(fx_);
		if (obs_source_t *s = Source())
			myobs::SetInputFace(s, fx_);
		Fill();
		saveTimer_.start();
	}
	void Tick()
	{
		obs_source_t *s = Source();
		myobs::FaceStatus st;
		const bool has = s && myobs::InputFaceStatus(s, st);
		std::vector<myobs::FaceShape> faces;
		uint32_t w = 0, h = 0;
		if (has && myobs::InputFaces(s, faces, w, h))
			canvas_->SetFaces(faces, w, h);
		QString t;
		if (!has) {
			t = TR("Face", "No face effect on this input");
		} else if (!st.error.empty() && !st.ready) {
			t = TR("Face", "The networks did not start: %1").arg(QString::fromStdString(st.error));
		} else if (!st.ready) {
			t = TR("Face", "Starting the networks… (%1)").arg(QString::fromStdString(st.model));
		} else {
			t = TR("Face", "%1 · %2 · %3 ms a frame · %4 frames/s · faces: %5")
				    .arg(QString::fromStdString(st.model))
				    .arg(st.gpu ? TR("Face", "video card (DirectML)") : TR("Face", "processor"))
				    .arg(st.ms, 0, 'f', 1)
				    .arg(st.fps, 0, 'f', 0)
				    .arg(st.faces);
			if (st.dropped)
				t += TR("Face", " · skipped frames: %1").arg(st.dropped);
			if (!st.error.empty())
				t += " · " + QString::fromStdString(st.error);
		}
		if (has && fx_.bypass)
			t += TR("Face", " · the effect is off on air");
		status_->setText(t);
		zoomLabel_->setText(QString("%1 %").arg(std::lround(canvas_->ZoomPercent())));
	}

	myobs::Switcher *sw_;
	std::function<void()> saved_;
	OBSWeakSource extraSource_;
	myobs::FaceFx fx_;
	QComboBox *input_ = nullptr, *maxFaces_ = nullptr;
	QPushButton *enabled_ = nullptr, *viewResult_ = nullptr, *viewBefore_ = nullptr, *viewSplit_ = nullptr;
	QCheckBox *points_ = nullptr;
	QLabel *status_ = nullptr, *zoomLabel_ = nullptr;
	FaceCanvas *canvas_ = nullptr;
	FaceGrab *grab_ = nullptr;
	knobui::Knob *smooth_ = nullptr, *even_ = nullptr, *bright_ = nullptr, *sharp_ = nullptr, *slim_ = nullptr, *eyes_ = nullptr, *opacity_ = nullptr;
	std::vector<QPushButton *> maskButtons_;
	QTimer saveTimer_, statusTimer_;
	float split_ = 0.5f;
	bool filling_ = false;
};

/* the face effect of an input in the project file (none = no effect) */
inline QJsonObject ToJson(obs_source_t *input)
{
	if (!myobs::HasInputFace(input))
		return QJsonObject();
	return QJsonDocument::fromJson(QByteArray::fromStdString(myobs::FaceToJson(myobs::InputFace(input)))).object();
}
inline void FromJson(obs_source_t *input, const QJsonObject &o)
{
	if (o.isEmpty())
		return;
	myobs::SetInputFace(input, myobs::FaceFromJson(QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString()));
}

/* command «face» (core/commands.cpp): face <input> [on|off|toggle|mask <none|sunglasses|carnival|cat|crown|moustache|medical>|remove] */
inline void RegisterCommands(myobs::Switcher *sw, std::function<int(const myobs::CommandArgs &, size_t)> findInput, std::function<void()> saved)
{
	myobs::Commands().Register("face", [sw, findInput, saved](const myobs::CommandArgs &a) {
		const int i = findInput(a, 0);
		if (i < 0)
			return false;
		obs_source_t *src = sw->InputSource(i);
		const QString what = QString::fromStdString(myobs::ArgText(a, 1)).toLower();
		myobs::FaceFx fx = myobs::HasInputFace(src) ? myobs::InputFace(src) : myobs::FaceFx();
		if (what.isEmpty() || what == "toggle" || what == "on" || what == "off" || what == "1" || what == "0") {
			const bool on = what == "on" || what == "1" ? true : what == "off" || what == "0" ? false : (myobs::HasInputFace(src) ? fx.bypass : true);
			if (!myobs::HasInputFace(src) && !on)
				return true;
			fx.bypass = !on;
		} else if (what == "mask") {
			const QString name = QString::fromStdString(myobs::ArgText(a, 2)).toLower();
			bool found = false;
			for (int k = 0; k < myobs::kFaceMaskKinds && !found; k++) {
				const auto kind = (myobs::FaceMaskKind)k;
				if (name == myobs::FaceMaskKey(kind) || name.compare(myobs::FaceMaskName(kind), Qt::CaseInsensitive) == 0 ||
				    name.compare(QCoreApplication::translate("Core", myobs::FaceMaskName(kind)), Qt::CaseInsensitive) == 0) {
					fx.mask = kind;
					found = true;
				}
			}
			if (!found)
				return false;
			if (!myobs::HasInputFace(src))
				fx.bypass = false; /* a mask asked by a command is meant to be seen */
		} else if (what == "remove") {
			myobs::RemoveInputFace(src);
			if (saved)
				saved();
			return true;
		} else {
			return false;
		}
		myobs::SetInputFace(src, fx);
		if (saved)
			saved();
		return true;
	});
}

/* ---- demo (CI screenshots): the key demo's presenter with a synthetic face set on the drawn head (no real face,
 * no networks' guess): the masks and the window as the operator sees them ---- */
namespace demo {

inline bool WaitPictures(FaceWindow *w, int pictures, int ms = 6000)
{
	const uint64_t want = w->Canvas()->Frames() + (uint64_t)pictures;
	QElapsedTimer t;
	t.start();
	while (t.elapsed() < ms && w->Canvas()->Frames() < want)
		QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
	keyui::demo::Wait(60);
	return w->Canvas()->Frames() >= want;
}

inline void Run(QWidget *parent, myobs::Switcher *sw, const std::function<void(QDialog *, const QString &)> &look,
		const std::function<void(bool, const QString &)> &check)
{
	keyui::demo::Register();
	OBSSourceAutoRelease src = obs_source_create_private("myobs_key_demo", "Face (demo)", nullptr);
	if (!src) {
		check(false, "face demo: the picture");
		return;
	}
	auto *w = new FaceWindow(sw, nullptr, parent);
	w->OpenSource(src, TR("Demo", "Presenter on a green screen"));
	/* the drawn head (keyui::demo::Picture, 1280 x 720): an ellipse at (0.5, 0.40) of 0.085 x 0.17 of the frame */
	myobs::SetInputTestFaces(src, {myobs::SyntheticFace(640.0f, 262.0f, 96.0f)});
	myobs::FaceFx fx;
	fx.mask = myobs::FaceMaskKind::Sunglasses;
	w->Set(fx);
	const bool pictures = WaitPictures(w, 4);
	check(pictures && !w->Canvas()->Image().isNull(), "face window: the engine's picture in the window");
	check(myobs::WaitInputFaces(src, 1, 5000), "face window: the (synthetic) face is followed");
	WaitPictures(w, 3);
	look(w, "face_sunglasses");
	const char *shots[][2] = {{"carnival", "face_carnival"}, {"cat", "face_cat"}, {"crown", "face_crown"}, {"medical", "face_medical"}};
	for (auto &sh : shots) {
		fx.mask = myobs::FaceMaskFromKey(sh[0]);
		w->Set(fx);
		WaitPictures(w, 3);
		look(w, sh[1]);
	}
	fx.mask = myobs::FaceMaskKind::Moustache;
	fx.eyes = 0.6f;
	fx.slim = 0.5f;
	w->Set(fx);
	w->SetView(2);
	WaitPictures(w, 3);
	look(w, "face_split");
	check(!w->StatusText().isEmpty(), "face window: the status line says what runs (" + w->StatusText() + ")");
	myobs::SetInputTestFaces(src, {});
	w->hide();
	delete w;
}

} // namespace demo

} // namespace faceui
