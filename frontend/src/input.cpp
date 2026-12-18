// Input catalog: action names + localized labels, default bindings per keyboard scheme, saved
// layout migrations, paused-step directions, physical-id display names, controller families,
// positional face mapping (Apple GameController by family + glyph, SDL3, XInput) and the
// assignment summaries of the controller diagram. The binding table itself lives in the engine
// (rn_input JSON); this file only describes it.
//
// Face buttons are bound by POSITION ("gc<slot>:face.south/east/west/north"), never by label:
// GameController.framework names Xbox / PlayStation / MFi face buttons by position (buttonA =
// south) but Nintendo controllers by their printed label (buttonA = the "A" button = east).
// NES A is always the east button and NES B the south button. SDL3 gamepad buttons are already
// positional (SDL_GAMEPAD_BUTTON_SOUTH ...).
// SPDX-License-Identifier: GPL-2.0-or-later
#include <algorithm>
#include <memory>
#include <map>
#include <cstdio>
#include <cstdlib>
#include "input/InputLayout.h"
#include <set>

#include "common.hpp"
#include "util/Json.h"

using namespace rnf;

namespace {

struct ActionDef {
  const char* id;
  const char* label;  // localization key, or plain text when !localized
  bool localized;
  rnf_action_group group;
};

const ActionDef kActions[] = {
    {"p1.up", RNF_L("↑ Up"), true, RNF_GROUP_PLAYER1},
    {"p1.down", RNF_L("↓ Down"), true, RNF_GROUP_PLAYER1},
    {"p1.left", RNF_L("← Left"), true, RNF_GROUP_PLAYER1},
    {"p1.right", RNF_L("→ Right"), true, RNF_GROUP_PLAYER1},
    {"p1.a", "A", false, RNF_GROUP_PLAYER1},
    {"p1.b", "B", false, RNF_GROUP_PLAYER1},
    {"p1.select", "SELECT", false, RNF_GROUP_PLAYER1},
    {"p1.start", "START", false, RNF_GROUP_PLAYER1},
    {"p1.turbo_a", RNF_L("Turbo A"), true, RNF_GROUP_PLAYER1},
    {"p1.turbo_b", RNF_L("Turbo B"), true, RNF_GROUP_PLAYER1},
    {"p2.up", RNF_L("↑ Up"), true, RNF_GROUP_PLAYER2},
    {"p2.down", RNF_L("↓ Down"), true, RNF_GROUP_PLAYER2},
    {"p2.left", RNF_L("← Left"), true, RNF_GROUP_PLAYER2},
    {"p2.right", RNF_L("→ Right"), true, RNF_GROUP_PLAYER2},
    {"p2.a", "A", false, RNF_GROUP_PLAYER2},
    {"p2.b", "B", false, RNF_GROUP_PLAYER2},
    {"p2.select", "SELECT", false, RNF_GROUP_PLAYER2},
    {"p2.start", "START", false, RNF_GROUP_PLAYER2},
    {"p2.turbo_a", RNF_L("Turbo A"), true, RNF_GROUP_PLAYER2},
    {"p2.turbo_b", RNF_L("Turbo B"), true, RNF_GROUP_PLAYER2},
    {"hk.rewind", RNF_L("Rewind (while held)"), true, RNF_GROUP_HOTKEY},
    {"hk.fast_forward", RNF_L("Fast-forward (while held, recorded range only)"), true, RNF_GROUP_HOTKEY},
    {"hk.pause", RNF_L("Pause / Resume"), true, RNF_GROUP_HOTKEY},
    {"hk.slow", RNF_L("Slow motion (normal ⇔ 1/2)"), true, RNF_GROUP_HOTKEY},
    {"hk.frame_advance", RNF_L("Frame Advance"), true, RNF_GROUP_HOTKEY},
    {"hk.step_back", RNF_L("Step Back One Frame"), true, RNF_GROUP_HOTKEY},
    {"hk.toggle_mode", RNF_L("Playback on / off (ends practice)"), true, RNF_GROUP_HOTKEY},
    {"hk.bookmark", RNF_L("Add Bookmark"), true, RNF_GROUP_HOTKEY},
    {"hk.undo_take", RNF_L("Undo Retry (for 10 s after a retry)"), true, RNF_GROUP_HOTKEY},
    {"hk.save", RNF_L("Save"), true, RNF_GROUP_HOTKEY},
    {"hk.soft_reset", RNF_L("Soft Reset"), true, RNF_GROUP_HOTKEY},
    {"hk.power_cycle", RNF_L("Power Cycle"), true, RNF_GROUP_HOTKEY},
    {"hk.menu", RNF_L("Quick Menu"), true, RNF_GROUP_HOTKEY},
};
constexpr size_t kActionCount = sizeof(kActions) / sizeof(kActions[0]);

rn::InputLayout activeLayout = rn::InputLayout::nes();
struct OwnedAction { std::string id, label; rnf_action_group group; };
std::vector<OwnedAction> layoutActions;
std::vector<ActionDef> catalog;
rnf_action_group playerGroup(int p) {
  static const rnf_action_group groups[] = {RNF_GROUP_PLAYER1, RNF_GROUP_PLAYER2, RNF_GROUP_PLAYER3, RNF_GROUP_PLAYER4};
  return p >= 0 && p < 4 ? groups[p] : RNF_GROUP_SYSTEM;
}
rnf_action_group actionGroup(const std::string& id) {
  return id.size() > 3 && id[0] == 'p' && id[1] >= '1' && id[1] <= '4' && id[2] == '.'
      ? playerGroup(id[1] - '1') : RNF_GROUP_SYSTEM;
}
std::string fallbackLabel(const std::string& id) {
  const auto dot = id.rfind('.');
  std::string name = dot == std::string::npos ? id : id.substr(dot + 1);
  if (name.size() > 1 && name[0] == 'b' && name[1] >= '1' && name[1] <= '9' &&
      name.size() <= 9 && std::all_of(name.begin() + 1, name.end(), [](char c) { return c >= '0' && c <= '9'; }))
    return trf(RNF_L("Button %lld"), {argI(std::stoll(name.substr(1)))});
  static const std::pair<const char*, const char*> names[] = {
      {"up", RNF_L("Up")}, {"down", RNF_L("Down")}, {"left", RNF_L("Left")}, {"right", RNF_L("Right")},
      {"coin", RNF_L("Coin")}, {"start", RNF_L("Start")}, {"select", RNF_L("Select")},
      {"service", RNF_L("Service")}, {"test", RNF_L("Test")}, {"throttle", RNF_L("Throttle")},
      {"a", RNF_L("A")}, {"b", RNF_L("B")}, {"x", RNF_L("X")}, {"y", RNF_L("Y")},
      {"rx", RNF_L("RX")}, {"ry", RNF_L("RY")},
  };
  for (const auto& entry : names) if (name == entry.first) return tr(entry.second);
  if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') name[0] -= 'a' - 'A';
  // Core-specific ids and explicit labels are also product-overridable translation keys.
  return tr(name.c_str());
}
std::string layoutLabel(const std::string& action) {
  for (const auto& b : activeLayout.buttons) {
    const bool turbo = action == activeLayout.turboOf(b);
    if (action != b.id && !turbo) continue;
    const std::string label = b.label.empty() ? fallbackLabel(b.id) : tr(b.label.c_str());
    return turbo ? trf(RNF_L("%@ (Turbo)"), {argS(label)}) : label;
  }
  for (const auto& a : activeLayout.axes)
    if (action == a.id) return a.label.empty() ? fallbackLabel(a.id) : tr(a.label.c_str());
  return tr(action.c_str());
}
const std::vector<ActionDef>& actions() {
  static const std::vector<ActionDef> nes(kActions, kActions + kActionCount);
  return activeLayout.isNes() ? nes : catalog;
}


struct Pair {
  const char* input;
  const char* action;
};

// Keyboard part of the defaults, macOS virtual key codes.
const Pair kKeyboardMac[] = {
    {"kb:126", "p1.up"}, {"kb:125", "p1.down"}, {"kb:123", "p1.left"}, {"kb:124", "p1.right"},
    {"kb:7", "p1.a"}, {"kb:6", "p1.b"},              // X = A, Z = B
    {"kb:1", "p1.turbo_a"}, {"kb:0", "p1.turbo_b"},  // S = turbo A, A = turbo B
    {"kb:36", "p1.start"}, {"kb:60", "p1.select"},   // Return = START, right Shift = SELECT
    {"kb:42", "p1.select"},                          // \ = SELECT (laptops)
    {"kb:49", "hk.pause"},                           // Space
    {"kb:47", "hk.frame_advance"},                   // .
    {"kb:43", "hk.step_back"},                       // ,
    {"kb:51", "hk.rewind"},                          // Delete (Backspace)
    {"kb:48", "hk.fast_forward"},                    // Tab
    {"kb:37", "hk.slow"},                            // L
    {"kb:11", "hk.bookmark"},                        // B
    {"kb:53", "hk.menu"},                            // Esc
};
// The same keys as SDL3 scancodes.
const Pair kKeyboardSDL[] = {
    {"kb:82", "p1.up"}, {"kb:81", "p1.down"}, {"kb:80", "p1.left"}, {"kb:79", "p1.right"},
    {"kb:27", "p1.a"}, {"kb:29", "p1.b"},
    {"kb:22", "p1.turbo_a"}, {"kb:4", "p1.turbo_b"},
    {"kb:40", "p1.start"}, {"kb:229", "p1.select"},
    {"kb:49", "p1.select"},
    {"kb:44", "hk.pause"},
    {"kb:55", "hk.frame_advance"},
    {"kb:54", "hk.step_back"},
    {"kb:42", "hk.rewind"},
    {"kb:43", "hk.fast_forward"},
    {"kb:15", "hk.slow"},
    {"kb:5", "hk.bookmark"},
    {"kb:41", "hk.menu"},
};
// Controller slot 0 -> P1, slot 1 -> P2. Face buttons by POSITION: east = A, south = B
// (Nintendo's own A/B; B/A on Xbox, ○/✕ on PlayStation), north = turbo A, west = turbo B.
// In-game controls (hotkeys, never recorded): L2 hold = rewind, R2 hold = fast-forward,
// L+R together = Quick Menu (a two-button combo id that the frontend presses through its chord
// detector, rnf_chord). L or R alone do nothing in play (layout 8: no misfires); L held + R = pause
// and step forward, R held + L = step back, L or R held + START = pause (the frontends' gestures on
// the combo members, docs/design/UI_REDESIGN.md). While paused L / R and the D-pad ←/→ step frames.
const Pair kController[] = {
    {"gc0:dpad.up", "p1.up"}, {"gc0:dpad.down", "p1.down"}, {"gc0:dpad.left", "p1.left"}, {"gc0:dpad.right", "p1.right"},
    {"gc0:lstick.up", "p1.up"}, {"gc0:lstick.down", "p1.down"}, {"gc0:lstick.left", "p1.left"}, {"gc0:lstick.right", "p1.right"},
    {"gc0:face.east", "p1.a"}, {"gc0:face.south", "p1.b"}, {"gc0:face.north", "p1.turbo_a"}, {"gc0:face.west", "p1.turbo_b"},
    {"gc0:menu", "p1.start"}, {"gc0:options", "p1.select"},
    {"gc0:leftTrigger", "hk.rewind"}, {"gc0:rightTrigger", "hk.fast_forward"},
    {"gc0:leftShoulder+gc0:rightShoulder", "hk.menu"},
    // L3+R3 together: Undo of a retry (docs/design/VTR_UX.md; layout 9: a soft stick clicked L3 alone by accident).
    {"gc0:leftThumb+gc0:rightThumb", "hk.undo_take"},
    {"gc1:dpad.up", "p2.up"}, {"gc1:dpad.down", "p2.down"}, {"gc1:dpad.left", "p2.left"}, {"gc1:dpad.right", "p2.right"},
    {"gc1:lstick.up", "p2.up"}, {"gc1:lstick.down", "p2.down"}, {"gc1:lstick.left", "p2.left"}, {"gc1:lstick.right", "p2.right"},
    {"gc1:face.east", "p2.a"}, {"gc1:face.south", "p2.b"}, {"gc1:face.north", "p2.turbo_a"}, {"gc1:face.west", "p2.turbo_b"},
    {"gc1:menu", "p2.start"}, {"gc1:options", "p2.select"},
};
constexpr size_t kKeyboardCount = sizeof(kKeyboardMac) / sizeof(kKeyboardMac[0]);
static_assert(sizeof(kKeyboardSDL) / sizeof(kKeyboardSDL[0]) == kKeyboardCount, "same keyboard layout");
constexpr size_t kControllerCount = sizeof(kController) / sizeof(kController[0]);

const Pair kLegacyControllerHotkeys[] = {
    {"gc0:leftShoulder", "hk.rewind"}, {"gc0:rightShoulder", "hk.fast_forward"},
    {"gc0:leftTrigger", "hk.step_back"}, {"gc0:rightTrigger", "hk.frame_advance"},
};
// Layouts 2-7 (layout 1 -> 2 migrates to these; layout 7 -> 8 then drops L slow / R pause).
const Pair kControllerHotkeys[] = {
    {"gc0:leftTrigger", "hk.rewind"}, {"gc0:rightTrigger", "hk.fast_forward"},
    {"gc0:leftShoulder", "hk.slow"}, {"gc0:rightShoulder", "hk.pause"},
};
// Layout <= 7 pad 1 shoulder defaults, dropped by layout 7 -> 8.
const Pair kLayout7ShoulderHotkeys[] = {
    {"gc0:leftShoulder", "hk.slow"}, {"gc0:rightShoulder", "hk.pause"},
};
// Layouts 2-3 had the triggers the other way round (R2 rewind, L2 fast-forward).
const Pair kLayout3TriggerHotkeys[] = {
    {"gc0:rightTrigger", "hk.rewind"}, {"gc0:leftTrigger", "hk.fast_forward"},
};
const char* const kLegacyFaceNames[] = {"buttonA", "buttonB", "buttonX", "buttonY"};

Pair defaultAt(rnf_keyboard_scheme scheme, size_t i) {
  if (i < kKeyboardCount) return scheme == RNF_KEYBOARD_SDL ? kKeyboardSDL[i] : kKeyboardMac[i];
  return kController[i - kKeyboardCount];
}

Pairs defaults(rnf_keyboard_scheme scheme = RNF_KEYBOARD_MACOS, bool stick = false) {
  Pairs out;
  if (!activeLayout.isNes()) {
    const Pair* keyboard = scheme == RNF_KEYBOARD_SDL ? kKeyboardSDL : kKeyboardMac;
    for (size_t i = 0; i < kKeyboardCount; ++i)
      if (std::string(keyboard[i].action).find("hk.") == 0) out.emplace_back(keyboard[i].input, keyboard[i].action);
    for (auto& pair : kController)
      if (std::string(pair.action).find("hk.") == 0) out.emplace_back(pair.input, pair.action);
    if (stick) {
      out.erase(std::remove_if(out.begin(), out.end(), [](const auto& p) {
        return p.first.find("gc0:") == 0 && p.second != "hk.undo_take";
      }), out.end());
      out.emplace_back("gc0:leftTrigger", "hk.rewind");
      out.emplace_back("gc0:leftShoulder", "hk.fast_forward");
      out.emplace_back("gc0:leftShoulder+gc0:leftTrigger", "hk.menu");
    }
    // Numbered buttons ("b<n>") take the face buttons in arcade order (button 1 at the bottom, as
    // FinalBurn Neo and MAME lay them out on a pad), then, except for player 1 (whose shoulders are
    // hotkeys), the shoulders. Gaps in the numbering do not leave a button unbound: Galaxy Force II
    // has b1, b2, b7 (brake) and b8 (accelerator). Face buttons left over take the turbo of
    // button 1, 2, ... (Gradius: the top button is button 1's turbo), as the NES layout has turbo
    // on its spare face buttons.
    static const char* const kFireElements[] = {"face.south", "face.east", "face.west", "face.north",
                                                "leftShoulder", "rightShoulder"};
    const size_t kFaces = 4;
    struct Fire { int number; std::string id, turbo; bool operator<(const Fire& o) const { return number < o.number; } };
    std::map<int, std::vector<Fire>> fire;  // by slot
    for (auto& b : activeLayout.buttons) {
      if (actionGroup(b.id) == RNF_GROUP_SYSTEM) continue;
      int slot = b.id[1] - '1';
      std::string pre = "gc" + std::to_string(slot) + ":", name = b.id.substr(3);
      if (name == "up" || name == "down" || name == "left" || name == "right") {
        out.emplace_back(pre + "dpad." + name, b.id);
        out.emplace_back(pre + "lstick." + name, b.id);
      } else if (name == "coin") {
        out.emplace_back(pre + "options", b.id);
      } else if (name == "start") {
        out.emplace_back(pre + "menu", b.id);
      } else if (name.size() > 1 && name[0] == 'b' && name.find_first_not_of("0123456789", 1) == std::string::npos) {
        fire[slot].push_back({std::atoi(name.c_str() + 1), b.id, activeLayout.turboOf(b)});
      }
    }
    // The keyboard, as MAME has it: the arrows, buttons 1-6 on Z X C / A S D, coin 5 / 6, start
    // 1 / 2 (and Return) for players 1 / 2. None of them is a hotkey.
    const bool sdl = scheme == RNF_KEYBOARD_SDL;
    const char* const kKeyFire[] = {sdl ? "kb:29" : "kb:6", sdl ? "kb:27" : "kb:7", sdl ? "kb:6" : "kb:8",
                                    sdl ? "kb:4" : "kb:0",  sdl ? "kb:22" : "kb:1", sdl ? "kb:7" : "kb:2"};
    for (auto& b : activeLayout.buttons) {
      const std::string name = b.id.substr(3);
      const char* key = nullptr;
      if (b.id[1] == '1') {
        if (name == "up") key = sdl ? "kb:82" : "kb:126";
        else if (name == "down") key = sdl ? "kb:81" : "kb:125";
        else if (name == "left") key = sdl ? "kb:80" : "kb:123";
        else if (name == "right") key = sdl ? "kb:79" : "kb:124";
        else if (name == "coin") key = sdl ? "kb:34" : "kb:23";
        else if (name == "start") {
          out.emplace_back(sdl ? "kb:40" : "kb:36", b.id);
          key = sdl ? "kb:30" : "kb:18";
        }
      } else if (b.id[1] == '2') {
        if (name == "coin") key = sdl ? "kb:35" : "kb:22";
        else if (name == "start") key = sdl ? "kb:31" : "kb:19";
      }
      if (key) out.emplace_back(key, b.id);
    }
    if (fire.count(0)) {
      std::vector<Fire> list = fire[0];
      std::stable_sort(list.begin(), list.end());
      for (size_t i = 0; i < list.size() && i < 6; ++i) out.emplace_back(kKeyFire[i], list[i].id);
    }
    // The mouse, for a game with analog controls (player 1): a dial or trackball follows its
    // motion, a stick or a lever its position (moved like a stick), a further lever (After Burner
    // II's throttle) the wheel; buttons 1-3 are the left, right and middle buttons. Without a lever
    // for the wheel, it presses the accelerator / brake (Galaxy Force II).
    bool mouseLever = false, mouseAxes = false;
    for (auto& a : activeLayout.axes) {
      if (a.id[1] != '1') continue;
      const std::string name = a.id.substr(3);
      const char* source = nullptr;
      if (name == "axis.x") source = a.relative ? "ms:dx" : "ms:x";
      else if (name == "axis.y") source = a.relative ? "ms:dy" : "ms:y";
      else if (!mouseLever && !a.relative) { source = "ms:wheel"; mouseLever = true; }
      if (source) { out.emplace_back(source, a.id); mouseAxes = true; }
    }
    if (mouseAxes) {
      if (fire.count(0)) {
        std::vector<Fire> list = fire[0];
        std::stable_sort(list.begin(), list.end());
        const char* const kMouseFire[] = {"ms:left", "ms:right", "ms:middle"};
        for (size_t i = 0; i < list.size() && i < 3; ++i) out.emplace_back(kMouseFire[i], list[i].id);
      }
      for (auto& b : activeLayout.buttons) {
        if (mouseLever || b.id[1] != '1') continue;
        if (b.label == "Accelerate" || b.label == "Accelerator" || b.label == "Accel") out.emplace_back("ms:wheel.up", b.id);
        else if (b.label == "Brake") out.emplace_back("ms:wheel.down", b.id);
      }
    }
    // The TAITO Paddle & Trackball (pd:, frontend/src/paddle.cpp; the user's choice on the Mac, 2026-12-18): the
    // paddle and the trackball turn player 1's dial / trackball; the two purple buttons are button 1, pink the
    // coin, light blue the start, white the Quick Menu (2026-12-18, on the Legion Tab: the controller alone
    // plays, the menus included - InputRouter: the paddle moves the selection, right purple confirms, left
    // purple goes back).
    out.emplace_back("pd:b26", "hk.menu");
    for (auto& a : activeLayout.axes) {
      if (a.id[1] != '1' || !a.relative) continue;
      if (a.id == "p1.axis.x") { out.emplace_back("pd:paddle", a.id); out.emplace_back("pd:ball.x", a.id); }
      else if (a.id == "p1.axis.y") out.emplace_back("pd:ball.y", a.id);
    }
    if (fire.count(0)) {
      std::vector<Fire> list = fire[0];
      std::stable_sort(list.begin(), list.end());
      if (!list.empty()) { out.emplace_back("pd:b29", list[0].id); out.emplace_back("pd:b30", list[0].id); }
    }
    for (auto& b : activeLayout.buttons) {
      if (b.id == "p1.coin") out.emplace_back("pd:b23", b.id);
      else if (b.id == "p1.start") out.emplace_back("pd:b24", b.id);
    }
    for (auto& [slot, list] : fire) {
      std::stable_sort(list.begin(), list.end());
      const std::string pre = "gc" + std::to_string(slot) + ":";
      if (stick) {
        static const char* const elements[] = {"face.west", "face.north", "rightShoulder",
                                               "face.south", "face.east", "rightTrigger"};
        for (size_t i = 0; i < list.size() && i < 6; ++i) out.emplace_back(pre + elements[i], list[i].id);
        if (list.size() <= 3)
          for (size_t i = 0; i < list.size(); ++i) out.emplace_back(pre + elements[i + 3], list[i].turbo);
        continue;
      }
      size_t elements = slot == 0 ? kFaces : 6;
      for (size_t i = 0; i < list.size() && i < elements; ++i) out.emplace_back(pre + kFireElements[i], list[i].id);
      for (size_t i = list.size(), t = 0; i < kFaces && t < list.size(); ++i, ++t)
        out.emplace_back(pre + kFireElements[i], list[t].turbo);
    }
    for (auto& a : activeLayout.axes) {
      if (actionGroup(a.id) == RNF_GROUP_SYSTEM) continue;
      std::string name = a.id.substr(3), element;
      if (name == "axis.x") element = "lstick.x";
      else if (name == "axis.y") element = "lstick.-y";
      else if (name == "axis.rx") element = "rstick.x";
      else if (name == "axis.ry") element = "rstick.-y";
      if (!element.empty()) out.emplace_back("gc" + std::to_string(a.id[1] - '1') + ":" + element, a.id);
    }
    return out;
  }
  for (size_t i = 0; i < kKeyboardCount + kControllerCount; ++i) {
    Pair p = defaultAt(scheme, i);
    out.emplace_back(p.input, p.action);
  }
  return out;
}

template <size_t N>
Pairs toPairs(const Pair (&a)[N]) {
  Pairs out;
  for (auto& p : a) out.emplace_back(p.input, p.action);
  return out;
}

std::string slotPrefix(int slot) { return "gc" + std::to_string(slot) + ":"; }

Pairs legacyFaceDefaults(int slot) {
  std::string g = slotPrefix(slot);
  std::string p = slot == 0 ? "p1" : "p2";
  return {{g + "buttonB", p + ".a"}, {g + "buttonA", p + ".b"}, {g + "buttonY", p + ".turbo_a"}, {g + "buttonX", p + ".turbo_b"}};
}

bool isLegacyFace(const std::string& input, int slot) {
  std::string prefix = slotPrefix(slot);
  if (!hasPrefix(input, prefix)) return false;
  std::string rest = input.substr(prefix.size());
  for (const char* n : kLegacyFaceNames) if (rest == n) return true;
  return false;
}

// Swift Int(String): optional sign, then decimal digits only.
bool parseInt(const std::string& s, long long& out) {
  if (s.empty()) return false;
  size_t i = 0;
  bool neg = false;
  if (s[0] == '+' || s[0] == '-') { neg = s[0] == '-'; i = 1; }
  if (i >= s.size()) return false;
  long long v = 0;
  for (; i < s.size(); ++i) {
    if (s[i] < '0' || s[i] > '9') return false;
    if (v > (INT64_MAX - 9) / 10) return false;
    v = v * 10 + (s[i] - '0');
  }
  out = neg ? -v : v;
  return true;
}

// Swift split(separator:): empty pieces dropped.
std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == sep) { if (!cur.empty()) out.push_back(cur); cur.clear(); }
    else cur += c;
  }
  if (!cur.empty()) out.push_back(cur);
  return out;
}

