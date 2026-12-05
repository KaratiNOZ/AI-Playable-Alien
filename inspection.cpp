// Player entry points into the game's hiding-place and suspicious-item trees.
#include "game.h"
#include "state.h"
#include "interceptor.h"
#include "mp.h"
#include <map>
#include <algorithm>
#include <cmath>

std::string LevelCurrentName();

namespace {
constexpr int kHighInspection = 1, kDeskInspection = 2, kBedInspection = 3;
struct InspectionPoint {
  const char* level;
  uint32_t top, entity, instance;
  V3 position;
  int kind;
  uint32_t jobInstance;
  V3 furnitureCenter{};
  uint32_t furnitureGroup = 0;  // Two approach sides of the same object.
};
#include "data/inspection_points.inc"
const char* InspectionName(const InspectionPoint& point) {
  if (point.kind == kDeskInspection) return "table";
  if (point.kind == kBedInspection) return "bed";
  return point.kind == kHighInspection ? "locker" : "low hiding place";
}
bool IsUnderFurniture(const InspectionPoint& point) {
  return point.kind == kDeskInspection || point.kind == kBedInspection;
}
bool FurnitureApproachClear(const InspectionPoint& point, const V3& from) {
  if (!point.furnitureGroup) return true;
  bool clear = false;
  Safe([&] {
    const V3& p = point.position;
    const V3& c = point.furnitureCenter;
    float floor = 0;
    if (!RayDown(p.x, p.y + .45f, p.z, .9f, floor) || std::fabs(floor - p.y) > .23f) return;
    V3 hit;
    if (RayHit({from.x, from.y + .7f, from.z}, {p.x, floor + .7f, p.z}, hit)) return;
    // Check that this side has a gap near the floor and a surface above it.
    // The same model can be placed against walls or filled with other props.
    const V3 below{c.x, c.y + .28f, c.z};
    if (RayHit({p.x, floor + .28f, p.z}, below, hit)) return;
    clear = RayHit(below, {c.x, c.y + 1.38f, c.z}, hit);
  });
  return clear;
}
struct GameInput {
  addr npc=0, loco=0;
  int camera=0;
  bool available=false, photo=false, paused=false, forced=false, moving=false, rawAny=false, network=false, itemGate=false;
  bool lockerGate=false;
};
GameInput input;
std::atomic<unsigned> resetEpoch{0};
unsigned seenEpoch=0;
std::atomic<bool> unloading{false};
std::atomic<bool> allowActions{false};
addr actor = 0;
int candidate = -1;
ms_t phaseAt = 0, tickAt = 0, scanAt = 0;
ms_t inspectionElapsed = 0;
// Display estimates until a complete native run of each kind is measured.
// ChallengeMap16: the low animation took 13.338 s from native start to finish.
// HospitalLower: the desk animation took 4.367 s from native start to finish.
ms_t lowInspectionDuration = 13340, highInspectionDuration = 9800, furnitureInspectionDuration = 4370;
bool cancel = false;
bool armed = true;  // после завершения нужно отпустить F, иначе сразу повтор
constexpr uint32_t kLockerJob = 0xA0B403D8u, kLockerTask = 0xC17751CFu;
constexpr uint32_t kSystematicSearchRole = 3;
constexpr addr kPerformRoleNodeVt = 0x012b6658;
constexpr addr kLockerJobEntityVt = 0x01283188, kLockerTaskEntityVt = 0x012a72e0;
std::atomic<addr> lockerActor{0}, lockerRole{0};
std::atomic<uint32_t> lockerInstance{0};
std::atomic<bool> lockerFinished{false};
std::atomic<bool> lockerGateSeen{false}, lockerPickSeen{false};
std::atomic<unsigned> lockerSelectionTrace{0};
bool lockerBranchHook = false;
ms_t lockerStarted = 0;
// The behaviour gate is shared; only the actor and record armed by F may use it.
NativeItemInspection itemCandidate{}, itemInspection{};
std::atomic<addr> itemActor{0}, itemStage{0}, itemRecord{0};
std::atomic<bool> itemCompleted{false}, itemFacingReady{false};
addr itemPrimary = 0;
uint8_t itemPrimarySerial = 0;
ms_t flareInspectionDuration = 10400, noisemakerInspectionDuration = 10400;
ms_t itemCloseAt = 0;
ms_t nextItemTrace = 0;
// Catalog indices identify level + entity + instance; never share a timeout
// between neighbouring hiding places. Owned exclusively by the game callback.
std::map<uint64_t,ms_t> inspectedUntil;
constexpr ms_t kInspectionCooldownMs=120000;
uint64_t CooldownKey(int point) {
  const uint32_t group = kInspectionPoints[point].furnitureGroup;
  return group ? (uint64_t(group) | 0x100000000ull) : uint64_t(point);
}
int CooldownSeconds(int point, ms_t now) {
  if (!input.network || point<0) return 0;
  const auto it=inspectedUntil.find(CooldownKey(point));
  return it==inspectedUntil.end() || it->second<=now ? 0 : int((it->second-now+999)/1000);
}

void Release(addr ref) {
  volatile LONG* rc = reinterpret_cast<volatile LONG*>(ref + 4);
  for (LONG v = *rc; v > 1; v = *rc)
    if (InterlockedCompareExchange(rc, v-1, v) == v) return;
}
bool LoadedLockerEntity(uint32_t entity, uint32_t instance) {
  addr ref = 0;
  bool found = false;
  Safe([&] {
    const uint32_t key[2] = { entity, instance };
    if (const addr em = rp(VA(va::EntityManagerPtr))) Fn<FindEntityFn>(va::FindEntity)(em, &ref, key);
    // FindEntity returns the live entities, whose types differ from the
    // CATHODE descriptors that constructed them.
    const addr type = entity == kLockerJob ? kLockerJobEntityVt : kLockerTaskEntityVt;
    found = ref && Alive(rp(ref + 0xc), type);
  });
  if (ref) Release(ref);
  return found;
}
bool PrepareLockerTask(const InspectionPoint& point) {
  const uint32_t instance = point.jobInstance;
  addr ref = 0;
  bool ready = false;
  Safe([&] {
    const addr em = rp(VA(va::EntityManagerPtr));
    const addr registry = rp(VA(va::TaskRegistry));
    if (!em || !registry) return;
    const uint32_t taskKey[] = {kLockerTask, instance};
    const uint32_t jobKey[] = {kLockerJob, instance};
    Fn<FindEntityFn>(va::FindEntity)(em, &ref, taskKey);
    const addr entity = ref ? rp(ref + 0xc) : 0;
    if (!Alive(entity, kLockerTaskEntityVt)) return;
    const addr slot = rp(entity + 0x24);
    if (!slot) return;
    const bool create = !rp(slot);
    if (create) {
      // Native Task setup: construct the shared task, configure it from
      // the authored entity, then add it to the resolved job's registry.
      using TaskSetupFn = void(__thiscall*)(addr,const addr*);
      Fn<TaskSetupFn>(va::TaskSetupA)(entity + 0x20, &ref);
      if (!rp(slot)) return;
      Fn<TaskSetupFn>(va::TaskSetupB)(entity + 0x20, &ref);
      using RegisterTaskFn = bool(__thiscall*)(addr,addr,const uint32_t*);
      if (!Fn<RegisterTaskFn>(va::RegisterTask)(registry, slot, jobKey)) {
        Fn<void(__fastcall*)(addr)>(va::ReleaseRef)(slot);
        return;
      }
    }
    const addr task = rp(slot);
    const addr job = task ? rp(task + 0x18) : 0;
    if (!job || rp(job + 4) != kLockerJob || rp(job + 8) != instance) return;
    const uint32_t state = rd<uint32_t>(task + 0x24);
    ready = state && state != 8 && !rp(task + 0x1c) && !rp(task + 0x20);
    // The low locker template overrides the normal FlareTask arrival distance.
    if (ready && IsUnderFurniture(point) && rf(task + 0x40) == 0.f)
      wf(task + 0x40, .6f);
    if (ready && create) Log("inspection-tree: locker initialized authored task %08X", instance);
  });
  if (ref) Release(ref);
  return ready;
}
addr LockerRole(addr manager) {
  if (!manager) return 0;
  const addr begin = rp(manager + 4), end = rp(manager + 8);
  if (!begin || end < begin || end - begin > 256 || ((end - begin) & 3)) return 0;
  for (addr slot = begin; slot != end; slot += 4) {
    const addr role = rp(slot);
    if (role && rd<uint32_t>(role + 0xc) == kSystematicSearchRole &&
        (rd<uint32_t>(role + 8) & 0x00ffffffu) == kSystematicSearchRole && rp(role + 0x14) == manager)
      return role;
  }
  return 0;
}
bool OwnLockerJob(addr manager, uint32_t instance) {
  return manager && instance &&
      rd<uint32_t>(manager + 0x448) == kLockerJob && rd<uint32_t>(manager + 0x44c) == instance &&
      rd<uint32_t>(manager + 0x458) == kLockerTask && rd<uint32_t>(manager + 0x45c) == instance;
}
void EndLocker() {
  lockerActor = 0;  // let the BML branch shut down with its native critical speed
  const uint32_t instance = lockerInstance.exchange(0);
  const addr role = lockerRole.exchange(0);
  lockerStarted = 0;
  if (!instance || !actor || actor != input.npc) return;
  const addr manager = rp(actor + 0x34dc);
  // Finish the owned approach before removing the forced job. This is the
  // same immediate stop the tree calls on exit. Otherwise the manual move
  // node can resume while the job still owns its path-following request.
  if (OwnLockerJob(manager, instance) && role && LockerRole(manager) == role) {
    const addr driver = rp(manager + 0x424);
    const addr task = rp(role + 0x30);
    const addr key = task ? rp(task + 0x18) : 0;
    if (driver && rp(driver + 4) == role && key &&
        rp(key + 4) == kLockerJob && rp(key + 8) == instance) {
      Fn<void(__thiscall*)(addr,uint32_t)>(va::StopRoleMove)(role,1);
      Log("inspection-tree: released locker movement before returning control");
    }
  }
  if (OwnLockerJob(manager, instance))
    Fn<void(__thiscall*)(addr,uint32_t,uint32_t)>(va::ClearJob)(manager,kLockerJob,instance);
}
void Forget() {
  EndLocker();
  inspectionElapsed = 0;
  cancel = false;
  armed = false;
  itemActor = 0;
  itemPrimary = 0;
  itemCloseAt = 0;
  itemInspection = {};
  g_inspecting = false;
  g_inspectionHint = 0;
  g_itemHintKind = 0;
  g_inspectionProgress = 0;
}
void Restore() {
  if (itemPrimary && actor == input.npc && rp(actor + 0x36c) == itemPrimary &&
      rd<uint8_t>(itemPrimary + 0x1a) == 74 && rd<uint8_t>(itemPrimary + 0x19) == itemPrimarySerial) {
    itemActor = 0;
    Fn<PrimToIdleFn>(va::PrimToIdle)(itemPrimary);
  }
  Forget();
}
bool Available() {
  return input.available;
}
// CATHODE acquires its own entity-manager locks. This function must only run
// on the game thread: the scheduler holds JsLock while invoking its tasks,
// and querying entities there deadlocks against game callbacks needing JsLock.
void InspectionGameTick() {
  if (!input.network) inspectedUntil.clear();
  g_inspectionCooldown=0;
  const unsigned epoch=resetEpoch.load();
  if (actor != input.npc || seenEpoch!=epoch) {
    Forget(); actor=input.npc; seenEpoch=epoch; candidate=-1; scanAt=0;
  }
  const bool held = HeldK(K_SEARCH);
  if (!held) armed = true;
  if (g_inspecting) {
    const bool walk = Down('W') || Down('A') || Down('S') || Down('D') ||
        Down(VK_UP) || Down(VK_DOWN) || Down(VK_LEFT) || Down(VK_RIGHT);
    if ((!held || walk || !allowActions) && !input.photo && !input.paused) cancel = true;
    g_inspectionHint = itemInspection.item ? 7 : lockerStarted ? 3 : kLockerApproachHint;
    return;
  }
  if (g_itemLog.load()) {
    static ms_t dbgAt = 0;
    const ms_t now = NowMs();
    if (now - dbgAt > 2000) {
      dbgAt = now;
      if (npc) Safe([&] { ItemsDebugLog(rv3(npc + 0x70)); });
      Log("item-scan: avail %d tree %d unload %d cam %d ai %d duct %d stay %d backstage %d crawl %d",
          int(input.available), int(input.itemGate), int(unloading.load()), input.camera, aiMode, int(ductOn),
          int(vent.stay), int(alienBackstage), int(ventCrawl.load()));
    }
  }
  if (!Available() || unloading) { candidate = -1; itemCandidate = {}; g_inspectionHint = 0; return; }
  const ms_t now = NowMs();
  if (now - scanAt >= 200) {
    scanAt = now;
    candidate = -1;
    itemCandidate = {};
    const V3 pos = rv3(actor + 0x70);
    std::string level = LevelCurrentName();
    if (_strnicmp(level.c_str(), "Production\\", 11) == 0) level.erase(0,11);
    float best = 2.6f;
    static ms_t unavailableAt = 0;
    for (size_t i=0; i<std::size(kInspectionPoints); ++i) {
      const auto& p = kInspectionPoints[i];
      if (_stricmp(level.c_str(), p.level) != 0) continue;
      const float d = std::hypot(pos.x-p.position.x, pos.z-p.position.z);
      if (d >= best || (IsUnderFurniture(p) && d >= 1.4f) ||
          std::fabs(pos.y-p.position.y) > 1.2f) continue;
      if (!FurnitureApproachClear(p, pos)) continue;
      const bool ready = input.lockerGate && lockerBranchHook;
      const bool jobLoaded = ready && LoadedLockerEntity(kLockerJob, p.jobInstance);
      const bool taskLoaded = jobLoaded && LoadedLockerEntity(kLockerTask, p.jobInstance);
      if (!taskLoaded) {
        if (held && now - unavailableAt >= 5000) {
          unavailableAt = now;
          Log("inspection-tree: unavailable locker %08X gate=%d hook=%d job=%d task=%d",
              p.jobInstance, int(input.lockerGate), int(lockerBranchHook), int(jobLoaded), int(taskLoaded));
        }
        continue;
      }
      candidate = int(i); best = d;
    }
    NativeItemInspection selected{};
    if (input.itemGate && FindNativeThrownItem(actor, selected)) {
      const float distance = std::hypot(pos.x - selected.position.x, pos.z - selected.position.z);
      if (distance < best && std::fabs(pos.y - selected.position.y) <= 2.5f) {
        candidate = -1;
        itemCandidate = selected;
        best = distance;
      }
    }
    // Revalidation evidence: one line per candidate transition, not per scan.
    static int logged = -1;
    const int logId = itemCandidate.item ? -2 : candidate;
    if (logId != logged) {
      logged = logId;
      if (itemCandidate.item) Log("inspection: item nearby kind %d dist=%.2f (level=%s)", itemCandidate.kind, best, level.c_str());
      else if (candidate < 0) Log("inspection: nothing nearby (level=%s)", level.c_str());
      else {
        const auto& p = kInspectionPoints[candidate];
        Log("inspection: %s nearby entity=%08X:%08X dist=%.2f (level=%s)",
            InspectionName(p), p.entity, p.instance, best, level.c_str());
      }
    }
  }
  if (itemCandidate.item) {
    g_inspectionHint = itemCandidate.kind == 2 ? 6 : 5;
    g_itemHintKind = itemCandidate.kind;
  } else {
    g_inspectionHint = 0;
    if (candidate >= 0) {
      const int kind = kInspectionPoints[candidate].kind;
      if (kind == kBedInspection) g_inspectionHint = kBedInspectHint;
      else if (kind == kDeskInspection) g_inspectionHint = kDeskInspectHint;
      else g_inspectionHint = kind == kHighInspection ? 1 : 2;
    }
    g_itemHintKind = 0;
  }
  g_inspectionCooldown=CooldownSeconds(candidate,now);
  if (g_inspectionCooldown>0) { g_inspectionHint=4; return; }
  if (!allowActions || !held || !armed || (candidate < 0 && !itemCandidate.item) || input.moving || input.rawAny || input.paused) return;
  if (itemCandidate.item) {
    NativeItemInspection selected{};
    if (!input.itemGate || !FindNativeThrownItem(actor, selected) ||
        selected.stage != itemCandidate.stage || selected.item != itemCandidate.item) return;
    const V3 pos = rv3(actor + 0x70);
    if (std::hypot(pos.x - selected.position.x, pos.z - selected.position.z) >= 2.6f ||
        std::fabs(pos.y - selected.position.y) > 2.5f) return;
    itemInspection = selected;
    cancel = false;
    g_inspectionProgress = 0;
    phaseAt = tickAt = now;
    nextItemTrace = now + 4000;
    itemCompleted = false;
    itemFacingReady = false;
    itemStage = selected.stage;
    itemRecord = selected.item;
    itemActor = actor;
    g_inspecting = true;
    g_inspectionHint = 7;
    Log("inspection-tree: requested item=%08X stage=%u originKnown=%d",
        unsigned(selected.item), unsigned(selected.progress), int(selected.originKnown));
    return;
  }
  const auto& point = kInspectionPoints[candidate];
  if (!FurnitureApproachClear(point, rv3(actor + 0x70))) return;
  const addr manager = rp(actor + 0x34dc);
  const addr role = LockerRole(manager);
  if (!input.lockerGate || !lockerBranchHook || !role ||
      rp(role + 0x30) || rp(role + 0x74) || rp(manager + 0x448) || rp(manager + 0x44c)) {
    armed = false;
    Log("inspection-tree: locker role unavailable");
    return;
  }
  if (!LoadedLockerEntity(kLockerJob, point.jobInstance) || !PrepareLockerTask(point)) {
    armed = false;
    Log("inspection-tree: locker task could not be prepared %08X", point.jobInstance);
    return;
  }
  // Same manager request as the authored NPC_ForceNextJob. No callback entity
  // is required because the mod observes the manager's completion function.
  using QueueJobFn = void(__thiscall*)(addr,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t);
  Fn<QueueJobFn>(va::QueueJob)(manager,kLockerJob,point.jobInstance,kLockerTask,point.jobInstance,0,0,0);
  if (!OwnLockerJob(manager, point.jobInstance)) return;
  cancel = false;
  g_inspectionProgress = 0;
  phaseAt = tickAt = now;
  lockerFinished = false;
  lockerGateSeen = false;
  lockerPickSeen = false;
  lockerSelectionTrace = 0;
  lockerRole = role;
  lockerInstance = point.jobInstance;
  lockerActor = actor;
  g_inspecting = true;
  g_inspectionHint = kLockerApproachHint;
  Log("inspection-tree: requested %s task=%08X:%08X", InspectionName(point),
      kLockerTask, point.jobInstance);
}
float ItemFacingDelta(addr character, const V3& position) {
  const V3 body = rv3(character + 0x70);
  const float dx = position.x - body.x, dz = position.z - body.z;
  if (std::hypot(dx, dz) <= .1f) return 0.f;
  return WrapPi(std::atan2(dx, dz) - rf(character + 0x174));
}

void AdvanceInspection() {
  if (!g_inspecting) return;
  if (!actor || actor != input.npc) return Forget();
  const ms_t now = NowMs();
  if (input.photo || input.paused) {
    phaseAt += now - tickAt;
    if (itemCloseAt) itemCloseAt += now - tickAt;
    tickAt = now;
    return;
  }
  const ms_t frameElapsed = now - tickAt;
  tickAt = now;
  if (unloading || input.forced || !Available() || cancel || !allowActions) {
    if (lockerActor.load()) {
      Log("inspection-tree: locker cancelled gate=%d picked=%d animation=%d",
          int(lockerGateSeen.load()), int(lockerPickSeen.load()), int(lockerStarted != 0));
    }
    Log("inspection: cancelled; progress discarded");
    return Restore();
  }
  if (itemInspection.item) {
    const ms_t elapsed = now - phaseAt;
    const bool flare = itemInspection.kind == 1;
    ms_t& duration = flare ? flareInspectionDuration : noisemakerInspectionDuration;
    if (itemCompleted.load()) {
      int band = -1;
      float bearing = 0.f;
      if (itemInspection.originKnown)
        ItemEstimate(itemInspection.position, itemInspection.origin, band, bearing);
      g_itemResultKind = itemInspection.kind ? itemInspection.kind : 1;
      g_itemResultBand = band;
      g_itemResultBearing = bearing;
      g_itemResultUntil = now + 12000;
      const ms_t durationMeasured = itemCloseAt ? now - itemCloseAt : 0;
      if (durationMeasured >= 1000) duration = durationMeasured;
      Log("inspection-tree: item=%08X complete band=%d bearing=%.2f duration_ms=%lld",
          unsigned(itemInspection.item), band, bearing, durationMeasured);
      return Restore();
    }
    NativeItemInspection selected{};
    if (!input.itemGate || !ReadNativeItemInspection(actor, selected) ||
        selected.stage != itemInspection.stage || selected.item != itemInspection.item || elapsed > 45000) {
      Log("inspection-tree: item changed or timed out; progress discarded");
      return Forget();
    }
    if (!itemFacingReady.load()) {
      const addr action = rp(actor + 0x36c);
      if (!action || rd<uint8_t>(action + 0x1a) != 1) {
        if (elapsed > 2500) return Forget();
        return;
      }
      const float facing = ItemFacingDelta(actor, selected.position);
      if (!std::isfinite(facing)) return Forget();
      if (std::fabs(facing) > .12f) {
        const float dt = float(std::clamp(frameElapsed, ms_t(0), ms_t(50))) * .001f;
        const float step = std::clamp(facing * (1.f - std::exp(-13.f * dt)), -7.f * dt, 7.f * dt);
        wf(actor + 0x174, WrapPi(rf(actor + 0x174) + step));
        return;
      }
      itemFacingReady = true;
      Log("inspection-tree: item=%08X facing ready", unsigned(selected.item));
    }
    if (const addr action = rp(actor + 0x36c); action && rd<uint8_t>(action + 0x1a) == 74) {
      itemPrimary = action;
      itemPrimarySerial = rd<uint8_t>(action + 0x19);
      // The close animation starts after any native approach or turn.
      if (selected.progress == 4 && !itemCloseAt) itemCloseAt = now;
    }
    if (selected.progress != itemInspection.progress || now >= nextItemTrace) {
      const addr action = rp(actor + 0x36c);
      Log("inspection-tree: item=%08X stage=%u primary=%d flags=%02X elapsed_ms=%lld",
          unsigned(selected.item), unsigned(selected.progress), action ? int(rd<uint8_t>(action + 0x1a)) : -1,
          action ? unsigned(rd<uint8_t>(action + 8)) : 0u, elapsed);
      itemInspection.progress = selected.progress;
      nextItemTrace = now + 4000;
    }
    const ms_t progressElapsed = itemCloseAt ? now - itemCloseAt : 0;
    g_inspectionProgress = std::min(.99f, float(progressElapsed) / float(duration));
    return;
  }
  if (candidate < 0) return Forget();
  const auto& point = kInspectionPoints[candidate];
  ms_t& duration = IsUnderFurniture(point) ? furnitureInspectionDuration :
                   point.kind == kHighInspection ? highInspectionDuration : lowInspectionDuration;
  if (lockerFinished.load()) {
    if (!lockerStarted) return Forget();
    inspectionElapsed += frameElapsed;
    if (inspectionElapsed >= 1000) duration = inspectionElapsed;
    if (input.network) inspectedUntil[CooldownKey(candidate)] = now + kInspectionCooldownMs;
    Log("inspection-tree: %s completed while F held", InspectionName(point));
    return Forget();
  }
  const addr role = lockerRole.load();
  const addr manager = rp(actor + 0x34dc);
  if (!role || LockerRole(manager) != role || !OwnLockerJob(manager, lockerInstance.load()))
    return Forget();
  const addr jobRef = rp(role + 0x30);
  const addr key = jobRef ? rp(jobRef + 0x18) : 0;
  const bool assigned = key && rp(key + 4) == kLockerJob && rp(key + 8) == lockerInstance.load();
  if (assigned) {
    const addr action = rp(actor + 0x36c);
    if (!lockerStarted && action && rd<uint8_t>(action + 0x1a) == 18) {
      lockerStarted = now;
      Log("inspection-tree: %s animation started after %lld ms", InspectionName(point), now - phaseAt);
    }
    if (lockerStarted) {
      if (lockerStarted != now) inspectionElapsed += frameElapsed;
      g_inspectionProgress = std::min(.99f, float(inspectionElapsed) / float(duration));
    }
  }
  const ms_t startupLimit = assigned ? 15000 : 3500;
  if ((!lockerStarted && now - phaseAt > startupLimit) || now - phaseAt > 45000) {
    Log("inspection-tree: locker task timed out gate=%d picked=%d enabled=%u roleStatus=%u task=%08X animation=%d",
        int(lockerGateSeen.load()), int(lockerPickSeen.load()),
        unsigned(rd<uint8_t>(role + 4)), unsigned(rd<uint32_t>(role + 0x74)),
        unsigned(jobRef), int(lockerStarted != 0));
    return Forget();
  }
}
void OnLockerGateLeave(Invocation& inv) {
  const addr requested = lockerActor.load();
  if (!requested || inv.arg[0] != requested || unloading.load() || !allowActions.load() ||
      lockerFinished.load()) return;
  const auto& gates = multi[G_LOCKER_INSPECT];
  if (std::find(gates.begin(), gates.end(), inv.ecx) == gates.end()) return;
  const addr kids = rp(inv.ecx + 0xc);
  const addr node = kids ? rp(kids + 4) : 0;
  if (!Alive(node, kPerformRoleNodeVt) || rd<uint32_t>(node + 8) != kSystematicSearchRole) return;
  const addr manager = rp(requested + 0x34dc);
  const addr role = lockerRole.load();
  if (role && LockerRole(manager) == role && OwnLockerJob(manager, lockerInstance.load())) {
    // The tag's upper byte can vary between live actors. Bind this mod's
    // node to the selected actor's exact registered tag before it runs.
    const uint32_t tag = rd<uint32_t>(role + 8);
    if (rd<uint32_t>(node + 0xc) != tag) wr<uint32_t>(node + 0xc, tag);
    lockerGateSeen = true;
    inv.replaceRet(1);
  }
}
void OnLockerRolePick(Invocation& inv) {
  const addr requested = lockerActor.load();
  const addr role = lockerRole.load();
  if (!requested || !role || inv.cpu->esi != role || rp(role + 0x10) != requested ||
      unloading.load() || !allowActions.load() || lockerFinished.load()) return;
  const addr manager = rp(role + 0x14);
  if (rp(requested + 0x34dc) != manager || !OwnLockerJob(manager, lockerInstance.load())) return;
  // At 76EA20 CMP has already tested for the idle role. Take the same
  // forced-task path without changing the registered search role's type.
  inv.cpu->eflags |= 0x40;
  lockerPickSeen = true;
}
void OnLockerJobCleared(Invocation& inv) {
  const addr requested = lockerActor.load();
  const uint32_t instance = lockerInstance.load();
  if (!requested || !instance || inv.ra != VA(va::RaJobCleared) ||
      inv.arg[0] != kLockerJob || inv.arg[1] != instance ||
      inv.ecx != rp(requested + 0x34dc) || !OwnLockerJob(inv.ecx, instance)) return;
  lockerFinished = true;
}
void OnInspectionCooldownCheck(Invocation& inv) {
  if (inv.ra != VA(va::RaCooldownCheck) || inv.retval() != 0) return;
  const addr character = lockerActor.load();
  const addr role = lockerRole.load();
  const uint32_t instance = lockerInstance.load();
  if (!character || !role || !instance || inv.ecx != role + 0x94 || inv.cpu->esi != role ||
      unloading.load() || !allowActions.load() || lockerFinished.load()) return;
  const addr manager = rp(character + 0x34dc);
  if (!OwnLockerJob(manager, instance) || !inv.cpu->edi) return;
  const addr task = rp(inv.cpu->edi);
  if (!task || task != rp(role + 0x30) || rp(task + 0x1c) != role) return;
  const addr key = rp(task + 0x18);
  if (!key || rd<uint32_t>(key + 4) != kLockerJob || rd<uint32_t>(key + 8) != instance) return;

  // Test of the role-wide cooldown after the normal region and task checks.
  // The per-spot multiplayer cooldown is checked before the F job is queued.
  inv.replaceRet(1u);
  if (!(lockerSelectionTrace.fetch_or(4u) & 4u))
    Log("inspection-tree: manual inspection %08X bypassed native role cooldown (%.1f s left)",
        instance, double(rf(role + 0x98)) - rd<double>(VA(va::GameTimeD)));
}
void OnLockerJobResolved(Invocation& inv) {
  if (!lockerActor.load() || inv.cpu->esi != lockerRole.load() ||
      (lockerSelectionTrace.fetch_or(1) & 1)) return;
  Log("inspection-tree: locker job interface=%08X", unsigned(inv.cpu->edi));
}
void OnLockerTaskEligibility(Invocation& inv) {
  if (!lockerActor.load() || inv.cpu->esi != lockerRole.load() ||
      (lockerSelectionTrace.fetch_or(2) & 2)) return;
  const addr task = inv.cpu->edi ? rp(inv.cpu->edi) : 0;
  const addr definition = task ? rp(task + 0x18) : 0;
  Log("inspection-tree: locker initial task=%08X accepted=%d state=%u owner=%08X pending=%08X type=%u flags=%u",
      unsigned(task), int((inv.cpu->ebx & 0xff) != 0),
      task ? unsigned(rd<uint32_t>(task + 0x24)) : 0,
      task ? unsigned(rp(task + 0x1c)) : 0, task ? unsigned(rp(task + 0x20)) : 0,
      definition ? unsigned(rd<uint32_t>(definition + 0xc)) : 0,
      definition ? unsigned(rd<uint32_t>(definition + 0x10)) : 0);
}
void OnLockerRoleShutdown(Invocation& inv) {
  if (!inv.arg[0] || !inv.arg[1]) return;
  bool lockerNode = false;
  for (const addr gate : multi[G_LOCKER_INSPECT]) {
    if (!Alive(gate, va::VT_GATE)) continue;
    const addr kids = rp(gate + 0xc);
    if (kids && rp(kids + 4) == inv.ecx) { lockerNode = true; break; }
  }
  if (!lockerNode) return;
  const addr manager = rp(inv.arg[0] + 0x34dc);
  const addr role = LockerRole(manager);
  const addr driver = manager ? rp(manager + 0x424) : 0;
  if (role && driver && rp(driver + 4) == role) return;
  // The critical shutdown path dereferences manager+0x424 even when the
  // job was never accepted. Carry out just the tree node's state transition.
  wr<uint32_t>(inv.arg[1] + 0x24, inv.arg[2]);
  wr<uint32_t>(inv.arg[1] + 4, 7);
  inv.skip = true;
  inv.skipPop = 12;
}
void OnItemGateLeave(Invocation& inv) {
  const addr requestedActor = itemActor.load();
  if (!requestedActor) return;  // the BML gate defaults to false
  if (std::find(multi[G_ITEM_INSPECT].begin(), multi[G_ITEM_INSPECT].end(), inv.ecx) ==
      multi[G_ITEM_INSPECT].end()) return;
  NativeItemInspection selected{};
  const bool useTree = inv.arg[0] == requestedActor && !unloading.load() &&
      allowActions.load() && itemFacingReady.load() && !itemCompleted.load() && ReadNativeItemInspection(requestedActor, selected) &&
      selected.stage == itemStage.load() && selected.item == itemRecord.load() && selected.progress <= 6;
  inv.replaceRet(useTree ? 1 : 0);
}

void OnNativeItemTurnEnter(Invocation& inv) {
  const addr requestedActor = itemActor.load();
  if (!requestedActor || inv.arg[0] != requestedActor || unloading.load() || !allowActions.load() ||
      !itemFacingReady.load() || inv.ra != VA(va::RaItemTurn)) return;
  NativeItemInspection selected{};
  if (!ReadNativeItemInspection(requestedActor, selected) || selected.stage != itemStage.load() ||
      selected.item != itemRecord.load() || !(std::fabs(ItemFacingDelta(requestedActor, selected.position)) < .27f)) return;
  // This helper queues a turn even when already facing the item. The tree
  // also supports an empty turn token, as when the actor is on the item.
  inv.skip = true;
  inv.skipPop = 8;
  inv.cpu->eax = 0;
}

void OnNativeItemIntroEnter(Invocation& inv) {
  const addr requestedActor = itemActor.load();
  if (!requestedActor || !itemFacingReady.load() || unloading.load() || !allowActions.load() ||
      inv.ra != VA(va::RaItemIntro) || inv.arg[0] != 0 || inv.ecx != rp(requestedActor + 0x36c) ||
      rd<uint8_t>(inv.ecx + 0x1a) != 1 || !(rd<uint8_t>(inv.ecx + 8) & 4)) return;
  NativeItemInspection selected{};
  if (!ReadNativeItemInspection(requestedActor, selected) || selected.stage != itemStage.load() ||
      selected.item != itemRecord.load() || selected.progress != 1) return;
  // Keep the native stage machine. Its next tick sees the already-finished
  // idle action and advances through the normal initial-reaction exit.
  inv.skip = true;
  inv.skipPop = 8;
  inv.cpu->eax = 0;
}

void OnNativeItemStageEnter(Invocation& inv) {
  const addr requestedActor = itemActor.load();
  if (!requestedActor || inv.arg[0] != 5 || inv.ecx != itemStage.load() ||
      !itemFacingReady.load() || unloading.load() || !allowActions.load() ||
      (inv.ra != VA(va::RaItemStageA) && inv.ra != VA(va::RaItemStageB))) return;
  NativeItemInspection selected{};
  if (!ReadNativeItemInspection(requestedActor, selected) || selected.stage != inv.ecx ||
      selected.item != itemRecord.load() || selected.progress != 4) return;
  // Completing the close reaction normally leads to group wait and search.
  // For F, use the game's finished stage and cooldown at that boundary.
  inv.args[0] = inv.arg[0] = 7;
}

void OnNativeItemStageLeave(Invocation& inv) {
  if (!itemActor.load() || inv.arg[0] != 7 || inv.ecx != itemStage.load()) return;
  Safe([&] {
    if (rp(inv.ecx + 8) == itemActor.load() && rp(inv.ecx + 0x30) == itemRecord.load() &&
        rd<uint32_t>(inv.ecx + 0x34) == 7) itemCompleted = true;
  });
}

void OnGameFrame(Invocation&) {
  static DWORD owner=0;
  const DWORD thread=GetCurrentThreadId();
  if (!owner) { owner=thread; Log("inspection: main-loop owner thread %lu, actions %d",owner,int(allowActions)); }
  if (thread!=owner) return;
  static bool busy=false;
  if (busy) return;
  busy=true;
  // RunCallbacks is a main-loop boundary, outside the locomotion worker jobs.
  // Only copy shared mod input under JsLock. Every native call below runs
  // after releasing it, including entity queries, action creation and cleanup.
  JsLock();
  const bool copied=Safe([] {
    input.npc=npc; input.loco=loco; input.camera=camMode;
    input.photo=photo.on; input.paused=GameMenuPaused();
    input.forced=ForcedRetreatActive(); input.moving=moving; input.rawAny=lastInput.rawAny;
    input.network=ApiNetworkEffective();
    g_apiNetwork=input.network;
    g_apiNpc=npc; g_apiPlayer=player; g_apiLoco=loco; g_apiHugger=hugger;
    input.itemGate=!multi[G_ITEM_INSPECT].empty();
    input.lockerGate=!multi[G_LOCKER_INSPECT].empty();
    input.available=npc && loco && camMode!=0 && !hugger && aiMode==0 && !photo.on &&
        !input.paused && !input.forced && !VentBusy() && !vent.stay && !alienBackstage &&
        !ductOn && !ventCrawl && !autoDuctPath && !turnFollowBody && attack.until<=NowMs();
  });
  JsUnlock();
  ApiGameTick();
  if (copied) {
    const bool ok=Safe([] {
      if (unloading) { Restore(); return; }
      ItemsGameTick();
      InspectionGameTick();
      AdvanceInspection();
    });
    if (!ok) { unloading=true; Log("inspection: native call failed; feature stopped"); }
  }
  busy=false;
}
}
bool ItemInspectionActive() { return itemActor.load() != 0; }
bool LockerInspectionActive() { return lockerActor.load() != 0; }
void InspectionReset() {
  itemActor=0;
  lockerActor=0;
  ++resetEpoch;
  g_inspectionHint=0;
  g_inspectionProgress=0;
  g_itemHintKind=0;
  g_itemResultUntil=0;
  ItemsReset();
}
void InspectionSetActions(bool on) {
  allowActions=on;
  g_inspectionActions=on;
  ApiEvent(AMEVT_ACTIONS_CHANGE, uint32_t(on));
  Log("inspection: actions %d", int(on));
}
void InspectionPrepareUnload() { unloading=true; }
void InspectionRestorePaused() { unloading=true; }

