// MyOBS «3D студия»: the background's and the reflections' settings as sliders, one widget for the studio's
// tile panel (short: the reflections and the background's brightness) and the «Layers» window (all of them).
//
// Everything lands in the input's settings (blank.cpp): studio_bg_bright / _sat / _hue / _zoom / _x / _y,
// studio_reflect, studio_refl_strength / _length / _gap / _fade - the same keys the studio editor turns, so
// the tile, the «Layers» window and «Set up the studio…» always show the same values.
// Each slider: right click or double click - its default value (knob.hpp).
#pragma once

#include "i18n.hpp"
#include "knob.hpp"

#include <obs.hpp>

#include <QCheckBox>
#include <QLabel>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace studioui {

class StudioTune : public QWidget {
public:
	std::function<void()> onChanged; /* a value changed: save the project */

	/* full: every setting (the «Layers» window); otherwise the reflection's strength and the background's
	 * brightness (the tile) */
	/* photo: a photo set (its picture fills the set: no size or shift; no reflections) */
	StudioTune(obs_source_t *src, bool full, QWidget *parent, bool photo = false) : QWidget(parent), src_(obs_source_get_weak_source(src))
	{
		setObjectName(full ? "studioTuneFull" : "studioTune");
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(1);
		auto head = [&](const QString &t) {
			auto *l = new QLabel(QString("<b>%1</b>").arg(t.toHtmlEscaped()), this);
			v->addWidget(l);
		};
		if (full)
			head(TR("Layers", "Studio background"));
		Add(v, TR("Layers", "Background brightness"), "studio_bg_bright", {0.0, 200.0, 100.0, 0, "%"}, 100.0);
		if (full) {
			Add(v, TR("Layers", "Saturation"), "studio_bg_sat", {0.0, 200.0, 100.0, 0, "%"}, 100.0);
			Add(v, TR("Layers", "Hue"), "studio_bg_hue", {-180.0, 180.0, 0.0, 0, "°", false, 0.0, false, false, true}, 1.0);
			if (!photo) {
				Add(v, TR("Layers", "Size"), "studio_bg_zoom", {25.0, 400.0, 100.0, 0, "%"}, 100.0);
				Add(v, TR("Layers", "Shift ←→"), "studio_bg_x", {-100.0, 100.0, 0.0, 0, "%", false, 0.0, false, false, true}, 100.0);
				Add(v, TR("Layers", "Shift ↓↑"), "studio_bg_y", {-100.0, 100.0, 0.0, 0, "%", false, 0.0, false, false, true}, 100.0);
				head(TR("Layers", "Reflections"));
			}
		}
		if (!photo) { /* (a photo set's picture has its own floor: no reflections to set) */
			reflOn_ = new QCheckBox(full ? TR("Layers", "Reflections of the screens in the floor") : TR("Layers", "Reflections"), this);
			reflOn_->setObjectName("studioReflOn");
			connect(reflOn_, &QCheckBox::toggled, this, [this](bool on) {
				if (filling_)
					return;
				Write([on](obs_data_t *d) { obs_data_set_bool(d, "studio_reflect", on); });
			});
			v->addWidget(reflOn_);
			Add(v, TR("Layers", "Reflection strength"), "studio_refl_strength", {0.0, 100.0, 24.0, 0, "%"}, 100.0);
			if (full) {
				Add(v, TR("Layers", "Reflection length"), "studio_refl_length", {5.0, 100.0, 45.0, 0, "%"}, 100.0);
				Add(v, TR("Layers", "Gap to the screen"), "studio_refl_gap", {-2.0, 4.0, 0.0, 2, QString(), false, 0.0, false, false, true}, 1.0);
				Add(v, TR("Layers", "Fade"), "studio_refl_fade", {0.3, 6.0, 2.0, 1, QString()}, 1.0);
			}
		}
		Fill();
		/* the studio editor or a command may change them: the sliders follow */
		auto *t = new QTimer(this);
		t->setInterval(500);
		connect(t, &QTimer::timeout, this, [this]() { Fill(); });
		t->start();
	}
	~StudioTune() override { obs_weak_source_release(src_); }

	void Fill()
	{
		OBSSourceAutoRelease src = obs_weak_source_get_source(src_);
		if (!src)
			return;
		obs_data_t *d = obs_source_get_settings(src);
		filling_ = true;
		for (Row &r : rows_) {
			const double want = obs_data_has_user_value(d, r.key.c_str()) ? obs_data_get_double(d, r.key.c_str()) * r.scale : r.spec.def;
			if (std::abs(r.knob->Value() - want) > 1e-6)
				r.knob->SetValue(want);
		}
		if (reflOn_) {
			QSignalBlocker b(reflOn_);
			reflOn_->setChecked(obs_data_get_bool(d, "studio_reflect"));
		}
		filling_ = false;
		obs_data_release(d);
	}

private:
	struct Row {
		std::string key;
		knobui::Spec spec;
		double scale; /* shown = stored * scale (% for fractions) */
		knobui::Knob *knob;
	};
	obs_weak_source_t *src_;
	std::vector<Row> rows_;
	QCheckBox *reflOn_ = nullptr;
	bool filling_ = false;

	template <typename F> void Write(F f)
	{
		OBSSourceAutoRelease src = obs_weak_source_get_source(src_);
		if (!src)
			return;
		obs_data_t *d = obs_data_create();
		f(d);
		obs_source_update(src, d);
		obs_data_release(d);
		if (onChanged)
			onChanged();
	}

	void Add(QVBoxLayout *v, const QString &title, const char *key, knobui::Spec spec, double scale)
	{
		auto *k = new knobui::Knob(title, spec, this, knobui::Look::Slider);
		k->setObjectName(QString("studioTune_%1").arg(key));
		const std::string kk(key);
		k->onChanged = [this, kk, scale](double val) {
			if (filling_)
				return;
			Write([&](obs_data_t *d) { obs_data_set_double(d, kk.c_str(), val / scale); });
		};
		v->addWidget(k);
		rows_.push_back({kk, spec, scale, k});
	}
};

} // namespace studioui
