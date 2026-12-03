/* Multiview in the program: the engine picture (core/multiview.hpp) with names drawn by Qt, its
 * window «Мультивью» and the source for full-screen outputs («Экраны» → «Мультивью»).
 *
 * The names are small pictures redrawn only when a text changes. While the multiview is shown,
 * every input gets a thumbnail (also inputs of other tabs), so the tiles of the multiview are copies
 * of the thumbnails and no input is drawn twice. */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>

#include "commands.hpp"
#include "display.hpp"
#include "multiview.hpp"
#include "pressbutton.hpp"
#include "switcher.hpp"
#include "take_ui.hpp"
#include "thumbs.hpp"

#include <QAbstractItemView>
#include <QCloseEvent>
#include <QComboBox>
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace mvui {

class Window;

class Host {
public:
	explicit Host(myobs::Switcher *sw) : sw_(sw), mv_(std::make_unique<myobs::Multiview>(sw))
	{
		Instance() = this;
		mv_->SetTileDrawer([](obs_source_t *s, uint32_t w, uint32_t h) { return Thumbs::Get().Draw(s, w, h); });
		timer_ = new QTimer();
		QObject::connect(timer_, &QTimer::timeout, [this]() { Refresh(); });
		timer_->start(150);
		Refresh();
	}
	~Host();

	static Host *&Instance()
	{
		static Host *h = nullptr;
		return h;
	}

	obs_source_t *Source() const { return mv_ ? mv_->Source() : nullptr; }
	myobs::Multiview *Engine() const { return mv_.get(); }
	myobs::Switcher *Sw() const { return sw_; }

	/* the «Мультивью» window: opens it (or brings it up); toggle closes an open one */
	void ShowWindow(QWidget *parent, bool toggle = false);
	Window *WindowWidget() const { return window_; }
	void WindowClosed() { window_ = nullptr; }
	std::function<void(bool)> onWindowShown; // the button in the main window follows

	/* the name pictures and the thumbnails for every input while shown */
	void Refresh()
	{
		const int n = sw_->InputCount();
		const bool inUse = mv_->InUse();
		if (inUse) {
			std::vector<obs_source_t *> all;
			for (int i = 0; i < n; i++) {
				obs_source_t *src = sw_->InputSource(i);
				if (src && (obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO))
					all.push_back(sw_->InputScene(i));
			}
			Thumbs::Get().SetExtra(all);
		} else {
			Thumbs::Get().SetExtra({});
		}
		const int pg = sw_->Program(), pv = sw_->Preview();
		auto name = [this](int i) { return QString::fromStdString(sw_->InputName(i)); };
		Label(myobs::Multiview::kProgram, pg >= 0 ? "PROGRAM  ·  " + name(pg) : QString("PROGRAM"), QColor("#e0312b"));
		Label(myobs::Multiview::kPreview, pv >= 0 ? "PREVIEW  ·  " + name(pv) : QString("PREVIEW"), QColor("#f28c1e"));
		for (int i = 0; i < n; i++)
			Label(i, QString("%1  %2").arg(i + 1).arg(name(i)), i == pg ? QColor("#e0312b") : i == pv ? QColor("#f28c1e") : QColor());
		for (auto it = texts_.begin(); it != texts_.end();) {
			if (it->first >= n) {
				mv_->SetLabel(it->first, 0, 0, {});
				it = texts_.erase(it);
			} else {
				++it;
			}
		}
	}

	/* screen outputs (screens.hpp «Экраны») as extra tiles after the inputs, blue tally; changed only when they change */
	void SetScreenTiles(const std::vector<obs_source_t *> &sources, const QStringList &names)
	{
		if (sources != screenTiles_) {
			screenTiles_ = sources;
			mv_->SetExtraTiles(sources);
		}
		for (int k = 0; k < (int)sources.size() && k < (int)names.size(); k++)
			Label(myobs::Multiview::kScreenSlot - k, names[k], QColor("#2f7bea"));
	}

	/* a name picture: white text on a dark plate, a tally mark on the left */
	static QImage LabelImage(const QString &text, const QColor &tally)
	{
		QFont f("Segoe UI", 1, QFont::DemiBold);
		f.setPixelSize(30);
		const QFontMetrics fm(f);
		const int mark = tally.isValid() ? 14 : 0;
		const int w = std::min(1400, fm.horizontalAdvance(text) + 28 + (mark ? mark + 10 : 0)), h = 44;
		QImage img(w, h, QImage::Format_ARGB32_Premultiplied);
		img.fill(Qt::transparent);
		QPainter g(&img);
		g.setRenderHint(QPainter::Antialiasing);
		g.setRenderHint(QPainter::TextAntialiasing);
		QPainterPath plate;
		plate.addRect(QRectF(0, 0, w, h));
		g.fillPath(plate, QColor(0, 0, 0, 185));
		int x = 14;
		if (mark) {
			g.fillRect(QRect(x, (h - mark) / 2, mark, mark), tally);
			x += mark + 10;
		}
		g.setFont(f);
		g.setPen(Qt::white);
		g.drawText(QRect(x, 0, w - x - 10, h), Qt::AlignVCenter | Qt::AlignLeft, fm.elidedText(text, Qt::ElideMiddle, w - x - 10));
		g.end();
		return img;
	}

private:
	void Label(int slot, const QString &text, const QColor &tally)
	{
		const QString key = text + "|" + (tally.isValid() ? tally.name() : QString());
		auto it = texts_.find(slot);
		if (it != texts_.end() && it->second == key)
			return;
		texts_[slot] = key;
		const QImage img = LabelImage(text, tally);
		std::vector<uint8_t> data((size_t)img.width() * img.height() * 4);
		for (int y = 0; y < img.height(); y++)
			memcpy(data.data() + (size_t)y * img.width() * 4, img.constScanLine(y), (size_t)img.width() * 4);
		mv_->SetLabel(slot, (uint32_t)img.width(), (uint32_t)img.height(), std::move(data));
	}

	myobs::Switcher *sw_;
	std::unique_ptr<myobs::Multiview> mv_;
	std::map<int, QString> texts_;
	std::vector<obs_source_t *> screenTiles_; // identity only (Multiview keeps the references)
	QTimer *timer_ = nullptr;
	Window *window_ = nullptr;
};

inline obs_source_t *Source()
{
	return Host::Instance() ? Host::Instance()->Source() : nullptr;
}

/* Clicks on a view of the multiview (the window, a full-screen multiview screen with a mouse), like an OB-van
 * director's multiviewer: left click on an input tile = to air with the default transition («program N»),
 * right click = to Preview («preview N»), no menu. Preview / Program and the screen tiles do nothing. The tile
 * under the mouse gets a light frame. The clicks run commands of the command bus: MIDI Learn learns them
 * (a tile clicked in learn mode = «program N», right click = «preview N»). */
class Interact : public QObject {
public:
	/* onEmptyDoubleClick: a double click outside the input tiles (the window: full screen) */
	Interact(SourceDisplay *display, std::function<void()> onEmptyDoubleClick = nullptr)
		: QObject(display), display_(display), dbl_(std::move(onEmptyDoubleClick))
	{
		display->setMouseTracking(true);
		display->setContextMenuPolicy(Qt::PreventContextMenu);
		display->installEventFilter(this);
		cursorTimer_.setSingleShot(true);
		connect(&cursorTimer_, &QTimer::timeout, this, [this]() {
			if (hiddenCursor_) /* a screen that hides the cursor: hidden again when the mouse rests */
				display_->setCursor(Qt::BlankCursor);
		});
	}

	/* the slot under a point of the display (myobs::Multiview::kNone outside) */
	int SlotAt(const QPointF &p) const
	{
		Host *h = Host::Instance();
		if (!h || !h->Engine() || display_->width() <= 0 || display_->height() <= 0)
			return myobs::Multiview::kNone;
		QSize px = display_->SwapSize();
		if (!px.isValid() || px.isEmpty())
			px = display_->PixelSize();
		return h->Engine()->SlotAt(p.x(), p.y(), (double)px.width() / display_->width(), (double)px.height() / display_->height(),
					   (uint32_t)px.width(), (uint32_t)px.height());
	}

	/* a click on a slot: the command it runs (empty = nothing); also the window's tests */
	static bool Click(int slot, bool right)
	{
		const std::string line = myobs::Multiview::ClickCommand(slot, right);
		if (line.empty())
			return false;
		if (!myobs::Commands().RunLine(line))
			blog(LOG_WARNING, "multiview: «%s» not done", line.c_str());
		return true;
	}

protected:
	bool eventFilter(QObject *obj, QEvent *e) override
	{
		if (obj != display_)
			return QObject::eventFilter(obj, e);
		switch (e->type()) {
		case QEvent::MouseMove: {
			auto *m = static_cast<QMouseEvent *>(e);
			Hover(SlotAt(m->position()));
			if (display_->cursor().shape() == Qt::BlankCursor) { /* a screen without a cursor: shown while it moves */
				hiddenCursor_ = true;
				display_->setCursor(Qt::ArrowCursor);
			}
			if (hiddenCursor_)
				cursorTimer_.start(2500);
			return false;
		}
		case QEvent::Leave:
			Hover(myobs::Multiview::kNone);
			return false;
		case QEvent::MouseButtonPress: {
			auto *m = static_cast<QMouseEvent *>(e);
			if (m->button() != Qt::LeftButton && m->button() != Qt::RightButton)
				return false;
			const int slot = SlotAt(m->position());
			Hover(slot);
			Click(slot, m->button() == Qt::RightButton);
			return true;
		}
		case QEvent::MouseButtonDblClick: {
			auto *m = static_cast<QMouseEvent *>(e);
			const int slot = SlotAt(m->position());
			if (slot >= 0)
				return true; /* the first press took it; a second take would queue again */
			if (m->button() == Qt::LeftButton && dbl_)
				dbl_();
			return true;
		}
		case QEvent::ContextMenu:
			return true;
		default:
			return false;
		}
	}

private:
	void Hover(int slot)
	{
		Host *h = Host::Instance();
		const int want = slot >= 0 ? slot : myobs::Multiview::kNone;
		if (h && h->Engine() && h->Engine()->Hover() != want)
			h->Engine()->SetHover(want);
		const Qt::CursorShape shape = want >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor;
		if (display_->cursor().shape() != shape && display_->cursor().shape() != Qt::BlankCursor)
			display_->setCursor(shape);
	}

	SourceDisplay *display_;
	std::function<void()> dbl_;
	QTimer cursorTimer_;
	bool hiddenCursor_ = false;
};

/* the T-bar of the multiview window (vertical, like a vision mixer's): a manual transition from Program to
 * Preview through the command «tbar <0..100>» (the switcher's SetTBar - the same as a MIDI fader), whatever the
 * default transition is (CUT too): at the far end the transition is done and the bar rests there (the next one
 * goes back), back at its rest end it is cancelled. Dragged anywhere on it, relative (no jump on press). */
class TBar : public QWidget {
public:
	TBar(myobs::Switcher *sw, QWidget *parent) : QWidget(parent), sw_(sw)
	{
		setObjectName("mvTBar");
		setMinimumSize(64, 160);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
		setCursor(Qt::SizeVerCursor);
		setFocusPolicy(Qt::NoFocus);
		setToolTip(TR("MultiviewUi", "T-bar: drag down — a manual FADE of Preview into Program. At the bottom the transition is done, "
					      "the bar stays there and goes up next time. Back to where it started — cancelled. MIDI: «tbar»."));
		auto *t = new QTimer(this);
		connect(t, &QTimer::timeout, this, [this]() {
			const float p = sw_->TBar();
			const bool run = sw_->Transitioning() && !sw_->ManualTransition();
			const float level = run ? sw_->FadeLevel() : 0.0f;
			if (!dragging_ && (std::fabs(p - pos_) > 0.0005f || std::fabs(level - autoLevel_) > 0.002f)) {
				pos_ = p;
				autoLevel_ = level;
				update();
			}
		});
		t->start(30);
		pos_ = sw_->TBar();
	}

	float Position() const { return pos_; }

	/* where the bar is put by the mouse (tests, demo): 0..1 */
	void MoveTo(float p)
	{
		pos_ = std::clamp(p, 0.0f, 1.0f);
		const std::string line = "tbar " + QString::number(pos_ * 100.0, 'f', 2).toStdString();
		myobs::Commands().RunLine(line);
		update();
	}

protected:
	QRectF Track() const
	{
		const qreal w = std::min<qreal>(width() * 0.34, 26.0);
		return QRectF((width() - w) / 2.0, Handle() / 2.0, w, height() - Handle());
	}
	qreal Handle() const { return std::clamp<qreal>(height() * 0.12, 34.0, 56.0); }

	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.setRenderHint(QPainter::Antialiasing);
		const QRectF tr = Track();
		g.setPen(QPen(QColor("#2a2e35"), 1));
		g.setBrush(QColor("#121418"));
		g.drawRoundedRect(tr, 6, 6);
		/* the part of the travel done: from the rest end to the bar (orange = the Preview coming) */
		const float rest = sw_->TBarRest();
		const qreal yBar = tr.top() + pos_ * tr.height();
		const qreal yRest = tr.top() + rest * tr.height();
		if (std::fabs(yBar - yRest) > 0.5)
			g.fillRect(QRectF(tr.left() + 4, std::min(yBar, yRest), tr.width() - 8, std::fabs(yBar - yRest)), QColor(242, 140, 30, 200));
		if (autoLevel_ > 0.0f) { /* an automatic transition runs: its progress along the track */
			const qreal h = tr.height() * autoLevel_;
			const qreal y0 = rest >= 0.5f ? tr.bottom() - h : tr.top();
			g.fillRect(QRectF(tr.left() + 4, y0, tr.width() - 8, h), QColor(224, 49, 43, 170));
		}
		/* scale marks */
		g.setPen(QPen(QColor("#3a3f47"), 1));
		for (int k = 0; k <= 10; k++) {
			const qreal y = tr.top() + tr.height() * k / 10.0;
			const qreal len = k % 5 == 0 ? 14.0 : 8.0;
			g.drawLine(QPointF(tr.left() - 4 - len, y), QPointF(tr.left() - 4, y));
			g.drawLine(QPointF(tr.right() + 4, y), QPointF(tr.right() + 4 + len, y));
		}
		/* the handle: wide, easy to grab */
		const qreal hw = std::min<qreal>(width() - 6, 120.0), hh = Handle() * 0.62;
		const QRectF hr(QPointF((width() - hw) / 2.0, yBar - hh / 2.0), QSizeF(hw, hh));
		QLinearGradient grad(hr.topLeft(), hr.bottomLeft());
		grad.setColorAt(0.0, dragging_ ? QColor("#f6f8fb") : QColor("#dfe3e8"));
		grad.setColorAt(1.0, dragging_ ? QColor("#c9d0d9") : QColor("#a9b0ba"));
		g.setPen(QPen(QColor("#0b0c0e"), 1));
		g.setBrush(grad);
		g.drawRoundedRect(hr, 5, 5);
		g.setPen(QPen(QColor("#e0312b"), 3));
		g.drawLine(QPointF(hr.left() + 6, hr.center().y()), QPointF(hr.right() - 6, hr.center().y()));
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		if (e->button() != Qt::LeftButton)
			return;
		dragging_ = true;
		startY_ = e->position().y();
		startPos_ = pos_;
		update();
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (!dragging_)
			return;
		const qreal travel = std::max<qreal>(1.0, Track().height());
		double p = startPos_ + (e->position().y() - startY_) / travel;
		if (e->modifiers() & Qt::ControlModifier) /* fine */
			p = startPos_ + (e->position().y() - startY_) / (travel * 4.0);
		MoveTo((float)std::clamp(p, 0.0, 1.0));
	}
	void mouseReleaseEvent(QMouseEvent *) override
	{
		dragging_ = false;
		update();
	}

private:
	myobs::Switcher *sw_;
	float pos_ = 0.0f, autoLevel_ = 0.0f;
	bool dragging_ = false;
	qreal startY_ = 0.0;
	float startPos_ = 0.0f;
};

