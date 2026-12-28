#include "titledoc.hpp"
#include "titles.hpp"
#include "textraster.hpp"

#include <obs-data.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>

namespace myobs {
namespace title {

namespace {

constexpr double kPi = 3.14159265358979323846;

const char *kTypeWords[kLayerTypes] = {"text", "rect", "ellipse", "line", "image", "logo", "timer", "group"};
const char *kTypeNames[kLayerTypes] = {"Text", "Rectangle", "Ellipse", "Line", "Picture", "Logo", "Timer / clock", "Group"};
const char *kPropWords[kProps] = {"x", "y", "w", "h", "rot", "ax", "ay", "sx", "sy", "opacity",
				  "crop_l", "crop_t", "crop_r", "crop_b", "blur", "reveal", "rot_x", "rot_y", "z"};
const char *kPropNames[kProps] = {"Position X", "Position Y", "Width", "Height", "Rotation", "Anchor X", "Anchor Y",
				  "Scale X", "Scale Y", "Opacity", "Crop left", "Crop top", "Crop right", "Crop bottom",
				  "Blur", "Typewriter", "3D tilt X", "3D turn Y", "3D depth Z"};
const char *kEaseWords[kEases] = {"linear", "in", "out", "inout", "backin", "backout", "elasticin", "elasticout", "hold"};
const char *kEaseNames[kEases] = {"Linear", "Ease in", "Ease out", "Ease in and out", "Back (start)", "Back (end)",
				  "Elastic (start)", "Elastic (end)", "Hold (jump)"};

std::array<double, kProps> DefaultValues()
{
	std::array<double, kProps> v{};
	for (int i = 0; i < kProps; i++)
		v[i] = PropLimits((Prop)i).def;
	return v;
}

/* ---- obs_data helpers ---- */
struct DataRef {
	obs_data_t *d;
	explicit DataRef(obs_data_t *x) : d(x) {}
	~DataRef()
	{
		if (d)
			obs_data_release(d);
	}
	DataRef(const DataRef &) = delete;
	DataRef &operator=(const DataRef &) = delete;
};
struct ArrayRef {
	obs_data_array_t *a;
	explicit ArrayRef(obs_data_array_t *x) : a(x) {}
	~ArrayRef()
	{
		if (a)
			obs_data_array_release(a);
	}
	ArrayRef(const ArrayRef &) = delete;
	ArrayRef &operator=(const ArrayRef &) = delete;
};

double GetD(obs_data_t *o, const char *k, double def)
{
	return obs_data_has_user_value(o, k) ? obs_data_get_double(o, k) : def;
}
long long GetI(obs_data_t *o, const char *k, long long def)
{
	return obs_data_has_user_value(o, k) ? obs_data_get_int(o, k) : def;
}
bool GetB(obs_data_t *o, const char *k, bool def)
{
	return obs_data_has_user_value(o, k) ? obs_data_get_bool(o, k) : def;
}
std::string GetS(obs_data_t *o, const char *k, const std::string &def = std::string())
{
	return obs_data_has_user_value(o, k) ? std::string(obs_data_get_string(o, k)) : def;
}

void WriteAnim(obs_data_t *o, const char *k, const SimpleAnim &a)
{
	DataRef x(obs_data_create());
	obs_data_set_int(x.d, "preset", a.preset);
	obs_data_set_double(x.d, "dur", a.dur);
	obs_data_set_double(x.d, "delay", a.delay);
	obs_data_set_int(x.d, "ease", (int)a.ease);
	obs_data_set_double(x.d, "amount", a.amount);
	obs_data_set_obj(o, k, x.d);
}
SimpleAnim ReadAnim(obs_data_t *o, const char *k, const SimpleAnim &def)
{
	SimpleAnim a = def;
	DataRef x(obs_data_get_obj(o, k));
	if (!x.d)
		return a;
	a.preset = (int)GetI(x.d, "preset", a.preset);
	a.dur = std::max(0.0, GetD(x.d, "dur", a.dur));
	a.delay = std::max(0.0, GetD(x.d, "delay", a.delay));
	a.ease = (SimpleEase)std::clamp((int)GetI(x.d, "ease", (int)a.ease), 0, kSimpleEases - 1);
	a.amount = GetD(x.d, "amount", a.amount);
	return a;
}

void WriteLayer(obs_data_t *o, const Layer &l)
{
	obs_data_set_string(o, "id", l.id.c_str());
	obs_data_set_string(o, "name", l.name.c_str());
	obs_data_set_string(o, "type", LayerTypeWord(l.type));
	obs_data_set_string(o, "parent", l.parent.c_str());
	obs_data_set_bool(o, "visible", l.visible);
	obs_data_set_bool(o, "locked", l.locked);
	{
		DataRef p(obs_data_create());
		for (int i = 0; i < kProps; i++)
			obs_data_set_double(p.d, kPropWords[i], l.v[i]);
		obs_data_set_obj(o, "props", p.d);
	}
	obs_data_set_int(o, "fill", l.fill);
	{
		DataRef g(obs_data_create());
		obs_data_set_bool(g.d, "on", l.grad.on);
		obs_data_set_int(g.d, "type", l.grad.type);
		obs_data_set_double(g.d, "angle", l.grad.angle);
		obs_data_set_double(g.d, "cx", l.grad.cx);
		obs_data_set_double(g.d, "cy", l.grad.cy);
		obs_data_set_double(g.d, "scale", l.grad.scale);
		ArrayRef stops(obs_data_array_create());
		for (const auto &s : l.grad.stops) {
			DataRef x(obs_data_create());
			obs_data_set_double(x.d, "pos", s.first);
			obs_data_set_int(x.d, "color", s.second);
			obs_data_array_push_back(stops.a, x.d);
		}
		obs_data_set_array(g.d, "stops", stops.a);
		obs_data_set_obj(o, "gradient", g.d);
	}
	obs_data_set_int(o, "stroke", l.stroke);
	obs_data_set_double(o, "stroke_w", l.strokeW);
	obs_data_set_double(o, "radius", l.radius);
	obs_data_set_bool(o, "shadow", l.shadow);
	obs_data_set_int(o, "shadow_color", l.shadowColor);
	obs_data_set_double(o, "shadow_dist", l.shadowDist);
	obs_data_set_double(o, "shadow_angle", l.shadowAngle);
	obs_data_set_double(o, "shadow_blur", l.shadowBlur);
	obs_data_set_bool(o, "outline", l.outline);
	obs_data_set_int(o, "outline_color", l.outlineColor);
	obs_data_set_double(o, "outline_w", l.outlineW);
	if (IsTextLayer(l.type)) {
		obs_data_set_string(o, "text", l.text.c_str());
		obs_data_set_string(o, "field", l.field.c_str());
		obs_data_set_string(o, "font", l.font.c_str());
		obs_data_set_double(o, "size", l.size);
		obs_data_set_bool(o, "bold", l.bold);
		obs_data_set_bool(o, "italic", l.italic);
		obs_data_set_double(o, "letter", l.letter);
		obs_data_set_double(o, "line", l.line);
		obs_data_set_int(o, "align", l.align);
		obs_data_set_int(o, "valign", l.valign);
		obs_data_set_bool(o, "shrink", l.shrink);
		obs_data_set_bool(o, "wrap", l.wrap);
		obs_data_set_bool(o, "caps", l.caps);
		obs_data_set_bool(o, "reveal_words", l.revealWords);
	}
	if (l.timerBar)
		obs_data_set_int(o, "timer_bar", l.timerBar);
	if (l.type == LayerType::Image || l.type == LayerType::Logo) {
		obs_data_set_string(o, "asset", l.asset.c_str());
		obs_data_set_int(o, "fit", l.fit);
	}
	if (!l.fitIds.empty()) {
		ArrayRef ids(obs_data_array_create());
		for (const std::string &id : l.fitIds) {
			DataRef x(obs_data_create());
			obs_data_set_string(x.d, "id", id.c_str());
			obs_data_array_push_back(ids.a, x.d);
		}
		obs_data_set_array(o, "fit_ids", ids.a);
		obs_data_set_double(o, "fit_pad", l.fitPad);
		obs_data_set_double(o, "fit_extra", l.fitExtra);
	}
	WriteAnim(o, "anim_in", l.in);
	WriteAnim(o, "anim_out", l.out);
	WriteAnim(o, "anim_loop", l.loop);
	ArrayRef tracks(obs_data_array_create());
	for (const Track &t : l.tracks) {
		if (t.keys.empty())
			continue;
		DataRef x(obs_data_create());
		obs_data_set_string(x.d, "prop", PropWord(t.prop));
		ArrayRef keys(obs_data_array_create());
		for (const Keyframe &k : t.keys) {
			DataRef kd(obs_data_create());
			obs_data_set_double(kd.d, "t", k.t);
			obs_data_set_double(kd.d, "v", k.v);
			obs_data_set_string(kd.d, "e", EaseWord(k.ease));
			if (k.gen)
				obs_data_set_bool(kd.d, "g", true);
			obs_data_array_push_back(keys.a, kd.d);
		}
		obs_data_set_array(x.d, "keys", keys.a);
		obs_data_array_push_back(tracks.a, x.d);
	}
	obs_data_set_array(o, "tracks", tracks.a);
}

Layer ReadLayer(obs_data_t *o)
{
	Layer l;
	l.v = DefaultValues();
	l.id = GetS(o, "id");
	l.name = GetS(o, "name");
	const std::string type = GetS(o, "type", "rect");
	for (int i = 0; i < kLayerTypes; i++)
		if (type == kTypeWords[i])
			l.type = (LayerType)i;
	l.parent = GetS(o, "parent");
	l.visible = GetB(o, "visible", true);
	l.locked = GetB(o, "locked", false);
	{
		DataRef p(obs_data_get_obj(o, "props"));
		if (p.d)
			for (int i = 0; i < kProps; i++)
				l.v[i] = GetD(p.d, kPropWords[i], l.v[i]);
	}
	l.fill = (uint32_t)GetI(o, "fill", l.fill);
	{
		DataRef g(obs_data_get_obj(o, "gradient"));
		if (g.d) {
			l.grad.on = GetB(g.d, "on", false);
			l.grad.type = std::clamp((int)GetI(g.d, "type", 0), 0, 3);
			l.grad.angle = GetD(g.d, "angle", 0.0);
			l.grad.cx = GetD(g.d, "cx", 0.5);
			l.grad.cy = GetD(g.d, "cy", 0.5);
			l.grad.scale = GetD(g.d, "scale", 1.0);
			ArrayRef stops(obs_data_get_array(g.d, "stops"));
			const size_t n = stops.a ? obs_data_array_count(stops.a) : 0;
			for (size_t i = 0; i < n; i++) {
				DataRef x(obs_data_array_item(stops.a, i));
				l.grad.stops.push_back({std::clamp(GetD(x.d, "pos", 0.0), 0.0, 1.0), (uint32_t)GetI(x.d, "color", 0xFF000000)});
			}
			std::sort(l.grad.stops.begin(), l.grad.stops.end(),
				  [](const auto &a, const auto &b) { return a.first < b.first; });
		}
	}
	l.stroke = (uint32_t)GetI(o, "stroke", l.stroke);
	l.strokeW = GetD(o, "stroke_w", l.strokeW);
	l.radius = GetD(o, "radius", l.radius);
	l.shadow = GetB(o, "shadow", l.shadow);
	l.shadowColor = (uint32_t)GetI(o, "shadow_color", l.shadowColor);
	l.shadowDist = GetD(o, "shadow_dist", l.shadowDist);
	l.shadowAngle = GetD(o, "shadow_angle", l.shadowAngle);
	l.shadowBlur = GetD(o, "shadow_blur", l.shadowBlur);
	l.outline = GetB(o, "outline", l.outline);
	l.outlineColor = (uint32_t)GetI(o, "outline_color", l.outlineColor);
	l.outlineW = GetD(o, "outline_w", l.outlineW);
	l.text = GetS(o, "text");
	l.field = GetS(o, "field");
	l.font = GetS(o, "font", l.font);
	l.size = std::max(1.0, GetD(o, "size", l.size));
	l.bold = GetB(o, "bold", l.bold);
	l.italic = GetB(o, "italic", l.italic);
	l.letter = GetD(o, "letter", l.letter);
	l.line = std::clamp(GetD(o, "line", l.line), 0.3, 5.0);
	l.align = std::clamp((int)GetI(o, "align", l.align), 0, 2);
	l.valign = std::clamp((int)GetI(o, "valign", l.valign), 0, 2);
	l.shrink = GetB(o, "shrink", l.shrink);
	l.wrap = GetB(o, "wrap", l.wrap);
	l.caps = GetB(o, "caps", l.caps);
	l.revealWords = GetB(o, "reveal_words", l.revealWords);
	l.timerBar = std::clamp((int)GetI(o, "timer_bar", 0), 0, 2);
	l.asset = GetS(o, "asset");
	l.fit = std::clamp((int)GetI(o, "fit", l.fit), 0, 2);
	{
		ArrayRef ids(obs_data_get_array(o, "fit_ids"));
		const size_t n = ids.a ? obs_data_array_count(ids.a) : 0;
		for (size_t i = 0; i < n; i++) {
			DataRef x(obs_data_array_item(ids.a, i));
			l.fitIds.push_back(GetS(x.d, "id"));
		}
		l.fitPad = GetD(o, "fit_pad", 0.0);
		l.fitExtra = GetD(o, "fit_extra", 0.0);
	}
	l.in = ReadAnim(o, "anim_in", l.in);
	l.out = ReadAnim(o, "anim_out", l.out);
	SimpleAnim loopDef;
	loopDef.dur = 1.0;
	loopDef.ease = SimpleEase::EaseInOut;
	l.loop = ReadAnim(o, "anim_loop", loopDef);
	l.in.preset = std::clamp(l.in.preset, 0, kPresets - 1);
	l.out.preset = std::clamp(l.out.preset, 0, kPresets - 1);
	l.loop.preset = std::clamp(l.loop.preset, 0, kLoopPresets - 1);
	ArrayRef tracks(obs_data_get_array(o, "tracks"));
	const size_t n = tracks.a ? obs_data_array_count(tracks.a) : 0;
	for (size_t i = 0; i < n; i++) {
		DataRef x(obs_data_array_item(tracks.a, i));
		Prop p;
		if (!PropFromWord(GetS(x.d, "prop"), p))
			continue;
		Track &t = l.TrackOf(p);
		ArrayRef keys(obs_data_get_array(x.d, "keys"));
		const size_t m = keys.a ? obs_data_array_count(keys.a) : 0;
		for (size_t j = 0; j < m; j++) {
			DataRef kd(obs_data_array_item(keys.a, j));
			Keyframe k;
			k.t = std::max(0.0, GetD(kd.d, "t", 0.0));
			k.v = GetD(kd.d, "v", 0.0);
			Ease e = Ease::Linear;
			if (EaseFromWord(GetS(kd.d, "e", "linear"), e))
				k.ease = e;
			k.gen = GetB(kd.d, "g", false);
			t.keys.push_back(k);
		}
		std::stable_sort(t.keys.begin(), t.keys.end(), [](const Keyframe &a, const Keyframe &b) { return a.t < b.t; });
	}
	return l;
}

} // namespace

/* ---- names ---- */

const char *LayerTypeWord(LayerType t)
{
	const int i = (int)t;
	return i >= 0 && i < kLayerTypes ? kTypeWords[i] : "rect";
}
const char *LayerTypeName(LayerType t)
{
	const int i = (int)t;
	return i >= 0 && i < kLayerTypes ? kTypeNames[i] : "";
}
bool IsTextLayer(LayerType t)
{
	return t == LayerType::Text || t == LayerType::Timer;
}
bool IsShapeLayer(LayerType t)
{
	return t == LayerType::Rect || t == LayerType::Ellipse || t == LayerType::Line;
}
const char *PropWord(Prop p)
{
	const int i = (int)p;
	return i >= 0 && i < kProps ? kPropWords[i] : "x";
}
const char *PropName(Prop p)
{
	const int i = (int)p;
	return i >= 0 && i < kProps ? kPropNames[i] : "";
}
bool PropFromWord(const std::string &w, Prop &out)
{
	for (int i = 0; i < kProps; i++)
		if (w == kPropWords[i]) {
			out = (Prop)i;
			return true;
		}
	return false;
}
PropRange PropLimits(Prop p)
{
	switch (p) {
	case Prop::X:
	case Prop::Y:
		return {-20000, 20000, 0, 1, " px"};
	case Prop::W:
	case Prop::H:
		return {0, 20000, 100, 1, " px"};
	case Prop::Rotation:
		return {-3600, 3600, 0, 1, "°"};
	case Prop::AnchorX:
	case Prop::AnchorY:
		return {-100, 200, 0, 1, " %"};
	case Prop::ScaleX:
	case Prop::ScaleY:
		return {0, 1000, 100, 1, " %"};
	case Prop::Opacity:
		return {0, 100, 100, 1, " %"};
	case Prop::CropL:
	case Prop::CropT:
	case Prop::CropR:
	case Prop::CropB:
		return {0, 100, 0, 1, " %"};
	case Prop::Blur:
		return {0, 200, 0, 1, " px"};
	case Prop::Reveal:
		return {0, 100, 100, 1, " %"};
	case Prop::RotX:
	case Prop::RotY:
		return {-3600, 3600, 0, 1, "°"};
	case Prop::Z:
		return {-20000, 20000, 0, 1, " px"};
	}
	return {0, 1, 0, 1, ""};
}
const char *EaseWord(Ease e)
{
	const int i = (int)e;
	return i >= 0 && i < kEases ? kEaseWords[i] : "linear";
}
const char *EaseName(Ease e)
{
	const int i = (int)e;
	return i >= 0 && i < kEases ? kEaseNames[i] : "";
}
bool EaseFromWord(const std::string &w, Ease &out)
{
	for (int i = 0; i < kEases; i++)
		if (w == kEaseWords[i]) {
			out = (Ease)i;
			return true;
		}
	return false;
}

const char *PresetName(Preset p, bool out)
{
	switch (p) {
	case Preset::None: return "None";
	case Preset::Fade: return out ? "Fade out" : "Fade in";
	case Preset::SlideLeft: return out ? "Slide out to the left" : "Slide in from the left";
	case Preset::SlideRight: return out ? "Slide out to the right" : "Slide in from the right";
	case Preset::SlideTop: return out ? "Slide out to the top" : "Slide in from the top";
	case Preset::SlideBottom: return out ? "Slide out to the bottom" : "Slide in from the bottom";
	case Preset::WipeLeft: return out ? "Wipe to the left" : "Wipe from the left";
	case Preset::WipeRight: return out ? "Wipe to the right" : "Wipe from the right";
	case Preset::WipeTop: return out ? "Wipe to the top" : "Wipe from the top";
	case Preset::WipeBottom: return out ? "Wipe to the bottom" : "Wipe from the bottom";
	case Preset::Scale: return out ? "Scale down" : "Scale up";
	case Preset::Rotate: return out ? "Rotate out" : "Rotate in";
	case Preset::TypeLetters: return out ? "Typewriter back, by letters" : "Typewriter, by letters";
	case Preset::TypeWords: return out ? "Typewriter back, by words" : "Typewriter, by words";
	case Preset::Blur: return out ? "Blur out" : "Blur in";
	case Preset::Zoom: return out ? "Zoom out (grows and fades)" : "Zoom in (from big)";
	case Preset::Pop: return out ? "Pop out" : "Pop in";
	case Preset::Drop: return out ? "Fall down" : "Drop in with a bounce";
	case Preset::Unfold: return out ? "Fold to a line" : "Unfold from a line";
	case Preset::Stretch: return out ? "Squeeze sideways" : "Stretch open sideways";
	case Preset::SlideBlurLeft: return out ? "Fly out to the left (motion blur)" : "Fly in from the left (motion blur)";
	case Preset::SlideBlurRight: return out ? "Fly out to the right (motion blur)" : "Fly in from the right (motion blur)";
	case Preset::FlipX: return out ? "3D: flip away (horizontal axis)" : "3D: flip in (horizontal axis)";
	case Preset::FlipY: return out ? "3D: flip away (vertical axis)" : "3D: flip in (vertical axis)";
	case Preset::Door: return out ? "3D: door closes" : "3D: door opens";
	case Preset::FlyFar: return out ? "3D: fly away into the distance" : "3D: come from the distance";
	case Preset::FlyCamera: return out ? "3D: fly at the viewer" : "3D: come from behind the camera";
	case Preset::Spin3D: return out ? "3D: spin out" : "3D: spin in";
	case Preset::Tumble: return out ? "3D: tumble away" : "3D: tumble in";
	}
	return "";
}
bool PresetIs3D(Preset p)
{
	return p == Preset::FlipX || p == Preset::FlipY || p == Preset::Door || p == Preset::FlyFar || p == Preset::FlyCamera ||
	       p == Preset::Spin3D || p == Preset::Tumble;
}
const char *LoopPresetName(LoopPreset p)
{
	switch (p) {
	case LoopPreset::None: return "None";
	case LoopPreset::Pulse: return "Pulse (scale)";
	case LoopPreset::Blink: return "Blink (opacity)";
	case LoopPreset::Bob: return "Float up and down";
	case LoopPreset::Spin: return "Spin";
	case LoopPreset::Sway: return "Sway";
	case LoopPreset::Crawl: return "Ticker: run right to left";
	case LoopPreset::Roll: return "Credits: roll up";
	case LoopPreset::Swing3D: return "3D: swing";
	case LoopPreset::Float3D: return "3D: float in depth";
	case LoopPreset::Turn3D: return "3D: keep turning";
	case LoopPreset::Breathe: return "Breathe (slow)";
	case LoopPreset::Shake: return "Shake";
	}
	return "";
}
const char *SimpleEaseName(SimpleEase e)
{
	switch (e) {
	case SimpleEase::Linear: return "Linear";
	case SimpleEase::EaseIn: return "Ease in";
	case SimpleEase::EaseOut: return "Ease out";
	case SimpleEase::EaseInOut: return "Ease in and out";
	case SimpleEase::Back: return "Back (overshoot)";
	case SimpleEase::Elastic: return "Elastic";
	}
	return "";
}

double EaseValue(Ease e, double p)
{
	p = std::clamp(p, 0.0, 1.0);
	constexpr double c1 = 1.70158, c3 = c1 + 1.0, c4 = 2.0 * kPi / 3.0;
	switch (e) {
	case Ease::Linear:
		return p;
	case Ease::In:
		return p * p * p;
	case Ease::Out:
		return 1.0 - std::pow(1.0 - p, 3.0);
	case Ease::InOut:
		return p < 0.5 ? 4.0 * p * p * p : 1.0 - std::pow(-2.0 * p + 2.0, 3.0) / 2.0;
	case Ease::BackIn:
		return c3 * p * p * p - c1 * p * p;
	case Ease::BackOut:
		return 1.0 + c3 * std::pow(p - 1.0, 3.0) + c1 * std::pow(p - 1.0, 2.0);
	case Ease::ElasticIn:
		if (p <= 0.0 || p >= 1.0)
			return p;
		return -std::pow(2.0, 10.0 * p - 10.0) * std::sin((p * 10.0 - 10.75) * c4);
	case Ease::ElasticOut:
		if (p <= 0.0 || p >= 1.0)
			return p;
		return std::pow(2.0, -10.0 * p) * std::sin((p * 10.0 - 0.75) * c4) + 1.0;
	case Ease::Hold:
		return p >= 1.0 ? 1.0 : 0.0;
	}
	return p;
}

/* ---- layer / doc ---- */

const Track *Layer::FindTrack(Prop p) const
{
	for (const Track &t : tracks)
		if (t.prop == p)
			return &t;
	return nullptr;
}
Track *Layer::FindTrack(Prop p)
{
	for (Track &t : tracks)
		if (t.prop == p)
			return &t;
	return nullptr;
}
Track &Layer::TrackOf(Prop p)
{
	if (Track *t = FindTrack(p))
		return *t;
	tracks.push_back({p, {}});
	return tracks.back();
}

int Doc::Find(const std::string &id) const
{
	for (size_t i = 0; i < layers.size(); i++)
		if (layers[i].id == id)
			return (int)i;
	return -1;
}

std::string Doc::NewId(const std::string &base) const
{
	for (int n = 1;; n++) {
		const std::string id = base + std::to_string(n);
		if (Find(id) < 0)
			return id;
	}
}

std::vector<std::string> Doc::Fields() const
{
	std::vector<std::string> out;
	for (const Layer &l : layers)
		if (IsTextLayer(l.type) && !l.field.empty() &&
		    std::none_of(out.begin(), out.end(), [&](const std::string &f) { return Lower(f) == Lower(l.field); }))
			out.push_back(l.field);
	return out;
}

const Asset *Doc::FindAsset(const std::string &id) const
{
	for (const Asset &a : assets)
		if (a.id == id)
			return &a;
	return nullptr;
}

/* ---- JSON ---- */

void WriteDoc(obs_data_t *o, const Doc &d)
{
	obs_data_set_string(o, "format", kFileFormat);
	obs_data_set_int(o, "version", 1);
	obs_data_set_int(o, "w", d.w);
	obs_data_set_int(o, "h", d.h);
	obs_data_set_bool(o, "project_size", d.projectSize);
	obs_data_set_double(o, "in_end", d.inEnd);
	obs_data_set_double(o, "out_start", d.outStart);
	obs_data_set_double(o, "end", d.end);
	obs_data_set_bool(o, "loop_hold", d.loopHold);
	obs_data_set_bool(o, "wait_out", d.waitOut);
	obs_data_set_int(o, "text_fade_ms", d.textFadeMs);
	obs_data_set_double(o, "persp", d.persp);
	obs_data_set_string(o, "template", d.tpl.c_str());
	{
		ArrayRef layers(obs_data_array_create());
		for (const Layer &l : d.layers) {
			DataRef x(obs_data_create());
			WriteLayer(x.d, l);
			obs_data_array_push_back(layers.a, x.d);
		}
		obs_data_set_array(o, "layers", layers.a);
	}
	{
		ArrayRef assets(obs_data_array_create());
		for (const Asset &a : d.assets) {
			DataRef x(obs_data_create());
			obs_data_set_string(x.d, "id", a.id.c_str());
			obs_data_set_string(x.d, "name", a.name.c_str());
			obs_data_set_string(x.d, "data", a.data.c_str());
			obs_data_array_push_back(assets.a, x.d);
		}
		obs_data_set_array(o, "assets", assets.a);
	}
	{
		DataRef data(obs_data_create());
		ArrayRef cols(obs_data_array_create());
		for (const std::string &c : d.data.columns) {
			DataRef x(obs_data_create());
			obs_data_set_string(x.d, "name", c.c_str());
			obs_data_array_push_back(cols.a, x.d);
		}
		obs_data_set_array(data.d, "columns", cols.a);
		ArrayRef rows(obs_data_array_create());
		for (const auto &r : d.data.rows) {
			DataRef x(obs_data_create());
			ArrayRef cells(obs_data_array_create());
			for (const std::string &c : r) {
				DataRef cell(obs_data_create());
				obs_data_set_string(cell.d, "v", c.c_str());
				obs_data_array_push_back(cells.a, cell.d);
			}
			obs_data_set_array(x.d, "cells", cells.a);
			obs_data_array_push_back(rows.a, x.d);
		}
		obs_data_set_array(data.d, "rows", rows.a);
		obs_data_set_string(data.d, "csv", d.data.csv.c_str());
		obs_data_set_obj(o, "data", data.d);
	}
}

Doc ReadDoc(obs_data_t *o)
{
	Doc d;
	d.w = std::clamp((int)GetI(o, "w", d.w), 16, 16384);
	d.h = std::clamp((int)GetI(o, "h", d.h), 16, 16384);
	d.projectSize = GetB(o, "project_size", d.projectSize);
	d.inEnd = std::max(0.0, GetD(o, "in_end", d.inEnd));
	d.outStart = std::max(d.inEnd, GetD(o, "out_start", d.outStart));
	d.end = std::max(d.outStart, GetD(o, "end", d.end));
	d.loopHold = GetB(o, "loop_hold", d.loopHold);
	d.waitOut = GetB(o, "wait_out", d.waitOut);
	d.textFadeMs = std::clamp((int)GetI(o, "text_fade_ms", d.textFadeMs), 0, 5000);
	d.persp = std::clamp(GetD(o, "persp", d.persp), 200.0, 20000.0);
	d.tpl = GetS(o, "template");
	d.layers.clear();
	{
		ArrayRef layers(obs_data_get_array(o, "layers"));
		const size_t n = layers.a ? obs_data_array_count(layers.a) : 0;
		for (size_t i = 0; i < n; i++) {
			DataRef x(obs_data_array_item(layers.a, i));
			d.layers.push_back(ReadLayer(x.d));
		}
	}
	/* ids: unique and not empty (a hand-made file) */
	std::set<std::string> seen;
	for (Layer &l : d.layers) {
		if (l.id.empty() || seen.count(l.id))
			l.id = d.NewId("L");
		seen.insert(l.id);
	}
	for (Layer &l : d.layers) /* a parent that is no group: on the canvas */
		if (!l.parent.empty()) {
			const int p = d.Find(l.parent);
			if (p < 0 || d.layers[p].type != LayerType::Group || l.parent == l.id)
				l.parent.clear();
		}
	{
		ArrayRef assets(obs_data_get_array(o, "assets"));
		const size_t n = assets.a ? obs_data_array_count(assets.a) : 0;
		for (size_t i = 0; i < n; i++) {
			DataRef x(obs_data_array_item(assets.a, i));
			d.assets.push_back({GetS(x.d, "id"), GetS(x.d, "name"), GetS(x.d, "data")});
		}
	}
	{
		DataRef data(obs_data_get_obj(o, "data"));
		if (data.d) {
			ArrayRef cols(obs_data_get_array(data.d, "columns"));
			const size_t nc = cols.a ? obs_data_array_count(cols.a) : 0;
			for (size_t i = 0; i < nc; i++) {
				DataRef x(obs_data_array_item(cols.a, i));
				d.data.columns.push_back(GetS(x.d, "name"));
			}
			ArrayRef rows(obs_data_get_array(data.d, "rows"));
			const size_t nr = rows.a ? obs_data_array_count(rows.a) : 0;
			for (size_t i = 0; i < nr; i++) {
				DataRef x(obs_data_array_item(rows.a, i));
				ArrayRef cells(obs_data_get_array(x.d, "cells"));
				std::vector<std::string> r;
				const size_t m = cells.a ? obs_data_array_count(cells.a) : 0;
				for (size_t j = 0; j < m; j++) {
					DataRef c(obs_data_array_item(cells.a, j));
					r.push_back(GetS(c.d, "v"));
				}
				d.data.rows.push_back(r);
			}
			d.data.csv = GetS(data.d, "csv");
		}
	}
	return d;
}

std::string ToJson(const Doc &d, bool pretty)
{
	DataRef o(obs_data_create());
	WriteDoc(o.d, d);
	const char *j = pretty ? obs_data_get_json_pretty(o.d) : obs_data_get_json(o.d);
	return j ? std::string(j) : std::string();
}

bool FromJson(const std::string &json, Doc &out, std::string *error)
{
	DataRef o(obs_data_create_from_json(json.c_str()));
	if (!o.d) {
		if (error)
			*error = "not JSON";
		return false;
	}
	const std::string fmt = GetS(o.d, "format");
	if (!fmt.empty() && fmt != kFileFormat) {
		if (error)
			*error = "not a title (" + fmt + ")";
		return false;
	}
	out = ReadDoc(o.d);
	return true;
}

/* ---- animation ---- */

double Value(const Layer &l, Prop p, double t)
{
	const Track *tr = l.FindTrack(p);
	if (!tr || tr->keys.empty())
		return l.Get(p);
	const auto &k = tr->keys;
	if (t <= k.front().t)
		return k.front().v;
	if (t >= k.back().t)
		return k.back().v;
	/* the segment of t (keys sorted) */
	size_t i = (size_t)(std::upper_bound(k.begin(), k.end(), t, [](double x, const Keyframe &key) { return x < key.t; }) - k.begin());
	if (i == 0)
		return k.front().v;
	const Keyframe &a = k[i - 1], &b = k[i];
	const double span = b.t - a.t;
	if (span <= 1e-9)
		return b.v;
	const double e = EaseValue(a.ease, (t - a.t) / span);
	return a.v + (b.v - a.v) * e;
}

std::array<double, kProps> Values(const Layer &l, double t)
{
	std::array<double, kProps> v = l.v;
	for (const Track &tr : l.tracks)
		if (!tr.keys.empty())
			v[(int)tr.prop] = Value(l, tr.prop, t);
	return v;
}

bool HasOwnKeys(const Layer &l, Prop p)
{
	const Track *t = l.FindTrack(p);
	return t && std::any_of(t->keys.begin(), t->keys.end(), [](const Keyframe &k) { return !k.gen; });
}

namespace {

Ease ForIn(SimpleEase e)
{
	switch (e) {
	case SimpleEase::Linear: return Ease::Linear;
	case SimpleEase::EaseIn: return Ease::In;
	case SimpleEase::EaseOut: return Ease::Out;
	case SimpleEase::EaseInOut: return Ease::InOut;
	case SimpleEase::Back: return Ease::BackOut;
	case SimpleEase::Elastic: return Ease::ElasticOut;
	}
	return Ease::Out;
}
Ease ForOut(SimpleEase e)
{
	switch (e) {
	case SimpleEase::Linear: return Ease::Linear;
	case SimpleEase::EaseIn: return Ease::In;
	case SimpleEase::EaseOut: return Ease::Out;
	case SimpleEase::EaseInOut: return Ease::InOut;
	case SimpleEase::Back: return Ease::BackIn;
	case SimpleEase::Elastic: return Ease::ElasticIn;
	}
	return Ease::In;
}

void AddGen(Layer &l, Prop p, double t, double v, Ease e)
{
	Track &tr = l.TrackOf(p);
	Keyframe k;
	k.t = std::max(0.0, t);
	k.v = v;
	k.ease = e;
	k.gen = true;
	auto it = std::upper_bound(tr.keys.begin(), tr.keys.end(), k.t, [](double x, const Keyframe &key) { return x < key.t; });
	tr.keys.insert(it, k);
}

/* how far a layer must move to be off the canvas (its box in the canvas, as now, without rotation) */
void Offscreen(const Doc &d, const Layer &l, double &left, double &right, double &up, double &down)
{
	const double w = l.Get(Prop::W) * l.Get(Prop::ScaleX) / 100.0, h = l.Get(Prop::H) * l.Get(Prop::ScaleY) / 100.0;
	double x0 = l.Get(Prop::X) - l.Get(Prop::AnchorX) / 100.0 * w, y0 = l.Get(Prop::Y) - l.Get(Prop::AnchorY) / 100.0 * h;
	/* a layer in a group: its group's place on the canvas */
	for (std::string p = l.parent; !p.empty();) {
		const int gi = d.Find(p);
		if (gi < 0)
			break;
		const Layer &g = d.layers[gi];
		x0 += g.Get(Prop::X) - g.Get(Prop::AnchorX) / 100.0 * g.Get(Prop::W);
		y0 += g.Get(Prop::Y) - g.Get(Prop::AnchorY) / 100.0 * g.Get(Prop::H);
		p = g.parent;
	}
	const double margin = 20.0;
	left = x0 + w + margin;            /* move left by this: right edge off the left side */
	right = (double)d.w - x0 + margin; /* move right */
	up = y0 + h + margin;
	down = (double)d.h - y0 + margin;
}

void GenPhase(const Doc &d, Layer &l, const SimpleAnim &a, bool out)
{
	const Preset p = (Preset)a.preset;
	if (p == Preset::None || a.dur <= 0.0)
		return;
	const double t0 = (out ? d.outStart : 0.0) + a.delay;
	const double t1 = t0 + a.dur;
	const Ease e = out ? ForOut(a.ease) : ForIn(a.ease);
	/* in: from the hidden value to the layer's; out: from the layer's value to the hidden one */
	auto anim = [&](Prop prop, double hidden, Ease ease) {
		const double base = l.Get(prop);
		if (out) {
			AddGen(l, prop, t0, base, ease);
			AddGen(l, prop, t1, hidden, Ease::Linear);
		} else {
			AddGen(l, prop, t0, hidden, ease);
			AddGen(l, prop, t1, base, Ease::Linear);
		}
	};
	double left = 0, right = 0, up = 0, down = 0;
	Offscreen(d, l, left, right, up, down);
	/* a motion that no two keys describe (a circle, a curve of opacity): sampled in 12 steps along the
	 * phase's curve, linear between them; fn(k): k = 0 the layer's own value, 1 the hidden end. `eased`:
	 * k follows the phase's curve, else k is the plain time fraction (in: 1 -> 0, out: 0 -> 1) */
	auto sampled = [&](Prop prop, const std::function<double(double)> &fn, bool eased) {
		constexpr int n = 12;
		for (int i = 0; i <= n; i++) {
			const double f = (double)i / n;                       /* time fraction of the phase */
			const double q = eased ? EaseValue(e, f) : f;          /* progress of the motion */
			const double k = out ? q : 1.0 - q;                    /* 1 = hidden */
			AddGen(l, prop, t0 + f * a.dur, fn(k), Ease::Linear);
		}
	};
	switch (p) {
	case Preset::None:
		break;
	case Preset::Fade:
		anim(Prop::Opacity, 0.0, e);
		break;
	case Preset::SlideLeft:
		anim(Prop::X, l.Get(Prop::X) - left, e);
		break;
	case Preset::SlideRight:
		anim(Prop::X, l.Get(Prop::X) + right, e);
		break;
	case Preset::SlideTop:
		anim(Prop::Y, l.Get(Prop::Y) - up, e);
		break;
	case Preset::SlideBottom:
		anim(Prop::Y, l.Get(Prop::Y) + down, e);
		break;
	case Preset::WipeLeft:
		anim(Prop::CropR, 100.0 - l.Get(Prop::CropL), e);
		break;
	case Preset::WipeRight:
		anim(Prop::CropL, 100.0 - l.Get(Prop::CropR), e);
		break;
	case Preset::WipeTop:
		anim(Prop::CropB, 100.0 - l.Get(Prop::CropT), e);
		break;
	case Preset::WipeBottom:
		anim(Prop::CropT, 100.0 - l.Get(Prop::CropB), e);
		break;
	case Preset::Scale:
		anim(Prop::ScaleX, 0.0, e);
		anim(Prop::ScaleY, 0.0, e);
		break;
	case Preset::Rotate:
		anim(Prop::Rotation, l.Get(Prop::Rotation) + (out ? 180.0 : -180.0), e);
		anim(Prop::Opacity, 0.0, e);
		break;
	case Preset::TypeLetters:
	case Preset::TypeWords:
		anim(Prop::Reveal, 0.0, Ease::Linear);
		break;
	case Preset::Blur:
		anim(Prop::Blur, 40.0, e);
		anim(Prop::Opacity, 0.0, e);
		break;
	case Preset::Zoom:
		anim(Prop::ScaleX, l.Get(Prop::ScaleX) * 2.5, e);
		anim(Prop::ScaleY, l.Get(Prop::ScaleY) * 2.5, e);
		anim(Prop::Opacity, 0.0, e);
		anim(Prop::Blur, 24.0, e);
		break;
	case Preset::Pop:
		anim(Prop::ScaleX, 0.0, out ? Ease::BackIn : Ease::BackOut);
		anim(Prop::ScaleY, 0.0, out ? Ease::BackIn : Ease::BackOut);
		break;
	case Preset::Drop:
		anim(Prop::Y, l.Get(Prop::Y) + (out ? down : -up), out ? Ease::In : Ease::BackOut);
		break;
	case Preset::Unfold:
		anim(Prop::ScaleY, 0.0, e);
		break;
	case Preset::Stretch:
		anim(Prop::ScaleX, 0.0, e);
		break;
	case Preset::SlideBlurLeft:
	case Preset::SlideBlurRight: {
		const bool toLeft = p == Preset::SlideBlurLeft;
		anim(Prop::X, l.Get(Prop::X) + (toLeft ? -left : right), e);
		/* the blur only while it moves fast: full at the far end, none at rest */
		anim(Prop::Blur, 30.0, e);
		break;
	}
	case Preset::FlipX:
		anim(Prop::RotX, l.Get(Prop::RotX) + (out ? -90.0 : 90.0), e);
		sampled(Prop::Opacity, [&](double k) { return l.Get(Prop::Opacity) * std::clamp(1.0 - k * 1.25, 0.0, 1.0); }, false);
		break;
	case Preset::FlipY:
		anim(Prop::RotY, l.Get(Prop::RotY) + (out ? 90.0 : -90.0), e);
		sampled(Prop::Opacity, [&](double k) { return l.Get(Prop::Opacity) * std::clamp(1.0 - k * 1.25, 0.0, 1.0); }, false);
		break;
	case Preset::Door: {
		/* turns around the layer's left edge: the anchor moves on a circle around that hinge */
		const double sx = l.Get(Prop::ScaleX) / 100.0;
		const double dx = l.Get(Prop::AnchorX) / 100.0 * l.Get(Prop::W) * sx;
		const double x = l.Get(Prop::X), z = l.Get(Prop::Z), ry = l.Get(Prop::RotY);
		auto ang = [&](double k) { return 100.0 * k * kPi / 180.0; }; /* k: 0 at rest, 1 hidden */
		sampled(Prop::RotY, [&](double k) { return ry + 100.0 * k; }, true);
		sampled(Prop::X, [&](double k) { return x - dx + dx * std::cos(ang(k)); }, true);
		sampled(Prop::Z, [&](double k) { return z - dx * std::sin(ang(k)); }, true);
		sampled(Prop::Opacity, [&](double k) { return l.Get(Prop::Opacity) * std::clamp((1.0 - k) * 3.0, 0.0, 1.0); }, false);
		break;
	}
	case Preset::FlyFar:
		anim(Prop::Z, l.Get(Prop::Z) + 6000.0, e);
		sampled(Prop::Opacity, [&](double k) { return l.Get(Prop::Opacity) * std::clamp((1.0 - k) * 2.5, 0.0, 1.0); }, false);
		break;
	case Preset::FlyCamera:
		anim(Prop::Z, l.Get(Prop::Z) - d.persp * 0.93, e);
		sampled(Prop::Opacity, [&](double k) { return l.Get(Prop::Opacity) * std::clamp((1.0 - k) * 4.0, 0.0, 1.0); }, false);
		break;
	case Preset::Spin3D:
		anim(Prop::RotY, l.Get(Prop::RotY) + (out ? 360.0 : -360.0), e);
		anim(Prop::ScaleX, l.Get(Prop::ScaleX) * 0.2, e);
		anim(Prop::ScaleY, l.Get(Prop::ScaleY) * 0.2, e);
		anim(Prop::Opacity, 0.0, e);
		break;
	case Preset::Tumble:
		anim(Prop::Y, l.Get(Prop::Y) + (out ? down : -up), out ? Ease::In : Ease::Out);
		anim(Prop::RotX, l.Get(Prop::RotX) + (out ? 200.0 : -200.0), out ? Ease::In : Ease::Out);
		anim(Prop::Rotation, l.Get(Prop::Rotation) + (out ? 35.0 : -35.0), out ? Ease::In : Ease::Out);
		/* tumbling near the camera can still throw a corner into the picture: it fades on the way */
		sampled(Prop::Opacity, [&](double k) { return l.Get(Prop::Opacity) * std::clamp((1.0 - k) * 2.5, 0.0, 1.0); }, false);
		break;
	}
}

void GenLoop(const Doc &d, Layer &l)
{
	const LoopPreset p = (LoopPreset)l.loop.preset;
	const double hold = d.outStart - d.inEnd;
	if (p == LoopPreset::None || hold <= 0.01 || l.loop.dur <= 0.01)
		return;
	const int n = std::max(1, (int)std::floor(hold / l.loop.dur + 1e-6));
	const double period = hold / n; /* a whole number of cycles: seamless */
	const Ease e = l.loop.ease == SimpleEase::Linear ? Ease::Linear : Ease::InOut;
	auto cycle = [&](Prop prop, const std::vector<double> &vals) { /* evenly over each period, back to the first */
		const size_t m = vals.size();
		for (int c = 0; c < n; c++)
			for (size_t i = 0; i < m; i++) {
				const double t = d.inEnd + c * period + period * (double)i / (double)m;
				AddGen(l, prop, t, vals[i], e);
			}
		AddGen(l, prop, d.outStart, vals[0], e);
	};
	const double amt = l.loop.amount;
	switch (p) {
	case LoopPreset::None:
		break;
	case LoopPreset::Pulse: {
		const double k = 1.0 + (amt > 0 ? amt : 6.0) / 100.0;
		cycle(Prop::ScaleX, {l.Get(Prop::ScaleX), l.Get(Prop::ScaleX) * k});
		cycle(Prop::ScaleY, {l.Get(Prop::ScaleY), l.Get(Prop::ScaleY) * k});
		break;
	}
	case LoopPreset::Blink: {
		const double o = l.Get(Prop::Opacity);
		cycle(Prop::Opacity, {o, o * (1.0 - std::clamp(amt > 0 ? amt : 75.0, 0.0, 100.0) / 100.0)});
		break;
	}
	case LoopPreset::Bob: {
		const double y = l.Get(Prop::Y);
		cycle(Prop::Y, {y, y - (amt > 0 ? amt : 12.0)});
		break;
	}
	case LoopPreset::Spin: {
		const double r = l.Get(Prop::Rotation);
		AddGen(l, Prop::Rotation, d.inEnd, r, Ease::Linear);
		AddGen(l, Prop::Rotation, d.outStart, r + 360.0 * n * (amt < 0 ? -1.0 : 1.0), Ease::Linear);
		break;
	}
	case LoopPreset::Sway: {
		const double r = l.Get(Prop::Rotation), a = amt > 0 ? amt : 5.0;
		cycle(Prop::Rotation, {r, r + a, r, r - a});
		break;
	}
	case LoopPreset::Crawl:
	case LoopPreset::Roll: {
		/* one pass per cycle: from off the canvas on one side to off the other, linear, then jump back */
		double left = 0, right = 0, up = 0, down = 0;
		Offscreen(d, l, left, right, up, down);
		const bool crawl = p == LoopPreset::Crawl;
		const Prop prop = crawl ? Prop::X : Prop::Y;
		const double base = l.Get(prop);
		const double from = crawl ? base + right : base + down, to = crawl ? base - left : base - up;
		for (int c = 0; c < n; c++) {
			const double ts = d.inEnd + c * period;
			AddGen(l, prop, ts, from, Ease::Linear);
			AddGen(l, prop, ts + period - 0.0005, to, Ease::Hold);
		}
		break;
	}
	case LoopPreset::Swing3D: {
		const double r = l.Get(Prop::RotY), a = amt > 0 ? amt : 20.0;
		cycle(Prop::RotY, {r, r + a, r, r - a});
		break;
	}
	case LoopPreset::Float3D: {
		const double r = l.Get(Prop::RotX), a = amt > 0 ? amt : 10.0, z = l.Get(Prop::Z);
		cycle(Prop::RotX, {r, r + a, r, r - a});
		cycle(Prop::Z, {z, z + a * 8.0, z, z - a * 4.0});
		break;
	}
	case LoopPreset::Turn3D: {
		const double r = l.Get(Prop::RotY);
		AddGen(l, Prop::RotY, d.inEnd, r, Ease::Linear);
		AddGen(l, Prop::RotY, d.outStart, r + 360.0 * n * (amt < 0 ? -1.0 : 1.0), Ease::Linear);
		break;
	}
	case LoopPreset::Breathe: {
		const double k = 1.0 + (amt > 0 ? amt : 4.0) / 100.0, o = l.Get(Prop::Opacity);
		cycle(Prop::ScaleX, {l.Get(Prop::ScaleX), l.Get(Prop::ScaleX) * k});
		cycle(Prop::ScaleY, {l.Get(Prop::ScaleY), l.Get(Prop::ScaleY) * k});
		cycle(Prop::Opacity, {o, o * 0.85});
		break;
	}
	case LoopPreset::Shake: {
		const double x = l.Get(Prop::X), a = amt > 0 ? amt : 6.0;
		cycle(Prop::X, {x, x + a, x - a, x + a * 0.5, x - a * 0.5, x});
		break;
	}
	}
}

} // namespace

void Regenerate(Doc &d, Layer &l)
{
	for (Track &t : l.tracks)
		t.keys.erase(std::remove_if(t.keys.begin(), t.keys.end(), [](const Keyframe &k) { return k.gen; }), t.keys.end());
	/* a property with keys of its own: the simple animation leaves it alone (the keys are the animation) */
	std::array<bool, kProps> own{};
	for (int i = 0; i < kProps; i++)
		own[i] = HasOwnKeys(l, (Prop)i);
	Layer gen = l;
	gen.tracks.clear();
	GenPhase(d, gen, l.in, false);
	GenPhase(d, gen, l.out, true);
	GenLoop(d, gen);
	for (const Track &t : gen.tracks) {
		if (own[(int)t.prop])
			continue;
		Track &dst = l.TrackOf(t.prop);
		for (const Keyframe &k : t.keys)
			AddGen(l, t.prop, k.t, k.v, k.ease);
		(void)dst;
	}
	l.tracks.erase(std::remove_if(l.tracks.begin(), l.tracks.end(), [](const Track &t) { return t.keys.empty(); }), l.tracks.end());
	if ((Preset)l.in.preset == Preset::TypeWords || (Preset)l.out.preset == Preset::TypeWords)
		l.revealWords = true;
	else if ((Preset)l.in.preset == Preset::TypeLetters || (Preset)l.out.preset == Preset::TypeLetters)
		l.revealWords = false;
}

void RegenerateAll(Doc &d)
{
	for (Layer &l : d.layers)
		Regenerate(d, l);
}

void SetKey(Layer &l, Prop p, double t, double v, Ease e)
{
	Track &tr = l.TrackOf(p);
	t = std::max(0.0, t);
	for (Keyframe &k : tr.keys)
		if (std::fabs(k.t - t) < 0.001) {
			k.v = v;
			k.gen = false;
			return;
		}
	/* the first own key: the generated ones of this property go (the keys are the animation now) */
	if (!HasOwnKeys(l, p))
		tr.keys.clear();
	Keyframe k;
	k.t = t;
	k.v = v;
	k.ease = e;
	auto it = std::upper_bound(tr.keys.begin(), tr.keys.end(), t, [](double x, const Keyframe &key) { return x < key.t; });
	tr.keys.insert(it, k);
}

bool RemoveKey(Layer &l, Prop p, double t)
{
	Track *tr = l.FindTrack(p);
	if (!tr)
		return false;
	for (auto it = tr->keys.begin(); it != tr->keys.end(); ++it)
		if (std::fabs(it->t - t) < 0.001) {
			tr->keys.erase(it);
			return true;
		}
	return false;
}

bool EditValue(Doc &d, Layer &l, Prop p, double t, double v)
{
	if (HasOwnKeys(l, p)) {
		SetKey(l, p, t, v);
		return true;
	}
	l.Set(p, v);
	Regenerate(d, l);
	return false;
}

double Duration(const Doc &d)
{
	double e = d.end;
	for (const Layer &l : d.layers)
		for (const Track &t : l.tracks)
			if (!t.keys.empty())
				e = std::max(e, t.keys.back().t);
	return e;
}

/* ---- geometry ---- */

Affine Affine::operator*(const Affine &o) const
{
	Affine r;
	r.a = a * o.a + c * o.b;
	r.b = b * o.a + d * o.b;
	r.c = a * o.c + c * o.d;
	r.d = b * o.c + d * o.d;
	r.e = a * o.e + c * o.f + e;
	r.f = b * o.e + d * o.f + f;
	return r;
}

Affine Affine::Inverse() const
{
	const double det = a * d - b * c;
	Affine r;
	if (std::fabs(det) < 1e-12) {
		r.a = r.d = 0.0;
		return r;
	}
	r.a = d / det;
	r.b = -b / det;
	r.c = -c / det;
	r.d = a / det;
	r.e = -(r.a * e + r.c * f);
	r.f = -(r.b * e + r.d * f);
	return r;
}

Affine LocalMatrix(const std::array<double, kProps> &v)
{
	const double rad = v[(int)Prop::Rotation] * kPi / 180.0;
	const double cs = std::cos(rad), sn = std::sin(rad);
	const double sx = v[(int)Prop::ScaleX] / 100.0, sy = v[(int)Prop::ScaleY] / 100.0;
	const double ax = v[(int)Prop::AnchorX] / 100.0 * v[(int)Prop::W], ay = v[(int)Prop::AnchorY] / 100.0 * v[(int)Prop::H];
	/* T(X,Y) R S T(-ax,-ay) */
	Affine m;
	m.a = cs * sx;
	m.b = sn * sx;
	m.c = -sn * sy;
	m.d = cs * sy;
	m.e = v[(int)Prop::X] - (m.a * ax + m.c * ay);
	m.f = v[(int)Prop::Y] - (m.b * ax + m.d * ay);
	return m;
}

Affine CanvasMatrix(const Doc &d, int index, double t, const std::map<std::string, std::pair<double, double>> *sizes)
{
	Affine m;
	int guard = 0;
	for (int i = index; i >= 0 && i < (int)d.layers.size() && guard < 64; guard++) {
		const Layer &l = d.layers[i];
		std::array<double, kProps> v = Values(l, t);
		if (sizes) {
			auto it = sizes->find(l.id);
			if (it != sizes->end()) {
				v[(int)Prop::W] = it->second.first;
				v[(int)Prop::H] = it->second.second;
			}
		}
		m = LocalMatrix(v) * m;
		i = l.parent.empty() ? -1 : d.Find(l.parent);
	}
	return m;
}

/* ---- 3D ---- */

bool Homography::Map(double x, double y, double &ox, double &oy) const
{
	const double w = m[6] * x + m[7] * y + m[8];
	if (w <= 1e-6)
		return false;
	ox = (m[0] * x + m[1] * y + m[2]) / w;
	oy = (m[3] * x + m[4] * y + m[5]) / w;
	return true;
}

Homography Homography::operator*(const Homography &o) const
{
	Homography r;
	for (int i = 0; i < 3; i++)
		for (int j = 0; j < 3; j++)
			r.m[i * 3 + j] = m[i * 3] * o.m[j] + m[i * 3 + 1] * o.m[3 + j] + m[i * 3 + 2] * o.m[6 + j];
	return r;
}

Homography Homography::Inverse() const
{
	const double *a = m;
	const double c0 = a[4] * a[8] - a[5] * a[7], c1 = a[5] * a[6] - a[3] * a[8], c2 = a[3] * a[7] - a[4] * a[6];
	const double det = a[0] * c0 + a[1] * c1 + a[2] * c2;
	Homography r;
	if (std::fabs(det) < 1e-18) {
		for (double &x : r.m)
			x = 0.0;
		return r;
	}
	const double k = 1.0 / det;
	r.m[0] = c0 * k;
	r.m[1] = (a[2] * a[7] - a[1] * a[8]) * k;
	r.m[2] = (a[1] * a[5] - a[2] * a[4]) * k;
	r.m[3] = c1 * k;
	r.m[4] = (a[0] * a[8] - a[2] * a[6]) * k;
	r.m[5] = (a[2] * a[3] - a[0] * a[5]) * k;
	r.m[6] = c2 * k;
	r.m[7] = (a[1] * a[6] - a[0] * a[7]) * k;
	r.m[8] = (a[0] * a[4] - a[1] * a[3]) * k;
	/* (an exact inverse: for a point in front of the viewer its w comes out positive by itself) */
	return r;
}

Homography Homography::From(const Affine &a)
{
	Homography h;
	h.m[0] = a.a;
	h.m[1] = a.c;
	h.m[2] = a.e;
	h.m[3] = a.b;
	h.m[4] = a.d;
	h.m[5] = a.f;
	h.m[6] = h.m[7] = 0.0;
	h.m[8] = 1.0;
	return h;
}

bool Has3D(const std::array<double, kProps> &v)
{
	return std::fabs(v[(int)Prop::RotX]) > 1e-6 || std::fabs(v[(int)Prop::RotY]) > 1e-6 || std::fabs(v[(int)Prop::Z]) > 1e-6;
}

Homography LocalHomography(const std::array<double, kProps> &v, const Affine &M, double ccx, double ccy, double persp)
{
	/* the box point (x, y, 1) -> a point of the parent in 3D: rows of (x, y, 1) */
	const double sx = v[(int)Prop::ScaleX] / 100.0, sy = v[(int)Prop::ScaleY] / 100.0;
	const double ax = v[(int)Prop::AnchorX] / 100.0 * v[(int)Prop::W], ay = v[(int)Prop::AnchorY] / 100.0 * v[(int)Prop::H];
	const double rz = v[(int)Prop::Rotation] * kPi / 180.0, ry = v[(int)Prop::RotY] * kPi / 180.0, rx = v[(int)Prop::RotX] * kPi / 180.0;
	const double cz = std::cos(rz), sz = std::sin(rz), cy = std::cos(ry), sny = std::sin(ry), cx = std::cos(rx), snx = std::sin(rx);
	struct Row {
		double a, b, c;
		Row operator*(double k) const { return {a * k, b * k, c * k}; }
		Row operator+(const Row &o) const { return {a + o.a, b + o.b, c + o.c}; }
		Row operator-(const Row &o) const { return {a - o.a, b - o.b, c - o.c}; }
	};
	const Row px{sx, 0.0, -sx * ax}, py{0.0, sy, -sy * ay};
	/* Z (the 2D rotation), then Y (turn), then X (tilt) */
	const Row r1x = px * cz - py * sz, r1y = px * sz + py * cz;
	const Row r2x = r1x * cy, r2z = r1x * (-sny), r2y = r1y;
	const Row r3y = r2y * cx - r2z * snx, r3z = r2y * snx + r2z * cx, r3x = r2x;
	const Row qx = r3x + Row{0, 0, v[(int)Prop::X]}, qy = r3y + Row{0, 0, v[(int)Prop::Y]}, qz = r3z + Row{0, 0, v[(int)Prop::Z]};
	/* the parent -> the canvas (affine), depth in canvas units, then perspective around the canvas centre */
	const double km = std::sqrt(std::fabs(M.a * M.d - M.b * M.c));
	const Row cxr = qx * M.a + qy * M.c + Row{0, 0, M.e}, cyr = qx * M.b + qy * M.d + Row{0, 0, M.f}, czr = qz * km;
	Homography h;
	const double f = persp > 1.0 ? persp : 1e12;
	const Row hx = cxr + czr * (ccx / f), hy = cyr + czr * (ccy / f), hw = Row{0, 0, 1} + czr * (1.0 / f);
	const Row rows[3] = {hx, hy, hw};
	for (int i = 0; i < 3; i++) {
		h.m[i * 3] = rows[i].a;
		h.m[i * 3 + 1] = rows[i].b;
		h.m[i * 3 + 2] = rows[i].c;
	}
	return h;
}

Homography CanvasHomography(const Doc &d, int index, double t, const std::map<std::string, std::pair<double, double>> *sizes)
{
	if (index < 0 || index >= (int)d.layers.size())
		return Homography();
	const Layer &l = d.layers[index];
	std::array<double, kProps> v = Values(l, t);
	if (sizes) {
		auto it = sizes->find(l.id);
		if (it != sizes->end()) {
			v[(int)Prop::W] = it->second.first;
			v[(int)Prop::H] = it->second.second;
		}
	}
	const int pi = l.parent.empty() ? -1 : d.Find(l.parent);
	if (pi < 0 || pi == index)
		return LocalHomography(v, Affine(), d.w / 2.0, d.h / 2.0, d.persp);
	/* as drawn: the layer into its group's flat picture, that picture through the group's own map
	 * (the group's box -> the canvas, its groups included) */
	const Affine flat = CanvasMatrix(d, pi, t, sizes);
	const Homography inGroup = LocalHomography(v, flat, d.w / 2.0, d.h / 2.0, d.persp);
	static thread_local int depth = 0;
	if (depth > 32)
		return inGroup;
	depth++;
	const Homography group = CanvasHomography(d, pi, t, sizes);
	depth--;
	return group * Homography::From(flat).Inverse() * inGroup;
}

std::vector<int> DrawOrder(const Doc &d)
{
	std::vector<int> out;
	std::vector<bool> used(d.layers.size(), false);
	std::function<void(const std::string &, int)> add = [&](const std::string &parent, int depth) {
		if (depth > 32)
			return;
		for (size_t i = 0; i < d.layers.size(); i++) {
			if (used[i] || d.layers[i].parent != parent)
				continue;
			used[i] = true;
			out.push_back((int)i);
			if (d.layers[i].type == LayerType::Group)
				add(d.layers[i].id, depth + 1);
		}
	};
	add("", 0);
	for (size_t i = 0; i < d.layers.size(); i++) /* a loop of parents: drawn on the canvas */
		if (!used[i])
			out.push_back((int)i);
	return out;
}

int Depth(const Doc &d, int index)
{
	int n = 0;
	for (std::string p = index >= 0 && index < (int)d.layers.size() ? d.layers[index].parent : std::string(); !p.empty() && n < 32; n++) {
		const int g = d.Find(p);
		if (g < 0)
			break;
		p = d.layers[g].parent;
	}
	return n;
}

bool IsInside(const Doc &d, int index, const std::string &groupId)
{
	int n = 0;
	for (std::string p = index >= 0 && index < (int)d.layers.size() ? d.layers[index].parent : std::string(); !p.empty() && n < 32; n++) {
		if (p == groupId)
			return true;
		const int g = d.Find(p);
		if (g < 0)
			break;
		p = d.layers[g].parent;
	}
	return false;
}

/* ---- player ---- */

void Player::Start(const Doc &d)
{
	phase = Phase::In;
	t = 0.0;
	holdT = 0.0;
	if (d.inEnd <= 1e-9) {
		phase = Phase::Hold;
		t = d.inEnd;
		events |= Appeared;
	}
}

void Player::Leave(const Doc &d)
{
	if (phase == Phase::Hidden || phase == Phase::Out)
		return;
	phase = Phase::Out;
	t = d.outStart;
	if (d.end - d.outStart <= 1e-9) {
		phase = Phase::Hidden;
		events |= Gone;
	}
}

void Player::Stop()
{
	if (phase != Phase::Hidden)
		events |= Gone;
	phase = Phase::Hidden;
}

void Player::Advance(const Doc &d, double dt)
{
	switch (phase) {
	case Phase::Hidden:
		return;
	case Phase::In:
		t += dt;
		if (t >= d.inEnd - 1e-6) {
			phase = Phase::Hold;
			t = d.inEnd;
			holdT = 0.0;
			events |= Appeared;
		}
		return;
	case Phase::Hold: {
		const double len = d.outStart - d.inEnd;
		if (d.loopHold && len > 1e-6) {
			holdT += dt;
			t = d.inEnd + std::fmod(holdT, len);
		} else {
			t = d.inEnd;
		}
		return;
	}
	case Phase::Out:
		t += dt;
		if (t >= d.end - 1e-6) {
			phase = Phase::Hidden;
			t = d.end;
			events |= Gone;
		}
		return;
	}
}

double Player::OutLeft(const Doc &d) const
{
	switch (phase) {
	case Phase::Hidden:
		return 0.0;
	case Phase::Out:
		return std::max(0.0, d.end - t);
	default:
		return std::max(0.0, d.end - d.outStart);
	}
}

/* ---- data ---- */

bool ParseCsv(const std::string &textIn, DataRows &out)
{
	std::string text = textIn;
	if (text.size() >= 3 && (uint8_t)text[0] == 0xEF && (uint8_t)text[1] == 0xBB && (uint8_t)text[2] == 0xBF)
		text.erase(0, 3);
	/* separator: the one the first line has most of (outside quotes) */
	char sep = ',';
	{
		int counts[3] = {};
		const char seps[3] = {',', ';', '\t'};
		bool q = false;
		for (char c : text) {
			if (c == '"')
				q = !q;
			if (!q && (c == '\n' || c == '\r'))
				break;
			for (int i = 0; i < 3; i++)
				if (!q && c == seps[i])
					counts[i]++;
		}
		int best = 0;
		for (int i = 1; i < 3; i++)
			if (counts[i] > counts[best])
				best = i;
		sep = seps[best];
	}
	std::vector<std::vector<std::string>> rows;
	std::vector<std::string> row;
	std::string cell;
	bool quoted = false, any = false;
	for (size_t i = 0; i < text.size(); i++) {
		const char c = text[i];
		if (quoted) {
			if (c == '"') {
				if (i + 1 < text.size() && text[i + 1] == '"') {
					cell.push_back('"');
					i++;
				} else {
					quoted = false;
				}
			} else {
				cell.push_back(c);
			}
			continue;
		}
		if (c == '"') {
			quoted = true;
			any = true;
		} else if (c == sep) {
			row.push_back(cell);
			cell.clear();
			any = true;
		} else if (c == '\r' || c == '\n') {
			if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n')
				i++;
			if (any || !cell.empty()) {
				row.push_back(cell);
				rows.push_back(row);
			}
			row.clear();
			cell.clear();
			any = false;
		} else {
			cell.push_back(c);
			any = true;
		}
	}
	if (any || !cell.empty()) {
		row.push_back(cell);
		rows.push_back(row);
	}
	if (rows.empty())
		return false;
	out.columns = rows.front();
	for (std::string &c : out.columns) { /* trim the names */
		while (!c.empty() && (c.back() == ' ' || c.back() == '\t'))
			c.pop_back();
		while (!c.empty() && (c.front() == ' ' || c.front() == '\t'))
			c.erase(0, 1);
	}
	out.rows.assign(rows.begin() + 1, rows.end());
	for (auto &r : out.rows)
		r.resize(out.columns.size());
	return true;
}

std::string Lower(const std::string &s)
{
	/* UTF-8: ASCII, Cyrillic А-Я (U+0410..042F) -> +0x20, Ѐ-Џ (U+0400..040F) -> +0x50, the extended
	 * Cyrillic pairs (U+0460..04FF: even = capital) -> +1 (Kazakh Ә Ғ Қ Ң Ө Ұ Ү Һ), І (U+0406) by the first rule */
	std::string out;
	out.reserve(s.size());
	for (size_t i = 0; i < s.size();) {
		const uint8_t c = (uint8_t)s[i];
		if (c < 0x80) {
			out.push_back((char)std::tolower(c));
			i++;
			continue;
		}
		if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
			uint32_t cp = ((c & 0x1F) << 6) | ((uint8_t)s[i + 1] & 0x3F);
			if (cp >= 0x410 && cp <= 0x42F)
				cp += 0x20;
			else if (cp >= 0x400 && cp <= 0x40F)
				cp += 0x50;
			else if (cp >= 0x460 && cp <= 0x4FF && cp % 2 == 0 && cp != 0x4C0)
				cp += 1;
			out.push_back((char)(0xC0 | (cp >> 6)));
			out.push_back((char)(0x80 | (cp & 0x3F)));
			i += 2;
			continue;
		}
		out.push_back((char)c);
		i++;
	}
	return out;
}

std::map<std::string, std::string> RowValues(const DataRows &rows, int row)
{
	std::map<std::string, std::string> out;
	if (row < 0 || row >= (int)rows.rows.size())
		return out;
	const auto &r = rows.rows[row];
	for (size_t i = 0; i < rows.columns.size() && i < r.size(); i++)
		out[Lower(rows.columns[i])] = r[i];
	return out;
}

/* ---- templates ---- */

Layer NewLayer(const Doc &d, LayerType type)
{
	Layer l;
	l.v = DefaultValues();
	l.type = type;
	static const char *ids[kLayerTypes] = {"text", "rect", "ellipse", "line", "picture", "logo", "timer", "group"};
	l.id = d.NewId(ids[(int)type]);
	int n = 1;
	for (const Layer &x : d.layers)
		n += x.type == type ? 1 : 0;
	l.name = std::string(LayerTypeName(type)) + " " + std::to_string(n);
	double w = 400, h = 200;
	switch (type) {
	case LayerType::Text:
		w = 900;
		h = 90;
		l.text = "Text";
		l.size = 60;
		l.fill = 0xFFFFFFFF;
		break;
	case LayerType::Timer:
		w = 400;
		h = 110;
		l.text = "{timer}";
		l.size = 80;
		l.bold = true;
		l.align = 1;
		l.wrap = false;
		l.fill = 0xFFFFFFFF;
		break;
	case LayerType::Rect:
		l.fill = 0xE0201A16;
		break;
	case LayerType::Ellipse:
		w = h = 240;
		l.fill = 0xFF2B31E0;
		break;
	case LayerType::Line:
		w = 600;
		h = 6;
		l.fill = 0xFFFFFFFF;
		break;
	case LayerType::Image:
	case LayerType::Logo:
		w = type == LayerType::Logo ? 240 : 640;
		h = type == LayerType::Logo ? 240 : 360;
		l.fit = 1;
		break;
	case LayerType::Group:
		w = 600;
		h = 300;
		break;
	}
	l.Set(Prop::W, w);
	l.Set(Prop::H, h);
	l.Set(Prop::AnchorX, 50);
	l.Set(Prop::AnchorY, 50);
	l.Set(Prop::X, d.w / 2.0);
	l.Set(Prop::Y, d.h / 2.0);
	if (type == LayerType::Logo) { /* a logo: the top right corner, inside the safe area */
		l.Set(Prop::X, d.w * 0.95 - w / 2);
		l.Set(Prop::Y, d.h * 0.05 + h / 2);
	}
	l.in.preset = (int)Preset::Fade;
	l.in.dur = 0.5;
	l.out.preset = (int)Preset::Fade;
	l.out.dur = 0.5;
	l.out.ease = SimpleEase::EaseIn;
	l.loop.dur = 1.0;
	l.loop.ease = SimpleEase::EaseInOut;
	return l;
}

Doc NewDoc(uint32_t cw, uint32_t ch)
{
	Doc d;
	d.w = (int)(cw ? cw : 1920);
	d.h = (int)(ch ? ch : 1080);
	Layer t = NewLayer(d, LayerType::Text);
	t.field = "Заголовок";
	d.layers.push_back(t);
	RegenerateAll(d);
	return d;
}

namespace {

uint32_t I(obs_data_t *s, const char *k)
{
	return (uint32_t)obs_data_get_int(s, k);
}

} // namespace

Doc FromLegacy(obs_data_t *s, uint32_t cwIn, uint32_t chIn)
{
	Doc d;
	d.w = (int)(cwIn ? cwIn : 1920);
	d.h = (int)(chIn ? chIn : 1080);
	const double cw = d.w, ch = d.h;
	const double scale = std::min(cw, ch) / 1080.0;
	auto getI = [s](const char *k, long long def) { return obs_data_has_user_value(s, k) || obs_data_has_default_value(s, k) ? obs_data_get_int(s, k) : def; };
	auto getB = [s](const char *k, bool def) { return obs_data_has_user_value(s, k) || obs_data_has_default_value(s, k) ? obs_data_get_bool(s, k) : def; };
	const std::string tpl = obs_data_get_string(s, "template");
	d.tpl = tpl;
	const std::string font = obs_data_has_user_value(s, "font_face") || obs_data_has_default_value(s, "font_face") ? obs_data_get_string(s, "font_face") : "Segoe UI";
	/* obs-text (GDI+) took the size as the cell height: the same letters in DirectWrite are this much smaller */
	const bool gdi = obs_initialized() && std::string(TitleTextModule()) == "text_gdiplus_v3";
	const double emT = gdi ? textraster::EmPerCell(font, getB("title_bold", true)) : 1.0;
	const double emS = gdi ? textraster::EmPerCell(font, getB("sub_bold", false)) : 1.0;
	const double titleSize = (double)getI("title_size", 54) * scale * emT, subSize = (double)getI("sub_size", 34) * scale * emS;
	const int align = std::clamp((int)getI("align", 0), 0, 2);
	const int position = std::clamp((int)getI("position", 0), 0, 6);
	const bool box = getB("box", true), fullWidth = getB("full_width", false), accent = box && getB("accent", true);
	const double pad = box ? (double)getI("box_padding", 22) * scale : 0.0;
	const double accentW = accent ? std::max(3.0, 8.0 * scale) : 0.0;
	const double safe = std::clamp((int)getI("safe", 5), 0, 25) / 100.0;
	const std::string raw[2] = {obs_data_get_string(s, "title"), obs_data_get_string(s, "subtitle")};
	const bool lineOn[2] = {!raw[0].empty(), !raw[1].empty()};
	const double size[2] = {titleSize, subSize};
	/* text sizes as Segoe UI draws them: line height 1.33 em, an average letter 0.55 em (the box's
	 * width follows the real text on air: fitIds) */
	double lw[2] = {}, lh[2] = {};
	for (int i = 0; i < 2; i++) {
		if (!lineOn[i])
			continue;
		size_t letters = 0, lines = 1, longest = 0, cur = 0;
		for (size_t k = 0; k < raw[i].size(); k++) {
			const uint8_t c = (uint8_t)raw[i][k];
			if (c == '\n') {
				lines++;
				longest = std::max(longest, cur);
				cur = 0;
			} else if ((c & 0xC0) != 0x80) {
				cur++, letters++;
			}
		}
		longest = std::max(longest, cur);
		if (raw[i].find("{timer}") != std::string::npos || raw[i].find("{clock}") != std::string::npos)
			longest = std::max<size_t>(longest, 8);
		lw[i] = std::max(1.0, (double)longest * size[i] * 0.56);
		lh[i] = size[i] * 1.36 * (double)lines;
		/* the real size of the text where it can be measured (DirectWrite, as the designer draws it) */
		std::string probe = raw[i];
		for (const char *tok : {"{timer}", "{clock}"})
			for (size_t p = probe.find(tok); p != std::string::npos; p = probe.find(tok))
				probe.replace(p, std::strlen(tok), "00:00:00");
		textraster::Style ts;
		ts.font = font;
		ts.size = size[i];
		ts.bold = i == 0 ? getB("title_bold", true) : getB("sub_bold", false);
		ts.wrap = ts.shrink = false;
		textraster::Result tr;
		if (textraster::Rasterize(probe, ts, 8000.0, size[i] * 4.0 * (double)lines, tr) && tr.textH > 0.0f) {
			lw[i] = std::max(1.0, (double)tr.textW);
			lh[i] = std::ceil((double)tr.textH);
		}
	}
	const double gap = lineOn[0] && lineOn[1] ? titleSize * 0.08 : 0.0;
	const double contentW = std::max(lw[0], lw[1]);
	const double contentH = lh[0] + lh[1] + gap;
	double boxW = (double)getI("box_width", 0) > 0 ? std::max((double)getI("box_width", 0) * scale, contentW + 2 * pad + accentW)
						       : contentW + 2 * pad + accentW;
	const double boxH = contentH + 2 * pad;
	if (fullWidth)
		boxW = cw;
	const int col = position == 3 ? 1 : position % 3 == 0 ? 0 : position % 3 == 1 ? 1 : 2;
	const int row = position <= 2 ? 2 : position == 3 ? 1 : 0;
	const bool multi = lineOn[0] && lineOn[1];
	/* the box follows the text's width when that keeps the layout: left-aligned text, or one line */
	const bool fit = !fullWidth && getI("box_width", 0) <= 0 && (align == 0 || !multi);
	const bool hasTimer = raw[0].find("{timer}") != std::string::npos || raw[1].find("{timer}") != std::string::npos ||
			      raw[0].find("{clock}") != std::string::npos || raw[1].find("{clock}") != std::string::npos;
	const bool lower = tpl.rfind("lower_", 0) == 0;
	const std::string fieldNames[2] = {lower ? "Имя" : "Заголовок", lower ? "Должность" : "Подзаголовок"};

	/* the group: the whole title, placed like the legacy one (nine anchors, offsets) */
	Layer g = NewLayer(d, LayerType::Group);
	g.id = "title";
	g.name = "Title";
	g.Set(Prop::W, boxW);
	g.Set(Prop::H, boxH);
	g.Set(Prop::AnchorX, fullWidth ? 0.0 : col * 50.0);
	g.Set(Prop::AnchorY, row * 50.0);
	g.Set(Prop::X, fullWidth ? 0.0 : col == 0 ? cw * safe : col == 1 ? cw / 2 : cw - cw * safe);
	g.Set(Prop::Y, row == 0 ? ch * safe : row == 1 ? ch / 2 : ch - ch * safe);
	g.Set(Prop::X, g.Get(Prop::X) + (double)getI("offset_x", 0) * scale);
	g.Set(Prop::Y, g.Get(Prop::Y) + (double)getI("offset_y", 0) * scale);
	g.in = SimpleAnim();
	g.out = SimpleAnim();
	const int anim[2] = {std::clamp((int)getI("anim_in", 2), 0, 3), std::clamp((int)getI("anim_out", 2), 0, 3)};
	const double ms = std::clamp((double)getI("anim_ms", 500), 40.0, 10000.0) / 1000.0;
	for (int k = 0; k < 2; k++) {
		SimpleAnim &a = k == 0 ? g.in : g.out;
		a.dur = ms;
		a.ease = SimpleEase::EaseOut;
		switch (anim[k]) {
		case 1:
			a.preset = (int)Preset::Fade;
			a.ease = SimpleEase::Linear;
			break;
		case 2: /* slide: as the legacy one - towards the nearest side */
			if (fullWidth || position == 1 || position == 3)
				a.preset = (int)Preset::SlideBottom;
			else if (position == 5)
				a.preset = (int)Preset::SlideTop;
			else if (position == 2 || position == 6)
				a.preset = (int)Preset::SlideRight;
			else
				a.preset = (int)Preset::SlideLeft;
			break;
		case 3:
			a.preset = (int)Preset::WipeLeft;
			break;
		default:
			a.preset = (int)Preset::None;
		}
		/* the legacy curve: ease out (cubic) both ways - the out animation ran the same curve backwards */
		if (k == 1 && anim[k] != 1)
			a.ease = SimpleEase::EaseIn;
	}
	d.inEnd = anim[0] ? ms : 0.0;
	d.outStart = d.inEnd + 2.0;
	d.end = d.outStart + (anim[1] ? ms : 0.0);
	d.textFadeMs = (int)getI("text_fade_ms", 300);
	std::vector<Layer> layers;
	std::vector<std::string> textIds;

	if (box) {
		Layer r = NewLayer(d, LayerType::Rect);
		r.id = "box";
		r.name = "Box";
		r.parent = g.id;
		r.Set(Prop::AnchorX, 0);
		r.Set(Prop::AnchorY, 0);
		r.Set(Prop::X, 0);
		r.Set(Prop::Y, 0);
		r.Set(Prop::W, boxW);
		r.Set(Prop::H, boxH);
		r.fill = I(s, "box_color");
		r.radius = fullWidth ? 0.0 : (double)getI("box_radius", 6) * scale;
		if (getB("box_gradient", false)) {
			r.grad.on = true;
			const TitleGradient tg = ReadTitleGradient(s); /* the shared gradient (gradient.hpp), older titles too */
			r.grad.type = (int)tg.type;
			r.grad.angle = tg.angle;
			r.grad.cx = tg.cx;
			r.grad.cy = tg.cy;
			r.grad.scale = tg.scale;
			for (const GradientStop &gs : tg.stops)
				r.grad.stops.push_back({gs.pos, gs.color});
		}
		r.in = r.out = SimpleAnim();
		layers.push_back(r);
		if (accent) {
			Layer a = NewLayer(d, LayerType::Rect);
			a.id = "accent";
			a.name = "Accent";
			a.parent = g.id;
			a.Set(Prop::AnchorX, 0);
			a.Set(Prop::AnchorY, 0);
			a.Set(Prop::X, 0);
			a.Set(Prop::Y, 0);
			a.Set(Prop::W, accentW);
			a.Set(Prop::H, boxH);
			a.fill = I(s, "accent_color");
			a.radius = std::min(r.radius, accentW / 2);
			a.in = a.out = SimpleAnim();
			layers.push_back(a);
		}
	}
	const double innerL = accentW + pad, innerR = boxW - pad;
	double ty = pad;
	for (int i = 0; i < 2; i++) {
		if (!lineOn[i])
			continue;
		const bool timer = raw[i].find("{timer}") != std::string::npos || raw[i].find("{clock}") != std::string::npos;
		Layer t = NewLayer(d, timer ? LayerType::Timer : LayerType::Text);
		t.id = i == 0 ? "title_text" : "subtitle_text";
		t.name = i == 0 ? "Title" : "Subtitle";
		t.parent = g.id;
		t.text = raw[i];
		t.field = timer ? std::string() : fieldNames[i];
		t.font = font;
		t.size = size[i];
		t.bold = i == 0 ? getB("title_bold", true) : getB("sub_bold", false);
		t.fill = I(s, i == 0 ? "title_color" : "sub_color");
		t.align = align;
		t.wrap = false;
		t.shrink = true;
		/* the text's box: the inner width of the box (fitted boxes: as wide as the canvas allows) */
		const double maxW = fit ? std::max(innerR - innerL, cw * (1.0 - 2 * safe) - 2 * pad - accentW) : innerR - innerL;
		t.Set(Prop::W, maxW);
		t.Set(Prop::H, lh[i]);
		t.Set(Prop::AnchorY, 0);
		t.Set(Prop::Y, ty);
		if (align == 0 || fit) {
			t.Set(Prop::AnchorX, 0);
			t.Set(Prop::X, innerL);
			if (fit && align != 0) /* one line in a fitted box: it sits at the left like the box */
				t.align = 0;
		} else if (align == 1) {
			t.Set(Prop::AnchorX, 50);
			t.Set(Prop::X, (innerL + innerR) / 2);
		} else {
			t.Set(Prop::AnchorX, 100);
			t.Set(Prop::X, innerR);
		}
		if (getB("outline", false)) {
			t.outline = true;
			t.outlineW = std::max(1.0, (double)getI("outline_size", 3) * scale);
			t.outlineColor = I(s, "outline_color");
		}
		if (getB("shadow", false)) {
			t.shadow = true;
			t.shadowColor = I(s, "shadow_color");
			t.shadowDist = std::max(1.0, (double)getI("shadow_dist", 4) * scale) * std::sqrt(2.0);
			t.shadowAngle = 45.0;
			t.shadowBlur = 0.0;
		}
		t.in = t.out = SimpleAnim();
		textIds.push_back(t.id);
		layers.push_back(t);
		ty += lh[i] + gap;
	}
	if (fit) {
		g.fitIds = textIds;
		g.fitPad = pad;
		g.fitExtra = accentW;
		for (Layer &l : layers)
			if (l.type == LayerType::Rect) {
				if (l.id == "box") {
					l.fitIds = textIds;
					l.fitPad = pad;
					l.fitExtra = accentW;
				}
			}
	}
	(void)hasTimer;
	d.layers.push_back(g);
	for (Layer &l : layers)
		d.layers.push_back(l);
	RegenerateAll(d);
	return d;
}

Doc BuiltinTemplate(const std::string &id, uint32_t cw, uint32_t ch)
{
	/* the legacy template's settings, then the same conversion as an old title */
	obs_data_t *s = obs_data_create();
	ApplyTitleTemplate(s, id);
	if (id == "clock") {
		obs_data_set_string(s, "title", "{clock}");
		obs_data_set_string(s, "subtitle", "");
	} else if (id == "countdown") {
		obs_data_set_string(s, "title", "{timer}");
		obs_data_set_string(s, "subtitle", "До начала");
	} else if (id == "live") {
		obs_data_set_string(s, "title", "LIVE");
		obs_data_set_string(s, "subtitle", "");
	} else if (id == "caption") {
		obs_data_set_string(s, "title", "Заголовок");
		obs_data_set_string(s, "subtitle", "Текст под заголовком");
	} else {
		obs_data_set_string(s, "title", "Имя Фамилия");
		obs_data_set_string(s, "subtitle", "Должность");
	}
	Doc d = FromLegacy(s, cw, ch);
	obs_data_release(s);
	d.tpl = id;
	return d;
}

/* ---- base64 ---- */

std::string Base64Encode(const std::vector<uint8_t> &in)
{
	static const char *tab = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve((in.size() + 2) / 3 * 4);
	size_t i = 0;
	for (; i + 2 < in.size(); i += 3) {
		const uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
		out.push_back(tab[(v >> 18) & 63]);
		out.push_back(tab[(v >> 12) & 63]);
		out.push_back(tab[(v >> 6) & 63]);
		out.push_back(tab[v & 63]);
	}
	if (i < in.size()) {
		uint32_t v = (uint32_t)in[i] << 16;
		if (i + 1 < in.size())
			v |= (uint32_t)in[i + 1] << 8;
		out.push_back(tab[(v >> 18) & 63]);
		out.push_back(tab[(v >> 12) & 63]);
		out.push_back(i + 1 < in.size() ? tab[(v >> 6) & 63] : '=');
		out.push_back('=');
	}
	return out;
}

std::vector<uint8_t> Base64Decode(const std::string &text)
{
	auto val = [](char c) -> int {
		if (c >= 'A' && c <= 'Z')
			return c - 'A';
		if (c >= 'a' && c <= 'z')
			return c - 'a' + 26;
		if (c >= '0' && c <= '9')
			return c - '0' + 52;
		if (c == '+' || c == '-')
			return 62;
		if (c == '/' || c == '_')
			return 63;
		return -1;
	};
	std::vector<uint8_t> out;
	out.reserve(text.size() * 3 / 4);
	uint32_t acc = 0;
	int bits = 0;
	for (char c : text) {
		const int v = val(c);
		if (v < 0)
			continue;
		acc = (acc << 6) | (uint32_t)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out.push_back((uint8_t)((acc >> bits) & 0xFF));
		}
	}
	return out;
}

} // namespace title
} // namespace myobs
