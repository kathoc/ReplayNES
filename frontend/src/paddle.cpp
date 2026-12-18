// The TAITO USB Paddle & Trackball Controller (frontend.h, rnf_paddle_*;
// docs/plans/2026-12-18-paddle-trackball-all-platforms.md). Measured on a Mac (IOHID, 2026-12-18): the report
// descriptor gives 9 buttons with usages 0x16-0x1E, 7 bits padding, then X, Y and the wheel, signed 8-bit and
// relative; the paddle is the wheel (right = negative), about 15 counts a frame turned by hand, the trackball
// about 1.7.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

#include "replaynes/frontend.h"

namespace rnf {
namespace {
std::atomic<float> paddleDeadzone{0};
}
void setPaddleDeadzone(float dz) { paddleDeadzone = dz; }
}  // namespace rnf

namespace {
// Raw counts per dial unit and frame at speed 1: tried on the Mac with Arkanoid (the paddle at 40 and the trackball
// at 8 were "about two steps" slow; these are twice as fast).
constexpr float kPaddleCounts = 20, kBallCounts = 4;
// The paddle's counts in a dial port's units (its count axis): FBNeo's libretro input gives at most +-824 a frame
// through the axis; Cameltry's driver turns 64 port units into a step of its dial (BurnTrackballFrame: port x 2,
// / 0x80). Measured on the Legion Tab (2026-12-18): at 144 a half turn of the paddle (about 384 of its 768 counts
// a turn) turned Cameltry's maze about 140 degrees, so 144 x 180 / 140 = 185 makes a turn a turn. The speed
// setting fine-tunes it per game.
constexpr double kPortPerCount = 185;
constexpr int kFirstUsage = 0x16, kButtons = 9;

float pastDeadzone(float v, float dz) {  // the desktop's InputRouter, the Mac's InputManager
  if (v == 0) return 0;
  const float a = std::min(1.f, std::fabs(v));
  return std::copysign(dz + (1 - dz) * a, v);
}

// Counts a menu step (rnf_paddle_menu_steps): 12 was a step of the speed (x0.71, as the slider's) too fast on
// the Legion Tab (the user, 2026-12-18).
constexpr float kMenuPaddleCounts = 17;

std::string buttonId(int usage) { return "pd:b" + std::to_string(usage); }
}  // namespace

struct rnf_paddle {
  std::mutex m;
  int paddle = 0, ballX = 0, ballY = 0;  // counts since the last frame
  unsigned buttons = 0;                  // bit i: usage kFirstUsage + i
  float menu = 0;                        // rnf_paddle_menu_steps: the part of a step turned so far
  int turned = 0, lost = 0;              // rnf_paddle_take_turn: the paddle's counts given to the game, cut off
  double portRest = 0;                   // rnf_paddle_frame: the part of a port unit not given yet
};

