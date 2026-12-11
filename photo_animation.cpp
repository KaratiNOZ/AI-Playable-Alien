#include "game.h"
#include "photo_animation.h"
#include "common.h"
#include "pose_math.h"
#include <algorithm>
#include <charconv>
#include <cstring>
#include <fstream>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace PhotoAnimationLibrary {
namespace {
using namespace PoseMath;
using ReplayPose::Bone;
using Bytes = std::vector<uint8_t>;
using View = std::string_view;
constexpr uint32_t Alien = 0xEFA665AC;
constexpr uint32_t WholeSection = 0xffffffff;
constexpr uint32_t PackMagic = 0x324B4150;
constexpr uint64_t HavokMagic = 0x10C0C01057E0E057ull;
constexpr View ResidentPrefix = "DATA\\ANIM_SYS\\RESIDENT\\ANIM_CLIP_DB_SEC_";
constexpr View StreamedPrefix = "DATA\\ANIM_SYS\\STREAMED\\ANIM_CLIP_DB_SEC_";
struct Range { uint32_t start{}, size{}; };
struct Location { Range section; uint32_t binding; };
std::filesystem::path s_archive;
std::vector<Entry> s_entries;
std::vector<Location> s_locations;
std::array<int, 7> s_hands{};
Parents s_parents{};
Pose s_rest{}, s_modelRest{};

template<class T> T Read(View data, size_t offset) {
  T value{};
  if (offset <= data.size() && sizeof(T) <= data.size() - offset)
    std::memcpy(&value, data.data() + offset, sizeof(T));
  return value;
}
View AsView(const Bytes& bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }
View Sub(View bytes, size_t start, size_t size) {
  return start <= bytes.size() && size <= bytes.size() - start ? bytes.substr(start, size) : View{};
}
View CString(View bytes, size_t offset) {
  if (offset >= bytes.size()) return {};
  const size_t end = bytes.find('\0', offset);
  return end == View::npos ? View{} : bytes.substr(offset, end - offset);
}
Bytes ReadRange(std::ifstream& input, Range range) {
  if (!range.size || range.size > 32 * 1024 * 1024) return {};
  Bytes bytes(range.size);
  input.clear();
  input.seekg(range.start);
  if (!input.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) return {};
  return bytes;
}

struct Packfile {
  View data;
  std::unordered_map<uint32_t, uint32_t> pointers;
  std::unordered_map<uint32_t, View> classes;

  bool Open(View entry) {
    size_t header = 0;
    while (header < 64 && Read<uint64_t>(entry, header) != HavokMagic) ++header;
    if (header == 64) return false;
    const View bytes = entry.substr(header);
    if (Read<uint32_t>(bytes, 12) != 9 || Read<uint32_t>(bytes, 16) != 0x01000104 ||
        Read<uint32_t>(bytes, 20) != 3 || CString(bytes, 64) != "__classnames__" ||
        CString(bytes, 160) != "__data__") return false;
    const uint32_t names = Read<uint32_t>(bytes, 84), start = Read<uint32_t>(bytes, 180);
    const uint32_t local = Read<uint32_t>(bytes, 184), global = Read<uint32_t>(bytes, 188);
    const uint32_t virtuals = Read<uint32_t>(bytes, 192), exports = Read<uint32_t>(bytes, 196);
    if (names >= start || start > bytes.size() || exports > bytes.size() - start ||
        !local || local > global || global > virtuals || virtuals > exports) return false;
    data = Sub(bytes, start, local);
    const View classNames = Sub(bytes, names, start - names);
    for (uint32_t off = local; off + 8 <= global; off += 8)
      AddPointer(Read<uint32_t>(bytes, start + off), Read<uint32_t>(bytes, start + off + 4));
    for (uint32_t off = global; off + 12 <= virtuals; off += 12)
      if (Read<uint32_t>(bytes, start + off + 4) == 2)
        AddPointer(Read<uint32_t>(bytes, start + off), Read<uint32_t>(bytes, start + off + 8));
    for (uint32_t off = virtuals; off + 12 <= exports; off += 12) {
      const auto object = Read<uint32_t>(bytes, start + off);
      if (object < data.size() && Read<uint32_t>(bytes, start + off + 4) == 0)
        classes.emplace(object, CString(classNames, Read<uint32_t>(bytes, start + off + 8)));
    }
    return !classes.empty();
  }

  void AddPointer(uint32_t from, uint32_t to) {
    if (from < data.size() && to < data.size()) pointers.emplace(from, to);
  }
  uint32_t Pointer(uint32_t from) const {
    auto it = pointers.find(from);
    return it == pointers.end() ? WholeSection : it->second;
  }
  uint32_t Object(View name) const {
    for (const auto& pair : classes) if (pair.second == name) return pair.first;
    return WholeSection;
  }
  bool Is(uint32_t offset, View name) const {
    auto it = classes.find(offset);
    return it != classes.end() && it->second == name;
  }
};

Category Categorize(View path, View name) {
  auto contains = [&](View word) {
    return path.find(word) != View::npos || name.find(word) != View::npos;
  };
  if (contains("CUTSCENES") || contains("SCENES") || contains("ayz_sc")) return Category::Cinematic;
  if (contains("POSES\\") || contains("partial_") || contains("pose_") || contains("look_centre")) return Category::FaceAndHands;
  if (contains("\\VENT") || contains("vent_") || contains("_vent") || contains("ambush")) return Category::Vents;
  if (contains("\\JOBS\\") || contains("locker") || contains("sniff") || contains("suspicious")) return Category::Search;
  if (contains("IMPACT") || contains("impact") || contains("pain") || contains("reaction") || contains("flinch"))
    return Category::Reactions;
  if (contains("MATCHED_COMBAT") || contains("kill") || contains("swipe") || contains("attack")) return Category::Attacks;
  if (contains("TRAVERSAL") || contains("leap") || contains("mantle")) return Category::Traversal;
  if (contains("LOCOMOTION") || contains("walk") || contains("turn") || contains("strafe") || contains("charge"))
    return Category::Movement;
  if (contains("\\IDLE\\") || contains("idle") || contains("threat")) return Category::Idle;
  return Category::Other;
}

bool SaneBone(const Bone& bone) {
  const Q& q = bone.rotation;
  const float length = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
  if (!std::isfinite(length) || length < .25f || length > 4.f) return false;
  for (int i = 0; i < 3; ++i)
    if (!std::isfinite(bone.translation[i]) || !std::isfinite(bone.scale[i])) return false;
  return true;
}

bool ReadSkeleton(View bytes) {
  Packfile pack;
  if (!pack.Open(bytes)) return false;
  const uint32_t rig = pack.Object("hkaSkeleton");
  if (rig == WholeSection || CString(pack.data, pack.Pointer(rig + 8)) != "ALIEN" ||
      Read<uint32_t>(pack.data, rig + 0x10) != BoneCount || Read<uint32_t>(pack.data, rig + 0x28) != BoneCount)
    return false;
  const View parents = Sub(pack.data, pack.Pointer(rig + 0xc), sizeof(s_parents));
  const View pose = Sub(pack.data, pack.Pointer(rig + 0x24), sizeof(s_rest));
  if (parents.empty() || pose.empty()) return false;
  std::memcpy(s_parents.data(), parents.data(), parents.size());
  std::memcpy(s_rest.data(), pose.data(), pose.size());
  for (int i = 0; i < BoneCount; ++i)
    if (s_parents[i] < -1 || s_parents[i] >= i || !SaneBone(s_rest[i])) return false;
  ToModel(s_rest, s_modelRest);
  return true;
}

std::vector<uint32_t> ReadOffsets(View table, uint32_t count, uint32_t first, uint64_t fileSize) {
  std::vector<uint32_t> offsets{first};
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t next = Read<uint32_t>(table, i * 4);
    if (next < offsets.back() || next > fileSize) return {};
    offsets.push_back(next);
  }
  return offsets;
}

