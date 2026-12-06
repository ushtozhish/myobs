# MyOBS — brief for developers and agents

Read this first. Then read the code you touch.

## Product
MyOBS is a live-broadcast switcher (vMix-style) for an experienced live operator (10 years of live shows).
Own Qt 6 application on top of libobs (OBS engine as a library; OBS Studio UI not used). License GPL-3.0.
UI language: Russian. Windows 10/11 x64. Operator's PC: RTX 2080 Super, 32 GB RAM.

Goal now: bring the program to an almost-final version WITHOUT asking the operator anything —
everything he wants is listed below. Nothing half-done: each feature must work end to end,
be covered by an automated test where possible, and look right on the CI demo screenshots.

## Requirements (from the operator)
Switching
- Inputs as tiles: click on the picture = straight to air (CUT); click on the name bar = to Preview.
  Right click = menu. Under the picture: overlay buttons 1–4, ● REC (record this input), ⚡ (has triggers).
- CUT / FADE / (Merge) exactly on a frame tick; clicks during a transition queue (last wins: Switcher::PushOnAirLocked
  replaces a waiting on-air request while a transition runs). No T-bar slider in the window (MIDI fader / command `tbar`).
- Tiles of a fixed size, never stretched; texts never cut off (wrap/elide + tooltip, buttons grow).
- Input order («Input order» rule): tiles are dragged to reorder (InputsPanel::MoveInput, Switcher::MoveInput, command
  `input/move`). The input's NUMBER is its position (vMix): tiles, multiview and numbers in command lines (hot keys,
  MIDI, OSC) resolve at run time. What was chosen from a list holds the input itself (triggers + their command
  valueInputs, layers, overlays, screens, call return) and follows it; positions saved in the project are rewritten
  on a move (screens' InputMoved, overlays SaveSettings, SaveInputs). A move never touches the picture on air.
  Clip tile: four icon buttons once / backwards / loop / ping-pong (backwards + loop = reverseloop). Tests: tests/reorder-tests.hpp, demo DemoReorder.
- Input tabs. Project format chosen per project: 16:9 or 9:16 (vertical tiles 9:16 with sound column on the right).
Inputs: clip (own myobs-clip), image, colour, camera (dshow), DeckLink, NDI (own myobs-ndi), call (VDO.Ninja), browser.
Clips: loop, three off-air modes (pause & resume / from start / keep playing), precise seek, click-free sound.
Clip rules (plugins/myobs-clip): the play mode (once/backwards/loop/ping-pong) works ON AIR only; off air the rule
  «offair» decides (1 from the start: stands on the in point; 0 pause: stands where it left; 2 keeps playing in its mode).
  Only rule 2 or an explicit off-air play (▶ under Preview, clip/play, media/play, a trigger: forced_) runs it off air;
  forced_ ends when the clip goes on air (asked on air: ignored), so a loop never keeps a clip running. On air = libobs
  active (program, overlay/layer on air, screen bus, NDI output, call return). Tests: tests/clipoffair-tests.hpp.
Preview clip editing keys: shared layout core/editkeys.hpp (J/K/L, arrows, I/O, Alt+I/O, Home/End -> commands
  clip/jog|nudge|mark|unmark|goto; default hot keys added once, «hotkeys/clipKeysAdded»), actions core/clipkeys.hpp:
  Preview clip only, refused (Result::OnAir + note in the Preview seek bar) when the clip is on air anywhere.
  Shuttle = clip proc «shuttle» (off air only, silent, stops at in/out). Space stays CUT.

Sound (like vMix 28 Audio Mixer)
- Mixer panel on the right, opened by «Микшер», 📌 pins it; unpinned = an ordinary window (title bar, any monitor, «On top» =
  owned by the main window; place in mixer/floatRect, off-screen -> the MyOBS window's monitor; main.cpp FloatMixer). Top: Master + buses A..G (up to 8; libobs has 6 mixes,
  so only M..E can go to «стрим и запись»): meter, BIG fader, «Звук» on/off, S (bus solo), «M» (bus also into
  Master), destination (stream & record / audio devices / a call / all calls).
- Headphones (🎧): device, own volume, source while nothing is soloed (Master default / a bus / nothing); while any
  input or bus is soloed only the soloed ones (inputs AFL default or PFL, Settings → Звук). Label «Наушники: …» /
  «Соло: …». Solo never changes the broadcast.
- Every channel strip: meter, big fader, «Звук» (on/off = source mute inverted, lit green when ON), S (solo: click
  exclusive, Ctrl/right click add), M/A/B bus buttons, «Автомикс» (sound follows picture; formerly AFV), ⚙ audio
  settings (balance, delay, per-bus send levels) and the processing core/audiofx.hpp: trim → gate → parametric EQ
  → compressor → limiter, one chain per input (libobs filter on queued sound, the router for clips) and per bus.
  Every gain (trim, bus / Master gain, sends, makeup) goes to +40 dB (fx::kGainMaxDb); the EQ has an output gain
  ±24 dB. Sound settings use knobs / sliders (app/knob.hpp), the EQ graph has SoundFlow's Q / slope triangles.
  18+ channels: narrow strips in rows. Filters: Все / Звук в шины / Камеры / Мики / Звонки / Медиа.
- Automix sound fades out/in over every transition (CUT: short ramp, Settings → Звук, default 40 ms; stinger:
  out until its cut point, in after it). Triggers and «volume» move the REAL fader («как было» = before the trigger).
- Sound code: core/audiobus.* (router, solo, headphones, fader automation), app/soundstate.hpp (headphones settings,
  per-input extras save/load), app/audiodialog.hpp, app/mixer.hpp.
- Self-rendering sound (clip, stinger: proc get_sound_source) bypasses libobs' audio filters and sync offset, so the
  router applies them itself: `myobs::EffectsHost(input)` is where an input's effect filters live (the input, or a
  private «myobs_effects_host» source the router pushes the tick through); delay = the input's sync offset.
