// MyOBS Zoom client (see zoomclient.hpp).
#include "zoomclient.hpp"

#include "myobs_zoom_ipc.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <map>
#include <random>
#include <thread>

#ifndef _WIN32 /* development on Linux / macOS */
#include <csignal>
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;
#endif

namespace myobs::zoom {

using myobs_zoom::MediaBlock;
using myobs_zoom::Msg;

const char *MeetingName(Meeting m)
{
	switch (m) {
	case Meeting::Idle: return "idle";
	case Meeting::Auth: return "auth";
	case Meeting::Joining: return "joining";
	case Meeting::WaitingHost: return "waiting_host";
	case Meeting::WaitingRoom: return "waiting_room";
	case Meeting::InMeeting: return "in_meeting";
	case Meeting::Ended: return "ended";
	case Meeting::Failed: return "failed";
	}
	return "idle";
}

const char *AudioModeName(AudioMode a)
{
	return a == AudioMode::Mixed ? "mixed" : a == AudioMode::None ? "none" : "isolated";
}

AudioMode AudioModeFrom(const std::string &s)
{
	return s == "mixed" ? AudioMode::Mixed : s == "none" ? AudioMode::None : AudioMode::Isolated;
}

namespace {

Meeting MeetingFrom(const std::string &s)
{
	for (Meeting m : {Meeting::Idle, Meeting::Auth, Meeting::Joining, Meeting::WaitingHost, Meeting::WaitingRoom,
			  Meeting::InMeeting, Meeting::Ended, Meeting::Failed})
		if (s == MeetingName(m))
			return m;
	return Meeting::Idle;
}

std::string NewSession()
{
	std::random_device rd;
	std::mt19937_64 g(((uint64_t)rd() << 32) ^ rd() ^ (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count());
	static const char hex[] = "0123456789abcdef";
	std::string s;
	for (int i = 0; i < 16; i++)
		s += hex[g() & 15];
	return s;
}

Event Ev(Event::Kind k)
{
	Event e;
	e.kind = k;
	return e;
}

bool AllDigits(const std::string &s)
{
	return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

} // namespace

struct Client::Impl {
	Client *owner = nullptr;
	mutable std::mutex m;
	/* configuration */
	std::string exe, logPath;
	bool mock = false;
	std::string clientId, clientSecret;
	bool wantMeeting = false;
	JoinSettings join;
	bool wantReturnVideo = false, wantReturnAudio = false;
	/* state */
	Status status;
	std::vector<Participant> people;
	std::deque<ChatLine> chat;
	struct Slot {
		SlotInfo info;
		std::unique_ptr<MediaBlock> block;
		uint32_t sentUser = 0xFFFFFFFFu; // what the bridge was last told
		AudioMode sentAudio = AudioMode::Isolated;
		int sentResolution = 0;
	};
	Slot slots[myobs_zoom::kMaxSlots];
	std::unique_ptr<MediaBlock> ret;
	std::map<int, Listener> listeners;
	int nextListener = 1;
	std::function<void(bool, const std::string &)> log;
	/* the bridge process and the pipe (client thread) */
	std::thread thread;
	std::atomic<bool> stopping{false};
	std::atomic<bool> linked{false};
	bool started = false;
	myobs_zoom::Pipe pipe;
#ifdef _WIN32
	HANDLE stopEvent = nullptr;
	HANDLE job = nullptr;
	HANDLE process = nullptr;
#else
	void *stopEvent = nullptr;
	pid_t process = 0;
#endif

	void Log(bool warning, const std::string &text)
	{
		std::function<void(bool, const std::string &)> f;
		{
			std::lock_guard<std::mutex> lock(m);
			f = log;
		}
		if (f)
			f(warning, text);
	}

	void Emit(const std::vector<Event> &events)
	{
		if (events.empty())
			return;
		std::vector<Listener> ls;
		{
			std::lock_guard<std::mutex> lock(m);
			for (auto &[id, l] : listeners)
				ls.push_back(l);
		}
		for (const Event &e : events)
			for (const Listener &l : ls)
				l(e);
	}

	bool SendMsg(const Msg &msg)
	{
		if (!linked)
			return false;
		return pipe.Send(msg);
	}

	const Participant *FindLocked(uint32_t user) const
	{
		for (const Participant &p : people)
			if (p.user == user)
				return &p;
		return nullptr;
	}

	/* which participant every slot shows; messages to send and «pinned» events (mutex held) */
	void ResolveLocked(std::vector<Msg> &out, std::vector<Event> &events)
	{
		std::vector<uint32_t> taken;
		auto present = [&](const std::string &name) -> const Participant * {
			for (const Participant &p : people)
				if (!p.self && p.name == name)
					return &p;
			return nullptr;
		};
		/* named targets first: they own their participants */
		for (Slot &s : slots)
			if (s.info.used && !s.info.target.empty() && s.info.target != kSpeaker)
				if (const Participant *p = present(s.info.target))
					taken.push_back(p->user);
		for (int i = 0; i < myobs_zoom::kMaxSlots; i++) {
			Slot &s = slots[i];
			if (!s.info.used)
				continue;
			uint32_t user = 0;
			std::string name;
			if (s.info.target == kSpeaker) {
				const Participant *sp = FindLocked(status.speaker);
				if (sp && !sp->self) {
					user = sp->user;
				} else if (const Participant *keep = FindLocked(s.info.user)) {
					user = keep->user; /* nobody (or we) speak: the last speaker stays */
				}
				if (const Participant *p = FindLocked(user))
					name = p->name;
			} else if (!s.info.target.empty()) {
				if (const Participant *p = present(s.info.target)) {
					user = p->user;
					name = p->name;
				}
			} else if (status.meeting == Meeting::InMeeting) {
				std::vector<const Participant *> order;
				for (const Participant &p : people)
					if (!p.self)
						order.push_back(&p);
				std::sort(order.begin(), order.end(), [](auto *a, auto *b) { return a->order < b->order; });
				for (const Participant *p : order)
					if (std::find(taken.begin(), taken.end(), p->user) == taken.end()) {
						user = p->user;
						name = p->name;
						s.info.target = p->name; /* pinned, as vMix: the input keeps this participant */
						Event e;
						e.kind = Event::Kind::SlotPinned;
						e.slot = i;
						e.name = p->name;
						e.user = p->user;
						events.push_back(e);
						break;
					}
			}
			if (user)
				taken.push_back(user);
			if (s.info.user != user)
				s.info.state = "waiting";
			s.info.user = user;
			s.info.resolved = name;
			if (!user)
				s.info.state = "waiting";
			if (s.sentUser != user || s.sentAudio != s.info.audio || s.sentResolution != s.info.resolution) {
				Msg msg("subscribe");
				msg.Set("slot", i).Set("user", user).Set("audio", AudioModeName(s.info.audio)).Set("resolution", s.info.resolution);
				out.push_back(msg);
				s.sentUser = user;
				s.sentAudio = s.info.audio;
				s.sentResolution = s.info.resolution;
			}
		}
	}

	void Resolve()
	{
		std::vector<Msg> out;
		std::vector<Event> events;
		{
			std::lock_guard<std::mutex> lock(m);
			ResolveLocked(out, events);
		}
		for (const Msg &msg : out)
			SendMsg(msg);
		Emit(events);
	}

	Msg JoinMsg() const
	{
		Msg msg("join");
		std::string number = join.meeting, password = join.password;
		if (!AllDigits(number)) {
			std::string pw;
			if (myobs_zoom::ParseMeetingLink(join.meeting, number, pw) && password.empty())
				password = pw;
		}
		msg.Set("meeting", number).Set("password", password).Set("name", join.name).Set("zak", join.zak);
		msg.Set("obf", join.obf).Set("host", join.host).Set("capture", join.capture).Set("sample_rate", 48000);
		return msg;
	}

	/* after (re)connection: everything the bridge must know */
	void Restore()
	{
		std::vector<Msg> out;
		{
			std::lock_guard<std::mutex> lock(m);
			if (!clientId.empty())
				out.push_back(Msg("auth").Set("client_id", clientId).Set("client_secret", clientSecret));
			if (wantMeeting)
				out.push_back(JoinMsg());
			for (int i = 0; i < myobs_zoom::kMaxSlots; i++) {
				Slot &s = slots[i];
				if (!s.info.used)
					continue;
				s.sentUser = 0;
				s.sentAudio = s.info.audio;
				s.sentResolution = s.info.resolution;
				s.info.user = 0;
				out.push_back(Msg("subscribe").Set("slot", i).Set("user", 0).Set("audio", AudioModeName(s.info.audio)).Set("resolution", s.info.resolution));
			}
			if (wantReturnVideo || wantReturnAudio)
				out.push_back(Msg("return").Set("video", wantReturnVideo).Set("audio", wantReturnAudio));
		}
		for (const Msg &msg : out)
			SendMsg(msg);
	}

	void ClearMeetingLocked()
	{
		people.clear();
		status.speaker = 0;
		for (Slot &s : slots) {
			s.info.user = 0;
			s.info.resolved.clear();
			s.info.state = "waiting";
			s.sentUser = 0xFFFFFFFFu;
		}
	}

	void Handle(const Msg &msg)
	{
		const std::string t = msg.Type();
		std::vector<Event> events;
		bool resolve = false;
		if (t == "log") {
			Log(false, "zoom bridge: " + msg.Str("text"));
			return;
		}
		{
			std::lock_guard<std::mutex> lock(m);
			if (t == "hello") {
				status.backend = msg.Str("backend");
				status.sdkVersion = msg.Str("sdk_version");
			} else if (t == "status") {
				const Meeting before = status.meeting;
				status.meeting = MeetingFrom(msg.Str("state"));
				status.error = msg.Str("error");
				status.code = (int)msg.Int("code");
				status.meetingId = msg.Str("meeting", status.meetingId);
				status.host = msg.Bool("host");
				status.raw = msg.Str("raw", status.raw);
				status.rawNote = msg.Str("raw_note");
				if (status.meeting != Meeting::InMeeting && status.meeting != Meeting::Joining &&
				    status.meeting != Meeting::WaitingRoom && status.meeting != Meeting::WaitingHost)
					ClearMeetingLocked();
				if (before != status.meeting) {
					Event e;
					e.kind = Event::Kind::Meeting;
					e.text = MeetingName(status.meeting);
					events.push_back(e);
				}
				resolve = true;
			} else if (t == "auth") {
				status.authOk = msg.Bool("ok");
				status.authError = msg.Str("error");
			} else if (t == "participant") {
				Participant p;
				p.user = (uint32_t)msg.Int("user");
				p.name = msg.Str("name");
				p.video = msg.Bool("video");
				p.muted = msg.Bool("muted");
				p.talking = msg.Bool("talking");
				p.hand = msg.Bool("hand");
				p.host = msg.Bool("host");
				p.self = msg.Bool("self");
				p.order = (int)msg.Int("order");
				auto it = std::find_if(people.begin(), people.end(), [&](const Participant &x) { return x.user == p.user; });
				if (it == people.end()) {
					people.push_back(p);
					Event e;
					e.kind = Event::Kind::Joined;
					e.user = p.user;
					e.name = p.name;
					events.push_back(e);
				} else {
					const bool renamed = it->name != p.name;
					*it = p;
					resolve = resolve || renamed;
				}
				events.push_back(Ev(Event::Kind::Participants));
				resolve = true;
			} else if (t == "left") {
				const uint32_t user = (uint32_t)msg.Int("user");
				auto it = std::find_if(people.begin(), people.end(), [&](const Participant &x) { return x.user == user; });
				Event e;
				e.kind = Event::Kind::Left;
				e.user = user;
				e.name = it != people.end() ? it->name : msg.Str("name");
				if (it != people.end())
					people.erase(it);
				if (status.speaker == user)
					status.speaker = 0;
				events.push_back(e);
				events.push_back(Ev(Event::Kind::Participants));
				resolve = true;
			} else if (t == "speaker") {
				status.speaker = (uint32_t)msg.Int("user");
				for (Participant &p : people)
					p.talking = p.user == status.speaker;
				Event e;
				e.kind = Event::Kind::Speaker;
				e.user = status.speaker;
				if (const Participant *p = FindLocked(e.user))
					e.name = p->name;
				events.push_back(e);
				resolve = true;
			} else if (t == "hand") {
				Event e;
				e.kind = Event::Kind::Hand;
				e.user = (uint32_t)msg.Int("user");
				e.raised = msg.Bool("raised");
				for (Participant &p : people)
					if (p.user == e.user) {
						p.hand = e.raised;
						e.name = p.name;
					}
				events.push_back(e);
			} else if (t == "chat") {
				ChatLine c;
				c.user = (uint32_t)msg.Int("user");
				c.name = msg.Str("name");
				c.text = msg.Str("text");
				c.time = msg.Int("time");
				chat.push_back(c);
				while (chat.size() > 200)
					chat.pop_front();
				Event e;
				e.kind = Event::Kind::Chat;
				e.user = c.user;
				e.name = c.name;
				e.text = c.text;
				events.push_back(e);
			} else if (t == "slot") {
				const int i = (int)msg.Int("slot", -1);
				if (i >= 0 && i < myobs_zoom::kMaxSlots && slots[i].info.used && (uint32_t)msg.Int("user") == slots[i].info.user) {
					slots[i].info.state = msg.Str("state");
					slots[i].info.width = (int)msg.Int("width");
					slots[i].info.height = (int)msg.Int("height");
				}
			} else if (t == "return_format") {
				status.returnWidth = (int)msg.Int("width", 1280);
				status.returnHeight = (int)msg.Int("height", 720);
				status.returnFps = (int)msg.Int("fps", 30);
			} else if (t == "return_stats") {
				status.returnFrames = (unsigned long long)msg.Int("video_frames");
				status.returnChunks = (unsigned long long)msg.Int("audio_chunks");
				status.returnOutOfOrder = (unsigned long long)msg.Int("out_of_order");
				status.returnAudioGaps = (unsigned long long)msg.Int("audio_gaps");
				status.returnLastCode = (uint32_t)msg.Int("last_code");
			}
		}
		if (resolve)
			Resolve();
		Emit(events);
	}

	void SetLink(Link l, const std::string &error = {})
	{
		{
			std::lock_guard<std::mutex> lock(m);
			if (status.link == l && status.linkError == error)
				return;
			status.link = l;
			if (!error.empty() || l == Link::Connected)
				status.linkError = error;
			if (l != Link::Connected) {
				status.meeting = Meeting::Idle;
				ClearMeetingLocked();
			}
		}
		Event e;
		e.kind = Event::Kind::Link;
		Emit({e, Ev(Event::Kind::Participants)});
	}

	bool Launch(std::string &error)
	{
		std::string path, log;
		bool useMock;
		{
			std::lock_guard<std::mutex> lock(m);
			path = exe;
			log = logPath;
			useMock = mock;
		}
#ifndef _WIN32
		if (path.empty() || access(path.c_str(), X_OK) != 0) {
			error = "the bridge program is not installed: " + path;
			return false;
		}
		std::vector<std::string> args = {path, "--session", owner->session_};
		if (useMock)
			args.push_back("--mock");
		if (!log.empty()) {
			args.push_back("--log");
			args.push_back(log);
		}
		std::vector<char *> argv;
		for (std::string &a : args)
			argv.push_back(a.data());
		argv.push_back(nullptr);
		pid_t pid = 0;
		if (posix_spawn(&pid, path.c_str(), nullptr, nullptr, argv.data(), environ) != 0) {
			error = "the bridge did not start";
			return false;
		}
		process = pid;
		return true;
#else
		const std::wstring w = myobs_zoom::Wide(path);
		if (path.empty() || GetFileAttributesW(w.c_str()) == INVALID_FILE_ATTRIBUTES) {
			error = "the bridge program is not installed: " + path;
			return false;
		}
		std::wstring cmd = L"\"" + w + L"\" --session " + myobs_zoom::Wide(owner->session_);
		if (useMock)
			cmd += L" --mock";
		if (!log.empty())
			cmd += L" --log \"" + myobs_zoom::Wide(log) + L"\"";
		std::wstring dir = w.substr(0, w.find_last_of(L"\\/"));
		STARTUPINFOW si = {};
		si.cb = sizeof(si);
		PROCESS_INFORMATION pi = {};
		if (!CreateProcessW(w.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
				    dir.empty() ? nullptr : dir.c_str(), &si, &pi)) {
			error = "the bridge did not start (error " + std::to_string(GetLastError()) + ")";
			return false;
		}
		if (!job) {
			job = CreateJobObjectW(nullptr, nullptr);
			JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {};
			li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
			if (job)
				SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li));
		}
		if (job)
			AssignProcessToJobObject(job, pi.hProcess);
		ResumeThread(pi.hThread);
		CloseHandle(pi.hThread);
		process = pi.hProcess;
		return true;
#endif
	}

