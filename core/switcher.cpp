#include "switcher.hpp"
#include "blank.hpp"
#include "colorsource.hpp"
#include "marker.hpp"
#include "clipcontrol.hpp"
#include "colorgrade.hpp"
#include "keyer.hpp"
#include "face.hpp"
#include "titles.hpp"

#include <util/platform.h>

#include <algorithm>
#include <cmath>

namespace myobs {

Switcher::Switcher()
{
	RegisterLayerSource();
	RegisterBlankSource(); /* «Пустой»: a canvas of its own for layers (blank.hpp) */
	RegisterColorSource(); /* «Цвет»: a solid colour or a gradient (colorsource.hpp) */
	marker::RegisterSource(); /* the crash test's marker input: id + frame number in picture and sound (marker.hpp) */
	RegisterGradeFilter();
	RegisterKeyFilter();
	RegisterFaceFilter(); /* «Лицо»: beauty and masks following the faces (face.hpp) */
	mix_ = std::make_unique<ProgramMix>();
	bus_ = std::make_unique<AudioBus>();
	stingerSound_ = std::make_unique<StingerSound>();
	if (stingerSound_->Source()) /* only Мастер-стрим, sounds whenever a stinger plays (not AFV) */
		bus_->Add(stingerSound_->Source(), 0x1, false);
	previewView_ = CreatePreviewView();
	obs_add_tick_callback(TickCallback, this);
}

Switcher::~Switcher()
{
	obs_remove_tick_callback(TickCallback, this);
	PreviewViewSet(previewView_, nullptr, {});
	obs_source_release(previewView_);
	previewView_ = nullptr;
	bus_.reset();
	mix_.reset();
	stingerSound_.reset();
	for (auto &slots : layers_) /* the scenes hold their items; our own references go */
		for (LayerSlot &s : slots)
			obs_source_release(s.src);
	layers_.clear();
	for (size_t i = 0; i < base_.size(); i++) /* our opacity filters leave the input sources */
		if (base_[i].opacity) {
			obs_source_filter_remove(sources_[i], base_[i].opacity);
			obs_source_release(base_[i].opacity);
		}
	base_.clear();
	for (obs_scene_t *s : scenes_) {
		obs_source_dec_showing(obs_scene_get_source(s));
		obs_scene_release(s);
	}
}

// How an input's picture lies in the frame (its own settings "myobs_fit", input properties):
// "fit" - whole picture, bands where the format differs (default); "fill" - fills the frame, the rest
// cropped; "stretch" - fills the frame out of proportion.
// With a base transform (Switcher::SetBase) the fitted picture is moved / scaled / turned / cropped / mirrored
// on top: the item gets the exact size (STRETCH bounds of the visible part, mirrored by the scale's sign).
static void ApplyFitTo(obs_sceneitem_t *item, obs_source_t *source, const LayerSpec *base = nullptr)
{
	obs_video_info ovi = {};
	if (!item || !obs_get_video_info(&ovi))
		return;
	obs_data_t *s = obs_source_get_settings(source);
	const std::string fit = s ? obs_data_get_string(s, Switcher::kFitKey) : "";
	obs_data_release(s);
	obs_transform_info t = {};
	obs_sceneitem_get_info2(item, &t);
	const float W = (float)ovi.base_width, H = (float)ovi.base_height;
	const float sw = (float)obs_source_get_width(source), sh = (float)obs_source_get_height(source);
	if (base && !base->IsIdentityTransform() && sw > 0.0f && sh > 0.0f) {
		float kx = W / sw, ky = H / sh;
		if (fit == "fill")
			kx = ky = std::max(kx, ky);
		else if (fit != "stretch")
			kx = ky = std::min(kx, ky);
		const float ox = (W - sw * kx) / 2.0f, oy = (H - sh * ky) / 2.0f;
		const float cl = (float)std::max(0, base->cropL), ct = (float)std::max(0, base->cropT);
		const float cr = (float)std::max(0, base->cropR), cb = (float)std::max(0, base->cropB);
		/* the visible part (canvas px): the crop region, the picture, the frame (fill) */
		const float l = std::max({cl, ox, 0.0f}), r = std::min({W - cr, ox + sw * kx, W});
		const float tp = std::max({ct, oy, 0.0f}), bt = std::min({H - cb, oy + sh * ky, H});
		obs_sceneitem_set_visible(item, r - l >= 0.5f && bt - tp >= 0.5f);
		if (r - l < 0.5f || bt - tp < 0.5f)
			return;
		obs_sceneitem_crop crop = {(int)std::lround((l - ox) / kx), (int)std::lround((tp - oy) / ky),
					   (int)std::lround((ox + sw * kx - r) / kx), (int)std::lround((oy + sh * ky - bt) / ky)};
		crop.left = std::max(0, crop.left);
		crop.top = std::max(0, crop.top);
		crop.right = std::max(0, crop.right);
		crop.bottom = std::max(0, crop.bottom);
		obs_sceneitem_set_crop(item, &crop);
		const float fx = base->flipH ? -1.0f : 1.0f, fy = base->flipV ? -1.0f : 1.0f;
		const float ccx = cl + (W - cl - cr) / 2.0f, ccy = ct + (H - ct - cb) / 2.0f; /* the layer's centre point */
		const float dx = ((l + r) / 2.0f - ccx) * base->scaleX * fx, dy = ((tp + bt) / 2.0f - ccy) * base->scaleY * fy;
		const float a = base->rotation * 3.14159265358979f / 180.0f;
		const float cx = base->x < 0 ? W / 2.0f : base->x, cy = base->y < 0 ? H / 2.0f : base->y;
		t.pos.x = cx + dx * std::cos(a) - dy * std::sin(a);
		t.pos.y = cy + dx * std::sin(a) + dy * std::cos(a);
		t.rot = base->rotation;
		t.alignment = OBS_ALIGN_CENTER;
		t.bounds_type = OBS_BOUNDS_STRETCH;
		t.bounds_alignment = OBS_ALIGN_CENTER;
		t.bounds.x = std::max(1.0f, std::fabs(base->scaleX) * (r - l));
		t.bounds.y = std::max(1.0f, std::fabs(base->scaleY) * (bt - tp));
		t.scale.x = fx;
		t.scale.y = fy;
		t.crop_to_bounds = false;
		obs_sceneitem_set_info2(item, &t);
		obs_sceneitem_set_bounds_crop(item, false);
		return;
	}
	obs_sceneitem_set_visible(item, true);
	obs_sceneitem_crop none = {0, 0, 0, 0};
	obs_sceneitem_set_crop(item, &none);
	t.rot = 0.0f;
	t.scale.x = t.scale.y = 1.0f;
	t.alignment = OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
	t.bounds_type = fit == "fill" ? OBS_BOUNDS_SCALE_OUTER : fit == "stretch" ? OBS_BOUNDS_STRETCH : OBS_BOUNDS_SCALE_INNER;
	t.bounds_alignment = OBS_ALIGN_CENTER;
	t.bounds.x = (float)ovi.base_width;
	t.bounds.y = (float)ovi.base_height;
	t.pos.x = t.pos.y = 0;
	obs_sceneitem_set_info2(item, &t);
	obs_sceneitem_set_bounds_crop(item, fit == "fill"); /* nothing outside the frame (overlays too) */
}

void Switcher::ApplyFit(int index)
{
	obs_scene_t *scene = nullptr;
	obs_source_t *source = nullptr;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (index < 0 || index >= (int)scenes_.size())
			return;
		scene = scenes_[index];
		source = sources_[index];
	}
	struct Find {
		obs_source_t *source;
		obs_sceneitem_t *item;
	} f = {source, nullptr};
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
			auto *f = static_cast<Find *>(p);
			if (obs_sceneitem_get_source(it) == f->source) {
				f->item = it;
				return false;
			}
			return true;
		},
		&f);
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < (int)base_.size()) {
		base_[index].w = (uint32_t)obs_source_get_width(source);
		base_[index].h = (uint32_t)obs_source_get_height(source);
		ApplyFitTo(f.item, source, &base_[index].spec);
	} else {
		ApplyFitTo(f.item, source);
	}
}

obs_sceneitem_t *BaseItem(obs_scene_t *scene, obs_source_t *source)
{
	struct Find {
		obs_source_t *source;
		obs_sceneitem_t *item;
	} f = {source, nullptr};
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
			auto *f = static_cast<Find *>(p);
			if (obs_sceneitem_get_source(it) == f->source) {
				f->item = it;
				return false;
			}
			return true;
		},
		&f);
	return f.item;
}

/* mutex held */
void Switcher::ApplyBaseLocked(int index)
{
	if (index < 0 || index >= (int)base_.size())
		return;
	BaseState &b = base_[index];
	obs_source_t *src = sources_[index];
	b.w = (uint32_t)obs_source_get_width(src);
	b.h = (uint32_t)obs_source_get_height(src);
	ApplyFitTo(BaseItem(scenes_[index], src), src, &b.spec);
	const float op = std::clamp(b.spec.opacity, 0.0f, 1.0f);
	if (op < 0.999f && !b.opacity) {
		b.opacity = CreateBaseOpacityFilter();
		if (b.opacity)
			obs_source_filter_add(src, b.opacity);
	}
	if (b.opacity)
		BaseOpacitySet(b.opacity, op);
	if (op >= 0.999f && b.opacity) {
		obs_source_filter_remove(src, b.opacity);
		obs_source_release(b.opacity);
		b.opacity = nullptr;
	}
}

/* engine thread, mutex held: a transformed base follows its source's size (a camera that starts later) */
void Switcher::CheckBaseSizesLocked()
{
	for (int i = 0; i < (int)base_.size(); i++)
		if (!base_[i].spec.IsIdentityTransform() &&
		    (base_[i].w != obs_source_get_width(sources_[i]) || base_[i].h != obs_source_get_height(sources_[i])))
			ApplyBaseLocked(i);
}

bool Switcher::SetBase(int index, const LayerSpec &spec)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < 0 || index >= (int)base_.size())
		return false;
	LayerSpec s = spec;
	s.input = sources_[index];
	s.visible = true;
	s.opacity = std::clamp(s.opacity, 0.0f, 1.0f);
	s.level = IsBlank(sources_[index]) ? 0 : std::clamp(s.level, 0, kMaxLayers); /* a blank has no picture of its own */
	const bool reorder = base_[index].spec.level != s.level;
	base_[index].spec = s;
	ApplyBaseLocked(index);
	if (reorder)
		ReorderLayersLocked(index);
	return true;
}

