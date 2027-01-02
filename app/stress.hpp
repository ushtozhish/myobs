/* Crash test (stress mode): `myobs.exe --stress short|2h|12h [--minutes N]`.
 *
 * Runs on a COPY of the project (the current one or a .myobs given on the command line), so the show's own
 * project is never changed; the user's settings (devices, NDI / SRT / recording) are used as they are.
 * Adds 6 marker inputs (core/marker.hpp, ids 1..6) with colour grades, a layer and a title, then for the
 * whole time does what a show does, all at once:
 *   - inputs to air by commands (CUT / FADE / MERGE, random lengths), the show's own inputs too (cameras,
 *     capture cards: AVerMedia, Cam Link - they go to air and to screens, only the markers are checked);
 *   - screens 1 and 2: their own content, switched with FADE (screen/send), sometimes to black;
 *   - sound: volumes, automix, mutes; colour: grade bypass on / off; layer on / off; the title overlay;
 *   - OSC: 50 messages / s for 10 s every minute to the program's own OSC port, bursts of 200 (delivery counted);
 *   - recording, NDI, SRT and the virtual camera started with the user's settings (a missing setup is noted);
 *   - spikes: switching every 0.6 s for a while (every 3 min in «short», every 15 min in «2h» / «12h»).
 * Checks, 5 times a second: the program (clean feed) and both screens show the marker that should be there
 * (decoded id = the input on air once the transition is over), frames move (a still frame over 1 s =
 * a freeze), the engine keeps time (lagged frames), memory, handles and GDI objects do not grow, no freeze dumps.
 * Writes %LOCALAPPDATA%\MyOBS\stress\report-<time>.txt (and a line a minute to the log) and quits:
 * exit code 0 = passed, 3 = failed. The metrics CSV of the same run (metrics.hpp) has the second-by-second view. */
#pragma once

#include "demo.hpp"
#include "marker.hpp"
#include "markerfile.hpp"
#include "colorgrade.hpp"
#include "commands.hpp"
#include "control.hpp"
#include "osc.hpp"
#include "switcher.hpp"
#include "screenfeeds.hpp"

#include <obs.h>
#include <obs.hpp>
#include <graphics/graphics.h>
#include <util/base.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QObject>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <mutex>
#include <thread>
#include <QDirIterator>
#include <QFileInfo>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace stress {

struct Options {
	QString profile;   // "short" | "2h" | "12h"
	int minutes = 0;   // 0 = the profile's length
	bool valid() const { return profile == "short" || profile == "2h" || profile == "12h"; }
	int Minutes() const { return minutes > 0 ? minutes : profile == "12h" ? 720 : profile == "2h" ? 120 : 10; }
};

/* --stress <profile> [--minutes N] from the command line; profile empty when not given */
inline Options Parse(const QStringList &args)
{
	Options o;
	for (int i = 0; i + 1 < args.size(); i++) {
		if (args[i] == "--stress")
			o.profile = args[i + 1];
		if (args[i] == "--minutes")
			o.minutes = args[i + 1].toInt();
	}
	return o;
}

inline QString Folder()
{
	const QString d = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/MyOBS/stress";
	QDir().mkpath(d);
	return d;
}

/* the project for this run: a copy of `source` (or a new empty one); the user's «last project» is given back at the end */
inline QString PrepareProject(const QString &source)
{
	const QString copy = Folder() + "/stress-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + ".myobs";
	if (!source.isEmpty() && QFile::exists(source))
		QFile::copy(source, copy);
	return copy;
}

struct Process {
	double privateMb = 0, workingMb = 0;
	unsigned handles = 0, gdi = 0;
};

inline Process Sample()
{
	Process p;
#ifdef _WIN32
	PROCESS_MEMORY_COUNTERS_EX m = {};
	m.cb = sizeof(m);
	if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&m, sizeof(m))) {
		p.privateMb = m.PrivateUsage / 1048576.0;
		p.workingMb = m.WorkingSetSize / 1048576.0;
	}
	DWORD h = 0;
	if (GetProcessHandleCount(GetCurrentProcess(), &h))
		p.handles = h;
	p.gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
