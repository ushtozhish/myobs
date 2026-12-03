// Which monitor shows which screen bus (ScreenBuses, «Экраны» S1..Sn) - pure logic, no Qt, no engine,
// shared by app/screens.hpp and the tests (tests/screenmap-unit.hpp).
//
// Numbering: a monitor is numbered as Windows numbers it - N of its device name «\\.\DISPLAYN» (what
// «Identify» in the Windows display settings shows in most setups), NOT its place in Qt's screen list (Qt puts
// the primary first and the rest in enumeration order). A monitor without such a name keeps the first free
// number it got. The number of a monitor never changes while it is connected or when others come and go.
//
// Screen bus n (from 0) goes to monitor n + 1 by default; an explicit choice («S1 → monitor 2») moves it to any
// monitor. One monitor shows at most one bus: an explicit choice takes the monitor from its default bus (that
// bus then runs without a monitor: strip, multiview). A monitor showing a bus always shows ITS bus: an old or
// conflicting binding (an older project «monitor 2 → S1») is corrected to the monitor's own bus when loaded.
// A bus whose monitor is gone runs without one - it never moves to another monitor; it comes back with it.
// The monitor of the MyOBS main window shows a bus only when the operator says so (asked once or the menu).
#pragma once

#include <algorithm>
#include <cctype>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace myobs::screenmap {

struct Monitor {
	std::string id;    // device name: \\.\DISPLAY2 on Windows
	std::string model; // shown to the operator («DELL U2720Q»), may be empty
	int width = 0;     // physical pixels
	int height = 0;
	bool mainWindow = false; // the MyOBS main window is on this monitor
	int number = 0;          // set by Routing (from 1)
};

/* N of «\\.\DISPLAYN» (any case), 0 = the name has no such number */
inline int WindowsNumber(const std::string &id)
{
	std::string up;
	for (char c : id)
		up += (char)std::toupper((unsigned char)c);
	const size_t p = up.rfind("DISPLAY");
	if (p == std::string::npos)
		return 0;
	int n = 0;
	size_t i = p + 7;
	if (i >= up.size())
		return 0;
	for (; i < up.size(); i++) {
		if (!std::isdigit((unsigned char)up[i]))
			return 0;
		n = n * 10 + (up[i] - '0');
		if (n > 999)
			return 0;
	}
	return n;
}

enum class MainPolicy { Ask = 0, Show = 1, Never = 2 }; // a bus on the monitor of the MyOBS window

struct SendPlan {
	enum class What {
		Show,         // the monitor switches to the bus
		Already,      // it shows the bus already
		AskMain,      // the monitor of the MyOBS window, not decided yet: ask the operator (or a note)
		MainNever,    // the monitor of the MyOBS window, the operator said no: the bus runs, a note
		NoMonitor,    // no monitor with that number: the bus runs (strip, multiview)
		Disconnected, // its monitor (chosen explicitly) is not connected now
		Taken,        // its default monitor shows another bus chosen explicitly
		Unassigned,   // the operator chose «no monitor» for the bus
	};
	What what = What::NoMonitor;
	std::string monitor; // the monitor it goes to (empty when none)
	int number = 0;      // that monitor's number (or the default one wanted)
	int takenBy = -1;    // Taken: the bus that has the monitor
};

class Routing {
public:
	static constexpr const char *kNone = "-"; // explicit «no monitor»

	explicit Routing(int buses = 8) : buses_(std::max(1, buses)) {}
	int Buses() const { return buses_; }

	/* the connected monitors, in any order (Qt's); live changes keep every number and binding */
	void SetMonitors(std::vector<Monitor> list)
	{
		for (Monitor &m : list) {
			const int w = WindowsNumber(m.id);
			if (w > 0)
				m.number = w;
		}
		for (Monitor &m : list) { /* no Windows number: the one it had, or the first free one */
			if (m.number > 0)
				continue;
			auto it = sticky_.find(m.id);
			if (it != sticky_.end() && !NumberUsed(list, it->second)) {
				m.number = it->second;
				continue;
			}
			int n = 1;
			while (NumberUsed(list, n) || StickyHolds(n, m.id))
				n++;
			m.number = n;
			sticky_[m.id] = n;
		}
		std::stable_sort(list.begin(), list.end(), [](const Monitor &a, const Monitor &b) { return a.number < b.number; });
		monitors_ = std::move(list);
		Normalize();
	}
	const std::vector<Monitor> &Monitors() const { return monitors_; }
	const Monitor *Find(const std::string &id) const
	{
		for (const Monitor &m : monitors_)
			if (m.id == id)
				return &m;
		return nullptr;
	}
	const Monitor *ByNumber(int number) const
	{
		for (const Monitor &m : monitors_)
			if (m.number == number)
				return &m;
		return nullptr;
	}
	int MaxNumber() const { return monitors_.empty() ? 0 : monitors_.back().number; }

	/* explicit monitor of bus n: a monitor id, kNone, or "" = by default (monitor n + 1) */
	void SetTarget(int bus, const std::string &id)
	{
		if (bus < 0 || bus >= buses_)
			return;
		if (id.empty() || (id != kNone && DefaultId(bus) == id)) {
			target_.erase(bus);
			if (!id.empty()) /* the monitor back to its own bus: another bus's claim on it goes */
				for (auto it = target_.begin(); it != target_.end();)
					it = it->second == id ? target_.erase(it) : std::next(it);
		} else {
			if (id != kNone)
				for (auto it = target_.begin(); it != target_.end();)
					it = it->first != bus && it->second == id ? target_.erase(it) : std::next(it);
			target_[bus] = id;
		}
		Normalize();
	}
	std::string Target(int bus) const
	{
		auto it = target_.find(bus);
		return it == target_.end() ? std::string() : it->second;
	}
	bool Explicit(int bus) const { return target_.count(bus) != 0; }

