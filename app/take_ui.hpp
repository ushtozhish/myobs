/* «Переход по умолчанию» and the per-input «Переход в эфир для этого входа» (like vMix).
 *
 * Every «take» that does not say how (double click on a tile picture, hot key «input N to air»,
 * OSC / MIDI «program», trigger «go on air» with «default») goes through Switcher::Take: the action's
 * own transition > the input's own > the program's default. The default is kept in the project
 * («switcher/takeKind», «switcher/takeMs»), the input's own in its settings (core/switcher.hpp). */
#pragma once

#include "i18n.hpp"

#include "commands.hpp"
#include "project.hpp"
#include "switcher.hpp"

#include <obs.hpp>

#include <QComboBox>
#include <QHBoxLayout>
#include <QActionGroup>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QWidget>

#include <utility>
#include <vector>

namespace takeui {

using Kind = myobs::Switcher::TakeKind;
using Spec = myobs::Switcher::TakeSpec;

inline QString KindTitle(Kind k)
{
	switch (k) {
	case Kind::Cut:
		return "CUT";
	case Kind::Fade:
		return "FADE";
	case Kind::Merge:
		return "MERGE";
	case Kind::Stinger1:
		return TR("Take", "Stinger 1");
	case Kind::Stinger2:
		return TR("Take", "Stinger 2");
	default:
		return TR("Take", "Default");
	}
}

inline bool Timed(Kind k)
{
	return k == Kind::Fade || k == Kind::Merge;
}

/* the program's default from the project into the switcher */
inline void LoadDefault(myobs::Switcher *sw)
{
	Spec s;
	s.kind = myobs::Switcher::TakeKindFromName(proj::Store().value("switcher/takeKind", "cut").toString().toStdString());
	s.ms = (uint32_t)std::max(0, proj::Store().value("switcher/takeMs", 0).toInt());
	sw->SetDefaultTake(s);
}

inline void SaveDefault(myobs::Switcher *sw, Spec s)
{
	sw->SetDefaultTake(s);
	const Spec saved = sw->DefaultTake();
	proj::Store().setValue("switcher/takeKind", QString::fromUtf8(myobs::Switcher::TakeKindName(saved.kind)));
	proj::Store().setValue("switcher/takeMs", (int)saved.ms);
}

/* the input's own transition (its settings) */
inline void SetInputTake(obs_source_t *source, Spec s)
{
	OBSDataAutoRelease d = obs_source_get_settings(source);
	obs_data_set_string(d, myobs::Switcher::kTakeKey, myobs::Switcher::TakeKindName(s.kind));
	obs_data_set_int(d, myobs::Switcher::kTakeMsKey, Timed(s.kind) ? s.ms : 0);
	obs_source_update(source, d);
}

/* the main window's bar: «Переход по умолчанию: [FADE ▾] [500 мс]» */
class DefaultBar : public QWidget {
public:
	explicit DefaultBar(myobs::Switcher *sw, QWidget *parent) : QWidget(parent), sw_(sw)
	{
		auto *row = new QHBoxLayout(this);
		row->setContentsMargins(0, 0, 0, 0);
		row->setSpacing(4);
		auto *title = new QLabel(TR("Take", "To air by default:"), this);
		title->setObjectName("ovTitle");
		title->setToolTip(TR("Take", "How an input goes to air when the action does not say: a double click on a tile picture, the hot keys «input to air», OSC / MIDI, triggers «go to air» with «default». An input may have its own (tile menu → «To air for this input»)."));
		row->addWidget(title);
		kind_ = new QComboBox(this);
		kind_->setObjectName("takeDefault");
		kind_->setFocusPolicy(Qt::NoFocus);
		for (Kind k : {Kind::Cut, Kind::Fade, Kind::Merge, Kind::Stinger1, Kind::Stinger2})
			kind_->addItem(KindTitle(k), (int)k);
		kind_->setToolTip(title->toolTip());
		row->addWidget(kind_);
		ms_ = new QSpinBox(this);
		ms_->setObjectName("takeDefaultMs");
		ms_->setRange(40, 10000);
		ms_->setSingleStep(100);
		ms_->setSuffix(TR("Take", " ms"));
		ms_->setToolTip(TR("Take", "Duration of the default FADE / MERGE"));
		row->addWidget(ms_);
		connect(kind_, &QComboBox::currentIndexChanged, this, [this]() { Store(); });
		connect(ms_, &QSpinBox::valueChanged, this, [this]() { Store(); });
		connect(ms_, &QSpinBox::editingFinished, this, [this]() {
			if (ms_->hasFocus() && window())
				window()->setFocus(Qt::OtherFocusReason); /* the keys go back to the switcher */
		});
		Refresh();
		auto *t = new QTimer(this); /* changed by a command (hot key, OSC): shown here */
		connect(t, &QTimer::timeout, this, [this]() { Refresh(); });
		t->start(500);
	}

