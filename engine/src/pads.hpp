#pragma once

// The player's gamepad and motion sensors, as pn_input has them (pads.cpp).
#include "picanative/api.h"

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>

namespace picanative {

class Pads {
public:
  static constexpr int kButtons = 14; // A B X Y L R ZL ZR START SELECT UP DOWN LEFT RIGHT, pn_window_pad_learn's order
  Pads();
  ~Pads();
  void event(const SDL_Event& event);
  void read(pn_input& in, float& circle_x, float& circle_y);

  void learn(int button); // -1: no longer
  int learned() const { return learned_; }
  int mapping(int action);
  int motion(int action);

private:
  // where a console button is taken from: a button (its number), an axis (kAxis + it), an axis the other way (kBack + it)
  static constexpr int kAxis = 0x100, kBack = 0x200;
  using Map = std::array<int, kButtons>;
  static const Map& by_position();
  void taken(int source);
  void save_map() const;
  void open_sensors();
  void motion_read(pn_input& in);

  SDL_Gamepad* pad_ = nullptr;
  SDL_Sensor *gyro_ = nullptr, *accel_ = nullptr; // the device's own, when the gamepad has none
  Map map_ = by_position();
  int learning_ = -1, learned_ = 0;
  uint64_t learning_since_ = 0;
  bool pad_gyro_ = false, pad_accel_ = false;
  float bias_[3] = {}; // the gyroscope's at rest, in degrees a second
  bool calibrated_ = false;
  // the last second's samples, to tell whether the device lies still
  static constexpr int kKept = 64;
  float kept_[kKept][6] = {};
  int kept_count_ = 0;
};

} // namespace picanative
