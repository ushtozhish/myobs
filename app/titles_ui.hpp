/* «Титр» and «Таймер» inputs (core/titles.hpp): the editor window, quick text edit from the tile,
 * the tile's control row (✎ Текст, timer ▶/⏸ ↺ −10 +10), the commands «timer» and «title».
 *
 * The editor changes the input live (it is on its tile, Preview and on air while you edit); «Отмена»
 * puts back what it was. Sizes are given for a 1080-line picture and scale with the project's format. */
#pragma once

#include "i18n.hpp"

#include <obs.hpp>
#include <graphics/graphics.h>
#include <graphics/vec4.h>

#include "commands.hpp"
#include "switcher.hpp"
#include "titles.hpp"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QKeySequence>
#include <QCoreApplication>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>

namespace titlesui {

inline QColor FromAbgr(long long v)
{
	const uint32_t c = (uint32_t)v;
	return QColor((int)(c & 0xFF), (int)((c >> 8) & 0xFF), (int)((c >> 16) & 0xFF), (int)((c >> 24) & 0xFF));
}

inline long long ToAbgr(const QColor &c)
{
	return (long long)(((uint32_t)c.alpha() << 24) | ((uint32_t)c.blue() << 16) | ((uint32_t)c.green() << 8) | (uint32_t)c.red());
}

inline QString TemplateName(const char *id)
{
	for (const myobs::TitleTemplate &t : myobs::TitleTemplates())
		if (std::string(t.id) == id)
			return QCoreApplication::translate("Titles", t.name);
	return QString::fromUtf8(id);
}

/* a source rendered into an image (premultiplied RGBA) over a checkerboard: the editor's preview */
inline QImage Picture(obs_source_t *source, int w, int h)
{
	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	QImage pic;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_stagesurf_t *stage = gs_stagesurface_create((uint32_t)w, (uint32_t)h, GS_RGBA);
	if (tr && stage && gs_texrender_begin(tr, (uint32_t)w, (uint32_t)h)) {
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)ovi.base_width, 0.0f, (float)ovi.base_height, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(source);
		gs_blend_state_pop();
		gs_texrender_end(tr);
		gs_stage_texture(stage, gs_texrender_get_texture(tr));
		uint8_t *data = nullptr;
		uint32_t linesize = 0;
		if (gs_stagesurface_map(stage, &data, &linesize)) {
			pic = QImage(data, w, h, (int)linesize, QImage::Format_RGBA8888_Premultiplied).copy();
			gs_stagesurface_unmap(stage);
		}
	}
	if (stage)
		gs_stagesurface_destroy(stage);
	if (tr)
		gs_texrender_destroy(tr);
	obs_leave_graphics();
	QImage out(w, h, QImage::Format_RGB32);
	QPainter g(&out);
	const int cell = std::max(6, h / 18);
	for (int y = 0; y < h; y += cell)
		for (int x = 0; x < w; x += cell)
			g.fillRect(x, y, cell, cell, ((x / cell + y / cell) & 1) ? QColor("#3a3f45") : QColor("#2b3033"));
	if (!pic.isNull())
		g.drawImage(0, 0, pic);
	return out;
}

/* a button that shows and picks a colour (with transparency) */
class ColorButton : public QPushButton {
public:
	ColorButton(const QColor &c, QWidget *parent) : QPushButton(parent), color_(c)
	{
		setMinimumWidth(96);
		connect(this, &QPushButton::clicked, this, [this]() {
			const QColor c = QColorDialog::getColor(color_, this, TR("Titles", "Colour"), QColorDialog::ShowAlphaChannel);
			if (c.isValid()) {
				color_ = c;
				Paint();
				if (onChanged)
					onChanged(color_);
			}
		});
		Paint();
	}
	std::function<void(const QColor &)> onChanged;
	void SetColor(const QColor &c)
	{
		color_ = c;
		Paint();
	}

private:
	void Paint()
	{
		QPixmap px(18, 14);
		px.fill(color_);
		setIcon(QIcon(px));
		setText(color_.alpha() < 255 ? QString("%1 · %2%").arg(color_.name()).arg(color_.alpha() * 100 / 255) : color_.name());
	}
	QColor color_;
};

