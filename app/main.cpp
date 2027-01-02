/* MyOBS — live production program on the OBS engine (libobs).
 *
 * Stage 1: engine on the discrete GPU, engine plugins and our own ones («Клип»), Preview and
 * Program monitors at the project format, the switcher (CUT / FADE on a frame boundary) and
 * the input tiles, the load line.
 *
 * The log is written to %LOCALAPPDATA%/MyOBS/logs (one file per start).
 */

#include <obs.hpp>
#include <util/base.h>
#include <util/platform.h>

#include "plugins.hpp"
#include "switcher.hpp"
#include "inputs.hpp"
#include "blank.hpp"
#include "mixer.hpp"
#include "perfmon.hpp"
#include "demo.hpp"
#include "settings.hpp"
#include "appcommands.hpp"
#include "control.hpp"
#include "project_ui.hpp"
#include "multiview_ui.hpp"
#include "analytics.hpp"
#include "vcam_ui.hpp"
#include "theme.hpp"
#include "clip_demo.hpp"
#include "i18n.hpp"
#include "crashdump.hpp"

#include <QPainter>
#include <QMimeData>
#include <QDropEvent>
#include <QDragEnterEvent>
#include <QAbstractButton>
#include <QApplication>
#include <QCloseEvent>
#include <QDateTime>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSpinBox>
#include <QTabBar>
#include <QFrame>
#include <QStyle>
#include <QTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QSplitter>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <cstdarg>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>

#include <QIcon>
#include "display.hpp"
#include "demo_ui.hpp"
#include "uiwatch.hpp"
#include "hangwatch.hpp"
#include "metrics.hpp"
#include "stress.hpp"
#ifdef _WIN32
#include "gpu.hpp"
#include "sysload.hpp"
#include <windows.h>
#endif


