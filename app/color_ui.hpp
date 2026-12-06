/* «Цвет» panel: colour correction of an input, live on air (engine side core/colorgrade.hpp).
 *
 * Wheels Lift / Gamma / Gain / Offset (puck = colour, slider under it = master; double click = reset;
 * Shift = fine), exposure, white balance (temperature / tint), contrast with pivot, saturation, hue,
 * curves (master, R, G, B), LUT (.cube 1D / 3D) with intensity. Before / after (bypass), reset, copy /
 * paste a grade between inputs, presets (saved for every project). Two scopes of the input after the
 * grade (the picture itself is on the monitors): Waveform, Parade, Vectorscope, Histogram (names as in
 * the colorist's own tools), density drawn, luma or RGB, linear or log. Opened from the tile menu
 * («Цвет…») and the «Цвет» button (the input in Preview). Commands: color <input> preset <name>,
 * color <input> bypass on|off|toggle, color <input> reset.
 * Two targets: the SOURCE (the input: graded wherever it is shown, as a layer of other inputs too) or one
 * LAYER (opened by «Цвет» on a row of the «Слои» window: only that layer inside that input, after the
 * source's grade; Switcher::SetLayerGrade). The header says which; «Источник / Слой» switches between the
 * two when the panel came from a layer. Commands for a layer: layercolor <input> <layer> preset | bypass |
 * reset.
 * «Zones» tab: shadows / mids / highlights (hue knob, saturation, balance green <-> magenta and blue <-> yellow,
 * brightness; two edges and softness; «Show zones»), the «make neutral» eyedropper per zone and «Remove a
 * colour cast» (eyedropper or hue knob, width, strength, protect saturated, zones) on a picture of the
 * graded input; built-in presets (green / magenta light in greys, cooler shadows, warmer highlights). */
#pragma once

#include "dialogfit.hpp"
#include "i18n.hpp"
#include "sourcegrab.hpp"

#include <obs.hpp>

#include "colorgrade.hpp"
#include "commands.hpp"
#include "knob.hpp"
#include "switcher.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>
#include <QCheckBox>
#include <QGroupBox>
#include <QTabWidget>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <vector>

namespace colorui {

constexpr double kPi = 3.14159265358979323846;

/* ---- presets: named grades kept for every project (the program's own settings) ---- */

inline QJsonObject Presets()
{
	return QJsonDocument::fromJson(QSettings().value("color/presets").toByteArray()).object();
}
inline void SavePresets(const QJsonObject &o)
{
	QSettings().setValue("color/presets", QJsonDocument(o).toJson(QJsonDocument::Compact));
}
/* built-in zone presets (core ApplyZonePreset): by the English or the translated name; -1 = not one */
inline int BuiltinPreset(const QString &name)
{
	for (int i = 0; i < myobs::kZonePresets; i++)
		if (name.compare(myobs::ZonePresetName(i), Qt::CaseInsensitive) == 0 ||
		    name.compare(i18n::TrCore(QString(myobs::ZonePresetName(i)), "Color"), Qt::CaseInsensitive) == 0)
			return i;
	return -1;
}
/* a preset onto a grade: a saved one replaces it, a built-in zone preset replaces only the zones / cast */
inline bool ApplyPreset(const QString &name, myobs::Grade &g)
{
	myobs::Grade p;
	const QJsonObject all = Presets();
	for (auto it = all.begin(); it != all.end(); ++it)
		if (it.key().compare(name, Qt::CaseInsensitive) == 0) {
			g = myobs::GradeFromJson(it.value().toString().toStdString());
			return true;
		}
	const int b = BuiltinPreset(name);
	if (b < 0)
		return false;
	myobs::ApplyZonePreset(b, g);
	return true;
}
inline bool PresetGrade(const QString &name, myobs::Grade &g)
{
	const QJsonObject p = Presets();
	for (auto it = p.begin(); it != p.end(); ++it)
		if (it.key().compare(name, Qt::CaseInsensitive) == 0) {
			g = myobs::GradeFromJson(it.value().toString().toStdString());
			return true;
		}
	return false;
}

/* copy / paste between inputs */
inline myobs::Grade &Clip()
{
	static myobs::Grade g;
	return g;
}
inline bool &HasClip()
{
	static bool has = false;
	return has;
}

/* ---- a colour wheel with its master slider ---- */

class Wheel : public QWidget {
public:
	Wheel(const QString &title, double masterMin, double masterMax, double masterRest, QWidget *parent)
		: QWidget(parent), title_(title), min_(masterMin), max_(masterMax), rest_(masterRest)
	{
		setMinimumSize(190, 250);
		setToolTip(TR("Color", "Drag the puck toward a colour (Shift: fine), the bar below is the master. Double click: reset."));
	}

	void Set(const myobs::GradeWheel &w)
	{
		w_ = w;
		update();
	}
	const myobs::GradeWheel &Get() const { return w_; }
	std::function<void()> changed;
	std::function<void()> begin;

protected:
	QRectF Disc() const
	{
		const double s = std::min(width() - 16.0, height() - 70.0);
		return QRectF((width() - s) / 2, 22, s, s);
	}
	QRectF Bar() const { return QRectF(12, Disc().bottom() + 14, width() - 24, 14); }

	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.setRenderHint(QPainter::Antialiasing);
		g.setPen(QColor("#d8dade"));
		QFont f = font();
		f.setBold(true);
		g.setFont(f);
		g.drawText(QRectF(0, 0, width(), 20), Qt::AlignCenter, title_);
		g.setFont(font());
		const QRectF d = Disc();
		/* the ring: the colour each direction adds (same maths as the shader) */
		const int seg = 72;
		for (int i = 0; i < seg; i++) {
			const double a0 = 2 * kPi * i / seg, a1 = 2 * kPi * (i + 1) / seg;
			float rgb[3];
			myobs::WheelRgb((float)std::cos((a0 + a1) / 2), (float)std::sin((a0 + a1) / 2), rgb);
			QColor c = QColor::fromRgbF(std::clamp(0.5f + 0.35f * rgb[0], 0.0f, 1.0f), std::clamp(0.5f + 0.35f * rgb[1], 0.0f, 1.0f),
						    std::clamp(0.5f + 0.35f * rgb[2], 0.0f, 1.0f));
			QPainterPath p;
			p.moveTo(d.center());
			p.arcTo(d, -a0 * 180 / kPi, -(a1 - a0) * 180 / kPi);
			p.closeSubpath();
			g.fillPath(p, c);
		}
		QRadialGradient fade(d.center(), d.width() / 2);
		fade.setColorAt(0.0, QColor(40, 42, 46, 255));
		fade.setColorAt(0.75, QColor(40, 42, 46, 150));
		fade.setColorAt(0.93, QColor(40, 42, 46, 0));
		g.setBrush(fade);
		g.setPen(QPen(QColor("#3a3f47"), 1));
		g.drawEllipse(d);
		g.setPen(QPen(QColor(255, 255, 255, 50), 1));
		g.drawLine(QPointF(d.left() + 6, d.center().y()), QPointF(d.right() - 6, d.center().y()));
		g.drawLine(QPointF(d.center().x(), d.top() + 6), QPointF(d.center().x(), d.bottom() - 6));
		const QPointF puck = PuckPos();
		g.setPen(QPen(Qt::white, 2));
		g.setBrush(Qt::NoBrush);
		g.drawEllipse(puck, 7, 7);
		/* master bar */
		const QRectF b = Bar();
		g.setPen(Qt::NoPen);
		g.setBrush(QColor("#15171a"));
		g.drawRect(b);
		const double restX = b.left() + b.width() * (rest_ - min_) / (max_ - min_);
		const double valX = b.left() + b.width() * (std::clamp((double)w_.master, min_, max_) - min_) / (max_ - min_);
		g.setBrush(QColor("#a8561a"));
		g.drawRect(QRectF(QPointF(std::min(restX, valX), b.top() + 3), QPointF(std::max(restX, valX), b.bottom() - 3)));
		g.setBrush(QColor("#e4e6ea"));
		g.drawRect(QRectF(valX - 4, b.top() - 3, 8, b.height() + 6));
		/* numbers: R G B of the wheel and the master */
		float rgb[3];
		myobs::WheelRgb(w_.x, w_.y, rgb);
		g.setPen(QColor("#9aa0a8"));
		g.drawText(QRectF(0, b.bottom() + 6, width(), 18), Qt::AlignCenter,
			   QString("R %1  G %2  B %3   M %4")
				   .arg(rgb[0], 0, 'f', 2)
				   .arg(rgb[1], 0, 'f', 2)
				   .arg(rgb[2], 0, 'f', 2)
				   .arg(w_.master, 0, 'f', 3));
	}

	QPointF PuckPos() const
	{
		const QRectF d = Disc();
		return d.center() + QPointF(w_.x * d.width() / 2 * 0.92, -w_.y * d.height() / 2 * 0.92);
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		if (e->button() != Qt::LeftButton)
			return;
		last_ = e->position();
		drag_ = Bar().adjusted(-4, -8, 4, 8).contains(e->position()) ? 2 : (Disc().contains(e->position()) ? 1 : 0);
		if (drag_ && begin)
			begin();
		if (drag_ == 2)
			MoveBar(e->position(), e->modifiers());
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		const double fine = (e->modifiers() & Qt::ShiftModifier) ? 0.2 : 1.0;
		const QPointF d = (e->position() - last_) * fine;
		last_ = e->position();
		if (drag_ == 1) {
			const QRectF disc = Disc();
			double x = w_.x + d.x() / (disc.width() / 2 * 0.92), y = w_.y - d.y() / (disc.height() / 2 * 0.92);
			const double r = std::hypot(x, y);
			if (r > 1.0) {
				x /= r;
				y /= r;
			}
			w_.x = (float)x;
			w_.y = (float)y;
		} else if (drag_ == 2) {
			MoveBar(e->position(), e->modifiers(), d.x());
		} else {
			return;
		}
		update();
		if (changed)
			changed();
	}
	void mouseReleaseEvent(QMouseEvent *) override { drag_ = 0; }
	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		if (begin)
			begin();
		if (Bar().adjusted(-4, -8, 4, 8).contains(e->position()))
			w_.master = (float)rest_;
		else
			w_.x = w_.y = 0.0f;
		update();
		if (changed)
			changed();
	}
	void wheelEvent(QWheelEvent *e) override
	{
		if (begin)
			begin();
		const double step = (max_ - min_) / ((e->modifiers() & Qt::ShiftModifier) ? 2000.0 : 200.0);
		w_.master = (float)std::clamp(w_.master + step * e->angleDelta().y() / 120.0, min_, max_);
		update();
		if (changed)
			changed();
	}

