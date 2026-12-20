/* Screen outputs: any input, Program, Preview or the multiview full screen on any monitor (LED wall, hall screens,
 * presenter monitor), independently of what is on air. An input on a screen runs (clips play) while
 * off air - see core/screenfeeds.hpp. The choice per monitor is saved; the trigger action
 * «Экран: показать» switches a screen to an input.
 *
 * Screen buses («Своё переключение экрана», core/screenfeeds.hpp ScreenBuses): monitor N can show
 * screen bus N - a program channel of its own with CUT / FADE / MERGE: «Send Preview to screen N»
 * (strip «Экраны» in the main window, Alt+1..4, commands screen/send, screen/fade, screen/black,
 * screen/sound) switches the LED wall without touching the program.
 *
 * Monitors are numbered as Windows numbers them (\\.\DISPLAYn, core/screenmap.hpp), never by Qt's list
 * order. Screen S n goes to monitor n unless the operator chose another one («S1 → monitor 2», right click on
 * the strip); a monitor shows only its own bus. On the monitor of the MyOBS window a bus is shown only when
 * the operator says so: asked once at the first click (remembered per monitor) or «Show on the monitor of the
 * MyOBS window» in the screen's menu; otherwise the bus runs and is seen on the strip and in the multiview.
 * Output windows belong to a monitor's device name: a monitor unplugged takes its window away (nothing jumps
 * to another monitor) and gets it back when it returns. */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>

#include "audiowidgets.hpp"
#include "commands.hpp"
#include "display.hpp"
#include "multiview_ui.hpp"
#include "screenfeeds.hpp"
#include "monitors.hpp"
#include "screenmap.hpp"
#include "switcher.hpp"

#include <QActionGroup>
#include <QApplication>
#include <QDateTime>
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
#include <QPointer>

#include "project.hpp"
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>

#include <QInputDialog>
#include <QMenu>
#include <QMouseEvent>
#include <QToolTip>
#include <QMessageBox>
#include <QPushButton>
#include <QHBoxLayout>
#include <QStyle>

#include <cmath>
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

	/* full screen on monitor `monitorId` (its Windows device name \\.\DISPLAY2), in its own pixels whatever its
	 * scaling (and the main window's). Not Qt's «full screen»: Qt puts such a window on the screen it believes it
	 * is on and converts the rectangle with that screen's scale (a window made on a 150 % monitor for a 100 %
	 * one landed off the target). The native window is put on the monitor's rectangle by its HMONITOR. */
	void PlaceOn(QScreen *screen, const QString &monitorId)
	{
		screen_ = screen;
		monitor_ = monitorId;
		create(); /* the native window first, put on the target screen before it gets a size */
		if (windowHandle() && screen)
			windowHandle()->setScreen(screen);
		if (screen)
			setGeometry(screen->geometry());
		show();
		ApplyNative();
		QTimer::singleShot(200, this, [this]() { ApplyNative(); }); /* after Qt's own DPI adjustment */
		QTimer::singleShot(600, this, [this]() { Verify("placed"); });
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
	QString MonitorId() const { return monitor_; }

	/* where the window really is (GetWindowRect + MonitorFromWindow) against its monitor, into the log */
	monitors::Where Verify(const char *why)
	{
		const monitors::Where w = monitors::WhereIs(this, monitor_);
		blog(w.ok ? LOG_INFO : LOG_WARNING, "[MyOBS Screens] %s: output window (%s) at %d,%d %dx%d px on %s - %s", monitor_.toUtf8().constData(),
		     why, w.rect.x(), w.rect.y(), w.rect.width(), w.rect.height(),
		     w.monitor.isEmpty() ? "no monitor" : w.monitor.toUtf8().constData(), w.ok ? "OK" : "WRONG MONITOR");
		return w;
	}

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
		const bool haveMonitor = monitors::FindMonitor(monitor_, &r) != nullptr;
		if (!haveMonitor && !missingLogged_) {
			missingLogged_ = true;
			blog(LOG_WARNING, "[MyOBS Screens] %s: no such monitor in Windows - the output window is not placed", monitor_.toUtf8().constData());
		}
		RECT have = {};
		GetWindowRect(h, &have);
		const bool place = haveMonitor && (have.left != r.left || have.top != r.top || have.right != r.right || have.bottom != r.bottom);
		if (place)
			blog(LOG_INFO, "[MyOBS Screens] %s: window %ld,%ld %ldx%ld put on the monitor %ld,%ld %ldx%ld", monitor_.toUtf8().constData(),
			     have.left, have.top, have.right - have.left, have.bottom - have.top, r.left, r.top, r.right - r.left, r.bottom - r.top);
		SetWindowPos(h, onTop_ ? HWND_TOPMOST : HWND_NOTOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
			     SWP_NOACTIVATE | SWP_NOOWNERZORDER | (place ? 0 : (SWP_NOMOVE | SWP_NOSIZE)));
#endif
	}

protected:
#ifdef _WIN32
	/* moved onto a monitor of another scale, or the monitors changed: Qt resizes the window by the scale of
	 * the move (WM_DPICHANGED) - put it back on its monitor's rectangle */
	bool nativeEvent(const QByteArray &type, void *message, qintptr *result) override
	{
		const MSG *m = static_cast<const MSG *>(message);
		if (m && (m->message == WM_DPICHANGED || m->message == WM_DISPLAYCHANGE))
			QTimer::singleShot(0, this, [this]() { ApplyNative(); });
		return QWidget::nativeEvent(type, message, result);
	}
#endif

private:
	SourceDisplay *display_;
	QScreen *screen_ = nullptr;
	QString monitor_;
	bool onTop_ = false;
	bool hideCursor_ = true;
	bool missingLogged_ = false;
};

class ScreenOutputs {
public:
	using Kind = myobs::ScreenFeeds::Kind;