LayerSpec Switcher::Base(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < 0 || index >= (int)base_.size())
		return LayerSpec();
	return base_[index].spec;
}

Switcher::TakeSpec Switcher::ResolveTake(TakeSpec own, TakeSpec input, TakeSpec global)
{
	TakeSpec r;
	const TakeSpec *levels[3] = {&own, &input, &global};
	for (const TakeSpec *l : levels)
		if (r.kind == TakeKind::Default && l->kind != TakeKind::Default) {
			r.kind = l->kind;
			r.ms = l->ms;
		}
	if (r.kind == TakeKind::Default)
		r.kind = TakeKind::Cut;
	if (r.ms == 0 && (r.kind == TakeKind::Fade || r.kind == TakeKind::Merge)) {
		/* the duration of the next level that has one, else the transition's usual length */
		for (const TakeSpec *l : levels)
			if (r.ms == 0 && l->ms)
				r.ms = l->ms;
		if (r.ms == 0)
			r.ms = r.kind == TakeKind::Merge ? 1000 : 500;
	}
	if (r.kind == TakeKind::Cut || r.kind == TakeKind::Stinger1 || r.kind == TakeKind::Stinger2)
		r.ms = 0;
	return r;
}

Switcher::TakeKind Switcher::TakeKindFromName(const std::string &n)
{
	if (n == "cut")
		return TakeKind::Cut;
	if (n == "fade")
		return TakeKind::Fade;
	if (n == "merge")
		return TakeKind::Merge;
	if (n == "stinger1" || n == "stinger 1")
		return TakeKind::Stinger1;
	if (n == "stinger2" || n == "stinger 2")
		return TakeKind::Stinger2;
	return TakeKind::Default;
}

const char *Switcher::TakeKindName(TakeKind k)
{
	switch (k) {
	case TakeKind::Cut:
		return "cut";
	case TakeKind::Fade:
		return "fade";
	case TakeKind::Merge:
		return "merge";
	case TakeKind::Stinger1:
		return "stinger1";
	case TakeKind::Stinger2:
		return "stinger2";
	default:
		return "default";
	}
}

void Switcher::SetDefaultTake(TakeSpec t)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (t.kind == TakeKind::Default)
		t.kind = TakeKind::Cut;
	defaultTake_ = t;
}

Switcher::TakeSpec Switcher::DefaultTake() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return defaultTake_;
}

Switcher::TakeSpec Switcher::InputTakeLocked(int index) const
{
	TakeSpec t;
	if (index < 0 || index >= (int)sources_.size() || !sources_[index])
		return t;
	obs_data_t *s = obs_source_get_settings(sources_[index]);
	if (s) {
		t.kind = TakeKindFromName(obs_data_get_string(s, kTakeKey));
		t.ms = (uint32_t)std::max<long long>(0, obs_data_get_int(s, kTakeMsKey));
		obs_data_release(s);
	}
	return t;
}

Switcher::TakeSpec Switcher::InputTake(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return InputTakeLocked(index);
}

void Switcher::QueueTakeLocked(int index, TakeSpec r)
{
	queue_.push_back({Request::Kind::Preview, index, 0});
	switch (r.kind) {
	case TakeKind::Fade:
		PushOnAirLocked({Request::Kind::Fade, -1, r.ms});
		break;
	case TakeKind::Merge:
		PushOnAirLocked({Request::Kind::Merge, -1, r.ms});
		break;
	case TakeKind::Stinger1:
	case TakeKind::Stinger2:
		PushOnAirLocked({Request::Kind::Stinger, r.kind == TakeKind::Stinger1 ? 0 : 1, 0});
		break;
	default:
		PushOnAirLocked({Request::Kind::Cut, -1, 0});
		break;
	}
}

bool Switcher::Take(int index, TakeSpec own)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < 0 || index >= (int)scenes_.size())
		return false;
	QueueTakeLocked(index, ResolveTake(own, InputTakeLocked(index), defaultTake_));
	return true;
}

int Switcher::AddInput(obs_source_t *source, const std::string &name)
{
	obs_scene_t *scene = obs_scene_create_private(name.c_str());
	obs_sceneitem_t *item = obs_scene_add(scene, source);
	ApplyFitTo(item, source); // the input in the canvas: fit / fill / stretch
	// Every input is shown all the time (tiles / multiview), so async inputs always hold a current frame
	// and a CUT never meets an empty input.
	obs_source_inc_showing(obs_scene_get_source(scene));
	std::lock_guard<std::mutex> lock(mutex_);
	scenes_.push_back(scene);
	names_.push_back(name);
	sources_.push_back(source);
	triggers_.emplace_back();
	layers_.emplace_back();
	base_.emplace_back();
	base_.back().spec.input = source;
	bus_->Add(source, 0x1, true); /* only Мастер-стрим; other buses are switched on by hand */
	const int index = (int)scenes_.size() - 1;
	if (index == 0) {
		queue_.push_back({Request::Kind::Preview, 0, 0});
		PushOnAirLocked({Request::Kind::Cut, 0, 0}); // first input goes to program
	}
	return index;
}

bool Switcher::RemoveInput(int index)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < 0 || index >= (int)scenes_.size() || index == program_ || index == fadeTarget_)
		return false;
	for (int ch = 0; ch < kOverlayChannels; ch++) /* on air in an overlay: like on air */
		if (overlays_[ch].content == sources_[index] && (overlays_[ch].on || overlayDrawn_[ch]))
			return false;
	obs_scene_t *scene = scenes_[index];
	for (int ch = 0; ch < kOverlayChannels; ch++) /* previewed in an overlay: out of the preview */
		if (overlayPreview_[ch] == sources_[index])
			overlayPreview_[ch] = nullptr;
	DropLayersOfLocked(index); /* its layers and every layer showing it */
	layers_.erase(layers_.begin() + index);
	if (base_[index].opacity) {
		obs_source_filter_remove(sources_[index], base_[index].opacity);
		obs_source_release(base_[index].opacity);
	}
	base_.erase(base_.begin() + index);
	bus_->Remove(sources_[index]);
	scenes_.erase(scenes_.begin() + index);
	names_.erase(names_.begin() + index);
	obs_source_t *gone = sources_[index];
	sources_.erase(sources_.begin() + index);
	triggers_.erase(triggers_.begin() + index);
	/* actions aimed at the removed input are dropped (also commands with it as a value) */
	auto aimsAt = [gone](const TriggerAction &a) {
		return a.target == gone || std::find(a.valueInputs.begin(), a.valueInputs.end(), gone) != a.valueInputs.end();
	};
	auto dropGone = [&](std::vector<Trigger> &list) {
		for (Trigger &t : list) {
			t.actions.erase(std::remove_if(t.actions.begin(), t.actions.end(), aimsAt), t.actions.end());
			for (TriggerAction &a : t.actions) /* «send to the guest» this input: nothing instead */
				if (a.guestInput == gone) {
					a.guestInput = nullptr;
					a.guestVideo = ReturnVideo::None;
				}
		}
	};
	for (auto &list : triggers_)
		dropGone(list);
	dropGone(globalTriggers_);
	scheduled_.erase(std::remove_if(scheduled_.begin(), scheduled_.end(),
					[gone, &aimsAt](const Scheduled &x) { return x.self == gone || aimsAt(x.action) || x.action.guestInput == gone; }),
			 scheduled_.end());
	if (lastPreview_ == gone)
		lastPreview_ = nullptr;
	offAirLive_.erase(std::remove(offAirLive_.begin(), offAirLive_.end(), gone), offAirLive_.end());
	for (OverlayState &o : overlays_)
		if (o.content == gone)
			o.content = nullptr;
	mediaEnded_.erase(gone);
	overlayQueue_.erase(std::remove_if(overlayQueue_.begin(), overlayQueue_.end(),
					   [gone](const OverlayRequest &r) { return r.input == gone; }),
			    overlayQueue_.end());
	auto shift = [index](int i) { return i > index ? i - 1 : i; };
	program_ = shift(program_);
	preview_ = preview_ == index ? program_.load() : shift(preview_);
	fadeTarget_ = shift(fadeTarget_);
	for (auto it = queue_.begin(); it != queue_.end();) {
		if (it->kind == Request::Kind::Preview && it->index == index) {
			it = queue_.erase(it);
			continue;
		}
		if (it->kind == Request::Kind::Preview)
			it->index = shift(it->index);
		++it;
	}
	obs_source_dec_showing(obs_scene_get_source(scene));
	obs_scene_release(scene);
	return true;
}

namespace {
template <class V> void MoveElement(V &v, int from, int to)
{
	if (from < to)
		std::rotate(v.begin() + from, v.begin() + from + 1, v.begin() + to + 1);
	else
		std::rotate(v.begin() + to, v.begin() + from, v.begin() + from + 1);
}
} // namespace

bool Switcher::MoveInput(int from, int to)
{
	std::lock_guard<std::mutex> lock(mutex_);
	const int n = (int)scenes_.size();
	if (from < 0 || from >= n || to < 0 || to >= n || from == to)
		return false;
	/* every per-input list in the same order; the picture (ProgramMix, layers, screen buses) holds the
	 * sources, so nothing that is drawn changes */
	MoveElement(scenes_, from, to);
	MoveElement(names_, from, to);
	MoveElement(sources_, from, to);
	MoveElement(triggers_, from, to);
	MoveElement(layers_, from, to);
	MoveElement(base_, from, to);
	auto at = [from, to](int i) { return MovedIndex(i, from, to); };
	program_ = at(program_.load());
	preview_ = at(preview_.load());
	fadeTarget_ = at(fadeTarget_);
	endOld_ = at(endOld_);
	endNew_ = at(endNew_);
	for (Request &r : queue_) /* a waiting Preview keeps its input (a stinger's index is its slot) */
		if (r.kind == Request::Kind::Preview)
			r.index = at(r.index);
	return true;
}

int Switcher::InputCount() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return (int)scenes_.size();
}

std::string Switcher::InputName(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return index >= 0 && index < (int)names_.size() ? names_[index] : std::string();
}

