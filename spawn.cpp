// spawn.cpp — спавн персонажей уровня (всё, что сделано сущностью Character).
//   F7 — найти (первый раз) / следующий, Shift+F7 — предыдущий, Ctrl+F7 — искать заново,
//   F8 — заспавнить выбранного, Shift+F8 — тот же объект ещё раз.
// Объекты: экземпляры сущностей Character (+0 vt 0x011d08d8, +0x14 интерфейс vt 0x011d0540, +8 handle).
// Поиск — по всей куче процесса в фоновом потоке (без общего замка, игра не тормозит), без дублей.
// Имя объекта игра до спавна не отдаёт (проверено: FindParamString пуст, GUID не резолвится из баз имён).
// Подписываем объект теми, кто появился после спавна — ручного или естественного (хук ядра 0x939dc0);
// имя распространяется на всю группу obj+0xC (один GUID на класс персонажей) — один спавн именует весь класс.
// Источник: hot.js ct2, sp4, sp5 (finished_spawning), lockCtl, cname, лимит пула.
#include "game.h"
#include "interceptor.h"
#include "mp_avatar_spawn.h"
#include "state.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwchar>
#include <map>

std::string LevelCurrentName();
const std::wstring& ModBase();

// Drop the extra reference returned by FindEntity while the level owns the entity.
void ReleaseRef(addr handle) {
  volatile LONG* count = reinterpret_cast<volatile LONG*>(handle + 4);
  for (LONG value = *count; value > 1; value = *count)
    if (InterlockedCompareExchange(count, value - 1, value) == value) return;
}

static ms_t s_startAt = 0;
static uint32_t s_guidFinished = 0;  // ShortGuid("finished_spawning"), передаётся игре по ссылке
static bool s_guidsReady = false;
static bool s_mpHumansEnabled = false;
static addr s_eiThis = 0, s_ctEcx = 0, s_lastTI = 0;
static ms_t s_lastTriggerAt = 0;

struct SpawnObj {
  addr o, h;         // объект сущности и её handle
  uint32_t group;    // GUID класса сущности (obj+0xC): один на весь тип персонажей уровня
  std::string label; // кто появился после спавна
  int spawned;       // сколько раз заспавнили мы
  bool gone;         // объект освобождён/переиспользован
  bool hugger;       // после спавна появился лицехват (тип 5) — источник для «спавн лицехвата»
  bool preview;      // авторский превью-спавн: после подписи персонаж убирается далеко
  std::vector<addr> live;  // персонажи, появившиеся из этого объекта (адрес мог переиспользоваться — сверяем с ActiveChars)
};
static std::vector<SpawnObj> s_objs;
static std::vector<addr> s_claimedChars;  // персонажи, уже приписанные объекту — другие очереди их не видят (JsLock)
static size_t s_sel = 0;
static std::atomic<int> s_scanPct{ -1 };  // -1 — поиск не идёт
static long s_scanGen = 0;               // меняется при сбросе уровня: результаты старого поиска выбрасываем
static bool s_scanDone = false;
static int s_scanNativeAvatars = -1;
static bool s_autoScanned = false;
static std::string s_scannedLevel;
static ms_t s_keysAt = 0, s_recentUntil = 0, s_msgUntil = 0;
static std::string s_msg;

struct SpawnPend { addr o, h; };
struct FinPend { addr h; ms_t at; };
struct LabelPend { addr o; std::vector<addr> before; ms_t at; ms_t deadline; };
// поставить заспавненного в точку: считаем её в потоке игры в момент спавна (луч из центра камеры), переносим, как только
// новый персонаж появился в списке активных (и ещё пару раз — пока физика его не «поймала»)
struct PlacePend { std::vector<addr> before; ms_t until; bool ready; V3 at; float yaw; addr who; int moves; ms_t nextAt; };
static std::vector<PlacePend> s_placeQ;
static std::vector<SpawnPend> s_spawnQ;

static std::vector<FinPend> s_finQ;
static std::vector<LabelPend> s_labelQ;
struct CorePend { addr h; std::vector<addr> before; ms_t at; ms_t deadline; };
static std::vector<CorePend> s_coreQ;  // естественные спавны уровня; доступ под JsLock

struct MpHumanSpawn {
  bool wanted = false;
  bool spawned = false;
  bool retiring = false;
  bool bound = false;
  bool missingReported = false;
  bool clearPassage = false;
  bool parked = false;
  addr parkedActor = 0;
  V3 parkingPosition{};
  ms_t retryAt = 0;
};
static std::array<MpHumanSpawn, kMpHumanAvatarIds.size()> s_mpHumans;
#ifdef ALIENMOD_DEV_TOOLS
static bool s_mpProbeWanted = false, s_mpProbeOwnsSlot = false;
static bool s_mpProbeReferencePose = false;
static addr s_mpProbeActor = 0;
static ms_t s_mpProbeReportAt = 0;
static V3 s_mpProbePosition{};
static float s_mpProbeYaw = 0;
static ms_t s_mpProbeNextPlace = 0;
static unsigned s_mpProbePlaceCount = 0;
static constexpr addr kCreateCharacter = 0x00490e30, kResolveDisplayModel = 0x004907f0;
static constexpr addr kResolveSpawnProfile = 0x008ecc40, kQueueNewCharacter = 0x007a7a20, kQueueLinkedCharacter = 0x007a7a80;
static constexpr addr kFindCompositeByName = 0x00922520, kLookupEntityParameter = 0x008bda00;
static std::atomic<unsigned> s_mpBaselineSamples{0};
static thread_local bool s_mpProbeCallingSpawn = false;
static thread_local const char* s_mpFactoryTrace = nullptr;

static void OnMpFactoryEnter(Invocation& inv) {
  uint32_t entity = 0;
  const bool avatar = s_mpProbeCallingSpawn || (SafeRead(inv.ecx + 0xC, entity) &&
      std::find(kMpHumanAvatarIds.begin(), kMpHumanAvatarIds.end(), entity) != kMpHumanAvatarIds.end());
  if (!avatar && (s_mpBaselineSamples.load(std::memory_order_relaxed) >= 8 ||
      s_mpBaselineSamples.fetch_add(1, std::memory_order_relaxed) >= 8)) return;
  inv.text[0] = 1;
  s_mpFactoryTrace = avatar ? "avatar" : "native";
  Log("mp spawn trace: %s factory enter", s_mpFactoryTrace);
}

static void OnMpFactoryLeave(Invocation& inv) {
  if (!inv.text[0] || !s_mpFactoryTrace) return;
  Log("mp spawn trace: %s factory result=%u", s_mpFactoryTrace, unsigned(uint8_t(inv.retval())));
  s_mpFactoryTrace = nullptr;
}