static void InstallInspectionCooldownHook() {
  const addr returnSite = VA(va::RaCooldownCheck);
  uint8_t opcode = 0, field = 0;
  int32_t displacement = 0;
  uint32_t prologue = 0;
  if (!returnSite || !SafeRead(returnSite - 5, opcode) || opcode != 0xE8 ||
      !SafeRead(returnSite - 4, displacement)) {
    Log("inspection-tree: native cooldown call not found");
    return;
  }
  const addr timer = returnSite + displacement;
  // The byte at returnSite + 4 is also a native branch target. Hook the
  // called function and use returnSite only to identify the relevant caller.
  if (!InGame(timer) || !SafeRead(timer, prologue) || prologue != 0x41100FF3u ||
      !SafeRead(timer + 4, field) || field != 0x0C ||
      !Interceptor::Attach(timer, nullptr, OnInspectionCooldownCheck, false)) {
    Log("inspection-tree: native cooldown hook unavailable");
    return;
  }
  Log("inspection-tree: native cooldown hook at %08X, caller %08X",
      unsigned(ToVA(timer)), unsigned(va::RaCooldownCheck));
}

void InstallInspection(bool actions) {
  if (!ResolveNeed("Inspection", {{"GateTest", va::GateTest}, {"RolePick", va::RolePick}, {"ClearJob", va::ClearJob}, {"RoleShutdown", va::RoleShutdown}, {"RaJobResolved", va::RaJobResolved}, {"RaTaskEligibility", va::RaTaskEligibility}, {"RaCooldownCheck", va::RaCooldownCheck}, {"NativeTurn", va::NativeTurn}, {"NativeIntro", va::NativeIntro}, {"NativeStage", va::NativeStage}, {"TaskRegistry", va::TaskRegistry}, {"TaskSetupA", va::TaskSetupA}, {"TaskSetupB", va::TaskSetupB}, {"RegisterTask", va::RegisterTask}, {"QueueJob", va::QueueJob}, {"RaJobCleared", va::RaJobCleared}, {"RaItemTurn", va::RaItemTurn}, {"RaItemIntro", va::RaItemIntro}, {"RaItemStageA", va::RaItemStageA}, {"RaItemStageB", va::RaItemStageB}, {"GameTimeD", va::GameTimeD}})) return;

  Interceptor::Attach(VA(va::GateTest), nullptr, OnItemGateLeave);
  Interceptor::Attach(VA(va::GateTest), nullptr, OnLockerGateLeave);
  lockerBranchHook = Interceptor::Attach(VA(va::RolePick), OnLockerRolePick, nullptr) &&
      Interceptor::Attach(VA(va::ClearJob), OnLockerJobCleared, nullptr) &&
      Interceptor::Attach(VA(va::RoleShutdown), OnLockerRoleShutdown, nullptr);
  Interceptor::Attach(VA(va::RaJobResolved), OnLockerJobResolved, nullptr);
  Interceptor::Attach(VA(va::RaTaskEligibility), OnLockerTaskEligibility, nullptr);
  InstallInspectionCooldownHook();
  Interceptor::Attach(VA(va::NativeTurn), OnNativeItemTurnEnter, nullptr);
  Interceptor::Attach(VA(va::NativeIntro), OnNativeItemIntroEnter, nullptr);
  Interceptor::Attach(VA(va::NativeStage), OnNativeItemStageEnter, OnNativeItemStageLeave);
  allowActions=actions;
  g_inspectionActions=actions;
  if (const HMODULE dll=GetModuleHandleA("steam_api.dll"))
    if (const addr callbacks=addr(GetProcAddress(dll,"SteamAPI_RunCallbacks")))
      Interceptor::Attach(callbacks,nullptr,OnGameFrame,false);
}