bool Switcher::HasAudio(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return index >= 0 && index < (int)sources_.size() &&
	       SourceHasAudio(sources_[index]);
}

void Switcher::SetAudioRoute(int index, int bus, bool on)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index >= 0 && index < (int)sources_.size())
		bus_->SetRoute(sources_[index], bus, on);
}

uint32_t Switcher::AudioRoutes(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return index >= 0 && index < (int)sources_.size() ? bus_->Routes(sources_[index]) : 0;
}

obs_source_t *Switcher::InputSource(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return index >= 0 && index < (int)sources_.size() ? sources_[index] : nullptr;
}

void Switcher::SetAudioAfv(int index, bool afv)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index >= 0 && index < (int)sources_.size())
		bus_->SetAfv(sources_[index], afv);
}

bool Switcher::AudioAfv(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return index >= 0 && index < (int)sources_.size() && bus_->Afv(sources_[index]);
}

void Switcher::SetCutRampMs(uint32_t ms)
{
	cutRampMs_ = std::clamp<uint32_t>(ms, 5, 500);
}

void Switcher::SetRouteHandler(std::function<void(int, int, bool)> handler)
{
	std::lock_guard<std::mutex> lock(mutex_);
	onRoute_ = std::move(handler);
}

void Switcher::SetTriggers(int index, std::vector<Trigger> triggers)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index >= 0 && index < (int)triggers_.size())
		triggers_[index] = std::move(triggers);
}

std::vector<Trigger> Switcher::Triggers(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return index >= 0 && index < (int)triggers_.size() ? triggers_[index] : std::vector<Trigger>();
}

void Switcher::SetScreenHandler(std::function<void(const std::string &, int)> handler)
{
	std::lock_guard<std::mutex> lock(mutex_);
	onScreen_ = std::move(handler);
}

void Switcher::SetRecordHandler(std::function<void(TriggerAction::RecordOp, int)> handler)
{
	std::lock_guard<std::mutex> lock(mutex_);
	onRecord_ = std::move(handler);
}

void Switcher::SetGuestHandler(std::function<void(int, const TriggerAction &)> handler)
{
	std::lock_guard<std::mutex> lock(mutex_);
	onGuest_ = std::move(handler);
}

/* engine thread, mutex held: «video ended» of inputs that have such triggers (a clip reports
 * OBS_MEDIA_STATE_ENDED; it fires once, again only after the clip played again) */
void Switcher::CheckMediaEnded()
{
	const uint64_t now = tickNs_;
	for (size_t i = 0; i < sources_.size(); i++) {
		bool wanted = false;
		for (const Trigger &t : triggers_[i])
			if (t.event == TriggerEvent::VideoEnded && !t.actions.empty())
				wanted = true;
		obs_source_t *s = sources_[i];
		if (!wanted) {
			mediaEnded_.erase(s);
			continue;
		}
		const bool ended = obs_source_media_get_state(s) == OBS_MEDIA_STATE_ENDED;
		auto it = mediaEnded_.find(s);
		const bool was = it != mediaEnded_.end() && it->second;
		mediaEnded_[s] = ended;
		if (!ended || was || it == mediaEnded_.end())
			continue; /* the first look only learns the state: an input added already ended does not fire */
		for (const Trigger &t : triggers_[i])
			if (t.event == TriggerEvent::VideoEnded)
				ScheduleLocked(t, s, now);
	}
}

/* engine thread, mutex held: every title input's timer counts this tick (frame time) and fires its
 * «timer at zero» / «N seconds left» triggers on the tick it crosses them */
void Switcher::CheckTimers()
{
	const uint64_t frameNs = obs_get_video_frame_time();
	const uint64_t now = tickNs_;
	for (size_t i = 0; i < sources_.size(); i++) {
		/* titles: «title appeared» (its In played) / «title gone» (its Out played) */
		if (const int ev = TitleTakeEvents(sources_[i])) {
			if (ev & title::Player::Appeared)
				FireLocked((int)i, TriggerEvent::TitleIn);
			if (ev & title::Player::Gone)
				FireLocked((int)i, TriggerEvent::TitleOut);
		}
		double before = 0.0, after = 0.0;
		if (!TitleTimerAdvance(sources_[i], frameNs, before, after) || before == after)
			continue;
		for (const Trigger &t : triggers_[i]) {
			const bool fire = t.event == TriggerEvent::TimerZero   ? before > 0.0 && after <= 0.0
					  : t.event == TriggerEvent::TimerLeft ? before > t.seconds && after <= t.seconds
									       : false;
			if (fire)
				ScheduleLocked(t, sources_[i], now);
		}
	}
}

int Switcher::IndexOf(obs_source_t *s) const
{
	for (size_t i = 0; i < sources_.size(); i++)
		if (sources_[i] == s)
			return (int)i;
	return -1;
}

/* mutex held: the enabled actions of one trigger, each at its delay (chain: after the one before) */
void Switcher::ScheduleLocked(const Trigger &t, obs_source_t *self, uint64_t now)
{
	double at = 0.0;
	for (const TriggerAction &a : t.actions) {
		if (!a.enabled)
			continue;
		const double d = std::clamp(a.delaySec, 0.0, 86400.0);
		at = t.chain ? at + d : d;
		scheduled_.push_back({now + (uint64_t)(at * 1e9), a, self});
	}
}

/* engine thread, mutex held: the triggers of one event of an input */
void Switcher::FireLocked(int index, TriggerEvent ev)
{
	if (index < 0 || index >= (int)triggers_.size())
		return;
	const uint64_t now = tickNs_ ? tickNs_ : os_gettime_ns();
	for (const Trigger &t : triggers_[index])
		if (t.event == ev)
			ScheduleLocked(t, sources_[index], now);
}

/* engine thread, mutex held: a transition starts (CUT: and ends at once, FireEndLocked) */
void Switcher::FireTriggers(int oldProgram, int newProgram)
{
	if (oldProgram == newProgram)
		return;
	FireLocked(oldProgram, TriggerEvent::OffAir);
	FireLocked(newProgram, TriggerEvent::OnAir);
	endOld_ = oldProgram;
	endNew_ = newProgram;
}

/* engine thread, mutex held: the transition is finished (vMix: OnTransitionIn / Out ended) */
void Switcher::FireEndLocked(int oldProgram, int newProgram)
{
	endOld_ = endNew_ = -1;
	if (oldProgram == newProgram)
		return;
	FireLocked(oldProgram, TriggerEvent::OffAirEnd);
	FireLocked(newProgram, TriggerEvent::OnAirEnd);
}

bool Switcher::FireInputTriggers(int index, TriggerEvent event)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < 0 || index >= (int)triggers_.size())
		return false;
	const uint64_t now = os_gettime_ns();
	for (const Trigger &t : triggers_[index])
		if (t.event == event)
			ScheduleLocked(t, sources_[index], now);
	return true;
}

void Switcher::SetGlobalTriggers(std::vector<Trigger> triggers)
{
	std::lock_guard<std::mutex> lock(mutex_);
	globalTriggers_ = std::move(triggers);
}

std::vector<Trigger> Switcher::GlobalTriggers() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return globalTriggers_;
}

bool Switcher::FireGlobalTriggers(TriggerEvent event)
{
	std::lock_guard<std::mutex> lock(mutex_);
	const uint64_t now = os_gettime_ns();
	for (const Trigger &t : globalTriggers_)
		if (t.event == event)
			ScheduleLocked(t, nullptr, now);
	return true;
}

void Switcher::TestFire(int index, const Trigger &trigger)
{
	std::lock_guard<std::mutex> lock(mutex_);
	obs_source_t *self = index >= 0 && index < (int)sources_.size() ? sources_[index] : nullptr;
	ScheduleLocked(trigger, self, os_gettime_ns());
}

void Switcher::SetCommandHandler(std::function<void(const std::string &, uint64_t)> handler)
{
	std::lock_guard<std::mutex> lock(mutex_);
	onCommand_ = std::move(handler);
}

/* ---- off-air playback ---- */

bool Switcher::PlayOffAir(int index, MediaOp op)
{
	obs_source_t *s = nullptr;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (index < 0 || index >= (int)sources_.size())
			return false;
		s = obs_source_get_ref(sources_[index]);
	}
	if (!s)
		return false;
	if (!(obs_source_get_output_flags(s) & OBS_SOURCE_CONTROLLABLE_MEDIA)) {
		obs_source_release(s);
		return false;
	}
	const obs_media_state st = obs_source_media_get_state(s);
	const bool stopped = st == OBS_MEDIA_STATE_NONE || st == OBS_MEDIA_STATE_STOPPED || st == OBS_MEDIA_STATE_ENDED ||
			     st == OBS_MEDIA_STATE_ERROR;
	bool live = false;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		live = std::find(offAirLive_.begin(), offAirLive_.end(), s) != offAirLive_.end();
	}
	if (op == MediaOp::Toggle)
		op = live && st == OBS_MEDIA_STATE_PLAYING ? MediaOp::Pause : MediaOp::Play;
	bool liveNow = live;
	switch (op) {
	case MediaOp::Play:
	case MediaOp::Restart:
		clip::OffAirPlay(s, op == MediaOp::Restart ? clip::OffAirOp::Restart : clip::OffAirOp::Play);
		if (!clip::IsClip(s)) {
			if (op == MediaOp::Restart || stopped)
				obs_source_media_restart(s);
			else
				obs_source_media_play_pause(s, false);
		}
		liveNow = true;
		break;
	case MediaOp::Pause:
		obs_source_media_play_pause(s, true);
		break;
	case MediaOp::Stop:
		if (clip::IsClip(s))
			clip::OffAirPlay(s, clip::OffAirOp::Stop);
		else
			obs_source_media_stop(s);
		liveNow = false;
		break;
	case MediaOp::Toggle:
		break;
	}
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (IndexOf(s) >= 0) {
			offAirLive_.erase(std::remove(offAirLive_.begin(), offAirLive_.end(), s), offAirLive_.end());
			if (liveNow)
				offAirLive_.push_back(s);
			if (liveNow != live)
				bus_->SetLive(s, liveNow, cutRampMs_.load());
		}
	}
	obs_source_release(s);
	return true;
}

