#include "colorgrade.hpp"

#include "layers.hpp"
#include "messages.hpp"

#include <graphics/graphics.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/platform.h>

#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <thread>

namespace myobs {

namespace {
std::atomic<bool> g_selPick{false}; /* the selection eyedropper armed (any thread) */
thread_local bool g_zonesView = false; /* graphics thread: a render for the «Цвет» panel's picture */
constexpr float kLumaR = 0.2126f, kLumaG = 0.7152f, kLumaB = 0.0722f;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kSatScale = 0.5f; /* the selection's saturation 1 = chroma 0.5 */

bool CurveIdentity(const std::vector<CurvePoint> &pts)
{
	if (pts.size() < 2)
		return true;
	for (const CurvePoint &p : pts)
		if (std::fabs(p.x - p.y) > 1e-5f)
			return false;
	return true;
}
} // namespace

bool Grade::IsIdentity() const
{
	if (bypass)
		return true;
	auto wheel0 = [](const GradeWheel &w, float rest) { return w.x == 0.0f && w.y == 0.0f && w.master == rest; };
	if (!wheel0(lift, 0.0f) || !wheel0(gamma, 0.0f) || !wheel0(gain, 1.0f) || !wheel0(offset, 0.0f))
		return false;
	if (contrast != 1.0f || saturation != 1.0f || hue != 0.0f || temperature != 0.0f || tint != 0.0f || exposure != 0.0f)
		return false;
	for (const auto &c : curves)
		if (!CurveIdentity(c))
			return false;
	for (const GradeZone &z : zones)
		if (!z.IsIdentity())
			return false;
	if (showZones || cast.Active() || cast.show)
		return false;
	return lutPath.empty() || lutAmount <= 0.0f;
}

/* ---- .cube ---- */

namespace {

inline bool IsBlank(char c)
{
	return c == ' ' || c == '\t' || c == '\f' || c == '\v';
}

/* one number at p (locale-free; "+1", "1e-05", "-0"); p moves past it */
bool ReadNumber(const char *&p, const char *end, float &v)
{
	while (p < end && IsBlank(*p))
		p++;
	if (p < end && *p == '+')
		p++;
	const auto r = std::from_chars(p, end, v);
	if (r.ec == std::errc::result_out_of_range) {
		/* below the float range (1e-50): zero; above it: refused below as not finite */
		bool tiny = false;
		for (const char *q = p; q < r.ptr; q++)
			if ((*q == 'e' || *q == 'E') && q + 1 < r.ptr && q[1] == '-')
				tiny = true;
		v = tiny ? 0.0f : std::numeric_limits<float>::infinity();
		p = r.ptr;
		return true;
	}
	if (r.ec != std::errc())
		return false;
	p = r.ptr;
	return true;
}

bool KeyIs(const std::string &a, const char *b)
{
	if (a.size() != std::strlen(b))
		return false;
	for (size_t i = 0; i < a.size(); i++)
		if (std::toupper((unsigned char)a[i]) != b[i])
			return false;
	return true;
}

/* a 1D table of n entries (RGB) over [lo, hi] per channel, linear between the entries */
float Table1D(const float *data, int n, float lo, float hi, int c, float x)
{
	const float q = (x - lo) / (hi - lo);
	const float u = (std::isfinite(q) ? std::clamp(q, 0.0f, 1.0f) : 0.0f) * (float)(n - 1);
	const int i0 = std::min((int)u, n - 2);
	const float f = u - (float)i0;
	return data[(size_t)i0 * 3 + c] * (1.0f - f) + data[(size_t)(i0 + 1) * 3 + c] * f;
}

} // namespace

bool ParseCube(const std::string &text, CubeLut &lut, std::string *error)
{
	lut = CubeLut();
	auto fail = [error](const std::string &e) {
		if (error)
			*error = e;
		return false;
	};
	if (text.find('\0') != std::string::npos)
		return fail(kMsgLutNotText);
	const char *p = text.data(), *const end = p + text.size();
	if (end - p >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF)
		p += 3; /* UTF-8 BOM */
	int size1 = 0, size3 = 0;
	float dom[3][2] = {{0, 1}, {0, 1}, {0, 1}}; /* DOMAIN_MIN / MAX (Adobe) */
	float range1[2] = {0, 1}, range3[2] = {0, 1};
	bool hasDomain = false, hasRange1 = false, hasRange3 = false;
	std::vector<float> data;
	size_t expect = 0; /* entries the sizes ask for (0 = not known yet) */
	int lineNo = 0;
	while (p < end) {
		/* one line: \n, \r\n or \r (old Mac) */
		const char *eol = p;
		while (eol < end && *eol != '\n' && *eol != '\r')
			eol++;
		const char *ls = p, *le = eol;
		p = eol;
		if (p < end)
			p += (*p == '\r' && p + 1 < end && p[1] == '\n') ? 2 : 1;
		lineNo++;
		/* comments: whole line or after the values */
		for (const char *q = ls; q < le; q++)
			if (*q == '#') {
				le = q;
				break;
			}
		while (ls < le && IsBlank(*ls))
			ls++;
		while (le > ls && IsBlank(le[-1]))
			le--;
		if (ls == le)
			continue;
		const char c0 = *ls;
		if ((c0 >= '0' && c0 <= '9') || c0 == '-' || c0 == '+' || c0 == '.') {
			float v[3];
			const char *q = ls;
			bool ok = ReadNumber(q, le, v[0]) && ReadNumber(q, le, v[1]) && ReadNumber(q, le, v[2]);
			while (ok && q < le && IsBlank(*q))
				q++;
			if (!ok || q != le)
				return fail(Fill(kMsgLutBadLine, std::to_string(lineNo), std::string(ls, (size_t)std::min<ptrdiff_t>(le - ls, 60))));
			if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2]))
				return fail(Fill(kMsgLutNotFinite, std::to_string(lineNo)));
			if (!expect && (size1 || size3)) {
				/* the sizes come before the data; both = a 1D shaper, then the 3D table (Resolve) */
				if ((size3 && (size3 < 2 || size3 > kMaxLut3d)) || (size1 && (size1 < 2 || size1 > kMaxLut1d)))
					return fail(Fill(kMsgLutSize, std::to_string(size3 ? size3 : size1)));
				expect = (size_t)size1 + (size_t)size3 * size3 * size3;
				data.reserve(expect * 3);
			}
			if (!expect && data.size() / 3 > (size_t)kMaxLut3d * kMaxLut3d * kMaxLut3d + kMaxLut1d)
				return fail(kMsgLutNoSize);
			if (expect && data.size() / 3 >= expect)
				return fail(Fill(kMsgLutCount, std::to_string(expect), std::to_string(expect + 1) + "+"));
			data.insert(data.end(), v, v + 3);
			continue;
		}
		/* a keyword line */
		const char *ke = ls;
		while (ke < le && !IsBlank(*ke))
			ke++;
		const std::string key(ls, ke);
		const char *q = ke;
		auto nums = [&](float *out, int n) {
			for (int i = 0; i < n; i++)
				if (!ReadNumber(q, le, out[i]) || !std::isfinite(out[i]))
					return false;
			return true;
		};
		auto size = [&](int &s) {
			float f = 0;
			if (!nums(&f, 1) || f != std::floor(f) || f < 0 || f > 1e6f)
				return false;
			s = (int)f;
			return true;
		};
		if (KeyIs(key, "TITLE")) {
			const std::string rest(ke, le);
			const size_t q1 = rest.find('"'), q2 = rest.rfind('"');
			lut.title = q1 != std::string::npos && q2 > q1 ? rest.substr(q1 + 1, q2 - q1 - 1) : rest.substr(std::min(rest.size(), rest.find_first_not_of(" \t")));
		} else if (KeyIs(key, "LUT_1D_SIZE")) {
			if (!size(size1))
				return fail(Fill(kMsgLutBadLine, std::to_string(lineNo), std::string(ls, le)));
		} else if (KeyIs(key, "LUT_3D_SIZE")) {
			if (!size(size3))
				return fail(Fill(kMsgLutBadLine, std::to_string(lineNo), std::string(ls, le)));
		} else if (KeyIs(key, "DOMAIN_MIN") || KeyIs(key, "DOMAIN_MAX")) {
			float v[3];
			if (!nums(v, 3))
				return fail(Fill(kMsgLutBadLine, std::to_string(lineNo), std::string(ls, le)));
			const int k = KeyIs(key, "DOMAIN_MIN") ? 0 : 1;
			for (int c = 0; c < 3; c++)
				dom[c][k] = v[c];
			hasDomain = true;
		} else if (KeyIs(key, "LUT_1D_INPUT_RANGE") || KeyIs(key, "LUT_3D_INPUT_RANGE")) {
			float v[2];
			if (!nums(v, 2))
				return fail(Fill(kMsgLutBadLine, std::to_string(lineNo), std::string(ls, le)));
			float *r = KeyIs(key, "LUT_1D_INPUT_RANGE") ? range1 : range3;
			r[0] = v[0];
			r[1] = v[1];
			(r == range1 ? hasRange1 : hasRange3) = true;
		} else {
			/* other keywords are skipped (LUT_IN_VIDEO_RANGE, tools' own lines) */
		}
	}
	if (!size1 && !size3)
		return fail(kMsgLutNoSize);
	if ((size3 && (size3 < 2 || size3 > kMaxLut3d)) || (size1 && (size1 < 2 || size1 > kMaxLut1d)))
		return fail(Fill(kMsgLutSize, std::to_string(size3 ? size3 : size1)));
	const size_t want = (size_t)size1 + (size_t)size3 * size3 * size3;
	if (data.size() != want * 3)
		return fail(Fill(kMsgLutCount, std::to_string(want), std::to_string(data.size() / 3)));
	/* the input range of each table: DOMAIN_MIN / MAX (Adobe) or LUT_xD_INPUT_RANGE (Resolve) */
	float d1[3][2], d3[3][2];
	for (int c = 0; c < 3; c++) {
		d1[c][0] = hasRange1 ? range1[0] : hasDomain ? dom[c][0] : 0.0f;
		d1[c][1] = hasRange1 ? range1[1] : hasDomain ? dom[c][1] : 1.0f;
		d3[c][0] = hasRange3 ? range3[0] : hasDomain && !size1 ? dom[c][0] : (!size1 && hasRange1) ? range1[0] : 0.0f;
		d3[c][1] = hasRange3 ? range3[1] : hasDomain && !size1 ? dom[c][1] : (!size1 && hasRange1) ? range1[1] : 1.0f;
		if (!(d1[c][1] > d1[c][0]) || !(d3[c][1] > d3[c][0]))
			return fail(kMsgLutDomain);
	}
	if (size3 && !size1) {
		lut.is3d = true;
		lut.size = size3;
		lut.data = std::move(data);
		for (int c = 0; c < 3; c++) {
			lut.domainMin[c] = d3[c][0];
			lut.domainMax[c] = d3[c][1];
		}
	} else if (size1 && !size3) {
		lut.is3d = false;
		for (int c = 0; c < 3; c++) {
			lut.domainMin[c] = d1[c][0];
			lut.domainMax[c] = d1[c][1];
		}
		if (size1 <= kGpuLut1d) {
			lut.size = size1;
			lut.data = std::move(data);
		} else { /* a long 1D table (4096..65536): resampled to what the GPU table holds */
			lut.size = kGpuLut1d;
			lut.data.resize((size_t)kGpuLut1d * 3);
			for (int i = 0; i < kGpuLut1d; i++)
				for (int c = 0; c < 3; c++) {
					const float x = d1[c][0] + (d1[c][1] - d1[c][0]) * (float)i / (float)(kGpuLut1d - 1);
					lut.data[(size_t)i * 3 + c] = Table1D(data.data(), size1, d1[c][0], d1[c][1], c, x);
				}
		}
	} else {
		/* shaper + 3D (Resolve): baked into one 3D table over the shaper's input range */
		CubeLut cube;
		cube.is3d = true;
		cube.size = size3;
		cube.data.assign(data.begin() + (ptrdiff_t)size1 * 3, data.end());
		for (int c = 0; c < 3; c++) {
			cube.domainMin[c] = d3[c][0];
			cube.domainMax[c] = d3[c][1];
		}
		const int m = std::clamp(size3, 33, 65);
		lut.is3d = true;
		lut.size = m;
		lut.data.resize((size_t)m * m * m * 3);
		for (int b = 0; b < m; b++)
			for (int g = 0; g < m; g++)
				for (int r = 0; r < m; r++) {
					const int idx[3] = {r, g, b};
					float in[3], out[3];
					for (int c = 0; c < 3; c++) {
						const float x = d1[c][0] + (d1[c][1] - d1[c][0]) * (float)idx[c] / (float)(m - 1);
						in[c] = Table1D(data.data(), size1, d1[c][0], d1[c][1], c, x);
					}
					LutLookup(cube, in, out);
					std::memcpy(&lut.data[(((size_t)b * m + g) * m + r) * 3], out, sizeof(out));
				}
		for (int c = 0; c < 3; c++) {
			lut.domainMin[c] = d1[c][0];
			lut.domainMax[c] = d1[c][1];
		}
	}
	return true;
}

