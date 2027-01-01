#include "audiofx.hpp"
#include "aec.hpp"

#include <obs.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <map>
#include <string>

namespace myobs::fx {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr size_t kSub = 16;          // samples between parameter updates
constexpr double kSmoothSec = 0.02;  // parameter smoothing time constant
constexpr double kSwitchSec = 0.01;  // on / off cross-fades
constexpr size_t kRing = 16384;      // analyser ring (mono)

double DbToLin(double db)
{
	return std::pow(10.0, db / 20.0);
}

double TimeCoef(double ms, double rate)
{
	const double n = std::max(1e-3, ms) * 0.001 * rate;
	return std::exp(-1.0 / n);
}

} // namespace

const char *BandTypeKey(BandType t)
{
	switch (t) {
	case BandType::Bell:
		return "bell";
	case BandType::LowShelf:
		return "lowshelf";
	case BandType::HighShelf:
		return "highshelf";
	case BandType::LowCut:
		return "lowcut";
	case BandType::HighCut:
		return "highcut";
	case BandType::Notch:
		return "notch";
	}
	return "bell";
}

bool BandTypeFromKey(const char *key, BandType &out)
{
	for (int i = 0; i <= (int)BandType::Notch; i++)
		if (key && std::strcmp(key, BandTypeKey((BandType)i)) == 0) {
			out = (BandType)i;
			return true;
		}
	return false;
}

const char *ChannelModeKey(ChannelMode m)
{
	switch (m) {
	case ChannelMode::LeftBoth:
		return "left";
	case ChannelMode::RightBoth:
		return "right";
	case ChannelMode::Swap:
		return "swap";
	case ChannelMode::Mono:
		return "mono";
	default:
		return "stereo";
	}
}

bool ChannelModeFromKey(const char *key, ChannelMode &out)
{
	if (!key)
		return false;
	for (int m = 0; m <= (int)ChannelMode::Mono; m++)
		if (std::strcmp(key, ChannelModeKey((ChannelMode)m)) == 0) {
			out = (ChannelMode)m;
			return true;
		}
	return false;
}

double ReverbFeedback(double delaySec, double rt60)
{
	/* after rt60 seconds the loop has gone round rt60 / delay times and is 60 dB down */
	return std::pow(10.0, -3.0 * delaySec / std::max(0.05, rt60));
}

bool ReverbPreset(const char *key, Params &p)
{
	struct R {
		const char *k;
		double room, decay, pre, damp, width, mix;
	};
	static const R presets[] = {
		{"room", 0.35, 0.7, 5, 0.55, 0.8, 0.18},   {"studio", 0.5, 1.2, 12, 0.45, 1.0, 0.2},
		{"hall", 0.85, 2.8, 30, 0.35, 1.0, 0.28},  {"plate", 0.6, 1.8, 0, 0.15, 1.0, 0.25},
		{"church", 1.0, 5.5, 45, 0.3, 1.0, 0.32},
	};
	for (const R &r : presets)
		if (key && std::strcmp(key, r.k) == 0) {
			p.revRoom = r.room;
			p.revDecay = r.decay;
			p.revPreDelay = r.pre;
			p.revDamp = r.damp;
			p.revWidth = r.width;
			p.revMix = r.mix;
			return true;
		}
	return false;
}

const char *ReverbPresetOf(const Params &p)
{
	static const char *keys[] = {"room", "studio", "hall", "plate", "church"};
	for (const char *k : keys) {
		Params q = p;
		ReverbPreset(k, q);
		auto same = [](double a, double b) { return std::fabs(a - b) < 1e-3 * std::max(1.0, std::fabs(a)); };
		if (same(q.revRoom, p.revRoom) && same(q.revDecay, p.revDecay) && same(q.revPreDelay, p.revPreDelay) && same(q.revDamp, p.revDamp) &&
		    same(q.revWidth, p.revWidth) && same(q.revMix, p.revMix))
			return k;
	}
	return "";
}

namespace {
/* Freeverb's tunings (44.1 kHz): the processor's and the picture's */
const int kRevCombs[8] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
const int kRevAps[4] = {556, 441, 341, 225};
} // namespace

void ReverbImpulse(const Params &p, double rate, double seconds, std::vector<float> &left, std::vector<float> &right)
{
	const size_t n = (size_t)std::max(1.0, seconds * rate);
	left.assign(n, 0.0f);
	right.assign(n, 0.0f);
	struct Line {
		std::vector<float> buf;
		size_t pos = 0;
		double store = 0.0, fb = 0.0;
	};
	const double k = rate / 44100.0, sz = 0.55 + 0.9 * std::clamp(p.revRoom, 0.0, 1.0), damp = std::clamp(p.revDamp, 0.0, 1.0) * 0.4;
	Line comb[2][8], ap[2][4];
	for (int side = 0; side < 2; side++) {
		const int spread = side ? 23 : 0;
		for (int i = 0; i < 8; i++) {
			comb[side][i].buf.assign(std::max<size_t>(8, (size_t)std::lround((kRevCombs[i] + spread) * k * sz)), 0.0f);
			comb[side][i].fb = ReverbFeedback((double)comb[side][i].buf.size() / rate, std::clamp(p.revDecay, 0.2, 10.0));
		}
		for (int i = 0; i < 4; i++)
			ap[side][i].buf.assign(std::max<size_t>(4, (size_t)std::lround((kRevAps[i] + spread) * k)), 0.0f);
	}
	const size_t pre = (size_t)std::lround(std::clamp(p.revPreDelay, 0.0, 200.0) * 0.001 * rate);
	const double width = std::clamp(p.revWidth, 0.0, 1.0), w1 = width / 2.0 + 0.5, w2 = (1.0 - width) / 2.0;
	for (size_t t = 0; t < n; t++) {
		const double feed = (t == pre ? 1.0 : 0.0) * 0.015;
		double out[2] = {0.0, 0.0};
		for (int side = 0; side < 2; side++) {
			double o = 0.0;
			for (Line &cb : comb[side]) {
				const double y = cb.buf[cb.pos];
				cb.store = y * (1.0 - damp) + cb.store * damp;
				if (std::fabs(cb.store) < 1e-25)
					cb.store = 0.0;
				cb.buf[cb.pos] = (float)(feed + cb.store * cb.fb);
				cb.pos = (cb.pos + 1) % cb.buf.size();
				o += y;
			}
			for (Line &a : ap[side]) {
				const double b = a.buf[a.pos];
				a.buf[a.pos] = (float)(o + b * 0.5);
				a.pos = (a.pos + 1) % a.buf.size();
				o = b - o;
			}
			out[side] = o;
		}
		left[t] = (float)((out[0] * w1 + out[1] * w2) * 3.0);
		right[t] = (float)((out[1] * w1 + out[0] * w2) * 3.0);
	}
}