static void OnMpResolveProfileLeave(Invocation& inv) {
  if (s_mpFactoryTrace)
    Log("mp spawn trace: %s profile=%08X", s_mpFactoryTrace, unsigned(inv.retval()));
}

static void OnMpResolveModelLeave(Invocation& inv) {
  uint32_t model = 0;
  if (s_mpFactoryTrace && SafeRead(inv.arg[1], model))
    Log("mp spawn trace: %s display model found=%u key=%08X", s_mpFactoryTrace, unsigned(uint8_t(inv.retval())), model);
}

static void OnMpFindComposite(Invocation& inv) {
  if (!s_mpFactoryTrace || !inv.arg[1]) return;
  char name[96]{};
  for (size_t i = 0; i + 1 < sizeof name; ++i) {
    if (!SafeRead(inv.arg[1] + i, name[i])) return;
    if (!name[i]) break;
  }
  if (strncmp(name, "DisplayModel:", 13) == 0) Log("mp spawn trace: %s lookup %s", s_mpFactoryTrace, name);
}

static void OnMpLookupParameterLeave(Invocation& inv) {
  if (!s_mpFactoryTrace) return;
  uint32_t key = 0;
  if (!SafeRead(inv.arg[1], key) || (key != 0xC2F24F61u && key != 0x0714F57Cu)) return;
  uint32_t words[3]{};
  const addr parameter = inv.retval();
  if (parameter) for (size_t i = 0; i < 3; ++i) SafeRead(parameter + i * 4, words[i]);
  Log("mp spawn trace: %s param=%08X storage=%08X words=%08X/%08X/%08X",
      s_mpFactoryTrace, key, unsigned(parameter), words[0], words[1], words[2]);
}
static void OnMpQueueNew(Invocation&) {
  if (s_mpFactoryTrace) Log("mp spawn trace: %s queued new character", s_mpFactoryTrace);
}

static void OnMpQueueLinked(Invocation&) {
  if (s_mpFactoryTrace) Log("mp spawn trace: %s queued linked character", s_mpFactoryTrace);
}
#endif
static size_t PendingMpHumanSpawns() {
  return size_t(std::count_if(s_mpHumans.begin(), s_mpHumans.end(), [](const MpHumanSpawn& request) {
    return request.spawned && !request.bound;
  }));
}

// ---- подписи: один подтверждённый спавн именует всю группу ----
// Игра не отдаёт имя дескриптора до спавна (проверено: FindParamString пуст, GUID архетипа не резолвится
// ни из строковых баз, ни из композитов уровня). Зато obj+0xC — общий GUID класса: заспавненный уровень
// или игрок персонаж даёт имя всему классу. Имена копятся в s_groupLabels и применяются при скане.
static std::map<uint32_t,std::string> s_groupLabels;  // доступ под JsLock
static std::vector<uint32_t> s_previewedGroups;  // группы, уже пробованные превью-спавном (за сессию DLL, не сбрасывается сканом)
static void RememberGroup(const SpawnObj& o) {
  if (!o.group || o.label.empty()) return;
  s_groupLabels[o.group] = o.label;
  for (SpawnObj& x : s_objs)
    if (x.group == o.group && x.label.empty()) x.label = o.label;
}
static void ApplyGroup(SpawnObj& o) {
  if (!o.label.empty() || !o.group) return;
  const auto it = s_groupLabels.find(o.group);
  if (it != s_groupLabels.end()) o.label = it->second;
}

static void Say(const char* m) {
  s_msg = m;
  s_msgUntil = NowMs() + 4000;
  Log("spawn: %s", m);
}
// объект ещё тот же (не освобождён/не переиспользован) — проверяем перед каждым вызовом игры с его handle
static bool ObjValid(const SpawnObj& o) {
  bool ok = false;
  Safe([&] { ok = rd<uint32_t>(o.o) == VA(va::VT_ENT) && rd<uint32_t>(o.o + 0x14) == VA(va::VT_ENT_IFACE) && rp(o.o + 8) == o.h; });
  return ok;
}

void SpawnReset() {
  s_objs.clear();
  s_claimedChars.clear();
  s_sel = 0;
  s_scanGen++;
  s_scanPct = -1;
  s_scanDone = false;
  s_scanNativeAvatars = -1;
  s_autoScanned = false;
  s_scannedLevel.clear();
  s_spawnQ.clear();
  s_finQ.clear();
  s_labelQ.clear();
  s_coreQ.clear();
  s_mpHumans = {};
#ifdef ALIENMOD_DEV_TOOLS
  s_mpProbeWanted = s_mpProbeOwnsSlot = false;
  SetMpHumanProbeReferencePose(0);
  s_mpProbeActor = 0;
  s_mpProbeReportAt = 0;
#endif
  s_lastTI = 0;
  s_lastTriggerAt = 0;
}

static std::string SpawnLevelName() {
  auto level = LevelCurrentName();
  if (_strnicmp(level.c_str(), "Production\\", 11) == 0) level.erase(0, 11);
  return level;
}

static bool IsSpawnLevel(const char* expected) {
  return _stricmp(SpawnLevelName().c_str(), expected) == 0;
}

#ifdef ALIENMOD_DEV_TOOLS
const char* MpHumanPeerProbeLevel() {
  if (s_mpProbeWanted || s_mpProbeOwnsSlot) return nullptr;
  for (const char* level : {"BSP_Torrens", "HAB_Airport", "SCI_Hub", "SCI_HospitalLower", "HAB_ShoppingCentre",
                            "SCI_AndroidLab", "SOLACE", "ENG_TowPlatform", "ENG_ALIEN_NEST", "BSP_LV426_PT01", "BSP_LV426_PT02"}) {
    if (IsSpawnLevel(level)) return level;
  }
  return nullptr;
}
#endif

// Called on the game thread under the same lock as the ordinary spawn list.
static bool MpHumanEntity(size_t slot, SpawnObj& result, uint32_t& instance) {
  if (slot >= kMpHumanAvatarIds.size() || !s_scanDone) return false;
  for (const SpawnObj& object : s_objs) {
    if (object.gone || !ObjValid(object)) continue;
    uint32_t key[2]{};
    if (!Safe([&] { Fn<GetEntityHandleFn>(va::GetEntityHandle)(object.o, key); })) continue;
    if (key[0] != kMpHumanAvatarIds[slot]) continue;
    result.o = object.o;
    result.h = object.h;
    instance = key[1];
    return true;
  }
  return false;
}

