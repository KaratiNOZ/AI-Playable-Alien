// mp.cpp — мультиплеер: лобби через Steam P2P (ISteamNetworking из steam_api.dll самой игры) и «выход X у сущности Y» —
// перехват CallTriggers на хосте и повтор у клиентов.
//
// Лобби (MULTIPLAYER.md, «Лобби»):
//   * хост «создаёт лобби» — уровень не грузится; принимает всех, кто стучится (кроме забаненных), до kMpMaxClients.
//     Выбирает карту (уровень); «Начать» — у хоста и у всех в лобби грузится эта карта. Может выгнать или забанить.
//   * клиент выбирает, за кого играть (человек / Чужой / андроид), вписывает адрес хоста (его SteamID64, ссылку на
//     профиль или код друга) и ждёт в лобби. После «Начать» грузит карту хоста; мод отдаёт ему выбранного персонажа.
//     Подключился, когда игра уже идёт, — сразу грузит текущую карту. Хост сам перешёл на другой уровень — клиенты за ним.
//   * провод (канал 3, 'AIMP', версия 6): HELLO клиент->хост (персонаж, имя; вход и «я тут»), LOBBY хост->клиент
//     (идёт ли игра, карта, все в лобби), KICK хост->клиент (выгнан / забанен / лобби закрыто / мест нет), BYE клиент->хост,
//     PING/PONG в обе стороны, TRIG/FORGET хост->все клиенты, STATE — тело игрока (puppet.cpp) 20 раз в секунду без
//     гарантии доставки: клиент -> хосту, хост -> всем; чужие STATE хост пересылает остальным как есть. ACT клиент->хост —
//     удар его Чужого по кнопке (Чужой-кукла у хоста бьёт; сам по себе, касанием, не бьёт).
//
// Выходы сущностей (MULTIPLAYER.md, «Выходы сущностей»):
//   * через CallTriggers (0x008bd920) сущности CATHODE сообщают свои выходы ("on_opened", "finished_spawning"...).
//     На входе берём сущность -> её постоянную ссылку EntityHandle {GUID сущности, ID экземпляра составной}
//     (FUN_008c3360; одинакова у всех копий игры на одном уровне) + GUID выхода + задержку.
//   * только «корневые» вызовы — не внутри другого CallTriggers этого потока (Interceptor::ActiveDepth): каскад, который
//     выход запускает сам, у клиента повторится сам, иначе он сработал бы дважды.
//   * шум не шлём: корневых выходов ~6000 в секунду, почти все — тиканье (on_think, refreshed) и логические узлы, которые
//     пересчитываются каждый кадр (triggered, on_true/on_false). Они и так считаются у каждого сами. Отсев: on_think и
//     refreshed — всегда; любой ключ чаще 3 раз в секунду, 8 раз за 10 с или 12 раз за минуту — «шумный» навсегда
//     (до «Очистить»). Дверь столько раз подряд не открывают, а мигающая лампа — да. Хост шлёт выход через
//     150 мс после него — успевает понять, что ключ шумный; ключ, ставший шумным после отправки, клиенты «забывают»
//     (W_FORGET) — и снова считают его сами.
//   * this у CallTriggers — интерфейс самой сущности: её подобъект (+0x14 или +0x1c — по раскладке класса), у чьей
//     vtable слот +0x394 — диспетчер связей FUN_008be0d0 (у экземпляров составных — FUN_00965920) (IfaceOf).
//   * клиент находит ту же сущность (find_entity 0x009236a0) и зовёт CallTriggers(её интерфейс, ...) в потоке игры. Свои
//     корневые выходы с теми же ключами клиент глушит (inv.skip) — мир ведёт хост.
//   * повтор зовётся из нашего слушателя LocoUpdate, а внутри слушателя вложенные хуки не срабатывают — поэтому повтор
//     не попадает ни в журнал, ни под глушилку.
// Потоки: сеть — свой поток без общего замка (Steam не ждёт игру и наоборот); общее состояние — под s_mx (маленький
// замок: внутри ни Steam, ни функций игры, ни чтения памяти игры). Порядок: общий замок -> s_mx, никогда наоборот.
// Меню зовёт MpCmd/MpSnapshot прямо из потока рендера — им общий замок не нужен. Обратный вызов Steam регистрируется
// и уровень грузится только в главном потоке игры (слушатель SteamAPI_RunCallbacks).
#include "mp.h"
#include "mp_avatar_spawn.h"
#include "mp_world.h"
#include "mp_mission_checkpoint.h"
#include "game.h"
#include "interceptor.h"
#include "mp_names.h"
#include "puppet.h"
#include "state.h"
#include "mp_world_sync.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <deque>
#include <tlhelp32.h>
#include <unordered_map>
#include <unordered_set>

const std::wstring& ModBase();  // runtime.cpp
std::string LevelCurrentName();               // standalone.cpp: «Production\Frontend» — главное меню
namespace AlienMod { void OnLevelChange(const char* why); }  // mod_main.cpp: сброс мода перед сменой уровня
void GameMenuReleaseNow(const char* why);  // gamemenu.cpp: отпустить свои объекты меню игры (до закрытия экрана)

static const char* const kSkinRu[kMpSkinCount] = { "Аманда Рипли", "Эллен Рипли", "Ренсом", "Рикардо", "Сэмюэлс", "Тейлор", "Марлоу",
                                                   "Уэйтс", "Аксель", "Хьюз", "Даллас", "Паркер", "Ламберт" };
static const char* const kSkinEn[kMpSkinCount] = { "Amanda Ripley", "Ellen Ripley", "Ransome", "Ricardo", "Samuels", "Taylor", "Marlow",
                                                   "Waits", "Axel", "Hughes", "Dallas", "Parker", "Lambert" };
static const char* const kAvatarRu[AV_COUNT] = { "человек", "Чужой", "андроид", "лицехват", "Наблюдатель" };
static const char* const kAvatarEn[AV_COUNT] = { "a human", "the Alien", "an android", "a facehugger", "Spectator" };
const char* MpAvatarName(int a) { return a >= 0 && a < AV_COUNT ? TR(kAvatarRu[a], kAvatarEn[a]) : "?"; }
// миссии кампании (по уровням, где они идут — standalone.cpp, «Уровни»)
static const char* const kMissionRu[kMpMissionCount] = {
  "«Торренс»", "космопорт", "космопорт, путь к Лоренц", "башня Лоренц, центр связи", "башня Лоренц", "госпиталь Сан-Кристобаль",
  "Сигсон синтетикс", "галерея Соломонс", "LV-426", "R&D Лоренц", "галерея и космопорт", "Сигсон синтетикс, Сан-Кристобаль",
  "ядро APOLLO", "реактор и гнездо", "«Анесидора»", "центр связи Сигсон", "корпоративный пентхаус", "буксировочная платформа",
  "«Торренс», финал" };
static const char* const kMissionEn[kMpMissionCount] = {
  "the Torrens", "spaceflight terminal", "spaceflight terminal, to Lorenz", "Lorenz spire, comms", "Lorenz SysTech spire",
  "San Cristobal Medical", "Seegson Synthetics", "Solomons Galleria", "LV-426", "Lorenz R&D", "Galleria and terminal",
  "Seegson Synthetics, San Cristobal", "APOLLO core", "reactor and the nest", "the Anesidora", "Seegson Communications",
  "corporate penthouse", "tow platform", "the Torrens, finale" };
const char* MpMissionName(int n) {
  static char b[2][96];
  static int k = 0;
  if (n < 1 || n > kMpMissionCount) return "?";
  k ^= 1;
  std::snprintf(b[k], sizeof b[k], TR("миссия %d — %s", "mission %d — %s"), n, TR(kMissionRu[n - 1], kMissionEn[n - 1]));
  return b[k];
}

static const char* const kModeRu[kMpModeCount] = { "Кампания (с начала)", "DLC «Ностромо»: Последний выживший",
                                                     "DLC «Ностромо»: Экипаж — расходный материал", "Выживание (карты DLC)",
                                                     "Кампания: миссия…" };
static const char* const kModeEn[kMpModeCount] = { "Campaign (from the start)", "Nostromo DLC: Last Survivor", "Nostromo DLC: Crew Expendable",
                                                     "Survivor (DLC maps)", "Campaign: a mission…" };
// персонажи выживания: Character1..9 (иконки amanda, axel, dallas, ellen, hughes, lingard, parker, ransome, ricardo)
static const char* const kCharRu[kMpCharCount] = { "Аманда Рипли", "Аксель", "Даллас", "Эллен Рипли", "Хьюз", "Лингард", "Паркер", "Ренсом", "Рикардо" };
static const char* const kCharEn[kMpCharCount] = { "Amanda Ripley", "Axel", "Dallas", "Ellen Ripley", "Hughes", "Lingard", "Parker", "Ransome", "Ricardo" };
const char* MpCharName(int c) { return c >= 1 && c <= kMpCharCount ? TR(kCharRu[c - 1], kCharEn[c - 1]) : "?"; }
static const char* const kDiffRu[kMpDiffCount] = { "новичок", "лёгкая", "средняя", "тяжёлая", "кошмар" };
static const char* const kDiffEn[kMpDiffCount] = { "novice", "easy", "medium", "hard", "nightmare" };
const char* MpModeName(int m) { return m >= 0 && m < kMpModeCount ? TR(kModeRu[m], kModeEn[m]) : "?"; }
const char* MpDiffName(int d) { return d >= 0 && d < kMpDiffCount ? TR(kDiffRu[d], kDiffEn[d]) : "?"; }

const char* MpSkinName(int i) {
  if (i < 0 || i >= kMpSkinCount) return "?";
  return TR(kSkinRu[i], kSkinEn[i]);
}

