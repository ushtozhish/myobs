/* Browser input (obs-browser, CEF): «Взаимодействие» - the operator works with the page itself, as in
 * OBS Studio: logs in, presses play, closes a cookie banner, scrolls.
 *
 * The window shows the browser source live at its own size (scaled down to fit the screen; at 150 %
 * Windows scaling a 1920 px page is 1920 physical pixels, not 1920 Qt points) on a native display, and
 * passes the mouse (move, buttons, double click, wheel), the keyboard (Windows virtual key and scan
 * code plus the typed text: Cyrillic, dead keys, IME) and the focus to the page. Points map to the
 * page's pixels with the same letterbox the display draws with (core/interact.hpp).
 * While this window is active the MyOBS hot keys do not fire (settings.hpp: they live only in the main
 * window), so Space, Enter and digits type into the page and never cut the program.
 *
 * Opened from the tile menu, Alt + double click on the tile's picture, the input's properties and the
 * command «browser/interact <input>». «Управлять страницей прямо на мониторе PREVIEW»: with that on,
 * Ctrl + mouse on the Preview monitor goes to the page of a browser input that is in Preview.
 *
 * obs-browser offers no history (Назад / Вперёд) and no DevTools for its pages (off-screen CEF, no
 * debugging port): the window has «Обновить» and the page size; nothing it cannot do. */
#pragma once

#include "i18n.hpp"

#include "display.hpp"
#include "interact.hpp"

#include <obs.hpp>
#include <graphics/matrix4.h>
#include <graphics/vec3.h>

#include <QApplication>
#include <QCheckBox>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QList>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidget>

#include <cstring>
#include <functional>

namespace browserui {

inline bool IsBrowser(obs_source_t *source)
{
	const char *id = source ? obs_source_get_unversioned_id(source) : nullptr;
	return id && std::strcmp(id, "browser_source") == 0;
}

/* the page again, without the cache (the plugin's own button «refreshnocache») */
inline void Refresh(obs_source_t *source)
{
	if (!IsBrowser(source))
		return;
	obs_properties_t *props = obs_source_properties(source);
	if (obs_property_t *p = props ? obs_properties_get(props, "refreshnocache") : nullptr)
		obs_property_button_clicked(p, source);
	obs_properties_destroy(props);
}

/* «Ctrl + мышь на мониторе PREVIEW управляет страницей» (this computer) */
inline bool PreviewControl()
{
	return QSettings().value("browser/previewInteract", false).toBool();
}
inline void SetPreviewControl(bool on)
{
	QSettings().setValue("browser/previewInteract", on);
}

inline uint32_t KeyModifiers(Qt::KeyboardModifiers m)
{
	using namespace myobs::interact;
	uint32_t f = 0;
	if (m & Qt::ShiftModifier)
		f |= kShift;
	if (m & Qt::ControlModifier)
		f |= kControl;
	if (m & Qt::AltModifier)
		f |= kAlt;
	if (m & Qt::MetaModifier)
		f |= kCommand;
	if (m & Qt::KeypadModifier)
		f |= kKeyPad;
	return f;
}

inline uint32_t MouseModifiers(Qt::KeyboardModifiers m, Qt::MouseButtons b)
{
	using namespace myobs::interact;
	uint32_t f = KeyModifiers(m) & ~(uint32_t)kKeyPad;
	if (b & Qt::LeftButton)
		f |= kMouseLeft;
	if (b & Qt::MiddleButton)
		f |= kMouseMiddle;
	if (b & Qt::RightButton)
		f |= kMouseRight;
	return f;
}

/* Qt button -> obs_mouse_button_type; -1 = not one the page takes */
inline int32_t MouseButton(Qt::MouseButton b)
{
	return b == Qt::LeftButton ? MOUSE_LEFT : b == Qt::MiddleButton ? MOUSE_MIDDLE : b == Qt::RightButton ? MOUSE_RIGHT : -1;
}

/* wheel: Windows' 120 per notch (what Chromium takes), a touchpad's own pixels when it gives them */
inline QPoint WheelDelta(const QWheelEvent *e)
{
	return !e->pixelDelta().isNull() ? e->pixelDelta() : e->angleDelta();
}

/* ---- the page itself: a native display of the source that passes the input on ---- */

class InteractView : public SourceDisplay {
public:
	InteractView(obs_source_t *source, QWidget *parent) : SourceDisplay(Mode::Native, parent), src_(OBSGetWeakRef(source))
	{
		SetSource(source);
		setMouseTracking(true);
		setFocusPolicy(Qt::StrongFocus);
		setAttribute(Qt::WA_InputMethodEnabled);
		setAttribute(Qt::WA_KeyCompression, false);
		setCursor(Qt::ArrowCursor);
		setMinimumSize(160, 90);
	}

