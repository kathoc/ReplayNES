// Quick menu model (docs/design/UI_REDESIGN.md): the static menu tree, filtered by the platform's
// features, and the navigation state (stack of pages with their focus, L / R switching, breadcrumb).
// Every frontend draws the same tree; values / enabled states stay in the frontends.
// SPDX-License-Identifier: GPL-2.0-or-later
#include <algorithm>
#include <memory>
#include <deque>
#include <string>
#include <vector>

#include "common.hpp"
#include "replaynes/product.h"
#include "replaynes/replaynes.h"

using namespace rnf;

namespace {

struct ItemDef {
  const char* page;
  const char* id;
  const char* label;
  const char* description;
  const char* icon;
  rnf_menu_item_kind kind;
  const char* target;
  uint32_t features;  // all required (0: always); any-of for the Share tile (see below)
  std::vector<const char*> choices;
};

struct PageDef {
  const char* id;
  const char* title;
  const char* icon;
  rnf_menu_page_kind kind;
  const char* group;
  uint32_t features;
};

struct GroupDef {
  const char* id;
  const char* title;
  const char* icon;
};

constexpr uint32_t F_EXPORT = RNF_MENU_FEATURE_EXPORT, F_STREAM = RNF_MENU_FEATURE_STREAM, F_CRT = RNF_MENU_FEATURE_CRT,
                   F_STEAM = RNF_MENU_FEATURE_STEAM, F_OSK = RNF_MENU_FEATURE_OSK, F_UPDATES = RNF_MENU_FEATURE_UPDATES,
                   F_SLOW_AUDIO = RNF_MENU_FEATURE_SLOW_AUDIO, F_LOW_LATENCY = RNF_MENU_FEATURE_LOW_LATENCY,
                   F_QUIT = RNF_MENU_FEATURE_QUIT, F_TOUCH = RNF_MENU_FEATURE_TOUCH,
                   F_ORIENTATION = RNF_MENU_FEATURE_ORIENTATION,
                   // Only without a touch screen: Touch Controls takes the Keyboard's place, as on the iPhone (the
                   // Controls page stays within RNF_MENU_MAX_ITEMS; keys keep their defaults).
                   F_NO_TOUCH = 1u << 31, F_FULLSCREEN = RNF_MENU_FEATURE_FULLSCREEN,
                   F_UI_SCALE = RNF_MENU_FEATURE_UI_SCALE, F_CORE = RNF_MENU_FEATURE_CORE,
                   F_LAYOUT_TURBO = RNF_MENU_FEATURE_LAYOUT_TURBO, F_BACKGROUND = RNF_MENU_FEATURE_BACKGROUND,
                   F_MOUSE = RNF_MENU_FEATURE_MOUSE, F_IMPORT = RNF_MENU_FEATURE_IMPORT,
                   F_SHARE_LOG = RNF_MENU_FEATURE_SHARE_LOG, F_PADDLE = RNF_MENU_FEATURE_PADDLE;
// The Share page needs one of these.
constexpr uint32_t F_SHARE_ANY = F_EXPORT | F_STREAM;

const GroupDef kGroups[] = {
    {"settings", RNF_L("Settings"), "settings"},
};

const PageDef kPages[] = {
    {"quick", RNF_L("Quick Menu"), "menu-2", RNF_MENU_PAGE_TILES, "", 0},
    {"retry", RNF_L("Retry (menu)"), "history", RNF_MENU_PAGE_TILES, "", 0},
    {"bookmarks", RNF_L("Bookmarks"), "bookmark", RNF_MENU_PAGE_LIST, "", 0},
    {"practice", RNF_L("Practice"), "target", RNF_MENU_PAGE_CARDS, "", 0},
    {"share", RNF_L("Share"), "share", RNF_MENU_PAGE_TILES, "", F_SHARE_ANY},
    {"settings.display", RNF_L("Display (settings page)"), "device-desktop", RNF_MENU_PAGE_SETTINGS, "settings", 0},
    {"settings.controls", RNF_L("Controls"), "device-gamepad", RNF_MENU_PAGE_SETTINGS, "settings", 0},
    {"settings.sound", RNF_L("Sound"), "volume", RNF_MENU_PAGE_SETTINGS, "settings", 0},
    {"settings.play", RNF_L("Play (settings page)"), "player-play", RNF_MENU_PAGE_SETTINGS, "settings", 0},
    {"settings.system", RNF_L("App (settings page)"), "adjustments-horizontal", RNF_MENU_PAGE_SETTINGS, "settings", 0},
    {"display.crt", RNF_L("CRT"), "device-tv-old", RNF_MENU_PAGE_SETTINGS, "", F_CRT},
    {"display.shape", RNF_L("Picture Shape"), "aspect-ratio", RNF_MENU_PAGE_SETTINGS, "", 0},
    {"controls.controller", RNF_L("Controller"), "device-gamepad", RNF_MENU_PAGE_CUSTOM, "", 0},
    {"controls.touch", RNF_L("Touch Controls"), "adjustments", RNF_MENU_PAGE_SETTINGS, "", F_TOUCH},
    {"touch.dpad", RNF_L("D-pad"), "plus", RNF_MENU_PAGE_SETTINGS, "", F_TOUCH},
    {"controls.assign", RNF_L("Button Action"), "list", RNF_MENU_PAGE_LIST, "", 0},
    {"controls.keyboard", RNF_L("Keyboard"), "keyboard", RNF_MENU_PAGE_LIST, "", 0},
    {"controls.turbo_buttons", RNF_L("Buttons"), "device-gamepad", RNF_MENU_PAGE_LIST, "", F_LAYOUT_TURBO},
    {"controls.turbo_page", RNF_L("Turbo"), "bolt", RNF_MENU_PAGE_SETTINGS, "", 0},
    {"controls.detail", RNF_L("Input Details"), "adjustments", RNF_MENU_PAGE_SETTINGS, "", 0},
    {"controls.paddle", RNF_L("Paddle & Trackball"), "target", RNF_MENU_PAGE_SETTINGS, "", F_PADDLE},
    {"controls.paddle_buttons", RNF_L("Paddle Buttons"), "device-gamepad", RNF_MENU_PAGE_LIST, "", F_PADDLE},
    {"system.about", RNF_L("Updates"), "info-circle", RNF_MENU_PAGE_SETTINGS, "", 0},
    {"about.folders", RNF_L("Folders and License"), "folder", RNF_MENU_PAGE_SETTINGS, "", 0},
    {"game", RNF_L("Game"), "device-gamepad-2", RNF_MENU_PAGE_TILES, "", 0},
    {"library.projects", RNF_L("Projects"), "folder", RNF_MENU_PAGE_LIST, "", 0},
};

using K = rnf_menu_item_kind;
constexpr K RESUME = RNF_MENU_ITEM_RESUME, ACTION = RNF_MENU_ITEM_ACTION, PAGE = RNF_MENU_ITEM_PAGE,
            TOGGLE = RNF_MENU_ITEM_TOGGLE, CHOICE = RNF_MENU_ITEM_CHOICE, SLIDER = RNF_MENU_ITEM_SLIDER,
            INFO = RNF_MENU_ITEM_INFO;

// "Japanese" written in Japanese (shown as is, never translated).
#define RNF_JAPANESE_NAME "=\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E"

const std::vector<ItemDef>& items() {
  static const std::vector<ItemDef> v = {
      // Quick Menu: six tiles, one row.
      {"quick", "resume", RNF_L("Resume"), RNF_L("Back to the game"), "player-play", RESUME, "", 0, {}},
      {"quick", "retry", RNF_L("Retry (menu)"), RNF_L("Play again from here, watch the tape, start over"), "history", PAGE,
       "retry", 0, {}},
      {"quick", "practice", RNF_L("Practice"), RNF_L("Repeat a section from A to B (nothing is recorded)"), "target", PAGE,
       "practice", 0, {}},
      {"quick", "share", RNF_L("Share"), RNF_L("Make a video or send the picture to other apps"), "share", PAGE, "share",
       F_SHARE_ANY, {}},
      {"quick", "settings", RNF_L("Settings"), RNF_L("Display, controls, sound, play and app"), "settings", PAGE,
       "settings.display", 0, {}},
      {"quick", "game", RNF_L("Game"), RNF_L("Choose a game, save, reset"), "device-gamepad-2", PAGE, "game", 0, {}},
      // Retry (docs/design/VTR_UX.md: one tape; takes are never shown).
      {"retry", "retry.rerecord", RNF_L("Play from Here"), RNF_L("Play on from this point (the tape continues from here)"),
       "player-play", ACTION, "", 0, {}},
      {"retry", "retry.bookmarks", RNF_L("Bookmarks"), RNF_L("Jump to a moment you marked"), "bookmark", PAGE, "bookmarks", 0, {}},
      {"retry", "retry.playback", RNF_L("Playback (menu)"), RNF_L("Watch the tape without changing it (a game button plays from there)"),
       "eye", TOGGLE, "", 0, {}},
      // The Reset Project confirmation (same as Game > Reset > Reset Project...): keep A/B, backup.
      {"retry", "retry.restart", RNF_L("Start Over"), RNF_L("Erase the tape and play again from power-on"),
       "player-skip-back", ACTION, "", 0, {}},
      // Share.
      {"share", "share.export", RNF_L("Make Video"), RNF_L("Turn the tape into a video file"), "movie", ACTION, "",
       F_EXPORT, {}},
      {"share", "share.stream", RNF_L("Stream Output"), RNF_L("Send the picture to OBS and other apps"), "broadcast", TOGGLE,
       "", F_STREAM, {}},
      // Settings (docs/design/UI_REDESIGN.md "Settings", 2026-11-03): five pages by purpose - Display, Controls,
      // Sound, Play, App - so a setting's place follows from what it does (docs/reviews/settings-menu-ia-1.md).
      // Settings: Display (how the picture looks and how large it is).
      {"settings.display", "display.size", RNF_L("Size"), RNF_L("Integer: sharp pixels · FILL: as large as the screen"),
       "maximize", CHOICE, "", 0, {RNF_L("Integer"), RNF_L("FILL")}},
      {"settings.display", "system.fullscreen", RNF_L("Full Screen"), RNF_L("Use the whole screen"), "maximize", TOGGLE, "",
       F_FULLSCREEN, {}},
      {"settings.display", "display.shape", RNF_L("Picture Shape"),
#if RN_PRODUCT_OVERSCAN_CROP
       RNF_L("8:7 pixels, hide the edges, blurred sides"),
#elif RN_PRODUCT_NES
       RNF_L("8:7 pixels, blurred sides"),
#else
       RNF_L("Blurred sides"),
#endif
       "aspect-ratio", PAGE,
       "display.shape", 0, {}},
      {"settings.display", "display.crt_detail", RNF_L("CRT"), RNF_L("Looks like a CRT TV: scanlines, afterglow, signal"),
       "device-tv-old", PAGE, "display.crt", F_CRT, {}},
#if RN_PRODUCT_FLASH_FILTER
      {"settings.display", "display.flash", RNF_L("Reduce Flashing"), RNF_L("Dims hard full-screen flashes (photosensitivity)"),
       "bolt-off", CHOICE, "", 0, {RNF_L("Off"), RNF_L("Low"), RNF_L("Standard"), RNF_L("High")}},
#endif
      {"settings.display", "system.ui_scale", RNF_L("UI Size"), RNF_L("Size of menus and text"), "text-size", SLIDER, "",
       F_UI_SCALE, {}},
      // Display > Picture Shape.
#if RN_PRODUCT_NES  // without the NES every game takes its own pixel aspect (gamePixelAspect)
      {"display.shape", "display.par87", RNF_L("8:7 Pixels"), RNF_L("The pixel shape of a CRT TV"), "aspect-ratio", TOGGLE,
       "", 0, {}},
#endif
#if RN_PRODUCT_OVERSCAN_CROP
      {"display.shape", "display.overscan", RNF_L("Hide Edges"), RNF_L("Hides 8 pixels on each side, like a TV"),
       "crop", TOGGLE, "", 0, {}},
#endif
      {"display.shape", "display.backdrop", RNF_L("Blurred Sides"),
       RNF_L("The empty sides show the game enlarged and dimmed: sharp or blurred"), "photo", CHOICE, "", 0,
       {RNF_L("None"), RNF_L("Sharp"), RNF_L("Low"), RNF_L("Medium"), RNF_L("High")}},
      // Display > CRT: on / off first, then its details (Y: back to the defaults, ui_menu.cpp).
      {"display.crt", "display.crt", RNF_L("CRT"), RNF_L("Looks like a CRT TV (display only)"), "device-tv-old", TOGGLE,
       "", F_CRT, {}},
      {"display.crt", "crt.lines", RNF_L("Scanlines"), RNF_L("240 = standard; fewer lines is an experiment"), "line-scan", SLIDER,
       "", F_CRT, {}},
      {"display.crt", "crt.antenna", RNF_L("Signal"), RNF_L("Antenna signal strength (weaker = noisier)"), "antenna", SLIDER,
       "", F_CRT, {}},
      {"display.crt", "crt.beam", RNF_L("Beam Growth"), RNF_L("Bright lines get thicker"), "line-height", TOGGLE, "", F_CRT, {}},
      {"display.crt", "crt.persistence", RNF_L("Afterglow"), RNF_L("Phosphor persistence"), "sun-low", TOGGLE, "", F_CRT, {}},
      {"display.crt", "crt.supply", RNF_L("Power Sag"), RNF_L("Bright screens widen and dim the picture"), "bolt", TOGGLE, "",
       F_CRT, {}},
      // Settings: Controls (the devices and what their buttons do).
      {"settings.controls", "controls.controller", RNF_L("Controller"), RNF_L("See and change what each button does"),
       "device-gamepad", PAGE, "controls.controller", 0, {}},
      {"settings.controls", "controls.keyboard", RNF_L("Keyboard"), RNF_L("Keys for the game and the hotkeys"), "keyboard",
       PAGE, "controls.keyboard", F_NO_TOUCH, {}},
      // Controls > Touch Controls: the iPhone's settings of the on-screen controller (docs/design/TOUCH_ANDROID.md), in
      // the Keyboard's place.
      {"settings.controls", "controls.touch", RNF_L("Touch Controls"),
       RNF_L("D-pad size and follow, opacity, turbo buttons and vibration of the on-screen controls"), "adjustments", PAGE,
       "controls.touch", F_TOUCH, {}},
      {"settings.controls", "controls.confirm", RNF_L("Confirm Button"), RNF_L("Which button confirms in menus (the other goes back)"),
       "circle-check", CHOICE, "", 0, {RNF_L("East Confirms"), RNF_L("South Confirms")}},
      {"settings.controls", "controls.turbo_page", RNF_L("Turbo"), RNF_L("How fast turbo buttons repeat"), "bolt", PAGE,
       "controls.turbo_page", 0, {}},
      {"settings.controls", "controls.detail", RNF_L("Input Details"),
       RNF_L("Opposite directions, stick, button positions, reset"), "adjustments", PAGE, "controls.detail", 0, {}},
      // Controls > Paddle & Trackball: the TAITO controller's speeds and buttons (rnf_paddle).
      {"settings.controls", "controls.paddle", RNF_L("Paddle & Trackball"),
       RNF_L("Speeds and buttons of the TAITO Paddle & Trackball"), "target", PAGE, "controls.paddle", F_PADDLE, {}},
      {"controls.paddle", "paddle.speed", RNF_L("Paddle Speed"), RNF_L("How far a turn of the paddle moves"),
       "arrows-horizontal", SLIDER, "", F_PADDLE, {}},
      {"controls.paddle", "paddle.ball_speed", RNF_L("Trackball Speed"), RNF_L("How far a roll of the trackball moves"),
       "target", SLIDER, "", F_PADDLE, {}},
      {"controls.paddle", "paddle.buttons", RNF_L("Buttons"), RNF_L("What each of its buttons does"), "device-gamepad",
       PAGE, "controls.paddle_buttons", F_PADDLE, {}},
      {"controls.touch", "touch.opacity", RNF_L("Opacity"), RNF_L("How visible the on-screen controls are"), "eye", SLIDER, "",
       F_TOUCH, {}},
      {"controls.touch", "touch.dpad", RNF_L("D-pad"), RNF_L("Size, follow and directions of the on-screen D-pad"), "plus", PAGE,
       "touch.dpad", F_TOUCH, {}},
      {"controls.touch", "touch.turbo", RNF_L("Turbo Buttons"), RNF_L("Show AA / BB (Turbo A / Turbo B) up-left of A / B"), "bolt",
       TOGGLE, "", F_TOUCH, {}},
      {"controls.touch", "touch.vibration", RNF_L("Vibration"), RNF_L("A short vibration when a button is pressed"), "antenna", TOGGLE,
       "", F_TOUCH, {}},
      {"controls.touch", "touch.hide_with_pad", RNF_L("Hide With Controller"),
       RNF_L("Hide the on-screen controls while a controller is connected"), "device-gamepad", TOGGLE, "", F_TOUCH, {}},
      {"touch.dpad", "touch.dpad_size", RNF_L("Size"), RNF_L("Size of the on-screen D-pad"), "plus", SLIDER, "", F_TOUCH, {}},
      {"touch.dpad", "touch.follow_y", RNF_L("Follow Up / Down"), RNF_L("How fast the D-pad follows your thumb up and down"),
       "arrows-diff", SLIDER, "", F_TOUCH, {}},
      {"touch.dpad", "touch.follow_x", RNF_L("Follow Left / Right"), RNF_L("How fast the D-pad follows your thumb left and right"),
       "arrows-horizontal", SLIDER, "", F_TOUCH, {}},
      {"touch.dpad", "touch.ways", RNF_L("D-pad Directions"), RNF_L("4-way ignores diagonals (remembered per game)"), "arrows-diff",
       CHOICE, "", F_TOUCH, {"8", "4"}},
      // Controls > Turbo: the same page for every game; another core's game adds the per-button timing.
      {"controls.turbo_page", "controls.turbo", RNF_L("Turbo Speed"), RNF_L("Presses per second"), "bolt", SLIDER, "", 0, {}},
      {"controls.turbo_page", "controls.turbo_duty", RNF_L("Turbo Press Length"), RNF_L("Frames each turbo press is held"), "clock", SLIDER, "", 0, {}},
      {"controls.turbo_page", "controls.turbo_buttons", RNF_L("Buttons"), RNF_L("Per-button turbo timing"), "device-gamepad", PAGE,
       "controls.turbo_buttons", F_LAYOUT_TURBO, {}},
      // Controls > Input Details (the devices' fine adjustments; ABXY Button Positions is not under Controller, so
      // Reset Controls never changes it: docs/design/FACE_CHECK.md).
      {"controls.detail", "controls.socd", RNF_L("Opposite Directions"), RNF_L("← and → (or ↑ and ↓) pressed together"),
       "arrows-diff", CHOICE, "", 0, {RNF_L("Neutral"), RNF_L("Last Wins"), RNF_L("Both")}},
      {"controls.detail", "controls.stick", RNF_L("Stick Threshold"), RNF_L("How far the stick moves before it counts"),
       "device-gamepad-3", SLIDER, "", 0, {}},
      {"controls.detail", "controls.mouse", RNF_L("Mouse"), RNF_L("The mouse moves the sticks, dials and levers of games with analog controls"),
       "target", TOGGLE, "", F_MOUSE, {}},
      {"controls.detail", "controls.osk", RNF_L("On-screen Keyboard"), RNF_L("For names and search: Steam’s or the built-in one"),
       "keyboard", CHOICE, "", F_OSK, {RNF_L("Automatic"), RNF_L("Built-in"), "=Steam"}},
      {"controls.detail", "controls.faces", RNF_L("ABXY Button Positions"),
       RNF_L("Match the hints to where the connected controllers' buttons are"), "device-gamepad", ACTION, "", 0, {}},
      {"controls.detail", "controls.reset", RNF_L("Reset Controls"), RNF_L("Every key and button back to the defaults"),
       "restore", ACTION, "", 0, {}},
      // Settings: Sound.
      {"settings.sound", "sound.volume", RNF_L("Volume"), RNF_L("Game sound volume"), "volume", SLIDER, "", 0, {}},
      {"settings.sound", "sound.slow", RNF_L("Sound in Slow Motion"), RNF_L("Play the sound at half speed in slow motion"),
       "volume-2", TOGGLE, "", F_SLOW_AUDIO, {}},
      {"settings.sound", "sound.low_latency", RNF_L("Low Latency"), RNF_L("A smaller sound buffer (may crackle)"), "bolt",
       TOGGLE, "", F_LOW_LATENCY, {}},
      // Settings: Play (pausing, rewinding, resuming, saving).
      {"settings.play", "controls.rewind_pause", RNF_L("Pause After Rewind"), RNF_L("Pause when rewind / fast-forward is released"),
       "player-pause", TOGGLE, "", 0, {}},
      {"settings.play", "controls.dpad_paused", RNF_L("D-pad While Paused"), RNF_L("← / → step one frame while paused"),
       "arrows-horizontal", TOGGLE, "", 0, {}},
      {"settings.play", "system.resume_countdown", RNF_L("Countdown"),
       RNF_L("Before play resumes after a pause, and before each practice run (1: the ring alone)"), "player-play", CHOICE,
       "", 0, {"=3", "=1", RNF_L("None")}},
      {"settings.play", "display.vtr", RNF_L("VTR Effect"), RNF_L("Videotape-style noise while rewinding (display only)"),
       "rewind-backward-5", TOGGLE, "", 0, {}},
      {"settings.play", "system.autosave", RNF_L("Autosave"), RNF_L("How often the recording is saved"), "device-floppy",
       CHOICE, "", 0, {RNF_L("2 s"), RNF_L("3 s"), RNF_L("5 s"), RNF_L("10 s"), RNF_L("30 s")}},
#if RN_PRODUCT_FOCUS_PAUSE
      {"settings.play", "system.background", RNF_L("Play in the Background"),
       RNF_L("Keep playing and take the controllers while another window is in front"), "player-play", TOGGLE, "",
       F_BACKGROUND, {}},
#endif
      // Settings: App (the application itself: language, updates, folders).
      {"settings.system", "system.language", RNF_L("Language"), RNF_L("Automatic follows the system language"), "language",
       CHOICE, "", 0, {RNF_L("Automatic"), RNF_JAPANESE_NAME, "=English"}},
      {"settings.system", "system.core", RNF_L("Core"), RNF_L("Applies to the next new game; existing recordings keep their core"),
       "device-gamepad-2", CHOICE, "", F_CORE, {"=Nestopia", "=ReplayNEScore"}},
      {"settings.system", "system.screensaver", RNF_L("Screensaver"),
       RNF_L("Game demos after a time without input (nothing is recorded)"), "device-tv-old", CHOICE, "", 0,
       {RNF_L("Off"), RNF_L("1 min"), RNF_L("3 min"), RNF_L("5 min"), RNF_L("10 min"), RNF_L("30 min")}},
      {"settings.system", "system.about", RNF_L("Updates"), RNF_L("Version and updates"), "info-circle",
       PAGE, "system.about", 0, {}},
      {"settings.system", "about.folders", RNF_L("Folders and License"), RNF_L("ROM and project folders, license"),
       "folder", PAGE, "about.folders", 0, {}},
      {"settings.system", "system.orientation", RNF_L("Screen Orientation"),
       RNF_L("Automatic turns with the device (and its rotation lock)"), "device-desktop", CHOICE, "", F_ORIENTATION,
       {RNF_L("Automatic"), RNF_L("Landscape"), RNF_L("Portrait")}},
      {"settings.system", "system.quit", RNF_L("Quit"), RNF_L("Close ReplayNES (where you are is kept)"), "power", ACTION, "",
       F_QUIT, {}},
      // App > Updates: the version and the in-app updates (status, check, update, automatic), Add to Steam.
      {"system.about", "about.version", RNF_L("Version"), "", "info-circle", INFO, "", 0, {}},
      {"system.about", "updates.status", RNF_L("Status"), "", "circle-check", INFO, "", F_UPDATES, {}},
      {"system.about", "updates.check", RNF_L("Check Now"), RNF_L("Look for a new version now"), "refresh", ACTION, "",
       F_UPDATES, {}},
      {"system.about", "updates.apply", RNF_L("Update"), RNF_L("Install the new version"), "download", ACTION, "",
       F_UPDATES, {}},
      {"system.about", "updates.auto", RNF_L("Check Automatically"), RNF_L("Look for updates in the background"),
       "clock", TOGGLE, "", F_UPDATES, {}},
      {"system.about", "system.steam", RNF_L("Add to Steam"), RNF_L("Adds ReplayNES to the Steam library (close Steam first)"),
       "brand-steam", ACTION, "", F_STEAM, {}},
      // App > Folders and License.
      {"about.folders", "about.add_roms", RNF_L("Add ROMs"), RNF_L("Choose ROM files to copy into the ROM folder"),
       "file-plus", ACTION, "", F_IMPORT, {}},
      {"about.folders", "about.roms", RNF_L("ROM Folder"), RN_PRODUCT_NES ? RNF_L("Put .nes files here") : RNF_L("Put ROM zips here (FinalBurn Neo set names)"), "folder", ACTION, "", 0, {}},
      {"about.folders", "about.projects", RNF_L("Projects Folder"), RNF_L("Your recordings are saved here"), "folder", ACTION,
       "", 0, {}},
      {"about.folders", "about.share_log", RNF_L("Share Log"), RNF_L("Send the app's log to the developer (to find a problem)"),
       "share", ACTION, "", F_SHARE_LOG, {}},
      {"about.folders", "about.license", RNF_L("License"), RNF_L("Free software (GPL-2.0-or-later)"), "license", INFO, "", 0, {}},
      // Game.
      {"game", "game.library", RNF_L("Choose Game"), RNF_L("Back to the game library"), "layout-grid", ACTION, "", 0, {}},
      {"game", "game.save", RNF_L("Save"), RNF_L("Save the project now"), "device-floppy", ACTION, "", 0, {}},
      {"game", "game.save_as", RNF_L("Save As"), RNF_L("Save under a new name"), "file-plus", ACTION, "", 0, {}},
      {"game", "game.open", RNF_L("Open Project"), RNF_L("Open a saved project"), "folder-open", ACTION, "", 0, {}},
      {"game", "game.reset", RNF_L("Reset"), RNF_L("Soft reset, power cycle or start over"), "refresh", ACTION, "", 0, {}},
  };
  return v;
}

bool featureOK(uint32_t need, uint32_t have) {
  if (need & F_NO_TOUCH) {
    if (have & F_TOUCH) return false;
    need &= ~F_NO_TOUCH;
  }
  if (need == 0) return true;
  if (need == F_SHARE_ANY) return (have & F_SHARE_ANY) != 0;
  return (need & have) == need;
}

struct Item {
  const ItemDef* def;
};

struct Page {
  const PageDef* def;
  std::vector<Item> items;
  size_t count = 0;  // LIST / CARDS
};

struct Level {
  size_t page;
  size_t focus;
};

const GroupDef* groupOf(const char* id) {
  if (!id || !*id) return nullptr;
  for (const GroupDef& g : kGroups)
    if (std::strcmp(g.id, id) == 0) return &g;
  return nullptr;
}

}  // namespace

