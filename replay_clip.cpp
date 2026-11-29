#include "replay_clip.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace ReplayClip {
namespace {
constexpr char Magic[8]{'A','L','I','E','N','R','P','1'};
static_assert(sizeof(int) == 4 && sizeof(float) == 4 && sizeof(ReplayPose::Transform) == 28);

template<class T> bool Get(std::istream& stream, T& value) {
  return bool(stream.read(reinterpret_cast<char*>(&value), sizeof(value)));
}
template<class T> void Put(std::ostream& stream, const T& value) {
  stream.write(reinterpret_cast<const char*>(&value), sizeof(value));
}
bool ValidLevel(const std::string& name) {
  return !name.empty() && name.size() <= 128 && std::all_of(name.begin(), name.end(),
      [](unsigned char c) { return c >= 32 && c < 127; });
}
bool Bounded(float value, float max) { return std::isfinite(value) && std::fabs(value) <= max; }
bool ValidQuat(ReplayPose::Q q) {
  const float length = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
  return length > .5f && length < 1.5f;
}
bool ValidTransform(const ReplayPose::Transform& pose) {
  return std::all_of(std::begin(pose.position), std::end(pose.position),
      [](float f) { return Bounded(f, 100000.f); }) && ValidQuat(pose.rotation);
}
bool ValidBone(const ReplayPose::Bone& bone) {
  for (int k = 0; k < 4; ++k)
    if (!Bounded(bone.translation[k], 10000.f) || !Bounded(bone.scale[k], 64.f)) return false;
  const auto q = bone.rotation;
  const float length = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
  return std::isfinite(length) && length < 1.5f;
}
bool ReadBones(std::istream& file, std::vector<ReplayPose::Bone>& pose, size_t count) {
  pose.resize(count);
  return (!count || bool(file.read(reinterpret_cast<char*>(pose.data()), count * sizeof(pose[0])))) &&
      std::all_of(pose.begin(), pose.end(), ValidBone);
}
void WriteBones(std::ostream& file, const std::vector<ReplayPose::Bone>& pose) {
  if (pose.empty()) return;
  if (std::all_of(pose.begin(), pose.end(), ValidBone)) {
    file.write(reinterpret_cast<const char*>(pose.data()), pose.size() * sizeof(pose[0]));
    return;
  }
  const ReplayPose::Bone unused{};
  for (const auto& bone : pose) Put(file, ValidBone(bone) ? bone : unused);
}
}

bool ReadHeader(std::istream& file, std::string& level, uint32_t& version, uint32_t& count) {
  char magic[8]{};
  uint32_t nameSize{};
  if (!Get(file, magic) || std::memcmp(magic, Magic, sizeof Magic) || !Get(file, version) || (version < 1 || version > Version) ||
      !Get(file, nameSize) || !nameSize || nameSize > 128 || !Get(file, count) || count < 2 || count > MaxFrames)
    return false;
  std::string source(nameSize, '\0');
  if (!file.read(source.data(), nameSize) || !ValidLevel(source)) return false;
  level = std::move(source);
  return true;
}

