/* Bonding (SRTLA, plugins/common/srtla.hpp): the sender spreads SRT over several connections, the receiver puts
 * them together; a connection that stops getting through is left out and comes back; the SRT output of the
 * engine over two connections to the bonding server of an «+ SRT» input: picture and sound arrive, both
 * connections carry the stream. Adaptive bitrate (abr.hpp) over limited connections.
 *
 * Included by myobs-tests.cpp inside its anonymous namespace (Check, NetStats, NetNumber, NetWord, MakeSoundInput). */
#include "srtla.hpp"

namespace srtlatest {

namespace sl = myobs::srtla;

/* protocol alone: a fake SRT client and server on this computer, three connections (three sockets on 127.0.0.1) */
void Protocol()
{
	std::printf("\n== bonding (SRTLA) protocol ==\n");
	sl::NetInit();
	sl::Socket srv = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	bind(srv, (sockaddr *)&a, sizeof(a));
	socklen_t al = sizeof(a);
	getsockname(srv, (sockaddr *)&a, &al);
	sl::NonBlocking(srv);
	sl::Receiver rec;
	std::string err;
	Check(rec.Start(19440, "127.0.0.1", ntohs(a.sin_port), &err), "SRTLA: the bonding server listens (" + err + ")");
	sl::Sender snd;
	Check(snd.Start("127.0.0.1", 19440, {"127.0.0.1", "127.0.0.1", "127.0.0.1"}, &err), "SRTLA: the sender starts (" + err + ")");
	sl::Socket cli = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	sl::NonBlocking(cli);
	sockaddr_in to{};
	to.sin_family = AF_INET;
	to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	to.sin_port = htons(snd.LocalPort());
	int up = 0;
	for (int i = 0; i < 30 && up < 3; i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		up = 0;
		for (const auto &l : snd.Stats())
			up += l.up;
	}
	Check(up == 3, "SRTLA: all three connections register at the server (" + std::to_string(up) + ")");

	std::set<int32_t> got;
	int acks = 0;
	auto pump = [&](int from, int until) {
		for (int s = from; s < until; s++) {
			uint8_t p[16 + 1316] = {};
			p[0] = (uint8_t)((s >> 24) & 0x7F);
			p[1] = (uint8_t)(s >> 16);
			p[2] = (uint8_t)(s >> 8);
			p[3] = (uint8_t)s;
			sendto(cli, (const char *)p, sizeof(p), 0, (sockaddr *)&to, sizeof(to));
			if (s % 40 == 0)
				std::this_thread::sleep_for(std::chrono::milliseconds(4));
			uint8_t b[2000];
			for (;;) {
				sl::Addr from;
				from.len = sizeof(from.ss);
				const int n = (int)recvfrom(srv, (char *)b, sizeof(b), 0, (sockaddr *)&from.ss, &from.len);
				if (n <= 0)
					break;
				const int32_t sn = sl::SrtSeq(b, n);
				got.insert(sn);
				if (got.size() % 20 == 0) { /* the SRT server acknowledges */
					uint8_t ack[44] = {0x80, 0x02};
					const int32_t next = sn + 1;
					ack[16] = (uint8_t)(next >> 24);
					ack[17] = (uint8_t)(next >> 16);
					ack[18] = (uint8_t)(next >> 8);
					ack[19] = (uint8_t)next;
					sendto(srv, (const char *)ack, sizeof(ack), 0, (sockaddr *)&from.ss, from.len);
				}
			}
			for (;;) {
				uint8_t c[2000];
				const int n = (int)recv(cli, (char *)c, sizeof(c), 0);
				if (n <= 0)
					break;
				if (sl::Type(c, n) == sl::kSrtAck)
					acks++;
			}
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		uint8_t b[2000];
		for (;;) {
			const int n = (int)recvfrom(srv, (char *)b, sizeof(b), 0, nullptr, nullptr);
			if (n <= 0)
				break;
			got.insert(sl::SrtSeq(b, n));
		}
	};
	pump(0, 3000);
	Check(got.size() == 3000, "SRTLA: every packet reaches the SRT server (" + std::to_string(got.size()) + " of 3000)");
	Check(acks > 50, "SRTLA: the server's acknowledgements come back to the SRT client (" + std::to_string(acks) + ")");
	std::this_thread::sleep_for(std::chrono::milliseconds(1100));
	auto st = snd.Stats();
	int carrying = 0;
	for (const auto &l : st)
		carrying += l.bytes > 200000;
	Check(carrying == 3, "SRTLA: the stream is spread over all three connections (" + std::to_string(carrying) + ")");
	const auto rs = rec.Stats();
	Check(rs.size() == 1 && rs[0].conns.size() == 3, "SRTLA: the server sees one sender with three connections");

	/* a connection stops getting through (a modem loses signal): the others carry everything */
	snd.SetLinkBlocked(0, true);
	std::this_thread::sleep_for(std::chrono::milliseconds(4600));
	const uint64_t blockedBytes = snd.Stats()[0].bytes;
	got.clear();
	pump(3000, 6000);
	Check(got.size() == 3000, "SRTLA: with one connection gone every packet still arrives (" + std::to_string(got.size()) + " of 3000)");
	st = snd.Stats();
	Check(!st[0].up && st[0].bytes - blockedBytes < 20000, "SRTLA: the silent connection is left out");
	snd.SetLinkBlocked(0, false);
	bool back = false;
	for (int i = 0; i < 40 && !back; i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		back = snd.Stats()[0].up;
	}
	Check(back, "SRTLA: the connection joins again when it gets through");

	/* the server restarts (it forgets the group): the sender registers anew */
	rec.Stop();
	Check(rec.Start(19440, "127.0.0.1", ntohs(a.sin_port), &err), "SRTLA: the bonding server starts again");
	pump(6000, 6200); /* data to an unknown group: answered with «no group» */
	int again = 0;
	for (int i = 0; i < 80 && again < 3; i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		pump(6200 + i * 5, 6205 + i * 5);
		again = 0;
		for (const auto &l : snd.Stats())
			again += l.up;
	}
	Check(again == 3, "SRTLA: after a server restart the sender registers again (" + std::to_string(again) + " connections)");
	snd.Stop();
	rec.Stop();
	sl::CloseSocket(srv);
	sl::CloseSocket(cli);
}

/* the engine: the SRT output over two connections to the bonding server of an «+ SRT» input */
void Engine()
{
	std::printf("\n== bonding (SRTLA) through the engine ==\n");
	if (!obs_source_get_display_name("myobs_net")) {
		Check(false, "SRTLA: the network input (myobs_net) is registered");
		return;
	}
	obs_source_t *pattern = MakeSoundInput(2, 0.2);
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "proto", "srt");
	obs_data_set_string(s, "mode", "listener");
	obs_data_set_string(s, "host", "127.0.0.1");
	obs_data_set_int(s, "port", 19450);
	obs_data_set_int(s, "latency", 200);
	obs_data_set_string(s, "passphrase", "bonding-secret");
	obs_data_set_bool(s, "bond", true);
	obs_data_set_int(s, "bond_port", 19451);
	obs_source_t *in = obs_source_create("myobs_net", "SRTLA in", s, nullptr);
	obs_data_release(s);
	{
		myobs::Switcher sw;
		sw.AddInput(pattern, "Pattern");
		sw.AddInput(in, "SRTLA in");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		std::string j = NetStats(in);
		Check(j.find("\"bond\":{\"port\":19451") != std::string::npos, "SRTLA: the input's bonding server runs (" + j + ")");
		myobs::Streamer st;
		st.SetRetryPolicy(300, 1.5, 1000);
		myobs::StreamSettings ss;
		ss.video.keyintFrames = 15;
		ss.video.kbps = 2500;
		st.SetSettings(ss);
		myobs::StreamTarget t;
		t.id = "bond";
		t.name = "Bond";
		t.server = "srtla://127.0.0.1:19451?latency=200000&timeout=5000000";
		t.passphrase = "bonding-secret";
		t.bondIps = {"127.0.0.1", "127.0.0.1"};
		Check(st.Start(t), "SRTLA: the bonded SRT output starts (" + st.Error() + ")");
		double frames0 = -1;
		for (int i = 0; i < 120; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			j = NetStats(in);
			if (NetWord(j, "state") == "live" && NetNumber(j, "frames") > 30) {
				frames0 = NetNumber(j, "frames");
				break;
			}
		}
		std::printf("  %s\n", j.c_str());
		Check(frames0 > 30, "SRTLA: the input receives and decodes the picture over the bonded connections");
		std::this_thread::sleep_for(std::chrono::seconds(3));
		j = NetStats(in);
		const double fps = (NetNumber(j, "frames") - frames0) / 3.0;
		Check(fps > 25 && fps < 35, "SRTLA: pictures keep coming at the project rate (" + std::to_string(fps) + " fps)");
		size_t links = 0;
		for (size_t p = j.find("\"addr\""); p != std::string::npos; p = j.find("\"addr\"", p + 1))
			links++;
		Check(links == 2, "SRTLA: the bonding server sees both connections (" + std::to_string(links) + ")");
		const std::vector<myobs::StreamStatus> status = st.Status();
		int carrying = 0;
		std::string proto;
		if (!status.empty()) {
			proto = status[0].protocol;
			for (const myobs::BondLinkStatus &l : status[0].links)
				carrying += l.up && l.kbps > 100;
		}
		if (!status.empty())
			std::printf("  sender: %s\n  input: %s\n", status[0].bondCount.c_str(), j.c_str());
		Check(proto == "SRTLA" && carrying == 2, "SRTLA: the output reports both connections carrying the stream (" + proto + ", " +
							     std::to_string(carrying) + ")");
		st.StopAll();
	}
	obs_source_release(in);
	obs_source_release(pattern);
}

/* adaptive bitrate through the engine: the bonded SRT output with «adjust the bitrate to the connections»; both
 * connections are limited (2 × 1200 kbit/s, as modems losing signal) and freed again. The bitrate goes down within
 * a few seconds, never leaves min..max, comes back up; the encoder really changes; the picture keeps coming. */
void AdaptiveEngine()
{
	std::printf("\n== adaptive bitrate over bonding through the engine ==\n");
	if (!obs_source_get_display_name("myobs_net")) {
		Check(false, "ABR: the network input (myobs_net) is registered");
		return;
	}
	obs_source_t *pattern = MakeSoundInput(2, 0.2);
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "proto", "srt");
	obs_data_set_string(s, "mode", "listener");
	obs_data_set_string(s, "host", "127.0.0.1");
	obs_data_set_int(s, "port", 19460);
	obs_data_set_int(s, "latency", 400);
	obs_data_set_bool(s, "bond", true);
	obs_data_set_int(s, "bond_port", 19461);
	obs_source_t *in = obs_source_create("myobs_net", "ABR in", s, nullptr);
	obs_data_release(s);
	{
		myobs::Switcher sw;
		sw.AddInput(pattern, "Pattern");
		sw.AddInput(in, "ABR in");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		myobs::Streamer st;
		st.SetRetryPolicy(300, 1.5, 1000);
		myobs::StreamSettings ss;
		ss.video.keyintFrames = 30;
		ss.video.kbps = 4000;
		ss.video.rateControl = "CQP"; /* adaptive: CBR regardless */
		st.SetSettings(ss);
		myobs::StreamTarget t;
		t.id = "abr";
		t.name = "ABR";
		t.server = "srtla://127.0.0.1:19461?latency=400000&timeout=5000000";
		t.bondIps = {"127.0.0.1", "127.0.0.1"};
		t.adaptive = true;
		t.minKbps = 600;
		t.maxKbps = 4000;
		Check(st.Start(t), "ABR: the adaptive bonded output starts (" + st.Error() + ")");
		std::string j;
		double frames = -1;
		for (int i = 0; i < 150 && frames < 30; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			j = NetStats(in);
			if (NetWord(j, "state") == "live")
				frames = NetNumber(j, "frames");
		}
		Check(frames >= 30, "ABR: the picture arrives over the bonded connections (" + j + ")");
		auto status = [&]() {
			for (const myobs::StreamStatus &x : st.Status())
				if (x.id == "abr")
					return x;
			return myobs::StreamStatus();
		};
		myobs::StreamStatus x = status();
		Check(x.adaptive && x.minKbps == 600 && x.maxKbps == 4000 && x.adaptiveOff.empty(),
		      "ABR: the status reports adaptive 600..4000 (" + std::string(x.adaptive ? "on" : "off") + ", " + std::to_string(x.minKbps) + ".." +
			      std::to_string(x.maxKbps) + (x.adaptiveOff.empty() ? "" : ", " + x.adaptiveOff) + ")");
		Check(!x.sharedVideo, "ABR: the adaptive stream has an encoder of its own");

		bool inBounds = true;
		int silentWindows = 0;
		double lastFrames = frames;
		int64_t nextWindow = 0;
		uint32_t target = 0;
		/* one 200 ms step: the bitrate within its bounds, the picture still coming (2 s windows) */
		auto step = [&](int64_t ms) {
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			x = status();
			target = x.targetKbps;
			inBounds = inBounds && target >= 600 && target <= 4000;
			if (ms >= nextWindow) {
				const double f = NetNumber(NetStats(in), "frames");
				if (nextWindow && f <= lastFrames)
					silentWindows++;
				lastFrames = f;
				nextWindow = ms + 2000;
			}
		};
		int64_t ms = 0;
		for (int i = 0; i < 30; i++, ms += 200)
			step(ms);
		std::printf("  free: %u kbit/s, sent %.0f kbit/s, round trip %.1f ms\n", target, x.kbps, x.rttMs);
		Check(target >= 3600, "ABR: with free connections the bitrate stays near the top (" + std::to_string(target) + ")");

		/* the connections carry 2 × 1200 kbit/s */
		Check(st.SetTestLinkLimit("abr", -1, 1200, 250), "ABR: the connections are limited (test hook)");
		double down = -1;
		for (int i = 0; i < 100; i++, ms += 200) {
			step(ms);
			if (down < 0 && target <= 2400)
				down = i * 0.2;
		}
		const double limitedKbps = x.kbps;
		std::printf("  limited: down to %u kbit/s after %.1f s, sent %.0f kbit/s, round trip %.1f ms, %s\n", target, down, limitedKbps,
			    x.rttMs, x.adaptiveNote.c_str());
		Check(down >= 0 && down <= 8, "ABR: capacity 2400: the bitrate goes under it within 8 s (" + std::to_string(down) + " s)");
		Check(target <= 2400 && limitedKbps < 2800, "ABR: it stays under the capacity and the encoder follows (" + std::to_string(target) +
								    " kbit/s, sent " + std::to_string((int)limitedKbps) + ")");
		obs_encoder_t *enc = st.VideoEncoder("abr");
		obs_data_t *es = enc ? obs_encoder_get_settings(enc) : nullptr;
		const long long encKbps = es ? obs_data_get_int(es, "bitrate") : -1;
		if (es)
			obs_data_release(es);
		Check(encKbps == (long long)target, "ABR: the encoder's bitrate is the one decided (" + std::to_string(encKbps) + ")");

		/* free again: back up, slowly */
		st.SetTestLinkLimit("abr", -1, 0);
		double up = -1;
		for (int i = 0; i < 350 && up < 0; i++, ms += 200) {
			step(ms);
			if (target >= 3600)
				up = i * 0.2;
		}
		std::printf("  free again: %u kbit/s after %.1f s\n", target, up);
		Check(up >= 2 && up <= 70, "ABR: connections free again: the bitrate comes back up, not at once (" + std::to_string(up) + " s)");
		Check(inBounds, "ABR: the bitrate never left 600..4000");
		Check(silentWindows <= 1, "ABR: the picture kept coming throughout (" + std::to_string(silentWindows) + " silent 2 s windows)");
		std::printf("  input: %s\n", NetStats(in).c_str());
		st.StopAll();
	}
	obs_source_release(in);
	obs_source_release(pattern);
}

} // namespace srtlatest
