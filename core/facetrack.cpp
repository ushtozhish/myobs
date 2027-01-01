// MyOBS «Лицо»: face tracking - see facetrack.hpp.
#include "facetrack.hpp"
#include "aimatte.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#if __has_include(<onnxruntime_cxx_api.h>)
#define MYOBS_FACE_ORT 1
#ifndef ORT_API_MANUAL_INIT
#define ORT_API_MANUAL_INIT
#endif
#include <onnxruntime_cxx_api.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#else
#define MYOBS_FACE_ORT 0
#endif

#ifndef QT_TRANSLATE_NOOP
#define QT_TRANSLATE_NOOP(ctx, text) text
#endif

namespace myobs {

namespace {

constexpr float kPi = 3.14159265358979f;

/* an average face (face units x1000: x along the eyes, y down, z away from the camera; origin between the
 * eye centres), all 468 points of MediaPipe's Face Mesh - measured by the network on a frontal portrait */
const int16_t kAvgFace[kFacePoints * 3] = {
#include "facetrack_avg.inc"
};

double NowSec()
{
	using namespace std::chrono;
	return duration<double>(steady_clock::now().time_since_epoch()).count();
}

struct V2 {
	float x, y;
};

} // namespace

/* ---- point groups ---- */

const std::vector<int> &FaceOvalIndices()
{
	static const std::vector<int> v = {10,  338, 297, 332, 284, 251, 389, 356, 454, 323, 361, 288, 397, 365, 379, 378, 400, 377,
					   152, 148, 176, 149, 150, 136, 172, 58,  132, 93,  234, 127, 162, 21,  54,  103, 67,  109};
	return v;
}
const std::vector<int> &FaceRightEyeIndices()
{
	static const std::vector<int> v = {33, 7, 163, 144, 145, 153, 154, 155, 133, 173, 157, 158, 159, 160, 161, 246};
	return v;
}
const std::vector<int> &FaceLeftEyeIndices()
{
	static const std::vector<int> v = {263, 249, 390, 373, 374, 380, 381, 382, 362, 398, 384, 385, 386, 387, 388, 466};
	return v;
}
const std::vector<int> &FaceLipsIndices()
{
	static const std::vector<int> v = {61, 146, 91, 181, 84, 17, 314, 405, 321, 375, 291, 409, 270, 269, 267, 0, 37, 39, 40, 185};
	return v;
}
static const std::vector<int> &RightBrow()
{
	static const std::vector<int> v = {46, 53, 52, 65, 55, 107, 66, 105, 63, 70};
	return v;
}
static const std::vector<int> &LeftBrow()
{
	static const std::vector<int> v = {276, 283, 282, 295, 285, 336, 296, 334, 293, 300};
	return v;
}

/* ---- axes ---- */

static FacePoint Mean(const FaceShape &f, const std::vector<int> &idx)
{
	FacePoint m;
	for (int i : idx) {
		m.x += f.pts[(size_t)i].x;
		m.y += f.pts[(size_t)i].y;
		m.z += f.pts[(size_t)i].z;
	}
	const float n = (float)idx.size();
	m.x /= n;
	m.y /= n;
	m.z /= n;
	return m;
}

FaceAxes FaceAxesOf(const FaceShape &f)
{
	FaceAxes a;
	const FacePoint r = Mean(f, FaceRightEyeIndices()), l = Mean(f, FaceLeftEyeIndices());
	float X[3] = {l.x - r.x, l.y - r.y, l.z - r.z};
	const float iod = std::sqrt(X[0] * X[0] + X[1] * X[1] + X[2] * X[2]);
	a.ox = (l.x + r.x) * 0.5f;
	a.oy = (l.y + r.y) * 0.5f;
	a.iod = iod;
	if (iod < 1e-3f)
		return a;
	const float xh[3] = {X[0] / iod, X[1] / iod, X[2] / iod};
	const FacePoint top = f.pts[10], chin = f.pts[152];
	float Y[3] = {chin.x - top.x, chin.y - top.y, chin.z - top.z};
	const float d = Y[0] * xh[0] + Y[1] * xh[1] + Y[2] * xh[2];
	for (int k = 0; k < 3; k++)
		Y[k] -= d * xh[k];
	const float yl = std::sqrt(Y[0] * Y[0] + Y[1] * Y[1] + Y[2] * Y[2]);
	a.exx = X[0];
	a.exy = X[1];
	if (yl > 1e-3f) {
		a.eyx = Y[0] / yl * iod;
		a.eyy = Y[1] / yl * iod;
	} else {
		a.eyx = -X[1];
		a.eyy = X[0];
	}
	return a;
}

/* ---- masks ---- */

const char *FaceMaskName(FaceMaskKind k)
{
	switch (k) {
	case FaceMaskKind::Sunglasses:
		return QT_TRANSLATE_NOOP("Core", "Sunglasses");
	case FaceMaskKind::Carnival:
		return QT_TRANSLATE_NOOP("Core", "Carnival half mask");
	case FaceMaskKind::Cat:
		return QT_TRANSLATE_NOOP("Core", "Cat: ears, nose, whiskers");
	case FaceMaskKind::Crown:
		return QT_TRANSLATE_NOOP("Core", "Crown");
	case FaceMaskKind::Moustache:
		return QT_TRANSLATE_NOOP("Core", "Moustache");
	case FaceMaskKind::Medical:
		return QT_TRANSLATE_NOOP("Core", "Medical mask");
	default:
		return QT_TRANSLATE_NOOP("Core", "No mask");
	}
}

const char *FaceMaskKey(FaceMaskKind k)
{
	static const char *keys[] = {"none", "sunglasses", "carnival", "cat", "crown", "moustache", "medical"};
	const int i = (int)k;
	return i >= 0 && i < kFaceMaskKinds ? keys[i] : "none";
}

FaceMaskKind FaceMaskFromKey(const std::string &key)
{
	for (int i = 0; i < kFaceMaskKinds; i++)
		if (key == FaceMaskKey((FaceMaskKind)i))
			return (FaceMaskKind)i;
	return FaceMaskKind::None;
}

/* the canvases of tools/face/draw_masks.py: centre and width in face units */
std::vector<FaceMaskPart> FaceMaskParts(FaceMaskKind k)
{
	switch (k) {
	case FaceMaskKind::Sunglasses:
		return {{"sunglasses.png", 0.0f, 0.0f, 2.4f}};
	case FaceMaskKind::Carnival:
		return {{"carnival.png", 0.0f, -0.175f, 2.7f}};
	case FaceMaskKind::Cat:
		return {{"cat_ears.png", 0.0f, -1.65f, 3.0f}, {"cat_nose.png", 0.0f, 0.715f, 3.4f}};
	case FaceMaskKind::Crown:
		return {{"crown.png", 0.0f, -1.75f, 1.8f}};
	case FaceMaskKind::Moustache:
		return {{"moustache.png", 0.0f, 0.79f, 1.4f}};
	case FaceMaskKind::Medical:
		return {{"medical.png", 0.0f, 0.95f, 2.5f}};
	default:
		return {};
	}
}

FaceQuad FaceMaskQuad(const FaceAxes &a, const FaceMaskPart &p, float aspect)
{
	const float hw = p.width * 0.5f, hh = p.width * aspect * 0.5f;
	const float u0 = p.cx - hw, v0 = p.cy - hh;
	FaceQuad q;
	q.x = a.ox + a.exx * u0 + a.eyx * v0;
	q.y = a.oy + a.exy * u0 + a.eyy * v0;
	q.ax = a.exx * p.width;
	q.ay = a.exy * p.width;
	q.bx = a.eyx * p.width * aspect;
	q.by = a.eyy * p.width * aspect;
	return q;
}

/* ---- the field ---- */

void FaceFieldSize(uint32_t frameW, uint32_t frameH, uint32_t &w, uint32_t &h)
{
	if (!frameW || !frameH) {
		w = h = 0;
		return;
	}
	w = std::clamp<uint32_t>((frameW + 3) / 4, 8, 480);
	h = std::max<uint32_t>(8, (uint32_t)std::lround((double)w * frameH / frameW));
}

namespace {

bool Inside(const std::vector<V2> &poly, float x, float y)
{
	bool in = false;
	for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
		const V2 &a = poly[i], &b = poly[j];
		if ((a.y > y) != (b.y > y) && x < (b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x)
			in = !in;
	}
	return in;
}

/* coverage (4 x 4 samples per cell) of a polygon on a w x h grid, combined into buf by max */
void Raster(const std::vector<V2> &poly, int w, int h, std::vector<float> &buf)
{
	if (poly.size() < 3)
		return;
	float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
	for (const V2 &p : poly) {
		x0 = std::min(x0, p.x);
		y0 = std::min(y0, p.y);
		x1 = std::max(x1, p.x);
		y1 = std::max(y1, p.y);
	}
	const int cx0 = std::max(0, (int)std::floor(x0)), cy0 = std::max(0, (int)std::floor(y0));
	const int cx1 = std::min(w - 1, (int)std::ceil(x1)), cy1 = std::min(h - 1, (int)std::ceil(y1));
	for (int y = cy0; y <= cy1; y++)
		for (int x = cx0; x <= cx1; x++) {
			int n = 0;
			for (int sy = 0; sy < 4; sy++)
				for (int sx = 0; sx < 4; sx++)
					n += Inside(poly, x + (sx + 0.5f) / 4.0f, y + (sy + 0.5f) / 4.0f);
			float &v = buf[(size_t)y * w + x];
			v = std::max(v, n / 16.0f);
		}
}

/* box blur (radius r), twice: close to a Gaussian */
void Blur(std::vector<float> &buf, int w, int h, int r)
{
	if (r < 1)
		return;
	std::vector<float> tmp(buf.size());
	for (int pass = 0; pass < 2; pass++) {
		for (int y = 0; y < h; y++) {
			double s = 0;
			int n = 0;
			for (int x = -r; x <= r; x++)
				if (x >= 0 && x < w) {
					s += buf[(size_t)y * w + x];
					n++;
				}
			for (int x = 0; x < w; x++) {
				tmp[(size_t)y * w + x] = (float)(s / n);
				const int out = x - r, in = x + r + 1;
				if (out >= 0) {
					s -= buf[(size_t)y * w + out];
					n--;
				}
				if (in < w) {
					s += buf[(size_t)y * w + in];
					n++;
				}
			}
		}
		for (int x = 0; x < w; x++) {
			double s = 0;
			int n = 0;
			for (int y = -r; y <= r; y++)
				if (y >= 0 && y < h) {
					s += tmp[(size_t)y * w + x];
					n++;
				}
			for (int y = 0; y < h; y++) {
				buf[(size_t)y * w + x] = (float)(s / n);
				const int out = y - r, in = y + r + 1;
				if (out >= 0) {
					s -= tmp[(size_t)out * w + x];
					n--;
				}
				if (in < h) {
					s += tmp[(size_t)in * w + x];
					n++;
				}
			}
		}
	}
}

std::vector<V2> Poly(const FaceShape &f, const std::vector<int> &idx, float sx, float sy, float grow = 1.0f)
{
	std::vector<V2> out;
	out.reserve(idx.size());
	float mx = 0, my = 0;
	for (int i : idx) {
		mx += f.pts[(size_t)i].x;
		my += f.pts[(size_t)i].y;
	}
	mx /= idx.size();
	my /= idx.size();
	for (int i : idx) {
		const FacePoint &p = f.pts[(size_t)i];
		out.push_back({(mx + (p.x - mx) * grow) * sx, (my + (p.y - my) * grow) * sy});
	}
	return out;
}

} // namespace

void BuildFaceField(const std::vector<FaceShape> &faces, uint32_t frameW, uint32_t frameH, const FaceWarp &warp, FaceField &out)
{
	FaceFieldSize(frameW, frameH, out.w, out.h);
	const int w = (int)out.w, h = (int)out.h;
	out.px.assign((size_t)w * h * 4, 0.0f);
	if (!w || !h || faces.empty())
		return;
	const float sx = (float)w / frameW, sy = (float)h / frameH;
	std::vector<float> skin((size_t)w * h, 0.0f), holes((size_t)w * h, 0.0f), eyes((size_t)w * h, 0.0f);
	float maxIod = 0.0f;
	for (const FaceShape &f : faces) {
		const FaceAxes a = FaceAxesOf(f);
		maxIod = std::max(maxIod, a.iod * sx);
		Raster(Poly(f, FaceOvalIndices(), sx, sy, 0.97f), w, h, skin);
		Raster(Poly(f, FaceRightEyeIndices(), sx, sy, 1.6f), w, h, holes);
		Raster(Poly(f, FaceLeftEyeIndices(), sx, sy, 1.6f), w, h, holes);
		Raster(Poly(f, RightBrow(), sx, sy, 1.35f), w, h, holes);
		Raster(Poly(f, LeftBrow(), sx, sy, 1.35f), w, h, holes);
		Raster(Poly(f, FaceLipsIndices(), sx, sy, 1.12f), w, h, holes);
		Raster(Poly(f, FaceRightEyeIndices(), sx, sy, 1.25f), w, h, eyes);
		Raster(Poly(f, FaceLeftEyeIndices(), sx, sy, 1.25f), w, h, eyes);
	}
	const int r = std::max(1, (int)std::lround(maxIod * 0.06f));
	Blur(holes, w, h, std::max(1, r / 2));
	for (size_t i = 0; i < skin.size(); i++)
		skin[i] *= 1.0f - holes[i];
	Blur(skin, w, h, r);
	for (size_t i = 0; i < skin.size(); i++) /* the eyes themselves stay out, however soft the edge */
		skin[i] *= 1.0f - std::min(1.0f, eyes[i] * 1.2f);
	Blur(eyes, w, h, 1);
	for (size_t i = 0; i < skin.size(); i++) {
		out.px[i * 4 + 2] = std::clamp(skin[i], 0.0f, 1.0f);
		out.px[i * 4 + 3] = std::clamp(eyes[i] * 1.5f, 0.0f, 1.0f);
	}
	/* the warps: where each output cell samples the input (inverse mapping), in field cells */
	const float eyesK = std::clamp(warp.eyes, 0.0f, 1.0f) * 0.22f, slim = std::clamp(warp.slim, 0.0f, 1.0f);
	if (eyesK <= 0.0f && slim <= 0.0f)
		return;
	static const int rightCheek[] = {93, 132, 58, 172, 136, 150, 149};
	static const int leftCheek[] = {323, 361, 288, 397, 365, 379, 378};
	static const float weight[] = {0.35f, 0.6f, 0.85f, 1.0f, 1.0f, 0.8f, 0.55f};
	for (const FaceShape &f : faces) {
		const FaceAxes a = FaceAxesOf(f);
		const float iod = a.iod * sx;
		if (iod < 1.0f)
			continue;
		/* the face's box in cells, with room around it */
		float bx0 = 1e9f, by0 = 1e9f, bx1 = -1e9f, by1 = -1e9f;
		for (const FacePoint &p : f.pts) {
			bx0 = std::min(bx0, p.x * sx);
			by0 = std::min(by0, p.y * sy);
			bx1 = std::max(bx1, p.x * sx);
			by1 = std::max(by1, p.y * sy);
		}
		const int x0 = std::max(0, (int)(bx0 - iod * 0.6f)), x1 = std::min(w - 1, (int)(bx1 + iod * 0.6f));
		const int y0 = std::max(0, (int)(by0 - iod * 0.6f)), y1 = std::min(h - 1, (int)(by1 + iod * 0.6f));
		struct Eye {
			float cx, cy, r;
		} eyeC[2];
		for (int e = 0; e < 2; e++) {
			const auto &idx = e ? FaceLeftEyeIndices() : FaceRightEyeIndices();
			const FacePoint c = Mean(f, idx);
			const FacePoint &p0 = f.pts[(size_t)idx[0]], &p8 = f.pts[(size_t)idx[8]];
			const float ew = std::hypot((p0.x - p8.x) * sx, (p0.y - p8.y) * sy);
			eyeC[e] = {c.x * sx, c.y * sy, std::max(ew * 1.05f, iod * 0.3f)};
		}
		/* inward direction of the face (along ex, on the picture) */
		float dx = a.exx * sx, dy = a.exy * sy;
		const float dl = std::hypot(dx, dy);
		if (dl > 1e-4f) {
			dx /= dl;
			dy /= dl;
		}
		const float rs = iod * 0.65f, push = slim * 0.085f * iod;
		for (int y = y0; y <= y1; y++)
			for (int x = x0; x <= x1; x++) {
				const float px = x + 0.5f, py = y + 0.5f;
				float ux = 0.0f, uy = 0.0f;
				if (eyesK > 0.0f)
					for (const Eye &e : eyeC) {
						const float ex = px - e.cx, ey = py - e.cy, d2 = (ex * ex + ey * ey) / (e.r * e.r);
						if (d2 < 1.0f) {
							const float k = -eyesK * (1.0f - d2) * (1.0f - d2);
							ux += ex * k;
							uy += ey * k;
						}
					}
				if (push > 0.0f)
					for (int side = 0; side < 2; side++) {
						const int *idx = side ? leftCheek : rightCheek;
						const float dir = side ? -1.0f : 1.0f; /* right cheek (picture left) goes right */
						for (int k = 0; k < 7; k++) {
							const FacePoint &p = f.pts[(size_t)idx[k]];
							const float ax = p.x * sx - px, ay = p.y * sy - py, d2 = (ax * ax + ay * ay) / (rs * rs);
							if (d2 < 1.0f) {
								const float fall = (1.0f - d2) * (1.0f - d2) * weight[k];
								ux -= dir * dx * push * fall;
								uy -= dir * dy * push * fall;
							}
						}
					}
				float *o = &out.px[((size_t)y * w + x) * 4];
				o[0] += ux / w;
				o[1] += uy / h;
			}
	}
}

/* ---- One-Euro ---- */

float OneEuro::Filter(float v, double t, float scale)
{
	if (!init_ || t <= t_) {
		if (!init_) {
			x_ = v;
			dx_ = 0.0f;
			t_ = t;
			init_ = true;
		}
		return x_;
	}
	const double dt = std::min(1.0, t - t_);
	t_ = t;
	auto alpha = [dt](float cutoff) {
		const double tau = 1.0 / (2.0 * kPi * cutoff);
		return (float)(1.0 / (1.0 + tau / dt));
	};
	const float dv = (v - x_) * scale / (float)dt;
	const float ad = alpha(dCutoff_);
	dx_ = dx_ + ad * (dv - dx_);
	const float cutoff = minCutoff_ + beta_ * std::fabs(dx_);
	const float a = alpha(cutoff);
	x_ = x_ + a * (v - x_);
	return x_;
}

/* ---- synthetic face ---- */

FaceShape SyntheticFace(float cx, float cy, float iod, float roll, float yaw)
{
	FaceShape f;
	f.score = 1.0f;
	const float yawA = std::clamp(yaw, -1.0f, 1.0f) * 0.9f;
	const float cr = std::cos(roll), sr = std::sin(roll), cyw = std::cos(yawA), syw = std::sin(yawA);
	for (int i = 0; i < kFacePoints; i++) {
		float u = kAvgFace[i * 3] / 1000.0f, v = kAvgFace[i * 3 + 1] / 1000.0f, z = kAvgFace[i * 3 + 2] / 1000.0f;
		/* turn around the vertical axis through the head's middle (0.6 units behind the eyes) */
		const float zc = z - 0.6f;
		const float u2 = u * cyw - zc * syw, z2 = u * syw + zc * cyw + 0.6f;
		const float x = u2 * cr - v * sr, y = u2 * sr + v * cr;
		f.pts[(size_t)i] = {cx + x * iod, cy + y * iod, z2 * iod};
	}
	return f;
}

std::string FaceMasksDir()
{
	if (const char *e = std::getenv("MYOBS_FACE_MASKS"); e && *e) {
		std::string d = e;
		if (d.back() != '/' && d.back() != '\\')
			d += '/';
		return d;
	}
	std::string ai = AiDir(); /* <exe dir>/ai/ */
	if (ai.size() >= 3 && ai.compare(ai.size() - 3, 3, "ai/") == 0 && !std::getenv("MYOBS_AI_DIR"))
		return ai.substr(0, ai.size() - 3) + "face-masks/";
	return ai + "../face-masks/";
}

/* ---- the tracker ---- */

namespace {

/* a square crop of the frame turned by theta: centre, side (pixels) */
struct Roi {
	float cx = 0, cy = 0, size = 0, theta = 0;
};

/* the frame (RGBA 8-bit) sampled bilinearly into an n x n RGB float crop, value = a * code/255 + b */
void Crop(const std::vector<uint8_t> &img, int w, int h, const Roi &r, int n, float a, float b, float *out)
{
	const float c = std::cos(r.theta), s = std::sin(r.theta);
	for (int j = 0; j < n; j++)
		for (int i = 0; i < n; i++) {
			const float lu = ((i + 0.5f) / n - 0.5f) * r.size, lv = ((j + 0.5f) / n - 0.5f) * r.size;
			const float x = r.cx + lu * c - lv * s - 0.5f, y = r.cy + lu * s + lv * c - 0.5f;
			float rgb[3] = {0, 0, 0};
			const int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
			const float fx = x - x0, fy = y - y0;
			for (int k = 0; k < 4; k++) {
				const int xx = x0 + (k & 1), yy = y0 + (k >> 1);
				const float wgt = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
				if (xx < 0 || yy < 0 || xx >= w || yy >= h || wgt <= 0)
					continue;
				const uint8_t *p = &img[((size_t)yy * w + xx) * 4];
				rgb[0] += p[0] * wgt;
				rgb[1] += p[1] * wgt;
				rgb[2] += p[2] * wgt;
			}
			float *o = out + ((size_t)j * n + i) * 3;
			for (int k = 0; k < 3; k++)
				o[k] = rgb[k] / 255.0f * a + b;
		}
}

struct Detection {
	float cx, cy, w, h, score;
	float kp[6][2];
};

float Iou(const Detection &a, const Detection &b)
{
	const float ix = std::max(0.0f, std::min(a.cx + a.w / 2, b.cx + b.w / 2) - std::max(a.cx - a.w / 2, b.cx - b.w / 2));
	const float iy = std::max(0.0f, std::min(a.cy + a.h / 2, b.cy + b.h / 2) - std::max(a.cy - a.h / 2, b.cy - b.h / 2));
	const float in = ix * iy, un = a.w * a.h + b.w * b.h - in;
	return un > 0 ? in / un : 0.0f;
}

const std::vector<std::pair<float, float>> &Anchors()
{
	static const std::vector<std::pair<float, float>> a = [] {
		std::vector<std::pair<float, float>> v;
		const int strides[2] = {8, 16}, per[2] = {2, 6};
		for (int l = 0; l < 2; l++) {
			const int g = 128 / strides[l];
			for (int y = 0; y < g; y++)
				for (int x = 0; x < g; x++)
					for (int k = 0; k < per[l]; k++)
						v.push_back({(x + 0.5f) / g, (y + 0.5f) / g});
		}
		return v;
	}();
	return a;
}

Roi RoiFromPoints(const FaceShape &f)
{
	const FacePoint &r = f.pts[33], &l = f.pts[263];
	Roi roi;
	roi.theta = std::atan2(l.y - r.y, l.x - r.x);
	const float c = std::cos(roi.theta), s = std::sin(roi.theta);
	float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f;
	for (const FacePoint &p : f.pts) {
		const float u = p.x * c + p.y * s, v = -p.x * s + p.y * c;
		u0 = std::min(u0, u);
		u1 = std::max(u1, u);
		v0 = std::min(v0, v);
		v1 = std::max(v1, v);
	}
	const float mu = (u0 + u1) / 2, mv = (v0 + v1) / 2;
	roi.cx = mu * c - mv * s;
	roi.cy = mu * s + mv * c;
	roi.size = std::max(u1 - u0, v1 - v0) * 1.5f;
	return roi;
}

struct Track {
	int id = 0;
	FaceShape raw, smooth;
	Roi roi;
	std::vector<OneEuro> filters;
	float score = 0.0f;
};

} // namespace

struct FaceTracker::Impl {
	std::mutex m;
	std::condition_variable cv;
	bool quit = false;
	bool pending = false;
	uint64_t inFrame = 0, inT = 0;
	std::vector<uint8_t> in;
	uint32_t inW = 0, inH = 0;
	int maxFaces = 2;
	FaceWarp warp;
	bool testMode = false;
	std::vector<FaceShape> testFaces;
	bool haveOut = false;
	FaceResult out;
	uint64_t lastDone = 0;
	FaceStatus status;
	std::thread worker;

