# Mac: the mouse for analog games, and the TAITO paddle & trackball (Egret II mini)

2026-12-18, user request: support the TAITO USB Paddle & Trackball Controller (Egret II mini) in the Replay apps; first
on the Mac ("取り急ぎMacで確認したい"). ReplayNES's Arkanoid (Vaus paddle) and the other platforms come later.

## The device (measured on mbp2025-k, IOHID, 2026-12-18)

- USB 0x0ae4:0x0701 "TAITO USB Paddle & Trackball Controller"; a HID mouse: X, Y, wheel (relative, 8-bit) and
  buttons with usages 22-30.
- Trackball: X (right +) and Y (up -), about 100 counts a second turned by hand.
- Paddle: the wheel (right -), about 700-1000 counts a second (about 8x the trackball's).
- Buttons: left purple 29, pink 23, white 26, light blue 24, right purple 30.

## Adopted (Mac app, apps/macos/Sources/App/MouseInput.swift)

- Mice read raw through IOHID (Input Monitoring permission): the wheel's counts without the system's scroll
  acceleration; the pointer is hidden and held still while a game that binds ms: ids plays (not behind a menu,
  not while another app is active).
- The physical ids of the desktop's InputRouter (ms:dx, ms:dy, ms:x, ms:y, ms:wheel, ms:left ...): the frontend
  core's default bindings already give another core's analog controls to them (Arkanoid's dial = ms:dx).
- A dial / trackball is a speed past the layout's dead zone (FBNeo ignores below 6400 / 32767), as the desktop's
  pastDeadzone: without it a hand's slow turn did nothing (the first try: the trackball barely moved Arkanoid's
  paddle, the paddle not at all).
- Raw counts per dial unit and frame: trackball 4, paddle 20 (8 / 40 at first: the user asked for about two steps faster; UserDefaults mouseTrackballCounts /
  mousePaddleCounts to tune). The TAITO paddle (the wheel) turns the dial with the trackball's X.
- TAITO buttons (the user's choice): purple 29 / 30 = ms:left (button 1, either), pink 23 = ms:coin, light blue
  24 = ms:start, white 26 = ms:right. ms:coin / ms:start are new physical ids in the frontend core, bound by
  default to p1.coin / p1.start when the layout uses the mouse.

## Not yet

- The user's check of the second build (speeds, buttons) on mbp2025-k.
- ReplayNES (Nestopia's Arkanoid paddle: an input device and record bytes in the engine), the desktop apps (the
  wheel as a dial, buttons 23-30 through SDL), iPhone / iPad (GCMouse).
