#include "keyer.hpp"
#include "aimatte.hpp"

#include "colorgrade.hpp"
#include "titledoc.hpp" /* Base64Encode / Base64Decode */
#include "gputime.hpp"

#include <graphics/graphics.h>
#include <graphics/vec2.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <util/platform.h>
#include <callback/calldata.h>
#include <callback/proc.h>

#include <algorithm>
#include <thread>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

#ifndef QT_TRANSLATE_NOOP
#define QT_TRANSLATE_NOOP(ctx, text) text
#endif

namespace myobs {

/* ---- maths (the CPU reference of the shader) ---- */

namespace {
constexpr float kKr = 0.2126f, kKg = 0.7152f, kKb = 0.0722f;

inline float Sat(float v)
{
	return std::clamp(v, 0.0f, 1.0f);
}

inline float Finite(float v, float fallback)
{
	return std::isfinite(v) ? v : fallback;
}

void RgbOf(float y, float cb, float cr, float out[3])
{
	const float r = y + 1.5748f * cr;
	const float b = y + 1.8556f * cb;
	out[0] = r;
	out[1] = (y - kKr * r - kKb * b) / kKg;
	out[2] = b;
}
} // namespace

void KeyYCbCr(const float rgb[3], float &y, float &cb, float &cr)
{
	y = kKr * rgb[0] + kKg * rgb[1] + kKb * rgb[2];
	cb = (rgb[2] - y) / 1.8556f;
	cr = (rgb[0] - y) / 1.5748f;
}

KeyParams MakeKeyParams(const Key &k)
{
	KeyParams p = {};
	p.mode = k.mode == KeyMode::Luma ? 1 : k.mode == KeyMode::Ai ? 2 : 0;
	for (int c = 0; c < 3; c++)
		p.scr[c] = Sat(Finite(k.screen[c], 0.0f));
	float y, cb, cr;
	KeyYCbCr(p.scr, y, cb, cr);
	const float len = std::sqrt(cb * cb + cr * cr);
	if (len > 1e-4f) {
		p.u[0] = cb / len;
		p.u[1] = cr / len;
		p.scrLen = len;
	} else { /* a grey "screen": no chroma to key on - everything stays */
		p.u[0] = p.u[1] = 0.0f;
		p.scrLen = 1.0f;
	}
	p.gain = std::clamp(Finite(k.gain, 1.0f), 0.0f, 4.0f);
	p.balance = std::clamp(Finite(k.balance, 0.7f), 0.0f, 2.0f);
	const float range = Sat(Finite(k.range, 0.12f));
	const float soft = std::max(Sat(Finite(k.softness, 0.7f)), 0.001f);
	p.hi = 1.0f - range;
	p.lo = p.hi - soft;
	p.clipBlack = Sat(Finite(k.clipBlack, 0.0f));
	p.clipWhite = Sat(Finite(k.clipWhite, 1.0f));
	if (p.clipWhite < p.clipBlack + 0.001f)
		p.clipWhite = std::min(p.clipBlack + 0.001f, 1.001f);
	p.spill = Sat(Finite(k.spill, 1.0f));
	p.spillLuma = std::clamp(Finite(k.spillLuma, 1.0f), 0.0f, 1.5f);
	p.noise = Sat(Finite(k.noise, 0.5f));
	/* the screen's strongest channel: what the plain subtraction takes away (green or blue screen) */
	const int dom = p.scr[1] >= p.scr[0] && p.scr[1] >= p.scr[2] ? 1 : (p.scr[2] >= p.scr[0] ? 2 : 0);
	for (int c = 0; c < 3; c++)
		p.dom[c] = c == dom ? 1.0f : 0.0f;
	p.domW = dom == 0 ? kKr : dom == 1 ? kKg : kKb;
	float tone[3];
	for (int c = 0; c < 3; c++)
		tone[c] = Sat(Finite(k.spillTone[c], 0.5f));
	float ty, tcb, tcr;
	KeyYCbCr(tone, ty, tcb, tcr);
	p.tone[0] = tcb / p.scrLen;
	p.tone[1] = tcr / p.scrLen;
	p.lumaSoft = std::max(Sat(Finite(k.lumaSoftness, 0.1f)), 0.001f);
	p.lumaLo = Sat(Finite(k.lumaThreshold, 0.5f)) - p.lumaSoft * 0.5f;
	p.lumaInvert = k.lumaInvert;
	return p;
}

float KeyMatte(const KeyParams &p, const float rgb[3])
{
	float y, cb, cr, a;
	KeyYCbCr(rgb, y, cb, cr);
	if (p.mode == 1) {
		a = Sat((y - p.lumaLo) / p.lumaSoft);
		if (p.lumaInvert)
			a = 1.0f - a;
	} else {
		const float along = cb * p.u[0] + cr * p.u[1];
		const float px = cb - along * p.u[0], py = cr - along * p.u[1];
		const float k = p.gain * (along - p.balance * std::sqrt(px * px + py * py)) / p.scrLen;
		a = 1.0f - Sat((k - p.lo) / (p.hi - p.lo));
	}
	return Sat((a - p.clipBlack) / (p.clipWhite - p.clipBlack));
}

void KeyPixel(const KeyParams &p, float a, const float rgb[3], float out[3])
{
	if (p.mode == 1) {
		for (int c = 0; c < 3; c++)
			out[c] = rgb[c];
		return;
	}
	/* The screen is taken out by the pixel's own coverage - the matte before shrink / grow, blur and masks
	 * (never below the key alpha: a holdout or a grown edge keeps its colour). By the shrunk alpha, an
	 * opaque edge lost a screen it never had: green below zero, a purple rim. «Spill suppression» sets how
	 * much: 0 leaves the pixel as it is, 1 takes the whole screen out:
	 *   rgb = ar·F + (1 − ar)·screen  →  (rgb − k(1 − ar)·screen) / (1 − k(1 − ar)) = F at k = 1 */
	const float ar = std::max(KeyMatte(p, rgb), std::clamp(a, 0.0f, 1.0f));
	const float sub = p.spill * (1.0f - ar);
	float C[3];
	for (int c = 0; c < 3; c++)
		C[c] = std::max(rgb[c] - sub * p.scr[c], 0.0f);
	float y, cb, cr;
	KeyYCbCr(C, y, cb, cr);
	const float along = cb * p.u[0] + cr * p.u[1];
	const float px = cb - along * p.u[0], py = cr - along * p.u[1];
	const float s = p.spill * std::max(0.0f, along - 0.5f * p.balance * std::sqrt(px * px + py * py));
	cb += s * (p.tone[0] - p.u[0]);
	cr += s * (p.tone[1] - p.u[1]);
	/* brightness: the chroma alone changed, so Y stays - what «luma compensation» 1 means. Less than 1
	 * goes toward the plain subtraction of the screen's own channel (darker, as a channel despill does). */
	if (p.spillLuma < 0.999f) {
		float dm = 0.0f, other = 0.0f;
		for (int c = 0; c < 3; c++) {
			const float v = std::max(C[c], 0.0f);
			if (p.dom[c] > 0.5f)
				dm = v;
			else
				other = std::max(other, v);
		}
		const float excess = p.spill * std::max(0.0f, dm - other);
		y -= (1.0f - p.spillLuma) * excess * p.domW;
	}
	RgbOf(y, cb, cr, C);
	const float top = std::max(1.0f, std::max(rgb[0], std::max(rgb[1], rgb[2])));
	for (int c = 0; c < 3; c++)
		out[c] = std::min(std::max(C[c], 0.0f) / std::max(1.0f - sub, 0.001f), top);
}

/* ---- masks ---- */

void KeySegmentPoint(const KeyPoint &a, const KeyPoint &b, float t, float &x, float &y)
{
	if (!a.curve && !b.curve) {
		x = a.x + (b.x - a.x) * t;
		y = a.y + (b.y - a.y) * t;
		return;
	}
	const float p0x = a.x, p0y = a.y;
	const float p1x = a.x + (a.curve ? a.outX : 0.0f), p1y = a.y + (a.curve ? a.outY : 0.0f);
	const float p2x = b.x + (b.curve ? b.inX : 0.0f), p2y = b.y + (b.curve ? b.inY : 0.0f);
	const float p3x = b.x, p3y = b.y;
	const float u = 1.0f - t;
	const float w0 = u * u * u, w1 = 3.0f * u * u * t, w2 = 3.0f * u * t * t, w3 = t * t * t;
	x = w0 * p0x + w1 * p1x + w2 * p2x + w3 * p3x;
	y = w0 * p0y + w1 * p1y + w2 * p2y + w3 * p3y;
}

std::vector<std::pair<float, float>> KeyMaskOutline(const KeyMask &m, int w, int h, float tolerancePx)
{
	std::vector<std::pair<float, float>> out;
	const size_t n = m.points.size();
	if (n < 3 || w <= 0 || h <= 0)
		return out;
	tolerancePx = std::max(tolerancePx, 0.01f);
	for (size_t i = 0; i < n; i++) {
		const KeyPoint &a = m.points[i], &b = m.points[(i + 1) % n];
		out.push_back({a.x * w, a.y * h});
		if (!a.curve && !b.curve)
			continue;
		/* the control polygon's length (pixels) decides the steps: error ~ L / steps², under the tolerance */
		const float c1x = (a.x + (a.curve ? a.outX : 0)) * w, c1y = (a.y + (a.curve ? a.outY : 0)) * h;
		const float c2x = (b.x + (b.curve ? b.inX : 0)) * w, c2y = (b.y + (b.curve ? b.inY : 0)) * h;
		const float len = std::hypot(c1x - a.x * w, c1y - a.y * h) + std::hypot(c2x - c1x, c2y - c1y) + std::hypot(b.x * w - c2x, b.y * h - c2y);
		const int steps = std::clamp((int)std::ceil(std::sqrt(len / tolerancePx)), 2, 1024);
		for (int s = 1; s < steps; s++) {
			float x, y;
			KeySegmentPoint(a, b, (float)s / steps, x, y);
			out.push_back({x * w, y * h});
		}
	}
	return out;
}

namespace {

/* box blur of one line (clamped ends), radius r, in place through a scratch line */
void BoxLine(float *data, int n, int stride, int r, std::vector<float> &tmp)
{
	tmp.resize((size_t)n);
	for (int i = 0; i < n; i++)
		tmp[(size_t)i] = data[(size_t)i * stride];
	auto at = [&](int i) { return tmp[(size_t)std::clamp(i, 0, n - 1)]; };
	double sum = 0.0;
	for (int j = -r; j <= r; j++)
		sum += at(j);
	const double norm = 1.0 / (2 * r + 1);
	for (int i = 0; i < n; i++) {
		data[(size_t)i * stride] = (float)(sum * norm);
		sum += at(i + r + 1) - at(i - r);
	}
}

/* feather: three box passes per axis ≈ a Gaussian; `width` = the 10-90 % width of the edge in pixels */
void Feather(std::vector<float> &px, int w, int h, float width)
{
	if (width < 0.75f)
		return;
	const float sigma = width / 2.5631f;
	const int r = std::max(1, (int)std::lround((std::sqrt(4.0f * sigma * sigma + 1.0f) - 1.0f) * 0.5f));
	std::vector<float> tmp;
	for (int pass = 0; pass < 3; pass++) {
		for (int y = 0; y < h; y++)
			BoxLine(&px[(size_t)y * w], w, 1, r, tmp);
		for (int x = 0; x < w; x++)
			BoxLine(&px[(size_t)x], h, w, r, tmp);
	}
}

} // namespace

void RasterKeyMask(const KeyMask &m, int w, int h, std::vector<float> &out)
{
	out.assign((size_t)std::max(0, w) * std::max(0, h), 0.0f);
	const auto poly = KeyMaskOutline(m, w, h);
	if (poly.size() >= 3) {
		/* even-odd scan conversion: 8 sub-scanlines per row, exact horizontal coverage of each span */
		constexpr int kSub = 8;
		const size_t n = poly.size();
		std::vector<float> xs;
		std::vector<float> acc((size_t)w + 2), diff((size_t)w + 2);
		for (int y = 0; y < h; y++) {
			std::fill(acc.begin(), acc.end(), 0.0f);
			std::fill(diff.begin(), diff.end(), 0.0f);
			for (int s = 0; s < kSub; s++) {
				const float sy = y + (s + 0.5f) / kSub;
				xs.clear();
				for (size_t i = 0; i < n; i++) {
					const auto &a = poly[i], &b = poly[(i + 1) % n];
					if ((a.second <= sy) == (b.second <= sy))
						continue;
					xs.push_back(a.first + (sy - a.second) * (b.first - a.first) / (b.second - a.second));
				}
				std::sort(xs.begin(), xs.end());
				for (size_t i = 0; i + 1 < xs.size(); i += 2) {
					const float x0 = std::clamp(xs[i], 0.0f, (float)w), x1 = std::clamp(xs[i + 1], 0.0f, (float)w);
					if (x1 <= x0)
						continue;
					const int i0 = (int)x0, i1 = (int)x1;
					const float wgt = 1.0f / kSub;
					if (i0 == i1) {
						acc[(size_t)i0] += (x1 - x0) * wgt;
						continue;
					}
					acc[(size_t)i0] += ((float)(i0 + 1) - x0) * wgt;
					diff[(size_t)i0 + 1] += wgt; /* whole pixels i0+1 .. i1-1 */
					diff[(size_t)i1] -= wgt;
					if (i1 < w)
						acc[(size_t)i1] += (x1 - (float)i1) * wgt;
				}
			}
			float run = 0.0f;
			float *row = &out[(size_t)y * w];
			for (int x = 0; x < w; x++) {
				run += diff[(size_t)x];
				row[x] = std::min(1.0f, acc[(size_t)x] + run);
			}
		}
		Feather(out, w, h, std::max(0.0f, Finite(m.feather, 0.0f)) * h / 1080.0f);
	}
	if (m.invert)
		for (float &v : out)
			v = 1.0f - v;
}

bool KeyHasMasks(const std::vector<KeyMask> &masks, MaskKind kind)
{
	for (const KeyMask &m : masks)
		if (m.enabled && m.kind == kind && m.points.size() >= 3)
			return true;
	return false;
}

void RasterKeyMasks(const std::vector<KeyMask> &masks, int w, int h, std::vector<float> &garbage, std::vector<float> &holdout)
{
	garbage.clear();
	holdout.clear();
	std::vector<float> one;
	for (const KeyMask &m : masks) {
		if (!m.enabled || m.points.size() < 3)
			continue;
		std::vector<float> &acc = m.kind == MaskKind::Holdout ? holdout : garbage;
		if (acc.empty())
			acc.assign((size_t)w * h, 0.0f);
		RasterKeyMask(m, w, h, one);
		if (m.subtract)
			for (size_t i = 0; i < acc.size(); i++)
				acc[i] *= 1.0f - one[i];
		else
			for (size_t i = 0; i < acc.size(); i++)
				acc[i] = std::max(acc[i], one[i]);
	}
}

/* ---- «Метки ИИ»: objects picked by clicks (Segment Anything) ---- */

bool KeyHasObjects(const std::vector<KeyObject> &objects)
{
	for (const KeyObject &o : objects)
		if (o.enabled && o.maskW && o.maskH && o.mask.size() == (size_t)o.maskW * o.maskH)
			return true;
	return false;
}

void RasterKeyObjects(const std::vector<KeyObject> &objects, int w, int h, std::vector<float> &keep, std::vector<float> &remove)
{
	keep.clear();
	remove.clear();
	if (w <= 0 || h <= 0)
		return;
	for (const KeyObject &o : objects) {
		if (!o.enabled || !o.maskW || !o.maskH || o.mask.size() != (size_t)o.maskW * o.maskH)
			continue;
		std::vector<float> &acc = o.remove ? remove : keep;
		if (acc.empty())
			acc.assign((size_t)w * h, 0.0f);
		/* the object's own mask resampled to the grid (bilinear) */
		const float sx = (float)o.maskW / w, sy = (float)o.maskH / h;
		for (int y = 0; y < h; y++) {
			const float fy = std::clamp((y + 0.5f) * sy - 0.5f, 0.0f, (float)(o.maskH - 1));
			const uint32_t y0 = (uint32_t)fy, y1 = std::min(y0 + 1, o.maskH - 1);
			const float ty = fy - y0;
			for (int x = 0; x < w; x++) {
				const float fx = std::clamp((x + 0.5f) * sx - 0.5f, 0.0f, (float)(o.maskW - 1));
				const uint32_t x0 = (uint32_t)fx, x1 = std::min(x0 + 1, o.maskW - 1);
				const float tx = fx - x0;
				const uint8_t *r0 = &o.mask[(size_t)y0 * o.maskW], *r1 = &o.mask[(size_t)y1 * o.maskW];
				const float v = ((r0[x0] * (1 - tx) + r0[x1] * tx) * (1 - ty) + (r1[x0] * (1 - tx) + r1[x1] * tx) * ty) / 255.0f;
				float &a = acc[(size_t)y * w + x];
				a = std::max(a, v);
			}
		}
	}
}

std::string EncodeKeyObjectMask(const std::vector<uint8_t> &mask)
{
	/* (value, run 1..255) pairs: a mask is long runs of 0 and 255 with a soft edge between */
	std::vector<uint8_t> rle;
	for (size_t i = 0; i < mask.size();) {
		const uint8_t v = mask[i];
		size_t n = 1;
		while (i + n < mask.size() && mask[i + n] == v && n < 255)
			n++;
		rle.push_back(v);
		rle.push_back((uint8_t)n);
		i += n;
	}
	return title::Base64Encode(rle);
}

std::vector<uint8_t> DecodeKeyObjectMask(const std::string &text, size_t size)
{
	const std::vector<uint8_t> rle = title::Base64Decode(text);
	std::vector<uint8_t> out;
	out.reserve(size);
	for (size_t i = 0; i + 1 < rle.size(); i += 2) {
		if (out.size() + rle[i + 1] > size)
			return {};
		out.insert(out.end(), rle[i + 1], rle[i]);
	}
	if (out.size() != size)
		return {};
	return out;
}

/* ---- presets ---- */

Key KeyPreset(int which)
{
	Key k;
	switch (which) {
	case 1:
		k.screen[0] = 0.15f;
		k.screen[1] = 0.28f;
		k.screen[2] = 0.75f;
		break;
	case 2:
		k.mode = KeyMode::Luma;
		k.lumaThreshold = 0.85f;
		k.lumaSoftness = 0.15f;
		k.lumaInvert = true;
		break;
	case 3:
		k.mode = KeyMode::Luma;
		k.lumaThreshold = 0.12f;
		k.lumaSoftness = 0.12f;
		k.lumaInvert = false;
		break;
	default:
		break;
	}
	return k;
}

const char *KeyPresetName(int which)
{
	switch (which) {
	case 1:
		return QT_TRANSLATE_NOOP("Core", "Blue screen");
	case 2:
		return QT_TRANSLATE_NOOP("Core", "Luma: white background");
	case 3:
		return QT_TRANSLATE_NOOP("Core", "Luma: black background");
	default:
		return QT_TRANSLATE_NOOP("Core", "Green screen");
	}
}

/* ---- settings ---- */

obs_data_t *KeyToData(const Key &k)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_int(d, "mode", (int)k.mode);
	obs_data_set_int(d, "ai_quality", k.aiQuality);
	obs_data_set_bool(d, "bypass", k.bypass);
	const char *sc[3] = {"screen_r", "screen_g", "screen_b"}, *tc[3] = {"tone_r", "tone_g", "tone_b"};
	for (int c = 0; c < 3; c++) {
		obs_data_set_double(d, sc[c], k.screen[c]);
		obs_data_set_double(d, tc[c], k.spillTone[c]);
	}
	obs_data_set_double(d, "range", k.range);
	obs_data_set_double(d, "softness", k.softness);
	obs_data_set_double(d, "gain", k.gain);
	obs_data_set_double(d, "balance", k.balance);
	obs_data_set_double(d, "spill", k.spill);
	obs_data_set_double(d, "spill_luma", k.spillLuma);
	obs_data_set_double(d, "noise", k.noise);
	obs_data_set_double(d, "luma_threshold", k.lumaThreshold);
	obs_data_set_double(d, "luma_softness", k.lumaSoftness);
	obs_data_set_bool(d, "luma_invert", k.lumaInvert);
	obs_data_set_double(d, "clip_black", k.clipBlack);
	obs_data_set_double(d, "clip_white", k.clipWhite);
	obs_data_set_double(d, "choke", k.choke);
	obs_data_set_double(d, "blur", k.blur);
	obs_data_array_t *masks = obs_data_array_create();
	for (const KeyMask &m : k.masks) {
		obs_data_t *o = obs_data_create();
		obs_data_set_string(o, "name", m.name.c_str());
		obs_data_set_int(o, "kind", (int)m.kind);
		obs_data_set_bool(o, "enabled", m.enabled);
		obs_data_set_bool(o, "invert", m.invert);
		obs_data_set_bool(o, "subtract", m.subtract);
		obs_data_set_double(o, "feather", m.feather);
		obs_data_array_t *pts = obs_data_array_create();
		for (const KeyPoint &p : m.points) {
			obs_data_t *q = obs_data_create();
			obs_data_set_double(q, "x", p.x);
			obs_data_set_double(q, "y", p.y);
			obs_data_set_double(q, "ix", p.inX);
			obs_data_set_double(q, "iy", p.inY);
			obs_data_set_double(q, "ox", p.outX);
			obs_data_set_double(q, "oy", p.outY);
			obs_data_set_bool(q, "curve", p.curve);
			obs_data_array_push_back(pts, q);
			obs_data_release(q);
		}
		obs_data_set_array(o, "points", pts);
		obs_data_array_release(pts);
		obs_data_array_push_back(masks, o);
		obs_data_release(o);
	}
	obs_data_set_array(d, "masks", masks);
	obs_data_array_release(masks);
	/* «Метки ИИ»: the objects, their points and their masks */
	obs_data_array_t *objs = obs_data_array_create();
	for (const KeyObject &ob : k.objects) {
		obs_data_t *o = obs_data_create();
		obs_data_set_string(o, "name", ob.name.c_str());
		obs_data_set_bool(o, "remove", ob.remove);
		obs_data_set_bool(o, "enabled", ob.enabled);
		obs_data_array_t *pts = obs_data_array_create();
		for (const KeyMark &p : ob.marks) {
			obs_data_t *q = obs_data_create();
			obs_data_set_double(q, "x", p.x);
			obs_data_set_double(q, "y", p.y);
			obs_data_set_bool(q, "positive", p.positive);
			obs_data_array_push_back(pts, q);
			obs_data_release(q);
		}
		obs_data_set_array(o, "marks", pts);
		obs_data_array_release(pts);
		if (ob.maskW && ob.maskH && ob.mask.size() == (size_t)ob.maskW * ob.maskH) {
			obs_data_set_int(o, "mask_w", ob.maskW);
			obs_data_set_int(o, "mask_h", ob.maskH);
			obs_data_set_string(o, "mask", EncodeKeyObjectMask(ob.mask).c_str());
		}
		obs_data_array_push_back(objs, o);
		obs_data_release(o);
	}
	obs_data_set_array(d, "objects", objs);
	obs_data_array_release(objs);
	return d;
}

