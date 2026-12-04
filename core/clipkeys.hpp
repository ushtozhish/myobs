// Editing keys on the clip in PREVIEW (core/editkeys.hpp has the default keys; the commands are registered in
// app/clips_ui.hpp). Every action works on the Preview clip only and never on air: a clip that is also on
// air (program, an overlay or a layer on air, a screen, an output) is left alone - Result::OnAir, the
// Preview seek bar shows a short note. Plain engine code (no Qt): the tests call it directly.
#pragma once

#include "clipcontrol.hpp"
#include "editkeys.hpp"
#include "switcher.hpp"

namespace myobs::clipkeys {

enum class Result { Done, NoClip, OnAir };

// the clip in Preview that the keys may touch (nullptr with the reason otherwise)
inline Result PreviewClip(const Switcher &sw, obs_source_t *&s)
{
	s = nullptr;
	const int pv = sw.Preview();
	obs_source_t *src = pv >= 0 && pv < sw.InputCount() ? sw.InputSource(pv) : nullptr;
	if (!clip::IsClip(src))
		return Result::NoClip;
	if (pv == sw.Program() || clip::Get(src).onAir)
		return Result::OnAir;
	s = src;
	return Result::Done;
}

enum class Jog { Back, Stop, Forward, Toggle };

// J / K / L and play / pause
inline Result DoJog(const Switcher &sw, Jog op)
{
	obs_source_t *s = nullptr;
	const Result r = PreviewClip(sw, s);
	if (r != Result::Done)
		return r;
	const clip::Info i = clip::Get(s);
	if (op == Jog::Toggle)
		op = i.shuttle != 0.0 || i.playing ? Jog::Stop : Jog::Toggle;
	switch (op) {
	case Jog::Back:
	case Jog::Forward:
		clip::Shuttle(s, editkeys::NextJog(i.shuttle, op == Jog::Back ? -1 : 1));
		break;
	case Jog::Stop:
		clip::Shuttle(s, 0.0); /* also ends an off-air play */
		if (clip::Get(s).playing) /* «keep playing» off air: it pauses */
			obs_source_media_play_pause(s, true);
		break;
	case Jog::Toggle: /* still: it plays (off air, until it goes on air) */
		obs_source_media_play_pause(s, false);
		break;
	}
	return Result::Done;
}

// ← / →: frames back / forward (the clip stands there)
inline Result Nudge(const Switcher &sw, long long frames)
{
	obs_source_t *s = nullptr;
	const Result r = PreviewClip(sw, s);
	if (r == Result::Done)
		clip::Step(s, frames);
	return r;
}

// I / O: the point at the current frame; Alt+I / Alt+O (clear = true): removed
inline Result Mark(const Switcher &sw, bool in, bool clear = false)
{
	obs_source_t *s = nullptr;
	const Result r = PreviewClip(sw, s);
	if (r != Result::Done)
		return r;
	const long long f = clear ? -1 : clip::Get(s).frame;
	if (in)
		clip::SetIn(s, f);
	else
		clip::SetOut(s, f);
	return Result::Done;
}

// Home / End: to the in / out point
inline Result GoTo(const Switcher &sw, bool in)
{
	obs_source_t *s = nullptr;
	const Result r = PreviewClip(sw, s);
	if (r != Result::Done)
		return r;
	const clip::Info i = clip::Get(s);
	clip::SeekFrame(s, in ? i.InFrame() : i.OutFrame());
	return Result::Done;
}

} // namespace myobs::clipkeys