bool ReadPackDirectory(std::ifstream& file, std::unordered_map<std::string, Range>& entries) {
  if (!file) return false;
  file.seekg(0, std::ios::end);
  const auto fileSize = static_cast<uint64_t>(file.tellg());
  const auto headerBytes = ReadRange(file, {0, 16});
  const View header = AsView(headerBytes);
  const uint32_t nameSize = Read<uint32_t>(header, 4), count = Read<uint32_t>(header, 8);
  if (Read<uint32_t>(header, 0) != PackMagic || Read<uint32_t>(header, 12) != 4 || !count || count > 100000 ||
      !nameSize || nameSize > 8000000 || uint64_t(16) + nameSize + uint64_t(count) * 4 > fileSize) return false;
  const auto namesBytes = ReadRange(file, {16, nameSize});
  const auto tableBytes = ReadRange(file, {16 + nameSize, count * 4});
  const View names = AsView(namesBytes);
  const auto offsets = ReadOffsets(AsView(tableBytes), count, 16 + nameSize + count * 4, fileSize);
  if (offsets.empty()) return false;

  size_t nameAt = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const View name = CString(names, nameAt);
    if (name.empty()) return false;
    nameAt += name.size() + 1;
    const Range range{offsets[i], offsets[i+1] - offsets[i]};
    entries.emplace(std::string(name), range);
  }
  return true;
}

bool ParseArchive(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  std::unordered_map<std::string, Range> entriesByName;
  if (!ReadPackDirectory(file, entriesByName)) return false;
  Range alien{}, global{}, debug{}, rig{};
  std::unordered_map<uint32_t, Range> sections;
  for (const auto& entry : entriesByName) {
    const View name = entry.first;
    const Range range = entry.second;
    if (name == "DATA\\ANIM_SYS\\4020659628_ANIM_CLIP_DB.BIN") alien = range;
    if (name == "DATA\\ANIM_SYS\\ANIM_CLIP_DB.BIN") global = range;
    if (name == "DATA\\ANIM_SYS\\ANIM_STRING_DB_DEBUG.BIN") debug = range;
    if (name == "DATA\\ANIM_SYS\\SKELE\\SK\\4020659628") rig = range;
    const View prefix = name.substr(0, ResidentPrefix.size()) == ResidentPrefix ? ResidentPrefix : StreamedPrefix;
    if (name.size() <= prefix.size() + 4 || name.substr(0, prefix.size()) != prefix) continue;
    const View number = name.substr(prefix.size(), name.size() - prefix.size() - 4);
    uint32_t key{};
    const auto parsed = std::from_chars(number.data(), number.data() + number.size(), key);
    if (parsed.ec == std::errc{} && parsed.ptr == number.data() + number.size()) {
      auto [it, inserted] = sections.emplace(key, range);
      if (!inserted && range.start < it->second.start) it->second = range;
    }
  }
  if (!alien.size || !global.size || !debug.size || !rig.size) return false;
  const auto rigBytes = ReadRange(file, rig);
  if (!ReadSkeleton(AsView(rigBytes))) return false;
  const auto debugBytes = ReadRange(file, debug), globalBytes = ReadRange(file, global), alienBytes = ReadRange(file, alien);
  View strings = AsView(debugBytes);
  size_t pad = 0;
  for (; pad < 4; ++pad) {
    const uint32_t candidate = Read<uint32_t>(strings, pad);
    if (candidate > 0 && candidate <= 100000 && candidate == Read<uint32_t>(strings, pad + 4)) break;
  }
  strings = pad < 4 ? strings.substr(pad) : View{};
  const View db = AsView(globalBytes), clips = AsView(alienBytes);
  const uint32_t n = Read<uint32_t>(clips, 16), keys = Read<uint32_t>(db, 0);
  const uint32_t values = Read<uint32_t>(db, 4), nameCount = Read<uint32_t>(strings, 0);
  if (Read<uint32_t>(clips, 8) != Alien || !n || n > 4096 || clips.size() < 24 + n * 16 ||
      !keys || keys > 100000 || values > 100000 || db.size() < 8 + (keys + values) * 8 ||
      !nameCount || nameCount > 100000 || strings.size() < 8 + nameCount * 12) return false;
  const uint32_t offsetsStart = 8 + nameCount * 8;
  const View pool = strings.substr(offsetsStart + nameCount * 4);
  std::unordered_map<uint32_t, View> labels;
  for (uint32_t i = 0; i < nameCount; ++i) {
    const uint32_t index = Read<uint32_t>(strings, 12 + i * 8);
    if (index >= nameCount) return false;
    const uint32_t offset = Read<uint32_t>(strings, offsetsStart + index * 4);
    labels.emplace(Read<uint32_t>(strings, 8 + i * 8), CString(pool, offset));
  }
  std::unordered_map<uint32_t, uint32_t> indices;
  for (uint32_t i = 0; i < keys; ++i)
    indices.emplace(Read<uint32_t>(db, 8 + i * 8), Read<uint32_t>(db, 12 + i * 8));
  std::vector<Entry> entries;
  std::vector<Location> locations;
  entries.reserve(n);
  locations.reserve(n);
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t alias = Read<uint32_t>(clips, 24 + i*8), index = Read<uint32_t>(clips, 28 + i*8);
    if (index >= n) return false;
    const uint32_t source = Read<uint32_t>(clips, 24 + (n + index)*8);
    const auto key = indices.find(source);
    if (key == indices.end() || key->second >= values) return false;
    const uint32_t record = 8 + (keys + key->second)*8;
    const auto section = sections.find(Read<uint32_t>(db, record));
    if (section == sections.end()) return false;
    View title = labels[alias], pathName = labels[source];
    if (title.empty()) title = pathName.substr(pathName.find_last_of('\\') + 1);
    if (title.empty()) return false;
    entries.push_back({std::string(title), Categorize(pathName, title)});
    locations.push_back({section->second, Read<uint32_t>(db, record + 4)});
  }
  constexpr View handNames[]{"", "pose_left_hand_idle", "pose_left_hand_open", "pose_left_hand_closed",
                             "pose_left_hand_loose", "pose_left_hand_anticipate", "pose_left_hand_point"};
  s_hands.fill(-1);
  for (int i = 0; i < int(entries.size()); ++i)
    for (int pose = 1; pose < int(s_hands.size()); ++pose)
      if (entries[i].name == handNames[pose]) s_hands[pose] = i;
  s_entries = std::move(entries);
  s_locations = std::move(locations);
  return true;
}

