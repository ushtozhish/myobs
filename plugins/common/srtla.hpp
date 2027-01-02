// SRTLA - SRT over several internet connections at once (link aggregation, «bonding»), the protocol of BELABOX
// (github.com/BELABOX/srtla), spoken by Moblin, IRL Pro, BELABOX and srtla_rec / OpenIRL servers.
//
// Receiver: the bonding server built into MyOBS. Phones and bonding encoders send to it over all their
// connections (mobile modems, Wi-Fi, cable); it puts the packets back together and hands them to an SRT
// listener of MyOBS (an «+ SRT» input) on 127.0.0.1. SRT itself repairs order and losses.
// Sender: MyOBS's own SRT output over several connections of this computer. The SRT output calls a local port;
// every packet goes out over the connection with the most room (window / packets in flight), losses shrink a
// connection's window, acknowledgements widen it - a slow or dead link gets less and less, a good one more.
// The sender sits between the SRT output and the network, so it also sees how the SRT stream is doing (Flow:
// packets sent and not yet acknowledged, the receiver's round trip and rate, retransmissions) - the signals of
// the adaptive bitrate (core/abr.hpp). «Direct» mode: one plain connection, no SRTLA (a relay for an ordinary
// SRT caller that wants the same signals).
//
// Protocol (all big-endian): 2-byte type. REG1 (0x9200) + 256-byte id: a new group (the sender's random half);
// REG2 (0x9201) + id: the receiver's answer with its half filled in, then the sender registers every
// connection with it; REG3 (0x9202): the connection is in. REG_ERR 0x9210, REG_NGP 0x9211 (no such group:
// register again), KEEPALIVE 0x9000 (echoed), ACK 0x9100 + 10 SRT sequence numbers the receiver got on that
// connection. SRT packets pass unchanged; SRT ACKs from the server go back over every connection.
//
// Header-only: used by the engine (the sender for the SRT output) and the «+ SRT» input plugin (the receiver).
#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace myobs {
namespace srtla {

constexpr uint16_t kKeepalive = 0x9000, kAck = 0x9100, kReg1 = 0x9200, kReg2 = 0x9201, kReg3 = 0x9202;
constexpr uint16_t kRegErr = 0x9210, kRegNgp = 0x9211, kRegNak = 0x9212;
constexpr uint16_t kSrtHandshake = 0x8000, kSrtAck = 0x8002, kSrtNak = 0x8003, kSrtShutdown = 0x8005;
constexpr int kIdLen = 256, kSrtMinLen = 16, kRecvAckInt = 10, kMaxConnsPerGroup = 16, kMaxGroups = 200;
constexpr int kMtu = 1500;

/* ---- sockets, the same on Windows and elsewhere ---- */
#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
inline void CloseSocket(Socket s) { closesocket(s); }
inline int Poll(pollfd *f, size_t n, int ms) { return WSAPoll(f, (ULONG)n, ms); }
inline bool NetInit()
{
	static const bool ok = [] {
		WSADATA d;
		return WSAStartup(MAKEWORD(2, 2), &d) == 0;
	}();
	return ok;
}
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
inline void CloseSocket(Socket s) { close(s); }
inline int Poll(pollfd *f, size_t n, int ms) { return poll(f, (nfds_t)n, ms); }
inline bool NetInit() { return true; }
#endif

inline int64_t NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline int64_t NowUs()
{
	return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Addr {
	sockaddr_storage ss{};
	socklen_t len = 0;
	bool operator==(const Addr &o) const
	{
		if (ss.ss_family != o.ss.ss_family)
			return false;
		if (ss.ss_family == AF_INET) {
			auto *a = (const sockaddr_in *)&ss, *b = (const sockaddr_in *)&o.ss;
			return a->sin_port == b->sin_port && a->sin_addr.s_addr == b->sin_addr.s_addr;
		}
		if (ss.ss_family == AF_INET6) {
			auto *a = (const sockaddr_in6 *)&ss, *b = (const sockaddr_in6 *)&o.ss;
			return a->sin6_port == b->sin6_port && std::memcmp(&a->sin6_addr, &b->sin6_addr, sizeof(a->sin6_addr)) == 0;
		}
		return false;
	}
	std::string Text() const
	{
		char host[INET6_ADDRSTRLEN] = "?";
		uint16_t port = 0;
		if (ss.ss_family == AF_INET) {
			auto *a = (const sockaddr_in *)&ss;
			inet_ntop(AF_INET, &a->sin_addr, host, sizeof(host));
			port = ntohs(a->sin_port);
		} else if (ss.ss_family == AF_INET6) {
			auto *a = (const sockaddr_in6 *)&ss;
			inet_ntop(AF_INET6, &a->sin6_addr, host, sizeof(host));
			port = ntohs(a->sin6_port);
			/* an IPv4 sender on the dual-stack socket: ::ffff:1.2.3.4 -> 1.2.3.4 */
			if (std::strncmp(host, "::ffff:", 7) == 0)
				std::memmove(host, host + 7, std::strlen(host + 7) + 1);
		}
		return std::string(host) + ":" + std::to_string(port);
	}
};

inline uint16_t Type(const uint8_t *p, int n)
{
	return n >= 2 ? (uint16_t)((p[0] << 8) | p[1]) : 0;
}
inline uint32_t Be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
inline void PutBe16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}
/* an SRT data packet's sequence number, -1 for control packets */
inline int32_t SrtSeq(const uint8_t *p, int n)
{
	if (n < kSrtMinLen || (p[0] & 0x80))
		return -1;
	return (int32_t)Be32(p);
}
inline bool IsSrtCtrl(const uint8_t *p, int n, uint16_t t)
{
	return n >= kSrtMinLen && Type(p, n) == t;
}
/* an SRT data packet sent again (the R flag of the message number word, SRT 1.3+) */
inline bool SrtRetransmitted(const uint8_t *p, int n)
{
	return n >= kSrtMinLen && !(p[0] & 0x80) && (p[4] & 0x04);
}
/* a - b over SRT's 31-bit sequence numbers (negative: a is before b) */
inline int32_t SrtSeqDiff(int32_t a, int32_t b)
{
	int32_t d = (int32_t)(((uint32_t)a - (uint32_t)b) & 0x7FFFFFFF);
	return d >= 0x40000000 ? d - 0x40000000 - 0x40000000 : d;
}

inline void NonBlocking(Socket s)
{
#ifdef _WIN32
	u_long on = 1;
	ioctlsocket(s, FIONBIO, &on);
#else
	fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
}

inline void BigBuffers(Socket s)
{
	int sz = 4 * 1024 * 1024; /* bursts of a high bitrate must not be dropped by the socket */
	setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&sz, sizeof(sz));
	setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char *)&sz, sizeof(sz));
