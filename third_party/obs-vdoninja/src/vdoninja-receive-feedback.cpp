/*
 * OBS VDO.Ninja Plugin (MyOBS)
 * Media handler of a received call track (see vdoninja-receive-feedback.h)
 * SPDX-License-Identifier: AGPL-3.0-only
 */

#include "vdoninja-receive-feedback.h"

#include "vdoninja-rtp-utils.h"
#include "vdoninja-utils.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <vector>

namespace vdoninja
{

namespace
{

int64_t nowMicros()
{
	return std::chrono::duration_cast<std::chrono::microseconds>(
	           std::chrono::steady_clock::now().time_since_epoch())
	    .count();
}

uint32_t read32(const std::byte *p)
{
	return (std::to_integer<uint32_t>(p[0]) << 24) | (std::to_integer<uint32_t>(p[1]) << 16) |
	       (std::to_integer<uint32_t>(p[2]) << 8) | std::to_integer<uint32_t>(p[3]);
}

void write32(std::byte *p, uint32_t v)
{
	p[0] = static_cast<std::byte>((v >> 24) & 0xFF);
	p[1] = static_cast<std::byte>((v >> 16) & 0xFF);
	p[2] = static_cast<std::byte>((v >> 8) & 0xFF);
	p[3] = static_cast<std::byte>(v & 0xFF);
}

std::string lowerCopy(std::string value)
{
	std::transform(value.begin(), value.end(), value.begin(),
	               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return value;
}

} // namespace

ReceiveFeedbackHandler::ReceiveFeedbackHandler(bool video, std::shared_ptr<CallNetworkMonitor> monitor, int quality,
                                               PacketObserver observer)
    : video_(video),
      clockRate_(video ? 90000u : 48000u),
      monitor_(std::move(monitor)),
      observer_(std::move(observer)),
      rng_(std::random_device{}())
{
	ownSsrc_ = static_cast<uint32_t>(rng_()) | 1u;
	nack_.reset();
	const CallQualityPreset &preset = callQualityPreset(quality);
	bwe_.configure(preset.startKbps * 1000, preset.minKbps * 1000, preset.maxKbps * 1000);
	capBps_ = preset.maxKbps * 1000;
	impairment_ = impairmentFromEnvironment();
	if (impairment_.enabled())
		logCall("TEST: network impairment on the received %s: loss %.1f %%, jitter up to %d ms",
		        video ? "video" : "audio", impairment_.lossPercent, impairment_.jitterMs);
}

void ReceiveFeedbackHandler::setQuality(int quality)
{
	pendingQuality_.store(quality, std::memory_order_release);
}

void ReceiveFeedbackHandler::media(const rtc::Description::Media &description)
{
	std::lock_guard<std::mutex> lock(mutex_);
	rtxPayloadTypes_.clear();
	for (const int payloadType : description.payloadTypes()) {
		const auto *rtpMap = description.rtpMap(payloadType);
		if (!rtpMap || lowerCopy(rtpMap->format) != "rtx")
			continue;
		for (const auto &fmtp : rtpMap->fmtps) {
			if (fmtp.rfind("apt=", 0) != 0)
				continue;
			try {
				rtxPayloadTypes_[static_cast<uint8_t>(payloadType)] =
				    static_cast<uint8_t>(std::stoi(fmtp.substr(4)));
			} catch (const std::exception &) {
			}
		}
	}
}

void ReceiveFeedbackHandler::sendRtcp(const std::vector<uint8_t> &bytes, const rtc::message_callback &send)
{
	if (bytes.empty() || !send)
		return;
	auto message = rtc::make_message(bytes.size(), rtc::Message::Control);
	std::memcpy(message->data(), bytes.data(), bytes.size());
	try {
		send(message);
	} catch (const std::exception &e) {
		logDebug("RTCP feedback not sent: %s", e.what());
	} catch (...) {
	}
}

void ReceiveFeedbackHandler::sendPliLocked(int64_t nowUs, const rtc::message_callback &send, bool force)
{
	if (!video_ || mediaSsrc_ == 0)
		return;
	// one keyframe request per round trip at most (the answer is on its way)
	const int64_t minGapUs = std::max<int64_t>(250000, static_cast<int64_t>(rttMs_ * 1500.0));
	if (!force && lastPliUs_ && nowUs - lastPliUs_ < minGapUs)
		return;
	lastPliUs_ = nowUs;
	sendRtcp(buildRtcpPli(ownSsrc_, mediaSsrc_), send);
	if (monitor_)
		monitor_->noteKeyframeRequest();
}

bool ReceiveFeedbackHandler::requestKeyframe(const rtc::message_callback &send)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (!video_ || mediaSsrc_ == 0)
		return false;
	sendPliLocked(nowMicros(), send, false);
	return true;
}

bool ReceiveFeedbackHandler::requestBitrate(unsigned int bitrate, const rtc::message_callback &send)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (!video_ || bitrate == 0)
		return false;
	capBps_ = bitrate;
	bwe_.setMax(bitrate);
	if (mediaSsrc_ != 0)
		sendRtcp(buildRtcpRemb(ownSsrc_, mediaSsrc_, bwe_.target()), send);
	return true;
}