#endif
	return p;
}

/* what the runner needs of the program (main.cpp fills it) */
struct Hooks {
	myobs::Switcher *sw = nullptr;
	std::function<myobs::ScreenBuses *()> screens;
	// adds an input; true when it was added (it is then the last input)
	std::function<bool(const QString &type, const QString &name, obs_data_t *settings, const QString &sourceId)> add;
	std::function<uint64_t()> freezeDumps;
	std::function<void(int code)> quit;
	QString renderer; // the adapter the engine draws on
	std::function<bool()> recordSaving;    // a stopped recording still being finished
	std::function<QString()> recordFolder; // where recordings go
	bool software = false;
};

/* one checked picture (program or a screen) */
struct Watch {
	QString name;
	uint64_t reads = 0, unreadable = 0, wrong = 0, freezes = 0, backwards = 0;
	uint32_t lastId = 0, lastFrame = 0;
	qint64 sameSince = 0; // ms: the same frame number since
	bool frozen = false;
	QString lastWrong;
};

class Runner : public QObject {
public:
	Runner(const Options &o, Hooks h, QObject *parent) : QObject(parent), o_(o), h_(std::move(h)), rng_(20261208)
	{
		watches_[0].name = "program";
		watches_[1].name = "screen 1";
		watches_[2].name = "screen 2";
	}

	void Start()
	{
		startMs_ = Now();
		endMs_ = startMs_ + (qint64)o_.Minutes() * 60000;
		report_ = Folder() + "/report-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + ".txt";
		blog(LOG_INFO, "[stress] start: profile %s, %d min, report %s", o_.profile.toUtf8().constData(), o_.Minutes(),
		     report_.toUtf8().constData());
		Setup();
		renderer_ = h_.renderer;
		/* the CI machine draws with Windows' software renderer: late frames there say nothing about a show PC */
		software_ = h_.software || renderer_.contains("Basic Render", Qt::CaseInsensitive) || renderer_.contains("WARP", Qt::CaseInsensitive);
		blog(LOG_INFO, "[stress] renderer: %s%s", renderer_.toUtf8().constData(), software_ ? " (software: late frames not judged)" : "");
		proc0_ = Sample();
		lagged0_ = obs_get_lagged_frames();
		total0_ = obs_get_total_frames();
		dumps0_ = h_.freezeDumps ? h_.freezeDumps() : 0;
		oscObserver_ = myobs::Commands().AddObserver([this](const std::string &name, const myobs::CommandArgs &a, bool) {
			if (name == "gain" && a.size() >= 2 && myobs::ArgInt(a, 0, 0) == oscInput_ + 1)
				oscGot_.fetch_add(1);
		});
		connect(&tick_, &QTimer::timeout, this, [this]() { Tick(); });
		tick_.start(50);
		connect(&check_, &QTimer::timeout, this, [this]() { Check(); });
		check_.start(200);
	}

	~Runner() override
	{
		for (std::thread &w : workers_)
			if (w.joinable())
				w.join();
		if (oscObserver_)
			myobs::Commands().RemoveObserver(oscObserver_);
	}

private:
	static qint64 Now() { return QDateTime::currentMSecsSinceEpoch(); }

	bool Run(const std::string &line)
	{
		const bool ok = myobs::Commands().RunLine(line);
		commands_++;
		if (!ok) {
			refused_++;
			if (refusedSeen_.insert(line.substr(0, line.find(' '))).second)
				blog(LOG_INFO, "[stress] refused (first of its kind): %s", line.c_str());
		}
		return ok;
	}

	int Rand(int a, int b) { return std::uniform_int_distribution<int>(a, b)(rng_); }