namespace {

// ---------------- Steam (SDK ~1.26: ISteamNetworking005, ISteamUser017, ISteamFriends014) ----------------
// методы интерфейсов — thiscall, CSteamID по значению = 8 байт на стеке; GetSteamID возвращает класс через скрытый указатель
typedef addr(__cdecl* SteamGetFn)();
typedef int(__cdecl* SteamHandleFn)();
typedef addr(__thiscall* SteamGetFriendsFn)(addr self, int user, int pipe, const char* version);
typedef void(__thiscall* SteamInviteOverlayFn)(addr self, const char* connect);
typedef bool(__thiscall* SendP2PFn)(addr self, uint64_t to, const void* data, uint32_t size, int sendType, int channel);
typedef bool(__thiscall* AvailP2PFn)(addr self, uint32_t* size, int channel);
typedef bool(__thiscall* ReadP2PFn)(addr self, void* dest, uint32_t cap, uint32_t* size, uint64_t* from, int channel);
typedef bool(__thiscall* SessionFn)(addr self, uint64_t who);
typedef bool(__thiscall* RelayFn)(addr self, bool allow);
typedef uint64_t*(__thiscall* GetSteamIdFn)(addr self, uint64_t* out);
typedef const char*(__thiscall* PersonaNameFn)(addr self);
typedef bool(__thiscall* SetPresenceFn)(addr self, const char* key, const char* value);
typedef const char*(__thiscall* GetPresenceFn)(addr self, uint64_t user, const char* key);
typedef bool(__thiscall* InviteFn)(addr self, uint64_t user, const char* connect);
typedef bool(__thiscall* SessionStateFn)(addr self, uint64_t who, void* state);
typedef int(__thiscall* FriendCountFn)(addr self, int flags);
typedef uint64_t*(__thiscall* FriendByIndexFn)(addr self, uint64_t* out, int index, int flags);
typedef const char*(__thiscall* FriendNameFn)(addr self, uint64_t who);
typedef bool(__thiscall* FriendGameFn)(addr self, uint64_t who, void* info);
typedef void(__cdecl* RegCbFn)(void* cb, int id);
typedef void(__cdecl* UnregCbFn)(void* cb);
enum { NET_SEND = 0, NET_AVAIL = 1, NET_READ = 2, NET_ACCEPT = 3, NET_CLOSE = 4, NET_STATE = 6, NET_RELAY = 7 };
enum { FR_COUNT = 3, FR_BY_INDEX = 4, FR_NAME = 7, FR_GAME = 8, FR_SET_PRESENCE = 37, FR_GET_PRESENCE = 39, FR_INVITE = 43 };  // ISteamFriends014
constexpr char kLobbyPresence[] = "gagens_playable_alien_lobby";
constexpr int kClientGetFriends = 8, kFriends018InviteOverlay = 73;
constexpr int kFriendImmediate = 4;
constexpr uint32_t kAppId = 214490;  // Alien: Isolation
// P2PSessionState_t (pack 8): активна, соединяется, ошибка, через relay, байт/пакетов в очереди, IP, порт
struct P2PState { uint8_t active, connecting, error, relay; int32_t bytesQueued, packetsQueued; uint32_t ip; uint16_t port, pad; };
const char* P2PError(int e) {
  switch (e) {
    case 0: return "none";
    case 1: return "partner is not running the game";
    case 2: return "partner has no rights to the game";
    case 3: return "partner is not logged in to Steam";
    case 4: return "timeout (host didn't accept / NAT)";
    default: return "?";
  }
}
enum { P2P_UNRELIABLE = 0, P2P_RELIABLE = 2 };
constexpr int kCbSessionRequest = 1202;  // k_iSteamNetworkingCallbacks + 2: P2PSessionRequest_t { CSteamID }
constexpr int kCbInviteJoin = 337;       // GameRichPresenceJoinRequested_t
constexpr uint64_t kSteamId0 = 76561197960265728ull;
template <class F> F VSlot(addr iface, int i) { return reinterpret_cast<F>(rp(rp(iface) + addr(i) * 4)); }

addr s_net = 0, s_user = 0, s_friends = 0;
HMODULE s_steamDll = nullptr;

// ---------------- провод ----------------
#pragma pack(push, 1)
struct WHdr { uint32_t magic; uint8_t ver, type; uint16_t n; };
struct WTrig { uint32_t ent, inst, out; float delay; };
struct WRetreat { uint64_t target; uint16_t level; };
struct WAlienAct { uint64_t owner, victim; uint8_t kind, value; };
#pragma pack(pop)
static_assert(sizeof(WAlienAct) == 18);
enum { W_HELLO = 1, W_PING = 2, W_PONG = 3, W_TRIG = 4, W_BYE = 5, W_SELF = 6, W_FORGET = 7, W_LOBBY = 8,
       W_KICK = 9, W_STATE = 10, W_ACT = 11, W_RETREAT = 12, W_READY = 13, W_AI_ALIEN = 14,
       W_MISSION_REQUEST = 15, W_MISSION_PART = 16, W_NPC = 17, W_WORLD_STATE = 18 };
enum { ACT_CAPTURE = 1, ACT_VOICE = 2 };
enum { KICK_KICKED = 0, KICK_BANNED = 1, KICK_CLOSED = 2, KICK_FULL = 3 };
constexpr uint32_t kMagic = 0x504D4941;  // "AIMP"
constexpr uint8_t kVer = 18;  // targeted captures and Alien voice events
constexpr int kChan = 3, kSelfChan = 7;
constexpr size_t kTrigPerPacket = 300;
constexpr uint32_t kOutOnThink = 0x8FECEA29u, kOutRefreshed = 0xAAB30B8Fu;  // ShortGuid("on_think"), ShortGuid("refreshed")
constexpr uint32_t kNoisyPerSec = 3, kNoisyPer10s = 8, kNoisyPerMin = 12;  // чаще — шум (мигающие лампы, периодические проверки)
constexpr ms_t kSendDelayMs = 150;
constexpr ms_t kSilentDrop = 15000;  // столько молчит — пропал
constexpr ms_t kStateEvery = 50;     // тело игрока — 20 раз в секунду

// ---------------- состояние ----------------
// Замок не может повесить игру навсегда: если его держат дольше секунды (держатель упал внутри Safe и не отпустил —
// деструкторы там не зовутся), идём дальше без него и пишем в лог. Редкая гонка лучше зависшей игры.
SRWLOCK s_mx = SRWLOCK_INIT;
std::atomic<int> s_lockTimeouts{ 0 };
struct Lk {
  bool owned = false;
  Lk() {
    if (TryAcquireSRWLockExclusive(&s_mx)) {
      owned = true;
      return;
    }
    const ms_t until = NowMs() + 1000;
    while (NowMs() < until) {
      Sleep(0);
      if (TryAcquireSRWLockExclusive(&s_mx)) {
        owned = true;
        return;
      }
    }
    if (s_lockTimeouts++ < 3) Log("mp: lock timeout (held over 1 s) — going on without it");
  }
  ~Lk() {
    if (owned) ReleaseSRWLockExclusive(&s_mx);
  }
};
// быстрый путь хука (атомики, без замка)
std::atomic<int> s_role{ MP_OFF }, s_state{ MPS_IDLE };
// takeover внешним MP-модом (AlienModSetMpEnabled / [mp] enabled): хуки стоят, но вся сеть и репликация молчат
std::atomic<bool> s_mpDisabled{ false };
std::atomic<bool> s_tap{ false }, s_suppress{ false }, s_gameMenu{ false };
// синхронизация выходов — только когда уровень «устоялся»: хост шлёт, клиент принимает лишь через kSettleMs после того,
// как сам стоит на уровне (и у клиента — на том же, что хост). 02.10.2026: хост загрузился раньше и сразу слал события
// начала уровня, клиент повторял их посреди своей загрузки и глушил свои такие же — у клиента игра встала.
std::atomic<bool> s_settled{ false };
constexpr ms_t kSettleMs = 10000;
std::atomic<bool> s_lobbyOpen{ false }, s_started{ false };  // хост: лобби открыто; игра идёт (у хоста и у клиента)
uint64_t s_inviteTo = 0;  // под s_mx, отправляет сетевой поток
std::atomic<int> s_memberCount{ 0 };
std::atomic<int> s_replayN{ 0 };
std::atomic<bool> s_stop{ false };
// сторож зависаний: главный поток игры тикает здесь каждый кадр; не тикал 25 с — сетевой поток снимет его стек в лог
std::atomic<DWORD> s_mainTid{ 0 };
std::atomic<ms_t> s_mainTickAt{ 0 };
HANDLE s_thread = nullptr;

struct K3 {
  uint32_t a, b, c;
  bool operator==(const K3& o) const { return a == o.a && b == o.b && c == o.c; }
};
struct K3H {
  size_t operator()(const K3& k) const { return size_t(k.a * 0x9E3779B1u ^ (k.b + 0x7F4A7C15u) * 0x85EBCA77u ^ k.c * 0xC2B2AE3Du); }
};
struct JEntry { MpTrig t; };
struct Replay { WTrig w; ms_t queuedAt; };
struct QItem { WTrig w; ms_t at; };
struct Rate { ms_t t0, t10, t60; uint32_t n, n10, n60; bool noisy; };
struct Member {
  uint64_t id;
  std::string name;
  int avatar, skin, chr;
  uint32_t missions;
  ms_t joinedAt, lastRecv;
  int pingMs;
  MpWorldLink world;
  ms_t lastMissionRequest = 0;
};
struct WorldPeer { uint64_t id; MpWorldLink link; };
uint64_t s_hostWorld = 0, s_clientLoad = 0;
MpWorldLink s_clientBoundWorld;
std::atomic<bool> s_localActorReady{ false };
MpWorldLink s_readySent;
ms_t s_readySentAt = 0;

// всё ниже — под s_mx
bool s_steamOk = false;
uint64_t s_me = 0;
std::string s_name;
int s_skin = 0, s_myChar = 1;  // s_myChar — мой персонаж в выживании 1..9
std::atomic<int> s_avatar{ AV_ALIEN };
// хост
std::vector<Member> s_members;
std::vector<MpBan> s_bans;
std::string s_lobbyLevel;                        // уровень хоста сейчас (короткое имя); у клиента — из LOBBY
int s_lobbyMode = 0, s_lobbyDiff = 2;            // что запускать и сложность (у клиента — из LOBBY)
std::string s_lobbyMap;                          // выживание: id карты
int s_lobbyChar = 1;                             // выживание: персонаж 1..9
int s_lobbyMission = 6;                          // миссия кампании 1..19
int s_startMission = 6;
bool s_roundEnteredLevel = false;  // s_mx; survives loading between levels
uint32_t s_myMissions = 0;                       // бит n — есть своё сохранение миссии n (MSSVnn.ais)
ms_t s_missionsAt = 0;
MpCheckpoint::Download s_checkpointDownload;
std::vector<uint8_t> s_checkpointReady;
std::atomic<bool> s_checkpointInstalling{ false };
ms_t s_checkpointRetryAt = 0, s_checkpointUntil = 0;
uint8_t s_lobbyRoles = 0xF;                      // какие роли есть на уровнях режима (бит 1 << MpAvatar)
std::string s_rolesKey;                          // для чего посчитаны (режим, миссия, карта)
std::string s_startMap;                          // что запускать (главный поток)
int s_startChar = 1;
uint8_t s_startGen = 0, s_myGen = 0;             // номер «Начать» у хоста / какой старт клиент уже выполнил
int s_startReq = -1, s_startDiff = 2;            // запустить режим (главный поток); -1 — нечего
ms_t s_startAt = 0;                              // когда запустили — проверить, что уровень пошёл
bool s_lobbyDirty = false;                       // разослать LOBBY сейчас
ms_t s_lobbySentAt = 0, s_pingAt = 0;
std::vector<std::pair<uint64_t, int>> s_kickQ;   // кого выгнать (и почему) — шлёт сетевой поток
std::vector<uint64_t> s_acceptQ;                 // чьи сессии принять (главный поток просит, сеть принимает)
std::vector<WAlienAct> s_localAlienEvents;
// клиент
uint64_t s_peer = 0;                             // хост
std::string s_hostName;
std::vector<MpMember> s_lobbyView;               // кто в лобби (как прислал хост)
int s_pingMs = -1;
ms_t s_lastRecv = 0, s_lastHello = 0, s_connectAt = 0;
bool s_helloNow = false;
int s_helloSent = 0;
uint64_t s_byeTo = 0;                            // выйти из лобби — сеть шлёт BYE
// уровни: свой (читает сетевой поток раз в секунду); короткие имена, пусто — меню / загрузка
std::string s_myLevel;
int s_myGameState = 0;
ms_t s_myLevelAt = 0, s_levelSince = 0;          // когда стали на текущий уровень
std::atomic<bool> s_avatarDone{ false };         // клиенту уже отдали управление выбранным персонажем на этом уровне
ms_t s_avatarTryAt = 0, s_alienAvatarRetryAt = 0, s_avatarSaidAt = 0;
// общее
int s_selfTest = 0;
uint32_t s_selfNonce = 0;
ms_t s_selfAt = 0, s_lastStateLog = 0, s_lastFriends = 0, s_bodyAt = 0;
std::string s_identSent;                         // какое «кем играю» уже отдали puppet.cpp
// персонажи выживания (Character1..9) — как их зовут модели и сущности игры (puppet.cpp ищет того же в третьем лице)
const char* const kCharIdent[kMpCharCount] = { "AMANDA", "AXEL", "DALLAS", "RIPLEY", "HUGHES", "LINGARD", "PARKER", "RANSOME", "RICARDO" };
bool s_selfReq = false;
std::unordered_set<uint64_t> s_seenFrom;         // от кого уже был пакет (первый — в лог)
std::vector<MpFriend> s_friendList;              // друзья, которые сейчас в Alien: Isolation
std::string s_statusRu, s_statusEn;
uint32_t s_sent = 0, s_recv = 0, s_replayed = 0, s_suppressed = 0, s_captured = 0, s_missed = 0;
std::vector<JEntry> s_jr;                        // журнал: новые сверху
std::vector<QItem> s_sendQ;                      // хост: ждут отправки (через kSendDelayMs)
std::vector<WTrig> s_forgetQ;                    // хост: стали шумными после отправки — клиентам «забыть»
std::unordered_map<K3, Rate, K3H> s_rate;        // частота каждого ключа: шумные не шлём
std::unordered_set<K3, K3H> s_sentKeys;          // хост: что уже ушло клиентам
uint32_t s_filtered = 0, s_noisyKeys = 0;
std::deque<Replay> s_replayQ;                    // повторить в потоке игры
MpWorldSync::Journal s_worldFacts;
std::vector<MpWorldSync::Fact> s_localFacts, s_worldReports;
std::deque<MpWorldSync::Entry> s_worldRequests;
std::atomic<bool> s_worldWork{false};
ms_t s_worldSendAt = 0, s_clientWorldReportAt = 0;
thread_local bool s_applyingWorldFact = false;
bool s_nativeDoorSync = false;
std::unordered_set<K3, K3H> s_hostKeys;          // клиент: выходы, которые ведёт хост — свои такие глушим
std::atomic<uint32_t> s_ecxOdd{ 0 };             // вызовов, где this != IfaceOf(сущность) (ожидаем 0)
std::unordered_map<uint64_t, uint32_t> s_stat;   // (VA vtable << 32 | выход) -> сколько раз (журнал включён): кто шумит
std::atomic<bool> s_saveReq{ false };

constexpr size_t kJournal = 48, kSendCap = 8192, kReplayCap = 4096;
int s_verifyLeft = 20;  // первые пойманные выходы: проверить ручку туда-обратно (find_entity даёт ту же сущность?)

// постоянный лог мультиплеера: AlienModUI.mp.log рядом с модом, только дописывается (основной лог перезаписывается при
// каждом внедрении — 01.10.2026 так потерялась неудачная попытка подключиться). Больше 2 МБ — в .mp.prev.log.
SRWLOCK s_logMx = SRWLOCK_INIT;
void WriteMpLog(const std::wstring& base, const wchar_t* name, const wchar_t* previous, const char* line, DWORD size) {
  const std::wstring file = base + name;
  WIN32_FILE_ATTRIBUTE_DATA attrs;
  if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &attrs) && attrs.nFileSizeLow > (2u << 20))
    MoveFileExW(file.c_str(), (base + previous).c_str(), MOVEFILE_REPLACE_EXISTING);
  const HANDLE handle = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return;
  DWORD written;
  WriteFile(handle, line, size, &written, nullptr);
  CloseHandle(handle);
}
void MpLog(const char* fmt, ...) {
  char msg[512];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  Log("mp: %s", msg);
  SYSTEMTIME t;
  GetLocalTime(&t);
  char line[600];
  const int n = std::snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d.%03d  %s\r\n", t.wYear, t.wMonth, t.wDay, t.wHour,
                              t.wMinute, t.wSecond, t.wMilliseconds, msg);
  const DWORD size = DWORD(std::clamp(n, 0, int(sizeof line) - 1));
  const std::wstring base = ModBase();
  AcquireSRWLockExclusive(&s_logMx);
  WriteMpLog(base, L".mp.log", L".mp.prev.log", line, size);
  if (s_role == MP_HOST && (s_lobbyOpen || std::strcmp(msg, "LOBBY CLOSED") == 0))
    WriteMpLog(base, L".server.log", L".server.prev.log", line, size);
  ReleaseSRWLockExclusive(&s_logMx);
}

}  // namespace
void MpNote(const char* fmt, ...) {  // puppet.cpp: строка в AlienModUI.mp.log (без s_mx)
  char msg[512];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  MpLog("%s", msg);
}
namespace {

void Status(const char* ru, const char* en, const char* arg = "") {  // под s_mx; ru/en — с одним %s
  char b[256];
  std::snprintf(b, sizeof b, ru, arg);
  s_statusRu = b;
  std::snprintf(b, sizeof b, en, arg);
  s_statusEn = b;
  MpLog("%s", b);
  ApiEvent(AMEVT_MP_STATE_CHANGE, uint32_t(s_role.load()), uint32_t(s_state.load()), 0, 0, b);
}
void Status(const char* ru, const char* en, int arg) {  // под s_mx; ru/en — с одним %d (номер миссии)
  char b[256];
  std::snprintf(b, sizeof b, ru, arg);
  s_statusRu = b;
  std::snprintf(b, sizeof b, en, arg);
  s_statusEn = b;
  MpLog("%s", b);
  ApiEvent(AMEVT_MP_STATE_CHANGE, uint32_t(s_role.load()), uint32_t(s_state.load()), 0, 0, b);
}
const char* RoleStr(int r) { return r == MP_HOST ? "host" : r == MP_CLIENT ? "client" : "no role"; }
std::string IdStr(uint64_t id) {
  char b[24];
  std::snprintf(b, sizeof b, "%llu", static_cast<unsigned long long>(id));
  return b;
}
uint64_t NextWorldToken() {  // s_mx
  static uint64_t token = (GetTickCount64() << 24) | (uint64_t(GetCurrentProcessId()) << 8);
  return ++token;
}

void ResetWorldTrafficLocked() {
  s_settled = false;
  PupCaptureHostAlien(false);
  PupCaptureNpcs(false);
  s_replayQ.clear();
  s_replayN = 0;
  s_worldFacts = {};
  s_localFacts.clear();
  s_worldReports.clear();
  s_worldRequests.clear();
  s_worldWork = false;
  s_worldSendAt = s_clientWorldReportAt = 0;
  s_sendQ.clear();
  s_forgetQ.clear();
  s_hostKeys.clear();
  s_sentKeys.clear();
  s_rate.clear();
  s_localAlienEvents.clear();
}

void InvalidateLocalWorldLocked() {
  s_localActorReady = false;
  s_avatarDone = false;
  if (s_role == MP_HOST) {
    s_hostWorld = NextWorldToken();
    s_lobbyLevel.clear();
    s_lobbyDirty = true;
  } else if (s_role == MP_CLIENT) {
    s_clientLoad = NextWorldToken();
  }
  ResetWorldTrafficLocked();
}

void LeaveLobbyLocked(const char* reason) {
  if (s_role == MP_HOST) {
    for (const Member& member : s_members) s_kickQ.push_back({member.id, KICK_CLOSED});
    s_members.clear();
    s_memberCount = 0;
  } else if (s_role == MP_CLIENT && s_state != MPS_IDLE) {
    s_byeTo = s_peer;
  }
  s_lobbyOpen = false;
  s_state = MPS_IDLE;
  s_started = false;
  s_roundEnteredLevel = false;
  s_startReq = -1;
  s_startAt = 0;
  s_inviteTo = 0;
  s_lobbyLevel.clear();
  s_lobbyView.clear();
  s_pingMs = -1;
  s_clientBoundWorld = {};
  s_readySent = {};
  s_checkpointDownload.Reset();
  s_checkpointReady.clear();
  s_checkpointRetryAt = 0;
  InvalidateLocalWorldLocked();
  PupSetActive(false, s_avatar);
  PupClear(reason);
}

uint64_t ParseId(const char* s) {  // MpParseId  // SteamID64, ссылка на профиль или код друга (ID аккаунта)
  uint64_t best = 0;
  size_t bestLen = 0;
  for (const char* p = s; *p;) {
    if (*p < '0' || *p > '9') { p++; continue; }
    uint64_t v = 0;
    size_t n = 0;
    for (; *p >= '0' && *p <= '9'; p++, n++) v = v * 10 + uint64_t(*p - '0');
    if (n > bestLen) best = v, bestLen = n;
  }
  if (!bestLen) return 0;
  if (best < (1ull << 32)) best += kSteamId0;  // код друга в Steam — это ID аккаунта
  return (best >> 56) == 1 && ((best >> 52) & 0xF) == 1 ? best : 0;
}

bool BannedLocked(uint64_t id) {
  for (const MpBan& b : s_bans)
    if (b.id == id) return true;
  return false;
}
Member* MemberLocked(uint64_t id) {
  for (Member& m : s_members)
    if (m.id == id) return &m;
  return nullptr;
}

// ---------------- настройки ----------------
std::wstring Ini() { return ModBase() + L".ini"; }
void SaveCfg() {  // вне s_mx
  const std::wstring f = Ini();
  wchar_t b[64];
  swprintf(b, 64, L"%d", s_role.load());
  WritePrivateProfileStringW(L"mp", L"role", b, f.c_str());
  int skin, av;
  uint64_t peer;
  std::wstring bans;
  {
    Lk l;
    skin = s_skin, peer = s_peer, av = s_avatar;
    for (const MpBan& x : s_bans) {
      swprintf(b, 64, L"%s%llu", bans.empty() ? L"" : L",", static_cast<unsigned long long>(x.id));
      bans += b;
    }
  }
  swprintf(b, 64, L"%d", skin);
  WritePrivateProfileStringW(L"mp", L"skin", b, f.c_str());
  swprintf(b, 64, L"%llu", static_cast<unsigned long long>(peer));
  WritePrivateProfileStringW(L"mp", L"peer", b, f.c_str());
  swprintf(b, 64, L"%d", av);
  WritePrivateProfileStringW(L"mp", L"avatar3", b, f.c_str());
  {
    int chr;
    {
      Lk l;
      chr = s_myChar;
    }
    swprintf(b, 64, L"%d", chr);
    WritePrivateProfileStringW(L"mp", L"my_char", b, f.c_str());
  }
  WritePrivateProfileStringW(L"mp", L"bans", bans.c_str(), f.c_str());
  WritePrivateProfileStringW(L"mp", L"tap", s_tap ? L"1" : L"0", f.c_str());
  WritePrivateProfileStringW(L"mp", L"suppress2", s_suppress ? L"1" : L"0", f.c_str());
  WritePrivateProfileStringW(L"mp", L"game_menu", s_gameMenu ? L"1" : L"0", f.c_str());
  swprintf(b, 64, L"%d", PupHumanBody());
  WritePrivateProfileStringW(L"mp", L"human_body", b, f.c_str());
}
void LoadCfg() {
  const std::wstring f = Ini();
  s_role = std::clamp(int(GetPrivateProfileIntW(L"mp", L"role", MP_OFF, f.c_str())), 0, 2);
  s_tap = GetPrivateProfileIntW(L"mp", L"tap", 0, f.c_str()) != 0;
  s_suppress = GetPrivateProfileIntW(L"mp", L"suppress2", 0, f.c_str()) != 0;  // по умолчанию выкл (см. s_settled)
  s_gameMenu = GetPrivateProfileIntW(L"mp", L"game_menu", 1, f.c_str()) != 0;
  s_mpDisabled = GetPrivateProfileIntW(L"mp", L"enabled", 1, f.c_str()) == 0;
  if (s_mpDisabled) s_role = MP_OFF;
  PupSetHumanBody(int(GetPrivateProfileIntW(L"mp", L"human_body", PB_AUTO, f.c_str())));
  wchar_t b[32] = {}, bans[2048] = {};
  GetPrivateProfileStringW(L"mp", L"peer", L"", b, 32, f.c_str());
  GetPrivateProfileStringW(L"mp", L"bans", L"", bans, 2048, f.c_str());
  Lk l;
  s_skin = std::clamp(int(GetPrivateProfileIntW(L"mp", L"skin", 0, f.c_str())), 0, kMpSkinCount - 1);
  PupPreferSamuels(s_skin == MP_SKIN_SAMUELS);
  s_peer = wcstoull(b, nullptr, 10);
  s_avatar = std::clamp(int(GetPrivateProfileIntW(L"mp", L"avatar3", AV_ALIEN, f.c_str())), 0, AV_COUNT - 1);
  s_myChar = std::clamp(int(GetPrivateProfileIntW(L"mp", L"my_char", 1, f.c_str())), 1, kMpCharCount);
  for (wchar_t* p = bans; *p;) {
    wchar_t* e = nullptr;
    const uint64_t id = wcstoull(p, &e, 10);
    if (id) s_bans.push_back({ id, std::string() });
    if (!e || e == p) break;
    p = *e ? e + 1 : e;
  }
}

// ---------------- Steam: интерфейсы, свой ID, обратный вызов «к тебе стучатся» ----------------
// CCallbackBase из steam_api.h: { vtable, uint8 флаги, int номер }. Порядок методов сверен с колбэками самой игры
// (vtable 0x013E94AC): [0] Run(param, ioFailure, apiCall) ret 0x10, [1] Run(param) ret 4, [2] GetCallbackSizeBytes.
struct CbObj { const void* const* vt; uint8_t flags; int id; };
void OnSessionRequest(uint64_t from) {  // поток игры (SteamAPI_RunCallbacks); только s_mx
  Lk l;
  if (!l.owned || s_mpDisabled.load()) return;
  const int role = s_role;
  if (role == MP_HOST) {  // принимаем всех: забаненному и при закрытом лобби ответим отказом (KICK), а не молчанием
    MpLog("Steam: %llu wants into the lobby — accepting%s", static_cast<unsigned long long>(from),
          BannedLocked(from) ? " (banned: will be told so)" : !s_lobbyOpen ? " (lobby closed: will be told so)" : "");
    s_acceptQ.push_back(from);
  } else if (role == MP_CLIENT && from == s_peer && s_state != MPS_IDLE) {
    s_acceptQ.push_back(from);
  } else {
    MpLog("Steam: session request from %llu ignored (not hosting)", static_cast<unsigned long long>(from));
  }
}
std::atomic<bool> s_cbDead{ false };  // мод отцеплен, а снять обратный вызов не успели — он просто молчит
void __thiscall CbRunIo(CbObj*, void* p, bool, uint64_t) { if (p && !s_cbDead) OnSessionRequest(*static_cast<uint64_t*>(p)); }
void __thiscall CbRun(CbObj*, void* p) { if (p && !s_cbDead) OnSessionRequest(*static_cast<uint64_t*>(p)); }
int __thiscall CbSize(CbObj*) { return 8; }
const void* const kCbVt[3] = { reinterpret_cast<const void*>(&CbRunIo), reinterpret_cast<const void*>(&CbRun),
                               reinterpret_cast<const void*>(&CbSize) };
CbObj s_cb{ kCbVt, 0, kCbSessionRequest };
struct InviteJoin { uint64_t friendId; char connect[256]; };
static_assert(sizeof(InviteJoin) == 264);
std::string InviteCommand() { return "+gagens_playable_alien_" + std::to_string(kVer); }
void __thiscall InviteJoinRun(CbObj*, void* p) {
  if (!p || s_cbDead || s_mpDisabled) return;
  const auto& invite = *static_cast<const InviteJoin*>(p);
  const auto command = InviteCommand();
  if ((invite.friendId >> 32) == (kSteamId0 >> 32) &&
      std::memcmp(invite.connect, command.c_str(), command.size() + 1) == 0) {
    MpCmd(MPA_CONNECT, 0, invite.friendId);
  }
}
void __thiscall InviteJoinRunIo(CbObj* cb, void* p, bool failed, uint64_t) {
  if (!failed) InviteJoinRun(cb, p);
}
int __thiscall InviteJoinSize(CbObj*) { return sizeof(InviteJoin); }
const void* const kInviteJoinVt[] = { reinterpret_cast<const void*>(&InviteJoinRunIo), reinterpret_cast<const void*>(&InviteJoinRun),
                                     reinterpret_cast<const void*>(&InviteJoinSize) };
CbObj s_inviteJoinCb{ kInviteJoinVt, 0, kCbInviteJoin };
std::atomic<bool> s_cbReg{ false }, s_unregReq{ false }, s_unregDone{ false };

bool SteamFind() {  // сетевой поток
  if (s_net) return true;
  static ms_t nextTry = 0;
  if (NowMs() < nextTry) return false;
  nextTry = NowMs() + 2000;
  HMODULE dll = GetModuleHandleA("steam_api.dll");
  if (!dll) return false;
  auto get = [&](const char* n) -> addr {
    auto f = reinterpret_cast<SteamGetFn>(reinterpret_cast<void*>(GetProcAddress(dll, n)));
    return f ? f() : 0;
  };
  const addr net = get("SteamNetworking"), user = get("SteamUser"), fr = get("SteamFriends");
  if (!net || !user) return false;
  uint64_t me = 0;
  VSlot<GetSteamIdFn>(user, 2)(user, &me);
  // запасной путь и сверка: ID аккаунта из реестра (Steam пишет его для запущенной игры)
  DWORD acc = 0, sz = sizeof acc;
  RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"ActiveUser", RRF_RT_REG_DWORD, nullptr, &acc, &sz);
  const uint64_t regId = acc ? kSteamId0 + acc : 0;
  if ((me >> 56) != 1 && regId) {
    MpLog("ISteamUser::GetSteamID gave %016llX — taking the registry account %llu", static_cast<unsigned long long>(me),
          static_cast<unsigned long long>(regId));
    me = regId;
  } else if (regId && regId != me) {
    MpLog("SteamID %llu differs from the registry %llu", static_cast<unsigned long long>(me), static_cast<unsigned long long>(regId));
  }
  const char* nm = fr ? VSlot<PersonaNameFn>(fr, 0)(fr) : nullptr;
  std::string name = nm ? std::string(nm).substr(0, 63) : std::string();
  VSlot<RelayFn>(net, NET_RELAY)(net, true);  // через серверы Valve, если напрямую не пробиться (NAT)
  s_steamDll = dll;  // обратный вызов зарегистрирует главный поток игры (OnRunCallbacks)
  s_net = net, s_user = user, s_friends = fr;
  Lk l;
  s_steamOk = true;
  s_me = me;
  s_name = name;
  MpLog("=== Steam ok — %s, SteamID %llu", name.c_str(), static_cast<unsigned long long>(me));
  return true;
}

bool WorldTraffic(uint8_t type) {
  return type == W_STATE || type == W_AI_ALIEN || type == W_NPC || type == W_TRIG || type == W_FORGET ||
      type == W_ACT || type == W_RETREAT || type == W_WORLD_STATE;
}

bool LocalWorldReadyLocked() {
  return s_started && s_localActorReady && s_hostWorld && !s_myLevel.empty() &&
         _stricmp(s_myLevel.c_str(), s_lobbyLevel.c_str()) == 0;
}

bool AlienAssignedLocked() {
  if (s_avatar == AV_ALIEN) return true;
  const auto playsAlien = [](const auto& member) { return member.avatar == AV_ALIEN; };
  if (s_role == MP_HOST) return std::any_of(s_members.begin(), s_members.end(), playsAlien);
  return std::any_of(s_lobbyView.begin(), s_lobbyView.end(), playsAlien);
}

bool ReplayWorldTriggersLocked() {
  // These levels have stalled in native world processing on clients while
  // replaying host events. Keep player replication active during diagnosis.
  return _stricmp(s_myLevel.c_str(), "ENG_TowPlatform") != 0 &&
         _stricmp(s_myLevel.c_str(), "BSP_Torrens") != 0 &&
         _stricmp(s_myLevel.c_str(), "HAB_Airport") != 0;
}

MpWorldLink ClientWorldLocked() {
  const MpWorldLink next{ s_hostWorld, s_clientLoad };
  if (!LocalWorldReadyLocked() || !MpWorldCanBind(s_clientBoundWorld, next)) return {};
  return next;
}

MpWorldLink LinkForPeerLocked(uint64_t peer) {
  if (!LocalWorldReadyLocked()) return {};
  if (s_role == MP_HOST && s_lobbyOpen) {
    const Member* member = MemberLocked(peer);
    if (member && member->world.world == s_hostWorld) return member->world;
  } else if (s_role == MP_CLIENT && s_state == MPS_CONNECTED && peer == s_peer) {
    return ClientWorldLocked();
  }
  return {};
}