#ifdef _WIN32
	/* an ICMP «port unreachable» must not make the next recvfrom fail with WSAECONNRESET */
	BOOL off = FALSE;
	DWORD ret = 0;
	WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
#endif
}

/* host:port to an address (IPv4 preferred: the connections of this computer bind IPv4 addresses) */
inline bool Resolve(const std::string &host, uint16_t port, Addr &out, int family = AF_UNSPEC)
{
	addrinfo hints{}, *res = nullptr;
	hints.ai_family = family;
	hints.ai_socktype = SOCK_DGRAM;
	if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res)
		return false;
	const addrinfo *pick = res;
	for (const addrinfo *a = res; a; a = a->ai_next)
		if (a->ai_family == AF_INET) {
			pick = a;
			break;
		}
	std::memcpy(&out.ss, pick->ai_addr, pick->ai_addrlen);
	out.len = (socklen_t)pick->ai_addrlen;
	freeaddrinfo(res);
	return true;
}

/* ---- the network connections of this computer ---- */

struct Interface {
	std::string name; // «Ethernet», «Wi-Fi», «Сотовая связь», a USB modem...
	std::string ipv4;
	bool gateway = false; // has a way to the internet (a default gateway)
};

inline std::vector<Interface> Interfaces()
{
	std::vector<Interface> out;
#ifdef _WIN32
	ULONG size = 32 * 1024;
	std::vector<uint8_t> buf(size);
	ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
	ULONG r = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES *)buf.data(), &size);
	if (r == ERROR_BUFFER_OVERFLOW) {
		buf.resize(size);
		r = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES *)buf.data(), &size);
	}
	if (r != NO_ERROR)
		return out;
	for (auto *a = (IP_ADAPTER_ADDRESSES *)buf.data(); a; a = a->Next) {
		if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
			continue;
		std::string name;
		if (a->FriendlyName) {
			const int n = WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, nullptr, 0, nullptr, nullptr);
			if (n > 1) {
				name.resize((size_t)n - 1);
				WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, name.data(), n, nullptr, nullptr);
			}
		}
		for (auto *u = a->FirstUnicastAddress; u; u = u->Next) {
			if (u->Address.lpSockaddr->sa_family != AF_INET)
				continue;
			char ip[INET_ADDRSTRLEN] = "";
			inet_ntop(AF_INET, &((sockaddr_in *)u->Address.lpSockaddr)->sin_addr, ip, sizeof(ip));
			if (std::strncmp(ip, "169.254.", 8) == 0) /* no address from the network (APIPA) */
				continue;
			out.push_back({name, ip, a->FirstGatewayAddress != nullptr});
		}
	}
#else
	ifaddrs *list = nullptr;
	if (getifaddrs(&list) != 0)
		return out;
	for (ifaddrs *i = list; i; i = i->ifa_next) {
		if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_UP))
			continue;
		char ip[INET_ADDRSTRLEN] = "";
		inet_ntop(AF_INET, &((sockaddr_in *)i->ifa_addr)->sin_addr, ip, sizeof(ip));
		out.push_back({i->ifa_name, ip, true});
	}
	freeifaddrs(list);
#endif
	return out;
}

/* ================================================================== the receiver (bonding server) ==== */

class Receiver {
public:
	struct ConnStats {
		std::string address; // the sender's connection, ip:port
		uint64_t bytes = 0, packets = 0;
		double kbps = 0;     // last second
		int64_t idleMs = 0;  // since its last packet
	};
	struct GroupStats {
		std::vector<ConnStats> conns;
		uint64_t bytes = 0;
		double kbps = 0;
	};

	Receiver() = default;
	~Receiver() { Stop(); }
	Receiver(const Receiver &) = delete;
	Receiver &operator=(const Receiver &) = delete;

	/* listens on `port` (all addresses, IPv4 and IPv6) and hands every group to the SRT listener at srtHost:srtPort */
	bool Start(uint16_t port, const std::string &srtHost, uint16_t srtPort, std::string *error = nullptr)
	{
		Stop();
		if (!NetInit() || !Resolve(srtHost, srtPort, srtAddr_)) {
			if (error)
				*error = "the SRT listener's address is not valid";
			return false;
		}
		sock_ = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
		bool v6 = sock_ != kNoSocket;
		if (v6) {
			int off = 0;
			setsockopt(sock_, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&off, sizeof(off));
			sockaddr_in6 a{};
			a.sin6_family = AF_INET6;
			a.sin6_addr = in6addr_any;
			a.sin6_port = htons(port);
			if (bind(sock_, (sockaddr *)&a, sizeof(a)) != 0) {
				CloseSocket(sock_);
				sock_ = kNoSocket;
				v6 = false;
			}
		}
		if (!v6) { /* no IPv6 here: IPv4 only */
			sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
			sockaddr_in a{};
			a.sin_family = AF_INET;
			a.sin_addr.s_addr = htonl(INADDR_ANY);
			a.sin_port = htons(port);
			if (sock_ == kNoSocket || bind(sock_, (sockaddr *)&a, sizeof(a)) != 0) {
				if (sock_ != kNoSocket)
					CloseSocket(sock_);
				sock_ = kNoSocket;
				if (error)
					*error = "port " + std::to_string(port) + " is taken";
				return false;
			}
		}
		NonBlocking(sock_);
		BigBuffers(sock_);
		port_ = port;
		stop_ = false;
		thread_ = std::thread([this]() { Loop(); });
		return true;
	}

	void Stop()
	{
		stop_ = true;
		if (thread_.joinable())
			thread_.join();
		if (sock_ != kNoSocket)
			CloseSocket(sock_);
		sock_ = kNoSocket;
		for (auto &g : groups_)
			if (g->srt != kNoSocket)
				CloseSocket(g->srt);
		groups_.clear();
		std::lock_guard<std::mutex> l(statsMutex_);
		stats_.clear();
	}

	bool Running() const { return sock_ != kNoSocket; }
	uint16_t Port() const { return port_; }

