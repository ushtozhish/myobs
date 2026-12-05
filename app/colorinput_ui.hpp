/* «Цвет» input (core/colorsource.hpp): its window — «Сплошной» (a swatch with its opacity, a screen
 * eyedropper, the last colours used) or «Градиент» (the titles' gradient editor, gradient_ui.hpp, plus
 * ready-made gradients), with a small live picture of the input. Changes show at once (tile, Preview, on
 * air); «Отмена» puts back what it was. Opened right after «+ Источники → Цвет». */
#pragma once

#include "i18n.hpp"
#include "gradient_ui.hpp"
#include "props.hpp"
#include "sourcegrab.hpp"

#include "colorsource.hpp"

#include <obs.hpp>

#include <QButtonGroup>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>
#include <vector>

namespace colorinputui {

constexpr int kRecentMax = 12;

/* the last colours used (all projects), newest first, "#AARRGGBB" */
inline QStringList Recent()
{
	return QSettings().value("colorinput/recent").toStringList();
}

inline void AddRecent(const QColor &c)
{
	if (!c.isValid())
		return;
	QStringList l = Recent();
	const QString key = c.name(QColor::HexArgb).toUpper();
	l.removeAll(key);
	l.prepend(key);
	while (l.size() > kRecentMax)
		l.removeLast();
	QSettings().setValue("colorinput/recent", l);
}

/* a new input: the colour used last (opaque black the first time) */
inline void NewSettings(obs_data_t *s)
{
	myobs::ColorFill f;
	const QStringList r = Recent();
	if (!r.isEmpty() && QColor(r.first()).isValid())
		f.color = (uint32_t)gradui::ToAbgr(QColor(r.first()));
	f.gradient = myobs::DefaultColorGradient(f.color);
	myobs::WriteColorFill(s, f);
}

/* «Цвет #1E3A5F» / «Градиент #1E3A5F» */
inline QString AutoName(obs_source_t *source)
{
	OBSDataAutoRelease s = obs_source_get_settings(source);
	const myobs::ColorFill f = myobs::ReadColorFill(s);
	if (f.mode == myobs::ColorMode::Gradient && !f.gradient.stops.empty())
		return TR("ColorInput", "Gradient %1").arg(gradui::FromAbgr(f.gradient.stops.front().color).name());
	return TR("Inputs", "Colour %1").arg(gradui::FromAbgr(f.color).name());
}

/* the input's picture (SourceGrab, ~15 fps) over a checkerboard: opacity is seen */
class Preview : public QWidget {
public:
	Preview(obs_source_t *source, QWidget *parent) : QWidget(parent)
	{
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		const double aspect = ovi.base_width && ovi.base_height ? (double)ovi.base_width / ovi.base_height : 16.0 / 9.0;
		const int longSide = 200;
		const QSize sz = aspect >= 1.0 ? QSize(longSide, (int)std::lround(longSide / aspect)) : QSize((int)std::lround(longSide * aspect), longSide);
		setFixedSize(sz);
		setObjectName("colorPreview");
		setToolTip(TR("ColorInput", "The input as it is now (live)"));
		grab_ = new SourceGrab(this, (uint32_t)sz.width() * 2, (uint32_t)sz.height() * 2, 2);
		grab_->onFrame = [this](const QImage &img) {
			img_ = img;
			update();
		};
		grab_->SetSource(source);
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		const QRectF r(0, 0, width(), height());
		gradui::Checker(p, r, 8);
		if (!img_.isNull())
			p.drawImage(r, img_);
		p.setPen(QPen(QColor("#5c6168"), 1));
		p.setBrush(Qt::NoBrush);
		p.drawRect(r.adjusted(0.5, 0.5, -0.5, -0.5));
	}

private:
	SourceGrab *grab_ = nullptr;
	QImage img_;
};

/* the window of a «Цвет» input */
class ColorDialog : public QDialog {
public:
	ColorDialog(obs_source_t *source, const QString &title, QWidget *parent) : QDialog(parent), source_(source)
	{
		setWindowTitle(title);
		setObjectName("colorInputDialog");
		{
			OBSDataAutoRelease s = obs_source_get_settings(source);
			original_ = QByteArray(obs_data_get_json(s));
			fill_ = myobs::ReadColorFill(s);
		}
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		const uint32_t pw = ovi.base_width ? ovi.base_width : 1920, ph = ovi.base_height ? ovi.base_height : 1080;

		auto *v = new QVBoxLayout(this);
		v->setSpacing(10);

		/* top: the live picture; the fill (solid / gradient), the size */
		auto *top = new QHBoxLayout();
		top->setSpacing(12);
		top->addWidget(new Preview(source, this), 0, Qt::AlignTop);
		auto *side = new QVBoxLayout();
		side->setSpacing(6);
		auto *fillLabel = new QLabel(TR("ColorInput", "Fill"), this);
		fillLabel->setWordWrap(true);
		side->addWidget(fillLabel);
		auto *modes = new QHBoxLayout();
		modes->setSpacing(0);
		solidBtn_ = new QPushButton(TR("ColorInput", "Solid"), this);
		solidBtn_->setObjectName("colorModeSolid");
		solidBtn_->setToolTip(TR("ColorInput", "One colour over the whole frame, with its opacity"));
		gradBtn_ = new QPushButton(TR("ColorInput", "Gradient"), this);
		gradBtn_->setObjectName("colorModeGradient");
		gradBtn_->setToolTip(TR("ColorInput", "Colours flowing into each other: linear, radial, diamond, conic; 2–8 colour stops"));
		auto *group = new QButtonGroup(this);
		for (QPushButton *b : {solidBtn_, gradBtn_}) {
			b->setCheckable(true);
			/* the chosen mode is lit (the theme has no look of its own for a checked button) */
			b->setStyleSheet("QPushButton { padding: 4px 12px; }"
					 "QPushButton:checked { background: #f28c1e; color: #111; border: 1px solid #f28c1e; font-weight: bold; }");
			b->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
			group->addButton(b);
			modes->addWidget(b);
		}
		modes->addStretch(1);
		side->addLayout(modes);
		auto *size = new QLabel(TR("ColorInput", "Size: as the project, %1 × %2. Use it as a background for layers, in overlays, on screens and in NDI.")
						.arg(pw)
						.arg(ph),
					this);
		size->setObjectName("colorSize");
		size->setWordWrap(true);
		size->setMinimumWidth(220);
		side->addWidget(size);
		side->addStretch(1);
		top->addLayout(side, 1);
		v->addLayout(top);

		/* «Сплошной» */
		solidPage_ = new QWidget(this);
		auto *sf = new QFormLayout(solidPage_);
		sf->setContentsMargins(0, 0, 0, 0);
		sf->setRowWrapPolicy(QFormLayout::DontWrapRows);
		color_ = new gradui::ColorField(gradui::FromAbgr(fill_.color), solidPage_, true);
		color_->setObjectName("colorField");
		sf->addRow(RowLabel(TR("ColorInput", "Colour"), solidPage_), color_);
		recentBox_ = new QWidget(solidPage_);
		recentBox_->setObjectName("colorRecent");
		recentLay_ = new QHBoxLayout(recentBox_);
		recentLay_->setContentsMargins(0, 0, 0, 0);
		recentLay_->setSpacing(4);
		sf->addRow(RowLabel(TR("ColorInput", "Recent colours"), solidPage_), recentBox_);
		v->addWidget(solidPage_);

		/* «Градиент» */
		gradPage_ = new QWidget(this);
		auto *gv = new QVBoxLayout(gradPage_);
		gv->setContentsMargins(0, 0, 0, 0);
		gv->setSpacing(8);
		auto *pf = new QFormLayout();
		pf->setContentsMargins(0, 0, 0, 0);
		auto *presets = new QWidget(gradPage_);
		auto *ph2 = new QHBoxLayout(presets);
		ph2->setContentsMargins(0, 0, 0, 0);
		ph2->setSpacing(6);
		for (const myobs::ColorPreset &pr : myobs::ColorPresets()) {
			auto *b = new QPushButton(QCoreApplication::translate("ColorInput", pr.name), presets);
			b->setObjectName(QString("colorPreset_%1").arg(pr.id));
			b->setToolTip(TR("ColorInput", "The geometry of this gradient with the first and last colour you have"));
			b->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
			const std::string id = pr.id;
			connect(b, &QPushButton::clicked, this, [this, id]() {
				fill_.gradient = myobs::ApplyColorPreset(fill_.gradient, id);
				gradient_->SetGradient(fill_.gradient);
				Apply();
			});
			ph2->addWidget(b);
		}
		ph2->addStretch(1);
		pf->addRow(RowLabel(TR("ColorInput", "Ready-made"), gradPage_), presets);
		gv->addLayout(pf);
		gradient_ = new gradui::GradientEditor(gradPage_);
		gradient_->setObjectName("colorGradient");
		gradient_->SetBoxAspect((float)pw / (float)ph);
		gradient_->SetGradient(fill_.gradient);
		gv->addWidget(gradient_);
		v->addWidget(gradPage_);

		auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
		v->addWidget(buttons);
		connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
		connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

		color_->onChanged = [this](const QColor &c) {
			fill_.color = (uint32_t)gradui::ToAbgr(c);
			Apply();
		};
		gradient_->onChanged = [this](const myobs::Gradient &g) {
			fill_.gradient = g;
			Apply();
		};
		connect(solidBtn_, &QPushButton::clicked, this, [this]() { SetMode(myobs::ColorMode::Solid, true); });
		connect(gradBtn_, &QPushButton::clicked, this, [this]() { SetMode(myobs::ColorMode::Gradient, true); });
		FillRecent();
		SetMode(fill_.mode, false);
	}