bool MpHumanAvatarMap() {
  const auto level = SpawnLevelName();
  for (const char* native : {"BSP_Torrens", "HAB_Airport", "HAB_ShoppingCentre", "SCI_AndroidLab", "SCI_Hub", "SOLACE"})
    if (_stricmp(level.c_str(), native) == 0) return true;
  if (s_mpHumansEnabled && _stricmp(level.c_str(), "SCI_HospitalLower") == 0) return true;
  if (level.empty() || _stricmp(level.c_str(), "Frontend") == 0) return false;
  // Give authored placements a chance to register before selecting a nearby NPC.
  if (s_scanPct >= 0 || _stricmp(level.c_str(), s_scannedLevel.c_str()) != 0) return true;
  if (!s_scanDone) return false;
  if (s_scanNativeAvatars < 0) {
    SpawnObj object{};
    uint32_t instance = 0;
    s_scanNativeAvatars = MpHumanEntity(0, object, instance) && MpHumanEntity(kMpHumanSlots, object, instance);
  }
  return s_scanNativeAvatars != 0;
}

static addr FindMpHumanActor(size_t slot, uint32_t instance, const std::vector<addr>& active) {
  for (addr actor : active) {
    uint32_t entity = 0, context = 0;
    if (actor != player && actor != npc && SafeRead(actor + 0x54, entity) &&
        SafeRead(actor + 0x58, context) && entity == kMpHumanAvatarIds[slot] && context == instance)
      return actor;
  }
  return 0;
}

static bool RequestMpHumanAction(const SpawnObj& object, size_t slot, uint32_t instance, addr action) {
  addr trigger = s_lastTI;
  if (!trigger || NowMs() - s_lastTriggerAt > 500) return false;
  const uint32_t key[2]{kMpHumanAvatarIds[slot], instance};
  addr ownedHandle = 0, controller = 0;
  const bool resolved = Safe([&] {
    if (const addr manager = rp(VA(va::EntityManagerPtr)))
      Fn<FindEntityFn>(va::FindEntity)(manager, &ownedHandle, key);
    if (ownedHandle) controller = rp(ownedHandle + 0xC);
  });
  if (!resolved || controller != object.o) {
    if (ownedHandle) Safe([&] { ReleaseRef(ownedHandle); });
    return false;
  }
  // Character+8 refers to its containing composite. Spawn needs the Character itself.
  addr handle = ownedHandle;
  using NativeAction = uint8_t(__thiscall*)(addr, addr, addr);
  uint8_t accepted = 0;
  const addr self = object.o + 0x14;
  uint32_t flagsBefore = 0, triggerFlags = 0;
  const bool spawnStateAlreadySet = action == va::SpawnImpl &&
      SafeRead(handle + 0xC, controller) && controller &&
      SafeRead(controller + 4, flagsBefore) && (flagsBefore & 0x40000u) &&
      SafeRead(trigger + 0x20, triggerFlags) && !(triggerFlags & 0x08000000u);
#ifdef ALIENMOD_DEV_TOOLS
  uint32_t before = 0;
  const bool trace = s_mpProbeOwnsSlot && SafeRead(self + 0xDC, before) &&
      SafeRead(handle + 0xC, controller) && controller && SafeRead(controller + 4, flagsBefore) &&
      SafeRead(trigger + 0x20, triggerFlags);
  s_mpProbeCallingSpawn = trace && action == va::SpawnImpl;
#endif
  [[maybe_unused]] bool dispatched = false;
  const bool ok = Safe([&] {
    accepted = Fn<NativeAction>(action)(self, addr(&handle), addr(&trigger));
    // SpawnImpl only dispatches a state change when it sets a new flag.
    if (accepted && spawnStateAlreadySet && rd<uint32_t>(self + 0xDC) == 0) {
      dispatched = true;
      accepted = Fn<NativeAction>(va::CharacterSpawnState)(self, addr(&handle), addr(&trigger));
    }
  });
#ifdef ALIENMOD_DEV_TOOLS
  s_mpProbeCallingSpawn = false;
  s_mpFactoryTrace = nullptr;
  uint32_t after = 0, flagsAfter = 0, serial = 0;
  if (trace && SafeRead(self + 0xDC, after) && SafeRead(controller + 4, flagsAfter) && SafeRead(object.o + 0xD4, serial))
    Log("mp avatar probe: native action=%08X ok=%u result=%u dispatch=%u phase=%u->%u flags=%08X->%08X triggerFlags=%08X serial=%u",
        unsigned(action), unsigned(ok), unsigned(accepted), unsigned(dispatched), before, after, flagsBefore, flagsAfter, triggerFlags, serial);
#endif
  Safe([&] { ReleaseRef(ownedHandle); });
  return ok && accepted != 0;
}

addr SpawnOrFindMpHuman(size_t slot, bool preferSamuels, bool* hasDedicated, bool requireExactSkin) {
  if (hasDedicated) *hasDedicated = false;
  if (slot >= kMpHumanSlots) return 0;
  const auto level = SpawnLevelName();
  if (level.empty()) return 0;
  if (_stricmp(level.c_str(), s_scannedLevel.c_str()) != 0) {
    // Some in-game mission loads replace the world without invoking HardReset.
    ActSpawnScan();
    if (hasDedicated) *hasDedicated = true;
    return 0;
  }
  if (!s_scanDone && s_scanPct >= 0) {
    if (hasDedicated) *hasDedicated = true;
    return 0;
  }
  SpawnObj object{};
  uint32_t instance = 0;
  const size_t samuels = slot + kMpHumanSlots;
  if (requireExactSkin) {
    if (preferSamuels) slot = samuels;
    if (hasDedicated) *hasDedicated = true;
    if (!MpHumanEntity(slot, object, instance)) {
      auto& request = s_mpHumans[slot];
      if (s_scanDone && !request.missingReported) {
        request.missingReported = true;
        Log("mp avatar: missing %s Character %08X on %s", preferSamuels ? "Samuels" : "Taylor",
            unsigned(kMpHumanAvatarIds[slot]), level.c_str());
      }
      return 0;
    }
  } else if (preferSamuels && MpHumanEntity(samuels, object, instance)) slot = samuels;
  else if (!MpHumanEntity(slot, object, instance)) {
    if (preferSamuels || !MpHumanEntity(samuels, object, instance)) return 0;
    slot = samuels;
  }
  if (hasDedicated) *hasDedicated = true;
  auto& request = s_mpHumans[slot];
  const auto active = ActiveChars();
  const ms_t now = NowMs();
  if (request.retiring) {
    if (now < request.retryAt || FindMpHumanActor(slot, instance, active)) return 0;
    request.retiring = false;
  }
  if (request.spawned && !request.wanted) return 0;
  request.wanted = true;
  request.clearPassage = false;
  request.parked = false;
  request.parkedActor = 0;
  if (const addr existing = FindMpHumanActor(slot, instance, active)) {
    request.spawned = true;
    request.bound = true;
    return existing;
  }
  if (!request.spawned && now >= request.retryAt && active.size() + s_spawnQ.size() + PendingMpHumanSpawns() < 16 &&
      s_lastTI && now - s_lastTriggerAt <= 500) {
    request.retryAt = now + 5000;
    if (RequestMpHumanAction(object, slot, instance, va::SpawnImpl)) {
      request.spawned = true;
      request.retryAt = 0;
      Log("mp avatar: requested dedicated human %08X:%08X", unsigned(kMpHumanAvatarIds[slot]), unsigned(instance));
    }
  }
  return 0;
}