bool ReadFrame(std::istream& file, uint32_t version, RecordedFrame& out) {
    RecordedFrame frame;
    uint8_t hasFollow{};
    if (!Get(file, frame.time) || frame.time < 0 || frame.time > LimitMs + 250 ||
        !Get(file, frame.control) || frame.control > 2 || !Get(file, hasFollow) || hasFollow > 1) return false;
    frame.follow.valid = hasFollow != 0;
    if (frame.follow.valid && (!Get(file, frame.follow.pose) || !ValidTransform(frame.follow.pose) ||
        !Get(file, frame.follow.fov) || !Bounded(frame.follow.fov, 140.f) || frame.follow.fov < 5.f)) return false;
    for (auto& actor : frame.actor) {
      uint8_t hidden{};
      uint16_t bones{};
      if (!Get(file, actor.world) || !ValidTransform(actor.world) || !Get(file, actor.eye) || !ValidTransform(actor.eye) ||
          !Get(file, actor.skeleton) || (version >= 6 && !Get(file, actor.room)) ||
          !Get(file, actor.action) || !Get(file, hidden) || hidden > 1 ||
          !Get(file, bones) || bones > MaxBones || (bones && !actor.skeleton)) return false;
      actor.hidden = hidden != 0;
      if (!ReadBones(file, actor.pose, bones)) return false;
    }
    if (version >= 2) {
      uint8_t npcs{};
      if (!Get(file, npcs) || npcs > MaxNpcSlots) return false;
      uint32_t seen{};
      frame.npcs.reserve(npcs);
      for (unsigned k = 0; k < npcs; ++k) {
        NpcFrame npc;
        uint16_t bones{};
        if (!Get(file, npc.slot) || npc.slot >= MaxNpcSlots || (seen & (1u << npc.slot)) ||
            !Get(file, npc.name) || !npc.name || !Get(file, npc.skeleton) || !npc.skeleton ||
            !Get(file, npc.world) || !ValidTransform(npc.world) ||
            !Get(file, bones) || !bones || bones > MaxBones) return false;
        seen |= 1u << npc.slot;
        if (!ReadBones(file, npc.pose, bones)) return false;
        frame.npcs.push_back(std::move(npc));
      }
    }
    if (version >= 3) {
      uint8_t props{};
      if (!Get(file, props) || props > MaxPropTracks) return false;
      frame.props.reserve(props);
      for (unsigned k = 0; k < props; ++k) {
        PropFrame prop;
        uint16_t bones{};
        uint8_t hasWorld{}, physics{};
        if (!Get(file, prop.key) || !prop.key) return false;
        if (version >= 4) {
          if ((version >= 5 && (!Get(file, physics) || physics > 1)) ||
              !Get(file, hasWorld) || hasWorld > 1 ||
              (hasWorld && (!Get(file, prop.world) || !ValidTransform(prop.world))) ||
              !Get(file, bones)) return false;
        } else {
          uint8_t legacyCount{};
          if (!Get(file, legacyCount) || legacyCount > 32) return false;
          bones = legacyCount;
        }
        prop.hasWorld = hasWorld != 0;
        prop.physics = physics != 0;
        if (!bones || bones > ((!prop.physics && prop.hasWorld) ? MaxBones : MaxPropBones) ||
            (prop.physics && !prop.hasWorld) ||
            std::any_of(frame.props.begin(), frame.props.end(), [&](const auto& p) {
              return p.key == prop.key && p.physics == prop.physics;
            }))
          return false;
        if (!ReadBones(file, prop.pose, bones)) return false;
        frame.props.push_back(std::move(prop));
      }
    }
  out = std::move(frame);
  return true;
}

bool WriteHeader(std::ostream& file, const std::string& level, uint32_t count) {
  if (!ValidLevel(level) || count < 2 || count > MaxFrames) return false;
  Put(file, Magic);
  Put(file, Version);
  Put(file, uint32_t(level.size()));
  Put(file, count);
  file.write(level.data(), level.size());
  return bool(file);
}

bool WriteFrame(std::ostream& file, const RecordedFrame& frame) {
    Put(file, frame.time);
    Put(file, frame.control);
    Put(file, uint8_t(frame.follow.valid));
    if (frame.follow.valid) { Put(file, frame.follow.pose); Put(file, frame.follow.fov); }
    for (const auto& actor : frame.actor) {
      if (actor.pose.size() > MaxBones) return false;
      Put(file, actor.world);
      Put(file, actor.eye);
      Put(file, actor.skeleton);
      Put(file, actor.room);
      Put(file, actor.action);
      Put(file, uint8_t(actor.hidden));
      Put(file, uint16_t(actor.pose.size()));
      WriteBones(file, actor.pose);
    }
    if (frame.npcs.size() > MaxNpcSlots) return false;
    Put(file, uint8_t(frame.npcs.size()));
    for (const auto& npc : frame.npcs) {
      if (npc.pose.empty() || npc.pose.size() > MaxBones) return false;
      Put(file, npc.slot);
      Put(file, npc.name);
      Put(file, npc.skeleton);
      Put(file, npc.world);
      Put(file, uint16_t(npc.pose.size()));
      WriteBones(file, npc.pose);
    }
    if (frame.props.size() > MaxPropTracks) return false;
    Put(file, uint8_t(frame.props.size()));
    for (const auto& prop : frame.props) {
      if (!prop.key || prop.pose.empty() || (prop.physics && !prop.hasWorld) ||
          prop.pose.size() > ((!prop.physics && prop.hasWorld) ? MaxBones : MaxPropBones))
        return false;
      Put(file, prop.key);
      Put(file, uint8_t(prop.physics));
      Put(file, uint8_t(prop.hasWorld));
      if (prop.hasWorld) Put(file, prop.world);
      Put(file, uint16_t(prop.pose.size()));
      WriteBones(file, prop.pose);
    }
  return bool(file);
}

}
