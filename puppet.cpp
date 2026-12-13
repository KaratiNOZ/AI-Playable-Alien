// puppet.cpp — тела игроков в мультиплеере: своё тело уходит другим пакетом STATE (mp.cpp шлёт 20 раз в секунду), чужие
// тела ведут «куклы» — персонажей этого мира.
//
// Кто кого изображает (MULTIPLAYER.md, «Куклы»):
//   * Чужой другого игрока — Чужой этого уровня (npc мода): ИИ — «ручное», пока он кукла.
//   * андроид — тот же андроид (ручка сущности +0x54/+0x58 одинакова на всех машинах), не нашёлся — ближайший; его ИИ
//     молчит (hugger.cpp: рубильник «стоять»).
//   * человек — тот же персонаж в третьем лице, если его модель есть на уровне (у DLC есть обе формы: экипаж «Ностромо» —
//     E_RIPLEY, DALLAS, PARKER, LAMBERT, ASH в BSPNOSTROMO_TWOTEAMS; RANSOME, LINGARD на части карт выживания). Кто есть
//     кто: отправитель шлёт имя персонажа (подсказка лобби или части своей FP-модели: JACKET_DALLAS...), здесь ищется
//     персонаж с головой (части HEAD/EYE/HAIR) с тем же именем сущности или частью LOD_<имя>/HEAD_<имя>. Целой модели
//     Аманды в игре нет (RIPLEY_FP без головы, других нет ни на одном уровне) — тогда целый персонаж уровня: андроид,
//     NPC-человек или своя Аманда без головы (настройка «Другой человек здесь — это»).
//   * удар — только по кнопке: Чужой-кукла бьёт, когда другой игрок нажал удар (W_ACT, mp.cpp): Аманда хоста рядом и
//     впереди — она (ActAttackTarget), иначе обычный удар мода; на время удара кукла отпущена (поза и перенос — игры).
//     Сам по себе (ИИ при касании) Чужой-кукла не бьёт: старт ActionMeleeAttack (FUN_00717d90) получает отказ — как у
//     самой игры, состояние+4 = 8. Свой Чужой клиента в «ручном» ИИ тоже бьёт только после нажатия.
// Как ведётся кукла:
//   * физическое тело — TpMove к его позиции каждый кадр (поток игры): двери, датчик движения, касания — как у живого;
//   * картинка — его поза: на выходе FUN_00692210 (мир модели этого кадра уже посчитан) поза слоя 7 синхронизируется
//     (FUN_00bba260) и переписывается на месте: кости — его (по номерам, если скелет тот же; по именам — если другой),
//     длины костей — свои; вся поза сдвигается так, чтобы на экране тело стояло ровно там и так, как у него (мир модели
//     анимация+0x10 — матрица 4x4 «строкой»: перенос +0x40). Дальше игра сама строит палитру, тени, кости для камер.
//   * он в вентиляции / за кулисами — кукла невидима (все кости в точку, масштаб 0).
// Потоки: сеть кладёт кадры (s_lock исключительно), поток игры выбирает тела и переносит их (общий замок мода + s_lock),
// рабочие потоки рендера подменяют позу (s_lock разделяемо; память игры — только после того, как замок отпущен: ошибка
// доступа под Safe не должна оставить его закрытым).
#include "puppet.h"
#include "game.h"
#include "interceptor.h"
#include "mp.h"
#include "mp_world.h"
#include "mp_world_sync.h"
#include "resolve.h"
#include "mp_avatar_spawn.h"
#include "pose_math.h"
#include "photo_animation.h"
#include "state.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

void MpNote(const char* fmt, ...);  // mp.cpp: строка в AlienModUI.mp.log