bool LoadCube(const std::string &path, CubeLut &lut, std::string *error)
{
	lut = CubeLut();
	const int64_t bytes = os_get_file_size(path.c_str());
	if (bytes > (int64_t)kMaxLutFileBytes) {
		if (error)
			*error = Fill(kMsgLutTooLarge, std::to_string(bytes / (1024 * 1024)));
		return false;
	}
	FILE *f = os_fopen(path.c_str(), "rb");
	if (!f) {
		if (error)
			*error = Fill(kMsgLutCannotRead, path);
		return false;
	}
	std::string text;
	char buf[1 << 16];
	size_t n;
	while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
		text.append(buf, n);
		if (text.size() > kMaxLutFileBytes)
			break;
	}
	std::fclose(f);
	if (text.size() > kMaxLutFileBytes) {
		if (error)
			*error = Fill(kMsgLutTooLarge, std::to_string(text.size() / (1024 * 1024)));
		return false;
	}
	return ParseCube(text, lut, error);
}

/* ---- maths ---- */

float SrgbEncode(float v)
{
	const float a = std::fabs(v);
	const float e = a <= 0.0031308f ? 12.92f * a : 1.055f * std::pow(a, 1.0f / 2.4f) - 0.055f;
	return v < 0.0f ? -e : e;
}

float SrgbDecode(float v)
{
	const float a = std::fabs(v);
	const float d = a <= 0.04045f ? a / 12.92f : std::pow((a + 0.055f) / 1.055f, 2.4f);
	return v < 0.0f ? -d : d;
}

void WheelRgb(float x, float y, float rgb[3])
{
	/* Rec.709 YCbCr -> RGB with Y = 0: Cb = x, Cr = y (the vectorscope's axes) */
	rgb[0] = 1.5748f * y;
	rgb[1] = -0.1873f * x - 0.4681f * y;
	rgb[2] = 1.8556f * x;
}

GradeParams MakeParams(const Grade &g, const CubeLut *lut)
{
	GradeParams p = {};
	/* white balance: ±100 = ±half a stop on R and B (temperature) or G (tint), luma kept */
	const float t = std::clamp(g.temperature, -100.0f, 100.0f) / 100.0f;
	const float n = std::clamp(g.tint, -100.0f, 100.0f) / 100.0f;
	float wb[3] = {std::exp2(0.5f * t), std::exp2(-0.5f * n), std::exp2(-0.5f * t)};
	const float norm = kLumaR * wb[0] + kLumaG * wb[1] + kLumaB * wb[2];
	const float exposure = std::exp2(std::clamp(g.exposure, -10.0f, 10.0f));
	float lw[3], gw[3], kw[3], ow[3];
	WheelRgb(g.lift.x, g.lift.y, lw);
	WheelRgb(g.gamma.x, g.gamma.y, gw);
	WheelRgb(g.gain.x, g.gain.y, kw);
	WheelRgb(g.offset.x, g.offset.y, ow);
	for (int c = 0; c < 3; c++) {
		p.wb[c] = wb[c] / norm * exposure;
		p.offset[c] = g.offset.master + 0.25f * ow[c];
		p.lift[c] = g.lift.master + 0.25f * lw[c];
		p.gain[c] = std::max(0.0f, g.gain.master * (1.0f + 0.5f * kw[c]));
		p.gammaExp[c] = std::exp2(-(g.gamma.master + 0.5f * gw[c]));
	}
	p.contrast = g.contrast;
	p.pivot = g.pivot;
	p.sat = std::max(0.0f, g.saturation);
	/* rotation around the grey axis k = (1,1,1)/sqrt(3): Rodrigues */
	const float a = g.hue * kPi / 180.0f, c = std::cos(a), s = std::sin(a), k = 1.0f / std::sqrt(3.0f);
	const float oc = (1.0f - c) / 3.0f, ks = k * s;
	const float m[9] = {c + oc, oc - ks, oc + ks, oc + ks, c + oc, oc - ks, oc - ks, oc + ks, c + oc};
	std::memcpy(p.hue, m, sizeof(m));
	p.lutKind = lut && lut->Valid() && !g.lutPath.empty() && g.lutAmount > 0.0f ? (lut->is3d ? 2 : 1) : 0;
	p.lutAmount = std::clamp(g.lutAmount, 0.0f, 1.0f);
	p.curves = false;
	for (const auto &cv : g.curves)
		p.curves = p.curves || !CurveIdentity(cv);
	/* zones */
	{
		float prev = 0.0f;
		for (int i = 0; i < 4; i++) {
			p.zEdges[i] = std::clamp(g.zoneEdges[(size_t)i], prev, 1.0f);
			prev = p.zEdges[i];
		}
	}
	bool zonesActive = false;
	for (int z = 0; z < 3; z++) {
		const GradeZone &zn = g.zones[(size_t)z];
		zonesActive = zonesActive || !zn.IsIdentity();
		p.zHue[z] = std::clamp(zn.hue, -180.0f, 180.0f) * kPi / 180.0f;
		p.zSat[z] = std::max(0.0f, zn.sat);
		ZoneBalanceRgb(zn.green, zn.yellow, p.zBal[z]);
		p.zBright[z] = 0.25f * zn.bright;
	}
	{ /* the selection: hue in radians, saturation as chroma (x 0.5), luma as it is */
		const GradeCast &c = g.cast;
		p.cast = c.Active();
		p.showSel = c.show; /* painted in the panel even with the selection off: to see what it would pick */
		const GradeRange *r[3] = {&c.hue, &c.sat, &c.lum};
		float *q[3] = {p.qHue, p.qSat, p.qLum};
		const float scale[3] = {kPi / 180.0f, kSatScale, 1.0f};
		for (int i = 0; i < 3; i++) {
			p.qOn[i] = r[i]->on ? 1.0f : 0.0f;
			q[i][0] = r[i]->begin * scale[i];
			q[i][1] = std::max(r[i]->begin, r[i]->end) * scale[i];
			q[i][2] = std::max(0.0f, r[i]->slopeLow) * scale[i];
			q[i][3] = std::max(0.0f, r[i]->slopeHigh) * scale[i];
		}
		p.qShift = std::clamp(c.shift, -180.0f, 180.0f) * kPi / 180.0f;
		p.qSat2 = std::clamp(c.sat2, 0.0f, 2.0f);
		p.qBright = 0.25f * std::clamp(c.bright, -1.0f, 1.0f);
	}
	p.showZones = g.showZones;
	p.zones = zonesActive || p.cast || p.showZones || p.showSel;
	return p;
}

namespace {
float Smooth(float e0, float e1, float x)
{
	const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}
/* the luma-neutral directions of the zone balance: magenta (+G down) and yellow (+B down) */
constexpr float kMagenta[3] = {0.5f, -0.19911f, 0.5f};
constexpr float kYellow[3] = {0.05992f, 0.05992f, -0.77f};
} // namespace

namespace {
/* a soft edge 0 -> 1 between a and b; a hard step when they meet */
float Edge(float a, float b, float x)
{
	if (b - a < 1e-5f)
		return x >= b ? 1.0f : 0.0f;
	return Smooth(a, b, x);
}
} // namespace

void ZoneWeights(const GradeParams &p, float l, float w[3])
{
	const float s = 1.0f - Edge(p.zEdges[0], p.zEdges[1], l);
	const float hi = Edge(p.zEdges[2], p.zEdges[3], l);
	w[0] = s;
	w[2] = hi;
	w[1] = std::max(0.0f, 1.0f - s - hi);
}

