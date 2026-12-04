// MyOBS «Цвет» input (source "myobs_color"): a solid colour with its opacity, or a gradient (the titles'
// engine, gradient.hpp: linear, radial, diamond, conic, 2..8 stops with opacity, dithered on the GPU).
//
// Its size is always the project's format (like the other inputs), so it fills the frame as a background
// for layers, in overlays, on screens and in NDI.
// Settings: "mode" = "solid" (default) | "gradient"; "color" = 0xAABBGGRR (the solid colour, its opacity in
// the alpha byte); the gradient's grad_* (gradient.hpp). Inputs «Цвет» of older projects (OBS's
// color_source_v3: "color", "width", "height") open as the same solid colour.
#pragma once

#include "gradient.hpp"

#include <obs.h>

#include <cstdint>
#include <string>
#include <vector>

namespace myobs {

constexpr const char *kColorSourceId = "myobs_color";

void RegisterColorSource(); // once, after obs_startup (Switcher does it)
bool IsColorSource(obs_source_t *source);

enum class ColorMode { Solid = 0, Gradient = 1 };
struct ColorFill {
	ColorMode mode = ColorMode::Solid;
	uint32_t color = 0xFF000000; // 0xAABBGGRR
	Gradient gradient;           // always 2..8 stops (made from the colour when none are saved)
};
ColorFill ReadColorFill(obs_data_t *settings);
void WriteColorFill(obs_data_t *settings, const ColorFill &fill);

// The gradient a new «Градиент» starts with: the colour at the top to a darker one at the bottom.
Gradient DefaultColorGradient(uint32_t color);

// Ready-made gradients («Сверху вниз», «Виньетка», «Диагональ»): the geometry of the preset with the
// colours of `from` (its first and last stop).
struct ColorPreset {
	const char *id;
	const char *name; // English, translated by the program (context "ColorInput")
};
const std::vector<ColorPreset> &ColorPresets();
Gradient ApplyColorPreset(const Gradient &from, const std::string &id);

// The CPU picture of the fill at pixel (x, y) of w x h, premultiplied RGBA 0..1 (sRGB values, no
// dithering): the editor's swatches and the tests.
void ColorFillAt(const ColorFill &fill, float x, float y, float w, float h, float out[4]);

} // namespace myobs
