#include "streamer.hpp"
#include "srtla.hpp"
#include "abr.hpp"
#include "messages.hpp"

#include <util/platform.h>
#include <util/threading.h>

#include <algorithm>
#include <cmath>

namespace myobs {

using Clock = std::chrono::steady_clock;

static int64_t NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

static bool IsMpegTs(const std::string &server)
{
	return server.rfind("srt://", 0) == 0 || server.rfind("rist://", 0) == 0;
}

static bool IsSrtListener(const std::string &server)
{
	return server.rfind("srt://", 0) == 0 && server.find("mode=listener") != std::string::npos;
}

/* An SRT listener without a receiver waits in OBS's libsrt_listen with no end and nothing interrupts it: the
 * output's stop and destroy join that thread, so switching it off - and closing MyOBS - hung for good (the demo
 * runs timed out at their exit: ~Streamer joined a supervisor stuck in obs_output_release). With FFmpeg's own
 * «listen_timeout» (microseconds) the wait ends every few seconds; the supervisor listens again at once. */
static constexpr int64_t kListenTimeoutUs = 3000000;

/* host:port?query of an srt:// / srtla:// address (after the scheme); false: no usable host or port */
static bool SplitAddress(const std::string &rest, std::string &host, int &port, std::string &query, int defPort)
{
	const size_t q = rest.find('?');
	const std::string hostPort = rest.substr(0, q);
	query = q == std::string::npos ? "" : rest.substr(q + 1);
	const size_t colon = hostPort.rfind(':');
	host = colon == std::string::npos ? hostPort : hostPort.substr(0, colon);
	if (host.size() > 2 && host.front() == '[' && host.back() == ']')
		host = host.substr(1, host.size() - 2);
	port = colon == std::string::npos ? defPort : std::atoi(hostPort.c_str() + colon + 1);
	return !host.empty() && port > 0 && port <= 65535;
}

/* the SRT latency of an address (FFmpeg: latency=<µs>), ms; 120 = libsrt's own default */
static uint32_t LatencyMs(const std::string &query)
{
	const size_t at = ("&" + query).find("&latency=");
	if (at == std::string::npos)
		return 120;
	const long long v = std::atoll(query.c_str() + at + 8);
	return (uint32_t)std::clamp<long long>(v >= 10000 ? v / 1000 : v, 20, 20000);
}

static std::string ServerForOutput(const std::string &server)
{
	if (!IsSrtListener(server) || server.find("listen_timeout=") != std::string::npos)
		return server;
	return server + (server.find('?') == std::string::npos ? "?" : "&") + "listen_timeout=" + std::to_string(kListenTimeoutUs);
}

const char *StreamStateText(StreamState s)
{
	switch (s) {
	case StreamState::Off:
		return QT_TRANSLATE_NOOP("Core", "off");
	case StreamState::Connecting:
		return QT_TRANSLATE_NOOP("Core", "connecting…");
	case StreamState::Live:
		return QT_TRANSLATE_NOOP("Core", "live");
	case StreamState::Waiting:
		return QT_TRANSLATE_NOOP("Core", "reconnecting");
	}
	return "";
}

static std::string StopText(int code, const char *last)
{
	std::string t;
	switch (code) {
	case OBS_OUTPUT_BAD_PATH:
		t = QT_TRANSLATE_NOOP("Core", "invalid server address");
		break;
	case OBS_OUTPUT_CONNECT_FAILED:
		t = QT_TRANSLATE_NOOP("Core", "could not connect to the server");
		break;
	case OBS_OUTPUT_INVALID_STREAM:
		t = QT_TRANSLATE_NOOP("Core", "the server did not accept the stream key");
		break;
	case OBS_OUTPUT_DISCONNECTED:
		t = QT_TRANSLATE_NOOP("Core", "the connection to the server was lost");
		break;
	case OBS_OUTPUT_UNSUPPORTED:
		t = QT_TRANSLATE_NOOP("Core", "the codec is not supported by this output");
		break;
	case OBS_OUTPUT_NO_SPACE:
		t = QT_TRANSLATE_NOOP("Core", "no disk space");
		break;
	case OBS_OUTPUT_ENCODE_ERROR:
		t = QT_TRANSLATE_NOOP("Core", "encoder error");
		break;
	case OBS_OUTPUT_SUCCESS:
		t = QT_TRANSLATE_NOOP("Core", "the server closed the connection");
		break;
	default:
		t = Fill(kMsgOutputError, std::to_string(code));
	}
	if (last && *last)
		t += ": " + std::string(last);
	return t;
}

struct Streamer::Platform {
	Streamer *owner = nullptr;
	StreamTarget target;
	std::unique_ptr<srtla::Sender> bond; /* srtla://: the output calls it on 127.0.0.1, it sends over every connection */
	obs_output_t *output = nullptr;
	obs_service_t *service = nullptr;
	obs_encoder_t *video = nullptr, *audio = nullptr;
	bool sharedVideo = false;
	std::string encoderId;
	/* written by the output's signals (any thread), read by the supervisor */
	std::atomic<int> state{(int)StreamState::Off};
	std::atomic<bool> started{false}, stopped{false};
	std::atomic<int> stopCode{0};
	std::atomic<int64_t> liveSinceMs{0};
	/* under the streamer's mutex */
	int reconnects = 0;
	int64_t retryAtMs = 0;
	std::string error;
	uint64_t sampleBytes = 0;
	int64_t sampleMs = 0;
	double kbps = 0;
	/* adaptive bitrate (under the streamer's mutex) */
	std::unique_ptr<abr::Controller> abr;
	srtla::Sender::Flow flow;
	bool haveFlow = false;
	double pktRate = 0;
	int64_t abrNextMs = 0, abrLogMs = 0;
	int64_t bondLogMs = 0; /* the minute line of a bonded stream in the log */
	uint32_t abrApplied = 0, abrLogged = 0;
	std::string abrOff;
};

Streamer::Streamer()
{
	thread_ = std::thread([this]() { Supervise(); });
}

Streamer::~Streamer()
{
	StopAll();
	{
		std::lock_guard<std::mutex> lock(mutex_);
		quit_ = true;
	}
	wake_.notify_all();
	if (thread_.joinable())
		thread_.join();
	for (auto &p : stopping_)
		Release(*p);
	stopping_.clear();
}

void Streamer::SetSettings(const StreamSettings &s)
{
	std::lock_guard<std::mutex> lock(mutex_);
	settings_ = s;
}

StreamSettings Streamer::Settings() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return settings_;
}

