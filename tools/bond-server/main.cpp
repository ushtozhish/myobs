// myobs-bond - the MyOBS bonding server for a rented Linux server (VPS).
//
// The field computer (MyOBS) or a phone (Moblin, IRL Pro, BELABOX) sends one SRT stream split over all its
// internet connections (SRTLA). This program:
//   1. receives the connections on UDP <bond_port> and puts them back together (the SRTLA receiver of MyOBS,
//      plugins/common/srtla.hpp), handing the SRT stream to MediaMTX on 127.0.0.1:<srt_port> (path «live»);
//   2. sends the stream on to every platform switched on (YouTube, Telegram, Twitch, any RTMP / RTMPS / SRT),
//      one FFmpeg per platform, copying (no re-encoding: a small server is enough), restarting it when it
//      drops and while the stream comes and goes;
//   3. writes its state every second to /run/myobs-bond/status.json (`myobs-bond status` prints it): the
//      bonding connections, the stream, every platform.
// MyOBS installs it over SSH (core/bondinstall) and drives it by writing /etc/myobs-bond/bond.conf.
//
// bond.conf (written by MyOBS, one setting per line):
//   bond_port=5000
//   srt_port=8890            MediaMTX's SRT port (the studio reads the stream there)
//   api_port=9997            MediaMTX's control API (127.0.0.1 only)
//   rtsp_port=8554           MediaMTX's RTSP (127.0.0.1 only): where the platform senders read the stream
//   broadcast=1              1: the platforms switched on get the stream; 0: none
//   platform=<1|0>\t<id>\t<name>\t<address>     one line per platform (address with the stream key)
//   hold=1                   the platforms never lose the signal: a drop of the stream shows as the last frame
//                            with silence (hold.hpp: the server encodes); 0: the stream copied as it comes
//   hold_size=1920x1080  hold_fps=25/1  hold_kbps=3000  hold_preset=veryfast   what the server encodes
//   slate=1                  after 3 s of the frozen frame the platforms get slate.png (next to bond.conf)

#include "../../plugins/common/srtla.hpp"
#include "hold.hpp"

#include <csignal>
#include <dirent.h>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <sstream>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#ifndef MYOBS_BOND_VERSION
#define MYOBS_BOND_VERSION "dev"
#endif

namespace {

std::string g_confPath = "/etc/myobs-bond/bond.conf";
std::string g_statusPath = "/run/myobs-bond/status.json";
std::string g_logPath = "/var/log/myobs-bond/bond.log"; // the journal: a line a minute + every event
int g_logEvery = 60;                                       // seconds between the minute lines (tests: less)
constexpr long kLogMax = 8L * 1024 * 1024;                 // then bond.log -> bond.log.1 (two files at most)
std::string g_ffmpeg = "ffmpeg";
volatile sig_atomic_t g_stop = 0;

struct Platform {
	bool enabled = false;
	std::string id, name, url;
};

struct Config {
	uint16_t bondPort = 5000, srtPort = 8890, apiPort = 9997, rtspPort = 8554;
	bool broadcast = false;
	bool hold = false;
	bool slate = false; /* the picture next to the settings (slate.png) after a few seconds of the frozen frame */
	hold::Settings holdSet;
	int logEvery = 0; // 0: g_logEvery
	std::vector<Platform> platforms;
};

std::string Trim(std::string s)
{
	while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' '))
		s.pop_back();
	size_t i = 0;
	while (i < s.size() && s[i] == ' ')
		i++;
	return s.substr(i);
}