static bool ParkMpHuman(size_t slot, MpHumanSpawn& request) {
  if (!request.clearPassage || (!request.spawned && !request.retiring)) return false;
  SpawnObj object{};
  uint32_t instance = 0;
  if (!MpHumanEntity(slot, object, instance)) return false;
  const addr actor = FindMpHumanActor(slot, instance, ActiveChars());
  if (!actor || actor == player || actor == npc) return false;
  if (actor != request.parkedActor) {
    V3 at{};
    if (!Safe([&] { at = rv3(actor + 0x70); })) return true;
    request.parkedActor = actor;
    request.parkingPosition = {at.x, at.y - 120.f, at.z};
    request.parked = false;
  }
  // Move the actor and its Havok body now. Despawn can wait for TriggerInfo.
  const V3& at = request.parkingPosition;
  if (!request.parked) request.parked = TpMove(actor, at.x, at.y, at.z);
  return true;
}

void ReleaseMpHuman(size_t slot, bool clearPassage) {
#ifdef ALIENMOD_DEV_TOOLS
  if (slot == 0 && s_mpProbeOwnsSlot) return;
#endif
  if (slot >= kMpHumanSlots) return;
  for (const size_t index : {slot, slot + kMpHumanSlots}) {
    auto& request = s_mpHumans[index];
    request.wanted = false;
    request.clearPassage |= clearPassage;
    if (clearPassage) ParkMpHuman(index, request);
  }
}

static void MpHumanDespawnTick() {
  const ms_t now = NowMs();
  for (size_t slot = 0; slot < s_mpHumans.size(); ++slot) {
    auto& request = s_mpHumans[slot];
    if (request.wanted) continue;
    const bool actorPresent = ParkMpHuman(slot, request);
    if ((!request.spawned && !actorPresent) || now < request.retryAt ||
        !s_lastTI || now - s_lastTriggerAt > 500) continue;
    if (_stricmp(SpawnLevelName().c_str(), s_scannedLevel.c_str()) != 0) return;
    SpawnObj object{};
    uint32_t instance = 0;
    if (!MpHumanEntity(slot, object, instance)) continue;
    request.retryAt = now + 5000;
    if (RequestMpHumanAction(object, slot, instance, va::DespawnImpl)) {
      request.spawned = false;
      request.retiring = true;
      request.bound = false;
      request.retryAt = now + 1500;
      Log("mp avatar: requested release of dedicated human %08X:%08X", unsigned(kMpHumanAvatarIds[slot]), unsigned(instance));
    }
  }
}

#ifdef ALIENMOD_DEV_TOOLS
void RequestMpHumanSpawnProbe(bool enabled, bool referencePose) {
  s_mpProbeWanted = enabled;
  s_mpProbeReferencePose = referencePose;
  SetMpHumanProbeReferencePose(referencePose ? s_mpProbeActor : 0);
  s_mpProbeReportAt = 0;
  Log("mp avatar probe: %s", enabled ? "start requested" : "stop requested");
}

static void MpHumanSpawnProbeTick() {
  if (!s_mpProbeWanted && !s_mpProbeOwnsSlot) return;
  auto& request = s_mpHumans[0];
  const bool probeLevel = IsSpawnLevel("SCI_HospitalLower") || IsSpawnLevel("ENG_ALIEN_NEST") ||
      IsSpawnLevel("SCI_Hub") || IsSpawnLevel("Solace") || IsSpawnLevel("BSP_Torrens");
  if (s_mpProbeWanted && probeLevel && !ApiNetworkMatchActive()) {
    if (!s_mpProbeOwnsSlot && (request.wanted || request.spawned || request.retiring)) return;
    s_mpProbeOwnsSlot = true;
    const addr actor = SpawnOrFindMpHuman(0);
    if (s_mpProbeReferencePose) SetMpHumanProbeReferencePose(actor);
    if (request.spawned && !actor && !s_mpProbeReportAt) s_mpProbeReportAt = NowMs() + 2500;
    if (!actor && s_mpProbeReportAt > 1 && NowMs() >= s_mpProbeReportAt) {
      s_mpProbeReportAt = 1;
      for (addr active : ActiveChars()) {
        uint32_t key[2]{};
        if (SafeRead(active + 0x54, key[0]) && SafeRead(active + 0x58, key[1]))
          Log("mp avatar probe: active=%08X key=%08X:%08X (%s)", unsigned(active), key[0], key[1], CharName(active).c_str());
      }
    }
    if (actor && actor != s_mpProbeActor) {
      s_mpProbeActor = actor;
      Log("mp avatar probe: registered actor=%08X (%s)", unsigned(actor), CharName(actor).c_str());
      s_mpProbePlaceCount = 0;
      if (player) Safe([&] {
        const V3 at = rv3(player + 0x70);
        float yaw = rf(player + 0x174);
        if (const addr camera = rp(CamG() + 0x1d8)) {
          const float qx = rf(camera + 4), qy = rf(camera + 8), qz = rf(camera + 12), qw = rf(camera + 16);
          const float x = 2.f * (qx * qz + qw * qy), z = 1.f - 2.f * (qx * qx + qy * qy);
          if (x * x + z * z > 0.1f) yaw = std::atan2(x, z);
        }
        if (!std::isfinite(yaw) || !std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z)) return;
        const float x = at.x + 1.6f * std::sin(yaw), z = at.z + 1.6f * std::cos(yaw);
        float floor = at.y;
        float hit = 0;
        if (RayDown(x, at.y + 0.8f, z, 2.f, hit) && std::fabs(hit - at.y) < 0.65f) floor = hit;
        s_mpProbePosition = {x, floor + 0.04f, z};
        s_mpProbeYaw = WrapPi(yaw + kPi);
        s_mpProbeNextPlace = NowMs();
        s_mpProbePlaceCount = 8;
      });
    }
    if (actor && s_mpProbePlaceCount && NowMs() >= s_mpProbeNextPlace) {
      s_mpProbeNextPlace = NowMs() + 100;
      const auto target = s_mpProbePosition;
      Safe([&] {
        const V3 from = rv3(actor + 0x70);
        const bool rigidBody = TpMove(actor, target.x, target.y, target.z);
        wf(actor + 0x174, s_mpProbeYaw);
        if (s_mpProbePlaceCount == 8 || s_mpProbePlaceCount == 1)
          Log("mp avatar probe: place %.2f %.2f %.2f -> %.2f %.2f %.2f rigid=%u",
              from.x, from.y, from.z, target.x, target.y, target.z, unsigned(rigidBody));
      });
      --s_mpProbePlaceCount;
    }
    return;
  }
  if (!s_mpProbeOwnsSlot) return;
  SetMpHumanProbeReferencePose(0);
  request.wanted = false;
  if (request.spawned) return;
  SpawnObj object{};
  uint32_t instance = 0;
  if (request.retiring && (!MpHumanEntity(0, object, instance) || NowMs() < request.retryAt ||
      FindMpHumanActor(0, instance, ActiveChars()))) return;
  request = {};
  s_mpProbeActor = 0;
  s_mpProbeOwnsSlot = false;
  s_mpProbeWanted = false;
  Log("mp avatar probe: stopped, slot is empty");
}
#endif