- Mix-minus: `AudioBus::SetSinkMinus(sink, inputs)` - a sink (a call's return) never gets those inputs, also through
  buses mixed into Master («M»); Calls::Attach sets it for every call. «Master minus the guest» keeps him in Master.
- Tile shows level + fader in sync with the mixer; «🔊 Звук на плитках» shows/hides it.
- New input goes to Master only (bus M), the operator enables others himself.
- Each audio output device appears in routing automatically; synchronous sound on all devices (drift buffer).
- Faders must be easy to grab: wide handles, drag anywhere on the strip, mouse wheel, double-click = 0 dB,
  value in dB shown, Ctrl+drag = fine.

Triggers (per input)
- Events: goes on air / goes off air / video ended. Actions: volume with ramp over N s (incl. «as it was»),
  what a screen shows, overlay, go to air, recorder, what to send to a guest. «Sound follows picture, smoothly over N s».
- Example «lunch»: placeholder on air → its sound fades in, studio camera and mic fade to zero, LED shows the placeholder;
  coming back restores everything. Crossfade studio → clip; studio → ad: studio fades to zero, the ad comes in flat.
- Automatic fader moves must be visible on faders/meters.
- Code: core/triggers.* (events, actions, project JSON without Qt, shared with tests), Switcher (firing, scheduling
  on ticks, `SetCommandHandler`, `SetGlobalTriggers`, `TestFire`, `PlayOffAir`), app/triggers_ui.hpp (editor; the
  command action uses hotkeys::FunctionPicker). Action `Kind::Command` = any catalogue command (values + valueInputs,
  «@self»), so a new command is a trigger action with no trigger code. New events / kinds: append only (saved as ints).
  Off-air play: AudioBus::SetLive (Automix treats the input as on air), clip proc `offair_play`, audio file input =
  ffmpeg_source (clipcontrol.hpp AudioFileSettings). Tests: tests/trigger-tests.hpp.

Calls (VDO.Ninja, third_party/obs-vdoninja)
- «+ Звонок» gives a ready guest link (copy button); the guest opens it on a phone/PC browser and appears in the input.
  MUST really work end to end (the operator tested: link sent to his phone, nothing arrived).
- Call tile: ducking of the room (when the guest talks, chosen inputs duck), return feed to the guest
  (mix-minus: the program sound without the guest himself, chosen bus), optionally return video (program).
- Bad networks (phones): the receiver does NACK (RTX repair), real RTCP receiver reports, PLI once per RTT,
  REMB from its own estimate (loss + delay trend) under the guest quality preset (myobs_call_quality:
  Низкое/Среднее/Высокое/Максимальное, default Среднее = 1280 px box, start 1.2, max 2.5 Mbit/s, "balanced"),
  a video reorder buffer (waits 2.5 RTT + 3 jitter + 100 ms: time for a SECOND repair; a hole given up = a freeze
  until a keyframe, logged «packet(s) not repaired within») and an audio playout timeline (continuous timestamps,
  silence for loss/stalls). Code: vdoninja-receive-control.* (pure, unit-tested), vdoninja-receive-feedback.*.
  Tile/link box/Analytics show bars, bit rate, loss, RTT, jitter, «слабая связь у гостя» (loss > 5 % or
  no picture > 1 s). Test: MYOBS_CALL_TEST_IMPAIR="loss=4,jitter=30" (call-test.cpp).

Call format and return (core/callformat.*, Calls in core/calls.*, app/calls_ui.hpp)
- «Формат гостя» per call (Как у проекта default / 16:9 / 9:16 / 4:3 / 1:1 / Любой), «Картинка в кадре» Заполнить
  (default) / Вписать, hint language EN/RU/KK: the guest link gets VDO.Ninja sender parameters &aspectratio,
  &forcelandscape | &forceportrait, &welcome (hint), &ln=ru. The filter `myobs_call_format` (on every call, Calls::Attach)
  always outputs the format's size (fill = centre crop, fit = bands), holds the last picture while the guest's has no
  size, and turns the picture by the guest page's rotate_video (plugin proc myobs_call_rotation). A guest picture of
  the wrong shape: «⚠ Гость держит телефон вертикально» on the tile and in the call's window.
- «Видео гостю» (program, clean, preview, multiview, any input, a screen bus, black) and «Звук гостю» (Мастер minus the
  guest default, Мастер, bus A–G with / without mix-minus, silence) - chosen in the call's window already at «+ Звонок».
  Changing them never changes the guest link (no &novideo any more) and never restarts the return connection
  (Calls::ReturnStarts); sound changes crossfade in the router (AudioBus kSinkFadeMs, SetSinkMinusEnabled). A deleted
  input shown to a guest -> program without overlays (Calls::InputRemoved). Saved in the call's settings
  (myobs_return_*, myobs_guest_*). Commands call/return, call/sound, call/format. Tests: tests/callformat-tests.hpp,
  call-test (link, 20 live changes during a call).

Screens: full-screen outputs on any monitor/LED: Program, Program without overlays, Preview, Multiview, any input.
Esc turns all off. Controlled by triggers.
Screen buses (core/screenfeeds.* ScreenBuses, app/screens.hpp ScreenOutputs + screensui::Strip): every screen N has its
own switcher (Send/Black queued, executed in the engine tick; CUT / FADE / MERGE = eased fade on the GPU; source
`myobs_screen_bus`). Monitor N shows bus N (Kind::Bus); monitor numbers = Windows \\.\DISPLAYn, never Qt list
order; which monitor shows which bus = core/screenmap.hpp Routing (explicit «S1 → monitor 2», one bus per monitor, old
bindings corrected, MyOBS-window monitor asked once; tests/screenmap-unit.hpp in control-test). Monitor ids = Windows device names: app/monitors.hpp
matches every QScreen to its HMONITOR (Qt 6 QScreen::name() is the FRIENDLY name «DELL U2720Q» on a real PC, never compare it
with szDevice); ScreenWindow is placed natively on that HMONITOR (no Qt full screen), re-placed after WM_DPICHANGED; log
«[MyOBS Screens]» lists monitors at start / every send and «OK / WRONG MONITOR» of each output window. ONE playback: a screen keeps the input active, so program /
overlay never restart or pause it; Restart on a program-visible clip -> SendResult::RestartsProgram (strip warns).
Sound: AudioBus::SetScreenSound(input, busMask, rampMs) - into the screen's bus without automix, max() with routes.
Commands screen/send|fade|black|sound; Alt+1..4. Tests: tests/screenbus-tests.hpp. Multiview: SetExtraTiles.

Overlays: 4 overlay channels (like vMix): content, transition, show/hide; input → channel by buttons 1–4 on the tile.

Outputs
- Recorder: program + separate inputs; settings window (codec NVENC/AMF/QSV/x264, CBR/VBR/CQP, bitrate, keyframe,
  container MKV/MP4/MOV, tracks). Crash-safe (MKV).
- Streaming: one encoder to many platforms (RTMP/RTMPS), each reconnects separately; platforms YouTube,
  Telegram (RTMP key), Instagram, TikTok, custom. Status per platform (bitrate, dropped, reconnecting) in the UI.
  SRT outputs are in «NDI / SRT выходы» (see «Outputs» below).
- Multiview output (program, preview, inputs) for a screen.

Control: command bus — every action is a named command; buttons, hotkeys (settings tab), OSC (UDP, configurable port)
and triggers call the same commands. OSC out to show control: «Отправить OSC» (see «OSC out» below).

Project: Файл → Новый / Открыть / Сохранить / Сохранить как (JSON project file with inputs, tabs, routing, triggers,
screens, overlays, outputs). Autosave and restore of the last project on start.

Monitoring: load line on top (CPU, GPU, encoder, render time, dropped frames); «Аналитика» popup table.
Performance warnings (app/perfmon.hpp): render > 70 % of the frame, render drops, encoder skips, GPU / CPU > 90 %,
UI stalls -> a red line under the load line (tooltip: advice; click: Analytics); Analytics: «Warnings» and the render
cost of every input (libobs source profiler: CPU time of all its render passes per frame).

Delivery: Windows installer .exe (Inno Setup or NSIS, built in CI), shipped inside a .zip; start menu shortcut,
uninstaller, VC++ runtime included. Published to the GitHub release «test-build» (only the newest commit publishes).

## Command registry metadata (core/commands.hpp) — for the hot key dialog, triggers, OSC
Every command in `CommandCatalog()` carries, besides `name / args / title / example`:
- `category` — id of `CommandCategories()` (in UI order): transitions «Переходы», inputs «Входы», sound «Звук»,
  overlays «Оверлеи», screens «Экраны», clips «Клипы», output «Запись/Стрим», calls «Звонки», triggers «Триггеры»,
  general «Общие». A new command MUST get a category, a `display` name and its `params`.
- `display` — short name for lists («FADE», «Audio on / off»); English, shown via `i18n::TrCore(text, "Commands")`.
- `params` — positional parameters in command-line order, `CommandParam{name, type, optional, choices, min, max, def}`;
  `type` is `CommandParamType`: Input (number from 1 or name), Bus (M, A, B…), Ms, Seconds, Db, Channel (overlay 1–4),
  Screen (from 1), Device (an audio device name/id, or `stream`, or `calls`), OnOff (on|off|toggle; missing = toggle),
  Choice (`choices`, first = default), Number, Text. Required parameters come before optional ones.
- `FindCommandDef(name)` looks a command up; `FormatCommandLine(name, values)` builds the line to store/run
  (quotes names with spaces, drops empty trailing values) — the inverse of `CommandBus::Parse`; run it with
  `Commands().RunLine(line)`. control-test checks every command has valid metadata.
Older names still run (not listed): `mute` (use `audio`, inverted), `afv` (use `automix`).

## Layers and colour (core/layers.*, core/colorgrade.*, app/layers_ui.hpp, app/color_ui.hpp)
- Layers: `Switcher::SetLayer(input, slot, LayerSpec)` (slot 0..9, 0 lowest; spec.input = the layer input's source,
  nullptr clears), `SetLayerVisible / ToggleLayer / MoveLayer / Layer / LayerCount / CanBeLayer`. Each filled slot is
  a scene item (our source `myobs_layer`: draws the layer input's scene with opacity and the cut/fade on toggle) in
  the host input's scene, so the composed input is one picture everywhere. Recursion refused in SetLayer.
  Layer sound: `AudioBus::SetSoundFollowers(host, inputs)` - automix of a layer with «sound» follows the host.
  Trigger action `Kind::Layer` (layer, layerOp). Project: input JSON `layers` (inputs by saved position).
- Colour: filter `myobs_color_grade` on the input source; `SetInputGrade / InputGrade / SetInputGradeBypass`.
  Maths and order documented in colorgrade.hpp; `ApplyGrade` is the CPU reference the tests compare the shader with.
  Project: input JSON `grade`. Presets: QSettings `color/presets` (all projects).
- Colour of ONE layer: the same filter on the layer's own source (`myobs_layer`), so it acts after the layer input's
  grade and only in that host: `Switcher::SetLayerGrade / LayerGrade / HasLayerGrade / LayerGraded /
  LayerGradeHolderRef` (kept with the slot; MoveLayer moves it). MERGE draws inputs apart, so MergeElement::grades
  carries the layer grades (innermost first) and ProgramMix runs them on the content (`DrawGraded`, 16-bit float).
  Panel: `ColorPanel::OpenLayer(host, slot)` (header + «Источник / Слой»), «Слои» rows: «Цвет», ◆, right click
  copy / paste / reset. Project: layer JSON `grade`. Command `layercolor`. Tests: video-tests.hpp TestLayerGrade.
- Zones (colorgrade.hpp step 7b, same pass): GradeZone x3 (hue, sat, balance green/magenta + blue/yellow, bright),
  edges zoneLow / zoneHigh / zoneSoft (smoothstep), showZones, GradeCast (near-grey cast removal: hue, width,
  strength, protect, zones). NeutralizeZone / CastHueOf = the eyedroppers (panel tab «Зоны и оттенок», PickView on
  the graded picture); ApplyZonePreset (4 built-ins, replace only zones / cast; colorui::ApplyPreset). Tests:
  TestColorZones (ΔE of cast greys / saturated greens, shadows-only hue, neutral picker, JSON, GPU = CPU, speed).
- Live pictures in Qt widgets without a native display: app/sourcegrab.hpp (CPU readback, ~15 fps).

## Key (core/keyer.*, app/key_ui.hpp «Кей»)
- Filter `myobs_key` on the input source, always UNDER the colour grade (first the key, then the colour:
  PlaceUnderGrade on every SetInputKey). `SetInputKey / InputKey / HasInputKey / RemoveInputKey / SetInputKeyBypass`.
  A new key from the window starts bypassed (on air only after «Кей включён»). Project: input JSON `key`.
- Every pass sets its own values right before its draw: gs_technique_end clears every parameter of the
  effect (effect.c), and a pass whose constants were never set draws NOTHING (Direct3D: «Not all shader
  parameters were set»); gs_effect_loop refuses to start inside a scene's render, so the passes go through
  gs_technique_* (DrawTech), and an unbound texture is never sampled.
- Chroma: screen-relative colour difference in Rec.709 Y'CbCr (video gamma): k = gain·(along − balance·perp)/|S|,
  alpha from range / softness, clip black / white; GPU passes in R16F: matte → shrink/grow (min/max) → Gaussian
  blur → masks (own pass) → final (screen subtraction, spill in the chroma plane with a replacement tone,
  «luma compensation» = how much of Y' stays where the spill was removed). The matte may be taken from the
  pixel with its two half-texel neighbours (2:1:1, «noise»), as the operator's own vMix-like script does.
  Luma: Y' threshold / softness / invert. CPU reference: KeyMatte / KeyPixel / RasterKeyMasks (tests compare).
- Masks: closed outlines of KeyPoint (frame 0..1, handles as offsets, per-point Bezier / straight), rasterised on
  the caller's thread (8 sub-scanlines, exact span coverage, 3× box ≈ Gaussian feather), RGBA8 texture (R garbage,
  G holdout). The window's picture: `DrawKeyView(input, Source | Matte | Result)` (the filter keeps the input it
  received while the window asks, ~1.5 s). Costs: `KeyCosts()`, GPU timers only while «Аналитика» is open.
- Command `key <input> [on|off|toggle] | preset <name> | remove`. Tests: tests/keyer-tests.hpp (keytest::Math,
  engine test «Key»); demo screenshots dpi*_dlg_key_overlay / key_matte / key_mask.
- Input «Цвет» (source `myobs_color`, core/colorsource.*, app/colorinput_ui.hpp): «Сплошной» (colour with opacity,
  screen eyedropper, recent colours QSettings `colorinput/recent`) or «Градиент»; always the project's size. Settings
  mode / color / grad_*; older projects' color_source_v3 settings (color, width, height) read as the same solid colour.
  Gradients: ONE engine core/gradient.* (CPU maths, settings, GPU ramp + `kGradientShader`) for titles and «Цвет»;
  one editor app/gradient_ui.hpp (ColorField, GradientEditor with knob.hpp knobs). Tests: tests/colorinput-tests.hpp.

## Title Designer (core/titledoc.*, core/titlerender.*, core/textraster.*, app/titledesigner.hpp)
- A title with setting `doc_json` (a `title::Doc`, the «.myobstitle» JSON, pictures base64 inside) is drawn by
  `title::Engine`; a title without it (older projects) by the legacy code of titles.cpp, unchanged. The designer
  (titlesui::TitleEditor) converts an old title on opening (`title::FromLegacy`, the 8 templates =
  `BuiltinTemplate`) and writes `doc_json` + `fields` on Apply / OK; Cancel = `obs_source_reset_settings(backup)`.
- Layers: text, rect, ellipse, line, image, logo, timer, group (`parent` = group id; a group draws into a canvas
  texture, then crop / opacity / effects). Box -> parent: T(X,Y) R S T(-anchor*size) (`LocalMatrix`). Every layer
  is drawn once into its texture (`Build`, again only when its look signature changes), effects outline -> shadow
  -> blur there, then placed with `Comp` (crop and typewriter = a clip rect in layer units).
- Animation: tracks of `Keyframe {t, v, ease, gen}`; the simple In / Out / Loop presets make `gen` keys
  (`Regenerate`, again on every change of the layer); a property with own keys is left to them. Phases: In
  0..inEnd, Hold inEnd..outStart (loops when `loopHold`), Out outStart..end. `title::Player` advances by whole
  frame intervals (engine tick: n = round(seconds / interval)), events Appeared / Gone -> TriggerEvent TitleIn /
  TitleOut (Switcher::CheckTimers). Out before going: overlays (titleOut_, as before) and the program
  (`titleWait_`: a CUT / FADE away from a title with `waitOut` waits for TitleOutMs).
- Text: DirectWrite + Direct2D on a DIB (textraster.cpp; kerning, fallback, letter / line spacing, shrink,
  caps, per-character boxes for the typewriter). Fields: settings object `fields` {name: text}, rows in
  `doc.data`, current row `data_row`; `TitleSetField`, `TitleSelectRow`, commands title/set|next|prev|row.
- Designer preview: a private title (TitleScrub / TitlePreviewPlay); undo = JSON snapshots. Demo:
  `DesignerDemoDialogs` (dlg_titledesigner*.png). Tests: tests/titledoc-unit.hpp (control-test),
  tests/titledesigner-tests.hpp (myobs-tests «TitleDesigner»).

## MIDI control (core/midi.hpp, app/midi_app.hpp, app/midi_ui.hpp, app/midi_win.hpp)
- A MIDI binding = a control (device, CC / Note / Pitch bend / Program change, channel, number) -> a command line of
  the catalogue; a fader puts its value into parameter `valueParam` of it. New commands with a numeric parameter can
  be driven by faders without MIDI code; give a feedback state in `Controller::State` (midi_app.hpp) when the command
  has an on/off or a value the controller should show.
- `CommandBus::AddObserver` (MIDI Learn listens to the next command run by a click). Switcher T-bar: `SetTBar(0..1)`,
  command `tbar <0–100>`. Tests: tests/midi-unit.hpp (control-test, no device), tests/midi-tests.hpp (engine).

## Browser input «Взаимодействие» (app/browser_ui.hpp, core/interact.hpp)
- `browserui::Open(source, name, parent)` — the window: a native display in `SourceDisplay::Mode::Native` (the source at
  its own size, letterboxed); mouse / wheel / keys / IME / focus go to the page via obs_source_send_*; points map with
  `myobs::interact::ToSource` (the same `Letterbox` the display draws with; DPI = swap chain px / widget points).
  Hot keys do not fire while it is active (HotkeyManager allows only the main window). Commands `browser/interact`,
  `browser/refresh`. `browserui::PreviewControlFilter`: Ctrl + mouse on PREVIEW -> the page (QSettings browser/previewInteract).
  obs-browser exposes no history (back / forward) and no DevTools. Tests: tests/browser-tests.hpp.
## Zoom (core/zoomclient.*, core/zoombridge.*, app/zoom_ui.hpp, bridges/zoom)
- The Zoom SDK never links into MyOBS: the helper `bridges/zoom` (MIT, own LICENSE) - `myobs-zoom-bridge-mock.exe`
  always built (tests, demo), `zoom/myobs-zoom-bridge.exe` + SDK DLLs only with `-DMYOBS_ZOOM_SDK_DIR` (CI: secrets
  ZOOM_SDK_REPO / ZOOM_SDK_TOKEN, docs/ZOOM_SETUP.md). NEITHER bridge nor the SDK is ever in a public package
  (installer Excludes; the workflow removes them before the test build / artifacts); with the secrets CI puts
  MyOBS-with-Zoom.zip into a release of the private SDK repository. «+ Zoom» shows only when a bridge is installed. Protocol: `bridges/zoom/include/myobs_zoom_ipc.h` (JSON lines over a named
  pipe, shared-memory rings "in<N>" / "ret" with seqlocks; POSIX fallback for development on Linux).
- `zoom::Client` (no engine): starts / restarts the bridge, slots (participant by name, "" first free -> pinned,
  `kSpeaker`), events. Source `myobs_zoom_source` (settings participant / audio / resolution); return feed: view of
  `Calls::ResolveFeed` + AudioBus sink `call:zoom`; `ZoomUpdate()` ~2 Hz from InputsPanel::RefreshCalls.
- Trigger events ZoomSpeaker / ZoomHand / ZoomJoined / ZoomLeft; commands category «zoom». Project keys `zoom/...`;
  Client ID / Secret, sign-in and passwords only in QSettings (DPAPI). Tests: tests/zoom-test.cpp (mock bridge).

## Dialogs (rule for EVERY window of the program)
- A window opens big enough to show ALL its settings: nothing hidden behind the right or bottom edge, the operator
  never has to guess that there is another button. Labels wrap (never widen the window past the screen).
- If the screen is too small the window is limited to the screen's free height and scrolls VERTICALLY; never a
  horizontal cut. app/dialogfit.hpp: AutoFit (installed for the whole application) fits each own dialog when it is
  first shown; call dialogfit::Fit(window, true) after a block unfolds; dialogfit::Problems(window) lists controls
  not in sight. Technical fields of a plugin go into a folded «▸ Дополнительно» block (PropertiesDialog::Options).
- Help text once, short, translated (RU/EN/KK). Strict style: no rounded corners, no gradients, buttons never cut.
- CI demo (100 / 125 / 150 %) opens the main dialogs (a new call, properties of every input type, audio settings,
  a title, settings), checks every control is in sight («demo check») and saves dpi<scale>_dlg_*.png.

## Labels (rule for EVERY label of the program)
- A label never cuts its text: it wraps by words and its row grows to the height of the text, at any scale.
  QFormLayout gives a wrapped QLabel only the field's height («Картинка в / кадре» was cut): row labels are
  `WrapLabel` (app/props.hpp `RowLabel`: natural width up to ~24 characters, then wraps; sizeHint = the
  height for its width). The label column stays reasonable (no 300 px column for one long label).
- CI demo checks it in every dialog it opens: `CutLabels(window)` (props.hpp) — every visible word-wrapped
  label's height >= heightForWidth(width) at 100 / 125 / 150 %.
- Words for the operator, abbreviations only in the tool tip: «Декодировать видео на: Авто / процессоре /
  NVIDIA …» (tip: D3D11VA), «Stream ID» (tip: streamid). Every field that takes an address shows a grey
  placeholder and a line «Пример: …» with the whole value, every sign included.

## Decode on a graphics card (plugins/common/hwadapter.hpp)
- Setting `decode_on` of SRT / URL inputs (myobs-net), clips (myobs-clip) and calls (obs-vdoninja): -1 Auto =
  the card that draws (obs_video_info.adapter), -2 the processor, N = DXGI adapter number (= FFmpeg's D3D11VA
  device string). Older `hw_decode = false` = the processor. Every hardware frame goes to system memory
  (av_hwframe_transfer_data), so another card than the drawing one is correct (one line warns of the copy).
  The properties window adds the drawing card's name to «Авто». Analytics: every GPU apart (3D, encoder,
  decoder; app/sysload.hpp). Test: myobs-tests «HwAdapters».