bool Switcher::PlayingOffAir(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return index >= 0 && index < (int)sources_.size() &&
	       std::find(offAirLive_.begin(), offAirLive_.end(), sources_[index]) != offAirLive_.end();
}

/* engine thread, mutex held: an input played off air that ended (or was stopped elsewhere) gives its
 * sound back to Automix; so does a clip whose off-air play is over (it went on air, ⏸ off air, or it was
 * asked while on air) - its off-air rule decides again */
void Switcher::CheckOffAirLocked()
{
	for (auto it = offAirLive_.begin(); it != offAirLive_.end();) {
		const obs_media_state st = obs_source_media_get_state(*it);
		if (st == OBS_MEDIA_STATE_ENDED || st == OBS_MEDIA_STATE_STOPPED || st == OBS_MEDIA_STATE_ERROR ||
		    (clip::IsClip(*it) && !clip::Get(*it).offAirPlay)) {
			bus_->SetLive(*it, false, cutRampMs_.load());
			clip::OffAirPlay(*it, clip::OffAirOp::Release);
			it = offAirLive_.erase(it);
		} else {
			++it;
		}
	}
}

/* engine thread, mutex held */
void Switcher::RunAction(const TriggerAction &a, obs_source_t *self)
{
	if (a.kind == TriggerAction::Kind::Command) {
		const std::string line = ActionCommandLine(a, [this](obs_source_t *s) { return IndexOf(s); }, self ? IndexOf(self) : -1);
		if (!line.empty())
			commandsDue_.push_back(line);
		return;
	}
	obs_source_t *target = a.target ? a.target : self;
	const int index = IndexOf(target);
	if (index < 0)
		return;
	switch (a.kind) {
	case TriggerAction::Kind::Volume: {
		/* the real fader moves (the operator sees it); «как было» = where it was before the triggers */
		const uint32_t ms = (uint32_t)(std::max(0.0, a.rampSec) * 1000.0);
		if (a.level == TriggerAction::Level::Restore)
			bus_->RestoreVolume(target, ms, a.fromSilence);
		else
			bus_->RampVolume(target, a.level == TriggerAction::Level::Off ? 0.0f : (float)std::pow(10.0, std::min(a.db, kFaderMaxDb) / 20.0),
					 ms, a.fromSilence, true);
		break;
	}
	case TriggerAction::Kind::Layer:
		LayerVisibleLocked(index, a.layer, (int)a.layerOp);
		break;
	case TriggerAction::Kind::Route:
		if (a.bus >= 0 && a.bus < kMaxBuses && SourceHasAudio(target)) {
			bus_->SetRoute(target, a.bus, a.routeOn);
			if (onRoute_)
				onRoute_(index, a.bus, a.routeOn);
		}
		break;
	case TriggerAction::Kind::GoOnAir: {
		using T = TriggerAction::AirTransition;
		if (a.airTransition == T::Default) { /* the input's own transition, else the program's default */
			QueueTakeLocked(index, ResolveTake({}, InputTakeLocked(index), defaultTake_));
			break;
		}
		queue_.push_back({Request::Kind::Preview, index, 0});
		switch (a.airTransition) {
		case T::Auto:
			PushOnAirLocked({a.transitionMs ? Request::Kind::Fade : Request::Kind::Cut, -1, a.transitionMs});
			break;
		case T::Cut:
			PushOnAirLocked({Request::Kind::Cut, -1, 0});
			break;
		case T::Fade:
			PushOnAirLocked({Request::Kind::Fade, -1, a.transitionMs ? a.transitionMs : 500});
			break;
		case T::Merge:
			PushOnAirLocked({Request::Kind::Merge, -1, a.transitionMs ? a.transitionMs : 1000});
			break;
		case T::Stinger1:
		case T::Stinger2:
			PushOnAirLocked({Request::Kind::Stinger, a.airTransition == T::Stinger1 ? 0 : 1, 0});
			break;
		case T::Default:
			break;
		}
		break;
	}
	case TriggerAction::Kind::SendToGuest:
		if (Calls::Get().ApplyGuestFeed(target, a.guestVideo, a.guestInput, a.guestBus) && onGuest_)
			onGuest_(index, a);
		break;
	case TriggerAction::Kind::ShowScreen:
		if (onScreen_)
			onScreen_(a.screen, index);
		break;
	case TriggerAction::Kind::Overlay:
		if (a.overlayChannel >= 0 && a.overlayChannel < kOverlayChannels)
			overlayQueue_.push_back({a.overlayShow ? OverlayRequest::Kind::Show : OverlayRequest::Kind::Hide,
						 a.overlayChannel, a.overlayShow ? target : nullptr});
		break;
	case TriggerAction::Kind::Record:
		if (onRecord_)
			onRecord_(a.recordOp, index);
		break;
	case TriggerAction::Kind::Command:
		break;
	case TriggerAction::Kind::OverlaysOff: /* every chosen channel out with its own transition */
		for (int ch = 0; ch < kOverlayChannels; ch++)
			if (a.overlayMask & (1u << ch))
				overlayQueue_.push_back({OverlayRequest::Kind::Hide, ch, nullptr});
		break;
	}
}

obs_source_t *Switcher::InputScene(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return index >= 0 && index < (int)scenes_.size() ? obs_scene_get_source(scenes_[index]) : nullptr;
}

obs_source_t *Switcher::InputSceneRef(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return index >= 0 && index < (int)scenes_.size() ? obs_source_get_ref(obs_scene_get_source(scenes_[index])) : nullptr;
}

obs_source_t *Switcher::InputSourceRef(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return index >= 0 && index < (int)sources_.size() ? obs_source_get_ref(sources_[index]) : nullptr;
}

/* ---- overlays ---- */

void Switcher::SetOverlayTransition(int ch, OverlayTransition tr, uint32_t ms)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (ch < 0 || ch >= kOverlayChannels)
		return;
	overlays_[ch].tr = tr;
	overlays_[ch].ms = std::clamp<uint32_t>(ms, 1, 60000);
}

OverlayTransition Switcher::OverlayTransitionOf(int ch) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return ch >= 0 && ch < kOverlayChannels ? overlays_[ch].tr : OverlayTransition::Cut;
}

uint32_t Switcher::OverlayMs(int ch) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return ch >= 0 && ch < kOverlayChannels ? overlays_[ch].ms : 0;
}

void Switcher::OverlayShow(int ch, int index)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (ch < 0 || ch >= kOverlayChannels || (index >= 0 && index >= (int)sources_.size()))
		return;
	overlayQueue_.push_back({OverlayRequest::Kind::Show, ch, index >= 0 ? sources_[index] : nullptr});
}

void Switcher::OverlayHide(int ch)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (ch >= 0 && ch < kOverlayChannels)
		overlayQueue_.push_back({OverlayRequest::Kind::Hide, ch, nullptr});
}

void Switcher::OverlayToggle(int ch, int index)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (ch < 0 || ch >= kOverlayChannels || (index >= 0 && index >= (int)sources_.size()))
		return;
	overlayQueue_.push_back({OverlayRequest::Kind::Toggle, ch, index >= 0 ? sources_[index] : nullptr});
}

void Switcher::OverlayAssign(int ch, int index)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (ch < 0 || ch >= kOverlayChannels || index < 0 || index >= (int)sources_.size())
		return;
	overlayQueue_.push_back({OverlayRequest::Kind::Assign, ch, sources_[index]});
}

void Switcher::OverlaySetInput(int ch, int index)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (ch < 0 || ch >= kOverlayChannels || index < 0 || index >= (int)sources_.size())
		return;
	overlayQueue_.push_back({OverlayRequest::Kind::SetInput, ch, sources_[index]});
}

int Switcher::OverlayInput(int ch) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return ch >= 0 && ch < kOverlayChannels && overlays_[ch].content ? IndexOf(overlays_[ch].content) : -1;
}

bool Switcher::OverlayOnAir(int ch) const
{
	return ch >= 0 && ch < kOverlayChannels && overlayOn_[ch].load();
}

bool Switcher::OverlayDrawn(int ch) const
{
	return ch >= 0 && ch < kOverlayChannels && overlayDrawn_[ch].load();
}

bool Switcher::InOverlay(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < 0 || index >= (int)sources_.size())
		return false;
	for (int ch = 0; ch < kOverlayChannels; ch++)
		if (overlays_[ch].content == sources_[index] && overlayOn_[ch])
			return true;
	return false;
}

uint32_t Switcher::Frames(uint32_t ms) const
{
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi) || !ovi.fps_den)
		return 1;
	return std::max<uint32_t>(1, (uint32_t)((uint64_t)ms * ovi.fps_num / (1000ull * ovi.fps_den)));
}

void Switcher::EmitOverlay(Event::Kind kind, int ch)
{
	if (onEvent_)
		onEvent_({kind, program_.load(), preview_.load(), frame_, ch, IndexOf(overlays_[ch].content)});
	if (kind == Event::Kind::OverlayGone && overlayClearOnGone_[ch] && !overlays_[ch].on) {
		overlayClearOnGone_[ch] = false; /* a tile's button took it off: the channel is empty again */
		overlays_[ch].content = nullptr;
	}
}

