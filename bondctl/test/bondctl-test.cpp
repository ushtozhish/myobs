// Linux CI test of bondctl against a real Ubuntu server (a Docker container with systemd and sshd, bond.yml):
// install, update, state, settings, key sign-in, host key check, a sudo user, removal.
// usage: bondctl-test <host> <ssh port> <root password> <server files dir> <work dir> install|uninstall|selftest
//   install also uses the user «op» (password «oppass-123», sudo with password) made by the workflow.
#include "bondctl.hpp"

#include <chrono>
#include <cstdio>
#include <thread>
#include <atomic>
#include <set>
#include <vector>
#include <cstdlib>
#include <fstream>
#include <string>

using namespace myobs::bond;

static int g_fails = 0;
static void Check(bool ok, const std::string &what)
{
	std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what.c_str());
	std::fflush(stdout);
	if (!ok)
		g_fails++;
}

static bool Contains(const std::string &s, const std::string &x)
{
	return s.find(x) != std::string::npos;
}

static void Print(const ServerState &st)
{
	std::printf("  state: reachable %d installed %d running %d version %s bondOk %d api %d broadcast %d platforms %zu error «%s»\n  json: %s\n",
		    st.reachable, st.installed, st.running, st.version.c_str(), st.bondOk, st.streamApi, st.broadcast, st.platforms.size(),
		    st.error.c_str(), st.rawJson.c_str());
}

static const PlatformState *Find(const ServerState &st, const std::string &id)
{
	for (const auto &p : st.platforms)
		if (p.id == id)
			return &p;
	return nullptr;
}

static bool WaitFor(const Access &a, ServerState &st, bool (*cond)(const ServerState &), int seconds = 15)
{
	Session s;
	for (int i = 0; i < seconds; i++) {
		st = s.Status(a);
		if (cond(st))
			return true;
		std::this_thread::sleep_for(std::chrono::seconds(1));
	}
	return false;
}

