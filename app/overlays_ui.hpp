/* Overlay bar of the main window (like vMix): 4 overlay channels over the program.
 *
 * Each channel is a coloured cube «1»..«4» without a caption (blue, green, yellow, violet - the same
 * colour as the channel's number under a tile picture): click = show / hide its content (its own
 * transition), filled with its colour and a white frame while on air; what it holds is in the tooltip. The
 * right button shows the channel in PREVIEW only (the cube yellow); a CUT or a FADE of the program leaves it
 * there - only a left click takes it on air. Shift + right button: which input is in it, transition CUT / FADE / SLIDE and its
 * length. An input goes into a channel by the buttons 1–4 under its tile picture (inputs.hpp).
 * Everything runs through the command «overlay» (core/commands.hpp), like hot keys, OSC and triggers.
 * Channel settings and contents are kept in the project («overlays/...»); nothing comes on air by
 * itself when a project opens. */
#pragma once

#include "i18n.hpp"

#include "commands.hpp"
#include "project.hpp"
#include "switcher.hpp"

#include <QAction>
#include <QApplication>
#include <QActionGroup>
#include <QCursor>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QStyle>
#include <QWidget>

#include <algorithm>
#include <functional>

namespace overlaysui {

/* style sheet of the overlay bar and the tile row (added to the window's style) */
inline const char *kStyle = R"(
QLabel#ovTitle { color: #8a8f97; font-size: 11px; }
QPushButton#tileOv, QPushButton#tileRec, QPushButton#tileTrig { padding: 0 3px; font-size: 10px; font-weight: bold;
  color: #8a8f97; background: #1b1d21; border: 1px solid #3a3f47; }
QPushButton#tileRec[rec="true"] { background: #e0312b; border-color: #ff5a4f; color: #fff; }
QPushButton#tileTrig[has="true"] { background: #4a3a0c; border-color: #f2c21e; color: #ffd84a; }
QPushButton#tileClipMode { padding: 0; background: #1b1d21; border: 1px solid #3a3f47; }
QPushButton#tileClipMode:hover { border-color: #6a717c; }
QPushButton#tileClipMode:checked { background: #1d4f91; border-color: #2f7bea; }
QFrame#tile[dragging="true"] { border: 2px dashed #2f7bea; }
QFrame#dropMarker { background: #2f7bea; border: none; }
QLabel#dragGhost { background: #1d4f91; color: #ffffff; border: 1px solid #2f7bea; padding: 4px 8px; font-weight: bold; }
)";

/* the channels' colours (like vMix): far apart in hue, each readable on the dark window */
struct ChannelColor {
	const char *fill; /* the cube on air, the tile's number on air */
	const char *dim;  /* the cube off air */
	const char *text; /* text on the filled cube */
};
inline const ChannelColor &Color(int ch)
{
	static const ChannelColor colors[4] = {
		{"#2f7bea", "#14284a", "#ffffff"}, /* 1 blue */
		{"#2fbf4f", "#123a1d", "#0b0c0e"}, /* 2 green */
		{"#f2c21e", "#3d3210", "#0b0c0e"}, /* 3 yellow */
		{"#a35cf2", "#2e1a48", "#ffffff"}, /* 4 violet */
	};
	return colors[std::clamp(ch, 0, 3)];
}