namespace {

constexpr int kMaxB = 256;
constexpr int kGhostSlot = kMpMaxClients, kHostAlienSlot = kGhostSlot + 1;
constexpr int kNpcBase = kHostAlienSlot + 1, kNpcSlots = 18;  // NPC sync: replicated AI characters (ActiveChars cap)
constexpr int kSlots = kNpcBase + kNpcSlots;
static_assert(kMpHumanSlots == kMpMaxClients);
constexpr int kFr = 6;               // кадров на игрока (между ними — интерполяция)
constexpr ms_t kDelayMs = 125;       // запас для джиттера пакетов, 20 кадров в секунду
constexpr ms_t kStaleMs = 3000;      // столько нет пакетов — кукла отпускается
constexpr uint64_t kGhostId = 1;
constexpr float kGhostAhead = 2.5f;  // «зеркало» — на столько метров впереди своего тела
inline addr& kPoseSync = va::PoseSync;      // hkaPose::getSyncedPoseModelSpace: thiscall(поза) -> {массив, число}
inline addr& kAnimWorldUpd = va::AnimWorldUpd;  // thiscall(анимация, 7): мир модели этого кадра (из FUN_006a5040)
// Steam ActionMeleeAttack pops five stack arguments; native refusal writes state+4 = 8.
inline addr& kMeleeStart = va::MeleeStart;
typedef addr(__thiscall* PoseSyncFn)(addr pose);

// кости тела по именам: у всех людей и андроидов игры одни имена (ANIMATION.PAK, *_BONE_GROUPS.TXT) — по ним поза
// Аманды (скелет FEMALEFP) ложится на NPC (FEMALENPC, MALE...) и андроида
const char* const kNames[] = {
  "Hips", "Pelvis", "Spine", "Spine1", "Spine2", "Spine3", "Neck", "Neck1", "Head", "Head1",
  "LeftUpLeg", "LeftLeg", "LeftFoot", "LeftToeBase", "RightUpLeg", "RightLeg", "RightFoot", "RightToeBase",
  "LeftShoulder", "LeftArm", "LeftArmRoll", "LeftForeArm", "LeftForeArmRoll", "LeftForeArmRoll1", "LeftHand",
  "RightShoulder", "RightArm", "RightArmRoll", "RightForeArm", "RightForeArmRoll", "RightForeArmRoll1", "RightHand",
  "LeftHandIndex1", "LeftHandIndex2", "LeftHandIndex3", "LeftHandMiddle1", "LeftHandMiddle2", "LeftHandMiddle3",
  "LeftHandPinky1", "LeftHandPinky2", "LeftHandPinky3", "LeftHandRing1", "LeftHandRing2", "LeftHandRing3",
  "LeftHandThumb1", "LeftHandThumb2", "LeftHandThumb3",
  "RightHandIndex1", "RightHandIndex2", "RightHandIndex3", "RightHandMiddle1", "RightHandMiddle2", "RightHandMiddle3",
  "RightHandPinky1", "RightHandPinky2", "RightHandPinky3", "RightHandRing1", "RightHandRing2", "RightHandRing3",
  "RightHandThumb1", "RightHandThumb2", "RightHandThumb3",
};
constexpr int kNamed = int(sizeof(kNames) / sizeof(kNames[0]));
constexpr int kHeadBone = 8, kHeadChildBone = 9, kFirstLegBone = 10, kLastLegBone = 17;
constexpr int kFirstNeckBone = 6;
constexpr int kUpperTorsoBones[] = {4, 5};
constexpr int kMidTorsoBone = 3;
constexpr int kLowerTorsoBones[] = {0, 1, 2};  // Hips, Pelvis, Spine
constexpr float kLowerTorsoStrafeFactor = 0.40f, kMidTorsoStrafeFactor = 0.20f;
constexpr float kNeckLookFactor = 0.20f, kUpperTorsoLookFactor = 0.15f, kMidTorsoLookFactor = 0.05f;
struct EyeLookLimits {
  float yaw, up, down;
};
constexpr EyeLookLimits AvatarEyeLimits(int faceRig) {
  constexpr float radians = kPi / 180.f;
  if (faceRig == 0) return {24.46f * radians, 16.94f * radians, 17.f * radians};
  if (faceRig == 1) return {21.88f * radians, 15.08f * radians, 14.96f * radians};
  return {20.f * radians, 12.f * radians, 12.f * radians};
}
struct EyeLookPoint {
  float yaw, pitch;
};
EyeLookPoint SampleEyeLookPoint(EyeLookLimits limits, bool moving, float tension, float yawDraw, float pitchDraw) {
  const float signedYaw = 2.f * yawDraw - 1.f;
  const float spread = std::clamp(tension, 0.f, 1.f);
  const float x = moving ? signedYaw * 0.24f :
      std::copysign(0.17f + (0.39f + 0.36f * spread) * std::fabs(signedYaw), signedYaw);
  const float verticalRoom = std::sqrt(std::max(0.f, 1.f - x * x));
  const float y = (2.f * pitchDraw - 1.f) * verticalRoom * (moving ? 0.20f : 0.42f + 0.36f * spread);
  return {x * limits.yaw, y * (y < 0.f ? limits.down : limits.up)};
}
EyeLookPoint EyeAnglesForTarget(const float direction[3], EyeLookLimits limits) {
  const float yaw = std::atan2(direction[0], direction[2]);
  const float pitch = std::atan2(direction[1], std::hypot(direction[0], direction[2]));
  return {std::clamp(yaw, -limits.yaw, limits.yaw), std::clamp(pitch, -limits.down, limits.up)};
}
constexpr std::array<int, 16> kCurlJoints{32, 33, 35, 36, 38, 39, 41, 42, 47, 48, 50, 51, 53, 54, 56, 57};

// ---------------- провод: тело STATE (после WHdr) ----------------
enum : uint8_t {
  F_HIDDEN = 1, F_POSE = 2, F_INDEX = 4, F_DEAD = 8, F_HIPS = 16, F_NOBODY = 32, F_SAMUELS = 64, F_HEAD_DELTA = 128,
};
#pragma pack(push, 1)
struct WState {
  uint64_t who;          // чьё тело (хост пересылает чужие как есть)
  uint32_t ts;           // NowMs отправителя
  uint16_t level;        // PupLevelHash его уровня
  uint8_t avatar, flags;
  uint32_t ent, inst;    // андроид: его ручка (+0x54/+0x58)
  float pos[3], yaw;     // персонаж +0x70, +0x174
  int16_t wq[4];         // мир модели: поворот (×32767)
  float wt[3];           //             перенос
  uint16_t restHips;     // высота Hips в позе привязки, мм (масштаб для другого скелета)
  int16_t hips[3];       // Hips (или корень) в пространстве модели, мм
  uint32_t skelHash;     // скелет (родители + число): «тот же скелет» — кости по номерам
  uint16_t nb;           // костей в позе: по номерам — все, по именам — kNamed
  uint8_t crouched;      // 0/1 for the human player animation tree
  uint8_t gazeActive;
  int16_t gazeYaw, gazePitch;  // radians multiplied by 10000
  char ident[12];        // human map floor after the terminator if it fits, then the damage sequence
};
#pragma pack(pop)
static_assert(sizeof(WState) == kMpStateHeaderBytes, "WState header size must match mp_world.h");
constexpr size_t kMapFloorByte = 10;
constexpr uint8_t kMapFloorTag = 0xa0;
// дальше: маска (nb бит), номер большей компоненты кватерниона (по 2 бита на кость), по 3 int16 на каждую кость из маски
constexpr float kQS = 32767.f / 0.70710678f;

using namespace PoseMath;
#ifdef ALIENMOD_DEV_TOOLS
bool s_nativeLegHook = false;
#endif
void EncQ(const Q& q, uint8_t& idx, int16_t c[3]) {
  const float v[4] = { q.x, q.y, q.z, q.w };
  int m = 0;
  for (int i = 1; i < 4; i++)
    if (std::fabs(v[i]) > std::fabs(v[m])) m = i;
  const float sg = v[m] < 0 ? -1.f : 1.f;
  int k = 0;
  for (int i = 0; i < 4; i++)
    if (i != m) c[k++] = int16_t(std::clamp(std::lround(v[i] * sg * kQS), -32767L, 32767L));
  idx = uint8_t(m);
}
Q DecQ(uint8_t idx, const int16_t c[3]) {
  float v[4];
  float sum = 0;
  int k = 0;
  for (int i = 0; i < 4; i++) {
    if (i == idx) continue;
    v[i] = float(c[k++]) / kQS;
    sum += v[i] * v[i];
  }
  v[idx & 3] = std::sqrt(std::max(0.f, 1.f - sum));
  return { v[0], v[1], v[2], v[3] };
}
inline int16_t Mm(float m) { return int16_t(std::clamp(std::lround(m * 1000.f), -32767L, 32767L)); }

Q PitchRotation(float angle) { return {-std::sin(angle * 0.5f), 0, 0, std::cos(angle * 0.5f)}; }
Q YawRotation(float angle) { return {0, std::sin(angle * 0.5f), 0, std::cos(angle * 0.5f)}; }
Q LimitedGazeRotation(const Q& direction, float weight, float maxDegrees) {
  const float axisLength = std::hypot(direction.x, direction.y, direction.z);
  if (axisLength < 1e-6f) return {0, 0, 0, 1};
  const float halfAngle = std::min(weight * std::atan2(axisLength, direction.w),
                                  maxDegrees * (kPi / 360.f));
  const float scale = std::sin(halfAngle) / axisLength;
  return {direction.x * scale, direction.y * scale, direction.z * scale, std::cos(halfAngle)};
}
float ForwardPitch(const Q& q) {
  const float y = 2.f * (q.y * q.z - q.w * q.x);
  const float x = 2.f * (q.x * q.z + q.w * q.y), z = 1.f - 2.f * (q.x * q.x + q.y * q.y);
  return std::atan2(y, std::hypot(x, z));
}
bool IsHeadBone(int index) { return index == kHeadBone || index == kHeadChildBone; }
bool IsHumanLookPoseBone(int index) { return IsHeadBone(index) || (index >= kFirstLegBone && index <= kLastLegBone); }
Q ApplyHeadDelta(const Q& delta, const Q& nativePose) { return QNorm(QMul(delta, nativePose)); }
void ApplyHumanPitch(float view, float actorYaw, Q& world, Q* bones, uint8_t* has) {
  world = YawRotation(actorYaw);
  const Q head = PitchRotation(std::isfinite(view) ? std::clamp(view, -1.30f, 1.30f) : 0.f);
  for (int i = 0; i < kNamed; ++i) {
    // The first-person pose already contains camera aim on the upper body.
    // Keep the receiver's native torso and arms and send only legs and head look.
    if (!IsHumanLookPoseBone(i)) has[i] = 0;
    else if (IsHeadBone(i)) bones[i] = head;
  }
}

// ---------------- скелет персонажа (поток игры заполняет) ----------------
struct Skel {
  addr skel = 0;
  int n = 0;
  int16_t par[kMaxB];
  uint32_t hash = 0;
  int16_t named[kNamed];
  bool relaxHands = false;
  int found = 0;         // сколько костей нашлось по именам
  int hips = -1;         // «Hips» или первый корень
  float restHips = 0;    // высота hips в позе привязки, м
  bool fromNames = false;
  std::array<Q, kLastLegBone - kFirstLegBone + 1> legRest{}, legParentRest{};
  bool legRestReady = false;
  Q modelRootRest{0, 0, 0, 1};
  float standingHips = 0.93f;
  std::array<Q, kNamed> namedModelRest{}, namedLocalRest{}, namedParentRest{};
  std::array<int, 2> eyes{-1, -1};
  std::array<Q, 2> eyeRest{};
  std::array<int, 4> lids{-1, -1, -1, -1};
  std::array<int, PhotoAnimationLibrary::FaceJoints.size()> expressionBones{};
  std::array<float, 3> faceUp{};
  std::array<float, kMaxB> browRestLift{};
  std::array<bool, kMaxB> pairedBrow{};
  int faceRig = -1;
};
// анимация персонажа = персонаж+0x3f0; поза слоя 7 — *(анимация+0x24c): +0 скелет, +0x10 поза модели, +0x14 число.
// hkaSkeleton: +0xc родители (int16), +0x18 кости (hkaBone по 8 байт: имя), +0x1c число, +0x24 поза привязки, +0x28 число
bool ReadSkel(addr ch, Skel& s) {  // поток игры (BoneIndex — функция игры)
  s.faceRig = -1;
  s.eyes.fill(-1);
  s.lids.fill(-1);
  s.expressionBones.fill(-1);
  s.browRestLift.fill(0.f);
  s.pairedBrow.fill(false);
  const addr anim = ch + 0x3f0;
  bool ok = Safe([&] {
    const addr P7 = rp(anim + 0x24c);
    s.skel = P7 ? rp(P7) : 0;
    if (!s.skel) return;
    s.n = rd<int>(s.skel + 0x1c);
    if (s.n <= 0 || s.n > kMaxB || rd<int>(P7 + 0x14) != s.n) {
      s.n = 0;
      return;
    }
    const addr par = rp(s.skel + 0xc);
    uint32_t h = 2166136261u ^ uint32_t(s.n);
    for (int i = 0; i < s.n; i++) {
      s.par[i] = rd<int16_t>(par + i * 2);
      h = (h ^ uint16_t(s.par[i])) * 16777619u;
    }
    s.hash = h;
  });
  if (!ok || !s.n) return false;
  // имена — из скелета; нет (вырезаны) — функцией игры «кость по имени»
  for (int k = 0; k < kNamed; k++) s.named[k] = -1;
  s.found = 0;
  s.fromNames = false;
  Safe([&] {
    const addr bones = rp(s.skel + 0x18);
    if (!bones) return;
    for (int i = 0; i < s.n; i++) {
      const addr np = rp(bones + i * 8) & ~addr(1);
      if (!np) continue;
      char nm[48];
      int l = 0;
      for (; l < 47; l++) {
        const char c = rd<char>(np + l);
        if (!c) break;
        nm[l] = c;
      }
      nm[l] = 0;
      for (int k = 0; k < kNamed; k++)
        if (s.named[k] < 0 && !_stricmp(nm, kNames[k])) s.named[k] = int16_t(i), s.found++, s.fromNames = true;
    }
  });
  if (!s.found)
    for (int k = 0; k < kNamed; k++) {
      int idx = -1;
      Safe([&] { idx = Fn<BoneIndexFn>(va::BoneIndex)(anim, kNames[k], 7); });
      if (idx >= 0 && idx < s.n) s.named[k] = int16_t(idx), s.found++;
    }
  s.hips = s.named[0];
  s.legRestReady = false;
  s.standingHips = 0.93f;
  if (s.n == 155 || s.n == 158) Safe([&] {
    const addr pose = rp(anim + 0x24c);
    const addr transforms = pose ? rp(pose + 0x10) : 0;
    if (transforms && s.hips >= 0 && !rd<uint8_t>(ch + 0x2af)) {
      const float y = rf(transforms + addr(s.hips) * 0x30 + 4);
      if (y >= 0.75f && y <= 1.15f) s.standingHips = y;
    }
    const addr ref = rp(s.skel + 0x24);
    if (!ref || rd<int>(s.skel + 0x28) != s.n) return;
    std::array<Q, kMaxB> model{};
    const auto rest = [&](int i) {
      const addr q = ref + addr(i) * 0x30 + 0x10;
      return QNorm(Q{rf(q), rf(q + 4), rf(q + 8), rf(q + 12)});
    };
    for (int i = 0; i < s.n; ++i) {
      const int parent = s.par[i];
      if (parent < -1 || parent >= i) return;
      const Q local = rest(i);
      model[i] = parent < 0 ? local : QMul(model[parent], local);
    }
    for (int k = kFirstLegBone; k <= kLastLegBone; ++k) {
      const int bone = s.named[k];
      if (bone < 0 || s.par[bone] < 0) return;
      s.legRest[k - kFirstLegBone] = rest(bone);
      s.legParentRest[k - kFirstLegBone] = model[s.par[bone]];
    }
    for (size_t k = 0; k < s.namedModelRest.size(); ++k) {
      const int bone = s.named[k];
      if (bone < 0) continue;
      const int parent = s.par[bone];
      s.namedModelRest[k] = model[bone];
      s.namedLocalRest[k] = rest(bone);
      s.namedParentRest[k] = parent >= 0 ? model[parent] : Q{0, 0, 0, 1};
    }
    s.modelRootRest = model[0];
    s.legRestReady = true;
  });
  if (s.legRestReady && (s.n == 155 || s.n == 158)) Safe([&] {
    const addr name = rp(s.skel + 8);
    if (!name) return;
    const char* rig = reinterpret_cast<const char*>(name);
    const int kind = !strcmp(rig, "TAYLOR") ? 0 : !strcmp(rig, "SAMUELS") ? 1 : -1;
    const int head = s.named[kHeadBone];
    if (kind < 0 || head < 0) return;
    const auto find = [&](const char* bone) {
      const int i = Fn<BoneIndexFn>(va::BoneIndex)(anim, bone, 7);
      if (i <= head || i >= s.n) return -1;
      for (int p = s.par[i]; p >= 0; p = s.par[p])
        if (p == head) return i;
      return -1;
    };
    s.eyes = {find("LeftEye"), find("RightEye")};
    s.lids = {find("LeftBottomLidNew"), find("LeftTopLidNew"), find("RightBottomLidNew"), find("RightTopLidNew")};
    for (size_t i = 0; i < s.expressionBones.size(); ++i)
      s.expressionBones[i] = find(PhotoAnimationLibrary::FaceJoints[i].name);
    if (s.eyes[0] < 0 || s.eyes[1] < 0) return;
    const addr ref = rp(s.skel + 0x24);
    for (size_t eye = 0; eye < s.eyes.size(); ++eye) {
      const addr q = ref + addr(s.eyes[eye]) * 0x30 + 0x10;
      s.eyeRest[eye] = QNorm({rf(q), rf(q + 4), rf(q + 8), rf(q + 12)});
    }
    const Q neutralHead = QMul(QConj(s.modelRootRest), s.namedModelRest[kHeadBone]);
    const float up[]{0.f, 1.f, 0.f};
    QRot(QConj(neutralHead), up, s.faceUp.data());
    for (const char* side : {"UpperBrow", "LowerBrow"}) {
      for (int part = 1; part <= 5; ++part) {
        char leftName[32], rightName[32];
        std::snprintf(leftName, sizeof leftName, "Left%s%d", side, part);
        std::snprintf(rightName, sizeof rightName, "Right%s%d", side, part);
        const int left = find(leftName), right = find(rightName);
        if (left < 0 || right < 0 || s.par[left] != head || s.par[right] != head) continue;
        const V3 l = rv3(ref + addr(left) * 0x30), r = rv3(ref + addr(right) * 0x30);
        const float lift = 0.5f * ((r.x - l.x) * s.faceUp[0] + (r.y - l.y) * s.faceUp[1] + (r.z - l.z) * s.faceUp[2]);
        s.browRestLift[left] = lift;
        s.browRestLift[right] = -lift;
        s.pairedBrow[left] = s.pairedBrow[right] = true;
      }
    }
    s.faceRig = kind;
  });
  if (s.hips < 0)
    for (int i = 0; i < s.n; i++)
      if (s.par[i] < 0) {
        s.hips = i;
        break;
      }
  // высота hips в позе привязки: цепочка от корня (поза привязки — локальная)
  s.restHips = 0;
  Safe([&] {
    const addr ref = rp(s.skel + 0x24);
    if (!ref || rd<int>(s.skel + 0x28) != s.n || s.hips < 0) return;
    int chain[kMaxB], cn = 0;
    for (int i = s.hips; i >= 0 && cn < kMaxB; i = s.par[i] < i ? s.par[i] : -1) chain[cn++] = i;
    float t[3] = { 0, 0, 0 };
    Q q{ 0, 0, 0, 1 };
    for (int k = cn - 1; k >= 0; k--) {
      const addr b = ref + chain[k] * 0x30;
      const float lt[3] = { rf(b), rf(b + 4), rf(b + 8) };
      float o[3];
      QRot(q, lt, o);
      t[0] += o[0], t[1] += o[1], t[2] += o[2];
      q = QMul(q, Q{ rf(b + 0x10), rf(b + 0x14), rf(b + 0x18), rf(b + 0x1c) });
    }
    if (t[1] > 0.1f && t[1] < 5.f) s.restHips = t[1];
  });
  return true;
}

void ReadAvatarKind(addr body, Skel& s) {
  Safe([&] {
    const uint32_t entity = rd<uint32_t>(body + 0x54);
    s.relaxHands = std::find(kMpHumanAvatarIds.begin() + kMpHumanSlots, kMpHumanAvatarIds.end(), entity) != kMpHumanAvatarIds.end();
  });
}

// ---------------- кадры и игроки ----------------
struct Frame {
  uint32_t ts = 0;
  ms_t recv = 0;
  uint8_t flags = 0, avatar = 0;
  uint8_t damageSequence = 0;
  bool crouched = false, gazeActive = false;
  int mapFloor = -1;
  int campaignSkin = MP_SKIN_AMANDA;
  float gazeYaw = 0.f, gazePitch = 0.f;
  uint32_t ent = 0, inst = 0;
  float pos[3]{}, yaw = 0, wt[3]{}, hips[3]{}, restHips = 0;
  Q wq{ 0, 0, 0, 1 };
  uint32_t skelHash = 0;
  int nb = 0;
  char ident[12]{};
  uint8_t has[kMaxB];
  Q q[kMaxB];
#ifdef ALIENMOD_DEV_TOOLS
  PhotoAnimationLibrary::HumanoidPose previewPose{};
  bool nativePreview = false;
#endif
};
struct AvatarHealthEdge {
  int previous = -1;
  bool Observe(int health) {
    const bool damaged = health >= 0 && previous >= 0 && health < previous;
    previous = health;
    return damaged;
  }
};
enum BodyKind { BK_NONE = 0, BK_ALIEN, BK_ANDROID, BK_NPC, BK_PLAYER, BK_SAME, BK_HUGGER, BK_MP_HUMAN };
struct PuppetGaze {
  bool active = false;
  float yaw = 0.f, pitch = 0.f;
};
struct AvatarFace {
  float yaw = 0.f, pitch = 0.f, blink = 0.f, attention = 0.f;
  V3 target{};
  V3 heldPoint{};
  float holdWeight = 0.f;
  const PhotoAnimationLibrary::FaceClips* clips = nullptr;
  std::array<float, size_t(PhotoAnimationLibrary::FaceExpression::Count)> expressions{};
#ifdef ALIENMOD_DEV_TOOLS
  std::array<float, size_t(PhotoAnimationLibrary::FacePreview::Count)> preview{};
#endif
};
#ifdef ALIENMOD_DEV_TOOLS
constexpr const char* kFacePreviewEn[]{"Automatic", "Neutral", "Normal", "Happy", "Sad", "Angry",
                                      "Scared", "Suspicious", "Wide-eyed", "Injured", "Impact"};
constexpr const char* kFacePreviewRu[]{"Авто", "Нейтральное", "Обычное", "Радость", "Печаль", "Злость",
                                      "Испуг", "Подозрение", "Широко открытые глаза", "Травма", "Удар"};
static_assert(std::size(kFacePreviewEn) == size_t(PhotoAnimationLibrary::FacePreview::Count));
static_assert(std::size(kFacePreviewRu) == std::size(kFacePreviewEn));
std::atomic<size_t> s_facePreview{0};
std::atomic<ms_t> s_facePreviewAt{0};
bool s_facePreviewActive = false, s_facePreviewLeft = false, s_facePreviewRight = false;
#endif
struct AvatarHands {
  const PhotoAnimationLibrary::HandIdlePose *from = nullptr, *to = nullptr;
  float blend = 0.f;
};
struct ViewActivity {
  bool valid = false;
  float yaw = 0.f, pitch = 0.f;
  V3 origin{};
  ms_t lastInput = 0;
};
ViewActivity s_viewActivity;
PuppetGaze s_viewGaze;  // published to the state sender under s_lock

struct Slot {
  bool used = false, ghost = false, forget = false;
  uint64_t who = 0;
  int avatar = 0;
  Frame fr[kFr];
  int head = -1, count = 0;
  ms_t lastRecv = 0;
  ms_t damageAt = 0;
  int32_t off = 0;   // NowMs здесь − NowMs там (минимум: задержка сети + разница часов)
  bool offOk = false;
  ms_t offRelaxAt = 0, fpsAt = 0;
  int pk = 0, fps = 0;
  // тело здесь (поток игры)
  addr body = 0;
  int kind = BK_NONE;
  Skel sk;
  bool aiTaken = false;
  int aiWas = 0, pref = 0;
  ms_t ventTryAt = 0, pickTryAt = 0;
  float dist = -1;
  bool worldLogged = false;
  bool nativeVisual = false;
  PuppetGaze gaze;
  AvatarFace face;
  AvatarHands hands;
  int moves = 0;
  bool same = false;                 // тот же персонаж в третьем лице
  bool attacking = false;            // его Чужой бьёт: кукла отпущена (поток игры пишет под s_lock)
  ms_t sameCheckAt = 0;              // изображает не «он же» — раз в 5 с: не появился ли тот же персонаж на уровне
  ms_t reportAt = 0;                 // отчёт в mp.log раз в 10 с: подмены позы, где на самом деле его тело
  uint32_t appliedWas = 0;
};
Slot s_slot[kSlots];
struct AlienEvent { uint64_t owner, victim; ms_t expires; int voice; bool localVictim; };
std::vector<AlienEvent> s_alienEvents;
std::atomic<ms_t> s_localCaptureRequested{0};
std::atomic<bool> s_captureInProgress{false};
struct AlienCapture {
  addr attacker = 0, victim = 0;
  uint64_t victimPeer = 0;
  ms_t began = 0;
  bool confirmed = false;
};
AlienCapture s_capture;
constexpr ms_t kHuntModelHold = 1800, kHuntRouteHold = 12000;
constexpr ms_t kHuntMovingRebuild = 40;
struct HuntSighting {
  addr body = 0;
  uint64_t who = 0;
  ms_t started = 0, last = 0;
  V3 position{};
  ms_t appearanceAt = 0;
};
std::array<HuntSighting, kMpHumanSlots> s_huntSightings{};
struct HuntRoute {
  std::vector<V3> points;
  std::vector<MpHuntFloorSegment> visible;
  V3 origin{}, target{};
  ms_t built = 0, nextMovingBuild = 0, sampled = 0, started = 0, last = 0;
};
HuntRoute s_huntRoute;
std::array<std::atomic<addr>, kMpHumanSlots> s_huntCandidates{};
std::atomic<bool> s_huntEnabled{false};
bool s_nativeHuntSight = false;
bool s_huntRoarPending = false;
std::atomic<bool> s_humanTransition{false};
ms_t s_humanTransitionUntil = 0;
struct HumanHeightSample {
  addr actor = 0;
  ms_t at = 0;
  float height = 0.f;
};
HumanHeightSample s_humanHeight;
std::array<uint64_t, kMpHumanSlots> s_passagePeers{};
std::atomic<addr> s_animKey[kSlots];      // анимация куклы — для горячего хука (без замка)
std::atomic<uint32_t> s_applied[kSlots];  // поз подменено (для меню)
std::atomic<bool> s_poseOk[kSlots];
std::atomic<bool> s_gazeApplied[kSlots]{};
std::atomic<unsigned> s_ventPoseFrame[kSlots]{};  // current frame, previous frame, blend byte; zero: standing
struct VentPoseLoop {
  unsigned start = 0, count = 0;
};
std::array<VentPoseLoop, 2> s_ventLoops{};
std::vector<PhotoAnimationLibrary::HumanoidPose> s_ventPoses;  // immutable after publication
struct VentPoseClock {
  addr actor = 0;
  bool moving = false;
  ms_t lastTick = 0;
  float seconds = 0.f;
  V3 previous{};
  bool hasPosition = false;
  unsigned transitionFrom = 0;
  ms_t transitionAt = 0;
};
std::array<VentPoseClock, kSlots> s_ventClocks{};
SRWLOCK s_lock = SRWLOCK_INIT;
struct Shared {
  Shared() { AcquireSRWLockShared(&s_lock); }
  ~Shared() { ReleaseSRWLockShared(&s_lock); }
};
struct Excl {
  Excl() { AcquireSRWLockExclusive(&s_lock); }
  ~Excl() { ReleaseSRWLockExclusive(&s_lock); }
};

PuppetGaze ReadCameraGaze(ms_t now, addr actor) {
  V3 origin{}, direction{};
  if (!actor || !ViewDir(origin, direction)) return {};
  const float yaw = std::atan2(direction.x, direction.z);
  const float pitch = std::atan2(direction.y, std::hypot(direction.x, direction.z));
  if (!std::isfinite(yaw) || !std::isfinite(pitch)) return {};
  V3 position = s_viewActivity.origin;
  Safe([&] { position = rv3(actor + 0x70); });
  auto& previous = s_viewActivity;
  const bool moved = !previous.valid ||
      std::fabs(WrapPi(yaw - previous.yaw)) > 0.006f || std::fabs(pitch - previous.pitch) > 0.006f ||
      std::hypot(position.x - previous.origin.x, position.y - previous.origin.y,
                 position.z - previous.origin.z) > 0.035f;
  const bool input = Down('W') || Down('A') || Down('S') || Down('D') ||
      Down(VK_UP) || Down(VK_DOWN) || Down(VK_LEFT) || Down(VK_RIGHT) ||
      Down(VK_CONTROL) || Down(VK_LBUTTON) || Down(VK_RBUTTON);
  if (!previous.valid || (GameFocused() && (moved || input))) previous = {true, yaw, pitch, position, now};
  return {now - previous.lastInput < 4500, yaw, pitch};
}

struct Mine { addr ch = 0; int avatar = 0; Skel sk; char fp[12]{}; };
Mine s_mine;  // своё тело (под s_lock)
Mine s_hostAlien;
std::atomic<bool> s_captureHostAlien{ false };
struct NpcMine { Mine m; uint32_t ent = 0, inst = 0; bool live = false; };
NpcMine s_npcMine[kNpcSlots];                 // NPC хоста для репликации (под s_lock)
std::atomic<bool> s_captureNpcs{ false };
char s_identHint[12]{};                    // кем играю — подсказка лобби (под s_lock)
bool s_identWeak = false;                  // подсказка — только если по своей модели не узнать
std::atomic<addr> s_myChar{ 0 };          // своё тело — для горячего хука удара
std::atomic<ms_t> s_meleeAllowUntil{ 0 };  // Чужому-кукле можно начать удар до этого времени
std::atomic<bool> s_active{ false }, s_ghost{ false }, s_ownsPlayer{ false };
std::atomic<int> s_myAvatar{ AV_HUMAN }, s_humanBody{ PB_AUTO };
std::atomic<bool> s_preferSamuels{ false };

// ---------------- интерполяция ----------------
struct Moment {
  const Frame *a = nullptr, *b = nullptr;
  float t = 1;
  uint8_t flags = 0;
  float pos[3]{}, yaw = 0, wt[3]{}, hips[3]{};
  Q wq{ 0, 0, 0, 1 };
};
bool Interp(const Slot& s, ms_t now, Moment& m) {  // под s_lock
  if (!s.count) return false;
  const uint32_t rts = uint32_t(now) - uint32_t(s.off) - uint32_t(kDelayMs);
  const Frame *newer = nullptr, *older = nullptr;
  for (int k = 0; k < s.count; k++) {
    const Frame* f = &s.fr[(s.head - k + kFr) % kFr];
    if (int32_t(f->ts - rts) > 0) newer = f;
    else {
      older = f;
      break;
    }
  }
  if (!older) older = newer;
  if (!newer) newer = older;
  float t = 1;
  if (newer != older) {
    const float span = float(int32_t(newer->ts - older->ts));
    t = span > 0 ? std::clamp(float(int32_t(rts - older->ts)) / span, 0.f, 1.f) : 1.f;
  }
  m.a = older, m.b = newer, m.t = t;
  m.flags = newer->flags;
  for (int i = 0; i < 3; i++) {
    m.pos[i] = older->pos[i] + (newer->pos[i] - older->pos[i]) * t;
    m.wt[i] = older->wt[i] + (newer->wt[i] - older->wt[i]) * t;
    m.hips[i] = older->hips[i] + (newer->hips[i] - older->hips[i]) * t;
  }
  m.yaw = older->yaw + WrapPi(newer->yaw - older->yaw) * t;
  m.wq = QNlerp(older->wq, newer->wq, t);
  return true;
}

// ---------------- приём ----------------
int SlotOf(uint64_t who, bool alloc) {  // под s_lock (исключительно)
  for (int i = 0; i < kSlots; i++)
    if (s_slot[i].used && s_slot[i].who == who) return i;
  if (!alloc) return -1;
  int begin, end;
  if (who == kGhostId) { begin = kGhostSlot; end = begin + 1; }
  else if (who == kMpHostAlienId) { begin = kHostAlienSlot; end = begin + 1; }
  else if (MpIsNpcId(who)) { begin = kNpcBase; end = kSlots; }
  else { begin = 0; end = kMpMaxClients; }
  for (int i = begin; i < end; i++)
    if (!s_slot[i].used && !s_slot[i].body) {
      Slot& s = s_slot[i];
      s.used = true, s.ghost = who == kGhostId, s.forget = false;
      s.who = who, s.count = 0, s.head = -1, s.offOk = false, s.pk = 0, s.fps = 0, s.lastRecv = 0, s.damageAt = 0;
      s.kind = BK_NONE, s.dist = -1, s.pickTryAt = 0, s.worldLogged = false;
      return i;
    }
  return -1;
}
#ifdef ALIENMOD_DEV_TOOLS
thread_local Frame s_tmp;  // The local peer also decodes on the game thread.
#else
Frame s_tmp;  // разбор пакета — только сетевой поток
#endif
bool OnState(const uint8_t* b, size_t n, uint64_t me, uint16_t level, bool ghost,
             uint64_t sender = 0, int senderAvatar = -1, int campaignSkin = -1
#ifdef ALIENMOD_DEV_TOOLS
             , const PhotoAnimationLibrary::HumanoidPose* preview = nullptr
#endif
             ) {
  if (n < sizeof(WState)) return false;
  WState h;
  memcpy(&h, b, sizeof h);
  if (!ghost && (h.who == me || h.who <= kGhostId)) return false;
  if ((h.who == kMpHostAlienId) != (sender == kMpHostAlienId)) return false;
  if (sender && (h.who != sender || h.avatar != senderAvatar)) return false;
  if (h.level != level || h.nb > kMaxB || h.avatar >= AV_COUNT || h.avatar == AV_SPECTATOR) return false;
  for (int i = 0; i < 3; ++i)
    if (!std::isfinite(h.pos[i]) || !std::isfinite(h.wt[i])) return false;
  if (!std::isfinite(h.yaw)) return false;

  if (h.crouched > 1 || h.gazeActive > 1 || ((h.crouched || h.gazeActive) && h.avatar != AV_HUMAN)) return false;
  if (std::abs(int(h.gazeYaw)) > 31416 || std::abs(int(h.gazePitch)) > 15708) return false;
  const bool posed = (h.flags & F_POSE) != 0;
  const size_t maskN = (size_t(h.nb) + 7) / 8, idxN = (size_t(h.nb) + 3) / 4;
  if (posed != (h.nb != 0)) return false;
  if (posed) {
    const size_t prefix = sizeof h + maskN + idxN;
    if (n < prefix) return false;
    const uint8_t* mask = b + sizeof h;
    size_t present = 0;
    for (int i = 0; i < h.nb; ++i) present += (mask[i >> 3] >> (i & 7)) & 1;
    if (n - prefix != present * 6) return false;
  } else if (n != sizeof h) return false;
  Frame& f = s_tmp;
#ifdef ALIENMOD_DEV_TOOLS
  f.nativePreview = preview != nullptr;
  if (preview) f.previewPose = *preview;
#endif
  f.ts = h.ts, f.recv = NowMs(), f.flags = h.flags, f.avatar = h.avatar, f.ent = h.ent, f.inst = h.inst;
  f.crouched = h.crouched != 0;
  f.gazeActive = h.gazeActive != 0;
  f.gazeYaw = h.gazeYaw / 10000.f;
  f.gazePitch = h.gazePitch / 10000.f;
  memcpy(f.pos, h.pos, sizeof f.pos);
  f.yaw = h.yaw;
  f.wq = QNorm({ h.wq[0] / 32767.f, h.wq[1] / 32767.f, h.wq[2] / 32767.f, h.wq[3] / 32767.f });
  memcpy(f.wt, h.wt, sizeof f.wt);
  f.restHips = h.restHips / 1000.f;
  for (int i = 0; i < 3; i++) f.hips[i] = h.hips[i] / 1000.f;
  f.skelHash = h.skelHash;
  f.nb = h.nb;
  memcpy(f.ident, h.ident, sizeof f.ident);
  f.damageSequence = h.avatar == AV_HUMAN ? uint8_t(h.ident[sizeof h.ident - 1]) : 0;
  f.mapFloor = -1;
  const uint8_t floor = uint8_t(h.ident[kMapFloorByte]) ^ kMapFloorTag;
  if (h.avatar == AV_HUMAN && floor < 6 && std::memchr(h.ident, 0, kMapFloorByte)) {
    f.mapFloor = floor;
    f.ident[kMapFloorByte] = 0;
  }
  f.ident[sizeof f.ident - 1] = 0;
  f.campaignSkin = MP_SKIN_AMANDA;
  if (h.avatar == AV_HUMAN) {
    if (MpNamedCampaignSkin(campaignSkin)) f.campaignSkin = campaignSkin;
    else if (campaignSkin < 0 && ((h.flags & F_SAMUELS) || std::strcmp(f.ident, "SAMUELS") == 0))
      f.campaignSkin = MP_SKIN_SAMUELS;
    else if (campaignSkin < 0 && std::strcmp(f.ident, "TAYLOR") == 0) f.campaignSkin = MP_SKIN_TAYLOR;
  }
  if (f.campaignSkin == MP_SKIN_SAMUELS) std::strcpy(f.ident, "SAMUELS");
  if (f.campaignSkin == MP_SKIN_TAYLOR) std::strcpy(f.ident, "TAYLOR");
  memset(f.has, 0, sizeof f.has);
  if (posed) {
    const uint8_t* mask = b + sizeof h;
    const uint8_t* idx = mask + maskN;
    const uint8_t* comp = idx + idxN;
    for (int i = 0; i < f.nb; i++) {
      if (!((mask[i >> 3] >> (i & 7)) & 1)) continue;
      int16_t c[3];
      memcpy(c, comp, 6);
      comp += 6;
      f.q[i] = DecQ((idx[i >> 2] >> ((i & 3) * 2)) & 3, c);
      f.has[i] = 1;
    }
  }
  const uint64_t who = ghost ? kGhostId : h.who;
  if (ghost) {  // «зеркало»: то же тело, только впереди
    const float dx = std::sin(f.yaw) * kGhostAhead, dz = std::cos(f.yaw) * kGhostAhead;
    f.pos[0] += dx, f.pos[2] += dz, f.wt[0] += dx, f.wt[2] += dz;
  }
  Excl l;
  const int si = SlotOf(who, true);
  if (si < 0) return true;  // Valid for peers even if the local puppet slots are full.
  Slot& s = s_slot[si];
  if (s.count && int32_t(f.ts - s.fr[s.head].ts) <= 0) return true;
  if (s.count && !(f.flags & F_NOBODY)) {
    const Frame& previous = s.fr[s.head];
    if (previous.ent != f.ent || previous.inst != f.inst || f.avatar != previous.avatar) s.damageAt = 0;
    else if (f.damageSequence && previous.damageSequence && previous.damageSequence != f.damageSequence)
      s.damageAt = f.recv;
  }
  s.avatar = f.avatar;
  s.head = (s.head + 1) % kFr;
  s.fr[s.head] = f;
  s.count = std::min(s.count + 1, kFr);
  s.lastRecv = f.recv;
  const int32_t off = int32_t(uint32_t(f.recv) - f.ts);
  if (!s.offOk || off < s.off) s.off = off, s.offOk = true, s.offRelaxAt = f.recv;
  else if (f.recv - s.offRelaxAt > 500) s.off += 2, s.offRelaxAt = f.recv;  // часы плывут / был редкий быстрый пакет
  s.pk++;
  if (f.recv - s.fpsAt >= 1000) s.fps = s.pk, s.pk = 0, s.fpsAt = f.recv;
  return true;
}

// ---------------- подмена позы (рабочие потоки рендера) ----------------
struct Target {
  int n = 0;
  int16_t par[kMaxB];
  uint8_t has[kMaxB];
  uint8_t headDelta[kMaxB];
  uint8_t localRotation[kMaxB];
  float upperWeight[kMaxB];
  Q upperBase[kMaxB];
  float localBlend = 1.f;
  bool useOwnWorld = false;
  PuppetGaze gaze;
  AvatarFace face;
  std::array<int, 2> eyes;
  std::array<Q, 2> eyeRest;
  std::array<int, 4> eyelids;
  std::array<int8_t, kMaxB> expressionTrack;
  std::array<float, 3> faceUp;
  std::array<float, kMaxB> browRestLift;
  std::array<bool, kMaxB> pairedBrow;
  EyeLookLimits eyeLimits = AvatarEyeLimits(-1);
  bool animateFace = false;
  int gazeMidTorso = -1, gazeTorso = -1, gazeNeck = -1, gazeHead = -1;
  bool gazeTorsoInheritsMid = false;
  Q gazeRootRest, gazeNeckRest, gazeHeadRest;
#ifdef ALIENMOD_DEV_TOOLS
  bool nativeLegPose = false;
  std::array<float, 2> footContact{};
#endif
  Q q[kMaxB];
  std::array<int16_t, kCurlJoints.size()> curlJoint{}, curlChild{};
  bool relaxHands = false;
  bool hips = false, hidden = false;
  int hipsIdx = -1;
  float hipsT[3]{};
  float hipsHeight = 0.f;
  Q ws{ 0, 0, 0, 1 };
  float wt[3]{};
};
bool BuildTarget(const Slot& s, ms_t now, Target& T) {  // под s_lock (разделяемо)
  Moment m;
  if (!s.body || s.forget || !s.sk.n || s.attacking || !Interp(s, now, m)) return false;
  T.n = s.sk.n;
  memcpy(T.par, s.sk.par, sizeof(int16_t) * size_t(T.n));
  memset(T.has, 0, size_t(T.n));
  memset(T.headDelta, 0, size_t(T.n));
  memset(T.localRotation, 0, size_t(T.n));
  std::fill_n(T.upperWeight, T.n, 0.f);
  T.localBlend = 1.f;
  T.useOwnWorld = false;
  T.gaze = {};
  T.animateFace = false;
#ifdef ALIENMOD_DEV_TOOLS
  T.nativeLegPose = false;
#endif
  T.relaxHands = false;
  T.hidden = (m.flags & F_HIDDEN) != 0;
  T.ws = m.wq;
  memcpy(T.wt, m.wt, sizeof T.wt);
  T.hips = false;
  T.hipsHeight = 0.f;
  T.hipsIdx = s.sk.hips;
  const Frame& a = *m.a;
  const Frame& b = *m.b;
  if (!(b.flags & F_POSE)) return true;
  constexpr auto poseFormat = F_POSE | F_INDEX | F_HEAD_DELTA;
  const bool same = (a.flags & poseFormat) == (b.flags & poseFormat) && a.nb == b.nb;
  auto rot = [&](int k) { return same && a.has[k] ? QNlerp(a.q[k], b.q[k], m.t) : b.q[k]; };
  float scale = 1;
  if (b.flags & F_INDEX) {  // тот же скелет — по номерам
    if (b.skelHash != s.sk.hash || b.nb != s.sk.n) return true;
    for (int i = 0; i < T.n; i++)
      if (b.has[i]) T.has[i] = 1, T.q[i] = rot(i);
  } else {  // по именам
    const bool headLook = (b.flags & F_HEAD_DELTA) != 0;
    for (int k = 0; k < kNamed && k < b.nb; k++) {
      const int own = s.sk.named[k];
      if (own < 0 || !b.has[k] || (headLook && !IsHumanLookPoseBone(k))) continue;
      T.has[own] = 1;
      T.headDelta[own] = headLook && IsHeadBone(k);
      T.q[own] = rot(k);
    }
    if (headLook && s.kind == BK_MP_HUMAN) {
      const int headBone = b.nb > kHeadBone && b.has[kHeadBone] ? kHeadBone : kHeadChildBone;
      const float pitch = headBone < b.nb && b.has[headBone] ? ForwardPitch(rot(headBone)) : 0.f;
      for (int k = kFirstNeckBone; k <= kHeadChildBone; ++k) {
        const int own = s.sk.named[k];
        if (own < 0) continue;
        T.q[own] = PitchRotation(pitch * (IsHeadBone(k) ? 1.f : kNeckLookFactor));
        T.headDelta[own] = T.has[own] = 1;
      }
      const auto nativeDelta = [&](int namedBone, const Q& delta) {
        const int own = s.sk.named[namedBone];
        if (own < 0) return;
        T.q[own] = delta;
        T.has[own] = T.headDelta[own] = 1;
      };
      float strafeYaw = 0.f;
      const float dx = b.pos[0] - a.pos[0], dz = b.pos[2] - a.pos[2];
      const float distance = std::hypot(dx, dz);
      const int32_t elapsedMs = int32_t(b.ts - a.ts);
      if (elapsedMs > 0 && distance > 0.001f && distance < 1.f) {
        const float side = std::cos(m.yaw) * dx - std::sin(m.yaw) * dz;
        const float forward = std::sin(m.yaw) * dx + std::cos(m.yaw) * dz;
        const float speed = distance * 1000.f / float(elapsedMs);
        const float activity = std::clamp(speed / 0.5f, 0.f, 1.f);
        // Backward steps keep the same facing, with only their lateral component turning the torso.
        strafeYaw = std::atan2(side, std::abs(forward)) * activity;
      }
      if (strafeYaw != 0.f) {
        const Q lowerYaw = YawRotation(strafeYaw * kLowerTorsoStrafeFactor);
        for (int k : kLowerTorsoBones) nativeDelta(k, lowerYaw);
      }
      const Q midYaw = YawRotation(strafeYaw * kMidTorsoStrafeFactor);
      nativeDelta(kMidTorsoBone, QMul(midYaw, PitchRotation(pitch * kMidTorsoLookFactor)));
      // These deltas are applied to model-space rotations. Carry the middle's
      // yaw through the chest and shoulders so the native pose cannot cancel it.
      for (int k : kUpperTorsoBones)
        nativeDelta(k, QMul(midYaw, PitchRotation(pitch * kUpperTorsoLookFactor)));
      for (int k = 18; k < 32; ++k) nativeDelta(k, midYaw);
#ifdef ALIENMOD_DEV_TOOLS
      if (b.nativePreview && s.sk.legRestReady) {
        const auto& pose = b.previewPose;
        const auto& previous = a.previewPose;
        const float weight = a.nativePreview ? previous.upperWeight + (pose.upperWeight - previous.upperWeight) * m.t : pose.upperWeight;
        for (int k = 2; weight > 0.f && k < int(pose.Count); ++k) {
          if (k >= 6 && k < 18) continue;
          const int own = s.sk.named[k];
          if (own < 0 || !pose.has[k]) continue;
          const Q delta = a.nativePreview && previous.has[k]
              ? QNlerp(previous.rotation[k], pose.rotation[k], m.t) : pose.rotation[k];
          T.upperBase[own] = QNorm(QMul(delta, s.sk.namedModelRest[k]));
          T.upperWeight[own] = weight;
        }
        for (int k = kFirstLegBone; k <= kLastLegBone; ++k) {
          const int own = s.sk.named[k];
          if (own < 0 || !pose.has[k]) continue;
          const Q delta = a.nativePreview && previous.has[k]
              ? QNlerp(previous.rotation[k], pose.rotation[k], m.t) : pose.rotation[k];
          const auto i = k - kFirstLegBone;
          const Q parent = s.sk.legParentRest[i];
          T.q[own] = QNorm(QMul(QMul(QMul(QConj(parent), delta), parent), s.sk.legRest[i]));
          T.has[own] = T.localRotation[own] = 1;
          T.headDelta[own] = 0;
        }
        T.hipsHeight = a.nativePreview
            ? previous.hipsHeight + (pose.hipsHeight - previous.hipsHeight) * m.t : pose.hipsHeight;
        for (size_t side = 0; side < T.footContact.size(); ++side)
          T.footContact[side] = a.nativePreview && m.t < 0.99f
              ? std::min(previous.footContact[side], pose.footContact[side]) : pose.footContact[side];
        T.nativeLegPose = true;
      }
#endif
      T.relaxHands = s.sk.relaxHands;
      if (T.relaxHands) {
        for (size_t i = 0; i < kCurlJoints.size(); ++i) {
          T.curlJoint[i] = s.sk.named[kCurlJoints[i]];
          T.curlChild[i] = s.sk.named[kCurlJoints[i] + 1];
        }
      }
    }
    if (s.sk.restHips > 0.1f && b.restHips > 0.1f) scale = s.sk.restHips / b.restHips;
  }
  if ((b.flags & F_HIPS) && T.hipsIdx >= 0) {
#ifdef ALIENMOD_DEV_TOOLS
    if (T.nativeLegPose) return true;
#endif
    T.hips = true;
    for (int i = 0; i < 3; i++) T.hipsT[i] = m.hips[i] * scale;
  }
  return true;
}
bool BuildNativeAvatarTarget(const Slot& s, const PhotoAnimationLibrary::HumanoidPose* pose, Target& t) {
  if (!s.sk.legRestReady || s.kind != BK_MP_HUMAN) return false;
  t.n = s.sk.n;
  std::copy_n(s.sk.par, t.n, t.par);
  std::fill_n(t.has, t.n, 0);
  std::fill_n(t.headDelta, t.n, 0);
  std::fill_n(t.localRotation, t.n, 0);
  std::fill_n(t.upperWeight, t.n, 0.f);
  t.useOwnWorld = true;
  t.localBlend = 1.f;
  t.hidden = t.hips = t.relaxHands = false;
  t.hipsIdx = pose ? s.sk.hips : -1;
  t.hipsHeight = pose ? s.sk.standingHips + pose->hipsHeight : 0.f;
  t.gaze = s.gaze;
  t.animateFace = s.sk.faceRig >= 0;
  t.face = s.face;
  t.eyes = s.sk.eyes;
  t.eyeLimits = AvatarEyeLimits(s.sk.faceRig);
  t.eyeRest = s.sk.eyeRest;
  t.eyelids = s.sk.lids;
  t.faceUp = s.sk.faceUp;
  std::copy_n(s.sk.browRestLift.begin(), t.n, t.browRestLift.begin());
  std::copy_n(s.sk.pairedBrow.begin(), t.n, t.pairedBrow.begin());
  std::fill_n(t.expressionTrack.begin(), t.n, int8_t{-1});
  for (size_t i = 0; i < s.sk.expressionBones.size(); ++i) {
    const int bone = s.sk.expressionBones[i];
    if (bone >= 0) t.expressionTrack[bone] = int8_t(i);
  }
  t.gazeMidTorso = s.sk.named[kMidTorsoBone];
  t.gazeTorso = -1;
  for (const int bone : kUpperTorsoBones) {
    if (s.sk.named[bone] < 0) continue;
    t.gazeTorso = s.sk.named[bone];
    break;
  }
  t.gazeTorsoInheritsMid = false;
  if (t.gazeTorso >= 0 && t.gazeMidTorso >= 0) {
    for (int p = t.par[t.gazeTorso]; p >= 0; p = t.par[p]) {
      if (p != t.gazeMidTorso) continue;
      t.gazeTorsoInheritsMid = true;
      break;
    }
  }
  t.gazeNeck = s.sk.named[kFirstNeckBone];
  const int head = s.sk.named[kHeadBone] >= 0 ? kHeadBone : kHeadChildBone;
  t.gazeHead = s.sk.named[head];
  t.gazeRootRest = s.sk.modelRootRest;
  t.gazeNeckRest = s.sk.namedModelRest[kFirstNeckBone];
  t.gazeHeadRest = s.sk.namedModelRest[head];
#ifdef ALIENMOD_DEV_TOOLS
  t.nativeLegPose = false;
#endif
  if (pose) {
    for (size_t k = 0; k < pose->Count; ++k) {
      const int own = s.sk.named[k];
      if (own < 0 || !pose->has[k]) continue;
      const Q parent = s.sk.namedParentRest[k];
      const Q delta = QMul(QMul(QConj(parent), pose->rotation[k]), parent);
      t.q[own] = QNorm(QMul(delta, s.sk.namedLocalRest[k]));
      t.has[own] = t.localRotation[own] = 1;
    }
  }
  if (s.hands.from) {
    constexpr int joints = PhotoAnimationLibrary::HandIdleJointsPerSide;
    constexpr int firstWrist = 24;
    constexpr int firstFinger = 32;
    static_assert(firstFinger + 2 * (joints - 1) == kNamed);
    for (int i = 0; i < 2 * joints; ++i) {
      const int side = i / joints, joint = i % joints;
      const int k = joint == 0 ? firstWrist + side * 7 : firstFinger + side * (joints - 1) + joint - 1;
      const int own = s.sk.named[k];
      if (own < 0) continue;
      const Q turn = QNlerp((*s.hands.from)[i], (*s.hands.to)[i], s.hands.blend);
      const Q parent = s.sk.namedParentRest[k];
      const Q delta = QMul(QMul(QConj(parent), turn), parent);
      t.q[own] = QNorm(QMul(delta, s.sk.namedLocalRest[k]));
      t.has[own] = t.localRotation[own] = 1;
    }
  }
  return pose || t.gaze.active || t.animateFace || s.hands.from;
}

struct X { float t[3]; Q q; float s[3]; };
#ifdef ALIENMOD_DEV_TOOLS
std::atomic<addr> s_probeRestAnim{0};
std::atomic<bool> s_probeRestReported{false};
std::array<std::atomic<addr>, 2> s_calibrationAnim{};
std::array<std::atomic<bool>, 2> s_calibrationReported{};
std::array<std::atomic<int>, 2> s_calibrationYaw{}, s_calibrationPitch{};
struct EyeCalibration {
  bool hasObserver = false;
  V3 observer{};
  float pitch = 0.f;
};
EyeCalibration s_calibrationEyes;
constexpr float kCalibrationYawLimit = 45.f * kPi / 180.f;
constexpr float kCalibrationPitchLimit = 35.f * kPi / 180.f;
float CalibrationEyePitch(int faceRig) {
  if (faceRig < 0) return s_calibrationEyes.pitch;
  const auto limits = AvatarEyeLimits(faceRig);
  return std::clamp(s_calibrationEyes.pitch, -limits.down, limits.up);
}

void RotateReferenceBranch(X* model, addr parents, int count, int joint, const Q& turn) {
  const X pivot = model[joint];
  bool follows[kMaxB]{};
  follows[joint] = true;
  for (int i = joint; i < count; ++i) {
    const int parent = rd<int16_t>(parents + i * 2);
    if (i != joint && (parent < joint || !follows[parent])) continue;
    follows[i] = true;
    X& bone = model[i];
    const float relative[]{bone.t[0] - pivot.t[0], bone.t[1] - pivot.t[1], bone.t[2] - pivot.t[2]};
    float rotated[3]{};
    QRot(turn, relative, rotated);
    for (int axis = 0; axis < 3; ++axis) bone.t[axis] = pivot.t[axis] + rotated[axis];
    bone.q = QNorm(QMul(turn, bone.q));
  }
}

void StraightenCalibrationArm(X* model, addr parents, int count, int joint, int end, float side) {
  const X& pivot = model[joint];
  const X& tip = model[end];
  const float dx = tip.t[0] - pivot.t[0], dy = tip.t[1] - pivot.t[1], dz = tip.t[2] - pivot.t[2];
  const Q turn = QNorm({0.f, dz * side, -dy * side, std::hypot(dx, dy, dz) + dx * side});
  RotateReferenceBranch(model, parents, count, joint, turn);
}

bool ApplyReferencePose(addr anim, const Skel* calibration = nullptr, float* yawOut = nullptr) {
  const addr pose = rp(anim + 0x24c);
  if (!pose) return false;
  const addr skeleton = rp(pose);
  if (!skeleton) return false;
  const int count = rd<int>(skeleton + 0x1c);
  const addr parents = rp(skeleton + 0xc), rest = rp(skeleton + 0x24);
  if (!parents || !rest || count <= 0 || count > kMaxB || rd<int>(skeleton + 0x28) != count) return false;

  X model[kMaxB];
  for (int i = 0; i < count; ++i) {
    const addr bone = rest + addr(i) * 0x30;
    const int parent = rd<int16_t>(parents + i * 2);
    if (parent < -1 || parent >= i) return false;
    X local{{rf(bone), rf(bone + 4), rf(bone + 8)},
            {rf(bone + 0x10), rf(bone + 0x14), rf(bone + 0x18), rf(bone + 0x1c)},
            {rf(bone + 0x20), rf(bone + 0x24), rf(bone + 0x28)}};
    for (int axis = 0; axis < 3; ++axis)
      if (!std::isfinite(local.t[axis]) || !std::isfinite(local.s[axis])) return false;
    if (!std::isfinite(local.q.x) || !std::isfinite(local.q.y) || !std::isfinite(local.q.z) || !std::isfinite(local.q.w)) return false;
    local.q = QNorm(local.q);
    if (calibration && i == 0) local.q = {0, 0, 0, 1};
    model[i] = local;
    if (parent < 0) continue;
    const X& p = model[parent];
    X& m = model[i];
    float scaled[3], rotated[3];
    for (int axis = 0; axis < 3; ++axis) scaled[axis] = p.s[axis] * local.t[axis];
    QRot(p.q, scaled, rotated);
    for (int axis = 0; axis < 3; ++axis) {
      m.t[axis] = p.t[axis] + rotated[axis];
      m.s[axis] = p.s[axis] * local.s[axis];
    }
    m.q = QNorm(QMul(p.q, local.q));
  }
  if (calibration) {
    // The models bind in an A-pose. Raise the arms and straighten the elbows for calibration.
    constexpr int arms[][3]{{19, 21, 24}, {26, 28, 31}};
    for (const auto& arm : arms) {
      const int upper = calibration->named[arm[0]], forearm = calibration->named[arm[1]], hand = calibration->named[arm[2]];
      if (upper < 0 || forearm <= upper || hand <= forearm || hand >= count) return false;
      const float side = model[forearm].t[0] > model[upper].t[0] ? 1.f : -1.f;
      StraightenCalibrationArm(model, parents, count, upper, forearm, side);
      StraightenCalibrationArm(model, parents, count, forearm, hand, side);
    }
    float yaw = 0.f;
    if (s_calibrationEyes.hasObserver && calibration->eyes[0] >= 0 && calibration->eyes[1] >= 0) {
      float world[16];
      for (int i = 0; i < 16; ++i) world[i] = rf(anim + 0x10 + addr(i) * 4);
      const auto& observer = s_calibrationEyes.observer;
      const float delta[]{observer.x - world[12], observer.y - world[13], observer.z - world[14]};
      float target[3]{};
      QRot(QConj(QFromRowMatrix(world)), delta, target);
      const auto& left = model[calibration->eyes[0]];
      const auto& right = model[calibration->eyes[1]];
      const float x = target[0] - 0.5f * (left.t[0] + right.t[0]);
      const float z = target[2] - 0.5f * (left.t[2] + right.t[2]);
      const int rig = calibration->faceRig;
      const float limit = rig >= 0 ? AvatarEyeLimits(rig).yaw : kCalibrationYawLimit;
      yaw = std::clamp(std::atan2(x, z), -limit, limit);
    }
    const Q gaze = QMul(YawRotation(yaw), PitchRotation(CalibrationEyePitch(calibration->faceRig)));
    for (const int eye : calibration->eyes)
      if (eye >= 0 && eye < count) RotateReferenceBranch(model, parents, count, eye, gaze);
    *yawOut = yaw;
  }

  const addr header = Fn<PoseSyncFn>(kPoseSync)(pose);
  const addr output = header ? rp(header) : 0;
  if (!output || rd<int>(header + 4) != count) return false;
  for (int i = 0; i < count; ++i) {
    const addr bone = output + addr(i) * 0x30;
    const X& m = model[i];
    for (int axis = 0; axis < 3; ++axis) {
      wf(bone + addr(axis) * 4, m.t[axis]);
      wf(bone + 0x20 + addr(axis) * 4, m.s[axis]);
    }
    wf(bone + 0x10, m.q.x), wf(bone + 0x14, m.q.y), wf(bone + 0x18, m.q.z), wf(bone + 0x1c, m.q.w);
  }
  return true;
}
#endif
bool AvatarIsInLocomotion(addr actor) {
  const addr action = rp(actor + 0x36c);
  if (!action) return false;
  const auto primary = rd<uint8_t>(action + 0x1a);
  return primary == 1 || primary == 13 || primary == 18 || (primary >= 55 && primary <= 59);
}
bool AvatarAnimationAllowsGaze(addr actor) {
  if (!AvatarIsInLocomotion(actor)) return false;
  const addr secondary = rp(actor + va::SecActOff + 2 * 8);
  if (!secondary) return true;
  const auto type = rd<uint16_t>(secondary + 0x1e);
  return type != 0x13 && (type < 0x0f || type > 0x12 || !rd<uint8_t>(actor + va::CharLookValid));
}

bool ApplyTarget(addr anim, const Target& T, bool& gazeApplied) {  // под Safe, без s_lock
  const addr P7 = rp(anim + 0x24c);
  if (!P7) return false;
  const addr hdr = Fn<PoseSyncFn>(kPoseSync)(P7);  // синхронизировать позу модели (игра сделает то же сразу после)
  if (!hdr) return false;
  const addr arr = rp(hdr);
  const addr nativeLocal = rp(P7 + 4);
  const addr faceSkeleton = T.animateFace ? rp(P7) : 0;
  const addr faceRest = faceSkeleton ? rp(faceSkeleton + 0x24) : 0;
  const int n = rd<int>(hdr + 4);
  if (!arr || n != T.n) return false;
  float a[16];
  for (int k = 0; k < 16; k++) a[k] = rf(anim + 0x10 + addr(k) * 4);
  const Q qw = QFromRowMatrix(a);
  const float tw[3] = { a[12], a[13], a[14] };
  // поправка: тело на экране — там и так, как у него: M' = conj(qw)·qs·M, t' = conj(qw)(ts − tw)
  const Q cw = QConj(qw), qc = T.useOwnWorld ? Q{0, 0, 0, 1} : QNorm(QMul(cw, T.ws));
  float tc[3]{};
  if (!T.useOwnWorld) {
    const float dt[3] = { T.wt[0] - tw[0], T.wt[1] - tw[1], T.wt[2] - tw[2] };
    QRot(cw, dt, tc);
  }
  if (T.hidden) {  // в вентиляции: все кости в одну точку, масштаб 0
    for (int i = 0; i < n; i++) {
      const addr b = arr + addr(i) * 0x30;
      wf(b, tc[0]), wf(b + 4, tc[1]), wf(b + 8, tc[2]);
      wf(b + 0x20, 0.f), wf(b + 0x24, 0.f), wf(b + 0x28, 0.f);
    }
    return true;
  }
  static thread_local X* L = nullptr;  // своя поза в локальном виде (у каждого рабочего потока свой буфер)
  if (!L) L = static_cast<X*>(HeapAlloc(GetProcessHeap(), 0, sizeof(X) * kMaxB));
  if (!L) return false;
  const auto loadTransform = [](addr b, X& x) {
    x.t[0] = rf(b), x.t[1] = rf(b + 4), x.t[2] = rf(b + 8);
    x.q = { rf(b + 0x10), rf(b + 0x14), rf(b + 0x18), rf(b + 0x1c) };
    x.s[0] = rf(b + 0x20), x.s[1] = rf(b + 0x24), x.s[2] = rf(b + 0x28);
  };
  const auto load = [&](int i, X& x) { loadTransform(arr + addr(i) * 0x30, x); };
  for (int i = 0; i < n; i++) {  // локальная = (модель родителя)^-1 · модель
    X m;
    load(i, m);
    const int p = T.par[i];
    if (p < 0 || p >= i) {
      L[i] = m;
      continue;
    }
    X pm;
    load(p, pm);
    const Q ci = QConj(pm.q);
    const float d[3] = { m.t[0] - pm.t[0], m.t[1] - pm.t[1], m.t[2] - pm.t[2] };
    float lt[3];
    QRot(ci, d, lt);
    X& l = L[i];
    for (int k = 0; k < 3; k++) {
      const float ps = std::fabs(pm.s[k]) > 1e-6f ? pm.s[k] : 1.f;
      l.t[k] = lt[k] / ps, l.s[k] = m.s[k] / ps;
    }
    l.q = QMul(ci, m.q);
  }
  if (T.relaxHands) {
    for (size_t i = 0; i < kCurlJoints.size(); ++i) {
      const int joint = T.curlJoint[i], child = T.curlChild[i];
      if (joint < 0 || child < 0 || T.par[child] != joint) continue;
      X finger, tip;
      load(joint, finger);
      load(child, tip);
      const float axis[3] = {tip.t[2] - finger.t[2], 0, finger.t[0] - tip.t[0]};
      const float length = std::hypot(axis[0], axis[2]);
      if (!std::isfinite(length) || length < 0.001f) continue;
      float local[3];
      QRot(QConj(QNorm(finger.q)), axis, local);
      const float half = i % 2 == 0 ? 0.11f : 0.15f;
      const float factor = std::sin(half) / length;
      L[joint].q = QMul(L[joint].q, {local[0] * factor, local[1] * factor, local[2] * factor, std::cos(half)});
    }
  }
  Q midTorsoLook{}, torsoLook{}, neckLook{}, headLook{};
  Q eyeLook{0, 0, 0, 1};
  const bool animationOwnsHead = T.useOwnWorld && !AvatarAnimationAllowsGaze(anim - 0x3f0);
  const bool facialLocomotion = T.animateFace && T.face.clips && AvatarIsInLocomotion(anim - 0x3f0);
  const size_t impact = size_t(PhotoAnimationLibrary::FaceExpression::Impact);
  const bool impactActive = T.face.expressions[impact] > 0.001f;
  const bool expressionActive = (facialLocomotion || impactActive) &&
      std::any_of(T.face.expressions.begin(), T.face.expressions.end(), [](float weight) { return weight > 0.001f; }) &&
      nativeLocal;
#ifdef ALIENMOD_DEV_TOOLS
  const bool previewActive = facialLocomotion && nativeLocal &&
      std::any_of(T.face.preview.begin(), T.face.preview.end(), [](float weight) { return weight > 0.001f; });
  const bool upperFaceActive = previewActive || expressionActive;
#else
  const bool upperFaceActive = expressionActive;
#endif
  const bool follow = T.gaze.active && !animationOwnsHead;
  gazeApplied = follow && (T.gazeMidTorso >= 0 || T.gazeTorso >= 0 || T.gazeNeck >= 0 || T.gazeHead >= 0);
  if (follow) {
    const float cosPitch = std::cos(T.gaze.pitch);
    const float worldDirection[3]{std::sin(T.gaze.yaw) * cosPitch, std::sin(T.gaze.pitch),
                                  std::cos(T.gaze.yaw) * cosPitch};
    float direction[3]{};
    QRot(cw, worldDirection, direction);
    const float yaw = std::atan2(direction[0], direction[2]);
    const float pitch = std::atan2(direction[1], std::hypot(direction[0], direction[2]));
    const Q look = QMul(YawRotation(yaw), PitchRotation(pitch));
    const Q rootBasis = QMul(L[0].q, QConj(T.gazeRootRest));
    midTorsoLook = LimitedGazeRotation(look, 0.05f, 30.f);
    torsoLook = LimitedGazeRotation(look, 0.20f, 30.f);
    // The upper torso already receives its ancestor's camera turn.
    if (T.gazeTorsoInheritsMid) torsoLook = QMul(torsoLook, QConj(midTorsoLook));
    neckLook = QNorm(QMul(LimitedGazeRotation(look, 0.40f, 20.f), QMul(rootBasis, T.gazeNeckRest)));
    headLook = QNorm(QMul(LimitedGazeRotation(look, 1.f, 80.f), QMul(rootBasis, T.gazeHeadRest)));
  }
  for (int i = 0; i < n; i++) {  // новая поза модели: повороты — его, длины костей — свои; родители раньше детей
    const int p = T.par[i];
    X m = L[i];
    if (nativeLocal && follow && (i == T.gazeMidTorso || i == T.gazeTorso)) {
      const addr q = nativeLocal + addr(i) * 0x30 + 0x10;
      m.q = QNorm({rf(q), rf(q + 4), rf(q + 8), rf(q + 12)});
    }
    if (nativeLocal && T.animateFace && T.face.clips) {
      const auto lid = std::find(T.eyelids.begin(), T.eyelids.end(), i);
      const bool isLid = lid != T.eyelids.end();
      const int expression = T.expressionTrack[i];
      const int browPartner = expression >= 0 ?
          PhotoAnimationLibrary::OppositeBrowTrack(PhotoAnimationLibrary::FaceJoints[expression].source) : -1;
      const bool matchedBrow = (facialLocomotion || impactActive) && faceRest && (T.pairedBrow[i] || browPartner >= 0);
      if (isLid || matchedBrow || (upperFaceActive && expression >= 0)) {
        // Rebase additive layers on the native pose, which is not changed by repeated model submissions.
        const addr base = matchedBrow ? faceRest : nativeLocal;
        loadTransform(base + addr(i) * 0x30, m);
        const Q neutral{0, 0, 0, 1};
        const auto apply = [&](const ReplayPose::Bone& delta, float weight) {
          m.q = QNorm(QMul(m.q, QNlerp(neutral, delta.rotation, weight)));
          for (int axis = 0; axis < 3; ++axis) m.t[axis] += delta.translation[axis] * weight;
        };
        if (matchedBrow)
          for (int axis = 0; axis < 3; ++axis) m.t[axis] += T.faceUp[axis] * T.browRestLift[i];
        const auto applyExpression = [&](const PhotoAnimationLibrary::ExpressionPose& pose, float weight) {
          if (!matchedBrow || browPartner < 0) {
            apply(pose[expression], weight);
            return;
          }
          float lift = 0.f;
          for (int axis = 0; axis < 3; ++axis)
            lift += 0.5f * (pose[expression].translation[axis] + pose[browPartner].translation[axis]) * T.faceUp[axis];
          for (int axis = 0; axis < 3; ++axis) m.t[axis] += T.faceUp[axis] * lift * weight;
        };
        if (expressionActive && expression >= 0) {
          for (size_t layer = 0; layer < T.face.expressions.size(); ++layer) {
            if (!facialLocomotion && layer != impact) continue;
            const float influence = isLid ? 1.f - T.face.blink : 1.f;
            const float weight = T.face.expressions[layer] * influence;
            if (weight <= 0.001f || !T.face.clips->expressionReady[layer]) continue;
            applyExpression(T.face.clips->expressions[layer], weight);
          }
        }
#ifdef ALIENMOD_DEV_TOOLS
        if (previewActive && expression >= 0) {
          for (size_t layer = 0; layer < T.face.preview.size(); ++layer) {
            const float weight = T.face.preview[layer] * (isLid ? 1.f - T.face.blink : 1.f);
            if (weight > 0.001f && T.face.clips->previewReady[layer])
              applyExpression(T.face.clips->preview[layer], weight);
          }
        }
#endif
        if (isLid) apply(T.face.clips->blink[lid - T.eyelids.begin()], T.face.blink);
      }
    }
    const bool preserveNativeRotation = animationOwnsHead && (i == T.gazeNeck || i == T.gazeHead);
    if (T.localRotation[i] && !preserveNativeRotation) m.q = QNlerp(m.q, T.q[i], T.localBlend);
    if (p >= 0 && p < i) {
      const X& P = L[p];  // уже новая
      const float st[3] = { P.s[0] * m.t[0], P.s[1] * m.t[1], P.s[2] * m.t[2] };
      float o[3];
      QRot(P.q, st, o);
      for (int k = 0; k < 3; k++) m.t[k] = P.t[k] + o[k], m.s[k] = P.s[k] * m.s[k];
      m.q = QMul(P.q, m.q);
    }
    if (T.upperWeight[i] > 0.f) {
      X nativePose;
      load(i, nativePose);
      m.q = QNlerp(nativePose.q, T.upperBase[i], T.upperWeight[i]);
      if (T.headDelta[i]) m.q = ApplyHeadDelta(T.q[i], m.q);
    } else if (T.headDelta[i]) {
      X nativePose;
      load(i, nativePose);
      m.q = ApplyHeadDelta(T.q[i], nativePose.q);
    } else if (T.has[i] && !T.localRotation[i]) m.q = T.q[i];
    if (follow && i == T.gazeMidTorso) m.q = QNorm(QMul(midTorsoLook, m.q));
    if (follow && i == T.gazeTorso) m.q = QNorm(QMul(torsoLook, m.q));
    if (follow && i == T.gazeNeck) m.q = neckLook;
    if (follow && i == T.gazeHead) m.q = headLook;
    if (T.animateFace && i == T.gazeHead) {
      const Q neutralHead = QMul(QConj(T.gazeRootRest), T.gazeHeadRest);
      const Q headBasis = QNorm(QMul(m.q, QConj(neutralHead)));
      float yaw = T.face.yaw, pitch = T.face.pitch;
      const auto aimAt = [&](const V3& point, float weight, bool retainPointBehindHead) {
        if (weight <= 0.f) return;
        const float delta[3]{point.x - tw[0], point.y - tw[1], point.z - tw[2]};
        float target[3]{}, fromHead[3]{}, direction[3]{};
        QRot(cw, delta, target);
        for (int axis = 0; axis < 3; ++axis) fromHead[axis] = target[axis] - m.t[axis];
        QRot(QConj(headBasis), fromHead, direction);
        if (!retainPointBehindHead && direction[2] <= 0.f) return;
        const auto angles = EyeAnglesForTarget(direction, T.eyeLimits);
        yaw += (angles.yaw - yaw) * weight;
        pitch += (angles.pitch - pitch) * weight;
      };
      aimAt(T.face.heldPoint, T.face.holdWeight, true);
      aimAt(T.face.target, T.face.attention, false);
      eyeLook = QMul(QMul(headBasis, QMul(YawRotation(yaw), PitchRotation(pitch))), QConj(headBasis));
    }
    if (T.animateFace && (i == T.eyes[0] || i == T.eyes[1]))
      m.q = QNorm(QMul(eyeLook, QMul(L[p].q, T.eyeRest[i == T.eyes[1]])));
    if (i == T.hipsIdx) {
      if (T.hips) memcpy(m.t, T.hipsT, sizeof m.t);
      if (T.useOwnWorld) m.t[1] = T.hipsHeight;
      else m.t[1] += T.hipsHeight;
    }
    L[i] = m;
  }
  for (int i = 0; i < n; i++) {
    const X& m = L[i];
    float o[3];
    QRot(qc, m.t, o);
    const Q q = QNorm(QMul(qc, m.q));
    const addr b = arr + addr(i) * 0x30;
    wf(b, o[0] + tc[0]), wf(b + 4, o[1] + tc[1]), wf(b + 8, o[2] + tc[2]);
    wf(b + 0x10, q.x), wf(b + 0x14, q.y), wf(b + 0x18, q.z), wf(b + 0x1c, q.w);
  }
  return true;
}
#ifdef ALIENMOD_DEV_TOOLS
thread_local std::array<float, 2> s_ikFootContact{};
#endif
void ApplyPuppetPose(addr anim, bool beforeIk = false) {  // горячий: рабочий поток рендера
  int si = -1;
  for (int i = 0; i < kSlots; i++)
    if (anim && s_animKey[i].load(std::memory_order_relaxed) == anim) {
      si = i;
      break;
    }
  if (si < 0) return;
  static thread_local Target* T = nullptr;
  if (!T) T = static_cast<Target*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Target)));
  if (!T) return;
  bool ok;
  {
    Shared l;
    const Slot& s = s_slot[si];
    const unsigned ventState = s_ventPoseFrame[si].load();
    const unsigned frame = ventState & 0xffu, from = (ventState >> 8) & 0xffu;
    ok = false;
    if (s.body && s.body + 0x3f0 == anim) {
      if (!s.nativeVisual) {
        ok = BuildTarget(s, NowMs(), *T);
      } else if (!beforeIk && !frame) {
        ok = BuildNativeAvatarTarget(s, nullptr, *T);
      } else if (!beforeIk) {
        auto pose = s_ventPoses[frame - 1];
        if (from) {
          const auto& previous = s_ventPoses[from - 1];
          const float blend = float(ventState >> 16) / 255.f;
          for (size_t k = 0; k < pose.Count; ++k)
            if (previous.has[k] && pose.has[k])
              pose.rotation[k] = QNlerp(previous.rotation[k], pose.rotation[k], blend);
          pose.hipsHeight = previous.hipsHeight + (pose.hipsHeight - previous.hipsHeight) * blend;
        }
        ok = BuildNativeAvatarTarget(s, &pose, *T);
      }
    }
  }
  if (!ok) return;
