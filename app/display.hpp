/* MyOBS: native libobs display inside a Qt widget (Windows), plus a holder that keeps a
 * monitor at the project format. Program mode draws the real output texture (transitions
 * included); Source mode draws one source. */
#pragma once

#include "thumbs.hpp"
#include "interact.hpp"
#include "gputime.hpp"
#include <obs.hpp>

#include <QLabel>
#include <QLayout>
#include <QList>
#include <QPointer>
#include <QRegion>
#include <QMoveEvent>
#include <QPaintEngine>
#include <QResizeEvent>
#include <QScreen>
#include <QShowEvent>
#include <QTimer>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#endif

class SourceDisplay : public QWidget {
public:
	/* Native: one source at its own size (not the canvas), letterboxed - the browser's «Взаимодействие» */
	enum class Mode { Program, Source, Thumbnail, Native };

	explicit SourceDisplay(Mode mode, QWidget *parent = nullptr) : QWidget(parent), mode_(mode)
	{
		setAttribute(Qt::WA_PaintOnScreen);
		setAttribute(Qt::WA_StaticContents);
		setAttribute(Qt::WA_NoSystemBackground);
		setAttribute(Qt::WA_OpaquePaintEvent);
		setAttribute(Qt::WA_DontCreateNativeAncestors);
		setAttribute(Qt::WA_NativeWindow);
		setMinimumSize(16, 16);
	}

	~SourceDisplay() override { DestroyDisplay(); }

	QPaintEngine *paintEngine() const override { return nullptr; }

	void SetSource(obs_source_t *source)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		weak_ = OBSGetWeakRef(source);
	}

	/* colour around the picture, as obs_display takes it: 0xAABBGGRR */
	void SetBackground(uint32_t abgr)
	{
		background_ = abgr;
		if (display_)
			obs_display_set_background_color(display_, abgr);
	}

	/* Extra GPU work done once per frame from this display (used for tile thumbnails). */
	void (*onFrame)() = nullptr;

	void DestroyDisplay()
	{
		if (display_) {
			obs_display_remove_draw_callback(display_, Draw, this);
			obs_display_destroy(display_);
			display_ = nullptr;
			hwnd_ = 0;
		}
	}

	/* Called by the window twice a second and on show/resize/move/DPI change: keeps the OBS display
	 * bound to the current native window and its swap chain exactly the size of that window in
	 * physical pixels. A display left on an old window handle, on another screen or switched off is
	 * exactly what shows up as a white monitor; a swap chain of another size than its window is
	 * stretched by Windows (picture out of shape, black bands) and leaves stripes of old pixels. */
	void Sync(bool visible)
	{
		if (!visible) {
			if (display_)
				obs_display_set_enabled(display_, false);
			return;
		}
		const quintptr hwnd = (quintptr)winId();
		QScreen *screen = window() ? window()->screen() : nullptr;
		if (display_ && (hwnd != hwnd_ || screen != screen_)) {
			blog(LOG_INFO, "[MyOBS Switcher] monitor window changed, recreating display");
			DestroyDisplay();
		}
		WatchAncestors();
		FixNativeGeometry();
		if (!display_)
			CreateDisplay();
		if (display_) {
			obs_display_set_enabled(display_, true);
			QSize s = PixelSize();
			if (s != size_) {
				obs_display_resize(display_, (uint32_t)s.width(), (uint32_t)s.height());
				size_ = s;
			}
		}
	}

	/* the size the swap chain has now (tests, demo) */
	QSize SwapSize() const { return size_; }

	/* physical pixels of the native window: Windows' own client rectangle (what DXGI presents into),
	 * else the widget size times the device pixel ratio */
	QSize PixelSize() const
	{
#ifdef _WIN32
		if (hwnd_ || testAttribute(Qt::WA_WState_Created)) {
			RECT rc = {};
			if (GetClientRect((HWND)winId(), &rc) && rc.right > 0 && rc.bottom > 0)
				return QSize((int)rc.right, (int)rc.bottom);
		}
#endif
		const qreal r = devicePixelRatioF();
		return QSize(std::max(1, (int)std::lround(width() * r)), std::max(1, (int)std::lround(height() * r)));
	}

	/* where the native window must be: the widget's place in its native parent (Qt's logical pixels) */
	QRect ExpectedNativeRect() const
	{
		QWidget *np = nativeParentWidget();
		return QRect(np ? mapTo(np, QPoint(0, 0)) : QPoint(0, 0), size());
	}

	/* where Qt has the native window now (the same coordinates) */
	QRect NativeRect() const
	{
		if (!testAttribute(Qt::WA_WState_Created) || !windowHandle())
			return {};
		return windowHandle()->geometry();
	}

