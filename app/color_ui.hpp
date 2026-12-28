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
 * brightness; the four Edius-style edges on one bar; «Show zones»), the «make neutral» eyedropper per zone and
 * the «Selection» (Edius «Limit», Resolve qualifier: hue, saturation, luminance ranges with slopes on bars,
 * an eyedropper; hue shift, saturation, brightness of what is selected; «Show the selection») on a picture of
 * the graded input that zooms (wheel) and moves (middle button) for the eyedroppers, with the clip's transport
 * under it (off air); built-in presets (green / magenta light in greys, cooler shadows, warmer highlights). */
#pragma once

#include "dialogfit.hpp"
#include "i18n.hpp"
#include "sourcegrab.hpp"

#include <obs.hpp>

#include "clipcontrol.hpp"
#include "colorgrade.hpp"
#include "commands.hpp"
#include "glyphs.hpp"
#include "knob.hpp"
#include "switcher.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QCursor>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHideEvent>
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
#include <QShowEvent>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QCheckBox>
#include <QGroupBox>
#include <QTabWidget>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <optional>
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
			p.arcTo(d, a0 * 180 / kPi, (a1 - a0) * 180 / kPi); /* Qt: counter-clockwise = y up, as the puck */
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

/* ---- a range bar (Edius «Limit»): Slope / Begin / End / Slope, or the four zone edges ---- */

enum class RangeKind { Hue, Sat, Lum, Zones };

/* The bar itself: the gradient of what it measures, the weight drawn over it (what is not selected goes
 * dark), four handles under it. A range: low foot (begin − slope), begin, end, high foot (end + slope);
 * dragging begin or end moves it with its slope, a foot changes the slope, inside the range moves all of
 * it. The hue wraps around: past ±180° the mouse comes in from the other side and the range goes on. Zones:
 * the four luma edges (shadows up to, mids from, mids up to, highlights from); inside the mids moves all
 * four. Shift: finer. Right click: the default (as everywhere in the program). */