namespace {
/* a range's weight: begin..end fully, smooth slopes; q = {begin, end, slope low, slope high}; a hue (radians)
 * is first brought into the turn that starts at the range's lower foot */
float RangeW(const float q[4], float x, bool wraps)
{
	if (wraps) {
		const float base = q[0] - q[2];
		x = base + std::fmod(std::fmod(x - base, 2.0f * kPi) + 2.0f * kPi, 2.0f * kPi);
	}
	return Edge(q[0] - q[2], q[0], x) * (1.0f - Edge(q[1], q[1] + q[3], x));
}
/* hue (radians), chroma and luma of a video-gamma colour */
void Hsl(const float v[3], float &hue, float &chroma, float &luma)
{
	luma = kLumaR * v[0] + kLumaG * v[1] + kLumaB * v[2];
	const float cb = (v[2] - luma) / 1.8556f, cr = (v[0] - luma) / 1.5748f;
	chroma = std::sqrt(cb * cb + cr * cr);
	hue = (std::fabs(cb) < 1e-7f && std::fabs(cr) < 1e-7f) ? 0.0f : std::atan2(cr, cb);
}
float SelW(const GradeParams &p, const float v[3])
{
	float h, c, l;
	Hsl(v, h, c, l);
	float w = 1.0f;
	if (p.qOn[0] > 0.5f)
		w *= RangeW(p.qHue, h, true);
	if (p.qOn[1] > 0.5f)
		w *= RangeW(p.qSat, c, false);
	if (p.qOn[2] > 0.5f)
		w *= RangeW(p.qLum, l, false);
	return w;
}
} // namespace

float RangeWeight(const GradeRange &r, float x, bool wraps)
{
	const float sc = wraps ? kPi / 180.0f : 1.0f;
	const float q[4] = {r.begin * sc, std::max(r.begin, r.end) * sc, std::max(0.0f, r.slopeLow) * sc, std::max(0.0f, r.slopeHigh) * sc};
	return RangeW(q, x * sc, wraps);
}

float SelectionWeight(const GradeCast &c, const float video[3])
{
	if (!c.on)
		return 0.0f;
	Grade g;
	g.cast = c;
	g.cast.show = true; /* the params of the selection even when it corrects nothing */
	return SelW(MakeParams(g, nullptr), video);
}

float CastSatOf(const float video[3])
{
	float h, c, l;
	Hsl(video, h, c, l);
	return c / kSatScale;
}

void PickSelection(GradeCast &c, const float video[3])
{
	const float hue = CastHueOf(video);
	const float half = std::max(1.0f, (c.hue.end - c.hue.begin) * 0.5f);
	c.hue.begin = hue - half;
	c.hue.end = hue + half;
	c.hue.on = true;
	c.on = true;
}

void HueBarRgb(float degrees, float rgb[3])
{
	const float a = degrees * kPi / 180.0f, l = 0.5f;
	const float cb = 0.2f * std::cos(a), cr = 0.2f * std::sin(a);
	const float r = l + 1.5748f * cr, bl = l + 1.8556f * cb;
	const float g = (l - kLumaR * r - kLumaB * bl) / kLumaG;
	rgb[0] = std::clamp(r, 0.0f, 1.0f);
	rgb[1] = std::clamp(g, 0.0f, 1.0f);
	rgb[2] = std::clamp(bl, 0.0f, 1.0f);
}

GradeCast CastFromLegacy(bool on, float hue, float width, float strength, float protect, const bool zone[3], const float edges[4])
{
	/* the old one: hue weight 1 within ± width / 4, falling to 0 at ± width / 2; saturation weight 1 below t0,
	 * 0 above t1 (chroma), t1 = 0.40 .. 0.04 by «protect», t0 = 0.4 t1; chroma removed by «strength» */
	GradeCast c;
	c.on = on;
	const float half = std::clamp(width, 5.0f, 180.0f) * 0.5f;
	c.hue = {true, hue - half * 0.5f, hue + half * 0.5f, half * 0.5f, half * 0.5f};
	const float t1 = 0.40f + (0.04f - 0.40f) * std::clamp(protect, 0.0f, 1.0f), t0 = t1 * 0.4f;
	c.sat = {true, 0.0f, t0 / kSatScale, 0.0f, (t1 - t0) / kSatScale};
	c.sat2 = 1.0f - std::clamp(strength, 0.0f, 1.0f);
	if (!(zone[0] && zone[1] && zone[2])) { /* only some zones: the nearest luminance range */
		int first = -1, last = -1;
		for (int z = 0; z < 3; z++)
			if (zone[z]) {
				if (first < 0)
					first = z;
				last = z;
			}
		if (first < 0) {
			c.on = false;
		} else {
			const float lo = first == 0 ? 0.0f : edges[first == 1 ? 1 : 3], loSlope = first == 0 ? 0.0f : edges[first == 1 ? 1 : 3] - edges[first == 1 ? 0 : 2];
			const float hi = last == 2 ? 1.0f : edges[last == 1 ? 2 : 0], hiSlope = last == 2 ? 0.0f : edges[last == 1 ? 3 : 1] - edges[last == 1 ? 2 : 0];
			c.lum = {true, lo, std::max(lo, hi), std::max(0.0f, loSlope), std::max(0.0f, hiSlope)};
		}
	}
	return c;
}

void ZoneBalanceRgb(float green, float yellow, float rgb[3])
{
	for (int c = 0; c < 3; c++)
		rgb[c] = kZoneBalance * (green * kMagenta[c] + yellow * kYellow[c]);
}

bool NeutralizeZone(Grade &g, int zone, const float video[3])
{
	if (zone < 0 || zone > 2)
		return false;
	const GradeParams p = MakeParams(g, nullptr);
	const float l = kLumaR * video[0] + kLumaG * video[1] + kLumaB * video[2];
	float w[3];
	ZoneWeights(p, l, w);
	if (w[zone] < 0.05f)
		return false;
	const float cR = video[0] - l, cB = video[2] - l;
	/* c = k (a M + b Y): two equations (R and B; the plane is luma-neutral) */
	const float b = (cR - cB) / (kZoneBalance * (kYellow[0] - kYellow[2]));
	const float a = (cR - kZoneBalance * kYellow[0] * b) / (kZoneBalance * kMagenta[0]);
	GradeZone &z = g.zones[(size_t)zone];
	z.green = std::clamp(z.green - a / w[zone], -1.0f, 1.0f);
	z.yellow = std::clamp(z.yellow - b / w[zone], -1.0f, 1.0f);
	return true;
}

float CastHueOf(const float video[3])
{
	const float l = kLumaR * video[0] + kLumaG * video[1] + kLumaB * video[2];
	const float cb = (video[2] - l) / 1.8556f, cr = (video[0] - l) / 1.5748f;
	if (std::fabs(cb) < 1e-6f && std::fabs(cr) < 1e-6f)
		return 0.0f;
	return std::atan2(cr, cb) * 180.0f / kPi;
}

const char *ZonePresetName(int i)
{
	static const char *n[kZonePresets] = {"Green light: remove in greys", "Magenta light: remove in greys", "Shadows cooler",
					       "Highlights warmer"};
	return n[std::clamp(i, 0, kZonePresets - 1)];
}

void ApplyZonePreset(int i, Grade &g)
{
	g.zones = {};
	g.cast = GradeCast();
	g.showZones = false;
	switch (i) {
	case 0: /* green light: greens near grey, removed */
		g.cast.on = true;
		g.cast.hue = {true, -145.0f, -115.0f, 15.0f, 15.0f};
		break;
	case 1: /* magenta light */
		g.cast.on = true;
		g.cast.hue = {true, 35.0f, 65.0f, 15.0f, 15.0f};
		break;
	case 2:
		g.zones[0].yellow = -0.25f;
		g.zones[0].green = 0.05f;
		break;
	case 3:
		g.zones[2].yellow = 0.25f;
		g.zones[2].green = 0.08f;
		break;
	default:
		break;
	}
}

/* 7b on one pixel (video gamma); false = «show zones» painted it (no curves / LUT after) */
static bool ApplyZones(const GradeParams &p, float v[3])
{
	const float l = kLumaR * v[0] + kLumaG * v[1] + kLumaB * v[2];
	float w[3];
	ZoneWeights(p, l, w);
	if (p.showZones) {
		static const float col[3][3] = {{0.15f, 0.3f, 0.8f}, {0.5f, 0.5f, 0.5f}, {1.0f, 0.85f, 0.2f}};
		for (int c = 0; c < 3; c++)
			v[c] = w[0] * col[0][c] + w[1] * col[1][c] + w[2] * col[2][c];
		return false;
	}
	if (p.showSel || p.cast) {
		const float k = SelW(p, v);
		if (p.showSel) { /* selected: its colour; the rest dark grey */
			const float grey = 0.08f + 0.3f * l;
			for (int c = 0; c < 3; c++)
				v[c] = grey + (v[c] - grey) * k;
			return false;
		}
		if (k > 0.0f) {
			const float a = k * p.qShift;
			if (a != 0.0f) {
				const float kk = 1.0f / std::sqrt(3.0f), cs = std::cos(a), sn = std::sin(a);
				const float kv = kk * (v[0] + v[1] + v[2]);
				const float cr[3] = {kk * (v[2] - v[1]), kk * (v[0] - v[2]), kk * (v[1] - v[0])};
				float r[3];
				for (int c = 0; c < 3; c++)
					r[c] = v[c] * cs + cr[c] * sn + kk * kv * (1.0f - cs);
				for (int c = 0; c < 3; c++)
					v[c] = r[c];
			}
			const float l1 = kLumaR * v[0] + kLumaG * v[1] + kLumaB * v[2];
			const float sm = 1.0f + (p.qSat2 - 1.0f) * k;
			for (int c = 0; c < 3; c++)
				v[c] = l1 + (v[c] - l1) * sm + k * p.qBright;
		}
	}
	const float a = w[0] * p.zHue[0] + w[1] * p.zHue[1] + w[2] * p.zHue[2];
	if (a != 0.0f) { /* around the grey axis (Rodrigues) */
		const float k = 1.0f / std::sqrt(3.0f), cs = std::cos(a), sn = std::sin(a);
		const float kv = k * (v[0] + v[1] + v[2]);
		const float cr[3] = {k * (v[2] - v[1]), k * (v[0] - v[2]), k * (v[1] - v[0])};
		float r[3];
		for (int c = 0; c < 3; c++)
			r[c] = v[c] * cs + cr[c] * sn + k * kv * (1.0f - cs);
		for (int c = 0; c < 3; c++)
			v[c] = r[c];
	}
	const float sat = w[0] * p.zSat[0] + w[1] * p.zSat[1] + w[2] * p.zSat[2];
	const float l2 = kLumaR * v[0] + kLumaG * v[1] + kLumaB * v[2];
	for (int c = 0; c < 3; c++)
		v[c] = l2 + (v[c] - l2) * sat + w[0] * (p.zBal[0][c] + p.zBright[0]) + w[1] * (p.zBal[1][c] + p.zBright[1]) +
		       w[2] * (p.zBal[2][c] + p.zBright[2]);
	return true;
}

