#include "aec.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>

#ifdef MYOBS_HAVE_WEBRTC_APM
#if __has_include(<api/audio/audio_processing.h>)
#include <api/audio/audio_processing.h>
#else
#include <modules/audio_processing/include/audio_processing.h>
#endif
/* AEC3 itself with our own config (the strength): the library installs the config but not its factory;
 * EchoCanceller3 is reached from the library's sources (ci/build-webrtc-apm.ps1 adds them to the include path) */
#if __has_include(<modules/audio_processing/aec3/echo_canceller3.h>)
#ifndef WEBRTC_APM_DEBUG_DUMP
#define WEBRTC_APM_DEBUG_DUMP 0 /* as the library is built (its meson.build) */
#endif
#include <api/audio/echo_canceller3_config.h>
#include <api/audio/echo_control.h>
#include <modules/audio_processing/aec3/echo_canceller3.h>
#define MYOBS_APM_EC3_CONFIG 1
#endif
#endif

namespace myobs::aec {

namespace {

constexpr double kRingSec = 2.0;     // reference queued per canceller
constexpr size_t kMaxRefFrames = 50; // reference frames fed before one capture frame at most (after a stall)
constexpr size_t kStatFrames = 10;   // stats every 100 ms

double ToDb(double lin)
{
	return lin > 1e-6 ? 20.0 * std::log10(lin) : -120.0;
}

/* the reference of one canceller: a ring of planar stereo, written by the router, read by the capture thread */
struct RefFifo {
	std::mutex m;
	std::vector<float> ch[2];
	size_t rd = 0, count = 0;
	double rate = 0.0;