Key KeyFromData(obs_data_t *d)
{
	Key k;
	if (!d)
		return k;
	auto num = [](obs_data_t *o, const char *n, float def) {
		const float v = obs_data_has_user_value(o, n) ? (float)obs_data_get_double(o, n) : def;
		return std::isfinite(v) ? v : def;
	};
	{
		const long long mode = obs_data_get_int(d, "mode");
		k.mode = mode == 1 ? KeyMode::Luma : mode == 2 ? KeyMode::Ai : KeyMode::Chroma;
		k.aiQuality = obs_data_has_user_value(d, "ai_quality") ? (int)std::clamp<long long>(obs_data_get_int(d, "ai_quality"), 0, 2) : 1;
	}
	k.bypass = obs_data_get_bool(d, "bypass");
	const char *sc[3] = {"screen_r", "screen_g", "screen_b"}, *tc[3] = {"tone_r", "tone_g", "tone_b"};
	for (int c = 0; c < 3; c++) {
		k.screen[c] = Sat(num(d, sc[c], k.screen[c]));
		k.spillTone[c] = Sat(num(d, tc[c], k.spillTone[c]));
	}
	k.range = Sat(num(d, "range", k.range));
	k.softness = Sat(num(d, "softness", k.softness));
	k.gain = std::clamp(num(d, "gain", k.gain), 0.0f, 4.0f);
	k.balance = std::clamp(num(d, "balance", k.balance), 0.0f, 2.0f);
	k.spill = Sat(num(d, "spill", k.spill));
	k.spillLuma = std::clamp(num(d, "spill_luma", k.spillLuma), 0.0f, 1.5f);
	k.noise = Sat(num(d, "noise", k.noise));
	k.lumaThreshold = Sat(num(d, "luma_threshold", k.lumaThreshold));
	k.lumaSoftness = Sat(num(d, "luma_softness", k.lumaSoftness));
	k.lumaInvert = obs_data_get_bool(d, "luma_invert");
	k.clipBlack = Sat(num(d, "clip_black", k.clipBlack));
	k.clipWhite = Sat(num(d, "clip_white", k.clipWhite));
	k.choke = std::clamp(num(d, "choke", k.choke), -100.0f, 100.0f);
	k.blur = std::clamp(num(d, "blur", k.blur), 0.0f, 100.0f);
	obs_data_array_t *masks = obs_data_get_array(d, "masks");
	const size_t nm = masks ? obs_data_array_count(masks) : 0;
	for (size_t i = 0; i < nm; i++) {
		obs_data_t *o = obs_data_array_item(masks, i);
		KeyMask m;
		m.name = obs_data_get_string(o, "name");
		m.kind = obs_data_get_int(o, "kind") == 1 ? MaskKind::Holdout : MaskKind::Garbage;
		m.enabled = obs_data_has_user_value(o, "enabled") ? obs_data_get_bool(o, "enabled") : true;
		m.invert = obs_data_get_bool(o, "invert");
		m.subtract = obs_data_get_bool(o, "subtract");
		m.feather = std::clamp(num(o, "feather", 0.0f), 0.0f, 500.0f);
		obs_data_array_t *pts = obs_data_get_array(o, "points");
		const size_t np = pts ? obs_data_array_count(pts) : 0;
		for (size_t j = 0; j < np; j++) {
			obs_data_t *q = obs_data_array_item(pts, j);
			KeyPoint p;
			p.x = std::clamp(num(q, "x", 0.0f), -4.0f, 5.0f);
			p.y = std::clamp(num(q, "y", 0.0f), -4.0f, 5.0f);
			p.inX = std::clamp(num(q, "ix", 0.0f), -8.0f, 8.0f);
			p.inY = std::clamp(num(q, "iy", 0.0f), -8.0f, 8.0f);
			p.outX = std::clamp(num(q, "ox", 0.0f), -8.0f, 8.0f);
			p.outY = std::clamp(num(q, "oy", 0.0f), -8.0f, 8.0f);
			p.curve = obs_data_get_bool(q, "curve");
			m.points.push_back(p);
			obs_data_release(q);
		}
		obs_data_array_release(pts);
		k.masks.push_back(std::move(m));
		obs_data_release(o);
	}
	obs_data_array_release(masks);
	obs_data_array_t *objs = obs_data_get_array(d, "objects");
	const size_t no = objs ? obs_data_array_count(objs) : 0;
	for (size_t i = 0; i < no; i++) {
		obs_data_t *o = obs_data_array_item(objs, i);
		KeyObject ob;
		ob.name = obs_data_get_string(o, "name");
		ob.remove = obs_data_get_bool(o, "remove");
		ob.enabled = obs_data_has_user_value(o, "enabled") ? obs_data_get_bool(o, "enabled") : true;
		obs_data_array_t *pts = obs_data_get_array(o, "marks");
		const size_t np = pts ? obs_data_array_count(pts) : 0;
		for (size_t j = 0; j < np; j++) {
			obs_data_t *q = obs_data_array_item(pts, j);
			KeyMark p;
			p.x = Sat(num(q, "x", 0.5f));
			p.y = Sat(num(q, "y", 0.5f));
			p.positive = obs_data_has_user_value(q, "positive") ? obs_data_get_bool(q, "positive") : true;
			ob.marks.push_back(p);
			obs_data_release(q);
		}
		obs_data_array_release(pts);
		const long long mw = obs_data_get_int(o, "mask_w"), mh = obs_data_get_int(o, "mask_h");
		if (mw > 0 && mh > 0 && mw <= 8192 && mh <= 8192) {
			ob.mask = DecodeKeyObjectMask(obs_data_get_string(o, "mask"), (size_t)mw * mh);
			if (!ob.mask.empty()) {
				ob.maskW = (uint32_t)mw;
				ob.maskH = (uint32_t)mh;
			}
		}
		k.objects.push_back(std::move(ob));
		obs_data_release(o);
	}
	obs_data_array_release(objs);
	return k;
}

