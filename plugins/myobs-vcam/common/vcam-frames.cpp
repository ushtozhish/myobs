#include "vcam-frames.hpp"
#include "vcam-protocol.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace myobs_vcam {

Plane Nv12In(const uint8_t *data, uint32_t w, uint32_t h)
{
	Plane p;
	p.y = data;
	p.uv = data + (size_t)w * h;
	p.pitchY = p.pitchUV = w;
	p.width = w;
	p.height = h;
	return p;
}

OutPlane Nv12Out(uint8_t *data, uint32_t w, uint32_t h)
{
	OutPlane p;
	p.y = data;
	p.uv = data + (size_t)w * h;
	p.pitchY = p.pitchUV = w;
	p.width = w;
	p.height = h;
	return p;
}

void FillNv12(const OutPlane &d, uint8_t y, uint8_t u, uint8_t v)
{
	for (uint32_t r = 0; r < d.height; r++)
		std::memset(d.y + (size_t)r * d.pitchY, y, d.width);
	for (uint32_t r = 0; r < d.height / 2; r++) {
		uint8_t *row = d.uv + (size_t)r * d.pitchUV;
		for (uint32_t c = 0; c < d.width / 2; c++) {
			row[2 * c] = u;
			row[2 * c + 1] = v;
		}
	}
}

namespace {

/* fixed point 16.16 source positions of every destination column / row (pixel centres) */
void Table(uint32_t srcN, uint32_t dstN, std::vector<uint32_t> &pos)
{
	pos.resize(dstN);
	const double k = (double)srcN / (double)dstN;
	for (uint32_t i = 0; i < dstN; i++) {
		double s = (i + 0.5) * k - 0.5;
		s = std::clamp(s, 0.0, (double)srcN - 1.0);
		pos[i] = (uint32_t)(s * 65536.0 + 0.5);
	}
}

/* one plane (channels interleaved: 1 for Y, 2 for UV), bilinear */
void ScalePlane(const uint8_t *src, uint32_t sp, uint32_t sw, uint32_t sh, uint8_t *dst, uint32_t dp, uint32_t dw, uint32_t dh,
		int ch)
{
	if (sw == dw && sh == dh) {
		for (uint32_t r = 0; r < dh; r++)
			std::memcpy(dst + (size_t)r * dp, src + (size_t)r * sp, (size_t)dw * ch);
		return;
	}
	std::vector<uint32_t> xs, ys;
	Table(sw, dw, xs);
	Table(sh, dh, ys);
	for (uint32_t r = 0; r < dh; r++) {
		const uint32_t y0 = ys[r] >> 16, fy = (ys[r] >> 8) & 0xFF;
		const uint32_t y1 = std::min(y0 + 1, sh - 1);
		const uint8_t *a = src + (size_t)y0 * sp, *b = src + (size_t)y1 * sp;
		uint8_t *o = dst + (size_t)r * dp;
		for (uint32_t c = 0; c < dw; c++) {
			const uint32_t x0 = xs[c] >> 16, fx = (xs[c] >> 8) & 0xFF;
			const uint32_t x1 = std::min(x0 + 1, sw - 1);
			for (int k = 0; k < ch; k++) {
				const uint32_t p00 = a[x0 * ch + k], p01 = a[x1 * ch + k], p10 = b[x0 * ch + k], p11 = b[x1 * ch + k];
				const uint32_t top = p00 * (256 - fx) + p01 * fx, bot = p10 * (256 - fx) + p11 * fx;
				o[c * ch + k] = (uint8_t)((top * (256 - fy) + bot * fy + 32768) >> 16);
			}
		}
	}
}

} // namespace

