// MyOBS program picture: our own transition source in output channel 0.
//
// Holds the input on air (A) and, during a FADE, the incoming one (B); blends them on the GPU.
// Everything happens on the engine video thread: the switcher changes the state in its tick and the
// source draws it in the same frame, so a change is frame-exact. The fade advances by frames.
// The source enumerates no children: the picture chain adds no sound to the output (sound goes
// through AudioBus). Inputs on air are activated explicitly as its active children.
//
// Overlays (like vMix): 4 channels drawn over the program, channel 1 lowest. Each holds an input's
// scene and comes in / goes out by CUT, FADE or SLIDE, advanced by frames in the same tick as the
// program fade - frame-exact. A second source, CleanSource(), draws the program without overlays
// (screens, multiview, a clean recording).
#pragma once

#include <obs.h>

#include <cstdint>

namespace myobs {

constexpr int kOverlayChannels = 4;
enum class OverlayTransition { Cut = 0, Fade = 1, Slide = 2 };

class ProgramMix {
public:
	ProgramMix();  // creates the source and puts it into output channel 0
	~ProgramMix(); // takes it out

	// Engine video thread (switcher tick).
	void Cut(obs_source_t *scene);
	void StartFade(obs_source_t *scene, uint32_t frames);
	bool Advance(); // once per frame; true when a running fade has just finished (B is now A)
	bool Fading() const { return b_ != nullptr; }

	// Overlays (engine video thread, switcher tick). In: the scene comes in over `frames` (its
	// content replaced if another one is there: the new one continues from the current state).
	// Out: goes out; the scene is released when it is gone.
	void OverlayIn(int ch, obs_source_t *scene, OverlayTransition tr, uint32_t frames);
	void OverlayOut(int ch, OverlayTransition tr, uint32_t frames);
	// Once per frame, before new requests; returns a bit per channel that has just gone out completely.
	uint32_t AdvanceOverlays();
	bool OverlayDrawn(int ch) const; // in, coming in or going out
	float OverlayLevel(int ch) const; // 0..1 (tests)
	obs_source_t *OverlayScene(int ch) const; // not referenced

	// The program without overlays (a private source, valid while this object lives).
	obs_source_t *CleanSource() const { return clean_; }

	// Called by the sources (video thread).
	void Render();
	void RenderBase();

private:
	struct Overlay {
		obs_source_t *scene = nullptr; // referenced, active child while drawn
		OverlayTransition tr = OverlayTransition::Cut;
		float t = 0.0f;    // 0 = out, 1 = fully in
		float step = 0.0f; // per frame
		int dir = 0;       // +1 coming in, -1 going out, 0 still
	};
	void RenderOverlays(uint32_t w, uint32_t h);
	bool EnsureGraphics();

	void SetA(obs_source_t *scene);
	void Activate(obs_source_t *scene);
	void Deactivate(obs_source_t *scene);

	obs_source_t *self_ = nullptr;
	obs_source_t *clean_ = nullptr;
	Overlay ov_[kOverlayChannels];
	gs_texrender_t *texO_ = nullptr;
	obs_source_t *a_ = nullptr; // referenced
	obs_source_t *b_ = nullptr; // referenced
	float t_ = 0.0f;
	float step_ = 0.0f;
	gs_texrender_t *texA_ = nullptr;
	gs_texrender_t *texB_ = nullptr;
	gs_effect_t *effect_ = nullptr;
};

} // namespace myobs
