#include "switcher.hpp"

#include <util/platform.h>

#include <algorithm>
#include <cmath>

namespace myobs {

Switcher::Switcher()
{
	mix_ = std::make_unique<ProgramMix>();
	bus_ = std::make_unique<AudioBus>();
	obs_add_tick_callback(TickCallback, this);
}

Switcher::~Switcher()
{
	obs_remove_tick_callback(TickCallback, this);
	bus_.reset();
	mix_.reset();
	for (obs_scene_t *s : scenes_) {
		obs_source_dec_showing(obs_scene_get_source(s));
		obs_scene_release(s);
	}
}

int Switcher::AddInput(obs_source_t *source, const std::string &name)
{
	obs_scene_t *scene = obs_scene_create_private(name.c_str());
	obs_sceneitem_t *item = obs_scene_add(scene, source);
	// Fit the input to the canvas.
	obs_video_info ovi = {};
	if (item && obs_get_video_info(&ovi)) {
		obs_transform_info t = {};
		obs_sceneitem_get_info2(item, &t);
		t.bounds_type = OBS_BOUNDS_SCALE_INNER;
		t.bounds_alignment = OBS_ALIGN_CENTER;
		t.bounds.x = (float)ovi.base_width;
		t.bounds.y = (float)ovi.base_height;
		t.pos.x = t.pos.y = 0;
		obs_sceneitem_set_info2(item, &t);
	}
	// Every input is shown all the time (tiles / multiview), so async inputs always hold a current frame
	// and a CUT never meets an empty input.
	obs_source_inc_showing(obs_scene_get_source(scene));
	std::lock_guard<std::mutex> lock(mutex_);
	scenes_.push_back(scene);
	names_.push_back(name);
	sources_.push_back(source);
	triggers_.emplace_back();
	bus_->Add(source, 0x1, true); /* only Мастер-стрим; other buses are switched on by hand */
	const int index = (int)scenes_.size() - 1;
	if (index == 0) {
		queue_.push_back({Request::Kind::Preview, 0, 0});
		queue_.push_back({Request::Kind::Cut, 0, 0}); // first input goes to program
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
	bus_->Remove(sources_[index]);
	scenes_.erase(scenes_.begin() + index);
	names_.erase(names_.begin() + index);
	obs_source_t *gone = sources_[index];
	sources_.erase(sources_.begin() + index);
	triggers_.erase(triggers_.begin() + index);
	/* actions aimed at the removed input are dropped */
	for (auto &list : triggers_)
		for (Trigger &t : list)
			t.actions.erase(std::remove_if(t.actions.begin(), t.actions.end(),
						       [gone](const TriggerAction &a) { return a.target == gone; }),
					t.actions.end());
	scheduled_.erase(std::remove_if(scheduled_.begin(), scheduled_.end(),
					[gone](const Scheduled &x) { return x.self == gone || x.action.target == gone; }),
			 scheduled_.end());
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

/* engine thread, mutex held: «video ended» of inputs that have such triggers (a clip reports
 * OBS_MEDIA_STATE_ENDED; it fires once, again only after the clip played again) */
void Switcher::CheckMediaEnded()
{
	const uint64_t now = os_gettime_ns();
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
				for (const TriggerAction &a : t.actions)
					scheduled_.push_back({now + (uint64_t)(std::max(0.0, a.delaySec) * 1e9), a, s});
	}
}

int Switcher::IndexOf(obs_source_t *s) const
{
	for (size_t i = 0; i < sources_.size(); i++)
		if (sources_[i] == s)
			return (int)i;
	return -1;
}

/* engine thread, mutex held */
void Switcher::FireTriggers(int oldProgram, int newProgram)
{
	if (oldProgram == newProgram)
		return;
	const uint64_t now = os_gettime_ns();
	auto fire = [&](int index, TriggerEvent ev) {
		if (index < 0 || index >= (int)triggers_.size())
			return;
		for (const Trigger &t : triggers_[index])
			if (t.event == ev)
				for (const TriggerAction &a : t.actions)
					scheduled_.push_back({now + (uint64_t)(std::max(0.0, a.delaySec) * 1e9), a,
							      sources_[index]});
	};
	fire(oldProgram, TriggerEvent::OffAir);
	fire(newProgram, TriggerEvent::OnAir);
}

bool Switcher::FireInputTriggers(int index, TriggerEvent event)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < 0 || index >= (int)triggers_.size())
		return false;
	const uint64_t now = os_gettime_ns();
	for (const Trigger &t : triggers_[index])
		if (t.event == event)
			for (const TriggerAction &a : t.actions)
				scheduled_.push_back({now + (uint64_t)(std::max(0.0, a.delaySec) * 1e9), a, sources_[index]});
	return true;
}

