/* Transition buttons next to CUT / FADE: MERGE (with its length) and two stinger buttons
 * «Stinger 1 / 2», each with its own file, cut point and sound (right button or ⚙ → settings).
 * Everything runs through the commands «merge [ms]» and «stinger <1|2>» (core/commands.hpp), like
 * hot keys, OSC and triggers. Settings are kept in the project:
 *   switcher/mergeMs, switcher/mergeEasing, switcher/mergeRest, switcher/mergeReorder, switcher/tbarMerge,
 *   stinger/<n>/file, stinger/<n>/cutMs, stinger/<n>/audio.
 * MERGE (like vMix): the inputs that are in both Program and Preview (the input itself or as a layer)
 * move / zoom from where they are to where they will be, the rest fades (core/program.hpp).
 * A stinger file is decoded once in the background when it is chosen or the project opens
 * (core/stinger.hpp): the button shows «loading…» until it is ready, then the transition starts at
 * once on the next frame tick. */
#pragma once

#include "i18n.hpp"
#include "glyphs.hpp"

#include "commands.hpp"
#include "project.hpp"
#include "pressbutton.hpp"
#include "stinger.hpp"
#include "switcher.hpp"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QTimer>
#include <QSpinBox>
#include <QStyle>
#include <QVBoxLayout>
#include <QWidget>

#include <cmath>

#include <array>
#include <memory>
#include <thread>

namespace transui {

inline const char *kStyle = R"(
QPushButton#merge { background: #18304a; border-color: #3a8ee6; font-weight: bold; min-width: 70px; }
QPushButton#stinger { background: #3a1f4a; border-color: #a66ee6; font-weight: bold; }
QPushButton#stinger[empty="true"] { background: #1b1d21; border-color: #3a3f47; color: #8a8f97; font-weight: normal; }
QPushButton#stinger[loading="true"] { color: #c9a8ef; }
)";

struct StingerSettings {
	QString file;
	int cutMs = 500;
	bool audio = true;
};

inline StingerSettings LoadStingerSettings(int slot)
{
	const QString key = QString("stinger/%1/").arg(slot + 1);
	StingerSettings s;
	s.file = proj::Store().value(key + "file", QString()).toString();
	s.cutMs = std::clamp(proj::Store().value(key + "cutMs", 500).toInt(), 0, 60000);
	s.audio = proj::Store().value(key + "audio", true).toBool();
	return s;
}

inline void SaveStingerSettings(int slot, const StingerSettings &s)
{
	const QString key = QString("stinger/%1/").arg(slot + 1);
	proj::Store().setValue(key + "file", s.file);
	proj::Store().setValue(key + "cutMs", s.cutMs);
	proj::Store().setValue(key + "audio", s.audio);
}

inline int MergeMs()
{
	return std::clamp(proj::Store().value("switcher/mergeMs", 1000).toInt(), 40, 10000);
}

/* MERGE settings of the project (⚙): easing, what the rest does, z-order; the T-bar can move a MERGE */
inline myobs::MergeOptions LoadMergeOptions()
{
	myobs::MergeOptions o;
	myobs::MergeEasingFromName(proj::Store().value("switcher/mergeEasing", "inout").toString().toStdString(), o.easing);
	myobs::MergeUnmatchedFromName(proj::Store().value("switcher/mergeRest", "fade").toString().toStdString(), o.unmatched);
	o.reorderFirst = proj::Store().value("switcher/mergeReorder", false).toBool();
	return o;
}

inline void LoadMergeSettings(myobs::Switcher *sw)
{
	sw->SetMergeOptions(LoadMergeOptions());
	sw->SetTBarTransition(proj::Store().value("switcher/tbarMerge", false).toBool() ? myobs::MixTransition::Merge
										       : myobs::MixTransition::Fade);
}

inline void SaveMergeSettings(myobs::Switcher *sw, const myobs::MergeOptions &o, bool tbarMerge)
{
	proj::Store().setValue("switcher/mergeEasing", QString::fromUtf8(myobs::MergeEasingName(o.easing)));
	proj::Store().setValue("switcher/mergeRest", QString::fromUtf8(myobs::MergeUnmatchedName(o.unmatched)));
	proj::Store().setValue("switcher/mergeReorder", o.reorderFirst);
	proj::Store().setValue("switcher/tbarMerge", tbarMerge);
	LoadMergeSettings(sw);
}

/* Decodes the stinger files in the background and hands them to the switcher (UI thread). */
class StingerLoader : public QObject {
public:
	struct State {
		bool loading = false;
		QString info;  // frames, size, alpha, length
		QString error; // last failure
		std::shared_ptr<const myobs::StingerClip> clip;
	};