#ifdef ALIENMOD_DEV_TOOLS
  if (beforeIk != T->nativeLegPose) return;
#endif
  bool pose = false;
  for (int i = 0; i < T->n && !pose; i++) pose = T->has[i] != 0;
  bool applied = false, gazeApplied = false;
  if (Safe([&] { applied = ApplyTarget(anim, *T, gazeApplied); }) && applied) {
#ifdef ALIENMOD_DEV_TOOLS
    if (beforeIk) s_ikFootContact = T->footContact;
#endif
    s_applied[si].fetch_add(1, std::memory_order_relaxed);
  }
  s_gazeApplied[si].store(applied && gazeApplied, std::memory_order_relaxed);
  s_poseOk[si].store(applied && (pose || gazeApplied || T->animateFace), std::memory_order_relaxed);
}

void OnAnimWorldLeave(Invocation& inv) {
#ifdef ALIENMOD_DEV_TOOLS
  if (inv.ecx && s_probeRestAnim.load() == inv.ecx) {
    bool applied = false;
    if (Safe([&] { applied = ApplyReferencePose(inv.ecx); }) && applied && !s_probeRestReported.exchange(true))
      Log("mp avatar probe: skeleton reference pose applied");
    return;
  }
  for (size_t i = 0; i < s_calibrationAnim.size(); ++i) {
    if (!inv.ecx || s_calibrationAnim[i].load() != inv.ecx) continue;
    Shared lock;
    const auto& slot = s_slot[i];
    if (!slot.body || slot.body + 0x3f0 != inv.ecx) return;
    bool applied = false;
    float yaw = 0.f;
    if (Safe([&] { applied = ApplyReferencePose(inv.ecx, &slot.sk, &yaw); }) && applied) {
      constexpr float hundredthsOfDegree = 18000.f / kPi;
      s_calibrationYaw[i] = int(std::lround(yaw * hundredthsOfDegree));
      s_calibrationPitch[i] = int(std::lround(CalibrationEyePitch(slot.sk.faceRig) * hundredthsOfDegree));
      if (!s_calibrationReported[i].exchange(true)) Log("mp avatar calibration: slot=%u T-pose applied", unsigned(i));
    }
    return;
  }
#endif
  ApplyPuppetPose(inv.ecx);
}

#ifdef ALIENMOD_DEV_TOOLS
thread_local int s_ikPassSlot = -1;
bool IsLocalPeer(uint64_t who);
void OnAvatarIkPass(Invocation& inv) {
  s_ikPassSlot = -1;
  s_ikFootContact = {};
  if (!PupLocalPeerTestActive()) return;
  for (int i = 0; i < kSlots; ++i) {
    if (!inv.ecx || s_animKey[i].load(std::memory_order_relaxed) != inv.ecx) continue;
    {
      Shared lock;
      const auto& slot = s_slot[i];
      if (slot.kind == BK_MP_HUMAN && IsLocalPeer(slot.who)) s_ikPassSlot = i;
    }
    if (inv.arg[0] == 7) ApplyPuppetPose(inv.ecx, true);
    break;
  }
}

struct IkWeight { addr field; float original; };
void GateAvatarFootIk(Invocation& inv) {
  if (inv.arg[0] > 7 || s_ikPassSlot < 0) return;
  const unsigned layer = inv.arg[0];
  const addr begin = rp(inv.ecx + 8), end = rp(inv.ecx + 12);
  if (end < begin || (end - begin) % 4 || (end - begin) / 4 > 256) return;
  std::array<IkWeight, 2> weights{};
  std::array<float, 2> adjusted{};
  unsigned active = 0, contact = 0;
  bool mixed = false;
  for (addr it = begin; it < end; it += 4) {
    const addr target = rp(it);
    if (target && rd<unsigned>(target + 8) == layer && rf(target + 0x68) > 0.f) {
      const unsigned id = rd<unsigned>(target + 12);
      if (id >= 2) { mixed = true; continue; }
      if (weights[id].field) return;  // expected one target per foot
      weights[id] = {target + 0x68, rf(target + 0x68)};
      active |= 1u << id;
      adjusted[id] = weights[id].original * s_ikFootContact[id];
      if (adjusted[id] > 0.f) contact |= 1u << id;
    }
  }
  if (!active) return;
  if (!contact && !mixed) {
    inv.skip = true;
    inv.skipPop = 0x10;
  } else {
    static_assert(sizeof(weights) <= sizeof(inv.text));
    memcpy(inv.text, weights.data(), sizeof weights);
    for (size_t i = 0; i < weights.size(); ++i)
      if (weights[i].field) wf(weights[i].field, adjusted[i]);
  }
  static std::array<std::atomic<unsigned>, kSlots> seen{};
  if (!(seen[s_ikPassSlot].fetch_or(1u << contact) & (1u << contact)))
    Log("mp native IK: slot=%d layer=%u grounded feet=%u", s_ikPassSlot, layer, contact);
}
void RestoreAvatarIkWeights(Invocation& inv) {
  std::array<IkWeight, 2> weights{};
  memcpy(weights.data(), inv.text, sizeof weights);
  for (const auto& weight : weights)
    if (weight.field) wf(weight.field, weight.original);
}
#endif

// ---------------- удар только по кнопке ----------------
// Чужой-кукла: старт удара — только пока другой игрок нажал удар (s_meleeAllowUntil). Свой Чужой клиента в «ручном» ИИ —
// только после своей кнопки (attack.keyAt). Иначе — штатный отказ (состояние+4 = 8).
void OnMeleeStartEnter(Invocation& inv) {  // поток игры, без замка
  const addr ch = inv.arg[0];
  if (!ch || ch != npc || !s_active.load(std::memory_order_relaxed)) return;
  const ms_t now = NowMs();
  const char* who = nullptr;
  if (PupIsBody(ch)) {
    if (now >= s_meleeAllowUntil.load()) who = "the puppet Alien (nobody pressed attack)";
  } else if (ch == s_myChar.load() && s_myAvatar.load() == AV_ALIEN && aiMode == 0) {
    if (now - attack.keyAt > 2500 && !forceTarget.load()) who = "my Alien (attack key not pressed)";
  }
  if (!who) return;
  uint32_t st = 0;
  if (!SafeRead(inv.arg[1] + 4, st)) return;
  wr<uint32_t>(inv.arg[1] + 4, 8);
  inv.skip = true, inv.skipPop = 0x14;
  static ms_t saidAt = 0;
  if (now - saidAt > 3000) saidAt = now, Log("puppet: melee refused — %s", who);
}

// ---------------- кто изображает (поток игры) ----------------
uint32_t ClassOf(addr e) {
  uint32_t c = 0xFF;
  Safe([&] { c = rd<uint32_t>(rp(e + 0x64) + 4); });
  return c;
}
bool IsHumanNpc(addr e) {  // CHARACTER_CLASS: 3 CIVILIAN, 4 SECURITY, 6 INNOCENT, 9 MELEE_HUMAN
  if (!e || e == player || e == npc) return false;
  const uint32_t c = ClassOf(e);
  return c == 3 || c == 4 || c == 6 || c == 9;
}
float Dist2(addr e, const float p[3]) {
  V3 q{};
  if (!Safe([&] { q = rv3(e + 0x70); })) return 1e30f;
  return (q.x - p[0]) * (q.x - p[0]) + (q.y - p[1]) * (q.y - p[1]) + (q.z - p[2]) * (q.z - p[2]);
}
// ---- внешность персонажа: части модели (как CHR_SetSubModelVisibility; функции игры — только поток игры) ----
template <class F> void ForParts(addr ch, F f) {
  const addr anim = ch + 0x3f0;
  auto visit = [&](addr m) {
    if (!m) return;
    const uint32_t n = std::min<uint32_t>(rd<uint32_t>(rp(m + 200) + 0x54), 256);
    const addr arr = rp(m + 0x10c);
    for (uint32_t i = 0; i < n; i++)
      if (const addr sub = rp(arr + i * 4))
        if (const char* nm = reinterpret_cast<const char*>(rp(rp(rp(sub + 0x38)) + 8))) f(nm);
  };
  if (!rd<uint8_t>(anim + 0x3cd)) visit(Fn<ModelInstFn>(va::ModelInst)(anim));
  else
    for (uint32_t k = 0, n = std::min<uint32_t>(rd<uint32_t>(anim + 0x3d0), 16); k < n; k++) visit(Fn<ModelInstAtFn>(va::ModelInstAt)(anim, k));
}
// персонажи, у которых в данных есть модель (FP и/или третьего лица): имя сущности или части LOD_/HEAD_/HAIR_<имя>
const char* const kIdents[] = { "RIPLEY", "DALLAS", "PARKER", "LAMBERT", "ASH", "KANE", "BRETT", "RANSOME", "LINGARD", "AXEL",
                                "HUGHES", "RICARDO", "TAYLOR", "SAMUELS", "WAITS", "MARLOW", "VERLAINE", "CONNOR", "KUHLMAN" };
struct Look {
  char ident[12]{};   // кто это по частям модели
  bool third = false;  // модель третьего лица: есть голова / глаза / волосы
  int parts = 0;
};
bool HasWord(const char* s, const char* w) {  // слово w в имени части (разделители _ и пробел), без учёта регистра
  const size_t l = strlen(w);
  for (const char* p = s; *p; p++) {
    if (_strnicmp(p, w, l)) continue;
    const bool before = p == s || p[-1] == '_' || p[-1] == ' ';
    const bool after = !p[l] || p[l] == '_' || p[l] == ' ';
    if (before && after) return true;
  }
  return false;
}
Look ReadLook(addr ch) {  // поток игры
  Look L;
  Safe([&] {
    ForParts(ch, [&](const char* nm) {
      char b[64];
      int i = 0;
      for (; i < 63 && nm[i]; i++) b[i] = nm[i];
      b[i] = 0;
      L.parts++;
      if (HasWord(b, "HEAD") || HasWord(b, "EYE") || HasWord(b, "HAIR") || strstr(b, "EYE_") || strstr(b, "HEAD_")) L.third = true;
      if (L.ident[0]) return;
      if (!_stricmp(b, "FLIGHTSUIT")) strcpy(L.ident, "AMANDA");  // RIPLEY_FP — Аманда (головы нет)
      else if (!_stricmp(b, "LOD_DOCTOR")) strcpy(L.ident, "LINGARD");
      else
        for (const char* id : kIdents)
          if (HasWord(b, id) && (strstr(b, "LOD") || strstr(b, "HEAD") || strstr(b, "HAIR") || strstr(b, "JACKET") || strstr(b, "EYE"))) {
            strcpy(L.ident, id);
            break;
          }
    });
  });
  return L;
}
bool NameHas(addr ch, const char* id) {  // имя сущности персонажа (+0x10) содержит id
  const std::string n = CharName(ch);
  const size_t l = strlen(id);
  for (size_t i = 0; i + l <= n.size(); i++)
    if (!_strnicmp(n.c_str() + i, id, l)) return true;
  return false;
}

const char* KindName(int k) {
  switch (k) {
    case BK_ALIEN: return TR("Чужой уровня", "the level's Alien");
    case BK_ANDROID: return TR("андроид", "android");
    case BK_NPC: return TR("NPC", "NPC");
    case BK_SAME: return TR("он же (3-е лицо)", "same character (3rd person)");
    case BK_HUGGER: return TR("лицехват", "facehugger");
    case BK_MP_HUMAN: return TR("отдельный сетевой персонаж", "dedicated network character");
    case BK_PLAYER: return TR("своя Аманда (без головы)", "own Amanda (no head)");
    default: return "";
  }
}

// тот же персонаж в третьем лице (модель с головой, то же имя сущности или части LOD_/HEAD_<имя>), ближайший к нему
addr FindSame(const Frame& f, addr mine, const std::vector<addr>& taken) {
  if (!f.ident[0] || !strcmp(f.ident, "AMANDA")) return 0;  // Аманды в третьем лице в игре нет
  addr best = 0;
  float bd = 1e30f;
  for (addr e : ActiveChars()) {
    if (!e || e == mine || e == player || e == npc || std::find(taken.begin(), taken.end(), e) != taken.end() || DeathState(e) != 0) continue;
    if (IsAndroid(e) || IsHugger(e)) continue;
    const uint32_t c = ClassOf(e);
    if (c == 1 || c == 2 || c == 5 || c == 7) continue;
    const Look L = ReadLook(e);
    if (!L.third || (strcmp(L.ident, f.ident) != 0 && !NameHas(e, f.ident))) continue;
    const float d = Dist2(e, f.pos);
    if (d < bd) bd = d, best = e;
  }
  return best;
}

addr PickBody(int avatar, const Frame& f, addr mine, const std::vector<addr>& taken, int& kind) {
  const std::vector<addr> act = ActiveChars();
  auto free = [&](addr e) {
    return e && e != mine && std::find(taken.begin(), taken.end(), e) == taken.end() && DeathState(e) == 0;
  };
  auto nearest = [&](bool (*ok)(addr)) {
    addr best = 0;
    float bd = 1e30f;
    for (addr e : act)
      if (free(e) && ok(e)) {
        const float d = Dist2(e, f.pos);
        if (d < bd) bd = d, best = e;
      }
    return best;
  };
  kind = BK_NONE;
  if (avatar == AV_ALIEN) {
    if (npc && npc != mine && std::find(taken.begin(), taken.end(), npc) == taken.end()) kind = BK_ALIEN;
    return kind ? npc : 0;
  }
  if (avatar == AV_ANDROID || avatar == AV_FACEHUGGER) {  // тот же андроид / лицехват, что у него, иначе ближайший
    const bool hug = avatar == AV_FACEHUGGER;
    auto is = [hug](addr e) { return hug ? IsHugger(e) : IsAndroid(e); };
    for (addr e : act) {
      uint32_t a = 0, b = 0;
      if (free(e) && is(e) && Safe([&] { a = rd<uint32_t>(e + 0x54), b = rd<uint32_t>(e + 0x58); }) && a == f.ent && b == f.inst)
        return kind = hug ? BK_HUGGER : BK_ANDROID, e;
    }
    const addr e = nearest(hug ? +[](addr x) { return IsHugger(x); } : +[](addr x) { return IsAndroid(x); });
    if (e) kind = hug ? BK_HUGGER : BK_ANDROID;
    return e;
  }
  // человек: тот же персонаж в третьем лице, если он есть на уровне
  if (const addr e = FindSame(f, mine, taken)) return kind = BK_SAME, e;
  const addr pl = player && free(player) ? player : 0;
  const int pref = s_humanBody.load();
  const int order[PB_COUNT][3] = { { BK_ANDROID, BK_NPC, BK_PLAYER },    // авто
                                   { BK_ANDROID, BK_PLAYER, BK_NONE },   // андроид
                                   { BK_NPC, BK_ANDROID, BK_PLAYER },    // NPC-человек
                                   { BK_PLAYER, BK_ANDROID, BK_NPC } };  // своя Аманда
  for (int k : order[std::clamp(pref, 0, PB_COUNT - 1)]) {
    addr e = 0;
    if (k == BK_ANDROID) e = nearest(IsAndroid);
    else if (k == BK_NPC) e = nearest(IsHumanNpc);
    else if (k == BK_PLAYER) e = pl;
    if (e) return kind = k, e;
  }
  return 0;
}

struct RemoteHumanMotion {
  bool moving = false;
  bool idleCorrected = false;
  bool braking = false;
  ms_t idleSince = 0;
  V3 stopPosition{};

