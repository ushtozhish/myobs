#include "calls.hpp"

#include "callformat.hpp"

#include "audiobus.hpp"
#include "drift.hpp"
#include "gputime.hpp"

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
constexpr uint32_t kReturnHeight = 720; /* lines of the picture the guest gets */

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

/* The picture of a return feed: draws what the call's return shows now (program, clean program,
 * preview, multiview, an input, nothing) through the program's resolver; rendered by the call's
 * own view (obs_view) at the canvas size. */
struct FeedLink {
	std::mutex m;
	ReturnVideo kind = ReturnVideo::Program;
	obs_weak_source_t *input = nullptr;
	int screen = 0;
	/* the call: is anyone watching its return (the guest's page)? Nobody - the picture is not drawn (no second
	 * program render, no load on the video card while the call waits for its guest). Graphics thread only. */
	obs_weak_source_t *call = nullptr;
	uint64_t checkedNs = 0;
	bool watched = true;
	gpu::Meter meter{"callreturn:"}; /* «Аналитика»: the guest's picture, what it costs */
	~FeedLink()
	{
		obs_weak_source_release(input);
		obs_weak_source_release(call);
	}
};

uint32_t CanvasWidth(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_width : 0;
}

uint32_t CanvasHeight(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_height : 0;
}

void RegisterFeed()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = "myobs_return_feed";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS call return picture"; };
	info.create = [](obs_data_t *settings, obs_source_t *) -> void * {
		return reinterpret_cast<void *>((uintptr_t)obs_data_get_int(settings, "link"));
	};
	info.destroy = [](void *data) { delete static_cast<FeedLink *>(data); };
	info.get_width = CanvasWidth;
	info.get_height = CanvasHeight;
	info.video_render = [](void *data, gs_effect_t *) {
		auto *link = static_cast<FeedLink *>(data);
		{
			const uint64_t now = os_gettime_ns();
			if (now - link->checkedNs > 500000000ULL) {
				link->checkedNs = now;
				obs_weak_source_t *weak = nullptr;
				{
					std::lock_guard<std::mutex> lock(link->m);
					weak = link->call;
					if (weak)
						obs_weak_source_addref(weak);
				}
				obs_source_t *call = weak ? obs_weak_source_get_source(weak) : nullptr;
				obs_weak_source_release(weak);
				if (call) {
					calldata_t cd = {};
					/* an older receiver without the count: always watched */
					long long viewers = 1;
					if (proc_handler_call(obs_source_get_proc_handler(call), "myobs_return_status", &cd) &&
					    calldata_get_int(&cd, "viewers", &viewers))
						link->watched = viewers > 0;
					calldata_free(&cd);
					obs_source_release(call);
				}
			}
			if (!link->watched)
				return;
		}
		ReturnVideo kind;
		obs_source_t *input = nullptr;
		int screen = 0;
		{
			std::lock_guard<std::mutex> lock(link->m);
			kind = link->kind;
			input = link->input ? obs_weak_source_get_source(link->input) : nullptr;
			screen = link->screen;
		}
		if (obs_source_t *s = Calls::Get().ResolveFeed(kind, input, screen)) {
			link->meter.Begin();
			obs_source_video_render(s);
			link->meter.End();
			obs_source_release(s);
		}
		obs_source_release(input);
	};
	obs_register_source(&info);
}

} // namespace

struct Calls::Call {
	obs_source_t *source = nullptr; // identity only; valid between Attach and Detach
	AudioBus *bus = nullptr;
	std::string sinkId;
	std::shared_ptr<ReturnSink> sink = std::make_shared<ReturnSink>();
	audio_t *audio = nullptr; // the return feed's audio output, opened on first use
	bool returnRunning = false;
	bool returnWanted = false;
	uint64_t returnStarts = 0;
	std::string returnError;
	CallDuck duck;                   // duck.inputs unused here: weak list below
	std::vector<obs_weak_source_t *> duckInputs;
	CallReturn ret;
	obs_source_t *feed = nullptr;      // myobs_return_feed (the picture), created with the first video return
	FeedLink *feedLink = nullptr;      // owned by feed
	obs_view_t *view = nullptr;        // renders feed for the return encoder while it runs
	video_t *video = nullptr;          // the view's output
	obs_source_t *activeInput = nullptr; // ReturnVideo::Input: kept active (plays, runs) while chosen
	float peakDb = -INFINITY;
	uint64_t peakNs = 0;
	uint64_t lastAboveNs = 0;
	float prevDb = 0.0f; // duck gain at the start of the tick (dB, <= 0)
	float curDb = 0.0f;  // at the end of the tick

