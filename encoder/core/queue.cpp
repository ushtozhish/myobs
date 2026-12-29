#include "queue.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace myobs::enc {

namespace fs = std::filesystem;

namespace {
fs::path U8(const std::string &s)
{
	return fs::path(std::u8string(s.begin(), s.end()));
}
std::string FromU8(const fs::path &p)
{
	const std::u8string u = p.u8string();
	return std::string(u.begin(), u.end());
}
void Replace(std::string &s, const std::string &what, const std::string &with)
{
	for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + with.size()))
		s.replace(at, what.size(), with);
}
} // namespace

std::string OutputPath(const std::string &input, const OutputRule &rule, int64_t inFrame, int64_t outFrame)
{
	const fs::path src = U8(input);
	fs::path dir = rule.folder == Folder::Own && !rule.ownFolder.empty() ? U8(rule.ownFolder) : src.parent_path();
	std::string name = rule.pattern.empty() ? std::string("{name}_work") : rule.pattern;
	Replace(name, "{name}", FromU8(src.stem()));
	Replace(name, "{preset}", rule.presetTag);
	Replace(name, "{in}", std::to_string(inFrame));
	Replace(name, "{out}", outFrame < 0 ? std::string("end") : std::to_string(outFrame));
	for (char &c : name) /* no folders or forbidden characters from the pattern */
		if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
			c = '_';
	const std::string ext = "." + (rule.ext.empty() ? std::string("mp4") : rule.ext);
	fs::path out = dir / U8(name + ext);
	/* never over the source: compared as one path (C:/clips/a.mov is C:\\clips\\a.mov, and Windows ignores the
	 * letter case) - camera files are .mov / .mp4, so the pattern {name} next to them would write over them */
	auto same = [](const fs::path &a, const fs::path &b) {
		std::string x = FromU8(a.lexically_normal()), y = FromU8(b.lexically_normal());
		for (std::string *t : {&x, &y})
			for (char &c : *t)
				c = c == '\\' ? '/' : (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
		return x == y;
	};
	if (same(out, src))
		out = dir / U8(name + "_work" + ext);
	return FromU8(out);
}

Queue::Queue()
{
	thread_ = std::thread([this]() { Worker(); });
}

Queue::~Queue()
{
	quit_ = true;
	cancel_ = true;
	cv_.notify_all();
	if (thread_.joinable())
		thread_.join();
}

int Queue::Add(const std::string &input, int64_t inFrame, int64_t outFrame, const std::string &tag)
{
	Item it;
	it.input = input;
	it.inFrame = std::max<int64_t>(0, inFrame);
	it.outFrame = outFrame;
	it.tag = tag;
	it.info = Probe(input);
	if (!it.info.ok) {
		it.state = State::Failed;
		it.error = it.info.error;
	}
	std::lock_guard<std::mutex> lock(m_);
	it.id = nextId_++;
	items_.push_back(it);
	cv_.notify_all();
	return it.id;
}

bool Queue::Remove(int id)
{
	std::lock_guard<std::mutex> lock(m_);
	for (auto i = items_.begin(); i != items_.end(); ++i)
		if (i->id == id) {
			if (i->state == State::Running)
				return false;
			items_.erase(i);
			return true;
		}
	return false;
}

bool Queue::SetRange(int id, int64_t inFrame, int64_t outFrame)
{
	std::lock_guard<std::mutex> lock(m_);
	for (Item &i : items_)
		if (i.id == id && i.state != State::Running) {
			i.inFrame = std::max<int64_t>(0, inFrame);
			i.outFrame = outFrame;
			return true;
		}
	return false;
}

void Queue::Move(int id, int delta)
{
	std::lock_guard<std::mutex> lock(m_);
	for (size_t i = 0; i < items_.size(); i++)
		if (items_[i].id == id) {
			const long j = std::clamp<long>((long)i + delta, 0, (long)items_.size() - 1);
			std::swap(items_[i], items_[(size_t)j]);
			return;
		}
}

bool Queue::MoveTo(int id, int index)
{
	std::lock_guard<std::mutex> lock(m_);
	const auto it = std::find_if(items_.begin(), items_.end(), [id](const Item &i) { return i.id == id; });
	if (it == items_.end())
		return false;
	const long from = (long)std::distance(items_.begin(), it);
	const long to = std::clamp<long>(index, 0, (long)items_.size() - 1);
	if (to == from)
		return false;
	const Item moved = *it;
	items_.erase(it);
	items_.insert(items_.begin() + to, moved);
	return true;
}

void Queue::SetSettings(const Settings &s)
{
	std::lock_guard<std::mutex> lock(m_);
	settings_ = s;
}

Settings Queue::CurrentSettings() const
{
	std::lock_guard<std::mutex> lock(m_);
	return settings_;
}

void Queue::SetRule(const OutputRule &r)
{
	std::lock_guard<std::mutex> lock(m_);
	rule_ = r;
}

void Queue::SetLowPriority(bool on)
{
	std::lock_guard<std::mutex> lock(m_);
	lowPriority_ = on;
}

void Queue::Start()
{
	stopAll_ = false;
	running_ = true;
	cv_.notify_all();
}

void Queue::Stop()
{
	std::lock_guard<std::mutex> lock(m_);
	running_ = false;
	stopAll_ = true;
	if (current_)
		cancel_ = true;
}

void Queue::CancelItem(int id)
{
	std::lock_guard<std::mutex> lock(m_);
	for (Item &i : items_)
		if (i.id == id) {
			if (i.state == State::Running)
				cancel_ = true;
			else if (i.state == State::Waiting)
				i.state = State::Cancelled;
		}
}

void Queue::Retry(int id)
{
	std::lock_guard<std::mutex> lock(m_);
	for (Item &i : items_)
		if (i.id == id && i.state != State::Running && i.info.ok) {
			i.state = State::Waiting;
			i.error.clear();
			i.progress = Progress();
		}
	cv_.notify_all();
}

bool Queue::Busy() const
{
	std::lock_guard<std::mutex> lock(m_);
	return current_ != 0;
}

bool Queue::WaitIdle(int ms)
{
	const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	for (;;) {
		{
			std::lock_guard<std::mutex> lock(m_);
			const bool waiting = running_ && std::any_of(items_.begin(), items_.end(), [](const Item &i) { return i.state == State::Waiting; });
			if (!current_ && !waiting)
				return true;
		}
		if (std::chrono::steady_clock::now() > until)
			return false;
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
}

std::vector<Item> Queue::Snapshot() const
{
	std::lock_guard<std::mutex> lock(m_);
	return items_;
}

Item Queue::Get(int id, bool *found) const
{
	std::lock_guard<std::mutex> lock(m_);
	for (const Item &i : items_)
		if (i.id == id) {
			if (found)
				*found = true;
			return i;
		}
	if (found)
		*found = false;
	return Item();
}

double Queue::SecondsLeft() const
{
	const double fps = speed_.load();
	if (fps <= 0.0)
		return -1.0;
	std::lock_guard<std::mutex> lock(m_);
	double frames = 0.0;
	for (const Item &i : items_) {
		if (i.state == State::Running) {
			frames += (double)std::max<int64_t>(0, i.progress.total - i.progress.frames);
		} else if (i.state == State::Waiting) {
			int num = 25, den = 1;
			OutputRate(i.info, settings_, num, den);
			const double rate = i.info.Fps() > 0 ? i.info.Fps() : 25.0;
			const double end = i.outFrame >= 0 ? (i.outFrame + 1) / rate : i.info.duration;
			frames += std::max(0.0, end - i.inFrame / rate) * num / den;
		}
	}
	return frames / fps;
}

void Queue::Worker()
{
	for (;;) {
		Item job;
		Settings s;
		{
			std::unique_lock<std::mutex> lock(m_);
			cv_.wait_for(lock, std::chrono::milliseconds(200), [this]() {
				return quit_.load() || (running_ && std::any_of(items_.begin(), items_.end(), [](const Item &i) { return i.state == State::Waiting; }));
			});
			if (quit_)
				return;
			if (!running_)
				continue;
			auto it = std::find_if(items_.begin(), items_.end(), [](const Item &i) { return i.state == State::Waiting; });
			if (it == items_.end()) {
				running_ = false; /* the queue is through */
				continue;
			}
			{ /* a source with alpha becomes ProRes 4444: a .mov whatever the sound chose */
				OutputRule rule = rule_;
				if (settings_.keepAlpha && it->info.alpha)
					rule.ext = "mov";
				it->output = OutputPath(it->input, rule, it->inFrame, it->outFrame);
			}
			std::error_code ec;
			if (rule_.existing == Existing::Skip && fs::exists(U8(it->output), ec)) {
				it->state = State::Skipped;
				job = *it;
				lock.unlock();
				if (onFinished)
					onFinished(job);
				continue;
			}
			it->state = State::Running;
			it->progress = Progress();
			it->error.clear();
			current_ = it->id;
			cancel_ = false;
			job = *it;
			s = settings_;
			s.lowPriority = s.lowPriority || lowPriority_;
		}
#ifdef _WIN32
		SetThreadPriority(GetCurrentThread(), s.lowPriority ? THREAD_PRIORITY_IDLE : THREAD_PRIORITY_BELOW_NORMAL);
#endif
		Job j;
		j.input = job.input;
		j.output = job.output;
		j.inFrame = job.inFrame;
		j.outFrame = job.outFrame;
		const int id = job.id;
		const Result r = Transcode(j, s, &cancel_, [this, id](const Progress &p) {
			if (p.fps > 0)
				speed_ = p.fps;
			std::lock_guard<std::mutex> lock(m_);
			for (Item &i : items_)
				if (i.id == id)
					i.progress = p;
		});
		Item done;
		{
			std::lock_guard<std::mutex> lock(m_);
			current_ = 0;
			for (Item &i : items_)
				if (i.id == id) {
					i.result = r;
					if (r.ok) {
						i.state = State::Done;
						i.progress.fraction = 1.0;
						i.progress.frames = i.progress.total = r.frames;
					} else if (r.cancelled) {
						/* «Stop»: back to waiting; «Cancel file»: out of the work */
						i.state = stopAll_ ? State::Waiting : State::Cancelled;
						i.progress = Progress();
					} else {
						i.state = State::Failed;
						i.error = r.error;
					}
					done = i;
				}
			cancel_ = false;
		}
		if (onFinished && done.id && done.state != State::Waiting)
			onFinished(done);
	}
}

} // namespace myobs::enc
