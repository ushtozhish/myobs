#include "calls.hpp"

#include "audiobus.hpp"
#include "drift.hpp"

#include <media-io/audio-io.h>
#include <util/platform.h>

#include <atomic>

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstring>
#include <random>

namespace myobs {

namespace {

/* What the router sends to a call (its buses) -> the return feed's own audio output (opus encoder).
 * The router pushes one tick at a time on the engine audio thread; the return audio output pulls on
 * its own thread: a drift buffer between them. */
class ReturnSink : public AudioSink {
public:
	DriftBuffer buffer{60.0};
	std::atomic<float> peak{0.0f};
	void Push(const float *l, const float *r, size_t frames) override
	{
		buffer.Push(l, r, frames);
		float p = 0.0f;
		for (size_t i = 0; i < frames; i++)
			p = std::max(p, std::max(std::fabs(l ? l[i] : 0.0f), std::fabs(r ? r[i] : 0.0f)));
		peak.store(p, std::memory_order_relaxed);
	}
	static bool Input(void *param, uint64_t startTs, uint64_t, uint64_t *newTs, uint32_t,
			  struct audio_output_data *mixes)
	{
		auto *self = static_cast<ReturnSink *>(param);
		static thread_local std::vector<float> inter;
		inter.resize(AUDIO_OUTPUT_FRAMES * 2);
		self->buffer.Pull(inter.data(), AUDIO_OUTPUT_FRAMES);
		float *l = mixes[0].data[0], *r = mixes[0].data[1];
		for (size_t i = 0; i < AUDIO_OUTPUT_FRAMES; i++) {
			if (l)
				l[i] = inter[2 * i];
			if (r)
				r[i] = inter[2 * i + 1];
		}
		*newTs = startTs;
		return true;
	}
};

} // namespace

struct Calls::Call {
	obs_source_t *source = nullptr; // identity only; valid between Attach and Detach
	AudioBus *bus = nullptr;
	std::string sinkId;
	std::shared_ptr<ReturnSink> sink = std::make_shared<ReturnSink>();
	audio_t *audio = nullptr; // the return feed's audio output, opened on first use
	bool returnRunning = false;
	bool returnWanted = false;
	std::string returnError;
	CallDuck duck;                   // duck.inputs unused here: weak list below
	std::vector<obs_weak_source_t *> duckInputs;
	CallReturn ret;
	float peakDb = -INFINITY;
	uint64_t peakNs = 0;
	uint64_t lastAboveNs = 0;
	float prevDb = 0.0f; // duck gain at the start of the tick (dB, <= 0)
	float curDb = 0.0f;  // at the end of the tick

	~Call()
	{
		for (obs_weak_source_t *w : duckInputs)
			obs_weak_source_release(w);
		if (audio)
			audio_output_close(audio);
	}
};

namespace {

float DbToLin(float db)
{
	return db <= -96.0f ? 0.0f : std::pow(10.0f, db / 20.0f);
}

std::string Setting(obs_source_t *call, const char *key)
{
	obs_data_t *s = obs_source_get_settings(call);
	std::string v = s ? obs_data_get_string(s, key) : "";
	obs_data_release(s);
	const auto b = v.find_first_not_of(" \t\r\n");
	const auto e = v.find_last_not_of(" \t\r\n");
	return b == std::string::npos ? std::string() : v.substr(b, e - b + 1);
}

std::string UrlEncode(const std::string &v)
{
	static const char hex[] = "0123456789ABCDEF";
	std::string out;
	for (unsigned char c : v) {
		if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
			out += (char)c;
		} else {
			out += '%';
			out += hex[c >> 4];
			out += hex[c & 15];
		}
	}
	return out;
}

bool HasWeak(const std::vector<obs_weak_source_t *> &list, obs_source_t *s)
{
	for (obs_weak_source_t *w : list)
		if (obs_weak_source_references_source(w, s))
			return true;
	return false;
}

} // namespace