	void Push(const float *l, const float *r, size_t n, double sampleRate)
	{
		std::lock_guard<std::mutex> lock(m);
		if (sampleRate != rate) {
			rate = sampleRate;
			const size_t cap = (size_t)(kRingSec * sampleRate) + 1;
			ch[0].assign(cap, 0.0f);
			ch[1].assign(cap, 0.0f);
			rd = count = 0;
		}
		const size_t cap = ch[0].size();
		for (size_t i = 0; i < n; i++) {
			if (count == cap) { /* full (nobody reads): the oldest goes */
				rd = (rd + 1) % cap;
				count--;
			}
			const size_t w = (rd + count) % cap;
			ch[0][w] = l[i];
			ch[1][w] = r ? r[i] : l[i];
			count++;
		}
	}
	size_t Available()
	{
		std::lock_guard<std::mutex> lock(m);
		return count;
	}
	void Pop(float *l, float *r, size_t n)
	{
		std::lock_guard<std::mutex> lock(m);
		const size_t cap = ch[0].size();
		for (size_t i = 0; i < n; i++) {
			if (count == 0 || cap == 0) {
				l[i] = r[i] = 0.0f;
				continue;
			}
			l[i] = ch[0][rd];
			r[i] = ch[1][rd];
			rd = (rd + 1) % cap;
			count--;
		}
	}
	void Drop(size_t n)
	{
		std::lock_guard<std::mutex> lock(m);
		n = std::min(n, count);
		if (!ch[0].empty())
			rd = (rd + n) % ch[0].size();
		count -= n;
	}
};

std::mutex g_hubM;
std::map<std::string, std::vector<std::weak_ptr<RefFifo>>> g_subs;
std::atomic<int> g_subCount{0};

std::shared_ptr<RefFifo> Subscribe(const std::string &key)
{
	auto f = std::make_shared<RefFifo>();
	std::lock_guard<std::mutex> lock(g_hubM);
	g_subs[key].push_back(f);
	g_subCount++;
	return f;
}

void Unsubscribe(const std::string &key, const std::shared_ptr<RefFifo> &f)
{
	if (!f)
		return;
	std::lock_guard<std::mutex> lock(g_hubM);
	auto it = g_subs.find(key);
	if (it == g_subs.end())
		return;
	auto &v = it->second;
	for (size_t i = 0; i < v.size(); i++)
		if (v[i].lock() == f) {
			v.erase(v.begin() + (long)i);
			g_subCount--;
			break;
		}
	if (v.empty())
		g_subs.erase(it);
}

std::mutex g_regM;
std::map<const void *, std::shared_ptr<Canceller>> g_reg;

#ifdef MYOBS_HAVE_WEBRTC_APM
#ifdef MYOBS_APM_EC3_CONFIG
/* AEC3's suppressor: how much of the residual echo it takes out, against how transparent the studio voice
 * stays while both talk (MaskingThresholds: the echo-to-near-end ratio where a band starts / fully gets
 * suppressed - lower = more suppression; dominant near end: echo below enr_threshold x near end) */
webrtc::EchoCanceller3Config Ec3Config(Strength st)
{
	webrtc::EchoCanceller3Config ec;
	auto &n = ec.suppressor.normal_tuning, &ne = ec.suppressor.nearend_tuning;
	if (st == Strength::High) {
		n.mask_lf.enr_transparent = 0.2f;
		n.mask_lf.enr_suppress = 0.3f;
		n.mask_hf.enr_transparent = 0.04f;
		n.mask_hf.enr_suppress = 0.06f;
		ne.mask_lf.enr_transparent = 0.8f;
		ne.mask_lf.enr_suppress = 0.9f;
		ne.mask_hf.enr_transparent = 0.07f;
		ne.mask_hf.enr_suppress = 0.2f;
		ec.suppressor.dominant_nearend_detection.enr_threshold = 0.1f;
	} else if (st == Strength::Soft) {
		n.mask_lf.enr_transparent = 0.6f;
		n.mask_lf.enr_suppress = 0.8f;
		n.mask_hf.enr_transparent = 0.2f;
		n.mask_hf.enr_suppress = 0.35f;
		ne.mask_lf.enr_transparent = 1.6f;
		ne.mask_lf.enr_suppress = 1.8f;
		ne.mask_hf.enr_transparent = 0.35f;
		ne.mask_hf.enr_suppress = 0.6f;
		ec.suppressor.dominant_nearend_detection.enr_threshold = 0.5f;
	}
	return ec;
}

class Ec3Factory : public webrtc::EchoControlFactory {
public:
	explicit Ec3Factory(const webrtc::EchoCanceller3Config &c) : c_(c) {}
	std::unique_ptr<webrtc::EchoControl> Create(int rate, int renderCh, int captureCh) override
	{
		return std::make_unique<webrtc::EchoCanceller3>(c_, std::nullopt, rate, (size_t)renderCh, (size_t)captureCh);
	}

private:
	webrtc::EchoCanceller3Config c_;
};
#endif

auto MakeApm(Strength st)
{
	webrtc::AudioProcessingBuilder b;
#ifdef MYOBS_APM_EC3_CONFIG
	b.SetEchoControlFactory(std::make_unique<Ec3Factory>(Ec3Config(st)));
#else
	(void)st;
#endif
	auto apm = b.Create();
	webrtc::AudioProcessing::Config c;
	c.pipeline.multi_channel_render = true;
	c.pipeline.multi_channel_capture = true;
	c.echo_canceller.enabled = true;
	c.echo_canceller.mobile_mode = false;
	c.high_pass_filter.enabled = true; /* AEC3 is tuned with it */
	c.noise_suppression.enabled = false;
	c.gain_controller1.enabled = false;
	c.gain_controller2.enabled = false;
	if (apm)
		apm->ApplyConfig(c);
	return apm;
}
using ApmPtr = decltype(MakeApm(Strength::Normal));
#endif

} // namespace

bool Available()
{
#ifdef MYOBS_HAVE_WEBRTC_APM
	return true;
#else
	return false;
#endif
}

const char *LibraryName()
{
#ifdef MYOBS_HAVE_WEBRTC_APM
#ifdef MYOBS_APM_VERSION
	return "WebRTC AEC3 (webrtc-audio-processing " MYOBS_APM_VERSION ")";
#else
	return "WebRTC AEC3 (webrtc-audio-processing)";
#endif
#else
	return "";
#endif
}

bool StrengthAvailable()
{
#ifdef MYOBS_APM_EC3_CONFIG
	return true;
#else
	return false;
#endif
}

std::string BusRef(int bus)
{
	return "bus:" + std::to_string(bus);
}

std::string DeviceRef(const std::string &id)
{
	return "dev:" + id;
}

bool AnyRefWanted()
{
	return g_subCount.load(std::memory_order_relaxed) > 0;
}

bool RefWanted(const std::string &key)
{
	if (!AnyRefWanted())
		return false;
	std::lock_guard<std::mutex> lock(g_hubM);
	return g_subs.count(key) != 0;
}

void FeedRef(const std::string &key, const float *l, const float *r, size_t frames, double sampleRate)
{
	if (!AnyRefWanted() || !l || !frames)
		return;
	std::lock_guard<std::mutex> lock(g_hubM);
	auto it = g_subs.find(key);
	if (it == g_subs.end())
		return;
	for (auto &w : it->second)
		if (auto f = w.lock())
			f->Push(l, r, frames, sampleRate);
}

const char *StrengthKey(Strength s)
{
	return s == Strength::High ? "high" : s == Strength::Soft ? "soft" : "normal";
}

bool StrengthFromKey(const char *key, Strength &out)
{
	if (!key)
		return false;
	if (std::strcmp(key, "normal") == 0) {
		out = Strength::Normal;
		return true;
	}
	if (std::strcmp(key, "high") == 0) {
		out = Strength::High;
		return true;
	}
	if (std::strcmp(key, "soft") == 0) {
		out = Strength::Soft;
		return true;
	}
	return false;
}

void Settings::Clamp()
{
	refDelayMs = std::clamp(refDelayMs, 0.0, 1000.0);
	if (ref.empty())
		ref = kCallsRef;
	if (strength != Strength::High && strength != Strength::Soft)
		strength = Strength::Normal;
}

struct Canceller::Impl {
	/* UI side */
	mutable std::mutex m;
	Settings want;
	std::atomic<uint32_t> version{1};
	/* published stats */
	mutable std::mutex statM;
	Stats stats;