bool ReadConfig(const std::string &path, Config &c)
{
	std::ifstream f(path);
	if (!f)
		return false;
	Config n;
	std::string line;
	while (std::getline(f, line)) {
		line = Trim(line);
		if (line.empty() || line[0] == '#')
			continue;
		const size_t eq = line.find('=');
		if (eq == std::string::npos)
			continue;
		const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
		auto port = [&](uint16_t &p) {
			const long x = std::strtol(v.c_str(), nullptr, 10);
			if (x > 0 && x < 65536)
				p = (uint16_t)x;
		};
		if (k == "bond_port")
			port(n.bondPort);
		else if (k == "srt_port")
			port(n.srtPort);
		else if (k == "api_port")
			port(n.apiPort);
		else if (k == "rtsp_port")
			port(n.rtspPort);
		else if (k == "log_every_s")
			n.logEvery = std::max(1, (int)std::strtol(v.c_str(), nullptr, 10));
		else if (k == "broadcast")
			n.broadcast = v == "1";
		else if (k == "hold")
			n.hold = v == "1";
		else if (k == "slate")
			n.slate = v == "1";
		else if (k == "hold_size") {
			int w = 0, h = 0;
			if (std::sscanf(v.c_str(), "%dx%d", &w, &h) == 2 && w >= 160 && h >= 90 && w <= 7680 && h <= 4320) {
				n.holdSet.w = w & ~1;
				n.holdSet.h = h & ~1;
			}
		} else if (k == "hold_fps") {
			int a = 0, b = 1;
			if (std::sscanf(v.c_str(), "%d/%d", &a, &b) >= 1 && a > 0 && b > 0 && a / b <= 120) {
				n.holdSet.fpsNum = a;
				n.holdSet.fpsDen = b;
			}
		} else if (k == "hold_kbps") {
			const long x = std::strtol(v.c_str(), nullptr, 10);
			if (x >= 200 && x <= 50000)
				n.holdSet.kbps = (int)x;
		} else if (k == "hold_preset") {
			if (v == "ultrafast" || v == "superfast" || v == "veryfast" || v == "faster" || v == "fast" || v == "medium")
				n.holdSet.preset = v;
		}
		else if (k == "platform") {
			std::vector<std::string> parts;
			std::stringstream ss(v);
			std::string p;
			while (std::getline(ss, p, '\t'))
				parts.push_back(p);
			if (parts.size() >= 4 && !parts[3].empty()) {
				Platform pl;
				pl.enabled = parts[0] == "1";
				pl.id = parts[1];
				pl.name = parts[2];
				pl.url = parts[3];
				n.platforms.push_back(pl);
			}
		}
	}
	c = n;
	return true;
}

std::string JsonEsc(const std::string &s)
{
	std::string o;
	for (unsigned char ch : s) {
		if (ch == '"' || ch == '\\') {
			o += '\\';
			o += (char)ch;
		} else if (ch < 0x20) {
			char b[8];
			std::snprintf(b, sizeof(b), "\\u%04x", ch);
			o += b;
		} else {
			o += (char)ch;
		}
	}
	return o;
}

/* the address without the stream key: shown in the status (the key stays on the server and in MyOBS) */
std::string Masked(const std::string &url)
{
	const size_t scheme = url.find("://");
	const size_t slash = url.rfind('/');
	if (scheme == std::string::npos || slash == std::string::npos || slash <= scheme + 3)
		return url;
	return url.substr(0, slash + 1) + "•••";
}

int64_t NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/* MediaMTX's API on 127.0.0.1: is the stream there, how many bytes came in. A tiny HTTP GET, no library. */
bool StreamState(uint16_t apiPort, bool &ready, uint64_t &bytes, const std::string &path = "live")
{
	ready = false;
	bytes = 0;
	int s = socket(AF_INET, SOCK_STREAM, 0);
	if (s < 0)
		return false;
	timeval tv{1, 0};
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(apiPort);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (connect(s, (sockaddr *)&a, sizeof(a)) != 0) {
		close(s);
		return false;
	}
	const std::string req = "GET /v3/paths/get/" + path + " HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n";
	if (send(s, req.data(), req.size(), 0) != (ssize_t)req.size()) {
		close(s);
		return false;
	}
	std::string r;
	char buf[4096];
	for (;;) {
		const ssize_t n = recv(s, buf, sizeof(buf), 0);
		if (n <= 0)
			break;
		r.append(buf, (size_t)n);
	}
	close(s);
	if (r.compare(0, 12, "HTTP/1.0 200") != 0 && r.compare(0, 12, "HTTP/1.1 200") != 0)
		return true; /* 404: no such path yet = no stream */
	auto field = [&](const char *name) -> std::string {
		const std::string key = std::string("\"") + name + "\":";
		const size_t p = r.find(key);
		if (p == std::string::npos)
			return {};
		size_t e = p + key.size();
		size_t end = r.find_first_of(",}", e);
		return Trim(r.substr(e, end - e));
	};
	ready = field("ready") == "true" || field("available") == "true";
	bytes = std::strtoull(field("bytesReceived").c_str(), nullptr, 10);
	return true;
}