  void Observe(ms_t now, bool fresh, float latestPace, float smoothedPace, const V3& position) {
    const bool wasMoving = moving;
    moving = fresh && (wasMoving ? latestPace >= 0.10f : std::min(latestPace, smoothedPace) >= 0.20f);
    if (moving) {
      idleSince = 0;
      idleCorrected = false;
      braking = false;
    } else if (!idleSince) {
      idleSince = now;
      if (wasMoving) {
        stopPosition = position;
        braking = true;
      }
    }
  }

  bool HoldDuringBlend(ms_t now) const { return braking && now - idleSince < 220; }

  bool NeedsIdleCorrection(ms_t now, float drift) const {
    return !moving && !idleCorrected && now - idleSince >= 400 && drift > 0.32f;
  }
};

struct NativePeerMovement {
  addr actor = 0;
  ms_t correctedAt = 0;
  RemoteHumanMotion remoteMotion{};
  struct MoveNode {
    addr vtable = 0;
    uint32_t shutdownSpeed = 1;
    int speed = 0;
    float direction = 0;
    float distance = 0.5f;
  } node;
  // ActionMoveInDirection holds its movement and optional facing requests here.
  std::array<addr, 0x40 / sizeof(addr)> state{};
  int lastSpeed = -1;
  bool crouched = false;

  void Stop() {
    if (!state[0x30 / sizeof(addr)] && !state[0x38 / sizeof(addr)]) return;
    using Shutdown = void(__thiscall*)(MoveNode*, addr, addr*);
    Safe([&] { Fn<Shutdown>(va::MoveShutdown)(&node, actor, state.data()); });
    state = {};
    lastSpeed = -1;
  }

  void Tick(addr body, int speed, bool crouch, float yaw) {
    if (actor != body) {
      Stop();
      actor = body;
      uint8_t posture = 0;
      crouched = SafeRead(body + 0x2af, posture) && posture != 0;
    }
    if (crouch != crouched) {
      const auto posture = crouch ? va::CrouchEnter : va::CrouchExit;
      if (posture) Safe([&] {
        // The native helper sets the crouch flag independently of the animation context.
        // Dedicated NPCs can lack the context selector that is set on the local player.
        constexpr addr animationContextOverride = 0x3e34;
        const auto previous = rd<uint8_t>(body + animationContextOverride);
        if (crouch && !previous) wr<uint8_t>(body + animationContextOverride, 1);
        Safe([&] { Fn<CharacterPostureFn>(posture)(body); });
        wr<uint8_t>(body + animationContextOverride, previous);
        crouched = rd<uint8_t>(body + 0x2af) != 0;
      });
    }
    if (speed < 0 || lastSpeed != speed) Stop();
    if (speed < 0) return;
    Safe([&] {
      const addr loco = rp(body + va::CharLocoOff);
      if (!loco) return;
      auto& request = state[0x2c / sizeof(addr)];
      if (request && rd<uint32_t>(request + 0xc) >= 4) Stop();
      if (!request) {
        node.vtable = VA(va::VT_MOVE);
        node.speed = speed;
        node.direction = WrapPi(yaw - rf(body + 0x174));
        // The Steam x86 Start slot returns with RET 0x14.
        using Start = void(__thiscall*)(MoveNode*, addr, addr*, addr, addr, addr);
        Fn<Start>(va::MoveStart)(&node, body, state.data(), 0, 0, 0);
        if (request) lastSpeed = speed;
      } else {
        wf(request + 0x1c, yaw);
        wf(request + 0x24, node.distance);
        wr<uint8_t>(request + 0x34, 1);
      }
    });
  }
};

std::array<NativePeerMovement, kMpMaxClients> s_remoteDrive{};

struct NearbyPlayer {
  uint64_t id = 0;
  V3 position{};
  float height = 0.f;
};
struct AvatarEyesClock {
  addr body = 0;
  bool moving = false;
  uint32_t random = 0;
  ms_t blinkAt = 0, wanderAt = 0, nextWander = 0, scanAt = 0;
  ms_t startedAt = 0, lastTick = 0, lastVisibleAt = 0, impactAt = 0;
  AvatarHealthEdge health;
  bool threatVisible = false, closeThreatVisible = false;
  uint64_t nearbyAlien = 0;
  V3 nearbyAlienPosition{}, noiseGlance{};
  ms_t noiseGlanceAt = 0;
  float tension = 0.f, threatLevel = 0.f, transitionMs = 220.f;
  V3 threatTarget{};
  float fromYaw = 0.f, fromPitch = 0.f, yaw = 0.f, pitch = 0.f;
  ms_t holdPointUntil = 0, idleExpressionUntil = 0;
  V3 heldPoint{};
  PhotoAnimationLibrary::FaceExpression idleExpression = PhotoAnimationLibrary::FaceExpression::Curious;
  uint64_t focus = 0;
  ms_t focusAt = 0, focusUntil = 0, nextFocus = 0;
  V3 target{};
  std::array<NearbyPlayer, kMpMaxClients + 1> previous{};
  std::array<float, size_t(PhotoAnimationLibrary::FaceExpression::Count)> expressions{};
#ifdef ALIENMOD_DEV_TOOLS
  ms_t testThreatUntil = 0;
  std::array<float, size_t(PhotoAnimationLibrary::FacePreview::Count)> preview{};
#endif
};
std::array<AvatarEyesClock, kMpMaxClients> s_avatarEyes;

const PhotoAnimationLibrary::FaceClips* AvatarFaceAssets(int rig) {
  struct Asset {
    PhotoAnimationLibrary::FaceClips clips{};
    bool ready = false;
    explicit Asset(bool samuels) : ready(PhotoAnimationLibrary::LoadHumanoidFace(samuels, clips)) {
      Log("mp avatar face: %s blink %s suspect=%d friendly=%d startled=%d concerned=%d brows=%d impact=%d",
          samuels ? "SAMUELS" : "TAYLOR", ready ? "loaded" : "unavailable",
          int(clips.expressionReady[0]), int(clips.expressionReady[1]), int(clips.expressionReady[2]),
          int(clips.expressionReady[3]), int(clips.expressionReady[4]), int(clips.expressionReady[5]));
    }
  };
  if (rig == 0) {
    static const Asset taylor(false);
    return taylor.ready ? &taylor.clips : nullptr;
  }
  static const Asset samuels(true);
  return samuels.ready ? &samuels.clips : nullptr;
}

AvatarHands SampleAvatarHandIdle(const AvatarEyesClock& clock, ms_t now) {
  static const auto frames = [] {
    std::vector<PhotoAnimationLibrary::HandIdlePose> animation;
    PhotoAnimationLibrary::LoadHumanoidHandIdle(animation);
    Log("mp avatar hands: HAND_POSE_IDLE %u frames", unsigned(animation.size()));
    return animation;
  }();
  if (frames.empty()) return {};
  const auto elapsed = now - clock.startedAt;
  const auto phase = elapsed * 30 % (ms_t(frames.size()) * 1000);
  const size_t current = size_t(phase / 1000);
  return {&frames[current], &frames[(current + 1) % frames.size()], float(phase % 1000) / 1000.f};
}

float EaseFace(float fraction) {
  const float t = std::clamp(fraction, 0.f, 1.f);
  return t * t * (3.f - 2.f * t);
}

bool ChooseHeldEyePoint(addr body, const Skel& rig, EyeLookPoint look, V3& result) {
  const int head = rig.named[kHeadBone];
  if (head < 0) return false;
  bool ready = false;
  return Safe([&] {
    const addr anim = body + 0x3f0;
    const addr pose = rp(anim + va::AnimFinalPoseOff);
    if (!pose || rp(pose) != rig.skel || rd<int>(pose + 0x14) != rig.n) return;
    const addr transforms = rp(pose + 0x10);
    if (!transforms) return;
    const addr bone = transforms + addr(head) * 0x30;
    const Q headPose = QNorm({rf(bone + 0x10), rf(bone + 0x14), rf(bone + 0x18), rf(bone + 0x1c)});
    const Q neutral = QMul(QConj(rig.modelRootRest), rig.namedModelRest[kHeadBone]);
    const Q direction = QMul(QMul(headPose, QConj(neutral)), QMul(YawRotation(look.yaw), PitchRotation(look.pitch)));
    const float forward[]{0, 0, 6.f};
    float offset[3]{};
    QRot(direction, forward, offset);
    const float point[]{rf(bone) + offset[0], rf(bone + 4) + offset[1], rf(bone + 8) + offset[2]};
    float world[16];
    for (int i = 0; i < 16; ++i) world[i] = rf(anim + 0x10 + addr(i) * 4);
    float position[3]{};
    QRot(QFromRowMatrix(world), point, position);
    result = {position[0] + world[12], position[1] + world[13], position[2] + world[14]};
    ready = std::isfinite(result.x) && std::isfinite(result.y) && std::isfinite(result.z);
  }) && ready;
}

bool AvatarCloseFear(bool visible, float distance) { return visible && distance <= 3.f; }

bool AvatarThreatInView(float distance, float viewDot) {
  // Nearby threats can register in peripheral vision. Both cones still require a clear ray.
  return viewDot >= (AvatarCloseFear(true, distance) ? 0.50f : 0.73f);
}

bool AvatarNearbyMovement(float range, float displacement) {
  return range <= 6.f && displacement >= 0.045f && displacement <= 1.35f;
}

void ScanAvatarThreat(addr body, ms_t now, bool crouched, float facing, PuppetGaze gaze, AvatarEyesClock& eyes) {
  V3 bodyAt{};
  struct Threat { uint64_t id; V3 position; };
  std::array<Threat, kMpMaxClients + 2> threats{};
  size_t count = 0;
  if (!Safe([&] {
    bodyAt = rv3(body + 0x70);
    if (npc && !alienBackstage && DeathState(npc) == 0) threats[count++] = {npc, rv3(npc + 0x70)};
  })) return;
  if (s_active) {
    Shared lock;
    for (size_t i = 0; i <= size_t(kHostAlienSlot); ++i) {
      if (i == kGhostSlot) continue;
      const auto& slot = s_slot[i];
      if (!slot.used || slot.ghost || slot.forget || !slot.count || now - slot.lastRecv > 450) continue;
      const Frame& frame = slot.fr[slot.head];
      if (frame.avatar != AV_ALIEN || (frame.flags & (F_HIDDEN | F_DEAD | F_NOBODY))) continue;
      threats[count++] = {slot.who, {frame.pos[0], frame.pos[1], frame.pos[2]}};
    }
  }
  // Solo preview avatars face the player. The spectator camera can point the opposite way.
  const bool hasCamera = s_active && (gaze.active || gaze.yaw != 0.f || gaze.pitch != 0.f);
  const float yaw = hasCamera ? gaze.yaw : facing;
  const float pitch = hasCamera ? gaze.pitch : 0.f;
  const V3 observer{bodyAt.x, bodyAt.y + (crouched ? 1.12f : 1.58f), bodyAt.z};
  const V3 heading{std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
  float proximity = 0.f, visibleDistance = 14.f, nearestDistance = 6.01f;
  bool nearVisible = false;
  V3 visibleTarget{};
  const Threat* nearest = nullptr;
  for (size_t i = 0; i < count; ++i) {
    const auto& alien = threats[i].position;
    if (std::fabs(alien.y - bodyAt.y) > 2.2f) continue;
    const float distance = std::hypot(alien.x - bodyAt.x, alien.y - bodyAt.y, alien.z - bodyAt.z);
    if (distance < nearestDistance) nearest = &threats[i], nearestDistance = distance;
    proximity = std::max(proximity, 0.62f * std::clamp((9.f - distance) / 7.f, 0.f, 1.f));
    const V3 target{alien.x, alien.y + 1.35f, alien.z};
    const V3 delta{target.x - observer.x, target.y - observer.y, target.z - observer.z};
    const float range = std::hypot(delta.x, delta.y, delta.z);
    if (!hkWorld || range >= 14.f || range < 0.1f) continue;
    const float viewDot = (heading.x * delta.x + heading.y * delta.y + heading.z * delta.z) / range;
    if (!AvatarThreatInView(distance, viewDot)) continue;
    V3 hit{};
    if (RayHit(observer, target, hit) &&
        std::hypot(hit.x - target.x, hit.y - target.y, hit.z - target.z) > 0.52f) continue;
    nearVisible = nearVisible || AvatarCloseFear(true, distance);
    if (range < visibleDistance) visibleDistance = range, visibleTarget = target;
  }
#ifdef ALIENMOD_DEV_TOOLS
  if (now < eyes.testThreatUntil) {
    visibleDistance = 2.f;
    nearVisible = true;
    visibleTarget = {bodyAt.x + 2.f * std::sin(facing), bodyAt.y + 1.54f, bodyAt.z + 2.f * std::cos(facing)};
  }
#endif
  const bool visible = visibleDistance < 14.f;
  eyes.threatVisible = visible;
  eyes.threatLevel = visible ? 1.f : proximity;
#ifdef ALIENMOD_DEV_TOOLS
  if (nearVisible && !eyes.closeThreatVisible)
    Log("mp avatar face: body=%08X close Alien fear (%s, %.2f m)", unsigned(body),
        now < eyes.testThreatUntil ? "test" : "line of sight", double(visibleDistance));
#endif
  eyes.closeThreatVisible = nearVisible;
  if (visible) {
    eyes.lastVisibleAt = now;
    eyes.threatTarget = visibleTarget;
  }
  if (!nearest) {
    eyes.nearbyAlien = 0;
  } else {
    const auto& at = nearest->position;
    const auto& previous = eyes.nearbyAlienPosition;
    const float step = std::hypot(at.x - previous.x, at.y - previous.y, at.z - previous.z);
    if (!visible && nearest->id == eyes.nearbyAlien && AvatarNearbyMovement(nearestDistance, step) &&
        (!eyes.noiseGlanceAt || now - eyes.noiseGlanceAt >= 1300)) {
      const float forward = std::atan2(heading.x, heading.z);
      const float bearing = WrapPi(std::atan2(at.x - observer.x, at.z - observer.z) - forward);
      // Glance toward a coarse bearing instead of tracking a hidden character through a wall.
      const float hintedYaw = forward + std::clamp(std::round(bearing / 0.35f) * 0.35f, -0.65f, 0.65f);
      eyes.noiseGlance = {observer.x + 3.f * std::sin(hintedYaw), observer.y, observer.z + 3.f * std::cos(hintedYaw)};
      eyes.noiseGlanceAt = now;
    }
    eyes.nearbyAlien = nearest->id;
    eyes.nearbyAlienPosition = at;
  }
}

void ScanAvatarAttention(size_t index, addr body, ms_t now, bool moving, AvatarEyesClock& eyes) {
  eyes.scanAt = now + 120;
  std::array<NearbyPlayer, kMpMaxClients + 1> nearby{};
  V3 position{};
  float facing = 0.f;
  if (!Safe([&] {
    position = rv3(body + 0x70);
    facing = rf(body + 0x174);
    const addr local = s_myChar.load();
    if (local && local != body && local != npc && DeathState(local) == 0)
      nearby.back() = {1, rv3(local + 0x70), rd<uint8_t>(local + 0x2af) ? 1.15f : 1.58f};
  })) return;
  if (s_active) {
    Shared lock;
    for (size_t i = 0; i < kMpMaxClients; ++i) {
      const auto& slot = s_slot[i];
      if (i == index || !slot.used || slot.ghost || slot.forget || !slot.count || now - slot.lastRecv > 350) continue;
      const Frame& frame = slot.fr[slot.head];
      if (frame.flags & (F_HIDDEN | F_DEAD | F_NOBODY) || frame.avatar == AV_ALIEN) continue;
      const float height = frame.avatar == AV_FACEHUGGER ? 0.2f : frame.crouched ? 1.15f : 1.58f;
      nearby[i] = {slot.who, {frame.pos[0], frame.pos[1], frame.pos[2]}, height};
    }
  }

  const auto distance = [](const V3& a, const V3& b) { return std::hypot(a.x - b.x, a.z - b.z); };
  float closest = 3.2f;
  const NearbyPlayer* approaching = nullptr;
  bool focusPresent = false;
  for (size_t i = 0; i < nearby.size(); ++i) {
    const auto& peer = nearby[i];
    if (!peer.id || std::fabs(peer.position.y - position.y) > 1.05f) continue;
    const float d = distance(peer.position, position);
    const float yaw = std::atan2(peer.position.x - position.x, peer.position.z - position.z);
    if (d < 0.2f || std::fabs(WrapPi(yaw - facing)) > 1.05f) continue;
    if (peer.id == eyes.focus && d < 3.6f) {
      eyes.target = {peer.position.x, peer.position.y + peer.height, peer.position.z};
      focusPresent = true;
    }
    const auto& previous = eyes.previous[i];
    if (!moving && now >= eyes.nextFocus && d < closest && previous.id == peer.id &&
        distance(peer.position, previous.position) >= 0.045f && distance(previous.position, position) - d >= 0.04f) {
      approaching = &peer;
      closest = d;
    }
  }
  eyes.previous = nearby;
  if ((moving || !focusPresent) && eyes.focusUntil > now + 160) eyes.focusUntil = now + 160;
  if (approaching) {
    eyes.focus = approaching->id;
    eyes.target = {approaching->position.x, approaching->position.y + approaching->height, approaching->position.z};
    eyes.focusAt = now;
    eyes.focusUntil = now + 820;
    eyes.nextFocus = now + 2700;
#ifdef ALIENMOD_DEV_TOOLS
    Log("mp avatar face: slot=%u briefly looking at approaching player (%.2f m)", unsigned(index), double(closest));
#endif
  }
}

AvatarFace SampleAvatarFace(size_t index, addr body, bool moving, bool crouched, float facing, PuppetGaze gaze) {
  const int rig = s_slot[index].sk.faceRig;
  if (rig < 0) return {};
  const ms_t now = NowMs();
  auto& eyes = s_avatarEyes[index];
  if (eyes.body != body) {
    eyes = {};
    eyes.body = body;
    eyes.random = uint32_t(now) ^ uint32_t(body) ^ (uint32_t(index) << 16);
    eyes.blinkAt = now + 700 + eyes.random % 2100;
    eyes.startedAt = now - ms_t(eyes.random % 1500);
    eyes.lastTick = now;
    const auto& brows = s_slot[index].sk.pairedBrow;
    Log("mp avatar face: slot=%u eye rig ready (%u paired brow joints)", unsigned(index),
        unsigned(std::count(brows.begin(), brows.end(), true)));
  }
  if (s_active) {
    Shared lock;
    eyes.impactAt = std::max(eyes.impactAt, s_slot[index].damageAt);
  } else {
    int16_t health = -1;
    if (SafeRead(body + 0x33c, health) && eyes.health.Observe(health)) eyes.impactAt = now;
  }
  const auto random = [&] {
    eyes.random = eyes.random * 1664525u + 1013904223u;
    return float(eyes.random >> 8) * (1.f / 16777216.f);
  };
  if (now >= eyes.scanAt) {
    ScanAvatarAttention(index, body, now, moving, eyes);
    ScanAvatarThreat(body, now, crouched, facing, gaze, eyes);
  }
  const float elapsedMs = std::min(float(now - eyes.lastTick), 100.f);
  eyes.lastTick = now;
  const float tensionTime = eyes.threatLevel > eyes.tension ? 420.f : 3200.f;
  eyes.tension += (eyes.threatLevel - eyes.tension) * std::min(elapsedMs / tensionTime, 1.f);
  if (now >= eyes.nextWander || moving != eyes.moving) {
    const bool firstGlance = !eyes.nextWander;
    const float blend = EaseFace(float(now - eyes.wanderAt) / eyes.transitionMs);
    eyes.fromYaw += (eyes.yaw - eyes.fromYaw) * blend;
    eyes.fromPitch += (eyes.pitch - eyes.fromPitch) * blend;
    eyes.moving = moving;
    const float yawDraw = random(), pitchDraw = random();
    const auto target = SampleEyeLookPoint(AvatarEyeLimits(rig), moving, eyes.tension, yawDraw, pitchDraw);
    eyes.yaw = target.yaw;
    eyes.pitch = target.pitch;
    eyes.wanderAt = now;
    eyes.transitionMs = 220.f - 100.f * eyes.tension;
    const float idleTime = rig == 0 ? 4450.f : 3900.f;
    const float hold = moving ? 2200.f : idleTime;
    eyes.nextWander = now + ms_t(hold * (1.f - 0.55f * eyes.tension) + random() * (moving ? 1300.f : 3500.f));
    eyes.holdPointUntil = 0;
    eyes.idleExpressionUntil = 0;
    if (!moving) {
      if ((firstGlance || random() < 0.57f) && ChooseHeldEyePoint(body, s_slot[index].sk, target, eyes.heldPoint))
        eyes.holdPointUntil = now + 1450 + ms_t(random() * 1450.f);
      if (firstGlance || random() < 0.62f) {
        using PhotoAnimationLibrary::FaceExpression;
        eyes.idleExpression = random() < 0.52f ? FaceExpression::Curious : FaceExpression::Friendly;
        eyes.idleExpressionUntil = now + 1750 + ms_t(random() * 1100.f);
      }
    }
  }
  const float saccade = EaseFace(float(now - eyes.wanderAt) / eyes.transitionMs);
  AvatarFace frame;
  frame.yaw = eyes.fromYaw + (eyes.yaw - eyes.fromYaw) * saccade;
  frame.pitch = eyes.fromPitch + (eyes.pitch - eyes.fromPitch) * saccade;
  if (now < eyes.holdPointUntil) {
    frame.heldPoint = eyes.heldPoint;
    frame.holdWeight = saccade * EaseFace(float(eyes.holdPointUntil - now) / 380.f);
  }
  const float social = now < eyes.focusUntil
      ? EaseFace(float(now - eyes.focusAt) / 110.f) * EaseFace(float(eyes.focusUntil - now) / 180.f) : 0.f;
  const float remembered = eyes.lastVisibleAt ? 1.f - EaseFace(float(now - eyes.lastVisibleAt) / 1200.f) : 0.f;
  if (!eyes.threatVisible && eyes.noiseGlanceAt && now - eyes.noiseGlanceAt < 680) {
    const float elapsed = float(now - eyes.noiseGlanceAt);
    frame.target = eyes.noiseGlance;
    frame.attention = 0.72f * EaseFace(elapsed / 110.f) * EaseFace((680.f - elapsed) / 230.f);
  } else if (remembered > 0.f) {
    frame.target = eyes.threatTarget;
    frame.attention = remembered * std::min(1.f, 0.65f + 0.45f * eyes.tension);
  } else {
    frame.target = eyes.target;
    frame.attention = social;
  }
  using PhotoAnimationLibrary::FaceExpression;
  std::array<float, size_t(FaceExpression::Count)> target{};
  const float easeThreat = std::clamp(eyes.tension * 1.8f, 0.f, 1.f);
  target[size_t(FaceExpression::Curious)] = easeThreat * 0.62f;
  target[size_t(FaceExpression::Friendly)] = social * (1.f - easeThreat) * (rig == 0 ? 0.50f : 0.58f);
  target[size_t(FaceExpression::Attentive)] = std::max(remembered, social * 0.65f) * 0.32f;
  if (eyes.lastVisibleAt && now - eyes.lastVisibleAt > 600 && now - eyes.lastVisibleAt < 3700) {
    const float since = float(now - eyes.lastVisibleAt);
    target[size_t(FaceExpression::Concerned)] = 0.41f * EaseFace((since - 600.f) / 550.f) *
        EaseFace((3700.f - since) / 1200.f);
  }
  if (now < eyes.idleExpressionUntil) {
    const auto index = size_t(eyes.idleExpression);
    const float brief = EaseFace(float(now - eyes.wanderAt) / 560.f) *
        EaseFace(float(eyes.idleExpressionUntil - now) / 650.f) * (1.f - easeThreat);
    const float weight = eyes.idleExpression == FaceExpression::Friendly ? 0.35f : 0.38f;
    target[index] = std::max(target[index], weight * brief);
  }
  if (eyes.closeThreatVisible) {
    target.fill(0.f);
    target[size_t(FaceExpression::Startled)] = 1.f;
  }
#ifdef ALIENMOD_DEV_TOOLS
  const size_t selected = s_facePreviewActive && IsLocalPeer(s_slot[index].who) ? s_facePreview.load() : 0;
  if (selected) target.fill(0.f);
  const float previewBlend = std::min(elapsedMs / 140.f, 1.f);
  for (size_t i = size_t(PhotoAnimationLibrary::FacePreview::Normal); i < eyes.preview.size(); ++i) {
    eyes.preview[i] += (float(i == selected) - eyes.preview[i]) * previewBlend;
    frame.preview[i] = eyes.preview[i];
  }
#endif
  if (eyes.impactAt && now - eyes.impactAt < 550) {
    const float impact = EaseFace((550.f - float(now - eyes.impactAt)) / 250.f);
    for (auto& weight : target) weight *= 1.f - impact;
    target[size_t(FaceExpression::Impact)] = impact;
#ifdef ALIENMOD_DEV_TOOLS
    for (auto& weight : frame.preview) weight *= 1.f - impact;
#endif
  }
  float expressionWeight = 0.f;
  for (size_t i = 0; i < target.size(); ++i) {
    const float blend = std::min(elapsedMs / (target[i] > eyes.expressions[i] ? 170.f : 360.f), 1.f);
    eyes.expressions[i] += (target[i] - eyes.expressions[i]) * blend;
    expressionWeight += eyes.expressions[i];
  }
  for (size_t i = 0; i < target.size(); ++i)
    frame.expressions[i] = eyes.expressions[i] / std::max(1.f, expressionWeight);
  frame.clips = AvatarFaceAssets(rig);
  const auto elapsed = now - eyes.blinkAt;
  if (elapsed >= 190) {
    eyes.blinkAt = now + 2100 + ms_t(random() * 3600.f);
  } else if (elapsed >= 0) {
    frame.blink = EaseFace(float(elapsed) / 65.f) * EaseFace(float(190 - elapsed) / 95.f);
  }
  return frame;
}

bool LoadRipleyCrouchPoses() {
  using namespace PhotoAnimationLibrary;
  constexpr std::array<HumanoidMotion, 2> clips{HumanoidMotion::RipleyCrouchIdle, HumanoidMotion::RipleyCrouchWalk};
  for (size_t i = 0; i < clips.size(); ++i) {
    const float duration = HumanoidLoopDuration(clips[i]);
    if (duration <= 0.f || duration > 20.f) return false;
    auto& loop = s_ventLoops[i];
    loop.start = unsigned(s_ventPoses.size());
    loop.count = unsigned(std::lround(30.f * duration));
    if (!loop.count || loop.start + loop.count > 255) return false;
    for (unsigned frame = 0; frame < loop.count; ++frame) {
      HumanoidPose pose;
      if (!SampleHumanoid(clips[i], float(frame) * duration / float(loop.count), false, pose)) return false;
      if (i == 1) {
        const auto& idle = s_ventPoses.front();
        for (size_t k = 2; k < pose.Count; ++k)
          if (!pose.has[k] && idle.has[k]) pose.rotation[k] = idle.rotation[k], pose.has[k] = true;
      }
      s_ventPoses.push_back(pose);
    }
    // The clips are scripted takes. Ease the last few frames back to the
    // starting pose to avoid a visible jerk at the repeat.
    const auto& start = s_ventPoses[loop.start];
    constexpr unsigned blendFrames = 5;
    for (unsigned j = 0; j < blendFrames && j < loop.count; ++j) {
      auto& end = s_ventPoses[loop.start + loop.count - 1 - j];
      const float weight = 1.f - float(j) / float(blendFrames);
      for (size_t k = 0; k < end.Count; ++k)
        if (end.has[k] && start.has[k]) end.rotation[k] = QNlerp(end.rotation[k], start.rotation[k], weight);
      end.hipsHeight += (start.hipsHeight - end.hipsHeight) * weight;
    }
  }
  Log("mp native crouch: Ripley unarmed idle (%u frames), WALK_F_CROUCH legs (%u frames)",
      s_ventLoops[0].count, s_ventLoops[1].count);
  return true;
}

void SetNativeAvatarVisual(size_t index, addr body, bool crouch, int speed, PuppetGaze gaze, float facing) {
  const bool moving = speed >= 0;
  const AvatarFace face = SampleAvatarFace(index, body, moving, crouch, facing, gaze);
  bool useIdleHands = false;
  if (speed < 3 && s_slot[index].sk.faceRig >= 0)
    Safe([&] { useIdleHands = AvatarIsInLocomotion(body); });
  const AvatarHands hands = useIdleHands ? SampleAvatarHandIdle(s_avatarEyes[index], NowMs()) : AvatarHands{};
  unsigned sample = 0;
  auto& clock = s_ventClocks[index];
  if (crouch) {
    static const bool ready = LoadRipleyCrouchPoses();
    if (ready) {
      const ms_t now = NowMs();
      const auto& loop = s_ventLoops[moving ? 1 : 0];
      const unsigned previousFrame = s_ventPoseFrame[index] & 0xffu;
      if (!previousFrame || clock.actor != body || clock.moving != moving) {
        const unsigned transitionFrom = clock.actor == body ? previousFrame : 0;
        clock = {body, moving, now, 0.f};
        clock.transitionFrom = transitionFrom;
        clock.transitionAt = now;
        Log("mp native crouch: actor=%08X Ripley %s", unsigned(body), moving ? "walk" : "idle");
      }
      const float duration = float(loop.count) / 30.f;
      float step = std::min(float(now - clock.lastTick) * 0.001f, 0.1f);
      if (moving) {
        V3 position{};
        if (Safe([&] { position = rv3(body + 0x70); })) {
          if (clock.hasPosition) {
            const float distance = std::hypot(position.x - clock.previous.x, position.z - clock.previous.z);
            const float stride = PhotoAnimationLibrary::HumanoidStrideSpeed(
                PhotoAnimationLibrary::HumanoidMotion::RipleyCrouchWalk);
            step = distance < 0.25f && stride > 0.f ? distance / stride : 0.f;
          }
          clock.previous = position;
          clock.hasPosition = true;
        }
      }
      clock.seconds = std::fmod(clock.seconds + step, duration);
      clock.lastTick = now;
      sample = loop.start + std::min(unsigned(clock.seconds * 30.f), loop.count - 1) + 1;
      constexpr ms_t transitionMs = 180;
      if (clock.transitionFrom && now - clock.transitionAt < transitionMs) {
        const unsigned blend = unsigned((now - clock.transitionAt) * 255 / transitionMs);
        sample |= (clock.transitionFrom << 8) | (blend << 16);
      }
    }
  }
  Excl lock;
#ifdef ALIENMOD_DEV_TOOLS
  if (s_slot[index].who >= 2 && s_slot[index].who < 2 + kMpMaxClients &&
      s_slot[index].gaze.active != gaze.active)
    Log("mp local peer: slot=%u camera gaze %s", unsigned(index), gaze.active ? "on" : "off");
#endif
  s_slot[index].nativeVisual = true;
  s_slot[index].gaze = gaze;
  s_slot[index].face = face;
  s_slot[index].hands = hands;
  if (!gaze.active) s_gazeApplied[index] = false;
  s_ventPoseFrame[index] = sample;
  s_animKey[index] = sample || gaze.active || s_slot[index].sk.faceRig >= 0 ? body + 0x3f0 : 0;
}

bool NativePeerMovementAvailable() {
  return ResolveSteam() && !g_uiUnload && va::MoveStart && va::MoveShutdown &&
      va::VT_MOVE && va::CrouchEnter && va::CrouchExit;
}

void StopRemoteDrive(size_t index, bool restorePose) {
  auto& drive = s_remoteDrive[index];
  if (!drive.actor) return;
  drive.Stop();
  {
    Excl lock;
    s_ventPoseFrame[index] = 0;
    s_slot[index].nativeVisual = false;
    s_slot[index].gaze = {};
  }
  if (restorePose) {
    if (drive.crouched) Safe([&] { Fn<CharacterPostureFn>(va::CrouchExit)(drive.actor); });
    s_animKey[index] = drive.actor + 0x3f0;
  }
  drive = {};
}

bool BeginAlienCapture(addr alien, addr victim, uint64_t victimPeer, int alienSlot, int victimSlot, ms_t now) {
  if (!alien || !victim || s_capture.attacker || DeathState(victim) != 0 || ForcedRetreatActive() || InspectionActive()) return false;
  if (!Safe([&] { SetTargetOf(alien, victim); })) return false;
  s_capture = {alien, victim, victimPeer, now, false};
  s_captureInProgress = true;
  if (victimSlot >= 0 && size_t(victimSlot) < s_remoteDrive.size()) StopRemoteDrive(size_t(victimSlot), false);
  {
    Excl lock;
    if (alienSlot >= 0) s_slot[alienSlot].attacking = true;
    if (victimSlot >= 0) s_slot[victimSlot].attacking = true;
  }
  s_meleeAllowUntil = now + 2000;
  if (ActNativeCapture(alien, victim)) PupNativeCaptureStarted(alien, victim);
  else ActAttackTarget(victim);
  MpNote("capture: native pair requested alien=%08X victim=%08X", unsigned(alien), unsigned(victim));
  return true;
}

void UpdateAlienCapture(ms_t now, const std::vector<addr>& active) {
  if (s_capture.attacker) {
    const auto& pair = s_capture;
    const bool present = npc == pair.attacker &&
        (pair.victim == player || std::find(active.begin(), active.end(), pair.victim) != active.end());
    const ms_t age = now - pair.began;
    uint8_t action = 1;
    if (present) Safe([&] { if (const addr primary = rp(npc + 0x36c)) action = rd<uint8_t>(primary + 0x1a); });
    const bool idle = action == 1 || (action >= 55 && action <= 57) || action == 59;
    if (!present || age >= 8000 || (!pair.confirmed && age >= 1550) || (pair.confirmed && age >= 1750 && idle)) {
      Excl lock;
      for (Slot& slot : s_slot) if (slot.body == pair.attacker || slot.body == pair.victim) slot.attacking = false;
      s_capture = {};
      s_captureInProgress = false;
    }
  }
  const ms_t request = s_localCaptureRequested.exchange(0);
  if (!request || NowMs() - request > 500 || !npc || s_capture.attacker || !MpAlienGameplay() ||
      GameMenuMapActive() || g_mpPauseMenuOpen || alienBackstage || g_alienVentView || VentBusy()) return;
  V3 origin{};
  float yaw = 0.f;
  if (!Safe([&] { origin = rv3(npc + 0x70); yaw = rf(npc + 0x174); })) return;
  struct Target { uint64_t peer; addr actor; int slot; };
  std::vector<Target> targets;
  {
    Shared lock;
    for (int i = 0; i < int(kMpHumanSlots); ++i) {
      const auto& slot = s_slot[i];
      if (!slot.used || slot.forget || slot.ghost || !slot.body || slot.avatar != AV_HUMAN || !slot.count ||
          now - slot.lastRecv > 500 || (slot.fr[slot.head].flags & (F_HIDDEN | F_NOBODY | F_DEAD))) continue;
      targets.push_back({slot.who, slot.body, i});
    }
  }
  Target best{};
  float nearest = 4.f;
  for (const Target& target : targets) {
    if (std::find(active.begin(), active.end(), target.actor) == active.end() || DeathState(target.actor) != 0) continue;
    V3 at{};
    if (!Safe([&] { at = rv3(target.actor + 0x70); })) continue;
    const float dx = at.x - origin.x, dz = at.z - origin.z;
    const float distance = std::hypot(dx, dz);
    if (distance >= nearest || std::abs(at.y - origin.y) >= 1.5f ||
        (distance >= 1.5f && std::abs(WrapPi(std::atan2(dx, dz) - yaw)) >= 1.3f)) continue;
    V3 hit;
    bool clear = false;
    Safe([&] { clear = hkWorld && (!RayHit({origin.x, origin.y + 1.f, origin.z}, {at.x, at.y + .9f, at.z}, hit) ||
                              std::hypot(hit.x - at.x, hit.z - at.z) < .20f); });
    if (clear) { best = target; nearest = distance; }
  }
  if (!best.actor || !BeginAlienCapture(npc, best.actor, best.peer, -1, best.slot, now)) ActAttackUntargeted();
}

void ApplyAlienEvents(ms_t now) {
  std::vector<AlienEvent> pending;
  {
    Excl lock;
    pending.swap(s_alienEvents);
  }
  for (const auto& event : pending) {
    if (now >= event.expires) continue;
    addr alien = 0, victim = event.localVictim ? player : 0;
    int alienSlot = -1, victimSlot = -1;
    {
      Shared lock;
      for (int i = 0; i < kMpMaxClients; ++i) {
        const auto& slot = s_slot[i];
        if (!slot.used || slot.forget || slot.ghost || !slot.body) continue;
        if (slot.who == event.owner && slot.kind == BK_ALIEN) alien = slot.body, alienSlot = i;
        if (!event.localVictim && event.victim == slot.who && slot.avatar == AV_HUMAN) victim = slot.body, victimSlot = i;
      }
    }
    if (alien == npc && alien) {
      if (event.voice >= 0) { PlayRemoteAlienVoice(alien, event.voice); continue; }
      if (victim && DeathState(victim) != 0) continue;
      if (victim && !alienBackstage && BeginAlienCapture(alien, victim, 0, alienSlot, victimSlot, now)) continue;
    }
    Excl lock;
    if (s_alienEvents.size() < 24) s_alienEvents.push_back(event);
  }
}

void DriveRemoteHuman(size_t index, addr body, ms_t now, const V3& target, const V3& velocity, float latestPace, float yaw,
                      bool crouched, bool fresh, PuppetGaze gaze) {
  auto& drive = s_remoteDrive[index];
  const bool first = drive.actor != body;
  s_poseOk[index] = false;
  if (first) {
    drive.remoteMotion = {};
    MpNote("puppet: slot %u using native human locomotion", unsigned(index));
  }
  V3 position{};
  if (!Safe([&] { position = rv3(body + 0x70); })) return;
  const float pace = std::hypot(velocity.x, velocity.z);
  auto& motion = drive.remoteMotion;
  motion.Observe(now, fresh, latestPace, pace, position);
  const float error = std::hypot(target.x - position.x, target.z - position.z);
  const bool discontinuity = (error > 2.5f || std::fabs(target.y - position.y) > 0.85f) &&
                             now - drive.correctedAt > 700;
  const bool idleCorrection = motion.NeedsIdleCorrection(now, error);
  // Let walk-to-idle finish before correcting residual drift. Keep it from restarting the walk.
  if (fresh && (first || discontinuity || idleCorrection)) {
    drive.Stop();
    TpMove(body, target.x, target.y, target.z);
    Safe([&] { wf(body + 0x174, yaw); });
    position = target;
    drive.correctedAt = now;
    if (!motion.moving) {
      motion.braking = false;
      if (!first) motion.idleCorrected = true;
    }
  }
  const float lead = motion.moving ? 0.18f : 0.f;
  const float dx = target.x + velocity.x * lead - position.x;
  const float dz = target.z + velocity.z * lead - position.z;
  const float distance = std::hypot(dx, dz);
  const float tolerance = drive.lastSpeed < 0 ? 0.23f : 0.10f;
  int speed = -1;
  if (motion.moving && distance > tolerance)
    speed = crouched ? 0 : pace > 2.5f && distance > 0.35f ? 3 : 1;
  drive.node.distance = std::clamp(distance, 0.2f, 0.7f);
  drive.Tick(body, speed, crouched, distance > 0.f ? std::atan2(dx, dz) : yaw);
  if (motion.HoldDuringBlend(now))
    HoldActorHorizontal(body, motion.stopPosition.x, motion.stopPosition.z);
  SetNativeAvatarVisual(index, body, drive.crouched, speed, gaze, yaw);
}

void Release(Slot& s, const char* why, bool present) {  // поток игры, общий замок мода; s_lock — НЕ держим
  if (!s.body) return;
  const addr b = s.body;
  const auto index = size_t(&s - s_slot);
  if (index < s_huntSightings.size()) {
    s_huntCandidates[index] = 0;
    CamSetHuntBodyOpacity(b, 1.f, present);
  }
  if (index < s_remoteDrive.size()) {
    StopRemoteDrive(index, false);
    s_avatarEyes[index] = {};
  }
  {
    Excl l;
    if (index < s_huntSightings.size()) s_huntSightings[index] = {};
    s_animKey[index] = 0;
    s_ventPoseFrame[index] = 0;
    s.nativeVisual = false;
    s.gaze = {};
    s.body = 0;
    s.kind = BK_NONE;
  }
  s.attacking = false;
  if (s.aiTaken) {
    s.aiTaken = false;
    if (present && npc == b && aiMode == 0 && s.aiWas != 0) ActSetAi(s.aiWas, true);
  }
  if (b == player) s_ownsPlayer = false;
  MpNote("puppet of %llu: body %08X released (%s)", static_cast<unsigned long long>(s.who), unsigned(b), why);
}

void OnHuntVisualStimulus(Invocation& inv) {
  constexpr addr visualCallbackReturn = 0x0071f80a, visualStimulusVtable = 0x011e74c8;
  const addr actor = npc;
  if (!s_huntEnabled || !actor || g_alienVentView || alienBackstage ||
      inv.ra != VA(visualCallbackReturn) || inv.ecx != actor + 0x3ba8 || !inv.arg[0]) return;
  uint32_t entity = 0, instance = 0;
  V3 at{};
  if (!Safe([&] {
    const addr stimulus = inv.arg[0];
    if (rp(stimulus) != VA(visualStimulusVtable) || rd<uint32_t>(stimulus + 8) != 4 ||
        !(rf(stimulus + 0x28) > 0.f)) return;
    at = rv3(stimulus + 0x14);
    if (!std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z)) return;
    entity = rd<uint32_t>(stimulus + 0x20), instance = rd<uint32_t>(stimulus + 0x24);
  }) || !entity || !instance) return;
  const ms_t now = NowMs();
  Excl lock;
  if (!s_huntEnabled) return;
  for (size_t i = 0; i < s_huntSightings.size(); ++i) {
    const Slot& slot = s_slot[i];
    if (!slot.used || slot.ghost || slot.forget || !slot.body || slot.kind != BK_MP_HUMAN ||
        slot.avatar != AV_HUMAN || !slot.count || now - slot.lastRecv > 500) continue;
    const Frame& frame = slot.fr[slot.head];
    if (frame.flags & (F_HIDDEN | F_NOBODY | F_DEAD)) continue;
    uint32_t localEntity = 0, localInstance = 0;
    if (!SafeRead(slot.body + 0x54, localEntity) || !SafeRead(slot.body + 0x58, localInstance) ||
        entity != localEntity || instance != localInstance) continue;
    auto& sight = s_huntSightings[i];
    if (sight.who != slot.who || sight.body != slot.body || now - sight.last >= kHuntRouteHold) {
      sight = {slot.body, slot.who, now, now, at, now};
      s_huntRoarPending = true;
      Log("mp hunt: native vision confirmed %08X:%08X", entity, instance);
    } else {
      if (now - sight.last >= kHuntModelHold) sight.appearanceAt = now;
      sight.last = now;
      sight.position = at;
    }
    return;
  }
}

