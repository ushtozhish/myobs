/* MyOBS Encoder: the window - settings on top, the queue on the left, the player on the right, the log
 * at the bottom (header-only, Qt Widgets). Strict style of MyOBS: dark, no rounded corners, no gradients,
 * texts never cut (labels wrap, buttons grow). */
#pragma once

#include "encoder_link.hpp"
#include "media.hpp"
#include "player.hpp"
#include "queue.hpp"
#include "texts.hpp"
#include "transcode.hpp"

#include <QApplication>
#include <QCloseEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QTime>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <thread>

extern "C" {
#include <libavutil/avutil.h>
}

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace encui {

using namespace myobs::enc;

inline const char *kStyle = R"(
QWidget#encoder { background: #15171a; color: #d8dade; font-size: 12px; }
QLabel#title { color: #e4e6ea; font-size: 15px; font-weight: bold; }
QLabel#section { color: #f28c1e; font-weight: bold; padding-top: 2px; }
QLabel#hint { color: #8a8f97; font-size: 11px; }
QLabel#encoderNow { color: #3fb950; }
QLabel#onAirBanner { background: #5a1714; color: #ffffff; border: 1px solid #e0312b; padding: 6px 10px; font-weight: bold; }
QLabel#eta { color: #c9ccd1; }
QLabel#playerView { background: #000000; color: #6b7079; border: 1px solid #2c3036; }
QLabel#playerTime { color: #e4e6ea; font-family: Consolas, "Courier New", monospace; }
QLabel#playerSpeed { color: #f28c1e; font-weight: bold; }
QPushButton { background: #22252a; color: #d8dade; border: 1px solid #33373e; padding: 5px 12px; }
QPushButton:hover { background: #2a2e34; }
QPushButton:pressed { background: #33373e; }
QPushButton:disabled { color: #5a5f67; border-color: #2a2e34; }
QPushButton#start { background: #1f4f2c; border-color: #3fb950; color: #ffffff; font-weight: bold; }
QPushButton#start:hover { background: #26603a; }
QPushButton#stop { background: #5a1714; border-color: #e0312b; color: #ffffff; font-weight: bold; }
QPushButton#start:disabled, QPushButton#stop:disabled { background: #1d2024; border-color: #2a2e34; color: #5a5f67; font-weight: normal; }
QComboBox, QLineEdit { background: #1b1d21; color: #d8dade; border: 1px solid #33373e; padding: 3px 6px; }
QComboBox QAbstractItemView { background: #1b1d21; color: #d8dade; selection-background-color: #a8561a; border: 1px solid #33373e; }
QTableWidget { background: #15171a; alternate-background-color: #1a1c20; color: #d8dade; gridline-color: #2c3036; border: 1px solid #2c3036; }
QTableWidget::item:selected { background: #2a3a4f; color: #ffffff; }
QHeaderView::section { background: #1d2024; color: #c9ccd1; border: 0; border-right: 1px solid #2c3036; border-bottom: 1px solid #2c3036; padding: 4px 6px; }
QProgressBar { background: #1b1d21; border: 1px solid #33373e; color: #ffffff; text-align: center; }
QProgressBar::chunk { background: #a8561a; }
QPlainTextEdit { background: #101114; color: #c9ccd1; border: 1px solid #2c3036; font-family: Consolas, "Courier New", monospace; font-size: 11px; }
QSplitter::handle { background: #2c3036; }
)";

/* a label that wraps by words and asks for the height of its text (never cut) */
class WrapLabel : public QLabel {
public:
	explicit WrapLabel(QWidget *parent, int maxChars = 22) : QLabel(parent), maxChars_(maxChars)
	{
		setWordWrap(true);
		setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
		setSizePolicy(QSizePolicy::Preferred, QSizePolicy::MinimumExpanding);
	}
	QSize sizeHint() const override
	{
		const QFontMetrics fm(font());
		int natural = 0;
		for (const QString &line : text().split('\n'))
			natural = std::max(natural, fm.horizontalAdvance(line));
		const int w = std::min(natural + 4, fm.averageCharWidth() * maxChars_);
		return {w, heightForWidth(w)};
	}
	QSize minimumSizeHint() const override { return sizeHint(); }

private:
	int maxChars_;
};

/* every word-wrapped label shows all of its text and no button is narrower than its text (demo check) */
inline QStringList CutTexts(QWidget *top)
{
	QStringList out;
	for (QLabel *l : top->findChildren<QLabel *>()) {
		if (!l->isVisibleTo(top) || l->text().isEmpty() || l->width() <= 0 || !l->wordWrap())
			continue;
		const int need = l->heightForWidth(l->width());
		if (need > l->height() + 1)
			out << QString("label «%1» %2x%3 needs %4 px").arg(l->text().left(40)).arg(l->width()).arg(l->height()).arg(need);
	}
	for (QPushButton *b : top->findChildren<QPushButton *>()) {
		if (!b->isVisibleTo(top) || b->text().isEmpty())
			continue;
		const int need = b->fontMetrics().horizontalAdvance(b->text()) + 12;
		if (b->width() < need)
			out << QString("button «%1» %2 px needs %3 px").arg(b->text()).arg(b->width()).arg(need);
	}
	for (QComboBox *c : top->findChildren<QComboBox *>()) {
		if (!c->isVisibleTo(top))
			continue;
		const int need = c->fontMetrics().horizontalAdvance(c->currentText()) + 30;
		if (c->width() < need)
			out << QString("list «%1» %2 px needs %3 px").arg(c->currentText()).arg(c->width()).arg(need);
	}
	return out;
}

/* the queue: rows are dragged to reorder the files (what runs next). The table is always redrawn from the
 * queue itself (Refresh), so a drop only tells the queue the new place and never moves rows in the model.
 * A drag that carries files is left to the window, which adds them to the queue. */
class QueueTable : public QTableWidget {
public:
	QueueTable(int rows, int cols, QWidget *parent) : QTableWidget(rows, cols, parent)
	{
		setDragEnabled(true);
		setAcceptDrops(true);
		viewport()->setAcceptDrops(true);
		setDropIndicatorShown(true);
		setDragDropMode(QAbstractItemView::InternalMove);
		setDefaultDropAction(Qt::MoveAction);
	}

	std::function<void(int, int)> onMoveRow; /* the row dragged, the row it must end up as */

protected:
	static bool Files(const QDropEvent *e) { return e->mimeData() && e->mimeData()->hasUrls(); }

	void dragEnterEvent(QDragEnterEvent *e) override
	{
		if (Files(e)) { /* the window takes it (files dropped anywhere on it are added) */
			e->ignore();
			return;
		}
		QTableWidget::dragEnterEvent(e);
	}
	void dragMoveEvent(QDragMoveEvent *e) override
	{
		if (Files(e)) {
			e->ignore();
			return;
		}
		QTableWidget::dragMoveEvent(e);
	}
	void dropEvent(QDropEvent *e) override
	{
		if (Files(e)) {
			e->ignore();
			return;
		}
		const int from = currentRow();
		const int at = rowAt(e->position().toPoint().y());
		/* where the row is put INTO the list as it is now, then the place it ends up at once its own row is gone */
		const int insert = at < 0 ? rowCount() : at + (dropIndicatorPosition() == QAbstractItemView::BelowItem ? 1 : 0);
		const int to = std::clamp(insert > from ? insert - 1 : insert, 0, std::max(0, rowCount() - 1));
		e->setDropAction(Qt::IgnoreAction); /* the queue is reordered, the model is left alone */
		e->accept();
		if (onMoveRow && from >= 0 && from != to)
			onMoveRow(from, to);
	}
};

class Window : public QWidget {
public:
	enum Column { ColFile, ColLength, ColSource, ColRange, ColStatus, ColProgress, ColCount };

	Window()
	{
		setObjectName("encoder");
		setAttribute(Qt::WA_StyledBackground);
		setStyleSheet(kStyle);
		setAcceptDrops(true);
		resize(1320, 820);
		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(10, 8, 10, 8);
		root->setSpacing(6);

		banner_ = new QLabel(this);
		banner_->setObjectName("onAirBanner");
		banner_->setWordWrap(true);
		banner_->hide();
		root->addWidget(banner_);

		auto *top = new QHBoxLayout();
		title_ = new QLabel("MyOBS Encoder", this);
		title_->setObjectName("title");
		top->addWidget(title_);
		subtitle_ = new WrapLabel(this, 70);
		subtitle_->setObjectName("hint");
		top->addWidget(subtitle_, 1);
		langLabel_ = new QLabel(this);
		top->addWidget(langLabel_);
		lang_ = new QComboBox(this);
		lang_->addItem("English", "en");
		lang_->addItem(QString::fromUtf8("Русский"), "ru");
		lang_->addItem(QString::fromUtf8("Қазақша"), "kk");
		lang_->setCurrentIndex(std::max(0, lang_->findData(texts::Language())));
		top->addWidget(lang_);
		root->addLayout(top);

		/* settings */
		auto *grid = new QGridLayout();
		grid->setHorizontalSpacing(8);
		grid->setVerticalSpacing(5);
		auto label = [&](int row, int col) {
			auto *l = new WrapLabel(this);
			grid->addWidget(l, row, col);
			return l;
		};
		lPreset_ = label(0, 0);
		preset_ = new QComboBox(this);
		grid->addWidget(preset_, 0, 1);
		lEncoderNow_ = label(0, 2);
		encoderNow_ = new WrapLabel(this, 50);
		encoderNow_->setObjectName("encoderNow");
		grid->addWidget(encoderNow_, 0, 3);

		lSize_ = label(1, 0);
		size_ = new QComboBox(this);
		grid->addWidget(size_, 1, 1);
		lRate_ = label(1, 2);
		rate_ = new QComboBox(this);
		grid->addWidget(rate_, 1, 3);

		lDeint_ = label(2, 0);
		deint_ = new QComboBox(this);
		grid->addWidget(deint_, 2, 1);
		lLoud_ = label(2, 2);
		loud_ = new QComboBox(this);
		grid->addWidget(loud_, 2, 3);

		lSound_ = label(3, 0);
		sound_ = new QComboBox(this);
		grid->addWidget(sound_, 3, 1);
		lFamily_ = label(3, 2);
		auto *encRow = new QHBoxLayout();
		family_ = new QComboBox(this);
		gpu_ = new QComboBox(this);
		lGpu_ = new QLabel(this);
		encRow->addWidget(family_);
		encRow->addWidget(lGpu_);
		encRow->addWidget(gpu_, 1);
		grid->addLayout(encRow, 3, 3);

		lFolder_ = label(4, 0);
		auto *folderRow = new QHBoxLayout();
		folder_ = new QComboBox(this);
		ownFolder_ = new QLineEdit(this);
		browse_ = new QPushButton(this);
		folderRow->addWidget(folder_);
		folderRow->addWidget(ownFolder_, 1);
		folderRow->addWidget(browse_);
		grid->addLayout(folderRow, 4, 1);
		lExisting_ = label(4, 2);
		existing_ = new QComboBox(this);
		grid->addWidget(existing_, 4, 3);

		lPattern_ = label(5, 0);
		auto *patternCol = new QVBoxLayout();
		patternCol->setSpacing(2);
		pattern_ = new QLineEdit(this);
		patternHelp_ = new WrapLabel(this, 90);
		patternHelp_->setObjectName("hint");
		patternCol->addWidget(pattern_);
		patternCol->addWidget(patternHelp_);
		grid->addLayout(patternCol, 5, 1, 1, 3);

		/* the codec: the working H.264 or ProRes (its profile), the alpha on / off */
		lCodec_ = label(6, 0);
		codec_ = new QComboBox(this);
		codec_->setObjectName("codec");
		grid->addWidget(codec_, 6, 1);
		auto *codecRow = new QHBoxLayout();
		lProres_ = new QLabel(this);
		prores_ = new QComboBox(this);
		prores_->setObjectName("proresProfile");
		alpha_ = new QCheckBox(this);
		alpha_->setObjectName("keepAlpha");
		codecRow->addWidget(lProres_);
		codecRow->addWidget(prores_);
		codecRow->addSpacing(12);
		codecRow->addWidget(alpha_);
		codecRow->addStretch(1);
		grid->addLayout(codecRow, 6, 2, 1, 2);

		/* the quality: a level, or an own bit rate */
		lQuality_ = label(7, 0);
		auto *qualityRow = new QHBoxLayout();
		quality_ = new QComboBox(this);
		quality_->setObjectName("quality");
		kbps_ = new QSpinBox(this);
		kbps_->setObjectName("ownBitrate");
		kbps_->setRange(2, 400);
		kbps_->setValue(40);
		qualityRow->addWidget(quality_, 1);
		qualityRow->addWidget(kbps_);
		grid->addLayout(qualityRow, 7, 1);
		qualityNow_ = new WrapLabel(this, 50);
		qualityNow_->setObjectName("hint");
		grid->addWidget(qualityNow_, 7, 2, 1, 2);
		grid->setColumnStretch(1, 1);
		grid->setColumnStretch(3, 1);
		root->addLayout(grid);

		/* the queue | the player */
		auto *split = new QSplitter(Qt::Horizontal, this);
		split->setChildrenCollapsible(false);
		auto *left = new QWidget(split);
		auto *lv = new QVBoxLayout(left);
		lv->setContentsMargins(0, 0, 0, 0);
		lv->setSpacing(5);
		queueTitle_ = new QLabel(left);
		queueTitle_->setObjectName("section");
		lv->addWidget(queueTitle_);
		table_ = new QueueTable(0, ColCount, left);
		table_->setSelectionBehavior(QAbstractItemView::SelectRows);
		table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
		table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
		table_->setAlternatingRowColors(true);
		table_->setWordWrap(true);
		table_->verticalHeader()->hide();
		table_->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
		table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
		table_->horizontalHeader()->setSectionResizeMode(ColFile, QHeaderView::Stretch);
		table_->horizontalHeader()->setSectionResizeMode(ColSource, QHeaderView::ResizeToContents);
		table_->horizontalHeader()->setSectionResizeMode(ColLength, QHeaderView::ResizeToContents);
		table_->horizontalHeader()->setSectionResizeMode(ColRange, QHeaderView::ResizeToContents);
		table_->horizontalHeader()->setSectionResizeMode(ColStatus, QHeaderView::ResizeToContents);
		table_->setColumnWidth(ColProgress, 110);
		table_->setContextMenuPolicy(Qt::CustomContextMenu);
		table_->setFocusPolicy(Qt::ClickFocus);
		table_->onMoveRow = [this](int from, int to) { MoveRow(from, to); };
		lv->addWidget(table_, 1);
		dropHint_ = new WrapLabel(left, 120);
		dropHint_->setObjectName("hint");
		lv->addWidget(dropHint_);
		auto *buttons = new QHBoxLayout();
		buttons->setSpacing(6);
		add_ = new QPushButton(left);
		remove_ = new QPushButton(left);
		start_ = new QPushButton(left);
		start_->setObjectName("start");
		stop_ = new QPushButton(left);
		stop_->setObjectName("stop");
		cancel_ = new QPushButton(left);
		for (QPushButton *b : {add_, remove_, start_, stop_, cancel_}) {
			b->setFocusPolicy(Qt::NoFocus);
			buttons->addWidget(b);
		}
		buttons->addStretch(1);
		eta_ = new QLabel(left);
		eta_->setObjectName("eta");
		buttons->addWidget(eta_);
		lv->addLayout(buttons);
		split->addWidget(left);

		auto *right = new QWidget(split);
		auto *rv = new QVBoxLayout(right);
		rv->setContentsMargins(0, 0, 0, 0);
		rv->setSpacing(5);
		playerTitle_ = new QLabel(right);
		playerTitle_->setObjectName("section");
		rv->addWidget(playerTitle_);
		player_ = new Player(right);
		rv->addWidget(player_, 1);
		split->addWidget(right);
		split->setStretchFactor(0, 3);
		split->setStretchFactor(1, 2);
		root->addWidget(split, 1);

		logTitle_ = new QLabel(this);
		logTitle_->setObjectName("section");
		root->addWidget(logTitle_);
		log_ = new QPlainTextEdit(this);
		log_->setReadOnly(true);
		log_->setMaximumBlockCount(2000);
		log_->setFixedHeight(log_->fontMetrics().lineSpacing() * 5 + 12);
		log_->setFocusPolicy(Qt::ClickFocus);
		root->addWidget(log_);

		FillLists();
		LoadSettings();
		Retranslate();

		/* wiring */
		connect(lang_, &QComboBox::currentIndexChanged, this, [this]() {
			texts::SetLanguage(lang_->currentData().toString());
			QSettings().setValue("ui/language", lang_->currentData().toString());
			Retranslate();
		});
		connect(preset_, &QComboBox::activated, this, [this](int i) { ApplyPreset(i); });
		for (QComboBox *c : {size_, rate_})
			connect(c, &QComboBox::activated, this, [this]() {
				MatchPreset();
				Apply();
			});
		for (QComboBox *c : {deint_, loud_, sound_, folder_, existing_, quality_, codec_, prores_})
			connect(c, &QComboBox::activated, this, [this]() { Apply(); });
		connect(alpha_, &QCheckBox::toggled, this, [this]() { Apply(); });
		connect(kbps_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this]() { Apply(); });
		for (QComboBox *c : {family_, gpu_})
			connect(c, &QComboBox::activated, this, [this]() {
				Apply();
				CheckEncoder();
			});
		connect(ownFolder_, &QLineEdit::editingFinished, this, [this]() { Apply(); });
		connect(pattern_, &QLineEdit::textChanged, this, [this]() { Apply(); });
		connect(browse_, &QPushButton::clicked, this, [this]() {
			const QString d = QFileDialog::getExistingDirectory(this, T("Folder for the encoded files"), ownFolder_->text());
			if (d.isEmpty())
				return;
			ownFolder_->setText(QDir::toNativeSeparators(d));
			folder_->setCurrentIndex(1);
			Apply();
		});
		connect(add_, &QPushButton::clicked, this, [this]() {
			const QStringList files = QFileDialog::getOpenFileNames(
				this, T("Add video files"), QSettings().value("lastDir").toString(),
				T("Video") + " (*.mp4 *.mov *.mkv *.avi *.mxf *.m4v *.ts *.mts *.m2ts *.webm *.mpg *.mpeg *.wmv *.flv *.dv);;" + T("All files") +
					" (*.*)");
			if (!files.isEmpty())
				QSettings().setValue("lastDir", QFileInfo(files.front()).absolutePath());
			AddFiles(files);
		});
		connect(remove_, &QPushButton::clicked, this, [this]() {
			for (int id : SelectedIds())
				queue_.Remove(id);
			Refresh();
		});
		connect(start_, &QPushButton::clicked, this, [this]() { StartQueue(true); });
		connect(stop_, &QPushButton::clicked, this, [this]() {
			queue_.Stop();
			Log(T("Stopped: the running file goes back to waiting."));
		});
		connect(cancel_, &QPushButton::clicked, this, [this]() {
			for (int id : SelectedIds()) {
				const Item it = queue_.Get(id);
				if (it.state == State::Running || it.state == State::Waiting) {
					queue_.CancelItem(id);
					Log(T("Cancelled") + ": " + Name(it));
				}
			}
		});
		connect(table_, &QTableWidget::itemSelectionChanged, this, [this]() { SelectionChanged(); });
		connect(table_, &QWidget::customContextMenuRequested, this, [this](const QPoint &at) { RowMenu(at); });
		player_->onRange = [this](int64_t in, int64_t out) {
			if (shownId_ && !queue_.SetRange(shownId_, in, out))
				Log(T("The range of a file that is being encoded does not change."));
			Refresh();
		};

		queue_.onFinished = [p = QPointer<Window>(this)](const Item &it) {
			QMetaObject::invokeMethod(qApp, [p, it]() {
				if (p)
					p->Finished(it);
			});
		};
		qApp->installEventFilter(this);
		connect(&refresh_, &QTimer::timeout, this, [this]() { Refresh(); });
		refresh_.start(250);
		connect(&status_, &QTimer::timeout, this, [this]() { CheckMyObs(); });
		status_.start(1000);
		CheckMyObs();
		CheckEncoder();
		Apply();
		Refresh();
		Log(T("Ready. FFmpeg libraries:") + " " + QString::fromUtf8(av_version_info()));
	}

	~Window() override { qApp->removeEventFilter(this); }

	Queue &QueueRef() { return queue_; }
	Player *PlayerRef() { return player_; }
	QueueTable *Table() { return table_; }

	/* the file of row `from` put at row `to` (a drop, the row menu, the demo); the table is redrawn at once */
	bool MoveRow(int from, int to)
	{
		if (from < 0 || from >= (int)rowIds_.size() || to < 0 || to >= (int)rowIds_.size() || from == to)
			return false;
		const int id = rowIds_[(size_t)from];
		if (!queue_.MoveTo(id, to))
			return false;
		Refresh();
		for (int r = 0; r < (int)rowIds_.size(); r++)
			if (rowIds_[(size_t)r] == id)
				table_->selectRow(r);
		Log(T("The queue order changed: the first file still waiting is the one that runs next."));
		return true;
	}

	/* files from the window, a drop, the command line or MyOBS */
	void AddFiles(const QStringList &files)
	{
		for (const QString &f : files)
			AddFile(f, 0, -1, QString());
	}
	int AddFile(const QString &path, int64_t in, int64_t out, const QString &tag)
	{
		const QFileInfo fi(path);
		if (!fi.isFile()) {
			Log(T("Not a file") + ": " + path);
			return 0;
		}
		const int id = queue_.Add(QDir::toNativeSeparators(fi.absoluteFilePath()).toStdString(), in, out, tag.toStdString());
		const Item it = queue_.Get(id);
		if (it.state == State::Failed)
			Log(T("Cannot read") + " " + fi.fileName() + ": " + T(it.error.c_str()));
		else if (IsWorkingCodec(it.info))
			Log(fi.fileName() + ": " + T("already in the working codec (it can still be encoded, e.g. to cut it)"));
		Refresh();
		if (table_->rowCount() == 1)
			table_->selectRow(0);
		return id;
	}

	/* MyOBS asked: the clips' files into the queue with their in / out */
	void TakeRequests()
	{
		const auto requests = myobs::enclink::TakeRequests();
		for (const auto &r : requests) {
			QJsonObject tag;
			tag["clip"] = r.clip;
			tag["name"] = r.name;
			const int id = AddFile(r.path, r.in, r.out, QString::fromUtf8(QJsonDocument(tag).toJson(QJsonDocument::Compact)));
			if (id)
				Log(T("From MyOBS") + ": «" + r.name + "» — " + QFileInfo(r.path).fileName() +
				    (r.in > 0 || r.out >= 0 ? QString(" [%1..%2]").arg(r.in).arg(r.out < 0 ? QString("end") : QString::number(r.out)) : QString()));
		}
		if (!requests.isEmpty()) {
			if (isMinimized())
				showNormal();
			raise();
			activateWindow();
		}
	}

	void StartQueue(bool ask)
	{
		const auto st = myobs::enclink::ReadStatus();
		if (st.OnAir()) {
			if (ask && QMessageBox::warning(this, "MyOBS Encoder",
							T("MyOBS is on air now (%1).\n\nEncoding takes processor and graphics card time and can disturb the show. "
							  "Prepare the clips before the show.\n\nStart anyway, at low priority?")
								.arg(OnAirWhat(st)),
							QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
				return;
			SetLowPriority(true);
		} else {
			SetLowPriority(false);
		}
		queue_.Start();
		Log(T("Started."));
	}

	void SetLowPriority(bool on)
	{
		if (on == low_)
			return;
		low_ = on;
		queue_.SetLowPriority(on);
#ifdef _WIN32
		SetPriorityClass(GetCurrentProcess(), on ? IDLE_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
#endif
		Log(on ? T("Low priority: MyOBS keeps the processor and the graphics card first.") : T("Normal priority."));
	}

	void Log(const QString &line)
	{
		log_->appendPlainText(QTime::currentTime().toString("HH:mm:ss") + "  " + line);
	}
	void SelectRow(int row) { table_->selectRow(row); }
	bool OnAirShown() const { return !banner_->isHidden(); }
	/* demo: MyOBS's state without MyOBS */
	void SetDemoStatus(const myobs::enclink::Status &s)
	{
		demoStatus_ = s;
		demo_ = true;
		CheckMyObs();
	}

protected:
	bool eventFilter(QObject *o, QEvent *e) override
	{
		if (e->type() == QEvent::KeyPress && isActiveWindow()) {
			QWidget *f = QApplication::focusWidget();
			const bool typing = qobject_cast<QLineEdit *>(f) || (f && f->inherits("QComboBoxPrivateContainer"));
			if (!typing) {
				auto *k = static_cast<QKeyEvent *>(e);
				if (player_->Key(k->key(), k->modifiers()))
					return true;
			}
		}
		return QWidget::eventFilter(o, e);
	}
	void dragEnterEvent(QDragEnterEvent *e) override
	{
		if (e->mimeData()->hasUrls())
			e->acceptProposedAction();
	}
	void dropEvent(QDropEvent *e) override
	{
		QStringList files;
		for (const QUrl &u : e->mimeData()->urls())
			if (u.isLocalFile()) {
				const QFileInfo fi(u.toLocalFile());
				if (fi.isDir()) {
					for (const QFileInfo &f : QDir(fi.absoluteFilePath()).entryInfoList(QDir::Files, QDir::Name))
						files << f.absoluteFilePath();
				} else {
					files << fi.absoluteFilePath();
				}
			}
		AddFiles(files);
	}
	void closeEvent(QCloseEvent *e) override
	{
		if (queue_.Busy() && QMessageBox::question(this, "MyOBS Encoder", T("A file is being encoded. Stop and close?"),
							   QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
			e->ignore();
			return;
		}
		queue_.Stop();
		e->accept();
	}

private:
	struct Preset {
		const char *key; // texts key
		int w, h, num, den;
		const char *tag;
	};
	static const std::vector<Preset> &Presets()
	{
		static const std::vector<Preset> p = {
			{"Working codec 1080 (rate as the source)", 1920, 1080, 0, 1, "1080p"},
			{"As the MyOBS project", -1, -1, -1, -1, "project"},
			{"4K 2160 (rate as the source)", 3840, 2160, 0, 1, "2160p"},
			{"As the source (size and rate)", 0, 0, 0, 1, "source"},
		};
		return p;
	}

	void FillLists()
	{
		size_->clear();
		size_->addItem(QString(), QSize(0, 0));
		for (QSize s : {QSize(1280, 720), QSize(1920, 1080), QSize(2560, 1440), QSize(3840, 2160), QSize(720, 1280), QSize(1080, 1920)})
			size_->addItem(QString("%1\u00D7%2").arg(s.width()).arg(s.height()), s);
		rate_->clear();
		rate_->addItem(QString(), QPoint(0, 1));
		for (QPoint r : {QPoint(24000, 1001), QPoint(24, 1), QPoint(25, 1), QPoint(30000, 1001), QPoint(30, 1), QPoint(50, 1),
				 QPoint(60000, 1001), QPoint(60, 1)})
			rate_->addItem(RateName(r.x(), r.y()), r);
		gpu_->clear();
		gpu_->addItem(QString(), QString());
		for (const Gpu &g : Gpus())
			gpu_->addItem(QString::fromStdString(g.name), QString::fromStdString(g.name));
		for (QComboBox *c : {preset_, deint_, loud_, sound_, family_, folder_, existing_, quality_})
			c->clear();
		for (int q = 0; q < kQualityLevels; q++)
			quality_->addItem(QString(), q);
		quality_->addItem(QString(), -1); /* an own bit rate */
		codec_->clear();
		for (int c = 0; c < 3; c++)
			codec_->addItem(QString(), c);
		prores_->clear();
		for (int p = 0; p < kProResProfiles; p++)
			prores_->addItem(QString("ProRes ") + ProResProfileName(p), p);
		for (size_t i = 0; i < Presets().size(); i++)
			preset_->addItem(QString(), (int)i);
		preset_->addItem(QString(), -1); /* own settings */
		for (int i = 0; i < 3; i++)
			deint_->addItem(QString(), i);
		for (int v : {0, -23, -16})
			loud_->addItem(QString(), v);
		/* AAC first (the default, a .mp4 file), then PCM 16 and PCM 24 (.mov) - the data is AudioCodec */
		for (AudioCodec a : {AudioCodec::Aac320, AudioCodec::Pcm16, AudioCodec::Pcm24})
			sound_->addItem(QString(), (int)a);
		for (int i = 0; i < 5; i++)
			family_->addItem(QString(), i);
		for (int i = 0; i < 2; i++)
			folder_->addItem(QString(), i);
		for (int i = 0; i < 2; i++)
			existing_->addItem(QString(), i);
	}

	static QString RateName(int num, int den)
	{
		const double f = (double)num / den;
		return std::fabs(f - std::round(f)) < 0.001 ? QString::number((int)std::lround(f)) : QString::number(f, 'f', f < 30 ? 3 : 2);
	}

	void Retranslate()
	{
		setWindowTitle("MyOBS Encoder");
		subtitle_->setText(T("Prepares clips for the show: the working codec of MyOBS (H.264, a key frame every 10 frames, "
				     "no B-frames, 40 Mbit/s, MKV) - instant seeking in the «Clip» input. Only before the show: "
				     "during a show the Encoder only warns."));
		langLabel_->setText(T("Language"));
		lPreset_->setText(T("Preset"));
		lEncoderNow_->setText(T("Encodes on"));
		lSize_->setText(T("Size"));
		lRate_->setText(T("Frame rate"));
		lDeint_->setText(T("Deinterlace (automatic for interlaced files)"));
		lQuality_->setText(T("Quality"));
		quality_->setItemText(0, T("Economy") + " — 20 " + T("Mbit/s"));
		quality_->setItemText(1, T("Working") + " — 40 " + T("Mbit/s"));
		quality_->setItemText(2, T("High") + " — 80 " + T("Mbit/s"));
		quality_->setItemText(3, T("Maximum") + " — 150 " + T("Mbit/s"));
		quality_->setItemText(4, T("Own bit rate"));
		kbps_->setSuffix(" " + T("Mbit/s"));
		kbps_->setToolTip(T("The video's bit rate for H.264 (constant, CBR), exactly as given whatever the size"));
		lCodec_->setText(T("Codec"));
		codec_->setItemText(0, T("Automatic: working H.264, files with alpha - ProRes 4444"));
		codec_->setItemText(1, T("Working codec H.264"));
		codec_->setItemText(2, T("ProRes"));
		codec_->setToolTip(T("H.264: the MyOBS working codec (key frame every 10 frames, small files). ProRes: every frame a key frame, bigger files, for editing and graphics; 4444 and 4444 XQ can keep an alpha channel."));
		lProres_->setText(T("Profile:"));
		alpha_->setText(T("Alpha channel"));
		alpha_->setToolTip(T("Keep the source's transparency: ProRes 4444 / 4444 XQ (and Automatic) carry it; H.264 and ProRes 422 cannot. Off: the picture without transparency."));
		quality_->setToolTip(T("The bit rate of the video (constant, CBR) for a 1080 picture; a bigger picture gets more (4K about 3 times). High and Maximum also use the encoder's slower, finer settings. Working = what MyOBS records itself."));
		lLoud_->setText(T("Loudness"));
		lSound_->setText(T("Sound"));
		lFamily_->setText(T("Encoder"));
		lGpu_->setText(T("card"));
		lFolder_->setText(T("Save to"));
		lExisting_->setText(T("If the file exists"));
		lPattern_->setText(T("File name"));
		queueTitle_->setText(T("Queue"));
		playerTitle_->setText(T("Preview and in / out"));
		logTitle_->setText(T("Log and errors"));
		dropHint_->setText(T("Drag video files or folders here, or «+ Add files…». Click a file - its picture and in / out on the right. Drag a row to put it earlier or later in the queue."));
		add_->setText(T("+ Add files…"));
		remove_->setText(T("Remove"));
		start_->setText(T("Start"));
		stop_->setText(T("Stop"));
		cancel_->setText(T("Cancel file"));
		browse_->setText(T("Folder…"));
		start_->setToolTip(T("Encode the waiting files one after another"));
		stop_->setToolTip(T("Stop now: the running file goes back to waiting, its unfinished file is deleted"));
		cancel_->setToolTip(T("Take the chosen files out of the work (a running one stops, the queue goes on)"));
		ownFolder_->setPlaceholderText(T("Folder for the encoded files"));
		pattern_->setPlaceholderText("{name}_work");
		const int presetNow = preset_->currentIndex();
		for (size_t i = 0; i < Presets().size(); i++)
			preset_->setItemText((int)i, PresetText(i));
		preset_->setItemText((int)Presets().size(), T("Own settings"));
		preset_->setCurrentIndex(presetNow);
		size_->setItemText(0, T("As the source"));
		rate_->setItemText(0, T("As the source"));
		gpu_->setItemText(0, T("Automatic"));
		deint_->setItemText(0, T("Automatic"));
		deint_->setItemText(1, T("Always"));
		deint_->setItemText(2, T("Never"));
		loud_->setItemText(0, T("As it is"));
		loud_->setItemText(1, T("-23 LUFS (EBU R128, TV)"));
		loud_->setItemText(2, T("-16 LUFS (internet)"));
		sound_->setItemText(0, T("AAC 320 kbit/s — .mp4 file"));
		sound_->setItemText(1, T("PCM 16 bit 48 kHz — .mov file"));
		sound_->setItemText(2, T("PCM 24 bit 48 kHz — .mov file"));
		family_->setItemText(0, T("Automatic"));
		family_->setItemText(1, "NVIDIA NVENC");
		family_->setItemText(2, "AMD AMF");
		family_->setItemText(3, "Intel Quick Sync");
		family_->setItemText(4, T("x264 (processor)"));
		folder_->setItemText(0, T("Next to the source"));
		folder_->setItemText(1, T("Own folder"));
		existing_->setItemText(0, T("Overwrite"));
		existing_->setItemText(1, T("Skip"));
		deint_->setToolTip(T("Interlaced video (25i, 29.97i) is made progressive (bwdif). Automatic: only files that are interlaced."));
		loud_->setToolTip(T("One gain for the whole file, measured by EBU R128 (integrated loudness); never louder than -1 dBFS peak."));
		sound_->setToolTip(T("The sound also chooses the file: AAC goes into MP4, PCM into MOV (MP4 does not carry PCM for Resolve or Premiere). PCM: every sample exact after a seek - the clip jumps without a click; AAC: a smaller file."));
		family_->setToolTip(T("NVENC, AMF, Quick Sync encode on the graphics card; x264 on the processor (slower). Automatic: the card's own, else the next one."));
		gpu_->setToolTip(T("The graphics card by its name (as in MyOBS). NVENC: the card's number among the NVIDIA cards."));
		existing_->setToolTip(T("Skip: a file whose result is already there is not encoded again"));
		player_->Retranslate();
		table_->setHorizontalHeaderLabels({T("File"), T("Length"), T("Source"), T("In / out"), T("Status"), T("Progress")});
		UpdatePatternHelp();
		UpdateEncoderNow();
		CheckMyObs();
		Refresh(true);
	}

	QString PresetText(size_t i) const
	{
		const Preset &p = Presets()[i];
		if (p.w < 0) {
			const QSize s = ProjectSize();
			const QPoint r = ProjectRate();
			return T(p.key) + QString(" (%1\u00D7%2 %3)").arg(s.width()).arg(s.height()).arg(RateName(r.x(), r.y())) +
			       (myobsRunning_ ? QString() : " — " + T("MyOBS is not running: its last format"));
		}
		return T(p.key);
	}

	QSize ProjectSize() const { return project_.width() > 0 ? project_ : QSize(1920, 1080); }
	QPoint ProjectRate() const { return projectRate_.x() > 0 ? projectRate_ : QPoint(50, 1); }

	void SelectData(QComboBox *c, const QVariant &v, const QString &textIfNew)
	{
		int i = c->findData(v);
		if (i < 0) {
			c->addItem(textIfNew, v);
			i = c->count() - 1;
		}
		c->setCurrentIndex(i);
	}

	void ApplyPreset(int index)
	{
		const int i = preset_->itemData(index).toInt();
		if (i < 0 || i >= (int)Presets().size())
			return;
		const Preset &p = Presets()[(size_t)i];
		QSize s(p.w, p.h);
		QPoint r(p.num, p.den);
		if (p.w < 0) {
			s = ProjectSize();
			r = ProjectRate();
		}
		SelectData(size_, s, QString("%1\u00D7%2").arg(s.width()).arg(s.height()));
		SelectData(rate_, r, RateName(r.x(), r.y()));
		Apply();
	}

	/* the preset that has the chosen size and rate («own» when none) */
	void MatchPreset()
	{
		const QSize s = size_->currentData().toSize();
		const QPoint r = rate_->currentData().toPoint();
		int found = (int)Presets().size();
		for (size_t i = 0; i < Presets().size(); i++) {
			const Preset &p = Presets()[i];
			const QSize ps = p.w < 0 ? ProjectSize() : QSize(p.w, p.h);
			const QPoint pr = p.w < 0 ? ProjectRate() : QPoint(p.num, p.den);
			if (ps == s && (pr == r || (pr.x() == 0 && r.x() == 0))) {
				found = (int)i;
				break;
			}
		}
		const int now = preset_->currentIndex();
		/* the project preset stays chosen when the project has the 1080p50 format too */
		if (now >= 0 && now < (int)Presets().size()) {
			const Preset &p = Presets()[(size_t)now];
			const QSize ps = p.w < 0 ? ProjectSize() : QSize(p.w, p.h);
			const QPoint pr = p.w < 0 ? ProjectRate() : QPoint(p.num, p.den);
			if (ps == s && (pr == r || (pr.x() == 0 && r.x() == 0)))
				found = now;
		}
		preset_->setCurrentIndex(found);
	}

	Settings CurrentSettings() const
	{
		Settings s;
		const QSize sz = size_->currentData().toSize();
		s.width = sz.width();
		s.height = sz.height();
		const QPoint r = rate_->currentData().toPoint();
		s.fpsNum = r.x();
		s.fpsDen = std::max(1, r.y());
		s.deinterlace = (Deinterlace)deint_->currentData().toInt();
		s.quality = std::clamp(quality_->currentData().toInt(), -1, kQualityLevels - 1);
		s.kbps = kbps_->value() * 1000;
		s.codec = (VCodec)std::clamp(codec_->currentData().toInt(), 0, 2);
		s.prores = std::clamp(prores_->currentData().toInt(), 0, kProResProfiles - 1);
		s.keepAlpha = alpha_->isChecked();
		s.loudness = loud_->currentData().toInt();
		s.audio = (AudioCodec)sound_->currentData().toInt();
		s.family = (Family)family_->currentData().toInt();
		s.gpu = gpu_->currentData().toString().toStdString();
		return s;
	}

	OutputRule CurrentRule() const
	{
		OutputRule r;
		r.folder = (Folder)folder_->currentData().toInt();
		r.ownFolder = ownFolder_->text().trimmed().toStdString();
		r.pattern = pattern_->text().trimmed().isEmpty() ? std::string("{name}_work") : pattern_->text().trimmed().toStdString();
		r.existing = (Existing)existing_->currentData().toInt();
		const int p = preset_->currentData().toInt();
		r.presetTag = p >= 0 && p < (int)Presets().size() ? Presets()[(size_t)p].tag : "own";
		r.ext = OutputExtension((AudioCodec)sound_->currentData().toInt());
		return r;
	}

	void Apply()
	{
		ownFolder_->setEnabled(folder_->currentData().toInt() == 1);
		browse_->setEnabled(true);
		UpdateQualityNow();
		queue_.SetSettings(CurrentSettings());
		queue_.SetRule(CurrentRule());
		UpdatePatternHelp();
		if (loading_)
			return;
		QSettings st;
		st.setValue("preset", preset_->currentIndex());
		st.setValue("size", size_->currentData());
		st.setValue("rate", rate_->currentData());
		st.setValue("deinterlace", deint_->currentData());
		st.setValue("quality", quality_->currentData());
		st.setValue("ownMbps", kbps_->value());
		st.setValue("codec", codec_->currentData());
		st.setValue("prores", prores_->currentData());
		st.setValue("keepAlpha", alpha_->isChecked());
		st.setValue("loudness", loud_->currentData());
		st.setValue("sound", sound_->currentData());
		st.setValue("encoder", family_->currentData());
		st.setValue("gpu", gpu_->currentData());
		st.setValue("folder", folder_->currentData());
		st.setValue("ownFolder", ownFolder_->text());
		st.setValue("pattern", pattern_->text());
		st.setValue("existing", existing_->currentData());
	}

	void LoadSettings()
	{
		loading_ = true;
		QSettings st;
		/* the card MyOBS draws on (its saved name), until the operator chooses */
		const QString myobsGpu = QSettings("MyOBS", "MyOBS").value("video/renderGpu").toString();
		const auto pick = [](QComboBox *c, const QVariant &v) {
			const int i = c->findData(v);
			if (i >= 0)
				c->setCurrentIndex(i);
		};
		const int preset = st.value("preset", 0).toInt();
		preset_->setCurrentIndex(std::clamp(preset, 0, preset_->count() - 1));
		if (st.contains("size")) {
			const QSize s = st.value("size").toSize();
			SelectData(size_, s, QString("%1\u00D7%2").arg(s.width()).arg(s.height()));
			const QPoint r = st.value("rate").toPoint();
			SelectData(rate_, r, RateName(r.x(), std::max(1, r.y())));
		} else {
			ApplyPreset(0);
		}
		pick(deint_, st.value("deinterlace", 0));
		pick(quality_, st.value("quality", 1));
		kbps_->setValue(st.value("ownMbps", 40).toInt());
		pick(codec_, st.value("codec", 0));
		pick(prores_, st.value("prores", 4));
		alpha_->setChecked(st.value("keepAlpha", true).toBool());
		/* 0.18: the presets keep the source's frame rate; a stored 50 of the old 1080p50 / 2160p50 goes back to it once */
		if (!st.value("rateSourceDefault", false).toBool()) {
			st.setValue("rateSourceDefault", true);
			if (preset == 0 || preset == 2) {
				SelectData(rate_, QPoint(0, 1), T("As the source"));
				st.setValue("rate", QPoint(0, 1));
			}
		}
		pick(loud_, st.value("loudness", 0));
		/* 0.13: AAC (a .mp4) is the default; the PCM 24 stored before was the old default - moved once */
		if (!st.value("soundAacDefault", false).toBool()) {
			st.setValue("soundAacDefault", true);
			if (st.value("sound", (int)AudioCodec::Pcm24).toInt() == (int)AudioCodec::Pcm24)
				st.setValue("sound", (int)AudioCodec::Aac320);
		}
		pick(sound_, st.value("sound", (int)AudioCodec::Aac320));
		pick(family_, st.value("encoder", 0));
		pick(gpu_, st.value("gpu", myobsGpu));
		pick(folder_, st.value("folder", 0));
		pick(existing_, st.value("existing", 0));
		ownFolder_->setText(st.value("ownFolder").toString());
		pattern_->setText(st.value("pattern", "{name}_work").toString());
		loading_ = false;
	}

	void UpdatePatternHelp()
	{
		OutputRule r = CurrentRule();
		const std::string ex = OutputPath("C:/Clips/interview.mov", r, 120, 900);
		patternHelp_->setText(T("{name} - the source's name, {preset}, {in}, {out} - the range. The extension follows the sound: .mp4 with AAC, .mov with PCM. Example:") + " " +
				      QDir::toNativeSeparators(QString::fromStdString(ex)));
	}

	void CheckEncoder()
	{
		encoderTitle_.clear();
		encoderChecking_ = true;
		UpdateEncoderNow();
		const Settings s = CurrentSettings();
		const int generation = ++encoderGeneration_;
		std::thread([p = QPointer<Window>(this), s, generation]() {
			const QString t = QString::fromStdString(WorkingEncoderTitle(s));
			QMetaObject::invokeMethod(qApp, [p, t, generation]() {
				if (!p || generation != p->encoderGeneration_)
					return;
				p->encoderTitle_ = t;
				p->encoderChecking_ = false;
				p->UpdateEncoderNow();
			});
		}).detach();
	}

	void UpdateEncoderNow()
	{
		if (encoderChecking_)
			encoderNow_->setText(T("checking…"));
		else if (encoderTitle_.isEmpty())
			encoderNow_->setText(T("no H.264 encoder opens on this computer"));
		else
			encoderNow_->setText(encoderTitle_ + (encoderTitle_ == "x264" ? " — " + T("on the processor (no graphics card encoder here)") : QString()));
	}

	static QString OnAirWhat(const myobs::enclink::Status &s)
	{
		QStringList w;
		if (s.stream)
			w << T("streaming");
		if (s.record)
			w << T("recording");
		if (s.screens)
			w << T("screens");
		if (s.outputs)
			w << T("NDI / SRT outputs");
		return w.join(", ");
	}

	void CheckMyObs()
	{
		const auto st = demo_ ? demoStatus_ : myobs::enclink::ReadStatus();
		if (st.running != myobsRunning_ || (st.running && (QSize(st.width, st.height) != project_ || QPoint(st.fpsNum, st.fpsDen) != projectRate_))) {
			myobsRunning_ = st.running;
			if (st.running && st.width > 0) {
				project_ = QSize(st.width, st.height);
				projectRate_ = QPoint(st.fpsNum, st.fpsDen);
				QSettings().setValue("project/size", project_);
				QSettings().setValue("project/rate", projectRate_);
			} else if (project_.width() <= 0) {
				project_ = QSettings().value("project/size", QSize(1920, 1080)).toSize();
				projectRate_ = QSettings().value("project/rate", QPoint(50, 1)).toPoint();
			}
			const int now = preset_->currentIndex();
			for (size_t i = 0; i < Presets().size(); i++)
				preset_->setItemText((int)i, PresetText(i));
			preset_->setCurrentIndex(now);
		}
		const bool onAir = st.OnAir();
		if (onAir) {
			banner_->setText(QString::fromUtf8("\u26A0 ") + T("MyOBS is on air now: %1. Encoding takes processor and graphics card time and can disturb the show - "
									   "prepare clips before the show. The queue starts only after a confirmation and runs at low priority.")
								 .arg(OnAirWhat(st)));
			if (queue_.Running() && !low_) {
				SetLowPriority(true);
				Log(T("MyOBS went on air: the encoding continues at low priority."));
			}
		}
		banner_->setVisible(onAir);
		if (!demo_ && myobsRunning_)
			TakeRequests(); /* requests also arrive without a wake-up (MyOBS found no Encoder running yet) */
	}

	QString Name(const Item &it) const
	{
		return QFileInfo(QString::fromStdString(it.input)).fileName();
	}

	QString StateText(const Item &it) const
	{
		switch (it.state) {
		case State::Waiting:
			return T("Waiting");
		case State::Running:
			return T("Encoding") + (it.progress.fps > 0 ? QString(" %1 fps").arg(it.progress.fps, 0, 'f', 0) : QString());
		case State::Done:
			return T("Done");
		case State::Failed:
			return T("Error") + ": " + T(it.error.c_str());
		case State::Cancelled:
			return T("Cancelled");
		case State::Skipped:
			return T("Skipped: the file exists");
		}
		return QString();
	}

	static QColor StateColor(State s)
	{
		switch (s) {
		case State::Running:
			return QColor("#f28c1e");
		case State::Done:
			return QColor("#3fb950");
		case State::Failed:
			return QColor("#ff6b5a");
		case State::Cancelled:
		case State::Skipped:
			return QColor("#8a8f97");
		default:
			return QColor("#d8dade");
		}
	}

	QString RangeText(const Item &it) const
	{
		const double fps = it.info.Fps() > 0 ? it.info.Fps() : 25.0;
		if (it.inFrame <= 0 && it.outFrame < 0)
			return T("whole file");
		return QString::fromStdString(Timecode(it.inFrame, fps)) + "\n" +
		       (it.outFrame < 0 ? T("to the end") : QString::fromStdString(Timecode(it.outFrame, fps)));
	}

	QString LengthText(const Item &it) const
	{
		if (!it.info.ok)
			return QString();
		const double fps = it.info.Fps() > 0 ? it.info.Fps() : 25.0;
		const int64_t total = std::max<int64_t>(1, it.info.frames);
		const int64_t out = it.outFrame < 0 ? total - 1 : std::min(it.outFrame, total - 1);
		const int64_t len = std::max<int64_t>(1, out - it.inFrame + 1);
		const QString range = QString::fromStdString(Timecode(len, fps));
		if (len == total)
			return range;
		return range + "\n" + T("of") + " " + QString::fromStdString(Timecode(total, fps));
	}

	/* the table from the queue (rows rebuilt when files come or go, cells otherwise) */
	void Refresh(bool force = false)
	{
		const std::vector<Item> items = queue_.Snapshot();
		std::vector<int> ids;
		for (const Item &it : items)
			ids.push_back(it.id);
		if (ids != rowIds_ || force) {
			const std::vector<int> keep = SelectedIds();
			table_->setRowCount((int)items.size());
			rowIds_ = ids;
			for (int r = 0; r < (int)items.size(); r++) {
				for (int c = 0; c < ColProgress; c++)
					if (!table_->item(r, c))
						table_->setItem(r, c, new QTableWidgetItem());
				if (!qobject_cast<QProgressBar *>(table_->cellWidget(r, ColProgress))) {
					auto *bar = new QProgressBar(table_);
					bar->setRange(0, 1000);
					table_->setCellWidget(r, ColProgress, bar);
				}
			}
			table_->blockSignals(true);
			for (int r = 0; r < (int)ids.size(); r++)
				if (std::find(keep.begin(), keep.end(), ids[(size_t)r]) != keep.end())
					table_->selectRow(r);
			table_->blockSignals(false);
		}
		for (int r = 0; r < (int)items.size(); r++) {
			const Item &it = items[(size_t)r];
			QString name = Name(it);
			/* long names without spaces wrap after _ . - (never cut) */
			for (const char *sep : {"_", ".", "-"})
				name.replace(QLatin1String(sep), QLatin1String(sep) + QChar(0x200B));
			QString tip = QString::fromStdString(it.input);
			if (!it.tag.empty()) {
				const QJsonObject tag = QJsonDocument::fromJson(QByteArray::fromStdString(it.tag)).object();
				name += "\n" + T("for MyOBS clip") + " «" + tag["name"].toString() + "»";
			}
			if (!it.output.empty())
				tip += "\n→ " + QString::fromStdString(it.output);
			if (!it.result.encoder.empty())
				tip += "\n" + QString::fromStdString(it.result.encoder);
			SetCell(r, ColFile, name, tip);
			SetCell(r, ColLength, LengthText(it), QString());
			std::vector<std::string> why;
			const bool working = it.info.ok && IsWorkingCodec(it.info, &why);
			QString src = QString::fromStdString(VideoSummary(it.info));
			if (!AudioSummary(it.info).empty())
				src += "\n" + QString::fromStdString(AudioSummary(it.info));
			QString srcTip = working ? T("Already in the working codec") : QString();
			for (const std::string &w : why)
				srcTip += (srcTip.isEmpty() ? QString() : "\n") + QString::fromStdString(w);
			SetCell(r, ColSource, src, srcTip);
			SetCell(r, ColRange, RangeText(it), QString());
			SetCell(r, ColStatus, StateText(it), it.state == State::Failed ? T(it.error.c_str()) : QString(), StateColor(it.state));
			if (auto *bar = qobject_cast<QProgressBar *>(table_->cellWidget(r, ColProgress))) {
				const int v = (int)std::lround(std::clamp(it.progress.fraction, 0.0, 1.0) * 1000);
				if (bar->value() != v)
					bar->setValue(v);
				const QString f = QString("%1 %").arg(v / 10);
				if (bar->format() != f)
					bar->setFormat(f);
			}
		}
		/* buttons and the time left */
		const bool running = queue_.Running() || queue_.Busy();
		const bool waiting = std::any_of(items.begin(), items.end(), [](const Item &i) { return i.state == State::Waiting; });
		start_->setEnabled(!running && waiting);
		stop_->setEnabled(running);
		cancel_->setEnabled(!SelectedIds().empty());
		remove_->setEnabled(!SelectedIds().empty());
		const double left = queue_.SecondsLeft();
		if (running && left >= 0)
			eta_->setText(T("Time left") + ": " + QTime(0, 0).addSecs((int)std::lround(left)).toString("HH:mm:ss"));
		else if (running)
			eta_->setText(T("Time left") + ": …");
		else
			eta_->setText(QString::number(items.size()) + " " + T("files in the queue"));
	}

	void SetCell(int r, int c, const QString &text, const QString &tip, const QColor &color = QColor("#d8dade"))
	{
		QTableWidgetItem *i = table_->item(r, c);
		if (!i)
			return;
		if (i->text() != text)
			i->setText(text);
		if (i->toolTip() != tip)
			i->setToolTip(tip);
		if (i->foreground().color() != color)
			i->setForeground(color);
	}

	std::vector<int> SelectedIds() const
	{
		std::vector<int> ids;
		for (const QModelIndex &i : table_->selectionModel()->selectedRows())
			if (i.row() >= 0 && i.row() < (int)rowIds_.size())
				ids.push_back(rowIds_[(size_t)i.row()]);
		return ids;
	}

	void SelectionChanged()
	{
		const auto ids = SelectedIds();
		if (ids.empty())
			return;
		const int id = ids.front();
		if (id == shownId_)
			return;
		bool found = false;
		const Item it = queue_.Get(id, &found);
		if (!found || !it.info.ok)
			return;
		shownId_ = id;
		player_->Load(QString::fromStdString(it.input), std::max<int64_t>(1, it.info.frames), it.info.Fps(), it.inFrame, it.outFrame);
		Refresh();
	}

	void RowMenu(const QPoint &at)
	{
		const auto ids = SelectedIds();
		if (ids.empty())
			return;
		QMenu menu(this);
		const int row = table_->currentRow();
		/* the same reordering as dragging a row, for one file at a time */
		QAction *up = menu.addAction(T("Higher in the queue"));
		up->setEnabled(ids.size() == 1 && row > 0);
		QAction *down = menu.addAction(T("Lower in the queue"));
		down->setEnabled(ids.size() == 1 && row >= 0 && row < table_->rowCount() - 1);
		menu.addSeparator();
		QAction *again = menu.addAction(T("Encode again"));
		QAction *folder = menu.addAction(T("Show the result in its folder"));
		QAction *remove = menu.addAction(T("Remove"));
		QAction *chosen = menu.exec(table_->viewport()->mapToGlobal(at));
		if (chosen == up || chosen == down) {
			MoveRow(row, row + (chosen == up ? -1 : 1));
			return;
		}
		for (int id : ids) {
			const Item it = queue_.Get(id);
			if (chosen == again)
				queue_.Retry(id);
			else if (chosen == remove)
				queue_.Remove(id);
			else if (chosen == folder && !it.output.empty())
				QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(QString::fromStdString(it.output)).absolutePath()));
		}
		Refresh();
	}

	void Finished(const Item &it)
	{
		const QString name = Name(it);
		switch (it.state) {
		case State::Done: {
			const Result &r = it.result;
			Log(name + " → " + QFileInfo(QString::fromStdString(it.output)).fileName() + ": " + T("done") +
			    QString(" (%1, %2 %3, %4\u00D7%5 %6 fps%7%8)")
				    .arg(QString::fromStdString(r.encoder))
				    .arg(r.frames)
				    .arg(T("frames"))
				    .arg(r.width)
				    .arg(r.height)
				    .arg(RateName(r.fpsNum, r.fpsDen))
				    .arg(r.deinterlaced ? ", " + T("deinterlaced") : QString())
				    .arg(r.gainDb != 0.0 ? QString(", %1 LUFS %2 %3 dB").arg(r.loudnessIn, 0, 'f', 1).arg(T("gain")).arg(r.gainDb, 0, 'f', 1)
							 : QString()));
			for (const std::string &n : r.notes) /* the same note once (an encoder missing on this computer) */
				if (notesSaid_.insert(n).second)
					Log("   " + T(n.c_str()));
			if (!it.tag.empty()) { /* MyOBS asked for it: it offers to swap the clip's source */
				const QJsonObject tag = QJsonDocument::fromJson(QByteArray::fromStdString(it.tag)).object();
				myobs::enclink::Done d;
				d.clip = tag["clip"].toString();
				d.name = tag["name"].toString();
				d.source = QString::fromStdString(it.input);
				d.output = QString::fromStdString(it.output);
				d.segStart = r.segStart;
				d.segEnd = r.segEnd;
				d.fpsNum = r.fpsNum;
				d.fpsDen = r.fpsDen;
				d.frames = r.frames;
				if (myobs::enclink::WriteDone(d))
					Log("   " + T("MyOBS gets the new file for clip") + " «" + d.name + "»");
			}
			break;
		}
		case State::Failed:
			Log(name + ": " + T("error") + " — " + T(it.error.c_str()));
			break;
		case State::Cancelled:
			Log(name + ": " + T("cancelled, nothing written"));
			break;
		case State::Skipped:
			Log(name + ": " + T("skipped, the file exists") + " — " + QString::fromStdString(it.output));
			break;
		default:
			break;
		}
		Refresh();
		if (!queue_.Running() && !queue_.Busy())
			SetLowPriority(false);
	}

	Queue queue_;
	QLabel *banner_, *title_, *langLabel_, *lPreset_, *lEncoderNow_, *encoderNow_, *lSize_, *lRate_, *lDeint_, *lLoud_, *lSound_,
		*lFamily_, *lGpu_, *lFolder_, *lExisting_, *lPattern_, *patternHelp_, *queueTitle_, *playerTitle_, *logTitle_, *dropHint_,
		*eta_, *subtitle_;
	QComboBox *lang_, *preset_, *size_, *rate_, *deint_, *loud_, *sound_, *family_, *gpu_, *folder_, *existing_;
	QComboBox *quality_ = nullptr, *codec_ = nullptr, *prores_ = nullptr;
	QSpinBox *kbps_ = nullptr;
	QCheckBox *alpha_ = nullptr;
	QLabel *lQuality_ = nullptr, *qualityNow_ = nullptr, *lCodec_ = nullptr, *lProres_ = nullptr;
	/* the bit rate the chosen quality gives at the chosen size (as the source: shown for 1080) */
	void UpdateQualityNow()
	{
		if (!qualityNow_ || !quality_ || !codec_)
			return;
		const int codec = codec_->currentData().toInt(), level = quality_->currentData().toInt();
		const int profile = prores_->currentData().toInt();
		/* what applies to which codec: ProRes has its profile, the alpha only where it can be kept */
		lProres_->setVisible(codec == 2);
		prores_->setVisible(codec == 2);
		alpha_->setEnabled(codec == 0 || (codec == 2 && profile >= 4));
		kbps_->setVisible(level < 0);
		kbps_->setEnabled(codec != 2);
		const QSize s = size_->currentData().toSize();
		const int w = s.width() > 0 ? s.width() : 1920, h = s.height() > 0 ? s.height() : 1080;
		QString t;
		if (codec == 2) {
			t = T("ProRes %1: its rate follows the picture; the quality level makes it finer or lighter, «Own bit rate» = the profile's own rate.")
				    .arg(ProResProfileName(profile));
		} else {
			const int kbps = level < 0 ? kbps_->value() * 1000 : QualityKbps(level, w, h);
			t = T("H.264 for %1×%2: %3 Mbit/s").arg(w).arg(h).arg(kbps / 1000.0, 0, 'f', kbps % 1000 ? 1 : 0) +
			    (s.width() > 0 || level < 0 ? QString() : " (" + T("the size as the source: by its size") + ")");
			if (codec == 0)
				t += "\n" + (alpha_->isChecked() ? T("Files with an alpha channel (graphics) go to ProRes 4444 with their alpha, in a .mov.")
								  : T("Alpha off: files with alpha go to H.264 without transparency."));
		}
		if (qualityNow_->text() != t)
			qualityNow_->setText(t);
	}
	QLineEdit *ownFolder_, *pattern_;
	QPushButton *browse_, *add_, *remove_, *start_, *stop_, *cancel_;
	QueueTable *table_;
	Player *player_;
	QPlainTextEdit *log_;
	QTimer refresh_, status_;
	std::vector<int> rowIds_;
	std::set<std::string> notesSaid_;
	int shownId_ = 0;
	bool loading_ = false, low_ = false, myobsRunning_ = false, demo_ = false;
	myobs::enclink::Status demoStatus_;
	QSize project_;
	QPoint projectRate_;
	QString encoderTitle_;
	bool encoderChecking_ = false;
	int encoderGeneration_ = 0;
};

} // namespace encui
