/* MyOBS network input («+ SRT», «+ URL»).
 *
 * Receives a stream from the network as an input: SRT (caller or listener, latency, passphrase,
 * stream id) through libsrt directly, and RTMP / RTSP / HLS / UDP / HTTP / SRT addresses through
 * FFmpeg. Picture H.264 / HEVC (and whatever FFmpeg decodes), decoded on the graphics card where it
 * can (D3D11VA) and by the processor otherwise; sound AAC / Opus / MP2 / AC-3.
 *
 * Own source rather than the OBS media source, for the control a live show needs:
 *  - reconnects by itself, forever: a caller dials again, a listener waits for the next caller on the
 *    same port (the listening socket stays open between sessions); the last picture stays meanwhile;
 *  - low latency: no read-ahead buffer, short stream analysis, frames shown at their own time stamps
 *    (sound and picture in sync, no growing delay);
 *  - numbers for the operator: bitrate, RTT, lost / recovered / dropped packets, SRT latency, decoder,
 *    resolution, frame rate, reconnects - procedure "get_net_stats" (JSON), shown on the tile and in
 *    «Аналитика»; procedure "reconnect" (command «input/reconnect»). */

#ifndef QT_TRANSLATE_NOOP
#define QT_TRANSLATE_NOOP(scope, x) x
#endif

#include <obs-module.h>
#include "srtla.hpp"
#include <util/platform.h>
#include <util/threading.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#ifdef MYOBS_NET_HAVE_SRT
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#endif
#include <srt/srt.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "hwadapter.hpp"

OBS_DECLARE_MODULE()

/* libsrt's logging_api.h redefines LOG_INFO / LOG_WARNING with syslog numbers: the engine's own levels */
constexpr int kLogInfo = 300, kLogWarning = 200;

namespace {

constexpr const char *kId = "myobs_net";

int64_t NowNs()
{
	return (int64_t)os_gettime_ns();
}

std::string JsonEscape(const std::string &s)
{
	std::string o;
	for (char c : s) {
		if (c == '"' || c == '\\') {
			o += '\\';
			o += c;
		} else if ((unsigned char)c < 0x20) {
			char b[8];
			std::snprintf(b, sizeof(b), "\\u%04x", c);
			o += b;
		} else {
			o += c;
		}
	}
	return o;
}

/* what the operator set */
struct Config {
	std::string proto = "srt"; // srt | url
	std::string mode = "listener"; // srt: caller | listener
	std::string host;          // caller: the server; listener: local address (empty = all)
	int port = 9000;
	int latencyMs = 200;
	std::string passphrase;
	int pbkeylen = 0;          // 0 = by the sender / default
	std::string streamid;
	std::string url;           // proto url
	int decodeOn = -1; /* hwadapter.hpp: -1 auto, -2 processor, N = graphics card */
	bool bond = false;  /* SRT listener: also the bonding server (SRTLA) on bondPort, handing to this listener */
	int bondPort = 5000;

	bool IsSrt() const { return proto == "srt"; }
	std::string Describe() const
	{
		if (IsSrt())
			return "srt://" + (host.empty() ? std::string(mode == "listener" ? "*" : "?") : host) + ":" +
			       std::to_string(port) + " (" + mode + ", " + std::to_string(latencyMs) + " ms)";
		return url;
	}
};

/* srt://host:port?mode=…&latency=…(µs)&passphrase=…&pbkeylen=…&streamid=… typed into the URL field */
bool ParseSrtUrl(const std::string &url, Config &c)
{
	if (url.rfind("srt://", 0) != 0)
		return false;
	std::string rest = url.substr(6);
	std::string query;
	const size_t q = rest.find('?');
	if (q != std::string::npos) {
		query = rest.substr(q + 1);
		rest = rest.substr(0, q);
	}
	if (!rest.empty() && rest.back() == '/')
		rest.pop_back();
	const size_t colon = rest.rfind(':');
	if (colon == std::string::npos)
		return false;
	c.proto = "srt";
	c.host = rest.substr(0, colon);
	if (!c.host.empty() && c.host.front() == '[' && c.host.back() == ']')
		c.host = c.host.substr(1, c.host.size() - 2);
	c.port = std::atoi(rest.c_str() + colon + 1);
	c.mode = c.host.empty() ? "listener" : "caller";
	auto unescape = [](const std::string &v) {
		std::string o;
		for (size_t i = 0; i < v.size(); i++) {
			if (v[i] == '%' && i + 2 < v.size()) {
				o += (char)std::strtol(v.substr(i + 1, 2).c_str(), nullptr, 16);
				i += 2;
			} else {
				o += v[i] == '+' ? ' ' : v[i];
			}
		}
		return o;
	};
	size_t pos = 0;
	while (pos <= query.size() && !query.empty()) {
		size_t amp = query.find('&', pos);
		if (amp == std::string::npos)
			amp = query.size();
		const std::string kv = query.substr(pos, amp - pos);
		const size_t eq = kv.find('=');
		const std::string k = kv.substr(0, eq), v = eq == std::string::npos ? "" : unescape(kv.substr(eq + 1));
		if (k == "mode")
			c.mode = v == "listener" || v == "server" ? "listener" : "caller";
		else if (k == "latency") {
			/* vMix / Larix / srt-live-transmit write milliseconds (latency=200), FFmpeg / OBS microseconds
			 * (latency=200000): a value under 10000 is milliseconds */
			const long long l = std::atoll(v.c_str());
			c.latencyMs = std::clamp((int)(l < 100000 ? l : l / 1000), 20, 20000);
		} else if (k == "passphrase")
			c.passphrase = v;
		else if (k == "pbkeylen")
			c.pbkeylen = std::atoi(v.c_str());
		else if (k == "streamid")
			c.streamid = v;
		pos = amp + 1;
	}
	return c.port > 0 && c.port < 65536;
}

/* ---- the input ---- */

class NetInput {
public:
	NetInput(obs_source_t *source, obs_data_t *settings) : source_(source)
	{
		Update(settings);
		proc_handler_t *ph = obs_source_get_proc_handler(source);
		proc_handler_add(ph, "void get_net_stats(out string json)", &NetInput::ProcStats, this);
		proc_handler_add(ph, "void reconnect()", &NetInput::ProcReconnect, this);
		thread_ = std::thread([this]() { Run(); });
	}

	~NetInput()
	{
		{
			std::lock_guard<std::mutex> lock(mutex_);
			quit_ = true;
		}
		wake_.notify_all();
		if (thread_.joinable())
			thread_.join();
		if (sws_)
			sws_freeContext(sws_);
	}