	/* the bridge process has ended (its exit code) */
	bool Exited(long &code)
	{
		if (!process)
			return false;
#ifdef _WIN32
		if (WaitForSingleObject(process, 0) != WAIT_OBJECT_0)
			return false;
		DWORD c = 0;
		GetExitCodeProcess(process, &c);
		code = (long)c;
		return true;
#else
		int status = 0;
		if (waitpid(process, &status, WNOHANG) != process)
			return false;
		code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
		process = 0;
		return true;
#endif
	}

	void EndProcess(unsigned graceMs)
	{
		if (!process)
			return;
#ifdef _WIN32
		if (WaitForSingleObject(process, graceMs) != WAIT_OBJECT_0)
			TerminateProcess(process, 1);
		WaitForSingleObject(process, 2000);
		CloseHandle(process);
		process = nullptr;
#else
		long code = 0;
		for (unsigned t = 0; t < graceMs && !Exited(code); t += 20)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		if (process) {
			kill(process, SIGKILL);
			waitpid(process, nullptr, 0);
			process = 0;
		}
#endif
	}

	void WaitStop(unsigned ms)
	{
#ifdef _WIN32
		WaitForSingleObject(stopEvent, ms);
#else
		for (unsigned t = 0; t < ms && !stopping; t += 20)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
#endif
	}

