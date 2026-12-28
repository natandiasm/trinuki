#define PICANATIVE_BUILDING
#include "pads.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace picanative {
namespace {

constexpr uint32_t kBits[Pads::kButtons] = {PN_A,  PN_B,     PN_X,      PN_Y,  PN_L,    PN_R,    PN_ZL,
                                            PN_ZR, PN_START, PN_SELECT, PN_UP, PN_DOWN, PN_LEFT, PN_RIGHT};
constexpr const char* kNames[Pads::kButtons] = {"A",  "B",     "X",      "Y",  "L",    "R",    "ZL",
                                                "ZR", "START", "SELECT", "UP", "DOWN", "LEFT", "RIGHT"};
constexpr int kPressed = 16384; // an axis taken for a button: past half its way
constexpr float kDegrees = 57.29578f, kG = SDL_STANDARD_GRAVITY;

// The console's axes from the screen's (x right, y up, z towards the player), both sensors: x right, y out of the
// screen, z up. Its accelerometer gives gravity itself, (0, -1, 0) lying flat; ours what holds the device up against it.
void to_console(const float s[3], float sign, float out[3]) { out[0] = sign * s[0], out[1] = sign * s[2], out[2] = sign * s[1]; }

// the device's sensors have the axes of its portrait shape
void to_screen(const float d[3], float out[3]) {
  switch (SDL_GetCurrentDisplayOrientation(SDL_GetPrimaryDisplay())) {
  case SDL_ORIENTATION_LANDSCAPE: out[0] = -d[1], out[1] = d[0]; break; // its right side up
  case SDL_ORIENTATION_LANDSCAPE_FLIPPED: out[0] = d[1], out[1] = -d[0]; break;
  case SDL_ORIENTATION_PORTRAIT_FLIPPED: out[0] = -d[0], out[1] = -d[1]; break;
  default: out[0] = d[0], out[1] = d[1]; break;
  }
  out[2] = d[2];
}

} // namespace

// by position: the 3DS has A on the right, B at the bottom
const Pads::Map& Pads::by_position() {
  static const Map map = {SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_WEST,
                          SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
                          kAxis + SDL_GAMEPAD_AXIS_LEFT_TRIGGER, kAxis + SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,
                          SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_DPAD_UP,
                          SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT};
  return map;
}

// PN_PAD_MAP: a line for each button given to another, "A=1" or "ZL=a4" or "UP=-a1" (an axis, that way)
Pads::Pads() {
  const auto lines = [](const char* variable, auto&& each) {
    const char* path = std::getenv(variable);
    std::FILE* f = path ? std::fopen(path, "r") : nullptr;
    if (!f) return;
    char line[128];
    while (std::fgets(line, sizeof line, f)) each(line);
    std::fclose(f);
  };
  lines("PN_PAD_MAP", [&](const char* line) {
    const char* equals = std::strchr(line, '=');
    if (!equals) return;
    for (int i = 0; i < kButtons; ++i) {
      if (std::strlen(kNames[i]) != size_t(equals - line) || std::strncmp(line, kNames[i], size_t(equals - line)) != 0) continue;
      int n = -1;
      if (std::sscanf(equals + 1, "-a%d", &n) == 1 && n >= 0 && n < SDL_GAMEPAD_AXIS_COUNT) map_[i] = kBack + n;
      else if (std::sscanf(equals + 1, "a%d", &n) == 1 && n >= 0 && n < SDL_GAMEPAD_AXIS_COUNT) map_[i] = kAxis + n;
      else if (std::sscanf(equals + 1, "%d", &n) == 1 && n >= 0 && n < SDL_GAMEPAD_BUTTON_COUNT) map_[i] = n;
    }
  });
  lines("PN_MOTION_CAL", [&](const char* line) {
    float b[3];
    if (std::sscanf(line, "gyro=%f,%f,%f", &b[0], &b[1], &b[2]) == 3) std::copy(b, b + 3, bias_), calibrated_ = true;
  });
}

Pads::~Pads() {
  if (gyro_) SDL_CloseSensor(gyro_);
  if (accel_) SDL_CloseSensor(accel_);
  if (pad_) SDL_CloseGamepad(pad_);
}

