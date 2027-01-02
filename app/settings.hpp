/* «Настройки» window, the menu bar (Файл / Эфир / Справка), «О программе» and the hot keys.
 *
 * «Проект»: frame size, «Вертикальный» (width and height change places), frame rate (exact fractions,
 * core/projectformat.hpp), «Вписывание по умолчанию» of new inputs. The format, render GPU and sample
 * rate are applied by a restart of the program, only after the operator confirms it (a warning when
 * the stream, the recording or NDI / SRT outputs run): the engine refuses obs_reset_video while any
 * output runs, and the render GPU can only be chosen when the engine starts. After the restart every
 * part reads the new format from the engine (clips, transitions in ms, timers, encoders, NDI, SRT,
 * recording, sound); hand-placed layers move to the new canvas (appcfg::FitPlacementsToCanvas).
 * Recording settings apply to the next recording; hot keys apply at once.
 *
 * Hot keys are application-wide QShortcuts that are live only while the main window is the active
 * window and no text field has the focus: dialogs, menus and typing keep their keys. */
#pragma once

#include "soundstate.hpp"

#include "i18n.hpp"

#include <obs.hpp>

#include "appconfig.hpp"
#include "hotkeys.hpp"
#include "midi_ui.hpp"
#include "control.hpp"
#include "recorder.hpp"
#include "streams.hpp"
#include "outputs_ui.hpp"
#include "bond_ui.hpp"
#include "hwadapter.hpp"
#include "props.hpp" /* RowLabel */
#include "devices.hpp"
#ifdef _WIN32
#include "gpu.hpp"
#endif

#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTabWidget>
#include <QTextEdit>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>

#include <functional>
#include <map>
#include <vector>

#ifndef MYOBS_VERSION
#define MYOBS_VERSION "0.1.0"
#endif
#ifndef MYOBS_COMMIT
#define MYOBS_COMMIT ""
#endif

namespace appsettings {

inline const char *kRepoUrl = "https://github.com/ushtozhish/myobs";

inline const char *kDialogStyle = R"(
QDialog#settingsDialog, QDialog#settingsDialog QScrollArea, QDialog#settingsDialog QScrollArea > QWidget > QWidget { background: #1b1d21; color: #d8dade; }
QDialog#settingsDialog QLabel, QDialog#settingsDialog QCheckBox { color: #d8dade; }
QDialog#settingsDialog QLabel#settingsNote { color: #8a8f97; }
QDialog#settingsDialog QLabel#settingsWarn { color: #f28c1e; }
QDialog#settingsDialog QTabBar::tab { background: #22252a; color: #c9ccd1; border: 1px solid #33373e; padding: 5px 12px; }
QDialog#settingsDialog QTabBar::tab:selected { background: #2a2e34; border-bottom: 2px solid #f28c1e; }
QDialog#settingsDialog QLineEdit, QDialog#settingsDialog QComboBox, QDialog#settingsDialog QSpinBox { background: #15171a; color: #d8dade; border: 1px solid #33373e; padding: 3px; }
QDialog#settingsDialog QComboBox QAbstractItemView { background: #15171a; color: #d8dade; selection-background-color: #4a2c0c; }
QDialog#settingsDialog QPushButton { background: #22252a; color: #d8dade; border: 1px solid #33373e; padding: 5px 12px; }
QDialog#settingsDialog QPushButton:hover { background: #2a2e34; }
QDialog#settingsDialog QPushButton:disabled, QDialog#settingsDialog QSpinBox:disabled { color: #5a5f67; }
)";

