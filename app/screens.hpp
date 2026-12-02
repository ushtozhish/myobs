/* Screen outputs: any input, Program, Preview or the multiview full screen on any monitor (LED wall, hall screens,
 * presenter monitor), independently of what is on air. An input on a screen runs (clips play) while
 * off air - see core/screenfeeds.hpp. The choice per monitor is saved; the trigger action
 * «Экран: показать» switches a screen to an input. */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>

#include "display.hpp"
#include "multiview_ui.hpp"
#include "screenfeeds.hpp"
#include "switcher.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QGuiApplication>
#include <QLabel>
#include <QScreen>
#include <QSettings>

#include "project.hpp"
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>

#include <functional>
#include <map>
#include <memory>

/* A full-screen output window: never takes the focus (the keyboard stays with the main window, hot keys
 * keep working), optionally over all windows and without the mouse cursor (settings per screen). */
class ScreenWindow : public QWidget {
public:
	ScreenWindow(SourceDisplay::Mode mode)
		: QWidget(nullptr, Qt::FramelessWindowHint | Qt::Tool | Qt::WindowDoesNotAcceptFocus)
	{
		setAttribute(Qt::WA_ShowWithoutActivating);
		setFocusPolicy(Qt::NoFocus);
		setStyleSheet("background: black;");
		auto *l = new QVBoxLayout(this);
		l->setContentsMargins(0, 0, 0, 0);
		display_ = new SourceDisplay(mode, this);
		display_->SetBackground(0xFF000000); /* a screen of another format: black around the picture */
		display_->setFocusPolicy(Qt::NoFocus);
		l->addWidget(display_);
	}

	/* full screen on that monitor, in its own pixels whatever its scaling (and the main window's) */
	void PlaceOn(QScreen *screen)
	{
		screen_ = screen;
		create(); /* the native window first, put on the target screen before it gets a size */
		if (windowHandle())
			windowHandle()->setScreen(screen);
		setGeometry(screen->geometry());
		showFullScreen();
		ApplyNative();
		QTimer::singleShot(200, this, [this]() { ApplyNative(); }); /* after Qt's own DPI adjustment */
	}

	void SetOnTop(bool on)
	{
		onTop_ = on;
		ApplyNative();
	}
	void SetHideCursor(bool on)
	{
		hideCursor_ = on;
		const QCursor c = on ? QCursor(Qt::BlankCursor) : QCursor(Qt::ArrowCursor);
		setCursor(c);
		display_->setCursor(c);
	}
	bool OnTop() const { return onTop_; }
	SourceDisplay *Display() const { return display_; }

	/* the native window: exactly the monitor's rectangle, no activation, topmost or not */
	void ApplyNative()
	{
#ifdef _WIN32
		if (!testAttribute(Qt::WA_WState_Created))
			return;
		HWND h = (HWND)winId();
		LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
		const LONG_PTR want = ex | WS_EX_NOACTIVATE;
		if (want != ex)
			SetWindowLongPtrW(h, GWL_EXSTYLE, want);
		RECT r = {};
		bool haveMonitor = false;
		if (screen_) { /* the monitor by its device name (\\.\DISPLAY2) */
			struct Find {
				std::wstring name;
				RECT rect;
				bool found;
			} f = {screen_->name().toStdWString(), {}, false};
			EnumDisplayMonitors(
				nullptr, nullptr,
				[](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
					auto *f = reinterpret_cast<Find *>(p);
					MONITORINFOEXW mi = {};
					mi.cbSize = sizeof(mi);
					if (GetMonitorInfoW(m, &mi) && f->name == mi.szDevice) {
						f->rect = mi.rcMonitor;
						f->found = true;
						return FALSE;
					}
					return TRUE;
				},
				(LPARAM)&f);
			r = f.rect;
			haveMonitor = f.found;
		}
		RECT have = {};
		GetWindowRect(h, &have);
		const bool place = haveMonitor && (have.left != r.left || have.top != r.top || have.right != r.right || have.bottom != r.bottom);
		if (place)
			blog(LOG_INFO, "[MyOBS Screens] %s: window %ld,%ld %ldx%ld put on the monitor %ld,%ld %ldx%ld",
			     screen_->name().toUtf8().constData(), have.left, have.top, have.right - have.left, have.bottom - have.top, r.left,
			     r.top, r.right - r.left, r.bottom - r.top);
		SetWindowPos(h, onTop_ ? HWND_TOPMOST : HWND_NOTOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
			     SWP_NOACTIVATE | SWP_NOOWNERZORDER | (place ? 0 : (SWP_NOMOVE | SWP_NOSIZE)));
#endif
	}

private:
	SourceDisplay *display_;
	QScreen *screen_ = nullptr;
	bool onTop_ = false;
	bool hideCursor_ = true;
};

