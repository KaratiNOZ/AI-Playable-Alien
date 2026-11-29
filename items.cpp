// Capture where the player started a projectile and link it to the native stimulus by entity identity.
#include "game.h"
#include "state.h"
#include "interceptor.h"
#include "mp.h"
#include <atomic>
#include <map>
#include <cstdio>
#include <mutex>
#include <cmath>

std::atomic<bool> g_itemLog{ false };

namespace {
constexpr uint32_t kOutStarted = 0xFBB3171D;
constexpr uint32_t kOutEntered = 0x6BDAA942;
constexpr uint32_t kProjectileMotion = 0xE8CFC8AB;
constexpr addr kVtProjectileMotion = 0x01299B70;
constexpr uint32_t kFlareFlight = 0xD3D61DE4;
constexpr uint32_t kNoisemakerFlight = 0x9CD288F8;
constexpr ms_t kItemLifeMs = 120000;

struct ThrowOrigin { V3 position; ms_t at; int kind; };
std::mutex s_originLock;
std::map<uint64_t, ThrowOrigin> s_throws;
std::map<uint64_t, ThrowOrigin> s_nativeOrigins;

uint64_t EntityKey(addr entity) {
  uint32_t handle[2]{};
  Fn<GetEntityHandleFn>(va::GetEntityHandle)(entity, handle);
  return handle[0] && handle[1] ? uint64_t(handle[0]) << 32 | handle[1] : 0;
}

addr CompositeOwner(addr entity) {
  const addr owner = rp(entity + 8);
  return owner ? rp(owner + 0xc) : 0;
}

int StimulusKind(uint32_t guid) {
  switch (guid) {
    case 0x8AB7A2D8: return 1;  // SuspiciousItemActiveFlare
    case 0x943744FA:             // Noisemaker tier 1
    case 0x364AA69F:             // Noisemaker tier 2
    case 0x2277EAAC: return 2;  // Noisemaker tier 3
    default: return 0;
  }
}

void RecordThrow(addr projectile) {
  if (!player || camMode != 0) return;
  const addr flight = CompositeOwner(projectile);
  if (!flight) return;
  const uint32_t guid = rd<uint32_t>(flight + 0xc);
  const int kind = guid == kFlareFlight ? 1 : guid == kNoisemakerFlight ? 2 : 0;
  if (!kind) return;
  const addr root = CompositeOwner(flight);
  const uint64_t key = root ? EntityKey(root) : 0;
  if (!key) return;
  const V3 origin = rv3(player + 0x70);
  if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z)) return;
  const ms_t now = NowMs();
  {
    std::lock_guard<std::mutex> lock(s_originLock);
    s_throws.try_emplace(key, ThrowOrigin{origin, now, kind});
  }
  Log("item: projectile started root=%08X:%08X kind=%d origin=(%.2f %.2f %.2f)",
      unsigned(key >> 32), unsigned(key), kind, origin.x, origin.y, origin.z);
}