inline const char *kMenuStyle = R"(
QMenuBar#mainMenu { background: #15171a; color: #d8dade; }
QMenuBar#mainMenu::item { padding: 3px 10px; background: transparent; }
QMenuBar#mainMenu::item:selected { background: #2a2e34; }
QMenu { background: #1d2024; color: #d8dade; border: 1px solid #33373e; }
QMenu::item { padding: 4px 24px 4px 16px; }
QMenu::item:selected { background: #4a2c0c; }
QMenu::separator { height: 1px; background: #33373e; margin: 4px 6px; }
)";

inline QString LogFolder()
{
	return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/MyOBS/logs";
}

/* What the main window lends to the menu, the hot keys and the settings window. */
struct Hooks {
	std::function<void()> cut, fade, toggleRecord, screensOff, quit;
	std::function<void(int)> previewInput, programInput; // 0-based input
	std::function<bool()> recording;
	std::function<bool()> streaming; // any platform on
	std::function<void()> restart;      // stop everything, start the program again
	std::function<void()> hotkeysChanged;
	std::function<void()> audioChanged; // Звук: the PFL monitoring device changed
	std::function<int(const QString &)> fitAllInputs; // «Применить ко всем входам»: fit / fill / stretch; inputs changed
	std::function<QStringList()> runningOutputs;      // what a restart interrupts (stream, recording, NDI / SRT outputs)
};

/* ---- hot keys ---- */

class HotkeyManager : public QObject {
public:
	HotkeyManager(QWidget *window, Hooks hooks) : QObject(window), window_(window), hooks_(std::move(hooks))
	{
		connect(qApp, &QApplication::focusChanged, this, [this]() { UpdateEnabled(); });
		connect(qApp, &QGuiApplication::focusWindowChanged, this, [this]() { UpdateEnabled(); });
		Reload();
	}

	void Reload()
	{
		for (QShortcut *s : shortcuts_)
			delete s;
		shortcuts_.clear();
		/* the bindings of Settings → Hotkeys (hotkeys.hpp): key -> command line of the command bus */
		for (const hotkeys::Binding &b : hotkeys::Load()) {
			auto *s = new QShortcut(b.key, window_);
			s->setContext(Qt::ApplicationShortcut);
			s->setAutoRepeat(b.line.startsWith("clip/nudge")); /* a held arrow steps on through the clip */
			const QString line = b.line;
			s->setProperty("myobsLine", line); /* WouldFire(): the demo checks which keys stand back */
			connect(s, &QShortcut::activated, this, [this, line]() {
				if (Allowed())
					Run(line);
			});
			shortcuts_.push_back(s);
		}
		UpdateEnabled();
	}

	/* the demo check: would the hot key of this command line fire right now (with the focus as it is)? */
	bool WouldFire(const QString &line) const
	{
		for (QShortcut *s : shortcuts_)
			if (s->property("myobsLine").toString() == line)
				return s->isEnabled();
		return false;
	}

	/* while the settings window records keys */
	void Suspend(bool on)
	{
		suspended_ = on;
		UpdateEnabled();
	}

private:
	/* keys a focused control moves with itself: arrows, Home / End, Page up / down. The Preview clip keys
	 * (core/editkeys.hpp: Left / Right / Home / End) are application shortcuts, and a shortcut is taken
	 * before the focused widget sees the key - so a grabbed fader or knob would stop moving with the
	 * arrows. Those shortcuts are switched off for as long as such a control holds the focus; every other
	 * hot key (Ctrl+Space = CUT, Space = clip play / pause, Enter = FADE) keeps working. */
	static bool NavigationKey(const QKeySequence &k)
	{
		if (k.count() != 1)
			return false;
		switch (k[0].key()) {
		case Qt::Key_Left:
		case Qt::Key_Right:
		case Qt::Key_Up:
		case Qt::Key_Down:
		case Qt::Key_Home:
		case Qt::Key_End:
		case Qt::Key_PageUp:
		case Qt::Key_PageDown:
			return true;
		default:
			return false;
		}
	}

	/* a fader (audiowidgets.hpp), a knob (knob.hpp), a slider or a list with the focus: they mark
	 * themselves with the property «myobsNavKeys» (sliders and lists are Qt's own) */
	static bool NavigationFocus()
	{
		QWidget *f = QApplication::focusWidget();
		if (!f)
			return false;
		for (QWidget *w = f; w; w = w->parentWidget()) {
			if (w->property("myobsNavKeys").toBool())
				return true;
			if (w->isWindow())
				break;
		}
		return qobject_cast<QAbstractSlider *>(f) || qobject_cast<QAbstractItemView *>(f);
	}

	static bool TextFocus()
	{
		QWidget *f = QApplication::focusWidget();
		if (!f)
			return false;
		if (auto *combo = qobject_cast<QComboBox *>(f))
			return combo->isEditable();
		return qobject_cast<QLineEdit *>(f) || qobject_cast<QAbstractSpinBox *>(f) || qobject_cast<QTextEdit *>(f) ||
		       qobject_cast<QPlainTextEdit *>(f) || qobject_cast<QKeySequenceEdit *>(f);
	}

	/* the main window, or a window that shows the show (multiview): no dialog, menu or text field */
	bool Allowed() const
	{
		QWidget *active = QApplication::activeWindow();
		const bool ours = active && (active == window_ || active->property("myobsHotkeys").toBool());
		return !suspended_ && ours && !QApplication::activePopupWidget() && !QApplication::activeModalWidget() &&
		       !TextFocus();
	}

	void UpdateEnabled()
	{
		const bool on = Allowed();
		const bool nav = on && NavigationFocus(); /* a fader / knob / slider / list holds the focus */
		for (QShortcut *s : shortcuts_)
			s->setEnabled(on && !(nav && NavigationKey(s->key())));
	}

	void Run(const QString &line)
	{
		if (!myobs::Commands().RunLine(line.toStdString()))
			blog(LOG_WARNING, "hot key: «%s» not done", line.toUtf8().constData());
	}

	QWidget *window_;
	Hooks hooks_;
	std::vector<QShortcut *> shortcuts_;
	bool suspended_ = false;
};

/* ---- helpers for the settings pages ---- */

inline QLabel *Note(const QString &text, QWidget *parent)
{
	auto *l = new QLabel(text, parent);
	l->setWordWrap(true);
	l->setObjectName("settingsNote");
	return l;
}

inline void Narrow(QComboBox *c)
{
	c->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	c->setMinimumContentsLength(14);
	c->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

/* a page that scrolls down but never sideways */
inline QWidget *Page(QWidget *content, QWidget *parent)
{
	auto *scroll = new QScrollArea(parent);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	scroll->setWidget(content);
	/* the window grows to the page's narrowest layout: nothing is cut on the right */
	scroll->setMinimumWidth(content->minimumSizeHint().width() + scroll->verticalScrollBar()->sizeHint().width() + 4);
	return scroll;
}

inline QFormLayout *Form(QWidget *w)
{
	auto *f = new QFormLayout(w);
	f->setRowWrapPolicy(QFormLayout::WrapLongRows);
	f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	f->setLabelAlignment(Qt::AlignLeft);
	return f;
}

/* frame sizes of the list (landscape; «Вертикальный» turns them) */
struct SizePreset {
	const char *title;
	uint32_t w, h;
};

inline const std::vector<SizePreset> &SizePresets()
{
	static const std::vector<SizePreset> list = {
		{"Full HD", 1920, 1080}, {"HD", 1280, 720}, {"QHD", 2560, 1440}, {"4K UHD", 3840, 2160}};
	return list;
}

inline QString SizeTitle(const SizePreset &p, bool vertical)
{
	const uint32_t w = vertical ? p.h : p.w, h = vertical ? p.w : p.h;
	return QString("%1×%2 (%3)").arg(w).arg(h).arg(QString::fromUtf8(p.title));
}

inline QString FpsText(uint32_t num, uint32_t den)
{
	if (!num || !den)
		return "0";
	if (den == 1)
		return QString::number(num);
	const int i = myobs::projfmt::RateIndex(num, den);
	return i >= 0 ? QString::fromUtf8(myobs::projfmt::Rates()[(size_t)i].title) : QString::number((double)num / den, 'f', 3);
}

/* the frame rates of a project: the whole list, the current one chosen (a rate of an older project that is
 * not in the list is added at the end) */
inline void FillRates(QComboBox *c, uint32_t num, uint32_t den)
{
	c->clear();
	const auto &rates = myobs::projfmt::Rates();
	for (size_t i = 0; i < rates.size(); i++) {
		const auto &r = rates[i];
		QString text = QString::fromUtf8(r.title) + TR("Settings", " fps");
		if (r.den == 1001)
			text += QString(" (%1/%2)").arg(r.num).arg(r.den);
		c->addItem(text, (int)i);
	}
	int at = myobs::projfmt::RateIndex(num, den);
	if (at < 0 && num && den) {
		c->addItem(FpsText(num, den) + TR("Settings", " fps"), QVariant::fromValue(QPoint((int)num, (int)den)));
		at = c->count() - 1;
	}
	c->setCurrentIndex(std::max(0, at));
}

inline bool RateOf(const QComboBox *c, uint32_t &num, uint32_t &den)
{
	const QVariant v = c->currentData();
	if (v.metaType().id() == QMetaType::QPoint) {
		num = (uint32_t)v.toPoint().x();
		den = (uint32_t)v.toPoint().y();
		return num && den;
	}
	const int i = v.toInt();
	if (i < 0 || i >= (int)myobs::projfmt::Rates().size())
		return false;
	num = myobs::projfmt::Rates()[(size_t)i].num;
	den = myobs::projfmt::Rates()[(size_t)i].den;
	return true;
}

/* «Картинка в кадре» / «Вписывание по умолчанию»: the same words as in the input's properties */
inline void FillFitModes(QComboBox *c, const QString &current)
{
	c->addItem(TR("Properties", "Fit — the whole picture, bands where the format differs"), "fit");
	c->addItem(TR("Properties", "Fill — fills the frame, the edges are cropped"), "fill");
	c->addItem(TR("Properties", "Stretch — fills the frame out of proportion"), "stretch");
	c->setCurrentIndex(std::max(0, c->findData(current)));
}

/* ---- the settings window ---- */

class SettingsDialog : public QDialog {
public:
	SettingsDialog(QWidget *parent, Hooks hooks, HotkeyManager *hotkeys)
		: QDialog(parent), hooks_(std::move(hooks)), hotkeys_(hotkeys)
	{
		setWindowTitle(TR("Settings", "Settings — MyOBS"));
		setObjectName("settingsDialog");
		setStyleSheet(kDialogStyle);
		auto *root = new QVBoxLayout(this);
		tabs_ = new QTabWidget(this);
		tabs_->setDocumentMode(true);
		tabs_->addTab(Page(VideoPage(), this), TR("Settings", "Project"));
		tabs_->addTab(Page(RecordPage(), this), TR("Settings", "Recording"));
		streamPage_ = new appstreams::StreamSettingsPage(this);
		tabs_->addTab(Page(streamPage_, this), TR("Settings", "Stream"));
		tabs_->addTab(Page(AudioPage(), this), TR("Settings", "Sound"));
		tabs_->addTab(Page(HotkeysPage(), this), TR("Settings", "Hotkeys"));
		tabs_->addTab(Page(MidiPage(), this), "MIDI");
		outputsPage_ = new outputsui::OutputsPage(this);
		outputsTab_ = tabs_->addTab(Page(outputsPage_, this), TR("Settings", "Outputs")); /* virtual camera, NDI, SRT */
		bondPage_ = new bondui::BondPage(this);
		bondPage_->onOpenStream = [this]() { tabs_->setCurrentIndex(TabStream); }; /* one list of platforms: «Стрим»'s */
		bondTab_ = tabs_->addTab(Page(bondPage_, this), TR("Settings", "Bonding")); /* the bonding server (VPS) */
		control_ = new control::ControlPage(this);
		controlTab_ = tabs_->addTab(Page(control_, this), "OSC");
		interfaceTab_ = tabs_->addTab(Page(InterfacePage(), this), TR("Settings", "Interface"));
		root->addWidget(tabs_, 1);

		restartNote_ = Note("", this);
		restartNote_->setObjectName("settingsWarn");
		restartNote_->hide();
		root->addWidget(restartNote_);

		auto *bottom = new QHBoxLayout();
		restartBtn_ = new QPushButton(TR("Settings", "Save and restart"), this);
		restartBtn_->setToolTip(TR("Settings", "Save the settings and restart MyOBS with the new format"));
		restartBtn_->setAutoDefault(false);
		restartBtn_->hide();
		connect(restartBtn_, &QPushButton::clicked, this, [this]() { SaveAndRestart(); });
		bottom->addWidget(restartBtn_);
		bottom->addStretch(1);
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply, this);
		bb->button(QDialogButtonBox::Ok)->setText(TR("Settings", "OK"));
		bb->button(QDialogButtonBox::Cancel)->setText(TR("Settings", "Cancel"));
		bb->button(QDialogButtonBox::Apply)->setText(TR("Settings", "Apply"));
		for (QAbstractButton *b : bb->buttons())
			if (auto *pb = qobject_cast<QPushButton *>(b))
				pb->setAutoDefault(false);
		connect(bb, &QDialogButtonBox::accepted, this, [this]() {
			if (!Save())
				return;
			if (VideoChanged() || GpuOrRateChanged()) { /* a new format: now (after a question) or at the next start */
				SaveAndRestart(true);
				return;
			}
			accept();
		});
		connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
		connect(bb->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, [this]() { Save(); });
		bottom->addWidget(bb);
		root->addLayout(bottom);

		UpdateRestartNote();
		if (hotkeys_)
			hotkeys_->Suspend(true);
		resize(720, 640);
	}

	~SettingsDialog() override
	{
		if (hotkeys_)
			hotkeys_->Suspend(false);
	}

	void ShowTab(int index) { tabs_->setCurrentIndex(index); }
	hotkeys::HotkeysPage *Hotkeys() const { return hotkeysPage_; }
	void ShowControl() { tabs_->setCurrentIndex(controlTab_); } /* «OSC»: commands, OSC */
	void ShowInterface() { tabs_->setCurrentIndex(interfaceTab_); } /* language */
	void ShowOutputs() { tabs_->setCurrentIndex(outputsTab_); } /* «Выходы»: virtual camera, NDI, SRT */
	void ShowBonding() { tabs_->setCurrentIndex(bondTab_); }   /* «Бондинг»: the bonding server */
	bondui::BondPage *Bonding() const { return bondPage_; }
	outputsui::OutputsPage *Outputs() const { return outputsPage_; }
	enum Tab { TabVideo = 0, TabRecord = 1, TabStream = 2, TabAudio = 3, TabHotkeys = 4, TabMidi = 5 };
	midiui::MidiPage *Midi() const { return midiPage_; }

private:
	/* ---- Проект: frame size, «Вертикальный», frame rate, «Вписывание по умолчанию», GPU ---- */
	QWidget *VideoPage()
	{
		auto *w = new QWidget(this);
		w->setObjectName("projectPage");
		auto *f = Form(w);
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		running_ = appcfg::LoadVideo();
		if (ovi.base_width) {
			running_.width = ovi.base_width;
			running_.height = ovi.base_height;
			running_.fpsNum = ovi.fps_num;
			running_.fpsDen = ovi.fps_den;
		}
		const appcfg::VideoFormat saved = appcfg::LoadVideo();
		f->addRow(Note(TR("Settings", "Project: <b>%1</b> — %2 (saved automatically; File → New / Open / Save as)")
				       .arg(proj::Store().Name().toHtmlEscaped(),
					    QDir::toNativeSeparators(proj::Store().Path()).toHtmlEscaped()),
			       w));
		auto *now = Note(TR("Settings", "Running now: <b>%1×%2, %3 fps</b>")
					 .arg(running_.width)
					 .arg(running_.height)
					 .arg(FpsText(running_.fpsNum, running_.fpsDen)),
				 w);
		now->setObjectName("projectRunning");
		f->addRow(now);

		/* frame size + «Вертикальный» in one row; the custom size under it */
		auto *sizeHost = new QWidget(w);
		auto *sl = new QHBoxLayout(sizeHost);
		sl->setContentsMargins(0, 0, 0, 0);
		size_ = new QComboBox(sizeHost);
		size_->setObjectName("projectSize");
		Narrow(size_);
		vertical_ = new QPushButton(TR("Settings", "Vertical"), sizeHost);
		vertical_->setObjectName("projectVertical");
		vertical_->setCheckable(true);
		vertical_->setAutoDefault(false);
		vertical_->setToolTip(TR("Settings", "Width and height change places: 1920×1080 ⇄ 1080×1920 (for any size)"));
		vertical_->setStyleSheet("QPushButton:checked { background: #4a2c0c; border-color: #f28c1e; }");
		vertical_->setChecked(saved.Vertical());
		sl->addWidget(size_, 1);
		sl->addWidget(vertical_);
		f->addRow(RowLabel(TR("Settings", "Frame size"), w), sizeHost);

		customHost_ = new QWidget(w);
		auto *cl = new QHBoxLayout(customHost_);
		cl->setContentsMargins(0, 0, 0, 0);
		width_ = new QSpinBox(customHost_);
		width_->setObjectName("projectWidth");
		width_->setRange(64, 7680);
		width_->setSingleStep(2);
		width_->setValue((int)saved.width);
		height_ = new QSpinBox(customHost_);
		height_->setObjectName("projectHeight");
		height_->setRange(64, 7680);
		height_->setSingleStep(2);
		height_->setValue((int)saved.height);
		cl->addWidget(width_);
		cl->addWidget(new QLabel("×", customHost_));
		cl->addWidget(height_);
		cl->addStretch(1);
		f->addRow(RowLabel(TR("Settings", "Custom size"), w), customHost_);
		FillSizes(saved);
		connect(size_, &QComboBox::currentIndexChanged, this, [this]() {
			SyncCustom();
			UpdateRestartNote();
		});
		connect(vertical_, &QPushButton::toggled, this, [this](bool on) {
			/* the size list stands up / lies down; a custom size: width and height change places */
			const int keep = size_->currentData().toInt();
			{
				const QSignalBlocker b1(size_), b2(width_), b3(height_);
				const int cw = width_->value(), ch = height_->value();
				if ((ch > cw) != on && cw != ch) {
					width_->setValue(ch);
					height_->setValue(cw);
				}
				for (int i = 0; i < size_->count(); i++) {
					const int p = size_->itemData(i).toInt();
					if (p >= 0)
						size_->setItemText(i, SizeTitle(SizePresets()[(size_t)p], on));
				}
				size_->setCurrentIndex(std::max(0, size_->findData(keep)));
			}
			UpdateRestartNote();
		});
		connect(width_, &QSpinBox::valueChanged, this, [this]() { UpdateRestartNote(); });
		connect(height_, &QSpinBox::valueChanged, this, [this]() { UpdateRestartNote(); });
		SyncCustom();

		fps_ = new QComboBox(w);
		fps_->setObjectName("projectFps");
		Narrow(fps_);
		FillRates(fps_, saved.fpsNum, saved.fpsDen);
		connect(fps_, &QComboBox::currentIndexChanged, this, [this]() { UpdateRestartNote(); });
		f->addRow(RowLabel(TR("Settings", "Frame rate"), w), fps_);
		f->addRow(Note(TR("Settings", "One format per project. 29.97, 59.94 and 23.976 are exact (30000/1001, 60000/1001, 24000/1001). After a new size every input is fitted into the whole frame again (a picture in the centre stays in the centre); layers placed by hand keep their place relative to the frame; titles keep their corner; tiles, multiview and screens follow the new format."),
			       w));

		/* «Вписывание по умолчанию»: «Картинка в кадре» of every input added from now on */
		auto *fitHost = new QWidget(w);
		auto *fl = new QVBoxLayout(fitHost);
		fl->setContentsMargins(0, 0, 0, 0);
		defaultFit_ = new QComboBox(fitHost);
		defaultFit_->setObjectName("projectDefaultFit");
		Narrow(defaultFit_);
		FillFitModes(defaultFit_, appcfg::DefaultFit());
		fl->addWidget(defaultFit_);
		auto *fitAll = new QPushButton(TR("Settings", "Apply to all inputs"), fitHost);
		fitAll->setObjectName("projectFitAll");
		fitAll->setAutoDefault(false);
		fitAll->setToolTip(TR("Settings", "Sets this «Picture in the frame» on every input of the project (asks first)"));
		auto *fitRow = new QHBoxLayout();
		fitRow->addWidget(fitAll);
		fitRow->addStretch(1);
		fl->addLayout(fitRow);
		connect(fitAll, &QPushButton::clicked, this, [this]() { FitAllInputs(); });
		f->addRow(RowLabel(TR("Settings", "Default picture in the frame"), w), fitHost);
		f->addRow(Note(TR("Settings", "For inputs added from now on; each input keeps its own choice in its properties («Picture in the frame»)."), w));

		gpu_ = new QComboBox(w);
		Narrow(gpu_);
		const QString savedGpu = QSettings().value("video/renderGpu").toString();
		runningGpu_ = savedGpu;
#ifdef _WIN32
		for (const MyOBSGpu::Adapter &a : MyOBSGpu::Enumerate()) {
			if (a.software || a.integrated)
				continue;
			const QString name = QString::fromStdString(a.nameUtf8);
			if (gpu_->findData(name) >= 0)
				continue;
			gpu_->addItem(TR("Settings", "%1 (%2 GB)").arg(name).arg(a.dedicated / (1024.0 * 1024 * 1024), 0, 'f', 0), name);
		}
#endif
		if (gpu_->count() == 0)
			gpu_->addItem(savedGpu.isEmpty() ? TR("Settings", "Default GPU") : savedGpu, savedGpu);
		gpu_->setCurrentIndex(std::max(0, gpu_->findData(savedGpu)));
		connect(gpu_, &QComboBox::currentIndexChanged, this, [this]() { UpdateRestartNote(); });
		f->addRow(RowLabel(TR("Settings", "Render GPU"), w), gpu_);
		{ /* which card draws now (libobs' adapter) and every card of the computer */
			const int now = myobs::hw::RenderAdapter();
			QStringList cards;
			for (const myobs::hw::Adapter &a : myobs::hw::Adapters())
				cards << QString::fromStdString(a.name) + (a.index == now ? TR("Settings", " — draws the program now") : QString());
			auto *drawing = Note(TR("Settings", "Graphics cards: %1. Which card decodes video: in the properties of SRT / URL inputs, clips and calls («Decode video on»).")
						     .arg(cards.isEmpty() ? QString::fromStdString(myobs::hw::AdapterName(now)) : cards.join("; ")),
					     w);
			drawing->setObjectName("renderGpuNow");
			f->addRow(drawing);
		}
		f->addRow(Note(TR("Settings", "Rendering always runs on a discrete GPU; the integrated one is not in the list."), w));
		f->addRow(Note(TR("Settings", "A new size, frame rate or GPU is applied by a restart of MyOBS (a few seconds), only after you confirm it; the project opens again as it was. The engine cannot change the format while recording, the stream, calls, NDI or screen outputs run."),
			       w));
		return w;
	}

	void FillSizes(const appcfg::VideoFormat &v)
	{
		const bool vertical = v.Vertical();
		int current = -1;
		for (size_t i = 0; i < SizePresets().size(); i++) {
			const SizePreset &p = SizePresets()[i];
			size_->addItem(SizeTitle(p, vertical), (int)i);
			if (std::max(p.w, p.h) == std::max(v.width, v.height) && std::min(p.w, p.h) == std::min(v.width, v.height))
				current = (int)i;
		}
		size_->addItem(TR("Settings", "Custom size…"), -1);
		size_->setCurrentIndex(current >= 0 ? current : size_->count() - 1);
	}

	void SyncCustom() { customHost_->setEnabled(size_->currentData().toInt() < 0); }

	appcfg::VideoFormat ChosenVideo() const
	{
		appcfg::VideoFormat v = running_;
		const int p = size_->currentData().toInt();
		const bool vertical = vertical_->isChecked();
		if (p >= 0) {
			v.width = SizePresets()[(size_t)p].w;
			v.height = SizePresets()[(size_t)p].h;
			v = myobs::projfmt::Oriented(v, vertical);
		} else {
			v.width = (uint32_t)width_->value() & ~1u;
			v.height = (uint32_t)height_->value() & ~1u;
		}
		uint32_t num = 0, den = 0;
		if (RateOf(fps_, num, den)) {
			v.fpsNum = num;
			v.fpsDen = den;
		}
		return v;
	}

	/* «Применить ко всем входам»: after a question */
	void FitAllInputs()
	{
		const QString fit = defaultFit_->currentData().toString();
		const auto answer = QMessageBox::question(
			this, TR("Settings", "Apply to all inputs"),
			TR("Settings", "Set «%1» as «Picture in the frame» of every input of the project?\nPictures on air change at once.")
				.arg(defaultFit_->currentText()),
			QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
		if (answer != QMessageBox::Yes)
			return;
		appcfg::SetDefaultFit(fit);
		const int n = hooks_.fitAllInputs ? hooks_.fitAllInputs(fit) : 0;
		blog(LOG_INFO, "[MyOBS] «Apply to all inputs»: %s on %d input(s)", fit.toUtf8().constData(), n);
	}

	/* ---- Запись ---- */
	QWidget *RecordPage()
	{
		auto *w = new QWidget(this);
		auto *f = Form(w);
		auto &s = proj::Store(); /* recording settings belong to the project */

		auto *folderHost = new QWidget(w);
		auto *fl = new QHBoxLayout(folderHost);
		fl->setContentsMargins(0, 0, 0, 0);
		folder_ = new QLineEdit(QDir::toNativeSeparators(appcfg::RecordFolder()), folderHost);
		auto *browse = new QPushButton(TR("Settings", "Choose…"), folderHost);
		auto *open = new QPushButton(TR("Settings", "Open"), folderHost);
		browse->setAutoDefault(false);
		open->setAutoDefault(false);
		connect(browse, &QPushButton::clicked, this, [this]() {
			const QString dir = QFileDialog::getExistingDirectory(this, TR("Settings", "Recordings folder"), folder_->text());
			if (!dir.isEmpty())
				folder_->setText(QDir::toNativeSeparators(dir));
		});
		connect(open, &QPushButton::clicked, this, [this]() {
			QDir().mkpath(folder_->text());
			QDesktopServices::openUrl(QUrl::fromLocalFile(folder_->text()));
		});
		fl->addWidget(browse);
		fl->addWidget(open);
		fl->addStretch(1);
		f->addRow(TR("Settings", "Recordings folder"), folder_);
		f->addRow("", folderHost);

		pattern_ = new QLineEdit(s.value("record/pattern", appcfg::DefaultPattern()).toString(), w);
		f->addRow(TR("Settings", "File name"), pattern_);
		patternPreview_ = Note("", w);
		f->addRow(patternPreview_);
		connect(pattern_, &QLineEdit::textChanged, this, [this]() { UpdatePatternPreview(); });

		container_ = new QComboBox(w);
		Narrow(container_);
		container_->addItem(TR("Settings", "MP4 — recommended (hybrid: readable even after a crash)"), "mp4");
		container_->addItem(TR("Settings", "MOV (hybrid: readable even after a crash)"), "mov");
		container_->addItem(TR("Settings", "MKV (readable after a crash; not every editor takes it)"), "mkv");
		container_->setCurrentIndex(std::max(0, container_->findData(appcfg::Container())));
		connect(container_, &QComboBox::currentIndexChanged, this, [this]() { UpdatePatternPreview(); });
		f->addRow(TR("Settings", "Container"), container_);
		UpdatePatternPreview();

		encoder_ = new QComboBox(w);
		Narrow(encoder_);
		std::map<std::string, bool> registered;
		const char *type = nullptr;
		for (size_t i = 0; obs_enum_encoder_types(i, &type); i++)
			if (type && obs_get_encoder_type(type) == OBS_ENCODER_VIDEO &&
			    !(obs_get_encoder_caps(type) & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL)))
				registered[type] = true;
		encoder_->addItem(registered.count("obs_nvenc_h264_tex") ? TR("Settings", "Automatic (NVIDIA NVENC H.264)")
									  : TR("Settings", "Automatic (x264 H.264)"),
				  "");
		size_t count = 0;
		const myobs::EncoderInfo *known = myobs::KnownEncoders(count);
		for (size_t i = 0; i < count; i++)
			if (registered.count(known[i].id))
				encoder_->addItem(i18n::TrCore(std::string(known[i].name)), QString::fromUtf8(known[i].id));
		autoEncoder_ = registered.count("obs_nvenc_h264_tex") ? "obs_nvenc_h264_tex" : "obs_x264";
		const QString savedEncoder = s.value("record/encoder", "").toString();
		encoder_->setCurrentIndex(std::max(0, encoder_->findData(savedEncoder)));
		f->addRow(TR("Settings", "Video encoder"), encoder_);
		f->addRow(Note(TR("Settings", "The list has only the encoders available on this computer."), w));

		rate_ = new QComboBox(w);
		Narrow(rate_);
		rate_->addItem(TR("Settings", "CBR — constant bitrate (recommended)"), "CBR");
		rate_->addItem(TR("Settings", "VBR — variable bitrate"), "VBR");
		rate_->addItem(TR("Settings", "CQP — constant quality"), "CQP");
		rate_->setCurrentIndex(std::max(0, rate_->findData(s.value("record/rateControl", "CBR").toString())));
		f->addRow(TR("Settings", "Rate control"), rate_);

		kbps_ = new QSpinBox(w);
		kbps_->setRange(500, 400000);
		kbps_->setSingleStep(1000);
		kbps_->setSuffix(TR("Settings", " kbps"));
		kbps_->setValue(s.value("record/videoKbps", 40000).toInt());
		f->addRow(TR("Settings", "Video bitrate"), kbps_);

		quality_ = new QSpinBox(w);
		quality_->setRange(1, 51);
		quality_->setValue(s.value("record/quality", 20).toInt());
		quality_->setToolTip(TR("Settings", "For CQP: a lower number — better quality and a bigger file"));
		f->addRow(TR("Settings", "CQP quality"), quality_);

		keyint_ = new QSpinBox(w);
		keyint_->setRange(1, 600);
		keyint_->setSuffix(TR("Settings", " frames"));
		keyint_->setValue(s.value("record/keyint", 10).toInt());
		f->addRow(TR("Settings", "Keyframe every"), keyint_);
		keyintNote_ = Note("", w);
		f->addRow(keyintNote_);

		preset_ = new QComboBox(w);
		Narrow(preset_);
		f->addRow(TR("Settings", "Encoder preset"), preset_);
		savedPreset_ = s.value("record/preset", "").toString();

		audioKbps_ = new QComboBox(w);
		for (int k : {128, 160, 192, 256, 320})
			audioKbps_->addItem(TR("Settings", "%1 kbps").arg(k), k);
		audioKbps_->setCurrentIndex(std::max(0, audioKbps_->findData(s.value("record/audioKbps", 320).toInt())));
		f->addRow(TR("Settings", "AAC audio"), audioKbps_);

		auto *tracksHost = new QWidget(w);
		auto *tl = new QVBoxLayout(tracksHost);
		tl->setContentsMargins(0, 0, 0, 0);
		const uint32_t tracks = (uint32_t)s.value("record/tracks", 1).toInt();
		const QString names[3] = {TR("Settings", "Track 1: Master stream"), TR("Settings", "Track: bus A"), TR("Settings", "Track: bus B")};
		for (int b = 0; b < 3; b++) {
			tracks_[b] = new QCheckBox(names[b], tracksHost);
			tracks_[b]->setChecked((tracks >> b) & 1u);
			tl->addWidget(tracks_[b]);
		}
		f->addRow(TR("Settings", "Sound tracks"), tracksHost);

		/* the recording in parts: a new file every N minutes or every N megabytes (each part plays on its own) */
		{
			auto *host = new QWidget(w);
			auto *hl = new QHBoxLayout(host);
			hl->setContentsMargins(0, 0, 0, 0);
			split_ = new QComboBox(host);
			split_->setObjectName("recordSplit");
			split_->addItem(TR("Settings", "One file"), "off");
			split_->addItem(TR("Settings", "By time"), "time");
			split_->addItem(TR("Settings", "By size"), "size");
			split_->setCurrentIndex(std::max(0, split_->findData(s.value("record/split", "off").toString())));
			splitMin_ = new QSpinBox(host);
			splitMin_->setObjectName("recordSplitMinutes");
			splitMin_->setRange(1, 1440);
			splitMin_->setSuffix(TR("Settings", " min"));
			splitMin_->setValue(s.value("record/splitMinutes", 10).toInt());
			splitMb_ = new QSpinBox(host);
			splitMb_->setObjectName("recordSplitMb");
			splitMb_->setRange(50, 1024 * 1024);
			splitMb_->setSingleStep(256);
			splitMb_->setSuffix(TR("Settings", " MB"));
			splitMb_->setValue(s.value("record/splitMb", 4096).toInt());
			hl->addWidget(split_);
			hl->addWidget(splitMin_);
			hl->addWidget(splitMb_);
			hl->addStretch(1);
			auto show = [this]() {
				const QString m = split_->currentData().toString();
				splitMin_->setVisible(m == "time");
				splitMb_->setVisible(m == "size");
			};
			connect(split_, &QComboBox::currentIndexChanged, this, show);
			show();
			f->addRow(TR("Settings", "Split the recording"), host);
			f->addRow(Note(TR("Settings", "A new file every so many minutes or megabytes, cut at a key frame: no frame is lost between the parts. "
						      "The parts are next to the first file, named after it with the time each begins. Also for the recordings of inputs."),
				       w));
		}

		f->addRow(Note(TR("Settings", "Default editing-friendly codec: H.264, CBR 40 Mbps, a keyframe every 10 frames, no B-frames. The settings apply from the next recording."),
			       w));

		connect(encoder_, &QComboBox::currentIndexChanged, this, [this]() { UpdateEncoderFields(); });
		connect(rate_, &QComboBox::currentIndexChanged, this, [this]() { UpdateEncoderFields(); });
		UpdateEncoderFields();
		return w;
	}

	std::string Family() const
	{
		std::string id = encoder_->currentData().toString().toStdString();
		if (id.empty())
			id = autoEncoder_;
		const myobs::EncoderInfo *e = myobs::FindEncoder(id);
		return e ? e->family : "x264";
	}

	void UpdateEncoderFields()
	{
		const std::string family = Family();
		const QString keep = preset_->count() ? preset_->currentData().toString() : savedPreset_;
		{
			const QSignalBlocker block(preset_);
			preset_->clear();
			for (const auto &[value, title] : myobs::EncoderPresets(family))
				preset_->addItem(i18n::TrCore(title), QString::fromStdString(value));
			preset_->setCurrentIndex(std::max(0, preset_->findData(keep)));
		}
		const bool cqp = rate_->currentData().toString() == "CQP";
		kbps_->setEnabled(!cqp);
		quality_->setEnabled(cqp);
		keyintNote_->setText(family == "qsv" ? TR("Settings", "Intel QSV sets the keyframe interval in whole seconds only: the nearest number of seconds is used (at least 1).")
						     : TR("Settings", "10 frames — handy for editing (fast scrubbing)."));
	}

	void UpdatePatternPreview()
	{
		patternPreview_->setText(TR("Settings", "Example: ") + appcfg::ExpandPattern(pattern_->text(), QDateTime::currentDateTime()) +
					 "." + container_->currentData().toString() +
					 TR("Settings", "   (%Y year, %m month, %d day, %H hour, %M minute, %S second)"));
	}

	/* ---- Звук ---- */
	QWidget *AudioPage()
	{
		auto *w = new QWidget(this);
		auto *f = Form(w);
		obs_audio_info ai = {};
		runningRate_ = obs_get_audio_info(&ai) ? ai.samples_per_sec : appcfg::LoadSampleRate();
		rate48_ = new QComboBox(w);
		rate48_->addItem(TR("Settings", "48 kHz (video, recommended)"), 48000);
		rate48_->addItem(TR("Settings", "44.1 kHz"), 44100);
		rate48_->setCurrentIndex(std::max(0, rate48_->findData((int)appcfg::LoadSampleRate())));
		connect(rate48_, &QComboBox::currentIndexChanged, this, [this]() { UpdateRestartNote(); });
		f->addRow(TR("Settings", "Sample rate"), rate48_);
		f->addRow(Note(TR("Settings", "Running now: %1 Hz, stereo. The rate applies after a restart.")
				       .arg(runningRate_),
			       w));
		pflDevice_ = new QComboBox(w);
		pflDevice_->addItem(TR("Settings", "None"), QString());
		const QString pflId = sound::HeadphonesDevice();
		for (const myobs::AudioDeviceInfo &d : myobs::ListOutputDevices())
			pflDevice_->addItem(QString::fromStdString(d.name), QString::fromStdString(d.id));
		if (!pflId.isEmpty() && pflDevice_->findData(pflId) < 0)
			pflDevice_->addItem(TR("Settings", "(not connected) ") + pflId, pflId);
		pflDevice_->setCurrentIndex(std::max(0, pflDevice_->findData(pflId)));
		f->addRow(TR("Settings", "Headphones (device)"), pflDevice_);
		hpSource_ = new QComboBox(w);
		hpSource_->addItem(TR("Settings", "Master"), 0);
		for (int b = 1; b < myobs::kMaxBuses; b++)
			hpSource_->addItem(TR("Settings", "Bus %1").arg(QString(QChar('A' + b - 1))), b);
		hpSource_->addItem(TR("Settings", "Nothing"), -1);
		hpSource_->setCurrentIndex(std::max(0, hpSource_->findData(sound::HeadphonesSource())));
		f->addRow(TR("Settings", "Headphones hear"), hpSource_);
		soloMode_ = new QComboBox(w);
		soloMode_->addItem(TR("Settings", "AFL — after the fader (as the channel sounds)"), true);
		soloMode_->addItem(TR("Settings", "PFL — before the fader"), false);
		soloMode_->setCurrentIndex(sound::SoloAfl() ? 0 : 1);
		f->addRow(TR("Settings", "Solo of a channel"), soloMode_);
		f->addRow(Note(TR("Settings", "The sound engineer's headphones, like on a console: they hear Master (or the source chosen above). While «S» (solo) is pressed on channels or buses, they hear only those; releasing every solo brings the source back. Solo never changes the broadcast."),
			       w));
		cutRamp_ = new QSpinBox(w);
		cutRamp_->setRange(5, 500);
		cutRamp_->setSuffix(TR("Settings", " ms"));
		cutRamp_->setValue(sound::CutRampMs());
		f->addRow(TR("Settings", "Automix sound on CUT"), cutRamp_);
		f->addRow(Note(TR("Settings", "Inputs with «Automix»: on every transition the sound of the outgoing input fades out and the incoming one fades in over the transition time; on a CUT over this short time (30–50 ms: no click, no cut)."),
			       w));
		f->addRow(Note(TR("Settings", "Buses (Master, A, B…), their levels and destinations, devices — in the «Mixer» panel."), w));
		return w;
	}

	/* ---- Интерфейс: the language (English / Русский / Қазақша), applied at the next start ---- */
	QWidget *InterfacePage()
	{
		auto *w = new QWidget(this);
		auto *f = Form(w);
		language_ = new QComboBox(w);
		for (const i18n::Language &l : i18n::Languages())
			language_->addItem(QString::fromUtf8(l.name), QString::fromLatin1(l.code));
		language_->setCurrentIndex(std::max(0, language_->findData(i18n::Current())));
		connect(language_, &QComboBox::currentIndexChanged, this, [this]() { UpdateRestartNote(); });
		f->addRow(TR("Settings", "Language"), language_);
		f->addRow(Note(TR("Settings", "The interface language changes after the program restarts («Save and restart»)."), w));
		return w;
	}

	/* ---- Горячие клавиши: the table of bindings (hotkeys.hpp) ---- */
	QWidget *HotkeysPage()
	{
		hotkeysPage_ = new hotkeys::HotkeysPage(this);
		return hotkeysPage_;
	}

	/* ---- MIDI: devices, bindings, Learn (midi_ui.hpp); its bindings are also rows of the hot keys table ---- */
	QWidget *MidiPage()
	{
		midiPage_ = new midiui::MidiPage(this);
		midiPage_->onLearn = [this]() { /* Learn works over the program: the settings close */
			Save();
			accept();
			QTimer::singleShot(0, []() { myobs::Commands().Run("midi/learn"); });
		};
		if (hotkeysPage_) {
			midiPage_->onChanged = [this]() { hotkeysPage_->RefreshExternal(); };
			hotkeysPage_->externalRows = [this]() { return midiPage_->Rows(); };
			hotkeysPage_->onExternalEdit = [this](int i) { midiPage_->Edit(i); };
			hotkeysPage_->onExternalRemove = [this](int i) { midiPage_->Remove(i); };
			hotkeysPage_->onExternalAdd = [this]() { midiPage_->Add(); };
			hotkeysPage_->RefreshExternal();
		}
		return midiPage_;
	}

	/* ---- saving ---- */

	bool VideoChanged() const
	{
		const appcfg::VideoFormat v = ChosenVideo();
		return v.width != running_.width || v.height != running_.height ||
		       !myobs::projfmt::SameRate(v.fpsNum, v.fpsDen, running_.fpsNum, running_.fpsDen);
	}

	bool GpuOrRateChanged() const
	{
		return gpu_->currentData().toString() != runningGpu_ || (uint32_t)rate48_->currentData().toInt() != runningRate_;
	}

	bool NeedsRestart() const { return VideoChanged() || GpuOrRateChanged() || LanguageChanged(); }

	bool LanguageChanged() const
	{
		return language_ && language_->currentData().toString() != i18n::Current();
	}

	void UpdateRestartNote()
	{
		if (!size_ || !fps_ || !gpu_ || !rate48_ || !restartNote_ || !restartBtn_)
			return;
		const bool need = NeedsRestart();
		const bool onlyLanguage = LanguageChanged() && !VideoChanged() && !GpuOrRateChanged();
		QString text = onlyLanguage ? TR("Settings", "The interface language changes after the program restarts.")
					    : TR("Settings", "The project format, the GPU, the sample rate and the interface language apply after the program restarts.");
		if (VideoChanged()) {
			const appcfg::VideoFormat v = ChosenVideo();
			text += " " + TR("Settings", "New format: %1×%2, %3 fps.").arg(v.width).arg(v.height).arg(FpsText(v.fpsNum, v.fpsDen));
		}
		restartNote_->setText(text);
		restartNote_->setVisible(need);
		restartBtn_->setVisible(need);
	}

	bool Save()
	{
		auto &s = proj::Store(); /* format, sound and recording: the project's; the GPU: the computer's */
		appcfg::SaveVideo(ChosenVideo());
		appcfg::SetDefaultFit(defaultFit_->currentData().toString());
		if (!gpu_->currentData().toString().isEmpty())
			QSettings().setValue("video/renderGpu", gpu_->currentData().toString());
		s.setValue("audio/sampleRate", rate48_->currentData().toInt());
		{ /* the headphones and automix: settings of this computer (soundstate.hpp) */
			const bool changed = sound::HeadphonesDevice() != pflDevice_->currentData().toString() ||
					     sound::HeadphonesSource() != hpSource_->currentData().toInt() ||
					     sound::SoloAfl() != soloMode_->currentData().toBool() || sound::CutRampMs() != cutRamp_->value();
			sound::SetHeadphonesDevice(pflDevice_->currentData().toString());
			sound::SetHeadphonesSource(hpSource_->currentData().toInt());
			sound::SetSoloAfl(soloMode_->currentData().toBool());
			sound::SetCutRampMs(cutRamp_->value());
			if (changed && hooks_.audioChanged)
				hooks_.audioChanged();
		}

		s.setValue("record/folder", QDir::fromNativeSeparators(folder_->text().trimmed()));
		s.setValue("record/pattern", pattern_->text().trimmed().isEmpty() ? appcfg::DefaultPattern()
										  : pattern_->text().trimmed());
		s.setValue("record/container", container_->currentData().toString());
		s.setValue("record/encoder", encoder_->currentData().toString());
		s.setValue("record/rateControl", rate_->currentData().toString());
		s.setValue("record/videoKbps", kbps_->value());
		s.setValue("record/quality", quality_->value());
		s.setValue("record/keyint", keyint_->value());
		s.setValue("record/preset", preset_->currentData().toString());
		s.setValue("record/audioKbps", audioKbps_->currentData().toInt());
		s.setValue("record/split", split_->currentData().toString());
		s.setValue("record/splitMinutes", splitMin_->value());
		s.setValue("record/splitMb", splitMb_->value());
		uint32_t tracks = 0;
		for (int b = 0; b < 3; b++)
			if (tracks_[b]->isChecked())
				tracks |= 1u << b;
		s.setValue("record/tracks", (int)(tracks ? tracks : 1u));
		streamPage_->Save();
		outputsPage_->Save(); /* after «Стрим»: «with the program» of the SRT outputs */
		bondPage_->Save();
		if (language_)
			i18n::Save(language_->currentData().toString());

		if (hotkeysPage_) /* one function per key: the page never holds two of one key */
			hotkeysPage_->Store();
		if (midiPage_)
			midiPage_->Save();
		control_->Save();
		if (hooks_.hotkeysChanged)
			hooks_.hotkeysChanged();
		UpdateRestartNote();
		return true;
	}

	/* what a restart interrupts: the operator confirms first (always when something runs) */
	QStringList Running() const
	{
		QStringList what;
		if (hooks_.streaming && hooks_.streaming())
			what << TR("Settings", "the stream («● Live»)");
		if (hooks_.recording && hooks_.recording())
			what << TR("Settings", "the recording");
		if (hooks_.runningOutputs)
			what << hooks_.runningOutputs();
		return what;
	}

	/* asked: from OK (the new format may also wait for the next start) or from «Сохранить и перезапустить» */
	void SaveAndRestart(bool fromOk = false)
	{
		if (!Save())
			return;
		const QStringList running = Running();
		const appcfg::VideoFormat v = ChosenVideo();
		QString text = VideoChanged() ? TR("Settings", "New format: %1×%2, %3 fps.").arg(v.width).arg(v.height).arg(FpsText(v.fpsNum, v.fpsDen)) + "\n\n"
					      : QString();
		text += TR("Settings", "MyOBS restarts to apply it (a few seconds); the project opens again as it was.");
		if (!running.isEmpty())
			text += "\n\n" + TR("Settings", "⚠ Running now: %1. They stop for the restart (the recording file is finished and closed) and are not started again by themselves.")
						 .arg(running.join(", "));
		QMessageBox box(running.isEmpty() ? QMessageBox::Question : QMessageBox::Warning, TR("Settings", "Restart"), text,
				QMessageBox::NoButton, this);
		QPushButton *now = box.addButton(TR("Settings", "Restart now"), QMessageBox::AcceptRole);
		QPushButton *later = fromOk ? box.addButton(TR("Settings", "At the next start"), QMessageBox::RejectRole) : nullptr;
		QPushButton *cancel = box.addButton(TR("Settings", "Cancel"), QMessageBox::RejectRole);
		box.setDefaultButton(running.isEmpty() ? now : cancel);
		box.exec();
		if (box.clickedButton() == later) {
			accept(); /* saved: applied when MyOBS starts next time */
			return;
		}
		if (box.clickedButton() != now)
			return;
		(void)cancel;
		accept();
		if (hooks_.restart)
			hooks_.restart();
	}

	Hooks hooks_;
	QPointer<HotkeyManager> hotkeys_;
	QTabWidget *tabs_ = nullptr;
	QLabel *restartNote_ = nullptr;
	QPushButton *restartBtn_ = nullptr;
	appcfg::VideoFormat running_;
	QString runningGpu_;
	uint32_t runningRate_ = 48000;
	QComboBox *size_ = nullptr, *fps_ = nullptr, *gpu_ = nullptr, *defaultFit_ = nullptr;
	QPushButton *vertical_ = nullptr;
	QWidget *customHost_ = nullptr;
	QSpinBox *width_ = nullptr, *height_ = nullptr;
	QLineEdit *folder_ = nullptr, *pattern_ = nullptr;
	QLabel *patternPreview_ = nullptr, *keyintNote_ = nullptr;
	QComboBox *container_ = nullptr, *encoder_ = nullptr, *rate_ = nullptr, *preset_ = nullptr, *audioKbps_ = nullptr;
	QComboBox *split_ = nullptr;
	QSpinBox *splitMin_ = nullptr, *splitMb_ = nullptr;
	QSpinBox *kbps_ = nullptr, *quality_ = nullptr, *keyint_ = nullptr;
	QCheckBox *tracks_[3] = {};
	std::string autoEncoder_;
	QString savedPreset_;
	QComboBox *rate48_ = nullptr;
	appstreams::StreamSettingsPage *streamPage_ = nullptr;
	outputsui::OutputsPage *outputsPage_ = nullptr;
	int outputsTab_ = 0;
	bondui::BondPage *bondPage_ = nullptr;
	int bondTab_ = 0;
	QComboBox *pflDevice_ = nullptr;
	QComboBox *hpSource_ = nullptr, *soloMode_ = nullptr;
	QSpinBox *cutRamp_ = nullptr;
	QComboBox *language_ = nullptr;
	int interfaceTab_ = -1;
	hotkeys::HotkeysPage *hotkeysPage_ = nullptr;
	midiui::MidiPage *midiPage_ = nullptr;
	control::ControlPage *control_ = nullptr;
	int controlTab_ = 0;
};

/* ---- «О программе» ---- */

inline void AboutDialog(QWidget *parent)
{
	QDialog d(parent);
	d.setWindowTitle(TR("Settings", "About — MyOBS"));
	auto *v = new QVBoxLayout(&d);
	auto *head = new QHBoxLayout();
	auto *logo = new QLabel(&d); /* the program's icon (app/icons/myobs.svg) */
	logo->setObjectName("aboutIcon");
	logo->setPixmap(QIcon(":/icons/myobs_256.png").pixmap(QSize(96, 96)));
	logo->setFixedSize(104, 104);
	logo->setAlignment(Qt::AlignCenter);
	head->addWidget(logo, 0, Qt::AlignTop);
	v->addLayout(head);
	const QString commit = QString::fromUtf8(MYOBS_COMMIT);
	const QString logs = QDir::toNativeSeparators(LogFolder());
	auto *text = new QLabel(&d);
	text->setWordWrap(true);
	text->setTextFormat(Qt::RichText);
	text->setOpenExternalLinks(true);
	text->setTextInteractionFlags(Qt::TextBrowserInteraction);
	text->setText(TR("Settings", "<p><b>MyOBS</b> %1 (beta) — a live production program on the OBS engine (libobs %2).</p><p>Build: %3%4</p><p>Source code: <a href=\"%5\">%5</a></p><p>Logs: <a href=\"%6\">%7</a></p>")
			      .arg(QString::fromUtf8(MYOBS_VERSION), QString::fromUtf8(obs_get_version_string()),
				   commit.isEmpty() ? TR("Settings", "local") : TR("Settings", "commit ") + commit.left(7),
				   QString(", ") + QString::fromUtf8(__DATE__), QString::fromUtf8(kRepoUrl),
				   QUrl::fromLocalFile(LogFolder()).toString(), logs.toHtmlEscaped()));
	head->addWidget(text, 1);
	auto *row = new QHBoxLayout();
	auto *openLogs = new QPushButton(TR("Settings", "Open the logs folder"), &d);
	openLogs->setAutoDefault(false);
	QObject::connect(openLogs, &QPushButton::clicked, &d, []() {
		QDir().mkpath(LogFolder());
		QDesktopServices::openUrl(QUrl::fromLocalFile(LogFolder()));
	});
	auto *openRepo = new QPushButton(TR("Settings", "Open GitHub"), &d);
	openRepo->setAutoDefault(false);
	QObject::connect(openRepo, &QPushButton::clicked, &d,
			 []() { QDesktopServices::openUrl(QUrl(QString::fromUtf8(kRepoUrl))); });
	row->addWidget(openLogs);
	row->addWidget(openRepo);
	row->addStretch(1);
	auto *bb = new QDialogButtonBox(QDialogButtonBox::Close, &d);
	bb->button(QDialogButtonBox::Close)->setText(TR("Settings", "Close"));
	QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
	row->addWidget(bb);
	v->addLayout(row);
	d.resize(560, 260);
	d.exec();
}

/* ---- menu bar ---- */

class MainMenu : public QObject {
public:
	MainMenu(QWidget *window, Hooks hooks, std::function<void(int)> openSettings)
		: QObject(window), window_(window), hooks_(std::move(hooks)), openSettings_(std::move(openSettings))
	{
		bar_ = new QMenuBar(window);
		bar_->setNativeMenuBar(false);
		bar_->setObjectName("mainMenu");
		bar_->setStyleSheet(kMenuStyle);

		QMenu *file = bar_->addMenu(TR("Settings", "File"));
		QAction *settings = file->addAction(TR("Settings", "Settings…"));
		connect(settings, &QAction::triggered, this, [this]() { openSettings_(SettingsDialog::TabVideo); });
		QAction *recordSettings = file->addAction(TR("Settings", "Recording settings…"));
		connect(recordSettings, &QAction::triggered, this, [this]() { openSettings_(SettingsDialog::TabRecord); });
		QAction *keys = file->addAction(TR("Settings", "Hotkeys…"));
		connect(keys, &QAction::triggered, this, [this]() { openSettings_(SettingsDialog::TabHotkeys); });
		QAction *midi = file->addAction(TR("Settings", "MIDI controllers…"));
		connect(midi, &QAction::triggered, this, [this]() { openSettings_(SettingsDialog::TabMidi); });
		file->addSeparator();
		QAction *quit = file->addAction(TR("Settings", "Exit"));
		connect(quit, &QAction::triggered, this, [this]() {
			if (hooks_.quit)
				hooks_.quit();
		});

		QMenu *air = bar_->addMenu(TR("Settings", "Live"));
		cut_ = air->addAction("");
		connect(cut_, &QAction::triggered, this, [this]() {
			if (hooks_.cut)
				hooks_.cut();
		});
		fade_ = air->addAction("");
		connect(fade_, &QAction::triggered, this, [this]() {
			if (hooks_.fade)
				hooks_.fade();
		});
		merge_ = air->addAction("");
		connect(merge_, &QAction::triggered, this, []() { myobs::Commands().Run("merge"); });
		for (int k = 0; k < 2; k++) {
			stinger_[k] = air->addAction("");
			connect(stinger_[k], &QAction::triggered, this, [k]() { myobs::Commands().Run("stinger", {k + 1}); });
		}
		{ /* «Переход по умолчанию»: how inputs go to air when the action does not say (take_ui.hpp) */
			QMenu *def = air->addMenu(TR("Settings", "Default transition"));
			auto *g = new QActionGroup(def);
			const std::pair<const char *, QString> kinds[] = {{"cut", "CUT"}, {"fade", "FADE"}, {"merge", "MERGE"},
									    {"stinger1", TR("Menu", "Stinger 1")}, {"stinger2", TR("Menu", "Stinger 2")}};
			for (const auto &[id, title] : kinds) {
				QAction *a = def->addAction(title);
				a->setCheckable(true);
				a->setData(QString(id));
				g->addAction(a);
				connect(a, &QAction::triggered, this, [id]() { myobs::Commands().RunLine(std::string("transition/default ") + id); });
			}
			connect(def, &QMenu::aboutToShow, this, [def]() {
				const QString cur = proj::Store().value("switcher/takeKind", "cut").toString();
				for (QAction *a : def->actions())
					a->setChecked(a->data().toString() == cur);
			});
		}
		air->addSeparator();
		record_ = air->addAction("");
		connect(record_, &QAction::triggered, this, [this]() {
			if (hooks_.toggleRecord)
				hooks_.toggleRecord();
		});
		stream_ = air->addAction("");
		connect(stream_, &QAction::triggered, this, []() { myobs::Commands().Run("stream/toggle"); });
		screens_ = air->addAction("");
		connect(screens_, &QAction::triggered, this, [this]() {
			if (hooks_.screensOff)
				hooks_.screensOff();
		});
		air->addSeparator();
		QAction *globalTriggers = air->addAction(TR("Settings", "Global triggers…"));
		globalTriggers->setToolTip(TR("Settings", "Actions when the recording or the stream starts or stops"));
		connect(globalTriggers, &QAction::triggered, this, []() { myobs::Commands().Run("triggers/global"); });
		connect(air, &QMenu::aboutToShow, this, [this]() { UpdateTexts(); });

		QMenu *help = bar_->addMenu(TR("Settings", "Help"));
		QAction *about = help->addAction(TR("Settings", "About"));
		connect(about, &QAction::triggered, this, [this]() { AboutDialog(window_); });
		QAction *logs = help->addAction(TR("Settings", "Open the logs folder"));
		connect(logs, &QAction::triggered, this, []() {
			QDir().mkpath(LogFolder());
			QDesktopServices::openUrl(QUrl::fromLocalFile(LogFolder()));
		});
		QAction *repo = help->addAction(TR("Settings", "MyOBS on GitHub"));
		connect(repo, &QAction::triggered, this, []() { QDesktopServices::openUrl(QUrl(QString::fromUtf8(kRepoUrl))); });
		UpdateTexts();
	}

	QMenuBar *Bar() const { return bar_; }

	/* the hot key is shown after a tab: the menu draws it in the shortcut column */
	void UpdateTexts()
	{
		auto withKey = [](const QString &text, const QString &id) {
			const QKeySequence seq = hotkeys::KeyFor(hotkeys::LegacyLine(id));
			return seq.isEmpty() ? text : text + "\t" + seq.toString(QKeySequence::NativeText);
		};
		cut_->setText(withKey("CUT", "cut"));
		fade_->setText(withKey("FADE", "fade"));
		merge_->setText(withKey("MERGE", "merge"));
		stinger_[0]->setText(withKey(TR("Menu", "Stinger 1"), "stinger1"));
		stinger_[1]->setText(withKey(TR("Menu", "Stinger 2"), "stinger2"));
		const bool rec = hooks_.recording && hooks_.recording();
		record_->setText(withKey(rec ? TR("Settings", "Recording: stop") : TR("Settings", "Recording: start"), "record"));
		const bool live = hooks_.streaming && hooks_.streaming();
		stream_->setText(withKey(live ? TR("Settings", "Stream: stop (all platforms)") : TR("Settings", "Stream: start (all platforms)"), "stream"));
		screens_->setText(withKey(TR("Settings", "Turn off all screens"), "screensOff"));
	}

private:
	QWidget *window_;
	Hooks hooks_;
	std::function<void(int)> openSettings_;
	QMenuBar *bar_ = nullptr;
	QAction *cut_ = nullptr, *fade_ = nullptr, *record_ = nullptr, *screens_ = nullptr, *stream_ = nullptr;
	QAction *merge_ = nullptr, *stinger_[2] = {};
};

} // namespace appsettings
