#include "replay.h"
#include "photo_animation.h"
#include "game.h"
#include "interceptor.h"
#include "mp.h"
#include "puppet.h"
#include "replay_clip.h"
#include "replay_audio.h"
#include "replay_pose.h"
#include "resolve.h"
#include "state.h"
#include "camera_smoothing.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <utility>

std::string LevelCurrentName();
const std::wstring& ModBase();

namespace {
using ReplayPose::Bone;
using ReplayPose::Transform;
using namespace PoseMath;
using namespace ReplayClip;
namespace fs = std::filesystem;
struct alignas(16) PaletteBuffer { Bone bones[MaxBones]; };
struct FreeCamera { V3 position; float yaw, pitch, roll, fov; };

SRWLOCK s_lock = SRWLOCK_INIT;
struct ReadLock { ReadLock() { AcquireSRWLockShared(&s_lock); } ~ReadLock() { ReleaseSRWLockShared(&s_lock); } };
struct WriteLock { WriteLock() { AcquireSRWLockExclusive(&s_lock); } ~WriteLock() { ReleaseSRWLockExclusive(&s_lock); } };
std::vector<RecordedFrame> s_frames;
std::vector<std::streamoff> s_offsets;
struct ReplayStore {
  fs::path path;
  std::fstream file;
  uint32_t version = Version;
  bool temporary{};
  ~ReplayStore() {
    file.close();
    if (temporary) {
      std::error_code error;
      fs::remove(path, error);
      fs::remove(ReplayAudio::PathFor(path), error);
    }
  }
  bool ReadAt(std::streamoff offset, RecordedFrame& frame) {
    file.clear();
    file.seekg(offset);
    try { return file && ReadFrame(file, version, frame); }
    catch (const std::bad_alloc&) { return false; }
  }
};
std::shared_ptr<ReplayStore> s_store;
std::array<RecordedFrame, 2> s_renderFrames;
std::array<int, 2> s_renderIndices{{-1, -1}};
std::vector<PhotoAnimation> s_photoAnimations;
std::vector<RecordedFrame> s_photoTake;
std::atomic<bool> s_poseRecording{false};
ms_t s_poseStarted{}, s_poseSampled{};
addr s_poseActor{};
bool s_usePhotoTake{};
ActorFrame s_captured;
ActorFrame s_replayPhotoPose;
addr s_capturedActor{};
int s_photoFrame = -1;
bool s_captureFailed{};
float s_gazeYaw{}, s_gazePitch{};
std::atomic<bool> s_photoPoseActive{false};
enum class AssetCatalog { Unloaded, Ready, Failed };
AssetCatalog s_catalog{AssetCatalog::Unloaded};
std::atomic<bool> s_wantCatalog{false};
std::atomic<int> s_wantAsset{-2}, s_wantFrame{-1};
std::array<std::atomic<int>, 2> s_wantHands{{-1, -1}};
std::array<int, 2> s_hands{};
std::atomic<int> s_wantMouth{-1}, s_wantPipes{-1}, s_wantTail{-1};
int s_mouth{}, s_pipes{};
bool s_physicalTail{};
PhotoAnimationLibrary::Pose s_mouthClosed, s_mouthOpen, s_pipesPose;
bool s_haveMouth{}, s_havePipes{};
std::array<PhotoAnimationLibrary::Pose, 7> s_handPoses{};
std::array<bool, 7> s_haveHand{};
PhotoAnimationLibrary::Clip s_assetClip;
PhotoAnimationLibrary::Pose s_assetModel, s_assetIdle;
bool s_assetIdleReady{};
int s_assetIndex{-1}, s_assetFrame{};
uint32_t s_assetRigHash{};
bool s_assetFailed{};
std::vector<ReplayMarker> s_markers;
std::array<addr, 2> s_actors{};
std::array<addr, 2> s_liveSkeleton{};
std::array<uint32_t, 2> s_liveHash{};
std::array<bool, 2> s_hasPose{};
std::atomic<ReplayMode> s_mode{ReplayMode::Empty};
std::atomic<ReplayView> s_view{ReplayView::Free};
std::atomic<ReplayView> s_renderedView{ReplayView::Free}, s_lastSubject{ReplayView::Amanda};
std::atomic<ReplayView> s_alienView{ReplayView::AlienFollow};
std::atomic<ReplayNotice> s_notice{ReplayNotice::None};
std::atomic<int> s_command{-1}, s_seek{-1};
std::atomic<int> s_fileRequest{-1};  // -2 refresh, -3 save, non-negative load index
std::atomic<float> s_speed{1.f};
constexpr int DefaultLimitSeconds = 300;
int s_takeLimitMs = DefaultLimitSeconds * 1000;
std::array<std::atomic<unsigned>, 2> s_paletteUses{};
std::array<std::atomic<uint32_t>, 4> s_visibleReplayRooms{{NoRoom, NoRoom, NoRoom, NoRoom}};
struct RoomCrossing { uint32_t first, second; V3 position; };
std::vector<RoomCrossing> s_roomCrossings;
std::atomic<unsigned> s_npcPaletteUses{}, s_npcPartUses{}, s_propPaletteUses{}, s_physicsBoneUses{};
std::atomic<unsigned> s_forcedPropUses{};
std::atomic<bool> s_envPaletteAvailable{false};
struct LivePropPose {
  uint64_t key{};
  ms_t seen{};
  int count{};
  Transform world;
  bool physics{};
  std::array<Bone, MaxBones> pose;
};
std::array<LivePropPose, MaxPropTracks> s_propPoses{};
struct PropIdentity { addr model{}, asset{}; int count{}; uint64_t key{}; };
std::array<PropIdentity, 512> s_propIds{};
struct ForcedProp { addr model{}, rig{}; };
std::array<ForcedProp, MaxPropTracks> s_forcedProps{};
std::atomic<unsigned> s_pendingPropRestores{};
constexpr uint64_t NpcPaletteBit = uint64_t{1} << 63;
PhotoState s_photoBefore{};
FreeCamera s_freeCamera{};
int s_photoActorBefore{};
uint64_t s_bytes{};
std::array<unsigned, 4> s_recordCounts{};
ms_t s_clock{};
float s_cursor{}, s_recordTime{};
bool s_hasFollow{};
std::string s_level, s_expectedLevel, s_currentLevel;
std::vector<std::string> s_files;
struct RigIdentity { addr address{}; uint32_t hash{}; };
struct NpcSlot { addr character{}; uint32_t name{}; RigIdentity rig; };
std::array<RigIdentity, 2> s_recordRig{};
std::array<NpcSlot, MaxNpcSlots> s_npcSlots{};

void UpdatePhotoPoseActive() {
  s_photoPoseActive = s_photoFrame >= 0 || !s_captured.pose.empty() || s_gazeYaw != 0 || s_gazePitch != 0 ||
      s_assetIndex >= 0 || s_hands[0] != 0 || s_hands[1] != 0 || s_mouth || s_pipes;
}

const std::vector<RecordedFrame>& PhotoFrames() { return s_usePhotoTake ? s_photoTake : s_frames; }

void IndexPhotoAnimations() {
  s_photoFrame = -1;
  s_replayPhotoPose = {};
  UpdatePhotoPoseActive();
  s_photoAnimations.clear();
  const auto& frames = PhotoFrames();
  for (int i = 0; i < int(frames.size()); ++i) {
    const auto& frame = frames[i].actor[1];
    if (!frame.BoneCount() || frame.hidden) continue;
    if (!s_photoAnimations.empty()) {
      auto& last = s_photoAnimations.back();
      if (last.first + last.count == i && last.action == frame.action &&
          frames[last.first].actor[1].skeleton == frame.skeleton) {
        ++last.count;
        continue;
      }
    }
    s_photoAnimations.push_back({i, 1, frame.action});
  }
}

int Duration() { return s_frames.empty() ? 0 : s_frames.back().time; }

Bone* PaletteOutput() {
  constexpr addr alignment = alignof(PaletteBuffer);
  static thread_local unsigned char storage[sizeof(PaletteBuffer) + alignment - 1];
  // Engine code loads each quaternion with MOVAPS. Align the actual address:
  // the x86 DLL's thread-local allocation was only eight-byte aligned in game workers.
  static thread_local auto* buffer = new (reinterpret_cast<void*>(
      (reinterpret_cast<addr>(storage) + alignment - 1) & ~(alignment - 1))) PaletteBuffer;
  return buffer->bones;
}

void SaveFreeCamera() {
  s_freeCamera = {photo.pos, photo.yaw, photo.pitch, photo.roll, photo.fov};
}

void RestoreFreeCamera() {
  photo.pos = s_freeCamera.position;
  photo.yaw = s_freeCamera.yaw;
  photo.pitch = s_freeCamera.pitch;
  photo.roll = 0.f;
  photo.fov = s_freeCamera.fov;
}

Q Yaw(float angle) { return {0.f, std::sin(angle * .5f), 0.f, std::cos(angle * .5f)}; }

bool ReadWorld(addr anim, Transform& transform) {
  float matrix[16]{};
  if (!Safe([&] { std::memcpy(matrix, reinterpret_cast<const void*>(anim + 0x10), sizeof(matrix)); }))
    return false;
  for (int row = 0; row < 4; ++row)
    for (int axis = 0; axis < 3; ++axis)
      if (!std::isfinite(matrix[row * 4 + axis])) return false;
  for (int axis = 0; axis < 3; ++axis) {
    const float* basis = matrix + axis * 4;
    const float length = std::hypot(basis[0], basis[1], basis[2]);
    if (length < .5f || length > 2.f) return false;
  }
  std::copy_n(matrix + 12, 3, transform.position);
  transform.rotation = QFromRowMatrix(matrix);
  return true;
}

uint32_t SkeletonHash(addr skeleton, int count) {
  uint32_t result{};
  if (!skeleton || count <= 0 || count > MaxBones) return result;
  Safe([&] {
    const addr parents = rp(skeleton + 0xc);
    if (!parents || rd<int>(skeleton + 0x1c) != count) return;
    uint32_t hash = 2166136261u ^ uint32_t(count);
    for (int i = 0; i < count; ++i) hash = (hash ^ uint16_t(rd<int16_t>(parents + i * 2))) * 16777619u;
    result = hash ? hash : 1;
  });
  return result;
}

FollowCamera ReadCamera() {
  FollowCamera sample;
  Safe([&] {
    const addr manager = CamG();
    if (!manager) return;
    addr camera = rp(manager + 0x1d8);
    if (rd<uint8_t>(manager + 0x221) && rp(manager + 0x1f0)) camera = rp(manager + 0x1f0);
    if (!camera) return;
    const addr view = camera + 0x28;
    const V3 pos = rv3(view + 0x14);
    const Q q{rf(view + 4), rf(view + 8), rf(view + 0xc), rf(view + 0x10)};
    const float norm = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
    const float fov = rf(view + 0x20);
    if (std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z) &&
        norm > .5f && norm < 1.5f && fov >= 5.f && fov <= 140.f)
      sample = {{{pos.x, pos.y, pos.z}, QNorm(q)}, fov, true};
  });
  return sample;
}

uint32_t ReadRig(RigIdentity& cache, addr skeleton, int bones) {
  if (cache.address != skeleton || (skeleton && !cache.hash))
    cache = {skeleton, SkeletonHash(skeleton, bones)};
  return cache.hash;
}