struct rnf_menu {
  std::deque<std::string> ownedText;
  std::deque<ItemDef> ownedItems;
  std::deque<PageDef> ownedPages;
  std::vector<Page> pages;
  std::vector<Level> stack;

  int find(const char* id) const {
    if (!id) return -1;
    for (size_t i = 0; i < pages.size(); ++i)
      if (std::strcmp(pages[i].def->id, id) == 0) return int(i);
    return -1;
  }
  size_t count(size_t p) const {
    const Page& pg = pages[p];
    rnf_menu_page_kind k = pg.def->kind;
    return k == RNF_MENU_PAGE_LIST || k == RNF_MENU_PAGE_CARDS ? pg.count : pg.items.size();
  }
  int columns(size_t p) const {
    switch (pages[p].def->kind) {
      case RNF_MENU_PAGE_TILES: return int(std::max<size_t>(1, pages[p].items.size()));
      case RNF_MENU_PAGE_CARDS: return 4;
      default: return 1;
    }
  }
  Level* top() { return stack.empty() ? nullptr : &stack.back(); }
  const Level* top() const { return stack.empty() ? nullptr : &stack.back(); }
};

namespace {

rnf_menu_event pushPage(rnf_menu* m, int p) {
  if (p < 0 || m->stack.size() >= RNF_MENU_MAX_DEPTH) return RNF_MENU_EVENT_NONE;
  m->stack.push_back({size_t(p), 0});
  return RNF_MENU_EVENT_PUSHED;
}

}  // namespace

