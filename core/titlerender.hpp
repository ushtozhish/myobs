// MyOBS Title Designer on the engine: plays and draws a title document (titledoc.hpp) on the GPU.
// Used by the «Титр» source (titles.cpp) for titles that have a document (setting "doc_json").
//
// Timing: the In / Hold / Out phases run on the engine's frame clock - every video tick advances the
// time line by whole frame intervals (a late tick counts the frames it stands for), so a 0.5 s «in» at
// 50 fps is exactly 25 frames, each at its point of the curve.
// Drawing: every layer is drawn once into its own texture (shape, text from textraster, picture),
// its effects (outline, shadow, blur) are applied there, and it is placed on the title's canvas with its
// position, rotation, scale, anchor, crop and opacity; a layer's texture is made again only when its
// look changes (moving, fading, cropping, typewriter cost one draw). A group draws its layers into a
// canvas-sized texture, then is placed like a layer (crop, opacity, effects of the whole group).
#pragma once

#include "titledoc.hpp"

#include <obs.h>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace myobs {
namespace title {

class Engine {
public:
	explicit Engine(obs_source_t *self);
	~Engine();
	Engine(const Engine &) = delete;
	Engine &operator=(const Engine &) = delete;

	// the document (JSON); the same text again changes nothing
	void SetDoc(const std::string &json);
	// field values (key: field name in lower case, title::Lower); a change on air crossfades
	void SetFields(const std::map<std::string, std::string> &values);

	struct TickInfo {
		float seconds = 0.0f;
		bool active = false;          // on air (program / overlay)
		uint32_t cw = 1920, ch = 1080; // the canvas
		std::string timer, clock;     // {timer} / {clock} as shown now
		bool warn = false;            // the timer is in its warning time
		double timerLeft = -1.0;      // a countdown's time left 0..1 (bars of layers with timerBar), < 0 none
		uint32_t warnColor = 0xFF3C3CFF;
	};
	void Tick(const TickInfo &ti);
	void Render();

	void Show(bool in);
	bool Shown();
	uint32_t OutMs();   // the Out phase (what is left of it while it runs); 0 = none / hidden
	bool WaitOut();     // a CUT / FADE away waits for the Out
	int TakeEvents();   // Player::Appeared / Gone since the last call
	void Scrub(double t);        // the designer: show time t (< 0: back to playing)
	void PreviewPlay(bool on);   // the designer's ▶: plays as if on air
	bool PreviewPlaying();
	struct State {
		double t = 0.0;
		int phase = 0; // Player::Phase
		uint64_t frames = 0; // frames counted since it appeared
		bool visible = false;
	};
	State GetState();
	std::map<std::string, std::pair<double, double>> Sizes(); // layer id -> W, H as drawn (fitted)
	Doc GetDoc();

private:
	struct Impl;
	std::unique_ptr<Impl> d_;
};

} // namespace title
} // namespace myobs
