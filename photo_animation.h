#pragma once
#include "replay_pose.h"
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace PhotoAnimationLibrary {
constexpr int BoneCount = 127;
using Pose = std::array<ReplayPose::Bone, BoneCount>;
using Parents = std::array<int16_t, BoneCount>;

enum class Category { Movement, Vents, Attacks, Search, Reactions, Traversal, Cinematic, FaceAndHands, Idle, Other, Count };
struct Entry {
  std::string name;
  Category category;
};
struct Clip {
  float duration{};
  int frames{}, floats{};
  bool additive{};
  alignas(16) std::array<uint8_t, 0x80> object{};
  std::vector<uint8_t> compressed;
  std::vector<ReplayPose::Bone> interleaved;
  std::vector<uint32_t> blocks, floatBlocks;
  std::array<int16_t, 256> tracks{};
};

bool Open(const std::filesystem::path& archive);
const std::vector<Entry>& Catalog();
const Pose& RestPose();
const Parents& RigParents();
int FindClip(std::string_view name);
int HandClip(int pose);
bool Load(int index, Clip& clip);
bool Sample(const Clip& clip, int frame, Pose& local, const Pose* additiveBase = nullptr);
#ifdef ALIENMOD_DEV_TOOLS
enum class HumanoidMotion { TaylorIdle, SamuelsIdle, Walk, Back, Strafe, Run, RunStrafe, Sprint, Crouch, Count };
struct HumanoidPose {
  static constexpr size_t Count = 32;
  std::array<PoseMath::Q, Count> rotation{};
  std::array<bool, Count> has{};
  float hipsHeight{};
  float upperWeight{};
  std::array<std::array<float, 3>, 2> ankles{};
};
bool SampleHumanoid(HumanoidMotion motion, float seconds, bool mirror, HumanoidPose& pose);
float HumanoidStrideSpeed(HumanoidMotion motion);
#endif
void ToLocal(const ReplayPose::Bone* model, Pose& local);
void ToModel(const Pose& local, Pose& model);
void SetHand(Pose& local, const Pose& fingers, bool right);
void SetMouth(Pose& local, const Pose& closed, const Pose& open, float openness);
void SetPipes(Pose& local, const Pose& pose, float amount);
void UseLiveTail(Pose& local, const ReplayPose::Bone* live);
}