	/* names(): current input names, for the dialog */
	ScreenOutputs(myobs::Switcher *sw, std::function<QStringList()> names) : sw_(sw), names_(std::move(names))
	{
		buses_ = std::make_unique<myobs::ScreenBuses>(sw);
		for (int n = 0; n < myobs::ScreenBuses::kMax; n++)
			buses_->SetSoundBus(n, BusSetting(n, "sound", -1));
		timer_ = new QTimer();
		QObject::connect(timer_, &QTimer::timeout, [this]() { Refresh(); });
		timer_->start(250);
		/* monitors come, go, change order or the primary: windows stay with their device names */
		QObject::connect(qGuiApp, &QGuiApplication::screenAdded, timer_, [this](QScreen *sc) {
			monitors::Log("a monitor connected");
			MonitorAdded(monitors::IdOf(sc));
		});
		QObject::connect(qGuiApp, &QGuiApplication::screenRemoved, timer_, [this](QScreen *sc) {
			auto it = idOf_.find(sc); /* Qt's list may not have it any more: the id it had */
			MonitorRemoved(it != idOf_.end() ? it->second : sc->name());
		});
		QObject::connect(qGuiApp, &QGuiApplication::primaryScreenChanged, timer_, [this](QScreen *) { UpdateMonitors(); });
		monitors::Log("start");
		LoadRouting();
	}

	~ScreenOutputs()
	{
		delete timer_;
		windows_.clear(); /* the displays first: they draw the buses' pictures */
		buses_.reset();
	}

	myobs::ScreenBuses *Buses() const { return buses_.get(); }

	/* ---- screen buses: defaults per screen (project), sending ---- */
	static int BusSetting(int n, const char *key, int def)
	{
		return proj::Store().value(QString("screenbus/%1/%2").arg(n + 1).arg(key), def).toInt();
	}
	static void SetBusSetting(int n, const char *key, int v)
	{
		proj::Store().setValue(QString("screenbus/%1/%2").arg(n + 1).arg(key), v);
	}
	static myobs::ScreenTransition DefaultTransition(int n)
	{
		return (myobs::ScreenTransition)std::clamp(BusSetting(n, "transition", (int)myobs::ScreenTransition::Fade), 0, 2);
	}
	static uint32_t DefaultMs(int n) { return (uint32_t)std::clamp(BusSetting(n, "ms", 500), 1, 60000); }
	static myobs::ScreenPlay DefaultPlay(int n)
	{
		return (myobs::ScreenPlay)std::clamp(BusSetting(n, "play", (int)myobs::ScreenPlay::Restart), 0, 2);
	}
	void SetSound(int n, int bus)
	{
		SetBusSetting(n, "sound", bus);
		buses_->SetSoundBus(n, bus);
	}

	/* the name of the monitor the MyOBS window is on */
	static QString MainScreenName()
	{
		for (QWidget *w : QApplication::topLevelWidgets())
			if (w->objectName() == "MyOBS" && w->screen())
				return monitors::IdOf(w->screen());
		return monitors::IdOf(QGuiApplication::primaryScreen());
	}
	/* ---- monitors (numbers as in Windows, core/screenmap.hpp) ---- */
	using Monitor = myobs::screenmap::Monitor;
	using SendPlan = myobs::screenmap::SendPlan;
	using MainPolicy = myobs::screenmap::MainPolicy;
	const myobs::screenmap::Routing &Routing() const { return routing_; }

	/* «Monitor 2: DELL U2720Q 3840×2160 — MyOBS main window» (menu, tooltips, the «Screens» window) */
	static QString MonitorLabel(const Monitor &m, bool withMain = true)
	{
		QString s = TR("Screens", "Monitor %1: %2 %3×%4").arg(m.number).arg(QString::fromStdString(m.model)).arg(m.width).arg(m.height);
		if (withMain && m.mainWindow)
			s += TR("Screens", " — MyOBS main window");
		return s;
	}
	/* the monitor bus n (from 0) goes to ("" = none now) */
	QString MonitorOf(int n) const { return QString::fromStdString(routing_.MonitorOf(n)); }
	/* bus n is on its monitor now (that monitor shows exactly bus n) */
	bool MonitorShowsBus(int n) const { return routing_.Shows(n); }
	SendPlan Plan(int n) const { return routing_.Plan(n); }
	void ShowBusOnMonitor(int n, bool on)
	{
		const QString id = MonitorOf(n);
		if (!id.isEmpty())
			Set(id, on ? Kind::Bus : Kind::Off, on ? n : -1);
	}
	/* explicit monitor of bus n: a device name, "-" = none, "" = by default (monitor n + 1) */
	void SetTarget(int n, const QString &id)
	{
		if (n < 0 || n >= myobs::ScreenBuses::kMax)
			return;
		proj::Store().setValue(QString("screenbus/%1/monitor").arg(n + 1), id);
		routing_.SetTarget(n, id.toStdString());
		SyncShown();
	}
	/* a bus on the monitor of the MyOBS window: ask / show / never (saved per monitor) */
	void SetMainPolicy(const QString &id, MainPolicy p)
	{
		proj::Store().setValue("screens/" + id + "/overwindow", (int)p);
		routing_.SetPolicy(id.toStdString(), p);
	}

	/* the short note for a send that shows nothing on a monitor (one line in the strip) */
	QString PlanNote(int n, const SendPlan &p) const
	{
		using W = SendPlan::What;
		switch (p.what) {
		case W::AskMain:
		case W::MainNever:
			return TR("Screens", "S%1: monitor %2 has the MyOBS window — not shown (right click → show there)").arg(n + 1).arg(p.number);
		case W::NoMonitor:
			return TR("Screens", "S%1: no monitor %1 — the screen runs (strip, multiview)").arg(n + 1);
		case W::Disconnected:
			return TR("Screens", "S%1: its monitor is not connected — the screen runs (strip, multiview)").arg(n + 1);
		case W::Taken:
			return TR("Screens", "S%1: monitor %2 shows S%3 (chosen) — the screen runs (strip, multiview)").arg(n + 1).arg(p.number).arg(p.takenBy + 1);
		default:
			return {};
		}
	}