Calls &Calls::Get()
{
	static Calls calls;
	return calls;
}

bool Calls::IsCall(obs_source_t *source)
{
	const char *id = source ? obs_source_get_unversioned_id(source) : nullptr;
	return id && std::strcmp(id, kCallSourceId) == 0;
}

Calls::Call *Calls::Find(obs_source_t *call)
{
	for (auto &c : calls_)
		if (c->source == call)
			return c.get();
	return nullptr;
}

const Calls::Call *Calls::Find(obs_source_t *call) const
{
	for (auto &c : calls_)
		if (c->source == call)
			return c.get();
	return nullptr;
}

void Calls::Attach(obs_source_t *call, AudioBus *bus)
{
	if (!call)
		return;
	Call *c = nullptr;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (Find(call))
			return;
		calls_.push_back(std::make_unique<Call>());
		c = calls_.back().get();
		c->source = call;
		c->bus = bus;
		c->sinkId = SinkId(call);
	}
	obs_source_add_audio_capture_callback(call, OnAudio, c);
	if (bus)
		bus->AddSink(c->sinkId, c->sink);
	blog(LOG_INFO, "[MyOBS call] %s: call input «%s» ready, guest link: %s", StreamId(call).c_str(),
	     obs_source_get_name(call), GuestLink(call, {}).c_str());
}

std::string Calls::SinkId(obs_source_t *call)
{
	return std::string(kCallSinkPrefix) + StreamId(call);
}

obs_source_t *Calls::CallForSink(const std::string &sinkId) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	for (auto &c : calls_)
		if (c->sinkId == sinkId)
			return c->source;
	return nullptr;
}

void Calls::Detach(obs_source_t *call)
{
	if (!call)
		return;
	Call *c = nullptr;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		c = Find(call);
	}
	if (!c)
		return;
	/* outside our lock: libobs holds its callback mutex while OnAudio takes ours. After this no
	 * callback runs with `c`. */
	obs_source_remove_audio_capture_callback(call, OnAudio, c);
	StopReturn(*c);
	if (c->bus)
		c->bus->RemoveSink(c->sinkId);
	std::lock_guard<std::mutex> lock(mutex_);
	calls_.erase(std::remove_if(calls_.begin(), calls_.end(),
				    [call](const std::unique_ptr<Call> &x) { return x->source == call; }),
		     calls_.end());
}

std::vector<obs_source_t *> Calls::List() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<obs_source_t *> out;
	for (auto &c : calls_)
		out.push_back(c->source);
	return out;
}

void Calls::OnAudio(void *param, obs_source_t *, const struct audio_data *data, bool muted)
{
	auto *c = static_cast<Call *>(param);
	if (!c || !data)
		return;
	float peak = 0.0f;
	if (!muted) {
		for (size_t ch = 0; ch < MAX_AV_PLANES; ch++) {
			const float *p = reinterpret_cast<const float *>(data->data[ch]);
			if (!p)
				continue;
			for (uint32_t i = 0; i < data->frames; i++)
				peak = std::max(peak, std::fabs(p[i]));
		}
	}
	const float db = peak > 0.0f ? 20.0f * std::log10(peak) : -INFINITY;
	const uint64_t now = os_gettime_ns();
	Calls &self = Get();
	std::lock_guard<std::mutex> lock(self.mutex_);
	/* the Call may be gone only after the callback was removed, so `c` is valid here */
	if (now - c->peakNs > 300000000ULL || db > c->peakDb) {
		c->peakDb = db;
		c->peakNs = now;
	}
	if (db > c->duck.thresholdDb)
		c->lastAboveNs = now;
}