	void Update(obs_data_t *s)
	{
		Config c;
		c.proto = obs_data_get_string(s, "proto");
		c.mode = obs_data_get_string(s, "mode");
		c.host = obs_data_get_string(s, "host");
		c.port = (int)obs_data_get_int(s, "port");
		c.latencyMs = (int)obs_data_get_int(s, "latency");
		c.passphrase = obs_data_get_string(s, "passphrase");
		c.pbkeylen = (int)obs_data_get_int(s, "pbkeylen");
		c.streamid = obs_data_get_string(s, "streamid");
		c.url = obs_data_get_string(s, "url");
		c.decodeOn = myobs::hw::Choice(s);
		c.bond = obs_data_get_bool(s, "bond");
		c.bondPort = (int)obs_data_get_int(s, "bond_port");
		if (c.proto != "url")
			c.proto = "srt";
		if (c.mode != "caller")
			c.mode = "listener";
		/* srt://… in the URL field: our own SRT receiver (stats, reconnect control) */
		if (c.proto == "url") {
			Config parsed = c;
			if (ParseSrtUrl(c.url, parsed))
				c = parsed;
		}
		{
			std::lock_guard<std::mutex> lock(mutex_);
			config_ = c;
			restart_ = true;
		}
		wake_.notify_all();
		UpdateBond(c);
	}

	/* the bonding server (srtla.hpp): phones and encoders send over several connections to bondPort, it hands
	 * the stream to this input's SRT listener on 127.0.0.1 */
	void UpdateBond(const Config &c)
	{
		const bool want = c.IsSrt() && c.mode == "listener" && c.bond && c.bondPort > 0 && c.bondPort != c.port;
		std::lock_guard<std::mutex> lock(bondMutex_);
		if (!want) {
			bond_.reset();
			bondError_.clear();
			return;
		}
		if (bond_ && bond_->Running() && bond_->Port() == (uint16_t)c.bondPort && bondTarget_ == c.port)
			return;
		bond_ = std::make_unique<myobs::srtla::Receiver>();
		bondTarget_ = c.port;
		std::string err;
		if (!bond_->Start((uint16_t)c.bondPort, "127.0.0.1", (uint16_t)c.port, &err)) {
			bondError_ = err;
			bond_.reset();
			blog(LOG_WARNING, "[myobs-net] bonding server on port %d: %s", c.bondPort, err.c_str());
		} else {
			bondError_.clear();
			blog(LOG_INFO, "[myobs-net] bonding server (SRTLA) on port %d -> SRT 127.0.0.1:%d", c.bondPort, c.port);
		}
	}

	std::string BondJson()
	{
		std::lock_guard<std::mutex> lock(bondMutex_);
		if (!bond_ && bondError_.empty())
			return "";
		std::string j = ",\"bond\":{\"port\":" + std::to_string(bond_ ? bond_->Port() : 0) + ",\"error\":\"" + JsonEscape(bondError_) +
				"\",\"links\":[";
		bool first = true;
		if (bond_)
			for (const auto &g : bond_->Stats())
				for (const auto &cn : g.conns) {
					char b[256];
					std::snprintf(b, sizeof(b), "%s{\"addr\":\"%s\",\"kbps\":%.0f,\"idle_ms\":%lld}", first ? "" : ",",
						      JsonEscape(cn.address).c_str(), cn.kbps, (long long)cn.idleMs);
					j += b;
					first = false;
				}
		j += "],\"count\":\"" + JsonEscape(bond_ ? bond_->CountText() : std::string()) + "\"";
		return j + "}";
	}

	void Reconnect()
	{
		{
			std::lock_guard<std::mutex> lock(mutex_);
			restart_ = true;
		}
		wake_.notify_all();
	}

	std::string StatsJson()
	{
		std::lock_guard<std::mutex> lock(statsMutex_);
		const double sinceData = lastDataNs_ ? (NowNs() - lastDataNs_) / 1e9 : -1.0;
		char buf[2048];
		std::snprintf(buf, sizeof(buf),
			      "{\"state\":\"%s\",\"proto\":\"%s\",\"target\":\"%s\",\"kbps\":%.0f,\"rtt_ms\":%.1f,"
			      "\"lost\":%lld,\"recovered\":%lld,\"dropped\":%lld,\"latency_ms\":%d,\"reconnects\":%d,"
			      "\"video\":\"%s\",\"hw\":%s,\"width\":%d,\"height\":%d,\"fps\":%.2f,\"frames\":%lld,"
			      "\"audio\":\"%s\",\"audio_frames\":%lld,\"since_data_s\":%.2f,\"error\":\"%s\",\"peer\":\"%s\",\"gpu\":\"%s\"}",
			      state_.c_str(), stats_.proto.c_str(), JsonEscape(stats_.target).c_str(), stats_.kbps, stats_.rttMs,
			      (long long)stats_.lost, (long long)stats_.recovered, (long long)stats_.dropped, stats_.latencyMs,
			      reconnects_, JsonEscape(stats_.video).c_str(), stats_.hw ? "true" : "false", stats_.width,
			      stats_.height, stats_.fps, (long long)stats_.frames, JsonEscape(stats_.audio).c_str(),
			      (long long)stats_.audioFrames, sinceData, JsonEscape(error_).c_str(), JsonEscape(stats_.peer).c_str(),
			      JsonEscape(stats_.gpu).c_str());
		std::string j = buf;
		const std::string bond = BondJson();
		if (!bond.empty() && !j.empty() && j.back() == '}')
			j.insert(j.size() - 1, bond);
		return j;
	}

private:
	struct Stats {
		std::string proto, target, video, audio, peer, gpu; /* gpu: the card that decodes */
		bool hw = false;
		double kbps = 0, rttMs = 0, fps = 0;
		long long lost = 0, recovered = 0, dropped = 0, frames = 0, audioFrames = 0;
		int latencyMs = 0, width = 0, height = 0;
	};

	static void ProcStats(void *data, calldata_t *cd)
	{
		const std::string j = static_cast<NetInput *>(data)->StatsJson();
		calldata_set_string(cd, "json", j.c_str());
	}

	static void ProcReconnect(void *data, calldata_t *) { static_cast<NetInput *>(data)->Reconnect(); }

	void SetState(const char *state, const std::string &error = std::string())
	{
		std::lock_guard<std::mutex> lock(statsMutex_);
		state_ = state;
		if (!error.empty())
			error_ = error;
	}

	bool Stopping()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return quit_ || restart_;
	}