	void Setup()
	{
		first_ = h_.sw ? h_.sw->InputCount() : 0;
		for (int id = 1; id <= 6; id++) {
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_int(s, "id", id);
			if (h_.add && h_.add("camera", QString("Stress marker %1").arg(id), s, myobs::marker::kSourceId)) {
				const int index = h_.sw->InputCount() - 1;
				markerOf_[index] = (uint32_t)id;
				markers_.push_back(index);
				if (id <= 4) { /* colour: a grade on four of them (bypass toggled while running) */
					myobs::Grade g;
					myobs::ApplyZonePreset(id % 2 ? 2 : 3, g);
					if (obs_source_t *src = h_.sw->InputSource(index))
						myobs::SetInputGrade(src, g);
				}
			}
		}
		if (markers_.size() < 6) {
			blog(LOG_ERROR, "[stress] markers could not be added (%zu of 6)", markers_.size());
			setupError_ = "markers not added";
		}
		oscInput_ = markers_.empty() ? 0 : markers_.back();
		for (int m : markers_) /* their sound follows the picture: on air = heard, so the recording's sound is the marker in the picture */
			Run("automix " + std::to_string(m + 1) + " on");
		/* marker 6 carries marker 5 as layer 1: with the layer on, either id may show */
		if (markers_.size() == 6)
			Run("layer " + std::to_string(markers_[5] + 1) + " 1 set " + std::to_string(markers_[4] + 1));
		{
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_string(s, "title", "MyOBS stress test");
			/* at the top: a lower third with its box would lie over the markers' code bar in the recording */
			obs_data_set_int(s, "position", 4);
			if (h_.add && h_.add("title", "Stress title", s, QString()))
				title_ = h_.sw->InputCount() - 1;
		}
		if (title_ >= 0)
			Run("overlay 1 input " + std::to_string(title_ + 1));
		for (const char *c : {"record/start", "ndi/start", "srt/start", "vcam/start"})
			outputs_ += QString("%1: %2\n").arg(c, Run(c) ? "started" : "not started (not set up here)");
		recordFrom_ = Now();
		recordStarted_ = outputs_.contains("record/start: started");
		if (!markers_.empty())
			Run("program " + std::to_string(markers_[0] + 1) + " cut");
	}

	bool Spike(qint64 t) const
	{
		const qint64 every = o_.profile == "short" ? 180000 : 900000, len = o_.profile == "short" ? 30000 : 60000;
		const qint64 since = t - startMs_;
		return since > every / 2 && since % every < len;
	}

	/* an input index: mostly markers, sometimes the show's own inputs */
	int AnyInput()
	{
		const int n = h_.sw ? h_.sw->InputCount() : 0;
		if (n <= 0)
			return -1;
		if (first_ > 0 && Rand(0, 9) == 0)
			return Rand(0, first_ - 1);
		return markers_.empty() ? Rand(0, n - 1) : markers_[(size_t)Rand(0, (int)markers_.size() - 1)];
	}

