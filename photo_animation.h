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
enum class HumanoidMotion { TaylorIdle, SamuelsIdle, Walk, Back, Strafe, Run, RunStrafe, Sprint, Crouch, RipleyCrouchIdle, RipleyCrouchWalk, Count };
struct HumanoidPose {
  static constexpr size_t Count = 32;
  std::array<PoseMath::Q, Count> rotation{};
  std::array<bool, Count> has{};
  float hipsHeight{};
  float upperWeight{};
  std::array<float, 2> footContact{};
};
bool SampleHumanoid(HumanoidMotion motion, float seconds, bool mirror, HumanoidPose& pose);
float HumanoidStrideSpeed(HumanoidMotion motion);
float HumanoidLoopDuration(HumanoidMotion motion);
// Left lower/upper lid, then right lower/upper lid, in bone-local space.
using BlinkPose = std::array<ReplayPose::Bone, 4>;
enum class FaceExpression { Curious, Friendly, Startled, Concerned, Attentive, Count };
struct FaceJoint { int source; const char* name; };
inline constexpr std::array<FaceJoint, 33> FaceJoints{{
  {43, "BottomTeethBase"}, {45, "Jaw"}, {46, "JawShift"}, {47, "JawRotate"},
  {48, "JawTip"}, {49, "Tongue_1"},
  {50, "LeftLowerLip3"}, {51, "LeftMouthCorner"}, {52, "LeftOuterLowerLip2"},
  {53, "LeftOuterLowerLip4"}, {54, "LeftOuterMouthCorner"}, {55, "LeftOuterUpperLip2"},
  {56, "LeftOuterUpperLip4"}, {57, "LeftUpperBrow2"}, {58, "LeftUpperBrow5"}, {59, "LeftUpperLip3"},
  {60, "LowerChin"}, {61, "MidLowerLip"}, {62, "MidUpperLip"},
  {63, "RightLowerLip3"}, {64, "RightMouthCorner"}, {65, "RightOuterLowerLip2"},
  {66, "RightOuterLowerLip4"}, {67, "RightOuterMouthCorner"}, {68, "RightOuterUpperLip2"},
  {69, "RightOuterUpperLip4"}, {70, "RightUpperBrow2"}, {71, "RightUpperBrow5"}, {72, "RightUpperLip3"},
  {74, "LeftBottomLidNew"}, {77, "LeftTopLidNew"}, {78, "RightBottomLidNew"}, {81, "RightTopLidNew"},
}};
using ExpressionPose = std::array<ReplayPose::Bone, FaceJoints.size()>;
constexpr int OppositeBrowTrack(int source) {
  int opposite = -1;
  switch (source) {
    case 57: opposite = 70; break;
    case 58: opposite = 71; break;
    case 70: opposite = 57; break;
    case 71: opposite = 58; break;
  }
  for (size_t i = 0; i < FaceJoints.size(); ++i)
    if (FaceJoints[i].source == opposite) return int(i);
  return -1;
}
struct FaceClips {
  BlinkPose blink{};
  std::array<ExpressionPose, size_t(FaceExpression::Count)> expressions{};
  std::array<bool, size_t(FaceExpression::Count)> expressionReady{};
};
bool LoadHumanoidFace(bool samuels, FaceClips& clips);
constexpr int HandIdleJointsPerSide = 16;
using HandIdlePose = std::array<PoseMath::Q, 2 * HandIdleJointsPerSide>;
bool LoadHumanoidHandIdle(std::vector<HandIdlePose>& frames);
void ToLocal(const ReplayPose::Bone* model, Pose& local);
void ToModel(const Pose& local, Pose& model);
void SetHand(Pose& local, const Pose& fingers, bool right);
void SetMouth(Pose& local, const Pose& closed, const Pose& open, float openness);
void SetPipes(Pose& local, const Pose& pose, float amount);
void UseLiveTail(Pose& local, const ReplayPose::Bone* live);
}