/* ---- the editor ---- */

class TitleEditor : public QDialog {
public:
	TitleEditor(obs_source_t *source, const QString &title, QWidget *parent) : QDialog(parent), source_(source)
	{
		setWindowTitle(title);
		settings_ = obs_source_get_settings(source_);
		backup_ = obs_data_create();
		obs_data_apply(backup_, settings_);

		auto *root = new QHBoxLayout(this);
		/* left: the picture and the texts (what is changed most) */
		auto *left = new QVBoxLayout();
		preview_ = new QLabel(this);
		preview_->setFixedSize(480, PreviewH());
		preview_->setToolTip(TR("Titles", "How the title looks (transparent parts on the checkerboard)"));
		left->addWidget(preview_);
		auto *texts = new QFormLayout();
		texts->setRowWrapPolicy(QFormLayout::WrapLongRows);
		tpl_ = new QComboBox(this);
		for (const myobs::TitleTemplate &t : myobs::TitleTemplates())
			tpl_->addItem(QCoreApplication::translate("Titles", t.name), QString::fromUtf8(t.id));
		tpl_->setCurrentIndex(std::max(0, tpl_->findData(QString::fromUtf8(obs_data_get_string(settings_, "template")))));
		tpl_->setToolTip(TR("Titles", "A ready style: colours, box, place and animation (the texts stay)"));
		texts->addRow(TR("Titles", "Template"), tpl_);
		titleEdit_ = new QPlainTextEdit(QString::fromUtf8(obs_data_get_string(settings_, "title")), this);
		titleEdit_->setFixedHeight(58);
		titleEdit_->setToolTip(TR("Titles", "Title text; a new line — Enter. {timer} — the timer, {clock} — the time of day"));
		texts->addRow(TR("Titles", "Title"), titleEdit_);
		subEdit_ = new QPlainTextEdit(QString::fromUtf8(obs_data_get_string(settings_, "subtitle")), this);
		subEdit_->setFixedHeight(44);
		texts->addRow(TR("Titles", "Subtitle"), subEdit_);
		auto *tokens = new QHBoxLayout();
		auto *insTimer = new QPushButton(TR("Titles", "+ {timer}"), this);
		insTimer->setToolTip(TR("Titles", "Insert the timer into the title (settings on the «Timer» tab)"));
		auto *insClock = new QPushButton(TR("Titles", "+ {clock}"), this);
		insClock->setToolTip(TR("Titles", "Insert the time of day"));
		tokens->addWidget(insTimer);
		tokens->addWidget(insClock);
		tokens->addStretch(1);
		texts->addRow("", tokens);
		left->addLayout(texts);
		left->addStretch(1);
		root->addLayout(left);

		/* right: style, place and animation, timer */
		auto *tabs = new QTabWidget(this);
		tabs->addTab(Scroll(TextTab()), TR("Titles", "Text"));
		tabs->addTab(Scroll(BoxTab()), TR("Titles", "Box"));
		tabs->addTab(Scroll(PlaceTab()), TR("Titles", "Place and animation"));
		tabs->addTab(Scroll(TimerTab()), TR("Titles", "Timer"));
		tabs_ = tabs;
		auto *right = new QVBoxLayout();
		right->addWidget(tabs, 1);
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
		connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
		connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
		right->addWidget(bb);
		root->addLayout(right, 1);

		connect(tpl_, &QComboBox::currentIndexChanged, this, [this]() {
			myobs::ApplyTitleTemplate(settings_, tpl_->currentData().toString().toStdString());
			Apply();
			Reload();
		});
		connect(titleEdit_, &QPlainTextEdit::textChanged, this, [this]() { textTimer_.start(); });
		connect(subEdit_, &QPlainTextEdit::textChanged, this, [this]() { textTimer_.start(); });
		textTimer_.setSingleShot(true);
		textTimer_.setInterval(250); /* typing: the text goes to the title a moment after the last key */
		connect(&textTimer_, &QTimer::timeout, this, [this]() {
			obs_data_set_string(settings_, "title", titleEdit_->toPlainText().toUtf8().constData());
			obs_data_set_string(settings_, "subtitle", subEdit_->toPlainText().toUtf8().constData());
			Apply();
		});
		connect(insTimer, &QPushButton::clicked, this, [this]() { titleEdit_->insertPlainText("{timer}"); });
		connect(insClock, &QPushButton::clicked, this, [this]() { titleEdit_->insertPlainText("{clock}"); });
		previewTimer_.setInterval(200);
		connect(&previewTimer_, &QTimer::timeout, this, [this]() { RefreshPreview(); });
		previewTimer_.start();
		RefreshPreview();
		resize(1080, 640);
	}