	/* packet counts by way (diagnosis): from senders, unknown senders, to the SRT listener, from it, back */
	struct Counters {
		std::atomic<uint64_t> fromSenders{0}, unknown{0}, toSrt{0}, fromSrt{0}, acksBack{0}, otherBack{0}, srtErrors{0};
	};
	const Counters &Count() const { return count_; }
	std::string CountText() const
	{
		return "from senders " + std::to_string(count_.fromSenders.load()) + ", unknown " + std::to_string(count_.unknown.load()) +
		       ", to SRT " + std::to_string(count_.toSrt.load()) + ", from SRT " + std::to_string(count_.fromSrt.load()) +
		       ", acks back " + std::to_string(count_.acksBack.load()) + ", other back " + std::to_string(count_.otherBack.load()) +
		       ", SRT socket errors " + std::to_string(count_.srtErrors.load());
	}

	/* the senders now connected, a copy (updated twice a second) */
	std::vector<GroupStats> Stats() const
	{
		std::lock_guard<std::mutex> l(statsMutex_);
		return stats_;
	}

private:
	struct Conn {
		Addr addr;
		int64_t lastRcvd = 0;
		uint32_t recvLog[kRecvAckInt] = {};
		int recvIdx = 0;
		uint64_t bytes = 0, packets = 0, bytesMark = 0;
		double kbps = 0;
	};
	struct Group {
		uint8_t id[kIdLen] = {};
		std::vector<Conn> conns;
		Socket srt = kNoSocket;
		Addr lastAddr;
		int64_t created = 0;
		uint64_t bytes = 0, bytesMark = 0;
		double kbps = 0;
	};

	Group *GroupOf(const Addr &a, Conn **conn = nullptr)
	{
		for (auto &g : groups_)
			for (Conn &c : g->conns)
				if (c.addr == a) {
					if (conn)
						*conn = &c;
					return g.get();
				}
		return nullptr;
	}

	void Send(const void *p, int n, const Addr &to) { sendto(sock_, (const char *)p, n, 0, (const sockaddr *)&to.ss, to.len); }
	void SendType(uint16_t t, const Addr &to)
	{
		uint8_t b[2];
		PutBe16(b, t);
		Send(b, 2, to);
	}

	void Reg1(const uint8_t *p, int n, const Addr &from)
	{
		if (n != 2 + kIdLen || (int)groups_.size() >= kMaxGroups || GroupOf(from)) {
			SendType(kRegErr, from);
			return;
		}
		auto g = std::make_unique<Group>();
		std::memcpy(g->id, p + 2, kIdLen / 2);
		static std::mt19937_64 rng(std::random_device{}());
		for (int i = kIdLen / 2; i < kIdLen; i++)
			g->id[i] = (uint8_t)rng();
		g->created = NowMs();
		uint8_t out[2 + kIdLen];
		PutBe16(out, kReg2);
		std::memcpy(out + 2, g->id, kIdLen);
		Send(out, sizeof(out), from);
		groups_.push_back(std::move(g));
	}

	void Reg2(const uint8_t *p, int n, const Addr &from)
	{
		if (n != 2 + kIdLen)
			return;
		Group *g = nullptr;
		for (auto &x : groups_)
			if (std::memcmp(x->id, p + 2, kIdLen) == 0)
				g = x.get();
		if (!g) {
			SendType(kRegNgp, from);
			return;
		}
		Group *other = GroupOf(from);
		if (other && other != g) {
			SendType(kRegErr, from);
			return;
		}
		if (!other) {
			if ((int)g->conns.size() >= kMaxConnsPerGroup) {
				SendType(kRegErr, from);
				return;
			}
			Conn c;
			c.addr = from;
			c.lastRcvd = NowMs();
			g->conns.push_back(c);
		}
		g->lastAddr = from;
		SendType(kReg3, from);
	}

	void Data(uint8_t *p, int n, const Addr &from)
	{
		Conn *c = nullptr;
		Group *g = GroupOf(from, &c);
		if (!g || n < kSrtMinLen) {
			count_.unknown++;
			return;
		}
		count_.fromSenders++;
		c->lastRcvd = NowMs();
		c->bytes += (uint64_t)n;
		c->packets++;
		g->bytes += (uint64_t)n;
		g->lastAddr = from;
		const int32_t sn = SrtSeq(p, n);
		if (sn >= 0) { /* every 10 packets of a connection: tell the sender which ones came over it */
			c->recvLog[c->recvIdx++] = htonl((uint32_t)sn);
			if (c->recvIdx == kRecvAckInt) {
				uint8_t ack[4 + 4 * kRecvAckInt] = {};
				PutBe16(ack, kAck);
				std::memcpy(ack + 4, c->recvLog, sizeof(c->recvLog));
				Send(ack, sizeof(ack), from);
				c->recvIdx = 0;
			}
		}
		if (g->srt == kNoSocket) { /* the group's own way to the SRT listener: its answers come back on it */
			g->srt = socket(srtAddr_.ss.ss_family, SOCK_DGRAM, IPPROTO_UDP);
			if (g->srt == kNoSocket)
				return;
			BigBuffers(g->srt);
			if (connect(g->srt, (const sockaddr *)&srtAddr_.ss, srtAddr_.len) != 0) {
				CloseSocket(g->srt);
				g->srt = kNoSocket;
				return;
			}
			NonBlocking(g->srt);
		}
		if (send(g->srt, (const char *)p, n, 0) == n)
			count_.toSrt++;
		else
			count_.srtErrors++;
	}

	void FromSrt(Group &g)
	{
		uint8_t b[kMtu + 64];
		for (;;) {
			const int n = (int)recv(g.srt, (char *)b, sizeof(b), 0);
			if (n <= 0) {
#ifdef _WIN32
				if (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK)
					count_.srtErrors++;
#endif
				return;
			}
			count_.fromSrt++;
			if (n < kSrtMinLen)
				continue;
			if (IsSrtCtrl(b, n, kSrtAck)) { /* acknowledgements over every connection: they arrive in time */
				for (const Conn &c : g.conns)
					Send(b, n, c.addr);
				count_.acksBack++;
			} else if (g.lastAddr.len) {
				Send(b, n, g.lastAddr);
				count_.otherBack++;
			}
		}
	}

	void Housekeeping(int64_t now)
	{
		for (auto it = groups_.begin(); it != groups_.end();) {
			Group &g = **it;
			g.conns.erase(std::remove_if(g.conns.begin(), g.conns.end(), [now](const Conn &c) { return c.lastRcvd + 30000 < now; }),
				      g.conns.end());
			if (g.conns.empty() && g.created + 30000 < now) {
				if (g.srt != kNoSocket)
					CloseSocket(g.srt);
				it = groups_.erase(it);
			} else {
				++it;
			}
		}
	}

