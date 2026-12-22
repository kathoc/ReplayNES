// ReplayNES desktop frontend (Linux / Steam Deck, Windows): SDL3 window + gamepads + audio, the
// platform's presenter (Renderer, renderer.h: Vulkan on Linux, Direct3D 11 on Windows), the Dear
// ImGui UI (ui.h), display-locked frame loop on the engine C API and the shared frontend core
// (frontend/include/replaynes/frontend.h). main(): apps/linux/src/main_linux.cpp,
// apps/windows/src/main_windows.cpp.
//
// Frame loop (one iteration per emulated frame, docs/FRAME_PACING.md adapted to Vulkan / DXGI):
//   1. pictures confirmed on screen since the last frame (Renderer::takeCompleted: Vulkan
//      present_wait / DXGI frame latency waitable object + frame statistics) -> vblank timestamps
//   2. DisplayScheduler picks the vblank the next frame is aimed at (cadence: 60 Hz every
//      refresh, 90 Hz alternating 2/1, 120 Hz every 2nd); rnf_input_deadline gives the lead
//   3. sleep until target - lead, pump SDL events, sample input, emulate one frame
//      (EmulationController), push audio (DRC), build the UI, draw, submit, present (FIFO)
//   4. autosave, resume record, thumbnails, library results only in the slack before the next
//      sample
// Logical time is the frame index: host timing decides only when rn_step is called.
// Without present timing the loop runs on the host clock at the NES rate (no JIT sampling;
// reported), as with VRR on Windows (--vrr).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "replaynes/product.h"
#include <SDL3/SDL.h>

#include <algorithm>
#include <cfloat>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "app.h"

#include "app_model.h"
#include "audio_out.h"
#include "display_health.h"
#include "display_scheduler.h"
#include "emulation.h"
#include "host_clock.h"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "gamepad_db.h"
#include "input_router.h"
#include "library_thumbs.h"
#include "l10n.h"
#include "library.h"
#include "pad_nav.h"
#include "paths.h"
#include "perf_stats.h"
#include "platform/platform.h"
#include "renderer.h"
#include "replaynes/frontend.h"
#include "replaynes/replaynes.h"
#include "script.h"
#include "settings.h"
#include "thumbnails.h"
#include "touch_controls.h"
#include "touch/touch_visibility.h"
#include "ui.h"
#include "update_service.h"

namespace rnl {

namespace {

std::vector<std::string> preferredLanguages() {
  std::vector<std::string> out;
  int n = 0;
  if (SDL_Locale** locs = SDL_GetPreferredLocales(&n)) {
    for (int i = 0; i < n; ++i)
      if (locs[i] && locs[i]->language) out.push_back(locs[i]->language);
    SDL_free(locs);
  }
  return out;
}

// ---------------------------------------------------------------- the app
class App {
 public:
  explicit App(const PlatformHooks& platform) : platform_(platform) {}
  int run(const AppOptions& opt);

 private:
  void handleEvent(const SDL_Event& e, double now);
  void applyFullscreen(bool on);
  void applySettings();
  void applyPostProcess();
  void updateNavigation();

