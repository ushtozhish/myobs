#include "gputime.hpp"

#include <obs.h>
#include <graphics/graphics.h>
#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <set>

namespace myobs::gpu {

namespace {
std::atomic<bool> g_enabled{false};
bool g_rangeOpen = false;
std::mutex g_listM;
std::set<Meter::Impl *> g_list;
} // namespace

struct Meter::Impl {
	struct Slot {
		gs_timer_range_t *range = nullptr;
		gs_timer_t *timer = nullptr;
		uint64_t frame = 0;
		bool busy = false;
	};
	std::mutex m; /* name and the results (Snapshot reads them) */
	std::string name;
	double gpuMs = -1.0;
	uint64_t gpuStamp = 0;
	double renders = 0.0;
	uint64_t seenNs = 0;
	/* graphics thread only */
	Slot slots[4];
	Slot *cur = nullptr;
	uint64_t measuredFrame = 0, countFrame = 0;
	int countThis = 0;

	void Collect(uint64_t frame)
	{
		for (Slot &s : slots) {
			if (!s.busy || frame < s.frame + 3)
				continue;
			s.busy = false;
			bool disjoint = true;
			uint64_t freq = 0, ticks = 0;
			if (gs_timer_range_get_data(s.range, &disjoint, &freq) && !disjoint && freq && gs_timer_get_data(s.timer, &ticks)) {
				const double ms = (double)ticks * 1000.0 / (double)freq;
				std::lock_guard<std::mutex> lock(m);
				gpuMs = gpuMs < 0.0 ? ms : gpuMs * 0.8 + ms * 0.2;
				gpuStamp = os_gettime_ns();
			}
		}
	}
};

void SetEnabled(bool on) { g_enabled = on; }
bool Enabled() { return g_enabled.load(); }
bool &RangeOpen() { return g_rangeOpen; }

Meter::Meter(std::string name) : d_(new Impl())
{
	d_->name = std::move(name);
	std::lock_guard<std::mutex> lock(g_listM);
	g_list.insert(d_);
}

Meter::~Meter()
{
	{
		std::lock_guard<std::mutex> lock(g_listM);
		g_list.erase(d_);
	}
	bool any = false;
	for (const Impl::Slot &s : d_->slots)
		any = any || s.range || s.timer;
	/* at the program's end (a static owner destroyed after libobs shut down): no graphics left to free them in */
	if (any && obs_initialized()) {
		obs_enter_graphics();
		for (Impl::Slot &s : d_->slots) {
			if (s.timer)
				gs_timer_destroy(s.timer);
			if (s.range)
				gs_timer_range_destroy(s.range);
		}
		obs_leave_graphics();
	}
	if (d_->cur) /* destroyed inside its own render (never expected) */
		g_rangeOpen = false;
	delete d_;
}

void Meter::SetName(const std::string &name)
{
	std::lock_guard<std::mutex> lock(d_->m);
	d_->name = name;
}

void Meter::Begin()
{
	Impl &d = *d_;
	const uint64_t frame = obs_get_video_frame_time();
	if (frame != d.countFrame) {
		if (d.countFrame) {
			std::lock_guard<std::mutex> lock(d.m);
			d.renders = d.renders <= 0.0 ? d.countThis : d.renders * 0.9 + d.countThis * 0.1;
		}
		d.countFrame = frame;
		d.countThis = 0;
	}
	d.countThis++;
	{
		std::lock_guard<std::mutex> lock(d.m);
		d.seenNs = os_gettime_ns();
	}
	d.Collect(frame);
	if (d.cur || !g_enabled.load() || g_rangeOpen || frame == d.measuredFrame)
		return;
	for (Impl::Slot &s : d.slots) {
		if (s.busy)
			continue;
		if (!s.range)
			s.range = gs_timer_range_create();
		if (!s.timer)
			s.timer = gs_timer_create();
		if (!s.range || !s.timer)
			return;
		d.cur = &s;
		d.measuredFrame = frame;
		g_rangeOpen = true;
		gs_timer_range_begin(s.range);
		gs_timer_begin(s.timer);
		return;
	}
}

void Meter::End()
{
	Impl &d = *d_;
	if (!d.cur)
		return;
	gs_timer_end(d.cur->timer);
	gs_timer_range_end(d.cur->range);
	d.cur->busy = true;
	d.cur->frame = d.measuredFrame;
	d.cur = nullptr;
	g_rangeOpen = false;
}

std::vector<Cost> Snapshot()
{
	std::map<std::string, Cost> by;
	const uint64_t now = os_gettime_ns();
	{
		std::lock_guard<std::mutex> lock(g_listM);
		for (Meter::Impl *d : g_list) {
			std::lock_guard<std::mutex> l(d->m);
			if (!d->seenNs || now - d->seenNs > 3000000000ULL)
				continue; /* not drawn lately */
			Cost &c = by[d->name];
			c.name = d->name;
			const bool fresh = d->gpuStamp && now - d->gpuStamp < 5000000000ULL;
			const double renders = std::max(1.0, d->renders);
			c.renders += renders;
			if (fresh) {
				c.gpuMs = std::max(0.0, c.gpuMs) + d->gpuMs;
				c.perFrame += d->gpuMs * renders;
			}
		}
	}
	std::vector<Cost> out;
	for (auto &[k, c] : by)
		out.push_back(c);
	std::sort(out.begin(), out.end(), [](const Cost &a, const Cost &b) { return a.perFrame > b.perFrame; });
	return out;
}

} // namespace myobs::gpu
