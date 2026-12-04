/* Performance monitor with warnings: the load line on top turns into a clear warning (and «Аналитика»
 * lists it) when the show is at risk, with what costs the most and what to do about it.
 *
 * Watched twice a second: render time against the frame budget (over 70 %), frames the renderer
 * dropped (late) and frames the encoder skipped (overloaded), GPU and CPU over 90 %, pauses of the
 * interface thread (uiwatch). The cost of every input comes from libobs' source profiler (CPU time of
 * all its render passes in a frame: program, Preview, tiles, multiview, layers and filters included).
 * A warning stays shown for 10 s after the condition is gone, so the operator can read it. */
#pragma once

#include "i18n.hpp"
#include "switcher.hpp"
#include "sysload.hpp"
#include "uiwatch.hpp"

#include <obs.hpp>
#include <util/platform.h>
#if __has_include(<util/source-profiler.h>)
#include <util/source-profiler.h>
#else
/* libobs exports its source profiler (util/source-profiler.c, OBS 30.1+) but does not install the
 * header: the same declarations as libobs 33 */
extern "C" {
typedef struct profiler_result {
	uint64_t tick_avg;
	uint64_t tick_max;
	uint64_t render_avg;
	uint64_t render_max;
	uint64_t render_gpu_avg;
	uint64_t render_gpu_max;
	uint64_t render_sum;
	uint64_t render_gpu_sum;
	double async_input;
	double async_rendered;
	uint64_t async_input_best;
	uint64_t async_input_worst;
	uint64_t async_rendered_best;
	uint64_t async_rendered_worst;
} profiler_result_t;
EXPORT void source_profiler_enable(bool enable);
EXPORT void source_profiler_gpu_enable(bool enable);
EXPORT bool source_profiler_fill_result(obs_source_t *source, profiler_result_t *result);
}
#endif
#define MYOBS_SOURCE_PROFILER 1

#include <QString>
#include <QStringList>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace perfmon {

struct Cost {
	QString name;
	double ms = 0.0; // CPU time of its render passes in one frame
};

struct Warning {
	QString key;     // which condition (render, drops, encoder, gpu, cpu, ui)
	QString what;    // «Рендер 27 из 33 мс (81 %)»
	QString advice;  // what to do
	uint64_t lastNs = 0;
};

class Monitor {
public:
	Monitor()
	{
#ifdef MYOBS_SOURCE_PROFILER
		source_profiler_enable(true); /* CPU times only: cheap; the GPU queries stay off */
#endif
	}

