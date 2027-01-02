// The «3D студия» controls beside its tile (the tile is two cards wide): the camera's angles and speed,
// the template and straight / angled screens; under «Settings ▸» (the tile grows down, and folds back) what is
// on the background, each screen, the presenter and the desk - picked from the inputs right here (the same
// layers as in «Слои») - and the background's and the reflections' settings.
#pragma once

#include "blank.hpp"
#include "commands.hpp"
#include "hotkeys.hpp"
#include "i18n.hpp"
#include "studio.hpp"
#include "studio_editor.hpp"
#include "studio_tune.hpp"
#include "studio_import.hpp"
#include "switcher.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QMenu>
#include <QFileDialog>
#include <QMessageBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <functional>
#include <vector>

namespace studioui {

class StudioPanel : public QWidget {
public:
	std::function<void()> onSettings; /* the input's settings changed (template, straight): save, rebuild the tile */
	std::function<void()> onSave;     /* the studio editor changed settings: save only */

	/* full: the «Layers» window (every background and reflection setting); otherwise the tile's short set */
	StudioPanel(myobs::Switcher *sw, int input, QWidget *parent, bool full = false) : QWidget(parent), sw_(sw), input_(input)
	{
		setObjectName("studioPanel");
		obs_source_t *src = sw_->InputSource(input_);
		tmpl_ = src ? myobs::StudioTemplateOf(src) : -1;
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(3);

		/* the camera: the wide shot, each screen, the presenter */
		auto *angles = new QGridLayout();
		angles->setSpacing(3);
		const int n = myobs::StudioAngleCount(tmpl_);
		for (int a = 0; a < n; a++) {
			auto *b = new QPushButton(Short(a), this);
			b->setObjectName(QString("studioTileAngle%1").arg(a));
			b->setCheckable(true);
			b->setToolTip(TR("Layers", "The camera flies here (command: studio <input> %1 [cut|fast|medium|slow]). Right click: a hot key").arg(a));
			b->setContextMenuPolicy(Qt::CustomContextMenu);
			connect(b, &QPushButton::customContextMenuRequested, this, [this, a, b](const QPoint &pos) {
				QMenu m(this);
				const QString line = AngleLine(a);
				const QKeySequence now = hotkeys::KeyOf(line);
				QAction *set = m.addAction(now.isEmpty() ? TR("Layers", "Hot key…") : TR("Layers", "Hot key (%1)…").arg(hotkeys::KeyText(now)));
				QAction *clear = now.isEmpty() ? nullptr : m.addAction(TR("Layers", "Remove the hot key"));
				QAction *got = m.exec(b->mapToGlobal(pos));
				if (got == set)
					AskKey(a);
				else if (got && got == clear)
					hotkeys::Bind(QKeySequence(), line);
				ShowKeys();
			});
			connect(b, &QPushButton::clicked, this, [this, a]() {
				static const char *speeds[4] = {"cut", "fast", "medium", "slow"};
				myobs::Commands().Run("studio", {input_ + 1, a, speeds[std::clamp(speed_->currentIndex(), 0, 3)]});
				Refresh();
			});
			angles->addWidget(b, a / 3, a % 3);
			angleBtns_.push_back(b);
		}
		v->addLayout(angles);

		/* speed, straight screens */
		auto *row = new QHBoxLayout();
		row->setSpacing(4);
		speed_ = new QComboBox(this);
		speed_->setObjectName("studioTileSpeed");
		speed_->addItem(TR("Inputs", "Cut"));
		speed_->addItem(TR("Inputs", "Fast"));
		speed_->addItem(TR("Inputs", "Medium"));
		speed_->addItem(TR("Inputs", "Slow"));
		speed_->setCurrentIndex(std::clamp(QSettings().value("studio/speed", 2).toInt(), 0, 3));
		speed_->setToolTip(TR("Layers", "How the camera flies to the chosen angle (as vMix's C / F / M / S)"));
		connect(speed_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [](int i) { QSettings().setValue("studio/speed", i); });
		row->addWidget(speed_, 1);
		flat_ = new QCheckBox(TR("Layers", "Straight"), this);
		flat_->setObjectName("studioTileFlat");
		flat_->setToolTip(TR("Layers", "Straight screens facing the camera (a split screen for a call); off - turned in perspective"));
		connect(flat_, &QCheckBox::toggled, this, [this](bool on) { SetSetting([on](obs_data_t *d) { obs_data_set_bool(d, "studio_flat", on); }); });
		row->addWidget(flat_);
		v->addLayout(row);

		/* the template */
		tmplBox_ = new QComboBox(this);
		tmplBox_->setObjectName("studioTileTemplate");
		for (int t = 0; t < myobs::StudioTemplateCount(); t++)
			tmplBox_->addItem(i18n::TrCore(QString::fromUtf8(myobs::StudioTemplateName(t))), QString::fromUtf8(myobs::StudioTemplateId(t)));
		tmplBox_->setCurrentIndex(std::max(0, tmpl_));
		tmplBox_->setToolTip(TR("Layers", "The set: how many screens and where"));
		connect(tmplBox_, QOverload<int>::of(&QComboBox::activated), this, [this](int i) {
			const QByteArray id = tmplBox_->itemData(i).toString().toUtf8();
			SetSetting([id](obs_data_t *d) { obs_data_set_string(d, "studio", id.constData()); });
		});
		v->addWidget(tmplBox_);

		/* the rest folds away on the tile (the angles and the template stay): «Settings ▸»; open in «Layers» */
		auto *more = new QWidget(this);
		more->setObjectName("studioTileMore");
		auto *mv = new QVBoxLayout(more);
		mv->setContentsMargins(0, 0, 0, 0);
		mv->setSpacing(3);
		if (!full) {
			auto *fold = new QPushButton(this);
			fold->setObjectName("studioTileFold");
			fold->setCheckable(true);
			fold->setStyleSheet("QPushButton { text-align: left; padding: 3px 8px; } QPushButton:checked { background: #3a2a18; border: 1px solid #f28c1e; }");
			const bool open = QSettings().value("studio/panelOpen", false).toBool();
			fold->setChecked(open);
			more->setVisible(open);
			auto label = [fold](bool on) { fold->setText(on ? TR("Layers", "Settings ▾") : TR("Layers", "Settings ▸")); };
			label(open);
			fold->setToolTip(TR("Layers", "The background, the screens, the presenter, the desk and the reflections of this studio"));
			connect(fold, &QPushButton::toggled, this, [more, label](bool on) {
				label(on);
				more->setVisible(on);
				QSettings().setValue("studio/panelOpen", on);
			});
			v->addWidget(fold);
		}
		v->addWidget(more);
		auto *edit = new QPushButton(TR("Layers", "Set up the studio…"), this);
		edit->setObjectName("studioTileEdit");
		edit->setToolTip(TR("Layers", "Where each angle's camera ends, where the screens and the presenter stand, the reflections - on the live picture"));
		connect(edit, &QPushButton::clicked, this, [this]() {
			auto *dlg = new StudioEditor(sw_, input_, window());
			dlg->setAttribute(Qt::WA_DeleteOnClose);
			dlg->onChanged = [this]() {
				if (onSave)
					onSave();
			};
			dlg->show();
		});
		mv->addWidget(edit);
		auto *add = new QPushButton(TR("Layers", "Add a studio…"), this);
		add->setObjectName("studioTileAdd");
		add->setToolTip(TR("Layers", "A studio of your own from pictures: a folder with Background (the studio) and Desk (the desk alone on "
					    "transparency, the same size) - or a folder of such folders. The black screens in the background "
					    "and the desk's top are found by themselves; the studio joins the list of templates"));
		connect(add, &QPushButton::clicked, this, [this]() { AddStudio(); });
		mv->addWidget(add);

		/* what is where: the background (a built-in look or an input), the screens, the presenter */
		auto *g = new QGridLayout();
		g->setHorizontalSpacing(4);
		g->setVerticalSpacing(2);
		int r = 0;
		std::vector<int> slotList{myobs::kStudioBgSlot};
		for (int k = 0; k < myobs::StudioScreens(tmpl_); k++)
			slotList.push_back(myobs::kStudioScreenSlot + k);
		slotList.push_back(myobs::kStudioPresenterSlot);
		slotList.push_back(myobs::kStudioDeskSlot);
		for (int slot : slotList) {
			auto *l = new QLabel(i18n::TrCore(QString::fromStdString(myobs::StudioSlotRole(tmpl_, slot))), this);
			l->setObjectName("hint");
			auto *c = new QComboBox(this);
			c->setObjectName(QString("studioTileSlot%1").arg(slot + 1));
			c->setMinimumWidth(60);
			c->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
			connect(c, QOverload<int>::of(&QComboBox::activated), this, [this, c, slot](int i) { Pick(slot, c->itemData(i).toString()); });
			g->addWidget(l, r, 0);
			g->addWidget(c, r, 1);
			slotBoxes_.push_back({slot, c});
			r++;
		}
		g->setColumnStretch(1, 1);
		mv->addLayout(g);
		/* the reflections and the background's brightness right here; all of them in «Layers» */
		if (src) {
			auto *tune = new StudioTune(src, full, this, myobs::StudioIsPhotoSet(tmpl_));
			tune->onChanged = [this]() {
				if (onSave)
					onSave();
			};
			mv->addWidget(tune);
		}
		v->addStretch(1);
		Fill();
		timer_ = new QTimer(this);
		timer_->setInterval(400);
		connect(timer_, &QTimer::timeout, this, [this]() { Refresh(); });
		timer_->start();
	}

private:
	myobs::Switcher *sw_;
	int input_;
	int tmpl_ = -1;
	std::vector<QPushButton *> angleBtns_;
	QComboBox *speed_ = nullptr, *tmplBox_ = nullptr;
	QCheckBox *flat_ = nullptr;
	std::vector<std::pair<int, QComboBox *>> slotBoxes_;
	QTimer *timer_ = nullptr;
	QString filledFor_;