	/* worker only */
	std::vector<Track> tracks;
	int nextId = 1;
	uint64_t framesSinceDetect = 1000;

	void Run();
};

FaceTracker::FaceTracker() : d_(std::make_unique<Impl>())
{
	d_->worker = std::thread([this]() { d_->Run(); });
}

FaceTracker::~FaceTracker()
{
	{
		std::lock_guard<std::mutex> lock(d_->m);
		d_->quit = true;
	}
	d_->cv.notify_all();
	if (d_->worker.joinable())
		d_->worker.join();
}

void FaceTracker::Push(uint64_t frame, uint64_t tNs, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride, int maxFaces, const FaceWarp &warp)
{
	std::lock_guard<std::mutex> lock(d_->m);
	if (d_->pending)
		d_->status.dropped++;
	d_->in.resize((size_t)w * h * 4);
	for (uint32_t y = 0; y < h; y++)
		std::memcpy(&d_->in[(size_t)y * w * 4], rgba + (size_t)y * stride, (size_t)w * 4);
	d_->inW = w;
	d_->inH = h;
	d_->inFrame = frame;
	d_->inT = tNs;
	d_->maxFaces = std::clamp(maxFaces, 1, kMaxFaces);
	d_->warp = warp;
	d_->pending = true;
	d_->cv.notify_all();
}

bool FaceTracker::Take(uint64_t afterFrame, FaceResult &out)
{
	std::lock_guard<std::mutex> lock(d_->m);
	if (!d_->haveOut || d_->out.frame <= afterFrame)
		return false;
	out = d_->out;
	return true;
}

FaceStatus FaceTracker::Status()
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->status;
}