class RangeTrack : public QWidget {
public:
	using Points = std::array<double, 4>;
	RangeTrack(RangeKind kind, QWidget *parent) : QWidget(parent), kind_(kind)
	{
		wrap_ = kind == RangeKind::Hue;
		lo_ = kind == RangeKind::Hue ? -180.0 : 0.0;
		hi_ = kind == RangeKind::Hue ? 180.0 : kind == RangeKind::Sat ? 2.0 : 1.0;
		setMinimumWidth(220);
		setFixedHeight(BarH() + 16);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setMouseTracking(true);
	}
	void SetPoints(const Points &p)
	{
		if (drag_ >= 0)
			return; /* never under the operator's hand */
		p_ = Normal(p);
		update();
	}
	const Points &GetPoints() const { return p_; }
	void SetOn(bool on)
	{
		on_ = on;
		update();
	}
	void SetBarHue(double deg)
	{
		if (barHue_ == deg)
			return;
		barHue_ = deg;
		update();
	}
	bool Dragging() const { return drag_ >= 0; }
	/* valid points: ordered, inside the bar; the hue: begin..end centred within one turn, all of it <= 360° */
	Points Normal(Points p) const
	{
		for (double &v : p)
			if (!std::isfinite(v))
				v = 0.0;
		for (int i = 1; i < 4; i++)
			p[i] = std::max(p[i], p[i - 1]);
		if (!wrap_) {
			for (double &v : p)
				v = std::clamp(v, lo_, hi_);
			return p;
		}
		if (p[2] - p[1] > 360.0) {
			p[2] = p[1] + 360.0;
			p[0] = p[1];
			p[3] = p[2];
		}
		const double slopes = (p[1] - p[0]) + (p[3] - p[2]), excess = (p[3] - p[0]) - 360.0;
		if (excess > 0.0 && slopes > 0.0) { /* the slopes give way */
			const double k = std::max(0.0, (slopes - excess) / slopes);
			p[0] = p[1] - (p[1] - p[0]) * k;
			p[3] = p[2] + (p[3] - p[2]) * k;
		}
		const double turns = std::floor(((p[1] + p[2]) / 2.0 + 180.0) / 360.0);
		for (double &v : p)
			v -= turns * 360.0;
		return p;
	}
	std::function<void()> begin, changed, reset;
	std::function<void(bool)> dragging; /* a drag starts (true) / ends (false) */

protected:
	static constexpr double kM = 8.0, kTri = 5.0, kHit = 7.0;
	int BarH() const { return kind_ == RangeKind::Zones ? 26 : 20; }
	QRectF Bar() const { return QRectF(kM, 2.0, std::max(10.0, width() - 2.0 * kM), BarH()); }
	/* a value where the bar shows it (the hue: within -180..180) */
	double Vis(double v) const
	{
		if (!wrap_)
			return v;
		double t = std::fmod(v - lo_, 360.0);
		if (t < 0.0)
			t += 360.0;
		return lo_ + t;
	}
	double X(double v) const
	{
		const QRectF b = Bar();
		return b.left() + (Vis(v) - lo_) / (hi_ - lo_) * b.width();
	}
	double ValueAt(double x) const
	{
		const QRectF b = Bar();
		return lo_ + (x - b.left()) / b.width() * (hi_ - lo_);
	}
	double Weight(double x) const
	{
		myobs::GradeRange r;
		r.on = true;
		r.begin = (float)p_[1];
		r.end = (float)p_[2];
		r.slopeLow = (float)(p_[1] - p_[0]);
		r.slopeHigh = (float)(p_[3] - p_[2]);
		return myobs::RangeWeight(r, (float)x, wrap_);
	}
	QColor BarColor(double x) const
	{
		float rgb[3];
		if (kind_ == RangeKind::Hue) {
			myobs::HueBarRgb((float)x, rgb);
		} else if (kind_ == RangeKind::Sat) { /* grey -> the colour of the selected hue (1 = chroma 0.5, the bar colour has 0.28) */
			float c[3];
			myobs::HueBarRgb((float)barHue_, c);
			const float k = (float)(x * 0.5 / 0.28);
			for (int i = 0; i < 3; i++)
				rgb[i] = std::clamp(0.5f + (c[i] - 0.5f) * k, 0.0f, 1.0f);
		} else {
			rgb[0] = rgb[1] = rgb[2] = (float)std::clamp(x, 0.0, 1.0);
		}
		return QColor::fromRgbF(rgb[0], rgb[1], rgb[2]);
	}
	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		const QRectF b = Bar();
		const int n = std::max(1, (int)std::ceil(b.width()));
		const double step = b.width() / n;
		if (kind_ == RangeKind::Zones) {
			/* above: the brightness; below: the zones (shadows blue, mids grey, highlights yellow) */
			const QRectF up(b.left(), b.top(), b.width(), b.height() / 2.0), down(b.left(), up.bottom(), b.width(), b.height() - up.height());
			QLinearGradient lg(up.topLeft(), up.topRight());
			lg.setColorAt(0.0, Qt::black);
			lg.setColorAt(1.0, Qt::white);
			g.fillRect(up, lg);
			myobs::Grade gr;
			for (int i = 0; i < 4; i++)
				gr.zoneEdges[(size_t)i] = (float)p_[(size_t)i];
			const myobs::GradeParams pr = myobs::MakeParams(gr, nullptr);
			static const float col[3][3] = {{0.15f, 0.3f, 0.8f}, {0.5f, 0.5f, 0.5f}, {1.0f, 0.85f, 0.2f}};
			for (int i = 0; i < n; i++) {
				float w[3];
				myobs::ZoneWeights(pr, (float)(lo_ + (i + 0.5) / n * (hi_ - lo_)), w);
				float c[3];
				for (int k = 0; k < 3; k++)
					c[k] = std::clamp(w[0] * col[0][k] + w[1] * col[1][k] + w[2] * col[2][k], 0.0f, 1.0f);
				g.fillRect(QRectF(down.left() + i * step, down.top(), step + 0.5, down.height()), QColor::fromRgbF(c[0], c[1], c[2]));
			}
		} else {
			std::vector<double> w((size_t)n, 1.0);
			for (int i = 0; i < n; i++) {
				const double v = lo_ + (i + 0.5) / n * (hi_ - lo_);
				const QRectF c(b.left() + i * step, b.top(), step + 0.5, b.height());
				g.fillRect(c, BarColor(v));
				if (on_) {
					w[(size_t)i] = Weight(v);
					g.fillRect(c, QColor(0, 0, 0, (int)std::lround((1.0 - w[(size_t)i]) * 170.0)));
				}
			}
			g.setRenderHint(QPainter::Antialiasing);
			if (on_) { /* the weight: 1 = fully selected (top), 0 = not (bottom) */
				QPainterPath path;
				for (int i = 0; i < n; i++) {
					const QPointF pt(b.left() + (i + 0.5) * step, b.bottom() - 2.0 - w[(size_t)i] * (b.height() - 5.0));
					if (i == 0)
						path.moveTo(pt);
					else
						path.lineTo(pt);
				}
				g.setBrush(Qt::NoBrush);
				g.setPen(QPen(QColor(0, 0, 0, 140), 3.0));
				g.drawPath(path);
				g.setPen(QPen(QColor(255, 255, 255, 230), 1.5));
				g.drawPath(path);
			} else {
				g.fillRect(b, QColor(40, 42, 46, 160)); /* this range is not used */
			}
		}
		g.setRenderHint(QPainter::Antialiasing);
		g.setBrush(Qt::NoBrush);
		g.setPen(QPen(QColor("#3a3f47"), 1));
		g.drawRect(b);
		static const QColor normal("#e4e6ea"), foot("#9aa0a8"), hot("#ff9a3c");
		for (int i = 0; i < 4; i++) {
			const bool isFoot = kind_ != RangeKind::Zones && (i == 0 || i == 3);
			const bool lit = drag_ == i || drag_ == 4 || (drag_ < 0 && (hover_ == i || hover_ == 4));
			const QColor c = lit ? hot : isFoot ? foot : normal;
			const double x = X(p_[(size_t)i]);
			g.setPen(QPen(c, isFoot ? 1.0 : 1.5, isFoot ? Qt::DashLine : Qt::SolidLine));
			g.drawLine(QPointF(x, b.top()), QPointF(x, b.bottom()));
			QPainterPath tri;
			tri.moveTo(x, b.bottom() + 1.0);
			tri.lineTo(x - kTri, b.bottom() + 1.0 + kTri * 1.6);
			tri.lineTo(x + kTri, b.bottom() + 1.0 + kTri * 1.6);
			tri.closeSubpath();
			g.setPen(QPen(QColor(0, 0, 0, 170), 1));
			g.setBrush(c);
			g.drawPath(tri);
		}
	}
	/* the handle under the mouse; handles at one place: left of it the lower one, right of it the higher one */
	int Hit(double mx) const
	{
		int best = -1;
		double bestD = 1e9;
		for (int i = 0; i < 4; i++) {
			const double x = X(p_[(size_t)i]), d = std::fabs(x - mx);
			if (d > kHit)
				continue;
			if (d < bestD - 0.5 || (std::fabs(d - bestD) <= 0.5 && mx > x)) {
				best = i;
				bestD = d;
			}
		}
		return best;
	}
	/* inside the range (zones: inside the mids): the whole of it moves */
	bool Inside(double mx) const
	{
		const double v = ValueAt(mx);
		if (kind_ == RangeKind::Zones)
			return v > p_[1] && v < p_[2];
		if (!wrap_)
			return v > p_[0] && v < p_[3];
		double t = std::fmod(v - p_[0], 360.0);
		if (t < 0.0)
			t += 360.0;
		return t < p_[3] - p_[0];
	}
	/* handle h (0..3, 4 = all) of the points q moved by d */
	Points Moved(const Points &q, int h, double d) const
	{
		Points r = q;
		if (kind_ == RangeKind::Zones) {
			if (h == 4) {
				const double dd = std::min(std::max(d, lo_ - q[0]), hi_ - q[3]);
				for (double &v : r)
					v += dd;
			} else {
				const double lower = h > 0 ? q[(size_t)h - 1] : lo_, upper = h < 3 ? q[(size_t)h + 1] : hi_;
				r[(size_t)h] = std::min(std::max(q[(size_t)h] + d, lower), upper);
			}
			return Normal(r);
		}
		const double sl = q[1] - q[0], sh = q[3] - q[2];
		const double lo = wrap_ ? -1e9 : lo_, hi = wrap_ ? 1e9 : hi_;
		switch (h) {
		case 0:
			r[0] = std::max(std::min(q[0] + d, q[1]), lo);
			break;
		case 1:
			r[1] = std::max(std::min(q[1] + d, q[2]), lo);
			r[0] = std::max(r[1] - sl, lo);
			break;
		case 2:
			r[2] = std::min(std::max(q[2] + d, q[1]), hi);
			r[3] = std::min(r[2] + sh, hi);
			break;
		case 3:
			r[3] = std::min(std::max(q[3] + d, q[2]), hi);
			break;
		default: {
			const double dd = std::min(std::max(d, lo - q[0]), hi - q[3]);
			for (double &v : r)
				v += dd;
			break;
		}
		}
		return Normal(r);
	}
	void mousePressEvent(QMouseEvent *e) override
	{
		if (e->button() == Qt::RightButton) {
			if (drag_ < 0 && reset)
				reset();
			return;
		}
		if (e->button() != Qt::LeftButton)
			return;
		const double mx = e->position().x();
		int h = Hit(mx);
		if (h < 0 && Inside(mx))
			h = 4;
		if (h < 0)
			return;
		drag_ = h;
		press_ = p_;
		acc_ = 0.0;
		last_ = mx;
		if (begin)
			begin();
		if (dragging)
			dragging(true);
		update();
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		const double mx = e->position().x();
		if (drag_ < 0) {
			const int h = Hit(mx);
			const int hv = h >= 0 ? h : Inside(mx) ? 4 : -1;
			if (hv != hover_) {
				hover_ = hv;
				setCursor(hv >= 0 ? Qt::SizeHorCursor : Qt::ArrowCursor);
				update();
			}
			return;
		}
		if (!(e->buttons() & Qt::LeftButton)) {
			End();
			return;
		}
		const QRectF b = Bar();
		double dx = mx - last_;
		last_ = mx;
		if (std::fabs(dx) > b.width() / 2.0)
			dx = 0.0; /* a late event from before the cursor was carried round */
		const double fine = (e->modifiers() & Qt::ShiftModifier) ? 0.2 : 1.0;
		acc_ += dx * fine * (hi_ - lo_) / b.width();
		p_ = Moved(press_, drag_, acc_);
		if (wrap_ && (mx > b.right() + 2.0 || mx < b.left() - 2.0)) { /* the hue goes on: the mouse comes in from the other side */
			const double nx = mx > b.right() ? mx - b.width() : mx + b.width();
			QCursor::setPos(mapToGlobal(QPoint((int)std::lround(nx), (int)std::lround(e->position().y()))));
			last_ = nx;
		}
		update();
		if (changed)
			changed();
	}
	void mouseReleaseEvent(QMouseEvent *e) override
	{
		if (e->button() == Qt::LeftButton)
			End();
	}
	void leaveEvent(QEvent *) override
	{
		if (drag_ < 0 && hover_ >= 0) {
			hover_ = -1;
			update();
		}
	}