	/* the command line of an angle: «studio <input> wide|1..4|presenter» (the speed: the panel's, when pressed) */
	QString AngleLine(int a) const
	{
		const int n = myobs::StudioScreens(tmpl_);
		const QString word = a == 0 ? QString("wide") : a <= n ? QString::number(a) : QString("presenter");
		return QString("studio %1 %2").arg(input_ + 1).arg(word);
	}
	/* the buttons show their keys (a second line) */
	void ShowKeys()
	{
		for (int a = 0; a < (int)angleBtns_.size(); a++) {
			const QKeySequence k = hotkeys::KeyOf(AngleLine(a));
			const QString t = k.isEmpty() ? Short(a) : Short(a) + "\n" + hotkeys::KeyText(k);
			if (angleBtns_[a]->text() != t)
				angleBtns_[a]->setText(t);
		}
	}
	/* press the key for an angle */
	void AskKey(int a)
	{
		QDialog d(this);
		d.setWindowTitle(TR("Layers", "Hot key: %1").arg(Short(a)));
		auto *v = new QVBoxLayout(&d);
		auto *hint = new QLabel(TR("Layers", "Click the button, then press the key (with Ctrl / Shift / Alt if you like). A key used by another command moves here."), &d);
		hint->setWordWrap(true);
		v->addWidget(hint);
		auto *cap = new hotkeys::KeyCapture(&d);
		cap->SetKey(hotkeys::KeyOf(AngleLine(a)));
		v->addWidget(cap);
		auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
		connect(box, &QDialogButtonBox::accepted, &d, &QDialog::accept);
		connect(box, &QDialogButtonBox::rejected, &d, &QDialog::reject);
		v->addWidget(box);
		cap->setChecked(true);
		if (d.exec() == QDialog::Accepted)
			hotkeys::Bind(cap->Key(), AngleLine(a));
	}

