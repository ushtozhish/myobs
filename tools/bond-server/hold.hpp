// myobs-bond: «Держать эфир при обрывах» - the platforms never lose the signal while the broadcast is on.
//
// The stream that comes in (path «live») and the one the platforms get (path «out») are apart:
//   decoder  (FFmpeg): «live» → raw pictures (yuv420p, the program's size and frame rate) + raw sound (s16le
//                      48 kHz stereo); started again and again while the stream comes and goes;
//   the pump (here):   one picture and its share of sound to the encoder on a steady clock - the newest picture
//                      that came, or the last one again (the frozen frame) and silence while nothing comes;
//   encoder  (FFmpeg): H.264 + AAC at a steady bitrate → «out» (RTSP, 127.0.0.1), running as long as the
//                      broadcast is on; the platform senders copy «out».
// So a drop of every connection (a tunnel, a dead cell, the field computer restarting) shows on the platforms as
// a frozen picture with silence for as long as it lasts, and the live picture comes back by itself; the
// platform's link (and its viewers' link) stays the same. The cost: the server encodes (about a core at 1080p).
#pragma once

#include <sys/wait.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <csignal>
#include <cstdio>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hold {

struct Settings {
	int w = 1920, h = 1080;
	int fpsNum = 25, fpsDen = 1;
	int kbps = 3000;
	std::string preset = "veryfast";
	std::string slate;        // a picture (PNG) shown after slateAfterMs of the frozen frame; empty: the frozen frame only
	int64_t slateStamp = 0;   // the file's time: a new picture restarts the holder
	int slateAfterMs = 3000;
	bool operator==(const Settings &o) const
	{
		return w == o.w && h == o.h && fpsNum == o.fpsNum && fpsDen == o.fpsDen && kbps == o.kbps && preset == o.preset &&
		       slate == o.slate && slateStamp == o.slateStamp && slateAfterMs == o.slateAfterMs;
	}
	bool operator!=(const Settings &o) const { return !(*this == o); }
};

struct State {
	bool running = false;   // the encoder runs (the broadcast is on)
	bool live = false;      // pictures come in now
	int64_t heldMs = 0;     // the frozen frame has been shown this long (0: live)
	int64_t holds = 0;      // how many times the stream dropped and was held
	int lagMs = 0;          // the pump behind its clock (the encoder too slow for this server)
	bool slow = false;      // lagging lately
	std::string error;      // the encoder's last words when it stopped
};

inline int64_t Ms()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/* a child process with pipes: fd 0 / 1 / 3 as asked (-1 = /dev/null), stderr to a pipe */
struct Child {
	pid_t pid = -1;
	int in0 = -1, out1 = -1, in3 = -1, out3 = -1, err = -1;

	/* inFds: our write ends for the child's 0 and 3; outFds: our read ends for its 1 and 3 */
	bool Spawn(const std::vector<std::string> &args, bool write0, bool write3, bool read1, bool read3)
	{
		int p0[2] = {-1, -1}, p1[2] = {-1, -1}, p3[2] = {-1, -1}, pe[2] = {-1, -1};
		auto mk = [](int *p) { return pipe(p) == 0; };
		if ((write0 && !mk(p0)) || (read1 && !mk(p1)) || ((write3 || read3) && !mk(p3)) || !mk(pe))
			return false;
		pid = fork();
		if (pid == 0) {
			const int nul = open("/dev/null", O_RDWR);
			dup2(write0 ? p0[0] : nul, 0);
			dup2(read1 ? p1[1] : nul, 1);
			dup2(pe[1], 2);
			if (write3)
				dup2(p3[0], 3);
			else if (read3)
				dup2(p3[1], 3);
			for (int fd = 4; fd < 1024; fd++)
				close(fd);
			setpgid(0, 0);
			std::vector<std::string> a = args;
			std::vector<char *> argv;
			for (std::string &s : a)
				argv.push_back(s.data());
			argv.push_back(nullptr);
			execvp(argv[0], argv.data());
			_exit(127);
		}
		auto closeBoth = [](int *p) {
			if (p[0] >= 0)
				close(p[0]);
			if (p[1] >= 0)
				close(p[1]);
		};
		if (pid < 0) {
			closeBoth(p0);
			closeBoth(p1);
			closeBoth(p3);
			closeBoth(pe);
			return false;
		}
		if (write0) {
			close(p0[0]);
			in0 = p0[1];
		}
		if (read1) {
			close(p1[1]);
			out1 = p1[0];
		}
		if (write3) {
			close(p3[0]);
			in3 = p3[1];
		} else if (read3) {
			close(p3[1]);
			out3 = p3[0];
		}
		close(pe[1]);
		err = pe[0];
		fcntl(err, F_SETFL, fcntl(err, F_GETFL) | O_NONBLOCK);
		return true;
	}