	/* capture thread */
	uint32_t seen = 0;
	Settings s;
	bool active = false;
	double rate = 0.0;
	size_t F = 0, ch = 0;
	std::shared_ptr<RefFifo> fifo;
	std::string fifoKey;
	Strength apmStrength = Strength::Normal;
#ifdef MYOBS_HAVE_WEBRTC_APM
	ApmPtr apm;
#endif
	std::vector<float> in[2], out[2];
	std::vector<float> fr[2], rf[2];
	size_t prime = 0; /* prefill samples of `out` still to go out (silence: the direct sound plays instead) */
	double mix = 0.0; /* 0 direct .. 1 cancelled */
	/* level accumulators */
	size_t statN = 0;
	float refPk = 0, micPk = 0, outPk = 0;
	double micE = 0, outE = 0;
	double reduction = 0.0;
	uint64_t frames = 0;

	void Start()
	{
		active = true;
		for (int c = 0; c < 2; c++) {
			in[c].clear();
			out[c].assign(F, 0.0f);
			fr[c].assign(F, 0.0f);
			rf[c].assign(F, 0.0f);
		}
		prime = F;
		mix = 0.0;
		fifoKey = s.ref;
		fifo = Subscribe(fifoKey);
#ifdef MYOBS_HAVE_WEBRTC_APM
		apm = MakeApm(s.strength);
#endif
		apmStrength = s.strength;
		statN = 0;
		refPk = micPk = outPk = 0.0f;
		micE = outE = 0.0;
		reduction = 0.0;
		frames = 0;
	}

	void Stop()
	{
		active = false;
		Unsubscribe(fifoKey, fifo);
		fifo.reset();
#ifdef MYOBS_HAVE_WEBRTC_APM
		apm = nullptr;
#endif
		for (int c = 0; c < 2; c++) {
			in[c].clear();
			out[c].clear();
		}
		std::lock_guard<std::mutex> lock(statM);
		stats = Stats();
	}