int main(int argc, char **argv)
{
	if (argc < 7) {
		std::fprintf(stderr, "usage: bondctl-test <host> <port> <root password> <server files dir> <work dir> install|uninstall\n");
		return 2;
	}
	const std::string host = argv[1], rootPw = argv[3], files = argv[4], work = argv[5], phase = argv[6];
	const int port = std::atoi(argv[2]);
	SetServerFilesDir(files);
	const std::string fpFile = work + "/fingerprint";

	Access root;
	root.host = host;
	root.port = port;
	root.user = "root";
	root.keyFile = work + "/myobs_ed25519";

	if (phase == "selftest") { /* no server: the library starts, a key is made, a closed port is refused */
		/* keys first, in a fresh process (nothing else of libssh used yet): 200 one after another, then 4 threads at
		 * once - a key that cannot be made now and then must not hide */
		{
			std::set<std::string> pubs;
			int bad = 0;
			std::string firstError;
			for (int i = 0; i < 200; i++) {
				const std::string f = work + "/stress_" + std::to_string(i);
				std::remove(f.c_str());
				std::string pub, err;
				if (!MakeKey(f, &pub, &err) || pub.rfind("ssh-ed25519 ", 0) != 0) {
					if (!bad++)
						firstError = err;
				} else {
					pubs.insert(pub);
				}
				std::remove(f.c_str());
				std::remove((f + ".pub").c_str());
			}
			Check(bad == 0 && pubs.size() == 200, "200 keys made one after another, all different (" + std::to_string(bad) + " failed " + firstError + ")");
			std::atomic<int> tbad{0}, tok{0};
			std::vector<std::thread> ts;
			for (int t = 0; t < 4; t++)
				ts.emplace_back([&, t]() {
					for (int i = 0; i < 25; i++) {
						const std::string f = work + "/thread_" + std::to_string(t) + "_" + std::to_string(i);
						std::remove(f.c_str());
						std::string pub, err;
						if (MakeKey(f, &pub, &err) && pub.rfind("ssh-ed25519 ", 0) == 0)
							tok++;
						else
							tbad++;
						std::remove(f.c_str());
						std::remove((f + ".pub").c_str());
					}
				});
			for (auto &th : ts)
				th.join();
			Check(tbad == 0 && tok == 100, "100 keys made in 4 threads at once (" + std::to_string(tbad.load()) + " failed)");
		}
		const std::string p1 = NewPassphrase();
		Check(p1.size() == 32 && p1 != NewPassphrase(), "NewPassphrase");
		Access a = root;
		a.password = "x";
		Settings st;
		st.passphrase = p1;
		std::remove(a.keyFile.c_str());
		const InstallResult r = Install(a, st, nullptr);
		std::printf("  %s\n", r.error.c_str());
		Check(!r.ok && Contains(r.error, "Cannot connect"), "SSH library started, the closed port refused: " + r.error);
		std::ifstream k(a.keyFile);
		std::string l1;
		std::getline(k, l1);
		Check(l1.rfind("-----BEGIN OPENSSH PRIVATE KEY-----", 0) == 0, "ed25519 key made");
		ServerState ss = Status(a);
		Check(!ss.reachable && Contains(ss.error, "Cannot connect"), "Status of a closed port: " + ss.error);
		std::printf(g_fails ? "bondctl-test selftest: %d FAILED\n" : "bondctl-test selftest: all passed\n", g_fails);
		return g_fails ? 1 : 0;
	}
	if (phase == "uninstall") {
		std::ifstream f(fpFile);
		std::getline(f, root.knownFingerprint);
		std::string err;
		const bool ok = Uninstall(root, &err);
		Check(ok, "Uninstall with the key " + err);
		const ServerState st = Status(root);
		Print(st);
		Check(st.reachable && !st.installed && !st.running, "after Uninstall: the server answers, nothing installed");
		std::printf(g_fails ? "bondctl-test uninstall: %d FAILED\n" : "bondctl-test uninstall: all passed\n", g_fails);
		return g_fails ? 1 : 0;
	}

	/* addresses and passphrases */
	const std::string pass = NewPassphrase();
	bool alnum = pass.size() == 32;
	for (char c : pass)
		alnum = alnum && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'));
	Check(alnum && NewPassphrase() != pass, "NewPassphrase: 32 letters and digits, different every time");
	Settings s;
	s.passphrase = pass;
	const std::string field = FieldAddress("203.0.113.5", s, 2000), studio = StudioAddress("203.0.113.5", s, 1500);
	std::printf("  field: %s\n  studio: %s\n", field.c_str(), studio.c_str());
	Check(field == "srtla://203.0.113.5:5000?streamid=publish:live&passphrase=" + pass + "&latency=2000000&timeout=5000000",
	      "FieldAddress: srtla://, publish:live, passphrase, latency in microseconds");
	Check(studio == "srt://203.0.113.5:8890?streamid=read:live&passphrase=" + pass + "&latency=1500000&timeout=5000000",
	      "StudioAddress: srt://, read:live, passphrase, latency in microseconds");
	Check(StudioAddress("2001:db8::1", s).rfind("srt://[2001:db8::1]:8890?", 0) == 0, "IPv6 host in brackets");

	/* a bad setting is refused before anything happens */
	{
		Settings bad = s;
		bad.passphrase = "short";
		Access a = root;
		a.password = rootPw;
		const InstallResult r = Install(a, bad, nullptr);
		Check(!r.ok && Contains(r.error, "passphrase"), "a too short passphrase is refused: " + r.error);
	}

	/* 1. first install with the root password */
	std::string fingerprint;
	{
		Access a = root;
		a.password = rootPw;
		std::string steps;
		const InstallResult r = Install(a, s, [&](const std::string &step, double f) {
			std::printf("  progress %.2f %s\n", f, step.c_str());
			std::fflush(stdout);
			steps += step + "|";
		});
		std::printf("---- install log ----\n%s---- end ----\n", r.log.c_str());
		Check(r.ok, "Install with the password: " + (r.ok ? std::string("ok") : r.error));
		Check(r.fingerprint.rfind("SHA256:", 0) == 0 && r.fingerprint.size() > 40, "host key fingerprint " + r.fingerprint);
		Check(r.arch == "amd64" && Contains(r.os, "Ubuntu"), "server: " + r.os + ", " + r.arch);
		Check(Contains(steps, "Connecting|") && Contains(steps, "Checking the server|") && Contains(steps, "Installing FFmpeg|") &&
			      Contains(steps, "Downloading MediaMTX|") && Contains(steps, "Uploading the bonding program|") &&
			      Contains(steps, "Starting the services|") && Contains(steps, "Checking that it works|"),
		      "every install step reported");
		std::ifstream k(root.keyFile), kp(root.keyFile + ".pub");
		std::string l1, l2;
		std::getline(k, l1);
		std::getline(kp, l2);
		Check(l1 == "-----BEGIN OPENSSH PRIVATE KEY-----" && l2.rfind("ssh-ed25519 ", 0) == 0, "key of this MyOBS made (ed25519, .pub)");
		Check(!Contains(r.log, pass), "the passphrase is not in the log");
		fingerprint = r.fingerprint;
		std::ofstream(fpFile) << fingerprint << "\n";
		if (!r.ok) {
			std::printf("bondctl-test install: the first install failed, the rest is not run\n");
			return 1;
		}
	}
	root.knownFingerprint = fingerprint;

	/* 2. again: an update (key first, the password given too) */
	{
		Access a = root;
		a.password = rootPw;
		const InstallResult r = Install(a, s, nullptr);
		if (!r.ok)
			std::printf("---- update log ----\n%s---- end ----\n", r.log.c_str());
		Check(r.ok && r.fingerprint == fingerprint, "Install again (update): " + (r.ok ? std::string("ok") : r.error));
		Check(Contains(r.log, "with the key of this MyOBS"), "the update signed in with the key");
		Check(Contains(r.log, "already installed"), "the update skips what is there (FFmpeg, MediaMTX)");
	}

	/* 3. state with the key, no password */
	{
		ServerState st;
		const bool ok = WaitFor(root, st, [](const ServerState &x) { return x.running && x.bondOk && x.streamApi; });
		Print(st);
		Check(ok && st.reachable && st.installed, "Status with the key, no password: running, bonding port open, MediaMTX answers");
		Check(st.version == ShippedVersion(), "server version " + st.version + " = shipped " + ShippedVersion());
		Check(st.fingerprint == fingerprint, "Status reports the host key");
		std::string journal, jerr;
		const bool jok = FetchJournal(root, &journal, &jerr);
		std::printf("  journal (%zu bytes): %s\n", journal.size(), journal.substr(0, 300).c_str());
		Check(jok && Contains(journal, "myobs-bond ") && Contains(journal, " started") && Contains(journal, "--- myobs-bond status"),
		      "FetchJournal: the server's journal and status come back " + jerr);
	}

	/* 4. platforms through Apply */
	{
		Settings s2 = s;
		Platform yt{"yt", "YouTube", "rtmp://a.rtmp.youtube.com/live2/secret-key-1", true};
		Platform tg{"tg", "Telegram", "rtmps://dc4-1.rtmp.t.me/s/secret-key-2", false};
		Platform bad{"x\ty", "Tab\nname", "rtmp://127.0.0.1:1/live/k\t3", true};
		s2.platforms = {yt, tg, bad};
		std::string err;
		Check(Apply(root, s2, &err), "Apply with 3 platforms, broadcast off " + err);
		ServerState st;
		const bool ok = WaitFor(root, st, [](const ServerState &x) {
			const PlatformState *a = Find(x, "yt"), *b = Find(x, "tg");
			return x.platforms.size() == 3 && a && b && a->state == "off" && b->state == "off";
		});
		Print(st);
		Check(ok, "the platforms are on the server, state off");
		const PlatformState *y = Find(st, "yt");
		Check(y && y->name == "YouTube" && y->enabled && !Contains(st.rawJson, "secret-key"), "names kept, stream keys not shown");
		Check(Find(st, "xy") != nullptr, "tabs and line breaks taken out of values");
		s2.broadcast = true;
		Check(Apply(root, s2, &err), "Apply broadcast on " + err);
		const bool ok2 = WaitFor(root, st, [](const ServerState &x) {
			const PlatformState *a = Find(x, "yt"), *b = Find(x, "tg");
			return x.broadcast && a && b && a->state == "waiting" && b->state == "off";
		});
		Print(st);
		Check(ok2, "broadcast on: the enabled platform waits for the stream, the disabled one is off");
	}

	/* 5. a wrong host key is refused before signing in */
	{
		Access a = root;
		a.password = rootPw;
		a.knownFingerprint = "SHA256:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
		const ServerState st = Status(a);
		Check(!st.reachable && Contains(st.error, "host key has changed") && st.fingerprint == fingerprint,
		      "Status with a wrong known fingerprint refused: " + st.error);
		const InstallResult r = Install(a, s, nullptr);
		Check(!r.ok && Contains(r.error, "host key has changed") && !Contains(r.log, "Signed in"), "Install with a wrong fingerprint refused, not signed in");
		std::string err;
		Check(!Apply(a, s, &err) && Contains(err, "host key"), "Apply with a wrong fingerprint refused");
	}

	/* 6. a wrong password without a key is refused */
	{
		Access a = root;
		a.keyFile = work + "/no-such-key";
		a.password = "wrong-password";
		const ServerState st = Status(a);
		Check(!st.reachable && Contains(st.error, "refused"), "wrong password refused: " + st.error);
	}

	/* 7. new SRT port and passphrase: MediaMTX restarted with them */
	{
		Settings s3 = s;
		s3.srtPort = 8891;
		s3.passphrase = NewPassphrase();
		std::string err;
		Check(Apply(root, s3, &err), "Apply a new SRT port and passphrase " + err);
		ServerState st;
		const bool ok = WaitFor(root, st, [](const ServerState &x) { return x.running && x.bondOk && x.streamApi && x.platforms.empty(); });
		Print(st);
		Check(ok, "running again after the port change");
	}

	/* 8. a user with sudo that asks for the password: the install (with the password) lets the key of this MyOBS
	 * run the server administration, and only it, without one */
	{
		Access op;
		op.host = host;
		op.port = port;
		op.user = "op";
		op.password = "oppass-123";
		op.keyFile = work + "/op_ed25519";
		op.knownFingerprint = fingerprint;
		Access noKey = op;
		noKey.keyFile = work + "/no-such-key";
		noKey.password.clear();
		std::string err;
		Settings s4 = s;
		s4.srtPort = 8891;
		const bool appliedNoKey = Apply(noKey, s4, &err);
		Check(!appliedNoKey && !err.empty(), "no password and no key: refused (" + err + ")");
		const InstallResult r = Install(op, s4, nullptr);
		if (!r.ok)
			std::printf("---- op install log ----\n%s---- end ----\n", r.log.c_str());
		Check(r.ok && Contains(r.log, "administration helper installed"), "Install as a sudo user with the password: " + (r.ok ? std::string("ok") : r.error));
		Access opKey = op;
		opKey.password.clear();
		const ServerState st = Status(opKey);
		Print(st);
		Check(st.reachable && st.running, "Status as the sudo user with the key only: " + st.error);
		s4.platforms = {{"p1", "Test", "rtmp://127.0.0.1:1/live/x", true}};
		err.clear();
		Check(Apply(opKey, s4, &err), "Apply as the sudo user with the key only, no password " + err);
		ServerState st2;
		Check(WaitFor(opKey, st2, [](const ServerState &x) { return x.running && x.platforms.size() == 1; }), "the sudo user's settings arrived");
		Settings bad = s4;
		bad.platforms = {{"p2", "Evil", "file:/etc/cron.d/x", true}};
		err.clear();
		const bool appliedBad = Apply(opKey, bad, &err);
		Check(!appliedBad && Contains(err, "rtmp://"), "a platform address other than rtmp(s):// / srt:// refused: " + err);
	}

	/* 9. a kept session: Close and again */
	{
		ServerState w;
		WaitFor(root, w, [](const ServerState &x) { return x.running; }); /* the sudo user's Apply restarted the services */
		Session ses;
		ServerState a = ses.Status(root), b = ses.Status(root);
		ses.Close();
		ServerState c = ses.Status(root);
		Print(c);
		Check(a.running && b.running && c.running, "Session: polling, closed, reconnected: " + a.error + b.error + c.error);
	}

	std::printf(g_fails ? "bondctl-test install: %d FAILED\n" : "bondctl-test install: all passed\n", g_fails);
	return g_fails ? 1 : 0;
}