	/* ---- the receiving thread: one session after the other, as long as the input lives ---- */
	void Run()
	{
		os_set_thread_name("myobs-net-input");
		int failures = 0;
		std::string listenKey;
		for (;;) {
			Config c;
			{
				std::unique_lock<std::mutex> lock(mutex_);
				if (quit_)
					break;
				restart_ = false;
				c = config_;
			}
			{
				std::lock_guard<std::mutex> lock(statsMutex_);
				stats_ = Stats();
				stats_.proto = c.IsSrt() ? "SRT" : ProtoName(c.url);
				stats_.target = c.IsSrt() ? c.Describe() : HideSecrets(c.url);
			}
#ifdef MYOBS_NET_HAVE_SRT
			/* the listening socket stays open between callers; a new port / address opens a new one */
			const std::string key = c.IsSrt() && c.mode == "listener"
							? c.host + ":" + std::to_string(c.port) + "|" + std::to_string(c.latencyMs) +
								  "|" + c.passphrase + "|" + std::to_string(c.pbkeylen) + "|" + c.streamid
							: std::string();
			if (key != listenKey) {
				CloseListener();
				listenKey = key;
			}
#endif
			const bool gotData = Session(c);
			{
				std::lock_guard<std::mutex> lock(mutex_);
				if (quit_)
					break;
				if (restart_) { /* new settings or «reconnect»: at once */
					failures = 0;
					continue;
				}
			}
			failures = gotData ? 0 : failures + 1;
			{
				std::lock_guard<std::mutex> lock(statsMutex_);
				reconnects_++;
				state_ = "reconnecting";
			}
			/* a caller waits a little longer after each failure (0.3 s … 3 s); a listener is back at once */
			const int waitMs = c.IsSrt() && c.mode == "listener" ? 100 : std::min(3000, 300 * (1 << std::min(failures, 4)));
			std::unique_lock<std::mutex> lock(mutex_);
			wake_.wait_for(lock, std::chrono::milliseconds(waitMs), [this]() { return quit_ || restart_; });
		}
#ifdef MYOBS_NET_HAVE_SRT
		CloseListener();
#endif
		SetState("off");
	}

	static std::string ProtoName(const std::string &url)
	{
		const size_t p = url.find("://");
		std::string s = p == std::string::npos ? std::string("file") : url.substr(0, p);
		for (char &ch : s)
			ch = (char)std::toupper((unsigned char)ch);
		if (url.find(".m3u8") != std::string::npos)
			s = "HLS";
		return s;
	}

	/* passwords and keys in an address are not shown or logged */
	static std::string HideSecrets(const std::string &url)
	{
		std::string out = url;
		const size_t at = out.find('@');
		const size_t scheme = out.find("://");
		if (at != std::string::npos && scheme != std::string::npos && at > scheme)
			out = out.substr(0, scheme + 3) + "…" + out.substr(at);
		for (const char *k : {"passphrase=", "key=", "token=", "password="}) {
			size_t p = out.find(k);
			while (p != std::string::npos) {
				const size_t start = p + std::strlen(k);
				size_t end = out.find('&', start);
				if (end == std::string::npos)
					end = out.size();
				out.replace(start, end - start, "…");
				p = out.find(k, start + 1);
			}
		}
		return out;
	}

	/* ---- SRT (libsrt) ---- */
#ifdef MYOBS_NET_HAVE_SRT
	void CloseListener()
	{
		if (listen_ != SRT_INVALID_SOCK)
			srt_close(listen_);
		listen_ = SRT_INVALID_SOCK;
	}

	bool SetSrtOptions(SRTSOCKET s, const Config &c, std::string &err)
	{
		const SRT_TRANSTYPE live = SRTT_LIVE;
		const int latency = std::clamp(c.latencyMs, 20, 20000);
		const bool yes = true;
		const int recvTimeout = 250, connTimeout = 3000, idle = 5000;
		bool ok = srt_setsockflag(s, SRTO_TRANSTYPE, &live, sizeof(live)) == 0 &&
			  srt_setsockflag(s, SRTO_RCVSYN, &yes, sizeof(yes)) == 0 &&
			  srt_setsockflag(s, SRTO_LATENCY, &latency, sizeof(latency)) == 0 &&
			  srt_setsockflag(s, SRTO_RCVTIMEO, &recvTimeout, sizeof(recvTimeout)) == 0 &&
			  srt_setsockflag(s, SRTO_CONNTIMEO, &connTimeout, sizeof(connTimeout)) == 0 &&
			  srt_setsockflag(s, SRTO_PEERIDLETIMEO, &idle, sizeof(idle)) == 0;
		if (ok && !c.passphrase.empty()) {
			ok = srt_setsockflag(s, SRTO_PASSPHRASE, c.passphrase.c_str(), (int)c.passphrase.size()) == 0;
			if (!ok) {
				err = "the passphrase must be 10 to 79 characters";
				return false;
			}
		}
		if (ok && (c.pbkeylen == 16 || c.pbkeylen == 24 || c.pbkeylen == 32))
			ok = srt_setsockflag(s, SRTO_PBKEYLEN, &c.pbkeylen, sizeof(c.pbkeylen)) == 0;
		if (ok && !c.streamid.empty() && c.mode == "caller")
			ok = srt_setsockflag(s, SRTO_STREAMID, c.streamid.c_str(), (int)c.streamid.size()) == 0;
		if (!ok && err.empty())
			err = srt_getlasterror_str();
		return ok;
	}

	static bool Resolve(const std::string &host, int port, bool passive, sockaddr_storage &out, int &len)
	{
		addrinfo hints = {};
		hints.ai_family = AF_UNSPEC;
		hints.ai_socktype = SOCK_DGRAM;
		if (passive)
			hints.ai_flags = AI_PASSIVE;
		addrinfo *ai = nullptr;
		if (getaddrinfo(host.empty() ? nullptr : host.c_str(), std::to_string(port).c_str(), &hints, &ai) != 0 || !ai)
			return false;
		/* a listener on «all addresses»: IPv4 (what encoders and phones call) */
		addrinfo *pick = ai;
		for (addrinfo *p = ai; p; p = p->ai_next)
			if (p->ai_family == AF_INET) {
				pick = p;
				break;
			}
		std::memcpy(&out, pick->ai_addr, pick->ai_addrlen);
		len = (int)pick->ai_addrlen;
		freeaddrinfo(ai);
		return true;
	}

