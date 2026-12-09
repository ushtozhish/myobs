# MyOBS

**English** · [Русский](README.ru.md) · [Қазақша](README.kk.md)

<a href="#️-support-the-dev"><img src="docs/support/badge-en.svg" height="30" alt="❤ Support the dev"></a>

**A live production program for Windows: vMix-style switching, broadcast-hardware reliability.**

> Version **0.15.0 (beta)**. Everything described below works end to end and is checked by automatic
> tests on every build. The program is being tested on real broadcast hardware now.
> Download: [Releases → test-build](https://github.com/ushtozhish/myobs/releases/tag/test-build).

### What's new in 0.15

- **Bonding (SRTLA): SRT over several internet connections at once.** Receiving: the «+ SRT» input (Listener)
  has a **bonding server** on its own UDP port (5000) — Moblin, IRL Pro or BELABOX send `srtla://<studio IP>:5000`
  over all their connections (two SIM cards, Wi-Fi, cable) and MyOBS puts the stream back together; the tile shows
  every connection with its rate. Sending: SRT outputs and «SRT (own server)» platforms have the mode **Bonding** —
  to MyOBS's bonding server, `srtla_rec` / OpenIRL or a BELABOX cloud over the connections of this computer you
  tick (USB modems, a phone over USB, Wi-Fi, cable; none ticked — all with internet). Every packet goes where there
  is room; a connection with losses gets less, a dead one drops out and comes back by itself.
- **Transitions keep their length on a loaded computer:** FADE / MERGE on air, the screens' transitions and the
  titles' ins and outs advance by the clock, not by drawn frames (a 1 s fade could last several seconds before).
- **Crash test:** `myobs.exe --stress short|2h|12h` on a copy of the project — markers in picture and sound on
  air, on both screens and in the recording (frames repeated / lost, sound against picture), OSC, outputs,
  memory, freezes; a report in `%LOCALAPPDATA%\MyOBS\stress`.

### What's new in 0.14

- **Show diagnostics:** a freeze of the interface or of the engine (5 s) writes a dump of every thread to
  %LOCALAPPDATA%\MyOBS\crashes, crashes the program cannot catch are dumped there by Windows; every second of the show
  goes to %LOCALAPPDATA%\MyOBS\metrics (render time, dropped frames per output, CPU / GPU, memory, interface pauses) —
  send these files after a show that went wrong.
- **Presentations:** .pptx, .ppt, .pptm, .ppsx, .odp — through «+ Sources → PDF» or dragged onto the window. MyOBS
  turns them into a PDF with PowerPoint (if installed: the most exact) or the free LibreOffice and shows them as
  the PDF input (◀ ▶, `pdf/next` …); saved again — made again by itself, on the same page; with neither installed
  it offers to download LibreOffice. Animations and transitions inside slides are not kept (a page per slide).
- **MyOBS Encoder — the sound chooses the file:** AAC 320 kbit/s → **.mp4** (the default now), PCM 16 bit or PCM
  24 bit → .mov (MP4 does not carry PCM for editors). New: PCM 16 bit.

### What's new in 0.13

- **Drag files onto the window:** clips, pictures, sound and PDF become inputs of their kind (several at once);
  dropped onto PREVIEW — the new input goes straight to Preview.
- **New input «PDF»:** a document page by page (a presentation, a script), drawn by PDFium (the PDF engine of
  Chrome) to the project's frame on a white sheet; ◀ 3 / 12 ▶ on its tile; the commands `pdf/next`, `pdf/prev`,
  `pdf/first`, `pdf/last`, `pdf/page N` for hot keys, MIDI, OSC and a presentation clicker; the next pages are
  drawn ahead, so a page turns at once; a saved show opens on the page it was on.
- **Tile menu → «Show in folder»** (clip, picture, sound, PDF: Explorer with the file selected) and **«Open in
  the browser»** (the browser and URL inputs).
- **Recording in MP4 by default — hybrid:** OBS's own muxer writes the file in fragments, so it is readable even
  after a crash, and a finished one is a plain MP4 for any editor; MOV is hybrid too; MKV stays in the list. A
  project that said MKV (the old default) moves to MP4 once.
- **MyOBS Encoder writes the working files as .mov** (H.264 + PCM 24 bit — MP4 does not carry PCM; MOV opens
  in Resolve, Premiere and any editor), and the «Clip» input jumps in them at once as before.

### What's new in 0.12

- **0.12.1 — key:** «Spill suppression» now sets how much of the screen is taken out of the edges too (0 % — none, 100 % — all), and shrinking the matte no longer leaves a purple rim: the screen is taken out by the pixel's own coverage, before shrink and blur.
- **New main window layout.** The resource line is one thin line at the very bottom (never wraps; GPU named
  «NVIDIA GPU / AMD GPU / Intel GPU», the full name in its tool tip). «● Record» and «● Live ▾» sit above the right
  corner of PROGRAM: grey when off, red like CUT with their time when on (the arrow of «Live» opens the stream
  settings). The transition row: CUT / FADE / MERGE / stingers on the left, four coloured overlay squares on the
  right (left click — to air, right click — show it in PREVIEW, the square turns yellow; a CUT / FADE never takes a
  previewed overlay to air). Bottom strip: «+ Sources ▴» (one column, «Blank» first) on the left; Analytics,
  Multiview, Screens ▴, Layers, Colour, Mixer on the right.
- **Virtual camera «MyOBS Camera»** (see its section below): Media Foundation on Windows 11 (Chrome, Edge, Zoom,
  Telegram, Skype, vMix), DirectShow on Windows 10; program, clean program, preview, multiview, a screen or any
  input; sound through VB-CABLE kept in sync with the device's clock.
- **Clip:** the «on air» mode (once / backwards / loop / ping-pong) and the «off air» rule (from the start / pause /
  keep playing) no longer fight. Editing keys for the clip in PREVIEW: **Space** play / pause, J / K / L, arrows,
  Shift+arrows, I / O, Alt+I / O, Home / End. **CUT is now Ctrl+Space** (a saved «Space → CUT» moves by itself).
  Arrows, Home and End are left to a fader, knob or list that has the focus.
- **Colour:** a grade for a single layer (button «Colour» in the Layers window, mark ◆); tonal zones Shadows /
  Mids / Highlights with hue, saturation, balance and brightness; eyedropper «Make neutral»; «Remove colour cast»
  (greys cleaned, saturated colours untouched); 4 presets. «Show zones» paints only the Colour panel's picture,
  never the air.
- **Key:** spill «Luma compensation» and matte «Noise reduction»; the key's cost in Analytics.
- **Project tab:** all 9 frame rates (fractional ones exact), «Vertical» button, default fit of new inputs.
- **NDI / SRT outputs:** a «Start» list instead of a tick — by hand / with MyOBS / with «Live» / with «Record».
- **Encoder:** files dragged within the queue, «Up / Down in the queue».
- **Fixed:** libobs gave an inexact frame duration — a clip showed a frame twice once a second and fell behind.

### Also new in 0.12 (titles, colour input, key)

- **Title Designer** (the window of every «Title» / «Timer» input): layers — text, rectangle, ellipse, line,
  picture, logo, timer / clock, group; each with position, size, rotation, anchor, opacity, crop, shadow,
  outline, blur; DirectWrite text (smooth, kerning, Kazakh ә ғ қ ң ө ұ ү һ і), spacing, shrink to the box.
  Animation on two levels: ready In / Out / Loop motions (fade, slides, wipes, scale, rotate, typewriter,
  blur; duration, delay, curve) and a key frame time line for any property with the phases In / Hold / Out.
  On air a title plays its In, holds (or loops) and plays its Out before it goes; CUT / FADE wait for the Out
  or cut it off. Data fields (`title/set <input> <field> <text>`), rows from a list or a CSV file
  (`title/next`, `title/prev`), triggers «title appeared / gone», «.myobstitle» templates. Older titles
  open as before.
- **Input «Colour»: solid or gradient.** Its window opens right after adding: a colour with opacity, an eyedropper
  (any pixel of the screen) and the last colours used — or a gradient with the titles' editor (linear, radial,
  diamond, conic, 2–8 stops with opacity) and the presets «Top to bottom», «Vignette», «Diagonal». Colour inputs of
  older projects open as before.
- **Own keyer: Chroma Key and Luma Key** (right click on a tile → **«Key…»**, or «Key…» in the Layers window):
  an eyedropper (a click or a rectangle over the background), range, softness, strength, balance, spill suppression
  with a replacement tone, shrink / grow and edge blur of the matte, clip black / white; views Picture / Matte /
  Overlay; **garbage and holdout masks** drawn on the picture (Bezier or straight points, handles, feather, invert,
  add / subtract, zoom and pan). Real time on the GPU in 16-bit float, before the colour correction.

### What's new in 0.11.1

- **Screens**: every output goes to the monitor you chose (0.11 put them all on the main monitor).
- **Clip tile**: four small icon buttons like Resolume — forwards once, backwards, loop, ping-pong; the active
  one is lit. **Tiles are dragged with the mouse** to change their order; numbers follow the positions (vMix).
- **Sound**: every gain goes to +40 dB; the fader tops at +10 dB like a console (commands `volume` / `bus` and
  triggers too), more headroom is the input's gain. EQ: output gain, Q / slope handles on the graph, knobs.
- **Mixer window**: unpinned it is a real window (move, resize, any monitor, place remembered); on a low screen
  the buses scroll and nothing goes below the window's edge.
- **OSC out in plain words**: computer (IP), port, command, value, ready devices (Resolume, QLab, Companion,
  ETC Eos), «Send now». **NDI and SRT outputs on one tab**, each with its own picture and sound; SRT fields
  show full examples.
- Labels never cut (they wrap at any scale); «Decode video on» a chosen graphics card in plain words.
- Stability: an SRT output whose receiver went away reconnects without crashing.