void emit(const Pairs& u, const Pairs& b, rnf_list** unbind, rnf_list** bind) {
  if (unbind) *unbind = makeList(u);
  if (bind) *bind = makeList(b);
}

// ------------------------------------------------------------------ display names
struct KeyName {
  int code;
  const char* name;
  bool localized;
};
// macOS virtual key codes.
const KeyName kMacKeys[] = {
    {0, "A", false}, {1, "S", false}, {2, "D", false}, {3, "F", false}, {4, "H", false}, {5, "G", false},
    {6, "Z", false}, {7, "X", false}, {8, "C", false}, {9, "V", false}, {11, "B", false}, {12, "Q", false},
    {13, "W", false}, {14, "E", false}, {15, "R", false}, {16, "Y", false}, {17, "T", false}, {18, "1", false},
    {19, "2", false}, {20, "3", false}, {21, "4", false}, {22, "6", false}, {23, "5", false}, {24, "=", false},
    {25, "9", false}, {26, "7", false}, {27, "-", false}, {28, "8", false}, {29, "0", false}, {30, "]", false},
    {31, "O", false}, {32, "U", false}, {33, "[", false}, {34, "I", false}, {35, "P", false}, {36, "Return", false},
    {37, "L", false}, {38, "J", false}, {39, "'", false}, {40, "K", false}, {41, ";", false}, {42, "\\", false},
    {43, ",", false}, {44, "/", false}, {45, "N", false}, {46, "M", false}, {47, ".", false}, {48, "Tab", false},
    {49, "Space", false}, {50, "`", false}, {51, "Delete", false}, {53, "Esc", false},
    {54, RNF_L("Right ⌘"), true}, {55, "⌘", false}, {56, RNF_L("Left Shift"), true}, {57, "Caps", false},
    {58, RNF_L("Left Option"), true}, {59, RNF_L("Left Control"), true}, {60, RNF_L("Right Shift"), true},
    {61, RNF_L("Right Option"), true}, {62, RNF_L("Right Control"), true}, {63, "fn", false},
    {65, RNF_L("Keypad ."), true}, {67, RNF_L("Keypad *"), true}, {69, RNF_L("Keypad +"), true}, {71, "Clear", false},
    {75, RNF_L("Keypad /"), true}, {76, "Enter", false}, {78, RNF_L("Keypad -"), true}, {81, RNF_L("Keypad ="), true},
    {82, RNF_L("Keypad 0"), true}, {83, RNF_L("Keypad 1"), true}, {84, RNF_L("Keypad 2"), true},
    {85, RNF_L("Keypad 3"), true}, {86, RNF_L("Keypad 4"), true}, {87, RNF_L("Keypad 5"), true},
    {88, RNF_L("Keypad 6"), true}, {89, RNF_L("Keypad 7"), true}, {91, RNF_L("Keypad 8"), true},
    {92, RNF_L("Keypad 9"), true}, {96, "F5", false}, {97, "F6", false}, {98, "F7", false}, {99, "F3", false},
    {100, "F8", false}, {101, "F9", false}, {103, "F11", false}, {109, "F10", false}, {111, "F12", false},
    {115, "Home", false}, {116, "PageUp", false}, {117, "⌦", false}, {118, "F4", false}, {119, "End", false},
    {120, "F2", false}, {121, "PageDown", false}, {122, "F1", false}, {123, "←", false}, {124, "→", false},
    {125, "↓", false}, {126, "↑", false}, {102, RNF_L("Eisu"), true}, {104, RNF_L("Kana"), true},
};
// SDL3 scancodes (frontends may prefer SDL_GetScancodeName for keys missing here).
const KeyName kSDLKeys[] = {
    {4, "A", false}, {5, "B", false}, {6, "C", false}, {7, "D", false}, {8, "E", false}, {9, "F", false},
    {10, "G", false}, {11, "H", false}, {12, "I", false}, {13, "J", false}, {14, "K", false}, {15, "L", false},
    {16, "M", false}, {17, "N", false}, {18, "O", false}, {19, "P", false}, {20, "Q", false}, {21, "R", false},
    {22, "S", false}, {23, "T", false}, {24, "U", false}, {25, "V", false}, {26, "W", false}, {27, "X", false},
    {28, "Y", false}, {29, "Z", false}, {30, "1", false}, {31, "2", false}, {32, "3", false}, {33, "4", false},
    {34, "5", false}, {35, "6", false}, {36, "7", false}, {37, "8", false}, {38, "9", false}, {39, "0", false},
    {40, "Return", false}, {41, "Esc", false}, {42, "Backspace", false}, {43, "Tab", false}, {44, "Space", false},
    {45, "-", false}, {46, "=", false}, {47, "[", false}, {48, "]", false}, {49, "\\", false}, {51, ";", false},
    {52, "'", false}, {53, "`", false}, {54, ",", false}, {55, ".", false}, {56, "/", false}, {57, "Caps", false},
    {58, "F1", false}, {59, "F2", false}, {60, "F3", false}, {61, "F4", false}, {62, "F5", false}, {63, "F6", false},
    {64, "F7", false}, {65, "F8", false}, {66, "F9", false}, {67, "F10", false}, {68, "F11", false}, {69, "F12", false},
    {73, "Insert", false}, {74, "Home", false}, {75, "PageUp", false}, {76, "Delete", false}, {77, "End", false},
    {78, "PageDown", false}, {79, "→", false}, {80, "←", false}, {81, "↓", false}, {82, "↑", false},
    {84, RNF_L("Keypad /"), true}, {85, RNF_L("Keypad *"), true}, {86, RNF_L("Keypad -"), true},
    {87, RNF_L("Keypad +"), true}, {88, "Enter", false}, {89, RNF_L("Keypad 1"), true}, {90, RNF_L("Keypad 2"), true},
    {91, RNF_L("Keypad 3"), true}, {92, RNF_L("Keypad 4"), true}, {93, RNF_L("Keypad 5"), true},
    {94, RNF_L("Keypad 6"), true}, {95, RNF_L("Keypad 7"), true}, {96, RNF_L("Keypad 8"), true},
    {97, RNF_L("Keypad 9"), true}, {98, RNF_L("Keypad 0"), true}, {99, RNF_L("Keypad ."), true},
    {103, RNF_L("Keypad ="), true}, {224, RNF_L("Left Control"), true}, {225, RNF_L("Left Shift"), true},
    {226, RNF_L("Left Alt"), true}, {227, RNF_L("Left Super"), true}, {228, RNF_L("Right Control"), true},
    {229, RNF_L("Right Shift"), true}, {230, RNF_L("Right Alt"), true}, {231, RNF_L("Right Super"), true},
};

