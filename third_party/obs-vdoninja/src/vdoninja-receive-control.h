/*
 * OBS VDO.Ninja Plugin (MyOBS)
 * Receive-side network control of a call: RTCP receiver reports, NACK, PLI, REMB bandwidth estimation,
 * a reorder buffer for video RTP and an audio playout timeline with continuous timestamps.
 *
 * Why: a guest on a phone (mobile / home network) loses and reorders packets. Before this the native
 * receiver sent no NACK (every lost packet broke the picture until the next keyframe), reported zero
 * loss in its receiver reports, asked the guest for 8 Mbit/s, sent RTCP with the guest's own SSRC
 * as sender (and after an RTX packet even to the RTX SSRC) and stamped audio from the arrival of
 * the first packet, so every lost or late Opus packet became a timestamp jump in libobs.
 *
 * Everything here is pure logic (no libdatachannel, no libobs): times are passed in, packets are
 * bytes. The source wires it to the tracks (vdoninja-source.cpp).
 * SPDX-License-Identifier: AGPL-3.0-only
 */

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vdoninja
{

/* ---- quality presets (what the operator chooses for the guest) ---- */

struct CallQualityPreset {
	int index;
	const char *key;     // "low", "medium", "high", "max"
	uint32_t boxSide;    // requested picture fits into boxSide x boxSide (portrait and landscape alike)
	uint32_t startKbps;  // first REMB
	uint32_t maxKbps;    // REMB never above, and the guest's own limit (viewer preferences)
	uint32_t minKbps;    // REMB never below
};
constexpr int kCallQualityCount = 4;
constexpr int kCallQualityDefault = 1; // «Среднее»
const CallQualityPreset &callQualityPreset(int index);

/* ---- RTCP packets (RFC 3550, RFC 4585, draft-alvestrand-rmcat-remb) ---- */

struct RtcpReportBlockData {
	uint32_t mediaSsrc = 0;
	uint8_t fractionLost = 0;
	int32_t cumulativeLost = 0;
	uint32_t extendedHighestSeq = 0;
	uint32_t jitter = 0;           // RTP clock units
	uint32_t lastSr = 0;           // middle 32 bits of the NTP time of the last SR
	uint32_t delaySinceLastSr = 0; // 1/65536 s
};
std::vector<uint8_t> buildRtcpReceiverReport(uint32_t senderSsrc, const RtcpReportBlockData &block);
std::vector<uint8_t> buildRtcpRemb(uint32_t senderSsrc, uint32_t mediaSsrc, uint64_t bitrateBps);
std::vector<uint8_t> buildRtcpNack(uint32_t senderSsrc, uint32_t mediaSsrc, const std::vector<uint16_t> &sequences);
std::vector<uint8_t> buildRtcpPli(uint32_t senderSsrc, uint32_t mediaSsrc);
// sender reports in a (compound) RTCP packet: SSRC and the middle 32 bits of the NTP time
struct RtcpSenderReportInfo {
	uint32_t ssrc = 0;
	uint32_t compactNtp = 0;
};
std::vector<RtcpSenderReportInfo> parseRtcpSenderReports(const uint8_t *data, size_t size);
// decoders for the tests
std::vector<uint16_t> parseRtcpNackSequences(const uint8_t *data, size_t size);
std::optional<uint64_t> parseRtcpRembBitrate(const uint8_t *data, size_t size);

/* ---- receive statistics of one media SSRC (RFC 3550 A.3 / A.8) ---- */

class RtpReceiveStatistics
{
public:
	void reset();
	// seq: extended sequence number of a packet counted once (no duplicates); retransmission: no jitter sample
	void onPacket(int64_t extendedSeq, uint32_t rtpTimestamp, int64_t arrivalUs, uint32_t clockRate,
	              bool retransmission);
	bool started() const { return started_; }
	// fills loss / sequence / jitter fields and starts the next interval
	void fillReport(RtcpReportBlockData &block);
	double jitterMs(uint32_t clockRate) const;
	uint64_t received() const { return received_; }
	int64_t expected() const { return started_ ? highest_ - base_ + 1 : 0; }

private:
	bool started_ = false;
	int64_t base_ = 0;
	int64_t highest_ = 0;
	uint64_t received_ = 0;
	int64_t expectedPrior_ = 0;
	uint64_t receivedPrior_ = 0;
	double jitter_ = 0.0; // RTP units
	bool hasTransit_ = false;
	int64_t lastTransit_ = 0;
};

/* ---- NACK: which sequence numbers are missing and when to ask again ---- */

class NackTracker
{
public:
	enum class Result { New, Reordered, Recovered, Duplicate, TooOld, Reset };
	struct Counters {
		uint64_t received = 0;     // unique packets
		uint64_t missingSeen = 0;  // gaps found on arrival (network loss before repair)
		uint64_t recovered = 0;    // missing ones repaired by a retransmission
		uint64_t reordered = 0;    // missing ones that only came late (before any NACK)
		uint64_t lostFinal = 0;    // given up
		uint64_t nackRequests = 0; // sequence numbers asked for (with repeats)
		uint64_t duplicates = 0;
	};

	void reset();
	// rttSampleUs: set when a packet asked for exactly once arrives (NACK -> retransmission)
	Result onPacket(uint16_t seq, int64_t nowUs, int64_t *extendedSeq, int64_t *rttSampleUs);
	// sequence numbers to ask for now (updates retry state)
	std::vector<uint16_t> due(int64_t nowUs, int64_t rttUs);
	size_t missingCount() const { return missing_.size(); }
	const Counters &counters() const { return counters_; }
	int64_t highest() const { return highest_; }
	bool started() const { return started_; }

	static constexpr size_t kMaxMissing = 1000;   // a bigger hole: give up and ask for a keyframe
	static constexpr int kMaxRetries = 10;
	static constexpr int64_t kMaxAgeUs = 1500000; // nothing older is worth repairing
	static constexpr int64_t kReorderGraceUs = 8000;

private:
	struct Missing {
		int64_t detectedUs = 0;
		int64_t lastSentUs = 0;
		int64_t firstSentUs = 0;
		int retries = 0;
	};
	static constexpr size_t kWindow = 4096;
	bool started_ = false;
	int64_t highest_ = 0;
	std::map<int64_t, Missing> missing_;
	std::array<int64_t, kWindow> seen_{};
	Counters counters_;
};

/* ---- receive-side bandwidth estimation for REMB ----
 * Loss and one-way delay trend, like the receive side of Google Congestion Control: the incoming rate
 * is measured; when the queue on the path grows (delay trend up) or loss is above 10 % the target
 * drops to 85 % of what really arrives; below 2 % loss and no queue growth it grows 8 % per second
 * (never far above what really arrives, so an idle sender cannot pull the estimate up). */
class ReceiveBandwidthEstimator
{
public:
	void configure(uint32_t startBps, uint32_t minBps, uint32_t maxBps);
	void setMax(uint32_t maxBps);
	// every media packet (also retransmissions: they use the link too)
	void onPacket(int64_t arrivalUs, uint32_t rtpTimestamp, size_t bytes, bool retransmission);
	// periodic (~every 250-500 ms); lossFraction: network loss over the last interval (0..1)
	// returns true when a REMB should go out now
	bool update(int64_t nowUs, double lossFraction);
	uint32_t target() const { return target_; }
	uint32_t incomingBps() const { return incomingBps_; }
	bool overusing() const { return overuse_; }
	double trend() const { return trend_; }

private:
	void onGroup(int64_t arrivalUs, uint32_t rtpTimestamp);
	uint32_t min_ = 150000, max_ = 2500000, target_ = 1500000;
	uint32_t incomingBps_ = 0;
	std::deque<std::pair<int64_t, size_t>> bytes_; // arrival, size (last second)
	size_t windowBytes_ = 0;
	// delay trend
	bool hasGroup_ = false;
	uint32_t groupRtp_ = 0;
	int64_t groupArrivalUs_ = 0;
	bool hasPrevGroup_ = false;
	uint32_t prevGroupRtp_ = 0;
	int64_t prevGroupArrivalUs_ = 0;
	double accumulatedDelayMs_ = 0.0;
	double smoothedDelayMs_ = 0.0;
	std::deque<std::pair<double, double>> trendWindow_; // arrival ms, smoothed delay ms
	double trend_ = 0.0;
	bool overuse_ = false;
	int64_t overuseSinceUs_ = 0;
	int64_t lastUpdateUs_ = 0;
	int64_t lastDecreaseUs_ = 0;
	int64_t lastRembUs_ = 0;
	uint32_t lastRembBps_ = 0;
	int64_t firstPacketUs_ = 0;
};

/* ---- video: reorder buffer in front of the depacketizer ----
 * Packets leave in sequence order. A hole is waited for (the NACK repair arrives about one round
 * trip later) up to maxWait after the first packet behind it arrived; then it is given up and the
 * next packets go on (the receiver sees the sequence gap and recovers at a keyframe). */
template <typename T> class RtpReorderBuffer
{
public:
	enum class Push { Queued, Duplicate, Late };

	Push push(uint16_t seq, int64_t arrivalUs, T value)
	{
		if (!started_) {
			started_ = true;
			nextOut_ = seq;
			highest_ = seq;
		}
		const int64_t ext = highest_ + static_cast<int16_t>(static_cast<uint16_t>(seq - static_cast<uint16_t>(highest_)));
		if (ext < nextOut_) {
			late_++;
			return Push::Late;
		}
		if (ext > highest_)
			highest_ = ext;
		auto [it, inserted] = packets_.try_emplace(ext, Entry{arrivalUs, std::move(value)});
		if (!inserted)
			return Push::Duplicate;
		return Push::Queued;
	}

	// emit(T&&) for every packet that may go on now; returns the number of sequence numbers given up
	template <typename F> size_t drain(int64_t nowUs, int64_t maxWaitUs, F &&emit)
	{
		size_t skipped = 0;
		while (!packets_.empty()) {
			auto it = packets_.begin();
			if (it->first != nextOut_) {
				const bool timedOut = nowUs - it->second.arrivalUs >= maxWaitUs;
				if (!timedOut && packets_.size() < kMaxPackets)
					break;
				skipped += static_cast<size_t>(it->first - nextOut_);
				nextOut_ = it->first;
			}
			T value = std::move(it->second.value);
			packets_.erase(it);
			nextOut_++;
			emit(std::move(value));
		}
		skipped_ += skipped;
		return skipped;
	}

	// when the hole in front times out (nullopt: nothing waits)
	std::optional<int64_t> deadlineUs(int64_t maxWaitUs) const
	{
		if (packets_.empty() || packets_.begin()->first == nextOut_)
			return std::nullopt;
		return packets_.begin()->second.arrivalUs + maxWaitUs;
	}

	void reset()
	{
		packets_.clear();
		started_ = false;
	}
	size_t size() const { return packets_.size(); }
	uint64_t skipped() const { return skipped_; }
	uint64_t late() const { return late_; }

	static constexpr size_t kMaxPackets = 3000;

private:
	struct Entry {
		int64_t arrivalUs;
		T value;
	};
	bool started_ = false;
	int64_t nextOut_ = 0;
	int64_t highest_ = 0;
	std::map<int64_t, Entry> packets_;
	uint64_t skipped_ = 0;
	uint64_t late_ = 0;
};

/* ---- audio: Opus packets -> continuous output timeline ----
 * Packets are put in sequence order and stamped from a timeline that advances by exactly the samples
 * given out (decoded or concealed), never from arrival times: libobs sees one continuous stream.
 * A missing or late packet, a DTX pause or a network stall becomes silence of the right length on
 * the timeline (a stall is filled from the clock by tick(), so the source never runs late); a packet
 * whose place was already filled is dropped. The timeline starts playoutDelay after the first packet
 * (room for jitter); it is re-anchored only after a long pause (> 1 s behind). */
class AudioPlayout
{
public:
	struct Config {
		// timestamps are this far ahead of arrival: room for jitter; also how much the guest's sound
		// lags his picture (lip sync stays well inside the 125 ms audio-late tolerance)
		int64_t playoutDelayNs = 80000000;
		int64_t lowWaterNs = 20000000;      // less than this ahead of the clock: conceal now
		int64_t maxAheadNs = 450000000;     // more than this ahead: drop (sender clock faster)
		int64_t idleStopNs = 3000000000;    // no packets this long: stop filling
		uint32_t sampleRate = 48000;
	};
	struct Action {
		enum class Kind { Decode, Silence } kind = Kind::Decode;
		std::vector<uint8_t> payload; // Decode: the Opus packet
		uint32_t samples = 0;         // samples on the timeline
		uint64_t timestampNs = 0;
		bool afterGap = false;        // Decode right after concealment (fade in)
	};
	struct Counters {
		uint64_t packets = 0;
		uint64_t concealedSamples = 0;
		uint64_t latePackets = 0;     // their place was already concealed
		uint64_t droppedAhead = 0;
		uint64_t lostPackets = 0;     // never arrived
		uint64_t reanchors = 0;
		uint64_t duplicates = 0;
	};

	AudioPlayout() = default;
	explicit AudioPlayout(Config config) : config_(config) {}
	void reset();
	// a packet arrived; then call pull()
	void push(uint16_t seq, uint32_t rtpTimestamp, const uint8_t *payload, size_t size, int64_t nowNs);
	// what to do now, in order (after push and from the periodic tick)
	void pull(int64_t nowNs, std::vector<Action> &out);
	const Counters &counters() const { return counters_; }
	bool started() const { return started_; }
	uint64_t nextTimestampNs() const;

	static constexpr uint32_t kMaxGapSamples = 48000 * 2; // longer RTP jumps re-anchor instead

private:
	void emitSilence(uint32_t samples, std::vector<Action> &out);
	struct Packet {
		uint32_t rtpTimestamp;
		int64_t arrivalNs;
		std::vector<uint8_t> payload;
	};
	Config config_;
	bool started_ = false;
	bool seqStarted_ = false;
	int64_t nextSeq_ = 0;
	int64_t highestSeq_ = 0;
	std::map<int64_t, Packet> packets_;
	uint64_t baseNs_ = 0;
	uint64_t samples_ = 0; // since baseNs_
	uint32_t expectedRtp_ = 0;
	int64_t lastArrivalNs_ = 0;
	bool gapPending_ = false;
	Counters counters_;
};

// Opus packet duration in 48 kHz samples from its TOC (RFC 6716 3.1); 0 if malformed
uint32_t opusPacketSamples(const uint8_t *data, size_t size);

/* ---- what the operator sees: network quality of the call ---- */

struct CallNetworkSnapshot {
	bool active = false;          // media flows
	uint32_t videoKbps = 0;       // arriving (with repairs)
	uint32_t audioKbps = 0;
	uint32_t targetKbps = 0;      // REMB asked from the guest
	double lossPercent = 0.0;     // network loss before repair (last seconds)
	double residualLossPercent = 0.0; // what could not be repaired
	uint32_t rttMs = 0;
	uint32_t jitterMs = 0;
	uint64_t nacks = 0;           // sequence numbers asked again
	uint64_t recovered = 0;       // repaired
	uint64_t lost = 0;            // given up
	uint64_t keyframeRequests = 0;
	uint32_t reorderWaitMs = 0;   // how long a hole is waited for now
	bool overuse = false;         // the path queues: the guest is asked to slow down
};

// Shared between the track handlers (network thread), the receive worker and the status query.
class CallNetworkMonitor
{
public:
	void setVideo(const CallNetworkSnapshot &video);
	void setAudioKbps(uint32_t kbps, double lossPercent);
	void noteKeyframeRequest() { keyframeRequests_.fetch_add(1, std::memory_order_relaxed); }
	CallNetworkSnapshot snapshot() const;
	void reset();
	std::atomic<uint32_t> rttMs{100};
	std::atomic<uint32_t> jitterMs{0};

private:
	mutable std::mutex mutex_;
	CallNetworkSnapshot video_;
	uint32_t audioKbps_ = 0;
	double audioLoss_ = 0.0;
	std::atomic<uint64_t> keyframeRequests_{0};
};

// how long the video reorder buffer waits for a hole: about two repair round trips
int64_t reorderWaitUs(uint32_t rttMs, uint32_t jitterMs);

/* ---- network impairment for tests: MYOBS_CALL_TEST_IMPAIR="loss=4,jitter=40" ----
 * drops loss % of the arriving RTP packets and delays each by 0..jitter ms (so they also reorder).
 * Applied to the receiver's input, before anything else; off unless the variable is set. */
struct ImpairmentConfig {
	double lossPercent = 0.0;
	int jitterMs = 0;
	bool enabled() const { return lossPercent > 0.0 || jitterMs > 0; }
};
ImpairmentConfig parseImpairment(const char *text);
ImpairmentConfig impairmentFromEnvironment();

} // namespace vdoninja
