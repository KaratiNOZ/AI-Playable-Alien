// gamemenu.cpp — «Совместная игра» прямо в меню игры (главное меню NEWFRONTENDMENU.GFX и меню паузы PAUSEMENU.GFX —
// Scaleform AS3): создать лобби, зайти к другу, режим / миссия / карта / сложность переключателями игры, роль — экраном
// выбора персонажа из DLC (с портретами), игроки (выгнать, забанить), «Начать игру». Окно мода для этого не нужно.
//
// Как устроены меню игры (по байткоду AS3, %TEMP%\claude\ui\avm2.py; подробно — MULTIPLAYER.md, «Меню игры»):
//   * экран-оверлей ищет FUN_00810420(менеджер *(0x0174a78c), имя): «pause_menu», «NEW_FRONTEND_MENU». У экрана +8 —
//     GFx::Movie (у меню паузы появляется только пока оно открыто), +0x28 — показан, +0x68 — указатель на GFx::Value корня
//     (PauseMenu / NewFrontendMenu, оба extends GameMenu). Перед вызовами в AS3 игра берёт критическую секцию менеджера
//     (+4) и «закрепляет» Movie за своим потоком: Movie vt+0x6c(id потока), vt+0xc0() -> объект, +0x14 = id.
//   * root.menu (Menu) -> rootPage (MenuPage); пункт — new frontend.menu.MenuItem(подпись, обработчик(событие)),
//     подменю — MenuItemExpandable(подпись), его страница — item.page; переключатель «‹ значение ›» — как сложность в
//     настройках игры: new MenuItemOptionOptionStepper(подпись, значения[], подписи[], обработчик), новое значение —
//     selectedIndex (сеттер сам глушит событие, пока его ставят из кода); после добавления —
//     menu.rebuildItemMap/rebuildPageMap/refresh. Подпись — любой текст (если это не ключ локализации, он и выводится).
//   * экран выбора персонажа DLC: root.setCharacterSelection(массив dlc.utils.CharacterData {id, name, description,
//     icon, image}) — портрет грузится как "DLC/" + image (DATA\UI\DLC\*.DDS, 248x456 DXT1) и переключает состояние меню
//     в DLC_CHAR (fe_set_state -> FUN_00848ca0(экран, 4, анимация); 1 — меню, 3 — выбор карты). Выбор —
//     ExternalInterface "request_gameplay_start"(id) -> FUN_00823d50(экран, id). Наши карточки — id "MP_…": их выбор
//     перехватываем (игра не запускает выживание), «назад» (в DLC_MAP) — уводим в меню.
//   * GFx::Value (24 байта): +0 ObjectInterface*, +4 тип (2 bool, 3 int, 6 строка, 8 объект, 10 экранный объект;
//     0x40 — управляемый), +8 данные. ObjectInterface: vt+8 Release, +0x10 GetMember, +0x14 SetMember, +0x18 Invoke.
//     Объекты создаёт AS3::MovieRoot (vtable 0x014872E8, ищем среди полей Movie): +0xB8 CreateObject(out, класс, args, n),
//     +0xBC CreateArray(out), +0xC0 CreateFunction(out, FunctionHandler*, userData).
//   * обработчик наших пунктов — своя функция C++: Scaleform зовёт vt[1](const Params&) — Params {pRetVal, pMovie, pThis,
//     pArgsWithThis, pArgs, ArgCount, pUserData} (FUN_00ee66f0); userData — номер пункта. MenuItem подписывает обработчик
//     со слабой ссылкой — функции AS3 держим сами, пока жив Movie.
//   * тик — SteamAPI_RunCallbacks (поток интерфейса игры).
// Ссылки на объекты AS3 держим только пока экран показан. 02.10.2026: с включёнными кнопками игра дважды зависла на
// загрузке уровня из главного меню (01.10 21:53 и 02.10 04:10; с выключенными — все загрузки шли): главный поток ждал
// задачу загрузки, пока мод держал объекты меню и «закреплял» его Movie за собой. Теперь: экран закрывается
// (FUN_00804f30 — так его закрывают запуск режима, «Продолжить» и т. п.) — сразу отпускаем свои объекты (это ещё внутри
// обработчика игры, Movie её); запуск режима мультиплеера отпускает их сам (GameMenuReleaseNow); в меню лезем, только
// пока игра спокойно стоит в нём (главное меню — состояние игры 2, пауза — 4) и экран показан; после закрытия — 10 с тишины.
#include "game.h"
#include "ModApi.h"
#include "interceptor.h"
#include "mp.h"
#include "mp_concept_portraits_resources.h"
#include "mp_portraits.h"
#include "puppet.h"
#include "state.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

const std::wstring& ModBase();  // runtime.cpp