private:
	void MoveBar(QPointF p, Qt::KeyboardModifiers mods, double dx = 0.0)
	{
		const QRectF b = Bar();
		if (mods & Qt::ShiftModifier) /* fine: relative */
			w_.master = (float)std::clamp(w_.master + dx * (max_ - min_) / b.width(), min_, max_);
		else
			w_.master = (float)std::clamp(min_ + (p.x() - b.left()) / b.width() * (max_ - min_), min_, max_);
		update();
		if (changed)
			changed();
	}

	QString title_;
	double min_, max_, rest_;
	myobs::GradeWheel w_;
	QPointF last_;
	int drag_ = 0;
};

/* ---- a number with a slider (double click on the name = reset) ---- */

class Param : public QObject {
public:
	Param(QGridLayout *grid, int row, const QString &name, double min, double max, double rest, int decimals, QWidget *parent,
	      const QString &tip = QString())
		: QObject(parent), min_(min), max_(max), rest_(rest)
	{
		label_ = new QPushButton(name, parent);
		label_->setFlat(true);
		label_->setToolTip(tip.isEmpty() ? TR("Color", "Click: reset") : tip + "\n" + TR("Color", "Click on the name: reset"));
		label_->setStyleSheet("text-align: left; padding: 2px 4px;");
		slider_ = new QSlider(Qt::Horizontal, parent);
		slider_->setRange(0, 1000);
		slider_->setMinimumWidth(160);
		spin_ = new QDoubleSpinBox(parent);
		spin_->setRange(min, max);
		spin_->setDecimals(decimals);
		spin_->setSingleStep(std::pow(10.0, -decimals) * (decimals > 1 ? 5 : 1));
		spin_->setKeyboardTracking(false);
		spin_->setMinimumWidth(84);
		grid->addWidget(label_, row, 0);
		grid->addWidget(slider_, row, 1);
		grid->addWidget(spin_, row, 2);
		connect(slider_, &QSlider::valueChanged, this, [this](int v) {
			if (filling_)
				return;
			Emit(min_ + (max_ - min_) * v / 1000.0, true);
		});
		connect(spin_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
			if (filling_)
				return;
			Emit(v, false);
		});
		connect(label_, &QPushButton::clicked, this, [this]() { Emit(rest_, false, true); });
	}
	void Set(double v)
	{
		filling_ = true;
		spin_->setValue(v);
		slider_->setValue((int)std::lround((v - min_) / (max_ - min_) * 1000.0));
		filling_ = false;
	}
	double Value() const { return spin_->value(); }
	std::function<void(double)> changed;
	std::function<void()> begin;

private:
	void Emit(double v, bool fromSlider, bool reset = false)
	{
		if (begin)
			begin();
		filling_ = true;
		if (fromSlider)
			spin_->setValue(v);
		else
			slider_->setValue((int)std::lround((v - min_) / (max_ - min_) * 1000.0));
		if (reset)
			spin_->setValue(v);
		filling_ = false;
		if (changed)
			changed(v);
	}

	double min_, max_, rest_;
	QPushButton *label_;
	QSlider *slider_;
	QDoubleSpinBox *spin_;
	bool filling_ = false;
};

/* ---- curves: master, R, G, B ---- */

class Curves : public QWidget {
public:
	explicit Curves(QWidget *parent) : QWidget(parent)
	{
		setMinimumSize(260, 260);
		setToolTip(TR("Color", "Drag a point; double click adds a point; right click removes it. Ends move only up and down."));
	}
	void Set(const std::array<std::vector<myobs::CurvePoint>, 4> &c)
	{
		if (drag_ >= 0 && (QApplication::mouseButtons() & Qt::LeftButton))
			return; /* never under the operator's hand: the point being dragged keeps its index */
		drag_ = -1;
		curves_ = c;
		update();
	}
	const std::array<std::vector<myobs::CurvePoint>, 4> &Get() const { return curves_; }
	void SetChannel(int ch)
	{
		ch_ = std::clamp(ch, 0, 3);
		drag_ = -1;
		update();
	}
	int Channel() const { return ch_; }
	std::function<void()> changed;
	std::function<void()> begin;

protected:
	QRectF Area() const { return QRectF(8, 8, width() - 16, height() - 16); }
	QPointF ToW(myobs::CurvePoint p) const { return QPointF(Area().left() + p.x * Area().width(), Area().bottom() - p.y * Area().height()); }
	myobs::CurvePoint ToC(QPointF w) const
	{
		return {(float)std::clamp((w.x() - Area().left()) / Area().width(), 0.0, 1.0),
			(float)std::clamp((Area().bottom() - w.y()) / Area().height(), 0.0, 1.0)};
	}
	std::vector<myobs::CurvePoint> &Pts()
	{
		auto &p = curves_[ch_];
		if (p.size() < 2)
			p = {{0, 0}, {1, 1}};
		return p;
	}
	static QColor ChannelColor(int ch)
	{
		static const QColor c[4] = {QColor("#e4e6ea"), QColor("#ff5a4f"), QColor("#4fd16b"), QColor("#5aa9ff")};
		return c[ch];
	}
	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.setRenderHint(QPainter::Antialiasing);
		const QRectF a = Area();
		g.fillRect(rect(), QColor("#15171a"));
		g.setPen(QPen(QColor(255, 255, 255, 25), 1));
		for (int i = 1; i < 4; i++) {
			g.drawLine(QPointF(a.left() + a.width() * i / 4, a.top()), QPointF(a.left() + a.width() * i / 4, a.bottom()));
			g.drawLine(QPointF(a.left(), a.top() + a.height() * i / 4), QPointF(a.right(), a.top() + a.height() * i / 4));
		}
		g.setPen(QPen(QColor(255, 255, 255, 40), 1, Qt::DashLine));
		g.drawLine(a.bottomLeft(), a.topRight());
		for (int ch = 0; ch < 4; ch++) { /* the others faint, this one on top */
			const int c = (ch_ + 1 + ch) % 4;
			const auto &pts = curves_[c];
			if (pts.size() < 2 && c != ch_)
				continue;
			QPainterPath path;
			for (int i = 0; i <= 128; i++) {
				const float x = i / 128.0f;
				const QPointF p = ToW({x, std::clamp(myobs::CurveValue(pts, x), 0.0f, 1.0f)});
				if (i == 0)
					path.moveTo(p);
				else
					path.lineTo(p);
			}
			QColor col = ChannelColor(c);
			if (c != ch_)
				col.setAlpha(90);
			g.setPen(QPen(col, c == ch_ ? 2 : 1));
			g.setBrush(Qt::NoBrush);
			g.drawPath(path);
		}
		g.setBrush(QColor("#1b1d21"));
		g.setPen(QPen(ChannelColor(ch_), 2));
		const auto &pts = curves_[ch_];
		if (pts.size() >= 2)
			for (const auto &p : pts)
				g.drawEllipse(ToW(p), 5, 5);
	}
	int Hit(QPointF w)
	{
		auto &pts = Pts();
		for (size_t i = 0; i < pts.size(); i++)
			if (QLineF(ToW(pts[i]), w).length() <= 9)
				return (int)i;
		return -1;
	}
	void mousePressEvent(QMouseEvent *e) override
	{
		drag_ = Hit(e->position());
		if (e->button() == Qt::RightButton && drag_ > 0 && drag_ < (int)Pts().size() - 1) {
			if (begin)
				begin();
			Pts().erase(Pts().begin() + drag_);
			drag_ = -1;
			Emit();
		} else if (drag_ >= 0 && begin) {
			begin();
		}
	}
	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		if (Hit(e->position()) >= 0)
			return;
		if (begin)
			begin();
		auto &pts = Pts();
		const myobs::CurvePoint p = ToC(e->position());
		pts.push_back(p);
		std::sort(pts.begin(), pts.end(), [](auto &a, auto &b) { return a.x < b.x; });
		Emit();
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (drag_ < 0 || !(e->buttons() & Qt::LeftButton))
			return;
		auto &pts = Pts();
		if (drag_ >= (int)pts.size()) { /* the curve changed under the drag (another channel, a command) */
			drag_ = -1;
			return;
		}
		myobs::CurvePoint p = ToC(e->position());
		if (!std::isfinite(p.x) || !std::isfinite(p.y))
			return;
		if (drag_ == 0) {
			p.x = 0.0f;
		} else if (drag_ == (int)pts.size() - 1) {
			p.x = 1.0f;
		} else { /* between its neighbours (never past them; neighbours closer than 0.02: the middle) */
			const float lo = pts[drag_ - 1].x + 0.01f, hi = pts[drag_ + 1].x - 0.01f;
			p.x = lo <= hi ? std::clamp(p.x, lo, hi) : (pts[drag_ - 1].x + pts[drag_ + 1].x) / 2.0f;
		}
		pts[drag_] = p;
		Emit();
	}
	void mouseReleaseEvent(QMouseEvent *) override { drag_ = -1; }
	void leaveEvent(QEvent *) override
	{
		if (!(QApplication::mouseButtons() & Qt::LeftButton))
			drag_ = -1;
	}

