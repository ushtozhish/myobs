#include "audiobus.hpp"
#include "aec.hpp"
#include "audiofx.hpp"
#include "calls.hpp"

#include <util/platform.h>
#include <util/util_uint64.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

namespace myobs {

static bool ValidBus(int bus)
{
	return bus >= 0 && bus < kMaxBuses;
}

namespace {

std::atomic<float> g_debugStep{0.0f};
float g_debugLast = 0.0f;

/* Link between the router source and its AudioBus: the source can outlive the AudioBus by a tick
 * (the audio thread holds a reference), so calls go through a link the AudioBus clears. */
struct BusLink {
	std::mutex m;
	AudioBus *bus;
};

void RegisterBus()
{
	obs_source_info info = {};
	info.id = "myobs_audio_bus";
	info.type = OBS_SOURCE_TYPE_INPUT;
	/* composite with audio_render (libobs refuses COMPOSITE together with the AUDIO flag) */
	info.output_flags = OBS_SOURCE_COMPOSITE | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS audio router"; };
	/* the link comes in the settings as a pointer value; the source owns it */
	info.create = [](obs_data_t *settings, obs_source_t *) -> void * {
		return reinterpret_cast<void *>((uintptr_t)obs_data_get_int(settings, "link"));
	};
	info.destroy = [](void *data) { delete static_cast<BusLink *>(data); };
	info.audio_render = [](void *data, uint64_t *ts, obs_source_audio_mix *out, uint32_t mixers, size_t channels,
			       size_t rate) -> bool {
		auto *link = static_cast<BusLink *>(data);
		std::lock_guard<std::mutex> lock(link->m);
		return link->bus ? link->bus->Render(ts, out, mixers, channels, rate) : false;
	};
	info.enum_active_sources = [](void *data, obs_source_enum_proc_t cb, void *param) {
		auto *link = static_cast<BusLink *>(data);
		std::lock_guard<std::mutex> lock(link->m);
		if (link->bus)
			link->bus->Enum(cb, param);
	};
	obs_register_source(&info);

	/* The clock: a silent queued audio source, fed one tick per router tick. libobs lines its
	 * timestamp up with the start of every tick - the router's time when only self-rendering
	 * inputs (clips) have sound. */
	obs_source_info clock = {};
	clock.id = "myobs_audio_clock";
	clock.type = OBS_SOURCE_TYPE_INPUT;
	clock.output_flags = OBS_SOURCE_AUDIO | OBS_SOURCE_CAP_DISABLED;
	clock.get_name = [](void *) { return "MyOBS audio clock"; };
	clock.create = [](obs_data_t *, obs_source_t *) -> void * { return reinterpret_cast<void *>(1); };
	clock.destroy = [](void *) {};
	obs_register_source(&clock);
}

std::mutex g_peakMutex;
std::map<obs_source_t *, std::array<float, 2>> g_peaks;
std::map<obs_source_t *, std::array<float, 2>> g_prePeaks; /* the input after its processing, before its fader */

void AddPrePeak(obs_source_t *s, float l, float r)
{
	std::lock_guard<std::mutex> lock(g_peakMutex);
	auto &pk = g_prePeaks[s];
	pk[0] = std::max(pk[0], l);
	pk[1] = std::max(pk[1], r);
}

/* the self-rendering sound source of an input (a clip), referenced, or null */
obs_source_t *SoundSourceOf(obs_source_t *s)
{
	proc_handler_t *ph = obs_source_get_proc_handler(s);
	if (!ph)
		return nullptr;
	calldata_t cd = {};
	obs_source_t *sound = nullptr;
	if (proc_handler_call(ph, "get_sound_source", &cd))
		sound = static_cast<obs_source_t *>(calldata_ptr(&cd, "source"));
	calldata_free(&cd);
	return sound ? obs_source_get_ref(sound) : nullptr;
}

} // namespace

/* A self-rendering input's tick before its fader: through its processing (gain, gate, EQ, compressor,
 * limiter - fx::Chain, the same chain a queued input runs as its libobs filter), then its delay (the
 * input's sync offset; a change fades the old delay out and the new one in). */
void AudioBus::SelfProcess(Input &in, float buf[2][AUDIO_OUTPUT_FRAMES], size_t sampleRate, uint64_t)
{
	constexpr size_t N = AUDIO_OUTPUT_FRAMES;
	if (in.chain) {
		float *planes[2] = {buf[0], buf[1]};
		in.chain->Process(planes, 2, N, (double)sampleRate);
	}

	const int64_t off = obs_source_get_sync_offset(in.source);
	const size_t want = off > 0 ? (size_t)std::min<uint64_t>(util_mul_div64((uint64_t)off, sampleRate, 1000000000ULL),
								 (uint64_t)sampleRate * 2)
				    : 0;
	if (want == 0 && in.delayWant == 0 && in.delayFadeAt < 0)
		return;
	if (want != in.delayWant) {
		/* the last tick of the old delay goes out faded; the new delay starts from silence */
		if (in.delayWant > 0)
			for (size_t c = 0; c < 2; c++) {
				in.delayLine[c].insert(in.delayLine[c].end(), buf[c], buf[c] + N);
				std::copy(in.delayLine[c].begin(), in.delayLine[c].begin() + N, buf[c]);
			}
		for (size_t i = 0; i < N; i++)
			for (size_t c = 0; c < 2; c++)
				buf[c][i] *= 1.0f - (float)(i + 1) / (float)N;
		for (auto &l : in.delayLine)
			l.assign(want, 0.0f);
		in.delayWant = want;
		in.delayFadeAt = (int64_t)want;
		return;
	}
	if (want > 0)
		for (size_t c = 0; c < 2; c++) {
			auto &l = in.delayLine[c];
			l.insert(l.end(), buf[c], buf[c] + N);
			std::copy(l.begin(), l.begin() + N, buf[c]);
			l.erase(l.begin(), l.begin() + N);
		}
	if (in.delayFadeAt >= 0) {
		constexpr int64_t kFade = 128;
		for (size_t i = 0; i < N; i++) {
			const int64_t k = (int64_t)i - in.delayFadeAt;
			const float g = k < 0 ? 0.0f : k < kFade ? (float)(k + 1) / (float)kFade : 1.0f;
			buf[0][i] *= g;
			buf[1][i] *= g;
		}
		in.delayFadeAt -= (int64_t)N;
		if (in.delayFadeAt + kFade <= 0)
			in.delayFadeAt = -1;
	}
}

float AudioBus::TakeInputPeak(obs_source_t *input)
{
	std::lock_guard<std::mutex> lock(g_peakMutex);
	auto it = g_peaks.find(input);
	if (it == g_peaks.end())
		return 0.0f;
	const float p = std::max(it->second[0], it->second[1]);
	it->second = {0.0f, 0.0f};
	return p;
}

void AudioBus::TakeInputPeakStereo(obs_source_t *input, float &l, float &r)
{
	std::lock_guard<std::mutex> lock(g_peakMutex);
	auto it = g_peaks.find(input);
	l = r = 0.0f;
	if (it == g_peaks.end())
		return;
	l = it->second[0];
	r = it->second[1];
	it->second = {0.0f, 0.0f};
}

/* ---- PFL of queued inputs ---- */

void AudioBus::PflFifo::Push(const float *l, const float *r, size_t frames)
{
	std::lock_guard<std::mutex> lock(m);
	ch[0].insert(ch[0].end(), l, l + frames);
	ch[1].insert(ch[1].end(), r, r + frames);
	/* never more than ~6 ticks behind: drop the oldest (headphones, not the program) */
	const size_t cap = 6 * AUDIO_OUTPUT_FRAMES, keep = 2 * AUDIO_OUTPUT_FRAMES;
	if (ch[0].size() > cap)
		for (auto &c : ch)
			c.erase(c.begin(), c.end() - (std::ptrdiff_t)keep);
}

void AudioBus::PflFifo::TakeAdd(float *l, float *r, size_t frames)
{
	std::lock_guard<std::mutex> lock(m);
	/* start once two ticks are buffered: the source's own chunks do not line up with the ticks */
	if (!primed && ch[0].size() >= 2 * frames)
		primed = true;
	if (!primed)
		return;
	const size_t n = std::min(frames, ch[0].size());
	for (size_t i = 0; i < n; i++) {
		l[i] += ch[0][i];
		r[i] += ch[1][i];
	}
	for (auto &c : ch)
		c.erase(c.begin(), c.begin() + (std::ptrdiff_t)n);
	if (n < frames)
		primed = false; /* ran dry: wait for two ticks again */
}

void AudioBus::PflCapture(void *param, obs_source_t *, const struct audio_data *data, bool)
{
	/* the source's sound as it arrives, before its fader and mute (pre-fade) */
	if (!data || !data->data[0] || !data->frames)
		return;
	const float *l = reinterpret_cast<const float *>(data->data[0]);
	const float *r = data->data[1] ? reinterpret_cast<const float *>(data->data[1]) : l;
	static_cast<PflFifo *>(param)->Push(l, r, data->frames);
}

void AudioBus::PreCapture(void *, obs_source_t *source, const struct audio_data *data, bool)
{
	/* a queued input's own sound as it arrives, before its fader and mute: the grey meter layer */
	if (!data || !data->data[0] || !data->frames)
		return;
	const float *l = reinterpret_cast<const float *>(data->data[0]);
	const float *r = data->data[1] ? reinterpret_cast<const float *>(data->data[1]) : l;
	float pl = 0.0f, pr = 0.0f;
	for (uint32_t i = 0; i < data->frames; i++) {
		pl = std::max(pl, std::fabs(l[i]));
		pr = std::max(pr, std::fabs(r[i]));
	}
	AddPrePeak(source, pl, pr);
}

void AudioBus::TakeInputLevels(obs_source_t *input, float pre[2], float post[2])
{
	pre[0] = pre[1] = post[0] = post[1] = 0.0f;
	float raw[2] = {0.0f, 0.0f};
	{
		std::lock_guard<std::mutex> pl(g_peakMutex);
		auto it = g_prePeaks.find(input);
		if (it != g_prePeaks.end()) {
			raw[0] = it->second[0];
			raw[1] = it->second[1];
			it->second = {0.0f, 0.0f};
		}
	}
	std::lock_guard<std::mutex> lock(mutex_);
	const Input *in = Find(input);
	if (!in)
		return;
	const float vol = obs_source_muted(input) ? 0.0f : obs_source_get_volume(input);
	const float g = vol * in->gain; /* fader, «Звук», automix (triggers move the fader itself) */
	const float bal[2] = {in->pan > 0.0f ? 1.0f - in->pan : 1.0f, in->pan < 0.0f ? 1.0f + in->pan : 1.0f};
	for (int c = 0; c < 2; c++) {
		pre[c] = raw[c]; /* after the input's processing (its gain included) */
		post[c] = in->routes || !in->sinks.empty() ? pre[c] * g * bal[c] : 0.0f;
		for (int b = 0; b < kMaxBuses; b++) /* a screen bus carries it too (screenfeeds.hpp) */
			post[c] = std::max(post[c], pre[c] * vol * in->scr[b] * bal[c]);
	}
}

void AudioBus::StopPfl(Input &in)
{
	if (in.pflFifo) {
		obs_source_remove_audio_capture_callback(in.source, PflCapture, in.pflFifo.get());
		in.pflFifo.reset();
	}
	in.pfl = false;
}

void AudioBus::SetDebugStep(float threshold)
{
	g_debugStep = threshold;
}

void RegisterCoreSources()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	RegisterBus();
}