private:
	void End()
	{
		if (drag_ < 0)
			return;
		drag_ = -1;
		update();
		if (dragging)
			dragging(false);
	}

	RangeKind kind_;
	bool wrap_ = false, on_ = true;
	double lo_ = 0.0, hi_ = 1.0, barHue_ = -130.0;
	Points p_{0.2, 0.4, 0.6, 0.8}, press_{};
	int drag_ = -1, hover_ = -1;
	double acc_ = 0.0, last_ = 0.0;
};

/* The bar with its checkbox (a range of the selection is used or not) and four numbers under it: Slope /
 * Begin / End / Slope (the slopes as widths), or the four zone edges in %. */
class RangeBar : public QWidget {
public:
	RangeBar(RangeKind kind, const QString &title, QWidget *parent) : QWidget(parent), kind_(kind)
	{
		/* the name (a checkbox) left of the bar, the numbers under the bar */
		auto *v = new QGridLayout(this);
		v->setContentsMargins(0, 0, 0, 0);
		v->setHorizontalSpacing(6);
		v->setVerticalSpacing(1);
		if (kind == RangeKind::Zones) {
			auto *t = new QLabel(title, this);
			t->setWordWrap(true);
			title_ = t;
			v->addWidget(t, 0, 0, Qt::AlignLeft | Qt::AlignVCenter);
		} else {
			check_ = new QCheckBox(title, this);
			check_->setToolTip(TR("Color", "Use this range in the selection (off: any value is selected)"));
			title_ = check_;
			v->addWidget(check_, 0, 0, Qt::AlignLeft | Qt::AlignVCenter);
			connect(check_, &QCheckBox::toggled, this, [this](bool on) {
				track_->SetOn(on);
				if (filling_)
					return;
				if (begin)
					begin();
				if (changed)
					changed();
			});
		}
		track_ = new RangeTrack(kind, this);
		const QString how = kind == RangeKind::Zones
					    ? TR("Color", "Drag a handle, or the mids to move all four; while dragging, the picture shows the zones. "
							  "Shift — finer, right click — default.")
					    : TR("Color", "Drag Begin / End, a slope (the dashed handles: a soft edge) or the inside of the range to "
							  "move all of it; while dragging, the picture shows the selection. Shift — finer, right click — default.");
		const QString what =
			kind == RangeKind::Hue	 ? TR("Color", "Hue on the vectorscope: green −130°, magenta +50°, skin about +123°; past ±180° the range goes on from the other side.")
			: kind == RangeKind::Sat ? TR("Color", "Saturation: left grey, right a strong colour.")
			: kind == RangeKind::Lum ? TR("Color", "Brightness: left black, right white.")
						 : TR("Color", "Shadows (blue) up to the first handle, mids (grey) between the middle two, highlights "
								       "(yellow) from the last one; smooth transitions between them.");
		track_->setToolTip(what + "\n" + how);
		v->addWidget(track_, 0, 1);
		v->setColumnStretch(1, 1);
		auto *grid = new QGridLayout();
		grid->setContentsMargins(0, 0, 0, 0);
		grid->setHorizontalSpacing(6);
		grid->setVerticalSpacing(0);
		QString names[4], tips[4];
		if (kind == RangeKind::Zones) {
			names[0] = TR("Color", "Shadows up to");
			names[1] = TR("Color", "Mids from");
			names[2] = TR("Color", "Mids up to");
			names[3] = TR("Color", "Highlights from");
			tips[0] = TR("Color", "Below this brightness only the shadows; above it the shadows fade into the mids");
			tips[1] = TR("Color", "From this brightness only the mids");
			tips[2] = TR("Color", "Up to this brightness only the mids; above it the mids fade into the highlights");
			tips[3] = TR("Color", "From this brightness only the highlights");
		} else {
			names[0] = names[3] = TR("Color", "Slope");
			names[1] = TR("Color", "Begin");
			names[2] = TR("Color", "End");
			tips[0] = TR("Color", "Soft edge below the range: how far below Begin the selection fades out");
			tips[1] = TR("Color", "Where the fully selected part begins");
			tips[2] = TR("Color", "Where the fully selected part ends");
			tips[3] = TR("Color", "Soft edge above the range: how far above End the selection fades out");
		}
		const double s = Scale();
		for (int i = 0; i < 4; i++) {
			auto *l = new QLabel(names[i], this);
			l->setWordWrap(true);
			l->setAlignment(Qt::AlignHCenter | Qt::AlignBottom);
			l->setToolTip(tips[i]);
			l->setStyleSheet("color: #9aa0a8;");
			spin_[i] = new QDoubleSpinBox(this);
			spin_[i]->setDecimals(kind == RangeKind::Hue ? 0 : 1);
			spin_[i]->setSuffix(kind == RangeKind::Hue ? QString::fromUtf8("°") : QString(" %"));
			spin_[i]->setKeyboardTracking(false);
			spin_[i]->setToolTip(tips[i]);
			const bool slope = kind != RangeKind::Zones && (i == 0 || i == 3);
			if (kind == RangeKind::Hue)
				spin_[i]->setRange(slope ? 0.0 : -360.0, 360.0);
			else
				spin_[i]->setRange(0.0, (kind == RangeKind::Sat ? 2.0 : 1.0) * s);
			grid->addWidget(l, 0, i);
			grid->addWidget(spin_[i], 1, i);
			grid->setColumnStretch(i, 1);
			connect(spin_[i], &QDoubleSpinBox::valueChanged, this, [this, i](double x) {
				if (filling_)
					return;
				FromField(i, x);
			});
		}
		v->addLayout(grid, 1, 1);
		track_->begin = [this]() {
			if (begin)
				begin();
		};
		track_->changed = [this]() {
			ShowFields();
			if (changed)
				changed();
		};
		track_->dragging = [this](bool on) {
			if (dragging)
				dragging(on);
		};
		track_->reset = [this]() { Reset(); };
		ShowFields();
	}