	QString Short(int a) const
	{
		const int n = myobs::StudioScreens(tmpl_);
		if (a == 0)
			return TR("Layers", "Wide");
		if (a <= n)
			return TR("Layers", "Screen %1").arg(a);
		return TR("Layers", "Presenter");
	}

	template <typename F> void SetSetting(F f)
	{
		obs_source_t *src = sw_->InputSource(input_);
		if (!src)
			return;
		obs_data_t *d = obs_data_create();
		f(d);
		obs_source_update(src, d);
		obs_data_release(d);
		if (onSettings)
			onSettings();
	}

	/* «Add a studio…»: a folder of pictures becomes a template, and this studio takes it */
	void AddStudio()
	{
		const QString dir = QFileDialog::getExistingDirectory(this, TR("Layers", "The folder of the studio (Background + Desk) or of several studios"));
		if (dir.isEmpty())
			return;
		QStringList why;
		const QStringList ids = ImportStudioSets(dir, why);
		if (ids.isEmpty()) {
			QMessageBox::warning(this, TR("Layers", "Add a studio"),
					     TR("Layers", "No studio added. A studio is a folder with a Background picture and a Desk picture.") +
						     (why.isEmpty() ? QString() : "\n\n" + why.join("\n")));
			return;
		}
		const QByteArray id = ids.first().toUtf8();
		SetSetting([id](obs_data_t *d) { obs_data_set_string(d, "studio", id.constData()); });
		if (ids.size() > 1 || !why.isEmpty())
			QMessageBox::information(this, TR("Layers", "Add a studio"),
						 TR("Layers", "Studios added: %1. They are in the list of templates.").arg(ids.size()) +
							 (why.isEmpty() ? QString() : "\n\n" + why.join("\n")));
	}