	void Run()
	{
		const std::string pipeName = myobs_zoom::Pipe::PipeName(owner->session_);
		unsigned backoff = 1000;
		while (!stopping) {
			SetLink(Link::Starting);
			std::string error;
			bool helloSeen = false;
			const auto began = std::chrono::steady_clock::now();
			if (!pipe.CreateServer(pipeName)) {
				error = "no pipe";
			} else if (Launch(error)) {
				if (!pipe.WaitClient(15000, stopEvent)) {
					if (!stopping)
						error = "the bridge did not connect";
				} else {
					linked = true;
					pipe.Send(Msg("hello").Set("version", myobs_zoom::kProtocolVersion).Set("session", owner->session_));
					const auto helloBy = std::chrono::steady_clock::now() + std::chrono::seconds(10);
					std::string line;
					for (;;) {
						if (stopping) {
							pipe.Send(Msg("bye"));
							break;
						}
						const int r = pipe.ReadLine(line, 200, stopEvent);
						if (r < 0) {
							error = "the bridge has gone";
							break;
						}
						if (r > 0) {
							Msg msg;
							if (!Msg::Parse(line, msg))
								continue;
							if (msg.Type() == "hello") {
								if (msg.Has("error")) {
									error = "the bridge: " + msg.Str("error");
									Handle(msg);
									break;
								}
								helloSeen = true;
								Handle(msg);
								SetLink(Link::Connected);
								Log(false, "zoom bridge connected: " + msg.Str("backend") + " " + msg.Str("sdk_version"));
								Restore();
								continue;
							}
							Handle(msg);
						}
						long code = 0;
						if (Exited(code)) {
							/* gone: what it wrote last is still in the pipe */
							while (pipe.ReadLine(line, 0) > 0) {
								Msg msg;
								if (Msg::Parse(line, msg))
									Handle(msg);
							}
							error = "the bridge has stopped (code " + std::to_string(code) + ")";
							break;
						}
						if (!helloSeen && std::chrono::steady_clock::now() > helloBy) {
							error = "the bridge does not answer";
							break;
						}
					}
					linked = false;
				}
			}
			pipe.Close();
			EndProcess(stopping ? 4000 : 0);
			if (stopping)
				break;
			Log(true, "zoom bridge: " + error);
			SetLink(Link::Lost, error);
			{
				std::lock_guard<std::mutex> lock(m);
				status.restarts++;
			}
			if (std::chrono::steady_clock::now() - began > std::chrono::seconds(20))
				backoff = 1000;
			WaitStop(backoff);
			backoff = std::min(backoff * 2, 5000u);
		}
		SetLink(Link::Off);
	}
};

Client &Client::Get()
{
	static Client c;
	return c;
}

Client::Client() : d_(std::make_unique<Impl>()), session_(NewSession())
{
	d_->owner = this;
#ifdef _WIN32
	d_->stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
#endif
}

Client::~Client()
{
	Stop();
#ifdef _WIN32
	if (d_->stopEvent)
		CloseHandle(d_->stopEvent);
	if (d_->job)
		CloseHandle(d_->job);
#endif
}

void Client::Configure(const std::string &bridgeExe, bool mock, const std::string &logPath)
{
	std::lock_guard<std::mutex> lock(d_->m);
	d_->exe = bridgeExe;
	d_->mock = mock;
	d_->logPath = logPath;
}

std::string Client::BridgeExe() const
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->exe;
}