	void Measure(int64_t now)
	{
		const double sec = std::max(0.001, (now - lastMeasure_) / 1000.0);
		lastMeasure_ = now;
		std::vector<GroupStats> s;
		for (auto &g : groups_) {
			GroupStats gs;
			g->kbps = (g->bytes - g->bytesMark) * 8.0 / 1000.0 / sec;
			g->bytesMark = g->bytes;
			gs.bytes = g->bytes;
			gs.kbps = g->kbps;
			for (Conn &c : g->conns) {
				c.kbps = (c.bytes - c.bytesMark) * 8.0 / 1000.0 / sec;
				c.bytesMark = c.bytes;
				gs.conns.push_back({c.addr.Text(), c.bytes, c.packets, c.kbps, now - c.lastRcvd});
			}
			s.push_back(std::move(gs));
		}
		std::lock_guard<std::mutex> l(statsMutex_);
		stats_ = std::move(s);
	}

	void Loop()
	{
		uint8_t b[kMtu + 64];
		int64_t nextClean = NowMs() + 3000, nextMeasure = NowMs() + 500;
		lastMeasure_ = NowMs();
		std::vector<pollfd> fds;
		std::vector<Group *> polled;
		while (!stop_) {
			fds.clear();
			polled.clear();
			fds.push_back({sock_, POLLIN, 0});
			for (auto &g : groups_) /* only real sockets: WSAPoll fails on an invalid one */
				if (g->srt != kNoSocket) {
					fds.push_back({g->srt, POLLIN, 0});
					polled.push_back(g.get());
				}
			Poll(fds.data(), fds.size(), 100);
			if (fds[0].revents & POLLIN)
				for (int k = 0; k < 256; k++) { /* a burst at a time */
					Addr from;
					from.len = sizeof(from.ss);
					const int n = (int)recvfrom(sock_, (char *)b, sizeof(b), 0, (sockaddr *)&from.ss, &from.len);
					if (n <= 0)
						break;
					const uint16_t t = Type(b, n);
					if (t == kReg1)
						Reg1(b, n, from);
					else if (t == kReg2)
						Reg2(b, n, from);
					else if (t == kKeepalive) {
						Conn *c = nullptr;
						if (GroupOf(from, &c)) {
							c->lastRcvd = NowMs();
							Send(b, n, from); /* echoed: the sender measures its round trip */
						}
					} else
						Data(b, n, from);
				}
			for (size_t i = 1; i < fds.size(); i++) /* groups are only removed below: the pointers hold */
				if (fds[i].revents & (POLLIN | POLLERR | POLLHUP))
					FromSrt(*polled[i - 1]);
			const int64_t now = NowMs();
			if (now >= nextClean) {
				Housekeeping(now);
				nextClean = now + 3000;
			}
			if (now >= nextMeasure) {
				Measure(now);
				nextMeasure = now + 500;
			}
		}
	}

	Socket sock_ = kNoSocket;
	uint16_t port_ = 0;
	Addr srtAddr_;
	std::vector<std::unique_ptr<Group>> groups_;
	std::atomic<bool> stop_{false};
	std::thread thread_;
	mutable std::mutex statsMutex_;
	std::vector<GroupStats> stats_;
	int64_t lastMeasure_ = 0;
	Counters count_;
};

/* ======================================================================= the sender (bonded output) ==== */

class Sender {
public:
	struct LinkStats {
		std::string localIp, name;
		bool up = false;        // registered and answering
		int window = 0;         // its share: grows with acknowledgements, shrinks with losses (1000 .. 60000)
		int inFlight = 0;       // packets sent and not yet acknowledged
		uint64_t bytes = 0;     // sent over it
		double kbps = 0;        // last second
		uint64_t naks = 0;      // packets of it the receiver reported lost
		int rttMs = -1;         // keepalive round trip, -1 unknown
		bool stalled = false;   // went silent: gets nothing until it answers again
		uint64_t stalls = 0;    // how many times it went silent
		std::string error;      // e.g. the address cannot be bound (the connection is gone)
	};

	Sender() = default;
	~Sender() { Stop(); }
	Sender(const Sender &) = delete;
	Sender &operator=(const Sender &) = delete;

	/* the SRT output calls 127.0.0.1:LocalPort(); everything goes to host:port over the connections of `localIps`
	 * (empty: every connection of this computer with a way to the internet).
	 * direct: no SRTLA - one ordinary connection (the system's route) to an ordinary SRT listener; the packets pass
	 * unchanged both ways and Flow() reports the stream (adaptive bitrate of a plain SRT caller) */
	bool Start(const std::string &host, uint16_t port, std::vector<std::string> localIps, std::string *error = nullptr,
		   bool direct = false)
	{
		Stop();
		if (!NetInit() || !Resolve(host, port, server_, AF_INET)) {
			if (error)
				*error = (direct ? "the SRT receiver " : "the bonding server ") + host + " is not found (IPv4)";
			return false;
		}
		direct_ = direct;
		if (direct)
			localIps = {"0.0.0.0"};
		if (localIps.empty())
			for (const Interface &i : Interfaces())
				if (i.gateway)
					localIps.push_back(i.ipv4);
		local_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		a.sin_port = 0;
		socklen_t al = sizeof(a);
		if (local_ == kNoSocket || bind(local_, (sockaddr *)&a, sizeof(a)) != 0 || getsockname(local_, (sockaddr *)&a, &al) != 0) {
			if (error)
				*error = "no local port for the SRT output";
			Stop();
			return false;
		}
		localPort_ = ntohs(a.sin_port);
		NonBlocking(local_);
		BigBuffers(local_);
		const std::vector<Interface> ifs = Interfaces();
		for (const std::string &ip : localIps) {
			auto l = std::make_unique<Link>();
			l->ip = ip;
			for (const Interface &i : ifs)
				if (i.ipv4 == ip)
					l->name = i.name;
			Open(*l);
			if (direct) {
				l->name = "direct";
				l->up = l->sock != kNoSocket;
			}
			links_.push_back(std::move(l));
		}
		registered_ = direct;
		ResetFlow();
		if (links_.empty()) {
			if (error)
				*error = "no internet connection to send over";
			Stop();
			return false;
		}
		std::mt19937_64 rng(std::random_device{}());
		for (int i = 0; i < kIdLen; i++)
			id_[i] = (uint8_t)rng();
		stop_ = false;
		thread_ = std::thread([this]() { Loop(); });
		return true;
	}

