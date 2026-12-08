// Streaming: one picture, many platforms at once.
//
// Every platform is its own OBS output (rtmp_output for RTMP/RTMPS, ffmpeg_mpegts_muxer for
// SRT/RIST: MPEG-TS, caller or listener, latency / passphrase / streamid in the address) with its own
// service (server + key). The encoders come from the shared pool
// (encoders.hpp): all platforms with the same settings use one video encoder and one AAC encoder
// per bus, and a recording with the same settings uses them too.
//
// Each platform reconnects on its own: when its connection fails or breaks, only that platform
// waits (2 s, then 1.5 times longer each time, at most 30 s) and connects again, as long as it is
// switched on; the other platforms and the recording are not touched.
#pragma once

#include "encoders.hpp"

#include <obs.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace myobs {

struct StreamTarget {
	std::string id;     // stable id of the platform (settings)
	std::string name;   // shown to the operator: «YouTube», «Telegram»...
	std::string server; // rtmp://..., rtmps://..., srt://host:port?streamid=..., rist://...
	std::string key;    // stream key (RTMP); SRT/RIST: stream id (may also be in the URL)
	uint32_t audioBus = 0; // which bus goes to this platform (0 = Мастер-стрим)
	std::string passphrase; // SRT: encryption passphrase (10-79 characters; not in the address, never logged)
	video_t *video = nullptr;   // the picture to send: nullptr = the program; else an own view (SRT outputs)
	std::shared_ptr<void> hold; // kept until the output and its encoders are released (the view of `video`)
	/* srtla://host:port?…: SRT over several internet connections at once (bonding, srtla.hpp) to an SRTLA
	 * server (MyOBS's bonding server, srtla_rec / OpenIRL, a BELABOX cloud). The IPv4 addresses of the
	 * connections to use; empty = every connection of this computer that reaches the internet */
	std::vector<std::string> bondIps;
};

/* a network connection of this computer (for choosing what a bonded output sends over) */
struct NetInterface {
	std::string name, ipv4;
	bool internet = false; // has a default gateway
};
std::vector<NetInterface> NetInterfaces();

/* one internet connection of a bonded (SRTLA) output */
struct BondLinkStatus {
	std::string name, ip; // «Wi-Fi», «Ethernet 2», a USB modem; its address
	bool up = false;      // registered at the server and answering
	double kbps = 0;      // sent over it, last second
	int share = 0;        // its window: how much it may carry (1 … 60)
	uint64_t lost = 0;    // its packets the receiver reported lost
	int rttMs = -1;
	std::string error;
};

struct StreamSettings {
	VideoEncoderParams video; // keyintFrames: 2 s of the project frame rate by default
	uint32_t audioKbps = 160;
};

enum class StreamState {
	Off,          // not switched on
	Connecting,   // connecting (first time or again)
	Live,         // sending
	Waiting,      // connection failed or broke: waits, then connects again
};

struct StreamStatus {
	std::string id, name;
	StreamState state = StreamState::Off;
	int reconnects = 0;        // connection attempts after a failure (0 while all is well)
	double retryInSec = 0;     // Waiting: seconds until the next attempt
	double kbps = 0;           // measured sending rate
	int dropped = 0, total = 0; // frames dropped by the network / sent
	float congestion = 0;      // 0..1
	double liveSec = 0;        // seconds since the connection is up
	uint64_t bytes = 0;
	bool sharedVideo = false;  // the video encoder is shared (with another platform or the recording)
	std::string encoder;       // video encoder id
	std::string protocol;      // RTMP, SRT, RIST
	bool listener = false;     // SRT listener: «Connecting» = waiting for a receiver to call in
	std::string error;         // last error of this platform
	std::vector<BondLinkStatus> links; // SRTLA: every connection it sends over
	std::string bondCount;             // SRTLA: packets by way (diagnosis)
};

class Streamer {
public:
	Streamer();
	~Streamer();
	Streamer(const Streamer &) = delete;
	Streamer &operator=(const Streamer &) = delete;

	/* For the next start of a platform (a running platform keeps its encoder). */
	void SetSettings(const StreamSettings &s);
	StreamSettings Settings() const;

	/* Switches a platform on: connects now, reconnects by itself until Stop. false: see Error(). */
	bool Start(const StreamTarget &t);
	void Stop(const std::string &id); // closes the connection (waits a moment for it)
	void StopAll();
	bool AnyOn() const;               // at least one platform switched on
	bool IsOn(const std::string &id) const;
	std::vector<StreamStatus> Status(); // of every platform switched on, in start order
	std::string Error() const;

	/* the video encoder a platform uses (tests: shared with the recording) */
	obs_encoder_t *VideoEncoder(const std::string &id) const;

	/* reconnect timing (tests use a short one) */
	void SetRetryPolicy(int firstMs, double factor, int maxMs);

private:
	struct Platform;
	void Supervise();
	void Connect(Platform &p);        // under mutex_
	bool CreateOutput(Platform &p);   // under mutex_
	void RenewOutput(Platform &p);    // under mutex_: SRT / RIST after a stop of its own
	static void Release(Platform &p); // stops and frees the output (outside mutex_)
	static void OnStart(void *data, calldata_t *cd);
	static void OnStop(void *data, calldata_t *cd);

	mutable std::mutex mutex_;
	std::vector<std::unique_ptr<Platform>> platforms_;
	std::vector<std::unique_ptr<Platform>> stopping_; // closed by the supervisor thread
	StreamSettings settings_;
	std::string error_;
	int retryFirstMs_ = 2000, retryMaxMs_ = 30000;
	double retryFactor_ = 1.5;
	std::thread thread_;
	std::condition_variable wake_;
	bool quit_ = false;
};

const char *StreamStateText(StreamState s);

} // namespace myobs