const KeyName* findKey(rnf_keyboard_scheme scheme, long long code) {
  if (scheme == RNF_KEYBOARD_SDL) {
    for (auto& k : kSDLKeys) if (k.code == code) return &k;
  } else {
    for (auto& k : kMacKeys) if (k.code == code) return &k;
  }
  return nullptr;
}

struct NameDef {
  const char* element;
  const char* text;
  bool localized;
};
const NameDef kPrettyElements[] = {
    {"face.south", RNF_L("Bottom Button"), true}, {"face.east", RNF_L("Right Button"), true},
    {"face.west", RNF_L("Left Button"), true}, {"face.north", RNF_L("Top Button"), true},
    {"buttonA", RNF_L("A (legacy)"), true}, {"buttonB", RNF_L("B (legacy)"), true},
    {"buttonX", RNF_L("X (legacy)"), true}, {"buttonY", RNF_L("Y (legacy)"), true},
    {"dpad.up", RNF_L("D-pad ↑"), true}, {"dpad.down", RNF_L("D-pad ↓"), true},
    {"dpad.left", RNF_L("D-pad ←"), true}, {"dpad.right", RNF_L("D-pad →"), true},
    {"lstick.up", RNF_L("L Stick ↑"), true}, {"lstick.down", RNF_L("L Stick ↓"), true},
    {"lstick.left", RNF_L("L Stick ←"), true}, {"lstick.right", RNF_L("L Stick →"), true},
    {"rstick.up", RNF_L("R Stick ↑"), true}, {"rstick.down", RNF_L("R Stick ↓"), true},
    {"rstick.left", RNF_L("R Stick ←"), true}, {"rstick.right", RNF_L("R Stick →"), true},
    {"leftShoulder", "L(L1/LB)", false}, {"rightShoulder", "R(R1/RB)", false},
    {"leftTrigger", "ZL(L2/LT)", false}, {"rightTrigger", "ZR(R2/RT)", false},
    {"menu", "+(Menu)", false}, {"options", "−(Options)", false}, {"home", "Home", false},
    {"leftThumb", "L3", false}, {"rightThumb", "R3", false},
};