struct CachedPack {
  Range range{};
  Bytes bytes;
  Packfile pack;
  bool Get(Range wanted) {
    if (range.start == wanted.start && range.size == wanted.size) return true;
    std::ifstream file(s_archive, std::ios::binary);
    bytes = ReadRange(file, wanted);
    pack = {};
    range = {};
    if (!pack.Open(AsView(bytes))) return false;
    range = wanted;
    return true;
  }
};
CachedPack s_resident, s_streamed;

void Decompose(const Bone& parent, const Bone& model, Bone& local) {
  const Q inverse = QConj(parent.rotation);
  const float relative[]{model.translation[0]-parent.translation[0], model.translation[1]-parent.translation[1],
                         model.translation[2]-parent.translation[2]};
  QRot(inverse, relative, local.translation);
  local.rotation = QNorm(QMul(inverse, model.rotation));
  for (int axis = 0; axis < 3; ++axis) {
    const float scale = std::fabs(parent.scale[axis]) > .0001f ? parent.scale[axis] : 1.f;
    local.translation[axis] /= scale;
    local.scale[axis] = model.scale[axis] / scale;
  }
}

void Compose(const Bone& parent, const Bone& local, Bone& model) {
  const float scaled[]{parent.scale[0]*local.translation[0], parent.scale[1]*local.translation[1],
                       parent.scale[2]*local.translation[2]};
  QRot(parent.rotation, scaled, model.translation);
  model.rotation = QNorm(QMul(parent.rotation, local.rotation));
  for (int axis = 0; axis < 3; ++axis) {
    model.translation[axis] += parent.translation[axis];
    model.scale[axis] = local.scale[axis] * parent.scale[axis];
  }
}
}

bool Open(const std::filesystem::path& archive) {
  if (!s_entries.empty()) return s_archive == archive;
  if (!ParseArchive(archive)) return false;
  s_archive = archive;
  return true;
}
const std::vector<Entry>& Catalog() { return s_entries; }
const Pose& RestPose() { return s_rest; }
const Parents& RigParents() { return s_parents; }
int FindClip(std::string_view name) {
  const auto found = std::find_if(s_entries.begin(), s_entries.end(), [&](const Entry& entry) { return entry.name == name; });
  return found == s_entries.end() ? -1 : int(found - s_entries.begin());
}

int HandClip(int pose) { return pose > 0 && pose < int(s_hands.size()) ? s_hands[pose] : -1; }

