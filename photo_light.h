#pragma once
#include "common.h"
#include <vector>
#include <array>

namespace PhotoLighting {
constexpr int MaxLights = 8;
constexpr float DefaultIntensity = 1.f;
constexpr float DefaultRadius = 8.f;
struct Light {
  int id{};
  bool enabled = true;
  V3 position{};
  float yaw{}, pitch{}, roll{};
  float color[3]{1.f, .93f, .82f};
  float intensity = DefaultIntensity, radius = DefaultRadius;
};
struct SceneLight {
  uint32_t id;
  V3 position;
  bool hidden;
};
constexpr int MaxFog = 8;
struct Fog {
  int id{};
  bool enabled = true;
  V3 position{};
  float color[3]{.67f, .73f, .77f};
  float density = .40f, radius = 2.f, flow = .55f;
  V3 rotation{};
  float flowPhase{};
  ms_t flowAt{};
  bool steam = false;
};
struct FogFrame {
  std::array<Fog, MaxFog> volumes{};
  unsigned count{};
  V3 position{}, forward{}, right{}, up{};
  float halfFov{}, nearPlane{}, farPlane{};
};
struct Status {
  std::vector<Light> placed;
  std::vector<Fog> fog;
  std::vector<SceneLight> scene;
  bool rendererReady = false, templateReady = false;
};
void Install();
void Reset();
void Add();
void MoveToCamera(int id);
void Move(int id, V3 position);
void Rotate(int id, bool fog, V3 angles);
void Resize(int id, bool fog, float radius);
V3 ObjectUp(V3 angles);
void Remove(int id);
void SetEnabled(int id, bool enabled);
void SetPose(int id, const float* values);
void SetAppearance(int id, const float* values);
void Hide(uint32_t id, bool hidden);
void RestoreScene();
Fog FogDefaults(bool steam);
void AddFog(bool steam);
void MoveFog(int id, V3 position);
void RemoveFog(int id);
void EnableFog(int id, bool enabled);
void StyleFog(int id, const float* values);
void UpdateFogView(float fov, float nearPlane, float farPlane);
bool HasFog();
FogFrame CaptureFog();
Status Snapshot();
}
