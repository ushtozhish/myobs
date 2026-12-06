/* «Титр» and «Таймер» inputs (core/titles.hpp): the editor window, quick text edit from the tile,
 * the tile's control row (Текст, timer play/pause, reset, −10 +10; drawn icons), the commands «timer» and «title».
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
#include "glyphs.hpp"
#include "gradient_ui.hpp"

#include <QCheckBox>
#include <QDial>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainterPath>
#include <QSlider>
#include <QStyle>
#include <QtMath>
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

/* the colour field and the gradient editor are shared with the «Цвет» input (gradient_ui.hpp) */
using gradui::FromAbgr;
using gradui::ToAbgr;
using gradui::ColorField;
using gradui::Checker;
using gradui::GradientEditor;

inline QString TemplateName(const char *id)
{
	for (const myobs::TitleTemplate &t : myobs::TitleTemplates())
		if (std::string(t.id) == id)
			return QCoreApplication::translate("Titles", t.name);
	return QString::fromUtf8(id);
}

/* what the editor's picture shows under the title: the program without overlays (main.cpp sets it) */
inline std::function<obs_source_t *()> &PreviewBackground()
{
	static std::function<obs_source_t *()> f;
	return f;
}

/* a source rendered into an image (premultiplied RGBA) over a checkerboard (or over the picture of
 * `background`): the editor's preview */
inline QImage Picture(obs_source_t *source, int w, int h, obs_source_t *background = nullptr)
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
		if (background)
			obs_source_video_render(background);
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

/* the picture of the editor: the title over the program (without overlays), at the project's aspect.
 * Drag the box — it moves (snaps to the edges, the safe areas 90 % / 80 % and the centre lines; Shift —
 * one axis only); corners — the whole title larger / smaller; the side handles — the box width.
 * Arrow keys — 1 px, Shift + arrows — 10 px. The offsets are the «Shift right / down» fields. */
