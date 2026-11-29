#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace SteamAtlas {
constexpr unsigned Size = 1024;
constexpr unsigned ByteCount = Size * Size;  // BC7, one mip

inline uint32_t LE32(const unsigned char* p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

inline uint32_t BE32(const unsigned char* p) {
  return uint32_t(p[3]) | uint32_t(p[2]) << 8 | uint32_t(p[1]) << 16 | uint32_t(p[0]) << 24;
}

inline std::vector<unsigned char> Read(const std::filesystem::path& gameDir) {
  const auto dir = gameDir / L"DATA/ENV/PRODUCTION/SCI_HOSPITALLOWER/RENDERABLE";
  std::ifstream headers(dir / L"LEVEL_TEXTURE_HEADERS.ALL.BIN", std::ios::binary);
  std::array<unsigned char, 12> prefix{};
  if (!headers.read(reinterpret_cast<char*>(prefix.data()), prefix.size())) return {};
  const auto count = LE32(prefix.data() + 4), table = LE32(prefix.data() + 8);
  if (count > 65535 || table > 8 * 1024 * 1024) return {};
  std::string names(table, '\0');
  if (!headers.read(names.data(), names.size())) return {};
  const std::string path = "ayz\\fx\\no_mips\\fx_muzzle_smoke_anim_2.tga";
  unsigned index = 0;
  size_t begin = 0;
  for (; index < count; ++index) {
    const auto end = names.find('\0', begin);
    if (end == std::string::npos) return {};
    if (names.compare(begin, end - begin, path) == 0) break;
    begin = end + 1;
  }
  if (index == count) return {};
  headers.seekg(12 + table + index * 48);
  std::array<unsigned char, 48> record{};
  if (!headers.read(reinterpret_cast<char*>(record.data()), record.size()) ||
      LE32(record.data() + 4) != 13 || LE32(record.data() + 12) != ByteCount ||
      LE32(record.data() + 16) != (Size << 16 | Size)) return {};

  std::ifstream pack(dir / L"LEVEL_TEXTURES.ALL.PAK", std::ios::binary);
  pack.seekg(0, std::ios::end);
  const auto bytes = pack.tellg();
  pack.seekg(12);
  std::array<unsigned char, 4> length{};
  if (!pack.read(reinterpret_cast<char*>(length.data()), length.size())) return {};
  const uint32_t entries = BE32(length.data());
  if (entries > 131070) return {};
  const auto payloadStart = std::streamoff(32) + std::streamoff(entries) * 48;
  if (payloadStart > bytes) return {};
  pack.seekg(32);
  for (unsigned i = 0; i < entries; ++i) {
    if (!pack.read(reinterpret_cast<char*>(record.data()), record.size())) return {};
    const unsigned texture = unsigned(record[34]) * 256 + record[35];
    if (texture != index || BE32(record.data() + 20) != 0) continue;
    const auto offset = payloadStart + BE32(record.data() + 16);
    if (BE32(record.data() + 8) != ByteCount || offset + ByteCount > bytes) return {};
    std::vector<unsigned char> pixels(ByteCount);
    pack.seekg(offset);
    if (!pack.read(reinterpret_cast<char*>(pixels.data()), pixels.size())) return {};
    return pixels;
  }
  return {};
}
}
