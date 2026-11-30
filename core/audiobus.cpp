#include "audiobus.hpp"

#include <util/platform.h>
#include <util/util_uint64.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

namespace myobs {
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
std::map<obs_source_t *, float> g_peaks;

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

float AudioBus::TakeInputPeak(obs_source_t *input)
{
	std::lock_guard<std::mutex> lock(g_peakMutex);
	auto it = g_peaks.find(input);
	if (it == g_peaks.end())
		return 0.0f;
	const float p = it->second;
	it->second = 0.0f;
	return p;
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
	const bool picture = in.source == program_ || in.source == incoming_;
	const float target = (!in.afv || picture) ? 1.0f : 0.0f;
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
			}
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

bool AudioBus::BusToSink(int bus, const std::string &id) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	auto it = sinks_.find(id);
	return it != sinks_.end() && bus >= 0 && bus < kMaxBuses && (it->second.buses & (1u << bus));
}

void AudioBus::SetAutoLevel(obs_source_t *input, float level, uint32_t rampMs, bool fromSilence)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (Input *in = Find(input)) {
		if (fromSilence)
			in->autoGain = 0.0f;
		in->autoTarget = std::max(0.0f, level);
		const double samples = std::max(1.0, (double)rampMs * 48.0);
		in->autoStep = (float)(std::max(1e-6, (double)std::fabs(in->autoTarget - in->autoGain)) / samples);
		if (rampMs == 0)
			in->autoGain = in->autoTarget;
	}
}

float AudioBus::AutoLevel(obs_source_t *input) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Input *in = Find(input);
	return in ? in->autoGain : 0.0f;
}

float AudioBus::MixGain(obs_source_t *input) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Input *in = Find(input);
	return in ? in->gain * in->autoGain : 1.0f; /* not in the router: the meter shows the raw level */
}

void AudioBus::SetPicture(obs_source_t *program, obs_source_t *incoming, uint32_t rampMs)
{
	std::lock_guard<std::mutex> lock(mutex_);
	program_ = program;
	incoming_ = incoming;
	for (Input &in : inputs_)
		Retarget(in, rampMs, 48000);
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

	/* buses wanted by devices, and the per-device mixes */
	uint32_t busesForSinks = 0;
	for (auto &[id, s] : sinks_)
		busesForSinks |= s.buses;
	static thread_local Tick buses[kMaxBuses];
	static thread_local std::map<std::string, Tick> sinkMix;
	for (int b = 0; b < kMaxBuses; b++)
		if (busesForSinks & (1u << b))
			buses[b].Clear();
	for (auto &[id, s] : sinks_)
		sinkMix[id].Clear();

	float gains[N];
	static thread_local obs_source_audio_mix mix;
	static thread_local std::vector<float> cur[2];
	for (Input &in : inputs_) {
		/* gains of this tick: AFV/picture ramp and automation ramp */
		float g = in.gain;
		for (size_t i = 0; i < N; i++) {
			if (g < in.target)
				g = std::min(in.target, g + in.step);
			else if (g > in.target)
				g = std::max(in.target, g - in.step);
			gains[i] = g;
		}
		const float startGain = in.gain;
		in.gain = g;
		float a = in.autoGain;
		const float startAuto = a;
		for (size_t i = 0; i < N; i++) {
			if (a < in.autoTarget)
				a = std::min(in.autoTarget, a + in.autoStep);
			else if (a > in.autoTarget)
				a = std::max(in.autoTarget, a - in.autoStep);
			gains[i] *= a;
		}
		in.autoGain = a;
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

		/* 1. this tick of the input -> held for the next call */
		for (auto &c : cur)
			c.assign(N, 0.0f);
		bool present = false;
		size_t offset = 0;
		const bool pending = obs_source_audio_pending(audioSrc);
		const bool audible = !((startGain == 0.0f && g == 0.0f) || (startAuto == 0.0f && a == 0.0f));
		if (haveSound && !pending && audible && (in.routes || !in.sinks.empty())) {
			const bool self = in.sound != nullptr; /* always at the start of the tick */
			const uint64_t t = self ? timestamp : obs_source_get_audio_timestamp(in.source);
			if (t && t >= timestamp) {
				offset = (size_t)util_mul_div64(t - timestamp, sampleRate, 1000000000ULL);
				if (offset < N) {
					/* the input's own sound (fader applied) is in mix 0, which is always prepared */
					obs_source_get_audio_mix(audioSrc, &mix);
					for (size_t c = 0; c < ch; c++) {
						const float *src = mix.output[0].data[c];
						if (!src)
							continue;
						for (size_t i = 0; i + offset < N; i++)
							cur[c][offset + i] = src[i] * gains[i];
					}
					if (ch == 1)
						cur[1] = cur[0];
					present = true;
					if (self) {
						float peak = 0.0f;
						for (size_t c = 0; c < ch; c++)
							if (const float *src = mix.output[0].data[c])
								for (size_t i = 0; i < N; i++)
									peak = std::max(peak, std::fabs(src[i]));
						std::lock_guard<std::mutex> pl(g_peakMutex);
						float &pk = g_peaks[in.source];
						pk = std::max(pk, peak * vol);
					}
					if (offset) /* sound starting inside the tick: soft start */
						for (size_t i = 0; i < kEdge && offset + i < N; i++)
							for (auto &c : cur)
								c[offset + i] *= (float)(i + 1) / kEdge;
				}
			}
		}
		if (debugging)
			dbg.push_back({obs_source_get_name(in.source), offset, startGain * startAuto, g * a, cur[0][0],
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
		/* cur = the tick that goes out, held = this tick (for the next call) */
		in.beforePresent = outPresent;
		in.heldPresent = present;
		if (!outPresent)
			continue;

		auto add = [&](float *const *dst, size_t count) {
			for (size_t c = 0; c < count; c++) {
				if (!dst[c])
					continue;
				const float *src = cur[c < 2 ? c : 1].data();
				for (size_t i = 0; i < N; i++)
					dst[c][i] += src[i];
			}
		};
		for (int b = 0; b < kMaxBuses; b++) {
			if (!(in.routes & (1u << b)))
				continue;
			if (mixers & (1u << b))
				add(out->output[b].data, channels);
			if (busesForSinks & (1u << b)) {
				float *d[2] = {buses[b].ch[0], buses[b].ch[1]};
				add(d, 2);
			}
		}
		for (const std::string &id : in.sinks) {
			auto it = sinkMix.find(id);
			if (it == sinkMix.end())
				continue;
			float *d[2] = {it->second.ch[0], it->second.ch[1]};
			add(d, 2);
		}
	}

	/* 3. devices: their direct inputs plus the buses sent to them, one tick each (also when silent,
	 * so the device timeline never stops) */
	for (auto &[id, s] : sinks_) {
		Tick &t = sinkMix[id];
		for (int b = 0; b < kMaxBuses; b++)
			if (s.buses & (1u << b))
				for (size_t c = 0; c < 2; c++)
					for (size_t i = 0; i < N; i++)
						t.ch[c][i] += buses[b].ch[c][i];
		if (s.sink)
			s.sink->Push(t.ch[0], t.ch[1], N);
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