	/* connected socket, or SRT_INVALID_SOCK (error_ set) */
	SRTSOCKET OpenSrt(const Config &c)
	{
		std::string err;
		sockaddr_storage addr = {};
		int len = 0;
		if (c.mode == "caller") {
			SetState("connecting");
			if (c.host.empty() || !Resolve(c.host, c.port, false, addr, len)) {
				SetState("connecting", "cannot resolve the address " + c.host);
				return SRT_INVALID_SOCK;
			}
			SRTSOCKET s = srt_create_socket();
			if (s == SRT_INVALID_SOCK || !SetSrtOptions(s, c, err)) {
				SetState("connecting", err.empty() ? std::string(srt_getlasterror_str()) : err);
				if (s != SRT_INVALID_SOCK)
					srt_close(s);
				return SRT_INVALID_SOCK;
			}
			if (srt_connect(s, (sockaddr *)&addr, len) == SRT_ERROR) {
				const int reason = srt_getrejectreason(s);
				SetState("connecting", std::string(srt_getlasterror_str()) +
							       (reason == SRT_REJ_BADSECRET ? " (wrong passphrase)" : ""));
				srt_close(s);
				return SRT_INVALID_SOCK;
			}
			SetPeer(c.host + ":" + std::to_string(c.port));
			return s;
		}
		/* listener: one listening socket, waits for a caller (and the next one) */
		if (listen_ == SRT_INVALID_SOCK) {
			if (!Resolve(c.host, c.port, true, addr, len)) {
				SetState("listening", "cannot use the local address " + c.host);
				return SRT_INVALID_SOCK;
			}
			SRTSOCKET l = srt_create_socket();
			if (l == SRT_INVALID_SOCK || !SetSrtOptions(l, c, err) || srt_bind(l, (sockaddr *)&addr, len) == SRT_ERROR ||
			    srt_listen(l, 2) == SRT_ERROR) {
				SetState("listening", "port " + std::to_string(c.port) + ": " +
							      (err.empty() ? std::string(srt_getlasterror_str()) : err));
				if (l != SRT_INVALID_SOCK)
					srt_close(l);
				return SRT_INVALID_SOCK;
			}
			listen_ = l;
			blog(kLogInfo, "[MyOBS net] '%s': SRT listening on port %d", obs_source_get_name(source_), c.port);
		}
		SetState("listening");
		const int eid = srt_epoll_create();
		int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
		srt_epoll_add_usock(eid, listen_, &events);
		SRTSOCKET got = SRT_INVALID_SOCK;
		while (!Stopping()) {
			SRTSOCKET ready[2];
			int n = 2;
			if (srt_epoll_wait(eid, ready, &n, nullptr, nullptr, 200, nullptr, nullptr, nullptr, nullptr) > 0) {
				sockaddr_storage peer = {};
				int plen = sizeof(peer);
				got = srt_accept(listen_, (sockaddr *)&peer, &plen);
				if (got != SRT_INVALID_SOCK) {
					char host[128] = {};
					if (getnameinfo((sockaddr *)&peer, plen, host, sizeof(host), nullptr, 0, NI_NUMERICHOST) == 0)
						SetPeer(host);
					char sid[520] = {};
					int sidLen = sizeof(sid) - 1;
					if (srt_getsockflag(got, SRTO_STREAMID, sid, &sidLen) == 0 && sidLen > 0 && !c.streamid.empty() &&
					    c.streamid != std::string(sid, (size_t)sidLen)) {
						blog(kLogWarning, "[MyOBS net] '%s': caller with another stream id refused",
						     obs_source_get_name(source_));
						srt_close(got);
						got = SRT_INVALID_SOCK;
						continue;
					}
					break;
				}
			}
			/* the listener broke (or left the epoll): open it again, never spin on it */
			if (srt_getsockstate(listen_) != SRTS_LISTENING) {
				srt_epoll_release(eid);
				CloseListener();
				return SRT_INVALID_SOCK;
			}
		}
		srt_epoll_release(eid);
		return got;
	}

	void SetPeer(const std::string &peer)
	{
		std::lock_guard<std::mutex> lock(statsMutex_);
		stats_.peer = peer;
	}

	struct SrtIo {
		NetInput *self = nullptr;
		SRTSOCKET sock = SRT_INVALID_SOCK;
		int64_t lastNs = 0;
	};

