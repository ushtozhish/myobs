/*
 * OBS VDO.Ninja Plugin (MyOBS)
 * Media handler of a received call track: RTX repair, NACK, receiver reports, PLI and REMB
 * (the logic is in vdoninja-receive-control.h).
 * SPDX-License-Identifier: AGPL-3.0-only
 */

#pragma once

#include "vdoninja-receive-control.h"

#include <rtc/rtc.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <unordered_map>

namespace vdoninja
{

class ReceiveFeedbackHandler final : public rtc::MediaHandler
{
public:
	// sees every RTP packet that goes on to the track (after repair), e.g. to log the first one
	using PacketObserver = std::function<void(const rtc::message_ptr &)>;

	ReceiveFeedbackHandler(bool video, std::shared_ptr<CallNetworkMonitor> monitor, int quality,
	                       PacketObserver observer = {});

	void media(const rtc::Description::Media &description) override;
	void incoming(rtc::message_vector &messages, const rtc::message_callback &send) override;
	bool requestKeyframe(const rtc::message_callback &send) override;
	// the maximum the guest may send (bit/s): caps the estimate, sends a REMB at once
	bool requestBitrate(unsigned int bitrate, const rtc::message_callback &send) override;

	void setQuality(int quality);

private:
	void handlePacket(rtc::message_ptr &message, int64_t nowUs, const rtc::message_callback &send);
	void periodic(int64_t nowUs, const rtc::message_callback &send);
	void sendPliLocked(int64_t nowUs, const rtc::message_callback &send, bool force);
	static void sendRtcp(const std::vector<uint8_t> &bytes, const rtc::message_callback &send);

	const bool video_;
	const uint32_t clockRate_;
	const std::shared_ptr<CallNetworkMonitor> monitor_;
	const PacketObserver observer_;
	std::mutex mutex_;
	uint32_t ownSsrc_ = 0;
	uint32_t mediaSsrc_ = 0;
	std::unordered_map<uint8_t, uint8_t> rtxPayloadTypes_;
	NackTracker nack_;
	RtpReceiveStatistics stats_;
	ReceiveBandwidthEstimator bwe_;
	uint32_t capBps_ = 0;
	std::atomic<int> pendingQuality_{-1};
	uint32_t lastSrCompactNtp_ = 0;
	int64_t lastSrArrivalUs_ = 0;
	int64_t lastReportUs_ = 0;
	int64_t lastNackUs_ = 0;
	int64_t lastPliUs_ = 0;
	int64_t lastLogUs_ = 0;
	double rttMs_ = 100.0;
	bool rttMeasured_ = false;
	// loss over the reporting interval and smoothed for the operator
	int64_t intervalHighest_ = 0;
	uint64_t intervalMissing_ = 0;
	uint64_t intervalReordered_ = 0;
	uint64_t intervalLost_ = 0;
	uint64_t intervalBytes_ = 0;
	double lossEma_ = 0.0;
	double residualEma_ = 0.0;
	// test impairment
	ImpairmentConfig impairment_;
	std::mt19937 rng_;
	std::multimap<int64_t, rtc::message_ptr> delayed_;
	uint64_t impairDropped_ = 0;
	int64_t lastImpairReleaseUs_ = 0;
};

} // namespace vdoninja