AudioBus::AudioBus()
{
	RegisterCoreSources();
	for (auto &f : busFx_)
		f = std::make_shared<fx::Chain>();
	auto *link = new BusLink{{}, this};
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "link", (long long)(uintptr_t)link);
	bus_ = obs_source_create_private("myobs_audio_bus", "MyOBS audio router", s);
	obs_data_release(s);
	if (!bus_)
		delete link;
	link_ = bus_ ? link : nullptr;
	/* libobs prepares (and applies the fader to) the sound of a source only for mixes somebody
	 * listens to; keep the main mix listened to, so devices get sound also when not streaming */
	obs_add_raw_audio_callback(0, nullptr, KeepMixActive, this);
	/* Into the output while empty: the router is activated with no children, so inputs are never
	 * activated by it (their activation stays with the picture on air). */
	clock_ = obs_source_create_private("myobs_audio_clock", "MyOBS audio clock", nullptr);
	if (bus_)
		obs_set_output_source(1, bus_);
}

AudioBus::~AudioBus()
{
	{
		/* empty first: taking the router out must not deactivate inputs it never activated */
		std::lock_guard<std::mutex> lock(mutex_);
		for (Input &in : inputs_) {
			StopPfl(in);
			if (!in.sound)
				obs_source_remove_audio_capture_callback(in.source, PreCapture, nullptr);
			obs_source_release(in.sound);
			obs_source_release(in.source);
		}
		inputs_.clear();
		sinks_.clear();
	}
	obs_remove_raw_audio_callback(0, KeepMixActive, this);
	if (bus_) {
		obs_set_output_source(1, nullptr);
		{
			auto *link = static_cast<BusLink *>(link_);
			std::lock_guard<std::mutex> lock(link->m);
			link->bus = nullptr;
		}
		obs_source_release(bus_);
	}
	obs_source_release(clock_);
}

AudioBus::Input *AudioBus::Find(obs_source_t *s)
{
	for (Input &in : inputs_)
		if (in.source == s)
			return &in;
	return nullptr;
}

const AudioBus::Input *AudioBus::Find(obs_source_t *s) const
{
	for (const Input &in : inputs_)
		if (in.source == s)
			return &in;
	return nullptr;
}

void AudioBus::Retarget(Input &in, uint32_t rampMs, size_t sampleRate)
{
	bool picture = in.source == program_ || in.source == incoming_;
	for (obs_source_t *o : overlays_)
		picture = picture || (o && in.source == o);
	/* a layer with sound sounds with its host's picture */
	auto follows = [this, &in](obs_source_t *host) {
		if (!host)
			return false;
		auto it = followers_.find(host);
		return it != followers_.end() && std::find(it->second.begin(), it->second.end(), in.source) != it->second.end();
	};
	picture = picture || follows(program_) || follows(incoming_);
	for (obs_source_t *o : overlays_)
		picture = picture || follows(o);
	const float target = (!in.afv || picture || in.live) ? 1.0f : 0.0f;
	if (target == in.target && in.step != 0.0f)
		return;
	in.target = target;
	const double samples = std::max(1.0, (double)rampMs * (double)sampleRate / 1000.0);
	in.step = (float)(1.0 / samples);
}

void AudioBus::Add(obs_source_t *input, uint32_t routes, bool afv)
{
	if (!SourceHasAudio(input))
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	if (Find(input))
		return;
	inputs_.push_back({obs_source_get_ref(input), routes, afv, {}, 0.0f, 0.0f, 1.0f});
	inputs_.back().sound = SoundSourceOf(input);
	/* its processing: a libobs filter on queued sound, the router itself for a self-rendering sound */
	if (inputs_.back().sound)
		inputs_.back().chain = fx::InputChain(input);
	else
		fx::AttachInputFilter(input);
	if (!inputs_.back().sound) /* the pre-fader meter of a queued input */
		obs_source_add_audio_capture_callback(input, PreCapture, nullptr);
	Retarget(inputs_.back(), 10, 48000);
	inputs_.back().gain = inputs_.back().target;
}