void PreStage(const Params &p, float *const *data, size_t channels, size_t frames, double &trimNow)
{
	if (!data || !frames)
		return;
	if (channels >= 2 && data[0] && data[1] && p.Routing()) {
		float *l = data[0], *r = data[1];
		for (size_t i = 0; i < frames; i++) {
			float a = l[i], b = r[i];
			switch (p.channels) {
			case ChannelMode::LeftBoth:
				b = a;
				break;
			case ChannelMode::RightBoth:
				a = b;
				break;
			case ChannelMode::Swap:
				std::swap(a, b);
				break;
			case ChannelMode::Mono:
				a = b = 0.5f * (a + b);
				break;
			default:
				break;
			}
			l[i] = p.invertL ? -a : a;
			r[i] = p.invertR ? -b : b;
		}
	}
	const double want = std::clamp(p.trim, 0.0, kGainMaxLin);
	if (trimNow == 1.0 && want == 1.0)
		return;
	for (size_t c = 0; c < channels; c++) {
		if (!data[c])
			continue;
		for (size_t i = 0; i < frames; i++)
			data[c][i] = (float)(data[c][i] * (trimNow + (want - trimNow) * (double)(i + 1) / (double)frames));
	}
	trimNow = want;
}

void Params::Clamp()
{
	trim = std::clamp(trim, 0.0, kGainMaxLin);
	gateThreshold = std::clamp(gateThreshold, -90.0, 0.0);
	gateAttack = std::clamp(gateAttack, 0.05, 200.0);
	gateHold = std::clamp(gateHold, 0.0, 2000.0);
	gateRelease = std::clamp(gateRelease, 1.0, 5000.0);
	gateRange = std::clamp(gateRange, -90.0, 0.0);
	bands = std::clamp(bands, 0, kMaxBands);
	eqOutput = std::clamp(eqOutput, -kEqOutputDb, kEqOutputDb);
	for (Band &b : band) {
		b.freq = std::clamp(b.freq, 20.0, 20000.0);
		b.gain = std::clamp(b.gain, -24.0, 24.0);
		b.q = std::clamp(b.q, 0.1, 18.0);
		b.slope = b.slope >= 48 ? 48 : b.slope >= 24 ? 24 : 12;
		if ((int)b.type < 0 || (int)b.type > (int)BandType::Notch)
			b.type = BandType::Bell;
	}
	compThreshold = std::clamp(compThreshold, -60.0, 0.0);
	compRatio = std::clamp(compRatio, 1.0, 50.0);
	compAttack = std::clamp(compAttack, 0.05, 500.0);
	compRelease = std::clamp(compRelease, 5.0, 5000.0);
	compKnee = std::clamp(compKnee, 0.0, 24.0);
	compMakeup = std::clamp(compMakeup, -12.0, kGainMaxDb);
	if ((int)channels < 0 || (int)channels > (int)ChannelMode::Mono)
		channels = ChannelMode::Stereo;
	revRoom = std::clamp(revRoom, 0.0, 1.0);
	revDecay = std::clamp(revDecay, 0.2, 10.0);
	revPreDelay = std::clamp(revPreDelay, 0.0, 200.0);
	revDamp = std::clamp(revDamp, 0.0, 1.0);
	revWidth = std::clamp(revWidth, 0.0, 1.0);
	revMix = std::clamp(revMix, 0.0, 1.0);
	limCeiling = std::clamp(limCeiling, -30.0, 0.0);
	limRelease = std::clamp(limRelease, 1.0, 2000.0);
	limLookahead = std::clamp(limLookahead, 1.0, 5.0);
}

bool EqPreset(const char *key, Params &p)
{
	auto set = [&p](std::initializer_list<Band> bands) {
		p.bands = 0;
		for (const Band &b : bands)
			p.band[(size_t)p.bands++] = b;
		p.eqOn = true;
	};
	const std::string k = key ? key : "";
	if (k == "voice")
		set({{true, BandType::LowCut, 80.0, 0.0, 0.707, 24},
		     {true, BandType::Bell, 250.0, -3.0, 1.2, 12},
		     {true, BandType::Bell, 3200.0, 3.0, 1.0, 12},
		     {true, BandType::HighShelf, 10000.0, 2.0, 0.707, 12}});
	else if (k == "music")
		set({{true, BandType::LowCut, 30.0, 0.0, 0.707, 12},
		     {true, BandType::LowShelf, 100.0, 2.0, 0.707, 12},
		     {true, BandType::Bell, 400.0, -1.5, 0.9, 12},
		     {true, BandType::HighShelf, 12000.0, 2.0, 0.707, 12}});
	else if (k == "phone")
		set({{true, BandType::LowCut, 300.0, 0.0, 0.707, 48},
		     {true, BandType::Bell, 1500.0, 4.0, 0.8, 12},
		     {true, BandType::HighCut, 3400.0, 0.0, 0.707, 48}});
	else if (k == "flat") {
		p.bands = 0;
		p.eqOn = false;
	} else
		return false;
	return true;
}

/* ---- design (RBJ Audio EQ Cookbook) ---- */

