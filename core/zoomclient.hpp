// MyOBS side of the Zoom integration: the client of «MyOBS Zoom Bridge».
//
// The Zoom Meeting SDK is proprietary, so it never goes into MyOBS (GPL-3.0): a separate program,
// the bridge (bridges/zoom, MIT, links the SDK), joins the meeting; MyOBS talks to it through the
// protocol of bridges/zoom/include/myobs_zoom_ipc.h - a named pipe for commands and events, shared
// memory for pictures and sound. This class is that client, without the engine (the inputs and the
// return feed on top of it: zoombridge.hpp), so the protocol is tested on its own.
//
//   * starts the bridge (myobs-zoom-bridge.exe, or the mock bridge without Zoom) in a job object
//     that ends with MyOBS, and starts it again when it dies (1..5 s), then restores everything:
//     authorisation, the meeting (joins again), every input's participant and the return feed;
//   * keeps the meeting state: participants, active speaker, raised hands, chat;
//   * slots: every Zoom input has a slot (shared memory "in<N>") and a target - a participant by name
//     (as vMix: the name is what survives a new meeting), "" = the first participant nobody shows yet
//     (then pinned to that name), or kSpeaker = whoever speaks; the client subscribes the bridge to
//     the participant's user id whenever the meeting changes;
//   * the return feed block "ret" (MyOBS writes, the bridge sends it into the meeting).
// Listeners run on the client's thread.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace myobs_zoom {
class MediaBlock;
class Msg;
} // namespace myobs_zoom

namespace myobs::zoom {

constexpr const char *kSpeaker = "*speaker*"; // slot target: the active speaker

enum class Link { Off, Starting, Connected, Lost };
enum class Meeting { Idle, Auth, Joining, WaitingHost, WaitingRoom, InMeeting, Ended, Failed };
enum class AudioMode { Isolated, Mixed, None };

struct Participant {
	uint32_t user = 0;
	std::string name;
	bool video = false, muted = false, talking = false, hand = false, host = false, self = false;
	int order = 0;
};

struct ChatLine {
	uint32_t user = 0;
	std::string name, text;
	long long time = 0;
};

struct Status {
	Link link = Link::Off;
	std::string backend;    // "mock" | "sdk"
	std::string sdkVersion;
	std::string linkError;  // why the bridge is not there
	int restarts = 0;       // the bridge started again after it died
	Meeting meeting = Meeting::Idle;
	std::string meetingId;
	bool host = false;
	std::string error;      // of the meeting (join failed...)
	int code = 0;
	std::string raw = "none"; // raw media permission: ok | requesting | denied | none
	std::string rawNote;
	bool authOk = false;
	std::string authError;
	uint32_t speaker = 0;
	/* return feed, as the bridge reports it */
	bool returnVideo = false, returnAudio = false;
	unsigned long long returnFrames = 0, returnChunks = 0, returnOutOfOrder = 0, returnAudioGaps = 0;
	uint32_t returnLastCode = 0;
	int returnWidth = 1280, returnHeight = 720, returnFps = 30;
};

struct JoinSettings {
	std::string meeting;  // number (digits) or an invite link
	std::string password;
	std::string name = "MyOBS";
	std::string zak, obf;
	bool host = false;
	std::string capture = "recording"; // recording | streaming
};

struct SlotInfo {
	bool used = false;
	std::string target;   // as set: name, "" (first free), kSpeaker
	std::string resolved; // the participant shown now (name), "" none
	uint32_t user = 0;
	AudioMode audio = AudioMode::Isolated;
	int resolution = 1080;
	std::string state = "waiting"; // from the bridge: ok | no_video | waiting | error
	int width = 0, height = 0;
};

struct Event {
	enum class Kind { Link, Meeting, Joined, Left, Speaker, Hand, Chat, SlotPinned, Participants } kind = Kind::Link;
	uint32_t user = 0;
	std::string name;
	bool raised = false;
	std::string text;
	int slot = -1; // SlotPinned: the slot whose «first free» target became `name`
};

class Client {
public:
	static Client &Get();
	~Client();

	/* the bridge program; mock: the mock bridge (or the real one with --mock) */
	void Configure(const std::string &bridgeExe, bool mock, const std::string &logPath = {});
	std::string BridgeExe() const;
	bool Mock() const;
	void Start(); // starts the bridge and keeps it running
	void Stop();  // leaves the meeting and ends the bridge
	bool Started() const;

	void SetCredentials(const std::string &clientId, const std::string &clientSecret);
	void Join(const JoinSettings &j);
	void Leave();
	JoinSettings LastJoin() const;
	bool WantsMeeting() const;
	/* the return feed: tell the bridge to send block "ret" as our camera / microphone */
	void SetReturn(bool video, bool audio);
	void SendChat(const std::string &text);
	void Send(const myobs_zoom::Msg &m); // anything (the mock's «mock» messages)

	/* slots: one per Zoom input; -1 when all kMaxSlots are taken */
	int AcquireSlot();
	void ReleaseSlot(int slot);
	myobs_zoom::MediaBlock *Block(int slot); // valid from AcquireSlot to ReleaseSlot
	void SetSlotTarget(int slot, const std::string &target, AudioMode audio, int resolution);
	SlotInfo Slot(int slot) const;
	myobs_zoom::MediaBlock *ReturnBlock();

	Status GetStatus() const;
	std::vector<Participant> Participants() const; // in order of joining
	std::vector<ChatLine> Chat() const;           // the last 200 lines
	std::string Session() const { return session_; }

	using Listener = std::function<void(const Event &)>;
	int AddListener(Listener l);
	void RemoveListener(int id);
	/* MyOBS's log (the bridge's «log» lines and the client's own) */
	void SetLog(std::function<void(bool warning, const std::string &)> log);

private:
	Client();
	struct Impl;
	std::unique_ptr<Impl> d_;
	std::string session_;
};

const char *MeetingName(Meeting m); // "idle", "in_meeting"...
const char *AudioModeName(AudioMode a); // "isolated" | "mixed" | "none"
AudioMode AudioModeFrom(const std::string &s);

} // namespace myobs::zoom