namespace {

namespace gva {  // алиасы va:: — адреса резолвятся паттерн-сканированием (resolve.cpp)
inline addr& UiManager = va::OverlayMgrPtr;
inline addr& FindOverlay = va::FindOverlay;
inline addr& AsMovieRootVt = va::AsMovieRootVt;
inline addr& ScreenClose = va::ScreenClose;
inline addr& ScreenSetState = va::ScreenSetState;
inline addr& GameplayStart = va::GameplayStart;
inline addr& LoadSave = va::LoadSave;
inline addr& GameReset = va::LoadLevel1;
inline addr& QueueLevel = va::QueueLevel;
inline addr& MenuLoadLevel = va::MenuLoadLevel;
}
enum { FE_MENU = 1, FE_DLC_MAP = 3, FE_DLC_CHAR = 4 };
constexpr int kPlayPageId = 6;  // frontend.enum.MenuPageId.PLAY_GAME
constexpr int kPauseLoadGameItemId = 5;  // frontend.enum.MenuItemId.LOAD_GAME in PAUSEMENU.GFX

struct GValue { addr iface; uint32_t type; uint32_t v[2]; uint32_t aux[2]; };
static_assert(sizeof(GValue) == 24, "GFx::Value — 24 байта");
enum : uint32_t { VT_Undefined = 0, VT_Boolean = 2, VT_Int = 3, VT_UInt = 4, VT_Number = 5, VT_String = 6, VT_Object = 8,
                  VT_Array = 9, VT_DisplayObject = 10, VT_Closure = 11, VTC_Managed = 0x40, VTC_TypeMask = 0x8F };

typedef bool(__thiscall* GetMemberFn)(addr iface, addr pdata, const char* name, GValue* out, bool isdobj);
typedef bool(__thiscall* SetMemberFn)(addr iface, addr pdata, const char* name, const GValue* v, bool isdobj);
typedef bool(__thiscall* InvokeFn)(addr iface, addr pdata, GValue* result, const char* name, const GValue* args, uint32_t nargs, bool isdobj);
typedef void(__thiscall* ReleaseFn)(addr iface, GValue* v, addr pdata);
typedef void(__thiscall* CreateObjectFn)(addr asRoot, GValue* out, const char* cls, const GValue* args, uint32_t nargs);
typedef void(__thiscall* CreateArrayFn)(addr asRoot, GValue* out);
typedef void(__thiscall* CreateFunctionFn)(addr asRoot, GValue* out, void* handler, void* userData);
typedef addr(__thiscall* FindOverlayFn)(addr mgr, const char* name);
typedef void(__thiscall* MovieThreadFn)(addr movie, DWORD tid);
typedef addr(__thiscall* MovieGetFn)(addr movie);
typedef addr(__cdecl* SteamGetFn)();
typedef const char*(__thiscall* GameLangFn)(addr self);
typedef void(__thiscall* SetStateFn)(addr screen, int state, bool animate);
template <class F> F VSlot(addr obj, addr off) { return reinterpret_cast<F>(rp(rp(obj) + off)); }

bool IsDObj(const GValue& v) { return (v.type & VTC_TypeMask) == VT_DisplayObject; }
bool IsObj(const GValue& v) {
  const uint32_t t = v.type & 0x0F;
  return v.iface && (t == VT_Object || t == VT_Array || t == VT_DisplayObject || t == VT_Closure);
}
void Rel(GValue& v) {
  if ((v.type & VTC_Managed) && v.iface) VSlot<ReleaseFn>(v.iface, 8)(v.iface, &v, v.v[0]);
  v = GValue{};
}
bool Get(const GValue& o, const char* name, GValue& out) {
  Rel(out);
  return IsObj(o) && VSlot<GetMemberFn>(o.iface, 0x10)(o.iface, o.v[0], name, &out, IsDObj(o));
}
bool Set(const GValue& o, const char* name, const GValue& v) {
  return IsObj(o) && VSlot<SetMemberFn>(o.iface, 0x14)(o.iface, o.v[0], name, &v, IsDObj(o));
}
bool Call(const GValue& o, const char* name, const GValue* args = nullptr, uint32_t n = 0) {
  GValue tmp{};
  const bool ok = IsObj(o) && VSlot<InvokeFn>(o.iface, 0x18)(o.iface, o.v[0], &tmp, name, args, n, IsDObj(o));
  Rel(tmp);
  return ok;
}
GValue Int(int i);
bool GetPlayPage(const GValue& menu, GValue& page) {
  const GValue id = Int(kPlayPageId);
  return IsObj(menu) && VSlot<InvokeFn>(menu.iface, 0x18)(
      menu.iface, menu.v[0], &page, "getPageFromId", &id, 1, IsDObj(menu)) && IsObj(page);
}
GValue Str(const char* s) { GValue v{}; v.type = VT_String; v.v[0] = addr(s); return v; }
GValue Int(int i) { GValue v{}; v.type = VT_Int; v.v[0] = uint32_t(i); return v; }
GValue Bool(bool b) { GValue v{}; v.type = VT_Boolean; v.v[0] = b ? 1u : 0u; return v; }
GValue Number(double x) { GValue v{}; v.type = VT_Number; memcpy(v.v, &x, sizeof x); return v; }
int AsInt(const GValue& v) {
  switch (v.type & 0x0F) {
    case VT_Int: case VT_UInt: return int(v.v[0]);
    case VT_Number: { double d; memcpy(&d, v.v, 8); return int(d); }
    default: return -1;
  }
}

// ---------------- язык подписей: как у игры (Steam), иначе как у мода ----------------
int s_ru = -1;
bool Ru() {
  if (s_ru < 0) {
    s_ru = g_lang ? 0 : 1;
    if (HMODULE dll = GetModuleHandleA("steam_api.dll"))
      if (auto f = reinterpret_cast<SteamGetFn>(reinterpret_cast<void*>(GetProcAddress(dll, "SteamApps"))))
        if (const addr apps = f()) {
          const char* l = VSlot<GameLangFn>(apps, 4 * 4)(apps);  // ISteamApps::GetCurrentGameLanguage
          if (l && *l) s_ru = strcmp(l, "russian") == 0 ? 1 : 0, Log("game menu: game language %s", l);
        }
  }
  return s_ru == 1;
}
const char* L(const char* ru, const char* en) { return Ru() ? ru : en; }

// ---------------- наши пункты ----------------
constexpr int kFriends = 8, kPlayers = kMpMaxClients, kViews = kMpMaxClients + 1;
enum ItemId {
  I_ROOT,       // Alien: Isolation Multiplayer — подменю страницы «Играть»
  I_SERVERS, I_NO_SERVERS, I_SERVER0, I_STATUS = I_SERVER0 + kFriends,
  I_HOST,       // создать лобби
  I_JOIN, I_LOBBY_ID,
  I_FRIEND0, I_LAST = I_FRIEND0 + kFriends, I_CLIP,
  I_MODE, I_MISSION, I_DIFF,
  I_ROLE,
  I_START,      // начать игру
  I_PLAYERS,    // подменю игроков
  I_PL0,        // хост: игрок k — подменю (выгнать / забанить)
  I_KICK0 = I_PL0 + kPlayers, I_BAN0 = I_KICK0 + kPlayers,
  I_PV0 = I_BAN0 + kPlayers,  // клиент: игроки лобби (только посмотреть)
  I_CLOSE = I_PV0 + kViews,   // хост: закрыть лобби
  I_CLIENT_PLAYERS, I_CLIENT_MODE, I_CLIENT_MISSION, I_CLIENT_DIFF, I_CLIENT_ROLE, I_CLIENT_START, I_LEAVE,
  I_INVITE, I_INVITE_STATUS, I_INVITE0, I_COUNT = I_INVITE0 + kFriends
};
enum Kind { K_BTN, K_EXP, K_STEP };
struct Spec { Kind kind; int parent; };  // parent — подменю, где лежит пункт (-1 — корень меню игры)
Spec SpecOf(int i) {
  if (i == I_ROOT) return { K_EXP, -1 };
  if (i == I_JOIN || i == I_SERVERS || i == I_HOST) return { K_EXP, I_ROOT };
  if (i >= I_NO_SERVERS && i < I_STATUS) return { K_BTN, I_SERVERS };
  if (i == I_LOBBY_ID || i == I_STATUS || (i >= I_CLIENT_PLAYERS && i <= I_LEAVE)) return { K_BTN, I_JOIN };
  if (i >= I_FRIEND0 && i <= I_CLIP) return { K_BTN, I_JOIN };
  if (i == I_PLAYERS || i == I_INVITE) return { K_EXP, I_HOST };
  if (i >= I_INVITE_STATUS && i < I_COUNT) return { K_BTN, I_INVITE };
  if (i == I_MODE || i == I_ROLE || i == I_START || i == I_CLOSE) return { K_BTN, I_HOST };
  if (i == I_MISSION || i == I_DIFF) return { K_STEP, I_HOST };
  if (i >= I_PL0 && i < I_PL0 + kPlayers) return { K_EXP, I_PLAYERS };
  if (i >= I_KICK0 && i < I_KICK0 + kPlayers) return { K_BTN, I_PL0 + (i - I_KICK0) };
  if (i >= I_BAN0 && i < I_BAN0 + kPlayers) return { K_BTN, I_PL0 + (i - I_BAN0) };
  if (i >= I_PV0 && i < I_PV0 + kViews) return { K_BTN, I_PLAYERS };
  return { K_BTN, I_ROOT };
}
const int kOrder[] = { I_ROOT, I_SERVERS, I_HOST, I_JOIN, I_LOBBY_ID, I_STATUS, I_PLAYERS, I_INVITE, I_MODE, I_MISSION,
                       I_DIFF, I_ROLE, I_START, I_CLOSE, I_CLIENT_PLAYERS, I_CLIENT_MODE, I_CLIENT_MISSION,
                       I_CLIENT_DIFF, I_CLIENT_ROLE, I_CLIENT_START, I_LEAVE };
constexpr int kIdBase = 0x41500;  // MenuItem.data наших пунктов: kIdBase + ItemId
constexpr int kHostPageBack = I_COUNT;

void ReturnFromModPage(const GValue& menu) {
  GValue item{}, data{};
  if (Get(menu, "selectedItem", item) && Get(item, "data", data)) {
    const int id = AsInt(data);
    if (id > kIdBase && id < kIdBase + I_COUNT) {
      const GValue args[] = { Int(kPlayPageId), Int(0) };
      Call(menu, "setCurrentPage", args, 2);
    }
  }
  Rel(data);
  Rel(item);
}

struct MenuKind {
  const char* overlay;   // имя экрана-оверлея
  int index;             // позиция на странице «Играть»
  int gameState;         // в каком состоянии игры этот экран можно трогать (пауза — 4, главное меню — 2)
  bool pause;            // меню паузы: только состояние, игроки, выйти / закрыть
  // живое (только пока тот же Movie)
  addr screen = 0, movie = 0, rootData = 0;
  bool injected = false, failed = false;
  GValue menu{}, items[I_COUNT]{}, fns[I_COUNT]{};  // fns — держим, пока жив Movie (подписка у MenuItem слабая)
  GValue hostBackFn{};
  std::string label[I_COUNT], desc[I_COUNT];
  bool shown[I_COUNT]{};
  int step[I_COUNT]{};    // что стоит в переключателе
  bool startEnabled = true;
  bool clientPageOpened = false;
  ms_t roleFadeAt = 0;
  bool roleFadeIn = false;
  uint64_t serverIds[kFriends]{}, friendIds[kFriends]{};
  uint64_t inviteIds[kFriends]{};
  ms_t refreshAt = 0, quietUntil = 0;
};
MenuKind s_menus[] = { { "NEW_FRONTEND_MENU", 1, 2, false } };
// состояние игры: *(*(G0)+0x48)+8 — 2 меню, 4 уровень, 5 конец игры, 6 загрузка
int GameState() {
  int st = 0;
  Safe([&] {
    const addr g0 = rp(VA(va::GameGlobals));
    const addr game = g0 ? rp(g0 + 0x48) : 0;
    st = game ? rd<int>(game + 8) : 0;
  });
  return st;
}
// тик, закрытие экрана и выбор персонажа могут прийти из разных потоков — состояние меню трогает кто-то один
std::atomic<bool> s_busy{ false };
std::atomic<DWORD> s_uiTid{ 0 };            // поток интерфейса игры (тот, что зовёт SteamAPI_RunCallbacks)
std::atomic<bool> s_releaseReq{ false };   // загрузка началась не в потоке интерфейса — тик отпустит объекты меню
std::atomic<bool> s_pauseBackRequested{ false };
std::atomic<bool> s_mapBackRequested{ false };
std::atomic<int> s_mapWheel{ 0 };
std::atomic<uint64_t> s_mapWheelLast[2]{};
bool s_mapCursorUnlocked = false;
std::atomic<ms_t> s_mapSeenAt{ 0 };
std::atomic<addr> s_mapScreen{ 0 };
std::atomic<int> s_alienMapFloor{ -1 };
std::atomic<int> s_floorGuess{ -1 };
std::atomic<addr> s_floorGuessMap{ 0 };
std::atomic<bool> s_menuUnloading{ false }, s_menuAttached{ false };
struct Busy {
  bool ok;
  Busy() : ok(!s_busy.exchange(true)) {}
  ~Busy() {
    if (ok) s_busy = false;
  }
};

addr Overlay(const char* name) {
  const addr mgr = rp(VA(gva::UiManager));
  return mgr ? Fn<FindOverlayFn>(gva::FindOverlay)(mgr, name) : 0;
}
// AS3::MovieRoot экрана — среди полей Movie указатель на объект с его vtable (смещение запоминаем)
addr s_asRootOff = 0;
addr AsRoot(addr movie) {
  const addr vt = VA(gva::AsMovieRootVt);
  if (s_asRootOff) {
    addr p = 0, pv = 0;
    if (SafeRead(movie + s_asRootOff, p) && p && SafeRead(p, pv) && pv == vt) return p;
  }
  for (addr off = 4; off < 0x800; off += 4) {
    addr p = 0, pv = 0;
    if (!SafeRead(movie + off, p) || !p || (p & 3)) continue;
    if (!SafeRead(p, pv) || pv != vt) continue;
    if (s_asRootOff != off) Log("game menu: AS3 MovieRoot at Movie+0x%X", unsigned(off));
    s_asRootOff = off;
    return p;
  }
  return 0;
}
// захватить Movie для этого потока, как игра перед вызовами в AS3; без ожидания — если интерфейс занят, в другой раз
struct MovieLock {
  CRITICAL_SECTION* cs = nullptr;
  bool ok = false;
  explicit MovieLock(addr movie) {
    const addr mgr = rp(VA(gva::UiManager));
    if (!mgr || !movie) return;
    cs = reinterpret_cast<CRITICAL_SECTION*>(mgr + 4);
    if (!TryEnterCriticalSection(cs)) {
      cs = nullptr;
      return;
    }
    const DWORD tid = GetCurrentThreadId();
    ok = Safe([&] {
      VSlot<MovieThreadFn>(movie, 0x6c)(movie, tid);
      if (const addr h = VSlot<MovieGetFn>(movie, 0xc0)(movie)) wr<DWORD>(h + 0x14, tid);
    });
    if (!ok) LeaveCriticalSection(cs), cs = nullptr;
  }
  ~MovieLock() {
    if (cs) LeaveCriticalSection(cs);
  }
};

enum Picker { PICK_NONE, PICK_CLIENT, PICK_SURVIVOR, PICK_HOST };
std::atomic<int> s_pick{ PICK_NONE };
std::atomic<addr> s_pickScreen{ 0 };

GValue ScreenRoot(addr screen) {
  const addr ptr = screen ? rp(screen + 0x68) : 0;
  return ptr ? *reinterpret_cast<const GValue*>(ptr) : GValue{};
}

bool InvokeResult(const GValue& object, const char* method, GValue& result, const GValue& argument) {
  return IsObj(object) && VSlot<InvokeFn>(object.iface, 0x18)(
      object.iface, object.v[0], &result, method, &argument, 1, IsDObj(object));
}

bool GetNumber(const GValue& object, const char* property, double& value) {
  GValue result{};
  bool ok = Get(object, property, result);
  if (ok && (result.type & VTC_TypeMask) == VT_Number) std::memcpy(&value, result.v, sizeof value);
  else if (ok && (result.type & VTC_TypeMask) == VT_Int) value = int32_t(result.v[0]);
  else if (ok && (result.type & VTC_TypeMask) == VT_UInt) value = result.v[0];
  else ok = false;
  Rel(result);
  return ok && std::isfinite(value);
}

void UpdateMapMarker(addr movie, const GValue& pan, size_t slot, bool visible, double x, double y, double rotation) {
  char name[32];
  std::snprintf(name, sizeof name, "gagenMpPlayer%u", unsigned(slot));
  GValue marker{};
  InvokeResult(pan, "getChildByName", marker, Str(name));
  if (!IsObj(marker) && visible) {
    Rel(marker);
    if (const addr asRoot = AsRoot(movie)) {
      // The native "you are here" marker is the mcMapPlayer symbol; reuse it so the
      // partner's marker looks identical. Fall back to a plain circle if the class
      // cannot be instantiated on this movie.
      VSlot<CreateObjectFn>(asRoot, 0xb8)(asRoot, &marker, "mcMapPlayer", nullptr, 0);
      const bool native = IsObj(marker);
      if (!native) {
        VSlot<CreateObjectFn>(asRoot, 0xb8)(asRoot, &marker, "flash.display.Shape", nullptr, 0);
        GValue graphics{};
        if (Get(marker, "graphics", graphics)) {
          const GValue edge[]{Int(0x10232a), Number(.95)}, fill[]{Int(0x71ecff), Number(1.0)};
          const GValue outer[]{ Int(0), Int(0), Int(7) }, inner[]{ Int(0), Int(0), Int(4) };
          Call(graphics, "beginFill", edge, 2);
          Call(graphics, "drawCircle", outer, 3);
          Call(graphics, "endFill");
          Call(graphics, "beginFill", fill, 2);
          Call(graphics, "drawCircle", inner, 3);
          Call(graphics, "endFill");
        }
        Rel(graphics);
      }
      if (IsObj(marker)) {
        Set(marker, "name", Str(name));
        Call(pan, "addChild", &marker, 1);
        static bool logged = false;
        if (!logged) { Log("mp map: peer marker created (mcMapPlayer=%d)", int(native)); logged = true; }
      }
    }
  }
  if (visible && IsObj(marker)) {
    Set(marker, "x", Number(x));
    Set(marker, "y", Number(y));
    Set(marker, "rotation", Number(rotation));
  }
  Set(marker, "visible", Bool(visible));
  Rel(marker);
}

void UpdateSearchArea(addr movie, const GValue& pan, bool visible, double x, double y, double w, double h) {
  const GValue name = Str("gagenMpSearchArea");
  GValue marker{};
  InvokeResult(pan, "getChildByName", marker, name);
  if (!IsObj(marker) && visible) {
    Rel(marker);
    if (const addr asRoot = AsRoot(movie)) {
      VSlot<CreateObjectFn>(asRoot, 0xb8)(asRoot, &marker, "mcObjectiveMarkerSet", nullptr, 0);
      if (IsObj(marker)) {
        const GValue frame = Str("large");
        Call(marker, "gotoAndStop", &frame, 1);
        GValue label{};
        if (Get(marker, "txt_objective_text", label)) Set(label, "visible", Bool(false));
        Rel(label);
        Set(marker, "mouseChildren", Bool(false));
      } else {
        VSlot<CreateObjectFn>(asRoot, 0xb8)(asRoot, &marker, "flash.display.Shape", nullptr, 0);
        GValue graphics{};
        if (Get(marker, "graphics", graphics)) {
          const GValue inner[]{Number(1), Int(0xe4e9e9), Number(.58)};
          const GValue outer[]{Number(1), Int(0xe4e9e9), Number(.72)};
          const GValue circle[]{Int(0), Int(0), Int(44)};
          Call(graphics, "lineStyle", inner, 3);
          Call(graphics, "drawCircle", circle, 3);
          Call(graphics, "lineStyle", outer, 3);
          constexpr int dashes = 32;
          constexpr double step = 6.283185307179586 / dashes;
          for (int i = 0; i < dashes; ++i) {
            const double start = i * step;
            const GValue from[]{Number(50.0 * std::cos(start)), Number(50.0 * std::sin(start))};
            const GValue to[]{Number(50.0 * std::cos(start + .56 * step)), Number(50.0 * std::sin(start + .56 * step))};
            Call(graphics, "moveTo", from, 2);
            Call(graphics, "lineTo", to, 2);
          }
        }
        Rel(graphics);
      }
      if (IsObj(marker)) {
        Set(marker, "name", name);
        Set(marker, "mouseEnabled", Bool(false));
        const GValue args[]{marker, Int(1)};
        Call(pan, "addChildAt", args, 2);
      }
    }
  }
  if (visible && IsObj(marker)) {
    Set(marker, "x", Number(x));
    Set(marker, "y", Number(y));
    Set(marker, "width", Number(std::min(w, h)));
    Set(marker, "height", Number(std::min(w, h)));
  }
  Set(marker, "visible", Bool(visible));
  Rel(marker);
}

void DirectorHintNoticeTick(ms_t now) {
  static ms_t lastNotice = 0, hideAt = 0;
  static addr noticeMovie = 0;
  if (!MpAlienGameplay()) {
    hideAt = 0;
    return;
  }
  if (g_mpPauseMenuOpen || GameMenuMapActive() || g_alienVentView.load()) return;
  const MpSearchHint hint = PupAlienSearchHint();
  const bool show = hint.phase == MpSearchPhase::Offered && hint.offeredAt != lastNotice;
  if (!show && (!hideAt || now < hideAt)) return;
  const addr screen = Overlay("pickupOverlay");
  const addr movie = screen ? rp(screen + 8) : 0;
  if (!movie || !rd<uint8_t>(screen + 0x28)) return;
  MovieLock lock(movie);
  if (!lock.ok) return;
  const GValue root = ScreenRoot(screen);
  if (!IsObj(root)) return;
  if (hideAt && (now >= hideAt || show)) {
    if (movie == noticeMovie) Call(root, "HideMessage");
    hideAt = 0;
  }
  if (!show) return;
  const GValue args[]{
      Str(L("ПОДСКАЗКА!", "HINT!")),
      Str(L("ЗАЙДИ В ВЕНТИЛЯЦИЮ ЧТОБЫ УЗНАТЬ", "ENTER A VENT TO LEARN MORE")),
      Str(""), Str("")};
  if (Call(root, "ShowMessage", args, 4)) {
    lastNotice = hint.offeredAt;
    hideAt = now + 4500;
    noticeMovie = movie;
    Log("mp director hint: native objective notice shown");
  }
}

void OnMapDisabled(Invocation& inv) {
  if (!MpAlienGameplay()) return;
  Safe([&] {
    const addr screen = inv.ecx;
    if (!screen || !rd<uint8_t>(screen + 0x1ce7)) return;
    const addr movie = rp(screen + 8), rootAddress = rp(screen + 0xc8);
    if (!movie || !rootAddress) return;
    MovieLock lock(movie);
    if (!lock.ok) return;
    const auto& root = *reinterpret_cast<const GValue*>(rootAddress);
    const GValue disabled = Bool(false);
    if (Call(root, "setMapDisabled", &disabled, 1)) wr<uint8_t>(screen + 0x1ce7, 0);
  });
}

struct MapProjection {
  V3 origin, vertical, horizontal;
  float width, height;