class ScreenOutputs {
public:
	using Kind = myobs::ScreenFeeds::Kind;

	/* names(): current input names, for the dialog */
	ScreenOutputs(myobs::Switcher *sw, std::function<QStringList()> names) : sw_(sw), names_(std::move(names))
	{
		timer_ = new QTimer();
		QObject::connect(timer_, &QTimer::timeout, [this]() { Refresh(); });
		timer_->start(250);
	}

	~ScreenOutputs()
	{
		delete timer_;
		windows_.clear();
	}

	/* index: input for Kind::Input */
	void Set(const QString &screenId, Kind kind, int index = -1, bool save = true)
	{
		QScreen *screen = Find(screenId);
		if ((kind == Kind::Input && !sw_->InputScene(index)) || (kind == Kind::Multiview && !mvui::Source()))
			kind = Kind::Off;
		feeds_.Show(screenId.toStdString(), kind, kind == Kind::Input ? sw_->InputScene(index) : nullptr);
		chosen_[screenId] = {kind, index};
		windows_.erase(screenId);
		if (kind != Kind::Off && screen) {
			auto w = std::make_unique<ScreenWindow>(kind == Kind::Program ? SourceDisplay::Mode::Program
										: SourceDisplay::Mode::Source);
			if (kind == Kind::Input)
				w->Display()->SetSource(sw_->InputScene(index));
			else if (kind == Kind::ProgramClean)
				w->Display()->SetSource(sw_->CleanProgram()); /* the program without overlays */
			else if (kind == Kind::Multiview)
				w->Display()->SetSource(mvui::Source());
			w->SetOnTop(OnTop(screenId));
			w->SetHideCursor(HideCursor(screenId));
			w->PlaceOn(screen);
			windows_[screenId] = std::move(w);
		}
		if (save)
			proj::Store().setValue("screens/" + screenId, Encode(kind, index));
	}

	void Restore()
	{
		for (QScreen *sc : QGuiApplication::screens()) {
			const QString v = proj::Store().value("screens/" + sc->name()).toString();
			int index = -1;
			const Kind kind = Decode(v, index);
			if (kind != Kind::Off)
				Set(sc->name(), kind, index, false);
		}
	}

	/* command «screen <n> <what>»: n = monitor number from 1 (as in the «Экраны» window);
	 * what = off | program | preview | multiview | input number from 1 (or the input's index via inputIndex) */
	bool SetByNumber(int n, const QString &what, int inputIndex = -1)
	{
		const auto screens = QGuiApplication::screens();
		if (n < 1 || n > screens.size())
			return false;
		const QString id = screens[n - 1]->name();
		const QString w = what.trimmed().toLower();
		if (w == "off" || w == "0" || w == TR("Screens", "off") || w == QString::fromUtf8("выкл"))
			Set(id, Kind::Off);
		else if (w == "program" || w == TR("Screens", "program") || w == QString::fromUtf8("эфир"))
			Set(id, Kind::Program);
		else if (w == "clean" || w == "programclean" || w == TR("Screens", "clean") || w == QString::fromUtf8("чистый"))
			Set(id, Kind::ProgramClean);
		else if (w == "preview")
			Set(id, Kind::Preview);
		else if (w == "multiview" || w == TR("Screens", "multiview") || w == QString::fromUtf8("мультивью"))
			Set(id, Kind::Multiview);
		else if (inputIndex >= 0 && sw_->InputScene(inputIndex))
			Set(id, Kind::Input, inputIndex);
		else
			return false;
		return true;
	}