/* the cubes and the tiles' numbers in their channel's colour (property «ch» = 1..4) */
inline QString ChannelStyle()
{
	QString s;
	for (int ch = 0; ch < 4; ch++) {
		const ChannelColor &c = Color(ch);
		const QString sel = QString("[ch=\"%1\"]").arg(ch + 1);
		/* the cube: its colour always in sight; on air filled, a white frame - seen across the room */
		s += QString("QPushButton#ovChannel%1 { background: %2; color: %3; border: 2px solid %3; padding: 0; font-size: 13px; font-weight: bold; }\n")
			     .arg(sel, c.dim, c.fill);
		s += QString("QPushButton#ovChannel%1:hover { border-color: #ffffff; }\n").arg(sel);
		s += QString("QPushButton#ovChannel%1[going=\"true\"] { background: %2; color: %3; border: 2px solid %2; }\n").arg(sel, c.fill, c.text);
		/* in PREVIEW only (right click, vMix): an even muted yellow, the number white */
		s += QString("QPushButton#ovChannel%1[preview=\"true\"] { background: #7a6524; color: #ffffff; border: 2px solid #b8992e; }\n").arg(sel);
		s += QString("QPushButton#ovChannel%1[onair=\"true\"] { background: %2; color: %3; border: 3px solid #ffffff; }\n").arg(sel, c.fill, c.text);
		/* on air and in PREVIEW too: on air as always, a yellow bar under it */
		s += QString("QPushButton#ovChannel%1[onair=\"true\"][preview=\"true\"] { border-bottom: 6px solid #b8992e; }\n").arg(sel);
		/* the number under a tile picture: the channel's colour; holds this input - framed; on air - filled */
		s += QString("QPushButton#tileOv%1 { color: %2; }\n").arg(sel, c.fill);
		s += QString("QPushButton#tileOv%1[content=\"true\"] { border: 1px solid %2; background: %3; }\n").arg(sel, c.fill, c.dim);
		s += QString("QPushButton#tileOv%1[preview=\"true\"] { background: #7a6524; border: 1px solid #b8992e; color: #ffffff; }\n").arg(sel);
		s += QString("QPushButton#tileOv%1[onair=\"true\"] { background: %2; border: 1px solid #ffffff; color: %3; }\n").arg(sel, c.fill, c.text);
	}
	return s;
}

inline const char *TransitionName(myobs::OverlayTransition t)
{
	return t == myobs::OverlayTransition::Cut ? "CUT" : t == myobs::OverlayTransition::Slide ? "SLIDE" : "FADE";
}

/* a property that drives the style; re-polished only when it changes */
inline void SetFlag(QWidget *w, const char *name, bool on)
{
	if (w->property(name).toBool() == on && w->property(name).isValid())
		return;
	w->setProperty(name, on);
	w->style()->unpolish(w);
	w->style()->polish(w);
}

/* channel settings: transition and length from the project; contents by input position */
inline void LoadSettings(myobs::Switcher *sw)
{
	for (int ch = 0; ch < myobs::kOverlayChannels; ch++) {
		const QString key = QString("overlays/ch%1/").arg(ch + 1);
		const int tr = proj::Store().value(key + "transition", (int)myobs::OverlayTransition::Fade).toInt();
		const int ms = proj::Store().value(key + "ms", 500).toInt();
		sw->SetOverlayTransition(ch, (myobs::OverlayTransition)std::clamp(tr, 0, 2), (uint32_t)std::max(1, ms));
		const int input = proj::Store().value(key + "input", -1).toInt();
		if (input >= 0 && input < sw->InputCount())
			sw->OverlaySetInput(ch, input);
	}
}

inline void SaveSettings(myobs::Switcher *sw, int ch, int inputOverride = -2)
{
	const QString key = QString("overlays/ch%1/").arg(ch + 1);
	proj::Store().setValue(key + "transition", (int)sw->OverlayTransitionOf(ch));
	proj::Store().setValue(key + "ms", (int)sw->OverlayMs(ch));
	proj::Store().setValue(key + "input", inputOverride != -2 ? inputOverride : sw->OverlayInput(ch));
}

