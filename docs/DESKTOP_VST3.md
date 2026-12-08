# Desktop VST3 build

> Moved from mpc-vst-plugins on 2026-11-06. Paths to `docs/NOTES.md`, `docs/CATALOG.md`, `docs/EMULATOR_PORTS.md`, `tools/build_port.sh`, `tools/gen_vst.py`, `tools/studio.py`, `wrapper/engine.h`, `wrapper/vst2_wrap.c`, `adapters/` and `poc/<probe>/` are in that repo: the `mpc-vst-plugins/` submodule here.

Any port built from a `vst.json` with the generic wrapper can also be built as a VST3 plugin for a desktop DAW on Linux
and macOS (below), from the same engine and parameters. This is for local use beside the device build: MPC OS loads only VST2
(docs/NOTES.md, "VST3: not supported by MPC OS"), so `tools/build_port.sh` stays the build that goes to a device, and
nothing here changes it.

```sh
tools/build_vst3.sh <port>/vst.json             # <port>/build/vst3/<name>.vst3 (mpc-vst-plugins from the submodule or MPC_VST_PLUGINS)
tools/build_vst3.sh <port>/vst.json --install   # and copy it to ~/.vst3 (macOS: ~/Library/Audio/Plug-Ins/VST3)
tools/test_vst3.sh <port>/vst.json              # offline test under ASan/UBSan (below)
```

Build the port's skin first with `tools/build_port.sh` (it writes `build/skin/`), or set `VST3_SKIN` to a built skin folder.
The plugin window then shows that skin (below). Without a skin it has no editor, and the DAW shows its generic parameter view.

It uses the host's `gcc`/`g++` (clang on macOS), with no Docker, and builds for the machine it runs on (x86_64 or
aarch64 Linux, arm64 macOS). Ports with
their own hand-written wrapper, or no `params`/`build.sources` in `vst.json`, are not covered.

**Status (2026-10-30):** the wrapper and its editor pass their tests offline. Six ports load in Reaper 7.82 on Linux
(Hyprland, Reaper under Xwayland), and their plugin windows show the port's MPC skin with live values.

![Keyscope in Reaper: the KEY page of its MPC skin, scaled to a tiled window](images/desktop-vst3/reaper-keyscope.png)

![Stompbox in Reaper: the INPUT page, with each knob named by the chosen model](images/desktop-vst3/reaper-stompbox.png)

![Chordsmith in Reaper: the PLAY page](images/desktop-vst3/reaper-chordsmith.png)

## Windows (prepared, 2026-10-31, offline under Wine only)

`VST3_TARGET=windows tools/build_vst3.sh <port>/vst.json` cross-builds a 64-bit Windows bundle,
`<name>.vst3/Contents/x86_64-win/<name>.vst3`, with mingw-w64 (`x86_64-w64-mingw32-gcc`). The DLL is static (engine, winpthreads
and the C++ runtime), exports `GetPluginFactory`, `InitDll` and `ExitDll`, and `plugin_dir.h` finds its folder with
`GetModuleFileName`. `VST3_TARGET=windows tools/test_vst3.sh <port>/vst.json` builds the same and runs `vst3_host_test.c`
(built for Windows) under Wine: factory, parameters, audio at three rates, state.

What is not done:

- **Not run on a real Windows host or DAW.** Wine passes the test with `poc/uiprobe`; nobody has loaded a bundle in a
  Windows DAW yet. Copy the bundle to `C:\Program Files\Common Files\VST3`. `--install` is Linux-only.