void AudioBus::Remove(obs_source_t *input)
{
	std::lock_guard<std::mutex> lock(mutex_);
	for (auto it = inputs_.begin(); it != inputs_.end(); ++it)
		if (it->source == input) {
			{
				std::lock_guard<std::mutex> pl(g_peakMutex);
				g_peaks.erase(it->source);
				g_prePeaks.erase(it->source);
			}
			if (!it->sound)
				obs_source_remove_audio_capture_callback(it->source, PreCapture, nullptr);
			{
				std::lock_guard<std::mutex> rl(rampMutex_);
				ramps_.erase(it->source);
				savedVolume_.erase(it->source);
			}
			StopPfl(*it);
			for (auto &[id, sk] : sinks_)
				sk.minus.erase(std::remove(sk.minus.begin(), sk.minus.end(), it->source), sk.minus.end());
			obs_source_release(it->sound);
			obs_source_release(it->source);
			inputs_.erase(it);
			return;
		}
}

void AudioBus::SetRoute(obs_source_t *input, int bus, bool on)
{
	if (bus < 0 || bus >= kMaxBuses)
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	if (Input *in = Find(input))
		in->routes = on ? (in->routes | (1u << bus)) : (in->routes & ~(1u << bus));
}

uint32_t AudioBus::Routes(obs_source_t *input) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Input *in = Find(input);
	return in ? in->routes : 0;
}

std::string AudioBus::SharedInput(int busA, int busB) const
{
	if (busA < 0 || busB < 0 || busA >= kMaxBuses || busB >= kMaxBuses)
		return std::string();
	std::lock_guard<std::mutex> lock(mutex_);
	for (const Input &in : inputs_) {
		const char *id = obs_source_get_unversioned_id(in.source);
		if (id && std::strcmp(id, kCallSourceId) == 0)
			continue;
		if ((in.routes & (1u << busA)) && (in.routes & (1u << busB)))
			return obs_source_get_name(in.source) ? obs_source_get_name(in.source) : "?";
	}
	return std::string();
}

void AudioBus::SetAfv(obs_source_t *input, bool afv)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (Input *in = Find(input)) {
		in->afv = afv;
		Retarget(*in, 15, 48000);
	}
}

bool AudioBus::Afv(obs_source_t *input) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Input *in = Find(input);
	return in && in->afv;
}

void AudioBus::AddSink(const std::string &id, std::shared_ptr<AudioSink> sink)
{
	std::lock_guard<std::mutex> lock(mutex_);
	Sink &s = sinks_[id];
	s.sink = std::move(sink);
}

void AudioBus::RemoveSink(const std::string &id)
{
	std::lock_guard<std::mutex> lock(mutex_);
	sinks_.erase(id);
	for (Input &in : inputs_)
		in.sinks.erase(id);
}

void AudioBus::SetInputToSink(obs_source_t *input, const std::string &id, bool on)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (Input *in = Find(input)) {
		if (on)
			in->sinks.insert(id);
		else
			in->sinks.erase(id);
	}
}

bool AudioBus::InputToSink(obs_source_t *input, const std::string &id) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Input *in = Find(input);
	return in && in->sinks.count(id);
}

void AudioBus::SetBusToSink(int bus, const std::string &id, bool on)
{
	if (bus < 0 || bus >= kMaxBuses)
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	Sink &s = sinks_[id];
	s.buses = on ? (s.buses | (1u << bus)) : (s.buses & ~(1u << bus));
}

void AudioBus::SetSinkMinus(const std::string &id, std::vector<obs_source_t *> inputs)
{
	std::lock_guard<std::mutex> lock(mutex_);
	sinks_[id].minus = std::move(inputs);
}

void AudioBus::SetSinkMinusEnabled(const std::string &id, bool on)
{
	std::lock_guard<std::mutex> lock(mutex_);
	sinks_[id].minusOn = on;
}

bool AudioBus::SinkMinusEnabled(const std::string &id) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	auto it = sinks_.find(id);
	return it == sinks_.end() || it->second.minusOn;
}

std::vector<obs_source_t *> AudioBus::SinkMinus(const std::string &id) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	auto it = sinks_.find(id);
	return it != sinks_.end() ? it->second.minus : std::vector<obs_source_t *>();
}

bool AudioBus::BusToSink(int bus, const std::string &id) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	auto it = sinks_.find(id);
	return it != sinks_.end() && bus >= 0 && bus < kMaxBuses && (it->second.buses & (1u << bus));
}

void AudioBus::SetBusLevel(int bus, float level)
{
	if (!ValidBus(bus))
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	busState_[bus].level = std::max(0.0f, level);
}

float AudioBus::BusLevel(int bus) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return ValidBus(bus) ? busState_[bus].level : 0.0f;
}

void AudioBus::SetBusMute(int bus, bool mute)
{
	if (!ValidBus(bus))
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	busState_[bus].mute = mute;
}

bool AudioBus::BusMute(int bus) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return ValidBus(bus) && busState_[bus].mute;
}

void AudioBus::SetBusToOutput(int bus, bool on)
{
	if (!ValidBus(bus))
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	busState_[bus].toOutput = on;
}

bool AudioBus::BusToOutput(int bus) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return ValidBus(bus) && busState_[bus].toOutput;
}

void AudioBus::SetBusToAllCalls(int bus, bool on)
{
	if (!ValidBus(bus))
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	busState_[bus].allCalls = on;
}

bool AudioBus::BusToAllCalls(int bus) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return ValidBus(bus) && busState_[bus].allCalls;
}

std::vector<std::string> AudioBus::SinkIds() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<std::string> ids;
	for (auto &[id, s] : sinks_)
		if (s.sink)
			ids.push_back(id);
	return ids;
}

void AudioBus::TakeBusPeak(int bus, float &l, float &r)
{
	l = r = 0.0f;
	if (!ValidBus(bus))
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	l = busState_[bus].peak[0];
	r = busState_[bus].peak[1];
	busState_[bus].peak[0] = busState_[bus].peak[1] = 0.0f;
}

/* PFL mode: a queued input's sound before its fader comes from a capture callback */
static void StartPflCapture(obs_source_t *source, bool selfRendering, std::shared_ptr<AudioBus::PflFifo> &fifo,
			    void (*cb)(void *, obs_source_t *, const struct audio_data *, bool))
{
	if (selfRendering || fifo) /* a clip's sound is pre-fade in the router already */
		return;
	fifo = std::make_shared<AudioBus::PflFifo>();
	obs_source_add_audio_capture_callback(source, cb, fifo.get());
}

void AudioBus::SetPfl(obs_source_t *input, bool on)
{
	std::lock_guard<std::mutex> lock(mutex_);
	Input *in = Find(input);
	if (!in || in->pfl == on)
		return;
	if (!on) {
		StopPfl(*in);
		return;
	}
	in->pfl = true;
	if (soloMode_ == SoloMode::Pfl)
		StartPflCapture(in->source, in->sound != nullptr, in->pflFifo, PflCapture);
}

bool AudioBus::Pfl(obs_source_t *input) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Input *in = Find(input);
	return in && in->pfl;
}

