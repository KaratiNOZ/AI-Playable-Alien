#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

namespace MpCheckpoint {
constexpr size_t kSize = 1024 * 1024;
constexpr size_t kChunk = 32 * 1024;
constexpr uint8_t kParts = kSize / kChunk;
constexpr uint8_t kUnavailable = 255;

struct Request { uint8_t generation, mission; };
struct Part { Request request; uint8_t index; };
static_assert(sizeof(Request) == 2 && sizeof(Part) == 3);

constexpr std::string_view kMissionMaps[] = {
    "BSP_Torrens", "HAB_Airport", "Tech_Hub", "Tech_Comms", "SCI_Hub",
    "SCI_HospitalLower", "SCI_AndroidLab", "SCI_Hub", "BSP_LV426_Pt01", "HAB_ShoppingCentre",
    "HAB_Airport", "SCI_Hub", "Tech_MuthrCore", "ENG_ReactorCore", "SCI_Hub",
    "Tech_Comms", "HAB_CorporatePent", "ENG_TowPlatform", "BSP_Torrens",
};

inline bool Valid(const uint8_t* bytes, size_t size, unsigned mission) {
  if (!mission || mission > sizeof(kMissionMaps) / sizeof(*kMissionMaps) || size != kSize ||
      std::memcmp(bytes, "IAAC\x12\0\0\0", 8) != 0) return false;
  constexpr std::string_view prefix = "Production\\";
  const std::string_view map = kMissionMaps[mission - 1];
  const char* level = reinterpret_cast<const char*>(bytes + 32);
  if (std::string_view(level, prefix.size()) != prefix) return false;
  level += prefix.size();
  return std::string_view(level, map.size()) == map && level[map.size()] == '\0';
}

struct Download {
  std::vector<uint8_t> bytes;
  uint8_t next = 0;

  void Reset() { bytes.clear(); next = 0; }
  bool Append(uint8_t index, const uint8_t* data, size_t length) {
    if (index >= kParts || length != kChunk) return false;
    if (!index) {
      Reset();
      bytes.reserve(kSize);
    }
    if (index != next) return false;
    bytes.insert(bytes.end(), data, data + length);
    return ++next == kParts;
  }
};
}