void ReadPose(addr anim, addr array, int count, unsigned sequence, Transform& world, std::vector<Bone>& bones) {
  if (!array || count <= 0 || count > MaxBones || (sequence & 1) || !ReadWorld(anim, world)) return;
  bones.resize(count);
  if (!Safe([&] { std::memcpy(bones.data(), reinterpret_cast<const void*>(array), sizeof(Bone) * count); }) ||
      g_palEditSeq.load() != sequence)
    bones.clear();
}

void RefreshNpcSlots() {
  const addr slots = VA(va::ActiveChars);
  for (int i = 0; i < MaxNpcSlots; ++i) {
    addr character{};
    SafeRead(slots + i * 0xb0, character);
    if (character == player || character == npc) character = 0;
    auto& slot = s_npcSlots[i];
    if (slot.character == character) continue;
    slot = {};
    if (!character) continue;
    const auto name = CharName(character);
    if (name.empty()) continue;
    uint32_t hash = 2166136261u;
    for (unsigned char c : name) hash = (hash ^ c) * 16777619u;
    slot.character = character;
    slot.name = hash ? hash : 1;
  }
}

void ReadNpcs(RecordedFrame& frame) {
  for (int i = 0; i < MaxNpcSlots; ++i) {
    auto& slot = s_npcSlots[i];
    if (!slot.character) continue;
    const addr anim = slot.character + 0x3f0;
    addr skeleton{}, array{};
    int count{};
    const auto sequence = g_palEditSeq.load();
    if (!Safe([&] {
          if (const addr pose = rp(anim + va::AnimFinalPoseOff)) {
            skeleton = rp(pose);
            array = rp(pose + 0x10);
            count = rd<int>(pose + 0x14);
          }
        })) continue;
    NpcFrame sample;
    sample.slot = uint8_t(i);
    sample.name = slot.name;
    sample.skeleton = ReadRig(slot.rig, skeleton, count);
    if (!sample.skeleton) continue;
    ReadPose(anim, array, count, sequence, sample.world, sample.pose);
    if (sample.pose.empty()) continue;
    frame.npcs.push_back(std::move(sample));
  }
}

void ReadActor(addr character, bool alien, bool activeView, ActorFrame& frame) {
  const addr anim = character + 0x3f0;
  V3 root{};
  float heading{};
  addr array{}, skeleton{};
  int bones{};
  const auto poseSequence = g_palEditSeq.load();
  if (!Safe([&] {
        root = rv3(character + 0x70);
        heading = rf(character + 0x174);
        frame.room = rd<uint32_t>(character + 0x1b0);
        if (addr action = rp(character + 0x36c)) frame.action = rd<uint8_t>(action + 0x1a);
        if (addr pose = rp(anim + va::AnimFinalPoseOff)) {
          skeleton = rp(pose);
          array = rp(pose + 0x10);
          bones = rd<int>(pose + 0x14);
        }
      }) || !std::isfinite(root.x) || !std::isfinite(root.y) || !std::isfinite(root.z) || !std::isfinite(heading))
    return;

  frame.hidden = alien && (alienBackstage || vent.stay);
  frame.eye.rotation = Yaw(heading);
  const float headHeight = alien ? (ductOn || ventCrawl.load() ? .7f : 1.75f) : 1.58f;
  frame.eye.position[0] = root.x;
  frame.eye.position[1] = root.y + headHeight;
  frame.eye.position[2] = root.z;
  frame.skeleton = ReadRig(s_recordRig[alien ? 1 : 0], skeleton, bones);
  if (frame.skeleton) ReadPose(anim, array, bones, poseSequence, frame.world, frame.pose);
  // The head rig is more useful than a fixed eye height during a crouch or a native action.
  alignas(16) float head[16]{};
  bool headOk = false;
  Safe([&] {
    if (!skeleton || !rd<uint8_t>(anim + 0xb5c)) return;
    const int index = Fn<BoneIndexFn>(va::BoneIndex)(anim, "Head1", 7);
    headOk = index >= 0 && index < bones && Fn<BoneMatrixFn>(va::BoneMatrix)(anim, index, 7, head);
  });
  if (headOk && std::isfinite(head[12]) && std::isfinite(head[13]) && std::isfinite(head[14]) &&
      std::hypot(head[12] - root.x, head[13] - root.y, head[14] - root.z) < 4.f) {
    frame.eye.position[0] = head[12] + std::sin(heading) * .08f;
    frame.eye.position[1] = head[13];
    frame.eye.position[2] = head[14] + std::cos(heading) * .08f;
    const Q headRotation = QFromRowMatrix(head);
    const float forward[]{0.f, 0.f, 1.f};
    float direction[3];
    QRot(headRotation, forward, direction);
    if (std::sin(heading) * direction[0] + std::cos(heading) * direction[2] > .5f)
      frame.eye.rotation = headRotation;
  }
  if (!activeView) return;
  const auto live = ReadCamera();
  if (live.valid && std::hypot(live.pose.position[0] - root.x, live.pose.position[1] - root.y,
      live.pose.position[2] - root.z) < 4.f) frame.eye = live.pose;
}

struct Span { const RecordedFrame& first; const RecordedFrame& second; float blend; };
Span FrameSpan() {
  const auto after = std::upper_bound(s_frames.begin(), s_frames.end(), s_cursor,
      [](float t, const RecordedFrame& f) { return t < f.time; });
  if (after == s_frames.begin()) return {*after, *after, 0.f};
  const auto before = std::prev(after);
  if (after == s_frames.end()) return {*before, *before, 0.f};
  return {*before, *after, (s_cursor - before->time) / (after->time - before->time)};
}

bool PrepareRenderFrames() {
  if (!s_store || s_frames.empty()) return false;
  const auto span = FrameSpan();
  const int first = int(&span.first - s_frames.data());
  const int second = int(&span.second - s_frames.data());
  if (s_renderIndices[0] != first && s_renderIndices[1] == first) {
    std::swap(s_renderIndices[0], s_renderIndices[1]);
    std::swap(s_renderFrames[0], s_renderFrames[1]);
  }
  if (s_renderIndices[0] != first) {
    s_renderIndices[0] = -1;
    if (!s_store->ReadAt(s_offsets[first], s_renderFrames[0])) return false;
    s_renderIndices[0] = first;
  }
  if (first != second && s_renderIndices[1] != second) {
    s_renderIndices[1] = -1;
    if (!s_store->ReadAt(s_offsets[second], s_renderFrames[1])) return false;
    s_renderIndices[1] = second;
  }
  return true;
}

Span RenderSpan() {
  const auto metadata = FrameSpan();
  const bool pair = &metadata.first != &metadata.second;
  if (s_renderIndices[0] != &metadata.first - s_frames.data() ||
      (pair && s_renderIndices[1] != &metadata.second - s_frames.data())) return metadata;
  return {s_renderFrames[0], pair ? s_renderFrames[1] : s_renderFrames[0], metadata.blend};
}

RecordedFrame FrameMetadata(const RecordedFrame& source) {
  RecordedFrame metadata;
  metadata.time = source.time;
  metadata.control = source.control;
  metadata.follow = source.follow;
  for (unsigned i = 0; i < source.actor.size(); ++i) {
    const auto& a = source.actor[i];
    auto& b = metadata.actor[i];
    b.world = a.world;
    b.eye = a.eye;
    b.skeleton = a.skeleton;
    b.room = a.room;
    b.action = a.action;
    b.hidden = a.hidden;
    b.storedBones = uint16_t(a.pose.size());
  }
  return metadata;
}

void SetEye(const Transform& eye, bool wide) {
  const float forward[]{0.f, 0.f, 1.f};
  float view[3];
  QRot(eye.rotation, forward, view);
  photo.pos = {eye.position[0], eye.position[1], eye.position[2]};
  photo.yaw = std::atan2(view[0], view[2]);
  photo.pitch = std::asin(std::clamp(view[1], -1.f, 1.f));
  const float baseRight[]{std::cos(photo.yaw), 0.f, -std::sin(photo.yaw)};
  const float baseUp[]{view[1] * baseRight[2], view[2] * baseRight[0] - view[0] * baseRight[2],
                       -view[1] * baseRight[0]};
  const float rightAxis[]{1.f, 0.f, 0.f};
  float right[3];
  QRot(eye.rotation, rightAxis, right);
  const auto dot = [](const float* a, const float* b) { return a[0]*b[0] + a[1]*b[1] + a[2]*b[2]; };
  photo.roll = std::atan2(dot(right, baseUp), dot(right, baseRight));
  if (wide) {
    photo.pos.x -= std::sin(photo.yaw) * 2.f;
    photo.pos.y += .65f;
    photo.pos.z -= std::cos(photo.yaw) * 2.f;
  }
}

bool SameActors() { return player && npc && player == s_actors[0] && npc == s_actors[1] && player != npc; }

void ApplyView(const Span& span, ReplayView view) {
  if (view == ReplayView::AlienFollow && span.first.follow.valid) {
    const auto& a = span.first.follow;
    const auto& b = span.second.follow.valid ? span.second.follow : a;
    const float t = ReplayPose::ContinuousBlend(a.pose, b.pose, span.blend);
    SetEye(ReplayPose::Blend(a.pose, b.pose, t), false);
    photo.fov = ReplayPose::Mix(a.fov, b.fov, t);
    return;
  }
  const int actor = view == ReplayView::Amanda ? 0 : 1;
  const auto& a = span.first.actor[actor].eye;
  const auto& b = span.second.actor[actor].eye;
  photo.fov = s_photoBefore.fov;
  SetEye(ReplayPose::Blend(a, b, ReplayPose::ContinuousBlend(a, b, span.blend)), view == ReplayView::AlienFollow);
}

bool ReplayRoomValid(uint32_t room) { return room > 1 && room != NoRoom; }

void IndexRoomCrossings() {
  s_roomCrossings.clear();
  std::array<const RecordedFrame*, 2> previous{};
  for (const auto& after : s_frames) {
    for (unsigned actor = 0; actor < 2; ++actor) {
      const auto& b = after.actor[actor];
      if (b.hidden) { previous[actor] = nullptr; continue; }
      if (!ReplayRoomValid(b.room)) continue;
      const auto* before = std::exchange(previous[actor], &after);
      if (!before || after.time - before->time > 500) continue;
      const auto& a = before->actor[actor];
      if (a.room == b.room) continue;
      const auto& p = a.eye.position;
      const auto& q = b.eye.position;
      if (std::hypot(p[0] - q[0], p[1] - q[1], p[2] - q[2]) > 3.f) continue;
      const auto first = std::min(a.room, b.room), second = std::max(a.room, b.room);
      const V3 point{(p[0] + q[0]) * .5f, (p[1] + q[1]) * .5f, (p[2] + q[2]) * .5f};
      if (std::none_of(s_roomCrossings.begin(), s_roomCrossings.end(), [&](const auto& crossing) {
            return crossing.first == first && crossing.second == second &&
                std::hypot(crossing.position.x - point.x, crossing.position.y - point.y,
                           crossing.position.z - point.z) < 3.f;
          })) s_roomCrossings.push_back({first, second, point});
    }
  }
}

