// The test marker input and its readers (marker.hpp).
#include "marker.hpp"

#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

namespace myobs {
namespace marker {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kBarTop = 0.88, kBarBottom = 0.98;
constexpr float kAmp = 0.25f; // -12 dBFS
constexpr int kTones = 32;

uint32_t Check4(uint32_t id, uint32_t frame)
{
	uint32_t c = (id & 15) ^ ((id >> 4) & 15);
	for (int i = 0; i < 6; i++)
		c ^= (frame >> (4 * i)) & 15;
	return c & 15;
}

void Bits(uint32_t id, uint32_t frame, uint8_t *b)
{
	b[0] = 1;
	b[1] = 0;
	for (int i = 0; i < 8; i++)
		b[2 + i] = (uint8_t)((id >> (7 - i)) & 1);
	for (int i = 0; i < 24; i++)
		b[10 + i] = (uint8_t)((frame >> (23 - i)) & 1);
	const uint32_t c = Check4(id, frame);
	for (int i = 0; i < 4; i++)
		b[34 + i] = (uint8_t)((c >> (3 - i)) & 1);
	b[38] = 0;
	b[39] = 1;
}

void Fill(uint8_t *bgra, int stride, int x0, int y0, int x1, int y1, uint32_t c)
{
	for (int y = y0; y < y1; y++) {
		uint32_t *row = (uint32_t *)(bgra + (size_t)y * (size_t)stride);
		std::fill(row + x0, row + x1, c);
	}
}

} // namespace

uint32_t BackgroundBgra(uint32_t id)
{
	/* hue by the golden angle: neighbouring ids look different; mid brightness so the square and bar stand out */
	const double hue = std::fmod(id * 137.508, 360.0) / 60.0;
	const double s = 0.6, v = 0.5;
	const int i = (int)hue;
	const double f = hue - i, p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
	double r = v, g = t, b = p;
	switch (i % 6) {
	case 1: r = q, g = v, b = p; break;
	case 2: r = p, g = v, b = t; break;
	case 3: r = p, g = q, b = v; break;
	case 4: r = t, g = p, b = v; break;
	case 5: r = v, g = p, b = q; break;
	default: break;
	}
	auto c = [](double x) { return (uint32_t)std::lrint(std::clamp(x, 0.0, 1.0) * 255.0); };
	return c(b) | (c(g) << 8) | (c(r) << 16) | 0xFF000000u;
}

double ToneHz(uint32_t id)
{
	return 400.0 + 100.0 * (double)(id % kTones);
}

void Draw(uint8_t *bgra, int w, int h, int stride, uint32_t id, uint32_t frame)
{
	if (!bgra || w < kCells || h < 8)
		return;
	Fill(bgra, stride, 0, 0, w, h, BackgroundBgra(id));
	const int sq = std::max(2, h / 6);
	const int sx = (int)((int64_t)(frame % 60) * (w - sq) / 59);
	const int sy = h * 3 / 10;
	Fill(bgra, stride, sx, sy, std::min(w, sx + sq), std::min(h, sy + sq), 0xFFFFFFFFu);
	uint8_t b[kCells];
	Bits(id, frame, b);
	const int y0 = (int)(h * kBarTop), y1 = std::max(y0 + 1, (int)(h * kBarBottom));
	for (int i = 0; i < kCells; i++) {
		const int x0 = (int)((int64_t)i * w / kCells), x1 = (int)((int64_t)(i + 1) * w / kCells);
		Fill(bgra, stride, x0, y0, x1, y1, b[i] ? 0xFFEBEBEBu : 0xFF101010u);
	}
}

std::string BarLevels(const uint8_t *px, int w, int h, int stride, bool rgba)
{
	std::string s;
	if (!px || w < kCells || h < 16)
		return s;
	const int ri = rgba ? 0 : 2, bi = rgba ? 2 : 0;
	auto lum = [&](int x, int y) {
		const uint8_t *p = px + (size_t)y * (size_t)stride + (size_t)x * 4;
		return (2 * p[ri] + 5 * p[1] + p[bi]) / 8;
	};
	const int y = (int)(h * (kBarTop + kBarBottom) * 0.5);
	for (int i = 0; i < kCells; i++)
		s += std::to_string(lum((int)((i + 0.5) * w / kCells), y) * 99 / 255) + (i + 1 < kCells ? " " : "");
	s += " | top " + std::to_string(lum(w / 2, h / 10) * 99 / 255) + " mid " + std::to_string(lum(w / 2, h / 2) * 99 / 255);
	return s;
}

namespace {
void Cells(const uint8_t *px, int w, int h, int stride, bool rgba, float *v)
{
	const double bh = h * (kBarBottom - kBarTop);
	const int y0 = (int)(h * kBarTop + bh * 0.25), y1 = std::max(y0 + 1, (int)(h * kBarBottom - bh * 0.25));
	const int ri = rgba ? 0 : 2, bi = rgba ? 2 : 0;
	for (int i = 0; i < kCells; i++) {
		const double cw = (double)w / kCells, cx = (i + 0.5) * cw;
		const int x0 = (int)(cx - cw * 0.25), x1 = std::max(x0 + 1, (int)(cx + cw * 0.25));
		const int ystep = std::max(1, (y1 - y0) / 8), xstep = std::max(1, (x1 - x0) / 8);
		double sum = 0;
		int n = 0;
		for (int y = y0; y < y1; y += ystep)
			for (int x = x0; x < x1; x += xstep) {
				const uint8_t *p = px + (size_t)y * (size_t)stride + (size_t)x * 4;
				sum += (2.0 * p[ri] + 5.0 * p[1] + p[bi]) / 8.0;
				n++;
			}
		v[i] = (float)(sum / std::max(1, n) / 255.0);
	}
}
} // namespace

bool BarPresent(const uint8_t *px, int w, int h, int stride, bool rgba)
{
	if (!px || w < kCells * 2 || h < 16)
		return false;
	float v[kCells];
	Cells(px, w, h, stride, rgba, v);
	const float c = (v[0] + v[39] - v[1] - v[38]) * 0.5f;
	return c >= 0.12f && std::fabs(v[0] - v[39]) < c * 0.15f && std::fabs(v[1] - v[38]) < c * 0.15f;
}

bool BlendOf(const uint8_t *px, int w, int h, int stride, bool rgba, uint32_t id, uint32_t fa, uint32_t fb, float *weight)
{
	if (!px || w < kCells * 2 || h < 16)
		return false;
	float v[kCells];
	Cells(px, w, h, stride, rgba, v);
	const float white = (v[0] + v[39]) * 0.5f, black = (v[1] + v[38]) * 0.5f, c = white - black;
	if (c < 0.12f)
		return false;
	uint8_t a[kCells], b[kCells];
	Bits(id, fa & 0xFFFFFF, a);
	Bits(id, fb & 0xFFFFFF, b);
	double sum = 0, sum2 = 0;
	int n = 0;
	for (int i = 0; i < kCells; i++) {
		const float la = a[i] ? white : black, lb = b[i] ? white : black;
		if (a[i] == b[i]) {
			if (std::fabs(v[i] - la) > c * 0.25f)
				return false;
			continue;
		}
		const double al = (v[i] - lb) / (la - lb);
		if (al < -0.15 || al > 1.15)
			return false;
		sum += al;
		sum2 += al * al;
		n++;
	}
	if (!n)
		return false;
	const double mean = sum / n, var = sum2 / n - mean * mean;
	if (var > 0.15 * 0.15)
		return false;
	if (weight)
		*weight = (float)mean;
	return true;
}

bool Decode(const uint8_t *px, int w, int h, int stride, bool rgba, Code &out)
{
	if (!px || w < kCells * 2 || h < 16)
		return false;
	float v[kCells];
	Cells(px, w, h, stride, rgba, v);
	const float white = (v[0] + v[39]) * 0.5f, black = (v[1] + v[38]) * 0.5f;
	const float contrast = white - black;
	if (contrast < 0.12f)
		return false;
	const float mid = (white + black) * 0.5f;
	uint8_t b[kCells];
	for (int i = 0; i < kCells; i++) {
		if (std::fabs(v[i] - mid) < contrast * 0.25f)
			return false; /* neither white nor black: a mix, a blur, not a marker */
		b[i] = v[i] > mid;
	}
	if (b[0] != 1 || b[1] != 0 || b[38] != 0 || b[39] != 1)
		return false;
	uint32_t id = 0, frame = 0, c = 0;
	for (int i = 0; i < 8; i++)
		id = (id << 1) | b[2 + i];
	for (int i = 0; i < 24; i++)
		frame = (frame << 1) | b[10 + i];
	for (int i = 0; i < 4; i++)
		c = (c << 1) | b[34 + i];
	if (c != Check4(id, frame))
		return false;
	out.id = id;
	out.frame = frame;
	out.contrast = contrast;
	return true;
}

int DetectTone(const float *s, size_t n, int rate, double *level)
{
	if (level)
		*level = 0.0;
	if (!s || n < 256 || rate <= 0)
		return -1;
	double energy = 0;
	for (size_t i = 0; i < n; i++)
		energy += (double)s[i] * s[i];
	if (level)
		*level = std::sqrt(energy / (double)n);
	if (energy / (double)n < 1e-6) /* below -60 dBFS: silence */
		return -1;
	int best = -1;
	double bestP = 0;
	for (int k = 0; k < kTones; k++) {
		const double w = 2.0 * kPi * ToneHz((uint32_t)k) / rate, c = 2.0 * std::cos(w);
		double s1 = 0, s2 = 0;
		for (size_t i = 0; i < n; i++) {
			const double s0 = s[i] + c * s1 - s2;
			s2 = s1;
			s1 = s0;
		}
		const double p = s1 * s1 + s2 * s2 - c * s1 * s2;
		if (p > bestP) {
			bestP = p;
			best = k;
		}
	}
	/* a pure sine: p = (A n / 2)^2, energy = A^2 n / 2, so p / (energy n / 2) = 1 */
	return bestP / (energy * (double)n * 0.5) > 0.5 ? best : -1;
}

size_t FindGaps(const float *s, size_t n, int rate, size_t *starts, size_t max)
{
	const size_t win = (size_t)std::max(1, rate / 1000);
	const size_t wins = n / win;
	if (!s || wins < 40 || !starts || !max)
		return 0;
	std::vector<float> rms(wins);
	for (size_t k = 0; k < wins; k++) {
		double e = 0;
		for (size_t i = 0; i < win; i++)
			e += (double)s[k * win + i] * s[k * win + i];
		rms[k] = (float)std::sqrt(e / (double)win);
	}
	std::vector<float> sorted(rms);
	std::nth_element(sorted.begin(), sorted.begin() + (ptrdiff_t)(wins / 2), sorted.end());
	const float loud = sorted[wins / 2];
	if (loud < 1e-3f)
		return 0;
	size_t found = 0;
	for (size_t k = 1; k + 15 < wins && found < max; k++) {
		if (rms[k] >= loud * 0.1f || rms[k - 1] < loud * 0.5f)
			continue;
		size_t run = 0;
		while (k + run < wins && rms[k + run] < loud * 0.1f)
			run++;
		if (run >= 15 && run <= 25)
			starts[found++] = k * win;
		k += run;
	}
	return found;
}

/* ---- the input ---- */

namespace {

struct Data {
	obs_source_t *self = nullptr;
	std::atomic<uint32_t> id{1};
	std::atomic<uint32_t> w{0}, h{0}; // 0 = the project's size
	std::atomic<bool> stop{false};
	std::thread thread;
};

void Run(Data *d)
{
	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	const uint64_t num = ovi.fps_num ? ovi.fps_num : 30, den = ovi.fps_den ? ovi.fps_den : 1;
	const uint64_t t0 = os_gettime_ns();
	std::vector<uint8_t> pic;
	std::vector<float> snd;
	uint64_t audioPos = 0;
	double phase = 0.0;
	for (uint64_t k = 0; !d->stop.load(); k++) {
		const uint64_t tk = t0 + k * den * 1000000000ULL / num;
		uint32_t w = d->w.load(), h = d->h.load();
		if (!w || !h) {
			w = ovi.base_width ? ovi.base_width : 1920;
			h = ovi.base_height ? ovi.base_height : 1080;
		}
		const uint32_t id = d->id.load();
		pic.resize((size_t)w * h * 4);
		Draw(pic.data(), (int)w, (int)h, (int)w * 4, id, (uint32_t)(k & 0xFFFFFF));
		obs_source_frame f = {};
		f.data[0] = pic.data();
		f.linesize[0] = w * 4;
		f.width = w;
		f.height = h;
		f.format = VIDEO_FORMAT_BGRA;
		f.full_range = true;
		f.timestamp = tk;
		obs_source_output_video(d->self, &f);

		const uint64_t target = (tk - t0) / 1000ULL * kRate / 1000000ULL;
		if (target > audioPos) {
			const size_t m = (size_t)(target - audioPos);
			snd.resize(m * 2);
			const double step = 2.0 * kPi * ToneHz(id) / kRate;
			for (size_t i = 0; i < m; i++) {
				const bool gap = ((audioPos + i) % kRate) < (uint64_t)kGapSamples;
				const float v = gap ? 0.0f : kAmp * (float)std::sin(phase);
				phase = std::fmod(phase + step, 2.0 * kPi);
				snd[2 * i] = snd[2 * i + 1] = v;
			}
			obs_source_audio a = {};
			a.data[0] = (const uint8_t *)snd.data();
			a.frames = (uint32_t)m;
			a.speakers = SPEAKERS_STEREO;
			a.format = AUDIO_FORMAT_FLOAT;
			a.samples_per_sec = kRate;
			a.timestamp = t0 + audioPos * 1000000000ULL / kRate;
			obs_source_output_audio(d->self, &a);
			audioPos = target;
		}
		os_sleepto_ns(t0 + (k + 1) * den * 1000000000ULL / num);
	}
}

void Update(void *p, obs_data_t *s)
{
	Data *d = (Data *)p;
	d->id.store((uint32_t)std::clamp<long long>(obs_data_get_int(s, "id"), 0, 255));
	const long long w = obs_data_get_int(s, "width"), h = obs_data_get_int(s, "height");
	d->w.store(w >= 64 && w <= 8192 && h >= 64 && h <= 8192 ? (uint32_t)w : 0);
	d->h.store(w >= 64 && w <= 8192 && h >= 64 && h <= 8192 ? (uint32_t)h : 0);
}

void *Create(obs_data_t *s, obs_source_t *self)
{
	Data *d = new Data;
	d->self = self;
	Update(d, s);
	d->thread = std::thread(Run, d);
	return d;
}

void Destroy(void *p)
{
	Data *d = (Data *)p;
	d->stop.store(true);
	if (d->thread.joinable())
		d->thread.join();
	delete d;
}

void Defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "id", 1);
	obs_data_set_default_int(s, "width", 0);
	obs_data_set_default_int(s, "height", 0);
}

obs_properties_t *Properties(void *)
{
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_int(props, "id", "Marker number", 0, 255, 1);
	obs_properties_add_int(props, "width", "Width (0 = project)", 0, 8192, 1);
	obs_properties_add_int(props, "height", "Height (0 = project)", 0, 8192, 1);
	return props;
}

} // namespace

void RegisterSource()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = kSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO;
	info.icon_type = OBS_ICON_TYPE_CUSTOM;
	info.get_name = [](void *) { return "MyOBS test marker"; };
	info.create = Create;
	info.destroy = Destroy;
	info.update = Update;
	info.get_defaults = Defaults;
	info.get_properties = Properties;
	obs_register_source(&info);
}

bool IsMarker(obs_source_t *source)
{
	const char *id = source ? obs_source_get_id(source) : nullptr;
	return id && std::strcmp(id, kSourceId) == 0;
}

} // namespace marker
} // namespace myobs