/* one platform: one FFmpeg copying the stream there */
struct Sender {
	Platform cfg;
	pid_t pid = -1;
	int errFd = -1;       /* FFmpeg's stderr (non-blocking) */
	std::string errTail;  /* its last lines: the reason when it stops */
	std::string lastError;
	int64_t startedMs = 0, liveSinceMs = 0, retryAtMs = 0;
	int restarts = 0;
	uint64_t outBytes = 0;
	std::string state = "off"; /* off | waiting | connecting | live | retrying */

	std::string path = "live"; /* what it copies: «live» as it comes, or «out» (the held stream, hold.hpp) */

	void Start(uint16_t rtspPort)
	{
		int pipefd[2];
		if (pipe(pipefd) != 0)
			return;
		const std::string in = "rtsp://127.0.0.1:" + std::to_string(rtspPort) + "/" + path;
		std::string fmt = "flv";
		if (cfg.url.rfind("srt://", 0) == 0)
			fmt = "mpegts";
		pid = fork();
		if (pid == 0) {
			dup2(pipefd[1], 2);
			const int nul = open("/dev/null", O_RDWR);
			dup2(nul, 0);
			dup2(nul, 1);
			close(pipefd[0]);
			close(pipefd[1]);
			setpgid(0, 0);
			std::vector<std::string> args = {g_ffmpeg, "-hide_banner", "-loglevel", "warning", "-nostats",
							 "-rtsp_transport", "tcp", "-i", in, "-map", "0", "-c", "copy"};
			if (fmt == "flv")
				args.insert(args.end(), {"-flvflags", "no_duration_filesize"});
			args.insert(args.end(), {"-f", fmt, cfg.url});
			std::vector<char *> argv;
			for (std::string &a : args)
				argv.push_back(a.data());
			argv.push_back(nullptr);
			execvp(argv[0], argv.data());
			_exit(127);
		}
		close(pipefd[1]);
		if (pid < 0) {
			close(pipefd[0]);
			return;
		}
		errFd = pipefd[0];
		fcntl(errFd, F_SETFL, fcntl(errFd, F_GETFL) | O_NONBLOCK);
		startedMs = NowMs();
		liveSinceMs = 0;
		errTail.clear();
		state = "connecting";
	}

	void ReadErr()
	{
		if (errFd < 0)
			return;
		char b[2048];
		for (;;) {
			const ssize_t n = read(errFd, b, sizeof(b));
			if (n <= 0)
				break;
			errTail.append(b, (size_t)n);
		}
		if (errTail.size() > 4000)
			errTail.erase(0, errTail.size() - 4000);
	}

