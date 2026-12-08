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
    model.scale[axis] *= parent.scale[axis];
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

#ifdef ALIENMOD_DEV_TOOLS
// These four Havok reference skeletons share the same pelvis and leg chains.
constexpr int humanoidPelvis = 2;
constexpr int humanoidLegs[] = {3, 4, 5, 6, 7, 8, 9, 10};
struct HumanoidRig {
  uint32_t id, bones;
  View name;
  std::array<int16_t, 256> parents{};
  std::array<Bone, 256> rest{};
  std::array<Bone, 256> modelRest{};
};
static HumanoidRig s_humanoidRigs[]{
  {3442653200u, 72, "MALE"},
  {2259870681u, 68, "FEMALE"},
  {132373458u, 155, "TAYLOR"},
  {3214638963u, 158, "SAMUELS"},
};
struct HumanoidClip {
  int rig;
  uint32_t section;
  uint32_t binding;
  Clip clip{};
};
static HumanoidClip s_humanoidClips[]{
  {2, 1682214697u, WholeSection}, {3, 3240776244u, WholeSection},
  {0, 887851004u, 157}, {0, 887851004u, 506}, {0, 887851004u, 138},
  {0, 887851004u, 578}, {0, 887851004u, 414}, {0, 887851004u, 295},
  {1, 887851004u, 508},
};
static_assert(std::size(s_humanoidClips) == size_t(HumanoidMotion::Count));

static bool LoadHumanoidArchive() {
  wchar_t exe[MAX_PATH]{};
  const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (!length || length >= MAX_PATH) return false;
  std::ifstream file(std::filesystem::path(exe).parent_path() / "DATA" / "GLOBAL" / "ANIMATION.PAK", std::ios::binary);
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
      const int parent = (i % 4 == 0) ? humanoidPelvis : humanoidLegs[i - 1];
      if (rig.parents[humanoidLegs[i]] != parent) return false;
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
    if (!ReadClipBinding(pack, motion.binding == WholeSection ? 0 : motion.binding, rig.name, rig.bones, motion.clip) ||
        motion.clip.additive || motion.clip.duration <= 0.f) return false;
  }
  return true;
}

bool SampleHumanoid(HumanoidMotion motion, float seconds, bool mirror, HumanoidPose& pose) {
  static const bool ready = LoadHumanoidArchive();
  if (!ready) return false;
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
  for (int i = 10; i <= 17; ++i) {
    const int from = !mirror ? i : i < 14 ? i + 4 : i - 4;
    const int src = humanoidLegs[from - 10];
    const int parent = rig.parents[src];
    if (parent < 0) continue;
    const Q parentRest = rig.modelRest[parent].rotation;
    const Q localDelta = QMul(locals[src].rotation, QConj(rig.rest[src].rotation));
    Q delta = QMul(QMul(parentRest, localDelta), QConj(parentRest));
    if (mirror) delta = {delta.x, -delta.y, -delta.z, delta.w};
    pose.rotation[i] = QNorm(delta);
    pose.has[i] = true;
  }
  constexpr int hips = 1;
  // The resident walk/run clips use the MALE rig. The arm lists follow
  // shoulder, upper arm, roll, forearm, two rolls and hand in kNames order.
  if (spec.rig == 0) {
    constexpr int spine[]{11, 14, 15, 16};
    constexpr int arms[2][7]{{17,18,19,20,21,22,23}, {43,44,45,46,47,48,49}};
    const auto sampleUpper = [&](int named, int bone) {
      Q delta = QMul(model[bone].rotation, QConj(rig.modelRest[bone].rotation));
      if (mirror) delta = {delta.x, -delta.y, -delta.z, delta.w};
      pose.rotation[named] = QNorm(delta);
      pose.has[named] = true;
    };
    for (int i = 0; i < 4; ++i) sampleUpper(2+i, spine[i]);
    for (int side = 0; side < 2; ++side)
      for (int i = 0; i < 7; ++i)
        sampleUpper(18+side*7+i, arms[mirror ? 1-side : side][i]);
    pose.upperWeight = 1.f;
  }
  for (int side = 0; side < 2; ++side) {
    const int foot = humanoidLegs[2 + 4 * (mirror ? 1 - side : side)];
    for (int axis = 0; axis < 3; ++axis)
      pose.ankles[side][axis] = model[foot].translation[axis] - model[hips].translation[axis];
    if (mirror) pose.ankles[side][0] *= -1.f;
  }
  if (motion == HumanoidMotion::Crouch)
    pose.hipsHeight = std::clamp(model[hips].translation[1] - rig.modelRest[hips].translation[1], -.55f, 0.f);
  return true;
}

float HumanoidStrideSpeed(HumanoidMotion motion) {
  static std::array<float, size_t(HumanoidMotion::Count)> cache{};
  auto& speed = cache[size_t(motion)];
  if (speed != 0.f) return speed;
  HumanoidPose previous{}, next{};
  if (!SampleHumanoid(motion, 0.f, false, previous)) return 0.f;
  const float duration = s_humanoidClips[size_t(motion)].clip.duration;
  const Q firstArm = previous.rotation[19];
  float minArmDot = 1.f;
  const int axis = motion == HumanoidMotion::Strafe || motion == HumanoidMotion::RunStrafe ? 0 : 2;
  float travel = 0.f;
  constexpr int intervals = 24;
  for (int i = 1; i <= intervals; ++i) {
    if (!SampleHumanoid(motion, duration * i / intervals, false, next)) return 0.f;
    const Q arm = next.rotation[19];
    minArmDot = std::min(minArmDot, std::fabs(firstArm.x*arm.x + firstArm.y*arm.y + firstArm.z*arm.z + firstArm.w*arm.w));
    const auto& a = previous.ankles;
    const auto& b = next.ankles;
    const int foot = a[1][1] + b[1][1] < a[0][1] + b[0][1] ? 1 : 0;
    travel += b[foot][axis] - a[foot][axis];
    previous = next;
  }
  speed = std::fabs(travel) / duration;
  Log("mp local peer: clip %d stride %.3f m in %.3f s, upper arm excursion %.1f deg",
      int(motion), std::fabs(travel), duration, 114.59156f * std::acos(minArmDot));
  return speed;
}
#endif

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