void Streamer::SetRetryPolicy(int firstMs, double factor, int maxMs)
{
	std::lock_guard<std::mutex> lock(mutex_);
	retryFirstMs_ = std::max(50, firstMs);
	retryFactor_ = std::max(1.0, factor);
	retryMaxMs_ = std::max(retryFirstMs_, maxMs);
}

std::string Streamer::Error() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return error_;
}

std::vector<NetInterface> NetInterfaces()
{
	std::vector<NetInterface> out;
	srtla::NetInit();
	for (const srtla::Interface &i : srtla::Interfaces())
		out.push_back({i.name, i.ipv4, i.gateway});
	return out;
}

bool Streamer::Start(const StreamTarget &t)
{
	std::lock_guard<std::mutex> lock(mutex_);
	error_.clear();
	if (t.server.empty()) {
		error_ = QT_TRANSLATE_NOOP("Core", "no server address");
		return false;
	}
	for (auto &p : platforms_)
		if (p->target.id == t.id)
			return true; /* already on */
	auto p = std::make_unique<Platform>();
	p->owner = this;
	p->target = t;
	/* adaptive bitrate: SRT caller or bonding; anything else streams at the set bitrate */
	bool adaptive = false;
	uint32_t latencyMs = 120;
	if (t.adaptive) {
		const bool srtCaller = t.server.rfind("srt://", 0) == 0 && !IsSrtListener(t.server);
		if (t.server.rfind("srtla://", 0) == 0) {
			adaptive = true;
		} else if (srtCaller) { /* a plain SRT caller: through a relay that measures the stream */
			std::string host, query;
			int port = 0;
			std::string err;
			auto relay = std::make_unique<srtla::Sender>();
			if (SplitAddress(t.server.substr(6), host, port, query, 9000) && relay->Start(host, (uint16_t)port, {}, &err, true)) {
				p->bond = std::move(relay);
				p->target.server = "srt://127.0.0.1:" + std::to_string(p->bond->LocalPort()) + (query.empty() ? "" : "?" + query);
				adaptive = true;
			} else {
				p->abrOff = QT_TRANSLATE_NOOP("Core", "adaptive bitrate: the receiver's address is not an IPv4 address or name");
				blog(LOG_WARNING, "[MyOBS] stream «%s»: no adaptive bitrate (%s)", t.name.c_str(), err.c_str());
			}
		} else {
			p->abrOff = QT_TRANSLATE_NOOP("Core", "adaptive bitrate works for SRT caller and bonding only");
		}
		if (adaptive) {
			const size_t q = t.server.find('?');
			latencyMs = LatencyMs(q == std::string::npos ? "" : t.server.substr(q + 1));
		}
	}
	if (t.server.rfind("srtla://", 0) == 0) { /* bonding: the SRT output calls the local sender */
		std::string host, query;
		int port = 0;
		const bool addressOk = SplitAddress(t.server.substr(8), host, port, query, 5000);
		p->bond = std::make_unique<srtla::Sender>();
		std::string err;
		if (!addressOk || !p->bond->Start(host, (uint16_t)port, t.bondIps, &err)) {
			error_ = err.empty() ? QT_TRANSLATE_NOOP("Core", "the bonding server address is not valid") : err;
			return false;
		}
		/* everything of the address but its mode goes to the SRT output (latency, timeout, key length, …) */
		std::string params;
		size_t a = 0;
		while (a < query.size()) {
			size_t b = query.find('&', a);
			if (b == std::string::npos)
				b = query.size();
			const std::string kv = query.substr(a, b - a);
			if (!kv.empty() && kv.rfind("mode=", 0) != 0)
				params += "&" + kv;
			a = b + 1;
		}
		p->target.server = "srt://127.0.0.1:" + std::to_string(p->bond->LocalPort()) + "?mode=caller" + params;
		blog(LOG_INFO, "[MyOBS] stream «%s»: bonding (SRTLA) to %s:%d over %zu connection(s)", t.name.c_str(), host.c_str(), port,
		     t.bondIps.empty() ? (size_t)0 : t.bondIps.size());
	}
	const bool ts = IsMpegTs(p->target.server);

	VideoEncoderParams vp = settings_.video;
	/* MPEG-TS (SRT / RIST) shares the encoder of RTMP and the recording: FFmpeg's TS muxer puts the
	 * sequence headers (SPS / PPS, HEVC VPS) in front of every key frame itself, so a receiver that joins
	 * late starts at the next key frame (checked by the SRT test: headers at every key frame) */
	vp.repeatHeaders = false;
	vp.video = t.video; /* an own picture (Preview, an input, …): its own encoder */
	abr::Config ac;
	if (adaptive) { /* an encoder of its own (its bitrate changes), constant bitrate, starting at the top */
		ac.maxKbps = std::max<uint32_t>(300, t.maxKbps ? t.maxKbps : settings_.video.kbps);
		ac.minKbps = std::min(ac.maxKbps, t.minKbps ? t.minKbps : std::max<uint32_t>(300, ac.maxKbps / 6));
		ac.latencyMs = latencyMs;
		ac.audioKbps = settings_.audioKbps;
		vp.exclusive = true;
		vp.rateControl = "CBR";
		vp.kbps = ac.maxKbps;
	}
	ResolvedVideo used;
	p->video = AcquireVideoEncoder(vp, ("MyOBS stream video " + t.name).c_str(), &used, &p->sharedVideo);
	p->encoderId = used.id;
	if (!p->video) {
		error_ = Fill(kMsgEncoderUnavailable, used.id);
		Release(*p);
		return false;
	}
	if (adaptive && !(obs_encoder_get_caps(p->video) & OBS_ENCODER_CAP_DYN_BITRATE)) {
		p->abrOff = QT_TRANSLATE_NOOP("Core", "adaptive bitrate: this encoder cannot change its bitrate while it runs");
		blog(LOG_WARNING, "[MyOBS] stream «%s»: encoder %s has no dynamic bitrate, the bitrate stays %u kbit/s", t.name.c_str(),
		     used.id.c_str(), ac.maxKbps);
		adaptive = false;
	}
	if (adaptive) {
		ac.startKbps = ac.maxKbps;
		p->abr = std::make_unique<abr::Controller>(ac);
		p->abrApplied = p->abrLogged = ac.maxKbps;
		blog(LOG_INFO, "[MyOBS] stream «%s»: adaptive bitrate %u..%u kbit/s (SRT latency %u ms)%s", t.name.c_str(),
		     p->abr->Settings().minKbps, p->abr->Settings().maxKbps, latencyMs, p->bond && p->bond->Direct() ? ", via a relay" : "");
	}
	p->audio = AcquireAudioEncoder(t.audioBus, settings_.audioKbps, ts, ("MyOBS stream audio " + t.name).c_str());
	if (!p->audio) {
		error_ = QT_TRANSLATE_NOOP("Core", "the AAC audio encoder is unavailable");
		Release(*p);
		return false;
	}

	obs_data_t *ss = obs_data_create();
	obs_data_set_string(ss, "server", ServerForOutput(p->target.server).c_str()); /* bonding: the local sender */
	obs_data_set_string(ss, "key", t.key.c_str());
	/* SRT: the stream id is the key, the passphrase goes as the service password (rtmp_custom gives it to
	 * the MPEG-TS output as the SRT passphrase) */
	obs_data_set_bool(ss, "use_auth", ts && !t.passphrase.empty());
	obs_data_set_string(ss, "password", ts ? t.passphrase.c_str() : "");
	p->service = obs_service_create("rtmp_custom", ("MyOBS service " + t.name).c_str(), ss, nullptr);
	obs_data_release(ss);
	if (!p->service) {
		error_ = QT_TRANSLATE_NOOP("Core", "the rtmp_custom service is unavailable (rtmp-services module)");
		Release(*p);
		return false;
	}
	const char *type = ts ? "ffmpeg_mpegts_muxer" : "rtmp_output";
	if (!CreateOutput(*p)) {
		error_ = Fill(kMsgOutputUnavailable, type);
		Release(*p);
		return false;
	}

	/* the address without its parameters in the log (SRT passphrase) */
	const std::string shown = t.server.substr(0, t.server.find('?'));
	blog(LOG_INFO, "[MyOBS] stream «%s»: %s via %s, video %s%s, audio bus %u", t.name.c_str(), shown.c_str(),
	     type, used.Key().c_str(), p->sharedVideo ? " (shared encoder)" : "", t.audioBus);
	Connect(*p);
	platforms_.push_back(std::move(p));
	wake_.notify_all();
	return true;
}