bool Send(uint64_t to, uint8_t type, const void* body, size_t n, int sendType, int chan = kChan,
          MpWorldLink world = {}) {  // вне s_mx; игровые пакеты привязаны к снимку мира
  if (!s_net || !to) return false;
  const bool gameplay = WorldTraffic(type);
  if (gameplay && !world) return false;
  const size_t prefix = gameplay ? sizeof world : 0;
  static_assert(sizeof(WHdr) == kMpEnvelopeBytes);
  if (sendType == P2P_UNRELIABLE && sizeof(WHdr) + prefix + n > kMpUnreliableLimit) return false;
  std::vector<uint8_t> b(sizeof(WHdr) + prefix + n);
  WHdr h{ kMagic, kVer, type, uint16_t(type == W_TRIG || type == W_FORGET ? n / sizeof(WTrig) : n) };
  memcpy(b.data(), &h, sizeof h);
  if (prefix) memcpy(b.data() + sizeof h, &world, prefix);
  if (n) memcpy(b.data() + sizeof h + prefix, body, n);
  return VSlot<SendP2PFn>(s_net, NET_SEND)(s_net, to, b.data(), uint32_t(b.size()), sendType, chan);
}
// клиент -> хост: «я тут» (персонаж, облик, какие миссии есть, имя)
void SendHello(uint64_t to) {
  std::string name;
  uint8_t skin, avatar, chr;
  uint32_t missions;
  int nth;
  {
    Lk l;
    name = s_name.substr(0, 63), skin = uint8_t(s_skin), avatar = uint8_t(s_avatar), missions = s_myMissions, chr = uint8_t(s_myChar);
    nth = ++s_helloSent;
  }
  std::vector<uint8_t> b{ avatar, skin, chr };
  for (int i = 0; i < 4; i++) b.push_back(uint8_t(missions >> (8 * i)));
  b.insert(b.end(), name.begin(), name.end());
  const bool ok = Send(to, W_HELLO, b.data(), b.size(), P2P_RELIABLE);
  if (nth <= 3 || !ok) MpLog("HELLO #%d -> host %llu: %s", nth, static_cast<unsigned long long>(to), ok ? "sent" : "SendP2PPacket returned false");
}
// хост -> клиенты: состояние лобби — идёт ли игра, карта, все (первым — хост)
std::vector<uint8_t> LobbyPacketLocked() {
  std::vector<uint8_t> b;
  b.push_back(s_started ? 1 : 0);
  b.push_back(s_startGen);
  b.push_back(uint8_t(s_lobbyMode));
  b.push_back(uint8_t(s_lobbyDiff));
  b.push_back(uint8_t(s_lobbyChar));
  b.push_back(uint8_t(s_lobbyMission));
  b.push_back(s_lobbyRoles);
  for (int i = 0; i < 8; ++i) b.push_back(uint8_t(s_hostWorld >> (8 * i)));
  const std::string map = s_lobbyMap.substr(0, 40);
  b.push_back(uint8_t(map.size()));
  b.insert(b.end(), map.begin(), map.end());
  const std::string lvl = s_lobbyLevel.substr(0, 120);
  b.push_back(uint8_t(lvl.size()));
  b.insert(b.end(), lvl.begin(), lvl.end());
  b.push_back(uint8_t(s_members.size() + 1));
  auto put = [&](uint64_t id, int avatar, int chr, int skin, const std::string& nm) {
    for (int i = 0; i < 8; i++) b.push_back(uint8_t(id >> (8 * i)));
    b.push_back(uint8_t(avatar));
    // Survivor character IDs keep their original wire value.
    const bool named = (avatar & 0x7f) == AV_HUMAN && MpCampaignMode(s_lobbyMode) && MpNamedCampaignSkin(skin);
    b.push_back(uint8_t(chr | (named ? skin << 4 : 0)));
    const std::string n = nm.substr(0, 63);
    b.push_back(uint8_t(n.size()));
    b.insert(b.end(), n.begin(), n.end());
  };
  put(s_me, 0x80 | s_avatar, s_myChar, s_skin, s_name);  // первый — хост (бит 0x80)
  for (const Member& m : s_members) put(m.id, m.avatar, m.chr, m.skin, m.name);
  return b;
}

// ---------------- сохранения миссий ----------------
void MissionFilename(char (&name)[16], int mission) {
  std::snprintf(name, sizeof name, "MSSV%02d.ais", mission);
}

addr MissionStorage() {
  if (!s_steamDll) return 0;
  const auto storage = reinterpret_cast<SteamGetFn>(reinterpret_cast<void*>(GetProcAddress(s_steamDll, "SteamRemoteStorage")));
  return storage ? storage() : 0;
}

bool MissionExists(addr storage, const char* name) {
  // The Steam Remote Storage v012 interface used by AI.exe.
  using ExistsFn = bool(__thiscall*)(addr, const char*);
  return storage && VSlot<ExistsFn>(storage, 10)(storage, name);
}

bool InstallMissionCheckpoint(int mission, const std::vector<uint8_t>& bytes) {
  if (!MpCheckpoint::Valid(bytes.data(), bytes.size(), unsigned(mission))) return false;
  char name[16];
  MissionFilename(name, mission);
  const addr storage = MissionStorage();
  if (!storage) return false;
  if (MissionExists(storage, name)) return true;
  using WriteFn = bool(__thiscall*)(addr, const char*, const void*, int32_t);
  return VSlot<WriteFn>(storage, 0)(storage, name, bytes.data(), int32_t(bytes.size())) && MissionExists(storage, name);
}

void SendMissionCheckpoint(uint64_t to, MpCheckpoint::Request request) {
  char name[16];
  MissionFilename(name, request.mission);
  const addr storage = MissionStorage();
  std::vector<uint8_t> bytes(MpCheckpoint::kSize);
  using ReadFn = int32_t(__thiscall*)(addr, const char*, void*, int32_t);
  const int32_t got = storage ? VSlot<ReadFn>(storage, 1)(storage, name, bytes.data(), int32_t(bytes.size())) : 0;
  if (got != int32_t(bytes.size()) || !MpCheckpoint::Valid(bytes.data(), bytes.size(), request.mission)) {
    const MpCheckpoint::Part part{ request, MpCheckpoint::kUnavailable };
    Send(to, W_MISSION_PART, &part, sizeof part, P2P_RELIABLE);
    MpLog("mission transfer: %s is unavailable or invalid", name);
    return;
  }
  std::vector<uint8_t> packet(sizeof(MpCheckpoint::Part) + MpCheckpoint::kChunk);
  for (uint8_t i = 0; i < MpCheckpoint::kParts; ++i) {
    const MpCheckpoint::Part part{ request, i };
    memcpy(packet.data(), &part, sizeof part);
    memcpy(packet.data() + sizeof part, bytes.data() + size_t(i) * MpCheckpoint::kChunk, MpCheckpoint::kChunk);
    if (!Send(to, W_MISSION_PART, packet.data(), packet.size(), P2P_RELIABLE)) return;
  }
  MpLog("mission transfer: sent %s to %llu", name, static_cast<unsigned long long>(to));
}

// какие MSSVnn.ais (начало миссии n — так их грузит меню игры «Загрузить -> миссия») есть в папке Steam Cloud игры:
// <Steam>\userdata\<ID аккаунта>\214490\remote. Сетевой поток, без s_mx
uint32_t ScanMissions(uint64_t me) {
  wchar_t steam[MAX_PATH] = {};
  HKEY k;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
  DWORD type = 0, sz = sizeof steam - sizeof(wchar_t);
  const LONG r = RegQueryValueExW(k, L"SteamPath", nullptr, &type, reinterpret_cast<BYTE*>(steam), &sz);
  RegCloseKey(k);
  if (r != ERROR_SUCCESS || type != REG_SZ || !steam[0]) return 0;
  uint32_t mask = 0;
  for (int n = 1; n <= kMpMissionCount; n++) {
    wchar_t f[MAX_PATH + 96];
    swprintf(f, sizeof f / sizeof f[0], L"%ls\\userdata\\%u\\214490\\remote\\MSSV%02d.ais", steam, unsigned(me & 0xFFFFFFFFu), n);
    if (GetFileAttributesW(f) != INVALID_FILE_ATTRIBUTES) mask |= 1u << n;
  }
  return mask;
}

// ---------------- какие роли есть в режиме ----------------
// по моделям персонажей уровня (ENV\PRODUCTION\<уровень>\RENDERABLE\MODELS_LEVEL.BIN: "..\CHARACTERS\ALIEN\model0.cs2"
// и т. п.): модель есть — персонаж на уровне бывает. Миссия идёт на нескольких уровнях (как в «Уровнях» мода) —
// объединяем. Сетевой поток, файлы — с кешем
const char* const kMissionLevels[kMpMissionCount] = {
  "BSP_Torrens", "HAB_Airport", "HAB_Airport|Tech_Hub", "Tech_Hub|Tech_Comms", "Tech_Hub|Tech_Comms",
  "Tech_Hub|SCI_Hub|SCI_HospitalUpper|SCI_HospitalLower", "SCI_AndroidLab", "SCI_Hub|HAB_ShoppingCentre",
  "BSP_LV426_Pt01|BSP_LV426_Pt02", "Tech_Hub|HAB_ShoppingCentre|Tech_RnD|Tech_RnD_HzdLab", "HAB_Airport|HAB_ShoppingCentre",
  "SCI_Hub|SCI_AndroidLab", "Tech_MuthrCore", "SCI_Hub|ENG_ReactorCore|ENG_Alien_Nest", "SCI_Hub|SCI_HospitalLower|Solace",
  "Tech_Comms", "HAB_Airport|HAB_CorporatePent", "ENG_TowPlatform", "BSP_Torrens" };
uint8_t LevelRoles(const std::string& level) {
  static std::unordered_map<std::string, uint8_t> cache;
  const auto it = cache.find(level);
  if (it != cache.end()) return it->second;
  char exe[MAX_PATH];
  GetModuleFileNameA(nullptr, exe, MAX_PATH);
  std::string path(exe);
  path = path.substr(0, path.find_last_of("\\/") + 1) + "DATA\\ENV\\PRODUCTION\\" + level + "\\RENDERABLE\\MODELS_LEVEL.BIN";
  uint8_t mask = 0xF;  // нет файла — не ограничиваем
  if (FILE* f = std::fopen(path.c_str(), "rb")) {
    std::string d;
    char buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) d.append(buf, n);
    std::fclose(f);
    for (char& c : d) c = char(c >= 'a' && c <= 'z' ? c - 32 : c);
    mask = 1u << AV_HUMAN;
    if (d.find("\\CHARACTERS\\ALIEN\\") != std::string::npos) mask |= 1u << AV_ALIEN;
    if (d.find("\\CHARACTERS\\ANDROID") != std::string::npos) mask |= 1u << AV_ANDROID;
    if (d.find("\\CHARACTERS\\FACEHUGGER\\") != std::string::npos) mask |= 1u << AV_FACEHUGGER;
  }
  cache[level] = mask;
  return mask;
}
uint8_t ModeRoles(int mode, int mission, const std::string& mapLevel) {
  std::string levels;
  if (mode == MPM_MISSION) levels = kMissionLevels[std::clamp(mission, 1, kMpMissionCount) - 1];
  else if (mode == MPM_CAMPAIGN) levels = kMissionLevels[0];
  else if (mode == MPM_RIPLEY) levels = "DLC\\BSPNostromo_Ripley";
  else if (mode == MPM_TWOTEAMS) levels = "DLC\\BSPNostromo_TwoTeams";
  else levels = _strnicmp(mapLevel.c_str(), "Production\\", 11) == 0 ? mapLevel.substr(11) : mapLevel;
  if (levels.empty()) return 0xF;
  uint8_t m = 1u << AV_HUMAN;
  size_t p = 0;
  while (p <= levels.size()) {
    const size_t q = levels.find('|', p);
    m |= LevelRoles(levels.substr(p, q == std::string::npos ? std::string::npos : q - p));
    if (q == std::string::npos) break;
    p = q + 1;
  }
  return m;
}

// ---------------- уровень ----------------
std::string ShortLevel(const std::string& n) { return _strnicmp(n.c_str(), "Production\\", 11) == 0 ? n.substr(11) : n; }
// клиент: хост нажал «Начать» (новый номер старта) — запустить тот же режим у себя (под s_mx). Запуск — родным путём
// игры (как пункты меню «DLC» / «Выживание»): уровень через менеджер уровней из главного меню вешал игру, а на уровне
// сущности не спавнились (01.10.2026)
void FollowLocked(ms_t now) {
  if (s_role != MP_CLIENT || s_state != MPS_CONNECTED || !s_started || s_startGen == s_myGen) return;
  s_myGen = s_startGen;
  s_roundEnteredLevel = false;
  s_startReq = s_lobbyMode, s_startDiff = s_lobbyDiff, s_startMap = s_lobbyMap, s_startChar = s_myChar, s_startAt = now;
  s_startMission = s_lobbyMission;
  s_checkpointDownload.Reset();
  s_checkpointReady.clear();
  s_checkpointRetryAt = 0;
  s_checkpointUntil = now + 45000;
  s_avatarDone = false;
  Status("хост начал: %s — запускаю", "the host started: %s — launching", MpModeName(s_lobbyMode));
}
// свой уровень — раз в секунду (сетевой поток; чтение памяти игры — вне замка)
void MyLevelTick(ms_t now) {
  if (now - s_myLevelAt < 1000) return;
  s_myLevelAt = now;
  int st = 0;
  std::string lvl;
  Safe([&] {
    const addr g0 = rp(VA(va::GameGlobals));
    const addr game = g0 ? rp(g0 + 0x48) : 0;
    st = game ? rd<int>(game + 8) : 0;
  });
  lvl = ShortLevel(LevelCurrentName());
  const bool inLevel = (st == 4 || st == 5) && !lvl.empty() && _stricmp(lvl.c_str(), "Frontend") != 0;
  DiagnosticLevel(st, lvl.c_str(), inLevel);
  if (!inLevel) lvl.clear();
  Lk l;
  if (!l.owned) return;
  s_myGameState = st;
  if (s_started && (s_role == MP_HOST ? s_lobbyOpen.load() : s_role == MP_CLIENT && s_state == MPS_CONNECTED)) {
    if (inLevel && s_startReq < 0) s_roundEnteredLevel = true;
    if (st == 2 && s_roundEnteredLevel) {
      LeaveLobbyLocked("returned to main menu");
      Status("лобби завершено при выходе в главное меню", "left the lobby on return to the main menu");
    }
  }
  if (lvl != s_myLevel) {
    if (s_role == MP_CLIENT) s_clientBoundWorld = {};
    if (!s_myLevel.empty() || (s_role == MP_HOST && !lvl.empty())) InvalidateLocalWorldLocked();
    MpLog("my level: %s (game state %d)", lvl.empty() ? "(main menu / loading)" : lvl.c_str(), st);
    s_myLevel = lvl;
    if (!lvl.empty()) s_startAt = 0;  // уровень пошёл — запуск удался
    s_levelSince = now;
    s_settled = false;
  }
  if (s_role == MP_HOST && s_lobbyOpen && s_started && s_localActorReady &&
      !lvl.empty() && _stricmp(lvl.c_str(), s_lobbyLevel.c_str()) != 0) {
    MpLog("host world ready: %s", lvl.c_str());
    s_lobbyLevel = lvl;
    s_lobbyDirty = true;
  }
  // запустили, а через 20 с всё ещё в меню — режим недоступен (нет DLC) или игра не приняла запуск
  const bool waitingForCheckpoint = s_role == MP_CLIENT && s_startReq == MPM_MISSION &&
                                    !(s_myMissions & (1u << s_startMission));
  if (s_startAt && now - s_startAt > 20000 && s_myLevel.empty() && st != 6 && !waitingForCheckpoint) {
    s_startAt = 0;
    Status("игра не начала загрузку: %s", "the game did not begin loading: %s", MpModeName(s_lobbyMode));
  }
  // устоялся ли уровень: стоим на нём kSettleMs, игра не грузится, у клиента — тот же уровень, что у хоста
  bool settled = LocalWorldReadyLocked() && now - s_levelSince >= kSettleMs;
  if (s_role == MP_CLIENT) settled = settled && _stricmp(s_myLevel.c_str(), s_lobbyLevel.c_str()) == 0;
  if (settled != s_settled) {
    s_settled = settled;
    MpLog("world sync %s (level %s)", settled ? "ON" : "off", s_myLevel.empty() ? "-" : s_myLevel.c_str());
    if (settled && s_role == MP_CLIENT && !ReplayWorldTriggersLocked())
      MpLog("world trigger replay disabled on %s; player state remains enabled", s_myLevel.c_str());
  }
  static ms_t lastHostStatus = 0;
  if (s_role == MP_HOST && s_lobbyOpen && now - lastHostStatus >= 5000) {
    lastHostStatus = now;
    MpLog("host status: started=%d mission=%d difficulty=%d game_state=%d level=%s synced=%d players=%u",
          int(s_started.load()), s_lobbyMode == MPM_CAMPAIGN ? 1 : s_lobbyMission, s_lobbyDiff, st,
          s_myLevel.empty() ? "-" : s_myLevel.c_str(), int(settled), unsigned(s_members.size() + 1));
    for (const Member& member : s_members)
      MpLog("peer status: %s (%llu) role=%d save_mask=%05X world_ready=%d ping_ms=%d last_packet_ms=%llu",
            member.name.c_str(), static_cast<unsigned long long>(member.id), member.avatar, unsigned(member.missions),
            int(bool(member.world) && member.world.world == s_hostWorld), member.pingMs,
            static_cast<unsigned long long>(now >= member.lastRecv ? now - member.lastRecv : 0));
  }
  FollowLocked(now);
}

// ---------------- журнал ----------------
void JournalAdd(const WTrig& w, bool remote, const std::string& kind) {  // под s_mx
  const ms_t now = NowMs();
  for (size_t i = 0; i < s_jr.size(); i++) {
    MpTrig& t = s_jr[i].t;
    if (t.ent == w.ent && t.inst == w.inst && t.out == w.out && t.remote == remote) {
      JEntry e = s_jr[i];
      e.t.n++, e.t.at = uint64_t(now), e.t.delay = w.delay;
      s_jr.erase(s_jr.begin() + ptrdiff_t(i));
      s_jr.insert(s_jr.begin(), e);
      return;
    }
  }
  JEntry e{};
  e.t.ent = w.ent, e.t.inst = w.inst, e.t.out = w.out, e.t.delay = w.delay;
  e.t.n = 1, e.t.at = uint64_t(now), e.t.remote = remote, e.t.kind = kind;
  s_jr.insert(s_jr.begin(), e);
  if (s_jr.size() > kJournal) s_jr.pop_back();
}
void QueueReplay(const WTrig& w) {  // под s_mx
  if (s_replayQ.size() >= kReplayCap) return;
  s_replayQ.push_back({ w, NowMs() });
  s_replayN = int(s_replayQ.size());
}

// тип сущности: RTTI у итоговых vtable сущностей в этой сборке нет (только у баз) — показываем VA vtable, она общая у
// сущностей одного типа (имена — по Ghidra)
std::string KindOf(addr vt) {
  char b[24];
  std::snprintf(b, sizeof b, "vt %08X", unsigned(InGame(vt) ? ToVA(vt) : vt));
  return b;
}

// интерфейс сущности (this для CallTriggers): первый подобъект после +0 с диспетчером связей в слоте +0x394
addr IfaceOf(addr ent) {  // читает память игры — под Safe слушателя
  const addr disp = VA(va::LinkDispatch), dispComp = VA(va::LinkDispatchComposite);
  for (addr off = 4; off <= 0x40; off += 4) {
    const addr vt = rp(ent + off);
    if (!InGame(vt)) continue;
    const addr f = rp(vt + 0x394);
    if (f == disp || f == dispComp) return ent + off;
  }
  return 0;
}

constexpr addr kDoorInterface = 0x011e0138, kDoorLock = 0x004e8d10, kDoorUnlock = 0x004e8e10;
constexpr addr kDoorOpen = 0x004e8b00, kDoorClose = 0x004e8c10;
constexpr addr kDoorManager = 0x016f0de8;
constexpr uint32_t kDoorLockedFlag = 0x200;

bool AtAirportPlank(float radius) {
  const addr local = player;
  V3 p{};
  return local && Safe([&] { p = rv3(local + 0x70); }) && std::fabs(p.y - 15.23f) < 2.f &&
      std::hypot(p.x + 111.19f, p.z + 33.85f) < radius;
}

void ObserveWorldFact(const MpWorldSync::Fact& fact) {
  using namespace MpWorldSync;
  if (s_applyingWorldFact || !Valid(fact)) return;
  Lk lock;
  if (!lock.owned || s_myLevel.empty() || !s_started) return;
  if (fact.kind == PlankFall && _stricmp(s_myLevel.c_str(), "HAB_Airport") != 0) return;
  if (s_role == MP_HOST && s_lobbyOpen) {
    if (fact.kind == PlankFall) {
      s_worldRequests.erase(std::remove_if(s_worldRequests.begin(), s_worldRequests.end(), [&](const Entry& entry) {
        return SameTarget(fact, entry.fact);
      }), s_worldRequests.end());
      s_worldWork = !s_worldRequests.empty();
    }
    if (s_worldFacts.Record(fact)) s_worldSendAt = 0;
    return;
  }
  if (s_role != MP_CLIENT || s_state != MPS_CONNECTED) return;
  auto same = [&](const Fact& other) { return SameTarget(fact, other); };
  const auto seen = std::find_if(s_localFacts.begin(), s_localFacts.end(), same);
  auto* remote = s_worldFacts.Find(fact);
  const bool wasLocked = (seen != s_localFacts.end() && seen->kind == DoorLocked) ||
      (remote && remote->fact.kind == DoorLocked);
  if (seen != s_localFacts.end()) *seen = fact;
  else if (s_localFacts.size() < kMaxFacts) s_localFacts.push_back(fact);
  if (remote && remote->fact.kind == fact.kind) {
    remote->applied = true;
  } else if (remote && fact.kind == DoorLocked && remote->fact.kind == DoorUnlocked) {
    remote->applied = false;
    s_worldWork = true;
  }
  const bool report = (fact.kind == PlankFall && !remote) ||
      (fact.kind == DoorUnlocked && wasLocked && (!remote || remote->fact.kind != DoorUnlocked));
  if (report && s_avatar == AV_HUMAN && s_worldReports.size() < kBatch &&
      std::none_of(s_worldReports.begin(), s_worldReports.end(), same)) s_worldReports.push_back(fact);
}

void ObserveDoor(Invocation& inv, MpWorldSync::Kind kind) {
  if (s_mpDisabled || s_applyingWorldFact || !s_started || !inv.ecx) return;
  Safe([&] {
    if (rp(inv.ecx) != VA(kDoorInterface) || !(inv.retval() & 0xff)) return;
    const addr door = inv.ecx - 0x18;
    if (bool(rd<uint32_t>(door + 4) & kDoorLockedFlag) != (kind == MpWorldSync::DoorLocked)) return;
    uint32_t key[2]{};
    Fn<GetEntityHandleFn>(va::GetEntityHandle)(door, key);
    ObserveWorldFact({key[0], key[1], 0, kind});
  });
}