## OSC out («Отправить OSC», app/osc_ui.hpp SendForm, core/osc.hpp)
- Fields: Устройство (saved, Settings → OSC «Устройства»; or by hand), Компьютер (IP) (127.0.0.1 default),
  Порт, Команда (OSC-адрес), Значение (none / int / float / text / on-off). The line stays
  `osc/send <device | IP:port> <address> [i:1|f:0.5|s:text|true|false]`. Presets `OscDevicePresets()`
  (Resolume 7000, QLab 53000, Companion 12321, ETC Eos 8000 suggested) with examples checked against the makers'
  documentation; add a device only with a documented port and address syntax. «Отправить сейчас» + monitor.

## Outputs (app/outputs_ui.hpp «NDI / SRT выходы»)
- NDI and SRT outputs share one tab; each chooses its picture (program, preview, clean, multiview, screen,
  input) and sound bus. SRT outputs: `SrtControl` (own myobs::Streamer, own `myobs::FeedView` + encoder for a
  picture other than Program; `StreamTarget::hold` keeps the view until the encoder is released). QSettings
  «outputs/srt», passphrases «outputs/srtKeys/<id>». SRT is not offered in «Стрим»; old SRT platforms are moved
  once (`LoadSrt`). Latency in an srt:// address: < 10000 = ms, else µs (FFmpeg / OBS).
