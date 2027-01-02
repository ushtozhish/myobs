// Adaptive bitrate for SRT streams, above all bonded ones (SRTLA): in the field the capacity of the connections
// (USB modems, Wi-Fi) changes all the time; the video bitrate follows it, as BELABOX does. Lowered fast when the
// connections cannot carry the stream, raised slowly when they can, within min..max.
//
// The signals come from the sender between the SRT output and the network (srtla.hpp, Sender::Flow), measured
// every ~500 ms:
//   backlog - SRT packets sent and not yet acknowledged by the receiver, in milliseconds of the stream (BELABOX's
//             main signal, the SRT send buffer): it grows as soon as the connections carry less than is sent
//             (queues fill, losses wait for their repair);
//   round trip - the receiver's RTT (in its SRT acknowledgements) above its quiet baseline: queues in modems;
//   loss - the share of packets SRT sent again;
//   delivered - the receiver's receiving rate: where to drop to when it is far below the bitrate.
// Levels (thresholds grow with the SRT latency L - the stream tolerates more with a longer latency):
//   severe (backlog or round trip over L/2)               - down to 60 % at once (or to what arrives);
//   heavy  (over L/4; loss over 12 % *)                   - down 20 % (or to what arrives), once a second;
//   mild   (over L/8; loss over 6 % *)                    - down 8 %, at most every 2 s;
//          * losses only while the backlog is above quiet: their repairs hold the stream up;
//   clean  (under L/16, loss under 3 %) for 2 s and 4 s after the last drop - up 5 % a second; the rate that was
//          too much the last time is remembered for 20 s: until then only up to 97 % of it, the last 10 % of the
//          way 2 % every 3 s - no saw-tooth around the limit.
//   Between clean and mild nothing changes (hysteresis). A level counts when two measurements in a row reach it.
//   Clean also needs the pressure (round trip / backlog excess) not rising; mild and heavy wait while it falls
//   (the queues drain after a drop: no second drop for the same congestion; severe too within 3 s of a drop).
// Pure logic, no engine: tests feed it synthetic signals (tests/abr-tests.hpp).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace myobs {
namespace abr {

struct Config {
	uint32_t minKbps = 1000, maxKbps = 6000;
	uint32_t startKbps = 0;   // 0: max
	uint32_t latencyMs = 200; // the SRT latency of the stream
	uint32_t audioKbps = 160; // the stream carries the sound too (and MPEG-TS): «what arrives» is more than the video
};

/* one measurement; -1 = not known */
struct Signals {
	int64_t nowMs = 0;
	bool live = true;          // false: not connected - nothing is decided, the baselines are forgotten
	double sendKbps = -1;      // SRT data leaving, first sends and again
	double deliveredKbps = -1; // the receiver's receiving rate
	double rttMs = -1;         // the receiver's round trip
	double backlogMs = -1;     // sent and not yet acknowledged
	double lossPct = 0;        // sent again / sent
};

enum class Level { Clean = 0, Hold = 1, Mild = 2, Heavy = 3, Severe = 4 };

inline const char *LevelName(Level l)
{
	switch (l) {
	case Level::Clean:
		return "clean";
	case Level::Hold:
		return "hold";
	case Level::Mild:
		return "mild congestion";
	case Level::Heavy:
		return "congestion";
	case Level::Severe:
		return "severe congestion";
	}
	return "";
}

class Controller {
public:
	explicit Controller(const Config &c = Config()) { Configure(c); }

	void Configure(const Config &c)
	{
		cfg_ = c;
		cfg_.maxKbps = std::max<uint32_t>(100, cfg_.maxKbps);
		cfg_.minKbps = std::clamp<uint32_t>(cfg_.minKbps, 100, cfg_.maxKbps);
		cfg_.latencyMs = std::max<uint32_t>(20, cfg_.latencyMs);
		cur_ = Clamp(cfg_.startKbps ? cfg_.startKbps : cfg_.maxKbps);
	}
	const Config &Settings() const { return cfg_; }

	uint32_t Kbps() const { return cur_; }
	Level Last() const { return level_; }
	const std::string &Reason() const { return reason_; }
	double RttBaseMs() const { return rttBase_; }
	/* -1: lowered in the last 3 s, +1: raised in the last 3 s, 0: steady */
	int Trend(int64_t nowMs) const
	{
		if (lastDecr_ > kNever && nowMs - lastDecr_ < 3000)
			return -1;
		if (lastIncr_ > kNever && nowMs - lastIncr_ < 3000)
			return 1;
		return 0;
	}