/* the platform's output object (signals connected, the engine's own reconnect off: the supervisor reconnects) */
bool Streamer::CreateOutput(Platform &p)
{
	const char *type = IsMpegTs(p.target.server) ? "ffmpeg_mpegts_muxer" : "rtmp_output";
	p.output = obs_output_create(type, ("MyOBS stream " + p.target.name).c_str(), nullptr, nullptr);
	if (!p.output)
		return false;
	obs_output_set_service(p.output, p.service);
	obs_output_set_video_encoder(p.output, p.video);
	obs_output_set_audio_encoder(p.output, p.audio, 0);
	obs_output_set_reconnect_settings(p.output, 0, 0);
	signal_handler_t *sh = obs_output_get_signal_handler(p.output);
	signal_handler_connect(sh, "start", OnStart, &p);
	signal_handler_connect(sh, "stop", OnStop, &p);
	return true;
}

/* an SRT / RIST output that stopped by itself (the receiver went away) gets a NEW output object before it
 * connects again. OBS's MPEG-TS muxer output (obs-ffmpeg-mpegts.c) does not clean up after a write error: its
 * old FFmpeg context and queued packets stay, and a start on the same object wrote old packets into the new
 * context while it was set up (integer division by zero in avformat, myobs-tests SrtLoopback on CI). A new
 * object = the plugin's own full stop (destroy) + a clean state. */
