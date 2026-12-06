// Editing keys for a clip in PREVIEW, like editing programs (J / K / L, arrows, I / O, Home / End).
//
// One table shared by MyOBS and the other own tools (e.g. the encoder): the key (Qt PortableText, so
// QKeySequence(key, QKeySequence::PortableText) reads it), the command line it runs and what it does.
// Plain C++ (no Qt, no libobs). In MyOBS these are DEFAULT hot keys (Settings → Hotkeys can change them);
// the commands only ever touch the clip in Preview, never the program (core/clipkeys.hpp).
//
// Space is play / pause of the Preview clip («clip/jog toggle»), as in editing programs; since 0.12 CUT in MyOBS
// is Ctrl+Space (Ctrl = straight to air, as Ctrl+digit).
#pragma once

#include <vector>

namespace myobs::editkeys {

struct Key {
	const char *key;     // "J", "Shift+Left", "Alt+I" (Qt PortableText)
	const char *command; // "clip/jog back"
	const char *what;    // English, for lists and documentation
};

inline const std::vector<Key> &Defaults()
{
	static const std::vector<Key> keys = {
		{"Space", "clip/jog toggle", "Play / pause"},
		{"J", "clip/jog back", "Play backwards; again: faster (2×, 4×, 8×)"},
		{"K", "clip/jog stop", "Stop (pause)"},
		{"L", "clip/jog forward", "Play forward; again: faster (2×, 4×, 8×)"},
		{"Left", "clip/nudge -1", "One frame back"},
		{"Right", "clip/nudge 1", "One frame forward"},
		{"Shift+Left", "clip/nudge -10", "10 frames back"},
		{"Shift+Right", "clip/nudge 10", "10 frames forward"},
		{"I", "clip/mark in", "In point at the current frame"},
		{"O", "clip/mark out", "Out point at the current frame"},
		{"Alt+I", "clip/unmark in", "Remove the in point"},
		{"Alt+O", "clip/unmark out", "Remove the out point"},
		{"Home", "clip/goto in", "To the in point"},
		{"End", "clip/goto out", "To the out point"},
	};
	return keys;
}

// the shuttle speed after J (dir -1) or L (dir 1) at speed `now`: the first press 1×, again doubles up to 8×;
// the other key from a run first reverses to 1×
inline double NextJog(double now, int dir)
{
	if (dir == 0)
		return 0.0;
	if ((dir > 0 && now <= 0.0) || (dir < 0 && now >= 0.0))
		return dir;
	const double next = now * 2.0;
	return next > 8.0 ? 8.0 : next < -8.0 ? -8.0 : next;
}

} // namespace myobs::editkeys