// Combo ids "<a>+<b>" (two inputs held together, e.g. "gc0:leftShoulder+gc0:rightShoulder").
bool splitCombo(const std::string& id, std::string& a, std::string& b) {
  size_t plus = id.find('+', 1);
  // "kb:..+" never: keyboard codes are numbers; element names have no '+'.
  if (plus == std::string::npos || plus + 1 >= id.size()) return false;
  a = id.substr(0, plus);
  b = id.substr(plus + 1);
  return a.find(':') != std::string::npos && b.find(':') != std::string::npos;
}

std::string displayName(rnf_keyboard_scheme scheme, const std::string& id);

// "Pad 1 L(L1/LB) + R(R1/RB)": the second part without the pad / key prefix when it is the same.
std::string comboDisplayName(rnf_keyboard_scheme scheme, const std::string& a, const std::string& b) {
  std::string na = displayName(scheme, a), nb = displayName(scheme, b);
  size_t ca = a.find(':'), cb = b.find(':');
  if (ca != std::string::npos && cb != std::string::npos && a.compare(0, ca, b, 0, cb) == 0 && hasPrefix(a, "gc")) {
    std::string pre = displayName(scheme, a.substr(0, ca + 1) + "\x01");
    size_t cut = pre.find("\x01");
    if (cut != std::string::npos && hasPrefix(nb, pre.substr(0, cut))) nb = nb.substr(cut);
  }
  return na + " + " + nb;
}

std::string displayName(rnf_keyboard_scheme scheme, const std::string& id) {
  {
    std::string a, b;
    if (splitCombo(id, a, b)) return comboDisplayName(scheme, a, b);
  }
  long long code = 0;
  if (hasPrefix(id, "kb:") && parseInt(id.substr(3), code) && code >= 0 && code <= 65535 && id[3] != '-') {
    const KeyName* k = findKey(scheme, code);
    std::string name = k ? (k->localized ? tr(k->name) : k->name) : "#" + std::to_string(code);
    return trf(RNF_L("Key %@"), {argS(name)});
  }
  if (hasPrefix(id, "ms:")) {
    static const struct { const char* id; const char* text; } kMouse[] = {
        {"ms:left", RNF_L("Mouse Left Button")},   {"ms:right", RNF_L("Mouse Right Button")},
        {"ms:middle", RNF_L("Mouse Middle Button")}, {"ms:x", RNF_L("Mouse Left / Right")},
        {"ms:y", RNF_L("Mouse Up / Down")},        {"ms:dx", RNF_L("Mouse Motion Left / Right")},
        {"ms:dy", RNF_L("Mouse Motion Up / Down")}, {"ms:wheel", RNF_L("Mouse Wheel")},
        {"ms:wheel.up", RNF_L("Mouse Wheel Up")},  {"ms:wheel.down", RNF_L("Mouse Wheel Down")},
    };
    for (auto& m : kMouse)
      if (id == m.id) return tr(m.text);
  }
  if (hasPrefix(id, "pd:")) {  // the TAITO Paddle & Trackball (frontend/src/paddle.cpp)
    static const struct { const char* id; const char* text; } kPaddle[] = {
        {"pd:paddle", RNF_L("Paddle")}, {"pd:ball.x", RNF_L("Trackball Left / Right")},
        {"pd:ball.y", RNF_L("Trackball Up / Down")}, {"pd:b29", RNF_L("Paddle Left Purple Button")},
        {"pd:b23", RNF_L("Paddle Pink Button")}, {"pd:b26", RNF_L("Paddle White Button")},
        {"pd:b24", RNF_L("Paddle Light Blue Button")}, {"pd:b30", RNF_L("Paddle Right Purple Button")},
    };
    for (auto& m : kPaddle)
      if (id == m.id) return tr(m.text);
    long long usage = 0;
    if (hasPrefix(id, "pd:b") && parseInt(id.substr(4), usage)) return trf(RNF_L("Paddle Button %@"), {argI(usage)});
  }
  size_t colon = id.find(':');
  if (hasPrefix(id, "gc") && colon != std::string::npos) {
    long long slot = 0;
    if (!parseInt(id.substr(2, colon - 2), slot)) slot = 0;
    std::string name = id.substr(colon + 1);
    std::string pretty = name;
    for (auto& n : kPrettyElements)
      if (name == n.element) { pretty = n.localized ? tr(n.text) : n.text; break; }
    return trf(RNF_L("Pad %lld %@"), {argI(slot + 1), argS(pretty)});
  }
  return id;
}

// ------------------------------------------------------------------ families + labels
rnf_controller_family familyFrom(const std::string& category, const std::string& vendor) {
  std::string s = lower(category + " " + vendor);
  auto has = [&](const char* w) { return s.find(w) != std::string::npos; };
  // The 8BitDo FlipPad has the Nintendo diamond (A right, B bottom, X top, Y left); iOS names it "8BitDo FlipPad"
  // with category "HID" (2026-11-19, the controller log), and reports its buttons by their printed letters.
  if (has("switch") || has("joy-con") || has("nintendo") || has("pro controller") || has("flippad"))
    return RNF_FAMILY_NINTENDO;
  if (has("dualsense") || has("dualshock") || has("playstation")) return RNF_FAMILY_PLAYSTATION;
  if (has("xbox")) return RNF_FAMILY_XBOX;
  if (has("steam deck")) return RNF_FAMILY_STEAM_DECK;
  return RNF_FAMILY_GENERIC;
}

const char* familyLabel(rnf_controller_family f, const std::string& e) {
  using F = rnf_controller_family;
  const F N = RNF_FAMILY_NINTENDO, X = RNF_FAMILY_XBOX, P = RNF_FAMILY_PLAYSTATION, D = RNF_FAMILY_STEAM_DECK;
  if (f == N) {
    if (e == "face.south") return "B";
    if (e == "face.east") return "A";
    if (e == "face.west") return "Y";
    if (e == "face.north") return "X";
  }
  if (f == P) {
    if (e == "face.south") return "✕";
    if (e == "face.east") return "○";
    if (e == "face.west") return "□";
    if (e == "face.north") return "△";
  }
  if (e == "face.south") return "A";
  if (e == "face.east") return "B";
  if (e == "face.west") return "X";
  if (e == "face.north") return "Y";
  if (f == N) {
    if (e == "leftShoulder") return "L";
    if (e == "rightShoulder") return "R";
    if (e == "leftTrigger") return "ZL";
    if (e == "rightTrigger") return "ZR";
    if (e == "menu") return "+";
    if (e == "options") return "−";
    if (e == "home") return "HOME";
  }
  if (f == X) {
    if (e == "leftShoulder") return "LB";
    if (e == "rightShoulder") return "RB";
    if (e == "leftTrigger") return "LT";
    if (e == "rightTrigger") return "RT";
    if (e == "menu") return "≡";
    if (e == "options") return "View";
    if (e == "home") return "Xbox";
  }
  if (f == P) {
    if (e == "menu") return "OPTIONS";
    if (e == "options") return "CREATE";
    if (e == "home") return "PS";
  }
  if (f == D) {
    if (e == "menu") return "≡";
    if (e == "options") return "⧉";
    if (e == "home") return "STEAM";
    if (e == "misc") return "…";
    if (e == "rightPaddle1") return "R4";
    if (e == "leftPaddle1") return "L4";
    if (e == "rightPaddle2") return "R5";
    if (e == "leftPaddle2") return "L5";
  }
  if (e == "leftShoulder") return "L1";
  if (e == "rightShoulder") return "R1";
  if (e == "leftTrigger") return "L2";
  if (e == "rightTrigger") return "R2";
  if (e == "menu") return "Menu";
  if (e == "options") return "Options";
  if (e == "home") return "Home";
  if (f == X) {
    if (e == "leftThumb") return "LS";
    if (e == "rightThumb") return "RS";
  }
  if (e == "leftThumb") return "L3";
  if (e == "rightThumb") return "R3";
  return "";
}