	void Stop()
	{
		if (pid > 0) {
			kill(-pid, SIGTERM);
			for (int i = 0; i < 30; i++) {
				if (waitpid(pid, nullptr, WNOHANG) == pid) {
					pid = -1;
					break;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
			}
			if (pid > 0) {
				kill(-pid, SIGKILL);
				waitpid(pid, nullptr, 0);
			}
		}
		pid = -1;
		if (errFd >= 0)
			close(errFd);
		errFd = -1;
	}

	static std::string LastLine(const std::string &t)
	{
		std::string s = Trim(t);
		const size_t nl = s.find_last_of('\n');
		return nl == std::string::npos ? s : s.substr(nl + 1);
	}

	/* FFmpeg names the address in its messages: the stream key never goes into the status */
	std::string Hide(std::string t) const
	{
		const std::string masked = Masked(cfg.url);
		for (size_t p; !cfg.url.empty() && (p = t.find(cfg.url)) != std::string::npos;)
			t.replace(p, cfg.url.size(), masked);
		const size_t slash = cfg.url.rfind('/');
		if (slash != std::string::npos && slash + 1 < cfg.url.size()) {
			const std::string key = cfg.url.substr(slash + 1);
			for (size_t p; key.size() >= 4 && (p = t.find(key)) != std::string::npos;)
				t.replace(p, key.size(), "•••");
		}
		return t;
	}

	/* every half second */
	void Step(bool want, bool streamReady, uint16_t rtspPort)
	{
		ReadErr();
		if (pid > 0) {
			int st = 0;
			if (waitpid(pid, &st, WNOHANG) == pid) {
				pid = -1;
				if (errFd >= 0) {
					ReadErr();
					close(errFd);
					errFd = -1;
				}
				lastError = Hide(LastLine(errTail));
				if (lastError.empty())
					lastError = "the sender stopped (exit " + std::to_string(WIFEXITED(st) ? WEXITSTATUS(st) : -1) + ")";
				restarts++;
				const int64_t ranMs = NowMs() - startedMs;
				/* back off when it fails at once (a wrong key), retry fast after a long run (a drop) */
				const int64_t wait = ranMs > 30000 ? 1000 : std::min<int64_t>(2000LL * (1LL << std::min(restarts, 3)), 15000);
				retryAtMs = NowMs() + wait;
				state = "retrying";
			}
		}
		if (!want) {
			if (pid > 0)
				Stop();
			state = "off";
			restarts = 0;
			lastError.clear();
			return;
		}
		if (pid > 0) {
			/* live once it has run a few seconds without stopping */
			if (NowMs() - startedMs > 4000) {
				if (!liveSinceMs)
					liveSinceMs = NowMs();
				state = "live";
				if (NowMs() - startedMs > 60000)
					restarts = 0;
			}
			return;
		}
		if (!streamReady) {
			state = "waiting";
			return;
		}
		if (NowMs() >= retryAtMs)
			Start(rtspPort);
	}
};

void OnSignal(int)
{
	g_stop = 1;
}

void WriteFileAtomic(const std::string &path, const std::string &text)
{
	const std::string tmp = path + ".tmp";
	FILE *f = std::fopen(tmp.c_str(), "wb");
	if (!f)
		return;
	std::fwrite(text.data(), 1, text.size(), f);
	std::fclose(f);
	std::rename(tmp.c_str(), path.c_str());
}

void MakeDirs(const std::string &file)
{
	const size_t slash = file.rfind('/');
	if (slash == std::string::npos)
		return;
	std::string d;
	std::stringstream ss(file.substr(0, slash));
	std::string part;
	while (std::getline(ss, part, '/')) {
		d += "/" + part;
		if (part.empty())
			continue;
		mkdir(d.c_str(), 0755);
	}
}

/* the journal: «2026-12-29 21:04:05  <text>», UTC; a size limit keeps the server's disk safe */
void Journal(const std::string &text)
{
	struct stat st{};
	if (stat(g_logPath.c_str(), &st) == 0 && st.st_size > kLogMax)
		std::rename(g_logPath.c_str(), (g_logPath + ".1").c_str());
	FILE *f = std::fopen(g_logPath.c_str(), "ab");
	if (!f)
		return;
	char ts[32];
	const std::time_t now = std::time(nullptr);
	std::tm tm{};
	gmtime_r(&now, &tm);
	std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
	std::fprintf(f, "%s UTC  %s\n", ts, text.c_str());
	std::fclose(f);
}

/* resident memory of a process in MB (0 unknown) */
double RssMb(pid_t pid)
{
	std::ifstream f("/proc/" + std::to_string(pid) + "/status");
	std::string line;
	while (std::getline(f, line))
		if (line.rfind("VmRSS:", 0) == 0)
			return std::strtod(line.c_str() + 6, nullptr) / 1024.0;
	return 0;
}

/* the MediaMTX process (by its name) */
pid_t FindPid(const char *name)
{
	DIR *d = opendir("/proc");
	if (!d)
		return 0;
	pid_t found = 0;
	while (dirent *e = readdir(d)) {
		const pid_t pid = (pid_t)std::atoi(e->d_name);
		if (pid <= 0)
			continue;
		std::ifstream f(std::string("/proc/") + e->d_name + "/comm");
		std::string comm;
		std::getline(f, comm);
		if (comm == name) {
			found = pid;
			break;
		}
	}
	closedir(d);
	return found;
}

std::string MemLine()
{
	std::ifstream f("/proc/meminfo");
	std::string line;
	long total = 0, avail = 0;
	while (std::getline(f, line)) {
		if (line.rfind("MemTotal:", 0) == 0)
			total = std::strtol(line.c_str() + 9, nullptr, 10);
		else if (line.rfind("MemAvailable:", 0) == 0)
			avail = std::strtol(line.c_str() + 13, nullptr, 10);
	}
	std::ifstream la("/proc/loadavg");
	double l1 = 0;
	la >> l1;
	char b[96];
	std::snprintf(b, sizeof(b), "server memory free %ld of %ld MB, load %.2f", avail / 1024, total / 1024, l1);
	return b;
}

int Run()
{
	std::signal(SIGTERM, OnSignal);
	std::signal(SIGINT, OnSignal);
	std::signal(SIGPIPE, SIG_IGN);
	MakeDirs(g_statusPath);
	MakeDirs(g_logPath);
	Journal(std::string("myobs-bond ") + MYOBS_BOND_VERSION + " started");

	Config cfg;
	if (!ReadConfig(g_confPath, cfg))
		std::fprintf(stderr, "myobs-bond: no %s yet, defaults\n", g_confPath.c_str());
	myobs::srtla::Receiver rx;
	std::string rxError;
	uint16_t rxPort = 0;
	auto startRx = [&]() {
		rxError.clear();
		if (rx.Start(cfg.bondPort, "127.0.0.1", cfg.srtPort, &rxError))
			rxPort = cfg.bondPort;
		else
			rxPort = 0;
		std::fprintf(stderr, "myobs-bond: bonding on UDP %u -> SRT 127.0.0.1:%u %s\n", cfg.bondPort, cfg.srtPort,
			     rxPort ? "ok" : rxError.c_str());
	};
	startRx();

	std::map<std::string, Sender> senders;
	hold::Holder holder(g_ffmpeg, cfg.rtspPort);
	bool lastHeld = false;
	int64_t heldLongest = 0;
	struct stat lastSt{};
	stat(g_confPath.c_str(), &lastSt);
	const int64_t started = NowMs();
	uint64_t lastBytes = 0;
	int64_t lastBytesMs = NowMs();
	double inKbps = 0;
	int tick = 0;
	int64_t lastLog = 0;
	bool lastReady = false;
	std::map<std::string, std::string> lastState; // platform id -> state
	std::map<std::string, bool> lastLinks;        // address -> seen

	while (!g_stop) {
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		tick++;
		/* the settings changed (MyOBS wrote them): take them over */
		struct stat st{};
		if (stat(g_confPath.c_str(), &st) == 0 && (st.st_mtim.tv_sec != lastSt.st_mtim.tv_sec ||
							     st.st_mtim.tv_nsec != lastSt.st_mtim.tv_nsec || st.st_size != lastSt.st_size)) {
			lastSt = st;
			Config n;
			if (ReadConfig(g_confPath, n)) {
				const bool rxChanged = n.bondPort != cfg.bondPort || n.srtPort != cfg.srtPort;
				cfg = n;
				if (rxChanged)
					startRx();
				std::fprintf(stderr, "myobs-bond: settings read: broadcast %d, %zu platform(s)\n", cfg.broadcast ? 1 : 0,
					     cfg.platforms.size());
			}
		}
		bool ready = false;
		uint64_t bytes = 0;
		const bool apiOk = StreamState(cfg.apiPort, ready, bytes);
		const int64_t now = NowMs();
		if (now - lastBytesMs >= 1000) {
			inKbps = bytes >= lastBytes ? (double)(bytes - lastBytes) * 8.0 / (double)(now - lastBytesMs) : 0.0;
			lastBytes = bytes;
			lastBytesMs = now;
		}

		/* the held stream: encoded here while the broadcast is on (hold.hpp) */
		bool anyOn = false;
		for (const Platform &p : cfg.platforms)
			anyOn = anyOn || p.enabled;
		hold::Settings hset = cfg.holdSet;
		if (cfg.slate) {
			const std::string dir = g_confPath.substr(0, g_confPath.rfind('/') + 1);
			hset.slate = dir + "slate.png";
			struct stat ss{};
			hset.slateStamp = stat(hset.slate.c_str(), &ss) == 0 ? (int64_t)ss.st_mtim.tv_sec * 1000 + ss.st_mtim.tv_nsec / 1000000 : 0;
		}
		holder.Want(cfg.hold && cfg.broadcast && anyOn, hset);
		const hold::State hs = holder.Get();
		bool outReady = false;
		if (cfg.hold) {
			uint64_t ob = 0;
			StreamState(cfg.apiPort, outReady, ob, hold::Holder::Path());
		}
		{
			const bool held = hs.running && !hs.live && hs.holds > 0;
			if (held != lastHeld) {
				Journal(held ? "EVENT the stream dropped: the platforms get the last frame and silence"
					     : "EVENT the live picture is back (held " + std::to_string((long long)(heldLongest / 1000)) + " s)");
				lastHeld = held;
			}
			heldLongest = held ? hs.heldMs : heldLongest;
			if (hs.slow)
				std::fprintf(stderr, "myobs-bond: the encoder is %d ms behind (the server is too slow for this picture)\n", hs.lagMs);
		}

		/* platforms: a sender per platform, gone ones stopped */
		std::map<std::string, bool> seen;
		const std::string path = cfg.hold ? hold::Holder::Path() : std::string("live");
		for (const Platform &p : cfg.platforms) {
			Sender &s = senders[p.id];
			if ((s.cfg.url != p.url || s.path != path) && s.pid > 0)
				s.Stop(); /* a new address or key, held or not: start over */
			s.cfg = p;
			s.path = path;
			seen[p.id] = true;
			s.Step(cfg.broadcast && p.enabled, cfg.hold ? outReady : ready, cfg.rtspPort);
		}
		for (auto it = senders.begin(); it != senders.end();) {
			if (!seen.count(it->first)) {
				it->second.Stop();
				it = senders.erase(it);
			} else {
				++it;
			}
		}

		/* events: the stream, every platform, every connection */
		if (ready != lastReady) {
			Journal(ready ? "EVENT the stream arrived" : "EVENT the stream is gone");
			lastReady = ready;
		}
		for (const Platform &p : cfg.platforms) {
			const Sender &sd = senders[p.id];
			std::string &was = lastState[p.id];
			if (sd.state != was) {
				Journal("EVENT platform «" + p.name + "»: " + (was.empty() ? "-" : was) + " -> " + sd.state +
					(sd.state == "retrying" && !sd.lastError.empty() ? " (" + sd.lastError + ")" : ""));
				was = sd.state;
			}
		}
		{
			std::map<std::string, bool> now;
			for (const auto &g : rx.Stats())
				for (const auto &c : g.conns)
					if (c.idleMs < 3000)
						now[c.address] = true;
			for (const auto &kv : now)
				if (!lastLinks.count(kv.first))
					Journal("EVENT connection " + kv.first + " arrived");
			for (const auto &kv : lastLinks)
				if (!now.count(kv.first))
					Journal("EVENT connection " + kv.first + " went silent");
			lastLinks = now;
		}
		/* the minute line */
		const int every = cfg.logEvery > 0 ? cfg.logEvery : g_logEvery;
		if (now - lastLog >= every * 1000LL) {
			lastLog = now;
			std::string l = "STATE stream " + std::string(ready ? "on" : "off") + " " + std::to_string((long long)inKbps) + " kbit/s;";
			for (const auto &g : rx.Stats())
				for (const auto &c : g.conns)
					l += " link " + c.address + " " + std::to_string((long long)c.kbps) + " kbit/s idle " +
					     std::to_string((long long)c.idleMs) + " ms;";
			double ff = 0;
			for (const Platform &p : cfg.platforms) {
				const Sender &sd = senders[p.id];
				l += " «" + p.name + "» " + sd.state + " restarts " + std::to_string(sd.restarts) + ";";
				if (sd.pid > 0)
					ff += RssMb(sd.pid);
			}
			char mem[160];
			const pid_t mtx = FindPid("mediamtx");
			std::snprintf(mem, sizeof(mem), " memory MB: myobs-bond %.1f, mediamtx %.1f, ffmpeg %.1f; ", RssMb(getpid()),
				      mtx ? RssMb(mtx) : 0.0, ff);
			Journal(l + mem + MemLine());
		}

		if (tick % 2)
			continue;
		/* the state, every second */
		std::string j = "{\"version\":\"" MYOBS_BOND_VERSION "\",\"uptime_s\":" + std::to_string((now - started) / 1000);
		j += ",\"time\":" + std::to_string((long long)std::time(nullptr));
		j += ",\"bond\":{\"port\":" + std::to_string(cfg.bondPort) + ",\"ok\":" + (rxPort ? "true" : "false") +
		     ",\"error\":\"" + JsonEsc(rxError) + "\",\"groups\":[";
		const auto groups = rx.Stats();
		for (size_t g = 0; g < groups.size(); g++) {
			j += g ? ",{" : "{";
			j += "\"kbps\":" + std::to_string((long long)groups[g].kbps) + ",\"links\":[";
			for (size_t c = 0; c < groups[g].conns.size(); c++) {
				const auto &cs = groups[g].conns[c];
				j += c ? ",{" : "{";
				j += "\"addr\":\"" + JsonEsc(cs.address) + "\",\"kbps\":" + std::to_string((long long)cs.kbps) +
				     ",\"idle_ms\":" + std::to_string((long long)cs.idleMs) + "}";
			}
			j += "]}";
		}
		j += "]},\"stream\":{\"api\":" + std::string(apiOk ? "true" : "false") + ",\"ready\":" + (ready ? "true" : "false") +
		     ",\"kbps\":" + std::to_string((long long)inKbps) + ",\"bytes\":" + std::to_string((unsigned long long)bytes) + "}";
		j += ",\"hold\":{\"on\":" + std::string(cfg.hold ? "true" : "false") + ",\"running\":" + (hs.running ? "true" : "false") +
		     ",\"live\":" + (hs.live ? "true" : "false") + ",\"held_ms\":" + std::to_string((long long)hs.heldMs) +
		     ",\"holds\":" + std::to_string((long long)hs.holds) + ",\"lag_ms\":" + std::to_string(hs.lagMs) +
		     ",\"slow\":" + (hs.slow ? "true" : "false") + ",\"error\":\"" + JsonEsc(hs.error) + "\"}";
		j += ",\"broadcast\":" + std::string(cfg.broadcast ? "true" : "false") + ",\"platforms\":[";
		bool first = true;
		for (const Platform &p : cfg.platforms) {
			const Sender &s = senders[p.id];
			j += first ? "{" : ",{";
			first = false;
			j += "\"id\":\"" + JsonEsc(p.id) + "\",\"name\":\"" + JsonEsc(p.name) + "\",\"address\":\"" + JsonEsc(Masked(p.url)) +
			     "\",\"enabled\":" + (p.enabled ? "true" : "false") + ",\"state\":\"" + s.state + "\",\"live_s\":" +
			     std::to_string(s.liveSinceMs && s.state == "live" ? (now - s.liveSinceMs) / 1000 : 0) +
			     ",\"restarts\":" + std::to_string(s.restarts) + ",\"error\":\"" + JsonEsc(s.lastError) + "\"}";
		}
		j += "]}\n";
		WriteFileAtomic(g_statusPath, j);
	}
	for (auto &kv : senders)
		kv.second.Stop();
	holder.Stop();
	rx.Stop();
	return 0;
}

} // namespace

