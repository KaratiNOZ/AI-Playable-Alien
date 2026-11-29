#include "photo_light.h"
#include "state.h"
#include "game.h"
#include "interceptor.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

void CapturePhotoFogDepth();

namespace PhotoLighting {
namespace {
constexpr addr LightTableGlobal = 0x01759b98;
constexpr unsigned ShadowEntries = 0x04, ShadowCount = 0x504, ShadowCapacity = 64;
constexpr unsigned PlainEntries = 0x508, PlainCount = 0xa508, PlainCapacity = 2048;
constexpr unsigned EntrySize = 0x14;
constexpr unsigned LightSize = 0xb0;
constexpr unsigned SceneLimit = 32;
constexpr unsigned HiddenLimit = 256;

SRWLOCK s_lock = SRWLOCK_INIT;
struct ReadLock { ReadLock() { AcquireSRWLockShared(&s_lock); } ~ReadLock() { ReleaseSRWLockShared(&s_lock); } };
struct WriteLock { WriteLock() { AcquireSRWLockExclusive(&s_lock); } ~WriteLock() { ReleaseSRWLockExclusive(&s_lock); } };

std::vector<Light> s_placed;
std::vector<Fog> s_fog;
FogFrame s_fogView;
std::atomic<bool> s_hasFog{};
std::vector<SceneLight> s_scene;
std::vector<uint32_t> s_hidden;
bool s_ready{}, s_templateAvailable{};
int s_nextId = 1;

struct alignas(16) Packet { std::array<uint8_t, LightSize> data; };
struct Entry { addr light, material, shadow; uint32_t shadowed, shadowIndex; };
static_assert(sizeof(Entry) == EntrySize);
// Gather publishes the addresses to the native render pass. Keep them alive across the draw and hot reload.
std::array<Packet, MaxLights> s_packets;
bool s_reportedFrame{};
std::atomic<bool> s_reportedDraw{false};

V3 Position(addr light) { return {rf(light + 0xc), rf(light + 0x1c), rf(light + 0x2c)}; }

uint32_t SceneId(addr light, V3 pos) {
  if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z) ||
      std::fabs(pos.x) > 100000.f || std::fabs(pos.y) > 100000.f || std::fabs(pos.z) > 100000.f) return 0;
  uint32_t hash = (2166136261u ^ rd<uint8_t>(light + 0xa3)) * 16777619u;
  for (const float value : {pos.x, pos.y, pos.z}) hash = (hash ^ uint32_t(std::lround(value * 16.f))) * 16777619u;
  return hash ? hash : 1;
}

bool Hidden(uint32_t id) { return std::find(s_hidden.begin(), s_hidden.end(), id) != s_hidden.end(); }

void SetTransform(Light& light) {
  light.yaw = photo.yaw;
  light.pitch = photo.pitch;
  light.roll = photo.roll;
  const float cp = std::cos(photo.pitch);
  light.position = {photo.pos.x + cp * std::sin(photo.yaw) * .35f,
                    photo.pos.y + std::sin(photo.pitch) * .35f,
                    photo.pos.z + cp * std::cos(photo.yaw) * .35f};
}

Light* Find(int id) {
  const auto it = std::find_if(s_placed.begin(), s_placed.end(), [&](const Light& light) { return light.id == id; });
  return it == s_placed.end() ? nullptr : &*it;
}

Fog* FindFog(int id) {
  const auto it = std::find_if(s_fog.begin(), s_fog.end(), [&](const Fog& fog) { return fog.id == id; });
  return it == s_fog.end() ? nullptr : &*it;
}

void UpdateHasFog() {
  s_hasFog = std::any_of(s_fog.begin(), s_fog.end(), [](const Fog& fog) { return fog.enabled && fog.density > 0.f; });
}

float Limit(float value, float min, float max, float fallback) {
  return std::isfinite(value) ? std::clamp(value, min, max) : fallback;
}

