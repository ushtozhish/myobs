// Test helper for the bonding server (CI, Linux): the field side of MyOBS without MyOBS. An SRTLA sender over
// three «connections» (127.0.0.1, 127.0.0.2, 127.0.0.3) to the server; FFmpeg calls the port it prints.
//   bond-sendtest <server> <port> <seconds> [block_link_at_s]
// Prints «PORT <n>» first, then every second the packets of every link; at block_link_at_s link 2 goes silent.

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
			s.SetLinkBlocked(1, true);
			std::printf("link 2 blocked\n");
		}
		std::printf("t=%d", t);
		for (const auto &l : s.Stats())
			std::printf("  %s %s %.0f kbit/s", l.localIp.c_str(), l.up ? "up" : "down", l.kbps);
		std::printf("\n");
		std::fflush(stdout);
	}
	return 0;
}