private:
	void Emit()
	{
		update();
		if (changed)
			changed();
	}
	std::array<std::vector<myobs::CurvePoint>, 4> curves_;
	int ch_ = 0;
	int drag_ = -1;
};

/* ---- scopes: Waveform, Parade, Vectorscope, Histogram ---- */

/* Density scopes like a colorist's: every pixel of the graded input adds to its cell, the brightness of
 * a cell is how many pixels landed there (linear or log scale), so flat areas are solid lines and the
 * spread of a gradient is a soft band - not a scatter of dots. Built on the window thread from the
 * picture SourceGrab hands over (the engine never waits for it); drawn smoothly scaled to the widget at
 * its device pixel ratio (crisp at 150 %). */
class Scope : public QWidget {
public:
	enum class Kind { Waveform = 0, Parade = 1, Vectorscope = 2, Histogram = 3 };
	static constexpr int kKinds = 4;
	static const char *KindName(int k)
	{
		static const char *n[] = {"Waveform", "Parade", "Vectorscope", "Histogram"};
		return n[std::clamp(k, 0, kKinds - 1)];
	}
	explicit Scope(QWidget *parent) : QWidget(parent)
	{
		setMinimumSize(220, 160);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	}
	void SetKind(Kind k)
	{
		kind_ = k;
		Rebuild();
	}
	Kind GetKind() const { return kind_; }
	/* display options shared by the panel's scopes */
	void SetOptions(bool logScale, bool waveRgb)
	{
		log_ = logScale;
		rgb_ = waveRgb;
		Rebuild();
	}
	void SetImage(const QImage &img)
	{
		src_ = img.format() == QImage::Format_RGBA8888 || img.format() == QImage::Format_RGBA8888_Premultiplied
			       ? img
			       : img.convertToFormat(QImage::Format_RGBA8888);
		if (isVisible())
			Rebuild();
	}
	bool HasPicture() const { return !plot_.isNull() || histMax_ > 0; }

protected:
	void showEvent(QShowEvent *) override { Rebuild(); }
	QRectF PlotRect() const
	{
		if (kind_ == Kind::Vectorscope) {
			const double s = std::max(10.0, std::min(width(), height()) - 12.0);
			return QRectF((width() - s) / 2, (height() - s) / 2, s, s);
		}
		return QRectF(rect()).adjusted(LabelW() + 4, 6, -6, -6);
	}
	int LabelW() const { return fontMetrics().horizontalAdvance("100") + 4; }
	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.fillRect(rect(), QColor("#0b0c0e"));
		g.setRenderHint(QPainter::Antialiasing);
		g.setRenderHint(QPainter::SmoothPixmapTransform);
		const QRectF r = PlotRect();
		QFont f = font();
		f.setPointSizeF(std::max(7.0, f.pointSizeF() - 1));
		g.setFont(f);
		if (kind_ == Kind::Vectorscope) {
			if (!plot_.isNull())
				g.drawImage(r, plot_);
			g.setPen(QPen(QColor(255, 255, 255, 50), 1));
			g.drawEllipse(r);
			g.drawLine(QPointF(r.left(), r.center().y()), QPointF(r.right(), r.center().y()));
			g.drawLine(QPointF(r.center().x(), r.top()), QPointF(r.center().x(), r.bottom()));
			/* 75 % colour targets and the skin tone line */
			struct T {
				const char *name;
				float r, g, b;
			};
			const T targets[] = {{"R", .75f, 0, 0}, {"Mg", .75f, 0, .75f}, {"B", 0, 0, .75f}, {"Cy", 0, .75f, .75f}, {"G", 0, .75f, 0}, {"Yl", .75f, .75f, 0}};
			for (const T &t : targets) {
				const QPointF p = VecPos(r, t.r, t.g, t.b);
				g.setPen(QPen(QColor(255, 255, 255, 120), 1));
				g.drawRect(QRectF(p - QPointF(5, 5), QSizeF(10, 10)));
				g.drawText(p + QPointF(8, 4), t.name);
			}
			g.setPen(QPen(QColor(255, 200, 150, 90), 1, Qt::DashLine));
			const double a = 123.0 * kPi / 180.0; /* skin tone line, ~123° */
			g.drawLine(r.center(), r.center() + QPointF(std::cos(a), -std::sin(a)) * r.width() / 2);
		} else if (kind_ == Kind::Histogram) {
			/* R, G, B (and luma) as filled areas, added where they overlap; 0..255 left to right */
			if (histMax_ > 0) {
				const double norm = log_ ? std::log1p((double)histMax_) : (double)histMax_;
				const QColor cols[4] = {QColor(255, 70, 60, 150), QColor(70, 230, 90, 150), QColor(70, 140, 255, 150), QColor(220, 220, 220, 110)};
				g.setCompositionMode(QPainter::CompositionMode_Plus);
				for (int c = 0; c < 4; c++) {
					if (c == 3 && rgb_)
						continue;
					if (c < 3 && !rgb_)
						continue;
					QPainterPath path(QPointF(r.left(), r.bottom()));
					for (int i = 0; i < 256; i++) {
						const double n = (double)hist_[c][i];
						const double v = std::min(1.0, (log_ ? std::log1p(n) : n) / norm);
						path.lineTo(QPointF(r.left() + r.width() * (i + 0.5) / 256.0, r.bottom() - v * r.height()));
					}
					path.lineTo(QPointF(r.right(), r.bottom()));
					path.closeSubpath();
					g.setPen(Qt::NoPen);
					g.setBrush(cols[c]);
					g.drawPath(path);
				}
				g.setCompositionMode(QPainter::CompositionMode_SourceOver);
			}
			g.setPen(QPen(QColor(255, 255, 255, 40), 1));
			for (int v = 0; v <= 100; v += 25) {
				const double x = r.left() + r.width() * v / 100.0;
				g.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
			}
		} else {
			if (!plot_.isNull())
				g.drawImage(r, plot_);
			for (int v = 0; v <= 100; v += 25) {
				const double y = r.bottom() - r.height() * v / 100.0;
				g.setPen(QPen(QColor(255, 255, 255, 40), 1));
				g.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
				g.setPen(QColor(255, 255, 255, 120));
				g.drawText(QRectF(0, y - 8, LabelW(), 16), Qt::AlignRight | Qt::AlignVCenter, QString::number(v));
			}
			if (kind_ == Kind::Parade) {
				g.setPen(QPen(QColor(255, 255, 255, 60), 1));
				for (int k = 1; k < 3; k++)
					g.drawLine(QPointF(r.left() + r.width() * k / 3, r.top()), QPointF(r.left() + r.width() * k / 3, r.bottom()));
			}
		}
		g.setPen(QColor("#9aa0a8"));
		QString title = KindName((int)kind_);
		if (kind_ == Kind::Waveform || kind_ == Kind::Histogram)
			title += rgb_ ? " · RGB" : " · Y";
		if (log_)
			title += " · log";
		g.drawText(rect().adjusted(6, 4, -8, -4), Qt::AlignTop | Qt::AlignRight, title);
	}

