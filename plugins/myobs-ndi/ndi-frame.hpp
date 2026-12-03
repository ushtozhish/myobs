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

} // namespace myobs::ndiframe
