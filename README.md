# MyOBS

**English** · [Русский](README.ru.md) · [Қазақша](README.kk.md)

<p align="center">
<a href="https://github.com/ushtozhish/myobs/releases/latest"><b>⬇ Download the installer (Windows 10 / 11)</b></a>
<br><br>
<a href="#️-support-the-dev"><img src="docs/support/badge-en.svg" height="30" alt="❤ Support the dev"></a>
</p>

**A live production program for Windows: vMix-style switching, broadcast-hardware reliability.** Free and open source.

<p align="center"><img src="docs/screenshots/1_work.webp" width="900" alt="MyOBS main window: Preview, Program, transitions, input tiles"></p>

MyOBS is a standalone program for live shows with several cameras, clips, calls, titles and LED screens. The OBS
engine (libobs) works inside it as a library; the switcher, tiles, mixer, titles, screens, recording and streaming
are MyOBS's own. Version **0.18.3 (beta)** — every build is checked by automatic tests and a crash test.

**Everything in it, in pictures:**
[Switching](#switching) · [Multiview and screens](#multiview-and-screens) · [Inputs](#inputs) ·
[Clips](#clips) · [Titles and timers](#titles-and-timers) · [Overlays and triggers](#overlays-and-triggers) ·
[Layers](#layers) · [Colour correction](#colour-correction) · [Key](#key) · [Sound](#sound) ·
[Calls and Zoom](#calls-and-zoom) · [Recording and MyOBS Encoder](#recording-and-myobs-encoder) ·
[Streaming and outputs](#streaming-and-outputs) · [Bonding (SRTLA)](#bonding-srtla-and-the-cloud-bonding-server) ·
[Control: keys, MIDI, OSC](#control-keys-midi-osc) · [Analytics](#analytics) · [Vertical 9:16](#vertical-916) ·
[Reliability](#reliability)

📖 **[The full manual](docs/manual/MANUAL.md)** — every button and setting in detail, and what's new in each version.

---

## Switching

<p><img src="docs/screenshots/2_fade.webp" width="49%" alt="FADE between Preview and Program"> <img src="docs/screenshots/18_stinger.webp" width="49%" alt="Stinger transition"></p>

- **Preview / Program** like vMix: a click on a tile — to Preview, a double click — to air.
- **CUT, FADE, MERGE**, two **stingers** (a clip with alpha over the cut), a **T-bar**; a transition of its own for each input.
- **On the frame tick:** a switch happens exactly on a frame boundary; a click during a transition is queued, not lost.
- Transitions keep their length even when the computer is loaded.

<p><img src="docs/screenshots/17_merge.webp" width="49%" alt="MERGE: the picture moves from its place"> <img src="docs/screenshots/17b_merge_back_program.webp" width="49%" alt="MERGE on the program"></p>

**MERGE** (as in vMix): what is in both Program and Preview moves and scales from its place to the new one.

## Multiview and screens

<p align="center"><img src="docs/screenshots/15_multiview_window.webp" width="900" alt="Multiview window with T-bar"></p>

- **Multiview** in a window or on any monitor: Preview, Program and every input with tally colours; click — to air, right click — to Preview; a T-bar beside it.
- **Screens** (LED screens, projectors, monitors in the hall): each one shows the program, the multiview or **its own content** — another clip than on air.
- Each screen switches **with its own CUT / FADE / MERGE**, and its sound fades with the picture.

<p><img src="docs/screenshots/14_screen_multiview.webp" width="49%" alt="Multiview on a screen"> <img src="docs/screenshots/33_screens_main.webp" width="49%" alt="Screens in the main window"></p>

## Inputs

<p><img src="docs/screenshots/3_tab_cameras.webp" width="49%" alt="Input tabs"> <img src="docs/screenshots/40_srt_input.webp" width="49%" alt="SRT input with its stats"></p>

- **Cameras and capture cards** (AVerMedia, Elgato Cam Link, any DirectShow device), **Blackmagic DeckLink**.
- **Clips, images, colours and gradients, PDF and PowerPoint presentations** (a slide per page, turned from the tile, a key or MIDI).
- **Network:** NDI, SRT (caller / listener), URL streams — each tile shows its bitrate, losses and state.
- **Calls, Zoom, web pages, titles, timers, audio files, microphones.**
- **Drag & drop:** drop files into the window — clips, pictures, sound, PDF and PPTX become inputs.
- Tabs with colours, tiles in any order: the input's number is its position, as in vMix.

<p><img src="docs/screenshots/19_browser.webp" width="49%" alt="Web page as an input"> <img src="docs/screenshots/19c_browser_interact.webp" width="49%" alt="Working with the web page"></p>

**Web page as an input:** HTML / CSS graphics and widgets; you can click, type and log in right on the page.

## Clips

<p><img src="docs/screenshots/22_clip_on_air.webp" width="49%" alt="Clip on air with its seek bar"> <img src="docs/screenshots/23_clip_properties.webp" width="49%" alt="Clip properties"></p>

- **Like in an editor:** a seek bar under Preview and Program, frame-by-frame steps, in / out points, the remaining time large.
- **Play modes:** once, backwards, loop, ping-pong; off air — paused or playing on.
- **Frame-accurate:** a frame is handed over by its number — no black or foreign frames; sound without clicks.
- Decoding on the graphics card; the tile tells whether the file is good for live playback.

<p align="center"><img src="docs/screenshots/21c_clip_tile.webp" width="420" alt="Clip tile"></p>

## Titles and timers

<p><img src="docs/screenshots/24_title_lower_third.webp" width="49%" alt="Lower third on air"> <img src="docs/screenshots/25_countdown_overlay.webp" width="49%" alt="Countdown over the program"></p>

- **Title Designer:** layers (text, boxes, pictures), fonts, gradients, safe areas, the in / out animation on a timeline, data fields.
- **Quick edit** of the text on air: the new text replaces the old one smoothly.
- **Timers:** countdown, count up, clock; a trigger when the timer ends.

<p><img src="docs/screenshots/27_title_editor.webp" width="49%" alt="Title Designer"> <img src="docs/screenshots/28_title_quick_edit.webp" width="49%" alt="Quick edit of a title"></p>

## Overlays and triggers

<p><img src="docs/screenshots/11_overlays.webp" width="49%" alt="Overlay channels"> <img src="docs/screenshots/20_triggers_transitions_guest.webp" width="49%" alt="Triggers of an input"></p>

- **4 overlay channels** over the program: titles, logos, picture-in-picture, each with its transition.
- **Triggers:** when an input goes to air or leaves it, a clip or a timer ends, the recording starts — any function runs: an overlay, a sound, a screen, an OSC command, a chain of actions with delays.
- **Global triggers** for the recording, the stream and the show.

## Layers

<p><img src="docs/screenshots/30_layers.webp" width="49%" alt="Layers of an input"> <img src="docs/screenshots/32_layers_color_main.webp" width="49%" alt="Layers on air"></p>

- Up to **10 layers in an input**: picture in picture, a guest over the studio, a logo, a lower third — dragged with the mouse, with crop, rotation and opacity.
- A transition of its own for each layer; each layer can have its own colour correction.

## Colour correction

<p align="center"><img src="docs/screenshots/31_color.webp" width="900" alt="Colour correction: wheels, curves, scopes"></p>

- **Lift / Gamma / Gain / Offset** wheels, curves, temperature, contrast, saturation, LUT.
- **Scopes:** Waveform, Parade, Vectorscope, Histogram — like in a grading suite.
- **Colour zones:** skin, sky, greenery — a correction only for the chosen colours.
- Presets, copy / paste between inputs, before / after; on the graphics card in real time.

<p align="center"><img src="docs/screenshots/35_color_zones.webp" width="700" alt="Colour zones"></p>

## Key

<p align="center"><img src="docs/screenshots/dpi100_dlg_key_mask.webp" width="700" alt="Chroma key with masks"></p>

- **Chroma Key** and **Luma Key** with matte cleanup, spill suppression and edge controls.
- **Masks:** garbage (cut out a light stand) and holdout (keep a logo on the table), drawn as curves.
- Views: picture, matte, overlay.

## Sound

<p><img src="docs/screenshots/8_mixer_panel.webp" width="49%" alt="Mixer"> <img src="docs/screenshots/36_audio_fx.webp" width="49%" alt="Input effects: equaliser, gate, compressor, limiter"></p>

- **Mixer:** Master and buses A / B, a fader and meters for each input, solo (AFL) in the headphones.
- **Automix:** the sound follows the picture — an input is heard while it is on air.
- **Effects of each input and bus:** gain, balance, delay, a parametric equaliser with the spectrum, gate, compressor, limiter.
- Mix-minus for calls, ducking of the music under the voice, mixer tabs.

<p align="center"><img src="docs/screenshots/37_bus_fx.webp" width="700" alt="Bus effects"></p>

## Calls and Zoom

<p><img src="docs/screenshots/dpi100_dlg_call.webp" width="49%" alt="Guest link of a call"> <img src="docs/screenshots/27_zoom_inputs.webp" width="49%" alt="Zoom participants as inputs"></p>

- **A guest by a link:** send the link — the guest opens it on a phone or computer and appears as an input. The quality, the return picture and the mix-minus sound are set per guest.
- **Zoom:** each participant of a Zoom conference is an input of their own (like vMix).

<p align="center"><img src="docs/screenshots/28_zoom_window.webp" width="700" alt="Zoom settings"></p>

## Recording and MyOBS Encoder

<p><img src="docs/screenshots/5_settings_record.webp" width="49%" alt="Recording settings"> <img src="docs/screenshots/encoder_queue_100.webp" width="49%" alt="MyOBS Encoder"></p>

- **Recording** of the program to **hybrid MP4** (readable even after a crash), MKV or MOV; sound tracks of the buses.
- **● REC on a tile:** any input is recorded separately — the clean camera for the edit.
- **MyOBS Encoder** (comes with it): turns recordings into files for editing — a queue, a player with in / out, AAC to MP4 or PCM to MOV.

## Streaming and outputs

<p><img src="docs/screenshots/7_streams.webp" width="49%" alt="Streaming to several platforms"> <img src="docs/screenshots/41b_outputs_srt.webp" width="49%" alt="SRT output"></p>

- **Several platforms at once:** YouTube, Twitch, Telegram, your own RTMP / RTMPS / SRT / RIST server — one encoder for all, reconnection by itself.
- **NDI outputs** and **SRT outputs** (caller / listener) — the program, a screen or any input to another computer.
- **Virtual camera «MyOBS Camera»:** the program in Zoom, Skype, Teams, Telegram, WhatsApp and the browser.

<p align="center"><img src="docs/screenshots/41_outputs.webp" width="700" alt="Outputs: virtual camera, NDI"></p>

## Bonding (SRTLA) and the cloud bonding server

<p align="center"><img src="docs/screenshots/43_bonding.webp" width="800" alt="Settings — Bonding: server, connections, platforms"></p>

SRT over **several internet connections at once** — cable, Wi-Fi, USB modems with SIM cards of different operators,
a phone over USB; the protocol of BELABOX, Moblin and IRL Pro.

- **Cloud bonding server in one click:** rent a small Linux server (Ubuntu 22.04+ / Debian 12+, 1 CPU, 1 GB), type
  its address and password in **Settings → Bonding**, press **Install server**. MyOBS installs and starts everything
  itself; from then on it signs in with its own key, the password is not kept.
- **Field → server → platforms:** the program leaves the field once, split over all connections; the server puts it
  together and sends it on to YouTube, Telegram, Twitch, Facebook, TikTok, Instagram or any RTMP / SRT address —
  copying, not re-encoding. Every platform shows its state; a dropped one reconnects by itself.
- **The studio** can take the same stream from the server as an input (one button), encrypted with a passphrase.
- **Bitrate follows the connections:** when they cannot carry it, the bitrate goes down within a second or two and
  comes back up when they recover — the picture does not break up.
- **Bonding into the studio directly:** the «+ SRT» input has a bonding server of its own for phones (Moblin, IRL Pro)
  sending to `srtla://<studio IP>:5000`.

## Control: keys, MIDI, OSC

<p><img src="docs/screenshots/6_settings_hotkeys.webp" width="49%" alt="Hotkeys"> <img src="docs/screenshots/6e_settings_midi.webp" width="49%" alt="MIDI controllers"></p>

- **Any function on a key:** a list of everything the program can do — to air, transitions, overlays, screens, sound, clips, PDF, recording.
- **MIDI controllers** (X-Touch Mini, APC mini and others): buttons, faders and knobs; LEDs and motor faders show the state; **MIDI Learn** — press a button in MyOBS, then on the controller.
- **OSC:** control from Companion, TouchOSC or a lighting desk; **OSC out** — MyOBS starts clips in Resolume, cues in QLab, light on ETC Eos; tally back.

<p><img src="docs/screenshots/6i_midi_learn.webp" width="49%" alt="MIDI Learn"> <img src="docs/screenshots/6b2_settings_osc_devices.webp" width="49%" alt="OSC devices"></p>

## Analytics

<p align="center"><img src="docs/screenshots/42_analytics_outputs.webp" width="800" alt="Analytics"></p>

What each input costs to render, the frames of each output and network stream, warnings in plain words: what
slows the show down and what to do.

## Vertical 9:16

<p><img src="docs/screenshots/v1_work_9x16.webp" width="49%" alt="Vertical project"> <img src="docs/screenshots/v3_multiview_9x16.webp" width="49%" alt="Vertical multiview"></p>

Projects for Reels, Shorts and TikTok: the whole program works in 1080×1920 — switching, titles, multiview, recording, streaming.

## Reliability

- **The program output comes first:** thumbnails, multiview and screens get what is left of the frame time.
- **Rendering on the discrete graphics card only**, even when the monitor is on the integrated one.
- **Crash test** `myobs.exe --stress 2h` (or `12h`): a show at full load on a copy of the project — markers are checked in the picture and sound on air, on the screens and in the recording; OSC, outputs, memory and freezes; a report with PASSED / FAILED.
- **Diagnostics:** a dump of any freeze over 5 s, crash dumps, show metrics every second — send them after a bad show.
- **Automatic tests** on every build: switching, sound, calls, outputs, bonding, the interface at 100–150 % in three languages.

---

## Installation

1. Download **MyOBS-…-Setup.zip** from [the latest release](https://github.com/ushtozhish/myobs/releases/latest) (the newest test build, with the very latest changes: [test-build](https://github.com/ushtozhish/myobs/releases/tag/test-build)).
2. Unpack it and run **MyOBS-Setup.exe** (administrator rights are needed).
3. Start MyOBS from the Start menu.

Windows 10 / 11, 64-bit; a discrete graphics card is recommended. More in [the full manual](docs/manual/MANUAL.md#installation),
building from source — [there too](docs/manual/MANUAL.md#building-from-source).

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

GPL-2.0-or-later for the MyOBS code; the calls module (obs-vdoninja, GPL-3.0) makes the distributed program
GPL-3.0. Engine: [OBS Studio](https://github.com/obsproject/obs-studio) (libobs) — thanks to its authors. Not
affiliated with or endorsed by the OBS Project.