	void ShowTab(int i) { tabs_->setCurrentIndex(i); }
	void RefreshPreview()
	{
		preview_->setPixmap(QPixmap::fromImage(Picture(source_, 480, PreviewH())));
		UpdateTimerLabel();
	}

	void reject() override
	{
		obs_data_clear(settings_);
		obs_data_apply(settings_, backup_);
		obs_source_update(source_, settings_);
		QDialog::reject();
	}

	void accept() override
	{
		textTimer_.stop();
		obs_data_set_string(settings_, "title", titleEdit_->toPlainText().toUtf8().constData());
		obs_data_set_string(settings_, "subtitle", subEdit_->toPlainText().toUtf8().constData());
		Apply();
		QDialog::accept();
	}

private:
	static int PreviewH()
	{
		obs_video_info ovi = {};
		if (obs_get_video_info(&ovi) && ovi.base_width)
			return std::clamp((int)(480LL * ovi.base_height / ovi.base_width), 120, 480);
		return 270;
	}

	QWidget *Scroll(QWidget *w)
	{
		auto *s = new QScrollArea(this);
		s->setWidgetResizable(true);
		s->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		s->setFrameShape(QFrame::NoFrame);
		s->setWidget(w);
		return s;
	}

	void Apply() { obs_source_update(source_, settings_); }

	/* after a template: every field shows the new values */
	void Reload()
	{
		for (auto &f : reload_)
			f();
	}

