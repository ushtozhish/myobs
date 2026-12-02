// MyOBS titles and timers: the «Титр» / «Таймер» input (source "myobs_title").
//
// A title is drawn by the engine on the GPU with alpha, over the whole canvas (it fits any overlay
// channel or layer 1:1): a box (solid colour or gradient, rounded corners, accent bar), the title and
// subtitle lines (text of OBS's own text module: obs-text (GDI+) on Windows, text-freetype2 elsewhere),
// outline and shadow, placed in the safe area (nine anchors, offsets). In / out animation (fade, slide,
// wipe) plays when the input goes on air (program or an overlay channel) and with TitleShow(); a text
// change on air crossfades (text_fade_ms). Templates (TitleTemplates) set the style in one step.
//
// Tokens in the title or subtitle: {timer} - the input's timer, {clock} - the time of day.
// Timer modes: countdown of a duration, countdown to a time of day (19:00, local or a UTC offset),
// count up (stopwatch). The timer runs on the engine's frame clock: the switcher calls
// TitleTimerAdvance once per tick with the frame time, so «zero» falls exactly on a frame tick and the
// switcher fires the input's timer triggers (TriggerEvent::TimerZero / TimerLeft) on that same tick.
#pragma once

#include <obs.h>

#include <cstdint>
#include <string>
#include <vector>

namespace myobs {

constexpr const char *kTitleSourceId = "myobs_title";

// Registers the source type (once; after the text modules are loaded, LoadPlugins).
void RegisterTitleSource();
bool IsTitle(obs_source_t *s);
// the title or subtitle holds {timer}
bool TitleHasTimer(obs_source_t *s);
// the text module the titles use ("text_gdiplus_v3", "text_ft2_source_v2" or "" = none)
const char *TitleTextModule();

enum class TimerMode { Countdown = 0, ToTime = 1, CountUp = 2 };
enum class TimerEnd { ShowZero = 0, Hide = 1, Overtime = 2 };
enum class TimerOp { Start, Pause, Toggle, Reset, Set, Add };

struct TimerInfo {
	bool hasTimer = false;  // the title shows {timer}
	TimerMode mode = TimerMode::Countdown;
	bool running = false;
	bool finished = false;   // a countdown reached zero
	double remaining = 0.0;  // s; count up: the time counted
	double elapsed = 0.0;    // s counted by the frame clock (countdown, count up)
	double duration = 0.0;   // s (countdown)
	uint64_t startNs = 0;    // frame time of the first counted tick after the last start
	std::string text;        // as shown, with prefix and suffix
};

// Commands of the timer (any thread). Set: value = seconds (countdown: the duration, the timer starts
// again from it; to a time: seconds of the day). Add: seconds (±). false if the source is no title.
bool TitleTimerControl(obs_source_t *s, TimerOp op, double value = 0.0);
bool TitleTimerGet(obs_source_t *s, TimerInfo &out);
// "05:00", "1:02:03", "90", "19:00" -> seconds; < 0 if not a time
double ParseTimerTime(const std::string &text);
// seconds -> text; format 0 auto (M:SS / H:MM:SS), 1 MM:SS, 2 HH:MM:SS, 3 seconds, 4 MM:SS.t
std::string FormatTimer(double seconds, int format, bool countdown);

// Engine thread, once per tick (the switcher): advances the timer to frameNs; prev / now = remaining
// seconds before and after this tick (both the same when nothing can fire). false: no countdown here.
bool TitleTimerAdvance(obs_source_t *s, uint64_t frameNs, double &prev, double &now);

// Animation: in = play the in animation (shown), false = the out animation (stays on air, invisible).
void TitleShow(obs_source_t *s, bool in);
bool TitleShown(obs_source_t *s);
uint32_t TitleOutMs(obs_source_t *s); // length of the out animation, 0 = none (a CUT)
// New text (smooth change on air). subtitle nullptr = keep it.
bool TitleSetText(obs_source_t *s, const std::string &title, const std::string *subtitle);

struct TitleTemplate {
	const char *id;
	const char *name; // English, translated by the program (context "Titles")
};
const std::vector<TitleTemplate> &TitleTemplates();
// the template's style into the settings (texts are kept); unknown id: nothing
void ApplyTitleTemplate(obs_data_t *settings, const std::string &id);

} // namespace myobs