	void Tick()
	{
		const qint64 t = Now();
		if (t >= endMs_) {
			Finish();
			return;
		}
		const bool spike = Spike(t);
		if (t >= nextTake_) {
			const int in = AnyInput();
			static const char *kinds[] = {"cut", "fade", "fade", "fade", "merge"};
			const std::string kind = kinds[Rand(0, 4)];
			if (in >= 0)
				Run("program " + std::to_string(in + 1) + " " + kind + (kind == "cut" ? "" : " " + std::to_string(Rand(200, 1500))));
			takes_++;
			nextTake_ = t + (spike ? 600 : o_.profile == "short" ? Rand(3000, 6000) : Rand(5000, 12000));
		}
		for (int s = 0; s < 2; s++)
			if (t >= nextScreen_[s]) {
				const int in = AnyInput();
				if (Rand(0, 19) == 0)
					Run("screen/black " + std::to_string(s + 1) + " 500");
				else if (in >= 0)
					Run("screen/send " + std::to_string(s + 1) + " " + std::to_string(in + 1) + " fade " + std::to_string(Rand(300, 1200)));
				screenSends_++;
				nextScreen_[s] = t + (spike ? 700 : o_.profile == "short" ? Rand(2000, 4000) : Rand(4000, 10000));
			}
		if (t >= nextSound_) {
			const int in = AnyInput();
			if (in >= 0) {
				/* the markers' sound follows the picture (set up so: the sound / picture sync is measured on the
				 * recording) - only their volume moves; the show's own inputs get everything */
				if (IsMarker(in))
					Run("volume " + std::to_string(in + 1) + " " + std::to_string(-Rand(0, 12)) + " " + std::to_string(Rand(0, 2)));
				else
					switch (Rand(0, 5)) {
					case 0: Run("automix " + std::to_string(in + 1) + (Rand(0, 1) ? " on" : " off")); break;
					case 1: Run("audio " + std::to_string(in + 1) + (Rand(0, 3) ? " on" : " off")); break;
					default: Run("volume " + std::to_string(in + 1) + " " + std::to_string(-Rand(0, 30)) + " " + std::to_string(Rand(0, 2)));
					}
			}
			nextSound_ = t + Rand(800, 2500);
		}
		if (t >= nextLook_) {
			if (!markers_.empty())
				switch (Rand(0, 2)) {
				case 0: Run("color " + std::to_string(markers_[(size_t)Rand(0, 3)] + 1) + " bypass toggle"); break;
				case 1: if (markers_.size() == 6) Run("layer " + std::to_string(markers_[5] + 1) + " 1 toggle"); break;
				default: if (title_ >= 0) Run("overlay 1 toggle"); break;
				}
			nextLook_ = t + Rand(3000, 9000);
		}
		Osc(t, spike);
		/* long runs: the recording is a new file every 30 min (a show's split files); each finished file is checked */
		if (o_.profile != "short" && t - recordFrom_ >= 30 * 60000 && !rotating_) {
			rotating_ = true;
			Run("record/stop");
			AfterSaving([this]() {
				CheckFile(recordFrom_ - 5000);
				Run("record/start");
				recordFrom_ = Now();
				rotating_ = false;
			});
		}
		if (t >= nextMinute_) {
			if (nextMinute_)
				Minute(t);
			nextMinute_ = t + 60000;
		}
	}

	/* OSC to the program's own port: 50 / s for the first 10 s of every minute, a burst of 200 every 2 (short) / 5 min */
	void Osc(qint64 t, bool spike)
	{
		const control::OscSettings os = control::OscSettings::Load();
		if (!os.enabled || markers_.empty())
			return;
		const qint64 since = t - startMs_;
		const bool steady = since % 60000 < 10000;
		const qint64 burstEvery = o_.profile == "short" ? 120000 : 300000;
		auto send = [&](int n) {
			for (int i = 0; i < n; i++) {
				myobs::OscMessage m;
				m.address = myobs::CommandBus::ToAddress("gain");
				m.args = {myobs::CommandArg(oscInput_ + 1), myobs::CommandArg((double)(oscSent_ % 13))};
				if (myobs::OscServer::Send("127.0.0.1", (uint16_t)os.port, m))
					oscSent_++;
			}
		};
		if (steady)
			send(spike ? 5 : 2 + (int)(t / 50 % 2)); /* 2-3 per 50 ms tick = 50 / s */
		if (since / burstEvery != lastBurst_) {
			lastBurst_ = since / burstEvery;
			if (since > 5000)
				send(200);
		}
	}

	/* the marker id expected on a picture showing `input` (-1: not a marker, not checked); marker 6 with its layer: 5 or 6 */
	bool Allowed(int input, uint32_t id) const
	{
		auto it = markerOf_.find(input);
		if (it == markerOf_.end())
			return true;
		return id == it->second || (it->second == 6 && id == 5);
	}
	bool IsMarker(int input) const { return markerOf_.count(input) > 0; }