	/* «Send to screen n» (n from 0): input -1 = Preview. Messages for the window go to `note`. */
	myobs::ScreenBuses::SendResult Send(int n, int input, myobs::ScreenTransition tr, uint32_t ms, myobs::ScreenPlay play, QString *note = nullptr)
	{
		if (input < 0)
			input = sw_->Preview();
		const auto r = buses_->Send(n, input, tr, ms, play);
		if (r == myobs::ScreenBuses::SendResult::BadScreen || r == myobs::ScreenBuses::SendResult::BadInput)
			return r;
		SetBusSetting(n, "input", input);
		UpdateMonitors();
		const SendPlan p = routing_.Send(n);
		if (p.what == SendPlan::What::Show)
			Set(QString::fromStdString(p.monitor), Kind::Bus, n);
		if (note)
			*note = PlanNote(n, p);
		blog(LOG_INFO, "[MyOBS Screens] send S%d -> %s (monitor %d, %d)", n + 1, p.monitor.c_str(), p.number, (int)p.what);
		monitors::Log("send");
		if (ScreenWindow *w = WindowOf(QString::fromStdString(p.monitor))) {
			w->Verify("send");
			QPointer<ScreenWindow> later(w);
			QTimer::singleShot(700, timer_, [later]() {
				if (later)
					later->Verify("send, after placing");
			});
		}
		if (r == myobs::ScreenBuses::SendResult::RestartsProgram && note)
			*note = TR("Screens", "«%1» is on the program: «from the start» restarted it there too (one playback). Use «from where it is» to keep the program running.")
					.arg(QString::fromStdString(sw_->InputName(input)));
		return r;
	}
	bool Black(int n, uint32_t ms)
	{
		const bool ok = buses_->Black(n, ms);
		if (ok)
			SetBusSetting(n, "input", -1);
		return ok;
	}
	/* the screens' contents of the project come back (CUT, the clips as their off-air mode says) */
	void RestoreBuses()
	{
		for (int n = 0; n < myobs::ScreenBuses::kMax; n++) {
			const int input = BusSetting(n, "input", -1);
			if (input >= 0 && input < sw_->InputCount())
				buses_->Send(n, input, myobs::ScreenTransition::Cut, 0, myobs::ScreenPlay::OffAirMode);
		}
	}

