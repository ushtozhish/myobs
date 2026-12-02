/* MyOBS calls: unit checks of the receive-side network control of a call
 * (third_party/obs-vdoninja/src/vdoninja-receive-control.*): RTCP packets, NACK, the video reorder
 * buffer, the audio playout timeline under loss / jitter / a stall, the bandwidth estimate.
 * Included by call-test.cpp; needs only Check(). */
#pragma once

#include "vdoninja-receive-control.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace callnet {

using CheckFn = void (*)(bool, const std::string &);

inline void TestRtcp(CheckFn check)
{
	using namespace vdoninja;
	const std::vector<uint16_t> seqs = {65534, 65535, 0, 1, 3, 17, 40, 41};
	const auto nack = buildRtcpNack(0x11111111, 0x22222222, seqs);
	auto back = parseRtcpNackSequences(nack.data(), nack.size());
	std::sort(back.begin(), back.end());
	auto want = seqs;
	std::sort(want.begin(), want.end());
	check(back == want, "RTCP: generic NACK carries every missing sequence number (also across the wrap)");
	check(nack.size() % 4 == 0 && nack[1] == 205 && (nack[0] & 0x1F) == 1, "RTCP: NACK header (RTPFB, FMT 1)");
	const auto remb = buildRtcpRemb(0x11111111, 0x22222222, 2500000);
	const auto bitrate = parseRtcpRembBitrate(remb.data(), remb.size());
	check(bitrate && *bitrate == 2500000, "RTCP: REMB 2.5 Mbit/s round trip");
	const auto big = buildRtcpRemb(1, 2, 12000000);
	const auto bigBack = parseRtcpRembBitrate(big.data(), big.size());
	check(bigBack && std::llabs((long long)*bigBack - 12000000LL) < 100, "RTCP: REMB 12 Mbit/s (exponent) round trip");
	RtcpReportBlockData block;
	block.mediaSsrc = 0x22222222;
	block.fractionLost = 13;
	block.cumulativeLost = 42;
	const auto rr = buildRtcpReceiverReport(0x11111111, block);
	check(rr.size() == 32 && rr[1] == 201 && rr[4] == 0x11 && rr[8] == 0x22 && rr[12] == 13 && rr[15] == 42,
	      "RTCP: receiver report with our own SSRC as sender, real loss numbers");
	const auto pli = buildRtcpPli(0x11111111, 0x22222222);
	check(pli.size() == 12 && pli[1] == 206 && pli[4] == 0x11 && pli[8] == 0x22,
	      "RTCP: PLI from our SSRC to the media SSRC");
	/* compound: RR + SR from the guest: the SR's NTP is found */
	std::vector<uint8_t> sr = {0x80, 200, 0, 6, 0xAA, 0xBB, 0xCC, 0xDD, 0x12, 0x34, 0x56, 0x78,
				   0x9A, 0xBC, 0, 0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 3};
	std::vector<uint8_t> compound = rr;
	compound.insert(compound.end(), sr.begin(), sr.end());
	const auto srs = parseRtcpSenderReports(compound.data(), compound.size());
	check(srs.size() == 1 && srs[0].ssrc == 0xAABBCCDD && srs[0].compactNtp == 0x56789ABC,
	      "RTCP: sender report found in a compound packet (LSR for our receiver reports)");
}

inline void TestNack(CheckFn check)
{
	using namespace vdoninja;
	NackTracker t;
	t.reset();
	int64_t now = 0, ext = 0, rtt = -1;
	for (uint16_t s = 65530; s != 10; s++) {
		if (s == 65534 || s == 2 || s == 3)
			continue; /* lost */
		t.onPacket(s, now, &ext, &rtt);
		now += 1000;
	}
	check(t.missingCount() == 3, "NACK: three holes found across the sequence wrap");
	auto due = t.due(now + 10000, 100000);
	std::sort(due.begin(), due.end());
	check(due == std::vector<uint16_t>({2, 3, 65534}), "NACK: the three holes are asked for");
	check(t.due(now + 20000, 100000).empty(), "NACK: not asked again before about one round trip");
	const auto again = t.due(now + 10000 + 130000, 100000);
	check(again.size() == 3, "NACK: asked again after a round trip without repair");
	/* retransmission of 2 arrives: repaired, with an RTT sample only for once-asked packets */
	NackTracker u;
	u.reset();
	u.onPacket(100, 0, &ext, &rtt);
	u.onPacket(102, 1000, &ext, &rtt);
	u.due(20000, 100000);
	const auto r = u.onPacket(101, 100000, &ext, &rtt);
	check(r == NackTracker::Result::Recovered && rtt == 80000, "NACK: repaired packet gives the round trip time (80 ms)");
	check(u.onPacket(101, 100100, &ext, &rtt) == NackTracker::Result::Duplicate, "NACK: a second copy is a duplicate");
	/* a reordered packet (no NACK yet) is not counted as a repair */
	NackTracker v;
	v.reset();
	v.onPacket(1, 0, &ext, &rtt);
	v.onPacket(3, 1000, &ext, &rtt);
	check(v.onPacket(2, 2000, &ext, &rtt) == NackTracker::Result::Reordered && v.counters().reordered == 1,
	      "NACK: a packet that only came late is reordering, not loss");
}