namespace {

/* ---- log to file ---- */

std::wstring g_crashDir, g_logFile;
FILE *g_log = nullptr;
std::mutex g_logMutex;

void LogHandler(int level, const char *format, va_list args, void *)
{
	char buf[8192];
	std::vsnprintf(buf, sizeof(buf), format, args);
	std::lock_guard<std::mutex> lock(g_logMutex);
	if (g_log) {
		const char *tag = level <= LOG_ERROR ? "error" : level <= LOG_WARNING ? "warning" : "info";
		std::fprintf(g_log, "%s %s: %s\n", QTime::currentTime().toString("HH:mm:ss.zzz").toUtf8().constData(),
			     tag, buf);
		std::fflush(g_log);
	}
}

void OpenLog()
{
	const QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/MyOBS/logs";
	QDir().mkpath(dir);
	const QString path = dir + "/myobs-" + QDateTime::currentDateTime().toString("yyyy-MM-dd_HH-mm-ss") + ".txt";
	g_log = _wfopen(reinterpret_cast<const wchar_t *>(path.utf16()), L"w");
	base_set_log_handler(LogHandler, nullptr);
	/* a crash writes a minidump and this log into %LOCALAPPDATA%\MyOBS\crashes (crashdump.hpp) */
	const QString crashes = QDir::toNativeSeparators(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/MyOBS/crashes");
	g_crashDir = crashes.toStdWString();
	g_logFile = QDir::toNativeSeparators(path).toStdWString();
	crashdump::Install(g_crashDir, g_logFile);
}

const char *kStyle = R"(
QWidget#MyOBS { background: #15171a; color: #d8dade; font-size: 12px; }
QLabel#monitorTitle { color: #c9ccd1; font-size: 12px; padding: 1px 0; }
QLabel#load { color: #8a8f97; }
QLabel#loadBad { color: #ff6b5a; }
QLabel#perfWarn { background: #5a1714; color: #fff; border: 1px solid #e0312b; padding: 3px 8px; font-size: 12px; font-weight: bold; }
QPushButton { background: #22252a; color: #d8dade; border: 1px solid #33373e; padding: 5px 12px; }
QPushButton:hover { background: #2a2e34; }
QPushButton:pressed { background: #33373e; }
QPushButton#cut { background: #5a1714; border-color: #e0312b; font-weight: bold; min-width: 70px; }
QPushButton#fade { background: #4a2c0c; border-color: #f28c1e; font-weight: bold; min-width: 70px; }
QSpinBox { background: #1b1d21; color: #d8dade; border: 1px solid #33373e; padding: 3px; }
QSpinBox::up-button, QSpinBox::down-button { width: 16px; background: #2a2e34; border-left: 1px solid #33373e; }
QSpinBox::up-button:hover, QSpinBox::down-button:hover { background: #33373e; }
QSpinBox::up-arrow { width: 0; height: 0; border-left: 4px solid transparent; border-right: 4px solid transparent; border-bottom: 5px solid #c9ccd1; }
QSpinBox::down-arrow { width: 0; height: 0; border-left: 4px solid transparent; border-right: 4px solid transparent; border-top: 5px solid #c9ccd1; }
QLabel#switchStatus { color: #f28c1e; }
QWidget#tilesHost { background: #15171a; }
QScrollArea { background: #15171a; }
QFrame#tile { background: #1d2024; border: 2px solid #2c3036; }
QFrame#tile[state="preview"] { border-color: #f28c1e; background: #2a2116; }
QFrame#tile[state="program"] { border-color: #e0312b; background: #2c1715; }
QLabel#tileNumber { color: #8a8f97; font-size: 11px; }
QLabel#tileName { color: #e4e6ea; font-size: 13px; }
QPushButton#cube, QPushButton#afv { padding: 0; font-size: 10px; font-weight: bold; color: #8a8f97; }
QPushButton#cube { background: #1b1d21; border: 1px solid #3a3f47; }
QPushButton#cube:checked { background: #e0312b; border-color: #e0312b; color: #fff; }
QLabel#mixerSection { color: #f28c1e; padding-top: 8px; }
QPushButton#record:checked { background: #e0312b; border-color: #e0312b; color: #fff; font-weight: bold; }
QPushButton#afv:checked { background: #4a2c0c; border-color: #f28c1e; color: #fff; }
QPushButton#tileMute { padding: 0 4px; font-size: 10px; font-weight: bold; color: #8a8f97; background: #1b1d21; border: 1px solid #3a3f47; }
QPushButton#tileMute { color: #ff6b5a; border-color: #7a2a26; }
QPushButton#tileMute:checked { background: #1f6f35; border-color: #3fb950; color: #fff; }
QPushButton#mixerToggle:checked { background: #2a3a4f; border-color: #3a8ee6; color: #fff; }
QPushButton#tileTitleBtn { padding: 0 6px; min-height: 0; font-size: 11px; color: #e6e8eb; background: #24282d; border: 1px solid #3a3f47; }
QPushButton#tileTitleBtn:hover { background: #2e333a; border-color: #5c6168; }
QPushButton#tileTitleBtn[running="true"] { background: #1f4f2c; border-color: #3fb950; }
QLabel#titleHint { color: #8a8f97; font-size: 11px; }
QSplitter::handle { background: #2c3036; }
QWidget#bottomBar { background: #1c222a; border-top: 1px solid #2c3846; }
QWidget#bottomBar QPushButton { background: #26313d; color: #dde3ea; border: 1px solid #3a4858; padding: 5px 12px; }
QWidget#bottomBar QPushButton:hover { background: #2e3b4a; }
QWidget#bottomBar QPushButton:pressed { background: #364556; }
QWidget#bottomBar QPushButton:checked { background: #2a3a4f; border-color: #3a8ee6; color: #fff; }
QPushButton#tileSoundIcon { padding: 3px 6px; }
QPushButton#tileSoundIcon:checked { background: #2a3a4f; border-color: #3a8ee6; }
QSlider::groove:horizontal { height: 4px; background: #33373e; }
QSlider::handle:horizontal { width: 10px; margin: -5px 0; background: #c9ccd1; }
QSlider::sub-page:horizontal { background: #8a8f97; }
QTabBar#inputTabs::tab { background: #1b1d21; color: #c9ccd1; border: 1px solid #2c3036; padding: 4px 14px; margin-right: 2px; }
QTabBar#inputTabs::tab:selected { background: #2a2e34; border-bottom: 2px solid #f28c1e; }
)";

/* ---- main window (skeleton) ---- */

class MainWindow : public QWidget {
public:
	explicit MainWindow(const std::string &gpu) : gpu_(QString::fromUtf8(gpu.c_str()))
	{
		setObjectName("MyOBS");
		setAttribute(Qt::WA_StyledBackground);
		setStyleSheet(QString(kStyle) + overlaysui::kStyle + overlaysui::ChannelStyle() + transui::kStyle + screensui::kStyle);
		setWindowTitle("MyOBS");
		setAcceptDrops(true); /* files dragged onto the window become inputs (dropEvent) */
		resize(1440, 900);

		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(8, 6, 8, 6);
		root->setSpacing(6);

		/* load of the computer: a thin line at the very bottom (made here, placed after the strip of buttons);
		 * ONE line always: a smaller font when the window is narrow (FitLoadLine), never cut, never wrapped */
		load_ = new QLabel(this);
		load_->setObjectName("load");
		load_->setWordWrap(false);
		load_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
		load_->setMinimumWidth(1);
		{ /* small monospace; its size is chosen by FitLoadLine (the style sheet sets no font here) */
			QFont f = load_->font();
			f.setFamilies({"Consolas", "Courier New", "monospace"});
			f.setStyleHint(QFont::Monospace);
			f.setPixelSize(11);
			load_->setFont(f);
		}
		/* a warning when the show is at risk (render, drops, encoder, GPU, CPU, interface): it lies OVER
		 * the load line (not in the layout: nothing in the window moves when it comes or goes); what to do
		 * in its tooltip, a click opens «Analytics» */
		perfWarn_ = new QLabel(this);
		perfWarn_->setObjectName("perfWarn");
		perfWarn_->setTextInteractionFlags(Qt::NoTextInteraction);
		perfWarn_->setCursor(Qt::PointingHandCursor);
		perfWarn_->hide();
		perfWarn_->installEventFilter(this);

		/* left: monitors and inputs; right: the mixer panel (docked when pinned) */
		splitter_ = new QSplitter(Qt::Horizontal, this);
		splitter_->setChildrenCollapsible(false);
		splitter_->setHandleWidth(4);
		auto *left = new QWidget(splitter_);
		auto *leftLayout = new QVBoxLayout(left);
		leftLayout->setContentsMargins(0, 0, 0, 0);
		leftLayout->setSpacing(6);
		splitter_->addWidget(left);
		root->addWidget(splitter_, 1);

		preview_ = new SourceDisplay(SourceDisplay::Mode::Source, left);
		program_ = new SourceDisplay(SourceDisplay::Mode::Program, left);
		/* the monitors row is never taller than the monitors themselves: the rest goes to the tiles
		 * (a narrow left side, e.g. 9:16 with the pinned mixer, has no empty bands above and below) */
		left_ = left;
		topRow_ = new QWidget(left);
		auto *top = new QHBoxLayout(topRow_);
		top->setContentsMargins(0, 0, 0, 0);
		top->setSpacing(8);
		top->addWidget(Monitor(previewTitle_, preview_, "#f28c1e"), 1);
		top->addWidget(Monitor(programTitle_, program_, "#e0312b"), 1);
		holders_[0]->SetPeer(holders_[1]);
		holders_[1]->SetPeer(holders_[0]);
		previewTitle_->setText("PREVIEW");
		programTitle_->setText("PROGRAM");
		leftLayout->addWidget(topRow_, 5);
		/* under the monitors: the clip seek bar (Preview) and the clip time on air (Program) */
		clipRow_ = new clipsui::ClipRow(preview_, program_, left);
		leftLayout->addWidget(clipRow_);

		switcher_ = std::make_unique<myobs::Switcher>();
		titlesui::PreviewBackground() = [this]() { return switcher_ ? switcher_->CleanProgram() : nullptr; };
		Thumbs::Get().Start();
		multiview_ = std::make_unique<mvui::Host>(switcher_.get()); /* before the inputs: screens may show it */
		inputs_ = new InputsPanel(switcher_.get(), left);
		leftLayout->addWidget(inputs_, 4);
		{ /* over the right corner of PROGRAM: «● Запись» and «● Эфир ▾» */
			auto *corner = new QWidget(this);
			corner->setObjectName("programCorner");
			auto *row = new QHBoxLayout(corner);
			row->setContentsMargins(0, 0, 0, 0);
			row->setSpacing(6);
			row->addWidget(inputs_->RecordButton());
			row->addWidget(inputs_->Streams()->LiveGroup());
			holders_[1]->SetTrailing(corner);
			programCorner_ = corner;
		}
		SetupOutputs(); /* NDI and SRT outputs, network inputs (outputs_ui.hpp) */
		/* «Управлять страницей прямо на мониторе PREVIEW»: Ctrl + mouse there goes to the page of a browser
		 * input in Preview (an option of the browser's «Взаимодействие» window) */
		new browserui::PreviewControlFilter(preview_, [this](obs_source_t **scene) -> obs_source_t * {
			const int pv = switcher_ ? switcher_->Preview() : -1;
			obs_source_t *b = inputs_ ? inputs_->BrowserSource(pv) : nullptr;
			*scene = b ? switcher_->InputScene(pv) : nullptr;
			return b;
		});
		{ /* 9:16 project: the tall monitors take less, the tiles more */
			obs_video_info ovi = {};
			if (obs_get_video_info(&ovi) && ovi.base_height > ovi.base_width) {
				leftLayout->setStretch(leftLayout->indexOf(topRow_), 4);
				leftLayout->setStretch(leftLayout->indexOf(inputs_), 5);
			}
		}
		proj::Store().SetBeforeSave([this]() { inputs_->SaveState(); });
		proj::Store().SetOnSaved([this]() { UpdateTitle(); });
		UpdateTitle();

		SetupMenuAndHotkeys(root);
		SetupMixer();
		SetupBottomRow(root);
		/* window commands (OSC, hot keys, triggers): the mixer panel and the multiview window */
		myobs::Commands().Register("mixer", [this](const myobs::CommandArgs &a) {
			ShowMixer(control::Flag(a, 0, mixer_->isVisible()));
			return true;
		});
		myobs::Commands().Register("multiview", [this](const myobs::CommandArgs &a) {
			const bool on = control::Flag(a, 0, multiview_->WindowWidget() && multiview_->WindowWidget()->isVisible());
			multiview_->ShowWindow(this, !on);
			return true;
		});

		auto *timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this]() {
			uiwatch::Step step("status line and displays (500 ms)");
			Tick();
		});
		timer->start(500);

		/* Switch state on screen: tile colours, monitor titles, preview picture. */
		auto *fast = new QTimer(this);
		connect(fast, &QTimer::timeout, this, [this]() {
			uiwatch::Step step("switch state on screen (40 ms)");
			RefreshSwitch();
		});
		fast->start(40);
		uiwatch::Watchdog::Get().Start(); /* stalls of the UI thread go to the log and «Аналитика» */
		hangs_.Start(); /* a freeze of the interface or the engine: a dump of every thread (hangwatch.hpp) */
	}

	~MainWindow() override
	{
		hangs_.Stop(); /* the engine stops drawing from here on: not a freeze */
		qApp->removeEventFilter(this);
		analytics_.reset(); /* takes its frame counters off the inputs */
		/* the project takes the final state, then nothing calls into the window any more */
		proj::Store().Save();
		proj::Store().SetBeforeSave(nullptr);
		proj::Store().SetOnSaved(nullptr);
		control::Osc::Get().Shutdown();
		midiapp::Controller::Get().Stop(); /* the controllers' ports */
		control::Ramps::Get().Clear();
		myobs::Commands().Clear();
		preview_->DestroyDisplay();
		program_->DestroyDisplay();
		/* the inputs call the mixer when their tiles are rebuilt - also from the resize the splitter makes while
		 * the pinned mixer leaves it: cut that first (exit crash in MixerPanel::Layout of a mixer being deleted) */
		inputs_->onInputsChanged = nullptr;
		if (mixer_)
			mixer_->setParent(nullptr);
		delete mixer_; /* uses the inputs */
		mixer_ = nullptr;
		outputsui::TopCard() = nullptr;
		vcamui::Ptr() = nullptr; /* the virtual camera ends before the inputs and screens it shows */
		vcam_.reset();
		outputsui::NdiPtr() = nullptr; /* NDI outputs end before the inputs and screens they show */
		ndi_.reset();
		bondui::Ptr() = nullptr; /* the bonding server's control: its threads end (a running SSH call first) */
		bond_.reset();
		bondui::Hk() = {};
		outputsui::ExtraSrt() = nullptr;
		outputsui::SrtPtr() = nullptr; /* the SRT outputs too (their own pictures show inputs and screens) */
		srt_.reset();
		outputsui::Ctx() = {};
		delete inputs_;
		multiview_.reset(); /* its window and screens are gone; the switcher is still there */
		Thumbs::Get().Stop();
		switcher_.reset();
	}

public:
	/* --demo-screenshots: a short switching scenario with screenshots, then quit. */
	void RunDemo(const QString &dir, bool vertical = false)
	{
		if (vertical) {
			RunDemoVertical(dir);
			return;
		}
		auto shot = [this, dir](const QString &name) {
			QApplication::processEvents();
			RefreshSwitch(); /* titles of this very moment (late timers may have run just now) */
			auto targets = inputs_->ThumbTargets();
			const size_t thumbs = targets.size();
			targets.push_back({preview_, PreviewPicture()});
			const QImage img = demo::Shot(this, targets, true, program_, thumbs);
			img.save(dir + "/" + name);
			blog(LOG_INFO, "demo screenshot %s", name.toUtf8().constData());
		};
		QTimer::singleShot(300, this, [this]() { inputs_->Streams()->DemoStart(); }); /* streams: live, reconnecting, off */
		QTimer::singleShot(2000, this, [this]() { switcher_->SetPreview(1); });
		QTimer::singleShot(3000, this, [shot]() { shot("1_work.png"); });
		QTimer::singleShot(3400, this, [this, dir]() { /* «Аудио настройки», «Обработка» */
			audiodlg::DemoShots(switcher_.get(), dir, this, QString(), [](QDialog *d, const QString &name) { DemoFxCheck(d, name, "dpi100"); });
		});
		QTimer::singleShot(3200, this, [this]() { switcher_->Fade(2000); });
		QTimer::singleShot(4200, this, [shot]() { shot("2_fade.png"); });
		QTimer::singleShot(6000, this, [this]() {
			inputs_->SelectTab(TR("Demo", "Cameras"));
			switcher_->SetPreview(2);
		});
		QTimer::singleShot(7000, this, [shot]() { shot("3_tab_cameras.png"); });
		QTimer::singleShot(7500, this, [this, dir]() {
			/* the settings window, three pages */
			appsettings::SettingsDialog d(this, hooks_, hotkeys_);
			d.resize(720, 640);
			d.show();
			QApplication::processEvents();
			d.grab().save(dir + "/4_settings_video.png");
			d.ShowTab(appsettings::SettingsDialog::TabRecord);
			QApplication::processEvents();
			d.grab().save(dir + "/5_settings_record.png");
			d.ShowTab(appsettings::SettingsDialog::TabStream);
			QApplication::processEvents();
			d.grab().save(dir + "/5_settings_stream.png");
			d.ShowTab(appsettings::SettingsDialog::TabHotkeys);
			QApplication::processEvents();
			d.grab().save(dir + "/6_settings_hotkeys.png");
			if (hotkeys::HotkeysPage *hk = d.Hotkeys()) { /* the vMix-like «add» dialog: overlay 2 on Num+2 */
				hotkeys::BindingDialog *add = hk->DemoDialog("overlay", QKeySequence(QKeyCombination(Qt::KeypadModifier, Qt::Key_2)), "overlays");
				add->show();
				QApplication::processEvents();
				add->grab().save(dir + "/6a_hotkey_add.png");
				add->close();
				blog(LOG_INFO, "demo screenshot 6a_hotkey_add.png");
				/* «1» → input 1 to air with FADE 800 ms */
				hotkeys::BindingDialog *take = hk->DemoDialog("program", QKeySequence(Qt::Key_1), "transitions", {"1", "fade", "800"});
				take->show();
				QApplication::processEvents();
				take->grab().save(dir + "/6c_hotkey_take.png");
				const QString line = take->Result().line;
				take->close();
				blog(LOG_INFO, "demo screenshot 6c_hotkey_take.png (%s)", line.toUtf8().constData());
				blog(line == "program 1 fade 800" ? LOG_INFO : LOG_WARNING, "demo check %s: hot key dialog builds «program 1 fade 800» (%s)",
				     line == "program 1 fade 800" ? "OK" : "FAIL", line.toUtf8().constData());
				/* «Send OSC» in plain fields: Resolume on this computer, start clip 1 of layer 1; «Send now» */
				control::SaveOscTargets({{"Resolume", "127.0.0.1", 7000, "resolume"}});
				hotkeys::BindingDialog *osc = hk->DemoDialog("osc/send", QKeySequence(Qt::Key_F9), "show",
									     {"Resolume", "/composition/layers/1/clips/1/connect", "i:1"});
				osc->show();
				QApplication::processEvents();
				const uint64_t before = myobs::OscLogCount();
				if (auto *send = osc->findChild<QPushButton *>("oscSendNow"))
					send->click();
				demoui::Wait(400);
				osc->grab().save(dir + "/6j_osc_send.png");
				const QString oscLine = osc->Result().line;
				const QStringList oscCut = CutLabels(osc);
				const bool oscOk = oscLine == "osc/send Resolume /composition/layers/1/clips/1/connect i:1" && myobs::OscLogCount() > before &&
						   osc->findChild<QComboBox *>("oscDevice") && osc->findChild<QComboBox *>("oscValueType");
				osc->close();
				blog(LOG_INFO, "demo screenshot 6j_osc_send.png (%s)", oscLine.toUtf8().constData());
				blog(oscOk ? LOG_INFO : LOG_WARNING, "demo check %s: «Send OSC» - device, computer, port, command, value; the line «%s»; «Send now» sent it",
				     oscOk ? "OK" : "FAIL", oscLine.toUtf8().constData());
				blog(oscCut.isEmpty() ? LOG_INFO : LOG_WARNING, "demo check %s: «Send OSC» dialog: no label cut%s", oscCut.isEmpty() ? "OK" : "FAIL",
				     oscCut.isEmpty() ? "" : (": " + oscCut.join("; ")).toUtf8().constData());
			}
			if (midiui::MidiPage *mp = d.Midi()) { /* MIDI: two controllers, the X-Touch Mini preset, the dialog, the shared table */
				auto &midi = midiapp::Controller::Get();
				midi.UseDemoPorts();
				mp->DemoPreset(0, "X-TOUCH MINI");
				std::vector<midiapp::Binding> shown = midiapp::MakePreset(midiapp::Presets()[0], "X-TOUCH MINI");
				midi.Engine().SetBindings(shown); /* the monitor shows what they would do; nothing runs while learning */
				midi.Engine().learning = true;
				for (int k = 0; k < 6; k++)
					midi.Feed("X-TOUCH MINI", {myobs::midi::Type::CC, 10, 1 + k % 3, 60 + 7 * k});
				midi.Feed("X-TOUCH MINI", {myobs::midi::Type::NoteOn, 10, 17, 127});
				midi.Feed("APC mini mk2", {myobs::midi::Type::NoteOn, 0, 112, 127});
				midi.Feed("APC mini mk2", {myobs::midi::Type::CC, 0, 48, 100});
				d.ShowTab(appsettings::SettingsDialog::TabMidi);
				QApplication::processEvents();
				midi.Feed("X-TOUCH MINI", {myobs::midi::Type::CC, 10, 2, 77}); /* its LED lit */
				QApplication::processEvents();
				d.grab().save(dir + "/6e_settings_midi.png");
				if (midiui::BindingDialog *bd = mp->DemoDialog()) {
					bd->show();
					QApplication::processEvents();
					bd->grab().save(dir + "/6f_midi_binding.png");
					bd->close();
				}
				d.ShowTab(appsettings::SettingsDialog::TabHotkeys);
				QApplication::processEvents();
				d.grab().save(dir + "/6g_hotkeys_with_midi.png");
				{
					midiui::Monitor mon(this);
					mon.setAttribute(Qt::WA_DeleteOnClose, false);
					mon.setStyleSheet(appsettings::kDialogStyle);
					mon.show();
					QApplication::processEvents();
					mon.grab().save(dir + "/6h_midi_monitor.png");
				}
				{
					midiui::LearnPanel learn(this);
					learn.setAttribute(Qt::WA_DeleteOnClose, false);
					learn.setStyleSheet(appsettings::kDialogStyle);
					midi.LearnTarget("program 3", -1); /* as if tile 3 was clicked */
					learn.show();
					QApplication::processEvents();
					learn.grab().save(dir + "/6i_midi_learn.png");
				}
				midi.Engine().learning = false;
				midi.Reload(); /* the stored bindings again */
				blog(LOG_INFO, "demo screenshot midi: %d devices, %d bindings in the page", (int)midi.Devices().size(), (int)mp->Rows().size());
			}
			d.ShowControl();
			QApplication::processEvents();
			d.grab().save(dir + "/6b_settings_control.png");
			if (auto *form = d.findChild<QWidget *>("oscSendForm")) { /* the devices and «Try: send an OSC command now» */
				/* devices in the table as the operator adds them: «+ Resolume», «+ QLab» (an empty table showed nothing) */
				if (auto *table = d.findChild<QTableWidget *>("oscTargets"); table && table->rowCount() < 2)
					for (QPushButton *b : d.findChildren<QPushButton *>())
						if (b->text() == "+ Resolume Arena" || b->text() == "+ QLab")
							b->click();
				QApplication::processEvents();
				if (auto *table = d.findChild<QTableWidget *>("oscTargets"))
					blog(table->rowCount() >= 2 ? LOG_INFO : LOG_WARNING, "demo check %s: Settings → OSC: devices in the table (%d)",
					     table->rowCount() >= 2 ? "OK" : "FAIL", table->rowCount());
				for (QScrollArea *area : d.findChildren<QScrollArea *>())
					if (area->isVisible() && area->widget() && area->widget()->isAncestorOf(form))
						area->ensureWidgetVisible(form, 0, 40);
				QApplication::processEvents();
				d.grab().save(dir + "/6b2_settings_osc_devices.png");
				blog(LOG_INFO, "demo screenshot 6b2_settings_osc_devices.png");
			}
			d.ShowInterface();
			QApplication::processEvents();
			d.grab().save(dir + "/6d_settings_interface.png");
			{
				projui::NewProjectDialog np(this);
				np.show();
				QApplication::processEvents();
				np.grab().save(dir + "/6c_new_project.png");
			}
			/* the project file holds the demo inputs */
			proj::Store().Save();
			myobs::ProjectData saved;
			const bool ok = proj::Model::Read(proj::Store().Path(), saved, nullptr);
			blog(LOG_INFO, "demo project %s: %s, %d keys, inputs %s", proj::Store().Path().toUtf8().constData(),
			     ok ? "read back" : "NOT READ", (int)saved.values.size(), saved.Has("inputs/list") ? "saved" : "MISSING");
			blog(LOG_INFO, "demo screenshot settings");
			d.close();
		});
		/* the mixer: sound inputs talking, PFL on the guest, the call fader moved down by automation,
		 * bus A at -6 dB */
		QTimer::singleShot(8000, this, [this]() {
			ShowMixer(true);
			for (int i = 0; i < switcher_->InputCount(); i++) {
				const std::string name = switcher_->InputName(i);
				if (QString::fromStdString(name) == TR("Demo", "Guest microphone"))
					switcher_->Audio().SetPfl(switcher_->InputSource(i), true);
				if (QString::fromStdString(name) == TR("Demo", "Call · Almaty"))
					switcher_->Audio().RampVolume(switcher_->InputSource(i), 0.0f, 8000, false, true);
			}
			switcher_->Audio().SetBusLevel(1, (float)audioui::LinFromDb(-6.0));
		});
		QTimer::singleShot(9800, this, [this, shot, dir]() {
			shot("7_mixer.png");
			mixer_->grab().save(dir + "/8_mixer_panel.png");
			/* tiles of inputs with sound: «Автомикс» and «Звук» (on: green; one off); the tab «Все» has them */
			QTabBar *tabBar = inputs_->findChild<QTabBar *>("inputTabs");
			const int tabWas = tabBar ? tabBar->currentIndex() : 0;
			inputs_->SelectTab("0");
			QApplication::processEvents();
			/* QPointer: timers of later steps (20 channels added -> tiles rebuilt) may run inside the event processing
			 * below (this step itself can run late, inside the settings step's processEvents); a deleted tile was
			 * clicked again: heap corruption / access violation in the main and EN demo runs */
			std::vector<QPointer<InputTile>> sound;
			int tiles = 0;
			for (QWidget *f : inputs_->findChildren<QWidget *>()) /* InputTile has no Q_OBJECT: dynamic_cast */
				if (auto *t = dynamic_cast<InputTile *>(f)) {
					tiles++;
					if (t->AudioOn() && sound.size() < 4)
						sound.push_back(t);
				}
			blog(LOG_INFO, "demo sound tiles: %d tiles, %d with sound", tiles, (int)sound.size());
			if (!sound.empty()) {
				QPointer<QAbstractButton> silent = sound.back()->AudioOn();
				const int silentInput = sound.back()->Index();
				silent->click(); /* one input silent: the button goes dark */
				QApplication::processEvents();
				std::erase_if(sound, [](const QPointer<InputTile> &t) { return t.isNull(); });
				int w = 0, h = 0;
				for (const QPointer<InputTile> &t : sound) {
					w += t->width() + 8;
					h = std::max(h, t->height());
				}
				QImage img(std::max(1, w), std::max(1, h), QImage::Format_ARGB32);
				img.fill(QColor("#15171a"));
				QPainter p(&img);
				int x = 0;
				for (const QPointer<InputTile> &t : sound) {
					p.drawPixmap(x, 0, t->grab());
					x += t->width() + 8;
				}
				p.end();
				img.save(dir + "/7b_sound_tiles.png");
				if (silent)
					silent->click();
				else /* the tiles were rebuilt meanwhile: the sound back on by command */
					myobs::Commands().Run("audio", {silentInput + 1, "on"});
			}
			inputs_->SelectTab(QString::number(tabWas));
		});
		QTimer::singleShot(10000, this, [this]() {
			/* 20 channels: narrow strips in rows */
			static const char *types[] = {"mic", "camera", "call", "clip"};
			for (int k = 0; k < 15; k++) {
				OBSDataAutoRelease s = obs_data_create();
				obs_data_set_double(s, "level", 0.06 + 0.02 * (k % 7));
				obs_data_set_double(s, "freq", 150.0 + 23.0 * k);
				obs_data_set_int(s, "seed", 10 + k);
				obs_data_set_double(s, "pan", (k % 3 - 1) * 0.3);
				inputs_->AddDemoInput(types[k % 4], TR("Demo", "Channel %1").arg(k + 7), "myobs_demo_tone", s, k % 4 == 1);
			}
		});
		QTimer::singleShot(11600, this, [this, shot, dir]() {
			shot("9_mixer_many.png");
			mixer_->grab().save(dir + "/10_mixer_many_panel.png");
		});
		/* unpinned: the mixer window (first place: the right side of the MyOBS window's monitor) */
		QTimer::singleShot(11650, this, [this, dir]() {
			/* in one go: later timers (re-pin) must not run inside the shot's event processing */
			mixer_->SetPinned(false);
			for (int k = 0; k < 3; k++)
				QApplication::processEvents();
			/* the engine pictures go into the monitors first, the floating panel lies over them */
			auto targets = inputs_->ThumbTargets();
			const size_t thumbs = targets.size();
			targets.push_back({preview_, PreviewPicture()});
			QImage img = demo::Shot(this, targets, true, program_, thumbs);
			QPainter g(&img); /* the mixer window over the main window where it is (its own title bar: the real shot) */
			const QImage real = demoui::RealShot(mixer_);
			const QPoint at = mixer_->frameGeometry().topLeft() - mapToGlobal(QPoint(0, 0));
			if (!real.isNull())
				g.drawImage(QRect(at, mixer_->frameGeometry().size()), real);
			else
				g.drawPixmap(mixer_->mapToGlobal(QPoint(0, 0)) - mapToGlobal(QPoint(0, 0)), mixer_->grab());
			g.end();
			img.save(dir + "/9b_mixer_unpinned.png");
			blog(LOG_INFO, "demo screenshot 9b_mixer_unpinned.png (pinned: %d)", (int)mixer_->Pinned());
			mixer_->SetPinned(true);
		});
		/* the «Стрим» window: per-platform state (live, reconnecting, off) */
		QTimer::singleShot(12000, this, [this]() { inputs_->Streams()->PanelButton()->click(); }); /* «▾» of «● Эфир» */
		QTimer::singleShot(12500, this, [this, dir]() {
			if (QDialog *w = inputs_->Streams()->Window())
				w->grab().save(dir + "/7_streams.png");
			blog(LOG_INFO, "demo screenshot 7_streams.png");
		});
		/* overlays: a lower third in channel 1 (FADE) and a logo in channel 2 (CUT) over the program, the
		 * logo also recorded on its own (● REC), triggers on the «Заставка» (⚡) */
		QTimer::singleShot(13000, this, [this]() {
			ShowMixer(false);
			inputs_->SelectTab(TR("Demo", "Graphics"));
			auto find = [this](const QString &name) {
				for (int i = 0; i < switcher_->InputCount(); i++)
					if (QString::fromStdString(switcher_->InputName(i)) == name)
						return i;
				return -1;
			};
			const int third = find(TR("Demo", "Lower third · title")), logo = find(TR("Demo", "Logo")), splash = find(TR("Demo", "Placeholder"));
			if (splash >= 0) {
				myobs::TriggerAction a;
				a.kind = myobs::TriggerAction::Kind::Overlay;
				a.target = third >= 0 ? switcher_->InputSource(third) : nullptr;
				a.overlayChannel = 0;
				a.delaySec = 1.0;
				switcher_->SetTriggers(splash, {{myobs::TriggerEvent::OnAir, {a}}});
			}
			myobs::Commands().Run("overlay", {2, "transition", "cut"});
			if (third >= 0)
				myobs::Commands().Run("overlay", {1, "toggle", third + 1});
			if (logo >= 0) {
				myobs::Commands().Run("overlay", {2, "toggle", logo + 1});
				myobs::Commands().Run("record/input", {logo + 1, 1});
			}
		});
		QTimer::singleShot(15000, this, [shot]() { shot("11_overlays.png"); });
		QTimer::singleShot(15200, this, [this, dir]() {
			/* the trigger editor with an overlay action (a modal dialog: grabbed from a timer) */
			QTimer::singleShot(600, this, [dir]() {
				if (QWidget *w = QApplication::activeModalWidget()) {
					w->grab().save(dir + "/12_triggers_overlay.png");
					blog(LOG_INFO, "demo screenshot 12_triggers_overlay.png");
					w->close();
				}
			});
			for (int i = 0; i < switcher_->InputCount(); i++)
				if (QString::fromStdString(switcher_->InputName(i)) == TR("Demo", "Placeholder"))
					inputs_->OpenTriggers(i);
		});
		/* the lower third goes out (FADE), the logo stays; the logo's own recording stops after the shot
		 * (stopping waits for the file to close) */
		QTimer::singleShot(15900, this, []() { myobs::Commands().Run("overlay", {1, "hide"}); });
		QTimer::singleShot(16600, this, [shot]() { shot("13_overlay_out.png"); });
		QTimer::singleShot(16700, this, [this]() {
			for (int i = 0; i < switcher_->InputCount(); i++)
				if (QString::fromStdString(switcher_->InputName(i)) == TR("Demo", "Logo"))
					inputs_->SetInputRecording(i, false);
		});
		/* the multiview: on a screen (full-screen output), in its own window; the «Аналитика» table */
		QTimer::singleShot(17000, this, [this]() {
			if (QDialog *w = inputs_->Streams()->Window())
				w->close();
			switcher_->SetPreview(3);
		});
		QTimer::singleShot(17600, this, [this, dir]() {
			const QString primary = monitors::IdOf(QGuiApplication::primaryScreen());
			if (!primary.isEmpty() && inputs_->Screens()) {
				inputs_->Screens()->Set(primary, ScreenOutputs::Kind::Multiview, -1, false);
				QApplication::processEvents();
				if (ScreenWindow *w = inputs_->Screens()->WindowOf(primary))
					demo::Shot(w, {{w->Display(), mvui::Source()}}, false, nullptr).save(dir + "/14_screen_multiview.png");
				inputs_->Screens()->Set(primary, ScreenOutputs::Kind::Off, -1, false);
			}
			multiview_->ShowWindow(this);
			if (mvui::Window *w = multiview_->WindowWidget()) { /* interactive: a tile under the mouse, the T-bar mid-way */
				w->resize(1380, 760);
				const std::vector<int> shown = multiview_->Engine()->ShownInputs();
				if (shown.size() > 2)
					multiview_->Engine()->SetHover(shown[2]);
				w->ControlBar()->Bar()->MoveTo(0.45f);
			}
			/* the window's shot and the bar back at its rest in this same step (separate timers could run in the
			 * other order on a slow machine and leave a manual transition at 45 % that held the whole show) */
			QTimer::singleShot(1000, this, [this, dir]() {
				if (mvui::Window *w = multiview_->WindowWidget()) {
					QApplication::processEvents();
					demo::Shot(w, {{w->Display(), mvui::Source()}}, false, nullptr).save(dir + "/15_multiview_window.png");
					blog(LOG_INFO, "demo screenshot 15_multiview_window.png");
					w->ControlBar()->Bar()->MoveTo(0.0f); /* back to its rest: the manual transition is cancelled */
					multiview_->Engine()->SetHover(myobs::Multiview::kNone);
					w->close();
				} else {
					blog(LOG_WARNING, "demo screenshot 15_multiview_window.png: no multiview window");
				}
				switcher_->SetTBar(switcher_->TBarRest()); /* whatever happened to the window: no manual transition left */
			});
			blog(LOG_INFO, "demo screenshot 14_screen_multiview.png");
		});
		QTimer::singleShot(18600, this, [this]() { ShowAnalytics(); });
		QTimer::singleShot(21200, this, [this, dir]() {
			if (analytics_) {
				analytics_->Update();
				analytics_->grab().save(dir + "/16_analytics.png");
				blog(LOG_INFO, "demo analytics text:\n%s", analytics_->Text().toUtf8().constData());
			}
		});
		/* transitions, the browser input and the new trigger actions: one step after another, each
		 * waiting for the engine (the CI machine renders in software, far slower than real time) */
		auto finished = std::make_shared<bool>(false);
		auto finish = [this, finished, dir]() {
			if (*finished)
				return;
			*finished = true;
			/* the countdown of the titles show stops here: its triggers at zero (studio camera to air, recording)
			 * must not fire in the middle of the later checks */
			for (int i = 0; i < switcher_->InputCount(); i++)
				if (myobs::IsTitle(switcher_->InputSource(i)))
					myobs::TitleTimerControl(switcher_->InputSource(i), myobs::TimerOp::Pause);
			/* the layers and colour windows last, then the checks */
			/* NDI / SRT outputs first (short), then the layers and colour windows, then the checks */
			DemoDialogs(dir); /* the windows at 100 % first (the show after them is long) */
			DemoOutputs(dir, [this, dir]() {
				DemoLayersColor(dir, [this, dir]() {
					DemoScreens(dir, [this, dir]() {
						DemoZoom(dir, [this, dir]() {
							DemoReorder(dir);
							DemoChecks();
							QApplication::quit();
						});
					});
				});
			});
		};
		QTimer::singleShot(105000, this, finish); /* whatever happens: checks and quit in time */
		auto idle = [this]() { return !switcher_->Transitioning() && !switcher_->PendingRequests(); };
		auto grabModal = [this, dir](const QString &name, int ms) {
			QTimer::singleShot(ms, Qt::PreciseTimer, this, [dir, name]() {
				if (QWidget *w = QApplication::activeModalWidget()) {
					w->grab().save(dir + "/" + name);
					blog(LOG_INFO, "demo screenshot %s", name.toUtf8().constData());
					w->close();
				}
			});
		};
		/* titles and timers: a lower third over the clip on air, a countdown in overlay 2 (running), the
		 * timer's triggers (at zero: studio camera with FADE, overlay off, music out, recording; 10 s
		 * before: the music down), the trigger editor, the title editor and the quick text edit */
		auto titlesDemo = [this, dir, shot, grabModal, finish]() {
			auto find = [this](const QString &name) {
				for (int i = 0; i < switcher_->InputCount(); i++)
					if (QString::fromStdString(switcher_->InputName(i)) == name)
						return i;
				return -1;
			};
			OBSDataAutoRelease s = obs_data_create();
			myobs::ApplyTitleTemplate(s, "lower_modern");
			obs_data_set_string(s, "title", TR("Demo", "Anna Ivanova").toUtf8().constData());
			obs_data_set_string(s, "subtitle", TR("Demo", "studio guest · Almaty").toUtf8().constData());
			inputs_->AddDemoInput("title", TR("Demo", "Title · Anna"), myobs::kTitleSourceId, s, true);
			const int third = switcher_->InputCount() - 1;
			OBSDataAutoRelease t = obs_data_create();
			myobs::ApplyTitleTemplate(t, "countdown");
			obs_data_set_string(t, "title", "{timer}");
			obs_data_set_string(t, "subtitle", TR("Demo", "the show starts in").toUtf8().constData());
			obs_data_set_int(t, "position", 3);
			obs_data_set_double(t, "timer_duration", 90.0);
			obs_data_set_int(t, "warn_sec", 10);
			inputs_->AddDemoInput("timer", TR("Demo", "Countdown · start"), myobs::kTitleSourceId, t, true);
			const int timer = switcher_->InputCount() - 1;
			{
				using A = myobs::TriggerAction;
				const int cam = find(TR("Demo", "Camera 1")), music = find(TR("Demo", "Music · bed"));
				myobs::Trigger zero{myobs::TriggerEvent::TimerZero, {}};
				A air;
				air.kind = A::Kind::GoOnAir;
				air.target = cam >= 0 ? switcher_->InputSource(cam) : nullptr;
				air.airTransition = A::AirTransition::Fade;
				air.transitionMs = 1000;
				zero.actions.push_back(air);
				A off;
				off.kind = A::Kind::Overlay;
				off.overlayChannel = 1;
				off.overlayShow = false;
				zero.actions.push_back(off);
				A out;
				out.target = music >= 0 ? switcher_->InputSource(music) : nullptr;
				out.level = A::Level::Off;
				out.rampSec = 3.0;
				zero.actions.push_back(out);
				A rec;
				rec.kind = A::Kind::Record;
				zero.actions.push_back(rec);
				myobs::Trigger left{myobs::TriggerEvent::TimerLeft, {}, 10};
				A down = out;
				down.level = A::Level::Db;
				down.db = -12.0;
				down.rampSec = 5.0;
				left.actions.push_back(down);
				switcher_->SetTriggers(timer, {zero, left});
			}
			myobs::Commands().Run("overlay", {1, "transition", "cut"});
			myobs::Commands().Run("overlay", {1, "show", third + 1});
			QTimer::singleShot(1800, this, [this, dir, shot, grabModal, finish, third, timer]() {
				shot("24_title_lower_third.png");
				myobs::Commands().Run("overlay", {1, "hide"});
				myobs::Commands().Run("overlay", {2, "show", timer + 1});
				myobs::Commands().Run("timer", {timer + 1, "start"});
				QTimer::singleShot(2500, this, [this, dir, shot, grabModal, finish, third, timer]() {
					shot("25_countdown_overlay.png");
					/* the title / timer tiles drawn at 150 % (the operator's Windows scale): drawn icons */
					int n = 0;
					for (QWidget *row : findChildren<QWidget *>("titleTileRow")) {
						QWidget *tile = row->parentWidget();
						while (tile && tile->objectName() != "tile")
							tile = tile->parentWidget();
						if (!tile)
							tile = row->parentWidget();
						QPixmap pm(tile->size() * 1.5);
						pm.setDevicePixelRatio(1.5);
						pm.fill(QColor("#16181b"));
						tile->render(&pm);
						pm.save(dir + QString("/25b_title_tile_150_%1.png").arg(++n));
					}
					myobs::TimerInfo info;
					myobs::TitleTimerGet(switcher_->InputSource(timer), info);
					blog(LOG_INFO, "demo timer: %s, %s, text module %s", info.text.c_str(), info.running ? "running" : "NOT RUNNING",
					     myobs::TitleTextModule());
					grabModal("26_triggers_timer.png", 700);
					inputs_->OpenTriggers(timer);
					grabModal("27_title_editor.png", 900);
					inputs_->OpenProperties(third);
					grabModal("27b_timer_editor.png", 900);
					inputs_->OpenTimerProperties(timer);
					/* the box tab with a radial gradient (two stops + a transparent one) */
					if (obs_source_t *src = switcher_->InputSource(third)) {
						OBSDataAutoRelease ts = obs_source_get_settings(src);
						obs_data_set_bool(ts, "box_gradient", true);
						myobs::TitleGradient g;
						g.type = myobs::GradientType::Linear;
						g.angle = 20.0f;
						g.stops = {{0.0f, 0xFF7A3A12}, {0.55f, 0xFFB0461E}, {1.0f, 0x30A02C7A}};
						myobs::WriteTitleGradient(ts, g);
						obs_source_update(src, ts);
					}
					grabModal("27c_title_gradient.png", 900);
					inputs_->OpenTitleTab(third, 1);
					grabModal("28_title_quick_edit.png", 500);
					inputs_->OpenTitleText(third);
					myobs::Commands().Run("overlay", {2, "hide"});
					finish();
				});
			});
		};
		/* clips: a real clip (made here) with in / out brackets and ping-pong, in Preview with the seek
		 * bar, then on air (the Program bar: time left), then its properties */
		auto clipsDemo = [this, dir, shot, grabModal, finish = titlesDemo]() {
			const QString file = dir + "/inputs/demo-clip.mkv";
			QDir().mkpath(dir + "/inputs");
			if (!clipdemo::MakeClip(file)) {
				blog(LOG_WARNING, "demo clip: could not be made");
				finish();
				return;
			}
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_string(s, "file", file.toUtf8().constData());
			obs_data_set_int(s, "in_frame", 25);
			obs_data_set_int(s, "out_frame", 110);
			obs_data_set_int(s, "play_mode", myobs::clip::PingPong);
			obs_data_set_bool(s, "loop", true);
			inputs_->AddDemoInput("clip", TR("Demo", "Clip · intro"), "myobs_clip", s, true);
			const int i = switcher_->InputCount() - 1;
			obs_source_t *src = switcher_->InputSource(i);
			inputs_->SelectTab("0");
			myobs::Commands().Run("preview", {i + 1});
			WaitFor([src]() { return myobs::clip::Get(src).ok; },
				[this, i, src, shot, dir, grabModal, finish]() {
					myobs::Commands().Run("clip/seek", {i + 1, "2.5"});
					const myobs::clip::Info ci = myobs::clip::Get(src);
					blog(LOG_INFO, "demo clip: %lld frames, %.2f fps, key frame every %d, in %lld, out %lld, mode %d",
					     ci.count, ci.fps, ci.gop, ci.in, ci.out, ci.mode);
					QTimer::singleShot(1500, this, [this, i, src, shot, dir, grabModal, finish]() {
						shot("21_clip_seek_bar.png");
						{ /* the clip tile: four play mode buttons (ping-pong lit), the in / out badge; a click on «loop»
						   * and on «backwards» changes the mode (backwards in a loop), drawn at 100 / 125 / 150 % */
							InputTile *tile = nullptr;
							for (QFrame *f : findChildren<QFrame *>("tile")) /* every «tile» is an InputTile (no Q_OBJECT) */
								if (static_cast<InputTile *>(f)->Index() == i)
									tile = static_cast<InputTile *>(f);
							const QList<QPushButton *> modes = tile ? tile->findChildren<QPushButton *>("tileClipMode") : QList<QPushButton *>();
							bool lit = modes.size() == 4, inside = modes.size() == 4;
							for (QPushButton *b : modes) {
								const bool want = b->property("mode").toString() == "pingpong";
								lit = lit && b->isVisible() && b->isChecked() == want && b->text().isEmpty() && !b->icon().isNull();
								const QRect r(b->mapTo(tile, QPoint(0, 0)), b->size());
								inside = inside && tile->rect().contains(r) && b->width() >= 18 && b->width() <= 22;
							}
							for (int a = 0; a < modes.size(); a++) /* side by side, none over another */
								for (int b = a + 1; b < modes.size(); b++)
									if (modes[a]->geometry().intersects(modes[b]->geometry()))
										inside = false;
							if (tile) {
								tile->grab().save(dir + "/21c_clip_tile.png");
								for (const double sc : {1.25, 1.5}) { /* the tile as the operator's scales draw it */
									QPixmap pm(tile->size() * sc);
									pm.setDevicePixelRatio(sc);
									pm.fill(QColor("#16181b"));
									tile->render(&pm);
									pm.save(dir + QString("/21d_clip_tile_%1.png").arg(qRound(sc * 100)));
								}
							}
							blog(lit ? LOG_INFO : LOG_WARNING, "demo check %s: %s", lit ? "OK" : "FAIL",
							     "clip tile: four play mode icon buttons, ping-pong lit");
							blog(inside ? LOG_INFO : LOG_WARNING, "demo check %s: %s", inside ? "OK" : "FAIL",
							     "clip tile: the mode buttons 18-22 px, in a row inside the tile, none cut or overlapping");
							auto modeNow = [src]() {
								OBSDataAutoRelease cs = obs_source_get_settings(src);
								const int m = (int)obs_data_get_int(cs, "play_mode");
								const bool loop = obs_data_get_bool(cs, "loop");
								return QString(m == myobs::clip::PingPong ? "pingpong"
										: m == myobs::clip::Reverse ? (loop ? "reverseloop" : "reverse")
										: loop ? "loop" : "once");
							};
							auto click = [&modes](const char *word) {
								for (QPushButton *b : modes)
									if (b->property("mode").toString() == word)
										b->click();
							};
							click("loop");
							const QString afterLoop = modeNow();
							if (tile)
								tile->SetClipInfo(afterLoop, true, 0, false);
							click("reverse");
							const QString afterReverse = modeNow();
							const bool clicks = afterLoop == "loop" && afterReverse == "reverseloop";
							blog(clicks ? LOG_INFO : LOG_WARNING, "demo check %s: clip tile: «loop» -> %s, then «backwards» -> %s (want loop, reverseloop)",
							     clicks ? "OK" : "FAIL", afterLoop.toUtf8().constData(), afterReverse.toUtf8().constData());
							myobs::Commands().Run("clip/mode", {i + 1, "pingpong"});
						}
						clipRow_->grab().save(dir + "/21b_clip_bar.png");
						blog(LOG_INFO, "demo clip at frame %lld before going on air", myobs::clip::Get(src).frame);
						myobs::Commands().Run("program", {i + 1});
						myobs::Commands().Run("preview", {i + 1});
						QTimer::singleShot(2500, this, [this, i, src, shot, dir, grabModal, finish]() {
							shot("22_clip_on_air.png");
							clipRow_->grab().save(dir + "/22b_clip_bars_on_air.png");
							blog(LOG_INFO, "demo clip on air at frame %lld", myobs::clip::Get(src).frame);
							grabModal("23_clip_properties.png", 800);
							inputs_->OpenProperties(i);
							finish();
						});
					});
				},
				20000);
		};
		auto triggers = [this, dir, grabModal, clipsDemo]() {
			int splash = -1, call = -1, cam = -1;
			for (int i = 0; i < switcher_->InputCount(); i++) {
				const QString n = QString::fromStdString(switcher_->InputName(i));
				if (n == TR("Demo", "Placeholder"))
					splash = i;
				if (n == TR("Demo", "Call · Almaty"))
					call = i;
				if (cam < 0 && inputs_->InputType(i) == "camera")
					cam = i;
			}
			if (splash < 0) {
				clipsDemo();
				return;
			}
			std::vector<myobs::Trigger> t = switcher_->Triggers(splash);
			using A = myobs::TriggerAction;
			A air;
			air.kind = A::Kind::GoOnAir;
			air.target = cam >= 0 ? switcher_->InputSource(cam) : nullptr;
			air.airTransition = A::AirTransition::Merge;
			air.transitionMs = 1500;
			air.delaySec = 8.0;
			A guest;
			guest.kind = A::Kind::SendToGuest;
			guest.target = call >= 0 ? switcher_->InputSource(call) : nullptr;
			guest.guestVideo = myobs::ReturnVideo::Clean;
			guest.guestBus = 1;
			A sting;
			sting.kind = A::Kind::GoOnAir;
			sting.target = cam >= 0 ? switcher_->InputSource(cam) : nullptr;
			sting.airTransition = A::AirTransition::Stinger1;
			/* an audio file (a jingle) the placeholder plays off air with its picture; overlays 1 and 3
			 * off; the placeholder on screen 1 after 500 ms (commands of the registry) */
			const QString wav = dir + "/inputs/jingle.wav";
			QDir().mkpath(dir + "/inputs");
			int jingle = -1;
			if (myobs::clip::WriteWav(wav.toUtf8().constData(), 6.0, 0.25, 440.0)) {
				OBSDataAutoRelease ws = myobs::clip::AudioFileSettings(wav.toUtf8().constData());
				inputs_->AddDemoInput("audio", TR("Demo", "Jingle"), myobs::clip::kAudioFileSourceId, ws, true);
				jingle = switcher_->InputCount() - 1;
			}
			A ovOff;
			ovOff.kind = A::Kind::OverlaysOff;
			ovOff.overlayMask = 0x5;
			A play;
			play.kind = A::Kind::Command;
			play.command = "media/play";
			play.values = {jingle >= 0 ? std::to_string(jingle + 1) : std::string(myobs::kSelfInput)};
			play.valueInputs = {jingle >= 0 ? switcher_->InputSource(jingle) : nullptr};
			A screen;
			screen.kind = A::Kind::Command;
			screen.command = "screen/input";
			screen.values = {"1", myobs::kSelfInput};
			screen.valueInputs = {nullptr, nullptr};
			screen.delaySec = 0.5;
			A lower;
			lower.kind = A::Kind::Command;
			lower.command = "overlay";
			lower.values = {"2", "show"};
			lower.valueInputs = {nullptr, nullptr};
			lower.delaySec = 2.0;
			lower.enabled = false;
			bool added = false;
			for (myobs::Trigger &tr : t)
				if (tr.event == myobs::TriggerEvent::OnAir) {
					tr.actions.insert(tr.actions.begin(), {ovOff, play, screen, lower});
					tr.actions.push_back(air);
					tr.actions.push_back(guest);
					added = true;
				}
			if (!added)
				t.push_back({myobs::TriggerEvent::OnAir, {ovOff, play, screen, lower, air, guest}});
			t.push_back({myobs::TriggerEvent::OffAir, {sting}});
			A stop;
			stop.kind = A::Kind::Command;
			stop.command = "media/stop";
			stop.values = play.values;
			stop.valueInputs = play.valueInputs;
			t.push_back({myobs::TriggerEvent::OffAirEnd, {stop}});
			switcher_->SetTriggers(splash, t);
			/* a global trigger: the recording starts -> overlay 4 (the «REC» bug) shows */
			A rec;
			rec.kind = A::Kind::Command;
			rec.command = "overlay";
			rec.values = {"4", "show"};
			switcher_->SetGlobalTriggers({{myobs::TriggerEvent::RecordStarted, {rec}}});
			grabModal("20_triggers_transitions_guest.png", 900);
			inputs_->OpenTriggers(splash);
			grabModal("20c_triggers_global.png", 700);
			inputs_->OpenGlobalTriggers();
			clipsDemo();
		};
		auto afterBrowser = [this, triggers]() { QTimer::singleShot(0, this, triggers); };
		/* «Взаимодействие»: the window over the page, then a click on the page's cookie banner's button and
		 * «Привет» typed into its login field - through the window itself (its mapping, its keys) */
		auto interactDemo = [this, dir, afterBrowser](int i) {
			browserui::InteractWindow *w = browserui::Open(switcher_->InputSource(i), TR("Demo", "Web · graphics"), this);
			if (!w) {
				afterBrowser();
				return;
			}
			QPointer<browserui::InteractWindow> win(w);
			auto grabWin = [this, dir, win](const QString &name) {
				if (!win)
					return;
				QApplication::processEvents();
				demo::Shot(win, {{win->View(), win->Source().Get()}}, false, nullptr).save(dir + "/" + name);
				blog(LOG_INFO, "demo screenshot %s", name.toUtf8().constData());
			};
			QTimer::singleShot(1500, Qt::PreciseTimer, this, [this, win, grabWin, afterBrowser]() {
				grabWin("19c_browser_interact.png");
				if (!win) {
					afterBrowser();
					return;
				}
				browserui::InteractView *v = win->View();
				OBSSource src = win->Source();
				const QPointF at = v->FromSource(obs_source_get_width(src) * 0.80, obs_source_get_height(src) * 0.75);
				const QPointF global = v->mapToGlobal(at);
				QMouseEvent move(QEvent::MouseMove, at, global, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
				QApplication::sendEvent(v, &move);
				QMouseEvent press(QEvent::MouseButtonPress, at, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
				QApplication::sendEvent(v, &press);
				QMouseEvent release(QEvent::MouseButtonRelease, at, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
				QApplication::sendEvent(v, &release);
				blog(LOG_INFO, "demo browser interact: click at %.0f,%.0f (window) on the page's «Accept»", at.x(), at.y());
				QTimer::singleShot(700, Qt::PreciseTimer, this, [this, win, grabWin, afterBrowser]() {
					if (win) { /* «Привет» on a Russian layout: the keys G H B D T N with their Cyrillic text */
						struct K {
							quint32 vk, scan;
							const char *text;
						};
						const K keys[] = {{0x47, 0x22, "П"}, {0x48, 0x23, "р"}, {0x42, 0x30, "и"},
								  {0x44, 0x20, "в"}, {0x54, 0x14, "е"}, {0x4E, 0x31, "т"}};
						for (const K &k : keys) {
							const QString t = QString::fromUtf8(k.text);
							const Qt::KeyboardModifiers m = t.at(0).isUpper() ? Qt::ShiftModifier : Qt::NoModifier;
							QKeyEvent down(QEvent::KeyPress, Qt::Key_unknown, m, k.scan, k.vk, 0, t);
							QApplication::sendEvent(win->View(), &down);
							QKeyEvent up(QEvent::KeyRelease, Qt::Key_unknown, m, k.scan, k.vk, 0, t);
							QApplication::sendEvent(win->View(), &up);
						}
					}
					QTimer::singleShot(1200, Qt::PreciseTimer, this, [win, grabWin, afterBrowser]() {
						grabWin("19d_browser_interact_clicked.png");
						if (win)
							win->close();
						afterBrowser();
					});
				});
			});
		};
		auto browser = [this, shot, idle, grabModal, interactDemo, afterBrowser]() {
			/* graphics, a login field and a cookie banner (for «Взаимодействие»): its «Accept» hides it and
			 * puts the cursor into the login field */
			const QByteArray page =
				"<html><body style='margin:0;background:linear-gradient(120deg,#123a5c,#0b1724);"
				"font-family:Segoe UI,Arial;overflow:hidden'><div style='position:absolute;left:6%;bottom:12%;"
				"padding:1.5vw 2.5vw;background:rgba(224,49,43,.92);color:white;border-radius:10px;font-size:3.3vw;"
				"font-weight:700'>MyOBS · Browser</div><div style='position:absolute;left:6%;top:10%;color:#78c8ff;"
				"font-size:2.3vw'>HTML / CSS graphics as an input</div>"
				"<div style='position:absolute;left:62%;top:28%;width:32%;color:#cfe6ff;font-size:1.6vw'>Login<br>"
				"<input id=name style='margin-top:.5vw;font-size:1.8vw;width:100%;padding:.4vw'></div>"
				"<div id=cookies style='position:absolute;left:62%;top:58%;width:32%;height:26%;background:#f4f4f4;"
				"color:#222;border-radius:10px;font-size:1.5vw'><div style='padding:1.2vw'>This site uses cookies.</div>"
				"<button style='position:absolute;left:25%;top:50%;width:50%;height:38%;font-size:1.7vw;background:#2a7de1;"
				"color:white;border:0;border-radius:8px' onclick=\"document.getElementById('cookies').style.display='none';"
				"document.getElementById('name').focus()\">Accept</button></div></body></html>";
			const QByteArray url = "data:text/html;charset=utf-8," + page.toPercentEncoding();
			if (!obs_source_get_display_name("browser_source")) { /* no modal error box in the demo */
				blog(LOG_WARNING, "demo browser input: NOT AVAILABLE (obs-browser not loaded)");
				afterBrowser();
				return;
			}
			obs_video_info ovi = {};
			obs_get_video_info(&ovi);
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_string(s, "url", url.constData());
			obs_data_set_int(s, "width", ovi.base_width);
			obs_data_set_int(s, "height", ovi.base_height);
			obs_data_set_bool(s, "fps_custom", true);
			obs_data_set_int(s, "fps", 30);
			obs_data_set_bool(s, "reroute_audio", true);
			obs_data_set_string(s, "css", "body { margin: 0; }");
			inputs_->AddDemoInput("browser", TR("Demo", "Web · graphics"), "browser_source", s, true);
			const int i = switcher_->InputCount() - 1;
			blog(LOG_INFO, "demo browser input: %s", obs_source_get_display_name("browser_source") ? "available" : "NOT AVAILABLE");
			myobs::Commands().Run("program", {i + 1});
			/* the page loads (the browser process starts), then the shot and its properties */
			WaitFor([this, i]() { return switcher_->Program() == i && !switcher_->Transitioning(); },
				[this, shot, grabModal, interactDemo, i]() {
					QTimer::singleShot(3000, Qt::PreciseTimer, this, [this, shot, grabModal, interactDemo, i]() {
						shot("19_browser.png");
						grabModal("19b_browser_properties.png", 800);
						inputs_->OpenProperties(i);
						interactDemo(i);
					});
				},
				30000);
		};
		auto stinger = [this, shot, idle, grabModal, browser]() {
			WaitFor(idle, [this, shot, grabModal, browser]() {
				switcher_->SetPreview(1);
				myobs::Commands().Run("stinger", {1});
				WaitFor([this]() { return switcher_->StingerProgress() >= 0.35f; },
					[this, shot, grabModal, browser]() {
						shot("18_stinger.png");
						grabModal("18b_stinger_settings.png", 600);
						transui::StingerDialog(this, switcher_.get());
						WaitFor([this]() { return !switcher_->Transitioning(); }, browser, 30000);
					},
					30000);
			}, 30000);
		};
		QTimer::singleShot(21300, this, [this, shot, idle, stinger, dir]() {
			if (analytics_)
				analytics_->close();
			inputs_->SelectTab("0");
			transui::StingerLoader::Get().SetClip(0, DemoStingerClip(), 500, false);
			/* MERGE like vMix: Camera 3 becomes a 2-up (Camera 1 in the left box, Camera 2 in the right one,
			 * as layers); 2-up -> Camera 1 full: Camera 1 grows out of its box, Camera 2 and the
			 * background fade; then back. Screenshots in the middle of both, the program picture also big. */
			WaitFor(idle, [this, shot, stinger, dir]() {
				obs_video_info ovi = {};
				obs_get_video_info(&ovi);
				const float W = (float)ovi.base_width, H = (float)ovi.base_height;
				auto find = [this](const QString &name) {
					for (int i = 0; i < switcher_->InputCount(); i++)
						if (QString::fromStdString(switcher_->InputName(i)) == name)
							return i;
					return -1;
				};
				const int cam1 = std::max(0, find(TR("Demo", "Camera 1"))), cam2 = std::max(0, find(TR("Demo", "Camera 2")));
				const int host = std::max(0, find(TR("Demo", "Camera 3")));
				myobs::LayerSpec l, r;
				l.input = switcher_->InputSource(cam1);
				l.transition = r.transition = myobs::LayerSpec::Transition::Cut;
				l.scaleX = l.scaleY = r.scaleX = r.scaleY = 0.46f;
				l.x = W * 0.26f;
				r.x = W * 0.74f;
				l.y = r.y = H * 0.5f;
				r.input = switcher_->InputSource(cam2);
				const bool twoUp = switcher_->SetLayer(host, 0, l) && switcher_->SetLayer(host, 1, r);
				blog(twoUp ? LOG_INFO : LOG_WARNING, "demo check %s: merge: Camera 3 is a 2-up of Camera 1 and Camera 2",
				     twoUp ? "OK" : "FAIL");
				switcher_->SetTBar(switcher_->TBarRest()); /* no manual transition holds the switching below */
				switcher_->SetPreview(host);
				switcher_->Cut();
				auto big = [this, dir](const QString &name) {
					obs_video_info v = {};
					obs_get_video_info(&v);
					/* the program as an output shows it: premultiplied picture over black (no alpha in the file) */
					QImage pic = demo::Capture(nullptr, v.base_width / 2, v.base_height / 2);
					pic.reinterpretAsFormat(QImage::Format_RGBA8888_Premultiplied);
					QImage out(pic.size(), QImage::Format_RGB32);
					out.fill(Qt::black);
					QPainter(&out).drawImage(0, 0, pic);
					out.save(dir + "/" + name);
					blog(LOG_INFO, "demo screenshot %s", name.toUtf8().constData());
				};
				auto idle2 = [this]() { return !switcher_->Transitioning() && !switcher_->PendingRequests(); };
				WaitFor([this, idle2, host]() { return idle2() && switcher_->Program() == host; }, [this, shot, stinger, big, idle2, cam1, host]() {
					switcher_->SetPreview(cam1);
					myobs::Commands().Run("merge", {1600});
					WaitFor([this]() { return switcher_->FadeLevel() >= 0.5f; }, [this, shot, stinger, big, idle2, host]() {
						big("17a_merge_program.png");
						shot("17_merge.png");
						/* back: Camera 1 full -> the 2-up (Camera 3 went to Preview) */
						WaitFor(idle2, [this, stinger, big, host]() {
							myobs::Commands().Run("merge", {1600});
							WaitFor([this]() { return switcher_->FadeLevel() >= 0.5f; }, [this, stinger, big, host]() {
								big("17b_merge_back_program.png");
								WaitFor([this]() { return !switcher_->Transitioning(); }, [this, stinger, host]() {
									switcher_->ClearLayer(host, 0);
									switcher_->ClearLayer(host, 1);
									stinger();
								}, 30000);
							}, 30000);
						}, 30000);
					}, 30000);
				}, 30000);
			}, 30000);
		});
	}

	/* runs `then` once `cond` holds (checked every 50 ms), or after limitMs anyway */
	void WaitFor(std::function<bool()> cond, std::function<void()> then, int limitMs)
	{
		auto clock = std::make_shared<QElapsedTimer>();
		clock->start();
		auto step = std::make_shared<std::function<void()>>();
		*step = [this, cond, then, limitMs, clock, step]() {
			if (cond() || clock->elapsed() >= limitMs) {
				if (clock->elapsed() >= limitMs)
					blog(LOG_WARNING, "demo: waited %d ms in vain, going on", limitMs);
				then();
				QTimer::singleShot(0, this, [step]() { *step = nullptr; }); /* breaks the self reference later */
				return;
			}
			QTimer::singleShot(50, Qt::PreciseTimer, this, [step]() {
				if (*step)
					(*step)();
			});
		};
		(*step)();
	}

	/* a stinger made by the program for the demo: a coloured band with soft edges and the name
	 * sweeping across (transparent around it), half the canvas size */
	static std::shared_ptr<const myobs::StingerClip> DemoStingerClip()
	{
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		auto c = std::make_shared<myobs::StingerClip>();
		c->width = std::max(2u, ovi.base_width / 2);
		c->height = std::max(2u, ovi.base_height / 2);
		c->fps = ovi.fps_den ? (double)ovi.fps_num / ovi.fps_den : 30.0;
		c->alpha = true;
		c->path = "demo";
		const int frames = std::max(8, (int)std::lround(c->fps * 1.2));
		for (int f = 0; f < frames; f++) {
			const double t = (double)f / (frames - 1);
			QImage img((int)c->width, (int)c->height, QImage::Format_RGBA8888_Premultiplied);
			img.fill(Qt::transparent);
			QPainter p(&img);
			p.setRenderHint(QPainter::Antialiasing);
			const double w = c->width, h = c->height;
			const double x = -0.9 * w + t * 2.3 * w; /* the band crosses the whole picture */
			QPolygonF band;
			band << QPointF(x, 0) << QPointF(x + 0.75 * w, 0) << QPointF(x + 0.55 * w, h) << QPointF(x - 0.2 * w, h);
			QLinearGradient g(QPointF(x - 0.2 * w, 0), QPointF(x + 0.75 * w, 0));
			g.setColorAt(0.0, QColor(166, 110, 230, 0));
			g.setColorAt(0.18, QColor(166, 110, 230, 235));
			g.setColorAt(0.55, QColor(58, 142, 230, 245));
			g.setColorAt(0.85, QColor(224, 49, 43, 235));
			g.setColorAt(1.0, QColor(224, 49, 43, 0));
			p.setPen(Qt::NoPen);
			p.setBrush(g);
			p.drawPolygon(band);
			QFont font("Segoe UI", (int)(h / 7), QFont::Bold);
			p.setFont(font);
			p.setPen(QColor(255, 255, 255, 240));
			p.drawText(QRectF(x, 0, 0.6 * w, h), Qt::AlignCenter, "MyOBS");
			p.end();
			std::vector<uint8_t> px((size_t)c->width * c->height * 4);
			for (int y = 0; y < (int)c->height; y++)
				std::memcpy(&px[(size_t)y * c->width * 4], img.constScanLine(y), (size_t)c->width * 4);
			c->frames.push_back(std::move(px));
		}
		return c;
	}

	/* Every window opens showing all its settings (DEV_BRIEF «Dialogs»): a new call, the properties of
	 * every input type of the show, audio settings, a title, the settings - opened as the operator opens
	 * them at this scale; each control must lie fully in sight (no cut on the right, no hidden button).
	 * Screenshots dpi<scale>_dlg_*.png. */
	void DemoDialogs(const QString &dir)
	{
		const qreal dpr = windowHandle() ? windowHandle()->devicePixelRatio() : devicePixelRatioF();
		const QString tag = QString("dpi%1").arg((int)std::lround(dpr * 100));
		auto check = [](bool ok, const QString &what) {
			blog(ok ? LOG_INFO : LOG_WARNING, "demo check %s: %s", ok ? "OK" : "FAIL", what.toUtf8().constData());
		};
		auto look = [&](QDialog *d, const QString &name) {
			d->show();
			d->raise();
			QApplication::processEvents();
			demoui::Wait(250);
			const QStringList bad = dialogfit::Problems(d);
			blog(LOG_INFO, "demo dialog %s at %s: %dx%d", name.toUtf8().constData(), tag.toUtf8().constData(), d->width(), d->height());
			check(bad.isEmpty(), QString("window «%1» at %2 opens with every setting in sight%3")
						     .arg(name, tag, bad.isEmpty() ? QString() : ": " + bad.mid(0, 6).join("; ")));
			/* DEV_BRIEF «Labels»: a wrapped label is as tall as its text at its width (sizeHint vs geometry) */
			const QStringList cut = CutLabels(d);
			check(cut.isEmpty(), QString("window «%1» at %2: no label cut, every wrapped label has the height of its text%3")
						     .arg(name, tag, cut.isEmpty() ? QString() : ": " + cut.mid(0, 6).join("; ")));
			d->grab().save(dir + "/" + tag + "_dlg_" + name + ".png");
		};
		for (auto &[name, d] : inputs_->DemoDialogs()) {
			look(d, name);
			if (name == "call") { /* «Дополнительно ▸» unfolds: the window grows to show it all */
				if (auto *t = d->findChild<QToolButton *>("advancedToggle")) {
					const int h0 = d->height();
					t->click();
					QApplication::processEvents();
					demoui::Wait(250);
					check(d->height() > h0 || d->height() >= (d->screen() ? d->screen()->availableGeometry().height() - 80 : 0),
					      QString("call window at %1: unfolding «Advanced» grows the window").arg(tag));
					look(d, "call_advanced");
				} else {
					check(false, "call window: the «Advanced» block is there");
				}
				for (const char *n : {"callVideo", "callSound", "callFormat", "callFit", "callLang", "callLink", "callCopy"})
					check(d->findChild<QWidget *>(n) && d->findChild<QWidget *>(n)->isVisible(),
					      QString("call window: «%1» is shown right away").arg(n));
			}
			d->hide();
			delete d;
		}
		inputs_->DemoDone();
		appsettings::SettingsDialog sd(this, hooks_, hotkeys_);
		look(&sd, "settings"); /* opens on «Проект» */
		{ /* «Проект»: the full list of frame rates, «Вертикальный» turns the size, the default fit of new inputs */
			auto *size = sd.findChild<QComboBox *>("projectSize");
			auto *fps = sd.findChild<QComboBox *>("projectFps");
			auto *vertical = sd.findChild<QPushButton *>("projectVertical");
			auto *fit = sd.findChild<QComboBox *>("projectDefaultFit");
			auto *fitAll = sd.findChild<QPushButton *>("projectFitAll");
			check(fps && fps->count() >= 9 && fps->isEnabled(), QString("«Project» at %1: every frame rate can be chosen (%2)").arg(tag).arg(fps ? fps->count() : 0));
			check(fit && fit->count() == 3 && fitAll && fitAll->isVisible(), QString("«Project» at %1: default picture in the frame and «Apply to all inputs» shown").arg(tag));
			if (size && vertical) {
				const QString before = size->currentText();
				vertical->click();
				QApplication::processEvents();
				const QString after = size->currentText();
				check(vertical->isChecked() != (before == after) && after.startsWith("1080×1920") == before.startsWith("1920×1080"),
				      QString("«Vertical» at %1: «%2» -> «%3»").arg(tag, before, after));
				demoui::Wait(150);
				sd.grab().save(dir + "/" + tag + "_dlg_settings_vertical.png");
				const QStringList cut = CutLabels(&sd);
				check(cut.isEmpty(), QString("«Project» at %1 with «Vertical» on: no label cut%2").arg(tag, cut.isEmpty() ? QString() : ": " + cut.mid(0, 4).join("; ")));
				vertical->click();
				QApplication::processEvents();
				check(size->currentText() == before, QString("«Vertical» at %1 off again: «%2»").arg(tag, size->currentText()));
			} else {
				check(false, "«Project»: the frame size and «Vertical» are there");
			}
			if (tag == "dpi100") {
				const QString got = inputs_->DemoDefaultFit("fill");
				check(got == "fill", QString("default picture in the frame «Fill»: a new input gets «%1»").arg(got));
			}
		}
		sd.hide();
		{ /* «Бондинг»: a live bonding server (demo state, no network) - three connections, two platforms on air */
			bondui::DemoInject();
			appsettings::SettingsDialog bd(this, hooks_, hotkeys_);
			bd.ShowBonding();
			look(&bd, "settings_bonding");
			bondui::BondPage *page = bd.Bonding();
			check(page && page->LivePlatformRows() == 2 && page->ServerLinkCount() == 3,
			      QString("«Bonding» at %1: the server's three connections and two platforms on air shown (%2, %3)")
				      .arg(tag)
				      .arg(page ? page->ServerLinkCount() : -1)
				      .arg(page ? page->LivePlatformRows() : -1));
			for (const char *n : {"bondInstall", "bondCheck", "bondRemove", "bondBroadcast", "bondField", "bondTakeStream", "bondAddPlatform"}) {
				auto *b = bd.findChild<QPushButton *>(n);
				check(b && b->isVisible() && b->width() >= b->fontMetrics().horizontalAdvance(b->text()) + 8,
				      QString("«Bonding» at %1: the button «%2» shows its whole text").arg(tag, b ? b->text() : QString(n)));
			}
			if (tag == "dpi100") {
				bd.grab().save(dir + "/43_bonding.png");
				blog(LOG_INFO, "demo screenshot 43_bonding.png");
			}
			bd.hide();
		}
		{ /* «Виртуальная камера» on «Выходы»: its card with the camera running, at this scale; the placeholder */
			if (vcamui::Ptr() && !vcamui::Ptr()->Running())
				vcamui::Ptr()->Start();
			QDialog vd(this);
			vd.setObjectName("settingsDialog");
			vd.setStyleSheet(appsettings::kDialogStyle);
			vd.setWindowTitle(TR("Vcam", "Virtual camera"));
			auto *lay = new QVBoxLayout(&vd);
			auto *card = new vcamui::Card(&vd);
			lay->addWidget(card);
			vd.resize(620, 10);
			demoui::Wait(1100); /* a second of frames: rate and size on the card */
			card->Refresh();
			look(&vd, "vcam_card");
			auto *start = card->findChild<QPushButton *>("vcamStart");
			check(vcamui::Ptr() && vcamui::Ptr()->Running() && start && start->text() == TR("Outputs", "Stop"),
			      QString("virtual camera at %1: runs from its card (Stop shown)").arg(tag));
			check(myobs::Commands().RunLine("vcam/source preview") && myobs::Commands().RunLine("vcam/stop") && vcamui::Ptr() && !vcamui::Ptr()->Running(),
			      QString("virtual camera at %1: picture and stop by commands").arg(tag));
			myobs::Commands().RunLine("vcam/source program");
			if (tag == "dpi100") {
				const std::vector<uint8_t> px = myobs_vcam::PlaceholderBgra(1280, 720);
				QImage(px.data(), 1280, 720, 1280 * 4, QImage::Format_ARGB32).copy().save(dir + "/vcam_placeholder.png");
				blog(LOG_INFO, "demo screenshot vcam_placeholder.png");
			}
			vd.hide();
		}
		/* the «Кей» window: a green-screen picture keyed, its matte, a garbage mask with Bezier handles */
		keyui::demo::Run(this, switcher_.get(), [&](QDialog *d, const QString &name) { look(d, name); }, check);
		/* the «Лицо» window: masks on a synthetic face set on the drawn presenter, before | after */
		faceui::demo::Run(this, switcher_.get(), [&](QDialog *d, const QString &name) { look(d, name); }, check);
	}

	/* checks after the demo show (CI fails on «demo check FAIL»): the project file holds the whole show
	 * and no stream key; every command of the list has its handler */
	/* demo of the «Слои» window and the «Цвет» panel: Camera 1 gets the lower third and the logo as
	 * layers, Camera 2 a warm grade from a preset (by command); screenshots and checks */
	void DemoLayersColor(const QString &dir, std::function<void()> done)
	{
		auto check = [](bool ok, const QString &what) {
			blog(ok ? LOG_INFO : LOG_WARNING, "demo check %s: %s", ok ? "OK" : "FAIL", what.toUtf8().constData());
		};
		auto find = [this](const QString &name) {
			for (int i = 0; i < switcher_->InputCount(); i++)
				if (QString::fromStdString(switcher_->InputName(i)) == name)
					return i;
			return -1;
		};
		const int cam1 = find(TR("Demo", "Camera 1")), cam2 = find(TR("Demo", "Camera 2"));
		const int third = find(TR("Demo", "Lower third · title")), logo = find(TR("Demo", "Logo"));
		if (cam1 < 0 || cam2 < 0 || third < 0 || logo < 0) {
			check(false, "layers demo: demo inputs found");
			done();
			return;
		}
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		myobs::LayerSpec a;
		a.input = switcher_->InputSource(third);
		myobs::LayerSpec b;
		b.input = switcher_->InputSource(logo);
		b.scaleX = b.scaleY = 0.9f; /* the logo (top right of its picture) a little smaller, still in the frame */
		b.x = ovi.base_width * 0.47f;
		b.y = ovi.base_height * 0.55f;
		b.opacity = 0.9f;
		const bool set = switcher_->SetLayer(cam1, 0, a) && switcher_->SetLayer(cam1, 1, b);
		check(set && switcher_->LayerCount(cam1) == 2, "layers: Camera 1 holds the lower third and the logo as layers 1 and 2");
		myobs::LayerSpec back;
		back.input = switcher_->InputSource(cam1);
		check(!switcher_->SetLayer(third, 0, back), "layers: recursion refused (the lower third cannot hold Camera 1)");
		myobs::Commands().Run("layer", {cam1 + 1, 2, "off"});
		const bool off = !switcher_->Layer(cam1, 1).visible;
		myobs::Commands().Run("layer", {cam1 + 1, 2, "on"});
		check(off && switcher_->Layer(cam1, 1).visible, "layers: command «layer» switches a layer off and on");
		/* colour: a preset saved, applied to Camera 2 by command */
		myobs::Grade g;
		g.lift = {0.10f, -0.18f, 0.01f};
		g.gamma = {0.04f, 0.10f, 0.05f};
		g.gain = {-0.05f, 0.12f, 1.08f};
		g.contrast = 1.15f;
		g.saturation = 1.2f;
		g.temperature = 22.0f;
		g.curves[0] = {{0, 0}, {0.25f, 0.21f}, {0.75f, 0.80f}, {1, 1}};
		QJsonObject presets = colorui::Presets();
		presets[TR("Demo", "Warm look")] = QString::fromStdString(myobs::GradeToJson(g));
		colorui::SavePresets(presets);
		const bool applied = myobs::Commands().Run("color", {cam2 + 1, "preset", TR("Demo", "Warm look").toStdString()});
		const myobs::Grade got = myobs::InputGrade(switcher_->InputSource(cam2));
		check(applied && got.saturation > 1.19f && got.lift.y < -0.17f, "colour: command «color … preset» applies the preset");
		myobs::Commands().Run("color", {cam2 + 1, "bypass", "on"});
		const bool bypassed = myobs::InputGrade(switcher_->InputSource(cam2)).bypass;
		myobs::Commands().Run("color", {cam2 + 1, "bypass", "off"});
		check(bypassed && !myobs::InputGrade(switcher_->InputSource(cam2)).bypass, "colour: command «color … bypass» on / off");
		inputs_->SelectTab("0");
		myobs::Commands().Run("preview", {cam1 + 1});
		/* the base picture of Camera 1 transformed too (smaller, moved, turned a little): its row selected */
		myobs::LayerSpec base;
		base.scaleX = base.scaleY = 0.82f;
		base.x = ovi.base_width * 0.46f;
		base.y = ovi.base_height * 0.47f;
		base.rotation = -3.0f;
		const bool baseSet = switcher_->SetBase(cam1, base);
		check(baseSet && std::fabs(switcher_->Base(cam1).scaleX - 0.82f) < 1e-4f, "layers: the base picture of Camera 1 transformed");
		inputs_->OpenLayers(cam1);
		if (auto *lw = static_cast<layersui::LayersWindow *>(inputs_->LayersWin()))
			lw->SelectBase();
		QTimer::singleShot(2500, this, [this, dir, done, cam1, cam2, check]() {
			if (QWidget *w = inputs_->LayersWin()) {
				w->grab().save(dir + "/30_layers.png");
				blog(LOG_INFO, "demo screenshot 30_layers.png");
			}
			/* the colour of ONE layer, with the window still open (it used to be driven from layers_ui.hpp) */
			DemoLayerColour(dir, cam1, check, [this, dir, done, cam1, cam2, check]() {
			if (QWidget *w = inputs_->LayersWin())
				w->close();
			inputs_->OpenColor(cam2);
			QTimer::singleShot(2500, this, [this, dir, done, cam1, cam2, check]() {
				auto *panel = static_cast<colorui::ColorPanel *>(inputs_->ColorWin());
				if (panel) {
					panel->grab().save(dir + "/31_color.png");
					blog(LOG_INFO, "demo screenshot 31_color.png");
					panel->SetScope(2, 0); /* Vectorscope and Histogram, side by side */
					panel->SetScope(3, 1);
					panel->SetScopesSideBySide(true);
				}
				QTimer::singleShot(1200, this, [this, dir, done, cam1, cam2, check, panel]() {
					if (panel) {
						panel->grab().save(dir + "/31b_color_vectorscope.png");
						panel->close();
					}
					/* the main window: Camera 1 with its layers in Preview, Camera 2 graded on its tile */
					QApplication::processEvents();
					RefreshSwitch();
					auto targets = inputs_->ThumbTargets();
					const size_t thumbs = targets.size();
					targets.push_back({preview_, PreviewPicture()});
					demo::Shot(this, targets, true, program_, thumbs).save(dir + "/32_layers_color_main.png");
					blog(LOG_INFO, "demo screenshot 32_layers_color_main.png");
					inputs_->SaveState();
					const QJsonArray list = QJsonDocument::fromJson(proj::Store().value("inputs/list").toByteArray()).array();
					const QJsonArray saved = cam1 < list.size() ? list[cam1].toObject()["layers"].toArray() : QJsonArray();
					int savedLayers = 0, savedBase = 0;
					for (const auto &v : saved)
						(v.toObject()["base"].toBool() ? savedBase : savedLayers)++;
					const bool layers = savedLayers == 2 && savedBase == 1;
					const bool grade = cam2 < list.size() && list[cam2].toObject()["grade"].toObject()["saturation"].toDouble() > 1.19;
					check(layers, "project: layers of an input and its base transform");
					check(grade, "project: colour grade of an input");
					done();
				});
			});
			});
		});
	}

	/* the colour of ONE layer (core/layers.hpp, app/color_ui.hpp): the «Слои» window open on the host, layer 2
	 * graded by the command «layercolor … preset» (the input itself untouched), its «Цвет» panel opened on that
	 * layer, then the «Зоны и паразитный цвет» tab with «Показать зоны» on - also drawn at 150 %.
	 * Screenshots 33_layers_colour.png, 34_layer_colour_panel.png, 35_color_zones(_150).png. This step used to
	 * live in layers_ui.hpp; the demo of the program belongs here (INTEGRATION_TODO 05.12). */
	/* The arrows, Home and End became hot keys of the Preview clip (core/editkeys.hpp). A shortcut is taken
	 * before the focused widget sees the key, so a text field and a grabbed fader would lose them. Checked
	 * here (INTEGRATION_TODO 05.12): nothing focused - the keys fire; a fader focused - those keys stand
	 * back but Space is still CUT; a text field focused - no hot key fires at all. */
	void DemoHotkeyFocus(const std::function<void(bool, const QString &)> &check)
	{
		if (!hotkeys_) {
			check(false, "hot keys and the focus: the hot key manager is there");
			return;
		}
		activateWindow();
		setFocus(Qt::OtherFocusReason);
		QApplication::processEvents();
		check(hotkeys_->WouldFire("clip/nudge -1") && hotkeys_->WouldFire("clip/goto in") && hotkeys_->WouldFire("cut") &&
			      hotkeys_->WouldFire("clip/jog toggle"),
		      "hot keys and the focus: with the window focused ←, Home, Space (clip) and Ctrl+Space (CUT) all fire");
		/* a fader or a knob: they are the widgets that marked themselves «myobsNavKeys» (plain QWidget
		 * subclasses without Q_OBJECT, so not findChildren<T>) */
		QWidget *fader = nullptr;
		for (QWidget *w : findChildren<QWidget *>())
			if (w->property("myobsNavKeys").toBool() && w->isVisibleTo(this)) {
				fader = w;
				break;
			}
		if (fader) {
			fader->setFocus(Qt::MouseFocusReason);
			QApplication::processEvents();
			check(!hotkeys_->WouldFire("clip/nudge -1") && !hotkeys_->WouldFire("clip/goto in"),
			      "hot keys and the focus: a fader with the focus keeps ← → and Home / End");
			check(hotkeys_->WouldFire("cut"), "hot keys and the focus: with a fader focused Ctrl+Space is still CUT");
		} else {
			check(false, "hot keys and the focus: a fader or a knob on the window to give the focus to");
		}
		QSpinBox *field = nullptr;
		for (QSpinBox *b : findChildren<QSpinBox *>())
			if (b->isVisibleTo(this)) {
				field = b;
				break;
			}
		if (field) {
			field->setFocus(Qt::MouseFocusReason);
			QApplication::processEvents();
			check(!hotkeys_->WouldFire("clip/nudge -1") && !hotkeys_->WouldFire("cut"),
			      "hot keys and the focus: a number field with the focus gets every key (no hot key fires)");
		} else {
			check(false, "hot keys and the focus: a number field on the window to give the focus to");
		}
		setFocus(Qt::OtherFocusReason);
		QApplication::processEvents();
		check(hotkeys_->WouldFire("clip/nudge -1"), "hot keys and the focus: the keys come back when the field is left");
	}

	void DemoLayerColour(const QString &dir, int host, const std::function<void(bool, const QString &)> &check, std::function<void()> done)
	{
		auto *lw = static_cast<layersui::LayersWindow *>(inputs_->LayersWin());
		if (!lw || !switcher_->Layer(host, 1).input) {
			check(false, "layer colour: the «Layers» window open on a host with two layers");
			done();
			return;
		}
		obs_source_t *layerInput = switcher_->Layer(host, 1).input;
		const myobs::Grade before = myobs::InputGrade(layerInput);
		const QJsonObject presets = colorui::Presets();
		const std::string preset = presets.isEmpty() ? std::string("none") : presets.begin().key().toStdString();
		const bool ran = myobs::Commands().Run("layercolor", {host + 1, 2, "preset", preset});
		check(ran && switcher_->HasLayerGrade(host, 1) && myobs::GradeToJson(myobs::InputGrade(layerInput)) == myobs::GradeToJson(before),
		      "layer colour: command «layercolor … preset» grades layer 2 only (its input itself unchanged)");
		myobs::Commands().Run("layercolor", {host + 1, 2, "bypass", "on"});
		const bool bypassed = switcher_->LayerGrade(host, 1).bypass;
		myobs::Commands().Run("layercolor", {host + 1, 2, "bypass", "off"});
		check(bypassed && !switcher_->LayerGrade(host, 1).bypass, "layer colour: command «layercolor … bypass» on / off");
		bool saved = false;
		for (const auto &v : layersui::ToJson(switcher_.get(), host))
			saved = saved || (v.toObject()["slot"].toInt() == 1 && v.toObject().contains("grade"));
		check(saved, "project: colour grade of a layer saved with the layer");
		lw->RefreshRows();
		lw->OpenLayerColor(1);
		QTimer::singleShot(1100, this, [this, dir, check, done]() {
			auto *lw = static_cast<layersui::LayersWindow *>(inputs_->LayersWin());
			auto *p = colorui::ColorPanel::Instance();
			if (lw) {
				lw->grab().save(dir + "/33_layers_colour.png");
				blog(LOG_INFO, "demo screenshot 33_layers_colour.png");
				check(lw->RowGraded(1), "layer colour: ◆ on the row of the graded layer");
			}
			if (p) {
				p->grab().save(dir + "/34_layer_colour_panel.png");
				blog(LOG_INFO, "demo screenshot 34_layer_colour_panel.png");
			}
			check(p && p->LayerMode() && p->TargetText().contains("2"),
			      "layer colour: the panel opened on layer 2 says so (" + (p ? p->TargetText() : QString()) + ")");
			if (!p) {
				done();
				return;
			}
			/* «Зоны и паразитный цвет» with «Показать зоны» on: the colouring is seen in the panel only, never
			 * in the program (checked in the colour demo) */
			p->ShowZonesTab(true);
			if (auto *show = p->findChild<QPushButton *>("colorShowZones"))
				show->click();
			QTimer::singleShot(1200, this, [dir, check, done]() {
				auto *p = colorui::ColorPanel::Instance();
				if (!p) {
					done();
					return;
				}
				p->grab().save(dir + "/35_color_zones.png");
				QPixmap big(p->size() * 1.5);
				big.setDevicePixelRatio(1.5);
				big.fill(Qt::black);
				p->render(&big);
				big.save(dir + "/35_color_zones_150.png");
				blog(LOG_INFO, "demo screenshot 35_color_zones.png, 35_color_zones_150.png");
				const QStringList hidden = dialogfit::Problems(p);
				check(hidden.isEmpty(), "colour zones: every control of the panel in sight" + (hidden.isEmpty() ? QString() : " (" + hidden.join(", ") + ")"));
				if (auto *show = p->findChild<QPushButton *>("colorShowZones"))
					show->click();
				p->ShowZonesTab(false);
				p->close();
				done();
			});
		});
	}

	/* screen buses (screens.hpp): the clip in Preview goes to screen S2 (FADE, from the start, sound into
	 * bus B), the placeholder to S1 by command - the program does not change; the strip «Экраны», the
	 * tile badges, the screen's own picture and the multiview with the screens; screenshots and checks */
	void DemoScreens(const QString &dir, std::function<void()> done)
	{
		auto check = [](bool ok, const QString &what) {
			blog(ok ? LOG_INFO : LOG_WARNING, "demo check %s: %s", ok ? "OK" : "FAIL", what.toUtf8().constData());
		};
		auto find = [this](const QString &name) {
			for (int i = 0; i < switcher_->InputCount(); i++)
				if (QString::fromStdString(switcher_->InputName(i)) == name)
					return i;
			return -1;
		};
		ScreenOutputs *out = inputs_->Screens();
		myobs::ScreenBuses *buses = out ? out->Buses() : nullptr;
		int clip = find(TR("Demo", "Clip · intro"));
		const int splash = find(TR("Demo", "Placeholder"));
		if (clip < 0 || clip == switcher_->Program())
			clip = splash;
		if (!buses || clip < 0) {
			check(false, "screens demo: screen buses and a clip");
			done();
			return;
		}
		const int program = switcher_->Program();
		inputs_->SelectTab("0");
		myobs::Commands().Run("screen/sound", {2, "B"});
		myobs::Commands().Run("preview", {clip + 1});
		/* Preview changes on the engine tick (and waits while a transition runs): S2 takes Preview only once it is the clip */
		WaitFor([this, clip]() { return switcher_->Preview() == clip; }, [=, this]() {
			blog(LOG_INFO, "demo screens: preview %d (clip %d), program %d, transitioning %d, manual %d, T-bar %.2f",
			     switcher_->Preview(), clip, switcher_->Program(), (int)switcher_->Transitioning(),
			     (int)switcher_->ManualTransition(), switcher_->TBar());
			const bool sent = myobs::Commands().Run("screen/send", {2}); /* = the S2 button / Alt+2 */
			const int other = splash >= 0 && splash != clip ? splash : (clip + 1) % switcher_->InputCount();
			myobs::Commands().Run("screen/send", {1, other + 1, "cut"});
			check(sent, "screens: «screen/send 2» sends Preview to screen 2");
			WaitFor([buses, clip]() { return buses->Input(1) == clip && (buses->ScreensOf(clip) & 2u) != 0; }, [=, this]() {
			QTimer::singleShot(1000, this, [=, this]() { /* the screen's FADE (500 ms) has ended */
				blog(LOG_INFO, "demo screens: screen 2 shows input %d, screens of the clip 0x%x",
				     buses->Input(1), buses->ScreensOf(clip));
				check(buses->Input(1) == clip, "screens: screen 2 shows the clip from Preview");
				check(switcher_->Program() == program, "screens: the program did not change");
				check((buses->ScreensOf(clip) & 2u) != 0, "screens: the clip's tile gets the badge «S2»");
				check(buses->SoundBus(1) == 2, "screens: screen 2 sound into bus B");
				QApplication::processEvents();
				RefreshSwitch();
				auto targets = inputs_->ThumbTargets();
				const size_t thumbs = targets.size();
				targets.push_back({preview_, PreviewPicture()});
				demo::Shot(this, targets, true, program_, thumbs).save(dir + "/33_screens_main.png");
				blog(LOG_INFO, "demo screenshot 33_screens_main.png");
				/* what screen 2 shows (its own full-screen window on an LED; here a window of the same picture) */
				auto w = std::make_shared<ScreenWindow>(SourceDisplay::Mode::Source);
				w->resize(960, 540);
				w->Display()->SetSource(buses->Source(1));
				w->show();
				QApplication::processEvents();
				demo::Shot(w.get(), {{w->Display(), buses->Source(1)}}, false, nullptr).save(dir + "/34_screen_output.png");
				blog(LOG_INFO, "demo screenshot 34_screen_output.png");
				w->close();
				multiview_->ShowWindow(this);
				QTimer::singleShot(1500, this, [=, this]() {
					if (mvui::Window *mw = multiview_->WindowWidget()) {
						QApplication::processEvents();
						demo::Shot(mw, {{mw->Display(), mvui::Source()}}, false, nullptr).save(dir + "/35_multiview_screens.png");
						blog(LOG_INFO, "demo screenshot 35_multiview_screens.png");
						mw->close();
					}
					done();
				});
			});
			}, 8000);
		}, 8000);
	}

	/* NDI / SRT outputs and the «+ SRT» input: an «+ SRT» input (listener, port 19500)
	 * gets the program from an SRT output that calls it and shows it with its numbers on the tile; NDI outputs on the settings page
	 * (on CI without the NDI runtime they say so); screenshots 40_srt_input.png, 41_outputs.png,
	 * 42_analytics_outputs.png and checks */
	void DemoOutputs(const QString &dir, std::function<void()> done)
	{
		auto check = [](bool ok, const QString &what) {
			blog(ok ? LOG_INFO : LOG_WARNING, "demo check %s: %s", ok ? "OK" : "FAIL", what.toUtf8().constData());
		};
		/* NDI: Program (with the program), Preview without sound, screen 2 with bus A */
		std::vector<outputsui::NdiCfg> ndi;
		outputsui::NdiCfg a;
		a.id = "demo-ndi-pgm";
		a.name = "MyOBS Program";
		a.start = myobs::projfmt::StartMode::WithProgram;
		ndi.push_back(a);
		outputsui::NdiCfg b;
		b.id = "demo-ndi-pvw";
		b.name = "MyOBS Preview";
		b.feed = "preview";
		b.bus = -1;
		ndi.push_back(b);
		outputsui::NdiCfg c;
		c.id = "demo-ndi-s2";
		c.name = "MyOBS Screen 2";
		c.feed = "bus";
		c.index = 1;
		c.bus = 1;
		c.start = myobs::projfmt::StartMode::WithLive; /* «Запуск»: every mode on the demo page */
		ndi.push_back(c);
		outputsui::SaveNdi(ndi);
		const bool ndiOn = myobs::Commands().Run("ndi/start", {"MyOBS Program"});
		blog(LOG_INFO, "demo NDI: output type %s, «MyOBS Program» %s %s", myobs::NdiOutputs::Available() ? "registered" : "NOT REGISTERED",
		     ndiOn ? "sending" : "not started:", ndiOn ? "" : ndi_->LastError("demo-ndi-pgm").toUtf8().constData());
		check(myobs::NdiOutputs::Available(), "NDI output module loaded (myobs_ndi_output)");
		/* SRT: an SRT output (NDI / SRT outputs) that calls the «+ SRT» input below, with the program; a second one
		 * sends Preview to the same computer (its own picture and encoder), not started */
		std::vector<outputsui::SrtCfg> srts;
		outputsui::SrtCfg srt;
		srt.id = "demo-srt";
		srt.name = TR("Demo", "SRT · studio B");
		srt.mode = "caller"; /* calls the «+ SRT» input below, which listens */
		srt.host = "127.0.0.1";
		srt.port = 19500;
		srt.latency = 120;
		srt.streamId = "studio";
		srt.passphrase = "demo-srt-passphrase";
		srt.start = myobs::projfmt::StartMode::WithProgram;
		srts.push_back(srt);
		outputsui::SrtCfg pvw;
		pvw.id = "demo-srt-pvw";
		pvw.name = TR("Demo", "SRT · Preview to the director");
		pvw.feed = "preview";
		pvw.mode = "listener";
		pvw.port = 19600;
		pvw.start = myobs::projfmt::StartMode::WithRecord; /* starts and stops with «● Record» (DemoCornerStates) */
		pvw.bus = 1;
		srts.push_back(pvw);
		outputsui::SaveSrt(srts);
		{ /* older settings: an «SRT (own server)» platform and a custom srt://… address of «Стрим» become SRT outputs */
			appstreams::PlatformCfg own;
			own.id = "old1";
			own.preset = "srt";
			own.name = "Old SRT";
			own.srtMode = "listener";
			own.srtPort = 9100;
			own.srtLatency = 300;
			own.key = "passphrase-123";
			appstreams::PlatformCfg custom;
			custom.id = "old2";
			custom.preset = "custom";
			custom.server = "srt://192.168.1.50:9000?mode=caller&latency=200000&passphrase=abcdefghij&streamid=live/cam1";
			outputsui::SrtCfg a, b, c;
			const bool okA = outputsui::SrtFromPlatform(own, a), okB = outputsui::SrtFromPlatform(custom, b);
			appstreams::PlatformCfg rtmp;
			rtmp.server = "rtmp://live.twitch.tv/app";
			const bool notRtmp = !outputsui::SrtFromPlatform(rtmp, c);
			check(okA && a.mode == "listener" && a.port == 9100 && a.latency == 300 && a.passphrase == "passphrase-123" && a.feed == "program" &&
				      okB && b.mode == "caller" && b.host == "192.168.1.50" && b.port == 9000 && b.latency == 200 && b.passphrase == "abcdefghij" &&
				      b.streamId == "live/cam1" && notRtmp,
			      "SRT platforms of «Stream» (own server, custom srt://…) move to SRT outputs with all their settings; RTMP stays");
			check(outputsui::SrtReceiverAddress(a, false, "192.168.1.10") == "srt://192.168.1.10:9100?mode=caller&latency=300&passphrase=passphrase-123" &&
				      outputsui::SrtReceiverAddress(b, true, "x") == QString("srt://:9000?mode=listener&latency=200&passphrase=%1&streamid=live/cam1").arg(QString(10, QChar(0x2022))),
			      "SRT output: the receiver's address with every sign (this computer's IP, port, latency, passphrase, stream id)");
		}
		/* the «+ SRT» input listens on 19500, the SRT output calls it */
		OBSDataAutoRelease s = obs_data_create();
		obs_data_set_string(s, "proto", "srt");
		obs_data_set_string(s, "mode", "listener");
		obs_data_set_int(s, "port", 19500);
		obs_data_set_int(s, "latency", 120);
		obs_data_set_string(s, "passphrase", "demo-srt-passphrase");
		obs_data_set_string(s, "streamid", "studio");
		inputs_->AddDemoInput("srt", TR("Demo", "SRT · studio B"), "myobs_net", s, true);
		const int index = switcher_->InputCount() - 1;
		const bool srtOn = myobs::Commands().Run("srt/start", {"demo-srt"});
		check(srtOn, "command «srt/start» starts the SRT output");
		obs_source_t *in = switcher_->InputSource(index);
		WaitFor([in]() {
			const QJsonObject o = outputsui::NetStats(in);
			return o["state"].toString() == "live" && o["frames"].toInt() > 60;
		}, [=, this]() {
			const QJsonObject o = outputsui::NetStats(in);
			blog(LOG_INFO, "demo SRT input: %s", outputsui::NetDetail(o).toUtf8().constData());
			check(o["state"].toString() == "live" && o["frames"].toInt() > 60 && o["audio_frames"].toInt() > 30,
			      "SRT input receives the program from the SRT output (picture and sound)");
			inputs_->SelectTab("0");
			inputs_->ScrollToInput(index);
			QTimer::singleShot(1000, this, [=, this]() { /* the tile's numbers refreshed (twice a second) */
				QApplication::processEvents();
				RefreshSwitch();
				auto targets = inputs_->ThumbTargets();
				const size_t thumbs = targets.size();
				targets.push_back({preview_, PreviewPicture()});
				demo::Shot(this, targets, true, program_, thumbs).save(dir + "/40_srt_input.png");
				blog(LOG_INFO, "demo screenshot 40_srt_input.png");
				{
					appsettings::SettingsDialog d(this, hooks_, hotkeys_);
					d.ShowOutputs();
					d.resize(780, 760);
					d.show();
					demoui::Wait(900); /* the page's state refresh (twice a second) */
					d.grab().save(dir + "/41_outputs.png");
					blog(LOG_INFO, "demo screenshot 41_outputs.png");
					check(d.Outputs() && d.Outputs()->NdiCardCount() == 3, "«NDI / SRT outputs» page lists the three NDI outputs");
					check(d.Outputs() && d.Outputs()->SrtCardCount() == 2, "«NDI / SRT outputs» page lists the two SRT outputs (program, Preview)");
					const std::vector<appstreams::PlatformCfg> platforms = appstreams::LoadPlatforms();
					check(std::none_of(platforms.begin(), platforms.end(), [](const appstreams::PlatformCfg &p) { return p.IsSrt(); }),
					      "«Stream» has no SRT platform (SRT outputs are in «NDI / SRT outputs»)");
					/* the page scrolled to the SRT cards: their fields, examples and the receiver's address */
					if (auto *card = d.findChild<QFrame *>("srtCard"))
						for (QScrollArea *area : d.findChildren<QScrollArea *>())
							if (area->isVisible() && area->widget() && area->widget()->isAncestorOf(card))
								area->ensureWidgetVisible(card, 0, 0);
					QApplication::processEvents();
					d.grab().save(dir + "/41b_outputs_srt.png");
					blog(LOG_INFO, "demo screenshot 41b_outputs_srt.png");
					const QStringList cut = CutLabels(&d);
					check(cut.isEmpty(), "«NDI / SRT outputs»: no label cut" + (cut.isEmpty() ? QString() : ": " + cut.mid(0, 4).join("; ")));
					d.close();
				}
				ShowAnalytics();
				QTimer::singleShot(1000, this, [=, this]() {
					if (analytics_) {
						/* the «Outputs» part of the table in sight (streams, SRT, NDI) */
						analytics_->ShowOutputsTab();
						if (auto *table = analytics_->OutputsTable()) {
							const QList<QTableWidgetItem *> hits = table->findItems("SRT", Qt::MatchContains);
							if (!hits.isEmpty())
								table->scrollToItem(hits.back(), QAbstractItemView::PositionAtCenter);
						}
						QApplication::processEvents();
						analytics_->grab().save(dir + "/42_analytics_outputs.png");
						const QString text = analytics_->Text();
						blog(LOG_INFO, "demo screenshot 42_analytics_outputs.png");
						check(text.contains("SRT"), "«Analytics» shows the SRT output and the SRT input's numbers");
						analytics_->hide();
					}
					check(myobs::Commands().Run("input/reconnect", {index + 1}), "command «input/reconnect» reaches the SRT input");
					myobs::Commands().Run("srt/stop", {"demo-srt"});
					myobs::Commands().Run("ndi/stop");
					/* «Запуск: вместе с «● Запись»»: the Preview SRT output starts and stops with the recording */
					if (srt_) {
						const bool before = srt_->IsOn("demo-srt-pvw");
						myobs::Commands().Run("record/start");
						for (int i = 0; i < 40 && !srt_->IsOn("demo-srt-pvw"); i++)
							demoui::Wait(100);
						const bool on = srt_->IsOn("demo-srt-pvw");
						check(!before && on, "SRT output «with «● Record»» started with the recording" +
									     (on ? QString() : ": " + srt_->LastError("demo-srt-pvw")));
						myobs::Commands().Run("record/stop");
						for (int i = 0; i < 40 && srt_->IsOn("demo-srt-pvw"); i++)
							demoui::Wait(100);
						check(!srt_->IsOn("demo-srt-pvw"), "SRT output «with «● Record»» stopped with the recording");
					}
					done();
				});
			});
		}, 15000);
	}

	/* Zoom with the test meeting (the mock bridge, no Zoom needed): three participants as inputs (by
	 * name, by name, first free), the return feed, a trigger on «active speaker», chat into a title, the
	 * Zoom window; screenshots 27_zoom_inputs.png, 28_zoom_window.png and checks */
	void DemoZoom(const QString &dir, std::function<void()> done)
	{
		namespace z = myobs::zoom;
		auto check = [](bool ok, const QString &what) {
			blog(ok ? LOG_INFO : LOG_WARNING, "demo check %s: %s", ok ? "OK" : "FAIL", what.toUtf8().constData());
		};
		inputs_->SetDemo(true);
		z::Client::Get().Stop();
		z::Client::Get().Configure(QDir::toNativeSeparators(zoomui::MockBridge()).toStdString(), true);
		z::Client::Get().Start();
		proj::Store().setValue("zoom/meeting", "85012345678");
		proj::Store().setValue("zoom/name", "MyOBS Studio");
		proj::Store().setValue("zoom/returnVideo", (int)myobs::ReturnVideo::Program);
		WaitFor([]() { return z::Client::Get().GetStatus().link == z::Link::Connected; }, [this, dir, done, check]() {
			check(z::Client::Get().GetStatus().backend == "mock", "zoom: the test meeting's bridge connected");
			z::Client::Get().Send(myobs_zoom::Msg("mock").Set("action", "manual"));
			check(myobs::Commands().Run("zoom/join"), "zoom: command «zoom/join» joins the meeting of the project");
			WaitFor([]() { return z::Client::Get().GetStatus().meeting == z::Meeting::InMeeting && z::Client::Get().Participants().size() >= 3; },
				[this, dir, done, check]() {
				const int first = switcher_->InputCount();
				inputs_->AddZoom(QString::fromUtf8("Анна Смирнова"));
				inputs_->AddZoom(QString::fromUtf8("Борис Ким"));
				inputs_->AddZoom();
				const int count = switcher_->InputCount() - first;
				check(count == 3, "zoom: three Zoom inputs added");
				myobs::Commands().Run("zoom/return/audio", {"A"});
				zoomui::ApplyReturn(switcher_.get());
				inputs_->SelectTab("0");
				switcher_->SetPreview(first);
				z::Client::Get().Send(myobs_zoom::Msg("mock").Set("action", "speak").Set("user", 16778240));
				z::Client::Get().Send(myobs_zoom::Msg("mock").Set("action", "hand").Set("user", 16779264).Set("raised", true));
				z::Client::Get().Send(myobs_zoom::Msg("mock").Set("action", "chat").Set("user", 16778240)
							      .Set("text", "Вопрос в эфир: когда второй сезон?"));
				WaitFor([this, first]() {
					for (int i = first; i < first + 3 && i < switcher_->InputCount(); i++)
						if (myobs::ZoomStatus(switcher_->InputSource(i)).frames < 15)
							return false;
					return true;
				}, [this, dir, done, check, first]() {
					QTimer::singleShot(700, this, [this, dir, done, check, first]() {
						inputs_->ScrollToInput(first); /* the Zoom tiles in sight (they come last) */
						QApplication::processEvents();
						inputs_->SyncDisplays(true);
						QApplication::processEvents();
						RefreshSwitch();
						auto targets = inputs_->ThumbTargets();
						const size_t thumbs = targets.size();
						targets.push_back({preview_, PreviewPicture()});
						demo::Shot(this, targets, true, program_, thumbs).save(dir + "/27_zoom_inputs.png");
						blog(LOG_INFO, "demo screenshot 27_zoom_inputs.png");
						const char *names[3] = {"Анна Смирнова", "Борис Ким", "Вика Ли"};
						bool shown = true;
						for (int k = 0; k < 3; k++) {
							const myobs::ZoomInputStatus st = myobs::ZoomStatus(switcher_->InputSource(first + k));
							shown = shown && st.participant == names[k] && st.frames > 0;
						}
						check(shown, "zoom: each input shows its participant (by name, by name, the first free)");
						check(myobs::ZoomStatus(switcher_->InputSource(first + 1)).hand, "zoom: the raised hand shows on the input");
						const z::Status st = z::Client::Get().GetStatus();
						check(myobs::ZoomReturnVideoRunning() && st.returnFrames > 0 && myobs::ZoomReturnAudioWanted(),
						      QString("zoom: the return feed runs (program picture %1 frames, sound from bus A)").arg(st.returnFrames));
						check(!(switcher_->Audio().Routes(switcher_->InputSource(first)) & 0x2u), "zoom: mix-minus — the Zoom inputs left bus A");
						int title = -1; /* the first title (the lower third), not the countdown */
						for (int i = 0; i < switcher_->InputCount() && title < 0; i++)
							if (myobs::IsTitle(switcher_->InputSource(i)))
								title = i;
						if (title < 0) { /* the titles part of the show did not run: a title of its own */
							OBSDataAutoRelease ts = obs_data_create();
							myobs::ApplyTitleTemplate(ts, "lower_modern");
							inputs_->AddDemoInput("title", TR("Demo", "Title · chat"), myobs::kTitleSourceId, ts, false);
							title = switcher_->InputCount() - 1;
						}
						blog(LOG_INFO, "demo zoom: title input %d, %d chat line(s), program %d", title,
						     (int)z::Client::Get().Chat().size(), switcher_->Program());
						check(title >= 0 && myobs::Commands().Run("zoom/chat", {title + 1}), "zoom: the chat message goes into a title");
						/* a trigger: when Вика becomes the active speaker, her input goes to air */
						myobs::TriggerAction air;
						air.kind = myobs::TriggerAction::Kind::GoOnAir;
						air.airTransition = myobs::TriggerAction::AirTransition::Cut;
						switcher_->SetTriggers(first + 2, {myobs::Trigger{myobs::TriggerEvent::ZoomSpeaker, {air}}});
						z::Client::Get().Send(myobs_zoom::Msg("mock").Set("action", "speak").Set("user", 16780288));
						WaitFor([this, first]() { return switcher_->Program() == first + 2; }, [this, dir, done, check, first]() {
							check(switcher_->Program() == first + 2, "zoom: trigger «becomes the active speaker» put the input to air");
							inputs_->SaveState();
							const QJsonArray list = QJsonDocument::fromJson(proj::Store().value("inputs/list").toByteArray()).array();
							bool saved = first + 2 < list.size() && list[first + 2].toObject()["type"].toString() == "zoom" &&
								     list[first + 2].toObject()["settings"].toObject()["participant"].toString() == QString::fromUtf8("Вика Ли");
							check(saved, "project: a Zoom input keeps its participant (the first free one, pinned by name)");
							zoomui::OpenWindow(this);
							QTimer::singleShot(1500, this, [dir, done]() {
								if (zoomui::Window()) {
									zoomui::Window()->Refresh();
									zoomui::Window()->grab().save(dir + "/28_zoom_window.png");
									blog(LOG_INFO, "demo screenshot 28_zoom_window.png");
									zoomui::Window()->close();
								}
								done();
							});
						}, 6000);
					});
				}, 20000);
			}, 15000);
		}, 15000);
	}

	/* tile drag (inputs.hpp MoveInput): an input dragged with the mouse before the first tile - the
	 * insertion line while dragged, the input on air not cut, triggers stay with their inputs, the order in the
	 * project; numbers = positions (vMix): «preview 1» (a hot key) previews the moved input; a click that moves
	 * less than the drag distance stays a click; input/move puts it back */
	void DemoReorder(const QString &dir)
	{
		auto check = [](bool ok, const QString &what) {
			blog(ok ? LOG_INFO : LOG_WARNING, "demo check %s: %s", ok ? "OK" : "FAIL", what.toUtf8().constData());
		};
		inputs_->SelectTab("0");
		QApplication::processEvents();
		const int n = switcher_->InputCount();
		if (n < 3)
			return;
		auto waitFor = [](const std::function<bool()> &done) {
			QElapsedTimer t;
			t.start();
			while (!done() && t.elapsed() < 2000) {
				QApplication::processEvents();
				QThread::msleep(10);
			}
			return done();
		};
		obs_source_t *onAir = switcher_->InputSource(switcher_->Program());
		/* the second tile of the first row (the third if the second is on air), dropped before the first */
		const int from = switcher_->Program() == 1 ? 2 : 1;
		obs_source_t *moved = switcher_->InputSource(from);
		const QString name = QString::fromStdString(switcher_->InputName(from));
		std::map<obs_source_t *, size_t> trig;
		for (int i = 0; i < n; i++)
			trig[switcher_->InputSource(i)] = switcher_->Triggers(i).size();
		QImage during;
		bool marker = false;
		const int at = inputs_->DemoDrag(from, 0, &during, &marker);
		during.save(dir + "/38_tile_drag.png");
		blog(LOG_INFO, "demo screenshot 38_tile_drag.png");
		check(marker, "tile drag: the insertion line and the dragged input's name show while dragging");
		check(at == 0 && switcher_->InputSource(0) == moved,
		      QString("tile drag: input %1 «%2» dropped before tile 1 is number 1 now (got %3)").arg(from + 1).arg(name).arg(at + 1));
		check(switcher_->InputSource(switcher_->Program()) == onAir && !switcher_->Transitioning(), "tile drag: the input on air stays on air (no CUT)");
		bool same = true;
		for (int i = 0; i < n; i++)
			same = same && trig[switcher_->InputSource(i)] == switcher_->Triggers(i).size();
		check(same, "tile drag: every input keeps its triggers");
		inputs_->SaveState();
		const QJsonArray list = QJsonDocument::fromJson(proj::Store().value("inputs/list").toByteArray()).array();
		check(list.size() == n && list[0].toObject()["name"].toString() == name, "tile drag: the new order is in the project");
		myobs::Commands().RunLine("preview 3"); /* away from it first (the press put it in Preview) */
		waitFor([&]() { return switcher_->Preview() == 2; });
		myobs::Commands().RunLine("preview 1");
		check(waitFor([&]() { return switcher_->InputSource(switcher_->Preview()) == moved; }),
		      "numbers = positions (like vMix): «preview 1» of a hot key previews the moved input");
		QApplication::processEvents();
		RefreshSwitch();
		auto targets = inputs_->ThumbTargets();
		const size_t thumbs = targets.size();
		targets.push_back({preview_, PreviewPicture()});
		demo::Shot(this, targets, true, program_, thumbs).save(dir + "/38b_tile_dragged_main.png");
		blog(LOG_INFO, "demo screenshot 38b_tile_dragged_main.png");
		const bool click = inputs_->DemoClick(2);
		check(click && switcher_->InputSource(0) == moved && waitFor([&]() { return switcher_->Preview() == 2; }),
		      "tile drag: a click that moves 3 px stays a click (Preview, no move)");
		check(myobs::Commands().RunLine(QString("input/move 1 %1").arg(from + 1).toStdString()) && switcher_->InputSource(from) == moved &&
			      switcher_->InputSource(switcher_->Program()) == onAir,
		      "command input/move puts the input back to its place");
	}

	void DemoChecks()
	{
		auto check = [](bool ok, const QString &what) {
			blog(ok ? LOG_INFO : LOG_WARNING, "demo check %s: %s", ok ? "OK" : "FAIL", what.toUtf8().constData());
		};
		inputs_->SaveState();
		proj::Store().Save();
		myobs::ProjectData saved;
		QString err;
		const bool read = proj::Model::Read(proj::Store().Path(), saved, &err);
		check(read, "project file read back: " + proj::Store().Path() + " " + err);
		QFile f(proj::Store().Path());
		const QByteArray text = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
		const QJsonArray list = QJsonDocument::fromJson(QByteArray::fromStdString(saved.Get("inputs/list"))).array();
		check(list.size() == switcher_->InputCount(),
		      QString("project: every input (%1 of %2)").arg(list.size()).arg(switcher_->InputCount()));
		bool triggers = false, routes = true;
		for (const auto &v : list) {
			const QJsonObject o = v.toObject();
			if (o["name"].toString() == TR("Demo", "Placeholder") && !o["triggers"].toArray().isEmpty())
				triggers = true;
			if (!o.contains("routes") || !o.contains("volume") || !o.contains("automix") || !o.contains("settings"))
				routes = false;
		}
		check(triggers, "project: triggers of an input");
		check(routes, "project: sound of every input (fader, buses, automix, settings)");
		check(QJsonDocument::fromJson(QByteArray::fromStdString(saved.Get("inputs/tabs"))).array().size() == 2,
		      "project: input tabs");
		check(saved.Has("switcher/fadeMs"), "project: switcher (FADE length)");
		check(saved.Has("video/width") || saved.Has("video/fps"), "project: video format");
		bool overlays = false, mixer = false, stream = false;
		for (const auto &[k, v] : saved.values) {
			overlays = overlays || k.rfind("overlays/", 0) == 0;
			mixer = mixer || k.rfind("mixer/", 0) == 0;
			stream = stream || k.rfind("stream/", 0) == 0;
		}
		check(overlays, "project: overlay channels");
		check(mixer, "project: mixer");
		check(stream && text.contains("demo-telegram"), "project: stream platforms");
		check(!text.contains("1234567890:demo-key") && !text.contains("abcd-efgh-ijkl-mnop") && !text.contains("streamKeys"),
		      "project: no stream key in the file");
		QStringList missing;
		for (const myobs::CommandDef &d : myobs::CommandCatalog())
			if (!myobs::Commands().Has(d.name))
				missing << QString::fromStdString(d.name);
		check(missing.isEmpty(), "every command connected" + (missing.isEmpty() ? QString() : ": missing " + missing.join(", ")));
		{ /* hot keys: the bindings (migrated from the keys of before) all name connected commands */
			const std::vector<hotkeys::Binding> keys = hotkeys::Load();
			QStringList bad;
			for (const hotkeys::Binding &b : keys) {
				std::string name;
				myobs::CommandArgs args;
				if (!myobs::CommandBus::Parse(b.line.toStdString(), name, args) || !myobs::FindCommandDef(name) || !myobs::Commands().Has(name))
					bad << b.line;
			}
			check(keys.size() >= 20 && bad.isEmpty(), QString("hot keys: %1 bindings, every one a connected command%2")
								     .arg(keys.size())
								     .arg(bad.isEmpty() ? QString() : ": not " + bad.join(", ")));
			check(hotkeys::KeyFor("fade") == QKeySequence(Qt::Key_Return) && hotkeys::KeyFor("program 3") == QKeySequence(Qt::CTRL | Qt::Key_3),
			      "hot keys: the default keys of before (Enter = FADE, Ctrl+3 = input 3 to air)");
			check(hotkeys::KeyFor("clip/jog toggle") == QKeySequence(Qt::Key_Space) && hotkeys::KeyFor("cut") == QKeySequence(Qt::CTRL | Qt::Key_Space),
			      "hot keys 0.12: Space = play / pause of the Preview clip, Ctrl+Space = CUT");
		}
		{ /* «Переход по умолчанию»: the command sets it, the project keeps it */
			const myobs::Switcher::TakeSpec before = switcher_->DefaultTake();
			const bool ran = myobs::Commands().RunLine("transition/default merge 900");
			const myobs::Switcher::TakeSpec now = switcher_->DefaultTake();
			check(ran && now.kind == myobs::Switcher::TakeKind::Merge && now.ms == 900 &&
				      proj::Store().value("switcher/takeKind").toString() == "merge" && proj::Store().value("switcher/takeMs").toInt() == 900,
			      "default transition: set by the command, kept in the project");
			takeui::SaveDefault(switcher_.get(), before);
		}
		{ /* «Мультивью-пульт» MIDI presets: every control a connected command (preview / program / tbar / take / default) */
			QStringList bad;
			int n = 0;
			for (const midiapp::Preset &p : midiapp::Presets()) {
				if (!p.id.endsWith("-mv"))
					continue;
				for (const midiapp::Binding &b : p.make()) {
					std::string name;
					myobs::CommandArgs args;
					n++;
					if (!myobs::CommandBus::Parse(b.line, name, args) || !myobs::FindCommandDef(name) || !myobs::Commands().Has(name))
						bad << QString::fromStdString(b.line);
				}
			}
			check(n >= 30 && bad.isEmpty(), QString("multiview desk MIDI presets: %1 bindings, every one a connected command%2")
								.arg(n)
								.arg(bad.isEmpty() ? QString() : ": not " + bad.join(", ")));
		}
		check(!inputs_->RecordingSaving(), "no recording file left unfinished");
		DemoHotkeyFocus(check);
	}

	/* the sound processing windows: every setting in sight, no text cut, every knob with its number */
	static void DemoFxCheck(QDialog *d, const QString &name, const QString &tag)
	{
		auto check = [](bool ok, const QString &what) {
			blog(ok ? LOG_INFO : LOG_WARNING, "demo check %s: %s", ok ? "OK" : "FAIL", what.toUtf8().constData());
		};
		const QStringList bad = dialogfit::Problems(d), cut = demoui::CutTexts(d);
		check(bad.isEmpty(), QString("window «%1» at %2 opens with every setting in sight%3").arg(name, tag, bad.isEmpty() ? QString() : ": " + bad.mid(0, 6).join("; ")));
		check(cut.isEmpty(), QString("window «%1» at %2: no text cut%3").arg(name, tag, cut.isEmpty() ? QString() : ": " + cut.mid(0, 6).join("; ")));
		QStringList narrow;
		for (QLineEdit *e : d->findChildren<QLineEdit *>("knobValue"))
			if (e->isVisibleTo(d) && e->fontMetrics().horizontalAdvance(e->text()) > e->contentsRect().width() - 4)
				narrow << e->text();
		check(narrow.isEmpty(), QString("window «%1» at %2: every knob's number fits its field%3").arg(name, tag, narrow.isEmpty() ? QString() : ": " + narrow.join(", ")));
		const int knobs = (int)d->findChildren<QLineEdit *>("knobValue").size();
		check(knobs >= 14, QString("window «%1» at %2: settings as knobs / sliders (%3)").arg(name, tag).arg(knobs));
	}

	/* --demo-screenshots <folder> --demo-dpi: the interface at the scale of this start (CI sets
	 * QT_SCALE_FACTOR 1.25 / 1.5): a screenshot as Qt draws it and one as Windows really shows it
	 * (monitors' DirectX content included), the monitors' native windows against their frames, and
	 * clicks at the corners of every switching button (demo_ui.hpp). Files dpi<percent>_*.png. */
	void RunDemoDpi(const QString &dir)
	{
		const qreal dpr = windowHandle() ? windowHandle()->devicePixelRatio() : devicePixelRatioF();
		const QString tag = QString("dpi%1").arg((int)std::lround(dpr * 100));
		auto check = [](bool ok, const QString &what) {
			blog(ok ? LOG_INFO : LOG_WARNING, "demo check %s: %s", ok ? "OK" : "FAIL", what.toUtf8().constData());
		};
		QTimer::singleShot(2000, this, [this]() {
			switcher_->SetPreview(1);
			ShowMixer(true);
			mixer_->SetPinned(true); /* stays open while the tiles are clicked */
		});
		QTimer::singleShot(3500, this, [this, dir, tag, check, dpr]() {
			QApplication::processEvents();
			RefreshSwitch();
			preview_->Sync(true);
			program_->Sync(true);
			auto targets = inputs_->ThumbTargets();
			const size_t thumbs = targets.size();
			targets.push_back({preview_, PreviewPicture()});
			demo::Shot(this, targets, true, program_, thumbs).save(dir + "/" + tag + "_work.png");
			demoui::Wait(300);
			const QImage real = demoui::RealShot(this);
			if (!real.isNull())
				real.save(dir + "/" + tag + "_real.png");
			blog(LOG_INFO, "demo screenshot %s_work.png, %s_real.png (%s), window %dx%d logical, scale %.2f", tag.toUtf8().constData(),
			     tag.toUtf8().constData(), real.isNull() ? "not possible here" : "made", width(), height(), dpr);
			demoui::NativeReport({{"PREVIEW", preview_}, {"PROGRAM", program_}}, check);
			/* the switching buttons: CUT, FADE, MERGE; on the tiles overlays 1-4, buses, AFV, MUTE; in the
			 * mixer every on/off button of a strip */
			std::vector<std::pair<QString, QAbstractButton *>> buttons;
			for (QAbstractButton *b : findChildren<QAbstractButton *>()) {
				const QString n = b->objectName();
				bool take = n == "cut" || n == "fade" || n == "merge" || n == "tileOv" || n == "cube" || n == "afv" || n == "tileMute";
				if (!take && b->isCheckable())
					for (QWidget *p = b->parentWidget(); p && p != this; p = p->parentWidget())
						if (p->objectName() == "chStrip" || p->objectName() == "busStrip") {
							take = true;
							break;
						}
				if (take)
					buttons.push_back({(n.isEmpty() ? QString("button") : n) + " «" + b->text() + "»", b});
			}
			demoui::CornerClicks(this, buttons, check);
			DemoDialogs(dir);
			DemoScreenStrip(dir, tag, check);
			DemoScreenPlacement(check);
			DemoMixerWindow(dir, tag, check);
			const QImage after = demoui::RealShot(this);
			if (!after.isNull())
				after.save(dir + "/" + tag + "_real_after_clicks.png");
			/* «Аудио настройки» and «Обработка» at this scale (knobs, the EQ's handles): <tag>_36_audio_fx.png ... */
			audiodlg::DemoShots(
				switcher_.get(), dir, this, tag + "_", [tag](QDialog *d, const QString &name) { DemoFxCheck(d, name, tag); },
				[this, tag]() {
					blog(LOG_INFO, "demo screenshot %s done", tag.toUtf8().constData());
					QTimer::singleShot(300, this, []() { QApplication::quit(); });
				},
				1500);
		});
		QTimer::singleShot(60000, this, []() { QApplication::quit(); });
	}

	/* --demo-screenshots <folder> --demo-size <name>:<w>x<h> (with QT_SCALE_FACTOR): the main window as it fills a
	 * monitor - 1920x1080 / 1920x1200 at 100 and 125 %, 4K at 150 % (the operator's) - with the mixer pinned;
	 * main_<name>.png and the check that no button or label is cut and nothing sticks out of the window */
	void RunDemoSize(const QString &dir, const QString &name)
	{
		QTimer::singleShot(1500, this, [this]() {
			switcher_->SetPreview(1);
			ShowMixer(true);
			mixer_->SetPinned(true);
		});
		QTimer::singleShot(3500, this, [this, dir, name]() {
			QApplication::processEvents();
			RefreshSwitch();
			Tick();
			QApplication::processEvents();
			auto targets = inputs_->ThumbTargets();
			const size_t thumbs = targets.size();
			targets.push_back({preview_, PreviewPicture()});
			demo::Shot(this, targets, true, program_, thumbs).save(dir + "/main_" + name + ".png");
			auto check = [name](bool ok, const QString &what) {
				blog(ok ? LOG_INFO : LOG_WARNING, "demo check %s: main %s: %s", ok ? "OK" : "FAIL", name.toUtf8().constData(),
				     what.toUtf8().constData());
			};
			DemoLayoutCheck(check);
			const QStringList cut = demoui::CutTexts(this);
			for (const QString &c : cut)
				blog(LOG_WARNING, "demo main_%s: %s", name.toUtf8().constData(), c.toUtf8().constData());
			blog(cut.isEmpty() ? LOG_INFO : LOG_WARNING, "demo check %s: main window %s (%dx%d logical): no button or label cut, nothing outside the window%s",
			     cut.isEmpty() ? "OK" : "FAIL", name.toUtf8().constData(), width(), height(),
			     cut.isEmpty() ? "" : QString(" (%1 found)").arg(cut.size()).toUtf8().constData());
			blog(LOG_INFO, "demo screenshot main_%s.png done", name.toUtf8().constData());
			if (name == "1920x1080_100") { /* the controls of the new layout, once: menus, windows, cubes, states */
				DemoLiveArrow(dir, name, check);
				DemoOverlayCubes(dir, name, check);
				DemoCornerStates(dir, name, check);
				DemoAddMenu(dir, name, check);
			}
			QTimer::singleShot(200, this, []() { QApplication::quit(); });
		});
		/* the run with the controls' checks takes longer (CI waits 90 s) */
		QTimer::singleShot(name == "1920x1080_100" ? 85000 : 45000, this, []() { QApplication::quit(); });
	}

	/* the layout of the main window (docs LAYOUT 2026-12-05): the strip at the bottom in its order and pushed
	 * right, «+ Источники» on its left, the cubes at the right end of the switching row, «● Запись» «● Эфир ▾»
	 * over the right corner of PROGRAM, the load line in ONE line with its whole text */
	void DemoLayoutCheck(const std::function<void(bool, const QString &)> &check)
	{
		QApplication::processEvents();
		auto rectIn = [this](QWidget *w) { return QRect(w->mapTo(this, QPoint(0, 0)), w->size()); };
		/* the strip: Аналитика, Мультивью, Экраны ▴, Слои, Цвет, Микшер from left to right, the last at the right edge */
		std::vector<QWidget *> order = {findChild<QPushButton *>("analyticsBtn"), findChild<QPushButton *>("multiviewBtn"),
						 inputs_->ScreenStrip() ? inputs_->ScreenStrip()->Button() : nullptr, inputs_->LayersButton(),
						 inputs_->ColorButton(), inputs_->MixerButton()};
		bool inOrder = true, oneRow = true;
		QStringList where;
		for (size_t i = 0; i < order.size(); i++) {
			if (!order[i] || !order[i]->isVisibleTo(this)) {
				inOrder = false;
				where << "missing";
				continue;
			}
			const QRect r = rectIn(order[i]);
			where << QString("%1@%2").arg(qobject_cast<QPushButton *>(order[i]) ? qobject_cast<QPushButton *>(order[i])->text() : QString("?")).arg(r.x());
			if (i > 0 && order[i - 1] && rectIn(order[i - 1]).right() >= r.left())
				inOrder = false;
			if (i > 0 && order[i - 1] && std::abs(rectIn(order[i - 1]).center().y() - r.center().y()) > 2)
				oneRow = false;
		}
		const QRect bar = rectIn(bottomBar_);
		const QRect last = order.back() ? rectIn(order.back()) : QRect();
		const QRect add = rectIn(inputs_->AddSourcesButton());
		check(inOrder && oneRow, "the strip at the bottom: Analytics, Multiview, Screens ▴, Layers, Colour, Mixer in this order, one row (" + where.join(", ") + ")");
		check(std::abs(last.right() - (bar.right() - 6)) <= 2, QString("the strip at the bottom: pushed to the right edge (Mixer ends at %1, the strip at %2)")
										 .arg(last.right()).arg(bar.right()));
		check(add.left() <= bar.left() + 8 && add.right() < rectIn(order.front()).left(),
		      QString("the strip at the bottom: «+ Sources ▴» on its left (%1..%2)").arg(add.left()).arg(add.right()));
		check(bar.width() >= width() - 20, QString("the strip at the bottom: the whole width of the window (%1 of %2)").arg(bar.width()).arg(width()));
		/* the cubes 1-4 at the right end of their row */
		QWidget *cubes = inputs_->Overlays();
		const QRect c = rectIn(cubes), row = rectIn(cubes->parentWidget());
		check(std::abs(c.right() - row.right()) <= 2, QString("overlay cubes: at the right end of the switching row (%1 of %2)").arg(c.right()).arg(row.right()));
		/* «● Запись» «● Эфир ▾» over the right corner of PROGRAM */
		const QRect corner = rectIn(programCorner_), frame = rectIn(program_->parentWidget());
		check(std::abs(corner.right() - frame.right()) <= 2 && corner.bottom() <= frame.top() + 1,
		      QString("«● Record» «● Live ▾»: over the right corner of PROGRAM (corner %1,%2 %3x%4, frame %5,%6 %7x%8)")
			      .arg(corner.x()).arg(corner.y()).arg(corner.width()).arg(corner.height())
			      .arg(frame.x()).arg(frame.y()).arg(frame.width()).arg(frame.height()));
		/* the load line: one line, the whole text in it */
		const QFontMetrics fm(load_->font());
		const int textW = fm.horizontalAdvance(load_->text());
		check(loadFits_ && textW <= load_->contentsRect().width() && load_->height() < fm.lineSpacing() * 2 && !load_->text().contains('\n'),
		      QString("load line: one line, the text whole (%1 px of %2 px, %3 px font, %4 px high)")
			      .arg(textW).arg(load_->contentsRect().width()).arg(load_->font().pixelSize()).arg(load_->height()));
		check(rectIn(load_).bottom() >= height() - 12, "load line: at the very bottom of the window");
	}

	/* «● Эфир ▾»: the arrow opens the platforms window */
	void DemoLiveArrow(const QString &dir, const QString &name, const std::function<void(bool, const QString &)> &check)
	{
		appstreams::StreamControl *st = inputs_->Streams();
		st->PanelButton()->click();
		demoui::Wait(400);
		QDialog *w = st->Window();
		check(w && w->isVisible(), "«● Live ▾»: the arrow opens the platforms window");
		if (w) {
			w->grab().save(dir + "/main_" + name + "_live_platforms.png");
			w->close();
		}
		demoui::Wait(100);
	}

	/* the cubes 1-4: a click shows its channel, again takes it off; the cube lit, the tile's number in its colour */
	void DemoOverlayCubes(const QString &dir, const QString &name, const std::function<void(bool, const QString &)> &check)
	{
		overlaysui::OverlayBar *bar = inputs_->Overlays();
		int input = -1;
		for (int i = 0; i < switcher_->InputCount() && input < 0; i++)
			if (i != switcher_->Program() && i != switcher_->Preview())
				input = i;
		if (input < 0) {
			check(false, "overlay cubes: an input to put into the channels");
			return;
		}
		for (int ch = 0; ch < myobs::kOverlayChannels; ch++)
			myobs::Commands().Run("overlay", {ch + 1, "input", input + 1});
		demoui::Wait(300); /* the engine takes the contents on its next ticks */
		bar->Refresh();
		QApplication::processEvents();
		/* each cube in ITS OWN colour (overlaysui::ChannelStyle in the window's style sheet; it was lost once
		 * in a rebase and all four came out plain grey) and none in the plain button grey */
		{
			QStringList shown;
			std::vector<QRgb> colours;
			for (int ch = 0; ch < myobs::kOverlayChannels; ch++) {
				QPushButton *b = bar->Button(ch);
				const QImage img = b->grab().toImage();
				const QRgb c = img.isNull() ? 0u : img.pixel(img.width() / 2, img.height() / 2);
				colours.push_back(c);
				shown << QString("%1 #%2").arg(ch + 1).arg(c & 0xffffffu, 6, 16, QChar('0'));
			}
			bool allDifferent = true, allColoured = true;
			const QRgb plain = QColor("#22252a").rgb(); /* the style sheet's ordinary QPushButton */
			for (size_t i = 0; i < colours.size(); i++) {
				if (qRed(colours[i]) == qGreen(colours[i]) && qGreen(colours[i]) == qBlue(colours[i]))
					allColoured = false; /* a grey cube: no channel colour at all */
				if (colours[i] == plain)
					allColoured = false;
				for (size_t k = i + 1; k < colours.size(); k++)
					if (colours[i] == colours[k])
						allDifferent = false;
			}
			check(allDifferent && allColoured, "overlay cubes: all four in their own colour (" + shown.join(", ") + ")");
		}
		for (int ch = 0; ch < myobs::kOverlayChannels; ch++) {
			QPushButton *b = bar->Button(ch);
			if (switcher_->OverlayInput(ch) != input) { /* an empty channel's click opens a menu: never here */
				check(false, QString("overlay cube %1: the channel holds the input").arg(ch + 1));
				continue;
			}
			b->click();
			demoui::Wait(900);
			bar->Refresh();
			const bool on = switcher_->OverlayOnAir(ch) && b->property("onair").toBool();
			bool others = true;
			for (int k = 0; k < myobs::kOverlayChannels; k++)
				if (k != ch && switcher_->OverlayOnAir(k))
					others = false;
			if (ch == 2) { /* a picture of a lit cube (3, yellow) with the row and the tiles */
				bar->grab().save(dir + "/main_" + name + "_cubes.png");
				auto targets = inputs_->ThumbTargets();
				const size_t thumbs = targets.size();
				targets.push_back({preview_, PreviewPicture()});
				demo::Shot(this, targets, true, program_, thumbs).save(dir + "/main_" + name + "_overlay3.png");
			}
			b->click();
			demoui::Wait(900);
			bar->Refresh();
			const bool off = !switcher_->OverlayOnAir(ch) && !b->property("onair").toBool();
			check(on && others && off, QString("overlay cube %1: click shows channel %1 only (lit), again takes it off").arg(ch + 1));
		}
		/* right click (vMix): channel 2 in PREVIEW only - the cube yellow, PREVIEW shows it, the program not */
		if (switcher_->OverlayInput(1) == input) {
			QPushButton *b = bar->Button(1);
			emit b->customContextMenuRequested(QPoint(4, 4));
			demoui::Wait(400);
			bar->Refresh();
			RefreshSwitch();
			check(switcher_->OverlayPreviewInput(1) == input && !switcher_->OverlayOnAir(1) && b->property("preview").toBool() &&
				      !b->property("onair").toBool(),
			      "overlay cube 2: right click shows it in PREVIEW only (yellow), not on air");
			check(shownScene_ == switcher_->PreviewView(), "overlay preview: the PREVIEW monitor shows the previewed overlay");
			bar->grab().save(dir + "/main_" + name + "_cube_preview.png");
			auto targets = inputs_->ThumbTargets();
			const size_t thumbs = targets.size();
			targets.push_back({preview_, PreviewPicture()});
			demo::Shot(this, targets, true, program_, thumbs).save(dir + "/main_" + name + "_overlay_preview.png");
			blog(LOG_INFO, "demo screenshot main_%s_overlay_preview.png, main_%s_cube_preview.png", name.toUtf8().constData(), name.toUtf8().constData());
			/* a CUT and a FADE of the program leave the previewed overlay where it is (the operator asked for
			 * it, 05.12): only a click on the cube takes it on air */
			myobs::Commands().Run("cut");
			demoui::Wait(700);
			bar->Refresh();
			check(switcher_->OverlayPreviewInput(1) == input && !switcher_->OverlayOnAir(1),
			      "overlay cube 2: a CUT leaves the previewed overlay in PREVIEW, never on air");
			myobs::Commands().Run("fade", {200});
			demoui::Wait(900);
			bar->Refresh();
			check(switcher_->OverlayPreviewInput(1) == input && !switcher_->OverlayOnAir(1),
			      "overlay cube 2: a FADE leaves it in PREVIEW too");
			b->click(); /* left click: on air, out of PREVIEW */
			demoui::Wait(900);
			bar->Refresh();
			check(switcher_->OverlayOnAir(1) && switcher_->OverlayPreviewInput(1) < 0 && b->property("onair").toBool() && !b->property("preview").toBool(),
			      "overlay cube 2: a left click takes the previewed overlay on air and out of PREVIEW");
			b->click();
			demoui::Wait(900);
		}
	}

	/* «● Запись» and «● Эфир ▾» off (grey) and running (the colours of CUT, the time small) */
	void DemoCornerStates(const QString &dir, const QString &name, const std::function<void(bool, const QString &)> &check)
	{
		QApplication::processEvents();
		appstreams::StateButton *rec = inputs_->RecordButton();
		check(rec->State().isEmpty() && inputs_->Streams()->LiveButton()->State().isEmpty(), "«● Record» «● Live»: grey while off");
		programCorner_->grab().save(dir + "/main_" + name + "_rec_live_off.png");
		myobs::Commands().Run("record/start");
		demoui::Wait(1600);
		inputs_->Refresh();
		/* the live state as the window draws it while every platform is live (no platform on CI) */
		inputs_->Streams()->LiveButton()->SetState("on", appstreams::Hms(5));
		inputs_->Streams()->PanelButton()->setStyleSheet("QPushButton#liveArrow { padding: 5px 6px; border-left: none; background: #5a1714; border-color: #e0312b; color: #d8dade; }");
		/* the grab must show the running corner as it is laid out, not as it was before the time appeared */
		if (QLayout *l = inputs_->Streams()->LiveGroup()->layout())
			l->activate();
		if (QLayout *l = programCorner_->layout())
			l->activate();
		programCorner_->adjustSize();
		holders_[1]->Relayout();
		QApplication::processEvents();
		check(rec->State() == "on" && !rec->Small().isEmpty(), QString("«● Record»: recording - red and its time «%1»").arg(rec->Small()));
		check(rec->text() == TR("Inputs", "● Record"), "«● Record»: one word while recording");
		programCorner_->grab().save(dir + "/main_" + name + "_rec_live_on.png");
		blog(LOG_INFO, "demo screenshot main_%s_rec_live_off.png, main_%s_rec_live_on.png", name.toUtf8().constData(), name.toUtf8().constData());
		myobs::Commands().Run("record/stop");
		inputs_->Streams()->LiveButton()->SetState("", QString());
		inputs_->Streams()->PanelButton()->setStyleSheet("QPushButton#liveArrow { padding: 5px 6px; border-left: none; }");
		demoui::Wait(300);
	}

	/* «+ Источники ▴»: one compact column upwards; every item adds an input of its own type (dialogs accepted,
	 * files given), each taken away again */
	void DemoAddMenu(const QString &dir, const QString &name, const std::function<void(bool, const QString &)> &check)
	{
		QPushButton *button = inputs_->AddSourcesButton();
		button->click();
		demoui::Wait(400);
		auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
		if (!menu) /* a popup of a window that is drawn, not mapped: the open menu itself */
			for (QWidget *w : QApplication::topLevelWidgets())
				if (w->isVisible() && w->objectName() == "addSourcesMenu")
					menu = qobject_cast<QMenu *>(w);
		check(menu != nullptr, "«+ Sources ▴» opens a menu");
		if (!menu)
			return;
		QStringList types;
		int x0 = -1;
		bool oneColumn = true;
		for (QAction *a : menu->actions()) {
			if (a->isSeparator())
				continue;
			types << a->data().toString();
			const QRect r = menu->actionGeometry(a);
			if (x0 < 0)
				x0 = r.x();
			oneColumn = oneColumn && r.x() == x0;
		}
		QStringList expected = {"blank", "studio", "clip", "image", "pdf", "color", "camera", "decklink", "ndi", "srt", "url", "call", "browser", "screen", "window", "title", "timer", "audio", "mic"};
		if (obs_source_get_display_name("game_capture"))
			expected.insert(expected.indexOf("window") + 1, "game");
		if (zoomui::BridgeAvailable()) /* a build with the Zoom bridge: «Zoom» after «Call» */
			expected.insert(expected.indexOf("call") + 1, "zoom");
		check(types == expected, QString("«+ Sources ▴»: %1 items in order (%2)").arg(expected.size()).arg(types.join(", ")));
		check(oneColumn, "«+ Sources ▴»: one column");
		const int buttonTop = button->mapToGlobal(QPoint(0, 0)).y();
		check(menu->geometry().bottom() <= buttonTop + 1 || menu->geometry().top() >= buttonTop + button->height() - 1,
		      QString("«+ Sources ▴»: opens up from the button (menu %1..%2, button top %3)").arg(menu->geometry().top()).arg(menu->geometry().bottom()).arg(buttonTop));
		menu->grab().save(dir + "/main_" + name + "_sources_menu.png");
		blog(LOG_INFO, "demo screenshot main_%s_sources_menu.png", name.toUtf8().constData());
		menu->close();
		demoui::Wait(100);
		/* every item: its dialogs accepted (a missing module: its message, no input) */
		const QString picture = dir + "/inputs/demo-add.png";
		{
			QImage img(64, 36, QImage::Format_ARGB32);
			img.fill(QColor("#2f7bea"));
			QDir().mkpath(dir + "/inputs");
			img.save(picture);
		}
		const QString deck = DemoPdf(dir + "/inputs/demo-deck.pdf");
		inputs_->demoFiles = [dir, picture, deck](const QString &type) {
			return type == "image" ? QStringList{picture}
			       : type == "pdf" ? QStringList{deck}
					       : QStringList{dir + "/inputs/demo-add-missing." + (type == "clip" ? "mp4" : "wav")};
		};
		QStringList messages;
		QTimer closer;
		closer.setInterval(150);
		connect(&closer, &QTimer::timeout, this, [&messages]() {
			QWidget *m = QApplication::activeModalWidget();
			if (auto *box = qobject_cast<QMessageBox *>(m)) {
				messages << box->text();
				box->done(QMessageBox::Ok);
			} else if (auto *d = qobject_cast<QDialog *>(m)) {
				d->accept();
			}
		});
		closer.start();
		for (const QString &type : expected) {
			std::unique_ptr<QMenu> fresh(inputs_->BuildAddMenu(this));
			QAction *item = nullptr;
			for (QAction *a : fresh->actions())
				if (a->data().toString() == type)
					item = a;
			if (!item) {
				check(false, "«+ Sources ▴»: item " + type);
				continue;
			}
			const int before = switcher_->InputCount();
			messages.clear();
			item->trigger();
			demoui::Wait(200);
			const int after = switcher_->InputCount();
			const bool added = after == before + 1 && inputs_->InputType(after - 1) == type;
			const bool absent = !added && after == before && !messages.isEmpty(); /* the module is not on this computer */
			check(added || absent, QString("«+ Sources ▴» → «%1» adds an input of type %2 (%3)")
						       .arg(item->text(), type, added ? QString("added: %1").arg(QString::fromStdString(switcher_->InputName(after - 1)))
										: absent ? "not on this computer: " + messages.join(" ").left(120)
											 : QString("inputs %1 -> %2, type %3").arg(before).arg(after).arg(inputs_->InputType(after - 1))));
			if (added && type == "blank")
				DemoBlankCheck(after - 1, dir, name, check);
			if (added && type == "pdf")
				DemoPdfCheck(after - 1, dir, name, check);
			if (after > before)
				inputs_->DemoRemove(after - 1);
			demoui::Wait(100);
		}
		closer.stop();
		inputs_->demoFiles = nullptr;
	}

	/* a three-page «presentation» for the PDF input, written by hand (the engine's Qt has no PDF writer): a white
	 * 16:9 page, a coloured band, «MyOBS · PDF  N / 3» in Helvetica (a standard PDF font, nothing embedded) */
	static QString DemoPdf(const QString &path)
	{
		QDir().mkpath(QFileInfo(path).absolutePath());
		const char *bands[3] = {"0.18 0.48 0.92", "0.19 0.69 0.35", "0.88 0.63 0.13"};
		std::vector<std::string> objs;
		std::string kids;
		for (int i = 0; i < 3; i++)
			kids += std::to_string(4 + i * 2) + " 0 R ";
		objs.push_back("<< /Type /Catalog /Pages 2 0 R >>");
		objs.push_back("<< /Type /Pages /Kids [" + kids + "] /Count 3 >>");
		objs.push_back("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold >>");
		for (int i = 0; i < 3; i++) {
			const std::string c = std::string("1 1 1 rg 0 0 960 540 re f ") + bands[i] + " rg 0 432 960 108 re f " +
					      "0.1 0.1 0.1 rg BT /F1 72 Tf 80 300 Td (MyOBS  PDF) Tj 0 -100 Td (" + std::to_string(i + 1) + " / 3) Tj ET";
			objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 960 540] /Resources << /Font << /F1 3 0 R >> >> /Contents " +
				       std::to_string(5 + i * 2) + " 0 R >>");
			objs.push_back("<< /Length " + std::to_string(c.size()) + " >>\nstream\n" + c + "\nendstream");
		}
		std::string pdf = "%PDF-1.4\n";
		std::vector<size_t> at;
		for (size_t i = 0; i < objs.size(); i++) {
			at.push_back(pdf.size());
			pdf += std::to_string(i + 1) + " 0 obj\n" + objs[i] + "\nendobj\n";
		}
		const size_t xref = pdf.size();
		pdf += "xref\n0 " + std::to_string(objs.size() + 1) + "\n0000000000 65535 f \n";
		for (size_t o : at)
			pdf += QString("%1 00000 n \n").arg(o, 10, 10, QChar('0')).toStdString();
		pdf += "trailer\n<< /Size " + std::to_string(objs.size() + 1) + " /Root 1 0 R >>\nstartxref\n" + std::to_string(xref) + "\n%%EOF\n";
		QFile f(path);
		if (f.open(QIODevice::WriteOnly))
			f.write(pdf.data(), (qint64)pdf.size());
		return path;
	}

	/* a PDF input just added: 3 pages, turned by the commands, its tile ◀ 2 / 3 ▶; files dropped onto the
	 * window: a clip, a picture, a PDF and a text file - three inputs, the text file not taken */
	void DemoPdfCheck(int index, const QString &dir, const QString &name, const std::function<void(bool, const QString &)> &check)
	{
		obs_source_t *src = switcher_->InputSource(index);
		pdfui::Info pi;
		for (int i = 0; i < 40 && pi.count == 0; i++) {
			demoui::Wait(100);
			pi = pdfui::Get(src);
		}
		check(pi.count == 3 && pi.page == 1, QString("PDF input: 3 pages, on page 1 (%1 / %2 %3)").arg(pi.page).arg(pi.count).arg(QString::fromStdString(pi.error)));
		myobs::Commands().Run("pdf/next", {index + 1});
		demoui::Wait(300);
		check(pdfui::Get(src).page == 2, "PDF input: pdf/next turns to page 2");
		myobs::Commands().Run("pdf/last", {index + 1});
		demoui::Wait(300);
		check(pdfui::Get(src).page == 3, "PDF input: pdf/last - page 3");
		myobs::Commands().Run("pdf/page", {2, index + 1});
		demoui::Wait(500);
		check(pdfui::Get(src).page == 2, "PDF input: pdf/page 2");
		switcher_->SetPreview(index);
		demoui::Wait(600);
		grab().save(dir + "/main_" + name + "_pdf.png");
		blog(LOG_INFO, "demo screenshot main_%s_pdf.png", name.toUtf8().constData());
		{ /* dropped files */
			QImage img(32, 18, QImage::Format_ARGB32);
			img.fill(QColor("#c04040"));
			const QString pic = dir + "/inputs/dropped picture.png";
			img.save(pic);
			const QString txt = dir + "/inputs/notes.txt";
			QFile t(txt);
			if (t.open(QIODevice::WriteOnly))
				t.write("not an input");
			t.close();
			check(InputsPanel::DropType("a.MP4") == "clip" && InputsPanel::DropType("b.jpeg") == "image" &&
				      InputsPanel::DropType("c.pdf") == "pdf" && InputsPanel::DropType("d.wav") == "audio" &&
				      InputsPanel::DropType("f.PPTX") == "slides" && InputsPanel::DropType("g.odp") == "slides" && InputsPanel::DropType("e.txt").isEmpty(),
			      "drag and drop: a file's kind by its extension (clip, picture, PDF, presentation, sound; text not taken)");
			const int before = switcher_->InputCount();
			QStringList skipped;
			const int last = inputs_->AddDropped({pic, DemoPdf(dir + "/inputs/dropped deck.pdf"), txt}, &skipped);
			const int after = switcher_->InputCount();
			check(after == before + 2 && last == after - 1 && inputs_->InputType(before) == "image" && inputs_->InputType(before + 1) == "pdf" &&
				      skipped == QStringList{"notes.txt"},
			      QString("drag and drop: a picture and a PDF dropped - two inputs, the text file not taken (%1 -> %2, skipped %3)")
				      .arg(before).arg(after).arg(skipped.join(", ")));
			for (int i = after - 1; i >= before; i--)
				inputs_->DemoRemove(i);
		}
	}

	/* «Пустой» just added from the menu: the project's canvas first, then 1080 × 1080 with a layer in it; the
	 * «Слои» window of it (its own canvas, the layer cut at its edge) */
	void DemoBlankCheck(int index, const QString &dir, const QString &name, const std::function<void(bool, const QString &)> &check)
	{
		obs_source_t *b = switcher_->InputSource(index);
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		check(myobs::IsBlank(b) && obs_source_get_width(b) == ovi.base_width && obs_source_get_height(b) == ovi.base_height,
		      "Blank: a new one has the project's canvas");
		OBSDataAutoRelease st = obs_source_get_settings(b);
		obs_data_set_string(st, "canvas", "1080x1080");
		obs_source_update(b, st);
		demoui::Wait(200); /* a video source takes new settings on the next frame */
		check(obs_source_get_width(b) == 1080 && obs_source_get_height(b) == 1080, "Blank: canvas 1080 × 1080 from its settings");
		int other = -1;
		for (int i = 0; i < switcher_->InputCount() && other < 0; i++)
			if (i != index && switcher_->CanBeLayer(index, i))
				other = i;
		if (other >= 0) {
			myobs::LayerSpec l;
			l.input = switcher_->InputSource(other);
			l.transition = myobs::LayerSpec::Transition::Cut;
			l.scaleX = l.scaleY = 0.5f;
			l.x = 540.0f + 300.0f; /* half over its right edge: cut there */
			l.y = 540.0f;
			check(switcher_->SetLayer(index, 0, l) && switcher_->LayerCount(index) == 1, "Blank: an input as its layer");
			inputs_->OpenLayers(index);
			demoui::Wait(900);
			if (QWidget *w = inputs_->LayersWin()) {
				w->grab().save(dir + "/main_" + name + "_blank_layers.png");
				blog(LOG_INFO, "demo screenshot main_%s_blank_layers.png", name.toUtf8().constData());
				w->close();
			}
		}
	}

	/* a fader dragged 40 px by Qt's routing of the window (os = false) or by the mouse of Windows (os = true):
	 * true = it moved; *skipped = the mouse cannot reach it here (off screen, another window over it) */
	static inline QString dragNote_; /* what the last Qt drag reached (into a failed check) */
	static bool DragFader(QWidget *top, audioui::FaderWidget *f, bool os, bool *skipped = nullptr)
	{
		if (skipped)
			*skipped = false;
		const double before = f->Db();
		const QPoint c = f->rect().center();
		const int dy = std::min(40, std::max(8, f->height() / 4)) * (before > -30.0 ? 1 : -1); /* down from a high level, else up */
		const QPoint c2 = c + QPoint(0, dy);
		if (!os) {
			QWindow *win = top->windowHandle();
			if (!win)
				return false;
			auto send = [&](QEvent::Type t, const QPoint &at, Qt::MouseButton b, Qt::MouseButtons bs) {
				const QPointF local(f->mapTo(top, at)), global(f->mapToGlobal(at));
				QMouseEvent ev(t, local, local, global, b, bs, Qt::NoModifier);
				QApplication::sendEvent(win, &ev);
			};
			struct Spy : QObject { /* which widgets the events reached (a miss says where they went) */
				QString got;
				bool eventFilter(QObject *o, QEvent *e) override
				{
					const auto t = e->type();
					if ((t == QEvent::MouseButtonPress || t == QEvent::MouseMove || t == QEvent::MouseButtonRelease) && o->isWidgetType() &&
					    got.size() < 400)
						got += QString("%1:%2«%3» ").arg(t == QEvent::MouseButtonPress ? "press" : t == QEvent::MouseMove ? "move" : "release",
										 o->metaObject()->className(), o->objectName());
					return false;
				}
			} spy;
			qApp->installEventFilter(&spy);
			send(QEvent::MouseButtonPress, c, Qt::LeftButton, Qt::LeftButton);
			send(QEvent::MouseMove, c + QPoint(0, dy / 2), Qt::NoButton, Qt::LeftButton);
			send(QEvent::MouseMove, c2, Qt::NoButton, Qt::LeftButton);
			send(QEvent::MouseButtonRelease, c2, Qt::LeftButton, Qt::NoButton);
			qApp->removeEventFilter(&spy);
			const QPoint at = f->mapTo(top, c);
			QWidget *under = top->childAt(at);
			dragNote_ = QString("fader %1x%2 at %3,%4 of %5x%6, %7 dB -> %8 dB, under the centre %9 «%10»; events: %11")
					    .arg(f->width()).arg(f->height()).arg(at.x()).arg(at.y()).arg(top->width()).arg(top->height())
					    .arg(before, 0, 'f', 1).arg(f->Db(), 0, 'f', 1)
					    .arg(under ? under->metaObject()->className() : "nothing", under ? under->objectName() : QString())
					    .arg(spy.got);
		} else {
#ifdef _WIN32
			const POINT p = demoui::ScreenPoint(top, f->mapTo(top, c)), p2 = demoui::ScreenPoint(top, f->mapTo(top, c2));
			bool child = false;
			if (!demoui::OwnWindowAt(top, p, child) || !demoui::OwnWindowAt(top, p2, child)) {
				if (skipped)
					*skipped = true;
				return false;
			}
			auto input = [](DWORD flags) {
				INPUT in = {};
				in.type = INPUT_MOUSE;
				in.mi.dwFlags = flags;
				SendInput(1, &in, sizeof(INPUT));
			};
			SetCursorPos(p.x, p.y);
			demoui::Wait(30);
			input(MOUSEEVENTF_LEFTDOWN);
			demoui::Wait(40);
			for (int k = 1; k <= 8; k++) {
				SetCursorPos(p.x, p.y + (p2.y - p.y) * k / 8);
				input(MOUSEEVENTF_MOVE); /* a move of 0: the mouse message at the new place */
				demoui::Wait(15);
			}
			input(MOUSEEVENTF_LEFTUP);
			demoui::Wait(60);
#else
			if (skipped)
				*skipped = true;
			return false;
#endif
		}
		QApplication::processEvents();
		const bool moved = std::fabs(f->Db() - before) > 0.5;
		f->SetDb(before); /* back where it was */
		if (f->onChanged)
			f->onChanged(before);
		return moved;
	}

	/* the mixer as its own window: unpinned -> a window with a title bar, moved and resized; every button of its
	 * strips and a fader react there (Qt and the mouse of Windows); pinned again -> back in the main window;
	 * unpinned again -> at the place it had; a remembered place on no monitor -> the MyOBS window's monitor;
	 * «On top» off -> a window of its own. dpi<percent>_mixer_window.png */
	void DemoMixerWindow(const QString &dir, const QString &tag, const std::function<void(bool, const QString &)> &check)
	{
		auto fader = [this]() -> audioui::FaderWidget * { /* the big fader of the first channel strip in sight (else a bus's) */
			audioui::FaderWidget *any = nullptr;
			for (QWidget *w : mixer_->findChildren<QWidget *>()) /* FaderWidget has no Q_OBJECT: dynamic_cast */
				if (auto *f = dynamic_cast<audioui::FaderWidget *>(w);
				    f && f->isVisible() && f->height() > 60 && /* the whole drag (centre ± 40 px) in sight, not under the scroll edge */
				    f->visibleRegion().contains(QRect(f->width() / 2, f->height() / 2 - 42, 1, 84)) &&
				    mixer_->rect().contains(QRect(f->mapTo(mixer_, QPoint(f->width() / 2, f->height() / 2 - 42)), QSize(1, 84)))) {
					/* (and inside the panel: on a low screen the panel's content may reach below its window) */
					for (QWidget *p = f->parentWidget(); p && p != mixer_; p = p->parentWidget())
						if (p->objectName() == "chStrip")
							return f;
					if (!any)
						any = f;
				}
			return any;
		};
		auto faders = [&](QWidget *top, const QString &mode) {
			audioui::FaderWidget *f = fader();
			const bool movedQt = f && DragFader(top, f, false);
			check(movedQt, QString("mixer %1: a fader moves (Qt)%2").arg(mode, movedQt ? QString() : f ? " - " + dragNote_ : QString(" - no fader in sight")));
			if (!f)
				return;
#ifdef _WIN32
			top->raise();
			top->activateWindow();
			SetForegroundWindow((HWND)top->winId());
			demoui::Wait(200);
			if (GetForegroundWindow() == (HWND)top->winId()) {
				bool skipped = false;
				const bool moved = DragFader(top, f, true, &skipped);
				if (!skipped)
					check(moved, QString("mixer %1: a fader moves (mouse of Windows)").arg(mode));
				else
					blog(LOG_INFO, "demo mixer %s: the fader is not reachable by the mouse on this screen", mode.toUtf8().constData());
			}
#endif
		};
		auto settle = []() {
			for (int k = 0; k < 3; k++)
				QApplication::processEvents();
			demoui::Wait(300);
		};
		const QVariant savedRect = QSettings().value("mixer/floatRect");
		ShowMixer(true);
		mixer_->SetPinned(true);
		settle();
		faders(this, "pinned");

		QSettings().remove("mixer/floatRect");
		mixer_->SetPinned(false);
		settle();
		check(mixer_->isWindow() && mixer_->isVisible() && !(mixer_->windowFlags() & Qt::FramelessWindowHint) &&
			      !(mixer_->windowFlags() & Qt::WindowDoesNotAcceptFocus) && mixer_->parentWidget() == this,
		      "mixer unpinned: a window of its own with a title bar, over the MyOBS window");
		const QRect a = (screen() ? screen() : QGuiApplication::primaryScreen())->availableGeometry();
		const QSize least = mixer_->minimumSizeHint().expandedTo(mixer_->minimumSize());
		const QRect want(a.left() + 60, a.top() + 40, std::max(least.width(), std::min(640, a.width() - 120)),
				 std::max(least.height(), std::min(720, a.height() - 80))); /* on the screen as far as it fits */
		mixer_->setGeometry(want);
		settle();
		const QRect moved = mixer_->geometry();
		check(moved == want, QString("mixer window: moved and resized to %1,%2 %3x%4 (is %5,%6 %7x%8)")
					     .arg(want.x()).arg(want.y()).arg(want.width()).arg(want.height())
					     .arg(moved.x()).arg(moved.y()).arg(moved.width()).arg(moved.height()));
		{ /* a low screen: the buses scroll, nothing goes below the window's edge */
			const QStringList out = demoui::CutTexts(mixer_);
			for (const QString &c : out)
				blog(LOG_WARNING, "demo %s_mixer_window: %s", tag.toUtf8().constData(), c.toUtf8().constData());
			check(out.isEmpty() && mixer_->height() >= mixer_->minimumSizeHint().height(),
			      QString("mixer window %1x%2 (least %3): every control inside the window, no text cut")
				      .arg(mixer_->width()).arg(mixer_->height()).arg(mixer_->minimumSizeHint().height()));
		}
		const QImage real = demoui::RealShot(mixer_);
		(real.isNull() ? mixer_->grab().toImage() : real).save(dir + "/" + tag + "_mixer_window.png");
		blog(LOG_INFO, "demo screenshot %s_mixer_window.png", tag.toUtf8().constData());
		std::vector<std::pair<QString, QAbstractButton *>> buttons;
		for (QAbstractButton *b : mixer_->findChildren<QAbstractButton *>()) {
			if (!b->isCheckable())
				continue;
			for (QWidget *p = b->parentWidget(); p && p != mixer_; p = p->parentWidget())
				if (p->objectName() == "chStrip" || p->objectName() == "busStrip") {
					buttons.push_back({"mixer window " + (b->objectName().isEmpty() ? QString("button") : b->objectName()) + " «" + b->text() + "»", b});
					break;
				}
		}
		demoui::CornerClicks(mixer_, buttons, check);
		faders(mixer_, "window");

		const QRect placed = mixer_->geometry(); /* the operator's place, as the window has it now (its layout may have grown it) */
		mixer_->SetPinned(true);
		settle();
		check(!mixer_->isWindow() && mixer_->parentWidget() == splitter_ && mixer_->isVisible(), "mixer pinned again: back in the main window");
		mixer_->SetPinned(false);
		settle();
		const QRect again = mixer_->geometry();
		/* the same place and size (a size under what the panel needs now grows to that: its own minimum) */
		const QSize need = mixer_->minimumSizeHint().expandedTo(mixer_->minimumSize());
		check(mixer_->isWindow() && std::abs(again.x() - placed.x()) <= 2 && std::abs(again.y() - placed.y()) <= 2 &&
			      std::abs(again.width() - std::max(placed.width(), need.width())) <= 2 &&
			      std::abs(again.height() - std::max(placed.height(), need.height())) <= 2,
		      QString("mixer unpinned again: at its place %1,%2 %3x%4 (is %5,%6 %7x%8)")
			      .arg(placed.x()).arg(placed.y()).arg(placed.width()).arg(placed.height())
			      .arg(again.x()).arg(again.y()).arg(again.width()).arg(again.height()));

		QSettings().setValue("mixer/floatOnTop", false);
		PlaceMixer();
		settle();
		check(mixer_->isWindow() && !mixer_->parentWidget() && mixer_->isVisible() && mixer_->geometry().topLeft() == again.topLeft(),
		      "mixer window, «On top» off: a window of its own at the same place");
		faders(mixer_, "window, not on top");
		QSettings().setValue("mixer/floatOnTop", true);
		PlaceMixer();
		settle();

		mixer_->SetPinned(true); /* a remembered place on a monitor that is not connected any more */
		settle();
		QSettings().setValue("mixer/floatRect", QRect(-32000, -32000, 600, 700));
		mixer_->SetPinned(false);
		settle();
		check(a.contains(mixer_->geometry().center()), "mixer window: its monitor gone -> on the monitor of the MyOBS window");

		mixer_->SetPinned(true);
		if (savedRect.isValid())
			QSettings().setValue("mixer/floatRect", savedRect);
		else
			QSettings().remove("mixer/floatRect");
		settle();
	}

	/* every monitor: its Qt screen matched to a Windows monitor (app/monitors.hpp), and an output window put on it
	 * is really there - MonitorFromWindow gives that monitor, GetWindowRect its rectangle (0.11 left every output
	 * on the main monitor: Qt's friendly screen names were looked up among the device names) */
	void DemoScreenPlacement(const std::function<void(bool, const QString &)> &check)
	{
		ScreenOutputs *out = inputs_->Screens();
		if (!out)
			return;
		monitors::Log("demo");
		for (const monitors::Screen &s : monitors::List()) {
			check(s.by != myobs::screenmap::MatchedBy::None, QString("screens: Qt screen «%1» is Windows monitor %2 (by %3)")
										 .arg(s.qt->name(), s.id, myobs::screenmap::MatchedByName(s.by)));
			out->Set(s.id, ScreenOutputs::Kind::Program, -1, false);
			demoui::Wait(800);
			ScreenWindow *w = out->WindowOf(s.id);
			const monitors::Where where = w ? w->Verify("demo") : monitors::Where{};
			const QRect want(s.native.x, s.native.y, s.native.width, s.native.height);
#ifdef _WIN32
			const bool rectOk = where.rect == want;
#else
			const bool rectOk = true;
#endif
			check(w && where.ok && rectOk, QString("screens: the output window for %1 is on it (MonitorFromWindow: %2; window %3,%4 %5x%6, monitor %7,%8 %9x%10)")
							       .arg(s.id, where.monitor.isEmpty() ? QString("none") : where.monitor)
							       .arg(where.rect.x())
							       .arg(where.rect.y())
							       .arg(where.rect.width())
							       .arg(where.rect.height())
							       .arg(want.x())
							       .arg(want.y())
							       .arg(want.width())
							       .arg(want.height()));
			out->Set(s.id, ScreenOutputs::Kind::Off, -1, false);
			QApplication::processEvents();
		}
	}

	/* the strip «Экраны» at this scale: S1 goes to monitor 1 (on CI the monitor of the MyOBS window): a note of
	 * ONE line (the strip keeps its height), the question «show over the window?», the screen's menu with its
	 * monitor (number as in Windows, name, resolution, «MyOBS main window»); dpi<percent>_screens_*.png */
	void DemoScreenStrip(const QString &dir, const QString &tag, const std::function<void(bool, const QString &)> &check)
	{
		screensui::Strip *strip = inputs_->ScreenStrip();
		ScreenOutputs *out = inputs_->Screens();
		if (!strip || !out) {
			check(false, "screens strip: made");
			return;
		}
		const int h0 = strip->height();
		const auto plan = out->Plan(0);
		const auto *m1 = out->Routing().ByNumber(1);
		check(m1 != nullptr, QString("screens strip: monitor 1 found by its Windows number (%1)").arg(m1 ? QString::fromStdString(m1->id) : QString("-")));
		check(plan.number == 1 && plan.monitor == (m1 ? m1->id : std::string()), "screens strip: S1 goes to monitor 1");
		check(out->Routing().MonitorOf(1).empty() || out->Routing().MonitorOf(1) != out->Routing().MonitorOf(0), "screens strip: S2 never on the monitor of S1");
		myobs::Commands().Run("screen/send", {1});
		QApplication::processEvents();
		QApplication::processEvents();
		const bool mainMonitor = m1 && m1->mainWindow;
		check(!mainMonitor || !strip->NoteText().isEmpty(), "screens strip: S1 on the monitor of the MyOBS window -> a note");
		check(strip->height() <= h0 + 1, QString("screens strip: the note keeps «Экраны ▴» one line high (%1 -> %2 px)").arg(h0).arg(strip->height()));
		strip->Refresh(); /* what the window timer does: the multiview tiles, the note */
		QApplication::processEvents();
		{ /* the menu of «Экраны ▴»: S1..Sn with what they show, «Настроить экраны…»; one column, nothing cut */
			QMenu *menu = strip->BuildMenu(this);
			menu->popup(strip->Button()->mapToGlobal(QPoint(0, 0)) - QPoint(0, menu->sizeHint().height()));
			demoui::Wait(300);
			const QList<QAction *> acts = menu->actions();
			int items = 0, x0 = -1;
			bool oneColumn = true;
			QStringList cut;
			const QFontMetrics fm(menu->font());
			for (QAction *a : acts) {
				if (a->isSeparator())
					continue;
				items++;
				const QRect r = menu->actionGeometry(a);
				if (x0 < 0)
					x0 = r.x();
				oneColumn = oneColumn && r.x() == x0;
				if (fm.horizontalAdvance(a->text()) > r.width())
					cut << a->text();
			}
			check(items == strip->Count() + 1, QString("screens menu: S1…S%1 and «Set up screens…» (%2 items)").arg(strip->Count()).arg(items));
			check(oneColumn && cut.isEmpty(), QString("screens menu: one column, no item cut %1").arg(cut.join("; ")));
			menu->grab().save(dir + "/" + tag + "_screens_strip.png");
			menu->close();
			delete menu;
		}
		blog(LOG_INFO, "demo screenshot %s_screens_strip.png: note «%s»", tag.toUtf8().constData(), strip->NoteText().toUtf8().constData());
		if (plan.what == ScreenOutputs::SendPlan::What::AskMain) { /* the question of the first click, answered «No» */
			QTimer::singleShot(500, strip, [strip, dir, tag]() {
				if (QMessageBox *b = strip->AskBox()) {
					b->grab().save(dir + "/" + tag + "_screens_ask.png");
					blog(LOG_INFO, "demo screenshot %s_screens_ask.png", tag.toUtf8().constData());
					for (QAbstractButton *x : b->buttons())
						if (b->buttonRole(x) == QMessageBox::RejectRole)
							x->click();
				}
			});
			strip->AskMainWindow(0, plan);
			check(out->Plan(0).what == ScreenOutputs::SendPlan::What::MainNever, "screens strip: «No» remembered for the monitor of the MyOBS window");
			out->SetMainPolicy(QString::fromStdString(plan.monitor), ScreenOutputs::MainPolicy::Ask);
		}
		QTimer::singleShot(500, strip, [dir, tag]() {
			if (QWidget *menu = QApplication::activePopupWidget()) {
				menu->grab().save(dir + "/" + tag + "_screens_menu.png");
				blog(LOG_INFO, "demo screenshot %s_screens_menu.png", tag.toUtf8().constData());
				menu->close();
			}
		});
		strip->Menu(0);
	}

	/* --demo-screenshots <folder> --demo-vertical: the same program in a 9:16 project on a 1080x1920
	 * monitor (portrait): tiles, mixer, multiview, analytics */
	void RunDemoVertical(const QString &dir)
	{
		auto shot = [this, dir](const QString &name) {
			QApplication::processEvents();
			RefreshSwitch();
			auto targets = inputs_->ThumbTargets();
			const size_t thumbs = targets.size();
			targets.push_back({preview_, PreviewPicture()});
			demo::Shot(this, targets, true, program_, thumbs).save(dir + "/" + name);
			blog(LOG_INFO, "demo screenshot %s", name.toUtf8().constData());
		};
		QTimer::singleShot(2000, this, [this]() { switcher_->SetPreview(1); });
		QTimer::singleShot(3000, this, [this, shot]() {
			shot("v1_work_9x16.png");
			DemoLayoutCheck([](bool ok, const QString &what) {
				blog(ok ? LOG_INFO : LOG_WARNING, "demo check %s: main 9:16: %s", ok ? "OK" : "FAIL", what.toUtf8().constData());
			});
			const QStringList cut = demoui::CutTexts(this);
			for (const QString &c : cut)
				blog(LOG_WARNING, "demo main 9:16: %s", c.toUtf8().constData());
			blog(cut.isEmpty() ? LOG_INFO : LOG_WARNING, "demo check %s: main 9:16: no button or label cut, nothing outside the window",
			     cut.isEmpty() ? "OK" : "FAIL");
		});
		QTimer::singleShot(3200, this, [this]() {
			ShowMixer(true);
			for (int i = 0; i < switcher_->InputCount(); i++)
				if (QString::fromStdString(switcher_->InputName(i)) == TR("Demo", "Guest microphone"))
					switcher_->Audio().SetPfl(switcher_->InputSource(i), true);
		});
		QTimer::singleShot(4500, this, [shot]() { shot("v2_mixer_9x16.png"); });
		QTimer::singleShot(4700, this, [this]() {
			ShowMixer(false);
			multiview_->ShowWindow(this);
			if (mvui::Window *w = multiview_->WindowWidget())
				w->resize(620, 1080);
		});
		QTimer::singleShot(5800, this, [this, dir]() {
			if (mvui::Window *w = multiview_->WindowWidget()) {
				QApplication::processEvents();
				demo::Shot(w, {{w->Display(), mvui::Source()}}, false, nullptr).save(dir + "/v3_multiview_9x16.png");
				w->close();
			}
			ShowAnalytics();
		});
		QTimer::singleShot(8000, this, [this, dir]() {
			if (analytics_) {
				analytics_->resize(1040, 900);
				analytics_->Update();
				analytics_->grab().save(dir + "/v4_analytics_9x16.png");
			}
			blog(LOG_INFO, "demo screenshot vertical done");
		});
		QTimer::singleShot(8400, this, []() { QApplication::quit(); });
	}

protected:
	void showEvent(QShowEvent *e) override
	{
		QWidget::showEvent(e);
		if (mixer_)
			QTimer::singleShot(0, this, [this]() { PlaceMixer(); });
	}

	/* closing during a show asks first; files are finished before the program ends */
	void closeEvent(QCloseEvent *e) override
	{
		const bool rec = inputs_ && inputs_->Recording();
		const bool live = inputs_ && inputs_->Streams() && inputs_->Streams()->AnyOn();
		if (!demo_ && !appcfg::RestartRequested() && (rec || live)) {
			const QString what = rec && live ? TR("Main", "Recording and streaming are running") : rec ? TR("Main", "Recording is running") : TR("Main", "Streaming is running");
			const auto answer = QMessageBox::question(
				this, TR("Main", "Close MyOBS"),
				what + TR("Main", ". Stop and close the program?\nThe recording files will be finished and closed."),
				QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
			if (answer != QMessageBox::Yes) {
				e->ignore();
				return;
			}
		}
		e->accept();
	}

public:
	void SetDemo(bool on) { demo_ = on; }
	/* --stress: the crash test (stress.hpp) on this window; quits with its result */
	void RunStress(const stress::Options &o)
	{
		demo_ = true; /* its end asks nothing (recording was stopped by it) */
		stress::Hooks h;
		h.sw = switcher_.get();
		h.screens = [this]() { return inputs_ && inputs_->Screens() ? inputs_->Screens()->Buses() : nullptr; };
		h.add = [this](const QString &type, const QString &name, obs_data_t *settings, const QString &sourceId) {
			return inputs_ && inputs_->AddStressInput(type, name, settings, sourceId);
		};
		h.freezeDumps = [this]() { return (uint64_t)hangs_.Dumps(); };
		h.quit = [](int code) { QCoreApplication::exit(code); };
		h.recordSaving = [this]() { return inputs_ && inputs_->RecordingSaving(); };
		h.recordFolder = []() { return appcfg::RecordFolder(); };
#ifdef _WIN32
		{
			obs_video_info ovi = {};
			obs_get_video_info(&ovi);
			for (const MyOBSGpu::Adapter &ad : MyOBSGpu::Enumerate())
				if (ad.index == ovi.adapter) {
					h.renderer = QString::fromStdString(ad.nameUtf8);
					h.software = ad.software;
				}
		}
#endif
		stress_ = std::make_unique<stress::Runner>(o, std::move(h), this);
		stress_->Start();
	}

	/* a second start of MyOBS (or a .myobs opened in Explorer) handed its file to this one */
	void OpenFromOtherStart(const QString &file)
	{
		if (isMinimized())
			showNormal();
		show();
		raise();
		activateWindow();
		if (file.isEmpty() || QDir::fromNativeSeparators(file) == proj::Store().Path())
			return;
		const auto answer = QMessageBox::question(
			this, TR("Main", "Open project"),
			TR("Main", "Open project «%1»?\n\nThe current project is saved, MyOBS restarts with the new project.")
				.arg(QDir::toNativeSeparators(file)),
			QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
		if (answer == QMessageBox::Yes && fileMenu_)
			fileMenu_->OpenPath(file);
	}

protected:
	/* ---- files dragged onto the window: clips, pictures, sound, PDF - each its own input; onto PREVIEW -
	 * the (last) new input straight into Preview ---- */
	static QStringList DroppedFiles(const QMimeData *m)
	{
		QStringList files;
		if (m && m->hasUrls())
			for (const QUrl &u : m->urls())
				if (u.isLocalFile())
					files << u.toLocalFile();
		return files;
	}

	bool TakesAny(const QStringList &files) const
	{
		for (const QString &f : files)
			if (!InputsPanel::DropType(f).isEmpty())
				return true;
		return false;
	}

	void dragEnterEvent(QDragEnterEvent *e) override
	{
		if (inputs_ && TakesAny(DroppedFiles(e->mimeData())))
			e->acceptProposedAction();
	}

	void dragMoveEvent(QDragMoveEvent *e) override
	{
		if (inputs_ && TakesAny(DroppedFiles(e->mimeData())))
			e->acceptProposedAction();
	}

	void dropEvent(QDropEvent *e) override
	{
		const QStringList files = DroppedFiles(e->mimeData());
		if (!inputs_ || files.isEmpty())
			return;
		e->acceptProposedAction();
		const QPoint at = e->position().toPoint();
		const bool toPreview = preview_ && preview_->isVisible() &&
				       QRect(preview_->mapTo(this, QPoint(0, 0)), preview_->size()).contains(at);
		QStringList skipped;
		const int last = inputs_->AddDropped(files, &skipped);
		if (toPreview && last >= 0)
			switcher_->SetPreview(last);
		if (!skipped.isEmpty())
			QMessageBox::information(this, "MyOBS",
						 TR("Main", "Not taken (not a clip, picture, sound, PDF or presentation):\n%1").arg(skipped.join("\n")));
	}

	bool eventFilter(QObject *obj, QEvent *e) override
	{
		if (obj == left_ && e->type() == QEvent::Resize)
			FitMonitorRow();
		/* buttons of the main window never keep the keyboard focus: Space is always the clip's play / pause, Enter FADE,
		 * never «press the button clicked last» (e.g. the recording button) */
		if (e->type() == QEvent::FocusIn) {
			auto *w = qobject_cast<QWidget *>(obj);
			if (w && mixer_ && mixer_->isWindow() && w->window() == mixer_ && /* the mixer window: same rule */
			    (qobject_cast<QAbstractButton *>(w) || qobject_cast<QSlider *>(w)))
				w->setFocusPolicy(Qt::NoFocus);
			if (w && w->window() == this &&
			    (qobject_cast<QAbstractButton *>(w) || qobject_cast<QTabBar *>(w) || qobject_cast<QSlider *>(w))) {
				w->setFocusPolicy(Qt::NoFocus);
				QTimer::singleShot(0, this, [this]() { setFocus(Qt::OtherFocusReason); });
			}
		}
		if (e->type() == QEvent::MouseButtonPress && obj == perfWarn_) {
			ShowAnalytics();
			return true;
		}
		/* the mixer window: its place remembered; closed by its title bar = «Микшер» off */
		if (mixer_ && obj == mixer_ && mixer_->isWindow() && !floatGuard_) {
			if ((e->type() == QEvent::Move || e->type() == QEvent::Resize) && mixer_->isVisible())
				QSettings().setValue("mixer/floatRect", mixer_->geometry());
			else if (e->type() == QEvent::Close)
				QTimer::singleShot(0, this, [this]() {
					if (mixer_ && !mixer_->isVisible())
						ShowMixer(false);
				});
		}
		return QWidget::eventFilter(obj, e);
	}

private:
	/* the monitors row: as tall as two monitors of the project's aspect at the left side's width */
	void FitMonitorRow()
	{
		if (!left_ || !topRow_ || !previewTitle_)
			return;
		obs_video_info ovi = {};
		const double aspect = obs_get_video_info(&ovi) && ovi.base_width && ovi.base_height
					      ? (double)ovi.base_width / ovi.base_height
					      : 16.0 / 9.0;
		const int monW = std::max(1, (left_->width() - 8) / 2);
		/* the title row: the title, or «● Запись» «● Эфир ▾» beside it when they are taller */
		const int titleH = std::max(previewTitle_->sizeHint().height() + 2, programCorner_ ? programCorner_->sizeHint().height() + 2 : 0);
		const int ideal = std::max(160, (int)(monW / aspect) + titleH + 2);
		if (topRow_->maximumHeight() != ideal)
			topRow_->setMaximumHeight(ideal);
		/* the monitors come first: on a low window (1080 at 125 %: 793 px) the tiles scroll, the monitors keep at
		 * least 40 % of the height instead of shrinking to stamps */
		const int least = std::min(ideal, std::max(160, (int)(left_->height() * 0.4)));
		if (topRow_->minimumHeight() != least)
			topRow_->setMinimumHeight(least);
	}

	/* the strip of buttons at the bottom (blue-grey, apart from the switching buttons above), the whole width:
	 * «+ Источники ▴» on the left; on the right Аналитика, Мультивью, Экраны ▴, Слои, Цвет, Микшер (last).
	 * Under it the thin load line. */
	void SetupBottomRow(QVBoxLayout *root)
	{
		bottomBar_ = new QWidget(this);
		bottomBar_->setObjectName("bottomBar");
		bottomBar_->setAttribute(Qt::WA_StyledBackground);
		auto *row = new QHBoxLayout(bottomBar_);
		row->setContentsMargins(6, 4, 6, 4);
		row->setSpacing(6);
		row->addWidget(inputs_->AddSourcesButton());
		row->addStretch(1);
		auto *mv = new QPushButton(TR("Main", "Multiview"), this);
		mv->setCheckable(true);
		mv->setToolTip(TR("Main", "Multiview window: Program, Preview and all inputs with labels and tally borders.\nDouble click — full screen. On a separate monitor: «Screens» → «Multiview»."));
		connect(mv, &QPushButton::clicked, this, [this, mv](bool) { multiview_->ShowWindow(this, !mv->isChecked()); });
		multiview_->onWindowShown = [mv](bool on) {
			const QSignalBlocker block(mv);
			mv->setChecked(on);
		};
		auto *an = new QPushButton(TR("Main", "Analytics"), this);
		an->setObjectName("analyticsBtn");
		an->setToolTip(TR("Main", "Table: load, render, recording and every stream platform, frames of every input"));
		connect(an, &QPushButton::clicked, this, [this]() { ShowAnalytics(); });
		mv->setObjectName("multiviewBtn");
		row->addWidget(an);
		row->addWidget(mv);
		if (screensui::Strip *strip = inputs_->ScreenStrip())
			row->addWidget(strip);
		row->addWidget(inputs_->LayersButton());
		row->addWidget(inputs_->ColorButton());
		row->addWidget(inputs_->MixerButton());
		root->addWidget(bottomBar_);
		root->addWidget(load_);
	}

	/* the load line in ONE line: the font from 11 px down to 8 px (logical: 150 % scales it), then the shorter
	 * words; never an ellipsis, never a second line */
	void FitLoadLine(const QStringList &full, const QStringList &shortParts)
	{
		const int room = std::max(1, load_->contentsRect().width() > 1 ? load_->contentsRect().width() : width() - 16);
		const QString sep = "   |   ", sepShort = " | ";
		QFont f = load_->font();
		QString text;
		int px = 11;
		auto fits = [&](const QString &t, int size) {
			f.setPixelSize(size);
			return QFontMetrics(f).horizontalAdvance(t) <= room - 2;
		};
		const QString a = full.join(sep), b = full.join(sepShort), c = shortParts.join(sepShort);
		bool done = false;
		for (const QString &t : {a, b}) {
			for (px = 11; px >= 8 && !done; px--)
				if (fits(t, px)) {
					text = t;
					done = true;
				}
			if (done)
				break;
		}
		if (!done)
			for (px = 11; px >= 8 && !done; px--)
				if (fits(c, px)) {
					text = c;
					done = true;
				}
		if (!done) { /* narrower than everything: the short words at 8 px (the label is as wide as its text) */
			text = c;
			px = 8;
		} else {
			px++; /* the loop stepped once past the size that fitted */
		}
		f.setPixelSize(px);
		if (load_->font() != f)
			load_->setFont(f);
		if (load_->text() != text)
			load_->setText(text);
		loadFits_ = done;
	}

	/* «NVIDIA GPU», «AMD GPU», «Intel GPU» (the whole name in the tooltip) */
	static QString GpuVendor(const QString &name)
	{
		const QString n = name.toLower();
		if (n.contains("nvidia") || n.contains("geforce") || n.contains("quadro") || n.contains("rtx"))
			return "NVIDIA GPU";
		if (n.contains("amd") || n.contains("radeon") || n.contains("ati "))
			return "AMD GPU";
		if (n.contains("intel"))
			return "Intel GPU";
		const QString first = name.section(' ', 0, 0).trimmed();
		return first.isEmpty() || first == "default" ? QString("GPU") : first + " GPU";
	}

	/* «NDI / SRT выходы» and the network inputs: what they see of the program, their commands, autostart */
	void SetupOutputs()
	{
		outputsui::Context &c = outputsui::Ctx();
		c.sw = switcher_.get();
		c.streams = [this]() { return inputs_ ? inputs_->Streams() : nullptr; };
		c.buses = [this]() { return inputs_ && inputs_->Screens() ? inputs_->Screens()->Buses() : nullptr; };
		c.multiview = []() { return mvui::Source(); };
		c.inputNames = [this]() {
			QStringList names;
			for (int i = 0; i < switcher_->InputCount(); i++)
				names << QString::fromStdString(switcher_->InputName(i));
			return names;
		};
		ndi_ = std::make_unique<outputsui::NdiControl>();
		outputsui::NdiPtr() = ndi_.get();
		srt_ = std::make_unique<outputsui::SrtControl>(); /* moves the SRT platforms of «Стрим» here once */
		outputsui::SrtPtr() = srt_.get();
		/* «Бондинг» (bond_ui.hpp): the bonding server, its field output among the SRT outputs, bond/* commands */
		bondui::Hk().addSrtInput = [this](const QString &name, obs_data_t *s) { return inputs_ && inputs_->AddSrtInput(name, s); };
		bondui::Hk().inputNames = c.inputNames;
		bondui::Hk().inputs = [this]() {
			std::vector<obs_source_t *> v;
			for (int i = 0; i < switcher_->InputCount(); i++)
				v.push_back(switcher_->InputSource(i));
			return v;
		};
		bond_ = std::make_unique<bondui::Control>();
		bondui::Ptr() = bond_.get();
		bondui::Install();
		/* «Виртуальная камера» (vcam_ui.hpp): its card on «Выходы», «Запуск», sound minus the calls */
		vcamui::Hk().inputType = [this](int i) { return inputs_ ? inputs_->InputType(i) : QString(); };
		vcamui::Hk().live = [this]() { return inputs_ && inputs_->Streams() && inputs_->Streams()->AnyOn(); };
		vcamui::Hk().recording = [this]() { return inputs_ && inputs_->Recording(); };
		vcam_ = std::make_unique<vcamui::Control>();
		vcamui::Ptr() = vcam_.get();
		outputsui::TopCard() = [](QWidget *parent) -> QWidget * { return new vcamui::Card(parent); };
		/* after the project's inputs are there (NDI of an input finds it by name) */
		QTimer::singleShot(1500, this, []() {
			outputsui::Autostart();
			if (vcamui::Ptr())
				vcamui::Ptr()->Autostart();
		});
	}

	void ShowAnalytics()
	{
		if (!analytics_) {
			analytics::Feeds f;
			f.sw = switcher_.get();
			f.recorder = [this]() { return &inputs_->RecorderState(); };
			f.streams = [this]() {
				std::vector<myobs::StreamStatus> all = inputs_->Streams() ? inputs_->Streams()->StatusList() : std::vector<myobs::StreamStatus>();
				if (outputsui::Srt()) /* the SRT outputs of «NDI / SRT выходы» */
					for (const myobs::StreamStatus &st : outputsui::Srt()->Status())
						all.push_back(st);
				return all;
			};
			f.ndi = []() { return outputsui::Ndi() ? outputsui::Ndi()->Status() : std::vector<myobs::NdiOutputStatus>(); };
			f.more = []() {
				std::vector<analytics::ExtraRow> rows;
				for (const vcamui::AnalyticsRow &r : vcamui::AnalyticsRows())
					rows.push_back({r.name, r.state, r.frames, r.missed, r.detail, r.color});
				return rows;
			};
			f.bond = []() { /* the bonding chain: its own tab */
				std::vector<analytics::ExtraRow> rows;
				for (const bondui::AnalyticsRow &r : bondui::AnalyticsRows())
					rows.push_back({r.name, r.state, r.frames, r.missed, r.detail, r.color});
				return rows;
			};
			f.sys = [this]() { return &sys_; };
			f.perf = [this]() { return &perf_; };
			f.inputType = [this](int i) { return InputsPanel::TypeName(inputs_->InputType(i)); };
			f.liveInput = [this](int i) {
				static const QStringList live = {"camera", "decklink", "ndi", "srt", "url", "call", "clip", "screen", "window", "game"};
				return live.contains(inputs_->InputType(i));
			};
			f.gpuName = gpu_;
			analytics_ = std::make_unique<analytics::Dialog>(this, f);
			const QRect g = geometry();
			analytics_->move(std::max(g.left(), g.right() - analytics_->width() - 20),
					 std::max(g.top(), g.bottom() - analytics_->height() - 60));
		}
		analytics_->show();
		analytics_->raise();
		analytics_->activateWindow();
	}

	/* menu bar «Файл / Эфир / Справка» and the hot keys (settings.hpp) */
	void SetupMenuAndHotkeys(QVBoxLayout *root)
	{
		setFocusPolicy(Qt::ClickFocus); /* a click on a tile takes the focus out of a text field */
		/* every action is a command (appcommands.hpp): the menu, hot keys, buttons and OSC run the same */
		control::RegisterCommands({switcher_.get(), inputs_,
					   []() { return (uint32_t)proj::Store().value("switcher/fadeMs", 500).toInt(); }});
		hotkeys::InputNames() = [this]() { /* the hot key dialog's input pickers */
			QStringList names;
			for (int i = 0; i < switcher_->InputCount(); i++)
				names << QString::fromStdString(switcher_->InputName(i));
			return names;
		};
		/* MIDI controllers (midi_app.hpp): T-bar, Learn and monitor commands, the ports, the feedback */
		midiapp::RegisterCommands(switcher_.get());
		/* «Выходы»: ndi/start|stop, srt/start|stop, input/reconnect (outputs_ui.hpp) */
		outputsui::RegisterCommands([this](const myobs::CommandArgs &a, size_t i) -> obs_source_t * {
			const int index = control::FindInput(switcher_.get(), a, i);
			return index >= 0 ? switcher_->InputSource(index) : nullptr;
		});
		vcamui::RegisterCommands(); /* vcam/start|stop|toggle|source */
		midiui::Install(this, appsettings::kDialogStyle);
		midiapp::Controller::Get().Start(switcher_.get(), [this]() { return inputs_->Recording(); },
						 [this]() { return inputs_->Streams() && inputs_->Streams()->AnyOn(); });
		hooks_.cut = []() { myobs::Commands().Run("cut"); };
		hooks_.fade = []() { myobs::Commands().Run("fade"); };
		hooks_.toggleRecord = []() { myobs::Commands().Run("record/toggle"); };
		hooks_.recording = [this]() { return inputs_->Recording(); };
		hooks_.streaming = [this]() { return inputs_->Streams() && inputs_->Streams()->AnyOn(); };
		hooks_.screensOff = []() { myobs::Commands().Run("screens/off"); };
		hooks_.previewInput = [](int i) { myobs::Commands().Run("preview", {i + 1}); };
		hooks_.programInput = [](int i) { myobs::Commands().Run("program", {i + 1}); };
		hooks_.quit = [this]() {
			if (close()) /* the window may ask first (recording, stream) */
				QApplication::quit();
		};
		hooks_.restart = [this]() {
			appcfg::RestartRequested() = true;
			close();
			QApplication::quit();
		};
		hooks_.fitAllInputs = [this](const QString &fit) { return inputs_->SetFitAll(fit); };
		hooks_.runningOutputs = []() { return outputsui::RunningNames(); };
		hooks_.audioChanged = [this]() {
			if (mixer_)
				mixer_->ApplyPflDevice();
		};
		hooks_.hotkeysChanged = [this]() {
			if (hotkeys_)
				hotkeys_->Reload();
			if (menu_)
				menu_->UpdateTexts();
		};
		hotkeys_ = new appsettings::HotkeyManager(this, hooks_);
		hotkeys::ChangedHook() = [this]() { /* a key bound outside Settings (a studio's angle button) */
			if (hooks_.hotkeysChanged)
				hooks_.hotkeysChanged();
		};
		menu_ = new appsettings::MainMenu(this, hooks_, [this](int tab) { OpenSettings(tab); });
		root->setMenuBar(menu_->Bar());
		fileMenu_ = new projui::FileMenu(this, menu_->Bar()->actions().first()->menu(), hooks_);

		/* remote control (OSC) with tally feedback */
		control::Osc::Get().SetState([this]() { return switcher_->Program(); }, [this]() { return switcher_->Preview(); },
					     [this]() { return inputs_->Recording(); });
		control::Osc::Get().Apply();
		inputs_->onRecordSettings = [this]() { OpenSettings(appsettings::SettingsDialog::TabRecord); };
		inputs_->Streams()->onSettings = [this]() { OpenSettings(appsettings::SettingsDialog::TabStream); };
		/* «● Эфир · бондинг»: the chain through the bonding server with the one button; ▾ / ⚙ → Settings → Bonding */
		inputs_->Streams()->bond = {bondui::LiveStart, bondui::LiveStop, bondui::LiveRunning, bondui::LiveStatus};
		inputs_->Streams()->onBondSettings = [this]() {
			appsettings::SettingsDialog d(this, hooks_, hotkeys_);
			d.ShowBonding();
			d.exec();
		};
	}

	/* «MyOBS — project name»; a project that cannot be saved says so */
	void UpdateTitle()
	{
		const QString error = proj::Store().LastError();
		setWindowTitle("MyOBS — " + proj::Store().Name() + (error.isEmpty() ? QString() : TR("Main", "  (NOT SAVED: ") + error + ")"));
	}

	void SetupMixer()
	{
		mixer_ = new mixerui::MixerPanel(inputs_, switcher_.get(), this);
		/* pinned: an ordinary part of the window (no native window of its own - a native child window got
		 * the mouse mapped with another scale than its picture at 150 %: clicks on S / M / Звук hit the
		 * neighbour). Unpinned: a frameless tool window over the right side (above the monitors, which
		 * are native windows), that never takes the keyboard (hot keys stay with the main window). */
		mixer_->callName = [](const QString &id) { /* «call:<stream id>» -> the call input's name */
			if (id == myobs::kZoomSinkId)
				return QString("Zoom");
			obs_source_t *call = myobs::Calls::Get().CallForSink(id.toStdString());
			return call ? TR("Main", "Call: %1").arg(obs_source_get_name(call)) : id;
		};
		mixer_->hide();
		inputs_->onInputsChanged = [this]() {
			if (mixer_)
				mixer_->Rebuild();
		};
		inputs_->onMixerToggled = [this](bool on) { ShowMixer(on); };
		mixer_->onClose = [this]() { ShowMixer(false); };
		mixer_->onPinned = [this](bool) { PlaceMixer(); };
		mixer_->onFloatOnTop = [this](bool) { PlaceMixer(); };
		mixer_->onPflSettings = [this]() { OpenSettings(appsettings::SettingsDialog::TabAudio); };
		connect(splitter_, &QSplitter::splitterMoved, this, [this]() {
			if (mixer_->Pinned() && mixer_->isVisible() && splitter_->sizes().size() > 1)
				QSettings().setValue("mixer/width", splitter_->sizes()[1]);
		});
		qApp->installEventFilter(this);
		ShowMixer(QSettings().value("mixer/open", false).toBool());
	}

	int MixerWidth() const { return std::max(360, QSettings().value("mixer/width", 640).toInt()); }

	void ShowMixer(bool on)
	{
		QSettings().setValue("mixer/open", on);
		inputs_->SetMixerButton(on);
		mixer_->setVisible(on);
		PlaceMixer();
		if (on && mixer_->isWindow()) {
			NoRoundCorners(mixer_);
			mixer_->raise();
		}
	}

	/* pinned: the right pane of the splitter; unpinned: a window of its own (FloatMixer) */
	void PlaceMixer()
	{
		const int w = MixerWidth();
		if (mixer_->Pinned()) {
			if (mixer_->parentWidget() != splitter_) {
				mixer_->setStyleSheet(mixerui::kMixerStyle);
				splitter_->addWidget(mixer_);
				splitter_->setStretchFactor(0, 1); /* a bigger window gives the room to the monitors */
				splitter_->setStretchFactor(1, 0);
				mixer_->setVisible(QSettings().value("mixer/open", false).toBool());
			}
			if (mixer_->isVisible()) {
				const int total = splitter_->width();
				splitter_->setSizes({std::max(200, total - w), w});
			}
		} else {
			FloatMixer();
		}
	}

	/* Unpinned: an ordinary window with a title bar - moved, resized, put on any monitor (Qt rescales it on a
	 * monitor of another scale); «On top» (mixer header): a tool window owned by the main window (always over it),
	 * else a window of its own in the taskbar. Its place is remembered (mixer/floatRect); a place on a monitor
	 * that is not connected any more puts it on the monitor of the MyOBS window. A top-level window maps the mouse
	 * itself, so every button and fader in it is clicked where it is drawn (a native CHILD window did not). */
	void FloatMixer()
	{
		const bool onTop = QSettings().value("mixer/floatOnTop", true).toBool();
		if (mixer_->isWindow() && floatOnTop_ == onTop)
			return;
		const bool open = QSettings().value("mixer/open", false).toBool();
		floatGuard_ = true; /* the moves of the change itself are not the operator's */
		mixer_->hide();
		mixer_->setParent(onTop ? this : nullptr, onTop ? Qt::Tool : Qt::Window);
		mixer_->setAttribute(Qt::WA_QuitOnClose, false); /* never keeps MyOBS running after its main window */
		mixer_->setAttribute(Qt::WA_ShowWithoutActivating, false);
		mixer_->setProperty("myobsHotkeys", true); /* hot keys work while the mixer window is active */
		mixer_->setWindowTitle(TR("Mixer", "Mixer — MyOBS"));
		/* without the main window as parent it has none of the main window's style: its own copy */
		mixer_->setStyleSheet(onTop ? QString(mixerui::kMixerStyle) : QString(kStyle) + mixerui::kMixerStyle);
		mixer_->setGeometry(FloatRect());
		floatOnTop_ = onTop;
		if (open) {
			mixer_->show();
			mixer_->raise();
		}
		NoRoundCorners(mixer_);
		floatGuard_ = false;
	}

	/* where the mixer window goes: its remembered place if a monitor still has its title bar, else the right
	 * side of the MyOBS window's monitor; never larger than the monitor it is on */
	QRect FloatRect() const
	{
		QRect r = QSettings().value("mixer/floatRect").toRect();
		QScreen *on = nullptr;
		if (r.isValid() && r.width() > 50 && r.height() > 50)
			for (QScreen *sc : QGuiApplication::screens())
				if (sc->availableGeometry().contains(QPoint(r.center().x(), r.top() + 8))) {
					on = sc;
					break;
				}
		if (!on) {
			on = screen() ? screen() : QGuiApplication::primaryScreen();
			const QRect a = on ? on->availableGeometry() : QRect(0, 0, 1280, 720);
			const int w = std::min(MixerWidth(), a.width() - 40);
			const int h = std::min(std::max(600, height() - 80), a.height() - 80);
			if (r.isValid())
				blog(LOG_INFO, "mixer window: its place %d,%d %dx%d is on no monitor now - put on the monitor of the MyOBS window", r.x(), r.y(),
				     r.width(), r.height());
			return QRect(a.right() - w - 20, a.top() + 50, w, h);
		}
		const QRect a = on->availableGeometry();
		r.setWidth(std::min(r.width(), a.width()));
		r.setHeight(std::min(r.height(), a.height() - 30));
		return r;
	}

	/* strict style: a window of the program is never rounded (Windows 11 rounds every window by default) */
	static void NoRoundCorners(QWidget *w)
	{
#ifdef _WIN32
		using SetAttr = HRESULT(WINAPI *)(HWND, DWORD, LPCVOID, DWORD);
		static SetAttr set = []() -> SetAttr {
			HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
			return dwm ? (SetAttr)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute") : nullptr;
		}();
		if (set && w->testAttribute(Qt::WA_WState_Created)) {
			const int doNotRound = 1; /* DWMWCP_DONOTROUND */
			set((HWND)w->winId(), 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &doNotRound, sizeof(doNotRound));
		}
#else
		(void)w;
#endif
	}

	void OpenSettings(int tab)
	{
		appsettings::SettingsDialog d(this, hooks_, hotkeys_);
		d.ShowTab(tab);
		d.exec();
	}

	void RefreshSwitch()
	{
		{
			uiwatch::Step step("switch state: input tiles");
			inputs_->Refresh();
		}
		if (mixer_) {
			uiwatch::Step step("switch state: mixer");
			mixer_->Refresh();
		}
		const int pv = switcher_->Preview(), pg = switcher_->Program();
		/* the picture follows the scene itself (an input removed or added keeps the count and index the
		 * same while the scene changes): title and picture always name the same input */
		obs_source_t *pvScene = PreviewPicture(); /* the input, or with overlays previewed over it */
		if (pvScene != shownScene_ || pv != shownPreview_ || switcher_->InputCount() != shownCount_) {
			shownPreview_ = pv;
			shownCount_ = switcher_->InputCount();
			shownScene_ = pvScene;
			preview_->SetSource(pvScene);
		}
		const QString pvName = QString::fromStdString(switcher_->InputName(pv));
		const QString pgName = QString::fromStdString(switcher_->InputName(pg));
		{
			uiwatch::Step step("switch state: clip bars");
			clipRow_->Refresh(switcher_->InputSource(pv), switcher_->InputSource(pg));
		}
		const QString pvTitle = pvName.isEmpty() ? "PREVIEW" : "PREVIEW  ·  " + pvName;
		const QString pgTitle = pgName.isEmpty() ? "PROGRAM" : "PROGRAM  ·  " + pgName;
		if (previewTitle_->text() != pvTitle || programTitle_->text() != pgTitle) {
			previewTitle_->setText(pvTitle);
			programTitle_->setText(pgTitle);
			for (AspectHolder *h : holders_) /* a longer name: the title row may take two lines over PROGRAM */
				h->Relayout();
		}
	}

	/* what PREVIEW shows: the Preview input, or (overlays previewed, vMix right click) the switcher's view of it
	 * with those overlay channels over it */
	obs_source_t *PreviewPicture() const
	{
		return switcher_->AnyOverlayPreview() ? switcher_->PreviewView() : switcher_->InputScene(switcher_->Preview());
	}

	QWidget *Monitor(QLabel *&label, SourceDisplay *display, const char *color)
	{
		label = new QLabel(this);
		label->setObjectName("monitorTitle");
		auto *frame = new QFrame(this);
		frame->setObjectName("monitorFrame");
		frame->setStyleSheet(QString("QFrame#monitorFrame { border: 2px solid %1; background:#0b0c0e; }").arg(color));
		auto *fl = new QVBoxLayout(frame);
		fl->setContentsMargins(2, 2, 2, 2);
		fl->addWidget(display);
		auto *holder = new AspectHolder(label, frame, this);
		holder->SetInset(4); /* border 2 + margin 2: the picture fills the frame in the project format */
		holders_.push_back(holder);
		return holder;
	}

	void Tick()
	{
		const bool visible = isVisible() && !isMinimized();
		obs_video_info ovi = {};
		if (obs_get_video_info(&ovi) && ovi.base_width && ovi.base_height)
			for (AspectHolder *h : holders_)
				h->SetAspect((double)ovi.base_width / ovi.base_height);
		{
			uiwatch::Step step("status: displays");
			FitMonitorRow();
			preview_->Sync(visible);
			program_->Sync(visible);
			inputs_->SyncDisplays(visible);
		}

		const double budget = ovi.fps_num ? 1000.0 * ovi.fps_den / ovi.fps_num : 0.0;
		const double renderMs = obs_get_average_frame_time_ns() / 1000000.0;
		const uint32_t total = obs_get_total_frames();
		const uint32_t lagged = obs_get_lagged_frames();
		video_t *video = obs_get_video();
		const uint32_t encSkipped = video ? video_output_get_skipped_frames(video) : 0;
		const bool bad = (budget > 0 && renderMs > budget * 0.8) || lagged > lastLagged_ || encSkipped > lastSkipped_;
		lastLagged_ = lagged;
		lastSkipped_ = encSkipped;
		load_->setObjectName(bad ? "loadBad" : "load");
		load_->style()->unpolish(load_);
		load_->style()->polish(load_);
		sys_.Sample(); /* measured on its own thread */
		{
			uiwatch::Step step("status: performance warnings");
			perf_.Sample(sys_, switcher_.get());
			metrics_.Sample(sys_, hangs_.Dumps()); /* one line a second for the whole show (metrics.hpp) */
			/* NDI / SRT outputs of «Вместе с «Эфиром» / «Записью»» that did not start: in the line and in «Аналитика» */
			const bool live = inputs_->Streams() && inputs_->Streams()->AnyOn();
			for (const QString &p : outputsui::FollowProblems(live, inputs_->Recording()))
				perf_.Note("output:" + p.section(QString::fromUtf8("»"), 0, 0), p,
					   TR("Perf", "The stream and the recording go on. Check the output in Settings → «NDI / SRT outputs», then press its Start button."));
		}
		{
			const QString line = perf_.Line();
			if (!line.isEmpty()) {
				const QRect r = load_->geometry();
				const int h = std::max(r.height(), perfWarn_->fontMetrics().lineSpacing() + 10);
				const QRect at(r.x(), r.bottom() + 1 - h, r.width(), h); /* over the load line, up from the window's bottom */
				if (perfWarn_->geometry() != at)
					perfWarn_->setGeometry(at);
				const QString shown = perfWarn_->fontMetrics().elidedText(line, Qt::ElideRight, std::max(60, r.width() - 24));
				if (perfWarn_->text() != shown)
					perfWarn_->setText(shown);
				const QString tip = perf_.Advice() + "\n\n" + TR("Perf", "Click: «Analytics» with every number.");
				if (perfWarn_->toolTip() != tip)
					perfWarn_->setToolTip(tip);
				perfWarn_->raise();
			}
			perfWarn_->setVisible(!line.isEmpty());
		}
		auto pct = [](double v) { return v < 0 ? QString("—") : QString("%1%").arg(v, 0, 'f', 0); };
		const bool hot = sys_.cpu > 90.0 || sys_.gpu > 90.0;
		if (hot && !bad) {
			load_->setObjectName("loadBad");
			load_->style()->unpolish(load_);
			load_->style()->polish(load_);
		}
		/* the same numbers as always; the card by its maker (its whole name in the tooltip) */
		const QString vendor = GpuVendor(gpu_);
		const QString fps = appsettings::FpsText(ovi.fps_num, ovi.fps_den); /* 29.97, not 29 */
		const QStringList full = {
			TR("Main", "CPU %1 (MyOBS %2)").arg(pct(sys_.cpu), pct(sys_.myobsCpu)),
			TR("Main", "GPU %1, encoder %2").arg(pct(sys_.gpu), pct(sys_.encoder)),
			vendor,
			TR("Main", "%1x%2 %3 fps").arg(ovi.base_width).arg(ovi.base_height).arg(fps),
			TR("Main", "render %1 / %2 ms").arg(renderMs, 0, 'f', 1).arg(budget, 0, 'f', 1),
			TR("Main", "render drops %1 of %2").arg(lagged).arg(total),
			TR("Main", "encoder drops %1").arg(encSkipped)};
		const QStringList shortParts = {
			TR("Main", "CPU %1 (%2)").arg(pct(sys_.cpu), pct(sys_.myobsCpu)),
			TR("Main", "GPU %1, enc %2").arg(pct(sys_.gpu), pct(sys_.encoder)),
			vendor,
			QString("%1x%2 %3").arg(ovi.base_width).arg(ovi.base_height).arg(fps),
			TR("Main", "rnd %1/%2 ms").arg(renderMs, 0, 'f', 1).arg(budget, 0, 'f', 1),
			TR("Main", "rnd drops %1/%2").arg(lagged).arg(total),
			TR("Main", "enc drops %1").arg(encSkipped)};
		FitLoadLine(full, shortParts);
		const QString tip = gpu_ + "\n" + full.join("\n");
		if (load_->toolTip() != tip)
			load_->setToolTip(tip);
		for (AspectHolder *h : holders_) /* the time on «● Запись» / «● Эфир» may have widened them */
			h->Relayout();
	}

	QString gpu_;
	std::unique_ptr<myobs::Switcher> switcher_;
	std::unique_ptr<mvui::Host> multiview_;
	std::unique_ptr<analytics::Dialog> analytics_;
	InputsPanel *inputs_ = nullptr;
	std::unique_ptr<outputsui::NdiControl> ndi_; /* NDI outputs (outputs_ui.hpp) */
	std::unique_ptr<outputsui::SrtControl> srt_; /* SRT outputs (outputs_ui.hpp) */
	std::unique_ptr<bondui::Control> bond_;       /* the bonding server (bond_ui.hpp) */
	std::unique_ptr<vcamui::Control> vcam_;      /* the virtual camera (vcam_ui.hpp) */
	QSplitter *splitter_ = nullptr;
	mixerui::MixerPanel *mixer_ = nullptr;
	int shownPreview_ = -2;
	int shownCount_ = -1;
	obs_source_t *shownScene_ = nullptr;
	QWidget *left_ = nullptr;
	QWidget *topRow_ = nullptr;
	clipsui::ClipRow *clipRow_ = nullptr;
	SourceDisplay *preview_ = nullptr;
	SourceDisplay *program_ = nullptr;
	QLabel *previewTitle_ = nullptr;
	QLabel *programTitle_ = nullptr;
	QLabel *load_ = nullptr;
	bool loadFits_ = true; /* the load line's whole text in one line (demo check) */
	QWidget *bottomBar_ = nullptr;
	QWidget *programCorner_ = nullptr;
	SysLoad sys_;
	perfmon::Monitor perf_;
	hangwatch::Watch hangs_;
	metrics::Recorder metrics_;
	QLabel *perfWarn_ = nullptr;
	std::vector<AspectHolder *> holders_;
	uint32_t lastLagged_ = 0;
	uint32_t lastSkipped_ = 0;
	bool demo_ = false;
	std::unique_ptr<stress::Runner> stress_; /* --stress (stress.hpp) */
	appsettings::Hooks hooks_;
	appsettings::HotkeyManager *hotkeys_ = nullptr;
	bool floatGuard_ = false; /* the mixer window is being made: its moves are not saved */
	bool floatOnTop_ = true;
	appsettings::MainMenu *menu_ = nullptr;
	projui::FileMenu *fileMenu_ = nullptr;
};

/* ---- one MyOBS at a time (per Windows user) ---- */

QString InstanceName()
{
	QString user = qEnvironmentVariable("USERNAME", qEnvironmentVariable("USER", "user"));
	return "MyOBS-single-instance-" + QString::number(qHash(user), 16);
}

/* a MyOBS already runs: it gets the project file (may be empty) and comes to the front; true = handed over */
bool HandToRunning(const QString &projectFile)
{
	QLocalSocket socket;
	socket.connectToServer(InstanceName());
	if (!socket.waitForConnected(700))
		return false;
#ifdef _WIN32
	AllowSetForegroundWindow(ASFW_ANY); /* the running one may bring its window to the front */
#endif
	socket.write((QDir::fromNativeSeparators(projectFile) + "\n").toUtf8());
	socket.waitForBytesWritten(1000);
	socket.waitForReadyRead(1000); /* «ok» */
	socket.disconnectFromServer();
	return true;
}

} // namespace

int main(int argc, char *argv[])
{
	/* Only the monitors and thumbnails get native windows (their swap chains). Without this Qt makes
	 * every sibling of a native widget native too: the buttons and labels of a tile became separate
	 * windows, which on a 150 % monitor got the wrong size (stripes of old pixels next to the
	 * monitors, buttons that react only on a part of their area, clicks lost). OBS Studio does the same. */
	QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
	QApplication app(argc, argv);
	QApplication::setApplicationName("MyOBS");
	{ /* window and taskbar icon (app/icons; the exe's own icon is in myobs.rc) */
		QIcon icon;
		for (int s : {16, 32, 48, 256})
			icon.addFile(QString(":/icons/myobs_%1.png").arg(s), QSize(s, s));
		QApplication::setWindowIcon(icon);
	}
	theme::ApplyDark(app);
	QString demoDir, language;
	bool demoVertical = false, smoke = false, demoDpi = false;
	QString demoSize; /* --demo-size <name>:<width>x<height>: the main window at a monitor's logical size */
	for (int i = 1; i < argc; i++) {
		if (QString(argv[i]) == "--demo-screenshots" && i + 1 < argc)
			demoDir = QString::fromLocal8Bit(argv[i + 1]);
		/* installer check (CI): the installed program starts with the demo inputs and ends by itself */
		if (QString(argv[i]) == "--smoke-test" && i + 1 < argc) {
			demoDir = QString::fromLocal8Bit(argv[i + 1]);
			smoke = true;
		}
		if (QString(argv[i]) == "--demo-vertical")
			demoVertical = true;
		if (QString(argv[i]) == "--demo-dpi") /* with QT_SCALE_FACTOR: the interface at 125 / 150 % */
			demoDpi = true;
		if (QString(argv[i]) == "--demo-size" && i + 1 < argc)
			demoSize = QString::fromLocal8Bit(argv[i + 1]);
		/* interface language for this start only (demo screenshots): en | ru | kk */
		if (QString(argv[i]) == "--lang" && i + 1 < argc)
			language = QString(argv[i + 1]);
	}
	QApplication::setOrganizationName(demoDir.isEmpty() ? "MyOBS" : "MyOBS-demo");
	/* the interface language (Settings → Interface), before any window; the demo is Russian unless --lang */
	i18n::Install(app, language.isEmpty() && !demoDir.isEmpty() ? QString("ru") : language, theme::InstallQtTexts);
	myobs::SetDefaultGuestLanguage(i18n::Current().toStdString()); /* the hint on a guest's page, unless a call has its own */
	dialogfit::Install(&app); /* every own window opens showing all its settings */
	OpenLog();
	blog(LOG_INFO, "MyOBS %s (beta), commit %s, interface %s", MYOBS_VERSION, MYOBS_COMMIT, i18n::Current().toUtf8().constData());
	if (!demoDir.isEmpty())
		demo::Prepare(QDir(demoDir).absolutePath(), demoVertical);

	/* the project (project.hpp): from the command line (a .myobs opened in Explorer), else the last one */
	QString projectFile, projectWarning;
	for (const QString &arg : QCoreApplication::arguments().mid(1)) /* Unicode paths (not argv) */
		if (arg.endsWith(".myobs", Qt::CaseInsensitive))
			projectFile = QFileInfo(arg).absoluteFilePath();
	/* --stress: the crash test runs on a copy of the project; the user's «last project» is given back at the end */
	const stress::Options stressOpts = demoDir.isEmpty() ? stress::Parse(QCoreApplication::arguments()) : stress::Options();
	const QString lastProjectBeforeStress = QSettings().value("project/last").toString();
	QString stressProject;
	if (!stressOpts.profile.isEmpty() && !stressOpts.valid()) {
		std::fprintf(stderr, "--stress: short | 2h | 12h\n");
		return 2;
	}
	if (stressOpts.valid()) {
		QLocalSocket probe;
		probe.connectToServer(InstanceName());
		if (probe.waitForConnected(500)) {
			blog(LOG_ERROR, "[stress] MyOBS already runs: close it first, the crash test needs the devices");
			std::fprintf(stderr, "MyOBS already runs: close it first\n");
			return 2;
		}
		stressProject = stress::PrepareProject(projectFile.isEmpty() ? lastProjectBeforeStress : projectFile);
		if (!QFile::exists(stressProject)) { /* no project yet (a first start): an empty one */
			QString err;
			proj::Model::Write(stressProject, myobs::ProjectData(), &err);
		}
		projectFile = stressProject;
	}
	/* a second start (or a double click on a .myobs while MyOBS runs): the running MyOBS takes it */
	std::unique_ptr<QLocalServer> instance;
	if (demoDir.isEmpty()) {
		if (!stressOpts.valid() && HandToRunning(projectFile)) {
			blog(LOG_INFO, "MyOBS already runs: %s handed to it, this start ends",
			     projectFile.isEmpty() ? "(no project)" : projectFile.toUtf8().constData());
			if (g_log)
				std::fclose(g_log);
			return 0;
		}
		instance = std::make_unique<QLocalServer>();
		instance->setSocketOptions(QLocalServer::UserAccessOption);
		if (!instance->listen(InstanceName())) {
			QLocalServer::removeServer(InstanceName()); /* a name left by a crashed start */
			if (!instance->listen(InstanceName()))
				blog(LOG_WARNING, "single instance: %s", instance->errorString().toUtf8().constData());
		}
	}
	proj::OpenAtStart(projectFile, demoDir.isEmpty() ? QString() : QDir(demoDir).absolutePath(), projectWarning);
	blog(LOG_INFO, "project: %s", proj::Store().Path().toUtf8().constData());

	/* plugins keep their own files here (the browser input: its profile and cache) */
	const QString pluginConfig =
		QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/MyOBS/plugin_config";
	QDir().mkpath(pluginConfig);
	if (!obs_startup(i18n::ObsLocale(), QDir::toNativeSeparators(pluginConfig).toUtf8().constData(), nullptr)) {
		QMessageBox::critical(nullptr, "MyOBS", TR("Main", "The engine did not start."));
		return 1;
	}
	/* plugins (calls) hand some work to the UI thread: run it in the Qt event loop */
	obs_set_ui_task_handler([](obs_task_t task, void *param, bool wait) {
		auto run = [task, param]() { task(param); };
		if (QThread::currentThread() == qApp->thread())
			run();
		else
			QMetaObject::invokeMethod(qApp, run, wait ? Qt::BlockingQueuedConnection : Qt::QueuedConnection);
	});

	QSettings settings;
	std::string gpu = "default";
	uint32_t adapter = 0;
#ifdef _WIN32
	adapter = MyOBSGpu::ResolveRenderAdapter(settings.value("video/renderGpu").toString().toStdString(), gpu);
	settings.setValue("video/renderGpu", QString::fromStdString(gpu));
#endif


	/* project format and sample rate: Файл → Настройки (applied at start) */
	const appcfg::VideoFormat format = appcfg::LoadVideo();
	obs_video_info ovi = {};
	ovi.graphics_module = "libobs-d3d11";
	ovi.fps_num = format.fpsNum;
	ovi.fps_den = format.fpsDen;
	ovi.base_width = ovi.output_width = format.width;
	ovi.base_height = ovi.output_height = format.height;
	ovi.output_format = VIDEO_FORMAT_NV12;
	ovi.adapter = adapter;
	ovi.gpu_conversion = true;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_PARTIAL;
	ovi.scale_type = OBS_SCALE_BICUBIC;
	const int video = obs_reset_video(&ovi);
	if (video != OBS_VIDEO_SUCCESS) {
		QMessageBox::critical(nullptr, "MyOBS", TR("Main", "Video did not start (code %1).").arg(video));
		obs_shutdown();
		return 1;
	}
	{ /* the canvas changed since the last start (size, «Вертикальный»): hand-placed layers keep their place */
		const int moved = appcfg::FitPlacementsToCanvas(format.width, format.height);
		blog(LOG_INFO, "[MyOBS] project format %ux%u, %u/%u fps%s", format.width, format.height, format.fpsNum, format.fpsDen,
		     moved ? (", " + std::to_string(moved) + " layer position(s) moved to the new canvas").c_str() : "");
	}
	obs_audio_info ai = {};
	ai.samples_per_sec = appcfg::LoadSampleRate();
	ai.speakers = SPEAKERS_STEREO;
	obs_reset_audio(&ai);

	{ /* browser input: GPU texture sharing (the plugin itself turns it off on adapters it cannot use) */
		obs_data_t *priv = obs_data_create();
		obs_data_set_bool(priv, "BrowserHWAccel", settings.value("browser/hwAccel", true).toBool());
		obs_apply_private_data(priv);
		obs_data_release(priv);
	}
	myobs::LoadPlugins();
	crashdump::Install(g_crashDir, g_logFile); /* ours again, whatever a module put in place */
	myobs::RegisterTitleSource(); /* «Титр» / «Таймер» inputs (after the text modules) */
	myobs::RegisterZoomSource();  /* «Zoom» inputs (the bridge program: bridges/zoom) */
	obs_log_loaded_modules();
	if (!demoDir.isEmpty())
		demo::RegisterSources();

	int result = 0;
	{
		auto window = std::make_unique<MainWindow>(gpu);
		window->SetDemo(!demoDir.isEmpty());
		if (instance) {
			MainWindow *w = window.get();
			QObject::connect(instance.get(), &QLocalServer::newConnection, w, [w, server = instance.get()]() {
				while (QLocalSocket *c = server->nextPendingConnection()) {
					QObject::connect(c, &QLocalSocket::disconnected, c, &QObject::deleteLater);
					QObject::connect(c, &QLocalSocket::readyRead, w, [w, c]() {
						if (!c->canReadLine())
							return;
						const QString file = QString::fromUtf8(c->readLine()).trimmed();
						c->write("ok\n");
						c->flush();
						blog(LOG_INFO, "another start of MyOBS: %s",
						     file.isEmpty() ? "bring to front" : file.toUtf8().constData());
						/* after this event: the question is a modal dialog */
						QTimer::singleShot(0, w, [w, file]() { w->OpenFromOtherStart(file); });
					});
				}
			});
		}
		if (smoke) {
			window->resize(1280, 800);
			QTimer::singleShot(4000, window.get(), [w = window.get()]() {
				blog(LOG_INFO, "smoke test: ok (window shown: %d, %dx%d)", (int)w->isVisible(), w->width(), w->height());
				QApplication::quit();
			});
		} else if (!demoDir.isEmpty() && !demoSize.isEmpty()) {
			/* a monitor larger than the CI screen (4K at 150 % = 2560 x 1440 logical): drawn, not mapped */
			const QString name = demoSize.section(':', 0, 0);
			const QStringList wh = demoSize.section(':', 1).split('x');
			const QSize size(wh.value(0).toInt(), wh.value(1).toInt());
			window->setAttribute(Qt::WA_DontShowOnScreen);
			window->resize(size.isValid() && !size.isEmpty() ? size : QSize(1920, 1009));
			window->RunDemoSize(QDir(demoDir).absolutePath(), name);
		} else if (!demoDir.isEmpty() && demoDpi) {
			/* on the screen as a whole (Windows' own mouse clicks need it): as large as the screen allows */
			const QRect avail = QGuiApplication::primaryScreen() ? QGuiApplication::primaryScreen()->availableGeometry()
									   : QRect(0, 0, 1600, 980);
			window->setGeometry(QRect(avail.topLeft() + QPoint(8, 32),
						  QSize(std::min(1600, avail.width() - 16), std::min(980, avail.height() - 40))));
			window->RunDemoDpi(QDir(demoDir).absolutePath());
		} else if (!demoDir.isEmpty()) {
			if (demoVertical) { /* a portrait 1080x1920 monitor, larger than the CI screen: not mapped */
				window->setAttribute(Qt::WA_DontShowOnScreen);
				window->resize(1080, 1920);
			} else {
				window->resize(1600, 980);
			}
			window->RunDemo(QDir(demoDir).absolutePath(), demoVertical);
		}
		window->show();
		if (!projectWarning.isEmpty() && demoDir.isEmpty() && !stressOpts.valid())
			QTimer::singleShot(0, window.get(), [w = window.get(), projectWarning]() {
				QMessageBox::warning(w, TR("Main", "Project"), projectWarning);
			});
		if (stressOpts.valid())
			QTimer::singleShot(5000, window.get(), [w = window.get(), stressOpts]() { w->RunStress(stressOpts); });
		result = app.exec();
		if (stressOpts.valid()) {
			proj::Store().Save();
			QSettings s;
			s.setValue("project/last", lastProjectBeforeStress);
			QStringList recent = s.value("project/recent").toStringList();
			recent.removeAll(QDir::fromNativeSeparators(stressProject));
			s.setValue("project/recent", recent);
		}
		if (instance)
			instance->close(); /* a restarted MyOBS becomes the one that runs */
	} /* displays go before the engine */
	instance.reset();

	myobs::ZoomShutdown(); /* the return view and the Zoom bridge (it leaves the meeting) */
	obs_shutdown();
	if (g_log)
		std::fclose(g_log);
	g_log = nullptr;
	/* «Сохранить и перезапустить»: the new copy starts once this one has let go of the devices */
	if (appcfg::RestartRequested())
		QProcess::startDetached(QCoreApplication::applicationFilePath(), {});
	return result;
}