	/* «Поверх всех окон»: by default on for a monitor other than the main window's (saved per screen) */
	static bool OnTop(const QString &screenId)
	{
		const QVariant v = proj::Store().value("screens/" + screenId + "/ontop");
		if (v.isValid())
			return v.toBool();
		QScreen *primary = QGuiApplication::primaryScreen();
		for (QWidget *w : QApplication::topLevelWidgets())
			if (w->objectName() == "MyOBS" && w->screen()) {
				primary = w->screen();
				break;
			}
		return !primary || primary->name() != screenId;
	}
	static bool HideCursor(const QString &screenId)
	{
		return proj::Store().value("screens/" + screenId + "/hidecursor", true).toBool();
	}
	void SetOnTop(const QString &screenId, bool on)
	{
		proj::Store().setValue("screens/" + screenId + "/ontop", on);
		if (ScreenWindow *w = WindowOf(screenId))
			w->SetOnTop(on);
	}
	void SetHideCursor(const QString &screenId, bool on)
	{
		proj::Store().setValue("screens/" + screenId + "/hidecursor", on);
		if (ScreenWindow *w = WindowOf(screenId))
			w->SetHideCursor(on);
	}
	/* commands screen/ontop, screen/cursor: n = monitor number from 1; state on | off | toggle (empty) */
	bool SetOptionByNumber(int n, const QString &state, bool ontop)
	{
		const auto screens = QGuiApplication::screens();
		if (n < 1 || n > screens.size())
			return false;
		const QString id = screens[n - 1]->name();
		const bool cur = ontop ? OnTop(id) : !HideCursor(id);
		const QString s = state.trimmed().toLower();
		const bool on = s == "on" || s == "1" ? true : s == "off" || s == "0" ? false : !cur;
		if (ontop)
			SetOnTop(id, on);
		else
			SetHideCursor(id, !on); /* screen/cursor on = the cursor is shown */
		return true;
	}

	/* hot key «Выключить все экраны» */
	void AllOff()
	{
		std::map<QString, std::pair<Kind, int>> chosen = chosen_;
		for (auto &[id, c] : chosen)
			if (c.first != Kind::Off)
				Set(id, Kind::Off);
	}

	/* an input was removed: screens showing it go off, later indices move down */
	void InputRemoved(int index)
	{
		std::map<QString, std::pair<Kind, int>> chosen = chosen_;
		for (auto &[id, c] : chosen)
			if (c.first == Kind::Input && c.second >= index)
				Set(id, c.second == index ? Kind::Off : Kind::Input, c.second == index ? -1 : c.second - 1);
	}

	/* the full-screen window of a monitor (demo screenshots) */
	ScreenWindow *WindowOf(const QString &screenId) const
	{
		auto it = windows_.find(screenId);
		return it == windows_.end() ? nullptr : it->second.get();
	}