class OverlayBar : public QWidget {
public:
	explicit OverlayBar(myobs::Switcher *sw, QWidget *parent) : QWidget(parent), sw_(sw)
	{
		auto *row = new QHBoxLayout(this);
		row->setContentsMargins(0, 0, 0, 0);
		row->setSpacing(4);
		for (int ch = 0; ch < myobs::kOverlayChannels; ch++) {
			auto *b = new QPushButton(QString::number(ch + 1), this);
			b->setObjectName("ovChannel");
			b->setProperty("ch", ch + 1);
			b->setAccessibleName(TR("Overlays", "Overlay %1").arg(ch + 1));
			/* a square cube as high as the switching buttons, the number in the middle */
			b->ensurePolished();
			const QSize hint = b->sizeHint(); /* the style's own minimum: the number never cut */
			const int side = std::max({34, b->fontMetrics().height() + 14, hint.width() + 4, hint.height() + 4}); /* room for the 3 px frame on air */
			b->setFixedSize(side, side);
			b->setContextMenuPolicy(Qt::CustomContextMenu);
			/* a channel with content: show / take off (the one in PREVIEW: on air, out of PREVIEW); an empty
			 * one: choose what it shows first. Ctrl + click: its settings */
			connect(b, &QPushButton::clicked, this, [this, ch]() {
				if (QApplication::keyboardModifiers() & Qt::ControlModifier)
					Menu(ch);
				else if (const int pv = sw_->OverlayPreviewInput(ch); pv >= 0)
					myobs::Commands().Run("overlay", {ch + 1, "show", pv + 1});
				else if (sw_->OverlayInput(ch) < 0)
					QuickChoose(ch);
				else
					myobs::Commands().Run("overlay", {ch + 1, "toggle"});
			});
			/* right click: the channel in PREVIEW only (vMix), again - out; Shift + right click (or an empty
			 * channel): what it shows, transition, duration */
			connect(b, &QPushButton::customContextMenuRequested, this, [this, ch]() {
				if ((QApplication::keyboardModifiers() & Qt::ShiftModifier) || sw_->OverlayInput(ch) < 0)
					Menu(ch);
				else
					myobs::Commands().Run("overlay/preview", {ch + 1, "toggle"});
			});
			row->addWidget(b);
			buttons_[ch] = b;
		}
		Refresh();
	}

	/* window timer: names and lights */
	void Refresh()
	{
		for (int ch = 0; ch < myobs::kOverlayChannels; ch++) {
			QPushButton *b = buttons_[ch];
			const int input = sw_->OverlayInput(ch);
			const QString full = input >= 0 ? QString::fromStdString(sw_->InputName(input)) : TR("Overlays", "empty");
			/* the cube shows its number only: what it holds is in the tooltip */
			const int pvIn = sw_->OverlayPreviewInput(ch);
			QString tip = TR("Overlays", "Overlay %1: %2\nTransition: %3 %4 ms\nClick — show / take off (a channel in PREVIEW goes on air). Right click — in PREVIEW only (yellow), again — out of PREVIEW; a CUT or a FADE of the program leaves it in PREVIEW.\nShift + right click or Ctrl + click — what to show, transition.\nAn input goes into a channel with the buttons 1–4 under the tile picture.")
						    .arg(ch + 1)
						    .arg(full)
						    .arg(TransitionName(sw_->OverlayTransitionOf(ch)))
						    .arg(sw_->OverlayMs(ch));
			if (pvIn >= 0)
				tip = TR("Overlays", "In PREVIEW: %1").arg(QString::fromStdString(sw_->InputName(pvIn))) + "\n" + tip;
			if (b->toolTip() != tip)
				b->setToolTip(tip);
			const bool on = sw_->OverlayOnAir(ch);
			SetFlag(b, "onair", on);
			SetFlag(b, "going", !on && sw_->OverlayDrawn(ch));
			SetFlag(b, "preview", pvIn >= 0);
		}
	}