void Pads::save_map() const {
  const char* path = std::getenv("PN_PAD_MAP");
  std::FILE* f = path ? std::fopen(path, "w") : nullptr;
  if (!f) return;
  for (int i = 0; i < kButtons; ++i) {
    if (map_[i] == by_position()[i]) continue;
    const int n = map_[i] & 0xFF;
    std::fprintf(f, map_[i] >= kBack ? "%s=-a%d\n" : map_[i] >= kAxis ? "%s=a%d\n" : "%s=%d\n", kNames[i], n);
  }
  std::fclose(f);
}

// the button the player pressed goes to the one being learnt; the console button that had it takes that one's, so
// none is lost
void Pads::taken(int source) {
  const auto had = std::find(map_.begin(), map_.end(), source);
  if (had != map_.end()) *had = map_[learning_];
  map_[learning_] = source;
  learning_ = -1, learned_ = 1;
  save_map();
}

void Pads::learn(int button) {
  learning_ = button >= 0 && button < kButtons ? button : -1;
  learned_ = learning_ < 0 ? -1 : 0;
  learning_since_ = SDL_GetTicks();
}

int Pads::mapping(int action) {
  if (action == 1) map_ = by_position(), save_map();
  return map_ != by_position();
}

void Pads::event(const SDL_Event& e) {
  switch (e.type) {
  case SDL_EVENT_GAMEPAD_ADDED:
    if (!pad_) pad_ = SDL_OpenGamepad(e.gdevice.which), open_sensors();
    break;
  case SDL_EVENT_GAMEPAD_REMOVED:
    if (pad_ && SDL_GetGamepadID(pad_) == e.gdevice.which) {
      SDL_CloseGamepad(pad_);
      pad_ = nullptr;
      if (learning_ >= 0) learning_ = -1, learned_ = -1;
      open_sensors();
    }
    break;
  case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    if (learning_ >= 0) taken(e.gbutton.button);
    break;
  case SDL_EVENT_GAMEPAD_AXIS_MOTION:
    // the sticks stay the circle pad's and the C-stick's: triggers alone
    if (learning_ >= 0 && e.gaxis.axis >= SDL_GAMEPAD_AXIS_LEFT_TRIGGER && e.gaxis.value > kPressed) taken(kAxis + e.gaxis.axis);
    break;
  default: break;
  }
}

// the gamepad's sensors, or the device's own (PN_DEVICE_MOTION=0: never those)
void Pads::open_sensors() {
  if (gyro_) SDL_CloseSensor(gyro_), gyro_ = nullptr;
  if (accel_) SDL_CloseSensor(accel_), accel_ = nullptr;
  kept_count_ = 0;
  pad_gyro_ = pad_ && SDL_GamepadHasSensor(pad_, SDL_SENSOR_GYRO) && SDL_SetGamepadSensorEnabled(pad_, SDL_SENSOR_GYRO, true);
  pad_accel_ = pad_ && SDL_GamepadHasSensor(pad_, SDL_SENSOR_ACCEL) && SDL_SetGamepadSensorEnabled(pad_, SDL_SENSOR_ACCEL, true);
  static const bool device = !std::getenv("PN_DEVICE_MOTION") || std::atoi(std::getenv("PN_DEVICE_MOTION")) != 0;
  if (pad_gyro_ || !device || !SDL_InitSubSystem(SDL_INIT_SENSOR)) return;
  int count = 0;
  SDL_SensorID* ids = SDL_GetSensors(&count);
  for (int i = 0; ids && i < count; ++i) {
    const SDL_SensorType type = SDL_GetSensorTypeForID(ids[i]);
    if (type == SDL_SENSOR_GYRO && !gyro_) gyro_ = SDL_OpenSensor(ids[i]);
    if (type == SDL_SENSOR_ACCEL && !accel_ && !pad_accel_) accel_ = SDL_OpenSensor(ids[i]);
  }
  SDL_free(ids);
}