void Calls::SetDuck(obs_source_t *call, const CallDuck &duck)
{
	std::lock_guard<std::mutex> lock(mutex_);
	Call *c = Find(call);
	if (!c)
		return;
	c->duck = duck;
	c->duck.depthDb = std::clamp(duck.depthDb, 0.0f, 60.0f);
	c->duck.attackMs = std::max<uint32_t>(1, duck.attackMs);
	c->duck.releaseMs = std::max<uint32_t>(1, duck.releaseMs);
	c->duck.inputs.clear();
	for (obs_weak_source_t *w : c->duckInputs)
		obs_weak_source_release(w);
	c->duckInputs.clear();
	for (obs_source_t *s : duck.inputs)
		if (s && s != call)
			c->duckInputs.push_back(obs_source_get_weak_source(s));
	blog(LOG_INFO, "[MyOBS call] %s: ducking %s (threshold %.0f dB, depth %.0f dB, attack %u ms, hold %u ms, "
		       "release %u ms, %zu inputs, buses 0x%x)",
	     StreamId(call).c_str(), duck.enabled ? "on" : "off", duck.thresholdDb, duck.depthDb, duck.attackMs,
	     duck.holdMs, duck.releaseMs, c->duckInputs.size(), duck.buses);
}

CallDuck Calls::Duck(obs_source_t *call) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Call *c = Find(call);
	if (!c)
		return {};
	CallDuck d = c->duck;
	d.inputs.clear();
	for (obs_weak_source_t *w : c->duckInputs) {
		obs_source_t *s = obs_weak_source_get_source(w);
		if (s) {
			d.inputs.push_back(s); /* not referenced, as documented */
			obs_source_release(s);
		}
	}
	return d;
}

float Calls::GuestPeakDb(obs_source_t *call) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Call *c = Find(call);
	if (!c || os_gettime_ns() - c->peakNs > 1000000000ULL)
		return -INFINITY;
	return c->peakDb;
}

bool Calls::Talking(obs_source_t *call) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Call *c = Find(call);
	return c && c->lastAboveNs && os_gettime_ns() - c->lastAboveNs < (uint64_t)c->duck.holdMs * 1000000ULL + 50000000ULL;
}

float Calls::DuckGain(obs_source_t *input) const
{
	float g0 = 1.0f, g1 = 1.0f;
	InputRamp(input, &g0, &g1);
	return g1;
}

void Calls::BeginTick(uint64_t tickNs)
{
	std::lock_guard<std::mutex> lock(mutex_);
	const uint64_t now = os_gettime_ns();
	const float dtMs = (float)tickNs / 1000000.0f;
	for (auto &c : calls_) {
		c->prevDb = c->curDb;
		const CallDuck &d = c->duck;
		const bool talking = d.enabled && c->lastAboveNs &&
				     now - c->lastAboveNs < (uint64_t)d.holdMs * 1000000ULL + tickNs;
		const float target = talking ? -d.depthDb : 0.0f;
		/* switched off: back to 0 dB with the release time */
		if (c->curDb > target)
			c->curDb = std::max(target, c->curDb - std::max(d.depthDb, 1.0f) * dtMs / (float)d.attackMs);
		else if (c->curDb < target)
			c->curDb = std::min(target, c->curDb + std::max(d.depthDb, 1.0f) * dtMs / (float)d.releaseMs);
	}
	lastTickNs_ = now;
}

void Calls::InputRamp(obs_source_t *input, float *g0, float *g1) const
{
	*g0 = *g1 = 1.0f;
	std::lock_guard<std::mutex> lock(mutex_);
	for (auto &c : calls_) {
		if (c->source == input || (c->prevDb == 0.0f && c->curDb == 0.0f))
			continue;
		if (!HasWeak(c->duckInputs, input))
			continue;
		*g0 *= DbToLin(c->prevDb);
		*g1 *= DbToLin(c->curDb);
	}
}