- NDI picture and sound time codes come from the engine's own time stamps (one clock); `ndiframe::AvSyncMeter`
  feeds «Аналитика». Never NDIlib_send_timecode_synthesize for one stream and a sample count for the other.
  Test: myobs-tests «NDI sound and picture» (10 min simulated, < 1 frame, no build-up).

## Project format (Settings → «Проект», core/projectformat.hpp, app/settings.hpp VideoPage)
- One format per project (keys video/width|height|fpsNum|fpsDen, exact fractions: 29.97 = 30000/1001). Size + «Вертикальный»
  (width and height swap), 9 frame rates, «Вписывание по умолчанию» (video/defaultFit -> Switcher::kFitKey of NEW inputs,
  InputsPanel::Add; «Применить ко всем входам» = SetFitAll). A new format = restart after a confirmation (warning while
  stream / recording / NDI-SRT outputs run). At start appcfg::FitPlacementsToCanvas moves hand-placed layer positions /
  crops to the new canvas (relative; video/placedFor). Clip clock: plugins/common/frameclock.hpp (exact tick, no drift).
- NDI / SRT outputs «Запуск» (StartMode manual / program / live / record, key «start», old «autostart» = program):
  outputsui::FollowShow from InputsPanel::CheckGlobalEvents; failures -> perfmon Note + «Аналитика». Tests: tests/project-tests.hpp.