### What's new in 0.11

- **Stability**: a call whose guest is received through the browser no longer hangs or crashes the engine
  (the «what to send to the guest» trigger did that); fast colour changes (LUT, curves) can no longer corrupt
  memory; the program no longer crashes on exit with the mixer pinned.
- **T-bar like vMix**: after a manual transition (mouse, MIDI fader) the former Program is in Preview, as after
  TAKE; a Preview chosen just before the bar moves is the one that goes on air.
- **No more short pauses of the buttons**: the load of the computer (GPU counters of Windows, 50–150 ms each
  time) is measured on its own thread.
- **The monitors stay large** on a low window (1920×1080 at 125 %), the bus faders get their full height.
- An audio file keeps playing when the multiview opens (tested on and off air).
- Checked on every build: the main window at 1920×1080 and 1920×1200 at 100 / 125 % and 4K at 150 %, every
  text fits; a crash or hang of a test prints where it happened.
- Triggers: the command of an action is never cut (the text wraps), the function list shows whole names; the
  screens strip, the multiview TAKE button and the call link read better; translations completed.

### What's new in 0.10

- **Sound like vMix 28**: Master + buses A–G with «Audio», solo «S» and «M» (into Master), headphones with
  AFL / PFL solo, two-layer meters, «Automix» instead of AFV; a clip's sound now goes through its effects
  (gate, compressor, EQ, limiter) and its delay like every other input.
- **Clips**: seek bar under the monitors, in / out points, once / loop / ping-pong / reverse, precise
  seek — and no click when a clip ends by itself or is restarted.
- **Calls**: return feed «Master minus the guest» (also through buses mixed into Master with «M»; the
  stream keeps the guest); a picture freeze on a bad phone network is repaired instead of waiting for a keyframe.
- **Layers and colour correction**, **titles and timers** («to a time of day» fires on the exact frame),
  **MIDI controllers**, the browser's «Interact» window, Zoom (separate private build, see below).
- **Switching**: clicks during a transition — the last one wins; default transition per input; no T-bar
  slider in the window (a MIDI fader or the command `tbar` does a manual transition).
- **Performance warnings**: when the render takes over 70 % of the frame, frames are dropped, the encoder
  is late, the GPU / CPU is over 90 % or the interface stalls — a red line under the load line says what
  and what to do (which inputs cost the most); «Analytics» lists it all.
- Interface: 150 % scaling, whole-area buttons, strict flat style, hot keys by categories, the icon.

## What MyOBS is

MyOBS is a standalone program for live shows with several cameras, clips, calls, titles and LED
screens. Inside, the OBS engine (libobs) works as a library. The OBS Studio interface is not used:
the switcher, tiles, mixer, triggers, overlays, recording and streaming are MyOBS's own.

- **The program output comes first.** Thumbnails, multiview and screens are drawn with what is left of the frame.
- **Switching on the frame tick.** CUT, FADE, MERGE and stingers happen on a frame boundary. A click during a transition
  is not lost: it is queued (the last one wins).
- **Clips like in an editor.** A frame is handed over by its number, so blank or foreign frames cannot
  happen. Sound without clicks.
- **Rendering on the discrete GPU only**, even when the monitor is connected to the integrated one.

## Installation

1. Download **MyOBS-Setup.zip** from the [test-build](https://github.com/ushtozhish/myobs/releases/tag/test-build) page.
2. Unpack it and run **MyOBS-Setup.exe**. Administrator rights are needed. The installer adds the
   Microsoft Visual C++ Runtime by itself when it is missing. The installer speaks English, Russian and Kazakh.
3. The shortcut appears in the Start menu (and on the desktop if you want). `.myobs` project files
   open with a double click.
4. Uninstall: Settings → Apps → MyOBS.

Without installing: **MyOBS-test-build.zip** — unpack and run `bin/64bit/myobs.exe`.

Interface language: English, Russian or Kazakh — **File → Settings → Interface**, applied after a
restart («Save and restart»). A new install takes the installer's language; a computer that already
has settings of the earlier (Russian-only) versions stays in Russian.

Requirements: Windows 10 or 11 (64-bit), a DirectX 11 graphics card. Recording and streaming use
NVENC on NVIDIA, AMF on AMD, QSV on Intel, and x264 on the CPU without them.

MyOBS runs as a single instance. Starting it again or double-clicking a `.myobs` file brings the open
window to the front, and the program asks whether to open that project.

## First project

**File → New project…**: name, folder, format **16:9** (landscape) or **9:16** (portrait, for Reels,
Shorts, TikTok), size and frame rate. The format is set for the whole project. The program restarts
in the new format. The box «Take the inputs, sound and settings from the current project» copies
everything from the open project.

- The project saves itself a second after every change and on exit. **Ctrl+S** saves at once.
- The last project opens at start. The default folder: `Documents\MyOBS\Projects`.
- **File → Open project… / Recent projects / Save project as… / Show the project file**.
- The project file holds: the format, inputs and their settings, tabs, sound (faders, buses, Automix,
  routing, devices), the mixer, triggers, overlays, screens, stream platforms, recording and call
  settings (ducking, return feed). **Stream keys are not in the file**: they are kept only on this
  computer, so the project file can be given to others.
- Hotkeys, the GPU, OSC, folders and the interface language are settings of the computer, the same for all projects.

**Settings → «Project»** (one format per project):

- **Frame size** (Full HD, HD, QHD, 4K UHD or your own) and next to it **«Vertical»**: one press turns the
  frame, 1920×1080 ⇄ 1080×1920 (width and height change places for any size).
- **Frame rate**: 23.976, 24, 25, 29.97, 30, 48, 50, 59.94, 60. The NTSC rates are exact fractions
  (29.97 = 30000/1001, 59.94 = 60000/1001, 23.976 = 24000/1001); clips step frame by frame on them with no
  error building up (a test plays 10 minutes).
- A new size or rate is applied by a restart of MyOBS (a few seconds) after you confirm it: OK asks «Restart
  now / At the next start», with a warning when the stream, the recording or NDI / SRT outputs run. After the
  restart every part works in the new format (clips, transitions in ms, timers, titles, triggers, encoders,
  NDI, SRT, recording, sound). Every input is fitted into the whole new frame (a picture in the centre stays
  in the centre); layers placed by hand keep their place relative to the frame; titles keep their corner;
  tiles, multiview and screens follow the format.
- **Default picture in the frame** for inputs added from now on: Fit (bands), Fill (edges cut off), Stretch —
  the same choice as «Picture in the frame» of each input. **«Apply to all inputs»** sets it on every input
  (after a question).

## Inputs

**+ Sources ▴** at the bottom left opens the menu of input types: **Blank, Clip, Image, Colour, Camera, DeckLink, NDI, SRT, URL, Call, Browser, Title, Timer, Audio file, Microphone**.

| Input | What it is |
|---|---|
| Clip | A video file (MP4, MOV, MKV, MXF and others). Properties in two blocks: **On air** — the play mode (once, backwards, loop, ping-pong, backwards in a loop); **Off air** — from the start when going on air (stands on the in point, still), pause and continue from the same frame, or keep playing (in its play mode) |
| Image | PNG, JPG and others, transparency kept (titles, logos) |
| Blank | A transparent input with a canvas of its own: «As the project» (default), 1920×1080, 1080×1920, 1080×1080, 3840×2160 or any size; background transparent or a colour with opacity. Its layers («Layers») lie inside its canvas and are cut at its edge; on air the canvas is fitted into the frame («Picture in the frame»). It works like any input: overlays, MERGE, screens, NDI, triggers, colour, saved in the project |
| Colour | A background at the project size: **Solid** — a colour with its opacity, a screen eyedropper, the last colours used; **Gradient** — the titles' gradient editor (linear, radial, diamond, conic; angle knob; 2–8 colour stops with opacity; dithered on the GPU, no bands) plus ready-made «Top to bottom», «Vignette», «Diagonal». The window opens right after adding, with a small live picture. Works as a background for layers, in overlays, on screens and in NDI |
| Camera | A camera or capture card (DirectShow) |
| DeckLink | Blackmagic cards. The Blackmagic Desktop Video driver is needed |
| NDI | An NDI source on the network |
| Microphone | A microphone or a sound card line input, sound only |
| Call | A guest with a link from a browser or phone (VDO.Ninja), see «Calls» |
| Browser | A web page as an input: web graphics, titles and widgets in HTML/CSS. Properties: address (URL) or a local file, width and height (the project size by default), frame rate, own CSS. The page's sound goes to the mixer like any input. Right click → «Refresh the page» (no cache) or the command `browser/refresh`. **Interact** (right click → «Interact with the page…», Alt + double click on the picture, a button in the properties, command `browser/interact`): a window with the live page at its own size (fitted to the screen, correct at 150 % Windows scaling) — mouse, double click, wheel and keyboard (Cyrillic, IME) go to the page: log in, press play, close a cookie banner; «⟳ Refresh»; MyOBS hot keys do not fire while it is active. Option «Control the page right on the PREVIEW monitor»: Ctrl + mouse on PREVIEW goes to the page of a browser input in Preview. obs-browser has no Back / Forward or DevTools for its pages. Inside — the OBS browser engine (obs-browser, Chromium Embedded Framework) |

**Input tile:**
- **click** anywhere on the tile — to Preview, at once;
- **double click on the picture** — to air with the input's own transition (tile menu → «To air for this
  input»: CUT / FADE / MERGE / Stinger + duration) or else the **default transition** (the selector
  «To air by default» next to the transition buttons, also **Live → Default transition**). «One click on
  the picture — straight to air» (tile menu, off by default) brings back the one-click take;
- **right click** — menu: properties, rename, triggers, separate recording, overlay, tab,
  for calls — the link, ducking, return feed; delete;