	/* ---- field helpers: each writes its key and applies at once ---- */
	QSpinBox *Int(QFormLayout *f, const QString &label, const char *key, int lo, int hi, const QString &suffix = {},
		      const QString &tip = {})
	{
		auto *s = new QSpinBox(f->parentWidget());
		s->setRange(lo, hi);
		s->setSuffix(suffix);
		s->setValue((int)obs_data_get_int(settings_, key));
		if (!tip.isEmpty())
			s->setToolTip(tip);
		connect(s, &QSpinBox::valueChanged, this, [this, key](int v) {
			obs_data_set_int(settings_, key, v);
			Apply();
		});
		reload_.push_back([this, s, key]() {
			QSignalBlocker b(s);
			s->setValue((int)obs_data_get_int(settings_, key));
		});
		f->addRow(label, s);
		return s;
	}
	QCheckBox *Bool(QFormLayout *f, const QString &label, const char *key, const QString &tip = {})
	{
		auto *c = new QCheckBox(label, f->parentWidget());
		c->setChecked(obs_data_get_bool(settings_, key));
		if (!tip.isEmpty())
			c->setToolTip(tip);
		connect(c, &QCheckBox::toggled, this, [this, key](bool v) {
			obs_data_set_bool(settings_, key, v);
			Apply();
		});
		reload_.push_back([this, c, key]() {
			QSignalBlocker b(c);
			c->setChecked(obs_data_get_bool(settings_, key));
		});
		f->addRow("", c);
		return c;
	}
	ColorButton *Color(QFormLayout *f, const QString &label, const char *key)
	{
		auto *b = new ColorButton(FromAbgr(obs_data_get_int(settings_, key)), f->parentWidget());
		b->onChanged = [this, key](const QColor &c) {
			obs_data_set_int(settings_, key, ToAbgr(c));
			Apply();
		};
		reload_.push_back([this, b, key]() { b->SetColor(FromAbgr(obs_data_get_int(settings_, key))); });
		f->addRow(label, b);
		return b;
	}
	QComboBox *Choice(QFormLayout *f, const QString &label, const char *key, const std::vector<std::pair<QString, int>> &items,
			  const QString &tip = {})
	{
		auto *c = new QComboBox(f->parentWidget());
		for (auto &[text, v] : items)
			c->addItem(text, v);
		c->setCurrentIndex(std::max(0, c->findData((int)obs_data_get_int(settings_, key))));
		if (!tip.isEmpty())
			c->setToolTip(tip);
		connect(c, &QComboBox::currentIndexChanged, this, [this, c, key]() {
			obs_data_set_int(settings_, key, c->currentData().toInt());
			Apply();
			UpdateTimerLabel();
		});
		reload_.push_back([this, c, key]() {
			QSignalBlocker b(c);
			c->setCurrentIndex(std::max(0, c->findData((int)obs_data_get_int(settings_, key))));
		});
		f->addRow(label, c);
		return c;
	}
	QLineEdit *Text(QFormLayout *f, const QString &label, const char *key, const QString &tip = {})
	{
		auto *e = new QLineEdit(QString::fromUtf8(obs_data_get_string(settings_, key)), f->parentWidget());
		if (!tip.isEmpty())
			e->setToolTip(tip);
		connect(e, &QLineEdit::textEdited, this, [this, key](const QString &v) {
			obs_data_set_string(settings_, key, v.toUtf8().constData());
			Apply();
		});
		reload_.push_back([this, e, key]() {
			QSignalBlocker b(e);
			e->setText(QString::fromUtf8(obs_data_get_string(settings_, key)));
		});
		f->addRow(label, e);
		return e;
	}

	QWidget *TextTab()
	{
		auto *w = new QWidget(this);
		auto *f = new QFormLayout(w);
		f->setRowWrapPolicy(QFormLayout::WrapLongRows);
		auto *font = new QFontComboBox(w);
		font->setCurrentFont(QFont(QString::fromUtf8(obs_data_get_string(settings_, "font_face"))));
		connect(font, &QFontComboBox::currentFontChanged, this, [this](const QFont &fnt) {
			obs_data_set_string(settings_, "font_face", fnt.family().toUtf8().constData());
			Apply();
		});
		reload_.push_back([this, font]() {
			QSignalBlocker b(font);
			font->setCurrentFont(QFont(QString::fromUtf8(obs_data_get_string(settings_, "font_face"))));
		});
		f->addRow(TR("Titles", "Font"), font);
		Int(f, TR("Titles", "Title size"), "title_size", 8, 600, TR("Titles", " px"), TR("Titles", "For a 1080-line picture; scales with the project"));
		Bool(f, TR("Titles", "Title bold"), "title_bold");
		Color(f, TR("Titles", "Title colour"), "title_color");
		Int(f, TR("Titles", "Subtitle size"), "sub_size", 8, 600, TR("Titles", " px"));
		Bool(f, TR("Titles", "Subtitle bold"), "sub_bold");
		Color(f, TR("Titles", "Subtitle colour"), "sub_color");
		Choice(f, TR("Titles", "Alignment"), "align",
		       {{TR("Titles", "left"), 0}, {TR("Titles", "centre"), 1}, {TR("Titles", "right"), 2}});
		Bool(f, TR("Titles", "Outline"), "outline");
		Int(f, TR("Titles", "Outline width"), "outline_size", 1, 40, TR("Titles", " px"));
		Color(f, TR("Titles", "Outline colour"), "outline_color");
		Bool(f, TR("Titles", "Shadow"), "shadow");
		Int(f, TR("Titles", "Shadow distance"), "shadow_dist", 1, 60, TR("Titles", " px"));
		Color(f, TR("Titles", "Shadow colour"), "shadow_color");
		Int(f, TR("Titles", "Text change on air"), "text_fade_ms", 0, 5000, TR("Titles", " ms"),
		    TR("Titles", "A new text crossfades over the old one; 0 — at once"));
		return w;
	}

