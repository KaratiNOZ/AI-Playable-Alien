#pragma once

#include "pose_math.h"
#include <cstddef>

namespace ReplayPose {
using namespace PoseMath;

struct alignas(16) Bone {
  float translation[4];
  Q rotation;
  float scale[4];
};
static_assert(sizeof(Bone) == 0x30);

struct Transform {
  float position[3]{};
  Q rotation{0, 0, 0, 1};
};

inline float Mix(float a, float b, float t) { return a + (b - a) * t; }

inline float ContinuousBlend(const Transform& a, const Transform& b, float t) {
  constexpr float maxStep = 3.f;
  const float dx = a.position[0] - b.position[0], dy = a.position[1] - b.position[1],
      dz = a.position[2] - b.position[2];
  return dx * dx + dy * dy + dz * dz > maxStep * maxStep ? 0.f : t;
}

inline Transform Blend(const Transform& a, const Transform& b, float t) {
  Transform out;
  for (int i = 0; i < 3; ++i) out.position[i] = Mix(a.position[i], b.position[i], t);
  out.rotation = QNlerp(a.rotation, b.rotation, t);
  return out;
}

inline void Rebase(Bone* output, const Bone* first, const Bone* second, int count, float blend,
                   const Transform& recorded, const Transform& live, bool hide) {
  const Q inverse = QConj(live.rotation);
  const Q turn = QNorm(QMul(inverse, recorded.rotation));
  const float delta[]{recorded.position[0] - live.position[0], recorded.position[1] - live.position[1],
                      recorded.position[2] - live.position[2]};
  float offset[3];
  QRot(inverse, delta, offset);
  for (int i = 0; i < count; ++i) {
    auto& out = output[i];
    const Bone& a = first[i];
    const Bone& b = second[i];
    const float local[]{Mix(a.translation[0], b.translation[0], blend),
                        Mix(a.translation[1], b.translation[1], blend),
                        Mix(a.translation[2], b.translation[2], blend)};
    QRot(turn, local, out.translation);
    for (int axis = 0; axis < 3; ++axis) {
      out.translation[axis] = hide ? offset[axis] : out.translation[axis] + offset[axis];
      out.scale[axis] = hide ? 0.f : Mix(a.scale[axis], b.scale[axis], blend);
    }
    out.translation[3] = a.translation[3];
    out.scale[3] = a.scale[3];
    out.rotation = QNorm(QMul(turn, QNlerp(a.rotation, b.rotation, blend)));
  }
}
}  // namespace ReplayPose