	static StingerLoader &Get()
	{
		static StingerLoader *l = new StingerLoader();
		return *l;
	}

	void SetSwitcher(myobs::Switcher *sw) { sw_ = sw; } // nullptr at exit: late results are dropped

	/* (re)load a slot from the project settings; a slot without a file is emptied */
	void Load(int slot)
	{
		if (slot < 0 || slot >= myobs::kStingerSlots)
			return;
		const StingerSettings s = LoadStingerSettings(slot);
		State &st = states_[slot];
		const int gen = ++generation_[slot];
		if (s.file.isEmpty()) {
			st = State{};
			if (sw_)
				sw_->SetStinger(slot, nullptr, 0, false);
			if (onChanged)
				onChanged();
			return;
		}
		/* the same file already decoded: only the cut point / sound change */
		if (st.clip && QString::fromStdString(st.clip->path) == s.file && !st.loading) {
			if (sw_)
				sw_->SetStinger(slot, st.clip, (uint32_t)s.cutMs, s.audio);
			if (onChanged)
				onChanged();
			return;
		}
		st.loading = true;
		st.error.clear();
		if (onChanged)
			onChanged();
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		obs_audio_info oai = {};
		obs_get_audio_info(&oai);
		const uint32_t w = ovi.base_width, h = ovi.base_height;
		const uint32_t rate = oai.samples_per_sec ? oai.samples_per_sec : 48000;
		const double fps = ovi.fps_den ? (double)ovi.fps_num / ovi.fps_den : 30.0;
		const std::string path = s.file.toStdString();
		QPointer<StingerLoader> self(this);
		std::thread([self, slot, gen, path, w, h, rate, fps]() {
			std::string error;
			auto clip = myobs::LoadStinger(path, w, h, rate, fps, &error);
			QMetaObject::invokeMethod(
				qApp,
				[self, slot, gen, clip, error]() {
					if (self)
						self->Loaded(slot, gen, clip, QString::fromStdString(error));
				},
				Qt::QueuedConnection);
		}).detach();
	}

	void LoadAll()
	{
		for (int i = 0; i < myobs::kStingerSlots; i++)
			Load(i);
	}

	/* a clip made by the program itself (demo) */
	void SetClip(int slot, std::shared_ptr<const myobs::StingerClip> clip, int cutMs, bool audio)
	{
		generation_[slot]++;
		State &st = states_[slot];
		st = State{};
		st.clip = clip;
		st.info = Describe(*clip);
		if (sw_)
			sw_->SetStinger(slot, clip, (uint32_t)cutMs, audio);
		if (onChanged)
			onChanged();
	}

	const State &StateOf(int slot) const { return states_[std::clamp(slot, 0, myobs::kStingerSlots - 1)]; }

	static QString Describe(const myobs::StingerClip &c)
	{
		return TR("Transitions", "%1 frames, %2×%3, %4 fps, %5 ms%6%7")
			.arg(c.frames.size())
			.arg(c.width)
			.arg(c.height)
			.arg(c.fps, 0, 'f', c.fps == (int)c.fps ? 0 : 2)
			.arg((int)c.DurationMs())
			.arg(c.alpha ? TR("Transitions", ", alpha") : TR("Transitions", ", no alpha (covers the picture)"))
			.arg(c.audio[0].empty() ? QString() : TR("Transitions", ", with sound"));
	}

	std::function<void()> onChanged;

private:
	void Loaded(int slot, int gen, std::shared_ptr<const myobs::StingerClip> clip, const QString &error)
	{
		if (gen != generation_[slot])
			return; /* another file was chosen meanwhile */
		State &st = states_[slot];
		st.loading = false;
		st.clip = clip;
		st.error = clip ? QString() : error;
		st.info = clip ? Describe(*clip) : QString();
		const StingerSettings s = LoadStingerSettings(slot);
		if (sw_)
			sw_->SetStinger(slot, clip, (uint32_t)s.cutMs, s.audio);
		if (onChanged)
			onChanged();
	}

	myobs::Switcher *sw_ = nullptr;
	std::array<State, myobs::kStingerSlots> states_;
	std::array<int, myobs::kStingerSlots> generation_ = {};
};

