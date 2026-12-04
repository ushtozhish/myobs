// MyOBS: a clip's source swapped for its file in the working codec (MyOBS Encoder's result).
//
// The swap keeps every setting of the clip (play mode, loop, off-air rule, decoding, filters, colour,
// layers, triggers - they live on the source) and only changes the file and the in / out points, which
// are recomputed for the new file: it holds the source range [segStart, segEnd) at its own rate.
// A clip that is on air (program, a transition, an overlay, a layer on air, a screen) or plays off air
// is never touched: the swap waits and happens by itself when it has left the air. The old file stays.
#pragma once

#include <obs.h>

#include <string>
#include <vector>

namespace myobs {

class Switcher;

namespace clipswap {

struct Range {
	long long in = 0, out = -1; // -1 = to the end
};

/* the clip's in / out (frames of the old file at oldFps; out -1 = the end) in a new file of newFrames frames
 * at newFps that holds the old file's [segStart, segEnd) seconds */
Range Remap(long long in, long long out, double oldFps, double segStart, double segEnd, double newFps, long long newFrames);

/* the clip is seen or heard now: on air, in a transition, in an overlay, as a layer on air, on a screen,
 * or played off air (index: its input number in the switcher, -1 = unknown) */
bool Busy(obs_source_t *clip, const Switcher *sw, int index);

/* the new file and in / out, every other setting kept */
void Apply(obs_source_t *clip, const std::string &file, Range r);

/* swaps that wait for their clip to leave the air */
class Pending {
public:
	struct Swap {
		obs_weak_source_t *clip = nullptr;
		std::string file, name;
		Range range;
	};
	Pending() = default;
	~Pending();
	Pending(const Pending &) = delete;
	Pending &operator=(const Pending &) = delete;

	/* the swap at once when the clip is free (true), else it waits (false); a newer swap of the same clip replaces it */
	bool Request(obs_source_t *clip, const std::string &file, Range r, const Switcher *sw, int index, const std::string &name);
	/* every waiting swap whose clip is free now is done; indexOf: the clip's input number (-1 = unknown);
	 * returns the names of the clips swapped */
	template <class IndexOf> std::vector<std::string> Poll(const Switcher *sw, IndexOf indexOf)
	{
		std::vector<std::string> done;
		for (size_t i = 0; i < swaps_.size();) {
			obs_source_t *s = obs_weak_source_get_source(swaps_[i].clip);
			if (!s) { /* the clip was deleted */
				Drop(i);
				continue;
			}
			if (Busy(s, sw, indexOf(s))) {
				obs_source_release(s);
				i++;
				continue;
			}
			Apply(s, swaps_[i].file, swaps_[i].range);
			done.push_back(swaps_[i].name);
			obs_source_release(s);
			Drop(i);
		}
		return done;
	}
	size_t Count() const { return swaps_.size(); }
	bool Waiting(obs_source_t *clip) const;
	std::vector<std::string> Names() const;

private:
	void Drop(size_t i);
	std::vector<Swap> swaps_;
};

} // namespace clipswap
} // namespace myobs
