/* Every window opens big enough to show all its settings (docs/DEV_BRIEF.md, «Dialogs»):
 *   * Fit(window): width so that nothing is cut sideways, height so that every scroll area shows its
 *     whole content; limited to the screen's free area - only then a vertical scroll bar appears;
 *   * AutoFit: an application-wide event filter that fits each own dialog when it is first shown
 *     (and again when it grows: Fit(window, true) after a block unfolds);
 *   * Problems(window): the controls that are not fully visible (demo checks at 100 / 125 / 150 %).
 * Message boxes and the system's file / colour / input dialogs size themselves and are left alone. */
#pragma once

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QEvent>
#include <QFileDialog>
#include <QGuiApplication>
#include <QInputDialog>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressDialog>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QStringList>
#include <QWidget>

#include <algorithm>

namespace dialogfit {

inline QRect Available(QWidget *w)
{
	QScreen *s = w->screen();
	if (w->parentWidget() && w->parentWidget()->window())
		s = w->parentWidget()->window()->screen();
	if (!s)
		s = QGuiApplication::primaryScreen();
	return s ? s->availableGeometry() : QRect(0, 0, 1920, 1040);
}

inline void Fit(QWidget *w, bool growOnly = false)
{
	if (!w)
		return;
	w = w->window();
	if (w->layout())
		w->layout()->activate();
	QSize want = w->sizeHint().expandedTo(w->minimumSizeHint()).expandedTo(w->minimumSize());
	const QRect avail = Available(w);
	/* the frame of the window (title bar, borders) is outside the size we set */
	const int frameW = std::max(0, w->frameGeometry().width() - w->width());
	const int frameH = std::max(0, w->frameGeometry().height() - w->height());
	const int maxW = std::max(320, avail.width() - frameW - 8), maxH = std::max(240, avail.height() - frameH - 8);
	/* scroll areas show their content whole: first the width, then the height at that width */
	int extraW = 0;
	for (QScrollArea *sa : w->findChildren<QScrollArea *>()) {
		QWidget *c = sa->widget();
		if (!c || (w->isVisible() && !sa->isVisible()) || sa->window() != w)
			continue;
		if (c->layout())
			c->layout()->activate();
		const QSize cs = c->sizeHint().expandedTo(c->minimumSizeHint());
		const int frame = 2 * sa->frameWidth();
		const int bar = sa->verticalScrollBar() ? sa->verticalScrollBar()->sizeHint().width() : 0;
		extraW = std::max(extraW, cs.width() + frame + bar - sa->sizeHint().width());
	}
	want.setWidth(std::min(maxW, want.width() + std::max(0, extraW)));
	if (growOnly && w->isVisible())
		want.setWidth(std::max(want.width(), w->width()));
	int extraH = 0;
	for (QScrollArea *sa : w->findChildren<QScrollArea *>()) {
		QWidget *c = sa->widget();
		if (!c || (w->isVisible() && !sa->isVisible()) || sa->window() != w)
			continue;
		const int frame = 2 * sa->frameWidth();
		/* the content's width inside the window at its new width */
		const int viewW = std::max(100, sa->width() + (want.width() - w->width()) - frame -
							(sa->verticalScrollBar() ? sa->verticalScrollBar()->sizeHint().width() : 0));
		int ch = c->sizeHint().height();
		if (c->hasHeightForWidth())
			ch = std::max(ch, c->heightForWidth(w->isVisible() ? viewW : std::max(viewW, c->sizeHint().width())));
		else if (c->layout() && c->layout()->hasHeightForWidth())
			ch = std::max(ch, c->layout()->totalHeightForWidth(viewW));
		extraH += std::max(0, ch + frame - (w->isVisible() ? sa->height() : sa->sizeHint().height()));
	}
	if (w->isVisible())
		want.setHeight(std::max(want.height(), w->height() + extraH));
	else
		want.setHeight(want.height() + extraH);
	if (w->layout() && w->layout()->hasHeightForWidth())
		want.setHeight(std::max(want.height(), w->layout()->totalHeightForWidth(want.width())));
	want.setHeight(std::min(maxH, want.height()));
	if (growOnly && w->isVisible())
		want = want.expandedTo(w->size()).boundedTo(QSize(maxW, maxH));
	w->resize(want);
	/* inside the screen's free area */
	QRect g = w->frameGeometry();
	if (g.right() > avail.right())
		g.moveRight(avail.right());
	if (g.bottom() > avail.bottom())
		g.moveBottom(avail.bottom());
	if (g.left() < avail.left())
		g.moveLeft(avail.left());
	if (g.top() < avail.top())
		g.moveTop(avail.top());
	if (g.topLeft() != w->frameGeometry().topLeft())
		w->move(g.topLeft());
}

inline bool OwnDialog(QObject *o)
{
	auto *d = qobject_cast<QDialog *>(o);
	return d && !qobject_cast<QMessageBox *>(o) && !qobject_cast<QFileDialog *>(o) && !qobject_cast<QInputDialog *>(o) &&
	       !qobject_cast<QColorDialog *>(o) && !qobject_cast<QProgressDialog *>(o) && !d->property("myobsNoFit").toBool();
}

class AutoFit : public QObject {
public:
	using QObject::QObject;
	bool eventFilter(QObject *o, QEvent *e) override
	{
		if (e->type() == QEvent::Show && OwnDialog(o) && !o->property("myobsFitted").toBool()) {
			o->setProperty("myobsFitted", true);
			Fit(static_cast<QWidget *>(o), true);
		}
		return QObject::eventFilter(o, e);
	}
};

inline void Install(QApplication *app)
{
	static AutoFit *filter = nullptr;
	if (!filter) {
		filter = new AutoFit(app);
		app->installEventFilter(filter);
	}
}

/* controls of a shown window that are not fully in sight: «what (x, y w×h) outside …». Inside a scroll
 * area a control may be below the fold only when the window already has the screen's full height. */
inline QStringList Problems(QWidget *top)
{
	QStringList out;
	const QRect avail = Available(top);
	const bool fullHeight = top->frameGeometry().height() >= avail.height() - 16;
	for (QWidget *c : top->findChildren<QWidget *>()) {
		if (c->isWindow() || !c->isVisibleTo(top))
			continue;
		const bool control = qobject_cast<QLabel *>(c) || qobject_cast<QAbstractButton *>(c) || qobject_cast<QComboBox *>(c) ||
				     qobject_cast<QLineEdit *>(c) || qobject_cast<QAbstractSpinBox *>(c) || qobject_cast<QSlider *>(c);
		if (!control)
			continue;
		bool inner = false; /* a part of another control (the line edit of a spin box, a combo's view) */
		for (QWidget *p = c->parentWidget(); p && p != top; p = p->parentWidget())
			if (qobject_cast<QComboBox *>(p) || qobject_cast<QAbstractSpinBox *>(p) || qobject_cast<QScrollBar *>(p))
				inner = true;
		if (inner || c->width() <= 0 || c->height() <= 0)
			continue;
		QScrollArea *area = nullptr;
		for (QWidget *p = c->parentWidget(); p && p != top && !area; p = p->parentWidget())
			area = qobject_cast<QScrollArea *>(p);
		QString name = c->objectName().isEmpty() ? QString::fromUtf8(c->metaObject()->className()) : c->objectName();
		if (auto *l = qobject_cast<QLabel *>(c); l && !l->text().isEmpty())
			name += " «" + l->text().left(40) + "»";
		else if (auto *b = qobject_cast<QAbstractButton *>(c); b && !b->text().isEmpty())
			name += " «" + b->text().left(40) + "»";
		if (area && area->viewport()) {
			const QRect r(c->mapTo(area->viewport(), QPoint(0, 0)), c->size());
			const QRect v = area->viewport()->rect();
			const bool sideways = r.left() < v.left() - 1 || r.right() > v.right() + 1;
			const bool below = !fullHeight && (r.top() < v.top() - 1 || r.bottom() > v.bottom() + 1);
			if (sideways || below)
				out << QString("%1 (%2,%3 %4×%5) outside the visible part %6×%7").arg(name).arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height()).arg(v.width()).arg(v.height());
		} else {
			const QRect r(c->mapTo(top, QPoint(0, 0)), c->size());
			if (!top->rect().adjusted(-1, -1, 1, 1).contains(r))
				out << QString("%1 (%2,%3 %4×%5) outside the window %6×%7").arg(name).arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height()).arg(top->width()).arg(top->height());
		}
	}
	return out;
}

} // namespace dialogfit