	void Dialog(QWidget *parent)
	{
		QDialog d(parent);
		d.setWindowTitle(TR("Screens", "Screens — full-screen outputs"));
		auto *root = new QVBoxLayout(&d);
		auto *grid = new QGridLayout();
		root->addLayout(grid);
		const QStringList names = names_();
		const auto screens = QGuiApplication::screens();
		QScreen *mine = parent && parent->window() ? parent->window()->screen() : nullptr;
		for (int i = 0; i < screens.size(); i++) {
			QScreen *sc = screens[i];
			QString title = TR("Screens", "Screen %1: %2 (%3×%4)")
						.arg(i + 1)
						.arg(sc->model().isEmpty() ? sc->name() : sc->model())
						.arg((int)(sc->size().width() * sc->devicePixelRatio()))
						.arg((int)(sc->size().height() * sc->devicePixelRatio()));
			if (sc == mine)
				title += TR("Screens", "  — the MyOBS window is here");
			grid->addWidget(new QLabel(title, &d), i, 0);
			auto *combo = new QComboBox(&d);
			combo->addItem(TR("Screens", "Off"), "off");
			combo->addItem(TR("Screens", "Program (on air)"), "program");
			combo->addItem(TR("Screens", "Program without overlays"), "programclean");
			combo->addItem("Preview", "preview");
			combo->addItem(TR("Screens", "Multiview (Program, Preview and all inputs)"), "multiview");
			for (int k = 0; k < names.size(); k++)
				combo->addItem(names[k], QString("input:%1").arg(k));
			auto it = chosen_.find(sc->name());
			if (it != chosen_.end())
				combo->setCurrentIndex(std::max(0, combo->findData(Encode(it->second.first, it->second.second))));
			const QString id = sc->name();
			QObject::connect(combo, &QComboBox::currentIndexChanged, &d, [this, combo, id]() {
				int index = -1;
				const Kind kind = Decode(combo->currentData().toString(), index);
				Set(id, kind, index);
			});
			grid->addWidget(combo, i, 1);
			auto *top = new QCheckBox(TR("Screens", "Always on top"), &d);
			top->setToolTip(TR("Screens", "The output stays over all other windows (on by default for a monitor other than the MyOBS window's)"));
			top->setChecked(OnTop(id));
			QObject::connect(top, &QCheckBox::toggled, &d, [this, id](bool on) { SetOnTop(id, on); });
			grid->addWidget(top, i, 2);
			auto *cursor = new QCheckBox(TR("Screens", "Hide the cursor"), &d);
			cursor->setToolTip(TR("Screens", "No mouse pointer over the picture of this screen"));
			cursor->setChecked(HideCursor(id));
			QObject::connect(cursor, &QCheckBox::toggled, &d, [this, id](bool on) { SetHideCursor(id, on); });
			grid->addWidget(cursor, i, 3);
		}
		grid->setColumnStretch(1, 1);
		auto *hint = new QLabel(TR("Screens", "An input on a screen runs independently of the program: the clip plays, the camera runs. The trigger «Screen: show» switches the screen by itself."),
					&d);
		hint->setWordWrap(true);
		root->addWidget(hint);
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Close, &d);
		QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
		root->addWidget(bb);
		d.resize(860, 120 + 40 * (int)screens.size());
		d.exec();
	}

private:
	static QString Encode(Kind kind, int index)
	{
		switch (kind) {
		case Kind::Program:
			return "program";
		case Kind::ProgramClean:
			return "programclean";
		case Kind::Preview:
			return "preview";
		case Kind::Multiview:
			return "multiview";
		case Kind::Input:
			return QString("input:%1").arg(index);
		default:
			return "off";
		}
	}
	static Kind Decode(const QString &v, int &index)
	{
		if (v == "program")
			return Kind::Program;
		if (v == "programclean")
			return Kind::ProgramClean;
		if (v == "preview")
			return Kind::Preview;
		if (v == "multiview")
			return Kind::Multiview;
		if (v.startsWith("input:")) {
			index = v.mid(6).toInt();
			return Kind::Input;
		}
		return Kind::Off;
	}
	static QScreen *Find(const QString &id)
	{
		for (QScreen *sc : QGuiApplication::screens())
			if (sc->name() == id)
				return sc;
		return nullptr;
	}

	/* keeps displays bound to their windows; Preview screens follow the preview */
	void Refresh()
	{
		for (auto &[id, w] : windows_) {
			if (chosen_[id].first == Kind::Preview)
				w->Display()->SetSource(sw_->InputScene(sw_->Preview()));
			w->Display()->Sync(w->isVisible());
		}
	}

	myobs::Switcher *sw_;
	std::function<QStringList()> names_;
	myobs::ScreenFeeds feeds_;
	std::map<QString, std::unique_ptr<ScreenWindow>> windows_;
	std::map<QString, std::pair<Kind, int>> chosen_;
	QTimer *timer_ = nullptr;
};