	void Stop()
	{
		stop_ = true;
		if (thread_.joinable())
			thread_.join();
		if (local_ != kNoSocket)
			CloseSocket(local_);
		local_ = kNoSocket;
		for (auto &l : links_)
			if (l->sock != kNoSocket)
				CloseSocket(l->sock);
		links_.clear();
		registered_ = false;
		pending_ = nullptr;
		std::lock_guard<std::mutex> lk(statsMutex_);
		stats_.clear();
	}

	bool Direct() const { return direct_; }

	/* What the SRT stream through this sender is doing (the adaptive bitrate, core/abr.hpp). The counters only
	 * grow - the caller takes differences between two calls; backlogPkts is the average since the previous call. */
	struct Flow {
		int64_t atMs = 0;
		uint64_t dataPkts = 0;    // SRT data packets from the SRT output, first sends
		uint64_t retransPkts = 0; // SRT data packets sent again (losses repaired)
		uint64_t dataBytes = 0;   // all SRT data bytes (first sends and again)
		uint64_t nakPkts = 0;     // packets the receiver reported missing (every entry of every NAK)
		uint64_t acks = 0;        // SRT acknowledgements from the receiver
		double backlogPkts = -1;  // packets sent and not yet acknowledged: average over the acknowledgements since the
					  // previous call; with none since then, the count now; -1 nothing sent yet
		int64_t ackAgeMs = -1;    // since the last acknowledgement, -1 none yet
		int rttUs = -1;           // the receiver's round trip (from its SRT ACK), -1 unknown
		int64_t recvBytesPerSec = -1; // the receiver's receiving rate (full SRT ACK), -1 unknown
		int linksUp = 0;
	};
	Flow TakeFlow()
	{
		Flow f;
		f.atMs = NowMs();
		f.dataPkts = flowPkts_.load();
		f.retransPkts = flowRetrans_.load();
		f.dataBytes = flowBytes_.load();
		f.nakPkts = flowNak_.load();
		f.acks = flowAcks_.load();
		f.rttUs = flowRttUs_.load();
		f.recvBytesPerSec = flowRecvBps_.load();
		const int64_t lastAck = flowAckMs_.load();
		f.ackAgeMs = lastAck ? f.atMs - lastAck : -1;
		{
			std::lock_guard<std::mutex> l(flowMutex_);
			if (backlogN_) {
				f.backlogPkts = backlogSum_ / (double)backlogN_;
				backlogSum_ = 0;
				backlogN_ = 0;
			}
		}
		const int32_t top = maxSeq_.load(), ack = lastAck_.load();
		if (f.backlogPkts < 0 && top >= 0 && ack >= 0)
			f.backlogPkts = std::max(0, SrtSeqDiff(top + 1, ack));
		for (const LinkStats &l : Stats())
			f.linksUp += l.up;
		return f;
	}
	/* the receiver's round trip from its last SRT acknowledgement (microseconds), -1 unknown */
	int ReceiverRttUs() const { return flowRttUs_.load(); }

	uint16_t LocalPort() const { return localPort_; }
	bool Running() const { return local_ != kNoSocket; }

	/* packet counts by way (diagnosis) */
	std::string CountText() const
	{
		return "from the SRT client " + std::to_string(fromClient_.load()) + " (no connection up: " + std::to_string(noLink_.load()) +
		       "), from the server " + std::to_string(fromServer_.load()) + ", to the client " + std::to_string(toClient_.load()) +
		       " (failed " + std::to_string(toClientFailed_.load()) + ")";
	}

	std::vector<LinkStats> Stats() const
	{
		std::lock_guard<std::mutex> l(statsMutex_);
		return stats_;
	}

	/* tests: a connection stops getting through (as a modem losing signal) / comes back */
	void SetLinkBlocked(size_t i, bool blocked)
	{
		std::lock_guard<std::mutex> l(statsMutex_);
		if (i < blocked_.size())
			blocked_[i] = blocked;
		else {
			blocked_.resize(i + 1, false);
			blocked_[i] = blocked;
		}
	}

	/* tests: a connection dies silently (a modem losing signal): what is sent on it and what comes back is lost, and
	 * the sender is not told - it has to notice by itself (as in the field, unlike SetLinkBlocked) */
	void SetLinkDead(size_t i, bool dead)
	{
		std::lock_guard<std::mutex> l(statsMutex_);
		if (i >= dead_.size())
			dead_.resize(i + 1, false);
		dead_[i] = dead;
	}

	/* tests: a connection carries at most `kbps` (0: no limit again), as a mobile link whose capacity dropped: what
	 * does not fit at once waits in the link's queue (the round trip grows), beyond `queueMs` it is lost */
	void SetLinkLimit(size_t i, int kbps, int queueMs = 300)
	{
		std::lock_guard<std::mutex> l(statsMutex_);
		if (i >= limits_.size())
			limits_.resize(i + 1, {0, 0});
		limits_[i] = {std::max(0, kbps), std::max(1, queueMs)};
	}

private:
	static constexpr int kPktLog = 256, kWinMin = 1000, kWinDef = 20000, kWinMax = 60000, kWinDecr = 100, kWinIncr = 30;
	struct Queued { /* SetLinkLimit: a packet waiting for its turn on a limited connection */
		int64_t dueUs = 0;
		std::vector<uint8_t> data;
	};
	struct Link {
		std::string ip, name, error;
		Socket sock = kNoSocket;
		int32_t log[kPktLog];
		int logIdx = 0;
		int inFlight = 0;
		int window = kWinDef;
		int64_t lastRcvd = 0, lastSent = 0, lastOpen = 0, keepaliveSent = 0, regSent = 0;
		bool up = false;
		uint64_t bytes = 0, bytesMark = 0, naks = 0;
		double kbps = 0;
		int rtt = -1;
		/* a connection that went silent: data went out and nothing came back since pendingSince - a probe
		 * (keepalive) asks, no answer in time = stalled: it gets nothing until it answers again */
		int64_t pendingSince = 0, probeSent = 0, stalledAt = 0;
		bool stalled = false;
		uint64_t stalls = 0;
		double busyUntilMs = 0;    // SetLinkLimit: when the queue is empty again
		std::deque<Queued> queue;  // SetLinkLimit
		Link() { std::fill(std::begin(log), std::end(log), -1); }
	};

	void ResetFlow()
	{
		flowPkts_ = 0;
		flowRetrans_ = 0;
		flowBytes_ = 0;
		flowNak_ = 0;
		flowAcks_ = 0;
		ResetSeq();
	}
	/* a new SRT connection (its handshake): new sequence numbers, a new round trip; the counters go on */
	void ResetSeq()
	{
		flowAckMs_ = 0;
		flowRttUs_ = -1;
		flowRecvBps_ = -1;
		maxSeq_ = -1;
		lastAck_ = -1;
		std::lock_guard<std::mutex> l(flowMutex_);
		backlogSum_ = 0;
		backlogN_ = 0;
	}