	static int ReadSrt(void *opaque, uint8_t *buf, int size)
	{
		auto *io = static_cast<SrtIo *>(opaque);
		while (!io->self->Stopping()) {
			const int n = srt_recvmsg(io->sock, (char *)buf, std::min(size, 1500));
			if (n > 0) {
				io->lastNs = NowNs();
				io->self->CountBytes(n);
				return n;
			}
			const SRT_SOCKSTATUS st = srt_getsockstate(io->sock);
			if (st == SRTS_BROKEN || st == SRTS_CLOSED || st == SRTS_NONEXIST)
				return AVERROR_EOF;
			/* still connected: the receive timeout (SRT_EASYNCRCV or SRT_ETIMEOUT) - wait on, up to 5 s */
			if (st != SRTS_CONNECTED)
				return AVERROR(EIO);
			if (NowNs() - io->lastNs > 5'000'000'000LL) /* 5 s without a packet: gone */
				return AVERROR(ETIMEDOUT);
		}
		return AVERROR_EXIT;
	}

	void SampleSrt(SRTSOCKET s)
	{
		SRT_TRACEBSTATS perf = {};
		if (srt_bstats(s, &perf, 1) != 0)
			return;
		std::lock_guard<std::mutex> lock(statsMutex_);
		stats_.kbps = perf.mbpsRecvRate * 1000.0;
		stats_.rttMs = perf.msRTT;
		stats_.lost = perf.pktRcvLossTotal;
		stats_.recovered += perf.pktRcvRetrans;
		stats_.dropped = perf.pktRcvDropTotal;
		stats_.latencyMs = perf.msRcvTsbPdDelay;
	}
	SRTSOCKET listen_ = SRT_INVALID_SOCK;
#endif

	void CountBytes(int n)
	{
		bytes_ += n;
		lastDataNs_ = NowNs();
	}

	static int Interrupt(void *opaque)
	{
		auto *self = static_cast<NetInput *>(opaque);
		if (self->Stopping())
			return 1;
		/* a stalled server: give up after 15 s without data (HLS segments come in bursts), connect again */
		const int64_t since = self->lastActivityNs_.load();
		return since && NowNs() - since > 15'000'000'000LL ? 1 : 0;
	}

	/* ---- one session: open, decode until the stream breaks or the settings change ---- */
	bool Session(const Config &c)
	{
		bool gotData = false;
		AVFormatContext *fmt = avformat_alloc_context();
		AVIOContext *avio = nullptr;
#ifdef MYOBS_NET_HAVE_SRT
		SrtIo io;
#endif
		fmt->interrupt_callback.callback = &NetInput::Interrupt;
		fmt->interrupt_callback.opaque = this;
		lastActivityNs_ = NowNs();
		AVDictionary *opts = nullptr;
		/* low latency: a short look at the stream, and what was read for it is not played (no backlog
		 * that would stay as delay); the picture starts at the next key frame */
		av_dict_set(&opts, "probesize", "3000000", 0);
		av_dict_set(&opts, "analyzeduration", "2500000", 0); /* a key frame every 2 s still seen */
		av_dict_set(&opts, "fflags", "nobuffer", 0);
		int r = 0;
		if (c.IsSrt()) {
#ifdef MYOBS_NET_HAVE_SRT
			SRTSOCKET s = OpenSrt(c);
			if (s == SRT_INVALID_SOCK) {
				avformat_free_context(fmt);
				av_dict_free(&opts);
				return false;
			}
			io.self = this;
			io.sock = s;
			io.lastNs = NowNs();
			const int bufSize = 64 * 1024;
			auto *buf = (uint8_t *)av_malloc(bufSize);
			avio = avio_alloc_context(buf, bufSize, 0, &io, &NetInput::ReadSrt, nullptr, nullptr);
			fmt->pb = avio;
			fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
			SetState("starting");
			blog(kLogInfo, "[MyOBS net] '%s': SRT connected (%s)", obs_source_get_name(source_), c.Describe().c_str());
			r = avformat_open_input(&fmt, nullptr, av_find_input_format("mpegts"), &opts);
#else
			/* no libsrt in this build: FFmpeg's own SRT protocol */
			std::string url = "srt://" + c.host + ":" + std::to_string(c.port) + "?mode=" + c.mode +
					  "&latency=" + std::to_string(c.latencyMs * 1000);
			if (!c.passphrase.empty())
				url += "&passphrase=" + c.passphrase;
			if (c.pbkeylen)
				url += "&pbkeylen=" + std::to_string(c.pbkeylen);
			if (!c.streamid.empty())
				url += "&streamid=" + c.streamid;
			SetState(c.mode == "listener" ? "listening" : "connecting");
			r = avformat_open_input(&fmt, url.c_str(), nullptr, &opts);
#endif
		} else {
			if (c.url.empty()) {
				SetState("off", "no address");
				avformat_free_context(fmt);
				av_dict_free(&opts);
				std::unique_lock<std::mutex> lock(mutex_);
				wake_.wait(lock, [this]() { return quit_ || restart_; });
				return false;
			}
			SetState("connecting");
			av_dict_set(&opts, "rw_timeout", "8000000", 0);
			if (c.url.rfind("rtsp://", 0) == 0 || c.url.rfind("rtsps://", 0) == 0)
				av_dict_set(&opts, "rtsp_transport", "tcp", 0);
			if (c.url.rfind("udp://", 0) == 0 || c.url.rfind("rtp://", 0) == 0) {
				av_dict_set(&opts, "fifo_size", "1000000", 0);
				av_dict_set(&opts, "overrun_nonfatal", "1", 0);
			}
			if (c.url.find(".m3u8") != std::string::npos)
				av_dict_set(&opts, "live_start_index", "-2", 0); /* HLS: near the live edge */
			r = avformat_open_input(&fmt, c.url.c_str(), nullptr, &opts);
		}
		av_dict_free(&opts);
		if (r < 0) {
			char e[128];
			av_strerror(r, e, sizeof(e));
			if (!Stopping())
				SetState("reconnecting", std::string("could not open the stream: ") + e);
			/* avformat_open_input freed the context */
			CloseIo(avio);
#ifdef MYOBS_NET_HAVE_SRT
			if (io.sock != SRT_INVALID_SOCK)
				srt_close(io.sock);
#endif
			return false;
		}
		lastActivityNs_ = NowNs();
		avformat_find_stream_info(fmt, nullptr);
		int vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
		int ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
		blog(kLogInfo, "[MyOBS net] '%s': %u stream(s) found, video #%d, sound #%d", obs_source_get_name(source_),
		     fmt->nb_streams, vi, ai);
		AVCodecContext *vdec = vi >= 0 ? OpenVideo(fmt->streams[vi], c.decodeOn != myobs::hw::kCpu, c.decodeOn) : nullptr;
		AVCodecContext *adec = ai >= 0 ? OpenAudio(fmt->streams[ai]) : nullptr;
		{
			std::lock_guard<std::mutex> lock(statsMutex_);
			if (vdec)
				stats_.video = std::string(avcodec_get_name(vdec->codec_id));
			if (adec)
				stats_.audio = std::string(avcodec_get_name(adec->codec_id));
			error_.clear();
		}
		{ /* picture or sound found later (a stream announced after the analysis) opens when it comes */
			SetState("live");
			blog(kLogInfo, "[MyOBS net] '%s': receiving %s%s%s", obs_source_get_name(source_),
			     vdec ? avcodec_get_name(vdec->codec_id) : "", vdec && adec ? " + " : "",
			     adec ? avcodec_get_name(adec->codec_id) : "");
			sessionBaseNs_ = NowNs();
			firstPtsNs_ = INT64_MIN;
			AVPacket *pkt = av_packet_alloc();
			AVFrame *frame = av_frame_alloc();
			AVFrame *sw = av_frame_alloc();
			int64_t sampleAt = NowNs();
			int64_t framesAt = 0;
			bytes_ = 0;
			const int64_t openedNs = NowNs();
			while (!Stopping()) {
				r = av_read_frame(fmt, pkt);
				if (r < 0)
					break;
				if (pkt->stream_index >= 0 && pkt->stream_index < (int)fmt->nb_streams) {
					AVStream *st = fmt->streams[pkt->stream_index];
					if (!vdec && st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && st->codecpar->codec_id != AV_CODEC_ID_NONE) {
						vi = pkt->stream_index;
						vdec = OpenVideo(st, c.decodeOn != myobs::hw::kCpu, c.decodeOn);
						std::lock_guard<std::mutex> lock(statsMutex_);
						if (vdec)
							stats_.video = std::string(avcodec_get_name(vdec->codec_id));
					}
					if (!adec && st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && st->codecpar->codec_id != AV_CODEC_ID_NONE) {
						ai = pkt->stream_index;
						adec = OpenAudio(st);
						std::lock_guard<std::mutex> lock(statsMutex_);
						if (adec)
							stats_.audio = std::string(avcodec_get_name(adec->codec_id));
					}
				}
				if (!vdec && !adec && NowNs() - openedNs > 10'000'000'000LL) {
					r = AVERROR_INVALIDDATA;
					SetState("reconnecting", "no picture or sound in the stream");
					break;
				}
				lastActivityNs_ = NowNs();
				if (!c.IsSrt())
					CountBytes(pkt->size);
				gotData = true;
				if (vdec && pkt->stream_index == vi) {
					if (avcodec_send_packet(vdec, pkt) < 0 && hwActive_) {
						/* the card cannot decode this stream: the processor takes over */
						blog(kLogWarning, "[MyOBS net] '%s': hardware decoding failed, CPU decoding",
						     obs_source_get_name(source_));
						avcodec_free_context(&vdec);
						vdec = OpenVideo(fmt->streams[vi], false, myobs::hw::kCpu);
						if (vdec)
							avcodec_send_packet(vdec, pkt);
					}
					while (vdec && avcodec_receive_frame(vdec, frame) == 0) {
						OutputVideo(frame, sw, fmt->streams[vi]->time_base);
						av_frame_unref(frame);
					}
				} else if (adec && pkt->stream_index == ai) {
					if (avcodec_send_packet(adec, pkt) >= 0)
						while (avcodec_receive_frame(adec, frame) == 0) {
							OutputAudio(frame, fmt->streams[ai]->time_base);
							av_frame_unref(frame);
						}
				}
				av_packet_unref(pkt);
				const int64_t now = NowNs();
				if (now - sampleAt >= 1'000'000'000LL) {
					{
						std::lock_guard<std::mutex> lock(statsMutex_);
						const double sec = (now - sampleAt) / 1e9;
						stats_.fps = (stats_.frames - framesAt) / sec;
						framesAt = stats_.frames;
						if (!c.IsSrt())
							stats_.kbps = bytes_ * 8.0 / 1000.0 / sec;
						bytes_ = 0;
						sampleAt = now;
					}
#ifdef MYOBS_NET_HAVE_SRT
					if (c.IsSrt())
						SampleSrt(io.sock);
#endif
				}
			}
			if (r < 0 && r != AVERROR_EXIT && !Stopping()) {
				char e[128];
				av_strerror(r, e, sizeof(e));
				SetState("reconnecting", r == AVERROR_EOF ? std::string("the sender stopped") : std::string(e));
				blog(kLogInfo, "[MyOBS net] '%s': stream ended (%s), connecting again", obs_source_get_name(source_), e);
			}
			av_frame_free(&sw);
			av_frame_free(&frame);
			av_packet_free(&pkt);
		}
		avcodec_free_context(&vdec);
		avcodec_free_context(&adec);
		avformat_close_input(&fmt); /* leaves our own SRT reader (custom IO) */
		CloseIo(avio);
#ifdef MYOBS_NET_HAVE_SRT
		if (io.sock != SRT_INVALID_SOCK)
			srt_close(io.sock);
#endif
		return gotData;
	}

	static void CloseIo(AVIOContext *&avio)
	{
		if (!avio)
			return;
		av_freep(&avio->buffer);
		avio_context_free(&avio);
	}

	static enum AVPixelFormat PickHw(AVCodecContext *ctx, const enum AVPixelFormat *fmts)
	{
		for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++)
			if (*p == AV_PIX_FMT_D3D11 && ctx->hw_device_ctx)
				return *p;
		/* no hardware format offered: the first software one */
		for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++) {
			const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(*p);
			if (d && !(d->flags & AV_PIX_FMT_FLAG_HWACCEL))
				return *p;
		}
		return fmts[0];
	}

	AVCodecContext *OpenVideo(AVStream *st, bool hw, int decodeOn)
	{
		const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
		if (!codec)
			return nullptr;
		AVCodecContext *ctx = avcodec_alloc_context3(codec);
		avcodec_parameters_to_context(ctx, st->codecpar);
		ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
		ctx->pkt_timebase = st->time_base;
		hwActive_ = false;
#ifdef _WIN32
		if (hw) {
			bool supported = false;
			for (int i = 0;; i++) {
				const AVCodecHWConfig *cfg = avcodec_get_hw_config(codec, i);
				if (!cfg)
					break;
				if (cfg->device_type == AV_HWDEVICE_TYPE_D3D11VA &&
				    (cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX))
					supported = true;
			}
			AVBufferRef *dev = nullptr;
			/* on the chosen graphics card (its DXGI number; auto = the card that draws the program) */
			const std::string device = myobs::hw::DeviceString(decodeOn);
			if (supported &&
			    av_hwdevice_ctx_create(&dev, AV_HWDEVICE_TYPE_D3D11VA, device.empty() ? nullptr : device.c_str(), nullptr, 0) == 0) {
				ctx->hw_device_ctx = dev;
				ctx->get_format = &NetInput::PickHw;
				hwActive_ = true;
			}
		}
#else
		(void)hw;
		(void)decodeOn;
#endif
		if (!hwActive_) {
			ctx->thread_count = 4;
			ctx->thread_type = FF_THREAD_SLICE | FF_THREAD_FRAME;
		}
		if (avcodec_open2(ctx, codec, nullptr) < 0) {
			avcodec_free_context(&ctx);
			if (hwActive_)
				return OpenVideo(st, false, myobs::hw::kCpu);
			return nullptr;
		}
		{
			std::lock_guard<std::mutex> lock(statsMutex_);
			stats_.hw = hwActive_;
			stats_.gpu = hwActive_ ? myobs::hw::AdapterName(myobs::hw::Resolve(decodeOn)) : std::string();
		}
		return ctx;
	}

	static AVCodecContext *OpenAudio(AVStream *st)
	{
		const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
		if (!codec)
			return nullptr;
		AVCodecContext *ctx = avcodec_alloc_context3(codec);
		avcodec_parameters_to_context(ctx, st->codecpar);
		ctx->pkt_timebase = st->time_base;
		if (avcodec_open2(ctx, codec, nullptr) < 0)
			avcodec_free_context(&ctx);
		return ctx;
	}

	/* one clock for picture and sound of a session: the stream's own time stamps, from the session start */
	uint64_t Timestamp(int64_t pts, AVRational tb)
	{
		if (pts == AV_NOPTS_VALUE)
			return (uint64_t)NowNs();
		const int64_t ns = av_rescale_q(pts, tb, AVRational{1, 1000000000});
		if (firstPtsNs_ == INT64_MIN)
			firstPtsNs_ = ns;
		int64_t t = sessionBaseNs_ + (ns - firstPtsNs_);
		/* a time stamp jump in the stream (sender restarted inside the session): start the clock again */
		if (t < sessionBaseNs_ - 1'000'000'000LL || t > NowNs() + 10'000'000'000LL) {
			firstPtsNs_ = ns;
			sessionBaseNs_ = NowNs();
			t = sessionBaseNs_;
		}
		return (uint64_t)t;
	}

	static video_format ObsFormat(int f)
	{
		switch (f) {
		case AV_PIX_FMT_NV12:
			return VIDEO_FORMAT_NV12;
		case AV_PIX_FMT_YUV420P:
		case AV_PIX_FMT_YUVJ420P:
			return VIDEO_FORMAT_I420;
		case AV_PIX_FMT_YUV422P:
		case AV_PIX_FMT_YUVJ422P:
			return VIDEO_FORMAT_I422;
		case AV_PIX_FMT_YUV444P:
		case AV_PIX_FMT_YUVJ444P:
			return VIDEO_FORMAT_I444;
		case AV_PIX_FMT_P010LE:
			return VIDEO_FORMAT_P010;
		case AV_PIX_FMT_YUV420P10LE:
			return VIDEO_FORMAT_I010;
		case AV_PIX_FMT_YUYV422:
			return VIDEO_FORMAT_YUY2;
		case AV_PIX_FMT_UYVY422:
			return VIDEO_FORMAT_UYVY;
		case AV_PIX_FMT_BGRA:
			return VIDEO_FORMAT_BGRA;
		case AV_PIX_FMT_RGBA:
			return VIDEO_FORMAT_RGBA;
		case AV_PIX_FMT_BGR0:
			return VIDEO_FORMAT_BGRX;
		default:
			return VIDEO_FORMAT_NONE;
		}
	}

	void OutputVideo(AVFrame *in, AVFrame *sw, AVRational tb)
	{
		AVFrame *f = in;
		if (in->format == AV_PIX_FMT_D3D11) {
			av_frame_unref(sw);
			if (av_hwframe_transfer_data(sw, in, 0) < 0)
				return;
			av_frame_copy_props(sw, in);
			f = sw;
		}
		video_format format = ObsFormat(f->format);
		uint8_t *data[MAX_AV_PLANES] = {};
		int linesize[MAX_AV_PLANES] = {};
		if (format == VIDEO_FORMAT_NONE) { /* anything else: converted to NV12 */
			sws_ = sws_getCachedContext(sws_, f->width, f->height, (AVPixelFormat)f->format, f->width, f->height,
						    AV_PIX_FMT_NV12, SWS_POINT, nullptr, nullptr, nullptr);
			if (!sws_)
				return;
			if (convW_ != f->width || convH_ != f->height) {
				av_freep(&conv_[0]);
				if (av_image_alloc(conv_, convLines_, f->width, f->height, AV_PIX_FMT_NV12, 32) < 0)
					return;
				convW_ = f->width;
				convH_ = f->height;
			}
			sws_scale(sws_, f->data, f->linesize, 0, f->height, conv_, convLines_);
			format = VIDEO_FORMAT_NV12;
			for (int i = 0; i < 4; i++) {
				data[i] = conv_[i];
				linesize[i] = convLines_[i];
			}
		} else {
			for (int i = 0; i < AV_NUM_DATA_POINTERS && i < MAX_AV_PLANES; i++) {
				data[i] = f->data[i];
				linesize[i] = f->linesize[i];
			}
		}
		obs_source_frame o = {};
		o.width = (uint32_t)f->width;
		o.height = (uint32_t)f->height;
		o.format = format;
		o.timestamp = Timestamp(f->best_effort_timestamp, tb);
		for (int i = 0; i < MAX_AV_PLANES; i++) {
			o.data[i] = data[i];
			o.linesize[i] = (uint32_t)linesize[i];
		}
		const bool full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P ||
				  f->format == AV_PIX_FMT_YUVJ422P || f->format == AV_PIX_FMT_YUVJ444P ||
				  format == VIDEO_FORMAT_BGRA || format == VIDEO_FORMAT_RGBA || format == VIDEO_FORMAT_BGRX;
		video_colorspace cs = f->height >= 720 ? VIDEO_CS_709 : VIDEO_CS_601;
		o.trc = VIDEO_TRC_DEFAULT;
		if (f->colorspace == AVCOL_SPC_BT709)
			cs = VIDEO_CS_709;
		else if (f->colorspace == AVCOL_SPC_BT470BG || f->colorspace == AVCOL_SPC_SMPTE170M)
			cs = VIDEO_CS_601;
		else if (f->colorspace == AVCOL_SPC_BT2020_NCL || f->colorspace == AVCOL_SPC_BT2020_CL) {
			if (f->color_trc == AVCOL_TRC_SMPTE2084) {
				cs = VIDEO_CS_2100_PQ;
				o.trc = VIDEO_TRC_PQ;
			} else if (f->color_trc == AVCOL_TRC_ARIB_STD_B67) {
				cs = VIDEO_CS_2100_HLG;
				o.trc = VIDEO_TRC_HLG;
			}
		}
		const video_range_type range = full ? VIDEO_RANGE_FULL : VIDEO_RANGE_PARTIAL;
		video_format_get_parameters_for_format(cs, range, format, o.color_matrix, o.color_range_min, o.color_range_max);
		o.full_range = full;
		obs_source_output_video(source_, &o);
		std::lock_guard<std::mutex> lock(statsMutex_);
		stats_.frames++;
		stats_.width = f->width;
		stats_.height = f->height;
	}

	static audio_format ObsAudio(int f)
	{
		switch (f) {
		case AV_SAMPLE_FMT_U8:
			return AUDIO_FORMAT_U8BIT;
		case AV_SAMPLE_FMT_S16:
			return AUDIO_FORMAT_16BIT;
		case AV_SAMPLE_FMT_S32:
			return AUDIO_FORMAT_32BIT;
		case AV_SAMPLE_FMT_FLT:
			return AUDIO_FORMAT_FLOAT;
		case AV_SAMPLE_FMT_U8P:
			return AUDIO_FORMAT_U8BIT_PLANAR;
		case AV_SAMPLE_FMT_S16P:
			return AUDIO_FORMAT_16BIT_PLANAR;
		case AV_SAMPLE_FMT_S32P:
			return AUDIO_FORMAT_32BIT_PLANAR;
		case AV_SAMPLE_FMT_FLTP:
			return AUDIO_FORMAT_FLOAT_PLANAR;
		default:
			return AUDIO_FORMAT_UNKNOWN;
		}
	}

	static speaker_layout Speakers(int channels)
	{
		switch (channels) {
		case 1:
			return SPEAKERS_MONO;
		case 2:
			return SPEAKERS_STEREO;
		case 3:
			return SPEAKERS_2POINT1;
		case 4:
			return SPEAKERS_4POINT0;
		case 5:
			return SPEAKERS_4POINT1;
		case 6:
			return SPEAKERS_5POINT1;
		case 8:
			return SPEAKERS_7POINT1;
		default:
			return SPEAKERS_UNKNOWN;
		}
	}

	void OutputAudio(AVFrame *f, AVRational tb)
	{
		const audio_format af = ObsAudio(f->format);
		const speaker_layout sp = Speakers(f->ch_layout.nb_channels);
		if (af == AUDIO_FORMAT_UNKNOWN || sp == SPEAKERS_UNKNOWN || f->nb_samples <= 0)
			return;
		obs_source_audio a = {};
		for (int i = 0; i < MAX_AV_PLANES && i < AV_NUM_DATA_POINTERS; i++)
			a.data[i] = f->data[i];
		a.frames = (uint32_t)f->nb_samples;
		a.speakers = sp;
		a.format = af;
		a.samples_per_sec = (uint32_t)f->sample_rate;
		a.timestamp = Timestamp(f->best_effort_timestamp, tb);
		obs_source_output_audio(source_, &a);
		std::lock_guard<std::mutex> lock(statsMutex_);
		stats_.audioFrames++;
	}

	obs_source_t *source_;
	std::thread thread_;
	std::mutex mutex_;
	std::condition_variable wake_;
	Config config_;
	bool quit_ = false, restart_ = false;

	std::mutex statsMutex_;
	Stats stats_;
	std::string state_ = "connecting", error_;
	int reconnects_ = 0;
	int64_t lastDataNs_ = 0;
	std::atomic<int64_t> lastActivityNs_{0};
	int64_t bytes_ = 0;

	bool hwActive_ = false;
	int64_t sessionBaseNs_ = 0, firstPtsNs_ = INT64_MIN;
	SwsContext *sws_ = nullptr;
	std::mutex bondMutex_;
	std::unique_ptr<myobs::srtla::Receiver> bond_;
	std::string bondError_;
	int bondTarget_ = 0;
	uint8_t *conv_[4] = {};
	int convLines_[4] = {};
	int convW_ = 0, convH_ = 0;
};