void ReceiveFeedbackHandler::incoming(rtc::message_vector &messages, const rtc::message_callback &send)
{
	const int64_t nowUs = nowMicros();
	rtc::message_vector arrived;
	std::lock_guard<std::mutex> lock(mutex_);

	const int quality = pendingQuality_.exchange(-1, std::memory_order_acq_rel);
	if (quality >= 0) {
		const CallQualityPreset &preset = callQualityPreset(quality);
		const uint32_t keepTarget = std::min(bwe_.target(), preset.maxKbps * 1000);
		bwe_.configure(std::max(keepTarget, preset.minKbps * 1000), preset.minKbps * 1000, preset.maxKbps * 1000);
		capBps_ = preset.maxKbps * 1000;
		if (mediaSsrc_ != 0 && video_)
			sendRtcp(buildRtcpRemb(ownSsrc_, mediaSsrc_, bwe_.target()), send);
	}

	if (impairment_.enabled()) {
		std::uniform_real_distribution<double> unit(0.0, 1.0);
		for (auto &message : messages) {
			if (!message)
				continue;
			if (message->type == rtc::Message::Binary && unit(rng_) * 100.0 < impairment_.lossPercent) {
				impairDropped_++;
				continue;
			}
			// delay varies like on a real path (packets mostly keep their order); 3 % overtake others
			const int64_t delayUs =
			    impairment_.jitterMs > 0 ? static_cast<int64_t>(unit(rng_) * impairment_.jitterMs * 1000.0) : 0;
			int64_t releaseUs = nowUs + delayUs;
			if (unit(rng_) >= 0.03)
				releaseUs = std::max(releaseUs, lastImpairReleaseUs_);
			lastImpairReleaseUs_ = std::max(lastImpairReleaseUs_, releaseUs);
			delayed_.emplace(releaseUs, std::move(message));
		}
		for (auto it = delayed_.begin(); it != delayed_.end() && it->first <= nowUs;) {
			arrived.push_back(std::move(it->second));
			it = delayed_.erase(it);
		}
	} else {
		arrived.swap(messages);
	}

	rtc::message_vector result;
	result.reserve(arrived.size());
	for (auto &message : arrived) {
		if (!message)
			continue;
		handlePacket(message, nowUs, send);
		if (message)
			result.push_back(std::move(message));
	}
	periodic(nowUs, send);
	messages.swap(result);
	if (observer_) {
		for (const auto &message : messages)
			observer_(message);
	}
}