std::string KeyToJson(const Key &k)
{
	obs_data_t *d = KeyToData(k);
	std::string s = obs_data_get_json(d);
	obs_data_release(d);
	return s;
}

Key KeyFromJson(const std::string &json)
{
	obs_data_t *d = obs_data_create_from_json(json.c_str());
	Key k = KeyFromData(d);
	obs_data_release(d);
	return k;
}

/* ---- the filter ---- */

namespace {

const char *kKeyEffect = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform texture2d mtex;
uniform texture2d mask_tex;
uniform float2 texel;
uniform int radius;
uniform float grow;
uniform float sigma;
uniform float mode;
uniform float3 scr;
uniform float2 dir_u;
uniform float scr_len;
uniform float gain;
uniform float bal;
uniform float klo;
uniform float khi;
uniform float clip_b;
uniform float clip_w;
uniform float spill;
uniform float spill_luma;
uniform float noise;
uniform float3 dom;
uniform float dom_w;
uniform float2 tone;
uniform float luma_lo;
uniform float luma_soft;
uniform float luma_inv;

sampler_state linSampler {
	Filter   = Linear;
	AddressU = Clamp;
	AddressV = Clamp;
};

sampler_state ptSampler {
	Filter   = Point;
	AddressU = Clamp;
	AddressV = Clamp;
};

struct VertData {
	float4 pos : POSITION;
	float2 uv  : TEXCOORD0;
};

VertData VSDefault(VertData v_in)
{
	VertData vert_out;
	vert_out.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);
	vert_out.uv = v_in.uv;
	return vert_out;
}

float enc1(float u)
{
	float a = abs(u);
	float e = (a <= 0.0031308) ? (12.92 * a) : (1.055 * pow(a, 1.0 / 2.4) - 0.055);
	return (u < 0.0) ? -e : e;
}

float dec1(float u)
{
	float a = abs(u);
	float d = (a <= 0.04045) ? (a / 12.92) : pow((a + 0.055) / 1.055, 2.4);
	return (u < 0.0) ? -d : d;
}

float3 enc3(float3 v)
{
	return float3(enc1(v.x), enc1(v.y), enc1(v.z));
}

float3 dec3(float3 v)
{
	return float3(dec1(v.x), dec1(v.y), dec1(v.z));
}

float3 unpremul(float4 c)
{
	return (c.a > 0.0) ? (c.rgb / c.a) : float3(0.0, 0.0, 0.0);
}

float3 ycc(float3 c)
{
	float y = dot(c, float3(0.2126, 0.7152, 0.0722));
	return float3(y, (c.b - y) / 1.8556, (c.r - y) / 1.5748);
}

float3 rgb_of(float3 v)
{
	float r = v.x + 1.5748 * v.z;
	float b = v.x + 1.8556 * v.y;
	float g = (v.x - 0.2126 * r - 0.0722 * b) / 0.7152;
	return float3(r, g, b);
}