protected:
	void showEvent(QShowEvent *event) override
	{
		QWidget::showEvent(event);
		SyncSoon();
	}

	void resizeEvent(QResizeEvent *event) override
	{
		QWidget::resizeEvent(event);
		Sync(isVisible());
	}

	void moveEvent(QMoveEvent *event) override
	{
		QWidget::moveEvent(event);
		SyncSoon();
	}

	bool event(QEvent *e) override
	{
		switch (e->type()) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
		case QEvent::DevicePixelRatioChange:
#endif
		case QEvent::ScreenChangeInternal:
		case QEvent::WinIdChange:
		case QEvent::ParentChange:
			SyncSoon();
			break;
		default:
			break;
		}
		return QWidget::event(e);
	}

#ifdef _WIN32
	/* the native window itself: resized by Windows (DPI change of the monitor, a parent moved) */
	bool nativeEvent(const QByteArray &type, void *message, qintptr *result) override
	{
		const MSG *msg = static_cast<const MSG *>(message);
		if (msg && (msg->message == WM_SIZE || msg->message == 0x02E3 /* WM_DPICHANGED_AFTERPARENT */ ||
			    msg->message == WM_DISPLAYCHANGE))
			SyncSoon();
		return QWidget::nativeEvent(type, message, result);
	}
#endif