void UpdateReplayRooms(ReplayView view) {
  std::array<uint32_t, 4> rooms{NoRoom, NoRoom, NoRoom, NoRoom};
  unsigned next{};
  const auto hasRoom = [&](uint32_t room) { return std::find(rooms.begin(), rooms.begin() + next, room) != rooms.begin() + next; };
  const auto add = [&](uint32_t room) {
    if (next < rooms.size() && !hasRoom(room)) rooms[next++] = room;
  };
  const auto cursor = std::lower_bound(s_frames.begin(), s_frames.end(), s_cursor,
      [](const RecordedFrame& frame, float t) { return frame.time < t; });
  for (auto frame = cursor; frame != s_frames.end() && frame->time <= s_cursor + 1600 && next < 2; ++frame) {
    for (const int i : {view == ReplayView::Amanda ? 0 : 1, view == ReplayView::Amanda ? 1 : 0}) {
      const auto& actor = frame->actor[i];
      if (actor.hidden || !ReplayRoomValid(actor.room) || hasRoom(actor.room)) continue;
      const auto& eye = actor.eye.position;
      if (std::hypot(eye[0] - photo.pos.x, eye[1] - photo.pos.y, eye[2] - photo.pos.z) > 6.f) continue;
      add(actor.room);
      if (next == 2) break;
    }
  }
  // A viewpoint changes rooms at the threshold. Keep both sides around the
  // crossing while it is still near the camera, including when scrubbing back.
  const auto primary = rooms;
  const RoomCrossing* nearest = nullptr;
  float maxDistance = next ? 22.f : 9.f;
  for (const auto& crossing : s_roomCrossings) {
    const auto matches = [&](uint32_t room) { return primary[0] == room || primary[1] == room; };
    if (next && !matches(crossing.first) && !matches(crossing.second)) continue;
    if (hasRoom(crossing.first) && hasRoom(crossing.second)) continue;
    const float distance = std::hypot(crossing.position.x - photo.pos.x, crossing.position.y - photo.pos.y,
                                      crossing.position.z - photo.pos.z);
    if (distance < maxDistance) { nearest = &crossing; maxDistance = distance; }
  }
  if (nearest) { add(nearest->first); add(nearest->second); }
  for (unsigned i = 0; i < rooms.size(); ++i) s_visibleReplayRooms[i] = rooms[i];
}

void EndRecording(ReplayNotice notice) {
  ReplayAudio::StopCapture();
  if (s_store && !s_store->file.flush()) notice = ReplayNotice::FileError;
  IndexPhotoAnimations();
  IndexRoomCrossings();
  s_mode = s_frames.size() > 1 ? ReplayMode::Ready : ReplayMode::Empty;
  s_notice = notice;
  Log("replay: recording ended (%u frames, %d ms, %.1f MiB, %u NPC / %u NPC part / %u prop / %u physics prop samples)",
      unsigned(s_frames.size()), Duration(), double(s_bytes) / (1024 * 1024),
      s_recordCounts[0], s_recordCounts[1], s_recordCounts[2], s_recordCounts[3]);
}

void RecordFrame(float dt) {
  if (!SameActors()) {
    ReplayReset();
    s_notice = ReplayNotice::SceneChanged;
    return;
  }
  s_recordTime = std::min(s_recordTime + dt, float(s_takeLimitMs));
  const int time = static_cast<int>(s_recordTime);
  if (!s_frames.empty() && time - s_frames.back().time < SampleMs) {
    if (time >= s_takeLimitMs) {
      WriteLock lock;
      if (ReplayRecording()) EndRecording(ReplayNotice::Limit);
    }
    return;
  }
  RecordedFrame frame;
  frame.time = s_frames.empty() ? 0 : time;
  const auto control = hugger ? ReplayControl::Other : (camMode && !g_amandaInput) ? ReplayControl::Alien : ReplayControl::Amanda;
  frame.control = static_cast<uint8_t>(control);
  ReadActor(player, false, !photo.on && camMode == 0 && !hugger, frame.actor[0]);
  ReadActor(npc, true, !photo.on && camMode == 1 && !hugger, frame.actor[1]);
  if (!photo.on && !hugger && camMode == 2) frame.follow = ReadCamera();
  WriteLock lock;
  if (!ReplayRecording()) return;
  RefreshNpcSlots();
  ReadNpcs(frame);
  for (const int priority : {0, 1, 2}) {
    for (const auto& prop : s_propPoses) {
      if (!prop.key || (prop.physics ? 0 : prop.key & NpcPaletteBit ? 1 : 2) != priority) continue;
      frame.props.push_back({prop.key, {prop.pose.begin(), prop.pose.begin() + prop.count}, prop.world, true, prop.physics});
    }
  }
  if (s_bytes >= LimitBytes || s_frames.size() >= MaxFrames) {
    EndRecording(ReplayNotice::Limit);
    return;
  }
  const auto offset = s_store->file.tellp();
  if (offset < 0 || !WriteFrame(s_store->file, frame)) {
    EndRecording(ReplayNotice::FileError);
    return;
  }
  const auto end = s_store->file.tellp();
  if (end <= offset) {
    EndRecording(ReplayNotice::FileError);
    return;
  }
  if (uint64_t(end) > LimitBytes) {
    EndRecording(ReplayNotice::Limit);
    return;
  }
  if (s_frames.empty() || s_frames.back().control != frame.control)
    s_markers.push_back({frame.time, control});
  s_offsets.push_back(offset);
  s_frames.push_back(FrameMetadata(frame));
  s_recordCounts[0] += unsigned(frame.npcs.size());
  for (const auto& prop : frame.props)
    ++s_recordCounts[prop.physics ? 3 : prop.key & NpcPaletteBit ? 1 : 2];
  s_hasFollow = s_hasFollow || frame.follow.valid;
  for (int i = 0; i < 2; ++i) s_hasPose[i] = s_hasPose[i] || !frame.actor[i].pose.empty();
  s_bytes = uint64_t(end);
  if (s_recordTime >= s_takeLimitMs || s_bytes >= LimitBytes) EndRecording(ReplayNotice::Limit);
}

void FinishPlayback() {
  ReplayAudio::StopPlayback();
  {
    WriteLock lock;
    s_mode = ReplayMode::Ready;
  }
  s_seek = -1;
  if (s_photoBefore.on) {
    photo = s_photoBefore;
    ActFreezeTime(photo.freeze);
  } else {
    ActPhoto(false);
    photo = s_photoBefore;
  }
  PhotoResetCameraMotion();
  photoActor = s_photoActorBefore;
  Log("replay: back to live scene (palettes: Amanda %u, Alien %u, NPC fallback %u, NPC parts %u, props %u, refreshed %u, physics bones %u)",
      s_paletteUses[0].load(), s_paletteUses[1].load(), s_npcPaletteUses.load(), s_npcPartUses.load(),
      s_propPaletteUses.load(), s_forcedPropUses.load(), s_physicsBoneUses.load());
}

std::wstring ReplayConfigPath() { return ModBase() + L".ini"; }

fs::path ClipFolder() {
  std::wstring text(32768, L'\0');
  const auto length = GetPrivateProfileStringW(L"replay", L"directory_utf8", L"", text.data(), DWORD(text.size()),
                                               ReplayConfigPath().c_str());
  constexpr std::wstring_view hex = L"0123456789abcdef";
  if (length && length % 2 == 0) {
    std::string path;
    path.reserve(length / 2);
    for (DWORD i = 0; i < length; i += 2) {
      const auto high = hex.find(text[i]), low = hex.find(text[i + 1]);
      if (high == hex.npos || low == hex.npos || !(high || low)) break;
      path.push_back(char(high * 16 + low));
    }
    try {
      if (path.size() == length / 2) {
        auto decoded = fs::u8path(path);
        if (decoded.is_absolute()) return decoded;
      }
    } catch (const std::exception&) {}
  }
  return fs::path(ModBase()).parent_path() / L"Replays";
}