namespace {
/* A curve ready to evaluate: the points cleaned up and the slopes of the monotone cubic (Fritsch-Carlson:
 * no overshoot between the points). Any points the operator can make are fine: unsorted, several at
 * the same x (one point, their mean y), at 0 / 1, steep; values that are not numbers are dropped. */
struct Spline {
	std::vector<CurvePoint> pts;
	std::vector<float> m;
	bool identity = true; /* fewer than two points given: y = x */

	explicit Spline(const std::vector<CurvePoint> &in)
	{
		if (in.size() < 2)
			return;
		identity = false;
		std::vector<CurvePoint> raw;
		raw.reserve(in.size());
		for (const CurvePoint &p : in)
			if (std::isfinite(p.x) && std::isfinite(p.y))
				raw.push_back({std::clamp(p.x, 0.0f, 1.0f), std::clamp(p.y, 0.0f, 1.0f)});
		std::sort(raw.begin(), raw.end(), [](const CurvePoint &a, const CurvePoint &b) { return a.x < b.x; });
		for (size_t i = 0; i < raw.size();) {
			size_t j = i;
			float sy = 0.0f;
			while (j < raw.size() && raw[j].x - raw[i].x < 1e-4f)
				sy += raw[j++].y;
			pts.push_back({raw[i].x, sy / (float)(j - i)});
			i = j;
		}
		const size_t n = pts.size();
		if (n < 2)
			return;
		std::vector<float> d(n - 1);
		m.assign(n, 0.0f);
		for (size_t i = 0; i + 1 < n; i++)
			d[i] = (pts[i + 1].y - pts[i].y) / std::max(1e-4f, pts[i + 1].x - pts[i].x);
		m[0] = d[0];
		m[n - 1] = d[n - 2];
		for (size_t i = 1; i + 1 < n; i++)
			m[i] = d[i - 1] * d[i] <= 0.0f ? 0.0f : (d[i - 1] + d[i]) / 2.0f;
		for (size_t i = 0; i + 1 < n; i++) {
			if (d[i] == 0.0f) {
				m[i] = m[i + 1] = 0.0f;
				continue;
			}
			const float a = m[i] / d[i], b = m[i + 1] / d[i], h = a * a + b * b;
			if (h > 9.0f) {
				const float t = 3.0f / std::sqrt(h);
				m[i] = t * a * d[i];
				m[i + 1] = t * b * d[i];
			}
		}
	}

	float operator()(float x) const
	{
		if (!std::isfinite(x))
			x = 0.0f;
		if (identity || pts.empty())
			return x;
		const size_t n = pts.size();
		if (n == 1 || x <= pts[0].x)
			return pts[0].y;
		if (x >= pts[n - 1].x)
			return pts[n - 1].y;
		size_t i = 0;
		while (i + 2 < n && x > pts[i + 1].x)
			i++;
		const float h = std::max(1e-4f, pts[i + 1].x - pts[i].x), t = std::clamp((x - pts[i].x) / h, 0.0f, 1.0f);
		const float t2 = t * t, t3 = t2 * t;
		const float v = (2 * t3 - 3 * t2 + 1) * pts[i].y + (t3 - 2 * t2 + t) * h * m[i] + (-2 * t3 + 3 * t2) * pts[i + 1].y +
				(t3 - t2) * h * m[i + 1];
		return std::isfinite(v) ? v : pts[i].y;
	}
};
} // namespace

float CurveValue(const std::vector<CurvePoint> &in, float x)
{
	return Spline(in)(x);
}

std::vector<float> BakeCurves(const Grade &g)
{
	bool any = false;
	for (const auto &c : g.curves)
		any = any || !CurveIdentity(c);
	if (!any)
		return {};
	const Spline master(g.curves[0]), ch[3] = {Spline(g.curves[1]), Spline(g.curves[2]), Spline(g.curves[3])};
	std::vector<float> t((size_t)kCurveSize * 3);
	for (int i = 0; i < kCurveSize; i++) {
		const float m = std::clamp(master((float)i / (kCurveSize - 1)), 0.0f, 1.0f);
		for (int c = 0; c < 3; c++)
			t[(size_t)i * 3 + c] = std::clamp(ch[c](m), 0.0f, 1.0f);
	}
	return t;
}

namespace {
/* linear interpolation in a table of n entries over 0..1 (as the shader does it with point samples) */
inline void TableIndex(float v, int n, int &i0, float &f)
{
	/* NaN would make a negative index: it reads the first entry */
	const float p = (std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f) * (float)(n - 1);
	i0 = std::min((int)std::floor(p), n - 2);
	f = p - (float)i0;
}
} // namespace

void LutLookup(const CubeLut &lut, const float in[3], float out[3])
{
	if (!lut.Valid()) {
		std::memcpy(out, in, sizeof(float) * 3);
		return;
	}
	const int n = lut.size;
	float u[3];
	for (int c = 0; c < 3; c++)
		u[c] = (in[c] - lut.domainMin[c]) / (lut.domainMax[c] - lut.domainMin[c]);
	if (!lut.is3d) {
		for (int c = 0; c < 3; c++) {
			int i0;
			float f;
			TableIndex(u[c], n, i0, f);
			out[c] = lut.data[(size_t)i0 * 3 + c] * (1 - f) + lut.data[(size_t)(i0 + 1) * 3 + c] * f;
		}
		return;
	}
	int i[3];
	float f[3];
	for (int c = 0; c < 3; c++)
		TableIndex(u[c], n, i[c], f[c]);
	auto at = [&](int r, int g, int b, int c) { return lut.data[(((size_t)b * n + g) * n + r) * 3 + c]; };
	for (int c = 0; c < 3; c++) {
		const float c00 = at(i[0], i[1], i[2], c) * (1 - f[0]) + at(i[0] + 1, i[1], i[2], c) * f[0];
		const float c10 = at(i[0], i[1] + 1, i[2], c) * (1 - f[0]) + at(i[0] + 1, i[1] + 1, i[2], c) * f[0];
		const float c01 = at(i[0], i[1], i[2] + 1, c) * (1 - f[0]) + at(i[0] + 1, i[1], i[2] + 1, c) * f[0];
		const float c11 = at(i[0], i[1] + 1, i[2] + 1, c) * (1 - f[0]) + at(i[0] + 1, i[1] + 1, i[2] + 1, c) * f[0];
		const float c0 = c00 * (1 - f[1]) + c10 * f[1];
		const float c1 = c01 * (1 - f[1]) + c11 * f[1];
		out[c] = c0 * (1 - f[2]) + c1 * f[2];
	}
}

void ApplyGrade(const GradeParams &p, const CubeLut *lut, const std::vector<float> &curveTable, float rgb[3])
{
	float v[3];
	for (int c = 0; c < 3; c++)
		v[c] = SrgbEncode(rgb[c] * p.wb[c]);
	for (int c = 0; c < 3; c++) {
		float x = v[c] + p.offset[c];
		x = p.gain[c] * (x + p.lift[c] * (1.0f - x));
		x = x > 0.0f ? std::pow(x, p.gammaExp[c]) : x;
		v[c] = (x - p.pivot) * p.contrast + p.pivot;
	}
	float h[3];
	for (int r = 0; r < 3; r++)
		h[r] = p.hue[r * 3] * v[0] + p.hue[r * 3 + 1] * v[1] + p.hue[r * 3 + 2] * v[2];
	const float l = kLumaR * h[0] + kLumaG * h[1] + kLumaB * h[2];
	for (int c = 0; c < 3; c++)
		v[c] = l + (h[c] - l) * p.sat;
	if (p.zones && !ApplyZones(p, v)) {
		for (int c = 0; c < 3; c++)
			rgb[c] = SrgbDecode(v[c]);
		return;
	}
	if (p.curves && curveTable.size() == (size_t)kCurveSize * 3)
		for (int c = 0; c < 3; c++) {
			int i0;
			float f;
			TableIndex(v[c], kCurveSize, i0, f);
			v[c] = curveTable[(size_t)i0 * 3 + c] * (1 - f) + curveTable[(size_t)(i0 + 1) * 3 + c] * f;
		}
	if (p.lutKind && lut && lut->Valid()) {
		float o[3];
		LutLookup(*lut, v, o);
		for (int c = 0; c < 3; c++)
			v[c] = v[c] + (o[c] - v[c]) * p.lutAmount;
	}
	for (int c = 0; c < 3; c++)
		rgb[c] = SrgbDecode(v[c]);
}

/* ---- settings ---- */

