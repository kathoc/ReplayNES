// Frontend core: input catalog, default bindings, layout migrations, positional face buttons
// (GameController by family + glyph, SDL3, XInput), display names and the diagram geometry /
// assignment summaries. Ported from the macOS ControllerLayoutTests / PlaybackLogicTests.
#include <algorithm>
#include <cmath>
#include <map>
#include <iomanip>
#include <locale>
#include <sstream>
#include <set>

#include "support/FrontendTestUtil.h"
#include "support/rn_test.h"

using namespace rnft;

namespace {

Plan plan(void (*fn)(const rnf_binding*, size_t, rnf_list**, rnf_list**), const Pairs& c) {
  Bindings b{c};
  auto v = b.view();
  rnf_list *u = nullptr, *n = nullptr;
  fn(v.data(), v.size(), &u, &n);
  return {listPairs(u), listPairs(n)};
}

Plan resetPlan(const Pairs& c, int slot) {
  Bindings b{c};
  auto v = b.view();
  rnf_list *u = nullptr, *n = nullptr;
  rnf_input_controller_reset_plan(v.data(), v.size(), slot, &u, &n);
  return {listPairs(u), listPairs(n)};
}

std::map<std::string, int> gcPositions(const char* category, const char* vendor = nullptr,
                                       std::vector<const char*> symbols = {nullptr, nullptr, nullptr, nullptr}) {
  int pos[4];
  rnf_gc_face_positions(category, vendor, symbols.data(), pos);
  return {{"buttonA", pos[0]}, {"buttonB", pos[1]}, {"buttonX", pos[2]}, {"buttonY", pos[3]}};
}

Plan translation(const Pairs& c, int slot, const std::map<std::string, int>& positions) {
  Bindings b{c};
  auto v = b.view();
  std::vector<const char*> names;
  std::vector<int> pos;
  for (auto& p : positions) { names.push_back(p.first.c_str()); pos.push_back(p.second); }
  rnf_list *u = nullptr, *n = nullptr;
  rnf_input_legacy_face_translation(v.data(), v.size(), slot, names.data(), pos.data(), pos.size(), &u, &n);
  return {listPairs(u), listPairs(n)};
}

// Pad 1's Undo of a retry (layout 7: L3, layout 9: L3+R3): not in the layouts before 7.
bool isPadUndo(const std::pair<std::string, std::string>& b) { return b.second == "hk.undo_take" && b.first.rfind("gc0:", 0) == 0; }

// The defaults as saved by 0.2.0 (GameController face names).
Pairs layout2Defaults() {
  Pairs c = defaultConfig();
  removeIf(c, isPadUndo);  // layout 7 (L3), layout 9 (L3+R3)
  removeIf(c, [](const std::pair<std::string, std::string>& b) { return b.first.find(":face.") != std::string::npos; });
  for (int slot : {0, 1}) {
    auto l = listPairs(rnf_input_legacy_face_defaults(slot));
    c.insert(c.end(), l.begin(), l.end());
  }
  return c;
}

bool contains(const Pairs& c, const std::string& input, const std::string& action) {
  return std::find(c.begin(), c.end(), std::make_pair(input, action)) != c.end();
}

std::string badge(const Pairs& c, const char* element, int slot) {
  Bindings b{c};
  auto v = b.view();
  char* s = rnf_input_element_badge(v.data(), v.size(), element, slot);
  return s ? take(s) : "<nil>";
}

std::string group(const Pairs& c, const char* g, int slot) {
  Bindings b{c};
  auto v = b.view();
  char* text = nullptr;
  rnf_group_summary s = rnf_input_group_summary(v.data(), v.size(), g, slot, &text);
  std::string t = take(text);
  return s == RNF_GROUP_NONE ? "none" : s == RNF_GROUP_CUSTOM ? "custom" : "movement:" + t;
}

}  // namespace

// ------------------------------------------------------------------ catalog + defaults

TEST_CASE("action catalog order and labels") {
  REQUIRE_EQ(rnf_input_action_count(), size_t(33));
  rnf_action_info a;
  REQUIRE(rnf_input_action_get(0, &a));
  CHECK_EQ(std::string(a.id), "p1.up");
  CHECK_EQ(a.group, RNF_GROUP_PLAYER1);
  REQUIRE(rnf_input_action_get(10, &a));
  CHECK_EQ(std::string(a.id), "p2.up");
  REQUIRE(rnf_input_action_get(20, &a));
  CHECK_EQ(std::string(a.id), "hk.rewind");
  CHECK_EQ(a.group, RNF_GROUP_HOTKEY);
  CHECK_EQ(take(rnf_input_action_label("p1.a")), "A");
  CHECK_EQ(take(rnf_input_action_label("p2.turbo_b")), "Turbo B");
  CHECK_EQ(take(rnf_input_action_label("hk.slow")), "Slow motion (normal ⇔ 1/2)");
  CHECK(rnf_input_action_label("nope") == nullptr);
  CHECK_EQ(take(rnf_input_group_title(RNF_GROUP_HOTKEY)), "Hotkeys");
}

TEST_CASE("default face buttons are positional") {
  auto b = asSet(defaultBindings());
  for (auto [slot, p] : {std::make_pair(0, "p1"), std::make_pair(1, "p2")}) {
    std::string g = "gc" + std::to_string(slot) + ":";
    CHECK(b.count(g + "face.east=" + p + ".a"));
    CHECK(b.count(g + "face.south=" + p + ".b"));
    CHECK(b.count(g + "face.north=" + p + ".turbo_a"));
    CHECK(b.count(g + "face.west=" + p + ".turbo_b"));
  }
  for (auto& e : defaultBindings())
    for (const char* n : {"buttonA", "buttonB", "buttonX", "buttonY"})
      CHECK(e.first.find(std::string(":") + n) == std::string::npos);
}

TEST_CASE("default controller hotkeys") {
  auto b = asSet(defaultBindings());
  CHECK(b.count("gc0:leftTrigger=hk.rewind"));
  CHECK(b.count("gc0:rightTrigger=hk.fast_forward"));
  // Layout 8: L / R alone do nothing in play (the gestures on the L+R combo members pause / step).
  CHECK_FALSE(b.count("gc0:leftShoulder=hk.slow"));
  CHECK_FALSE(b.count("gc0:rightShoulder=hk.pause"));
  CHECK(b.count("gc0:leftShoulder+gc0:rightShoulder=hk.menu"));
  for (auto k : {"kb:51=hk.rewind", "kb:48=hk.fast_forward", "kb:49=hk.pause", "kb:37=hk.slow", "kb:43=hk.step_back",
                 "kb:47=hk.frame_advance"})
    CHECK(b.count(k));
  CHECK_FALSE(b.count("gc0:leftShoulder=hk.rewind"));
  CHECK_FALSE(b.count("gc0:rightTrigger=hk.frame_advance"));
  for (auto& e : defaultBindings()) CHECK_FALSE(e.first.find("dpad") != std::string::npos && e.second.rfind("hk.", 0) == 0);
}

TEST_CASE("SDL keyboard defaults mirror the macOS keys") {
  auto mac = defaultBindings(RNF_KEYBOARD_MACOS), sdl = defaultBindings(RNF_KEYBOARD_SDL);
  REQUIRE_EQ(mac.size(), sdl.size());
  for (size_t i = 0; i < mac.size(); ++i) {
    CHECK_EQ(mac[i].second, sdl[i].second);
    if (mac[i].first.rfind("gc", 0) == 0) CHECK_EQ(mac[i].first, sdl[i].first);
  }
  auto s = asSet(sdl);
  CHECK(s.count("kb:82=p1.up"));     // SDL_SCANCODE_UP
  CHECK(s.count("kb:27=p1.a"));      // X
  CHECK(s.count("kb:44=hk.pause"));  // Space
  CHECK_EQ(take(rnf_input_display_name(RNF_KEYBOARD_SDL, "kb:82", nullptr)), "Key ↑");
  CHECK_EQ(take(rnf_input_display_name(RNF_KEYBOARD_SDL, "kb:226", nullptr)), "Key Left Alt");
}

TEST_CASE("defaults load into the engine and hotkeys are not game input") {
  rn_input* h = rn_input_new();
  char* json = rnf_input_default_config_json(RNF_KEYBOARD_MACOS);
  REQUIRE_EQ(rn_input_load_json(h, json), RN_OK);
  rnf_string_free(json);
  uint32_t e = 0, held = 0;
  uint8_t p1 = 0, p2 = 0;
  rn_input_poll_hotkeys(h, &e, &held);
  rn_input_set_pressed(h, "gc0:leftTrigger", 1);
  rn_input_poll_hotkeys(h, &e, &held);
  CHECK(held & RN_HK_REWIND);
  rn_input_sample_game(h, 0, &p1, &p2);
  CHECK_EQ(p1, 0);
  rn_input_set_pressed(h, "gc0:leftTrigger", 0);
  rn_input_set_pressed(h, "gc0:rightTrigger", 1);
  rn_input_poll_hotkeys(h, &e, &held);
  CHECK(held & RN_HK_FAST_FORWARD);
  rn_input_set_pressed(h, "gc0:rightTrigger", 0);
  rn_input_set_pressed(h, "gc0:leftShoulder", 1);
  rn_input_poll_hotkeys(h, &e, &held);
  CHECK_FALSE(e & RN_HK_SLOW);  // layout 8: nothing on L alone
  CHECK_FALSE(e & RN_HK_PAUSE);
  rn_input_free(h);
}

