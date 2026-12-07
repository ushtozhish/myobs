// Presentations (.pptx, .ppt, .pptm, .ppsx, .odp, .key not) shown by the «PDF» input: MyOBS turns them into a PDF
// with what this computer has - PowerPoint (exact, through its own automation) or LibreOffice (free, close) -
// and the PDF input shows the pages. Animations and transitions inside the slides are not kept: a page per
// slide, as when printing.
#pragma once

#include <cstdint>
#include <string>

namespace myobs::slides {

enum class Converter { None, PowerPoint, LibreOffice };

struct Converters {
	bool powerPoint = false;
	std::string libreOffice; // soffice.exe, empty when not installed
};

/* what this computer can convert with (registry, Program Files) */
Converters Find();

/* a presentation's extension (lower case, without the dot) MyOBS takes */
bool IsPresentation(const std::string &path);

struct Result {
	bool ok = false;
	Converter used = Converter::None;
	std::string error; // "no converter", "timeout", the converter's own words
};

/* `input` (UTF-8 path) → `pdf` (UTF-8 path, written whole or not at all); PowerPoint first, then LibreOffice;
 * `prefer` LibreOffice skips PowerPoint (tests). Blocks up to `timeoutMs`: call from a worker thread. */
Result Convert(const std::string &input, const std::string &pdf, int timeoutMs = 180000, bool preferLibreOffice = false);

/* the file's change time (100 ns, Windows file time; 0 if not there): the PDF is made again when it changes */
int64_t Stamp(const std::string &path);

/* where the PDF of a presentation is kept: `cacheDir`/<name>-<hash of path, size, time>.pdf */
std::string CachedPdf(const std::string &cacheDir, const std::string &input);

} // namespace myobs::slides