obs_data_t *GradeToData(const Grade &g)
{
	obs_data_t *d = obs_data_create();
	auto wheel = [d](const char *n, const GradeWheel &w) {
		obs_data_set_double(d, (std::string(n) + "_x").c_str(), w.x);
		obs_data_set_double(d, (std::string(n) + "_y").c_str(), w.y);
		obs_data_set_double(d, (std::string(n) + "_m").c_str(), w.master);
	};
	wheel("lift", g.lift);
	wheel("gamma", g.gamma);
	wheel("gain", g.gain);
	wheel("offset", g.offset);
	obs_data_set_double(d, "contrast", g.contrast);
	obs_data_set_double(d, "pivot", g.pivot);
	obs_data_set_double(d, "saturation", g.saturation);
	obs_data_set_double(d, "hue", g.hue);
	obs_data_set_double(d, "temperature", g.temperature);
	obs_data_set_double(d, "tint", g.tint);
	obs_data_set_double(d, "exposure", g.exposure);
	for (int c = 0; c < 4; c++) {
		obs_data_array_t *arr = obs_data_array_create();
		for (const CurvePoint &p : g.curves[c]) {
			obs_data_t *o = obs_data_create();
			obs_data_set_double(o, "x", p.x);
			obs_data_set_double(o, "y", p.y);
			obs_data_array_push_back(arr, o);
			obs_data_release(o);
		}
		obs_data_set_array(d, ("curve" + std::to_string(c)).c_str(), arr);
		obs_data_array_release(arr);
	}
	for (int z = 0; z < 3; z++) {
		const GradeZone &zn = g.zones[(size_t)z];
		const std::string k = "zone" + std::to_string(z) + "_";
		obs_data_set_double(d, (k + "hue").c_str(), zn.hue);
		obs_data_set_double(d, (k + "sat").c_str(), zn.sat);
		obs_data_set_double(d, (k + "green").c_str(), zn.green);
		obs_data_set_double(d, (k + "yellow").c_str(), zn.yellow);
		obs_data_set_double(d, (k + "bright").c_str(), zn.bright);
	}
	for (int i = 0; i < 4; i++)
		obs_data_set_double(d, ("zone_edge" + std::to_string(i)).c_str(), g.zoneEdges[(size_t)i]);
	obs_data_set_bool(d, "zone_show", g.showZones);
	/* the selection (version 2; the old «cast_hue / width / strength / protect» are read and converted) */
	obs_data_set_int(d, "sel_version", 2);
	obs_data_set_bool(d, "cast_on", g.cast.on);
	const GradeRange *rs[3] = {&g.cast.hue, &g.cast.sat, &g.cast.lum};
	const char *rn[3] = {"sel_hue", "sel_sat", "sel_lum"};
	for (int i = 0; i < 3; i++) {
		const std::string k = rn[i];
		obs_data_set_bool(d, (k + "_on").c_str(), rs[i]->on);
		obs_data_set_double(d, (k + "_begin").c_str(), rs[i]->begin);
		obs_data_set_double(d, (k + "_end").c_str(), rs[i]->end);
		obs_data_set_double(d, (k + "_slope_low").c_str(), rs[i]->slopeLow);
		obs_data_set_double(d, (k + "_slope_high").c_str(), rs[i]->slopeHigh);
	}
	obs_data_set_double(d, "sel_shift", g.cast.shift);
	obs_data_set_double(d, "sel_sat2", g.cast.sat2);
	obs_data_set_double(d, "sel_bright", g.cast.bright);
	obs_data_set_bool(d, "sel_show", g.cast.show);
	obs_data_set_string(d, "lut", g.lutPath.c_str());
	obs_data_set_double(d, "lut_amount", g.lutAmount);
	obs_data_set_bool(d, "bypass", g.bypass);
	return d;
}

Grade GradeFromData(obs_data_t *d)
{
	Grade g;
	if (!d)
		return g;
	auto num = [d](const char *n, float def) {
		return obs_data_has_user_value(d, n) ? (float)obs_data_get_double(d, n) : def;
	};
	auto wheel = [&num](const char *n, GradeWheel &w, float rest) {
		w.x = std::clamp(num((std::string(n) + "_x").c_str(), 0.0f), -1.0f, 1.0f);
		w.y = std::clamp(num((std::string(n) + "_y").c_str(), 0.0f), -1.0f, 1.0f);
		w.master = num((std::string(n) + "_m").c_str(), rest);
	};
	wheel("lift", g.lift, 0.0f);
	wheel("gamma", g.gamma, 0.0f);
	wheel("gain", g.gain, 1.0f);
	wheel("offset", g.offset, 0.0f);
	g.contrast = num("contrast", 1.0f);
	g.pivot = num("pivot", 0.435f);
	g.saturation = num("saturation", 1.0f);
	g.hue = num("hue", 0.0f);
	g.temperature = num("temperature", 0.0f);
	g.tint = num("tint", 0.0f);
	g.exposure = num("exposure", 0.0f);
	for (int c = 0; c < 4; c++) {
		obs_data_array_t *arr = obs_data_get_array(d, ("curve" + std::to_string(c)).c_str());
		const size_t n = arr ? obs_data_array_count(arr) : 0;
		for (size_t i = 0; i < n; i++) {
			obs_data_t *o = obs_data_array_item(arr, i);
			g.curves[c].push_back({std::clamp((float)obs_data_get_double(o, "x"), 0.0f, 1.0f),
					       std::clamp((float)obs_data_get_double(o, "y"), 0.0f, 1.0f)});
			obs_data_release(o);
		}
		obs_data_array_release(arr);
		std::sort(g.curves[c].begin(), g.curves[c].end(), [](const CurvePoint &a, const CurvePoint &b) { return a.x < b.x; });
	}
	for (int z = 0; z < 3; z++) {
		GradeZone &zn = g.zones[(size_t)z];
		const std::string k = "zone" + std::to_string(z) + "_";
		zn.hue = num((k + "hue").c_str(), 0.0f);
		zn.sat = num((k + "sat").c_str(), 1.0f);
		zn.green = num((k + "green").c_str(), 0.0f);
		zn.yellow = num((k + "yellow").c_str(), 0.0f);
		zn.bright = num((k + "bright").c_str(), 0.0f);
	}
	if (obs_data_has_user_value(d, "zone_edge0")) {
		for (int i = 0; i < 4; i++)
			g.zoneEdges[(size_t)i] = num(("zone_edge" + std::to_string(i)).c_str(), g.zoneEdges[(size_t)i]);
	} else { /* before: two edges and a softness around them */
		const float lo = num("zone_low", 0.3f), hi = num("zone_high", 0.7f), h = num("zone_soft", 0.2f) * 0.5f;
		g.zoneEdges = {std::max(0.0f, lo - h), std::min(1.0f, lo + h), std::max(0.0f, hi - h), std::min(1.0f, hi + h)};
	}
	g.showZones = obs_data_get_bool(d, "zone_show");
	if (obs_data_get_int(d, "sel_version") >= 2) {
		g.cast.on = obs_data_get_bool(d, "cast_on");
		GradeRange *rs[3] = {&g.cast.hue, &g.cast.sat, &g.cast.lum};
		const char *rn[3] = {"sel_hue", "sel_sat", "sel_lum"};
		for (int i = 0; i < 3; i++) {
			const std::string k = rn[i];
			rs[i]->on = obs_data_get_bool(d, (k + "_on").c_str());
			rs[i]->begin = num((k + "_begin").c_str(), rs[i]->begin);
			rs[i]->end = num((k + "_end").c_str(), rs[i]->end);
			rs[i]->slopeLow = num((k + "_slope_low").c_str(), rs[i]->slopeLow);
			rs[i]->slopeHigh = num((k + "_slope_high").c_str(), rs[i]->slopeHigh);
		}
		g.cast.shift = num("sel_shift", 0.0f);
		g.cast.sat2 = num("sel_sat2", 0.0f);
		g.cast.bright = num("sel_bright", 0.0f);
		g.cast.show = obs_data_get_bool(d, "sel_show");
	} else if (obs_data_has_user_value(d, "cast_on")) { /* the old «remove a colour cast» */
		bool zone[3];
		for (int z = 0; z < 3; z++) {
			const std::string cz = "cast_zone" + std::to_string(z);
			zone[z] = obs_data_has_user_value(d, cz.c_str()) ? obs_data_get_bool(d, cz.c_str()) : true;
		}
		g.cast = CastFromLegacy(obs_data_get_bool(d, "cast_on"), num("cast_hue", -130.0f), num("cast_width", 60.0f),
					num("cast_strength", 1.0f), num("cast_protect", 0.5f), zone, g.zoneEdges.data());
	}
	g.lutPath = obs_data_get_string(d, "lut");
	g.lutAmount = num("lut_amount", 1.0f);
	g.bypass = obs_data_get_bool(d, "bypass");
	return g;
}

std::string GradeToJson(const Grade &g)
{
	obs_data_t *d = GradeToData(g);
	std::string s = obs_data_get_json(d);
	obs_data_release(d);
	return s;
}

Grade GradeFromJson(const std::string &json)
{
	obs_data_t *d = obs_data_create_from_json(json.c_str());
	Grade g = GradeFromData(d);
	obs_data_release(d);
	return g;
}

/* ---- the filter ---- */