static void GuidsTick() {
  // .asi грузится при старте игры (а не в главном меню, как инжектор): ждём, пока появятся глобалы игры
  if (!s_guidsReady && NowMs() - s_startAt >= 5000) {
    addr g = 0;
    if (SafeRead(VA(va::GameGlobals), g) && g) {
      uint32_t out[2] = {};
      Fn<ShortGuidFn>(va::ShortGuid)(addr(out), "finished_spawning");
      s_guidFinished = out[0];
      s_guidsReady = true;
      Log("guid finished_spawning %08X", s_guidFinished);
    }
  }
  // автоскан при появлении персонажей уровня: список готов без Ctrl+F7
  if (!s_autoScanned && s_guidsReady && (npc || player)) ActSpawnScan();
}

// this нужных объектов игры ловим с живых вызовов
static int s_fpLogs = 0;
static void OnFindParamStringEnter(Invocation& inv) {
  if (!s_eiThis) {
    s_eiThis = inv.ecx;
    Log("EntityInterface %08X", unsigned(s_eiThis));
  }
  if (s_fpLogs < 12) {
    addr ref = inv.arg[0], obj = 0, ctrl = 0;
    uint32_t guid = 0;
    Safe([&] {
      obj = rp(ref);
      ctrl = obj ? rp(obj + 0xC) : 0;
      guid = rd<uint32_t>(inv.arg[1]);
    });
    Log("FindParamString real: ei=%08X ref=%08X obj=%08X ctrl=%08X guid=%08X out=%08X", unsigned(inv.ecx),
        unsigned(ref), unsigned(obj), unsigned(ctrl), unsigned(guid), unsigned(inv.arg[2]));
    s_fpLogs++;
  }
}

// Старый leave-хук резолвил каждый StringID через 0x932160. При выгрузке уровня игра очищает таблицы строк
// раньше последних вызовов FindParamString, и резолвер обращался к освобождённым глобалам (крэш 0x00734AAC).
// Для диагностики достаточно enter-хука; leave-хук не устанавливаем.
// call_triggers: thiscall(this = EntityInterface, &ent, &guid, &TriggerInfo*, double) — берём живой TriggerInfo
static void OnCallTriggersEnter(Invocation& inv) {
  uint32_t output = 0;
  if (SafeRead(inv.arg[1], output) && (output == kMpAvatarSpawnOut || output == kMpAvatarDespawnOut)) return;
  s_ctEcx = inv.ecx;
  s_lastTI = rp(inv.arg[2]);
  s_lastTriggerAt = s_lastTI ? NowMs() : 0;
}
// ядро спавна (0x939dc0): param_1 = &handle. Ловим все спавны — и ручные, и естественные уровня.
static int s_coreLogs = 0;
static void OnSpawnCoreEnter(Invocation& inv) {
  addr h = 0;
  SafeRead(inv.arg[0], h);
  if (!h) return;
  if (s_coreLogs < 12) { ++s_coreLogs; Log("spawn-core: ra=%08X h=%08X", unsigned(inv.ra), unsigned(h)); }
  JsLock();
  bool known = false;
  for (const SpawnObj& o : s_objs) if (o.h == h) { known = true; break; }
  if (known) s_coreQ.push_back({ h, ActiveChars(), NowMs() + 1000, NowMs() + 10000 });
  JsUnlock();
}
// естественные спавны уровня: новый персонаж → подпись дескриптора по handle
static void CoreLabelTick() {
  if (s_coreQ.empty()) return;
  const ms_t now = NowMs();
  for (size_t i = 0; i < s_coreQ.size();) {
    CorePend& p = s_coreQ[i];
    if (now < p.at) { ++i; continue; }
    std::vector<addr> cur = ActiveChars();
    std::string names;
    std::vector<addr> fresh;
    for (addr e : cur)
      if (std::find(p.before.begin(), p.before.end(), e) == p.before.end() &&
          std::find(s_claimedChars.begin(), s_claimedChars.end(), e) == s_claimedChars.end()) {
        names += (names.empty() ? "" : ", ") + CharName(e);
        fresh.push_back(e);
      }
    if (names.empty() && now < p.deadline) { p.at = now + 1000; ++i; continue; }
    if (!names.empty()) {
      for (SpawnObj& o : s_objs)
        if (o.h == p.h && o.label.empty()) {
          o.label = names;
          Log("spawn-core-label: h %08X -> '%s'", unsigned(p.h), names.c_str());
          RememberGroup(o);
        }
      for (addr e : fresh)
        if (std::find(s_claimedChars.begin(), s_claimedChars.end(), e) == s_claimedChars.end()) s_claimedChars.push_back(e);
    }
    s_coreQ.erase(s_coreQ.begin() + ptrdiff_t(i));
  }
}

addr SpawnEntityInterface() { return s_ctEcx ? s_ctEcx : s_eiThis; }