void BindStimulus(addr entity, int kind) {
  const addr stimulus = CompositeOwner(entity);
  const addr root = stimulus ? CompositeOwner(stimulus) : 0;
  const uint64_t rootKey = root ? EntityKey(root) : 0;
  const uint64_t nativeKey = rootKey ? EntityKey(entity) : 0;
  if (!nativeKey) return;
  bool bound = false;
  {
    std::lock_guard<std::mutex> lock(s_originLock);
    const auto found = s_throws.find(rootKey);
    if (found != s_throws.end() && found->second.kind == kind)
      bound = s_nativeOrigins.try_emplace(nativeKey, found->second).second;
  }
  if (bound) Log("item: native stimulus %08X:%08X bound to throw %08X:%08X",
      unsigned(nativeKey >> 32), unsigned(nativeKey), unsigned(rootKey >> 32), unsigned(rootKey));
}
// Перехват PlayAnimationRequest (0x6579f0): логируем спек (22 dword), чтобы поймать нативную
// анимацию осмотра предмета (SUSPICIOUS_ITEM_FLOOR), когда ИИ Чужого сам исследует фаер.
void OnPlayAnimEnter(Invocation& inv) {
  if (!g_itemLog.load()) return;
  Safe([&] {
    const addr spec = inv.arg[0];
    if (!spec) return;
    uint32_t s[22]{};
    for (int i = 0; i < 22; i++) s[i] = rd<uint32_t>(spec + addr(i * 4));
    char buf[256];
    int n = 0;
    for (int i = 0; i < 22; i++) n += snprintf(buf + n, sizeof buf - n, "%08X ", s[i]);
    Log("playspec: action %08X type %u spec %s", unsigned(inv.ecx),
        inv.ecx ? unsigned(rd<uint8_t>(inv.ecx + 0x1a)) : 0, buf);
  });
}
void OnTrigEnter(Invocation& inv) {
  if (Interceptor::ActiveDepth(VA(va::CallTriggers)) > 0) return;
  Safe([&] {
    const addr hh = rp(inv.arg[0]);
    const addr ent = hh ? rp(hh + 0xc) : 0;
    if (!ent) return;
    const addr vt = rp(ent);
    const addr vva = InGame(vt) ? ToVA(vt) : vt;
    const uint32_t out = rd<uint32_t>(inv.arg[1]);
    uint32_t eh[2] = {};
    if (out == kOutStarted || out == kOutEntered) {
      const uint32_t guid = rd<uint32_t>(ent + 0xc);
      if (guid == kProjectileMotion && out == kOutStarted && vva == kVtProjectileMotion)
        RecordThrow(ent);
      else if (const int kind = StimulusKind(guid))
        BindStimulus(ent, kind);
    }
    if (g_itemLog.load()) {
      if (vva == 0x012A5928 || vva == 0x013E28FC) return;
      static std::map<uint64_t, ms_t> last;
      const uint64_t key = uint64_t(vva) << 32 | out;
      const ms_t now = NowMs();
      auto it = last.find(key);
      if (it != last.end() && now - it->second < 3000) return;
      last[key] = now;
      if (last.size() > 4096) last.clear();
      if (!eh[0]) Fn<GetEntityHandleFn>(va::GetEntityHandle)(ent, eh);
      const char* nm = MpOutName(out);
      V3 ap{};
      if (player) ap = rv3(player + 0x70);
      Log("itemtrig: vt %08X %08X:%08X out %08X %s ent %08X amanda %.1f %.1f %.1f",
          unsigned(vva), eh[0], eh[1], out, nm ? nm : "?", unsigned(ent), ap.x, ap.y, ap.z);
    }
  });
}
}

// Store the throw in world coordinates so the UI can update its direction as the camera turns.
void ItemEstimate(const V3& item, const V3& origin, int& band, float& bearing) {
  const float d = std::hypot(origin.x - item.x, origin.z - item.z);
  band = int(std::floor(d / 5.f)) * 5;
  bearing = std::atan2(origin.x - item.x, origin.z - item.z);
}

int ItemDirectionSector(float bearing, float cameraYaw) {
  const float relative = WrapPi(bearing - cameraYaw);
  return (int(std::round(relative / (kPi * 0.5f))) % 4 + 4) % 4;
}
static int NativeItemKind(uint32_t type) {
  // The native number-to-name conversion is at 0x008B7EC0/0x008B7D70.
  switch (type) {
    case 4:                           // ACTIVE_FLARE
    case 12: return 1;                // DEAD_FLARE
    case 15: return 2;                // NOISE_MAKER
    default: return 0;
  }
}

bool ReadNativeItemInspection(addr actor, NativeItemInspection& out) {
  if (!actor) return false;
  bool selected = false;
  Safe([&] {
    const addr manager = rp(actor + 0x34ac);
    const addr stage = manager ? rp(manager) : 0;
    if (!stage || rp(stage + 8) != actor) return;
    const addr item = rp(stage + 0x30);
    if (!item) return;
    const V3 position = rv3(item + 8);
    if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) return;
    out = {};
    out.stage = stage;
    out.item = item;
    out.position = position;
    out.kind = NativeItemKind(rd<uint32_t>(item + 0x1c));
    out.progress = rd<uint32_t>(stage + 0x34);
    selected = true;
  });
  return selected;
}

