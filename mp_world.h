#pragma once

#include <cstdint>
#include <cstring>

constexpr size_t kMpUnreliableLimit = 1200;
constexpr size_t kMpEnvelopeBytes = 8;
constexpr size_t kMpStateHeaderBytes = 92;  // sizeof(WState) in puppet.cpp; minimum NPC/STATE frame
constexpr uint64_t kMpHostAlienId = UINT64_MAX;
// NPC sync: bit 62 distinguishes replicated AI characters from SteamID64 players (<2^60),
// the ghost (1) and the host Alien (UINT64_MAX). The low 64 bits carry {ent,inst}.
constexpr uint64_t kMpNpcIdBit = 1ull << 62;
inline bool MpIsNpcId(uint64_t who) { return (who & kMpNpcIdBit) != 0 && who != kMpHostAlienId; }
inline uint64_t MpNpcId(uint32_t ent, uint32_t inst) { return kMpNpcIdBit | (uint64_t(ent) << 32) | inst; }

// Each gameplay packet belongs to one host world and one loading of it by the client.
struct MpWorldLink {
  uint64_t world = 0;
  uint64_t clientLoad = 0;

  explicit operator bool() const { return world != 0 && clientLoad != 0; }
};

inline bool MpWorldAccepts(MpWorldLink current, MpWorldLink incoming) {
  return current && current.world == incoming.world && current.clientLoad == incoming.clientLoad;
}

inline bool MpWorldCanBind(MpWorldLink previous, MpWorldLink next) {
  return next && (next.world == previous.world || next.clientLoad != previous.clientLoad);
}

enum class MpReadyChange { ignored, ready, loading };

inline MpReadyChange MpWorldUpdateReady(MpWorldLink& peer, uint64_t hostWorld, MpWorldLink announced) {
  if (!hostWorld || announced.world != hostWorld ||
      (peer.world == announced.world && peer.clientLoad == announced.clientLoad)) return MpReadyChange::ignored;
  peer = announced;
  return peer ? MpReadyChange::ready : MpReadyChange::loading;
}

inline bool MpWorldReadLink(const uint8_t*& packet, uint32_t& size, MpWorldLink& link) {
  if (size < sizeof link) return false;
  std::memcpy(&link, packet, sizeof link);
  packet += sizeof link;
  size -= sizeof link;
  return true;
}

static_assert(sizeof(MpWorldLink) == 16);

constexpr bool MpPoseFitsDatagram(size_t frameBytes, size_t bones) {
  return kMpEnvelopeBytes + sizeof(MpWorldLink) + frameBytes +
         (bones + 7) / 8 + (bones + 3) / 4 + bones * 6 <= kMpUnreliableLimit;
}