void UpdateAlienHuntRoute(ms_t now, const HuntSighting& sight) {
  auto& route = s_huntRoute;
  if (!sight.last) {
    if (!route.last) return;
    Excl lock;
    route = {};
    return;
  }
  V3 origin{};
  if (!Safe([&] { origin = rv3(npc + 0x70); })) return;
  const bool newSighting = sight.started != route.started;
  const ms_t age = now - route.built;
  const bool moved = std::hypot(origin.x - route.origin.x, origin.z - route.origin.z) > .01f;
  const bool movingRebuild = moved && now >= route.nextMovingBuild;
  const bool targetMoved = std::hypot(sight.position.x - route.target.x, sight.position.y - route.target.y,
                                      sight.position.z - route.target.z) > .42f;
  if (newSighting || movingRebuild || age >= 1100 || (age >= 240 && targetMoved)) {
    // Keep the 40 ms cadence even when a game tick lands a little after the deadline.
    const ms_t scheduled = movingRebuild && now - route.nextMovingBuild < kHuntMovingRebuild ? route.nextMovingBuild : now;
    route.points = CamBuildHuntRoute(origin, sight.position);
    route.origin = origin;
    route.target = sight.position;
    route.built = now;
    route.nextMovingBuild = scheduled + kHuntMovingRebuild;
    route.sampled = 0;
  }
  if (now - route.sampled < 70) return;
  route.sampled = now;
  HuntCamera view{};
  std::vector<MpHuntFloorSegment> visible;
  if (CamReadHuntView(view)) {
    const auto visibleFromCamera = [&](V3 at) {
      const V3 d{at.x-view.origin.x, at.y-view.origin.y, at.z-view.origin.z};
      const float depth = d.x*view.forward.x + d.y*view.forward.y + d.z*view.forward.z;
      if (depth < .08f) return false;
      V3 hit;
      return !RayHit(view.origin, at, hit) || std::hypot(hit.x-at.x, hit.y-at.y, hit.z-at.z) < .035f;
    };
    const auto split = [](V3 a, V3 b, float t) {
      return V3{a.x + (b.x-a.x)*t, a.y + (b.y-a.y)*t + .035f, a.z + (b.z-a.z)*t};
    };
    Safe([&] {
      for (size_t i = 1; i < route.points.size(); ++i) {
        const V3 a = route.points[i - 1], b = route.points[i];
        if (std::hypot(b.x-a.x, b.z-a.z) < .09f) continue;
        const V3 from = split(a, b, .12f), to = split(a, b, .88f);
        if (visibleFromCamera(from) && visibleFromCamera(to)) visible.push_back({from, to});
      }
    });
  }
  Excl lock;
  if (newSighting) Log("mp hunt: floor route %u points, %u visible segments", unsigned(route.points.size()), unsigned(visible.size()));
  route.visible = std::move(visible);
  route.started = sight.started;
  route.last = sight.last;
}

void UpdateAlienHunt(ms_t now) {
  static ms_t lastVoice = 0;
  const bool enabled = s_nativeHuntSight && npc && camMode != 0 && !g_amandaInput && MpAlienGameplay();
  const bool wasEnabled = s_huntEnabled.exchange(enabled);
  if (!enabled && !wasEnabled) return;
  struct Visibility { addr body; float opacity; };
  std::array<Visibility, kMpHumanSlots> bodies{};
  bool roar = false;
  HuntSighting latest;
  {
    Excl lock;
    for (size_t i = 0; i < bodies.size(); ++i) {
      const Slot& slot = s_slot[i];
      auto& sight = s_huntSightings[i];
      if (!enabled || sight.who != slot.who || sight.body != slot.body) sight = {};
      const bool human = slot.body && slot.avatar == AV_HUMAN && slot.kind == BK_MP_HUMAN && !slot.ghost;
      const bool target = enabled && human && slot.used && !slot.forget && slot.count && now - slot.lastRecv <= 500 &&
          !(slot.fr[slot.head].flags & (F_HIDDEN | F_NOBODY | F_DEAD));
      s_huntCandidates[i] = target ? slot.body : 0;
      if (human) {
        float opacity = enabled ? 0.f : 1.f;
        if (enabled && sight.last && now - sight.last < kHuntModelHold) {
          const float in = std::min(float(now - sight.appearanceAt) / 620.f, 1.f);
          opacity = in * (2.f - in);
        }
        bodies[i] = {slot.body, slot.body == s_capture.victim ? 1.f : opacity};
      }
      if (target && sight.last > latest.last && now - sight.last < kHuntRouteHold) latest = sight;
    }
    roar = enabled && s_huntRoarPending && !g_alienVentView && (!lastVoice || now - lastVoice >= 900);
    s_huntRoarPending = false;
  }
  for (const auto& body : bodies) CamSetHuntBodyOpacity(body.body, body.opacity);
  if (roar) {
    lastVoice = now;
    ActAlienVoice(3);
  }
  UpdateAlienHuntRoute(now, !g_alienVentView && !alienBackstage ? latest : HuntSighting{});
}

addr MyBody() {
  if (!s_active) return 0;
  const int av = s_myAvatar;
  if (av == AV_ALIEN) return npc;
  if (av == AV_ANDROID) return hugger && !IsHugger(hugger) ? hugger : 0;
  if (av == AV_FACEHUGGER) return hugger && IsHugger(hugger) ? hugger : 0;
  return player;
}

void RefreshHostAlienCapture(ms_t now) {  // game thread, skeleton lookup may call the engine
  const addr actor = s_captureHostAlien && aiMode == 2 ? npc : 0;
  addr skeleton = 0;
  if (actor) Safe([&] {
    const addr pose = rp(actor + 0x3f0 + 0x24c);
    if (pose) skeleton = rp(pose);
  });
  static ms_t retryAt = 0;
  {
    Shared lock;
    if (s_hostAlien.ch == actor && s_hostAlien.sk.skel == skeleton &&
        (!skeleton || s_hostAlien.sk.n || now < retryAt)) return;
  }
  retryAt = now + 500;
  static Skel rig;
  const bool ready = skeleton && ReadSkel(actor, rig);
  {
    Excl lock;
    s_hostAlien.ch = actor;
    if (ready) s_hostAlien.sk = rig;
    else s_hostAlien.sk.skel = skeleton, s_hostAlien.sk.n = 0;
  }
  if (ready) MpNote("AI Alien sync: captured host actor %08X (%d bones)", unsigned(actor), rig.n);
}

void RefreshNpcCapture(ms_t now) {  // поток игры: снимок ИИ-персонажей хоста для репликации
  static ms_t s_at = 0;
  if (now - s_at < 100) return;
  s_at = now;
  NpcMine fresh[kNpcSlots]{};
  int nf = 0;
  if (s_captureNpcs.load()) {
    const std::vector<addr> act = ActiveChars();
    const addr mine = MyBody();
    uint32_t pEnt[kMpMaxClients], pInst[kMpMaxClients];
    int np = 0;
    {
      Shared l;
      for (int i = 0; i < kMpMaxClients; i++) {
        const Slot& s = s_slot[i];
        if (s.used && s.count) { const Frame& f = s.fr[s.head]; pEnt[np] = f.ent; pInst[np] = f.inst; np++; }
      }
    }
    for (addr e : act) {
      if (nf >= kNpcSlots) break;
      if (!e || e == npc || e == player || e == mine || PupIsBody(e)) continue;
      const int avatar = IsHugger(e) ? AV_FACEHUGGER : IsAndroid(e) ? AV_ANDROID : IsHumanNpc(e) ? AV_HUMAN : -1;
      if (avatar < 0) continue;
      uint32_t ent = 0, inst = 0;
      if (!Safe([&] { ent = rd<uint32_t>(e + 0x54); inst = rd<uint32_t>(e + 0x58); })) continue;
      bool claimed = false;  // игрок важнее: этот {ent,inst} уже занят player-слотом
      for (int k = 0; k < np; k++) if (pEnt[k] == ent && pInst[k] == inst) { claimed = true; break; }
      if (claimed) continue;
      addr skelNow = 0;
      Safe([&] { const addr P7 = rp(e + 0x3f0 + 0x24c); skelNow = P7 ? rp(P7) : 0; });
      NpcMine& out = fresh[nf++];
      out.m.ch = e, out.m.avatar = avatar, out.ent = ent, out.inst = inst, out.live = true;
      bool cached = false;
      {
        Shared l;
        for (int i = 0; i < kNpcSlots; i++)
          if (s_npcMine[i].m.ch == e && s_npcMine[i].m.sk.skel == skelNow && s_npcMine[i].m.sk.n) {
            out.m.sk = s_npcMine[i].m.sk; cached = true; break;
          }
      }
      if (!cached) {
        static Skel sk;
        if (skelNow && ReadSkel(e, sk)) out.m.sk = sk;
        else out.m.sk.skel = skelNow, out.m.sk.n = 0;
      }
    }
  }
  Excl l;
  for (int i = 0; i < kNpcSlots; i++) s_npcMine[i] = fresh[i];
}

#ifdef ALIENMOD_DEV_TOOLS
constexpr uint64_t kLocalPeerId = 2;
bool IsLocalPeer(uint64_t who) { return who >= kLocalPeerId && who < kLocalPeerId + kMpMaxClients; }
constexpr size_t kWalkSamples = 24;
struct WalkSample {
  std::array<Q, kLastLegBone - kFirstLegBone + 1> legs{};
};
struct WalkClip {
  std::array<WalkSample, kWalkSamples> frames{};
  size_t count = 0;
  float length = 0.f, duration = 0.f;
};
constexpr int kWalkKeys[] = {'W', 'S', 'A', 'D'};

bool PreviewLegs(std::vector<uint8_t>& packet, const WState& frame, WalkSample& sample, bool write, float blend) {
  if (!(frame.flags & F_HEAD_DELTA) || frame.nb <= kLastLegBone) return false;
  auto* mask = packet.data() + sizeof(WState);
  auto* indices = mask + (frame.nb + 7) / 8;
  auto* packed = indices + (frame.nb + 3) / 4;
  for (int i = kFirstLegBone; i <= kLastLegBone; ++i)
    if (!(mask[i >> 3] & (1u << (i & 7)))) return false;
  for (int i = 0; i <= kLastLegBone; ++i) {
    if (!(mask[i >> 3] & (1u << (i & 7)))) continue;
    if (i >= kFirstLegBone) {
      const int shift = (i & 3) * 2;
      auto& indexByte = indices[i >> 2];
      int16_t coded[3];
      memcpy(coded, packed, sizeof coded);
      const Q source = DecQ((indexByte >> shift) & 3, coded);
      Q& leg = sample.legs[i - kFirstLegBone];
      if (write) {
        uint8_t index = 0;
        EncQ(QNlerp(source, leg, blend), index, coded);
        indexByte = uint8_t((indexByte & ~(3u << shift)) | (index << shift));
        memcpy(packed, coded, sizeof coded);
      } else {
        leg = source;
      }
    }
    packed += 6;
  }
  return true;
}

static bool EncodeRipleyPreview(uint64_t who, uint16_t level, std::vector<uint8_t>& out);

struct LocalPeer {
  int requested = 0, joined = 0;
  bool samplePose = false, mirrorLook = false, mixedAppearances = false;
  bool ripleyPose = false, nativeDrive = false, wireDrive = false;
  bool crouchLatched = false, ctrlWasDown = false;
  bool calibrating = false;
  ms_t calibrationTick = 0;
  std::array<NativePeerMovement, 2> drive{};
  int checkSpeed = -1;
  ms_t checkUntil = 0;
  int ripleyAction = -1, ripleyCrouched = -1;
  ms_t joinedAt = 0, sentAt = 0;
  std::array<ms_t, kMpMaxClients> reportAt{};
  uint16_t level = 0;
  V3 origin{};
  float viewYaw = 0, controlYaw = 0;
  std::array<WalkClip, 4> walk{};
  int recording = -1, playback = -1;
  float playbackFrame = 0.f, walkBlend = 0.f;
  V3 previousRipley{}, previewVelocity{};
  bool haveRipleyPosition = false;
  addr lockedAmanda = 0;
  V3 amandaAnchor{};
  bool pWasDown = false;
  std::array<PhotoAnimationLibrary::HumanoidPose, 2> nativePose{};
  std::array<PhotoAnimationLibrary::HumanoidPose, 2> transitionPose{};
  int nativeMotion = -1;
  bool nativeMirror = false;
  float nativeTime = 0.f;
  float nativeBlendTime = 0.f;
};
LocalPeer s_localPeer;
std::atomic<bool> s_localPeerActive{false};
const char* s_localPeerMap = nullptr;
ms_t s_localPeerReadyAt = 0;

const char* LocalPeerLevel() {
  if (!s_localPeer.requested || s_active || ApiNetworkMatchActive()) return nullptr;
  return MpHumanPeerProbeLevel();
}

void PreviewWalkTick(LocalPeer& peer, std::vector<uint8_t>& packet, const WState& frame, float dt) {
  const V3 ripley{frame.pos[0], frame.pos[1], frame.pos[2]};
  const float travel = peer.haveRipleyPosition
      ? std::hypot(ripley.x - peer.previousRipley.x, ripley.z - peer.previousRipley.z) : 0.f;
  const bool flat = std::fabs(ripley.y - peer.previousRipley.y) < 0.06f;
  peer.previousRipley = ripley;
  peer.haveRipleyPosition = (frame.flags & F_HEAD_DELTA) != 0;
  int key = -1;
  if (!peer.lockedAmanda && camMode == 0 && !Down(VK_SHIFT) && !Down(VK_CONTROL)) {
    for (int i = 0; i < 4; ++i) {
      if (!Down(kWalkKeys[i])) continue;
      if (key >= 0) { key = -1; break; }
      key = i;
    }
  }
  const bool steady = flat && dt > 0.f && travel > dt * 0.3f && travel < dt * 3.f;
  if (peer.recording >= 0 && (peer.recording != key || !steady)) {
    auto& partial = peer.walk[peer.recording];
    if (partial.count < kWalkSamples) partial = {};
  }
  peer.recording = key;
  if (key >= 0 && steady) {
    auto& clip = peer.walk[key];
    if (clip.count < kWalkSamples && PreviewLegs(packet, frame, clip.frames[clip.count], false, 0.f)) {
      ++clip.count;
      clip.length += travel;
      clip.duration += dt;
      if (clip.count == kWalkSamples)
        Log("mp local peer: captured Ripley walk %c (%.2f m/s)", kWalkKeys[key], double(clip.length / clip.duration));
    }
  }

  const float forward = float(Down(VK_UP)) - float(Down(VK_DOWN));
  const float side = float(Down(VK_RIGHT)) - float(Down(VK_LEFT));
  // The preview faces Amanda, so the avatar's local direction is opposite to the arrow.
  const int requested = std::hypot(forward, side) < 0.5f ? -1
      : std::fabs(forward) >= std::fabs(side) ? (forward > 0.f ? 1 : 0) : (side > 0.f ? 2 : 3);
  const bool ready = requested >= 0 && peer.walk[requested].count == kWalkSamples;
  V3 target{};
  if (ready) {
    const auto& clip = peer.walk[requested];
    const float speed = clip.length / clip.duration / std::max(1.f, std::hypot(forward, side));
    target.x = speed * (forward * std::sin(peer.controlYaw) + side * std::cos(peer.controlYaw));
    target.z = speed * (forward * std::cos(peer.controlYaw) - side * std::sin(peer.controlYaw));
    if (peer.playback < 0) peer.playbackFrame = 0.f;
    peer.playback = requested;
  }
  const float ease = std::clamp(dt * 8.f, 0.f, 1.f);
  peer.previewVelocity.x += (target.x - peer.previewVelocity.x) * ease;
  peer.previewVelocity.z += (target.z - peer.previewVelocity.z) * ease;
  peer.origin.x += peer.previewVelocity.x * dt;
  peer.origin.z += peer.previewVelocity.z * dt;
  peer.walkBlend = std::clamp(peer.walkBlend + (ready ? dt : -dt) * 6.f, 0.f, 1.f);
  if (peer.playback < 0 || peer.walkBlend <= 0.f) {
    peer.playback = -1;
    return;
  }
  const auto& clip = peer.walk[peer.playback];
  const float samples = float(clip.count);
  peer.playbackFrame = std::fmod(peer.playbackFrame + dt * samples / clip.duration, samples);
  const size_t sample = size_t(peer.playbackFrame);
  const float fraction = peer.playbackFrame - float(sample);
  WalkSample pose = clip.frames[sample];
  const auto& next = clip.frames[(sample + 1) % clip.count];
  for (size_t i = 0; i < pose.legs.size(); ++i)
    pose.legs[i] = QNlerp(pose.legs[i], next.legs[i], fraction);
  PreviewLegs(packet, frame, pose, true, peer.walkBlend);
}

bool TickNativePreview(LocalPeer& peer, float dt) {
  using namespace PhotoAnimationLibrary;
  const float forward = float(Down(VK_UP)) - float(Down(VK_DOWN));
  const float side = float(Down(VK_RIGHT)) - float(Down(VK_LEFT));
  const bool crouch = Down(VK_CONTROL);
  const bool run = Down(VK_SHIFT);
  const bool lateral = std::fabs(side) > 0.f && std::fabs(side) >= std::fabs(forward);
  const bool moving = !crouch && (side != 0.f || forward != 0.f);
  HumanoidMotion motion = HumanoidMotion::TaylorIdle;
  bool mirror = false;
  if (crouch) motion = HumanoidMotion::Crouch;
  else if (moving) {
    if (lateral) {
      motion = run ? HumanoidMotion::RunStrafe : HumanoidMotion::Strafe;
      mirror = side > 0.f;  // the avatars face the player
    } else if (forward > 0.f) {
      motion = HumanoidMotion::Back;
    } else {
      motion = run ? (Down(VK_MENU) ? HumanoidMotion::Sprint : HumanoidMotion::Run) : HumanoidMotion::Walk;
    }
  }
  const bool changed = peer.nativeMotion != int(motion) || peer.nativeMirror != mirror;
  if (changed) {
    peer.transitionPose = peer.nativePose;
    peer.nativeTime = 0.f;
    peer.nativeBlendTime = 0.f;
  }
  const float speed = moving ? HumanoidStrideSpeed(motion) : 0.f;
  const float f = lateral ? 0.f : forward;
  const float s = lateral ? side : 0.f;
  const float x = speed * (f * std::sin(peer.controlYaw) + s * std::cos(peer.controlYaw));
  const float z = speed * (f * std::cos(peer.controlYaw) - s * std::sin(peer.controlYaw));
  const float ease = std::clamp(dt * 8.f, 0.f, 1.f);
  peer.previewVelocity.x += (x - peer.previewVelocity.x) * ease;
  peer.previewVelocity.z += (z - peer.previewVelocity.z) * ease;
  const float rate = speed > 0.1f ? std::hypot(peer.previewVelocity.x, peer.previewVelocity.z) / speed : 1.f;
  peer.nativeTime += dt * std::clamp(rate, 0.f, 4.f);
  peer.nativeBlendTime = std::min(peer.nativeBlendTime + dt, 0.18f);
  for (size_t i = 0; i < peer.nativePose.size(); ++i) {
    HumanoidPose pose;
    const auto clip = i == 1 && motion == HumanoidMotion::TaylorIdle ? HumanoidMotion::SamuelsIdle : motion;
    if (!SampleHumanoid(clip, peer.nativeTime, mirror, pose)) {
      static bool reported = false;
      if (!reported) Log("mp local peer: native locomotion sample unavailable (clip %d)", int(clip));
      reported = true;
      return false;
    }
    const auto& from = peer.transitionPose[i];
    const float blend = peer.nativeBlendTime / 0.18f;
    for (size_t k = 0; k < pose.Count; ++k) {
      if (from.has[k] && pose.has[k])
        pose.rotation[k] = QNlerp(from.rotation[k], pose.rotation[k], blend);
      else if (from.has[k] && !pose.has[k] && blend < 1.f) {
        pose.rotation[k] = from.rotation[k];
        pose.has[k] = true;
      }
    }
    if (blend < 1.f)
      for (size_t side = 0; side < pose.footContact.size(); ++side)
        pose.footContact[side] = std::min(from.footContact[side], pose.footContact[side]);
    pose.upperWeight = from.upperWeight + (pose.upperWeight - from.upperWeight) * blend;
    pose.hipsHeight = from.hipsHeight + (pose.hipsHeight - from.hipsHeight) * blend;
    peer.nativePose[i] = pose;
  }
  if (changed) Log("mp local peer: native locomotion clip=%d mirror=%d root speed=%.2f m/s",
      int(motion), int(mirror), double(speed));
  peer.nativeMotion = int(motion);
  peer.nativeMirror = mirror;
  peer.origin.x += peer.previewVelocity.x * dt;
  peer.origin.z += peer.previewVelocity.z * dt;
  return true;
}