static bool ReadClipBinding(const Packfile& pack, uint32_t number, View rig, uint32_t bones, Clip& out) {
  if (!bones || bones > out.tracks.size()) return false;
  const uint32_t container = pack.Object("hkaAnimationContainer");
  if (container == WholeSection) return false;
  const uint32_t count = Read<uint32_t>(pack.data, container + 0x24);
  const uint32_t array = pack.Pointer(container + 0x20);
  if (array == WholeSection || count > 4096 || number >= count) return false;
  const uint32_t binding = pack.Pointer(array + number * 4);
  if (!pack.Is(binding, "hkaAnimationBinding") || CString(pack.data, pack.Pointer(binding + 8)) != rig ||
      Read<uint32_t>(pack.data, binding + 0x14) != bones) return false;
  const uint32_t animation = pack.Pointer(binding + 0xc);
  if (Read<uint32_t>(pack.data, animation + 0x10) != bones) return false;
  const View tracks = Sub(pack.data, pack.Pointer(binding + 0x10), bones * sizeof(out.tracks[0]));
  if (tracks.empty()) return false;
  Clip clip;
  std::memcpy(clip.tracks.data(), tracks.data(), tracks.size());
  for (uint32_t i = 0; i < bones; ++i)
    if (clip.tracks[i] < -1 || clip.tracks[i] >= int(bones)) return false;
  clip.additive = Read<uint8_t>(pack.data, binding + 0x34) != 0;
  clip.duration = Read<float>(pack.data, animation + 0x0c);
  if (!std::isfinite(clip.duration) || clip.duration < 0.f || clip.duration > 3600.f) return false;
  if (pack.Is(animation, "hkaInterleavedUncompressedAnimation")) {
    const uint32_t transforms = Read<uint32_t>(pack.data, animation + 0x2c);
    if (!transforms || transforms % bones || transforms > 600000) return false;
    const View stream = Sub(pack.data, pack.Pointer(animation + 0x28), transforms * sizeof(Bone));
    if (stream.empty()) return false;
    clip.frames = int(transforms / bones);
    clip.interleaved.resize(transforms);
    std::memcpy(clip.interleaved.data(), stream.data(), stream.size());
    out = std::move(clip);
    return true;
  }
  if (!pack.Is(animation, "hkaSplineCompressedAnimation")) return false;
  const View object = Sub(pack.data, animation, out.object.size());
  if (object.empty()) return false;
  const int frameCount = Read<int>(object, 0x28), floatCount = Read<int>(object, 0x14);
  const uint32_t blocks = Read<uint32_t>(object, 0x2c), maxFrames = Read<uint32_t>(object, 0x30);
  const uint32_t size = Read<uint32_t>(object, 0x78);
  if (frameCount < 1 || frameCount > 100000 || floatCount < 0 || floatCount > 1024 ||
      !blocks || blocks > 4096 || maxFrames < 2 || maxFrames > 256 ||
      Read<uint32_t>(object, 0x48) != blocks || Read<uint32_t>(object, 0x54) != blocks) return false;
  const auto blockData = Sub(pack.data, pack.Pointer(animation + 0x44), blocks * 4);
  const auto floatData = Sub(pack.data, pack.Pointer(animation + 0x50), blocks * 4);
  const auto compressed = Sub(pack.data, pack.Pointer(animation + 0x74), size);
  if (blockData.empty() || floatData.empty() || compressed.empty()) return false;
  clip.frames = frameCount;
  clip.floats = floatCount;
  std::memcpy(clip.object.data(), object.data(), object.size());
  clip.compressed.assign(compressed.begin(), compressed.end());
  for (uint32_t i = 0; i < blocks; ++i) {
    const uint32_t start = Read<uint32_t>(blockData, i * 4), floats = Read<uint32_t>(floatData, i * 4);
    if (start >= size || floats > size - start) return false;
    clip.blocks.push_back(start);
    clip.floatBlocks.push_back(floats);
  }
  out = std::move(clip);
  return true;
}

bool Load(int index, Clip& out) {
  if (index < 0 || index >= int(s_locations.size())) return false;
  const auto& location = s_locations[index];
  CachedPack& cached = location.binding == WholeSection ? s_streamed : s_resident;
  return cached.Get(location.section) && ReadClipBinding(cached.pack,
      location.binding == WholeSection ? 0 : location.binding, "ALIEN", BoneCount, out);
}

static bool SampleSplineAt(const Clip& clip, float time, Bone* tracks) {
  alignas(16) auto object = clip.object;
  alignas(16) std::array<float, 1024> floats{};
  // The native sampler reads aligned 16-byte transforms and blocks. Keep a private aligned buffer.
  Bytes storage(clip.compressed.size() + 32);
  const addr data = (reinterpret_cast<addr>(storage.data()) + 15) & ~addr(15);
  std::memcpy(reinterpret_cast<void*>(data), clip.compressed.data(), clip.compressed.size());
  const auto pointer = [&](size_t offset, addr address) { std::memcpy(object.data() + offset, &address, sizeof(address)); };
  pointer(0, VA(va::VT_PHOTO_ANIM));
  pointer(0x44, reinterpret_cast<addr>(clip.blocks.data()));
  pointer(0x50, reinterpret_cast<addr>(clip.floatBlocks.data()));
  pointer(0x74, data);
  // hkaSplineCompressedAnimation::sampleTracks. Called only from the game's camera submission thread.
  using SampleFn = void(__thiscall*)(void*, float, void*, float*);
  const auto sample = reinterpret_cast<SampleFn>(VA(va::SampleTracks));
  return Safe([&] { sample(object.data(), time, tracks, floats.data()); });
}

static std::ifstream OpenHumanoidArchiveFile() {
  wchar_t exe[MAX_PATH]{};
  const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (!length || length >= MAX_PATH) return {};
  return std::ifstream(std::filesystem::path(exe).parent_path() / "DATA" / "GLOBAL" / "ANIMATION.PAK", std::ios::binary);
}

