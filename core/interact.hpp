/* Interaction with a source that takes input (the browser input, obs-browser): where a point of a window
 * that shows the source lands in the source's own pixels.
 *
 * A window draws the source letterboxed into its physical pixels (cx × cy, the swap chain) - the same
 * maths here and in the drawing, so a click lands exactly where the operator sees it at any Windows
 * scaling (150 %: a Qt point is 1.5 physical pixels). Mouse and key events go to the source with
 * obs_source_send_mouse_* / obs_source_send_key_click; the modifier flags are libobs' INTERACT_*,
 * which obs-browser passes on to CEF as its EVENTFLAG_* (the same values). */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace myobs::interact {

/* where a picture of sw × sh lies in cx × cy (whole pixels): left, top, width, height */
struct Box {
	int x = 0, y = 0, w = 0, h = 0;
	bool Valid() const { return w > 0 && h > 0; }
};

inline Box Letterbox(uint32_t cx, uint32_t cy, uint32_t sw, uint32_t sh)
{
	Box b;
	if (!cx || !cy || !sw || !sh)
		return b;
	const double scale = std::min((double)cx / sw, (double)cy / sh);
	b.w = std::max(1, (int)(sw * scale));
	b.h = std::max(1, (int)(sh * scale));
	b.x = ((int)cx - b.w) / 2;
	b.y = ((int)cy - b.h) / 2;
	return b;
}

/* A point of the window in Qt's logical units (lx, ly) -> the source's pixel (x, y).
 * rx, ry: physical pixels per logical one (the swap chain cx × cy over the widget's logical size).
 * Returns false when the point is outside the picture (the bands); x, y are clamped to the picture
 * then (a drag that leaves the picture keeps going along its edge). */
inline bool ToSource(double lx, double ly, double rx, double ry, uint32_t cx, uint32_t cy, uint32_t sw, uint32_t sh,
		     int32_t &x, int32_t &y)
{
	const Box b = Letterbox(cx, cy, sw, sh);
	x = y = 0;
	if (!b.Valid())
		return false;
	const double px = lx * rx - b.x, py = ly * ry - b.y;
	const double fx = px * sw / b.w, fy = py * sh / b.h;
	x = (int32_t)std::clamp((int64_t)std::floor(fx), (int64_t)0, (int64_t)sw - 1);
	y = (int32_t)std::clamp((int64_t)std::floor(fy), (int64_t)0, (int64_t)sh - 1);
	return px >= 0 && py >= 0 && px < b.w && py < b.h;
}

/* libobs' INTERACT_* flags (obs-interaction.h), kept here so this header needs no libobs */
enum Flags : uint32_t {
	kCaps = 1,
	kShift = 1 << 1,
	kControl = 1 << 2,
	kAlt = 1 << 3,
	kMouseLeft = 1 << 4,
	kMouseMiddle = 1 << 5,
	kMouseRight = 1 << 6,
	kCommand = 1 << 7,
	kNumLock = 1 << 8,
	kKeyPad = 1 << 9,
};

} // namespace myobs::interact