TEST_CASE("config parse") {
  rnf_input_config* c = nullptr;
  REQUIRE_EQ(rnf_input_config_parse(R"({"bindings":[{"input":"kb:1","action":"p1.a"},{"input":3}],"socd":"allow"})", &c), RN_OK);
  CHECK_EQ(rnf_input_config_binding_count(c), size_t(1));
  CHECK_EQ(rnf_input_config_turbo_period(c), 2);
  CHECK_EQ(rnf_input_config_turbo_duty(c), 1);
  CHECK_EQ(std::string(rnf_input_config_socd(c)), "allow");
  CHECK_EQ(rnf_input_config_analog_threshold(c), 0.5);
  rnf_input_config_free(c);
  CHECK_EQ(rnf_input_config_parse("[1]", &c), RN_ERR_CORRUPT);
  CHECK(c == nullptr);
  REQUIRE_EQ(rnf_input_config_parse(R"({"turbo":{"period":4,"duty":2},"analogThreshold":0.25})", &c), RN_OK);
  CHECK_EQ(rnf_input_config_turbo_period(c), 4);
  CHECK_EQ(rnf_input_config_turbo_duty(c), 2);
  CHECK_EQ(rnf_input_config_analog_threshold(c), 0.25);
  rnf_input_config_free(c);
}

TEST_CASE("paused D-pad step directions") {
  Bindings b{defaultConfig()};
  auto v = b.view();
  rnf_list* l = rnf_input_paused_step_directions(v.data(), v.size());
  std::map<std::string, int64_t> d;
  for (size_t i = 0; i < rnf_list_count(l); ++i) d[rnf_list_a(l, i)] = rnf_list_value(l, i);
  rnf_list_free(l);
  CHECK_EQ(d["gc0:dpad.left"], -1);
  CHECK_EQ(d["gc0:dpad.right"], 1);
  CHECK_EQ(d["gc1:dpad.right"], 1);
  CHECK_FALSE(d.count("gc0:lstick.left"));
  CHECK_FALSE(d.count("kb:123"));
  CHECK_FALSE(d.count("gc0:dpad.up"));
}

// ------------------------------------------------------------------ migrations

TEST_CASE("controller layout migration (layout 1 -> 2)") {
  Pairs legacy = defaultConfig();
  removeIf(legacy, isPadUndo);  // layout 7 (L3), layout 9 (L3+R3)
  auto hk = listPairs(rnf_input_controller_hotkeys());
  auto old = listPairs(rnf_input_legacy_controller_hotkeys());
  for (auto& p : hk) legacy.erase(std::remove(legacy.begin(), legacy.end(), p), legacy.end());
  legacy.insert(legacy.end(), old.begin(), old.end());
  Plan m = plan(rnf_input_controller_layout_migration, legacy);
  CHECK(m.bind == hk);
  CHECK_EQ(m.unbind.size(), size_t(4));
  CHECK(plan(rnf_input_controller_layout_migration, defaultConfig()).bind.empty());
  Pairs custom = legacy;
  custom.emplace_back("gc0:buttonY", "hk.bookmark");
  CHECK(plan(rnf_input_controller_layout_migration, custom).bind.empty());
}

TEST_CASE("untouched layout-2 defaults become positional defaults") {
  Plan m = plan(rnf_input_face_layout_migration, layout2Defaults());
  CHECK_EQ(m.unbind.size(), size_t(8));
  Pairs want = defaultConfig();
  removeIf(want, isPadUndo);  // layout 7 (L3), layout 9 (L3+R3)
  CHECK(asSet(applying(m, layout2Defaults())) == asSet(want));
  CHECK(plan(rnf_input_face_layout_migration, defaultConfig()).bind.empty());
}

TEST_CASE("customised face buttons are kept per slot") {
  Pairs c = layout2Defaults();
  removeIf(c, [](const std::pair<std::string, std::string>& b) { return b.first == "gc0:buttonA" || b.first == "gc0:buttonB"; });
  c.emplace_back("gc0:buttonA", "p1.a");
  c.emplace_back("gc0:buttonB", "p1.b");
  Plan m = plan(rnf_input_face_layout_migration, c);
  for (auto& u : m.unbind) CHECK(u.first.rfind("gc1:", 0) == 0);
  CHECK_EQ(m.bind.size(), size_t(4));
  Pairs migrated = applying(m, c);
  CHECK(contains(migrated, "gc0:buttonA", "p1.a"));

  Plan pro = translation(migrated, 0, gcPositions("Switch Pro Controller"));
  auto afterPro = asSet(applying(pro, migrated));
  CHECK(afterPro.count("gc0:face.east=p1.a"));
  CHECK(afterPro.count("gc0:face.south=p1.b"));
  CHECK(afterPro.count("gc0:face.west=p1.turbo_a"));
  CHECK(afterPro.count("gc0:face.north=p1.turbo_b"));
  for (auto& s : afterPro) CHECK(s.rfind("gc0:button", 0) != 0);
  Plan xbox = translation(migrated, 0, gcPositions("Xbox One"));
  CHECK(asSet(applying(xbox, migrated)).count("gc0:face.south=p1.a"));
  CHECK((translation(applying(pro, migrated), 0, {}).bind.empty()));
}

static Pairs layout3Triggers(Pairs c) {
  // The layout-3 defaults: R2 rewind, L2 fast-forward.
  removeIf(c, [](const std::pair<std::string, std::string>& b) {
    return b.first == "gc0:leftTrigger" || b.first == "gc0:rightTrigger";
  });
  c.emplace_back("gc0:rightTrigger", "hk.rewind");
  c.emplace_back("gc0:leftTrigger", "hk.fast_forward");
  return c;
}

TEST_CASE("trigger swap migration (layout 3 -> 4)") {
  CHECK(RNF_CONTROLLER_LAYOUT_VERSION >= 6);
  Pairs old = layout3Triggers(defaultConfig());
  Plan m = plan(rnf_input_trigger_swap_migration, old);
  CHECK_EQ(m.unbind.size(), size_t(2));
  CHECK_EQ(m.bind.size(), size_t(2));
  CHECK(asSet(applying(m, old)) == asSet(defaultConfig()));
  // Already the new defaults: nothing to do.
  CHECK(plan(rnf_input_trigger_swap_migration, defaultConfig()).bind.empty());
  // Customised triggers are kept: another action on a trigger, or a trigger rebound.
  Pairs extra = old;
  extra.emplace_back("gc0:rightTrigger", "hk.bookmark");
  CHECK(plan(rnf_input_trigger_swap_migration, extra).bind.empty());
  Pairs rebound = old;
  removeIf(rebound, [](const std::pair<std::string, std::string>& b) { return b.first == "gc0:leftTrigger"; });
  rebound.emplace_back("gc0:leftTrigger", "hk.step_back");
  CHECK(plan(rnf_input_trigger_swap_migration, rebound).bind.empty());
  // Pad 2 is not touched.
  for (auto& b : m.bind) CHECK(b.first.rfind("gc0:", 0) == 0);
}

TEST_CASE("full chain from 0.1.x") {
  Pairs c = layout2Defaults();
  auto hk = listPairs(rnf_input_controller_hotkeys());
  auto old = listPairs(rnf_input_legacy_controller_hotkeys());
  for (auto& p : hk) c.erase(std::remove(c.begin(), c.end(), p), c.end());
  c.insert(c.end(), old.begin(), old.end());
  c = applying(plan(rnf_input_controller_layout_migration, c), c);
  c = applying(plan(rnf_input_face_layout_migration, c), c);
  c = applying(plan(rnf_input_trigger_swap_migration, c), c);
  {
    Bindings b{c};
    auto v = b.view();
    rnf_list *u = nullptr, *n = nullptr;
    rnf_input_menu_migration(v.data(), v.size(), RNF_KEYBOARD_MACOS, &u, &n);
    c = applying(Plan{listPairs(u), listPairs(n)}, c);
  }
  c = applying(plan(rnf_input_home_migration, c), c);
  c = applying(plan(rnf_input_undo_migration, c), c);
  c = applying(plan(rnf_input_shoulder_step_migration, c), c);
  c = applying(plan(rnf_input_undo_chord_migration, c), c);
  CHECK(asSet(c) == asSet(defaultConfig()));
  // From layout 3 (0.2.x): the triggers swap.
  Pairs l3 = layout3Triggers(defaultConfig());
  l3 = applying(plan(rnf_input_trigger_swap_migration, l3), l3);
  CHECK(asSet(l3) == asSet(defaultConfig()));
}