	/* about twice a second, UI thread */
	void Sample(const SysLoad &sys, myobs::Switcher *sw)
	{
		const uint64_t now = os_gettime_ns();
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		const double budget = ovi.fps_num ? 1000.0 * ovi.fps_den / ovi.fps_num : 0.0;
		const double renderMs = obs_get_average_frame_time_ns() / 1e6;
		const uint32_t lagged = obs_get_lagged_frames();
		video_t *video = obs_get_video();
		const uint32_t skipped = video ? video_output_get_skipped_frames(video) : 0;
		const uiwatch::Stats &ui = uiwatch::Watchdog::Get().GetStats();

		costs_.clear();
#ifdef MYOBS_SOURCE_PROFILER
		if (sw)
			for (int i = 0; i < sw->InputCount(); i++) {
				obs_source_t *scene = sw->InputScene(i);
				profiler_result_t r = {};
				if (scene && source_profiler_fill_result(scene, &r) && r.render_sum > 0)
					costs_.push_back({QString::fromStdString(sw->InputName(i)), r.render_sum / 1e6});
			}
		std::sort(costs_.begin(), costs_.end(), [](const Cost &a, const Cost &b) { return a.ms > b.ms; });
#endif
		const QString top = TopCosts(3);

		if (budget > 0 && renderMs > budget * 0.7)
			Raise("render", now,
			      TR("Perf", "Render %1 of %2 ms per frame (%3 %)").arg(renderMs, 0, 'f', 1).arg(budget, 0, 'f', 1).arg(100.0 * renderMs / budget, 0, 'f', 0),
			      (top.isEmpty() ? QString() : TR("Perf", "Costs most: %1. ").arg(top)) +
				      TR("Perf", "Close the Colour panel (its scopes) and the Layers window, close the multiview window and screens you do not need, use fewer layers and colour corrections on inputs."));
		if (seen_ && lagged > lagged_)
			Raise("drops", now, TR("Perf", "The renderer dropped %1 frame(s): the picture stutters").arg(lagged - lagged_),
			      (top.isEmpty() ? QString() : TR("Perf", "Costs most: %1. ").arg(top)) +
				      TR("Perf", "The GPU is too busy: close other programs that use it (games, browsers with video), the Colour panel and the multiview window."));
		if (seen_ && skipped > skipped_)
			Raise("encoder", now, TR("Perf", "The encoder skipped %1 frame(s): the recording / stream misses frames").arg(skipped - skipped_),
			      TR("Perf", "Settings → Recording / Stream: choose the hardware encoder (NVENC), a faster preset or a lower bit rate; do not record every input separately at once."));
		if (sys.gpu > 90.0)
			Raise("gpu", now, TR("Perf", "GPU %1 %").arg(sys.gpu, 0, 'f', 0),
			      TR("Perf", "Close other programs that use the GPU, the Colour panel (scopes) and the multiview window; fewer screens with their own picture."));
		if (sys.cpu > 90.0)
			Raise("cpu", now, TR("Perf", "CPU %1 % (MyOBS %2 %)").arg(sys.cpu, 0, 'f', 0).arg(sys.myobsCpu, 0, 'f', 0),
			      TR("Perf", "Use the hardware encoder (NVENC) instead of x264, close other programs; clips and calls decoded on the CPU cost the most."));
		/* short pauses (50-300 ms) go only to the log and «Аналитика»; the operator is warned only when buttons really hang */
		if (seen_ && ui.stalls > stalls_ && ui.lastMs >= 300.0)
			Raise("ui", now, TR("Perf", "The interface stood still for %1 ms").arg(ui.lastMs, 0, 'f', 0),
			      ui.lastStep.empty() ? TR("Perf", "Buttons and hot keys answered late. Close windows you do not need.")
						  : TR("Perf", "Buttons and hot keys answered late; slowest step: %1 (%2 ms).")
							    .arg(QString::fromStdString(ui.lastStep))
							    .arg(ui.lastStepMs, 0, 'f', 0));
		lagged_ = lagged;
		skipped_ = skipped;
		stalls_ = ui.stalls;
		seen_ = true;
		/* shown 10 s after the condition is gone */
		warnings_.erase(std::remove_if(warnings_.begin(), warnings_.end(),
					       [now](const Warning &w) { return now - w.lastNs > 10000000000ULL; }),
				warnings_.end());
	}

	/* a warning from elsewhere (an NDI / SRT output that did not start with «● Эфир»): shown like the others,
	 * while it is raised again, 10 s after the last time */
	void Note(const QString &key, const QString &what, const QString &advice) { Raise(key, os_gettime_ns(), what, advice); }

	const std::vector<Warning> &Warnings() const { return warnings_; }
	const std::vector<Cost> &Costs() const { return costs_; }
	bool Profiling() const
	{
#ifdef MYOBS_SOURCE_PROFILER
		return true;
#else
		return false;
#endif
	}

	/* «Камера 1 4.2 ms, Клип 2 1.1 ms» */
	QString TopCosts(int n) const
	{
		QStringList parts;
		for (int i = 0; i < (int)costs_.size() && i < n; i++)
			if (costs_[i].ms >= 0.05)
				parts << TR("Perf", "%1 %2 ms").arg(costs_[i].name).arg(costs_[i].ms, 0, 'f', 1);
		return parts.join(", ");
	}

	/* one line for the top of the window: the warnings, newest first */
	QString Line() const
	{
		QStringList parts;
		for (auto it = warnings_.rbegin(); it != warnings_.rend(); ++it)
			parts << it->what;
		return parts.isEmpty() ? QString() : QString::fromUtf8("⚠ ") + parts.join("   ·   ");
	}

	/* the whole advice (tooltip of the line) */
	QString Advice() const
	{
		QStringList parts;
		for (auto it = warnings_.rbegin(); it != warnings_.rend(); ++it)
			parts << it->what + "\n   " + it->advice;
		return parts.join("\n");
	}

private:
	void Raise(const QString &key, uint64_t now, const QString &what, const QString &advice)
	{
		for (Warning &w : warnings_)
			if (w.key == key) {
				w.what = what;
				w.advice = advice;
				w.lastNs = now;
				return;
			}
		warnings_.push_back({key, what, advice, now});
	}

	std::vector<Warning> warnings_;
	std::vector<Cost> costs_;
	uint32_t lagged_ = 0, skipped_ = 0;
	uint64_t stalls_ = 0;
	bool seen_ = false;
};

} // namespace perfmon