// ---------------- поиск по всей куче (фоновый поток) ----------------
static DWORD WINAPI ScanThread(void* param) {
  Interceptor::IgnoreCurrentThread();
  const long gen = long(intptr_t(param));
  const uint32_t VT0 = uint32_t(VA(va::VT_ENT)), VT5 = uint32_t(VA(va::VT_ENT_IFACE));
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  // адреса — в 64 битах (иначе у верхних 4 ГБ счётчик переполняется в 0 и поиск идёт по кругу, см. treescan.cpp)
  const uint64_t lo = uintptr_t(si.lpMinimumApplicationAddress), hi = uintptr_t(si.lpMaximumApplicationAddress);
  std::vector<addr> found;
  uint64_t bytes = 0;
  ms_t t0 = NowMs();
  for (uint64_t a = lo; a < hi;) {
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery(reinterpret_cast<void*>(uintptr_t(a)), &m, sizeof m)) break;
    const uint64_t base = uintptr_t(m.BaseAddress), end = base + m.RegionSize;
    if (m.Type == MEM_PRIVATE && Readable(m) && (m.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE))) {
      for (uint64_t c = base; c < end; c += 0x400000) {
        const uint64_t ce = std::min<uint64_t>(c + 0x400000, end);
        Safe([&] {  // память может освободиться на ходу — тогда просто пропускаем кусок
          for (uint64_t pp = c; pp + 0x18 <= end && pp < ce; pp += 4) {
            const addr p = addr(pp);
            if (rd<uint32_t>(p) == VT0 && rd<uint32_t>(p + 0x14) == VT5) found.push_back(p);
          }
        });
        bytes += ce - c;
        Sleep(0);
      }
    }
    s_scanPct = int(uint64_t(a - lo) * 100 / (hi - lo));
    if (end <= a) break;
    a = end;
  }
  std::sort(found.begin(), found.end());
  found.erase(std::unique(found.begin(), found.end()), found.end());
  JsLock();
  if (gen == s_scanGen) {
    s_objs.clear();
    for (addr o : found) {
      addr h = 0;
      uint32_t group = 0;
      if (SafeRead(o + 8, h) && h) {
        SafeRead(o + 0xC, group);
        s_objs.push_back({ o, h, group, std::string(), 0, false, false, false, {} });
      }
    }
    // имена известных групп — сразу; остальные появятся после первого спавна группы (уровнем или игроком)
    for (SpawnObj& o : s_objs) ApplyGroup(o);
    s_sel = 0;
    s_scanPct = -1;
    s_scanDone = true;
    s_recentUntil = NowMs() + 8000;
    Log("scan: %u objects in %.0f MB, %.1f s", unsigned(s_objs.size()), double(bytes) / 1048576.0, double(NowMs() - t0) / 1000.0);
  }
  JsUnlock();
  return 0;
}

// ---------------- действия (клавиши и кнопки ImGui) ----------------
void ActSpawnScan() {
  if (s_scanPct >= 0) return;
  auto level = SpawnLevelName();
  if (_stricmp(level.c_str(), s_scannedLevel.c_str()) != 0) {
    s_mpHumans = {};
    s_lastTI = 0;
    s_lastTriggerAt = 0;
  }
  s_scannedLevel = std::move(level);
  s_objs.clear();
  s_scanDone = false;
  s_scanNativeAvatars = -1;
  s_scanPct = 0;
  s_scanGen++;
  s_recentUntil = NowMs() + 8000;
  HANDLE t = CreateThread(nullptr, 0, ScanThread, reinterpret_cast<void*>(intptr_t(s_scanGen)), 0, nullptr);
  if (t) {
    s_autoScanned = true;
    CloseHandle(t);
    Log("scan start (%s)", s_scannedLevel.c_str());
  } else {
    s_scanPct = -1;
    s_scannedLevel.clear();
  }
}
void ActSpawnSelect(int i) {
  if (i < 0 || size_t(i) >= s_objs.size()) return;
  s_sel = size_t(i);
  s_recentUntil = NowMs() + 6000;
}
void ActSpawn(bool again) {
  if (ApiNetworkMatchActive()) return;
  if (s_objs.empty()) return;
  ms_t t = NowMs();
  s_recentUntil = t + 6000;
  SpawnObj& o = s_objs[s_sel % s_objs.size()];
  if (o.gone || !ObjValid(o)) {
    o.gone = true;
    return Say(TR("объект исчез — Ctrl+F7, искать заново", "object is gone — Ctrl+F7 to search again"));
  }
  // тот же объект = та же сущность: повторы плодили копии (два BackstageAlien) и роняли дерево поведения
  if (o.spawned && !again) return Say(TR("уже заспавнен — Shift+F8, если точно ещё раз", "already spawned — Shift+F8 to spawn it again"));
  if (again && !o.hugger) {
    const std::vector<addr> act = ActiveChars();
    for (addr e : o.live)
      if (std::find(act.begin(), act.end(), e) != act.end())
        return Say(TR("копия ещё жива — повтор заблокирован (лицехватов можно плодить)", "a copy is still alive — repeat blocked (facehuggers can be multiplied)"));
  }
  std::vector<addr> active = ActiveChars();
  if (active.size() + s_spawnQ.size() + PendingMpHumanSpawns() >= 16)
    return Say(TR("лимит: 16 персонажей (дальше игра падает)", "limit: 16 characters (the game crashes beyond)"));
  // спавн создаёт новые деревья: наши узлы/рубильники закрепляем, иначе они «переедут» на клона -> вылет
  if (!locked && gate && moveNode) {
    locked = true;
    Log("control locked: gate %08X move %08X npc %08X", unsigned(gate), unsigned(moveNode), unsigned(npc));
  }
  o.spawned++;
  if (spawnWhere != 0) s_placeQ.push_back({ active, t + 4000, false, {}, 0.f, 0, 0, 0 });
  s_spawnQ.push_back({ o.o, o.h });
  s_finQ.push_back({ o.h, t + 1500 });
  s_labelQ.push_back({ o.o, active, t + 1000, t + 10000 });
  Log("spawn obj %08X #%u (active %u)", unsigned(o.o), unsigned(s_sel % s_objs.size() + 1), unsigned(active.size()));
}
SpawnInfo SpawnSnapshot() {
  SpawnInfo r;
  r.scanning = s_scanPct >= 0;
  r.pct = s_scanPct;
  r.done = s_scanDone;
  r.sel = s_objs.empty() ? -1 : int(s_sel % s_objs.size());
  for (const SpawnObj& o : s_objs) {
    r.found.push_back(o.o);
    r.labels.push_back(o.label);
    r.spawned.push_back(o.spawned);
    r.gone.push_back(o.gone);
    r.hugger.push_back(o.hugger);
  }
  r.recent = NowMs() < s_recentUntil;
  if (NowMs() < s_msgUntil) r.msg = s_msg;
  const std::vector<addr> active = ActiveChars();
  for (const SpawnObj& o : s_objs) {
    bool alive = false;
    for (addr e : o.live)
      if (std::find(active.begin(), active.end(), e) != active.end()) { alive = true; break; }
    r.alive.push_back(alive);
  }
  return r;
}

static void SpawnKeysTick() {
  ms_t t = NowMs();
  if (t - s_keysAt < 350) return;
  const bool shift = Down(VK_SHIFT), ctrl = Down(VK_CONTROL);
  if (HotAdvK(K_SPAWN_FIND)) {
    s_keysAt = t;
    s_recentUntil = t + 6000;
    if (ctrl || (!s_scanDone && s_scanPct < 0) || (s_scanDone && s_objs.empty())) return ActSpawnScan();
    if (s_objs.empty()) return;
    size_t n = s_objs.size();
    ActSpawnSelect(int(shift ? (s_sel + n - 1) % n : (s_sel + 1) % n));
  } else if (HotAdvK(K_SPAWN) && !s_objs.empty()) {
    s_keysAt = t;
    ActSpawn(shift);
  }
}