/* transition settings: MERGE and both stingers; true on OK (stinger files are loaded again if they changed) */
inline bool StingerDialog(QWidget *parent, myobs::Switcher *sw, int focusSlot = 0)
{
	QDialog d(parent);
	d.setObjectName("transitionSettings");
	d.setWindowTitle(TR("Transitions", "Transition settings"));
	d.setMinimumWidth(560);
	auto *root = new QVBoxLayout(&d);
	/* MERGE */
	auto *mbox = new QGroupBox("MERGE", &d);
	auto *mform = new QFormLayout(mbox);
	mform->setRowWrapPolicy(QFormLayout::WrapLongRows);
	auto *mintro = new QLabel(TR("Transitions",
				     "Like vMix Merge: what is in both Program and Preview (the same input - itself or as a "
				     "layer) moves and zooms from its place to its new place; the rest fades. Example: a "
				     "2-up with A and B → A full screen: A grows out of its box, B and the background fade "
				     "out; and back. Nothing in common: a FADE."),
				  mbox);
	mintro->setWordWrap(true);
	mform->addRow(mintro);
	const myobs::MergeOptions mo = LoadMergeOptions();
	auto *mms = new QSpinBox(mbox);
	mms->setRange(40, 10000);
	mms->setSingleStep(100);
	mms->setSuffix(TR("Transitions", " ms"));
	mms->setValue(MergeMs());
	mform->addRow(TR("Transitions", "Duration"), mms);
	auto *easing = new QComboBox(mbox);
	easing->setObjectName("mergeEasing");
	easing->addItem(TR("Transitions", "Linear"), (int)myobs::MergeEasing::Linear);
	easing->addItem(TR("Transitions", "Smooth start and end (ease-in-out)"), (int)myobs::MergeEasing::EaseInOut);
	easing->addItem(TR("Transitions", "Soft landing (ease-out)"), (int)myobs::MergeEasing::EaseOut);
	easing->addItem(TR("Transitions", "Overshoot (goes a little past and settles)"), (int)myobs::MergeEasing::Overshoot);
	easing->setCurrentIndex(std::max(0, easing->findData((int)mo.easing)));
	mform->addRow(TR("Transitions", "Easing"), easing);
	auto *rest = new QComboBox(mbox);
	rest->setObjectName("mergeRest");
	rest->addItem(TR("Transitions", "Fade with the move"), (int)myobs::MergeUnmatched::Fade);
	rest->addItem(TR("Transitions", "Cut at the start"), (int)myobs::MergeUnmatched::Cut);
	rest->addItem(TR("Transitions", "Dissolve after the move"), (int)myobs::MergeUnmatched::After);
	rest->setCurrentIndex(std::max(0, rest->findData((int)mo.unmatched)));
	mform->addRow(TR("Transitions", "Not in both pictures"), rest);
	auto *reorder = new QCheckBox(TR("Transitions", "Reorder layers first (Preview's z-order from the start)"), mbox);
	reorder->setChecked(mo.reorderFirst);
	reorder->setToolTip(TR("Transitions", "Off: the elements keep Program's order until the end; the one that grows is "
					     "drawn on top during the move either way"));
	mform->addRow(QString(), reorder);
	auto *tbar = new QCheckBox(TR("Transitions", "The T-bar moves a MERGE (else a FADE)"), mbox);
	tbar->setChecked(proj::Store().value("switcher/tbarMerge", false).toBool());
	mform->addRow(QString(), tbar);
	auto *mhint = new QLabel(TR("Transitions", "Hot keys, MIDI, OSC: «merge 800 overshoot cut reorder» - the words given "
						   "override these settings for that binding."),
				 mbox);
	mhint->setWordWrap(true);
	mform->addRow(mhint);
	root->addWidget(mbox);
	auto *intro = new QLabel(TR("Transitions",
				    "A stinger is a short video with transparency played over the switch. The CUT under "
				    "it happens exactly at the cut point (ms from its start, frame-exact). Files: MOV "
				    "ProRes 4444, WebM VP8/VP9 with alpha, other video (without alpha it covers the "
				    "picture), or a PNG sequence (choose its first file, name_00000.png). Up to 10 s."),
				 &d);
	intro->setWordWrap(true);
	root->addWidget(intro);
	struct Row {
		QLineEdit *file;
		QSpinBox *cut;
		QCheckBox *audio;
		QLabel *info;
	};
	std::array<Row, myobs::kStingerSlots> rows;
	for (int slot = 0; slot < myobs::kStingerSlots; slot++) {
		const StingerSettings s = LoadStingerSettings(slot);
		auto *box = new QGroupBox(TR("Transitions", "Stinger %1").arg(slot + 1), &d);
		auto *form = new QFormLayout(box);
		form->setRowWrapPolicy(QFormLayout::WrapLongRows);
		auto *fileRow = new QHBoxLayout();
		auto *file = new QLineEdit(s.file, box);
		file->setPlaceholderText(TR("Transitions", "no file: the button does a CUT"));
		auto *browse = new QPushButton(TR("Transitions", "Choose…"), box);
		auto *clear = new QPushButton(TR("Transitions", "Clear"), box);
		fileRow->addWidget(file, 1);
		fileRow->addWidget(browse);
		fileRow->addWidget(clear);
		form->addRow(TR("Transitions", "File"), fileRow);
		auto *cut = new QSpinBox(box);
		cut->setRange(0, 60000);
		cut->setSingleStep(40);
		cut->setSuffix(TR("Transitions", " ms"));
		cut->setValue(s.cutMs);
		cut->setToolTip(TR("Transitions", "When the picture under the stinger changes, counted from its first frame"));
		form->addRow(TR("Transitions", "Cut point"), cut);
		auto *audio = new QCheckBox(TR("Transitions", "Play the stinger's sound (into Master)"), box);
		audio->setChecked(s.audio);
		form->addRow(QString(), audio);
		const StingerLoader::State &st = StingerLoader::Get().StateOf(slot);
		auto *info = new QLabel(st.loading ? TR("Transitions", "loading…")
					: !st.error.isEmpty() ? TR("Transitions", "Error: %1").arg(st.error)
							      : st.info,
					box);
		info->setWordWrap(true);
		info->setObjectName("stingerInfo");
		form->addRow(TR("Transitions", "Loaded"), info);
		QObject::connect(browse, &QPushButton::clicked, &d, [&d, file]() {
			const QString start = file->text().isEmpty() ? QSettings().value("paths/stingers").toString()
								     : QFileInfo(file->text()).absolutePath();
			const QString f = QFileDialog::getOpenFileName(
				&d, TR("Transitions", "Stinger file"), start,
				TR("Transitions", "Video with alpha (*.mov *.webm *.mkv *.mp4 *.avi *.png);;All files (*.*)"));
			if (f.isEmpty())
				return;
			QSettings().setValue("paths/stingers", QFileInfo(f).absolutePath());
			file->setText(QDir::toNativeSeparators(f));
		});
		QObject::connect(clear, &QPushButton::clicked, &d, [file]() { file->clear(); });
		root->addWidget(box);
		rows[slot] = {file, cut, audio, info};
		if (slot == focusSlot)
			file->setFocus();
	}
	auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
	QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
	QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
	root->addWidget(bb);
	if (d.exec() != QDialog::Accepted)
		return false;
	proj::Store().setValue("switcher/mergeMs", mms->value());
	myobs::MergeOptions no;
	no.easing = (myobs::MergeEasing)easing->currentData().toInt();
	no.unmatched = (myobs::MergeUnmatched)rest->currentData().toInt();
	no.reorderFirst = reorder->isChecked();
	SaveMergeSettings(sw, no, tbar->isChecked());
	for (int slot = 0; slot < myobs::kStingerSlots; slot++) {
		StingerSettings s;
		s.file = rows[slot].file->text().trimmed();
		s.cutMs = rows[slot].cut->value();
		s.audio = rows[slot].audio->isChecked();
		SaveStingerSettings(slot, s);
		StingerLoader::Get().Load(slot);
	}
	return true;
}