	void SetRange(const myobs::GradeRange &r)
	{
		filling_ = true;
		if (check_)
			check_->setChecked(r.on);
		track_->SetOn(r.on);
		const double b = r.begin, e = std::max(r.begin, r.end);
		track_->SetPoints({b - std::max(0.0f, r.slopeLow), b, e, e + std::max(0.0f, r.slopeHigh)});
		filling_ = false;
		ShowFields();
	}
	myobs::GradeRange Range() const
	{
		const RangeTrack::Points &p = track_->GetPoints();
		myobs::GradeRange r;
		r.on = check_ ? check_->isChecked() : true;
		r.begin = (float)p[1];
		r.end = (float)p[2];
		r.slopeLow = (float)(p[1] - p[0]);
		r.slopeHigh = (float)(p[3] - p[2]);
		return r;
	}
	void SetEdges(const std::array<float, 4> &e)
	{
		track_->SetPoints({e[0], e[1], e[2], e[3]});
		ShowFields();
	}
	std::array<float, 4> Edges() const
	{
		const RangeTrack::Points &p = track_->GetPoints();
		return {(float)p[0], (float)p[1], (float)p[2], (float)p[3]};
	}
	void SetDefaultRange(const myobs::GradeRange &r) { defRange_ = r; }
	void SetDefaultEdges(const std::array<float, 4> &e) { defEdges_ = e; }
	/* the saturation bar in the colour of the selected hue */
	void SetBarHue(double deg) { track_->SetBarHue(deg); }
	bool Dragging() const { return track_->Dragging(); }
	/* bars one under the other: their names equally wide, the bars aligned */
	int TitleWidth() const { return title_->sizeHint().width(); }
	void SetTitleWidth(int w) { title_->setMinimumWidth(w); }

	std::function<void()> begin, changed;
	std::function<void(bool)> dragging;

private:
	double Scale() const { return kind_ == RangeKind::Hue ? 1.0 : 100.0; }
	void ShowFields()
	{
		const RangeTrack::Points &p = track_->GetPoints();
		const double v[4] = {kind_ == RangeKind::Zones ? p[0] : p[1] - p[0], p[1], p[2], kind_ == RangeKind::Zones ? p[3] : p[3] - p[2]};
		const bool was = filling_;
		filling_ = true;
		for (int i = 0; i < 4; i++)
			if (!spin_[i]->hasFocus() || track_->Dragging())
				spin_[i]->setValue(v[i] * Scale());
		filling_ = was;
	}
	/* a number typed (or stepped) in a field */
	void FromField(int i, double x)
	{
		RangeTrack::Points p = track_->GetPoints();
		const double v = x / Scale();
		if (kind_ == RangeKind::Zones) {
			p[(size_t)i] = v;
		} else {
			double b = p[1], e = p[2], sl = p[1] - p[0], sh = p[3] - p[2];
			if (i == 0)
				sl = std::max(0.0, v);
			else if (i == 3)
				sh = std::max(0.0, v);
			else if (i == 1) {
				b = v;
				e = std::max(e, b);
			} else {
				e = v;
				b = std::min(b, e);
			}
			p = {b - sl, b, e, e + sh};
		}
		if (begin)
			begin();
		track_->SetPoints(p);
		ShowFields();
		if (changed)
			changed();
	}
	void Reset()
	{
		if (begin)
			begin();
		if (kind_ == RangeKind::Zones)
			SetEdges(defEdges_);
		else
			SetRange(defRange_);
		if (changed)
			changed();
	}

	RangeKind kind_;
	QCheckBox *check_ = nullptr;
	QWidget *title_ = nullptr;
	RangeTrack *track_ = nullptr;
	QDoubleSpinBox *spin_[4] = {};
	myobs::GradeRange defRange_;
	std::array<float, 4> defEdges_{0.2f, 0.4f, 0.6f, 0.8f};
	bool filling_ = false;
};

/* ---- the graded picture for the eyedroppers: zoom and move it to pick the very pixels ---- */

/* Wheel: zoom at the mouse (1×..16×), the middle button held: move the picture, right click: the whole
 * picture again. Left click with an eyedropper armed: the colour there (5 × 5 px of the picture, 3 × 3 when
 * zoomed in more than 4×). */
