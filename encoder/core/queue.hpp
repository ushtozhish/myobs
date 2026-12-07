// MyOBS Encoder: the queue - files encoded one after another on a worker thread.
//
// Settings and the output rule are taken when a file starts (a change applies to the files still
// waiting). «Stop» ends the running file (it goes back to waiting, its unfinished file is deleted)
// and starts nothing more; «Cancel file» takes one file out of the work (the queue goes on).
// No Qt: the window polls Snapshot() and the tests drive it directly.
#pragma once

#include "transcode.hpp"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace myobs::enc {

enum class State { Waiting, Running, Done, Failed, Cancelled, Skipped };

enum class Folder { NextToSource = 0, Own = 1 };
enum class Existing { Overwrite = 0, Skip = 1 };

struct OutputRule {
	Folder folder = Folder::NextToSource;
	std::string ownFolder;
	std::string pattern = "{name}_work"; // {name} = the source's name without extension, {preset}, {in}, {out}
	Existing existing = Existing::Overwrite;
	std::string presetTag = "1080p50";
	std::string ext = "mp4"; // OutputExtension(sound): AAC - mp4, PCM - mov
};

/* the output file of a source under a rule (.mp4 with AAC, .mov with PCM - rule.ext); never the source itself */
std::string OutputPath(const std::string &input, const OutputRule &rule, int64_t inFrame, int64_t outFrame);

struct Item {
	int id = 0;
	std::string input;
	int64_t inFrame = 0, outFrame = -1;
	MediaInfo info;          // probed when added
	State state = State::Waiting;
	Progress progress;
	std::string output;      // set when it starts
	std::string error;
	Result result;
	std::string tag;         // opaque for the caller (MyOBS: which clip asked)
};

class Queue {
public:
	Queue();
	~Queue();
	Queue(const Queue &) = delete;
	Queue &operator=(const Queue &) = delete;

	int Add(const std::string &input, int64_t inFrame = 0, int64_t outFrame = -1, const std::string &tag = {});
	bool Remove(int id);                       // not while it runs
	bool SetRange(int id, int64_t inFrame, int64_t outFrame); // waiting / finished items only
	void Move(int id, int delta);
	/* the file put at position `index` of the queue (rows dragged in the window; what runs next changes,
	 * the file being encoded goes on to its end). false: no such file, or it is there already */
	bool MoveTo(int id, int index);
	void SetSettings(const Settings &s);
	Settings CurrentSettings() const;
	void SetRule(const OutputRule &r);
	void SetLowPriority(bool on);

	void Start();             // works through the waiting files
	void Stop();              // ends the running file (back to waiting), starts nothing more
	void CancelItem(int id);  // running: ends it; waiting: taken out
	void Retry(int id);       // failed / cancelled / done: waiting again
	bool Running() const { return running_.load(); }
	bool Busy() const;        // a file is being encoded now
	bool WaitIdle(int ms);    // tests: until nothing runs (false: timed out)

	std::vector<Item> Snapshot() const;
	Item Get(int id, bool *found = nullptr) const;
	double Speed() const { return speed_.load(); } // frames per second of the last running file
	/* seconds the waiting and running files still need (-1: not known yet) */
	double SecondsLeft() const;

	/* the worker thread calls it after each file (Done / Failed / Cancelled / Skipped) */
	std::function<void(const Item &)> onFinished;

private:
	void Worker();
	mutable std::mutex m_;
	std::condition_variable cv_;
	std::vector<Item> items_;
	Settings settings_;
	OutputRule rule_;
	int nextId_ = 1;
	int current_ = 0;
	std::atomic<bool> running_{false};
	std::atomic<bool> cancel_{false};
	std::atomic<bool> stopAll_{false};
	std::atomic<bool> quit_{false};
	std::atomic<double> speed_{0.0};
	bool lowPriority_ = false;
	std::thread thread_;
};

} // namespace myobs::enc