void Streamer::RenewOutput(Platform &p)
{
	if (!p.output || !IsMpegTs(p.target.server))
		return;
	signal_handler_t *sh = obs_output_get_signal_handler(p.output);
	signal_handler_disconnect(sh, "start", OnStart, &p);
	signal_handler_disconnect(sh, "stop", OnStop, &p);
	if (obs_output_active(p.output))
		obs_output_force_stop(p.output);
	obs_output_release(p.output); /* destroy: stop without draining, threads joined, FFmpeg freed */
	p.output = nullptr;
	if (!CreateOutput(p))
		blog(LOG_WARNING, "[MyOBS] stream «%s»: a new output object could not be made", p.target.name.c_str());
}

void Streamer::Connect(Platform &p)
{
	if (!p.output) {
		p.state = (int)StreamState::Waiting;
		p.retryAtMs = NowMs() + (int64_t)retryMaxMs_;
		return;
	}
	p.stopped = false;
	p.started = false;
	p.state = (int)StreamState::Connecting;
	p.sampleBytes = 0;
	p.sampleMs = NowMs();
	p.kbps = 0;
	if (!obs_output_start(p.output)) {
		p.stopped = false;
		const char *e = obs_output_get_last_error(p.output);
		p.error = e && *e ? Fill(kMsgOutputNotStarted, e) : std::string(QT_TRANSLATE_NOOP("Core", "the output did not start"));
		p.reconnects++;
		const double delay =
			std::min<double>(retryMaxMs_, retryFirstMs_ * std::pow(retryFactor_, std::max(0, p.reconnects - 1)));
		p.retryAtMs = NowMs() + (int64_t)delay;
		p.state = (int)StreamState::Waiting;
		blog(LOG_WARNING, "[MyOBS] stream «%s»: %s, again in %.1f s", p.target.name.c_str(), p.error.c_str(),
		     delay / 1000.0);
	}
}