- **No editor.** `vst3_editor.c` is X11 + cairo + FreeType; a DAW shows its generic parameter view. A Windows editor needs a
  `"HWND"` platform type view and a window/paint layer in place of the X11 one (cairo's win32 surface, or GDI), and cairo and
  FreeType built for mingw (not packaged here). The skin loading and drawing code is platform-neutral and can stay.
- **Engines are POSIX code.** The wrapper builds, but an engine that includes `dlfcn.h`, `unistd.h`, ALSA or similar
  (the Maschine engine does) needs those parts guarded for `_WIN32` first. Self-contained engines such as the probes build as is.
- No installer or catalog entry for Windows binaries.

## macOS (2026-12-06, Ableton Live 12 on an Apple silicon Mac)

On a Mac `tools/build_vst3.sh` builds with clang a bundle `<name>.vst3/Contents/MacOS/<name>` (`-bundle`, arm64) that
exports `GetPluginFactory`, `bundleEntry` and `bundleExit`. It writes `Contents/Info.plist` (identifier
`com.<vendor>.vst3.<name>`, version from `vst.json`) and `Contents/PkgInfo`, strips local symbols and signs the bundle
ad hoc (`codesign --sign -`). The plugin finds its own folder with `dladdr` (`wrapper/vst3_plugin_dir.h`), since
mpc-vst-plugins' `plugin_dir.h` reads `/proc/self/maps`. `--install` copies the bundle to `~/Library/Audio/Plug-Ins/VST3/`
and keeps the data in a `MODULE_SUBDIR` folder (`Contents/MacOS/<subdir>`), as on Linux. Files added there after signing
make `codesign --verify` fail ("a sealed resource is missing or invalid"), but a DAW still loads the bundle (checked with
a probe loader signed as DAWs are). The editor (below) needs Homebrew's `pkgconf`, `cairo` and `freetype`. Its window layer
is Cocoa (`wrapper/vst3_editor_mac.m`).

`tools/test_vst3.sh` runs on the Mac under ASan/UBSan (with no leak check: macOS has no LeakSanitizer), including the
Cocoa editor test (see Testing). Steinberg's `validator` (VST3 SDK 3.8.1, built outside the repo) gives RMXXXL 537 passed,
0 failed (2026-12-05), as on Linux.

**In a DAW (RMXXXL, Ableton Live 12.4.16 Standard, macOS 27.2, arm64, 2026-12-06):** the owner went through the checklist
and it passes:

- the scan lists the plugin under its vendor
- sound is processed at 44.1, 48 and 96 kHz with no clicks, and the delay compensation is right
- the editor opens with the skin and every page, and text is sharp on Retina
- the first click on the editor, while Live's main window has focus, changes the knob
- knobs drag, and the mouse wheel and trackpad step values
- popups, option lists, automation and preset changes all show in the skin
- resizing keeps the skin's shape
- the editor survives closing and reopening, deleting the device while it is open, and two instances
- the state comes back after save and reopen
- tempo sync follows the set

Live lists a plug-in's parameters by itself only up to 64. RMXXXL reports 2161 (81, plus 2080 hidden MIDI CC, pressure and
bend parameters), so its parameters appear in Live's device panel and automation chooser only through Configure, after
being moved in the skin. Live 11.3.43 loaded the bundle and passed sound on 2026-12-05, before the editor existed. The
editor was not tried in Live 11.

**Revoke in the same Live 12.4.16 (2026-12-07):** the owner played Revoke (43 parameters, so all of them show in Live's
device panel without Configure) and it passes:

- the Lever XYPad with the mouse: a press Pulls, a drag up Pulls deeper, a release Returns
- MIDI notes from a MIDI track routed to the plugin: the Lever (36-38, held), Panic (39) and the Release types (49-51)
- pulse buttons fire once per click, and the `Indicator` lamps and the Lever's FilmStrip `Image` follow the plugin's
  pushed values

Steinberg's `validator` gave Revoke 47 passed, 0 failed. Revoke's Panic and X-PAD hits have no lamp or pressed look,
by Revoke's design: they draw only their off picture.

What is not done:

- **Homebrew at run time.** The bundle links Homebrew's `libcairo` and `libfreetype`, so it runs only on a Mac that has
  them; static cairo and FreeType would remove that.
- **arm64 only, ad hoc signed.** No universal binary, no Developer ID signature or notarization: fine on the Mac that
  built it, not for handing out.