private:
	/* Cb / Cr of a colour (Rec.709), in the square r: Cb right, Cr up */
	static QPointF VecPos(const QRectF &r, float R, float G, float B)
	{
		const double y = 0.2126 * R + 0.7152 * G + 0.0722 * B;
		const double cb = (B - y) / 1.8556, cr = (R - y) / 1.5748;
		return r.center() + QPointF(cb * r.width() * 0.9, -cr * r.height() * 0.9);
	}
	/* brightness 0..1 of a cell with n pixels; ref = pixels that make a cell full */
	double Level(int n, double ref) const
	{
		if (n <= 0)
			return 0.0;
		const double v = log_ ? std::log1p((double)n) / std::log1p(ref) : (double)n / ref;
		return std::clamp(0.10 + 0.90 * v, 0.0, 1.0); /* a single pixel still shows */
	}
	static int Luma(int R, int G, int B) { return std::clamp((2126 * R + 7152 * G + 722 * B + 5000) / 10000, 0, 255); }
	void Rebuild()
	{
		plot_ = QImage();
		histMax_ = 0;
		if (src_.isNull()) {
			update();
			return;
		}
		const int W = src_.width(), H = src_.height();
		if (kind_ == Kind::Histogram) {
			for (auto &h : hist_)
				h.fill(0);
			for (int y = 0; y < H; y++) {
				const uchar *line = src_.constScanLine(y);
				for (int x = 0; x < W; x++) {
					const int R = line[x * 4], G = line[x * 4 + 1], B = line[x * 4 + 2];
					hist_[0][R]++;
					hist_[1][G]++;
					hist_[2][B]++;
					hist_[3][Luma(R, G, B)]++;
				}
			}
			for (int c = 0; c < 4; c++)
				for (int i = 1; i < 255; i++) /* the clipped ends do not flatten the rest */
					histMax_ = std::max(histMax_, hist_[c][i]);
			histMax_ = std::max(histMax_, 1);
			update();
			return;
		}
		if (kind_ == Kind::Vectorscope) {
			const int S = 384;
			std::vector<int> acc((size_t)S * S, 0);
			for (int y = 0; y < H; y++) {
				const uchar *line = src_.constScanLine(y);
				for (int x = 0; x < W; x++) {
					const double R = line[x * 4] / 255.0, G = line[x * 4 + 1] / 255.0, B = line[x * 4 + 2] / 255.0;
					const double l = 0.2126 * R + 0.7152 * G + 0.0722 * B;
					const double cb = (B - l) / 1.8556, cr = (R - l) / 1.5748;
					const int px = (int)std::lround(S / 2 + cb * S * 0.9), py = (int)std::lround(S / 2 - cr * S * 0.9);
					if (px >= 0 && px < S && py >= 0 && py < S)
						acc[(size_t)py * S + px]++;
				}
			}
			const double ref = std::max(4.0, (double)W * H / 2000.0);
			plot_ = QImage(S, S, QImage::Format_ARGB32_Premultiplied);
			plot_.fill(Qt::transparent);
			for (int py = 0; py < S; py++) {
				QRgb *out = reinterpret_cast<QRgb *>(plot_.scanLine(py));
				for (int px = 0; px < S; px++) {
					const int n = acc[(size_t)py * S + px];
					if (!n)
						continue;
					/* the hue of the position, toward white where dense */
					const double cb = (px - S / 2) / (S * 0.9), cr = (S / 2 - py) / (S * 0.9);
					const double Y = 0.55;
					double rgb[3] = {Y + 1.5748 * cr, Y - 0.1873 * cb - 0.4681 * cr, Y + 1.8556 * cb};
					const double v = Level(n, ref);
					int o[3];
					for (int c = 0; c < 3; c++)
						o[c] = (int)std::lround(std::clamp((0.45 * std::clamp(rgb[c], 0.0, 1.0) + 0.55 * v) * v, 0.0, 1.0) * 255.0);
					out[px] = qRgba(o[0], o[1], o[2], 255);
				}
			}
			update();
			return;
		}
		/* waveform / parade: x = picture column, y = level (256 rows) */
		const bool parade = kind_ == Kind::Parade;
		const int cols = parade ? std::min(W, 360) : std::min(W, 720); /* per channel for the parade */
		const int PW = parade ? cols * 3 : cols;
		const int channels = parade || rgb_ ? 3 : 1;
		std::vector<int> acc((size_t)PW * 256 * channels, 0);
		for (int y = 0; y < H; y++) {
			const uchar *line = src_.constScanLine(y);
			for (int x = 0; x < W; x++) {
				const int cx = x * cols / W;
				const int v[3] = {line[x * 4], line[x * 4 + 1], line[x * 4 + 2]};
				if (parade) {
					for (int c = 0; c < 3; c++)
						acc[((size_t)(255 - v[c]) * PW + c * cols + cx) * 3 + c]++;
				} else if (rgb_) {
					for (int c = 0; c < 3; c++)
						acc[((size_t)(255 - v[c]) * PW + cx) * 3 + c]++;
				} else {
					acc[(size_t)(255 - Luma(v[0], v[1], v[2])) * PW + cx]++;
				}
			}
		}
		/* a column holds H * W / cols pixels; a cell with a 24th of them is full */
		const double ref = std::max(2.0, (double)H * W / cols / 24.0);
		plot_ = QImage(PW, 256, QImage::Format_ARGB32_Premultiplied);
		for (int y = 0; y < 256; y++) {
			QRgb *out = reinterpret_cast<QRgb *>(plot_.scanLine(y));
			for (int x = 0; x < PW; x++) {
				if (channels == 1) {
					const double v = Level(acc[(size_t)y * PW + x], ref);
					out[x] = qRgba((int)(v * 200), (int)(v * 255), (int)(v * 210), 255);
				} else {
					const int *a = &acc[((size_t)y * PW + x) * 3];
					out[x] = qRgba((int)(Level(a[0], ref) * 255), (int)(Level(a[1], ref) * 255), (int)(Level(a[2], ref) * 255), 255);
				}
			}
		}
		update();
	}

	Kind kind_ = Kind::Waveform;
	bool log_ = false, rgb_ = false;
	QImage src_, plot_;
	std::array<std::array<int, 256>, 4> hist_{};
	int histMax_ = 0;
};

/* ---- the graded picture for the eyedroppers ---- */

class PickView : public QWidget {
public:
	explicit PickView(QWidget *parent) : QWidget(parent)
	{
		setMinimumSize(320, 180);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
		setMouseTracking(true);
	}
	void SetImage(const QImage &img)
	{
		img_ = img;
		if (isVisible())
			update();
	}
	void Arm(const QString &what)
	{
		armed_ = what;
		setCursor(what.isEmpty() ? Qt::ArrowCursor : Qt::CrossCursor);
		update();
	}
	bool Armed() const { return !armed_.isEmpty(); }
	/* a click on the picture: the colour there (5 x 5 px average, video gamma 0..1) */
	std::function<void(const float[3])> picked;

protected:
	QRectF Pic() const
	{
		if (img_.isNull())
			return QRectF(rect());
		const double k = std::min(width() / (double)img_.width(), height() / (double)img_.height());
		const QSizeF sz(img_.width() * k, img_.height() * k);
		return QRectF(QPointF((width() - sz.width()) / 2, (height() - sz.height()) / 2), sz);
	}
	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.fillRect(rect(), QColor("#0b0c0e"));
		if (!img_.isNull())
			g.drawImage(Pic(), img_);
		if (!armed_.isEmpty()) {
			g.setPen(QColor("#ff9a3c"));
			g.drawRect(rect().adjusted(0, 0, -1, -1));
			g.fillRect(QRect(0, 0, width(), fontMetrics().height() + 6), QColor(0, 0, 0, 170));
			g.drawText(QRect(4, 2, width() - 8, fontMetrics().height() + 2), Qt::AlignLeft | Qt::AlignVCenter, armed_);
		}
	}
	void mousePressEvent(QMouseEvent *e) override
	{
		if (armed_.isEmpty() || img_.isNull() || e->button() != Qt::LeftButton)
			return;
		const QRectF r = Pic();
		if (!r.contains(e->position()))
			return;
		const int cx = (int)((e->position().x() - r.left()) / r.width() * img_.width());
		const int cy = (int)((e->position().y() - r.top()) / r.height() * img_.height());
		const QImage im = img_.convertToFormat(QImage::Format_RGBA8888);
		double sum[3] = {0, 0, 0};
		int n = 0;
		for (int y = std::max(0, cy - 2); y <= std::min(im.height() - 1, cy + 2); y++)
			for (int x = std::max(0, cx - 2); x <= std::min(im.width() - 1, cx + 2); x++) {
				const uchar *p = im.constScanLine(y) + x * 4;
				if (p[3] < 8)
					continue;
				for (int c = 0; c < 3; c++)
					sum[c] += p[c] * 255.0 / p[3] / 255.0; /* un-premultiplied */
				n++;
			}
		Arm(QString());
		if (!n || !picked)
			return;
		const float v[3] = {(float)(sum[0] / n), (float)(sum[1] / n), (float)(sum[2] / n)};
		picked(v);
	}

private:
	QImage img_;
	QString armed_;
};

/* ---- the panel ---- */