void ReceiveFeedbackHandler::handlePacket(rtc::message_ptr &message, int64_t nowUs, const rtc::message_callback &send)
{
	const size_t size = message->size();
	auto *data = message->data();
	const bool control = message->type == rtc::Message::Control ||
	                     (size >= 2 && std::to_integer<uint8_t>(data[1]) >= 192 &&
	                      std::to_integer<uint8_t>(data[1]) <= 223);
	if (control) {
		for (const auto &sr : parseRtcpSenderReports(reinterpret_cast<const uint8_t *>(data), size)) {
			if (mediaSsrc_ == 0 || sr.ssrc == mediaSsrc_) {
				lastSrCompactNtp_ = sr.compactNtp;
				lastSrArrivalUs_ = nowUs;
			}
		}
		message.reset(); // feedback for us only; the track gets media
		return;
	}
	if (message->type != rtc::Message::Binary || size < 12) {
		message.reset();
		return;
	}
	auto *bytes = reinterpret_cast<uint8_t *>(data);
	bool retransmission = false;
	const uint8_t payloadType = bytes[1] & 0x7F;
	const auto rtx = rtxPayloadTypes_.find(payloadType);
	if (rtx != rtxPayloadTypes_.end()) {
		const auto view = parseRtpPayloadView(bytes, size);
		if (!view || view->size <= 2) {
			// bandwidth probe (padding only): it used the link, nothing to play
			if (video_)
				bwe_.onPacket(nowUs, 0, size, true);
			message.reset();
			return;
		}
		const auto normalized = normalizeRtxPacket(bytes, size, rtx->second);
		if (!normalized) {
			message.reset();
			return;
		}
		message->resize(*normalized);
		data = message->data();
		bytes = reinterpret_cast<uint8_t *>(data);
		if (mediaSsrc_ != 0)
			write32(data + 8, mediaSsrc_); // the repaired packet belongs to the media stream
		retransmission = true;
	} else {
		const uint32_t ssrc = read32(data + 8);
		if (ssrc != mediaSsrc_) {
			if (mediaSsrc_ != 0)
				logCall("the guest's %s stream restarted (new SSRC)", video_ ? "video" : "audio");
			mediaSsrc_ = ssrc;
			nack_.reset();
			stats_.reset();
			intervalHighest_ = 0;
			intervalMissing_ = intervalReordered_ = intervalLost_ = 0;
		}
	}
	if (mediaSsrc_ == 0) {
		message.reset();
		return;
	}
	intervalBytes_ += size;

	const uint16_t seq = static_cast<uint16_t>((static_cast<uint16_t>(bytes[2]) << 8) | bytes[3]);
	const uint32_t rtpTimestamp = (static_cast<uint32_t>(bytes[4]) << 24) | (static_cast<uint32_t>(bytes[5]) << 16) |
	                              (static_cast<uint32_t>(bytes[6]) << 8) | static_cast<uint32_t>(bytes[7]);
	int64_t extended = 0;
	int64_t rttSampleUs = -1;
	const NackTracker::Result result = nack_.onPacket(seq, nowUs, &extended, &rttSampleUs);
	if (video_)
		bwe_.onPacket(nowUs, rtpTimestamp, size,
		              retransmission || result == NackTracker::Result::Recovered ||
		                  result == NackTracker::Result::Reordered);
	if (result == NackTracker::Result::Duplicate || result == NackTracker::Result::TooOld) {
		message.reset();
		return;
	}
	stats_.onPacket(extended, rtpTimestamp, nowUs, clockRate_, retransmission || result != NackTracker::Result::New);
	if (rttSampleUs > 0 && rttSampleUs < 5000000) {
		const double sample = static_cast<double>(rttSampleUs) / 1000.0;
		rttMs_ = rttMeasured_ ? 0.8 * rttMs_ + 0.2 * sample : sample;
		rttMeasured_ = true;
		if (monitor_)
			monitor_->rttMs.store(static_cast<uint32_t>(rttMs_ + 0.5), std::memory_order_relaxed);
	}
	if (result == NackTracker::Result::Reset)
		sendPliLocked(nowUs, send, true);
}