bool FindNativeThrownItem(addr actor, NativeItemInspection& out) {
  if (!ReadNativeItemInspection(actor, out) || !out.kind || out.progress > 6) return false;
  uint64_t key = 0;
  Safe([&] {
    key = uint64_t(rd<uint32_t>(out.item + 0x14)) << 32 | rd<uint32_t>(out.item + 0x18);
  });
  std::lock_guard<std::mutex> lock(s_originLock);
  const auto found = s_nativeOrigins.find(key);
  if (found != s_nativeOrigins.end() && found->second.kind == out.kind) {
    out.origin = found->second.position;
    out.originKnown = true;
  }
  return true;
}

void ItemsGameTick() {
  const ms_t now = NowMs();
  static ms_t nextCleanup = 0;
  if (now < nextCleanup) return;
  nextCleanup = now + 1000;
  std::lock_guard<std::mutex> lock(s_originLock);
  for (auto* registry : {&s_throws, &s_nativeOrigins}) {
    for (auto it = registry->begin(); it != registry->end();) {
      if (now - it->second.at > kItemLifeMs) it = registry->erase(it);
      else ++it;
    }
  }
}
void ItemsReset() {
  std::lock_guard<std::mutex> lock(s_originLock);
  s_throws.clear();
  s_nativeOrigins.clear();
}
// Дамп состояния анимации персонажа (по клавише O): основное действие + спек, вторичные слоты,
// контекст анимации. Нужно, чтобы поймать нативную анимацию осмотра предмета в момент, когда ИИ её играет.
void DumpCharAnim(addr e) {
  Safe([&] {
    const addr a = rp(e + 0x36c);
    const int type = a ? rd<uint8_t>(a + 0x1a) : -1;
    const int flags = a ? rd<uint8_t>(a + 8) : 0;
    Log("animdump: %08X '%s' action %08X type %d flags %02X tree %08X", unsigned(e), CharName(e).c_str(),
        unsigned(a), type, flags, a ? unsigned(rp(a + 0x14)) : 0);
    if (a) {
      uint32_t s[22]{};
      for (int i = 0; i < 22; i++) s[i] = rd<uint32_t>(a + 0x44 + addr(i * 4));
      char buf[256];
      int n = 0;
      for (int i = 0; i < 22; i++) n += snprintf(buf + n, sizeof buf - n, "%08X ", s[i]);
      Log("animdump:   spec %s", buf);
    }
    const addr ctrl = e + 0x370;
    for (int i = 0; i < 6; i++) {
      const addr obj = rp(ctrl + i * 8);
      if (!obj) continue;
      Log("animdump:   sec%d obj %08X type 0x%X vt %08X flags %08X", i, unsigned(obj),
          unsigned(rd<uint16_t>(obj + 0x1e)), unsigned(rp(obj)), unsigned(rd<uint32_t>(obj + 8)));
    }
    const addr ctx = rp(e + 0x3f0);
    if (ctx) {
      char buf[160];
      int n = 0;
      for (int i = 0; i < 12; i++) n += snprintf(buf + n, sizeof buf - n, "%08X ", rd<uint32_t>(ctx + addr(i * 4)));
      Log("animdump:   ctx %08X %s", unsigned(ctx), buf);
    }
  });
}
void ItemDumpKeyTick() {  // 50 мс: O — серия дампов анимации (3 с), чтобы поймать краткую фазу осмотра
  static bool was = false;
  static ms_t until = 0, next = 0;
  const bool down = Down('O');
  const ms_t now = NowMs();
  if (down && !was) {
    until = now + 3000;
    next = 0;
    Log("animdump: ===== O pressed (burst 3s) =====");
  }
  was = down;
  if (now < until && now >= next) {
    next = now + 150;
    for (addr e : ActiveChars()) DumpCharAnim(e);
  }
}
void ItemsDebugLog(const V3& pos) {
  NativeItemInspection selected{};
  if (FindNativeThrownItem(npc, selected))
    Log("item-reg: native stage %u kind %d at %.2f %.2f %.2f distance=%.2f originKnown=%d",
        unsigned(selected.progress), selected.kind, selected.position.x, selected.position.y, selected.position.z,
        std::hypot(pos.x - selected.position.x, pos.z - selected.position.z), int(selected.originKnown));
}

