/* «Цвет» panel: colour correction of an input, live on air (engine side core/colorgrade.hpp).
 *
 * Wheels Lift / Gamma / Gain / Offset (puck = colour, slider under it = master; double click = reset;
 * Shift = fine), exposure, white balance (temperature / tint), contrast with pivot, saturation, hue,
 * curves (master, R, G, B), LUT (.cube 1D / 3D) with intensity. Before / after (bypass), reset, copy /
 * paste a grade between inputs, presets (saved for every project). Scopes of the input after the grade:
 * Waveform, Parade, Vectorscope (names as in the colorist's own tools). Opened from the tile menu
 * («Цвет…») and the «Цвет» button (the input in Preview). Commands: color <input> preset <name>,
 * color <input> bypass on|off|toggle, color <input> reset. */
#pragma once

#include "i18n.hpp"
#include "sourcegrab.hpp"

#include <obs.hpp>

#include "colorgrade.hpp"
#include "commands.hpp"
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

/* ---- scopes: Waveform, Parade, Vectorscope ---- */

class Scope : public QWidget {
public:
	enum class Kind { Waveform = 0, Parade = 1, Vectorscope = 2 };
	explicit Scope(QWidget *parent) : QWidget(parent) { setMinimumSize(300, 220); }
	void SetKind(Kind k)
	{
		kind_ = k;
		Rebuild();
	}
	void SetImage(const QImage &img)
	{
		src_ = img.convertToFormat(QImage::Format_RGBA8888);
		Rebuild();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.fillRect(rect(), QColor("#0b0c0e"));
		g.setRenderHint(QPainter::Antialiasing);
		if (kind_ == Kind::Vectorscope) {
			const double s = std::min(width(), height()) - 12.0;
			const QRectF r((width() - s) / 2, (height() - s) / 2, s, s);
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
			g.drawLine(r.center(), r.center() + QPointF(std::cos(a), -std::sin(a)) * s / 2);
		} else {
			const QRectF r = rect().adjusted(28, 6, -6, -6);
			if (!plot_.isNull())
				g.drawImage(r, plot_);
			g.setPen(QPen(QColor(255, 255, 255, 40), 1));
			QFont f = font();
			f.setPointSizeF(std::max(6.0, f.pointSizeF() - 2));
			g.setFont(f);
			for (int v = 0; v <= 100; v += 25) {
				const double y = r.bottom() - r.height() * v / 100.0;
				g.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
				g.setPen(QColor(255, 255, 255, 110));
				g.drawText(QRectF(0, y - 7, 26, 14), Qt::AlignRight | Qt::AlignVCenter, QString::number(v));
				g.setPen(QPen(QColor(255, 255, 255, 40), 1));
			}
			if (kind_ == Kind::Parade)
				for (int k = 1; k < 3; k++)
					g.drawLine(QPointF(r.left() + r.width() * k / 3, r.top()), QPointF(r.left() + r.width() * k / 3, r.bottom()));
		}
		g.setPen(QColor("#9aa0a8"));
		g.drawText(rect().adjusted(6, 4, -6, -4), Qt::AlignTop | Qt::AlignRight,
			   kind_ == Kind::Waveform ? "Waveform" : kind_ == Kind::Parade ? "Parade" : "Vectorscope");
	}

private:
	/* Cb / Cr of a colour (Rec.709), in the square r: Cb right, Cr up */
	static QPointF VecPos(const QRectF &r, float R, float G, float B)
	{
		const double y = 0.2126 * R + 0.7152 * G + 0.0722 * B;
		const double cb = (B - y) / 1.8556, cr = (R - y) / 1.5748;
		return r.center() + QPointF(cb * r.width() * 0.9, -cr * r.height() * 0.9);
	}
	void Rebuild()
	{
		if (src_.isNull()) {
			plot_ = QImage();
			update();
			return;
		}
		const int W = src_.width(), H = src_.height();
		if (kind_ == Kind::Vectorscope) {
			const int S = 256;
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
			plot_ = QImage(S, S, QImage::Format_ARGB32_Premultiplied);
			plot_.fill(Qt::transparent);
			for (int i = 0; i < S * S; i++)
				if (acc[i]) {
					const int v = std::min(255, 60 + (int)(std::sqrt((double)acc[i]) * 40));
					plot_.setPixel(i % S, i / S, qRgba(v * 7 / 10, v, v * 7 / 10, 255));
				}
		} else {
			const int cols = kind_ == Kind::Parade ? 3 : 1, colW = std::min(W, 256), Hb = 256;
			const int PW = colW * cols;
			std::vector<int> acc((size_t)PW * Hb * 3, 0);
			for (int y = 0; y < H; y++) {
				const uchar *line = src_.constScanLine(y);
				for (int x = 0; x < W; x++) {
					const int cx = x * colW / W;
					const int R = line[x * 4], G = line[x * 4 + 1], B = line[x * 4 + 2];
					if (cols == 1) {
						const int l = std::clamp((int)std::lround(0.2126 * R + 0.7152 * G + 0.0722 * B), 0, 255);
						acc[((size_t)(255 - l) * PW + cx) * 3 + 1]++;
					} else {
						const int v[3] = {R, G, B};
						for (int c = 0; c < 3; c++)
							acc[((size_t)(255 - v[c]) * PW + c * colW + cx) * 3 + c]++;
					}
				}
			}
			plot_ = QImage(PW, Hb, QImage::Format_ARGB32_Premultiplied);
			plot_.fill(Qt::transparent);
			const double k = 255.0 / std::max(1.0, std::sqrt(H / 4.0));
			for (int y = 0; y < Hb; y++)
				for (int x = 0; x < PW; x++) {
					const int *a = &acc[((size_t)y * PW + x) * 3];
					if (!a[0] && !a[1] && !a[2])
						continue;
					auto lvl = [k](int n) { return n ? std::min(255, 50 + (int)(std::sqrt((double)n) * k)) : 0; };
					if (cols == 1) {
						const int v = lvl(a[1]);
						plot_.setPixel(x, y, qRgba(v * 8 / 10, v, v * 8 / 10, 255));
					} else {
						plot_.setPixel(x, y, qRgba(lvl(a[0]), lvl(a[1]), lvl(a[2]), 255));
					}
				}
		}
		update();
	}

