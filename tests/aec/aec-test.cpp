// Echo cancellation (core/aec.hpp) without the engine: a synthetic far end (speech-like noise bursts) goes to
// the reference the way the router sends it (1024-sample ticks, a little ahead of the microphone); the
// microphone gets the same far end 40 ms later and 0 / 10 / 20 dB quieter (the room), in 480-sample packets
// (WASAPI), plus a near-end tone from 6 s on (double talk; measured from 12 s). After convergence the far end in the output must be >= 15 dB down, the near-end tone
// within 3 dB, the canceller must report a delay near 40 ms, and switched off it must pass the sound on bit
// for bit.
#include "aec.hpp"

#include <algorithm>
#include <chrono>
#include <complex>
#include <cmath>
#include <cstdio>
#include <random>
#include <thread>
#include <vector>

namespace {

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
int g_fail = 0;

void Check(bool ok, const char *what)
{
	std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
		g_fail++;
}

/* speech-like far end: noise shaped to a voice spectrum (two resonances over a low-pass), in bursts of
 * 0.2..0.9 s with pauses of 0.1..0.4 s, syllable-rate amplitude modulation; stereo (slightly different) */
std::vector<float> FarEnd(size_t n, unsigned seed, std::vector<float> &right)
{
	std::mt19937 rng(seed);
	std::normal_distribution<double> g(0.0, 1.0);
	std::uniform_real_distribution<double> u(0.0, 1.0);
	std::vector<float> l(n, 0.0f);
	right.assign(n, 0.0f);
	double lp = 0, r1a = 0, r1b = 0, r2a = 0, r2b = 0;
	auto reson = [](double f, double bw, double &a1, double &a2) {
		const double r = std::exp(-kPi * bw / kRate), w = 2.0 * kPi * f / kRate;
		a1 = 2.0 * r * std::cos(w);
		a2 = -r * r;
	};
	double A1, A2, B1, B2;
	reson(500.0, 300.0, A1, A2);
	reson(1800.0, 500.0, B1, B2);
	size_t i = 0;
	double phase = 0.0;
	while (i < n) {
		const size_t on = (size_t)((0.2 + 0.7 * u(rng)) * kRate), off = (size_t)((0.1 + 0.3 * u(rng)) * kRate);
		const double syl = 3.0 + 3.0 * u(rng);
		for (size_t k = 0; k < on && i < n; k++, i++) {
			const double x = g(rng);
			lp = 0.6 * lp + 0.4 * x;
			const double y1 = lp + A1 * r1a + A2 * r1b;
			r1b = r1a;
			r1a = y1;
			const double y2 = x * 0.3 + B1 * r2a + B2 * r2b;
			r2b = r2a;
			r2a = y2;
			phase += 2.0 * kPi * syl / kRate;
			const double env = 0.55 + 0.45 * std::sin(phase);
			const double s = (0.004 * y1 + 0.006 * y2) * env; /* about -20 dBFS RMS: a voice at a normal level */
			l[i] = (float)s;
			right[i] = (float)(s * 0.8 + 0.002 * g(rng));
		}
		i += off;
	}
	return l;
}

double Energy(const std::vector<float> &x, size_t from, size_t to)
{
	double e = 0.0;
	for (size_t i = from; i < to && i < x.size(); i++)
		e += (double)x[i] * x[i];
	return e;
}

/* amplitude of a tone of frequency f (least squares over [from, to)) */
double ToneAmp(const std::vector<float> &x, double f, size_t from, size_t to)
{
	double c = 0, s = 0;
	for (size_t i = from; i < to; i++) {
		const double w = 2.0 * kPi * f * (double)i / kRate;
		c += x[i] * std::cos(w);
		s += x[i] * std::sin(w);
	}
	const double n = (double)(to - from);
	return 2.0 * std::sqrt(c * c + s * s) / n;
}

/* energy of x outside lo..hi Hz (the tone and the sidebands its level changes make), Hann-windowed FFT blocks */
double EnergyOutside(const std::vector<float> &x, size_t from, size_t to, double lo, double hi)
{
	const size_t N = 4096;
	double e = 0.0;
	std::vector<std::complex<double>> a(N);
	for (size_t b = from; b + N <= to; b += N / 2) {
		for (size_t i = 0; i < N; i++)
			a[i] = x[b + i] * (0.5 - 0.5 * std::cos(2.0 * kPi * (double)i / (double)N));
		for (size_t i = 1, j = 0; i < N; i++) { /* radix-2 FFT */
			size_t bit = N >> 1;
			for (; j & bit; bit >>= 1)
				j ^= bit;
			j ^= bit;
			if (i < j)
				std::swap(a[i], a[j]);
		}
		for (size_t len = 2; len <= N; len <<= 1) {
			const std::complex<double> wl = std::polar(1.0, -2.0 * kPi / (double)len);
			for (size_t i = 0; i < N; i += len) {
				std::complex<double> w(1.0, 0.0);
				for (size_t k = 0; k < len / 2; k++) {
					const std::complex<double> u = a[i + k], v = a[i + k + len / 2] * w;
					a[i + k] = u + v;
					a[i + k + len / 2] = u - v;
					w *= wl;
				}
			}
		}
		for (size_t k = 1; k < N / 2; k++) {
			const double f = (double)k * kRate / (double)N;
			if (f < lo || f > hi)
				e += std::norm(a[k]);
		}
	}
	return e;
}

struct Run {
	std::vector<float> micL, micR, outL, outR;
	int delayMs = -1;
	double erle = -1.0, reduction = 0.0;
};

/* the canceller on `ref` key fed like the router (ticks of 1024 ahead) and the mic like a device (480s) */
Run Simulate(const std::vector<float> &farL, const std::vector<float> &farR, double echoGain, size_t echoDelay, double toneAmp,
	     double toneHz, bool on, const char *key, myobs::aec::Strength strength = myobs::aec::Strength::Normal)
{
	auto c = std::make_shared<myobs::aec::Canceller>();
	myobs::aec::Settings s;
	s.on = on;
	s.ref = key;
	s.strength = strength;
	c->Set(s);
	const size_t n = farL.size();
	Run r;
	r.micL.assign(n, 0.0f);
	r.micR.assign(n, 0.0f);
	for (size_t i = 0; i < n; i++) {
		/* the studio starts talking at 6 s (the guest talked alone before: the canceller has learned the room) */
		const double t = (double)i / kRate, gate = std::clamp((t - 6.0) / 0.01, 0.0, 1.0);
		const double tone = gate * toneAmp * std::sin(2.0 * kPi * toneHz * (double)i / kRate);
		const float el = i >= echoDelay ? (float)(farL[i - echoDelay] * echoGain) : 0.0f;
		const float er = i >= echoDelay ? (float)(farR[i - echoDelay] * echoGain * 0.9) : 0.0f;
		r.micL[i] = el + (float)tone;
		r.micR[i] = er + (float)(tone * 0.9);
	}
	r.outL = r.micL;
	r.outR = r.micR;
	constexpr size_t kTick = 1024, kPacket = 480;
	size_t refPos = 0;
	for (size_t pos = 0; pos + kPacket <= n; pos += kPacket) {
		/* the router is a tick ahead of the microphone (it renders what plays later) */
		while (refPos < pos + kPacket + kTick && refPos + kTick <= n) {
			myobs::aec::FeedRef(key, &farL[refPos], &farR[refPos], kTick, kRate);
			refPos += kTick;
		}
		float *planes[2] = {&r.outL[pos], &r.outR[pos]};
		c->Process(planes, 2, kPacket, kRate);
	}
	const myobs::aec::Stats st = c->GetStats();
	r.delayMs = st.delayMs;
	r.erle = st.erleDb;
	r.reduction = st.reductionDb;
	std::printf("     stats: running %d, ref %.1f dBFS, mic %.1f, out %.1f, reduction %.1f dB, ERLE %.1f dB, ERL %.1f dB, delay %d ms, echo %d, frames %llu\n",
		    (int)st.running, st.refDb, st.micDb, st.outDb, st.reductionDb, st.erleDb, st.erlDb, st.delayMs, (int)st.echo,
		    (unsigned long long)st.frames);
	return r;
}

} // namespace