	~Call()
	{
		if (view) {
			obs_view_remove(view);
			obs_view_set_source(view, 0, nullptr);
			obs_view_destroy(view);
		}
		obs_source_release(feed);
		if (activeInput) {
			obs_source_dec_active(activeInput);
			obs_source_release(activeInput);
		}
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
	if (IsCall(call))
		ApplyGuestFormat(call); /* the guest's picture always in the call's format (filter myobs_call_format) */
	if (bus) {
		bus->AddSink(c->sinkId, c->sink);
		bus->SetSinkMinus(c->sinkId, {call}); /* mix-minus: the guest never hears himself, whatever bus he gets */
	}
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
		ApplyFeed(*c);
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

/* mutex held: the feed shows what c.ret says; an input shown is kept active */
void Calls::ApplyFeed(Call &c)
{
	obs_source_t *want = c.ret.video && c.ret.source == ReturnVideo::Input ? c.ret.input : nullptr;
	if (want != c.activeInput) {
		if (want) {
			obs_source_get_ref(want);
			obs_source_inc_active(want);
		}
		if (c.activeInput) {
			obs_source_dec_active(c.activeInput);
			obs_source_release(c.activeInput);
		}
		c.activeInput = want;
	}
	if (!c.feedLink)
		return;
	std::lock_guard<std::mutex> lock(c.feedLink->m);
	c.feedLink->kind = c.ret.source;
	c.feedLink->screen = c.ret.screen;
	obs_weak_source_release(c.feedLink->input);
	c.feedLink->input = c.ret.input ? obs_source_get_weak_source(c.ret.input) : nullptr;
}

void Calls::SetFeedResolver(FeedResolver resolver)
{
	std::lock_guard<std::mutex> lock(resolverMutex_);
	resolver_ = std::move(resolver);
}

obs_source_t *Calls::ResolveFeed(ReturnVideo kind, obs_source_t *input, int screen)
{
	{
		std::lock_guard<std::mutex> lock(resolverMutex_);
		if (resolver_)
			return resolver_(kind, input, screen);
	}
	if (kind == ReturnVideo::Program)
		return obs_get_output_source(0);
	return kind == ReturnVideo::Input && input ? obs_source_get_ref(input) : nullptr;
}

std::string Calls::ReturnVideoName(ReturnVideo v)
{
	switch (v) {
	case ReturnVideo::Program:
		return "program";
	case ReturnVideo::Clean:
		return "clean";
	case ReturnVideo::Preview:
		return "preview";
	case ReturnVideo::Multiview:
		return "multiview";
	case ReturnVideo::Input:
		return "input";
	case ReturnVideo::None:
		return "none";
	case ReturnVideo::Screen:
		return "screen";
	}
	return "program";
}

int Calls::ReturnVideoFromText(const std::string &text)
{
	std::string t;
	for (unsigned char ch : text)
		t += (char)std::tolower(ch);
	for (int v = 0; v < kReturnVideoCount; v++)
		if (t == ReturnVideoName((ReturnVideo)v))
			return v;
	if (t == "black" || t == "off")
		return (int)ReturnVideo::None;
	if (t == "nooverlays" || t == "programclean")
		return (int)ReturnVideo::Clean;
	if (t == "mv")
		return (int)ReturnVideo::Multiview;
	return -1;
}

int Calls::InputRemoved(obs_source_t *input)
{
	if (!input)
		return 0;
	int moved = 0;
	for (obs_source_t *call : List()) {
		if (call == input)
			continue;
		CallReturn r = Return(call);
		if (r.source != ReturnVideo::Input || r.input != input)
			continue;
		r.source = ReturnVideo::Clean; /* drawn from the next frame on: no black, no reconnection */
		r.input = nullptr;
		SetReturn(call, r);
		SaveReturnSettings(call, r);
		blog(LOG_INFO, "[MyOBS call] %s: the input shown to the guest is deleted - he sees the program without overlays",
		     StreamId(call).c_str());
		moved++;
	}
	return moved;
}

void Calls::SaveReturnSettings(obs_source_t *call, const CallReturn &r)
{
	if (!call)
		return;
	obs_data_t *s = obs_data_create();
	obs_data_set_bool(s, "myobs_return_video", r.video);
	obs_data_set_int(s, "myobs_return_source", (int)r.source);
	const char *name = r.source == ReturnVideo::Input && r.input ? obs_source_get_name(r.input) : "";
	obs_data_set_string(s, "myobs_return_input", name ? name : "");
	obs_data_set_int(s, "myobs_return_screen", r.screen);
	obs_source_update(call, s);
	obs_data_release(s);
}

void Calls::SetGuestSound(obs_source_t *call, int bus, bool minus)
{
	AudioBus *router = nullptr;
	std::string sinkId;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		Call *c = Find(call);
		if (!c)
			return;
		router = c->bus;
		sinkId = c->sinkId;
	}
	if (router) {
		router->SetSinkMinusEnabled(sinkId, minus);
		for (int b = 0; b < kMaxBuses; b++)
			router->SetBusToSink(b, sinkId, b == bus);
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "myobs_return_bus", bus >= 0 ? bus : kGuestBusNone);
	obs_data_set_bool(s, "myobs_return_minus", minus);
	obs_source_update(call, s);
	obs_data_release(s);
	blog(LOG_INFO, "[MyOBS call] %s: sound to the guest: %s%s", StreamId(call).c_str(),
	     bus >= 0 ? ("bus " + std::to_string(bus)).c_str() : "silence", bus >= 0 && minus ? " minus the guest" : "");
}

int Calls::GuestSoundBus(obs_source_t *call) const
{
	AudioBus *router = nullptr;
	std::string sinkId;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		const Call *c = Find(call);
		if (!c || !c->bus)
			return kGuestBusNone;
		router = c->bus;
		sinkId = c->sinkId;
	}
	for (int b = 0; b < kMaxBuses; b++)
		if (router->BusToSink(b, sinkId))
			return b;
	return kGuestBusNone;
}