TEST_CASE("HOME / guide is ignored and its bindings are dropped (layout 6)") {
  CHECK(RNF_CONTROLLER_LAYOUT_VERSION >= 6);
  CHECK(rnf_input_element_ignored("home"));
  CHECK(rnf_input_element_ignored("gc1:home"));
  CHECK_FALSE(rnf_input_element_ignored("menu"));
  CHECK_FALSE(rnf_input_element_ignored("rightThumb"));
  CHECK_FALSE(rnf_input_element_ignored(nullptr));
  CHECK(plan(rnf_input_home_migration, defaultConfig()).unbind.empty());  // defaults never use it
  Pairs c = defaultConfig();
  c.emplace_back("gc0:home", "hk.undo_take");
  c.emplace_back("gc1:home", "p2.start");
  c.emplace_back("gc0:home+gc0:leftShoulder", "hk.save");
  c.emplace_back("kb:4", "hk.save");  // not a pad: kept
  Plan m = plan(rnf_input_home_migration, c);
  CHECK(m.bind.empty());
  CHECK_EQ(m.unbind.size(), size_t(3));
  Pairs after = applying(m, c);
  for (auto& p : after) CHECK(p.first.find("home") == std::string::npos);
  CHECK(contains(after, "kb:4", "hk.save"));
  CHECK_EQ(after.size(), defaultConfig().size() + 1);
  CHECK(plan(rnf_input_home_migration, after).unbind.empty());  // idempotent
}

// A bindings.json written by 0.4.0 (macOS defaults, layout 4: no "hk.menu"), byte for byte as the
// engine saved it apart from whitespace. Old builds cannot read the "hk.menu" a new build adds
// (accepted); a new build reading this file must load it and migrate it cleanly.
static const char* kBindings040 = R"JSON({"version":1,"bindings":[
{"input":"gc0:dpad.down","action":"p1.down"},{"input":"gc0:dpad.left","action":"p1.left"},{"input":"gc0:dpad.right","action":"p1.right"},
{"input":"gc0:dpad.up","action":"p1.up"},{"input":"gc0:face.east","action":"p1.a"},{"input":"gc0:face.north","action":"p1.turbo_a"},
{"input":"gc0:face.south","action":"p1.b"},{"input":"gc0:face.west","action":"p1.turbo_b"},{"input":"gc0:leftShoulder","action":"hk.slow"},
{"input":"gc0:leftTrigger","action":"hk.rewind"},{"input":"gc0:lstick.down","action":"p1.down"},{"input":"gc0:lstick.left","action":"p1.left"},
{"input":"gc0:lstick.right","action":"p1.right"},{"input":"gc0:lstick.up","action":"p1.up"},{"input":"gc0:menu","action":"p1.start"},
{"input":"gc0:options","action":"p1.select"},{"input":"gc0:rightShoulder","action":"hk.pause"},{"input":"gc0:rightTrigger","action":"hk.fast_forward"},
{"input":"gc1:dpad.down","action":"p2.down"},{"input":"gc1:dpad.left","action":"p2.left"},{"input":"gc1:dpad.right","action":"p2.right"},
{"input":"gc1:dpad.up","action":"p2.up"},{"input":"gc1:face.east","action":"p2.a"},{"input":"gc1:face.north","action":"p2.turbo_a"},
{"input":"gc1:face.south","action":"p2.b"},{"input":"gc1:face.west","action":"p2.turbo_b"},{"input":"gc1:lstick.down","action":"p2.down"},
{"input":"gc1:lstick.left","action":"p2.left"},{"input":"gc1:lstick.right","action":"p2.right"},{"input":"gc1:lstick.up","action":"p2.up"},
{"input":"gc1:menu","action":"p2.start"},{"input":"gc1:options","action":"p2.select"},{"input":"kb:0","action":"p1.turbo_b"},
{"input":"kb:1","action":"p1.turbo_a"},{"input":"kb:11","action":"hk.bookmark"},{"input":"kb:123","action":"p1.left"},
{"input":"kb:124","action":"p1.right"},{"input":"kb:125","action":"p1.down"},{"input":"kb:126","action":"p1.up"},
{"input":"kb:36","action":"p1.start"},{"input":"kb:37","action":"hk.slow"},{"input":"kb:42","action":"p1.select"},
{"input":"kb:43","action":"hk.step_back"},{"input":"kb:47","action":"hk.frame_advance"},{"input":"kb:48","action":"hk.fast_forward"},
{"input":"kb:49","action":"hk.pause"},{"input":"kb:51","action":"hk.rewind"},{"input":"kb:6","action":"p1.b"},
{"input":"kb:60","action":"p1.select"},{"input":"kb:7","action":"p1.a"}
],"turbo":{"period":4,"duty":2},"socd":"neutral","analogThreshold":0.5})JSON";

TEST_CASE("an old (0.4.0) bindings.json loads and migrates to layout 5") {
  rn_input* h = rn_input_new();
  REQUIRE_EQ(rn_input_load_json(h, kBindings040), RN_OK);
  auto bindingsOf = [](rn_input* in) {
    char* json = rn_input_save_json(in);
    rnf_input_config* c = nullptr;
    REQUIRE_EQ(rnf_input_config_parse(json, &c), RN_OK);
    rnf_string_free(json);
    Pairs out;
    for (size_t i = 0, n = rnf_input_config_binding_count(c); i < n; ++i) {
      rnf_binding b{};
      if (rnf_input_config_binding_get(c, i, &b)) out.emplace_back(b.input, b.action);
    }
    rnf_input_config_free(c);
    return out;
  };
  Pairs before = bindingsOf(h);
  CHECK_FALSE(asSet(before).count("kb:53=hk.menu"));
  // Layout 4 -> 5 (the only step from 0.4.0), applied to the engine table as the frontends do.
  {
    Bindings b{before};
    auto v = b.view();
    rnf_list *u = nullptr, *n = nullptr;
    rnf_input_menu_migration(v.data(), v.size(), RNF_KEYBOARD_MACOS, &u, &n);
    CHECK(rnf_input_apply_plan(h, u, n));
    rnf_list_free(u);
    rnf_list_free(n);
  }
  {  // Layout 6 -> 7: L3 = Undo of a retry.
    Pairs mid = bindingsOf(h);
    Bindings b{mid};
    auto v = b.view();
    rnf_list *u = nullptr, *n = nullptr;
    rnf_input_undo_migration(v.data(), v.size(), &u, &n);
    CHECK(rnf_input_apply_plan(h, u, n));
    rnf_list_free(u);
    rnf_list_free(n);
  }
  {  // Layout 7 -> 8: L slow / R pause dropped.
    Pairs mid = bindingsOf(h);
    Bindings b{mid};
    auto v = b.view();
    rnf_list *u = nullptr, *n = nullptr;
    rnf_input_shoulder_step_migration(v.data(), v.size(), &u, &n);
    CHECK(rnf_input_apply_plan(h, u, n));
    rnf_list_free(u);
    rnf_list_free(n);
  }
  {  // Layout 8 -> 9: the Undo moves from L3 to L3+R3.
    Pairs mid = bindingsOf(h);
    Bindings b{mid};
    auto v = b.view();
    rnf_list *u = nullptr, *n = nullptr;
    rnf_input_undo_chord_migration(v.data(), v.size(), &u, &n);
    CHECK(rnf_input_apply_plan(h, u, n));
    rnf_list_free(u);
    rnf_list_free(n);
  }
  Pairs after = bindingsOf(h);
  CHECK(asSet(after) == asSet(defaultConfig()));  // == a fresh install's bindings
  // Everything the user had is still there but L slow / R pause; the two Quick Menu bindings and L3+R3 were added.
  for (auto& p : before)
    if (p.first != "gc0:leftShoulder" && p.first != "gc0:rightShoulder") CHECK(contains(after, p.first, p.second));
  CHECK_EQ(after.size(), before.size() + 3 - 2);
  // The migrated file round-trips through the engine, and migrating again changes nothing.
  char* saved = rn_input_save_json(h);
  rn_input* h2 = rn_input_new();
  REQUIRE_EQ(rn_input_load_json(h2, saved), RN_OK);
  rnf_string_free(saved);
  Pairs again = bindingsOf(h2);
  CHECK(asSet(again) == asSet(after));
  {
    Bindings b{again};
    auto v = b.view();
    rnf_list *u = nullptr, *n = nullptr;
    rnf_input_menu_migration(v.data(), v.size(), RNF_KEYBOARD_MACOS, &u, &n);
    CHECK_EQ(rnf_list_count(u), size_t(0));
    CHECK_EQ(rnf_list_count(n), size_t(0));
    rnf_list_free(u);
    rnf_list_free(n);
  }
  // The chord detector finds pad 1's L+R in the migrated table.
  {
    Bindings b{again};
    auto v = b.view();
    rnf_chord* ch = rnf_chord_new(0);
    CHECK_EQ(rnf_chord_configure(ch, v.data(), v.size(), "hk.menu"), size_t(1));
    CHECK(rnf_chord_is_member(ch, "gc0:leftShoulder"));
    rnf_chord_free(ch);
  }
  rn_input_free(h2);
  rn_input_free(h);
}

TEST_CASE("per-controller reset") {
  Pairs c = defaultConfig();
  removeIf(c, [](const std::pair<std::string, std::string>& b) { return b.first == "gc0:face.east"; });
  c.emplace_back("gc0:face.east", "hk.bookmark");
  c.emplace_back("gc1:face.east", "hk.save");
  c.emplace_back("kb:1", "hk.save");
  auto s = asSet(applying(resetPlan(c, 0), c));
  CHECK(s.count("gc0:face.east=p1.a"));
  CHECK_FALSE(s.count("gc0:face.east=hk.bookmark"));
  CHECK(s.count("gc1:face.east=hk.save"));
  CHECK(s.count("kb:1=hk.save"));
  std::set<std::string> gc0, want;
  for (auto& e : s) if (e.rfind("gc0:", 0) == 0) gc0.insert(e);
  for (auto& e : asSet(defaultBindings())) if (e.rfind("gc0:", 0) == 0) want.insert(e);
  CHECK(gc0 == want);
}