  const PlatformHooks& platform_;
  AppOptions opt_;
  Paths paths_;
  Settings settings_;
  SDL_Window* window_ = nullptr;
  std::unique_ptr<Renderer> renderer_;
  AudioOut audio_;
  bool audioOK_ = false;
  std::unique_ptr<InputRouter> input_;
  std::unique_ptr<EmulationController> emu_;
  std::unique_ptr<ThumbnailManager> thumbs_;
  std::unique_ptr<LibraryThumbs> libraryThumbs_;
  std::unique_ptr<LibraryModel> library_;
  std::unique_ptr<UI> ui_;
  std::unique_ptr<TouchControls> touch_;  // the on-screen controller (PlatformHooks::touchControls)
  std::unique_ptr<AppModel> app_;
  std::unique_ptr<UpdateService> updates_;
  bool restart_ = false;  // quit, then start the newest installed version (an update)
  PadNavFeed padNav_;
  // The trackball as the menus' mouse (paddlePointer): on since it moved, until the paddle, a controller or a
  // finger is used; the right purple button clicks meanwhile (paddleClick_: its press clicked, so its release).
  bool paddlePointer_ = false, paddleClick_ = false;
  void paddlePointer(int dx, int dy);
  void endPaddlePointer();
  DisplayScheduler sched_;
  rnf_input_deadline* deadline_ = nullptr;
  rnf_input_deadline* cpuWork_ = nullptr;  // CPU part of the work only (CRT build-ahead budget)
  double lastPictureSample_ = 0;
  bool running_ = true;
  bool fullscreen_ = false;
  bool focused_ = true;  // the window has the input focus (another window in front: false)
  bool overlay_ = false;  // the system's UI in front (PlatformHooks::systemOverlay, --script "overlay")
  bool overlayArmed_ = false;  // the window was in front once (before that it is the launch, not a menu)
  // Screensaver (docs/design/SCREENSAVER.md): the last input, the current demo's start.
  double lastInput_ = 0, screensaverDemoAt_ = 0;
  void updateScreensaver(double now);
  void updateOverlay(int scripted);
  bool handleFaceCheck(const SDL_Event& e);
  // The input's paused-in-play mode from the emulation's state, every frame (not only on a change).
  void syncPausedStepMode() { input_->setPausedStepMode(emu_->paused()); }
  int lastHeight_ = 0;
  float lastUIScale_ = 0;
  int lastWidth_ = 0;
  std::string pendingLanguage_;  // Settings -> System -> Language: applied between frames
  int scriptExit_ = 0;
  double pickedEvent_ = 0;
  std::vector<double> recentLatency_;
  size_t recentHead_ = 0;
  double crtFallbackUntil_ = 0;  // display watchdog FALLBACK: the plain picture until then
};

void App::applyFullscreen(bool on) {
  fullscreen_ = on;
  SDL_SetWindowFullscreen(window_, on);
}

void App::applySettings() {
  // The ROM / Projects folders chosen in Settings (a rescan when they change; Share's ROMs go there).
  const std::string romsBefore = library_->romDir();
  library_->setFolders(settings_.romFolder, settings_.projectsFolder);
  if (library_->romDir() != romsBefore) setImportFolder(library_->romDir());
  setScreenOrientation(settings_.orientation);  // Android: MainActivity keeps it (a repeat changes nothing)
  emu_->pauseAfterRewind = settings_.pauseAfterRewind;
  emu_->autosaveInterval = settings_.autosaveInterval;
  emu_->setFlashLevel(rn_flash_level(settings_.flash));
  emu_->setVtrEffect(settings_.vtrEffect);
  // One countdown setting for both (3 / 1 / none): the length, and whether there is one at all.
  rnf_countdown_set_seconds(std::max(1, settings_.countdownSeconds));
  emu_->setPracticeCountdown(settings_.countdownSeconds > 0);
  emu_->setResumeCountdown(settings_.countdownSeconds > 0);
  audio_.setVolume(settings_.volume);
  applyPostProcess();
}

void App::applyPostProcess() {
  DisplayPostProcess pp = renderer_->postProcess();
  pp.crt = (opt_.crt >= 0 ? opt_.crt == 1 : settings_.crt) && crtFallbackUntil_ == 0;
  pp.crtSettings = ui_->crtSettings();
  pp.maxTubeWidth = opt_.crtMaxWidth;
  pp.adaptiveResolution = opt_.crtAdaptive;
  pp.allowBuildAhead = opt_.crtBuildAhead;
  pp.backdrop = settings_.backdrop;
  renderer_->setPostProcess(pp);
}

/// ImGui navigates with the gamepad / keyboard only while the UI has the controls (menu, hub,
/// library, dialogs); then nothing reaches the game. ImGui never polls the pads itself (its
/// per-frame polling would wait for the joystick lock while the pad thread is in a slow HIDAPI
/// call): PadNavFeed passes it the SDL gamepad events.
void App::updateNavigation() {
  bool inter = ui_->interactive();
  input_->setUIMode(inter);
  syncPausedStepMode();
  // The mouse plays a game that binds it while it runs (not paused, no menu, the window focused):
  // relative mode keeps the pointer in the window and hides it. Esc (the menu) gives it back.
  const bool capture = input_->mouseGame() && !inter && emu_->session() && !emu_->paused() &&
                       (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS) != 0;
  if (capture != input_->mouseCaptured()) {
    input_->setMouseCaptured(capture);
    SDL_SetWindowRelativeMouseMode(window_, capture);
  }
  input_->setSeekFocus(inter ? 0 : ui_->seekFocus());
  // Y stops practice; both countdowns take the NES buttons as game input typed ahead
  // (docs/design/VTR_UX.md, "Countdown type-ahead").
  input_->setPracticing(!inter && emu_->status().practicing);
  ImGuiIO& io = ImGui::GetIO();
  if (inter) io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
  else io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad);
}

namespace {
// A person did something (a resting stick's drift, a pointer the compositor nudges or a key repeat
// is not one).
bool isUserInput(const SDL_Event& e) {
  switch (e.type) {
    case SDL_EVENT_KEY_DOWN: return !e.key.repeat;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: return true;
    case SDL_EVENT_MOUSE_MOTION: return std::fabs(e.motion.xrel) + std::fabs(e.motion.yrel) > 3;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: return std::abs(int(e.gaxis.value)) > 16000;
    default: return false;
  }
}
}  // namespace

// The screensaver starts after the setting's minutes without input on the library or with a game paused
// (not practising, no countdown, nothing a dialog or an export waits for), and switches demos every 2 min.
void App::updateScreensaver(double now) {
  if (lastInput_ == 0) lastInput_ = now;
  if (app_->screensaverActive()) {
    if (now - screensaverDemoAt_ >= 120) {
      app_->nextScreensaverDemo();
      screensaverDemoAt_ = now;
    }
    return;
  }
  const int minutes = settings_.screensaverMinutes;
  if (minutes <= 0 || now - lastInput_ < minutes * 60.0 || !focused_ || overlay_ || ui_->screensaverBlocked()) return;
  const EmuStatus& st = emu_->status();
  if (emu_->session() && (!st.paused || st.practicing || st.countdown > 0 || emu_->live())) return;
  if (app_->startScreensaver()) {
    std::fprintf(stderr, "screensaver: on (%s)\n", app_->screensaverRom().c_str());
    screensaverDemoAt_ = now;
  } else {
    lastInput_ = now;  // could not leave the session (its work not saved): another full wait
  }
}

// The Steam menu in gamescope (docs/design/STEAM_OVERLAY_PAUSE.md): no focus event comes, so its
// coming is a focus loss here, and a game open shows the pause menu, still there when it goes.
void App::updateOverlay(int scripted) {
  const bool shown = scripted >= 0 ? scripted > 0 : platform_.systemOverlay && platform_.systemOverlay();
  if (shown == overlay_) {
    if (!shown) overlayArmed_ = true;
    return;
  }
  overlay_ = shown;
  std::fprintf(stderr, "input: system overlay %s\n", shown ? "shown" : "gone");
  // Steam's UI is in front while the app starts, until gamescope shows its window: not the Steam menu.
  if (!shown) overlayArmed_ = true;
  if (!shown || !overlayArmed_ || !RN_PRODUCT_FOCUS_PAUSE || settings_.playInBackground) return;
  if (emu_->session() && !app_->screensaverActive()) {
    if (!emu_->paused()) emu_->setPaused(true);
    ui_->setMenu(true);  // paused, the pause menu (an open menu stays where it is)
  }
  input_->releaseControllers();
}

// The face button check on screen (docs/design/FACE_CHECK.md): the controllers are its own. The checked
// controller's face buttons go to the check as SDL reports them (before any swap); the one at the lit
// position held a second answers. Nothing reaches the UI or a game meanwhile.
bool App::handleFaceCheck(const SDL_Event& e) {
  const bool button = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP;
  const bool axis = e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION;
  if (!button && !axis) return false;
  const int slot = input_->faceCheckSlot();
  const SDL_JoystickID which = button ? e.gbutton.which : e.gaxis.which;
  if (slot < 0 || input_->slotOfPad(which) != slot) return true;  // another controller: nothing
  if (button && e.gbutton.button <= SDL_GAMEPAD_BUTTON_NORTH)
    ui_->faceCheckButton(e.gbutton.button, e.gbutton.down, ImGui::GetTime());
  return true;
}

void App::handleEvent(const SDL_Event& reported, double now) {
  if (isUserInput(reported)) {
    lastInput_ = now;
    if (app_->screensaverActive()) {  // the input that ends it does nothing else
      app_->stopScreensaver();
      std::fprintf(stderr, "screensaver: off\n");
      return;
    }
  }
  if (ui_->faceCheckActive() && handleFaceCheck(reported)) return;  // the check needs SDL's own numbers
  // From here on a face button is where it is (docs/design/FACE_CHECK.md): the one place the user's check
  // applies, so the menus (PadNavFeed), the on-screen keyboard, ImGui, the player order and the game all
  // see the same button. (The menus read SDL's numbers before: on a swapped controller the east button
  // was the south one there - confirm and cancel the other way round - while the game and the hints
  // had it right.)
  const SDL_Event e = input_->atFacePosition(reported);
  // The on-screen controller takes the fingers on it (and the mouse events SDL makes from them).
  if (touch_ && touch_->visible()) {
    const bool finger = e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_MOTION || e.type == SDL_EVENT_FINGER_UP ||
                        e.type == SDL_EVENT_FINGER_CANCELED;
    if (finger && touch_->handleFinger(e, now * 1000)) {
      ui_->touchUsed();
      return;
    }
    if (touch_->takesTouchMouse(e)) return;
  }
  // Another window in front (RN_PRODUCT_FOCUS_PAUSE): unless Play in the Background is on (Settings > System > More), the
  // game pauses and the controllers reach neither the game nor the menus until the window is back.
  // The game stays paused then (play resumes when the player says so).
  if (input_->debugInput()) {
    if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED)
      std::fprintf(stderr, "input: window focus %s\n", e.type == SDL_EVENT_WINDOW_FOCUS_GAINED ? "gained" : "lost");
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN)
      std::fprintf(stderr, "input: SDL gamepad %u button %d down (focused %d, play in background %d)\n", unsigned(e.gbutton.which),
                   int(e.gbutton.button), int(focused_), int(settings_.playInBackground));
  }
  if (ui_ && (e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED))
    ui_->focusChanged(e.type == SDL_EVENT_WINDOW_FOCUS_GAINED);
  if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
    focused_ = false;
    if (RN_PRODUCT_FOCUS_PAUSE && !settings_.playInBackground) {
      if (emu_->session() && !emu_->paused()) emu_->setPaused(true);
      input_->releaseControllers();
    }
  } else if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
    focused_ = true;
  }
  if (RN_PRODUCT_FOCUS_PAUSE && (!focused_ || overlay_) && !settings_.playInBackground &&
      (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP ||
       e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION || e.type == SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN ||
       e.type == SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION || e.type == SDL_EVENT_GAMEPAD_TOUCHPAD_UP))
    return;
  // Player Order (Settings > Controls): a controller's press names its player and reaches neither the
  // menus nor the game; Esc ends it.
  if (input_->playerOrderOwns(e)) {
    const bool was = input_->playerOrderActive();
    input_->handleEvent(e, now, false);
    if (was && !input_->playerOrderActive()) ui_->notice(TR("Players are set"));
    return;
  }
  if (input_->playerOrderActive() && e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE) {
    input_->endPlayerOrder();
    return;
  }
  // A text field with an on-screen keyboard takes the controller and taps on the keyboard
  // (ui_osk.cpp); PadNavFeed still follows the pads (it feeds ImGui nothing meanwhile).
  bool textEntry = ui_->textEntryEvent(e, now);
  // A captured mouse is the game's (no pointer for the UI then: SDL relative mode).
  const bool mouseToGame = input_->mouseCaptured() &&
                           (e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                            e.type == SDL_EVENT_MOUSE_BUTTON_UP || e.type == SDL_EVENT_MOUSE_WHEEL);
  if (mouseToGame) {
    input_->handleEvent(e, now - double(SDL_GetTicksNS() - e.common.timestamp) * 1e-9, ui_->wantsKeyboard());
    return;
  }
  // A press or release says where it is: ImGui's backend takes the position from motion events only, and
  // after another app was in front (the window left: ImGui's mouse "nowhere") a tap where the last one was makes
  // no motion - the button under it never saw the press (Android: Add ROMs did nothing after the picker).
  if (!textEntry && (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP))
    ImGui::GetIO().AddMousePosEvent(e.button.x, e.button.y);
  if (!textEntry) ImGui_ImplSDL3_ProcessEvent(&e);
  padNav_.setSuppressed(ui_->textEntryOwnsPad());
  padNav_.handle(e);
  if (textEntry) return;
  switch (e.type) {  // which input activated a text field (Auto: no on-screen keyboard for a hardware keyboard)
    case SDL_EVENT_KEY_DOWN:
      if (!e.key.repeat) ui_->keyboardOrMouseUsed();
      break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
      if (e.button.which == SDL_TOUCH_MOUSEID) ui_->touchUsed();
      else ui_->keyboardOrMouseUsed();
      break;
    case SDL_EVENT_FINGER_DOWN:
      ui_->touchUsed();
      endPaddlePointer();
      break;
    default: break;
  }
  // SDL event timestamps (SDL_GetTicksNS) -> our CLOCK_MONOTONIC seconds.
  double evTime = now - double(SDL_GetTicksNS() - e.common.timestamp) * 1e-9;
  switch (e.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
      // Window closed / Steam closing the game (SIGTERM): persist without asking.
      app_->quitNow();
      running_ = false;
      return;
    case SDL_EVENT_WINDOW_FOCUS_LOST: app_->persistNow(); break;
    // A click / tap while playing shows the dock for a moment (pointer motion alone does not:
    // compositors send motion events of their own).
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_FINGER_DOWN: ui_->pointerMoved(now); break;
    case SDL_EVENT_KEY_DOWN:
      if (!e.key.repeat && e.key.scancode == SDL_SCANCODE_F11) { applyFullscreen(!fullscreen_); return; }
      if (!e.key.repeat && e.key.scancode == SDL_SCANCODE_F3) {
        settings_.showStats = !settings_.showStats;
        settings_.save(paths_.settingsFile());
        return;
      }
      break;
    default: break;
  }
  input_->handleEvent(e, evTime, ui_->wantsKeyboard());
}

