// The project's picture (Settings → «Проект»): canvas size, frame rate, «Вертикальный», the default
// «Картинка в кадре» of new inputs, and the start mode of the NDI / SRT outputs. No Qt and no engine:
// the program and the automatic tests use the same code.
//
// One format per project: the size and the frame rate are the project's (keys video/...), applied when
// the engine starts (the program restarts after the operator confirms). Frame rates are exact fractions:
// 29.97 = 30000/1001, never 29.97 as a double.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace myobs::projfmt {

struct Rate {
	const char *title; // as shown: «29.97»
	uint32_t num, den;
};

// every frame rate the project can have, in the order of the list
inline const std::vector<Rate> &Rates()
{
	static const std::vector<Rate> list = {{"23.976", 24000, 1001}, {"24", 24, 1},	   {"25", 25, 1},
					       {"29.97", 30000, 1001},  {"30", 30, 1},	   {"48", 48, 1},
					       {"50", 50, 1},		{"59.94", 60000, 1001}, {"60", 60, 1}};
	return list;
}

inline bool SameRate(uint32_t n1, uint32_t d1, uint32_t n2, uint32_t d2)
{
	return (uint64_t)n1 * d2 == (uint64_t)n2 * d1;
}

// the list entry of a rate (-1: not in the list)
inline int RateIndex(uint32_t num, uint32_t den)
{
	for (size_t i = 0; i < Rates().size(); i++)
		if (SameRate(Rates()[i].num, Rates()[i].den, num, den))
			return (int)i;
	return -1;
}

// a rate typed or saved as a number (29.97, 59.94, 23.976 or 25): the exact fraction. NTSC rates
// (N*1000/1001) are recognised within 0.01; anything else is rounded to whole frames.
inline Rate RateFromNumber(double fps)
{
	for (const Rate &r : Rates())
		if (std::fabs((double)r.num / r.den - fps) < 0.01)
			return r;
	const uint32_t whole = (uint32_t)std::clamp(std::lround(fps), 1L, 240L);
	return {"", whole, 1};
}

// one frame in exact seconds
inline double FrameSeconds(uint32_t num, uint32_t den)
{
	return num ? (double)den / num : 0.0;
}

struct Format {
	uint32_t width = 1920, height = 1080;
	uint32_t fpsNum = 50, fpsDen = 1;
	bool Vertical() const { return height > width; }
	double Fps() const { return fpsDen ? (double)fpsNum / fpsDen : 0.0; }
};

// «Вертикальный»: width and height change places (any size)
inline Format Turned(Format f)
{
	std::swap(f.width, f.height);
	return f;
}

// the format with its orientation set (vertical: taller than wide)
inline Format Oriented(Format f, bool vertical)
{
	if (f.Vertical() != vertical && f.width != f.height)
		std::swap(f.width, f.height);
	return f;
}

// Reads the project's format. get(key) gives the number saved under the key, or nothing.
// Older projects saved only video/fps (whole frames): read as the exact rate.
template <class Get> Format ReadFormat(Get get)
{
	Format f;
	if (auto w = get("video/width"))
		f.width = (uint32_t)std::clamp(*w, 16.0, 16384.0);
	if (auto h = get("video/height"))
		f.height = (uint32_t)std::clamp(*h, 16.0, 16384.0);
	auto num = get("video/fpsNum");
	auto den = get("video/fpsDen");
	if (num && *num >= 1.0) {
		f.fpsNum = (uint32_t)*num;
		f.fpsDen = den && *den >= 1.0 ? (uint32_t)*den : 1u;
	} else if (auto fps = get("video/fps")) {
		const Rate r = RateFromNumber(*fps);
		f.fpsNum = r.num;
		f.fpsDen = r.den;
	}
	return f;
}

// Writes the format. set(key, number).
template <class Set> void WriteFormat(const Format &f, Set set)
{
	set("video/width", (double)f.width);
	set("video/height", (double)f.height);
	set("video/fpsNum", (double)f.fpsNum);
	set("video/fpsDen", (double)f.fpsDen);
	set("video/fps", std::floor(f.Fps() + 0.5)); /* older versions read this */
}