bool Client::Mock() const
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->mock;
}

void Client::Start()
{
	if (d_->started)
		return;
	d_->started = true;
	d_->stopping = false;
#ifdef _WIN32
	ResetEvent(d_->stopEvent);
#endif
	d_->thread = std::thread([this]() { d_->Run(); });
}

void Client::Stop()
{
	if (!d_->started)
		return;
	d_->stopping = true;
#ifdef _WIN32
	SetEvent(d_->stopEvent);
#endif
	if (d_->thread.joinable())
		d_->thread.join();
	d_->started = false;
}

bool Client::Started() const
{
	return d_->started;
}

void Client::SetCredentials(const std::string &clientId, const std::string &clientSecret)
{
	{
		std::lock_guard<std::mutex> lock(d_->m);
		if (d_->clientId == clientId && d_->clientSecret == clientSecret)
			return;
		d_->clientId = clientId;
		d_->clientSecret = clientSecret;
	}
	if (!clientId.empty())
		d_->SendMsg(Msg("auth").Set("client_id", clientId).Set("client_secret", clientSecret));
}

void Client::Join(const JoinSettings &j)
{
	Msg msg;
	{
		std::lock_guard<std::mutex> lock(d_->m);
		d_->join = j;
		d_->wantMeeting = true;
		msg = d_->JoinMsg();
	}
	d_->SendMsg(msg);
}