  bool Valid() const { return width > .001f && height > .001f; }

  void Normalize(const V3& p, double& u, double& v) const {
    const V3 d{p.x - origin.x, p.y - origin.y, p.z - origin.z};
    u = Dot(d, horizontal) / width;
    v = Dot(d, vertical) / height;
  }

  static double Dot(const V3& a, const V3& b) {
    return double(a.x) * b.x + double(a.y) * b.y + double(a.z) * b.z;
  }
};

MapProjection ReadMapProjection(addr mapSystem) {
  const addr transform = mapSystem ? rp(mapSystem + 0xbbc) : 0;
  if (!transform) return {};
  return {rv3(transform + 0x18), rv3(transform + 0x24), rv3(transform + 0x30),
          rf(transform + 0x3c), rf(transform + 0x40)};
}

int FindAlienMapFloor(addr mapSystem, addr transform, V3 p) {
  const int count = rd<int>(transform + 0x48);
  if (count < 2 || count > 6) return count == 1 ? 0 : -1;
  if (g_alienVentView.load()) {
    float best = 1e9f;
    V3 exit = p;
    for (const V3& vent : VentPositions()) {
      const float score = std::hypot(vent.x - p.x, vent.z - p.z) + 0.7f * std::fabs(vent.y - p.y);
      if (score < best) best = score, exit = vent;
    }
    p = exit;
  }
  const char* layers[6]{};
  for (int i = 0; i < count; ++i) layers[i] = reinterpret_cast<const char*>(rp(transform + 4 * i));

  // Native map icons have an authored map key and a world position. Scoring only
  // the available layers avoids selecting a different level at overlapping coordinates.
  int floor = -1;
  float best = 1e9f;
  for (int i = 0; i < 150; ++i) {
    const addr icon = mapSystem + 0x1898 + i * 0x24;
    const auto* key = reinterpret_cast<const char*>(rp(icon));
    if (!key) continue;
    for (int layer = 0; layer < count; ++layer) {
      if (!layers[layer] || (layers[layer] != key && std::strcmp(layers[layer], key) != 0)) continue;
      const V3 q = rv3(icon + 0x14);
      const float score = std::hypot(q.x - p.x, q.z - p.z) + 3.f * std::fabs(q.y - p.y);
      if (score < best) best = score, floor = layer;
      break;
    }
  }
  return floor;
}

void SampleAlienMapFloor(ms_t now) {
  static ms_t sampledAt = 0;
  if (now - sampledAt < 350 || GameMenuMapActive()) return;
  sampledAt = now;
  if (!npc || !MpAlienGameplay()) {
    s_floorGuessMap = 0;
    return;
  }
  const addr game = rp(VA(va::GameGlobals)), mapSystem = game ? rp(game + 0x44) : 0;
  const addr transform = mapSystem ? rp(mapSystem + 0xbbc) : 0;
  if (!transform) return;
  const int floor = FindAlienMapFloor(mapSystem, transform, rv3(npc + 0x70));
  if (floor >= 0) {
    s_floorGuess = floor;
    s_floorGuessMap = transform;
  }
}

struct MapFloorOverride { addr field; int original; };

void OnMapOpen(Invocation& inv) {
  s_alienMapFloor = -1;
  if (!npc || !MpAlienGameplay()) return;
  Safe([&] {
    const addr game = rp(VA(va::GameGlobals)), mapSystem = game ? rp(game + 0x44) : 0;
    const addr transform = mapSystem ? rp(mapSystem + 0xbbc) : 0;
    if (!transform || !npc) return;
    const addr field = transform + 0x44;
    const int original = rd<int>(field);
    int floor = FindAlienMapFloor(mapSystem, transform, rv3(npc + 0x70));
    // The hub can refresh its list of icons while switching to the map.
    if (floor < 0 && s_floorGuessMap == transform) floor = s_floorGuess.load();
    if (floor < 0 || floor >= rd<int>(transform + 0x48)) floor = original;
    s_alienMapFloor = floor;
    if (floor != original) {
      const MapFloorOverride restore{field, original};
      std::memcpy(inv.text, &restore, sizeof restore);
      wr<int>(field, floor);
    }
  });
}

void OnMapOpened(Invocation& inv) {
  MapFloorOverride restore{};
  std::memcpy(&restore, inv.text, sizeof restore);
  if (restore.field) Safe([&] { wr<int>(restore.field, restore.original); });
}

void OnMapProjectPlayer(Invocation& inv) {
  if (inv.ra != VA(0x0082760d) || !(inv.retval() & 0xff) || !npc || !MpAlienGameplay()) return;
  Safe([&] {
    const addr game = rp(VA(va::GameGlobals)), actor = npc;
    const MapProjection map = ReadMapProjection(game ? rp(game + 0x44) : 0);
    if (!map.Valid()) return;
    const V3 at = rv3(actor + 0x70);
    double u = 0, v = 0;
    map.Normalize(at, u, v);
    if (!std::isfinite(u) || !std::isfinite(v)) return;
    wf(inv.arg[0], float(u));
    wf(inv.arg[1], float(v));
    wv3(inv.ecx + 0x1cd0, at.x, at.y, at.z);
  });
}

void OnMapPlayerAngle(Invocation& inv) {
  if (!npc || !MpAlienGameplay()) return;
  Safe([&] {
    const addr game = rp(VA(va::GameGlobals)), actor = npc;
    const MapProjection map = ReadMapProjection(game ? rp(game + 0x44) : 0);
    if (!map.Valid()) return;
    const float yaw = rf(actor + 0x174);
    const V3 facing{std::sin(yaw), 0.f, std::cos(yaw)};
    const float angle = float(std::atan2(MapProjection::Dot(facing, map.horizontal),
                                        MapProjection::Dot(facing, map.vertical)));
    if (std::isfinite(angle)) std::memcpy(inv.args + 2, &angle, sizeof angle);
  });
}

void OnMapPopulateObjectives(Invocation& inv) {
  if (!MpAlienGameplay()) return;
  const MpSnap session = MpSnapshot();
  const auto survivor = std::find_if(session.members.begin(), session.members.end(), [&](const MpMember& member) {
    return member.id && member.id != session.me && member.avatar == AV_HUMAN && !member.name.empty();
  });
  std::string title = L("Найти выживших", "Find the survivors");
  if (survivor != session.members.end()) title = std::string(L("Найти ", "Find ")) + survivor->name;
#ifdef ALIENMOD_DEV_TOOLS
  else if (PupLocalSearchHintPreview()) title = L("Найти Тейлор", "Find Taylor");
#endif
  Safe([&] {
    const addr screen = inv.ecx;
    const addr movie = rp(screen + 8), rootAt = rp(screen + 0xc8);
    if (!movie || !rootAt) return;
    const GValue root = *reinterpret_cast<const GValue*>(rootAt);
    if (!IsObj(root)) return;
    MovieLock lock(movie);
    if (!lock.ok) return;
    const GValue heading = Str(title.c_str());
    const GValue description = Str(L("Надо найти и поймать выживших.", "Find and catch the survivors."));
    const bool main = Call(root, "cache_primary_text", &heading, 1);
    const bool info = Call(root, "cache_primary_info_text", &description, 1);
    const GValue exit[]{Str(""), Bool(false)};
    Call(root, "set_exit_objective", exit, std::size(exit));
    bool secondary = false;
    for (int i = 0; i < 5; ++i) {
      const GValue row[]{Str(i == 0 ? L("Выследить и поймать", "Track and catch") : ""), Number(i), Bool(false)};
      const bool cached = Call(root, "cache_secondary_objective_visual", row, std::size(row));
      if (i == 0) secondary = cached;
    }
#ifdef ALIENMOD_DEV_TOOLS
    Log("mp map: hunt objective heading=%d description=%d right=%d", int(main), int(info), int(secondary));
#else
    (void)main;
    (void)info;
    (void)secondary;
#endif
  });
}

void ApplyMapWheel(addr movie, const GValue& root, int direction) {
  const addr asRoot = AsRoot(movie);
  if (!asRoot) return;
  GValue nullValue{}, event{};
  nullValue.type = 1;  // Scaleform Value::VT_Null
  const GValue args[]{Str("mouseWheel"), Bool(true), Bool(false), Number(0), Number(0), nullValue,
                      Bool(false), Bool(false), Bool(false), Bool(false), Int(direction)};
  VSlot<CreateObjectFn>(asRoot, 0xb8)(asRoot, &event, "flash.events.MouseEvent", args, std::size(args));
  // The authored mouseWheelHandler is private. Dispatch the public event so the
  // movie's existing listener uses MOUSE_WHEEL_ZOOM_SPEED with its own limits.
  const bool created = IsObj(event);
  const bool zoomed = created && Call(root, "dispatchEvent", &event, 1);
  Rel(event);
#ifdef ALIENMOD_DEV_TOOLS
  Log("mp map: stock scroll %s event=%d dispatched=%d", direction > 0 ? "in" : "out", int(created), int(zoomed));
#else
  (void)zoomed;
#endif
}

void ResetMapCursor() {
  if (!s_mapCursorUnlocked) return;
  s_mapCursorUnlocked = false;
  if (!g_uiMenuShown) MenuCursor(false);
}

void OnMapFrame(Invocation& inv) {
  const bool alien = MpAlienGameplay();
  const bool active = MpSessionInProgress() && !alien;
  const bool wanted = active || alien;
  static bool markersDrawn = false;
  static addr alienMapRoot = 0;
  static bool alienMarkerVisible = false;
  static int wheelRemainder = 0;
  Safe([&] {
    const addr screen = inv.ecx;
    if (!screen || !rd<uint8_t>(screen + 0x28) || !rd<uint8_t>(screen + 0x1cc0)) {
      if (s_mapScreen == screen) {
        s_mapScreen = 0, s_mapSeenAt = 0, s_mapBackRequested = false;
        ResetMapCursor();
      }
      return;
    }
    const addr rootAddress = rp(screen + 0xc8), movie = rp(screen + 8);
    const GValue root = rootAddress ? *reinterpret_cast<const GValue*>(rootAddress) : GValue{};
    if (!movie || !IsObj(root)) return;
    const ms_t now = NowMs();
    const bool newScreen = s_mapScreen != screen;
    if (newScreen || !alien) {
      s_mapWheel = 0;
      s_mapWheelLast[0] = s_mapWheelLast[1] = 0;
      wheelRemainder = 0;
    }
    const bool opening = newScreen || now - s_mapSeenAt.load() > 250;
    s_mapScreen = screen;
    s_mapSeenAt = now;
    if (alien && !s_mapCursorUnlocked) {
      MenuCursor(true);
      s_mapCursorUnlocked = true;
    } else if (!alien) ResetMapCursor();
    static ms_t lastDraw = 0;
    const bool backRequested = s_mapBackRequested.load();
    if (!backRequested && (!wanted ? !markersDrawn : !opening && !s_mapWheel.load() && now - lastDraw < 80)) return;
    V3 peers[kMpMaxClients]{};
    bool present[kMpMaxClients]{};
    float yaws[kMpMaxClients]{};
    int floors[kMpMaxClients]{};
    if (active) PupMapPositions(peers, present, yaws, floors, kMpMaxClients);
    MovieLock lock(movie);
    if (!lock.ok) return;
    if (s_mapBackRequested.exchange(false)) {
      const bool closed = Call(root, "Request_exit_hub");
      Log("mp map: Escape dispatched=%d", int(closed));
      return;
    }
    if (!wanted && !markersDrawn) return;
    markersDrawn = wanted;
    lastDraw = now;
    if (alien) {
      wheelRemainder += std::clamp(s_mapWheel.exchange(0), -6 * WHEEL_DELTA, 6 * WHEEL_DELTA);
      const int steps = wheelRemainder / WHEEL_DELTA;
      wheelRemainder %= WHEEL_DELTA;
      for (int step = 0; step < std::abs(steps); ++step) ApplyMapWheel(movie, root, steps > 0 ? 1 : -1);
    }
    if (alien) PupRevealAlienSearchHint();
    GValue pan{}, asset{}, anchor{};
    if (Get(root, "mapParentyo", pan) && IsObj(pan)) {
      double ax = 0, ay = 0, mx = 0, my = 0;
      const bool hasAsset = InvokeResult(pan, "getChildAt", asset, Int(0)) && IsObj(asset);
      if (alien) {
        if (newScreen || alienMapRoot != root.v[0]) {
          Call(root, "hide_player");
          alienMarkerVisible = false;
        }
        alienMapRoot = root.v[0];
      } else {
        if (alienMapRoot == root.v[0]) Call(root, "show_player");
        alienMapRoot = 0;
      }
      const bool ready = hasAsset &&
          Get(asset, "startmarker_mc", anchor) && GetNumber(anchor, "x", ax) && GetNumber(anchor, "y", ay) &&
          GetNumber(asset, "x", mx) && GetNumber(asset, "y", my);
      // The native map's SetItemPos uses the map origin, two planar basis
      // vectors and the authored extents, then scales to the 960×540 movie.
      const addr game = rp(VA(va::GameGlobals));
      const addr mapSystem = game ? rp(game + 0x44) : 0;
      const MapProjection map = ReadMapProjection(mapSystem);
      const int selected = mapSystem ? rd<int>(mapSystem + 0x2db0) : -1;
      const addr local = ReadCurrentPlayer();
      const auto project = [&](const V3& pos, double& x, double& y) {
        if (!ready || !map.Valid()) return false;
        double u = 0, v = 0;
        map.Normalize(pos, u, v);
        if (!std::isfinite(u) || !std::isfinite(v)) return false;
        x = ax + mx + (1.0 - u) * 960.0;
        y = ay + my + (1.0 - v) * 540.0;
        // The 960×540 coordinates are offsets from the authored start marker.
        // Both negative and greater-than-one values can land on the floor art.
        return true;
      };
      const auto rotationFor = [&](float yaw) {
        constexpr double pi = 3.14159265358979323846;
        const V3 f{std::sin(yaw), 0.f, std::cos(yaw)};
        const double dx = -MapProjection::Dot(f, map.horizontal) / map.width * 960.0;
        const double dy = -MapProjection::Dot(f, map.vertical) / map.height * 540.0;
        return std::atan2(dy, dx) * (180.0 / pi) + 90.0;
      };
      for (size_t i = 0; i < kMpMaxClients; ++i) {
        double x = 0, y = 0;
        const bool sameFloor = floors[i] >= 0 ? floors[i] == selected :
            local && std::fabs(peers[i].y - rf(local + 0x74)) < 2.5f;
        const bool show = active && present[i] && sameFloor && project(peers[i], x, y);
        const double rotation = show ? rotationFor(yaws[i]) : 0.0;
        UpdateMapMarker(movie, pan, i, show, x, y, rotation);
      }
      double x = 0, y = 0;
      const addr actor = alien ? npc : 0;
      const int alienFloor = s_alienMapFloor.load();
      // Some layouts extend past the normalized rectangle. The native player
      // projection accepts those coordinates and pans to them on opening.
      const V3 alienPosition = actor ? rv3(actor + 0x70) : V3{};
      const bool showAlien = actor && (alienFloor < 0 || selected == alienFloor) && project(alienPosition, x, y);
      if (alien && showAlien != alienMarkerVisible) {
        if (Call(root, showAlien ? "show_player" : "hide_player")) {
          alienMarkerVisible = showAlien;
          if (showAlien) {
            Set(root, "disable_objective_markers", Bool(true));
#ifdef ALIENMOD_DEV_TOOLS
            Log("mp map: native marker floor=%d world=%.2f %.2f %.2f", selected,
                double(alienPosition.x), double(alienPosition.y), double(alienPosition.z));
#endif
          }
        }
      }
#ifdef ALIENMOD_DEV_TOOLS
      if (newScreen) UpdateMapMarker(movie, pan, kMpMaxClients, false, 0, 0, 0);
#endif
      const MpSearchHint hint = alien ? PupAlienSearchHint() : MpSearchHint{};
      const bool sameFloor = mapSystem && (hint.floor < 0 || hint.floor == selected);
      const bool showArea = hint.phase == MpSearchPhase::Revealed && sameFloor && project(hint.center, x, y);
      UpdateSearchArea(movie, pan, showArea, x, y, showArea ? 1920.0 * hint.radius / map.width : 0.0,
          showArea ? 1080.0 * hint.radius / map.height : 0.0);
    }
    Rel(anchor);
    Rel(asset);
    Rel(pan);
  });
}

void MultiplayerPauseTick(bool active) {
  // The pause movie can be destroyed on close. Keep only the identity and the
  // original visibility to restore if multiplayer ends in the same movie.
  static addr hiddenMovie = 0, hiddenRoot = 0;
  static bool wasVisible = false;
  if (!active && !hiddenMovie) {
    s_pauseBackRequested = false;
    return;
  }
  const addr screen = Overlay("pause_menu");
  const addr movie = screen ? rp(screen + 8) : 0;
  const GValue root = ScreenRoot(screen);
  if (movie != hiddenMovie || root.v[0] != hiddenRoot) hiddenMovie = hiddenRoot = 0;
  if (!movie || !IsObj(root) || !rd<uint8_t>(screen + 0x28)) return;
  MovieLock lk(movie);
  if (!lk.ok) return;
  GValue menu{};
  if (!Get(root, "menu", menu) || !IsObj(menu)) {
    Rel(menu);
    return;
  }
  if (active != bool(hiddenMovie)) {
    GValue item{}, visible{}, selected{};
    const GValue id = Int(kPauseLoadGameItemId);
    if (VSlot<InvokeFn>(menu.iface, 0x18)(
            menu.iface, menu.v[0], &item, "getItemFromId", &id, 1, IsDObj(menu)) &&
        Get(item, "visible", visible) && (visible.type & VTC_TypeMask) == VT_Boolean) {
      if (active) wasVisible = visible.v[0] != 0;
      if (Set(item, "visible", Bool(!active && wasVisible))) {
        if (active && Get(menu, "selectedItem", selected) && selected.v[0] == item.v[0])
          Set(menu, "selectedIndex", Int(0));
        Call(menu, "invalidateRenderers");
        Call(menu, "refresh");
        hiddenMovie = active ? movie : 0;
        hiddenRoot = active ? root.v[0] : 0;
        if (active) Log("mp pause: Load Game hidden");
      }
    }
    Rel(selected);
    Rel(visible);
    Rel(item);
  }
  bool resume = false;
  if (s_pauseBackRequested.exchange(false) && active) {
    GValue topLevel{};
    if (Get(menu, "isTopLevel", topLevel) && (topLevel.type & VTC_TypeMask) == VT_Boolean) {
      resume = topLevel.v[0] != 0;
      if (!resume) {
        const GValue animate = Bool(false);
        Call(menu, "back", &animate, 1);
      }
    }
    Rel(topLevel);
  }
  Rel(menu);
  if (resume) {
    // Native resume_game callback dispatches to this method on the pause scene.
    constexpr addr resumeGame = 0x00805fe0;
    uint32_t signature = 0;
    // Skip the relocated address in the first instruction.
    if (ResolveSteam() && SafeRead(VA(resumeGame) + 5, signature) && signature == 0x4A6CB883u) {
      using ResumeGameFn = void(__thiscall*)(addr);
      Fn<ResumeGameFn>(resumeGame)(screen);
      Log("mp pause: Escape requested native resume");
    }
  }
}

void SetPanelAlpha(const GValue& root, const char* panel, double alpha) {
  GValue clip{};
  if (Get(root, panel, clip)) Set(clip, "alpha", Number(alpha));
  Rel(clip);
}

void Forget(MenuKind& k) {  // Movie ушёл: ссылки не отпускаем (их куча ушла вместе с ним)
  AlienMod::CancelLobbyIdInput();
  k.menu = GValue{};
  k.hostBackFn = GValue{};
  for (GValue& v : k.items) v = GValue{};
  for (GValue& v : k.fns) v = GValue{};
  for (auto& s : k.label) s.clear();
  for (auto& s : k.desc) s.clear();
  k.injected = k.failed = false;
  k.startEnabled = true;
  k.clientPageOpened = false;
  k.roleFadeAt = 0;
  if (s_pickScreen == k.screen) s_pick = PICK_NONE, s_pickScreen = 0;
  s_menuAttached = false;
}
// отпустить все свои объекты AS3 этого экрана (тот же поток, что держит Movie)
void ReleaseAll(MenuKind& k) {
  if (k.roleFadeAt) {
    const GValue root = ScreenRoot(k.screen);
    SetPanelAlpha(root, "characterSelectionParent", 1.0);
    SetPanelAlpha(root, "menuParent", 1.0);
  }
  GValue page{};
  if (Get(k.items[I_ROOT], "ownerPage", page) && Call(page, "removeItem", &k.items[I_ROOT], 1)) {
    Call(k.menu, "rebuildItemMap");
    Call(k.menu, "rebuildPageMap");
    if (s_menuUnloading || !MpGameMenuOn()) {
      ReturnFromModPage(k.menu);
      Call(k.menu, "refresh");
    }
  }
  Rel(page);
  Rel(k.menu);
  Rel(k.hostBackFn);
  for (GValue& v : k.items) Rel(v);
  for (GValue& v : k.fns) Rel(v);
  Forget(k);
}

// ---------------- роли и персонажи ----------------
// персонажи выживания (Character1..9): портреты — как у игры (DATA\UI\DLC и UI.PAK), иконки — её же
struct CharCard { const char* image; const char* icon; };
const CharCard kChar[kMpCharCount] = { { "amanda.dds", "IconCharacter8" }, { "char_axel.dds", "IconCharacter8" },
                                       { "dallas.dds", "IconCharacter3" }, { "ellen.dds", "IconCharacter4" },
                                       { "char_hughes.dds", "IconCharacter6" }, { "char_lingard.dds", "IconCharacter6" },
                                       { "parker.dds", "IconCharacter7" }, { "char_ransome.dds", "IconCharacter8" },
                                       { "char_ricardo.dds", "IconCharacter8" } };
// кем человек начинает в этом режиме: в выживании — своим персонажем, в DLC «Ностромо» — их героиней, иначе Аманда
std::string HumanName(const MpSnap& m) {
  if (m.lobbyMode == MPM_SURVIVOR) return MpCharName(m.myChar);
  if (m.lobbyMode == MPM_RIPLEY) return L("Эллен Рипли", "Ellen Ripley");
  if (m.lobbyMode == MPM_TWOTEAMS) return L("экипаж «Ностромо»", "the Nostromo crew");
  return L("Аманда Рипли", "Amanda Ripley");
}
const char* CampaignSkinLabel(int skin) {
  return skin == MP_SKIN_TAYLOR ? L("Тейлор", "Taylor") : L("Сэмьюелс", "Samuels");
}
std::string RoleName(const MpSnap& m, int avatar, int chr, int skin) {
  if (avatar == AV_SPECTATOR) return MpAvatarName(avatar);
  if (avatar == AV_ALIEN) return L("Чужой", "the Alien");
  if (avatar == AV_ANDROID) return L("рабочий Джо (андроид)", "Working Joe (android)");
  if (avatar == AV_FACEHUGGER) return L("лицехват", "facehugger");
  if (m.lobbyMode == MPM_SURVIVOR) return MpCharName(chr);
  if (MpCampaignMode(m.lobbyMode) && MpNamedCampaignSkin(skin)) return CampaignSkinLabel(skin);
  return HumanName(m);
}
const char* RoleDesc(int avatar) {
  switch (avatar) {
    case AV_SPECTATOR:
      return L("Свободная камера без управления персонажем.", "Free camera without controlling a character.");
    case AV_ALIEN:
      return L("ОХОТНИК. Ходит и по вентиляции, слышит шум, убивает одним ударом — ЛКМ. Касанием не убивает: только по кнопке. "
               "Камера за спиной или из головы (V).",
               "THE HUNTER. Moves through the vents too, hears noise, kills with one strike — LMB. Never kills by touch: only "
               "on the button. Camera behind or from the head (V).");
    case AV_FACEHUGGER:
      return L("ПАРАЗИТ. Маленький и быстрый. ЛКМ — прыжок на лицо жертвы. Есть не на каждом уровне — если его нет, роль "
               "подождёт, пока он появится.",
               "THE PARASITE. Small and fast. LMB — leap onto the victim's face. Not on every level — if there is none, the role "
               "waits until one appears.");
    case AV_ANDROID:
      return L("СИНТЕТИК SEEGSON. Медленный, но сильный: хватает и душит. Огнемёт его почти не берёт. Есть на большинстве "
               "уровней станции.",
               "SEEGSON SYNTHETIC. Slow but strong: grabs and strangles. Fire barely hurts it. Found on most levels of the "
               "station.");
    default:
      return L("ЧЕЛОВЕК. Прячься, чини, беги — как в обычной игре. Другие видят тебя персонажем уровня (в DLC — тем же "
               "героем в третьем лице).",
               "HUMAN. Hide, repair, run — as in the normal game. Others see you as a character of the level (in the DLC — the "
               "same hero in third person).");
  }
}

// ---------------- что показать ----------------
struct Want {
  std::string label[I_COUNT], desc[I_COUNT];
  bool shown[I_COUNT];
  int step[I_COUNT];
  std::vector<std::string> stepLabels[I_COUNT];  // подписи значений переключателей (только при вставке)
  uint64_t serverIds[kFriends]{}, friendIds[kFriends]{};
  uint64_t inviteIds[kFriends]{};
  bool canStart = false;
  bool clientLobby = false;
};
const char* DifficultyLabel(int difficulty) {
  const char* const labels[] = { L("Низкая", "Novice"), L("Лёгкая", "Easy"), L("Средняя", "Medium"),
                                 L("Высокая", "Hard"), L("Невозможная", "Nightmare") };
  return labels[std::clamp(difficulty, 0, kMpDiffCount - 1)];
}
bool HasMission(uint32_t mask, int n) { return n >= 1 && n <= kMpMissionCount && ((mask >> n) & 1); }
Want Compute(const MenuKind&, bool withLabels) {
  const MpSnap m = MpSnapshot();
  Want w{};
  for (int i = 0; i < I_COUNT; ++i) w.step[i] = -1;
  auto row = [&](int id, std::string label, std::string desc = {}) {
    w.shown[id] = true;
    w.label[id] = std::move(label);
    w.desc[id] = std::move(desc);
  };
  auto playerName = [](uint64_t id, const std::string& name) { return name.empty() ? std::to_string(id) : name; };
  auto roleLabel = [&](uint64_t id, const std::string& name, int avatar, int character, int skin) {
    return playerName(id, name) + "(" + RoleName(m, avatar, character, skin) + ")";
  };
  const bool host = m.role == MP_HOST && m.lobbyOpen;
  const bool client = m.role == MP_CLIENT && m.state != MPS_IDLE;
  const bool connected = client && m.state == MPS_CONNECTED;
  const std::string mode = L("Режим: Кампания", "Mode: Campaign");
  const int mission = m.lobbyMode == MPM_MISSION ? m.lobbyMission : 1;
  w.clientLobby = connected && !m.started;
  row(I_ROOT, "Alien: Isolation Multiplayer");
  row(I_SERVERS, L("Список серверов", "Server list"), L("Открытые лобби друзей Steam.", "Open lobbies hosted by Steam friends."));
  w.shown[I_SERVERS] = !connected;
  row(I_HOST, L("Создать лобби", "Create a lobby"));
  row(I_JOIN, connected ? L("Лобби", "Lobby") : L("Присоединиться", "Join"),
      connected ? std::string(L("Хост: ", "Host: ")) + playerName(m.peer, m.peerName)
                : L("Подключиться к хосту через Steam.", "Connect to a host through Steam."));
  w.shown[I_HOST] = !client;

  int listed = 0;
  if (!host && !client) {
    row(I_LOBBY_ID, L("Введите ID лобби: ID_LOBBY", "Enter lobby ID: ID_LOBBY"),
        L("Введите SteamID64 хоста или его числовой код друга.", "Enter the host's SteamID64 or numeric friend code."));
    for (const MpFriend& p : m.friends) {
      if (!p.lobbyOpen) continue;
      w.serverIds[listed] = p.id;
      row(I_SERVER0 + listed, playerName(p.id, p.name), L("Подключиться к лобби.", "Join this lobby."));
      if (++listed == kFriends) break;
    }
    for (size_t i = 0; i < std::min(m.friends.size(), size_t(kFriends)); ++i) {
      const MpFriend& p = m.friends[i];
      w.friendIds[i] = p.id;
      row(I_FRIEND0 + int(i), playerName(p.id, p.name));
    }
    if (m.peer) row(I_LAST, std::string(L("Последний хост: ", "Last host: ")) + playerName(m.peer, m.peerName));
    row(I_CLIP, L("Steam ID из буфера обмена", "Steam ID from the clipboard"),
        L("Подойдут SteamID64, ссылка на профиль или код друга.", "Use a SteamID64, profile link, or friend code."));
  }
  if (!listed) row(I_NO_SERVERS, host || client ? L("Сначала выйди из текущего лобби", "Leave the current lobby first")
                                                : L("Открытых лобби нет", "No open lobbies"));

  if (client) {
    if (connected) {
      std::string names;
      std::string roles;
      for (const MpMember& p : m.members) {
        const bool self = p.id == m.me;
        std::string name = roleLabel(p.id, p.name, self ? m.avatar : p.avatar, self ? m.myChar : p.chr, self ? m.skin : p.skin);
        if (p.id == m.peer) name += L(" (хост)", " (host)");
        if (!names.empty()) names += ", ";
        names += name;
        if (!roles.empty()) roles += "\n";
        roles += name;
      }
      row(I_CLIENT_PLAYERS, std::string(L("Игроки: ", "Players: ")) + names, roles);
      row(I_CLIENT_MODE, mode);
      row(I_CLIENT_MISSION, std::string(L("Кампания: Миссия ", "Campaign: Mission ")) + std::to_string(mission));
      row(I_CLIENT_DIFF, std::string(L("Сложность: ", "Difficulty: ")) + DifficultyLabel(m.lobbyDiff));
      if (!m.started) row(I_CLIENT_ROLE, std::string(L("Роль: ", "Role: ")) + RoleName(m, m.avatar, m.myChar, m.skin));
      row(I_CLIENT_START, m.started ? L("Хост начал игру", "The host started the game")
                                    : L("Ожидание запуска хостом", "Waiting for the host to start"), m.status);
    } else {
      row(I_STATUS, std::string(L("Хост: ", "Host: ")) + playerName(m.peer, m.peerName), m.status);
    }
    row(I_LEAVE, m.state == MPS_CONNECTING ? L("Отменить подключение", "Cancel connecting") : L("Выйти из лобби", "Leave the lobby"));
  }

  const std::string self = roleLabel(m.me, m.name.empty() ? L("Ты", "You") : m.name, m.avatar, m.myChar, m.skin);
  std::string names = std::string(L("Игроки: ", "Players: ")) + self;
  row(I_PV0, self + L(" (хост)", " (host)"));
  for (size_t i = 0; host && i < std::min(m.members.size(), size_t(kPlayers)); ++i) {
    const MpMember& p = m.members[i];
    const std::string name = roleLabel(p.id, p.name, p.avatar, p.chr, p.skin);
    names += ", " + name;
    row(I_PL0 + int(i), name);
    row(I_KICK0 + int(i), L("Выгнать", "Kick"));
    row(I_BAN0 + int(i), L("Забанить", "Ban"));
  }
  row(I_PLAYERS, names, names);
  if (host) {
    row(I_INVITE, L("Пригласить", "Invite"),
        L("Открыть окно приглашений Steam.", "Open the Steam invite dialog."));
    int count = 0;
    if (m.members.size() < kMpMaxClients) {
      for (const MpFriend& p : m.friends) {
        const auto hasId = [&](const auto& entry) { return entry.id == p.id; };
        if (std::any_of(m.members.begin(), m.members.end(), hasId) || std::any_of(m.bans.begin(), m.bans.end(), hasId)) continue;
        w.inviteIds[count] = p.id;
        row(I_INVITE0 + count, playerName(p.id, p.name), m.status);
        if (++count == kFriends) break;
      }
    }
    if (!count) row(I_INVITE_STATUS, m.members.size() >= kMpMaxClients ? L("Лобби заполнено", "Lobby is full")
                                                                       : L("Нет друзей для приглашения", "No friends available"));
  }
  row(I_MODE, mode);

  const bool haveMission = mission == 1 || HasMission(m.myMissions, mission);
  w.canStart = host && haveMission;
  row(I_MISSION, L("Кампания", "Campaign"),
      mission == 1 ? L("Начать кампанию с первой миссии.", "Start the campaign from mission one.")
                   : L("Игроки без сохранения получат начало миссии от хоста.", "Players missing this mission receive its starting save from the host."));
  w.step[I_MISSION] = mission - 1;
  row(I_DIFF, L("Сложность", "Difficulty"));
  w.step[I_DIFF] = m.lobbyDiff;
  row(I_ROLE, std::string(L("Роль: ", "Role: ")) + RoleName(m, m.avatar, m.myChar, m.skin));
  if (!haveMission) {
    row(I_START, L("Нет сохранения миссии", "Mission save missing"),
        L("Сначала начни эту миссию в одиночной кампании.", "Start this mission in the single-player campaign first."));
  } else {
    row(I_START, L("Начать игру", "Start game"),
        L("Запустить выбранную миссию для всех в лобби.", "Start the selected mission for everyone in the lobby."));
  }
  if (host) row(I_CLOSE, L("Закрыть лобби", "Close the lobby"));

  if (withLabels) {
    for (int i = 1; i <= kMpMissionCount; ++i) w.stepLabels[I_MISSION].push_back(std::string(L("Миссия ", "Mission ")) + std::to_string(i));
    for (int diff = 0; diff < kMpDiffCount; ++diff) w.stepLabels[I_DIFF].push_back(DifficultyLabel(diff));
  }
  return w;
}
// применить (только то, что поменялось); внутри AS3 или под MovieLock
void Apply(MenuKind& k, const Want& w) {
  std::copy_n(w.serverIds, kFriends, k.serverIds);
  std::copy_n(w.friendIds, kFriends, k.friendIds);
  std::copy_n(w.inviteIds, kFriends, k.inviteIds);
  bool dirty = false;
  for (int i = 0; i < I_COUNT; i++) {
    GValue& it = k.items[i];
    if (!IsObj(it)) continue;
    if (k.label[i] != w.label[i]) {
      const auto label = Str(w.label[i].c_str());
      Set(it, "name", label);
      if (SpecOf(i).kind == K_EXP) {
        GValue page{};
        if (Get(it, "page", page)) Set(page, "title", label);
        Rel(page);
      }
      k.label[i] = w.label[i], dirty = true;
    }
    if (k.shown[i] != w.shown[i]) Set(it, "visible", Bool(w.shown[i])), k.shown[i] = w.shown[i], dirty = true;
    if (k.desc[i] != w.desc[i]) Set(it, "description", Str(w.desc[i].c_str())), k.desc[i] = w.desc[i], dirty = true;
    if (SpecOf(i).kind == K_STEP && w.step[i] >= 0 && k.step[i] != w.step[i]) {
      Set(it, "selectedIndex", Int(w.step[i]));  // сеттер сам глушит событие смены
      k.step[i] = w.step[i], dirty = true;
    }
  }
  if (k.startEnabled != w.canStart) {
    Set(k.items[I_START], "enabled", Bool(w.canStart));
    k.startEnabled = w.canStart;
    dirty = true;
  }
  if (dirty) Call(k.menu, "invalidateRenderers"), Call(k.menu, "refresh");
}
bool ShowLobbyPage(MenuKind& k, int item) {
  GValue page{}, id{}, value{}, selection{};
  bool opened = false;
  if (Get(k.items[item], "page", page) && Get(page, "id", id) && Get(id, "value", value)) {
    Get(page, "currentSelectedIndex", selection);
    const GValue args[] = { Int(AsInt(value)), Int(AsInt(selection)) };
    opened = Call(k.menu, "setCurrentPage", args, 2);
  }
  Rel(selection);
  Rel(value);
  Rel(id);
  Rel(page);
  return opened;
}
MenuKind* KindOf(addr movie) {
  for (MenuKind& m : s_menus)
    if (m.injected && m.movie == movie) return &m;
  return nullptr;
}

// ---------------- экран выбора роли (экран выбора персонажа DLC) ----------------
void SetFrontendState(addr screen, int state) { Fn<SetStateFn>(gva::ScreenSetState)(screen, state, true); }
void AddCard(addr as, GValue& arr, const char* id, const std::string& name, const char* desc, const char* icon, const char* image) {
  GValue cd{};
  VSlot<CreateObjectFn>(as, 0xb8)(as, &cd, "dlc.utils.CharacterData", nullptr, 0);
  if (!IsObj(cd)) return;
  Set(cd, "id", Str(id));
  Set(cd, "name", Str(name.c_str()));
  Set(cd, "description", Str(desc));
  Set(cd, "icon", Str(icon));
  Set(cd, "image", Str(image));
  Call(arr, "push", &cd, 1);
  Rel(cd);
}
bool OpenPicker(MenuKind& k, Picker what) {  // внутри AS3 (нажатие) или под MovieLock
  const addr as = AsRoot(k.movie);
  const GValue root = ScreenRoot(k.screen);
  if (!as || !IsObj(root)) return false;
  GValue arr{};
  VSlot<CreateArrayFn>(as, 0xbc)(as, &arr);
  if (!IsObj(arr)) return false;
  const MpSnap m = MpSnapshot();
  auto addCampaignSkins = [&] {
    if (!MpCampaignMode(m.lobbyMode)) return;
    const char* description = L("Этот облик виден в первом лице и другим игрокам на картах, где он установлен.",
                                "This appearance is visible in first person and to other players on maps where it is installed.");
    AddCard(as, arr, "MP_TAYLOR", CampaignSkinLabel(MP_SKIN_TAYLOR), description, "", "mp_concept_taylor_v2.dds");
    AddCard(as, arr, "MP_SAMUELS", CampaignSkinLabel(MP_SKIN_SAMUELS), description, "", "mp_concept_samuels_v2.dds");
  };
  if (what == PICK_HOST) {
    const char* unavailable = L("Эта роль пока недоступна в кампании.", "This role is not yet playable in the campaign.");
    AddCard(as, arr, "MP_H0", L("Аманда Рипли", "Amanda Ripley"), RoleDesc(AV_HUMAN), kChar[0].icon, kChar[0].image);
    addCampaignSkins();
    AddCard(as, arr, "MP_JOE", L("Рабочий Джо (недоступен)", "Working Joe (unavailable)"), unavailable, "", "mp_concept_working_joe.dds");
    AddCard(as, arr, "MP_H1", L("Чужой", "The Alien"), RoleDesc(AV_ALIEN), "", "mp_concept_alien_v2.dds");
    AddCard(as, arr, "MP_H4", MpAvatarName(AV_SPECTATOR), RoleDesc(AV_SPECTATOR), "", "");
  } else if (what == PICK_CLIENT) {
    const std::string human = std::string(L("Человек — ", "Human — ")) + HumanName(m);
    const int hc = m.lobbyMode == MPM_SURVIVOR ? m.myChar : m.lobbyMode == MPM_RIPLEY ? 4 : 1;
    AddCard(as, arr, "MP_R0", human, RoleDesc(AV_HUMAN), kChar[hc - 1].icon, kChar[hc - 1].image);
    addCampaignSkins();
    // только те, кто есть на уровнях выбранного режима (миссии, карты) — по моделям уровня (mp.cpp, ModeRoles)
    if ((m.lobbyRoles >> AV_ALIEN) & 1) AddCard(as, arr, "MP_R1", L("Чужой", "The Alien"), RoleDesc(AV_ALIEN), "", "mp_concept_alien_v2.dds");
    if ((m.lobbyRoles >> AV_FACEHUGGER) & 1)
      AddCard(as, arr, "MP_R3", L("Лицехват", "Facehugger"), RoleDesc(AV_FACEHUGGER), "", "mp_hugger.dds");
    if ((m.lobbyRoles >> AV_ANDROID) & 1)
      AddCard(as, arr, "MP_R2", L("Рабочий Джо", "Working Joe"), RoleDesc(AV_ANDROID), "", "mp_concept_working_joe.dds");
    AddCard(as, arr, "MP_R4", MpAvatarName(AV_SPECTATOR), RoleDesc(AV_SPECTATOR), "", "");
  } else {
    char id[16];
    for (int c = 1; c <= kMpCharCount; c++) {
      std::snprintf(id, sizeof id, "MP_C%d", c);
      AddCard(as, arr, id, MpCharName(c), L("Персонаж выживания — так тебя увидят другие игроки.", "A Survivor character — this is how the others see you."),
              kChar[c - 1].icon, kChar[c - 1].image);
    }
  }
  s_pick = what, s_pickScreen = k.screen;
  const bool ok = Call(root, "setCharacterSelection", &arr, 1);
  Rel(arr);
  Log("game menu: role picker %d opened (%s)", what, ok ? "ok" : "setCharacterSelection failed");
  if (!ok) s_pick = PICK_NONE;
  return ok;
}
// выбор на экране (request_gameplay_start -> FUN_00823d50(экран, id)): наши карточки «MP_…» — себе, игре — нет
void PickMade(addr screen, const char* id);
void OnGameplayStart(Invocation& inv) {  // поток интерфейса, внутри AS3
  char id[16] = {};
  if (!Safe([&] { const char* p = reinterpret_cast<const char*>(inv.arg[0]); for (int i = 0; i < 15 && p[i]; i++) id[i] = p[i]; })) return;
  if (strncmp(id, "MP_", 3) != 0) return;
  inv.skip = true, inv.skipPop = 4;
  const addr screen = inv.ecx;
  if (!Safe([&] { PickMade(screen, id); })) Log("game menu: access violation after a role pick");
}
void PickMade(addr screen, const char* id) {
  const int picker = s_pick;
  if (!picker || s_pickScreen != screen) return;
  Busy busy;
  if (!busy.ok) return;
  MenuKind* k = nullptr;
  for (MenuKind& mk : s_menus)
    if (mk.injected && mk.screen == screen) k = &mk;
  const MpSnap m = MpSnapshot();
  if (m.started || (k && k->roleFadeAt)) return;
  const bool campaignPicker = (picker == PICK_HOST || picker == PICK_CLIENT) && MpCampaignMode(m.lobbyMode);
  const int skin = !strcmp(id, "MP_TAYLOR") ? MP_SKIN_TAYLOR
                 : !strcmp(id, "MP_SAMUELS") ? MP_SKIN_SAMUELS : MP_SKIN_AMANDA;
  bool again = false;
  if (campaignPicker && (MpNamedCampaignSkin(skin) || !strcmp(id, picker == PICK_HOST ? "MP_H0" : "MP_R0"))) {
    MpCmd(MPA_CAMPAIGN_HUMAN, skin, 0);
    Log("game menu: campaign human picked — %d", skin);
  } else if (picker == PICK_HOST) {
    if (!k || k->roleFadeAt || (strcmp(id, "MP_H0") && strcmp(id, "MP_H1") && strcmp(id, "MP_H4"))) return;
    MpCmd(MPA_AVATAR, id[4] - '0', 0);
    Log("game menu: host role picked, returning to lobby");
  } else if (picker == PICK_CLIENT && id[3] == 'R' && id[4] >= '0' && id[4] < '0' + AV_COUNT && !id[5]) {
    const int av = id[4] - '0';
    MpCmd(MPA_AVATAR, av, 0);
    Log("game menu: role picked — %d", av);
    again = av == AV_HUMAN && m.lobbyMode == MPM_SURVIVOR;  // человек в выживании — дальше выбрать персонажа
  } else if (picker == PICK_SURVIVOR && id[3] == 'C') {
    MpCmd(MPA_AVATAR, AV_HUMAN, 0);
    MpCmd(MPA_MYCHAR, atoi(id + 4), 0);
    Log("game menu: survivor character picked — %s", id + 4);
  } else return;
  if (again && k && OpenPicker(*k, PICK_SURVIVOR)) return;
  if (k) {
    k->roleFadeIn = false;
    k->roleFadeAt = NowMs();
    return;
  }
  s_pick = PICK_NONE;
  Safe([&] { SetFrontendState(screen, FE_MENU); });
}
// «назад» с нашего экрана: игра просит выбор карты (DLC_MAP) — уводим в меню
void OnSetState(Invocation& inv) {
  if (!s_pick.load() || inv.ecx != s_pickScreen.load() || int(inv.arg[0]) != FE_DLC_MAP) return;
  if (s_pick != PICK_NONE) {
    for (MenuKind& k : s_menus)
      if (k.screen == inv.ecx && k.roleFadeAt) {
        const GValue root = ScreenRoot(k.screen);
        SetPanelAlpha(root, "characterSelectionParent", 1.0);
        SetPanelAlpha(root, "menuParent", 1.0);
        k.roleFadeAt = 0;
        break;
      }
  }
  inv.args[0] = FE_MENU;
  s_pick = PICK_NONE;
  Log("game menu: role picker closed (back)");
}

void RoleFadeTick(MenuKind& k, const GValue& root, ms_t now) {
  if (!k.roleFadeAt) return;
  constexpr double durationMs = 165.0;
  const double t = std::clamp(double(now - k.roleFadeAt) / durationMs, 0.0, 1.0);
  const double eased = t * t * (3.0 - 2.0 * t);
  if (k.roleFadeIn) {
    SetPanelAlpha(root, "menuParent", eased);
    if (t >= 1.0) {
      k.roleFadeAt = 0;
      s_pick = PICK_NONE;
      Log("game menu: role transition finished");
    }
    return;
  }
  SetPanelAlpha(root, "characterSelectionParent", 1.0 - eased);
  if (t >= 1.0) {
    SetPanelAlpha(root, "menuParent", 0.0);
    SetFrontendState(k.screen, FE_MENU);
    SetPanelAlpha(root, "characterSelectionParent", 1.0);
    const Want w = Compute(k, false);
    Apply(k, w);
    if (s_pick == PICK_HOST) ShowLobbyPage(k, I_HOST);
    else if (w.shown[I_CLIENT_ROLE]) ShowLobbyPage(k, I_JOIN);
    k.roleFadeIn = true;
    k.roleFadeAt = now;
  }
}

// ---------------- нажатия ----------------
uint64_t ClipboardId() {
  uint64_t id = 0;
  if (!OpenClipboard(nullptr)) return 0;
  if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
    if (const wchar_t* w = static_cast<const wchar_t*>(GlobalLock(h))) {
      char a[256];
      int n = 0;
      for (; n < 255 && w[n]; n++) a[n] = w[n] < 128 ? char(w[n]) : '?';
      a[n] = 0;
      id = MpParseId(a);
      GlobalUnlock(h);
    }
  }
  CloseClipboard();
  return id;
}
void Pressed(MenuKind* k, int id) {  // внутри AS3 — Movie уже наш
  if (!k || !k->shown[id]) return;
  const MpSnap m = MpSnapshot();
  if (id == I_HOST) {
    if (m.lobbyOpen || m.state != MPS_IDLE) return;
    MpCmd(MPA_MODE, MPM_CAMPAIGN, 0);
    MpCmd(MPA_AVATAR, AV_HUMAN, 0);
    MpCmd(MPA_LOBBY_OPEN, 0, 0);
  } else if (id >= I_SERVER0 && id < I_STATUS && k->serverIds[id - I_SERVER0]) {
    MpCmd(MPA_CONNECT, 0, k->serverIds[id - I_SERVER0]);
    ShowLobbyPage(*k, I_JOIN);  // сразу на страницу лобби (а не «сначала выйди» в списке серверов)
  } else if (id >= I_FRIEND0 && id < I_LAST && k->friendIds[id - I_FRIEND0]) {
    MpCmd(MPA_CONNECT, 0, k->friendIds[id - I_FRIEND0]);
    ShowLobbyPage(*k, I_JOIN);
  }
  else if (id == I_INVITE) MpOpenInviteOverlay();
  else if (id == I_LOBBY_ID) AlienMod::RequestLobbyIdInput();
  else if (id >= I_INVITE0 && id < I_COUNT && k->inviteIds[id - I_INVITE0])
    MpCmd(MPA_INVITE, 0, k->inviteIds[id - I_INVITE0]);
  else if (id == I_LAST && m.peer) { MpCmd(MPA_CONNECT, 0, m.peer); ShowLobbyPage(*k, I_JOIN); }
  else if (id == I_CLIP) {
    const uint64_t to = ClipboardId();
    if (to && to != m.me) { MpCmd(MPA_CONNECT, 0, to); ShowLobbyPage(*k, I_JOIN); }
    else Log("game menu: no Steam ID in the clipboard");
  } else if (id == I_ROLE && !m.started) OpenPicker(*k, PICK_HOST);
  else if (id == I_CLIENT_ROLE && m.role == MP_CLIENT && m.state == MPS_CONNECTED && !m.started) OpenPicker(*k, PICK_CLIENT);
  else if (id == I_START && k->startEnabled) MpCmd(MPA_START, 0, 0);
  else if (id == I_CLOSE) {
    MpCmd(MPA_LOBBY_CLOSE, 0, 0);
  }
  else if (id == I_LEAVE) MpCmd(MPA_DISCONNECT, 0, 0);
  else if (id >= I_KICK0 && id < I_KICK0 + kPlayers && size_t(id - I_KICK0) < m.members.size())
    MpCmd(MPA_KICK, 0, m.members[size_t(id - I_KICK0)].id);
  else if (id >= I_BAN0 && id < I_BAN0 + kPlayers && size_t(id - I_BAN0) < m.members.size())
    MpCmd(MPA_BAN, 0, m.members[size_t(id - I_BAN0)].id);
  else if (k && SpecOf(id).kind == K_STEP) {  // переключатель: новое значение
    GValue v{};
    const int idx = Get(k->items[id], "selectedIndex", v) ? AsInt(v) : -1;
    Rel(v);
    if (idx < 0) return;
    k->step[id] = idx;
    if (id == I_MISSION) {
      MpCmd(MPA_MISSION, idx + 1, 0);
      MpCmd(MPA_MODE, idx ? MPM_MISSION : MPM_CAMPAIGN, 0);
    }
    else if (id == I_DIFF) MpCmd(MPA_DIFF, idx, 0);
  } else {
    return;
  }
  Log("game menu: item %d in %s", id, k ? k->overlay : "?");
  Apply(*k, Compute(*k, false));
  if (id == I_CLOSE) Call(k->menu, "back");
}
// GFx::FunctionHandler: {vtable, счётчик ссылок}; vt[0] — удаляющий деструктор (не удаляем: объект статический),
// vt[1] — Call(const Params&): Params[1] — Movie, Params[6] — userData (номер пункта)
struct PressHandler { const void* const* vt; volatile LONG refs; };
void* __thiscall PressDtor(PressHandler* self, unsigned) { return self; }
void __thiscall PressCall(PressHandler*, const uint32_t* params) {
  if (!params) return;
  const addr movie = params[1];
  const int id = int(params[6]);
  if (id <= I_ROOT || id > kHostPageBack) return;
  Busy busy;  // тик сейчас не трогает меню (тот же поток — значит, вложенно из Apply: не наше событие)
  if (!busy.ok) return;
  if (!Safe([&] {
        MenuKind* k = KindOf(movie);
        if (id != kHostPageBack) {
          Pressed(k, id);
        } else if (k && MpSnapshot().lobbyOpen) {
          MpCmd(MPA_LOBBY_CLOSE, 0, 0);
          Log("game menu: closed lobby on host page back");
        }
      })) Log("game menu: access violation in a button handler");
}
const void* const kPressVt[2] = { reinterpret_cast<const void*>(&PressDtor), reinterpret_cast<const void*>(&PressCall) };
PressHandler s_press{ kPressVt, 1 << 24 };

