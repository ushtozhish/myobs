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

#include <algorithm>
#include <cmath>

#include <obs.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace myobs {

// Frames of engine time in one tick (the tick callback's seconds; more than 1 when the engine was late): a
// transition advanced by this keeps its length in time on a loaded PC. 1..30.
inline uint32_t TickSteps(float seconds)
{
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi) || !ovi.fps_den)
		return 1;
	const long n = std::lround((double)seconds * ovi.fps_num / ovi.fps_den);
	return (uint32_t)std::clamp(n, 1L, 30L);
}

struct StingerClip;

constexpr int kOverlayChannels = 4;
enum class OverlayTransition { Cut = 0, Fade = 1, Slide = 2 };
// Program transitions between A and B: Fade = crossfade; Merge = vMix «Merge»: the elements that are
// in both pictures (the same input, as the input itself or as a layer) move / zoom / crop / turn from
// where they are on Program to where they are on Preview; the rest crossfades. Nothing in common: a FADE.
enum class MixTransition { Fade = 0, Merge = 1 };

// MERGE settings (transition settings ⚙, or per command / hot key / MIDI binding).
enum class MergeEasing { Linear = 0, EaseInOut = 1, EaseOut = 2, Overshoot = 3 };
// what the elements in only one picture do: crossfade over the whole merge, cut at its start (the old
// ones gone, the new ones there), or dissolve after the move (the move takes the first 60 %)
enum class MergeUnmatched { Fade = 0, Cut = 1, After = 2 };
struct MergeOptions {
	MergeEasing easing = MergeEasing::EaseInOut;
	MergeUnmatched unmatched = MergeUnmatched::Fade;
	bool reorderFirst = false; // the matched elements take the Preview's z-order at once (else Program's)
};
const char *MergeEasingName(MergeEasing e);         // "linear" | "inout" | "out" | "overshoot"
const char *MergeUnmatchedName(MergeUnmatched u);   // "fade" | "cut" | "after"
bool MergeEasingFromName(const std::string &n, MergeEasing &out);
bool MergeUnmatchedFromName(const std::string &n, MergeUnmatched &out);
float MergeEase(MergeEasing e, float t); // t 0..1 -> eased (overshoot goes past 1 and back)

// One visible element of an input's picture: an input drawn as in its own scene (its fit), placed in the
// canvas. Geometry in canvas pixels: the centre of its visible (cropped) part, scale, rotation (degrees,
// clockwise) around that centre, crop of its content (content = w x h, the canvas), opacity.
struct MergeElement {
	obs_source_t *source = nullptr; // the input itself: identity and content (not referenced here)
	int fit = 0;                    // 0 fit, 1 fill, 2 stretch (Switcher::kFitKey)
	float w = 0.0f, h = 0.0f;       // content size (the canvas)
	float cx = 0.0f, cy = 0.0f;
	float sx = 1.0f, sy = 1.0f;
	float rot = 0.0f;
	float cropL = 0.0f, cropT = 0.0f, cropR = 0.0f, cropB = 0.0f;
	float opacity = 1.0f;
	// colour of the layers this element lies in (their «myobs_layer» sources holding a grade filter, innermost
	// first; not referenced here): drawn after the input's own grade, like the layer does outside MERGE
	std::vector<obs_source_t *> grades;
	float Area() const; // visible area in canvas px
};
// The merge plan (CPU, testable): which element of A matches which of B (the same input; the n-th
// occurrence with the n-th), and the drawing order. a / b = index in the lists, -1 = only in the other.
struct MergeItem {
	int a = -1, b = -1;
};
struct MergePlan {
	std::vector<MergeItem> items; // bottom first
	bool anyMatch = false;
};
// Order: the matched elements in Program's order (Preview's with reorderFirst); an element only in one
// picture lies right above the matched one below it there (leaving ones under arriving ones); a matched
// element that grows is lifted above every leaving element (it is drawn on top during the move).
MergePlan BuildMergePlan(const std::vector<MergeElement> &a, const std::vector<MergeElement> &b, const MergeOptions &o);
// Where every item is at level t (0..1): geometry and opacity (opacity 0 = not drawn).
MergeElement MergeItemAt(const MergePlan &plan, size_t i, const std::vector<MergeElement> &a, const std::vector<MergeElement> &b,
			 const MergeOptions &o, float t);