void Client::Leave()
{
	{
		std::lock_guard<std::mutex> lock(d_->m);
		d_->wantMeeting = false;
	}
	d_->SendMsg(Msg("leave"));
}

JoinSettings Client::LastJoin() const
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->join;
}

bool Client::WantsMeeting() const
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->wantMeeting;
}

void Client::SetReturn(bool video, bool audio)
{
	{
		std::lock_guard<std::mutex> lock(d_->m);
		if (d_->wantReturnVideo == video && d_->wantReturnAudio == audio)
			return;
		d_->wantReturnVideo = video;
		d_->wantReturnAudio = audio;
		d_->status.returnVideo = video;
		d_->status.returnAudio = audio;
	}
	d_->SendMsg(Msg("return").Set("video", video).Set("audio", audio));
}

void Client::SendChat(const std::string &text)
{
	d_->SendMsg(Msg("chat_send").Set("text", text));
}

void Client::Send(const Msg &m)
{
	d_->SendMsg(m);
}

int Client::AcquireSlot()
{
	std::lock_guard<std::mutex> lock(d_->m);
	for (int i = 0; i < myobs_zoom::kMaxSlots; i++) {
		Impl::Slot &s = d_->slots[i];
		if (s.info.used)
			continue;
		if (!s.block) {
			s.block = std::make_unique<MediaBlock>();
			if (!s.block->Create(MediaBlock::MappingName(session_, "in" + std::to_string(i)))) {
				s.block.reset();
				return -1;
			}
		}
		s.info = SlotInfo();
		s.info.used = true;
		s.sentUser = 0xFFFFFFFFu;
		return i;
	}
	return -1;
}