	/* the connected monitor bus n goes to; "" = none now */
	std::string MonitorOf(int bus) const
	{
		if (bus < 0 || bus >= buses_)
			return {};
		auto it = target_.find(bus);
		if (it != target_.end())
			return it->second != kNone && Find(it->second) ? it->second : std::string();
		const std::string def = DefaultId(bus);
		return def.empty() || ClaimedByOther(def, bus) >= 0 ? std::string() : def;
	}
	/* the bus monitor `id` is for (-1: none) */
	int BusOf(const std::string &id) const
	{
		for (int b = 0; b < buses_; b++)
			if (!id.empty() && MonitorOf(b) == id)
				return b;
		return -1;
	}

	/* what a monitor shows: its bus or not (-1). A bus that is not the monitor's own becomes the monitor's
	 * own bus (or nothing); returns what is kept. The record stays while the monitor is away. */
	int SetShown(const std::string &id, int bus)
	{
		if (bus < 0) {
			shown_.erase(id);
			return -1;
		}
		const int own = Find(id) ? BusOf(id) : bus; /* away: kept as asked, checked when it comes back */
		if (own < 0) {
			shown_.erase(id);
			return -1;
		}
		shown_[id] = own;
		return own;
	}
	int Shown(const std::string &id) const
	{
		auto it = shown_.find(id);
		return it == shown_.end() ? -1 : it->second;
	}
	const std::map<std::string, int> &AllShown() const { return shown_; }
	/* bus n is on its monitor now */
	bool Shows(int bus) const
	{
		const std::string id = MonitorOf(bus);
		return !id.empty() && Shown(id) == bus;
	}

	void SetPolicy(const std::string &id, MainPolicy p)
	{
		if (p == MainPolicy::Ask)
			policy_.erase(id);
		else
			policy_[id] = p;
	}
	MainPolicy Policy(const std::string &id) const
	{
		auto it = policy_.find(id);
		return it == policy_.end() ? MainPolicy::Ask : it->second;
	}

	/* «send to screen n»: where it goes (nothing changes) */
	SendPlan Plan(int bus) const
	{
		SendPlan p;
		if (bus < 0 || bus >= buses_)
			return p;
		p.number = bus + 1;
		auto it = target_.find(bus);
		if (it != target_.end() && it->second == kNone) {
			p.what = SendPlan::What::Unassigned;
			return p;
		}
		p.monitor = MonitorOf(bus);
		if (p.monitor.empty()) {
			if (it != target_.end()) {
				p.what = SendPlan::What::Disconnected;
				p.number = 0;
			} else if (const Monitor *d = ByNumber(bus + 1)) {
				p.what = SendPlan::What::Taken;
				p.takenBy = ClaimedByOther(d->id, bus);
			} else
				p.what = SendPlan::What::NoMonitor;
			return p;
		}
		const Monitor *m = Find(p.monitor);
		p.number = m ? m->number : 0;
		if (Shown(p.monitor) == bus)
			p.what = SendPlan::What::Already;
		else if (m && m->mainWindow)
			p.what = Policy(p.monitor) == MainPolicy::Show	  ? SendPlan::What::Show
				 : Policy(p.monitor) == MainPolicy::Never ? SendPlan::What::MainNever
									  : SendPlan::What::AskMain;
		else
			p.what = SendPlan::What::Show;
		return p;
	}
	/* «send to screen n» with what follows for the monitors: returns the plan; Show -> the monitor shows it */
	SendPlan Send(int bus)
	{
		SendPlan p = Plan(bus);
		if (p.what == SendPlan::What::Show)
			shown_[p.monitor] = bus;
		return p;
	}

private:
	std::string DefaultId(int bus) const
	{
		const Monitor *m = ByNumber(bus + 1);
		return m ? m->id : std::string();
	}
	/* another bus chose monitor `id` explicitly (-1: none) */
	int ClaimedByOther(const std::string &id, int bus) const
	{
		for (const auto &[b, t] : target_)
			if (b != bus && t == id)
				return b;
		return -1;
	}
	static bool NumberUsed(const std::vector<Monitor> &list, int n)
	{
		for (const Monitor &m : list)
			if (m.number == n)
				return true;
		return false;
	}
	bool StickyHolds(int n, const std::string &except) const
	{
		for (const auto &[id, k] : sticky_)
			if (k == n && id != except)
				return true;
		return false;
	}
	/* every connected monitor that shows a bus shows its own one */
	void Normalize()
	{
		for (auto it = shown_.begin(); it != shown_.end();) {
			if (!Find(it->first)) { /* away: kept for its return */
				++it;
				continue;
			}
			const int own = BusOf(it->first);
			if (own < 0)
				it = shown_.erase(it);
			else {
				it->second = own;
				++it;
			}
		}
	}

	int buses_;
	std::vector<Monitor> monitors_;
	std::map<std::string, int> sticky_;      // numbers of monitors without a Windows number
	std::map<int, std::string> target_;      // bus -> explicit monitor id (or kNone)
	std::map<std::string, int> shown_;       // monitor id -> the bus it shows
	std::map<std::string, MainPolicy> policy_; // monitor id -> a bus over the MyOBS window
};

} // namespace myobs::screenmap
