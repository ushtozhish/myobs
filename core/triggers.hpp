// MyOBS triggers: actions that run by themselves when an input goes on or off air.
//
// Event of an input: it goes on air (OnAir) or off air (OffAir) - at the CUT frame, or at the
// start of a FADE, so automation runs together with the picture; its video (a clip) reached its end
// (VideoEnded, on the engine tick the clip reports «ended»; a looping clip never ends); its timer
// (a «Титр» / «Таймер» input with {timer}, titles.hpp) reached zero (TimerZero) or has `seconds` left
// (TimerLeft) - on the very switcher tick the timer crosses it, so «at zero: CUT» is frame-exact.
// Actions (each with «через» = delay before it starts):
//   Volume     - moves the fader of an input (this one or any other; the real fader the operator
//                sees, AudioBus::RampVolume): off (−∞), a level in dB, or «как было» (back to where the
//                fader was before the first trigger moved it), reached «за» rampSec; «из тишины»
//                starts from −∞.
//   GoOnAir    - put an input on air: CUT, FADE / Merge of transitionMs, or stinger 1 / 2
//                (airTransition; Auto = old projects: FADE if transitionMs, else CUT).
//   ShowScreen - show an input on a screen output (handled by the program, see Switcher).
//   Overlay    - put an input (this one or any other) into overlay channel 1..4 and show it, or hide
//                the channel (its own transition, see Switcher::SetOverlayTransition).
//   Record     - the program recording starts / stops, or the target input's own recording
//                (handled by the program, see Switcher::SetRecordHandler).
//   SendToGuest- what the call input in the target gets back as its return feed: the picture
//                (program / program without overlays / preview / multiview / an input / none) and the
//                sound (a bus, none, or as it is) - handled by the program (Switcher::SetGuestHandler),
//                engine side core/calls.hpp (Calls::ApplyGuestFeed).
//   Route      - «Маршрут звука»: the target input's sound to bus `bus` on / off (routeOn), like the
//                M / A / B buttons; the program is told (Switcher::SetRouteHandler) to save and show it.
//   Layer      - a layer of the target input (layers.hpp) on / off / toggle, with the layer's own
//                transition.
#pragma once

#include <obs.h>

#include "calls.hpp"

#include <string>
#include <vector>

namespace myobs {

// Zoom inputs (zoombridge.hpp, app/zoom_ui.hpp; vMix OnZoomActiveSpeaker...): the input's participant
// became the active speaker (ZoomSpeaker), raised a hand (ZoomHand), joined (ZoomJoined) or left the
// meeting (ZoomLeft).
enum class TriggerEvent { OnAir, OffAir, VideoEnded, TimerZero, TimerLeft, ZoomSpeaker, ZoomHand, ZoomJoined, ZoomLeft };
constexpr int kTriggerEvents = 9;

struct TriggerAction {
	enum class Kind { Volume, GoOnAir, ShowScreen, Overlay, Record, SendToGuest, Route, Layer } kind = Kind::Volume;
	obs_source_t *target = nullptr; // input acted on; nullptr = the trigger's own input
	enum class Level { Off, Db, Restore } level = Level::Off;
	double db = 0.0;
	bool fromSilence = false;
	double rampSec = 1.0;
	double delaySec = 0.0;
	uint32_t transitionMs = 0; // GoOnAir: 0 = CUT
	// Default: the input's own «go to air» transition, else the program's default (Switcher::Take)
	enum class AirTransition { Auto = 0, Cut, Fade, Merge, Stinger1, Stinger2, Default } airTransition = AirTransition::Auto;
	std::string screen;        // ShowScreen
	int overlayChannel = 0;    // Overlay: channel 0..3
	bool overlayShow = true;   // Overlay: show the target in the channel / hide the channel
	enum class RecordOp { ProgramStart, ProgramStop, InputStart, InputStop } recordOp = RecordOp::ProgramStart;
	ReturnVideo guestVideo = ReturnVideo::Program; // SendToGuest: the picture
	obs_source_t *guestInput = nullptr;            // SendToGuest: the input for ReturnVideo::Input
	int guestBus = kGuestBusKeep;                  // SendToGuest: bus 0..5, kGuestBusNone, kGuestBusKeep
	int bus = 0;                                   // Route: bus 0..5 (0 = Мастер)
	bool routeOn = true;                           // Route: on / off
	int layer = 0;                                 // Layer: slot 0..kMaxLayers-1 of the target input
	enum class LayerOp { Off = 0, On = 1, Toggle = 2 } layerOp = LayerOp::Toggle; // Layer: what happens
};

struct Trigger {
	TriggerEvent event = TriggerEvent::OnAir;
	std::vector<TriggerAction> actions;
	int seconds = 10; // TimerLeft: fires when this many seconds are left
};

} // namespace myobs