float matte_of(float3 g)
{
	float3 v = ycc(g);
	float a;
	if (mode > 0.5) {
		a = saturate((v.x - luma_lo) / luma_soft);
		if (luma_inv > 0.5)
			a = 1.0 - a;
	} else {
		float along = dot(v.yz, dir_u);
		float2 pv = v.yz - along * dir_u;
		float k = gain * (along - bal * length(pv)) / scr_len;
		a = 1.0 - saturate((k - klo) / (khi - klo));
	}
	return saturate((a - clip_b) / (clip_w - clip_b));
}

/* The masks are put into the matte by a pass of their own (technique Mask), so the passes that draw
 * the picture sample two textures at most: a pass of three (picture, matte, masks) drew nothing at
 * all on the Direct3D software renderer, and an unbound texture is never sampled either (1x1 zeros
 * stand for «no masks»). */
float key_alpha(float2 uv)
{
	return mtex.Sample(linSampler, uv).r;
}

float4 PSMask(VertData v_in) : TARGET
{
	float a = mtex.Sample(linSampler, v_in.uv).r;
	float4 mk = mask_tex.Sample(linSampler, v_in.uv);
	float m = max(a * (1.0 - mk.r), mk.g);
	/* «Метки ИИ»: blue = objects kept, alpha = 1 − objects removed */
	m = max(m, mk.b) * mk.a;
	return float4(m, m, m, 1.0);
}

/* the colour the matte is taken from: the pixel, or the pixel with its two neighbours half a texel
 * away (2:1:1) - the compression noise of a camera or a stream does not reach the edge then */
float3 key_source(float2 uv)
{
	float4 c0 = image.Sample(ptSampler, uv);
	float3 g = enc3(unpremul(c0));
	if (noise <= 0.0)
		return g;
	float4 c1 = image.Sample(linSampler, uv + float2(texel.x * 0.5, 0.0));
	float4 c2 = image.Sample(linSampler, uv + float2(0.0, texel.y * 0.5));
	float3 avg = (g * 2.0 + enc3(unpremul(c1)) + enc3(unpremul(c2))) * 0.25;
	return lerp(g, avg, noise);
}

float4 PSMatte(VertData v_in) : TARGET
{
	float m = matte_of(key_source(v_in.uv));
	return float4(m, m, m, 1.0);
}

float4 PSMorph(VertData v_in) : TARGET
{
	float m = mtex.SampleLevel(ptSampler, v_in.uv, 0).r;
	for (int i = 1; i <= radius; i++) {
		float a = mtex.SampleLevel(ptSampler, v_in.uv + texel * float(i), 0).r;
		float b = mtex.SampleLevel(ptSampler, v_in.uv - texel * float(i), 0).r;
		if (grow > 0.0)
			m = max(m, max(a, b));
		else
			m = min(m, min(a, b));
	}
	return float4(m, m, m, 1.0);
}

float4 PSBlur(VertData v_in) : TARGET
{
	float sum = mtex.SampleLevel(ptSampler, v_in.uv, 0).r;
	float wsum = 1.0;
	for (int i = 1; i <= radius; i++) {
		float fi = float(i);
		float w = exp(-0.5 * fi * fi / (sigma * sigma));
		sum += w * (mtex.SampleLevel(ptSampler, v_in.uv + texel * fi, 0).r + mtex.SampleLevel(ptSampler, v_in.uv - texel * fi, 0).r);
		wsum += 2.0 * w;
	}
	float m = sum / wsum;
	return float4(m, m, m, 1.0);
}

float3 key_colour(float3 g, float a)
{
	if (mode > 0.5)
		return g;
	/* screen subtraction by the pixel's own coverage (the matte before shrink / grow, blur and masks, never
	 * below the key alpha), as much as «spill suppression» says - KeyPixel explains it */
	float ar = max(matte_of(g), saturate(a));
	float sub = spill * (1.0 - ar);
	float3 cc = max(g - sub * scr, float3(0.0, 0.0, 0.0));
	float3 v = ycc(cc);
	float along = dot(v.yz, dir_u);
	float2 pv = v.yz - along * dir_u;
	float s = spill * max(0.0, along - 0.5 * bal * length(pv));
	v.yz = v.yz + s * (tone - dir_u);
	/* the chroma alone changed, so the brightness stays («luma compensation» 1); less than 1 goes
	 * toward the plain subtraction of the screen's own channel, which darkens the pixel */
	if (spill_luma < 0.999) {
		float dm = dot(max(cc, float3(0.0, 0.0, 0.0)), dom);
		float3 rest = max(cc, float3(0.0, 0.0, 0.0)) * (float3(1.0, 1.0, 1.0) - dom);
		float other = max(rest.r, max(rest.g, rest.b));
		v.x = v.x - (1.0 - spill_luma) * spill * max(0.0, dm - other) * dom_w;
	}
	cc = max(rgb_of(v), float3(0.0, 0.0, 0.0));
	float top = max(1.0, max(g.r, max(g.g, g.b)));
	/* un-premultiplied, so never beyond the brightest channel of the pixel: 1 / a of a nearly
	 * transparent pixel would otherwise overflow the 16-bit float picture (infinity, then NaN) */
	return clamp(cc / max(1.0 - sub, 0.001), float3(0.0, 0.0, 0.0), float3(top, top, top));
}

float4 PSFinal(VertData v_in) : TARGET
{
	float4 c = image.Sample(linSampler, v_in.uv);
	float a = key_alpha(v_in.uv);
	float oa = saturate(a) * c.a;
	float3 outc = dec3(key_colour(enc3(unpremul(c)), a)) * oa;
	return float4(clamp(outc, float3(0.0, 0.0, 0.0), float3(64.0, 64.0, 64.0)), oa);
}

float4 PSCopy(VertData v_in) : TARGET
{
	return image.Sample(linSampler, v_in.uv);
}

float4 PSShowSource(VertData v_in) : TARGET
{
	float4 c = image.Sample(linSampler, v_in.uv);
	return float4(enc3(unpremul(c)) * c.a, c.a);
}

/* «AI: человек»: the network's alpha (its own size, drawn over the picture: bilinear) with the matte levels */
float4 PSAiMatte(VertData v_in) : TARGET
{
	float a = mtex.Sample(linSampler, v_in.uv).r;
	a = saturate((a - clip_b) / (clip_w - clip_b));
	return float4(a, a, a, 1.0);
}

/* the picture for the network: sRGB code values, as a camera gives them (opaque) */
float4 PSAiFeed(VertData v_in) : TARGET
{
	float4 c = image.Sample(linSampler, v_in.uv);
	return float4(enc3(unpremul(c)), 1.0);
}

float4 PSShowMatte(VertData v_in) : TARGET
{
	float a = key_alpha(v_in.uv);
	return float4(a, a, a, 1.0);
}

technique AiMatte
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSAiMatte(v_in);
	}
}

technique AiFeed
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSAiFeed(v_in);
	}
}

technique Matte
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSMatte(v_in);
	}
}

technique Morph
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSMorph(v_in);
	}
}

technique Blur
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSBlur(v_in);
	}
}

technique Final
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSFinal(v_in);
	}
}

technique Mask
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSMask(v_in);
	}
}

technique Copy
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSCopy(v_in);
	}
}

technique ShowSource
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSShowSource(v_in);
	}
}

technique ShowMatte
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSShowMatte(v_in);
	}
}
)";

/* GPU time of one key render, measured on request («Аналитика» open): a timer inside its own
 * disjoint range, read three frames later (never waits for the GPU) */
struct GpuSlot {
	gs_timer_range_t *range = nullptr;
	gs_timer_t *timer = nullptr;
	uint64_t frame = 0;
	bool busy = false;
};
constexpr int kGpuSlots = 4;
std::atomic<bool> g_timing{false};
/* graphics thread: a timer range is open (no nesting): shared with every meter (gputime.hpp) */

/* «AI: человек»: the last frames of the picture (the one whose alpha is ready is shown) */
constexpr int kAiRing = 6;
struct AiFrame {
	gs_texrender_t *tr = nullptr;
	uint64_t frame = 0;
};

struct KeyFilter {
	obs_source_t *self = nullptr;
	/* settings side (Apply, any thread) <-> drawing side; held only to copy */
	std::mutex m;
	Key key;
	KeyParams params = {};
	std::vector<uint8_t> mask; /* RGBA: R garbage, G holdout */
	int maskW = 0, maskH = 0;
	uint64_t maskSerial = 0;
	bool hasMasks = false;
	std::atomic<uint32_t> srcW{0}, srcH{0};
	std::atomic<uint64_t> captureUntil{0};
	/* a call input with no guest: nothing to key (checked twice a second, not every frame) */
	uint64_t idleCheckNs = 0;
	bool targetIdle = false;
	/* graphics thread only */
	gs_effect_t *effect = nullptr;
	bool effectFailed = false;
	gs_texrender_t *ta = nullptr, *tb = nullptr, *cap = nullptr;
	gs_texture_t *maskTex = nullptr;
	uint64_t maskTexSerial = 0;
	bool capValid = false;
	GpuSlot gpu[kGpuSlots];
	uint64_t gpuFrame = 0;
	/* «AI: человек» (graphics thread; the network on its own thread) */
	std::unique_ptr<AiMatter> ai;
	AiFrame ring[kAiRing];
	int ringNext = 0;
	gs_texrender_t *feed = nullptr;
	gs_stagesurf_t *stage[2] = {nullptr, nullptr};
	uint64_t stageFrame[2] = {0, 0};
	float stageRatio[2] = {0.4f, 0.4f};
	int stageNext = 0;
	gs_texture_t *alphaTex = nullptr;
	uint64_t alphaFrame = 0;
	uint64_t aiLastFrame = 0;
	std::vector<uint8_t> alphaBuf;
	/* the input's sound waits as long as its picture waits for the network: the delay added to its sync
	 * offset (on top of the operator's own delay), the largest of the last ~2 s so it does not flutter */
	std::atomic<int64_t> audioApplied{0};
	int64_t delayWin[96] = {};
	int delayAt = 0;
	/* statistics (graphics thread writes, KeyCosts reads under statsM) */
	std::mutex statsM;
	uint64_t statFrame = 0, statFrames = 0, statRenders = 0, statCpuNs = 0, statStart = 0;
	double cpuMs = 0.0, renders = 0.0, gpuMs = -1.0;
	uint64_t gpuStamp = 0;
};

std::mutex g_listM;
std::vector<KeyFilter *> g_list;

