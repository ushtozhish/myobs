// NDI outputs: pictures of the show sent as NDI sources on the network (engine side).
//
// Each output sends one picture with one sound bus: Program (the engine's main mix: no extra render),
// Preview (follows the input in Preview), the clean program (without overlays), the multiview, a
// screen bus or one input. Every picture other than Program is rendered in a view of its own (an
// extra video mix of the engine at the project format, NV12 BT.709 limited range, project frame rate);
// the engine downloads it from the graphics card through its ring of staging textures, so the render
// never waits for the copy. The sender is the «myobs_ndi_output» of plugins/myobs-ndi (NDI runtime of
// the computer, loaded at run time). Several outputs run at once, next to the recording and streams.
#pragma once

#include <obs.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace myobs {

enum class NdiFeed { Program, Preview, Clean, Multiview, Bus, Input };

const char *NdiFeedKey(NdiFeed f);            // "program", "preview", "clean", "multiview", "bus", "input"
NdiFeed NdiFeedFromKey(const std::string &k); // unknown: Program

struct NdiOutputConfig {
	std::string id;   // stable id (settings, commands)
	std::string name; // NDI source name («MyOBS Program»); receivers see «COMPUTER (name)»
	NdiFeed feed = NdiFeed::Program;
	int index = 0;     // Bus: screen bus from 0; Input: input from 0
	int audioBus = 0;  // mix (0 = Master, 1 = A, …); -1 = picture only
	std::string groups; // NDI groups (empty = public)
};

struct NdiOutputStatus {
	std::string id, name;
	bool running = false;
	int connections = 0;        // receivers connected
	bool tallyProgram = false;  // a receiver has it on program
	bool tallyPreview = false;  // … on preview
	double fps = 0;             // frames sent per second
	double costMs = 0, maxMs = 0; // our time per frame (copy and hand-over to NDI)
	bool ownRender = false;     // rendered in a view of its own (all feeds but Program)
	int width = 0, height = 0;
	std::string format, error;
	bool avMeasured = false;      // sound against picture (time codes), after 2 s with sound
	double avOffsetMs = 0, avDriftMs = 0, avMaxDriftMs = 0;
};

class NdiOutputs {
public:
	// the picture of a feed right now (not referenced; nullptr = black); called on the render thread
	using Resolver = std::function<obs_source_t *(NdiFeed feed, int index)>;

	NdiOutputs();
	~NdiOutputs();
	NdiOutputs(const NdiOutputs &) = delete;
	NdiOutputs &operator=(const NdiOutputs &) = delete;

	void SetResolver(Resolver r);
	static bool Available();        // the NDI output type is registered (plugin loaded)
	bool Start(const NdiOutputConfig &c); // false: see Error()
	void Stop(const std::string &id);
	void StopAll();
	bool IsOn(const std::string &id) const;
	bool AnyOn() const;
	std::vector<NdiOutputStatus> Status();
	std::string Error() const;
	std::vector<std::string> Running() const;

private:
	struct Out;
	static void Release(Out &o);
	mutable std::mutex mutex_;
	std::vector<std::unique_ptr<Out>> outs_;
	std::shared_ptr<Resolver> resolver_;
	std::string error_;
};

// The picture of a feed rendered in a view of its own (an extra video mix at the project size and rate, NV12
// BT.709 limited range): what an SRT output encodes when it sends Preview, the clean program, the multiview, a
// screen or one input. Program needs none (the engine's main mix). Release in any thread after every encoder
// of Video() let go of it (StreamTarget::hold).
class FeedView {
public:
	FeedView();
	~FeedView();
	FeedView(const FeedView &) = delete;
	FeedView &operator=(const FeedView &) = delete;

	bool Make(NdiOutputs::Resolver resolver, NdiFeed feed, int index, const std::string &name, std::string &error);
	video_t *Video() const { return video_; }

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
	video_t *video_ = nullptr;
};

} // namespace myobs