extern "C" {

int rnf_paddle_is_device(int vendor_id, int product_id) {
  return vendor_id == RNF_PADDLE_VENDOR && product_id == RNF_PADDLE_PRODUCT;
}

int rnf_paddle_is_device_name(const char* name) {
  return name && std::strstr(name, "TAITO USB Paddle") != nullptr;
}

rnf_paddle* rnf_paddle_new(void) { return new rnf_paddle(); }
void rnf_paddle_free(rnf_paddle* p) { delete p; }

void rnf_paddle_motion(rnf_paddle* p, int paddle, int ball_x, int ball_y) {
  if (!p) return;
  std::lock_guard<std::mutex> g(p->m);
  p->paddle += paddle;
  p->ballX += ball_x;
  p->ballY += ball_y;
}

unsigned rnf_paddle_buttons(rnf_paddle* p) {
  if (!p) return 0;
  std::lock_guard<std::mutex> g(p->m);
  return p->buttons;
}

void rnf_paddle_button(rnf_paddle* p, rn_input* in, int usage, int down) {
  if (!p || usage < kFirstUsage || usage >= kFirstUsage + kButtons) return;
  const unsigned bit = 1u << (usage - kFirstUsage);
  {
    std::lock_guard<std::mutex> g(p->m);
    if (((p->buttons & bit) != 0) == (down != 0)) return;
    p->buttons = down ? p->buttons | bit : p->buttons & ~bit;
  }
  if (in) rn_input_set_pressed(in, buttonId(usage).c_str(), down ? 1 : 0);
}

int rnf_paddle_report(rnf_paddle* p, rn_input* in, const uint8_t* r, size_t size) {
  if (!p || !r) return 0;
  if (size == 6 && r[0] == 0) { ++r; --size; }  // a report id 0 in front (some HID APIs)
  if (size != 5) return 0;
  const unsigned now = unsigned(r[0]) | (unsigned(r[1] & 1) << 8);
  unsigned before;
  {
    std::lock_guard<std::mutex> g(p->m);
    before = p->buttons;
  }
  for (int i = 0; i < kButtons; ++i)
    if (((now ^ before) >> i) & 1) rnf_paddle_button(p, in, kFirstUsage + i, int((now >> i) & 1));
  rnf_paddle_motion(p, -int(int8_t(r[4])), int(int8_t(r[2])), int(int8_t(r[3])));
  return 1;
}

void rnf_paddle_frame(rnf_paddle* p, rn_input* in) {
  if (!p || !in) return;
  int paddle, bx, by;
  {
    std::lock_guard<std::mutex> g(p->m);
    paddle = p->paddle; bx = p->ballX; by = p->ballY;
    p->paddle = p->ballX = p->ballY = 0;
  }
  const float speed = float(rn_input_get_setting(in, RNF_PADDLE_SPEED, 1));
  const float ball = float(rn_input_get_setting(in, RNF_PADDLE_BALL_SPEED, 1));
  const float dz = rnf::paddleDeadzone;
  if (paddle) {  // a frame takes a dial unit at most: what is past it never reaches the game
    const float limit = kPaddleCounts / speed;
    std::lock_guard<std::mutex> g(p->m);
    p->turned += paddle;
    if (std::fabs(float(paddle)) > limit) p->lost += int(std::lround(std::fabs(float(paddle)) - limit));
  }
  rn_input_set_axis_value(in, "pd:paddle", pastDeadzone(float(paddle) * speed / kPaddleCounts, dz));
  // The same turn as counts straight to the game (a layout with the dial's count axis takes these, not the speed
  // above: InputPipeline), in the port's units, the fraction carried to the next frame.
  {
    double units;
    {
      std::lock_guard<std::mutex> g(p->m);
      units = p->portRest + double(paddle) * kPortPerCount * speed;
      const double whole = std::clamp(std::trunc(units), -32768.0, 32767.0);
      p->portRest = units - whole;
      units = whole;
    }
    rn_input_set_axis_value(in, "pd:paddle.count", float(units));
  }
  rn_input_set_axis_value(in, "pd:ball.x", pastDeadzone(float(bx) * ball / kBallCounts, dz));
  rn_input_set_axis_value(in, "pd:ball.y", pastDeadzone(float(by) * ball / kBallCounts, dz));
}

void rnf_paddle_take_ball(rnf_paddle* p, int* dx, int* dy) {
  int x = 0, y = 0;
  if (p) {
    std::lock_guard<std::mutex> g(p->m);
    x = p->ballX; y = p->ballY;
    p->ballX = p->ballY = 0;
  }
  if (dx) *dx = x;
  if (dy) *dy = y;
}

void rnf_paddle_take_turn(rnf_paddle* p, int* counts, int* lost) {
  int c = 0, l = 0;
  if (p) {
    std::lock_guard<std::mutex> g(p->m);
    c = p->turned; l = p->lost;
    p->turned = p->lost = 0;
  }
  if (counts) *counts = c;
  if (lost) *lost = l;
}

int rnf_paddle_menu_steps(rnf_paddle* p) {
  if (!p) return 0;
  std::lock_guard<std::mutex> g(p->m);
  // The paddle steps (the trackball is the menus' pointer: rnf_paddle_take_ball).
  p->menu += float(p->paddle) / kMenuPaddleCounts;
  p->paddle = 0;
  const int steps = int(p->menu);  // toward zero: the rest stays for the next turn
  p->menu -= float(steps);
  return steps;
}

void rnf_paddle_release(rnf_paddle* p, rn_input* in) {
  if (!p) return;
  {
    std::lock_guard<std::mutex> g(p->m);
    p->paddle = p->ballX = p->ballY = 0;
    p->menu = 0;
    p->portRest = 0;
    // p->buttons stays: it is what the controller holds now, the next report's edges are from it. Cleared, a
    // button still held came back as a new press 8 ms later - the white one that had opened the Quick Menu
    // (setUIMode releases) closed it again at once (the Legion Tab, 2026-12-18).
  }
  if (!in) return;
  rn_input_release_prefix(in, "pd:");
  for (const char* id : {"pd:paddle", "pd:paddle.count", "pd:ball.x", "pd:ball.y"}) rn_input_set_axis_value(in, id, 0);
}

double rnf_paddle_speed_from_slider(float position) {
  const int step = int(std::lround(std::clamp(position, 0.f, 1.f) * 8));  // 0..8, 4 = 1
  return std::pow(2.0, (step - 4) / 2.0);
}

float rnf_paddle_speed_slider(double speed) {
  if (!(speed > 0)) return 0.5f;
  const double step = std::clamp(std::round(std::log2(speed) * 2) + 4, 0.0, 8.0);
  return float(step / 8);
}

}  // extern "C"