/* engine thread, mutex held */
void Switcher::RunAction(const TriggerAction &a, obs_source_t *self)
{
	obs_source_t *target = a.target ? a.target : self;
	const int index = IndexOf(target);
	if (index < 0)
		return;
	switch (a.kind) {
	case TriggerAction::Kind::Volume: {
		const float level = a.level == TriggerAction::Level::Off       ? 0.0f
				    : a.level == TriggerAction::Level::Restore ? 1.0f
									   : (float)std::pow(10.0, a.db / 20.0);
		bus_->SetAutoLevel(target, level, (uint32_t)(std::max(0.0, a.rampSec) * 1000.0), a.fromSilence);
		break;
	}
	case TriggerAction::Kind::GoOnAir:
		queue_.push_back({Request::Kind::Preview, index, 0});
		queue_.push_back({a.transitionMs ? Request::Kind::Fade : Request::Kind::Cut, -1, a.transitionMs});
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
}

/* engine thread, mutex held: the channel's content in (in = true) or out */
void Switcher::OverlayGo(int ch, bool in)
{
	OverlayState &st = overlays_[ch];
	const uint32_t ramp = st.tr == OverlayTransition::Cut ? 10 : std::max<uint32_t>(10, st.ms);
	const uint32_t frames = st.tr == OverlayTransition::Cut ? 1 : Frames(st.ms);
	if (in) {
		const int index = IndexOf(st.content);
		if (index < 0)
			return;
		obs_source_t *scene = obs_scene_get_source(scenes_[index]);
		if (st.on && mix_->OverlayScene(ch) == scene)
			return; /* already on with this content */
		mix_->OverlayIn(ch, scene, st.tr, frames);
		st.on = true;
		bus_->SetOverlayPicture(ch, st.content, ramp);
		EmitOverlay(Event::Kind::OverlayIn, ch);
	} else {
		if (!st.on && !mix_->OverlayDrawn(ch))
			return;
		mix_->OverlayOut(ch, st.tr, frames);
		st.on = false;
		bus_->SetOverlayPicture(ch, nullptr, ramp);
		EmitOverlay(Event::Kind::OverlayOut, ch);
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

void Switcher::SetPreview(int index)
{
	std::lock_guard<std::mutex> lock(mutex_);
	queue_.push_back({Request::Kind::Preview, index, 0});
}

void Switcher::Cut()
{
	std::lock_guard<std::mutex> lock(mutex_);
	queue_.push_back({Request::Kind::Cut, -1, 0});
}

void Switcher::Fade(uint32_t ms)
{
	std::lock_guard<std::mutex> lock(mutex_);
	queue_.push_back({Request::Kind::Fade, -1, ms});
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

void Switcher::TickCallback(void *data, float)
{
	static_cast<Switcher *>(data)->Tick();
}

void Switcher::Emit(Event::Kind kind)
{
	if (onEvent_)
		onEvent_({kind, program_.load(), preview_.load(), frame_});
}

// Engine thread, once per frame, before the frame is rendered.
void Switcher::Tick()
{
	std::lock_guard<std::mutex> lock(mutex_);
	frame_++;
	CheckMediaEnded();
	if (!scheduled_.empty()) {
		const uint64_t now = os_gettime_ns();
		std::vector<Scheduled> due;
		for (auto it = scheduled_.begin(); it != scheduled_.end();)
			if (it->due <= now) {
				due.push_back(*it);
				it = scheduled_.erase(it);
			} else {
				++it;
			}
		for (const Scheduled &x : due)
			RunAction(x.action, x.self);
	}

	/* overlays: independent of the program transition; every request of this tick, in order */
	if (const uint32_t gone = mix_->AdvanceOverlays())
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

	if (transitioning_) {
		if (!mix_->Advance())
			return; /* fade running: requests wait */
		/* Fade finished: the former preview is on air, the former program goes to preview (vMix). */
		transitioning_ = false;
		const int old = program_;
		program_ = fadeTarget_;
		preview_ = old;
		fadeTarget_ = -1;
		Emit(Event::Kind::FadeEnd);
		return; /* the fade end takes this frame; the next request runs on the next one */
	}

	while (!queue_.empty()) {
		Request r = queue_.front();
		queue_.pop_front();
		if (r.kind == Request::Kind::Preview) {
			if (r.index >= 0 && r.index < (int)scenes_.size()) {
				preview_ = r.index;
				Emit(Event::Kind::Preview);
			}
			continue; /* preview is not on air, it does not use up the frame */
		}
		const int target = preview_;
		if (target < 0 || target >= (int)scenes_.size())
			continue;
		obs_source_t *scene = obs_scene_get_source(scenes_[target]);
		uint32_t frames = 0;
		if (r.kind == Request::Kind::Fade && program_ >= 0 && target != program_) {
			obs_video_info ovi = {};
			if (obs_get_video_info(&ovi) && ovi.fps_den)
				frames = (uint32_t)((uint64_t)r.ms * ovi.fps_num / (1000ull * ovi.fps_den));
		}
		if (frames == 0) {
			mix_->Cut(scene);
			const int old = program_;
			program_ = target;
			preview_ = old >= 0 ? old : target;
			bus_->SetPicture(sources_[target], nullptr, 10);
			FireTriggers(old, target);
			Emit(Event::Kind::Cut);
		} else {
			mix_->StartFade(scene, frames);
			fadeTarget_ = target;
			transitioning_ = true;
			/* AFV sound crossfades with the picture */
			bus_->SetPicture(sources_[target], nullptr, r.ms);
			FireTriggers(program_, target);
			Emit(Event::Kind::FadeStart);
		}
		break; /* one on-air change per frame */
	}
}

} // namespace myobs