	void Open(Link &l)
	{
		l.lastOpen = NowMs();
		if (l.sock != kNoSocket)
			CloseSocket(l.sock);
		l.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_port = 0;
		/* bound to the connection's own address: Windows (strong host) and the source routing of a Linux box
		 * send it out through that connection */
		if (l.sock == kNoSocket || inet_pton(AF_INET, l.ip.c_str(), &a.sin_addr) != 1 || bind(l.sock, (sockaddr *)&a, sizeof(a)) != 0) {
			if (l.sock != kNoSocket)
				CloseSocket(l.sock);
			l.sock = kNoSocket;
			l.error = "address " + l.ip + " is not on this computer now";
			return;
		}
		l.error.clear();
		NonBlocking(l.sock);
		BigBuffers(l.sock);
	}

	bool Blocked(size_t i)
	{
		std::lock_guard<std::mutex> l(statsMutex_);
		return i < blocked_.size() && blocked_[i];
	}
	bool Dead(size_t i)
	{
		std::lock_guard<std::mutex> l(statsMutex_);
		return i < dead_.size() && dead_[i];
	}
	std::pair<int, int> Limit(size_t i)
	{
		std::lock_guard<std::mutex> l(statsMutex_);
		return i < limits_.size() ? limits_[i] : std::pair<int, int>{0, 0};
	}

	void SendRaw(Link &l, const void *p, int n)
	{
		if (l.sock == kNoSocket)
			return;
		if (sendto(l.sock, (const char *)p, n, 0, (const sockaddr *)&server_.ss, server_.len) != n) {
			if (!direct_) {
				l.up = false; /* the connection went away: it will register again when it is back */
				l.lastRcvd = 0;
			}
		} else {
			l.lastSent = NowMs();
			l.bytes += (uint64_t)n;
		}
	}

	void SendLink(size_t i, const void *p, int n)
	{
		Link &l = *links_[i];
		if (l.sock == kNoSocket || Blocked(i))
			return;
		if (Dead(i)) { /* tests: lost on the way, the sender does not know */
			l.lastSent = NowMs();
			return;
		}
		const std::pair<int, int> lim = Limit(i);
		if (lim.first <= 0 && l.queue.empty()) {
			SendRaw(l, p, n);
			return;
		}
		/* a limited connection (tests): its turn after what waits before it; a full queue loses the packet */
		const double now = NowUs() / 1000.0;
		l.busyUntilMs = std::max(l.busyUntilMs, now);
		if (lim.first > 0 && l.busyUntilMs - now > lim.second) {
			l.lastSent = NowMs();
			return;
		}
		if (lim.first > 0)
			l.busyUntilMs += n * 8.0 / lim.first; /* kbit/s = bit/ms */
		Queued q;
		q.dueUs = (int64_t)(l.busyUntilMs * 1000.0);
		q.data.assign((const uint8_t *)p, (const uint8_t *)p + n);
		l.queue.push_back(std::move(q));
	}

	/* the limited connections' packets whose turn came; true while any still wait */
	bool FlushQueues()
	{
		bool waiting = false;
		const int64_t now = NowUs();
		for (size_t i = 0; i < links_.size(); i++) {
			Link &l = *links_[i];
			if (l.queue.empty())
				continue;
			const bool unlimited = Limit(i).first <= 0;
			while (!l.queue.empty() && (unlimited || l.queue.front().dueUs <= now)) {
				SendRaw(l, l.queue.front().data.data(), (int)l.queue.front().data.size());
				l.queue.pop_front();
			}
			waiting = waiting || !l.queue.empty();
		}
		return waiting;
	}

	void SendReg(size_t i, uint16_t type)
	{
		uint8_t b[2 + kIdLen];
		PutBe16(b, type);
		std::memcpy(b + 2, id_, kIdLen);
		SendLink(i, b, sizeof(b));
	}

	int Pick()
	{
		int best = -1, bestScore = -1, stalledBest = -1, stalledScore = -1;
		for (size_t i = 0; i < links_.size(); i++) {
			const Link &l = *links_[i];
			if (!l.up || Blocked(i))
				continue;
			const int score = l.window / (l.inFlight + 1);
			if (l.stalled) { /* only when every connection is stalled (better a try than nothing) */
				if (score > stalledScore) {
					stalledScore = score;
					stalledBest = (int)i;
				}
				continue;
			}
			if (score > bestScore) {
				bestScore = score;
				best = (int)i;
			}
		}
		return best >= 0 ? best : stalledBest;
	}

	void FromSrtClient()
	{
		uint8_t b[kMtu + 64];
		for (int k = 0; k < 512; k++) {
			Addr from;
			from.len = sizeof(from.ss);
			const int n = (int)recvfrom(local_, (char *)b, sizeof(b), 0, (sockaddr *)&from.ss, &from.len);
			if (n <= 0)
				return;
			client_ = from;
			fromClient_++;
			const int32_t seq = SrtSeq(b, n);
			if (seq < 0 && IsSrtCtrl(b, n, kSrtHandshake))
				ResetSeq();
			if (seq >= 0) { /* the stream's own numbers (adaptive bitrate) */
				flowBytes_ += (uint64_t)n;
				if (SrtRetransmitted(b, n)) {
					flowRetrans_++;
				} else {
					flowPkts_++;
					const int32_t top = maxSeq_.load();
					if (top < 0 || SrtSeqDiff(seq, top) > 0)
						maxSeq_ = seq;
				}
			}
			const int i = Pick();
			if (i < 0) {
				noLink_++;
				continue; /* no connection up: SRT sends it again */
			}
			SendLink((size_t)i, b, n);
			const int32_t sn = SrtSeq(b, n);
			if (sn >= 0) {
				Link &l = *links_[(size_t)i];
				if (l.log[l.logIdx] >= 0)
					l.inFlight = std::max(0, l.inFlight - 1); /* overwritten: counts as gone */
				l.log[l.logIdx] = sn;
				l.logIdx = (l.logIdx + 1) % kPktLog;
				l.inFlight++;
				if (!l.pendingSince)
					l.pendingSince = NowMs();
			}
		}
	}

