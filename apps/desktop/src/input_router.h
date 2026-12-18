// Keyboard (SDL scancodes) + SDL3 gamepads -> rn_input, the engine's input pipeline (mapping,
// turbo, SOCD, hotkeys). Reports physical changes with the shared core's stable ids:
// "kb:<SDL scancode>" (RNF_KEYBOARD_SDL) and "gc<slot>:<element>" with POSITIONAL elements
// (rnf_sdl_button_element: NES A = east, NES B = south on every pad).
// Also: bindings persistence (bindings.json, the engine's JSON) + the core's layout migrations,
// paused D-pad frame stepping (routed away from the game, InputManager.swift on macOS), the live
// "pressed" set and connected pads for the settings diagram, and "press a key to assign".
// The Quick Menu (docs/design/UI_REDESIGN.md) is the action "hk.menu": pad 1's L+R combo through
// the shared chord detector (rnf_chord) and Esc. L or R alone act on their RELEASE (never in the
// way of the chord): their own bindings in play (pause / slow), previous / next page in menus, a
// frame step back / forward while paused (held >= 400 ms: repeated), a held marker move while a
// seek bar marker is edited. The right stick click (R3) and the Guide button open the menu too
// (reserved, never reach the game). While paused in play (the seek bar), the UI's cancel button
// tapped resumes, confirm tapped drops a marker, up tapped goes to the markers (taps: they still
// reach the game, so a held button survives frame steps); with a marker focused the pad is the
// seek bar's (onSeekInput) and nothing reaches the game.
// Frame-loop thread only (SDL events are polled there); rn_input itself is internally locked.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <SDL3/SDL.h>

#include <atomic>
#include <functional>
#include <map>
#include <thread>
#include <set>
#include <string>
#include <vector>

#include "replaynes/frontend.h"
#include "replaynes/replaynes.h"
#include "face_layout.h"
#include "stick_shape.h"
#include "ui_logic.h"

namespace rnl {

struct Settings;

enum class DeviceKind { pad, stick };
enum class KindOverride { automatic, pad, stick };

struct PadInfo {
  SDL_JoystickID id = 0;
  SDL_Gamepad* pad = nullptr;
  std::string name;
  std::string guid;
  DeviceKind detectedKind = DeviceKind::pad;
  rnf_controller_family family = RNF_FAMILY_GENERIC;
  std::map<std::string, std::string> labels;  // printed face labels by element ("face.east" -> "B")
  bool lt = false, rt = false;
  float lx = 0, ly = 0, rx = 0, ry = 0;
  // The machine's own controls (a Steam Deck's, a Steam Controller): player 1 while no other controller
  // is; waiting aside (standby) while one is (InputRouter::attach).
  bool builtIn = false;
  // Steam's number N of a Steam virtual gamepad ("Microsoft X-Box 360 pad N" on Linux, SDL's player
  // index), -1 otherwise. Steam decides who is which player there (the user reorders them in Steam):
  // its pads by number, without gaps (InputRouter::arrangeSteamPads).
  int steamSlot = -1;
  Uint64 steamHandle = 0;  // Steam's controller behind it now (SteamVirtualGamepadInfo), 0 when none
  std::string key;         // this controller's identity across a disconnect (serial, or guid + name)
  std::string model;       // its model (guid + name): its face layout (FaceLayouts)
  bool facesSwapped = false;  // the model reports its face buttons swapped (the user's check)
  bool faceUncertain = false;  // its layout is the user's to check (faceLayoutUncertain)
  double lastPress = -1e9;  // CLOCK_MONOTONIC s of its last button (the player indicator)
};

class InputRouter {
 public:
  static constexpr int kSlots = 4;

  InputRouter(std::string bindingsFile, Settings* settings);
  ~InputRouter();
  InputRouter(const InputRouter&) = delete;
  InputRouter& operator=(const InputRouter&) = delete;

  rn_input* input() const { return in_; }

  /// Saved bindings (or the defaults) + the core's layout migrations.
  void load();
  void setLayout(const char* json);
  bool usesDeviceKinds() const { return !nesLayout_; }
  static DeviceKind detectDeviceKind(SDL_JoystickType type, const std::string& name);
  DeviceKind deviceKind(int slot) const;
  KindOverride kindOverride(int slot) const;
  void setKindOverride(int slot, KindOverride kind);
  void setEditingSlot(int slot);
  DeviceKind editingKind() const;

