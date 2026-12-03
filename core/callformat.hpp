// MyOBS calls: the picture format of a guest («Формат гостя»).
//
// A guest on a phone may turn it at any moment; his picture then changes from 16:9 to 9:16. The
// program asks the guest's page for the chosen format (guest link: VDO.Ninja sender parameters
// &aspectratio, &forcelandscape / &forceportrait, &welcome with a hint in the guest's language) and,
// whatever arrives, brings the call's picture to that format itself: the filter "myobs_call_format"
// on the call input always gives the same size (fill = centre crop, fit = black bars), so a turned
// phone never changes the input's size, never re-creates the source and never shows a black frame
// (while the guest's picture changes size the last picture is drawn).
//
// It also applies the rotation the guest's page asks its viewers for (VDO.Ninja data message
// rotate_video: &forcelandscape on a phone whose screen is locked in portrait sends a portrait
// camera picture and asks for 90 / 270 degrees).
//
// Saved with the call input's own settings: myobs_guest_format (GuestFormat), myobs_guest_fit
// (GuestFit), myobs_guest_lang ("en" / "ru" / "kk"; empty = the program's language).
#pragma once

#include <obs.h>

#include <cstdint>
#include <string>
#include <vector>

namespace myobs {

enum class GuestFormat { Project = 0, Wide = 1, Tall = 2, Classic = 3, Square = 4, Any = 5 }; // 16:9, 9:16, 4:3, 1:1
constexpr int kGuestFormatCount = 6;
enum class GuestFit { Fill = 0, Fit = 1 };
enum class GuestMismatch { None = 0, HoldsPortrait = 1, HoldsLandscape = 2, OtherShape = 3 };

constexpr const char *kCallFormatFilterId = "myobs_call_format";

/* width / height the guest must send; 0 = any (GuestFormat::Any or no canvas) */
double GuestAspect(GuestFormat format, uint32_t canvasW, uint32_t canvasH);
/* size of the call's picture: the format's largest frame inside the canvas (Project = the canvas);
 * Any = the guest's own (rotated) size. Even numbers. */
void GuestFrameSize(GuestFormat format, uint32_t canvasW, uint32_t canvasH, uint32_t guestW, uint32_t guestH,
		    uint32_t *w, uint32_t *h);

/* where a guest picture (already rotated: w x h) goes in a frame dstW x dstH:
 * source rectangle (pixels of the rotated picture) -> destination rectangle */
struct FitGeometry {
	double sx = 0, sy = 0, sw = 0, sh = 0;
	double dx = 0, dy = 0, dw = 0, dh = 0;
};
FitGeometry FitFrame(uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH, GuestFit fit);

/* CPU reference of the filter (tests): RGBA8 picture srcW x srcH, turned clockwise by `rotation`
 * (0/90/180/270, as VDO.Ninja's viewer does), brought into dstW x dstH; bars are transparent black.
 * Nearest pixel. */
std::vector<uint8_t> FitPictureCpu(const uint8_t *src, uint32_t srcW, uint32_t srcH, uint32_t stride, int rotation,
				   uint32_t dstW, uint32_t dstH, GuestFit fit);

/* does the guest's picture (decoded w x h, page rotation) match the format? */
GuestMismatch FormatMismatch(uint32_t guestW, uint32_t guestH, int rotation, double aspect);

/* the guest link's part for the format: "&aspectratio=1.777778&forcelandscape&welcome=..." (lang: "en",
 * "ru", "kk"; RU also asks VDO.Ninja's page in Russian with &ln=ru). Empty for Any. */
std::string GuestFormatLinkParams(GuestFormat format, uint32_t canvasW, uint32_t canvasH, const std::string &lang);
/* the hint the guest sees on his page (UTF-8), empty if none: «hold the phone horizontally» */
std::string GuestHint(GuestFormat format, uint32_t canvasW, uint32_t canvasH, const std::string &lang);
const char *GuestFormatName(GuestFormat format); // "project", "16:9", "9:16", "4:3", "1:1", "any"
int GuestFormatFromText(const std::string &text); // the names above (and "16x9", "landscape"...), -1 unknown

/* per call input (its settings); applying installs / updates the filter at once (also during a call) */
GuestFormat CallGuestFormat(obs_source_t *call);
GuestFit CallGuestFit(obs_source_t *call);
std::string CallGuestLanguage(obs_source_t *call); // "" = the program's language
void SetCallGuestFormat(obs_source_t *call, GuestFormat format, GuestFit fit);
void SetCallGuestLanguage(obs_source_t *call, const std::string &lang);
void ApplyGuestFormat(obs_source_t *call); // the filter follows the call's settings (add / load)
void SetDefaultGuestLanguage(const std::string &lang); // the program's language ("en" if never set)
std::string DefaultGuestLanguage();

/* rotation the guest's page asks for (0/90/180/270), from the call input (proc myobs_call_rotation) */
int CallGuestRotation(obs_source_t *call);
/* the call's guest picture against its format (status of the call: size and rotation) */
GuestMismatch CallFormatMismatch(obs_source_t *call);

void RegisterCallFormatFilter();
/* the filter's own counters (tests): pictures drawn from the last good frame while the guest's
 * picture had no size */
long long CallFormatHeldFrames(obs_source_t *call);

} // namespace myobs