	void SrtlaAck(Link &l, const uint8_t *b, int n)
	{
		for (int off = 4; off + 4 <= n; off += 4) {
			const int32_t sn = (int32_t)Be32(b + off);
			for (int k = 0; k < kPktLog; k++)
				if (l.log[k] == sn) {
					l.log[k] = -1;
					l.inFlight = std::max(0, l.inFlight - 1);
					break;
				}
			if (l.inFlight * 1000 > l.window)
				l.window = std::min(kWinMax, l.window + kWinIncr - 1);
			for (auto &o : links_) /* every link that answers gets a little more */
				if (o->up)
					o->window = std::min(kWinMax, o->window + 1);
		}
	}

	void SrtAck(const uint8_t *b, int n)
	{
		if (n < 20)
			return;
		const int32_t upTo = (int32_t)(Be32(b + 16) & 0x7FFFFFFF);
		/* the stream: sent and not yet acknowledged; the receiver's round trip and rate (full ACK: 7 fields) */
		{
			const int32_t top = maxSeq_.load();
			const int32_t prev = lastAck_.load();
			if (prev < 0 || SrtSeqDiff(upTo, prev) >= 0)
				lastAck_ = upTo;
			flowAcks_++;
			flowAckMs_ = NowMs();
			if (top >= 0) {
				std::lock_guard<std::mutex> l(flowMutex_);
				backlogSum_ += (uint64_t)std::max(0, SrtSeqDiff(top + 1, lastAck_.load()));
				backlogN_++;
			}
			if (n >= 24) {
				const uint32_t rtt = Be32(b + 20); /* microseconds */
				if (rtt > 0 && rtt < 60000000u)
					flowRttUs_ = (int)rtt;
			}
			if (n >= 44) {
				const uint32_t bps = Be32(b + 40); /* bytes per second */
				if (bps > 0)
					flowRecvBps_ = (int64_t)bps;
			}
		}
		for (auto &l : links_) {
			int count = 0;
			for (int k = 0; k < kPktLog; k++) {
				if (l->log[k] >= 0 && SeqLess(l->log[k], upTo))
					l->log[k] = -1;
				if (l->log[k] >= 0)
					count++;
			}
			l->inFlight = count;
		}
	}

	static bool SeqLess(int32_t a, int32_t b) { return ((uint32_t)(b - a) & 0x7FFFFFFF) < 0x40000000 && a != b; }

	void Nak1(int32_t sn)
	{
		for (auto &l : links_)
			for (int k = 0; k < kPktLog; k++)
				if (l->log[k] == sn) {
					l->log[k] = -1;
					l->naks++;
					l->window = std::max(kWinMin, l->window - kWinDecr);
					return;
				}
	}

	void SrtNak(const uint8_t *b, int n)
	{
		for (int off = 16; off + 4 <= n; off += 4) {
			uint32_t v = Be32(b + off);
			if ((v & 0x80000000u) && off + 8 <= n) { /* a range: first .. last */
				const int32_t first = (int32_t)(v & 0x7FFFFFFF), last = (int32_t)(Be32(b + off + 4) & 0x7FFFFFFF);
				flowNak_ += (uint64_t)std::clamp(SrtSeqDiff(last, first) + 1, 1, 1 << 20);
				off += 4;
				for (int32_t s = first, k = 0; k < 1024; s = (s + 1) & 0x7FFFFFFF, k++) {
					Nak1(s);
					if (s == last)
						break;
				}
			} else {
				flowNak_++;
				Nak1((int32_t)(v & 0x7FFFFFFF));
			}
		}
	}

	void FromServer(size_t i)
	{
		Link &l = *links_[i];
		uint8_t b[kMtu + 64];
		for (int k = 0; k < 256; k++) {
			Addr from;
			from.len = sizeof(from.ss);
			const int n = (int)recvfrom(l.sock, (char *)b, sizeof(b), 0, (sockaddr *)&from.ss, &from.len);
			if (n <= 0)
				return;
			if (Blocked(i) || Dead(i))
				continue;
			const int64_t now = NowMs();
			const uint16_t t = Type(b, n);
			/* it answers: alive (a stalled one gets traffic again) */
			l.pendingSince = 0;
			l.probeSent = 0;
			if (l.stalled) {
				l.stalled = false;
				l.window = kWinDef / 2;
			}
			if (t == kReg2 && n == 2 + kIdLen) {
				if (pending_ == &l && std::memcmp(b + 2, id_, kIdLen / 2) == 0) {
					std::memcpy(id_, b + 2, kIdLen);
					registered_ = true;
					pending_ = nullptr;
					for (size_t j = 0; j < links_.size(); j++) /* every connection joins the group */
						SendReg(j, kReg2);
				}
				continue;
			}
			if (t == kReg3) {
				l.up = true;
				l.lastRcvd = now;
				continue;
			}
			if (t == kRegNgp) { /* the server does not know the group (restarted): a new one */
				registered_ = false;
				for (auto &o : links_)
					o->up = false;
				pending_ = nullptr;
				regAfter_ = 0;
				continue;
			}
			if (t == kRegErr || t == kRegNak)
				continue;
			l.lastRcvd = now;
			if (t == kKeepalive) {
				if (l.keepaliveSent)
					l.rtt = (int)(now - l.keepaliveSent);
				continue;
			}
			if (t == kAck) {
				SrtlaAck(l, b, n);
				continue;
			}
			if (IsSrtCtrl(b, n, kSrtAck))
				SrtAck(b, n);
			else if (IsSrtCtrl(b, n, kSrtNak))
				SrtNak(b, n);
			fromServer_++;
			if (client_.len) {
				if (sendto(local_, (const char *)b, n, 0, (const sockaddr *)&client_.ss, client_.len) == n)
					toClient_++;
				else
					toClientFailed_++;
			}
		}
	}

	/* A connection that dies silently (signal lost, the modem's operator drops it) still looks up for 4 s: the
	 * packets sent on it in that time are lost and SRT has to send them again. So: data went out on it and
	 * nothing came back for a while - a probe (keepalive) asks; no answer in time - stalled: no more data on it
	 * (its packets in flight are sent again by SRT over the others). The first thing it answers brings it back.
	 * Times follow its round trip: probe after 150 ms + rtt, stalled after 350 ms + 2 rtt. */
	void CheckStalls(int64_t now)
	{
		for (size_t i = 0; i < links_.size(); i++) {
			Link &l = *links_[i];
			if (!l.up || l.stalled || !l.pendingSince)
				continue;
			const int rtt = l.rtt > 0 ? std::min(l.rtt, 1500) : 100;
			const int64_t waited = now - l.pendingSince;
			if (!l.probeSent && waited > 150 + rtt) {
				uint8_t b[2];
				PutBe16(b, kKeepalive);
				l.keepaliveSent = now;
				l.probeSent = now;
				SendLink(i, b, 2);
			}
			if (waited > 350 + 2 * rtt) {
				/* not when nothing answers at all (the server is gone): then all would stall at once */
				bool othersAnswer = false;
				for (size_t j = 0; j < links_.size(); j++)
					if (j != i && links_[j]->up && !links_[j]->stalled && now - links_[j]->lastRcvd < waited)
						othersAnswer = true;
				if (!othersAnswer)
					continue;
				l.stalled = true;
				l.stalledAt = now;
				l.stalls++;
				l.window = kWinMin;
				l.inFlight = 0;
				std::fill(std::begin(l.log), std::end(l.log), -1);
			}
		}
	}

