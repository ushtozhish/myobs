// «Настроить студию»: the operator's corrections of a «3D студия» on its live picture.
//  - «Камера плана»: the chosen angle's end point. Drag = move the camera, wheel = closer / further,
//    Shift + drag = turn it, right click = this angle back to its own place.
//  - «Декорация»: the screens and the presenter with handles along 3 axes (red X, green Y, blue Z):
//    drag an arrow = move along it, drag the centre = move across the picture, wheel = size,
//    Shift + wheel = turn, right click on it = back to its place.
//  - the reflections: strength, length, gap, fade (knobs; right click = default).
// Everything lands in the input's settings (blank.hpp: studio_cam*, studio_obj*, studio_refl_*), so it is
// saved with the project and the camera flies to the corrected points.
#pragma once

#include "blank.hpp"
#include "commands.hpp"
#include "i18n.hpp"
#include "knob.hpp"
#include "sourcegrab.hpp"
#include "studio.hpp"
#include "switcher.hpp"

#include <QButtonGroup>
#include <QComboBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>
#include <functional>

namespace studioui {

/* the input's settings of a studio: read / write one number */
inline double StudioNum(obs_source_t *src, const char *key, double def)
{
	obs_data_t *d = obs_source_get_settings(src);
	const double v = d && obs_data_has_user_value(d, key) ? obs_data_get_double(d, key) : def;
	obs_data_release(d);
	return v;
}

class StudioCanvas : public QWidget {
public:
	std::function<void()> onChanged; /* the settings changed: save */
	bool objectsMode = false;
	int angle = 0;

	StudioCanvas(obs_source_t *src, QWidget *parent) : QWidget(parent), src_(src)
	{
		setMinimumSize(640, 360);
		setMouseTracking(true);
		grab_ = new SourceGrab(this, 960, 540, 1);
		grab_->SetSource(src);
		grab_->onFrame = [this](const QImage &) { update(); };
	}