inline void SetFlag(QWidget *w, const char *name, bool on)
{
	if (w->property(name).isValid() && w->property(name).toBool() == on)
		return;
	w->setProperty(name, on);
	w->style()->unpolish(w);
	w->style()->polish(w);
}

/* MERGE [ms] · Stinger 1 · Stinger 2 · ⚙ */
class TransitionBar : public QWidget {
public:
	explicit TransitionBar(myobs::Switcher *sw, QWidget *parent) : QWidget(parent), sw_(sw)
	{
		auto *row = new QHBoxLayout(this);
		row->setContentsMargins(0, 0, 0, 0);
		row->setSpacing(6);
		auto *merge = new QPushButton("MERGE", this);
		merge->setObjectName("merge");
		merge->setToolTip(TR("Transitions", "MERGE: Preview to air; what is in both pictures moves and zooms to its new "
						    "place, the rest fades (like vMix Merge). Right click or ⚙: settings."));
		merge->setContextMenuPolicy(Qt::CustomContextMenu);
		connect(merge, &QPushButton::customContextMenuRequested, this, [this]() { Settings(0); });
		mergeMs_ = new QSpinBox(this);
		mergeMs_->setRange(40, 10000);
		mergeMs_->setSingleStep(100);
		mergeMs_->setSuffix(TR("Transitions", " ms"));
		mergeMs_->setValue(MergeMs());
		mergeMs_->setToolTip(TR("Transitions", "Length of the Merge transition"));
		connect(mergeMs_, &QSpinBox::valueChanged, this, [](int v) { proj::Store().setValue("switcher/mergeMs", v); });
		connect(mergeMs_, &QSpinBox::editingFinished, this, [this]() {
			if (mergeMs_->hasFocus() && window())
				window()->setFocus(Qt::OtherFocusReason); /* the keys go back to the switcher */
		});
		pressbtn::OnPress(merge, [this]() { myobs::Commands().Run("merge", {mergeMs_->value()}); });
		row->addWidget(merge);
		row->addWidget(mergeMs_);
		for (int slot = 0; slot < myobs::kStingerSlots; slot++) {
			auto *b = new QPushButton(this);
			b->setObjectName("stinger");
			b->setContextMenuPolicy(Qt::CustomContextMenu);
			pressbtn::OnPress(b, [slot]() { myobs::Commands().Run("stinger", {slot + 1}); });
			connect(b, &QPushButton::customContextMenuRequested, this, [this, slot]() { Menu(slot); });
			row->addWidget(b);
			stingers_[slot] = b;
		}
		auto *gear = new QPushButton(this);
		gear->setObjectName("transitionsGear");
		glyphs::Set(gear, glyphs::G::Gear, 15, QColor("#d8dade"));
		gear->setToolTip(TR("Transitions", "Transition settings: MERGE (easing, the rest, z-order), stingers (files, cut points, sound)"));
		connect(gear, &QPushButton::clicked, this, [this]() { Settings(0); });
		row->addWidget(gear);
		/* no T-bar in the window (the operator does not use one): a manual FADE comes from a MIDI fader or
		 * the command «tbar» (hot keys, OSC) only */
		StingerLoader::Get().onChanged = [self = QPointer<TransitionBar>(this)]() {
			if (self)
				self->Refresh();
		};
		Refresh();
	}