private:
	void SyncSoon()
	{
		if (syncQueued_)
			return;
		syncQueued_ = true;
		QTimer::singleShot(0, this, [this]() {
			syncQueued_ = false;
			Sync(isVisible());
		});
	}

	/* Qt moves the native window of this widget only when the widget itself moves; when an ancestor
	 * moves or resizes (the monitor frame centred anew, the mixer pinned, the tiles scrolled) the native
	 * window - a child of the top-level window - stays where it was, and Windows' answer is even fed
	 * back into the widget's position. That left the stripes of old pixels next to the monitors, the
	 * stretched picture and covered buttons at 150 %. So: the widget back where its layout puts it, the
	 * native window exactly on it, and clipped to the part of it its ancestors show (scrolled tiles). */
	void FixNativeGeometry()
	{
#ifdef _WIN32
		if (!testAttribute(Qt::WA_WState_Created) || !isVisible())
			return;
		if (QWidget *p = parentWidget())
			if (QLayout *l = p->layout(); l && l->count() == 1 && l->indexOf(this) == 0) {
				const QRect g = l->contentsRect();
				if (g.isValid() && g != geometry())
					setGeometry(g);
			}
		HWND h = (HWND)winId();
		const QRect want = ExpectedNativeRect(), have = NativeRect();
		if (!have.isNull() && want != have) {
			/* as Qt itself places a native child that moved (QWidgetPrivate::setGeometry_sys) */
			if (geometryFixes_ < 3)
				blog(LOG_INFO, "[MyOBS Switcher] %s native window at %d,%d %dx%d instead of %d,%d %dx%d (scale %.2f): moved",
				     mode_ == Mode::Thumbnail ? "thumbnail" : "monitor", have.x(), have.y(), have.width(), have.height(),
				     want.x(), want.y(), want.width(), want.height(), devicePixelRatioF());
			geometryFixes_++;
			windowHandle()->setGeometry(want);
		}
		/* only the part the ancestors show (a tile half scrolled out of the tiles area) */
		const QRect vis = visibleRegion().boundingRect();
		const QRect clip = vis.isEmpty() ? QRect() : vis;
		if (clip != clip_) {
			clip_ = clip;
			if (clip == rect()) {
				SetWindowRgn(h, nullptr, TRUE);
			} else {
				const qreal r = devicePixelRatioF();
				SetWindowRgn(h,
					     CreateRectRgn((int)std::floor(clip.left() * r), (int)std::floor(clip.top() * r),
							   (int)std::ceil((clip.right() + 1) * r), (int)std::ceil((clip.bottom() + 1) * r)),
					     TRUE); /* the system owns the region from here */
			}
		}
#endif
	}

	/* moves and resizes of every ancestor up to the window: the native window must follow */
	void WatchAncestors()
	{
		for (QWidget *p = parentWidget(); p; p = p->parentWidget()) {
			if (!watched_.contains(p)) {
				p->installEventFilter(this);
				watched_.append(p);
			}
			if (p->isWindow())
				break;
		}
	}

	bool eventFilter(QObject *obj, QEvent *e) override
	{
		switch (e->type()) {
		case QEvent::Move:
		case QEvent::Resize:
		case QEvent::Show:
		case QEvent::Hide:
		case QEvent::LayoutRequest:
			SyncSoon();
			break;
		default:
			break;
		}
		return QWidget::eventFilter(obj, e);
	}

	void CreateDisplay()
	{
		if (display_ || !isVisible())
			return;
		QWindow *w = windowHandle();
		if (!w || !w->isExposed())
			return;
		QSize s = PixelSize();
		gs_init_data info = {};
		info.cx = (uint32_t)s.width();
		info.cy = (uint32_t)s.height();
		info.format = GS_BGRA;
		info.zsformat = GS_ZS_NONE;
		hwnd_ = (quintptr)winId();
#ifdef _WIN32
		info.window.hwnd = (HWND)hwnd_;
#endif
		display_ = obs_display_create(&info, background_);
		if (display_) {
			size_ = s;
			screen_ = window() ? window()->screen() : nullptr;
			obs_display_add_draw_callback(display_, Draw, this);
		} else {
			hwnd_ = 0;
			blog(LOG_WARNING, "[MyOBS Switcher] obs_display_create failed");
		}
	}

	/* Graphics thread. */
	static void Draw(void *param, uint32_t cx, uint32_t cy)
	{
		auto *self = static_cast<SourceDisplay *>(param);
		if (self->onFrame)
			self->onFrame();
		self->meter_.Begin();
		self->DrawInner(cx, cy);
		self->meter_.End();
	}

	void DrawInner(uint32_t cx, uint32_t cy)
	{
		SourceDisplay *self = this;
		obs_video_info ovi = {};
		if (!obs_get_video_info(&ovi) || ovi.base_width == 0 || ovi.base_height == 0 || cx == 0 || cy == 0)
			return;
		if (self->mode_ == Mode::Native) {
			OBSSource source;
			{
				std::lock_guard<std::mutex> lock(self->mutex_);
				source = OBSGetStrongRef(self->weak_);
			}
			const uint32_t sw = source ? obs_source_get_width(source) : 0, sh = source ? obs_source_get_height(source) : 0;
			const myobs::interact::Box b = myobs::interact::Letterbox(cx, cy, sw, sh);
			if (!b.Valid())
				return;
			gs_viewport_push();
			gs_projection_push();
			gs_ortho(0.0f, (float)sw, 0.0f, (float)sh, -100.0f, 100.0f);
			gs_set_viewport(b.x, b.y, b.w, b.h);
			obs_source_video_render(source);
			gs_projection_pop();
			gs_viewport_pop();
			return;
		}

		const double sx = (double)cx / ovi.base_width;
		const double sy = (double)cy / ovi.base_height;
		const double scale = std::min(sx, sy);
		const int w = (int)(ovi.base_width * scale);
		const int h = (int)(ovi.base_height * scale);
		const int x = ((int)cx - w) / 2;
		const int y = ((int)cy - h) / 2;

		gs_viewport_push();
		gs_projection_push();
		gs_ortho(0.0f, (float)ovi.base_width, 0.0f, (float)ovi.base_height, -100.0f, 100.0f);
		gs_set_viewport(x, y, w, h);

		if (self->mode_ == Mode::Program) {
			obs_render_main_texture();
		} else {
			OBSSource source;
			{
				std::lock_guard<std::mutex> lock(self->mutex_);
				source = OBSGetStrongRef(self->weak_);
			}
			if (source && self->mode_ == Mode::Thumbnail)
				Thumbs::Get().Draw(source, ovi.base_width, ovi.base_height);
			else if (source)
				obs_source_video_render(source);
		}

		gs_projection_pop();
		gs_viewport_pop();
	}

	Mode mode_;
	/* «Аналитика»: what this window costs the video card */
	myobs::gpu::Meter meter_{mode_ == Mode::Program     ? "display:program"
				 : mode_ == Mode::Thumbnail ? "display:tiles"
				 : mode_ == Mode::Native    ? "display:native"
							    : "display:source"};
	obs_display_t *display_ = nullptr;
	quintptr hwnd_ = 0;
	QScreen *screen_ = nullptr;
	QSize size_;
	bool syncQueued_ = false;
	QRect clip_ = QRect(-1, -1, 0, 0);
	QList<QPointer<QWidget>> watched_;
	uint32_t background_ = 0xFF0E0C0B; /* the theme's #0b0c0e (obs: 0xAABBGGRR) */
	int geometryFixes_ = 0;
	std::mutex mutex_;
	OBSWeakSource weak_;
};

/* ---------------------------------------------------------------------------------------- */
/* Monitor holder: title on top and the framed display below, the frame always kept at the  */
/* project format (16:9 or 9:16) and centred in whatever space the window gives it.          */