void Calls::BusRamp(int bus, obs_source_t *input, float *g0, float *g1) const
{
	*g0 = *g1 = 1.0f;
	if (bus < 0 || bus >= 32)
		return;
	std::lock_guard<std::mutex> lock(mutex_);
	bool inputIsCall = false;
	for (auto &c : calls_)
		if (c->source == input)
			inputIsCall = true;
	if (inputIsCall) /* guests are never ducked by a bus ducking (they are the ones talking) */
		return;
	for (auto &c : calls_) {
		if (!(c->duck.buses & (1u << bus)) || (c->prevDb == 0.0f && c->curDb == 0.0f))
			continue;
		if (HasWeak(c->duckInputs, input)) /* already ducked as an input */
			continue;
		*g0 *= DbToLin(c->prevDb);
		*g1 *= DbToLin(c->curDb);
	}
}

void Calls::SetReturn(obs_source_t *call, const CallReturn &r)
{
	Call *c = nullptr;
	bool restart = false;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		c = Find(call);
		if (!c)
			return;
		restart = c->returnRunning && c->ret.video != r.video;
		c->ret = r;
	}
	if (restart) {
		StopReturn(*c);
		StartReturn(*c, nullptr);
	}
}

CallReturn Calls::Return(obs_source_t *call) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Call *c = Find(call);
	return c ? c->ret : CallReturn{};
}

uint32_t Calls::ReturnBuses(obs_source_t *call) const
{
	AudioBus *bus = nullptr;
	std::string id;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		const Call *c = Find(call);
		if (!c || !c->bus)
			return 0;
		bus = c->bus;
		id = c->sinkId;
	}
	uint32_t mask = 0;
	for (int b = 0; b < kMaxBuses; b++)
		if (bus->BusToSink(b, id) || bus->BusToAllCalls(b))
			mask |= 1u << b;
	return mask;
}

bool Calls::StartReturn(Call &c, std::string *error)
{
	if (!c.audio) {
		obs_audio_info oai = {};
		obs_get_audio_info(&oai);
		audio_output_info info = {};
		info.name = "MyOBS call return";
		info.samples_per_sec = oai.samples_per_sec ? oai.samples_per_sec : 48000;
		info.format = AUDIO_FORMAT_FLOAT_PLANAR;
		info.speakers = SPEAKERS_STEREO;
		info.input_callback = ReturnSink::Input;
		info.input_param = c.sink.get();
		if (audio_output_open(&c.audio, &info) != AUDIO_OUTPUT_SUCCESS) {
			c.audio = nullptr;
			c.returnError = "audio output";
			if (error)
				*error = c.returnError;
			return false;
		}
	}
	proc_handler_t *ph = obs_source_get_proc_handler(c.source);
	calldata_t cd = {};
	calldata_set_string(&cd, "stream_id", ReturnStreamId(c.source).c_str());
	calldata_set_int(&cd, "mixer", 0);
	calldata_set_bool(&cd, "video", c.ret.video);
	calldata_set_ptr(&cd, "audio", c.audio);
	const bool ok = proc_handler_call(ph, "myobs_return_start", &cd) && calldata_bool(&cd, "ok");
	const char *e = calldata_string(&cd, "error");
	calldata_free(&cd);
	std::lock_guard<std::mutex> lock(mutex_);
	c.returnRunning = ok;
	c.returnError = ok ? std::string() : (e && *e ? e : "the call input has no return feed");
	if (error)
		*error = c.returnError;
	return ok;
}

void Calls::StopReturn(Call &c)
{
	bool running = false;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		running = c.returnRunning;
		c.returnRunning = false;
	}
	if (!running)
		return;
	calldata_t cd = {};
	proc_handler_call(obs_source_get_proc_handler(c.source), "myobs_return_stop", &cd);
	calldata_free(&cd);
}

void Calls::Update()
{
	for (obs_source_t *call : List()) {
		const bool want = ReturnBuses(call) != 0;
		Call *c = nullptr;
		bool running = false, wanted = false;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			c = Find(call);
			if (!c)
				continue;
			running = c->returnRunning;
			wanted = c->returnWanted;
			c->returnWanted = want;
		}
		if (want && !running && !wanted) /* one attempt per switch-on; a failure stays reported */
			StartReturn(*c, nullptr);
		else if (!want && running)
			StopReturn(*c);
	}
}