	QWidget *BoxTab()
	{
		auto *w = new QWidget(this);
		auto *f = new QFormLayout(w);
		f->setRowWrapPolicy(QFormLayout::WrapLongRows);
		Bool(f, TR("Titles", "Box under the text"), "box");
		Color(f, TR("Titles", "Box colour"), "box_color");
		Bool(f, TR("Titles", "Gradient"), "box_gradient", TR("Titles", "From the box colour (left) to the second colour (right)"));
		Color(f, TR("Titles", "Second colour"), "box_color2");
		Int(f, TR("Titles", "Corner rounding"), "box_radius", 0, 200, TR("Titles", " px"));
		Int(f, TR("Titles", "Padding"), "box_padding", 0, 200, TR("Titles", " px"));
		Int(f, TR("Titles", "Box width"), "box_width", 0, 4000, TR("Titles", " px"), TR("Titles", "0 — as wide as the text"));
		Bool(f, TR("Titles", "Across the whole width (band)"), "full_width");
		Bool(f, TR("Titles", "Accent bar on the left"), "accent");
		Color(f, TR("Titles", "Accent colour"), "accent_color");
		return w;
	}

	QWidget *PlaceTab()
	{
		auto *w = new QWidget(this);
		auto *f = new QFormLayout(w);
		f->setRowWrapPolicy(QFormLayout::WrapLongRows);
		Choice(f, TR("Titles", "Place"), "position",
		       {{TR("Titles", "bottom left (lower third)"), 0},
			{TR("Titles", "bottom centre"), 1},
			{TR("Titles", "bottom right"), 2},
			{TR("Titles", "centre"), 3},
			{TR("Titles", "top left"), 4},
			{TR("Titles", "top centre"), 5},
			{TR("Titles", "top right (bug, clock)"), 6}});
		Int(f, TR("Titles", "Safe area"), "safe", 0, 25, TR("Titles", " %"),
		    TR("Titles", "Distance from the picture edges (5 % — the title-safe area of TV)"));
		Int(f, TR("Titles", "Shift right"), "offset_x", -4000, 4000, TR("Titles", " px"));
		Int(f, TR("Titles", "Shift down"), "offset_y", -4000, 4000, TR("Titles", " px"));
		const std::vector<std::pair<QString, int>> anims = {
			{TR("Titles", "none (cut)"), 0}, {TR("Titles", "fade"), 1}, {TR("Titles", "slide"), 2}, {TR("Titles", "wipe"), 3}};
		Choice(f, TR("Titles", "Comes in"), "anim_in", anims,
		       TR("Titles", "Plays when the title goes on air (program or an overlay channel) and with «title … in»"));
		Choice(f, TR("Titles", "Goes out"), "anim_out", anims,
		       TR("Titles", "Plays when its overlay channel is taken off (then the channel goes) and with «title … out»"));
		Int(f, TR("Titles", "Animation length"), "anim_ms", 40, 10000, TR("Titles", " ms"));
		return w;
	}