class AspectHolder : public QWidget {
public:
	AspectHolder(QLabel *title, QWidget *frame, QWidget *parent) : QWidget(parent), title_(title), frame_(frame)
	{
		title_->setParent(this);
		frame_->setParent(this);
		/* small enough that a 1080p screen at 150 % (720 points high) holds the whole window with the
		 * mixer pinned: the monitors give way first, the switching buttons never */
		setMinimumSize(160, 100);
	}

	/* border + margin of the frame on each side: the picture inside keeps the exact format */
	void SetInset(int px)
	{
		inset_ = std::max(0, px);
		Place();
	}

	/* widgets at the right end of the title row, over the right corner of the frame («● Запись», «● Эфир ▾»);
	 * a frame too narrow for the title and them: the title above, they on a row of their own under it */
	void SetTrailing(QWidget *w)
	{
		trailing_ = w;
		if (w) {
			w->setParent(this);
			w->show();
		}
		Place();
	}
	/* the holder beside this one (PREVIEW / PROGRAM): both frames start at the same height */
	void SetPeer(AspectHolder *peer) { peer_ = peer; }

	void SetAspect(double aspect)
	{
		if (aspect > 0.0 && std::abs(aspect - aspect_) > 1e-6) {
			aspect_ = aspect;
			Place();
		}
	}

protected:
	void resizeEvent(QResizeEvent *event) override
	{
		QWidget::resizeEvent(event);
		Place();
	}

private:
	/* the frame's size in a box of availW x (height - title) */
	QSize FrameSize(int availW, int availH) const
	{
		const int in2 = 2 * inset_;
		int w = availW;
		int h = (int)std::lround((w - in2) / aspect_) + in2;
		if (h > availH) {
			h = std::max(1, availH);
			w = (int)std::lround((h - in2) * aspect_) + in2;
		}
		return QSize(w, h);
	}
	/* the title row's height for a frame of width w: one row, or two when title and trailing do not fit */
	int TitleHeight(int frameW) const
	{
		const int label = title_->sizeHint().height() + 2;
		if (!trailing_)
			return label;
		const QSize t = trailing_->sizeHint();
		const bool oneRow = title_->sizeHint().width() + 8 + t.width() <= frameW;
		return oneRow ? std::max(label, t.height() + 2) : label + t.height() + 2;
	}
	int NeededTitleHeight() const
	{
		/* the frame as wide as the title row allows (one-row guess first, then the real height) */
		int titleH = TitleHeight(width());
		const QSize f = FrameSize(width(), std::max(1, height() - titleH));
		return TitleHeight(f.width());
	}

	void Place()
	{
		int titleH = NeededTitleHeight();
		if (peer_)
			titleH = std::max(titleH, peer_->NeededTitleHeight());
		const int availW = width();
		const int availH = std::max(1, height() - titleH);
		const int in2 = 2 * inset_;
		int w = availW;
		int h = (int)std::lround((w - in2) / aspect_) + in2;
		if (h > availH) {
			h = availH;
			w = (int)std::lround((h - in2) * aspect_) + in2;
		}
		const int x = (availW - w) / 2;
		const int y = titleH + (availH - h) / 2;
		frame_->setGeometry(x, y, w, h);
		titleH_ = titleH;
		if (peer_ && peer_->TitleHeightOf() != titleH) /* the other monitor follows (same top of the frames) */
			QMetaObject::invokeMethod(peer_, [p = QPointer<AspectHolder>(peer_)]() {
				if (p)
					p->Place();
			}, Qt::QueuedConnection);
		if (!trailing_) {
			title_->setGeometry(x, y - titleH, std::max(w, 1), titleH);
			return;
		}
		const QSize t = trailing_->sizeHint();
		const int labelH = title_->sizeHint().height() + 2;
		const bool oneRow = title_->sizeHint().width() + 8 + t.width() <= w;
		const int tx = std::max(0, x + w - t.width());
		if (oneRow) {
			title_->setGeometry(x, y - titleH, std::max(1, tx - x - 8), titleH);
			trailing_->setGeometry(tx, y - titleH + (titleH - t.height()) / 2, t.width(), t.height());
		} else {
			title_->setGeometry(x, y - titleH, std::max(w, 1), labelH);
			trailing_->setGeometry(tx, y - t.height() - 2, t.width(), t.height());
		}
	}
	int TitleHeightOf() const { return titleH_; }

public:
	/* the trailing widgets changed their width (a time appeared): the row again */
	void Relayout() { Place(); }

private:

	QLabel *title_;
	QWidget *frame_;
	QWidget *trailing_ = nullptr;
	AspectHolder *peer_ = nullptr;
	double aspect_ = 16.0 / 9.0;
	int inset_ = 0;
	int titleH_ = 0;
};