namespace {

const char *kEffect = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform texture2d curve_tex;
uniform texture2d lut1d;
uniform texture3d lut3d;
uniform float3 wb;
uniform float3 offs;
uniform float3 lift;
uniform float3 gain;
uniform float3 gexp;
uniform float contrast;
uniform float pivot;
uniform float sat;
uniform float3 hue0;
uniform float3 hue1;
uniform float3 hue2;
uniform float use_curves;
uniform float lut_kind;
uniform float lut_size;
uniform float lut_amount;
uniform float3 dom_min;
uniform float3 dom_scale;
uniform float3 z_flags;   /* use zones, show zones, show the selection */
uniform float4 z_edges;   /* shadows up to, mids from, mids up to, highlights from */
uniform float3 z_hue;
uniform float3 z_sat;
uniform float3 z_bright;
uniform float3 z_bal0;
uniform float3 z_bal1;
uniform float3 z_bal2;
uniform float4 q_on;      /* corrects, hue on, sat on, lum on */
uniform float4 q_hue;     /* radians: begin, end, slope low, slope high */
uniform float4 q_sat;     /* chroma */
uniform float4 q_lum;
uniform float3 q_corr;    /* hue shift (radians), saturation, brightness */

sampler_state imgSampler {
	Filter   = Linear;
	AddressU = Clamp;
	AddressV = Clamp;
};

sampler_state ptSampler {
	Filter   = Point;
	AddressU = Clamp;
	AddressV = Clamp;
	AddressW = Clamp;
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

float gam1(float v, float e)
{
	return (v > 0.0) ? pow(v, e) : v;
}

float4 tab(float v)
{
	float p = saturate(v) * 1023.0;
	float i0 = min(floor(p), 1022.0);
	float f = p - i0;
	float4 a = curve_tex.Sample(ptSampler, float2((i0 + 0.5) / 1024.0, 0.5));
	float4 b = curve_tex.Sample(ptSampler, float2((i0 + 1.5) / 1024.0, 0.5));
	return lerp(a, b, f);
}

float4 lut1(float v)
{
	float n = lut_size;
	float p = saturate(v) * (n - 1.0);
	float i0 = min(floor(p), n - 2.0);
	float f = p - i0;
	float4 a = lut1d.Sample(ptSampler, float2((i0 + 0.5) / n, 0.5));
	float4 b = lut1d.Sample(ptSampler, float2((i0 + 1.5) / n, 0.5));
	return lerp(a, b, f);
}

float3 lut3(float3 c)
{
	float n = lut_size;
	float3 p = saturate(c) * (n - 1.0);
	float3 i0 = min(floor(p), float3(n - 2.0, n - 2.0, n - 2.0));
	float3 f = p - i0;
	float3 b = (i0 + 0.5) / n;
	float d = 1.0 / n;
	float3 c000 = lut3d.Sample(ptSampler, b).rgb;
	float3 c100 = lut3d.Sample(ptSampler, b + float3(d, 0.0, 0.0)).rgb;
	float3 c010 = lut3d.Sample(ptSampler, b + float3(0.0, d, 0.0)).rgb;
	float3 c110 = lut3d.Sample(ptSampler, b + float3(d, d, 0.0)).rgb;
	float3 c001 = lut3d.Sample(ptSampler, b + float3(0.0, 0.0, d)).rgb;
	float3 c101 = lut3d.Sample(ptSampler, b + float3(d, 0.0, d)).rgb;
	float3 c011 = lut3d.Sample(ptSampler, b + float3(0.0, d, d)).rgb;
	float3 c111 = lut3d.Sample(ptSampler, b + float3(d, d, d)).rgb;
	float3 c00 = lerp(c000, c100, f.x);
	float3 c10 = lerp(c010, c110, f.x);
	float3 c01 = lerp(c001, c101, f.x);
	float3 c11 = lerp(c011, c111, f.x);
	return lerp(lerp(c00, c10, f.y), lerp(c01, c11, f.y), f.z);
}

float edge(float a, float b, float x)
{
	if (b - a < 0.00001)
		return (x >= b) ? 1.0 : 0.0;
	return smoothstep(a, b, x);
}

float3 zweights(float l)
{
	float s = 1.0 - edge(z_edges.x, z_edges.y, l);
	float h = edge(z_edges.z, z_edges.w, l);
	return float3(s, max(0.0, 1.0 - s - h), h);
}

float rangew(float4 q, float x)
{
	return edge(q.x - q.z, q.x, x) * (1.0 - edge(q.y, q.y + q.w, x));
}

float selw(float3 v, float l)
{
	float cb = (v.z - l) / 1.8556;
	float cr = (v.x - l) / 1.5748;
	float mag = sqrt(cb * cb + cr * cr);
	float w = 1.0;
	if (q_on.y > 0.5) {
		float hh = (abs(cb) < 0.0000001 && abs(cr) < 0.0000001) ? 0.0 : atan2(cr, cb);
		float base = q_hue.x - q_hue.z;
		float d = hh - base;
		d = d - 6.28318531 * floor(d / 6.28318531);
		w *= rangew(q_hue, base + d);
	}
	if (q_on.z > 0.5)
		w *= rangew(q_sat, mag);
	if (q_on.w > 0.5)
		w *= rangew(q_lum, l);
	return w;
}

float4 PSGrade(VertData v_in) : TARGET
{
	float4 c = image.Sample(imgSampler, v_in.uv);
	float a = c.a;
	float3 v = (a > 0.0) ? (c.rgb / a) : float3(0.0, 0.0, 0.0);
	v = v * wb;
	v = float3(enc1(v.x), enc1(v.y), enc1(v.z));
	v = v + offs;
	v = gain * (v + lift * (1.0 - v));
	v = float3(gam1(v.x, gexp.x), gam1(v.y, gexp.y), gam1(v.z, gexp.z));
	v = (v - pivot) * contrast + pivot;
	v = float3(dot(hue0, v), dot(hue1, v), dot(hue2, v));
	float l = dot(v, float3(0.2126, 0.7152, 0.0722));
	v = l + (v - l) * sat;
	if (z_flags.x > 0.5) {
		float zl = dot(v, float3(0.2126, 0.7152, 0.0722));
		float3 w = zweights(zl);
		if (z_flags.y > 0.5) {
			v = w.x * float3(0.15, 0.3, 0.8) + w.y * float3(0.5, 0.5, 0.5) + w.z * float3(1.0, 0.85, 0.2);
			v = float3(dec1(v.x), dec1(v.y), dec1(v.z));
			return float4(v * a, a);
		}
		if (z_flags.z > 0.5 || q_on.x > 0.5) {
			float k = selw(v, zl);
			if (z_flags.z > 0.5) {
				float grey = 0.08 + 0.3 * zl;
				v = grey + (v - grey) * k;
				v = float3(dec1(v.x), dec1(v.y), dec1(v.z));
				return float4(v * a, a);
			}
			float qa = k * q_corr.x;
			float qk = 0.57735027;
			float qc = cos(qa);
			float qs = sin(qa);
			float qv = qk * (v.x + v.y + v.z);
			float3 qx = qk * float3(v.z - v.y, v.x - v.z, v.y - v.x);
			v = v * qc + qx * qs + qk * qv * (1.0 - qc);
			float l1 = dot(v, float3(0.2126, 0.7152, 0.0722));
			v = l1 + (v - l1) * (1.0 + (q_corr.y - 1.0) * k) + k * q_corr.z;
		}
		float ang = dot(w, z_hue);
		float kk = 0.57735027;
		float cs = cos(ang);
		float sn = sin(ang);
		float kv = kk * (v.x + v.y + v.z);
		float3 crs = kk * float3(v.z - v.y, v.x - v.z, v.y - v.x);
		v = v * cs + crs * sn + kk * kv * (1.0 - cs);
		float zs = dot(w, z_sat);
		float l2 = dot(v, float3(0.2126, 0.7152, 0.0722));
		v = l2 + (v - l2) * zs + w.x * (z_bal0 + z_bright.x) + w.y * (z_bal1 + z_bright.y) + w.z * (z_bal2 + z_bright.z);
	}
	if (use_curves > 0.5)
		v = float3(tab(v.x).x, tab(v.y).y, tab(v.z).z);
	if (lut_kind > 0.5) {
		float3 u = (v - dom_min) * dom_scale;
		float3 o;
		if (lut_kind > 1.5)
			o = lut3(u);
		else
			o = float3(lut1(u.x).x, lut1(u.y).y, lut1(u.z).z);
		v = lerp(v, o, lut_amount);
	}
	v = float3(dec1(v.x), dec1(v.y), dec1(v.z));
	return float4(v * a, a);
}

technique Draw
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSGrade(v_in);
	}
}
)";

/* LUT files are read and checked on a worker thread, never on the window thread (the panel stays
 * responsive) nor on the graphics thread (the picture never waits for a disk or a 65³ parse). A file
 * read once is shared by every input that uses it; picking the same file again re-reads it when it
 * changed on disk. */
class LutCache {
public:
	struct Result {
		LutState state = LutState::None;
		std::shared_ptr<const CubeLut> lut;
		std::string error;
		uint64_t serial = 0; /* changes with every new reading of the file */
	};

	static LutCache &Get()
	{
		static LutCache *c = new LutCache(); /* never destroyed: workers may still run at exit */
		return *c;
	}

	/* start reading the file when it is not known yet; recheck: when it was read before, read it again
	 * if it changed on disk (checked on the worker) */
	void Request(const std::string &path, bool recheck)
	{
		if (path.empty())
			return;
		std::lock_guard<std::mutex> lock(m_);
		Entry &e = map_[path];
		if (e.loading || (e.serial && !recheck))
			return;
		e.loading = true;
		const int64_t known = e.stamp;
		std::thread([this, path, known]() { Load(path, known); }).detach();
	}

	Result Peek(const std::string &path)
	{
		Result r;
		if (path.empty())
			return r;
		std::lock_guard<std::mutex> lock(m_);
		auto it = map_.find(path);
		if (it == map_.end() || (!it->second.serial && it->second.loading)) {
			r.state = LutState::Loading;
			return r;
		}
		const Entry &e = it->second;
		r.lut = e.lut;
		r.error = e.error;
		r.serial = e.serial;
		r.state = e.lut ? LutState::Ready : LutState::Error;
		return r;
	}

	bool Busy(const std::string &path)
	{
		std::lock_guard<std::mutex> lock(m_);
		auto it = map_.find(path);
		return it != map_.end() && it->second.loading;
	}

private:
	struct Entry {
		std::shared_ptr<const CubeLut> lut;
		std::string error;
		int64_t stamp = 0; /* size and modification time of the file read */
		uint64_t serial = 0;
		bool loading = false;
	};

	static int64_t Stamp(const std::string &path)
	{
		struct stat st = {};
		if (os_stat(path.c_str(), &st) != 0)
			return -1;
		return (int64_t)st.st_mtime * 1000003LL + (int64_t)st.st_size;
	}

	void Load(const std::string &path, int64_t known)
	{
		const int64_t stamp = Stamp(path);
		if (known && stamp == known) { /* unchanged since the last reading */
			std::lock_guard<std::mutex> lock(m_);
			map_[path].loading = false;
			return;
		}
		const uint64_t t0 = os_gettime_ns();
		auto lut = std::make_shared<CubeLut>();
		std::string err;
		bool ok = false;
		try {
			ok = LoadCube(path, *lut, &err);
		} catch (const std::exception &x) { /* out of memory and the like: a bad file, not a crash */
			err = x.what();
		}
		if (ok)
			blog(LOG_INFO, "[MyOBS Color] LUT %s: %s %d, read in %.0f ms", path.c_str(), lut->is3d ? "3D" : "1D", lut->size,
			     (os_gettime_ns() - t0) / 1e6);
		else
			blog(LOG_WARNING, "[MyOBS Color] LUT %s: %s", path.c_str(), err.c_str());
		std::lock_guard<std::mutex> lock(m_);
		Entry &e = map_[path];
		e.lut = ok ? std::shared_ptr<const CubeLut>(std::move(lut)) : nullptr;
		e.error = ok ? std::string() : err;
		e.stamp = stamp;
		e.serial = ++serial_;
		e.loading = false;
	}

	std::mutex m_;
	std::map<std::string, Entry> map_;
	uint64_t serial_ = 0;
};