std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
  if (from.empty()) return s;
  size_t pos = 0;
  while ((pos = s.find(from, pos)) != std::string::npos) {
    s.replace(pos, from.size(), to);
    pos += to.size();
  }
  return s;
}

const char* labelFromSymbol(const char* name) {
  if (!name) return nullptr;
  std::string base = replaceAll(replaceAll(name, ".fill", ""), ".circle", "");
  if (base == "a") return "A";
  if (base == "b") return "B";
  if (base == "x") return "X";
  if (base == "y") return "Y";
  if (base == "xmark") return "✕";
  if (base == "circle") return "○";
  if (base == "square") return "□";
  if (base == "triangle") return "△";
  return nullptr;
}

// ------------------------------------------------------------------ assignments
std::vector<std::string> elementActions(const Pairs& b, const std::string& element, int slot) {
  std::string id = slotPrefix(slot) + element;
  std::set<std::string> bound;
  for (auto& p : b) if (p.first == id) bound.insert(p.second);
  std::vector<std::string> out;
  for (auto& a : actions()) if (bound.count(a.id)) out.push_back(a.id);
  return out;
}

std::string shortLabel(const std::string& action, int slot) {
  static const NameDef hk[] = {
      {"hk.rewind", RNF_L("Rewind"), true}, {"hk.fast_forward", RNF_L("Fast Fwd"), true},
      {"hk.pause", RNF_L("Pause"), true}, {"hk.slow", RNF_L("Slow"), true},
      {"hk.frame_advance", RNF_L("Advance"), true}, {"hk.step_back", RNF_L("Step Back"), true},
      {"hk.toggle_mode", RNF_L("Playback"), true}, {"hk.bookmark", RNF_L("Bookmark"), true},
      {"hk.undo_take", RNF_L("Undo"), true}, {"hk.save", RNF_L("Save"), true},
      {"hk.soft_reset", RNF_L("Reset"), true}, {"hk.power_cycle", RNF_L("Power"), true},
  };
  for (auto& h : hk) if (action == h.element) return tr(h.text);
  if (!activeLayout.isNes()) {
    for (auto& a : actions()) if (action == a.id) {
      std::string label = a.group == RNF_GROUP_HOTKEY ? tr(a.label) : layoutLabel(action);
      if (a.group != RNF_GROUP_HOTKEY && a.group != RNF_GROUP_SYSTEM && a.group != playerGroup(slot))
        label = trf(RNF_L("%lldP %@"), {argI(action[1] - '0'), argS(label)});
      return label;
    }
    return action;
  }
  auto parts = split(action, '.');
  if (parts.size() != 2) return action;
  static const NameDef game[] = {
      {"a", "A", false}, {"b", "B", false}, {"select", "SELECT", false}, {"start", "START", false},
      {"up", "↑", false}, {"down", "↓", false}, {"left", "←", false}, {"right", "→", false},
      {"turbo_a", RNF_L("Turbo A"), true}, {"turbo_b", RNF_L("Turbo B"), true},
  };
  std::string name = parts[1];
  for (auto& g : game) if (parts[1] == g.element) { name = g.localized ? tr(g.text) : g.text; break; }
  int player = parts[0] == "p2" ? 1 : 0;
  return player == slot ? name : std::to_string(player + 1) + "P " + name;
}

}  // namespace

namespace rnf { const rn::InputLayout& activeInputLayout() { return activeLayout; } }
namespace rnf { void setPaddleDeadzone(float dz); }  // paddle.cpp

// ------------------------------------------------------------------ config
struct rnf_input_config {
  Pairs bindings;
  std::map<std::string, std::pair<int, int>> buttonTurbo;
  int turboPeriod = 2, turboDuty = 1;
  std::string socd = "neutral";
  double analogThreshold = 0.5;
  std::map<std::string, double> settings;  // rn_input_set_setting
};

extern "C" {

rn_status rnf_input_set_layout_json(const char* json) {
  RNF_GUARD_BEGIN
  rn::InputLayout next = rn::InputLayout::nes();
  if (json && !rn::InputLayout::fromJson(json, next).ok()) return fail(RN_ERR_INVALID_ARG, "invalid input layout");
  // A dial's count axis is no action of its own: a paddle's counts reach it through its axis's binding
  // (InputPipeline, rnf_paddle_frame) - nothing to list, bind or show.
  next.axes.erase(std::remove_if(next.axes.begin(), next.axes.end(), [](const rn::InputLayout::Axis& a) { return rn::isCountAxis(a.id); }),
                  next.axes.end());
  std::vector<OwnedAction> owned;
  if (!next.isNes()) {
    for (auto& b : next.buttons) {
      const auto& label = b.label;
      owned.push_back({b.id, label, actionGroup(b.id)});
      owned.push_back({next.turboOf(b), label, actionGroup(b.id)});
    }
    for (auto& a : next.axes) owned.push_back({a.id, a.label, actionGroup(a.id)});
  }
  activeLayout = std::move(next);
  {
    float dial = 0;  // the paddle starts past the dials' dead zone (paddle.cpp)
    for (auto& a : activeLayout.axes)
      if (a.relative) dial = std::max(dial, a.deadzone);
    rnf::setPaddleDeadzone(dial);
  }
  layoutActions = std::move(owned);
  catalog.clear();
  for (auto& a : layoutActions) catalog.push_back({a.id.c_str(), a.label.c_str(), false, a.group});
  for (auto& a : kActions) if (a.group == RNF_GROUP_HOTKEY) catalog.push_back(a);
  return RN_OK;
  RNF_GUARD_END(RN_ERR_INTERNAL)
}
const char* rnf_input_layout_name(void) { return activeLayout.name.c_str(); }
char* rnf_input_bindings_filename(void) { return rnf_input_bindings_filename_for_kind(0); }
char* rnf_input_bindings_filename_for_kind(int stick) {
  if (activeLayout.isNes()) return dup("bindings.json");
  std::string safe;
  const char* hex = "0123456789ABCDEF";
  for (unsigned char c : activeLayout.name) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') safe += c;
    else { safe += '%'; safe += hex[c >> 4]; safe += hex[c & 15]; }
  }
  return dup("bindings-" + safe + (stick ? "@stick.json" : ".json"));
}
uint8_t rnf_input_record_directions(const rn_input_record* record) {
  if (!record) return 0;
  uint8_t out = 0;
  const char* ids[] = {"p1.up", "p1.down", "p1.left", "p1.right"};
  for (auto& b : activeLayout.buttons)
    for (int i = 0; i < 4; ++i)
      if (b.id == ids[i] && (record->bytes[b.byte] & (1u << b.bit))) out |= uint8_t(1u << (i + 4));
  return out;
}
int rnf_input_record_buttons_pressed(const rn_input_record* now, const rn_input_record* previous) {
  if (!now || !previous) return 0;
  for (auto& b : activeLayout.buttons)
    if ((now->bytes[b.byte] & ~previous->bytes[b.byte]) & (1u << b.bit)) return 1;
  return 0;
}
size_t rnf_input_button_count(void) { return activeLayout.buttons.size(); }
const char* rnf_input_button_id(size_t i) { return i < activeLayout.buttons.size() ? activeLayout.buttons[i].id.c_str() : nullptr; }
char* rnf_input_turbo_rate_label(double fps, int period) {
  rnf_arg rate{};
  rate.type = RNF_ARG_DOUBLE;
  rate.d = period > 0 ? fps / period : 0.0;
  return dup(trf(RNF_L("%.2f Hz"), {rate}));
}
size_t rnf_input_action_count(void) { return actions().size(); }
int rnf_input_action_get(size_t i, rnf_action_info* out) {
  if (i >= actions().size() || !out) return 0;
  out->id = actions()[i].id;
  out->group = actions()[i].group;
  return 1;
}
size_t rnf_input_assign_choices(int slot, const char** out, size_t cap) {
  std::vector<const char*> v{""};
  rnf_action_group own = slot == 1 ? RNF_GROUP_PLAYER2 : RNF_GROUP_PLAYER1;
  rnf_action_group other = slot == 1 ? RNF_GROUP_PLAYER1 : RNF_GROUP_PLAYER2;
  std::vector<rnf_action_group> groups{own, other, RNF_GROUP_HOTKEY};
  if (!activeLayout.isNes()) {
    groups = {playerGroup(slot)};
    for (int i = 0; i < 4; ++i) if (i != slot) groups.push_back(playerGroup(i));
    groups.push_back(RNF_GROUP_SYSTEM); groups.push_back(RNF_GROUP_HOTKEY);
  }
  for (rnf_action_group g : groups)
    for (auto& a : actions())
      if (a.group == g) v.push_back(a.id);
  for (size_t i = 0; out && i < v.size() && i < cap; ++i) out[i] = v[i];
  return v.size();
}
char* rnf_input_action_label(const char* id) {
  if (!id) return nullptr;
  for (auto& a : actions())
    if (std::strcmp(a.id, id) == 0) {
      if (!activeLayout.isNes() && a.group != RNF_GROUP_HOTKEY) return dup(layoutLabel(id));
      return dup(a.localized ? tr(a.label) : a.label);
    }
  return nullptr;
}
char* rnf_input_group_title(rnf_action_group g) {
  switch (g) {
    case RNF_GROUP_PLAYER1: return dup(tr(RNF_L("Player 1")));
    case RNF_GROUP_PLAYER2: return dup(tr(RNF_L("Player 2")));
    case RNF_GROUP_PLAYER3: return dup(tr(RNF_L("Player 3")));
    case RNF_GROUP_PLAYER4: return dup(tr(RNF_L("Player 4")));
    case RNF_GROUP_SYSTEM: return dup(tr(RNF_L("System")));
    case RNF_GROUP_HOTKEY: return dup(tr(RNF_L("Hotkeys")));
  }
  return dup("");
}

size_t rnf_input_default_binding_count(rnf_keyboard_scheme scheme) { return defaults(scheme).size(); }
int rnf_input_default_binding_get(rnf_keyboard_scheme scheme, size_t i, rnf_binding* out) {
  if (!activeLayout.isNes()) {
    static Pairs caches[2];
    Pairs& cache = caches[scheme == RNF_KEYBOARD_SDL ? 1 : 0];
    auto next = defaults(scheme);
    if (cache != next) cache = std::move(next);
    if (!out || i >= cache.size()) return 0;
    out->input = cache[i].first.c_str(); out->action = cache[i].second.c_str();
    return 1;
  }
  if (i >= kKeyboardCount + kControllerCount || !out) return 0;
  Pair p = defaultAt(scheme, i);
  out->input = p.input;
  out->action = p.action;
  return 1;
}