void Streamer::OnStart(void *data, calldata_t *)
{
	auto *p = static_cast<Platform *>(data);
	p->liveSinceMs = NowMs();
	p->state = (int)StreamState::Live;
	p->started = true;
	p->owner->wake_.notify_all();
}

void Streamer::OnStop(void *data, calldata_t *cd)
{
	auto *p = static_cast<Platform *>(data);
	p->stopCode = (int)calldata_int(cd, "code");
	p->stopped = true;
	p->owner->wake_.notify_all();
}

void Streamer::Supervise()
{
	os_set_thread_name("myobs-streamer");
	std::unique_lock<std::mutex> lock(mutex_);
	while (!quit_) {
		wake_.wait_for(lock, std::chrono::milliseconds(100));
		if (quit_)
			break;
		/* platforms switched off: close outside the lock (a connection being set up may take a while) */
		if (!stopping_.empty()) {
			auto closing = std::move(stopping_);
			stopping_.clear();
			lock.unlock();
			for (auto &p : closing)
				Release(*p);
			closing.clear();
			lock.lock();
			continue;
		}
		const int64_t now = NowMs();
		for (auto &pp : platforms_) {
			Platform &p = *pp;
			Adapt(p, now);
			/* bonded or relayed: a line a minute (every connection, its silences, the bitrate) - with the
			 * server's journal it shows a long broadcast hour by hour */
			if (p.bond && now - p.bondLogMs >= 60000) {
				p.bondLogMs = now;
				std::string l;
				for (const auto &ls : p.bond->Stats()) {
					char b[192];
					std::snprintf(b, sizeof(b), " %s %s%s %.0f kbit/s rtt %d ms lost %llu silent %llu×;", ls.localIp.c_str(),
						      ls.up ? "up" : "down", ls.stalled ? " SILENT" : "", ls.kbps, ls.rttMs,
						      (unsigned long long)ls.naks, (unsigned long long)ls.stalls);
					l += b;
				}
				const uint32_t vk = p.abr ? p.abrApplied : 0;
				blog(LOG_INFO, "[MyOBS] bonding «%s» minute:%s bitrate %u kbit/s%s", p.target.name.c_str(), l.c_str(), vk,
				     p.abr ? "" : " (fixed)");
			}
			if (p.started.exchange(false)) {
				if (p.reconnects)
					blog(LOG_INFO, "[MyOBS] stream «%s»: connected again after %d attempt(s)",
					     p.target.name.c_str(), p.reconnects);
				else
					blog(LOG_INFO, "[MyOBS] stream «%s»: connected", p.target.name.c_str());
				p.reconnects = 0;
				p.error.clear();
			}
			/* (only after the whole wait: a listener that fails at once - its port taken - goes the usual way, with its error) */
			if (IsSrtListener(p.target.server) && p.state == (int)StreamState::Connecting && p.stopped.load() &&
			    now - p.sampleMs >= kListenTimeoutUs / 1000 - 500 && p.stopped.exchange(false)) {
				/* a listener's wait ran out (listen_timeout) with no receiver: listen again, no error, no attempt counted */
				RenewOutput(p);
				if (p.output)
					Connect(p);
				else {
					p.state = (int)StreamState::Waiting;
					p.retryAtMs = now + retryFirstMs_;
				}
				continue;
			}
			if (p.stopped.exchange(false)) {
				p.error = StopText(p.stopCode, p.output ? obs_output_get_last_error(p.output) : nullptr);
				RenewOutput(p);
				p.reconnects++;
				const double delay = std::min<double>(
					retryMaxMs_, retryFirstMs_ * std::pow(retryFactor_, std::max(0, p.reconnects - 1)));
				p.retryAtMs = now + (int64_t)delay;
				p.state = (int)StreamState::Waiting;
				blog(LOG_WARNING, "[MyOBS] stream «%s»: %s; attempt %d in %.1f s", p.target.name.c_str(),
				     p.error.c_str(), p.reconnects, delay / 1000.0);
			}
			if (p.state == (int)StreamState::Waiting && now >= p.retryAtMs && !(p.output && obs_output_active(p.output))) {
				if (!p.output)
					CreateOutput(p);
				Connect(p);
			}
		}
	}
}

