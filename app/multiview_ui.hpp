/* Multiview in the program: the engine picture (core/multiview.hpp) with names drawn by Qt, its
 * window «Мультивью» and the source for full-screen outputs («Экраны» → «Мультивью»).
 *
 * The names are small pictures redrawn only when a text changes. While the multiview is shown,
 * every input gets a thumbnail (also inputs of other tabs), so the tiles of the multiview are copies
 * of the thumbnails and no input is drawn twice. */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>

#include "display.hpp"
#include "multiview.hpp"
#include "switcher.hpp"
#include "thumbs.hpp"

#include <QCloseEvent>
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <functional>
#include <map>
#include <memory>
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

/* «Мультивью»: a window of its own (any monitor, any size), the picture kept at the project format.
 * Double click or F11 = full screen, Esc = back to a window. */
class Window : public QWidget {
public:
	explicit Window(Host *host) : QWidget(nullptr, Qt::Window), host_(host)
	{
		setAttribute(Qt::WA_DeleteOnClose);
		setProperty("myobsHotkeys", true); /* the switcher's hot keys work here too (a monitor of the show) */
		setWindowTitle(TR("Multiview", "MyOBS — Multiview"));
		setStyleSheet("background: #0b0c0e; color: #c9ccd1;");
		auto *l = new QVBoxLayout(this);
		l->setContentsMargins(4, 4, 4, 4);
		title_ = new QLabel(TR("Multiview", "Multiview  ·  double click — full screen, Esc — back"), this);
		title_->setWordWrap(true);
		auto *frame = new QFrame(this);
		auto *fl = new QVBoxLayout(frame);
		fl->setContentsMargins(0, 0, 0, 0);
		display_ = new SourceDisplay(SourceDisplay::Mode::Source, frame);
		display_->SetSource(host->Source());
		display_->installEventFilter(this);
		fl->addWidget(display_);
		holder_ = new AspectHolder(title_, frame, this);
		l->addWidget(holder_);
		const QByteArray geo = QSettings().value("multiview/geometry").toByteArray();
		if (geo.isEmpty() || !restoreGeometry(geo))
			resize(1280, 760);
		timer_ = new QTimer(this);
		connect(timer_, &QTimer::timeout, this, [this]() { Tick(); });
		timer_->start(500);
		Tick();
	}

	~Window() override
	{
		QSettings().setValue("multiview/geometry", saveGeometry());
		display_->DestroyDisplay();
		if (host_)
			host_->WindowClosed();
	}

	SourceDisplay *Display() const { return display_; }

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
	bool eventFilter(QObject *obj, QEvent *e) override
	{
		if (obj == display_ && e->type() == QEvent::MouseButtonDblClick) {
			isFullScreen() ? showNormal() : showFullScreen();
			return true;
		}
		return QWidget::eventFilter(obj, e);
	}

private:
	Host *host_;
	QLabel *title_ = nullptr;
	SourceDisplay *display_ = nullptr;
	AspectHolder *holder_ = nullptr;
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