bool AudioBus::AnyPfl() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	for (const Input &in : inputs_)
		if (in.pfl)
			return true;
	for (const BusState &b : busState_)
		if (b.solo)
			return true;
	return false;
}

void AudioBus::SetSoloMode(SoloMode m)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (soloMode_ == m)
		return;
	soloMode_ = m;
	for (Input &in : inputs_) {
		if (!in.pfl)
			continue;
		if (m == SoloMode::Pfl) {
			StartPflCapture(in.source, in.sound != nullptr, in.pflFifo, PflCapture);
		} else if (in.pflFifo) {
			obs_source_remove_audio_capture_callback(in.source, PflCapture, in.pflFifo.get());
			in.pflFifo.reset();
		}
	}
}

AudioBus::SoloMode AudioBus::GetSoloMode() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return soloMode_;
}

void AudioBus::ClearSolo()
{
	std::lock_guard<std::mutex> lock(mutex_);
	for (Input &in : inputs_)
		StopPfl(in);
	for (BusState &b : busState_)
		b.solo = false;
}

void AudioBus::SetBusSolo(int bus, bool on)
{
	if (!ValidBus(bus))
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	busState_[bus].solo = on;
}

bool AudioBus::BusSolo(int bus) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return ValidBus(bus) && busState_[bus].solo;
}

void AudioBus::SetBusToMaster(int bus, bool on)
{
	if (bus < 1 || bus >= kMaxBuses)
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	busState_[bus].toMaster = on;
}

bool AudioBus::BusToMaster(int bus) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return bus >= 1 && bus < kMaxBuses && busState_[bus].toMaster;
}

void AudioBus::SetHeadphonesLevel(float level)
{
	std::lock_guard<std::mutex> lock(mutex_);
	hpLevel_ = std::clamp(level, 0.0f, 4.0f);
}

float AudioBus::HeadphonesLevel() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return hpLevel_;
}

void AudioBus::TakeHeadphonesPeak(float &l, float &r)
{
	std::lock_guard<std::mutex> lock(mutex_);
	l = hpPeak_[0];
	r = hpPeak_[1];
	hpPeak_[0] = hpPeak_[1] = 0.0f;
}

void AudioBus::SetTrim(obs_source_t *input, float gain)
{
	/* the gain is the first stage of the input's processing (fx::Chain), smoothed there */
	if (auto c = fx::InputChain(input))
		c->SetTrim(std::clamp(gain, 0.0f, (float)fx::kGainMaxLin));
}

float AudioBus::Trim(obs_source_t *input) const
{
	auto c = fx::FindInputChain(input);
	return c ? (float)c->Trim() : 1.0f;
}

std::shared_ptr<fx::Chain> AudioBus::BusFx(int bus) const
{
	return ValidBus(bus) ? busFx_[bus] : nullptr;
}

void AudioBus::SetBalance(obs_source_t *input, float pan)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (Input *in = Find(input))
		in->pan = std::clamp(pan, -1.0f, 1.0f);
}

float AudioBus::Balance(obs_source_t *input) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Input *in = Find(input);
	return in ? in->pan : 0.0f;
}

void AudioBus::SetSendLevel(obs_source_t *input, int bus, float level)
{
	if (!ValidBus(bus))
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	if (Input *in = Find(input))
		in->send[bus] = std::clamp(level, 0.0f, (float)fx::kGainMaxLin);
}

float AudioBus::SendLevel(obs_source_t *input, int bus) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Input *in = Find(input);
	return in && ValidBus(bus) ? in->send[bus] : 1.0f;
}

void AudioBus::SetPflSink(const std::string &id)
{
	std::lock_guard<std::mutex> lock(mutex_);
	pflSink_ = id;
}

std::string AudioBus::PflSink() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return pflSink_;
}

float AudioBus::MixGain(obs_source_t *input) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Input *in = Find(input);
	return in ? in->gain : 1.0f; /* not in the router: the meter shows the raw level */
}

void AudioBus::SetMonitorBus(int bus)
{
	std::lock_guard<std::mutex> lock(mutex_);
	monitorBus_ = bus >= 0 && bus < kMaxBuses ? bus : -1;
}

int AudioBus::MonitorBus() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return monitorBus_;
}

/* ---- fader automation ---- */

namespace {
double VolPos(float mul)
{
	return FaderPosFromDb(mul > 0.0f ? 20.0 * std::log10(mul) : kFaderMinDb);
}
} // namespace

void AudioBus::RampVolume(obs_source_t *input, float target, uint32_t rampMs, bool fromSilence, bool remember)
{
	if (!input)
		return;
	target = std::max(0.0f, target);
	std::lock_guard<std::mutex> lock(rampMutex_);
	if (remember && !savedVolume_.count(input)) {
		auto it = ramps_.find(input);
		/* a move under way («volume … за N с», a restore): «как было» is where it was going to */
		savedVolume_[input] = it != ramps_.end() ? it->second.target : obs_source_get_volume(input);
	}
	if (fromSilence)
		obs_source_set_volume(input, 0.0f);
	if (rampMs == 0) {
		ramps_.erase(input);
		obs_source_set_volume(input, target);
		return;
	}
	VolumeRamp r;
	r.fromPos = VolPos(obs_source_get_volume(input));
	r.toPos = VolPos(target);
	r.target = target;
	r.start = os_gettime_ns();
	r.ns = (uint64_t)rampMs * 1000000ULL;
	r.last = obs_source_get_volume(input);
	ramps_[input] = r;
}

void AudioBus::RestoreVolume(obs_source_t *input, uint32_t rampMs, bool fromSilence)
{
	if (!input)
		return;
	float target;
	{
		std::lock_guard<std::mutex> lock(rampMutex_);
		auto it = savedVolume_.find(input);
		if (it != savedVolume_.end()) {
			target = it->second;
			savedVolume_.erase(it);
		} else {
			auto r = ramps_.find(input);
			target = r != ramps_.end() ? r->second.target : obs_source_get_volume(input);
		}
	}
	RampVolume(input, target, rampMs, fromSilence, false);
}

bool AudioBus::VolumeRamping(obs_source_t *input) const
{
	std::lock_guard<std::mutex> lock(rampMutex_);
	return ramps_.count(input) != 0;
}

/* audio thread, before the tick: every running fader move one step on */
void AudioBus::StepVolumes()
{
	std::lock_guard<std::mutex> lock(rampMutex_);
	if (ramps_.empty())
		return;
	const uint64_t now = os_gettime_ns();
	for (auto it = ramps_.begin(); it != ramps_.end();) {
		obs_source_t *src = it->first;
		VolumeRamp &r = it->second;
		if (std::fabs(obs_source_get_volume(src) - r.last) > 1e-5f) { /* moved by hand: the hand wins */
			it = ramps_.erase(it);
			continue;
		}
		const double t = std::min(1.0, (double)(now - std::min(now, r.start)) / (double)r.ns);
		if (t >= 1.0) {
			obs_source_set_volume(src, r.target);
			it = ramps_.erase(it);
			continue;
		}
		const double db = FaderDbFromPos(r.fromPos + (r.toPos - r.fromPos) * t);
		const float v = db <= kFaderMinDb + 0.01 ? 0.0f : (float)std::pow(10.0, db / 20.0);
		obs_source_set_volume(src, v);
		r.last = obs_source_get_volume(src);
		++it;
	}
}

void AudioBus::SetPicture(obs_source_t *program, obs_source_t *incoming, uint32_t rampMs)
{
	std::lock_guard<std::mutex> lock(mutex_);
	program_ = program;
	incoming_ = incoming;
	for (Input &in : inputs_)
		Retarget(in, rampMs, 48000);
}

