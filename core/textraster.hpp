// MyOBS text for the Title Designer: a text laid out in a box and drawn into a picture (CPU) with
// DirectWrite on Windows - smooth (grayscale anti-aliasing), kerning and ligatures of the font, font
// fallback (Kazakh ә ғ қ ң ө ұ ү һ і, Cyrillic, Latin), letter and line spacing, word wrap, alignment,
// smaller until it fits (shrink), CAPITALS. The engine puts the picture into a texture (titles.cpp).
// Elsewhere (Linux development builds) Rasterize returns false.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace myobs {
namespace textraster {

struct Style {
	std::string font = "Segoe UI";
	double size = 54.0; // px
	bool bold = false, italic = false;
	double letter = 0.0; // px added after each letter
	double line = 1.0;   // line height x
	int align = 0;       // 0 left, 1 centre, 2 right
	int valign = 0;      // 0 top, 1 middle, 2 bottom
	bool wrap = true, shrink = true, caps = false;
	uint32_t color = 0xFFFFFFFF; // 0xAABBGGRR
};

// one character (as the text was given, UTF-8 code points in order) in the picture, px
struct CharBox {
	float l = 0, t = 0, r = 0, b = 0;
	bool space = false; // white space (typewriter by words: a word ends here)
};

struct Result {
	int w = 0, h = 0;          // picture size = the box + 2 * margin
	int margin = 0;            // px around the box (overhanging letters)
	std::vector<uint8_t> bgra; // premultiplied B, G, R, A, rows top to bottom (w * 4 bytes each)
	float textLeft = 0, textTop = 0, textW = 0, textH = 0; // the laid out text in the box (px, box coordinates)
	float usedSize = 0;        // font size after shrink
	std::vector<CharBox> chars;
	int missing = 0;           // characters the font itself has no glyph for (fallback may still draw them)
};

bool Available();
// the font's em / (ascent + descent): a GDI size given as the cell height (obs-text, titles made before)
// is this times the em size DirectWrite draws; 1 when unknown
double EmPerCell(const std::string &font, bool bold);
// text (UTF-8) in a box boxW x boxH px
bool Rasterize(const std::string &utf8, const Style &style, double boxW, double boxH, Result &out);
// characters of the text the font has no glyph for (-1: the font is not installed or no DirectWrite)
int MissingGlyphs(const std::string &font, const std::string &utf8, bool bold = false);

} // namespace textraster
} // namespace myobs
