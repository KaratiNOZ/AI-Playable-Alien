#pragma once

#include "common.h"
#include <cmath>

enum class MpSearchPhase { Empty, Offered, Revealed };

struct MpSearchHint {
  MpSearchPhase phase = MpSearchPhase::Empty;
  ms_t offeredAt = 0;
  V3 center{};
  float radius = 14.f;
  int floor = -1;
};

struct MpSearchHintClock {
  static constexpr ms_t searchTime = 60000, areaTime = 35000;
  static constexpr float cellWidth = 10.f;
  ms_t since = 0, expires = 0;
  MpSearchHint hint{};

  void Tick(ms_t now, const V3* human, bool seen, bool canOffer) {
    if (!human || seen) {
      since = now;
      hint = {};
      return;
    }
    if (hint.phase == MpSearchPhase::Revealed) {
      if (now < expires) return;
      since = now;
      hint = {};
    }
    if (!since) since = now;
    if (canOffer && hint.phase == MpSearchPhase::Empty && now - since >= searchTime) {
      hint.phase = MpSearchPhase::Offered;
      hint.offeredAt = now;
    }
  }

  void Reveal(ms_t now, const V3& human, int floor) {
    if (hint.phase != MpSearchPhase::Offered) return;
    const auto cellCenter = [](float coordinate) { return (std::floor(coordinate / cellWidth) + .5f) * cellWidth; };
    hint.center = {cellCenter(human.x), human.y, cellCenter(human.z)};
    hint.floor = floor;
    hint.phase = MpSearchPhase::Revealed;
    expires = now + areaTime;
  }
};