void Sanitize(Key &k)
{
	const KeyParams p = MakeKeyParams(k); /* clamps */
	for (int c = 0; c < 3; c++)
		k.screen[c] = p.scr[c];
	k.range = Sat(Finite(k.range, 0.12f));
	k.softness = Sat(Finite(k.softness, 0.7f));
	k.gain = p.gain;
	k.balance = p.balance;
	k.spill = p.spill;
	k.spillLuma = p.spillLuma;
	k.noise = p.noise;
	for (float &t : k.spillTone)
		t = Sat(Finite(t, 0.5f));
	k.lumaThreshold = Sat(Finite(k.lumaThreshold, 0.5f));
	k.lumaSoftness = Sat(Finite(k.lumaSoftness, 0.1f));
	k.clipBlack = p.clipBlack;
	k.clipWhite = Sat(Finite(k.clipWhite, 1.0f));
	k.choke = std::clamp(Finite(k.choke, 0.0f), -100.0f, 100.0f);
	k.blur = std::clamp(Finite(k.blur, 0.0f), 0.0f, 100.0f);
	k.aiQuality = std::clamp(k.aiQuality, 0, 2);
	for (KeyObject &o : k.objects) {
		for (KeyMark &q : o.marks) {
			q.x = Sat(Finite(q.x, 0.5f));
			q.y = Sat(Finite(q.y, 0.5f));
		}
		if (o.mask.size() != (size_t)o.maskW * o.maskH) {
			o.mask.clear();
			o.maskW = o.maskH = 0;
		}
	}
	for (KeyMask &m : k.masks) {
		m.feather = std::clamp(Finite(m.feather, 0.0f), 0.0f, 500.0f);
		for (KeyPoint &q : m.points) {
			q.x = Finite(q.x, 0.5f);
			q.y = Finite(q.y, 0.5f);
			q.inX = Finite(q.inX, 0.0f);
			q.inY = Finite(q.inY, 0.0f);
			q.outX = Finite(q.outX, 0.0f);
			q.outY = Finite(q.outY, 0.0f);
		}
	}
}

bool SameObjects(const std::vector<KeyObject> &a, const std::vector<KeyObject> &b)
{
	if (a.size() != b.size())
		return false;
	for (size_t i = 0; i < a.size(); i++)
		if (a[i].enabled != b[i].enabled || a[i].remove != b[i].remove || a[i].maskW != b[i].maskW || a[i].maskH != b[i].maskH ||
		    a[i].mask != b[i].mask)
			return false;
	return true;
}

bool SameMasks(const std::vector<KeyMask> &a, const std::vector<KeyMask> &b)
{
	if (a.size() != b.size())
		return false;
	for (size_t i = 0; i < a.size(); i++) {
		const KeyMask &x = a[i], &y = b[i];
		if (x.kind != y.kind || x.enabled != y.enabled || x.invert != y.invert || x.subtract != y.subtract || x.feather != y.feather ||
		    x.points.size() != y.points.size())
			return false;
		for (size_t j = 0; j < x.points.size(); j++) {
			const KeyPoint &p = x.points[j], &q = y.points[j];
			if (p.x != q.x || p.y != q.y || p.inX != q.inX || p.inY != q.inY || p.outX != q.outX || p.outY != q.outY || p.curve != q.curve)
				return false;
		}
	}
	return true;
}

/* the mask raster size for a picture: the picture's own, at most ~1920 x 1080 pixels of area */
void MaskSize(uint32_t w, uint32_t h, int &mw, int &mh)
{
	if (!w || !h) {
		obs_video_info ovi = {};
		if (obs_get_video_info(&ovi)) {
			w = ovi.base_width;
			h = ovi.base_height;
		}
		if (!w || !h) {
			w = 1920;
			h = 1080;
		}
	}
	const double scale = std::min(1.0, std::sqrt(1920.0 * 1080.0 / ((double)w * h)));
	mw = std::max(2, (int)std::lround(w * scale));
	mh = std::max(2, (int)std::lround(h * scale));
}

std::vector<uint8_t> MaskPixels(const std::vector<KeyMask> &masks, const std::vector<KeyObject> &objects, int w, int h)
{
	std::vector<float> g, hold, keep, rem;
	RasterKeyMasks(masks, w, h, g, hold);
	RasterKeyObjects(objects, w, h, keep, rem);
	std::vector<uint8_t> px((size_t)w * h * 4, 0);
	for (size_t i = 0; i < (size_t)w * h; i++) {
		px[i * 4 + 0] = g.empty() ? 0 : (uint8_t)std::lround(Sat(g[i]) * 255.0f);
		px[i * 4 + 1] = hold.empty() ? 0 : (uint8_t)std::lround(Sat(hold[i]) * 255.0f);
		px[i * 4 + 2] = keep.empty() ? 0 : (uint8_t)std::lround(Sat(keep[i]) * 255.0f);
		px[i * 4 + 3] = rem.empty() ? 255 : (uint8_t)std::lround((1.0f - Sat(rem[i])) * 255.0f);
	}
	return px;
}

/* the caller's thread: the key to draw (masks rasterised here, never on the graphics thread unless the
 * picture changes size) */
void Apply(KeyFilter *f, Key k)
{
	Sanitize(k);
	const KeyParams params = MakeKeyParams(k);
	const bool masks = KeyHasMasks(k.masks, MaskKind::Garbage) || KeyHasMasks(k.masks, MaskKind::Holdout) || KeyHasObjects(k.objects);
	bool masksChanged;
	{
		std::lock_guard<std::mutex> lock(f->m);
		masksChanged = !SameMasks(f->key.masks, k.masks) || !SameObjects(f->key.objects, k.objects) || (masks && f->mask.empty());
	}
	std::vector<uint8_t> px;
	int mw = 0, mh = 0;
	if (masks && masksChanged) {
		MaskSize(f->srcW.load(), f->srcH.load(), mw, mh);
		px = MaskPixels(k.masks, k.objects, mw, mh);
	}
	std::lock_guard<std::mutex> lock(f->m);
	f->key = std::move(k);
	f->params = params;
	f->hasMasks = masks;
	if (masks && masksChanged) {
		f->mask = std::move(px);
		f->maskW = mw;
		f->maskH = mh;
		f->maskSerial++;
	} else if (!masks && !f->mask.empty()) {
		f->mask.clear();
		f->maskW = f->maskH = 0;
		f->maskSerial++;
	}
}

void *Create(obs_data_t *settings, obs_source_t *source)
{
	auto *f = new KeyFilter();
	f->self = source;
	Apply(f, KeyFromData(settings));
	{
		std::lock_guard<std::mutex> lock(g_listM);
		g_list.push_back(f);
	}
	return f;
}

void Destroy(void *data)
{
	auto *f = static_cast<KeyFilter *>(data);
	{
		std::lock_guard<std::mutex> lock(g_listM);
		g_list.erase(std::remove(g_list.begin(), g_list.end(), f), g_list.end());
	}
	obs_enter_graphics();
	if (f->ta)
		gs_texrender_destroy(f->ta);
	if (f->tb)
		gs_texrender_destroy(f->tb);
	if (f->cap)
		gs_texrender_destroy(f->cap);
	if (f->maskTex)
		gs_texture_destroy(f->maskTex);
	for (AiFrame &r : f->ring)
		if (r.tr)
			gs_texrender_destroy(r.tr);
	if (f->feed)
		gs_texrender_destroy(f->feed);
	for (gs_stagesurf_t *s : f->stage)
		if (s)
			gs_stagesurface_destroy(s);
	if (f->alphaTex)
		gs_texture_destroy(f->alphaTex);
	for (GpuSlot &s : f->gpu) {
		if (s.timer)
			gs_timer_destroy(s.timer);
		if (s.range)
			gs_timer_range_destroy(s.range);
	}
	if (f->effect)
		gs_effect_destroy(f->effect);
	obs_leave_graphics();
	f->ai.reset(); /* stops its thread */
	delete f;
}

gs_eparam_t *P(gs_effect_t *e, const char *name)
{
	return gs_effect_get_param_by_name(e, name);
}

/* The settings a pass needs are set right before ITS draw: gs_technique_end clears every value of
 * the effect (effect.c: «da_resize(param->cur_val, 0)»), so what was set before an earlier pass is
 * gone, and a pass whose constants were never set draws nothing at all (Direct3D 11: «Not all
 * shader parameters were set»). Textures are cleared the same way. */
void SetParams(gs_effect_t *e, const KeyParams &p)
{
	gs_effect_set_float(P(e, "mode"), (float)p.mode);
	vec3 s;
	vec3_set(&s, p.scr[0], p.scr[1], p.scr[2]);
	gs_effect_set_vec3(P(e, "scr"), &s);
	vec2 u;
	vec2_set(&u, p.u[0], p.u[1]);
	gs_effect_set_vec2(P(e, "dir_u"), &u);
	gs_effect_set_float(P(e, "scr_len"), p.scrLen);
	gs_effect_set_float(P(e, "gain"), p.gain);
	gs_effect_set_float(P(e, "bal"), p.balance);
	gs_effect_set_float(P(e, "klo"), p.lo);
	gs_effect_set_float(P(e, "khi"), p.hi);
	gs_effect_set_float(P(e, "clip_b"), p.clipBlack);
	gs_effect_set_float(P(e, "clip_w"), p.clipWhite);
	gs_effect_set_float(P(e, "spill"), p.spill);
	gs_effect_set_float(P(e, "spill_luma"), p.spillLuma);
	gs_effect_set_float(P(e, "noise"), p.noise);
	vec3 d;
	vec3_set(&d, p.dom[0], p.dom[1], p.dom[2]);
	gs_effect_set_vec3(P(e, "dom"), &d);
	gs_effect_set_float(P(e, "dom_w"), p.domW);
	vec2 t;
	vec2_set(&t, p.tone[0], p.tone[1]);
	gs_effect_set_vec2(P(e, "tone"), &t);
	gs_effect_set_float(P(e, "luma_lo"), p.lumaLo);
	gs_effect_set_float(P(e, "luma_soft"), p.lumaSoft);
	gs_effect_set_float(P(e, "luma_inv"), p.lumaInvert ? 1.0f : 0.0f);
}

/* A texture we just drew into must be bound again before it is read: Direct3D 11 takes a texture off the
 * shader inputs when it becomes a render target, but libobs remembers it as still bound there and skips
 * binding it again (device_load_texture_internal) - the next pass would read nothing (alpha 0). */
void UnbindTextures()
{
	for (int i = 0; i < GS_MAX_TEXTURES; i++)
		gs_load_texture(nullptr, i);
}

/* Draws one technique over the whole picture. Not gs_effect_loop: that one refuses to start while
 * another effect is active («An effect is already active»), which is exactly the case when a scene
 * draws its items - the key then drew nothing. gs_technique_* is what libobs' own filter end uses. */
void DrawTech(gs_effect_t *e, const char *tech, gs_texture_t *tex, uint32_t cx, uint32_t cy)
{
	gs_technique_t *t = gs_effect_get_technique(e, tech);
	if (!t || !tex)
		return;
	const size_t passes = gs_technique_begin(t);
	for (size_t i = 0; i < passes; i++) {
		if (gs_technique_begin_pass(t, i)) {
			gs_draw_sprite(tex, 0, cx, cy);
			gs_technique_end_pass(t);
		}
	}
	gs_technique_end(t);
}

