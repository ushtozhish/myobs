# MyOBS 0.11.1 — status

Test build: GitHub release `test-build` (MyOBS-Setup.zip — installer, MyOBS-test-build.zip — without installing).
CI: every push to main builds, runs all engine tests and the demo runs (RU, 9:16, EN, KK, DPI 125 / 150 %,
1920×1080 / 1920×1200 at 100 / 125 %, 4K at 150 %); screenshots go to the branch `screenshots`.

## In 0.11.1 (wave of 04.12)

- Screens: outputs on the chosen monitor (Qt screens matched to Windows monitors by HMONITOR).
- Clip tile: four icon buttons once / backwards / loop / ping-pong; tiles reorder by mouse drag (`input/move`).
- Sound: every gain up to +40 dB; EQ output gain, Q / slope handles, knobs. Fader top +10 dB like a console;
  commands `volume`, `bus` and the trigger volume clamp to it; the fader tool tip says more level = input gain.
- Mixer window: a real window (move, resize, any monitor, place remembered). On a low window the buses' area
  gives way and scrolls up / down; the window's minimum = the panel's real minimum.
- OSC out in plain words, device presets, «Send now»; NDI and SRT outputs on one tab; SRT examples in full.
- Labels wrap everywhere (RowLabel / CutLabels checked by the demo); «Decode video on» a chosen card.
- Words instead of abbreviations: «Подавление» (gain reduction), SRT tile «Мбит/с · пинг».

## Fixed for a green CI

- Demo tile drag: on CI's low window a tile (197 px) is taller than the tiles area (150 px), the name bar lay
  in the 28 px auto-scroll edge and the tiles scrolled under the drag (input landed at 4 instead of 1). The
  demo holds the tile in the middle of the area and takes the drop place from the widgets after every event.
- SRT output after its receiver left: OBS's MPEG-TS output (obs-ffmpeg-mpegts.c) keeps its FFmpeg context and
  queued packets after a write error; a start on the same object crashed (integer division by zero in avformat,
  myobs-tests SrtLoopback). The Streamer now makes a new output object for SRT / RIST before reconnecting.
- The crypt32 crash in rtmp-stream was seen only in the diagnostic page-heap run that follows a crash of the
  normal run; with the SRT crash gone that run does not start. Not reproduced in a normal run.

## Left / to check on real hardware

- NDI loopback and A/V drift over hours: no NDI runtime on CI (simulated 10-minute test passes).
- Screens on real second monitors, the mixer window on a second monitor: check at the operator.
