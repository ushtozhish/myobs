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
//   OverlaysOff- «Убрать оверлеи»: every overlay channel (or the chosen ones, overlayMask) goes out with
//                its own out transition (vMix: OverlayInputAllOff / OverlayInputNOut).
//   Command    - «Команда»: any command of the command registry (commands.hpp) with its typed
//                parameters, so every command - also the ones added later - can be a trigger action
//                (vMix: Function + Input + Value). Input parameters are kept as the input itself
//                (valueInputs) and become its number when the action runs, «@self» = the trigger's own
//                input. The switcher hands the line to the program (Switcher::SetCommandHandler) after
//                the tick, outside its lock.
// Every action has «enabled» and its own delay; the actions of one event run in list order. With
// Trigger::chain the delays add up like vMix (each one after the one before), otherwise each counts
// from the event.
//
// Events (vMix): OnAir = OnTransitionIn (the transition to air starts; CUT: that frame), OnAirEnd = the
// transition in is finished; OffAir / OffAirEnd = the same for going out; VideoEnded = OnCompletion;
// PreviewIn / PreviewOut = the input came into / left Preview; GuestJoined / GuestLeft =
// OnVideoCallConnected / Disconnected (calls); OverlayIn / OverlayOut = the input shown in / taken off
// an overlay channel; Zoom and timers as before. Global events (no input, «Глобальные триггеры»):
// recording / stream started / stopped.
#pragma once

#include <obs.h>

#include "calls.hpp"

#include <functional>
#include <string>
#include <vector>

namespace myobs {

// Zoom inputs (zoombridge.hpp, app/zoom_ui.hpp; vMix OnZoomActiveSpeaker...): the input's participant
// became the active speaker (ZoomSpeaker), raised a hand (ZoomHand), joined (ZoomJoined) or left the
// meeting (ZoomLeft).
// The numbers are saved in projects: new events only at the end.
enum class TriggerEvent {
	OnAir, OffAir, VideoEnded, TimerZero, TimerLeft, ZoomSpeaker, ZoomHand, ZoomJoined, ZoomLeft,
	OnAirEnd, OffAirEnd, PreviewIn, PreviewOut, GuestJoined, GuestLeft, OverlayIn, OverlayOut,
	RecordStarted, RecordStopped, StreamStarted, StreamStopped,
	TitleIn,  // a title's In has played (it stands on air)
	TitleOut  // a title's Out has played (it is gone), or it was taken off air
};
constexpr int kTriggerEvents = 23;
// recording / stream: events of the program, not of an input («Глобальные триггеры»)
inline bool IsGlobalEvent(TriggerEvent e)
{
	return e == TriggerEvent::RecordStarted || e == TriggerEvent::RecordStopped || e == TriggerEvent::StreamStarted ||
	       e == TriggerEvent::StreamStopped;
}
// the word of the command «trigger» / «trigger/global» ("onair", "recordstart"...); "" = none (TimerLeft)
const char *TriggerEventWord(TriggerEvent e);
bool TriggerEventFromWord(const std::string &word, TriggerEvent &out); // also older words ("on", "off")

// «@self» in a command action's values: the trigger's own input
constexpr const char *kSelfInput = "@self";

struct TriggerAction {
	enum class Kind { Volume, GoOnAir, ShowScreen, Overlay, Record, SendToGuest, Route, Layer, Command, OverlaysOff } kind = Kind::Volume;
	bool enabled = true;                    // off: kept in the list, never runs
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
	uint32_t overlayMask = 0xF;             // OverlaysOff: channels taken off (bit 0 = channel 1), 0xF = all
	std::string command;                    // Command: name in the registry ("volume")
	std::vector<std::string> values;        // Command: parameter values in order ("" = left out)
	std::vector<obs_source_t *> valueInputs; // Command: value i is this input (its number when it runs)
};

// The command line a Command action runs: input values by the input's number now (indexOf: input ->
// index, -1 gone), «@self» = selfIndex. "" when an input is gone or «@self» has no input.
std::string ActionCommandLine(const TriggerAction &a, const std::function<int(obs_source_t *)> &indexOf, int selfIndex);
// short text of an action for lists / logs («volume 2 -6 2», «Sound: volume»)
std::string ActionSummary(const TriggerAction &a);

struct Trigger {
	TriggerEvent event = TriggerEvent::OnAir;
	std::vector<TriggerAction> actions;
	int seconds = 10; // TimerLeft: fires when this many seconds are left
	bool chain = false; // delays add up (vMix): each action waits for the one before plus its own delay
};

// Project file: the triggers as a JSON array; inputs = the inputs by their saved position (targets and
// input values are saved as positions). Older projects load: unknown keys are ignored, the «Запись»
// action becomes the command record/start|stop|input. FromJson drops an action whose input is gone.
std::string TriggersToJson(const std::vector<Trigger> &triggers, const std::vector<obs_source_t *> &inputs);
std::vector<Trigger> TriggersFromJson(const std::string &json, const std::vector<obs_source_t *> &inputs);

} // namespace myobs