/* one full-picture pass of a matte texture into a matte texture */
void MattePass(gs_effect_t *e, const char *tech, gs_texture_t *src, gs_texrender_t *dst, uint32_t cx, uint32_t cy)
{
	gs_texrender_reset(dst);
	if (!src || !gs_texrender_begin_with_color_space(dst, cx, cy, GS_CS_SRGB_16F))
		return;
	vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_enable_blending(false);
	gs_effect_set_texture(P(e, "mtex"), src);
	DrawTech(e, tech, src, cx, cy);
	gs_blend_state_pop();
	gs_texrender_end(dst);
	UnbindTextures();
}

/* the input (the filter's own texture) through a technique into a texture of ours */
void InputPass(KeyFilter *f, const char *tech, gs_texrender_t *dst, uint32_t cx, uint32_t cy)
{
	gs_texrender_reset(dst);
	if (!gs_texrender_begin_with_color_space(dst, cx, cy, GS_CS_SRGB_16F))
		return;
	vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_enable_blending(false);
	obs_source_process_filter_tech_end(f->self, f->effect, cx, cy, tech);
	gs_blend_state_pop();
	gs_texrender_end(dst);
	UnbindTextures();
}

void CollectGpu(KeyFilter *f, uint64_t frame)
{
	for (GpuSlot &s : f->gpu) {
		if (!s.busy || frame < s.frame + 3)
			continue;
		s.busy = false;
		bool disjoint = true;
		uint64_t freq = 0, ticks = 0;
		if (gs_timer_range_get_data(s.range, &disjoint, &freq) && !disjoint && freq && gs_timer_get_data(s.timer, &ticks)) {
			const double ms = (double)ticks * 1000.0 / (double)freq;
			std::lock_guard<std::mutex> lock(f->statsM);
			f->gpuMs = f->gpuMs < 0.0 ? ms : f->gpuMs * 0.8 + ms * 0.2;
			f->gpuStamp = os_gettime_ns();
		}
	}
}

/* the sound's share of the AI delay: the input's sync offset = the operator's delay + this */
void SetAiAudio(KeyFilter *f, int64_t ns)
{
	const int64_t was = f->audioApplied.load();
	if (ns == was)
		return;
	obs_source_t *parent = obs_filter_get_parent(f->self);
	if (!parent)
		return;
	const int64_t user = std::max<int64_t>(0, obs_source_get_sync_offset(parent) - was);
	f->audioApplied = ns;
	obs_source_set_sync_offset(parent, user + ns);
}

/* «AI: человек» no longer used (another key mode): the network and its pictures go. The network's thread is
 * stopped on a thread of its own (it may be in the middle of a run): the picture is never held up. */
void ReleaseAi(KeyFilter *f)
{
	std::unique_ptr<AiMatter> old;
	{
		std::lock_guard<std::mutex> lock(f->m);
		old = std::move(f->ai);
	}
	if (old)
		std::thread([m = std::move(old)]() mutable { m.reset(); }).detach();
	for (gs_stagesurf_t *&s : f->stage) {
		if (s)
			gs_stagesurface_destroy(s);
		s = nullptr;
	}
	f->stageFrame[0] = f->stageFrame[1] = 0;
	if (f->feed) {
		gs_texrender_destroy(f->feed);
		f->feed = nullptr;
	}
	if (f->alphaTex) {
		gs_texture_destroy(f->alphaTex);
		f->alphaTex = nullptr;
	}
	for (AiFrame &r : f->ring) { /* the frames the alpha waited for: full-size pictures on the video card */
		if (r.tr)
			gs_texrender_destroy(r.tr);
		r.tr = nullptr;
		r.frame = 0;
	}
	f->ringNext = 0;
	f->alphaFrame = 0;
	f->alphaBuf.clear();
	f->alphaBuf.shrink_to_fit();
	f->aiLastFrame = 0;
	blog(LOG_INFO, "[MyOBS Key] «AI: person» network unloaded (another key mode)");
}

/* «AI: человек», once per engine frame (the first render of the frame; graphics thread, inside the filter's
 * begin): the input into the ring of frames, a smaller copy to the network (read back a frame later: no
 * wait for the GPU), the newest alpha up to the GPU. Returns the frame of the picture the shown alpha
 * belongs to (the newest frame while there is no alpha yet). */
gs_texture_t *AiStep(KeyFilter *f, gs_effect_t *e, const KeyParams &p, uint32_t cx, uint32_t cy, int quality)
{
	const uint64_t frame = obs_get_video_frame_time();
	if (!f->ai) {
		std::lock_guard<std::mutex> lock(f->m); /* InputAiStatus reads it under the same lock */
		f->ai = std::make_unique<AiMatter>();
	}
	if (frame != f->aiLastFrame) {
		f->aiLastFrame = frame;
		/* the picture into the ring */
		AiFrame &slot = f->ring[f->ringNext];
		f->ringNext = (f->ringNext + 1) % kAiRing;
		if (!slot.tr)
			slot.tr = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
		InputPass(f, "Copy", slot.tr, cx, cy);
		slot.frame = frame;
		/* the frame staged a frame ago: to the network */
		const int ready = (f->stageNext + 1) % 2;
		if (f->stage[ready] && f->stageFrame[ready]) {
			uint8_t *data = nullptr;
			uint32_t ls = 0;
			if (gs_stagesurface_map(f->stage[ready], &data, &ls)) {
				f->ai->Push(f->stageFrame[ready], data, gs_stagesurface_get_width(f->stage[ready]),
					    gs_stagesurface_get_height(f->stage[ready]), ls, f->stageRatio[ready]);
				gs_stagesurface_unmap(f->stage[ready]);
			}
			f->stageFrame[ready] = 0;
		}
		/* this frame, smaller, for the network */
		const AiSize as = AiSizeFor((AiQuality)std::clamp(quality, 0, 2), cx, cy);
		if (!f->feed)
			f->feed = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		gs_texrender_reset(f->feed);
		if (gs_texrender_begin(f->feed, as.w, as.h)) {
			gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
			gs_blend_state_push();
			gs_enable_blending(false);
			SetParams(e, p);
			gs_texture_t *src = gs_texrender_get_texture(slot.tr);
			gs_effect_set_texture(P(e, "image"), src);
			DrawTech(e, "AiFeed", src, cx, cy);
			gs_blend_state_pop();
			gs_texrender_end(f->feed);
			UnbindTextures();
			gs_stagesurf_t *&st = f->stage[f->stageNext];
			if (st && (gs_stagesurface_get_width(st) != as.w || gs_stagesurface_get_height(st) != as.h)) {
				gs_stagesurface_destroy(st);
				st = nullptr;
			}
			if (!st)
				st = gs_stagesurface_create(as.w, as.h, GS_RGBA);
			if (st) {
				gs_stage_texture(st, gs_texrender_get_texture(f->feed));
				f->stageFrame[f->stageNext] = frame;
				f->stageRatio[f->stageNext] = as.ratio;
				f->stageNext = (f->stageNext + 1) % 2;
			}
		}
		/* the newest alpha */
		uint64_t af = 0;
		uint32_t aw = 0, ah = 0;
		if (f->ai->Take(f->alphaFrame, af, f->alphaBuf, aw, ah)) {
			if (f->alphaTex && (gs_texture_get_width(f->alphaTex) != aw || gs_texture_get_height(f->alphaTex) != ah)) {
				gs_texture_destroy(f->alphaTex);
				f->alphaTex = nullptr;
			}
			if (!f->alphaTex)
				f->alphaTex = gs_texture_create(aw, ah, GS_R8, 1, nullptr, GS_DYNAMIC);
			if (f->alphaTex) {
				gs_texture_set_image(f->alphaTex, f->alphaBuf.data(), aw, false);
				f->alphaFrame = af;
			}
		}
	}
	/* the picture of the alpha's frame; the newest one when that frame has left the ring */
	const AiFrame *best = nullptr, *newest = nullptr;
	for (const AiFrame &r : f->ring) {
		if (!r.tr || !r.frame)
			continue;
		if (!newest || r.frame > newest->frame)
			newest = &r;
		if (f->alphaTex && r.frame == f->alphaFrame)
			best = &r;
	}
	const AiFrame *use = best ? best : newest;
	if (use && newest) { /* how late the shown picture is: the sound follows */
		f->delayWin[f->delayAt] = (int64_t)(newest->frame - use->frame);
		f->delayAt = (f->delayAt + 1) % (int)(sizeof(f->delayWin) / sizeof(f->delayWin[0]));
		int64_t late = 0;
		for (int64_t d : f->delayWin)
			late = std::max(late, d);
		SetAiAudio(f, std::min<int64_t>(late, 1000000000LL));
	}
	return use ? gs_texrender_get_texture(use->tr) : nullptr;
}