	/* the demo and the tests: show a mode as the operator's click does */
	void SetMode(myobs::ColorMode m, bool apply)
	{
		const bool changed = fill_.mode != m;
		fill_.mode = m;
		solidBtn_->setChecked(m == myobs::ColorMode::Solid);
		gradBtn_->setChecked(m == myobs::ColorMode::Gradient);
		solidPage_->setVisible(m == myobs::ColorMode::Solid);
		gradPage_->setVisible(m == myobs::ColorMode::Gradient);
		if (apply && changed)
			Apply();
		if (isVisible()) {
			layout()->activate();
			dialogfit::Fit(this, true); /* the gradient's controls unfold: the window grows to show them */
		}
	}
	const myobs::ColorFill &Fill() const { return fill_; }

	void accept() override
	{
		Apply();
		if (fill_.mode == myobs::ColorMode::Solid) {
			AddRecent(gradui::FromAbgr(fill_.color));
		} else {
			for (auto it = fill_.gradient.stops.rbegin(); it != fill_.gradient.stops.rend(); ++it)
				AddRecent(gradui::FromAbgr(it->color));
		}
		QDialog::accept();
	}
	void reject() override
	{
		OBSDataAutoRelease s = obs_data_create_from_json(original_.constData());
		if (s)
			obs_source_reset_settings(source_, s);
		QDialog::reject();
	}

private:
	void Apply()
	{
		OBSDataAutoRelease s = obs_source_get_settings(source_);
		myobs::WriteColorFill(s, fill_);
		obs_source_update(source_, s);
	}
	void FillRecent()
	{
		while (QLayoutItem *it = recentLay_->takeAt(0)) {
			delete it->widget();
			delete it;
		}
		const QStringList l = Recent();
		if (l.isEmpty()) {
			auto *none = new QLabel(TR("ColorInput", "None yet: the colours you choose appear here"), recentBox_);
			none->setWordWrap(true);
			none->setEnabled(false);
			recentLay_->addWidget(none, 1);
			return;
		}
		for (const QString &key : l) {
			const QColor c(key);
			if (!c.isValid())
				continue;
			auto *b = new QToolButton(recentBox_);
			b->setAutoRaise(false);
			b->setIconSize(QSize(20, 20));
			const qreal dpr = devicePixelRatioF();
			QPixmap px(QSize(20, 20) * dpr);
			px.setDevicePixelRatio(dpr);
			{
				QPainter g(&px);
				gradui::Checker(g, QRectF(0, 0, 20, 20), 5);
				g.fillRect(QRectF(0, 0, 20, 20), c);
				g.setPen(QColor("#0e0f11"));
				g.drawRect(QRectF(0.5, 0.5, 19, 19));
			}
			b->setIcon(QIcon(px));
			b->setToolTip(TR("ColorInput", "%1, opacity %2 % — click to use it").arg(c.name().toUpper()).arg((int)std::lround(c.alphaF() * 100)));
			connect(b, &QToolButton::clicked, this, [this, c]() {
				color_->SetColor(c);
				fill_.color = (uint32_t)gradui::ToAbgr(c);
				Apply();
			});
			recentLay_->addWidget(b);
		}
		recentLay_->addStretch(1);
	}