	~InteractView() override { Release(); }

	OBSSource Source() const { return OBSGetStrongRef(src_); }

	/* the window closes: the page loses the focus and the pointer */
	void Release()
	{
		if (released_)
			return;
		released_ = true;
		if (OBSSource s = Source()) {
			obs_mouse_event e = {};
			obs_source_send_mouse_move(s, &e, true);
			obs_source_send_focus(s, false);
		}
	}

	void SendFocus(bool on)
	{
		if (OBSSource s = Source())
			obs_source_send_focus(s, on);
	}

	/* physical pixels of the display (what the picture is letterboxed into) */
	QSize Pixels() const
	{
		const QSize s = SwapSize();
		return s.isValid() && !s.isEmpty() ? s : PixelSize();
	}

	/* a point of this widget -> the page's pixel; false outside the picture */
	bool Map(const QPointF &p, int32_t &x, int32_t &y) const
	{
		OBSSource s = Source();
		if (!s || width() <= 0 || height() <= 0)
			return false;
		const QSize px = Pixels();
		return myobs::interact::ToSource(p.x(), p.y(), (double)px.width() / width(), (double)px.height() / height(),
						 (uint32_t)px.width(), (uint32_t)px.height(), obs_source_get_width(s),
						 obs_source_get_height(s), x, y);
	}

	/* the page's pixel -> a point of this widget (its centre; the demo clicks a button of the page) */
	QPointF FromSource(double x, double y) const
	{
		OBSSource s = Source();
		const QSize px = Pixels();
		const myobs::interact::Box b =
			myobs::interact::Letterbox((uint32_t)px.width(), (uint32_t)px.height(), s ? obs_source_get_width(s) : 0,
						   s ? obs_source_get_height(s) : 0);
		if (!b.Valid() || px.width() <= 0 || px.height() <= 0)
			return {};
		const double sx = (b.x + (x + 0.5) * b.w / obs_source_get_width(s)) * width() / px.width();
		const double sy = (b.y + (y + 0.5) * b.h / obs_source_get_height(s)) * height() / px.height();
		return QPointF(sx, sy);
	}

	/* the last pixel the pointer was over (shown in the window) */
	std::function<void(int32_t, int32_t, bool)> onPointer;

protected:
	bool event(QEvent *e) override
	{
		/* every key is the page's: no shortcut of the program takes it first */
		if (e->type() == QEvent::ShortcutOverride) {
			e->accept();
			return true;
		}
		return SourceDisplay::event(e);
	}

	/* Tab and Shift+Tab move the focus inside the page, not out of it */
	bool focusNextPrevChild(bool) override { return false; }

	void mousePressEvent(QMouseEvent *e) override
	{
		setFocus(Qt::MouseFocusReason);
		SendFocus(true);
		clicks_ = 1;
		Click(e, false);
	}
	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		clicks_ = 2; /* the page's «dblclick» comes with the second button-up */
		Click(e, false);
	}
	void mouseReleaseEvent(QMouseEvent *e) override
	{
		Click(e, true);
		clicks_ = 1;
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		obs_mouse_event m = {};
		const bool inside = Map(e->position(), m.x, m.y);
		m.modifiers = MouseModifiers(e->modifiers(), e->buttons());
		if (OBSSource s = Source())
			obs_source_send_mouse_move(s, &m, !inside && !e->buttons());
		if (onPointer)
			onPointer(m.x, m.y, inside);
	}
	void leaveEvent(QEvent *e) override
	{
		if (OBSSource s = Source()) {
			obs_mouse_event m = {};
			obs_source_send_mouse_move(s, &m, true);
		}
		if (onPointer)
			onPointer(0, 0, false);
		SourceDisplay::leaveEvent(e);
	}
	void wheelEvent(QWheelEvent *e) override
	{
		obs_mouse_event m = {};
		Map(e->position(), m.x, m.y);
		m.modifiers = MouseModifiers(e->modifiers(), e->buttons());
		const QPoint d = WheelDelta(e);
		if (OBSSource s = Source())
			obs_source_send_mouse_wheel(s, &m, d.x(), d.y());
		e->accept();
	}