- **Two ports in a DAW.** Only RMXXXL and Revoke have been tried in Live; other ports are covered by the offline test only.
- Moving the editor between a Retina and a 1x screen (`viewDidChangeBackingProperties`) has not been checked in a DAW.

## How it maps onto VST3

`wrapper/vst3_wrap.c` drives the same `mpc_engine_t` as `vst2_wrap.c`, from the same generated `params.h`. The VST3 ABI is
hand-written in `wrapper/vst3_abi.h`, with struct sizes asserted against the SDK's headers; no Steinberg SDK is in this
repository.

- **One object.** The plugin is a single component: processor and edit controller in one object, so the controller
  reads the engine directly and nothing passes messages between them.
- **Sample rate.** The engine still runs at 44100 Hz. `wrapper/resample.h` (windowed sinc) converts on the way in and out
  at any host rate. Its time mapping is exact, so it adds no delay of its own beyond the filter's look-ahead.
- **Blocks and latency.** Audio goes through the engine in 128-frame blocks. An effect reports a fixed latency, which the DAW
  compensates: 128 frames at 44.1 kHz, 179 at 48 kHz, 355 at 96 kHz. An instrument renders ahead on demand and reports none.
  MIDI goes in before the engine block that holds it, or at its exact frame with `SAMPLE_ACCURATE`.
- **Parameters** keep their VST2 index as their VST3 ID, so the numbering is the same in both builds. These are left out
  or added:
  - Popup flags are left out (screen-only).
  - Option lists are list parameters, and whole numbers are stepped.
  - Text readouts (`"display": "string"`) are read-only parameters whose text is the engine's.
  - A `dynamic_display` parameter shows the engine's text for its current value (RMXXXL's MIDI Root: `C1`) and a number
    for any other. Text typed into the host reads back when it is the current value's name or a number. Any other name
    is refused rather than read as 0 (2026-12-05, offline).
  - Host changes are applied in `process()` at the block start.
  - Values the engine changes by itself go back to the host through `outputParameterChanges`. That covers presets,
    `display_rev`, `mpc_engine_changed`, CC-mapped parameters and momentary releases.
- **Bypass.** A bypass parameter is added. A bypassed effect outputs its input, delayed by the same latency, so switching
  never shifts timing. A bypassed instrument goes silent. The engine keeps running either way.
- **Presets.** `vst.json` `"presets"` become a program-change parameter. `"programs"` ports keep their own preset
  parameter.
- **MIDI.** Notes arrive as events. VST3 hosts send CCs, pitch bend and channel pressure only as parameters, so hidden
  parameters (one per controller per channel, through IMidiMapping) turn them back into MIDI bytes for the engine. The CC
  20-35 and NRPN control of `vst2_wrap.c` works the same. Every controller move becomes a message, a repeated value too,
  so NRPN data entry can set two parameters to the same value in a row.
- **Transport.** `HAS_LFO_BPM`, `HAS_TRANSPORT` and `HAS_SONG_POS` read the host's tempo, play state and song position.
- **State.** The engine's `"state"` text when it has one. Otherwise every setting is saved as `key=value` lines, leaving
  out `"live"` values. Program and bypass come after them.
- **Identity.** The class ID is `MPC3`, then the four-character `uid`, then a hash of vendor and name. It is stable across
  builds, so saved projects find the plugin again.
- **MPC-specific behaviour is left out:** the parameter-0 hold, Q-Link tick counting and settling, button debounce, and the
  UpdateDisplay throttling.
- **`MPC_DESKTOP`.** Every source is compiled with `-DMPC_DESKTOP=1`, so an engine can leave out what only works on a device,
  such as drawing on MPC's screen (the Tuner does this).
- **Engine data.** A port with a `MODULE_SUBDIR` define gets that folder, empty, next to the `.so`
  (`<Name>.vst3/Contents/x86_64-linux/<subdir>`), where its engine looks for data such as DrumGizmo's kits. `--install` keeps
  the files already in the installed bundle's folder.

## The editor: the MPC skin in the plugin window