// ---------------- поток игры: спавн (по одному за кадр) и finished_spawning ----------------
// точка для спавна (поток игры): луч из центра текущей камеры (блок 1: кватернион +0x04, позиция +0x14) до 25 м, чуть
// назад от стены, вниз — на пол; или 2 м перед тем, за кого играешь. Лицом — к камере / к персонажу
static bool SpawnPoint(V3& at, float& yaw) {
  bool ok = false;
  Safe([&] {
    if (spawnWhere == 2) {
      const addr ref = CamTarget() ? CamTarget() : player;
      if (!ref) return;
      const V3 p = rv3(ref + 0x70);
      const float y = rf(ref + 0x174);
      at = { p.x + std::sin(y) * 2.f, p.y, p.z + std::cos(y) * 2.f };
      yaw = WrapPi(y + kPi);
    } else {
      const addr cam = rp(CamG() + 0x1d8);
      if (!cam) return;
      const float qx = rf(cam + 0x04), qy = rf(cam + 0x08), qz = rf(cam + 0x0c), qw = rf(cam + 0x10);
      const V3 pos = rv3(cam + 0x14);
      V3 f{ 2 * (qx * qz + qw * qy), 2 * (qy * qz - qw * qx), 1 - 2 * (qx * qx + qy * qy) };
      const float len = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z);
      if (!(len > 0.1f) || !std::isfinite(pos.x)) return;
      f = { f.x / len, f.y / len, f.z / len };
      V3 hit{};
      if (RayHit(pos, { pos.x + f.x * 25.f, pos.y + f.y * 25.f, pos.z + f.z * 25.f }, hit))
        at = { hit.x - f.x * 0.6f, hit.y - f.y * 0.6f + 0.3f, hit.z - f.z * 0.6f };
      else
        at = { pos.x + f.x * 6.f, pos.y + f.y * 6.f, pos.z + f.z * 6.f };
      yaw = std::atan2(-f.x, -f.z);
    }
    float floorY;
    if (RayDown(at.x, at.y + 0.5f, at.z, 8.f, floorY)) at.y = floorY;
    ok = std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z);
  });
  return ok;
}
static void PlaceTick() {  // 30 мс, под замком
  const ms_t t = NowMs();
  for (size_t i = 0; i < s_placeQ.size();) {
    PlacePend& p = s_placeQ[i];
    if (t > p.until || (p.who && p.moves >= 4)) {
      s_placeQ.erase(s_placeQ.begin() + ptrdiff_t(i));
      continue;
    }
    if (p.ready && !p.who)
      for (addr e : ActiveChars())
        if (std::find(p.before.begin(), p.before.end(), e) == p.before.end()) {
          p.who = e;
          break;
        }
    if (p.who && t >= p.nextAt) {
      TpMove(p.who, p.at.x, p.at.y, p.at.z);
      Safe([&] { wf(p.who + 0x174, p.yaw); });
      if (!p.moves) Log("spawn: %s placed at %.1f %.1f %.1f", CharName(p.who).c_str(), p.at.x, p.at.y, p.at.z);
      p.moves++;
      p.nextAt = t + 120;
    }
    i++;
  }
}
static void OnLocoUpdateSpawn(Invocation&) {
#ifdef ALIENMOD_DEV_TOOLS
  MpHumanSpawnProbeTick();
#endif
  MpHumanDespawnTick();
  if (ApiNetworkMatchActive()) {
    s_spawnQ.clear();
    s_placeQ.clear();
  }
  if (!s_spawnQ.empty()) {
    SpawnPend p = s_spawnQ.front();
    s_spawnQ.erase(s_spawnQ.begin());
    size_t act = ActiveChars().size();
    bool valid = false;
    for (const SpawnObj& o : s_objs)
      if (o.o == p.o) valid = ObjValid(o);
    if (!valid) {
      Log("spawn skipped: obj %08X gone", unsigned(p.o));
    } else if (act + PendingMpHumanSpawns() >= 16) {
      Log("spawn blocked: pool limit");
    } else {
      addr hh = p.h, tt = s_lastTI;
      for (PlacePend& pl : s_placeQ)  // точка — сейчас, в потоке игры (лучи Havok)
        if (!pl.ready) {
          pl.ready = SpawnPoint(pl.at, pl.yaw);
          if (!pl.ready) pl.until = 0;
          break;
        }
      uint32_t r = Fn<SpawnFn>(va::SpawnImpl)(p.o + 0x14, addr(&hh), addr(&tt));
      Log("SPAWN obj %08X ret %08X h %08X tt %08X (active before %u)", unsigned(p.o), r, unsigned(hh), unsigned(tt), unsigned(act));
    }
  }
  if (!s_finQ.empty() && NowMs() >= s_finQ.front().at) {  // через 1.5 с — выход finished_spawning (оружие, ИИ)
    FinPend p = s_finQ.front();
    s_finQ.erase(s_finQ.begin());
    addr ei = s_ctEcx ? s_ctEcx : s_eiThis;
    if (s_lastTI && ei && s_guidsReady) {
      addr hh = p.h, tt = s_lastTI;
      Fn<CallTriggersFn>(va::CallTriggers)(ei, addr(&hh), addr(&s_guidFinished), addr(&tt), 0.0);
      Log("finished_spawning fired h %08X", unsigned(p.h));
    }
  }
}

// после спавна смотрим, какие персонажи появились — это подпись объекта (ждём до 10 с: игра поднимает не сразу)
static void LabelTick() {
  if (s_labelQ.empty() || NowMs() < s_labelQ.front().at) return;
  LabelPend p = s_labelQ.front();
  std::string names;
  std::vector<addr> fresh;
  std::vector<addr> now = ActiveChars();
  for (addr e : now)
    if (std::find(p.before.begin(), p.before.end(), e) == p.before.end() &&
        std::find(s_claimedChars.begin(), s_claimedChars.end(), e) == s_claimedChars.end()) {
      names += (names.empty() ? "" : ", ") + CharName(e);
      fresh.push_back(e);
    }
  if (names.empty() && NowMs() < p.deadline) {
    s_labelQ.front().at = NowMs() + 1000;
    return;
  }
  s_labelQ.erase(s_labelQ.begin());
  Log("after spawn obj %08X: active %u, new: %s", unsigned(p.o), unsigned(now.size()), names.empty() ? "-" : names.c_str());
  bool hug = false;
  for (addr e : fresh) if (IsHugger(e)) hug = true;
  for (SpawnObj& o : s_objs)
    if (o.o == p.o) {
      if (!names.empty()) {
        o.label = names;
        for (addr e : fresh) {
          if (std::find(o.live.begin(), o.live.end(), e) == o.live.end()) o.live.push_back(e);
          if (std::find(s_claimedChars.begin(), s_claimedChars.end(), e) == s_claimedChars.end()) s_claimedChars.push_back(e);
        }
        if (hug && !o.hugger) o.hugger = true, Log("spawn: obj %08X gives a facehugger — Ctrl+H spawns more of them", unsigned(o.o));
        RememberGroup(o);
        if (o.preview) {
          o.preview = false;
          if (ApiNetworkMatchActive()) break;
          for (addr e : fresh) Safe([&] {
            const V3 pos = rv3(e + 0x70);
            float fy = pos.y;
            RayDown(pos.x + 200.f, pos.y + 2.f, pos.z, 8.f, fy);
            TpMove(e, pos.x + 200.f, fy, pos.z);
            Log("spawn-preview: banished '%s' far away", CharName(e).c_str());
          });
        }
      } else if (o.label.empty()) {
        o.label = TR("никто не появился", "nobody appeared");
      }
    }
}