inline void TestReorder(CheckFn check)
{
	using namespace vdoninja;
	RtpReorderBuffer<int> b;
	std::vector<int> out;
	auto emit = [&](int &&v) { out.push_back(v); };
	for (int s : {10, 11, 13, 14})
		b.push((uint16_t)s, 0, s);
	b.drain(1000, 100000, emit);
	check(out == std::vector<int>({10, 11}), "reorder: packets before a hole go on, after it they wait");
	b.push(12, 5000, 12);
	b.drain(6000, 100000, emit);
	check(out == std::vector<int>({10, 11, 12, 13, 14}), "reorder: the late packet fills the hole, all in order");
	check(b.push(12, 7000, 12) == RtpReorderBuffer<int>::Push::Late, "reorder: a copy of a played packet is dropped");
	b.push(16, 10000, 16);
	b.drain(50000, 100000, emit);
	check(out.back() == 14, "reorder: a hole is waited for (repair on its way)");
	const size_t skipped = b.drain(110000, 100000, emit);
	check(skipped == 1 && out.back() == 16, "reorder: after the wait the hole is given up and play goes on");
}

/* one Opus packet of 20 ms (CELT fullband, code 0) */
inline std::vector<uint8_t> Opus20()
{
	return {0xF8, 1, 2, 3};
}

struct PlayoutResult {
	bool contiguous = true;
	int64_t maxLateNs = 0;      /* most a timestamp was behind the clock when given out */
	uint64_t samples = 0;
	uint64_t decoded = 0;
	uint64_t concealed = 0;
	uint64_t reanchors = 0;
};

/* 20 s of 20 ms packets with loss, jitter (reordering) and optionally a network stall */
inline PlayoutResult RunPlayout(double lossPercent, int jitterMs, int stallAtMs, int stallMs, uint32_t seed)
{
	using namespace vdoninja;
	AudioPlayout p;
	std::mt19937 rng(seed);
	std::uniform_real_distribution<double> unit(0.0, 1.0);
	struct Arrival {
		int64_t at;
		uint16_t seq;
		uint32_t ts;
	};
	std::vector<Arrival> arrivals;
	const int packets = 1000;
	for (int i = 0; i < packets; i++) {
		if (unit(rng) * 100.0 < lossPercent)
			continue;
		int64_t at = (int64_t)i * 20000000LL + (int64_t)(unit(rng) * jitterMs * 1000000.0);
		if (stallMs > 0 && at >= (int64_t)stallAtMs * 1000000LL && at < (int64_t)(stallAtMs + stallMs) * 1000000LL)
			at = (int64_t)(stallAtMs + stallMs) * 1000000LL + (int64_t)(unit(rng) * 5000000.0); /* burst after */
		arrivals.push_back({at, (uint16_t)(60000 + i), (uint32_t)(4000000000u + (uint32_t)i * 960u)});
	}
	std::sort(arrivals.begin(), arrivals.end(), [](const Arrival &a, const Arrival &b) { return a.at < b.at; });
	PlayoutResult r;
	std::vector<AudioPlayout::Action> actions;
	uint64_t expectNext = 0;
	bool have = false;
	const auto packet = Opus20();
	size_t next = 0;
	const int64_t end = (int64_t)packets * 20000000LL + 500000000LL;
	auto consume = [&](int64_t now) {
		for (const auto &a : actions) {
			if (have && a.timestampNs != expectNext)
				r.contiguous = false;
			have = true;
			expectNext = a.timestampNs + (uint64_t)a.samples * 1000000000ULL / 48000ULL;
			/* the timeline is base + samples: exact for 48 kHz multiples of 1 ms; allow rounding */
			const int64_t late = now - (int64_t)a.timestampNs;
			r.maxLateNs = std::max(r.maxLateNs, late);
			r.samples += a.samples;
			if (a.kind == AudioPlayout::Action::Kind::Decode)
				r.decoded++;
		}
		actions.clear();
	};
	for (int64_t now = 0; now < end; now += 1000000) {
		while (next < arrivals.size() && arrivals[next].at <= now) {
			p.push(arrivals[next].seq, arrivals[next].ts, packet.data(), packet.size(), now);
			next++;
			p.pull(now, actions);
			consume(now);
		}
		if (now % 16000000 == 0) { /* the tick of the engine (~60 fps) */
			p.pull(now, actions);
			consume(now);
		}
	}
	r.concealed = p.counters().concealedSamples;
	r.reanchors = p.counters().reanchors;
	return r;
}