	QWidget *TimerTab()
	{
		auto *w = new QWidget(this);
		auto *f = new QFormLayout(w);
		f->setRowWrapPolicy(QFormLayout::WrapLongRows);
		auto *note = new QLabel(TR("Titles", "The timer is shown where the title or subtitle has {timer}."), w);
		note->setWordWrap(true);
		f->addRow(note);
		Choice(f, TR("Titles", "Mode"), "timer_mode",
		       {{TR("Titles", "countdown of a duration"), 0}, {TR("Titles", "countdown to a time of day"), 1}, {TR("Titles", "count up (stopwatch)"), 2}});
		auto *dur = new QLineEdit(QString::fromStdString(myobs::FormatTimer(obs_data_get_double(settings_, "timer_duration"), 0, true)), w);
		dur->setToolTip(TR("Titles", "mm:ss or hh:mm:ss, e.g. 05:00"));
		connect(dur, &QLineEdit::editingFinished, this, [this, dur]() {
			const double v = myobs::ParseTimerTime(dur->text().toStdString());
			if (v < 0)
				return;
			obs_data_set_double(settings_, "timer_duration", v);
			Apply();
		});
		f->addRow(TR("Titles", "Duration"), dur);
		Text(f, TR("Titles", "To the time"), "timer_target", TR("Titles", "hh:mm or hh:mm:ss, e.g. 19:00"));
		std::vector<std::pair<QString, int>> zones = {{TR("Titles", "the computer's time"), 99}};
		for (int h = -12; h <= 14; h++)
			zones.push_back({h == 5 ? TR("Titles", "UTC+5 (Almaty, Astana)") : QString("UTC%1%2").arg(h < 0 ? "−" : "+").arg(std::abs(h)), h});
		Choice(f, TR("Titles", "Time zone"), "timer_tz", zones);
		Choice(f, TR("Titles", "Format"), "timer_format",
		       {{TR("Titles", "auto (mm:ss, h:mm:ss)"), 0}, {"mm:ss", 1}, {"hh:mm:ss", 2}, {TR("Titles", "seconds"), 3}, {"mm:ss.t", 4}});
		Text(f, TR("Titles", "Text before"), "timer_prefix", TR("Titles", "e.g. «Start in »"));
		Text(f, TR("Titles", "Text after"), "timer_suffix");
		Int(f, TR("Titles", "Warning colour in the last"), "warn_sec", 0, 3600, TR("Titles", " s"), TR("Titles", "0 — no warning colour"));
		Color(f, TR("Titles", "Warning colour"), "warn_color");
		Choice(f, TR("Titles", "At zero"), "timer_end",
		       {{TR("Titles", "show 00:00"), 0}, {TR("Titles", "hide the title"), 1}, {TR("Titles", "count the overtime (+00:05)"), 2}});
		Bool(f, TR("Titles", "Start by itself when it goes on air"), "autostart");
		Choice(f, TR("Titles", "Clock {clock}"), "clock_format", {{"hh:mm:ss", 0}, {"hh:mm", 1}});
		/* the timer itself, live */
		timerLabel_ = new QLabel(w);
		timerLabel_->setObjectName("timerState");
		f->addRow(TR("Titles", "Now"), timerLabel_);
		auto *row = new QHBoxLayout();
		auto add = [this, row, w](const QString &text, myobs::TimerOp op, double v, const QString &tip) {
			auto *b = new QPushButton(text, w);
			b->setToolTip(tip);
			connect(b, &QPushButton::clicked, this, [this, op, v]() {
				myobs::TitleTimerControl(source_, op, v);
				UpdateTimerLabel();
			});
			row->addWidget(b);
		};
		add(TR("Titles", "▶ / ⏸"), myobs::TimerOp::Toggle, 0, TR("Titles", "Start / pause"));
		add(TR("Titles", "↺ Reset"), myobs::TimerOp::Reset, 0, TR("Titles", "Back to the duration, stopped"));
		add(TR("Titles", "−10 s"), myobs::TimerOp::Add, -10, TR("Titles", "10 seconds less"));
		add(TR("Titles", "+10 s"), myobs::TimerOp::Add, 10, TR("Titles", "10 seconds more"));
		row->addStretch(1);
		f->addRow("", row);
		UpdateTimerLabel();
		return w;
	}