bool ObserveDoorMotion(addr entity, const WTrig& event) {
  using namespace MpWorldSync;
  if (!s_nativeDoorSync || s_applyingWorldFact || rp(entity + 0x18) != VA(kDoorInterface)) return false;
  const Fact motion{event.ent, event.inst, 0, event.out == kDoorOpening ? DoorOpen : DoorClosed};
  if (s_role == MP_CLIENT) {
    ObserveWorldFact(motion);
    return false;
  }
  Lk lock;
  if (!lock.owned || s_role != MP_HOST || !s_lobbyOpen || s_myLevel.empty()) return false;
  const auto* lockState = s_worldFacts.Find({motion.entity, motion.instance, 0, DoorLocked});
  if (!lockState || !lockState->wasLocked) return false;
  if (s_worldFacts.Record(motion)) s_worldSendAt = 0;
  return true;
}

void SampleHostDoors(ms_t now) {
  using namespace MpWorldSync;
  constexpr size_t budget = 128, slots = 1024;
  static size_t cursor = 0;
  static ms_t next = 0;
  if (!s_nativeDoorSync || s_role != MP_HOST || !s_lobbyOpen || !s_settled || now < next) return;
  next = now + 125;
  uint64_t world = 0;
  {
    Lk lock;
    if (!lock.owned) return;
    world = s_hostWorld;
  }
  addr doors = 0, manager = 0;
  if (!SafeRead(VA(kDoorManager), doors) || !doors || !SafeRead(VA(va::EntityManagerPtr), manager) || !manager) return;

  std::array<Fact, budget> sampled{};
  size_t count = 0;
  for (size_t i = 0; i < budget; ++i) {
    const addr slot = doors + addr((cursor + i) % slots) * 0x9c;
    addr handle = 0;
    Safe([&] {
      if (!(rd<uint8_t>(slot + 0xd2) & 4)) return;
      const uint32_t key[]{rd<uint32_t>(slot + 0x94), rd<uint32_t>(slot + 0x98)};
      if (!key[0] || !key[1]) return;
      Fn<FindEntityFn>(va::FindEntity)(manager, &handle, key);
      const addr entity = handle ? rp(handle + 0xc) : 0;
      if (!entity || rp(entity + 0x18) != VA(kDoorInterface)) return;
      const bool locked = (rd<uint32_t>(entity + 4) & kDoorLockedFlag) != 0;
      sampled[count++] = {key[0], key[1], 0, locked ? DoorLocked : DoorUnlocked};
    });
    if (handle) Safe([&] { ReleaseRef(handle); });
  }
  cursor = (cursor + budget) % slots;
  if (!count) return;
  Lk lock;
  if (!lock.owned || s_role != MP_HOST || !s_lobbyOpen || !s_settled || s_hostWorld != world) return;
  for (size_t i = 0; i < count; ++i)
    if (s_worldFacts.Record(sampled[i])) s_worldSendAt = 0;
}

bool ApplyWorldFact(const MpWorldSync::Fact& fact, addr ti) {
  using namespace MpWorldSync;
  const addr manager = rp(VA(va::EntityManagerPtr));
  if (!manager) return false;
  const uint32_t key[]{fact.entity, fact.instance};
  addr handle = 0;
  bool applied = false;
  s_applyingWorldFact = true;
  Safe([&] {
    Fn<FindEntityFn>(va::FindEntity)(manager, &handle, key);
    const addr entity = handle ? rp(handle + 0xc) : 0;
    if (!entity) return;
    addr ref = handle;
    if (Door(fact.kind)) {
      const addr iface = entity + 0x18;
      if (!s_nativeDoorSync || rp(iface) != VA(kDoorInterface)) return;
      const bool locked = (rd<uint32_t>(entity + 4) & kDoorLockedFlag) != 0;
      if (DoorLock(fact.kind) && locked == (fact.kind == DoorLocked)) {
        applied = true;
        return;
      }
      if (fact.kind == DoorOpen && locked) return;
      using DoorRequestFn = uint8_t(__thiscall*)(addr, addr*, addr*);
      addr method = kDoorUnlock;
      switch (fact.kind) {
        case DoorLocked: method = kDoorLock; break;
        case DoorOpen: method = kDoorOpen; break;
        case DoorClosed: method = kDoorClose; break;
        default: break;
      }
      applied = Fn<DoorRequestFn>(method)(iface, &ref, &ti) &&
          (DoorMotion(fact.kind) || bool(rd<uint32_t>(entity + 4) & kDoorLockedFlag) == (fact.kind == DoorLocked));
    } else if (const addr iface = IfaceOf(entity)) {
      uint32_t output = kPlankEntered;
      Fn<CallTriggersFn>(va::CallTriggers)(iface, addr(&ref), addr(&output), addr(&ti), 0.0);
      applied = true;
    }
  });
  s_applyingWorldFact = false;
  if (handle) Safe([&] { ReleaseRef(handle); });
  return applied;
}

void ApplyPendingWorldFact(addr ti, ms_t now) {
  using namespace MpWorldSync;
  static thread_local ms_t next = 0;
  if (!s_worldWork || now < next) return;
  next = now + 30;
  const bool canFall = s_avatar == AV_HUMAN && AtAirportPlank(2.4f) && !CamCutsceneActive();
  Fact fact{};
  bool host = false;
  uint64_t world = 0, loading = 0;
  {
    Lk lock;
    if (!lock.owned || !s_settled) return;
    host = s_role == MP_HOST;
    world = s_hostWorld;
    loading = s_clientLoad;
    if (host) {
      for (Entry& entry : s_worldRequests) {
        if (now < entry.retryAt || (entry.fact.kind == PlankFall && !canFall)) continue;
        fact = entry.fact;
        entry.retryAt = now + 1200;
        break;
      }
    } else {
      for (Entry& entry : s_worldFacts.entries) {
        if (entry.applied || now < entry.retryAt || (entry.fact.kind == PlankFall && !canFall)) continue;
        if (DoorMotion(entry.fact.kind)) {
          const auto* lockState = s_worldFacts.Find({entry.fact.entity, entry.fact.instance, 0, DoorLocked});
          if (lockState && !lockState->applied) continue;
        }
        fact = entry.fact;
        entry.retryAt = now + 1200;
        break;
      }
      if (!fact.entity)
        s_worldWork = std::any_of(s_worldFacts.entries.begin(), s_worldFacts.entries.end(),
                                  [](const Entry& entry) { return !entry.applied; });
    }
  }
  if (!fact.entity || !ApplyWorldFact(fact, ti)) return;
  Lk lock;
  if (!lock.owned || s_hostWorld != world || s_clientLoad != loading) return;
  if (host) {
    const auto it = std::find_if(s_worldRequests.begin(), s_worldRequests.end(), [&](const Entry& entry) {
      return SameTarget(fact, entry.fact);
    });
    if (it != s_worldRequests.end()) s_worldRequests.erase(it);
    if (s_worldFacts.Record(fact)) s_worldSendAt = 0;
    s_worldWork = !s_worldRequests.empty();
  } else {
    if (auto* entry = s_worldFacts.Find(fact); entry && entry->fact.revision == fact.revision) entry->applied = true;
    s_worldWork = std::any_of(s_worldFacts.entries.begin(), s_worldFacts.entries.end(),
                              [](const Entry& entry) { return !entry.applied; });
  }
  if (fact.kind == PlankFall) MpLog("world catch-up: started the airport fall");
}

// ---------------- хуки (поток игры) ----------------
void OnTrigEnter(Invocation& inv) {
  if (s_mpDisabled.load()) return;
  uint32_t output = 0;
  if (!SafeRead(inv.arg[1], output)) return;
  if (output == kMpAvatarSpawnOut || output == kMpAvatarDespawnOut) return;
  const addr ecx = inv.ecx, ti = rp(inv.arg[2]);
  const int role = s_role;
  const bool host = role == MP_HOST && s_lobbyOpen && s_started && s_memberCount > 0 && s_settled;
  const bool sup = role == MP_CLIENT && s_state == MPS_CONNECTED && s_started && s_suppress && s_settled;
  const bool tap = s_tap;
  const bool checkPlank = s_started && output == MpWorldSync::kPlankEntered;
  const bool checkDoorMotion = s_nativeDoorSync && s_started &&
      (output == MpWorldSync::kDoorOpening || output == MpWorldSync::kDoorClosing);
  if (!host && !sup && !tap && !checkPlank && !checkDoorMotion) return;
  const bool nested = Interceptor::ActiveDepth(VA(va::CallTriggers)) > 0;
  if (nested && !checkDoorMotion && !checkPlank) return;
  const addr hh = rp(inv.arg[0]);
  const addr ent = hh ? rp(hh + 0xc) : 0;
  if (!ent) return;
  uint32_t eh[2] = {};
  Fn<GetEntityHandleFn>(va::GetEntityHandle)(ent, eh);
  if (checkPlank && eh[0] == MpWorldSync::kPlankEntity) {
    ObserveWorldFact({eh[0], eh[1], 0, MpWorldSync::PlankFall});
    return;
  }
  double delay = 0;
  memcpy(&delay, &inv.arg[3], sizeof delay);
  const WTrig w{ eh[0], eh[1], output, float(delay) };
  if (checkDoorMotion && ObserveDoorMotion(ent, w)) return;
  if (nested || (!host && !sup && !tap)) return;
  const ms_t now = NowMs();
  if (sup) {
    bool kill;
    {
      Lk l;
      kill = s_hostKeys.count({ w.ent, w.inst, w.out }) != 0;
      if (kill) s_suppressed++;
    }
    if (kill) {
      inv.skip = true, inv.skipPop = 0x14;  // thiscall, 3 указателя + double
      return;
    }
  }
  const std::string kind = tap ? KindOf(rp(ent)) : std::string();
  const addr iface = IfaceOf(ent);
  bool verify;
  {
    Lk l;
    verify = s_verifyLeft > 0 && s_verifyLeft--;
  }
  if (verify) {  // ручка {GUID, ID экземпляра} -> find_entity -> та же сущность?
    addr p = 0;
    if (const addr em = rp(VA(va::EntityManagerPtr))) Fn<FindEntityFn>(va::FindEntity)(em, &p, eh);
    const addr back = p ? rp(p + 0xc) : 0;
    if (p) ReleaseRef(p);
    Log("mp: tap %s %08X:%08X out %08X delay %.2f (ent %08X, +0xc %08X, TriggerInfo %08X%s) -> find_entity %s", KindOf(rp(ent)).c_str(),
        unsigned(w.ent), unsigned(w.inst), unsigned(w.out), double(w.delay), unsigned(ent), unsigned(rd<uint32_t>(ent + 0xc)), unsigned(ti),
        ti - inv.cpu->esp < 0x100000 ? " ON STACK" : "", back == ent ? "same entity OK" : back ? "ANOTHER entity" : "not found");
  }
  const addr entVt = rp(ent);  // память игры — до замка: ошибка доступа под замком оставила бы его закрытым
  if (ecx != iface && s_ecxOdd.fetch_add(1) < 3)  // повтор ищет this так же — если где-то не совпало, хотим знать
    Log("mp: CallTriggers this %08X, but the interface found is %08X (entity %08X, %s)", unsigned(ecx), unsigned(iface), unsigned(ent),
        KindOf(entVt).c_str());
  Lk l;
  s_captured++;
  const K3 key{ w.ent, w.inst, w.out };
  bool noisy = w.out == kOutOnThink || w.out == kOutRefreshed;
  if (!noisy) {
    auto it = s_rate.find(key);
    if (it == s_rate.end() && s_rate.size() < 131072) it = s_rate.emplace(key, Rate{ now, now, now, 0, 0, 0, false }).first;
    if (it != s_rate.end()) {
      Rate& r = it->second;
      if (now - r.t0 > 1000) r.t0 = now, r.n = 0;
      if (now - r.t10 > 10000) r.t10 = now, r.n10 = 0;
      if (now - r.t60 > 60000) r.t60 = now, r.n60 = 0;
      r.n++, r.n10++, r.n60++;
      if ((r.n > kNoisyPerSec || r.n10 > kNoisyPer10s || r.n60 > kNoisyPerMin) && !r.noisy) {
        r.noisy = true, s_noisyKeys++;
        if (s_sentKeys.erase(key)) s_forgetQ.push_back(w);  // клиенты уже гасят его — пусть снова считают сами
      }
      noisy = r.noisy;
    }
  }
  if (noisy) s_filtered++;
  if (tap) {
    if (!noisy) JournalAdd(w, false, kind);
    const uint64_t sk = uint64_t(ToVA(entVt)) << 32 | w.out;
    if (s_stat.size() < 8192 || s_stat.count(sk)) s_stat[sk]++;
  }
  if (host && !noisy && s_sendQ.size() < kSendCap) s_sendQ.push_back({ w, now });
}
void OnTrigLeave(Invocation& inv) {
  if (s_mpDisabled || !s_localActorReady || (!s_worldWork && s_replayN.load() <= 0) ||
      Interceptor::ActiveDepth(VA(va::CallTriggers)) > 0) return;
  // The caller still owns this context until it resumes after the native call.
  // A recent pointer retained from another callback can already be in the pool.
  addr ti = 0;
  if (!SafeRead(inv.arg[2], ti) || !ti) return;
  static thread_local ms_t nextReplay = 0;
  const ms_t now = NowMs();
  ApplyPendingWorldFact(ti, now);
  if (s_replayN.load() <= 0) return;
  if (now < nextReplay) return;
  const addr manager = rp(VA(va::EntityManagerPtr));
  if (!manager) return;
  Replay pending{};
  {
    Lk lock;
    if (!lock.owned) return;
    if (s_role == MP_CLIENT && (!s_settled || !ReplayWorldTriggersLocked())) return;
    while (!s_replayQ.empty() && now > s_replayQ.front().queuedAt + 1000) {
      s_replayQ.pop_front();
      ++s_missed;
    }
    if (s_replayQ.empty()) {
      s_replayN = 0;
      return;
    }
    pending = s_replayQ.front();
    s_replayQ.pop_front();
    s_replayN = int(s_replayQ.size());
  }
  nextReplay = now + 12;
  const WTrig& w = pending.w;
  const uint32_t key[]{ w.ent, w.inst };
  addr handle = 0;
  Fn<FindEntityFn>(va::FindEntity)(manager, &handle, key);
  const addr entity = handle ? rp(handle + 0xc) : 0;
  const addr iface = entity ? IfaceOf(entity) : 0;
  bool replayed = false;
  if (iface) {
    addr ref = handle;
    uint32_t output = w.out;
    replayed = Safe([&] {
      Fn<CallTriggersFn>(va::CallTriggers)(iface, addr(&ref), addr(&output), addr(&ti), double(w.delay));
    });
  }
  if (handle) ReleaseRef(handle);
  Lk lock;
  if (replayed) ++s_replayed;
  else if (!s_missed++)
    Log("mp: replay — entity %08X:%08X output %08X unavailable", unsigned(w.ent), unsigned(w.inst), unsigned(w.out));
}

void RestoreUnclaimedAlienAi() {
  if (!npc || aiMode == 2 || !s_started || !s_settled) return;
  {
    Lk l;
    if (!l.owned || s_myLevel.empty() || AlienAssignedLocked()) return;
    if (s_role == MP_HOST) {
      // The host runs the unclaimed Alien even before a client joins.
      if (!s_lobbyOpen) return;
    } else if (s_role == MP_CLIENT && s_state == MPS_CONNECTED) {
      if (_stricmp(s_myLevel.c_str(), s_lobbyLevel.c_str()) != 0 || s_lobbyView.size() < 2) return;
    } else {
      return;
    }
  }
  if (!PupIsBody(npc)) ActSetAi(2, true);
}

// игра началась и уровень загружен — отдать игроку (клиенту или хосту) выбранного персонажа (поток игры, общий замок)
void AvatarTick() {
  const bool inGame = s_role == MP_CLIENT ? s_state == MPS_CONNECTED : s_role == MP_HOST && s_lobbyOpen;
  if (!inGame || !s_started || s_avatarDone || !player) return;
  const ms_t now = NowMs();
  const bool alien = s_avatar == AV_ALIEN;
  if (alien ? now < s_alienAvatarRetryAt : now - s_avatarTryAt < 1500) return;
  if (alien) s_alienAvatarRetryAt = now + 100;
  else s_avatarTryAt = now;
  int av;
  {
    Lk l;
    av = s_avatar;
    if (s_myLevel.empty()) return;  // ещё грузимся
    if (s_role == MP_CLIENT && _stricmp(s_myLevel.c_str(), s_lobbyLevel.c_str()) != 0) return;  // ещё не на карте хоста
  }
  if (av == AV_HUMAN || av == AV_SPECTATOR) {
    if (hugger) ActHugger(0, true);
    if (camMode != 0 || camWant) {
      ActCamera(3, true);
      return;
    }
    if (av == AV_SPECTATOR) {
      ActPhoto(true);
      if (!photo.on) return;
    }
    s_avatarDone = true;
    MpLog("%s: %s", RoleStr(s_role), av == AV_SPECTATOR ? "spectating" : "playing as the human");
    return;
  }
  if (av == AV_ALIEN) {
    if (CamAlienFrameReady()) {
      s_avatarDone = true;
      MpLog("%s: playing as the Alien", RoleStr(s_role));
      return;
    }
    if (npc && !camWant && camMode == 0 && !CamCutsceneActive()) {
      if (hugger) ActHugger(0, true);
      ActSetAi(0, true);
      ActCamera(2, true);
      return;
    }
  } else {  // андроид или лицехват — ближайший свободный (того, кто изображает другого игрока, не берём)
    const bool wantHugger = av == AV_FACEHUGGER;
    if (hugger && IsHugger(hugger) == wantHugger) {
      s_avatarDone = true;
      MpLog("%s: playing as %s", RoleStr(s_role), wantHugger ? "a facehugger" : "an android");
      return;
    }
    for (const HugRow& r : HuggerList())
      if (IsHugger(r.e) == wantHugger && !PupIsBody(r.e)) {
        ActHugger(r.e, true);
        return;
      }
  }
  if (now - s_avatarSaidAt > 20000) {  // нужного персонажа на уровне (пока) нет
    s_avatarSaidAt = now;
    Lk l;
    Status("на уровне пока нет: %s — жду, управление отдам, как появится", "not on this level yet: %s — waiting, you get control once it appears",
           MpAvatarName(av));
  }
}

void OnGameTick(Invocation&) {  // LocoUpdate: поток игры — персонаж клиента
  if (s_mpDisabled.load()) return;
  AvatarTick();
  RestoreUnclaimedAlienAi();
  if (s_started && s_avatarDone) {
    const addr game = rp(rp(VA(va::GameGlobals)) + 0x48);
    const int st = game ? rd<int>(game + 8) : 0;
    s_localActorReady = (st == 4 || st == 5) && ReadCurrentPlayer() != 0;
  } else {
    s_localActorReady = false;
  }
  SampleHostDoors(NowMs());
}

