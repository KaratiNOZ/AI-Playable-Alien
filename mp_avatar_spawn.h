#pragma once

#include "common.h"
#include <array>

// The staged SCI_HospitalLower package supplies these four Character nodes.
inline constexpr size_t kMpHumanSlots = 4;
inline constexpr std::array<uint32_t, kMpHumanSlots * 2> kMpHumanAvatarIds{
  0xB498B7BDu, 0x077A042Au, 0x140D0EBBu, 0x635DE331u,  // Taylor
  0xDD560EA9u, 0xCD5648B3u, 0xBC8A7F2Eu, 0x54314176u,  // Samuels
};
inline constexpr uint32_t kMpAvatarSpawnOut = 0xBE083A2Fu;
inline constexpr uint32_t kMpAvatarDespawnOut = 0xF25495B1u;

bool MpHumanAvatarMap();
addr SpawnOrFindMpHuman(size_t slot, bool preferSamuels = false, bool* hasDedicated = nullptr, bool requireExactSkin = false);
void ReleaseMpHuman(size_t slot, bool clearPassage = false);
#ifdef ALIENMOD_DEV_TOOLS
void RequestMpHumanSpawnProbe(bool enabled, bool referencePose = false);
void SetMpHumanProbeReferencePose(addr actor);
const char* MpHumanPeerProbeLevel();
#endif