	void Housekeeping(int64_t now)
	{
		if (direct_) { /* one ordinary connection: no registration, no keepalive; up while it has a socket */
			for (auto &l : links_) {
				if (l->sock == kNoSocket && now - l->lastOpen > 3000)
					Open(*l);
				l->up = l->sock != kNoSocket;
			}
			return;
		}
		for (size_t i = 0; i < links_.size(); i++) {
			Link &l = *links_[i];
			if (l.sock == kNoSocket && now - l.lastOpen > 3000) /* the connection may be back (a modem re-plugged) */
				Open(l);
			if (l.up && now - l.lastRcvd > 4000) {
				l.up = false;
				l.window = kWinDef;
				l.inFlight = 0;
				std::fill(std::begin(l.log), std::end(l.log), -1);
			}
		}
		/* registration: the group first (REG1 over the first connection that works), then every connection */
		if (!registered_) {
			if (pending_ && now > regAfter_)
				pending_ = nullptr;
			if (!pending_ && now > regAfter_) {
				for (size_t j = 0; j < links_.size(); j++) {
					const size_t i = (regNext_ + j) % links_.size();
					if (links_[i]->sock != kNoSocket && !Blocked(i)) {
						pending_ = links_[i].get();
						std::mt19937_64 rng(std::random_device{}());
						for (int k = 0; k < kIdLen; k++)
							id_[k] = (uint8_t)rng();
						SendReg(i, kReg1);
						regNext_ = i + 1;
						regAfter_ = now + 4000;
						break;
					}
				}
			}
		} else {
			for (size_t i = 0; i < links_.size(); i++)
				if (!links_[i]->up && now - links_[i]->regSent >= 2000) {
					SendReg(i, kReg2);
					links_[i]->regSent = now;
				}
		}
		/* keepalive on a connection that sent nothing for a second (also its round trip) */
		for (size_t i = 0; i < links_.size(); i++) {
			Link &l = *links_[i];
			if (l.up && now - l.lastSent >= 1000) {
				uint8_t b[2];
				PutBe16(b, kKeepalive);
				l.keepaliveSent = now;
				SendLink(i, b, 2);
			}
		}
	}

	void Measure(int64_t now)
	{
		const double sec = std::max(0.001, (now - lastMeasure_) / 1000.0);
		lastMeasure_ = now;
		std::vector<LinkStats> s;
		for (auto &l : links_) {
			l->kbps = (l->bytes - l->bytesMark) * 8.0 / 1000.0 / sec;
			l->bytesMark = l->bytes;
			LinkStats ls;
			ls.localIp = l->ip;
			ls.name = l->name;
			ls.up = l->up;
			ls.window = l->window;
			ls.inFlight = l->inFlight;
			ls.bytes = l->bytes;
			ls.kbps = l->kbps;
			ls.naks = l->naks;
			ls.rttMs = l->rtt;
			ls.stalled = l->stalled;
			ls.stalls = l->stalls;
			ls.error = l->error;
			s.push_back(ls);
		}
		std::lock_guard<std::mutex> lk(statsMutex_);
		stats_ = std::move(s);
	}

	void Loop()
	{
		int64_t nextHk = 0, nextMeasure = NowMs() + 500;
		lastMeasure_ = NowMs();
		bool queued = false;
		std::vector<pollfd> fds;
		std::vector<size_t> polled;
		while (!stop_) {
			fds.clear();
			polled.clear();
			fds.push_back({local_, POLLIN, 0});
			for (size_t i = 0; i < links_.size(); i++)
				if (links_[i]->sock != kNoSocket) {
					fds.push_back({links_[i]->sock, POLLIN, 0});
					polled.push_back(i);
				}
			Poll(fds.data(), fds.size(), queued ? 1 : 50);
			if (fds[0].revents & POLLIN)
				FromSrtClient();
			for (size_t k = 1; k < fds.size(); k++)
				if (fds[k].revents & (POLLIN | POLLERR | POLLHUP))
					FromServer(polled[k - 1]);
			queued = FlushQueues();
			const int64_t now = NowMs();
			if (!direct_)
				CheckStalls(now);
			if (now >= nextHk) {
				Housekeeping(now);
				nextHk = now + 250;
			}
			if (now >= nextMeasure) {
				Measure(now);
				nextMeasure = now + 1000;
			}
		}
	}

	Socket local_ = kNoSocket;
	uint16_t localPort_ = 0;
	Addr server_, client_;
	std::vector<std::unique_ptr<Link>> links_;
	uint8_t id_[kIdLen] = {};
	bool registered_ = false;
	Link *pending_ = nullptr;
	int64_t regAfter_ = 0;
	size_t regNext_ = 0;
	std::atomic<bool> stop_{false};
	std::thread thread_;
	mutable std::mutex statsMutex_;
	std::vector<LinkStats> stats_;
	std::vector<bool> blocked_;
	std::vector<bool> dead_; // SetLinkDead
	std::vector<std::pair<int, int>> limits_; // SetLinkLimit: kbit/s, queue ms
	int64_t lastMeasure_ = 0;
	std::atomic<uint64_t> fromClient_{0}, noLink_{0}, fromServer_{0}, toClient_{0}, toClientFailed_{0};
	bool direct_ = false;
	/* Flow (adaptive bitrate) */
	std::atomic<uint64_t> flowPkts_{0}, flowRetrans_{0}, flowBytes_{0}, flowNak_{0}, flowAcks_{0};
	std::atomic<int64_t> flowAckMs_{0}, flowRecvBps_{-1};
	std::atomic<int> flowRttUs_{-1};
	std::atomic<int32_t> maxSeq_{-1}, lastAck_{-1};
	std::mutex flowMutex_;
	uint64_t backlogSum_ = 0, backlogN_ = 0;
};

} // namespace srtla
} // namespace myobs