/* the control bar of the multiview window: the default transition (the same setting as the main window's
 * «To air by default», through the command transition/default - either place changes both), CUT, TAKE (Preview
 * to air with the default transition, command «take») and the T-bar. Every control runs a command: MIDI Learn
 * learns them by a click. */
class Controls : public QFrame {
public:
	Controls(myobs::Switcher *sw, QWidget *parent) : QFrame(parent), sw_(sw)
	{
		setObjectName("mvControls");
		setStyleSheet("#mvControls { background: #121418; border-left: 1px solid #23262c; }"
			      "#mvControls QLabel { color: #9aa0a8; }"
			      "#mvControls QPushButton { background: #1c1f24; color: #e8eaed; border: 1px solid #2f343b; border-radius: 6px;"
			      " font-weight: 600; padding: 8px 6px; }"
			      "#mvControls QPushButton:pressed { background: #2a2e35; }"
			      "#mvCut { border-color: #6b2a27; } #mvCut:hover { background: #3a1716; }"
			      "#mvTake { border-color: #7a4a14; } #mvTake:hover { background: #3a2610; }"
			      "#mvControls QComboBox, #mvControls QSpinBox { background: #1c1f24; color: #e8eaed; border: 1px solid #2f343b;"
			      " border-radius: 4px; padding: 3px 6px; }");
		setFixedWidth(176);
		auto *l = new QVBoxLayout(this);
		l->setContentsMargins(10, 10, 10, 10);
		l->setSpacing(6);
		auto *title = new QLabel(TR("MultiviewUi", "To air by default"), this);
		title->setWordWrap(true);
		title->setToolTip(TR("MultiviewUi", "The same setting as «To air by default» in the main window: a change here or there changes both."));
		l->addWidget(title);
		kind_ = new QComboBox(this);
		kind_->setObjectName("mvTakeKind");
		kind_->setFocusPolicy(Qt::NoFocus);
		for (takeui::Kind k : {takeui::Kind::Cut, takeui::Kind::Fade, takeui::Kind::Merge, takeui::Kind::Stinger1, takeui::Kind::Stinger2})
			kind_->addItem(takeui::KindTitle(k), (int)k);
		kind_->setToolTip(title->toolTip());
		l->addWidget(kind_);
		ms_ = new QSpinBox(this);
		ms_->setObjectName("mvTakeMs");
		ms_->setRange(40, 10000);
		ms_->setSingleStep(100);
		ms_->setSuffix(TR("Take", " ms"));
		ms_->setToolTip(TR("Take", "Duration of the default FADE / MERGE"));
		l->addWidget(ms_);
		connect(kind_, &QComboBox::activated, this, [this]() { Store(); });
		connect(ms_, &QSpinBox::editingFinished, this, [this]() {
			Store();
			if (window())
				window()->setFocus(Qt::OtherFocusReason); /* the keys go back to the switcher */
		});
		connect(ms_, &QSpinBox::valueChanged, this, [this]() {
			if (!ms_->hasFocus()) /* arrows / wheel: at once; typing: when done */
				Store();
		});

		auto *row = new QHBoxLayout();
		row->setSpacing(6);
		cut_ = new QPushButton("CUT", this);
		cut_->setObjectName("mvCut");
		cut_->setToolTip(TR("MultiviewUi", "CUT: Preview to air at once (command «cut»)"));
		cut_->setMinimumHeight(48);
		pressbtn::OnPress(cut_, []() { myobs::Commands().RunLine("cut"); });
		take_ = new QPushButton(this);
		take_->setObjectName("mvTake");
		take_->setToolTip(TR("MultiviewUi", "TAKE: Preview to air with the default transition (command «take»)"));
		take_->setMinimumHeight(48);
		pressbtn::OnPress(take_, []() { myobs::Commands().RunLine("take"); });
		row->addWidget(cut_, 1);
		row->addWidget(take_, 1);
		l->addLayout(row);

		tbarTitle_ = new QLabel(this);
		tbarTitle_->setAlignment(Qt::AlignCenter);
		tbarTitle_->setWordWrap(true);
		l->addSpacing(6);
		l->addWidget(tbarTitle_);
		tbar_ = new TBar(sw, this);
		l->addWidget(tbar_, 1);
		value_ = new QLabel(this);
		value_->setAlignment(Qt::AlignCenter);
		l->addWidget(value_);
		auto *hint = new QLabel(TR("MultiviewUi", "Tile: left click — to air, right click — to Preview"), this);
		hint->setWordWrap(true);
		hint->setStyleSheet("color: #6f757d; font-size: 11px;");
		l->addWidget(hint);
		Refresh();
		auto *t = new QTimer(this); /* changed in the main window / by a command: shown here */
		connect(t, &QTimer::timeout, this, [this]() { Refresh(); });
		t->start(100);
	}