	/* index: input for Kind::Input */
	void Set(const QString &monitorId, Kind kind, int index = -1, bool save = true)
	{
		const QString screenId = monitors::Canon(monitorId); /* a Qt name (0.11 projects, triggers) -> \\.\DISPLAYn */
		QScreen *screen = Find(screenId);
		if (kind == Kind::Bus) /* a monitor shows only its own bus (an old binding becomes it) */
			index = routing_.SetShown(screenId.toStdString(), index);
		if ((kind == Kind::Input && !sw_->InputScene(index)) || (kind == Kind::Multiview && !mvui::Source()) ||
		    (kind == Kind::Bus && !buses_->Source(index)))
			kind = Kind::Off;
		if (kind != Kind::Bus)
			routing_.SetShown(screenId.toStdString(), -1);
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
			else if (kind == Kind::Multiview) {
				w->Display()->SetSource(mvui::Source());
				new mvui::Interact(w->Display()); /* a mouse on that screen: click a tile = to air, right = Preview */
			}
			else if (kind == Kind::Bus)
				w->Display()->SetSource(buses_->Source(index)); /* the screen's own switcher */
			w->SetOnTop(OnTop(screenId));
			w->SetHideCursor(HideCursor(screenId));
			w->PlaceOn(screen, screenId);
			windows_[screenId] = std::move(w);
		}
		if (save)
			proj::Store().setValue("screens/" + screenId, Encode(kind, index));
	}

	void Restore()
	{
		LoadRouting();
		for (const monitors::Screen &sc : monitors::List())
			RestoreMonitor(sc.id);
	}

	/* command «screen <n> <what>»: n = monitor number from 1 (as in Windows and the «Экраны» window);
	 * what = off | program | preview | multiview | bus | input number from 1 (or the input's index via inputIndex) */
	bool SetByNumber(int n, const QString &what, int inputIndex = -1)
	{
		UpdateMonitors();
		const Monitor *m = routing_.ByNumber(n);
		if (!m)
			return false;
		const QString id = QString::fromStdString(m->id);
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
		else if (w == "bus" || w == QString::fromUtf8("шина")) {
			const int bus = routing_.BusOf(m->id);
			if (bus < 0)
				return false;
			Set(id, Kind::Bus, bus);
		}
		else if (inputIndex >= 0 && sw_->InputScene(inputIndex))
			Set(id, Kind::Input, inputIndex);
		else
			return false;
		return true;
	}

	/* «Поверх всех окон»: by default on for a monitor other than the main window's (saved per screen) */
	static bool OnTop(const QString &screenId)
	{
		const QVariant v = Stored(screenId, "/ontop");
		if (v.isValid())
			return v.toBool();
		return MainScreenName() != screenId;
	}
	static bool HideCursor(const QString &screenId)
	{
		const QVariant v = Stored(screenId, "/hidecursor");
		return v.isValid() ? v.toBool() : true;
	}
	/* a monitor's saved value; 0.11 saved it under Qt's name of the monitor («DELL U2720Q») */
	static QVariant Stored(const QString &id, const QString &suffix)
	{
		const QVariant v = proj::Store().value("screens/" + id + suffix);
		if (v.isValid() && !(v.typeId() == QMetaType::QString && v.toString().isEmpty()))
			return v;
		if (QScreen *sc = monitors::ScreenOf(id))
			if (sc->name() != id)
				return proj::Store().value("screens/" + sc->name() + suffix);
		return {};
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
		UpdateMonitors();
		const Monitor *m = routing_.ByNumber(n);
		if (!m)
			return false;
		const QString id = QString::fromStdString(m->id);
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
		for (int n = 0; n < myobs::ScreenBuses::kMax; n++) { /* what the screen buses keep for the project */
			const int in = BusSetting(n, "input", -1);
			if (in == index)
				SetBusSetting(n, "input", -1);
			else if (in > index)
				SetBusSetting(n, "input", in - 1);
		}
		std::map<QString, std::pair<Kind, int>> chosen = chosen_;
		for (auto &[id, c] : chosen)
			if (c.first == Kind::Input && c.second >= index)
				Set(id, c.second == index ? Kind::Off : Kind::Input, c.second == index ? -1 : c.second - 1);
	}

	/* the inputs were reordered (tile drag): every screen keeps showing its input (the window and the
	 * screen bus hold the input itself, nothing is redrawn); only the saved positions follow */
	void InputMoved(const std::function<int(int)> &at)
	{
		for (int n = 0; n < myobs::ScreenBuses::kMax; n++) {
			const int in = BusSetting(n, "input", -1);
			if (in >= 0 && at(in) != in)
				SetBusSetting(n, "input", at(in));
		}
		for (auto &[id, c] : chosen_)
			if (c.first == Kind::Input && c.second >= 0 && at(c.second) != c.second) {
				c.second = at(c.second);
				proj::Store().setValue("screens/" + id, Encode(c.first, c.second));
			}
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
		UpdateMonitors();
		const std::vector<Monitor> monitors = routing_.Monitors(); /* by number, as in Windows */
		for (int i = 0; i < (int)monitors.size(); i++) {
			const Monitor &m = monitors[i];
			auto *label = new QLabel(MonitorLabel(m), &d);
			label->setToolTip(QString::fromStdString(m.id));
			label->setWordWrap(true);
			grid->addWidget(label, i, 0);
			auto *combo = new QComboBox(&d);
			combo->addItem(TR("Screens", "Off"), "off");
			combo->addItem(TR("Screens", "Program (on air)"), "program");
			combo->addItem(TR("Screens", "Program without overlays"), "programclean");
			combo->addItem("Preview", "preview");
			combo->addItem(TR("Screens", "Multiview (Program, Preview and all inputs)"), "multiview");
			const int bus = routing_.BusOf(m.id);
			if (bus >= 0)
				combo->addItem(TR("Screens", "Own switching: screen S%1 (strip «Screens», Alt+%1)").arg(bus + 1), QString("bus:%1").arg(bus));
			for (int k = 0; k < names.size(); k++)
				combo->addItem(names[k], QString("input:%1").arg(k));
			const QString id = QString::fromStdString(m.id);
			auto it = chosen_.find(id);
			if (it != chosen_.end())
				combo->setCurrentIndex(std::max(0, combo->findData(Encode(it->second.first, it->second.second))));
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
		auto *hint = new QLabel(TR("Screens", "An input on a screen runs independently of the program: the clip plays, the camera runs. The trigger «Screen: show» switches the screen by itself.") + "\n" +
					TR("Screens", "«Own switching»: the screen has its own program with CUT / FADE / MERGE — select a clip in Preview and press the screen's button in the «Screens» strip (or Alt+1…4): it goes there and plays, the program does not change."),
					&d);
		hint->setWordWrap(true);
		root->addWidget(hint);
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Close, &d);
		QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
		root->addWidget(bb);
		d.resize(860, 120 + 40 * (int)monitors.size());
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
		case Kind::Bus:
			return QString("bus:%1").arg(index);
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
		if (v.startsWith("bus:")) {
			index = v.mid(4).toInt();
			return Kind::Bus;
		}
		if (v.startsWith("input:")) {
			index = v.mid(6).toInt();
			return Kind::Input;
		}
		return Kind::Off;
	}
	static QScreen *Find(const QString &id) { return monitors::ScreenOf(id); }

	/* the project's explicit monitors of the buses and the answers for the MyOBS monitor */
	void LoadRouting()
	{
		for (int n = 0; n < myobs::ScreenBuses::kMax; n++)
		{
			QString t = proj::Store().value(QString("screenbus/%1/monitor").arg(n + 1)).toString();
			if (!t.isEmpty() && t != myobs::screenmap::Routing::kNone)
				t = monitors::Canon(t); /* saved by Qt's name (0.11): its device name */
			routing_.SetTarget(n, t.toStdString());
		}
		UpdateMonitors(true);
		for (const Monitor &m : routing_.Monitors()) {
			const int p = Stored(QString::fromStdString(m.id), "/overwindow").toInt();
			routing_.SetPolicy(m.id, (MainPolicy)std::clamp(p, 0, 2));
		}
	}

	/* the connected monitors into the routing (when the list or the main window's monitor changed) */
	void UpdateMonitors(bool force = false)
	{
		const QString main = MainScreenName();
		QStringList sig{main};
		std::vector<Monitor> list;
		for (const monitors::Screen &sc : monitors::List()) {
			Monitor m;
			m.id = sc.id.toStdString();
			m.model = sc.model.toStdString();
			m.width = sc.widthPx;
			m.height = sc.heightPx;
			m.mainWindow = sc.id == main;
			sig << sc.id + QString("@%1x%2").arg(m.width).arg(m.height);
			idOf_[sc.qt] = sc.id;
			list.push_back(std::move(m));
		}
		if (!force && sig == monitorsSig_)
			return;
		monitorsSig_ = sig;
		routing_.SetMonitors(std::move(list));
		for (const Monitor &m : routing_.Monitors()) /* a monitor seen for the first time: its saved answer */
			if (routing_.Policy(m.id) == MainPolicy::Ask) {
				const int p = Stored(QString::fromStdString(m.id), "/overwindow").toInt();
				routing_.SetPolicy(m.id, (MainPolicy)std::clamp(p, 0, 2));
			}
		SyncShown();
	}

	/* monitors in screen-bus mode show the bus the routing gives them now (after a choice or a change) */
	void SyncShown()
	{
		const std::map<QString, std::pair<Kind, int>> chosen = chosen_;
		for (const auto &[id, c] : chosen) {
			if (c.first != Kind::Bus || !Find(id))
				continue;
			const int want = routing_.Shown(id.toStdString());
			if (want != c.second)
				Set(id, want < 0 ? Kind::Off : Kind::Bus, want);
		}
	}

	/* what the project keeps for a monitor comes back on it (start, a monitor plugged in) */
	void RestoreMonitor(const QString &id)
	{
		const QString v = Stored(id, "").toString();
		int index = -1;
		const Kind kind = Decode(v, index);
		if (kind == Kind::Off)
			return;
		Set(id, kind, index, false);
		auto it = chosen_.find(id);
		if (kind == Kind::Bus && it != chosen_.end() && Encode(it->second.first, it->second.second) != v) {
			blog(LOG_INFO, "[MyOBS Screens] %s: old binding %s corrected to %s", id.toUtf8().constData(), v.toUtf8().constData(),
			     Encode(it->second.first, it->second.second).toUtf8().constData());
			proj::Store().setValue("screens/" + id, Encode(it->second.first, it->second.second));
		}
	}

	/* a monitor plugged in: what it showed (still chosen) or what the project keeps comes back */
	void MonitorAdded(const QString &id)
	{
		UpdateMonitors(true);
		auto it = chosen_.find(id);
		if (it != chosen_.end() && it->second.first != Kind::Off)
			Set(id, it->second.first, it->second.second, false);
		else
			RestoreMonitor(id);
		blog(LOG_INFO, "[MyOBS Screens] monitor %s connected", id.toUtf8().constData());
	}
	/* a monitor unplugged: its window goes (Qt would move it onto another monitor); the choice stays */
	void MonitorRemoved(const QString &id)
	{
		windows_.erase(id);
		blog(LOG_INFO, "[MyOBS Screens] monitor %s disconnected: its output waits for it", id.toUtf8().constData());
		QTimer::singleShot(0, timer_, [this]() { UpdateMonitors(true); }); /* Qt's list without it */
	}

	/* keeps displays bound to their windows; Preview screens follow the preview */
	void Refresh()
	{
		UpdateMonitors(); /* the MyOBS window moved to another monitor, a resolution changed */
		for (auto &[id, w] : windows_) {
			if (chosen_[id].first == Kind::Preview)
				w->Display()->SetSource(sw_->InputScene(sw_->Preview()));
			w->Display()->Sync(w->isVisible());
		}
	}

	myobs::Switcher *sw_;
	std::function<QStringList()> names_;
	myobs::ScreenFeeds feeds_;
	std::unique_ptr<myobs::ScreenBuses> buses_;
	std::map<QString, std::unique_ptr<ScreenWindow>> windows_;
	std::map<QString, std::pair<Kind, int>> chosen_;
	myobs::screenmap::Routing routing_{myobs::ScreenBuses::kMax};
	QStringList monitorsSig_;
	std::map<QScreen *, QString> idOf_; // Qt's screen -> monitor id (a screen being removed is no longer listed)
	QTimer *timer_ = nullptr;
};