	/* keepShown: a screen - drawn on every check, as a monitor window shows it all the time (a screen drawn
	 * nowhere holds its input off air), also while its input is not checked */
	void Look(Watch &w, obs_source_t *src, int input, bool moving, bool keepShown = false)
	{
		if (!src || input < 0 || !IsMarker(input) || moving) {
			if (src && keepShown)
				demo::Capture(src, 64, 36);
			w.sameSince = 0;
			return;
		}
		const QImage img = demo::Capture(src, 384, 216);
		myobs::marker::Code c;
		const qint64 t = Now();
		if (img.isNull() || !myobs::marker::Decode(img.constBits(), img.width(), img.height(), (int)img.bytesPerLine(), true, c)) {
			w.unreadable++;
			return;
		}
		w.reads++;
		if (!Allowed(input, c.id)) {
			w.wrong++;
			w.lastWrong = QString("%1 at %2 min: input %3 should be marker %4, marker %5 shown")
					      .arg(w.name).arg((t - startMs_) / 60000.0, 0, 'f', 1).arg(input + 1).arg(markerOf_.at(input)).arg(c.id);
			blog(LOG_WARNING, "[stress] WRONG PICTURE %s", w.lastWrong.toUtf8().constData());
		}
		if (c.id == w.lastId && c.frame == w.lastFrame) {
			if (!w.sameSince)
				w.sameSince = t;
			/* 1 s on a real GPU; the software renderer (CI) draws a few frames a second at most: 3 s there */
			const qint64 limit = software_ ? 3000 : 1000;
			if (!w.frozen && t - w.sameSince >= limit) {
				w.frozen = true;
				w.freezes++;
				blog(LOG_WARNING, "[stress] FREEZE on %s: marker %u frame %u still for %lld ms", w.name.toUtf8().constData(), c.id, c.frame, (long long)limit);
			}
		} else {
			if (c.id == w.lastId && c.frame < w.lastFrame && w.lastFrame - c.frame < 1000)
				w.backwards++;
			w.sameSince = 0;
			w.frozen = false;
		}
		w.lastId = c.id;
		w.lastFrame = c.frame;
	}

	void Check()
	{
		if (!h_.sw)
			return;
		const qint64 t = Now();
		const int prog = h_.sw->Program();
		const bool moving = h_.sw->Transitioning();
		if (prog != lastProgram_ || moving)
			programSettled_ = t + 400;
		lastProgram_ = prog;
		Look(watches_[0], h_.sw->CleanProgram(), prog, t < programSettled_);
		if (myobs::ScreenBuses *b = h_.screens ? h_.screens() : nullptr)
			for (int s = 0; s < 2; s++) {
				const int in = b->Input(s);
				if (in != lastScreen_[s] || b->Transitioning(s))
					screenSettled_[s] = t + 400;
				lastScreen_[s] = in;
				Look(watches_[1 + s], b->Source(s), in, t < screenSettled_[s], true);
			}
	}