bool Calls::ReturnRunning(obs_source_t *call, std::string *error) const
{
	bool running = false;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		const Call *c = Find(call);
		if (!c)
			return false;
		running = c->returnRunning;
		if (error)
			*error = c->returnError;
	}
	if (!running)
		return false;
	calldata_t cd = {};
	if (proc_handler_call(obs_source_get_proc_handler(call), "myobs_return_status", &cd)) {
		running = calldata_bool(&cd, "running");
		const char *e = calldata_string(&cd, "error");
		if (error && e && *e)
			*error = e;
	}
	calldata_free(&cd);
	return running;
}

double Calls::ReturnPeak(obs_source_t *call) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Call *c = Find(call);
	return c ? c->sink->peak.load(std::memory_order_relaxed) : 0.0;
}

CallStatus Calls::Status(obs_source_t *call)
{
	CallStatus st;
	calldata_t cd = {};
	if (call && proc_handler_call(obs_source_get_proc_handler(call), "myobs_call_status", &cd)) {
		st.known = true;
		st.running = calldata_bool(&cd, "running");
		st.signaling = calldata_bool(&cd, "signaling");
		st.guest = calldata_bool(&cd, "guest");
		st.videoFrames = calldata_int(&cd, "video_frames");
		st.audioFrames = calldata_int(&cd, "audio_frames");
		st.width = (int)calldata_int(&cd, "width");
		st.height = (int)calldata_int(&cd, "height");
		const char *e = calldata_string(&cd, "event");
		st.event = e ? e : "";
	}
	calldata_free(&cd);
	return st;
}

std::string Calls::StreamId(obs_source_t *call)
{
	return call ? Setting(call, "stream_id") : std::string();
}

std::string Calls::ReturnStreamId(obs_source_t *call)
{
	const std::string id = StreamId(call);
	return id.empty() ? id : id + "_r";
}

std::string Calls::GuestLink(obs_source_t *call, const CallReturn &r)
{
	const std::string id = StreamId(call);
	if (id.empty())
		return {};
	/* the guest publishes his camera and microphone under the call's stream id; &webcam: no screen
	 * share choice on the guest page */
	std::string link = "https://vdo.ninja/?push=" + UrlEncode(id) + "&webcam";
	const std::string room = Setting(call, "room_id");
	if (!room.empty())
		link += "&room=" + UrlEncode(room);
	/* same parameters the plugin puts into its own links (vdoninja-utils.cpp buildViewerPageUrl) */
	const std::string pw = Setting(call, "password");
	if (!pw.empty())
		link += "&password=" + UrlEncode(pw);
	const std::string salt = Setting(call, "salt");
	if (!salt.empty() && salt != "vdo.ninja")
		link += "&salt=" + UrlEncode(salt);
	std::string wss = Setting(call, "wss_host");
	std::string norm = wss;
	std::transform(norm.begin(), norm.end(), norm.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
	if (!norm.empty() && norm.back() == '/')
		norm.pop_back();
	if (!wss.empty() && norm != "wss://wss.vdo.ninja" && norm != "wss://wss.vdo.ninja:443")
		link += "&wss2=" + UrlEncode(wss);
	/* the same page also plays the return feed (two-way: push + view in one tab keeps echo
	 * cancellation working); without return video the page asks for sound only */
	link += "&view=" + UrlEncode(ReturnStreamId(call));
	if (!r.video)
		link += "&novideo";
	return link;
}

std::string Calls::NewStreamId()
{
	static const char kChars[] = "abcdefghijkmnpqrstuvwxyz23456789";
	std::random_device rd;
	std::mt19937 gen(rd());
	std::uniform_int_distribution<int> pick(0, (int)sizeof(kChars) - 2);
	std::string id = "myobs";
	for (int i = 0; i < 8; i++)
		id += kChars[pick(gen)];
	return id;
}

} // namespace myobs
