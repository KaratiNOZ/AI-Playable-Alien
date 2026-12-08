// api.cpp — публичный C ABI мода (alienmod_api.h): версия, снапшот, кольцо событий, управление.
// Потребитель — внешняя DLL в процессе AI.exe (например, сторонний мультиплеер-мод).
// Все экспорты можно звать из любого потока, кроме DllMain: снапшот читает только атомики/зеркала,
// сеттеры атомарны. s_apiLock — листовой замок: берётся внутри JsLock/s_mx, сам их никогда не берёт
// (порядок JsLock → s_mx → apiLock).
#include "alienmod_api.h"
#include "version.h"
#include "common.h"
#include "state.h"
#include "game.h"
#include "mp.h"
#include <cstddef>
#include <cstring>
#include <mutex>

std::string LevelCurrentName();  // standalone.cpp

static_assert(sizeof(AlienModState) == 224, "AlienModState layout is ABI — see API.md");
static_assert(sizeof(AlienModEvent) == 112, "AlienModEvent layout is ABI — see API.md");
static_assert(offsetof(AlienModState, tick_ms) == 216, "AlienModState layout is ABI");
static_assert(offsetof(AlienModEvent, seq) == 16, "AlienModEvent layout is ABI");

namespace {
CRITICAL_SECTION s_apiLock;
std::once_flag s_apiLockOnce;
void LockApi() {
  std::call_once(s_apiLockOnce, [] { InitializeCriticalSection(&s_apiLock); });
  EnterCriticalSection(&s_apiLock);
}
struct ApiUnlock { ~ApiUnlock() { LeaveCriticalSection(&s_apiLock); } };

constexpr uint32_t kRingCap = 256;
AlienModEvent s_ring[kRingCap]{};
uint64_t s_seq = 0, s_readSeq = 0;
uint32_t s_lost = 0;
bool s_resyncPending = false;
char s_levelName[96]{};
std::atomic<int> s_netOverride{ -1 };

void Store(uint32_t type, uint32_t a, uint32_t b, uint32_t c, uint32_t d, const char* text, bool countLoss) {
  ++s_seq;
  if (countLoss && s_seq > kRingCap) {
    const uint64_t victim = s_seq - kRingCap;
    if (victim > s_readSeq) {
      if (!s_lost) s_resyncPending = true;  // RESYNC один раз на первое переполнение; дальше — счётчик lost
      ++s_lost;
    }
  }
  AlienModEvent& e = s_ring[s_seq % kRingCap];
  e = {};
  e.struct_size = sizeof(AlienModEvent);
  e.type = type;
  e.seq = s_seq;
  e.time_ms = uint64_t(NowMs());
  e.a = a; e.b = b; e.c = c; e.d = d;
  if (text) strncpy(e.text, text, sizeof e.text - 1);
}
}  // namespace

void ApiEvent(uint32_t type, uint32_t a, uint32_t b, uint32_t c, uint32_t d, const char* text) {
  LockApi(); ApiUnlock u;
  Store(type, a, b, c, d, text, true);
  if (s_resyncPending) {
    s_resyncPending = false;
    Store(AMEVT_RESYNC, s_lost, 0, 0, 0, nullptr, false);
  }
}

bool ApiNetworkEffective() {
  const int o = s_netOverride.load();
  return o >= 0 ? o != 0 : MpAlienGameplay();
}

bool ApiNetworkMatchActive() {
  return s_netOverride.load() == 1 || MpSessionInProgress();
}

// Из OnGameFrame (поток игры, после JsUnlock): переходы состояния → события, зеркало имени уровня.
void ApiGameTick() {
  if (!g_modActive.load()) return;
  static bool have = false, prevInspect = false, prevNet = false;
  static int prevChar = -1;
  const bool inspecting = g_inspecting.load();
  const bool net = g_apiNetwork.load() != 0;
  const int ch = g_apiHugger.load() ? 3 : g_apiNpc.load() ? 1 : 0;
  if (have) {
    if (inspecting != prevInspect)
      ApiEvent(inspecting ? AMEVT_INSPECT_START : AMEVT_INSPECT_END, uint32_t(g_inspectionHint.load()));
    if (net != prevNet) ApiEvent(AMEVT_NETWORK_CHANGE, uint32_t(net));
    if (ch != prevChar) ApiEvent(AMEVT_CHARACTER_SWITCH, uint32_t(ch), uint32_t(prevChar));
  }
  have = true; prevInspect = inspecting; prevNet = net; prevChar = ch;
  static ms_t lvAt = 0;
  const ms_t now = NowMs();
  if (now - lvAt >= 250) {
    lvAt = now;
    std::string lv;
    Safe([&] { lv = LevelCurrentName(); });
    LockApi(); ApiUnlock u;
    strncpy(s_levelName, lv.c_str(), sizeof s_levelName - 1);
    s_levelName[sizeof s_levelName - 1] = 0;
  }
}

