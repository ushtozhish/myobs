/* «Файл»: Новый проект…, Открыть проект…, Недавние проекты, Сохранить, Сохранить как…
 *
 * A project opens by restarting the program: the engine takes the project's format (16:9 or
 * 9:16, size, frame rate) and sample rate only at start. The open project is saved first
 * (it is autosaved anyway, project.hpp). */
#pragma once

#include "i18n.hpp"

#include "project.hpp"
#include "settings.hpp"

#include <QButtonGroup>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QCheckBox>
#include <QVBoxLayout>

#include <functional>

namespace projui {

inline QString Filter()
{
	return TR("Project", "MyOBS projects (*.myobs)");
}

/* ---- «Новый проект» ---- */

class NewProjectDialog : public QDialog {
public:
	explicit NewProjectDialog(QWidget *parent) : QDialog(parent)
	{
		setWindowTitle(TR("Project", "New project — MyOBS"));
		setObjectName("settingsDialog");
		setStyleSheet(QString(appsettings::kDialogStyle) + "QDialog#settingsDialog QRadioButton { color: #d8dade; }");
		auto *root = new QVBoxLayout(this);
		auto *f = appsettings::Form(nullptr);
		root->addLayout(f);

		name_ = new QLineEdit(this);
		name_->setPlaceholderText(TR("Project", "For example: Concert 12 December"));
		f->addRow(TR("Project", "Name"), name_);

		auto *folderHost = new QWidget(this);
		auto *fl = new QHBoxLayout(folderHost);
		fl->setContentsMargins(0, 0, 0, 0);
		const QString lastFolder = proj::Store().Path().isEmpty() ? proj::DefaultFolder()
									  : QFileInfo(proj::Store().Path()).absolutePath();
		folder_ = new QLineEdit(QDir::toNativeSeparators(lastFolder), folderHost);
		auto *browse = new QPushButton(TR("Project", "Choose…"), folderHost);
		browse->setAutoDefault(false);
		connect(browse, &QPushButton::clicked, this, [this]() {
			const QString dir = QFileDialog::getExistingDirectory(this, TR("Project", "Project folder"), folder_->text());
			if (!dir.isEmpty())
				folder_->setText(QDir::toNativeSeparators(dir));
		});
		fl->addWidget(folder_, 1);
		fl->addWidget(browse);
		f->addRow(TR("Project", "Folder"), folderHost);

		auto *orientHost = new QWidget(this);
		auto *ol = new QHBoxLayout(orientHost);
		ol->setContentsMargins(0, 0, 0, 0);
		horizontal_ = new QRadioButton(TR("Project", "16:9 — landscape"), orientHost);
		vertical_ = new QRadioButton(TR("Project", "9:16 — portrait (Reels, Shorts, TikTok)"), orientHost);
		auto *group = new QButtonGroup(this);
		group->addButton(horizontal_);
		group->addButton(vertical_);
		auto *ov = new QVBoxLayout();
		ov->setContentsMargins(0, 0, 0, 0);
		ov->addWidget(horizontal_);
		ov->addWidget(vertical_);
		ol->addLayout(ov);
		ol->addStretch(1);
		f->addRow(TR("Project", "Format"), orientHost);

		format_ = new QComboBox(this);
		appsettings::Narrow(format_);
		f->addRow(TR("Project", "Size and frame rate"), format_);

		copy_ = new QCheckBox(TR("Project", "Take the inputs, sound and settings from the current project"), this);
		f->addRow(copy_);
		f->addRow(appsettings::Note(TR("Project", "The project opens at once: the program restarts in the new format. The current project is saved."),
					    this));

		const appcfg::VideoFormat now = appcfg::LoadVideo();
		const bool vertical = now.height > now.width;
		(vertical ? vertical_ : horizontal_)->setChecked(true);
		FillFormats(now);
		connect(horizontal_, &QRadioButton::toggled, this, [this]() { FillFormats(Chosen()); });

		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
		bb->button(QDialogButtonBox::Ok)->setText(TR("Project", "Create"));
		bb->button(QDialogButtonBox::Cancel)->setText(TR("Project", "Cancel"));
		connect(bb, &QDialogButtonBox::accepted, this, [this]() {
			if (name_->text().trimmed().isEmpty()) {
				name_->setFocus();
				name_->setPlaceholderText(TR("Project", "Enter the project name"));
				return;
			}
			accept();
		});
		connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
		root->addWidget(bb);
		resize(620, 360);
	}