// ---------------- сеть: приём ----------------
void SelfTest();
// хост: пакет от игрока (вход, «я тут», пинг, выход)
void HostHandle(uint64_t from, uint8_t type, const uint8_t* body, uint32_t bn, ms_t now, uint32_t& pongT, bool& replyPong) {
  if (BannedLocked(from)) {
    s_kickQ.push_back({ from, KICK_BANNED });
    return;
  }
  if (!s_lobbyOpen) {
    if (type == W_HELLO) s_kickQ.push_back({ from, KICK_CLOSED });
    return;
  }
  Member* m = MemberLocked(from);
  if (type == W_HELLO && bn >= 7) {
    const std::string name(reinterpret_cast<const char*>(body + 7), std::min<uint32_t>(bn - 7, 63));
    const int av = body[0] < AV_COUNT ? body[0] : AV_HUMAN;
    const int chr = body[2] >= 1 && body[2] <= kMpCharCount ? body[2] : 1;
    uint32_t missions = 0;
    memcpy(&missions, body + 3, 4);
    if (!m) {
      if (int(s_members.size()) >= kMpMaxClients) {
        s_kickQ.push_back({ from, KICK_FULL });
        MpLog("lobby full — %s (%llu) turned away", name.c_str(), static_cast<unsigned long long>(from));
        return;
      }
      s_members.push_back({ from, name, av, body[1], chr, missions, now, now, -1 });
      s_memberCount = int(s_members.size());
      m = &s_members.back();
      MpLog("JOINED: %s (%llu) as %s", name.c_str(), static_cast<unsigned long long>(from), MpAvatarName(av));
      Status("%s зашёл в лобби", "%s joined the lobby", name.c_str());
      s_lobbyDirty = true;
    } else if (m->avatar != av || m->name != name || m->missions != missions || m->chr != chr || m->skin != body[1]) {
      m->avatar = av, m->name = name, m->skin = body[1], m->missions = missions, m->chr = chr;
      s_lobbyDirty = true;
    }
    for (MpBan& b : s_bans)
      if (b.id == from) b.name = name;
  }
  if (!m) return;  // не вошёл (ещё не было HELLO) — остальное не слушаем
  m->lastRecv = now;
  if (type == W_READY && bn == sizeof(MpWorldLink)) {
    MpWorldLink link;
    memcpy(&link, body, sizeof link);
    const bool wasReady = bool(m->world);
    if (s_started) {
      const auto change = MpWorldUpdateReady(m->world, s_hostWorld, link);
      if (change != MpReadyChange::ignored) {
        if (wasReady) PupForget(from);
        if (change == MpReadyChange::ready) s_worldSendAt = 0;
        MpLog("world readiness: %s %s", m->name.c_str(), change == MpReadyChange::ready ? "ready" : "loading");
      }
    }
    return;
  }
  if (type == W_PING && bn >= 4) memcpy(&pongT, body, 4), replyPong = true;
  if (type == W_PONG && bn >= 4) {
    uint32_t t;
    memcpy(&t, body, 4);
    m->pingMs = int(uint32_t(now) - t);
  }
  if (type == W_BYE) {
    PupForget(from);
    MpLog("LEFT: %s (%llu)", m->name.c_str(), static_cast<unsigned long long>(from));
    Status("%s вышел из лобби", "%s left the lobby", m->name.c_str());
    s_members.erase(s_members.begin() + (m - s_members.data()));
    s_memberCount = int(s_members.size());
    s_lobbyDirty = true;
  }
}
// клиент: пакет от хоста
void ClientHandle(uint8_t type, const uint8_t* body, uint32_t bn, uint32_t n, ms_t now, uint32_t& pongT, bool& replyPong) {
  s_lastRecv = now;
  switch (type) {
    case W_LOBBY: {
      if (bn < 3) break;
      uint32_t p = 0;
      if (bn < 16) break;
      const bool started = body[p++] != 0;
      const uint8_t gen = body[p++];
      const int mode = body[p++] < kMpModeCount ? body[p - 1] : 0;
      const int diff = body[p++] < kMpDiffCount ? body[p - 1] : 2;
      const int chr = body[p] >= 1 && body[p] <= kMpCharCount ? body[p] : 1;
      p++;
      const int mission = body[p] >= 1 && body[p] <= kMpMissionCount ? body[p] : 1;
      p++;
      const uint8_t roles = body[p++] | uint8_t(1u << AV_HUMAN);
      uint64_t world = 0;
      memcpy(&world, body + p, sizeof world);
      p += sizeof world;
      const uint32_t ml = body[p++];
      if (p + ml + 2 > bn) break;
      const std::string map(reinterpret_cast<const char*>(body + p), ml);
      p += ml;
      const uint32_t ll = body[p++];
      if (p + ll + 1 > bn) break;
      const std::string lvl(reinterpret_cast<const char*>(body + p), ll);
      p += ll;
      const uint32_t cnt = body[p++];
      if (cnt == 0 || cnt > kMpMaxClients + 1) break;
      std::vector<MpMember> view;
      for (uint32_t i = 0; i < cnt && p + 11 <= bn; i++) {
        MpMember mm;
        for (int k = 0; k < 8; k++) mm.id |= uint64_t(body[p + k]) << (8 * k);
        p += 8;
        mm.host = (body[p] & 0x80) != 0;
        mm.avatar = body[p++] & 0x7F;
        const uint8_t character = body[p++];
        const int survivor = character & 0x0f;
        const int skin = character >> 4;
        mm.chr = survivor >= 1 && survivor <= kMpCharCount ? survivor : 1;
        if (mm.avatar == AV_HUMAN && MpCampaignMode(mode) && MpNamedCampaignSkin(skin)) mm.skin = skin;
        const uint32_t nl = body[p++];
        if (p + nl > bn) break;
        mm.name.assign(reinterpret_cast<const char*>(body + p), nl);
        p += nl;
        view.push_back(mm);
      }
      if (view.size() != cnt || p != bn || !view.front().host || view.front().id != s_peer) break;
      for (const MpMember& old : s_lobbyView) {
        if (std::none_of(view.begin(), view.end(), [&](const MpMember& current) { return current.id == old.id; }))
          PupForget(old.id);
      }
      if (s_hostWorld != world) {
        s_hostWorld = world;
        ResetWorldTrafficLocked();
        PupClear("host world changed");
        MpLog("new host world received (%s)", lvl.empty() ? "-" : lvl.c_str());
      }
      const bool first = s_state != MPS_CONNECTED;
      s_state = MPS_CONNECTED;
      if (!view.empty() && view[0].host) s_hostName = view[0].name;
      s_lobbyView.swap(view);
      if (first) {
        MpLog("IN THE LOBBY of %s (%llu): %u players, map %s, %s", s_hostName.c_str(), static_cast<unsigned long long>(s_peer),
              unsigned(s_lobbyView.size()), lvl.empty() ? "-" : lvl.c_str(), started ? "game running" : "waiting");
        s_hostKeys.clear();
        s_pingMs = -1;
      }
      s_lobbyMode = mode, s_lobbyDiff = diff, s_lobbyChar = chr, s_lobbyMap = map, s_lobbyMission = mission, s_lobbyRoles = roles;
      if (first) {
        const bool sameWorld = world && world == s_clientBoundWorld.world && !lvl.empty() &&
                               _stricmp(lvl.c_str(), s_myLevel.c_str()) == 0;
        s_myGen = started && !sameWorld ? uint8_t(gen - 1) : gen;
      }
      s_lobbyLevel = lvl;
      if (started != s_started || gen != s_startGen || first) {
        s_started = started;
        s_startGen = gen;
        if (started) {
          MpLog("game started: %s (%s), host level %s", MpModeName(mode), MpDiffName(diff), lvl.empty() ? "-" : lvl.c_str());
          s_avatarDone = false;
        } else {
          Status("в лобби у %s — ждём, когда хост начнёт", "in %s's lobby — waiting for the host to start", s_hostName.c_str());
        }
      }
      FollowLocked(now);
      break;
    }
    case W_KICK: {
      const int why = bn >= 1 ? body[0] : KICK_KICKED;
      PupClear("kicked");
      s_state = MPS_IDLE;
      s_started = false;
      s_lobbyView.clear();
      s_pingMs = -1;
      MpLog("kicked by the host: reason %d", why);
      if (why == KICK_BANNED) Status("хост тебя забанил", "the host banned you");
      else if (why == KICK_CLOSED) Status("хост закрыл лобби (или ещё не открыл)", "the host closed the lobby (or hasn't opened it yet)");
      else if (why == KICK_FULL) Status("лобби заполнено", "the lobby is full");
      else Status("хост тебя выгнал", "the host kicked you");
      break;
    }
    case W_PING:
      if (bn >= 4) memcpy(&pongT, body, 4), replyPong = true;
      break;
    case W_PONG:
      if (bn >= 4) {
        uint32_t t;
        memcpy(&t, body, 4);
        s_pingMs = int(uint32_t(now) - t);
      }
      break;
    case W_TRIG: {
      const size_t k = std::min<size_t>(n, bn / sizeof(WTrig));
      s_recv += uint32_t(k);
      if (!s_settled || !ReplayWorldTriggersLocked()) break;
      for (size_t i = 0; i < k; i++) {
        WTrig w;
        memcpy(&w, body + i * sizeof(WTrig), sizeof w);
        if (s_hostKeys.size() < 200000) s_hostKeys.insert({ w.ent, w.inst, w.out });
        QueueReplay(w);
        if (s_tap) JournalAdd(w, true, std::string());
      }
      break;
    }
    case W_FORGET: {  // хост понял, что этот ключ шумный: снова считаем его сами
      const size_t k = std::min<size_t>(n, bn / sizeof(WTrig));
      for (size_t i = 0; i < k; i++) {
        WTrig w;
        memcpy(&w, body + i * sizeof(WTrig), sizeof w);
        s_hostKeys.erase({ w.ent, w.inst, w.out });
      }
      break;
    }
    default: break;
  }
}
void Handle(uint64_t from, const uint8_t* d, uint32_t n, int chan) {  // сетевой поток
  if (s_mpDisabled.load()) return;
  if (n < sizeof(WHdr)) return;
  WHdr h;
  memcpy(&h, d, sizeof h);
  if (h.magic != kMagic) return;
  const uint8_t* body = d + sizeof h;
  uint32_t bn = n - uint32_t(sizeof h);
  const ms_t now = NowMs();
  bool replyPong = false;
  uint32_t pongT = 0;
  bool state = false;  // переслать принятый кадр уже без s_mx
  uint16_t lvl = 0;
  uint64_t me = 0;
  uint64_t stateSender = 0;
  int stateAvatar = -1;
  int stateSkin = -1;
  std::vector<WorldPeer> relay;
  WRetreat retreat{};
  WorldPeer retreatRelay{};
  WAlienAct alienAct{};
  std::vector<WorldPeer> alienRelay;
  MpCheckpoint::Request missionToSend{};
  {
    Lk l;
    if (!l.owned || s_mpDisabled.load()) return;
    if (h.ver != kVer) {
      if (s_seenFrom.insert(from).second)
        MpLog("packet from %llu with protocol %d (mine is %d) — ignored", static_cast<unsigned long long>(from), int(h.ver), int(kVer));
      if (from == s_peer && s_role == MP_CLIENT)
        Status("у хоста другая версия мультиплеера мода — обновитесь оба", "the host has another mod MP version — update both");
      return;
    }
    if (chan == kSelfChan) {
      if (h.type == W_SELF && bn >= 4 && from == s_me) {
        uint32_t nonce;
        memcpy(&nonce, body, 4);
        if (nonce == s_selfNonce && s_selfTest == 1) {
          s_selfTest = 2;
          Status("самопроверка: пакет самому себе дошёл — вызовы Steam работают", "self-test: the packet to yourself arrived — Steam calls work");
        }
      }
      return;
    }
    if (WorldTraffic(h.type)) {
      MpWorldLink world;
      if (!MpWorldReadLink(body, bn, world) || !MpWorldAccepts(LinkForPeerLocked(from), world)) return;
    }
    if (s_seenFrom.insert(from).second)
      MpLog("first packet from %llu: type %d, %u bytes", static_cast<unsigned long long>(from), int(h.type), unsigned(n));
    if (h.type == W_ACT) {
      if (bn != sizeof alienAct || h.n != bn || !s_started) return;
      memcpy(&alienAct, body, sizeof alienAct);
      const bool capture = alienAct.kind == ACT_CAPTURE && alienAct.victim &&
          alienAct.victim != alienAct.owner && !alienAct.value;
      const bool voice = alienAct.kind == ACT_VOICE && !alienAct.victim && alienAct.value < 12;
      if (!alienAct.owner || alienAct.owner == s_me || (!capture && !voice)) return;
      if (s_role == MP_HOST && s_lobbyOpen) {
        const Member* owner = MemberLocked(from);
        if (alienAct.owner != from || !owner || owner->avatar != AV_ALIEN || BannedLocked(from)) return;
        if (capture) {
          const Member* victim = MemberLocked(alienAct.victim);
          if (alienAct.victim == s_me ? s_avatar != AV_HUMAN :
              (!victim || victim->avatar != AV_HUMAN || !LinkForPeerLocked(victim->id))) return;
        }
        for (const Member& member : s_members)
          if (member.id != from && member.world && member.world.world == s_hostWorld) alienRelay.push_back({member.id, member.world});
      } else if (s_role == MP_CLIENT && from == s_peer && s_state == MPS_CONNECTED) {
        const auto owner = std::find_if(s_lobbyView.begin(), s_lobbyView.end(), [&](const MpMember& p) {
          return p.id == alienAct.owner && p.avatar == AV_ALIEN;
        });
        if (owner == s_lobbyView.end() || (capture && alienAct.victim == s_me && s_avatar != AV_HUMAN)) return;
      } else return;
      if (capture) PupRemoteAttack(alienAct.owner, alienAct.victim, alienAct.victim == s_me);
      else PupRemoteAlienVoice(alienAct.owner, alienAct.value);
    } else if (h.type == W_WORLD_STATE) {
      using namespace MpWorldSync;
      if (!bn || bn != h.n || bn % sizeof(Fact) || bn / sizeof(Fact) > kBatch || !s_started) return;
      if (s_role == MP_HOST && s_lobbyOpen) {
        const Member* member = MemberLocked(from);
        if (!member || member->avatar != AV_HUMAN || BannedLocked(from)) return;
        for (size_t i = 0; i < bn / sizeof(Fact); ++i) {
          Fact fact{};
          std::memcpy(&fact, body + i * sizeof(Fact), sizeof fact);
          if (!Valid(fact) || fact.revision || s_worldRequests.size() >= kBatch) continue;
          const bool plank = fact.kind == PlankFall && _stricmp(s_myLevel.c_str(), "HAB_Airport") == 0;
          if (!plank && (fact.kind != DoorUnlocked || !s_nativeDoorSync)) continue;
          const auto* known = s_worldFacts.Find(fact);
          if ((known && known->fact.kind == fact.kind) ||
              std::any_of(s_worldRequests.begin(), s_worldRequests.end(),
                          [&](const Entry& entry) { return SameTarget(entry.fact, fact); })) continue;
          if (plank && s_worldFacts.Record(fact)) s_worldSendAt = 0;
          if (!plank || s_avatar == AV_HUMAN) {
            s_worldRequests.push_back({fact});
            s_worldWork = true;
          }
        }
      } else if (s_role == MP_CLIENT && from == s_peer && s_state == MPS_CONNECTED) {
        for (size_t i = 0; i < bn / sizeof(Fact); ++i) {
          Fact fact{};
          std::memcpy(&fact, body + i * sizeof(Fact), sizeof fact);
          if (!Valid(fact) || (Door(fact.kind) && !s_nativeDoorSync) ||
              (fact.kind == PlankFall && _stricmp(s_myLevel.c_str(), "HAB_Airport") != 0) ||
              !s_worldFacts.Receive(fact)) continue;
          auto* entry = s_worldFacts.Find(fact);
          entry->applied = !DoorLock(fact.kind) && std::any_of(s_localFacts.begin(), s_localFacts.end(), [&](const Fact& local) {
            return SameTarget(fact, local) && local.kind == fact.kind;
          });
          if (!entry->applied) s_worldWork = true;
        }
      }
    } else if (h.type == W_MISSION_REQUEST) {
      MpCheckpoint::Request request{};
      if (s_role == MP_HOST && s_lobbyOpen && s_started && s_lobbyMode == MPM_MISSION &&
          bn == sizeof request && h.n == bn && !BannedLocked(from)) {
        memcpy(&request, body, sizeof request);
        Member* member = MemberLocked(from);
        if (member && request.generation == s_startGen && request.mission == s_lobbyMission &&
            (!member->lastMissionRequest || now - member->lastMissionRequest >= 4000)) {
          member->lastMissionRequest = now;
          missionToSend = request;
        }
      }
    } else if (h.type == W_MISSION_PART) {
      MpCheckpoint::Part part{};
      if (s_role != MP_CLIENT || from != s_peer || s_state != MPS_CONNECTED || !s_started ||
          s_startReq != MPM_MISSION || !s_checkpointRetryAt || s_checkpointInstalling || !s_checkpointReady.empty() ||
          bn < sizeof part || h.n != bn) return;
      memcpy(&part, body, sizeof part);
      if (part.request.generation != s_myGen || part.request.generation != s_startGen ||
          part.request.mission != s_startMission) return;
      if (part.index == MpCheckpoint::kUnavailable && bn == sizeof part) {
        s_startReq = -1;
        s_startAt = 0;
        s_checkpointDownload.Reset();
        Status("у хоста нет пригодного сохранения миссии %d", "the host has no usable save for mission %d", s_startMission);
      } else if (s_checkpointDownload.Append(part.index, body + sizeof part, bn - sizeof part)) {
        s_checkpointReady.swap(s_checkpointDownload.bytes);
        s_checkpointDownload.Reset();
      }
      return;
    } else if (h.type == W_RETREAT) {
      if (bn == sizeof(WRetreat) && s_started && !s_myLevel.empty()) {
        memcpy(&retreat, body, sizeof retreat);
        if (retreat.level == PupLevelHash(s_myLevel)) {
          if (s_role == MP_HOST && s_lobbyOpen) {
            const Member* source = MemberLocked(from);
            const Member* target = MemberLocked(retreat.target);
            if (source && source->avatar == AV_HUMAN && !BannedLocked(from)) {
              if (retreat.target == s_me && s_avatar == AV_ALIEN) g_forceRetreatRequested = true;
              else if (target && target->avatar == AV_ALIEN) retreatRelay = { retreat.target, LinkForPeerLocked(retreat.target) };
            }
          } else if (s_role == MP_CLIENT && from == s_peer && s_state == MPS_CONNECTED &&
                     retreat.target == s_me && s_avatar == AV_ALIEN) {
            g_forceRetreatRequested = true;
          }
        }
      }
    } else if (h.type == W_AI_ALIEN) {
      if (s_role == MP_CLIENT && from == s_peer && s_state == MPS_CONNECTED && s_settled &&
          s_lobbyView.size() >= 2 && !AlienAssignedLocked() && h.n == bn &&
          PupOnHostAlien(body, bn, PupLevelHash(s_myLevel))) s_lastRecv = now;
      return;
    } else if (h.type == W_NPC) {
      if (s_role == MP_CLIENT && from == s_peer && s_state == MPS_CONNECTED && s_settled && h.n == bn &&
          PupOnNpcBatch(body, bn, PupLevelHash(s_myLevel))) s_lastRecv = now;
      return;
    } else if (h.type == W_STATE) {
      if (!s_started || s_myLevel.empty() || h.n != bn) return;
      const auto campaignSkin = [&](int skin) {
        return MpCampaignMode(s_lobbyMode) && MpNamedCampaignSkin(skin) ? skin : int(MP_SKIN_AMANDA);
      };
      if (s_role == MP_HOST && s_lobbyOpen && !BannedLocked(from)) {
        if (Member* m = MemberLocked(from)) {
          m->lastRecv = now;
          state = true;
          stateSender = from;
          stateAvatar = m->avatar;
          stateSkin = campaignSkin(m->skin);
          for (const Member& o : s_members)
            if (o.id != from && o.world && o.world.world == s_hostWorld) relay.push_back({ o.id, o.world });
        }
      } else if (s_role == MP_CLIENT && from == s_peer && s_state == MPS_CONNECTED) {
        s_lastRecv = now;
        state = true;
        if (bn >= sizeof(uint64_t)) {
          uint64_t owner = 0;
          std::memcpy(&owner, body, sizeof owner);
          const auto member = std::find_if(s_lobbyView.begin(), s_lobbyView.end(),
                                           [&](const MpMember& peer) { return peer.id == owner; });
          if (member != s_lobbyView.end()) stateSkin = campaignSkin(member->skin);
        }
      }
      lvl = PupLevelHash(s_myLevel), me = s_me;
      if (state) state = PupOnState(body, bn, me, lvl, stateSender, stateAvatar, stateSkin);
    } else if (s_role == MP_HOST) {
      HostHandle(from, h.type, body, bn, now, pongT, replyPong);
    } else if (s_role == MP_CLIENT && from == s_peer && s_state != MPS_IDLE) {
      ClientHandle(h.type, body, bn, h.n, now, pongT, replyPong);
    }
  }
  if (missionToSend.mission) SendMissionCheckpoint(from, missionToSend);
  if (state && !s_mpDisabled.load()) {
    for (const WorldPeer& peer : relay) Send(peer.id, W_STATE, body, bn, P2P_UNRELIABLE, kChan, peer.link);
  }
  for (const WorldPeer& peer : alienRelay) Send(peer.id, W_ACT, &alienAct, sizeof alienAct, P2P_RELIABLE, kChan, peer.link);
  if (replyPong) Send(from, W_PONG, &pongT, 4, P2P_UNRELIABLE);
  if (retreatRelay.link) Send(retreatRelay.id, W_RETREAT, &retreat, sizeof retreat, P2P_RELIABLE, kChan, retreatRelay.link);
}

// ---------------- сеть: такт ----------------
bool s_lobbyAdvertised = false;  // поток сети
void UpdateLobbyPresence(bool open) {
  if (!s_friends || open == s_lobbyAdvertised) return;
  const std::string protocol = std::to_string(kVer);
  if (VSlot<SetPresenceFn>(s_friends, FR_SET_PRESENCE)(s_friends, kLobbyPresence, open ? protocol.c_str() : nullptr)) {
    s_lobbyAdvertised = open;
    MpLog("friends lobby listing: %s", open ? "published" : "cleared");
  }
}

void FriendsTick(ms_t now) {  // друзья, которые сейчас в Alien: Isolation (раз в 5 с)
  bool advertise;
  {
    Lk l;
    advertise = !s_mpDisabled && s_role == MP_HOST && s_lobbyOpen && s_members.size() < kMpMaxClients;
    if (now - s_lastFriends < 5000) return;
    s_lastFriends = now;
  }
  if (!s_friends) return;
  UpdateLobbyPresence(advertise);
  std::vector<MpFriend> fl;
  const std::string protocol = std::to_string(kVer);
  const int cnt = std::min(VSlot<FriendCountFn>(s_friends, FR_COUNT)(s_friends, kFriendImmediate), 2000);
  for (int i = 0; i < cnt; i++) {
    uint64_t id = 0;
    VSlot<FriendByIndexFn>(s_friends, FR_BY_INDEX)(s_friends, &id, i, kFriendImmediate);
    uint8_t gi[32] = {};
    if (!id || !VSlot<FriendGameFn>(s_friends, FR_GAME)(s_friends, id, gi)) continue;
    uint64_t game = 0;
    memcpy(&game, gi, 8);
    if ((game & 0xFFFFFF) != kAppId) continue;
    const char* advertised = VSlot<GetPresenceFn>(s_friends, FR_GET_PRESENCE)(s_friends, id, kLobbyPresence);
    const bool lobbyOpen = advertised && protocol == advertised;
    const char* nm = VSlot<FriendNameFn>(s_friends, FR_NAME)(s_friends, id);
    fl.push_back({ id, nm ? std::string(nm).substr(0, 63) : std::string(), lobbyOpen });
  }
  static bool once = false;
  if (!once) once = true, MpLog("Steam friends: %d, in Alien: Isolation right now: %u", cnt, unsigned(fl.size()));
  Lk l;
  if (fl.size() != s_friendList.size()) MpLog("friends in Alien: Isolation now: %u", unsigned(fl.size()));
  s_friendList.swap(fl);
}
void InviteTick() {
  uint64_t recipient = 0;
  {
    Lk l;
    if (!l.owned || !s_inviteTo) return;
    if (!s_mpDisabled && s_role == MP_HOST && s_lobbyOpen && s_members.size() < kMpMaxClients) recipient = s_inviteTo;
    s_inviteTo = 0;
  }
  if (!recipient || !s_friends) return;
  const bool sent = VSlot<InviteFn>(s_friends, FR_INVITE)(s_friends, recipient, InviteCommand().c_str());
  Lk l;
  if (!l.owned) return;
  const auto it = std::find_if(s_friendList.begin(), s_friendList.end(), [&](const MpFriend& f) { return f.id == recipient; });
  const std::string name = it != s_friendList.end() && !it->name.empty() ? it->name : IdStr(recipient);
  if (sent) Status("Приглашение отправлено: %s", "Invitation sent to %s", name.c_str());
  else Status("Steam не отправил приглашение: %s", "Steam could not invite %s", name.c_str());
}
void LogSession(uint64_t who) {
  P2PState st{};
  if (VSlot<SessionStateFn>(s_net, NET_STATE)(s_net, who, &st))
    MpLog("P2P session with %llu: active %d, connecting %d, error %d (%s), relay %d, queued %d bytes / %d packets",
          static_cast<unsigned long long>(who), int(st.active), int(st.connecting), int(st.error), P2PError(st.error), int(st.relay),
          int(st.bytesQueued), int(st.packetsQueued));
  else
    MpLog("P2P session with %llu: none yet", static_cast<unsigned long long>(who));
}

