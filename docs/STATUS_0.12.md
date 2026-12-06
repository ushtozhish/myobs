# MyOBS 0.12.0 — status

Test build: GitHub release `test-build` (MyOBS-Setup.zip — installer, MyOBS-test-build.zip — without installing).
CI: every push to main builds, runs all engine tests and the demo runs (RU, 9:16, EN, KK, DPI 125 / 150 %,
1920×1080 / 1920×1200 at 100 / 125 %, 4K at 150 %); screenshots go to the branch `screenshots`.

## In 0.12 (waves of 05.12–07.12)

- Main window layout as designed on 05.12: resource line at the bottom, «Record» / «Live ▾» above PROGRAM,
  coloured overlay squares (right click — overlay in PREVIEW; a transition never takes it to air), «+ Sources ▴»
  in one column, the bottom strip of windows.
- Own keyer (core/keyer.*, app/key_ui.hpp): Chroma / Luma Key, despill with luma compensation, matte noise
  reduction, shrink / grow, edge blur, garbage / holdout Bezier masks in a pass of their own. GPU in 16-bit
  float = CPU reference (worst 1/255). Key before the colour grade; alpha reaches layers, overlays, MERGE, NDI.
- Virtual camera «MyOBS Camera»: Media Foundation (Windows 11) + DirectShow (Windows 10), placeholder when
  stopped, registration in the installer; sound through VB-CABLE with a resampler following the device's
  clock (30-minute test: drift < 0.05 ms).
- Clip: on-air mode and off-air rule independent; editing keys in PREVIEW; Space = play / pause,
  CUT = Ctrl+Space (stored «Space → cut» migrated once, `hotkeys/spaceIsClip`).
- Hot keys: arrows / Home / End / Page keys stay with a focused fader, knob, slider, list or canvas
  (`myobsNavKeys`).
- Colour: layer grade, tonal zones, «Make neutral», «Remove colour cast», presets; «Show zones» only in the
  panel's own picture (`SetZonesViewRender` around its grab), never on air.
- Colour input solid / gradient; Title Designer; Project tab (9 frame rates, Vertical); NDI / SRT «Start» list;
  Encoder queue drag.
- libobs frame duration made exact (a clip doubled a frame once a second).
- SRT listener outputs no longer hang their stop and the exit of MyOBS: OBS 33's libsrt_listen waits for a
  receiver with no end and its stop joins that thread; the output now gets FFmpeg's `listen_timeout` (3 s) and
  the streamer listens again at once (core/streamer.cpp). This was the «demo runs timed out» of CI.

## Lessons of this wave

- `gs_technique_end()` empties every value of the effect; a pass with an unset constant is refused by D3D11
  («Not all shader parameters were set») and draws nothing — set the values right before each draw.
- `gs_effect_loop` does not start inside a scene's render (another effect active): use `gs_technique_*`.
- A pass sampling three textures drew nothing on CI's software renderer; never sample an unbound texture.
- A commit made from a stale base silently reverted another area's work: `git pull --rebase origin main`
  right before committing, not only before pushing.

## Left / to check on real hardware

- Key on a real green screen; eyedroppers of the Colour and Key windows.
- Virtual camera in Zoom, Telegram, a browser; sound through VB-CABLE; sync at the other side of a call.
- NDI live and A/V drift over hours (no NDI runtime on CI).
- Screens on real second monitors («OK» / «WRONG MONITOR» per screen window in the log).
- «Decode video on»: the list of graphics cards (NVIDIA + integrated).

## Open items

- UI pauses of 97–122 ms (uiwatch).
- After a manual T-bar to Preview the former Program should go to Preview, as in vMix.
- SRT wrong-password test (libsrt caller) never ran on CI.
- Mixer faders up to +10 dB vs `volume` / `bus` up to +20 dB — align; mixer window minimum height.

## Next stages

1. Channel bonding: SRTLA, a bonding server installed on a VPS over SSH from the program.
2. Zoom: needs the user's Meeting SDK app, Client ID / Secret and the Windows SDK (docs/ZOOM_SETUP.md).