	QString Name() const { return name_->text().trimmed(); }
	QString Folder() const { return QDir::fromNativeSeparators(folder_->text().trimmed()); }
	bool CopyCurrent() const { return copy_->isChecked(); }

	appcfg::VideoFormat Chosen() const
	{
		appcfg::VideoFormat v;
		const int p = format_->currentData().toInt();
		if (p < 0 || p >= (int)appsettings::FormatPresets().size())
			return appcfg::LoadVideo();
		const appsettings::FormatPreset &fp = appsettings::FormatPresets()[(size_t)p];
		const bool vertical = vertical_->isChecked();
		v.width = vertical ? fp.h : fp.w;
		v.height = vertical ? fp.w : fp.h;
		v.fpsNum = fp.num;
		v.fpsDen = fp.den;
		return v;
	}

private:
	/* the settings' presets; for 9:16 the same sizes stood up */
	void FillFormats(const appcfg::VideoFormat &keep)
	{
		const bool vertical = vertical_->isChecked();
		format_->clear();
		int select = -1, fallback = -1;
		for (size_t i = 0; i < appsettings::FormatPresets().size(); i++) {
			const appsettings::FormatPreset &p = appsettings::FormatPresets()[i];
			const uint32_t w = vertical ? p.h : p.w, h = vertical ? p.w : p.h;
			const QString title = vertical ? TR("Project", "%1×%2  %3 fps").arg(w).arg(h).arg(appsettings::FpsText(p.num, p.den))
						       : TR("Settings", p.title);
			format_->addItem(title, (int)i);
			const bool sameSize = std::max(w, h) == std::max(keep.width, keep.height) &&
					      std::min(w, h) == std::min(keep.width, keep.height);
			if (sameSize && (uint64_t)p.num * keep.fpsDen == (uint64_t)keep.fpsNum * p.den)
				select = format_->count() - 1;
			if (p.w == 1920 && p.num == 50 && p.den == 1)
				fallback = format_->count() - 1;
		}
		format_->setCurrentIndex(select >= 0 ? select : std::max(0, fallback));
	}

