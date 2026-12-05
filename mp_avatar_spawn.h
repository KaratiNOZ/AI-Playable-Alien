#pragma once

#include "common.h"
#include <array>

// The staged SCI_HospitalLower package supplies these four Character nodes.
inline constexpr std::array<uint32_t, 4> kMpHumanAvatarIds{
  0xB498B7BDu, 0x077A042Au, 0x140D0EBBu, 0x635DE331u,
};
inline constexpr uint32_t kMpAvatarSpawnOut = 0xBE083A2Fu;
inline constexpr uint32_t kMpAvatarDespawnOut = 0xF25495B1u;

bool MpHumanAvatarMap();
addr SpawnOrFindMpHuman(size_t slot);
void ReleaseMpHuman(size_t slot);
#ifdef ALIENMOD_DEV_TOOLS
void RequestMpHumanSpawnProbe(bool enabled, bool referencePose = false);
void SetMpHumanProbeReferencePose(addr actor);
const char* MpHumanPeerProbeLevel();
#endif