static Biquad Rbj(BandType type, double f, double gainDb, double q, double rate)
{
	f = std::clamp(f, 5.0, rate * 0.49);
	q = std::max(0.05, q);
	const double w0 = 2.0 * kPi * f / rate, c = std::cos(w0), s = std::sin(w0);
	const double alpha = s / (2.0 * q), A = std::pow(10.0, gainDb / 40.0), sa = 2.0 * std::sqrt(A) * alpha;
	double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
	switch (type) {
	case BandType::Bell:
		b0 = 1 + alpha * A, b1 = -2 * c, b2 = 1 - alpha * A, a0 = 1 + alpha / A, a1 = -2 * c, a2 = 1 - alpha / A;
		break;
	case BandType::LowShelf:
		b0 = A * ((A + 1) - (A - 1) * c + sa), b1 = 2 * A * ((A - 1) - (A + 1) * c), b2 = A * ((A + 1) - (A - 1) * c - sa);
		a0 = (A + 1) + (A - 1) * c + sa, a1 = -2 * ((A - 1) + (A + 1) * c), a2 = (A + 1) + (A - 1) * c - sa;
		break;
	case BandType::HighShelf:
		b0 = A * ((A + 1) + (A - 1) * c + sa), b1 = -2 * A * ((A - 1) + (A + 1) * c), b2 = A * ((A + 1) + (A - 1) * c - sa);
		a0 = (A + 1) - (A - 1) * c + sa, a1 = 2 * ((A - 1) - (A + 1) * c), a2 = (A + 1) - (A - 1) * c - sa;
		break;
	case BandType::LowCut:
		b0 = (1 + c) / 2, b1 = -(1 + c), b2 = (1 + c) / 2, a0 = 1 + alpha, a1 = -2 * c, a2 = 1 - alpha;
		break;
	case BandType::HighCut:
		b0 = (1 - c) / 2, b1 = 1 - c, b2 = (1 - c) / 2, a0 = 1 + alpha, a1 = -2 * c, a2 = 1 - alpha;
		break;
	case BandType::Notch:
		b0 = 1, b1 = -2 * c, b2 = 1, a0 = 1 + alpha, a1 = -2 * c, a2 = 1 - alpha;
		break;
	}
	return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

int DesignBand(const Band &b, double rate, Biquad out[4])
{
	if (b.type == BandType::LowCut || b.type == BandType::HighCut) {
		/* Butterworth: 12 dB/oct one section (its Q is the band's), 24: two, 48: four */
		static const double q24[2] = {0.54119610, 1.30656296};
		static const double q48[4] = {0.50979558, 0.60134489, 0.89997622, 2.56291545};
		if (b.slope >= 48) {
			for (int i = 0; i < 4; i++)
				out[i] = Rbj(b.type, b.freq, 0.0, q48[i], rate);
			return 4;
		}
		if (b.slope >= 24) {
			for (int i = 0; i < 2; i++)
				out[i] = Rbj(b.type, b.freq, 0.0, q24[i], rate);
			return 2;
		}
		out[0] = Rbj(b.type, b.freq, 0.0, b.q, rate);
		return 1;
	}
	out[0] = Rbj(b.type, b.freq, b.gain, b.q, rate);
	return 1;
}

double BiquadDb(const Biquad &q, double freq, double rate)
{
	const double w = 2.0 * kPi * freq / rate;
	const std::complex<double> z1 = std::polar(1.0, -w), z2 = std::polar(1.0, -2.0 * w);
	const std::complex<double> h = (q.b0 + q.b1 * z1 + q.b2 * z2) / (1.0 + q.a1 * z1 + q.a2 * z2);
	return 20.0 * std::log10(std::max(1e-12, std::abs(h)));
}

double BandDb(const Band &b, double freq, double rate)
{
	Biquad s[4];
	const int n = DesignBand(b, rate, s);
	double db = 0.0;
	for (int i = 0; i < n; i++)
		db += BiquadDb(s[i], freq, rate);
	return db;
}

double EqDb(const Params &p, double freq, double rate)
{
	if (!p.eqOn || p.bypass)
		return 0.0;
	double db = 0.0;
	for (int i = 0; i < p.bands; i++)
		if (p.band[(size_t)i].on)
			db += BandDb(p.band[(size_t)i], freq, rate);
	return db + p.eqOutput;
}

double CompressorGainDb(double x, double t, double ratio, double knee)
{
	const double d = x - t;
	if (knee > 0.0 && 2.0 * std::fabs(d) <= knee) {
		const double k = d + knee / 2.0;
		return (1.0 / ratio - 1.0) * k * k / (2.0 * knee);
	}
	if (d <= 0.0)
		return 0.0;
	return (1.0 / ratio - 1.0) * d;
}

/* ---- the chain ---- */

struct Chain::Shared {
	mutable std::mutex m;
	Params p;
	std::atomic<uint32_t> version{1};
	std::atomic<float> grGate{0.0f}, grComp{0.0f}, grLim{0.0f};
	std::atomic<bool> analyser{false};
	std::mutex specM;
	std::vector<float> pre = std::vector<float>(kRing, 0.0f), post = std::vector<float>(kRing, 0.0f);
	size_t w = 0, filled = 0;
};

class Chain::Processor {
public:
	Processor(std::shared_ptr<Shared> sh, bool meters) : sh_(std::move(sh)), meters_(meters) {}

	void Run(float *const *data, size_t channels, size_t frames, double rate, bool pre)
	{
		channels = std::min<size_t>(channels, kMaxChannels);
		if (!frames || !channels)
			return;
		const uint32_t v = sh_->version.load(std::memory_order_acquire);
		if (v != seen_) {
			std::unique_lock<std::mutex> lock(sh_->m, std::try_to_lock);
			if (lock.owns_lock()) {
				p_ = sh_->p;
				seen_ = v;
			}
		}
		if (rate != rate_) {
			rate_ = rate;
			ResetAll();
		}
		/* nothing to do: the gain is 1 and every effect is off and faded out */
		/* pre: the channels and the gain were done before (PreStage): here the gain is 1, no routing */
		if (pre) {
			trimNow_ = trimFrom_ = 1.0;
			p_.trim = 1.0;
			p_.channels = ChannelMode::Stereo;
			p_.invertL = p_.invertR = false;
		}
		const bool idle = !p_.AnyEffect() && trimNow_ == p_.trim && p_.trim == 1.0 && gateWet_ == 0.0 && compWet_ == 0.0 &&
				  limWet_ == 0.0 && revWet_ == 0.0 && !AnyBandWet() && eqOutNow_ == 1.0;
		if (idle) {
			stale_ = true;
			if (meters_) {
				sh_->grGate.store(0.0f, std::memory_order_relaxed);
				sh_->grComp.store(0.0f, std::memory_order_relaxed);
				sh_->grLim.store(0.0f, std::memory_order_relaxed);
			}
			if (meters_ && sh_->analyser.load(std::memory_order_relaxed))
				Analyse(data, channels, frames, data, frames);
			return;
		}
		if (stale_) {
			ResetDynamics();
			stale_ = false;
		}
		float minGate = 1.0f, minComp = 1.0f, minLim = 1.0f;
		const bool analyse = meters_ && sh_->analyser.load(std::memory_order_relaxed);
		if (analyse)
			preBuf_.resize(frames);
		for (size_t start = 0; start < frames; start += kSub) {
			const size_t n = std::min(kSub, frames - start);
			UpdateBlock(n);
			const double trim0 = trimFrom_, trim1 = trimNow_, out0 = eqOutFrom_, out1 = eqOutNow_;
			for (size_t i = 0; i < n; i++) {
				const size_t k = start + i;
				double x[kMaxChannels];
				const double t = trim0 + (trim1 - trim0) * (double)(i + 1) / (double)n;
				const double eqOut = out0 + (out1 - out0) * (double)(i + 1) / (double)n;
				for (size_t c = 0; c < channels; c++)
					x[c] = (double)data[c][k] * t;

				/* channels: the left / right routing and phase (a stereo mic with one live side) */
				if (channels >= 2 && route_) {
					const double l = x[0], rr = x[1];
					switch (p_.channels) {
					case ChannelMode::LeftBoth:
						x[0] = x[1] = l;
						break;
					case ChannelMode::RightBoth:
						x[0] = x[1] = rr;
						break;
					case ChannelMode::Swap:
						x[0] = rr;
						x[1] = l;
						break;
					case ChannelMode::Mono:
						x[0] = x[1] = 0.5 * (l + rr);
						break;
					default:
						break;
					}
					if (p_.invertL)
						x[0] = -x[0];
					if (p_.invertR)
						x[1] = -x[1];
				} else if (channels == 1 && p_.invertL) {
					x[0] = -x[0];
				}

				/* noise gate */
				gateWet_ = Step(gateWet_, gateTarget_, switchStep_);
				if (gateWet_ > 0.0) {
					double pk = 0.0;
					for (size_t c = 0; c < channels; c++)
						pk = std::max(pk, std::fabs(x[c]));
					double tgt;
					if (pk >= gateThr_) {
						holdLeft_ = holdSamples_;
						tgt = 1.0;
					} else if (holdLeft_ > 0) {
						holdLeft_--;
						tgt = 1.0;
					} else
						tgt = gateRangeLin_;
					const double coef = tgt > gateGain_ ? gateAtt_ : gateRel_;
					gateGain_ = tgt + (gateGain_ - tgt) * coef;
					const double g = 1.0 + gateWet_ * (gateGain_ - 1.0);
					for (size_t c = 0; c < channels; c++)
						x[c] *= g;
					minGate = std::min(minGate, (float)g);
				}
				if (analyse) {
					double m = 0.0;
					for (size_t c = 0; c < std::min<size_t>(channels, 2); c++)
						m += x[c];
					preBuf_[k] = (float)(m / (double)std::min<size_t>(channels, 2));
				}

				/* parametric EQ */
				for (BandState &b : bands_) {
					if (b.n == 0)
						continue;
					b.wet = Step(b.wet, b.target, switchStep_);
					for (size_t c = 0; c < channels; c++) {
						double y = x[c];
						for (int s = 0; s < b.n; s++) {
							const Biquad &q = b.c[s];
							double *z = b.z[s][c];
							const double o = q.b0 * y + z[0];
							z[0] = q.b1 * y - q.a1 * o + z[1];
							z[1] = q.b2 * y - q.a2 * o;
							y = o;
						}
						x[c] = x[c] + b.wet * (y - x[c]);
					}
				}
				if (eqOut != 1.0) /* the EQ's output gain */
					for (size_t c = 0; c < channels; c++)
						x[c] *= eqOut;

				/* compressor (feed-forward, peak detector, smoothed gain in dB) */
				compWet_ = Step(compWet_, compTarget_, switchStep_);
				if (compWet_ > 0.0) {
					double pk = 0.0;
					for (size_t c = 0; c < channels; c++)
						pk = std::max(pk, std::fabs(x[c]));
					compEnv_ = pk > compEnv_ ? pk : pk + (compEnv_ - pk) * compDet_;
					const double lvl = 20.0 * std::log10(compEnv_ + 1e-12);
					const double gr = CompressorGainDb(lvl, p_.compThreshold, p_.compRatio, p_.compKnee);
					compGr_ = gr + (compGr_ - gr) * (gr < compGr_ ? compAtt_ : compRel_);
					const double g = 1.0 + compWet_ * (DbToLin(compGr_ + makeupNow_) - 1.0);
					for (size_t c = 0; c < channels; c++)
						x[c] *= g;
					minComp = std::min(minComp, (float)DbToLin(compGr_));
				}

				/* reverb (Freeverb-style: 8 parallel damped combs into 4 allpasses per side, after a pre-delay) */
				revWet_ = Step(revWet_, revTarget_, switchStep_);
				if (revWet_ > 0.0 && !rev_[0].comb.empty()) {
					double in = 0.0;
					for (size_t c = 0; c < std::min<size_t>(channels, 2); c++)
						in += x[c];
					in /= (double)std::min<size_t>(channels, 2);
					revPre_[revPrePos_] = (float)in;
					const size_t rd = (revPrePos_ + revPre_.size() - revPreLen_) % revPre_.size();
					revPrePos_ = (revPrePos_ + 1) % revPre_.size();
					const double feed = (double)revPre_[rd] * 0.015;
					double out[2] = {0.0, 0.0};
					for (int side = 0; side < 2; side++) {
						RevSide &rs = rev_[side];
						double o = 0.0;
						for (int i = 0; i < 8; i++) {
							Comb &cb = rs.comb[(size_t)i];
							const double y = cb.buf[cb.pos];
							cb.store = y * (1.0 - revDampNow_) + cb.store * revDampNow_;
							if (std::fabs(cb.store) < 1e-25)
								cb.store = 0.0; /* no denormals in the tail */
							cb.buf[cb.pos] = (float)(feed + cb.store * cb.fb);
							cb.pos = (cb.pos + 1) % cb.buf.size();
							o += y;
						}
						for (int i = 0; i < 4; i++) {
							Comb &ap = rs.ap[(size_t)i];
							const double b = ap.buf[ap.pos];
							ap.buf[ap.pos] = (float)(o + b * 0.5);
							ap.pos = (ap.pos + 1) % ap.buf.size();
							o = b - o;
						}
						out[side] = o;
					}
					const double w1 = revWidth_ / 2.0 + 0.5, w2 = (1.0 - revWidth_) / 2.0;
					const double wl = (out[0] * w1 + out[1] * w2) * 3.0, wr = (out[1] * w1 + out[0] * w2) * 3.0;
					const double mix = revWet_ * revMix_;
					if (channels >= 2) {
						x[0] = x[0] * (1.0 - mix) + wl * mix;
						x[1] = x[1] * (1.0 - mix) + wr * mix;
						for (size_t c = 2; c < channels; c++)
							x[c] *= 1.0 - mix;
					} else {
						x[0] = x[0] * (1.0 - mix) + 0.5 * (wl + wr) * mix;
					}
				}

				/* limiter: look-ahead L samples, gain = moving average (L) of the windowed minimum
				 * (L + 1) of the needed gains -> never above the ceiling at the delayed sample */
				/* the delay line must be full before the limiter fades in */
				limWet_ = Step(limWet_, counter_ > (int64_t)L_ ? limTarget_ : 0.0, switchStep_);
				{
					double need = 1.0;
					for (size_t c = 0; c < channels; c++) {
						const double x0 = x[c], x1 = hist_[c][0], x2 = hist_[c][1];
						double pk = std::fabs(x0);
						/* inter-sample estimate between x1 and x0: parabola through x2, x1, x0 */
						for (double u : {0.25, 0.5, 0.75}) {
							const double tt = u; /* 0 at x1, 1 at x0 */
							const double val = x1 + tt * 0.5 * (x0 - x2) + tt * tt * 0.5 * (x0 - 2.0 * x1 + x2);
							pk = std::max(pk, std::fabs(val));
						}
						hist_[c][1] = x1;
						hist_[c][0] = x0;
						if (pk > ceilLin_)
							need = std::min(need, ceilLin_ / pk);
						delay_[c][dpos_] = (float)x0;
					}
					/* sliding minimum over the last L + 1 needed gains */
					const int64_t idx = counter_++;
					while (qCount_ > 0 && qv_[(qHead_ + qCount_ - 1) % qCap_] >= need)
						qCount_--;
					qi_[(qHead_ + qCount_) % qCap_] = idx;
					qv_[(qHead_ + qCount_) % qCap_] = need;
					qCount_++;
					while (qi_[qHead_] < idx - (int64_t)L_) {
						qHead_ = (qHead_ + 1) % qCap_;
						qCount_--;
					}
					const double hraw = qv_[qHead_];
					hPrev_ = hraw < hPrev_ ? hraw : hraw + (hPrev_ - hraw) * limRel_;
					hSum_ += hPrev_ - hBuf_[hPos_];
					hBuf_[hPos_] = hPrev_;
					hPos_ = (hPos_ + 1) % L_;
					const double gl = std::min(1.0, hSum_ / (double)L_);
					const size_t rd = (dpos_ + dCap_ - L_) % dCap_;
					dpos_ = (dpos_ + 1) % dCap_;
					if (limWet_ > 0.0) {
						for (size_t c = 0; c < channels; c++) {
							double y = (double)delay_[c][rd] * gl;
							y = std::clamp(y, -ceilLin_, ceilLin_);
							x[c] = x[c] + limWet_ * (y - x[c]);
						}
						minLim = std::min(minLim, (float)gl);
					}
				}
				for (size_t c = 0; c < channels; c++)
					data[c][k] = (float)x[c];
			}
			for (BandState &b : bands_)
				for (int s = 0; s < b.n; s++)
					for (size_t c = 0; c < channels; c++)
						for (double &z : b.z[s][c])
							if (std::fabs(z) < 1e-30)
								z = 0.0;
			hSum_ = 0.0; /* exact again (no drift of the running sum) */
			for (size_t i = 0; i < L_; i++)
				hSum_ += hBuf_[i];
		}
		if (meters_) {
			auto db = [](float g) { return g >= 1.0f ? 0.0f : (float)(20.0 * std::log10(std::max(1e-6f, g))); };
			sh_->grGate.store(db(minGate), std::memory_order_relaxed);
			sh_->grComp.store(db(minComp), std::memory_order_relaxed);
			sh_->grLim.store(db(minLim), std::memory_order_relaxed);
		}
		if (analyse)
			Analyse(nullptr, channels, frames, data, frames);
	}

private:
	struct BandState {
		int n = 0;           // sections in use (0 = idle)
		Band active;         // type / slope being run
		double f = 1000, g = 0, q = 0.707; // smoothed
		double usedF = -1, usedG = 0, usedQ = 0;
		double wet = 0.0, target = 0.0;
		Biquad c[4];
		double z[4][kMaxChannels][2] = {};
	};

	static double Step(double v, double target, double step)
	{
		return v < target ? std::min(target, v + step) : v > target ? std::max(target, v - step) : v;
	}

	bool AnyBandWet() const
	{
		for (const BandState &b : bands_)
			if (b.n > 0)
				return true;
		return false;
	}

	void ResetAll()
	{
		for (BandState &b : bands_)
			b = BandState();
		ResetDynamics();
	}

	void ResetDynamics()
	{
		gateGain_ = 1.0;
		holdLeft_ = 0;
		compEnv_ = 0.0;
		compGr_ = 0.0;
		std::memset(hist_, 0, sizeof(hist_));
		L_ = 0; /* rebuilt by UpdateBlock */
	}

	/* Freeverb's tunings (44.1 kHz), scaled by the room (0.55..1.45) and the rate; the right side 23 samples longer */
	void BuildReverb(double room, double rate)
	{
		const int *combs = kRevCombs, *aps = kRevAps;
		const double k = rate / 44100.0, sz = 0.55 + 0.9 * room;
		for (int side = 0; side < 2; side++) {
			RevSide &rs = rev_[side];
			const int spread = side ? 23 : 0;
			for (int i = 0; i < 8; i++) {
				rs.comb[(size_t)i].buf.assign(std::max<size_t>(8, (size_t)std::lround((combs[i] + spread) * k * sz)), 0.0f);
				rs.comb[(size_t)i].pos = 0;
				rs.comb[(size_t)i].store = 0.0;
			}
			for (int i = 0; i < 4; i++) {
				rs.ap[(size_t)i].buf.assign(std::max<size_t>(4, (size_t)std::lround((aps[i] + spread) * k)), 0.0f);
				rs.ap[(size_t)i].pos = 0;
			}
		}
		revPre_.assign((size_t)(0.21 * rate) + 2, 0.0f);
		revPrePos_ = 0;
		revRoomBuilt_ = room;
		revRateBuilt_ = rate;
	}

	void BuildLimiter(size_t L)
	{
		L_ = std::max<size_t>(1, L);
		dCap_ = L_ + 1;
		for (auto &d : delay_)
			d.assign(dCap_, 0.0f);
		dpos_ = 0;
		hBuf_.assign(L_, 1.0);
		hPos_ = 0;
		hSum_ = (double)L_;
		hPrev_ = 1.0;
		qCap_ = L_ + 3;
		qi_.assign(qCap_, 0);
		qv_.assign(qCap_, 1.0);
		qHead_ = qCount_ = 0;
		counter_ = 0;
	}

	void UpdateBlock(size_t n)
	{
		const double rate = rate_;
		const double a = 1.0 - std::exp(-(double)n / (kSmoothSec * rate));
		switchStep_ = 1.0 / (kSwitchSec * rate);
		const bool fxOn = !p_.bypass;

		trimFrom_ = trimNow_;
		trimNow_ = std::fabs(p_.trim - trimNow_) < 1e-6 ? p_.trim : trimNow_ + (p_.trim - trimNow_) * a;

		const double outWant = fxOn && p_.eqOn ? DbToLin(p_.eqOutput) : 1.0;
		eqOutFrom_ = eqOutNow_;
		eqOutNow_ = std::fabs(outWant - eqOutNow_) < 1e-6 ? outWant : eqOutNow_ + (outWant - eqOutNow_) * a;

		gateTarget_ = fxOn && p_.gateOn ? 1.0 : 0.0;
		gateThr_ = DbToLin(p_.gateThreshold);
		gateRangeLin_ = p_.gateRange <= -89.9 ? 0.0 : DbToLin(p_.gateRange);
		gateAtt_ = TimeCoef(p_.gateAttack, rate);
		gateRel_ = TimeCoef(p_.gateRelease, rate);
		holdSamples_ = (int64_t)(p_.gateHold * 0.001 * rate);

		for (int i = 0; i < kMaxBands; i++) {
			BandState &b = bands_[(size_t)i];
			const Band &want = p_.band[(size_t)i];
			const bool on = fxOn && p_.eqOn && i < p_.bands && want.on;
			const bool sameKind = b.n > 0 && b.active.type == want.type &&
					      ((want.type != BandType::LowCut && want.type != BandType::HighCut) || b.active.slope == want.slope);
			if (b.n > 0 && !sameKind)
				b.target = 0.0; /* fade out, then the new kind fades in */
			else
				b.target = on ? 1.0 : 0.0;
			if (b.n > 0 && b.wet == 0.0 && b.target == 0.0) {
				b.n = 0;
				b.usedF = -1;
			}
			if (b.n == 0) {
				if (!on)
					continue;
				b.active = want;
				b.f = want.freq;
				b.g = want.gain;
				b.q = want.q;
				std::memset(b.z, 0, sizeof(b.z));
				b.wet = 0.0;
				b.target = 1.0;
				b.n = -1; /* designed below */
			} else if (sameKind) {
				b.f = std::exp(std::log(b.f) + (std::log(want.freq) - std::log(b.f)) * a);
				b.g = b.g + (want.gain - b.g) * a;
				b.q = std::exp(std::log(b.q) + (std::log(want.q) - std::log(b.q)) * a);
			}
			if (b.n < 0 || std::fabs(b.f - b.usedF) > 1e-6 * b.f || std::fabs(b.g - b.usedG) > 1e-7 ||
			    std::fabs(b.q - b.usedQ) > 1e-7) {
				Band d = b.active;
				d.freq = b.f;
				d.gain = b.g;
				d.q = b.q;
				b.n = DesignBand(d, rate, b.c);
				b.usedF = b.f;
				b.usedG = b.g;
				b.usedQ = b.q;
			}
		}

		route_ = p_.Routing();
		/* the reverb: a new room size or sample rate rebuilds its lines (faded out, rebuilt, faded in) */
		const double roomWant = p_.revRoom;
		if (rev_[0].comb.empty() || std::fabs(roomWant - revRoomBuilt_) > 0.02 || revRateBuilt_ != rate) {
			if (revWet_ == 0.0 || rev_[0].comb.empty())
				BuildReverb(roomWant, rate);
			else
				revTarget_ = 0.0;
		}
		if (!rev_[0].comb.empty() && std::fabs(roomWant - revRoomBuilt_) <= 0.02 && revRateBuilt_ == rate)
			revTarget_ = fxOn && p_.revOn ? 1.0 : 0.0;
		revMix_ = revMix_ + ((p_.revSolo ? 1.0 : p_.revMix) - revMix_) * a;
		revWidth_ = revWidth_ + (p_.revWidth - revWidth_) * a;
		revDampNow_ = revDampNow_ + (p_.revDamp * 0.4 - revDampNow_) * a;
		revPreLen_ = std::min(revPre_.size() - 1, (size_t)std::lround(p_.revPreDelay * 0.001 * rate));
		for (RevSide &rs : rev_)
			for (Comb &cb : rs.comb)
				cb.fb = ReverbFeedback((double)cb.buf.size() / rate, p_.revDecay);

		compTarget_ = fxOn && p_.compOn ? 1.0 : 0.0;
		compAtt_ = TimeCoef(p_.compAttack, rate);
		compRel_ = TimeCoef(p_.compRelease, rate);
		compDet_ = TimeCoef(std::max(5.0, p_.compRelease * 0.5), rate);
		makeupNow_ = makeupNow_ + (p_.compMakeup - makeupNow_) * a;

		const size_t wantL = (size_t)std::lround(p_.limLookahead * 0.001 * rate);
		if (L_ == 0) {
			BuildLimiter(wantL);
		} else if (wantL != L_) {
			limTarget_ = 0.0; /* a new look-ahead: fade the limiter out, rebuild, fade in */
			if (limWet_ == 0.0)
				BuildLimiter(wantL);
		}
		if (wantL == L_)
			limTarget_ = fxOn && p_.limOn ? 1.0 : 0.0;
		/* the ceiling moves smoothly too (the look-ahead keeps the output under the moving ceiling) */
		ceilLin_ = ceilInit_ ? ceilLin_ + (DbToLin(p_.limCeiling) - ceilLin_) * a : DbToLin(p_.limCeiling);
		ceilInit_ = true;
		limRel_ = TimeCoef(p_.limRelease, rate);
	}

	void Analyse(float *const *in, size_t channels, size_t frames, float *const *out, size_t)
	{
		std::unique_lock<std::mutex> lock(sh_->specM, std::try_to_lock);
		if (!lock.owns_lock())
			return;
		const size_t ch = std::min<size_t>(channels, 2);
		for (size_t i = 0; i < frames; i++) {
			double o = 0.0, p = 0.0;
			for (size_t c = 0; c < ch; c++)
				o += out[c][i];
			if (in)
				for (size_t c = 0; c < ch; c++)
					p += in[c][i];
			sh_->post[sh_->w] = (float)(o / (double)ch);
			sh_->pre[sh_->w] = in ? (float)(p / (double)ch) : (i < preBuf_.size() ? preBuf_[i] : 0.0f);
			sh_->w = (sh_->w + 1) % kRing;
		}
		sh_->filled = std::min(kRing, sh_->filled + frames);
	}

	std::shared_ptr<Shared> sh_;
	bool meters_;
	uint32_t seen_ = 0;
	Params p_;
	double rate_ = 0.0;
	bool stale_ = true;
	double switchStep_ = 0.002;
	double trimNow_ = 1.0, trimFrom_ = 1.0;
	/* gate */
	double gateWet_ = 0, gateTarget_ = 0, gateGain_ = 1, gateThr_ = 0, gateRangeLin_ = 0, gateAtt_ = 0, gateRel_ = 0;
	int64_t holdLeft_ = 0, holdSamples_ = 0;
	/* EQ */
	std::array<BandState, kMaxBands> bands_{};
	double eqOutNow_ = 1.0, eqOutFrom_ = 1.0;
	/* compressor */
	double compWet_ = 0, compTarget_ = 0, compEnv_ = 0, compGr_ = 0, compAtt_ = 0, compRel_ = 0, compDet_ = 0, makeupNow_ = 0;
	/* channels */
	bool route_ = false;
	/* reverb */
	struct Comb {
		std::vector<float> buf;
		size_t pos = 0;
		double store = 0.0, fb = 0.0;
	};
	struct RevSide {
		std::array<Comb, 8> comb;
		std::array<Comb, 4> ap;
	};
	RevSide rev_[2];
	std::vector<float> revPre_;
	size_t revPrePos_ = 0, revPreLen_ = 0;
	double revWet_ = 0, revTarget_ = 0, revMix_ = 0.25, revWidth_ = 1.0, revDampNow_ = 0.16;
	double revRoomBuilt_ = -1.0, revRateBuilt_ = 0.0;
	/* limiter */
	double limWet_ = 0, limTarget_ = 0, ceilLin_ = 1, limRel_ = 0;
	bool ceilInit_ = false;
	size_t L_ = 0, dCap_ = 1, dpos_ = 0;
	std::array<std::vector<float>, kMaxChannels> delay_;
	double hist_[kMaxChannels][2] = {};
	std::vector<double> hBuf_;
	size_t hPos_ = 0;
	double hSum_ = 0, hPrev_ = 1;
	std::vector<int64_t> qi_;
	std::vector<double> qv_;
	size_t qCap_ = 1, qHead_ = 0, qCount_ = 0;
	int64_t counter_ = 0;
	std::vector<float> preBuf_;
};

void Chain::ProcessorDeleter::operator()(Processor *p) const
{
	delete p;
}

Chain::Chain() : shared_(std::make_shared<Shared>()), main_(new Processor(shared_, true)) {}

Chain::~Chain() = default;

Params Chain::Get() const
{
	std::lock_guard<std::mutex> lock(shared_->m);
	return shared_->p;
}

bool Chain::TryGet(Params &out) const
{
	std::unique_lock<std::mutex> lock(shared_->m, std::try_to_lock);
	if (!lock.owns_lock())
		return false;
	out = shared_->p;
	return true;
}

void Chain::Set(const Params &p)
{
	Params c = p;
	c.Clamp();
	std::lock_guard<std::mutex> lock(shared_->m);
	c.trim = shared_->p.trim; /* the gain has its own setter (the input's trim, the bus gain) */
	shared_->p = c;
	shared_->version.fetch_add(1, std::memory_order_release);
}

void Chain::SetTrim(double lin)
{
	std::lock_guard<std::mutex> lock(shared_->m);
	shared_->p.trim = std::clamp(lin, 0.0, kGainMaxLin);
	shared_->version.fetch_add(1, std::memory_order_release);
}

double Chain::Trim() const
{
	std::lock_guard<std::mutex> lock(shared_->m);
	return shared_->p.trim;
}

bool Chain::Active() const
{
	std::lock_guard<std::mutex> lock(shared_->m);
	return shared_->p.AnyEffect();
}

void Chain::Reduction(float &gate, float &comp, float &lim) const
{
	gate = shared_->grGate.load(std::memory_order_relaxed);
	comp = shared_->grComp.load(std::memory_order_relaxed);
	lim = shared_->grLim.load(std::memory_order_relaxed);
}

void Chain::SetAnalyser(bool on)
{
	shared_->analyser = on;
	analyser_ = on;
}

bool Chain::Spectrum(std::vector<float> &pre, std::vector<float> &post, size_t n)
{
	std::lock_guard<std::mutex> lock(shared_->specM);
	if (shared_->filled < n || n > kRing)
		return false;
	pre.resize(n);
	post.resize(n);
	const size_t start = (shared_->w + kRing - n) % kRing;
	for (size_t i = 0; i < n; i++) {
		pre[i] = shared_->pre[(start + i) % kRing];
		post[i] = shared_->post[(start + i) % kRing];
	}
	return true;
}

void Chain::Process(float *const *data, size_t channels, size_t frames, double sampleRate, bool pre)
{
	main_->Run(data, channels, frames, sampleRate, pre);
}

Chain::ProcessorPtr Chain::NewProcessor()
{
	return ProcessorPtr(new Processor(shared_, false));
}

void Chain::Run(Processor &p, float *const *data, size_t channels, size_t frames, double sampleRate)
{
	p.Run(data, channels, frames, sampleRate, false);
}

/* ---- inputs: the registry and the libobs filter ---- */

namespace {

std::mutex g_regMutex;
std::map<obs_source_t *, std::shared_ptr<Chain>> g_chains;
const char *kFilterName = "MyOBS sound processing";

void InputDestroyed(void *, calldata_t *cd)
{
	obs_source_t *s = static_cast<obs_source_t *>(calldata_ptr(cd, "source"));
	std::shared_ptr<Chain> keep; /* released outside the lock */
	std::lock_guard<std::mutex> lock(g_regMutex);
	auto it = g_chains.find(s);
	if (it != g_chains.end()) {
		keep = std::move(it->second);
		g_chains.erase(it);
	}
	aec::ForgetInput(s);
}

struct FilterData {
	std::shared_ptr<Chain> chain;
	obs_source_t *self = nullptr;
	std::shared_ptr<aec::Canceller> aec; /* echo cancellation (aec.hpp): after the channels and the gain */
	double trimNow = 1.0;                /* the gain of the first stage (PreStage) */
	Params pre;                          /* its parameters (the audio thread's copy) */
};

} // namespace

std::shared_ptr<Chain> InputChain(obs_source_t *input)
{
	if (!input)
		return nullptr;
	std::lock_guard<std::mutex> lock(g_regMutex);
	auto it = g_chains.find(input);
	if (it != g_chains.end())
		return it->second;
	auto c = std::make_shared<Chain>();
	g_chains[input] = c;
	signal_handler_connect(obs_source_get_signal_handler(input), "destroy", InputDestroyed, nullptr);
	return c;
}

std::shared_ptr<Chain> FindInputChain(obs_source_t *input)
{
	std::lock_guard<std::mutex> lock(g_regMutex);
	auto it = g_chains.find(input);
	return it != g_chains.end() ? it->second : nullptr;
}

void RegisterFxFilter()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = "myobs_input_fx";
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_AUDIO | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS sound processing"; };
	info.create = [](obs_data_t *settings, obs_source_t *self) -> void * {
		auto *input = reinterpret_cast<obs_source_t *>((uintptr_t)obs_data_get_int(settings, "input"));
		return new FilterData{FindInputChain(input), self, aec::ForInput(input)};
	};
	info.destroy = [](void *data) { delete static_cast<FilterData *>(data); };
	info.filter_audio = [](void *data, obs_audio_data *audio) -> obs_audio_data * {
		auto *f = static_cast<FilterData *>(data);
		if (!f->chain || !audio || !audio->frames)
			return audio;
		audio_t *out = obs_get_audio();
		const size_t ch = out ? audio_output_get_channels(out) : 2;
		const double rate = out ? (double)audio_output_get_sample_rate(out) : 48000.0;
		float *planes[kMaxChannels] = {};
		size_t n = 0;
		for (; n < std::min<size_t>(ch, kMaxChannels) && audio->data[n]; n++)
			planes[n] = reinterpret_cast<float *>(audio->data[n]);
		/* the order, as the sound window shows it: channels -> gain -> echo cancellation -> gate -> EQ -> ... */
		f->chain->TryGet(f->pre);
		PreStage(f->pre, planes, n, audio->frames, f->trimNow);
		if (f->aec)
			f->aec->Process(planes, n, audio->frames, rate);
		f->chain->Process(planes, n, audio->frames, rate, true);
		return audio;
	};
	obs_register_source(&info);
	/* the same on an input with a picture: a video filter that passes the picture through untouched
	 * (obs_source_skip_video_filter: an async parent drawn the way libobs draws it), so it never
	 * changes how the input and its other filters (layers, opacity, colour) render */
	info.id = "myobs_input_fx_av";
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_CAP_DISABLED;
	info.video_render = [](void *data, gs_effect_t *) { obs_source_skip_video_filter(static_cast<FilterData *>(data)->self); };
	obs_register_source(&info);
}

void AttachInputFilter(obs_source_t *input)
{
	if (!input)
		return;
	RegisterFxFilter();
	InputChain(input);
	if (obs_source_t *have = obs_source_get_filter_by_name(input, kFilterName)) {
		obs_source_release(have);
		return;
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "input", (long long)(uintptr_t)input);
	const bool video = (obs_source_get_output_flags(input) & OBS_SOURCE_VIDEO) != 0;
	obs_source_t *f = obs_source_create_private(video ? "myobs_input_fx_av" : "myobs_input_fx", kFilterName, s);
	obs_data_release(s);
	if (f) {
		obs_source_filter_add(input, f);
		obs_source_release(f);
	}
}

} // namespace myobs::fx