/* engine thread, mutex held: the channel's content in (in = true) or out */
void Switcher::OverlayGo(int ch, bool in)
{
	OverlayState &st = overlays_[ch];
	const uint32_t ramp = st.tr == OverlayTransition::Cut ? cutRampMs_.load() : std::max<uint32_t>(cutRampMs_.load(), st.ms);
	const uint32_t frames = st.tr == OverlayTransition::Cut ? 1 : Frames(st.ms);
	if (in) {
		const int index = IndexOf(st.content);
		if (index < 0)
			return;
		if (overlayPreview_[ch]) /* on air now: out of the preview */
			overlayPreview_[ch] = nullptr;
		obs_source_t *scene = obs_scene_get_source(scenes_[index]);
		if (st.on && mix_->OverlayScene(ch) == scene)
			return; /* already on with this content */
		if (titleOut_[ch] && mix_->OverlayScene(ch) == scene) { /* a title going out: back in */
			titleOut_[ch] = 0;
			TitleShow(st.content, true);
			st.on = true;
			bus_->SetOverlayPicture(ch, st.content, ramp);
			EmitOverlay(Event::Kind::OverlayIn, ch);
			FireLocked(index, TriggerEvent::OverlayIn);
			return;
		}
		titleOut_[ch] = 0;
		mix_->OverlayIn(ch, scene, st.tr, frames);
		st.on = true;
		bus_->SetOverlayPicture(ch, st.content, ramp);
		EmitOverlay(Event::Kind::OverlayIn, ch);
		FireLocked(index, TriggerEvent::OverlayIn);
	} else {
		if (!st.on && !mix_->OverlayDrawn(ch))
			return;
		if (st.on && !titleOut_[ch] && IsTitle(st.content)) {
			/* a title with its own out animation plays it, then the channel goes with a CUT */
			if (const uint32_t outMs = TitleOutMs(st.content)) {
				TitleShow(st.content, false);
				titleOut_[ch] = Frames(outMs) + 1;
				st.on = false;
				bus_->SetOverlayPicture(ch, nullptr, ramp);
				EmitOverlay(Event::Kind::OverlayOut, ch);
				FireLocked(IndexOf(st.content), TriggerEvent::OverlayOut);
				return;
			}
		}
		if (titleOut_[ch])
			return; /* its out animation is running */
		const bool wasOn = st.on;
		mix_->OverlayOut(ch, st.tr, frames);
		st.on = false;
		bus_->SetOverlayPicture(ch, nullptr, ramp);
		EmitOverlay(Event::Kind::OverlayOut, ch);
		if (wasOn)
			FireLocked(IndexOf(st.content), TriggerEvent::OverlayOut);
		if (!mix_->OverlayDrawn(ch))
			EmitOverlay(Event::Kind::OverlayGone, ch);
	}
}

/* engine thread, mutex held */
void Switcher::RunOverlay(const OverlayRequest &r)
{
	if (r.ch < 0 || r.ch >= kOverlayChannels)
		return;
	OverlayState &st = overlays_[r.ch];
	if (r.input && IndexOf(r.input) < 0)
		return; /* the input is gone */
	/* another input replaces the one shown: that one leaves the overlay (trigger «overlay off») */
	const bool replacing = st.on && r.input && st.content && st.content != r.input &&
			       (r.kind == OverlayRequest::Kind::SetInput || r.kind == OverlayRequest::Kind::Show ||
				r.kind == OverlayRequest::Kind::Toggle ||
				(r.kind == OverlayRequest::Kind::Assign && !(st.on && st.content == r.input)));
	if (r.kind != OverlayRequest::Kind::Assign)
		overlayClearOnGone_[r.ch] = false;
	if (replacing)
		FireLocked(IndexOf(st.content), TriggerEvent::OverlayOut);
	switch (r.kind) {
	case OverlayRequest::Kind::SetInput:
		st.content = r.input;
		if (st.on)
			OverlayGo(r.ch, true);
		break;
	case OverlayRequest::Kind::Show:
		if (r.input)
			st.content = r.input;
		OverlayGo(r.ch, true);
		break;
	case OverlayRequest::Kind::Hide:
		OverlayGo(r.ch, false);
		break;
	case OverlayRequest::Kind::Assign:
		if (st.on && st.content == r.input) { /* on air here: out, and the channel empty once it is gone */
			overlayClearOnGone_[r.ch] = true;
			OverlayGo(r.ch, false);
			if (!mix_->OverlayDrawn(r.ch) && !st.on) {
				overlayClearOnGone_[r.ch] = false;
				st.content = nullptr;
			}
			break;
		}
		for (int o = 0; o < kOverlayChannels; o++) { /* one channel per input: it leaves the others */
			if (o == r.ch || overlays_[o].content != r.input)
				continue;
			if (overlays_[o].on || mix_->OverlayDrawn(o)) {
				overlayClearOnGone_[o] = true;
				OverlayGo(o, false);
				overlayOn_[o] = overlays_[o].on;
				overlayDrawn_[o] = mix_->OverlayDrawn(o);
			}
			if (!overlays_[o].on && !mix_->OverlayDrawn(o)) {
				overlayClearOnGone_[o] = false;
				overlays_[o].content = nullptr;
			}
			if (overlayPreview_[o] == r.input)
				overlayPreview_[o] = nullptr;
		}
		overlayClearOnGone_[r.ch] = false;
		st.content = r.input;
		OverlayGo(r.ch, true);
		break;
	case OverlayRequest::Kind::Toggle:
		if (r.input && !(st.on && st.content == r.input)) {
			st.content = r.input;
			OverlayGo(r.ch, true);
		} else {
			OverlayGo(r.ch, !st.on);
		}
		break;
	}
	overlayOn_[r.ch] = st.on;
	overlayDrawn_[r.ch] = mix_->OverlayDrawn(r.ch);
}

void Switcher::PushOnAirLocked(Request r)
{
	if (transitioning_ || stActive_ || manual_ || titleWait_ || clipWait_)
		queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
					    [](const Request &q) { return q.kind != Request::Kind::Preview; }),
			     queue_.end());
	queue_.push_back(r);
}

void Switcher::SetPreview(int index)
{
	std::lock_guard<std::mutex> lock(mutex_);
	queue_.push_back({Request::Kind::Preview, index, 0});
}

void Switcher::Cut()
{
	std::lock_guard<std::mutex> lock(mutex_);
	PushOnAirLocked({Request::Kind::Cut, -1, 0});
}

void Switcher::Fade(uint32_t ms)
{
	std::lock_guard<std::mutex> lock(mutex_);
	PushOnAirLocked({Request::Kind::Fade, -1, ms});
}

void Switcher::Merge(uint32_t ms)
{
	std::lock_guard<std::mutex> lock(mutex_);
	PushOnAirLocked({Request::Kind::Merge, -1, ms});
}

void Switcher::Merge(uint32_t ms, const MergeOptions &own)
{
	std::lock_guard<std::mutex> lock(mutex_);
	PushOnAirLocked({Request::Kind::Merge, -1, ms, true, own});
}

void Switcher::SetMergeOptions(const MergeOptions &o)
{
	std::lock_guard<std::mutex> lock(mutex_);
	mergeDefaults_ = o;
}

MergeOptions Switcher::MergeDefaults() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return mergeDefaults_;
}

std::vector<MergeElement> Switcher::MergeElements(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return MergeElementsLocked(index);
}

namespace {
/* where an input's scene lies in the canvas: p (scene px) -> t + R(rot) S (p - c0); crop and opacity of
 * the layer item that holds it */
struct MergeFrame {
	float tx, ty, sx, sy, rot, c0x, c0y, cl, ct, cr, cb, op;
	std::vector<obs_source_t *> grades; /* layer grades around this frame, innermost first */
	void Map(float px, float py, float &ox, float &oy) const
	{
		const float dx = (px - c0x) * sx, dy = (py - c0y) * sy;
		const float r = rot * 3.14159265358979f / 180.0f;
		ox = tx + dx * std::cos(r) - dy * std::sin(r);
		oy = ty + dx * std::sin(r) + dy * std::cos(r);
	}
};

int FitOf(obs_source_t *source)
{
	obs_data_t *s = obs_source_get_settings(source);
	const std::string fit = s ? obs_data_get_string(s, Switcher::kFitKey) : "";
	obs_data_release(s);
	return fit == "fill" ? 1 : fit == "stretch" ? 2 : 0;
}
} // namespace

/* mutex held: the input itself, then its visible layers in z-order (a layer's own layers right after it,
 * their transforms composed with the layer's; a crop of the outer layer is not applied to them) */
std::vector<MergeElement> Switcher::MergeElementsLocked(int index) const
{
	std::vector<MergeElement> out;
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi) || !ovi.base_width || !ovi.base_height)
		return out;
	const float W = (float)ovi.base_width, H = (float)ovi.base_height;
	std::function<void(int, const MergeFrame &, int)> walk = [&](int i, const MergeFrame &f, int depth) {
		if (i < 0 || i >= (int)sources_.size() || depth > 8)
			return;
		MergeElement e;
		e.source = sources_[i];
		e.fit = FitOf(sources_[i]);
		e.w = W;
		e.h = H;
		e.cx = f.tx;
		e.cy = f.ty;
		e.sx = f.sx;
		e.sy = f.sy;
		e.rot = f.rot;
		e.cropL = f.cl;
		e.cropT = f.ct;
		e.cropR = f.cr;
		e.cropB = f.cb;
		e.opacity = f.op; /* the base opacity is in the picture (its filter) */
		e.grades = f.grades;
		if (i < (int)base_.size() && !base_[i].spec.IsIdentityTransform()) {
			/* the base picture's own transform, inside the frame it lies in (its crop replaces the outer one) */
			const LayerSpec &p = base_[i].spec;
			f.Map(p.x < 0 ? W / 2.0f : p.x, p.y < 0 ? H / 2.0f : p.y, e.cx, e.cy);
			e.sx = f.sx * p.scaleX * (p.flipH ? -1.0f : 1.0f);
			e.sy = f.sy * p.scaleY * (p.flipV ? -1.0f : 1.0f);
			e.rot = f.rot + p.rotation;
			e.cropL = (float)std::max(0, p.cropL);
			e.cropT = (float)std::max(0, p.cropT);
			e.cropR = (float)std::max(0, p.cropR);
			e.cropB = (float)std::max(0, p.cropB);
		}
		if (i >= (int)layers_.size() || IsBlank(sources_[i])) {
			out.push_back(e);
			return; /* a blank draws its layers inside its own picture (its canvas): one element */
		}
		/* the input's own picture lies over its first `level` slots (a background under a keyed clip) */
		const int level = i < (int)base_.size() ? std::clamp(base_[i].spec.level, 0, kMaxLayers) : 0;
		bool baseOut = false;
		for (int k = 0; k <= kMaxLayers; k++) {
			if (k == level && !baseOut) {
				out.push_back(e);
				baseOut = true;
			}
			if (k == kMaxLayers)
				break;
			const LayerSlot &s = layers_[i][k]; /* slot order = z-order (ReorderLayersLocked) */
			if (!s.spec.input || !s.src)
				continue;
			const float alpha = LayerSourceAlpha(s.src);
			if (alpha <= 0.002f)
				continue;
			const LayerSpec &p = s.spec;
			MergeFrame g;
			f.Map(p.x < 0 ? W / 2.0f : p.x, p.y < 0 ? H / 2.0f : p.y, g.tx, g.ty);
			g.sx = f.sx * p.scaleX;
			g.sy = f.sy * p.scaleY;
			g.rot = f.rot + p.rotation;
			g.cl = (float)std::max(0, p.cropL);
			g.ct = (float)std::max(0, p.cropT);
			g.cr = (float)std::max(0, p.cropR);
			g.cb = (float)std::max(0, p.cropB);
			g.c0x = g.cl + (W - g.cl - g.cr) / 2.0f;
			g.c0y = g.ct + (H - g.ct - g.cb) / 2.0f;
			g.op = f.op * alpha;
			g.grades.clear();
			if (GradeActive(s.src)) /* this layer's own colour, applied before the outer layers' */
				g.grades.push_back(s.src);
			g.grades.insert(g.grades.end(), f.grades.begin(), f.grades.end());
			walk(IndexOf(p.input), g, depth + 1);
		}
	};
	const MergeFrame top = {W / 2.0f, H / 2.0f, 1.0f, 1.0f, 0.0f, W / 2.0f, H / 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, {}};
	walk(index, top, 0);
	return out;
}