	TBar *Bar() const { return tbar_; }
	QComboBox *Kind() const { return kind_; }

	void Refresh()
	{
		const takeui::Spec s = sw_->DefaultTake();
		const int ms = s.ms ? (int)s.ms : s.kind == takeui::Kind::Merge ? 1000 : 500;
		if (!kind_->view()->isVisible()) {
			const QSignalBlocker b(kind_);
			kind_->setCurrentIndex(std::max(0, kind_->findData((int)s.kind)));
		}
		if (!ms_->hasFocus()) {
			const QSignalBlocker b(ms_);
			ms_->setValue(ms);
		}
		ms_->setEnabled(takeui::Timed(s.kind));
		const QString take = takeui::Timed(s.kind) ? QString("%1\n%2 %3").arg(takeui::KindTitle(s.kind)).arg(ms).arg(TR("Take", " ms").trimmed())
							   : QString("TAKE\n%1").arg(takeui::KindTitle(s.kind)); /* never a second «CUT» beside CUT */
		if (take_->text() != take)
			take_->setText(take);
		const QString tt = TR("MultiviewUi", "T-BAR · %1").arg(sw_->TBarTransition() == myobs::MixTransition::Merge ? "MERGE" : "FADE");
		if (tbarTitle_->text() != tt)
			tbarTitle_->setText(tt);
		const float rest = sw_->TBarRest();
		const int pct = (int)std::lround(std::fabs(sw_->TBar() - rest) * 100.0f);
		const QString v = QString("%1 %").arg(pct);
		if (value_->text() != v)
			value_->setText(v);
	}

private:
	void Store()
	{
		const auto k = (takeui::Kind)kind_->currentData().toInt();
		QString line = QString("transition/default %1").arg(QString::fromUtf8(myobs::Switcher::TakeKindName(k)));
		if (takeui::Timed(k))
			line += QString(" %1").arg(ms_->value());
		myobs::Commands().RunLine(line.toStdString());
		Refresh();
	}