namespace screensui {

/* style of the strip «Экраны» and the tile badge (added to the window's style); blue = screen tally */
inline const char *kStyle = R"(
QLabel#tileScreens { background: #1f4f9e; color: #fff; border: 1px solid #2f7bea; font-size: 10px; font-weight: bold; padding: 0 3px; }
QLabel#tileScreens[idle="true"] { background: #26324a; color: #8f9bb3; border: 1px dashed #3d5a8a; }
)";

inline void SetFlag(QWidget *w, const char *name, bool on)
{
	if (w->property(name).toBool() == on && w->property(name).isValid())
		return;
	w->setProperty(name, on);
	w->style()->unpolish(w);
	w->style()->polish(w);
	w->updateGeometry(); /* «shown» is bold: the button grows with its text, never cuts it */
}

inline QString TransitionText(myobs::ScreenTransition t)
{
	return t == myobs::ScreenTransition::Cut ? "CUT" : t == myobs::ScreenTransition::Merge ? "MERGE" : "FADE";
}
inline QString PlayText(myobs::ScreenPlay p)
{
	return p == myobs::ScreenPlay::Restart ? TR("Screens", "from the start")
	       : p == myobs::ScreenPlay::Continue ? TR("Screens", "from where it is")
						 : TR("Screens", "as its off-air mode");
}
inline QString SoundText(int bus)
{
	return bus < 0 ? TR("Screens", "silent") : bus == 0 ? TR("Screens", "into Master") : TR("Screens", "into bus %1").arg(audioui::BusLetter(bus));
}

/* «Экраны ▴» in the strip at the bottom of the main window: its menu lists S1..S4 (more with more monitors) with
 * what each shows (a check mark = something is on it); a click sends Preview to that screen with its default
 * transition, a right click on an item = that screen's own menu (input, transition, play policy, sound, black,
 * its monitor, the multiview); «Настроить экраны…» = the screens window. */
class Strip : public QWidget {
public:
	Strip(ScreenOutputs *out, myobs::Switcher *sw, QWidget *parent) : QWidget(parent), out_(out), sw_(sw)
	{
		auto *row = new QHBoxLayout(this);
		row->setContentsMargins(0, 0, 0, 0);
		row->setSpacing(0);
		button_ = new QPushButton(TR("Screens", "Screens ▴"), this);
		button_->setObjectName("screensMenu");
		button_->setToolTip(TR("Screens", "Screens S1…S4: full-screen outputs to monitors and LED. Click on a screen in the menu — Preview to it; right click — its settings."));
		connect(button_, &QPushButton::clicked, this, [this]() { OpenMenu(); });
		row->addWidget(button_);
		const int monitors = std::max((int)QGuiApplication::screens().size(), out_->Routing().MaxNumber());
		count_ = std::clamp(monitors, 4, myobs::ScreenBuses::kMax);
		Refresh();
	}