struct GradeFilter {
	obs_source_t *self = nullptr;
	/* settings side (Update, any thread) <-> drawing side: held only to copy, never while drawing,
	 * reading a file or creating a texture */
	std::mutex m;
	Grade grade;
	GradeParams params = {};
	std::vector<float> curves;
	uint64_t curvesSerial = 1;
	std::string lutPath;
	/* graphics thread only (Render, Destroy) */
	gs_effect_t *effect = nullptr;
	bool effectFailed = false;
	gs_texture_t *curveTex = nullptr, *lut1 = nullptr, *lut3 = nullptr;
	uint64_t curveTexSerial = 0;
	std::shared_ptr<const CubeLut> lutShown; /* the LUT on the GPU */
	std::string lutShownPath;
	uint64_t lutShownSerial = 0;
};

void DestroyLutTextures(GradeFilter *f)
{
	if (f->lut1)
		gs_texture_destroy(f->lut1);
	if (f->lut3)
		gs_voltexture_destroy(f->lut3);
	f->lut1 = f->lut3 = nullptr;
}

/* graphics thread: the LUT as a float texture (3D: R fastest, as in the file) */
bool UploadLut(GradeFilter *f, const CubeLut &l)
{
	const size_t n = l.is3d ? (size_t)l.size * l.size * l.size : (size_t)l.size;
	std::vector<float> rgba(n * 4);
	for (size_t i = 0; i < n; i++) {
		for (int c = 0; c < 3; c++)
			rgba[i * 4 + c] = l.data[i * 3 + c];
		rgba[i * 4 + 3] = 1.0f;
	}
	const uint8_t *data = reinterpret_cast<const uint8_t *>(rgba.data());
	gs_texture_t *t1 = nullptr, *t3 = nullptr;
	if (l.is3d)
		t3 = gs_voltexture_create((uint32_t)l.size, (uint32_t)l.size, (uint32_t)l.size, GS_RGBA32F, 1, &data, 0);
	else
		t1 = gs_texture_create((uint32_t)l.size, 1, GS_RGBA32F, 1, &data, 0);
	if (!t1 && !t3) {
		blog(LOG_WARNING, "[MyOBS Color] LUT %s %d: the GPU texture could not be created", l.is3d ? "3D" : "1D", l.size);
		return false;
	}
	DestroyLutTextures(f); /* the old one only once the new one is there */
	f->lut1 = t1;
	f->lut3 = t3;
	return true;
}

float Finite(float v, float fallback)
{
	return std::isfinite(v) ? v : fallback;
}

/* NaN / infinity from a damaged project or preset never reaches the shader */
void Sanitize(Grade &g)
{
	for (GradeWheel *w : {&g.lift, &g.gamma, &g.gain, &g.offset}) {
		w->x = std::clamp(Finite(w->x, 0.0f), -1.0f, 1.0f);
		w->y = std::clamp(Finite(w->y, 0.0f), -1.0f, 1.0f);
		w->master = std::clamp(Finite(w->master, w == &g.gain ? 1.0f : 0.0f), -10.0f, 10.0f);
	}
	g.contrast = std::clamp(Finite(g.contrast, 1.0f), 0.0f, 10.0f);
	g.pivot = std::clamp(Finite(g.pivot, 0.435f), 0.0f, 1.0f);
	g.saturation = std::clamp(Finite(g.saturation, 1.0f), 0.0f, 10.0f);
	g.hue = std::clamp(Finite(g.hue, 0.0f), -360.0f, 360.0f);
	g.temperature = std::clamp(Finite(g.temperature, 0.0f), -100.0f, 100.0f);
	g.tint = std::clamp(Finite(g.tint, 0.0f), -100.0f, 100.0f);
	g.exposure = std::clamp(Finite(g.exposure, 0.0f), -10.0f, 10.0f);
	g.lutAmount = std::clamp(Finite(g.lutAmount, 1.0f), 0.0f, 1.0f);
	for (GradeZone &z : g.zones) {
		z.hue = std::clamp(Finite(z.hue, 0.0f), -180.0f, 180.0f);
		z.sat = std::clamp(Finite(z.sat, 1.0f), 0.0f, 2.0f);
		z.green = std::clamp(Finite(z.green, 0.0f), -1.0f, 1.0f);
		z.yellow = std::clamp(Finite(z.yellow, 0.0f), -1.0f, 1.0f);
		z.bright = std::clamp(Finite(z.bright, 0.0f), -1.0f, 1.0f);
	}
	{
		const std::array<float, 4> def{0.2f, 0.4f, 0.6f, 0.8f};
		float prev = 0.0f;
		for (size_t i = 0; i < 4; i++) {
			g.zoneEdges[i] = std::clamp(Finite(g.zoneEdges[i], def[i]), prev, 1.0f);
			prev = g.zoneEdges[i];
		}
	}
	{ /* the selection: begin <= end; the hue range within one turn and -360..360 */
		auto fix = [&](GradeRange &r, float lo, float hi, float maxSpan) {
			r.begin = std::clamp(Finite(r.begin, lo), lo, hi);
			r.end = std::clamp(Finite(r.end, r.begin), r.begin, hi);
			r.slopeLow = std::clamp(Finite(r.slopeLow, 0.0f), 0.0f, maxSpan);
			r.slopeHigh = std::clamp(Finite(r.slopeHigh, 0.0f), 0.0f, maxSpan);
			const float span = r.end - r.begin + r.slopeLow + r.slopeHigh;
			if (span > maxSpan) {
				const float k = maxSpan / span;
				r.end = r.begin + (r.end - r.begin) * k;
				r.slopeLow *= k;
				r.slopeHigh *= k;
			}
		};
		fix(g.cast.hue, -360.0f, 360.0f, 360.0f);
		fix(g.cast.sat, 0.0f, 2.0f, 2.0f);
		fix(g.cast.lum, 0.0f, 1.0f, 1.0f);
		g.cast.shift = std::clamp(Finite(g.cast.shift, 0.0f), -180.0f, 180.0f);
		g.cast.sat2 = std::clamp(Finite(g.cast.sat2, 0.0f), 0.0f, 2.0f);
		g.cast.bright = std::clamp(Finite(g.cast.bright, 0.0f), -1.0f, 1.0f);
	}
	for (auto &c : g.curves)
		for (CurvePoint &p : c) {
			p.x = std::clamp(Finite(p.x, 0.0f), 0.0f, 1.0f);
			p.y = std::clamp(Finite(p.y, 0.0f), 0.0f, 1.0f);
		}
}

/* The caller's thread (SetInputGrade, Create). Cheap: never reads a file - a new LUT path only asks the
 * worker for it. Not libobs' «update» callback: for a video filter libobs calls that later on the graphics
 * thread with the source's settings object, which obs_source_update of the next change rewrites at the same
 * time from the caller's thread (obs_data is not thread-safe: a fast series of changes corrupted the heap -
 * 0xC0000374 in the colour fuzz test). The settings stay only what the project saves. */
void Apply(GradeFilter *f, Grade g)
{
	Sanitize(g);
	GradeParams params = MakeParams(g, nullptr); /* the LUT's kind is decided when drawing */
	std::vector<float> curves = BakeCurves(g);
	bool newPath;
	{
		std::lock_guard<std::mutex> lock(f->m);
		newPath = g.lutPath != f->lutPath;
		const bool curvesChanged = curves != f->curves;
		f->lutPath = g.lutPath;
		f->grade = std::move(g);
		f->params = params;
		if (curvesChanged) {
			f->curves = std::move(curves);
			f->curvesSerial++;
		}
	}
	if (newPath)
		LutCache::Get().Request(f->lutPath, true);
}

void *Create(obs_data_t *settings, obs_source_t *source)
{
	auto *f = new GradeFilter();
	f->self = source;
	Apply(f, GradeFromData(settings)); /* the shader is built when first drawn (graphics thread) */
	return f;
}

void Destroy(void *data)
{
	auto *f = static_cast<GradeFilter *>(data);
	obs_enter_graphics();
	DestroyLutTextures(f);
	if (f->curveTex)
		gs_texture_destroy(f->curveTex);
	if (f->effect)
		gs_effect_destroy(f->effect);
	obs_leave_graphics();
	delete f;
}

void SetVec3(gs_effect_t *e, const char *name, const float *v)
{
	vec3 x;
	vec3_set(&x, v[0], v[1], v[2]);
	gs_effect_set_vec3(gs_effect_get_param_by_name(e, name), &x);
}

/* graphics thread (inside the graphics context): the shader, the curve and LUT textures and every
 * parameter of the grade set on the effect; false = nothing to do (identity, bypass, no shader) */