// The trackball in the menus: the pointer moves as a mouse's would (4.5 pixels a count at a desktop's scale, times
// the display's density on a tablet: 1.5 was far too slow on the Legion Tab, 2026-12-18), drawn by ImGui (no OS
// pointer comes with it on Android).
void App::paddlePointer(int dx, int dy) {
  ImGuiIO& io = ImGui::GetIO();
  float scale = window_ ? SDL_GetWindowDisplayScale(window_) : 1;
  if (!(scale > 0)) scale = 1;
  const float k = 4.5f * scale;
  ImVec2 at = ImGui::IsMousePosValid(&io.MousePos) && paddlePointer_ ? io.MousePos : ImVec2(io.DisplaySize.x / 2, io.DisplaySize.y / 2);
  at.x = std::clamp(at.x + float(dx) * k, 0.f, io.DisplaySize.x - 1);
  at.y = std::clamp(at.y + float(dy) * k, 0.f, io.DisplaySize.y - 1);
  io.AddMousePosEvent(at.x, at.y);
  io.MouseDrawCursor = true;
  if (!paddlePointer_) ui_->keyboardOrMouseUsed();
  paddlePointer_ = true;
}

void App::endPaddlePointer() {
  if (!paddlePointer_) return;
  paddlePointer_ = false;
  ImGui::GetIO().MouseDrawCursor = false;
  if (!paddleClick_) ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);  // no hover left behind
}