char* rnf_input_default_config_json(rnf_keyboard_scheme scheme) { return rnf_input_default_config_json_for_kind(scheme, 0); }
char* rnf_input_default_config_json_for_kind(rnf_keyboard_scheme scheme, int stick) {
  RNF_GUARD_BEGIN
  // Same object as the original JSONSerialization output (sorted keys).
  rn::Json root = rn::Json::object();
  root.set("analogThreshold", 0.5);
  rn::Json b = rn::Json::array();
  for (auto& p : defaults(scheme, stick != 0)) {
    rn::Json e = rn::Json::object();
    e.set("action", p.second);
    e.set("input", p.first);
    b.push(e);
  }
  root.set("bindings", b);
  root.set("socd", "neutral");
  rn::Json t = rn::Json::object();
  t.set("duty", 2);
  t.set("period", 4);
  root.set("turbo", t);
  root.set("version", 1);
  return dup(root.dump(0));
  RNF_GUARD_END(nullptr)
}

char* rnf_input_add_device_defaults(const char* config_json, rnf_keyboard_scheme scheme, int stick) {
  if (!config_json || activeLayout.isNes()) return nullptr;
  RNF_GUARD_BEGIN
  rn::Json root;
  if (!rn::Json::parse(config_json, root, nullptr) || !root.isObject()) return nullptr;
  rn::Json bindings = root["bindings"];
  auto game = [](const std::string& action) { return action.compare(0, 3, "hk.") != 0; };
  bool added = false;
  for (const char* prefix : {"kb:", "ms:", "pd:"}) {
    bool any = false;
    for (const rn::Json& e : bindings.items())
      any = any || (hasPrefix(e["input"].asString(), prefix) && game(e["action"].asString()));
    if (any) {
      // The paddle controller's hotkeys (white: the Quick Menu) come to a profile saved before them - on a
      // button the profile leaves free only (a button the user gave a game action keeps it).
      if (std::strcmp(prefix, "pd:") != 0) continue;
      for (auto& p : defaults(scheme, stick != 0)) {
        if (!hasPrefix(p.first, prefix) || game(p.second)) continue;
        bool used = false;
        for (const rn::Json& e : bindings.items()) used = used || e["input"].asString() == p.first;
        if (used) continue;
        rn::Json e = rn::Json::object();
        e.set("action", p.second);
        e.set("input", p.first);
        bindings.push(e);
        added = true;
      }
      continue;
    }
    for (auto& p : defaults(scheme, stick != 0)) {
      if (!hasPrefix(p.first, prefix) || !game(p.second)) continue;
      rn::Json e = rn::Json::object();
      e.set("action", p.second);
      e.set("input", p.first);
      bindings.push(e);
      added = true;
    }
  }
  if (!added) return nullptr;
  root.set("bindings", bindings);
  return dup(root.dump(0));
  RNF_GUARD_END(nullptr)
}

rnf_list* rnf_input_legacy_controller_hotkeys(void) { return makeList(toPairs(kLegacyControllerHotkeys)); }
rnf_list* rnf_input_controller_hotkeys(void) { return makeList(toPairs(kControllerHotkeys)); }
rnf_list* rnf_input_legacy_face_defaults(int slot) { return makeList(legacyFaceDefaults(slot)); }
int rnf_input_is_legacy_face(const char* input, int slot) { return input && isLegacyFace(input, slot); }

rn_status rnf_input_config_parse(const char* json, rnf_input_config** out) {
  if (out) *out = nullptr;
  if (!json || !out) return fail(RN_ERR_INVALID_ARG, "null argument");
  RNF_GUARD_BEGIN
  rn::Json root;
  std::string err;
  if (!rn::Json::parse(json, root, &err) || !root.isObject()) return fail(RN_ERR_CORRUPT, "bad input config: " + err);
  auto c = std::make_unique<rnf_input_config>();
  const rn::Json& b = root["bindings"];
  if (b.isArray()) {
    for (auto& e : b.items()) {
      if (!e.isObject()) continue;
      const rn::Json& i = e["input"];
      const rn::Json& a = e["action"];
      if (!i.isString() || !a.isString()) continue;
      c->bindings.emplace_back(i.asString(), a.asString());
    }
  }
  const rn::Json& t = root["turbo"];
  if (t.isObject()) {
    const rn::Json& p = t["period"];
    const rn::Json& d = t["duty"];
    if (p.isNumber() || p.isBool()) c->turboPeriod = p.isBool() ? int(p.asBool()) : int(p.asInt());
    if (d.isNumber() || d.isBool()) c->turboDuty = d.isBool() ? int(d.asBool()) : int(d.asInt());
  }
  for (auto& e : root["buttonTurbo"].items())
    if (e["button"].isString()) c->buttonTurbo[e["button"].asString()] = {int(e["period"].asInt()), int(e["duty"].asInt())};
  if (root["socd"].isString()) c->socd = root["socd"].asString();
  const rn::Json& at = root["analogThreshold"];
  if (at.isNumber()) c->analogThreshold = at.asDouble();
  else if (at.isBool()) c->analogThreshold = at.asBool() ? 1 : 0;
  if (root["settings"].isObject())
    for (auto& kv : root["settings"].members())
      if (kv.second.isNumber()) c->settings[kv.first] = kv.second.asDouble();
  *out = c.release();
  return RN_OK;
  RNF_GUARD_END(RN_ERR_INTERNAL)
}
void rnf_input_config_free(rnf_input_config* c) { delete c; }
size_t rnf_input_config_binding_count(const rnf_input_config* c) { return c ? c->bindings.size() : 0; }
int rnf_input_config_binding_get(const rnf_input_config* c, size_t i, rnf_binding* out) {
  if (!c || i >= c->bindings.size() || !out) return 0;
  out->input = c->bindings[i].first.c_str();
  out->action = c->bindings[i].second.c_str();
  return 1;
}
int rnf_input_config_turbo_period(const rnf_input_config* c) { return c ? c->turboPeriod : 2; }
int rnf_input_config_turbo_duty(const rnf_input_config* c) { return c ? c->turboDuty : 1; }
int rnf_input_config_button_turbo(const rnf_input_config* c, const char* id, int* period, int* duty) {
  if (!c || !id) return 0;
  auto it = c->buttonTurbo.find(id);
  if (period) *period = it == c->buttonTurbo.end() ? c->turboPeriod : it->second.first;
  if (duty) *duty = it == c->buttonTurbo.end() ? c->turboDuty : it->second.second;
  return it != c->buttonTurbo.end();
}
const char* rnf_input_config_socd(const rnf_input_config* c) { return c ? c->socd.c_str() : "neutral"; }
double rnf_input_config_analog_threshold(const rnf_input_config* c) { return c ? c->analogThreshold : 0.5; }
double rnf_input_config_setting(const rnf_input_config* c, const char* key, double fallback) {
  if (!c || !key) return fallback;
  auto it = c->settings.find(key);
  return it == c->settings.end() ? fallback : it->second;
}

void rnf_input_controller_layout_migration(const rnf_binding* bindings, size_t count, rnf_list** unbind,
                                           rnf_list** bind) {
  Pairs b = rnf::toPairs(bindings, count);
  auto has = [&](const Pair& p) {
    return std::any_of(b.begin(), b.end(), [&](auto& x) { return x.first == p.input && x.second == p.action; });
  };
  // Hotkeys on pad 1's buttons (combos such as the Quick Menu's L+R are not buttons).
  size_t hotkeyOnGC0 = size_t(std::count_if(b.begin(), b.end(), [](auto& x) {
    return hasPrefix(x.first, "gc0:") && hasPrefix(x.second, "hk.") && x.first.find('+') == std::string::npos;
  }));
  bool all = std::all_of(std::begin(kLegacyControllerHotkeys), std::end(kLegacyControllerHotkeys), has);
  constexpr size_t n = sizeof(kLegacyControllerHotkeys) / sizeof(kLegacyControllerHotkeys[0]);
  if (!all || hotkeyOnGC0 != n) return emit({}, {}, unbind, bind);
  emit(toPairs(kLegacyControllerHotkeys), toPairs(kControllerHotkeys), unbind, bind);
}

void rnf_input_trigger_swap_migration(const rnf_binding* bindings, size_t count, rnf_list** unbind, rnf_list** bind) {
  // Only when both triggers of pad 1 still do exactly what layout 3 assigned (nothing else on
  // them): customised triggers are left alone.
  Pairs b = rnf::toPairs(bindings, count);
  for (const Pair& old : kLayout3TriggerHotkeys) {
    size_t onInput = size_t(std::count_if(b.begin(), b.end(), [&](auto& x) { return x.first == old.input; }));
    bool has = std::any_of(b.begin(), b.end(), [&](auto& x) { return x.first == old.input && x.second == old.action; });
    if (!has || onInput != 1) return emit({}, {}, unbind, bind);
  }
  Pairs u = toPairs(kLayout3TriggerHotkeys), nb;
  for (const Pair& p : kControllerHotkeys)
    if (std::string(p.input) == "gc0:leftTrigger" || std::string(p.input) == "gc0:rightTrigger") nb.emplace_back(p.input, p.action);
  emit(u, nb, unbind, bind);
}

void rnf_input_face_layout_migration(const rnf_binding* bindings, size_t count, rnf_list** unbind, rnf_list** bind) {
  Pairs b = rnf::toPairs(bindings, count);
  Pairs u, nb;
  Pairs defs = defaults();
  for (int slot = 0; slot < 2; ++slot) {
    std::vector<std::string> legacy;
    for (auto& p : b) if (isLegacyFace(p.first, slot)) legacy.push_back(p.first + "→" + p.second);
    Pairs old = legacyFaceDefaults(slot);
    std::set<std::string> oldSet;
    for (auto& p : old) oldSet.insert(p.first + "→" + p.second);
    if (legacy.size() != old.size() || std::set<std::string>(legacy.begin(), legacy.end()) != oldSet) continue;
    u.insert(u.end(), old.begin(), old.end());
    std::string prefix = slotPrefix(slot) + "face.";
    for (auto& d : defs) if (hasPrefix(d.first, prefix)) nb.push_back(d);
  }
  emit(u, nb, unbind, bind);
}