/* graphics thread (inside the graphics context) */
void Render(void *data, gs_effect_t *)
{
	auto *f = static_cast<KeyFilter *>(data);
	const uint64_t t0 = os_gettime_ns();
	obs_source_t *target = obs_filter_get_target(f->self);
	const uint32_t cx = target ? obs_source_get_base_width(target) : 0, cy = target ? obs_source_get_base_height(target) : 0;
	if (!cx || !cy) {
		obs_source_skip_video_filter(f->self);
		return;
	}
	f->srcW = cx;
	f->srcH = cy;
	KeyParams p;
	bool bypass, hasMasks, needRaster = false;
	float choke, blur;
	int aiQuality = 1;
	std::vector<uint8_t> mask;
	int mw = 0, mh = 0;
	uint64_t maskSerial;
	std::vector<KeyMask> masksToRaster;
	std::vector<KeyObject> objectsToRaster;
	{
		std::lock_guard<std::mutex> lock(f->m);
		p = f->params;
		bypass = f->key.bypass;
		hasMasks = f->hasMasks;
		choke = f->key.choke;
		blur = f->key.blur;
		aiQuality = f->key.aiQuality;
		maskSerial = f->maskSerial;
		if (hasMasks) {
			int ew, eh;
			MaskSize(cx, cy, ew, eh);
			if (ew != f->maskW || eh != f->maskH) { /* the picture changed size since the masks were drawn */
				needRaster = true;
				masksToRaster = f->key.masks;
				objectsToRaster = f->key.objects;
				mw = ew;
				mh = eh;
			} else if (maskSerial != f->maskTexSerial) {
				mask = f->mask;
				mw = f->maskW;
				mh = f->maskH;
			}
		}
	}
	if (needRaster) {
		mask = MaskPixels(masksToRaster, objectsToRaster, mw, mh);
		std::lock_guard<std::mutex> lock(f->m);
		f->mask = mask;
		f->maskW = mw;
		f->maskH = mh;
		maskSerial = ++f->maskSerial;
	}
	const bool capture = os_gettime_ns() < f->captureUntil.load();
	{
		const uint64_t now = os_gettime_ns();
		if (now - f->idleCheckNs > 500000000ULL) {
			f->idleCheckNs = now;
			bool idle = false;
			calldata_t cd = {};
			if (proc_handler_call(obs_source_get_proc_handler(target), "myobs_call_status", &cd))
				idle = !calldata_bool(&cd, "guest") || calldata_int(&cd, "no_video_ms") > 2000;
			calldata_free(&cd);
			f->targetIdle = idle;
		}
		if (f->targetIdle && !capture) { /* waiting for the guest: draw nothing, spend nothing */
			f->capValid = false;
			return;
		}
	}
	if (!f->effect && !f->effectFailed) {
		char *err = nullptr;
		f->effect = gs_effect_create(kKeyEffect, "myobs_key.effect", &err);
		if (!f->effect) {
			f->effectFailed = true;
			blog(LOG_ERROR, "[MyOBS Key] shader: %s", err ? err : "?");
		}
		bfree(err);
	}
	if (!f->effect || (bypass && !capture)) {
		f->capValid = false;
		if (f->audioApplied.load()) /* the picture is not delayed now: nor is the sound */
			SetAiAudio(f, 0);
		obs_source_skip_video_filter(f->self);
		return;
	}
	if (!mask.empty()) {
		if (f->maskTex && (gs_texture_get_width(f->maskTex) != (uint32_t)mw || gs_texture_get_height(f->maskTex) != (uint32_t)mh)) {
			gs_texture_destroy(f->maskTex);
			f->maskTex = nullptr;
		}
		if (!f->maskTex)
			f->maskTex = gs_texture_create((uint32_t)mw, (uint32_t)mh, GS_RGBA, 1, nullptr, GS_DYNAMIC);
		if (f->maskTex)
			gs_texture_set_image(f->maskTex, mask.data(), (uint32_t)mw * 4, false);
		f->maskTexSerial = maskSerial;
	}
	const bool useMask = hasMasks && f->maskTex;

	/* GPU timing on request: the first render of a frame, in a range of its own */
	const uint64_t frame = obs_get_video_frame_time();
	CollectGpu(f, frame);
	GpuSlot *slot = nullptr;
	if (g_timing.load() && !myobs::gpu::RangeOpen() && frame != f->gpuFrame) {
		for (GpuSlot &s : f->gpu)
			if (!s.busy) {
				slot = &s;
				break;
			}
		if (slot) {
			if (!slot->range)
				slot->range = gs_timer_range_create();
			if (!slot->timer)
				slot->timer = gs_timer_create();
			if (!slot->range || !slot->timer)
				slot = nullptr;
		}
		if (slot) {
			f->gpuFrame = frame;
			myobs::gpu::RangeOpen() = true;
			gs_timer_range_begin(slot->range);
			gs_timer_begin(slot->timer);
		}
	}

	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space = obs_source_get_color_space(target, 3, spaces);
	bool drawn = false;
	if (obs_source_process_filter_begin_with_color_space(f->self, GS_RGBA16F, space == GS_CS_709_EXTENDED ? GS_CS_709_EXTENDED : GS_CS_SRGB_16F,
							     OBS_NO_DIRECT_RENDERING)) {
		gs_effect_t *e = f->effect;
		if (!f->ta)
			f->ta = gs_texrender_create(GS_R16F, GS_ZS_NONE);
		if (!f->tb)
			f->tb = gs_texrender_create(GS_R16F, GS_ZS_NONE);
		/* 1. the matte */
		gs_texture_t *aiPicture = nullptr; /* AI: the frame the alpha belongs to */
		if (p.mode != 2 && f->audioApplied.load()) { /* not AI any more: the sound back to the operator's delay */
			SetAiAudio(f, 0);
			std::fill(std::begin(f->delayWin), std::end(f->delayWin), 0);
		}
		if (p.mode != 2 && f->ai) /* not AI any more: the network leaves the video card and the processor */
			ReleaseAi(f);
		if (p.mode == 2) {
			aiPicture = AiStep(f, e, p, cx, cy, aiQuality);
			if (f->alphaTex) {
				SetParams(e, p);
				MattePass(e, "AiMatte", f->alphaTex, f->ta, cx, cy);
			} else { /* no alpha yet (the network is starting, or not there): the picture as it is */
				SetParams(e, p);
				gs_effect_set_float(P(e, "clip_b"), -1.0f);
				gs_effect_set_float(P(e, "clip_w"), 0.0f);
				MattePass(e, "AiMatte", aiPicture ? aiPicture : gs_texrender_get_texture(f->ring[0].tr), f->ta, cx, cy);
			}
		} else {
			SetParams(e, p);
			vec2 tx;
			vec2_set(&tx, 1.0f / cx, 1.0f / cy);
			gs_effect_set_vec2(P(e, "texel"), &tx);
			InputPass(f, "Matte", f->ta, cx, cy);
		}
		/* 2. shrink / grow: min / max, horizontal then vertical */
		const float scale = cy / 1080.0f;
		const int r = (int)std::lround(std::fabs(choke) * scale);
		if (r >= 1) {
			/* every pass gets its own settings: the pass before it cleared them */
			auto morph = [&](bool horizontal, gs_texture_t *src, gs_texrender_t *dst) {
				gs_effect_set_int(P(e, "radius"), std::min(r, 200));
				gs_effect_set_float(P(e, "grow"), choke > 0.0f ? 1.0f : -1.0f);
				vec2 t;
				vec2_set(&t, horizontal ? 1.0f / cx : 0.0f, horizontal ? 0.0f : 1.0f / cy);
				gs_effect_set_vec2(P(e, "texel"), &t);
				MattePass(e, "Morph", src, dst, cx, cy);
			};
			morph(true, gs_texrender_get_texture(f->ta), f->tb);
			morph(false, gs_texrender_get_texture(f->tb), f->ta);
		}
		/* 3. edge blur: Gaussian, sigma = half the asked width */
		const float sigma = blur * scale * 0.5f;
		if (sigma >= 0.3f) {
			auto gauss = [&](bool horizontal, gs_texture_t *src, gs_texrender_t *dst) {
				gs_effect_set_int(P(e, "radius"), std::min((int)std::ceil(sigma * 3.0f), 150));
				gs_effect_set_float(P(e, "sigma"), sigma);
				vec2 t;
				vec2_set(&t, horizontal ? 1.0f / cx : 0.0f, horizontal ? 0.0f : 1.0f / cy);
				gs_effect_set_vec2(P(e, "texel"), &t);
				MattePass(e, "Blur", src, dst, cx, cy);
			};
			gauss(true, gs_texrender_get_texture(f->ta), f->tb);
			gauss(false, gs_texrender_get_texture(f->tb), f->ta);
		}
		/* 4. the masks into the matte (a pass of its own: the picture pass stays at two textures) */
		if (useMask) {
			gs_effect_set_texture(P(e, "mask_tex"), f->maskTex);
			MattePass(e, "Mask", gs_texrender_get_texture(f->ta), f->tb, cx, cy);
			std::swap(f->ta, f->tb);
		}
		/* the input as it came in (also what the «Кей» window shows) */
		if (!f->cap)
			f->cap = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
		if (aiPicture) { /* AI: the frame of the alpha (the video late by the network's time) */
			gs_texrender_reset(f->cap);
			if (gs_texrender_begin_with_color_space(f->cap, cx, cy, GS_CS_SRGB_16F)) {
				gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
				gs_blend_state_push();
				gs_enable_blending(false);
				gs_effect_set_texture(P(e, "image"), aiPicture);
				DrawTech(e, "Copy", aiPicture, cx, cy);
				gs_blend_state_pop();
				gs_texrender_end(f->cap);
				UnbindTextures();
			}
		} else {
			InputPass(f, "Copy", f->cap, cx, cy);
		}
		f->capValid = capture;
		/* 5. the picture: screen subtraction and spill, the matte as its alpha */
		gs_texture_t *in = gs_texrender_get_texture(f->cap);
		SetParams(e, p);
		gs_effect_set_texture(P(e, "image"), in);
		gs_effect_set_texture(P(e, "mtex"), gs_texrender_get_texture(f->ta));
		const bool srgb = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(true); /* linear out, the target encodes (an SRGB source) */
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		DrawTech(e, bypass ? "Copy" : "Final", in, cx, cy);
		gs_blend_state_pop();
		gs_enable_framebuffer_srgb(srgb);
		drawn = true;
	}
	if (slot) {
		gs_timer_end(slot->timer);
		gs_timer_range_end(slot->range);
		myobs::gpu::RangeOpen() = false;
		slot->frame = frame;
		slot->busy = true;
	}
	(void)drawn;
	/* CPU time of the render calls, per engine frame */
	const uint64_t now = os_gettime_ns();
	std::lock_guard<std::mutex> lock(f->statsM);
	if (!f->statStart)
		f->statStart = now;
	if (frame != f->statFrame) {
		f->statFrame = frame;
		f->statFrames++;
	}
	f->statRenders++;
	f->statCpuNs += now - t0;
	if (now - f->statStart >= 1000000000ULL && f->statFrames) {
		f->cpuMs = f->statCpuNs / 1e6 / f->statFrames;
		f->renders = (double)f->statRenders / f->statFrames;
		f->statFrames = f->statRenders = f->statCpuNs = 0;
		f->statStart = now;
	}
}

enum gs_color_space ColorSpace(void *data, size_t, const enum gs_color_space *)
{
	auto *f = static_cast<KeyFilter *>(data);
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	return obs_source_get_color_space(obs_filter_get_target(f->self), 3, spaces);
}

obs_source_t *FindFilter(obs_source_t *input, const char *id)
{
	struct Find {
		const char *id;
		obs_source_t *found;
	} find = {id, nullptr};
	obs_source_enum_filters(
		input,
		[](obs_source_t *, obs_source_t *filter, void *param) {
			auto *f = static_cast<Find *>(param);
			if (!f->found && std::strcmp(obs_source_get_id(filter), f->id) == 0)
				f->found = obs_source_get_ref(filter);
		},
		&find);
	return find.found; /* new reference or nullptr */
}

/* first the key, then the colour: the key below the colour correction in the filter list (index 0 is
 * drawn last) */
void PlaceUnderGrade(obs_source_t *input, obs_source_t *key)
{
	obs_source_t *grade = FindFilter(input, kGradeFilterId);
	if (!grade)
		return;
	const int ki = obs_source_filter_get_index(input, key), gi = obs_source_filter_get_index(input, grade);
	if (ki >= 0 && gi >= 0 && ki < gi)
		obs_source_filter_set_index(input, key, (size_t)gi);
	obs_source_release(grade);
}

} // namespace

void RegisterKeyFilter()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = kKeyFilterId;
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB;
	info.get_name = [](void *) { return "MyOBS Key"; };
	info.create = Create;
	info.destroy = Destroy;
	info.update = nullptr; /* changes come through SetInputKey (Apply), never from the settings on the graphics thread */
	info.video_render = Render;
	info.video_get_color_space = ColorSpace;
	obs_register_source(&info);
}

