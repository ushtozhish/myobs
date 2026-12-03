/* The frame path of the MyOBS NDI output without NDI itself (unit-tested in tests/ndi-tests.hpp):
 * planar pictures packed the way NDI wants them (planes one after the other in one buffer, one line
 * stride), sound planes packed with one channel stride, time stamps turned into NDI time codes. */
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace myobs::ndiframe {

/* NV12 (Y plane, then interleaved UV at half height) into one buffer with the Y line stride for both
 * planes. Returns the stride. */
inline uint32_t PackNv12(const uint8_t *y, uint32_t yStride, const uint8_t *uv, uint32_t uvStride, uint32_t width,
			 uint32_t height, std::vector<uint8_t> &out)
{
	const uint32_t stride = std::max(width, yStride);
	const uint32_t uvRows = (height + 1) / 2;
	out.resize((size_t)stride * (height + uvRows));
	uint8_t *dst = out.data();
	if (yStride == stride) {
		std::memcpy(dst, y, (size_t)stride * height);
	} else {
		for (uint32_t r = 0; r < height; r++)
			std::memcpy(dst + (size_t)r * stride, y + (size_t)r * yStride, width);
	}
	dst += (size_t)stride * height;
	for (uint32_t r = 0; r < uvRows; r++)
		std::memcpy(dst + (size_t)r * stride, uv + (size_t)r * uvStride, std::min({width + (width & 1), uvStride, stride}));
	return stride;
}

/* I420 (Y, U, V planes) into one buffer: Y with stride, U and V with stride / 2. Returns the Y stride. */
inline uint32_t PackI420(const uint8_t *y, uint32_t yStride, const uint8_t *u, uint32_t uStride, const uint8_t *v,
			 uint32_t vStride, uint32_t width, uint32_t height, std::vector<uint8_t> &out)
{
	uint32_t stride = std::max(width, yStride);
	stride += stride & 1;
	const uint32_t cs = stride / 2, cw = (width + 1) / 2, ch = (height + 1) / 2;
	out.resize((size_t)stride * height + (size_t)cs * ch * 2);
	uint8_t *dst = out.data();
	for (uint32_t r = 0; r < height; r++)
		std::memcpy(dst + (size_t)r * stride, y + (size_t)r * yStride, width);
	dst += (size_t)stride * height;
	for (uint32_t r = 0; r < ch; r++)
		std::memcpy(dst + (size_t)r * cs, u + (size_t)r * uStride, cw);
	dst += (size_t)cs * ch;
	for (uint32_t r = 0; r < ch; r++)
		std::memcpy(dst + (size_t)r * cs, v + (size_t)r * vStride, cw);
	return stride;
}

/* float planes (one per channel) into one buffer, channel after channel; returns the channel stride in
 * bytes. A missing plane is silence. */
inline int PackPlanarFloat(const uint8_t *const *planes, uint32_t channels, uint32_t frames, std::vector<float> &out)
{
	out.assign((size_t)channels * frames, 0.0f);
	for (uint32_t c = 0; c < channels; c++)
		if (planes[c])
			std::memcpy(out.data() + (size_t)c * frames, planes[c], (size_t)frames * sizeof(float));
	return (int)(frames * sizeof(float));
}

/* NDI time code (100 ns units) from an engine time stamp (ns); offset100ns ties the engine clock to the
 * time of day so picture and sound carry the same, real time code. */
inline int64_t Timecode(uint64_t timestampNs, int64_t offset100ns)
{
	return (int64_t)(timestampNs / 100) + offset100ns;
}

/* A/V sync of what the NDI output sends, from the time codes alone (what a receiver lines up by).
 * Picture and sound carry time codes of one clock (Timecode: the engine's frame and sound time stamps,
 * os_gettime_ns, plus one time-of-day offset) - never NDIlib's synthesized time code for one of them and a
 * count of samples for the other, which drifts apart (the drift seen in OBS with obs-ndi).
 * At every sound packet: offset = end of the sound timeline (its time code + its length) - end of the picture
 * timeline (last frame's time code + one frame). Averaged over windows of 1 s of picture; the first window is the
 * reference, drift = the latest window - the reference (max |drift| kept). Units: 100 ns. */
class AvSyncMeter {
public:
	void Reset() { *this = AvSyncMeter(); }

	void Video(int64_t timecode, int64_t frame100ns)
	{
		videoEnd_ = timecode + frame100ns;
		frame_ = frame100ns;
		if (windowStart_ < 0)
			windowStart_ = timecode;
		if (timecode - windowStart_ >= kWindow) {
			if (count_) {
				const double mean = sum_ / (double)count_;
				if (windows_ == 0)
					reference_ = mean;
				latest_ = mean;
				windows_++;
				const double d = mean - reference_;
				if (d * d > maxDrift_ * maxDrift_)
					maxDrift_ = d;
			}
			sum_ = 0;
			count_ = 0;
			windowStart_ = timecode;
		}
	}

	void Audio(int64_t timecode, uint32_t frames, uint32_t rate)
	{
		if (videoEnd_ < 0 || !rate)
			return;
		const int64_t end = timecode + (int64_t)frames * 10'000'000LL / (int64_t)rate;
		sum_ += (double)(end - videoEnd_);
		count_++;
	}

	bool Measured() const { return windows_ >= 2; }
	double OffsetMs() const { return latest_ / 1e4; }            // sound ahead (+) / behind (−) of the picture now
	double DriftMs() const { return (latest_ - reference_) / 1e4; } // change since the first second
	double MaxDriftMs() const { return maxDrift_ / 1e4; }
	double FrameMs() const { return frame_ / 1e4; }

private:
	static constexpr int64_t kWindow = 10'000'000; // 1 s
	int64_t videoEnd_ = -1, windowStart_ = -1, frame_ = 0;
	double sum_ = 0, reference_ = 0, latest_ = 0, maxDrift_ = 0;
	int64_t count_ = 0, windows_ = 0;
};

} // namespace myobs::ndiframe
