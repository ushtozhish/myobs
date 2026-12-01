/* «Настройки» window, the menu bar (Файл / Эфир / Справка), «О программе» and the hot keys.
 *
 * Project format, render GPU and sample rate are applied at the next start: the engine refuses
 * obs_reset_video while any output runs (recording, calls, NDI, screen feeds), and the render GPU
 * can only be chosen when the engine starts - so these are saved and «Перезапустить» restarts.
 * Recording settings apply to the next recording; hot keys apply at once.
 *
 * Hot keys are application-wide QShortcuts that are live only while the main window is the active
 * window and no text field has the focus: dialogs, menus and typing keep their keys. */
#pragma once

#include <obs.hpp>

#include "appconfig.hpp"
#include "control.hpp"
#include "recorder.hpp"
#include "streams.hpp"
#include "devices.hpp"
#ifdef _WIN32
#include "gpu.hpp"
#endif

#include <QAbstractSpinBox>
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
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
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
		for (const appcfg::HotkeyDef &h : appcfg::Hotkeys()) {
			const QKeySequence seq = appcfg::Hotkey(h.id);
			if (seq.isEmpty())
				continue;
			auto *s = new QShortcut(seq, window_);
			s->setContext(Qt::ApplicationShortcut);
			s->setAutoRepeat(false);
			const QString id = h.id;
			connect(s, &QShortcut::activated, this, [this, id]() {
				if (Allowed())
					Run(id);
			});
			shortcuts_.push_back(s);
		}
		UpdateEnabled();
	}

	/* while the settings window records keys */
	void Suspend(bool on)
	{
		suspended_ = on;
		UpdateEnabled();
	}