	void keyPressEvent(QKeyEvent *e) override { Key(e, false); }
	void keyReleaseEvent(QKeyEvent *e) override { Key(e, true); }

	/* IME (and other input methods): the committed text, one character after another */
	void inputMethodEvent(QInputMethodEvent *e) override
	{
		const QString text = e->commitString();
		for (int i = 0; i < text.size();) {
			const int n = text.at(i).isHighSurrogate() && i + 1 < text.size() ? 2 : 1;
			const QByteArray utf8 = text.mid(i, n).toUtf8();
			SendText(utf8, 0xE5 /* VK_PROCESSKEY, as Windows reports keys an IME handled */, 0);
			i += n;
		}
		e->accept();
	}
	QVariant inputMethodQuery(Qt::InputMethodQuery q) const override
	{
		if (q == Qt::ImEnabled)
			return true;
		if (q == Qt::ImCursorRectangle || q == Qt::ImAnchorRectangle)
			return QRect(lastPoint_.toPoint(), QSize(1, 20)); /* the candidate list near the pointer */
		return SourceDisplay::inputMethodQuery(q);
	}

	void focusInEvent(QFocusEvent *e) override
	{
		SendFocus(true);
		SourceDisplay::focusInEvent(e);
	}
	void focusOutEvent(QFocusEvent *e) override
	{
		/* a popup of our own (the menu of a combo) is not the page losing the focus */
		if (e->reason() != Qt::PopupFocusReason)
			SendFocus(false);
		SourceDisplay::focusOutEvent(e);
	}

private:
	void Click(QMouseEvent *e, bool up)
	{
		const int32_t button = MouseButton(e->button());
		lastPoint_ = e->position();
		if (button < 0)
			return;
		obs_mouse_event m = {};
		Map(e->position(), m.x, m.y);
		/* the buttons as they are after this press / release */
		m.modifiers = MouseModifiers(e->modifiers(), e->buttons());
		if (OBSSource s = Source())
			obs_source_send_mouse_click(s, &m, button, up, (uint32_t)clicks_);
	}

	void Key(QKeyEvent *e, bool up)
	{
		obs_key_event k = {};
		const QByteArray text = e->text().toUtf8();
		k.modifiers = KeyModifiers(e->modifiers());
		k.text = const_cast<char *>(text.constData());
		k.native_modifiers = e->nativeModifiers();
		k.native_scancode = e->nativeScanCode();
		k.native_vkey = e->nativeVirtualKey();
		if (OBSSource s = Source())
			obs_source_send_key_click(s, &k, up);
		e->accept();
	}

	void SendText(const QByteArray &utf8, uint32_t vkey, uint32_t scancode)
	{
		OBSSource s = Source();
		if (!s)
			return;
		obs_key_event k = {};
		k.text = const_cast<char *>(utf8.constData());
		k.native_vkey = vkey;
		k.native_scancode = scancode;
		obs_source_send_key_click(s, &k, false);
		obs_key_event up = k;
		up.text = const_cast<char *>("");
		obs_source_send_key_click(s, &up, true);
	}

	OBSWeakSource src_;
	int clicks_ = 1;
	QPointF lastPoint_;
	bool released_ = false;
};

/* ---- the window ---- */

