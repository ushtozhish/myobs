/* The «PDF» input in the program (plugins/myobs-pdf draws the pages): its page and page count, turning
 * pages from the tile (◀ 3 / 12 ▶) and by the commands pdf/next, pdf/prev, pdf/first, pdf/last, pdf/page
 * (hot keys, MIDI, OSC, triggers, a presentation clicker that sends Page Down / Page Up). */
#pragma once

#include "commands.hpp"
#include "switcher.hpp"

#include <obs.h>

#include <cmath>
#include <string>

namespace pdfui {

constexpr const char *kSourceId = "myobs_pdf";

inline bool IsPdf(obs_source_t *s)
{
	return s && std::string(obs_source_get_unversioned_id(s)) == kSourceId;
}

struct Info {
	int page = 0, count = 0;
	std::string error; /* "password", "file", "format" or empty */
};

inline Info Get(obs_source_t *s)
{
	Info r;
	if (!IsPdf(s))
		return r;
	calldata_t cd = {};
	if (proc_handler_call(obs_source_get_proc_handler(s), "pdf_info", &cd)) {
		r.page = (int)calldata_int(&cd, "page");
		r.count = (int)calldata_int(&cd, "count");
		const char *e = calldata_string(&cd, "error");
		r.error = e ? e : "";
	}
	calldata_free(&cd);
	return r;
}

inline bool Step(obs_source_t *s, int delta)
{
	if (!IsPdf(s))
		return false;
	calldata_t cd = {};
	calldata_set_int(&cd, "delta", delta);
	proc_handler_call(obs_source_get_proc_handler(s), "pdf_step", &cd);
	calldata_free(&cd);
	return true;
}

inline bool GoTo(obs_source_t *s, int page)
{
	if (!IsPdf(s))
		return false;
	calldata_t cd = {};
	calldata_set_int(&cd, "page", page);
	proc_handler_call(obs_source_get_proc_handler(s), "pdf_page", &cd);
	calldata_free(&cd);
	return true;
}

/* which PDF a command means: its number or name; none given - the PDF in Preview, else the one on air,
 * else the only PDF input */
inline obs_source_t *Find(myobs::Switcher *sw, const myobs::CommandArgs &a, size_t i)
{
	if (i < a.size()) {
		int idx = -1;
		if (a[i].isNumber)
			idx = (int)std::lround(a[i].number) - 1;
		else if (a[i].text == "preview")
			idx = sw->Preview();
		else if (a[i].text == "program")
			idx = sw->Program();
		else
			for (int k = 0; k < sw->InputCount(); k++)
				if (sw->InputName(k) == a[i].text)
					idx = k;
		obs_source_t *s = idx >= 0 && idx < sw->InputCount() ? sw->InputSource(idx) : nullptr;
		return IsPdf(s) ? s : nullptr;
	}
	for (int idx : {sw->Preview(), sw->Program()})
		if (idx >= 0 && idx < sw->InputCount() && IsPdf(sw->InputSource(idx)))
			return sw->InputSource(idx);
	obs_source_t *only = nullptr;
	for (int k = 0; k < sw->InputCount(); k++)
		if (IsPdf(sw->InputSource(k))) {
			if (only)
				return nullptr;
			only = sw->InputSource(k);
		}
	return only;
}

inline void RegisterCommands(myobs::Switcher *sw)
{
	myobs::CommandBus &bus = myobs::Commands();
	bus.Register("pdf/next", [sw](const myobs::CommandArgs &a) { return Step(Find(sw, a, 0), 1); });
	bus.Register("pdf/prev", [sw](const myobs::CommandArgs &a) { return Step(Find(sw, a, 0), -1); });
	bus.Register("pdf/first", [sw](const myobs::CommandArgs &a) { return GoTo(Find(sw, a, 0), 1); });
	bus.Register("pdf/last", [sw](const myobs::CommandArgs &a) { return GoTo(Find(sw, a, 0), 1000000); });
	bus.Register("pdf/page", [sw](const myobs::CommandArgs &a) {
		if (a.empty() || !a[0].isNumber)
			return false;
		return GoTo(Find(sw, a, 1), (int)std::lround(a[0].number));
	});
}

} // namespace pdfui