	void ResetAngle()
	{
		for (const char *f : {"dx", "dy", "dz", "yaw"})
			Set(QString("studio_cam%1_%2").arg(angle).arg(f), 0.0);
		Commit();
	}
	void ResetObjects()
	{
		for (int o = 0; o <= myobs::kStudioDeskObj; o++)
			ResetObject(o, false);
		Commit();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.fillRect(rect(), QColor("#0b0c0e"));
		const QImage &img = grab_->Last();
		if (img.isNull())
			return;
		target_ = Fit(img.size());
		p.drawImage(target_, img);
		p.setRenderHint(QPainter::Antialiasing, true);
		if (!objectsMode) {
			p.setPen(QColor(255, 255, 255, 160));
			p.drawText(target_.adjusted(8, 6, -8, -6), Qt::AlignLeft | Qt::AlignTop,
				   TR("Layers", "Drag - move the camera · wheel - closer / further · Shift + drag - turn · right click - this angle back"));
			return;
		}
		myobs::StudioView v;
		if (!myobs::StudioViewOf(src_, v))
			return;
		view_ = v;
		for (const myobs::StudioViewObject &o : v.objects) {
			/* its outline, then the handles of the selected one (or all centres) */
			const double r = o.rot * 3.14159265358979 / 180.0;
			const double ax = std::cos(r), az = -std::sin(r);
			QPolygonF poly;
			for (auto [u, w] : {std::pair{-0.5, 0.5}, {0.5, 0.5}, {0.5, -0.5}, {-0.5, -0.5}}) {
				QPointF q;
				if (ToScreen(o.x + ax * u * o.w, o.y + w * o.h, o.z + az * u * o.w, q))
					poly << q;
			}
			const bool sel = o.id == selected_;
			p.setPen(QPen(sel ? QColor("#ffd24a") : QColor(255, 255, 255, 110), sel ? 2 : 1, sel ? Qt::SolidLine : Qt::DashLine));
			p.setBrush(Qt::NoBrush);
			if (poly.size() == 4)
				p.drawPolygon(poly);
			QPointF c;
			if (!ToScreen(o.x, o.y, o.z, c))
				continue;
			p.setBrush(sel ? QColor("#ffd24a") : QColor(255, 255, 255, 180));
			p.setPen(Qt::NoPen);
			p.drawEllipse(c, 6, 6);
			p.setPen(QColor(255, 255, 255, 200));
			p.drawText(c + QPointF(10, -8), o.id < myobs::kStudioMaxScreens ? TR("Layers", "Screen %1").arg(o.id + 1)
							   : o.id == myobs::kStudioDeskObj ? TR("Layers", "Desk")
											    : TR("Layers", "Presenter"));
			if (!sel)
				continue;
			const QColor cols[3] = {QColor("#ff4d4d"), QColor("#4dff6a"), QColor("#4d8bff")};
			for (int a = 0; a < 3; a++) {
				QPointF e;
				if (!AxisEnd(o, a, e))
					continue;
				p.setPen(QPen(cols[a], 3));
				p.drawLine(c, e);
				p.setBrush(cols[a]);
				p.drawEllipse(e, 5, 5);
			}
		}
		p.setPen(QColor(255, 255, 255, 160));
		p.drawText(target_.adjusted(8, 6, -8, -6), Qt::AlignLeft | Qt::AlignTop,
			   TR("Layers", "Click a screen, the presenter or the desk · drag an arrow - along it, the centre - across · wheel - size · Shift + wheel - turn · right click - back to its place"));
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		last_ = e->position();
		dragAxis_ = -1;
		if (e->button() == Qt::RightButton) {
			if (!objectsMode) {
				ResetAngle();
			} else {
				const int hit = HitObject(e->position());
				if (hit >= 0) {
					ResetObject(hit, true);
					Commit();
				}
			}
			return;
		}
		if (e->button() != Qt::LeftButton)
			return;
		if (objectsMode) {
			/* an arrow of the selected one, else an object's centre */
			for (const myobs::StudioViewObject &o : view_.objects) {
				if (o.id != selected_)
					continue;
				QPointF c;
				if (!ToScreen(o.x, o.y, o.z, c))
					continue;
				for (int a = 0; a < 3; a++) {
					QPointF end;
					if (AxisEnd(o, a, end) && SegDist(e->position(), c, end) < 9.0) {
						dragAxis_ = a;
						axisDir_ = end - c;
						return;
					}
				}
			}
			selected_ = HitObject(e->position());
			dragAxis_ = selected_ >= 0 ? 3 : -1; /* 3: across the picture */
			update();
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (!(e->buttons() & Qt::LeftButton))
			return;
		const QPointF d = e->position() - last_;
		last_ = e->position();
		const double k = target_.width() > 0 ? 16.0 / target_.width() : 0.02; /* world units per pixel, about */
		if (!objectsMode) {
			const QString base = QString("studio_cam%1_").arg(angle);
			if (e->modifiers() & Qt::ShiftModifier) {
				Add(base + "yaw", -d.x() * 0.15);
			} else { /* drag the picture: the camera goes the other way */
				Add(base + "dx", -d.x() * k);
				Add(base + "dy", d.y() * k);
			}
			Commit();
			return;
		}
		if (selected_ < 0 || dragAxis_ < 0)
			return;
		const QString base = QString("studio_obj%1_").arg(selected_);
		if (dragAxis_ == 3) {
			Add(base + "dx", d.x() * k);
			Add(base + "dy", -d.y() * k);
		} else {
			const double len2 = axisDir_.x() * axisDir_.x() + axisDir_.y() * axisDir_.y();
			if (len2 < 1.0)
				return;
			const double t = (d.x() * axisDir_.x() + d.y() * axisDir_.y()) / len2 * kAxis;
			Add(base + (dragAxis_ == 0 ? "dx" : dragAxis_ == 1 ? "dy" : "dz"), t);
		}
		Commit();
	}

	void wheelEvent(QWheelEvent *e) override
	{
		const double n = e->angleDelta().y() / 120.0;
		if (!objectsMode) {
			Add(QString("studio_cam%1_dz").arg(angle), n * 0.35);
			Commit();
		} else if (selected_ >= 0) {
			const QString base = QString("studio_obj%1_").arg(selected_);
			if (e->modifiers() & Qt::ShiftModifier)
				Add(base + "rot", n * 2.0);
			else
				Set(base + "scale", std::clamp(StudioNum(src_, (base + "scale").toUtf8().constData(), 1.0) * std::pow(1.04, n), 0.1, 5.0));
			Commit();
		}
		e->accept();
	}

private:
	static constexpr double kAxis = 1.2; /* the arrows' length in world units */
	obs_source_t *src_;
	SourceGrab *grab_ = nullptr;
	QRectF target_;
	myobs::StudioView view_;
	int selected_ = -1;
	int dragAxis_ = -1;
	QPointF axisDir_, last_;
	obs_data_t *pending_ = nullptr;

	QRectF Fit(const QSize &img) const
	{
		const double k = std::min((double)width() / img.width(), (double)height() / img.height());
		const double w = img.width() * k, h = img.height() * k;
		return QRectF((width() - w) / 2.0, (height() - h) / 2.0, w, h);
	}
	bool ToScreen(double x, double y, double z, QPointF &out) const
	{
		double px, py;
		if (!view_.w || !myobs::StudioViewProject(view_, x, y, z, px, py))
			return false;
		out = QPointF(target_.x() + px / view_.w * target_.width(), target_.y() + py / view_.h * target_.height());
		return true;
	}
	bool AxisEnd(const myobs::StudioViewObject &o, int a, QPointF &out) const
	{
		return ToScreen(o.x + (a == 0 ? kAxis : 0), o.y + (a == 1 ? kAxis : 0), o.z + (a == 2 ? kAxis : 0), out);
	}
	static double SegDist(QPointF p, QPointF a, QPointF b)
	{
		const QPointF ab = b - a;
		const double l2 = ab.x() * ab.x() + ab.y() * ab.y();
		const double t = l2 > 0 ? std::clamp(((p - a).x() * ab.x() + (p - a).y() * ab.y()) / l2, 0.0, 1.0) : 0.0;
		const QPointF q = a + ab * t - p;
		return std::sqrt(q.x() * q.x() + q.y() * q.y());
	}
	/* the nearest object whose centre is within reach (the presenter last: it stands in front of everything) */
	int HitObject(QPointF p) const
	{
		int best = -1;
		double bd = 40.0;
		for (const myobs::StudioViewObject &o : view_.objects) {
			QPointF c;
			if (!ToScreen(o.x, o.y, o.z, c))
				continue;
			const double d = std::hypot(c.x() - p.x(), c.y() - p.y());
			if (d < bd) {
				bd = d;
				best = o.id;
			}
		}
		return best;
	}
	void ResetObject(int o, bool)
	{
		for (const char *f : {"dx", "dy", "dz", "rot"})
			Set(QString("studio_obj%1_%2").arg(o).arg(f), 0.0);
		Set(QString("studio_obj%1_scale").arg(o), 1.0);
	}
	void Set(const QString &key, double v)
	{
		if (!pending_)
			pending_ = obs_data_create();
		obs_data_set_double(pending_, key.toUtf8().constData(), v);
	}
	void Add(const QString &key, double dv)
	{
		const QByteArray k = key.toUtf8();
		double cur = StudioNum(src_, k.constData(), 0.0);
		if (pending_ && obs_data_has_user_value(pending_, k.constData()))
			cur = obs_data_get_double(pending_, k.constData());
		Set(key, cur + dv);
	}
	void Commit()
	{
		if (!pending_)
			return;
		obs_source_update(src_, pending_);
		obs_data_release(pending_);
		pending_ = nullptr;
		if (onChanged)
			onChanged();
		update();
	}
};

class StudioEditor : public QDialog {
public:
	std::function<void()> onChanged;