void AudioBus::SetOverlayPicture(int ch, obs_source_t *input, uint32_t rampMs)
{
	if (ch < 0 || ch >= 4)
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	overlays_[ch] = input;
	for (Input &in : inputs_)
		Retarget(in, rampMs, 48000);
}

void AudioBus::SetScreenSound(obs_source_t *input, uint32_t buses, uint32_t rampMs)
{
	std::lock_guard<std::mutex> lock(mutex_);
	Input *in = Find(input);
	if (!in)
		return;
	in->scrMask = buses;
	const float step = (float)(1.0 / std::max(1.0, (double)rampMs * 48.0));
	for (int b = 0; b < kMaxBuses; b++) {
		const float t = (buses & (1u << b)) ? 1.0f : 0.0f;
		if (t != in->scrTarget[b])
			in->scrStep[b] = step;
		in->scrTarget[b] = t;
	}
}

uint32_t AudioBus::ScreenSound(obs_source_t *input) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Input *in = Find(input);
	return in ? in->scrMask : 0;
}

void AudioBus::SetSoundFollowers(obs_source_t *host, std::vector<obs_source_t *> followers, uint32_t rampMs)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (followers.empty())
		followers_.erase(host);
	else
		followers_[host] = std::move(followers);
	for (Input &in : inputs_)
		Retarget(in, rampMs, 48000);
}

void AudioBus::SetLive(obs_source_t *input, bool on, uint32_t rampMs)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (Input *in = Find(input)) {
		in->live = on;
		Retarget(*in, rampMs, 48000);
	}
}

void AudioBus::SetInputTap(obs_source_t *input, std::shared_ptr<AudioSink> tap)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (Input *in = Find(input))
		in->tap = std::move(tap);
}

void AudioBus::Enum(obs_source_enum_proc_t cb, void *param)
{
	std::lock_guard<std::mutex> lock(mutex_);
	for (Input &in : inputs_) {
		cb(bus_, in.source, param);
		if (in.sound) /* so libobs renders the clip's sound each tick */
			cb(bus_, in.sound, param);
	}
}

namespace {
/* stereo working buffer of one tick */
struct Tick {
	float ch[2][AUDIO_OUTPUT_FRAMES];
	void Clear() { std::memset(ch, 0, sizeof(ch)); }
};
} // namespace

