// Test helper for the bonding server (CI, Linux): the field side of MyOBS without MyOBS. An SRTLA sender over
// three «connections» (127.0.0.1, 127.0.0.2, 127.0.0.3) to the server; FFmpeg calls the port it prints.
//   bond-sendtest <server> <port> <seconds> [kill_link_at_s] [dead|blocked] [revive_at_s]
// Prints «PORT <n>» first, then every second every link; at kill_link_at_s link 2 dies:
//   dead    - silently (a modem losing signal; the sender must notice by itself) - the default
//   blocked - the sender is told (it stops using it at once)
// and at revive_at_s it works again.

#include "../../plugins/common/srtla.hpp"

#include <cstdio>
#include <cstdlib>

int main(int argc, char **argv)
{
	if (argc < 4) {
		std::fprintf(stderr, "usage: bond-sendtest <server> <port> <seconds> [block_link_at_s]\n");
		return 2;
	}
	const int seconds = std::atoi(argv[3]);
	const int blockAt = argc > 4 ? std::atoi(argv[4]) : -1;
	const bool dead = !(argc > 5 && std::string(argv[5]) == "blocked");
	const int reviveAt = argc > 6 ? std::atoi(argv[6]) : -1;
	myobs::srtla::Sender s;
	std::string err;
	if (!s.Start(argv[1], (uint16_t)std::atoi(argv[2]), {"127.0.0.1", "127.0.0.2", "127.0.0.3"}, &err)) {
		std::fprintf(stderr, "sender: %s\n", err.c_str());
		return 1;
	}
	std::printf("PORT %u\n", s.LocalPort());
	std::fflush(stdout);
	for (int t = 1; t <= seconds; t++) {
		std::this_thread::sleep_for(std::chrono::seconds(1));
		if (t == blockAt) {
			if (dead)
				s.SetLinkDead(1, true);
			else
				s.SetLinkBlocked(1, true);
			std::printf("link 2 %s\n", dead ? "died silently" : "blocked");
		}
		if (t == reviveAt) {
			s.SetLinkDead(1, false);
			s.SetLinkBlocked(1, false);
			std::printf("link 2 works again\n");
		}
		std::printf("t=%d", t);
		for (const auto &l : s.Stats())
			std::printf("  %s %s%s %.0f kbit/s stalls %llu", l.localIp.c_str(), l.up ? "up" : "down", l.stalled ? " STALLED" : "", l.kbps,
				    (unsigned long long)l.stalls);
		std::printf("\n");
		std::fflush(stdout);
	}
	return 0;
}