void ReceiveFeedbackHandler::periodic(int64_t nowUs, const rtc::message_callback &send)
{
	if (mediaSsrc_ == 0 || !stats_.started())
		return;

	// NACK for what is missing (video: Opus has no retransmission in browsers)
	if (video_ && nowUs - lastNackUs_ >= 5000) {
		lastNackUs_ = nowUs;
		const auto due = nack_.due(nowUs, static_cast<int64_t>(rttMs_ * 1000.0));
		if (!due.empty()) {
			// at most ~250 per packet (the FCI list stays far below the MTU)
			for (size_t i = 0; i < due.size(); i += 250) {
				std::vector<uint16_t> part(due.begin() + static_cast<long>(i),
				                           due.begin() + static_cast<long>(std::min(due.size(), i + 250)));
				sendRtcp(buildRtcpNack(ownSsrc_, mediaSsrc_, part), send);
			}
		}
	}

	const int64_t reportEveryUs = video_ ? 250000 : 500000;
	if (nowUs - lastReportUs_ < reportEveryUs)
		return;
	const int64_t intervalUs = lastReportUs_ ? nowUs - lastReportUs_ : reportEveryUs;
	lastReportUs_ = nowUs;

	// loss of this interval as the network made it (before repair), and what stayed lost
	const auto &c = nack_.counters();
	const int64_t highest = nack_.highest();
	const int64_t expected = intervalHighest_ ? highest - intervalHighest_ : 0;
	const uint64_t missing = c.missingSeen - intervalMissing_;
	const uint64_t reordered = c.reordered - intervalReordered_;
	const uint64_t lost = c.lostFinal - intervalLost_;
	intervalHighest_ = highest;
	intervalMissing_ = c.missingSeen;
	intervalReordered_ = c.reordered;
	intervalLost_ = c.lostFinal;
	double loss = 0.0, residual = 0.0;
	if (expected > 0) {
		loss = std::clamp(static_cast<double>(missing > reordered ? missing - reordered : 0) / expected, 0.0, 1.0);
		residual = std::clamp(static_cast<double>(lost) / expected, 0.0, 1.0);
	}
	const double alpha = std::min(1.0, static_cast<double>(intervalUs) / 2000000.0);
	lossEma_ += (loss - lossEma_) * alpha;
	residualEma_ += (residual - residualEma_) * alpha;

	std::vector<uint8_t> compound;
	RtcpReportBlockData block;
	block.mediaSsrc = mediaSsrc_;
	stats_.fillReport(block);
	if (lastSrArrivalUs_) {
		block.lastSr = lastSrCompactNtp_;
		block.delaySinceLastSr = static_cast<uint32_t>((nowUs - lastSrArrivalUs_) * 65536 / 1000000);
	}
	compound = buildRtcpReceiverReport(ownSsrc_, block);
	const uint64_t intervalBytes = intervalBytes_;
	intervalBytes_ = 0;
	if (video_ && bwe_.update(nowUs, loss)) {
		const auto remb = buildRtcpRemb(ownSsrc_, mediaSsrc_, std::min(bwe_.target(), capBps_));
		compound.insert(compound.end(), remb.begin(), remb.end());
	}
	sendRtcp(compound, send);

	const uint32_t jitterMs = static_cast<uint32_t>(stats_.jitterMs(clockRate_) + 0.5);
	if (monitor_) {
		if (video_) {
			CallNetworkSnapshot s;
			s.active = true;
			s.videoKbps = bwe_.incomingBps() / 1000;
			s.targetKbps = std::min(bwe_.target(), capBps_) / 1000;
			s.lossPercent = lossEma_ * 100.0;
			s.residualLossPercent = residualEma_ * 100.0;
			s.jitterMs = jitterMs;
			s.nacks = c.nackRequests;
			s.recovered = c.recovered;
			s.lost = c.lostFinal;
			s.overuse = bwe_.overusing();
			s.reorderWaitMs = static_cast<uint32_t>(reorderWaitUs(static_cast<uint32_t>(rttMs_), jitterMs) / 1000);
			monitor_->setVideo(s);
			monitor_->jitterMs.store(jitterMs, std::memory_order_relaxed);
		} else {
			const uint64_t kbps = intervalUs > 0 ? intervalBytes * 8ULL * 1000ULL / static_cast<uint64_t>(intervalUs) : 0;
			monitor_->setAudioKbps(static_cast<uint32_t>(kbps), lossEma_ * 100.0);
		}
	}

	if (video_ && nowUs - lastLogUs_ >= 10000000) {
		lastLogUs_ = nowUs;
		logCall("network: video %u kbit/s (asked %u), loss %.1f %% (left after repair %.2f %%), RTT %.0f ms%s, "
		        "jitter %u ms, NACK %llu, repaired %llu, lost %llu%s%s",
		        bwe_.incomingBps() / 1000, std::min(bwe_.target(), capBps_) / 1000, lossEma_ * 100.0,
		        residualEma_ * 100.0, rttMs_, rttMeasured_ ? "" : " (not measured yet)", jitterMs,
		        static_cast<unsigned long long>(c.nackRequests), static_cast<unsigned long long>(c.recovered),
		        static_cast<unsigned long long>(c.lostFinal), bwe_.overusing() ? ", queue grows: slowing the guest" : "",
		        impairment_.enabled() ? " [TEST impairment]" : "");
	}
}

} // namespace vdoninja