	void Frame()
	{
		const size_t delay = (size_t)std::lround(s.refDelayMs * 0.001 * rate);
		float *rp[2] = {rf[0].data(), rf[1].data()};
		float *cp[2] = {fr[0].data(), fr[1].data()};
		for (size_t c = 0; c < ch; c++)
			std::memcpy(fr[c].data(), in[c].data(), F * sizeof(float));
		for (size_t c = 0; c < ch; c++)
			in[c].erase(in[c].begin(), in[c].begin() + (long)F);
		float mk = 0.0f;
		for (size_t c = 0; c < ch; c++)
			for (size_t i = 0; i < F; i++) {
				mk = std::max(mk, std::fabs(fr[c][i]));
				micE += (double)fr[c][i] * fr[c][i];
			}
		micPk = std::max(micPk, mk);
		/* the reference first: everything that was sent to the speakers until now (minus the extra delay) */
		bool refLoud = false;
		if (fifo) {
			size_t avail = fifo->Available();
			if (avail > delay + kMaxRefFrames * F) {
				fifo->Drop(avail - delay - kMaxRefFrames * F);
				avail = delay + kMaxRefFrames * F;
			}
			while (avail >= delay + F) {
				fifo->Pop(rf[0].data(), rf[1].data(), F);
				avail -= F;
				for (size_t i = 0; i < F; i++)
					refPk = std::max(refPk, std::max(std::fabs(rf[0][i]), std::fabs(rf[1][i])));
#ifdef MYOBS_HAVE_WEBRTC_APM
				if (apm) {
					webrtc::StreamConfig rc((int)rate, 2);
					apm->ProcessReverseStream(rp, rc, rc, rp);
				}
#endif
			}
		}
		(void)rp;
		refLoud = refPk > 0.003f; /* -50 dBFS */
#ifdef MYOBS_HAVE_WEBRTC_APM
		if (apm) {
			webrtc::StreamConfig cc((int)rate, ch);
			apm->ProcessStream(cp, cc, cc, cp);
		}
#endif
		(void)cp;
		float ok = 0.0f;
		for (size_t c = 0; c < ch; c++) {
			for (size_t i = 0; i < F; i++) {
				ok = std::max(ok, std::fabs(fr[c][i]));
				outE += (double)fr[c][i] * fr[c][i];
			}
			out[c].insert(out[c].end(), fr[c].begin(), fr[c].begin() + (long)F);
		}
		outPk = std::max(outPk, ok);
		frames++;
		if (++statN < kStatFrames)
			return;
		/* publish (10 frames = 100 ms) */
		Stats st;
		st.running = true;
		st.frames = frames;
		st.refDb = ToDb(refPk);
		st.micDb = ToDb(micPk);
		st.outDb = ToDb(outPk);
		if (refLoud && micE > 1e-9) {
			const double r = 10.0 * std::log10(micE / std::max(outE, 1e-12));
			reduction = reduction * 0.6 + std::clamp(r, 0.0, 80.0) * 0.4;
		}
		st.reductionDb = reduction;
#ifdef MYOBS_HAVE_WEBRTC_APM
		if (apm) {
			const auto a = apm->GetStatistics();
			if (a.echo_return_loss_enhancement)
				st.erleDb = std::max(0.0, (double)*a.echo_return_loss_enhancement);
			if (a.echo_return_loss)
				st.erlDb = (double)*a.echo_return_loss;
			if (a.delay_ms)
				st.delayMs = (int)*a.delay_ms + (int)std::lround(s.refDelayMs);
		}
#endif
		st.echo = refLoud && st.delayMs >= 0 && st.micDb > -60.0;
		statN = 0;
		refPk = micPk = outPk = 0.0f;
		micE = outE = 0.0;
		std::lock_guard<std::mutex> lock(statM);
		stats = st;
	}
};

Canceller::Canceller() : d_(new Impl) {}

Canceller::~Canceller()
{
	if (d_->active)
		d_->Stop();
}

void Canceller::Set(const Settings &s)
{
	Settings c = s;
	c.Clamp();
	std::lock_guard<std::mutex> lock(d_->m);
	d_->want = c;
	d_->version.fetch_add(1, std::memory_order_release);
}

Settings Canceller::Get() const
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->want;
}