bool ProtoChanged(obs_properties_t *props, obs_property_t *, obs_data_t *s)
{
	const bool srt = std::string(obs_data_get_string(s, "proto")) != "url";
	const bool listener = std::string(obs_data_get_string(s, "mode")) != "caller";
	for (const char *k : {"mode", "host", "port", "latency", "passphrase", "pbkeylen", "srt_info"})
		obs_property_set_visible(obs_properties_get(props, k), srt);
	const bool bond = srt && listener;
	obs_property_set_visible(obs_properties_get(props, "bond"), bond);
	obs_property_set_visible(obs_properties_get(props, "bond_port"), bond && obs_data_get_bool(s, "bond"));
	obs_property_set_visible(obs_properties_get(props, "bond_info"), bond && obs_data_get_bool(s, "bond"));
	obs_property_set_visible(obs_properties_get(props, "streamid"), srt);
	obs_property_set_visible(obs_properties_get(props, "url"), !srt);
	obs_property_set_visible(obs_properties_get(props, "url_info"), !srt);
	obs_property_set_description(obs_properties_get(props, "host"),
				     listener ? QT_TRANSLATE_NOOP("Plugins", "Local address (empty — all network cards)")
					      : QT_TRANSLATE_NOOP("Plugins", "Server address"));
	return true;
}