extern "C" {

__declspec(dllexport) uint32_t AlienModApiVersion(void) { return ALIENMOD_API_VERSION; }
__declspec(dllexport) const char* AlienModVersionString(void) { return ALIENMOD_VERSION_STR; }
__declspec(dllexport) uint32_t AlienModGameStamp(void) { return uint32_t(kGameStamp); }

__declspec(dllexport) int32_t AlienModGetState(AlienModState* out) {
  if (!out || out->struct_size < 8) return 0;
  AlienModState s{};
  s.struct_size = sizeof s;
  s.api_version = ALIENMOD_API_VERSION;
  s.active = g_modActive.load() ? 1u : 0u;
  s.wrong_game = g_wrongGame.load() ? 1u : 0u;
  s.cam_mode = camMode.load();
  s.char_kind = g_apiHugger.load() ? 3 : g_apiNpc.load() ? 1 : 0;
  s.inspecting = g_inspecting.load() ? 1u : 0u;
  s.actions_allowed = g_inspectionActions.load() ? 1u : 0u;
  s.inspection_hint = g_inspectionHint.load();
  s.cooldown_s = g_inspectionCooldown.load();
  s.inspection_progress = g_inspectionProgress.load();
  s.network_effective = g_apiNetwork.load();
  s.network_override = s_netOverride.load();
  s.mp_enabled = MpDisabled() ? 0u : 1u;
  s.mp_role = uint32_t(MpRole());
  s.mp_state = uint32_t(MpState());
  s.game_stamp = uint32_t(kGameStamp);
  strncpy(s.mod_version, ALIENMOD_VERSION_STR, sizeof s.mod_version - 1);
  {
    LockApi(); ApiUnlock u;
    memcpy(s.level_name, s_levelName, sizeof s.level_name);
  }
  s.npc = uint32_t(g_apiNpc.load());
  s.player = uint32_t(g_apiPlayer.load());
  s.loco = uint32_t(g_apiLoco.load());
  s.hugger = uint32_t(g_apiHugger.load());
  s.tick_ms = uint64_t(NowMs());
  const uint32_t want = out->struct_size;
  const uint32_t n = want < sizeof s ? want : uint32_t(sizeof s);
  memcpy(out, &s, n);
  if (want > sizeof s)
    memset(reinterpret_cast<char*>(out) + sizeof s, 0, want - sizeof s);
  return s.active ? 1 : -1;
}

__declspec(dllexport) uint32_t AlienModPollEvents(uint64_t after_seq, AlienModEvent* buf, uint32_t max,
                                                  uint64_t* next_seq, uint32_t* lost) {
  if (next_seq) *next_seq = after_seq;
  if (lost) *lost = 0;
  if (!buf || !max) return 0;
  LockApi(); ApiUnlock u;
  if (lost) *lost = s_lost;
  if (after_seq >= s_seq) return 0;
  const uint64_t oldest = s_seq > kRingCap ? s_seq - kRingCap + 1 : 1;
  uint64_t from = after_seq + 1;
  if (from < oldest) from = oldest;
  uint32_t n = 0;
  for (uint64_t q = from; q <= s_seq && n < max; ++q) {
    buf[n] = s_ring[q % kRingCap];
    ++n;
  }
  if (n) {
    const uint64_t last = buf[n - 1].seq;
    if (next_seq) *next_seq = last;
    if (last > s_readSeq) s_readSeq = last;
  }
  return n;
}

__declspec(dllexport) int32_t AlienModSetNetworkOverride(int32_t mode) {
  if (mode < -1) mode = -1;
  if (mode > 1) mode = 1;
  return s_netOverride.exchange(mode);
}

__declspec(dllexport) int32_t AlienModSetActionsAllowed(int32_t on) {
  const int32_t prev = g_inspectionActions.load() ? 1 : 0;
  InspectionSetActions(on != 0);
  return prev;
}

__declspec(dllexport) int32_t AlienModSetMpEnabled(int32_t on) {
  return MpSetDisabled(on == 0) ? 0 : 1;
}

}  // extern "C"

#ifdef _MSC_VER
// x86 MSVC декорирует cdecl ведущим подчёркиванием — экспорт без декораций, как у MinGW (--kill-at)
#pragma comment(linker, "/EXPORT:AlienModApiVersion=_AlienModApiVersion")
#pragma comment(linker, "/EXPORT:AlienModVersionString=_AlienModVersionString")
#pragma comment(linker, "/EXPORT:AlienModGameStamp=_AlienModGameStamp")
#pragma comment(linker, "/EXPORT:AlienModGetState=_AlienModGetState")
#pragma comment(linker, "/EXPORT:AlienModPollEvents=_AlienModPollEvents")
#pragma comment(linker, "/EXPORT:AlienModSetNetworkOverride=_AlienModSetNetworkOverride")
#pragma comment(linker, "/EXPORT:AlienModSetActionsAllowed=_AlienModSetActionsAllowed")
#pragma comment(linker, "/EXPORT:AlienModSetMpEnabled=_AlienModSetMpEnabled")
#endif