	OBSSource source_;
	QByteArray original_;
	myobs::ColorFill fill_;
	QPushButton *solidBtn_ = nullptr, *gradBtn_ = nullptr;
	QWidget *solidPage_ = nullptr, *gradPage_ = nullptr;
	gradui::ColorField *color_ = nullptr;
	QWidget *recentBox_ = nullptr;
	QHBoxLayout *recentLay_ = nullptr;
	gradui::GradientEditor *gradient_ = nullptr;
};

/* the demo's windows (main.cpp DemoDialogs): the «Цвет» window in both modes, each on an input of its own
 * (private, owned by the window) */
inline std::vector<std::pair<QString, QDialog *>> DemoDialogs(QWidget *parent)
{
	std::vector<std::pair<QString, QDialog *>> out;
	if (!obs_source_get_display_name(myobs::kColorSourceId))
		return out;
	if (Recent().isEmpty()) /* a computer that never chose a colour: a few, as the operator would have */
		for (const char *c : {"#FF1E3A5F", "#FFE0312B", "#FFF28C1E", "#80000000", "#FFFFFFFF", "#FF2B7A3E"})
			AddRecent(QColor(QString::fromLatin1(c)));
	auto make = [&](const char *tag, bool gradient) {
		myobs::ColorFill f;
		f.color = 0xFF5F3A1E; /* #1E3A5F */
		f.mode = gradient ? myobs::ColorMode::Gradient : myobs::ColorMode::Solid;
		f.gradient = myobs::ApplyColorPreset(myobs::Gradient{{}, 0, 0.5f, 0.5f, 1.0f, {{0.0f, 0xFF5F3A1E}, {1.0f, 0xFF120A06}}}, "vignette");
		OBSDataAutoRelease s = obs_data_create();
		myobs::WriteColorFill(s, f);
		OBSSourceAutoRelease src = obs_source_create_private(myobs::kColorSourceId, gradient ? "Gradient" : "Colour", s);
		if (!src)
			return;
		out.push_back({tag, new ColorDialog(src, TR("Inputs", "Properties — %1").arg(AutoName(src)), parent)});
	};
	make("color_solid", false);
	make("color_gradient", true);
	return out;
}

} // namespace colorinputui