/* engine thread, mutex held: the merge plan of Program `from` -> `to` */
void Switcher::StartMergeLocked(int from, int to, const MergeOptions &o)
{
	mix_->SetMergeElements(MergeElementsLocked(from), MergeElementsLocked(to), o);
}

void Switcher::SetTBar(float pos)
{
	tbarWant_ = pos < 0.0f ? 0.0f : pos > 1.0f ? 1.0f : pos;
}

/* engine thread, mutex held: the manual transition is done (B on air) */
void Switcher::ManualFinish(bool byBar)
{
	const int target = fadeTarget_;
	manual_ = false;
	if (byBar) {
		mix_->FinishFade();
		transitioning_ = false;
		fadeLevel_ = 0.0f;
		const int old = program_;
		program_ = target;
		preview_ = old;
		fadeTarget_ = -1;
		tbarRest_ = tbarPos_.load() >= 0.5f ? 1.0f : 0.0f;
	}
	if (target >= 0 && target < (int)sources_.size() && !manualSoundIn_)
		bus_->SetPicture(sources_[target], nullptr, cutRampMs_.load());
	manualSoundIn_ = false;
	FireTriggers(byBar ? preview_.load() : program_.load(), target);
	if (byBar) {
		FireEndLocked(endOld_, endNew_);
		Emit(Event::Kind::FadeEnd);
	}
}

/* engine thread, mutex held */
void Switcher::TBarMove(float pos)
{
	tbarPos_ = pos;
	const float level = std::fabs(pos - tbarRest_.load());
	if (!manual_) {
		if (transitioning_ || stActive_ || level < 0.01f)
			return; /* an automatic transition runs, or the bar is at rest */
		const int target = preview_;
		if (target < 0 || target >= (int)scenes_.size() || program_ < 0 || target == program_)
			return;
		const MixTransition kind = TBarTransition();
		mix_->StartManual(obs_scene_get_source(scenes_[target]), kind);
				if (kind == MixTransition::Merge)
			StartMergeLocked(program_, target, mergeDefaults_);
		manual_ = true;
		transitioning_ = true;
		fadeTarget_ = target;
		manualSoundIn_ = false;
		Emit(Event::Kind::FadeStart);
	}
	if (level >= 0.99f) {
		ManualFinish(true);
		return;
	}
	if (level <= 0.005f) { /* back at rest: nothing changes */
		mix_->CancelFade();
		manual_ = false;
		transitioning_ = false;
		fadeLevel_ = 0.0f;
		if (manualSoundIn_ && program_ >= 0 && program_ < (int)sources_.size())
			bus_->SetPicture(sources_[program_], nullptr, 200);
		manualSoundIn_ = false;
		fadeTarget_ = -1;
		Emit(Event::Kind::FadeEnd);
		return;
	}
	mix_->SetLevel(level);
	fadeLevel_ = level;
	const bool in = level >= 0.5f;
	if (in != manualSoundIn_ && fadeTarget_ >= 0 && program_ >= 0) {
		manualSoundIn_ = in;
		bus_->SetPicture(sources_[in ? fadeTarget_ : program_.load()], nullptr, 200);
	}
}

void Switcher::Stinger(int slot)
{
	std::lock_guard<std::mutex> lock(mutex_);
	PushOnAirLocked({Request::Kind::Stinger, std::clamp(slot, 0, kStingerSlots - 1), 0});
}

void Switcher::SetStinger(int slot, std::shared_ptr<const StingerClip> clip, uint32_t cutMs, bool audio)
{
	if (slot < 0 || slot >= kStingerSlots)
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	stingers_[slot] = {std::move(clip), cutMs, audio}; /* a running stinger keeps its own clip */
}

std::shared_ptr<const StingerClip> Switcher::StingerOf(int slot) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return slot >= 0 && slot < kStingerSlots ? stingers_[slot].clip : nullptr;
}

uint32_t Switcher::StingerCutMs(int slot) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return slot >= 0 && slot < kStingerSlots ? stingers_[slot].cutMs : 0;
}

bool Switcher::StingerAudio(int slot) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return slot >= 0 && slot < kStingerSlots && stingers_[slot].audio;
}

obs_source_t *Switcher::StingerSoundSource() const
{
	return stingerSound_ ? stingerSound_->Source() : nullptr;
}

/* engine thread, mutex held: the CUT under the stinger, on the tick of its cut point */
void Switcher::StingerCut()
{
	stCutDone_ = true;
	const int target = fadeTarget_;
	if (target < 0 || target >= (int)scenes_.size())
		return;
	mix_->Cut(obs_scene_get_source(scenes_[target]));
	const int old = program_;
	program_ = target;
	preview_ = old >= 0 ? old : target;
	/* automix: the incoming sound comes in over the rest of the stinger (the outgoing one has been
	 * fading out since its start) */
	const double fps = stProgFps_ > 0.0 ? stProgFps_ : 30.0;
	const uint32_t rest = (uint32_t)((stTotal_ > stFrame_ ? stTotal_ - stFrame_ : 1) * 1000.0 / fps);
	bus_->SetPicture(sources_[target], nullptr, std::max(cutRampMs_.load(), rest));
	FireTriggers(old, target);
	Emit(Event::Kind::Cut);
}

/* engine thread, mutex held: one stinger frame per tick */
void Switcher::StingerTick()
{
	stFrame_++;
	if (!stCutDone_ && stFrame_ >= stCut_)
		StingerCut();
	if (stFrame_ >= stTotal_) {
		mix_->ClearStinger();
		stProgress_ = -1.0f;
		stActive_ = false;
		stClip_.reset();
		transitioning_ = false;
		fadeTarget_ = -1;
		if (endNew_ >= 0)
			FireEndLocked(endOld_, endNew_);
		Emit(Event::Kind::StingerEnd);
		return;
	}
	const int index = (int)std::min<double>((double)stClip_->frames.size() - 1,
						 std::floor(stFrame_ * stClip_->fps / stProgFps_ + 1e-6));
	mix_->SetStinger(stClip_, index);
	stProgress_ = (float)stFrame_ / (float)stTotal_;
}

size_t Switcher::PendingRequests() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return queue_.size();
}

void Switcher::SetEventCallback(std::function<void(const Event &)> cb)
{
	std::lock_guard<std::mutex> lock(mutex_);
	onEvent_ = std::move(cb);
}

/* ---- overlay preview (vMix: right click on an overlay button) ---- */

namespace {
/* PREVIEW with the previewed overlay channels over it: what the view draws, set on the engine tick */
struct PreviewViewData {
	std::mutex m;
	obs_source_t *base = nullptr; // referenced
	std::vector<obs_source_t *> overlays; // referenced, channel order (1 lowest)
	std::vector<float> t;                 // each overlay's progress in its transition (0 out .. 1 in)
	std::vector<bool> slide;
	std::vector<gs_texrender_t *> tex;    // graphics thread only
	gs_effect_t *fx = nullptr;
	bool fxFailed = false;
};

const char *kPreviewFx = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform float opacity;
sampler_state def { Filter = Linear; AddressU = Clamp; AddressV = Clamp; };
struct VertInOut { float4 pos : POSITION; float2 uv : TEXCOORD0; };
VertInOut VSMain(VertInOut v) { VertInOut o; o.pos = mul(float4(v.pos.xyz, 1.0), ViewProj); o.uv = v.uv; return o; }
float4 PSMain(VertInOut v) : TARGET { return image.Sample(def, v.uv) * opacity; }
technique Draw { pass { vertex_shader = VSMain(v); pixel_shader = PSMain(v); } }
)";

void *PreviewViewCreate(obs_data_t *, obs_source_t *)
{
	return new PreviewViewData();
}

void PreviewViewDestroy(void *data)
{
	auto *d = static_cast<PreviewViewData *>(data);
	obs_source_release(d->base);
	for (obs_source_t *s : d->overlays)
		obs_source_release(s);
	obs_enter_graphics();
	for (gs_texrender_t *t : d->tex)
		if (t)
			gs_texrender_destroy(t);
	if (d->fx)
		gs_effect_destroy(d->fx);
	obs_leave_graphics();
	delete d;
}

uint32_t PreviewViewWidth(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_width : 0;
}

uint32_t PreviewViewHeight(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_height : 0;
}