	/* a choice: "look:N" a built-in background, a number an input, "" empty */
	void Pick(int slot, const QString &what)
	{
		if (what.startsWith("look:")) {
			const int look = what.mid(5).toInt();
			myobs::Commands().Run("layer", {input_ + 1, slot + 1, "clear"});
			SetSetting([look](obs_data_t *d) { obs_data_set_int(d, "studio_look", look); });
		} else if (what.isEmpty()) {
			myobs::Commands().Run("layer", {input_ + 1, slot + 1, "clear"});
		} else {
			myobs::Commands().Run("layer", {input_ + 1, slot + 1, "set", what.toInt() + 1});
		}
		Refresh();
	}

	/* the lists: the inputs that may go there (not this studio, not one that contains it) */
	void Fill()
	{
		QString sig;
		const int count = sw_->InputCount();
		for (int i = 0; i < count; i++)
			sig += QString::fromStdString(sw_->InputName(i)) + "\n";
		if (sig == filledFor_)
			return;
		filledFor_ = sig;
		for (auto &[slot, c] : slotBoxes_) {
			QSignalBlocker b(c);
			c->clear();
			if (slot == myobs::kStudioBgSlot && myobs::StudioIsPhotoSet(tmpl_)) {
				c->addItem(TR("Layers", "The studio's own picture"), QString("look:0"));
			} else if (slot == myobs::kStudioBgSlot) {
				for (int l = 0; l < myobs::kStudioLooks; l++)
					c->addItem(TR("Layers", "Built-in: %1").arg(i18n::TrCore(QString::fromUtf8(myobs::StudioLookName(l)))), QString("look:%1").arg(l));
			} else if (slot == myobs::kStudioDeskSlot) {
				c->addItem(myobs::StudioIsPhotoSet(tmpl_) ? TR("Layers", "The studio's own desk") : TR("Layers", "— no desk —"), QString());
			} else {
				c->addItem(TR("Layers", "— empty —"), QString());
			}
			for (int i = 0; i < count; i++)
				if (i != input_ && sw_->CanBeLayer(input_, i))
					c->addItem(QString("%1  %2").arg(i + 1).arg(QString::fromStdString(sw_->InputName(i))), QString::number(i));
		}
	}

	void Refresh()
	{
		Fill();
		obs_source_t *src = sw_->InputSource(input_);
		if (!src)
			return;
		const int at = myobs::StudioAngleOf(src);
		for (int a = 0; a < (int)angleBtns_.size(); a++)
			angleBtns_[a]->setChecked(a == at);
		ShowKeys();
		obs_data_t *d = obs_source_get_settings(src);
		{
			QSignalBlocker b(flat_);
			flat_->setChecked(obs_data_get_bool(d, "studio_flat"));
		}
		const int look = (int)obs_data_get_int(d, "studio_look");
		obs_data_release(d);
		for (auto &[slot, c] : slotBoxes_) {
			const myobs::LayerSpec l = sw_->Layer(input_, slot);
			int li = -1;
			for (int i = 0; l.input && i < sw_->InputCount() && li < 0; i++)
				if (sw_->InputSource(i) == l.input)
					li = i;
			const QString want = li >= 0 ? QString::number(li) : slot == myobs::kStudioBgSlot ? QString("look:%1").arg(look) : QString();
			const int k = c->findData(want);
			if (k >= 0 && k != c->currentIndex()) {
				QSignalBlocker b(c);
				c->setCurrentIndex(k);
			}
		}
	}
};

} // namespace studioui