TEST_CASE("plans apply to an engine input table") {
  rn_input* h = rn_input_new();
  char* json = rnf_input_default_config_json(RNF_KEYBOARD_MACOS);
  rn_input_load_json(h, json);
  rnf_string_free(json);
  rnf_list* u = rnf_input_legacy_controller_hotkeys();
  rnf_list* none = nullptr;
  CHECK(rnf_input_apply_plan(h, nullptr, u));
  CHECK_FALSE(rnf_input_apply_plan(h, none, none));
  rnf_list_free(u);
  rn_input_free(h);
}

// ------------------------------------------------------------------ controllers

TEST_CASE("family from product category") {
  CHECK_EQ(rnf_controller_family_from("Switch Pro Controller", nullptr), RNF_FAMILY_NINTENDO);
  CHECK_EQ(rnf_controller_family_from("Nintendo Switch Joy-Con (L/R)", nullptr), RNF_FAMILY_NINTENDO);
  CHECK_EQ(rnf_controller_family_from("HID", "Pro Controller"), RNF_FAMILY_NINTENDO);
  CHECK_EQ(rnf_controller_family_from("Xbox One", nullptr), RNF_FAMILY_XBOX);
  CHECK_EQ(rnf_controller_family_from("DualSense", nullptr), RNF_FAMILY_PLAYSTATION);
  CHECK_EQ(rnf_controller_family_from("DualShock 4", nullptr), RNF_FAMILY_PLAYSTATION);
  CHECK_EQ(rnf_controller_family_from("MFi", nullptr), RNF_FAMILY_GENERIC);
  CHECK_EQ(rnf_controller_family_from("Steam Deck", nullptr), RNF_FAMILY_STEAM_DECK);
  CHECK_EQ(take(rnf_controller_family_title(RNF_FAMILY_NINTENDO)), "Nintendo (Pro Controller / Joy-Con)");
  CHECK_EQ(take(rnf_controller_family_title(RNF_FAMILY_GENERIC)), "Other");
}

TEST_CASE("GameController face names to positions") {
  for (const char* cat : {"Switch Pro Controller", "Nintendo Switch Joy-Con (L/R)"}) {
    auto m = gcPositions(cat);
    CHECK_EQ(m["buttonA"], RNF_FACE_EAST);
    CHECK_EQ(m["buttonB"], RNF_FACE_SOUTH);
    CHECK_EQ(m["buttonX"], RNF_FACE_NORTH);
    CHECK_EQ(m["buttonY"], RNF_FACE_WEST);
  }
  for (const char* cat : {"Xbox One", "DualSense", "DualShock 4", "MFi", "HID"}) {
    auto m = gcPositions(cat);
    CHECK_EQ(m["buttonA"], RNF_FACE_SOUTH);
    CHECK_EQ(m["buttonB"], RNF_FACE_EAST);
    CHECK_EQ(m["buttonX"], RNF_FACE_WEST);
    CHECK_EQ(m["buttonY"], RNF_FACE_NORTH);
  }
  auto single = gcPositions("Nintendo Switch Joy-Con (R)");
  std::set<int> all;
  for (auto& e : single) all.insert(e.second);
  CHECK_EQ(all.size(), size_t(4));
  CHECK_EQ(single["buttonA"], RNF_FACE_SOUTH);
  CHECK_EQ(std::string(rnf_gc_label_from_symbol("a.circle")), "A");
  CHECK_EQ(std::string(rnf_gc_label_from_symbol("xmark.circle.fill")), "✕");
  CHECK(rnf_gc_label_from_symbol(nullptr) == nullptr);
  CHECK(rnf_gc_label_from_symbol("house") == nullptr);
}

TEST_CASE("Nintendo positions follow reported glyphs") {
  auto genuine = gcPositions("Switch Pro Controller", nullptr, {"a.circle", "b.circle", "x.circle", "y.circle"});
  CHECK_EQ(genuine["buttonA"], RNF_FACE_EAST);
  CHECK_EQ(genuine["buttonB"], RNF_FACE_SOUTH);
  CHECK_EQ(genuine["buttonX"], RNF_FACE_NORTH);
  CHECK_EQ(genuine["buttonY"], RNF_FACE_WEST);
  auto eightBitDo = gcPositions("Switch Pro Controller", nullptr, {"b.circle", "a.circle", "y.circle", "x.circle"});
  CHECK_EQ(eightBitDo["buttonA"], RNF_FACE_SOUTH);
  CHECK_EQ(eightBitDo["buttonB"], RNF_FACE_EAST);
  CHECK_EQ(eightBitDo["buttonX"], RNF_FACE_WEST);
  CHECK_EQ(eightBitDo["buttonY"], RNF_FACE_NORTH);
  auto partial = gcPositions("Switch Pro Controller", nullptr, {"b.circle", nullptr, nullptr, nullptr});
  CHECK_EQ(partial["buttonA"], RNF_FACE_EAST);
}

TEST_CASE("the 8BitDo FlipPad on iOS: the Nintendo diamond from its printed letters") {
  // iOS 26 (2026-11-19, the controller log on an iPhone): vendor "8BitDo FlipPad", category "HID", glyphs
  // a/b/x/y.circle for buttonA..Y; Gamepad Tester on the same phone: A (0) right, B (1) bottom, X (2) top, Y (3) left.
  auto flip = gcPositions("HID", "8BitDo FlipPad", {"a.circle", "b.circle", "x.circle", "y.circle"});
  CHECK_EQ(flip["buttonA"], RNF_FACE_EAST);
  CHECK_EQ(flip["buttonB"], RNF_FACE_SOUTH);
  CHECK_EQ(flip["buttonX"], RNF_FACE_NORTH);
  CHECK_EQ(flip["buttonY"], RNF_FACE_WEST);
  CHECK_EQ(rnf_controller_family_from("HID", "8BitDo FlipPad"), RNF_FAMILY_NINTENDO);
  // Another HID controller keeps Apple's diamond (A bottom).
  auto other = gcPositions("HID", "Some Gamepad", {"a.circle", "b.circle", "x.circle", "y.circle"});
  CHECK_EQ(other["buttonA"], RNF_FACE_SOUTH);
}

TEST_CASE("controller kind from the name, face positions for a chosen family") {
  CHECK_EQ(rnf_controller_kind_from_name("8BitDo FlipPad"), 0);
  CHECK_EQ(rnf_controller_kind_from_name("8BitDo Arcade Stick"), 1);
  CHECK_EQ(rnf_controller_kind_from_name("HORI Real Arcade Pro"), 1);
  CHECK_EQ(rnf_controller_kind_from_name("Steam Deck Arcade"), 0);
  CHECK_EQ(rnf_controller_kind_from_name(nullptr), 0);
  const char* glyphs[4] = {"a.circle", "b.circle", "x.circle", "y.circle"};
  int pos[4];
  rnf_gc_face_positions_for_family(RNF_FAMILY_NINTENDO, glyphs, pos);
  CHECK_EQ(pos[0], RNF_FACE_EAST);
  CHECK_EQ(pos[1], RNF_FACE_SOUTH);
  rnf_gc_face_positions_for_family(RNF_FAMILY_XBOX, glyphs, pos);
  CHECK_EQ(pos[0], RNF_FACE_SOUTH);
  CHECK_EQ(pos[3], RNF_FACE_NORTH);
  rnf_gc_face_positions_for_family(RNF_FAMILY_PLAYSTATION, nullptr, pos);
  CHECK_EQ(pos[0], RNF_FACE_SOUTH);
}

TEST_CASE("printed buttons reach the right NES buttons") {
  auto nesBits = [](const char* category, int button) {
    rn_input* h = rn_input_new();
    char* json = rnf_input_default_config_json(RNF_KEYBOARD_MACOS);
    rn_input_load_json(h, json);
    rnf_string_free(json);
    int pos[4];
    rnf_gc_face_positions(category, nullptr, nullptr, pos);
    std::string id = std::string("gc0:") + rnf_face_position_element(rnf_face_position(pos[button]));
    rn_input_set_pressed(h, id.c_str(), 1);
    uint8_t p1 = 0, p2 = 0;
    rn_input_sample_game(h, 0, &p1, &p2);
    rn_input_free(h);
    return p1;
  };
  CHECK_EQ(nesBits("Switch Pro Controller", 0), RN_BTN_A);
  CHECK_EQ(nesBits("Switch Pro Controller", 1), RN_BTN_B);
  CHECK_EQ(nesBits("Xbox One", 1), RN_BTN_A);
  CHECK_EQ(nesBits("Xbox One", 0), RN_BTN_B);
  CHECK_EQ(nesBits("DualSense", 1), RN_BTN_A);
}