private:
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
		for (QShortcut *s : shortcuts_)
			s->setEnabled(on);
	}

	void Run(const QString &id)
	{
		if (id == "cut" && hooks_.cut)
			hooks_.cut();
		else if (id == "fade" && hooks_.fade)
			hooks_.fade();
		else if (id == "record" && hooks_.toggleRecord)
			hooks_.toggleRecord();
		else if (id == "screensOff" && hooks_.screensOff)
			hooks_.screensOff();
		else if (id == "stream")
			myobs::Commands().Run("stream/toggle");
		else if (id == "merge")
			myobs::Commands().Run("merge");
		else if (id == "stinger1" || id == "stinger2")
			myobs::Commands().Run("stinger", {id == "stinger1" ? 1 : 2});
		else if (id.startsWith("preview") && hooks_.previewInput)
			hooks_.previewInput(id.mid(7).toInt() - 1);
		else if (id.startsWith("program") && hooks_.programInput)
			hooks_.programInput(id.mid(7).toInt() - 1);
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

struct FormatPreset {
	const char *title;
	uint32_t w, h, num, den;
};

inline const std::vector<FormatPreset> &FormatPresets()
{
	static const std::vector<FormatPreset> list = {
		{"1920×1080  25 к/с (1080p25)", 1920, 1080, 25, 1},
		{"1920×1080  50 к/с (1080p50)", 1920, 1080, 50, 1},
		{"1920×1080  29.97 к/с", 1920, 1080, 30000, 1001},
		{"1920×1080  59.94 к/с", 1920, 1080, 60000, 1001},
		{"1920×1080  30 к/с", 1920, 1080, 30, 1},
		{"1920×1080  60 к/с", 1920, 1080, 60, 1},
		{"1280×720  50 к/с (720p50)", 1280, 720, 50, 1},
		{"1280×720  59.94 к/с", 1280, 720, 60000, 1001},
		{"1280×720  60 к/с", 1280, 720, 60, 1},
		{"3840×2160  25 к/с (UHD)", 3840, 2160, 25, 1},
		{"3840×2160  30 к/с (UHD)", 3840, 2160, 30, 1},
		{"3840×2160  50 к/с (UHD)", 3840, 2160, 50, 1},
		{"3840×2160  60 к/с (UHD)", 3840, 2160, 60, 1},
	};
	return list;
}

struct FpsChoice {
	const char *title;
	uint32_t num, den;
};

inline const std::vector<FpsChoice> &FpsChoices()
{
	static const std::vector<FpsChoice> list = {{"23.976", 24000, 1001}, {"24", 24, 1},	  {"25", 25, 1},
						    {"29.97", 30000, 1001},  {"30", 30, 1},	  {"50", 50, 1},
						    {"59.94", 60000, 1001},  {"60", 60, 1}};
	return list;
}

inline QString FpsText(uint32_t num, uint32_t den)
{
	if (den == 1)
		return QString::number(num);
	return QString::number((double)num / den, 'g', 5);
}

/* ---- the settings window ---- */

class SettingsDialog : public QDialog {
public:
	SettingsDialog(QWidget *parent, Hooks hooks, HotkeyManager *hotkeys)
		: QDialog(parent), hooks_(std::move(hooks)), hotkeys_(hotkeys)
	{
		setWindowTitle("Настройки — MyOBS");
		setObjectName("settingsDialog");
		setStyleSheet(kDialogStyle);
		auto *root = new QVBoxLayout(this);
		tabs_ = new QTabWidget(this);
		tabs_->setDocumentMode(true);
		tabs_->addTab(Page(VideoPage(), this), "Проект / Видео");
		tabs_->addTab(Page(RecordPage(), this), "Запись");
		streamPage_ = new appstreams::StreamSettingsPage(this);
		tabs_->addTab(Page(streamPage_, this), "Стрим");
		tabs_->addTab(Page(AudioPage(), this), "Звук");
		tabs_->addTab(Page(HotkeysPage(), this), "Горячие клавиши");
		control_ = new control::ControlPage(this);
		controlTab_ = tabs_->addTab(Page(control_, this), "Управление");
		root->addWidget(tabs_, 1);

		restartNote_ = Note("", this);
		restartNote_->setObjectName("settingsWarn");
		restartNote_->hide();
		root->addWidget(restartNote_);

		auto *bottom = new QHBoxLayout();
		restartBtn_ = new QPushButton("Сохранить и перезапустить", this);
		restartBtn_->setToolTip("Сохранить настройки и перезапустить MyOBS с новым форматом");
		restartBtn_->setAutoDefault(false);
		restartBtn_->hide();
		connect(restartBtn_, &QPushButton::clicked, this, [this]() { SaveAndRestart(); });
		bottom->addWidget(restartBtn_);
		bottom->addStretch(1);
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply, this);
		bb->button(QDialogButtonBox::Ok)->setText("ОК");
		bb->button(QDialogButtonBox::Cancel)->setText("Отмена");
		bb->button(QDialogButtonBox::Apply)->setText("Применить");
		for (QAbstractButton *b : bb->buttons())
			if (auto *pb = qobject_cast<QPushButton *>(b))
				pb->setAutoDefault(false);
		connect(bb, &QDialogButtonBox::accepted, this, [this]() {
			if (Save())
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
	void ShowControl() { tabs_->setCurrentIndex(controlTab_); } /* «Управление»: commands, OSC */
	enum Tab { TabVideo = 0, TabRecord = 1, TabStream = 2, TabAudio = 3, TabHotkeys = 4 };

private:
	/* ---- Проект / Видео ---- */
	QWidget *VideoPage()
	{
		auto *w = new QWidget(this);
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
		f->addRow(Note(QString("Проект: <b>%1</b> — %2 (сохраняется сам; Файл → Новый / Открыть / Сохранить как)")
				       .arg(proj::Store().Name().toHtmlEscaped(),
					    QDir::toNativeSeparators(proj::Store().Path()).toHtmlEscaped()),
			       w));
		f->addRow(Note(QString("Сейчас работает: <b>%1×%2, %3 к/с</b>")
				       .arg(running_.width)
				       .arg(running_.height)
				       .arg(FpsText(running_.fpsNum, running_.fpsDen)),
			       w));

		format_ = new QComboBox(w);
		Narrow(format_);
		int current = -1;
		for (size_t i = 0; i < FormatPresets().size(); i++) {
			const FormatPreset &p = FormatPresets()[i];
			format_->addItem(QString::fromUtf8(p.title), (int)i);
			if (p.w == saved.width && p.h == saved.height && p.num * saved.fpsDen == saved.fpsNum * p.den)
				current = (int)i;
		}
		format_->addItem("Свой формат…", -1);
		format_->setCurrentIndex(current >= 0 ? current : format_->count() - 1);
		f->addRow("Формат проекта", format_);

		customHost_ = new QWidget(w);
		auto *cl = new QHBoxLayout(customHost_);
		cl->setContentsMargins(0, 0, 0, 0);
		width_ = new QSpinBox(customHost_);
		width_->setRange(64, 7680);
		width_->setSingleStep(2);
		width_->setValue((int)saved.width);
		height_ = new QSpinBox(customHost_);
		height_->setRange(64, 4320);
		height_->setSingleStep(2);
		height_->setValue((int)saved.height);
		fps_ = new QComboBox(customHost_);
		int fpsIndex = 5;
		for (size_t i = 0; i < FpsChoices().size(); i++) {
			const FpsChoice &c = FpsChoices()[i];
			fps_->addItem(QString::fromUtf8(c.title) + " к/с", (int)i);
			if (c.num * saved.fpsDen == saved.fpsNum * c.den)
				fpsIndex = (int)i;
		}
		fps_->setCurrentIndex(fpsIndex);
		cl->addWidget(width_);
		cl->addWidget(new QLabel("×", customHost_));
		cl->addWidget(height_);
		cl->addWidget(fps_);
		cl->addStretch(1);
		f->addRow("Свой формат", customHost_);
		auto syncCustom = [this]() { customHost_->setEnabled(format_->currentData().toInt() < 0); };
		connect(format_, &QComboBox::currentIndexChanged, this, [this, syncCustom]() {
			syncCustom();
			UpdateRestartNote();
		});
		connect(width_, &QSpinBox::valueChanged, this, [this]() { UpdateRestartNote(); });
		connect(height_, &QSpinBox::valueChanged, this, [this]() { UpdateRestartNote(); });
		connect(fps_, &QComboBox::currentIndexChanged, this, [this]() { UpdateRestartNote(); });
		syncCustom();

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
			gpu_->addItem(QString("%1 (%2 ГБ)").arg(name).arg(a.dedicated / (1024.0 * 1024 * 1024), 0, 'f', 0), name);
		}
#endif
		if (gpu_->count() == 0)
			gpu_->addItem(savedGpu.isEmpty() ? "Видеокарта по умолчанию" : savedGpu, savedGpu);
		gpu_->setCurrentIndex(std::max(0, gpu_->findData(savedGpu)));
		connect(gpu_, &QComboBox::currentIndexChanged, this, [this]() { UpdateRestartNote(); });
		f->addRow("Видеокарта рендера", gpu_);
		f->addRow(Note("Рендер всегда идёт на дискретной видеокарте; встроенная в список не входит.", w));
		f->addRow(Note("Формат проекта и видеокарта применяются после перезапуска программы: движок не "
			       "меняет формат, пока идут запись, звонки, NDI или вывод на экраны.",
			       w));
		return w;
	}

	appcfg::VideoFormat ChosenVideo() const
	{
		appcfg::VideoFormat v;
		const int p = format_->currentData().toInt();
		if (p >= 0) {
			const FormatPreset &fp = FormatPresets()[(size_t)p];
			v.width = fp.w;
			v.height = fp.h;
			v.fpsNum = fp.num;
			v.fpsDen = fp.den;
		} else {
			const FpsChoice &c = FpsChoices()[(size_t)fps_->currentData().toInt()];
			v.width = (uint32_t)width_->value() & ~1u;
			v.height = (uint32_t)height_->value() & ~1u;
			v.fpsNum = c.num;
			v.fpsDen = c.den;
		}
		return v;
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
		auto *browse = new QPushButton("Выбрать…", folderHost);
		auto *open = new QPushButton("Открыть", folderHost);
		browse->setAutoDefault(false);
		open->setAutoDefault(false);
		connect(browse, &QPushButton::clicked, this, [this]() {
			const QString dir = QFileDialog::getExistingDirectory(this, "Папка записей", folder_->text());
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
		f->addRow("Папка записей", folder_);
		f->addRow("", folderHost);

		pattern_ = new QLineEdit(s.value("record/pattern", appcfg::DefaultPattern()).toString(), w);
		f->addRow("Имя файла", pattern_);
		patternPreview_ = Note("", w);
		f->addRow(patternPreview_);
		connect(pattern_, &QLineEdit::textChanged, this, [this]() { UpdatePatternPreview(); });

		container_ = new QComboBox(w);
		Narrow(container_);
		container_->addItem("MKV — рекомендуется (файл читается даже после сбоя)", "mkv");
		container_->addItem("MP4", "mp4");
		container_->addItem("MOV", "mov");
		container_->setCurrentIndex(std::max(0, container_->findData(appcfg::Container())));
		connect(container_, &QComboBox::currentIndexChanged, this, [this]() { UpdatePatternPreview(); });
		f->addRow("Контейнер", container_);
		UpdatePatternPreview();

		encoder_ = new QComboBox(w);
		Narrow(encoder_);
		std::map<std::string, bool> registered;
		const char *type = nullptr;
		for (size_t i = 0; obs_enum_encoder_types(i, &type); i++)
			if (type && obs_get_encoder_type(type) == OBS_ENCODER_VIDEO &&
			    !(obs_get_encoder_caps(type) & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL)))
				registered[type] = true;
		encoder_->addItem(registered.count("obs_nvenc_h264_tex") ? "Автоматически (NVIDIA NVENC H.264)"
									  : "Автоматически (x264 H.264)",
				  "");
		size_t count = 0;
		const myobs::EncoderInfo *known = myobs::KnownEncoders(count);
		for (size_t i = 0; i < count; i++)
			if (registered.count(known[i].id))
				encoder_->addItem(QString::fromUtf8(known[i].name), QString::fromUtf8(known[i].id));
		autoEncoder_ = registered.count("obs_nvenc_h264_tex") ? "obs_nvenc_h264_tex" : "obs_x264";
		const QString savedEncoder = s.value("record/encoder", "").toString();
		encoder_->setCurrentIndex(std::max(0, encoder_->findData(savedEncoder)));
		f->addRow("Видеокодер", encoder_);
		f->addRow(Note("В списке только кодеры, которые есть на этом компьютере.", w));

		rate_ = new QComboBox(w);
		Narrow(rate_);
		rate_->addItem("CBR — постоянный битрейт (рекомендуется)", "CBR");
		rate_->addItem("VBR — переменный битрейт", "VBR");
		rate_->addItem("CQP — постоянное качество", "CQP");
		rate_->setCurrentIndex(std::max(0, rate_->findData(s.value("record/rateControl", "CBR").toString())));
		f->addRow("Управление битрейтом", rate_);

		kbps_ = new QSpinBox(w);
		kbps_->setRange(500, 400000);
		kbps_->setSingleStep(1000);
		kbps_->setSuffix(" кбит/с");
		kbps_->setValue(s.value("record/videoKbps", 40000).toInt());
		f->addRow("Битрейт видео", kbps_);

		quality_ = new QSpinBox(w);
		quality_->setRange(1, 51);
		quality_->setValue(s.value("record/quality", 20).toInt());
		quality_->setToolTip("Для CQP: меньше число — лучше качество и больше файл");
		f->addRow("Качество CQP", quality_);

		keyint_ = new QSpinBox(w);
		keyint_->setRange(1, 600);
		keyint_->setSuffix(" кадров");
		keyint_->setValue(s.value("record/keyint", 10).toInt());
		f->addRow("Ключевой кадр каждые", keyint_);
		keyintNote_ = Note("", w);
		f->addRow(keyintNote_);

		preset_ = new QComboBox(w);
		Narrow(preset_);
		f->addRow("Пресет кодера", preset_);
		savedPreset_ = s.value("record/preset", "").toString();

		audioKbps_ = new QComboBox(w);
		for (int k : {128, 160, 192, 256, 320})
			audioKbps_->addItem(QString("%1 кбит/с").arg(k), k);
		audioKbps_->setCurrentIndex(std::max(0, audioKbps_->findData(s.value("record/audioKbps", 320).toInt())));
		f->addRow("Звук AAC", audioKbps_);

		auto *tracksHost = new QWidget(w);
		auto *tl = new QVBoxLayout(tracksHost);
		tl->setContentsMargins(0, 0, 0, 0);
		const uint32_t tracks = (uint32_t)s.value("record/tracks", 1).toInt();
		static const char *names[3] = {"Дорожка 1: Мастер-стрим", "Дорожка: шина A", "Дорожка: шина B"};
		for (int b = 0; b < 3; b++) {
			tracks_[b] = new QCheckBox(QString::fromUtf8(names[b]), tracksHost);
			tracks_[b]->setChecked((tracks >> b) & 1u);
			tl->addWidget(tracks_[b]);
		}
		f->addRow("Дорожки звука", tracksHost);

		f->addRow(Note("Рабочий кодек для монтажа по умолчанию: H.264, CBR 40 Мбит/с, ключевой кадр каждые 10 "
			       "кадров, без B-кадров. Настройки действуют со следующей записи.",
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
				preset_->addItem(QString::fromStdString(title), QString::fromStdString(value));
			preset_->setCurrentIndex(std::max(0, preset_->findData(keep)));
		}
		const bool cqp = rate_->currentData().toString() == "CQP";
		kbps_->setEnabled(!cqp);
		quality_->setEnabled(cqp);
		keyintNote_->setText(family == "qsv" ? "Intel QSV задаёт ключевой кадр только целыми секундами: будет "
						       "ближайшее число секунд (не меньше 1)."
						     : "10 кадров — удобно для монтажа (быстрая перемотка).");
	}

	void UpdatePatternPreview()
	{
		patternPreview_->setText("Пример: " + appcfg::ExpandPattern(pattern_->text(), QDateTime::currentDateTime()) +
					 "." + container_->currentData().toString() +
					 "   (%Y год, %m месяц, %d день, %H час, %M минута, %S секунда)");
	}

	/* ---- Звук ---- */
	QWidget *AudioPage()
	{
		auto *w = new QWidget(this);
		auto *f = Form(w);
		obs_audio_info ai = {};
		runningRate_ = obs_get_audio_info(&ai) ? ai.samples_per_sec : appcfg::LoadSampleRate();
		rate48_ = new QComboBox(w);
		rate48_->addItem("48 кГц (видео, рекомендуется)", 48000);
		rate48_->addItem("44.1 кГц", 44100);
		rate48_->setCurrentIndex(std::max(0, rate48_->findData((int)appcfg::LoadSampleRate())));
		connect(rate48_, &QComboBox::currentIndexChanged, this, [this]() { UpdateRestartNote(); });
		f->addRow("Частота дискретизации", rate48_);
		f->addRow(Note(QString("Сейчас работает: %1 Гц, стерео. Частота применяется после перезапуска.")
				       .arg(runningRate_),
			       w));
		pflDevice_ = new QComboBox(w);
		pflDevice_->addItem("Нет", QString());
		const QString pflId = QSettings().value("mixer/pflDevice").toString();
		for (const myobs::AudioDeviceInfo &d : myobs::ListOutputDevices())
			pflDevice_->addItem(QString::fromStdString(d.name), QString::fromStdString(d.id));
		if (!pflId.isEmpty() && pflDevice_->findData(pflId) < 0)
			pflDevice_->addItem("(не подключено) " + pflId, pflId);
		pflDevice_->setCurrentIndex(std::max(0, pflDevice_->findData(pflId)));
		f->addRow("Устройство прослушки (PFL)", pflDevice_);
		f->addRow(Note("Наушники звукорежиссёра: когда на канале микшера нажата PFL, это устройство слышит только "
			       "такие каналы, до их фейдера; иначе — то, что на него назначено в микшере.",
			       w));
		f->addRow(Note("Шины (Мастер, A, B…), их уровни и назначения, устройства — в панели «Микшер».", w));
		return w;
	}

	/* ---- Горячие клавиши ---- */
	QWidget *HotkeysPage()
	{
		auto *w = new QWidget(this);
		auto *v = new QVBoxLayout(w);
		v->addWidget(Note("Клавиши работают, когда активно главное окно и курсор не стоит в поле ввода. "
				  "Щёлкните поле и нажмите клавишу; крестик — убрать клавишу.",
				  w));
		auto *grid = new QGridLayout();
		grid->setColumnStretch(0, 1);
		grid->setColumnStretch(1, 1);
		int row = 0;
		for (const appcfg::HotkeyDef &h : appcfg::Hotkeys()) {
			auto *label = new QLabel(h.title, w);
			label->setWordWrap(true);
			auto *edit = new QKeySequenceEdit(appcfg::Hotkey(h.id), w);
			edit->setClearButtonEnabled(true);
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
			edit->setMaximumSequenceLength(1);
#endif
			edit->setToolTip("По умолчанию: " + (h.def.isEmpty() ? QString("нет") : h.def.toString(QKeySequence::NativeText)));
			grid->addWidget(label, row, 0);
			grid->addWidget(edit, row, 1);
			keys_[h.id] = edit;
			row++;
		}
		v->addLayout(grid);
		auto *reset = new QPushButton("Вернуть клавиши по умолчанию", w);
		reset->setAutoDefault(false);
		connect(reset, &QPushButton::clicked, this, [this]() {
			for (const appcfg::HotkeyDef &h : appcfg::Hotkeys())
				keys_[h.id]->setKeySequence(h.def);
		});
		auto *rl = new QHBoxLayout();
		rl->addWidget(reset);
		rl->addStretch(1);
		v->addLayout(rl);
		v->addStretch(1);
		return w;
	}

	/* ---- saving ---- */

	bool NeedsRestart() const
	{
		const appcfg::VideoFormat v = ChosenVideo();
		const bool video = v.width != running_.width || v.height != running_.height ||
				   (uint64_t)v.fpsNum * running_.fpsDen != (uint64_t)running_.fpsNum * v.fpsDen;
		const bool gpu = gpu_->currentData().toString() != runningGpu_;
		const bool audio = (uint32_t)rate48_->currentData().toInt() != runningRate_;
		return video || gpu || audio;
	}

	void UpdateRestartNote()
	{
		if (!format_ || !gpu_ || !rate48_ || !restartNote_ || !restartBtn_)
			return;
		const bool need = NeedsRestart();
		restartNote_->setText("Формат проекта, видеокарта и частота звука применятся после перезапуска программы.");
		restartNote_->setVisible(need);
		restartBtn_->setVisible(need);
	}

	bool Save()
	{
		/* hot keys: one key for one action */
		std::map<QString, QString> used;
		QStringList clashes;
		for (const appcfg::HotkeyDef &h : appcfg::Hotkeys()) {
			const QKeySequence seq = keys_[h.id]->keySequence();
			if (seq.isEmpty())
				continue;
			const QString text = seq.toString(QKeySequence::NativeText);
			if (used.count(text))
				clashes << QString("%1: «%2» и «%3»").arg(text, used[text], h.title);
			else
				used[text] = h.title;
		}
		if (!clashes.isEmpty()) {
			tabs_->setCurrentIndex(TabHotkeys);
			QMessageBox::warning(this, "Горячие клавиши",
					     "Одна клавиша назначена на два действия:\n" + clashes.join("\n"));
			return false;
		}

		auto &s = proj::Store(); /* format, sound and recording: the project's; the GPU: the computer's */
		appcfg::SaveVideo(ChosenVideo());
		if (!gpu_->currentData().toString().isEmpty())
			QSettings().setValue("video/renderGpu", gpu_->currentData().toString());
		s.setValue("audio/sampleRate", rate48_->currentData().toInt());
		if (s.value("mixer/pflDevice").toString() != pflDevice_->currentData().toString()) {
			s.setValue("mixer/pflDevice", pflDevice_->currentData().toString());
			if (hooks_.audioChanged)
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
		uint32_t tracks = 0;
		for (int b = 0; b < 3; b++)
			if (tracks_[b]->isChecked())
				tracks |= 1u << b;
		s.setValue("record/tracks", (int)(tracks ? tracks : 1u));
		streamPage_->Save();

		for (const appcfg::HotkeyDef &h : appcfg::Hotkeys())
			appcfg::SetHotkey(h.id, keys_[h.id]->keySequence());
		control_->Save();
		if (hooks_.hotkeysChanged)
			hooks_.hotkeysChanged();
		UpdateRestartNote();
		return true;
	}

	void SaveAndRestart()
	{
		if (!Save())
			return;
		if (hooks_.recording && hooks_.recording()) {
			const auto answer = QMessageBox::question(
				this, "Перезапуск", "Идёт запись. Остановить запись и перезапустить программу?",
				QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
			if (answer != QMessageBox::Yes)
				return;
		}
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
	QComboBox *format_ = nullptr, *fps_ = nullptr, *gpu_ = nullptr;
	QWidget *customHost_ = nullptr;
	QSpinBox *width_ = nullptr, *height_ = nullptr;
	QLineEdit *folder_ = nullptr, *pattern_ = nullptr;
	QLabel *patternPreview_ = nullptr, *keyintNote_ = nullptr;
	QComboBox *container_ = nullptr, *encoder_ = nullptr, *rate_ = nullptr, *preset_ = nullptr, *audioKbps_ = nullptr;
	QSpinBox *kbps_ = nullptr, *quality_ = nullptr, *keyint_ = nullptr;
	QCheckBox *tracks_[3] = {};
	std::string autoEncoder_;
	QString savedPreset_;
	QComboBox *rate48_ = nullptr;
	appstreams::StreamSettingsPage *streamPage_ = nullptr;
	QComboBox *pflDevice_ = nullptr;
	std::map<QString, QKeySequenceEdit *> keys_;
	control::ControlPage *control_ = nullptr;
	int controlTab_ = 0;
};

/* ---- «О программе» ---- */

inline void AboutDialog(QWidget *parent)
{
	QDialog d(parent);
	d.setWindowTitle("О программе — MyOBS");
	auto *v = new QVBoxLayout(&d);
	const QString commit = QString::fromUtf8(MYOBS_COMMIT);
	const QString logs = QDir::toNativeSeparators(LogFolder());
	auto *text = new QLabel(&d);
	text->setWordWrap(true);
	text->setTextFormat(Qt::RichText);
	text->setOpenExternalLinks(true);
	text->setTextInteractionFlags(Qt::TextBrowserInteraction);
	text->setText(QString("<p><b>MyOBS</b> %1 (бета) — программа для прямого эфира на движке OBS (libobs %2).</p>"
			      "<p>Сборка: %3%4</p>"
			      "<p>Исходный код: <a href=\"%5\">%5</a></p>"
			      "<p>Журналы (логи): <a href=\"%6\">%7</a></p>")
			      .arg(QString::fromUtf8(MYOBS_VERSION), QString::fromUtf8(obs_get_version_string()),
				   commit.isEmpty() ? QString("локальная") : "коммит " + commit.left(7),
				   QString(", ") + QString::fromUtf8(__DATE__), QString::fromUtf8(kRepoUrl),
				   QUrl::fromLocalFile(LogFolder()).toString(), logs.toHtmlEscaped()));
	v->addWidget(text);
	auto *row = new QHBoxLayout();
	auto *openLogs = new QPushButton("Открыть папку логов", &d);
	openLogs->setAutoDefault(false);
	QObject::connect(openLogs, &QPushButton::clicked, &d, []() {
		QDir().mkpath(LogFolder());
		QDesktopServices::openUrl(QUrl::fromLocalFile(LogFolder()));
	});
	auto *openRepo = new QPushButton("Открыть GitHub", &d);
	openRepo->setAutoDefault(false);
	QObject::connect(openRepo, &QPushButton::clicked, &d,
			 []() { QDesktopServices::openUrl(QUrl(QString::fromUtf8(kRepoUrl))); });
	row->addWidget(openLogs);
	row->addWidget(openRepo);
	row->addStretch(1);
	auto *bb = new QDialogButtonBox(QDialogButtonBox::Close, &d);
	bb->button(QDialogButtonBox::Close)->setText("Закрыть");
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

		QMenu *file = bar_->addMenu("Файл");
		QAction *settings = file->addAction("Настройки…");
		connect(settings, &QAction::triggered, this, [this]() { openSettings_(SettingsDialog::TabVideo); });
		QAction *recordSettings = file->addAction("Настройки записи…");
		connect(recordSettings, &QAction::triggered, this, [this]() { openSettings_(SettingsDialog::TabRecord); });
		QAction *keys = file->addAction("Горячие клавиши…");
		connect(keys, &QAction::triggered, this, [this]() { openSettings_(SettingsDialog::TabHotkeys); });
		file->addSeparator();
		QAction *quit = file->addAction("Выход");
		connect(quit, &QAction::triggered, this, [this]() {
			if (hooks_.quit)
				hooks_.quit();
		});

		QMenu *air = bar_->addMenu("Эфир");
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
		connect(air, &QMenu::aboutToShow, this, [this]() { UpdateTexts(); });

		QMenu *help = bar_->addMenu("Справка");
		QAction *about = help->addAction("О программе");
		connect(about, &QAction::triggered, this, [this]() { AboutDialog(window_); });
		QAction *logs = help->addAction("Открыть папку логов");
		connect(logs, &QAction::triggered, this, []() {
			QDir().mkpath(LogFolder());
			QDesktopServices::openUrl(QUrl::fromLocalFile(LogFolder()));
		});
		QAction *repo = help->addAction("MyOBS на GitHub");
		connect(repo, &QAction::triggered, this, []() { QDesktopServices::openUrl(QUrl(QString::fromUtf8(kRepoUrl))); });
		UpdateTexts();
	}

	QMenuBar *Bar() const { return bar_; }

	/* the hot key is shown after a tab: the menu draws it in the shortcut column */
	void UpdateTexts()
	{
		auto withKey = [](const QString &text, const QString &id) {
			const QKeySequence seq = appcfg::Hotkey(id);
			return seq.isEmpty() ? text : text + "\t" + seq.toString(QKeySequence::NativeText);
		};
		cut_->setText(withKey("CUT", "cut"));
		fade_->setText(withKey("FADE", "fade"));
		merge_->setText(withKey("MERGE", "merge"));
		stinger_[0]->setText(withKey(TR("Menu", "Stinger 1"), "stinger1"));
		stinger_[1]->setText(withKey(TR("Menu", "Stinger 2"), "stinger2"));
		const bool rec = hooks_.recording && hooks_.recording();
		record_->setText(withKey(rec ? "Запись: стоп" : "Запись: старт", "record"));
		const bool live = hooks_.streaming && hooks_.streaming();
		stream_->setText(withKey(live ? "Стрим: стоп (все платформы)" : "Стрим: старт (все платформы)", "stream"));
		screens_->setText(withKey("Выключить все экраны", "screensOff"));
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
