/* Demo checks of the interface itself (CI, --demo-screenshots ... --demo-dpi):
 *
 * - RealShot: what Windows really shows of a window (PrintWindow with the DirectX content of the
 *   monitors), not a Qt drawing of it: stripes or a stretched picture of a monitor are seen here.
 * - NativeReport: where the monitors' native windows are and how large their swap chains are, against
 *   where the widgets are (physical pixels).
 * - CornerClicks: every switching button is clicked 2 px inside each of its four corners, once through
 *   Qt's own routing of the window (a label or another widget over a part of the button would take the
 *   click) and, when the window is really on screen and in front, once by the mouse of Windows itself
 *   (SendInput: a native window over the button would take it). The button must react every time. */
#pragma once

#include "display.hpp"

#include <obs.hpp>

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QStringList>
#include <QTextDocument>
#include <QToolButton>
#include <QCursor>
#include <QEventLoop>
#include <QImage>
#include <QMouseEvent>
#include <QPointer>
#include <QScreen>
#include <QTimer>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <functional>
#include <memory>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace demoui {

inline void Wait(int ms)
{
	QEventLoop loop;
	QTimer::singleShot(ms, &loop, &QEventLoop::quit);
	loop.exec();
}

/* the window as Windows composes it (monitors included); null where this is not possible */
inline QImage RealShot(QWidget *window)
{
#ifdef _WIN32
	HWND hwnd = (HWND)window->winId();
	RECT rc = {};
	if (!GetWindowRect(hwnd, &rc))
		return {};
	const int w = rc.right - rc.left, h = rc.bottom - rc.top;
	if (w <= 0 || h <= 0)
		return {};
	HDC screen = GetDC(nullptr);
	HDC mem = CreateCompatibleDC(screen);
	BITMAPINFO bi = {};
	bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
	bi.bmiHeader.biWidth = w;
	bi.bmiHeader.biHeight = -h;
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	void *bits = nullptr;
	HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
	QImage out;
	if (bmp && bits) {
		HGDIOBJ old = SelectObject(mem, bmp);
		const BOOL ok = PrintWindow(hwnd, mem, 2 /* PW_RENDERFULLCONTENT: DirectX content too */);
		GdiFlush();
		if (ok)
			out = QImage((const uchar *)bits, w, h, w * 4, QImage::Format_RGB32).copy();
		SelectObject(mem, old);
	}
	if (bmp)
		DeleteObject(bmp);
	DeleteDC(mem);
	ReleaseDC(nullptr, screen);
	return out;
#else
	(void)window;
	return {};
#endif
}

/* «demo check» lines: the CI fails on FAIL */
using CheckFn = std::function<void(bool, const QString &)>;

/* the native windows of the monitors sit exactly on their widgets and the swap chains have their size */
inline void NativeReport(const std::vector<std::pair<QString, SourceDisplay *>> &displays, const CheckFn &check)
{
	for (const auto &[name, d] : displays) {
		if (!d || !d->isVisible())
			continue;
		const QRect want = d->ExpectedNativeRect(), have = d->NativeRect();
		const QSize px = d->PixelSize(), swap = d->SwapSize();
		blog(LOG_INFO, "demo native %s: widget %dx%d logical, dpr %.2f; native window %d,%d %dx%d, expected %d,%d %dx%d; swap chain %dx%d",
		     name.toUtf8().constData(), d->width(), d->height(), d->devicePixelRatioF(), have.x(), have.y(), have.width(),
		     have.height(), want.x(), want.y(), want.width(), want.height(), swap.width(), swap.height());
		auto within1 = [](int a, int b) { return a == b; };
		check(within1(want.x(), have.x()) && within1(want.y(), have.y()) && within1(want.width(), have.width()) &&
			      within1(want.height(), have.height()),
		      QString("%1: its native window lies exactly on the monitor frame (dpr %2)").arg(name).arg(d->devicePixelRatioF()));
		const QSize logicalPx((int)std::lround(d->width() * d->devicePixelRatioF()), (int)std::lround(d->height() * d->devicePixelRatioF()));
		check(std::abs(px.width() - logicalPx.width()) <= 1 && std::abs(px.height() - logicalPx.height()) <= 1,
		      QString("%1: the native window's client area %2x%3 = the widget %4x%5 in pixels").arg(name).arg(px.width()).arg(px.height()).arg(logicalPx.width()).arg(logicalPx.height()));
		check(swap == px, QString("%1: swap chain %2x%3 = native window %4x%5 (no stretching, no stripes)")
					  .arg(name)
					  .arg(swap.width())
					  .arg(swap.height())
					  .arg(px.width())
					  .arg(px.height()));
	}
}