	QPushButton *Button() const { return button_; }
	int Count() const { return count_; }

	/* a warning for a few seconds (restart on the program, the MyOBS monitor): a tooltip over «Экраны ▴» and
	 * in its tooltip until it ends */
	void Note(const QString &text)
	{
		noteText_ = text;
		noteUntil_ = QDateTime::currentMSecsSinceEpoch() + 7000;
		if (!text.isEmpty() && button_->isVisible())
			QToolTip::showText(button_->mapToGlobal(QPoint(0, -button_->height())), text, button_, QRect(), 7000);
	}
	QString NoteText() const { return QDateTime::currentMSecsSinceEpoch() <= noteUntil_ ? noteText_ : QString(); }

	/* the menu of the button: S1..Sn with what they show, then «Настроить экраны…» */
	QMenu *BuildMenu(QWidget *parent)
	{
		auto *menu = new QMenu(parent);
		menu->setObjectName("screensMenuList");
		menu->setToolTipsVisible(true);
		myobs::ScreenBuses *bus = out_->Buses();
		for (int i = 0; i < count_; i++) {
			const int input = bus ? bus->Input(i) : -1;
			const QString full = input >= 0 ? QString::fromStdString(sw_->InputName(input)) : TR("Screens", "black");
			QAction *a = menu->addAction(QString("%1 · %2").arg(BusTitle(i), full));
			a->setCheckable(true);
			a->setChecked(input >= 0); /* something is on this screen */
			a->setData(i);
			a->setToolTip(Tip(i, full));
			connect(a, &QAction::triggered, this, [this, i]() { Click(i); });
		}
		menu->addSeparator();
		QAction *setup = menu->addAction(TR("Screens", "Set up screens…"));
		setup->setData(-1);
		connect(setup, &QAction::triggered, this, [this]() { out_->Dialog(window()); });
		/* a right click on S n: that screen's own menu */
		menu->installEventFilter(this);
		return menu;
	}
	void OpenMenu()
	{
		QMenu *menu = BuildMenu(this);
		menu->setAttribute(Qt::WA_DeleteOnClose);
		const QSize sz = menu->sizeHint();
		const QPoint top = button_->mapToGlobal(QPoint(0, 0));
		QScreen *screen = button_->screen();
		const bool above = !screen || top.y() - sz.height() >= screen->availableGeometry().top();
		menu->popup(above ? top - QPoint(0, sz.height()) : button_->mapToGlobal(QPoint(0, button_->height())));
	}

	/* a click on S n: on the monitor of the MyOBS window not decided yet - asked once, then sent */
	void Click(int i) { SendAsking(i, {i + 1}); }
	void SendAsking(int i, const myobs::CommandArgs &args)
	{
		const auto plan = out_->Plan(i);
		if (plan.what == ScreenOutputs::SendPlan::What::AskMain && AskMainWindow(i, plan) == 1)
			out_->ShowBusOnMonitor(i, true); /* this time only */
		myobs::Commands().Run("screen/send", args);
	}

	/* «Monitor 1 is the screen of the MyOBS window. Show over it?» - 0 no, 1 yes this time, 2 remembered */
	int AskMainWindow(int i, const ScreenOutputs::SendPlan &plan)
	{
		QMessageBox box(this);
		box.setIcon(QMessageBox::Question);
		box.setWindowTitle(TR("Screens", "Screen S%1").arg(i + 1));
		box.setText(TR("Screens", "Monitor %1 is the screen of the MyOBS window. Show S%2 over it?").arg(plan.number).arg(i + 1));
		box.setInformativeText(TR("Screens", "The picture covers MyOBS on that monitor (Esc turns all screens off). «No»: S%1 runs in the strip and the multiview.").arg(i + 1));
		QPushButton *over = box.addButton(TR("Screens", "Show over the window"), QMessageBox::AcceptRole);
		box.addButton(TR("Screens", "No"), QMessageBox::RejectRole);
		auto *remember = new QCheckBox(TR("Screens", "Remember for this monitor"), &box);
		remember->setChecked(true);
		box.setCheckBox(remember);
		box.setDefaultButton(over);
		askBox_ = &box;
		box.exec();
		askBox_ = nullptr;
		const bool yes = box.clickedButton() == over;
		if (remember->isChecked()) {
			out_->SetMainPolicy(QString::fromStdString(plan.monitor), yes ? ScreenOutputs::MainPolicy::Show : ScreenOutputs::MainPolicy::Never);
			return yes ? 2 : 0;
		}
		return yes ? 1 : 0;
	}
	QMessageBox *AskBox() const { return askBox_; } /* demo screenshot of the question */

	/* window timer: the multiview tiles, the note's end */
	void Refresh()
	{
		myobs::ScreenBuses *bus = out_->Buses();
		if (!bus)
			return;
		std::vector<obs_source_t *> mvSources;
		QStringList mvNames;
		const bool mv = ShowInMultiview();
		for (int i = 0; i < count_; i++) {
			const int input = bus->Input(i);
			const QString full = input >= 0 ? QString::fromStdString(sw_->InputName(input)) : TR("Screens", "black");
			if (mv && (input >= 0 || out_->MonitorShowsBus(i))) {
				mvSources.push_back(bus->LookSource(i)); /* looking at it does not put its input on air */
				mvNames << QString("S%1  ·  %2").arg(i + 1).arg(full);
			}
		}
		if (mvui::Host *h = mvui::Host::Instance())
			h->SetScreenTiles(mvSources, mvNames);
		const QString note = NoteText();
		const QString tip = note.isEmpty() ? TR("Screens", "Screens S1…S4: full-screen outputs to monitors and LED. Click on a screen in the menu — Preview to it; right click — its settings.")
						   : note;
		if (button_->toolTip() != tip)
			button_->setToolTip(tip);
	}

