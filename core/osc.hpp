// OSC (Open Sound Control) over UDP for remote control of MyOBS: TouchOSC, Bitfocus Companion,
// Stream Deck, lighting desks. Own minimal implementation (no extra libraries).
//
// Incoming: messages and bundles; argument types i f d h s S T F N I (blobs are skipped).
// /myobs/<command> args -> CommandBus (commands.hpp); the program runs them on its UI thread.
// Outgoing (feedback, tests): messages with i f s arguments.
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
};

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
