/* Screen outputs: any input, Program, Preview or the multiview full screen on any monitor (LED wall, hall screens,
 * presenter monitor), independently of what is on air. An input on a screen runs (clips play) while
 * off air - see core/screenfeeds.hpp. The choice per monitor is saved; the trigger action
 * «Экран: показать» switches a screen to an input.
 *
 * Screen buses («Своё переключение экрана», core/screenfeeds.hpp ScreenBuses): monitor N can show
 * screen bus N - a program channel of its own with CUT / FADE / MERGE: «Send Preview to screen N»
 * (strip «Экраны» in the main window, Alt+1..4, commands screen/send, screen/fade, screen/black,
 * screen/sound) switches the LED wall without touching the program. A send switches that monitor to its
 * bus, except the monitor of the MyOBS window (it is never covered by itself): there the bus runs and is
 * seen on the strip and in the multiview. */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>

#include "audiowidgets.hpp"
#include "commands.hpp"
#include "display.hpp"
#include "multiview_ui.hpp"
#include "screenfeeds.hpp"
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

#include "project.hpp"
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>

#include <QInputDialog>
#include <QMenu>
#include <QPushButton>
#include <QHBoxLayout>
#include <QStyle>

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
		buses_ = std::make_unique<myobs::ScreenBuses>(sw);
		for (int n = 0; n < myobs::ScreenBuses::kMax; n++)
			buses_->SetSoundBus(n, BusSetting(n, "sound", -1));
		timer_ = new QTimer();
		QObject::connect(timer_, &QTimer::timeout, [this]() { Refresh(); });
		timer_->start(250);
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
				return w->screen()->name();
		QScreen *p = QGuiApplication::primaryScreen();
		return p ? p->name() : QString();
	}
	/* monitor n (from 0) exists and is not the MyOBS window's: a send shows the bus there */
	static QString MonitorOf(int n)
	{
		const auto screens = QGuiApplication::screens();
		return n >= 0 && n < screens.size() ? screens[n]->name() : QString();
	}
	bool MonitorShowsBus(int n) const
	{
		const QString id = MonitorOf(n);
		auto it = chosen_.find(id);
		return !id.isEmpty() && it != chosen_.end() && it->second.first == Kind::Bus;
	}
	void ShowBusOnMonitor(int n, bool on)
	{
		const QString id = MonitorOf(n);
		if (!id.isEmpty())
			Set(id, on ? Kind::Bus : Kind::Off, on ? n : -1);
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
		const QString id = MonitorOf(n);
		if (!id.isEmpty() && !MonitorShowsBus(n)) {
			if (id != MainScreenName())
				Set(id, Kind::Bus, n);
			else if (note)
				*note = TR("Screens", "S%1 is the monitor of the MyOBS window: the screen runs (strip, multiview); show it there in «Screens» if you really want").arg(n + 1);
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
	void Set(const QString &screenId, Kind kind, int index = -1, bool save = true)
	{
		QScreen *screen = Find(screenId);
		if ((kind == Kind::Input && !sw_->InputScene(index)) || (kind == Kind::Multiview && !mvui::Source()) ||
		    (kind == Kind::Bus && !buses_->Source(index)))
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
			else if (kind == Kind::Multiview) {
				w->Display()->SetSource(mvui::Source());
				new mvui::Interact(w->Display()); /* a mouse on that screen: click a tile = to air, right = Preview */
			}
			else if (kind == Kind::Bus)
				w->Display()->SetSource(buses_->Source(index)); /* the screen's own switcher */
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
		else if (w == "bus" || w == QString::fromUtf8("шина"))
			Set(id, Kind::Bus, n - 1);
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
			if (i < myobs::ScreenBuses::kMax)
				combo->addItem(TR("Screens", "Own switching: screen S%1 (strip «Screens», Alt+%1)").arg(i + 1), QString("bus:%1").arg(i));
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
		auto *hint = new QLabel(TR("Screens", "An input on a screen runs independently of the program: the clip plays, the camera runs. The trigger «Screen: show» switches the screen by itself.") + "\n" +
					TR("Screens", "«Own switching»: the screen has its own program with CUT / FADE / MERGE — select a clip in Preview and press the screen's button in the «Screens» strip (or Alt+1…4): it goes there and plays, the program does not change."),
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
	std::unique_ptr<myobs::ScreenBuses> buses_;
	std::map<QString, std::unique_ptr<ScreenWindow>> windows_;
	std::map<QString, std::pair<Kind, int>> chosen_;
	QTimer *timer_ = nullptr;
};

namespace screensui {

/* style of the strip «Экраны» and the tile badge (added to the window's style); blue = screen tally */
inline const char *kStyle = R"(
QLabel#scrTitle { color: #8a8f97; font-size: 11px; }
QPushButton#scrBus { background: #1b1d21; color: #c9ccd1; border: 1px solid #3a3f47; padding: 4px 8px; font-size: 11px; }
QPushButton#scrBus[shown="true"] { background: #1f4f9e; border-color: #2f7bea; color: #fff; font-weight: bold; }
QPushButton#scrBus[going="true"] { background: #173a72; border-color: #5b9bff; color: #fff; }
QLabel#scrNote { color: #ffb347; font-size: 11px; }
QLabel#tileScreens { background: #1f4f9e; color: #fff; border: 1px solid #2f7bea; font-size: 10px; font-weight: bold; padding: 0 3px; }
)";

inline void SetFlag(QWidget *w, const char *name, bool on)
{
	if (w->property(name).toBool() == on && w->property(name).isValid())
		return;
	w->setProperty(name, on);
	w->style()->unpolish(w);
	w->style()->polish(w);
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

/* «Экраны» in the main window: a button per screen S1..S4 (more with more monitors) with what it shows
 * and the blue tally. Click = Preview to that screen with its default transition; right click = input,
 * transition, play policy, sound, black, its monitor, the multiview. */
class Strip : public QWidget {
public:
	Strip(ScreenOutputs *out, myobs::Switcher *sw, QWidget *parent) : QWidget(parent), out_(out), sw_(sw)
	{
		auto *row = new QHBoxLayout(this);
		row->setContentsMargins(0, 0, 0, 0);
		row->setSpacing(4);
		auto *title = new QLabel(TR("Screens", "Screens"), this);
		title->setObjectName("scrTitle");
		row->addWidget(title);
		const int n = std::clamp((int)QGuiApplication::screens().size(), 4, myobs::ScreenBuses::kMax);
		for (int i = 0; i < n; i++) {
			auto *b = new QPushButton(this);
			b->setObjectName("scrBus");
			b->setContextMenuPolicy(Qt::CustomContextMenu);
			connect(b, &QPushButton::clicked, this, [i]() { myobs::Commands().Run("screen/send", {i + 1}); });
			connect(b, &QPushButton::customContextMenuRequested, this, [this, i]() { Menu(i); });
			row->addWidget(b);
			buttons_.push_back(b);
		}
		note_ = new QLabel(this);
		note_->setObjectName("scrNote");
		note_->setWordWrap(true);
		note_->setMaximumWidth(420);
		note_->hide();
		row->addWidget(note_);
		Refresh();
	}

	/* a warning under the strip for a few seconds (restart on the program, the MyOBS monitor) */
	void Note(const QString &text)
	{
		note_->setText(text);
		note_->setToolTip(text);
		note_->setVisible(!text.isEmpty());
		noteUntil_ = QDateTime::currentMSecsSinceEpoch() + 7000;
	}

	/* window timer: names, lights, the multiview tiles, what the project keeps */
	void Refresh()
	{
		myobs::ScreenBuses *bus = out_->Buses();
		if (!bus)
			return;
		const auto monitors = QGuiApplication::screens();
		std::vector<obs_source_t *> mvSources;
		QStringList mvNames;
		const bool mv = ShowInMultiview();
		for (int i = 0; i < (int)buttons_.size(); i++) {
			QPushButton *b = buttons_[i];
			const int input = bus->Input(i);
			const QString full = input >= 0 ? QString::fromStdString(sw_->InputName(input)) : TR("Screens", "black");
			const QString shown = QString("S%1 · %2").arg(i + 1).arg(b->fontMetrics().elidedText(full, Qt::ElideMiddle, 130));
			if (b->text() != shown)
				b->setText(shown);
			QString where = i < monitors.size()
						? (out_->MonitorShowsBus(i) ? TR("Screens", "on monitor %1 (%2)").arg(i + 1).arg(monitors[i]->name())
									    : TR("Screens", "monitor %1 shows something else (right click → show on the monitor)").arg(i + 1))
						: TR("Screens", "no monitor %1 — the screen runs (multiview)").arg(i + 1);
			const QString tip = TR("Screens", "Screen S%1: %2\n%3\nClick — Preview to this screen: %4 %5 ms, %6; sound: %7.\nRight click — an input, transition, start of the clip, sound, black.\nThe program does not change.")
						    .arg(i + 1)
						    .arg(full)
						    .arg(where)
						    .arg(TransitionText(ScreenOutputs::DefaultTransition(i)))
						    .arg(ScreenOutputs::DefaultMs(i))
						    .arg(PlayText(ScreenOutputs::DefaultPlay(i)))
						    .arg(SoundText(bus->SoundBus(i)));
			if (b->toolTip() != tip)
				b->setToolTip(tip);
			SetFlag(b, "shown", input >= 0 && !bus->Transitioning(i));
			SetFlag(b, "going", bus->Transitioning(i));
			if (mv && (input >= 0 || out_->MonitorShowsBus(i))) {
				mvSources.push_back(bus->Source(i));
				mvNames << QString("S%1  ·  %2").arg(i + 1).arg(full);
			}
		}
		if (mvui::Host *h = mvui::Host::Instance())
			h->SetScreenTiles(mvSources, mvNames);
		if (note_->isVisible() && QDateTime::currentMSecsSinceEpoch() > noteUntil_)
			note_->hide();
	}

	static bool ShowInMultiview() { return proj::Store().value("screenbus/multiview", true).toBool(); }

	void Menu(int i)
	{
		myobs::ScreenBuses *bus = out_->Buses();
		QMenu menu(this);
		menu.addSection(TR("Screens", "Screen S%1").arg(i + 1));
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
		QAction *monitor = nullptr;
		if (i < QGuiApplication::screens().size()) {
			monitor = menu.addAction(TR("Screens", "Show on monitor %1").arg(i + 1));
			monitor->setCheckable(true);
			monitor->setChecked(out_->MonitorShowsBus(i));
		}
		QAction *mv = menu.addAction(TR("Screens", "Screens in the multiview"));
		mv->setCheckable(true);
		mv->setChecked(ShowInMultiview());
		QAction *dialog = menu.addAction(TR("Screens", "Screens — full-screen outputs…"));
		QAction *got = menu.exec(QCursor::pos());
		if (!got)
			return;
		if (got == sendPv)
			myobs::Commands().Run("screen/send", {i + 1, "preview"});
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
		} else if (got == dialog) {
			out_->Dialog(window());
		}
		for (auto &[a, k] : inputActs)
			if (got == a)
				myobs::Commands().Run("screen/send", {i + 1, k + 1});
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

	QPushButton *Button(int i) const { return i >= 0 && i < (int)buttons_.size() ? buttons_[i] : nullptr; }

private:
	ScreenOutputs *out_;
	myobs::Switcher *sw_;
	std::vector<QPushButton *> buttons_;
	QLabel *note_ = nullptr;
	qint64 noteUntil_ = 0;
};

} // namespace screensui