TEST_CASE("SDL3 and XInput mappings are positional") {
  CHECK_EQ(std::string(rnf_sdl_button_element(0)), "face.south");
  CHECK_EQ(std::string(rnf_sdl_button_element(1)), "face.east");
  CHECK_EQ(std::string(rnf_sdl_button_element(4)), "options");  // BACK / View / -
  CHECK_EQ(std::string(rnf_sdl_button_element(6)), "menu");     // START
  CHECK_EQ(std::string(rnf_sdl_button_element(14)), "dpad.right");
  CHECK_EQ(std::string(rnf_sdl_button_element(16)), "rightPaddle1");
  CHECK(rnf_sdl_button_element(99) == nullptr);
  CHECK_EQ(std::string(rnf_sdl_axis_element(1, 0)), "lstick.up");
  CHECK_EQ(std::string(rnf_sdl_axis_element(5, 1)), "rightTrigger");
  CHECK(rnf_sdl_axis_element(4, 0) == nullptr);
  CHECK_EQ(rnf_sdl_controller_family(1, "Steam Deck"), RNF_FAMILY_STEAM_DECK);
  CHECK_EQ(rnf_sdl_controller_family(3, "Xbox Wireless Controller"), RNF_FAMILY_XBOX);
  CHECK_EQ(rnf_sdl_controller_family(6, "DualSense Wireless Controller"), RNF_FAMILY_PLAYSTATION);
  CHECK_EQ(rnf_sdl_controller_family(7, "Pro Controller"), RNF_FAMILY_NINTENDO);
  CHECK_EQ(rnf_sdl_controller_family(1, "8BitDo Pro 3"), RNF_FAMILY_GENERIC);
  CHECK_EQ(std::string(rnf_sdl_button_label_text(5)), "✕");
  CHECK_EQ(std::string(rnf_xinput_button_element(0x1000)), "face.south");
  CHECK_EQ(std::string(rnf_xinput_button_element(0x2000)), "face.east");
  CHECK_EQ(std::string(rnf_controller_family_label(RNF_FAMILY_STEAM_DECK, "home")), "STEAM");
  CHECK_EQ(std::string(rnf_controller_family_label(RNF_FAMILY_STEAM_DECK, "leftPaddle1")), "L4");
  CHECK_EQ(std::string(rnf_controller_family_label(RNF_FAMILY_STEAM_DECK, "face.east")), "B");
  // NES A on the Deck is its B (east) button, like on Xbox pads.
  CHECK(asSet(defaultBindings(RNF_KEYBOARD_SDL)).count(std::string("gc0:") + rnf_sdl_button_element(1) + "=p1.a"));
}

TEST_CASE("display names") {
  CHECK_EQ(take(rnf_input_display_name(RNF_KEYBOARD_MACOS, "kb:126", nullptr)), "Key ↑");
  CHECK_EQ(take(rnf_input_display_name(RNF_KEYBOARD_MACOS, "kb:56", nullptr)), "Key Left Shift");
  CHECK_EQ(take(rnf_input_display_name(RNF_KEYBOARD_MACOS, "kb:200", nullptr)), "Key #200");
  CHECK_EQ(take(rnf_input_display_name(RNF_KEYBOARD_MACOS, "gc0:face.east", nullptr)), "Pad 1 Right Button");
  CHECK_EQ(take(rnf_input_display_name(RNF_KEYBOARD_MACOS, "gc0:face.east", "A")), "Pad 1 Right Button(A)");
  CHECK_EQ(take(rnf_input_display_name(RNF_KEYBOARD_MACOS, "gc1:dpad.up", "A")), "Pad 2 D-pad ↑");
  CHECK_EQ(take(rnf_input_display_name(RNF_KEYBOARD_MACOS, "gc1:leftTrigger", nullptr)), "Pad 2 ZL(L2/LT)");
  CHECK_EQ(take(rnf_input_display_name(RNF_KEYBOARD_MACOS, "gc0:mystery", nullptr)), "Pad 1 mystery");
  CHECK_EQ(take(rnf_input_display_name(RNF_KEYBOARD_MACOS, "midi:7", nullptr)), "midi:7");
  int slot = -1;
  CHECK(rnf_input_controller_slot("gc3:face.east", &slot));
  CHECK_EQ(slot, 3);
  CHECK_FALSE(rnf_input_controller_slot("kb:1", &slot));
}

// ------------------------------------------------------------------ diagram

TEST_CASE("diagram elements per family") {
  std::set<std::string> expected = {"leftShoulder", "rightShoulder", "leftTrigger", "rightTrigger", "menu", "options",
                                    "leftThumb", "rightThumb"};  // no HOME / guide: never assignable
  for (int p = 0; p < 4; ++p) expected.insert(rnf_face_position_element(rnf_face_position(p)));
  for (auto g : {"dpad", "lstick", "rstick"})
    for (auto d : {"up", "down", "left", "right"}) expected.insert(std::string(g) + "." + d);
  for (auto& b : defaultBindings()) {
    if (b.first.rfind("gc", 0) != 0) continue;
    char *x = nullptr, *y = nullptr;
    if (rnf_input_combo_split(b.first.c_str(), &x, &y)) {  // L+R: both members are on the picture
      std::string sx = take(x), sy = take(y);
      CHECK(expected.count(sx.substr(sx.find(':') + 1)));
      CHECK(expected.count(sy.substr(sy.find(':') + 1)));
      continue;
    }
    CHECK(expected.count(b.first.substr(b.first.find(':') + 1)));
  }

  for (auto f : {RNF_FAMILY_NINTENDO, RNF_FAMILY_XBOX, RNF_FAMILY_PLAYSTATION, RNF_FAMILY_GENERIC, RNF_FAMILY_STEAM_DECK}) {
    std::vector<rnf_diagram_element> el(rnf_diagram_element_count(f));
    for (size_t i = 0; i < el.size(); ++i) rnf_diagram_element_get(f, i, &el[i]);
    std::set<std::string> names;
    for (auto& e : el) names.insert(e.element);
    CHECK(names == expected);
    CHECK_EQ(el.size(), expected.size());
    auto minX = [](const rnf_diagram_element& e) { return e.cx - e.width / 2; };
    auto minY = [](const rnf_diagram_element& e) { return e.cy - e.height / 2; };
    for (auto& e : el) {
      CHECK(minX(e) >= 0);
      CHECK(minY(e) >= 0);
      CHECK(minX(e) + e.width <= RNF_DIAGRAM_CANVAS_WIDTH);
      CHECK(minY(e) + e.height <= RNF_DIAGRAM_CANVAS_HEIGHT);
    }
    for (size_t i = 0; i < el.size(); ++i)
      for (size_t j = i + 1; j < el.size(); ++j) {
        const auto &a = el[i], &b = el[j];
        bool overlap = minX(a) < minX(b) + b.width && minX(b) < minX(a) + a.width && minY(a) < minY(b) + b.height &&
                       minY(b) < minY(a) + a.height;
        if (overlap) FAIL(f << ": " << a.element << " overlaps " << b.element);
      }
    auto at = [&](const char* n) {
      for (auto& e : el) if (std::string(e.element) == n) return e;
      return rnf_diagram_element{};
    };
    CHECK(at("face.east").cx > at("face.west").cx);
    CHECK(at("face.north").cy < at("face.south").cy);
  }
  CHECK_EQ(std::string(rnf_controller_family_label(RNF_FAMILY_NINTENDO, "face.east")), "A");
  CHECK_EQ(std::string(rnf_controller_family_label(RNF_FAMILY_NINTENDO, "face.south")), "B");
  CHECK_EQ(std::string(rnf_controller_family_label(RNF_FAMILY_XBOX, "face.east")), "B");
  CHECK_EQ(std::string(rnf_controller_family_label(RNF_FAMILY_PLAYSTATION, "face.east")), "○");
  CHECK_EQ(std::string(rnf_controller_family_label(RNF_FAMILY_NINTENDO, "leftTrigger")), "ZL");
  CHECK_EQ(std::string(rnf_controller_family_label(RNF_FAMILY_XBOX, "rightTrigger")), "RT");
  CHECK_EQ(take(rnf_input_element_title("face.east", RNF_FAMILY_NINTENDO, nullptr)), "Right Button");  // + the position glyph
  CHECK_EQ(take(rnf_input_element_title("dpad.up", RNF_FAMILY_XBOX, nullptr)), "D-pad ↑");
  CHECK_EQ(take(rnf_input_element_title("leftTrigger", RNF_FAMILY_NINTENDO, nullptr)), "ZL");
  CHECK_EQ(take(rnf_input_element_title("face.south", RNF_FAMILY_XBOX, "X")), "Bottom Button");
  CHECK_EQ(take(rnf_input_element_title("leftThumb", RNF_FAMILY_XBOX, nullptr)), "Left Stick Press (LS)");
  rnf_diagram_info info;
  rnf_diagram_info_get(RNF_FAMILY_PLAYSTATION, &info);
  CHECK(info.has_touchpad);
  rnf_diagram_info_get(RNF_FAMILY_XBOX, &info);
  CHECK_FALSE(info.has_touchpad);
  CHECK_EQ(info.dpad_anchor_y, info.dpad_y + RNF_DIAGRAM_DPAD_ARM * 1.5 + 4);
}