// ---------------- вставка ----------------
void Inject(MenuKind& k, const GValue& root) {
  const addr as = AsRoot(k.movie);
  GValue playPage{};
  const bool gm = Get(root, "menu", k.menu), gp = gm && GetPlayPage(k.menu, playPage);
  if (!as || !gm || !gp) {
    Log("game menu: %s — asRoot %08X, root type %X; menu %d (type %X), Play page %d", k.overlay, unsigned(as),
        unsigned(root.type), int(gm), unsigned(k.menu.type), int(gp));
    k.failed = true;
    Rel(playPage);
    return;
  }
  ReturnFromModPage(k.menu);
  Want w = Compute(k, true);
  GValue pages[I_COUNT]{};
  int made = 0;
  auto create = [&](int i) {
    const Spec sp = SpecOf(i);
    const GValue& page = sp.parent < 0 ? playPage : pages[sp.parent];
    if (!IsObj(page) && sp.parent >= 0) return;
    if (sp.kind == K_EXP) {
      const bool onOpen = i == I_HOST || i == I_INVITE;
      if (onOpen) VSlot<CreateFunctionFn>(as, 0xc0)(as, &k.fns[i], &s_press, reinterpret_cast<void*>(intptr_t(i)));
      const GValue a[] = { Str(w.label[i].c_str()), k.fns[i] };
      VSlot<CreateObjectFn>(as, 0xb8)(as, &k.items[i], "frontend.menu.MenuItemExpandable", a, onOpen ? 2 : 1);
      if (IsObj(k.items[i])) Get(k.items[i], "page", pages[i]);
      if (i == I_HOST && IsObj(pages[i])) {
        VSlot<CreateFunctionFn>(as, 0xc0)(as, &k.hostBackFn, &s_press, reinterpret_cast<void*>(intptr_t(kHostPageBack)));
        const GValue listener[] = { Str("menuPageBeforeBack"), k.hostBackFn, Bool(false), Int(0), Bool(true) };
        Call(pages[i], "addEventListener", listener, 5);
      }
    } else {
      VSlot<CreateFunctionFn>(as, 0xc0)(as, &k.fns[i], &s_press, reinterpret_cast<void*>(intptr_t(i)));
      if (!IsObj(k.fns[i])) return;
      if (sp.kind == K_STEP) {
        GValue vals{}, labs{};
        VSlot<CreateArrayFn>(as, 0xbc)(as, &vals);
        VSlot<CreateArrayFn>(as, 0xbc)(as, &labs);
        for (size_t j = 0; j < w.stepLabels[i].size(); j++) {
          const GValue v = Int(int(j)), l = Str(w.stepLabels[i][j].c_str());
          Call(vals, "push", &v, 1), Call(labs, "push", &l, 1);
        }
        const GValue a[4] = { Str(w.label[i].c_str()), vals, labs, k.fns[i] };
        VSlot<CreateObjectFn>(as, 0xb8)(as, &k.items[i], "frontend.menu.MenuItemOptionOptionStepper", a, 4);
        Rel(vals), Rel(labs);
      } else {
        const GValue a[2] = { Str(w.label[i].c_str()), k.fns[i] };
        VSlot<CreateObjectFn>(as, 0xb8)(as, &k.items[i], "frontend.menu.MenuItem", a, 2);
      }
    }
    if (!IsObj(k.items[i])) {
      Log("game menu: %s — item %d (kind %d) not created", k.overlay, i, int(sp.kind));
      return;
    }
    Set(k.items[i], "data", Int(kIdBase + i));
    if (i == I_NO_SERVERS || i == I_INVITE_STATUS || i == I_MODE || i == I_STATUS ||
        (i >= I_CLIENT_PLAYERS && i <= I_CLIENT_DIFF) || i == I_CLIENT_START)
      Set(k.items[i], "enabled", Bool(false));
    if (i == I_ROOT) {
      const GValue add[2] = { k.items[i], Int(k.index) };
      if (!Call(playPage, "addItemAtIndex", add, 2)) {
        Rel(pages[i]);
        Rel(k.items[i]);
        return;
      }
      s_menuAttached = true;
    } else {
      Call(page, "addItem", &k.items[i], 1);
    }
    k.label[i] = w.label[i], k.shown[i] = true, k.step[i] = 0;
    made++;
  };
  bool done[I_COUNT] = {};
  for (int i : kOrder) {  // корень и его страница — в нужном порядке; вложенное — сразу за своим подменю
    create(i), done[i] = true;
    if (i == I_SERVERS)
      for (int j = I_NO_SERVERS; j < I_STATUS; j++) create(j), done[j] = true;
    if (i == I_LOBBY_ID)
      for (int j = I_FRIEND0; j <= I_CLIP; j++) create(j), done[j] = true;
    if (i == I_INVITE)
      for (int j = I_INVITE_STATUS; j < I_COUNT; j++) create(j), done[j] = true;
    if (i == I_PLAYERS) {
      for (int p = 0; p < kPlayers; p++) {
        create(I_PL0 + p), done[I_PL0 + p] = true;
        create(I_KICK0 + p), done[I_KICK0 + p] = true;
        create(I_BAN0 + p), done[I_BAN0 + p] = true;
      }
      for (int v = 0; v < kViews; v++) create(I_PV0 + v), done[I_PV0 + v] = true;
    }
  }
  for (GValue& p : pages) Rel(p);
  Call(k.menu, "rebuildItemMap"), Call(k.menu, "rebuildPageMap");
  Apply(k, w);
  Call(k.menu, "refresh");
  Rel(playPage);
  if (!s_menuAttached) {
    Log("game menu: could not add the Multiplayer item to Play");
    k.failed = true;
    return;
  }
  k.injected = true;
  Log("game menu: «%s» added to %s (%d items)", w.label[I_ROOT].c_str(), k.overlay, made);
}

