/* Which monitor shows which screen bus (core/screenmap.hpp), with a made-up list of monitors: three of
 * them, the MyOBS window on monitor 1, Qt's order not Windows' order. Included by control-test.cpp inside
 * its anonymous namespace (uses Check). */
#include "screenmap.hpp" /* (included at the top of control-test.cpp, outside its anonymous namespace) */

void TestScreenMap()
{
	using namespace myobs::screenmap;
	using What = SendPlan::What;
	auto monitors = []() { /* Qt's order: 3, 1, 2 (Windows: 1 = main, the MyOBS window is there) */
		return std::vector<Monitor>{{"\\\\.\\DISPLAY3", "LED", 1920, 1080, false},
					    {"\\\\.\\DISPLAY1", "DELL U2720Q", 3840, 2160, true},
					    {"\\\\.\\DISPLAY2", "LG", 1920, 1080, false}};
	};
	const std::string m1 = "\\\\.\\DISPLAY1", m2 = "\\\\.\\DISPLAY2", m3 = "\\\\.\\DISPLAY3";
	auto showing = [](const Routing &r, int bus) { /* monitors that show bus `bus` */
		std::vector<std::string> ids;
		for (const auto &[id, b] : r.AllShown())
			if (b == bus && r.Find(id))
				ids.push_back(id);
		return ids;
	};

	Check(WindowsNumber("\\\\.\\DISPLAY12") == 12 && WindowsNumber("\\\\.\\display2") == 2 && WindowsNumber("HDMI-1") == 0 &&
		      WindowsNumber("\\\\.\\DISPLAY") == 0 && WindowsNumber("\\\\.\\DISPLAY2x") == 0,
	      "screen map: the Windows number of a monitor from its device name");
	{
		Routing r(8);
		r.SetMonitors(monitors());
		Check(r.Monitors().size() == 3 && r.Monitors()[0].id == m1 && r.Monitors()[1].id == m2 && r.Monitors()[2].id == m3,
		      "screen map: monitors numbered as in Windows (DISPLAY1, 2, 3), not in Qt's order (3, 1, 2)");
		Check(r.MonitorOf(0) == m1 && r.MonitorOf(1) == m2 && r.MonitorOf(2) == m3 && r.MonitorOf(3).empty(),
		      "screen map: S1 -> monitor 1, S2 -> monitor 2, S3 -> monitor 3, S4 -> none");

		const SendPlan s2 = r.Send(1);
		Check(s2.what == What::Show && s2.monitor == m2 && showing(r, 1) == std::vector<std::string>{m2} && r.Shown(m1) < 0 && r.Shown(m3) < 0,
		      "screen map: send 2 -> only monitor 2 shows S2");
		const SendPlan s1 = r.Send(0);
		Check(s1.what == What::AskMain && s1.monitor == m1 && s1.number == 1, "screen map: send 1 -> monitor 1 is the MyOBS window's: the operator is asked");
		Check(showing(r, 0).empty() && r.Shown(m2) == 1, "screen map: send 1 (not decided) puts S1 on no monitor, monitor 2 keeps S2");
		r.SetPolicy(m1, MainPolicy::Never);
		Check(r.Send(0).what == What::MainNever && showing(r, 0).empty(), "screen map: «no» for the MyOBS monitor: S1 runs, shown nowhere");
		r.SetPolicy(m1, MainPolicy::Show);
		const SendPlan s1b = r.Send(0);
		Check(s1b.what == What::Show && showing(r, 0) == std::vector<std::string>{m1} && r.Shown(m2) == 1,
		      "screen map: «show over the window» -> send 1 shows S1 on monitor 1 only");
		Check(r.Send(0).what == What::Already, "screen map: a second send 1 -> already there");
		Check(r.Shows(0) && r.Shows(1) && !r.Shows(2), "screen map: S1 and S2 on their monitors, S3 not sent");
	}
	{ /* an older project: monitor 2 kept «bus 1» (S1) */
		Routing r(8);
		r.SetMonitors(monitors());
		const int kept = r.SetShown(m2, 0);
		Check(kept == 1 && r.Shown(m2) == 1, "screen map: old binding «monitor 2 -> S1» loads as monitor 2 -> S2");
		const SendPlan s1 = r.Send(0);
		Check(s1.monitor == m1 && showing(r, 0).empty(), "screen map: after that old project send 1 never reaches monitor 2");
		Check(r.SetShown(m3, 5) == 2 && r.Shown(m3) == 2, "screen map: a monitor never shows another monitor's bus");
		int perBus[8] = {};
		for (const auto &[id, b] : r.AllShown())
			perBus[b]++;
		Check(*std::max_element(perBus, perBus + 8) <= 1, "screen map: no two monitors on one bus");
	}
	{ /* explicit: S1 -> monitor 2 (shown in the strip as «S1 → monitor 2») */
		Routing r(8);
		r.SetMonitors(monitors());
		r.SetShown(m2, 1);
		r.SetTarget(0, m2);
		Check(r.Explicit(0) && r.MonitorOf(0) == m2 && r.MonitorOf(1).empty() && r.Plan(1).what == What::Taken && r.Plan(1).takenBy == 0,
		      "screen map: S1 -> monitor 2 chosen: monitor 2 is S1's, S2 has no monitor (taken by S1)");
		Check(r.Shown(m2) == 0, "screen map: monitor 2 in screen mode switches to S1 (its bus now), never two buses");
		r.SetTarget(1, m2);
		Check(r.MonitorOf(1) == m2 && !r.Explicit(1) && !r.Explicit(0) && r.MonitorOf(0) == m1,
		      "screen map: S2 back to monitor 2 -> S1 back to its own monitor 1");
		r.SetTarget(2, Routing::kNone);
		Check(r.MonitorOf(2).empty() && r.Plan(2).what == What::Unassigned, "screen map: S3 «no monitor»");
	}
	{ /* live: monitor 2 unplugged, then back */
		Routing r(8);
		r.SetMonitors(monitors());
		r.Send(1);
		r.Send(2);
		auto two = monitors();
		two.erase(two.begin() + 2); /* DISPLAY2 gone */
		r.SetMonitors(two);
		Check(r.MonitorOf(1).empty() && r.Plan(1).what == What::NoMonitor && showing(r, 1).empty(),
		      "screen map: monitor 2 unplugged -> S2 is shown on no other monitor");
		Check(r.MonitorOf(2) == m3 && r.Shown(m3) == 2 && r.Shown(m1) < 0, "screen map: monitor 3 keeps S3, monitor 1 gets nothing");
		r.Send(1);
		Check(showing(r, 1).empty() && r.Shown(m1) < 0 && r.Shown(m3) == 2, "screen map: send 2 while monitor 2 is away changes no monitor");
		r.SetMonitors(monitors());
		Check(r.Shows(1) && r.Shown(m2) == 1, "screen map: monitor 2 back -> S2 on it again");
		/* the MyOBS window moves to monitor 3 and the primary changes: numbers stay */
		auto moved = monitors();
		for (Monitor &m : moved)
			m.mainWindow = m.id == m3;
		std::rotate(moved.begin(), moved.begin() + 1, moved.end());
		r.SetMonitors(moved);
		Check(r.MonitorOf(0) == m1 && r.MonitorOf(1) == m2 && r.MonitorOf(2) == m3, "screen map: another Qt order / main window: numbers stay");
	}
	{ /* Qt's screens -> Windows monitors (app/monitors.hpp): Qt 6 names a monitor with an EDID by its FRIENDLY
	   * name, so the device name «\\.\DISPLAYn» is never in QScreen::name() on a real computer (0.11: every
	   * output stayed on the main monitor) */
		/* the operator's desk: 4K at 150 % (primary, the MyOBS window), two LED processors of one model */
		std::vector<NativeMonitor> native = {
			{"\\\\.\\DISPLAY1", "DELL U2720Q", "NVIDIA GeForce RTX 2080 SUPER", 0x1001, 0, 0, 3840, 2160, 144, true},
			{"\\\\.\\DISPLAY2", "NovaStar", "NVIDIA GeForce RTX 2080 SUPER", 0x1002, 3840, 0, 1920, 1080, 96, false},
			{"\\\\.\\DISPLAY3", "NovaStar", "NVIDIA GeForce RTX 2080 SUPER", 0x1003, 5760, 0, 1920, 1080, 96, false}};
		/* friendly names, no handle (older Qt), the second LED listed before the first, a scale of 1.5 rounded */
		std::vector<ScreenRef> qt = {{"DELL U2720Q", 0, 0, 0, 3840, 2160},
					     {"NovaStar (2)", 0, 9999, 9999, 0, 0},
					     {"NovaStar (1)", 0, 9999, 9999, 0, 0}};
		auto m = MatchScreens(qt, native);
		Check(m[0].native == 0 && m[1].native == 2 && m[2].native == 1 && m[1].by == MatchedBy::FriendlyName &&
			      m[2].by == MatchedBy::FriendlyName,
		      "screen map: Qt name = friendly name («NovaStar (2)») -> the 2nd monitor of that name (\\\\.\\DISPLAY3)");
		Check(m[0].by == MatchedBy::Geometry, "screen map: a Qt screen at the monitor's place and size -> that monitor");
		/* the friendly names with the rectangles Qt really has: origin physical, size scaled back */
		qt = {{"NovaStar (1)", 0, 3840, 0, 1920, 1080}, {"NovaStar (2)", 0, 5760, 0, 1919, 1081}, {"DELL U2720Q", 0, 0, 0, 3841, 2160}};
		m = MatchScreens(qt, native);
		Check(m[0].native == 1 && m[1].native == 2 && m[2].native == 0, "screen map: friendly names + rectangles (± 2 px) -> DISPLAY2, 3, 1");
		/* the HMONITOR Qt has wins over a misleading name */
		qt = {{"NovaStar (1)", 0x1003, 0, 0, 0, 0}, {"\\\\.\\display1", 0, 0, 0, 0, 0}, {"Unknown TV", 0, 100, 100, 640, 480}};
		m = MatchScreens(qt, native);
		Check(m[0].native == 2 && m[0].by == MatchedBy::Handle && m[1].native == 0 && m[1].by == MatchedBy::DeviceName &&
			      m[2].native < 0 && m[2].by == MatchedBy::None,
		      "screen map: HMONITOR first, then the device name (any case); an unknown screen matches nothing");
		/* one monitor never goes to two screens */
		qt = {{"NovaStar", 0, 0, 0, 0, 0}, {"NovaStar", 0, 0, 0, 0, 0}};
		m = MatchScreens(qt, native);
		Check(m[0].native == 1 && m[1].native == 2, "screen map: two screens of one name -> two monitors, each once");
		int k = 0;
		Check(SplitIndex("DELL U2720Q (12)", k) == "DELL U2720Q" && k == 12 && SplitIndex("TV (A)", k) == "TV (A)" && k == 0 &&
			      SplitIndex("A|B", k) == "A" && SplitIndex("(3)", k) == "(3)",
		      "screen map: «name (k)» and clone groups «A|B» read as Qt writes them");
		/* the matched monitors numbered as Windows numbers them, whatever Qt calls them */
		Routing r(8);
		std::vector<Monitor> list;
		qt = {{"NovaStar (2)", 0, 5760, 0, 1920, 1080}, {"DELL U2720Q", 0, 0, 0, 3840, 2160}, {"NovaStar (1)", 0, 3840, 0, 1920, 1080}};
		m = MatchScreens(qt, native);
		for (size_t i = 0; i < qt.size(); i++)
			list.push_back({native[m[i].native].device, native[m[i].native].friendly, 1920, 1080, i == 1});
		r.SetMonitors(list);
		Check(r.MonitorOf(1) == m2 && r.ByNumber(3) && r.ByNumber(3)->id == m3 && r.Plan(1).what == What::Show,
		      "screen map: S2 -> \\\\.\\DISPLAY2 (the first NovaStar), not the main monitor");
	}
	{ /* names without a Windows number (other systems): a number kept while others come and go */
		Routing r(8);
		r.SetMonitors({{"HDMI-1", "", 1920, 1080, true}, {"DP-1", "", 1920, 1080, false}, {"DP-2", "", 1920, 1080, false}});
		const std::string dp2 = r.MonitorOf(2);
		r.SetMonitors({{"HDMI-1", "", 1920, 1080, true}, {"DP-2", "", 1920, 1080, false}});
		Check(dp2 == "DP-2" && r.MonitorOf(2) == "DP-2" && r.MonitorOf(1).empty(), "screen map: a monitor without a Windows number keeps its number");
	}
}