bool Calls::GuestSoundMinus(obs_source_t *call) const
{
	AudioBus *router = nullptr;
	std::string sinkId;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		const Call *c = Find(call);
		if (!c || !c->bus)
			return true;
		router = c->bus;
		sinkId = c->sinkId;
	}
	return router->SinkMinusEnabled(sinkId);
}

bool Calls::ApplySavedGuestSound(obs_source_t *call)
{
	obs_data_t *s = obs_source_get_settings(call);
	const bool has = s && obs_data_has_user_value(s, "myobs_return_bus");
	const int bus = has ? (int)obs_data_get_int(s, "myobs_return_bus") : kGuestBusNone;
	const bool minus = !obs_data_has_user_value(s, "myobs_return_minus") || obs_data_get_bool(s, "myobs_return_minus");
	obs_data_release(s);
	if (!has)
		return false;
	SetGuestSound(call, bus >= 0 && bus < kMaxBuses ? bus : kGuestBusNone, minus);
	return true;
}

CallReturn Calls::ReturnFromSettings(obs_source_t *call, const std::function<obs_source_t *(const std::string &)> &findInput)
{
	CallReturn r;
	if (!call)
		return r;
	obs_data_t *s = obs_source_get_settings(call);
	r.video = true; /* always a picture now (the link has no &novideo); «nothing» = black */
	r.source = (ReturnVideo)std::clamp((int)obs_data_get_int(s, "myobs_return_source"), 0, kReturnVideoCount - 1);
	r.screen = std::clamp((int)obs_data_get_int(s, "myobs_return_screen"), 0, 63);
	const std::string input = obs_data_get_string(s, "myobs_return_input");
	obs_data_release(s);
	if (r.source == ReturnVideo::Input) {
		r.input = findInput && !input.empty() ? findInput(input) : nullptr;
		if (r.input == call)
			r.input = nullptr;
		if (!r.input)
			r.source = ReturnVideo::Clean; /* the input is gone: the program without overlays */
	}
	return r;
}