TEST_CASE("L / R alone do nothing in play (layout 8): the old shoulder defaults are dropped") {
  CHECK(RNF_CONTROLLER_LAYOUT_VERSION >= 8);
  CHECK(plan(rnf_input_shoulder_step_migration, defaultConfig()).unbind.empty());  // nothing to do
  Pairs old = defaultConfig();
  old.emplace_back("gc0:leftShoulder", "hk.slow");
  old.emplace_back("gc0:rightShoulder", "hk.pause");
  Plan m = plan(rnf_input_shoulder_step_migration, old);
  CHECK(m.bind.empty());
  CHECK_EQ(m.unbind.size(), size_t(2));
  CHECK(asSet(applying(m, old)) == asSet(defaultConfig()));
  // Customised: only the old default pairs go; other actions on L / R (and elsewhere) stay.
  Pairs custom = defaultConfig();
  custom.emplace_back("gc0:leftShoulder", "p1.select");
  custom.emplace_back("gc0:rightShoulder", "hk.pause");
  custom.emplace_back("gc0:options", "hk.slow");
  custom.emplace_back("gc1:rightShoulder", "hk.pause");
  m = plan(rnf_input_shoulder_step_migration, custom);
  REQUIRE_EQ(m.unbind.size(), size_t(1));
  CHECK(m.unbind[0] == std::make_pair(std::string("gc0:rightShoulder"), std::string("hk.pause")));
  auto after = asSet(applying(m, custom));
  CHECK(after.count("gc0:leftShoulder=p1.select"));
  CHECK(after.count("gc0:options=hk.slow"));
  CHECK(after.count("gc1:rightShoulder=hk.pause"));
  // A bound member keeps its own badge.
  CHECK_EQ(badge(custom, "leftShoulder", 0), "SELECT");
}

TEST_CASE("diagram badges show game buttons and hotkeys") {
  Pairs c = defaultConfig();
  CHECK_EQ(badge(c, "face.east", 0), "A");
  CHECK_EQ(badge(c, "face.north", 0), "Turbo A");
  CHECK_EQ(badge(c, "leftTrigger", 0), "Rewind");
  CHECK_EQ(badge(c, "rightTrigger", 0), "Fast Fwd");
  // L / R: nothing of their own; as the Quick Menu chord's members they step (back / forward).
  CHECK_EQ(badge(c, "leftShoulder", 0), "Step Back");
  CHECK_EQ(badge(c, "rightShoulder", 0), "Advance");
  CHECK_EQ(badge(c, "leftShoulder", 1), "<nil>");
  CHECK_EQ(badge(c, "menu", 0), "START");
  CHECK_EQ(badge(c, "home", 0), "<nil>");
  CHECK_EQ(group(c, "dpad", 0), "movement:Move");
  CHECK_EQ(group(c, "lstick", 0), "movement:Move");
  CHECK_EQ(group(c, "rstick", 0), "none");
  CHECK_EQ(badge(c, "face.east", 1), "A");
  CHECK_EQ(badge(c, "rightTrigger", 1), "<nil>");
  CHECK_EQ(take(rnf_input_action_short_label("p2.a", 0)), "2P A");
  CHECK_EQ(take(rnf_input_action_short_label("weird", 0)), "weird");
  Pairs custom = c;
  removeIf(custom, [](const std::pair<std::string, std::string>& b) { return b.first == "gc0:dpad.up"; });
  custom.emplace_back("gc0:dpad.up", "hk.bookmark");
  CHECK_EQ(group(custom, "dpad", 0), "custom");
  custom.emplace_back("gc0:home", "hk.save");
  custom.emplace_back("gc0:home", "p1.select");
  CHECK_EQ(badge(custom, "home", 0), "SELECT · Save");  // catalog order: game actions first
  Pairs p2 = c;
  for (auto& e : p2) if (e.first.rfind("gc0:dpad.", 0) == 0) e.second.replace(0, 2, "p2");
  CHECK_EQ(group(p2, "dpad", 0), "movement:2P Move");
}

TEST_CASE("L3 = Undo of a retry (layout 7), then L3+R3 (layout 9)") {
  CHECK(RNF_CONTROLLER_LAYOUT_VERSION >= 9);
  CHECK(contains(defaultConfig(), "gc0:leftThumb+gc0:rightThumb", "hk.undo_take"));
  CHECK_FALSE(contains(defaultConfig(), "gc0:leftThumb", "hk.undo_take"));
  CHECK(plan(rnf_input_undo_migration, defaultConfig()).bind.empty());  // already there
  Pairs old = defaultConfig();
  removeIf(old, isPadUndo);
  Plan m = plan(rnf_input_undo_migration, old);
  CHECK(m.unbind.empty());
  REQUIRE_EQ(m.bind.size(), size_t(1));
  CHECK(m.bind[0] == std::make_pair(std::string("gc0:leftThumb"), std::string("hk.undo_take")));
  // Layout 8 -> 9: that L3 becomes L3+R3 together (a soft stick clicked L3 alone in play).
  const Pairs layout8 = applying(m, old);
  Plan chord = plan(rnf_input_undo_chord_migration, layout8);
  REQUIRE_EQ(chord.unbind.size(), size_t(1));
  CHECK(chord.unbind[0] == std::make_pair(std::string("gc0:leftThumb"), std::string("hk.undo_take")));
  CHECK(asSet(applying(chord, layout8)) == asSet(defaultConfig()));
  CHECK(plan(rnf_input_undo_chord_migration, defaultConfig()).bind.empty());
  CHECK(plan(rnf_input_undo_chord_migration, defaultConfig()).unbind.empty());
  // L3 taken by the user, or Undo already on a pad 1 button: nothing.
  Pairs taken = old;
  taken.emplace_back("gc0:leftThumb", "p1.turbo_a");
  CHECK(plan(rnf_input_undo_migration, taken).bind.empty());
  Pairs combo = old;
  combo.emplace_back("gc0:leftThumb+gc0:rightThumb", "hk.save");
  CHECK(plan(rnf_input_undo_migration, combo).bind.empty());
  Pairs moved = old;
  moved.emplace_back("gc0:options", "hk.undo_take");
  CHECK(plan(rnf_input_undo_migration, moved).bind.empty());
  // A keyboard key for it does not count.
  Pairs key = old;
  key.emplace_back("kb:6", "hk.undo_take");
  CHECK_EQ(plan(rnf_input_undo_migration, key).bind.size(), size_t(1));
}

namespace {
// Canonical value serialization excludes pointer addresses and structure padding.
// Integer/half-integer geometry is represented exactly, including every public field.
std::string diagramSnapshot(rnf_controller_family family, bool withDecor = true) {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << std::setprecision(17);
  rnf_diagram_info i{};
  rnf_diagram_info_get(family, &i);
  for (double v : {i.left_stick_x, i.left_stick_y, i.right_stick_x, i.right_stick_y, i.stick_radius,
                  i.dpad_x, i.dpad_y, i.face_x, i.face_y, double(i.has_touchpad),
                  i.touchpad_x, i.touchpad_y, i.touchpad_width, i.touchpad_height,
                  i.dpad_anchor_x, i.dpad_anchor_y, i.lstick_anchor_x, i.lstick_anchor_y,
                  i.rstick_anchor_x, i.rstick_anchor_y}) out << v << ',';
  out << '\n';
  for (size_t n = 0; n < rnf_diagram_element_count(family); ++n) {
    rnf_diagram_element e{};
    rnf_diagram_element_get(family, n, &e);
    out << e.element << ',' << int(e.kind) << ',' << e.cx << ',' << e.cy << ',' << e.width << ',' << e.height
        << ',' << int(e.badge_side) << ',' << (e.group ? e.group : "(null)") << ',' << e.badge_x << ',' << e.badge_y << '\n';
  }
  if (withDecor) for (size_t n = 0; n < rnf_diagram_decor_count(family); ++n) {
    rnf_diagram_decor d{};
    rnf_diagram_decor_get(family, n, &d);
    out << int(d.kind) << ',' << d.x << ',' << d.y << ',' << d.width << ',' << d.height << ',' << d.radius << '\n';
  }
  return out.str();
}

uint64_t diagramFingerprint(const std::string& data) {
  uint64_t hash = UINT64_C(14695981039346656037);
  for (unsigned char byte : data) { hash ^= byte; hash *= UINT64_C(1099511628211); }
  return hash;
}

}  // namespace

TEST_CASE("diagram NES data matches the pre-simplification snapshots") {
  // Captured from the original diagram.cpp before adding the non-NES families.
  const uint64_t snapshots[] = {
      UINT64_C(3985211134541363568), UINT64_C(3985211134541363568), UINT64_C(11853029716022840263),
      UINT64_C(3985211134541363568), UINT64_C(12759062532903448228),
  };
  for (int n = 0; n < 5; ++n) {
    auto family = rnf_controller_family(n);
    CHECK_EQ(diagramFingerprint(diagramSnapshot(family)), snapshots[n]);
    for (int stick : {0, 1}) {
      auto selected = rnf_diagram_family_for_layout(family, 0, stick);
      CHECK_EQ(selected, family);
      CHECK_EQ(diagramSnapshot(selected), diagramSnapshot(family));
    }
  }
}