// Сторож зависаний. SteamAPI_RunCallbacks игра зовёт из потока интерфейса (его цикл задач 0x0083b260 спит на условной
// переменной, когда работы нет) каждый кадр. Не было вызова 25 с — игра встала (или очень долго грузится): снимаем стеки
// ВСЕХ потоков игры по одному (на миг приостановить, скопировать стек в готовый буфер — пока поток стоит, ни выделений
// памяти, ни замков: он может держать кучу — отпустить) и пишем в AlienModUI.mp.log адреса возврата в коде игры (VA).
// Главный поток (самый ранний по времени создания) помечен «main». Один раз на каждую остановку.
void HangWatch(ms_t now) {
  static bool dumped = false;
  const ms_t at = s_mainTickAt.load();
  if (!at) return;
  if (now - at < 25000) {
    dumped = false;
    return;
  }
  if (dumped) return;
  dumped = true;
  std::vector<DWORD> tids;
  if (HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); snap != INVALID_HANDLE_VALUE) {
    THREADENTRY32 te{};
    te.dwSize = sizeof te;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
      if (te.th32OwnerProcessID == GetCurrentProcessId() && te.th32ThreadID != GetCurrentThreadId()) tids.push_back(te.th32ThreadID);
    CloseHandle(snap);
  }
  // главный поток — самый ранний
  DWORD mainTid = 0;
  ULONGLONG best = ~0ull;
  for (DWORD t : tids)
    if (HANDLE th = OpenThread(THREAD_QUERY_INFORMATION, FALSE, t)) {
      FILETIME c, e, k, u;
      if (GetThreadTimes(th, &c, &e, &k, &u)) {
        const ULONGLONG v = (ULONGLONG(c.dwHighDateTime) << 32) | c.dwLowDateTime;
        if (v < best) best = v, mainTid = t;
      }
      CloseHandle(th);
    }
  MpLog("HANG? nothing ticked for %lld s (last tick on thread %lu, main thread %lu) — stacks of %u threads with game code:",
        static_cast<long long>((now - at) / 1000), s_mainTid.load(), mainTid, unsigned(tids.size()));
  static uint32_t stack[768];
  for (DWORD t : tids) {
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    size_t words = 0;
    bool got = false;
    if (HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, t)) {
      if (SuspendThread(th) != DWORD(-1)) {
        if (GetThreadContext(th, &ctx)) {
          got = true;
          for (; words < 768; words++)
            if (!SafeRead(addr(ctx.Esp + words * 4), stack[words])) break;
        }
        ResumeThread(th);
      }
      CloseHandle(th);
    }
    if (!got) continue;
    char line[400];
    int n = std::snprintf(line, sizeof line, "  %s%lu eip %08X:", t == mainTid ? "main " : "", t,
                          InGame(ctx.Eip) ? unsigned(ToVA(ctx.Eip)) : unsigned(ctx.Eip));
    int k = 0;
    for (size_t i = 0; i < words && k < 16 && n < int(sizeof line) - 12; i++)
      if (InGame(stack[i])) n += std::snprintf(line + n, sizeof line - size_t(n), " %08X", unsigned(ToVA(stack[i]))), k++;
    if (k >= 2 || t == mainTid) MpLog("%s", line);
  }
}

// ---------------- соло прокси-лобби (dev): loopback-хост для теста синхрона без второго игрока ----------------
// Игра становится клиентом фейкового хоста; прокси сам инжектит W_LOBBY и синхрон прямо в Handle (без Steam P2P).
std::atomic<bool> s_proxy{ false };
uint64_t s_proxyHost = 0, s_proxyWorld = 0;
ms_t s_proxyLobbyAt = 0, s_proxySyncAt = 0;

std::vector<uint8_t> ProxyWrap(uint8_t type, const MpWorldLink* link, const void* payload, size_t n) {
  const size_t prefix = link ? sizeof *link : 0;
  std::vector<uint8_t> b(sizeof(WHdr) + prefix + n);
  WHdr h{ kMagic, kVer, type, uint16_t(n) };
  memcpy(b.data(), &h, sizeof h);
  if (link) memcpy(b.data() + sizeof h, link, prefix);
  if (n) memcpy(b.data() + sizeof h + prefix, payload, n);
  return b;
}
std::vector<uint8_t> ProxyLobby(const std::string& lvl, uint64_t me) {
  std::vector<uint8_t> b;
  auto u8 = [&](uint8_t v) { b.push_back(v); };
  auto u64 = [&](uint64_t v) { for (int k = 0; k < 8; k++) b.push_back(uint8_t(v >> (8 * k))); };
  auto str = [&](const std::string& s) { u8(uint8_t(s.size())); b.insert(b.end(), s.begin(), s.end()); };
  u8(1); u8(1); u8(MPM_CAMPAIGN); u8(2); u8(1); u8(1); u8(0xF);  // started, gen, mode, diff, chr, mission, roles
  u64(s_proxyWorld);
  str(""); str(lvl);
  u8(2);
  u64(s_proxyHost); u8(0x80 | AV_HUMAN); u8(1); str("ProxyHost");
  u64(me); u8(AV_HUMAN); u8(1); str("Me");
  return ProxyWrap(W_LOBBY, nullptr, b.data(), b.size());
}
void ProxyTick(ms_t now) {  // сетевой поток, звать без s_mx
  if (!s_proxy.load()) return;
  std::string myLevel;
  uint64_t hostWorld = 0, clientLoad = 0, me = 0;
  bool connected = false, settled = false;
  {
    Lk l;
    if (!l.owned) return;
    myLevel = s_myLevel, hostWorld = s_hostWorld, clientLoad = s_clientLoad, me = s_me;
    connected = s_state == MPS_CONNECTED, settled = s_settled;
  }
  if (!me) return;
  if (now - s_proxyLobbyAt >= 2000) {
    s_proxyLobbyAt = now;
    const std::vector<uint8_t> pkt = ProxyLobby(myLevel, me);  // lvl пуст в меню — клиент подключается ещё в меню
    Handle(s_proxyHost, pkt.data(), uint32_t(pkt.size()), kChan);
    Lk l;
    if (l.owned) { s_myGen = s_startGen; s_startReq = -1; }  // соло: без авто-запуска уровня, грузись сам
  }
  if (!connected || !settled || !hostWorld || !clientLoad) return;
  PupCaptureNpcs(true);
  PupCaptureHostAlien(true);
  const MpWorldLink link{ hostWorld, clientLoad };
  const uint16_t lvlHash = PupLevelHash(myLevel);
  if (now - s_proxySyncAt < 100) return;
  s_proxySyncAt = now;
  std::vector<std::vector<uint8_t>> batches;
  if (PupEncodeNpcs(lvlHash, batches))
    for (const std::vector<uint8_t>& batch : batches) {
      const std::vector<uint8_t> pkt = ProxyWrap(W_NPC, &link, batch.data(), batch.size());
      Handle(s_proxyHost, pkt.data(), uint32_t(pkt.size()), kChan);
    }
  std::vector<uint8_t> st;
  if (PupEncodeHostAlien(lvlHash, st)) {
    const std::vector<uint8_t> pkt = ProxyWrap(W_AI_ALIEN, &link, st.data(), st.size());
    Handle(s_proxyHost, pkt.data(), uint32_t(pkt.size()), kChan);
  }
  if (PupEncodeLocal(AV_HUMAN, s_proxyHost, lvlHash, st)) {  // фейковый удалённый игрок-человек (зеркало своего тела)
    const std::vector<uint8_t> pkt = ProxyWrap(W_STATE, &link, st.data(), st.size());
    Handle(s_proxyHost, pkt.data(), uint32_t(pkt.size()), kChan);
  }
}
void NetTick() {
  if (!SteamFind()) {
    Lk l;
    s_steamOk = false;
    return;
  }
  // 1) входящие
  std::vector<uint8_t> buf;
  for (int chan : { kChan, kSelfChan }) {
    for (int k = 0; k < 512 && !s_mpDisabled.load(); k++) {
      uint32_t sz = 0;
      if (!VSlot<AvailP2PFn>(s_net, NET_AVAIL)(s_net, &sz, chan) || !sz) break;
      buf.resize(std::max<uint32_t>(sz, 16));
      uint32_t got = 0;
      uint64_t from = 0;
      if (!VSlot<ReadP2PFn>(s_net, NET_READ)(s_net, buf.data(), uint32_t(buf.size()), &got, &from, chan)) break;
      if (got <= buf.size()) Handle(from, buf.data(), got, chan);
    }
  }
  const ms_t now = NowMs();
  HangWatch(now);
  MyLevelTick(now);
  ProxyTick(now);
  FriendsTick(now);
  InviteTick();
  // 2) что отправить — собираем под замком, шлём без него
  std::vector<uint64_t> accept, to;  // to — кому слать (хост: все игроки; клиент: хост)
  std::vector<WorldPeer> readyPeers;
  WorldPeer readyMessage{};
  uint64_t missionHost = 0;
  MpCheckpoint::Request missionRequest{};
  std::vector<std::pair<uint64_t, int>> kicks;
  std::vector<uint8_t> lobby;
  uint64_t bye = 0, stateLog = 0, me = 0;
  bool hello = false, ping = false, bodies = false, body = false;
  bool sendHostAlien = false, npcBody = false;
  std::vector<WAlienAct> alienEvents;
  std::string ident;
  bool identWeak = false;
  int myAvatar = AV_HUMAN;
  uint16_t lvl = 0;
  std::vector<WTrig> trig, forget;
  std::vector<MpWorldSync::Fact> worldSnapshot, worldReports;
  {
    Lk l;
    accept.swap(s_acceptQ);
    kicks.swap(s_kickQ);
    bye = s_byeTo, s_byeTo = 0;
    const int role = s_role;
    if (role == MP_HOST && s_lobbyOpen) {
      // пропавшие
      for (size_t i = 0; i < s_members.size();) {
        if (now - s_members[i].lastRecv > kSilentDrop) {
          MpLog("DROPPED (silent %lld s): %s (%llu)", static_cast<long long>((now - s_members[i].lastRecv) / 1000), s_members[i].name.c_str(),
                static_cast<unsigned long long>(s_members[i].id));
          Status("%s пропал (нет связи)", "%s dropped (no connection)", s_members[i].name.c_str());
          PupForget(s_members[i].id);
          s_members.erase(s_members.begin() + ptrdiff_t(i));
          s_lobbyDirty = true;
        } else {
          i++;
        }
      }
      s_memberCount = int(s_members.size());
      for (const Member& m : s_members) to.push_back(m.id);
      if (s_lobbyDirty || now - s_lobbySentAt >= 2000) lobby = LobbyPacketLocked(), s_lobbyDirty = false, s_lobbySentAt = now;
      if (now - s_pingAt >= 1000) ping = true, s_pingAt = now;
      if (s_started && !to.empty()) {  // выходы — только отлежавшиеся kSendDelayMs и не ставшие шумными
        size_t i = 0;
        for (; i < s_sendQ.size() && trig.size() < kTrigPerPacket * 8; i++) {
          const QItem& q = s_sendQ[i];
          if (now - q.at < kSendDelayMs) break;
          const K3 key{ q.w.ent, q.w.inst, q.w.out };
          auto it = s_rate.find(key);
          if (it != s_rate.end() && it->second.noisy) continue;
          trig.push_back(q.w);
          if (s_sentKeys.size() < 200000) s_sentKeys.insert(key);
        }
        s_sendQ.erase(s_sendQ.begin(), s_sendQ.begin() + ptrdiff_t(i));
        forget.swap(s_forgetQ);
      } else {
        s_sendQ.clear(), s_forgetQ.clear();
      }
    } else {
      s_sendQ.clear(), s_forgetQ.clear();
    }
    if (role == MP_CLIENT && s_state != MPS_IDLE && s_peer) {
      to.push_back(s_peer);
      const bool conn = s_state == MPS_CONNECTED;
      if (s_helloNow || now - s_lastHello >= (conn ? 2000 : 1000)) hello = true, s_helloNow = false, s_lastHello = now;
      if (conn && now - s_pingAt >= 1000) ping = true, s_pingAt = now;
      if (conn && now - s_lastRecv > kSilentDrop) {
        s_state = MPS_LOST;
        InvalidateLocalWorldLocked();
        s_pingMs = -1;
        Status("связь с хостом пропала — переподключаюсь", "lost the host — reconnecting");
      }
      if (s_state == MPS_CONNECTING && s_connectAt && now - s_connectAt > 30000) {
        s_connectAt = 0;
        Status("хост не отвечает 30 с: он создал лобби (мод 0.14+)? Адрес верный? Подробности — в AlienModUI.mp.log",
               "no answer from the host for 30 s: did they create a lobby (mod 0.14+)? Is the address right? Details are in AlienModUI.mp.log");
      }
      if (s_state != MPS_CONNECTED && now - s_lastStateLog >= 5000) stateLog = s_peer, s_lastStateLog = now;
    }
    if (role == MP_CLIENT && s_state == MPS_CONNECTED && s_started && s_startReq == MPM_MISSION &&
        !s_checkpointInstalling && s_checkpointReady.empty() && !(s_myMissions & (1u << s_startMission))) {
      if (now >= s_checkpointUntil) {
        s_startReq = -1;
        s_startAt = 0;
        s_checkpointDownload.Reset();
        Status("не удалось получить сохранение миссии %d от хоста", "could not receive mission %d from the host", s_startMission);
      } else if (!s_checkpointRetryAt || now >= s_checkpointRetryAt) {
        if (!s_checkpointRetryAt)
          Status("получаю сохранение миссии %d от хоста", "receiving the save for mission %d from the host", s_startMission);
        s_checkpointRetryAt = now + 5000;
        missionHost = s_peer;
        missionRequest = { s_myGen, uint8_t(s_startMission) };
      }
    }
    // тела игроков: игра идёт, свой уровень загружен (у клиента — тот же, что у хоста) — своё тело 20 раз в секунду.
    // «Зеркало» (проверка куклы) — и без лобби
    const bool onLevel = !s_myLevel.empty() && (s_myGameState == 4 || s_myGameState == 5);
    if (role == MP_CLIENT && s_state == MPS_CONNECTED) {
      if (const MpWorldLink link = ClientWorldLocked()) s_clientBoundWorld = link;
    }
    for (uint64_t id : to) {
      if (const MpWorldLink link = LinkForPeerLocked(id)) readyPeers.push_back({ id, link });
    }
    static ms_t lastWorldSnapshot = 0;
    if (!readyPeers.empty() && role == MP_HOST && !s_worldFacts.entries.empty() && now >= s_worldSendAt &&
        now - lastWorldSnapshot >= 150) {
      worldSnapshot.reserve(s_worldFacts.entries.size());
      for (const auto& entry : s_worldFacts.entries) worldSnapshot.push_back(entry.fact);
      s_worldSendAt = now + 2000;
      lastWorldSnapshot = now;
    } else if (!readyPeers.empty() && role == MP_CLIENT && !s_worldReports.empty() && now >= s_clientWorldReportAt) {
      worldReports.swap(s_worldReports);
      s_clientWorldReportAt = now + 250;
    }
    if (role == MP_CLIENT && s_state == MPS_CONNECTED && s_peer && s_started && s_hostWorld) {
      const MpWorldLink link{ s_hostWorld, ClientWorldLocked().clientLoad };
      if (s_readySent.world != link.world || s_readySent.clientLoad != link.clientLoad || now - s_readySentAt >= 2000) {
        readyMessage = { s_peer, link };
        s_readySent = link;
        s_readySentAt = now;
      }
    }
    bodies = !readyPeers.empty();
    const bool unclaimed = bodies && s_settled && !AlienAssignedLocked();
    sendHostAlien = role == MP_HOST && unclaimed;
    PupCaptureHostAlien(sendHostAlien);
    const bool receiveHostAlien = role == MP_CLIENT && unclaimed && s_lobbyView.size() >= 2;
    static bool receivedHostAlienAllowed = false;
    if (receivedHostAlienAllowed && !receiveHostAlien) PupForgetHostAlien();
    receivedHostAlienAllowed = receiveHostAlien;
    const bool sendNpcs = role == MP_HOST && bodies && s_settled;
    PupCaptureNpcs(sendNpcs);
    static ms_t s_npcSendAt = 0;
    if (sendNpcs && now - s_npcSendAt >= 100) npcBody = true, s_npcSendAt = now;  // NPC — 10 Гц
    myAvatar = s_avatar;  // и хост выбирает, кем играть
    const bool ghost = !s_mpDisabled.load() && onLevel && PupGhostOn();
    PupSetActive(bodies || ghost, myAvatar);
    if ((bodies || ghost) && now - s_bodyAt >= kStateEvery) body = true, s_bodyAt = now;
    lvl = PupLevelHash(s_myLevel), me = s_me;
    if (bodies && myAvatar == AV_ALIEN) alienEvents.swap(s_localAlienEvents);
    else s_localAlienEvents.clear();
    // кем играю (для куклы у других): кампания и выживание — выбранный персонаж, «Последний выживший» — Эллен;
    // «Экипаж» — по своей модели (JACKET_DALLAS...), не узнали — Эллен
    ident = s_lobbyMode == MPM_SURVIVOR                                     ? kCharIdent[std::clamp(s_myChar, 1, kMpCharCount) - 1]
            : MpCampaignMode(s_lobbyMode) ? "AMANDA"
                                                                        : "RIPLEY";
    const bool namedCampaign = myAvatar == AV_HUMAN && MpCampaignMode(s_lobbyMode) && MpNamedCampaignSkin(s_skin);
    if (namedCampaign) ident = s_skin == MP_SKIN_SAMUELS ? "SAMUELS" : "TAYLOR";
    PupPreferSamuels(namedCampaign && s_skin == MP_SKIN_SAMUELS);
    identWeak = s_lobbyMode == MPM_TWOTEAMS;
    if (ident + (identWeak ? "?" : "") == s_identSent) ident.clear();
    else s_identSent = ident + (identWeak ? "?" : "");
    if (s_selfTest == 1 && now - s_selfAt > 3000) {
      s_selfTest = 3;
      Status("самопроверка: пакет самому себе не вернулся за 3 с (Steam может не пускать пакеты себе — проверь вдвоём)",
             "self-test: no packet back in 3 s (Steam may refuse packets to yourself — test with a partner)");
    }
  }
  for (uint64_t id : accept) {
    const bool ok = VSlot<SessionFn>(s_net, NET_ACCEPT)(s_net, id);
    MpLog("AcceptP2PSessionWithUser(%llu): %s", static_cast<unsigned long long>(id), ok ? "ok" : "false");
  }
  for (const auto& k : kicks) {
    const uint8_t why = uint8_t(k.second);
    Send(k.first, W_KICK, &why, 1, P2P_RELIABLE);
  }
  if (bye) Send(bye, W_BYE, nullptr, 0, P2P_RELIABLE);
  if (s_mpDisabled.load()) return;  // takeover: прощальные пакеты ушли — дальше сеть не ведём
  if (stateLog) LogSession(stateLog);
  if (missionHost) Send(missionHost, W_MISSION_REQUEST, &missionRequest, sizeof missionRequest, P2P_RELIABLE);
  if (readyMessage.id) Send(readyMessage.id, W_READY, &readyMessage.link, sizeof readyMessage.link, P2P_RELIABLE);
  bool self;
  {
    Lk l;
    self = s_selfReq, s_selfReq = false;
  }
  if (self) SelfTest();
  if (hello && !to.empty()) SendHello(to[0]);
  const uint32_t t = uint32_t(now);
  uint32_t sent = 0;
  for (uint64_t id : to) {
    if (!lobby.empty()) Send(id, W_LOBBY, lobby.data(), lobby.size(), P2P_RELIABLE);
    if (ping) Send(id, W_PING, &t, 4, P2P_UNRELIABLE);
  }
  for (const WorldPeer& peer : readyPeers) {
    for (size_t i = 0; i < worldSnapshot.size(); i += MpWorldSync::kBatch) {
      const size_t count = std::min(MpWorldSync::kBatch, worldSnapshot.size() - i);
      Send(peer.id, W_WORLD_STATE, worldSnapshot.data() + i, count * sizeof(worldSnapshot[0]),
           P2P_RELIABLE, kChan, peer.link);
    }
    if (!worldReports.empty() && !Send(peer.id, W_WORLD_STATE, worldReports.data(),
                                    worldReports.size() * sizeof(worldReports[0]), P2P_RELIABLE, kChan, peer.link)) {
      Lk lock;
      if (lock.owned && MpWorldAccepts(LinkForPeerLocked(peer.id), peer.link))
        for (const auto& fact : worldReports)
          if (s_worldReports.size() < MpWorldSync::kBatch &&
              std::none_of(s_worldReports.begin(), s_worldReports.end(),
                           [&](const auto& pending) { return MpWorldSync::SameTarget(fact, pending); }))
            s_worldReports.push_back(fact);
    }
    for (size_t i = 0; i < forget.size(); i += kTrigPerPacket)
      Send(peer.id, W_FORGET, forget.data() + i, std::min(kTrigPerPacket, forget.size() - i) * sizeof(WTrig), P2P_RELIABLE, kChan, peer.link);
    for (size_t i = 0; i < trig.size(); i += kTrigPerPacket) {
      const size_t k = std::min(kTrigPerPacket, trig.size() - i);
      if (Send(peer.id, W_TRIG, trig.data() + i, k * sizeof(WTrig), P2P_RELIABLE, kChan, peer.link)) sent += uint32_t(k);
    }
  }
  if (sent) {
    Lk l;
    s_sent += sent;
  }
  if (!ident.empty()) PupSetMyIdentity(ident.c_str(), identWeak);
  for (const auto& event : alienEvents)
    for (const WorldPeer& peer : readyPeers)
      Send(peer.id, W_ACT, &event, sizeof event, P2P_RELIABLE, kChan, peer.link);
  {  // хост: какие роли есть в выбранном режиме (миссии, карте) — по моделям уровней, когда выбор сменился
    int mode = 0, mission = 1;
    std::string map, key;
    bool need = false;
    {
      Lk l;
      if (s_role == MP_HOST) {
        mode = s_lobbyMode, mission = s_lobbyMission, map = s_lobbyMap;
        key = std::to_string(mode) + "/" + std::to_string(mission) + "/" + map;
        need = key != s_rolesKey;
      }
    }
    if (need) {
      std::string lvl;
      if (mode == MPM_SURVIVOR)
        for (const MpMap& mm : MpSurvivorMaps())
          if (mm.id == map) lvl = mm.level;
      const uint8_t roles = ModeRoles(mode, mission, lvl);
      Lk l;
      s_rolesKey = key;
      if (roles != s_lobbyRoles) {
        s_lobbyRoles = roles, s_lobbyDirty = true;
        MpLog("roles on the levels of %s: human%s%s%s", MpModeName(mode), (roles >> AV_ALIEN) & 1 ? ", Alien" : "",
              (roles >> AV_ANDROID) & 1 ? ", android" : "", (roles >> AV_FACEHUGGER) & 1 ? ", facehugger" : "");
      }
    }
  }
  if (now - s_missionsAt >= 10000 && me) {  // свои сохранения миссий — раз в 10 с
    const uint32_t ms = ScanMissions(me);
    Lk l;
    s_missionsAt = now;
    if (ms != s_myMissions) {
      s_myMissions = ms;
      s_helloNow = true;  // хост увидит, какие миссии у меня есть
      int cnt = 0;
      for (int n = 1; n <= kMpMissionCount; n++) cnt += (ms >> n) & 1;
      MpLog("mission saves: %d of %d (mask %05X)", cnt, kMpMissionCount, unsigned(ms));
    }
  }
  if (body) {
    std::vector<uint8_t> st;
    if (myAvatar != AV_SPECTATOR && PupEncodeLocal(myAvatar, me, lvl, st) && bodies)
      for (const WorldPeer& peer : readyPeers) Send(peer.id, W_STATE, st.data(), st.size(), P2P_UNRELIABLE, kChan, peer.link);
    if (sendHostAlien && PupEncodeHostAlien(lvl, st))
      for (const WorldPeer& peer : readyPeers) Send(peer.id, W_AI_ALIEN, st.data(), st.size(), P2P_UNRELIABLE, kChan, peer.link);
  }
  if (npcBody) {
    std::vector<std::vector<uint8_t>> batches;
    if (PupEncodeNpcs(lvl, batches))
      for (const std::vector<uint8_t>& batch : batches)
        for (const WorldPeer& peer : readyPeers) Send(peer.id, W_NPC, batch.data(), batch.size(), P2P_UNRELIABLE, kChan, peer.link);
  }
  if (s_saveReq.exchange(false)) SaveCfg();
}

