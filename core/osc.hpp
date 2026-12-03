// OSC (Open Sound Control) over UDP for remote control of MyOBS: TouchOSC, Bitfocus Companion,
// Stream Deck, lighting desks. Own minimal implementation (no extra libraries).
//
// Incoming: messages and bundles; argument types i f d h s S T F N I (blobs are skipped).
// /myobs/<command> args -> CommandBus (commands.hpp); the program runs them on its UI thread.
// Outgoing: feedback, and «osc/send <target> <address> [args…]» (show control: Resolume, QLab, lighting
// desks, Companion) to the OSC targets of Settings → OSC; arguments typed i f s T F.
#pragma once

#include "commands.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace myobs {

struct OscMessage {
	std::string address;
	CommandArgs args;
	// type tag per argument ('i' int32, 'f' float32, 's' string, 'T' / 'F' bool); empty or shorter: from
	// the value (whole numbers 'i', others 'f', text 's'). ParseOsc fills it with the received tags.
	std::string types;
};

// «osc/send» arguments as typed: "i:5" int, "f:0.5" float, "s:text" string, "true" / "false" (also T / F)
// bool, a plain number (whole: int, else float), other text: string. False for a bad "i:" / "f:" value.
bool OscArgsFromWords(const std::vector<std::string> &words, OscMessage &m);
// "/address 1 0.5 \"text\" true" (the monitor)
std::string OscToText(const OscMessage &m);

// OSC targets (Settings → OSC): name -> host and UDP port. «osc/send» takes a name or "host:port".
struct OscTarget {
	std::string name, host;
	uint16_t port = 0;
};
void SetOscTargets(std::vector<OscTarget> targets);
std::vector<OscTarget> OscTargets();
bool ResolveOscTarget(const std::string &nameOrHostPort, std::string &host, uint16_t &port);

// The OSC monitor: the last messages sent (out) and received, «12:00:01.250 → 192.168.1.5:7000 /a 1».
void OscLogAdd(bool out, const std::string &peer, const OscMessage &m);
std::vector<std::string> OscLogRecent(size_t max = 200);
uint64_t OscLogCount(); // grows with every entry (the monitor redraws when it changes)

// Registers «osc/send» on the command bus (the program and the tests).
void RegisterOscCommands();

// One UDP packet -> messages (a bundle gives all of its messages). False if malformed.
bool ParseOsc(const uint8_t *data, size_t size, std::vector<OscMessage> &out);
// Numbers that are whole go as int32 ('i'), others as float32 ('f'); text as 's'.
std::vector<uint8_t> EncodeOsc(const OscMessage &m);

// IPv4 addresses of this computer (to type into a tablet / Companion), loopback excluded
std::vector<std::string> LocalIPv4();

class OscServer {
public:
	// called on the server thread for every message; `from` = sender's IP address
	using Callback = std::function<void(const OscMessage &, const std::string &from)>;

	OscServer() = default;
	~OscServer() { Stop(); }
	OscServer(const OscServer &) = delete;
	OscServer &operator=(const OscServer &) = delete;

	// Listens on all network interfaces. False (and Error()) if the port is busy.
	bool Start(uint16_t port, Callback callback);
	void Stop();
	bool Running() const { return running_.load(); }
	uint16_t Port() const { return port_; }
	const std::string &Error() const { return error_; }
	uint64_t Received() const { return received_.load(); }

	// one message to host:port (feedback); false if it could not be sent
	static bool Send(const std::string &host, uint16_t port, const OscMessage &m);

private:
	void Loop();
	std::thread thread_;
	std::atomic<bool> running_{false};
	std::atomic<uint64_t> received_{0};
	uintptr_t socket_ = ~(uintptr_t)0;
	uint16_t port_ = 0;
	std::string error_;
	Callback callback_;
};

} // namespace myobs
