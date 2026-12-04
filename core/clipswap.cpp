#include "clipswap.hpp"

#include "clipcontrol.hpp"
#include "switcher.hpp"

#include <algorithm>
#include <cmath>

namespace myobs::clipswap {

Range Remap(long long in, long long out, double oldFps, double segStart, double segEnd, double newFps, long long newFrames)
{
	Range r;
	if (oldFps <= 0.0 || newFps <= 0.0 || newFrames <= 0)
		return r;
	const long long last = newFrames - 1;
	const double inSec = std::max(0LL, in) / oldFps;
	r.in = std::clamp((long long)std::llround((inSec - segStart) * newFps), 0LL, last);
	if (out < 0) {
		r.out = -1;
	} else {
		const double endSec = (out + 1) / oldFps;
		r.out = endSec >= segEnd - 0.5 / newFps ? -1 : std::clamp((long long)std::llround((endSec - segStart) * newFps) - 1, r.in, last);
	}
	if (r.out >= last)
		r.out = -1;
	return r;
}

bool Busy(obs_source_t *clip, const Switcher *sw, int index)
{
	if (!clip)
		return false;
	if (obs_source_active(clip))
		return true;
	const clip::Info info = clip::Get(clip);
	if (info.onAir || info.offAirPlay)
		return true;
	if (sw && index >= 0) {
		if (sw->Program() == index || sw->InOverlay(index))
			return true;
		if (sw->Transitioning() && sw->Preview() == index)
			return true;
	}
	return false;
}

void Apply(obs_source_t *clip, const std::string &file, Range r)
{
	obs_data_t *s = obs_source_get_settings(clip);
	obs_data_set_string(s, "file", file.c_str());
	obs_data_set_int(s, "in_frame", std::max(0LL, r.in));
	obs_data_set_int(s, "out_frame", r.out);
	obs_source_update(clip, s);
	obs_data_release(s);
	blog(LOG_INFO, "[MyOBS Encoder] clip '%s': source swapped for %s (in %lld, out %lld)", obs_source_get_name(clip), file.c_str(), r.in,
	     r.out);
}

Pending::~Pending()
{
	for (Swap &s : swaps_)
		obs_weak_source_release(s.clip);
}

bool Pending::Request(obs_source_t *clip, const std::string &file, Range r, const Switcher *sw, int index, const std::string &name)
{
	for (size_t i = 0; i < swaps_.size(); i++)
		if (obs_weak_source_references_source(swaps_[i].clip, clip)) {
			Drop(i);
			break;
		}
	if (!Busy(clip, sw, index)) {
		Apply(clip, file, r);
		return true;
	}
	Swap s;
	s.clip = obs_source_get_weak_source(clip);
	s.file = file;
	s.name = name;
	s.range = r;
	swaps_.push_back(s);
	blog(LOG_INFO, "[MyOBS Encoder] clip '%s' is on air: its source is swapped when it leaves the air", obs_source_get_name(clip));
	return false;
}

bool Pending::Waiting(obs_source_t *clip) const
{
	for (const Swap &s : swaps_)
		if (obs_weak_source_references_source(s.clip, clip))
			return true;
	return false;
}

std::vector<std::string> Pending::Names() const
{
	std::vector<std::string> n;
	for (const Swap &s : swaps_)
		n.push_back(s.name);
	return n;
}

void Pending::Drop(size_t i)
{
	obs_weak_source_release(swaps_[i].clip);
	swaps_.erase(swaps_.begin() + (std::ptrdiff_t)i);
}

} // namespace myobs::clipswap