	StudioEditor(myobs::Switcher *sw, int input, QWidget *parent) : QDialog(parent), sw_(sw), input_(input)
	{
		src_ = sw_->InputSource(input_);
		setWindowTitle(TR("Layers", "Set up the studio — %1").arg(QString::fromStdString(sw_->InputName(input_))));
		resize(1100, 760);
		auto *v = new QVBoxLayout(this);
		auto *top = new QHBoxLayout();
		auto *camBtn = new QPushButton(TR("Layers", "Camera of an angle"), this);
		auto *setBtn = new QPushButton(TR("Layers", "The set (screens, presenter)"), this);
		camBtn->setObjectName("studioEditCamera");
		setBtn->setObjectName("studioEditSet");
		for (QPushButton *b : {camBtn, setBtn})
			b->setCheckable(true);
		camBtn->setChecked(true);
		auto *mode = new QButtonGroup(this);
		mode->addButton(camBtn);
		mode->addButton(setBtn);
		top->addWidget(camBtn);
		top->addWidget(setBtn);
		top->addSpacing(12);
		top->addWidget(new QLabel(TR("Layers", "Angle:"), this));
		angle_ = new QComboBox(this);
		angle_->setObjectName("studioEditAngle");
		const int tmpl = myobs::StudioTemplateOf(src_);
		for (int a = 0; a < myobs::StudioAngleCount(tmpl); a++)
			angle_->addItem(i18n::TrCore(QString::fromStdString(myobs::StudioAngleName(tmpl, a))), a);
		angle_->setCurrentIndex(std::max(0, myobs::StudioAngleOf(src_)));
		top->addWidget(angle_);
		auto *resetAngle = new QPushButton(TR("Layers", "Angle back to its place"), this);
		auto *resetSet = new QPushButton(TR("Layers", "The set back to its places"), this);
		top->addWidget(resetAngle);
		top->addWidget(resetSet);
		top->addStretch(1);
		v->addLayout(top);

		canvas_ = new StudioCanvas(src_, this);
		canvas_->angle = angle_->currentData().toInt();
		canvas_->onChanged = [this]() {
			if (onChanged)
				onChanged();
		};
		v->addWidget(canvas_, 1);

		/* the reflections */
		auto *refl = new QHBoxLayout();
		refl->addWidget(new QLabel(QString("<b>%1</b>").arg(TR("Layers", "Reflections").toHtmlEscaped()), this));
		auto knob = [&](const QString &title, const char *key, knobui::Spec spec) {
			auto *k = new knobui::Knob(title, spec, this);
			k->SetValue(StudioNum(src_, key, spec.def));
			const QByteArray kk(key);
			k->onChanged = [this, kk](double val) {
				obs_data_t *d = obs_data_create();
				obs_data_set_double(d, kk.constData(), val);
				obs_source_update(src_, d);
				obs_data_release(d);
				if (onChanged)
					onChanged();
			};
			refl->addWidget(k);
		};
		knob(TR("Layers", "Strength"), "studio_refl_strength", {0, 1, 0.24, 2, QString()});
		knob(TR("Layers", "Length"), "studio_refl_length", {0.05, 1, 0.45, 2, QString()});
		knob(TR("Layers", "Gap"), "studio_refl_gap", {-2, 4, 0, 2, QString()});
		knob(TR("Layers", "Fade"), "studio_refl_fade", {0.3, 6, 2, 1, QString()});
		refl->addStretch(1);
		auto *close = new QPushButton(TR("Layers", "Done"), this);
		connect(close, &QPushButton::clicked, this, &QDialog::accept);
		refl->addWidget(close);
		v->addLayout(refl);

		connect(camBtn, &QPushButton::toggled, this, [this](bool on) {
			canvas_->objectsMode = !on;
			canvas_->update();
		});
		connect(angle_, QOverload<int>::of(&QComboBox::activated), this, [this](int i) {
			canvas_->angle = angle_->itemData(i).toInt();
			myobs::Commands().Run("studio", {input_ + 1, canvas_->angle, "cut"});
		});
		connect(resetAngle, &QPushButton::clicked, this, [this]() { canvas_->ResetAngle(); });
		connect(resetSet, &QPushButton::clicked, this, [this]() { canvas_->ResetObjects(); });
		/* the camera stands at the angle being set */
		myobs::Commands().Run("studio", {input_ + 1, canvas_->angle, "cut"});
	}

private:
	myobs::Switcher *sw_;
	int input_;
	obs_source_t *src_ = nullptr;
	QComboBox *angle_ = nullptr;
	StudioCanvas *canvas_ = nullptr;
};

} // namespace studioui