static void TraceNativeItem(Invocation& inv) {
  if (!npc || inv.arg[0] != npc) return;
  const addr manager = rp(npc + 0x34ac);
  const addr stage = manager ? rp(manager) : 0;
  const addr item = stage ? rp(stage + 0x30) : 0;
  if (!item) return;
  const V3 p = rv3(item + 8);
  Log("inspection-tree: %s node=%u stage=%u item=%08X kind=%u position=(%.2f %.2f %.2f)",
      inv.text[0] ? "done" : "reaction",
      unsigned(rd<uint32_t>(inv.ecx + 8)), unsigned(rd<uint32_t>(stage + 0x34)),
      unsigned(item), unsigned(rd<uint32_t>(item + 0x1c)), p.x, p.y, p.z);
}

static void TraceNativeItemDone(Invocation& inv) {
  inv.text[0] = 1;
  TraceNativeItem(inv);
}

static void TraceNativeReactionUpdate(Invocation& inv) {
  if (!ItemInspectionActive() || !npc || inv.arg[0] != npc || !inv.arg[1]) return;
  static addr lastRecord = 0;
  static uint32_t lastState = 0, lastStep = 0;
  const addr record = inv.arg[1];
  const uint32_t state = rd<uint32_t>(record + 4);
  const uint32_t step = rd<uint32_t>(record + 0x40);
  if (record == lastRecord && state == lastState && step == lastStep) return;
  lastRecord = record;
  lastState = state;
  lastStep = step;
  Log("inspection-tree: reaction update node=%u state=%u step=%u ready=%d",
      unsigned(rd<uint32_t>(inv.ecx + 8)), unsigned(state), unsigned(step), int(rd<uint8_t>(npc + 0x2d2)));
}

static void TraceNativeSearchRole(Invocation& inv) {
  if (!g_itemLog.load() || !npc || inv.arg[0] != npc) return;
  const auto role = rd<uint32_t>(inv.ecx + 0xc);
  if (role != 0x08000002 && role != 0x08000003 && role != 0x0800000b) return;
  static uint32_t lastRole=0;
  static ms_t lastAt=0;
  const ms_t now = NowMs();
  if (lastRole == role && now - lastAt < 1000) return;
  lastRole = role;
  lastAt = now;
  Log("inspection-tree: native search role=%08X", unsigned(role));
}

void InstallItems() {
  if (!ResolveNeed("Items", {{"CallTriggers", va::CallTriggers}, {"PlayAnimation", va::PlayAnimation}, {"ItemReaction", va::ItemReaction}, {"ItemDoneStage", va::ItemDoneStage}, {"ItemReactionUpdate", va::ItemReactionUpdate}, {"PerformRole", va::PerformRole}})) return;

  Interceptor::Attach(VA(va::CallTriggers), OnTrigEnter, nullptr, false);
  Interceptor::Attach(VA(va::PlayAnimation), OnPlayAnimEnter, nullptr, false);
  Interceptor::Attach(VA(va::ItemReaction), TraceNativeItem, nullptr);
  Interceptor::Attach(VA(va::ItemDoneStage), TraceNativeItemDone, nullptr);
  Interceptor::Attach(VA(va::ItemReactionUpdate), nullptr, TraceNativeReactionUpdate);
  Interceptor::Attach(VA(va::PerformRole), TraceNativeSearchRole, nullptr);
  Every(50, "item-dumpkey", ItemDumpKeyTick);
}