ms_t s_tickAt = 0;
void MenuTick() {  // поток интерфейса игры, SteamAPI_RunCallbacks
  static bool once = false;
  if (!once) once = true, Log("game menu: tick alive (SteamAPI_RunCallbacks, thread %lu)", GetCurrentThreadId());
  s_uiTid = GetCurrentThreadId();
  const ms_t now = NowMs();
  const bool rel = s_releaseReq.exchange(false);
  if (now - s_tickAt < (s_pick != PICK_NONE ? 16 : 100) && !rel) return;
  s_tickAt = now;
  Busy busy;
  if (!busy.ok) {
    if (rel) s_releaseReq = true;
    return;
  }
  const int st = GameState();
  if (st == 4) {
    MultiplayerPauseTick(g_mpPauseMenuOpen);
    Safe([&] { SampleAlienMapFloor(now); });
    Safe([&] { DirectorHintNoticeTick(now); });
  } else {
    s_pauseBackRequested = false;
    s_floorGuessMap = 0;
  }
  if (rel)  // началась загрузка (не из потока интерфейса): свои объекты меню — отпустить сейчас, пока Movie жив
    for (MenuKind& k : s_menus) {
      if (!k.injected && !IsObj(k.menu)) continue;
      MovieLock lk(k.movie);
      if (lk.ok && Safe([&] { ReleaseAll(k); })) Log("game menu: %s — a load started, our items released", k.overlay);
      else Forget(k);
      k.movie = 0, k.quietUntil = now + 10000;
    }
  if (s_menuUnloading || !MpGameMenuOn()) {
    for (MenuKind& k : s_menus) {
      if (!k.injected && !IsObj(k.menu)) continue;
      if (st != k.gameState) {  // экрана уже нет (вышли из меню) — только забыть
        Forget(k), k.movie = 0;
        continue;
      }
      MovieLock lk(k.movie);
      if (!lk.ok) continue;
      if (!Safe([&] { ReleaseAll(k); })) Forget(k);
      k.movie = 0;
      Log("game menu: buttons off — our items in %s released", k.overlay);
    }
    return;
  }
  for (MenuKind& k : s_menus) {
    // игра не стоит спокойно в этом меню (грузится, другой экран) — не трогаем Movie вообще; свои объекты уже отпущены
    // при закрытии экрана (OnScreenClose), остались — отпускаем сейчас
    // игра ушла из этого меню (выход из уровня, загрузка, другой экран): Movie мог уже разрушиться — НЕ трогаем, только
    // забываем. Свои объекты отпускаются при закрытии экрана (OnScreenClose) и перед запуском режима (GameMenuReleaseNow).
    // 02.10 07:37: отпускание здесь попало в разрушенное меню паузы — ошибка доступа под замком интерфейса, замок остался
    // занятым, выход в главное меню повис
    if (st != k.gameState || now < k.quietUntil) {
      if (k.injected || IsObj(k.menu)) {
        bool released = false;
        if (!k.pause) {  // главное меню живёт и при загрузке (её и ждёт загрузка) — отпустить под замком
          MovieLock lk(k.movie);
          released = lk.ok && Safe([&] { ReleaseAll(k); });
        }
        Log("game menu: %s — the game left it (state %d), %s", k.overlay, st, released ? "our items released" : "forgotten");
        if (!released) Forget(k);
        k.movie = 0;
      }
      continue;
    }
    addr screen = 0, movie = 0;
    GValue root{};
    bool shown = false;
    if (!Safe([&] {
          screen = Overlay(k.overlay);
          movie = screen ? rp(screen + 8) : 0;
          const addr vp = movie ? rp(screen + 0x68) : 0;
          if (vp) root = *reinterpret_cast<GValue*>(vp);  // принадлежит экрану: не отпускаем
          shown = screen && rd<uint8_t>(screen + 0x28);
        }))
      continue;
    if (!IsObj(root)) {
      if (k.movie) Forget(k), k.movie = 0;
      continue;
    }
    if (screen != k.screen || movie != k.movie || root.v[0] != k.rootData) {
      Forget(k);
      k.screen = screen, k.movie = movie, k.rootData = root.v[0];
    }
    if (k.failed || !shown) continue;  // экран не показан — не трогаем
    if (!k.injected) {
      MovieLock lk(movie);
      if (lk.ok && !Safe([&] { Inject(k, root); })) {
        Log("game menu: %s — access violation while adding the items", k.overlay);
        Forget(k), k.failed = true;
      }
      continue;
    }
    if (k.roleFadeAt) {
      MovieLock lk(movie);
      if (lk.ok) RoleFadeTick(k, root, now);
      continue;
    }
    if (now - k.refreshAt < 500) continue;
    k.refreshAt = now;
    MovieLock lk(movie);
    if (lk.ok && !Safe([&] {
          const Want w = Compute(k, false);
          Apply(k, w);
          if (!w.clientLobby) k.clientPageOpened = false;
          else if (!k.clientPageOpened && s_pick == PICK_NONE) {
            k.clientPageOpened = ShowLobbyPage(k, I_JOIN);
            if (k.clientPageOpened) Log("game menu: opened the connected client's lobby");
          }
        })) Log("game menu: %s — access violation while updating", k.overlay);
  }
}
void OnRunCallbacks(Invocation&) {
  if (!Safe([] { MenuTick(); })) Log("game menu: access violation in the tick");
}
// экран закрывают (FUN_00804f30, thiscall(экран)): запуск режима, «Продолжить», загрузка — свои объекты отпускаем сразу,
// пока Movie ещё жив и закреплён за игрой (мы внутри её обработчика)
void OnScreenClose(Invocation& inv) {
  const addr screen = inv.ecx;
  if (!screen) return;
  if (s_mapScreen == screen) {
    s_mapScreen = 0, s_mapSeenAt = 0, s_mapBackRequested = false;
    ResetMapCursor();
  }
  Busy busy;
  if (!busy.ok) return;
  for (MenuKind& k : s_menus) {
    if (k.screen != screen) continue;
    k.quietUntil = NowMs() + 10000;
    if (!k.injected && !IsObj(k.menu)) continue;
    if (Safe([&] { ReleaseAll(k); })) Log("game menu: %s is closing — our items released", k.overlay);
    else Forget(k), Log("game menu: %s is closing — access violation while releasing, forgotten", k.overlay);
    k.movie = 0;
  }
}
// Меню игры начинает загрузку («Продолжить», «Загрузить», миссия, «Новая игра», «Перезапуск» в паузе): свои объекты меню
// отпускаем сразу. Пока мод держал их, загрузка из главного меню висела навсегда (01.10 21:53, 02.10 04:10, 04:22, 08:04 —
// главный поток ждёт задачу загрузки), а запуски мультиплеера, перед которыми мод их отпускал, шли. В потоке интерфейса
// (обработчик меню игры, Movie закреплён за ним) — прямо здесь; в другом потоке — просим тик
void OnLoadRequest(Invocation&) {
  if (GetCurrentThreadId() != s_uiTid.load()) {
    s_releaseReq = true;
    return;
  }
  Busy busy;
  if (!busy.ok) {
    s_releaseReq = true;
    return;
  }
  for (MenuKind& k : s_menus) {
    k.quietUntil = NowMs() + 10000;
    if (!k.injected && !IsObj(k.menu)) continue;
    if (Safe([&] { ReleaseAll(k); })) Log("game menu: %s — the game starts a load, our items released", k.overlay);
    else Forget(k), Log("game menu: %s — access violation while releasing before a load, forgotten", k.overlay);
    k.movie = 0;
  }
}
// портрет Чужого для экрана выбора: игра берёт картинки "DLC/<имя>" и из обычной папки DATA\UI\DLC
void InstallPortraits() {
  if (!ResolveNeed("Portraits", {{"AsMovieRootVt", va::AsMovieRootVt}, {"OverlayMgrPtr", va::OverlayMgrPtr}})) return;

  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::wstring dir(exe);
  dir = dir.substr(0, dir.find_last_of(L"\\/") + 1) + L"DATA\\UI\\DLC\\";
  CreateDirectoryW(dir.c_str(), nullptr);
  const auto install = [&](const MpPortrait& p) {
    const std::wstring f = dir + p.file;
    if (const HANDLE r = CreateFileW(f.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr); r != INVALID_HANDLE_VALUE) {
      std::vector<uint8_t> existing(p.size);
      DWORD got = 0;
      const DWORD size = GetFileSize(r, nullptr);
      const bool same = size == p.size && ReadFile(r, existing.data(), size, &got, nullptr) && got == size &&
                        !memcmp(existing.data(), p.data, size);
      CloseHandle(r);
      if (same) return;
    }
    const HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      Log("game menu: couldn't write the portrait %ls (error %lu)", f.c_str(), GetLastError());
      return;
    }
    DWORD wr = 0;
    const bool ok = WriteFile(h, p.data, DWORD(p.size), &wr, nullptr) && wr == p.size;
    CloseHandle(h);
    Log("game menu: %s %ls", ok ? "portrait written to" : "could not finish writing portrait to", f.c_str());
  };
  for (const MpPortrait& p : kMpPortraits) install(p);

  HMODULE self = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(&InstallPortraits), &self)) return;
  const struct { int id; const wchar_t* file; } concepts[] = {
    { MP_CONCEPT_ALIEN, L"MP_CONCEPT_ALIEN_V2.DDS" },
    { MP_CONCEPT_TAYLOR, L"MP_CONCEPT_TAYLOR_V2.DDS" },
    { MP_CONCEPT_SAMUELS, L"MP_CONCEPT_SAMUELS_V2.DDS" },
    { MP_CONCEPT_WORKING_JOE, L"MP_CONCEPT_WORKING_JOE.DDS" },
  };
  for (const auto& concept : concepts) {
    const HRSRC resource = FindResourceW(self, MAKEINTRESOURCEW(concept.id), MAKEINTRESOURCEW(10)); // RCDATA
    const HGLOBAL loaded = resource ? LoadResource(self, resource) : nullptr;
    const auto* bytes = loaded ? static_cast<const uint8_t*>(LockResource(loaded)) : nullptr;
    if (bytes) install({ concept.file, bytes, SizeofResource(self, resource) });
  }
}

}  // namespace