std::unique_ptr<ReplayStore> StartReplayStore() {
  std::error_code error;
  const auto folder = ClipFolder();
  fs::create_directories(folder, error);
  if (error) return {};
  auto store = std::make_unique<ReplayStore>();
  store->path = folder / (L"recording-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                         std::to_wstring(GetTickCount64()) + L".part");
  store->temporary = true;
  store->file.open(store->path, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
  return store->file ? std::move(store) : nullptr;
}

void RefreshFiles() {
  std::vector<std::string> found;
  std::error_code error;
  for (fs::directory_iterator it(ClipFolder(), error), end; it != end && !error; it.increment(error)) {
    std::error_code typeError;
    if (it->is_regular_file(typeError) && it->path().extension() == L".alr")
      found.push_back(it->path().filename().u8string());
  }
  std::sort(found.begin(), found.end(), std::greater<std::string>());
  WriteLock lock;
  s_files = std::move(found);
}

bool SaveFile() {
  std::error_code error;
  const auto folder = ClipFolder();
  fs::create_directories(folder, error);
  if (error) return false;
  SYSTEMTIME now{};
  GetLocalTime(&now);
  wchar_t name[48]{};
  swprintf(name, 48, L"%04u-%02u-%02u_%02u-%02u-%02u-%03u.alr",
      now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
  const auto path = folder / name;
  auto temporary = path;
  temporary += L".tmp";
  const auto sound = ReplayAudio::PathFor(path);
  auto temporarySound = sound;
  temporarySound += L".tmp";
  bool ok = false;
  bool audio = false;
  std::shared_ptr<ReplayStore> store;
  std::string level;
  uint32_t frameCount{};
  uint64_t bytes{};
  {
    ReadLock lock;
    if (!s_store || s_frames.size() < 2) return false;
    store = s_store;
    level = s_level;
    frameCount = uint32_t(s_frames.size());
    bytes = s_bytes;
  }
  if (!store->temporary) {
    ok = fs::copy_file(store->path, temporary, error);
  } else {
    std::ifstream source(store->path, std::ios::binary);
    std::ofstream stream(temporary, std::ios::binary);
    ok = source && WriteHeader(stream, level, frameCount);
    std::vector<char> buffer(256 * 1024);
    while (ok && bytes) {
      const auto size = size_t(std::min<uint64_t>(bytes, buffer.size()));
      ok = bool(source.read(buffer.data(), size)) && bool(stream.write(buffer.data(), size));
      bytes -= size;
    }
    stream.close();
    ok = ok && bool(stream);
  }
  if (ok) {
    const auto sourceSound = ReplayAudio::PathFor(store->path);
    const bool hasSound = fs::is_regular_file(sourceSound, error);
    if (hasSound) {
      audio = fs::copy_file(sourceSound, temporarySound, error);
      ok = audio;
    }
  }
  const bool soundMoved = ok && audio && MoveFileExW(temporarySound.c_str(), sound.c_str(), MOVEFILE_WRITE_THROUGH);
  if (ok && (!audio || soundMoved) && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
  if (soundMoved) fs::remove(sound, error);
  fs::remove(temporarySound, error);
  fs::remove(temporary, error);
  return false;
}

bool MatchRigs() {
  if (!player || !npc || player == npc) return false;
  const std::array<addr, 2> actors{player, npc};
  std::array<addr, 2> rigs{};
  std::array<uint32_t, 2> hashes{};
  for (int i = 0; i < 2; ++i) {
    int bones{};
    Safe([&] {
      const addr pose = rp(actors[i] + 0x3f0 + va::AnimFinalPoseOff);
      if (pose) rigs[i] = rp(pose), bones = rd<int>(pose + 0x14);
    });
    hashes[i] = SkeletonHash(rigs[i], bones);
    if (!hashes[i] || std::none_of(s_frames.begin(), s_frames.end(), [&](const RecordedFrame& frame) {
          return frame.actor[i].skeleton == hashes[i] && int(frame.actor[i].BoneCount()) == bones;
        })) return false;
  }
  WriteLock lock;
  s_actors = actors;
  s_liveSkeleton = rigs;
  s_liveHash = hashes;
  return true;
}

void WrongLevel(const std::string& expected, const std::string& actual) {
  WriteLock lock;
  s_expectedLevel = expected;
  s_currentLevel = actual;
  s_notice = ReplayNotice::WrongLevel;
}

void LoadFile(int index) {
  std::string name;
  {
    ReadLock lock;
    if (size_t(index) >= s_files.size()) { s_notice = ReplayNotice::FileError; return; }
    name = s_files[index];
  }
  const auto path = ClipFolder() / fs::u8path(name);
  std::error_code error;
  const auto size = fs::file_size(path, error);
  if (error || size > LimitBytes + 1024 * 1024) { s_notice = ReplayNotice::FileError; return; }
  auto store = std::make_unique<ReplayStore>();
  store->path = path;
  auto& stream = store->file;
  stream.open(path, std::ios::binary | std::ios::in);
  std::string level;
  uint32_t count{};
  if (!ReadHeader(stream, level, store->version, count)) { s_notice = ReplayNotice::FileError; return; }
  const auto current = LevelCurrentName();
  if (current != level) { WrongLevel(level, current); return; }
  std::vector<ReplayMarker> markers;
  std::vector<RecordedFrame> take;
  std::vector<std::streamoff> offsets;
  take.reserve(count);
  offsets.reserve(count);
  std::array<bool, 2> poses{};
  bool follow = false;
  for (unsigned i = 0; i < count; ++i) {
    const auto offset = stream.tellg();
    RecordedFrame frame;
    if (offset < 0 || !ReadFrame(stream, store->version, frame) ||
        (i ? frame.time <= take.back().time : frame.time != 0)) {
      s_notice = ReplayNotice::FileError;
      return;
    }
    offsets.push_back(offset);
    take.push_back(FrameMetadata(frame));
    const auto control = static_cast<ReplayControl>(frame.control);
    if (markers.empty() || markers.back().actor != control) markers.push_back({frame.time, control});
    for (int i = 0; i < 2; ++i) poses[i] = poses[i] || !frame.actor[i].pose.empty();
    follow = follow || frame.follow.valid;
  }
  if (stream.peek() != std::char_traits<char>::eof() || stream.bad()) {
    s_notice = ReplayNotice::FileError;
    return;
  }
  WriteLock lock;
  s_store = std::move(store);
  s_frames = std::move(take);
  s_offsets = std::move(offsets);
  s_renderIndices = {-1, -1};
  s_propIds = {};
  IndexPhotoAnimations();
  IndexRoomCrossings();
  s_level = std::move(level);
  s_markers = std::move(markers);
  s_hasPose = poses;
  s_hasFollow = follow;
  s_cursor = 0.f;
  s_notice = ReplayNotice::Loaded;
  s_mode = ReplayMode::Ready;
}
}  // namespace

void ReplayRequest(ReplayCommand command) { s_command = static_cast<int>(command); }
void ReplaySave() { s_fileRequest = -3; }
void ReplayLoad(int index) { if (index >= 0) s_fileRequest = index; }
void ReplayRefreshFiles() { s_fileRequest = -2; }
int ReplayLimitSeconds() {
  return std::clamp(int(GetPrivateProfileIntW(L"replay", L"seconds", DefaultLimitSeconds, ReplayConfigPath().c_str())),
                    5, LimitMs / 1000);
}
void ReplaySetLimitSeconds(int seconds) {
  const auto value = std::to_wstring(std::clamp(seconds, 5, LimitMs / 1000));
  WritePrivateProfileStringW(L"replay", L"seconds", value.c_str(), ReplayConfigPath().c_str());
}
std::string ReplayFolderText() { return ClipFolder().u8string(); }
bool ReplaySetFolder(const std::string& utf8) {
  try {
    if (utf8.empty() || utf8.find_first_of("\r\n") != std::string::npos) return false;
    const auto folder = fs::u8path(utf8).lexically_normal();
    if (!folder.is_absolute()) return false;
    const auto path = folder.u8string();
    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring encoded;
    encoded.reserve(path.size() * 2);
    for (const unsigned char byte : path) {
      encoded.push_back(hex[byte >> 4]);
      encoded.push_back(hex[byte & 15]);
    }
    if (!WritePrivateProfileStringW(L"replay", L"directory_utf8", encoded.c_str(), ReplayConfigPath().c_str()))
      return false;
    // The file list must always refer to the current directory.
    {
      WriteLock lock;
      s_files.clear();
    }
    ReplayRefreshFiles();
    return true;
  } catch (const std::exception&) { return false; }
}
void ReplayStorageTick() {
  const int request = s_fileRequest.exchange(-1);
  if (request == -1) return;
  try {
    if (request == -2) RefreshFiles();
    else if (!ReplayRecording() && !ReplayPlaying() && !MpMatchActive()) {
      if (request >= 0) LoadFile(request);
      else if (s_mode == ReplayMode::Ready) {
        s_notice = SaveFile() ? ReplayNotice::Saved : ReplayNotice::FileError;
        RefreshFiles();
      }
    }
  } catch (const std::exception&) { s_notice = ReplayNotice::FileError; }
}
void ReplaySeek(int milliseconds) { s_seek = milliseconds; }
void ReplaySetSpeed(float speed) { s_speed = std::clamp(speed, .25f, 2.f); }
void ReplaySetView(ReplayView view) {
  if (view == ReplayView::Alien || view == ReplayView::AlienFollow) s_alienView = view;
  if (view != ReplayView::Free) s_lastSubject = view;
  s_view = view;
}
void ReplaySwitchSubject() {
  const ReplayView view = s_view.load();
  ReplaySetView(view == ReplayView::Free ? s_lastSubject.load() :
      view == ReplayView::Amanda ? s_alienView.load() : ReplayView::Amanda);
}
void ReplayToggleFreeView() {
  ReplaySetView(s_view == ReplayView::Free ? s_lastSubject.load() : ReplayView::Free);
}
bool ReplayRecording() { return s_mode == ReplayMode::Recording; }
bool ReplayPlaying() {
  const ReplayMode mode = s_mode.load();
  return mode == ReplayMode::Playing || mode == ReplayMode::Paused;
}
bool ReplayFreeView() { return s_renderedView == ReplayView::Free; }

ReplayStatus ReplaySnapshot() {
  ReadLock lock;
  const ReplayMode mode = s_mode.load();
  const int duration = Duration();
  const RecordedFrame* frame = s_frames.empty() ? nullptr :
      mode == ReplayMode::Recording ? &s_frames.back() : &FrameSpan().first;
  return {mode, s_view.load(), s_notice.load(),
      mode == ReplayMode::Recording ? duration : static_cast<int>(s_cursor),
      duration, s_speed.load(), s_hasPose[0], s_hasPose[1], s_hasFollow,
      frame ? frame->actor[0].action : uint8_t(0), frame ? frame->actor[1].action : uint8_t(0),
      s_markers, s_files, s_expectedLevel, s_currentLevel};
}

void ReplayControlTick() {
  const int raw = s_command.exchange(-1);
  if (raw < 0 && !ReplayRecording() && !ReplayPlaying()) return;
  if (ApiNetworkMatchActive()) {
    if (ReplayPlaying()) FinishPlayback();
    if (s_mode == ReplayMode::Recording) {
      WriteLock lock;
      EndRecording(ReplayNotice::Multiplayer);
    }
    if (raw >= 0) s_notice = ReplayNotice::Multiplayer;
    return;
  }
  if (raw < 0) return;
  const auto command = static_cast<ReplayCommand>(raw);
  if (command == ReplayCommand::Stop) {
    if (ReplayPlaying()) FinishPlayback();
    else if (s_mode == ReplayMode::Recording) { WriteLock lock; EndRecording(ReplayNotice::None); }
    return;
  }
  if (command == ReplayCommand::Pause && ReplayPlaying()) {
    WriteLock lock;
    if (s_mode == ReplayMode::Paused && s_cursor >= Duration()) s_seek = 0;
    s_clock = NowMs();
    s_mode = s_mode == ReplayMode::Paused ? ReplayMode::Playing : ReplayMode::Paused;
    return;
  }
  if (command == ReplayCommand::Record && !ReplayPlaying() && s_mode != ReplayMode::Recording) {
    if (!player) FindPlayer();
    auto level = LevelCurrentName();
    const int limit = ReplayLimitSeconds() * 1000;
    if (!player || !npc || player == npc || level.empty()) { s_notice = ReplayNotice::NeedActors; return; }
    std::unique_ptr<ReplayStore> store;
    try { store = StartReplayStore(); }
    catch (const std::exception&) { s_notice = ReplayNotice::FileError; return; }
    if (!store) { s_notice = ReplayNotice::FileError; return; }
    WriteLock lock;
    try {
      const auto frameCount = unsigned(limit / SampleMs + 3);
      s_frames.reserve(frameCount);
      s_offsets.reserve(frameCount);
      s_markers.reserve(frameCount);
    } catch (const std::bad_alloc&) {
      s_notice = ReplayNotice::FileError;
      return;
    }
    s_store = std::move(store);
    s_frames.clear();
    s_roomCrossings.clear();
    s_offsets.clear();
    s_renderIndices = {-1, -1};
    IndexPhotoAnimations();
    s_markers.clear();
    s_actors = {player, npc};
    s_level = std::move(level);
    s_recordRig = {};
    s_npcSlots = {};
    for (auto& prop : s_propPoses) prop.key = 0;
    s_propIds = {};
    s_envPaletteAvailable = ResolveSteam();
    s_hasPose = {};
    s_hasFollow = false;
    s_cursor = s_recordTime = 0.f;
    s_clock = NowMs();
    s_bytes = 0;
    s_takeLimitMs = limit;
    s_recordCounts = {};
    s_seek = -1;
    s_notice = ReplayNotice::None;
    s_mode = ReplayMode::Recording;
    ReplayAudio::StartCapture(s_store->path);
    Log("replay: recording started");
    return;
  }
  if (command != ReplayCommand::Play || s_mode != ReplayMode::Ready) return;
  const auto current = LevelCurrentName();
  if (current != s_level) { WrongLevel(s_level, current); return; }
  if (!s_hasPose[0] || !s_hasPose[1]) { s_notice = ReplayNotice::NeedPoses; return; }
  if (!player || !npc) { s_notice = ReplayNotice::NeedActors; return; }
  if (!MatchRigs()) { s_notice = ReplayNotice::RigMismatch; return; }
  addr playerRig{};
  if (!SafeRead(player + 0x3f0 + 0x328, playerRig) || !playerRig || CamCutsceneActive()) {
    s_notice = ReplayNotice::CameraUnavailable;
    return;
  }
  {
    WriteLock lock;
    s_cursor = 0.f;
    if (!PrepareRenderFrames()) { s_notice = ReplayNotice::FileError; return; }
  }
  s_photoBefore = photo;
  s_photoActorBefore = photoActor;
  ActPhoto(true);
  if (!photo.on) { s_notice = ReplayNotice::CameraUnavailable; return; }
  if (s_mode != ReplayMode::Ready || !SameActors()) {
    if (!s_photoBefore.on) ActPhoto(false);
    photoActor = s_photoActorBefore;
    s_notice = ReplayNotice::SceneChanged;
    return;
  }
  ActFreezeTime(true);
  {
    WriteLock lock;
    s_seek = -1;
    s_cursor = 0.f;
    s_clock = NowMs();
    const auto& first = s_frames.front();
    const ReplayView view = s_view.load();
    const int actor = view == ReplayView::Alien || view == ReplayView::AlienFollow ||
        (view == ReplayView::Free && first.control == static_cast<uint8_t>(ReplayControl::Alien)) ? 1 : 0;
    s_lastSubject = actor ? s_alienView.load() : ReplayView::Amanda;
    SetEye(first.actor[actor].eye, true);
    photo.roll = 0.f;
    RefreshNpcSlots();
    SaveFreeCamera();
    PhotoResetCameraMotion();
    if (view != ReplayView::Free) ApplyView(FrameSpan(), view);
    UpdateReplayRooms(view);
    s_renderedView = view;
    g_keyHitAt[K_SWAP] = g_keyHitAt[K_VIEW] = 0;
    s_notice = ReplayNotice::None;
    s_paletteUses[0] = s_paletteUses[1] = 0;
    s_npcPaletteUses = s_npcPartUses = s_propPaletteUses = s_physicsBoneUses = s_forcedPropUses = 0;
    s_envPaletteAvailable = ResolveSteam();
    s_mode = ReplayMode::Playing;
    ReplayAudio::StartPlayback(s_store->path);
    ReplayAudio::SyncPlayback(0, s_speed.load(), true, true);
  }
  Log("replay: playback started");
}

void ReplayGameFrame() {
  if (s_poseRecording) {
    const ms_t sample = NowMs();
    if (!photo.on || npc != s_poseActor || ReplayPlaying() || ReplayRecording() || sample - s_poseStarted >= 10000) {
      PhotoRecordAnimation(false);
    } else if (sample - s_poseSampled >= 33) {
      WriteLock lock;
      s_poseSampled = sample;
      try {
        RecordedFrame frame;
        frame.time = static_cast<int>(sample - s_poseStarted);
        ReadActor(s_poseActor, true, false, frame.actor[1]);
        if (!frame.actor[1].pose.empty() && !frame.actor[1].hidden) s_photoTake.push_back(std::move(frame));
      } catch (const std::bad_alloc&) {
        s_poseRecording = false;
        s_usePhotoTake = false;
        s_photoTake.clear();
        s_captureFailed = true;
      }
    }
  }
  if (!ReplayRecording() && !ReplayPlaying()) return;
  const ms_t now = NowMs();
  const auto elapsed = now - s_clock;
  s_clock = now;
  const float dt = elapsed >= 0 && elapsed < 250 ? static_cast<float>(elapsed) : 0.f;
  if (ReplayRecording()) {
    try { RecordFrame(float(std::clamp<ms_t>(elapsed, 0, s_takeLimitMs))); }
    catch (const std::bad_alloc&) { WriteLock lock; EndRecording(ReplayNotice::Limit); }
    return;
  }
  if (!SameActors() || !photo.on) { ReplayRequest(ReplayCommand::Stop); return; }
  WriteLock lock;
  RefreshNpcSlots();
  const int seek = s_seek.exchange(-1);
  if (seek >= 0) s_cursor = std::clamp(float(seek), 0.f, float(Duration()));
  else if (s_mode == ReplayMode::Playing) s_cursor = std::min(float(Duration()), s_cursor + dt * s_speed.load());
  if (!PrepareRenderFrames()) {
    s_notice = ReplayNotice::FileError;
    ReplayRequest(ReplayCommand::Stop);
    return;
  }
  const bool moving = s_mode == ReplayMode::Playing;
  if (s_cursor >= Duration()) s_mode = ReplayMode::Paused;
  ReplayAudio::SyncPlayback(int(s_cursor), s_speed.load(), s_mode == ReplayMode::Playing, seek >= 0);
  const ReplayView view = s_view.load();
  const ReplayView previous = s_renderedView.load();
  if (previous == ReplayView::Free && view != ReplayView::Free) SaveFreeCamera();
  if (previous != ReplayView::Free && view == ReplayView::Free) RestoreFreeCamera();
  if (previous != view) PhotoResetCameraMotion();
  if (view != ReplayView::Free) {
    const FreeCamera before{photo.pos, photo.yaw, photo.pitch, photo.roll, photo.fov};
    ApplyView(FrameSpan(), view);
    const float cutDistance = std::hypot(photo.pos.x - before.position.x, photo.pos.y - before.position.y,
                                         photo.pos.z - before.position.z);
    if (previous == view && seek < 0 && moving && s_mode == ReplayMode::Playing && elapsed < 250 && cutDistance < 3.f) {
      const float turn = CameraGain(dt / 1000.f, replayCameraSmoothing.turn);
      const float move = CameraGain(dt / 1000.f, replayCameraSmoothing.movement);
      photo.yaw = CameraAngle(before.yaw, photo.yaw, turn);
      photo.pitch = ReplayPose::Mix(before.pitch, photo.pitch, turn);
      photo.roll = CameraAngle(before.roll, photo.roll, turn);
      photo.pos = {ReplayPose::Mix(before.position.x, photo.pos.x, move), ReplayPose::Mix(before.position.y, photo.pos.y, move),
                   ReplayPose::Mix(before.position.z, photo.pos.z, move)};
      if (photo.fov > 0 && before.fov > 0)
        photo.fov = ReplayPose::Mix(before.fov, photo.fov, CameraGain(dt / 1000.f, replayCameraSmoothing.fov));
    }
  }
  UpdateReplayRooms(view);
  s_renderedView = view;
}

bool PhotoAnimationRecording() { return s_poseRecording.load(); }

PhotoPoseStatus PhotoPoseSnapshot() {
  ReadLock lock;
  return {s_photoAnimations, s_photoFrame, !s_captured.pose.empty(), s_captureFailed, s_poseRecording.load(),
          s_usePhotoTake, s_gazeYaw, s_gazePitch};
}

bool PhotoAssetPending() {
  return s_wantCatalog || s_wantAsset != -2 || s_wantFrame >= 0 || s_wantHands[0] >= 0 || s_wantHands[1] >= 0 ||
      s_wantMouth >= 0 || s_wantPipes >= 0 || s_wantTail >= 0;
}

void PhotoRequestCatalog() { s_wantCatalog = true; }
void PhotoSelectAsset(int index) { s_wantAsset = index; }
void PhotoSetAssetFrame(int frame) { s_wantFrame = frame; }
void PhotoSetHand(int side, int pose) {
  if (side >= 0 && side < 2 && pose >= 0 && pose < int(s_handPoses.size())) s_wantHands[side] = pose;
}

void PhotoSetMouth(int pose) { if (pose >= 0 && pose <= 3) s_wantMouth = pose; }
void PhotoSetPipes(int pose) { if (pose >= 0 && pose <= 3) s_wantPipes = pose; }
void PhotoSetTailPhysics(bool enabled) { s_wantTail = enabled ? 1 : 0; }

PhotoAssetStatus PhotoAssetSnapshot() {
  ReadLock lock;
  return {s_assetIndex, s_assetFrame, s_assetIndex >= 0 ? s_assetClip.frames : 0,
          s_hands[0], s_hands[1], s_mouth, s_pipes, s_physicalTail, s_catalog == AssetCatalog::Ready, s_catalog == AssetCatalog::Failed || s_assetFailed};
}

static bool OpenPhotoCatalog() {
  wchar_t exe[MAX_PATH]{};
  const DWORD size = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (!size || size >= MAX_PATH) return false;
  const auto archive = std::filesystem::path(exe).parent_path() / L"DATA" / L"GLOBAL" / L"ANIMATION.PAK";
  if (!PhotoAnimationLibrary::Open(archive)) return false;
  uint32_t hash = 2166136261u ^ PhotoAnimationLibrary::BoneCount;
  for (const int16_t parent : PhotoAnimationLibrary::RigParents()) hash = (hash ^ uint16_t(parent)) * 16777619u;
  s_assetRigHash = hash ? hash : 1;
  Log("photo assets: %u Alien clips", unsigned(PhotoAnimationLibrary::Catalog().size()));
  return true;
}

static void ClearAssetSelection() {
  s_wantAsset = -2;
  s_wantFrame = -1;
  s_assetIndex = -1;
  s_assetFrame = 0;
  s_assetFailed = false;
  UpdatePhotoPoseActive();
}

static bool EvaluatePhotoAsset(const PhotoAnimationLibrary::Clip& clip, int frame) {
  using namespace PhotoAnimationLibrary;
  if (clip.additive && !s_assetIdleReady) {
    Clip base;
    if (!Load(FindClip("idle_biped"), base) || !Sample(base, 0, s_assetIdle)) return false;
    s_assetIdleReady = true;
  }
  Pose local;
  if (!Sample(clip, frame, local, clip.additive ? &s_assetIdle : nullptr)) return false;
  PhotoAnimationLibrary::ToModel(local, s_assetModel);
  return true;
}

static bool ReadPhotoPart(std::string_view name, PhotoAnimationLibrary::Pose& pose) {
  using namespace PhotoAnimationLibrary;
  Clip clip;
  return Load(FindClip(name), clip) && Sample(clip, clip.frames - 1, pose);
}

void PhotoAssetTick() {
  if (!PhotoAssetPending()) return;
  WriteLock lock;
  const bool wantCatalog = s_wantCatalog.exchange(false);
  const int index = s_wantAsset.exchange(-2);
  const int frame = s_wantFrame.exchange(-1);
  const int hands[2]{s_wantHands[0].exchange(-1), s_wantHands[1].exchange(-1)};
  const int mouth = s_wantMouth.exchange(-1), pipes = s_wantPipes.exchange(-1), tail = s_wantTail.exchange(-1);
  try {
    if (wantCatalog && s_catalog == AssetCatalog::Unloaded) {
      s_catalog = OpenPhotoCatalog() ? AssetCatalog::Ready : AssetCatalog::Failed;
      if (s_catalog == AssetCatalog::Failed) Log("photo assets: game animation catalogue unavailable");
    }
    if (!photo.on || !npc || ReplayPlaying() || MpMatchActive() || s_catalog != AssetCatalog::Ready) return;
    if (index == -1) {
      ClearAssetSelection();
    } else if (index >= 0 && index < int(PhotoAnimationLibrary::Catalog().size())) {
      PhotoAnimationLibrary::Clip clip;
      s_assetFailed = !PhotoAnimationLibrary::Load(index, clip) || !EvaluatePhotoAsset(clip, 0);
      const auto& entry = PhotoAnimationLibrary::Catalog()[index];
      if (!s_assetFailed) {
        s_assetIndex = index;
        s_assetFrame = 0;
        s_assetClip = std::move(clip);
        s_photoFrame = -1;
        s_captured = {};
        s_captureFailed = false;
        Log("photo assets: selected %s (%d frames)", entry.name.c_str(), s_assetClip.frames);
      } else {
        Log("photo assets: could not sample %s", entry.name.c_str());
      }
    } else if (frame >= 0 && s_assetIndex >= 0 && frame != s_assetFrame) {
      const int desired = std::min(frame, s_assetClip.frames - 1);
      s_assetFailed = !EvaluatePhotoAsset(s_assetClip, desired);
      if (!s_assetFailed) s_assetFrame = desired;
      else Log("photo assets: could not sample frame %d", desired + 1);
    }
    if (hands[0] >= 0 || hands[1] >= 0 || mouth >= 0 || pipes >= 0) s_assetFailed = false;
    for (int side = 0; side < 2; ++side) {
      const int pose = hands[side];
      if (pose < 0 || pose == s_hands[side]) continue;
      if (pose > 0 && !s_haveHand[pose]) {
        PhotoAnimationLibrary::Clip clip;
        if (!PhotoAnimationLibrary::Load(PhotoAnimationLibrary::HandClip(pose), clip) ||
            !PhotoAnimationLibrary::Sample(clip, 1, s_handPoses[pose])) {
          s_assetFailed = true;
          Log("photo assets: could not sample hand pose %d", pose);
          continue;
        }
        s_haveHand[pose] = true;
      }
      s_hands[side] = pose;
    }
    if (mouth > 0 && !s_haveMouth) {
      s_haveMouth = ReadPhotoPart("pose_head_mouth_closed", s_mouthClosed) &&
                   ReadPhotoPart("pose_head_mouth_open", s_mouthOpen);
      if (!s_haveMouth) { s_assetFailed = true; Log("photo assets: mouth poses unavailable"); }
    }
    if (mouth == 0 || (mouth > 0 && s_haveMouth)) s_mouth = mouth;
    if (pipes > 1 && !s_havePipes) {
      s_havePipes = ReadPhotoPart("additive_looking_around_fin_pipes", s_pipesPose);
      if (!s_havePipes) { s_assetFailed = true; Log("photo assets: dorsal pipe pose unavailable"); }
    }
    if (pipes == 0 || pipes == 1 || (pipes > 1 && s_havePipes)) s_pipes = pipes;
    if (tail >= 0) s_physicalTail = tail == 1;
    if (mouth >= 0 || pipes >= 0 || tail >= 0)
      Log("photo assets: mouth %d, dorsal pipes %d, live tail %d", s_mouth, s_pipes, s_physicalTail);
    UpdatePhotoPoseActive();
  } catch (const std::exception&) {
    if (s_catalog == AssetCatalog::Unloaded) s_catalog = AssetCatalog::Failed;
    s_assetFailed = true;
    Log("photo assets: animation data exception");
  }
}

void PhotoSelectFrame(int frame) {
  WriteLock lock;
  const auto& frames = PhotoFrames();
  if (frame >= 0 && (s_poseRecording || (!s_usePhotoTake && s_mode != ReplayMode::Ready) ||
      frame >= int(frames.size()) || !frames[frame].actor[1].BoneCount() || frames[frame].actor[1].hidden)) return;
  RecordedFrame selected;
  if (frame >= 0 && !s_usePhotoTake && (!s_store || !s_store->ReadAt(s_offsets[frame], selected))) {
    s_captureFailed = true;
    return;
  }
  ClearAssetSelection();
  s_photoFrame = frame;
  s_replayPhotoPose = std::move(selected.actor[1]);
  s_captured = {};
  s_captureFailed = false;
  UpdatePhotoPoseActive();
}

void PhotoCapturePose() {
  if (!photo.on || !npc || ReplayPlaying() || MpMatchActive()) return;
  WriteLock lock;
  ActorFrame frame;
  try { ReadActor(npc, true, false, frame); }
  catch (const std::bad_alloc&) { s_captureFailed = true; return; }
  s_captureFailed = frame.pose.empty() || frame.hidden;
  if (s_captureFailed) return;
  ClearAssetSelection();
  s_captured = std::move(frame);
  s_capturedActor = npc;
  s_photoFrame = -1;
  UpdatePhotoPoseActive();
}

void PhotoRecordAnimation(bool start) {
  if (start && (!photo.on || !npc || ReplayPlaying() || ReplayRecording() || MpMatchActive())) return;
  WriteLock lock;
  if (start == s_poseRecording) return;
  s_poseRecording = start;
  if (start) {
    ClearAssetSelection();
    s_poseActor = npc;
    s_poseStarted = NowMs();
    s_poseSampled = s_poseStarted - 33;
    s_photoTake.clear();
    s_usePhotoTake = true;
    s_captured = {};
    Log("photo: Alien animation recording started");
  } else {
    Log("photo: Alien animation recording ended (%u frames)", unsigned(s_photoTake.size()));
    s_captureFailed = s_photoTake.empty();
    s_usePhotoTake = !s_captureFailed;
  }
  IndexPhotoAnimations();
  if (!start && s_usePhotoTake) {
    s_photoFrame = s_photoAnimations.front().first;
    UpdatePhotoPoseActive();
  }
}

void PhotoUseReplayAnimations() {
  WriteLock lock;
  if (s_poseRecording) return;
  ClearAssetSelection();
  s_usePhotoTake = !s_usePhotoTake && !s_photoTake.empty();
  IndexPhotoAnimations();
}

void PhotoSetGaze(float yaw, float pitch) {
  WriteLock lock;
  s_gazeYaw = std::clamp(yaw, -70.f, 70.f);
  s_gazePitch = std::clamp(pitch, -40.f, 40.f);
  UpdatePhotoPoseActive();
}

static void PreviewGaze(Bone* output, addr skeleton, int count) {
  constexpr int neck = 85;
  if (count != 127 || (!s_gazeYaw && !s_gazePitch)) return;
  Safe([&] {
    const addr parents = rp(skeleton + 0xc);
    if (!parents || rd<int>(skeleton + 0x1c) != count || rd<int16_t>(parents + 2 * neck) != 55 ||
        rd<int16_t>(parents + 2 * (neck + 1)) != neck) return;
    const float pitch = -s_gazePitch * kPi / 360.f;
    const Q turn = QMul(Yaw(s_gazeYaw * kPi / 180.f), {std::sin(pitch), 0, 0, std::cos(pitch)});
    const Bone& pivot = output[neck];
    const float origin[]{pivot.translation[0], pivot.translation[1], pivot.translation[2]};
    bool branch[127]{};
    for (int i = neck; i < count; ++i) {
      const int parent = rd<int16_t>(parents + 2 * i);
      branch[i] = i == neck || (parent >= neck && parent < i && branch[parent]);
      if (!branch[i]) continue;
      auto& bone = output[i];
      const float relative[]{bone.translation[0] - origin[0], bone.translation[1] - origin[1],
                             bone.translation[2] - origin[2]};
      QRot(turn, relative, bone.translation);
      for (int axis = 0; axis < 3; ++axis) bone.translation[axis] += origin[axis];
      bone.rotation = QNorm(QMul(turn, bone.rotation));
    }
  });
}

static bool PhotoPosePalette(Invocation& inv) {
  if (!g_photoOn || !s_photoPoseActive || !inv.args[0]) return false;
  const addr character = npc;
  if (!character) return false;
  const int count = int(inv.args[1]);
  if (count <= 0 || count > MaxBones) return false;
  const addr anim = character + 0x3f0;
  addr skeleton{};
  if (!Safe([&] {
    const addr pose = rp(anim + va::AnimFinalPoseOff);
    if (pose && rp(pose + 0x10) == inv.args[0] && rd<int>(pose + 0x14) == count) skeleton = rp(pose);
  }) || !skeleton) return false;
  ReadLock lock;
  if (!g_photoOn || ReplayPlaying() || npc != character) return false;
  const auto& frames = PhotoFrames();
  const ActorFrame* chosen = s_photoFrame >= 0 && s_photoFrame < int(frames.size()) &&
      (s_usePhotoTake || s_mode == ReplayMode::Ready)
      ? (s_usePhotoTake ? &frames[s_photoFrame].actor[1] : &s_replayPhotoPose)
      : character == s_capturedActor && !s_captured.pose.empty() ? &s_captured : nullptr;
  const auto* live = reinterpret_cast<const Bone*>(inv.args[0]);
  const Bone* source = live;
  uint32_t rig = 0;
  if (chosen || s_assetIndex >= 0 || s_hands[0] || s_hands[1] || s_mouth || s_pipes)
    rig = SkeletonHash(skeleton, count);
  if (chosen && int(chosen->pose.size()) == count && chosen->skeleton == rig)
    source = chosen->pose.data();
  const bool nativeRig = count == PhotoAnimationLibrary::BoneCount && rig && rig == s_assetRigHash;
  if (nativeRig && s_assetIndex >= 0) source = s_assetModel.data();
  const bool liveTail = s_physicalTail && nativeRig && source != live;
  const bool parts = nativeRig && (s_hands[0] || s_hands[1] || s_mouth || s_pipes || liveTail);
  if (source == live && !parts && ((!s_gazeYaw && !s_gazePitch) || count != 127)) return false;
  Bone* output = PaletteOutput();
  if (!Safe([&] { std::memcpy(output, source, sizeof(Bone) * count); })) return false;
  if (parts) {
    using namespace PhotoAnimationLibrary;
    Pose local, model;
    ToLocal(output, local);
    for (int side = 0; side < 2; ++side) {
      const int pose = s_hands[side];
      if (pose) PhotoAnimationLibrary::SetHand(local, s_handPoses[pose], side == 1);
    }
    if (s_mouth) SetMouth(local, s_mouthClosed, s_mouthOpen, (s_mouth - 1) * .5f);
    if (s_pipes) {
      constexpr float amount[]{0.f, 0.f, 1.f, -.65f};
      SetPipes(local, s_pipes == 1 ? RestPose() : s_pipesPose, amount[s_pipes]);
    }
    if (liveTail) {
      // Rebase the engine's tail on the displayed hips, preserving its physical bends.
      const auto original = local;
      if (!Safe([&] { UseLiveTail(local, live); })) local = original;
    }
    PhotoAnimationLibrary::ToModel(local, model);
    std::copy(model.begin(), model.end(), output);
  }
  PreviewGaze(output, skeleton, count);
  inv.args[0] = reinterpret_cast<addr>(output);
  return true;
}

// Steam SkinPalette call sites. The character caller keeps the controller in ESI
// and the multipart index in EBX; ECX is the model for that particular part.
constexpr addr CharacterSinglePalette = 0x006a51dd, CharacterPartPalette = 0x006a536f;
constexpr addr EnvPaletteLinked = 0x006ac799, EnvPaletteAnimated = 0x006ace4a;
constexpr addr EnvPaletteRefresh = 0x0068ee07, EnvPaletteTransform = 0x0069379e, EnvPaletteCreated = 0x006a8cdb;
constexpr addr EnvAnimationUpdate = 0x006ac650;
constexpr addr MatrixToQsTransform = 0x00a8eaa0, EnvPhysicsBoneReturn = 0x006acbca;
thread_local addr s_replayedPhysicsModel{};
thread_local addr s_environmentPaletteUpdated{};

struct PaletteSample {
  uint64_t key{}, legacyKey{}, oldPartKey{};
  addr asset{};
  Transform world;
};

bool ReadModelWorld(addr model, float (&matrix)[12], Transform& world) {
  if (!Safe([&] { std::memcpy(matrix, reinterpret_cast<const void*>(model + 0x10), sizeof matrix); }))
    return false;
  for (float value : matrix) if (!std::isfinite(value) || std::fabs(value) > 100000.f) return false;
  for (int row = 0; row < 3; ++row) {
    const auto* axis = matrix + row * 4;
    const float length = std::hypot(axis[0], axis[1], axis[2]);
    if (length < .5f || length > 2.f) return false;
  }
  const float rows[]{
      matrix[0], matrix[4], matrix[8], 0.f,
      matrix[1], matrix[5], matrix[9], 0.f,
      matrix[2], matrix[6], matrix[10], 0.f,
      matrix[3], matrix[7], matrix[11], 1.f};
  world.rotation = QFromRowMatrix(rows);
  std::copy_n(rows + 12, 3, world.position);
  return true;
}

PaletteSample EnvironmentPalette(addr model, int count) {
  PaletteSample sample;
  float matrix[12]{};
  if (!ReadModelWorld(model, matrix, sample.world) ||
      !SafeRead(model + 0xb4, sample.asset) || !sample.asset) return {};
  uint64_t hash = 14695981039346656037ull ^ unsigned(count);
  for (float value : matrix) {
    const auto quantized = static_cast<int>(std::lround(value * 100.f));
    hash = (hash ^ uint32_t(quantized)) * 1099511628211ull;
  }
  sample.legacyKey = hash ? hash : 1;
  sample.key = (hash & ~NpcPaletteBit);
  if (!sample.key) sample.key = 1;
  return sample;
}

PaletteSample ScenePalette(const Invocation& inv, int count) {
  PaletteSample sample;
  if (!s_envPaletteAvailable || count <= 0 || count > MaxBones) return sample;
  const bool multipart = inv.ra == VA(CharacterPartPalette);
  const bool character = multipart || inv.ra == VA(CharacterSinglePalette);
  const bool environment = inv.ra == VA(EnvPaletteAnimated) || inv.ra == VA(EnvPaletteLinked) ||
      inv.ra == VA(EnvPaletteRefresh) || inv.ra == VA(EnvPaletteTransform) || inv.ra == VA(EnvPaletteCreated);
  if (!character && (!environment || count > MaxPropBones)) return sample;

  if (character) {
    float matrix[12]{};
    const unsigned part = multipart ? inv.cpu->ebx : 6;
    if (multipart && part >= 6) return sample;
    for (unsigned i = 0; i < s_npcSlots.size(); ++i) {
      const auto& slot = s_npcSlots[i];
      if (!slot.character || slot.character + 0x3f0 != inv.cpu->esi) continue;
      addr model{};
      const addr field = multipart ? 0x3e4 + part * 12 : 0x3d8;
      if (!SafeRead(inv.cpu->esi + field, model) || model != inv.ecx ||
          !ReadModelWorld(inv.ecx, matrix, sample.world)) return {};
      const auto identity = NpcPaletteBit | (uint64_t(slot.name) << 20) | (uint64_t(i) << 12) | unsigned(count);
      sample.oldPartKey = identity | (uint64_t(part) << 9);
      // FUN_006A5040 supplies the same array to every multipart slot except 3.
      sample.key = identity | (uint64_t(multipart && part != 3 ? 0 : part) << 9);
      return sample;
    }
    return sample;
  }

  return EnvironmentPalette(inv.ecx, count);
}

void KeepEnvironmentIdentity(addr model, int count, PaletteSample& sample) {
  auto id = std::find_if(s_propIds.begin(), s_propIds.end(), [&](const auto& entry) {
    return entry.model == model && entry.count == count;
  });
  if (id == s_propIds.end())
    id = std::find_if(s_propIds.begin(), s_propIds.end(), [](const auto& entry) { return !entry.model; });
  if (id == s_propIds.end()) return;
  if (!id->model || id->asset != sample.asset) *id = {model, sample.asset, count, sample.key};
  sample.key = id->key;
}

void MatchEnvironmentIdentity(addr model, int count, PaletteSample& sample) {
  const auto id = std::find_if(s_propIds.begin(), s_propIds.end(), [&](const auto& entry) {
    return entry.model == model && entry.asset == sample.asset && entry.count == count;
  });
  if (id != s_propIds.end()) sample.key = id->key;
}

bool NearbyEnvironment(const Transform& world) {
  const auto inRange = [&](addr character) {
    V3 root{};
    const auto* p = world.position;
    return character && Safe([&] { root = rv3(character + 0x70); }) &&
        std::hypot(root.x - p[0], root.y - p[1], root.z - p[2]) < 32.f;
  };
  return inRange(player) || inRange(npc);
}

LivePropPose* LiveScenePose(const PaletteSample& sample, int count, bool physics) {
  auto found = std::find_if(s_propPoses.begin(), s_propPoses.end(), [&](const auto& p) {
    return p.key == sample.key && p.physics == physics;
  });
  const bool isNew = found == s_propPoses.end();
  if (isNew) {
    found = std::find_if(s_propPoses.begin(), s_propPoses.end(), [](const auto& p) { return !p.key; });
    if (found == s_propPoses.end()) {
      const auto rank = [](const auto& p) { return p.physics ? 2 : p.key & NpcPaletteBit ? 1 : 0; };
      found = std::min_element(s_propPoses.begin(), s_propPoses.end(), [&](const auto& a, const auto& b) {
        if (rank(a) != rank(b)) return rank(a) < rank(b);
        return a.seen < b.seen;
      });
      if (!physics && (found->physics || (sample.asset && (found->key & NpcPaletteBit)))) return nullptr;
    }
  }
  if (physics && (isNew || found->count != count)) std::fill_n(found->pose.begin(), count, Bone{});
  found->key = sample.key;
  found->seen = NowMs();
  found->count = count;
  found->world = sample.world;
  found->physics = physics;
  return &*found;
}

const PropFrame* FindScenePose(const RecordedFrame& frame, const PaletteSample& sample, int count, bool physics) {
  auto it = std::find_if(frame.props.begin(), frame.props.end(), [&](const auto& p) {
    return p.physics == physics && p.key == (p.hasWorld ? sample.key : sample.legacyKey) && int(p.pose.size()) == count;
  });
  if (it == frame.props.end() && sample.oldPartKey && sample.oldPartKey != sample.key)
    it = std::find_if(frame.props.begin(), frame.props.end(), [&](const auto& p) {
      return !p.physics && p.key == sample.oldPartKey && int(p.pose.size()) == count;
    });
  return it == frame.props.end() ? nullptr : &*it;
}

void GatherProp(const Invocation& inv, int count) {
  if (!inv.args[0] || !s_envPaletteAvailable ||
      (inv.ra != VA(CharacterPartPalette) && inv.ra != VA(CharacterSinglePalette) &&
       inv.ra != VA(EnvPaletteLinked) && inv.ra != VA(EnvPaletteAnimated) && inv.ra != VA(EnvPaletteRefresh) &&
       inv.ra != VA(EnvPaletteTransform) && inv.ra != VA(EnvPaletteCreated))) return;
  WriteLock lock;
  if (!ReplayRecording()) return;
  auto sample = ScenePalette(inv, count);
  if (!sample.key) return;
  if (sample.asset) {
    if (!NearbyEnvironment(sample.world)) return;
    KeepEnvironmentIdentity(inv.ecx, count, sample);
  }
  std::array<Bone, MaxBones> pose;
  if (!Safe([&] { std::memcpy(pose.data(), reinterpret_cast<const void*>(inv.args[0]), sizeof(Bone) * count); }))
    return;
  if (auto* live = LiveScenePose(sample, count, false)) {
    std::copy_n(pose.begin(), count, live->pose.begin());
    if (sample.asset) s_environmentPaletteUpdated = inv.ecx;
  }
}

bool ApplyProp(const Span& span, Invocation& inv, int count) {
  if (span.first.props.empty() && span.second.props.empty()) return false;
  auto sample = ScenePalette(inv, count);
  if (!sample.key) return false;
  if (sample.asset) MatchEnvironmentIdentity(inv.ecx, count, sample);
  const auto* a = FindScenePose(span.first, sample, count, false);
  const auto* b = FindScenePose(span.second, sample, count, false);
  if (!a && !b) return false;
  if (!a) a = b;
  if (!b) b = a;
  Bone* output = PaletteOutput();
  if (a->hasWorld && b->hasWorld) {
    const float blend = ReplayPose::ContinuousBlend(a->world, b->world, span.blend);
    ReplayPose::Rebase(output, a->pose.data(), b->pose.data(), count, blend,
                       ReplayPose::Blend(a->world, b->world, blend), sample.world, false);
  } else {
    for (int i = 0; i < count; ++i) {
      output[i] = a->pose[i];
      output[i].rotation = QNlerp(a->pose[i].rotation, b->pose[i].rotation, span.blend);
      for (int k = 0; k < 4; ++k) {
        output[i].translation[k] = ReplayPose::Mix(a->pose[i].translation[k], b->pose[i].translation[k], span.blend);
        output[i].scale[k] = ReplayPose::Mix(a->pose[i].scale[k], b->pose[i].scale[k], span.blend);
      }
    }
  }
  inv.args[0] = reinterpret_cast<addr>(output);
  if (sample.key & NpcPaletteBit) ++s_npcPartUses;
  else {
    ++s_propPaletteUses;
    s_environmentPaletteUpdated = inv.ecx;
  }
  return true;
}

struct PhysicsBoneCall { addr model; unsigned bone; };

void OnEnvBoneEnter(Invocation& inv) {
  if (inv.ra != VA(EnvPhysicsBoneReturn) || !s_envPaletteAvailable ||
      (!ReplayRecording() && !ReplayPlaying())) return;
  const PhysicsBoneCall call{inv.cpu->esi, inv.cpu->ebx};
  std::memcpy(inv.text, &call, sizeof call);
}

bool ReadEnvironmentBoneCount(const Invocation& inv, const PhysicsBoneCall& call, int& count) {
  addr matrices{};
  return call.bone < MaxPropBones && SafeRead(call.model + 0xf0, count) &&
      count > int(call.bone) && count <= MaxPropBones &&
      SafeRead(call.model + 0x104, matrices) && matrices && inv.arg[0] == matrices + call.bone * 0x40;
}

void OnEnvBoneLeave(Invocation& inv) {
  PhysicsBoneCall call{};
  std::memcpy(&call, inv.text, sizeof call);
  if (inv.ra != VA(EnvPhysicsBoneReturn) || !call.model || !inv.ecx) return;
  int count{};
  if (!ReadEnvironmentBoneCount(inv, call, count)) return;
  auto sample = EnvironmentPalette(call.model, count);
  if (!sample.key) return;
  if (ReplayRecording()) {
    if (!NearbyEnvironment(sample.world)) return;
    Bone bone{};
    if (!Safe([&] { std::memcpy(&bone, reinterpret_cast<const void*>(inv.ecx), sizeof bone); }))
      return;
    WriteLock lock;
    if (!ReplayRecording()) return;
    KeepEnvironmentIdentity(call.model, count, sample);
    if (auto* live = LiveScenePose(sample, count, true)) live->pose[call.bone] = bone;
    return;
  }
  if (!ReplayPlaying()) return;
  ReadLock lock;
  if (!ReplayPlaying() || s_frames.empty()) return;
  MatchEnvironmentIdentity(call.model, count, sample);
  const auto span = RenderSpan();
  const auto* first = FindScenePose(span.first, sample, count, true);
  const auto* second = FindScenePose(span.second, sample, count, true);
  const auto boneAt = [&](const PropFrame* frame) -> const Bone* {
    if (!frame) return nullptr;
    const Bone& bone = frame->pose[call.bone];
    const auto& q = bone.rotation;
    // A zero quaternion marks an index that the native physics mask skipped.
    return q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w > .5f ? &bone : nullptr;
  };
  const Bone* a = boneAt(first);
  const Bone* b = boneAt(second);
  if (!a && !b) return;
  if (!a) a = b;
  if (!b) b = a;
  Bone result = *a;
  result.rotation = QNlerp(a->rotation, b->rotation, span.blend);
  for (int axis = 0; axis < 3; ++axis) {
    result.translation[axis] = ReplayPose::Mix(a->translation[axis], b->translation[axis], span.blend);
    result.scale[axis] = ReplayPose::Mix(a->scale[axis], b->scale[axis], span.blend);
  }
  // The output is the game's temporary converted bone, not its source Havok matrix.
  if (Safe([&] { std::memcpy(reinterpret_cast<void*>(inv.ecx), &result, sizeof result); })) {
    s_replayedPhysicsModel = call.model;
    ++s_physicsBoneUses;
  }
}

void OnEnvUpdateEnter(Invocation&) { s_environmentPaletteUpdated = 0; }

void OnEnvUpdateLeave(Invocation& inv) {
  const bool recording = ReplayRecording(), playing = ReplayPlaying();
  if ((!recording && !playing && !s_pendingPropRestores) || !s_envPaletteAvailable ||
      !inv.ecx || s_environmentPaletteUpdated == inv.ecx) return;
  uintptr_t rig{}, array{};
  int count{};
  if (!Safe([&] {
        if ((rd<uint32_t>(inv.ecx + 0x11c) & 0x600) != 0x400) return;
        rig = rp(inv.ecx + 0xb4);
        // Cached output returned by FUN_00BBA260 once its model-space pose is valid.
        if (!rig || !rd<uint8_t>(rig + 0x28)) return;
        array = rp(rig + 0x10);
        count = rd<int>(rig + 0x14);
      }) || !array || count <= 0 || count > MaxPropBones) return;
  if (recording) {
    uint32_t args[]{uint32_t(array), uint32_t(count)};
    Invocation cached{};
    cached.ecx = inv.ecx;
    cached.ra = VA(EnvPaletteRefresh);
    cached.args = args;
    GatherProp(cached, count);
  }
  if (recording && !s_pendingPropRestores) return;

  using SkinPaletteFn = void(__thiscall*)(addr, addr, int);
  addr output{};
  bool forced = false;
  {
    WriteLock lock;
    auto entry = std::find_if(s_forcedProps.begin(), s_forcedProps.end(), [&](const auto& p) {
      return p.model == inv.ecx;
    });
    if (!ReplayPlaying()) {
      if (entry == s_forcedProps.end()) return;
      if (entry->rig == rig) output = array;
      *entry = {};
      --s_pendingPropRestores;
    } else {
      if (s_frames.empty()) return;
      if (entry == s_forcedProps.end())
        entry = std::find_if(s_forcedProps.begin(), s_forcedProps.end(), [](const auto& p) { return !p.model; });
      if (entry == s_forcedProps.end()) return;
      uint32_t args[]{uint32_t(array), uint32_t(count)};
      Invocation refresh{};
      refresh.ecx = inv.ecx;
      refresh.ra = VA(EnvPaletteRefresh);
      refresh.args = args;
      if (ApplyProp(RenderSpan(), refresh, count)) {
        if (!entry->model) ++s_pendingPropRestores;
        *entry = {inv.ecx, rig};
        output = args[0];
        forced = true;
      }
    }
  }
  // Native rendering can take engine locks. Never enter it with the replay lock held.
  if (output && Safe([&] { Fn<SkinPaletteFn>(va::SkinPalette)(inv.ecx, output, count); }) && forced)
    ++s_forcedPropUses;
}

void InstallReplayScene() {
  if (!ResolveSteam()) return;
  const bool installed = Interceptor::Attach(VA(MatrixToQsTransform), OnEnvBoneEnter, OnEnvBoneLeave, false);
  Log("replay: physics prop conversion hook %s", installed ? "ready" : "unavailable");
  const bool refresh = Interceptor::Attach(VA(EnvAnimationUpdate), OnEnvUpdateEnter, OnEnvUpdateLeave, false);
  Log("replay: idle environment palette hook %s", refresh ? "ready" : "unavailable");
  Interceptor::Attach(VA(0x009456c0), nullptr, [](Invocation& inv) {
    if (!ReplayPlaying() || inv.ra != VA(0x0074cdac) || !inv.ecx) return;
    Safe([&] {
      const addr manager = rp(VA(va::PovManager));
      const addr pov = manager ? rp(manager + 0x8c) : 0;
      if (!pov || rd<uint8_t>(pov + 0x34a) != inv.arg[0]) return;
      using SeenZone = void(__thiscall*)(addr, uint32_t, uint32_t);
      for (const auto& slot : s_visibleReplayRooms) {
        const uint32_t room = slot.load();
        if (room != NoRoom && room != inv.arg[1])
          Fn<SeenZone>(0x009456c0)(inv.ecx, inv.arg[0], room);
      }
    });
  }, false);
}

bool ReplayPalette(Invocation& inv) {
  if (!ReplayPlaying()) {
    if (ReplayRecording()) GatherProp(inv, int(inv.args[1]));
    return PhotoPosePalette(inv);
  }
  if (inv.ra == VA(EnvPaletteLinked) && inv.ecx == s_replayedPhysicsModel) {
    s_replayedPhysicsModel = 0;
    s_environmentPaletteUpdated = inv.ecx;
    return true;  // The native physics branch already built this palette from recorded inputs.
  }
  if (!inv.args[0]) return false;
  const int count = int(inv.args[1]);
  if (count <= 0 || count > MaxBones) return false;
  ReadLock lock;
  if (!ReplayPlaying() || s_frames.empty()) return false;
  int actor = -1;
  addr skeleton{};
  addr anim{};
  for (int i = 0; i < 2; ++i) {
    if (!s_actors[i]) continue;
    const addr candidate = s_actors[i] + 0x3f0;
    bool found = false;
    Safe([&] {
      const addr pose = rp(candidate + va::AnimFinalPoseOff);
      if (pose && rp(pose + 0x10) == inv.args[0]) {
        skeleton = rp(pose);
        found = true;
      }
    });
    if (found) { actor = i; anim = candidate; break; }
  }
  const auto span = RenderSpan();
  if (actor < 0) {
    if (ApplyProp(span, inv, count)) return true;
    if (span.first.npcs.empty() && span.second.npcs.empty()) return false;
    for (int i = 0; i < MaxNpcSlots; ++i) {
      const auto& slot = s_npcSlots[i];
      if (!slot.character) continue;
      const addr candidate = slot.character + 0x3f0;
      addr liveRig{}, array{};
      bool matchingModel = false;
      if (!Safe([&] {
            const addr livePose = rp(candidate + va::AnimFinalPoseOff);
            if (livePose) { array = rp(livePose + 0x10); liveRig = rp(livePose); }
            if (array == inv.args[0]) return;
            matchingModel = rp(candidate + 0x3d8) == inv.ecx;
            if (rd<uint8_t>(candidate + 0x3cd)) {
              for (unsigned part = 0; !matchingModel && part < 6; ++part) {
                // Part 3 is remapped to a different skeleton by the native renderer.
                if (part != 3) matchingModel = rp(candidate + 0x3e4 + part * 12) == inv.ecx;
              }
            }
          }) || (array != inv.args[0] && !matchingModel)) continue;
      const uint32_t hash = SkeletonHash(liveRig, count);
      if (!hash) return false;
      const auto find = [&](const RecordedFrame& frame) -> const NpcFrame* {
        const NpcFrame* unique = nullptr;
        unsigned matches{};
        for (const auto& sample : frame.npcs) {
          if (sample.name != slot.name || sample.skeleton != hash || int(sample.pose.size()) != count) continue;
          if (sample.slot == i) return &sample;
          unique = &sample;
          ++matches;
        }
        return matches == 1 ? unique : nullptr;
      };
      const auto* a = find(span.first);
      const auto* b = find(span.second);
      if (!a && !b) return false;
      if (!a) a = b;
      if (!b) b = a;
      Transform live;
      if (!ReadWorld(candidate, live)) return false;
      const float blend = ReplayPose::ContinuousBlend(a->world, b->world, span.blend);
      Bone* output = PaletteOutput();
      ReplayPose::Rebase(output, a->pose.data(), b->pose.data(), count, blend,
                         ReplayPose::Blend(a->world, b->world, blend), live, false);
      inv.args[0] = reinterpret_cast<addr>(output);
      ++s_npcPaletteUses;
      return true;
    }
    return false;
  }
  if (!skeleton || skeleton != s_liveSkeleton[actor]) return false;
  const auto& first = span.first.actor[actor];
  const auto& second = span.second.actor[actor];
  const auto matches = [&](const ActorFrame& frame) {
    return frame.skeleton == s_liveHash[actor] && int(frame.pose.size()) == count;
  };
  if (!matches(first) && !matches(second)) return false;
  const auto& a = matches(first) ? first : second;
  const auto& b = matches(second) ? second : first;
  const ReplayView view = s_renderedView.load();
  const bool hide = (span.blend < .5f ? a.hidden : b.hidden) ||
      (actor == 0 && view == ReplayView::Amanda) || (actor == 1 && view == ReplayView::Alien);
  Transform live;
  if (!ReadWorld(anim, live)) return false;
  const float blend = ReplayPose::ContinuousBlend(a.world, b.world, span.blend);
  const Transform recorded = ReplayPose::Blend(a.world, b.world, blend);
  Bone* output = PaletteOutput();
  // Give the palette builder our private pose. The live animation, character transform and physics stay intact.
  ReplayPose::Rebase(output, a.pose.data(), b.pose.data(), count, blend, recorded, live, hide);
  inv.args[0] = reinterpret_cast<addr>(output);
  s_paletteUses[actor].fetch_add(1, std::memory_order_relaxed);
  return true;
}

void ReplayReset() {
  ReplayAudio::StopPlayback();
  ReplayAudio::StopCapture();
  WriteLock lock;
  s_captured = {};
  s_photoTake.clear();
  s_poseRecording = false;
  s_usePhotoTake = false;
  s_capturedActor = 0;
  s_captureFailed = false;
  s_gazeYaw = s_gazePitch = 0;
  s_hands = {};
  s_wantHands[0] = s_wantHands[1] = -1;
  s_mouth = s_pipes = 0;
  s_physicalTail = false;
  s_wantMouth = s_wantPipes = s_wantTail = -1;
  ClearAssetSelection();
  s_assetClip = {};
  s_mode = ReplayMode::Empty;
  s_frames.clear();
  s_roomCrossings.clear();
  s_offsets.clear();
  s_store.reset();
  s_renderFrames = {};
  s_renderIndices = {-1, -1};
  s_replayPhotoPose = {};
  s_photoFrame = -1;
  s_photoAnimations.clear();
  UpdatePhotoPoseActive();
  s_markers.clear();
  s_actors = {};
  s_liveSkeleton = {};
  s_npcSlots = {};
  for (auto& prop : s_propPoses) prop.key = 0;
  s_propIds = {};
  s_forcedProps = {};
  s_pendingPropRestores = 0;
  s_envPaletteAvailable = false;
  s_liveHash = {};
  s_hasPose = {};
  s_hasFollow = false;
  s_level.clear();
  s_expectedLevel.clear();
  s_currentLevel.clear();
  s_notice = ReplayNotice::None;
  s_seek = s_command = -1;
  s_cursor = s_recordTime = 0.f;
  s_bytes = 0;
}
