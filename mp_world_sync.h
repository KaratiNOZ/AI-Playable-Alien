#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace MpWorldSync {
enum Kind : uint32_t { PlankFall = 1, DoorLocked, DoorUnlocked, DoorOpen, DoorClosed };

constexpr uint32_t kPlankEntity = 0xffa484a0u, kPlankEntered = 0xaf66ad73u;
constexpr uint32_t kDoorOpening = 0xb38e4fa7u, kDoorClosing = 0x934ce6e9u;
constexpr size_t kMaxFacts = 2049, kBatch = 64;

struct Fact {
  uint32_t entity = 0, instance = 0, revision = 0;
  Kind kind = PlankFall;
};
static_assert(sizeof(Fact) == 16);

inline bool DoorLock(Kind kind) { return kind == DoorLocked || kind == DoorUnlocked; }
inline bool DoorMotion(Kind kind) { return kind == DoorOpen || kind == DoorClosed; }
inline bool Door(Kind kind) { return DoorLock(kind) || DoorMotion(kind); }
inline bool ClearAvatarPassage(bool crossing, bool crouched, bool held, float distance, float height) {
  if (crossing) return true;
  if (height >= 1.4f) return false;
  return held ? distance < 1.65f : crouched && distance < 1.1f;
}
inline bool AvatarDropping(float previousHeight, float height, uint64_t stepMs) {
  return stepMs >= 40 && stepMs <= 150 && previousHeight - height > 0.003f * float(stepMs);
}
inline bool Valid(const Fact& fact) {
  return fact.entity && fact.instance &&
      (Door(fact.kind) || (fact.kind == PlankFall && fact.entity == kPlankEntity));
}
inline bool SameTarget(const Fact& a, const Fact& b) {
  return Door(a.kind) == Door(b.kind) && DoorMotion(a.kind) == DoorMotion(b.kind) &&
      a.entity == b.entity && a.instance == b.instance;
}

struct Entry {
  Fact fact;
  bool applied = false;
  uint64_t retryAt = 0;
  bool wasLocked = false;
};

struct Journal {
  uint32_t revision = 0;
  std::vector<Entry> entries;

  Entry* Find(const Fact& fact) {
    const auto it = std::find_if(entries.begin(), entries.end(), [&](const Entry& entry) {
      return SameTarget(entry.fact, fact);
    });
    return it == entries.end() ? nullptr : &*it;
  }
  bool Record(Fact fact) {
    if (!Valid(fact)) return false;
    auto* entry = Find(fact);
    if ((entry && entry->fact.kind == fact.kind) || (!entry && entries.size() >= kMaxFacts)) return false;
    fact.revision = ++revision;
    const bool wasLocked = fact.kind == DoorLocked || (entry && entry->wasLocked);
    if (entry) *entry = {fact, true, 0, wasLocked};
    else entries.push_back({fact, true, 0, wasLocked});
    return true;
  }
  bool Receive(const Fact& fact) {
    if (!Valid(fact) || !fact.revision) return false;
    auto* entry = Find(fact);
    if ((entry && entry->fact.revision >= fact.revision) ||
        (!entry && entries.size() >= kMaxFacts)) return false;
    const bool alreadyApplied = entry && entry->applied && entry->fact.kind == fact.kind;
    if (entry) *entry = {fact, alreadyApplied};
    else entries.push_back({fact});
    return !alreadyApplied;
  }
};
}  // namespace MpWorldSync
