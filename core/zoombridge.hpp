// MyOBS Zoom inputs and the return feed into the meeting (engine side; the bridge client:
// zoomclient.hpp, the protocol: bridges/zoom/include/myobs_zoom_ipc.h).
//
// Input «Zoom» (source "myobs_zoom_source", async video + audio): one participant of the meeting -
// his clean picture (up to 1080p, as Zoom gives it) and his own sound (isolated), or the meeting's
// mixed sound, or none. Settings: "participant" (a name; "" = the first participant nobody shows yet,
// then kept; zoom::kSpeaker = the active speaker), "audio" (isolated | mixed | none), "resolution"
// (360 | 720 | 1080). The picture and sound come from the bridge through the input's shared memory,
// read on a thread of the input (no extra latency: the frame goes out as it arrives).
//
// Return feed (vMix: one per meeting): our camera and microphone in the meeting are
//   * picture: the program, the program without overlays, the preview, the multiview, an input or
//     nothing (Calls::ResolveFeed, the same choice as a call's return), drawn by its own view at the
//     size the meeting asks for (I420);
//   * sound: the audio router's sink kZoomSinkId - the buses the mixer sends to «Zoom» (a bus
//     destination in the mixer, «все звонки» included). Mix-minus: the bus chosen in the Zoom window
//     loses the Zoom inputs (the program does it, app/zoom_ui.hpp).
#pragma once

#include <obs.h>

#include "calls.hpp"
#include "zoomclient.hpp"

#include <string>

namespace myobs {

class AudioBus;

constexpr const char *kZoomSourceId = "myobs_zoom_source";
constexpr const char *kZoomSinkId = "call:zoom"; // a «call» sink: the mixer lists it with the calls

void RegisterZoomSource(); // once, after obs_startup
bool IsZoom(obs_source_t *source);
int ZoomSlot(obs_source_t *source); // -1: not a Zoom input or no slot

struct ZoomInputStatus {
	bool zoom = false;      // a Zoom input
	bool linked = false;    // the bridge is there
	bool inMeeting = false;
	std::string target;     // as set ("" first free, zoom::kSpeaker, a name)
	std::string participant; // shown now
	uint32_t user = 0;
	bool talking = false, hand = false, video = false, muted = false;
	std::string state;      // the slot's state from the bridge: ok | no_video | waiting
	int width = 0, height = 0;
	long long frames = 0;   // pictures put out by this input
	zoom::AudioMode audio = zoom::AudioMode::Isolated;
	int resolution = 1080;
};
ZoomInputStatus ZoomStatus(obs_source_t *source);

/* settings of a Zoom input, applied at once */
void ZoomSetTarget(obs_source_t *source, const std::string &participant);
void ZoomSetAudio(obs_source_t *source, zoom::AudioMode audio);
void ZoomSetResolution(obs_source_t *source, int lines);

/* return feed */
struct ZoomReturnSpec {
	bool video = true;
	ReturnVideo source = ReturnVideo::Program;
	obs_source_t *input = nullptr; // ReturnVideo::Input (not referenced: held weakly)
};
void ZoomAttachAudio(AudioBus *bus); // the router gets the sink kZoomSinkId (once per router)
void ZoomDetachAudio();
void ZoomSetReturnSpec(const ZoomReturnSpec &spec);
ZoomReturnSpec ZoomGetReturnSpec();
bool ZoomReturnAudioWanted();   // a bus goes to the sink (or to all calls)
bool ZoomReturnVideoRunning();  // the return picture is being made
/* UI thread, ~2 Hz: starts / stops the return picture and sound with the meeting, tells the bridge */
void ZoomUpdate();
/* before obs_shutdown: the return view and the bridge */
void ZoomShutdown();

} // namespace myobs