class TitlePreview : public QWidget {
public:
	TitlePreview(obs_source_t *source, obs_data_t *settings, QWidget *parent) : QWidget(parent), source_(source), settings_(settings)
	{
		setFocusPolicy(Qt::StrongFocus);
		setProperty("myobsNavKeys", true); /* arrows move the selected layer, not the Preview clip */
		setMouseTracking(true);
		setToolTip(TR("Titles", "Drag the title to place it (it snaps to the edges, safe areas and centre lines; Shift — one axis). "
					"Corners — size, side handles — box width. Arrows — 1 px, Shift + arrows — 10 px."));
		fast_.setInterval(40);
		connect(&fast_, &QTimer::timeout, this, [this]() { Refresh(); });
	}
	std::function<void()> onApply;   /* the settings go to the title */
	std::function<void()> onMoved;   /* the offsets changed (the numeric fields follow) */
	std::function<void()> onResized; /* the sizes changed (after the drag) */
	void Refresh()
	{
		Canvas();
		const qreal dpr = devicePixelRatioF();
		const int w = std::max(16, (int)std::lround(width() * dpr)), h = std::max(9, (int)std::lround(height() * dpr));
		obs_source_t *bg = PreviewBackground() ? PreviewBackground()() : nullptr;
		pic_ = Picture(source_, w, h, bg);
		pic_.setDevicePixelRatio(dpr);
		update();
	}

protected:
	enum Part { None, MoveBox, CornerTL, CornerTR, CornerBL, CornerBR, SideL, SideR };
	void Canvas()
	{
		obs_video_info ovi = {};
		if (obs_get_video_info(&ovi) && ovi.base_width && ovi.base_height) {
			cw_ = ovi.base_width;
			ch_ = ovi.base_height;
		}
	}
	qreal S() const { return (qreal)width() / std::max<uint32_t>(1, cw_); }
	float Scale() const { return (float)std::min(cw_, ch_) / 1080.0f; }
	QRectF BoxView() const
	{
		float x = 0, y = 0, w = 0, h = 0;
		if (drag_ == MoveBox && haveDragBox_) {
			x = dragBox_.x();
			y = dragBox_.y();
			w = start_.boxW;
			h = start_.boxH;
		} else {
			myobs::TitleBoxRect(source_, x, y, w, h);
		}
		const qreal s = S();
		return QRectF(x * s, y * s, w * s, h * s);
	}
	QVector<QPair<Part, QRectF>> Handles() const
	{
		const QRectF b = BoxView();
		const qreal k = 5;
		QVector<QPair<Part, QRectF>> v;
		if (b.width() <= 0)
			return v;
		auto at = [k](QPointF p) { return QRectF(p.x() - k, p.y() - k, 2 * k, 2 * k); };
		v.push_back({CornerTL, at(b.topLeft())});
		v.push_back({CornerTR, at(b.topRight())});
		v.push_back({CornerBL, at(b.bottomLeft())});
		v.push_back({CornerBR, at(b.bottomRight())});
		if (!obs_data_get_bool(settings_, "full_width")) {
			v.push_back({SideL, at(QPointF(b.left(), b.center().y()))});
			v.push_back({SideR, at(QPointF(b.right(), b.center().y()))});
		}
		return v;
	}
	Part Hit(QPointF pos) const
	{
		for (const auto &h : Handles())
			if (h.second.adjusted(-3, -3, 3, 3).contains(pos))
				return h.first;
		return BoxView().contains(pos) ? MoveBox : None;
	}
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		if (pic_.isNull())
			Checker(p, rect());
		else
			p.drawImage(QRectF(rect()), pic_);
		p.setRenderHint(QPainter::Antialiasing, true);
		const qreal W = width(), H = height();
		/* guides: the safe areas 90 % (action) and 80 % (titles), the centre lines */
		p.setPen(QPen(QColor(255, 255, 255, 70), 1, Qt::DashLine));
		p.setBrush(Qt::NoBrush);
		p.drawRect(QRectF(W * 0.05, H * 0.05, W * 0.9, H * 0.9));
		p.setPen(QPen(QColor(255, 255, 255, 45), 1, Qt::DotLine));
		p.drawRect(QRectF(W * 0.10, H * 0.10, W * 0.8, H * 0.8));
		p.setPen(QPen(QColor(255, 255, 255, 40), 1));
		p.drawLine(QPointF(W / 2, 0), QPointF(W / 2, H));
		p.drawLine(QPointF(0, H / 2), QPointF(W, H / 2));
		/* the snap guides of this drag */
		if (drag_ == MoveBox) {
			p.setPen(QPen(QColor("#f28c1e"), 1.5));
			if (snapX_ >= 0)
				p.drawLine(QPointF(snapX_ * S(), 0), QPointF(snapX_ * S(), H));
			if (snapY_ >= 0)
				p.drawLine(QPointF(0, snapY_ * S()), QPointF(W, snapY_ * S()));
		}
		const QRectF b = BoxView();
		if (b.width() > 0) {
			const bool active = hasFocus() || drag_ != None || hover_ != None;
			p.setPen(QPen(active ? QColor("#3a8ee6") : QColor(58, 142, 230, 150), active ? 1.5 : 1));
			p.drawRect(b);
			if (active) {
				p.setBrush(QColor("#ffffff"));
				p.setPen(QPen(QColor("#1b5fa8"), 1));
				for (const auto &h : Handles())
					p.drawRect(h.second);
			}
		}
	}
	void mousePressEvent(QMouseEvent *ev) override
	{
		setFocus();
		const Part part = Hit(ev->position());
		if (part == None || ev->button() != Qt::LeftButton)
			return;
		Canvas();
		drag_ = part;
		press_ = ev->position();
		start_ = {};
		myobs::TitleBoxRect(source_, start_.boxX, start_.boxY, start_.boxW, start_.boxH);
		start_.offsetX = (int)obs_data_get_int(settings_, "offset_x");
		start_.offsetY = (int)obs_data_get_int(settings_, "offset_y");
		start_.cw = cw_;
		start_.ch = ch_;
		for (int i = 0; i < 5; i++)
			sizes0_[i] = (int)obs_data_get_int(settings_, kSizeKeys[i]);
		haveDragBox_ = false;
		snapX_ = snapY_ = -1;
		fast_.start();
	}
	void mouseMoveEvent(QMouseEvent *ev) override
	{
		if (drag_ == None) {
			const Part h = Hit(ev->position());
			if (h != hover_) {
				hover_ = h;
				update();
			}
			setCursor(h == MoveBox ? Qt::SizeAllCursor
				  : h == CornerTL || h == CornerBR ? Qt::SizeFDiagCursor
				  : h == CornerTR || h == CornerBL ? Qt::SizeBDiagCursor
				  : h == SideL || h == SideR ? Qt::SizeHorCursor
				  : Qt::ArrowCursor);
			return;
		}
		const qreal s = S();
		const float dx = (float)((ev->position().x() - press_.x()) / s), dy = (float)((ev->position().y() - press_.y()) / s);
		if (drag_ == MoveBox) {
			const myobs::TitleDragResult r = myobs::TitleDragMove(start_, dx, dy, (float)(8.0 / s), ev->modifiers() & Qt::ShiftModifier);
			dragBox_ = QPointF(r.boxX, r.boxY);
			haveDragBox_ = true;
			snapX_ = r.snapX;
			snapY_ = r.snapY;
			SetOffsets(r.offsetX, r.offsetY);
		} else if (drag_ == SideL || drag_ == SideR) {
			const float sign = drag_ == SideR ? 1.0f : -1.0f;
			const int bw = (int)std::lround(std::max(0.0f, (start_.boxW + sign * dx) / Scale()));
			obs_data_set_int(settings_, "box_width", bw);
			Apply();
		} else {
			/* corners: the whole title larger / smaller (texts, padding, rounding, width) */
			const float sx = drag_ == CornerTR || drag_ == CornerBR ? 1.0f : -1.0f;
			const float sy = drag_ == CornerBL || drag_ == CornerBR ? 1.0f : -1.0f;
			const float kx = (start_.boxW + sx * dx) / std::max(1.0f, start_.boxW);
			const float ky = (start_.boxH + sy * dy) / std::max(1.0f, start_.boxH);
			const float k = std::clamp(std::fabs(kx - 1.0f) > std::fabs(ky - 1.0f) ? kx : ky, 0.2f, 6.0f);
			for (int i = 0; i < 5; i++)
				obs_data_set_int(settings_, kSizeKeys[i], i == 4 && sizes0_[i] == 0 ? 0 : std::max(i < 2 ? 8 : 0, (int)std::lround(sizes0_[i] * k)));
			Apply();
		}
		update();
	}
	void mouseReleaseEvent(QMouseEvent *) override
	{
		if (drag_ == None)
			return;
		const bool sized = drag_ != MoveBox;
		drag_ = None;
		haveDragBox_ = false;
		fast_.stop();
		if (sized && onResized)
			onResized();
		Refresh();
	}
	void keyPressEvent(QKeyEvent *ev) override
	{
		const int step = ev->modifiers() & Qt::ShiftModifier ? 10 : 1;
		int x = (int)obs_data_get_int(settings_, "offset_x"), y = (int)obs_data_get_int(settings_, "offset_y");
		switch (ev->key()) {
		case Qt::Key_Left: x -= step; break;
		case Qt::Key_Right: x += step; break;
		case Qt::Key_Up: y -= step; break;
		case Qt::Key_Down: y += step; break;
		default: QWidget::keyPressEvent(ev); return;
		}
		SetOffsets(x, y);
		QTimer::singleShot(60, this, [this]() { Refresh(); });
	}
	void focusInEvent(QFocusEvent *e) override { QWidget::focusInEvent(e); update(); }
	void focusOutEvent(QFocusEvent *e) override { QWidget::focusOutEvent(e); update(); }
	void leaveEvent(QEvent *) override
	{
		hover_ = None;
		update();
	}