void SetInputKey(obs_source_t *input, const Key &k)
{
	if (!input)
		return;
	obs_data_t *d = KeyToData(k);
	obs_source_t *f = FindFilter(input, kKeyFilterId);
	if (f) {
		obs_source_update(f, d); /* what the project saves */
		if (auto *kf = static_cast<KeyFilter *>(obs_obj_get_data(f)))
			Apply(kf, k); /* what is drawn */
	} else {
		f = obs_source_create_private(kKeyFilterId, "MyOBS Key", d);
		if (f)
			obs_source_filter_add(input, f);
	}
	if (f)
		PlaceUnderGrade(input, f);
	obs_source_release(f);
	obs_data_release(d);
}

Key InputKey(obs_source_t *input)
{
	obs_source_t *f = input ? FindFilter(input, kKeyFilterId) : nullptr;
	if (!f)
		return Key();
	obs_data_t *d = obs_source_get_settings(f);
	Key k = KeyFromData(d);
	obs_data_release(d);
	obs_source_release(f);
	return k;
}

bool HasInputKey(obs_source_t *input)
{
	obs_source_t *f = input ? FindFilter(input, kKeyFilterId) : nullptr;
	obs_source_release(f);
	return f != nullptr;
}

void RemoveInputKey(obs_source_t *input)
{
	obs_source_t *f = input ? FindFilter(input, kKeyFilterId) : nullptr;
	if (f) {
		if (auto *kf = static_cast<KeyFilter *>(obs_obj_get_data(f))) /* its share of the sound delay goes too */
			SetAiAudio(kf, 0);
		obs_source_filter_remove(input, f);
	}
	obs_source_release(f);
}

void SetInputKeyBypass(obs_source_t *input, bool bypass)
{
	if (!HasInputKey(input))
		return;
	Key k = InputKey(input);
	k.bypass = bypass;
	SetInputKey(input, k);
}

void DrawKeyView(obs_source_t *input, KeyView view, uint32_t w, uint32_t h)
{
	if (!input || !w || !h)
		return;
	obs_source_t *filter = FindFilter(input, kKeyFilterId);
	auto *f = filter ? static_cast<KeyFilter *>(obs_obj_get_data(filter)) : nullptr;
	if (f)
		f->captureUntil = os_gettime_ns() + 1500000000ULL;
	const uint32_t sw = obs_source_get_width(input), sh = obs_source_get_height(input);
	if (sw && sh) {
		/* the input as everywhere (the key runs and keeps what the window shows) */
		gs_ortho(0.0f, (float)sw, 0.0f, (float)sh, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(input);
		gs_blend_state_pop();
	}
	if (view != KeyView::Result && f && f->effect && f->ta && (view == KeyView::Matte || (f->capValid && f->cap))) {
		UnbindTextures();
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_enable_blending(false);
		const bool srgb = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(false);
		gs_effect_t *e = f->effect;
		gs_texture_t *tex = view != KeyView::Matte ? gs_texrender_get_texture(f->cap) : gs_texrender_get_texture(f->ta);
		if (tex) {
			if (view == KeyView::Source) {
				gs_effect_set_texture(P(e, "image"), tex);
				DrawTech(e, "ShowSource", tex, w, h);
			} else {
				gs_effect_set_texture(P(e, "mtex"), tex); /* the masks are already in it */
				DrawTech(e, "ShowMatte", tex, w, h);
			}
		}
		gs_enable_framebuffer_srgb(srgb);
		gs_blend_state_pop();
	}
	obs_source_release(filter);
}

bool ReadKeyMatte(obs_source_t *input, std::vector<float> &out, uint32_t &w, uint32_t &h)
{
	out.clear();
	w = h = 0;
	obs_source_t *filter = input ? FindFilter(input, kKeyFilterId) : nullptr;
	auto *f = filter ? static_cast<KeyFilter *>(obs_obj_get_data(filter)) : nullptr;
	bool ok = false;
	obs_enter_graphics();
	gs_texture_t *tex = f && f->ta ? gs_texrender_get_texture(f->ta) : nullptr;
	if (tex) {
		w = gs_texture_get_width(tex);
		h = gs_texture_get_height(tex);
		gs_stagesurf_t *stage = gs_stagesurface_create(w, h, GS_R16F);
		if (stage) {
			gs_stage_texture(stage, tex);
			uint8_t *data = nullptr;
			uint32_t linesize = 0;
			if (gs_stagesurface_map(stage, &data, &linesize)) {
				out.resize((size_t)w * h);
				for (uint32_t y = 0; y < h; y++)
					for (uint32_t x = 0; x < w; x++) {
						uint16_t v;
						std::memcpy(&v, data + (size_t)y * linesize + x * 2, 2);
						const int e = (v >> 10) & 31, m = v & 1023;
						float r = e == 0 ? m / 1024.0f * std::ldexp(1.0f, -14) : e == 31 ? 65504.0f : (1.0f + m / 1024.0f) * std::ldexp(1.0f, e - 15);
						out[(size_t)y * w + x] = (v & 0x8000) ? -r : r;
					}
				gs_stagesurface_unmap(stage);
				ok = true;
			}
			gs_stagesurface_destroy(stage);
		}
	}
	obs_leave_graphics();
	obs_source_release(filter);
	return ok;
}

bool SnapshotKeyInput(obs_source_t *input, std::vector<uint8_t> &rgba, uint32_t &w, uint32_t &h, uint32_t maxSide)
{
	rgba.clear();
	w = h = 0;
	obs_source_t *filter = input ? FindFilter(input, kKeyFilterId) : nullptr;
	auto *f = filter ? static_cast<KeyFilter *>(obs_obj_get_data(filter)) : nullptr;
	if (!f) {
		obs_source_release(filter);
		return false;
	}
	f->captureUntil = os_gettime_ns() + 1500000000ULL; /* the key keeps the input it gets (f->cap) */
	bool ok = false;
	obs_enter_graphics();
	gs_texture_t *tex = f->effect && f->capValid && f->cap ? gs_texrender_get_texture(f->cap) : nullptr;
	if (tex) {
		const uint32_t sw = gs_texture_get_width(tex), sh = gs_texture_get_height(tex);
		const double k = std::min(1.0, (double)std::max<uint32_t>(64, maxSide) / std::max(sw, sh));
		w = std::max<uint32_t>(1, (uint32_t)std::lround(sw * k));
		h = std::max<uint32_t>(1, (uint32_t)std::lround(sh * k));
		gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		if (tr && gs_texrender_begin(tr, w, h)) {
			vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
			gs_blend_state_push();
			gs_enable_blending(false);
			const bool srgb = gs_framebuffer_srgb_enabled();
			gs_enable_framebuffer_srgb(false);
			gs_effect_set_texture(P(f->effect, "image"), tex);
			DrawTech(f->effect, "ShowSource", tex, w, h); /* sRGB code values, as the camera gives them */
			gs_enable_framebuffer_srgb(srgb);
			gs_blend_state_pop();
			gs_texrender_end(tr);
			UnbindTextures();
			gs_stagesurf_t *stage = gs_stagesurface_create(w, h, GS_RGBA);
			if (stage) {
				gs_stage_texture(stage, gs_texrender_get_texture(tr));
				uint8_t *data = nullptr;
				uint32_t linesize = 0;
				if (gs_stagesurface_map(stage, &data, &linesize)) {
					rgba.resize((size_t)w * h * 4);
					for (uint32_t y = 0; y < h; y++)
						std::memcpy(&rgba[(size_t)y * w * 4], data + (size_t)y * linesize, (size_t)w * 4);
					gs_stagesurface_unmap(stage);
					ok = true;
				}
				gs_stagesurface_destroy(stage);
			}
		}
		if (tr)
			gs_texrender_destroy(tr);
	}
	obs_leave_graphics();
	obs_source_release(filter);
	if (!ok) {
		rgba.clear();
		w = h = 0;
	}
	return ok;
}

bool InputAiStatus(obs_source_t *input, AiStatus &out)
{
	std::lock_guard<std::mutex> lock(g_listM);
	for (KeyFilter *f : g_list) {
		if (obs_filter_get_parent(f->self) != input)
			continue;
		std::lock_guard<std::mutex> k(f->m);
		if (!f->ai || f->key.mode != KeyMode::Ai)
			return false;
		out = f->ai->Status();
		return true;
	}
	return false;
}

int64_t InputAiAudioDelayNs(obs_source_t *input)
{
	std::lock_guard<std::mutex> lock(g_listM);
	int64_t ns = 0;
	for (KeyFilter *f : g_list)
		if (obs_filter_get_parent(f->self) == input)
			ns += f->audioApplied.load();
	return ns;
}

int64_t InputSoundDelayNs(obs_source_t *input)
{
	return input ? std::max<int64_t>(0, obs_source_get_sync_offset(input) - InputAiAudioDelayNs(input)) : 0;
}

void SetInputSoundDelayNs(obs_source_t *input, int64_t ns)
{
	if (input)
		obs_source_set_sync_offset(input, std::max<int64_t>(0, ns) + InputAiAudioDelayNs(input));
}

bool WaitInputAi(obs_source_t *input, int ms)
{
	const uint64_t until = os_gettime_ns() + (uint64_t)ms * 1000000ULL;
	while (os_gettime_ns() < until) {
		AiStatus s;
		if (InputAiStatus(input, s) && (s.fps > 0.0 || s.ms > 0.0))
			return true;
		os_sleep_ms(20);
	}
	return false;
}

std::vector<KeyCost> KeyCosts()
{
	std::vector<KeyCost> out;
	std::lock_guard<std::mutex> lock(g_listM);
	const uint64_t now = os_gettime_ns();
	for (KeyFilter *f : g_list) {
		obs_source_t *parent = obs_filter_get_parent(f->self);
		if (!parent)
			continue;
		KeyCost c;
		c.input = obs_source_get_name(parent) ? obs_source_get_name(parent) : "";
		{
			std::lock_guard<std::mutex> k(f->m);
			c.luma = f->key.mode == KeyMode::Luma;
			c.masks = (int)f->key.masks.size();
			if (f->key.bypass)
				continue;
		}
		c.width = f->srcW.load();
		c.height = f->srcH.load();
		std::lock_guard<std::mutex> s(f->statsM);
		if (!f->statRenders && !f->renders)
			continue; /* not drawn anywhere */
		c.cpuMs = f->cpuMs;
		c.renders = f->renders;
		c.gpuMs = f->gpuStamp && now - f->gpuStamp < 3000000000ULL ? f->gpuMs : -1.0;
		out.push_back(c);
	}
	return out;
}

void SetKeyTiming(bool on)
{
	g_timing = on;
}

} // namespace myobs