	myobs::Switcher *sw_;
	QComboBox *kind_ = nullptr;
	QSpinBox *ms_ = nullptr;
	QPushButton *cut_ = nullptr, *take_ = nullptr;
	QLabel *tbarTitle_ = nullptr, *value_ = nullptr;
	TBar *tbar_ = nullptr;
};

/* «Мультивью»: a window of its own (any monitor, any size), the picture kept at the project format, the control
 * bar on the right. Double click outside the tiles or F11 = full screen, Esc = back to a window. */
class Window : public QWidget {
public:
	explicit Window(Host *host) : QWidget(nullptr, Qt::Window), host_(host)
	{
		setAttribute(Qt::WA_DeleteOnClose);
		setProperty("myobsHotkeys", true); /* the switcher's hot keys work here too (a monitor of the show) */
		setFocusPolicy(Qt::StrongFocus);
		setWindowTitle(TR("Multiview", "MyOBS — Multiview"));
		setStyleSheet("background: #0b0c0e; color: #c9ccd1;");
		auto *row = new QHBoxLayout(this);
		row->setContentsMargins(0, 0, 0, 0);
		row->setSpacing(0);
		auto *left = new QWidget(this);
		auto *l = new QVBoxLayout(left);
		l->setContentsMargins(4, 4, 4, 4);
		title_ = new QLabel(TR("MultiviewUi", "Multiview  ·  click a tile — to air, right click — to Preview  ·  double click outside the tiles / F11 — full screen, Esc — back"), left);
		title_->setWordWrap(true);
		auto *frame = new QFrame(left);
		auto *fl = new QVBoxLayout(frame);
		fl->setContentsMargins(0, 0, 0, 0);
		display_ = new SourceDisplay(SourceDisplay::Mode::Source, frame);
		display_->SetSource(host->Source());
		fl->addWidget(display_);
		interact_ = new Interact(display_, [this]() { isFullScreen() ? showNormal() : showFullScreen(); });
		holder_ = new AspectHolder(title_, frame, left);
		l->addWidget(holder_);
		row->addWidget(left, 1);
		controls_ = new Controls(host->Sw(), this);
		row->addWidget(controls_);
		const QByteArray geo = QSettings().value("multiview/geometry").toByteArray();
		if (geo.isEmpty() || !restoreGeometry(geo))
			resize(1380, 760);
		timer_ = new QTimer(this);
		connect(timer_, &QTimer::timeout, this, [this]() { Tick(); });
		timer_->start(500);
		Tick();
	}