TEST_CASE("diagram non-NES pads preserve all positions without decor") {
  for (auto family : {RNF_FAMILY_NINTENDO, RNF_FAMILY_XBOX, RNF_FAMILY_PLAYSTATION, RNF_FAMILY_GENERIC, RNF_FAMILY_STEAM_DECK}) {
    auto pad = rnf_diagram_family_for_layout(family, 1, 0);
    CHECK_EQ(diagramSnapshot(pad, false), diagramSnapshot(family, false));
    for (int stick : {0, 1}) {
      auto selected = rnf_diagram_family_for_layout(family, 1, stick);
      CHECK_EQ(rnf_diagram_decor_count(selected), size_t(0));
      rnf_diagram_decor d{};
      CHECK_FALSE(rnf_diagram_decor_get(selected, 0, &d));
      if (stick) CHECK_EQ(selected, RNF_FAMILY_ARCADE_STICK);
    }
  }
}

TEST_CASE("diagram arcade stick has a left lever and the two arcade button rows") {
  const auto family = RNF_FAMILY_ARCADE_STICK;
  std::map<std::string, rnf_diagram_element> elements;
  for (size_t n = 0; n < rnf_diagram_element_count(family); ++n) {
    rnf_diagram_element e{};
    REQUIRE(rnf_diagram_element_get(family, n, &e));
    CHECK(elements.emplace(e.element, e).second);
    CHECK(e.cx - e.width / 2 >= 0);
    CHECK(e.cy - e.height / 2 >= 0);
    CHECK(e.cx + e.width / 2 <= RNF_DIAGRAM_CANVAS_WIDTH);
    CHECK(e.cy + e.height / 2 <= RNF_DIAGRAM_CANVAS_HEIGHT);
  }
  const char* top[] = {"face.west", "face.north", "rightShoulder", "leftShoulder"};
  const char* bottom[] = {"face.south", "face.east", "rightTrigger", "leftTrigger"};
  std::set<std::string> expected = {"dpad.up", "dpad.down", "dpad.left", "dpad.right", "options", "menu", "home"};
  expected.insert(std::begin(top), std::end(top));
  expected.insert(std::begin(bottom), std::end(bottom));
  REQUIRE_EQ(elements.size(), expected.size());
  for (const auto& name : expected) REQUIRE(elements.count(name));
  for (int col = 0; col < 4; ++col) {
    const auto& t = elements.at(top[col]);
    const auto& b = elements.at(bottom[col]);
    CHECK_EQ(t.kind, RNF_DIAGRAM_FACE);
    CHECK_EQ(b.kind, RNF_DIAGRAM_FACE);
    CHECK_EQ(t.cx, b.cx);
    CHECK(t.cy < b.cy);
    CHECK_EQ(t.cy, elements.at(top[0]).cy);
    CHECK_EQ(b.cy, elements.at(bottom[0]).cy);
    if (col) {
      CHECK(elements.at(top[col - 1]).cx < t.cx);
      CHECK(elements.at(bottom[col - 1]).cx < b.cx);
    }
    for (const char* direction : {"dpad.up", "dpad.down", "dpad.left", "dpad.right"}) {
      const auto& lever = elements.at(direction);
      CHECK_EQ(lever.kind, RNF_DIAGRAM_STICK_DIRECTION);
      CHECK_EQ(std::string(lever.group), "dpad");
      CHECK(lever.cx + lever.width / 2 < t.cx - t.width / 2);
      CHECK(lever.cx + lever.width / 2 < b.cx - b.width / 2);
    }
    for (const char* name : {"options", "menu", "home"}) CHECK(elements.at(name).cy < t.cy);
  }
  CHECK(elements.at("options").cx < elements.at("menu").cx);
  CHECK(elements.at("menu").cx < elements.at("home").cx);
  CHECK(rnf_input_element_ignored("home"));
  for (const auto& entry : elements) if (entry.first != "home") CHECK_FALSE(rnf_input_element_ignored(entry.first.c_str()));
}

// The controller diagram's D-pad focus (rnf_diagram_focus_next, the iPhone / Mac Quick Menu and the
// desktop settings). 2026-12-16, the user on an iPhone: the cursor went "all over the place" - L2 → right
// was the left stick's top and Start → up was X, as the old rule took points far off the direction.
TEST_CASE("diagram focus moves only within 45 degrees of the D-pad direction, and reaches every element") {
  struct Dir { int dx, dy; };
  const Dir dirs[] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
  std::vector<rnf_controller_family> families;
  for (auto f : {RNF_FAMILY_NINTENDO, RNF_FAMILY_XBOX, RNF_FAMILY_PLAYSTATION, RNF_FAMILY_GENERIC, RNF_FAMILY_STEAM_DECK}) {
    families.push_back(f);  // the iPhone / Mac apps draw the family itself
    for (int stick : {0, 1}) families.push_back(rnf_diagram_family_for_layout(f, 1, stick));  // desktop, other cores
  }
  for (auto fam : families) {
    std::vector<double> xs, ys;
    std::vector<std::string> names;
    for (size_t i = 0; i < rnf_diagram_element_count(fam); ++i) {
      rnf_diagram_element e{};
      REQUIRE(rnf_diagram_element_get(fam, i, &e));
      if (rnf_input_element_ignored(e.element)) continue;
      xs.push_back(e.cx), ys.push_back(e.cy), names.push_back(e.element);
    }
    const size_t n = xs.size();
    for (size_t i = 0; i < n; ++i)
      for (auto d : dirs) {
        const int to = rnf_diagram_focus_next(xs.data(), ys.data(), nullptr, nullptr, n, int(i), d.dx, d.dy);
        if (to < 0) continue;
        const double vx = xs[size_t(to)] - xs[i], vy = ys[size_t(to)] - ys[i];
        const double along = vx * d.dx + vy * d.dy, across = std::fabs(vx * d.dy) + std::fabs(vy * d.dx);
        const bool ok = along > 1 && across <= along;
        if (!ok) MESSAGE("family " << int(fam) << ": " << names[i] << " (" << d.dx << "," << d.dy << ") -> " << names[size_t(to)]);
        CHECK(ok);
      }
    for (size_t start = 0; start < n; ++start) {
      std::set<int> seen{int(start)};
      std::vector<int> todo{int(start)};
      while (!todo.empty()) {
        const int c = todo.back();
        todo.pop_back();
        for (auto d : dirs) {
          const int to = rnf_diagram_focus_next(xs.data(), ys.data(), nullptr, nullptr, n, c, d.dx, d.dy);
          if (to >= 0 && seen.insert(to).second) todo.push_back(to);
        }
      }
      if (seen.size() != n) MESSAGE("family " << int(fam) << " from " << names[start] << " reaches " << seen.size() << " of " << n);
      CHECK_EQ(seen.size(), n);
    }
  }
  // The cases the user met, on the picture the iPhone draws for the FlipPad (Nintendo).
  std::vector<double> xs, ys;
  std::vector<std::string> names;
  for (size_t i = 0; i < rnf_diagram_element_count(RNF_FAMILY_NINTENDO); ++i) {
    rnf_diagram_element e{};
    REQUIRE(rnf_diagram_element_get(RNF_FAMILY_NINTENDO, i, &e));
    xs.push_back(e.cx), ys.push_back(e.cy), names.push_back(e.element);
  }
  auto move = [&](const char* from, int dx, int dy) -> std::string {
    const int i = int(std::find(names.begin(), names.end(), from) - names.begin());
    REQUIRE(i < int(names.size()));
    const int to = rnf_diagram_focus_next(xs.data(), ys.data(), nullptr, nullptr, names.size(), i, dx, dy);
    return to < 0 ? "-" : names[size_t(to)];
  };
  CHECK_EQ(move("leftTrigger", 1, 0), "rightTrigger");
  CHECK_EQ(move("rightTrigger", -1, 0), "leftTrigger");
  CHECK_EQ(move("menu", -1, 0), "options");
  CHECK_EQ(move("options", 1, 0), "menu");
  CHECK_EQ(move("leftTrigger", -1, 0), "-");   // nothing to the left: the focus stays
  CHECK_EQ(move("face.west", 1, 0), "face.east");
  CHECK_EQ(move("dpad.up", 0, 1), "dpad.down");
  CHECK(move("menu", 0, -1) != "face.north");  // was: Start → up landed on X
  // hubs: a stick entered from outside lands on its click; out of range or NULL arrays are refused.
  std::vector<int> hubs(names.size(), -1);
  const int l3 = int(std::find(names.begin(), names.end(), "leftThumb") - names.begin());
  for (size_t i = 0; i < names.size(); ++i)
    if (names[i].rfind("lstick.", 0) == 0 || names[i] == "leftThumb") hubs[i] = l3;
  const int lsh = int(std::find(names.begin(), names.end(), "leftShoulder") - names.begin());
  CHECK_EQ(rnf_diagram_focus_next(xs.data(), ys.data(), nullptr, hubs.data(), names.size(), lsh, 0, 1), l3);
  CHECK_EQ(rnf_diagram_focus_next(xs.data(), ys.data(), nullptr, nullptr, names.size(), int(names.size()), 1, 0), -1);
  CHECK_EQ(rnf_diagram_focus_next(nullptr, ys.data(), nullptr, nullptr, names.size(), 0, 1, 0), -1);
}