bool LoadHumanoidFace(bool samuels, FaceClips& out) {
  auto file = OpenHumanoidArchiveFile();
  std::unordered_map<std::string, Range> directory;
  if (!ReadPackDirectory(file, directory)) return false;
  const auto section = directory.find(std::string(ResidentPrefix) +
      (samuels ? "3452514884.BIN" : "4172455671.BIN"));
  if (section == directory.end()) return false;
  const auto bytes = ReadRange(file, section->second);
  Packfile pack;
  if (!pack.Open(AsView(bytes))) return false;

  constexpr int bones = 113;
  const char* rig = samuels ? "SAMUELS_GP" : "TAYLOR_GP";
  using FaceSample = std::array<Bone, bones>;
  const auto samplePose = [&](const Packfile& source, uint32_t binding, FaceSample& pose) {
    Clip clip;
    if (!ReadClipBinding(source, binding, rig, bones, clip) || !clip.additive || clip.compressed.empty()) return false;
    alignas(16) FaceSample tracks{};
    if (!SampleSplineAt(clip, clip.duration * 0.5f, tracks.data())) return false;
    for (int i = 0; i < bones; ++i) {
      const int bone = clip.tracks[i];
      if (bone < 0) continue;
      pose[bone] = tracks[i];
    }
    return true;
  };
  const auto difference = [](const Bone& neutral, const Bone& pose, Bone& delta) {
    if (!SaneBone(neutral) || !SaneBone(pose)) return 0.f;
    delta.rotation = QNorm(QMul(QConj(neutral.rotation), pose.rotation));
    float change = std::hypot(delta.rotation.x, delta.rotation.y, delta.rotation.z);
    for (int axis = 0; axis < 3; ++axis) {
      delta.translation[axis] = pose.translation[axis] - neutral.translation[axis];
      change += std::fabs(delta.translation[axis]);
    }
    return change;
  };
  FaceSample neutral{}, left{}, right{};
  if (!samplePose(pack, samuels ? 6 : 2, neutral) || !samplePose(pack, samuels ? 11 : 3, left) ||
      !samplePose(pack, samuels ? 18 : 13, right)) return false;
  constexpr int eyelids[]{74, 77, 78, 81};
  float blinkChange = 0.f;
  for (size_t i = 0; i < out.blink.size(); ++i) {
    const int bone = eyelids[i];
    blinkChange += difference(neutral[bone], i < 2 ? left[bone] : right[bone], out.blink[i]);
  }
  const auto loadExpressionPose = [&](const Packfile& source, uint32_t binding, ExpressionPose& deltas) {
    FaceSample pose{};
    if (!samplePose(source, binding, pose)) return false;
    float change = 0.f;
    for (size_t i = 0; i < FaceJoints.size(); ++i) {
      const int bone = FaceJoints[i].source;
      change += difference(neutral[bone], pose[bone], deltas[i]);
    }
    return change > 0.0001f;
  };
  const auto loadExpression = [&](FaceExpression expression, const Packfile& source, uint32_t binding) {
    const size_t index = size_t(expression);
    out.expressionReady[index] = loadExpressionPose(source, binding, out.expressions[index]);
  };
  const auto loadStreamed = [&](const char* section, ExpressionPose& deltas) {
    const auto streamed = directory.find(std::string(StreamedPrefix) + section);
    if (streamed == directory.end()) return false;
    const auto bytes = ReadRange(file, streamed->second);
    Packfile streamedPack;
    return streamedPack.Open(AsView(bytes)) && loadExpressionPose(streamedPack, 0, deltas);
  };
  loadExpression(FaceExpression::Curious, pack, samuels ? 9 : 19);
  loadExpression(FaceExpression::Friendly, pack, 8);
  loadExpression(FaceExpression::Concerned, pack, samuels ? 2 : 14);
  FaceSample leftBrow{}, rightBrow{};
  if (samplePose(pack, samuels ? 4 : 9, leftBrow) && samplePose(pack, samuels ? 19 : 7, rightBrow)) {
    const size_t index = size_t(FaceExpression::Attentive);
    float change = 0.f;
    for (size_t i = 0; i < FaceJoints.size(); ++i) {
      const int bone = FaceJoints[i].source;
      if (bone == 57 || bone == 58)
        change += difference(neutral[bone], leftBrow[bone], out.expressions[index][i]);
      if (bone == 70 || bone == 71)
        change += difference(neutral[bone], rightBrow[bone], out.expressions[index][i]);
    }
    out.expressionReady[index] = change > 0.0001f;
  }
  loadExpression(FaceExpression::Startled, pack, samuels ? 20 : 0);
  const size_t impact = size_t(FaceExpression::Impact);
  out.expressionReady[impact] = loadStreamed(samuels ? "745607311.BIN" : "892367576.BIN", out.expressions[impact]);
#ifdef ALIENMOD_DEV_TOOLS
  const auto loadPreview = [&](FacePreview expression, uint32_t binding) {
    const size_t index = size_t(expression);
    out.previewReady[index] = loadExpressionPose(pack, binding, out.preview[index]);
  };
  out.previewReady[size_t(FacePreview::Automatic)] = out.previewReady[size_t(FacePreview::Neutral)] = true;
  loadPreview(FacePreview::Normal, samuels ? 10 : 1);
  loadPreview(FacePreview::Happy, 8);
  loadPreview(FacePreview::Sad, samuels ? 2 : 14);
  loadPreview(FacePreview::Angry, samuels ? 14 : 10);
  loadPreview(FacePreview::Scared, samuels ? 20 : 0);
  loadPreview(FacePreview::Suspect, samuels ? 9 : 19);
  loadPreview(FacePreview::Injured, samuels ? 0 : 15);
  const size_t wide = size_t(FacePreview::WideEyed), previewImpact = size_t(FacePreview::Impact);
  out.previewReady[wide] = loadStreamed(samuels ? "2890961941.BIN" : "1158691162.BIN", out.preview[wide]);
  out.preview[previewImpact] = out.expressions[impact];
  out.previewReady[previewImpact] = out.expressionReady[impact];
#endif
  return blinkChange > 0.0001f;
}

bool Sample(const Clip& clip, int frame, Pose& local, const Pose* additiveBase) {
  if (clip.frames <= 0) return false;
  frame = std::clamp(frame, 0, clip.frames - 1);
  alignas(16) Pose tracks{};
  if (!clip.interleaved.empty()) {
    std::copy_n(clip.interleaved.data() + frame * BoneCount, BoneCount, tracks.data());
  } else if (clip.compressed.empty() || !SampleSplineAt(
      clip, clip.frames == 1 ? 0.f : frame * clip.duration / (clip.frames - 1), tracks.data())) {
    return false;
  }
  local = clip.additive && additiveBase ? *additiveBase : s_rest;
  for (int i = 0; i < BoneCount; ++i) {
    const int bone = clip.tracks[i];
    if (bone < 0) continue;
    const Bone& value = tracks[i];
    if (!SaneBone(value)) return false;
    if (!clip.additive) {
      local[bone] = value;
    } else {
      auto& dest = local[bone];
      dest.rotation = QNorm(QMul(dest.rotation, value.rotation));
      for (int axis = 0; axis < 3; ++axis) {
        dest.translation[axis] += value.translation[axis];
        dest.scale[axis] *= value.scale[axis];
      }
    }
  }
  return true;
}