void BuildSpot(Packet& packet, const Packet& source, const Light& light) {
  packet = source;
  const float sy = std::sin(light.yaw), cy = std::cos(light.yaw);
  const float sp = std::sin(light.pitch), cp = std::cos(light.pitch);
  const float c = std::cos(light.roll), s = std::sin(light.roll);
  const V3 up = ObjectUp({light.pitch, light.yaw, light.roll});
  const float matrix[] = {cy*c - sy*sp*s, up.x, sy*cp, light.position.x,
                         cp*s, up.y, sp, light.position.y,
                         -sy*c - cy*sp*s, up.z, cy*cp, light.position.z};
  std::memcpy(packet.data.data(), matrix, sizeof(matrix));
  const auto setFloat = [&](unsigned off, float value) { std::memcpy(packet.data.data() + off, &value, sizeof(value)); };
  for (unsigned i = 0; i < 3; ++i) {
    setFloat(0x40 + i * 4, light.color[i] * light.intensity);
    setFloat(0x80 + i * 4, 0.f);
  }
  setFloat(0x4c, 0.f);
  setFloat(0x58, .08f);
  setFloat(0x74, light.radius);
  setFloat(0x90, light.radius);
  const uint16_t flags = 0x0200;  // cone volume, with no shadow, projection or volumetric flags
  std::memcpy(packet.data.data() + 0xa6, &flags, sizeof(flags));
}

void Gather(Invocation& inv) {
  if (!g_photoOn) return;
  const addr table = inv.arg[1];
  if (!table || table != rp(VA(LightTableGlobal))) return;
  WriteLock lock;
  Safe([&] {
    const unsigned plain = rd<unsigned>(table + PlainCount), shadow = rd<unsigned>(table + ShadowCount);
    if (plain > PlainCapacity || shadow > ShadowCapacity) return;
    s_ready = true;
    s_scene.clear();
    Entry reference{};
    const auto collect = [&](unsigned offset, unsigned count) {
      for (unsigned i = 0; i < count; ++i) {
        Entry entry;
        std::memcpy(&entry, reinterpret_cast<const void*>(table + offset + i * EntrySize), sizeof(entry));
        if (!entry.light || !entry.material) continue;
        if (!reference.light && rd<uint8_t>(entry.light + 0xa3) == 3 && rp(entry.light + 0x38))
          reference = entry;
        if (s_scene.size() >= SceneLimit) continue;
        const V3 position = Position(entry.light);
        const uint32_t id = SceneId(entry.light, position);
        if (!id) continue;
        const auto already = std::find_if(s_scene.begin(), s_scene.end(), [&](const SceneLight& item) { return item.id == id; });
        if (already == s_scene.end()) s_scene.push_back({id, position, Hidden(id)});
      }
    };
    collect(PlainEntries, plain);
    collect(ShadowEntries, shadow);
    s_templateAvailable = reference.light != 0;
    if (!reference.light || s_placed.empty()) return;
    Packet source;
    std::memcpy(source.data.data(), reinterpret_cast<const void*>(reference.light), LightSize);
    unsigned added = 0;
    for (const auto& light : s_placed) {
      if (!light.enabled || light.intensity <= 0.f || plain + added >= PlainCapacity) continue;
      auto& packet = s_packets[added];
      BuildSpot(packet, source, light);
      const Entry entry{reinterpret_cast<addr>(packet.data.data()), reference.material, 0, 0, 0xffffffff};
      std::memcpy(reinterpret_cast<void*>(table + PlainEntries + (plain + added) * EntrySize), &entry, sizeof(entry));
      ++added;
    }
    wr<unsigned>(table + PlainCount, plain + added);
    if (added && !s_reportedFrame) {
      s_reportedFrame = true;
      Log("photo lighting: %u placed lights submitted at %.2f %.2f %.2f", added,
          s_placed.front().position.x, s_placed.front().position.y, s_placed.front().position.z);
    }
  });
}

bool Omit(addr entry) {
  if (!entry || s_hidden.empty()) return false;
  const addr light = rp(entry);
  if (!light) return false;
  for (const auto& packet : s_packets)
    if (light == reinterpret_cast<addr>(packet.data.data())) return false;
  return Hidden(SceneId(light, Position(light)));
}

void DrawLight(Invocation& inv) {
  if (!g_photoOn || !inv.ecx || inv.ecx != rp(VA(LightTableGlobal))) return;
  ReadLock lock;
  bool hide = false;
  if (Safe([&] {
    const addr entry = inv.args[1];
    if (entry && s_reportedFrame && !s_reportedDraw) {
      const addr packet = rp(entry);
      for (const auto& candidate : s_packets)
        if (packet == reinterpret_cast<addr>(candidate.data.data()) && !s_reportedDraw.exchange(true)) {
          Log("photo lighting: native renderer is drawing a placed light");
          break;
        }
    }
    hide = Omit(entry);
  }) && hide) {
    inv.skip = true;
    inv.skipPop = 12;
  }
}

