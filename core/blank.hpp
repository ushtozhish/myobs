// MyOBS «Пустой» input (like vMix Blank): a transparent canvas of its own size that layers are put into.
//
// Settings: "canvas" = "project" (the project's size, default) | "1920x1080" | "1080x1920" | "1080x1080" |
// "3840x2160" | "custom" ("width" x "height"); "background" = "transparent" (default) | "color" ("color":
// 0xAABBGGRR with its opacity in the alpha byte).
// Its picture is its own canvas: the background, then its layers (an inner scene of the canvas's size, filled
// by the Switcher - layers.hpp), drawn into a texture of the canvas's size, so a layer ends at the canvas's
// edge. In the input's scene the canvas is fitted into the project like any picture («Картинка в кадре»).
#pragma once

#include <obs.h>

#include <cstdint>

namespace myobs {

constexpr const char *kBlankSourceId = "myobs_blank";

void RegisterBlankSource(); // once, after obs_startup (Switcher does it)
bool IsBlank(obs_source_t *source);
// the scene the blank's layers go into (canvas px); nullptr for any other source. Not referenced.
obs_scene_t *BlankScene(obs_source_t *source);
// the canvas size (the project's size for "project")
void BlankCanvas(obs_source_t *source, uint32_t &w, uint32_t &h);

// «3D студия» (studio.hpp): a blank whose setting "studio" names a template ("studio_look", "studio_reflect").
bool IsStudio(obs_source_t *source);
int StudioTemplateOf(obs_source_t *source); // -1: not a studio
// the camera flies to an angle (0 wide, 1..N screens, N+1 presenter) in ms (0 = cut); false: not a studio / no such angle
bool SetStudioAngle(obs_source_t *source, int angle, uint32_t ms);
int StudioAngleOf(obs_source_t *source); // the angle the camera is at or flying to; -1: not a studio
bool StudioCameraMoving(obs_source_t *source);
// what the studio's camera showed last (the editor's handles); the corrections live in the input's settings:
// studio_cam<angle>_dx|dy|dz|yaw, studio_obj<0..4>_dx|dy|dz|scale|rot, studio_refl_strength|length|gap|fade
struct StudioView;
bool StudioViewOf(obs_source_t *source, StudioView &v);

} // namespace myobs