struct HumanoidRig {
  uint32_t id, bones;
  View name;
  std::array<int, 4> spine;
  std::array<std::array<int, 7>, 2> arms;
  int hips = 1, pelvis = 2;
  std::array<int, 8> legs{3, 4, 5, 6, 7, 8, 9, 10};
  std::array<int16_t, 256> parents{};
  std::array<Bone, 256> rest{};
  std::array<Bone, 256> modelRest{};
};
constexpr std::array<int, 4> maleSpine{11, 14, 15, 16}, femaleSpine{11, 12, 13, 14};
constexpr std::array<std::array<int, 7>, 2> maleArms{{{17,18,19,20,21,22,23}, {43,44,45,46,47,48,49}}};
constexpr std::array<std::array<int, 7>, 2> femaleArms{{{15,16,17,18,19,20,21}, {40,41,42,43,44,45,46}}};
constexpr std::array<std::array<int, 7>, 2> taylorArms{{{15,16,17,18,19,20,21}, {127,128,129,130,131,132,133}}};
static HumanoidRig s_humanoidRigs[]{
  {3442653200u, 72, "MALE", maleSpine, maleArms},
  {2259870681u, 68, "FEMALE", femaleSpine, femaleArms},
  {132373458u, 155, "TAYLOR", femaleSpine, taylorArms},
  {3214638963u, 158, "SAMUELS", maleSpine, maleArms},
  {2971063975u, 69, "FEMALEFP", {}, {}, 49, 50, {51, 52, 53, 54, 55, 56, 57, 58}},
};
struct HumanoidClip {
  int rig;
  uint32_t section;
  uint32_t binding;
  Clip clip{};
  float strideSpeed{};
};
static HumanoidClip s_humanoidClips[]{
  {2, 1682214697u, WholeSection}, {3, 3240776244u, WholeSection},
  {0, 887851004u, 157}, {0, 887851004u, 506}, {0, 887851004u, 138},
  {0, 887851004u, 578}, {0, 887851004u, 414}, {0, 887851004u, 295},
  {1, 887851004u, 508},
  // Ripley's third-person crouch idle and the leg cycle from her first-person crouch walk.
  {1, 887851004u, 508},
  {4, 1068505302u, 67},
};
static_assert(std::size(s_humanoidClips) == size_t(HumanoidMotion::Count));

static bool LoadHumanoidArchive() {
  auto file = OpenHumanoidArchiveFile();
  std::unordered_map<std::string, Range> directory;
  if (!ReadPackDirectory(file, directory)) return false;
  const auto entry = [&](const std::string& path) {
    const auto it = directory.find(path);
    return it == directory.end() ? Bytes{} : ReadRange(file, it->second);
  };
  for (HumanoidRig& rig : s_humanoidRigs) {
    const auto bytes = entry("DATA\\ANIM_SYS\\SKELE\\SK\\" + std::to_string(rig.id));
    Packfile pack;
    if (!pack.Open(AsView(bytes))) return false;
    const uint32_t skeleton = pack.Object("hkaSkeleton");
    if (skeleton == WholeSection || CString(pack.data, pack.Pointer(skeleton + 8)) != rig.name ||
        Read<uint32_t>(pack.data, skeleton + 0x10) != rig.bones ||
        Read<uint32_t>(pack.data, skeleton + 0x28) != rig.bones) return false;
    const auto parents = Sub(pack.data, pack.Pointer(skeleton + 0xc), rig.bones * sizeof(rig.parents[0]));
    const auto rest = Sub(pack.data, pack.Pointer(skeleton + 0x24), rig.bones * sizeof(Bone));
    if (parents.empty() || rest.empty()) return false;
    memcpy(rig.parents.data(), parents.data(), parents.size());
    memcpy(rig.rest.data(), rest.data(), rest.size());
    for (uint32_t i = 0; i < rig.bones; ++i) {
      const int parent = rig.parents[i];
      if (parent < -1 || parent >= int(i) || !SaneBone(rig.rest[i])) return false;
      if (parent < 0) rig.modelRest[i] = rig.rest[i];
      else Compose(rig.modelRest[parent], rig.rest[i], rig.modelRest[i]);
    }
    for (int i = 0; i < 8; ++i) {
      const int parent = (i % 4 == 0) ? rig.pelvis : rig.legs[i - 1];
      if (rig.parents[rig.legs[i]] != parent) return false;
    }
  }
  uint32_t loadedSection = 0;
  Bytes bytes;
  Packfile pack;
  for (auto& motion : s_humanoidClips) {
    if (loadedSection != motion.section) {
      bytes = entry(std::string(motion.binding == WholeSection ? StreamedPrefix : ResidentPrefix) +
          std::to_string(motion.section) + ".BIN");
      pack = {};
      if (!pack.Open(AsView(bytes))) return false;
      loadedSection = motion.section;
    }
    const auto& rig = s_humanoidRigs[motion.rig];
    const uint32_t bindingIndex = motion.binding == WholeSection ? 0 : motion.binding;
    if (!ReadClipBinding(pack, bindingIndex, rig.name, rig.bones, motion.clip) ||
        motion.clip.additive || motion.clip.duration <= 0.f) return false;
    if ((motion.rig != 0 && motion.rig != 4) || motion.binding == WholeSection) continue;
    const auto container = pack.Object("hkaAnimationContainer");
    const auto bindings = pack.Pointer(container + 0x20);
    const auto binding = pack.Pointer(bindings + bindingIndex * 4);
    const auto animation = pack.Pointer(binding + 0xc);
    const auto ref = pack.Pointer(animation + 0x18);
    if (!pack.Is(ref, "hkaDefaultAnimatedReferenceFrame")) return false;
    const auto count = Read<uint32_t>(pack.data, ref + 0x38);
    if (count < 2 || count > 10000) return false;
    const auto samples = Sub(pack.data, pack.Pointer(ref + 0x34), count * 16);
    if (samples.empty()) return false;
    const auto end = (count - 1) * 16;
    const float x = Read<float>(samples, end) - Read<float>(samples, 0);
    const float z = Read<float>(samples, end + 8) - Read<float>(samples, 8);
    motion.strideSpeed = std::hypot(x, z) / motion.clip.duration;
    if (!std::isfinite(motion.strideSpeed) || motion.strideSpeed < 0.1f || motion.strideSpeed > 12.f)
      return false;
  }
  return true;
}

static bool HumanoidArchiveReady() {
  static const bool ready = LoadHumanoidArchive();
  return ready;
}

