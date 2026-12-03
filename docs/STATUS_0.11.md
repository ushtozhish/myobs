# MyOBS 0.11 — status

Test build: GitHub release `test-build` (MyOBS-Setup.zip — installer, MyOBS-test-build.zip — without installing).
CI: every push to main builds, runs all engine tests (myobs-tests, control, drift, zoom, call tests), the
installer check and the demo runs (RU main, vertical 9:16, EN, KK, DPI 125 / 150 %, main window at
1920×1080 / 1920×1200 at 100 / 125 % and 4K at 150 %); screenshots go to the branch `screenshots`.

## Fixed in 0.11

Crashes and hangs
- Calls: the call wrapper read rotation / status from the browser child as if it were the native receiver
  (a lock on garbage: engine thread hung or 0xC0000409 in the guest feed test). Reads only its own receiver now.
- Calls: a VDO.Ninja output that was being stopped could still begin data capture when its signaling connect
  finished at the same moment (a guest return closed right after it was opened). Its encoders stayed active and
  were destroyed while encoding (access violation in avcodec on the audio thread). Data capture now begins only
  while the output runs, under a lock the stop waits for.
- Colour: grade changes are applied on the caller's thread; the graphics thread never reads the filter's
  settings (libobs' deferred update read an obs_data the next update rewrote: heap corruption in the colour fuzz test).
- Exit with the mixer pinned: the inputs stop calling the mixer before it is deleted.

Switching and UI
- T-bar like vMix: after a manual transition the former Program is in Preview; a Preview chosen just before
  the bar moves is the one that goes on air.
- System load (GPU counters, 50–150 ms each) measured on its own thread: no more short UI pauses.
- Monitors stay large on low windows; bus faders get their full height.
- An audio file keeps playing when the multiview opens.
- Trigger editor: the command text of an action wraps (never cut); the function list gets the room
  (no names cut, no sideways scrolling); parameter values shown translated.
- Screens strip: the S n button showing an input grows with its bold text.
- Multiview window: the TAKE button reads «TAKE / CUT» when the default transition is CUT (no two «CUT»).
- Call window: the guest link is shown from its beginning.
- Translations: decoder numbers in Analytics, Stinger 1 / 2 everywhere, two broken entries of the
  translation files repaired.

Tests and CI
- myobs-tests runs under a 20 min limit; a hang prints every thread's stack (cdb); after each test the engine
  must still render, otherwise all stacks are printed and the run stops.
- Crash reports with symbolic stacks; crash dumps of tests and demo runs analysed in CI; a crashed test run is
  repeated under full page heap.
- Demo: screens step waits for Preview and the screen instead of fixed delays (logs the switcher state).

## Known / left
- NDI loopback is skipped on CI (no NDI Runtime there): check on the operator's PC.
- Real cameras, DeckLink and a real guest phone call are checked only by the operator.