/* the four points 2 px inside the corners (widget coordinates) */
inline std::vector<QPoint> Corners(const QWidget *w)
{
	const int r = std::max(0, w->width() - 3), b = std::max(0, w->height() - 3);
	return {QPoint(2, 2), QPoint(r, 2), QPoint(2, b), QPoint(r, b)};
}

/* a click through the window's own routing (as the mouse would arrive at this point of the window) */
inline void QtClick(QWidget *top, const QPoint &inTop)
{
	QWindow *win = top->windowHandle();
	if (!win)
		return;
	const QPointF local(inTop), global(top->mapToGlobal(inTop));
	QMouseEvent press(QEvent::MouseButtonPress, local, local, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
	QApplication::sendEvent(win, &press);
	QMouseEvent release(QEvent::MouseButtonRelease, local, local, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
	QApplication::sendEvent(win, &release);
	QApplication::processEvents();
}

#ifdef _WIN32
/* physical screen point of a point of the top-level window (its client area) */
inline POINT ScreenPoint(QWidget *top, const QPoint &inTop)
{
	const qreal r = top->windowHandle() ? top->windowHandle()->devicePixelRatio() : 1.0;
	POINT p = {(LONG)std::lround((inTop.x() + 0.5) * r), (LONG)std::lround((inTop.y() + 0.5) * r)};
	ClientToScreen((HWND)top->winId(), &p);
	return p;
}

/* the window under a screen point belongs to this top-level window (itself, not a native child of it) */
inline bool OwnWindowAt(QWidget *top, POINT p, bool &child)
{
	child = false;
	/* a point beyond the screens cannot be clicked: Windows puts the cursor on the screen's edge (the
	 * CI screen is narrower than the window at 150 %: such clicks landed 27 px to the left, on the
	 * neighbour button). WindowFromPoint still names the window there. */
	if (!MonitorFromPoint(p, MONITOR_DEFAULTTONULL))
		return false;
	HWND at = WindowFromPoint(p);
	HWND mine = (HWND)top->winId();
	child = at && at != mine && IsChild(mine, at);
	return at == mine || child;
}

/* what Windows has at a screen point: the window, its class, rectangle and the Qt widget it belongs to */
inline QString DescribeWindowAt(POINT p)
{
	HWND at = WindowFromPoint(p);
	if (!at)
		return "no window";
	wchar_t cls[128] = {};
	GetClassNameW(at, cls, 127);
	RECT r = {};
	GetWindowRect(at, &r);
	QString who = "not Qt";
	if (QWidget *w = QWidget::find((WId)at)) {
		who = QString("%1 «%2» %3x%4 at %5,%6 (Qt)")
			      .arg(w->metaObject()->className(), w->objectName())
			      .arg(w->width())
			      .arg(w->height())
			      .arg(w->mapToGlobal(QPoint(0, 0)).x())
			      .arg(w->mapToGlobal(QPoint(0, 0)).y());
	}
	return QString("window %1 [%2] %3,%4-%5,%6, %7, point %8,%9")
		.arg((quintptr)at, 0, 16)
		.arg(QString::fromWCharArray(cls))
		.arg(r.left)
		.arg(r.top)
		.arg(r.right)
		.arg(r.bottom)
		.arg(who)
		.arg(p.x)
		.arg(p.y);
}

inline void OsClick(POINT p)
{
	SetCursorPos(p.x, p.y);
	INPUT in[2] = {};
	in[0].type = in[1].type = INPUT_MOUSE;
	in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
	in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
	SendInput(1, &in[0], sizeof(INPUT));
	Wait(40);
	SendInput(1, &in[1], sizeof(INPUT));
	Wait(60);
}
#endif

/* Clicks every button at its corners; each click must reach the button (its pressed signal). */
inline void CornerClicks(QWidget *top, const std::vector<std::pair<QString, QAbstractButton *>> &buttons, const CheckFn &check)
{
	int qtMissed = 0, qtTotal = 0, osMissed = 0, osTotal = 0, osBlocked = 0;
	QStringList missedNames;
	bool osPossible = false;
#ifdef _WIN32
	top->raise();
	top->activateWindow();
	SetForegroundWindow((HWND)top->winId());
	Wait(200);
	osPossible = GetForegroundWindow() == (HWND)top->winId() && top->isVisible() &&
		     !top->testAttribute(Qt::WA_DontShowOnScreen);
#endif
	/* which widget a mouse press of Windows reached (a miss says where it went) */
	struct PressSpy : QObject {
		QString last;
		QString events; /* every mouse event of the click: type, receiver, local position */
		bool eventFilter(QObject *o, QEvent *e) override
		{
			const auto t = e->type();
			if ((t == QEvent::MouseButtonPress || t == QEvent::MouseButtonRelease || t == QEvent::MouseButtonDblClick) &&
			    o->isWidgetType()) {
				auto *w = static_cast<QWidget *>(o);
				const QPointF lp = static_cast<QMouseEvent *>(e)->position();
				const QString name = QString("%1 «%2»").arg(w->metaObject()->className(), w->objectName());
				if (t == QEvent::MouseButtonPress)
					last = name;
				if (events.size() < 600)
					events += QString("%1 %2 at %3,%4; ").arg(t == QEvent::MouseButtonPress ? "press" : t == QEvent::MouseButtonRelease ? "release" : "dblclick", name).arg(lp.x(), 0, 'f', 1).arg(lp.y(), 0, 'f', 1);
			}
			return false;
		}
	} spy;
	qApp->installEventFilter(&spy);
	int described = 0;
	for (const auto &[name, b] : buttons) {
		if (!b || !b->isVisible() || !b->isEnabled())
			continue;
		QPointer<QAbstractButton> guard(b);
		int presses = 0;
		auto conn = QObject::connect(b, &QAbstractButton::pressed, b, [&presses]() { presses++; });
		for (const QPoint &c : Corners(b)) {
			if (!guard)
				break;
			if (!b->visibleRegion().contains(c))
				continue; /* scrolled out of sight (tiles area): not clickable there by design */
			const QPoint inTop = b->mapTo(top, c);
			/* Qt's routing */
			const int before = presses;
			qtTotal++;
			QtClick(top, inTop);
			if (presses == before) {
				qtMissed++;
				missedNames << QString("%1 (Qt, %2,%3)").arg(name).arg(c.x()).arg(c.y());
			}
#ifdef _WIN32
			if (osPossible && guard) {
				const POINT p = ScreenPoint(top, inTop);
				bool child = false;
				if (!OwnWindowAt(top, p, child)) {
					osBlocked++; /* off screen or under another window: not this program's fault */
				} else {
					const int before2 = presses;
					osTotal++;
					const QString where = DescribeWindowAt(p);
					spy.last.clear();
					spy.events.clear();
					QWidget *grabber = QWidget::mouseGrabber();
					const QString before = QString("buttons down %1, grabber %2").arg((int)QApplication::mouseButtons()).arg(grabber ? grabber->objectName() : QString("none"));
					OsClick(p);
					if (presses == before2) {
						osMissed++;
						missedNames << QString("%1 (mouse, %2,%3%4)").arg(name).arg(c.x()).arg(c.y()).arg(child ? ", under a native window" : "");
						if (described++ < 12) {
							const QPoint g = b->mapToGlobal(QPoint(0, 0));
							blog(LOG_WARNING, "demo corner click missed %s at %d,%d: %s; the press went to %s; button at %d,%d %dx%d (Qt, logical), window under the button's centre: %s; before the click: %s; Qt cursor %d,%d; events: %s",
							     name.toUtf8().constData(), c.x(), c.y(), where.toUtf8().constData(),
							     spy.last.isEmpty() ? "nothing in Qt" : spy.last.toUtf8().constData(), g.x(), g.y(), b->width(), b->height(),
							     DescribeWindowAt(ScreenPoint(top, b->mapTo(top, b->rect().center()))).toUtf8().constData(),
							     before.toUtf8().constData(), QCursor::pos().x(), QCursor::pos().y(), spy.events.toUtf8().constData());
						}
					}
				}
			}
#endif
		}
		if (guard)
			QObject::disconnect(conn);
	}
	qApp->removeEventFilter(&spy);
	blog(LOG_INFO, "demo corner clicks: Qt %d of %d reached the button, mouse %d of %d (%d points not reachable on this screen, mouse %s)",
	     qtTotal - qtMissed, qtTotal, osTotal - osMissed, osTotal, osBlocked, osPossible ? "used" : "not possible here");
	if (!missedNames.isEmpty())
		blog(LOG_WARNING, "demo corner clicks missed: %s", missedNames.join("; ").toUtf8().constData());
	check(qtTotal > 0 && qtMissed == 0, QString("buttons react on their whole area (Qt: %1 corner clicks)").arg(qtTotal));
	if (osTotal > 0)
		check(osMissed == 0, QString("buttons react on their whole area (mouse of Windows: %1 corner clicks)").arg(osTotal));
}

/* the texts of a window that do not fit (a button or label narrower or lower than its text needs) and the
 * controls sticking out of the window (or sideways out of their scroll area); what is scrolled out of sight
 * vertically is not counted. One line per problem. */
inline QStringList CutTexts(QWidget *top)
{
	QStringList out;
	for (QWidget *c : top->findChildren<QWidget *>()) {
		if (c->isWindow() || !c->isVisibleTo(top) || c->width() <= 0 || c->height() <= 0)
			continue;
		auto *label = qobject_cast<QLabel *>(c);
		auto *button = qobject_cast<QAbstractButton *>(c);
		if (!label && !button)
			continue;
		bool hidden = false; /* in a window of its own, a collapsed part or a combo's list */
		for (QWidget *p = c->parentWidget(); p && p != top && !hidden; p = p->parentWidget())
			hidden = p->isWindow() || p->width() <= 0 || p->height() <= 0;
		if (hidden)
			continue;
		const QString text = label ? label->text() : button->text();
		const QString name = (c->objectName().isEmpty() ? QString::fromUtf8(c->metaObject()->className()) : c->objectName()) +
				     (text.isEmpty() ? QString() : " «" + QString(text).replace('\n', ' ').left(40) + "»");
		QScrollArea *area = nullptr;
		for (QWidget *p = c->parentWidget(); p && p != top && !area; p = p->parentWidget())
			area = qobject_cast<QScrollArea *>(p);
		QWidget *frame = area && area->viewport() ? area->viewport() : top;
		const QRect r(c->mapTo(frame, QPoint(0, 0)), c->size());
		const QRect v = frame->rect();
		if (r.bottom() < v.top() || r.top() > v.bottom())
			continue; /* scrolled out of sight (or below the window: the window scrolls there) */
		if (r.left() < v.left() - 1 || r.right() > v.right() + 1) {
			out << QString("%1 at %2,%3 %4x%5 sticks out of %6 (%7 px wide)")
				       .arg(name).arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height())
				       .arg(area ? "its scroll area" : "the window").arg(v.width());
			continue;
		}
		if (text.trimmed().isEmpty())
			continue;
		QSize need;
		if (label) {
			if (!label->pixmap().isNull() || label->textFormat() == Qt::RichText || Qt::mightBeRichText(text))
				continue;
			need = label->wordWrap() ? QSize(0, label->heightForWidth(label->width())) : label->sizeHint();
		} else if (qobject_cast<QPushButton *>(c) || qobject_cast<QToolButton *>(c) || qobject_cast<QCheckBox *>(c) ||
			   qobject_cast<QRadioButton *>(c)) {
			need = c->sizeHint();
		} else {
			continue;
		}
		if (need.width() > c->width() + 1 || need.height() > c->height() + 1)
			out << QString("%1 is %2x%3, its text needs %4x%5").arg(name).arg(c->width()).arg(c->height())
				       .arg(std::max(need.width(), 0)).arg(need.height());
	}
	return out;
}

} // namespace demoui