	QString Summary(bool final)
	{
		const qint64 t = Now();
		const Process p = Sample();
		const uint64_t lagged = obs_get_lagged_frames() - lagged0_, total = obs_get_total_frames() - total0_;
		const uint64_t dumps = (h_.freezeDumps ? h_.freezeDumps() : 0) - dumps0_;
		QString s;
		QTextStream out(&s);
		out << QString("%1 of %2 min, takes %3, screen sends %4, commands %5 (refused %6)\n")
			       .arg((t - startMs_) / 60000.0, 0, 'f', 1).arg(o_.Minutes()).arg(takes_).arg(screenSends_).arg(commands_).arg(refused_);
		for (const Watch &w : watches_)
			out << QString("  %1: read %2, not readable %3, wrong %4, freezes %5, backwards %6\n")
				       .arg(w.name).arg(w.reads).arg(w.unreadable).arg(w.wrong).arg(w.freezes).arg(w.backwards);
		out << QString("  engine: %1 of %2 frames late (%3 %), renderer %4%5\n").arg(lagged).arg(total)
			       .arg(total ? 100.0 * lagged / total : 0.0, 0, 'f', 3).arg(renderer_, software_ ? " (software, not judged)" : "");
		out << QString("  OSC: sent %1, done %2\n").arg(oscSent_).arg(oscGot_.load());
		out << QString("  memory: private %1 -> %2 MB, working set %3 MB, handles %4 -> %5, GDI %6 -> %7\n")
			       .arg(proc0_.privateMb, 0, 'f', 0).arg(p.privateMb, 0, 'f', 0).arg(p.workingMb, 0, 'f', 0)
			       .arg(proc0_.handles).arg(p.handles).arg(proc0_.gdi).arg(p.gdi);
		if (memBase_.privateMb > 0)
			out << QString("  memory since minute 10: %1 MB\n").arg(p.privateMb - memBase_.privateMb, 0, 'f', 0);
		out << QString("  freeze dumps: %1\n").arg(dumps);
		if (final) {
			QStringList fails;
			for (const Watch &w : watches_) {
				if (w.wrong)
					fails << QString("%1: %2 wrong pictures (last: %3)").arg(w.name).arg(w.wrong).arg(w.lastWrong);
				if (w.freezes)
					fails << QString("%1: %2 freezes").arg(w.name).arg(w.freezes);
				if (w.backwards)
					fails << QString("%1: frames went back %2 times").arg(w.name).arg(w.backwards);
			}
			if (watches_[0].reads == 0)
				fails << "program: no marker ever read";
			if (total && lagged * 1000 > total && !software_)
				fails << "engine: more than 0.1 % of frames late";
			/* memory: from minute 10 to the end, only on runs of 20 min and more on a real GPU (with the software
			 * renderer the pictures themselves are in this memory and swing by hundreds of MB) */
			const double grownH = (t - startMs_) / 3600000.0 - 10.0 / 60.0;
			if (memBase_.privateMb > 0 && !software_ && (t - startMs_) >= 20 * 60000 &&
			    p.privateMb - memBase_.privateMb > 50.0 + 100.0 * grownH)
				fails << QString("memory grows: +%1 MB since minute 10").arg(p.privateMb - memBase_.privateMb, 0, 'f', 0);
			if ((int)p.handles - (int)proc0_.handles > 2000)
				fails << QString("handles grow: +%1").arg((int)p.handles - (int)proc0_.handles);
			if ((int)p.gdi - (int)proc0_.gdi > 300)
				fails << QString("GDI objects grow: +%1").arg((int)p.gdi - (int)proc0_.gdi);
			if (dumps)
				fails << QString("%1 freeze dump(s) written (see the crashes folder)").arg(dumps);
			/* UDP on an overloaded machine drops a few (the CI runner, software renderer): 97 % there, 99 % on a real PC */
			if (oscSent_ > 0 && (double)oscGot_.load() < oscSent_ * (software_ ? 0.97 : 0.99))
				fails << QString("OSC: only %1 of %2 messages done").arg(oscGot_.load()).arg(oscSent_);
			if (!setupError_.isEmpty())
				fails << setupError_;
			{
				std::lock_guard<std::mutex> l(filesMutex_);
				fails << fileFails_;
				out << "  recordings:\n";
				for (const QString &line : fileLines_)
					out << line << "\n";
			}
			passed_ = fails.isEmpty();
			out << "\nOutputs at the start:\n" << outputs_;
			out << (passed_ ? "\nRESULT: PASSED\n" : "\nRESULT: FAILED\n");
			for (const QString &f : fails)
				out << "  - " << f << "\n";
		}
		return s;
	}