void DrawVolumetricLight(Invocation& inv) {
  if (!g_photoOn || !inv.args[0]) return;
  ReadLock lock;
  if (s_hidden.empty()) return;
  bool hide = false;
  Safe([&] {
    const addr table = rp(VA(LightTableGlobal)), entry = inv.args[0];
    if (table && ((entry >= table + ShadowEntries && entry < table + ShadowCount) ||
                  (entry >= table + PlainEntries && entry < table + PlainCount))) hide = Omit(entry);
  });
  if (hide) {
    inv.skip = true;
    inv.skipPop = 4;
  }
}
}

static void CaptureDepth(Invocation& inv) {
  if (HasFog() && inv.ecx == rp(VA(LightTableGlobal))) CapturePhotoFogDepth();
}

void Install() {
  Interceptor::Attach(VA(va::RenderMain), CaptureDepth, nullptr, false);
  Interceptor::Attach(VA(va::GatherLights), nullptr, Gather, false);
  Interceptor::Attach(VA(va::DrawLight), DrawLight, nullptr, false);
  Interceptor::Attach(VA(va::DrawVolumetric), DrawVolumetricLight, nullptr, false);
}

void Reset() {
  WriteLock lock;
  s_placed.clear();
  s_fog.clear();
  s_hasFog = false;
  s_fogView = {};
  s_scene.clear();
  s_hidden.clear();
  s_ready = s_templateAvailable = s_reportedFrame = false;
  s_reportedDraw = false;
  s_nextId = 1;
}

void Add() {
  if (!photo.on) return;
  WriteLock lock;
  if (s_placed.size() >= MaxLights) return;
  Light light;
  light.id = s_nextId++;
  SetTransform(light);
  s_placed.push_back(light);
  Log("photo lighting: placed spotlight %d", light.id);
}

void MoveToCamera(int id) {
  if (!photo.on) return;
  WriteLock lock;
  if (auto* light = Find(id)) SetTransform(*light);
}

void Move(int id, V3 position) {
  if (!photo.on || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) return;
  WriteLock lock;
  if (auto* light = Find(id)) light->position = position;
}

V3 ObjectUp(V3 angles) {
  const float sy = std::sin(angles.y), cy = std::cos(angles.y);
  const float sp = std::sin(angles.x), cp = std::cos(angles.x);
  const float sr = std::sin(angles.z), cr = std::cos(angles.z);
  return {-sy*sp*cr - cy*sr, cp*cr, -cy*sp*cr + sy*sr};
}

void Rotate(int id, bool fog, V3 angles) {
  if (!photo.on || !std::isfinite(angles.x) || !std::isfinite(angles.y) || !std::isfinite(angles.z)) return;
  WriteLock lock;
  if (fog) {
    if (auto* item = FindFog(id)) item->rotation = angles;
  } else if (auto* item = Find(id)) {
    item->pitch = angles.x;
    item->yaw = angles.y;
    item->roll = angles.z;
  }
}

void Resize(int id, bool fog, float radius) {
  if (!photo.on || !std::isfinite(radius)) return;
  WriteLock lock;
  if (fog) {
    if (auto* item = FindFog(id)) item->radius = std::clamp(radius, .15f, 25.f);
  } else if (auto* item = Find(id)) {
    item->radius = std::clamp(radius, .3f, 35.f);
  }
}

void Remove(int id) {
  WriteLock lock;
  s_placed.erase(std::remove_if(s_placed.begin(), s_placed.end(), [&](const Light& light) { return light.id == id; }), s_placed.end());
}

void SetEnabled(int id, bool enabled) {
  WriteLock lock;
  if (auto* light = Find(id)) light->enabled = enabled;
}

void SetPose(int id, const float* v) {
  WriteLock lock;
  if (auto* light = Find(id)) {
    light->position.x = Limit(v[0], -100000.f, 100000.f, light->position.x);
    light->position.y = Limit(v[1], -100000.f, 100000.f, light->position.y);
    light->position.z = Limit(v[2], -100000.f, 100000.f, light->position.z);
    light->yaw = WrapPi(Limit(v[3], -360.f, 360.f, 0.f) * kPi / 180.f);
    light->pitch = Limit(v[4], -90.f, 90.f, 0.f) * kPi / 180.f;
  }
}

void SetAppearance(int id, const float* v) {
  WriteLock lock;
  if (auto* light = Find(id)) {
    for (int i = 0; i < 3; ++i) light->color[i] = Limit(v[i], 0.f, 1.f, light->color[i]);
    light->intensity = Limit(v[3], 0.f, 12.f, light->intensity);
    light->radius = Limit(v[4], .3f, 35.f, light->radius);
  }
}

