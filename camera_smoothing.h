#pragma once
#include <cmath>

struct CameraSmoothing {
  float turn = .14f;
  float movement = .20f;
  float fov = .16f;
};

inline float CameraGain(float dt, float seconds) {
  return seconds > 0.f ? -std::expm1(-dt / seconds) : 1.f;
}

inline float CameraAngle(float from, float to, float gain) {
  constexpr float circle = 6.28318530718f;
  const float delta = std::remainder(to - from, circle);
  return std::fabs(delta) < .00001f ? to : std::remainder(from + delta * gain, circle);
}

inline CameraSmoothing photoCameraSmoothing, replayCameraSmoothing;