	int MergeValue() const { return mergeMs_->value(); }
	void SetMergeValue(int ms) { mergeMs_->setValue(ms); }

	/* names, «loading…», tooltips (also from the window timer) */
	void Refresh()
	{
		for (int slot = 0; slot < myobs::kStingerSlots; slot++) {
			QPushButton *b = stingers_[slot];
			const StingerLoader::State &st = StingerLoader::Get().StateOf(slot);
			const StingerSettings s = LoadStingerSettings(slot);
			const bool empty = !st.clip && !st.loading;
			QString text = TR("Transitions", "Stinger %1").arg(slot + 1);
			if (st.loading)
				text += TR("Transitions", " · loading…");
			if (b->text() != text)
				b->setText(text);
			QString tip = TR("Transitions", "Stinger %1: preview to air under a stinger video.").arg(slot + 1) + "\n";
			if (st.loading)
				tip += TR("Transitions", "Loading %1…").arg(QFileInfo(s.file).fileName());
			else if (!st.error.isEmpty())
				tip += TR("Transitions", "Not loaded: %1\nThe button does a CUT.").arg(st.error);
			else if (empty)
				tip += TR("Transitions", "No file: the button does a CUT.");
			else
				tip += TR("Transitions", "%1\n%2\nCut point %3 ms, sound %4")
					       .arg(s.file.isEmpty() ? TR("Transitions", "(made by the program)") : QFileInfo(s.file).fileName())
					       .arg(st.info)
					       .arg(sw_->StingerCutMs(slot))
					       .arg(sw_->StingerAudio(slot) ? TR("Transitions", "on") : TR("Transitions", "off"));
			tip += "\n" + TR("Transitions", "Right click: settings.");
			if (b->toolTip() != tip)
				b->setToolTip(tip);
			SetFlag(b, "empty", empty || !st.error.isEmpty());
			SetFlag(b, "loading", st.loading);
		}
	}

	/* ⚙: MERGE and stinger settings (the MERGE length next to the button follows) */
	void Settings(int focusSlot)
	{
		if (StingerDialog(this, sw_, focusSlot))
			SetMergeValue(MergeMs());
	}

private:
	void Menu(int slot)
	{
		QMenu menu(this);
		menu.addSection(TR("Transitions", "Stinger %1").arg(slot + 1));
		QAction *run = menu.addAction(TR("Transitions", "Preview to air with this stinger"));
		QAction *settings = menu.addAction(TR("Transitions", "Settings…"));
		QAction *chosen = menu.exec(QCursor::pos());
		if (chosen == run)
			myobs::Commands().Run("stinger", {slot + 1});
		else if (chosen == settings)
			Settings(slot);
	}

	myobs::Switcher *sw_;
	QSpinBox *mergeMs_ = nullptr;
	std::array<QPushButton *, myobs::kStingerSlots> stingers_ = {};
};

} // namespace transui
