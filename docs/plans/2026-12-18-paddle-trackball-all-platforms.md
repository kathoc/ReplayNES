# The TAITO Paddle & Trackball on every platform: its own device, speeds and buttons in Controls

2026-12-18, user request (after the Mac try, docs/plans/2026-12-18-mac-mouse-paddle.md): "イーグレットツーミニのパドル
コントローラーを識別し、コントローラーの操作設定で感度やボタンアサインを変えられるようにしてほしい。Macだけでなく、
全機種で対応してほしい。"

## The device (measured on mbp2025-k)

USB 0x0ae4:0x0701 "TAITO USB Paddle & Trackball Controller", a HID mouse. Report descriptor (ioreg):

    05 01 09 02 a1 01 09 01 a1 00 15 00 25 01 35 00 45 01 75 01 95 09 05 09 19 16 29 1e 81 02
    95 07 81 01 05 01 15 81 25 7f 35 81 45 7f 75 08 09 30 09 31 09 38 95 03 81 06 c0 c0

One 5-byte input report, no report id: 9 buttons (usages 0x16-0x1E, bits 0-8), 7 bits padding, then X, Y, wheel
(signed 8-bit, relative). Paddle = wheel (right = negative), trackball = X (right +) / Y (up -).
Buttons: left purple 0x1D, pink 0x17, white 0x1A, light blue 0x18, right purple 0x1E (0x16, 0x19, 0x1B, 0x1C: none
pressed in the test; kept as spare ids).

The buttons are not mouse buttons 1-5. Where a platform only gives a mouse's buttons 1-5 (Windows' mouse driver,
SDL's mouse events) they do not arrive at all; the raw report does.

## Requirements

1. The app recognizes the device (vendor / product id, or its name where the id is not given) and treats it as
   its own controller, apart from the mouse: its inputs have their own physical ids, work without the Mouse setting,
   and do not move the pointer's ids (ms:).