bool LoadHumanoidHandIdle(std::vector<HandIdlePose>& out) {
  if (!HumanoidArchiveReady()) return false;
  auto file = OpenHumanoidArchiveFile();
  std::unordered_map<std::string, Range> directory;
  if (!ReadPackDirectory(file, directory)) return false;
  const auto section = directory.find(std::string(ResidentPrefix) + "887851004.BIN");
  if (section == directory.end()) return false;
  const auto bytes = ReadRange(file, section->second);
  Packfile pack;
  Clip clip;
  constexpr int bones = 72;
  const auto& rig = s_humanoidRigs[0];
  if (!pack.Open(AsView(bytes)) || !ReadClipBinding(pack, 377, rig.name, bones, clip) ||
      !clip.additive || clip.compressed.empty() || clip.duration <= 0.f || clip.duration > 10.f) return false;
  constexpr int joints = HandIdleJointsPerSide;
  std::array<int, 2 * joints> track{};
  for (int i = 0; i < 2 * joints; ++i) {
    const int bone = i < joints ? 23 + i : 49 + i - joints;
    track[i] = int(std::find(clip.tracks.begin(), clip.tracks.begin() + bones, bone) - clip.tracks.begin());
  }
  const int count = std::max(1, int(std::lround(clip.duration * 30.f)));
  std::vector<HandIdlePose> frames(count);
  std::array<float, 2> movement{};
  for (int i = 0; i < count; ++i) {
    alignas(16) std::array<Bone, bones> sample{};
    if (!SampleSplineAt(clip, float(i) * clip.duration / float(count), sample.data())) return false;
    for (int j = 0; j < 2 * joints; ++j) {
      Q& delta = frames[i][j];
      delta = {0, 0, 0, 1};
      if (track[j] == bones || !SaneBone(sample[track[j]])) continue;
      const Q rotation = QNorm(sample[track[j]].rotation);
      const Q rest = rig.modelRest[clip.tracks[track[j]]].rotation;
      delta = QNorm(QMul(QMul(rest, rotation), QConj(rest)));
      movement[j / joints] += std::hypot(delta.x, delta.y, delta.z);
    }
  }
  if (movement[0] + movement[1] < 0.0001f) return false;
  for (int side = 0; side < 2; ++side) {
    if (movement[side] >= 0.0001f) continue;
    for (auto& frame : frames)
      for (int i = 0; i < joints; ++i) {
        const Q source = frame[(1 - side) * joints + i];
        frame[side * joints + i] = {source.x, -source.y, -source.z, source.w};
      }
  }
  out = std::move(frames);
  return true;
}

static float FootContact(const HumanoidRig& rig, const Bone* model, int side) {
  const int ankle = rig.legs[2 + 4 * side], toe = rig.legs[3 + 4 * side];
  const Bone& root = model[0];
  const Bone& restRoot = rig.modelRest[0];
  const auto& restHips = rig.modelRest[rig.hips].translation;
  float restUp[3], localUp[3], up[3];
  for (int i = 0; i < 3; ++i) restUp[i] = restHips[i] - restRoot.translation[i];
  const float length = std::hypot(restUp[0], restUp[1], restUp[2]);
  if (length < 0.1f) return 0.f;
  for (float& axis : restUp) axis /= length;
  QRot(QConj(restRoot.rotation), restUp, localUp);
  QRot(root.rotation, localUp, up);
  const auto soleHeight = [&](int joint, float behind) {
    float restOffset[3], local[3], offset[3];
    float height = 0.f;
    for (int i = 0; i < 3; ++i) {
      restOffset[i] = behind * (rig.modelRest[ankle].translation[i] - rig.modelRest[toe].translation[i]);
      height += (rig.modelRest[joint].translation[i] + restOffset[i] - restRoot.translation[i]) * restUp[i];
    }
    for (int i = 0; i < 3; ++i) restOffset[i] -= height * restUp[i];
    QRot(QConj(rig.modelRest[joint].rotation), restOffset, local);
    QRot(model[joint].rotation, local, offset);
    height = 0.f;
    for (int i = 0; i < 3; ++i)
      height += (model[joint].translation[i] + offset[i] - root.translation[i]) * up[i];
    return height;
  };
  const float heel = soleHeight(ankle, 0.35f), tip = soleHeight(toe, 0.f);
  const float clearance = std::max({std::fabs(heel), std::fabs(tip), std::fabs(heel - tip)});
  return std::clamp((0.025f - clearance) / 0.015f, 0.f, 1.f);
}

