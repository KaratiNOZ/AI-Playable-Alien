#pragma once

#include "replay_pose.h"
#include <array>
#include <cstdint>
#include <istream>
#include <ostream>
#include <string>
#include <vector>

namespace ReplayClip {
constexpr int MaxBones = 400, MaxNpcSlots = 18, LimitMs = 30 * 60 * 1000, SampleMs = 33;
constexpr int MaxPropTracks = 96, MaxPropBones = 64;
constexpr uint32_t Version = 6, MaxFrames = LimitMs / SampleMs + 3;
constexpr uint32_t NoRoom = 0xffffffffu;
constexpr uint64_t LimitBytes = 8ull * 1024 * 1024 * 1024;

struct FollowCamera {
  ReplayPose::Transform pose;
  float fov{};
  bool valid{};
};
struct ActorFrame {
  ReplayPose::Transform world, eye;
  uint32_t skeleton{};
  uint32_t room = NoRoom;
  std::vector<ReplayPose::Bone> pose;
  uint16_t storedBones{};
  uint8_t action{};
  bool hidden{};
  size_t BoneCount() const { return pose.empty() ? storedBones : pose.size(); }
};
struct NpcFrame {
  ReplayPose::Transform world;
  uint32_t name{}, skeleton{};
  std::vector<ReplayPose::Bone> pose;
  uint8_t slot{};
};
struct PropFrame {
  uint64_t key{};
  std::vector<ReplayPose::Bone> pose;
  ReplayPose::Transform world;
  bool hasWorld{};
  bool physics{};
};
struct RecordedFrame {
  std::array<ActorFrame, 2> actor;
  FollowCamera follow;
  std::vector<NpcFrame> npcs;
  std::vector<PropFrame> props;
  uint8_t control{};
  int time{};
};

bool ReadHeader(std::istream& file, std::string& level, uint32_t& version, uint32_t& count);
bool WriteHeader(std::ostream& file, const std::string& level, uint32_t count);
bool ReadFrame(std::istream& file, uint32_t version, RecordedFrame& frame);
bool WriteFrame(std::ostream& file, const RecordedFrame& frame);
}