bool Canceller::On() const
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->want.on;
}

Stats Canceller::GetStats() const
{
	std::lock_guard<std::mutex> lock(d_->statM);
	return d_->stats;
}

void Canceller::Process(float *const *data, size_t channels, size_t frames, double sampleRate)
{
	Impl &d = *d_;
	if (!data || !channels || !frames || sampleRate < 8000.0)
		return;
	const uint32_t v = d.version.load(std::memory_order_acquire);
	if (v != d.seen) {
		std::unique_lock<std::mutex> lock(d.m, std::try_to_lock);
		if (lock.owns_lock()) {
			d.s = d.want;
			d.seen = v;
		}
	}
	const bool want = d.s.on && Available();
	if (!want && !d.active)
		return;
	const size_t nch = std::min<size_t>(channels, 2);
	for (size_t c = 0; c < nch; c++)
		if (!data[c])
			return;
	if (sampleRate != d.rate || nch != d.ch) {
		if (d.active)
			d.Stop();
		d.rate = sampleRate;
		d.F = (size_t)std::lround(sampleRate / 100.0);
		d.ch = nch;
	}
	if (want && !d.active)
		d.Start();
	if (!d.active)
		return;
	if (want && d.s.ref != d.fifoKey) { /* another reference: a new queue (AEC3 re-finds the delay) */
		Unsubscribe(d.fifoKey, d.fifo);
		d.fifoKey = d.s.ref;
		d.fifo = Subscribe(d.fifoKey);
	}
#ifdef MYOBS_HAVE_WEBRTC_APM
	if (want && d.s.strength != d.apmStrength) {
		d.apm = MakeApm(d.s.strength);
		d.apmStrength = d.s.strength;
	}
#endif
	const size_t F = d.F;
	for (size_t c = 0; c < nch; c++)
		d.in[c].insert(d.in[c].end(), data[c], data[c] + frames);
	while (d.in[0].size() >= F)
		d.Frame();
	/* out: one frame behind the input (the prefill); the switch on / off crossfades direct <-> cancelled */
	const double step = 1.0 / (double)F;
	const double target = want ? 1.0 : 0.0;
	for (size_t i = 0; i < frames; i++) {
		double m = d.mix;
		if (d.prime > 0) {
			d.prime--;
			m = 0.0;
		} else {
			d.mix = d.mix < target ? std::min(target, d.mix + step) : std::max(target, d.mix - step);
			m = d.mix;
		}
		for (size_t c = 0; c < nch; c++) {
			const float x = data[c][i], y = d.out[c][i];
			data[c][i] = (float)((double)x + m * ((double)y - (double)x));
		}
	}
	for (size_t c = 0; c < nch; c++)
		d.out[c].erase(d.out[c].begin(), d.out[c].begin() + (long)frames);
	if (!want && d.mix <= 0.0)
		d.Stop();
}

std::shared_ptr<Canceller> ForInput(const void *input)
{
	std::lock_guard<std::mutex> lock(g_regM);
	auto &c = g_reg[input];
	if (!c)
		c = std::make_shared<Canceller>();
	return c;
}

namespace {
char g_busKeys[16]; /* the registry's keys of the buses' cancellers */
}

std::shared_ptr<Canceller> ForBus(int bus)
{
	return ForInput(&g_busKeys[std::clamp(bus, 0, 15)]);
}

std::shared_ptr<Canceller> FindBus(int bus)
{
	return FindInput(&g_busKeys[std::clamp(bus, 0, 15)]);
}

std::shared_ptr<Canceller> FindInput(const void *input)
{
	std::lock_guard<std::mutex> lock(g_regM);
	auto it = g_reg.find(input);
	return it != g_reg.end() ? it->second : nullptr;
}

void ForgetInput(const void *input)
{
	std::shared_ptr<Canceller> keep;
	std::lock_guard<std::mutex> lock(g_regM);
	auto it = g_reg.find(input);
	if (it != g_reg.end()) {
		keep = std::move(it->second);
		g_reg.erase(it);
	}
}

} // namespace myobs::aec
