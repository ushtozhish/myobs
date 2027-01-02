// MyOBS «3D студия» input (like vMix Virtual Set): a «Пустой» input (blank.hpp) with a studio template.
//
// The template puts the input's layers into a small 3D set seen through a virtual camera:
//   layer 1      - the background (any input: a picture or a video of a studio); empty = a built-in look
//   layers 2..5  - the screens of the template (1 to 4), each a frame in perspective with its bezel and,
//                  near the floor, a reflection
//   layer 6      - the presenter (a keyed camera, «AI: человек» or chroma): in front of the set
//   layer 7      - the desk, in front of the presenter: any input (a PNG of a desk); empty = a photo set's own desk
//   layers 8..10 - flat graphics over everything (lower thirds, a logo): they do not move with the camera
// The layers themselves are the input's ordinary layers («Слои»: the input, colour, key, on / off with its
// fade, sound with the host); their own move / scale / crop are used only by the flat layers 8..10. Where
// the background, each screen, the presenter and the desk stand in the set (left / right, up / down, depth,
// size, turn) is the studio's own setting (StudioExtras: bg*, obj[]), set in «Слои» and «Настроить студию».
//
// The camera has angles: 0 = the wide shot of the whole set, 1..N = screen N filling the frame (the camera
// turns to face an angled screen), N+1 = the presenter (upper body). It flies between them in Cut / Fast /
// Medium / Slow (an ease in-out with a short pull back between two screens), like vMix's F / M / S / C.
//
// World units: at the wide shot the plane z = 0 is exactly the frame (16 x 9 for a 16:9 canvas), the camera
// at (0, 0, 10) looking to -z, x to the right, y up.
#pragma once

#include <obs.h>

#include <cstdint>
#include <string>
#include <vector>

namespace myobs {

constexpr int kStudioBgSlot = 0, kStudioScreenSlot = 1, kStudioMaxScreens = 4, kStudioPresenterSlot = 5, kStudioDeskSlot = 6,
	      kStudioOverlaySlot = 7;
constexpr int kStudioLooks = 12; // built-in backgrounds: blue, dark, warm, neon, news, breaking news, sports arena, stadium, talk show, business, night city, weather

int StudioTemplateCount();
const char *StudioTemplateId(int t);   // "one", "two", "three", "four", "news"
const char *StudioTemplateName(int t); // English (shown through TrCore)
int StudioTemplateIndex(const std::string &id); // -1: not a studio
// a photo set (a studio picture with its desk and screens, folders of studio-sets): not 3D, the camera zooms into it
bool StudioIsPhotoSet(int t);
// where the operator's own photo sets live (%LOCALAPPDATA%/MyOBS/studio-sets/; "" where there is none)
std::string StudioUserSetsDir();
// the set folders read again (after a set was added): how many new ones are now templates
int StudioReloadSets();
int StudioScreens(int t);
int StudioAngleCount(int t); // the wide shot, the screens, the presenter
std::string StudioAngleName(int t, int angle); // "Wide", "Screen 1", "Presenter"
const char *StudioLookName(int look);
// the layer slot's role in a studio (English): "Background", "Screen 1", "Presenter", "Desk", "Graphics" ("" = unused)
std::string StudioSlotRole(int t, int slot);
// the studio object a layer slot places (StudioExtras::obj index: screens 0..3, presenter 4, desk 5);
// -1: the background (its own bg* settings) or a slot that is no object (graphics, unused)
int StudioSlotObject(int t, int slot);

// an angle from a command's word: wide | 0, 1..N | screenN, presenter | p, next, prev (current = the angle now); -1 = none
int StudioAngleFromText(int t, const std::string &text, int current);

enum class StudioSpeed { Cut = 0, Fast = 1, Medium = 2, Slow = 3 };
uint32_t StudioSpeedMs(StudioSpeed s);
bool StudioSpeedFromName(const std::string &name, StudioSpeed &out); // cut|fast|medium|slow (and c f m s)

constexpr int kStudioMaxAngles = kStudioMaxScreens + 2; // the wide shot, up to 4 screens, the presenter
// The operator's corrections («Настроить студию»), saved with the input:
//  - the end point of each angle: moved along the camera's own axes (right, up, forward = closer) and turned;
//    an angle on a screen left untouched still ends pixel for pixel on its source
//  - each screen (0..3) and the presenter (4): moved (world units), scaled, turned (degrees)
//  - the reflections: strength, length (part of the screen mirrored), gap (further from the screen), fade
struct StudioCamOffset {
	double dx = 0, dy = 0, dz = 0, yaw = 0;
};
struct StudioObjOffset {
	double dx = 0, dy = 0, dz = 0, scale = 1.0, rot = 0;
};
struct StudioExtras {
	StudioCamOffset cam[kStudioMaxAngles];
	StudioObjOffset obj[kStudioMaxScreens + 2]; // 0..3 screens, 4 the presenter, 5 a photo set's desk
	double reflStrength = 0.24, reflLength = 0.45, reflGap = 0.0, reflFade = 2.0;
	// the background (built-in look or an input): brightness and saturation (1 = as is), hue turn (degrees),
	// size (1 = as is) and shift (fractions of its width / height; + right / up)
	double bgBright = 1.0, bgSat = 1.0, bgHue = 0.0, bgZoom = 1.0, bgX = 0.0, bgY = 0.0;
	// a photo set's desk: shown or not, its brightness (1 = as is); its place and size are obj[kStudioDeskObj]
	bool deskOn = true;
	double deskBright = 1.0;
};
constexpr int kStudioDeskObj = kStudioMaxScreens + 1;
// what the camera showed last: for the editor's handles (objects in world units)
struct StudioViewObject {
	int id; // 0..3 screens, 4 the presenter, 5 the desk (kStudioDeskObj)
	double x, y, z, w, h, rot;
};
struct StudioView {
	uint32_t w = 0, h = 0;
	double cam[4] = {0, 0, 10, 0}; // x, y, z, yaw
	std::vector<StudioViewObject> objects;
};
bool StudioViewProject(const StudioView &v, double x, double y, double z, double &px, double &py);

struct StudioState; // the camera and the textures of one studio input (blank.cpp holds it)
StudioState *StudioCreate();
void StudioDestroy(StudioState *s); // inside the graphics context
void StudioSetLook(StudioState *s, int tmpl, int look, bool reflections, bool flat = false); // flat: straight screens
void StudioSetExtras(StudioState *s, const StudioExtras &x);
void StudioSetName(StudioState *s, const std::string &inputName); // its line in «Аналитика» (GPU cost)
bool StudioLastView(StudioState *s, StudioView &v);
void StudioSetAngle(StudioState *s, int angle, uint32_t ms);
int StudioTargetAngle(const StudioState *s);
bool StudioMoving(const StudioState *s);
// draws the set into `target` (begun here at w x h, linear 16-bit float, premultiplied): the layers of `layers`
// (the blank's own scene, slots from the items' private "myobs_slot") through the camera. Graphics thread.
void StudioRender(StudioState *s, obs_scene_t *layers, gs_texrender_t *target, uint32_t w, uint32_t h);

// the camera of a world point at an angle (tests): pixel of the point (x, y, z) on a w x h canvas
bool StudioProject(int tmpl, int angle, double x, double y, double z, uint32_t w, uint32_t h, double &px, double &py);
// the centre of screen n (1..) of a template in world units
bool StudioScreenCentre(int tmpl, int screen, double &x, double &y, double &z);

} // namespace myobs