namespace {
struct Crumb {
  rnf_menu_crumb c;
  size_t level;       // stack level it stands for
  const char* group;  // a group's title: the group id, else nullptr
};
std::vector<Crumb> crumbsOf(const rnf_menu* m) {
  std::vector<Crumb> v;
  // The Quick Menu itself is the root nobody needs to see; another root (the library's Settings)
  // is shown.
  size_t from = 0;
  if (!m->stack.empty() && std::strcmp(m->pages[m->stack[0].page].def->id, "quick") == 0) from = 1;
  const char* lastGroup = "";
  for (size_t i = from; i < m->stack.size(); ++i) {
    const PageDef* d = m->pages[m->stack[i].page].def;
    if (const GroupDef* g = groupOf(d->group); g && std::strcmp(lastGroup, d->group) != 0)
      v.push_back({{g->title, g->icon}, i, d->group});
    lastGroup = d->group;
    v.push_back({{d->title, d->icon}, i, nullptr});
  }
  return v;
}
}  // namespace

extern "C" {

size_t rnf_product_core_count(void) {
  size_t count = 0;
  if (RN_PRODUCT_NES && rn_core_available(RN_CORE_NESTOPIA)) ++count;
  if (RN_PRODUCT_NES && rn_core_available(RN_CORE_REPLAYNESCORE)) ++count;
  if (rn_core_available(RN_CORE_EXTERNAL)) ++count;
  return count;
}

const char* rnf_product_core_id(size_t index) {
  if (RN_PRODUCT_NES && rn_core_available(RN_CORE_NESTOPIA)) {
    if (index == 0) return "nestopia";
    --index;
  }
  if (RN_PRODUCT_NES && rn_core_available(RN_CORE_REPLAYNESCORE)) {
    if (index == 0) return "replaynescore";
    --index;
  }
  return index == 0 && rn_core_available(RN_CORE_EXTERNAL) ? "external" : nullptr;
}

rnf_menu* rnf_menu_new(uint32_t features) {
  RNF_GUARD_BEGIN
  if (rnf_product_core_count() <= 1) features &= ~uint32_t(RNF_MENU_FEATURE_CORE);
  auto m = std::make_unique<rnf_menu>();
  for (const PageDef& d : kPages) {
    if (!featureOK(d.features, features)) continue;
    Page p;
    p.def = &d;
    if (d.kind == RNF_MENU_PAGE_CARDS) p.count = RNF_MENU_MAX_CARDS;
    for (const ItemDef& it : items()) {
      // The tree is the table's (no item moves between pages by feature).
      if (std::strcmp(it.page, d.id) != 0 || !featureOK(it.features, features)) continue;
      p.items.push_back({&it});
    }
    m->pages.push_back(std::move(p));
  }
  auto text = [&](std::string value) { m->ownedText.push_back(std::move(value)); return m->ownedText.back().c_str(); };
  const int buttonList = m->find("controls.turbo_buttons");
  for (size_t i = 0; buttonList >= 0 && i < rnf_input_button_count(); ++i) {
    const char* button = rnf_input_button_id(i);
    char* raw = rnf_input_action_label(button);
    std::string label = raw ? raw : button;
    rnf_string_free(raw);
    if (button[0] == 'p' && button[1] >= '1' && button[1] <= '4' && button[2] == '.')
      label = trf(RNF_L("%lldP %@"), {argI(button[1] - '0'), argS(label)});
    std::string id = "controls.button_turbo." + std::to_string(i);
    const char* pageId = text(id);
    m->ownedPages.push_back({pageId, text("=" + label), "bolt", RNF_MENU_PAGE_SETTINGS, "", 0});
    Page child;
    child.def = &m->ownedPages.back();
    m->ownedItems.push_back({pageId, text(id + ".mode"), RNF_L("Turbo timing"), RNF_L("Use global or custom timing"), "bolt", CHOICE, "", 0, {RNF_L("Global"), RNF_L("Custom")}});
    child.items.push_back({&m->ownedItems.back()});
    m->ownedItems.push_back({pageId, text(id + ".period"), RNF_L("Period"), RNF_L("Frames per turbo cycle"), "clock", SLIDER, "", 0, {}});
    child.items.push_back({&m->ownedItems.back()});
    m->ownedItems.push_back({pageId, text(id + ".duty"), RNF_L("Press Length"), RNF_L("Frames held per cycle"), "clock", SLIDER, "", 0, {}});
    child.items.push_back({&m->ownedItems.back()});
    m->pages.push_back(std::move(child));
    m->ownedItems.push_back({"controls.turbo_buttons", pageId, text("=" + label), RNF_L("Per-button turbo timing"), "bolt", PAGE, pageId, 0, {}});
    m->pages[size_t(buttonList)].items.push_back({&m->ownedItems.back()});
    ++m->pages[size_t(buttonList)].count;
  }
  // Items opening pages left out by the features are left out too.
  for (Page& p : m->pages)
    p.items.erase(std::remove_if(p.items.begin(), p.items.end(),
                                 [&](const Item& i) { return i.def->kind == PAGE && m->find(i.def->target) < 0; }),
                  p.items.end());
  return m.release();
  RNF_GUARD_END(nullptr)
}

void rnf_menu_free(rnf_menu* m) { delete m; }

size_t rnf_menu_page_count(const rnf_menu* m) { return m ? m->pages.size() : 0; }

int rnf_menu_page_get(const rnf_menu* m, size_t page, rnf_menu_page_info* out) {
  if (!m || page >= m->pages.size() || !out) return 0;
  const PageDef* d = m->pages[page].def;
  out->id = d->id;
  out->title = d->title;
  out->icon = d->icon;
  out->kind = d->kind;
  out->columns = m->columns(page);
  out->count = m->count(page);
  out->group = d->group;
  return 1;
}

int rnf_menu_page_find(const rnf_menu* m, const char* id) { return m ? m->find(id) : -1; }

int rnf_menu_item_get(const rnf_menu* m, size_t page, size_t item, rnf_menu_item_info* out) {
  if (!m || page >= m->pages.size() || item >= m->pages[page].items.size() || !out) return 0;
  const ItemDef* d = m->pages[page].items[item].def;
  out->id = d->id;
  out->label = d->label;
  out->description = d->description;
  out->icon = d->icon;
  out->kind = d->kind;
  out->target = d->target;
  out->choice_count = std::strcmp(d->id, "system.core") == 0 ? rnf_product_core_count() : d->choices.size();
  return 1;
}

int rnf_menu_item_find(const rnf_menu* m, size_t page, const char* id) {
  if (!m || page >= m->pages.size() || !id) return -1;
  const auto& v = m->pages[page].items;
  for (size_t i = 0; i < v.size(); ++i)
    if (std::strcmp(v[i].def->id, id) == 0) return int(i);
  return -1;
}

const char* rnf_menu_item_choice(const rnf_menu* m, size_t page, size_t item, size_t choice) {
  if (!m || page >= m->pages.size() || item >= m->pages[page].items.size()) return nullptr;
  const ItemDef* d = m->pages[page].items[item].def;
  if (std::strcmp(d->id, "system.core") == 0) {
    const char* id = rnf_product_core_id(choice);
    if (!id) return nullptr;
    return std::strcmp(id, "nestopia") == 0 ? "=Nestopia" : std::strcmp(id, "replaynescore") == 0 ? "=ReplayNEScore" : "=External";
  }
  return choice < d->choices.size() ? d->choices[choice] : nullptr;
}

void rnf_menu_set_count(rnf_menu* m, size_t page, size_t count) {
  if (!m || page >= m->pages.size()) return;
  Page& p = m->pages[page];
  if (p.def->kind != RNF_MENU_PAGE_LIST && p.def->kind != RNF_MENU_PAGE_CARDS) return;
  if (p.def->kind == RNF_MENU_PAGE_CARDS) count = std::min<size_t>(count, RNF_MENU_MAX_CARDS);
  p.count = count;
  for (Level& l : m->stack)
    if (l.page == page && l.focus >= std::max<size_t>(1, count)) l.focus = count ? count - 1 : 0;
}

int rnf_menu_open(rnf_menu* m, const char* root) {
  if (!m) return 0;
  int p = m->find(root ? root : "quick");
  if (p < 0) return 0;
  m->stack.clear();
  m->stack.push_back({size_t(p), 0});
  return 1;
}

void rnf_menu_close(rnf_menu* m) {
  if (m) m->stack.clear();
}

size_t rnf_menu_depth(const rnf_menu* m) { return m ? m->stack.size() : 0; }
size_t rnf_menu_level_page(const rnf_menu* m, size_t level) {
  return m && level < m->stack.size() ? m->stack[level].page : 0;
}
size_t rnf_menu_current(const rnf_menu* m) { return m && m->top() ? m->top()->page : 0; }
size_t rnf_menu_focus(const rnf_menu* m) { return m && m->top() ? m->top()->focus : 0; }

void rnf_menu_set_focus(rnf_menu* m, size_t item) {
  if (!m || !m->top()) return;
  size_t n = m->count(m->top()->page);
  m->top()->focus = n ? std::min(item, n - 1) : 0;
}

size_t rnf_menu_sheet(const rnf_menu* m) {
  if (!m || !m->top() || m->pages[m->top()->page].def->kind != RNF_MENU_PAGE_LIST) return 0;
  return m->top()->focus / RNF_MENU_MAX_ITEMS;
}

size_t rnf_menu_sheet_count(const rnf_menu* m) {
  if (!m || !m->top() || m->pages[m->top()->page].def->kind != RNF_MENU_PAGE_LIST) return 1;
  size_t n = m->count(m->top()->page);
  return std::max<size_t>(1, (n + RNF_MENU_MAX_ITEMS - 1) / RNF_MENU_MAX_ITEMS);
}

rnf_menu_event rnf_menu_move(rnf_menu* m, int dx, int dy, int* adjust_dir) {
  if (adjust_dir) *adjust_dir = 0;
  if (!m || !m->top() || (dx == 0 && dy == 0)) return RNF_MENU_EVENT_NONE;
  Level& l = *m->top();
  const Page& p = m->pages[l.page];
  size_t n = m->count(l.page);
  auto adjust = [&](int d) {
    if (adjust_dir) *adjust_dir = d;
    return RNF_MENU_EVENT_ADJUST;
  };
  switch (p.def->kind) {
    case RNF_MENU_PAGE_CUSTOM: return RNF_MENU_EVENT_NONE;
    case RNF_MENU_PAGE_SETTINGS:
      if (dx != 0) {
        if (l.focus >= n) return RNF_MENU_EVENT_NONE;
        K k = p.items[l.focus].def->kind;
        if (k == TOGGLE || k == CHOICE || k == SLIDER) return adjust(dx < 0 ? -1 : 1);
        return RNF_MENU_EVENT_NONE;
      }
      [[fallthrough]];
    case RNF_MENU_PAGE_LIST: {
      if (dx != 0) return n ? adjust(dx < 0 ? -1 : 1) : RNF_MENU_EVENT_NONE;
      if (n == 0) return RNF_MENU_EVENT_NONE;
      if (dy < 0 && l.focus > 0) { --l.focus; return RNF_MENU_EVENT_MOVED; }
      if (dy > 0 && l.focus + 1 < n) { ++l.focus; return RNF_MENU_EVENT_MOVED; }
      return RNF_MENU_EVENT_NONE;
    }
    case RNF_MENU_PAGE_TILES:
    case RNF_MENU_PAGE_CARDS: {
      if (n == 0) return RNF_MENU_EVENT_NONE;
      size_t cols = size_t(m->columns(l.page));
      size_t row = l.focus / cols, col = l.focus % cols, rows = (n + cols - 1) / cols;
      if (dx < 0 && col > 0) --col;
      else if (dx > 0 && col + 1 < cols && row * cols + col + 1 < n) ++col;
      else if (dy < 0 && row > 0) --row;
      else if (dy > 0 && row + 1 < rows) ++row;
      else return RNF_MENU_EVENT_NONE;
      size_t f = std::min(row * cols + col, n - 1);
      if (f == l.focus) return RNF_MENU_EVENT_NONE;
      l.focus = f;
      return RNF_MENU_EVENT_MOVED;
    }
  }
  return RNF_MENU_EVENT_NONE;
}

rnf_menu_event rnf_menu_confirm(rnf_menu* m) {
  if (!m || !m->top()) return RNF_MENU_EVENT_NONE;
  Level& l = *m->top();
  const Page& p = m->pages[l.page];
  rnf_menu_page_kind k = p.def->kind;
  if (k == RNF_MENU_PAGE_LIST || k == RNF_MENU_PAGE_CARDS || k == RNF_MENU_PAGE_CUSTOM)
    return m->count(l.page) > 0 || k == RNF_MENU_PAGE_CUSTOM ? RNF_MENU_EVENT_ACTIVATE : RNF_MENU_EVENT_NONE;
  if (l.focus >= p.items.size()) return RNF_MENU_EVENT_NONE;
  const ItemDef* d = p.items[l.focus].def;
  switch (d->kind) {
    case RESUME: return RNF_MENU_EVENT_CLOSE;
    case PAGE: return pushPage(m, m->find(d->target));
    case INFO: return RNF_MENU_EVENT_NONE;
    default: return RNF_MENU_EVENT_ACTIVATE;
  }
}

rnf_menu_event rnf_menu_back(rnf_menu* m) {
  if (!m || m->stack.empty()) return RNF_MENU_EVENT_NONE;
  if (m->stack.size() == 1) return RNF_MENU_EVENT_CLOSE;
  m->stack.pop_back();
  return RNF_MENU_EVENT_POPPED;
}

rnf_menu_event rnf_menu_switch(rnf_menu* m, int dir) {
  if (!m || !m->top() || dir == 0) return RNF_MENU_EVENT_NONE;
  Level& l = *m->top();
  const PageDef* d = m->pages[l.page].def;
  if (d->group && *d->group) {
    std::vector<size_t> sib;
    for (size_t i = 0; i < m->pages.size(); ++i)
      if (std::strcmp(m->pages[i].def->group, d->group) == 0) sib.push_back(i);
    if (sib.size() < 2) return RNF_MENU_EVENT_NONE;
    size_t at = size_t(std::find(sib.begin(), sib.end(), l.page) - sib.begin());
    at = (at + sib.size() + (dir < 0 ? sib.size() - 1 : 1)) % sib.size();
    l.page = sib[at];
    l.focus = 0;
    return RNF_MENU_EVENT_SWITCHED;
  }
  if (d->kind == RNF_MENU_PAGE_LIST) {
    size_t sheets = rnf_menu_sheet_count(m);
    if (sheets < 2) return RNF_MENU_EVENT_NONE;
    size_t s = (l.focus / RNF_MENU_MAX_ITEMS + sheets + (dir < 0 ? sheets - 1 : 1)) % sheets;
    l.focus = std::min(s * RNF_MENU_MAX_ITEMS, m->count(l.page) - 1);
    return RNF_MENU_EVENT_SWITCHED;
  }
  return RNF_MENU_EVENT_NONE;
}

rnf_menu_event rnf_menu_push(rnf_menu* m, const char* id) {
  if (!m) return RNF_MENU_EVENT_NONE;
  int p = m->find(id);
  if (p < 0) return RNF_MENU_EVENT_NONE;
  if (m->stack.empty()) return rnf_menu_open(m, id) ? RNF_MENU_EVENT_PUSHED : RNF_MENU_EVENT_NONE;
  return pushPage(m, p);
}


size_t rnf_menu_breadcrumb(const rnf_menu* m, rnf_menu_crumb* out, size_t cap) {
  if (!m) return 0;
  std::vector<Crumb> v = crumbsOf(m);
  for (size_t i = 0; out && i < v.size() && i < cap; ++i) out[i] = v[i].c;
  return v.size();
}

rnf_menu_event rnf_menu_crumb_select(rnf_menu* m, size_t crumb) {
  if (!m || m->stack.empty()) return RNF_MENU_EVENT_NONE;
  std::vector<Crumb> v = crumbsOf(m);
  if (crumb + 1 >= v.size()) return RNF_MENU_EVENT_NONE;  // out of range, or the current page
  const Crumb& c = v[crumb];
  bool popped = c.level + 1 < m->stack.size();
  m->stack.resize(c.level + 1);
  if (c.group) {
    for (size_t i = 0; i < m->pages.size(); ++i) {
      if (std::strcmp(m->pages[i].def->group, c.group) != 0) continue;
      Level& l = m->stack.back();
      if (l.page == i) break;  // already the group's first page
      l.page = i;
      l.focus = 0;
      return popped ? RNF_MENU_EVENT_POPPED : RNF_MENU_EVENT_SWITCHED;
    }
  }
  return popped ? RNF_MENU_EVENT_POPPED : RNF_MENU_EVENT_NONE;
}

const char* rnf_menu_text(const char* key) {
  if (!key) return "";
  if (key[0] == '=') return key + 1;
  return rnf_l10n_lookup(key);
}

}  // extern "C"