bool Calls::ApplyGuestFeed(obs_source_t *call, ReturnVideo video, obs_source_t *input, int bus)
{
	AudioBus *router = nullptr;
	std::string sinkId;
	CallReturn r;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		Call *c = Find(call);
		if (!c)
			return false;
		router = c->bus;
		sinkId = c->sinkId;
		r = c->ret;
	}
	r.source = video;
	r.input = video == ReturnVideo::Input ? input : nullptr;
	SetReturn(call, r);
	if (router && bus != kGuestBusKeep)
		for (int b = 0; b < kMaxBuses; b++)
			router->SetBusToSink(b, sinkId, b == bus);
	blog(LOG_INFO, "[MyOBS call] %s: return to the guest: picture %s%s, sound %s", StreamId(call).c_str(),
	     ReturnVideoName(video).c_str(), r.video ? "" : " (the guest link has no picture)",
	     bus == kGuestBusKeep ? "as it was" : bus == kGuestBusNone ? "none" : ("bus " + std::to_string(bus)).c_str());
	return true;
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
	video_t *videoOut = nullptr;
	if (c.ret.video) { /* the picture through the call's own view: switchable without a restart */
		if (!c.feed) {
			RegisterFeed();
			auto *link = new FeedLink();
			obs_data_t *s = obs_data_create();
			obs_data_set_int(s, "link", (long long)(uintptr_t)link);
			c.feed = obs_source_create_private("myobs_return_feed", "MyOBS call return picture", s);
			obs_data_release(s);
			if (c.feed) {
				{
					std::lock_guard<std::mutex> l(link->m);
					link->call = obs_source_get_weak_source(c.source);
					link->meter.SetName(std::string("callreturn:") + (obs_source_get_name(c.source) ? obs_source_get_name(c.source) : ""));
				}
				std::lock_guard<std::mutex> lock(mutex_);
				c.feedLink = link;
				ApplyFeed(c);
			} else {
				delete link;
			}
		}
		if (c.feed && !c.view) {
			obs_video_info ovi = {};
			if (obs_get_video_info(&ovi)) {
				/* the guest's picture is made at its own size (720 lines) by the view itself: an encoder
				 * scaled size on this extra mix gave the guest the NV12 planes as one tall grey picture
				 * (the bottom third striped: the colour plane read as brightness) */
				if (ovi.output_height > kReturnHeight) {
					ovi.output_width = std::max<uint32_t>(2, (uint32_t)((uint64_t)ovi.output_width * kReturnHeight / ovi.output_height) & ~1u);
					ovi.output_height = kReturnHeight;
				}
				c.view = obs_view_create();
				obs_view_set_source(c.view, 0, c.feed);
				c.video = obs_view_add2(c.view, &ovi);
			}
		}
		videoOut = c.video;
	}
	proc_handler_t *ph = obs_source_get_proc_handler(c.source);
	calldata_t cd = {};
	calldata_set_string(&cd, "stream_id", ReturnStreamId(c.source).c_str());
	calldata_set_int(&cd, "mixer", 0);
	calldata_set_bool(&cd, "video", c.ret.video);
	calldata_set_ptr(&cd, "audio", c.audio);
	calldata_set_ptr(&cd, "video_out", videoOut);
	const bool ok = proc_handler_call(ph, "myobs_return_start", &cd) && calldata_bool(&cd, "ok");
	const char *e = calldata_string(&cd, "error");
	calldata_free(&cd);
	std::lock_guard<std::mutex> lock(mutex_);
	c.returnRunning = ok;
	if (ok)
		c.returnStarts++;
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
	if (c.view) { /* the encoder is gone: the view stops rendering */
		obs_view_remove(c.view);
		obs_view_set_source(c.view, 0, nullptr);
		obs_view_destroy(c.view);
		c.view = nullptr;
		c.video = nullptr;
	}
}

