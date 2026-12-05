/* MyOBS virtual camera: NV12 pictures (plain C++, no Windows, unit-tested on CI).
 *
 * - ScaleNv12: any NV12 picture into another size, fitted with black bands (BT.709 limited black), bilinear;
 *   the camera modules use it when an application asks for another size than MyOBS sends.
 * - BgraToNv12: the placeholder (drawn in BGRA) into NV12, BT.709 limited range.
 * - CameraSize: the camera's size for the project's size and the setting «Как у проекта / 1280×720 / 1920×1080».
 * - Placeholder: «MyOBS — камера остановлена» in the program's look (Windows: drawn with GDI+; elsewhere the
 *   same colours without the text). */
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace myobs_vcam {

struct Plane {
	const uint8_t *y = nullptr, *uv = nullptr;
	uint32_t pitchY = 0, pitchUV = 0;
	uint32_t width = 0, height = 0;
};

struct OutPlane {
	uint8_t *y = nullptr, *uv = nullptr;
	uint32_t pitchY = 0, pitchUV = 0;
	uint32_t width = 0, height = 0;
};

/* a contiguous NV12 buffer of w×h (pitch = w) as planes */
Plane Nv12In(const uint8_t *data, uint32_t w, uint32_t h);
OutPlane Nv12Out(uint8_t *data, uint32_t w, uint32_t h);
inline size_t Nv12Bytes(uint32_t w, uint32_t h)
{
	return (size_t)w * h * 3 / 2;
}

/* src into dst, keeping the picture's shape (bands where the shapes differ); same size = a copy */
void ScaleNv12(const Plane &src, const OutPlane &dst);
/* the whole picture one colour (Y, U, V) */
void FillNv12(const OutPlane &dst, uint8_t y, uint8_t u, uint8_t v);
/* BT.709 limited range; w, h even */
void BgraToNv12(const uint8_t *bgra, uint32_t pitch, uint32_t w, uint32_t h, const OutPlane &dst);
void RgbToYuv709(uint8_t r, uint8_t g, uint8_t b, uint8_t &y, uint8_t &u, uint8_t &v);

/* want: 0 = the project's size (made smaller to fit 1920×1080 / 1080×1920), 720 or 1080 (16:9, or 9:16
 * for a vertical project); always even */
void CameraSize(uint32_t projectW, uint32_t projectH, uint32_t want, uint32_t &w, uint32_t &h);

/* the placeholder as NV12 (w×h, contiguous) */
std::vector<uint8_t> Placeholder(uint32_t w, uint32_t h);
/* the same in BGRA (for the demo's screenshot) */
std::vector<uint8_t> PlaceholderBgra(uint32_t w, uint32_t h);

} // namespace myobs_vcam