  bool buttonTurbo(const std::string& action, int& period, int& duty) const;
  void setButtonTurbo(const std::string& action, int period, int duty);

  // Hooks.
  std::function<void()> onMenuButton;                    // hk.menu (L+R, Esc), R3 / F1
  std::function<void(int dir, bool down)> onPausedStep;  // D-pad left/right while paused
  std::function<void()> onPausedResume;                  // cancel tapped while paused in play: resume
  /// Y (face.north) while practicing (playing, paused or in its countdown): stop practice. Never game input then.
  std::function<void()> onPracticeStop;
  /// The paused seek bar's controller input (docs/design/UI_REDESIGN.md): taps on the bar (ok, up,
  /// y: press only), everything while a marker is focused / edited (press and release).
  enum class SeekInput { ok, cancel, up, down, left, right, x, y };
  std::function<void(SeekInput in, bool down)> onSeekInput;
  /// L / R alone while paused: a frame step (-1 / +1) at the release, repeated while held.
  std::function<void(int dir)> onPausedShoulder;
  /// Pad 1's gestures (docs/design/UI_REDESIGN.md): L held + R = +1, R held + L = -1 (at the press,
  /// repeat = true while held; EmulationController::followGesture decides), L or R held + START = 0
  /// (pause: the seek bar).
  std::function<void(int dir, bool repeat)> onPauseGesture;
  /// L held + START while practising: back to the first marker at once (R held + START still pauses).
  std::function<void()> onPracticeToA;
  /// L / R held while a marker is edited: the marker moves (-1 / +1) until released.
  std::function<void(int dir, bool down)> onMarkerHold;
  /// L / R in the UI (menus, library): -1 / +1 when pressed (alone: after the chord detector).
  std::function<void(int dir)> onUiShoulder;
  std::function<void(const std::string& name)> onDisconnect;
  std::function<void()> onPadsChanged;

  /// ui = a menu / the library has the input: nothing reaches the game (all game input released).
  void setUIMode(bool ui);
  /// Includes the delay between shoulder-step repeats, before another frame is requested.
  bool stepRepeatHeld() const;
  bool uiMode() const { return ui_; }
  /// Emulation paused state (paused D-pad stepping). Entering pause releases D-pad left/right held
  /// for the game, so a following frame advance does not record them.
  void setPausedStepMode(bool paused);
  /// The seek bar's focus while paused: 0 = the bar, 1 = a marker, 2 = a marker being edited.
  void setSeekFocus(int focus);
  /// Practicing (docs/design/VTR_UX.md): Y stops it (onPracticeStop); everything else is as in play.
  /// The practice countdown has no cancel tap of its own: NES buttons there are game input typed ahead.
  void setPracticing(bool on);
  bool practiceStopAvailable(int slot) const;

  /// One SDL event (keyboard / gamepad). evTime: the event's time on the CLOCK_MONOTONIC clock.
  /// keyboardForUI: ImGui wants the keyboard (text field or menu).
  void handleEvent(const SDL_Event& e, double evTime, bool keyboardForUI);
  /// Every frame after the events (the chord detector's 100 ms window). now: CLOCK_MONOTONIC s.
  void tick(double now);
  /// Every frame, before its events: the controllers connected now (SDL_GetGamepads), and for Steam's
  /// virtual pads their numbers and the controllers behind them - the players follow what is, not the
  /// connect / disconnect events (InputRouter::arrangeSteamPads).
  void syncPads();

  /// The mouse as game input ("ms:" ids, frontend input.cpp): the game binds it (a game with analog
  /// controls). While captured (the app: playing, not paused, window focused; SDL relative mode)
  /// its buttons, motion and wheel reach the game: "ms:x" / "ms:y" a stick position the motion
  /// moves, "ms:dx" / "ms:dy" the motion of each frame (dials, trackballs), "ms:wheel" a lever the
  /// wheel moves, "ms:wheel.up" / ".down" a press of a few frames per notch. Only with Mouse on
  /// (Settings > Controls > More; off by default). A pad or a game key pressed puts the mouse's stick and
  /// lever back in the middle (they add to the pad's: left where the mouse put them, they would keep
  /// the lever pushed); moving the mouse takes them again.
  bool mouseGame() const;
  void setMouseCaptured(bool on);
  /// The window went to the background: every controller's buttons and sticks are let go (the
  /// app passes it no controller events until it is back).
  void releaseControllers();
  bool mouseCaptured() const { return mouseCaptured_; }
  /// Before each sample of a frame's game input: that frame's motion and wheel presses (and the paddle's).
  void beginMouseFrame();