class PickView : public QWidget {
public:
	explicit PickView(QWidget *parent) : QWidget(parent)
	{
		setMinimumSize(480, 270);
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
		Cursor();
		update();
		if (what.isEmpty() && disarmed)
			disarmed();
	}
	std::function<void()> disarmed; /* the eyedropper done (picked or not) */
	bool Armed() const { return !armed_.isEmpty(); }
	double Zoom() const { return zoom_; }
	void ResetZoom()
	{
		zoom_ = 1.0;
		cu_ = cv_ = 0.5;
		update();
	}
	/* a click on the picture: the colour there (video gamma 0..1) */
	std::function<void(const float[3])> picked;

protected:
	static constexpr double kMaxZoom = 16.0;
	/* the whole picture in the widget */
	QRectF Fit() const
	{
		if (img_.isNull())
			return QRectF(rect());
		const double k = std::min(width() / (double)img_.width(), height() / (double)img_.height());
		const QSizeF sz(img_.width() * k, img_.height() * k);
		return QRectF(QPointF((width() - sz.width()) / 2, (height() - sz.height()) / 2), sz);
	}
	/* the picture as shown (zoomed, moved; never moved away from the edges) */
	QRectF Shown() const
	{
		const QRectF f = Fit();
		const QSizeF s(f.width() * zoom_, f.height() * zoom_);
		const QPointF c = QRectF(rect()).center();
		double x = c.x() - cu_ * s.width(), y = c.y() - cv_ * s.height();
		x = s.width() <= width() ? (width() - s.width()) / 2 : std::clamp(x, width() - s.width(), 0.0);
		y = s.height() <= height() ? (height() - s.height()) / 2 : std::clamp(y, height() - s.height(), 0.0);
		return QRectF(QPointF(x, y), s);
	}
	/* remember where the picture is (its point in the widget's centre) */
	void Keep(const QRectF &r)
	{
		const QPointF c = QRectF(rect()).center();
		cu_ = r.width() > 0 ? (c.x() - r.left()) / r.width() : 0.5;
		cv_ = r.height() > 0 ? (c.y() - r.top()) / r.height() : 0.5;
		const QRectF s = Shown(); /* inside the edges */
		cu_ = s.width() > 0 ? (c.x() - s.left()) / s.width() : 0.5;
		cv_ = s.height() > 0 ? (c.y() - s.top()) / s.height() : 0.5;
	}
	/* the picture's pixel under a point of the widget; false = not on the picture */
	bool PixelAt(QPointF p, int &px, int &py) const
	{
		if (img_.isNull())
			return false;
		const QRectF r = Shown();
		if (!r.contains(p))
			return false;
		px = std::clamp((int)std::floor((p.x() - r.left()) / r.width() * img_.width()), 0, img_.width() - 1);
		py = std::clamp((int)std::floor((p.y() - r.top()) / r.height() * img_.height()), 0, img_.height() - 1);
		return true;
	}
	int Radius() const { return zoom_ > 4.0 ? 1 : 2; }
	void Cursor()
	{
		setCursor(panning_ ? Qt::ClosedHandCursor : armed_.isEmpty() ? Qt::ArrowCursor : Qt::CrossCursor);
	}
	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.fillRect(rect(), QColor("#0b0c0e"));
		if (!img_.isNull()) {
			const QRectF r = Shown();
			const QRectF vis = r.intersected(QRectF(rect()));
			if (!vis.isEmpty()) { /* only the part in sight */
				const double kx = img_.width() / r.width(), ky = img_.height() / r.height();
				const QRectF src((vis.left() - r.left()) * kx, (vis.top() - r.top()) * ky, vis.width() * kx, vis.height() * ky);
				g.setRenderHint(QPainter::SmoothPixmapTransform, r.width() / img_.width() < 2.0); /* zoomed in: the pixels as they are */
				g.drawImage(vis, img_, src);
			}
			/* the eyedropper: the pixels it will average */
			int px = 0, py = 0;
			if (!armed_.isEmpty() && hover_ && PixelAt(*hover_, px, py)) {
				const int rad = Radius();
				const double sx = r.width() / img_.width(), sy = r.height() / img_.height();
				const QRectF box(r.left() + (px - rad) * sx, r.top() + (py - rad) * sy, (2 * rad + 1) * sx, (2 * rad + 1) * sy);
				if (box.width() >= 4.0) {
					g.setPen(QPen(QColor(0, 0, 0, 200), 3));
					g.drawRect(box);
					g.setPen(QPen(QColor("#ff9a3c"), 1));
					g.drawRect(box);
				}
			}
		}
		const QFontMetrics fm = fontMetrics();
		if (!armed_.isEmpty()) {
			g.setPen(QColor("#ff9a3c"));
			g.drawRect(rect().adjusted(0, 0, -1, -1));
			const QRect band(0, 0, width(), fm.height() + 6);
			g.fillRect(band, QColor(0, 0, 0, 170));
			g.drawText(band.adjusted(4, 0, -4, 0), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, armed_);
		}
		/* the zoom, bottom right */
		const QString z = QString::fromUtf8("%1×").arg(zoom_, 0, 'f', zoom_ < 10.0 ? 1 : 0);
		const int tw = fm.horizontalAdvance(z) + 12, th = fm.height() + 4;
		const QRect zr(width() - tw - 4, height() - th - 4, tw, th);
		g.fillRect(zr, QColor(0, 0, 0, 170));
		g.setPen(zoom_ > 1.0 ? QColor("#ff9a3c") : QColor("#9aa0a8"));
		g.drawText(zr, Qt::AlignCenter, z);
	}
	void wheelEvent(QWheelEvent *e) override
	{
		const int dy = e->angleDelta().y();
		if (dy == 0 || img_.isNull()) {
			e->ignore();
			return;
		}
		const QPointF at = e->position();
		const QRectF r = Shown();
		const double u = (at.x() - r.left()) / r.width(), v = (at.y() - r.top()) / r.height();
		const double z = std::clamp(zoom_ * std::pow(1.25, dy / 120.0), 1.0, kMaxZoom);
		if (z == zoom_) {
			e->accept();
			return;
		}
		if (z <= 1.0) {
			ResetZoom();
			e->accept();
			return;
		}
		/* the point under the mouse stays under the mouse */
		const QRectF f = Fit();
		const QSizeF s(f.width() * z, f.height() * z);
		zoom_ = z;
		Keep(QRectF(QPointF(at.x() - u * s.width(), at.y() - v * s.height()), s));
		update();
		e->accept();
	}
	void mousePressEvent(QMouseEvent *e) override
	{
		if (e->button() == Qt::RightButton) { /* right click: the whole picture (as everywhere in the program: right = reset) */
			ResetZoom();
			return;
		}
		if (e->button() == Qt::MiddleButton) {
			panning_ = true;
			last_ = e->position();
			Cursor();
			return;
		}
		if (armed_.isEmpty() || e->button() != Qt::LeftButton)
			return;
		int cx = 0, cy = 0;
		if (!PixelAt(e->position(), cx, cy))
			return;
		const QImage im = img_.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
		const int rad = Radius();
		double sum[3] = {0, 0, 0};
		int n = 0;
		for (int y = std::max(0, cy - rad); y <= std::min(im.height() - 1, cy + rad); y++)
			for (int x = std::max(0, cx - rad); x <= std::min(im.width() - 1, cx + rad); x++) {
				const uchar *p = im.constScanLine(y) + x * 4;
				if (p[3] < 8)
					continue;
				for (int c = 0; c < 3; c++)
					sum[c] += p[c] / (double)p[3]; /* un-premultiplied */
				n++;
			}
		Arm(QString());
		if (!n || !picked)
			return;
		const float v[3] = {(float)(sum[0] / n), (float)(sum[1] / n), (float)(sum[2] / n)};
		picked(v);
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (panning_) {
			if (!(e->buttons() & Qt::MiddleButton)) {
				panning_ = false;
				Cursor();
				return;
			}
			const QPointF d = e->position() - last_;
			last_ = e->position();
			Keep(Shown().translated(d));
			update();
			return;
		}
		hover_ = e->position();
		if (!armed_.isEmpty())
			update();
	}
	void mouseReleaseEvent(QMouseEvent *e) override
	{
		if (e->button() == Qt::MiddleButton && panning_) {
			panning_ = false;
			Cursor();
		}
	}
	void leaveEvent(QEvent *) override
	{
		hover_.reset();
		if (!armed_.isEmpty())
			update();
	}