void PreviewViewRender(void *data, gs_effect_t *)
{
	auto *d = static_cast<PreviewViewData *>(data);
	obs_source_t *base = nullptr;
	std::vector<obs_source_t *> draw;
	std::vector<float> t;
	std::vector<bool> slide;
	{
		std::lock_guard<std::mutex> lock(d->m);
		if (d->base)
			base = obs_source_get_ref(d->base);
		for (obs_source_t *s : d->overlays)
			draw.push_back(obs_source_get_ref(s));
		t = d->t;
		slide = d->slide;
	}
	if (base)
		obs_source_video_render(base);
	obs_source_release(base);
	obs_video_info ovi = {};
	const bool size = obs_get_video_info(&ovi) && ovi.base_width && ovi.base_height;
	if (!d->fx && !d->fxFailed) {
		d->fx = gs_effect_create(kPreviewFx, "myobs-preview-overlay", nullptr);
		d->fxFailed = !d->fx;
	}
	if (d->tex.size() < draw.size())
		d->tex.resize(draw.size(), nullptr);
	/* each overlay as it comes in on air: its transition's progress (fade / slide); full = drawn as it is */
	for (size_t i = 0; i < draw.size(); i++) {
		obs_source_t *s = draw[i];
		const float k = i < t.size() ? t[i] : 1.0f;
		if (s && k >= 0.999f) {
			obs_source_video_render(s);
		} else if (s && k > 0.001f && size && d->fx) {
			const uint32_t w = ovi.base_width, h = ovi.base_height;
			if (!d->tex[i])
				d->tex[i] = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
			gs_texrender_reset(d->tex[i]);
			if (gs_texrender_begin_with_color_space(d->tex[i], w, h, GS_CS_SRGB_16F)) {
				vec4 clear;
				vec4_zero(&clear);
				gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
				gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
				gs_blend_state_push();
				gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
				obs_source_video_render(s);
				gs_blend_state_pop();
				gs_texrender_end(d->tex[i]);
			}
			if (gs_texture_t *tex = gs_texrender_get_texture(d->tex[i])) {
				const bool sl = i < slide.size() && slide[i];
				const bool previous = gs_framebuffer_srgb_enabled();
				gs_enable_framebuffer_srgb(true);
				gs_blend_state_push();
				gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
				gs_effect_set_texture_srgb(gs_effect_get_param_by_name(d->fx, "image"), tex);
				gs_effect_set_float(gs_effect_get_param_by_name(d->fx, "opacity"), sl ? 1.0f : k);
				gs_matrix_push();
				if (sl) /* as on air: in from the left edge */
					gs_matrix_translate3f(-(1.0f - k) * (float)w, 0.0f, 0.0f);
				while (gs_effect_loop(d->fx, "Draw"))
					gs_draw_sprite(tex, 0, w, h);
				gs_matrix_pop();
				gs_blend_state_pop();
				gs_enable_framebuffer_srgb(previous);
			}
		}
		obs_source_release(s);
	}
}
} // namespace

obs_source_t *Switcher::CreatePreviewView()
{
	static bool registered = false;
	if (!registered) {
		registered = true;
		obs_source_info info = {};
		info.id = "myobs_preview_view";
		info.type = OBS_SOURCE_TYPE_INPUT;
		info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
		info.get_name = [](void *) { return "MyOBS preview"; };
		info.create = PreviewViewCreate;
		info.destroy = PreviewViewDestroy;
		info.get_width = PreviewViewWidth;
		info.get_height = PreviewViewHeight;
		info.video_render = PreviewViewRender;
		obs_register_source(&info);
	}
	return obs_source_create_private("myobs_preview_view", "MyOBS preview", nullptr);
}

void Switcher::PreviewViewSet(obs_source_t *view, obs_source_t *base, const std::vector<PreviewOverlay> &list)
{
	std::vector<obs_source_t *> overlays;
	for (const PreviewOverlay &o : list)
		overlays.push_back(o.scene);
	auto *d = view ? static_cast<PreviewViewData *>(obs_obj_get_data(view)) : nullptr;
	if (!d)
		return;
	std::lock_guard<std::mutex> lock(d->m);
	if (d->base != base) {
		obs_source_release(d->base);
		d->base = base ? obs_source_get_ref(base) : nullptr;
	}
	if (d->overlays != overlays) {
		for (obs_source_t *s : d->overlays)
			obs_source_release(s);
		d->overlays.clear();
		for (obs_source_t *s : overlays)
			d->overlays.push_back(obs_source_get_ref(s));
	}
	d->t.clear();
	d->slide.clear();
	for (const PreviewOverlay &o : list) {
		d->t.push_back(o.t);
		d->slide.push_back(o.slide);
	}
}

/* mutex held (tick): the Preview input's scene and the previewed channels' scenes */
void Switcher::UpdatePreviewViewLocked()
{
	const int pv = preview_.load();
	obs_source_t *base = pv >= 0 && pv < (int)scenes_.size() ? obs_scene_get_source(scenes_[pv]) : nullptr;
	std::vector<PreviewOverlay> ov;
	int n = 0;
	const uint64_t now = tickNs_;
	for (int ch = 0; ch < kOverlayChannels; ch++) {
		const int i = overlayPreview_[ch] ? IndexOf(overlayPreview_[ch]) : -1;
		obs_source_t *src = i >= 0 ? overlayPreview_[ch] : nullptr;
		/* on air (program or an overlay): the preview leaves its title / clip alone */
		auto onAir = [&](obs_source_t *x) {
			if (!x)
				return false;
			const int pg = program_.load();
			if (pg >= 0 && pg < (int)sources_.size() && sources_[pg] == x)
				return true;
			for (int c = 0; c < kOverlayChannels; c++)
				if (overlays_[c].content == x && (overlays_[c].on || mix_->OverlayDrawn(c)))
					return true;
			return false;
		};
		if (ovPvSrc_[ch] != src) { /* another input (or none): the old one's title back as it was */
			if (ovPvTitle_[ch] && ovPvSrc_[ch] && IndexOf(ovPvSrc_[ch]) >= 0 && !onAir(ovPvSrc_[ch])) {
				TitlePreviewPlay(ovPvSrc_[ch], false);
				TitleShow(ovPvSrc_[ch], true);
			}
			ovPvTitle_[ch] = false;
			ovPvSrc_[ch] = src;
			ovPvStart_[ch] = now;
			ovPvSeg_[ch] = -1;
		}
		if (i < 0) {
			overlayPreview_[ch] = nullptr;
			continue;
		}
		n++;
		/* the cycle: in (the channel's transition), held 2.5 s, out, 0.7 s empty; a title plays its In / Out */
		const OverlayState &st = overlays_[ch];
		const bool title = IsTitle(src);
		const double inMs = st.tr == OverlayTransition::Cut ? 0.0 : (double)st.ms;
		/* a clip: held for its whole length (it plays from its start) */
		const int64_t clipMs = !title && obs_source_media_get_state(src) != OBS_MEDIA_STATE_NONE ? obs_source_media_get_duration(src) : 0;
		const double outMs = std::max(title ? 1200.0 : 0.0, inMs), gapMs = 700.0;
		const double holdMs = clipMs > 0 ? std::clamp((double)clipMs - inMs - outMs, 2500.0, 120000.0) : 2500.0;
		const double cycle = inMs + holdMs + outMs + gapMs;
		const double ph = std::fmod((double)(now - ovPvStart_[ch]) / 1e6, cycle);
		const int seg = ph < inMs ? 0 : ph < inMs + holdMs ? 1 : ph < inMs + holdMs + outMs ? 2 : 3;
		float t = 1.0f;
		if (seg == 0)
			t = inMs > 0 ? (float)(ph / inMs) : 1.0f;
		else if (seg == 2)
			t = outMs > 0 && st.tr != OverlayTransition::Cut ? (float)(1.0 - (ph - inMs - holdMs) / outMs) : (title ? 1.0f : 0.0f);
		else if (seg == 3)
			t = 0.0f;
		const bool free = !onAir(src);
		const bool entering = seg != ovPvSeg_[ch] && (seg == 0 || (seg == 1 && ovPvSeg_[ch] != 0));
		if (seg != ovPvSeg_[ch] && free) {
			if (entering) {
				if (title) { /* its In plays, as on air */
					TitlePreviewPlay(src, true);
					TitleShow(src, true);
					ovPvTitle_[ch] = true;
				} else if (obs_source_media_get_state(src) != OBS_MEDIA_STATE_NONE) {
					obs_source_media_restart(src); /* a clip from its start */
				}
			} else if (seg == 2 && title) {
				TitleShow(src, false); /* its Out */
			} else if (seg == 3 && title) {
				TitlePreviewPlay(src, false);
			}
		}
		ovPvSeg_[ch] = seg;
		ov.push_back({obs_scene_get_source(scenes_[i]), std::clamp(t, 0.0f, 1.0f), st.tr == OverlayTransition::Slide});
	}
	previewCount_ = n;
	PreviewViewSet(previewView_, base, ov);
}

bool Switcher::OverlayPreview(int ch, int index, int op)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (ch < 0 || ch >= kOverlayChannels)
		return false;
	obs_source_t *want = index >= 0 && index < (int)sources_.size() ? sources_[index] : overlays_[ch].content;
	if (index >= (int)sources_.size())
		return false;
	const bool now = overlayPreview_[ch] != nullptr && (index < 0 || overlayPreview_[ch] == want);
	const bool on = op == 2 ? !now : op == 1;
	if (on && !want)
		return false; /* nothing to preview */
	overlayPreview_[ch] = on ? want : nullptr;
	int n = 0;
	for (obs_source_t *s : overlayPreview_)
		n += s ? 1 : 0;
	previewCount_ = n;
	return true;
}

int Switcher::OverlayPreviewInput(int ch) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return ch >= 0 && ch < kOverlayChannels && overlayPreview_[ch] ? IndexOf(overlayPreview_[ch]) : -1;
}

bool Switcher::AnyOverlayPreview() const
{
	return previewCount_.load() > 0;
}

void Switcher::TickCallback(void *data, float seconds)
{
	static_cast<Switcher *>(data)->tickSeconds_.store(seconds);
	static_cast<Switcher *>(data)->Tick();
}

void Switcher::Emit(Event::Kind kind)
{
	if (onEvent_)
		onEvent_({kind, program_.load(), preview_.load(), frame_});
}

// Engine thread, once per frame, before the frame is rendered. Command actions of this tick run after
// the lock is released (their handler may call the switcher).
void Switcher::Tick()
{
	std::vector<std::string> commands;
	std::function<void(const std::string &, uint64_t)> handler;
	uint64_t frame = 0;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		tickNs_ = os_gettime_ns();
		TickLocked();
		/* Preview changed (also by a CUT: the former program comes to Preview) */
		const int pv = preview_.load();
		obs_source_t *pvSrc = pv >= 0 && pv < (int)sources_.size() ? sources_[pv] : nullptr;
		if (pvSrc != lastPreview_) {
			FireLocked(IndexOf(lastPreview_), TriggerEvent::PreviewOut);
			FireLocked(pv, TriggerEvent::PreviewIn);
			lastPreview_ = pvSrc;
		}
		CheckOffAirLocked();
		RunDueLocked(); /* actions of events of this very tick without a delay: on this frame */
		UpdatePreviewViewLocked();
		commands.swap(commandsDue_);
		handler = onCommand_;
		frame = frame_;
		frameNow_ = frame_;
	}
	if (handler)
		for (const std::string &line : commands)
			handler(line, frame);
}

