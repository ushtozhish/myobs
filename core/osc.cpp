#include "osc.hpp"
#include "messages.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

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
	for (size_t t = 1; t < tags.size(); t++) {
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
	for (const CommandArg &a : m.args) {
		if (!a.isNumber)
			tags += 's';
		else if (std::fabs(a.number - std::round(a.number)) < 1e-9 && std::fabs(a.number) < 2147483647.0)
			tags += 'i';
		else
			tags += 'f';
	}
	PutString(out, tags);
	for (size_t i = 0; i < m.args.size(); i++) {
		const CommandArg &a = m.args[i];
		if (tags[i + 1] == 's') {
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
		CloseSock((uintptr_t)s);
	}
	freeaddrinfo(res);
	return ok;
}

} // namespace myobs
