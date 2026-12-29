// MyOBS input layers (like vMix): an input can show up to kMaxLayers other inputs over its own
// picture - alpha graphics, PNG, MOV with alpha, a browser page, a title over a video.
//
// Each input is a libobs scene (Switcher). Item 0 is the input itself; every filled layer slot adds
// one scene item above it, in slot order (slot 1 lowest, 10 on top). The item holds a small source of
// ours («myobs_layer») that draws the layer input's own scene (its picture with its own layers and
// grade) with an opacity, and fades it in and out when the layer is switched (transition per layer).
// The scene item gives position, scale, rotation and crop. So the composed input is one picture
// everywhere: Program, Preview, tiles, multiview, screens, recordings.
//
// Geometry (canvas pixels): x, y = the centre of the layer as drawn; scale x / y; rotation in degrees
// around that centre; crop in pixels of the layer's own picture (canvas size), left / top / right /
// bottom. Default: the whole canvas over the whole canvas.
//
// Recursion: an input cannot be a layer of itself, nor of an input it contains (directly or through
// layers of layers) - refused by Switcher::SetLayer.
// Sound: a layer with «sound» on, while visible, sounds together with its host input - its Automix
// follows the host's picture on air (AudioBus::SetSoundFollowers).
#pragma once

#include <obs.h>

#include <cstdint>

namespace myobs {

constexpr int kMaxLayers = 10;
constexpr const char *kLayerSourceId = "myobs_layer";

struct LayerSpec {
	obs_source_t *input = nullptr; // the input shown (nullptr = empty slot); not referenced
	bool visible = true;
	float x = -1.0f, y = -1.0f;    // centre in canvas px; < 0 = canvas centre
	float scaleX = 1.0f, scaleY = 1.0f;
	float rotation = 0.0f;         // degrees, clockwise
	int cropL = 0, cropT = 0, cropR = 0, cropB = 0;
	float opacity = 1.0f;          // 0..1
	bool sound = true;             // its sound goes with the host input
	enum class Transition { Cut = 0, Fade = 1 } transition = Transition::Fade;
	uint32_t ms = 300;             // fade length
	bool flipH = false, flipV = false; // mirror (the base picture only, Switcher::SetBase)
	int level = 0; // the base picture only: how many layer slots lie under it (0 = under all layers,
	               // 2 = slots 1 and 2 under the input's own picture - a background under a keyed clip)
	// the base picture: no move, scale, turn, crop or mirror (opacity apart)
	bool IsIdentityTransform() const
	{
		return x < 0 && y < 0 && scaleX == 1.0f && scaleY == 1.0f && rotation == 0.0f && !cropL && !cropT && !cropR && !cropB &&
		       !flipH && !flipV;
	}
};

// The base picture of an input (the input itself, under its layers) can be transformed like a layer:
// position, scale, rotation, crop (canvas px of the picture as fitted by «Картинка в кадре»: fit / fill /
// stretch first, the transform on top), opacity and mirror H / V. Its opacity is a filter of ours on the
// input source («myobs_base_opacity»), added only while < 100 %.
constexpr const char *kBaseOpacityFilterId = "myobs_base_opacity";
void RegisterBaseOpacityFilter();
obs_source_t *CreateBaseOpacityFilter();
void BaseOpacitySet(obs_source_t *filter, float opacity);

void RegisterLayerSource(); // once, after obs_startup (Switcher does it)

// The layer source (engine side; the Switcher uses these).
obs_source_t *CreateLayerSource(obs_source_t *content); // content: the layer input's scene
void LayerSourceSet(obs_source_t *layer, float opacity, bool visible, uint32_t fadeMs, bool animate);
float LayerSourceAlpha(obs_source_t *layer); // the opacity applied now (fades included)

} // namespace myobs