bool LocalPeerTick(ms_t now, const char* map, addr currentPlayer, const PuppetGaze& previewGaze) {
  auto& peer = s_localPeer;
  const uint16_t level = map ? PupLevelHash(map) : 0;
  if (!map || (peer.joinedAt && peer.level != level)) {
    s_localPeerActive = false;
    peer.lockedAmanda = 0;
    peer.pWasDown = false;
    if (peer.joinedAt) {
      for (int i = 0; i < peer.joined; ++i) PupForget(kLocalPeerId + i);
      peer.joined = 0;
      peer.joinedAt = 0;
      Log("mp local peer: left");
    }
    return false;
  }
  if (!peer.joinedAt) {
    if (!currentPlayer || !Safe([&] {
          peer.origin = rv3(currentPlayer + 0x70);
          peer.viewYaw = rf(currentPlayer + 0x174);
          V3 camera{}, direction{};
          if (ViewDir(camera, direction) && std::hypot(direction.x, direction.z) > 0.1f)
            peer.viewYaw = std::atan2(direction.x, direction.z);
          const float distance = peer.mirrorLook ? 2.8f : 1.6f;
          peer.origin.x += distance * std::sin(peer.viewYaw);
          peer.origin.z += distance * std::cos(peer.viewYaw);
        })) return false;
    peer.level = level;
    peer.controlYaw = peer.viewYaw;
    peer.recording = peer.playback = -1;
    peer.walkBlend = 0.f;
    peer.previewVelocity = {};
    peer.haveRipleyPosition = false;
    peer.nativeMotion = -1;
    peer.nativePose = {};
    peer.transitionPose = {};
    peer.joinedAt = now;
    peer.sentAt = 0;
    peer.reportAt.fill(0);
    Log("mp local peer: joined level=%s count=%d bones=%s mirror_look=%d mixed=%d", map, peer.requested,
        peer.samplePose ? "Amanda" : "native", int(peer.mirrorLook), int(peer.mixedAppearances));
  }
  for (int i = peer.requested; i < peer.joined; ++i) PupForget(kLocalPeerId + i);
  peer.joined = peer.requested;
  s_localPeerActive = peer.joined != 0;
  const bool pDown = peer.mixedAppearances && camMode == 0 && Down('P');
  if (peer.lockedAmanda != currentPlayer || !peer.mixedAppearances || camMode != 0) peer.lockedAmanda = 0;
  if (pDown && !peer.pWasDown) {
    if (peer.lockedAmanda) {
      peer.lockedAmanda = 0;
      Log("mp local peer: Amanda movement lock off");
    } else if (currentPlayer && Safe([&] { peer.amandaAnchor = rv3(currentPlayer + 0x70); })) {
      if (std::isfinite(peer.amandaAnchor.x) && std::isfinite(peer.amandaAnchor.z))
        peer.lockedAmanda = currentPlayer;
      if (peer.lockedAmanda) Log("mp local peer: Amanda movement lock on");
    }
    peer.haveRipleyPosition = false;
  }
  peer.pWasDown = pDown;
  if (peer.lockedAmanda && !HoldActorHorizontal(peer.lockedAmanda, peer.amandaAnchor.x, peer.amandaAnchor.z)) {
    peer.lockedAmanda = 0;
    Log("mp local peer: Amanda movement lock released (no live physics body)");
  }
  if (now - peer.sentAt < 50) return true;
  const float dt = peer.sentAt ? std::min(float(now - peer.sentAt) / 1000.f, 0.10f) : 0.f;
  peer.sentAt = now;
  const float seconds = float(now - peer.joinedAt) / 1000.f;
  const float step = peer.mirrorLook ? 0.f : std::clamp((seconds - 4.f) / 2.f, 0.f, 1.f);
  const float turn = std::clamp((seconds - 8.f) / 2.f, 0.f, 1.f);
  static std::vector<uint8_t> packet;
  WState frame{};
  bool captured = false;
  bool native = false;
  const bool dedicatedPreview = _stricmp(map, "ENG_TowPlatform") != 0 || MpHumanAvatarMap();
  if (peer.samplePose && (peer.ripleyPose
      ? EncodeRipleyPreview(kLocalPeerId, peer.level, packet)
      : PupEncodeLocal(AV_HUMAN, kLocalPeerId, peer.level, packet))) {
    memcpy(&frame, packet.data(), sizeof frame);
    frame.flags &= (F_POSE | F_HIPS | F_HEAD_DELTA);
    captured = true;
    if (peer.ripleyPose && (frame.flags & F_POSE)) {
      int action = -1, crouched = -1;
      Safe([&] {
        const addr state = rp(currentPlayer + 0x36c);
        if (state) action = rd<uint8_t>(state + 0x1a);
        crouched = rd<uint8_t>(currentPlayer + 0x2af) != 0;
      });
      if (action != peer.ripleyAction || crouched != peer.ripleyCrouched)
        Log("mp local peer: Ripley live pose action=%d crouched=%d bones=%u", action, crouched, unsigned(frame.nb));
      peer.ripleyAction = action;
      peer.ripleyCrouched = crouched;
    }
  } else {
    packet.resize(sizeof frame);
  }
  frame.ts = uint32_t(now);
  frame.level = peer.level;
  frame.avatar = AV_HUMAN;
  frame.ent = frame.inst = 0;
  if (peer.mixedAppearances) {
    V3 viewOrigin{}, direction{};
    if (ViewDir(viewOrigin, direction) && std::hypot(direction.x, direction.z) > 0.01f)
      peer.controlYaw = std::atan2(direction.x, direction.z);
    if (peer.wireDrive) {
      frame.gazeActive = previewGaze.active;
      frame.gazeYaw = int16_t(std::lround(previewGaze.yaw * 10000.f));
      frame.gazePitch = int16_t(std::lround(previewGaze.pitch * 10000.f));
      const bool checking = now < peer.checkUntil;
      frame.crouched = checking && peer.checkSpeed <= 0;
      const float speed = !checking || peer.checkSpeed < 0 ? 0.f : peer.checkSpeed == 0 ? 0.9f : peer.checkSpeed == 3 ? 3.8f : 1.5f;
      peer.origin.x += dt * speed * std::sin(peer.controlYaw);
      peer.origin.z += dt * speed * std::cos(peer.controlYaw);
    } else if (!peer.ripleyPose && !peer.nativeDrive) {
      native = s_nativeLegHook && dedicatedPreview && TickNativePreview(peer, dt);
      if (!native) PreviewWalkTick(peer, packet, frame, dt);
    }
    frame.yaw = WrapPi(peer.controlYaw + kPi);
    const auto world = YawRotation(frame.yaw);
    frame.wq[0] = frame.wq[2] = 0;
    frame.wq[1] = int16_t(std::lround(32767.f * world.y));
    frame.wq[3] = int16_t(std::lround(32767.f * world.w));
  } else if (peer.mirrorLook && captured) {
    frame.yaw = WrapPi(frame.yaw + kPi);
    const int16_t x = frame.wq[0], y = frame.wq[1], z = frame.wq[2], w = frame.wq[3];
    frame.wq[0] = z, frame.wq[1] = w, frame.wq[2] = -x, frame.wq[3] = -y;
  } else {
    frame.yaw = WrapPi(peer.viewYaw + kPi - 0.5f * kPi * turn);
    frame.wq[0] = frame.wq[2] = 0;
    frame.wq[1] = int16_t(std::lround(32767.f * std::sin(frame.yaw * 0.5f)));
    frame.wq[3] = int16_t(std::lround(32767.f * std::cos(frame.yaw * 0.5f)));
  }
  for (int i = 0; i < peer.joined; ++i) {
    frame.who = kLocalPeerId + i;
    const bool samuels = peer.mixedAppearances && (i % 2 != 0);
    if (samuels) frame.flags |= F_SAMUELS;
    else frame.flags &= ~F_SAMUELS;
    std::snprintf(frame.ident, sizeof frame.ident, "%s",
        samuels ? "SAMUELS" : dedicatedPreview ? "TAYLOR" : "AMANDA");
    const float lateral = (peer.joined == 1 ? 0.f : (i % 2 == 0 ? -.48f : .48f)) + (peer.mixedAppearances ? 0.f : .8f * step);
    const float forward = float(i / 2) * 1.05f;
    frame.pos[0] = peer.origin.x + lateral * std::cos(peer.viewYaw) + forward * std::sin(peer.viewYaw);
    frame.pos[1] = peer.origin.y + 0.04f;
    frame.pos[2] = peer.origin.z - lateral * std::sin(peer.viewYaw) + forward * std::cos(peer.viewYaw);
    memcpy(frame.wt, frame.pos, sizeof frame.wt);
    memcpy(packet.data(), &frame, sizeof frame);
    const auto* pose = native ? &peer.nativePose[samuels ? 1 : 0] : nullptr;
    if (!OnState(packet.data(), packet.size(), 0, peer.level, false, frame.who, AV_HUMAN, -1, pose)) {
      Log("mp local peer: state frame rejected (slot %d)", i);
      peer.requested = 0;
      break;
    }
  }
  return true;
}
#endif

ms_t s_tickAt = 0;
MpSearchHintClock s_searchHint;
ms_t s_searchHintAt = 0;
struct SearchCandidate {
  V3 position;
  int floor;
};
SearchCandidate s_searchCandidate{};
ms_t s_searchCandidateAt = 0;

void ResetSearchHint() {
  Excl lock;
  s_searchHint = {};
  s_searchCandidateAt = 0;
}

void SearchHintTick(ms_t now) {
  if (now < s_searchHintAt) return;
  s_searchHintAt = now + 500;
  if (!npc || !MpAlienGameplay()) {
    ResetSearchHint();
    return;
  }
  const bool inVent = g_alienVentView.load();
  std::array<uint64_t, kMpMaxClients> participants{};
  const auto end = participants.begin() + MpSearchHumanPeers(participants.data(), participants.size());
  std::array<SearchCandidate, kMpMaxClients> humans{};
  size_t count = 0;
  {
    Shared lock;
    for (size_t i = 0; i < kMpMaxClients; ++i) {
      const auto& slot = s_slot[i];
      if (!slot.used || slot.ghost || slot.forget || !slot.count || now - slot.lastRecv > 1500 ||
          std::find(participants.begin(), end, slot.who) == end) continue;
      const auto& frame = slot.fr[slot.head];
      if (frame.avatar != AV_HUMAN || (frame.flags & (F_HIDDEN | F_NOBODY | F_DEAD))) continue;
      humans[count++] = {{frame.pos[0], frame.pos[1], frame.pos[2]}, frame.mapFloor};
    }
  }
  V3 alien{}, eye{}, forward{};
  if (!Safe([&] { alien = rv3(npc + 0x70); })) return;
  const bool checkSight = !inVent && hkWorld && ViewDir(eye, forward);
  const SearchCandidate* candidate = nullptr;
  float best = 1e9f;
  bool seen = false;
  for (size_t i = 0; i < count; ++i) {
    const V3& human = humans[i].position;
    if (!std::isfinite(human.x) || !std::isfinite(human.y) || !std::isfinite(human.z)) continue;
    const float score = std::hypot(human.x - alien.x, human.z - alien.z) + 2.f * std::fabs(human.y - alien.y);
    if (score < best) best = score, candidate = &humans[i];
    if (!checkSight || seen) continue;
    const V3 target{human.x, human.y + 1.15f, human.z};
    const V3 delta{target.x - eye.x, target.y - eye.y, target.z - eye.z};
    const float distance = std::hypot(delta.x, delta.y, delta.z);
    if (distance > 18.f || delta.x * forward.x + delta.y * forward.y + delta.z * forward.z < .7f * distance) continue;
    V3 hit{};
    seen = !RayHit(eye, target, hit) ||
           std::hypot(hit.x - target.x, hit.y - target.y, hit.z - target.z) <= .55f;
  }
  Excl lock;
  s_searchCandidateAt = candidate ? now : 0;
  if (candidate) s_searchCandidate = *candidate;
  const auto previous = s_searchHint.hint.phase;
  s_searchHint.Tick(now, candidate ? &candidate->position : nullptr, seen,
                    !inVent && checkSight && !g_mpPauseMenuOpen && !GameMenuMapActive());
  if (previous != MpSearchPhase::Offered && s_searchHint.hint.phase == MpSearchPhase::Offered)
    Log("mp director hint: offered");
}
constexpr size_t kNoAppearanceSlot = kMpHumanSlots;
constexpr int kAppearanceWrist = 24, kAppearanceFingers = 32, kAppearanceFingersPerHand = 15;
struct AppearancePalm {
  Q basis{0.f, 0.f, 0.f, 1.f};
  std::array<float, 3> center{};
  bool ready = false;
};
struct LocalAppearanceRig {
  Skel skeleton;
  std::array<X, kMaxB> localRest;
  std::array<Q, kMaxB> modelRest;
  std::array<int, kMaxB> sourceBone;
  std::array<bool, kMaxB> head;
  std::array<float, kMaxB> upperBodyClearance{};
  std::array<std::array<float, kMaxB>, 2> gripWeights{};
  std::array<AppearancePalm, 2> palms{};
  std::array<float, 3> hipsRest{};
};
using LocalAppearancePalette = std::array<ReplayPose::Bone, kMaxB>;
struct LocalAppearanceRigs {
  LocalAppearanceRig source{}, body{};
};
struct LocalAppearanceFrame {
  addr sourceAnim = 0, bodyAnim = 0, palette = 0;
  std::shared_ptr<const LocalAppearanceRigs> rigs;
  float crouch = 0.f;
  bool samuels = false;
};
struct {
  int skin = MP_SKIN_AMANDA;
  size_t slot = kNoAppearanceSlot;
#ifdef ALIENMOD_DEV_TOOLS
  int previewSkin = MP_SKIN_AMANDA;
#endif
  addr source = 0, body = 0;
  std::shared_ptr<const LocalAppearanceRigs> rigs;
  LocalAppearanceFrame frame{};
  std::atomic<addr> hiddenPlayer{0}, animatedBody{0}, paletteKey{0};
  std::atomic<ms_t> paletteAt{0};
  std::atomic<bool> clearanceReported{false}, gripReported{false};
  ms_t crouchAt = 0;
  float crouch = 0.f;
  bool reported = false;
} s_localAppearance;

bool NormalizeGripAxis(float* axis) {
  const float length = std::hypot(axis[0], axis[1], axis[2]);
  if (!std::isfinite(length) || length < 0.0001f) return false;
  for (int i = 0; i < 3; ++i) axis[i] /= length;
  return true;
}

void GripCross(const float* a, const float* b, float* out) {
  out[0] = a[1] * b[2] - a[2] * b[1];
  out[1] = a[2] * b[0] - a[0] * b[2];
  out[2] = a[0] * b[1] - a[1] * b[0];
}

AppearancePalm ReadAppearancePalm(const LocalAppearanceRig& rig,
                                  const std::array<std::array<float, 3>, kMaxB>& positions, int side) {
  const auto& names = rig.skeleton.named;
  const int wrist = names[kAppearanceWrist + side * 7];
  const int first = kAppearanceFingers + side * kAppearanceFingersPerHand;
  const int index = names[first], middle = names[first + 3], pinky = names[first + 6], ring = names[first + 9];
  if (std::min({wrist, index, middle, pinky, ring}) < 0) return {};
  const Q inverse = QConj(rig.modelRest[wrist]);
  float across[3], forward[3], center[3];
  for (int axis = 0; axis < 3; ++axis) {
    across[axis] = positions[index][axis] - positions[pinky][axis];
    forward[axis] = (positions[index][axis] + positions[middle][axis] +
                     positions[ring][axis] + positions[pinky][axis]) * 0.25f - positions[wrist][axis];
    center[axis] = forward[axis] * 0.5f;
  }
  float rows[16]{};
  QRot(inverse, across, rows);
  QRot(inverse, forward, rows + 8);
  if (!NormalizeGripAxis(rows + 8)) return {};
  GripCross(rows + 8, rows, rows + 4);
  if (!NormalizeGripAxis(rows + 4)) return {};
  GripCross(rows + 4, rows + 8, rows);
  AppearancePalm palm{};
  palm.basis = QFromRowMatrix(rows);
  QRot(inverse, center, palm.center.data());
  palm.ready = true;
  return palm;
}

bool ReadAppearanceRig(addr actor, LocalAppearanceRig& rig) {
  if (!ReadSkel(actor, rig.skeleton) || rig.skeleton.named[0] < 0) return false;
  bool ready = false;
  return Safe([&] {
    const auto& skel = rig.skeleton;
    const addr rest = rp(skel.skel + 0x24);
    if (!rest || rd<int>(skel.skel + 0x28) != skel.n) return;
    const int head = skel.named[kHeadBone];
    std::array<float, kMaxB> byJoint;
    byJoint.fill(-1.f);
    std::array<std::array<float, kMaxB>, 2> gripByJoint;
    for (auto& side : gripByJoint) side.fill(-1.f);
    constexpr std::pair<int, float> clearanceByName[]{
      {2, 0.22f}, {3, 0.60f}, {4, 1.f}, {5, 1.f},
      {18, 1.f}, {19, 0.90f}, {20, 0.75f}, {21, 0.40f}, {22, 0.25f}, {23, 0.10f}, {24, 0.f},
      {25, 1.f}, {26, 0.90f}, {27, 0.75f}, {28, 0.40f}, {29, 0.25f}, {30, 0.10f}, {31, 0.f},
    };
    for (const auto& entry : clearanceByName)
      if (const int index = skel.named[entry.first]; index >= 0) byJoint[index] = entry.second;
    constexpr float gripAlongArm[]{0.f, 0.16f, 0.28f, 0.55f, 0.67f, 0.83f, 1.f};
    for (size_t side = 0; side < gripByJoint.size(); ++side)
      for (size_t joint = 0; joint < std::size(gripAlongArm); ++joint)
        if (const int index = skel.named[18 + side * 7 + joint]; index >= 0)
          gripByJoint[side][index] = gripAlongArm[joint];
    std::array<std::array<float, 3>, kMaxB> positions{};
    for (int i = 0; i < skel.n; ++i) {
      const addr bone = rest + addr(i) * 0x30;
      const int parent = skel.par[i];
      if (parent >= i || parent < -1) return;
      X& local = rig.localRest[i];
      for (int axis = 0; axis < 3; ++axis) {
        local.t[axis] = rf(bone + axis * 4);
        local.s[axis] = rf(bone + 0x20 + axis * 4);
      }
      local.q = QNorm({rf(bone + 0x10), rf(bone + 0x14), rf(bone + 0x18), rf(bone + 0x1c)});
      rig.modelRest[i] = parent < 0 ? local.q : QNorm(QMul(rig.modelRest[parent], local.q));
      if (parent < 0) std::copy_n(local.t, 3, positions[i].begin());
      else {
        QRot(rig.modelRest[parent], local.t, positions[i].data());
        for (int axis = 0; axis < 3; ++axis) positions[i][axis] += positions[parent][axis];
      }
      rig.head[i] = i == head || (parent >= 0 && rig.head[parent]);
      rig.upperBodyClearance[i] = byJoint[i] >= 0.f ? byJoint[i] : parent >= 0 ? rig.upperBodyClearance[parent] : 0.f;
      for (size_t side = 0; side < gripByJoint.size(); ++side) {
        const float own = gripByJoint[side][i];
        rig.gripWeights[side][i] = own >= 0.f ? own : parent >= 0 ? rig.gripWeights[side][parent] : 0.f;
      }
    }
    rig.hipsRest = positions[skel.hips];
    for (int side = 0; side < int(rig.palms.size()); ++side)
      rig.palms[side] = ReadAppearancePalm(rig, positions, side);
    ready = true;
  }) && ready;
}

void ResetLocalAppearance(bool clearPassage = false) {
  auto& preview = s_localAppearance;
  preview.hiddenPlayer = 0;
  preview.animatedBody = 0;
  preview.paletteKey = 0;
  preview.paletteAt = 0;
  preview.clearanceReported = false;
  preview.crouch = 0.f;
  preview.crouchAt = 0;
  if (preview.slot != kNoAppearanceSlot) ReleaseMpHuman(preview.slot, clearPassage);
  preview.slot = kNoAppearanceSlot;
  preview.skin = MP_SKIN_AMANDA;
  preview.reported = false;
  preview.gripReported = false;
  preview.rigs.reset();
  {
    Excl lock;
    preview.frame = {};
  }
  preview.source = preview.body = 0;
}

Q GripSegmentTurn(const ReplayPose::Bone& oldStart, const ReplayPose::Bone& oldEnd,
                  const ReplayPose::Bone& newStart, const ReplayPose::Bone& newEnd) {
  float from[3], to[3], axis[3];
  for (int i = 0; i < 3; ++i) {
    from[i] = oldEnd.translation[i] - oldStart.translation[i];
    to[i] = newEnd.translation[i] - newStart.translation[i];
  }
  if (!NormalizeGripAxis(from) || !NormalizeGripAxis(to)) return {0.f, 0.f, 0.f, 1.f};
  GripCross(from, to, axis);
  const float dot = from[0] * to[0] + from[1] * to[1] + from[2] * to[2];
  if (dot < -0.999f) {
    const float x[]{1.f, 0.f, 0.f}, y[]{0.f, 1.f, 0.f};
    GripCross(from, std::fabs(from[0]) < 0.8f ? x : y, axis);
    return QNorm({axis[0], axis[1], axis[2], 0.f});
  }
  return QNorm({axis[0], axis[1], axis[2], 1.f + dot});
}

bool FitAppearanceGrip(const LocalAppearanceRigs& rigs, const LocalAppearancePalette& live,
                       ReplayPose::Bone* palette, int side) {
  const auto& source = rigs.source;
  const auto& dest = rigs.body;
  const int wristName = kAppearanceWrist + side * 7;
  const int srcWrist = source.skeleton.named[wristName], dstWrist = dest.skeleton.named[wristName];
  if (srcWrist < 0 || dstWrist < 0) return false;
  const auto& wrist = live[srcWrist];
  auto& fitted = palette[dstWrist];
  const auto& nativePalm = source.palms[side];
  const auto& avatarPalm = dest.palms[side];
  float wristOffset[3]{};
  if (nativePalm.ready && avatarPalm.ready) {
    const Q palm = QMul(wrist.rotation, nativePalm.basis);
    fitted.rotation = QNorm(QMul(palm, QConj(avatarPalm.basis)));
    float sourceCenter[3], destCenter[3];
    QRot(wrist.rotation, nativePalm.center.data(), sourceCenter);
    QRot(fitted.rotation, avatarPalm.center.data(), destCenter);
    for (int axis = 0; axis < 3; ++axis) wristOffset[axis] = sourceCenter[axis] - destCenter[axis];
  }
  float offset[3];
  for (int axis = 0; axis < 3; ++axis)
    offset[axis] = wrist.translation[axis] + wristOffset[axis] - fitted.translation[axis];
  if (!std::isfinite(std::hypot(offset[0], offset[1], offset[2]))) return false;
  for (int i = 0; i < dest.skeleton.n; ++i)
    for (int axis = 0; axis < 3; ++axis)
      palette[i].translation[axis] += offset[axis] * dest.gripWeights[side][i];

  const int first = kAppearanceFingers + side * kAppearanceFingersPerHand;
  for (int digit = first; digit < first + kAppearanceFingersPerHand; digit += 3) {
    Q turn{0.f, 0.f, 0.f, 1.f};
    for (int segment = 0; segment < 3; ++segment) {
      const int name = digit + segment;
      const int src = source.skeleton.named[name], dst = dest.skeleton.named[name];
      if (src < 0 || dst < 0) continue;
      if (segment < 2) {
        const int srcNext = source.skeleton.named[name + 1], dstNext = dest.skeleton.named[name + 1];
        if (srcNext >= 0 && dstNext >= 0)
          turn = GripSegmentTurn(palette[dst], palette[dstNext], live[src], live[srcNext]);
      }
      auto& bone = palette[dst];
      bone.rotation = QNorm(QMul(turn, bone.rotation));
      std::copy_n(live[src].translation, 3, bone.translation);
    }
  }
  return nativePalm.ready && avatarPalm.ready;
}

void RetargetLocalAppearance(const LocalAppearanceFrame& frame, const LocalAppearancePalette& live,
                             ReplayPose::Bone* palette) {
  const auto& source = frame.rigs->source;
  const auto& dest = frame.rigs->body;
  std::array<X, kMaxB> model;
  for (int i = 0; i < dest.skeleton.n; ++i) {
    const int parent = dest.skeleton.par[i], from = dest.sourceBone[i];
    const X& rest = dest.localRest[i];
    X& out = model[i];
    out = rest;
    if (parent >= 0) {
      QRot(model[parent].q, rest.t, out.t);
      for (int axis = 0; axis < 3; ++axis) out.t[axis] += model[parent].t[axis];
      out.q = QNorm(QMul(model[parent].q, rest.q));
    }
    if (from >= 0) {
      const auto& bone = live[from];
      out.q = QNorm(QMul(QMul(bone.rotation, QConj(source.modelRest[from])), dest.modelRest[i]));
      if (i == dest.skeleton.hips)
        for (int axis = 0; axis < 3; ++axis)
          out.t[axis] = dest.hipsRest[axis] + bone.translation[axis] - source.hipsRest[axis];
    }
    if (dest.head[i] && parent >= 0) std::copy_n(model[parent].t, 3, out.t);
    auto& bone = palette[i];
    std::copy_n(out.t, 3, bone.translation);
    bone.translation[3] = 0.f;
    bone.rotation = out.q;
    for (int axis = 0; axis < 3; ++axis) bone.scale[axis] = dest.head[i] ? 0.f : out.s[axis];
    bone.scale[3] = 0.f;
  }
  if (frame.samuels) {
    const bool left = FitAppearanceGrip(*frame.rigs, live, palette, 0);
    const bool right = FitAppearanceGrip(*frame.rigs, live, palette, 1);
    if (left && right && !s_localAppearance.gripReported.exchange(true))
      Log("mp self body: Samuels palm planes and finger contacts aligned to Amanda");
  }
}

void LocalAppearanceTick(const std::array<bool, kMpHumanSlots>& remoteHumans, bool clearPassage) {
  auto& preview = s_localAppearance;
  int skin = MpLocalCampaignSkin();
#ifdef ALIENMOD_DEV_TOOLS
  if (!MpSessionInProgress() && !s_active) skin = preview.previewSkin;
#endif
  if (!MpNamedCampaignSkin(skin) || camMode != 0 || photo.on || !player || clearPassage || !MpHumanAvatarMap()) {
    if (preview.slot != kNoAppearanceSlot) ResetLocalAppearance(clearPassage);
    return;
  }
  if (preview.slot != kNoAppearanceSlot && (preview.skin != skin || remoteHumans[preview.slot]))
    ResetLocalAppearance();
  if (preview.slot == kNoAppearanceSlot) {
    const auto available = std::find(remoteHumans.rbegin(), remoteHumans.rend(), false);
    if (available == remoteHumans.rend()) return;
    preview.slot = size_t(available.base() - remoteHumans.begin() - 1);
    preview.skin = skin;
  }
  const auto actors = ActiveChars();
  if (std::find(actors.begin(), actors.end(), player) == actors.end() || DeathState(player)) {
    ResetLocalAppearance();
    return;
  }
  const bool samuels = skin == MP_SKIN_SAMUELS;
  const addr body = SpawnOrFindMpHuman(preview.slot, samuels, nullptr, true);
  if (!body) {
    preview.hiddenPlayer = 0;
    preview.paletteKey = 0;
    return;
  }
  if (preview.body != body || preview.source != player) {
    preview.hiddenPlayer = 0;
    preview.paletteKey = 0;
    preview.paletteAt = 0;
    auto rigs = std::make_shared<LocalAppearanceRigs>();
    if (!ReadAppearanceRig(player, rigs->source) || !ReadAppearanceRig(body, rigs->body)) return;
    const auto& source = rigs->source.skeleton;
    const auto& dest = rigs->body.skeleton;
    if (dest.faceRig != int(samuels) || dest.named[kHeadBone] < 0) return;
    rigs->body.sourceBone.fill(-1);
    int mapped = 0;
    for (int k = 0; k < kNamed; ++k)
      if (source.named[k] >= 0 && dest.named[k] >= 0) {
        rigs->body.sourceBone[dest.named[k]] = source.named[k];
        ++mapped;
      }
    if (mapped < 40) return;
    preview.rigs = std::move(rigs);
    preview.source = player;
    preview.body = body;
    preview.reported = false;
    preview.animatedBody = body;
    Log("mp self body: %s actor=%08X, %d mapped bones, source=%08X",
        samuels ? "SAMUELS" : "TAYLOR", unsigned(body), mapped, unsigned(player));
  }
  // Keep the staging collider clear of the playable character. Only the skin overlaps Amanda.
  Safe([&] {
    const V3 at = rv3(player + 0x70), parked = rv3(body + 0x70);
    const float yaw = rf(player + 0x174);
    const float x = at.x - 0.95f * std::sin(yaw), z = at.z - 0.95f * std::cos(yaw);
    if (std::hypot(x - parked.x, at.y - parked.y, z - parked.z) > 0.42f) TpMove(body, x, at.y, z);
  });
  uint8_t crouched = 0;
  SafeRead(player + 0x2af, crouched);
  const ms_t now = NowMs();
  const float step = preview.crouchAt ? std::min(float(now - preview.crouchAt) / 110.f, 1.f) : 1.f;
  preview.crouchAt = now;
  preview.crouch = samuels ? std::clamp(preview.crouch + (crouched ? step : -step), 0.f, 1.f) : 0.f;
  LocalAppearanceFrame frame{player + 0x3f0, body + 0x3f0, 0, preview.rigs, preview.crouch, samuels};
  if (!Safe([&] {
    const addr pose = rp(frame.bodyAnim + 0x24c);
    if (pose && rp(pose) == frame.rigs->body.skeleton.skel) frame.palette = rp(pose + 0x10);
  }) || !frame.palette) {
    preview.paletteKey = 0;
    preview.hiddenPlayer = 0;
    return;
  }
  {
    Excl lock;
    preview.frame = frame;
    preview.paletteKey = frame.palette;
  }
  const ms_t rendered = preview.paletteAt.load();
  const bool visible = rendered && NowMs() - rendered < 500;
  preview.hiddenPlayer = visible ? player : 0;
  if (visible && !preview.reported) {
    preview.reported = true;
    Log("mp self body: live palette submitted (%d bones), hiding Amanda", frame.rigs->body.skeleton.n);
  }
}

