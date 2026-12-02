/* UI thread watchdog: the switcher's buttons must answer at once, so the UI thread must never be busy
 * for long. A precise 10 ms timer on the UI thread measures the gaps between its own ticks; a gap over
 * 50 ms means the thread was blocked (a slow step, a modal loop of Windows, a long paint) and is
 * written to the log with its length and the slow steps seen during it. «Аналитика» shows the counts.
 *
 * Slow steps: code that may take long on the UI thread is wrapped in uiwatch::Step("name") - a step
 * over 30 ms is remembered by name, so a stall in the log says what was running. */
#pragma once

#include <obs.hpp>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>

#include <algorithm>
#include <cstdint>
#include <string>

namespace uiwatch {

struct Stats {
	uint64_t stalls = 0;      // gaps over the threshold since the start
	double longestMs = 0.0;   // the longest gap
	double lastMs = 0.0;      // the latest stall
	qint64 lastAtMs = 0;      // when (ms since the start of the watchdog)
	std::string lastStep;     // the slowest step seen during the latest stall
	double lastStepMs = 0.0;
	uint64_t sinceMs = 0;     // how long the watchdog has run
};

class Watchdog : public QObject {
public:
	static constexpr double kStallMs = 50.0;
	static constexpr double kSlowStepMs = 30.0;

	static Watchdog &Get()
	{
		static Watchdog *w = new Watchdog(); /* lives as long as the program (owned by the application) */
		return *w;
	}

	void Start()
	{
		if (timer_)
			return;
		setParent(QCoreApplication::instance());
		clock_.start();
		timer_ = new QTimer(this);
		timer_->setTimerType(Qt::PreciseTimer);
		timer_->setInterval(10);
		connect(timer_, &QTimer::timeout, this, [this]() { Beat(); });
		last_ = clock_.nsecsElapsed();
		timer_->start();
	}

	const Stats &GetStats()
	{
		stats_.sinceMs = clock_.isValid() ? (uint64_t)clock_.elapsed() : 0;
		return stats_;
	}

	/* a step that took long (called by Step) */
	void SlowStep(const char *name, double ms)
	{
		if (ms > slowestMs_) {
			slowestMs_ = ms;
			slowest_ = name;
		}
		if (ms >= kStallMs)
			blog(LOG_WARNING, "UI: slow step «%s» %.0f ms", name, ms);
	}

private:
	Watchdog() = default;

	void Beat()
	{
		const qint64 now = clock_.nsecsElapsed();
		const double gapMs = (now - last_) / 1e6 - timer_->interval();
		last_ = now;
		if (gapMs > kStallMs) {
			stats_.stalls++;
			stats_.longestMs = std::max(stats_.longestMs, gapMs);
			stats_.lastMs = gapMs;
			stats_.lastAtMs = now / 1000000;
			stats_.lastStep = slowest_;
			stats_.lastStepMs = slowestMs_;
			/* not every one of a series (a window dragged by the mouse blocks the thread on and on) */
			if (logged_ < 200 || gapMs > 500.0) {
				logged_++;
				if (slowest_.empty())
					blog(LOG_WARNING, "UI thread stalled for %.0f ms (buttons and hot keys waited)", gapMs);
				else
					blog(LOG_WARNING, "UI thread stalled for %.0f ms (buttons and hot keys waited); slowest step: %s %.0f ms",
					     gapMs, slowest_.c_str(), slowestMs_);
			}
		}
		slowest_.clear();
		slowestMs_ = 0.0;
	}

	QTimer *timer_ = nullptr;
	QElapsedTimer clock_;
	qint64 last_ = 0;
	Stats stats_;
	std::string slowest_;
	double slowestMs_ = 0.0;
	int logged_ = 0;
};

/* scoped: { uiwatch::Step s("thumbnails"); ... } */
class Step {
public:
	explicit Step(const char *name) : name_(name) { t_.start(); }
	~Step()
	{
		const double ms = t_.nsecsElapsed() / 1e6;
		if (ms >= Watchdog::kSlowStepMs)
			Watchdog::Get().SlowStep(name_, ms);
	}
	Step(const Step &) = delete;
	Step &operator=(const Step &) = delete;

private:
	const char *name_;
	QElapsedTimer t_;
};

} // namespace uiwatch