void Calls::Update()
{
	for (obs_source_t *call : List()) {
		/* the return runs while it carries anything - a bus, or a picture (black included) - or the guest is
		 * there: switching the guest's picture or sound (also to «silence») never restarts the connection */
		const bool guest = Status(call).guest;
		Call *c = nullptr;
		bool running = false, wanted = false, want = false;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			c = Find(call);
			if (!c)
				continue;
			want = c->ret.video || guest;
			running = c->returnRunning;
			wanted = c->returnWanted;
		}
		want = want || ReturnBuses(call) != 0;
		{
			std::lock_guard<std::mutex> lock(mutex_);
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

uint64_t Calls::ReturnStarts(obs_source_t *call) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	const Call *c = Find(call);
	return c ? c->returnStarts : 0;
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
		st.netActive = calldata_bool(&cd, "net_active");
		st.videoKbps = (int)calldata_int(&cd, "video_kbps");
		st.audioKbps = (int)calldata_int(&cd, "audio_kbps");
		st.targetKbps = (int)calldata_int(&cd, "target_kbps");
		st.lossPercent = calldata_float(&cd, "loss");
		st.residualLossPercent = calldata_float(&cd, "residual_loss");
		st.rttMs = (int)calldata_int(&cd, "rtt_ms");
		st.jitterMs = (int)calldata_int(&cd, "jitter_ms");
		st.nacks = calldata_int(&cd, "nacks");
		st.recovered = calldata_int(&cd, "recovered");
		st.lost = calldata_int(&cd, "lost");
		st.keyframes = calldata_int(&cd, "keyframes");
		st.overuse = calldata_bool(&cd, "overuse");
		st.fps = calldata_float(&cd, "fps");
		st.noVideoMs = calldata_int(&cd, "no_video_ms");
		st.stalls = calldata_int(&cd, "stalls");
		st.longestStallMs = calldata_int(&cd, "longest_stall_ms");
		st.hwDecode = calldata_bool(&cd, "hw_decode");
		const char *dec = calldata_string(&cd, "decoder");
		st.decoder = dec ? dec : "";
		st.audioConcealedMs = calldata_int(&cd, "audio_concealed_ms");
		st.audioLate = calldata_int(&cd, "audio_late");
		st.quality = (int)calldata_int(&cd, "quality");
	}
	calldata_free(&cd);
	return st;
}

int Calls::Quality(obs_source_t *call)
{
	if (!call)
		return (int)CallQuality::Medium;
	obs_data_t *s = obs_source_get_settings(call);
	const int q = obs_data_has_user_value(s, "myobs_call_quality") ? (int)obs_data_get_int(s, "myobs_call_quality")
									: (int)CallQuality::Medium;
	obs_data_release(s);
	return std::clamp(q, 0, kCallQualityCount - 1);
}

void Calls::SetQuality(obs_source_t *call, int quality)
{
	if (!call)
		return;
	quality = std::clamp(quality, 0, kCallQualityCount - 1);
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "myobs_call_quality", quality);
	obs_source_update(call, s);
	obs_data_release(s);
	blog(LOG_INFO, "[MyOBS call] %s: guest quality %s", StreamId(call).c_str(), QualityName(quality));
}

const char *Calls::QualityName(int quality)
{
	static const char *names[kCallQualityCount] = {"Low", "Medium", "High", "Maximum"};
	return names[std::clamp(quality, 0, kCallQualityCount - 1)];
}

int Calls::QualityFromText(const std::string &text)
{
	std::string t;
	for (unsigned char ch : text)
		t += (char)std::tolower(ch);
	/* numbers, English names, Russian names (either case of the first letter) */
	const auto starts = [&t](const char *a, const char *b) { return t.rfind(a, 0) == 0 || t.rfind(b, 0) == 0; };
	if (t == "0" || t == "low" || starts("низ", "Низ"))
		return 0;
	if (t == "1" || t == "medium" || starts("сред", "Сред"))
		return 1;
	if (t == "2" || t == "high" || starts("выс", "Выс"))
		return 2;
	if (t == "3" || t == "max" || t == "maximum" || starts("макс", "Макс"))
		return 3;
	return -1;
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
	(void)r; /* the return always carries a picture (black for «nothing»): the link never depends on it */
	/* the format the guest's page is asked for, and the hint how to hold the phone */
	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	std::string lang = CallGuestLanguage(call);
	if (lang.empty())
		lang = DefaultGuestLanguage();
	link += GuestFormatLinkParams(CallGuestFormat(call), ovi.base_width, ovi.base_height, lang);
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
