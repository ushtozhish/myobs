// MyOBS gradients: one engine for the title's box (titles.hpp) and the «Цвет» input (colorsource.hpp).
//
// A gradient = a type (linear, radial, diamond, conic), an angle, a centre, a size and 2..8 colour stops
// with their opacity. The GPU draws it from a ramp texture of the stops (premultiplied, interpolated in
// sRGB values like the editor shows them) with dithering (no bands in 8 bits); the same maths runs on the
// CPU here for the editors' pictures and the tests.
//
// Settings: grad_type, grad_angle (deg), grad_cx / grad_cy (0..1 of the box), grad_scale (1 = the whole
// box), grad_stops [{pos 0..1, color 0xAABBGGRR}].
#pragma once

#include <obs.h>

#include <cstdint>
#include <string>
#include <vector>

namespace myobs {

enum class GradientType { Linear = 0, Radial = 1, Diamond = 2, Conic = 3 };
struct GradientStop {
	float pos = 0.0f;
	uint32_t color = 0xFF000000;
};
struct Gradient {
	GradientType type = GradientType::Linear;
	float angle = 0.0f;           // degrees: 0 = left to right, 90 = bottom to top (counter-clockwise)
	float cx = 0.5f, cy = 0.5f;   // centre, 0..1 of the box (x right, y down)
	float scale = 1.0f;           // linear: length (1 = across the box); radial / diamond: radius (1 = to the edges)
	std::vector<GradientStop> stops; // sorted by pos, 2..8
};
constexpr int kMaxGradientStops = 8;

// The settings above; fewer than 2 stops saved -> stops empty (the caller decides the colours).
Gradient ReadGradient(obs_data_t *settings);
void WriteGradient(obs_data_t *settings, const Gradient &g);
// position 0..1 in the gradient of the pixel (x, y) of a box w x h (pixels, y down)
float GradientT(const Gradient &g, float x, float y, float w, float h);
// n premultiplied RGBA floats (0..1, sRGB values) of the gradient from t = 0 to 1 into rgba (4 n)
void GradientRamp(const Gradient &g, int n, float *rgba);
// 0xAABBGGRR -> premultiplied RGBA floats (sRGB values), opacity multiplies the alpha
void PremulAbgr(uint32_t abgr, float opacity, float out[4]);

// ---- GPU ----
// HLSL of an effect that draws gradients: its uniforms (grad_mode, grad_center, grad_dir, grad_len,
// grad_angle, ramp_n, ramp) and
//   float4 GradientColor(float2 p, float2 uv, float2 size)
// p = the pixel in the box (px), uv = 0..1 of the box, size = the box (px); returns premultiplied sRGB
// values, dithered. Put it into the effect's text before the pixel shaders that call it.
extern const char *const kGradientShader;

// The ramp texture of one gradient and the effect's parameters (graphics thread only).
class GradientGpu {
public:
	// the ramp of g's stops (made again only when they change)
	void Update(const Gradient &g);
	// every parameter of kGradientShader (D3D11 draws only with all of them set); g nullptr = grad_mode -1
	// (the caller's solid colour), w x h = the box in px
	void SetParams(gs_effect_t *fx, const Gradient *g, float w, float h) const;
	bool Ready() const { return ramp_ != nullptr; }
	void Destroy();

private:
	gs_texture_t *ramp_ = nullptr;
	std::string sig_;
};

} // namespace myobs