private:
	void SetOffsets(int x, int y)
	{
		obs_data_set_int(settings_, "offset_x", std::clamp(x, -4000, 4000));
		obs_data_set_int(settings_, "offset_y", std::clamp(y, -4000, 4000));
		Apply();
		if (onMoved)
			onMoved();
	}
	void Apply()
	{
		if (onApply)
			onApply();
	}
	static constexpr const char *kSizeKeys[5] = {"title_size", "sub_size", "box_padding", "box_radius", "box_width"};
	obs_source_t *source_;
	obs_data_t *settings_;
	QImage pic_;
	uint32_t cw_ = 1920, ch_ = 1080;
	Part drag_ = None, hover_ = None;
	QPointF press_;
	myobs::TitleDragStart start_;
	int sizes0_[5] = {};
	QPointF dragBox_;
	bool haveDragBox_ = false;
	float snapX_ = -1, snapY_ = -1;
	QTimer fast_;
};

/* ---- the editor ---- */

/* the editor of a title made before the Title Designer (kept: the designer converts such titles) */
class LegacyTitleEditor : public QDialog {
public:
	LegacyTitleEditor(obs_source_t *source, const QString &title, QWidget *parent) : QDialog(parent), source_(source)
	{
		setWindowTitle(title);
		settings_ = obs_source_get_settings(source_);
		backup_ = obs_data_create();
		obs_data_apply(backup_, settings_);

		auto *root = new QHBoxLayout(this);
		/* left: the picture and the texts (what is changed most) */
		auto *left = new QVBoxLayout();
		preview_ = new TitlePreview(source_, settings_, this);
		preview_->setFixedSize(kPreviewW, PreviewH());
		preview_->onApply = [this]() { Apply(); };
		preview_->onMoved = [this]() { SyncOffsets(); };
		preview_->onResized = [this]() { Reload(); };
		left->addWidget(preview_);
		auto *hint = new QLabel(TR("Titles", "Drag the title on the picture to place it; corners — size. Arrows — 1 px, Shift — 10 px."), this);
		hint->setObjectName("titleHint");
		hint->setWordWrap(true);
		hint->setMaximumWidth(kPreviewW);
		left->addWidget(hint);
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
		resize(1220, 720);
	}