void Hide(uint32_t id, bool hidden) {
  if (!id || !photo.on) return;
  WriteLock lock;
  const auto found = std::find(s_hidden.begin(), s_hidden.end(), id);
  if (hidden && found == s_hidden.end() && s_hidden.size() < HiddenLimit) s_hidden.push_back(id);
  if (!hidden && found != s_hidden.end()) s_hidden.erase(found);
}

void RestoreScene() {
  WriteLock lock;
  s_hidden.clear();
}

Fog FogDefaults(bool steam) {
  Fog fog;
  fog.steam = steam;
  if (steam) {
    std::fill_n(fog.color, 3, .88f);
    fog.density = .64f;
    fog.radius = fog.flow = 1.f;
  }
  return fog;
}

void AddFog(bool steam) {
  if (!photo.on) return;
  WriteLock lock;
  if (s_fog.size() >= MaxFog) return;
  const float cp = std::cos(photo.pitch);
  Fog fog = FogDefaults(steam);
  fog.id = s_nextId++;
  fog.flowAt = NowMs();
  fog.position = {photo.pos.x + cp*std::sin(photo.yaw)*3.f,
                  photo.pos.y + std::sin(photo.pitch)*3.f,
                  photo.pos.z + cp*std::cos(photo.yaw)*3.f};
  if (steam) fog.rotation = {photo.pitch, photo.yaw, 0.f};
  s_fog.push_back(fog);
  UpdateHasFog();
  Log("photo fog: placed %s %d at %.2f %.2f %.2f", steam ? "vent steam" : "volume",
      fog.id, fog.position.x, fog.position.y, fog.position.z);
}

void MoveFog(int id, V3 position) {
  if (!photo.on || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) return;
  WriteLock lock;
  if (auto* fog = FindFog(id)) fog->position = position;
}

void RemoveFog(int id) {
  WriteLock lock;
  s_fog.erase(std::remove_if(s_fog.begin(), s_fog.end(), [&](const Fog& fog) { return fog.id == id; }), s_fog.end());
  UpdateHasFog();
}

void EnableFog(int id, bool enabled) {
  WriteLock lock;
  if (auto* fog = FindFog(id)) fog->enabled = enabled;
  UpdateHasFog();
}

void StyleFog(int id, const float* v) {
  WriteLock lock;
  if (auto* fog = FindFog(id)) {
    for (int i = 0; i < 3; ++i) fog->color[i] = Limit(v[i], 0.f, 1.f, fog->color[i]);
    fog->density = Limit(v[3], 0.f, 2.f, fog->density);
    fog->radius = Limit(v[4], .15f, 25.f, fog->radius);
    const ms_t now = NowMs();
    fog->flowPhase += float(now - fog->flowAt) * .001f * fog->flow;
    fog->flowAt = now;
    fog->flow = Limit(v[5], 0.f, 3.f, fog->flow);
  }
  UpdateHasFog();
}

bool HasFog() { return g_photoOn && s_hasFog; }

void UpdateFogView(float fov, float nearPlane, float farPlane) {
  if (!HasFog()) return;
  const float cy = std::cos(photo.yaw), sy = std::sin(photo.yaw);
  const float cp = std::cos(photo.pitch), sp = std::sin(photo.pitch);
  const float cr = std::cos(photo.roll), sr = std::sin(photo.roll);
  const V3 right{cy, 0.f, -sy}, up{-sy*sp, cp, -cy*sp};
  WriteLock lock;
  s_fogView.position = photo.pos;
  s_fogView.forward = {sy*cp, sp, cy*cp};
  s_fogView.right = {right.x*cr + up.x*sr, up.y*sr, right.z*cr + up.z*sr};
  s_fogView.up = {up.x*cr - right.x*sr, up.y*cr, up.z*cr - right.z*sr};
  s_fogView.halfFov = std::tan(fov*kPi/360.f);
  s_fogView.nearPlane = Limit(nearPlane, .01f, 5.f, .10f);
  s_fogView.farPlane = Limit(farPlane, 10.f, 100000.f, 1000.f);
}

FogFrame CaptureFog() {
  ReadLock lock;
  auto view = s_fogView;
  if (!HasFog() || view.halfFov <= 0.f) return view;
  const ms_t now = NowMs();
  for (const auto& fog : s_fog) {
    if (!fog.enabled || fog.density <= 0.f) continue;
    auto& volume = view.volumes[view.count++];
    volume = fog;
    volume.flowPhase += float(now - fog.flowAt) * .001f * fog.flow;
  }
  return view;
}

Status Snapshot() {
  ReadLock lock;
  return {s_placed, s_fog, s_scene, s_ready, s_templateAvailable};
}
}
