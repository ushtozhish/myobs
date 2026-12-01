# MyOBS

**English** · [Русский](README.ru.md) · [Қазақша](README.kk.md)

<a href="#️-support-the-dev"><img src="docs/support/badge-en.svg" height="30" alt="❤ Support the dev"></a>

**A live production program for Windows: vMix-style switching, broadcast-hardware reliability.**

> Version **0.9.0 (beta)**. Everything described below works end to end and is checked by automatic
> tests on every build. The program is being tested on real broadcast hardware now.
> Download: [Releases → test-build](https://github.com/ushtozhish/myobs/releases/tag/test-build).

## What MyOBS is

MyOBS is a standalone program for live shows with several cameras, clips, calls, titles and LED
screens. Inside, the OBS engine (libobs) works as a library. The OBS Studio interface is not used:
the switcher, tiles, mixer, triggers, overlays, recording and streaming are MyOBS's own.

<<<<<<< HEAD
- **Эфир важнее всего.** Миниатюры, мультивью и экраны рисуются тем, что осталось от кадра.
- **Переключение по такту.** CUT, FADE, MERGE и стингеры срабатывают на границе кадра. Клик во время перехода не
  теряется: он встаёт в очередь (выполняется последний).
- **Клипы как в монтажке.** Кадр выдаётся по номеру, пустых и чужих кадров не бывает. Звук без щелчков.
- **Рендер только на дискретной видеокарте**, даже если монитор подключён к встроенной.
=======
- **The program output comes first.** Thumbnails, multiview and screens are drawn with what is left of the frame.
- **Switching on the frame tick.** CUT, FADE, MERGE and stingers happen on a frame boundary. A click during a transition
  is not lost: it is queued (the last one wins).
- **Clips like in an editor.** A frame is handed over by its number, so blank or foreign frames cannot
  happen. Sound without clicks.
- **Rendering on the discrete GPU only**, even when the monitor is connected to the integrated one.
>>>>>>> ac8b9d7 (Interface in three languages: English (default of a new install), Russian, Kazakh)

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
- The project file holds: the format, inputs and their settings, tabs, sound (faders, buses, AFV,
  routing, devices), the mixer, triggers, overlays, screens, stream platforms, recording and call
  settings (ducking, return feed). **Stream keys are not in the file**: they are kept only on this
  computer, so the project file can be given to others.
- Hotkeys, the GPU, OSC, folders and the interface language are settings of the computer, the same for all projects.

<<<<<<< HEAD
Кнопки над плитками: **+ Клип, + Картинка, + Цвет, + Камера, + DeckLink, + NDI, + Звонок, + Браузер, + Микрофон**.
=======
## Inputs
>>>>>>> ac8b9d7 (Interface in three languages: English (default of a new install), Russian, Kazakh)

Buttons above the tiles: **+ Clip, + Image, + Colour, + Camera, + DeckLink, + NDI, + Call, + Browser, + Microphone**.

| Input | What it is |
|---|---|
<<<<<<< HEAD
| Клип | Видеофайл (MP4, MOV, MKV, MXF и другие). Свойства: «Повтор» и поведение вне эфира: пауза и продолжение с того же кадра, с начала при выходе в эфир или не останавливать |
| Картинка | PNG, JPG и другие, прозрачность сохраняется (титры, логотипы) |
| Цвет | Сплошной цвет в размер проекта |
| Камера | Камера или карта захвата (DirectShow) |
| DeckLink | Карты Blackmagic. Нужен драйвер Blackmagic Desktop Video |
| NDI | Источник NDI в сети |
| Микрофон | Микрофон или линейный вход звуковой карты, только звук |
| Звонок | Гость по ссылке из браузера или телефона (VDO.Ninja), см. «Звонки» |
| Браузер | Веб-страница как вход: веб-графика, титры и виджеты на HTML/CSS. Свойства: адрес (URL) или локальный файл, ширина и высота (по умолчанию размер проекта), частота кадров, свой CSS. Звук страницы идёт в микшер как у любого входа. Правая кнопка → «Обновить страницу» (без кэша) или команда `browser/refresh`. Внутри — браузерный движок OBS (obs-browser, Chromium Embedded Framework) |
=======
| Clip | A video file (MP4, MOV, MKV, MXF and others). Properties: «Loop» and the off-air behaviour: pause and continue from the same frame, from the start when going on air, or keep playing |
| Image | PNG, JPG and others, transparency kept (titles, logos) |
| Colour | A solid colour at the project size |
| Camera | A camera or capture card (DirectShow) |
| DeckLink | Blackmagic cards. The Blackmagic Desktop Video driver is needed |
| NDI | An NDI source on the network |
| Microphone | A microphone or a sound card line input, sound only |
| Call | A guest with a link from a browser or phone (VDO.Ninja), see «Calls» |
| Browser | A web page as an input: web graphics, titles and widgets in HTML/CSS. Properties: address (URL) or a local file, width and height (the project size by default), frame rate, own CSS. The page's sound goes to the mixer like any input. Right click → «Refresh the page» (no cache) or the command `browser/refresh`. Inside — the OBS browser engine (obs-browser, Chromium Embedded Framework) |
>>>>>>> ac8b9d7 (Interface in three languages: English (default of a new install), Russian, Kazakh)

**Input tile:**
- click on the **picture** — straight to air (CUT). With «Air protection» (tile menu) — double click only;
- click on the **name** (the bar at the bottom) — to Preview;
- **right click** — menu: properties, rename, triggers, separate recording, overlay, tab,
  for calls — the link, ducking, return feed; delete;
- under the picture: **1–4** — show the input in an overlay channel, **● REC** — record this input
  separately, **⚡** — the input's triggers (lit when it has some);
- inputs with sound: level, fader, bus buttons **M A B …**, **AFV** and **MUTE**.
  «🔊 Sound on tiles» hides or shows the sound on all tiles.
- Transparent parts of a picture (title, logo) are shown on the thumbnail over a checkerboard.
- An input on air, in a transition or in an overlay cannot be deleted: take it off air first.

**Tabs** — «All» and your own, with a colour (right click on the tabs: new, rename, colour, delete).
Each input is in one tab or in none.

## Switching

<<<<<<< HEAD
- **CUT** — Preview в эфир сразу. **FADE** — наплывом, длительность в поле рядом (мс).
- **MERGE** — наплыв с движением: уходящая картинка приближается и уезжает, новая выплывает из
  приближения, светлые части новой картинки проступают первыми (как Merge в vMix). Длительность — в
  поле рядом с кнопкой. Идёт по кадрам, как FADE.
- **Stinger 1 / Stinger 2** — переход видеороликом с прозрачностью поверх смены картинки. Смена
  (CUT под стингером) происходит ровно в «точке реза» — в миллисекундах от начала ролика, с точностью
  до кадра. Настройка: правая кнопка по кнопке стингера или **⚙** рядом: файл, точка реза, звук
  стингера (идёт в Мастер). Файлы: MOV ProRes 4444, WebM VP8/VP9 с альфа-каналом, другое видео (без
  альфы закрывает картинку целиком), последовательность PNG (выберите первый файл `имя_00000.png`).
  До 10 секунд. Ролик раскодируется заранее, при выборе файла и при открытии проекта (на кнопке
  «загрузка…»), поэтому первый кадр готов сразу. Пока файла нет, кнопка делает CUT.
- PREVIEW (оранжевая рамка) и PROGRAM (красная рамка); над мониторами — имя входа.
- Плитка в эфире — красная, в Preview — оранжевая.
- Пока идёт переход, рядом с кнопками видно «переход…» или «в очереди: N».
=======
- **CUT** — Preview to air at once. **FADE** — a dissolve, the duration in the field next to it (ms).
- **MERGE** — a dissolve with motion: the outgoing picture zooms and moves away, the new one comes out
  of the zoom, the bright parts of the new picture show first (like Merge in vMix). The duration is in
  the field next to the button. Runs frame by frame, like FADE.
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
>>>>>>> ac8b9d7 (Interface in three languages: English (default of a new install), Russian, Kazakh)

## Mixer

The **«Mixer»** button opens the panel on the right, **📌** pins it (then the monitors and tiles get
narrower); unpinned, the panel lies over the window and hides on a click outside it.

- At the top — **Master** and buses **A, B** (with ⚙ — up to 6 buses: M, A–E). Each has a meter, a big
  fader, MUTE and a destination: «stream and recording», a sound device, a call or all calls.
- Input channels: meter, fader, **MUTE**, **PFL** (pre-fade listen on the monitoring device),
  bus buttons, **AFV** (sound only while the input is on air, smoothly on FADE).
- Filters: All / Active / Cameras / Mics / Calls / Media. With 18 channels or more the strips get narrow.
- Fader: drag anywhere on the strip, mouse wheel, **double click = 0 dB**, **Ctrl + drag** — fine.
  The value in dB is under the fader. Automatic moves (triggers, ducking) are visible on the faders.
- A new input goes to Master only (bus M); the other buses are switched on by hand.
- The PFL monitoring device: **File → Settings → Sound**.
- ⚙ → «Routing and devices…»: the matrix of inputs and buses → devices, the delay of each device
  (lining up the room sound with the screens). New devices appear by themselves.

## Triggers

Every input: right click → «Triggers…» or **⚡** on the tile.

<<<<<<< HEAD
- События: **уходит в эфир**, **уходит из эфира**, у клипов ещё **видео закончилось**
  (у клипа с повтором конца нет).
- Действия: **громкость** любого входа за N секунд (уровень в дБ, «выкл» или «как было», можно
  «из тишины»); **перейти в эфир** (CUT, FADE, MERGE с длительностью или Stinger 1 / 2);
  **экран: показать** вход на мониторе или LED;
  **оверлей** (показать вход в канале или убрать канал); **запись** (эфира или отдельная запись
  входа: старт / стоп); **что отправить гостю** — для входа-звонка: какую картинку видит гость
  (эфир, эфир без наложений, Preview, мультивью, любой вход или ничего) и что слышит (шина M/A/B…,
  без звука или как было; сам звонок с этой шины снимается — mix-minus). У каждого действия своя
  задержка «через N с».
- Триггеры не двигают фейдер оператора: «как было» возвращает звук ровно к фейдеру.
- Пример «обед»: заставка уходит в эфир → её звук плавно поднимается, камера студии и микрофон
  уходят в ноль, LED показывает заставку; при возврате студии всё восстанавливается.
=======
- Events: **goes on air**, **goes off air**, and for clips **the video has ended**
  (a looped clip has no end).
- Actions: **volume** of any input over N seconds (a level in dB, «off» or «as it was», optionally
  «from silence»); **go to air** (CUT, FADE, MERGE with a duration, or Stinger 1 / 2);
  **screen: show** an input on a monitor or LED;
  **overlay** (show an input in a channel or take the channel off); **recording** (the program or the
  separate recording of an input: start / stop); **send to the guest** — for a call input: which picture
  the guest sees (program, program without overlays, Preview, multiview, any input or nothing) and what
  they hear (bus M/A/B…, no sound or as it was; the call itself is taken off that bus — mix-minus).
  Every action has its own delay «after N s».
- Triggers do not move the operator's fader: «as it was» brings the sound back exactly to the fader.
- Example «lunch»: the placeholder goes on air → its sound fades in, the studio camera and the mic
  go to zero, the LED shows the placeholder; when the studio comes back everything is restored.
>>>>>>> ac8b9d7 (Interface in three languages: English (default of a new install), Russian, Kazakh)

## Calls (a guest with a link)

1. **+ Call** creates an input with a ready guest link. The «Copy» button in the properties window or
   right click on the tile → «Copy the guest link».
2. Send the link to the guest. The guest opens it in a phone or computer browser and allows the camera
   and microphone. No app is needed.
3. The guest appears in the input. The state is shown on the tile: «waiting for the guest», «guest connected».

<<<<<<< HEAD
- **Приглушение зала** (правая кнопка → «Приглушение зала, когда гость говорит…»): когда гость
  говорит, выбранные входы и шины тише на заданное число дБ; порог, атака, удержание, отпускание.
- **Возврат гостю** (правая кнопка → «Возврат гостю (звук и картинка)…»): гость слышит эфир без
  самого себя (mix-minus) с выбранной шины, по желанию видит картинку: эфир, эфир без наложений,
  Preview, мультивью, любой вход или ничего. Во время эфира это переключают триггеры («что отправить
  гостю»), ссылка гостя при этом не меняется. Чтобы гость видел картинку, в «Возврате гостю» должна
  быть включена картинка (ссылка с видео).
- Нужен интернет. Связь идёт через сервер VDO.Ninja, картинка и звук — напрямую между компьютерами.
=======
- **Room ducking** (right click → «Room ducking while the guest talks…»): while the guest talks,
  the chosen inputs and buses go down by the set number of dB; threshold, attack, hold, release.
- **Return feed to the guest** (right click → «Return feed to the guest (sound and picture)…»): the
  guest hears the program without themselves (mix-minus) from the chosen bus and, if wanted, sees a picture:
  program, program without overlays, Preview, multiview, any input or nothing. During the show triggers
  switch it («send to the guest»), the guest link stays the same. For the guest to see a picture, the
  picture must be on in «Return feed to the guest» (a link with video).
- Internet is needed. Signalling goes through the VDO.Ninja server, picture and sound go directly between the computers.
>>>>>>> ac8b9d7 (Interface in three languages: English (default of a new install), Russian, Kazakh)

## Overlays

4 channels over the program, as in vMix. The **«Overlays»** row next to CUT / FADE: «1 · Title» — a
click shows or takes off the channel's content. Right click — which input is in the channel, the
transition CUT / FADE / SLIDE and its duration. An input goes into a channel with the buttons **1–4**
under the tile picture (again — take it off). A channel on air is lit red.

## Screens and multiview

- **«Screens»**: full-screen output to any monitor or LED: Program, Program without overlays,
  Preview, multiview or any input. **Esc** turns all screens off. Screens are also controlled by triggers.
- **«Multiview»** (bottom right): Program, Preview and all inputs with labels and tally borders in a
  separate window; double click — full screen, Esc — back. On a separate monitor: «Screens» → «Multiview».
- **«Analytics»**: load, render, recording, every stream platform, frames of every input. The «Copy»
  button takes the whole table as text.
- The load line at the top: CPU, GPU, encoder, frame render and drops. Red means overload.

## Recording

- **● Record** — program recording. After «stop» the button shows «● Saving…» while the file is
  being finished. The program output does not freeze meanwhile.
- Right click on «● Record»: sound tracks (Master, bus A, bus B), recordings folder, open the folder.
- **File → Settings → Recording**: folder (default `Videos\MyOBS`), file name, container
  (MKV recommended: the file is readable even after a crash; MP4, MOV), encoder NVENC / AMF / QSV / x264,
  CBR / VBR / CQP, bitrate, keyframe, preset, AAC audio.
- **● REC** on a tile — a separate recording of the input (its picture and its sound before AFV) into
  the same folder, with the same encoder settings.

## Streaming

**«Stream»** opens the platforms window: add a platform, server address and key, «Start all» /
«Stop all» and Start / Stop for each. **● Live** in the main window starts all platforms.
The picture is encoded once and goes to all platforms. Each platform reconnects by itself; the window
shows the state, bitrate, lost frames and congestion.

Where to get the address and the key:

| Platform | Where |
|---|---|
| YouTube | YouTube Studio → «Create» → «Go live» → «Stream key». The RTMPS address is already filled in |
| Telegram | Channel or group → «Live stream» → «Start with…» → «Server URL» and «Stream key» |
| Instagram | Instagram on a computer: «Create» → «Live» → «Stream URL» and «Stream key» (the key is for one broadcast) |
| TikTok | TikTok LIVE Center / LIVE Studio: «Server URL» and «Stream Key» (not every account has a key) |
| Custom server | RTMP, RTMPS or SRT (`srt://host:port`, the «Key» field is the streamid) |

Also in the list: Facebook, VK Video, Twitch. Keys are kept only on this computer.

## Hotkeys

Changed in **File → Hotkeys…**. They work while the main window is active and the cursor is not in a
text field. The main window's buttons do not take the keyboard: Space is always CUT.

| Key | Action |
|---|---|
<<<<<<< HEAD
| Пробел | CUT — Preview в эфир |
| Enter | FADE — Preview в эфир переходом |
| M | MERGE — Preview в эфир переходом Merge |
| — (задаётся) | Stinger 1, Stinger 2 |
| Ctrl+R | Запись старт / стоп |
| — (задаётся) | Стрим старт / стоп (все платформы) |
| Esc | Выключить все экраны |
| 1 … 9 | Вход 1…9 в Preview |
| Ctrl+1 … Ctrl+9 | Вход 1…9 сразу в эфир (CUT) |
| Ctrl+S | Сохранить проект |
=======
| Space | CUT — Preview to air |
| Enter | FADE — Preview to air with a transition |
| M | MERGE — Preview to air with the Merge transition |
| — (set it) | Stinger 1, Stinger 2 |
| Ctrl+R | Recording start / stop |
| — (set it) | Stream start / stop (all platforms) |
| Esc | Turn off all screens |
| 1 … 9 | Input 1…9 to Preview |
| Ctrl+1 … Ctrl+9 | Input 1…9 straight to air (CUT) |
| Ctrl+S | Save the project |
>>>>>>> ac8b9d7 (Interface in three languages: English (default of a new install), Russian, Kazakh)

## Network control (OSC)

**File → Settings → Control**: «Accept OSC commands over the network (UDP)», port (default 8000),
sending the state back (tally: `/myobs/tally/program n`, `/myobs/tally/preview n`,
`/myobs/record/state 1|0`). The «Try a command» field and the full list are there too.

A command address: `/myobs/` + name, for example `/myobs/fade 1500`. An input is a number from 1 or a
name in quotes. Buttons, hotkeys, triggers and OSC call the same commands.

| Command | Arguments | What it does |
|---|---|---|
<<<<<<< HEAD
| `cut` | | CUT: Preview в эфир |
| `fade` | `[мс]` | FADE (без числа — длительность из окна) |
| `preview` | `<вход>` | Вход в Preview |
| `program` | `<вход>` | Вход сразу в эфир (CUT) |
| `program/fade` | `<вход> [мс]` | Вход в эфир переходом FADE |
| `merge` | `[мс]` | MERGE (без числа — длительность из окна) |
| `program/merge` | `<вход> [мс]` | Вход в эфир переходом MERGE |
| `stinger` | `<1\|2> [вход]` | Preview (или вход) в эфир стингером 1 или 2 |
| `browser/refresh` | `<вход>` | Браузер: загрузить страницу заново |
| `record/start`, `record/stop`, `record/toggle` | | Запись эфира |
| `record/input` | `<вход> [1\|0]` | Отдельная запись входа |
| `stream/start`, `stream/stop` | `[платформа]` | Стрим: все платформы или одна |
| `stream/toggle` | | Стрим старт / стоп |
| `overlay` | `<канал 1–4> show\|hide\|toggle [вход]`, `input <вход>`, `transition cut\|fade\|slide [мс]` | Наложения |
| `screen` | `<экран> off\|program\|clean\|preview\|<вход>` | Что показывает экран (номер с 1) |
| `screens/off` | | Выключить все экраны |
| `volume` | `<вход> <дБ> [за с]` | Громкость входа, плавно за N секунд |
| `mute` | `<вход> [1\|0]` | Звук входа выкл / вкл |
| `bus` | `<M\|A\|B…> <дБ> [за с]` | Громкость шины |
| `bus/mute` | `<M\|A\|B…> [1\|0]` | Шина выкл / вкл |
| `route` | `<вход> <M\|A\|B…> [1\|0]` | Звук входа на шину / с шины |
| `afv` | `<вход> [1\|0]` | AFV входа |
| `pfl` | `<вход> [1\|0]` | PFL входа |
| `pfl/off` | | Выключить все PFL |
| `trigger` | `<вход> onair\|offair\|ended` | Запустить триггеры входа (в эфир / из эфира / конец видео) |
| `tab` | `<вкладка>` | Открыть вкладку входов (0 — «Все») |
| `mixer` | `[1\|0]` | Панель микшера |
| `multiview` | `[1\|0]` | Окно мультивью |
=======
| `cut` | | CUT: Preview to air |
| `fade` | `[ms]` | FADE (no number — the duration from the window) |
| `preview` | `<input>` | Input to Preview |
| `program` | `<input>` | Input straight to air (CUT) |
| `program/fade` | `<input> [ms]` | Input to air with a FADE transition |
| `merge` | `[ms]` | MERGE (no number — the duration from the window) |
| `program/merge` | `<input> [ms]` | Input to air with a MERGE transition |
| `stinger` | `<1\|2> [input]` | Preview (or the input) to air with stinger 1 or 2 |
| `browser/refresh` | `<input>` | Browser: load the page again |
| `record/start`, `record/stop`, `record/toggle` | | Program recording |
| `record/input` | `<input> [1\|0]` | Separate recording of an input |
| `stream/start`, `stream/stop` | `[platform]` | Stream: all platforms or one |
| `stream/toggle` | | Stream start / stop |
| `overlay` | `<channel 1–4> show\|hide\|toggle [input]`, `input <input>`, `transition cut\|fade\|slide [ms]` | Overlays |
| `screen` | `<screen> off\|program\|clean\|preview\|<input>` | What a screen shows (number from 1) |
| `screens/off` | | Turn off all screens |
| `volume` | `<input> <dB> [over s]` | Input volume, smoothly over N seconds |
| `mute` | `<input> [1\|0]` | Input sound off / on |
| `bus` | `<M\|A\|B…> <dB> [over s]` | Bus volume |
| `bus/mute` | `<M\|A\|B…> [1\|0]` | Bus off / on |
| `route` | `<input> <M\|A\|B…> [1\|0]` | Input sound to a bus / off a bus |
| `afv` | `<input> [1\|0]` | Input AFV |
| `pfl` | `<input> [1\|0]` | Input PFL |
| `pfl/off` | | Turn off all PFL |
| `trigger` | `<input> onair\|offair\|ended` | Run the input's triggers (on air / off air / end of video) |
| `tab` | `<tab>` | Open an inputs tab (0 — «All») |
| `mixer` | `[1\|0]` | Mixer panel |
| `multiview` | `[1\|0]` | Multiview window |
>>>>>>> ac8b9d7 (Interface in three languages: English (default of a new install), Russian, Kazakh)

Examples: `program 3`, `volume "Microphone 1" -6 2`, `bus A -10`, `overlay 1 toggle 5`, `route 2 A 1`.

## Logs

Every start writes its own log to `%LOCALAPPDATA%\MyOBS\logs` (for example
`C:\Users\<name>\AppData\Local\MyOBS\logs`). Open it: **Help → Open the logs folder**.
The build version and commit are in **Help → About** and in the first line of the log.
With any problem, attach the log of that start.

## Known limits of the beta

<<<<<<< HEAD
- Пока нет композиций, цветокоррекции и кеинга, общего чата платформ и программы MyOBS Encoder.
- Стингер держится в памяти целиком (до 10 с; ролик 1080p50 на 2 с — около 0,8 ГБ ОЗУ).
- Вход «Браузер» добавляет к установке браузерный движок (около 250 МБ). Первая страница
  открывается за 1–3 секунды (запускается процесс браузера).
- Звонкам нужен интернет и публичный сервер VDO.Ninja. Если сеть гостя закрывает прямое
  соединение, связь может не установиться.
- Ключ Instagram действует на один эфир, ключ TikTok есть не у всех аккаунтов.
- Формат проекта (размер, частота, 16:9 / 9:16) меняется только перезапуском, программа делает его сама.
- Сборка проверяется автотестами на виртуальной машине без видеокарты (рендер программный).
  NVENC, DeckLink, NDI и настоящие камеры проверяются на живом оборудовании.
=======
- No compositions, colour correction and keying, merged platform chat or the MyOBS Encoder program yet.
- A stinger is kept in memory whole (up to 10 s; a 2 s 1080p50 video takes about 0.8 GB of RAM).
- The «Browser» input adds the browser engine to the installation (about 250 MB). The first page
  opens in 1–3 seconds (the browser process starts).
- Calls need the internet and the public VDO.Ninja server. If the guest's network blocks a direct
  connection, the call may not connect.
- An Instagram key works for one broadcast; not every TikTok account has a key.
- The project format (size, frame rate, 16:9 / 9:16) changes only with a restart; the program does it by itself.
- The build is checked by automatic tests on a virtual machine without a GPU (software rendering).
  NVENC, DeckLink, NDI and real cameras are checked on real hardware.
>>>>>>> ac8b9d7 (Interface in three languages: English (default of a new install), Russian, Kazakh)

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