int main(int argc, char **argv)
{
	std::string cmd = argc > 1 ? argv[1] : "help";
	for (int i = 2; i + 1 < argc; i += 2) {
		const std::string k = argv[i], v = argv[i + 1];
		if (k == "--config")
			g_confPath = v;
		else if (k == "--status")
			g_statusPath = v;
		else if (k == "--ffmpeg")
			g_ffmpeg = v;
		else if (k == "--log")
			g_logPath = v;
	}
	if (cmd == "run")
		return Run();
	if (cmd == "version") {
		std::printf("%s\n", MYOBS_BOND_VERSION);
		return 0;
	}
	if (cmd == "log") { /* the journal, older file first */
		for (const std::string &p : {g_logPath + ".1", g_logPath}) {
			std::ifstream f(p);
			if (f) {
				std::stringstream ss;
				ss << f.rdbuf();
				std::fputs(ss.str().c_str(), stdout);
			}
		}
		return 0;
	}
	if (cmd == "status") {
		std::ifstream f(g_statusPath);
		if (!f) {
			std::printf("{\"error\":\"not running\"}\n");
			return 1;
		}
		std::stringstream ss;
		ss << f.rdbuf();
		std::fputs(ss.str().c_str(), stdout);
		return 0;
	}
	std::printf("myobs-bond %s - the MyOBS bonding server\n"
		    "  myobs-bond run [--config FILE] [--status FILE] [--ffmpeg PATH]\n"
		    "  myobs-bond status\n"
		    "  myobs-bond log      (the journal: a line a minute and every event)\n"
		    "  myobs-bond version\n",
		    MYOBS_BOND_VERSION);
	return cmd == "help" ? 0 : 2;
}
