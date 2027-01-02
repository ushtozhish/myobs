/* Adaptive bitrate (core/abr.hpp): the controller on synthetic signals - a model of a connection whose capacity
 * changes (a queue that fills: the round trip and the unacknowledged packets grow, beyond it losses). CPU only,
 * deterministic, fast. The engine test (the bonded SRT output, a connection limited) is in srtla-tests.hpp.
 *
 * Included by myobs-tests.cpp inside its anonymous namespace (Check). */
#include "abr.hpp"

namespace abrtest {

namespace ab = myobs::abr;

/* the connection: capacity (kbit/s), a queue of at most 400 ms in front of it, 40 ms round trip when empty */
struct Net {
	double capacity = 9000;
	double queueKbit = 0;
	double baseRtt = 40;
	double jitterMs = 0;  // ± on the round trip (noise)
	double lossNoise = 0; // % of packets lost at random (a lossy but not full mobile link)
	uint32_t rnd = 12345;
	double Rand() /* 0..1 */
	{
		rnd = rnd * 1103515245u + 12345u;
		return ((rnd >> 8) & 0xFFFF) / 65535.0;
	}
	/* half a second at this video bitrate: what the sender in the middle would measure */
	ab::Signals Step(int64_t now, uint32_t videoKbps)
	{
		const double offered = (videoKbps + 160) * 1.05;
		queueKbit += (offered - capacity) * 0.5;
		const double maxQ = capacity * 0.4;
		double dropped = 0;
		if (queueKbit > maxQ) {
			dropped = queueKbit - maxQ;
			queueKbit = maxQ;
		}
		queueKbit = std::max(0.0, queueKbit);
		ab::Signals s;
		s.nowMs = now;
		const double qMs = queueKbit / capacity * 1000.0;
		s.rttMs = baseRtt + qMs + (Rand() * 2 - 1) * jitterMs;
		/* losses of a full queue wait for their repair (the backlog grows); random ones are repaired in time */
		const double overflowPct = dropped / (offered * 0.5) * 100.0;
		s.lossPct = overflowPct + Rand() * lossNoise;
		s.backlogMs = s.rttMs + 10 + (overflowPct > 0.5 ? 60 + overflowPct * 8 : 0);
		s.sendKbps = offered;
		s.deliveredKbps = std::min(offered, capacity);
		return s;
	}
};

struct Run {
	ab::Controller c;
	Net net;
	int64_t now = 0;
	int decreases = 0, increases = 0, turns = 0, lastDir = 0;
	bool inBounds = true;
	uint32_t lo = UINT32_MAX, hi = 0;
	explicit Run(const ab::Config &cfg) : c(cfg) {}
	/* seconds of the model; the bitrate range seen in it */
	void For(double sec)
	{
		lo = UINT32_MAX;
		hi = 0;
		for (int i = 0; i < (int)(sec * 2); i++) {
			now += 500;
			const uint32_t before = c.Kbps();
			const uint32_t k = c.Update(net.Step(now, before));
			inBounds = inBounds && k >= c.Settings().minKbps && k <= c.Settings().maxKbps;
			const int dir = k > before ? 1 : k < before ? -1 : 0;
			decreases += dir < 0;
			increases += dir > 0;
			if (dir && lastDir && dir != lastDir)
				turns++;
			if (dir)
				lastDir = dir;
			lo = std::min(lo, k);
			hi = std::max(hi, k);
		}
	}
	/* seconds until ok(bitrate) (-1: not within `limit` s) */
	double Until(std::function<bool(uint32_t)> ok, double limit)
	{
		for (int i = 0; i < (int)(limit * 2); i++) {
			if (ok(c.Kbps()))
				return i * 0.5;
			For(0.5);
		}
		return ok(c.Kbps()) ? limit : -1;
	}
};

void Cpu()
{
	std::printf("\n== adaptive bitrate: the controller on a modelled connection ==\n");
	ab::Config cfg;
	cfg.minKbps = 1000;
	cfg.maxKbps = 6000;
	cfg.latencyMs = 1000;
	Run r(cfg);

	/* plenty of capacity: the bitrate stays at the top */
	r.net.capacity = 9000;
	r.For(20);
	Check(r.c.Kbps() == 6000 && r.decreases == 0, "ABR: with room to spare the bitrate stays at max (" + std::to_string(r.c.Kbps()) + ", " +
							      std::to_string(r.decreases) + " decreases)");

	/* the capacity falls to 3000: down within a few seconds, below what fits, then steady without a saw-tooth */
	r.net.capacity = 3000;
	const double down = r.Until([](uint32_t k) { return (k + 160) * 1.05 <= 3000; }, 10);
	Check(down >= 0 && down <= 5, "ABR: capacity 6000 → 3000: the bitrate fits within 5 s (" + std::to_string(down) + " s, now " +
					      std::to_string(r.c.Kbps()) + ")");
	r.For(10);
	r.turns = 0;
	r.decreases = 0;
	r.For(30);
	std::printf("  capacity 3000 for 30 s: %u..%u kbit/s, %d decreases, %d turns\n", r.lo, r.hi, r.decreases, r.turns);
	/* 2700 fits (with the sound and the muxing); probing a little over it now and then is how the limit is found */
	Check(r.lo >= 1500 && r.hi <= 2950, "ABR: at capacity 3000 the bitrate stays in 1500..2950 (" + std::to_string(r.lo) + ".." + std::to_string(r.hi) + ")");
	Check(r.turns <= 4, "ABR: no oscillation at the limit (" + std::to_string(r.turns) + " turns in 30 s)");

	/* capacity back: up again, slowly but within a minute */
	r.net.capacity = 9000;
	r.decreases = 0;
	const double up = r.Until([](uint32_t k) { return k >= 5700; }, 60);
	Check(up >= 3 && up <= 45 && r.decreases == 0, "ABR: capacity back: the bitrate returns to max, not at once, within 45 s (" +
							   std::to_string(up) + " s, " + std::to_string(r.decreases) + " decreases)");

	/* less than the minimum: at the minimum, never under it; the stream is never above max */
	r.net.capacity = 600;
	r.For(20);
	Check(r.c.Kbps() == 1000, "ABR: capacity under the minimum: the bitrate stays at min (" + std::to_string(r.c.Kbps()) + ")");
	r.net.capacity = 9000;
	r.For(60);
	Check(r.inBounds, "ABR: the bitrate never left min..max");

	/* a lossy, jittery link with room to spare (mobile): no false alarms */
	Run n(cfg);
	n.net.capacity = 9000;
	n.net.jitterMs = 25;
	n.net.lossNoise = 4;
	n.For(120);
	Check(n.decreases <= 1 && n.c.Kbps() >= 5700, "ABR: a lossy (0–4 %), jittery (±25 ms) link with room: no needless drops (" +
							      std::to_string(n.decreases) + " decreases, " + std::to_string(n.c.Kbps()) + ")");

	/* many losses that SRT repairs in time (bursts on a lossy link, nothing waits): no drops either */
	Run b(cfg);
	b.net.capacity = 9000;
	b.net.lossNoise = 20;
	b.For(60);
	Check(b.decreases == 0, "ABR: 0–20 % losses repaired in time (no backlog): the bitrate is not lowered (" + std::to_string(b.decreases) +
					" decreases)");

	/* a short latency (200 ms, the MyOBS default) reacts too */
	ab::Config shortCfg = cfg;
	shortCfg.latencyMs = 200;
	Run s(shortCfg);
	s.net.capacity = 9000;
	s.For(10);
	s.net.capacity = 2500;
	const double sdown = s.Until([](uint32_t k) { return (k + 160) * 1.05 <= 2500; }, 10);
	Check(sdown >= 0 && sdown <= 5, "ABR: latency 200 ms, capacity 6000 → 2500: fits within 5 s (" + std::to_string(sdown) + " s)");

	/* bonding over mobile internet: a long round trip from the start (the queue is there before any «quiet» base
	 * was seen), the buffer 2000 ms: the bitrate still comes down to what the connections carry */
	ab::Config mob = cfg;
	mob.latencyMs = 2000;
	mob.maxKbps = 19000;
	Run m(mob);
	m.net.baseRtt = 300;
	m.net.capacity = 6000;
	m.net.queueKbit = 6000 * 0.3; /* already queued when the first measurement comes */
	const double mdown = m.Until([](uint32_t k) { return (k + 160) * 1.05 <= 6000; }, 20);
	Check(mdown >= 0 && mdown <= 15, "ABR: bonding, 300 ms round trip, a queue from the start, 19000 → capacity 6000: fits within 15 s (" +
					       std::to_string(mdown) + " s, now " + std::to_string(m.c.Kbps()) + ")");

	/* not connected: nothing decided, the bitrate kept */
	ab::Signals off;
	off.nowMs = s.now + 500;
	off.live = false;
	const uint32_t kept = s.c.Kbps();
	Check(s.c.Update(off) == kept, "ABR: while not connected the bitrate is kept");
}

} // namespace abrtest