	QString Tip(int i, const QString &full) const
	{
		myobs::ScreenBuses *bus = out_->Buses();
		return TR("Screens", "Screen S%1: %2\n%3\nClick — Preview to this screen: %4 %5 ms, %6; sound: %7.\nRight click — an input, transition, start of the clip, sound, black.\nThe program does not change.")
			.arg(i + 1)
			.arg(full)
			.arg(Where(i))
			.arg(TransitionText(ScreenOutputs::DefaultTransition(i)))
			.arg(ScreenOutputs::DefaultMs(i))
			.arg(PlayText(ScreenOutputs::DefaultPlay(i)))
			.arg(SoundText(bus ? bus->SoundBus(i) : -1));
	}

	/* «S1», or «S1 → monitor 2» / «S1 → no monitor» when the operator chose its monitor */
	QString BusTitle(int i) const
	{
		const auto &r = out_->Routing();
		if (!r.Explicit(i))
			return QString("S%1").arg(i + 1);
		const std::string t = r.Target(i);
		const auto *m = r.Find(t);
		if (t == myobs::screenmap::Routing::kNone)
			return TR("Screens", "S%1 → no monitor").arg(i + 1);
		return m ? TR("Screens", "S%1 → monitor %2").arg(i + 1).arg(m->number) : TR("Screens", "S%1 → monitor (not connected)").arg(i + 1);
	}

	/* where screen i is seen: its monitor (name, resolution, the MyOBS window) or why it is on none */
	QString Where(int i, bool hints = true) const
	{
		using W = ScreenOutputs::SendPlan::What;
		const auto plan = out_->Plan(i);
		const auto *m = out_->Routing().Find(plan.monitor);
		const QString label = m ? ScreenOutputs::MonitorLabel(*m) : QString();
		if (m && out_->MonitorShowsBus(i))
			return TR("Screens", "Shown on %1").arg(label);
		switch (plan.what) {
		case W::AskMain:
		case W::MainNever:
			return hints ? TR("Screens", "%1: not shown there (right click → «Show on the monitor of the MyOBS window»)").arg(label)
				     : TR("Screens", "%1: not shown there").arg(label);
		case W::Show:
			return hints ? TR("Screens", "%1 shows something else (a click shows the screen there)").arg(label)
				     : TR("Screens", "%1 shows something else").arg(label);
		default:
			return out_->PlanNote(i, plan);
		}
	}

	static bool ShowInMultiview() { return proj::Store().value("screenbus/multiview", true).toBool(); }