	void UpdateTimerLabel()
	{
		if (!timerLabel_)
			return;
		myobs::TimerInfo info;
		if (!myobs::TitleTimerGet(source_, info))
			return;
		timerLabel_->setText(QString("%1  ·  %2").arg(QString::fromStdString(info.text),
							      info.running ? TR("Titles", "running") : info.finished ? TR("Titles", "ended") : TR("Titles", "stopped")));
	}

	obs_source_t *source_;
	OBSDataAutoRelease settings_;
	OBSDataAutoRelease backup_;
	QLabel *preview_ = nullptr;
	QComboBox *tpl_ = nullptr;
	QPlainTextEdit *titleEdit_ = nullptr;
	QPlainTextEdit *subEdit_ = nullptr;
	QTabWidget *tabs_ = nullptr;
	QLabel *timerLabel_ = nullptr;
	QTimer textTimer_, previewTimer_;
	std::vector<std::function<void()>> reload_;
};

/* «Изменить текст»: title and subtitle only; «Применить» puts it on air (smoothly) and keeps the window */
inline bool QuickEdit(QWidget *parent, obs_source_t *source, const QString &name)
{
	OBSDataAutoRelease s = obs_source_get_settings(source);
	QDialog d(parent);
	d.setWindowTitle(TR("Titles", "Text — %1").arg(name));
	d.setMinimumWidth(520);
	auto *f = new QFormLayout(&d);
	f->setRowWrapPolicy(QFormLayout::WrapLongRows);
	auto *title = new QPlainTextEdit(QString::fromUtf8(obs_data_get_string(s, "title")), &d);
	title->setFixedHeight(64);
	auto *sub = new QPlainTextEdit(QString::fromUtf8(obs_data_get_string(s, "subtitle")), &d);
	sub->setFixedHeight(48);
	f->addRow(TR("Titles", "Title"), title);
	f->addRow(TR("Titles", "Subtitle"), sub);
	auto *hint = new QLabel(TR("Titles", "The new text replaces the old one smoothly, also on air. Ctrl+Enter — apply."), &d);
	hint->setWordWrap(true);
	f->addRow(hint);
	auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel, &d);
	bb->button(QDialogButtonBox::Apply)->setText(TR("Titles", "Apply"));
	f->addRow(bb);
	auto apply = [&]() {
		const std::string sb = sub->toPlainText().toStdString();
		myobs::TitleSetText(source, title->toPlainText().toStdString(), &sb);
	};
	QObject::connect(bb, &QDialogButtonBox::accepted, &d, [&]() {
		apply();
		d.accept();
	});
	QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
	QObject::connect(bb->button(QDialogButtonBox::Apply), &QPushButton::clicked, &d, apply);
	auto *sc = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return), &d);
	QObject::connect(sc, &QShortcut::activated, &d, apply);
	return d.exec() == QDialog::Accepted;
}