int App::run(const AppOptions& opt) {
  opt_ = opt;
  paths_ = Paths::standard();
  if (!opt.sessionRoot.empty()) paths_.sessionRoot = opt.sessionRoot;
  if (!opt.libraryRoot.empty()) paths_.setLibraryRoot(opt.libraryRoot);
  paths_.ensure();
  settings_.load(paths_.settingsFile());
  if (opt.flash >= 0 && opt.flash <= 3) settings_.flash = opt.flash;
  if (opt.integerScale >= 0) settings_.integerScale = opt.integerScale != 0;
  std::fprintf(stderr, "%s %s\n", RN_PRODUCT_NAME, platform_.version);
  if (platform_.setupFrameThread) platform_.setupFrameThread();  // precise wake-ups for the just-in-time sample
  const bool perfMode = opt.perfSeconds > 0;

  SDL_SetAppMetadata(RN_PRODUCT_NAME, platform_.version, RN_PRODUCT_APP_ID);
  SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512");
  SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");
  // Controllers are updated on their own thread (below), not by the frame loop's event pump: the
  // Steam Deck HIDAPI driver blocks ~8 ms every few seconds (lizard-mode feature reports), which
  // would land on the input sample. Gamepad events still arrive through the event queue.
  SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0");
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
    std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  // Controllers SDL does not know by itself: the built-in SDL_GameControllerDB, then the user's own
  // <settings>/gamecontrollerdb.txt, before any controller is listed (docs/design/CONTROLLERS.md).
  addGamepadMappings(paths_.configDir + "/gamecontrollerdb.txt");
  if (opt.virtualPad) {
    // A gamepad for --script's "pad" presses on machines without one (VMs): it attaches like a
    // real pad (slot 0), so the injected events go the whole way (chord, seek bar, game).
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = RN_PRODUCT_NAME " Virtual Pad";
    if (!SDL_AttachVirtualJoystick(&desc)) std::fprintf(stderr, "virtual pad: %s\n", SDL_GetError());
  }
  // Language: Japanese iff the first preferred language is Japanese (before any other thread
  // reads localized strings).
  const char* langOverride = !opt.lang.empty() ? opt.lang.c_str() : std::getenv(productEnvName("LANG").c_str());
  if ((!langOverride || !*langOverride) && settings_.language != "auto") langOverride = settings_.language.c_str();
  std::string lang = chooseUILanguage(preferredLanguages(), langOverride);
  rnf_l10n_set_language(lang.c_str());

  bool fullscreen = opt.fullscreen == 1 || (opt.fullscreen == -1 && gamingMode());
  window_ = SDL_CreateWindow(RN_PRODUCT_NAME, 1280, 800, platform_.windowFlags | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
  if (!window_) { std::fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError()); return 1; }
  if (fullscreen) applyFullscreen(true);
  std::string err;
  renderer_ = platform_.makeRenderer(opt);
  if (!renderer_ || !renderer_->init(window_, &err)) {
    std::fprintf(stderr, "renderer: %s\n", err.c_str());
#ifdef _WIN32  // a GUI program there: no console shows the message
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, RN_PRODUCT_NAME, ("The display could not be started:\n" + err).c_str(), window_);
#endif
    return 1;
  }
  std::fprintf(stderr, "video: %s, %s\n", SDL_GetCurrentVideoDriver(), renderer_->description().c_str());
  if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_)); m && m->refresh_rate > 0) {
    sched_.seedRefresh(1.0 / m->refresh_rate);
    std::fprintf(stderr, "display mode: %dx%d @ %.3f Hz\n", m->w, m->h, m->refresh_rate);
  }
  audioOK_ = audio_.open(&err);
  if (audioOK_) std::fprintf(stderr, "audio: %s\n", audio_.deviceName().c_str());
  else std::fprintf(stderr, "%s (continuing without sound)\n", err.c_str());

  // Model objects.
  input_ = std::make_unique<InputRouter>(paths_.bindingsFile(), &settings_);
  input_->load();
  emu_ = std::make_unique<EmulationController>(input_->input(), audioOK_ ? &audio_ : nullptr);
  thumbs_ = std::make_unique<ThumbnailManager>();
  if (!perfMode) thumbs_->storeDir = paths_.sessionRoot + "/Filmstrips";  // the seek bar's pictures, kept
  if (!perfMode) {
    libraryThumbs_ = std::make_unique<LibraryThumbs>(paths_.sessionRoot + "/LibraryThumbs");
    if (platform_.romPictureProcess) libraryThumbs_->setPictureProcess(platform_.romPictureProcess);
  }
  library_ = std::make_unique<LibraryModel>(paths_.libraryRoot);
  // Favourites / history / order: the settings folder (a scratch --session-root keeps its own).
  library_->setPrefsFile((opt.sessionRoot.empty() ? paths_.configDir : paths_.sessionRoot) + "/" + RNF_LIBRARY_PREFS_FILE);
  library_->setFolders(settings_.romFolder, settings_.projectsFolder);
  setImportFolder(library_->romDir());
  setScreenOrientation(settings_.orientation);

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.ConfigNavCaptureKeyboard = true;
  // In-app updates (Linux: Flatpak portal; its own thread). Not for measurement runs.
  if (platform_.makeUpdates) updates_ = platform_.makeUpdates();
  if (updates_ && !perfMode) updates_->start(settings_.checkForUpdates);
  UI::Deps deps{nullptr,          emu_.get(), library_.get(), input_.get(), thumbs_.get(), renderer_.get(), &settings_, window_,
                updates_.get(), libraryThumbs_.get()};
  // The UI is the app model's dialog host and shows its state.
  deps.touchControls = platform_.touchControls;
  ui_ = std::make_unique<UI>(deps);
  app_ = std::make_unique<AppModel>(paths_, emu_.get(), library_.get(), ui_.get());
  ui_->setApp(app_.get());
  if (!ui_->loadFonts(lang == "ja")) {
    std::fprintf(stderr, "no Japanese font found: using English\n");
    rnf_l10n_set_language("en");
  }
  int ww = 0, wh = 0;
  SDL_GetWindowSizeInPixels(window_, &ww, &wh);
  ui_->updateScale(ww, wh);
  lastHeight_ = wh;
  lastWidth_ = ww;
  lastUIScale_ = settings_.uiScale;
  renderer_->initImGui();  // + ImGui_ImplSDL3_InitFor<API>
  ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);

  // Wiring.
  emu_->observer = thumbs_.get();
  emu_->onNotice = [this](const std::string& s) { ui_->notice(s); };
  emu_->onError = [this](const std::string& t, const std::string& m) {
    Dialog d;
    d.title = t;
    d.message = m;
    ui_->showDialog(std::move(d));
  };
  emu_->onInputLayout = [this](const char* json) {
    input_->setLayout(json);
    if (opt_.injectInput && opt_.perfSeconds > 0 && std::strcmp(rnf_input_layout_name(), "nes") != 0 && rnf_input_button_count())
      rn_input_bind(input_->input(), "inject:b", rnf_input_button_id(0));
    ui_->inputLayoutChanged();
  };
  // At once on a change (a press later in the same frame), and every frame from the state itself
  // (syncPausedStepMode): a session opened paused while the emulation already was paused (the library's
  // Continue right after the start: paused_ starts true) never sent a change, the input stayed in play
  // and the cancel button's "Continue" did nothing.
  emu_->onPausedChanged = [this](bool p) { input_->setPausedStepMode(p); };
  emu_->pressSequence = [this] { return input_->pressSequence(); };
  emu_->beforeSample = [this] { input_->beginMouseFrame(); };
  input_->onPaddleChanged = [this] { ui_->inputLayoutChanged(); };  // Controls shows / hides its page
  input_->startPaddle();
  input_->onMenuButton = [this] { ui_->toggleMenu(); };
  // The paddle controller's purple buttons in the menus: right confirms, left goes back (the face button that
  // does so here: Settings' confirm button).
  input_->onPaddleNav = [this](bool confirm, bool down) {
    if (confirm && (paddleClick_ || (down && paddlePointer_))) {  // the trackball's pointer: a click
      paddleClick_ = down;
      ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down);
      return;
    }
    padNav_.virtualButton(confirm == settings_.southConfirm ? SDL_GAMEPAD_BUTTON_SOUTH : SDL_GAMEPAD_BUTTON_EAST, down);
    if (down) ui_->padUsed();
  };
  if (platform_.touchControls) {  // docs/design/TOUCH_ANDROID.md
    input_->setTouchEnabled(true);
    TouchControls::Host th;
    th.press = [this](const std::string& id, bool down) { input_->setTouch(id, down); };
    th.toggleMenu = [this] { ui_->toggleMenu(); };
    th.togglePause = [this] { emu_->togglePause(); };
    th.toggleSlow = [this] { emu_->toggleSlow(); };
    th.haptic = platform_.haptic;
    th.setWays = [this](int ways) {
      setTouchWaysFor(settings_, ways);
      settings_.save(paths_.settingsFile());
    };
    touch_ = std::make_unique<TouchControls>(std::move(th));
  }
  input_->onPausedStep = [this](int dir, bool down) { emu_->pausedStep(dir, down); };
  input_->onPausedResume = [this] { ui_->resumeFromSeekBar(); };
  input_->onPracticeStop = [this] { ui_->stopPracticeFromPad(); };
  input_->onSeekInput = [this](InputRouter::SeekInput in, bool down) { ui_->seekInput(int(in), down); };
  input_->onMarkerHold = [this](int dir, bool down) { ui_->markerHold(dir, down); };
  input_->onPausedShoulder = [this](int dir) { ui_->pausedShoulder(dir); };
  input_->onPauseGesture = [this](int dir, bool repeat) { ui_->pauseGesture(dir, repeat); };
  input_->onPracticeToA = [this] { ui_->practiceToA(); };
  input_->onUiShoulder = [this](int dir) { ui_->shoulder(dir); };
  ui_->onLanguage = [this](const std::string& l) { pendingLanguage_ = l; };
  input_->onDisconnect = [this](const std::string& name) {
    if (!emu_->session()) return;
    emu_->setPaused(true);
    ui_->notice(TRF("Paused because %@ was disconnected", {name}));
  };
  ui_->onQuit = [this] { app_->requestQuit([this] { running_ = false; }); };
  ui_->onRestart = [this] {
    app_->requestQuit([this] {
      restart_ = true;
      running_ = false;
    });
  };
  ui_->onSettingsChanged = [this] {
    app_->selectedCore = settings_.core;
    settings_.save(paths_.settingsFile());
    applySettings();
    if (updates_ && !updates_->ownsDialogs()) updates_->setAutoCheck(settings_.checkForUpdates);
  };
  ui_->onFullscreen = [this](bool on) { applyFullscreen(on); };
  ui_->isFullscreen = [this] { return fullscreen_; };
  deadline_ = rnf_input_deadline_new();
  cpuWork_ = rnf_input_deadline_new();
  ui_->stats = [this] {
    StatsInfo s;
    double r = sched_.refresh();
    s.refreshHz = r > 0 ? 1 / r : 0;
    s.cadence = sched_.cadence().name();
    s.leadMs = rnf_input_deadline_lead(deadline_) * 1000;
    double lat = 0;
    for (double v : recentLatency_) lat += v;
    if (!recentLatency_.empty()) lat /= double(recentLatency_.size());
    s.latencyMs = lat * 1000;
    s.audioRatio = audio_.ratio();
    s.audioFillMs = audio_.fillMs();
    s.underruns = audio_.underruns();
    s.presentWait = renderer_->presentTiming();
    PostProcessStatus ps = renderer_->postProcessStatus();
    if (renderer_->postProcess().crt && ps.crtShown) {
      char b[160];
      std::snprintf(b, sizeof b, "CRT %dx%d (x%.2f) %s  GPU p50 %.2f / p90 %.2f ms%s", ps.tubeWidth, ps.tubeHeight, ps.scale,
                    ps.usedCodes ? "RF" : "RGB", ps.gpuMsP50, ps.gpuMsP90, ps.buildAhead ? "  built ahead" : "");
      s.crt = b;
    }
    return s;
  };
  applySettings();
  if (opt.injectInput && perfMode) rn_input_bind(input_->input(), "inject:b", "p1.b");  // not persisted

  // Library + session.
  library_->ensureFolders();
  library_->refresh();
  app_->setupSessionPersistence(true);
  if (!app_->persistSessions()) ui_->notice(TR("Another ReplayNES is running: this one doesn’t resume or keep sessions"));
  app_->selectedCore = settings_.core;
  app_->startup(opt.rom, opt.resume && opt.rom.empty());
  std::unique_ptr<Script> script;
  if (!opt.script.empty()) {
    script = std::make_unique<Script>(opt.script, ui_.get(), emu_.get(), renderer_.get(), app_.get());
    script->onQuit = [this, &script] {
      scriptExit_ = script->failures ? 3 : 0;
      app_->quitNow();
      running_ = false;
    };
    script->windowId = [this] { return SDL_GetWindowID(window_); };
    script->mouseCaptured = [this] { return input_->mouseCaptured(); };
    script->padId = [this]() -> SDL_JoystickID { return input_->pad(0).pad ? input_->pad(0).id : SDL_JoystickID(0x7fff0000); };
    script->players = [this] {
      std::string out;
      for (int s = 0; s < InputRouter::kSlots; ++s) out += (s ? "|" : "") + (input_->pad(s).pad ? input_->pad(s).name : std::string("-"));
      return out + (input_->standbyConnected() ? " (built-in waiting)" : "");
    };
    script->onCrt = [this](bool on) {
      settings_.crt = on;
      opt_.crt = -1;  // the script's choice wins over --crt / --no-crt
      applySettings();
    };
  }

  std::atomic<bool> polling{true};
  std::thread padThread([&] {
    double t = nowSeconds();
    while (polling.load()) {
      SDL_UpdateJoysticks();
      t = std::max(t + 0.001, nowSeconds() - 0.001);  // ~1 kHz
      sleepUntilCoarse(t);
    }
  });

  // Perf mode: optional input injection from another thread (unsynchronised with the display).
  std::atomic<bool> injecting{opt.injectInput && perfMode};
  std::thread injector;
  if (injecting) {
    injector = std::thread([&] {
      bool down = false;
      double t = nowSeconds() + 3.0;
      while (injecting.load()) {
        sleepUntilCoarse(t);
        down = !down;
        rn_input_set_pressed(input_->input(), "inject:b", down);
        if (down) input_->noteInjectedEvent(nowSeconds());
        t += 0.2503;  // not a multiple of the frame period: presses land at every phase
      }
    });
  }

  PerfStats perf;
  RunInfo info;
  info.label = opt.label;
  const double start = nowSeconds();
  std::deque<FrameRecord> inflight;  // presented, not yet confirmed on screen
  uint64_t seq = 0;
  double lastRate = 0;
  uint64_t lastMediaGeneration = UINT64_MAX;
  double hostNext = 0;  // host-clock pacing: the next sample time
  constexpr double kHousekeepingGap = 0.25;
  double lastHousekeeping = 0;  // the slack's tasks below, at least this often
  recentLatency_.assign(60, 0.0);

  std::map<int, int> waitFailures;  // VkResult -> count (diagnostics)
  DisplayWatchdog watchdog;          // display_health.h, docs/FRAME_PACING.md "Display watchdog"
  double missGuard = 0, lastTargetIssued = 0;
  auto settle = [&](FrameRecord& rec, const PresentDone* d) {
    if (d && !d->ok) waitFailures[d->result] += 1;
    if (!d) waitFailures[1000] += 1;  // no result for this id
    if (d && d->ok) {
      rec.displayed = d->time;
      // One lead increase per episode: pictures already in flight when a miss is seen would
      // miss for the same reason.
      if (sched_.observeDisplayed(d->time, rec.target) && rec.target > missGuard) {
        rnf_input_deadline_observe_miss(deadline_);
        missGuard = lastTargetIssued;
      }
      if (rec.emulated)
        recentLatency_[recentHead_++ % recentLatency_.size()] = d->time - (rec.pictureSample > 0 ? rec.pictureSample : rec.sample);
    }
    if (perfMode) perf.add(rec);
  };

  double lastWake = 0;
  while (running_) {
    double wake = nowSeconds();
    // A gap of more than a second between two frames in the log: a stall, or the loop paused while another app
    // was in front (Android: no frame runs then; read it with the "activity:" lines, as the focus events wait
    // for the loop too). Kept for logs from devices that "stop reacting" (2026-11-06, Android 13).
    if (lastWake > 0 && wake - lastWake > 1.0) std::fprintf(stderr, "frame: %.1f s since the last one\n", wake - lastWake);
    lastWake = wake;
    // 1. Pictures confirmed on screen since the last frame (in present order).
    for (const PresentDone& d : renderer_->takeCompleted()) {
      while (!inflight.empty() && inflight.front().presentId < d.id) { settle(inflight.front(), nullptr); inflight.pop_front(); }
      if (!inflight.empty() && inflight.front().presentId == d.id) { settle(inflight.front(), &d); inflight.pop_front(); }
    }
    while (inflight.size() > 16) { settle(inflight.front(), nullptr); inflight.pop_front(); }
    // 2. Target vblank and input lead for the next frame.
    if (lastMediaGeneration != emu_->mediaGeneration()) {
      lastMediaGeneration = emu_->mediaGeneration();
      lastRate = 0;
    }
    sched_.setFramePeriod(emu_->framePeriod());
    sched_.setRefreshHint(renderer_->refreshPeriod());
    double r = sched_.refresh();
    if (r > 0) {
      // The lead also absorbs the compositor's latch point before the vblank (unknown here):
      // frames may overlap (lead > one refresh).
      double maxLead = std::min(0.030, 2.0 * r);
      rnf_input_deadline_set_limits(deadline_, 0, maxLead, std::max(0.003, maxLead - RNF_INPUT_DEADLINE_MIN_LEAD));
      // Host-clock pacing (no present timing) emulates at the game rate.
      double rate = renderer_->presentTiming() ? sched_.cadence().emulationRate(r) : 1.0 / emu_->framePeriod();
      if (std::fabs(rate - lastRate) > 0.01) { audio_.setEmulationRate(rate); lastRate = rate; }
      audio_.setFramesPerPush(sched_.cadence().kind == Cadence::Kind::slower ? RNF_MAX_FRAMES_PER_PRESENT : 1);
    }
    double lead = rnf_input_deadline_lead(deadline_);
    int frames = 1;
    double target = renderer_->presentTiming() ? sched_.nextTarget(nowSeconds(), lead, &frames) : 0;
    double sampleAt = target > 0 ? target - lead : 0;
    lastTargetIssued = target;
    if (!renderer_->presentTiming()) {
      // No present timing (no present_wait / frame statistics, or --vrr on Windows): the host
      // clock at the game rate on a steady schedule - a late frame does not delay the later ones.
      // FIFO / vsync keeps the pictures on vblanks; a variable refresh display follows the presents.
      hostNext = hostNext > 0 ? hostNext + emu_->framePeriod() : nowSeconds();
      if (hostNext < nowSeconds() - 2 * emu_->framePeriod()) hostNext = nowSeconds();  // after a stall
      sampleAt = hostNext;
    } else {
      hostNext = 0;
    }
    // 3. Display slower than the NES rate: the frames before the shown one are emulated now, in
    //    the slack (their own, earlier time slots); the shown frame keeps its just-in-time sample.
    bool extraPicture = false;
    // The CRT model on screen (not off, not the watchdog's plain-picture fallback, the device runs
    // it): the no-signal snow animates and the power-on hiss plays (display / audio output only).
    emu_->setCrtDisplay(renderer_->postProcess().crt && renderer_->postProcessStatus().crtAvailable);
    for (int i = 1; i < frames; ++i) {
      input_->syncPads();
      SDL_Event e;
      while (SDL_PollEvent(&e)) handleEvent(e, nowSeconds());
      input_->tick(nowSeconds());
      extraPicture = emu_->tick().newPicture || extraPicture;
    }
    // Housekeeping in the slack, then wait for the sample point.
    // A frame loop that never has slack (every frame late: the Android emulator's software Vulkan ran at
    // 22 fps with none in 2 s) still does it every kHousekeepingGap: otherwise a ROM added to the folder
    // never showed (the scan's result waited for library_->poll), nor did the thumbnails or the resume
    // record move on. Each task keeps its own limits (autosave needs 8 ms of slack unless paused).
    double slack = sampleAt - nowSeconds();
    if (slack > 0.004 || nowSeconds() - lastHousekeeping >= kHousekeepingGap) {
      double now = nowSeconds();
      lastHousekeeping = now;
      emu_->afterFrame(slack);
      app_->update(now);
      ui_->slack(now);
      emu_->setStepRepeatHeld(input_->stepRepeatHeld());
      emu_->idleWork();
      thumbs_->pump(emu_->session(), now, emu_->coreBusy());
      library_->poll();
    }
    sleepUntil(sampleAt);

    // 4. Sample: events, then one emulated frame.
    FrameRecord rec;
    rec.seq = ++seq;
    rec.wake = wake;
    rec.target = target;
    rec.lead = lead;
    rec.frames = frames;
    rec.refresh = sched_.refresh();
    rec.sample = nowSeconds();
    // The controllers read once more here (the pad thread's last read is up to 1 ms old): what the
    // kernel has at the sample point reaches this frame.
    // <PREFIX>_DEBUG_EVENTS: which part of the event stage took long (over 3 ms), with its frame.
    static const bool debugEvents = std::getenv(productEnvName("DEBUG_EVENTS").c_str()) != nullptr;
    double mark = rec.sample;
    auto lap = [&](const char* what) {
      if (!debugEvents) return;
      const double t = nowSeconds();
      if (t - mark > 0.003) std::fprintf(stderr, "events: %s %.1f ms (seq %llu)\n", what, (t - mark) * 1e3, (unsigned long long)rec.seq);
      mark = t;
    };
    SDL_UpdateJoysticks();
    lap("SDL_UpdateJoysticks");
    input_->syncPads();  // which controller is which player: what is connected now, every frame
    lap("syncPads");
    syncPausedStepMode();  // before this frame's presses (a tap needs it at its press and its release)
    SDL_Event e;
    while (SDL_PollEvent(&e)) handleEvent(e, rec.sample);
    lap("events");
    input_->tick(nowSeconds());  // L or R held alone past the chord window fires now
    lap("input tick");
    updateOverlay(script ? script->overlay : -1);
    updateScreensaver(nowSeconds());
    lap("overlay / screensaver");
    if (!running_) break;
    rec.polled = nowSeconds();
    double ev = input_->lastEventTime();
    EmulationController::Tick tick = emu_->tick();
    rec.emulated = tick.emulated;
    if (tick.emulated && ev > pickedEvent_) { rec.event = ev; pickedEvent_ = ev; }
    if (emu_->session()) rec.frame = rn_frame(emu_->session());
    rec.emulatedAt = nowSeconds();

    // 5. UI + draw + present.
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    if (!pendingLanguage_.empty()) {
      // Settings -> System -> Language: the strings and the fonts (CJK first for Japanese) now.
      std::string l = pendingLanguage_ == "auto" ? chooseUILanguage(preferredLanguages(), std::getenv(productEnvName("LANG").c_str())) : pendingLanguage_;
      pendingLanguage_.clear();
      rnf_l10n_set_language(l.c_str());
      if (!ui_->loadFonts(l == "ja")) rnf_l10n_set_language("en");
      ui_->updateScale(w, h);
    }
    if (h != lastHeight_ || w != lastWidth_ || settings_.uiScale != lastUIScale_) {
      lastHeight_ = h;
      lastWidth_ = w;
      lastUIScale_ = settings_.uiScale;
      ui_->updateScale(w, h);
    }
    if (script) script->step(rec.sample);
    updateNavigation();
    renderer_->beginUIFrame();
    renderer_->newImGuiFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_HasGamepad;  // fed from the events (PadNavFeed)
    padNav_.setSuppressed(ui_->textEntryOwnsPad());
    if (padNav_.takeActivity()) {
      ui_->padUsed();
      endPaddlePointer();
    }
    {
      const int steps = input_->paddleMenuSteps();
      if (steps || !input_->uiMode()) endPaddlePointer();  // a game has the controller again: no pointer
      ui_->paddleSteps(steps);
      int bx = 0, by = 0;
      input_->paddleBall(bx, by);
      if (bx || by) paddlePointer(bx, by);
    }
    if (touch_) {
      TouchControls::Frame tf;
      tf.widthPx = w;
      tf.heightPx = h;
      const float ds = SDL_GetWindowDisplayScale(window_);
      tf.density = ds > 0 ? ds : 1;
      int ww = 0, wh = 0;
      SDL_GetWindowSize(window_, &ww, &wh);
      tf.windowToPx = ww > 0 ? double(w) / ww : 1;
      SDL_Rect safe{};
      if (ww > 0 && wh > 0 && SDL_GetWindowSafeArea(window_, &safe) && safe.w > 0 && safe.h > 0) {
        const double k = tf.windowToPx / tf.density;  // window coordinates -> points
        tf.safe = touch::TouchInsets{safe.y * k, safe.x * k, (wh - safe.y - safe.h) * k, (ww - safe.x - safe.w) * k};
      }
      tf.show = touch::controlsShown(touch::ShowWhen{emu_->session() != nullptr, ui_->playCovered(), settings_.touchHideWithPad,
                                                     int(input_->connectedCount()), app_->screensaverActive()});
      tf.fireButtons = input_->fireButtons();
      const rn_media_info& m = emu_->media();
      const rn_video_frame_info vf = emu_->videoFrame();
      if (vf.width && vf.height) {
        double par = gamePixelAspect(settings_) && m.pixel_aspect_num && m.pixel_aspect_den ? double(m.pixel_aspect_num) / m.pixel_aspect_den : 1.0;
        double aspect = vf.width * par / vf.height;
        tf.pictureAspect = (m.rotation & 1) ? 1 / aspect : aspect;
      }
      tf.fill = !settings_.integerScale;
      tf.nowMs = nowSeconds() * 1000;
      settings_.touchWaysRom = emu_->session() ? app_->currentRomSHA256() : std::string();
      tf.ways = touchWaysFor(settings_);
      tf.playing = emu_->session() && !emu_->paused();
      tf.sessionKey = emu_->session() ? emu_->status().romPath + "|" + settings_.touchWaysRom : std::string();
      touch_->update(tf, settings_);
      ui_->setPictureArea(touch_->pictureArea());
      ui_->setTouchControlsShown(touch_->visible());
      const auto ov = touch_->overlayArea();
      ui_->setOverlayArea(ov ? LRect{ov->x, ov->y, ov->z, ov->w} : LRect{0, 0, 0, 0});
    }
    ImGui::NewFrame();
    ui_->build(rec.sample);
    // The paddle's steps no menu or library took (a dialog: "unsaved changes", any other screen): the D-pad's
    // left / right for ImGui's own navigation, a press a frame (the Legion Tab, 2026-12-18).
    if (const int left = ui_->takePaddleSteps(); left && input_->uiMode()) {
      const SDL_GamepadButton b = left > 0 ? SDL_GAMEPAD_BUTTON_DPAD_RIGHT : SDL_GAMEPAD_BUTTON_DPAD_LEFT;
      padNav_.virtualButton(b, true);
      padNav_.virtualButton(b, false);
    }
    if (touch_) touch_->draw(ImGui::GetForegroundDrawList(), emu_->paused(), emu_->status().slow > 1);
    ImGui::Render();
    rec.ui = nowSeconds();
    GameRect rect = ui_->gameRect(w, h);
    if (touch_) touch_->setPicture(rect.x, rect.y, rect.w, rect.h);
    bool newPicture = tick.newPicture || extraPicture;
    const EmulationController::Signal& es = emu_->signal();
    FrameSignal sig{es.codes, es.burstPhase, es.ordinal, es.flashAltered, es.receptionStep, es.receptionCounter, es.flashReduced};
    renderer_->configureMedia(emu_->media(), emu_->crtAvailable());
    rn_video_frame_info frame = emu_->videoFrame();
    uint64_t id = renderer_->drawFrameAndPresent(newPicture ? &frame : nullptr, rect, ImGui::GetDrawData(), &sig);
    rec.submit = nowSeconds();
    rec.acquireWait = renderer_->lastAcquireWait();
    // CRT built with the present: its GPU time is part of the sample -> screen work.
    rec.gpuExtra = renderer_->gpuLeadExtra();
    {
      // CRT built ahead: this present shows the previous new picture (sampled one frame earlier).
      PostProcessStatus ps = renderer_->postProcessStatus();
      if (ps.crtShown && ps.buildAhead && lastPictureSample_ > 0) rec.pictureSample = lastPictureSample_;
      if (newPicture) lastPictureSample_ = rec.sample;
    }
    rnf_input_deadline_observe_work(cpuWork_, rec.submit - rec.sample);
    rnf_input_deadline_observe_work(deadline_, rec.submit - rec.sample + rec.gpuExtra);
    // Build-ahead budget: GPU time left before the target vblank at the maximum lead.
    renderer_->setGpuBudget(std::max(0.0, rnf_input_deadline_max_lead(deadline_) - rnf_input_deadline_work_quantile(cpuWork_) -
                                       RNF_INPUT_DEADLINE_MARGIN));
    {
      // Display watchdog: a published picture that does not reach the screen (present failed or
      // its CRT build failed) while emulation goes on and the window is visible -> RECOVER, then
      // RESTART (renderer.h recoverDisplay), then a back-off. Pause / menus publish nothing.
      const double now = nowSeconds();
      const SDL_WindowFlags wf = SDL_GetWindowFlags(window_);
      const bool visible =
          rect.visible && !(wf & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN | SDL_WINDOW_OCCLUDED)) && !renderer_->occluded();
      const bool shown = id != 0 && renderer_->lastPresentHealthy();
      const double waited = watchdog.waiting(now);
      DisplayWatchdog::Action a = watchdog.frame(now, visible, newPicture, shown);
      if (a != DisplayWatchdog::Action::none) {
        const bool fallback = a == DisplayWatchdog::Action::fallback;
        const bool restart = a == DisplayWatchdog::Action::restart || fallback;
        char what[128];
        if (fallback)
          std::snprintf(what, sizeof what, "FALLBACK: plain picture (CRT off) for %.0f s, CRT renderer and swap chain recreated",
                        watchdog.fallbackLeft(now));
        std::fprintf(stderr, "%s: display watchdog: %s (a picture waited %.0f ms with emulation advancing; last present %s; %s)\n", RN_PRODUCT_NAME,
                     fallback  ? what
                     : restart ? "RESTART: CRT renderer and swap chain recreated"
                               : "RECOVER: CRT output discarded, plain picture for a present",
                     std::max(waited, watchdog.waiting(now)) * 1000, id ? (shown ? "ok" : "ok, CRT build failed") : "failed or skipped",
                     renderer_->displayHealth().c_str());
        renderer_->recoverDisplay(restart);
        if (fallback) {
          // Never a frozen picture: the plain one until the hold ends, then the CRT model again.
          crtFallbackUntil_ = now + watchdog.fallbackLeft(now);
          applyPostProcess();
        }
      }
      if (crtFallbackUntil_ != 0 && now >= crtFallbackUntil_) {
        crtFallbackUntil_ = 0;
        applyPostProcess();
        std::fprintf(stderr, "%s: display watchdog: CRT model tried again after the plain-picture fallback\n", RN_PRODUCT_NAME);
      }
    }
    if (id) {
      rec.presentId = id;
      if (renderer_->presentTiming()) inflight.push_back(rec);
      else if (perfMode) perf.add(rec);
    } else {
      sleepUntil(nowSeconds() + emu_->framePeriod());  // hidden / minimised: keep time on the host clock
    }

    // Perf window.
    if (perfMode) {
      double el = nowSeconds() - start;
      if (!perf.inWindow() && el >= opt.warmup && el < opt.warmup + opt.perfSeconds)
        perf.beginWindow(nowSeconds(), processCPUSeconds(), threadCPUSeconds(), audio_.underruns(), emu_->emulatedFrames());
      if (el >= opt.warmup + opt.perfSeconds) {
        perf.endWindow(nowSeconds(), processCPUSeconds(), threadCPUSeconds(), audio_.underruns(), emu_->emulatedFrames(),
                       audio_.ratio(), audio_.fillMs(), sched_.skippedRefreshes());
        app_->quitNow();
        running_ = false;
      }
    }
  }

  injecting = false;
  if (injector.joinable()) injector.join();
  polling = false;
  padThread.join();
  if (perfMode) {
    sleepUntil(nowSeconds() + 0.1);  // the last presents reach the screen
    for (const PresentDone& d : renderer_->takeCompleted()) {
      while (!inflight.empty() && inflight.front().presentId < d.id) { settle(inflight.front(), nullptr); inflight.pop_front(); }
      if (!inflight.empty() && inflight.front().presentId == d.id) { settle(inflight.front(), &d); inflight.pop_front(); }
    }
    for (auto& rec : inflight) settle(rec, nullptr);
    Cadence c = sched_.cadence();
    info.cadence = c.kind == Cadence::Kind::locked ? "locked k=" + std::to_string(c.k) : c.name();
    if (c.kind == Cadence::Kind::unknown) info.cadence = "unknown";
    info.multiFramePresents = sched_.multiFramePresents();
    info.droppedFrames = sched_.droppedFrames();
    {
      PostProcessStatus ps = renderer_->postProcessStatus();
      if (renderer_->postProcess().crt) {
        char b[200];
        std::snprintf(b, sizeof b, "%dx%d x%.2f %s gpu p50 %.2f p90 %.2f ms%s", ps.tubeWidth, ps.tubeHeight, ps.scale,
                      ps.usedCodes ? "RF" : "RGB", ps.gpuMsP50, ps.gpuMsP90, ps.buildAhead ? " built-ahead" : "");
        info.crt = b;
      } else {
        info.crt = "off";
      }
    }
    info.videoDriver = SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?";
    info.gpu = renderer_->description();
    info.audioDevice = audio_.deviceName();
    info.presentWait = renderer_->presentTiming();
    info.backlogDrains = sched_.backlogDrains();
    info.fullscreen = fullscreen_;
    info.width = renderer_->width();
    info.height = renderer_->height();
    info.mode = platform_.sessionMode ? platform_.sessionMode() : "desktop";
    for (auto [res, n] : waitFailures) std::fprintf(stderr, "present wait failures: result %d x %d\n", res, n);
    std::string summary = perf.finish(info, opt.statsLog, opt.frameLog);
    std::fputs(summary.c_str(), stdout);
  }
  emu_->closeSession();  // persisted above (quitNow / requestQuit)
  if (!perfMode) settings_.save(paths_.settingsFile());
  app_.reset();
  ui_.reset();
  ImGui_ImplSDL3_Shutdown();
  renderer_->shutdown();
  renderer_.reset();
  ImGui::DestroyContext();
  thumbs_.reset();
  libraryThumbs_.reset();
  emu_.reset();
  library_.reset();
  if (audioOK_) audio_.close();
  input_.reset();
  rnf_input_deadline_free(deadline_);
  rnf_input_deadline_free(cpuWork_);
  SDL_DestroyWindow(window_);
  SDL_Quit();
  if (restart_ && updates_) {
    // Into the update: the newest installed version, through the portal; this process waits for
    // it so that Steam keeps the game running (and stops it with this one).
    int rc = updates_->restartLatestAndWait(restartArguments(opt.argv));
    if (rc >= 0) return rc;
    std::fprintf(stderr, "could not start the updated %s: start it again\n", RN_PRODUCT_NAME);
  }
  return scriptExit_;
}

}  // namespace