private:
	QImage img_;
	QString armed_;
	double zoom_ = 1.0, cu_ = 0.5, cv_ = 0.5; /* the zoom; the picture's point (0..1) in the widget's centre */
	bool panning_ = false;
	QPointF last_;
	std::optional<QPointF> hover_;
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
			UpdateGrabSize(); /* the zones tab: a bigger picture for the eyedroppers */
			RefreshClip();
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

		/* 640 x 360 of the graded input, every 2nd engine frame, read back a frame later (no stall); on the zones
		 * tab the input's own size (UpdateGrabSize) */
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
			UpdateGrabSize(); /* the input's size may change */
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
		myobs::SetSelectionPickView(false);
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

protected:
	void showEvent(QShowEvent *e) override
	{
		QDialog::showEvent(e);
		UpdateGrabSize();
	}
	void hideEvent(QHideEvent *e) override
	{
		QDialog::hideEvent(e);
		UpdateGrabSize(false); /* closed: back to the small picture */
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
		UpdateGrabSize();
		ShowTarget();
		Fill();
		RefreshClip();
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
			Begin();
			grade_.showZones = on;
			if (on)
				grade_.cast.show = false; /* one picture at a time */
			Apply();
			FillShowButtons();
		});
		top->addWidget(showZones_);
		v->addLayout(top);

		auto *mid = new QHBoxLayout();
		/* the picture (zoom, move), the clip's transport, the zone edges */
		auto *left = new QVBoxLayout();
		pick_ = new PickView(page);
		pick_->setObjectName("colorPicture");
		pick_->setToolTip(TR("Color", "The graded input. With an eyedropper armed: click what should be grey (a wall, a shirt, asphalt) "
					      "or the colour of the cast") +
				  "\n" +
				  TR("Color", "Wheel — zoom in at the mouse (up to 16×), middle button held — move the picture, right click — the "
					      "whole picture"));
		pick_->picked = [this](const float c[3]) { Picked(c); };
		pick_->disarmed = []() { myobs::SetSelectionPickView(false); };
		left->addWidget(pick_, 1);
		left->addWidget(BuildClipRow(page));
		zoneBar_ = new RangeBar(RangeKind::Zones, TR("Color", "<b>Zone edges</b> (brightness)"), page);
		zoneBar_->setObjectName("colorZoneEdges");
		zoneBar_->SetDefaultEdges(myobs::Grade().zoneEdges);
		zoneBar_->begin = [this]() { Begin(); };
		zoneBar_->changed = [this]() {
			grade_.zoneEdges = zoneBar_->Edges();
			Apply();
		};
		zoneBar_->dragging = [this](bool on) { DragView(true, on); };
		left->addWidget(zoneBar_);
		mid->addLayout(left, 5);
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
			connect(u.neutral, &QPushButton::clicked, this, [this, z, names]() { ArmPick(z, TR("Color", "Click what should be grey (%1)").arg(names[z])); });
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

		/* the selection («Выборка», Edius «Limit», Resolve qualifier): hue, saturation, luminance; what is selected is corrected */
		auto *sel = new QGroupBox(TR("Color", "Selection (colour cast)"), page);
		sel->setObjectName("colorCast");
		sel->setToolTip(TR("Color", "Select pixels by hue, saturation and brightness (like «Limit» in Edius or the qualifier in Resolve) and "
					    "correct only them: remove the cast of the light or turn it to another hue"));
		auto *sc = new QVBoxLayout(sel);
		auto *selTop = new QHBoxLayout();
		castOn_ = new QCheckBox(TR("Color", "On"), sel);
		castOn_->setObjectName("colorCastOn");
		castOn_->setToolTip(TR("Color", "The selection and its correction work (on air too)"));
		connect(castOn_, &QCheckBox::toggled, this, [this](bool on) {
			if (filling_)
				return;
			Begin();
			grade_.cast.on = on;
			Apply();
		});
		selTop->addWidget(castOn_);
		selTop->addStretch(1);
		selShow_ = new QPushButton(TR("Color", "Show the selection"), sel);
		selShow_->setObjectName("colorShowSelection");
		selShow_->setCheckable(true);
		selShow_->setToolTip(TR("Color", "The picture in this window: the selected pixels in colour, the rest dark grey (never on air; "
						 "the selection must be on). Also shown while a handle of the selection is dragged."));
		connect(selShow_, &QPushButton::toggled, this, [this](bool on) {
			if (filling_)
				return;
			Begin();
			grade_.cast.show = on;
			if (on)
				grade_.showZones = false; /* one picture at a time */
			Apply();
			FillShowButtons();
		});
		selTop->addWidget(selShow_);
		sc->addLayout(selTop);
		auto *castPick = new QPushButton(TR("Color", "Eyedropper: pick the colour"), sel);
		castPick->setObjectName("colorCastPick");
		castPick->setToolTip(TR("Color", "Then click on the picture the colour to select (a grey wall in green light): the hue range is "
						 "centred on it and the selection turns on. Zoom the picture with the wheel to hit the very pixels."));
		connect(castPick, &QPushButton::clicked, this, [this]() { ArmPick(3, TR("Color", "Click the colour to select")); });
		sc->addWidget(castPick);
		auto range = [&](RangeKind k, const QString &title, myobs::GradeRange myobs::GradeCast::*field, const char *name) {
			auto *r = new RangeBar(k, title, sel);
			r->setObjectName(name);
			r->SetDefaultRange(myobs::GradeCast().*field);
			r->begin = [this]() { Begin(); };
			r->changed = [this, r, field]() {
				grade_.cast.*field = r->Range();
				UpdateSatHue();
				Apply();
			};
			r->dragging = [this](bool on) { DragView(false, on); };
			sc->addWidget(r);
			return r;
		};
		selHue_ = range(RangeKind::Hue, TR("Color", "Hue"), &myobs::GradeCast::hue, "colorSelHue");
		selSat_ = range(RangeKind::Sat, TR("Color", "Saturation"), &myobs::GradeCast::sat, "colorSelSat");
		selLum_ = range(RangeKind::Lum, TR("Color", "Luminance"), &myobs::GradeCast::lum, "colorSelLum");
		const int titleW = std::max({selHue_->TitleWidth(), selSat_->TitleWidth(), selLum_->TitleWidth()});
		for (RangeBar *r : {selHue_, selSat_, selLum_})
			r->SetTitleWidth(titleW);
		auto *corr = new QLabel(TR("Color", "<b>What to do with the selected</b>"), sel);
		corr->setWordWrap(true);
		sc->addWidget(corr);
		selShift_ = slider(sel, TR("Color", "Hue shift"), -180, 180, 0, 0, "°", [this](double x) { grade_.cast.shift = (float)x; });
		selShift_->SetToolTip(TR("Color", "Turns the selected colours toward the needed hue (degrees on the vectorscope)"));
		selSat2_ = slider(sel, TR("Color", "Saturation"), 0, 200, 0, 0, " %", [this](double x) { grade_.cast.sat2 = (float)(x / 100.0); });
		selSat2_->SetToolTip(TR("Color", "Saturation of the selected: 0 % — the cast removed (grey), 100 % — as it is, more — stronger"));
		selBright_ = slider(sel, TR("Color", "Brightness"), -100, 100, 0, 0, QString(), [this](double x) { grade_.cast.bright = (float)(x / 100.0); });
		selBright_->SetToolTip(TR("Color", "Brightness of the selected: − darker, + brighter"));
		for (knobui::Knob *k : {selShift_, selSat2_, selBright_})
			sc->addWidget(k);
		sc->addStretch(1);
		mid->addWidget(sel, 3);
		v->addLayout(mid, 1);
		return page;
	}
	/* the clip's transport under the picture: stop on the frame needed and pick the colour there (off air only) */
	QWidget *BuildClipRow(QWidget *page)
	{
		clipRow_ = new QWidget(page);
		clipRow_->setObjectName("colorClipRow");
		auto *h = new QHBoxLayout(clipRow_);
		h->setContentsMargins(0, 0, 0, 0);
		h->setSpacing(4);
		auto button = [&](const QString &text, const QString &tip, std::function<void(obs_source_t *)> fn) {
			auto *b = new QPushButton(text, clipRow_);
			b->setToolTip(tip);
			b->setProperty("myobsTip", tip);
			b->setFocusPolicy(Qt::NoFocus);
			b->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
			connect(b, &QPushButton::clicked, this, [this, fn]() {
				if (obs_source_t *s = ClipSource())
					fn(s);
				RefreshClip();
			});
			h->addWidget(b);
			return b;
		};
		clipBack_ = button("-1", TR("Color", "One frame back (pauses)"), [](obs_source_t *s) { myobs::clip::Step(s, -1); });
		clipPlay_ = button(QString(), TR("Color", "Play / pause the clip"),
				   [](obs_source_t *s) { obs_source_media_play_pause(s, myobs::clip::Get(s).playing); });
		glyphs::Set(clipPlay_, glyphs::G::Play, 14, QColor("#d8dade"));
		clipFwd_ = button("+1", TR("Color", "One frame forward (pauses)"), [](obs_source_t *s) { myobs::clip::Step(s, 1); });
		clipSeek_ = new QSlider(Qt::Horizontal, clipRow_);
		clipSeek_->setMinimumWidth(160);
		clipSeek_->setFocusPolicy(Qt::NoFocus);
		const QString seekTip = TR("Color", "Where the clip is: drag to the frame you need");
		clipSeek_->setToolTip(seekTip);
		clipSeek_->setProperty("myobsTip", seekTip);
		h->addWidget(clipSeek_, 1);
		clipTime_ = new QLabel(clipRow_);
		clipTime_->setStyleSheet("color:#c9d1d9; font-family: Consolas, monospace;");
		clipTime_->setToolTip(TR("Color", "Current position / length of the clip (minutes:seconds:frames)"));
		h->addWidget(clipTime_);
		clipAir_ = new QLabel(TR("Color", "The clip is on air"), clipRow_);
		clipAir_->setStyleSheet("color:#ff5a4f; font-weight: bold;");
		clipAir_->setWordWrap(true);
		clipAir_->hide();
		h->addWidget(clipAir_);
		connect(clipSeek_, &QSlider::sliderPressed, this, [this]() {
			if (obs_source_t *s = ClipSource()) {
				myobs::clip::Scrub(s, true);
				clipScrub_ = true;
			}
		});
		connect(clipSeek_, &QSlider::sliderReleased, this, [this]() {
			obs_source_t *s = Source();
			if (clipScrub_ && s && myobs::clip::IsClip(s))
				myobs::clip::Scrub(s, false);
			clipScrub_ = false;
		});
		connect(clipSeek_, &QSlider::valueChanged, this, [this](int frame) {
			if (clipFilling_)
				return;
			if (obs_source_t *s = ClipSource())
				myobs::clip::SeekFrame(s, frame);
		});
		clipRow_->hide();
		auto *t = new QTimer(this);
		t->setInterval(100);
		connect(t, &QTimer::timeout, this, [this]() {
			if (isVisible() && tabs_ && tabs_->currentIndex() == 1)
				RefreshClip();
		});
		t->start();
		return clipRow_;
	}
	/* the graded input when it is a clip that is not on air (nothing on air is ever stopped from here) */
	obs_source_t *ClipSource() const
	{
		obs_source_t *s = Source();
		return s && myobs::clip::IsClip(s) && !myobs::clip::Get(s).onAir ? s : nullptr;
	}
	void RefreshClip()
	{
		if (!clipRow_)
			return;
		obs_source_t *s = Source();
		const bool isClip = s && myobs::clip::IsClip(s);
		if (clipRow_->isHidden() == isClip)
			clipRow_->setVisible(isClip);
		if (!isClip)
			return;
		const myobs::clip::Info i = myobs::clip::Get(s);
		const bool can = i.ok && !i.onAir;
		const QString airTip = TR("Color", "The clip is on air: it is not stopped or moved from here");
		for (QWidget *w : {(QWidget *)clipBack_, (QWidget *)clipPlay_, (QWidget *)clipFwd_, (QWidget *)clipSeek_}) {
			if (w->isEnabled() != can)
				w->setEnabled(can);
			const QString tip = i.onAir ? airTip : w->property("myobsTip").toString();
			if (w->toolTip() != tip)
				w->setToolTip(tip);
		}
		if (clipAir_->isHidden() == i.onAir)
			clipAir_->setVisible(i.onAir);
		clipFilling_ = true;
		const int last = (int)std::clamp<long long>(i.Last(), 0LL, 2000000000LL);
		if (clipSeek_->maximum() != last || clipSeek_->minimum() != 0)
			clipSeek_->setRange(0, last);
		if (!clipSeek_->isSliderDown() && clipSeek_->value() != (int)std::clamp<long long>(i.frame, 0LL, (long long)last))
			clipSeek_->setValue((int)std::clamp<long long>(i.frame, 0LL, (long long)last));
		clipFilling_ = false;
		const QString t = i.ok ? QString::fromStdString(myobs::clip::Timecode(i.frame, i.fps)) + " / " +
						 QString::fromStdString(myobs::clip::Timecode(i.count, i.fps))
				       : QString("--:--:-- / --:--:--");
		if (clipTime_->text() != t)
			clipTime_->setText(t);
		if (clipPlaying_ != (int)i.playing) {
			clipPlaying_ = (int)i.playing;
			glyphs::Set(clipPlay_, i.playing ? glyphs::G::Pause : glyphs::G::Play, 14, QColor("#d8dade"));
		}
	}
	/* the picture fed to the scopes and the eyedroppers: small for the scopes; on the zones tab the input's own
	 * size (up to 1920 wide), so zooming in shows the real pixels - only while that tab is in sight */
	void UpdateGrabSize(bool allowBig = true)
	{
		if (!grab_)
			return;
		OBSSourceAutoRelease t = TargetRef();
		uint32_t sw = t ? obs_source_get_width(t) : 0, sh = t ? obs_source_get_height(t) : 0;
		if (!sw || !sh) {
			obs_video_info ovi = {};
			if (obs_get_video_info(&ovi)) {
				sw = ovi.base_width;
				sh = ovi.base_height;
			}
		}
		if (!sw || !sh) {
			sw = 1920;
			sh = 1080;
		}
		const bool big = allowBig && isVisible() && tabs_ && tabs_->currentIndex() == 1;
		const uint32_t w = big ? std::min<uint32_t>(sw, 1920u) : 640u;
		const uint32_t h = std::clamp<uint32_t>((uint32_t)std::lround((double)sh * w / sw), 16u, 4096u);
		if (w == grabW_ && h == grabH_)
			return;
		grabW_ = w;
		grabH_ = h;
		grab_->SetSize(w, h);
		grab_->SetEvery(big ? 3 : 2); /* the big picture ~10 times a second */
	}
	void FillShowButtons()
	{
		if (!showZones_)
			return;
		const bool was = filling_;
		filling_ = true;
		showZones_->setChecked(grade_.showZones);
		selShow_->setChecked(grade_.cast.show);
		filling_ = was;
	}
	void UpdateSatHue()
	{
		if (selSat_)
			selSat_->SetBarHue((grade_.cast.hue.begin + grade_.cast.hue.end) / 2.0);
	}
	void FillZones()
	{
		if (!pick_)
			return;
		FillShowButtons();
		zoneBar_->SetEdges(grade_.zoneEdges);
		for (int z = 0; z < 3; z++) {
			const myobs::GradeZone &zn = grade_.zones[(size_t)z];
			zui_[z].hue->SetValue(zn.hue);
			zui_[z].sat->SetValue(zn.sat * 100.0);
			zui_[z].green->SetValue(zn.green * 100.0);
			zui_[z].yellow->SetValue(zn.yellow * 100.0);
			zui_[z].bright->SetValue(zn.bright * 100.0);
		}
		castOn_->setChecked(grade_.cast.on);
		selHue_->SetRange(grade_.cast.hue);
		selSat_->SetRange(grade_.cast.sat);
		selLum_->SetRange(grade_.cast.lum);
		UpdateSatHue();
		selShift_->SetValue(grade_.cast.shift);
		selSat2_->SetValue(grade_.cast.sat2 * 100.0);
		selBright_->SetValue(grade_.cast.bright * 100.0);
	}
	/* an eyedropper armed: a painted picture (zones, selection) has no colours to pick - off until the click */
	void ArmPick(int what, const QString &text)
	{
		pickWhat_ = what;
		if (!pickRestore_ && (grade_.showZones || grade_.cast.show)) {
			pickRestore_ = true;
			pickKeep_[0] = grade_.showZones;
			pickKeep_[1] = grade_.cast.show;
			grade_.showZones = grade_.cast.show = false;
			Begin();
			Apply();
			FillShowButtons();
		}
		/* the selection's eyedropper sees the colours before the selection's correction */
		myobs::SetSelectionPickView(what == 3);
		pick_->Arm(text);
	}
	/* while a handle is dragged the picture shows what it picks: the zones or the selection (never on air) */
	void DragView(bool zones, bool on)
	{
		if (on == dragView_)
			return;
		dragView_ = on;
		if (on) {
			dragKeep_[0] = grade_.showZones;
			dragKeep_[1] = grade_.cast.show;
			grade_.showZones = zones;
			if (!zones)
				grade_.cast.show = true;
		} else {
			grade_.showZones = dragKeep_[0];
			grade_.cast.show = dragKeep_[1];
		}
		Begin();
		Apply();
		if (!on)
			FillShowButtons();
	}
	/* an eyedropper's click on the picture */
	void Picked(const float c[3])
	{
		Begin();
		if (pickRestore_) { /* the painted picture back as it was */
			pickRestore_ = false;
			grade_.showZones = pickKeep_[0];
			grade_.cast.show = pickKeep_[1];
		}
		if (pickWhat_ >= 0 && pickWhat_ < 3) {
			if (!myobs::NeutralizeZone(grade_, pickWhat_, c))
				error_->setText(TR("Color", "This colour is not in that zone: pick something of the zone's brightness, or move the zone edges"));
		} else if (pickWhat_ == 3) {
			myobs::PickSelection(grade_.cast, c);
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
	QPushButton *showZones_ = nullptr, *selShow_ = nullptr;
	RangeBar *zoneBar_ = nullptr, *selHue_ = nullptr, *selSat_ = nullptr, *selLum_ = nullptr;
	knobui::Knob *selShift_ = nullptr, *selSat2_ = nullptr, *selBright_ = nullptr;
	QCheckBox *castOn_ = nullptr;
	int pickWhat_ = -1; /* 0..2 neutral in a zone, 3 the selection */
	bool pickRestore_ = false, pickKeep_[2] = {}; /* «show zones / selection» put off while an eyedropper is armed */
	bool dragView_ = false, dragKeep_[2] = {};    /* … and put on while a handle is dragged */
	/* the clip's transport under the picture */
	QWidget *clipRow_ = nullptr;
	QPushButton *clipBack_ = nullptr, *clipPlay_ = nullptr, *clipFwd_ = nullptr;
	QSlider *clipSeek_ = nullptr;
	QLabel *clipTime_ = nullptr, *clipAir_ = nullptr;
	bool clipFilling_ = false, clipScrub_ = false;
	int clipPlaying_ = -1;
	uint32_t grabW_ = 640, grabH_ = 360;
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