void rnf_input_legacy_face_translation(const rnf_binding* bindings, size_t count, int slot, const char* const* names,
                                       const int* positions, size_t position_count, rnf_list** unbind,
                                       rnf_list** bind) {
  Pairs b = rnf::toPairs(bindings, count);
  std::string prefix = slotPrefix(slot);
  Pairs u, nb;
  for (auto& p : b) {
    if (!isLegacyFace(p.first, slot)) continue;
    std::string name = p.first.substr(prefix.size());
    const char* element = nullptr;
    for (size_t i = 0; names && positions && i < position_count; ++i)
      if (names[i] && name == names[i]) { element = rnf_face_position_element(rnf_face_position(positions[i])); break; }
    if (!element || !*element) continue;
    u.emplace_back(p.first, p.second);
    nb.emplace_back(prefix + element, p.second);
  }
  emit(u, nb, unbind, bind);
}

void rnf_input_controller_reset_plan(const rnf_binding* bindings, size_t count, int slot, rnf_list** unbind,
                                     rnf_list** bind) {
  Pairs b = rnf::toPairs(bindings, count);
  std::string prefix = slotPrefix(slot);
  Pairs u, nb;
  for (auto& p : b) if (hasPrefix(p.first, prefix)) u.push_back(p);
  for (auto& d : defaults()) if (hasPrefix(d.first, prefix)) nb.push_back(d);
  emit(u, nb, unbind, bind);
}

int rnf_input_apply_plan(rn_input* in, const rnf_list* unbind, const rnf_list* bind) {
  if (!in) return 0;
  size_t nu = rnf_list_count(unbind), nb = rnf_list_count(bind);
  for (size_t i = 0; i < nu; ++i) (void)rn_input_unbind(in, rnf_list_a(unbind, i), rnf_list_b(unbind, i));
  for (size_t i = 0; i < nb; ++i) (void)rn_input_bind(in, rnf_list_a(bind, i), rnf_list_b(bind, i));
  return nu > 0 || nb > 0;
}

void rnf_input_menu_migration(const rnf_binding* bindings, size_t count, rnf_keyboard_scheme scheme, rnf_list** unbind,
                              rnf_list** bind) {
  Pairs b = rnf::toPairs(bindings, count);
  Pairs u, nb;
  bool hasMenu = false, padCombo = false, escBound = false;
  const std::string esc = scheme == RNF_KEYBOARD_SDL ? "kb:41" : "kb:53";
  for (auto& p : b) {
    if (p.second == "hk.menu") {
      hasMenu = true;
      if (hasPrefix(p.first, "gc0:")) padCombo = true;
    }
    if (p.first == esc) escBound = true;
  }
  if (!padCombo) nb.emplace_back("gc0:leftShoulder+gc0:rightShoulder", "hk.menu");
  if (!hasMenu && !escBound) nb.emplace_back(esc, "hk.menu");
  emit(u, nb, unbind, bind);
}

int rnf_input_element_ignored(const char* element) {
  if (!element) return 0;
  std::string e = element;
  size_t colon = e.find(':');
  if (colon != std::string::npos) e = e.substr(colon + 1);
  return e == "home" ? 1 : 0;
}

void rnf_input_home_migration(const rnf_binding* bindings, size_t count, rnf_list** unbind, rnf_list** bind) {
  Pairs b = rnf::toPairs(bindings, count);
  Pairs u, nb;
  for (auto& p : b) {
    std::string x, y;
    bool drop = splitCombo(p.first, x, y) ? rnf_input_element_ignored(x.c_str()) || rnf_input_element_ignored(y.c_str())
                                          : hasPrefix(p.first, "gc") && rnf_input_element_ignored(p.first.c_str());
    if (drop) u.push_back(p);
  }
  emit(u, nb, unbind, bind);
}

void rnf_input_undo_migration(const rnf_binding* bindings, size_t count, rnf_list** unbind, rnf_list** bind) {
  Pairs b = rnf::toPairs(bindings, count);
  Pairs u, nb;
  bool l3Bound = false, undoOnPad = false;
  for (auto& p : b) {
    std::string x, y;
    if (p.first == "gc0:leftThumb" || (splitCombo(p.first, x, y) && (x == "gc0:leftThumb" || y == "gc0:leftThumb")))
      l3Bound = true;
    if (p.second == "hk.undo_take" && hasPrefix(p.first, "gc0:")) undoOnPad = true;
  }
  if (!l3Bound && !undoOnPad) nb.emplace_back("gc0:leftThumb", "hk.undo_take");
  emit(u, nb, unbind, bind);
}

void rnf_input_undo_chord_migration(const rnf_binding* bindings, size_t count, rnf_list** unbind, rnf_list** bind) {
  Pairs b = rnf::toPairs(bindings, count);
  Pairs u, nb;
  const Pair old{"gc0:leftThumb", "hk.undo_take"};
  bool had = false, r3Combo = false;
  for (auto& p : b) {
    std::string x, y;
    if (p.first == old.input && p.second == old.action) had = true;
    if (splitCombo(p.first, x, y) && (x == "gc0:rightThumb" || y == "gc0:rightThumb")) r3Combo = true;
  }
  if (had) {
    u.emplace_back(old.input, old.action);
    if (!r3Combo) nb.emplace_back("gc0:leftThumb+gc0:rightThumb", "hk.undo_take");
  }
  emit(u, nb, unbind, bind);
}

void rnf_input_shoulder_step_migration(const rnf_binding* bindings, size_t count, rnf_list** unbind, rnf_list** bind) {
  Pairs b = rnf::toPairs(bindings, count);
  Pairs u, nb;
  for (const Pair& old : kLayout7ShoulderHotkeys)
    if (std::any_of(b.begin(), b.end(), [&](auto& x) { return x.first == old.input && x.second == old.action; }))
      u.emplace_back(old.input, old.action);
  emit(u, nb, unbind, bind);
}

char* rnf_input_combo_id(const char* a, const char* b) {
  if (!a || !b || !*a || !*b) return nullptr;
  return dup(std::string(a) + "+" + b);
}

int rnf_input_combo_split(const char* id, char** a, char** b) {
  if (a) *a = nullptr;
  if (b) *b = nullptr;
  if (!id) return 0;
  RNF_GUARD_BEGIN
  std::string x, y;
  if (!splitCombo(id, x, y)) return 0;
  if (a) *a = dup(x);
  if (b) *b = dup(y);
  return 1;
  RNF_GUARD_END(0)
}

rnf_list* rnf_input_paused_step_directions(const rnf_binding* bindings, size_t count) {
  Pairs b = rnf::toPairs(bindings, count);
  auto* l = new rnf_list;
  auto set = [&](const std::string& input, int dir) {
    for (auto& it : l->items) if (it.a == input) { it.value = dir; return; }
    l->items.push_back({input, "", dir});
  };
  for (auto& p : b) {
    if (!hasPrefix(p.first, "gc") || p.first.find("stick") != std::string::npos) continue;
    if (!activeLayout.isNes() && std::none_of(activeLayout.buttons.begin(), activeLayout.buttons.end(), [&](const auto& button) { return button.id == p.second; })) continue;
    if (p.second == "p1.left" || (activeLayout.isNes() && p.second == "p2.left")) set(p.first, -1);
    if (p.second == "p1.right" || (activeLayout.isNes() && p.second == "p2.right")) set(p.first, 1);
  }
  return l;
}

char* rnf_input_display_name(rnf_keyboard_scheme scheme, const char* physical_id, const char* face_label) {
  if (!physical_id) return dup("");
  RNF_GUARD_BEGIN
  std::string id = physical_id;
  std::string base = displayName(scheme, id);
  size_t colon = id.find(':');
  long long slot = 0;
  if (face_label && hasPrefix(id, "gc") && colon != std::string::npos && parseInt(id.substr(2, colon - 2), slot) &&
      hasPrefix(id.substr(colon + 1), "face."))
    base += "(" + std::string(face_label) + ")";
  return dup(base);
  RNF_GUARD_END(nullptr)
}

int rnf_input_controller_slot(const char* physical_id, int* slot) {
  if (!physical_id) return 0;
  std::string id = physical_id;
  size_t colon = id.find(':');
  long long s = 0;
  if (!hasPrefix(id, "gc") || colon == std::string::npos || !parseInt(id.substr(2, colon - 2), s)) return 0;
  if (slot) *slot = int(s);
  return 1;
}

// ------------------------------------------------------------------ controllers
const char* rnf_face_position_element(rnf_face_position p) {
  switch (p) {
    case RNF_FACE_SOUTH: return "face.south";
    case RNF_FACE_EAST: return "face.east";
    case RNF_FACE_WEST: return "face.west";
    case RNF_FACE_NORTH: return "face.north";
  }
  return "";
}
const char* rnf_face_position_name(rnf_face_position p) {
  switch (p) {
    case RNF_FACE_SOUTH: return "south";
    case RNF_FACE_EAST: return "east";
    case RNF_FACE_WEST: return "west";
    case RNF_FACE_NORTH: return "north";
  }
  return "";
}

rnf_controller_family rnf_controller_family_from(const char* category, const char* vendor) {
  return familyFrom(category ? category : "", vendor ? vendor : "");
}
char* rnf_controller_family_title(rnf_controller_family f) {
  switch (f) {
    case RNF_FAMILY_NINTENDO: return dup(tr(RNF_L("Nintendo (Pro Controller / Joy-Con)")));
    case RNF_FAMILY_XBOX: return dup("Xbox");
    case RNF_FAMILY_PLAYSTATION: return dup("PlayStation");
    case RNF_FAMILY_STEAM_DECK: return dup("Steam Deck");
    case RNF_FAMILY_GENERIC:
    case RNF_FAMILY_ARCADE_STICK:
    case RNF_FAMILY_DIAGRAM_STANDARD:
    case RNF_FAMILY_DIAGRAM_PLAYSTATION:
    case RNF_FAMILY_DIAGRAM_STEAM_DECK: break;  // geometry-only families have no device title
  }
  return dup(tr(RNF_L("Other")));
}
const char* rnf_controller_family_label(rnf_controller_family f, const char* element) {
  return element ? familyLabel(f, element) : "";
}
int rnf_controller_family_is_symmetric(rnf_controller_family f) { return f == RNF_FAMILY_PLAYSTATION; }