- under the picture: **1–4** — show the input in an overlay channel, **● REC** — record this input
  separately, **⚡** — the input's triggers (lit when it has some);
- inputs with sound: level, fader, bus buttons **M A B …**, **Automix** and **Audio** (lit green while the input's sound goes).
  The speaker icon right of the input tabs («Sound on tiles») hides or shows the sound on all tiles.
- Transparent parts of a picture (title, logo) are shown on the thumbnail over a checkerboard.
- An input on air, in a transition or in an overlay cannot be deleted: take it off air first.
- **Drag a tile** (hold the button and move a few pixels) to change the order: a blue line shows where it
  goes; release away from the tiles — no move. With «One click on the picture — straight to air» drag it by
  its name. Command `input/move <input> <position>` does the same. The order is saved in the project.
  **The input's number is its position** (like vMix): the tile, the multiview and a number in a hot key, MIDI
  or OSC command («preview 2») mean the input at that place now. What was chosen from a list stays with the
  input itself: its triggers (also an input picked in a trigger's command — it runs with the input's current
  number), layers, overlays, screens, a guest's return picture. The input on air keeps playing (no CUT).

**Tabs** — «All» and your own, with a colour (right click on the tabs: new, rename, colour, delete).
Each input is in one tab or in none.

## Switching

- **CUT** — Preview to air at once. **FADE** — a dissolve, the duration in the field next to it (ms).
- **MERGE** — like Merge in vMix: a smart transition that animates what Program and Preview have in
  common. An element matches when the same input is in both pictures — as the input itself or as a
  layer. Matching elements move, zoom, crop, turn and change opacity from where they are on Program to
  where they are on Preview; everything else crossfades. Example: Program = a 2-up (input A in the left
  box, B in the right), Preview = A full screen → MERGE: A grows out of its box to the full frame while B
  and the background fade out; MERGE again back to the 2-up → A zooms back into its box and B fades in.
  Nothing in common → MERGE is a FADE. The element that grows is drawn on top during the move; overlays
  stay over it; Automix sound follows like FADE. Rendered on the GPU frame by frame on the switch tick;
  the last frame is exactly the Preview input. The duration is in the field next to the button;
  **⚙ / right click on MERGE** — the settings: easing (linear, ease-in-out, ease-out, overshoot), what
  the elements that are not in both pictures do (fade with the move / cut at the start / dissolve after
  the move), «reorder layers first» (Preview's z-order from the start), and «the T-bar moves a MERGE».
  Hot keys, MIDI, OSC and triggers use the command `merge [ms] [easing] [rest] [keep|reorder]`, e.g.
  `merge 800 overshoot cut` — the words given override the settings for that binding.
- **Manual transition (T-bar)** — there is no slider in the window: a MIDI fader (see «MIDI
  controllers») or the command `tbar <0–100>` (hot keys, OSC) moves it — a FADE at your speed; back to
  where it was — the transition is cancelled.
- **Stinger 1 / Stinger 2** — a transition with a video with transparency over the change of picture. The
  change (CUT under the stinger) happens exactly at the «cut point» — in milliseconds from the start of the
  video, frame-accurate. Settings: right click on the stinger button or **⚙** next to it: file, cut point,
  stinger sound (goes to Master). Files: MOV ProRes 4444, WebM VP8/VP9 with alpha, other video (without
  alpha it covers the whole picture), a PNG sequence (choose the first file `name_00000.png`). Up to
  10 seconds. The video is decoded in advance, when the file is chosen and when the project opens
  («loading…» on the button), so the first frame is ready at once. Without a file the button does a CUT.
- PREVIEW (orange border) and PROGRAM (red border); the input name above the monitors.
- A tile on air is red, in Preview — orange.
- During a transition «transition…» or «queued: N» is shown next to the buttons.

## Mixer

The **«Mixer»** button opens the panel on the right, **📌** pins it (then the monitors and tiles get
narrower). Unpinned, the mixer is a window of its own with a title bar: move it, resize it, put it on any
monitor; **«On top»** keeps it over the MyOBS window (off: an ordinary window). Its place and size are remembered;
if that monitor is gone, it opens on the monitor of the MyOBS window. 📌 again puts it back into the main
window. Sound works like in vMix.

- **Buses**: **Master** and **A–G** (with ⚙ — up to 8). Each has a meter, a big fader, **Audio** (lit
  green — the bus sounds), **S** (solo: hear the bus alone in the headphones), **M** (mix the bus into
  Master too) and a destination: «stream and recording» (buses M…E), sound devices, a call or all calls.
- **Headphones** (🎧 at the top of the panel): device, own volume, what they hear — **Master** by default
  (or a bus, or nothing). While **S** is pressed on channels or buses, only those are heard; the label
  «Headphones: Master» / «Solo: …» shows what sounds. Channel solo mode: **AFL** (after the fader,
  default) or **PFL** (before the fader). Solo never changes the broadcast.
- **Input channels**: meter, fader, **Audio** (on / off; lit green while the sound goes), **S** — solo
  (click — only this channel, Ctrl+click or right click — add it to the others), bus buttons
  **M A B …**, **Automix** (the sound follows the picture: comes in smoothly when the input goes on air
  and leaves with it; off — the sound does not depend on the picture) and **⚙ Audio settings**: gain
  (trim) −∞…+40 dB before the fader, balance, sound delay (lip-sync), the send level to each bus
  (up to +40 dB), processing in a fixed order: gain → noise gate → parametric EQ (graph with up to 8
  draggable bands; the selected band has small triangles at its sides — drag them apart or together
  for its width (Q), on a cut the triangles above and below change its slope step by step; the EQ's
  output gain ±24 dB — a knob and the triangle on the graph's right edge; live spectrum, presets) →
  compressor (makeup up to +40 dB) → limiter (brickwall, look-ahead: it holds its ceiling even at
  +40 dB of gain), with gain reduction meters; the same on every bus and on Master (⚙ on the bus strip,
  bus gain −∞…+40 dB), «FX» on a strip when it is on. Every value is a knob or a slider: drag
  (Shift — finer), wheel, double click — default; click its number to type a value.
- On every transition (CUT, FADE, MERGE, stinger, overlays) the sound of Automix inputs fades out and
  in over the transition time; on a CUT over a short click-free time (30–50 ms, **Settings → Sound**).
- Filters: All / To buses / Cameras / Mics / Calls / Media. With 18 channels or more the strips get narrow.
- Fader: drag anywhere on the strip, mouse wheel, **double click = 0 dB**, **Ctrl + drag** — fine.
  The value in dB is under the fader. Triggers and commands move the fader itself — you see it.
- A new input goes to Master only (bus M); the other buses are switched on by hand.
- Headphones, solo mode, the CUT time of Automix: **File → Settings → Sound**.
- ⚙ → «Routing and devices…»: the matrix of inputs and buses → devices, the delay of each device
  (lining up the room sound with the screens). New devices appear by themselves.

## Triggers

Every input: right click → «Triggers…» or **⚡** on the tile (lit with the number of actions, e.g. **⚡3**;
its tooltip lists them: event → actions). Like vMix Input Settings → Triggers.

- **Events of an input**: goes on air (the transition starts) / is on air (the transition has finished) /
  goes off air / is off air, the video has ended (clips, audio files; a looped clip has no end), comes into /
  leaves Preview, shown in / taken off an overlay, the guest joins / leaves (calls), the timer reaches zero /
  N seconds left (titles), Zoom (active speaker, hand, joins, leaves).
- **Global triggers** (menu **Live → Global triggers…**, or the second tab of the editor): the recording /
  the stream starts or stops.
- **Several actions per event**, in list order (▲▼), each with **on/off**, its own delay **after N s or ms**,
  **×**. **«one after another»**: the delays add up like vMix (each action waits for the one before).
  **▶ Test** runs a section now. **Copy / Paste triggers** (editor or tile menu) moves them to another input.
- **Action «Command»**: any function of MyOBS with its parameters — the same picker as the hot keys
  (category, function, input / bus / ms / dB / channel / screen …; an input can be «this input»), so every
  command, also future ones, can be a trigger action: `media/play 6`, `overlay 2 show 5`, `screen/input 1 3`,
  `record/start`, `volume 2 -10 3`, `layer 1 2 on`, …
- Typed actions: **volume** of any input over N seconds (a level in dB, «off» or «as it was», optionally
  «from silence»); **go to air** (default, CUT, FADE, MERGE with a duration, Stinger 1 / 2); **screen: show**;
  **overlay** (show an input in a channel or take the channel off); **Overlays off** (all or chosen channels
  1–4, each with its own out transition); **send to the guest** (picture and sound of the call's return,
  mix-minus); **sound route**; **layer**. «Recording» of older projects became the command `record/…`.
- Tile menu **«On air: take overlays off»**: none / all / channels 1–4 — creates or edits that action of
  «goes on air».
- Volume in triggers moves the fader itself (−40 dB — the handle at −40); «as it was» puts the fader
  back where it was before the trigger.
- Example «lunch»: the placeholder goes on air → its sound fades in, the studio camera and the mic
  go to zero, the LED shows the placeholder; when the studio comes back everything is restored.

### Play off air, audio files

- **+ Audio file** (mp3, wav, flac, aac, m4a, ogg): music or a jingle as an input (sound only). On air it
  plays from the start.
- **Play off air** — commands `media/play | pause | stop | restart | toggle <input>` for clips and audio
  files: the input plays **without going on air**; its sound is live in its buses (Automix does not silence
  it) until `media/stop` or its end; its picture is not on air. Typical trigger: the placeholder goes on air →
  `media/play <jingle>`; is off air → `media/stop <jingle>`. The tile shows «♪ off air» while it plays.
- Clip tiles have four play mode buttons like Resolume: **▶| forward once**, **◀ backwards**, **⟳ loop**,
  **⇄ ping-pong**; the lit ones are the mode («backwards» + «loop» = backwards in a loop; right click: the
  list), **[ ]** when in / out points are set, and the off-air mode (⏸ pause, ⏮ back to the start,
  ▶▶ keeps playing).
- The play mode works **on air only**. Off air a clip plays only with «Keep playing», or when the operator
  plays it himself (▶ under Preview, `clip/play`, `media/play`, a trigger) — then until it goes on air; after
  that its off-air rule applies again. «From the start» + loop: off air it stands on the in point, on air it
  loops, off air again it stands on the in point. A clip sent to a screen plays there by the screen's rule; an
  overlay on air counts as on air. Preview never plays a clip by itself.
- **Editing keys on the clip in Preview** (like editing programs; Settings → Hotkeys can change them):
  **J / K / L** backwards / stop / forward (J or L again: 2×, 4×, 8×; no sound while shuttling), **← / →** one frame,
  **Shift+← / →** 10 frames, **I / O** in / out point on the current frame, **Alt+I / Alt+O** remove it, **Home / End**
  to the in / out point. They work only on the clip in **Preview**, never on air: a clip that is also on air is left
  alone (a short note in the seek bar). **Space** — play / pause of the Preview clip (`clip/jog toggle`); since
  0.12 CUT is **Ctrl+Space**. Commands `clip/jog`, `clip/nudge`, `clip/mark`, `clip/unmark`, `clip/goto`.
- `screen/input <screen> <input>` shows any input (a clip, a picture…) on a screen output; `overlay/off
  [all|1–4]` takes overlays off; `trigger <input> <event>` / `trigger/global <event>` run triggers by hand.

## Calls (a guest with a link)

1. **+ Call** creates an input with a ready guest link. The «Copy» button in the properties window or
   right click on the tile → «Copy the guest link».
2. Send the link to the guest. The guest opens it in a phone or computer browser and allows the camera
   and microphone. No app is needed.
3. The guest appears in the input. The state is shown on the tile: «waiting for the guest», «guest connected».

- **Room ducking** (right click → «Room ducking while the guest talks…»): while the guest talks,
  the chosen inputs and buses go down by the set number of dB; threshold, attack, hold, release.
- **The call's window** (on «+ Call» and in the properties) shows everything at once: the guest link with
  «Copy», guest quality, **guest format**, **picture in the frame**, the hint language, the state, then
  **Video to the guest** and **Sound to the guest**. The connection fields of the plugin (stream ID, room,
  password, server, STUN/TURN…) are folded under «▸ Advanced».
- **Video to the guest**: program, program without overlays, Preview, multiview, any input, what a screen
  shows (its own switching), or black. **Sound to the guest**: Master minus the guest (default), Master as on
  air, any bus A–G with or without the guest, or silence. Both change live — from the window, the tile's menu
  («Video to the guest» with sub-menus «Inputs» and «Screens», «Sound to the guest»), triggers or the commands
  `call/return <call> <source> [input|screen]` and `call/sound <call> <bus|none> [minus|full]`: the guest link
  and the connection stay, the sound crossfades (no click). A deleted input shown to the guest is replaced by
  the program without overlays. Saved in the project.
- **Guest format** (As the project — default, 16:9, 9:16, 4:3, 1:1, Any): the guest link asks the guest's page
  for it (VDO.Ninja `&aspectratio`, `&forcelandscape` / `&forceportrait`) and shows the guest a hint in the
  chosen language (EN / RU / KK): «Please hold your phone horizontally». Whatever arrives, the call's picture
  keeps this format: **Fill** (centre crop, default) or **Fit** (bands). When the guest turns the phone the
  input keeps its size — no black frame, no jump, the source is not re-created. If the guest's picture has the
  wrong shape the tile and the call's window say «⚠ Guest holds the phone vertically». Command `call/format`.
- Internet is needed. Signalling goes through the VDO.Ninja server, picture and sound go directly between the computers.

## Zoom (like vMix)

Each **+ Zoom** input is one participant of a Zoom meeting: his clean picture (up to 1080p, as Zoom
gives it) and his own sound, or the meeting mix. Right click → **Zoom participant** (by name, the first
free one, the active speaker), **Zoom sound**, **Largest picture**. The tile shows 🎤 (talking) and ✋
(hand raised); triggers: «becomes the active speaker», «raises a hand», «joins», «leaves». The Zoom
window: the app's Client ID / Secret (kept on this computer only, encrypted), sign-in to Zoom, join by
invite link or host, the return feed (program / clean / preview / multiview / an input + a bus with
mix-minus), participants, chat → title. Commands of the category «Zoom»: `zoom/join`, `zoom/leave`,
`zoom/participant`, `zoom/audio`, `zoom/return`, `zoom/return/audio`, `zoom/chat`, `zoom/window`.

The Zoom SDK is proprietary, so Zoom runs in a separate helper program (MyOBS Zoom Bridge, MIT,
`bridges/zoom`) built with the SDK you download yourself. **The public build (test-build, installer)
has no Zoom** (no «+ Zoom» button); with your SDK the CI makes a private build into your private
repository. Limits: one meeting at a time; free Zoom accounts give 360p; the host must allow
recording or live streaming; since March 2026 meetings of other accounts need a Zoom sign-in (ZAK) or an
On-Behalf token. Step by step (Russian): [docs/ZOOM_SETUP.md](docs/ZOOM_SETUP.md).

## Overlays

4 channels over the program, as in vMix: the coloured cubes **1–4** at the right end of the switching row
(blue, green, yellow, violet; what is in the channel — in the tooltip). A click shows or takes off the channel's content. Right click — which input is in the channel, the
transition CUT / FADE / SLIDE and its duration. An input goes into a channel with the buttons **1–4**
under the tile picture (again — take it off), coloured like their cubes. A channel on air is bright with a white frame.
A **right click** on a cube (or on 1–4 of a tile) shows the channel in **PREVIEW** only — as it would look on air, the
cube yellow; again — out of PREVIEW. Only a left click on the cube (or the command `overlay N show`) takes it on air:
**a transition of the program — CUT, FADE, MERGE, a stinger — never carries a previewed overlay on air**, it stays in
PREVIEW. Channel settings (input, transition, duration): Shift + right click or Ctrl + click on the cube.

## Titles and timers

### Title Designer

The window of a «Title» / «Timer» input (double click on the tile or «Properties») is a title editor with
animation, like vMix GT Title Designer:

- **Left — layers** (top = in front): shown, lock, up / down, duplicate, delete, group / ungroup;
  **+ Layer ▾**: text, rectangle (fill, gradient, stroke, rounding), ellipse, line, picture, logo (kept
  inside the title), timer / clock (`{timer}`, `{clock}`), group.
- **Middle — the picture** in the project's format (or its own size) with the 90 / 80 % safe areas: drag a
  layer (snaps to edges, centre, safe areas and other layers; Shift — one axis), size handles (Shift — keep
  the proportions), rotation handle (Shift — 15° steps), arrows move 1 / 10 px, band select, align and
  distribute, zoom (Ctrl + wheel), background checkerboard or the program.
- **Right — properties** (sliders and knobs, numbers can be typed): position, size, rotation, anchor, scale,
  opacity, crop, blur, «letters shown»; text: font, size, bold / italic / CAPITALS, colour, letter and line
  spacing, alignment, shrink to fit, word wrap; shadow (colour, distance, direction, softness) and outline on
  any layer; «width follows the text» — a plate grows with the name. ◆ next to a property sets a key frame at
  the play head.
- **Animation** of a layer: In, Out, Loop — fade, slides from 4 sides, wipes, scale, rotate, typewriter by
  letters / words, blur; pulse, blink, float, spin, sway; duration, delay, curve (linear, ease, back,
  elastic). They are ready key frames on the time line: move a diamond and it becomes your own.
- **Time line** below: phases In / Hold / Out (drag the green and red lines), property tracks, key diamonds
  (drag, Ctrl+C / Ctrl+V, Del, curve on right click, double click — a new key), ▶ In / Out ▶ / stop, frame by
  frame with the arrows. Undo / redo — Ctrl+Z / Ctrl+Y.
- **On air** a title plays its In, holds (or loops), and plays its Out before an overlay channel goes or the
  program switches away. CUT / FADE from the title wait for the Out or cut it off («Title and timer» tab).
  All on the engine's frames. Triggers «When the title has appeared» / «When the title has gone».
- **Data**: a text layer can be a field («Name», «Position»). Fields change without the designer: the tile's
  «Text», hot keys, OSC and commands `title/set <input> <field> <text>`, triggers. A list of rows (typed or a
  CSV file) like vMix Data Source: `title/next`, `title/prev`, `title/row <n>`, «◀ / ▶» in the «Text» window.
- **Templates ▾**: the 8 ready ones (in the new format), your own «Save as a template…» and «.myobstitle»
  files (JSON with the pictures inside). Titles of older projects open and look as before; the designer turns
  them into layers and «OK» saves them in the new format.

**+ Title** — a title with transparency, drawn on the video card: lower third, name plate, full-screen
caption, «LIVE» bug, clock. **+ Timer** — the same title showing a timer.

- **Templates** (dark lower third with an accent bar, light, gradient plate, text only with outline and
  shadow, caption band, «LIVE», clock, countdown) set colours, box, place and animation in one step;
  everything can be changed: font, sizes, colours, box (colour or gradient, rounding, padding, width,
  a band across the whole width), accent bar, outline, shadow, alignment, place in the safe area
  (5 % by default) and shifts. Sizes are for a 1080-line picture and scale with the project (9:16 too).
- **Animation** in and out: fade, slide, wipe (and its length). It plays when the title goes on air —
  in an overlay channel or on the program. When its overlay channel is taken off, the title first plays
  its out animation, then the channel goes.
- **«✎ Text»** on the tile (or right click → «Change the text…») — a quick window with the title and
  subtitle only; on air the new text crossfades over the old one («Text change on air», ms).
- A title is an ordinary input: put it into overlay channels 1–4, into a layer of another input, or on air.
- **Timer**: `{timer}` in the title or subtitle. Modes: countdown of a duration (05:00), countdown to a
  time of day (19:00, the computer's time or a UTC offset — UTC+5 for Almaty), count up (stopwatch);
  `{clock}` — the time of day. Format (auto, mm:ss, hh:mm:ss, seconds, mm:ss.t), text before / after,
  a warning colour in the last N seconds, at zero: show 00:00, hide the title or count the overtime
  (+00:05); «start by itself when it goes on air».
- Timer buttons on the tile: **▶/⏸**, **↺** (back to the duration), **−10**, **+10**; the same in the
  right-click menu («Set the time…»), in the editor and as the command `timer`.
- **Triggers of a timer**: «When the timer reaches zero» and «When the timer has N seconds left» (several,
  each with its own N). They fire on the very frame the timer gets there (the timer counts on the
  engine's frame clock) and run any trigger action. Example — a countdown before the show: at zero the
  studio camera goes on air with FADE, the countdown overlay goes, the music fades out, the recording
  starts; 10 s before: the music goes down to −12 dB.

## Layers

Like vMix input layers: any input can show up to **10 other inputs over its picture** — a lower third
(PNG, MOV with alpha), a logo, a browser page, a title over a camera. The composed input is one picture
everywhere: Preview, Program, tiles, multiview, screens, recordings.

- Open: right click on a tile → **«Layers…»**, or the **«Layers»** button (the input in Preview).
- Left: slots 1–10 (1 lowest, 10 on top) — on / off, the input in the slot, 🔊 (its sound goes on air
  together with this input), ▲ ▼ to change the order.
- Middle: the live picture with the selected layer's frame. Drag = move, corners = size (proportions
  kept; Shift — free), sides = stretch, round handle = rotate (Shift — 15° steps), wheel = zoom, arrows
  = 1 px (Shift — 10). Snaps to the frame edges, the centre and the safe areas (90 % / 80 %); Alt — no
  snapping. Undo / redo: Ctrl+Z / Ctrl+Y.
- Right: the same as numbers — centre X / Y, width / height %, rotation, crop on each side, opacity,
  transition when the layer is switched (CUT or FADE with its length).
- **Base** (the bottom row): the input's own picture under all its layers, with the same tools — move,
  size, crop, rotation, opacity, plus mirror ⇆ / ⇅, handles on the picture, snapping, numbers, undo,
  «Full frame» to reset. «Picture in the frame» (fit / fill / stretch) applies first, this transform on
  top. Saved in the project; the composed input goes everywhere (Preview, Program, tiles, multiview,
  recordings) and MERGE moves the base like any layer.
- An input cannot be a layer of itself or of an input it is already shown in (no loops).
- Command `layer <input> <1–10> on | off | toggle | set <input> | clear`; trigger action **«Layer»**.

## Colour correction

Per input, live on air, on the video card (16-bit float, no banding added): the grade is in everything
that shows the input — Program, tiles, layers, recordings.

- Open: right click → **«Colour…»**, or the **«Colour»** button (the input in Preview).
- **Lift / Gamma / Gain / Offset** wheels (as in Resolve): the puck adds a colour, the bar under the wheel
  is the master; double click — reset, Shift — fine. Lift moves black (white stays), Gain scales (black
  stays), Gamma bends the mids.
- Exposure (stops) and white balance (temperature / tint) work in linear light; offset, wheels,
  contrast with pivot, saturation and hue in video gamma (the code values of the picture, like a Rec.709
  timeline); then curves (Y, R, G, B) and a **LUT** (.cube, 1D or 3D, trilinear) with intensity.
- **Before / after** (bypass), **Reset**, **Copy / Paste** a grade to another input, **presets** (kept for
  every project).
- Scopes of the input after the grade: **Waveform**, **Parade**, **Vectorscope**.
- Commands `color <input> preset <name>`, `color <input> bypass on | off | toggle`, `color <input> reset`.
- **Colour of one layer**: «Layers» window → **«Colour»** on the layer's row. The same panel, but it grades only
  this layer inside this input (on top of the layer input's own grade); the input itself and its other uses do
  not change. The panel's header says what is graded («Colour — input: Camera 1» or «Colour — layer 2 «Camera 1»
  in the input «Blank 1»»); **Source / Layer** switches between the two. ◆ on the row = the layer has its own
  grade; right click on «Colour»: copy / paste / reset. Saved with the layer in the project; works in MERGE,
  overlays, screens and NDI. Commands `layercolor <input> <layer> preset <name> | bypass on | off | toggle | reset`.
- **Zones and colour cast** tab: **Shadows / Mids (greys) / Highlights** — each with a Hue knob (±180°), saturation
  (0–200 %), balance green ↔ magenta and blue ↔ yellow, brightness; two zone edges and «Transition softness»
  (smooth, no steps); **Show zones** paints the picture blue / grey / yellow. **Make neutral** (eyedropper per zone):
  click what should be grey — the zone gets the opposite shift. **Remove a colour cast**: eyedropper or Hue knob,
  range width, strength, **Protect saturated**, zones ticked — cleans the light's cast (green LED light) only in
  near-grey pixels, saturated colours (clothes, trees, logos) stay. After Lift / Gamma / Gain, before curves and
  LUT; for an input and for a layer; on the GPU in the same pass. Built-in presets «Green light: remove in greys»,
  «Magenta light: remove in greys», «Shadows cooler», «Highlights warmer» (they change only the zones), own presets
  as before.

## Key (Chroma Key / Luma Key)

Right click on a tile → **«Key…»** (or **«Key…»** on a row of the Layers window). The key works on the input itself,
so wherever the input is shown — Program, Preview, tiles, layers of other inputs, overlays, MERGE, screens, NDI
with alpha, recordings — its background is transparent. Order: first the key, then the colour correction.

- **Chroma Key**: the **eyedropper** — click the background or drag a rectangle over it (its average colour).
  **Range** — how far from that colour still counts as background, **Softness** — the soft transition (hair,
  motion blur), **Strength** — takes out shadows on the screen too, **Balance** — protects colours of other hues
  (yellow, cyan, skin). **Spill**: suppression of the background's colour reflected on edges and skin, replaced by
  a neutral grey or a tone of your choice, with **Brightness** — how much of the brightness stays where the
  reflection was removed (100 % = the face does not go dark, 0 % = the plain subtraction of the colour).
  **Noise**: the matte is taken from the pixel together with its neighbours, so the compression noise of a
  camera or a stream does not reach the edge (0 % = the pixel alone, the sharpest matte).
- **Luma Key**: threshold, softness, invert (black background — off, white background — on).
- **Matte**: shrink / grow, edge blur, clip black / white. Views **Picture** (as it comes in, for the eyedropper),
  **Matte** (white stays), **Overlay** (the result over a checkerboard).
- **Masks** (as many as needed): **Garbage** cuts out what is inside (a light stand, the edge of the screen),
  **Holdout** protects it from the key (a green logo). «+ Garbage» / «+ Holdout», then click the points; drag while
  placing — a Bezier point with handles; click the first point or Enter — close. Drag points and handles (Alt —
  handles apart), click a line — a new point (the shape is kept), double click — Bezier / straight, right click or
  Delete — remove; points snap to the frame's edges (Ctrl — no snapping), Shift — finer. Feather, invert, add /
  subtract, on / off for each mask. Wheel — zoom, middle button / Space / right button — pan.
- Knobs: drag, Shift — finer, double click — reset, a click on the number — type it. Presets «Green screen»,
  «Blue screen», «Luma: white background», «Luma: black background» and your own; copy / paste the key; Ctrl+Z.
- A new key starts **off** (the picture on air changes only after **«Key on»**); the window shows the matte anyway.
- Command `key <input> [on|off|toggle] | preset <name> | remove` (hot keys, MIDI, OSC, triggers).
  «Analytics» shows what every key costs (GPU time of one render).
- How it works: a screen-relative colour difference in Rec.709 Y'CbCr (as Keylight / IBK, for any screen colour),
  screen subtraction and spill suppression in the same chroma plane; GPU passes in 16-bit float.

## Screens and multiview

- **«Screens»**: full-screen output to any monitor or LED: Program, Program without overlays,
  Preview, multiview or any input. **Esc** turns all screens off. Screens are also controlled by triggers.
  Per screen: **Always on top** (on by default for a monitor other than the MyOBS window's) and **Hide the
  cursor**; a screen never takes the keyboard from the main window (hot keys keep working).
- **«Multiview»** (bottom right): Program, Preview and all inputs with labels and tally borders in a
  separate window; double click — full screen, Esc — back. On a separate monitor: «Screens» → «Multiview».
- **Interactive multiview** (like an OB-van director's multiviewer): **left click on an input tile — to air**
  with the default transition, **right click — to Preview** (no menu); the tile under the mouse gets a light
  frame; clicks on the big Preview / Program do nothing. Works at any Windows scaling, 16:9 and 9:16, in a
  window of any shape, and on a full-screen multiview screen that has a mouse. The control bar on the right:
  **«To air by default»** (CUT / FADE / MERGE / Stinger 1 / 2 + duration — the same setting as in the main
  window, a change in either place changes both), **CUT**, **TAKE** (Preview to air with the default transition)
  and a large **T-bar**: drag it down — a manual FADE of Preview into Program whatever the default is (CUT too);
  at the bottom the transition is done and the bar stays there (next time it goes up), back to where it started —
  cancelled. Hot keys work in the window. Everything is MIDI-controllable and learnable by a click (MIDI Learn:
  a tile = «program N», right click = «preview N», the T-bar = «tbar», TAKE = «take», the selector =
  «transition/default …»); tally LEDs and a motor fader follow. MIDI presets **«Multiview desk»** for Behringer
  X-Touch Mini and Korg nanoKONTROL2: row 1 — Preview, row 2 — Program, fader — T-bar (soft takeover).
- **«Analytics»**: load, render, recording, every stream platform, frames of every input. The «Copy»
  button takes the whole table as text.
- The load line at the very bottom: CPU, GPU, encoder, frame render and drops — always one line (a smaller font
  in a narrow window; the card's full name in its tooltip). Red means overload.

### Own switching per screen (screen buses)

Each screen has a program channel of its own — for the case «the OB-van camera is on air, the LED wall gets
its own clips». **«Screens ▴»** in the strip at the bottom lists every screen (S1–S4, more with more
monitors) with what is on it, checked when it shows something (right click on a screen — its menu):

- choose a clip in **Preview** → **click S2** (or **Alt+2**) → the clip goes to screen 2 and **starts playing at
  once**, with the screen's own transition (CUT / FADE / MERGE-like soft fade, frame-exact on the GPU). The
  program does not change. Pick the next clip and send it the same way — a transition on the screen.
- **Right click** on a screen button: any input to the screen, to black (fade) / clear at once, the default
  transition and duration, how the clip starts (**from the start** — default, **from where it is**, or **as its
  off-air mode**), the sound (**silent** — default for an LED, or into a bus, e.g. the hall PA on bus B; it fades
  in / out with the screen transition), show on the monitor, screens in the multiview.
- **One playback**: a clip on a screen is the same playback as on the program. Taking it to air or into an
  overlay shows exactly the frame the screen shows — no restart, no pause; taking it off air, it plays on on the
  screen. «From the start» while the clip is visible on the program restarts it there too — the strip warns.
- **Monitors are numbered as in Windows** (`\\.\DISPLAY1`, 2 … — the numbers of «Identify» in the Windows display
  settings), not by the order Qt lists them: screen **S1 goes to monitor 1, S2 to monitor 2**, and so on. A monitor
  shows only its own screen; an old binding from an earlier project is corrected when it is loaded. Right click →
  **«Monitor: …»** sends a screen to any other monitor (the strip then says **«S1 → monitor 2»**) or to none; the
  menu and the tooltip show the monitor's name, resolution and «MyOBS main window».
- A screen's window is put on its monitor by the Windows monitor handle (HMONITOR), not by a name: Qt 6 names a
  monitor by its friendly name («DELL U2720Q»), which made 0.11 leave every output on the main monitor. The log
  lists the monitors at start and at every send (Qt name, Windows device, number, rectangle, DPI) and where the
  screen's window really is (OK or WRONG MONITOR).
- A send switches that monitor to the screen's own switching. On the **monitor of the MyOBS window** the first
  click asks «Monitor 1 is the screen of the MyOBS window. Show S1 over it?» (remembered for the monitor); the
  menu item **«Show on the monitor of the MyOBS window»** changes it at any time. Otherwise the screen runs and
  is seen on the strip (a one-line note) and in the multiview. A monitor unplugged takes its output with it —
  nothing jumps onto another monitor — and gets it back when it returns. Tiles show a blue **«S2»** badge when the input is on
  a screen; the multiview shows the screens after the inputs (blue frames).
- Commands (category «Screens»; hot keys, MIDI, OSC, triggers): `screen/send <screen> [input|preview]
  [cut|fade|merge] [ms] [restart|continue|offair]`, `screen/fade <screen> <ms>`, `screen/black <screen> [ms]`,
  `screen/sound <screen> off|M|A|B…`. Hot keys Alt+1…4 = Preview to screen 1…4 (added where the key is free).

## Recording

- **● Record** — program recording. After «stop» the button shows «● Saving…» while the file is
  being finished. The program output does not freeze meanwhile.
- Right click on «● Record»: sound tracks (Master, bus A, bus B), recordings folder, open the folder.
- **File → Settings → Recording**: folder (default `Videos\MyOBS`), file name, container
  (MP4 recommended — hybrid: readable even after a crash; MOV hybrid; MKV), encoder NVENC / AMF / QSV / x264,
  CBR / VBR / CQP, bitrate, keyframe, preset, AAC audio.
- **● REC** on a tile — a separate recording of the input (its picture and its sound before Automix) into
  the same folder, with the same encoder settings.

## MyOBS Encoder

A program of its own (shortcut **MyOBS Encoder** in the Start menu, installed by the same MyOBS-Setup) prepares
clips for the show: it brings them to the working codec in which the «Clip» input seeks instantly. As simple as
Resolume Alley: drop the files, pick a preset, press **Start**.

- **Working codec** — what MyOBS records itself: H.264 High 4:2:0 8 bit, a key frame every 10 frames, no
  B-frames, CBR 40 Mbit/s, constant frame rate (phone VFR becomes CFR), progressive (interlaced is deinterlaced
  with bwdif), Rec.709 limited, sound **AAC 320 kbit/s in MP4** by default, or PCM 16 / 24 bit 48 kHz in MOV (MP4 does not carry PCM). Why PCM: after
  a seek every sample is exact and there is nothing to decode — the clip jumps without a click; with AAC the
  first block after a seek is not exact (an automatic test checks it). AAC when the file size matters.
- **Encoder**: NVIDIA NVENC; without it AMD AMF, Intel Quick Sync, x264 (processor). The graphics card is chosen
  by its name, as in MyOBS (by default the one MyOBS draws on). «Encodes on» shows which encoder really opens on
  this computer.
- **Presets**: «Working codec 1080p50», «As the MyOBS project» (the project's size and rate), «4K 2160p50», «As
  the source»; size and rate can be chosen by hand too. A picture of another shape is fitted with bands.
- **Normalisation**: deinterlace (automatic / always / never); loudness by EBU R128 — −23 LUFS (TV) or −16 LUFS
  (internet): one gain for the whole file, peak never above −1 dBFS.
- **Queue**: name, length, the source's format (codec, size, rate, interlace, sound), in / out, status and
  progress; **Start**, **Stop**, **Cancel file**, time left, an error log. The order is set by dragging a row
  (or «Higher / Lower in the queue» in the row menu): the first file still waiting is the one that runs next. Results next to the source or in a
  folder of your own, the name by a pattern (`{name}_work`, `{preset}`, `{in}`, `{out}`), «overwrite / skip».
  The source is never overwritten.
- **Preview and trimming**: click a file — a player with a seek bar and in / out brackets (drag them with the
  mouse). Keys as in editing programs: **Space** play / pause; **J / K / L** back / pause / forward, J or L
  again — faster (2×, 4×, 8×); **← →** one frame, **Shift + ← →** 10 frames; **I / O** in / out, **Alt + I /
  Alt + O** clear; **Home / End** first / last frame. Only the range in–out is encoded, exact to the frame.
- **With MyOBS**: right click on a clip tile → «Encode to the working codec…» (this clip with its in / out),
  «Encode several clips…», «All project clips not in the working codec». The Encoder opens or wakes up and the
  files go into its queue. A clip tile shows its codec: «H.264 ✓» — working, «⟳ ProRes» — not (why: in the tool
  tip). When the file is ready, MyOBS offers to swap the clip's source: in / out are recomputed, every setting of
  the clip stays, the old file is not deleted. A clip on air or in an overlay is never touched: the swap waits
  and happens by itself when the clip leaves the air (a note «⟳ new file after the air» in the switching row).
- **No background encoding during a show.** MyOBS itself never encodes. When MyOBS is on air (stream, recording,
  SRT outputs), the Encoder shows a red warning; the queue starts only after a confirmation and runs at low
  process priority.
- Built on the FFmpeg libraries MyOBS already has (the ones the «Clip» input decodes with): no separate
  ffmpeg.exe, every frame and range under the program's control.
- Language: English / Русский / Қазақша (the list on top; by default the language of MyOBS).

## Streaming

The arrow **▾** of **● Live** (or a right click on it) opens the platforms window: add a platform, server address and key, «Start all» /
«Stop all» and Start / Stop for each. **● Live** over PROGRAM starts all platforms.
The picture is encoded once and goes to all platforms. Each platform reconnects by itself; the window
shows the state, bitrate, lost frames and congestion.

Where to get the address and the key:

| Platform | Where |
|---|---|
| YouTube | YouTube Studio → «Create» → «Go live» → «Stream key». The RTMPS address is already filled in |
| Telegram | Channel or group → «Live stream» → «Start with…» → «Server URL» and «Stream key» |
| Instagram | Instagram on a computer: «Create» → «Live» → «Stream URL» and «Stream key» (the key is for one broadcast) |
| TikTok | TikTok LIVE Center / LIVE Studio: «Server URL» and «Stream Key» (not every account has a key) |
| Custom server | RTMP or RTMPS: address and key |

SRT is not in «Stream» any more: SRT outputs are in Settings → «NDI / SRT outputs» (older SRT platforms moved
there by themselves).

Also in the list: Facebook, VK Video, Twitch. Keys are kept only on this computer.

## Network inputs and NDI / SRT outputs

**«+ SRT»** adds an SRT input: *listener* (MyOBS waits on a port, 9000 for the first input — give the
sender `srt://<this computer's IP>:9000`) or *caller* (MyOBS calls `srt://server:port`), latency in ms,
passphrase (10–79 characters) and key length, stream id. Every field shows a grey example, and under it a line
«Example:» with the whole address, every sign included: caller `srt://192.168.1.50:9000?mode=caller&latency=200`,
listener `srt://:9000?mode=listener`, with a passphrase `…&passphrase=MyShowSecret2026`, to this same computer:
the SRT output Caller to `127.0.0.1:9000`, the input Listener on 9000; how to type it in vMix, Larix and OBS
(OBS counts latency in microseconds: `latency=200000`). **«Copy the address for the sender»** puts the full
address with this computer's IP on the clipboard. In an `srt://` address MyOBS reads `latency` as milliseconds
up to 9999 and as microseconds above. **«+ URL»** takes any network address: RTMP, RTSP (IP cameras), HLS
(`.m3u8`), UDP, HTTP, SRT. **«Decode video on»**: Auto (the graphics card that draws the program, its name in
brackets), the processor, or any graphics card of the computer by name (NVIDIA, AMD / Intel integrated); a card
other than the drawing one copies every frame through memory (the window says so). The same choice is in the
properties of clips and calls. AAC / Opus sound goes to the mixer. The input reconnects by itself and keeps the last picture meanwhile;
its tile shows the bitrate and RTT (tooltip: lost / recovered / dropped packets, SRT latency, decoder), the
same numbers are in «Analytics». Right click → «Reconnect» (command `input/reconnect <input>`).

**Settings → «NDI / SRT outputs»**:

- **NDI outputs** — the program, Preview, the program without overlays, the multiview, any screen or one
  input as an NDI source on the network (receivers see «COMPUTER (name)»), with one sound bus (or none).
  Start / Stop for each. **«When it starts»**: By hand, When MyOBS starts, Together with «● Live», Together
  with «● Record» (starts and stops with it; if it cannot start, the warning line and «Analytics» say so — the
  stream and the recording go on). Any input also has «NDI out» in its tile
  menu. Needs the NDI Runtime (NDI Tools) installed. Program goes out as the engine renders it; every other
  picture is rendered once more (graphics card load), «Analytics» shows each output's receivers, tally,
  frame rate and its cost per frame.
- **SRT outputs** — on the same tab, with the same choice of picture (program, Preview, program without
  overlays, multiview, a screen, one input) and sound bus as NDI: caller or listener, address, port, latency,
  passphrase, key length, stream id, each field with an example; the receiver's full address (with this
  computer's IP) and **«Copy the address for the receiver»**. MPEG-TS (headers at every key frame) with the
  encoder settings of «Stream»; Program shares the encoder of the recording, any other picture is rendered and
  encoded on its own. Each reconnects by itself; «When it starts» as for NDI. The «SRT (own server)»
  platforms of older versions (and custom `srt://` addresses) moved here with all their settings.
- **NDI sound and picture** carry time codes of one clock (the engine's frame and sound time stamps), so they
  do not drift apart on long shows; «Analytics» shows sound against picture and its drift since the start
  (a test runs 10 minutes of engine time: less than one frame, no build-up).

Recording, many platforms, several NDI outputs and SRT outputs run at the same time. Commands (category
«Outputs»): `ndi/start [name]`, `ndi/stop [name]`, `srt/start [name]`, `srt/stop [name]`,
`input/reconnect <input>`.

## Virtual camera «MyOBS Camera» (Zoom, Skype, Telegram, WhatsApp, browser)

MyOBS shows the show as an ordinary Windows webcam — **«MyOBS Camera»** — with sound through the free virtual cable
**VB-CABLE**. Settings → «Outputs» → the «Virtual camera» card.

- **Picture**: the program, the program without overlays, Preview, the multiview, a screen, any input. **Size**: as the
  project (at most 1920×1080) or 1280×720 / 1920×1080; the project's frame rate, NV12.
- **When it starts**: by hand (Start / Stop), when MyOBS starts, with «● Live» or «● Record». Commands for hot keys, MIDI,
  OSC and triggers: `vcam/start`, `vcam/stop`, `vcam/toggle`, `vcam/source program | clean | preview | multiview | screen 2 | input 3`.
- While it is stopped (or MyOBS is closed) the camera shows «MyOBS — camera stopped», never a frozen frame.
- The MyOBS installer registers the camera (as administrator), the uninstaller removes it. Windows 11: a Media Foundation
  camera (browsers, Store apps and every program see it); Windows 10: a DirectShow camera (64- and 32-bit).

**Sound.** Install VB-CABLE from <https://vb-audio.com/Cable/> (button «Download VB-CABLE…» on the card) and restart.
MyOBS finds «CABLE Input», sets it to 48 kHz stereo and sends the chosen bus (Master or A–G) **minus the calls** there —
the other side never hears itself (no echo). In the call program choose the microphone **«CABLE Output»**. Without
VB-CABLE the camera works without sound. Sound and picture leave on the engine's clock and the sound follows the
device's clock (resampler ±0.1 %), so they never drift apart. Sound delay: «Auto» (measured) or by hand −500…+500 ms.
«Sync test»: a flash and a beep every second — check them at the other side.

**Steps:**
1. In MyOBS: Settings → «Outputs» → «Virtual camera» → Start.
2. **Zoom** (app): Settings → Video → Camera «MyOBS Camera»; Audio → Microphone «CABLE Output (VB-Audio Virtual Cable)»;
   turn off «Automatically adjust microphone volume». **Zoom in a browser**: as in step 5.
3. **Telegram Desktop**: Settings → Speakers and Camera (Calls) → Camera «MyOBS Camera», Microphone «CABLE Output».
4. **WhatsApp** (Windows app): during a call «…» → Camera «MyOBS Camera», Microphone «CABLE Output» (or Settings → Calls).
5. **Google Meet / any site in Chrome or Edge**: the camera icon in the address bar (or ⚙ in Meet) → Camera «MyOBS Camera»,
   Microphone «CABLE Output»; allow the site to use the camera.
6. **Skype / Teams / vMix**: choose the same «MyOBS Camera» and «CABLE Output» in their video and audio settings.

Working with each program can only be checked on a real PC (the build server has neither these programs nor VB-CABLE).

## Hotkeys

Changed in **File → Hotkeys…**: a table of bindings «key — function — parameters», as in vMix.
**Add…** — press the key (with Ctrl / Shift / Alt; the numeric keypad keys are separate, «Num+1»),
choose the category on the left (Transitions, Inputs, Sound, Overlays, Screens, Clips, Recording /
Stream, Calls, Triggers, Multiview, General) and the function on the right (search), fill in its
parameters (input, transition and duration, bus, channel, screen, device, on / off / toggle). Every
command of the program can have a key; one function per key. For example «1» → «Input to air», input 1,
FADE 800 ms. **Export… / Import…** — the table as a file. They work while the main window is active
and the cursor is not in a text field. The main window's buttons do not take the keyboard: Space always plays / pauses the Preview clip (CUT is Ctrl+Space).
While a fader, a knob, a slider or a list holds the focus, the hot keys of **the arrows, Home and End** stand
back - those keys move the fader itself; every other hot key (Ctrl+Space = CUT, Space = clip play / pause) works as usual. In a text field no
hot key fires at all.

Default keys:

| Key | Action |
|---|---|
| Ctrl+Space | CUT — Preview to air |
| Space | Play / pause of the clip in Preview |
| Enter | FADE — Preview to air with a transition |
| M | MERGE — Preview to air with the Merge transition |
| — (set it) | Stinger 1, Stinger 2 |
| Ctrl+R | Recording start / stop |
| — (set it) | Stream start / stop (all platforms) |
| Esc | Turn off all screens |
| 1 … 9 | Input 1…9 to Preview |
| Ctrl+1 … Ctrl+9 | Input 1…9 to air (its own or the default transition) |
| Ctrl+S | Save the project |

## MIDI controllers

Any MIDI controller can run the show: **File → MIDI controllers…** (Settings → MIDI).

- **Devices**: every MIDI input of Windows with an activity LED (green while it sends). A controller
  plugged in while the program runs works at once; pulled out and plugged in again — it is opened
  again. Several controllers at once. A device can be switched off with its check box. «busy» —
  another program holds it (without Windows MIDI Services only one program can open a port).
- **Bindings**: control (device or «any device», CC / Note / Pitch bend 14-bit / Program change,
  channel, number) → any function of the command catalogue with its parameters (the same list as
  hotkeys). Buttons: **trigger** (on press), **toggle** (on / off — the program's state is used),
  **momentary** (on while held). Faders and knobs put their value into a parameter of the function:
  input fader (`volume`), bus fader (`bus`), headphones (`headphones/volume`), **T-bar** (`tbar`),
  gain (`gain`, `bus/gain`, −40…+40 dB), balance (`balance`), clip jog (`clip/step`). Fader modes: **absolute**,
  **soft takeover** (the control acts only after it passes the program's value — no jumps),
  **relative encoders** (two's complement / binary offset / sign-magnitude). Volume faders go along
  the console travel (0 dB at 3/4).
- **MIDI Learn**: «MIDI Learn…», then click a button or move a fader in MyOBS (a tile, CUT, a mixer
  fader…) and press / move the control on the controller (any order). Or in the binding
  dialog: «Learn: move the control».
- **Feedback** (per binding): LEDs show tally (Program / Preview of the bound input, with their own
  values or colours), the on / off state (Звук, Автомикс, solo, overlay on air, recording, stream);
  motor faders and LED rings follow the value — also when the mouse, a trigger or another control
  moved it.
- **Presets**: Behringer X-Touch Mini (standard mode), Korg nanoKONTROL2 (for its LEDs set «LED Mode:
  External» in KORG KONTROL Editor), Akai MIDImix, Akai APC mini mk2 — faders → inputs 1–8, buttons →
  sound on / off, Preview / Program, CUT / FADE; everything editable.
- **Export / import** as JSON. The mapping is kept on this computer; «Keep the mapping in the project
  too» puts it into the project as well (a project with its own mapping uses it).
- **Monitor** (`midi/monitor`): every incoming message and what it ran — for setting up. MIDI clock
  and active sensing are ignored.
- The MIDI bindings are also rows of the hotkeys table (column «Key / MIDI»).
- Commands: `midi/learn`, `midi/monitor`, `tbar <0–100>` (also over OSC).

## Network control (OSC)

**File → Settings → OSC**: «Accept OSC commands over the network (UDP)», port (default 8000),
sending the state back (tally: `/myobs/tally/program n`, `/myobs/tally/preview n`,
`/myobs/record/state 1|0`). The «Try a command» field and the full list are there too.

### OSC out — show control (Resolume, QLab, lighting desks, Companion)

- **Settings → OSC → Devices**: name, **Computer (IP)** (127.0.0.1 — this computer), **Port**, program.
  Buttons «+ Resolume Arena» (port 7000), «+ QLab» (53000), «+ Bitfocus Companion» (12321), «+ ETC Eos» (the
  UDP RX port set on the desk; ETC suggests 8000), «+ Other».
- **«Send OSC»** (trigger action, hot key, MIDI, tile menu «On air: send OSC…») in plain fields: **Device**
  (a saved one or by hand), **Computer (IP)**, **Port**, **Command (OSC address)** with examples of the
  device in the list, **Value**: no value / number / fraction / text / on-off. Examples:
  Resolume `/composition/layers/1/clips/1/connect` 1, `/composition/layers/1/video/opacity` 0.5;
  QLab `/go`, `/cue/1/start`; Companion `/location/1/0/0/press` (older `/press/bank/1/1` when «deprecated OSC»
  is on in Companion); Eos `/eos/cue/1/fire`. **«Send now»** sends it at once, a small monitor under it shows
  what went out and what came in. Command line: `osc/send <device | IP:port> <command> [value]`, value typed
  `i:1`, `f:0.5`, `s:text`, `true` / `false`.
- **OSC monitor** on the same page: every message sent (→) and received (←) with its time.

A command address: `/myobs/` + name, for example `/myobs/fade 1500`. An input is a number from 1 or a
name in quotes. Buttons, hotkeys, triggers and OSC call the same commands.

| Command | Arguments | What it does |
|---|---|---|
| `cut` | | CUT: Preview to air |
| `fade` | `[ms]` | FADE (no number — the duration from the window) |
| `preview` | `<input>` | Input to Preview |
| `program` | `<input>` | Input straight to air (CUT) |
| `program/fade` | `<input> [ms]` | Input to air with a FADE transition |
| `merge` | `[ms] [linear\|inout\|out\|overshoot] [fade\|cut\|after] [keep\|reorder]` | MERGE (no number — the duration from the window; the words override the MERGE settings) |
| `program/merge` | `<input> [ms] [easing] [rest] [order]` | Input to air with a MERGE transition |
| `stinger` | `<1\|2> [input]` | Preview (or the input) to air with stinger 1 or 2 |
| `browser/refresh` | `<input>` | Browser: load the page again |
| `browser/interact` | `<input>` | Browser: open the «Interact» window of its page |
| `record/start`, `record/stop`, `record/toggle` | | Program recording |
| `record/input` | `<input> [1\|0]` | Separate recording of an input |
| `stream/start`, `stream/stop` | `[platform]` | Stream: all platforms or one |
| `stream/toggle` | | Stream start / stop |
| `overlay` | `<channel 1–4> show\|hide\|toggle [input]`, `input <input>`, `transition cut\|fade\|slide [ms]` | Overlays |
| `screen` | `<screen> off\|program\|clean\|preview\|<input>` | What a screen shows (number from 1) |
| `screens/off` | | Turn off all screens |
| `volume` | `<input> <dB> [over s]` | Input volume, smoothly over N seconds |
| `audio` | `<input> [on\|off\|toggle]` | Input sound on / off (the «Audio» button) |
| `automix` | `<input> [on\|off\|toggle]` | Input automix (the sound follows the picture) |
| `bus` | `<M\|A…G> <dB> [over s]` | Bus volume |
| `bus/mute` | `<M\|A…G> [1\|0]` | Bus off / on |
| `bus/solo` | `<M\|A…G> [on\|off\|toggle]` | Bus solo in the headphones |
| `bus/master` | `<A…G> [on\|off\|toggle]` | Bus «M» button: the bus into Master too |
| `bus/device` | `<M\|A…G> <device\|stream\|calls> [on\|off\|toggle]` | Where a bus goes |
| `route` | `<input> <M\|A…G> [on\|off\|toggle]` | Input sound to a bus / off a bus |
| `solo` | `<input> [on\|off\|toggle\|add]` | Input solo in the headphones (add — with the others) |
| `solo/off` | | All solo off |
| `headphones/source` | `<M\|A…G\|none>` | What the headphones hear without solo |
| `headphones/volume` | `<dB> [over s]` | Headphones volume |
| `headphones/device` | `<device\|none>` | Headphones device |
| `gain` | `<input> <dB>` | Input gain before the fader (−∞…+40 dB) |
| `balance` | `<input> <−100…100>` | Input balance |
| `send` | `<input> <M\|A…G> <dB>` | Input send level to a bus |
| `delay` | `<input> <ms>` | Input sound delay |
| `effect` | `<input> gate\|compressor\|eq\|limiter [on\|off\|toggle]` | Input effect on / off |
| `bus/gain` | `<M\|A…G> <dB>` | Gain of a bus or Master before its processing (−∞…+40 dB) |
| `trigger` | `<input> onair\|offair\|ended\|zero` | Run the input's triggers (on air / off air / end of video / timer at zero) |
| `timer` | `<input> start\|pause\|toggle\|reset\|set <time>\|add <s>` | Timer of a title: start, pause, reset, set (05:00; 19:00 for «to a time of day»), add seconds (−10 takes away) |
| `title` | `<input> in\|out\|toggle\|text <title> [subtitle]` | Title: in / out animation, or a new text (smoothly on air) |
| `tab` | `<tab>` | Open an inputs tab (0 — «All») |
| `mixer` | `[1\|0]` | Mixer panel |
| `multiview` | `[1\|0]` | Multiview window |

Examples: `program 3`, `volume "Microphone 1" -6 2`, `bus A -10`, `overlay 1 toggle 5`, `route 2 A 1`.

## Logs

Every start writes its own log to `%LOCALAPPDATA%\MyOBS\logs` (for example
`C:\Users\<name>\AppData\Local\MyOBS\logs`). Open it: **Help → Open the logs folder**.
The build version and commit are in **Help → About** and in the first line of the log.
With any problem, attach the log of that start.

If the program crashes, it writes a crash report to `%LOCALAPPDATA%\MyOBS\crashes`
(`C:\Users\<name>\AppData\Local\MyOBS\crashes`): `myobs-crash-<date_time>.dmp` (a minidump: where it
happened, every thread's stack) and `myobs-crash-<date_time>.txt` (the error, the module and the log of
that start). Send both files.

## Known limits of the beta

- No keying (chroma key) or merged platform chat yet.
- A stinger is kept in memory whole (up to 10 s; a 2 s 1080p50 video takes about 0.8 GB of RAM).
- The «Browser» input adds the browser engine to the installation (about 250 MB). The first page
  opens in 1–3 seconds (the browser process starts).
- Calls need the internet and the public VDO.Ninja server. If the guest's network blocks a direct
  connection, the call may not connect.
- An Instagram key works for one broadcast; not every TikTok account has a key.
- The project format (size, frame rate, 16:9 / 9:16) changes only with a restart; the program does it by itself
  after you confirm it.
- The build is checked by automatic tests on a virtual machine without a GPU (software rendering).
  NVENC, DeckLink, NDI and real cameras are checked on real hardware.

## Building from source

Built automatically on GitHub (the **Actions** tab): the OBS engine is built once and cached, then
the program, the automatic tests, the installer and its check (silent install, start, uninstall).
Locally on Windows (Visual Studio 2026, CMake 3.28+):

```
pwsh ci/build-engine.ps1
pwsh ci/build-app.ps1
pwsh ci/run-tests.ps1
pwsh ci/build-installer.ps1
```

Interface texts are English in the code (`TR("Context", "text")`); the Russian and Kazakh translations
are Qt Linguist files in `app/translations/` (update them with the `update_translations` target or with
`lupdate -tr-function-alias translate+=TR -locations none -no-obsolete app core plugins -ts app/translations/myobs_ru.ts app/translations/myobs_kk.ts`).

## How it is made

The program is written with **[Claude Code](https://claude.com/claude-code)** — Anthropic's AI agent
for software development, model **Claude Opus 5.5**. A human sets the tasks, tests each stage on real
hardware and makes the decisions; Claude writes the code, the tests and the CI.

## ❤️ Support the dev

<a href="https://ushtozhish.github.io/support/"><img src="docs/support/support-en.svg" width="880" alt="Support the dev — Kaspi, page with a copy button"></a>

> [!TIP]
> Free and open source. If it helped you, chip in what you like — a voluntary gift, nothing in return, the tool stays free for everyone.
>
> - 🇰🇿 **Kaspi:** `4400 4303 6234 6964` (Artem V. — check the name before sending)
> - 📱 **Page with a copy button:** https://ushtozhish.github.io/support/
>
> 🇷🇺 **Поддержи по-братски:** Kaspi `4400 4303 6234 6964` (проверь имя: Артём В.). Добровольно и безвозмездно. · 🇰🇿 **Бауырша қолда:** [қолдау беті](https://ushtozhish.github.io/support/)

## License

GPL-2.0-or-later for the MyOBS code; the calls module (obs-vdoninja, GPL-3.0) makes the distributed
program GPL-3.0. Engine: [OBS Studio](https://github.com/obsproject/obs-studio) (libobs) — thanks to
its authors. Not affiliated with or endorsed by the OBS Project.