class ProgramMix {
public:
	ProgramMix();  // creates the source and puts it into output channel 0
	~ProgramMix(); // takes it out

	// Engine video thread (switcher tick).
	void Cut(obs_source_t *scene);
	void StartFade(obs_source_t *scene, uint32_t frames, MixTransition kind = MixTransition::Fade);
	bool Advance(uint32_t steps = 1); // once per frame (steps: frames passed, more when the engine was late); true when a running fade has just finished (B is now A)
	bool Fading() const { return b_ != nullptr; }
	// MERGE: the elements of both pictures, right after StartFade / StartManual with Merge (sources are
	// referenced while the merge runs). Without a match the merge draws as a FADE.
	void SetMergeElements(std::vector<MergeElement> a, std::vector<MergeElement> b, const MergeOptions &o);
	bool MergeMatched() const { return b_ && kind_ == MixTransition::Merge && plan_.anyMatch; }
	// Manual transition (T-bar): B comes in and stays at the level set (0..1) until FinishFade (B becomes
	// A) or CancelFade (B goes away, A stays). SetRemaining: a manual one finishes by itself over N frames.
	void StartManual(obs_source_t *scene, MixTransition kind = MixTransition::Fade);
	void SetLevel(float t);
	void FinishFade();
	void CancelFade();
	void SetRemaining(uint32_t frames);
	float FadeLevel() const { return b_ ? t_ : 0.0f; } // 0..1 of the running fade / merge (tests)

	// Stinger (engine video thread): its frame `index` is drawn over the program picture (under the
	// overlays) until ClearStinger(); the switcher cuts A to B under it at the cut point.
	void SetStinger(std::shared_ptr<const StingerClip> clip, int index);
	void ClearStinger();
	bool StingerOn() const { return stinger_ != nullptr; }

	// Overlays (engine video thread, switcher tick). In: the scene comes in over `frames` (its
	// content replaced if another one is there: the new one continues from the current state).
	// Out: goes out; the scene is released when it is gone.
	void OverlayIn(int ch, obs_source_t *scene, OverlayTransition tr, uint32_t frames);
	void OverlayOut(int ch, OverlayTransition tr, uint32_t frames);
	// Once per frame, before new requests; returns a bit per channel that has just gone out completely.
	uint32_t AdvanceOverlays(uint32_t steps = 1);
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
	void RenderStinger(uint32_t w, uint32_t h);
	bool EnsureGraphics();

	void SetA(obs_source_t *scene);
	void ClearMerge();
	bool RenderMerge(uint32_t w, uint32_t h);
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
	MixTransition kind_ = MixTransition::Fade;
	std::shared_ptr<const StingerClip> stinger_;
	int stingerIndex_ = -1;
	gs_texture_t *stingerTex_ = nullptr;
	const StingerClip *texClip_ = nullptr; // what stingerTex_ holds
	int texIndex_ = -1;
	gs_texrender_t *texA_ = nullptr;
	gs_texrender_t *texB_ = nullptr;
	gs_effect_t *effect_ = nullptr;
	/* merge */
	std::vector<MergeElement> ma_, mb_; // sources referenced
	MergeOptions mopt_;
	MergePlan plan_;
	struct Content {
		obs_source_t *source;
		gs_texrender_t *tr;
		std::vector<obs_source_t *> grades; /* the look: the input through these layer grades */
		gs_texrender_t *graded[2] = {nullptr, nullptr}; /* 16-bit float passes of the grades */
		gs_texture_t *out = nullptr;
	};
	std::vector<Content> content_; // a texture per input and look drawn by the merge (graphics thread)
	static void DestroyContent(Content &c);
};

} // namespace myobs