void printUsage(const PlatformHooks& platform) {
  std::printf(
      "%s [options]\n"
      "  --rom PATH            play PATH without a project (temporary session)\n"
      "  --no-resume           do not offer the last session (Continue)\n"
      "  --fullscreen | --windowed\n"
      "  --lang ja|en          UI language (also %sLANG; default: the system's)\n"
      "  --perf-seconds N      measure N seconds after --warmup S (default 8), then quit\n"
      "  --stats-log FILE      append the JSON summary to FILE\n"
      "  --frame-log FILE      per-frame CSV\n"
      "  --session-root DIR    session folder (perf runs use a scratch folder)\n"
      "  --library-root DIR    library folder (default: Documents/%s)\n"
      "  --inject-input        press B every ~0.25 s from another thread (event -> screen latency)\n"
      "  --label NAME          label of the summary\n"
      "  --flash 0-3           flash reduction level for this run (off / low / standard / high)\n"
      "  --script \"CMD; ...\"   scripted UI steps (see apps/desktop/src/script.h)\n"
      "  --virtual-pad         attach a virtual gamepad (scripted checks without a controller)\n"
      "  --crt | --no-crt      CRT display on / off for this run (Settings -> Display -> CRT Display saves it)\n"
      "  --crt-max-width N     tube width cap (default 1600); --crt-fixed: no adaptive resolution;\n"
      "  --crt-no-build-ahead  never build CRT pictures one frame ahead\n"
      "  --integer-scale 0|1   integer scaling for this run (0 = fill the screen)\n"
#ifdef _WIN32
      "  --vrr                 full screen without vsync (tearing allowed: variable refresh displays),\n"
      "                        emulation on the host clock at the NES rate\n"
      "  --log FILE            write the log (stderr / stdout) to FILE\n"
#endif
      "  --version             print the version and exit\n"
#ifndef _WIN32
      "  --add-to-steam        add %s to the Steam library with its artwork, then exit (close Steam first);\n"
      "                        add --dry-run to only show what would change (also --force, --steam-userdata DIR, --steam-artwork DIR)\n"
#endif
      "Environment: %sLANG=ja|en overrides the system language.\n",
      platform.executable, RN_PRODUCT_ENV_PREFIX, RN_PRODUCT_DATA_DIR,
#ifndef _WIN32
      RN_PRODUCT_NAME,
#endif
      RN_PRODUCT_ENV_PREFIX);
}