	void Minute(qint64)
	{
		if (!warm_) { /* handles and GDI are judged from the end of the first minute (buffers, caches filled) */
			warm_ = true;
			proc0_ = Sample();
		}
		if (++minutes_ == 10)
			memBase_ = Sample();
		const QString s = Summary(false);
		blog(LOG_INFO, "[stress] %s", s.toUtf8().constData());
		QFile f(report_);
		if (f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
			f.write(("MyOBS stress test (running), profile " + o_.profile + "\n\n" + s).toUtf8());
	}

	/* runs `then` once the stopped recording is written (up to 2 min) */
	void AfterSaving(std::function<void()> then, int tries = 0)
	{
		if (tries < 240 && h_.recordSaving && h_.recordSaving()) {
			QTimer::singleShot(500, this, [this, then, tries]() { AfterSaving(then, tries + 1); });
			return;
		}
		then();
	}

	/* the newest recording written since `sinceMs`, checked on a worker thread */
	void CheckFile(qint64 sinceMs)
	{
		const QString folder = h_.recordFolder ? h_.recordFolder() : QString();
		QString newest;
		QDateTime newestTime;
		QDirIterator it(folder, {"*.mkv", "*.mp4", "*.mov"}, QDir::Files);
		while (it.hasNext()) {
			const QFileInfo fi(it.next());
			if (fi.lastModified().toMSecsSinceEpoch() >= sinceMs && (newest.isEmpty() || fi.lastModified() > newestTime)) {
				newest = fi.absoluteFilePath();
				newestTime = fi.lastModified();
			}
		}
		if (newest.isEmpty()) {
			std::lock_guard<std::mutex> l(filesMutex_);
			fileLines_ << QString("  no recording found in %1").arg(folder);
			if (recordStarted_)
				fileFails_ << "recording: no file written";
			return;
		}
		const std::string path = QDir::toNativeSeparators(newest).toStdString();
		const bool software = software_;
		pending_++;
		workers_.emplace_back([this, path, software]() {
			const myobs::marker::FileReport r = myobs::marker::InspectFile(path, 0.0, Folder().toStdString());
			struct Done {
				std::atomic<int> &n;
				~Done() { n--; }
			} done{pending_};
			const QString name = QFileInfo(QString::fromStdString(path)).fileName();
			std::lock_guard<std::mutex> l(filesMutex_);
			fileLines_ << QString("  %1: %2 frames (%3 s, %4 fps), markers read %5 (not %11: in transitions %13, mixes of two frames in time %12), repeated %6, skipped %7, cuts %8, sound %9%10")
					      .arg(name).arg(r.frames).arg(r.seconds, 0, 'f', 1).arg(r.fps, 0, 'f', 2)
					      .arg(r.read).arg(r.repeats).arg(r.jumps).arg(r.switches)
					      .arg(r.audio ? QString("%1 s").arg(r.audioSeconds, 0, 'f', 1) : QString("none"))
					      .arg(r.error.empty() ? QString() : QString(", error: %1").arg(QString::fromStdString(r.error)))
					      .arg(r.unreadable)
					      .arg(r.blends)
					      .arg(r.transitions);
			fileLines_ << QString("    sound / picture: %1 sync gaps heard, %2 measured, sound %3 ms (+ = late), 95 % within %4 ms")
					      .arg(r.gaps).arg(r.syncCount).arg(r.syncMedianMs, 0, 'f', 1).arg(r.syncSpreadMs, 0, 'f', 1);
			if (!software && r.syncCount >= 10 && std::fabs(r.syncMedianMs) > 45.0)
				fileFails_ << QString("recording %1: sound %2 ms off the picture (over 45)").arg(name).arg(r.syncMedianMs, 0, 'f', 1);
			if (!software && r.syncCount >= 10 && r.syncSpreadMs > 60.0)
				fileFails_ << QString("recording %1: sound / picture timing wanders by %2 ms").arg(name).arg(r.syncSpreadMs, 0, 'f', 1);
			for (const std::string &u : r.unreadSamples)
				fileLines_ << QString("    not read, frame %1").arg(QString::fromStdString(u));
			if (!r.error.empty())
				fileFails_ << QString("recording %1: %2").arg(name, QString::fromStdString(r.error));
			else if (r.read == 0)
				fileFails_ << QString("recording %1: no marker read").arg(name);
			else if (!software && r.blends * 100 > r.frames)
				fileFails_ << QString("recording %1: %2 frames are two frames mixed in time").arg(name).arg(r.blends);
			else if (!software && (r.unreadable - r.transitions) * 20 > r.frames)
				fileFails_ << QString("recording %1: %2 frames without a readable marker outside transitions (over 5 %)").arg(name).arg(r.unreadable - r.transitions);
			else if (!software && (r.repeats + r.jumps) * 100 > r.read)
				fileFails_ << QString("recording %1: %2 repeated + %3 skipped frames (over 1 %)").arg(name).arg(r.repeats).arg(r.jumps);
			if (!r.audio)
				fileFails_ << QString("recording %1: no sound track").arg(name);
		});
	}

	void Finish()
	{
		if (done_)
			return;
		done_ = true;
		tick_.stop();
		check_.stop();
		for (const char *c : {"record/stop", "ndi/stop", "srt/stop", "vcam/stop"})
			myobs::Commands().RunLine(c);
		AfterSaving([this]() {
			CheckFile(recordFrom_ - 5000);
			WaitFiles();
		});
	}

	/* the files' check runs on workers (seconds to minutes): the window keeps running meanwhile */
	void WaitFiles()
	{
		if (pending_.load() > 0) {
			QTimer::singleShot(500, this, [this]() { WaitFiles(); });
			return;
		}
		for (std::thread &w : workers_)
			if (w.joinable())
				w.join();
		workers_.clear();
		Report();
	}

	void Report()
	{
		const QString s = Summary(true);

		blog(LOG_INFO, "[stress] end\n%s", s.toUtf8().constData());
		QFile f(report_);
		if (f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
			f.write(("MyOBS " MYOBS_VERSION " stress test, profile " + o_.profile + "\n\n" + s).toUtf8());
		std::printf("%s", s.toUtf8().constData());
		const int code = passed_ ? 0 : 3;
		QTimer::singleShot(3000, this, [this, code]() {
			if (h_.quit)
				h_.quit(code);
		});
	}

	Options o_;
	Hooks h_;
	std::mt19937 rng_;
	QTimer tick_, check_;
	qint64 startMs_ = 0, endMs_ = 0, nextTake_ = 0, nextScreen_[2] = {0, 0}, nextSound_ = 0, nextLook_ = 0, nextMinute_ = 0;
	qint64 programSettled_ = 0, screenSettled_[2] = {0, 0}, lastBurst_ = 0;
	int lastProgram_ = -2, lastScreen_[2] = {-2, -2};
	int first_ = 0, title_ = -1, oscInput_ = 0, oscObserver_ = 0;
	std::map<int, uint32_t> markerOf_;
	std::vector<int> markers_;
	Watch watches_[3];
	uint64_t takes_ = 0, screenSends_ = 0, commands_ = 0, refused_ = 0, oscSent_ = 0;
	std::atomic<uint64_t> oscGot_{0};
	std::set<std::string> refusedSeen_;
	Process proc0_;
	uint64_t lagged0_ = 0, total0_ = 0, dumps0_ = 0;
	QString report_, outputs_, setupError_;
	bool done_ = false, passed_ = false, warm_ = false, software_ = false, rotating_ = false, recordStarted_ = false;
	qint64 recordFrom_ = 0;
	std::vector<std::thread> workers_;
	std::atomic<int> pending_{0};
	std::mutex filesMutex_;
	QStringList fileLines_, fileFails_;
	int minutes_ = 0;
	Process memBase_; // at minute 10
	QString renderer_;
};

} // namespace stress