	void Menu(int i)
	{
		myobs::ScreenBuses *bus = out_->Buses();
		QMenu menu(this);
		menu.addSection(TR("Screens", "Screen S%1").arg(i + 1));
		QAction *whereAct = menu.addAction(Where(i, false)); /* its monitor: number, name, resolution, the MyOBS window */
		whereAct->setEnabled(false);
		const int pv = sw_->Preview();
		QAction *sendPv = menu.addAction(TR("Screens", "Preview to the screen (%1)").arg(pv >= 0 ? QString::fromStdString(sw_->InputName(pv)) : QString("—")));
		sendPv->setEnabled(pv >= 0);
		QMenu *inputs = menu.addMenu(TR("Screens", "Input to the screen"));
		std::vector<std::pair<QAction *, int>> inputActs;
		for (int k = 0; k < sw_->InputCount(); k++)
			inputActs.push_back({inputs->addAction(QString("%1 · %2").arg(k + 1).arg(QString::fromStdString(sw_->InputName(k)))), k});
		QAction *black = menu.addAction(TR("Screens", "To black (fade)"));
		QAction *clear = menu.addAction(TR("Screens", "Clear at once (black)"));
		menu.addSection(TR("Screens", "Default for this screen"));
		QMenu *trMenu = menu.addMenu(TR("Screens", "Transition: %1 %2 ms").arg(TransitionText(ScreenOutputs::DefaultTransition(i))).arg(ScreenOutputs::DefaultMs(i)));
		auto *trGroup = new QActionGroup(trMenu);
		std::vector<std::pair<QAction *, int>> trActs;
		for (auto t : {myobs::ScreenTransition::Cut, myobs::ScreenTransition::Fade, myobs::ScreenTransition::Merge}) {
			QAction *a = trMenu->addAction(TransitionText(t));
			a->setCheckable(true);
			a->setChecked(ScreenOutputs::DefaultTransition(i) == t);
			trGroup->addAction(a);
			trActs.push_back({a, (int)t});
		}
		trMenu->addSeparator();
		QAction *msAct = trMenu->addAction(TR("Screens", "Duration…"));
		QMenu *playMenu = menu.addMenu(TR("Screens", "The clip starts: %1").arg(PlayText(ScreenOutputs::DefaultPlay(i))));
		auto *playGroup = new QActionGroup(playMenu);
		std::vector<std::pair<QAction *, int>> playActs;
		for (auto p : {myobs::ScreenPlay::Restart, myobs::ScreenPlay::Continue, myobs::ScreenPlay::OffAirMode}) {
			QAction *a = playMenu->addAction(PlayText(p));
			a->setCheckable(true);
			a->setChecked(ScreenOutputs::DefaultPlay(i) == p);
			playGroup->addAction(a);
			playActs.push_back({a, (int)p});
		}
		QMenu *soundMenu = menu.addMenu(TR("Screens", "Sound: %1").arg(SoundText(bus->SoundBus(i))));
		auto *soundGroup = new QActionGroup(soundMenu);
		std::vector<std::pair<QAction *, int>> soundActs;
		for (int b = -1; b < audioui::BusCount(); b++) {
			QAction *a = soundMenu->addAction(SoundText(b));
			a->setCheckable(true);
			a->setChecked(bus->SoundBus(i) == b);
			soundGroup->addAction(a);
			soundActs.push_back({a, b});
		}
		menu.addSeparator();
		/* its monitor: by default the one with its number (as in Windows), or any other one */
		const auto &routing = out_->Routing();
		const auto plan = out_->Plan(i);
		const auto *target = routing.Find(plan.monitor);
		QMenu *monMenu = menu.addMenu(TR("Screens", "Monitor: %1")
						      .arg(target ? ScreenOutputs::MonitorLabel(*target, false)
								  : routing.Target(i) == myobs::screenmap::Routing::kNone ? TR("Screens", "none (strip and multiview)")
														       : TR("Screens", "none now")));
		auto *monGroup = new QActionGroup(monMenu);
		std::vector<std::pair<QAction *, QString>> monActs;
		auto addMon = [&](const QString &text, const QString &id, bool checked) {
			QAction *a = monMenu->addAction(text);
			a->setCheckable(true);
			a->setChecked(checked);
			monGroup->addAction(a);
			monActs.push_back({a, id});
		};
		const auto *def = routing.ByNumber(i + 1);
		addMon(def ? TR("Screens", "By default: %1").arg(ScreenOutputs::MonitorLabel(*def)) : TR("Screens", "By default: monitor %1 (not connected)").arg(i + 1),
		       QString(), !routing.Explicit(i));
		monMenu->addSeparator();
		for (const auto &m : routing.Monitors()) {
			if (def && m.id == def->id)
				continue;
			QString text = ScreenOutputs::MonitorLabel(m);
			const int other = routing.BusOf(m.id);
			if (other >= 0 && other != i)
				text += TR("Screens", " (now S%1)").arg(other + 1);
			addMon(text, QString::fromStdString(m.id), routing.Explicit(i) && routing.Target(i) == m.id);
		}
		addMon(TR("Screens", "No monitor (strip and multiview)"), QString(myobs::screenmap::Routing::kNone),
		       routing.Target(i) == myobs::screenmap::Routing::kNone);
		QAction *monitor = nullptr;
		QAction *overWindow = nullptr;
		if (target) {
			monitor = menu.addAction(TR("Screens", "Show on monitor %1").arg(target->number));
			monitor->setCheckable(true);
			monitor->setChecked(out_->MonitorShowsBus(i));
			if (target->mainWindow) { /* the operator's own choice, seen in the menu */
				overWindow = menu.addAction(TR("Screens", "Show on the monitor of the MyOBS window"));
				overWindow->setCheckable(true);
				overWindow->setChecked(routing.Policy(target->id) == ScreenOutputs::MainPolicy::Show);
				overWindow->setToolTip(TR("Screens", "Monitor %1 has the MyOBS window: a send covers it (Esc turns all screens off)").arg(target->number));
			}
		}
		QAction *mv = menu.addAction(TR("Screens", "Screens in the multiview"));
		mv->setCheckable(true);
		mv->setChecked(ShowInMultiview());
		QAction *dialog = menu.addAction(TR("Screens", "Screens — full-screen outputs…"));
		QAction *got = menu.exec(QCursor::pos());
		if (!got)
			return;
		if (got == sendPv)
			SendAsking(i, {i + 1, "preview"});
		else if (got == black)
			myobs::Commands().Run("screen/black", {i + 1, (int)ScreenOutputs::DefaultMs(i)});
		else if (got == clear)
			myobs::Commands().Run("screen/black", {i + 1});
		else if (got == msAct) {
			bool ok = false;
			const int ms = QInputDialog::getInt(this, TR("Screens", "Screen S%1").arg(i + 1), TR("Screens", "Transition duration, ms:"),
							    (int)ScreenOutputs::DefaultMs(i), 40, 60000, 100, &ok);
			if (ok)
				ScreenOutputs::SetBusSetting(i, "ms", ms);
		} else if (got == mv) {
			proj::Store().setValue("screenbus/multiview", mv->isChecked());
		} else if (got == monitor) {
			out_->ShowBusOnMonitor(i, monitor->isChecked());
		} else if (got == overWindow && target) {
			const QString id = QString::fromStdString(target->id);
			out_->SetMainPolicy(id, overWindow->isChecked() ? ScreenOutputs::MainPolicy::Show : ScreenOutputs::MainPolicy::Never);
			out_->ShowBusOnMonitor(i, overWindow->isChecked());
		} else if (got == dialog) {
			out_->Dialog(window());
		}
		for (auto &[a, k] : inputActs)
			if (got == a)
				SendAsking(i, {i + 1, k + 1});
		for (auto &[a, id] : monActs)
			if (got == a)
				out_->SetTarget(i, id);
		for (auto &[a, t] : trActs)
			if (got == a)
				ScreenOutputs::SetBusSetting(i, "transition", t);
		for (auto &[a, p] : playActs)
			if (got == a)
				ScreenOutputs::SetBusSetting(i, "play", p);
		for (auto &[a, b] : soundActs)
			if (got == a)
				out_->SetSound(i, b);
		Refresh();
	}

protected:
	/* the menu of the button: a right click on S n opens that screen's own menu */
	bool eventFilter(QObject *obj, QEvent *e) override
	{
		auto *menu = qobject_cast<QMenu *>(obj);
		if (menu && (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::MouseButtonRelease) &&
		    static_cast<QMouseEvent *>(e)->button() == Qt::RightButton) {
			QAction *a = menu->actionAt(static_cast<QMouseEvent *>(e)->position().toPoint());
			if (a && a->data().isValid() && a->data().toInt() >= 0) {
				if (e->type() == QEvent::MouseButtonRelease) {
					const int i = a->data().toInt();
					menu->close();
					QTimer::singleShot(0, this, [this, i]() { Menu(i); });
				}
				return true;
			}
		}
		return QWidget::eventFilter(obj, e);
	}

private:
	ScreenOutputs *out_;
	myobs::Switcher *sw_;
	QPushButton *button_ = nullptr;
	int count_ = 4;
	QString noteText_;
	qint64 noteUntil_ = 0;
	QMessageBox *askBox_ = nullptr;
};

} // namespace screensui