	/* a new connection: the baselines are measured anew, the bitrate stays */
	void Reset()
	{
		rttBase_ = rttAvg_ = -1;
		jitter_ = 0;
		slope_ = 0;
		havePressure_ = false;
		prevRaw_ = Level::Hold;
		cleanSince_ = kNever;
	}

	/* one measurement (every ~500 ms): the bitrate to use now */
	uint32_t Update(const Signals &s)
	{
		const int64_t now = s.nowMs;
		if (!s.live) {
			Reset();
			level_ = Level::Hold;
			return cur_;
		}
		if (s.rttMs >= 0) {
			if (rttBase_ < 0) {
				rttBase_ = rttAvg_ = s.rttMs;
				jitter_ = 0;
			}
			/* the quiet round trip: the lowest seen, creeping toward the present one (another path, another
			 * modem: after about a minute it is the new base) */
			rttBase_ = std::min(rttBase_, s.rttMs);
			rttBase_ += (s.rttMs - rttBase_) * 0.01;
			jitter_ = jitter_ * 0.8 + std::fabs(s.rttMs - rttAvg_) * 0.2;
			rttAvg_ = rttAvg_ * 0.8 + s.rttMs * 0.2;
		}
		const double L = cfg_.latencyMs;
		const double rttEx = s.rttMs >= 0 && rttBase_ >= 0 ? s.rttMs - rttBase_ : 0;
		/* in flight for a round trip is normal (+ the receiver acknowledges every 10 ms) */
		const double blEx = s.backlogMs >= 0 ? s.backlogMs - std::max(0.0, rttAvg_) - 30 : 0;
		const double loss = s.lossPct;
		/* the pressure and how it moves: rising = a queue filling, falling = draining. The backlog when it is
		 * known: it follows at once, the receiver's round trip is smoothed by SRT and lags */
		const double pressure = s.backlogMs >= 0 ? blEx : rttEx;
		if (havePressure_)
			slope_ = slope_ * 0.6 + (pressure - lastPressure_) * 0.4;
		lastPressure_ = pressure;
		havePressure_ = true;
		const double slopeTh = std::max(5.0, 0.01 * L);
		Level raw = Level::Hold;
		std::string why;
		auto over = [&](double v, double th, const char *what) {
			if (v > th && why.empty()) {
				char b[96];
				std::snprintf(b, sizeof(b), what, v);
				why = b;
			}
			return v > th;
		};
		/* losses count only when their repairs hold the stream up (the backlog is above quiet): SRT repairs losses
		 * of a lossy link or of a burst on its own, and a lower bitrate would not help those. Alone they never make
		 * it severe (the repairs of earlier losses go on while the queues drain). */
		const bool lossHurts = blEx >= std::max(0.06 * L, 20.0);
		/* the round trip itself against the buffer: a queue there from the very start (the bitrate above what the
		 * connections carry) raises the «quiet» base too, so the rise over the base does not show it; a repair
		 * needs a few round trips within the buffer */
		const double rttAbs = rttAvg_ >= 0 && L > 0 ? rttAvg_ : 0;
		if (over(rttAbs, std::max(0.5 * L, 500.0), "round trip %.0f ms of the buffer") |
		    over(blEx, std::max(0.5 * L, 150.0), "backlog +%.0f ms") | over(rttEx, std::max(0.5 * L, 150.0), "round trip +%.0f ms"))
			raw = Level::Severe;
		else if (over(rttAbs, std::max(0.35 * L, 350.0), "round trip %.0f ms of the buffer") | over(blEx, std::max(0.25 * L, 70.0), "backlog +%.0f ms") |
			 over(rttEx, std::max(0.25 * L, 4 * jitter_ + 50), "round trip +%.0f ms") | (lossHurts && over(loss, 12, "loss %.0f %%")))
			raw = Level::Heavy;
		else if (over(rttAbs, std::max(0.25 * L, 250.0), "round trip %.0f ms of the buffer") | over(blEx, std::max(0.12 * L, 35.0), "backlog +%.0f ms") |
			 over(rttEx, std::max(0.12 * L, 3 * jitter_ + 30), "round trip +%.0f ms") | (lossHurts && over(loss, 6, "loss %.0f %%")))
			raw = Level::Mild;
		else if (rttAbs < std::max(0.2 * L, 200.0) && blEx < std::max(0.06 * L, 20.0) && rttEx < std::max(0.06 * L, 2 * jitter_ + 15) && loss < 3 && slope_ < slopeTh)
			raw = Level::Clean;
		/* a level counts when the previous measurement reached it too (one spike decides nothing); severe right
		 * after any congestion */
		Level eff = Level::Hold;
		if (raw == Level::Clean && prevRaw_ == Level::Clean)
			eff = Level::Clean;
		else if (raw >= Level::Mild && prevRaw_ >= Level::Mild)
			eff = raw == Level::Severe ? Level::Severe : std::min(raw, prevRaw_);
		prevRaw_ = raw;
		level_ = eff;

		/* what arrives, as a video bitrate */
		const double deliveredVideo = s.deliveredKbps > 0 ? s.deliveredKbps * 0.9 - cfg_.audioKbps : -1;
		uint32_t next = cur_;
		if (eff >= Level::Mild) {
			cleanSince_ = kNever;
			const int64_t gap = eff == Level::Severe ? 1000 : eff == Level::Heavy ? 1200 : 2000;
			/* the queues already drain (an earlier drop works, or the capacity came back): wait, do not overshoot */
			const bool draining = slope_ < -slopeTh && (eff != Level::Severe || (lastDecr_ != kNever && now - lastDecr_ < 3000));
			if (cur_ > cfg_.minKbps && !draining && (lastDecr_ == kNever || now - lastDecr_ >= gap)) {
				double t;
				if (eff == Level::Severe) {
					t = cur_ * 0.6;
					if (deliveredVideo > 0)
						t = std::max(cur_ * 0.4, std::min(t, deliveredVideo));
				} else if (eff == Level::Heavy) {
					t = cur_ * 0.8;
					if (deliveredVideo > 0)
						t = std::max(cur_ * 0.6, std::min(t, deliveredVideo));
				} else {
					t = cur_ * 0.92;
				}
				/* what arrives is what the connections carry now: not far under it (the rest of the
				 * congestion is the queue still draining - cutting more would overshoot) */
				if (deliveredVideo > 0 && eff != Level::Mild)
					t = std::max(t, std::min<double>(cur_ * 0.92, deliveredVideo * 0.85));
				next = Clamp((uint32_t)t);
				if (next < cur_) {
					/* too much: this rate, or just over what arrived when that is lower */
					ceiling_ = deliveredVideo > 0 ? std::clamp<uint32_t>((uint32_t)(deliveredVideo * 1.05), next, cur_) : cur_;
					ceilingAt_ = now;
					lastDecr_ = now;
					reason_ = std::string(LevelName(eff)) + ": " + why;
				}
			}
		} else if (eff == Level::Clean) {
			if (cleanSince_ == kNever)
				cleanSince_ = now;
			/* the rate that was too much the last time: for 20 s only up to just under it, slowly near it */
			const bool remembered = ceiling_ && now - ceilingAt_ < 20000;
			const bool nearTop = remembered && cur_ >= ceiling_ * 0.9;
			const uint32_t top = remembered ? std::min<uint32_t>(cfg_.maxKbps, (uint32_t)(ceiling_ * 0.97)) : cfg_.maxKbps;
			const int64_t step = nearTop ? 3000 : 1000;
			if (cur_ < top && now - cleanSince_ >= 2000 && (lastDecr_ == kNever || now - lastDecr_ >= 4000) &&
			    (lastIncr_ == kNever || now - lastIncr_ >= step)) {
				const double add = nearTop ? std::max(30.0, cur_ * 0.02) : std::max(50.0, cur_ * 0.05);
				next = Clamp((uint32_t)std::min<double>(cur_ + add, std::max<uint32_t>(top, cur_)));
				if (next > cur_) {
					lastIncr_ = now;
					reason_ = nearTop ? "clean, close to the last limit" : "clean";
				}
			}
		} else {
			cleanSince_ = kNever;
		}
		cur_ = next;
		return cur_;
	}

private:
	static constexpr int64_t kNever = INT64_MIN / 2;
	uint32_t Clamp(uint32_t k) const
	{
		k = (k + 5) / 10 * 10; /* whole 10 kbit/s */
		return std::clamp(k, cfg_.minKbps, cfg_.maxKbps);
	}

	Config cfg_;
	uint32_t cur_ = 0;
	Level level_ = Level::Hold, prevRaw_ = Level::Hold;
	std::string reason_;
	double rttBase_ = -1, rttAvg_ = -1, jitter_ = 0;
	double slope_ = 0, lastPressure_ = 0;
	bool havePressure_ = false;
	int64_t lastDecr_ = kNever, lastIncr_ = kNever, cleanSince_ = kNever;
	uint32_t ceiling_ = 0;
	int64_t ceilingAt_ = kNever;
};

} // namespace abr
} // namespace myobs