/* the adaptive bitrate: the sender's measurements of the last ~500 ms to the controller, its bitrate to the encoder */
void Streamer::Adapt(Platform &p, int64_t now)
{
	if (!p.abr || !p.bond || !p.video || now < p.abrNextMs)
		return;
	p.abrNextMs = now + 500;
	const bool live = p.state.load() == (int)StreamState::Live;
	const srtla::Sender::Flow f = p.bond->TakeFlow();
	abr::Signals s;
	s.nowMs = now;
	s.live = live;
	const bool measured = live && p.haveFlow && f.atMs > p.flow.atMs && f.dataPkts >= p.flow.dataPkts;
	if (measured) {
		const double dt = (double)(f.atMs - p.flow.atMs);
		const double dP = (double)(f.dataPkts - p.flow.dataPkts), dR = (double)(f.retransPkts - p.flow.retransPkts);
		s.sendKbps = (double)(f.dataBytes - p.flow.dataBytes) * 8.0 / dt;
		const double rate = dP * 1000.0 / dt;
		p.pktRate = p.pktRate <= 0 ? rate : p.pktRate * 0.7 + rate * 0.3;
		if (f.backlogPkts >= 0 && p.pktRate > 1)
			s.backlogMs = f.backlogPkts / p.pktRate * 1000.0;
		s.lossPct = dP + dR > 0 ? 100.0 * dR / (dP + dR) : 0;
		/* no acknowledgement for a second: the receiver's figures are old (the backlog still grows) */
		const bool fresh = f.ackAgeMs >= 0 && f.ackAgeMs < 1000;
		if (f.rttUs >= 0 && fresh)
			s.rttMs = f.rttUs / 1000.0;
		if (f.recvBytesPerSec > 0 && fresh)
			s.deliveredKbps = f.recvBytesPerSec * 8.0 / 1000.0;
	}
	p.flow = f;
	p.haveFlow = live;
	if (!live) {
		p.abr->Update(s); /* not connected: baselines forgotten, the bitrate kept */
		p.pktRate = 0;
		return;
	}
	if (!measured)
		return;
	const uint32_t k = p.abr->Update(s);
	if (k == p.abrApplied)
		return;
	obs_data_t *d = obs_data_create();
	obs_data_set_int(d, "bitrate", k);
	obs_data_set_int(d, "max_bitrate", k * 3 / 2);
	obs_encoder_update(p.video, d);
	obs_data_release(d);
	const bool down = k < p.abrApplied;
	p.abrApplied = k;
	/* every drop; rises at most every 5 s (and the top) */
	if (down || now - p.abrLogMs >= 5000 || k == p.abr->Settings().maxKbps) {
		blog(LOG_INFO,
		     "[MyOBS] stream «%s»: bitrate %u → %u kbit/s (%s; round trip %.0f ms, backlog %.0f ms, sent again %.1f %%, "
		     "arrives %.0f kbit/s)",
		     p.target.name.c_str(), p.abrLogged, k, p.abr->Reason().c_str(), s.rttMs, s.backlogMs, s.lossPct, s.deliveredKbps);
		p.abrLogMs = now;
		p.abrLogged = k;
	}
}