bool parseAppArgs(int argc, char** argv, const PlatformHooks& platform, AppOptions* o) {
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&](std::string* v) {
      if (i + 1 >= argc) return false;
      *v = argv[++i];
      return true;
    };
    std::string v;
    if (a == "--rom" && next(&v)) o->rom = v;
    else if (a == "--perf-seconds" && next(&v)) o->perfSeconds = std::atof(v.c_str());
    else if (a == "--warmup" && next(&v)) o->warmup = std::atof(v.c_str());
    else if (a == "--stats-log" && next(&v)) o->statsLog = v;
    else if (a == "--frame-log" && next(&v)) o->frameLog = v;
    else if (a == "--session-root" && next(&v)) o->sessionRoot = v;
    else if (a == "--library-root" && next(&v)) o->libraryRoot = v;
    else if (a == "--script" && next(&v)) o->script = v;
    else if (a == "--label" && next(&v)) o->label = v;
    else if (a == "--lang" && next(&v)) o->lang = v;
    else if (a == "--flash" && next(&v)) o->flash = std::atoi(v.c_str());
    else if (a == "--crt") o->crt = 1;
    else if (a == "--no-crt") o->crt = 0;
    else if (a == "--integer-scale" && next(&v)) o->integerScale = std::atoi(v.c_str()) != 0;
    else if (a == "--crt-max-width" && next(&v)) o->crtMaxWidth = std::atoi(v.c_str());
    else if (a == "--crt-fixed") o->crtAdaptive = false;
    else if (a == "--crt-no-build-ahead") o->crtBuildAhead = false;
    else if (a == "--fullscreen") o->fullscreen = 1;
    else if (a == "--windowed") o->fullscreen = 0;
    else if (a == "--vrr") o->vrr = true;
    else if (a == "--inject-input") o->injectInput = true;
    else if (a == "--virtual-pad") o->virtualPad = true;
    else if (a == "--resume") o->resume = true;  // the default since resume.json
    else if (a == "--no-resume") o->resume = false;
    else if (a == "--help" || a == "-h") { printUsage(platform); std::exit(0); }
    else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); printUsage(platform); return false; }
  }
  o->argv.assign(argv, argv + argc);
  return true;
}

int runApp(const AppOptions& opt, const PlatformHooks& platform) {
  App app(platform);
  return app.run(opt);
}

}  // namespace rnl