// The TAITO Paddle & Trackball (frontend/src/paddle.cpp): its 5-byte report, the speeds kept as input settings,
// the dial's dead zone.
TEST_CASE("paddle: report, frame and speeds") {
  const char* layout = R"({"name":"fbneo:dial","recordBytes":7,"buttons":[{"id":"p1.b1","byte":3,"bit":0},{"id":"p1.coin","byte":3,"bit":1},{"id":"p1.start","byte":3,"bit":2}],"axes":[{"id":"p1.axis.x","byte":5,"relative":true,"deadzone":0.2}]})";
  REQUIRE(rnf_input_set_layout_json(layout) == RN_OK);
  rn_input* in = rn_input_new();
  REQUIRE(in);
  REQUIRE(rn_input_set_layout_json(in, layout) == RN_OK);
  REQUIRE(rn_input_bind(in, "pd:paddle", "p1.axis.x") == RN_OK);
  REQUIRE(rn_input_bind(in, "pd:b29", "p1.b1") == RN_OK);
  REQUIRE(rn_input_bind(in, "pd:b24", "p1.start") == RN_OK);
  CHECK(rnf_paddle_is_device(0x0ae4, 0x0701));
  CHECK_FALSE(rnf_paddle_is_device(0x0ae4, 0x0700));
  CHECK(rnf_paddle_is_device_name("TAITO USB Paddle & Trackball Controller"));
  CHECK_FALSE(rnf_paddle_is_device_name("USB Receiver"));

  rnf_paddle* p = rnf_paddle_new();
  auto axis = [&](uint64_t frame) {
    rnf_paddle_frame(p, in);
    rn_input_record r{};
    rn_input_sample_record(in, frame, &r);
    return int16_t(r.bytes[5] | r.bytes[6] << 8) / 32767.0;
  };
  auto bit = [&](uint64_t frame, int b) {
    rn_input_record r{};
    rn_input_sample_record(in, frame, &r);
    return (r.bytes[3] >> b) & 1;
  };
  // Left purple (usage 0x1D: byte 0 bit 7) and the paddle 10 counts to the right (the wheel -10).
  const uint8_t press[5] = {0x80, 0, 0, 0, uint8_t(int8_t(-10))};
  CHECK(rnf_paddle_report(p, in, press, 5));
  CHECK_EQ(bit(1, 0), 1);
  const double half = axis(2);  // 10 / 20 = 0.5 past the dead zone 0.2: 0.6
  CHECK(std::fabs(half - 0.6) < 0.01);
  CHECK_EQ(axis(3), 0.0);       // the motion is used once
  // Light blue (usage 0x18: bit 2) with a report id 0 in front; purple released.
  const uint8_t start[6] = {0, 0x04, 0, 0, 0, 0};
  CHECK(rnf_paddle_report(p, in, start, 6));
  CHECK_EQ(bit(4, 0), 0);
  CHECK_EQ(bit(4, 2), 1);
  const uint8_t bad[3] = {0, 0, 0};
  CHECK_FALSE(rnf_paddle_report(p, in, bad, 3));
  // The speed is an input setting saved with the bindings: twice as fast, and it survives save / load.
  REQUIRE(rn_input_set_setting(in, RNF_PADDLE_SPEED, 2.0) == RN_OK);
  char* saved = rn_input_save_json(in);
  REQUIRE(saved);
  rn_input* again = rn_input_new();
  REQUIRE(rn_input_set_layout_json(again, layout) == RN_OK);
  REQUIRE(rn_input_load_json(again, saved) == RN_OK);
  CHECK_EQ(rn_input_get_setting(again, RNF_PADDLE_SPEED, 1), 2.0);
  CHECK_EQ(rn_input_get_setting(again, RNF_PADDLE_BALL_SPEED, 1), 1.0);
  rn_string_free(saved);
  rn_input_free(again);
  rnf_paddle_motion(p, 5, 0, 0);  // 5 * 2 / 20 = 0.5 -> 0.2 + 0.8 * 0.5 = 0.6 (at speed 1: 0.4)
  CHECK(std::fabs(axis(5) - 0.6) < 0.01);
  // Release: buttons up, nothing pending.
  rnf_paddle_motion(p, 50, 0, 0);
  const uint8_t white[5] = {uint8_t(1u << (26 - 22)), 0, 0, 0, 0};  // white (usage 26) held
  REQUIRE(rnf_paddle_report(p, nullptr, white, 5));
  rnf_paddle_release(p, in);
  CHECK_EQ(bit(6, 2), 0);
  CHECK_EQ(axis(7), 0.0);
  // Still held after the release (the Quick Menu it opened releases): the next report is no new press.
  CHECK_EQ(rnf_paddle_buttons(p), 1u << (26 - 22));
  REQUIRE(rnf_paddle_report(p, nullptr, white, 5));
  CHECK_EQ(rnf_paddle_buttons(p), 1u << (26 - 22));
  // The slider: nine steps of sqrt 2 around 1.
  CHECK_EQ(rnf_paddle_speed_from_slider(0.5f), 1.0);
  CHECK_EQ(rnf_paddle_speed_from_slider(0.f), 0.25);
  CHECK_EQ(rnf_paddle_speed_from_slider(1.f), 4.0);
  CHECK_EQ(rnf_paddle_speed_slider(2.0), 0.75f);
  CHECK_EQ(rnf_paddle_speed_slider(1.0), 0.5f);
  // Names for the binding lists.
  char* name = rnf_input_display_name(RNF_KEYBOARD_MACOS, "pd:b23", nullptr);
  CHECK_EQ(std::string(name), "Paddle Pink Button");
  rnf_string_free(name);
  // The menus: a step 17 of the paddle's counts (right +); the rest carries over. The trackball is the pointer.
  rnf_paddle_release(p, nullptr);
  rnf_paddle_motion(p, 42, 0, 0);
  CHECK(rnf_paddle_menu_steps(p) == 2);  // 2.47: two, 0.47 left
  rnf_paddle_motion(p, 9, 0, 0);
  CHECK(rnf_paddle_menu_steps(p) == 1);  // 0.47 + 0.53
  rnf_paddle_release(p, nullptr);
  rnf_paddle_motion(p, -34, -68, 7);
  CHECK(rnf_paddle_menu_steps(p) == -2);
  int bx = 0, by = 0;
  rnf_paddle_take_ball(p, &bx, &by);
  CHECK((bx == -68 && by == 7));
  rnf_paddle_take_ball(p, &bx, &by);
  CHECK((bx == 0 && by == 0));
  rnf_paddle_motion(p, -16, 0, 0);
  CHECK(rnf_paddle_menu_steps(p) == 0);  // not a step yet
  rnf_paddle_release(p, nullptr);
  rnf_paddle_motion(p, -2, 0, 0);
  CHECK(rnf_paddle_menu_steps(p) == 0);  // the part turned before the release is gone
  // A layout with the dial's count axis: the turn goes there in the port's units (185 a count at speed 1, the
  // fraction kept for the next frame), the axis has no speed from the paddle; the frontend lists no action for it.
  {
    const char* counted = R"({"name":"fbneo:dial","recordBytes":9,"buttons":[{"id":"p1.b1","byte":3,"bit":0}],"axes":[{"id":"p1.axis.x","byte":5,"relative":true,"deadzone":0.2},{"id":"p1.axis.x.count","byte":7}]})";
    REQUIRE(rnf_input_set_layout_json(counted) == RN_OK);
    for (size_t i = 0; i < rnf_input_action_count(); ++i) {
      rnf_action_info a{};
      REQUIRE(rnf_input_action_get(i, &a));
      CHECK(std::strstr(a.id, ".count") == nullptr);
    }
    rn_input* c = rn_input_new();
    REQUIRE(rn_input_set_layout_json(c, counted) == RN_OK);
    REQUIRE(rn_input_bind(c, "pd:paddle", "p1.axis.x") == RN_OK);
    rnf_paddle_release(p, c);
    auto frame = [&](int counts) {
      rnf_paddle_motion(p, counts, 0, 0);
      rnf_paddle_frame(p, c);
      rn_input_record r{};
      rn_input_sample_record(c, 0, &r);
      return std::make_pair(int16_t(r.bytes[5] | r.bytes[6] << 8), int16_t(r.bytes[7] | r.bytes[8] << 8));
    };
    auto f = frame(10);
    CHECK_EQ(f.first, 0);
    CHECK_EQ(f.second, 1850);
    REQUIRE(rn_input_set_setting(c, RNF_PADDLE_SPEED, 0.2) == RN_OK);
    CHECK_EQ(frame(1).second, 37);
    rnf_paddle_release(p, c);
    REQUIRE(rn_input_set_setting(c, RNF_PADDLE_SPEED, 1.0 / 370) == RN_OK);  // half a unit a count
    CHECK_EQ(frame(1).second, 0);
    CHECK_EQ(frame(1).second, 1);  // the two halves
    rnf_paddle_release(p, c);
    CHECK_EQ(frame(-200).second, -100);
    rn_input_free(c);
    REQUIRE(rnf_input_set_layout_json(layout) == RN_OK);
  }
  rnf_paddle_free(p);
  rn_input_free(in);
  rnf_input_set_layout_json(nullptr);
}