class InteractWindow : public QWidget {
public:
	InteractWindow(obs_source_t *source, const QString &name, QWidget *parent) : QWidget(parent, Qt::Window), name_(name)
	{
		setAttribute(Qt::WA_DeleteOnClose);
		setObjectName("browserInteract");
		setWindowTitle(TR("Browser", "Interact — %1").arg(name));

		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(8, 8, 8, 8);
		root->setSpacing(6);

		auto *bar = new QHBoxLayout();
		bar->setSpacing(8);
		refresh_ = new QPushButton(TR("Browser", "⟳ Refresh"), this);
		refresh_->setObjectName("browserRefresh");
		refresh_->setToolTip(TR("Browser", "Load the page again, without the cache (command browser/refresh)"));
		refresh_->setFocusPolicy(Qt::NoFocus);
		bar->addWidget(refresh_);
		info_ = new QLabel(this);
		info_->setObjectName("browserInfo");
		info_->setWordWrap(true);
		info_->setTextInteractionFlags(Qt::NoTextInteraction);
		bar->addWidget(info_, 1);
		preview_ = new QCheckBox(TR("Browser", "Control the page right on the PREVIEW monitor (Ctrl + mouse)"), this);
		preview_->setObjectName("browserPreviewControl");
		preview_->setToolTip(TR("Browser", "When a browser input is in Preview: Ctrl + click, drag and wheel on the PREVIEW "
						   "monitor go to its page. Without Ctrl the monitor works as always."));
		preview_->setChecked(PreviewControl());
		preview_->setFocusPolicy(Qt::NoFocus);
		bar->addWidget(preview_);
		root->addLayout(bar);

		auto *hint = new QLabel(TR("Browser", "Mouse, wheel and keyboard go to the page (log in, press play, close a banner). "
						      "MyOBS hot keys do not work while this window is active."),
					this);
		hint->setObjectName("browserHint");
		hint->setWordWrap(true);
		root->addWidget(hint);

		view_ = new InteractView(source, this);
		root->addWidget(view_, 1);
		view_->onPointer = [this](int32_t x, int32_t y, bool inside) {
			pointer_ = inside ? QPoint(x, y) : QPoint(-1, -1);
			UpdateInfo();
		};

		connect(refresh_, &QPushButton::clicked, this, [this]() {
			if (OBSSource s = view_->Source())
				Refresh(s);
			view_->setFocus();
		});
		connect(preview_, &QCheckBox::toggled, this, [](bool on) { SetPreviewControl(on); });

		/* the display follows the window (moves, monitors, scaling) and the page size its settings */
		sync_ = new QTimer(this);
		sync_->setInterval(500);
		connect(sync_, &QTimer::timeout, this, [this]() {
			view_->Sync(isVisible() && !isMinimized());
			UpdateInfo();
		});
		sync_->start();
		UpdateInfo();
		FitToScreen();
	}

	~InteractWindow() override
	{
		view_->Release();
		view_->DestroyDisplay();
	}

	InteractView *View() const { return view_; }
	OBSSource Source() const { return view_->Source(); }

	/* the page at its own size in physical pixels, as much of it as the screen holds */
	void FitToScreen()
	{
		OBSSource s = Source();
		QScreen *screen = parentWidget() && parentWidget()->screen() ? parentWidget()->screen() : QGuiApplication::primaryScreen();
		if (!s || !screen)
			return;
		const qreal dpr = screen->devicePixelRatio();
		const QRect avail = screen->availableGeometry();
		const double sw = std::max(1u, obs_source_get_width(s)) / dpr, sh = std::max(1u, obs_source_get_height(s)) / dpr;
		const int chromeW = 16, chromeH = 16 + 6 + 6 + std::max(refresh_->sizeHint().height(), preview_->sizeHint().height()) + 40;
		const double room = std::min({1.0, (avail.width() * 0.92 - chromeW) / sw, (avail.height() * 0.88 - chromeH) / sh});
		const int w = std::max(480, (int)(sw * room) + chromeW), h = std::max(320, (int)(sh * room) + chromeH);
		resize(w, h);
		move(avail.center() - QPoint(w / 2, h / 2));
	}

protected:
	void showEvent(QShowEvent *e) override
	{
		QWidget::showEvent(e);
		view_->setFocus(Qt::ActiveWindowFocusReason);
	}
	void closeEvent(QCloseEvent *e) override
	{
		view_->Release();
		QWidget::closeEvent(e);
	}

private:
	void UpdateInfo()
	{
		OBSSource s = Source();
		if (!s) { /* the input was deleted */
			info_->setText(TR("Browser", "The input is gone."));
			return;
		}
		const QSize px = view_->Pixels();
		const uint32_t sw = obs_source_get_width(s), sh = obs_source_get_height(s);
		const int shown = sw ? (int)std::lround(100.0 * myobs::interact::Letterbox((uint32_t)px.width(), (uint32_t)px.height(), sw, sh).w / sw) : 0;
		QString t = TR("Browser", "Page %1 × %2 px · shown at %3 % · Windows scaling %4 %")
				    .arg(sw)
				    .arg(sh)
				    .arg(shown)
				    .arg((int)std::lround(view_->devicePixelRatioF() * 100));
		if (pointer_.x() >= 0)
			t += TR("Browser", " · pointer %1, %2").arg(pointer_.x()).arg(pointer_.y());
		if (info_->text() != t)
			info_->setText(t);
	}