	void ShowTab(int i) { tabs_->setCurrentIndex(i); }
	void RefreshPreview()
	{
		preview_->Refresh();
		if (gradient_) {
			float x, y, w, h;
			if (myobs::TitleBoxRect(source_, x, y, w, h) && h > 0)
				gradient_->SetBoxAspect(w / h);
		}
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
	static constexpr int kPreviewW = 560;
	static int PreviewH()
	{
		obs_video_info ovi = {};
		if (obs_get_video_info(&ovi) && ovi.base_width)
			return std::clamp((int)((long long)kPreviewW * ovi.base_height / ovi.base_width), 150, 640);
		return kPreviewW * 9 / 16;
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

	/* the offset fields follow a drag on the picture */
	void SyncOffsets()
	{
		if (offX_) {
			QSignalBlocker b(offX_);
			offX_->setValue((int)obs_data_get_int(settings_, "offset_x"));
		}
		if (offY_) {
			QSignalBlocker b(offY_);
			offY_->setValue((int)obs_data_get_int(settings_, "offset_y"));
		}
	}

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
	ColorField *Color(QFormLayout *f, const QString &label, const char *key)
	{
		auto *b = new ColorField(FromAbgr(obs_data_get_int(settings_, key)), f->parentWidget());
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
		auto *grad = Bool(f, TR("Titles", "Gradient"), "box_gradient",
				  TR("Titles", "The box (or the band across the width) in a gradient: type, direction and colour stops below"));
		gradient_ = new GradientEditor(w);
		gradient_->SetGradient(myobs::ReadTitleGradient(settings_));
		gradient_->onChanged = [this](const myobs::TitleGradient &g) {
			myobs::WriteTitleGradient(settings_, g);
			Apply();
		};
		gradient_->setVisible(grad->isChecked());
		connect(grad, &QCheckBox::toggled, gradient_, &QWidget::setVisible);
		reload_.push_back([this, grad]() {
			gradient_->SetGradient(myobs::ReadTitleGradient(settings_));
			gradient_->setVisible(grad->isChecked());
		});
		f->addRow(gradient_);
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
		offX_ = Int(f, TR("Titles", "Shift right"), "offset_x", -4000, 4000, TR("Titles", " px"),
			    TR("Titles", "Easier: drag the title on the picture"));
		offY_ = Int(f, TR("Titles", "Shift down"), "offset_y", -4000, 4000, TR("Titles", " px"),
			    TR("Titles", "Easier: drag the title on the picture"));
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
			return b;
		};
		const QColor ic("#d8dade");
		add(TR("Titles", "Start / pause"), myobs::TimerOp::Toggle, 0, TR("Titles", "Start / pause"))->setIcon(glyphs::Icon(glyphs::G::Play, ic));
		add(TR("Titles", "Reset"), myobs::TimerOp::Reset, 0, TR("Titles", "Back to the duration, stopped"))->setIcon(glyphs::Icon(glyphs::G::Reset, ic));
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
	TitlePreview *preview_ = nullptr;
	GradientEditor *gradient_ = nullptr;
	QSpinBox *offX_ = nullptr, *offY_ = nullptr;
	QComboBox *tpl_ = nullptr;
	QPlainTextEdit *titleEdit_ = nullptr;
	QPlainTextEdit *subEdit_ = nullptr;
	QTabWidget *tabs_ = nullptr;
	QLabel *timerLabel_ = nullptr;
	QTimer textTimer_, previewTimer_;
	std::vector<std::function<void()>> reload_;
};

/* «Изменить текст»: title and subtitle only; «Применить» puts it on air (smoothly) and keeps the window */
/* «Текст» of a designer title: every data field, and the rows (previous / next / the list) */
inline bool FieldsEdit(QWidget *parent, obs_source_t *source, const QString &name)
{
	const std::vector<myobs::TitleFieldValue> fields = myobs::TitleFields(source);
	QDialog d(parent);
	d.setWindowTitle(TR("Titles", "Text — %1").arg(name));
	d.setMinimumWidth(520);
	auto *f = new QFormLayout(&d);
	f->setRowWrapPolicy(QFormLayout::WrapLongRows);
	std::vector<QPlainTextEdit *> edits;
	for (const myobs::TitleFieldValue &fv : fields) {
		auto *e = new QPlainTextEdit(QString::fromStdString(fv.value), &d);
		e->setFixedHeight(e->fontMetrics().lineSpacing() * 2 + 14);
		f->addRow(QString::fromStdString(fv.name), e);
		edits.push_back(e);
	}
	if (fields.empty()) {
		auto *none = new QLabel(TR("Titles", "This title has no data fields: give a text layer a field name in the designer («Properties»)."), &d);
		none->setWordWrap(true);
		f->addRow(none);
	}
	const myobs::title::Doc doc = myobs::TitleDocument(source);
	QComboBox *rows = nullptr;
	if (!doc.data.rows.empty()) {
		auto *rowLine = new QHBoxLayout();
		auto *prev = new QPushButton(TR("Titles", "◀ Previous"), &d);
		rows = new QComboBox(&d);
		for (size_t r = 0; r < doc.data.rows.size(); r++) {
			QStringList cells;
			for (const std::string &c : doc.data.rows[r])
				if (!c.empty())
					cells << QString::fromStdString(c);
			rows->addItem(QString("%1. %2").arg(r + 1).arg(cells.join(" · ")));
		}
		rows->setCurrentIndex(std::max(0, myobs::TitleCurrentRow(source)));
		auto *next = new QPushButton(TR("Titles", "Next ▶"), &d);
		rowLine->addWidget(prev);
		rowLine->addWidget(rows, 1);
		rowLine->addWidget(next);
		f->addRow(TR("Titles", "Row"), rowLine);
		auto reload = [&d, source, &edits]() {
			const std::vector<myobs::TitleFieldValue> now = myobs::TitleFields(source);
			for (size_t i = 0; i < now.size() && i < edits.size(); i++) {
				QSignalBlocker b(edits[i]);
				edits[i]->setPlainText(QString::fromStdString(now[i].value));
			}
			(void)d;
		};
		/* the row goes on air at once (as the commands title/next, title/prev) */
		QObject::connect(prev, &QPushButton::clicked, &d, [source, rows, reload]() {
			myobs::TitleSelectRow(source, "prev");
			QSignalBlocker b(rows);
			rows->setCurrentIndex(std::max(0, myobs::TitleCurrentRow(source)));
			reload();
		});
		QObject::connect(next, &QPushButton::clicked, &d, [source, rows, reload]() {
			myobs::TitleSelectRow(source, "next");
			QSignalBlocker b(rows);
			rows->setCurrentIndex(std::max(0, myobs::TitleCurrentRow(source)));
			reload();
		});
		QObject::connect(rows, &QComboBox::currentIndexChanged, &d, [source, reload](int i) {
			myobs::TitleSelectRow(source, std::to_string(i + 1));
			reload();
		});
	}
	auto *hint = new QLabel(TR("Titles", "The new text replaces the old one smoothly, also on air. Ctrl+Enter — apply."), &d);
	hint->setWordWrap(true);
	f->addRow(hint);
	auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel, &d);
	bb->button(QDialogButtonBox::Apply)->setText(TR("Titles", "Apply"));
	f->addRow(bb);
	auto apply = [&]() {
		for (size_t i = 0; i < fields.size() && i < edits.size(); i++)
			myobs::TitleSetField(source, fields[i].name, edits[i]->toPlainText().toStdString());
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

inline bool QuickEdit(QWidget *parent, obs_source_t *source, const QString &name)
{
	if (myobs::TitleIsDoc(source))
		return FieldsEdit(parent, source, name);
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

/* the row on a title's tile: text; timers also play/pause, reset, −10 +10 */
class TileRow : public QWidget {
public:
	TileRow(obs_source_t *source, bool timer, QWidget *parent) : QWidget(parent), source_(source)
	{
		setObjectName("titleTileRow");
		auto *h = new QHBoxLayout(this);
		h->setContentsMargins(0, 0, 0, 0);
		h->setSpacing(3);
		/* the glyphs are drawn (glyphs.hpp): a font without ▶ ⏸ ↺ showed empty boxes */
		auto make = [this, h](const QString &text, const QString &tip, int glyph = -1) {
			auto *b = new QPushButton(text, this);
			b->setObjectName("tileTitleBtn");
			b->setFixedHeight(22);
			b->ensurePolished();
			if (glyph >= 0) {
				glyphs::Set(b, (glyphs::G)glyph, 12, QColor("#e6e8eb"));
				b->setMinimumWidth(28);
			} else {
				b->setMinimumWidth(b->fontMetrics().horizontalAdvance(text) + 14);
			}
			b->setToolTip(tip);
			b->setFocusPolicy(Qt::NoFocus);
			h->addWidget(b);
			return b;
		};
		edit_ = make(TR("Titles", "Text"), TR("Titles", "Change the text (on air it changes smoothly)"));
		edit_->setIcon(glyphs::Icon(glyphs::G::Pencil, QColor("#e6e8eb")));
		edit_->setIconSize(QSize(11, 11));
		edit_->setMinimumWidth(edit_->fontMetrics().horizontalAdvance(edit_->text()) + 32);
		connect(edit_, &QPushButton::clicked, this, [this]() {
			if (onEdit)
				onEdit();
		});
		if (timer) {
			play_ = make(QString(), TR("Titles", "Timer: start / pause"), (int)glyphs::G::Play);
			connect(play_, &QPushButton::clicked, this, [this]() { Run("toggle"); });
			auto *reset = make(QString(), TR("Titles", "Timer: back to its duration (stopped)"), (int)glyphs::G::Reset);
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
		if (playShown_ != (int)info.running) {
			playShown_ = (int)info.running;
			glyphs::Set(play_, info.running ? glyphs::G::Pause : glyphs::G::Play, 12, QColor("#e6e8eb"));
			play_->setProperty("running", info.running);
			play_->style()->unpolish(play_);
			play_->style()->polish(play_);
		}
	}
	obs_source_t *source_;
	QPushButton *edit_ = nullptr;
	QPushButton *play_ = nullptr;
	int playShown_ = -1;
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

/* title/set <input> <field> <text> - a data field of a designer title */
inline bool FieldCommand(myobs::Switcher *sw, int index, const myobs::CommandArgs &a)
{
	obs_source_t *s = sw->InputSource(index);
	if (index < 0 || !myobs::IsTitle(s) || a.size() < 2)
		return false;
	return myobs::TitleSetField(s, myobs::ArgText(a, 1), myobs::ArgText(a, 2));
}

/* title/next|prev <input>, title/row <input> <n|first|last> - the data rows of a designer title */
inline bool RowCommand(myobs::Switcher *sw, int index, const std::string &op)
{
	obs_source_t *s = sw->InputSource(index);
	if (index < 0 || !myobs::IsTitle(s))
		return false;
	return myobs::TitleSelectRow(s, op);
}

} // namespace titlesui

/* the Title Designer: titlesui::TitleEditor, the window of every «Титр» / «Таймер» input */
#include "titledesigner.hpp"