void Client::ReleaseSlot(int slot)
{
	if (slot < 0 || slot >= myobs_zoom::kMaxSlots)
		return;
	{
		std::lock_guard<std::mutex> lock(d_->m);
		d_->slots[slot].info = SlotInfo();
		d_->slots[slot].sentUser = 0xFFFFFFFFu;
		/* the block stays (a reader may still hold it); the next input of this slot reuses it */
	}
	d_->SendMsg(Msg("unsubscribe").Set("slot", slot));
}

MediaBlock *Client::Block(int slot)
{
	if (slot < 0 || slot >= myobs_zoom::kMaxSlots)
		return nullptr;
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->slots[slot].block.get();
}

void Client::SetSlotTarget(int slot, const std::string &target, AudioMode audio, int resolution)
{
	if (slot < 0 || slot >= myobs_zoom::kMaxSlots)
		return;
	{
		std::lock_guard<std::mutex> lock(d_->m);
		Impl::Slot &s = d_->slots[slot];
		if (!s.info.used)
			return;
		s.info.target = target;
		s.info.audio = audio;
		s.info.resolution = resolution <= 360 ? 360 : resolution <= 720 ? 720 : 1080;
		if (s.info.resolved != target && target != kSpeaker)
			s.info.user = 0;
	}
	d_->Resolve();
}