bool Streamer::SetTestLinkLimit(const std::string &id, int link, int kbps, int queueMs)
{
	std::lock_guard<std::mutex> lock(mutex_);
	for (auto &p : platforms_)
		if (p->target.id == id && p->bond) {
			const size_t n = p->bond->Stats().size();
			for (size_t i = 0; i < std::max<size_t>(n, 1); i++)
				if (link < 0 || (size_t)link == i)
					p->bond->SetLinkLimit(i, kbps, queueMs);
			return true;
		}
	return false;
}

void Streamer::Release(Platform &p)
{
	struct BondLast { /* the bonding sender goes after the output (that sends through it) */
		Platform &p;
		~BondLast() { p.bond.reset(); }
	} bondLast{p};
	if (p.output) {
		signal_handler_t *sh = obs_output_get_signal_handler(p.output);
		signal_handler_disconnect(sh, "start", OnStart, &p);
		signal_handler_disconnect(sh, "stop", OnStop, &p);
		if (obs_output_active(p.output)) {
			obs_output_stop(p.output);
			for (int i = 0; i < 150 && obs_output_active(p.output); i++)
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
			if (obs_output_active(p.output))
				obs_output_force_stop(p.output);
		}
		obs_output_release(p.output);
		p.output = nullptr;
	}
	if (p.service)
		obs_service_release(p.service);
	p.service = nullptr;
	if (p.video)
		obs_encoder_release(p.video);
	p.video = nullptr;
	if (p.audio)
		obs_encoder_release(p.audio);
	p.audio = nullptr;
	p.state = (int)StreamState::Off;
}

void Streamer::Stop(const std::string &id)
{
	std::lock_guard<std::mutex> lock(mutex_);
	for (auto it = platforms_.begin(); it != platforms_.end(); ++it)
		if ((*it)->target.id == id) {
			blog(LOG_INFO, "[MyOBS] stream «%s»: switched off", (*it)->target.name.c_str());
			stopping_.push_back(std::move(*it));
			platforms_.erase(it);
			break;
		}
	wake_.notify_all();
}