// ---- «Вписывание по умолчанию»: «Картинка в кадре» of a new input (Switcher::kFitKey) ----

inline const std::vector<std::string> &FitModes()
{
	static const std::vector<std::string> m = {"fit", "fill", "stretch"};
	return m;
}

inline std::string ValidFit(const std::string &fit)
{
	return std::find(FitModes().begin(), FitModes().end(), fit) != FitModes().end() ? fit : std::string("fit");
}

constexpr const char *kDefaultFitKey = "video/defaultFit";

// ---- a new canvas size: where the things placed in canvas pixels go ----
//
// Every input is fitted into the whole canvas again (its «Картинка в кадре»), so a picture in the
// centre stays in the centre. What was placed by hand in canvas pixels (a layer's or the base picture's
// position and crop) keeps its place RELATIVE to the canvas: x by the width, y by the height
// (a layer in the right third stays in the right third). «Centre» (x, y < 0) stays the centre.

inline float MapPos(float x, uint32_t fromW, uint32_t toW) // x by the width, y by the height
{
	return x < 0.0f || !fromW ? x : x * (float)toW / (float)fromW;
}

inline int MapCrop(int px, uint32_t from, uint32_t to)
{
	return px <= 0 || !from ? px : (int)std::lround((double)px * to / from);
}

// ---- NDI / SRT outputs: when an output starts («Запуск») ----

enum class StartMode {
	Manual = 0,     // «Вручную»: the Start / Stop button (and the commands)
	WithProgram = 1, // «При запуске MyOBS» (formerly the check box «С программой»)
	WithLive = 2,   // «Вместе с «Эфиром»»: starts and stops with «● Эфир»
	WithRecord = 3, // «Вместе с «Записью»»: starts and stops with «● Запись»
};

inline const char *StartModeKey(StartMode m)
{
	switch (m) {
	case StartMode::WithProgram:
		return "program";
	case StartMode::WithLive:
		return "live";
	case StartMode::WithRecord:
		return "record";
	default:
		return "manual";
	}
}

// the saved mode; older settings had only the flag «autostart» (= with the program)
inline StartMode StartModeFrom(const std::string &key, bool legacyAutostart)
{
	if (key == "program")
		return StartMode::WithProgram;
	if (key == "live")
		return StartMode::WithLive;
	if (key == "record")
		return StartMode::WithRecord;
	if (key == "manual")
		return StartMode::Manual;
	return legacyAutostart ? StartMode::WithProgram : StartMode::Manual;
}

enum class ShowEvent { ProgramStarted, LiveStarted, LiveStopped, RecordStarted, RecordStopped };

// what an event does to an output of this mode: +1 start it, -1 stop it, 0 nothing
inline int StartAction(StartMode m, ShowEvent e)
{
	switch (m) {
	case StartMode::WithProgram:
		return e == ShowEvent::ProgramStarted ? 1 : 0;
	case StartMode::WithLive:
		return e == ShowEvent::LiveStarted ? 1 : e == ShowEvent::LiveStopped ? -1 : 0;
	case StartMode::WithRecord:
		return e == ShowEvent::RecordStarted ? 1 : e == ShowEvent::RecordStopped ? -1 : 0;
	default:
		return 0;
	}
}

// Live / recording on or off (polled): the events since the last call
class ShowEvents {
public:
	std::vector<ShowEvent> Update(bool live, bool recording)
	{
		std::vector<ShowEvent> out;
		if (live != live_)
			out.push_back(live ? ShowEvent::LiveStarted : ShowEvent::LiveStopped);
		if (recording != recording_)
			out.push_back(recording ? ShowEvent::RecordStarted : ShowEvent::RecordStopped);
		live_ = live;
		recording_ = recording;
		return out;
	}

private:
	bool live_ = false, recording_ = false;
};

} // namespace myobs::projfmt