SlotInfo Client::Slot(int slot) const
{
	if (slot < 0 || slot >= myobs_zoom::kMaxSlots)
		return {};
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->slots[slot].info;
}

MediaBlock *Client::ReturnBlock()
{
	std::lock_guard<std::mutex> lock(d_->m);
	if (!d_->ret) {
		d_->ret = std::make_unique<MediaBlock>();
		if (!d_->ret->Create(MediaBlock::MappingName(session_, "ret")))
			d_->ret.reset();
	}
	return d_->ret.get();
}

Status Client::GetStatus() const
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->status;
}

std::vector<Participant> Client::Participants() const
{
	std::lock_guard<std::mutex> lock(d_->m);
	std::vector<Participant> v = d_->people;
	std::sort(v.begin(), v.end(), [](const Participant &a, const Participant &b) { return a.order < b.order; });
	return v;
}

std::vector<ChatLine> Client::Chat() const
{
	std::lock_guard<std::mutex> lock(d_->m);
	return std::vector<ChatLine>(d_->chat.begin(), d_->chat.end());
}

int Client::AddListener(Listener l)
{
	std::lock_guard<std::mutex> lock(d_->m);
	const int id = d_->nextListener++;
	d_->listeners[id] = std::move(l);
	return id;
}

void Client::RemoveListener(int id)
{
	std::lock_guard<std::mutex> lock(d_->m);
	d_->listeners.erase(id);
}

void Client::SetLog(std::function<void(bool, const std::string &)> log)
{
	std::lock_guard<std::mutex> lock(d_->m);
	d_->log = std::move(log);
}

} // namespace myobs::zoom