void Streamer::StopAll()
{
	std::lock_guard<std::mutex> lock(mutex_);
	for (auto &p : platforms_) {
		blog(LOG_INFO, "[MyOBS] stream «%s»: switched off", p->target.name.c_str());
		stopping_.push_back(std::move(p));
	}
	platforms_.clear();
	wake_.notify_all();
}

bool Streamer::AnyOn() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return !platforms_.empty();
}

bool Streamer::IsOn(const std::string &id) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	for (const auto &p : platforms_)
		if (p->target.id == id)
			return true;
	return false;
}

obs_encoder_t *Streamer::VideoEncoder(const std::string &id) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	for (const auto &p : platforms_)
		if (p->target.id == id)
			return p->video;
	return nullptr;
}

std::vector<StreamStatus> Streamer::Status()
{
	std::lock_guard<std::mutex> lock(mutex_);
	std::vector<StreamStatus> out;
	const int64_t now = NowMs();
	for (auto &pp : platforms_) {
		Platform &p = *pp;
		StreamStatus s;
		s.id = p.target.id;
		s.name = p.target.name;
		s.state = (StreamState)p.state.load();
		s.reconnects = p.reconnects;
		s.error = p.error;
		s.encoder = p.encoderId;
		s.protocol = IsMpegTs(p.target.server) ? (p.target.server.rfind("srt://", 0) == 0 ? "SRT" : "RIST") : "RTMP";
		s.adaptive = p.abr != nullptr;
		s.adaptiveOff = p.abrOff;
		if (p.abr) {
			s.targetKbps = p.abrApplied;
			s.minKbps = p.abr->Settings().minKbps;
			s.maxKbps = p.abr->Settings().maxKbps;
			s.adaptiveTrend = p.abr->Trend(now);
			s.adaptiveNote = p.abr->Reason();
		}
		if (p.bond && p.bond->ReceiverRttUs() >= 0)
			s.rttMs = p.bond->ReceiverRttUs() / 1000.0;
		if (p.bond && !p.bond->Direct()) {
			s.protocol = "SRTLA";
			s.bondCount = p.bond->CountText();
			for (const srtla::Sender::LinkStats &l : p.bond->Stats()) {
				BondLinkStatus b;
				b.name = l.name;
				b.ip = l.localIp;
				b.up = l.up;
				b.kbps = l.kbps;
				b.share = l.window / 1000;
				b.lost = l.naks;
				b.rttMs = l.rttMs;
				b.stalled = l.stalled;
				b.stalls = l.stalls;
				b.error = l.error;
				s.links.push_back(b);
			}
		}
		s.listener = p.target.server.find("mode=listener") != std::string::npos;
		s.sharedVideo = p.sharedVideo;
		if (s.state == StreamState::Waiting)
			s.retryInSec = std::max<int64_t>(0, p.retryAtMs - now) / 1000.0;
		if (s.state == StreamState::Live && p.output) {
			s.bytes = obs_output_get_total_bytes(p.output);
			s.dropped = obs_output_get_frames_dropped(p.output);
			s.total = obs_output_get_total_frames(p.output);
			s.congestion = obs_output_get_congestion(p.output);
			s.liveSec = (now - p.liveSinceMs.load()) / 1000.0;
			/* rate over the last second or more */
			if (s.bytes < p.sampleBytes) {
				p.sampleBytes = s.bytes;
				p.sampleMs = now;
			} else if (now - p.sampleMs >= 1000) {
				p.kbps = (double)(s.bytes - p.sampleBytes) * 8.0 / (double)(now - p.sampleMs);
				p.sampleBytes = s.bytes;
				p.sampleMs = now;
			}
			s.kbps = p.kbps;
		}
		out.push_back(s);
	}
	return out;
}

} // namespace myobs
