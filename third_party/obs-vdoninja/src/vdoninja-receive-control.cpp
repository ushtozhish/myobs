/*
 * OBS VDO.Ninja Plugin (MyOBS)
 * Receive-side network control of a call (see vdoninja-receive-control.h)
 * SPDX-License-Identifier: AGPL-3.0-only
 */

#include "vdoninja-receive-control.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace vdoninja
{

/* ---- presets ---- */

const CallQualityPreset &callQualityPreset(int index)
{
	static const CallQualityPreset presets[kCallQualityCount] = {
	    {0, "low", 640, 500, 900, 150},
	    {1, "medium", 1280, 1200, 2500, 200},
	    {2, "high", 1920, 2500, 6000, 300},
	    {3, "max", 1920, 4000, 12000, 300},
	};
	if (index < 0 || index >= kCallQualityCount)
		index = kCallQualityDefault;
	return presets[index];
}

/* ---- RTCP ---- */

namespace
{

void put16(std::vector<uint8_t> &out, uint32_t v)
{
	out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
	out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void put32(std::vector<uint8_t> &out, uint32_t v)
{
	out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
	out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
	out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
	out.push_back(static_cast<uint8_t>(v & 0xFF));
}

uint32_t get32(const uint8_t *p)
{
	return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint16_t get16(const uint8_t *p)
{
	return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

// header: V=2, P=0, count/fmt, packet type, length in 32-bit words minus one (patched at the end)
size_t beginRtcp(std::vector<uint8_t> &out, uint8_t countOrFmt, uint8_t packetType)
{
	const size_t start = out.size();
	out.push_back(static_cast<uint8_t>(0x80 | (countOrFmt & 0x1F)));
	out.push_back(packetType);
	out.push_back(0);
	out.push_back(0);
	return start;
}

void endRtcp(std::vector<uint8_t> &out, size_t start)
{
	const size_t words = (out.size() - start) / 4 - 1;
	out[start + 2] = static_cast<uint8_t>((words >> 8) & 0xFF);
	out[start + 3] = static_cast<uint8_t>(words & 0xFF);
}

} // namespace

std::vector<uint8_t> buildRtcpReceiverReport(uint32_t senderSsrc, const RtcpReportBlockData &block)
{
	std::vector<uint8_t> out;
	out.reserve(32);
	const size_t start = beginRtcp(out, 1, 201);
	put32(out, senderSsrc);
	put32(out, block.mediaSsrc);
	const int32_t lost = std::clamp<int32_t>(block.cumulativeLost, -0x800000, 0x7FFFFF);
	put32(out, (static_cast<uint32_t>(block.fractionLost) << 24) | (static_cast<uint32_t>(lost) & 0xFFFFFF));
	put32(out, block.extendedHighestSeq);
	put32(out, block.jitter);
	put32(out, block.lastSr);
	put32(out, block.delaySinceLastSr);
	endRtcp(out, start);
	return out;
}

std::vector<uint8_t> buildRtcpRemb(uint32_t senderSsrc, uint32_t mediaSsrc, uint64_t bitrateBps)
{
	std::vector<uint8_t> out;
	out.reserve(24);
	const size_t start = beginRtcp(out, 15, 206);
	put32(out, senderSsrc);
	put32(out, 0); // media source: always 0 for REMB
	out.push_back('R');
	out.push_back('E');
	out.push_back('M');
	out.push_back('B');
	uint32_t exponent = 0;
	uint64_t mantissa = bitrateBps;
	while (mantissa > 0x3FFFF) {
		mantissa >>= 1;
		exponent++;
	}
	out.push_back(1); // one SSRC
	out.push_back(static_cast<uint8_t>((exponent << 2) | ((mantissa >> 16) & 0x03)));
	put16(out, static_cast<uint32_t>(mantissa & 0xFFFF));
	put32(out, mediaSsrc);
	endRtcp(out, start);
	return out;
}

std::vector<uint8_t> buildRtcpNack(uint32_t senderSsrc, uint32_t mediaSsrc, const std::vector<uint16_t> &sequences)
{
	std::vector<uint8_t> out;
	if (sequences.empty())
		return out;
	std::vector<uint16_t> sorted = sequences;
	// sort in wrap-aware order relative to the first
	const uint16_t first = sorted.front();
	std::sort(sorted.begin(), sorted.end(), [first](uint16_t a, uint16_t b) {
		return static_cast<uint16_t>(a - first) < static_cast<uint16_t>(b - first);
	});
	sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
	const size_t start = beginRtcp(out, 1, 205);
	put32(out, senderSsrc);
	put32(out, mediaSsrc);
	size_t i = 0;
	while (i < sorted.size()) {
		const uint16_t pid = sorted[i++];
		uint16_t blp = 0;
		while (i < sorted.size()) {
			const uint16_t diff = static_cast<uint16_t>(sorted[i] - pid);
			if (diff == 0 || diff > 16)
				break;
			blp = static_cast<uint16_t>(blp | (1u << (diff - 1)));
			i++;
		}
		put16(out, pid);
		put16(out, blp);
	}
	endRtcp(out, start);
	return out;
}

std::vector<uint8_t> buildRtcpPli(uint32_t senderSsrc, uint32_t mediaSsrc)
{
	std::vector<uint8_t> out;
	const size_t start = beginRtcp(out, 1, 206);
	put32(out, senderSsrc);
	put32(out, mediaSsrc);
	endRtcp(out, start);
	return out;
}

namespace
{
template <typename F> void forEachRtcp(const uint8_t *data, size_t size, F &&f)
{
	size_t offset = 0;
	while (data && offset + 4 <= size) {
		const uint8_t *p = data + offset;
		if ((p[0] >> 6) != 2)
			return;
		const size_t length = (static_cast<size_t>(get16(p + 2)) + 1) * 4;
		if (offset + length > size)
			return;
		f(p, length);
		offset += length;
	}
}
} // namespace

std::vector<RtcpSenderReportInfo> parseRtcpSenderReports(const uint8_t *data, size_t size)
{
	std::vector<RtcpSenderReportInfo> out;
	forEachRtcp(data, size, [&](const uint8_t *p, size_t length) {
		if (p[1] != 200 || length < 28)
			return;
		RtcpSenderReportInfo info;
		info.ssrc = get32(p + 4);
		const uint32_t ntpHigh = get32(p + 8);
		const uint32_t ntpLow = get32(p + 12);
		info.compactNtp = (ntpHigh << 16) | (ntpLow >> 16);
		out.push_back(info);
	});
	return out;
}

std::vector<uint16_t> parseRtcpNackSequences(const uint8_t *data, size_t size)
{
	std::vector<uint16_t> out;
	forEachRtcp(data, size, [&](const uint8_t *p, size_t length) {
		if (p[1] != 205 || (p[0] & 0x1F) != 1 || length < 16)
			return;
		for (size_t o = 12; o + 4 <= length; o += 4) {
			const uint16_t pid = get16(p + o);
			const uint16_t blp = get16(p + o + 2);
			out.push_back(pid);
			for (int b = 0; b < 16; b++)
				if (blp & (1u << b))
					out.push_back(static_cast<uint16_t>(pid + b + 1));
		}
	});
	return out;
}

std::optional<uint64_t> parseRtcpRembBitrate(const uint8_t *data, size_t size)
{
	std::optional<uint64_t> out;
	forEachRtcp(data, size, [&](const uint8_t *p, size_t length) {
		if (p[1] != 206 || (p[0] & 0x1F) != 15 || length < 20 || std::memcmp(p + 12, "REMB", 4) != 0)
			return;
		const uint32_t exponent = p[17] >> 2;
		const uint64_t mantissa = (static_cast<uint64_t>(p[17] & 0x03) << 16) | get16(p + 18);
		out = mantissa << exponent;
	});
	return out;
}

/* ---- receive statistics ---- */

void RtpReceiveStatistics::reset()
{
	*this = RtpReceiveStatistics();
}

void RtpReceiveStatistics::onPacket(int64_t extendedSeq, uint32_t rtpTimestamp, int64_t arrivalUs,
                                    uint32_t clockRate, bool retransmission)
{
	if (!started_) {
		started_ = true;
		base_ = extendedSeq;
		highest_ = extendedSeq;
	}
	if (extendedSeq > highest_)
		highest_ = extendedSeq;
	if (extendedSeq < base_)
		base_ = extendedSeq;
	received_++;
	if (retransmission || clockRate == 0)
		return;
	// RFC 3550 A.8: interarrival jitter in RTP units
	const int64_t arrivalRtp = arrivalUs * static_cast<int64_t>(clockRate) / 1000000;
	const int64_t transit = arrivalRtp - static_cast<int64_t>(rtpTimestamp);
	if (hasTransit_) {
		int64_t d = transit - lastTransit_;
		// RTP timestamps wrap: a delta beyond half the range is a wrap, not a delay
		d = static_cast<int64_t>(static_cast<int32_t>(static_cast<uint32_t>(d)));
		if (d < 0)
			d = -d;
		if (d < static_cast<int64_t>(clockRate) * 10)
			jitter_ += (static_cast<double>(d) - jitter_) / 16.0;
	}
	hasTransit_ = true;
	lastTransit_ = transit;
}

void RtpReceiveStatistics::fillReport(RtcpReportBlockData &block)
{
	const int64_t expected = this->expected();
	const int64_t lost = expected - static_cast<int64_t>(received_);
	block.cumulativeLost = static_cast<int32_t>(std::clamp<int64_t>(lost, -0x800000, 0x7FFFFF));
	const int64_t expectedInterval = expected - expectedPrior_;
	const int64_t receivedInterval = static_cast<int64_t>(received_ - receivedPrior_);
	const int64_t lostInterval = expectedInterval - receivedInterval;
	expectedPrior_ = expected;
	receivedPrior_ = received_;
	block.fractionLost = (expectedInterval <= 0 || lostInterval <= 0)
	                         ? 0
	                         : static_cast<uint8_t>(std::min<int64_t>(255, (lostInterval << 8) / expectedInterval));
	block.extendedHighestSeq = static_cast<uint32_t>(highest_ & 0xFFFFFFFF);
	block.jitter = static_cast<uint32_t>(jitter_);
}

double RtpReceiveStatistics::jitterMs(uint32_t clockRate) const
{
	return clockRate ? jitter_ * 1000.0 / clockRate : 0.0;
}

/* ---- NACK ---- */

void NackTracker::reset()
{
	started_ = false;
	highest_ = 0;
	missing_.clear();
	seen_.fill(-1);
	counters_ = Counters();
}

NackTracker::Result NackTracker::onPacket(uint16_t seq, int64_t nowUs, int64_t *extendedSeq, int64_t *rttSampleUs)
{
	if (rttSampleUs)
		*rttSampleUs = -1;
	if (!started_) {
		seen_.fill(-1);
		started_ = true;
		highest_ = seq;
		seen_[static_cast<size_t>(highest_ % kWindow)] = highest_;
		counters_.received++;
		if (extendedSeq)
			*extendedSeq = highest_;
		return Result::New;
	}
	const int64_t ext =
	    highest_ + static_cast<int16_t>(static_cast<uint16_t>(seq - static_cast<uint16_t>(highest_)));
	if (extendedSeq)
		*extendedSeq = ext;
	if (ext > highest_) {
		const int64_t gap = ext - highest_ - 1;
		if (gap > static_cast<int64_t>(kMaxMissing)) {
			// a hole too big to repair: forget it, the receiver asks for a keyframe
			counters_.missingSeen += static_cast<uint64_t>(gap);
			counters_.lostFinal += static_cast<uint64_t>(gap) + missing_.size();
			missing_.clear();
			highest_ = ext;
			seen_[static_cast<size_t>(ext % kWindow)] = ext;
			counters_.received++;
			return Result::Reset;
		}
		for (int64_t s = highest_ + 1; s < ext; s++) {
			missing_[s] = Missing{nowUs, 0, 0, 0};
			counters_.missingSeen++;
		}
		while (missing_.size() > kMaxMissing) {
			missing_.erase(missing_.begin());
			counters_.lostFinal++;
		}
		highest_ = ext;
		seen_[static_cast<size_t>(ext % kWindow)] = ext;
		counters_.received++;
		return Result::New;
	}
	if (highest_ - ext >= static_cast<int64_t>(kWindow))
		return Result::TooOld;
	if (seen_[static_cast<size_t>(ext % kWindow)] == ext) {
		counters_.duplicates++;
		return Result::Duplicate;
	}
	seen_[static_cast<size_t>(ext % kWindow)] = ext;
	counters_.received++;
	const auto it = missing_.find(ext);
	if (it == missing_.end()) {
		// was given up already (or older than the start): still a valid packet
		return Result::Reordered;
	}
	const Missing m = it->second;
	missing_.erase(it);
	if (m.retries == 0) {
		counters_.reordered++;
		return Result::Reordered;
	}
	counters_.recovered++;
	if (m.retries == 1 && rttSampleUs && nowUs > m.firstSentUs)
		*rttSampleUs = nowUs - m.firstSentUs;
	return Result::Recovered;
}

std::vector<uint16_t> NackTracker::due(int64_t nowUs, int64_t rttUs)
{
	std::vector<uint16_t> out;
	const int64_t resendUs = std::max<int64_t>(25000, rttUs + rttUs / 4);
	for (auto it = missing_.begin(); it != missing_.end();) {
		Missing &m = it->second;
		if (nowUs - m.detectedUs > kMaxAgeUs || m.retries >= kMaxRetries) {
			counters_.lostFinal++;
			it = missing_.erase(it);
			continue;
		}
		const bool first = m.retries == 0 && nowUs - m.detectedUs >= kReorderGraceUs;
		const bool again = m.retries > 0 && nowUs - m.lastSentUs >= resendUs;
		if (first || again) {
			if (m.retries == 0)
				m.firstSentUs = nowUs;
			m.retries++;
			m.lastSentUs = nowUs;
			out.push_back(static_cast<uint16_t>(it->first & 0xFFFF));
			counters_.nackRequests++;
		}
		++it;
	}
	return out;
}

/* ---- bandwidth estimation ---- */

void ReceiveBandwidthEstimator::configure(uint32_t startBps, uint32_t minBps, uint32_t maxBps)
{
	*this = ReceiveBandwidthEstimator();
	min_ = std::max<uint32_t>(50000, minBps);
	max_ = std::max(min_, maxBps);
	target_ = std::clamp(startBps, min_, max_);
}

void ReceiveBandwidthEstimator::setMax(uint32_t maxBps)
{
	max_ = std::max(min_, maxBps);
	target_ = std::min(target_, max_);
}

void ReceiveBandwidthEstimator::onPacket(int64_t arrivalUs, uint32_t rtpTimestamp, size_t bytes, bool retransmission)
{
	if (!firstPacketUs_)
		firstPacketUs_ = arrivalUs;
	bytes_.emplace_back(arrivalUs, bytes);
	windowBytes_ += bytes;
	while (!bytes_.empty() && arrivalUs - bytes_.front().first > 1000000) {
		windowBytes_ -= bytes_.front().second;
		bytes_.pop_front();
	}
	if (retransmission)
		return; // a repair says nothing about the queue of the original
	if (!hasGroup_) {
		hasGroup_ = true;
		groupRtp_ = rtpTimestamp;
		groupArrivalUs_ = arrivalUs;
		return;
	}
	if (rtpTimestamp == groupRtp_) {
		groupArrivalUs_ = std::max(groupArrivalUs_, arrivalUs);
		return;
	}
	// a newer frame starts: the previous group is complete (older timestamps: reordered, ignore)
	if (static_cast<int32_t>(rtpTimestamp - groupRtp_) < 0)
		return;
	onGroup(groupArrivalUs_, groupRtp_);
	groupRtp_ = rtpTimestamp;
	groupArrivalUs_ = arrivalUs;
}

void ReceiveBandwidthEstimator::onGroup(int64_t arrivalUs, uint32_t rtpTimestamp)
{
	if (hasPrevGroup_) {
		const double arrivalDeltaMs = static_cast<double>(arrivalUs - prevGroupArrivalUs_) / 1000.0;
		const double sendDeltaMs = static_cast<double>(static_cast<int32_t>(rtpTimestamp - prevGroupRtp_)) / 90.0;
		if (sendDeltaMs >= 0.0 && sendDeltaMs < 1000.0) {
			accumulatedDelayMs_ += arrivalDeltaMs - sendDeltaMs;
			smoothedDelayMs_ = 0.9 * smoothedDelayMs_ + 0.1 * accumulatedDelayMs_;
			trendWindow_.emplace_back(static_cast<double>(arrivalUs) / 1000.0, smoothedDelayMs_);
			if (trendWindow_.size() > 20)
				trendWindow_.pop_front();
			if (trendWindow_.size() >= 10) {
				double meanX = 0, meanY = 0;
				for (const auto &p : trendWindow_) {
					meanX += p.first;
					meanY += p.second;
				}
				meanX /= trendWindow_.size();
				meanY /= trendWindow_.size();
				double num = 0, den = 0;
				for (const auto &p : trendWindow_) {
					num += (p.first - meanX) * (p.second - meanY);
					den += (p.first - meanX) * (p.first - meanX);
				}
				const double slope = den > 0 ? num / den : 0.0;
				// like the trendline filter of GCC: slope scaled by the window and a gain
				trend_ = slope * static_cast<double>(std::min<size_t>(trendWindow_.size(), 60)) * 4.0;
				constexpr double kThreshold = 12.5;
				if (trend_ > kThreshold) {
					if (!overuseSinceUs_)
						overuseSinceUs_ = arrivalUs;
					overuse_ = arrivalUs - overuseSinceUs_ >= 30000;
				} else {
					overuseSinceUs_ = 0;
					overuse_ = false;
				}
			}
		}
	}
	hasPrevGroup_ = true;
	prevGroupRtp_ = rtpTimestamp;
	prevGroupArrivalUs_ = arrivalUs;
}

bool ReceiveBandwidthEstimator::update(int64_t nowUs, double lossFraction)
{
	while (!bytes_.empty() && nowUs - bytes_.front().first > 1000000) {
		windowBytes_ -= bytes_.front().second;
		bytes_.pop_front();
	}
	const int64_t spanUs = bytes_.empty() ? 0 : std::max<int64_t>(nowUs - bytes_.front().first, 250000);
	incomingBps_ = spanUs > 0 ? static_cast<uint32_t>(std::min<uint64_t>(
	                                static_cast<uint64_t>(windowBytes_) * 8ULL * 1000000ULL / spanUs, 0xFFFFFFFFu))
	                          : 0;
	const int64_t dtUs = lastUpdateUs_ ? std::clamp<int64_t>(nowUs - lastUpdateUs_, 0, 2000000) : 0;
	lastUpdateUs_ = nowUs;
	const uint32_t before = target_;
	const bool measured = firstPacketUs_ && nowUs - firstPacketUs_ > 1000000 && incomingBps_ > 0;
	if (measured && (overuse_ || lossFraction > 0.10)) {
		if (nowUs - lastDecreaseUs_ >= 700000) {
			const double factor = lossFraction > 0.10 ? std::max(0.5, 1.0 - 0.5 * lossFraction) : 0.85;
			const uint32_t lowered = static_cast<uint32_t>(std::min<double>(target_, incomingBps_ * factor));
			target_ = std::clamp(lowered, min_, max_);
			lastDecreaseUs_ = nowUs;
		}
	} else if (lossFraction <= 0.02 && dtUs > 0) {
		const double grow = std::pow(1.08, static_cast<double>(dtUs) / 1000000.0);
		double next = target_ * grow;
		if (measured) {
			// do not run away from what really arrives (an idle sender would pull it up for nothing)
			const double ceiling = std::max<double>(incomingBps_ * 1.5 + 100000.0, before);
			next = std::min(next, ceiling);
		}
		target_ = std::clamp(static_cast<uint32_t>(next), min_, max_);
	}
	const bool changed = lastRembBps_ == 0 || std::abs(static_cast<double>(target_) - lastRembBps_) > lastRembBps_ * 0.03;
	const bool periodic = nowUs - lastRembUs_ >= 1000000;
	if (changed || periodic) {
		lastRembUs_ = nowUs;
		lastRembBps_ = target_;
		return true;
	}
	return false;
}

/* ---- audio playout ---- */

uint32_t opusPacketSamples(const uint8_t *data, size_t size)
{
	if (!data || size == 0)
		return 0;
	const uint8_t toc = data[0];
	const uint32_t config = toc >> 3;
	uint32_t frameSamples;
	if (config < 12) {
		static const uint32_t silk[4] = {480, 960, 1920, 2880};
		frameSamples = silk[config & 3];
	} else if (config < 16) {
		frameSamples = (config & 1) ? 960 : 480;
	} else {
		static const uint32_t celt[4] = {120, 240, 480, 960};
		frameSamples = celt[config & 3];
	}
	uint32_t frames = 1;
	switch (toc & 3) {
	case 0:
		frames = 1;
		break;
	case 1:
	case 2:
		frames = 2;
		break;
	default:
		if (size < 2)
			return 0;
		frames = data[1] & 0x3F;
		break;
	}
	const uint32_t total = frames * frameSamples;
	return total > 5760 ? 0 : total; // at most 120 ms
}

void AudioPlayout::reset()
{
	const Config c = config_;
	*this = AudioPlayout(c);
}

uint64_t AudioPlayout::nextTimestampNs() const
{
	return baseNs_ + samples_ * 1000000000ULL / config_.sampleRate;
}

void AudioPlayout::push(uint16_t seq, uint32_t rtpTimestamp, const uint8_t *payload, size_t size, int64_t nowNs)
{
	if (!payload || size == 0)
		return;
	if (!seqStarted_) {
		seqStarted_ = true;
		nextSeq_ = seq;
		highestSeq_ = seq;
	}
	const int64_t ext =
	    highestSeq_ + static_cast<int16_t>(static_cast<uint16_t>(seq - static_cast<uint16_t>(highestSeq_)));
	lastArrivalNs_ = nowNs;
	if (ext < nextSeq_) {
		counters_.latePackets++;
		return;
	}
	if (ext > highestSeq_)
		highestSeq_ = ext;
	auto [it, inserted] = packets_.try_emplace(ext, Packet{rtpTimestamp, nowNs, {}});
	if (!inserted) {
		counters_.duplicates++;
		return;
	}
	it->second.payload.assign(payload, payload + size);
	counters_.packets++;
}

void AudioPlayout::emitSilence(uint32_t samples, std::vector<Action> &out)
{
	if (samples == 0)
		return;
	Action a;
	a.kind = Action::Kind::Silence;
	a.samples = samples;
	a.timestampNs = nextTimestampNs();
	out.push_back(std::move(a));
	samples_ += samples;
	expectedRtp_ += samples;
	counters_.concealedSamples += samples;
	gapPending_ = true;
}

void AudioPlayout::pull(int64_t nowNs, std::vector<Action> &out)
{
	const uint32_t rate = config_.sampleRate;
	auto samplesFor = [rate](int64_t ns) -> uint32_t {
		return ns <= 0 ? 0u : static_cast<uint32_t>(static_cast<uint64_t>(ns) * rate / 1000000000ULL);
	};
	for (;;) {
		const int64_t ahead = started_ ? static_cast<int64_t>(nextTimestampNs()) - nowNs : 0;
		if (packets_.empty()) {
			// a network stall: keep the timeline running with silence so libobs never sees us late
			if (started_ && ahead < config_.lowWaterNs && nowNs - lastArrivalNs_ < config_.idleStopNs) {
				if (ahead < -1000000000LL) {
					// far behind (a long pause): start again from now
					baseNs_ = static_cast<uint64_t>(nowNs + config_.playoutDelayNs);
					samples_ = 0;
					counters_.reanchors++;
					gapPending_ = true;
				} else {
					emitSilence(samplesFor(config_.playoutDelayNs - ahead), out);
				}
			}
			return;
		}
		auto it = packets_.begin();
		if (it->first != nextSeq_) {
			// a hole: wait while the timeline still has room, otherwise give it up
			if (started_ && ahead >= config_.lowWaterNs && packets_.size() < 50)
				return;
			counters_.lostPackets += static_cast<uint64_t>(it->first - nextSeq_);
			nextSeq_ = it->first;
		}
		Packet packet = std::move(it->second);
		packets_.erase(it);
		nextSeq_++;
		const uint32_t samples = opusPacketSamples(packet.payload.data(), packet.payload.size());
		if (samples == 0)
			continue;
		if (!started_) {
			started_ = true;
			baseNs_ = static_cast<uint64_t>(packet.arrivalNs + config_.playoutDelayNs);
			samples_ = 0;
			expectedRtp_ = packet.rtpTimestamp;
		}
		const int32_t rtpGap = static_cast<int32_t>(packet.rtpTimestamp - expectedRtp_);
		if (rtpGap < 0) {
			// its place on the timeline was already filled with silence (it came too late)
			if (static_cast<uint32_t>(-rtpGap) >= samples / 2) {
				counters_.latePackets++;
				continue;
			}
			expectedRtp_ = packet.rtpTimestamp; // a few samples of overlap: play it
		} else if (rtpGap > 0) {
			if (static_cast<uint32_t>(rtpGap) <= kMaxGapSamples)
				emitSilence(static_cast<uint32_t>(rtpGap), out); // lost packets or a DTX pause
			else
				expectedRtp_ = packet.rtpTimestamp; // a long silence of the sender: continue
		}
		int64_t nowAhead = static_cast<int64_t>(nextTimestampNs()) - nowNs;
		if (nowAhead < -1000000000LL) {
			baseNs_ = static_cast<uint64_t>(nowNs + config_.playoutDelayNs);
			samples_ = 0;
			counters_.reanchors++;
			gapPending_ = true;
		} else if (nowAhead < config_.lowWaterNs) {
			// after a stall: rebuild the jitter room before going on
			emitSilence(samplesFor(config_.playoutDelayNs - nowAhead), out);
		} else if (nowAhead > config_.maxAheadNs) {
			// the sender's clock runs faster than ours: skip a packet to stay in time
			counters_.droppedAhead++;
			expectedRtp_ += samples;
			continue;
		}
		Action a;
		a.kind = Action::Kind::Decode;
		a.payload = std::move(packet.payload);
		a.samples = samples;
		a.timestampNs = nextTimestampNs();
		a.afterGap = gapPending_;
		gapPending_ = false;
		out.push_back(std::move(a));
		samples_ += samples;
		expectedRtp_ += samples;
	}
}

/* ---- monitor ---- */

void CallNetworkMonitor::setVideo(const CallNetworkSnapshot &video)
{
	std::lock_guard<std::mutex> lock(mutex_);
	video_ = video;
}

void CallNetworkMonitor::setAudioKbps(uint32_t kbps, double lossPercent)
{
	std::lock_guard<std::mutex> lock(mutex_);
	audioKbps_ = kbps;
	audioLoss_ = lossPercent;
}

CallNetworkSnapshot CallNetworkMonitor::snapshot() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	CallNetworkSnapshot s = video_;
	s.audioKbps = audioKbps_;
	if (!s.active && audioKbps_ > 0) {
		s.active = true;
		s.lossPercent = audioLoss_;
	}
	s.rttMs = rttMs.load(std::memory_order_relaxed);
	s.jitterMs = std::max(s.jitterMs, jitterMs.load(std::memory_order_relaxed));
	s.keyframeRequests = keyframeRequests_.load(std::memory_order_relaxed);
	return s;
}

void CallNetworkMonitor::reset()
{
	std::lock_guard<std::mutex> lock(mutex_);
	video_ = CallNetworkSnapshot();
	audioKbps_ = 0;
	audioLoss_ = 0.0;
	rttMs.store(100, std::memory_order_relaxed);
	jitterMs.store(0, std::memory_order_relaxed);
	keyframeRequests_.store(0, std::memory_order_relaxed);
}

int64_t reorderWaitUs(uint32_t rttMs, uint32_t jitterMs)
{
	/* long enough for a SECOND repair: a retransmission is lost as often as any packet (4 % on a bad
	 * phone link); giving up after one try dropped the frame, the decoder then waited for a keyframe -
	 * at a low guest bit rate a 720p keyframe takes over a second (the 1.5 s freezes under test) */
	const int64_t us = (static_cast<int64_t>(rttMs) * 5 / 2 + static_cast<int64_t>(jitterMs) * 3 + 100) * 1000;
	return std::clamp<int64_t>(us, 100000, 500000);
}

/* ---- impairment for tests ---- */

ImpairmentConfig parseImpairment(const char *text)
{
	ImpairmentConfig c;
	if (!text)
		return c;
	std::string s(text);
	size_t pos = 0;
	while (pos < s.size()) {
		size_t end = s.find(',', pos);
		if (end == std::string::npos)
			end = s.size();
		const std::string part = s.substr(pos, end - pos);
		const size_t eq = part.find('=');
		if (eq != std::string::npos) {
			const std::string key = part.substr(0, eq);
			const double value = std::atof(part.c_str() + eq + 1);
			if (key == "loss")
				c.lossPercent = std::clamp(value, 0.0, 50.0);
			else if (key == "jitter")
				c.jitterMs = static_cast<int>(std::clamp(value, 0.0, 500.0));
		}
		pos = end + 1;
	}
	return c;
}

ImpairmentConfig impairmentFromEnvironment()
{
	return parseImpairment(std::getenv("MYOBS_CALL_TEST_IMPAIR"));
}

} // namespace vdoninja