2. Controls has a page for it: the paddle's and the trackball's speed, and which action each of its buttons does.
3. Every platform: macOS, iOS / iPadOS, Windows, Linux, Android (ReplayArcade first; ReplayNES's Arkanoid needs the
   engine's Vaus controller and a record-format change: a later step).
4. The defaults are what the user chose on the Mac: purple = fire (button 1), pink = coin, light blue = start,
   white = button 2, the paddle and the trackball's X turn a dial / trackball; speeds as the second Mac build
   (trackball 4 counts, paddle 20 counts per dial unit and frame).

## Adopted design

- Physical ids `pd:` (paddle device): `pd:paddle`, `pd:ball.x`, `pd:ball.y` (relative axes, set once a frame),
  `pd:b22` ... `pd:b30` (buttons by HID usage; display names by color). The frontend core's default bindings give
  them to a layout as above, like the mouse's (frontend/src/input.cpp).
- The conversion is shared (frontend, new `rnf_paddle_*`): a platform passes raw counts or the raw report; once a
  frame the core sets `pd:` axes as a speed past the layout's dial dead zone (pastDeadzone), scaled by the speeds.
- The speeds are input-config values (like the stick threshold), so every platform saves them with its bindings.
- Readers:
  - macOS: IOHID by vendor / product (exists in MouseInput.swift; moves to `pd:`).
  - Windows / Linux / Android (the SDL desktop app): SDL's hidapi opens the device and reads the raw report
    (Linux hidraw, Android USB host with the user's permission). Windows' HID stack keeps a mouse's collection to
    itself: there the paddle and trackball come from SDL's mouse events of that mouse (by its name) and the buttons
    only if measured to arrive.
  - iOS / iPadOS: GCMouse (no HID access for apps): motion, scroll (the paddle) and whatever buttons it reports;
    measured on the iPad.
- Controls page "Paddle & Trackball" (settings.controls): Paddle Speed, Trackball Speed (sliders), Buttons (a list of
  actions like the Keyboard page; pressing a device button assigns it).

## Considered and set aside

- Keep the device on `ms:` ids with mouse-button aliases: one device would share the mouse's speed and bindings;
  no separate assignments (requirement 1).
- A picture of the device on the Controller page: much drawing for one device; the list page does the job.
- Per-platform conversion code (as the Mac build had): three copies of one formula; moved into the core.
- Read the device as a game controller through SDL's joystick drivers: SDL has none for it; hidapi reads it as is.
- A driver / filter on Windows for the buttons: out of scope; measured first.

## Steps

1. Core: `pd:` ids, names, defaults, `rnf_paddle_*` report parser and per-frame conversion, config speeds; tests.
2. macOS: MouseInput to the core; the Controls page (SwiftUI). Try on mbp2025-k.
3. Desktop (Windows / Linux / Android): SDL hidapi reader, mouse fallback, the Controls page (ImGui).
4. iOS / iPadOS: GCMouse reader, the Controls page. Try on the iPad.
5. Measure on the real platforms the user can plug the device into; record what arrives.

Test machines (the user's answer, 2026-12-18): macOS on mbp2025-k, and the final check on Android (the Legion Tab).
Windows, Linux and iPhone / iPad are built and unit-tested but not tried with the device (no machine to plug it
into: Windows and Linux are VMs on macsrv, which nobody touches).

## Results (2026-12-18)

- Core: `rnf_paddle_*` (frontend/src/paddle.cpp), `pd:` ids and defaults, `rn_input_set_setting` (engine; saved as
  "settings" only when set). Tests: test_frontend_input (report, frame, speeds, save / load, names),
  test_input_profiles (defaults on a dial layout, none on a stick layout).
- macOS: MouseInput finds the controller with IOKit notifications (no permission) and opens IOHID (Input
  Monitoring); Controls › Paddle & Trackball while plugged in. Tried on mbp2025-k with Arkanoid.
- Desktop (Windows / Linux / Android): InputRouter's reader thread through SDL_hid. SDL lists game controllers
  only unless SDL_HINT_HIDAPI_ENUMERATE_ONLY_CONTROLLERS is off: the first try on a Mac found nothing. With it, a
  probe of the same path (SDL_hid + rnf_paddle_report) on mbp2025-k read the five buttons (0x1d 0x17 0x1a 0x18
  0x1e), the paddle (right +) and the trackball. The controller sends a report every 8 ms even at rest. Android
  opens it after the user's USB permission ("waiting for permission" until then: the reader tries every 2 s).
  Windows: the OS mouse of its name gives the paddle and the trackball where the HID does not read (not tried).
- iPhone / iPad: GCMouse by name; motion and scroll; buttons by GameController's numbering (not measured). The
  iPhone's Controls page has six rows: while the controller is plugged in its row takes Touch Controls' place.

## Paddle counts straight to the game (2026-12-18, plan A, the author's approval)

Measured on the Legion Tab with Cameltry: a turn of the paddle is about 768 counts (2 turns 1541, 4 turns 3067, a fast
turn 770 with 37 cut off). The game turned about 135° for a slow turn, and a different amount at other speeds: the
counts became a speed (-1..1) and went through FBNeo's libretro input (dead zone 200, rescaled to at most ±824 a
frame) and the driver's dial code. No single factor can match 360°, 720° and 1440°, and ±824 a frame caps a 1:1
paddle at about 0.45 turns a second (a fast turn is about 1.5).

Adopted:
- The core declares, after all its other bytes, a count axis `<axis>.count` (int16) for each dial-like axis
  (kRelativeInputs). The value is in the units of the driver's port, added by a FBNeo patch to the port's value
  after the libretro conversion (retro_input.cpp, BIT_ANALOG_REL: ReplayArcadeAnalogCounts). Nothing else reaches it:
  sticks, mice, the trackball, buttons and games without dials take the same path as before.
- InputPipeline: a physical input may give counts beside its value (`<source>.count`, e.g. `pd:paddle.count`). For an
  axis whose layout has its count axis, such a source's counts go to the count axis (summed, int16) and its value is
  left out of the axis; with no count axis (an older project) its value goes to the axis as before.
- rnf_paddle_frame gives `pd:paddle.count`: counts × kPortPerCount × the paddle speed, the fraction carried over.
- Projects: a stored layout equal to the core's without its count axes opens (the records have no count bytes: zero);
  the session keeps the stored layout, so an old project plays and records as before. New projects record the counts.
- The frontend's layout leaves the count axes out (no action, no binding, nothing in Controls).

Set aside: more counts through the existing axis (the ±824 cap stays); a correction curve over the speed path (B: it
cannot match every speed); a layout change for all axes (every arcade project would stop opening).

Results (2026-12-18, the Legion Tab and the Mac):
- test_fbneo_core: the count axis changes Cameltry and Arkanoid (frames before the counts identical); an older
  project (its manifest's layout without count axes) opens, keeps that layout through a power-on, has the core's
  hints, and the paddle turns it through the axis as before; record / replay / export of Aliens, Daimakai, Gradius,
  Gradius II, Salamander, Arkanoid, Cameltry and Syvalion pass. Syvalion's trackball does nothing in the scripted run
  either way: not tested there.
- Two faults found on the way, both fixed at the cause: Session::powerOnFresh replaced an older project's layout
  with the core's at every power-on (the app's counts were then dropped: no turn at all); keeping the stored layout
  itself lost the frontend's hints (dial, dead zone: slow turns fell under FBNeo's dead zone). It now keeps the core's
  layout without its count axes.
- kPortPerCount: 144 turned Cameltry's maze about 140° for a half turn of the paddle; 185 (144 × 180 / 140) - the
  author: "a little off, but much better; fix it here". The paddle speed setting fine-tunes per game.
- Only a project begun with this build (or later) takes the counts; older projects keep the speed path.

## The paddle in the menus on the Mac and iPhone / iPad (2026-12-20, the author's request)

Same behaviour as the desktop and Android builds, in the shared InputManager (apps/macos/Sources/App):
- `routePaddleButton`: Controls' capture first; a button bound to hk.menu (white by default) opens / closes the
  Quick Menu in a game and the menus and never reaches the game; in the menus right purple = confirm, left purple =
  back. A release always reaches rnf_paddle_button, so the core's held state stays true (the desktop's "white
  toggled twice" fault).
- The paddle's motion reaches rnf_paddle in the menus too; a main-thread timer (60 Hz, only while the menus have
  the controller and it is plugged in) takes rnf_paddle_menu_steps and calls `onPaddleSteps`. The game's frame
  takes no paddle turn behind a menu; going live or back releases the turn both ways.
- AppModel.handlePaddleSteps: a dialog / the export sheet left / right; the Quick Menu (QuickMenuController.paddleStep:
  tiles and cards an item a step, a paged page's end turns the page; rows and the controller page up / down); the
  library (Mac LibraryNav.paddleStep: the cards in order, the Continue card before the first; iPhone: its left /
  right, already in order).
- The trackball: the system's own pointer (a HID mouse on the Mac; iPadOS's pointer). No click from the
  controller's buttons there (set aside: synthesising clicks needs Accessibility on the Mac).
- Not measured: on iPhone / iPad GameController numbers the buttons, not by HID usage (PaddleGCMouse's guess);
  white / purple there wait for a device's log.