// ещё один лицехват туда, куда смотрит камера (спавн сущности, из которой уже появлялся лицехват — копия)
void ActSpawnHugger() {
  if (ApiNetworkMatchActive()) return;
  if (s_scanPct >= 0) return Say(TR("ищу персонажей уровня — подожди пару секунд", "looking for level characters — wait a couple of seconds"));
  if (!s_scanDone) {
    ActSpawnScan();
    return Say(TR("ищу персонажей уровня... потом ещё раз Ctrl+H", "looking for level characters... then Ctrl+H again"));
  }
  for (size_t i = 0; i < s_objs.size(); i++)
    if (s_objs[i].hugger && !s_objs[i].gone && ObjValid(s_objs[i])) {
      const int keep = spawnWhere;
      if (!spawnWhere) spawnWhere = 1;  // «лицехват сюда» — всегда туда, куда смотришь
      s_sel = i;
      ActSpawn(true);
      spawnWhere = keep;
      return;
    }
  Say(TR("лицехват ещё не найден: F7 — выбрать объект в списке, F8 — заспавнить (мод запомнит, из какого появился лицехват)",
         "no facehugger known yet: F7 — pick an object, F8 — spawn it (the mod remembers which one gives a facehugger)"));
}

// авторский превью-спавн: по одному объекту каждой неизвестной группы туда, куда смотрит камера
// (далёкие авторские точки игра сразу отсекает — персонаж не попадает в активные и имя не узнать).
// После подписи персонаж убирается далеко, чтобы не мешать. Имя расходится на всю группу.
void ActSpawnPreview() {
  if (ApiNetworkMatchActive()) return;
  if (s_scanPct >= 0 || !s_scanDone || s_objs.empty()) return;
  if (ActiveChars().size() + s_spawnQ.size() >= 14) return Say(TR("пул почти полон — автоподписи пропущены", "pool nearly full — auto-labels skipped"));
  std::vector<uint32_t> tried;
  const int keep = spawnWhere;
  spawnWhere = 1;
  for (size_t i = 0; i < s_objs.size(); ++i) {
    SpawnObj& o = s_objs[i];
    if (!o.group || !o.label.empty() || o.gone || o.spawned) continue;
    if (std::find(tried.begin(), tried.end(), o.group) != tried.end()) continue;
    if (std::find(s_previewedGroups.begin(), s_previewedGroups.end(), o.group) != s_previewedGroups.end()) continue;
    tried.push_back(o.group);
    s_previewedGroups.push_back(o.group);
    s_sel = i;
    ActSpawn(false);
    o.preview = true;
    Log("spawn-preview: group %08X obj %08X", unsigned(o.group), unsigned(o.o));
    if (ActiveChars().size() + s_spawnQ.size() >= 14) break;
  }
  spawnWhere = keep;
}

void InstallSpawn() {
  if (!ResolveNeed("Spawn", {{"FindParamString", va::FindParamString}, {"CallTriggers", va::CallTriggers}, {"LocoUpdate", va::LocoUpdate}, {"SpawnCore", va::SpawnCore}, {"SpawnImpl", va::SpawnImpl}, {"DespawnImpl", va::DespawnImpl}, {"CharacterSpawnState", va::CharacterSpawnState}, {"ShortGuid", va::ShortGuid}, {"VT_ENT", va::VT_ENT}, {"VT_ENT_IFACE", va::VT_ENT_IFACE}, {"EntityManagerPtr", va::EntityManagerPtr}, {"GetEntityHandle", va::GetEntityHandle}, {"FindEntity", va::FindEntity}})) return;
  const auto config = ModBase() + L".ini";
  s_mpHumansEnabled = GetPrivateProfileIntW(L"mp", L"experimental_spawned_humans", 0, config.c_str()) != 0;

  using Interceptor::Attach;
  s_startAt = NowMs();
  Attach(VA(va::FindParamString), OnFindParamStringEnter, nullptr);
  Attach(VA(va::SpawnCore), OnSpawnCoreEnter, nullptr, false);  // ядро спавна: все спавны уровня
  Attach(VA(va::CallTriggers), OnCallTriggersEnter, nullptr, false);  // горячий (все выходы всех сущностей): без замка
  Attach(VA(va::LocoUpdate), OnLocoUpdateSpawn, nullptr);
#ifdef ALIENMOD_DEV_TOOLS
  if (ResolveNeed("mp spawn trace", {{"CreateCharacter", kCreateCharacter}, {"ResolveDisplayModel", kResolveDisplayModel},
      {"ResolveSpawnProfile", kResolveSpawnProfile}, {"QueueNewCharacter", kQueueNewCharacter}, {"QueueLinkedCharacter", kQueueLinkedCharacter},
      {"FindCompositeByName", kFindCompositeByName}, {"LookupEntityParameter", kLookupEntityParameter}})) {
    Attach(VA(kCreateCharacter), OnMpFactoryEnter, OnMpFactoryLeave, false, true);
    Attach(VA(kResolveDisplayModel), nullptr, OnMpResolveModelLeave, false, true);
    Attach(VA(kResolveSpawnProfile), nullptr, OnMpResolveProfileLeave, false, true);
    Attach(VA(kQueueNewCharacter), OnMpQueueNew, nullptr, false, true);
    Attach(VA(kQueueLinkedCharacter), OnMpQueueLinked, nullptr, false, true);
    Attach(VA(kFindCompositeByName), OnMpFindComposite, nullptr, false, true);
    Attach(VA(kLookupEntityParameter), nullptr, OnMpLookupParameterLeave, false, true);
  }
#endif
  Every(100, "guids", GuidsTick);
  Every(60, "spawn-keys", SpawnKeysTick);
  Every(100, "spawn-label", LabelTick);
  Every(100, "spawn-core-label", CoreLabelTick);
  Every(30, "spawn-place", PlaceTick);
}