## MyOBS Encoder (encoder/, its own program myobs-encoder.exe)
- MyOBS never encodes clips itself and there is no background encoding during a show. The Encoder is a separate
  process: engine part encoder/core (libav* of the OBS deps, no Qt, no libobs: media.* probe + IsWorkingCodec,
  transcode.* one job, queue.* worker thread, frames.* preview frames, synth.* test sources), window encoder/app
  (window.hpp, player.hpp with J K L / I O keys, texts.hpp = its own EN/RU/KK table, T()), link encoder/link/encoder_link.hpp
  (shared with MyOBS: %LOCALAPPDATA%/MyOBS/encoder/ myobs-status.json, requests/, done/, QLocalServer wake-up).
- Working codec = core/recorder + core/encoders: H.264 High 4:2:0, IDR every 10 frames, no B-frames, CBR 40 Mbit/s,
  CFR, progressive (bwdif), Rec.709 limited, PCM s24le 48 kHz (blocks of 20 ms: whole MKV milliseconds) or AAC 320, MKV.
  Encoders NVENC -> AMF -> Quick Sync (h264_mf: the deps' FFmpeg has no libvpl) -> libx264; the card by its DXGI name.
- MyOBS side app/encoder_ui.hpp (Link, created by InputsPanel): tile menu items, codec badge (QLabel «tileCodec»
  put into the clip row next to «tileBadgeLive»), status file, finished files -> core/clipswap.* (Remap of in/out,
  Busy = on air / overlay / transition / off-air play, Pending swaps polled every second).
- Tests: myobs-encoder-test (run-tests.ps1), myobs-tests «Encoder» (tests/encoder-tests.hpp); demo
  `myobs-encoder.exe --demo-screenshots <dir> --lang ru|en|kk` -> encoder_{queue,player,onair}_<scale>.png + «demo check» lines.

## Virtual camera «MyOBS Camera» (core/vcam.*, plugins/myobs-vcam, app/vcam_ui.hpp)
- Picture: `VirtualCam` (program = raw callback of the main mix; other feeds = `FeedView`), NV12 BT.709 limited, size
  `CameraSize` (project, at most 1920×1080, or 720 / 1080), into shared memory (plugins/myobs-vcam/common/vcam-protocol.h:
  Local\ for DirectShow in the user's session, Global\ made by the Frame Server for the Windows 11 camera). No frame for
  1 s / stopped -> the readers draw the placeholder (GDI+, vcam-placeholder.cpp). Live source switch, picture delay.
- Module myobs-vcam64.dll / myobs-vcam32.dll (static CRT): DirectShow filter (libdshowcapture output filter, LGPL,
  third_party/libdshowcapture-output) + Media Foundation source (MFCreateVirtualCamera, plain COM after VCamSample, MIT).
  myobs-vcam-setup.exe install|uninstall|status (installer [Run] / [UninstallRun]): Win11 = MF camera only (DirectShow apps
  reach it through the Frame Server: no double entry), fallback / Win10 = DirectShow 64+32. HKLM\Software\MyOBS\VirtualCamera Kind.
- Sound: `VcamSound` = AudioBus sink «vcam» (bus + mix-minus, default minus the calls) -> DeviceSink into VB-CABLE «CABLE
  Input» with the drift resampler held to ±0.1 % (`DriftBuffer::SetMaxRatio`); `AudioSink::TickTime` gives the router's
  tick timestamp (sync beeps, lag). «Авто» delay = picture lag - sound lag (both measured), else by hand ±500 ms
  (< 0: the picture waits). VB-CABLE format 48 kHz stereo via IPolicyConfig (core/vcamdevice.cpp). VB-CABLE is never bundled
  (its licence): the card links vb-audio.com.
- Commands vcam/start|stop|toggle|source (`RegisterVcamCommands`). Tests: myobs-vcam-test (frames, shm, registration,
  DirectShow graph, MF Source Reader), myobs-tests «Vcam», drift-test (30 min ±200 ppm). Demo: dpi*_dlg_vcam_card.png,
  vcam_placeholder.png.

## Engineering rules
- Repo /home/claude/myobs, remote GitHub ushtozhish/myobs, branch main. Several agents work in parallel:
  `git pull --rebase origin main` before every commit and push; keep to your area; resolve conflicts keeping both sides.
- Files use CRLF. Edit preserving line endings (python with newline='' / restore '\r\n', or the Edit tool carefully).
- Builds and tests only in GitHub Actions (Windows). `gh` GraphQL is blocked: use REST via `gh api`:
  runs: `gh api "repos/ushtozhish/myobs/actions/runs?per_page=5" -q '.workflow_runs[]|[.id,.head_sha[:7],.status,.conclusion]|@tsv'`
  job: `gh api repos/ushtozhish/myobs/actions/runs/<id>/jobs -q '.jobs[0].id'`;
  log: `gh api repos/ushtozhish/myobs/actions/jobs/<job>/logs` (grep "error C", "error LNK", "[FAIL]", "FAILED");
  rerun: `gh api -X POST repos/ushtozhish/myobs/actions/runs/<id>/rerun`. A run takes ~10 min: poll with sleep loops
  (≤9 min per shell call). Runs of other agents' commits may fail for their reasons — check whose files.
- Local syntax checks: `g++ -std=c++20 -fsyntax-only -Wall -I core -I /tmp/stub2 -I /tmp/obsh/libobs -I /tmp/ffh <file>`
  (core, plugins, tests). Qt 6 headers may be installed locally (qt6-base-dev) for app syntax checks.
  libobs sources for reference: /tmp/obsh/libobs.
- Demo screenshots: CI runs the app in demo mode and publishes PNGs to branch `screenshots`
  (`git fetch origin screenshots`, view with the Read tool). Add demo states for new UI and LOOK at them.
- Tests: tests/myobs-tests.cpp (engine-level, no GPU on CI, software render). Add tests for new mechanics.
  Keep existing tests green (clip chaos click check < 0.05, frame order, recording, routing, triggers).
- Use current library versions only. Current Qt 6 APIs.
- Commit messages in English, ending with:
  Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>
  Claude-Session: https://claude.ai/code/session_01CzTHDNJauQ1i2yv6nzd4oL
- Rule of three: if a problem is not solved after 3 attempts, stop and report what you found.
- Report back in Russian, short: what works now, what is left/uncertain, CI run id.
