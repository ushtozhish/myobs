// MyOBS: what each part of the program costs the video card («Аналитика»: «Видеокарта: кто сколько берёт»).
//
// A Meter times its renders on the GPU with a timer inside a disjoint range of its own, read three frames
// later (never waits for the GPU), only while «Аналитика» is open (SetEnabled). libobs' timer ranges do not
// nest: one range at a time for the whole program (RangeOpen, shared with the keys' own timing); a render
// inside another measured render is counted in the outer one. Each meter also counts its renders per frame:
// the cost shown is one render × renders per frame. Graphics thread, except Snapshot / SetEnabled.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace myobs::gpu {

void SetEnabled(bool on);
bool Enabled();
bool &RangeOpen(); // graphics thread: a timer range is open now (no nesting)

class Meter {
public:
	explicit Meter(std::string name); // «3D-студия: …», «Плитки входов», …
	~Meter();
	Meter(const Meter &) = delete;
	Meter &operator=(const Meter &) = delete;
	void SetName(const std::string &name);
	void Begin(); // graphics thread, around one render
	void End();

	struct Impl;

private:
	Impl *d_;
};

struct Cost {
	std::string name;
	double gpuMs = -1.0;   // one render (-1: not measured yet)
	double renders = 0.0;  // renders per frame
	double perFrame = 0.0; // gpuMs × renders (meters of one name added up)
};
std::vector<Cost> Snapshot(); // the costliest first; meters not drawn lately are left out

} // namespace myobs::gpu