/* mutex held: the scheduled actions due on this tick (within half a frame: delays land on the nearest
 * frame), in time order, the same time in list order */
void Switcher::RunDueLocked()
{
	if (scheduled_.empty())
		return;
	const uint64_t now = tickNs_ + obs_get_frame_interval_ns() / 2;
	std::vector<Scheduled> due;
	for (auto it = scheduled_.begin(); it != scheduled_.end();)
		if (it->due <= now) {
			due.push_back(*it);
			it = scheduled_.erase(it);
		} else {
			++it;
		}
	std::stable_sort(due.begin(), due.end(), [](const Scheduled &a, const Scheduled &b) { return a.due < b.due; });
	for (const Scheduled &x : due)
		RunAction(x.action, x.self);
}

void Switcher::TickLocked()
{
	frame_++;
	CheckBaseSizesLocked();
	CheckMediaEnded();
	CheckTimers();
	RunDueLocked();

	/* titles that played their out animation in an overlay channel: the channel goes now */
	for (int ch = 0; ch < kOverlayChannels; ch++)
		if (titleOut_[ch] && --titleOut_[ch] == 0) {
			mix_->OverlayOut(ch, OverlayTransition::Cut, 1);
			if (!mix_->OverlayDrawn(ch))
				EmitOverlay(Event::Kind::OverlayGone, ch);
		}
	/* overlays: independent of the program transition; every request of this tick, in order */
	if (const uint32_t gone = mix_->AdvanceOverlays(TickSteps(tickSeconds_.load())))
		for (int ch = 0; ch < kOverlayChannels; ch++)
			if (gone & (1u << ch))
				EmitOverlay(Event::Kind::OverlayGone, ch);
	while (!overlayQueue_.empty()) {
		const OverlayRequest r = overlayQueue_.front();
		overlayQueue_.pop_front();
		RunOverlay(r);
	}
	for (int ch = 0; ch < kOverlayChannels; ch++)
		overlayDrawn_[ch] = mix_->OverlayDrawn(ch);

	if (stActive_) {
		StingerTick();
		return; /* the stinger takes its frames; requests wait (also the frame it ends on) */
	}
	{
		const float want = tbarWant_.exchange(-1.0f);
		if (want >= 0.0f) {
			/* a Preview chosen before the bar moved is what the bar takes (and the former Program comes back to
			 * Preview at the end, as after TAKE): Preview requests waiting at the front run first */
			if (!manual_ && !transitioning_)
				while (!queue_.empty() && queue_.front().kind == Request::Kind::Preview) {
					const Request r = queue_.front();
					queue_.pop_front();
					if (r.index >= 0 && r.index < (int)scenes_.size()) {
						preview_ = r.index;
						Emit(Event::Kind::Preview);
					}
				}
			TBarMove(want);
		}
	}
	if (manual_) {
		/* a switching request finishes the manual transition; Preview waits for it */
		if (queue_.empty() || queue_.front().kind == Request::Kind::Preview)
			return;
		const Request r = queue_.front();
		queue_.pop_front();
		uint32_t frames = 1;
		if (r.kind == Request::Kind::Fade || r.kind == Request::Kind::Merge) {
			obs_video_info ovi = {};
			if (obs_get_video_info(&ovi) && ovi.fps_den)
				frames = std::max<uint32_t>(1, (uint32_t)((uint64_t)r.ms * ovi.fps_num * (1.0f - fadeLevel_.load()) /
									    (1000ull * ovi.fps_den)));
		}
		mix_->SetRemaining(frames);
		ManualFinish(false); /* the automatic end below takes it over */
		return;
	}
	if (transitioning_) {
		/* a FADE keeps its length in time: frames the engine was late by advance it too (a loaded PC) */
		const bool done = mix_->Advance(TickSteps(tickSeconds_.load()));
		fadeLevel_ = mix_->FadeLevel();
		if (!done)
			return; /* fade running: requests wait */
		/* Fade finished: the former preview is on air, the former program goes to preview (vMix). */
		transitioning_ = false;
		const int old = program_;
		program_ = fadeTarget_;
		preview_ = old;
		fadeTarget_ = -1;
		if (endNew_ >= 0)
			FireEndLocked(endOld_, endNew_);
		Emit(Event::Kind::FadeEnd);
		return; /* the fade end takes this frame; the next request runs on the next one */
	}

	/* the program is a title playing its Out before the CUT / FADE that waits (Title Designer «wait for Out») */
	if (titleWait_) {
		if (--titleWait_ > 0)
			return;
		titleWaitDone_ = true;
	}
	/* the clip being taken was set on its start: the take waits (a few frames at most) until that frame is
	 * on screen - the program never shows its old still frame first */
	if (clipWait_) {
		const bool ready = clipWaitIndex_ >= 0 && clipWaitIndex_ < (int)sources_.size() && clip::FrameReady(sources_[clipWaitIndex_]);
		if (!ready && --clipWait_ > 0)
			return;
		clipWait_ = 0;
		clipWaitDone_ = true;
	}
	while (!queue_.empty()) {
		Request r = queue_.front();
		queue_.pop_front();
		if (r.kind == Request::Kind::Preview) {
			if (r.index >= 0 && r.index < (int)scenes_.size()) {
				preview_ = r.index;
				/* a clip put in Preview stands on the frame it will go on air with (vMix): an ended clip or
				 * «from the start» is set on its start now, not at the cut */
				if (r.index < (int)sources_.size() && r.index != program_)
					clip::PrepareAir(sources_[r.index], true);
				Emit(Event::Kind::Preview);
			}
			continue; /* preview is not on air, it does not use up the frame */
		}
		const int target = preview_;
		if (target < 0 || target >= (int)scenes_.size())
			continue;
		if (titleWaitDone_) {
			titleWaitDone_ = false;
		} else if (program_ >= 0 && program_ < (int)sources_.size() && target != program_ && r.kind != Request::Kind::Stinger &&
			   TitleWaitsOut(sources_[program_])) {
			if (const uint32_t outMs = TitleOutMs(sources_[program_])) {
				TitleShow(sources_[program_], false);
				titleWait_ = Frames(outMs) + 1;
				queue_.push_front(r);
				return;
			}
		}
		obs_source_t *scene = obs_scene_get_source(scenes_[target]);
		/* a clip going on air that has to jump (ended, «from the start» - also one still shown elsewhere, a
		 * screen, which gets no new «on air» from libobs): the jump is made now and the take waits until its
		 * start frame is on screen (at most 12 frames) - no flash of the old still frame */
		if (clipWaitDone_) {
			clipWaitDone_ = false;
		} else if (target != program_ && target < (int)sources_.size() && clip::IsClip(sources_[target]) &&
			   (clip::PrepareAir(sources_[target], false), !clip::FrameReady(sources_[target]))) {
			/* also when it was set on its start a moment ago (put in Preview with this very take) and the
			 * frame is not on screen yet */
			clipWait_ = 12;
			clipWaitIndex_ = target;
			queue_.push_front(r);
			return;
		}
		if (r.kind == Request::Kind::Stinger && r.index >= 0 && r.index < kStingerSlots && stingers_[r.index].clip) {
			const StingerSlot &sl = stingers_[r.index];
			obs_video_info ovi = {};
			stProgFps_ = obs_get_video_info(&ovi) && ovi.fps_den ? (double)ovi.fps_num / ovi.fps_den : 30.0;
			stClip_ = sl.clip;
			stTotal_ = std::max<uint32_t>(
				1, (uint32_t)std::ceil(stClip_->frames.size() * stProgFps_ / stClip_->fps - 1e-6));
			stCut_ = std::min<uint32_t>(stTotal_ - 1, (uint32_t)std::lround(sl.cutMs * stProgFps_ / 1000.0));
			stFrame_ = 0;
			stCutDone_ = false;
			stActive_ = true;
			transitioning_ = true;
			fadeTarget_ = target;
			mix_->SetStinger(stClip_, 0);
			stProgress_ = 0.0f;
			if (sl.audio)
				stingerSound_->Play(stClip_);
			/* automix: the outgoing sound fades out until the cut point */
			if (stCut_ > 0)
				bus_->SetPicture(nullptr, nullptr, std::max(cutRampMs_.load(), (uint32_t)(stCut_ * 1000.0 / stProgFps_)));
			Emit(Event::Kind::StingerStart);
						if (stCut_ == 0)
				StingerCut();
			break;
		}
		uint32_t frames = 0;
		const bool mixed = r.kind == Request::Kind::Fade || r.kind == Request::Kind::Merge;
		if (mixed && program_ >= 0 && target != program_) {
			obs_video_info ovi = {};
			if (obs_get_video_info(&ovi) && ovi.fps_den)
				frames = (uint32_t)((uint64_t)r.ms * ovi.fps_num / (1000ull * ovi.fps_den));
		}
		if (frames == 0) {
			mix_->Cut(scene);
			const int old = program_;
			program_ = target;
			preview_ = old >= 0 ? old : target;
			bus_->SetPicture(sources_[target], nullptr, cutRampMs_.load()); /* short, click-free */
			FireTriggers(old, target);
			FireEndLocked(old, target); /* a CUT is finished on its frame */
			Emit(Event::Kind::Cut);
					} else {
			mix_->StartFade(scene, frames, r.kind == Request::Kind::Merge ? MixTransition::Merge : MixTransition::Fade);
			if (r.kind == Request::Kind::Merge)
				StartMergeLocked(program_, target, r.ownMerge ? r.merge : mergeDefaults_);
			fadeTarget_ = target;
			transitioning_ = true;
			/* AFV sound crossfades with the picture */
			bus_->SetPicture(sources_[target], nullptr, std::max(cutRampMs_.load(), r.ms));
			FireTriggers(program_, target);
			Emit(Event::Kind::FadeStart);
					}
		break; /* one on-air change per frame */
	}
}

} // namespace myobs