	QLineEdit *name_ = nullptr, *folder_ = nullptr;
	QRadioButton *horizontal_ = nullptr, *vertical_ = nullptr;
	QComboBox *format_ = nullptr;
	QCheckBox *copy_ = nullptr;
};

/* ---- the menu ---- */

class FileMenu : public QObject {
public:
	/* `file`: the «Файл» menu; the project items go on top of it */
	FileMenu(QWidget *window, QMenu *file, appsettings::Hooks hooks)
		: QObject(window), window_(window), hooks_(std::move(hooks))
	{
		QAction *first = file->actions().isEmpty() ? nullptr : file->actions().first();
		auto add = [&](const QString &text) {
			auto *a = new QAction(text, file);
			file->insertAction(first, a);
			return a;
		};
		connect(add(TR("Project", "New project…")), &QAction::triggered, this, [this]() { New(); });
		connect(add(TR("Project", "Open project…")), &QAction::triggered, this, [this]() { Open(); });
		recent_ = new QMenu(TR("Project", "Recent projects"), file);
		file->insertMenu(first, recent_);
		connect(recent_, &QMenu::aboutToShow, this, [this]() { FillRecent(); });
		QAction *save = add(TR("Project", "Save project"));
		save->setShortcut(QKeySequence::Save);
		save->setShortcutContext(Qt::WindowShortcut);
		window->addAction(save);
		connect(save, &QAction::triggered, this, [this]() { Save(); });
		connect(add(TR("Project", "Save project as…")), &QAction::triggered, this, [this]() { SaveAs(); });
		connect(add(TR("Project", "Show the project file")), &QAction::triggered, this, []() {
			QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(proj::Store().Path()).absolutePath()));
		});
		file->insertSeparator(first);
	}

	/* a project file from anywhere (menu, recent list) */
	void OpenPath(const QString &path)
	{
		if (QDir::fromNativeSeparators(path) == proj::Store().Path()) {
			QMessageBox::information(window_, TR("Project", "Open project"), TR("Project", "This project is already open."));
			return;
		}
		myobs::ProjectData data;
		QString err;
		if (!proj::Model::Read(path, data, &err)) {
			QMessageBox::warning(window_, TR("Project", "Open project"),
					     TR("Project", "Project «%1» does not open: %2.").arg(QDir::toNativeSeparators(path), err));
			return;
		}
		SwitchTo(path);
	}

	void New()
	{
		NewProjectDialog d(window_);
		if (d.exec() != QDialog::Accepted)
			return;
		myobs::ProjectData data;
		if (d.CopyCurrent()) {
			proj::Store().Save();
			data = proj::Store().Data();
		}
		const appcfg::VideoFormat v = d.Chosen();
		data.Set("video/width", std::to_string(v.width));
		data.Set("video/height", std::to_string(v.height));
		data.Set("video/fpsNum", std::to_string(v.fpsNum));
		data.Set("video/fpsDen", std::to_string(v.fpsDen));
		data.Set("video/fps", std::to_string((uint32_t)(v.Fps() + 0.5)));
		const QString path = proj::FreePath(d.Folder(), d.Name());
		QString err;
		if (!proj::Model::Write(path, data, &err)) {
			QMessageBox::warning(window_, TR("Project", "New project"),
					     TR("Project", "Could not create «%1»: %2.").arg(QDir::toNativeSeparators(path), err));
			return;
		}
		SwitchTo(path);
	}

	void Open()
	{
		const QString dir = proj::Store().Path().isEmpty() ? proj::DefaultFolder()
								   : QFileInfo(proj::Store().Path()).absolutePath();
		const QString path = QFileDialog::getOpenFileName(window_, TR("Project", "Open project"), dir, Filter());
		if (!path.isEmpty())
			OpenPath(path);
	}

	void Save()
	{
		if (!proj::Store().Save())
			QMessageBox::warning(window_, TR("Project", "Save project"),
					     TR("Project", "The project was not saved: ") + proj::Store().LastError() +
						     TR("Project", "\nSave it to another place: File → Save project as…"));
	}

	void SaveAs()
	{
		const QString path = QFileDialog::getSaveFileName(window_, TR("Project", "Save project as"), proj::Store().Path(), Filter());
		if (path.isEmpty())
			return;
		const QString file = path.endsWith(".myobs", Qt::CaseInsensitive) ? path : path + ".myobs";
		if (!proj::Store().SaveAs(file))
			QMessageBox::warning(window_, TR("Project", "Save project as"), TR("Project", "The project was not saved: ") + proj::Store().LastError());
	}

private:
	void FillRecent()
	{
		recent_->clear();
		const QStringList list = proj::Model::Recent();
		for (const QString &p : list) {
			QAction *a = recent_->addAction(QFileInfo(p).completeBaseName() + "   —   " + QDir::toNativeSeparators(p));
			if (p == proj::Store().Path()) {
				a->setEnabled(false);
				continue;
			}
			connect(a, &QAction::triggered, this, [this, p]() { OpenPath(p); });
		}
		if (list.isEmpty())
			recent_->addAction(TR("Project", "(empty)"))->setEnabled(false);
	}

	void SwitchTo(const QString &path)
	{
		const bool rec = hooks_.recording && hooks_.recording();
		const bool live = hooks_.streaming && hooks_.streaming();
		if (rec || live) {
			const QString what = rec && live ? TR("Project", "Recording and streaming are running") : rec ? TR("Project", "Recording is running") : TR("Project", "Streaming is running");
			const auto answer = QMessageBox::question(window_, TR("Project", "Open project"),
								  what + TR("Project", ". Stop and open another project?\nMyOBS restarts with the new project."),
								  QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
			if (answer != QMessageBox::Yes)
				return;
		}
		proj::Store().Save();
		/* the next start opens it */
		QSettings().setValue("project/last", QDir::fromNativeSeparators(path));
		if (hooks_.restart)
			hooks_.restart();
	}

	QWidget *window_;
	appsettings::Hooks hooks_;
	QMenu *recent_ = nullptr;
};

} // namespace projui