	Kind kind_ = Kind::Waveform;
	QImage src_, plot_;
};

/* ---- the panel ---- */

class ColorPanel : public QDialog {
public:
	ColorPanel(myobs::Switcher *sw, std::function<void()> saved, QWidget *parent) : QDialog(parent), sw_(sw), saved_(std::move(saved))
	{
		setObjectName("colorPanel");
		auto *root = new QVBoxLayout(this);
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
		copy->setToolTip(TR("Color", "Copy this grade to paste it on another input"));
		paste_->setToolTip(TR("Color", "Put the copied grade on this input"));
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

		auto *viewBox = new QVBoxLayout();
		preview_ = new QLabel(this);
		preview_->setMinimumSize(320, 180);
		preview_->setAlignment(Qt::AlignCenter);
		preview_->setStyleSheet("background: #0b0c0e;");
		scopeKind_ = new QComboBox(this);
		scopeKind_->addItem("Waveform", 0);
		scopeKind_->addItem("Parade", 1);
		scopeKind_->addItem("Vectorscope", 2);
		scopeKind_->setToolTip(TR("Color", "Scope of the input after the grade"));
		scope_ = new Scope(this);
		viewBox->addWidget(preview_);
		viewBox->addWidget(scopeKind_);
		viewBox->addWidget(scope_, 1);
		low->addLayout(viewBox, 3);
		root->addLayout(low, 1);

		auto *bottom = new QHBoxLayout();
		error_ = new QLabel(this);
		error_->setStyleSheet("color: #ff5a4f;");
		error_->setWordWrap(true);
		bottom->addWidget(error_, 1);
		auto *closeBtn = new QPushButton(TR("Color", "Close"), this);
		connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
		bottom->addWidget(closeBtn);
		root->addLayout(bottom);

		grab_ = new SourceGrab(this, 480, 270, 3);
		grab_->onFrame = [this](const QImage &img) {
			if (!isVisible())
				return;
			QImage shown = img.scaled(preview_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
			preview_->setPixmap(QPixmap::fromImage(shown));
			scope_->SetImage(img);
		};

		connect(scopeKind_, &QComboBox::currentIndexChanged, this,
			[this]() { scope_->SetKind((Scope::Kind)scopeKind_->currentData().toInt()); });
		connect(input_, &QComboBox::currentIndexChanged, this, [this]() {
			if (!filling_)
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
			myobs::Grade g;
			if (presets_->currentIndex() < 0 || !PresetGrade(presets_->currentText(), g))
				return;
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
			if (presets_->currentIndex() < 0)
				return;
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
			if (Signature() != inputsSig_) {
				obs_source_t *keep = Source();
				FillInputs(keep);
				if (!Source())
					close();
				Load();
				return;
			}
			const std::string now = myobs::GradeToJson(myobs::InputGrade(Source()));
			if (now != myobs::GradeToJson(grade_) && !editing_.isActive()) {
				grade_ = myobs::InputGrade(Source());
				Fill();
			}
			/* the LUT is read on a worker thread: «reading…» meanwhile, then the reason a file is refused */
			const myobs::LutState lut = myobs::InputGradeLutState(Source());
			const QString err = lut == myobs::LutState::Error ? i18n::TrCore(myobs::InputGradeLutError(Source())) : QString();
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

	void Open(int index)
	{
		FillInputs(sw_->InputSource(index));
		FillPresets(QString());
		Load();
		show();
		raise();
		activateWindow();
	}

	void SetScope(int kind) { scopeKind_->setCurrentIndex(std::clamp(kind, 0, 2)); }

	obs_source_t *Source() const
	{
		const int i = input_->currentData().toInt();
		return i >= 0 && i < sw_->InputCount() ? sw_->InputSource(i) : nullptr;
	}

private:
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
		if (!select.isEmpty())
			presets_->setCurrentIndex(presets_->findText(select));
	}
	void Load()
	{
		grade_ = myobs::InputGrade(Source());
		grab_->SetSource(Source());
		setWindowTitle(TR("Color", "Colour — %1").arg(input_->currentText().section("  ", 1)));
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
		filling_ = false;
	}
	void Begin() { editing_.start(); }
	void Apply()
	{
		if (filling_)
			return;
		editing_.start();
		myobs::SetInputGrade(Source(), grade_);
		if (saved_)
			saved_();
	}

	myobs::Switcher *sw_;
	std::function<void()> saved_;
	myobs::Grade grade_;
	QComboBox *input_ = nullptr, *presets_ = nullptr, *scopeKind_ = nullptr;
	QPushButton *bypass_ = nullptr, *paste_ = nullptr;
	Wheel *lift_ = nullptr, *gamma_ = nullptr, *gain_ = nullptr, *offset_ = nullptr;
	std::vector<std::pair<Param *, float myobs::Grade::*>> params_;
	Curves *curves_ = nullptr;
	QLabel *lutName_ = nullptr, *preview_ = nullptr, *error_ = nullptr;
	Scope *scope_ = nullptr;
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
			myobs::Grade p;
			if (!PresetGrade(QString::fromStdString(myobs::ArgText(a, 2)), p))
				return false;
			g = p;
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
}

} // namespace colorui