int main()
{
	std::printf("echo cancellation: %s\n", myobs::aec::Available() ? myobs::aec::LibraryName() : "NOT AVAILABLE (built without webrtc-audio-processing)");
	Check(myobs::aec::Available(), "the program is built with webrtc-audio-processing (AEC3)");
	std::printf("strength setting: %s\n", myobs::aec::StrengthAvailable() ? "yes (EchoCanceller3Config)" : "no");

	const size_t n = (size_t)(24.0 * kRate);
	std::vector<float> farR;
	const std::vector<float> farL = FarEnd(n, 7, farR);
	const size_t delay = (size_t)(0.040 * kRate);
	const size_t from = (size_t)(12.0 * kRate), to = n - (size_t)(0.1 * kRate); /* after convergence */
	const std::string ref = myobs::aec::BusRef(2);
	using myobs::aec::Strength;

	/* 1. switched off: the sound passes bit for bit, nobody listens to the reference */
	{
		Run r = Simulate(farL, farR, 0.3, delay, 0.1, 1000.0, false, ref.c_str());
		Check(r.outL == r.micL && r.outR == r.micR, "off: the microphone passes unchanged");
		Check(!myobs::aec::AnyRefWanted(), "off: the router is not asked for a reference");
	}
	if (!myobs::aec::Available())
		return 1;

	/* 2. near-end tone alone (reference silent): untouched by the canceller */
	std::vector<float> silentL(n, 0.0f), silentR(n, 0.0f);
	Run toneOnly = Simulate(silentL, silentR, 0.3, delay, 0.1, 1000.0, true, ref.c_str());
	const double toneRef = ToneAmp(toneOnly.micL, 1000.0, from, to);
	{
		const double db = 20.0 * std::log10(ToneAmp(toneOnly.outL, 1000.0, from, to) / toneRef);
		std::printf("     tone alone: %.2f dB\n", db);
		Check(std::fabs(db) <= 3.0, "near-end tone alone stays within 3 dB");
	}

	/* 3. the echo (the far end at about -20 dBFS RMS, 40 ms later, attenuated by the room: 20 dB = a speaker
	 * a few metres away, 10 dB = a loud speaker right at the microphone; 0 dB = the echo as loud as the far
	 * end) with and without the near-end tone (-20 dBFS), for
	 * each strength. Checked: Normal at 20 dB - echo down >= 15 dB, the tone within 3 dB while the far end
	 * plays; every case - echo down >= 15 dB. */
	struct Case {
		Strength st;
		const char *name;
		double erl;
	};
	const Case cases[] = {{Strength::Normal, "normal", 20.0}, {Strength::Normal, "normal", 10.0}, {Strength::Normal, "normal", 0.0},
			      {Strength::Soft, "soft", 20.0},     {Strength::Soft, "soft", 10.0},     {Strength::Soft, "soft", 0.0},
			      {Strength::High, "high", 20.0},     {Strength::High, "high", 10.0},     {Strength::High, "high", 0.0}};
	for (const Case &k : cases) {
		if (k.st != Strength::Normal && !myobs::aec::StrengthAvailable())
			continue;
		const double g = std::pow(10.0, -k.erl / 20.0);
		std::printf("---- strength %s, room attenuation %.0f dB\n", k.name, k.erl);
		Run echoOnly = Simulate(farL, farR, g, delay, 0.0, 1000.0, true, ref.c_str(), k.st);
		const double in = Energy(echoOnly.micL, from, to) + Energy(echoOnly.micR, from, to);
		const double out = Energy(echoOnly.outL, from, to) + Energy(echoOnly.outR, from, to);
		const double drop = 10.0 * std::log10(in / std::max(out, 1e-20));
		std::printf("     echo alone: down %.1f dB\n", drop);
		char what[160];
		std::snprintf(what, sizeof(what), "%s, %.0f dB room: far end (echo) down by at least 15 dB after convergence", k.name, k.erl);
		Check(drop >= 15.0, what);
		if (k.st == Strength::Normal && k.erl == 20.0) {
			std::snprintf(what, sizeof(what), "%s: the delay estimate is near the echo path (40 ms + the router's lead)", k.name);
			Check(echoOnly.delayMs >= 20 && echoOnly.delayMs <= 120, what);
		}
		Run both = Simulate(farL, farR, g, delay, 0.1, 1000.0, true, ref.c_str(), k.st);
		const double tdb = 20.0 * std::log10(ToneAmp(both.outL, 1000.0, from, to) / toneRef);
		/* the echo left while both talk: the spectrum away from the tone (600..1400 Hz left out) */
		const double dt = 10.0 * std::log10(EnergyOutside(echoOnly.micL, from, to, 600.0, 1400.0) /
						    std::max(EnergyOutside(both.outL, from, to, 600.0, 1400.0), 1e-20));
		std::printf("     double talk: tone %.2f dB, echo down %.1f dB\n", tdb, dt);
		if (k.st == Strength::Normal && k.erl == 20.0) {
			Check(std::fabs(tdb) <= 3.0, "normal, 20 dB room: near-end tone within 3 dB while the far end plays");
			Check(dt >= 10.0, "normal, 20 dB room: far end still well down during double talk (>= 10 dB, away from the tone)");
		}
	}

	/* 5. the strength «High» and a switch off while running: no crash, fades back to the plain microphone */
	{
		auto c = std::make_shared<myobs::aec::Canceller>();
		myobs::aec::Settings s;
		s.on = true;
		s.ref = myobs::aec::kHeadphonesRef;
		s.strength = myobs::aec::Strength::High;
		c->Set(s);
		std::vector<float> l(4800, 0.25f), r(4800, 0.25f);
		for (size_t p = 0; p + 480 <= l.size(); p += 480) {
			myobs::aec::FeedRef(myobs::aec::kHeadphonesRef, &farL[p], &farR[p], 480, kRate);
			float *pl[2] = {&l[p], &r[p]};
			c->Process(pl, 2, 480, kRate);
		}
		s.on = false;
		c->Set(s);
		std::vector<float> l2(4800, 0.25f), r2(4800, 0.25f);
		for (size_t p = 0; p + 480 <= l2.size(); p += 480) {
			float *pl[2] = {&l2[p], &r2[p]};
			c->Process(pl, 2, 480, kRate);
		}
		Check(l2.back() == 0.25f && r2.back() == 0.25f, "switched off while running: back to the plain microphone");
		Check(!c->GetStats().running, "switched off: stopped");
	}
	std::printf("%s\n", g_fail ? "AEC TEST FAILED" : "AEC TEST PASSED");
	return g_fail ? 1 : 0;
}