void GameMenuPauseBack() { s_pauseBackRequested = true; }
bool GameMenuMapActive() {
  const ms_t seen = s_mapSeenAt.load();
  return seen && NowMs() - seen <= 250;
}
bool GameMenuMapBack() {
  if (!GameMenuMapActive()) return false;
  s_mapBackRequested = true;
  return true;
}
void GameMenuMapWheel(int delta, bool raw) {
  if (!delta) return;
  const uint64_t now = NowMs();
  const uint64_t other = s_mapWheelLast[!raw].exchange(0);
  if (int16_t(other) == delta && now - (other >> 16) <= 16) return;
  s_mapWheelLast[raw] = (now << 16) | uint16_t(delta);
  s_mapWheel.fetch_add(delta);
}

// мультиплеер запускает режим (mp.cpp, StartMode — поток интерфейса, секция интерфейса взята): свои объекты меню отпустить
// до закрытия экрана. Изнутри слушателя SteamAPI_RunCallbacks перехват FUN_00804f30 не срабатывает (вложенные хуки в
// слушателе молчат) — поэтому явно
void GameMenuReleaseNow(const char* why) {
  Busy busy;
  if (!busy.ok) return;
  s_pick = 0;
  for (MenuKind& k : s_menus) {
    k.quietUntil = NowMs() + 10000;
    if (!k.injected && !IsObj(k.menu)) continue;
    if (Safe([&] { ReleaseAll(k); })) Log("game menu: %s — our items released (%s)", k.overlay, why);
    else Forget(k), Log("game menu: %s — access violation while releasing (%s), forgotten", k.overlay, why);
    k.movie = 0;
  }
}