  /// The TAITO Paddle & Trackball (rnf_paddle, "pd:" ids; docs/plans/2026-12-18-paddle-trackball-all-platforms.md):
  /// its raw report read on a thread of its own through SDL's hidapi (Linux hidraw, Android USB host, macOS),
  /// or the OS mouse of its name where the HID cannot be read (Windows keeps a mouse's HID to itself: the paddle
  /// and the trackball, not its buttons). Never the "ms:" mouse. startPaddle after SDL_Init (the app).
  void startPaddle();
  bool paddleConnected() const { return paddleConnected_.load(); }
  double paddleSpeed() const { return paddleSpeed_; }
  double ballSpeed() const { return ballSpeed_; }
  void setPaddleSpeed(bool ball, double speed);
  /// Controls > Paddle & Trackball > Buttons: the device button does `action` alone (a button does one thing).
  void bindPaddleButton(const std::string& physical, const std::string& action);
  std::function<void()> onPaddleChanged;
  /// The paddle controller in the menus / the library (main thread): right purple (confirm) or left purple
  /// (back) pressed or released.
  std::function<void(bool confirm, bool down)> onPaddleNav;
  /// The steps the paddle turned while the UI has the controller (each frame; + = right / down).
  int paddleMenuSteps();
  /// The trackball's counts while the UI has the controller (each frame): the menus' pointer.
  void paddleBall(int& dx, int& dy);  // plugged in / out (the main thread)

  uint64_t pressSequence() const { return pressSeq_.load(); }
  /// Time of the latest physical change that reached the game (latency measurement).
  double lastEventTime() const { return lastEvent_.load(); }
  void noteInjectedEvent(double t) { lastEvent_.store(t); }

  // Settings diagram / bindings UI.
  const PadInfo& pad(int slot) const { return pads_[slot]; }
  /// A slot whose controller's face layout has not been checked (docs/design/FACE_CHECK.md), or -1.
  int faceCheckSlot() const;
  /// The check's answer: the model reports its face buttons swapped (south <-> east, west <-> north).
  void setFaceLayout(int slot, bool swapped);
  /// Settings > Controls > ABXY Buttons: the connected controllers (not Steam's virtual pads) are
  /// checked again. False: none to check.
  bool recheckFaceLayouts();
  int slotOfPad(SDL_JoystickID id) const { return slotOf(id); }
  /// Touch controls (docs/design/TOUCH_ANDROID.md): "touch:<name>" inputs bound to the game's actions as on
  /// the iPhone (TouchBindings), pressed by TouchControls. Off: no touch bindings.
  void setTouchEnabled(bool on);
  void setTouch(const std::string& id, bool down);
  /// The game's fire buttons (p1.b1 ... p1.b8 in the layout; the NES: 2), for the touch layout's discs.
  int fireButtons() const;
  /// The event with a face button where it is on its controller (the user's check, docs/design/FACE_CHECK.md);
  /// other events as they are. App::handleEvent applies it once, before anything reads the event.
  SDL_Event atFacePosition(const SDL_Event& e) const;
  /// Which player each controller is (docs/design/UI_REDESIGN.md, "Controllers and players"): a controller
  /// connected while player 1 is the machine's own controls (or nobody) becomes player 1, the built-in ones
  /// wait aside; it gives player 1 back to them when disconnected. Players 2 to 4 keep their controllers
  /// (no moving up when one leaves); a controller connected again gets its former player when free.
  bool standbyConnected() const { return standby_.pad != nullptr; }
  /// Bumped whenever a controller joins, leaves or changes player (the indicator shows for a while).
  int playersVersion() const { return playersVersion_; }
  double playersChanged() const { return playersChanged_; }
  int connectedCount() const;
  /// Player Order (Settings > Controls; not under Steam Input, where Steam orders the players): the
  /// controller whose button is pressed next becomes the next player, 1 first, and its press does
  /// nothing else. Ends when every connected controller has a player, or by endPlayerOrder (Esc).
  void beginPlayerOrder();
  void endPlayerOrder();
  bool playerOrderActive() const { return orderNext_ >= 0; }
  int playerOrderNext() const { return orderNext_; }
  /// A gamepad button the Player Order takes (from beginPlayerOrder to that button's release).
  bool playerOrderOwns(const SDL_Event& e) const;
  /// Slot of the controller used last (-1: none yet); its family picks the UI's button prompts.
  int lastSlot() const { return lastSlot_; }
  const std::set<std::string>& pressed() const { return pressed_; }
  /// Bindings as (input, action) pairs (refreshed on every change).
  const std::vector<rnf_binding>& bindings() const { return bindingView_; }
  int turboPeriod() const { return turboPeriod_; }
  int turboDuty() const { return turboDuty_; }
  std::string socd() const { return socd_; }
  double analogThreshold() const { return analogThreshold_; }