class ColorPanel : public QDialog {
public:
	ColorPanel(myobs::Switcher *sw, std::function<void()> saved, QWidget *parent) : QDialog(parent), sw_(sw), saved_(std::move(saved))
	{
		setObjectName("colorPanel");
		if (!Instance())
			Instance() = this;
		auto *root = new QVBoxLayout(this);
		/* what is graded: the input (everywhere) or one layer of an input (only there) */
		auto *head = new QHBoxLayout();
		target_ = new QLabel(this);
		target_->setObjectName("colorTarget");
		target_->setWordWrap(true);
		target_->setStyleSheet("font-size: 15px; font-weight: bold;");
		head->addWidget(target_, 1);
		modeBox_ = new QWidget(this);
		auto *modeRow = new QHBoxLayout(modeBox_);
		modeRow->setContentsMargins(0, 0, 0, 0);
		modeRow->setSpacing(0);
		modeSource_ = new QPushButton(TR("Color", "Source"), modeBox_);
		modeLayer_ = new QPushButton(TR("Color", "Layer"), modeBox_);
		modeSource_->setObjectName("colorModeSource");
		modeLayer_->setObjectName("colorModeLayer");
		modeSource_->setToolTip(TR("Color", "Grade the input itself: wherever it is shown (Program, tiles, screens, as a layer of other inputs)"));
		modeLayer_->setToolTip(TR("Color", "Grade only this layer inside this input, on top of the input's own grade; the input elsewhere is not changed"));
		for (QPushButton *b : {modeSource_, modeLayer_}) {
			b->setCheckable(true);
			b->setAutoExclusive(true);
			modeRow->addWidget(b);
		}
		connect(modeSource_, &QPushButton::clicked, this, [this]() { SetLayerMode(false); });
		connect(modeLayer_, &QPushButton::clicked, this, [this]() { SetLayerMode(true); });
		head->addWidget(modeBox_);
		modeBox_->hide();
		root->addLayout(head);
		/* top: input, before / after, reset, copy / paste, presets */
		auto *top = new QHBoxLayout();
		top->addWidget(new QLabel(TR("Color", "Input:"), this));
		input_ = new QComboBox(this);
		input_->setMinimumWidth(200);
		top->addWidget(input_, 1);
		bypass_ = new QPushButton(TR("Color", "Before / after"), this);
		bypass_->setCheckable(true);
		bypass_->setToolTip(TR("Color", "Pressed: the input without the grade (on air too) — compare before and after"));
		top->addWidget(bypass_);
		auto *reset = new QPushButton(TR("Color", "Reset"), this);
		reset->setToolTip(TR("Color", "Everything back to neutral (no grade, no LUT)"));
		auto *copy = new QPushButton(TR("Color", "Copy"), this);
		paste_ = new QPushButton(TR("Color", "Paste"), this);
		copy->setToolTip(TR("Color", "Copy this grade to paste it on another input or layer"));
		paste_->setToolTip(TR("Color", "Put the copied grade here (an input or a layer)"));
		top->addWidget(reset);
		top->addWidget(copy);
		top->addWidget(paste_);
		top->addSpacing(12);
		top->addWidget(new QLabel(TR("Color", "Preset:"), this));
		presets_ = new QComboBox(this);
		presets_->setMinimumWidth(150);
		presets_->setToolTip(TR("Color", "Saved grades, for every project; also by command: color <input> preset <name>"));
		top->addWidget(presets_);
		auto *apply = new QPushButton(TR("Color", "Apply"), this);
		auto *save = new QPushButton(TR("Color", "Save as…"), this);
		auto *del = new QPushButton(TR("Color", "Delete"), this);
		top->addWidget(apply);
		top->addWidget(save);
		top->addWidget(del);
		root->addLayout(top);

		/* wheels */
		auto *wheels = new QHBoxLayout();
		lift_ = new Wheel("Lift", -0.5, 0.5, 0.0, this);
		gamma_ = new Wheel("Gamma", -1.0, 1.0, 0.0, this);
		gain_ = new Wheel("Gain", 0.0, 4.0, 1.0, this);
		offset_ = new Wheel("Offset", -0.5, 0.5, 0.0, this);
		for (Wheel *w : {lift_, gamma_, gain_, offset_}) {
			wheels->addWidget(w, 1);
			w->begin = [this]() { Begin(); };
			w->changed = [this]() {
				grade_.lift = lift_->Get();
				grade_.gamma = gamma_->Get();
				grade_.gain = gain_->Get();
				grade_.offset = offset_->Get();
				Apply();
			};
		}
		root->addLayout(wheels);

		/* controls | curves | picture and scopes */
		auto *low = new QHBoxLayout();
		auto *paramsBox = new QWidget(this);
		auto *grid = new QGridLayout(paramsBox);
		grid->setContentsMargins(0, 0, 0, 0);
		grid->setVerticalSpacing(2);
		int row = 0;
		auto param = [&](const QString &name, double min, double max, double rest, int dec, float myobs::Grade::*field, const QString &tip) {
			auto *p = new Param(grid, row++, name, min, max, rest, dec, paramsBox, tip);
			p->begin = [this]() { Begin(); };
			p->changed = [this, field](double v) {
				grade_.*field = (float)v;
				Apply();
			};
			params_.push_back({p, field});
		};
		param(TR("Color", "Exposure"), -5, 5, 0, 2, &myobs::Grade::exposure, TR("Color", "Stops, in linear light"));
		param(TR("Color", "Temperature"), -100, 100, 0, 1, &myobs::Grade::temperature, TR("Color", "White balance: + warmer, − cooler (linear light, brightness kept)"));
		param(TR("Color", "Tint"), -100, 100, 0, 1, &myobs::Grade::tint, TR("Color", "White balance: + magenta, − green"));
		param(TR("Color", "Contrast"), 0, 3, 1, 3, &myobs::Grade::contrast, QString());
		param(TR("Color", "Pivot"), 0, 1, 0.435, 3, &myobs::Grade::pivot, TR("Color", "The level contrast turns around (video gamma)"));
		param(TR("Color", "Saturation"), 0, 4, 1, 3, &myobs::Grade::saturation, QString());
		param(TR("Color", "Hue"), -180, 180, 0, 1, &myobs::Grade::hue, TR("Color", "Hue rotation, degrees"));
		/* LUT */
		auto *lutRow = new QHBoxLayout();
		auto *lutBtn = new QPushButton(TR("Color", "LUT (.cube)…"), paramsBox);
		lutBtn->setToolTip(TR("Color", "A 1D or 3D LUT in the .cube format (Resolve, Adobe); applied after the grade, in video gamma"));
		lutName_ = new QLabel(paramsBox);
		lutName_->setWordWrap(true);
		auto *lutClear = new QPushButton("×", paramsBox);
		lutClear->setToolTip(TR("Color", "Remove the LUT"));
		lutRow->addWidget(lutBtn);
		lutRow->addWidget(lutName_, 1);
		lutRow->addWidget(lutClear);
		grid->addLayout(lutRow, row++, 0, 1, 3);
		param(TR("Color", "LUT intensity"), 0, 1, 1, 2, &myobs::Grade::lutAmount, QString());
		grid->setRowStretch(row, 1);
		low->addWidget(paramsBox, 3);

		auto *curvesBox = new QVBoxLayout();
		auto *chans = new QHBoxLayout();
		const char *names[4] = {"Y", "R", "G", "B"};
		for (int c = 0; c < 4; c++) {
			auto *b = new QPushButton(names[c], this);
			b->setCheckable(true);
			b->setChecked(c == 0);
			b->setAutoExclusive(true);
			b->setMinimumWidth(36);
			connect(b, &QPushButton::clicked, this, [this, c]() { curves_->SetChannel(c); });
			chans->addWidget(b);
		}
		auto *curveReset = new QPushButton(TR("Color", "Reset curve"), this);
		connect(curveReset, &QPushButton::clicked, this, [this]() {
			Begin();
			grade_.curves[curves_->Channel()].clear();
			curves_->Set(grade_.curves);
			Apply();
		});
		chans->addStretch(1);
		chans->addWidget(curveReset);
		curves_ = new Curves(this);
		curves_->begin = [this]() { Begin(); };
		curves_->changed = [this]() {
			grade_.curves = curves_->Get();
			Apply();
		};
		curvesBox->addWidget(new QLabel(TR("Color", "<b>Curves</b>"), this));
		curvesBox->addLayout(chans);
		curvesBox->addWidget(curves_, 1);
		low->addLayout(curvesBox, 2);

		/* two scopes of the graded input (the picture itself is on the PREVIEW / PROGRAM monitors):
		 * each its own kind, one under the other or side by side, linear or log density */
		auto *viewBox = new QVBoxLayout();
		auto *kinds = new QHBoxLayout();
		auto *opts = new QHBoxLayout();
		QSettings st;
		for (int k = 0; k < 2; k++) {
			scopeKind_[k] = new QComboBox(this);
			for (int i = 0; i < Scope::kKinds; i++)
				scopeKind_[k]->addItem(Scope::KindName(i), i);
			scopeKind_[k]->setToolTip(TR("Color", "Scope of the input after the grade"));
			scope_[k] = new Scope(this);
			scopeKind_[k]->setCurrentIndex(std::clamp(st.value(QString("color/scope%1").arg(k), k == 0 ? 0 : 1).toInt(), 0, Scope::kKinds - 1));
			scope_[k]->SetKind((Scope::Kind)scopeKind_[k]->currentData().toInt());
			kinds->addWidget(scopeKind_[k], 1);
		}
		scopeLayout_ = new QComboBox(this);
		scopeLayout_->addItem(TR("Color", "One under the other"), 0);
		scopeLayout_->addItem(TR("Color", "Side by side"), 1);
		scopeLayout_->setCurrentIndex(st.value("color/scopesSide", false).toBool() ? 1 : 0);
		scopeLog_ = new QPushButton(TR("Color", "Log scale"), this);
		scopeLog_->setCheckable(true);
		scopeLog_->setChecked(st.value("color/scopeLog", false).toBool());
		scopeLog_->setToolTip(TR("Color", "Density on a log scale: faint parts of the picture show up next to large flat areas"));
		scopeRgb_ = new QComboBox(this);
		scopeRgb_->addItem(TR("Color", "Luma (Y)"), false);
		scopeRgb_->addItem(TR("Color", "RGB overlay"), true);
		scopeRgb_->setCurrentIndex(st.value("color/scopeRgb", false).toBool() ? 1 : 0);
		scopeRgb_->setToolTip(TR("Color", "Waveform and Histogram: the luma, or R, G and B over each other (white where they meet)"));
		opts->addWidget(scopeLayout_, 1);
		opts->addWidget(scopeRgb_, 1);
		opts->addWidget(scopeLog_);
		scopesBox_ = new QBoxLayout(QBoxLayout::TopToBottom);
		scopesBox_->setSpacing(4);
		scopesBox_->addWidget(scope_[0], 1);
		scopesBox_->addWidget(scope_[1], 1);
		viewBox->addLayout(kinds);
		viewBox->addLayout(opts);
		viewBox->addLayout(scopesBox_, 1);
		low->addLayout(viewBox, 3);
		auto applyScopes = [this]() {
			scopesBox_->setDirection(scopeLayout_->currentIndex() == 1 ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
			for (Scope *s : scope_)
				s->SetOptions(scopeLog_->isChecked(), scopeRgb_->currentData().toBool());
			QSettings o;
			o.setValue("color/scopesSide", scopeLayout_->currentIndex() == 1);
			o.setValue("color/scopeLog", scopeLog_->isChecked());
			o.setValue("color/scopeRgb", scopeRgb_->currentData().toBool());
		};
		applyScopes();
		connect(scopeLayout_, &QComboBox::currentIndexChanged, this, applyScopes);
		connect(scopeRgb_, &QComboBox::currentIndexChanged, this, applyScopes);
		connect(scopeLog_, &QPushButton::toggled, this, applyScopes);
		tabs_ = new QTabWidget(this);
		tabs_->setObjectName("colorTabs");
		auto *lowPage = new QWidget(tabs_);
		lowPage->setLayout(low);
		tabs_->addTab(lowPage, TR("Color", "Correction"));
		tabs_->addTab(BuildZones(), TR("Color", "Zones and colour cast"));
		connect(tabs_, &QTabWidget::currentChanged, this, [this]() {
			if (isVisible())
				dialogfit::Fit(this, true); /* the zones need more room than the curves: grow, never cut */
		});
		root->addWidget(tabs_, 1);

		auto *bottom = new QHBoxLayout();
		error_ = new QLabel(this);
		error_->setStyleSheet("color: #ff5a4f;");
		error_->setWordWrap(true);
		bottom->addWidget(error_, 1);
		auto *closeBtn = new QPushButton(TR("Color", "Close"), this);
		connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
		bottom->addWidget(closeBtn);
		root->addLayout(bottom);

		/* 640 x 360 of the graded input, every 2nd engine frame, read back a frame later (no stall) */
		grab_ = new SourceGrab(this, 640, 360, 2);
		grab_->zonesView = true; /* «Show zones» is seen here only, never on air */
		grab_->onFrame = [this](const QImage &img) {
			if (!isVisible())
				return;
			for (Scope *s : scope_)
				s->SetImage(img);
			pick_->SetImage(img);
		};

		for (int k = 0; k < 2; k++)
			connect(scopeKind_[k], &QComboBox::currentIndexChanged, this, [this, k]() {
				scope_[k]->SetKind((Scope::Kind)scopeKind_[k]->currentData().toInt());
				QSettings().setValue(QString("color/scope%1").arg(k), scopeKind_[k]->currentData().toInt());
			});
		connect(input_, &QComboBox::currentIndexChanged, this, [this]() {
			if (filling_)
				return;
			ForgetLayer(); /* another input chosen: its own grade */
			Load();
		});
		connect(bypass_, &QPushButton::toggled, this, [this](bool on) {
			if (filling_)
				return;
			grade_.bypass = on;
			Apply();
		});
		connect(reset, &QPushButton::clicked, this, [this]() {
			grade_ = myobs::Grade();
			Fill();
			Apply();
		});
		connect(copy, &QPushButton::clicked, this, [this]() {
			Clip() = grade_;
			Clip().bypass = false;
			HasClip() = true;
			QApplication::clipboard()->setText(QString::fromStdString(myobs::GradeToJson(grade_)));
			paste_->setEnabled(true);
		});
		connect(paste_, &QPushButton::clicked, this, [this]() {
			if (!HasClip())
				return;
			grade_ = Clip();
			Fill();
			Apply();
		});
		connect(lutBtn, &QPushButton::clicked, this, [this]() {
			const QString dir = grade_.lutPath.empty() ? QSettings().value("color/lutDir").toString()
								   : QFileInfo(QString::fromStdString(grade_.lutPath)).absolutePath();
			const QString f = QFileDialog::getOpenFileName(this, TR("Color", "LUT"), dir, TR("Color", "LUT (*.cube)"));
			if (f.isEmpty())
				return;
			QSettings().setValue("color/lutDir", QFileInfo(f).absolutePath());
			grade_.lutPath = QDir::toNativeSeparators(f).toStdString();
			Fill();
			Apply();
		});
		connect(lutClear, &QPushButton::clicked, this, [this]() {
			grade_.lutPath.clear();
			Fill();
			Apply();
		});
		connect(apply, &QPushButton::clicked, this, [this]() {
			myobs::Grade g = grade_;
			if (presets_->currentIndex() < 0 || !ApplyPreset(presets_->currentText(), g))
				return;
			Begin();
			grade_ = g;
			Fill();
			Apply();
		});
		connect(save, &QPushButton::clicked, this, [this]() {
			bool ok = false;
			const QString name = QInputDialog::getText(this, TR("Color", "Save preset"), TR("Color", "Preset name:"), QLineEdit::Normal,
								   presets_->currentText(), &ok)
						     .trimmed();
			if (!ok || name.isEmpty())
				return;
			QJsonObject p = Presets();
			myobs::Grade g = grade_;
			g.bypass = false;
			p[name] = QString::fromStdString(myobs::GradeToJson(g));
			SavePresets(p);
			FillPresets(name);
		});
		connect(del, &QPushButton::clicked, this, [this]() {
			if (presets_->currentIndex() < 0 || BuiltinPreset(presets_->currentText()) >= 0)
				return; /* the built-in ones stay */
			QJsonObject p = Presets();
			p.remove(presets_->currentText());
			SavePresets(p);
			FillPresets(QString());
		});
		auto *timer = new QTimer(this);
		timer->setInterval(300); /* commands change grades too (preset, bypass, reset) */
		connect(timer, &QTimer::timeout, this, [this]() {
			if (!isVisible())
				return;
			/* the layer moved (z-order), went or got another input: follow it, or back to the source */
			if (layerHolder_ && !ResolveLayer()) {
				ForgetLayer();
				Load();
			}
			if (Signature() != inputsSig_) {
				obs_source_t *keep = Source();
				FillInputs(keep);
				if (!Source())
					close();
				Load();
				return;
			}
			if (TargetText() != shownTarget_)
				ShowTarget();
			const myobs::Grade nowGrade = TargetGrade();
			const std::string now = myobs::GradeToJson(nowGrade);
			if (now != myobs::GradeToJson(grade_) && !editing_.isActive()) {
				grade_ = nowGrade;
				Fill();
			}
			/* the LUT is read on a worker thread: «reading…» meanwhile, then the reason a file is refused */
			OBSSourceAutoRelease holder = TargetRef();
			const myobs::LutState lut = myobs::InputGradeLutState(holder);
			const QString err = lut == myobs::LutState::Error ? i18n::TrCore(myobs::InputGradeLutError(holder)) : QString();
			const QString text = lut == myobs::LutState::Loading ? TR("Color", "LUT: reading the file…")
					     : err.isEmpty()			  ? QString()
										  : TR("Color", "LUT not applied: %1").arg(err);
			if (error_->text() != text)
				error_->setText(text);
		});
		timer->start();
		editing_.setSingleShot(true);
		editing_.setInterval(600);
		resize(1320, 860);
	}

	~ColorPanel() override
	{
		if (Instance() == this)
			Instance() = nullptr;
	}
	/* the first panel made (the one the tiles open): the «Слои» window opens a layer's grade in it */
	static ColorPanel *&Instance()
	{
		static ColorPanel *p = nullptr;
		return p;
	}

	/* the input's own grade (everywhere) */
	void Open(int index)
	{
		ForgetLayer();
		FillInputs(sw_->InputSource(index));
		FillPresets(QString());
		Load();
		show();
		raise();
		activateWindow();
	}
	/* one layer of an input (only there): slot 0..kMaxLayers-1 of input `host` */
	void OpenLayer(int host, int slot)
	{
		const myobs::LayerSpec sp = sw_->Layer(host, slot);
		OBSSourceAutoRelease holder = sw_->LayerGradeHolderRef(host, slot);
		if (!sp.input || !holder) {
			Open(host);
			return;
		}
		layerHost_ = sw_->InputSource(host);
		layerHolder_ = holder.Get();
		layerSlot_ = slot;
		layerMode_ = true;
		FillInputs(sp.input);
		FillPresets(QString());
		Load();
		show();
		raise();
		activateWindow();
	}
	bool LayerMode() const { return layerMode_ && layerHolder_; }
	void ShowZonesTab(bool zones) { tabs_->setCurrentIndex(zones ? 1 : 0); }
	QString TargetText() const
	{
		const QString name = input_->currentText().section("  ", 1);
		if (LayerMode()) {
			const int h = IndexOfInput(layerHost_);
			return TR("Color", "Colour — layer %1 «%2» in the input «%3»").arg(layerSlot_ + 1).arg(name).arg(QString::fromStdString(sw_->InputName(h)));
		}
		return TR("Color", "Colour — input: %1").arg(name);
	}

	/* which: 0 = the first scope, 1 = the second */
	void SetScope(int kind, int which = 0) { scopeKind_[std::clamp(which, 0, 1)]->setCurrentIndex(std::clamp(kind, 0, Scope::kKinds - 1)); }
	void SetScopesSideBySide(bool side) { scopeLayout_->setCurrentIndex(side ? 1 : 0); }

	int CurrentInput() const { return input_->currentData().toInt(); } /* the input's number - 1 */
	obs_source_t *Source() const
	{
		const int i = input_->currentData().toInt();
		return i >= 0 && i < sw_->InputCount() ? sw_->InputSource(i) : nullptr;
	}

private:
	int IndexOfInput(obs_source_t *src) const
	{
		for (int i = 0; i < sw_->InputCount(); i++)
			if (sw_->InputSource(i) == src)
				return i;
		return -1;
	}
	/* the layer's slot now (MoveLayer swaps slots): false when the layer is gone */
	bool ResolveLayer()
	{
		const int h = IndexOfInput(layerHost_);
		if (h < 0)
			return false;
		for (int s = 0; s < myobs::kMaxLayers; s++) {
			OBSSourceAutoRelease src = sw_->LayerGradeHolderRef(h, s);
			if (src && src.Get() == layerHolder_) {
				layerSlot_ = s;
				const myobs::LayerSpec sp = sw_->Layer(h, s);
				return sp.input && sp.input == Source(); /* another input in the slot: the panel shows the old one */
			}
		}
		return false;
	}
	void ForgetLayer()
	{
		layerHost_ = layerHolder_ = nullptr;
		layerSlot_ = -1;
		layerMode_ = false;
	}
	void SetLayerMode(bool on)
	{
		if (!layerHolder_ || on == layerMode_)
			return;
		layerMode_ = on;
		Load();
	}
	/* the source that carries the grade being edited (new reference; the layer's source in layer mode) */
	OBSSourceAutoRelease TargetRef() const
	{
		if (LayerMode()) {
			const int h = IndexOfInput(layerHost_);
			return OBSSourceAutoRelease(h >= 0 ? sw_->LayerGradeHolderRef(h, layerSlot_) : nullptr);
		}
		return OBSSourceAutoRelease(obs_source_get_ref(Source()));
	}
	myobs::Grade TargetGrade() const
	{
		if (LayerMode())
			return sw_->LayerGrade(IndexOfInput(layerHost_), layerSlot_);
		return myobs::InputGrade(Source());
	}
	void ShowTarget()
	{
		shownTarget_ = TargetText();
		target_->setText(shownTarget_);
		setWindowTitle(shownTarget_);
		modeBox_->setVisible(layerHolder_ != nullptr);
		modeSource_->setChecked(!LayerMode());
		modeLayer_->setChecked(LayerMode());
		target_->setToolTip(LayerMode() ? TR("Color", "Only this layer inside this input is graded, after the input's own grade")
						: TR("Color", "The input is graded wherever it is shown, as a layer of other inputs too"));
	}
	QString Signature() const
	{
		QString s;
		for (int i = 0; i < sw_->InputCount(); i++)
			s += QString::fromStdString(sw_->InputName(i)) + "\n";
		return s;
	}
	void FillInputs(obs_source_t *select)
	{
		filling_ = true;
		input_->clear();
		for (int i = 0; i < sw_->InputCount(); i++) {
			input_->addItem(QString("%1  %2").arg(i + 1).arg(QString::fromStdString(sw_->InputName(i))), i);
			if (sw_->InputSource(i) == select)
				input_->setCurrentIndex(input_->count() - 1);
		}
		filling_ = false;
		inputsSig_ = Signature();
	}
	void FillPresets(const QString &select)
	{
		presets_->clear();
		const QJsonObject p = Presets();
		for (auto it = p.begin(); it != p.end(); ++it)
			presets_->addItem(it.key());
		for (int i = 0; i < myobs::kZonePresets; i++) /* built-in, after the operator's own */
			presets_->addItem(i18n::TrCore(QString(myobs::ZonePresetName(i)), "Color"));
		if (!select.isEmpty())
			presets_->setCurrentIndex(presets_->findText(select));
	}
	void Load()
	{
		grade_ = TargetGrade();
		OBSSourceAutoRelease target = TargetRef(); /* the scopes show what this grade gives */
		grab_->SetSource(target);
		ShowTarget();
		Fill();
	}
	void Fill()
	{
		filling_ = true;
		lift_->Set(grade_.lift);
		gamma_->Set(grade_.gamma);
		gain_->Set(grade_.gain);
		offset_->Set(grade_.offset);
		for (auto &[p, field] : params_)
			p->Set(grade_.*field);
		curves_->Set(grade_.curves);
		bypass_->setChecked(grade_.bypass);
		lutName_->setText(grade_.lutPath.empty() ? TR("Color", "no LUT") : QFileInfo(QString::fromStdString(grade_.lutPath)).fileName());
		lutName_->setToolTip(QString::fromStdString(grade_.lutPath));
		paste_->setEnabled(HasClip());
		FillZones();
		filling_ = false;
	}
	/* «Zones and colour cast» tab */
	QWidget *BuildZones()
	{
		auto *page = new QWidget(this);
		page->setObjectName("colorZones");
		auto *v = new QVBoxLayout(page);
		auto *top = new QHBoxLayout();
		top->addWidget(new QLabel(TR("Color", "Quick:"), page));
		for (int i = 0; i < myobs::kZonePresets; i++) {
			auto *b = new QPushButton(i18n::TrCore(QString(myobs::ZonePresetName(i)), "Color"), page);
			b->setToolTip(TR("Color", "Replaces the zones and the colour cast removal; wheels, curves and LUT stay"));
			connect(b, &QPushButton::clicked, this, [this, i]() {
				Begin();
				myobs::ApplyZonePreset(i, grade_);
				Fill();
				Apply();
			});
			top->addWidget(b);
		}
		top->addStretch(1);
		showZones_ = new QPushButton(TR("Color", "Show zones"), page);
		showZones_->setObjectName("colorShowZones");
		showZones_->setCheckable(true);
		showZones_->setToolTip(TR("Color", "The picture in this window in zone colours (never on air): shadows blue, mids grey, "
						   "highlights yellow — to see what falls where"));
		connect(showZones_, &QPushButton::toggled, this, [this](bool on) {
			if (filling_)
				return;
			grade_.showZones = on;
			Apply();
		});
		top->addWidget(showZones_);
		v->addLayout(top);

		auto *mid = new QHBoxLayout();
		/* the picture and the zone edges */
		auto *left = new QVBoxLayout();
		pick_ = new PickView(page);
		pick_->setToolTip(TR("Color", "The graded input. With an eyedropper armed: click what should be grey (a wall, a shirt, asphalt) "
					      "or the colour of the cast"));
		pick_->picked = [this](const float c[3]) { Picked(c); };
		left->addWidget(pick_, 1);
		auto slider = [&](QWidget *parent, const QString &title, double lo, double hi, double def, int dec, const QString &unit,
				  std::function<void(double)> set) {
			knobui::Spec sp;
			sp.lo = lo;
			sp.hi = hi;
			sp.def = def;
			sp.dec = dec;
			sp.unit = unit;
			sp.sign = lo < 0.0;
			auto *k = new knobui::Knob(title, sp, parent, knobui::Look::Slider);
			k->onChanged = [this, set](double x) {
				Begin();
				set(x);
				Apply();
			};
			return k;
		};
		zLow_ = slider(page, TR("Color", "Shadows / mids"), 0, 100, 30, 0, " %", [this](double x) { grade_.zoneLow = (float)(x / 100.0); });
		zHigh_ = slider(page, TR("Color", "Mids / highlights"), 0, 100, 70, 0, " %", [this](double x) { grade_.zoneHigh = (float)(x / 100.0); });
		zSoft_ = slider(page, TR("Color", "Transition softness"), 0, 100, 20, 0, " %", [this](double x) { grade_.zoneSoft = (float)(x / 100.0); });
		zLow_->SetToolTip(TR("Color", "Brightness where the shadows end and the mids begin (video level)"));
		zHigh_->SetToolTip(TR("Color", "Brightness where the mids end and the highlights begin (video level)"));
		zSoft_->SetToolTip(TR("Color", "How wide the smooth transition between zones is: no steps"));
		left->addWidget(zLow_);
		left->addWidget(zHigh_);
		left->addWidget(zSoft_);
		mid->addLayout(left, 3);

		/* three zones */
		const QString names[3] = {TR("Color", "Shadows"), TR("Color", "Mids (greys)"), TR("Color", "Highlights")};
		for (int z = 0; z < 3; z++) {
			auto *box = new QGroupBox(names[z], page);
			box->setObjectName(QString("colorZone%1").arg(z));
			auto *col = new QVBoxLayout(box);
			knobui::Spec hs;
			hs.lo = -180;
			hs.hi = 180;
			hs.def = 0;
			hs.dec = 0;
			hs.unit = "°";
			hs.sign = true;
			ZoneUi &u = zui_[z];
			u.hue = new knobui::Knob(TR("Color", "Hue"), hs, box);
			u.hue->SetToolTip(TR("Color", "Turns the colours of this zone around the colour wheel"));
			u.hue->onChanged = [this, z](double x) {
				Begin();
				grade_.zones[(size_t)z].hue = (float)x;
				Apply();
			};
			col->addWidget(u.hue, 0, Qt::AlignHCenter);
			u.sat = slider(box, TR("Color", "Saturation"), 0, 200, 100, 0, " %", [this, z](double x) { grade_.zones[(size_t)z].sat = (float)(x / 100.0); });
			u.green = slider(box, TR("Color", "Green ↔ magenta"), -100, 100, 0, 0, QString(),
					 [this, z](double x) { grade_.zones[(size_t)z].green = (float)(x / 100.0); });
			u.yellow = slider(box, TR("Color", "Blue ↔ yellow"), -100, 100, 0, 0, QString(),
					  [this, z](double x) { grade_.zones[(size_t)z].yellow = (float)(x / 100.0); });
			u.bright = slider(box, TR("Color", "Brightness"), -100, 100, 0, 0, QString(),
					  [this, z](double x) { grade_.zones[(size_t)z].bright = (float)(x / 100.0); });
			u.green->SetToolTip(TR("Color", "Balance in this zone only: − greener, + more magenta"));
			u.yellow->SetToolTip(TR("Color", "Balance in this zone only: − bluer, + more yellow"));
			for (knobui::Knob *k : {u.sat, u.green, u.yellow, u.bright})
				col->addWidget(k);
			u.neutral = new QPushButton(TR("Color", "Make neutral"), box);
			u.neutral->setObjectName(QString("colorNeutral%1").arg(z));
			u.neutral->setToolTip(TR("Color", "Eyedropper: then click on the picture what should be grey in this zone — the zone gets the "
							  "opposite shift (click again to refine)"));
			connect(u.neutral, &QPushButton::clicked, this, [this, z, names]() {
				pickWhat_ = z;
				pick_->Arm(TR("Color", "Click what should be grey (%1)").arg(names[z]));
			});
			col->addWidget(u.neutral);
			auto *reset = new QPushButton(TR("Color", "Reset zone"), box);
			connect(reset, &QPushButton::clicked, this, [this, z]() {
				Begin();
				grade_.zones[(size_t)z] = myobs::GradeZone();
				Fill();
				Apply();
			});
			col->addWidget(reset);
			col->addStretch(1);
			mid->addWidget(box, 2);
		}

		/* colour cast */
		auto *cast = new QGroupBox(TR("Color", "Remove a colour cast"), page);
		cast->setObjectName("colorCast");
		cast->setToolTip(TR("Color", "Only in near-grey pixels: the cast of the light goes, saturated colours (clothes, trees, logos) stay"));
		auto *cc = new QVBoxLayout(cast);
		castOn_ = new QCheckBox(TR("Color", "On"), cast);
		connect(castOn_, &QCheckBox::toggled, this, [this](bool on) {
			if (filling_)
				return;
			Begin();
			grade_.cast.on = on;
			Apply();
		});
		cc->addWidget(castOn_);
		auto *castPick = new QPushButton(TR("Color", "Eyedropper: the cast"), cast);
		castPick->setObjectName("colorCastPick");
		castPick->setToolTip(TR("Color", "Then click on the picture where the cast shows (a grey wall in green light)"));
		connect(castPick, &QPushButton::clicked, this, [this]() {
			pickWhat_ = 3;
			pick_->Arm(TR("Color", "Click where the cast shows"));
		});
		cc->addWidget(castPick);
		knobui::Spec hs;
		hs.lo = -180;
		hs.hi = 180;
		hs.def = -130;
		hs.dec = 0;
		hs.unit = "°";
		hs.sign = true;
		castHue_ = new knobui::Knob(TR("Color", "Cast hue"), hs, cast);
		castHue_->SetToolTip(TR("Color", "The hue to remove (vectorscope angle): green −130°, magenta +50°"));
		castHue_->onChanged = [this](double x) {
			Begin();
			grade_.cast.hue = (float)x;
			grade_.cast.on = true;
			Fill();
			Apply();
		};
		cc->addWidget(castHue_, 0, Qt::AlignHCenter);
		castSwatch_ = new QLabel(cast);
		castSwatch_->setMinimumHeight(10);
		cc->addWidget(castSwatch_);
		castWidth_ = slider(cast, TR("Color", "Range width"), 5, 180, 60, 0, "°", [this](double x) { grade_.cast.width = (float)x; });
		castStrength_ = slider(cast, TR("Color", "Strength"), 0, 100, 100, 0, " %", [this](double x) { grade_.cast.strength = (float)(x / 100.0); });
		castProtect_ = slider(cast, TR("Color", "Protect saturated"), 0, 100, 50, 0, " %", [this](double x) { grade_.cast.protect = (float)(x / 100.0); });
		castProtect_->SetToolTip(TR("Color", "Higher: only greyer pixels are cleaned, saturated colours are never touched"));
		for (knobui::Knob *k : {castWidth_, castStrength_, castProtect_})
			cc->addWidget(k);
		auto *zr = new QHBoxLayout();
		const QString shortNames[3] = {TR("Color", "Shadows"), TR("Color", "Mids"), TR("Color", "Highlights")};
		for (int z = 0; z < 3; z++) {
			castZone_[z] = new QCheckBox(shortNames[z], cast);
			connect(castZone_[z], &QCheckBox::toggled, this, [this, z](bool on) {
				if (filling_)
					return;
				Begin();
				grade_.cast.zone[z] = on;
				Apply();
			});
			zr->addWidget(castZone_[z]);
		}
		cc->addLayout(zr);
		cc->addStretch(1);
		mid->addWidget(cast, 2);
		v->addLayout(mid, 1);
		return page;
	}
	void FillZones()
	{
		if (!pick_)
			return;
		showZones_->setChecked(grade_.showZones);
		zLow_->SetValue(grade_.zoneLow * 100.0);
		zHigh_->SetValue(grade_.zoneHigh * 100.0);
		zSoft_->SetValue(grade_.zoneSoft * 100.0);
		for (int z = 0; z < 3; z++) {
			const myobs::GradeZone &zn = grade_.zones[(size_t)z];
			zui_[z].hue->SetValue(zn.hue);
			zui_[z].sat->SetValue(zn.sat * 100.0);
			zui_[z].green->SetValue(zn.green * 100.0);
			zui_[z].yellow->SetValue(zn.yellow * 100.0);
			zui_[z].bright->SetValue(zn.bright * 100.0);
			castZone_[z]->setChecked(grade_.cast.zone[z]);
		}
		castOn_->setChecked(grade_.cast.on);
		castHue_->SetValue(grade_.cast.hue);
		castWidth_->SetValue(grade_.cast.width);
		castStrength_->SetValue(grade_.cast.strength * 100.0);
		castProtect_->SetValue(grade_.cast.protect * 100.0);
		/* the cast's colour: the hue on the vectorscope as a swatch */
		const double a = grade_.cast.hue * kPi / 180.0;
		float rgb[3];
		myobs::WheelRgb((float)(0.3 * std::cos(a)), (float)(0.3 * std::sin(a)), rgb);
		const QColor c = QColor::fromRgbF(std::clamp(0.5f + rgb[0], 0.0f, 1.0f), std::clamp(0.5f + rgb[1], 0.0f, 1.0f), std::clamp(0.5f + rgb[2], 0.0f, 1.0f));
		castSwatch_->setStyleSheet(QString("background: %1;").arg(c.name()));
	}
	/* an eyedropper's click on the picture */
	void Picked(const float c[3])
	{
		Begin();
		if (pickWhat_ >= 0 && pickWhat_ < 3) {
			if (!myobs::NeutralizeZone(grade_, pickWhat_, c)) {
				error_->setText(TR("Color", "This colour is not in that zone: pick something of the zone's brightness, or move the zone edges"));
				return;
			}
		} else if (pickWhat_ == 3) {
			grade_.cast.hue = myobs::CastHueOf(c);
			grade_.cast.on = true;
		}
		Fill();
		Apply();
	}
	void Begin() { editing_.start(); }
	void Apply()
	{
		if (filling_)
			return;
		editing_.start();
		if (LayerMode())
			sw_->SetLayerGrade(IndexOfInput(layerHost_), layerSlot_, grade_);
		else
			myobs::SetInputGrade(Source(), grade_);
		if (saved_)
			saved_();
	}

	myobs::Switcher *sw_;
	std::function<void()> saved_;
	myobs::Grade grade_;
	QComboBox *input_ = nullptr, *presets_ = nullptr, *scopeKind_[2] = {}, *scopeLayout_ = nullptr, *scopeRgb_ = nullptr;
	QPushButton *scopeLog_ = nullptr;
	QBoxLayout *scopesBox_ = nullptr;
	QPushButton *bypass_ = nullptr, *paste_ = nullptr;
	QLabel *target_ = nullptr;
	struct ZoneUi {
		knobui::Knob *hue = nullptr, *sat = nullptr, *green = nullptr, *yellow = nullptr, *bright = nullptr;
		QPushButton *neutral = nullptr;
	};
	ZoneUi zui_[3];
	QTabWidget *tabs_ = nullptr;
	PickView *pick_ = nullptr;
	QPushButton *showZones_ = nullptr;
	knobui::Knob *zLow_ = nullptr, *zHigh_ = nullptr, *zSoft_ = nullptr, *castHue_ = nullptr, *castWidth_ = nullptr, *castStrength_ = nullptr,
		     *castProtect_ = nullptr;
	QCheckBox *castOn_ = nullptr, *castZone_[3] = {};
	QLabel *castSwatch_ = nullptr;
	int pickWhat_ = -1; /* 0..2 neutral in a zone, 3 the cast */
	QWidget *modeBox_ = nullptr;
	QPushButton *modeSource_ = nullptr, *modeLayer_ = nullptr;
	obs_source_t *layerHost_ = nullptr, *layerHolder_ = nullptr; /* compared only, never used: the layer's input host and source */
	int layerSlot_ = -1;
	bool layerMode_ = false;
	QString shownTarget_;
	Wheel *lift_ = nullptr, *gamma_ = nullptr, *gain_ = nullptr, *offset_ = nullptr;
	std::vector<std::pair<Param *, float myobs::Grade::*>> params_;
	Curves *curves_ = nullptr;
	QLabel *lutName_ = nullptr, *error_ = nullptr;
	Scope *scope_[2] = {};
	SourceGrab *grab_ = nullptr;
	QTimer editing_;
	QString inputsSig_;
	bool filling_ = false;
};

/* the grade of an input in the project file: the filter's settings as JSON (none = no key) */
inline QJsonObject ToJson(obs_source_t *input)
{
	if (!myobs::HasInputGrade(input))
		return QJsonObject();
	return QJsonDocument::fromJson(QByteArray::fromStdString(myobs::GradeToJson(myobs::InputGrade(input)))).object();
}
inline void FromJson(obs_source_t *input, const QJsonObject &o)
{
	if (o.isEmpty())
		return;
	myobs::SetInputGrade(input, myobs::GradeFromJson(QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString()));
}

/* commands «color» (core/commands.hpp); findInput: argument -> input index or -1 */
inline void RegisterCommands(myobs::Switcher *sw, std::function<int(const myobs::CommandArgs &, size_t)> findInput,
			     std::function<void()> saved)
{
	myobs::Commands().Register("color", [sw, findInput, saved](const myobs::CommandArgs &a) {
		const int i = findInput(a, 0);
		if (i < 0)
			return false;
		obs_source_t *src = sw->InputSource(i);
		const QString what = QString::fromStdString(myobs::ArgText(a, 1)).toLower();
		myobs::Grade g = myobs::InputGrade(src);
		if (what == "preset") {
			if (!ApplyPreset(QString::fromStdString(myobs::ArgText(a, 2)), g))
				return false;
		} else if (what == "bypass") {
			const QString v = QString::fromStdString(myobs::ArgText(a, 2)).toLower();
			g.bypass = v == "on" || v == "1" || v == "true" ? true : v == "off" || v == "0" || v == "false" ? false : !g.bypass;
		} else if (what == "reset") {
			g = myobs::Grade();
		} else {
			return false;
		}
		myobs::SetInputGrade(src, g);
		if (saved)
			saved();
		return true;
	});
	/* layercolor <input> <layer 1–10> preset <name> | bypass [on|off|toggle] | reset: one layer only */
	myobs::Commands().Register("layercolor", [sw, findInput, saved](const myobs::CommandArgs &a) {
		const int i = findInput(a, 0);
		const int slot = myobs::ArgInt(a, 1, 0) - 1;
		if (i < 0 || slot < 0 || slot >= myobs::kMaxLayers || !sw->Layer(i, slot).input)
			return false;
		const QString what = QString::fromStdString(myobs::ArgText(a, 2)).toLower();
		myobs::Grade g = sw->LayerGrade(i, slot);
		if (what == "preset") {
			if (!ApplyPreset(QString::fromStdString(myobs::ArgText(a, 3)), g))
				return false;
		} else if (what == "bypass") {
			const QString v = QString::fromStdString(myobs::ArgText(a, 3)).toLower();
			g.bypass = v == "on" || v == "1" || v == "true" ? true : v == "off" || v == "0" || v == "false" ? false : !g.bypass;
		} else if (what == "reset") {
			g = myobs::Grade();
		} else {
			return false;
		}
		if (!sw->SetLayerGrade(i, slot, g))
			return false;
		if (saved)
			saved();
		return true;
	});
}

} // namespace colorui