bool FaceTracker::WaitIdle(int ms)
{
	std::unique_lock<std::mutex> lock(d_->m);
	return d_->cv.wait_for(lock, std::chrono::milliseconds(ms), [this]() { return !d_->pending && d_->lastDone >= d_->inFrame; });
}

void FaceTracker::SetTestFaces(const std::vector<FaceShape> &faces)
{
	std::lock_guard<std::mutex> lock(d_->m);
	d_->testMode = !faces.empty();
	d_->testFaces = faces;
}

void FaceTracker::Impl::Run()
{
	std::string why;
#if MYOBS_FACE_ORT
	std::unique_ptr<Ort::Session> det, lm;
	bool gpu = false;
	void *envp = nullptr, *dmlp = nullptr;
	if (AiRuntime(&envp, &dmlp, &why) && envp) {
		Ort::Env &env = *static_cast<Ort::Env *>(envp);
		using AppendDml = OrtStatus *(ORT_API_CALL *)(OrtSessionOptions *, int);
		auto appendDml = reinterpret_cast<AppendDml>(dmlp);
		auto open = [&](const std::string &file, bool dml, std::unique_ptr<Ort::Session> &s) -> bool {
			try {
				Ort::SessionOptions o;
				o.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
				o.AddConfigEntry("session.intra_op.allow_spinning", "0"); /* no idle spinning (aimatte.cpp) */
				o.AddConfigEntry("session.inter_op.allow_spinning", "0");
				if (dml) {
					o.DisableMemPattern();
					o.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
					Ort::ThrowOnError(appendDml(o, 0));
				} else {
					o.SetIntraOpNumThreads(std::max(1u, std::min(4u, std::thread::hardware_concurrency() / 2)));
				}
				const std::string path = AiDir() + file;
#ifdef _WIN32
				const int n = MultiByteToWideChar(CP_UTF8, 0, path.data(), (int)path.size(), nullptr, 0);
				std::wstring wp((size_t)n, L'\0');
				MultiByteToWideChar(CP_UTF8, 0, path.data(), (int)path.size(), wp.data(), n);
				s = std::make_unique<Ort::Session>(env, wp.c_str(), o);
#else
				s = std::make_unique<Ort::Session>(env, path.c_str(), o);
#endif
				return true;
			} catch (const std::exception &e) {
				why = std::string(dml ? "DirectML: " : "CPU: ") + file + ": " + e.what();
				s.reset();
				return false;
			}
		};
		const char *noGpu = std::getenv("MYOBS_AI_CPU");
		gpu = appendDml && !(noGpu && *noGpu) && open("face_detection_short_range.onnx", true, det) && open("face_landmark.onnx", true, lm);
		if (!gpu) {
			det.reset();
			lm.reset();
			if (open("face_detection_short_range.onnx", false, det))
				open("face_landmark.onnx", false, lm);
		}
		if (!lm)
			det.reset();
	}
	{
		std::lock_guard<std::mutex> lock(m);
		status.ready = lm != nullptr;
		status.gpu = gpu;
		status.device = lm ? (gpu ? "DirectML" : "CPU") : "";
		status.model = "MediaPipe BlazeFace + Face Mesh 468";
		status.error = lm ? std::string() : why;
	}
	Ort::MemoryInfo mi = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
	std::vector<float> detIn(128 * 128 * 3), lmIn(192 * 192 * 3);

	/* detector on one square tile (x0, y0, side) of the frame */
	auto detectTile = [&](const std::vector<uint8_t> &img, int w, int h, float x0, float y0, float side, std::vector<Detection> &found) {
		Roi r;
		r.cx = x0 + side / 2;
		r.cy = y0 + side / 2;
		r.size = side;
		Crop(img, w, h, r, 128, 2.0f, -1.0f, detIn.data());
		const int64_t shape[4] = {1, 128, 128, 3};
		Ort::Value t = Ort::Value::CreateTensor<float>(mi, detIn.data(), detIn.size(), shape, 4);
		static const char *inNames[] = {"input"};
		static const char *outNames[] = {"regressors", "classificators"};
		auto outs = det->Run(Ort::RunOptions{nullptr}, inNames, &t, 1, outNames, 2);
		const float *reg = outs[0].GetTensorData<float>(), *cls = outs[1].GetTensorData<float>();
		const auto &an = Anchors();
		const float k = side / 128.0f;
		for (size_t i = 0; i < an.size(); i++) {
			const float sc = 1.0f / (1.0f + std::exp(-std::clamp(cls[i], -100.0f, 100.0f)));
			if (sc < 0.5f)
				continue;
			const float *q = reg + i * 16;
			Detection d;
			d.score = sc;
			d.cx = x0 + (q[0] + an[i].first * 128.0f) * k;
			d.cy = y0 + (q[1] + an[i].second * 128.0f) * k;
			d.w = q[2] * k;
			d.h = q[3] * k;
			for (int p = 0; p < 6; p++) {
				d.kp[p][0] = x0 + (q[4 + p * 2] + an[i].first * 128.0f) * k;
				d.kp[p][1] = y0 + (q[5 + p * 2] + an[i].second * 128.0f) * k;
			}
			found.push_back(d);
		}
	};
	/* the landmarks in a crop: false when the network says there is no face */
	auto landmarks = [&](const std::vector<uint8_t> &img, int w, int h, const Roi &r, FaceShape &f) -> bool {
		Crop(img, w, h, r, 192, 1.0f, 0.0f, lmIn.data());
		const int64_t shape[4] = {1, 192, 192, 3};
		Ort::Value t = Ort::Value::CreateTensor<float>(mi, lmIn.data(), lmIn.size(), shape, 4);
		static const char *inNames[] = {"input_1"};
		static const char *outNames[] = {"conv2d_21", "conv2d_31"};
		auto outs = lm->Run(Ort::RunOptions{nullptr}, inNames, &t, 1, outNames, 2);
		const float *p = outs[0].GetTensorData<float>();
		const float flag = 1.0f / (1.0f + std::exp(-std::clamp(outs[1].GetTensorData<float>()[0], -100.0f, 100.0f)));
		f.score = flag;
		if (flag < 0.5f)
			return false;
		const float c = std::cos(r.theta), s = std::sin(r.theta), k = r.size / 192.0f;
		for (int i = 0; i < kFacePoints; i++) {
			const float lu = (p[i * 3] / 192.0f - 0.5f) * r.size, lv = (p[i * 3 + 1] / 192.0f - 0.5f) * r.size;
			f.pts[(size_t)i] = {r.cx + lu * c - lv * s, r.cy + lu * s + lv * c, p[i * 3 + 2] * k};
		}
		return true;
	};
#else
	why = "this build has no ONNX Runtime";
	{
		std::lock_guard<std::mutex> lock(m);
		status.error = why;
	}
#endif
	std::vector<uint8_t> img;
	double avgMs = 0.0;
	uint64_t made = 0;
	double madeStart = NowSec();
	for (;;) {
		uint64_t frame, tNs;
		uint32_t w, h;
		int maxF;
		FaceWarp wp;
		bool test;
		std::vector<FaceShape> tf;
		{
			std::unique_lock<std::mutex> lock(m);
			cv.wait(lock, [this]() { return quit || pending; });
			if (quit)
				return;
			img.swap(in);
			frame = inFrame;
			tNs = inT;
			w = inW;
			h = inH;
			maxF = maxFaces;
			wp = warp;
			test = testMode;
			tf = testFaces;
			pending = false;
		}
		(void)tNs;
		const double t0 = NowSec();
		std::vector<FaceShape> faces;
		std::string err;
		if (test) {
			faces = tf;
			if ((int)faces.size() > maxF)
				faces.resize((size_t)maxF);
		} else {
#if MYOBS_FACE_ORT
			if (lm) {
				try {
					const int W = (int)w, H = (int)h;
					/* the faces followed: their crops from their points of the last frame */
					framesSinceDetect++;
					const bool wantDetect = (int)tracks.size() < maxF && (tracks.empty() ? framesSinceDetect >= 2 : framesSinceDetect >= 10);
					if (wantDetect) {
						framesSinceDetect = 0;
						std::vector<Detection> found;
						const float side = (float)std::min(W, H);
						if (W > H * 1.25f) {
							detectTile(img, W, H, 0.0f, 0.0f, side, found);
							detectTile(img, W, H, (float)W - side, 0.0f, side, found);
						} else if (H > W * 1.25f) {
							detectTile(img, W, H, 0.0f, 0.0f, side, found);
							detectTile(img, W, H, 0.0f, (float)H - side, side, found);
						} else {
							const float s = (float)std::max(W, H);
							detectTile(img, W, H, (W - s) / 2, (H - s) / 2, s, found);
						}
						std::sort(found.begin(), found.end(), [](const Detection &a, const Detection &b) { return a.score > b.score; });
						std::vector<Detection> keep;
						for (const Detection &d : found) {
							bool dup = false;
							for (const Detection &k : keep)
								dup = dup || Iou(d, k) > 0.3f;
							if (!dup)
								keep.push_back(d);
						}
						for (const Detection &d : keep) {
							if ((int)tracks.size() >= maxF)
								break;
							bool known = false;
							for (const Track &t : tracks) {
								const float dx = d.cx - t.roi.cx, dy = d.cy - t.roi.cy;
								known = known || std::hypot(dx, dy) < t.roi.size * 0.35f;
							}
							if (known)
								continue;
							Track t;
							t.id = nextId++;
							t.roi.cx = d.cx;
							t.roi.cy = d.cy;
							t.roi.size = std::max(d.w, d.h) * 1.5f;
							t.roi.theta = std::atan2(d.kp[1][1] - d.kp[0][1], d.kp[1][0] - d.kp[0][0]);
							t.filters.assign(kFacePoints * 3, OneEuro());
							tracks.push_back(std::move(t));
						}
					}
					for (size_t i = 0; i < tracks.size();) {
						Track &t = tracks[i];
						FaceShape f;
						if (t.roi.size < 8.0f || !landmarks(img, W, H, t.roi, f)) {
							tracks.erase(tracks.begin() + (long)i);
							continue;
						}
						f.id = t.id;
						t.raw = f;
						t.score = f.score;
						t.roi = RoiFromPoints(f);
						i++;
					}
					/* two crops on one face: keep the first (the older one) */
					for (size_t i = 0; i < tracks.size(); i++)
						for (size_t j = i + 1; j < tracks.size();) {
							const FaceAxes a = FaceAxesOf(tracks[i].raw), b = FaceAxesOf(tracks[j].raw);
							if (std::hypot(a.ox - b.ox, a.oy - b.oy) < std::max(a.iod, b.iod) * 0.6f)
								tracks.erase(tracks.begin() + (long)j);
							else
								j++;
						}
					const double ts = tNs ? tNs / 1e9 : t0;
					for (Track &t : tracks) {
						float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
						for (const FacePoint &p : t.raw.pts) {
							x0 = std::min(x0, p.x);
							x1 = std::max(x1, p.x);
							y0 = std::min(y0, p.y);
							y1 = std::max(y1, p.y);
						}
						const float scale = 1.0f / std::max(1.0f, ((x1 - x0) + (y1 - y0)) * 0.5f);
						t.smooth = t.raw;
						for (int k = 0; k < kFacePoints; k++) {
							FacePoint &p = t.smooth.pts[(size_t)k];
							p.x = t.filters[(size_t)k * 3].Filter(p.x, ts, scale);
							p.y = t.filters[(size_t)k * 3 + 1].Filter(p.y, ts, scale);
							p.z = t.filters[(size_t)k * 3 + 2].Filter(p.z, ts, scale);
						}
						faces.push_back(t.smooth);
					}
				} catch (const std::exception &e) {
					err = e.what();
					tracks.clear();
				}
			}
#endif
		}
		FaceResult res;
		res.frame = frame;
		res.frameW = w;
		res.frameH = h;
		res.faces = faces;
		BuildFaceField(faces, w, h, wp, res.field);
		const double ms = (NowSec() - t0) * 1000.0;
		avgMs = made ? avgMs * 0.9 + ms * 0.1 : ms;
		made++;
		std::lock_guard<std::mutex> lock(m);
		out = std::move(res);
		haveOut = true;
		lastDone = frame;
		status.ms = avgMs;
		status.faces = (int)faces.size();
		if (!err.empty())
			status.error = err;
		if (test && !status.ready) {
			status.device = status.device.empty() ? "test points" : status.device;
		}
		const double now = NowSec();
		if (now - madeStart >= 1.0) {
			status.fps = made / (now - madeStart);
			made = 0;
			madeStart = now;
		}
		cv.notify_all();
	}
}

} // namespace myobs