	~Window() override
	{
		QSettings().setValue("multiview/geometry", saveGeometry());
		if (host_ && host_->Engine())
			host_->Engine()->SetHover(myobs::Multiview::kNone);
		display_->DestroyDisplay();
		if (host_)
			host_->WindowClosed();
	}

	SourceDisplay *Display() const { return display_; }
	Controls *ControlBar() const { return controls_; }
	Interact *Mouse() const { return interact_; }

	void Tick()
	{
		obs_video_info ovi = {};
		if (obs_get_video_info(&ovi) && ovi.base_width && ovi.base_height)
			holder_->SetAspect((double)ovi.base_width / ovi.base_height);
		display_->Sync(isVisible() && !isMinimized());
	}

protected:
	/* Esc in full screen belongs to this window (back to a window), not to «screens off» */
	bool event(QEvent *e) override
	{
		if (e->type() == QEvent::ShortcutOverride && static_cast<QKeyEvent *>(e)->key() == Qt::Key_Escape &&
		    isFullScreen()) {
			e->accept();
			return true;
		}
		return QWidget::event(e);
	}
	void closeEvent(QCloseEvent *e) override
	{
		if (host_ && host_->onWindowShown)
			host_->onWindowShown(false);
		QWidget::closeEvent(e);
	}
	void keyPressEvent(QKeyEvent *e) override
	{
		if (e->key() == Qt::Key_Escape && isFullScreen())
			showNormal();
		else if (e->key() == Qt::Key_F11)
			isFullScreen() ? showNormal() : showFullScreen();
		else
			QWidget::keyPressEvent(e);
	}

private:
	Host *host_;
	QLabel *title_ = nullptr;
	SourceDisplay *display_ = nullptr;
	AspectHolder *holder_ = nullptr;
	Interact *interact_ = nullptr;
	Controls *controls_ = nullptr;
	QTimer *timer_ = nullptr;
};

inline Host::~Host()
{
	delete timer_;
	onWindowShown = nullptr;
	delete window_; /* its display goes before the source */
	Thumbs::Get().SetExtra({});
	mv_.reset();
	if (Instance() == this)
		Instance() = nullptr;
}

inline void Host::ShowWindow(QWidget *parent, bool toggle)
{
	if (window_ && toggle) {
		window_->close();
		return;
	}
	if (!window_)
		window_ = new Window(this);
	(void)parent;
	window_->show();
	window_->raise();
	window_->activateWindow();
	if (onWindowShown)
		onWindowShown(true);
}

} // namespace mvui