bool Prepare(GradeFilter *f)
{
	GradeParams p;
	std::string lutPath;
	bool identity;
	std::vector<float> curves;
	uint64_t curvesSerial;
	{
		std::lock_guard<std::mutex> lock(f->m);
		identity = f->grade.IsIdentity();
		p = f->params;
		lutPath = f->lutPath;
		curvesSerial = f->curvesSerial;
		if (curvesSerial != f->curveTexSerial)
			curves = f->curves;
	}
	if (!f->effect && !f->effectFailed) {
		char *err = nullptr;
		f->effect = gs_effect_create(kEffect, "myobs_color_grade.effect", &err);
		if (!f->effect) {
			f->effectFailed = true;
			blog(LOG_ERROR, "[MyOBS Color] shader: %s", err ? err : "?");
		}
		bfree(err);
	}
	if (!f->effect || identity)
		return false;
	/* curves: a new table only when they changed (not on every intensity move) */
	if (curvesSerial != f->curveTexSerial) {
		if (f->curveTex)
			gs_texture_destroy(f->curveTex);
		f->curveTex = nullptr;
		if (curves.size() == (size_t)kCurveSize * 3) {
			std::vector<float> rgba((size_t)kCurveSize * 4);
			for (int i = 0; i < kCurveSize; i++) {
				for (int c = 0; c < 3; c++)
					rgba[(size_t)i * 4 + c] = curves[(size_t)i * 3 + c];
				rgba[(size_t)i * 4 + 3] = 1.0f;
			}
			const uint8_t *td = reinterpret_cast<const uint8_t *>(rgba.data());
			f->curveTex = gs_texture_create(kCurveSize, 1, GS_RGBA32F, 1, &td, 0);
		}
		f->curveTexSerial = curvesSerial;
	}
	/* LUT: what the worker has read for the path (while a new file is read the previous LUT stays) */
	if (lutPath.empty()) {
		if (f->lutShown)
			DestroyLutTextures(f);
		f->lutShown.reset();
		f->lutShownPath.clear();
		f->lutShownSerial = 0;
	} else {
		const LutCache::Result r = LutCache::Get().Peek(lutPath);
		if (r.state == LutState::Ready && (lutPath != f->lutShownPath || r.serial != f->lutShownSerial)) {
			if (UploadLut(f, *r.lut))
				f->lutShown = r.lut;
			else
				f->lutShown.reset();
			f->lutShownPath = lutPath;
			f->lutShownSerial = r.serial;
		} else if (r.state == LutState::Error && f->lutShownPath != lutPath) {
			DestroyLutTextures(f); /* a file that cannot be used: no LUT (the panel says why) */
			f->lutShown.reset();
			f->lutShownPath = lutPath;
			f->lutShownSerial = r.serial;
		}
	}
	const CubeLut *lut = f->lutShown.get();
	int kind = lut && p.lutAmount > 0.0f ? (lut->is3d ? 2 : 1) : 0;
	if ((kind == 2 && !f->lut3) || (kind == 1 && !f->lut1))
		kind = 0;

	gs_effect_t *e = f->effect;
	SetVec3(e, "wb", p.wb);
	SetVec3(e, "offs", p.offset);
	SetVec3(e, "lift", p.lift);
	SetVec3(e, "gain", p.gain);
	SetVec3(e, "gexp", p.gammaExp);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "contrast"), p.contrast);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "pivot"), p.pivot);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "sat"), p.sat);
	SetVec3(e, "hue0", p.hue);
	SetVec3(e, "hue1", p.hue + 3);
	SetVec3(e, "hue2", p.hue + 6);
	const bool useCurves = p.curves && f->curveTex;
	gs_effect_set_float(gs_effect_get_param_by_name(e, "use_curves"), useCurves ? 1.0f : 0.0f);
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "curve_tex"), f->curveTex);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "lut_kind"), (float)kind);
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "lut1d"), f->lut1);
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "lut3d"), f->lut3);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "lut_amount"), p.lutAmount);
	float dmin[3] = {0, 0, 0}, dscale[3] = {1, 1, 1};
	if (lut)
		for (int c = 0; c < 3; c++) {
			dmin[c] = lut->domainMin[c];
			dscale[c] = 1.0f / (lut->domainMax[c] - lut->domainMin[c]);
		}
	gs_effect_set_float(gs_effect_get_param_by_name(e, "lut_size"), lut ? (float)lut->size : 2.0f);
	SetVec3(e, "dom_min", dmin);
	SetVec3(e, "dom_scale", dscale);
	/* the zone colours and the selection only for the panel's picture (SetZonesViewRender); on air the
	 * grade as it is */
	const bool pickRaw = g_zonesView && g_selPick.load();
	const float flags[3] = {p.zones ? 1.0f : 0.0f, p.showZones && g_zonesView && !pickRaw ? 1.0f : 0.0f,
				p.showSel && g_zonesView && !pickRaw ? 1.0f : 0.0f};
	SetVec3(e, "z_flags", flags);
	vec4 edges;
	vec4_set(&edges, p.zEdges[0], p.zEdges[1], p.zEdges[2], p.zEdges[3]);
	gs_effect_set_vec4(gs_effect_get_param_by_name(e, "z_edges"), &edges);
	SetVec3(e, "z_hue", p.zHue);
	SetVec3(e, "z_sat", p.zSat);
	SetVec3(e, "z_bright", p.zBright);
	SetVec3(e, "z_bal0", p.zBal[0]);
	SetVec3(e, "z_bal1", p.zBal[1]);
	SetVec3(e, "z_bal2", p.zBal[2]);
	vec4 q;
	vec4_set(&q, p.cast && !pickRaw ? 1.0f : 0.0f, p.qOn[0], p.qOn[1], p.qOn[2]);
	gs_effect_set_vec4(gs_effect_get_param_by_name(e, "q_on"), &q);
	vec4_set(&q, p.qHue[0], p.qHue[1], p.qHue[2], p.qHue[3]);
	gs_effect_set_vec4(gs_effect_get_param_by_name(e, "q_hue"), &q);
	vec4_set(&q, p.qSat[0], p.qSat[1], p.qSat[2], p.qSat[3]);
	gs_effect_set_vec4(gs_effect_get_param_by_name(e, "q_sat"), &q);
	vec4_set(&q, p.qLum[0], p.qLum[1], p.qLum[2], p.qLum[3]);
	gs_effect_set_vec4(gs_effect_get_param_by_name(e, "q_lum"), &q);
	const float corr[3] = {p.qShift, p.qSat2, p.qBright};
	SetVec3(e, "q_corr", corr);
	return true;
}

void Render(void *data, gs_effect_t *)
{
	auto *f = static_cast<GradeFilter *>(data);
	obs_source_t *target = obs_filter_get_target(f->self);
	/* a hidden layer (switched off, faded out): nothing to grade, no pass for it */
	if (target && std::strcmp(obs_source_get_id(target), kLayerSourceId) == 0 && LayerSourceAlpha(target) <= 0.002f) {
		obs_source_skip_video_filter(f->self);
		return;
	}
	if (!Prepare(f)) {
		obs_source_skip_video_filter(f->self);
		return;
	}
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space = obs_source_get_color_space(target, 3, spaces);
	/* 16-bit float in between: the input is not rounded to 8 bits before the grade */
	if (!obs_source_process_filter_begin_with_color_space(f->self, GS_RGBA16F,
							      space == GS_CS_709_EXTENDED ? GS_CS_709_EXTENDED : GS_CS_SRGB_16F,
							      OBS_NO_DIRECT_RENDERING))
		return;
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->self, f->effect, 0, 0);
	gs_blend_state_pop();
}

enum gs_color_space ColorSpace(void *data, size_t, const enum gs_color_space *)
{
	auto *f = static_cast<GradeFilter *>(data);
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	return obs_source_get_color_space(obs_filter_get_target(f->self), 3, spaces);
}

obs_source_t *FindFilter(obs_source_t *input)
{
	obs_source_t *found = nullptr;
	obs_source_enum_filters(
		input,
		[](obs_source_t *, obs_source_t *filter, void *param) {
			auto **out = static_cast<obs_source_t **>(param);
			if (!*out && std::strcmp(obs_source_get_id(filter), kGradeFilterId) == 0)
				*out = obs_source_get_ref(filter);
		},
		&found);
	return found; /* new reference or nullptr */
}

} // namespace

void SetSelectionPickView(bool on)
{
	g_selPick = on;
}

void SetZonesViewRender(bool on)
{
	g_zonesView = on;
}

void RegisterGradeFilter()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = kGradeFilterId;
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB;
	info.get_name = [](void *) { return "MyOBS Color"; };
	info.create = Create;
	info.destroy = Destroy;
	info.update = nullptr; /* changes come through SetInputGrade (Apply), never from the settings on the graphics thread */
	info.video_render = Render;
	info.video_get_color_space = ColorSpace;
	obs_register_source(&info);
}

void SetInputGrade(obs_source_t *input, const Grade &g)
{
	if (!input)
		return;
	obs_data_t *d = GradeToData(g);
	obs_source_t *f = FindFilter(input);
	if (f) {
		obs_source_update(f, d); /* what the project saves */
		if (auto *gf = static_cast<GradeFilter *>(obs_obj_get_data(f)))
			Apply(gf, g); /* what is drawn */
	} else if (!g.IsIdentity() || !g.lutPath.empty()) {
		f = obs_source_create_private(kGradeFilterId, "MyOBS Color", d);
		if (f)
			obs_source_filter_add(input, f);
	}
	obs_source_release(f);
	obs_data_release(d);
}

Grade InputGrade(obs_source_t *input)
{
	obs_source_t *f = input ? FindFilter(input) : nullptr;
	if (!f)
		return Grade();
	obs_data_t *d = obs_source_get_settings(f);
	Grade g = GradeFromData(d);
	obs_data_release(d);
	obs_source_release(f);
	return g;
}

bool HasInputGrade(obs_source_t *input)
{
	obs_source_t *f = input ? FindFilter(input) : nullptr;
	obs_source_release(f);
	return f != nullptr;
}

void SetInputGradeBypass(obs_source_t *input, bool bypass)
{
	Grade g = InputGrade(input);
	g.bypass = bypass;
	SetInputGrade(input, g);
}

bool GradeActive(obs_source_t *holder)
{
	obs_source_t *f = holder ? FindFilter(holder) : nullptr;
	bool active = false;
	if (auto *gf = f ? static_cast<GradeFilter *>(obs_obj_get_data(f)) : nullptr) {
		std::lock_guard<std::mutex> lock(gf->m);
		active = !gf->grade.IsIdentity();
	}
	obs_source_release(f);
	return active;
}

bool DrawGraded(obs_source_t *holder, gs_texture_t *tex, uint32_t w, uint32_t h)
{
	if (!tex || !w || !h)
		return false;
	obs_source_t *f = holder ? FindFilter(holder) : nullptr;
	auto *gf = f ? static_cast<GradeFilter *>(obs_obj_get_data(f)) : nullptr;
	const bool ok = gf && Prepare(gf);
	if (ok) {
		gs_effect_set_texture_srgb(gs_effect_get_param_by_name(gf->effect, "image"), tex);
		while (gs_effect_loop(gf->effect, "Draw"))
			gs_draw_sprite(tex, 0, w, h);
	}
	obs_source_release(f);
	return ok;
}

namespace {
/* the LUT path of the input's grade filter ("" = none / no filter) */
std::string FilterLutPath(obs_source_t *input)
{
	obs_source_t *f = input ? FindFilter(input) : nullptr;
	if (!f)
		return "";
	auto *gf = static_cast<GradeFilter *>(obs_obj_get_data(f));
	std::string path;
	if (gf) {
		std::lock_guard<std::mutex> lock(gf->m);
		path = gf->lutPath;
	}
	obs_source_release(f);
	return path;
}
} // namespace

std::string InputGradeLutError(obs_source_t *input)
{
	const LutCache::Result r = LutCache::Get().Peek(FilterLutPath(input));
	return r.state == LutState::Error ? r.error : std::string();
}

LutState InputGradeLutState(obs_source_t *input)
{
	const std::string path = FilterLutPath(input);
	if (path.empty())
		return LutState::None;
	if (LutCache::Get().Busy(path))
		return LutState::Loading;
	return LutCache::Get().Peek(path).state;
}

} // namespace myobs