	bool Alive()
	{
		if (pid <= 0)
			return false;
		int st = 0;
		if (waitpid(pid, &st, WNOHANG) == pid) {
			pid = -1;
			return false;
		}
		return true;
	}

	std::string ReadErr(std::string &tail)
	{
		if (err < 0)
			return tail;
		char b[2048];
		for (;;) {
			const ssize_t n = read(err, b, sizeof(b));
			if (n <= 0)
				break;
			tail.append(b, (size_t)n);
		}
		if (tail.size() > 3000)
			tail.erase(0, tail.size() - 3000);
		return tail;
	}

	void CloseFds()
	{
		for (int *fd : {&in0, &out1, &in3, &out3, &err})
			if (*fd >= 0) {
				close(*fd);
				*fd = -1;
			}
	}

	void Stop()
	{
		CloseFds(); /* its pipes end: it ends too */
		if (pid > 0) {
			kill(-pid, SIGTERM);
			for (int i = 0; i < 30 && pid > 0; i++) {
				if (waitpid(pid, nullptr, WNOHANG) == pid)
					pid = -1;
				else
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
			}
			if (pid > 0) {
				kill(-pid, SIGKILL);
				waitpid(pid, nullptr, 0);
			}
		}
		pid = -1;
	}
};

/* a whole write (blocking pipe); false when the reader is gone */
inline bool WriteAll(int fd, const uint8_t *p, size_t n)
{
	while (n > 0) {
		const ssize_t w = write(fd, p, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		p += w;
		n -= (size_t)w;
	}
	return true;
}

/* a pipe written by its own thread: the encoder reads its two inputs in its own order (it probes one, then the
 * other), so the picture and the sound must never wait for each other. Bounded: the oldest are dropped when the
 * reader is too slow (depth tells how far behind it is). */
class PipeWriter {
public:
	explicit PipeWriter(int fd, size_t maxItems) : fd_(fd), max_(maxItems), t_([this]() { Run(); }) {}
	~PipeWriter()
	{
		{
			std::lock_guard<std::mutex> l(m_);
			stop_ = true;
		}
		cv_.notify_all();
		if (t_.joinable())
			t_.join();
	}
	bool Push(const uint8_t *p, size_t n)
	{
		{
			std::lock_guard<std::mutex> l(m_);
			if (!ok_)
				return false;
			q_.emplace_back(p, p + n);
			while (q_.size() > max_)
				q_.pop_front();
		}
		cv_.notify_one();
		return true;
	}
	size_t Depth()
	{
		std::lock_guard<std::mutex> l(m_);
		return q_.size();
	}
	bool Ok()
	{
		std::lock_guard<std::mutex> l(m_);
		return ok_;
	}

private:
	int fd_;
	size_t max_;
	std::mutex m_;
	std::condition_variable cv_;
	std::deque<std::vector<uint8_t>> q_;
	bool stop_ = false, ok_ = true;
	std::thread t_;
	void Run()
	{
		for (;;) {
			std::vector<uint8_t> b;
			{
				std::unique_lock<std::mutex> l(m_);
				cv_.wait(l, [this]() { return stop_ || !q_.empty(); });
				if (stop_)
					return;
				b.swap(q_.front());
				q_.pop_front();
			}
			if (!WriteAll(fd_, b.data(), b.size())) {
				std::lock_guard<std::mutex> l(m_);
				ok_ = false;
				return;
			}
		}
	}
};

class Holder {
public:
	Holder(std::string ffmpeg, uint16_t rtspPort) : ffmpeg_(std::move(ffmpeg)), rtspPort_(rtspPort) {}
	~Holder() { Stop(); }

	/* on while the broadcast is on (the platforms read «out»); new settings restart it */
	void Want(bool on, const Settings &s)
	{
		if (on && running_ && s != set_)
			Stop();
		if (on && !running_) {
			set_ = s;
			running_ = true;
			stop_ = false;
			thread_ = std::thread([this]() { Run(); });
		} else if (!on && running_) {
			Stop();
		}
	}

	void Stop()
	{
		if (!running_)
			return;
		stop_ = true;
		if (thread_.joinable())
			thread_.join();
		running_ = false;
		std::lock_guard<std::mutex> l(m_);
		st_ = State();
	}

	State Get()
	{
		std::lock_guard<std::mutex> l(m_);
		State s = st_;
		if (s.running && !s.live && heldSince_)
			s.heldMs = Ms() - heldSince_;
		return s;
	}

	static std::string Path() { return "out"; }

private:
	std::string ffmpeg_;
	uint16_t rtspPort_;
	Settings set_;
	std::atomic<bool> stop_{false};
	bool running_ = false;
	std::thread thread_;
	std::mutex m_;
	State st_;
	int64_t heldSince_ = 0;

	/* the decoder's output, filled by its reader threads */
	std::mutex qm_;
	std::deque<std::vector<uint8_t>> frames_;
	std::deque<uint8_t> audio_;
	std::atomic<int64_t> lastFrameMs_{0};

	std::vector<std::string> DecoderArgs() const
	{
		const std::string W = std::to_string(set_.w), H = std::to_string(set_.h);
		const std::string vf = "scale=" + W + ":" + H + ":force_original_aspect_ratio=decrease,pad=" + W + ":" + H +
				       ":(ow-iw)/2:(oh-ih)/2,fps=" + std::to_string(set_.fpsNum) + "/" + std::to_string(set_.fpsDen) + ",format=yuv420p";
		return {ffmpeg_, "-hide_banner", "-loglevel", "error", "-nostats", "-fflags", "nobuffer",
			/* back on air fast: a second of probing (the first key frame), not FFmpeg's five */
			"-analyzeduration", "1000000", "-probesize", "1000000", "-rtsp_transport", "tcp",
			"-i", "rtsp://127.0.0.1:" + std::to_string(rtspPort_) + "/live", "-map", "0:v:0", "-vf", vf, "-f", "rawvideo", "pipe:1",
			"-map", "0:a:0?", "-ac", "2", "-ar", "48000", "-f", "s16le", "pipe:3"};
	}

	std::vector<std::string> EncoderArgs() const
	{
		const std::string size = std::to_string(set_.w) + "x" + std::to_string(set_.h);
		const std::string rate = std::to_string(set_.fpsNum) + "/" + std::to_string(set_.fpsDen);
		const int gop = std::max(1, (int)std::lround(2.0 * set_.fpsNum / std::max(1, set_.fpsDen)));
		const std::string k = std::to_string(set_.kbps) + "k", buf = std::to_string(set_.kbps * 2) + "k";
		return {ffmpeg_, "-hide_banner", "-loglevel", "error", "-nostats", "-f", "rawvideo", "-pix_fmt", "yuv420p", "-s", size,
			"-framerate", rate, "-thread_queue_size", "64", "-i", "pipe:0", "-f", "s16le", "-ar", "48000", "-ac", "2",
			"-thread_queue_size", "64", "-i", "pipe:3", "-map", "0:v", "-map", "1:a", "-c:v", "libx264", "-preset", set_.preset,
			"-b:v", k, "-maxrate", k, "-bufsize", buf, "-g", std::to_string(gop), "-keyint_min", std::to_string(gop),
			"-sc_threshold", "0", "-pix_fmt", "yuv420p", "-profile:v", "high", "-c:a", "aac", "-b:a", "160k", "-f", "rtsp",
			"-rtsp_transport", "tcp", "rtsp://127.0.0.1:" + std::to_string(rtspPort_) + "/" + Path()};
	}

	/* the slate picture at the program's size (letterboxed on black), as one raw frame; empty when none */
	std::vector<uint8_t> LoadSlate(size_t frameBytes) const
	{
		std::vector<uint8_t> f;
		if (set_.slate.empty() || access(set_.slate.c_str(), R_OK) != 0)
			return f;
		const std::string W = std::to_string(set_.w), H = std::to_string(set_.h);
		Child c;
		if (!c.Spawn({ffmpeg_, "-hide_banner", "-loglevel", "error", "-i", set_.slate, "-frames:v", "1", "-vf",
			      "scale=" + W + ":" + H + ":force_original_aspect_ratio=decrease,pad=" + W + ":" + H + ":(ow-iw)/2:(oh-ih)/2,format=yuv420p",
			      "-f", "rawvideo", "pipe:1"},
			     false, false, true, false))
			return f;
		f.resize(frameBytes);
		size_t have = 0;
		while (have < frameBytes) {
			const ssize_t r = read(c.out1, f.data() + have, frameBytes - have);
			if (r <= 0)
				break;
			have += (size_t)r;
		}
		c.Stop();
		if (have != frameBytes)
			f.clear();
		return f;
	}

	void Run()
	{
		const size_t frameBytes = (size_t)set_.w * set_.h * 3 / 2;
		const std::vector<uint8_t> slate = LoadSlate(frameBytes);
		std::vector<uint8_t> shown(frameBytes);
		std::vector<uint8_t> last(frameBytes, 0);
		/* black: Y 16, U / V 128 */
		std::memset(last.data(), 16, (size_t)set_.w * set_.h);
		std::memset(last.data() + (size_t)set_.w * set_.h, 128, frameBytes - (size_t)set_.w * set_.h);
		const double fps = (double)set_.fpsNum / std::max(1, set_.fpsDen);
		const int64_t frameUs = (int64_t)std::llround(1e6 / fps);
		Child enc, dec;
		std::string encTail, decTail;
		std::thread vReader, aReader;
		std::atomic<bool> decAlive{false};
		int64_t decRetryMs = 0, decStartMs = 0;
		uint64_t n = 0;
		auto stopDecoder = [&]() {
			/* the process first: its pipes close, the readers see the end; then their fds */
			if (dec.pid > 0) {
				kill(-dec.pid, SIGKILL);
				waitpid(dec.pid, nullptr, 0);
				dec.pid = -1;
			}
			if (vReader.joinable())
				vReader.join();
			if (aReader.joinable())
				aReader.join();
			dec.CloseFds();
			decAlive = false;
			std::lock_guard<std::mutex> l(qm_);
			frames_.clear();
			audio_.clear();
		};
		auto startDecoder = [&]() {
			decTail.clear();
			decStartMs = Ms();
			if (!dec.Spawn(DecoderArgs(), false, false, true, true))
				return;
			decAlive = true;
			const int vfd = dec.out1, afd = dec.out3;
			vReader = std::thread([this, vfd, frameBytes, &decAlive]() {
				std::vector<uint8_t> f(frameBytes);
				size_t have = 0;
				for (;;) {
					const ssize_t r = read(vfd, f.data() + have, frameBytes - have);
					if (r <= 0)
						break;
					have += (size_t)r;
					if (have == frameBytes) {
						std::lock_guard<std::mutex> l(qm_);
						frames_.push_back(f);
						while (frames_.size() > 8) /* behind: the newest pictures count */
							frames_.pop_front();
						lastFrameMs_ = Ms();
						have = 0;
					}
				}
				decAlive = false;
			});
			aReader = std::thread([this, afd]() {
				uint8_t b[8192];
				for (;;) {
					const ssize_t r = read(afd, b, sizeof(b));
					if (r <= 0)
						break;
					std::lock_guard<std::mutex> l(qm_);
					audio_.insert(audio_.end(), b, b + r);
					const size_t cap = 48000 * 4; /* a second at most */
					if (audio_.size() > cap)
						audio_.erase(audio_.begin(), audio_.begin() + (audio_.size() - cap));
				}
			});
		};
		std::unique_ptr<PipeWriter> vw, aw;
		auto startEncoder = [&]() {
			encTail.clear();
			vw.reset();
			aw.reset();
			if (enc.Spawn(EncoderArgs(), true, true, false, false)) {
				vw = std::make_unique<PipeWriter>(enc.in0, (size_t)std::max(8.0, fps * 2));
				aw = std::make_unique<PipeWriter>(enc.in3, (size_t)std::max(8.0, fps * 2));
			}
		};
		auto stopEncoder = [&]() {
			/* the process first (a writer blocked in write() gets EPIPE), then the writers, then the fds */
			if (enc.pid > 0) {
				kill(-enc.pid, SIGKILL);
				waitpid(enc.pid, nullptr, 0);
				enc.pid = -1;
			}
			vw.reset();
			aw.reset();
			enc.CloseFds();
		};
		startEncoder();
		{
			std::lock_guard<std::mutex> l(m_);
			st_.running = true;
		}
		int64_t next = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
		int64_t lagSince = 0;
		bool wasLive = false;
		std::vector<uint8_t> pcm;
		while (!stop_) {
			/* the decoder: again while the stream is away */
			/* a decoder that gives nothing for 5 s (a stream that hangs) is started again */
			if (decAlive && Ms() - std::max(lastFrameMs_.load(), decStartMs) > 5000)
				decAlive = false;
			if (!decAlive && Ms() >= decRetryMs) {
				if (dec.pid > 0 || vReader.joinable())
					stopDecoder();
				startDecoder();
				decRetryMs = Ms() + 1000;
			}
			/* the picture: the newest that came, else the last one again */
			bool fresh = false;
			size_t samples = (size_t)(std::floor((double)(n + 1) * 48000.0 / fps) - std::floor((double)n * 48000.0 / fps));
			pcm.assign(samples * 4, 0);
			{
				std::lock_guard<std::mutex> l(qm_);
				if (!frames_.empty()) {
					last.swap(frames_.front());
					frames_.pop_front();
					fresh = true;
					if (audio_.size() >= pcm.size()) {
						std::copy(audio_.begin(), audio_.begin() + (long)pcm.size(), pcm.begin());
						audio_.erase(audio_.begin(), audio_.begin() + (long)pcm.size());
					}
				}
			}
			const bool live = fresh || Ms() - lastFrameMs_.load() < 500;
			{
				std::lock_guard<std::mutex> l(m_);
				if (live != wasLive) {
					if (!live) {
						heldSince_ = Ms();
						st_.holds++; /* (only after it was live: wasLive starts false) */
					} else {
						heldSince_ = 0;
					}
					wasLive = live;
				}
				st_.live = live;
			}
			/* the picture to send: live or frozen; after a while the slate, dissolving in over half a second */
			const uint8_t *pic = last.data();
			int64_t heldFor = 0;
			{
				std::lock_guard<std::mutex> l(m_);
				heldFor = !live && heldSince_ ? Ms() - heldSince_ : 0;
			}
			if (!slate.empty() && heldFor > set_.slateAfterMs) {
				const double a = std::min(1.0, (double)(heldFor - set_.slateAfterMs) / 500.0);
				if (a >= 1.0) {
					pic = slate.data();
				} else {
					const int k = (int)(a * 256.0);
					for (size_t i = 0; i < frameBytes; i++)
						shown[i] = (uint8_t)((last[i] * (256 - k) + slate[i] * k) >> 8);
					pic = shown.data();
				}
			}
			/* to the encoder: the sound first (small), then the picture */
			if (!enc.Alive() || !vw || !aw || !aw->Push(pcm.data(), pcm.size()) || !vw->Push(pic, frameBytes)) {
				enc.ReadErr(encTail);
				{
					std::lock_guard<std::mutex> l(m_);
					const size_t nl = encTail.find_last_of('\n', encTail.size() > 1 ? encTail.size() - 2 : 0);
					st_.error = nl == std::string::npos ? encTail : encTail.substr(nl + 1);
				}
				stopEncoder();
				std::this_thread::sleep_for(std::chrono::milliseconds(1000));
				startEncoder();
				next = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
				continue;
			}
			enc.ReadErr(encTail);
			dec.ReadErr(decTail);
			/* their messages to the server's journal (stderr): once each */
			for (std::string *t : {&encTail, &decTail}) {
				const size_t nl = t->find_last_of('\n');
				if (nl != std::string::npos) {
					/* the decoder's «no stream yet» (404, every second while it is away) is no news */
					if (t == &decTail && t->find("404 Not Found") != std::string::npos) {
						t->erase(0, nl + 1);
						continue;
					}
					std::fprintf(stderr, "myobs-bond: %s: %s\n", t == &encTail ? "encoder" : "decoder", t->substr(0, nl).c_str());
					t->erase(0, nl + 1);
				}
			}
			n++;
			next += frameUs;
			const int64_t nowUs = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
			/* behind: the pump's own clock, or the encoder not taking the pictures as fast as they come */
			const int64_t queued = vw ? (int64_t)(vw->Depth() * 1000.0 / fps) : 0;
			const int64_t lag = std::max<int64_t>((nowUs - next) / 1000, queued);
			{
				std::lock_guard<std::mutex> l(m_);
				st_.lagMs = (int)std::max<int64_t>(0, lag);
				if (lag > 200) {
					if (!lagSince)
						lagSince = Ms();
				} else {
					lagSince = 0;
				}
				st_.slow = lagSince && Ms() - lagSince > 3000;
			}
			if ((nowUs - next) / 1000 > 2000) /* far behind (a slow server): start the clock again, not a burst */
				next = nowUs;
			else if (next > nowUs)
				std::this_thread::sleep_for(std::chrono::microseconds(next - nowUs));
		}
		stopDecoder();
		stopEncoder();
	}
};

} // namespace hold