bool AudioBus::Render(uint64_t *tsOut, obs_source_audio_mix *out, uint32_t mixers, size_t channels, size_t sampleRate)
{
	StepVolumes(); /* fader automation first: this tick already gets the new fader positions */
	std::lock_guard<std::mutex> lock(mutex_);
	constexpr size_t N = AUDIO_OUTPUT_FRAMES;
	constexpr size_t kEdge = 128; /* 2.7 ms fades at the edges of an input's sound */

	uint64_t timestamp = 0;
	for (Input &in : inputs_) {
		if (in.sound || obs_source_audio_pending(in.source))
			continue;
		const uint64_t t = obs_source_get_audio_timestamp(in.source);
		if (t && (!timestamp || t < timestamp))
			timestamp = t;
	}
	if (clock_) {
		/* feed the clock one silent tick; its timestamp is the start of the tick */
		static thread_local float silence[N] = {};
		const uint64_t dur = util_mul_div64(N, 1000000000ULL, sampleRate);
		const uint64_t now = os_gettime_ns();
		if (!clockNext_ || clockNext_ + 500000000ULL < now || clockNext_ > now + 500000000ULL)
			clockNext_ = now;
		obs_source_audio a = {};
		a.data[0] = a.data[1] = reinterpret_cast<const uint8_t *>(silence);
		a.frames = (uint32_t)N;
		a.speakers = SPEAKERS_STEREO;
		a.format = AUDIO_FORMAT_FLOAT_PLANAR;
		a.samples_per_sec = (uint32_t)sampleRate;
		a.timestamp = clockNext_;
		clockNext_ += dur;
		obs_source_output_audio(clock_, &a);
		if (!obs_source_audio_pending(clock_)) {
			const uint64_t t = obs_source_get_audio_timestamp(clock_);
			if (t && (!timestamp || t < timestamp))
				timestamp = t;
		}
	}
	const bool haveSound = timestamp != 0;
	if (!haveSound && lastTs_) /* no input has sound now: the held tick still has to go out */
		timestamp = lastTs_ + util_mul_div64(N, 1000000000ULL, sampleRate);

	const size_t ch = std::min<size_t>(channels, 2);
	struct Dbg {
		const char *name;
		size_t offset;
		float g0, g1, first, last;
		bool pending, present;
	};
	std::vector<Dbg> dbg;
	const bool debugging = g_debugStep.load() > 0.0f;

	/* the buses (summed here, then their level goes on top), the per-device mixes and the PFL mix */
	static thread_local Tick buses[kMaxBuses];
	static thread_local std::map<std::string, Tick> sinkMix;
	static thread_local Tick pfl;
	/* mix-minus: the part of each bus that comes from an input some sink must not hear */
	static thread_local std::map<obs_source_t *, std::array<Tick, kMaxBuses>> minusBuses;
	for (auto it = minusBuses.begin(); it != minusBuses.end();) {
		bool used = false;
		for (auto &[id, sk] : sinks_)
			used = used || std::find(sk.minus.begin(), sk.minus.end(), it->first) != sk.minus.end();
		it = used ? std::next(it) : minusBuses.erase(it);
	}
	for (auto &[id, sk] : sinks_)
		for (obs_source_t *m : sk.minus)
			for (Tick &t : minusBuses[m])
				t.Clear();
	for (Tick &b : buses)
		b.Clear();
	/* echo cancellation's automatic reference: every call guest's voice as he is sent on (after his fader) */
	static thread_local Tick callsRef;
	callsRef.Clear();
	const bool wantRef = aec::AnyRefWanted();
	/* echo cancellation of a bus (the return to the guests): its sum of everything but the calls, apart */
	static thread_local Tick busPre[kMaxBuses];
	std::shared_ptr<aec::Canceller> busAec[kMaxBuses];
	for (int b = 0; b < kMaxBuses; b++)
		if (auto c = aec::FindBus(b); c && c->On()) {
			busAec[b] = std::move(c);
			busPre[b].Clear();
		}
	for (auto &[id, s] : sinks_)
		sinkMix[id].Clear();
	pfl.Clear();
	bool anyPfl = false;

	/* calls: ducking of the room while a guest talks (core/calls.hpp) */
	Calls &calls = Calls::Get();
	calls.BeginTick(util_mul_div64(N, 1000000000ULL, sampleRate));

	float gains[N];
	float autoG[N]; /* the automix gain, applied when the tick goes out (screen buses do without it) */
	static thread_local obs_source_audio_mix mix;
	static thread_local std::vector<float> cur[2];
	for (Input &in : inputs_) {
		/* gains of this tick: the automix (picture) ramp */
		float g = in.gain;
		for (size_t i = 0; i < N; i++) {
			if (g < in.target)
				g = std::min(in.target, g + in.step);
			else if (g > in.target)
				g = std::max(in.target, g - in.step);
			autoG[i] = g;
			gains[i] = 1.0f;
		}
		const float startGain = in.gain;
		in.gain = g;
		/* screen buses (screenfeeds.hpp): their gains this tick, without automix */
		float scr0[kMaxBuses], scr1[kMaxBuses];
		bool scrAudible = false;
		for (int b = 0; b < kMaxBuses; b++) {
			scr0[b] = in.scr[b];
			const float d = in.scrStep[b] * (float)N;
			float v = in.scr[b];
			v = v < in.scrTarget[b] ? std::min(in.scrTarget[b], v + d) : std::max(in.scrTarget[b], v - d);
			scr1[b] = in.scr[b] = v;
			scrAudible = scrAudible || scr0[b] > 0.0f || v > 0.0f;
		}
		{ /* ducked while a guest talks */
			float d0, d1;
			calls.InputRamp(in.source, &d0, &d1);
			if (d0 != 1.0f || d1 != 1.0f)
				for (size_t i = 0; i < N; i++)
					gains[i] *= d0 + (d1 - d0) * (float)(i + 1) / (float)N;
		}
		/* a self-rendering sound gets the input's fader here (libobs applied it to queued sound) */
		obs_source_t *const audioSrc = in.sound ? in.sound : in.source;
		float vol = 1.0f;
		if (in.sound) {
			vol = obs_source_muted(in.source) ? 0.0f : obs_source_get_volume(in.source);
			const float v0 = in.vol < 0.0f ? vol : in.vol;
			for (size_t i = 0; i < N; i++)
				gains[i] *= v0 + (vol - v0) * (float)(i + 1) / (float)N;
			in.vol = vol;
		}

		/* solo, PFL mode: the input's own sound before its fader and automix (after trim), straight to
		 * the headphones' solo mix */
		if (in.pfl)
			anyPfl = true;
		const bool afl = in.pfl && soloMode_ == SoloMode::Afl;
		/* a self-rendering input (a clip): its tick once, through its effects and delay; everything
		 * below (meters, solo, tap, buses) takes it from here */
		static thread_local float selfBuf[2][N];
		bool selfHas = false;
		if (in.sound && haveSound && !obs_source_audio_pending(in.sound)) {
			obs_source_get_audio_mix(in.sound, &mix);
			for (size_t c = 0; c < 2; c++) {
				if (const float *src = mix.output[0].data[c < ch ? c : 0])
					std::memcpy(selfBuf[c], src, sizeof(float) * N);
				else
					std::memset(selfBuf[c], 0, sizeof(float) * N);
			}
			SelfProcess(in, selfBuf, sampleRate, timestamp);
			in.delayDrain = (int64_t)in.delayWant;
			selfHas = true;
		} else if (in.sound && haveSound && in.delayDrain > 0) {
			/* the clip stopped giving sound: what its delay still holds plays out */
			std::memset(selfBuf, 0, sizeof(selfBuf));
			SelfProcess(in, selfBuf, sampleRate, timestamp);
			in.delayDrain -= (int64_t)N;
			selfHas = true;
		}
		if (selfHas) {
			float pk[2] = {0.0f, 0.0f}; /* its pre-fader meter */
			for (size_t c = 0; c < 2; c++)
				for (size_t i = 0; i < N; i++)
					pk[c] = std::max(pk[c], std::fabs(selfBuf[c][i]));
			AddPrePeak(in.source, pk[0], pk[1]);
		}
		if (in.pfl && !afl) {
			if (in.sound) {
				if (selfHas)
					for (size_t c = 0; c < 2; c++)
						for (size_t i = 0; i < N; i++)
							pfl.ch[c][i] += selfBuf[c][i];
			} else if (in.pflFifo) {
				static thread_local Tick fifoTick;
				fifoTick.Clear();
				in.pflFifo->TakeAdd(fifoTick.ch[0], fifoTick.ch[1], N);
				for (size_t c = 0; c < 2; c++)
					for (size_t i = 0; i < N; i++)
						pfl.ch[c][i] += fifoTick.ch[c][i];
			}
		}

		/* 1. this tick of the input -> held for the next call */
		for (auto &c : cur)
			c.assign(N, 0.0f);
		bool present = false;
		size_t offset = 0;
		const bool pending = in.sound ? !selfHas : obs_source_audio_pending(audioSrc);
		const bool audible = !(startGain == 0.0f && g == 0.0f);
		const bool routed = (audible && (in.routes || !in.sinks.empty())) || scrAudible;
		static thread_local std::vector<float> tapBuf[2];
		if (in.tap)
			for (auto &c : tapBuf)
				c.assign(N, 0.0f);
		if (haveSound && !pending && (routed || in.tap || afl)) {
			const bool self = in.sound != nullptr; /* always at the start of the tick */
			const uint64_t t = self ? timestamp : obs_source_get_audio_timestamp(in.source);
			if (t && t >= timestamp) {
				offset = (size_t)util_mul_div64(t - timestamp, sampleRate, 1000000000ULL);
				/* the input's own sound (fader applied) is in mix 0, which is always prepared; a
				 * self-rendering one: its processed tick */
				auto source = [&](size_t c) -> const float * {
					return self ? (selfHas ? selfBuf[c < 2 ? c : 1] : nullptr) : mix.output[0].data[c];
				};
				if (offset < N) {
					if (!self)
						obs_source_get_audio_mix(audioSrc, &mix);
					if (in.tap) /* per-input recording: after the fader, before AFV and automation */
						for (size_t c = 0; c < 2; c++)
							if (const float *src = source(c < ch ? c : 0))
								for (size_t i = 0; i + offset < N; i++)
									tapBuf[c][offset + i] = src[i] * (self ? vol : 1.0f);
					if (afl) /* solo AFL: after trim, fader and «Звук», before automix */
						for (size_t c = 0; c < 2; c++)
							if (const float *src = source(c < ch ? c : 0))
								for (size_t i = 0; i + offset < N; i++)
									pfl.ch[c][offset + i] += src[i] * (self ? vol : 1.0f);
				}
				if (offset < N && routed) {
					for (size_t c = 0; c < ch; c++) {
						const float *src = source(c);
						if (!src)
							continue;
						for (size_t i = 0; i + offset < N; i++)
							cur[c][offset + i] = src[i] * gains[i];
					}
					if (ch == 1)
						cur[1] = cur[0];
					if (in.pan != 0.0f || in.panNow != 0.0f) /* balance, ramped over the tick */
						for (size_t i = 0; i < N; i++) {
							const float p = in.panNow + (in.pan - in.panNow) * (float)(i + 1) / (float)N;
							cur[0][i] *= p > 0.0f ? 1.0f - p : 1.0f;
							cur[1][i] *= p < 0.0f ? 1.0f + p : 1.0f;
						}
					present = true;
					if (self) {
						float peak[2] = {0.0f, 0.0f};
						for (size_t c = 0; c < ch; c++)
							if (const float *src = source(c))
								for (size_t i = 0; i < N; i++)
									peak[c] = std::max(peak[c], std::fabs(src[i]));
						if (ch == 1)
							peak[1] = peak[0];
						std::lock_guard<std::mutex> pl(g_peakMutex);
						auto &pk = g_peaks[in.source];
						for (int c = 0; c < 2; c++)
							pk[c] = std::max(pk[c], peak[c] * vol);
					}
					if (offset) /* sound starting inside the tick: soft start */
						for (size_t i = 0; i < kEdge && offset + i < N; i++)
							for (auto &c : cur)
								c[offset + i] *= (float)(i + 1) / kEdge;
				}
			}
		}
		if (in.tap)
			in.tap->Push(tapBuf[0].data(), tapBuf[1].data(), N);
		if (debugging)
			dbg.push_back({obs_source_get_name(in.source), offset, startGain, g, cur[0][0],
				       cur[0][N - 1], pending, present});

		/* 2. the held (previous) tick goes out now, faded at the edges of the sound */
		for (auto &h : in.held)
			if (h.size() != N)
				h.assign(N, 0.0f);
		const bool outPresent = in.heldPresent;
		if (outPresent && !in.beforePresent)
			for (size_t i = 0; i < kEdge; i++)
				for (auto &h : in.held)
					h[i] *= (float)(i + 1) / kEdge;
		if (outPresent && !present)
			for (size_t i = 0; i < kEdge; i++)
				for (auto &h : in.held)
					h[N - kEdge + i] *= 1.0f - (float)(i + 1) / kEdge;
		std::swap(in.held[0], cur[0]);
		std::swap(in.held[1], cur[1]);
		/* the gains go with their tick: out the ones held, keep this tick's */
		float outAuto[N], outScr0[kMaxBuses], outScr1[kMaxBuses];
		if (in.heldAuto.size() != N)
			in.heldAuto.assign(N, 0.0f);
		std::memcpy(outAuto, in.heldAuto.data(), sizeof(outAuto));
		std::memcpy(in.heldAuto.data(), autoG, sizeof(outAuto));
		std::memcpy(outScr0, in.heldScr0, sizeof(outScr0));
		std::memcpy(outScr1, in.heldScr1, sizeof(outScr1));
		std::memcpy(in.heldScr0, scr0, sizeof(scr0));
		std::memcpy(in.heldScr1, scr1, sizeof(scr1));
		/* cur = the tick that goes out, held = this tick (for the next call) */
		in.beforePresent = outPresent;
		in.heldPresent = present;
		in.panNow = in.pan;
		float send0[kMaxBuses]; /* send levels to the buses, ramped over the tick */
		std::memcpy(send0, in.sendNow, sizeof(send0));
		std::memcpy(in.sendNow, in.send, sizeof(send0));
		if (!outPresent)
			continue;

		/* with a gain per sample (automix, screen buses) */
		auto addG = [&](float *const *dst, size_t count, const float *gain) {
			for (size_t c = 0; c < count; c++) {
				if (!dst[c])
					continue;
				const float *src = cur[c < 2 ? c : 1].data();
				for (size_t i = 0; i < N; i++)
					dst[c][i] += src[i] * gain[i];
			}
		};
		const bool isCall = obs_source_get_unversioned_id(in.source) && std::strcmp(obs_source_get_unversioned_id(in.source), kCallSourceId) == 0;
		if (wantRef && isCall) {
			float *d[2] = {callsRef.ch[0], callsRef.ch[1]};
			addG(d, 2, outAuto);
		}
		auto minusIt = minusBuses.find(in.source);
		float busG[N];
		for (int b = 0; b < kMaxBuses; b++) {
			const bool viaRoute = (in.routes & (1u << b)) != 0;
			const bool viaScreen = outScr0[b] > 0.0f || outScr1[b] > 0.0f;
			if (!viaRoute && !viaScreen)
				continue;
			float b0 = 0.0f, b1 = 0.0f; /* the bus ducked by a call while its guest talks */
			if (viaRoute) {
				calls.BusRamp(b, in.source, &b0, &b1);
				b0 *= send0[b];
				b1 *= in.send[b];
			}
			for (size_t i = 0; i < N; i++) {
				const float k = (float)(i + 1) / (float)N;
				const float r = viaRoute ? outAuto[i] * (b0 + (b1 - b0) * k) : 0.0f;
				const float s = viaScreen ? outScr0[b] + (outScr1[b] - outScr0[b]) * k : 0.0f;
				busG[i] = std::max(r, s);
			}
			/* a bus that cancels the echo: everything but the calls into its part apart (cleaned below) */
			Tick &dst = busAec[b] && !isCall ? busPre[b] : buses[b];
			float *d[2] = {dst.ch[0], dst.ch[1]};
			addG(d, 2, busG);
			if (minusIt != minusBuses.end()) { /* the same part, kept apart for the mix-minus */
				float *dm[2] = {minusIt->second[b].ch[0], minusIt->second[b].ch[1]};
				addG(dm, 2, busG);
			}
		}
		for (const std::string &id : in.sinks) {
			auto it = sinkMix.find(id);
			if (it == sinkMix.end())
				continue;
			float *d[2] = {it->second.ch[0], it->second.ch[1]};
			addG(d, 2, outAuto);
		}
	}

	/* the buses that cancel the echo: the guests' voices (complete for this tick) out of their part apart, then into
	 * the bus, where the calls themselves already are */
	if (wantRef)
		aec::FeedRef(aec::kCallsRef, callsRef.ch[0], callsRef.ch[1], N, (double)sampleRate);
	for (int b = 0; b < kMaxBuses; b++)
		if (busAec[b]) {
			float *planes[2] = {busPre[b].ch[0], busPre[b].ch[1]};
			busAec[b]->Process(planes, 2, N, (double)sampleRate);
			for (size_t c = 0; c < 2; c++)
				for (size_t i = 0; i < N; i++)
					buses[b].ch[c][i] += busPre[b].ch[c][i];
		}

	/* 3. each bus: its processing (gain, gate, EQ, compressor, limiter - fx::Chain), level and mute
	 * (ramped within the tick: no click), bus meters, then the bus into its libobs mix (stream,
	 * recording track). Everything the bus feeds below (devices, calls, headphones) takes it from here. */
	uint32_t allCalls = 0;
	/* the bus sums before processing (what the mix-minus of a call starts from) */
	static thread_local Tick rawBus[kMaxBuses];
	float busG0[kMaxBuses], busG1[kMaxBuses];
	bool anyMinus = false;
	for (auto &[id, sk] : sinks_)
		anyMinus = anyMinus || !sk.minus.empty();
	if (anyMinus)
		for (int b = 0; b < kMaxBuses; b++)
			rawBus[b] = buses[b];
	/* A..G first: a bus with «M» is summed into the Мастер bus after its own fader */
	static constexpr int kOrder[kMaxBuses] = {1, 2, 3, 4, 5, 6, 7, 0};
	for (int b : kOrder) {
		BusState &bs = busState_[b];
		Tick &t = buses[b];
		{
			float *planes[2] = {t.ch[0], t.ch[1]};
			busFx_[b]->Process(planes, 2, N, (double)sampleRate);
		}
		const float target = bs.mute ? 0.0f : bs.level;
		const float g0 = bs.gain;
		busG0[b] = g0;
		busG1[b] = target;
		if (g0 != 1.0f || target != 1.0f)
			for (size_t i = 0; i < N; i++) {
				const float g = g0 + (target - g0) * (float)(i + 1) / (float)N;
				t.ch[0][i] *= g;
				t.ch[1][i] *= g;
			}
		bs.gain = target;
		for (size_t c = 0; c < 2; c++)
			for (size_t i = 0; i < N; i++)
				bs.peak[c] = std::max(bs.peak[c], std::fabs(t.ch[c][i]));
		if (bs.allCalls)
			allCalls |= 1u << b;
		if (b > 0 && bs.toMaster)
			for (size_t c = 0; c < 2; c++)
				for (size_t i = 0; i < N; i++)
					buses[0].ch[c][i] += t.ch[c][i];
		if (!bs.toOutput || b >= kOutputMixes || !(mixers & (1u << b)))
			continue;
		for (size_t c = 0; c < channels; c++)
			if (float *dst = out->output[b].data[c]) {
				const float *src = t.ch[c < 2 ? c : 1];
				for (size_t i = 0; i < N; i++)
					dst[i] += src[i];
			}
	}
	/* echo cancellation (aec.hpp): each bus as it goes out, and the call guests' voices, for the inputs that cancel them */
	if (wantRef) {
		for (int b = 0; b < kMaxBuses; b++)
			aec::FeedRef(aec::BusRef(b), buses[b].ch[0], buses[b].ch[1], N, (double)sampleRate);
	}

	/* Mix-minus of a sink (a call's return): the buses rebuilt without its excluded inputs. The bus
	 * processing is not linear (compressor, limiter, gate), so «processed bus minus the guest» would
	 * leave the guest in: each such sink runs every bus again from its sum without the excluded
	 * inputs, through its own copy of the bus processing (the same settings, its own state), then the
	 * bus level, and a bus with «M» into its Мастер - exactly the program as if the guest were not in it. */
	static thread_local Tick freeBus[kMaxBuses];
	/* every bus a sink gets is crossfaded (kSinkFadeMs): a bus switched on / off, or the mix-minus
	 * switched, never clicks in the sink (a guest's return changed during the call) */
	const float fadeStep = (float)N / std::max(1.0f, (float)sampleRate * kSinkFadeMs / 1000.0f);
	auto approach = [fadeStep](float g, float target) {
		return g < target ? std::min(target, g + fadeStep) : std::max(target, g - fadeStep);
	};
	auto addRamped = [N](Tick &to, const Tick &from, float g0, float g1) {
		if (g0 <= 0.0f && g1 <= 0.0f)
			return;
		for (size_t i = 0; i < N; i++) {
			const float g = g0 + (g1 - g0) * (float)(i + 1) / (float)N;
			to.ch[0][i] += from.ch[0][i] * g;
			to.ch[1][i] += from.ch[1][i] * g;
		}
	};
	for (auto &[id, sk] : sinks_) {
		if (sk.minus.empty())
			continue;
		uint32_t want = sk.buses;
		if (id.rfind(kCallSinkPrefix, 0) == 0)
			want |= allCalls;
		bool needed = false;
		for (int b = 0; b < kMaxBuses; b++)
			needed = needed || sk.gMinus[b] > 0.0f || (sk.minusOn && (want & (1u << b)));
		if (!needed)
			continue;
		for (int b : kOrder) {
			Tick &f = freeBus[b];
			f = rawBus[b];
			if (b == 0) /* Мастер's own sum: the processed buses with «M» left it out until now */
				for (int sub = 1; sub < kMaxBuses; sub++)
					if (busState_[sub].toMaster)
						for (size_t c = 0; c < 2; c++)
							for (size_t i = 0; i < N; i++)
								f.ch[c][i] += freeBus[sub].ch[c][i];
			for (obs_source_t *m : sk.minus) {
				auto it = minusBuses.find(m);
				if (it == minusBuses.end())
					continue;
				for (size_t c = 0; c < 2; c++)
					for (size_t i = 0; i < N; i++)
						f.ch[c][i] -= it->second[b].ch[c][i];
			}
			if (!sk.minusFx[b])
				sk.minusFx[b] = busFx_[b]->NewProcessor();
			float *planes[2] = {f.ch[0], f.ch[1]};
			fx::Chain::Run(*sk.minusFx[b], planes, 2, N, (double)sampleRate);
			const float g0 = busG0[b], g1 = busG1[b];
			if (g0 != 1.0f || g1 != 1.0f)
				for (size_t i = 0; i < N; i++) {
					const float g = g0 + (g1 - g0) * (float)(i + 1) / (float)N;
					f.ch[0][i] *= g;
					f.ch[1][i] *= g;
				}
		}
		Tick &t = sinkMix[id];
		for (int b = 0; b < kMaxBuses; b++) {
			const float g0 = sk.gMinus[b];
			const float g1 = approach(g0, sk.minusOn && (want & (1u << b)) ? 1.0f : 0.0f);
			addRamped(t, freeBus[b], g0, g1);
			sk.gMinus[b] = g1;
		}
	}

	bool anySolo = anyPfl;
	for (const BusState &bs : busState_)
		anySolo = anySolo || bs.solo;

	/* 4. devices: their direct inputs plus the buses sent to them, one tick each (also when silent,
	 * so the device timeline never stops). The PFL device hears only PFL while any PFL is on. */
	for (auto &[id, s] : sinks_) {
		Tick &t = sinkMix[id];
		uint32_t mask = s.buses;
		if (id.rfind(kCallSinkPrefix, 0) == 0)
			mask |= allCalls;
		/* the buses as they are (a sink with its mix-minus on got them above, without those inputs) */
		const bool minusActive = !s.minus.empty() && s.minusOn;
		for (int b = 0; b < kMaxBuses; b++) {
			const float g0 = s.gPlain[b];
			const float g1 = approach(g0, !minusActive && (mask & (1u << b)) ? 1.0f : 0.0f);
			addRamped(t, buses[b], g0, g1);
			s.gPlain[b] = g1;
		}
		if (s.minus.empty())
			for (float &g : s.gMinus)
				g = 0.0f;
		if (id != pflSink_) {
			if (s.sink) {
				s.sink->TickTime(timestamp);
				s.sink->Push(t.ch[0], t.ch[1], N);
			}
			if (aec::AnyRefWanted()) /* what this device plays: an echo reference */
				aec::FeedRef(aec::DeviceRef(id), t.ch[0], t.ch[1], N, (double)sampleRate);
			continue;
		}
		/* the headphones: while anything is soloed, only the soloed inputs and buses; otherwise
		 * what is routed to the device plus its source (Мастер by default); then their level */
		static thread_local Tick hp;
		if (anySolo) {
			hp = pfl;
			for (int b = 0; b < kMaxBuses; b++)
				if (busState_[b].solo)
					for (size_t c = 0; c < 2; c++)
						for (size_t i = 0; i < N; i++)
							hp.ch[c][i] += buses[b].ch[c][i];
		} else {
			hp = t;
			if (monitorBus_ >= 0 && !(mask & (1u << monitorBus_)))
				for (size_t c = 0; c < 2; c++)
					for (size_t i = 0; i < N; i++)
						hp.ch[c][i] += buses[monitorBus_].ch[c][i];
		}
		const float h0 = hpGain_;
		for (size_t i = 0; i < N; i++) {
			const float g = h0 + (hpLevel_ - h0) * (float)(i + 1) / (float)N;
			for (size_t c = 0; c < 2; c++) {
				hp.ch[c][i] *= g;
				hpPeak_[c] = std::max(hpPeak_[c], std::fabs(hp.ch[c][i]));
			}
		}
		hpGain_ = hpLevel_;
		if (s.sink)
			s.sink->Push(hp.ch[0], hp.ch[1], N);
		if (aec::AnyRefWanted()) { /* what the headphones / monitoring device plays: an echo reference */
			aec::FeedRef(aec::kHeadphonesRef, hp.ch[0], hp.ch[1], N, (double)sampleRate);
			aec::FeedRef(aec::DeviceRef(id), hp.ch[0], hp.ch[1], N, (double)sampleRate);
		}
	}

	if (debugging && (mixers & 1u) && out->output[0].data[0]) {
		const float *m = out->output[0].data[0];
		float last = g_debugLast;
		for (size_t i = 0; i < N; i++) {
			if (std::fabs(m[i] - last) > g_debugStep.load()) {
				blog(LOG_INFO, "[MyOBS audio debug] step %.4f -> %.4f at sample %zu", last, m[i], i);
				for (const Dbg &d : dbg)
					blog(LOG_INFO, "[MyOBS audio debug]   %s: offset %zu, gain %.3f -> %.3f, first %.4f last %.4f%s%s",
					     d.name, d.offset, d.g0, d.g1, d.first, d.last, d.pending ? " PENDING" : "",
					     d.present ? "" : " absent");
				break;
			}
			last = m[i];
		}
		g_debugLast = m[N - 1];
	}
	if (!timestamp)
		return false;
	lastTs_ = timestamp;
	*tsOut = timestamp;
	return true;
}

} // namespace myobs
