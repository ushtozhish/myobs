#include "osc.hpp"
#include "messages.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using SockLen = int;
static void CloseSock(uintptr_t s)
{
	closesocket((SOCKET)s);
}
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using SockLen = socklen_t;
static void CloseSock(uintptr_t s)
{
	close((int)s);
}
#endif

namespace myobs {

namespace {

constexpr uintptr_t kNoSocket = ~(uintptr_t)0;

bool NetStart()
{
#ifdef _WIN32
	static const bool ok = [] {
		WSADATA wsa;
		return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
	}();
	return ok;
#else
	return true;
#endif
}

uint32_t Be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

void Put32(std::vector<uint8_t> &out, uint32_t v)
{
	out.push_back((uint8_t)(v >> 24));
	out.push_back((uint8_t)(v >> 16));
	out.push_back((uint8_t)(v >> 8));
	out.push_back((uint8_t)v);
}

/* an OSC string: zero-terminated, padded to 4 bytes */
bool ReadString(const uint8_t *data, size_t size, size_t &p, std::string &out)
{
	const size_t start = p;
	while (p < size && data[p])
		p++;
	if (p >= size)
		return false;
	out.assign((const char *)data + start, p - start);
	p = (p + 4) & ~(size_t)3;
	return p <= size;
}

void PutString(std::vector<uint8_t> &out, const std::string &s)
{
	out.insert(out.end(), s.begin(), s.end());
	out.push_back(0);
	while (out.size() % 4)
		out.push_back(0);
}

bool ParseMessage(const uint8_t *data, size_t size, OscMessage &m)
{
	size_t p = 0;
	if (!ReadString(data, size, p, m.address) || m.address.empty() || m.address[0] != '/')
		return false;
	m.args.clear();
	if (p >= size)
		return true; /* no type tags: no arguments (old senders) */
	std::string tags;
	if (!ReadString(data, size, p, tags) || tags.empty() || tags[0] != ',')
		return false;
	m.types.clear();
	for (size_t t = 1; t < tags.size(); t++) {
		const size_t before = m.args.size();
		struct TagOf { /* the received tag of each argument (after the switch) */
			OscMessage &m;
			size_t before;
			char tag;
			~TagOf()
			{
				if (m.args.size() > before) {
					m.types.resize(before, '?');
					m.types += tag == 'S' ? 's' : tag == 'h' ? 'i' : tag == 'd' ? 'f' : tag;
				}
			}
		} tagOf{m, before, tags[t]};
		switch (tags[t]) {
		case 'i':
			if (p + 4 > size)
				return false;
			m.args.emplace_back((double)(int32_t)Be32(data + p));
			p += 4;
			break;
		case 'f': {
			if (p + 4 > size)
				return false;
			const uint32_t bits = Be32(data + p);
			float f;
			std::memcpy(&f, &bits, 4);
			m.args.emplace_back((double)f);
			p += 4;
			break;
		}
		case 'h':
		case 'd': {
			if (p + 8 > size)
				return false;
			const uint64_t bits = (uint64_t)Be32(data + p) << 32 | Be32(data + p + 4);
			if (tags[t] == 'h') {
				m.args.emplace_back((double)(int64_t)bits);
			} else {
				double d;
				std::memcpy(&d, &bits, 8);
				m.args.emplace_back(d);
			}
			p += 8;
			break;
		}
		case 's':
		case 'S': {
			std::string s;
			if (!ReadString(data, size, p, s))
				return false;
			m.args.emplace_back(s);
			break;
		}
		case 'T':
			m.args.emplace_back(1.0);
			break;
		case 'F':
			m.args.emplace_back(0.0);
			break;
		case 'N':
		case 'I':
			break;
		case 'b': {
			if (p + 4 > size)
				return false;
			const size_t n = Be32(data + p);
			p += 4;
			if (n > size - p)
				return false;
			p = (p + n + 3) & ~(size_t)3;
			if (p > size)
				return false;
			break;
		}
		default:
			return false; /* unknown type: its size is unknown, the rest cannot be read */
		}
	}
	return true;
}

bool ParsePacket(const uint8_t *data, size_t size, std::vector<OscMessage> &out, int depth)
{
	if (size < 4 || depth > 8)
		return false;
	if (size >= 8 && std::memcmp(data, "#bundle", 8) == 0) {
		size_t p = 16; /* "#bundle\0" + time tag */
		if (p > size)
			return false;
		while (p + 4 <= size) {
			const size_t n = Be32(data + p);
			p += 4;
			if (n > size - p || !ParsePacket(data + p, n, out, depth + 1))
				return false;
			p += n;
		}
		return p == size;
	}
	OscMessage m;
	if (!ParseMessage(data, size, m))
		return false;
	out.push_back(std::move(m));
	return true;
}

} // namespace

bool ParseOsc(const uint8_t *data, size_t size, std::vector<OscMessage> &out)
{
	return ParsePacket(data, size, out, 0);
}

std::vector<uint8_t> EncodeOsc(const OscMessage &m)
{
	std::vector<uint8_t> out;
	PutString(out, m.address);
	std::string tags = ",";
	for (size_t k = 0; k < m.args.size(); k++) {
		const CommandArg &a = m.args[k];
		const char want = k < m.types.size() ? m.types[k] : 0;
		if (want == 'i' || want == 'f' || want == 's' || want == 'T' || want == 'F')
			tags += want;
		else if (!a.isNumber)
			tags += 's';
		else if (std::fabs(a.number - std::round(a.number)) < 1e-9 && std::fabs(a.number) < 2147483647.0)
			tags += 'i';
		else
			tags += 'f';
	}
	PutString(out, tags);
	for (size_t i = 0; i < m.args.size(); i++) {
		const CommandArg &a = m.args[i];
		if (tags[i + 1] == 'T' || tags[i + 1] == 'F') {
			/* no data */
		} else if (tags[i + 1] == 's') {
			PutString(out, a.text);
		} else if (tags[i + 1] == 'i') {
			Put32(out, (uint32_t)(int32_t)std::lround(a.number));
		} else {
			const float f = (float)a.number;
			uint32_t bits;
			std::memcpy(&bits, &f, 4);
			Put32(out, bits);
		}
	}
	return out;
}

std::vector<std::string> LocalIPv4()
{
	std::vector<std::string> out;
	if (!NetStart())
		return out;
	char host[256] = {};
	if (gethostname(host, sizeof(host) - 1) != 0)
		return out;
	addrinfo hints = {};
	hints.ai_family = AF_INET;
	addrinfo *res = nullptr;
	if (getaddrinfo(host, nullptr, &hints, &res) != 0)
		return out;
	for (addrinfo *a = res; a; a = a->ai_next) {
		char ip[64] = {};
		inet_ntop(AF_INET, &((sockaddr_in *)a->ai_addr)->sin_addr, ip, sizeof(ip));
		const std::string s = ip;
		if (!s.empty() && s.rfind("127.", 0) != 0 && std::find(out.begin(), out.end(), s) == out.end())
			out.push_back(s);
	}
	freeaddrinfo(res);
	return out;
}

bool OscServer::Start(uint16_t port, Callback callback)
{
	Stop();
	error_.clear();
	if (!NetStart()) {
		error_ = QT_TRANSLATE_NOOP("Core", "network unavailable (WSAStartup)");
		return false;
	}
	const auto s = (uintptr_t)socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#ifdef _WIN32
	if ((SOCKET)s == INVALID_SOCKET) {
#else
	if ((int)s < 0) {
#endif
		error_ = QT_TRANSLATE_NOOP("Core", "could not create the UDP socket");
		return false;
	}
	/* a burst of messages (a controller sending a whole page, 200 at once) while this computer is busy must not
	 * overflow the socket's queue: the default (64 KB on Windows) lost a few in the crash test */
	const int rcvbuf = 1024 * 1024;
	setsockopt((decltype(socket(0, 0, 0)))s, SOL_SOCKET, SO_RCVBUF, (const char *)&rcvbuf, sizeof(rcvbuf));
	sockaddr_in addr = {};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind((decltype(socket(0, 0, 0)))s, (sockaddr *)&addr, sizeof(addr)) != 0) {
		CloseSock(s);
		error_ = Fill(kMsgPortBusy, std::to_string(port));
		return false;
	}
	/* the loop wakes up 5 times a second to see Stop() */
#ifdef _WIN32
	DWORD timeout = 200;
	setsockopt((SOCKET)s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
#else
	timeval tv = {0, 200000};
	setsockopt((int)s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
	socket_ = s;
	port_ = port;
	callback_ = std::move(callback);
	running_ = true;
	thread_ = std::thread([this]() { Loop(); });
	return true;
}

void OscServer::Stop()
{
	running_ = false;
	if (thread_.joinable())
		thread_.join();
	if (socket_ != kNoSocket) {
		CloseSock(socket_);
		socket_ = kNoSocket;
	}
}

void OscServer::Loop()
{
	std::vector<uint8_t> buf(65536);
	while (running_.load()) {
		sockaddr_in from = {};
		SockLen len = sizeof(from);
		const int n = (int)recvfrom((decltype(socket(0, 0, 0)))socket_, (char *)buf.data(), (int)buf.size(), 0,
					    (sockaddr *)&from, &len);
		if (n <= 0)
			continue; /* timeout (or a closed port on Windows: ICMP) */
		std::vector<OscMessage> msgs;
		if (!ParseOsc(buf.data(), (size_t)n, msgs))
			continue;
		char ip[64] = {};
		inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
		for (const OscMessage &m : msgs) {
			received_++;
			OscLogAdd(false, ip, m);
			if (callback_)
				callback_(m, ip);
		}
	}
}

bool OscServer::Send(const std::string &host, uint16_t port, const OscMessage &m)
{
	if (!NetStart() || host.empty() || !port)
		return false;
	addrinfo hints = {};
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_DGRAM;
	addrinfo *res = nullptr;
	if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res)
		return false;
	const auto s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	bool ok = false;
#ifdef _WIN32
	if (s != INVALID_SOCKET) {
#else
	if (s >= 0) {
#endif
		const std::vector<uint8_t> data = EncodeOsc(m);
		ok = sendto(s, (const char *)data.data(), (int)data.size(), 0, res->ai_addr, (SockLen)res->ai_addrlen) ==
		     (int)data.size();
		if (m.address.rfind("/myobs/tally/", 0) != 0 && m.address != "/myobs/record/state") /* not the feedback */
			OscLogAdd(true, host + ":" + std::to_string(port) + (ok ? "" : " (not sent)"), m);
		CloseSock((uintptr_t)s);
	}
	freeaddrinfo(res);
	return ok;
}

/* ---- typed arguments, targets, monitor, «osc/send» ---- */

bool OscArgsFromWords(const std::vector<std::string> &words, OscMessage &m)
{
	for (const std::string &w : words) {
		if (w.empty())
			continue;
		auto number = [](const std::string &t, double &v) {
			char *end = nullptr;
			v = std::strtod(t.c_str(), &end);
			return end != t.c_str() && *end == 0;
		};
		double v = 0.0;
		std::string low;
		for (char c : w)
			low += (char)std::tolower((unsigned char)c);
		if (w.size() > 2 && w[1] == ':' && (w[0] == 'i' || w[0] == 'f' || w[0] == 's')) {
			const std::string rest = w.substr(2);
			if (w[0] == 's') {
				m.args.emplace_back(rest);
			} else {
				if (!number(rest, v))
					return false;
				m.args.emplace_back(v);
			}
			m.types.resize(m.args.size() - 1, '?');
			m.types += w[0];
		} else if (low == "true" || low == "t" || low == "false" || low == "f") {
			const bool on = low == "true" || low == "t";
			m.args.emplace_back(on ? 1.0 : 0.0);
			m.types.resize(m.args.size() - 1, '?');
			m.types += on ? 'T' : 'F';
		} else if (number(w, v)) {
			m.args.emplace_back(v);
		} else {
			m.args.emplace_back(w);
		}
	}
	return true;
}

std::string OscToText(const OscMessage &m)
{
	std::string t = m.address;
	for (size_t i = 0; i < m.args.size(); i++) {
		const char ty = i < m.types.size() ? m.types[i] : 0;
		if (ty == 'T' || ty == 'F')
			t += ty == 'T' ? " true" : " false";
		else if (ty == 's' || !m.args[i].isNumber)
			t += " \"" + m.args[i].text + "\"";
		else if (ty == 'f' && std::fabs(m.args[i].number - std::round(m.args[i].number)) < 1e-9)
			t += " " + m.args[i].text + ".0";
		else
			t += " " + m.args[i].text;
	}
	return t;
}

namespace {
std::mutex &OscMutex()
{
	static std::mutex m;
	return m;
}
std::vector<OscTarget> &TargetList()
{
	static std::vector<OscTarget> t;
	return t;
}
std::deque<std::string> &LogLines()
{
	static std::deque<std::string> l;
	return l;
}
std::atomic<uint64_t> g_oscLogCount{0};
} // namespace

void SetOscTargets(std::vector<OscTarget> targets)
{
	std::lock_guard<std::mutex> lock(OscMutex());
	TargetList() = std::move(targets);
}

std::vector<OscTarget> OscTargets()
{
	std::lock_guard<std::mutex> lock(OscMutex());
	return TargetList();
}

bool ResolveOscTarget(const std::string &what, std::string &host, uint16_t &port)
{
	{
		std::lock_guard<std::mutex> lock(OscMutex());
		for (const OscTarget &t : TargetList())
			if (t.name == what) {
				host = t.host;
				port = t.port;
				return !host.empty() && port;
			}
		bool number = !what.empty();
		for (char c : what)
			number = number && c >= '0' && c <= '9';
		if (number) { /* the target's number from 1 */
			const size_t n = (size_t)std::atoi(what.c_str());
			if (n >= 1 && n <= TargetList().size()) {
				host = TargetList()[n - 1].host;
				port = TargetList()[n - 1].port;
				return !host.empty() && port;
			}
		}
	}
	const size_t colon = what.rfind(':');
	if (colon == std::string::npos || colon == 0)
		return false;
	const int p = std::atoi(what.c_str() + colon + 1);
	if (p < 1 || p > 65535)
		return false;
	host = what.substr(0, colon);
	port = (uint16_t)p;
	return true;
}

std::string OscValueWord(OscValueType type, const std::string &value)
{
	switch (type) {
	case OscValueType::None:
		return std::string();
	case OscValueType::Int:
		return "i:" + (value.empty() ? std::string("1") : value);
	case OscValueType::Float:
		return "f:" + (value.empty() ? std::string("0") : value);
	case OscValueType::Text:
		return "s:" + value;
	case OscValueType::OnOff: {
		std::string low;
		for (char c : value)
			low += (char)std::tolower((unsigned char)c);
		return low == "false" || low == "off" || low == "0" || low == "f" ? "false" : "true";
	}
	case OscValueType::Words:
		return value;
	}
	return value;
}

OscValueType ParseOscValue(const std::string &word, std::string &value)
{
	value.clear();
	if (word.empty())
		return OscValueType::None;
	if (word.size() >= 2 && word[1] == ':' && (word[0] == 'i' || word[0] == 'f' || word[0] == 's')) {
		value = word.substr(2);
		return word[0] == 'i' ? OscValueType::Int : word[0] == 'f' ? OscValueType::Float : OscValueType::Text;
	}
	std::string low;
	for (char c : word)
		low += (char)std::tolower((unsigned char)c);
	if (low == "true" || low == "t" || low == "false" || low == "f") {
		value = low == "true" || low == "t" ? "true" : "false";
		return OscValueType::OnOff;
	}
	if (word.find(' ') != std::string::npos) {
		value = word;
		return OscValueType::Words;
	}
	char *end = nullptr;
	const double v = std::strtod(word.c_str(), &end);
	value = word;
	if (end != word.c_str() && *end == 0)
		return std::fabs(v - std::round(v)) < 1e-12 && word.find('.') == std::string::npos ? OscValueType::Int : OscValueType::Float;
	return OscValueType::Text;
}

const std::vector<OscDevicePreset> &OscDevicePresets()
{
	using T = OscValueType;
	static const std::vector<OscDevicePreset> list = {
		{"resolume", "Resolume Arena", 7000,
		 QT_TRANSLATE_NOOP("Core", "In Resolume: Preferences → OSC → OSC Input on, port 7000. The address of any button: Shortcuts → Edit OSC, click it."),
		 {{"/composition/layers/1/clips/1/connect", T::Int, "1", QT_TRANSLATE_NOOP("Core", "start clip 1 of layer 1")},
		  {"/composition/layers/1/video/opacity", T::Float, "0.5", QT_TRANSLATE_NOOP("Core", "opacity of layer 1: 0.5 = 50 %")},
		  {"/composition/columns/1/connect", T::Int, "1", QT_TRANSLATE_NOOP("Core", "start column 1")}}},
		{"qlab", "QLab", 53000, QT_TRANSLATE_NOOP("Core", "QLab listens on UDP port 53000 (Workspace Settings → Network)."),
		 {{"/go", T::None, "", QT_TRANSLATE_NOOP("Core", "GO — the next cue")},
		  {"/cue/1/start", T::None, "", QT_TRANSLATE_NOOP("Core", "start cue number 1")},
		  {"/stop", T::None, "", QT_TRANSLATE_NOOP("Core", "stop everything")}}},
		{"companion", "Bitfocus Companion", 12321,
		 QT_TRANSLATE_NOOP("Core", "In Companion's settings: OSC listener on, port 12321. A button = page / row / column."),
		 {{"/location/1/0/0/press", T::None, "", QT_TRANSLATE_NOOP("Core", "press the button: page 1, row 0, column 0")},
		  {"/press/bank/1/1", T::None, "", QT_TRANSLATE_NOOP("Core", "older address (page 1, button 1): switch on «deprecated OSC» in Companion")}}},
		{"eos", "ETC Eos", 8000,
		 QT_TRANSLATE_NOOP("Core", "On the Eos desk: Setup → System → Show Control → OSC: OSC RX on, UDP RX port (ETC suggests 8000)."),
		 {{"/eos/cue/1/fire", T::None, "", QT_TRANSLATE_NOOP("Core", "fire cue 1")}}},
	};
	return list;
}

const OscDevicePreset *FindOscDevicePreset(const std::string &id)
{
	for (const OscDevicePreset &p : OscDevicePresets())
		if (id == p.id)
			return &p;
	return nullptr;
}

void OscLogAdd(bool out, const std::string &peer, const OscMessage &m)
{
	const auto now = std::chrono::system_clock::now();
	const std::time_t tt = std::chrono::system_clock::to_time_t(now);
	const int ms = (int)(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
	std::tm tm = {};
#ifdef _WIN32
	localtime_s(&tm, &tt);
#else
	localtime_r(&tt, &tm);
#endif
	char stamp[32];
	std::snprintf(stamp, sizeof(stamp), "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
	std::string line = std::string(stamp) + (out ? "  \xE2\x86\x92 " : "  \xE2\x86\x90 ") + peer + "  " + OscToText(m);
	std::lock_guard<std::mutex> lock(OscMutex());
	LogLines().push_back(std::move(line));
	while (LogLines().size() > 500)
		LogLines().pop_front();
	g_oscLogCount++;
}

std::vector<std::string> OscLogRecent(size_t max)
{
	std::lock_guard<std::mutex> lock(OscMutex());
	const auto &l = LogLines();
	const size_t from = l.size() > max ? l.size() - max : 0;
	return std::vector<std::string>(l.begin() + (long)from, l.end());
}

uint64_t OscLogCount()
{
	return g_oscLogCount.load();
}

void RegisterOscCommands()
{
	/* osc/send <target> <address> [args…]: an argument given with spaces (one field of the picker) is
	 * split into words */
	Commands().Register("osc/send", [](const CommandArgs &a) {
		std::string host;
		uint16_t port = 0;
		if (a.size() < 2 || !ResolveOscTarget(a[0].text, host, port))
			return false;
		OscMessage m;
		m.address = a[1].text;
		if (m.address.empty() || m.address[0] != '/')
			return false;
		std::vector<std::string> words;
		for (size_t i = 2; i < a.size(); i++) {
			const std::string &t = a[i].text;
			if (t.rfind("s:", 0) == 0) { /* a string keeps its spaces */
				words.push_back(t);
				continue;
			}
			size_t p = 0;
			while (p < t.size()) {
				const size_t q = t.find(' ', p);
				const std::string w = t.substr(p, q == std::string::npos ? std::string::npos : q - p);
				if (!w.empty())
					words.push_back(w);
				if (q == std::string::npos)
					break;
				p = q + 1;
			}
		}
		if (!OscArgsFromWords(words, m))
			return false;
		return OscServer::Send(host, port, m);
	});
}

} // namespace myobs