DWORD WINAPI NetThread(void*) {
  Interceptor::IgnoreCurrentThread();
  int errs = 0;
  while (!s_stop) {
    if (!Safe([] { NetTick(); }) && errs++ < 5) Log("err: mp network tick (memory access)");
    Sleep(15);
  }
  Safe([] { UpdateLobbyPresence(false); });
  return 0;
}

void SelfTest() {  // сетевой поток
  uint64_t me;
  uint32_t nonce;
  {
    Lk l;
    if (!s_steamOk || !s_me) return Status("Steam ещё не найден", "Steam not found yet");
    me = s_me;
    nonce = s_selfNonce = uint32_t(NowMs()) ^ 0x5A17u;
    s_selfTest = 1;
    s_selfAt = NowMs();
  }
  const bool ok = Send(me, W_SELF, &nonce, 4, P2P_RELIABLE, kSelfChan);
  Lk l;
  if (!ok) {
    s_selfTest = 3;
    Status("самопроверка: SendP2PPacket вернул false — Steam не принял пакет", "self-test: SendP2PPacket returned false — Steam refused the packet");
  } else {
    Status("самопроверка: пакет ушёл, жду его обратно...", "self-test: packet sent, waiting for it to come back...");
  }
}

// выгнать (под s_mx): пакет KICK и из списка
void KickLocked(uint64_t id, int why) {
  s_kickQ.push_back({ id, why });
  for (size_t i = 0; i < s_members.size(); i++)
    if (s_members[i].id == id) {
      MpLog("%s: %s (%llu)", why == KICK_BANNED ? "BANNED" : "KICKED", s_members[i].name.c_str(), static_cast<unsigned long long>(id));
      s_members.erase(s_members.begin() + ptrdiff_t(i));
      break;
    }
  s_memberCount = int(s_members.size());
  s_lobbyDirty = true;
}

}  // namespace

uint64_t MpParseId(const char* text) { return text ? ParseId(text) : 0; }

void MpOpenInviteOverlay() {  // UI thread, no Steam calls under the multiplayer lock.
  {
    Lk l;
    if (!l.owned || s_mpDisabled || s_role != MP_HOST || !s_lobbyOpen || s_members.size() >= kMpMaxClients) return;
  }
  const HMODULE dll = GetModuleHandleA("steam_api.dll");
  if (!dll) return;
  const auto clientFn = reinterpret_cast<SteamGetFn>(GetProcAddress(dll, "SteamClient"));
  const auto userFn = reinterpret_cast<SteamHandleFn>(GetProcAddress(dll, "SteamAPI_GetHSteamUser"));
  const auto pipeFn = reinterpret_cast<SteamHandleFn>(GetProcAddress(dll, "SteamAPI_GetHSteamPipe"));
  const addr client = clientFn ? clientFn() : 0;
  const int user = userFn ? userFn() : 0, pipe = pipeFn ? pipeFn() : 0;
  if (client && user && pipe) {
    if (const addr friends = VSlot<SteamGetFriendsFn>(client, kClientGetFriends)(client, user, pipe, "SteamFriends018")) {
      VSlot<SteamInviteOverlayFn>(friends, kFriends018InviteOverlay)(friends, InviteCommand().c_str());
      MpLog("Steam invite overlay requested");
      return;
    }
  }
  MpLog("Steam invite overlay unavailable; in-game friend list available");
}

void MpSetSurvivorMap(const std::string& id) {
  Lk l;
  if (id == s_lobbyMap) return;
  s_lobbyMap = id.substr(0, 40);
  s_lobbyDirty = true;
  MpLog("lobby: survivor map %s", s_lobbyMap.c_str());
}

// карты выживания — из менеджера плейлистов игры *(G0+0x68): хеш-карта +0x24 {ShortGuid id, плейлист}; у плейлиста
// +0x10 id ("ChallengeMap12"), +0x14 ключ названия ("A1_DLC05_CH_TITLE_15" — номер DLC), +0x20 картинка ("pack5_m1.dds" —
// номер карты в DLC), +0x2c строка уровня ("Production\DLC\ChallengeMap12"). Названия DLC: 1 Corporate Lockdown,
// 2 Trauma, 3 Safe Haven, 4 Lost Contact, 5 The Trigger
static std::string CStr(addr p, size_t max = 64) {
  std::string s;
  if (!p) return s;
  for (size_t i = 0; i < max; i++) {
    const char c = rd<char>(p + i);
    if (!c) break;
    if (c < 32 || c > 126) return std::string();
    s += c;
  }
  return s;
}
std::vector<MpMap> MpSurvivorMaps() {
  std::vector<MpMap> out;
  Safe([&] {
    const addr g0 = rp(VA(va::GameGlobals));
    const addr pm = g0 ? rp(g0 + 0x68) : 0;
    if (!pm) return;
    const addr arr = rp(pm + 0x24);
    const uint32_t n = std::min<uint32_t>(rd<uint32_t>(pm + 0x28), 256), empty = rd<uint32_t>(pm + 0x2c);
    static const char* const kPack[] = { "?", "Corporate Lockdown", "Trauma", "Safe Haven", "Lost Contact", "The Trigger" };
    for (uint32_t i = 0; i < n; i++) {
      const uint32_t key = rd<uint32_t>(arr + i * 8);
      const addr pl = rp(arr + i * 8 + 4);
      if (key == empty || !pl) continue;
      const std::string id = CStr(rp(pl + 0x10)), title = CStr(rp(pl + 0x14)), pic = CStr(rp(pl + 0x20));
      if (id.rfind("ChallengeMap", 0) != 0 && id.rfind("SalvageMode", 0) != 0) continue;
      const addr lv = rp(pl + 0x2c);
      MpMap m;
      m.id = id;
      m.level = lv ? CStr(rp(lv)) : std::string();
      int pack = 0, num = 0;
      if (title.rfind("A1_DLC0", 0) == 0 && title.size() > 7) pack = title[7] - '0';
      const size_t mp = pic.find("_m");
      if (mp != std::string::npos && mp + 2 < pic.size()) num = pic[mp + 2] - '0';
      char b[96];
      if (pack >= 1 && pack <= 5) {
        if (num > 0 && id.rfind("SalvageMode", 0) != 0) std::snprintf(b, sizeof b, TR("%s — карта %d", "%s — map %d"), kPack[pack], num);
        else std::snprintf(b, sizeof b, "%s", kPack[pack]);
      } else {
        std::snprintf(b, sizeof b, TR("%s (без DLC)", "%s (no DLC)"), id.c_str());
      }
      m.name = b;
      out.push_back(m);
    }
  });
  std::sort(out.begin(), out.end(), [](const MpMap& a, const MpMap& b) { return a.name < b.name; });
  return out;
}
std::string MpMapName(const std::string& id) {
  for (const MpMap& m : MpSurvivorMaps())
    if (m.id == id) return m.name;
  return id;
}
bool MpGameMenuOn() { return s_gameMenu && !s_mpDisabled; }
bool MpDisabled() { return s_mpDisabled.load(); }
bool MpSetDisabled(bool off) {
  Lk lock;
  const bool previous = s_mpDisabled.load();
  if (!lock.owned || previous == off) return previous;
  if (off) {
    if (s_role == MP_CLIENT && s_state != MPS_IDLE) s_byeTo = s_peer;
    for (const Member& member : s_members) s_kickQ.push_back({member.id, KICK_CLOSED});
    s_members.clear();
    s_lobbyView.clear();
    s_memberCount = 0;
    s_role = MP_OFF;
    s_state = MPS_IDLE;
    s_lobbyOpen = false;
    s_started = false;
    s_avatarDone = false;
    s_startReq = -1;
    s_startAt = 0;
    s_acceptQ.clear();
    s_localAlienEvents.clear();
    s_selfReq = false;
    ResetWorldTrafficLocked();
    g_forceRetreatRequested = false;
    PupSetActive(false, s_avatar);
    PupClear("multiplayer disabled");
  }
  s_mpDisabled = off;
  const auto path = Ini();
  WritePrivateProfileStringW(L"mp", L"role", L"0", path.c_str());
  WritePrivateProfileStringW(L"mp", L"enabled", off ? L"0" : L"1", path.c_str());
  return previous;
}
int MpRole() { return s_role.load(); }
int MpState() { return s_state.load(); }
bool MpSessionInProgress() {
  if (s_mpDisabled.load() || !s_started) return false;
  const int role = s_role;
  return role == MP_HOST ? s_lobbyOpen.load() : role == MP_CLIENT && s_state != MPS_IDLE;
}
bool MpAtCampaignPlank() {
  if (!MpSessionInProgress() || !AtAirportPlank(5.f)) return false;
  Lk lock;
  return lock.owned && MpCampaignMode(s_lobbyMode) && _stricmp(s_myLevel.c_str(), "HAB_Airport") == 0;
}
int MpLocalCampaignSkin() {
  if (!s_started || !s_avatarDone || s_mpDisabled.load()) return MP_SKIN_AMANDA;
  Lk lock;
  if (!lock.owned || !s_started || !s_avatarDone || s_mpDisabled.load() ||
      s_avatar != AV_HUMAN || !MpCampaignMode(s_lobbyMode) || !MpNamedCampaignSkin(s_skin) ||
      s_myLevel.empty()) return MP_SKIN_AMANDA;
  if (s_role == MP_HOST && s_lobbyOpen) return s_skin;
  if (s_role == MP_CLIENT && s_state == MPS_CONNECTED &&
      _stricmp(s_myLevel.c_str(), s_lobbyLevel.c_str()) == 0) return s_skin;
  return MP_SKIN_AMANDA;
}
bool MpSpectating() { return MpSessionInProgress() && s_avatar == AV_SPECTATOR; }
bool MpCanChangeCameraView() { return MpSessionInProgress() && s_avatar == AV_ALIEN && s_avatarDone; }
bool MpMatchActive() {
  if (s_mpDisabled.load() || !s_started) return false;
  const int role = s_role;
  if (role == MP_HOST ? !s_lobbyOpen : role != MP_CLIENT || s_state != MPS_CONNECTED) return false;
  Lk l;
  return !s_mpDisabled.load() && s_started && (!l.owned || !s_myLevel.empty());
}
void MpRequestRetreat(uint64_t target) {
  if (s_mpDisabled.load()) return;
  WRetreat packet{};
  uint64_t to = 0;
  MpWorldLink world;
  {
    Lk l;
    if (!s_started || s_myLevel.empty() || !target || s_avatar != AV_HUMAN) return;
    packet = {target, PupLevelHash(s_myLevel)};
    if (s_role == MP_HOST && s_lobbyOpen) {
      const Member* m = MemberLocked(target);
      if (m && m->avatar == AV_ALIEN) to = target;
    } else if (s_role == MP_CLIENT && s_state == MPS_CONNECTED) to = s_peer;
    world = LinkForPeerLocked(to);
  }
  if (world && Send(to, W_RETREAT, &packet, sizeof packet, P2P_RELIABLE, kChan, world)) {
    MpLog("native fire retreat -> Alien owner %llu", static_cast<unsigned long long>(target));
  }
}
static void QueueAlienEvent(uint8_t kind, uint8_t value, uint64_t victim) {
  Lk lock;
  if (!lock.owned || s_mpDisabled || !s_avatarDone || s_avatar != AV_ALIEN || !LocalWorldReadyLocked() ||
      (s_role == MP_HOST ? !s_lobbyOpen : s_role != MP_CLIENT || s_state != MPS_CONNECTED)) return;
  if (victim && s_role == MP_HOST) {
    const Member* member = MemberLocked(victim);
    if (!member || member->avatar != AV_HUMAN || !LinkForPeerLocked(victim)) return;
  }
  if (s_localAlienEvents.size() < 24) s_localAlienEvents.push_back({s_me, victim, kind, value});
}
void MpSendAlienVoice(int type) {
  if (type >= 0 && type < 12) QueueAlienEvent(ACT_VOICE, uint8_t(type), 0);
}
void MpSendAlienCapture(uint64_t victim) {
  if (victim) QueueAlienEvent(ACT_CAPTURE, 0, victim);
}
bool MpAlienGameplay() {
  if (s_mpDisabled.load()) return false;
  Lk l;
  return s_avatarDone && s_started && s_avatar == AV_ALIEN && !s_myLevel.empty() &&
      (s_role == MP_HOST ? s_lobbyOpen.load() : s_role == MP_CLIENT && s_state == MPS_CONNECTED);
}
size_t MpSearchHumanPeers(uint64_t* ids, size_t capacity) {
  Lk lock;
  size_t count = 0;
  const auto collect = [&](const auto& members) {
    for (const auto& member : members) {
      if (count == capacity) break;
      if (member.id && member.id != s_me && member.avatar == AV_HUMAN &&
          (!s_proxy.load() || member.id != s_proxyHost)) ids[count++] = member.id;
    }
  };
  if (s_role == MP_HOST && s_lobbyOpen) collect(s_members);
  if (s_role == MP_CLIENT && s_state == MPS_CONNECTED) collect(s_lobbyView);
  return count;
}
bool MpAlienHandoffPending() {
  if (s_avatarDone || s_avatar != AV_ALIEN || !MpSessionInProgress()) return false;
  int state = 0;
  Safe([&] {
    const addr globals = rp(VA(va::GameGlobals)), game = globals ? rp(globals + 0x48) : 0;
    if (game) state = rd<int>(game + 8);
  });
  return state == 4 || state == 5;
}
bool MpAvatarLocked() {
  if (s_mpDisabled.load()) return false;
  if (!s_avatarDone || !s_started) return false;
  const int role = s_role;
  Lk l;
  const bool in = role == MP_CLIENT ? s_state == MPS_CONNECTED : role == MP_HOST && s_lobbyOpen;
  return in && s_avatar != AV_HUMAN && !s_myLevel.empty();
}

const char* MpOutName(uint32_t guid) {
  const MpOutNameRow* b = std::begin(kMpOutNames);
  const MpOutNameRow* e = std::end(kMpOutNames);
  const MpOutNameRow* it = std::lower_bound(b, e, guid, [](const MpOutNameRow& o, uint32_t g) { return o.guid < g; });
  return it != e && it->guid == guid ? it->name : nullptr;
}

MpSnap MpSnapshot() {
  MpSnap s;
  s.role = s_role, s.state = s_state, s.tap = s_tap, s.suppress = s_suppress, s.gameMenu = s_gameMenu;
  s.lobbyOpen = s_lobbyOpen, s.started = s_started;
  Lk l;
  s.steam = s_steamOk;
  s.name = s_name;
  s.me = s_me;
  s.lobbyLevel = s_lobbyLevel;
  s.lobbyMode = s_lobbyMode, s.lobbyDiff = s_lobbyDiff, s.lobbyMap = s_lobbyMap, s.lobbyChar = s_lobbyChar;
  s.lobbyMission = s_lobbyMission, s.myMissions = s_myMissions, s.lobbyRoles = s_lobbyRoles;
  if (s.role == MP_HOST) {
    for (const Member& m : s_members) s.members.push_back({ m.id, m.name, m.avatar, false, m.chr, m.pingMs, m.missions, m.skin });
  } else {
    s.members = s_lobbyView;
  }
  s.bans = s_bans;
  s.peer = s_peer;
  s.peerName = s_hostName;
  s.pingMs = s_pingMs;
  s.selfTest = s_selfTest;
  s.status = g_lang ? s_statusEn : s_statusRu;
  s.skin = s_skin;
  s.avatar = s_avatar;
  s.myChar = s_myChar;
  s.myLevel = s_myLevel;
  s.sent = s_sent, s.recv = s_recv, s.replayed = s_replayed, s.suppressed = s_suppressed, s.captured = s_captured, s.missed = s_missed;
  s.ecxOdd = s_ecxOdd;
  s.friends = s_friendList;
  if (s_proxy.load()) s.friends.push_back({ s_proxyHost, "Proxy (solo test)", true });
  s.filtered = s_filtered, s.noisyKeys = s_noisyKeys;
  s.trig.reserve(s_jr.size());
  for (const JEntry& e : s_jr) s.trig.push_back(e.t);
  return s;
}

#ifdef ALIENMOD_DEV_TOOLS
void MpRequestLocalMission(int mission) {
  Lk l;
  if (!l.owned || s_lobbyOpen || s_state != MPS_IDLE || s_startReq >= 0 ||
      mission < 1 || mission > kMpMissionCount) {
    MpLog("local test: mission request rejected (%d)", mission);
    return;
  }
  s_startMission = mission;
  s_startDiff = 2;
  s_startReq = MPM_MISSION;
  s_startAt = 0;
  MpLog("local test: requested mission %d without a lobby", mission);
}
#endif

void MpProxyEnable(bool on) {
  Lk l;
  if (on) {
    if (!s_me) { MpLog("proxy: Steam not ready"); return; }
    s_proxyHost = 0x0110000100000001ULL;
    if (s_proxyHost == s_me) s_proxyHost++;
    s_proxyWorld = NextWorldToken();
    s_proxyLobbyAt = 0, s_proxySyncAt = 0;
    s_proxy = true;
    MpLog("proxy: solo lobby created (host %llu) — join \"Proxy (solo test)\" in the server list",
          static_cast<unsigned long long>(s_proxyHost));
    Status("прокси-лобби создано — подключись: «Proxy (solo test)» в списке серверов",
           "proxy lobby created — join \"Proxy (solo test)\" in the server list");
  } else {
    s_proxy = false;
    PupCaptureNpcs(false);
    PupCaptureHostAlien(false);
    if (s_role == MP_CLIENT && s_peer == s_proxyHost) {
      PupClear("proxy off");
      s_role = MP_OFF, s_state = MPS_IDLE, s_peer = 0, s_started = false;
    }
    MpLog("proxy: OFF");
  }
}

