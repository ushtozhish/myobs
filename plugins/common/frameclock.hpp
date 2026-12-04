/* The time of one video tick, exact.
 *
 * libobs hands video_tick the time since the last tick as a float of the frame interval truncated to
 * whole nanoseconds (29.97: 33366666 ns, not 33366666.67), times the frames it advanced. Summed up that
 * puts a clip's play head a hair before each frame boundary: after a second the clip showed one frame
 * twice and stayed a frame behind. When the tick is a whole number of project frames, this gives the
 * exact time of those frames (den / num, e.g. 1001 / 30000 s); any other tick is passed on as it is. */
#pragma once

#include <cmath>
#include <cstdint>

namespace myobs::frameclock {

inline double TickSeconds(float seconds, uint32_t fpsNum, uint32_t fpsDen)
{
	if (!fpsNum || !fpsDen || !(seconds > 0.0f))
		return seconds;
	const double frame = (double)fpsDen / (double)fpsNum;
	const double n = std::round((double)seconds / frame);
	if (n >= 1.0 && n <= 1000.0 && std::fabs((double)seconds - n * frame) < frame * 1e-4)
		return n * frame;
	return seconds;
}

/* what libobs passes for one frame of this rate (obs-video.c: util_mul_div64 interval, float seconds) */
inline float EngineTick(uint32_t fpsNum, uint32_t fpsDen, int frames = 1)
{
	const uint64_t ns = 1000000000ull * fpsDen / fpsNum;
	return (float)((double)(ns * (uint64_t)frames) / 1000000000.0);
}

} // namespace myobs::frameclock