void OnGameTick(Invocation&) {  // LocoUpdate (поток игры, общий замок мода): раз в ~10 мс
  const ms_t now = NowMs();
  if (now - s_tickAt < 10) return;
  s_tickAt = now;
  RefreshHostAlienCapture(now);
  RefreshNpcCapture(now);
  SearchHintTick(now);
#ifdef ALIENMOD_DEV_TOOLS
  const char* localPeerLevel = nullptr;
  addr localPlayer = 0;
  if (!MpSessionInProgress() && (s_localPeer.requested || s_localPeer.joined)) {
    int state = 0;
    Safe([&] {
      const addr game = rp(rp(VA(va::GameGlobals)) + 0x48);
      if (game) state = rd<int>(game + 8);
    });
    const char* map = state == 4 || state == 5 ? MpHumanPeerProbeLevel() : nullptr;
    if (map != s_localPeerMap) {
      if (s_localPeerMap) PupResetWorld();
      s_localPeerMap = map;
      s_localPeerReadyAt = now + 2000;
    }
    if (map && now >= s_localPeerReadyAt && LocalPeerLevel()) {
      localPlayer = ReadCurrentPlayer();
      if (localPlayer && (s_localPeer.joined || ReadLook(localPlayer).parts > 0)) localPeerLevel = map;
    }
  } else {
    s_localPeerMap = nullptr;
  }
#endif
  // своё тело и его скелет
  addr mine = MyBody();
#ifdef ALIENMOD_DEV_TOOLS
  if (localPeerLevel) mine = localPlayer;
#endif
  {
    addr curCh, curSkel;
    {
      Shared l;
      curCh = s_mine.ch, curSkel = s_mine.sk.skel;
    }
    addr skelNow = 0;
    if (mine) Safe([&] { const addr P7 = rp(mine + 0x3f0 + 0x24c); skelNow = P7 ? rp(P7) : 0; });
    if (mine != curCh || skelNow != curSkel) {
      static Skel sk;
      const bool ok = mine && ReadSkel(mine, sk);
      const Look look = mine ? ReadLook(mine) : Look{};
      {
        Excl l;
        s_mine.ch = mine;
        s_mine.avatar = s_myAvatar;
        if (ok) s_mine.sk = sk;
        else s_mine.sk.n = 0, s_mine.sk.skel = skelNow;
        memcpy(s_mine.fp, look.ident, sizeof s_mine.fp);
      }
      s_myChar = mine;
      if (mine)
        MpNote("puppet: my body %s %08X (%s, %d parts) — skeleton %d bones, %d by name%s, hips %d (%.2f m)", CharName(mine).c_str(),
               unsigned(mine), look.ident[0] ? look.ident : "?", look.parts, ok ? sk.n : 0, ok ? sk.found : 0,
               ok && !sk.fromNames ? " (game lookup)" : "", ok ? sk.hips : -1, double(ok ? sk.restHips : 0.f));
    }
  }
  const PuppetGaze localGaze = ReadCameraGaze(now, mine);
  {
    Excl lock;
    s_viewGaze = localGaze;
  }
  bool active = s_active;
#ifdef ALIENMOD_DEV_TOOLS
  const PuppetGaze previewGaze{localGaze.active, WrapPi(localGaze.yaw + kPi), localGaze.pitch};
  const bool localPeer = LocalPeerTick(now, localPeerLevel, localPlayer, previewGaze);
  active = active || localPeer;
#endif
  // куклы: что известно о каждом игроке (под замком — копия), решения и перенос — без него
  struct Info { bool used, forget, stale, nobody, ghost, clearPassage; int avatar; addr body; uint64_t who; Frame last; };
  static Info info[kSlots];
  {
    Shared l;
    for (int i = 0; i < kSlots; i++) {
      const Slot& s = s_slot[i];
      Info& in = info[i];
      in.used = s.used, in.forget = s.forget, in.avatar = s.avatar, in.body = s.body;
      in.who = s.who, in.ghost = s.ghost, in.clearPassage = false;
      in.stale = !s.count || now - s.lastRecv > kStaleMs;
      if (s.count) in.last = s.fr[s.head];
      in.nobody = s.count && (in.last.flags & F_NOBODY);
    }
  }
  const bool inMatch = MpSessionInProgress();
  const bool onPlank = inMatch && MpAtCampaignPlank();
  const bool inCutscene = CamCutsceneActive();
  const bool localHuman = player && mine == player && s_myAvatar == AV_HUMAN;
  V3 localPosition{};
  uint8_t crouchedInPassage = 0;
  const bool haveLocalPosition = localHuman && Safe([&] { localPosition = rv3(player + 0x70); });
  if (haveLocalPosition) SafeRead(player + 0x2af, crouchedInPassage);
  if (!inMatch || !localHuman) {
    s_humanTransitionUntil = 0;
    s_humanHeight = {};
  } else {
    bool dropping = false;
    if (!haveLocalPosition) s_humanHeight = {};
    else if (s_humanHeight.actor != player || now - s_humanHeight.at >= 40) {
      dropping = s_humanHeight.actor == player &&
          MpWorldSync::AvatarDropping(s_humanHeight.height, localPosition.y, now - s_humanHeight.at);
      s_humanHeight = {player, now, localPosition.y};
    }
    if (onPlank || inCutscene || dropping) s_humanTransitionUntil = now + 450;
  }
  const bool crossing = s_humanTransitionUntil > now;
  s_humanTransition = crossing;
  const std::vector<addr> act = ActiveChars();
  std::array<bool, kMpHumanSlots> remoteHumans{};
  for (size_t i = 0; i < remoteHumans.size(); ++i) {
    auto& peer = info[i];
    const bool remotePlayer = inMatch && peer.used && !peer.forget && !peer.stale &&
        !peer.ghost && peer.avatar == AV_HUMAN;
    if (remotePlayer) {
      const auto& remote = peer.last.pos;
      auto obstructs = [&](const V3& at) {
        return MpWorldSync::ClearAvatarPassage(peer.nobody || crossing, crouchedInPassage,
            s_passagePeers[i] == peer.who, std::hypot(localPosition.x - at.x, localPosition.z - at.z),
            haveLocalPosition ? std::fabs(localPosition.y - at.y) : 2.f);
      };
      peer.clearPassage = obstructs({remote[0], remote[1], remote[2]});
      if (!peer.clearPassage && crouchedInPassage && s_slot[i].kind == BK_MP_HUMAN &&
          std::find(act.begin(), act.end(), peer.body) != act.end()) {
        V3 actual{};
        peer.clearPassage = Safe([&] { actual = rv3(peer.body + 0x70); }) && obstructs(actual);
      }
    }
    s_passagePeers[i] = peer.clearPassage ? peer.who : 0;
    remoteHumans[i] = peer.body || (active && peer.used && !peer.forget && !peer.stale &&
                                  !peer.nobody && peer.avatar == AV_HUMAN);
  }
  LocalAppearanceTick(remoteHumans, crossing || inCutscene || onPlank);
  const bool dedicatedHumans = active && MpHumanAvatarMap();
  auto fits = [](int avatar, int kind) {
    return avatar == AV_ALIEN        ? kind == BK_ALIEN
         : avatar == AV_ANDROID     ? kind == BK_ANDROID
         : avatar == AV_FACEHUGGER  ? kind == BK_HUGGER
                                    : kind == BK_ANDROID || kind == BK_NPC || kind == BK_PLAYER || kind == BK_SAME || kind == BK_MP_HUMAN;
  };
  for (int i = 0; i < kSlots; i++) {
    Slot& s = s_slot[i];
    const Info& in = info[i];
    const bool drop = !in.used || in.forget || in.stale || !active || (s.ghost && !s_ghost);
    if (i >= kNpcBase) {  // NPC: смерть реплицируется F_DEAD; освобождаем, только если тело ушло/сменилось
      if (in.body) {
        const addr b = in.body;
        const bool present = std::find(act.begin(), act.end(), b) != act.end();
        uint32_t be = 0, bi = 0;
        Safe([&] { be = rd<uint32_t>(b + 0x54); bi = rd<uint32_t>(b + 0x58); });
        const char* why = drop                                    ? "NPC gone"
                        : !present                                ? "NPC body gone"
                        : b == mine                               ? "it's my body now"
                        : be != in.last.ent || bi != in.last.inst ? "NPC handle changed"
                                                                  : nullptr;
        if (why) Release(s, why, present);
      }
      if (drop && in.used && (in.forget || !active || now - s.lastRecv > kStaleMs * 4)) {
        Excl l;
        s.used = false, s.count = 0;
      }
      continue;
    }
    const bool localAppearanceSlot = size_t(i) == s_localAppearance.slot;
    const bool paired = s.attacking && (in.body == s_capture.attacker || in.body == s_capture.victim);
    if (!localAppearanceSlot && (drop || (!paired && (in.nobody || in.clearPassage)) || in.avatar != AV_HUMAN))
      ReleaseMpHuman(size_t(i), in.clearPassage);
    if (in.body) {
      const addr b = in.body;
      const bool present = b == npc || b == player || std::find(act.begin(), act.end(), b) != act.end();
      const bool alive = present && (paired || b == npc || DeathState(b) == 0);
      const bool named = !s.ghost && in.avatar == AV_HUMAN && MpNamedCampaignSkin(in.last.campaignSkin);
      const bool wrongSkin = named && (s.kind != BK_MP_HUMAN ||
          s.sk.relaxHands != (in.last.campaignSkin == MP_SKIN_SAMUELS));
      const char* why = drop                                              ? "player gone"
                        : !paired && in.clearPassage                      ? "scripted or narrow passage"
                        : !paired && in.nobody                            ? "no body over there"
                        : b == mine                                       ? "it's my body now"
                        : !alive                                          ? "body gone or dead"
                        : wrongSkin                                       ? "campaign skin changed"
                        : i == kHostAlienSlot && b != npc                  ? "the level's Alien changed"
                        : !fits(in.avatar, s.kind)                        ? "avatar changed"
                        : in.avatar == AV_HUMAN && s.kind != BK_SAME && s.kind != BK_MP_HUMAN && s.pref != s_humanBody ? "body choice changed"
                                                                          : nullptr;
      // изображает не он сам, а тот же персонаж в третьем лице появился (скрипт уровня) — пересесть в него
      if (!why && in.avatar == AV_HUMAN && s.kind != BK_SAME && s.kind != BK_MP_HUMAN && in.last.ident[0] && now - s.sameCheckAt > 5000) {
        s.sameCheckAt = now;
        std::vector<addr> taken;
        for (int j = 0; j < kSlots; j++)
          if (s_slot[j].body) taken.push_back(s_slot[j].body);
        if (FindSame(in.last, mine, taken)) why = "the same character in third person is here", s.pickTryAt = 0;
      }
      if (why) {
        if (s.kind == BK_MP_HUMAN) ReleaseMpHuman(size_t(i));
        Release(s, why, present);
      }
    }
    if (drop) {
      if (in.used && (in.forget || (s.ghost && !s_ghost) || !active || now - s.lastRecv > kStaleMs * 4)) {
        Excl l;
        s.used = false, s.count = 0;
      }
    }
  }
  // новые тела: Чужой и андроиды — раньше людей (андроида, за которого играет другой, не отдаём под человека)
  std::vector<addr> taken;
  if (mine) taken.push_back(mine);
  if (const addr localAppearance = s_localAppearance.animatedBody.load()) taken.push_back(localAppearance);
  for (int i = 0; i < kSlots; i++)
    if (s_slot[i].body) taken.push_back(s_slot[i].body);
  for (int pass = 0; pass < 3 && active; pass++)
    for (int i = 0; i < kNpcBase; i++) {  // player-слоты; NPC привязываются отдельным проходом ниже
      Slot& s = s_slot[i];
      const Info& in = info[i];
      if (!in.used || in.forget || in.stale || in.nobody || in.clearPassage || s.body) continue;
      const bool creature = in.avatar == AV_ANDROID || in.avatar == AV_FACEHUGGER;
      if ((pass == 0) != (in.avatar == AV_ALIEN) || (pass == 1) != creature) continue;
      if (now - s.pickTryAt < 1000) continue;
      s.pickTryAt = now;
      int kind = BK_NONE;
      const bool named = !s.ghost && in.avatar == AV_HUMAN && MpNamedCampaignSkin(in.last.campaignSkin);
      bool ownCharacter = (dedicatedHumans || named) && !s.ghost && in.avatar == AV_HUMAN;
#ifdef ALIENMOD_DEV_TOOLS
      if (localPeer && IsLocalPeer(s.who)) ownCharacter = ownCharacter || _stricmp(localPeerLevel, "ENG_TowPlatform") != 0;
#endif
      bool hasDedicated = false;
      addr b = ownCharacter ? SpawnOrFindMpHuman(size_t(i), in.last.campaignSkin == MP_SKIN_SAMUELS,
                                                  &hasDedicated, named) : 0;
      if (!hasDedicated) b = PickBody(in.avatar, in.last, mine, taken, kind);
      ownCharacter = hasDedicated;
      if (ownCharacter) kind = BK_MP_HUMAN;
      if (!b) continue;
      static Skel sk;
      if (!ReadSkel(b, sk)) continue;
      if (kind == BK_MP_HUMAN) ReadAvatarKind(b, sk);
      taken.push_back(b);
      if (kind == BK_ALIEN && (aiMode != 0 || i == kHostAlienSlot)) {
        s.aiTaken = true;
        s.aiWas = aiMode == 0 ? 2 : aiMode;
        if (aiMode != 0) ActSetAi(0, true);
      }
      if (kind == BK_PLAYER) s_ownsPlayer = true;
      {
        Excl l;
        s.pref = s_humanBody;
        s.same = kind == BK_SAME;
        s.attacking = false;
        s.body = b, s.kind = kind, s.sk = sk, s.worldLogged = false, s.moves = 0, s.ventTryAt = 0, s.reportAt = 0;
        s_poseOk[i].store(false, std::memory_order_relaxed);
        s_animKey[i] = b + 0x3f0;
      }
      if (i == kHostAlienSlot) MpNote("AI Alien sync: client bound actor %08X (%d bones)", unsigned(b), sk.n);
      MpNote("puppet of %llu (%s %s): body %s %08X (%s), skeleton %d bones, %d by name, hips %d (%.2f m)", static_cast<unsigned long long>(s.who),
             MpAvatarName(in.avatar), in.last.ident[0] ? in.last.ident : "", CharName(b).c_str(), unsigned(b), KindName(kind), sk.n, sk.found,
             sk.hips, double(sk.restHips));
    }
  // NPC: привязка локального тела по {ent,inst}; тела игроков уже в taken (игрок важнее)
  if (active)
    for (int i = kNpcBase; i < kSlots; i++) {
      Slot& s = s_slot[i];
      const Info& in = info[i];
      if (!in.used || in.forget || in.stale || in.nobody || s.body) continue;
      if (now - s.pickTryAt < 1000) continue;
      s.pickTryAt = now;
      addr b = 0;
      for (addr e : act) {
        if (!e || e == mine || std::find(taken.begin(), taken.end(), e) != taken.end()) continue;
        uint32_t a = 0, c = 0;
        if (!Safe([&] { a = rd<uint32_t>(e + 0x54); c = rd<uint32_t>(e + 0x58); })) continue;
        if (a == in.last.ent && c == in.last.inst) { b = e; break; }
      }
      if (!b) {
        if (now - s.reportAt >= 10000) {
          s.reportAt = now;
          MpNote("NPC sync: no local body for ent %08X inst %08X (spawn divergence? retry)", in.last.ent, in.last.inst);
        }
        continue;
      }
      static Skel sk;
      if (!ReadSkel(b, sk)) continue;
      const int kind = in.avatar == AV_FACEHUGGER ? BK_HUGGER : in.avatar == AV_ANDROID ? BK_ANDROID : BK_NPC;
      taken.push_back(b);
      {
        Excl l;
        s.attacking = false;
        s.body = b, s.kind = kind, s.sk = sk, s.worldLogged = false, s.moves = 0, s.ventTryAt = 0, s.reportAt = 0;
        s_poseOk[i].store(false, std::memory_order_relaxed);
        s_animKey[i] = b + 0x3f0;
      }
      MpNote("NPC sync: bound %08X (%s, ent %08X inst %08X), skeleton %d bones, %d by name",
             unsigned(b), KindName(kind), in.last.ent, in.last.inst, sk.n, sk.found);
    }
  UpdateAlienCapture(now, act);
  ApplyAlienEvents(now);
  // перенос физического тела
#ifdef ALIENMOD_DEV_TOOLS
  const bool nativeDrive = localPeer && s_localPeer.nativeDrive && NativePeerMovementAvailable();
  if (nativeDrive && s_localPeer.calibrating) {
    V3 observer{}, direction{};
    const bool visible = ViewDir(observer, direction);
    const float dt = s_localPeer.calibrationTick ? std::min(float(now - s_localPeer.calibrationTick) / 1000.f, 0.075f) : 0.f;
    s_localPeer.calibrationTick = now;
    const int vertical = int(Down(VK_UP)) - int(Down(VK_DOWN));
    Excl lock;
    s_calibrationEyes.hasObserver = visible;
    s_calibrationEyes.observer = observer;
    const float step = float(vertical) * dt * (30.f * kPi / 180.f);
    s_calibrationEyes.pitch = std::clamp(s_calibrationEyes.pitch + step, -kCalibrationPitchLimit, kCalibrationPitchLimit);
  }
  const bool driveEnabled = nativeDrive && !s_localPeer.calibrating;
  const int forward = driveEnabled ? int(Down(VK_UP)) - int(Down(VK_DOWN)) : 0;
  s_facePreviewActive = driveEnabled && s_localPeer.mixedAppearances;
  const bool lateralMovement = driveEnabled && (!s_facePreviewActive || Down(VK_SHIFT));
  const int side = lateralMovement ? int(Down(VK_RIGHT)) - int(Down(VK_LEFT)) : 0;
  const bool left = driveEnabled && Down(VK_LEFT);
  const bool right = driveEnabled && Down(VK_RIGHT);
  const int previewStep = int(right && !s_facePreviewRight) - int(left && !s_facePreviewLeft);
  s_facePreviewLeft = left;
  s_facePreviewRight = right;
  if (s_facePreviewActive && !lateralMovement && previewStep) PupCycleFacePreview(previewStep);
  const bool checking = driveEnabled && now < s_localPeer.checkUntil;
  if (driveEnabled) {
    const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    if (ctrl && !s_localPeer.ctrlWasDown && Down(VK_CONTROL)) PupToggleLocalPeerCrouch();
    s_localPeer.ctrlWasDown = ctrl;
  }
  const bool crouch = driveEnabled && (checking ? s_localPeer.checkSpeed <= 0 : s_localPeer.crouchLatched);
  int speed = -1;
  if (checking) speed = s_localPeer.checkSpeed;
  else if (forward || side) speed = crouch ? 0 : Down(VK_SHIFT) ? 3 : 1;
  const float relativeYaw = checking ? 0.f : std::atan2(float(side), float(forward));
  const float driveYaw = WrapPi(s_localPeer.controlYaw + relativeYaw);
  for (size_t j = 0; j < s_localPeer.drive.size(); ++j) {
    auto& movement = s_localPeer.drive[j];
    Slot& slot = s_slot[j];
    const bool localBody = nativeDrive && slot.who == kLocalPeerId + j && slot.kind == BK_MP_HUMAN && slot.body;
    const addr calibration = localBody && s_localPeer.calibrating ? slot.body + 0x3f0 : 0;
    if (s_calibrationAnim[j].exchange(calibration) != calibration) s_calibrationReported[j] = false;
    if (localBody) {
      if (movement.actor != slot.body) {
        const auto& spawn = info[j].last;
        // Native locomotion takes over after the newly created body leaves its factory position.
        if (!TpMove(slot.body, spawn.pos[0], spawn.pos[1], spawn.pos[2])) continue;
        Safe([&] { wf(slot.body + 0x174, spawn.yaw); });
        Log("mp local peer: placed slot=%u at %.2f %.2f %.2f in front of camera",
            unsigned(j), spawn.pos[0], spawn.pos[1], spawn.pos[2]);
      }
      StopRemoteDrive(j, true);
      movement.Tick(slot.body, speed, crouch, driveYaw);
      if (calibration) {
        s_animKey[j] = 0;
        s_ventPoseFrame[j] = 0;
        s_gazeApplied[j] = false;
      } else {
        float facing = driveYaw;
        Safe([&] { facing = rf(slot.body + 0x174); });
        SetNativeAvatarVisual(j, slot.body, movement.crouched, speed, previewGaze, facing);
      }
    } else if (movement.actor) {
      movement.Stop();
      {
        Excl lock;
        s_ventPoseFrame[j] = 0;
        slot.nativeVisual = false;
        slot.gaze = {};
      }
      if (slot.body == movement.actor) {
        if (movement.crouched && va::CrouchExit)
          Safe([&] { Fn<CharacterPostureFn>(va::CrouchExit)(movement.actor); });
        s_animKey[j] = slot.body + 0x3f0;
      }
      movement = {};
    }
  }
#endif
  V3 me{};
  const bool haveMe = mine && Safe([&] { me = rv3(mine + 0x70); });
  for (int i = 0; i < kSlots; i++) {
    Slot& s = s_slot[i];
    if (!s.body || s.attacking) continue;
    Moment m;
    bool ok, crouched = false, fresh = false;
    PuppetGaze gaze{};
    V3 velocity{};
    float latestPace = 0.f;
    {
      Shared l;
      ok = Interp(s, now, m);
      if (ok) {
        crouched = m.b->crouched;
        fresh = now - s.lastRecv < 350;
        gaze = {fresh && m.b->gazeActive, m.b->gazeYaw, m.b->gazePitch};
        if (s.count >= 2 && fresh) {
          const Frame& latest = s.fr[s.head];
          for (int back = 1; back < s.count; ++back) {
            const Frame& previous = s.fr[(s.head - back + kFr) % kFr];
            const int32_t elapsed = int32_t(latest.ts - previous.ts);
            if (elapsed <= 0) continue;
            if (elapsed > (back == 1 ? 250 : 120)) break;
            const float dx = latest.pos[0] - previous.pos[0];
            const float dz = latest.pos[2] - previous.pos[2];
            const float distance = std::hypot(dx, dz);
            if (distance >= 0.012f * float(elapsed)) break;
            if (back == 1) latestPace = distance * 1000.f / float(elapsed);
            velocity = {dx * 1000.f / float(elapsed), 0.f, dz * 1000.f / float(elapsed)};
          }
        }
      }
    }
    if (!ok) continue;
    const addr b = s.body;
#ifdef ALIENMOD_DEV_TOOLS
    if (nativeDrive && size_t(i) < s_localPeer.drive.size() && s_localPeer.drive[i].actor == b) {
      const auto j = size_t(i);
      if (now - s_localPeer.reportAt[j] >= 1000) {
        s_localPeer.reportAt[j] = now;
        Safe([&] {
          const V3 at = rv3(b + 0x70);
          const addr action = rp(b + 0x36c);
          const addr pose = rp(b + 0x3f0 + 0x24c);
          const addr transforms = pose ? rp(pose + 0x10) : 0;
          const addr secondary = rp(b + va::SecActOff + 2 * 8);
          const float hipsY = transforms && s.sk.hips >= 0 ? rf(transforms + addr(s.sk.hips) * 0x30 + 4) : 0.f;
          Log("mp native drive: slot=%d actor=%08X pos=%.2f %.2f %.2f action=%d crouch=%d input=%d context=%u hips_y=%.2f gaze=%d secondary=%u look_valid=%u applied=%u head=%d neck=%d hold=%.2f face=%.2f/%.2f/%.2f/%.2f/%.2f",
              i, unsigned(b), at.x, at.y, at.z, action ? int(rd<uint8_t>(action + 0x1a)) : -1,
              int(rd<uint8_t>(b + 0x2af)), speed, unsigned(rd<uint8_t>(b + 0x3e3a)), double(hipsY), int(s_gazeApplied[i].load()),
              secondary ? unsigned(rd<uint16_t>(secondary + 0x1e)) : 0u, unsigned(rd<uint8_t>(b + va::CharLookValid)),
              unsigned(s_applied[i].load()), s.sk.named[kHeadBone], s.sk.named[kFirstNeckBone],
              s.face.holdWeight, s.face.expressions[0], s.face.expressions[1], s.face.expressions[2],
              s.face.expressions[3], s.face.expressions[4]);
        });
      }
      continue;
    }
#endif
    if (size_t(i) < s_remoteDrive.size()) {
      bool networkDrive = s_active;
#ifdef ALIENMOD_DEV_TOOLS
      networkDrive = networkDrive || (localPeer && s_localPeer.wireDrive && IsLocalPeer(s.who));
#endif
      if (s.kind == BK_MP_HUMAN && networkDrive && !s.ghost && !(m.flags & (F_HIDDEN | F_DEAD)) &&
          NativePeerMovementAvailable()) {
        DriveRemoteHuman(size_t(i), b, now, {m.pos[0], m.pos[1], m.pos[2]}, velocity, latestPace, m.yaw, crouched, fresh, gaze);
#ifdef ALIENMOD_DEV_TOOLS
        if (s_localPeer.wireDrive && IsLocalPeer(s.who) && now - s_localPeer.reportAt[i] >= 1000) {
          s_localPeer.reportAt[i] = now;
          Safe([&] {
            const V3 at = rv3(b + 0x70);
            const addr action = rp(b + 0x36c);
            Log("mp wire drive: slot=%d pos=%.2f %.2f %.2f action=%d crouch=%d speed=%d",
                i, at.x, at.y, at.z, action ? int(rd<uint8_t>(action + 0x1a)) : -1,
                int(rd<uint8_t>(b + 0x2af)), s_remoteDrive[i].lastSpeed);
          });
        }
#endif
        continue;
      }
      StopRemoteDrive(size_t(i), true);
    }
    if (i == kHostAlienSlot && (m.flags & F_HIDDEN)) continue;
    // Чужой-кукла за кулисами, а тот уже в мире — вывести его (ближайшая вентиляция); пока выходит — не переносим
    if (s.kind == BK_ALIEN && alienBackstage) {
      if (!(m.flags & F_HIDDEN) && now - s.ventTryAt > 6000) {
        s.ventTryAt = now;
        TpMove(b, m.pos[0], m.pos[1], m.pos[2]);
        ActVentExitHere();
        MpNote("puppet: the alien is backstage, the player's isn't — coming out through the nearest vent");
      }
      continue;
    }
    TpMove(b, m.pos[0], m.pos[1], m.pos[2]);
    Safe([&] {
      wf(b + 0x174, m.yaw);
      if (s.kind == BK_MP_HUMAN) wr<uint8_t>(b + va::CharLookValid, 0);
    });
#ifdef ALIENMOD_DEV_TOOLS
    if (localPeer && IsLocalPeer(s.who) && now - s_localPeer.reportAt[s.who - kLocalPeerId] >= 1000) {
      s_localPeer.reportAt[s.who - kLocalPeerId] = now;
      Safe([&] {
        const V3 at = rv3(b + 0x70);
        Log("mp local peer: slot=%d actor=%08X elapsed=%llu pos=%.2f %.2f %.2f yaw=%.2f model_yaw=%.2f bones=%d",
            i, unsigned(b), static_cast<unsigned long long>(now - s_localPeer.joinedAt), at.x, at.y, at.z,
            rf(b + 0x174), std::atan2(rf(b + 0x420), rf(b + 0x428)), int(s_poseOk[i].load()));
      });
    }
#endif
    if (haveMe) s.dist = std::sqrt((me.x - m.pos[0]) * (me.x - m.pos[0]) + (me.y - m.pos[1]) * (me.y - m.pos[1]) + (me.z - m.pos[2]) * (me.z - m.pos[2]));
    if (!s.worldLogged && ++s.moves >= 30) {  // проверка раскладки мира модели: перенос (+0x40) — у ног персонажа
      s.worldLogged = true;
      Safe([&] {
        const addr a = b + 0x3f0 + 0x10;
        const V3 p = rv3(b + 0x70);
        const float d = std::hypot(rf(a + 0x30) - p.x, rf(a + 0x38) - p.z);
        const float myaw = std::atan2(rf(a + 0x20), rf(a + 0x28));  // ось Z модели в мире
        MpNote("puppet: world of %s: translation %.2f m from +0x70, model Z yaw %.2f vs +0x174 %.2f", CharName(b).c_str(), double(d),
            double(myaw), double(rf(b + 0x174)));
      });
    }
    // раз в 10 с: сколько поз подменено (0 — игра не обновляла его модель или подмена не сработала) и где его тело на самом
    // деле (мир модели) относительно того, куда мы его переносим (далеко — тело держит скрипт уровня, переносом не сдвинуть)
    if (now - s.reportAt >= 10000) {
      const uint32_t ap = s_applied[i].load();
      if (s.reportAt) {
        float off = -1;
        Safe([&] {
          const addr a = b + 0x3f0 + 0x10;
          off = std::hypot(rf(a + 0x30) - m.pos[0], rf(a + 0x38) - m.pos[2]);
        });
        if (i == kHostAlienSlot)
          MpNote("AI Alien sync: client %.2f %.2f %.2f, %u poses in 10 s (%s), body offset %.2f m",
                 double(m.pos[0]), double(m.pos[1]), double(m.pos[2]), ap - s.appliedWas,
                 s_poseOk[i].load() ? "bones applied" : "no bones", double(off));
        else if (i >= kNpcBase) {
          const bool mismatch = m.b && (m.b->flags & F_INDEX) && m.b->skelHash != s.sk.hash;
          MpNote("NPC sync: %s %08X — %u poses in 10 s (%s), body offset %.2f m, %.1f m from me%s",
                 CharName(b).c_str(), unsigned(b), ap - s.appliedWas,
                 s_poseOk[i].load() ? "bones applied" : "no bones", double(off), double(s.dist),
                 mismatch ? ", SKELETON MISMATCH (position only)" : "");
        }
        else MpNote("puppet of %llu: %s %08X — %u poses in 10 s (%s), real body %.1f m from the player, %.1f m from me%s",
               static_cast<unsigned long long>(s.who), CharName(b).c_str(), unsigned(b), ap - s.appliedWas,
               s_poseOk[i].load() ? "bones applied" : "no bones", double(off), double(s.dist), (m.flags & F_HIDDEN) ? ", hidden" : "");
      }
      s.reportAt = now, s.appliedWas = ap;
    }
  }
  UpdateAlienHunt(now);
}

}  // namespace

#ifdef ALIENMOD_DEV_TOOLS
void SetMpHumanProbeReferencePose(addr actor) {
  const addr anim = actor ? actor + 0x3f0 : 0;
  if (s_probeRestAnim.exchange(anim) != anim) s_probeRestReported.store(false);
}
void PupSetLocalAppearancePreview(int model) {
  s_localAppearance.previewSkin = model == 1 ? MP_SKIN_TAYLOR : model == 2 ? MP_SKIN_SAMUELS : MP_SKIN_AMANDA;
  Log("mp self body: %s", model == 1 ? "Taylor requested" : model == 2 ? "Samuels requested" : "off");
}
#endif

bool PupLocalAppearanceHidesAmanda(addr actor) {
  return actor && s_localAppearance.hiddenPlayer.load() == actor;
}

addr PupLocalAppearanceShadowBody() {
  return s_localAppearance.animatedBody.load();
}

bool PupLocalAppearancePalette(Invocation& inv) {
  auto& preview = s_localAppearance;
  if (!inv.args || !inv.args[0] || inv.args[0] != preview.paletteKey.load()) return false;
  // x86 game workers can receive an under-aligned TLS block. Skinning requires 16-byte alignment.
  constexpr size_t alignment = alignof(LocalAppearancePalette);
  static thread_local unsigned char storage[sizeof(LocalAppearancePalette) + alignment - 1];
  static thread_local auto* buffer = new (reinterpret_cast<void*>(
      (reinterpret_cast<uintptr_t>(storage) + alignment - 1) & ~(alignment - 1))) LocalAppearancePalette;
  auto* palette = buffer->data();
  LocalAppearanceFrame frame;
  {
    Shared lock;
    frame = preview.frame;
  }
  if (!frame.rigs || frame.palette != inv.args[0] || frame.palette != preview.paletteKey.load()) return false;
  const auto& sourceRig = frame.rigs->source.skeleton;
  const auto& bodyRig = frame.rigs->body;
  const int count = bodyRig.skeleton.n;
  if (inv.args[1] != unsigned(count)) return false;
  // Sample the final animation and both world matrices together during draw.
  // The item uses that live animation and can move after the simulation tick.
  LocalAppearancePalette live;
  float sourceWorld[16], bodyWorld[16];
  bool sampled = false;
  if (!Safe([&] {
    const addr pose = rp(frame.sourceAnim + 0x24c);
    if (!pose || rp(pose) != sourceRig.skel || rd<int>(pose + 0x14) != sourceRig.n) return;
    const addr bones = rp(pose + 0x10);
    if (!bones) return;
    std::memcpy(live.data(), reinterpret_cast<const void*>(bones), size_t(sourceRig.n) * sizeof(live[0]));
    std::memcpy(sourceWorld, reinterpret_cast<const void*>(frame.sourceAnim + 0x10), sizeof sourceWorld);
    std::memcpy(bodyWorld, reinterpret_cast<const void*>(frame.bodyAnim + 0x10), sizeof bodyWorld);
    sampled = true;
  }) || !sampled) return false;
  for (int i = 0; i < 16; ++i)
    if (!std::isfinite(sourceWorld[i]) || !std::isfinite(bodyWorld[i])) return false;
  const ReplayPose::Transform source{{sourceWorld[12], sourceWorld[13], sourceWorld[14]}, QFromRowMatrix(sourceWorld)};
  const ReplayPose::Transform body{{bodyWorld[12], bodyWorld[13], bodyWorld[14]}, QFromRowMatrix(bodyWorld)};
  RetargetLocalAppearance(frame, live, palette);
  ReplayPose::Rebase(palette, palette, palette, count, 0.f, source, body, false);
  V3 camera{}, direction{};
  if (frame.samuels && ViewDir(camera, direction)) {
    const auto& named = bodyRig.skeleton.named;
    const int clearanceAnchors[]{named[6], named[7], named[4], named[5], named[18], named[25]};
    float lower = 0.f;
    for (size_t i = 0; i < std::size(clearanceAnchors); ++i) {
      const bool collar = i < 2;
      const int bone = clearanceAnchors[i];
      if (bone < 0 || bone >= count) continue;
      float world[3];
      QRot(body.rotation, palette[bone].translation, world);
      const float horizontal = std::hypot(world[0] + body.position[0] - camera.x,
                                          world[2] + body.position[2] - camera.z);
      const float height = world[1] + body.position[1] - camera.y;
      const float proximity = 1.f - EaseFace((horizontal - (collar ? 0.15f : 0.25f)) / (collar ? 0.22f : 0.28f));
      const float strength = collar ? 1.f : EaseFace(frame.crouch);
      lower = std::max(lower, strength * proximity * std::clamp(height + (collar ? 0.23f : 0.30f), 0.f, 0.24f));
    }
    if (lower > 0.f) {
      const float down[]{0.f, -lower, 0.f};
      float shift[3];
      QRot(QConj(body.rotation), down, shift);
      for (int i = 0; i < count; ++i)
        for (int axis = 0; axis < 3; ++axis)
          palette[i].translation[axis] += shift[axis] * bodyRig.upperBodyClearance[i];
      if (!preview.clearanceReported.exchange(true))
        Log("mp self body: Samuels collar camera clearance active (%.2f m)", double(lower));
    }
  }
  inv.args[0] = addr(reinterpret_cast<uintptr_t>(palette));
  preview.paletteAt = NowMs();
  return true;
}