	void Refresh()
	{
		const Spec s = sw_->DefaultTake();
		const QSignalBlocker b1(kind_), b2(ms_);
		kind_->setCurrentIndex(std::max(0, kind_->findData((int)s.kind)));
		ms_->setEnabled(Timed(s.kind));
		ms_->setValue(s.ms ? (int)s.ms : s.kind == Kind::Merge ? 1000 : 500);
	}

private:
	void Store()
	{
		Spec s;
		s.kind = (Kind)kind_->currentData().toInt();
		s.ms = Timed(s.kind) ? (uint32_t)ms_->value() : 0;
		SaveDefault(sw_, s);
		ms_->setEnabled(Timed(s.kind));
	}

	myobs::Switcher *sw_;
	QComboBox *kind_ = nullptr;
	QSpinBox *ms_ = nullptr;
};

/* «Переход в эфир для этого входа» in a menu; true when the choice was handled */
struct InputMenu {
	std::vector<std::pair<QAction *, Kind>> kinds;
	QAction *duration = nullptr;
	obs_source_t *source = nullptr;
	Spec current;

	void Build(QMenu *parent, obs_source_t *src, myobs::Switcher *sw, int index)
	{
		source = src;
		current = sw->InputTake(index);
		QMenu *m = parent->addMenu(TR("Take", "To air for this input: %1").arg(KindTitle(current.kind)));
		auto *g = new QActionGroup(m);
		for (Kind k : {Kind::Default, Kind::Cut, Kind::Fade, Kind::Merge, Kind::Stinger1, Kind::Stinger2}) {
			QAction *a = m->addAction(k == Kind::Default ? TR("Take", "Default (%1)").arg(KindTitle(sw->DefaultTake().kind)) : KindTitle(k));
			a->setCheckable(true);
			a->setChecked(current.kind == k);
			g->addAction(a);
			kinds.push_back({a, k});
		}
		m->addSeparator();
		duration = m->addAction(current.ms ? TR("Take", "Duration: %1 ms…").arg(current.ms) : TR("Take", "Duration: as by default…"));
		duration->setEnabled(Timed(current.kind));
	}

	bool Handle(QAction *chosen, QWidget *parent)
	{
		if (!chosen || !source)
			return false;
		for (auto &[a, k] : kinds)
			if (a == chosen) {
				Spec s = current;
				s.kind = k;
				SetInputTake(source, s);
				return true;
			}
		if (chosen == duration) {
			bool ok = false;
			const int v = QInputDialog::getInt(parent, TR("Take", "To air for this input"), TR("Take", "Duration, ms (0 — as by default):"),
							   (int)current.ms, 0, 60000, 100, &ok);
			if (ok) {
				Spec s = current;
				s.ms = (uint32_t)v;
				SetInputTake(source, s);
			}
			return true;
		}
		return false;
	}
};

} // namespace takeui