	QString name_;
	InteractView *view_ = nullptr;
	QPushButton *refresh_ = nullptr;
	QCheckBox *preview_ = nullptr;
	QLabel *info_ = nullptr;
	QTimer *sync_ = nullptr;
	QPoint pointer_{-1, -1};
};

/* the open windows (one per input) */
inline QList<QPointer<InteractWindow>> &Windows()
{
	static QList<QPointer<InteractWindow>> l;
	return l;
}

/* Opens (or brings up) the window of a browser input. From a modal dialog (the input's properties) the
 * window belongs to that dialog, otherwise a modal dialog would block it. */
inline InteractWindow *Open(obs_source_t *source, const QString &name, QWidget *parent)
{
	if (!IsBrowser(source))
		return nullptr;
	QWidget *modal = QApplication::activeModalWidget();
	if (modal)
		parent = modal;
	for (const QPointer<InteractWindow> &w : Windows())
		if (w && w->Source() == source) {
			if (modal && !modal->isAncestorOf(w)) {
				w->close(); /* blocked by the dialog: open it again inside the dialog */
				break;
			}
			w->showNormal();
			w->raise();
			w->activateWindow();
			return w;
		}
	Windows().removeAll(nullptr);
	auto *w = new InteractWindow(source, name, parent);
	Windows().append(w);
	w->show();
	w->raise();
	w->activateWindow();
	return w;
}

/* the window of a source, if open */
inline InteractWindow *Find(obs_source_t *source)
{
	for (const QPointer<InteractWindow> &w : Windows())
		if (w && w->Source() == source)
			return w;
	return nullptr;
}

/* ---- Ctrl + mouse on the PREVIEW monitor -> the page of the browser input in Preview ---- */

class PreviewControlFilter : public QObject {
public:
	/* resolve: the browser source of the input in Preview (nullptr if it is not a browser) and that
	 * input's scene (the monitor shows the scene; the page is an item in it, maybe fitted) */
	using Resolve = std::function<obs_source_t *(obs_source_t **scene)>;

	PreviewControlFilter(SourceDisplay *monitor, Resolve resolve) : QObject(monitor), monitor_(monitor), resolve_(std::move(resolve))
	{
		monitor_->installEventFilter(this);
		monitor_->setMouseTracking(true);
	}