void ScaleNv12(const Plane &s, const OutPlane &d)
{
	if (!s.y || !d.y || s.width < 2 || s.height < 2 || d.width < 2 || d.height < 2)
		return;
	/* the picture fitted in the destination, even size and place */
	const double k = std::min((double)d.width / s.width, (double)d.height / s.height);
	uint32_t fw = std::min(d.width, (uint32_t)std::lround(s.width * k)) & ~1u;
	uint32_t fh = std::min(d.height, (uint32_t)std::lround(s.height * k)) & ~1u;
	fw = std::max(fw, 2u);
	fh = std::max(fh, 2u);
	const uint32_t ox = ((d.width - fw) / 2) & ~1u, oy = ((d.height - fh) / 2) & ~1u;
	if (fw != d.width || fh != d.height)
		FillNv12(d, 16, 128, 128);
	ScalePlane(s.y, s.pitchY, s.width, s.height, d.y + (size_t)oy * d.pitchY + ox, d.pitchY, fw, fh, 1);
	ScalePlane(s.uv, s.pitchUV, s.width / 2, s.height / 2, d.uv + (size_t)(oy / 2) * d.pitchUV + ox, d.pitchUV, fw / 2, fh / 2, 2);
}

void RgbToYuv709(uint8_t r, uint8_t g, uint8_t b, uint8_t &y, uint8_t &u, uint8_t &v)
{
	const double R = r / 255.0, G = g / 255.0, B = b / 255.0;
	const double Y = 0.2126 * R + 0.7152 * G + 0.0722 * B;
	const double Cb = (B - Y) / 1.8556, Cr = (R - Y) / 1.5748;
	y = (uint8_t)std::clamp(std::lround(16.0 + 219.0 * Y), 0l, 255l);
	u = (uint8_t)std::clamp(std::lround(128.0 + 224.0 * Cb), 0l, 255l);
	v = (uint8_t)std::clamp(std::lround(128.0 + 224.0 * Cr), 0l, 255l);
}

void BgraToNv12(const uint8_t *bgra, uint32_t pitch, uint32_t w, uint32_t h, const OutPlane &d)
{
	for (uint32_t r = 0; r < h; r += 2) {
		for (uint32_t c = 0; c < w; c += 2) {
			int su = 0, sv = 0;
			for (uint32_t dy = 0; dy < 2; dy++)
				for (uint32_t dx = 0; dx < 2; dx++) {
					const uint32_t rr = std::min(r + dy, h - 1), cc = std::min(c + dx, w - 1);
					const uint8_t *p = bgra + (size_t)rr * pitch + (size_t)cc * 4;
					uint8_t Y, U, V;
					RgbToYuv709(p[2], p[1], p[0], Y, U, V);
					if (rr < d.height && cc < d.width)
						d.y[(size_t)rr * d.pitchY + cc] = Y;
					su += U;
					sv += V;
				}
			if (r / 2 < d.height / 2 && c / 2 < d.width / 2) {
				uint8_t *uv = d.uv + (size_t)(r / 2) * d.pitchUV + c;
				uv[0] = (uint8_t)((su + 2) / 4);
				uv[1] = (uint8_t)((sv + 2) / 4);
			}
		}
	}
}

void CameraSize(uint32_t pw, uint32_t ph, uint32_t want, uint32_t &w, uint32_t &h)
{
	if (pw < 2 || ph < 2) {
		pw = 1920;
		ph = 1080;
	}
	const bool vertical = ph > pw;
	if (want == 720 || want == 1080) {
		const uint32_t lo = want, hi = want == 720 ? 1280 : 1920;
		w = vertical ? lo : hi;
		h = vertical ? hi : lo;
		return;
	}
	double k = 1.0;
	k = std::min(k, (double)kMaxSide / std::max(pw, ph));
	k = std::min(k, std::sqrt((double)kMaxPixels / ((double)pw * ph)));
	w = std::max(2u, (uint32_t)std::floor(pw * k) & ~1u);
	h = std::max(2u, (uint32_t)std::floor(ph * k) & ~1u);
	while ((uint64_t)w * h > kMaxPixels) { /* rounding */
		w -= 2;
		h = std::max(2u, (uint32_t)((uint64_t)ph * w / pw) & ~1u);
	}
}

std::vector<uint8_t> Placeholder(uint32_t w, uint32_t h)
{
	std::vector<uint8_t> out(Nv12Bytes(w, h));
	const std::vector<uint8_t> bgra = PlaceholderBgra(w, h);
	BgraToNv12(bgra.data(), w * 4, w, h, Nv12Out(out.data(), w, h));
	return out;
}

} // namespace myobs_vcam