void MpCmd(int action, int arg, uint64_t id) {
  if (s_mpDisabled.load() && action != MPA_CLEAR) return;
  bool save = false;
  switch (action) {
    case MPA_ROLE: {
      const int r = std::clamp(arg, 0, 2);
      Lk l;
      if (r != s_role) {
        if (s_role == MP_HOST && s_lobbyOpen) {  // был хостом — лобби закрыть
          for (const Member& m : s_members) s_kickQ.push_back({ m.id, KICK_CLOSED });
          s_members.clear(), s_memberCount = 0;
          s_lobbyOpen = false, s_started = false;
        }
        if (s_role == MP_CLIENT && s_state != MPS_IDLE) s_byeTo = s_peer, s_state = MPS_IDLE, s_started = false;
        s_role = r;
        MpLog("role: %s", RoleStr(r));
      }
      save = true;
      break;
    }
    case MPA_LOBBY_OPEN: {
      Lk l;
      if (s_role == MP_CLIENT && s_state != MPS_IDLE) s_byeTo = s_peer, s_state = MPS_IDLE;
      s_role = MP_HOST;
      s_lobbyOpen = true, s_started = false;
      s_members.clear(), s_memberCount = 0;
      s_lobbyDirty = true;
      MpLog("LOBBY OPEN: host %s (%llu)", s_name.c_str(), static_cast<unsigned long long>(s_me));
      Status("лобби открыто — дай друзьям свой адрес (Steam ID) и выбери карту", "the lobby is open — give friends your address (Steam ID) and pick a map");
      save = true;
      break;
    }
    case MPA_LOBBY_CLOSE: {
      Lk l;
      if (!l.owned || s_role != MP_HOST) break;
      LeaveLobbyLocked("lobby closed");
      MpLog("LOBBY CLOSED");
      Status("лобби закрыто", "the lobby is closed");
      break;
    }
    case MPA_INVITE: {
      Lk l;
      if (!l.owned || !s_steamOk || s_role != MP_HOST || !s_lobbyOpen || s_members.size() >= kMpMaxClients ||
          MemberLocked(id) || BannedLocked(id)) break;
      const auto it = std::find_if(s_friendList.begin(), s_friendList.end(), [&](const MpFriend& f) { return f.id == id; });
      if (it != s_friendList.end()) s_inviteTo = id;
      break;
    }
    case MPA_START: {
      Lk l;
      if (s_role != MP_HOST || !s_lobbyOpen) break;
      if (s_lobbyMode == MPM_SURVIVOR && s_lobbyMap.empty()) break;
      if (s_lobbyMode == MPM_MISSION) {
        const uint32_t bit = 1u << s_lobbyMission;
        if (!(s_myMissions & bit)) {
          Status("нет своего сохранения: %s", "your save is missing: %s", MpMissionName(s_lobbyMission));
          break;
        }
      }
      s_started = true;
      s_roundEnteredLevel = false;
      s_startGen++;
      InvalidateLocalWorldLocked();
      s_startReq = s_lobbyMode, s_startDiff = s_lobbyDiff, s_startMap = s_lobbyMap, s_startChar = s_myChar;
      s_startMission = s_lobbyMission;
      s_startAt = NowMs();  // хост запускает сам — тем же путём, что клиенты
      s_sentKeys.clear();
      MpLog("START #%d: %s (%s), %u players", int(s_startGen), MpModeName(s_lobbyMode), MpDiffName(s_lobbyDiff), unsigned(s_members.size()));
      Status("начали: %s — запускается у всех", "started: %s — launching for everyone", MpModeName(s_lobbyMode));
      break;
    }
    case MPA_KICK:
    case MPA_BAN: {
      Lk l;
      if (!id) break;
      std::string name;
      if (const Member* m = MemberLocked(id)) name = m->name;
      KickLocked(id, action == MPA_BAN ? KICK_BANNED : KICK_KICKED);
      if (action == MPA_BAN && !BannedLocked(id)) s_bans.push_back({ id, name }), save = true;
      Status(action == MPA_BAN ? "%s забанен" : "%s выгнан", action == MPA_BAN ? "%s is banned" : "%s is kicked",
             name.empty() ? IdStr(id).c_str() : name.c_str());
      break;
    }
    case MPA_UNBAN: {
      Lk l;
      s_bans.erase(std::remove_if(s_bans.begin(), s_bans.end(), [&](const MpBan& b) { return b.id == id; }), s_bans.end());
      MpLog("unbanned %llu", static_cast<unsigned long long>(id));
      save = true;
      break;
    }
    case MPA_ACCEPT:
      break;
    case MPA_MODE:
    case MPA_DIFF:
    case MPA_CHAR:
    case MPA_MISSION: {
      Lk l;
      if (action == MPA_MODE) s_lobbyMode = std::clamp(arg, 0, kMpModeCount - 1);
      else if (action == MPA_DIFF) s_lobbyDiff = std::clamp(arg, 0, kMpDiffCount - 1);
      else if (action == MPA_CHAR) s_lobbyChar = std::clamp(arg, 1, kMpCharCount);
      else s_lobbyMission = std::clamp(arg, 1, kMpMissionCount);
      s_lobbyDirty = true;
      MpLog("lobby: %s, %s", MpModeName(s_lobbyMode), MpDiffName(s_lobbyDiff));
      break;
    }
    case MPA_CONNECT: {
      Lk l;
      if (!id || id == s_me) break;
      PupClear("joining a lobby");
      const bool sameHost = s_role == MP_CLIENT && id == s_peer;
      if (s_role == MP_HOST && s_lobbyOpen) {  // был хостом — лобби закрыть
        for (const Member& m : s_members) s_kickQ.push_back({ m.id, KICK_CLOSED });
        s_members.clear(), s_memberCount = 0;
        s_lobbyOpen = false;
      }
      if (s_peer && s_peer != id && s_state != MPS_IDLE) s_byeTo = s_peer;
      s_role = MP_CLIENT;
      s_hostWorld = 0;
      if (!sameHost) s_clientBoundWorld = {};
      s_readySent = {};
      InvalidateLocalWorldLocked();
      s_peer = id;
      s_state = MPS_CONNECTING;
      s_started = false;
      s_lobbyLevel.clear();
      s_lobbyView.clear();
      s_hostName.clear();
      s_pingMs = -1;
      s_helloNow = true, s_helloSent = 0;
      s_connectAt = s_lastRecv = NowMs();
      s_lastStateLog = 0;
      s_acceptQ.push_back(id);  // сессию с хостом примем сразу (если он заговорит первым)
      if (s_proxy.load() && id == s_proxyHost) {  // соло-прокси: без перезапуска уровня и смены персонажа
        s_clientBoundWorld = { s_proxyWorld, s_clientLoad };
        s_myGen = 1; s_startGen = 1;
        s_avatar = AV_HUMAN; s_avatarDone = true;
      }
      MpLog("JOIN: me %llu (%s) as %s -> host %llu", static_cast<unsigned long long>(s_me), s_name.c_str(), MpAvatarName(s_avatar),
            static_cast<unsigned long long>(id));
      Status("подключаюсь к хосту %s...", "connecting to the host %s...", IdStr(id).c_str());
      save = true;
      break;
    }
    case MPA_DISCONNECT: {
      Lk l;
      if (!l.owned || s_role != MP_CLIENT) break;
      MpLog("left the lobby");
      LeaveLobbyLocked("left the lobby");
      Status("вышел из лобби", "left the lobby");
      break;
    }
    case MPA_SELFTEST: {
      Lk l;
      s_selfReq = true;
      break;
    }
    case MPA_SKIN: {
      Lk l;
      s_skin = std::clamp(arg, 0, kMpSkinCount - 1);
      PupPreferSamuels(s_skin == MP_SKIN_SAMUELS);
      s_helloNow = true, s_lobbyDirty = true;
      save = true;
      break;
    }
    case MPA_TAP: s_tap = arg != 0, save = true; break;
    case MPA_SUPPRESS: s_suppress = arg != 0, save = true; break;
    case MPA_CAMPAIGN_HUMAN:
    case MPA_AVATAR: {
      Lk l;
      if (MpSessionInProgress()) break;
      if (action == MPA_CAMPAIGN_HUMAN) {
        if (!MpCampaignMode(s_lobbyMode) || (arg != MP_SKIN_AMANDA && !MpNamedCampaignSkin(arg))) break;
        s_skin = arg;
        PupPreferSamuels(s_skin == MP_SKIN_SAMUELS);
        s_avatar = AV_HUMAN;
      } else {
        s_avatar = std::clamp(arg, 0, AV_COUNT - 1);
      }
      s_avatarDone = false;  // на этом уровне отдадим нового
      s_helloNow = true, s_lobbyDirty = true;
      save = true;
      MpLog("my avatar: %s", MpAvatarName(s_avatar));
      break;
    }
    case MPA_GAMEMENU: s_gameMenu = arg != 0, save = true, MpLog("game menu buttons %s", arg ? "on" : "off"); break;
    case MPA_HUMANBODY:
      PupSetHumanBody(arg), save = true;
      MpLog("another human's body here: %s", PupHumanBodyName(PupHumanBody()));
      break;
    case MPA_GHOST: PupGhost(arg != 0); break;
    case MPA_MYCHAR: {
      Lk l;
      s_myChar = std::clamp(arg, 1, kMpCharCount);
      s_helloNow = true, s_lobbyDirty = true;
      save = true;
      MpLog("my Survivor character: %s", MpCharName(s_myChar));
      break;
    }
    case MPA_REPLAY: {  // arg — номер в журнале, id — (ent << 32 | out) для сверки: журнал мог сдвинуться
      Lk l;
      const auto match = [&](const JEntry& e) { return (uint64_t(e.t.ent) << 32 | e.t.out) == id; };
      const JEntry* e = arg >= 0 && size_t(arg) < s_jr.size() && match(s_jr[size_t(arg)]) ? &s_jr[size_t(arg)] : nullptr;
      for (size_t i = 0; !e && i < s_jr.size(); i++)
        if (match(s_jr[i])) e = &s_jr[i];
      if (!e) break;
      QueueReplay({ e->t.ent, e->t.inst, e->t.out, e->t.delay });
      Log("mp: replay %08X:%08X out %08X queued", unsigned(e->t.ent), unsigned(e->t.inst), unsigned(e->t.out));
      break;
    }
    case MPA_CLEAR: {
      Lk l;
      s_jr.clear();
      s_hostKeys.clear();
      s_stat.clear();
      s_rate.clear();
      s_filtered = s_noisyKeys = 0;
      s_sent = s_recv = s_replayed = s_suppressed = s_captured = s_missed = 0;
      break;
    }
    default: break;
  }
  if (save) SaveCfg();
}

void MpLogStats(int n) {  // отладка (dev\cmd.txt: mpstat): самые частые «тип сущности + выход»
  std::vector<std::pair<uint64_t, uint32_t>> v;
  {
    Lk l;
    v.assign(s_stat.begin(), s_stat.end());
  }
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
  uint64_t total = 0;
  for (const auto& e : v) total += e.second;
  Log("mp: stats — %u kinds, %llu outputs", unsigned(v.size()), static_cast<unsigned long long>(total));
  for (int i = 0; i < n && size_t(i) < v.size(); i++) {
    const uint32_t out = uint32_t(v[size_t(i)].first & 0xFFFFFFFFu);
    const char* nm = MpOutName(out);
    Log("mp: stat vt %08X out %08X %-22s %u (%.1f%%)", unsigned(v[size_t(i)].first >> 32), unsigned(out), nm ? nm : "?",
        unsigned(v[size_t(i)].second), total ? 100.0 * v[size_t(i)].second / double(total) : 0.0);
  }
}

void MpLevelReset() {
  s_avatarDone = false;
  s_localActorReady = false;
  PupResetWorld();
  s_avatarTryAt = NowMs() + 3000;  // уровень грузится — персонажей ищем чуть позже
  s_alienAvatarRetryAt = 0;
  Lk l;
  if (l.owned) {
    if (s_role == MP_CLIENT) s_clientBoundWorld = {};
    InvalidateLocalWorldLocked();
  }
  s_jr.clear();
}

namespace {

// Главный поток игры, перед SteamAPI_RunCallbacks: только здесь регистрируем и снимаем обратный вызов Steam (список
// обратных вызовов Steam не потокобезопасен — регистрация из сетевого потока подвешивала игру напарника, 01.10.2026)
// и грузим уровень (queue_level + request_next_level — как страница «Уровни»).
// запустить режим так же, как пункт меню игры (play_dlc_two_teams -> FUN_00823380): сложность FUN_00822f30, затем
// FUN_00813ee0(экран, режим) — сброс игры (FUN_007bcd40), плейлист режима, закрыть экран меню, queue_level +
// request_next_level. Экран — главное меню, если оно есть (его закрывают), иначе пустышка (FUN_00804f30 смотрит только
// +0xc «показан»). Под критической секцией интерфейса — как игра в обработчиках меню.
typedef void(__stdcall* SetDifficultyFn)(int difficulty);
typedef void(__thiscall* SelectPlaylistFn)(addr levelMgr, const char* playlistId);
typedef void(__thiscall* StartWithCharFn)(addr screen, const char* characterId);
typedef void(__thiscall* StartModeFn)(addr screen, int mode);
// загрузить сохранение по имени, как пункт меню игры (FUN_008055a0, thiscall(экран, "MSSV06"), RET 4): готов ли менеджер
// сохранений *(G0+0x78) (+0x824) — иначе его подсказка; дальше FUN_0078c910(менеджер, имя, экран->vt+0x7c())
typedef void(__thiscall* LoadSaveFn)(addr screen, const char* name);
typedef addr(__thiscall* FindOverlayFn)(addr mgr, const char* name);
enum { START_DONE, START_LATER, START_NOT_IN_MENU, START_NO_SAVE };
// выживание — как экран выбора карты: request_character_selection(id карты) -> FUN_0078bff0(менеджер уровней, id)
// (копирует id в +0x2fd), request_gameplay_start(id персонажа) -> FUN_00823d50(экран, "CharacterN"): сброс игры,
// персонаж, первый уровень выбранного плейлиста, закрыть экран, queue_level + request_next_level
int StartMode(int mode, int diff, const std::string& map, int chr, int mission, bool haveMission) {  // главный поток
  if (mode == MPM_MISSION && !haveMission) return START_NO_SAVE;
  const addr mgr = rp(VA(va::OverlayMgrPtr));
  if (!mgr) return START_LATER;
  CRITICAL_SECTION* cs = reinterpret_cast<CRITICAL_SECTION*>(mgr + 4);
  if (!TryEnterCriticalSection(cs)) return START_LATER;  // интерфейс занят — в следующем кадре
  const addr screen = Fn<FindOverlayFn>(va::FindOverlay)(mgr, "NEW_FRONTEND_MENU");
  LeaveCriticalSection(cs);
  // режимы игра запускает только из главного меню: на уровне — ждём, пока игрок выйдет в меню
  if (!screen || !rd<uint8_t>(screen + 0x28)) return START_NOT_IN_MENU;
  AlienMod::OnLevelChange("mp start");  // мод — как при смене уровня (общий замок; вне секции интерфейса)
  EnterCriticalSection(cs);
  // Movie главного меню здесь НЕ закрепляем (0.16.1 закреплял — не помогло; запуски 0.16 без этого шли). Зависания при
  // загрузке были из-за кнопок мода в меню игры (gamemenu.cpp держал объекты меню) — отпускаем их до закрытия экрана
  GameMenuReleaseNow("mp start");
  if (mode == MPM_MISSION || (mode == MPM_CAMPAIGN && haveMission)) {
    char nm[16];
    std::snprintf(nm, sizeof nm, "MSSV%02d", mode == MPM_CAMPAIGN ? 1 : std::clamp(mission, 1, kMpMissionCount));
    Fn<SetDifficultyFn>(va::SetDifficulty)(diff);
    Fn<LoadSaveFn>(va::ScreenLoadSave)(screen, nm);
  } else if (mode == MPM_SURVIVOR) {
    char cid[16];
    std::snprintf(cid, sizeof cid, "Character%d", std::clamp(chr, 1, kMpCharCount));
    const addr lm = rp(rp(VA(va::GameGlobals)) + 0x3c);
    Fn<SelectPlaylistFn>(va::SelectPlaylist)(lm, map.c_str());
    Fn<StartWithCharFn>(va::GameplayStart)(screen, cid);
  } else {
    Fn<SetDifficultyFn>(va::SetDifficulty)(diff);
    Fn<StartModeFn>(va::StartMode)(screen, mode);
  }
  LeaveCriticalSection(cs);
  return START_DONE;
}
bool s_saidNotInMenu = false;
void OnRunCallbacks(Invocation&) {
  s_mainTid = GetCurrentThreadId();
  s_mainTickAt = NowMs();
  int mode, diff, chr, mission;
  bool haveMission;
  std::vector<uint8_t> checkpoint;
  uint8_t checkpointGeneration = 0;
  std::string map;
  {
    Lk l;
    if (!l.owned) return;
    mode = s_mpDisabled.load() ? -1 : s_startReq, diff = s_startDiff, map = s_startMap, chr = s_startChar, mission = s_startMission;
    haveMission = (s_myMissions >> (mode == MPM_CAMPAIGN ? 1 : std::clamp(mission, 1, kMpMissionCount))) & 1;
    if (mode == MPM_MISSION && !haveMission && s_role == MP_CLIENT) {
      if (s_started && s_state == MPS_CONNECTED && s_myGen == s_startGen && !s_checkpointReady.empty()) {
        if (s_myGameState == 2) {
          checkpoint.swap(s_checkpointReady);
          s_checkpointInstalling = true;
          checkpointGeneration = s_myGen;
        } else if (!s_saidNotInMenu) {
          s_saidNotInMenu = true;
          Status("миссия %d получена — выйди в главное меню", "mission %d received — return to the main menu", mission);
        }
      }
      mode = -1;
    }
  }
  if (!checkpoint.empty()) {
    bool installed = false;
    Safe([&] { installed = InstallMissionCheckpoint(mission, checkpoint); });
    Lk l;
    s_checkpointInstalling = false;
    if (!l.owned) return;
    if (installed) {
      s_myMissions |= 1u << mission;
      s_missionsAt = NowMs();
      s_helloNow = true;
      MpLog("mission transfer: installed MSSV%02d.ais", mission);
    }
    if (s_role == MP_CLIENT && s_myGen == checkpointGeneration && s_startMission == mission) {
      s_saidNotInMenu = false;
      if (!installed) {
        s_startReq = -1;
        s_startAt = 0;
        Status("не удалось сохранить миссию %d в Steam", "could not save mission %d to Steam", mission);
      }
    }
  }
  if (mode >= 0) {
    int r = START_LATER;
    if (!Safe([&] { r = StartMode(mode, diff, map, chr, mission, haveMission); })) MpLog("start %d: access violation", mode), r = START_DONE;
    if (r == START_NO_SAVE) {
      Lk l;
      s_startReq = -1, s_startAt = 0;
      Status("нет своего сохранения миссии %s — её надо хоть раз начать в кампании", "no save of %s here — start it once in the campaign",
             MpMissionName(mission));
      return;
    }
    if (r == START_DONE) {
      Lk l;
      s_startReq = -1;
      s_saidNotInMenu = false;
      s_startAt = NowMs();
      if (mode == MPM_MISSION || (mode == MPM_CAMPAIGN && haveMission)) {
        int save = mode == MPM_CAMPAIGN ? 1 : mission;
        MpLog("launched %s (MSSV%02d) the game's own way", MpMissionName(save), save);
      }
      else if (mode == MPM_SURVIVOR) MpLog("launched survivor map %s as Character%d the game's own way", map.c_str(), chr);
      else MpLog("launched %s (%s) the game's own way", MpModeName(mode), MpDiffName(diff));
    } else if (r == START_NOT_IN_MENU && !s_saidNotInMenu) {
      s_saidNotInMenu = true;
      Lk l;
      s_startAt = 0;
      Status("выйди в главное меню игры — %s запустится сам", "go to the game's main menu — %s will launch by itself", MpModeName(mode));
    }
  }
  if (s_unregReq) {
    if (s_cbReg && s_steamDll)
      if (auto un = reinterpret_cast<UnregCbFn>(reinterpret_cast<void*>(GetProcAddress(s_steamDll, "SteamAPI_UnregisterCallback")))) {
        un(&s_inviteJoinCb);
        un(&s_cb);
      }
    s_cbReg = false;
    s_unregDone = true;
    return;
  }
  if (s_cbReg || !s_net || !s_steamDll || s_stop) return;
  if (auto reg = reinterpret_cast<RegCbFn>(reinterpret_cast<void*>(GetProcAddress(s_steamDll, "SteamAPI_RegisterCallback")))) {
    reg(&s_cb, kCbSessionRequest);
    reg(&s_inviteJoinCb, kCbInviteJoin);
    s_cbReg = true;
    MpLog("Steam session callback registered (game main thread %lu)", GetCurrentThreadId());
  }
}

}  // namespace

void InstallMp() {
  if (!ResolveNeed("Mp", {{"CallTriggers", va::CallTriggers}, {"LocoUpdate", va::LocoUpdate}, {"FindOverlay", va::FindOverlay}, {"OverlayMgrPtr", va::OverlayMgrPtr}, {"EntityManagerPtr", va::EntityManagerPtr}})) return;

  using Interceptor::Attach;
  LoadCfg();
  if (HMODULE dll = GetModuleHandleA("steam_api.dll"))
    if (const addr rc = addr(GetProcAddress(dll, "SteamAPI_RunCallbacks"))) Attach(rc, OnRunCallbacks, nullptr, false);
  // горячий (все выходы всех сущностей): без общего замка — только атомики и s_mx
  Attach(VA(va::CallTriggers), OnTrigEnter, OnTrigLeave, false);
  addr lockMethod = 0, unlockMethod = 0, openMethod = 0, closeMethod = 0;
  s_nativeDoorSync = ResolveSteam() && SafeRead(VA(kDoorInterface + 0x3a0), lockMethod) &&
      SafeRead(VA(kDoorInterface + 0x3a4), unlockMethod) && lockMethod == VA(kDoorLock) &&
      unlockMethod == VA(kDoorUnlock) && SafeRead(VA(kDoorInterface + 0x398), openMethod) &&
      SafeRead(VA(kDoorInterface + 0x39c), closeMethod) && openMethod == VA(kDoorOpen) && closeMethod == VA(kDoorClose);
  if (s_nativeDoorSync) {
    const bool lockHook = Attach(lockMethod, nullptr, [](Invocation& inv) {
      ObserveDoor(inv, MpWorldSync::DoorLocked);
    }, false);
    const bool unlockHook = Attach(unlockMethod, nullptr, [](Invocation& inv) {
      ObserveDoor(inv, MpWorldSync::DoorUnlocked);
    }, false);
    s_nativeDoorSync = lockHook && unlockHook;
  }
  Attach(VA(va::LocoUpdate), OnGameTick, nullptr);
  if (ResolveNeed("MP save load", {{"LoadSave", va::LoadSave}}))
    Attach(VA(va::LoadSave), [](Invocation&) {
      if (s_started && !s_mpDisabled) MpLevelReset();
    }, nullptr);
  s_thread = CreateThread(nullptr, 0, NetThread, nullptr, 0, nullptr);
}

void MpShutdown() {  // отцепление мода: попрощаться, остановить сеть, снять обратный вызов Steam
  {
    Lk l;
    if (s_role == MP_CLIENT && s_state != MPS_IDLE) s_byeTo = s_peer, s_state = MPS_IDLE;
    if (s_role == MP_HOST && s_lobbyOpen) {
      for (const Member& m : s_members) s_kickQ.push_back({ m.id, KICK_CLOSED });
      s_members.clear(), s_memberCount = 0;
      s_lobbyOpen = false;
    }
  }
  for (int i = 0; i < 10; i++) {  // сетевой поток успевает отправить BYE / KICK
    bool pending;
    {
      Lk l;
      pending = s_byeTo || !s_kickQ.empty();
    }
    if (!pending) break;
    Sleep(10);
  }
  s_stop = true;
  if (s_thread) {
    WaitForSingleObject(s_thread, 2000);
    CloseHandle(s_thread);
    s_thread = nullptr;
  }
  // обратный вызов снимает главный поток игры (OnRunCallbacks); не успел (игра стоит) — объект остаётся в памяти и молчит
  if (s_cbReg) {
    s_unregReq = true;
    for (int i = 0; i < 40 && !s_unregDone; i++) Sleep(10);
    if (!s_unregDone) s_cbDead = true, Log("mp: Steam callback left registered but muted (the game thread didn't tick)");
  }
}