  void bind(const std::string& physical, const std::string& action);
  void unbind(const std::string& physical, const std::string& action);
  /// Diagram: `physical` does exactly `action` from now on ("" = nothing).
  void setAssignment(const std::string& physical, const std::string& action);
  void resetController(int slot);
  void resetToDefaults();
  void setTurbo(int period, int duty);
  void setSOCD(const std::string& policy);
  void setAnalogThreshold(double t);

  /// "Add…": the next key / button / stick direction is handed to fn ("" = cancelled with Esc).
  /// keysOnly: only keys are taken (a controller's B cancels, other buttons are ignored).
  void beginCapture(std::function<void(const std::string& id)> fn, bool keysOnly = false);
  void cancelCapture();
  bool capturing() const { return bool(capture_); }

  /// Reserved for the menu (not assignable in the diagram).
  static bool isReserved(const std::string& element) { return element == "rightThumb"; }

  /// Pad thread: SDL_UpdateJoysticks at ~1 kHz (SDL_HINT_AUTO_UPDATE_JOYSTICKS = 0).
  void closeAll();

 private:
  void migrateUndoChord(rn_input* profile, const std::string& path);  // layout 8 -> 9 of a saved arcade profile
  void persist();
  rn_input* editingInput() const;
  std::string kindFile(DeviceKind kind) const;
  void rebuildRuntime();
  void loadKindOverrides();
  FaceLayouts faces_;
  std::set<std::string> faceRecheck_;
  bool touch_ = false;
  void bindTouch();  // models to check again although certain (recheckFaceLayouts)
  void persistKindOverrides();
  void configureRuntimeBindings();
  void refreshBindings(bool configureRuntime = true);
  void noteLastSlot(int slot);
  void setPressed(const std::string& id, bool down, double t, bool game);
  void padButton(int slot, int button, bool down, double t);
  void padAxis(int slot, int axis, float v, double t);
  void stickDirections(int slot, const char* stick, float x, float y, double t);
  bool routePausedStep(const std::string& id, bool down);
  bool routePausedTap(const std::string& id, bool down);
  bool routeSeek(const std::string& id, bool down);
  bool routePracticeStop(const std::string& id, bool down);
  void updateRepeat();
  bool isGameMember(const std::string& id) const;
  void pumpChord();
  void pumpUndoChord();
  void resetUndoChord();
  /// padButton after the Undo chord: R3 (the menu), capture, the Quick Menu chord, the game.
  void padButtonRoute(const std::string& id, bool down, double t);
  void routeButton(const std::string& id, bool down, double t);
  bool captureFrom(const std::string& id, bool keyboard);
  bool applyPlan(rnf_list* unbind, rnf_list* bind);
  int slotOf(SDL_JoystickID id) const;
  void attach(SDL_JoystickID id);
  void detach(SDL_JoystickID id);
  void describe(PadInfo& p);              // name, identity, kind and labels, as SDL tells them now
  void steamInfoChanged(SDL_JoystickID id);  // Steam moved another controller behind this virtual pad
  void arrangeSteamPads();                   // Steam's virtual pads -> players 1...n by their numbers

  void mouseEvent(const SDL_Event& e, double t);
  void setMouseAxes();
  bool mouseOn() const;
  void centerMouse();