void rnf_gc_face_positions(const char* product_category, const char* vendor_name, const char* const symbols[4],
                           int out[4]) {
  if (!out) return;
  std::string cat = lower(product_category ? product_category : "");
  // A single Joy-Con held sideways (SDL_mfijoystick.m: A = south, B = west, X = east, Y = north).
  if (cat.find("joy-con") != std::string::npos && (hasSuffix(cat, "(l)") || hasSuffix(cat, "(r)"))) {
    out[0] = RNF_FACE_SOUTH; out[1] = RNF_FACE_WEST; out[2] = RNF_FACE_EAST; out[3] = RNF_FACE_NORTH;
    return;
  }
  rnf_gc_face_positions_for_family(familyFrom(product_category ? product_category : "", vendor_name ? vendor_name : ""),
                                   symbols, out);
}

int rnf_controller_kind_from_name(const char* name) {
  const std::string s = lower(name ? name : "");
  if (s.find("steam deck") != std::string::npos) return 0;
  for (const char* match : {"arcade", "fight stick", "fightstick", "fighting stick", "fighting commander",
       "hori rap", "real arcade", "qanba", "victrix", "panthera", "mayflash f", "8bitdo arcade",
       "astro city", "egret", "hitbox", "hit box", "snack box", "brook", "neogeo arcade"})
    if (s.find(match) != std::string::npos) return 1;
  return 0;
}

void rnf_gc_face_positions_for_family(rnf_controller_family family, const char* const symbols[4], int out[4]) {
  if (!out) return;
  auto set = [&](int a, int b, int x, int y) { out[0] = a; out[1] = b; out[2] = x; out[3] = y; };
  if (family == RNF_FAMILY_NINTENDO) {
    // The printed glyph fixes the position on a Nintendo layout (A east, B south, X north, Y west).
    int glyph[4];
    std::set<int> seen;
    int n = 0;
    for (int i = 0; i < 4; ++i) {
      const char* l = labelFromSymbol(symbols ? symbols[i] : nullptr);
      if (!l) continue;
      std::string s = l;
      int pos = s == "A" ? RNF_FACE_EAST : s == "B" ? RNF_FACE_SOUTH : s == "X" ? RNF_FACE_NORTH : s == "Y" ? RNF_FACE_WEST : -1;
      if (pos < 0) continue;
      glyph[i] = pos;
      seen.insert(pos);
      ++n;
    }
    if (n == 4 && seen.size() == 4) return set(glyph[0], glyph[1], glyph[2], glyph[3]);
    // No glyphs: assume named by label (A is the right (east) button, B the bottom one).
    return set(RNF_FACE_EAST, RNF_FACE_SOUTH, RNF_FACE_NORTH, RNF_FACE_WEST);
  }
  // Apple's documented diamond (GCExtendedGamepad.h): A bottom, B right, X left, Y top.
  set(RNF_FACE_SOUTH, RNF_FACE_EAST, RNF_FACE_WEST, RNF_FACE_NORTH);
}

const char* rnf_gc_label_from_symbol(const char* symbol) { return labelFromSymbol(symbol); }

const char* rnf_sdl_button_element(int b) {
  // SDL_GamepadButton (SDL3).
  static const char* const names[] = {
      "face.south", "face.east", "face.west", "face.north",   // SOUTH, EAST, WEST, NORTH
      "options", "home", "menu",                               // BACK, GUIDE, START
      "leftThumb", "rightThumb", "leftShoulder", "rightShoulder",
      "dpad.up", "dpad.down", "dpad.left", "dpad.right",
      "misc",                                                  // MISC1 (Share / capture / Deck "...")
      "rightPaddle1", "leftPaddle1", "rightPaddle2", "leftPaddle2",
      "touchpad",
  };
  if (b < 0 || b >= int(sizeof(names) / sizeof(names[0]))) return nullptr;
  return names[b];
}

const char* rnf_sdl_axis_element(int axis, int positive) {
  switch (axis) {  // SDL_GamepadAxis
    case 0: return positive ? "lstick.right" : "lstick.left";
    case 1: return positive ? "lstick.down" : "lstick.up";
    case 2: return positive ? "rstick.right" : "rstick.left";
    case 3: return positive ? "rstick.down" : "rstick.up";
    case 4: return positive ? "leftTrigger" : nullptr;
    case 5: return positive ? "rightTrigger" : nullptr;
  }
  return nullptr;
}

rnf_controller_family rnf_sdl_controller_family(int type, const char* name) {
  std::string n = lower(name ? name : "");
  if (n.find("steam deck") != std::string::npos) return RNF_FAMILY_STEAM_DECK;
  switch (type) {  // SDL_GamepadType
    case 2: case 3: return RNF_FAMILY_XBOX;                 // XBOX360, XBOXONE
    case 4: case 5: case 6: return RNF_FAMILY_PLAYSTATION;  // PS3, PS4, PS5
    case 7: case 8: case 9: case 10: return RNF_FAMILY_NINTENDO;  // SWITCH_PRO, JOYCON_L/R/PAIR
    default: break;
  }
  return familyFrom(name ? name : "", "");
}

const char* rnf_sdl_button_label_text(int label) {
  switch (label) {  // SDL_GamepadButtonLabel
    case 1: return "A";
    case 2: return "B";
    case 3: return "X";
    case 4: return "Y";
    case 5: return "✕";
    case 6: return "○";
    case 7: return "□";
    case 8: return "△";
  }
  return nullptr;
}

const char* rnf_xinput_button_element(uint32_t bit) {
  switch (bit) {
    case 0x0001: return "dpad.up";
    case 0x0002: return "dpad.down";
    case 0x0004: return "dpad.left";
    case 0x0008: return "dpad.right";
    case 0x0010: return "menu";
    case 0x0020: return "options";
    case 0x0040: return "leftThumb";
    case 0x0080: return "rightThumb";
    case 0x0100: return "leftShoulder";
    case 0x0200: return "rightShoulder";
    case 0x1000: return "face.south";
    case 0x2000: return "face.east";
    case 0x4000: return "face.west";
    case 0x8000: return "face.north";
  }
  return nullptr;
}

// ------------------------------------------------------------------ assignments
rnf_list* rnf_input_element_actions(const rnf_binding* bindings, size_t count, const char* element, int slot) {
  Pairs out;
  for (auto& a : elementActions(rnf::toPairs(bindings, count), element ? element : "", slot)) out.emplace_back(a, "");
  return makeList(out);
}

char* rnf_input_element_title(const char* element_c, rnf_controller_family f, const char* label_override) {
  RNF_GUARD_BEGIN
  std::string element = element_c ? element_c : "";
  std::string label = label_override ? label_override : familyLabel(f, element);
  auto parts = split(element, '.');
  if (parts.size() == 2) {
    const char* arrow = parts[1] == "up" ? "↑" : parts[1] == "down" ? "↓" : parts[1] == "left" ? "←"
                      : parts[1] == "right" ? "→" : nullptr;
    if (arrow) {
      std::string base = parts[0] == "dpad" ? tr(RNF_L("D-pad")) : parts[0] == "lstick" ? tr(RNF_L("Left Stick"))
                       : parts[0] == "rstick" ? tr(RNF_L("Right Stick")) : parts[0];
      return dup(base + " " + arrow);
    }
  }
  static const NameDef positional[] = {
      {"face.south", RNF_L("Bottom Button"), true}, {"face.east", RNF_L("Right Button"), true},
      {"face.west", RNF_L("Left Button"), true}, {"face.north", RNF_L("Top Button"), true},
      {"leftThumb", RNF_L("Left Stick Press"), true}, {"rightThumb", RNF_L("Right Stick Press"), true},
  };
  for (auto& p : positional) {
    if (element != p.element) continue;
    std::string pt = tr(p.text);
    // Face buttons: the position only (the frontends draw the position glyph, rnf_ui_face_glyph: the
    // printed letter differs per family and A / B swap places between them).
    if (rnf_ui_face_glyph(p.element, 0) != RNF_FACE_GLYPH_NONE) return dup(pt);
    return dup(label.empty() ? pt : trf(RNF_L("%@ (%@)"), {argS(pt), argS(label)}));
  }
  return dup(label.empty() ? element : label);
  RNF_GUARD_END(nullptr)
}

char* rnf_input_action_short_label(const char* action, int slot) {
  RNF_GUARD_BEGIN
  return dup(shortLabel(action ? action : "", slot));
  RNF_GUARD_END(nullptr)
}

char* rnf_input_element_badge(const rnf_binding* bindings, size_t count, const char* element, int slot) {
  RNF_GUARD_BEGIN
  Pairs b = rnf::toPairs(bindings, count);
  auto a = elementActions(b, element ? element : "", slot);
  if (a.empty()) {
    // A member of the Quick Menu chord with nothing of its own: the frame-step gesture (L held + R =
    // forward, R held + L = back; while paused L / R alone step): the first member back, the second forward.
    std::string id = slotPrefix(slot) + (element ? element : ""), x, y;
    for (auto& p : b)
      if (p.second == "hk.menu" && splitCombo(p.first, x, y) && (x == id || y == id))
        return dup(shortLabel(x == id ? "hk.step_back" : "hk.frame_advance", slot));
    return nullptr;
  }
  std::string out;
  for (size_t i = 0; i < a.size(); ++i) {
    if (i) out += tr(RNF_L(" · "));
    out += shortLabel(a[i], slot);
  }
  return dup(out);
  RNF_GUARD_END(nullptr)
}

rnf_group_summary rnf_input_group_summary(const rnf_binding* bindings, size_t count, const char* group_c, int slot,
                                          char** movement_text) {
  if (movement_text) *movement_text = nullptr;
  RNF_GUARD_BEGIN
  Pairs b = rnf::toPairs(bindings, count);
  std::string group = group_c ? group_c : "";
  const char* dirs[] = {"up", "down", "left", "right"};
  std::vector<std::vector<std::string>> per;
  bool allEmpty = true;
  for (auto d : dirs) {
    per.push_back(elementActions(b, group + "." + d, slot));
    if (!per.back().empty()) allEmpty = false;
  }
  if (allEmpty) return RNF_GROUP_NONE;
  for (int player = 0; player < (activeLayout.isNes() ? 2 : 4); ++player) {
    const std::string p = "p" + std::to_string(player + 1);
    bool ok = true;
    for (int i = 0; i < 4; ++i)
      if (per[size_t(i)] != std::vector<std::string>{std::string(p) + "." + dirs[i]}) { ok = false; break; }
    if (!ok) continue;
    if (movement_text)
      *movement_text = dup(player == slot ? std::string(tr(RNF_L("Move"))) : trf(RNF_L("%lldP Move"), {argI(player + 1)}));
    return RNF_GROUP_MOVEMENT;
  }
  return RNF_GROUP_CUSTOM;
  RNF_GUARD_END(RNF_GROUP_NONE)
}

}  // extern "C"