inline void TestAudioPlayout(CheckFn check)
{
	const PlayoutResult clean = RunPlayout(0.0, 10, 0, 0, 1);
	check(clean.contiguous && clean.reanchors == 0 && clean.decoded == 1000,
	      "audio playout: clean network - every packet played, one continuous timeline");
	const PlayoutResult lossy = RunPlayout(5.0, 40, 0, 0, 2);
	std::printf("  audio playout, 5 %% loss + 40 ms jitter: decoded %llu, concealed %.0f ms, latest %.1f ms, reanchors %llu\n",
		    (unsigned long long)lossy.decoded, lossy.concealed / 48.0, lossy.maxLateNs / 1e6,
		    (unsigned long long)lossy.reanchors);
	check(lossy.contiguous, "audio playout: 5 % loss and 40 ms jitter - timestamps stay continuous (no jumps for libobs)");
	check(lossy.maxLateNs <= 0, "audio playout: never late for the engine (no extra audio buffering in libobs)");
	check(lossy.decoded >= 920 && lossy.reanchors == 0, "audio playout: reordered packets are played, lost ones concealed");
	const PlayoutResult stall = RunPlayout(1.0, 20, 5000, 600, 3);
	std::printf("  audio playout, 600 ms stall: decoded %llu, concealed %.0f ms, latest %.1f ms, reanchors %llu\n",
		    (unsigned long long)stall.decoded, stall.concealed / 48.0, stall.maxLateNs / 1e6,
		    (unsigned long long)stall.reanchors);
	check(stall.contiguous && stall.maxLateNs <= 0 && stall.reanchors == 0,
	      "audio playout: a 600 ms network stall is bridged with silence on the same timeline");
	const double total = stall.samples / 48000.0;
	check(std::fabs(total - 20.0) < 0.6, "audio playout: the timeline keeps real time (" + std::to_string(total) + " s for 20 s)");
}

inline void TestBandwidth(CheckFn check)
{
	using namespace vdoninja;
	const auto &medium = callQualityPreset(1);
	check(medium.startKbps <= 1500 && medium.maxKbps <= 3000, "quality «Среднее»: starts at a sane rate, not 8 Mbit/s");
	check(callQualityPreset(99).index == kCallQualityDefault, "quality: unknown preset -> «Среднее»");

	/* a 1.5 Mbit/s path with a queue: the sender follows the REMB; the estimate must settle near
	 * the capacity and not stay far above it */
	ReceiveBandwidthEstimator bwe;
	bwe.configure(2500000, 200000, 6000000);
	const double capacity = 1500000.0;
	double queueBits = 0.0;
	uint32_t rtp = 0;
	int64_t lastFrame = 0;
	std::vector<uint32_t> targets;
	for (int64_t t = 0; t < 30000000; t += 33333) { /* 30 fps for 30 s */
		const double sendBps = bwe.target();
		const double frameBits = sendBps / 30.0;
		const double drained = capacity * (t - lastFrame) / 1e6;
		queueBits = std::max(0.0, queueBits - drained) + frameBits;
		lastFrame = t;
		double loss = 0.0;
		if (queueBits > capacity * 0.3) { /* 300 ms of buffer: the rest is lost */
			loss = (queueBits - capacity * 0.3) / frameBits;
			queueBits = capacity * 0.3;
		}
		const int64_t arrival = t + (int64_t)(queueBits / capacity * 1e6) + 20000;
		const int packets = std::max(1, (int)(frameBits / 8 / 1100));
		for (int i = 0; i < packets; i++)
			bwe.onPacket(arrival + i * 100, rtp, 1100, false);
		rtp += 3000;
		if (t % 250000 < 33333)
			bwe.update(arrival, std::min(1.0, loss));
		targets.push_back(bwe.target());
	}
	uint32_t lastTen = 0;
	for (size_t i = targets.size() - 300; i < targets.size(); i++)
		lastTen = std::max(lastTen, targets[i]);
	std::printf("  bandwidth: start 2500 kbit/s on a 1500 kbit/s path -> last 10 s at most %u kbit/s\n", lastTen / 1000);
	check(lastTen < 2000000, "bandwidth: on a 1.5 Mbit/s path the guest is slowed down below 2 Mbit/s");
	check(lastTen > 500000, "bandwidth: ... but not starved (above 0.5 Mbit/s)");

	/* clean fast path: grows from the start towards the preset maximum */
	ReceiveBandwidthEstimator up;
	up.configure(1200000, 200000, 2500000);
	rtp = 0;
	for (int64_t t = 0; t < 20000000; t += 33333) {
		const double frameBits = up.target() / 30.0;
		const int packets = std::max(1, (int)(frameBits / 8 / 1100));
		for (int i = 0; i < packets; i++)
			up.onPacket(t + 20000 + i * 50, rtp, 1100, false);
		rtp += 3000;
		if (t % 250000 < 33333)
			up.update(t + 20000, 0.0);
	}
	std::printf("  bandwidth: clean path, «Среднее» -> %u kbit/s after 20 s\n", up.target() / 1000);
	check(up.target() >= 2000000 && up.target() <= 2500000, "bandwidth: a clean path grows to the preset maximum");
}

inline void RunAll(CheckFn check)
{
	TestRtcp(check);
	TestNack(check);
	TestReorder(check);
	TestAudioPlayout(check);
	TestBandwidth(check);
}

} // namespace callnet