	/* a point of the monitor -> the page's pixel (false: no browser in Preview or outside its picture) */
	bool Map(const QPointF &p, obs_source_t **browser, int32_t &x, int32_t &y) const
	{
		obs_source_t *scene = nullptr;
		obs_source_t *src = resolve_ ? resolve_(&scene) : nullptr;
		*browser = src;
		obs_video_info ovi = {};
		if (!src || !scene || !obs_get_video_info(&ovi) || monitor_->width() <= 0 || monitor_->height() <= 0)
			return false;
		QSize px = monitor_->SwapSize();
		if (!px.isValid() || px.isEmpty())
			px = monitor_->PixelSize();
		int32_t cx = 0, cy = 0;
		if (!myobs::interact::ToSource(p.x(), p.y(), (double)px.width() / monitor_->width(), (double)px.height() / monitor_->height(),
					       (uint32_t)px.width(), (uint32_t)px.height(), ovi.base_width, ovi.base_height, cx, cy))
			return false;
		/* the canvas -> the page: the inverse of the item's draw transform */
		obs_scene_t *sc = obs_scene_from_source(scene);
		struct Find {
			obs_source_t *src;
			obs_sceneitem_t *item = nullptr;
		} f{src};
		if (sc)
			obs_scene_enum_items(
				sc,
				[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
					auto *f = static_cast<Find *>(param);
					if (obs_sceneitem_get_source(item) == f->src) {
						f->item = item;
						return false;
					}
					return true;
				},
				&f);
		if (!f.item)
			return false;
		matrix4 m, inv;
		obs_sceneitem_get_draw_transform(f.item, &m);
		if (!matrix4_inv(&inv, &m))
			return false;
		vec3 c, s;
		vec3_set(&c, (float)cx + 0.5f, (float)cy + 0.5f, 0.0f);
		vec3_transform(&s, &c, &inv);
		const uint32_t sw = obs_source_get_width(src), sh = obs_source_get_height(src);
		if (s.x < 0.0f || s.y < 0.0f || s.x >= (float)sw || s.y >= (float)sh)
			return false;
		x = (int32_t)s.x;
		y = (int32_t)s.y;
		return true;
	}

protected:
	bool eventFilter(QObject *obj, QEvent *e) override
	{
		if (obj != monitor_ || !PreviewControl())
			return false;
		switch (e->type()) {
		case QEvent::MouseButtonPress:
		case QEvent::MouseButtonDblClick:
		case QEvent::MouseButtonRelease: {
			auto *me = static_cast<QMouseEvent *>(e);
			const bool press = e->type() != QEvent::MouseButtonRelease;
			if (press && !(me->modifiers() & Qt::ControlModifier))
				return false;
			if (!press && !held_)
				return false;
			const int32_t button = MouseButton(me->button());
			obs_source_t *src = nullptr;
			obs_mouse_event m = {};
			const bool inside = Map(me->position(), &src, m.x, m.y);
			if (!src || button < 0 || (press && !inside))
				return false;
			/* Ctrl is ours (the gate), not the page's: Ctrl + click on a link would mean «new tab» */
			m.modifiers = MouseModifiers(me->modifiers() & ~Qt::ControlModifier, me->buttons());
			if (press) {
				obs_source_send_focus(src, true);
				clicks_ = e->type() == QEvent::MouseButtonDblClick ? 2 : 1;
			}
			obs_source_send_mouse_click(src, &m, button, !press, (uint32_t)clicks_);
			held_ = press || me->buttons() != Qt::NoButton;
			return true;
		}
		case QEvent::MouseMove: {
			auto *me = static_cast<QMouseEvent *>(e);
			if (!held_ && !(me->modifiers() & Qt::ControlModifier))
				return false;
			obs_source_t *src = nullptr;
			obs_mouse_event m = {};
			const bool inside = Map(me->position(), &src, m.x, m.y);
			if (!src)
				return false;
			m.modifiers = MouseModifiers(me->modifiers() & ~Qt::ControlModifier, me->buttons());
			obs_source_send_mouse_move(src, &m, !inside && !held_);
			return held_;
		}
		case QEvent::Wheel: {
			auto *we = static_cast<QWheelEvent *>(e);
			if (!(we->modifiers() & Qt::ControlModifier))
				return false;
			obs_source_t *src = nullptr;
			obs_mouse_event m = {};
			if (!Map(we->position(), &src, m.x, m.y) || !src)
				return false;
			m.modifiers = MouseModifiers(we->modifiers() & ~Qt::ControlModifier, we->buttons());
			const QPoint d = WheelDelta(we);
			obs_source_send_mouse_wheel(src, &m, d.x(), d.y());
			return true;
		}
		default:
			return false;
		}
	}

private:
	SourceDisplay *monitor_;
	Resolve resolve_;
	bool held_ = false;
	int clicks_ = 1;
};

} // namespace browserui
