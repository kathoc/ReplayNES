// When the on-screen controller shows (Android; app.cpp's frame loop sets TouchControls::Frame::show from it).
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

namespace rnl::touch {

struct ShowWhen {
  bool session = false;       // a game is open
  bool playCovered = false;   // a menu or a dialog covers the game
  bool hideWithPad = false;   // Settings: hide it while a controller is connected
  int pads = 0;               // controllers connected
  bool screensaver = false;   // the screensaver's demo plays (a demo is not played by hand)
};

inline bool controlsShown(const ShowWhen& s) {
  return s.session && !s.playCovered && !(s.hideWithPad && s.pads > 0) && !s.screensaver;
}

}  // namespace rnl::touch