obs_properties_t *Properties(void *)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *proto = obs_properties_add_list(props, "proto", QT_TRANSLATE_NOOP("Plugins", "Protocol"), OBS_COMBO_TYPE_LIST,
							OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(proto, "SRT", "srt");
	obs_property_list_add_string(proto, QT_TRANSLATE_NOOP("Plugins", "Address (RTMP, RTSP, HLS, UDP, HTTP, SRT)"), "url");
	obs_property_set_modified_callback(proto, ProtoChanged);
	obs_property_t *mode = obs_properties_add_list(props, "mode", QT_TRANSLATE_NOOP("Plugins", "SRT mode"), OBS_COMBO_TYPE_LIST,
						       OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(mode, QT_TRANSLATE_NOOP("Plugins", "Listener — MyOBS waits, the sender calls in"), "listener");
	obs_property_list_add_string(mode, QT_TRANSLATE_NOOP("Plugins", "Caller — MyOBS calls the sender / server"), "caller");
	obs_property_set_modified_callback(mode, ProtoChanged);
	obs_properties_add_text(props, "host", QT_TRANSLATE_NOOP("Plugins", "Server address"), OBS_TEXT_DEFAULT);
	obs_properties_add_int(props, "port", QT_TRANSLATE_NOOP("Plugins", "Port"), 1, 65535, 1);
	obs_property_t *lat = obs_properties_add_int(props, "latency", QT_TRANSLATE_NOOP("Plugins", "Latency, ms"), 20, 20000, 10);
	obs_property_set_long_description(
		lat, QT_TRANSLATE_NOOP("Plugins", "SRT buffer for repairing lost packets: about 3–4 times the round trip (RTT). Local network 60–120 ms, internet 200–1000 ms."));
	obs_properties_add_text(props, "passphrase", QT_TRANSLATE_NOOP("Plugins", "Passphrase (10–79 characters, empty — no encryption)"), OBS_TEXT_PASSWORD);
	obs_property_t *kl = obs_properties_add_list(props, "pbkeylen", QT_TRANSLATE_NOOP("Plugins", "Encryption key length"), OBS_COMBO_TYPE_LIST,
						     OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(kl, QT_TRANSLATE_NOOP("Plugins", "Automatic"), 0);
	obs_property_list_add_int(kl, "AES-128", 16);
	obs_property_list_add_int(kl, "AES-192", 24);
	obs_property_list_add_int(kl, "AES-256", 32);
	obs_property_t *sid = obs_properties_add_text(props, "streamid", QT_TRANSLATE_NOOP("Plugins", "Stream ID"), OBS_TEXT_DEFAULT);
	obs_property_set_long_description(sid, QT_TRANSLATE_NOOP("Plugins", "SRT streamid: a name a server sorts streams by; usually empty. The sender must have the same."));
	obs_properties_add_text(props, "srt_info",
				QT_TRANSLATE_NOOP("Plugins", "Listener: give the sender (Larix, vMix, OBS, an encoder) the address srt://<this computer's IP>:<port>. Caller: MyOBS connects to srt://<server>:<port>. The input reconnects by itself."),
				OBS_TEXT_INFO);
	obs_property_t *bond = obs_properties_add_bool(
		props, "bond", QT_TRANSLATE_NOOP("Plugins", "Bonding server (SRTLA): phones and encoders over several connections at once"));
	obs_property_set_modified_callback(bond, ProtoChanged);
	obs_properties_add_int(props, "bond_port", QT_TRANSLATE_NOOP("Plugins", "Bonding port (UDP)"), 1, 65535, 1);
	obs_properties_add_text(props, "bond_info",
				QT_TRANSLATE_NOOP("Plugins", "In Moblin, IRL Pro or BELABOX choose SRTLA and give the address srtla://<this computer's IP>:<bonding port> — the sender sends over all its connections (mobile data, Wi-Fi, cable) at once. From the internet the router must pass this UDP port to this computer. A plain SRT sender still works on the SRT port."),
				OBS_TEXT_INFO);
	obs_properties_add_text(props, "url", QT_TRANSLATE_NOOP("Plugins", "Address"), OBS_TEXT_DEFAULT);
	obs_properties_add_text(props, "url_info",
				QT_TRANSLATE_NOOP("Plugins", "Examples: rtmp://server/app/key, rtsp://camera:554/stream, https://…/index.m3u8, udp://@:5000, srt://host:port?mode=caller&latency=200. The input reconnects by itself."),
				OBS_TEXT_INFO);
	myobs::hw::AddProperty(props);
	return props;
}

} // namespace

bool obs_module_load(void)
{
#ifdef MYOBS_NET_HAVE_SRT
	srt_startup();
	srt_setloglevel(3); /* errors only */
#endif
	obs_source_info info = {};
	info.id = kId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE;
	info.get_name = [](void *) { return QT_TRANSLATE_NOOP("Plugins", "Network stream (SRT / URL)"); };
	info.create = [](obs_data_t *settings, obs_source_t *source) -> void * { return new NetInput(source, settings); };
	info.destroy = [](void *data) { delete static_cast<NetInput *>(data); };
	info.update = [](void *data, obs_data_t *settings) { static_cast<NetInput *>(data)->Update(settings); };
	info.get_defaults = [](obs_data_t *s) {
		obs_data_set_default_string(s, "proto", "srt");
		obs_data_set_default_string(s, "mode", "listener");
		obs_data_set_default_int(s, "port", 9000);
		obs_data_set_default_int(s, "latency", 200);
		obs_data_set_default_bool(s, "bond", false);
		obs_data_set_default_int(s, "bond_port", 5000);
		obs_data_set_default_int(s, "pbkeylen", 0);
		obs_data_set_default_bool(s, "hw_decode", true);
		obs_data_set_default_int(s, myobs::hw::kSetting, myobs::hw::kAuto);
	};
	info.get_properties = Properties;
	info.icon_type = OBS_ICON_TYPE_MEDIA;
	obs_register_source(&info);
	return true;
}

void obs_module_unload(void)
{
#ifdef MYOBS_NET_HAVE_SRT
	srt_cleanup();
#endif
}