/* the row on a title's tile: ✎ text; timers also ▶/⏸ ↺ −10 +10 and the time */
class TileRow : public QWidget {
public:
	TileRow(obs_source_t *source, bool timer, QWidget *parent) : QWidget(parent), source_(source)
	{
		auto *h = new QHBoxLayout(this);
		h->setContentsMargins(0, 0, 0, 0);
		h->setSpacing(3);
		auto make = [this, h](const QString &text, const QString &tip) {
			auto *b = new QPushButton(text, this);
			b->setObjectName("tileTitleBtn");
			b->setFixedHeight(20);
			b->ensurePolished();
			b->setMinimumWidth(b->fontMetrics().horizontalAdvance(text) + 12);
			b->setToolTip(tip);
			b->setFocusPolicy(Qt::NoFocus);
			h->addWidget(b);
			return b;
		};
		edit_ = make(TR("Titles", "✎ Text"), TR("Titles", "Change the text (on air it changes smoothly)"));
		connect(edit_, &QPushButton::clicked, this, [this]() {
			if (onEdit)
				onEdit();
		});
		if (timer) {
			play_ = make(QString::fromUtf8("▶"), TR("Titles", "Timer: start / pause"));
			connect(play_, &QPushButton::clicked, this, [this]() { Run("toggle"); });
			auto *reset = make(QString::fromUtf8("↺"), TR("Titles", "Timer: back to its duration (stopped)"));
			connect(reset, &QPushButton::clicked, this, [this]() { Run("reset"); });
			auto *minus = make(TR("Titles", "−10"), TR("Titles", "Timer: 10 seconds less"));
			connect(minus, &QPushButton::clicked, this, [this]() { Run("add", "-10"); });
			auto *plus = make(TR("Titles", "+10"), TR("Titles", "Timer: 10 seconds more"));
			connect(plus, &QPushButton::clicked, this, [this]() { Run("add", "10"); });
			timer_.setInterval(250);
			connect(&timer_, &QTimer::timeout, this, [this]() { Update(); });
			timer_.start();
			Update();
		}
		h->addStretch(1);
	}
	std::function<void()> onEdit;
	int input = -1; /* number from 0 (the command takes it from 1) */

private:
	void Run(const char *op, const char *value = nullptr)
	{
		myobs::CommandArgs a = {input + 1, op};
		if (value)
			a.push_back(std::string(value));
		myobs::Commands().Run("timer", a);
		Update();
	}
	void Update()
	{
		myobs::TimerInfo info;
		if (!play_ || !myobs::TitleTimerGet(source_, info))
			return;
		const QString t = QString::fromUtf8(info.running ? "⏸" : "▶");
		if (play_->text() != t)
			play_->setText(t);
		play_->setProperty("running", info.running);
	}
	obs_source_t *source_;
	QPushButton *edit_ = nullptr;
	QPushButton *play_ = nullptr;
	QTimer timer_;
};

/* ---- commands (appcommands.hpp registers them) ---- */

/* timer <input> start|pause|toggle|reset|set <time>|add <s> */
inline bool TimerCommand(myobs::Switcher *sw, int index, const myobs::CommandArgs &a)
{
	obs_source_t *s = sw->InputSource(index);
	if (index < 0 || !myobs::IsTitle(s))
		return false;
	const QString op = QString::fromStdString(myobs::ArgText(a, 1, "toggle")).toLower();
	if (op == "start" || op == "play")
		return myobs::TitleTimerControl(s, myobs::TimerOp::Start);
	if (op == "pause" || op == "stop")
		return myobs::TitleTimerControl(s, myobs::TimerOp::Pause);
	if (op == "toggle")
		return myobs::TitleTimerControl(s, myobs::TimerOp::Toggle);
	if (op == "reset")
		return myobs::TitleTimerControl(s, myobs::TimerOp::Reset);
	if (op == "set") {
		const double v = myobs::ParseTimerTime(myobs::ArgText(a, 2));
		return v >= 0 && myobs::TitleTimerControl(s, myobs::TimerOp::Set, v);
	}
	if (op == "add") {
		const double v = myobs::ArgNumber(a, 2, std::nan(""));
		return !std::isnan(v) && myobs::TitleTimerControl(s, myobs::TimerOp::Add, v);
	}
	return false;
}

/* title <input> in|out|toggle|text <title> [subtitle] */
inline bool TitleCommand(myobs::Switcher *sw, int index, const myobs::CommandArgs &a)
{
	obs_source_t *s = sw->InputSource(index);
	if (index < 0 || !myobs::IsTitle(s))
		return false;
	const QString op = QString::fromStdString(myobs::ArgText(a, 1, "toggle")).toLower();
	if (op == "in" || op == "show")
		myobs::TitleShow(s, true);
	else if (op == "out" || op == "hide")
		myobs::TitleShow(s, false);
	else if (op == "toggle")
		myobs::TitleShow(s, !myobs::TitleShown(s));
	else if (op == "text" && a.size() >= 3) {
		const std::string sub = myobs::ArgText(a, 3);
		return myobs::TitleSetText(s, myobs::ArgText(a, 2), a.size() >= 4 ? &sub : nullptr);
	} else
		return false;
	return true;
}

} // namespace titlesui