  rn_input* in_ = nullptr;
  rn_input* profiles_[2] = {nullptr, nullptr};
  // The mouse (setMouseCaptured): stick position and lever -1..1, motion since the frame began
  // (pixels), wheel presses still to give (frames; + = up), the core's dead zones of its axes.
  bool mouseGame_ = false, mouseCaptured_ = false;
  float mouseX_ = 0, mouseY_ = 0, mouseLever_ = 0, mouseDx_ = 0, mouseDy_ = 0;
  int wheelPress_ = 0;
  float stickDeadzone_ = 0, dialDeadzone_ = 0;
  // Controller sticks driving an analog axis with hints ("gc0:lstick" ...): how their position is
  // shaped for the game (stick_shape.h). Rebuilt with the bindings.
  std::map<std::string, StickShape> stickShape_;
  // Diagnostics: a file "debug-input" next to the bindings (or <PREFIX>DEBUG_INPUT set) logs each pad
  // press / release, where it went and the game bindings of the controller slots (stderr).
  bool debugInput_ = false;

 public:
  bool debugInput() const { return debugInput_; }

 private:
  int editingSlot_ = -1;
  std::map<std::string, KindOverride> kindOverrides_;
  std::string file_;
  std::string baseFile_;
  std::string layoutJson_;
  bool nesLayout_ = true;
  std::map<std::string, std::pair<int, int>> buttonTurbo_;
  Settings* settings_;
  PadInfo pads_[kSlots];
  PadInfo standby_;                         // the built-in controls while another controller is player 1
  std::vector<PadInfo> overflow_;           // connected, no player (more than four; arrangeSteamPads)
  std::map<std::string, int> formerSlot_;   // PadInfo::key -> the player (slot 1..3) it last was
  int playersVersion_ = 0;
  double playersChanged_ = -1e9;
  void releaseSlot(int s);                  // a slot's held inputs and per-slot state let go
  void playersMoved();
  void playerOrderPress(SDL_JoystickID id);
  int orderNext_ = -1;                      // Player Order: the player the next press names (-1: off)
  std::set<SDL_JoystickID> orderNamed_;     // controllers given a player in this Player Order
  std::set<std::pair<SDL_JoystickID, int>> orderHeld_;  // buttons pressed in it: their releases are its too
  bool ui_ = false;
  // The paddle controller (startPaddle).
  void paddleThread();
  void paddleEvent(int usage, bool down, double t);
  bool paddleMouse(SDL_MouseID which);
  rnf_paddle* paddle_ = rnf_paddle_new();
  std::thread paddleThread_;
  std::atomic<bool> paddleRun_{false}, paddleConnected_{false}, paddleViaHid_{false};
  uint32_t paddleEvent_ = 0;                  // SDL user event: code = HID usage (0: plugged), data1 = down
  std::map<SDL_MouseID, bool> paddleMice_;    // the OS mice that are the controller (by name)
  std::set<int> paddleNav_;                   // purple buttons pressed as the menus' confirm / back
  double paddleSpeed_ = 1, ballSpeed_ = 1;
  int lastSlot_ = -1;
  bool pausedStepMode_ = false;
  std::map<std::string, int> stepDirs_;  // controller id -> -1 / +1
  std::set<std::string> routedSteps_;
  std::set<std::string> pressed_;        // every held key / button / stick direction
  std::map<std::string, bool> stickState_;
  std::atomic<uint64_t> pressSeq_{0};
  std::atomic<double> lastEvent_{0};
  std::function<void(const std::string&)> capture_;
  bool captureKeysOnly_ = false;
  rnf_chord* chord_ = nullptr;
  rnf_chord* undoChord_ = nullptr;      // hk.undo_take's combo (L3+R3)
  std::string undoCombo_;               // the combo id pressed (COMBO_DOWN), released at COMBO_UP
  std::set<std::string> undoAlone_;     // members passed on alone, released at their release
  std::set<std::string> menuIds_;         // single inputs bound to hk.menu (Esc)
  ConfirmTap confirmTap_;                 // confirm / cancel / up / Y pressed while paused: taps
  int seekFocus_ = 0;
  bool practicing_ = false;
  std::set<std::string> practiceStops_;   // Y pressed to stop practice: its release is swallowed too
  std::set<std::string> gameMembers_;     // chord members bound to game input (held, not tapped)
  std::set<std::string> forwardedMembers_;  // ... pressed for the game now
  std::map<std::string, int> holdMembers_;  // members moving an edited marker now -> -1 / +1
  std::set<std::string> swallowedStarts_;   // START pressed with L / R held (a pause): its release too
  // parsed config
  std::vector<std::pair<std::string, std::string>> bindingPairs_;
  std::vector<rnf_binding> bindingView_;
  int turboPeriod_ = 4, turboDuty_ = 2;
  std::string socd_ = "neutral";
  double analogThreshold_ = 0.5;
};

}  // namespace rnl