`wrapper/vst3_editor.c` draws the port's built skin in the plugin window: the same skin the device shows. It reads values
and text from the engine, as the device does. It is built in when the port's skin has been built and cairo, FreeType and
X11 are installed (`pkg-config cairo freetype2 x11`). On macOS cairo and FreeType are enough (Homebrew), with Cocoa for the
window. The macOS window layer (done 2026-12-06, checked in Live 12: see "macOS") accepts `NSView`, draws the page at the screen's backing
scale (sizes and mouse points stay in points; on Retina the page is drawn at 2 × 2 pixels per point, so text is sharp, and
again when the window moves to a screen with another scale), follows value
changes (a 33 ms `NSTimer` on the main run loop, in the common modes), takes clicks and drags (edits go to the host with
`performEdit`, on the main thread) and the wheel, and resizes (`onSize` sets the child view's frame and redraws the page at
the new size at once); `--shots` draws as on Linux.

- **Skin.** `tools/desktop_skin.py` flattens `TUI.json` into `Contents/Resources/skin/desktop.skin`: one line per image,
  filmstrip, button, label and touch area, in drawing order. It copies the images next to it, and the build adds the
  Titillium Web fonts with their licence (SIL OFL). Items are drawn as `tools/studio.py preview` draws them:
  - filmstrip frames: knobs and sliders, and an `Image` of `imageType` `FilmStrip`, whose frame its handle's parameter
    picks out of `numFrames` (a `film` item; Revoke's Lever, 25 frames on "Lever Drawn"). On the page itself, with no
    handle, it shows its first frame
  - on/off button images
  - `Indicator` lamps: the on image while the handle's parameter is option `indicatorId` of `numIndicatorsInGroup`, as a
    button's is (a `lamp` item; it takes no touch). Revoke's type buttons are drawn by them, and its Roll zones
  - `IndexedEnabling` panels and popups
  - value labels, which show the engine's text; name labels show the engine's name for a `dynamic_name` parameter.
    Text wider than its label is fitted the way MPC fits a label: within a 5 px border on each side, squeezed
    horizontally to 70 % at most, then cut off with "..." (2026-12-06). RMXXXL's FILTER readout, 82 px wide, shows
    "LPF 40 Hz" as "LPF 40 ...", matching the owner's report of the device. Before this change, long values were clipped
    at both ends of the box. Text that fits is drawn as before.

  A component's handle remapping may bind a handle to `ResetOnGestureEnd/Parameter N` as well as `Parameter N`: MPC
  writes that parameter back to 0 when the touch ends. A `Mouse Down → Toggle Switch` on such a handle becomes a `pulse`
  touch area. The action's own handle picks the parameter (an XYPad's `Down`), and `Data` is used when it names none
  (2026-12-07, offline, on Revoke's patched skin: 22 pulse buttons, Down/X/Y on its two XYPads). An `XYPad` becomes an
  `xy` item, in its place among the component's pictures: its puck image is drawn at X/Y, and it takes the touch (no
  other touch area is made for its component). It carries the Down parameter (from the component's `Mouse Down →
  Toggle Switch`, if any), X's and Y's, and which of them are on `ResetOnGestureEnd` (2026-12-07). A handle that a
  component uses but whose remap leaves unbound, or a remap value the converter can't read, is printed as a warning.
  Before 2026-12-07 a FilmStrip `Image` was drawn as a still picture (its whole strip squeezed into its bounds) and an
  `Indicator` not at all; both are drawn from their values now, and redrawn when the plugin changes them (offline: Revoke's
  Lever frame and 22 lamps, 2026-12-07; in Live 12: Revoke, 2026-12-07). `tools/desktop_skin_test.py
  [<skin folder> ...]` tests these bindings, and checks each skin folder given for unbound handles.
- **Pages.** MPC puts page tabs on its function keys; here a strip above the page holds them. The window is the page
  (1280 x 628) plus the 44 px strip, and resizes keeping that shape.
- **Mouse.** A click is a touch:
  - buttons and list options pick their option
  - toggles flip
  - momentary buttons are held while pressed
  - a pulse (`ResetOnGestureEnd`) writes 1, then 0, at the press, as one edit; the wheel leaves it alone
  - an XYPad is driven as MPC drives one, in the order Revoke's probe 9 logged on an MPC One G2 (its XY B: Down, X and
    Y all on `ResetOnGestureEnd`; Revoke `test/fixtures/revoke-probe9.log`):
    - the press writes X, then Y, then the Down pulse (1, then 0); a Down not on `ResetOnGestureEnd` flips instead;
    - a drag writes the axes that change. Off the pad they clamp to 0 or 1, and the gesture goes on;
    - the release writes X and Y as 0 (each one on `ResetOnGestureEnd`).

    X and Y are each one edit from the press to the release, and Down is one edit at the press. Values are the puck's
    centre in whole skin pixels, over the pad less the puck's size, with Y up from the bottom: probe 9's pad gave 190 steps
    on 230 px with a 40 px puck. Both axes are written 0 at the release, even one already at 0. MPC writes only values
    that change, but on the device Revoke also reads the touchscreen for the finger's lift (Revoke ADR 0002); here the
    release is all the plugin gets. A view removed mid-touch ends the touch as a release does. The wheel leaves an XYPad
    alone (2026-12-07, offline; in a DAW: Revoke M1.D4)
  - knobs and sliders drag vertically (300 px for the whole range, in steps for stepped parameters)
  - the wheel nudges a control: a step per notch for a stepped parameter, 1 % otherwise. On macOS a mouse wheel's notch
    is a line; a trackpad's or Magic Mouse's points add up, 10 to a notch. Momentum after the fingers lift is ignored, and
    up is the device's (natural scrolling is undone), so turning the wheel away or pushing two fingers up raises a value.
  - a popup field opens its list; picking an option closes it
- **Host.** It is an X11 view (`X11EmbedWindowID`) in a child window of the host's, with its own X connection. Events and a
  33 ms redraw timer go through the host's `IRunLoop`, as the VST3 rule on Linux requires.
  - The window is a platform layer, `wrapper/vst3_editor_x11.c`, behind a few `win_*` functions (platform type, attach,
    detach, resize, show the drawn page, pending input). On macOS the layer is `wrapper/vst3_editor_mac.m`, Objective-C
    compiled on its own (`-fobjc-arc`) and reached through `wrapper/vst3_editor_mac.h`; its view class is named per port
    and version (`MpcSkinView_<uid hex>_<version>`), since Objective-C class names are global in the DAW's process. Other
    platforms get a stub that refuses every platform type.
    `vst3_editor.c` draws the page into an image and turns input into edits on every platform.
  - Edits reach the host as `beginEdit`/`performEdit`/`endEdit`, so they are automatable and undoable.
  - Read-only parameters and popup flags are kept by the plugin: a click on one is applied in the next `process()`.
  - With no run loop, a thread of the plugin's own runs events and redraws, and all edits go through `process()`.
  - The page is redrawn only when what it shows has changed.
- **Not on the desktop:** the Q-Link knobs and pads, and anything an engine draws straight onto MPC's screen (the Tuner's
  needle; its page shows "NO MPC SCREEN ON THE DESKTOP").

## Testing

`tools/test_vst3.sh <port>/vst.json [--passthrough]` builds the bundle with ASan/UBSan and loads it with
`tools/vst3_host_test.c` the way a DAW does. It checks:

- the factory, and one object answering all three interfaces
- every parameter's info, text and text-to-value round trip
- audio at 44.1, 48 and 96 kHz in uneven block sizes, one of them 16384 frames (an offline render's size: the wrapper
  processes a host block in pieces of 4096)
- that a bypassed effect is its input delayed by exactly the reported latency
- that picking a program reads back and moves parameters
- that CC 1 and pitch bend are mapped, and the readouts after them are printed
- that a parameter set through `process()` survives `getState`/`setState` into a second instance
- the editor: `createView`, the X11 platform type (on macOS: `NSView`, refused without a parent view), its size and the shape it keeps
  when resized
- the pictures a plugin sets itself, with a window test built in (X11 or Cocoa): page 1's `film`, `btn` and `lamp` items
  whose parameter no touch area or XYPad on the page writes (Revoke's Lever Drawn frame and its Selected and Roll zone
  lamps). MIDI notes are played one at a time from 0 until the engine changes one of those parameters by itself and
  `process()` reports it to the host (the push from `mpc_engine_changed`); page 1 drawn by `mpc_vst3_snapshot()` must then
  differ. The note is let go and the search goes on for the others. On Revoke, 2026-12-07: note 36 Pulls the Lever (Lever
  Drawn 0 to 8 of 24) and note 50 picks ECHO (Selected Release); a plugin with no such picture is reported, not failed
- the editor in a real X11 window that is never mapped (nothing shows on screen), when `DISPLAY` is set:
  - a fake host frame supplies an `IRunLoop`
  - the test clicks a page tab, then a list option on that page
  - the click must reach the host as one `beginEdit`/`performEdit`/`endEdit`, and the value must move once `process()` runs
  - on each XYPad on page 1 with Down, X and Y on `ResetOnGestureEnd` (the puck's size is read from its PNG): a press,
    a drag straight up, a drag 40 px out of the pad up and left, and the release there. The host must see exactly the
    calls MPC's order gives (above, under **Mouse**), in order. Then a press on the last pad and `removed()`, which must
    end the touch as a release does
  - `removed()` must unregister from the run loop and destroy the window
- on macOS, the editor in an `NSWindow` out of sight (fully transparent, behind every other window, letting the real mouse
  through; the test is built as Objective-C with `HOST_COCOA`), 20 times over: `attached()` to the window's content view
  must add one child view of the editor's size, which must draw the page (checked in the first round): its pixels must be
  page 1 as `mpc_vst3_snapshot()` renders it at the window's backing scale (2 on a Retina Mac: 2560 x 1344 for RMXXXL,
  identical on 2026-12-06; a page drawn at 1x and scaled up differs in 8 % of them). The window has to
  be ordered in: `[NSWindow sendEvent:]` drops mouse events for a window that isn't on screen. The first round also
  changes the parameter of the first page's first value readout through `process()`, as automation does: within 500 ms of
  run-loop turns the view's pixels must change (the timer's ticks), and once the value is set back they must match the
  first ones again. It then drags the first page's first knob by 60 skin pixels: one `beginEdit`, `performEdit`s, one
  `endEdit`, about 0.2 of the range. A wheel notch on that knob must be one whole edit of one step, and so must 6 + 6
  trackpad points, with no edit after the first 6. (Scroll events are made from a mouse event for the window, with the
  scroll fields of one CoreGraphics made: a scroll `CGEvent` alone has no window, so `sendEvent:` drops it.) Each round
  then clicks a page tab and a list option, sent to the window as AppKit's event loop would: one `beginEdit`/`performEdit`/`endEdit` each round, and in the first the value must move once
  `process()` runs. Every other round first resizes the view to 3/4 as a DAW does (`checkSizeConstraint`, the window's
  content, then `onSize`): the child view must take the new size and the click, at 3/4 of the skin's coordinates, must
  land all the same. In the second round the view must show page 1 at the new size with no timer tick in between
  (1920 x 1008 at backing scale 2 for RMXXXL: identical to the snapshot at 1.5 on 2026-12-06; without the redraw in
  `onSize` 49 % of the pixels differ), and again after growing back to full size. The first round also plays the notes
  that make the plugin set its own pictures' values (above): with no other input, the open view must redraw those pictures
  within 500 ms, in their own bounds, and once a value is back at the start, show them as before (Revoke, 2026-12-07: both
  within one 10 ms turn; with the `film` items left out of the redraw check, the Lever's frame never redraws and the test
  fails). The first round also drives each XYPad on page 1 as the X11 test does,
  with the same calls required, and ends it with a press on the last pad and `removed()` (Revoke's Lever and Roll strip,
  both on macOS and in the Linux container, 2026-12-07). `removed()` must take the child view away. Not covered: `acceptsFirstMouse:` (the test window never
  becomes key and the app never activates, so AppKit delivers the first click either way), natural scrolling, and trackpad
  momentum (`sendEvent:` drops momentum events that follow no real gesture); those are DAW checks

`--shots <dir>` also writes every page as the editor draws it to `<dir>/page<N>.png`, after the audio and MIDI tests so
readouts show something. The folder is created if missing, and no page drawn is a failure. Use it to look over a skin
without a DAW.

`tools/compare_shots.py <a> <b> [--diff <dir>]` (Pillow) compares two such folders. Without `--diff`, the pages must
match in count, size and every pixel, or it exits 1: use it for a change that must not alter the drawing, with both runs
in the same container (rendering there is deterministic: two runs give byte-identical PNGs, checked 2026-12-05). With
`--diff`, it writes `<dir>/page<N>.png` as `<a>` | `<b>` | `<a>` in dimmed grey with differing pixels in red, and
always exits 0: use it where cairo, FreeType or hinting differ (Linux vs macOS) and look over the result by eye.

`tools/test_vst3_docker.sh <port>/vst.json [--passthrough] [--shots <dir>]` runs the same test in a Debian trixie arm64
container under Xvfb, so the X11 window test runs from a Mac or any Docker host. The image is built on first use and kept
under a tag named after its recipe's hash. This repo, the port's folder and mpc-vst-plugins are mounted at their host paths,
and the build writes into the port's `build/vst3-san` as it would on Linux.

`--passthrough` is for an effect that passes audio unchanged, such as an analyser. Its output must then equal its input
at the reported latency, which checks the resampling and the latency together.

Set `VST3_VALIDATOR` to Steinberg's `validator` to also run `validator -e` on the normal build. Build it from the VST3
SDK outside this repo; it needs only the `validator` target. `public.sdk/samples/vst-hosting` also holds a GTK editor
host, so build only that target.

Results on 2026-10-30, offline (x86_64, gcc 15):

- **Keyscope:** passthrough error -86 dB at 44.1 kHz and -85/-84 dB at 48/96 kHz. That is the engine's 16-bit audio, not the
  converter. Its readouts named the test tones' chord (A5) and key (A major) at 48 kHz. `validator -e`: 537 passed, 0
  failed.
- **A test synth with presets and `SAMPLE_ACCURATE`:** `validator -e`: 537/537.
- **Passing `test_vst3.sh`:** Tuner, Maschine Group (the same output at all three rates), DrumGizmo, Chordsmith, Groover,
  Plugin Manager, and the `poc/` probes.
  - Maschine's LeakSanitizer report comes from ALSA's config cache, and `test_port.sh` shows the same.
- **With the editor (2026-10-30, offline):** Keyscope, Chordsmith, Groover, Tuner, DrumGizmo and Stompbox pass `test_vst3.sh`
  under ASan, with the hidden window drawn. `validator -e` gives 537/537 for each, and every page snapshot was checked
  against the skin.
  - In Keyscope, Chordsmith, Tuner and DrumGizmo the window test clicked a list option. Groover and Stompbox have none that
    is always shown, so they were only drawn.
  - Stompbox needs `ASAN_OPTIONS=alloc_dealloc_mismatch=0` (upstream guitarix), as its own tests do.
  - The test found that cairo caches a copy of each image drawn onto an X surface, which kept the X connection alive after
    `removed()`. The editor now draws into an image and copies that to the window.
- **Reaper 7.82, Linux (Hyprland, Reaper under Xwayland), 2026-10-30:** Keyscope, Stompbox, Groover, Chordsmith, DrumGizmo and
  the Tuner each loaded from `~/.vst3`, and their windows opened and drew their skins. A tiled window scaled the page up.
  Nothing was clicked in Reaper; mouse input is covered by the offline window test only.