	/* empty channel clicked: a short menu of the inputs; the chosen one goes into the channel and on air */
	void QuickChoose(int ch)
	{
		QMenu menu(this);
		menu.addSection(TR("Overlays", "Overlay %1 is empty — show:").arg(ch + 1));
		std::vector<std::pair<QAction *, int>> inputs;
		for (int i = 0; i < sw_->InputCount(); i++)
			inputs.push_back({menu.addAction(QString("%1 · %2").arg(i + 1).arg(QString::fromStdString(sw_->InputName(i)))), i});
		if (inputs.empty())
			menu.addAction(TR("Overlays", "No inputs yet — add one with «+ Clip», «+ Image»…"))->setEnabled(false);
		menu.addSeparator();
		QAction *settings = menu.addAction(TR("Overlays", "Transition and duration…"));
		QPushButton *b = buttons_[ch];
		QAction *chosen = menu.exec(b ? b->mapToGlobal(QPoint(0, b->height())) : QCursor::pos());
		if (!chosen)
			return;
		if (chosen == settings) {
			Menu(ch);
			return;
		}
		for (auto &[a, i] : inputs)
			if (a == chosen) {
				myobs::Commands().Run("overlay", {ch + 1, "show", i + 1}); /* into the channel and on air */
				Refresh();
				return;
			}
	}

private:
	void Menu(int ch)
	{
		QMenu menu(this);
		menu.addSection(TR("Overlays", "Overlay %1").arg(ch + 1));
		QAction *show = menu.addAction(sw_->OverlayOnAir(ch) ? TR("Overlays", "Take off") : TR("Overlays", "Show"));
		show->setEnabled(sw_->OverlayInput(ch) >= 0);
		QMenu *content = menu.addMenu(TR("Overlays", "What to show"));
		auto *cg = new QActionGroup(content);
		const int current = sw_->OverlayInput(ch);
		std::vector<std::pair<QAction *, int>> inputs;
		for (int i = 0; i < sw_->InputCount(); i++) {
			QAction *a = content->addAction(QString("%1 · %2").arg(i + 1).arg(QString::fromStdString(sw_->InputName(i))));
			a->setCheckable(true);
			a->setChecked(i == current);
			cg->addAction(a);
			inputs.push_back({a, i});
		}
		QMenu *trMenu = menu.addMenu(TR("Overlays", "Transition"));
		auto *tg = new QActionGroup(trMenu);
		std::vector<std::pair<QAction *, myobs::OverlayTransition>> trs;
		for (auto t : {myobs::OverlayTransition::Cut, myobs::OverlayTransition::Fade, myobs::OverlayTransition::Slide}) {
			QAction *a = trMenu->addAction(t == myobs::OverlayTransition::Cut	   ? TR("Overlays", "CUT — at once")
						       : t == myobs::OverlayTransition::Fade ? TR("Overlays", "FADE — dissolve")
											     : TR("Overlays", "SLIDE — slide in from the left"));
			a->setCheckable(true);
			a->setChecked(sw_->OverlayTransitionOf(ch) == t);
			tg->addAction(a);
			trs.push_back({a, t});
		}
		QMenu *msMenu = menu.addMenu(TR("Overlays", "Duration: %1 ms").arg(sw_->OverlayMs(ch)));
		std::vector<std::pair<QAction *, int>> lengths;
		for (int ms : {250, 500, 750, 1000, 1500, 2000}) {
			QAction *a = msMenu->addAction(TR("Overlays", "%1 ms").arg(ms));
			a->setCheckable(true);
			a->setChecked((int)sw_->OverlayMs(ch) == ms);
			lengths.push_back({a, ms});
		}
		QAction *other = msMenu->addAction(TR("Overlays", "Other…"));
		QAction *chosen = menu.exec(QCursor::pos());
		if (!chosen)
			return;
		if (chosen == show) {
			myobs::Commands().Run("overlay", {ch + 1, "toggle"});
			return;
		}
		for (auto &[a, i] : inputs)
			if (a == chosen) {
				myobs::Commands().Run("overlay", {ch + 1, "input", i + 1});
				return;
			}
		myobs::OverlayTransition tr = sw_->OverlayTransitionOf(ch);
		int ms = (int)sw_->OverlayMs(ch);
		for (auto &[a, t] : trs)
			if (a == chosen)
				tr = t;
		for (auto &[a, v] : lengths)
			if (a == chosen)
				ms = v;
		if (chosen == other) {
			bool ok = false;
			const int v = QInputDialog::getInt(this, TR("Overlays", "Overlay"), TR("Overlays", "Transition duration, ms:"), ms, 1, 60000, 50, &ok);
			if (!ok)
				return;
			ms = v;
		}
		sw_->SetOverlayTransition(ch, tr, (uint32_t)ms);
		SaveSettings(sw_, ch);
		Refresh();
	}

	myobs::Switcher *sw_;
public:
	QPushButton *Button(int ch) const { return ch >= 0 && ch < myobs::kOverlayChannels ? buttons_[ch] : nullptr; }

private:
	QPushButton *buttons_[myobs::kOverlayChannels] = {};
};

} // namespace overlaysui