bool SampleHumanoid(HumanoidMotion motion, float seconds, bool mirror, HumanoidPose& pose) {
  if (!HumanoidArchiveReady()) return false;
  const auto& spec = s_humanoidClips[size_t(motion)];
  const auto& rig = s_humanoidRigs[spec.rig];
  const Clip& clip = spec.clip;
  alignas(16) std::array<Bone, 256> tracks{};
  const float time = motion == HumanoidMotion::Crouch ? clip.duration : std::fmod(seconds, clip.duration);
  if (!clip.interleaved.empty()) {
    const int frame = std::clamp(int(time * (clip.frames - 1) / clip.duration), 0, clip.frames - 1);
    std::copy_n(clip.interleaved.data() + frame * rig.bones, rig.bones, tracks.data());
  } else if (!SampleSplineAt(clip, time, tracks.data())) return false;
  auto locals = rig.rest;
  for (uint32_t i = 0; i < rig.bones; ++i) {
    const int bone = clip.tracks[i];
    if (bone < 0) continue;
    if (!SaneBone(tracks[i])) return false;
    locals[bone] = tracks[i];
  }
  std::array<Bone, 256> model{};
  for (uint32_t i = 0; i < rig.bones; ++i) {
    const int parent = rig.parents[i];
    if (parent < 0) model[i] = locals[i];
    else Compose(model[parent], locals[i], model[i]);
  }
  pose = {};
  const bool ripleyWalk = motion == HumanoidMotion::RipleyCrouchWalk;
  const bool ripleyCrouch = ripleyWalk || motion == HumanoidMotion::RipleyCrouchIdle;
  const auto localPoseDelta = [&](int named, int bone) {
    const int parent = rig.parents[bone];
    if (parent < 0) return;
    const Q parentRest = rig.modelRest[parent].rotation;
    const Q localDelta = QMul(locals[bone].rotation, QConj(rig.rest[bone].rotation));
    Q delta = QMul(QMul(parentRest, localDelta), QConj(parentRest));
    if (mirror) delta = {delta.x, -delta.y, -delta.z, delta.w};
    pose.rotation[named] = QNorm(delta);
    pose.has[named] = true;
  };
  for (int i = 10; i <= 17; ++i) {
    const int from = !mirror ? i : i < 14 ? i + 4 : i - 4;
    localPoseDelta(i, rig.legs[from - 10]);
  }
  const int hips = rig.hips;
  // Model-space deltas also follow each character's own idle clip.
  const auto sampleUpper = [&](int named, int bone) {
    if (ripleyCrouch) return localPoseDelta(named, bone);
    Q delta = QMul(model[bone].rotation, QConj(rig.modelRest[bone].rotation));
    if (mirror) delta = {delta.x, -delta.y, -delta.z, delta.w};
    pose.rotation[named] = QNorm(delta);
    pose.has[named] = true;
  };
  if (ripleyCrouch) {
    localPoseDelta(0, rig.hips);
    localPoseDelta(1, rig.pelvis);
  }
  // The first-person arms follow the camera. Use the third-person stance
  // for the upper body of the walking avatar.
  if (!ripleyWalk) {
    for (int i = 0; i < 4; ++i) sampleUpper(2+i, rig.spine[i]);
    for (int side = 0; side < 2; ++side)
      for (int i = 0; i < 7; ++i)
        sampleUpper(18+side*7+i, rig.arms[mirror ? 1-side : side][i]);
  }
  pose.upperWeight = 1.f;
  for (int side = 0; side < 2; ++side)
    pose.footContact[side] = FootContact(rig, model.data(), mirror ? 1 - side : side);
  if (motion == HumanoidMotion::Crouch || ripleyCrouch) {
    // The animation bank uses a rig-specific up axis and may bake height into
    // the legs. Measure pelvis height above both ankles in that rig's space.
    const int left = rig.legs[2], right = rig.legs[6];
    const auto heightVector = [&](const Bone* bones, float (&v)[3]) {
      for (int i = 0; i < 3; ++i)
        v[i] = bones[hips].translation[i] -
            0.5f * (bones[left].translation[i] + bones[right].translation[i]);
    };
    float restHeight[3], crouchHeight[3];
    heightVector(rig.modelRest.data(), restHeight);
    heightVector(model.data(), crouchHeight);
    const float length = std::hypot(restHeight[0], restHeight[1], restHeight[2]);
    pose.hipsHeight = -0.28f;
    if (length >= 0.1f) {
      for (float& axis : restHeight) axis /= length;
      float localUp[3], poseUp[3];
      QRot(QConj(rig.modelRest[0].rotation), restHeight, localUp);
      QRot(model[0].rotation, localUp, poseUp);
      float height = 0.f;
      for (int i = 0; i < 3; ++i) height += crouchHeight[i] * poseUp[i];
      pose.hipsHeight = std::clamp(height - length, -0.55f, -0.18f);
    }
  }
  return true;
}

float HumanoidStrideSpeed(HumanoidMotion motion) {
  return HumanoidArchiveReady() ? s_humanoidClips[size_t(motion)].strideSpeed : 0.f;
}

float HumanoidLoopDuration(HumanoidMotion motion) {
  if (!HumanoidArchiveReady()) return 0.f;
  return s_humanoidClips[size_t(motion)].clip.duration;
}

void ToLocal(const Bone* model, Pose& local) {
  for (int i = 0; i < BoneCount; ++i) {
    local[i] = model[i];
    if (s_parents[i] >= 0) Decompose(model[s_parents[i]], model[i], local[i]);
  }
}

void ToModel(const Pose& local, Pose& model) {
  for (int i = 0; i < BoneCount; ++i) {
    model[i] = local[i];
    if (s_parents[i] >= 0) Compose(model[s_parents[i]], local[i], model[i]);
  }
}

void SetHand(Pose& local, const Pose& fingers, bool right) {
  // The two finger hierarchies mirror each other, with corresponding bones 39 indices apart.
  constexpr int leftFirst = 62, leftEnd = 81, rightOffset = 39;
  for (int i = leftFirst; i < leftEnd; ++i) {
    if (!right) {
      local[i].rotation = fingers[i].rotation;
      continue;
    }
    const int j = i + rightOffset;
    const Q delta = QMul(QConj(s_rest[i].rotation), fingers[i].rotation);
    const Q left = s_modelRest[i].rotation, rightAxis = s_modelRest[j].rotation;
    const Q model = QMul(QMul(left, delta), QConj(left));
    const Q mirror{model.x, -model.y, -model.z, model.w};
    const Q rightDelta = QMul(QMul(QConj(rightAxis), mirror), rightAxis);
    local[j].rotation = QNorm(QMul(s_rest[j].rotation, rightDelta));
  }
}

void SetMouth(Pose& local, const Pose& closed, const Pose& open, float openness) {
  // Bone 88 also turns the head. Keep its pose and apply only the mouth clip's delta.
  const Q rest = s_rest[88].rotation;
  const Q mouth = QNlerp(closed[88].rotation, open[88].rotation, openness);
  local[88].rotation = QNorm(QMul(local[88].rotation, QMul(QConj(rest), mouth)));
  for (int bone = 89; bone <= 94; ++bone) {
    local[bone].rotation = QNlerp(closed[bone].rotation, open[bone].rotation, openness);
    for (int axis = 0; axis < 3; ++axis)
      local[bone].translation[axis] = ReplayPose::Mix(closed[bone].translation[axis], open[bone].translation[axis], openness);
  }
}

void SetPipes(Pose& local, const Pose& pose, float amount) {
  for (const int bone : {81, 82, 83, 84, 120, 121}) {
    const Bone& rest = s_rest[bone];
    Q delta = QMul(QConj(rest.rotation), pose[bone].rotation);
    if (amount < 0.f) delta = QConj(delta);
    local[bone].rotation = QNorm(QMul(rest.rotation, QNlerp({0, 0, 0, 1}, delta, std::fabs(amount))));
    for (int axis = 0; axis < 3; ++axis)
      local[bone].translation[axis] = ReplayPose::Mix(rest.translation[axis], pose[bone].translation[axis], amount);
  }
}

void UseLiveTail(Pose& local, const Bone* live) {
  for (int bone = 29; bone <= 48; ++bone) {
    local[bone] = live[bone];
    Decompose(live[s_parents[bone]], live[bone], local[bone]);
  }
}

}