void Pads::motion_read(pn_input& in) {
  float raw[3], screen[3];
  if (pad_gyro_ ? SDL_GetGamepadSensorData(pad_, SDL_SENSOR_GYRO, screen, 3) : gyro_ && SDL_GetSensorData(gyro_, raw, 3)) {
    if (!pad_gyro_) to_screen(raw, screen);
    else std::swap(screen[1], screen[2]), screen[1] = -screen[1]; // a gamepad lies flat: its y is up, its z towards the player
    for (float& v : screen) v *= kDegrees;
    to_console(screen, 1.0f, in.gyro);
    in.gyro_on = 1;
  }
  if (pad_accel_ ? SDL_GetGamepadSensorData(pad_, SDL_SENSOR_ACCEL, screen, 3) : accel_ && SDL_GetSensorData(accel_, raw, 3)) {
    if (!pad_accel_) to_screen(raw, screen);
    else std::swap(screen[1], screen[2]), screen[1] = -screen[1];
    for (float& v : screen) v /= kG;
    to_console(screen, -1.0f, in.accel);
    in.accel_on = 1;
  }
  if (in.gyro_on) {
    float* k = kept_[kept_count_++ % kKept];
    std::copy(in.gyro, in.gyro + 3, k), std::copy(in.accel, in.accel + 3, k + 3);
    for (int i = 0; i < 3; ++i) in.gyro[i] -= bias_[i];
  }
}

// 0: more than 0 calibrated, 0 not, less no sensor; 1: calibrated from the last second at rest (-2: it moved, or was
// not flat); 2: forgotten
int Pads::motion(int action) {
  const auto save = [&] {
    if (const char* path = std::getenv("PN_MOTION_CAL"))
      if (std::FILE* f = std::fopen(path, "w")) {
        if (calibrated_) std::fprintf(f, "gyro=%g,%g,%g\n", bias_[0], bias_[1], bias_[2]);
        std::fclose(f);
      }
  };
  if (!pad_gyro_ && !gyro_) return -1;
  if (action == 2) {
    std::fill(bias_, bias_ + 3, 0.0f);
    calibrated_ = false;
    save();
  }
  if (action != 1) return calibrated_ ? 1 : 0;
  if (kept_count_ < kKept) return -2;
  float low[6], high[6], sum[6] = {};
  std::copy(kept_[0], kept_[0] + 6, low), std::copy(kept_[0], kept_[0] + 6, high);
  for (const auto& k : kept_)
    for (int i = 0; i < 6; ++i) low[i] = std::min(low[i], k[i]), high[i] = std::max(high[i], k[i]), sum[i] += k[i];
  for (int i = 0; i < 3; ++i)
    if (high[i] - low[i] > 2.0f || high[3 + i] - low[3 + i] > 0.05f) return -2;
  if ((pad_accel_ || accel_) && sum[4] / kKept > -0.95f) return -2;
  for (int i = 0; i < 3; ++i) bias_[i] = sum[i] / kKept;
  calibrated_ = true;
  save();
  return 1;
}

void Pads::read(pn_input& in, float& cx, float& cy) {
  if (!pad_ && !gyro_ && !accel_) {
    static bool once = false;
    if (!once) once = true, open_sensors();
  }
  if (learning_ >= 0 && SDL_GetTicks() - learning_since_ > 10000) learning_ = -1, learned_ = -1;
  if (SDL_Gamepad* p = pad_) {
    if (learning_ < 0)
      for (int i = 0; i < kButtons; ++i) {
        const int from = map_[i];
        const bool held = from >= kBack   ? SDL_GetGamepadAxis(p, static_cast<SDL_GamepadAxis>(from - kBack)) < -kPressed
                          : from >= kAxis ? SDL_GetGamepadAxis(p, static_cast<SDL_GamepadAxis>(from - kAxis)) > kPressed
                                          : SDL_GetGamepadButton(p, static_cast<SDL_GamepadButton>(from));
        if (held) in.buttons |= kBits[i];
      }
    const auto axis = [&](SDL_GamepadAxis a) {
      const float v = SDL_GetGamepadAxis(p, a) / 32767.0f;
      return std::abs(v) < 0.15f ? 0.0f : std::clamp(v, -1.0f, 1.0f); // a dead zone
    };
    cx += axis(SDL_GAMEPAD_AXIS_LEFTX), cy -= axis(SDL_GAMEPAD_AXIS_LEFTY);
    in.c_stick_x = axis(SDL_GAMEPAD_AXIS_RIGHTX), in.c_stick_y = -axis(SDL_GAMEPAD_AXIS_RIGHTY);
  }
  motion_read(in);
}

} // namespace picanative