#ifdef ALIENMOD_DEV_TOOLS
void PupRequestLocalPeer(int count, bool samplePose, bool mirrorLook, bool mixedAppearances, bool ripleyPose, bool nativeDrive, bool wireDrive) {
  if (nativeDrive != s_localPeer.nativeDrive) {
    s_localPeer.crouchLatched = false;
    s_localPeer.ctrlWasDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
  }
  s_localPeer.nativeDrive = nativeDrive;
  s_localPeer.wireDrive = wireDrive;
  if (s_localPeer.ripleyPose != ripleyPose) {
    s_localPeer.ripleyPose = ripleyPose;
    s_localPeer.ripleyAction = s_localPeer.ripleyCrouched = -1;
    s_localPeer.nativeMotion = -1;
    s_localPeer.previewVelocity = {};
    s_localPeer.haveRipleyPosition = false;
  }
  if (s_localPeer.mixedAppearances != mixedAppearances) {
    for (int i = 0; i < s_localPeer.joined; ++i) PupForget(kLocalPeerId + i);
    s_localPeer.joined = 0;
    s_localPeer.joinedAt = 0;
  }
  s_localPeer.requested = std::clamp(count, 0, kMpMaxClients);
  s_localPeer.samplePose = samplePose;
  s_localPeer.mirrorLook = mirrorLook;
  s_localPeer.mixedAppearances = mixedAppearances;
}
void PupToggleLocalPeerCrouch() {
  if (!s_localPeer.nativeDrive) return;
  s_localPeer.crouchLatched = !s_localPeer.crouchLatched;
  Log("mp local peer: crouch toggled %s", s_localPeer.crouchLatched ? "on" : "off");
}
void PupCycleFacePreview(int step) {
  const auto* taylor = AvatarFaceAssets(0);
  const auto* samuels = AvatarFaceAssets(1);
  const int count = int(std::size(kFacePreviewEn));
  size_t next = s_facePreview.load();
  do {
    next = size_t((int(next) + count + step) % count);
  } while (next >= size_t(PhotoAnimationLibrary::FacePreview::Normal) &&
           (!taylor || !samuels || !taylor->previewReady[next] || !samuels->previewReady[next]));
  s_facePreview = next;
  s_facePreviewAt = NowMs();
  Log("mp avatar face preview: %s", kFacePreviewEn[next]);
}
std::string PupFacePreviewToast() {
  const auto changedAt = s_facePreviewAt.load();
  if (!s_localPeerActive || !changedAt || NowMs() - changedAt >= 1700) return {};
  const auto selected = s_facePreview.load();
  return std::string(TR("Выражение: ", "Expression: ")) + (g_lang ? kFacePreviewEn[selected] : kFacePreviewRu[selected]);
}
void PupCheckNativePeerMovement(int speed) {
  const bool ready = s_localPeer.wireDrive ? s_remoteDrive[0].actor && s_remoteDrive[1].actor
      : s_localPeer.nativeDrive && s_localPeer.drive[0].actor && s_localPeer.drive[1].actor;
  if (!ready) return;
  s_localPeer.checkSpeed = speed;
  s_localPeer.checkUntil = NowMs() + (speed < 0 ? 1800 : 1200);
  s_localPeer.reportAt.fill(0);
}
void PupCheckNativePeerGaze() {
  if (!s_localPeer.nativeDrive && !s_localPeer.wireDrive) return;
  s_viewActivity.lastInput = NowMs();
  s_localPeer.reportAt.fill(0);
}
void PupCalibrateLocalPeers(bool enabled) {
  if (s_localPeer.calibrating == enabled) return;
  s_localPeer.calibrating = enabled;
  s_localPeer.checkUntil = 0;
  s_localPeer.calibrationTick = 0;
  s_localPeer.ctrlWasDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
  if (enabled) {
    Excl lock;
    s_calibrationEyes = {};
  }
  Log("mp avatar calibration: %s", enabled ? "on" : "off");
}
void PupMarkEyeCalibration(const std::string& direction) {
  if (!s_localPeer.calibrating) return;
  for (size_t i = 0; i < s_calibrationReported.size(); ++i)
    if (s_calibrationReported[i])
      Log("mp avatar calibration: %s %s yaw=%+.2f pitch=%+.2f deg", i == 0 ? "TAYLOR" : "SAMUELS",
          direction.c_str(), double(s_calibrationYaw[i].load()) / 100.0, double(s_calibrationPitch[i].load()) / 100.0);
}
void PupSetEyeCalibrationPitch(float degrees) {
  if (!s_localPeer.calibrating || !std::isfinite(degrees)) return;
  Excl lock;
  s_calibrationEyes.pitch = std::clamp(degrees * (kPi / 180.f), -kCalibrationPitchLimit, kCalibrationPitchLimit);
}
void PupCheckNativePeerFace() {
  if (!s_localPeer.nativeDrive) return;
  const addr local = s_myChar.load();
  if (!local) return;
  const ms_t now = NowMs();
  for (auto& eyes : s_avatarEyes) if (eyes.body) Safe([&] {
    const V3 position = rv3(eyes.body + 0x70);
    const V3 player = rv3(local + 0x70);
    const float yaw = std::atan2(player.x - position.x, player.z - position.z);
    eyes.scanAt = eyes.nextFocus = 0;
    eyes.previous.back() = {1, {player.x + 0.25f * std::sin(yaw), player.y,
                               player.z + 0.25f * std::cos(yaw)}, 1.58f};
    eyes.blinkAt = now + 420;
  });
}
void PupCheckNativePeerThreat() {
  if (!s_localPeer.nativeDrive) return;
  const ms_t now = NowMs();
  for (auto& eyes : s_avatarEyes) {
    if (!eyes.body) continue;
    eyes.scanAt = 0;
    eyes.lastVisibleAt = 0;
    eyes.testThreatUntil = now + 1900;
  }
}
bool PupLocalPeerTestActive() { return s_localPeerActive.load(); }
#endif

// ---------------- API ----------------
const char* PupHumanBodyName(int i) {
  switch (i) {
    case PB_AUTO: return TR("авто: андроид, NPC, своя Аманда", "auto: android, NPC, own Amanda");
    case PB_ANDROID: return TR("андроид", "an android");
    case PB_NPC: return TR("NPC-человек уровня", "a human NPC of the level");
    case PB_AMANDA_FP: return TR("своя Аманда (без головы)", "own Amanda (no head)");
    default: return "?";
  }
}
uint16_t PupLevelHash(const std::string& lvl) {
  uint32_t h = 2166136261u;
  for (char c : lvl) h = (h ^ uint8_t(c >= 'A' && c <= 'Z' ? c + 32 : c)) * 16777619u;
  return uint16_t(h ^ (h >> 16));
}
void PupSetActive(bool on, int avatar) {
  s_active = on;
  s_myAvatar = avatar;
}
void PupSetHumanBody(int m) { s_humanBody = std::clamp(m, 0, PB_COUNT - 1); }
void PupPreferSamuels(bool enabled) { s_preferSamuels = enabled; }
int PupHumanBody() { return s_humanBody; }
void PupGhost(bool on) {
  s_ghost = on;
  Log("puppet: mirror %s", on ? "on" : "off");
}
bool PupGhostOn() { return s_ghost; }
bool PupOwnsPlayer() { return s_ownsPlayer; }
bool PupIsBody(addr ch) {
  if (!ch) return false;
  if (s_localAppearance.animatedBody.load() == ch) return true;
  const addr a = ch + 0x3f0;
  for (int i = 0; i < kSlots; i++)
    if (s_animKey[i].load(std::memory_order_relaxed) == a) return true;
  return false;
}
uint64_t PupAlienOwner(addr ch) {
  Excl l;
  for (int i = 0; i < kSlots; ++i)
    if (i != kHostAlienSlot && s_slot[i].body == ch && s_slot[i].kind == BK_ALIEN && !s_slot[i].ghost) return s_slot[i].who;
  return 0;
}
void PupRemoteAttack(uint64_t who, uint64_t victim, bool localVictim) {
  Excl lock;
  if (s_alienEvents.size() < 24) s_alienEvents.push_back({who, victim, NowMs() + 1800, -1, localVictim});
}
void PupRemoteAlienVoice(uint64_t who, int type) {
  Excl lock;
  if (s_alienEvents.size() < 24) s_alienEvents.push_back({who, 0, NowMs() + 900, type, false});
}
void PupRequestLocalCapture() { s_localCaptureRequested = NowMs(); }
bool PupCaptureInProgress() { return s_captureInProgress; }
void PupNativeCaptureStarted(addr attacker, addr victim) {
  if (!attacker || !victim || attacker != s_capture.attacker || victim != s_capture.victim || s_capture.confirmed) return;
  s_capture.confirmed = true;
  MpNote("capture: native pair began alien=%08X victim=%08X", unsigned(attacker), unsigned(victim));
  if (s_capture.victimPeer) MpSendAlienCapture(s_capture.victimPeer);
}
void PupSetMyIdentity(const char* id, bool weak) {
  Excl l;
  std::snprintf(s_identHint, sizeof s_identHint, "%s", id ? id : "");
  s_identWeak = weak;
}
void PupForget(uint64_t who) {
  Excl l;
  const int i = SlotOf(who, false);
  if (i >= 0) s_slot[i].forget = true;
}
void PupClear(const char* why) {
  Excl l;
  int n = 0;
  for (Slot& s : s_slot)
    if (s.used) s.forget = true, n++;
  if (n) Log("puppet: all %d forgotten (%s)", n, why);
}

void PupResetWorld() {
  s_capture = {};
  s_captureInProgress = false;
  s_localCaptureRequested = 0;
  s_huntEnabled = false;
  for (auto& actor : s_huntCandidates) actor = 0;
  const auto activeActors = ActiveChars();
  for (size_t i = 0; i < s_huntSightings.size(); ++i) {
    const addr actor = s_slot[i].body;
    CamSetHuntBodyOpacity(actor, 1.f, std::find(activeActors.begin(), activeActors.end(), actor) != activeActors.end());
  }
  for (size_t i = 0; i < s_remoteDrive.size(); ++i) StopRemoteDrive(i, false);
  s_avatarEyes = {};
  s_humanTransition = false;
  s_humanTransitionUntil = 0;
  s_humanHeight = {};
  s_passagePeers = {};
  ResetSearchHint();
  ResetLocalAppearance();
#ifdef ALIENMOD_DEV_TOOLS
  s_localAppearance.previewSkin = MP_SKIN_AMANDA;
  for (auto& anim : s_calibrationAnim) anim = 0;
  for (auto& reported : s_calibrationReported) reported = false;
  for (auto& movement : s_localPeer.drive) {
    movement.Stop();
    movement = {};
  }
  s_localPeer.checkUntil = 0;
  s_localPeer.crouchLatched = false;
#endif
  Excl l;
  int bodies = 0;
  s_huntSightings = {};
  s_alienEvents.clear();
  s_huntRoute = {};
  s_huntRoarPending = false;
  for (int i = 0; i < kSlots; ++i) {
    bodies += s_slot[i].body != 0;
    s_animKey[i] = 0;
    s_ventPoseFrame[i] = 0;
    s_poseOk[i] = false;
    s_slot[i].body = 0;
    s_slot[i].kind = BK_NONE;
    s_slot[i].nativeVisual = false;
    s_slot[i].gaze = {};
    s_slot[i].aiTaken = false;
    s_slot[i].attacking = false;
    s_slot[i].used = false;
    s_slot[i].count = 0;
  }
  s_mine.ch = 0;
  s_mine.sk.n = 0;
  s_mine.sk.skel = 0;
  s_mine.fp[0] = 0;
  s_viewActivity = {};
  s_viewGaze = {};
  s_hostAlien.ch = 0;
  s_hostAlien.sk.n = 0;
  s_hostAlien.sk.skel = 0;
  for (NpcMine& n : s_npcMine) n = NpcMine{};
  s_myChar = 0;
  s_ownsPlayer = false;
  s_meleeAllowUntil = 0;
#ifdef ALIENMOD_DEV_TOOLS
  s_localPeer.joined = 0;
  s_localPeer.joinedAt = 0;
  s_localPeerMap = nullptr;
  s_localPeerReadyAt = 0;
#endif
  if (bodies) Log("puppet: dropped %d bindings for level change", bodies);
}

static bool EncodeBody(const Mine& m, int avatar, uint64_t who, uint16_t level, std::vector<uint8_t>& out,
                       bool humanPitch, bool hidden, bool ghostMirror) {
#ifdef ALIENMOD_DEV_TOOLS
  static thread_local Q q[kMaxB];
  static thread_local uint8_t has[kMaxB];
#else
  static Q q[kMaxB];
  static uint8_t has[kMaxB];
#endif
  char ident[12]{};
  PuppetGaze gaze{};
  if (humanPitch) {
    Shared l;
    const bool hint = s_identHint[0] && (!s_identWeak || !s_mine.fp[0]);
    memcpy(ident, hint ? s_identHint : s_mine.fp, sizeof ident);
    gaze = s_viewGaze;
  }
  WState h{};
  if (humanPitch) memcpy(h.ident, ident, sizeof h.ident);
  h.ident[sizeof h.ident - 1] = 0;
  if (humanPitch) {
    h.gazeActive = gaze.active;
    h.gazeYaw = int16_t(std::lround(gaze.yaw * 10000.f));
    h.gazePitch = int16_t(std::lround(gaze.pitch * 10000.f));
  }
  h.who = who, h.ts = uint32_t(NowMs()), h.level = level, h.avatar = uint8_t(avatar);
  h.wq[3] = 32767;
  uint8_t flags = 0;
  int nb = 0;
  if (!m.ch) {
    flags |= F_NOBODY;
  } else {
    const addr ch = m.ch, anim = ch + 0x3f0;
    float a[16];
    bool dead = false;
    int health = -1;
    const bool ok = Safe([&] {
      const V3 p = rv3(ch + 0x70);
      h.pos[0] = p.x, h.pos[1] = p.y, h.pos[2] = p.z;
      h.yaw = rf(ch + 0x174);
      for (int k = 0; k < 16; k++) a[k] = rf(anim + 0x10 + addr(k) * 4);
      h.ent = rd<uint32_t>(ch + 0x54), h.inst = rd<uint32_t>(ch + 0x58);
      if (humanPitch) {
        h.crouched = rd<uint8_t>(ch + 0x2af) != 0;
        if (std::memchr(h.ident, 0, kMapFloorByte)) {
          const addr game = rp(VA(va::GameGlobals)), maps = game ? rp(game + 0x44) : 0;
          const addr transform = maps ? rp(maps + 0xbbc) : 0;
          int floor = -1;
          if (transform && SafeRead(transform + 0x44, floor) && floor >= 0 && floor < 6)
            h.ident[kMapFloorByte] = char(kMapFloorTag | floor);
        }
        int16_t hp = -1;
        if (SafeRead(ch + 0x33c, hp)) health = hp;
      }
      dead = rd<uint32_t>(ch + 0x2f90) >= 2;
    });
    if (!ok || !std::isfinite(h.pos[0])) {
      flags |= F_NOBODY;
    } else {
      if (humanPitch && health >= 0) {
        static thread_local AvatarHealthEdge healthEdge;
        static thread_local uint64_t previousWho = 0;
        static thread_local addr previousBody = 0;
        static thread_local uint16_t previousLevel = 0;
        static thread_local uint8_t damageSequence = 1;
        if (who != previousWho || ch != previousBody || level != previousLevel) {
          healthEdge = {};
          previousWho = who, previousBody = ch, previousLevel = level;
        }
        if (healthEdge.Observe(health) && ++damageSequence == 0) ++damageSequence;
        h.ident[sizeof h.ident - 1] = char(damageSequence);
      }
      Q wq = QFromRowMatrix(a);
      h.wt[0] = a[12], h.wt[1] = a[13], h.wt[2] = a[14];
      if (dead) flags |= F_DEAD;
      if (hidden) flags |= F_HIDDEN;
      const bool index = avatar != AV_HUMAN && MpPoseFitsDatagram(sizeof(WState), size_t(m.sk.n));
      if (m.sk.n) {
        const uint32_t s0 = g_palEditSeq.load();
        float hips[3] = { 0, 0, 0 };
        bool got = false;
        if (!(s0 & 1)) got = Safe([&] {
            const addr P7 = rp(anim + 0x24c);
            if (!P7 || rp(P7) != m.sk.skel || rd<int>(P7 + 0x14) != m.sk.n) return;
            const addr arr = rp(P7 + 0x10);
            if (!arr) return;
            auto rq = [&](int i) {
              const addr b = arr + addr(i) * 0x30 + 0x10;
              return Q{ rf(b), rf(b + 4), rf(b + 8), rf(b + 12) };
            };
            nb = index ? m.sk.n : kNamed;
            for (int i = 0; i < nb; i++) {
              const int src = index ? i : m.sk.named[i];
              has[i] = src >= 0;
              if (src >= 0) q[i] = QNorm(rq(src));
            }
            if (m.sk.hips >= 0) {
              const addr b = arr + addr(m.sk.hips) * 0x30;
              hips[0] = rf(b), hips[1] = rf(b + 4), hips[2] = rf(b + 8);
            }
          });
        if (got && g_palEditSeq.load() == s0 && nb > 0) {
          flags |= F_POSE | (index ? F_INDEX : 0);
          if (m.sk.hips >= 0 && std::isfinite(hips[1])) flags |= F_HIPS, h.hips[0] = Mm(hips[0]), h.hips[1] = Mm(hips[1]), h.hips[2] = Mm(hips[2]);
          h.restHips = uint16_t(std::clamp(std::lround(m.sk.restHips * 1000.f), 0L, 65535L));
          h.skelHash = m.sk.hash;
        } else {
          nb = 0;
        }
      }
      if (humanPitch && !dead && (flags & F_POSE)) {
        V3 origin{}, direction{};
        const float view = ViewDir(origin, direction)
            ? std::atan2(direction.y, std::hypot(direction.x, direction.z)) : 0.f;
        ApplyHumanPitch(view, h.yaw, wq, q, has);
        flags |= F_HEAD_DELTA;
      }
      h.wq[0] = int16_t(std::lround(wq.x * 32767)), h.wq[1] = int16_t(std::lround(wq.y * 32767));
      h.wq[2] = int16_t(std::lround(wq.z * 32767)), h.wq[3] = int16_t(std::lround(wq.w * 32767));
    }
  }
  h.flags = flags | (humanPitch && s_preferSamuels ? F_SAMUELS : 0);
  h.nb = uint16_t(nb);
  out.assign(reinterpret_cast<const uint8_t*>(&h), reinterpret_cast<const uint8_t*>(&h) + sizeof h);
  if (flags & F_POSE) {
    const size_t maskAt = out.size(), maskN = (size_t(nb) + 7) / 8, idxN = (size_t(nb) + 3) / 4;
    out.resize(out.size() + maskN + idxN, 0);
    for (int i = 0; i < nb; i++) {
      if (!has[i]) continue;
      uint8_t ix;
      int16_t c[3];
      EncQ(q[i], ix, c);
      out[maskAt + size_t(i >> 3)] |= uint8_t(1u << (i & 7));
      out[maskAt + maskN + size_t(i >> 2)] |= uint8_t(ix << ((i & 3) * 2));
      const uint8_t* cb = reinterpret_cast<const uint8_t*>(c);
      out.insert(out.end(), cb, cb + 6);
    }
  }
  if (ghostMirror && s_ghost && m.ch) OnState(out.data(), out.size(), who, level, true);
  return true;
}
bool PupEncodeLocal(int avatar, uint64_t me, uint16_t level, std::vector<uint8_t>& out) {
  Mine m;
  { Shared l; m = s_mine; }
  if (avatar == AV_HUMAN && s_humanTransition) m.ch = 0;
  return EncodeBody(m, avatar, me, level, out, avatar == AV_HUMAN, avatar == AV_ALIEN && alienBackstage, true);
}
#ifdef ALIENMOD_DEV_TOOLS
namespace {
static bool EncodeRipleyPreview(uint64_t who, uint16_t level, std::vector<uint8_t>& out) {
  Mine m;
  { Shared l; m = s_mine; }
  // Forward the evaluated first-person pose without the network upper-body filter.
  return EncodeBody(m, AV_HUMAN, who, level, out, false, false, false);
}
}
#endif
void PupCaptureHostAlien(bool enabled) { s_captureHostAlien = enabled; }
bool PupEncodeHostAlien(uint16_t level, std::vector<uint8_t>& out) {
  if (!s_captureHostAlien) return false;
  Mine m;
  { Shared l; m = s_hostAlien; }
  return EncodeBody(m, AV_ALIEN, kMpHostAlienId, level, out, false, alienBackstage, false);
}
void PupCaptureNpcs(bool enabled) { s_captureNpcs = enabled; }
bool PupEncodeNpcs(uint16_t level, std::vector<std::vector<uint8_t>>& batches) {  // сетевой поток
  if (!s_captureNpcs.load()) return false;
  NpcMine snap[kNpcSlots];
  {
    Shared l;
    for (int i = 0; i < kNpcSlots; i++) snap[i] = s_npcMine[i];
  }
  V3 pl[1 + kMpMaxClients];
  int npl = 0;
  {
    Shared l;
    if (s_mine.ch) Safe([&] { pl[npl++] = rv3(s_mine.ch + 0x70); });
    for (int i = 0; i < kMpMaxClients; i++) {
      const Slot& s = s_slot[i];
      if (s.used && s.count) { const auto& f = s.fr[s.head]; pl[npl++] = V3{ f.pos[0], f.pos[1], f.pos[2] }; }
    }
  }
  int idx[kNpcSlots], ni = 0;
  float dist[kNpcSlots];
  for (int i = 0; i < kNpcSlots; i++) {
    if (!snap[i].live || !snap[i].m.ch) continue;
    V3 p{};
    Safe([&] { p = rv3(snap[i].m.ch + 0x70); });
    float best = 1e30f;
    for (int k = 0; k < npl; k++) {
      const float dx = p.x - pl[k].x, dy = p.y - pl[k].y, dz = p.z - pl[k].z;
      const float d = dx * dx + dy * dy + dz * dz;
      if (d < best) best = d;
    }
    idx[ni] = i, dist[ni] = best, ni++;
  }
  for (int a = 1; a < ni; a++) {  // ближайшие к игрокам — с полной позой каждый тик
    const int ia = idx[a]; const float da = dist[a];
    int b = a - 1;
    for (; b >= 0 && dist[b] > da; b--) idx[b + 1] = idx[b], dist[b + 1] = dist[b];
    idx[b + 1] = ia, dist[b + 1] = da;
  }
  constexpr int kNpcFullPose = 6;
  constexpr size_t kBatchMax = kMpUnreliableLimit - kMpEnvelopeBytes - sizeof(MpWorldLink);
  std::vector<uint8_t> cur, frame;
  auto flush = [&] { if (!cur.empty()) { batches.push_back(std::move(cur)); cur.clear(); } };
  for (int a = 0; a < ni; a++) {
    const NpcMine& n = snap[idx[a]];
    frame.clear();
    EncodeBody(n.m, n.m.avatar, MpNpcId(n.ent, n.inst), level, frame, false, false, false);
    if (a >= kNpcFullPose && frame.size() > sizeof(WState)) {  // далёкие — только позиция/yaw/состояние
      WState* h = reinterpret_cast<WState*>(frame.data());
      h->flags &= uint8_t(~(F_POSE | F_INDEX | F_HIPS));
      h->nb = 0;
      frame.resize(sizeof(WState));
    }
    const size_t need = 2 + frame.size();
    if (need > kBatchMax) continue;
    if (cur.size() + need > kBatchMax) flush();
    const uint16_t len = uint16_t(frame.size());
    cur.insert(cur.end(), reinterpret_cast<const uint8_t*>(&len), reinterpret_cast<const uint8_t*>(&len) + 2);
    cur.insert(cur.end(), frame.begin(), frame.end());
  }
  flush();
  static ms_t s_logAt = 0;
  const ms_t now = NowMs();
  if (now - s_logAt >= 10000) {
    s_logAt = now;
    MpNote("NPC sync: host captured %d, sent %u batches (%d full pose)", ni, unsigned(batches.size()),
           ni < kNpcFullPose ? ni : kNpcFullPose);
  }
  return !batches.empty();
}
bool PupOnHostAlien(const uint8_t* body, size_t n, uint16_t level) {
  return OnState(body, n, 0, level, false, kMpHostAlienId, AV_ALIEN);
}
void PupForgetHostAlien() { PupForget(kMpHostAlienId); }
bool PupOnState(const uint8_t* body, size_t n, uint64_t me, uint16_t level, uint64_t sender, int senderAvatar, int campaignSkin) {
  return OnState(body, n, me, level, false, sender, senderAvatar, campaignSkin);
}
bool PupOnNpcBatch(const uint8_t* body, size_t n, uint16_t level) {  // сетевой поток: кадры W_NPC (u16 len + blob)
  const uint8_t* p = body;
  size_t rem = n;
  bool any = false;
  while (rem >= 2) {
    uint16_t len;
    memcpy(&len, p, 2);
    p += 2; rem -= 2;
    if (len < kMpStateHeaderBytes || len > rem) break;
    if (OnState(p, len, 0, level, false, 0, -1)) any = true;
    p += len; rem -= len;
  }
  return any;
}

std::vector<PupRow> PupSnapshot() {
  std::vector<PupRow> r;
  const ms_t now = NowMs();
  Shared l;
  for (int i = 0; i < kSlots; i++) {
    if (i == kHostAlienSlot) continue;
    const Slot& s = s_slot[i];
    if (!s.used) continue;
    PupRow row;
    row.who = s.who, row.avatar = s.avatar, row.ghost = s.ghost;
    if (s.count) row.ident = s.fr[s.head].ident;
    row.same = s.kind == BK_SAME;
    row.attacking = s.attacking;
    if (s.body) row.body = std::string(KindName(s.kind)) + " «" + CharName(s.body) + "»";
    row.dist = s.dist;
    row.ageMs = s.count ? int(now - s.lastRecv) : -1;
    row.fps = s.fps;
    row.hidden = s.count && (s.fr[s.head].flags & F_HIDDEN);
    row.pose = s.body && s_poseOk[i].load();
    r.push_back(row);
  }
  return r;
}

void PupMapPositions(V3* positions, bool* present, float* yaws, int* floors, size_t count) {
  const ms_t now = NowMs();
  Shared lock;
  for (size_t i = 0; i < count && i < size_t(kSlots); ++i) {
    const Slot& slot = s_slot[i];
    if (!slot.used || slot.ghost || slot.forget || !slot.count || now - slot.lastRecv > kStaleMs) continue;
    const auto& frame = slot.fr[slot.head];
    if (frame.flags & (F_HIDDEN | F_NOBODY | F_DEAD)) continue;
    positions[i] = { frame.pos[0], frame.pos[1], frame.pos[2] };
    yaws[i] = frame.yaw;
    floors[i] = frame.mapFloor;
    present[i] = true;
  }
}

MpSearchHint PupAlienSearchHint() {
  Shared lock;
  const auto& hint = s_searchHint.hint;
  return hint.phase == MpSearchPhase::Revealed && NowMs() >= s_searchHint.expires ? MpSearchHint{} : hint;
}

bool PupAlienSightCandidate(addr actor) {
  if (!actor || !s_huntEnabled || g_alienVentView || alienBackstage) return false;
  for (const auto& candidate : s_huntCandidates)
    if (candidate == actor) return true;
  return false;
}

MpAlienRoute PupAlienRoute() {
  if (!s_huntEnabled || g_alienVentView) return {};
  const ms_t now = NowMs();
  Shared lock;
  const auto& route = s_huntRoute;
  if (route.visible.empty() || !route.last || now - route.last >= kHuntRouteHold) return {};
  const float in = std::min(float(now - route.started) / 420.f, 1.f);
  const float out = std::min(float(kHuntRouteHold - (now - route.last)) / 1300.f, 1.f);
  return {route.visible, in * (2.f - in) * out};
}

void PupRevealAlienSearchHint() {
  if (!g_alienVentView.load()) return;
  const ms_t now = NowMs();
  Excl lock;
  if (s_searchHint.hint.phase != MpSearchPhase::Offered || !s_searchCandidateAt ||
      now - s_searchCandidateAt > 1500) return;
  s_searchHint.Reveal(now, s_searchCandidate.position, s_searchCandidate.floor);
  Log("mp director hint: search area revealed");
}

void InstallPuppet() {
  if (!ResolveNeed("Puppet", {{"PoseSync", va::PoseSync}, {"AnimWorldUpd", va::AnimWorldUpd}, {"MeleeStart", va::MeleeStart}, {"LocoUpdate", va::LocoUpdate}})) return;

  using Interceptor::Attach;
  constexpr addr visualStimulus = 0x004e1c20;
  addr visionSlot = 0;
  uint32_t sightSignature = 0, sightReturn = 0;
  s_nativeHuntSight = ResolveSteam() && SafeRead(VA(0x012eda2c), visionSlot) && visionSlot == VA(0x0071f620) &&
      SafeRead(VA(visualStimulus), sightSignature) && sightSignature == 0x2868ff6au &&
      SafeRead(VA(0x0071f805), sightReturn) && sightReturn == 0xdc2416e8u &&
      Attach(VA(visualStimulus), OnHuntVisualStimulus, nullptr, false, true);
  Log("mp hunt: native vision %s", s_nativeHuntSight ? "hooked" : "unavailable");
  Attach(VA(kAnimWorldUpd), nullptr, OnAnimWorldLeave, false);  // горячий (все персонажи, рабочие потоки): без замка
  Attach(VA(va::LocoUpdate), nullptr, OnGameTick);               // поток игры, общий замок
  Attach(VA(kMeleeStart), OnMeleeStartEnter, nullptr, false);     // удар только по кнопке
#ifdef ALIENMOD_DEV_TOOLS
  // Stage seven of CHARACTER_IK_AND_RAGDOLL. Supply the walking pose before
  // the engine evaluates its IK targets and builds the final skin palette.
  constexpr addr ikPass = 0x006a9620, ikSolve = 0x006a7890;
  uint32_t signature = 0;
  s_nativeLegHook = ResolveSteam() && SafeRead(VA(ikPass), signature) && signature == 0x8B565351u &&
      Attach(VA(ikPass), OnAvatarIkPass, [](Invocation&) { s_ikPassSlot = -1; }, false);
  if (s_nativeLegHook && SafeRead(VA(ikSolve), signature) && signature == 0x83EC8B55u)
    Attach(VA(ikSolve), GateAvatarFootIk, RestoreAvatarIkWeights, false);
  // Загрузка сохранения из меню может начаться без вызова HardReset.
  if (ResolveNeed("Puppet load probe", {{"LoadSave", va::LoadSave}}))
    Attach(VA(va::LoadSave), [](Invocation&) {
      if (s_localPeer.joined || s_localAppearance.slot != kNoAppearanceSlot) PupResetWorld();
    }, nullptr);
#endif
}