void GameMenuPrepareUnload() {
  s_menuUnloading = true;
  for (int i = 0; i < 100 && s_menuAttached; ++i) Sleep(10);
  if (s_menuAttached) Log("game menu: the game thread did not remove the Multiplayer item before unload");
}

void InstallGameMenu() {
  if (!ResolveNeed("GameMenu", {{"ScreenClose", va::ScreenClose}, {"GameplayStart", va::GameplayStart}, {"ScreenSetState", va::ScreenSetState}, {"LoadSave", va::LoadSave}, {"OverlayMgrPtr", va::OverlayMgrPtr}, {"FindOverlay", va::FindOverlay}})) return;

  using Interceptor::Attach;
  addr rc = 0;
  if (HMODULE dll = GetModuleHandleA("steam_api.dll")) rc = addr(GetProcAddress(dll, "SteamAPI_RunCallbacks"));
  if (rc) Attach(rc, OnRunCallbacks, nullptr, false);  // без общего замка: только своё состояние и игра
  else Log("game menu: steam_api.dll / SteamAPI_RunCallbacks not found — no buttons in the game menu");
  Attach(VA(gva::ScreenClose), OnScreenClose, nullptr, false);       // экран закрывают — свои объекты отпустить сразу
  constexpr addr mapFrame = 0x008275e0, mapDisabled = 0x00826560, mapPlayerPosition = 0x00827400;
  constexpr addr mapProjectPlayer = 0x0080bc70;
  constexpr addr mapPopulateObjectives = 0x0080b9d0;
  constexpr addr mapEnter = 0x00835430, mapOpen = 0x008358f0;
  uint32_t mapSignature = 0;
  if (ResolveSteam() && SafeRead(VA(mapFrame), mapSignature) && mapSignature == 0x83EC8B55u) {
    Attach(VA(mapFrame), nullptr, OnMapFrame, false);
    addr setterName = 0;
    if (SafeRead(VA(mapDisabled + 0x89), setterName) && setterName == VA(0x012fd0cc))
      Attach(VA(mapDisabled), nullptr, OnMapDisabled, false);
    uint32_t projectSignature = 0;
    if (SafeRead(VA(mapProjectPlayer), projectSignature) && projectSignature == 0x6f0c88a1u &&
        SafeRead(VA(mapPlayerPosition + 0xb8), setterName) && setterName == VA(0x012fd230)) {
      Attach(VA(mapProjectPlayer), nullptr, OnMapProjectPlayer, false);
      Attach(VA(mapPlayerPosition), OnMapPlayerAngle, nullptr, false);
    }
    if (SafeRead(VA(mapPopulateObjectives + 0x8e), setterName) && setterName == VA(0x012fb610))
      Attach(VA(mapPopulateObjectives), OnMapPopulateObjectives, nullptr, false);
    uint32_t openSignature = 0;
    if (SafeRead(VA(mapEnter), openSignature) && openSignature == 0x4868FF6Au)
      Attach(VA(mapEnter), OnMapOpen, OnMapOpened, false);
    if (SafeRead(VA(mapOpen), openSignature) && openSignature == 0x8BF18B56u)
      Attach(VA(mapOpen), OnMapOpen, OnMapOpened, false);
  }
  Attach(VA(gva::GameplayStart), OnGameplayStart, nullptr, false);   // выбор на экране персонажа: наши карточки — себе
  Attach(VA(gva::ScreenSetState), OnSetState, nullptr, false);       // «назад» с нашего экрана — в меню
  for (addr a : { gva::LoadSave, gva::GameReset, gva::QueueLevel, gva::MenuLoadLevel })
    Attach(VA(a), OnLoadRequest, nullptr, false);                     // загрузка из меню игры — свои объекты отпустить
  InstallPortraits();
}
