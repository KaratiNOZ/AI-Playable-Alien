# AI Playable Alien — Public Mod API / Публичный API мода

Integration guide for external modules injected into `AI.exe` (e.g. a separate multiplayer mod).
The API is a stable **C ABI** exported by `AlienModUI.dll`; the header is [`alienmod_api.h`](alienmod_api.h).

Интеграция для внешних модулей, внедрённых в `AI.exe` (например, отдельный мультиплеер-мод).
API — стабильный **C ABI**, экспортируемый `AlienModUI.dll`; заголовок — [`alienmod_api.h`](alienmod_api.h).

---

## 1. Discovery / Обнаружение

**EN.** The mod DLL is named `AlienModUI.dll` (hot-swap copies may be `AlienModUI-<tick>.dll` under `live\`).
Resolve the exports with `GetModuleHandleW` + `GetProcAddress`; if the handle is not found, enumerate the
process modules (`EnumProcessModules` / Toolhelp) and probe `AlienModApiVersion` on each candidate.
All new exports are undecorated `__cdecl` names; `AlienModUnload` (stdcall, used by the injector) also exists.

**RU.** DLL мода называется `AlienModUI.dll` (копии горячей замены — `AlienModUI-<tick>.dll` в `live\`).
Получите экспорты через `GetModuleHandleW` + `GetProcAddress`; если модуль не найден, переберите модули
процесса (`EnumProcessModules` / Toolhelp) и проверьте `AlienModApiVersion` на каждом кандидате.
Все новые экспорты — недекорированные имена `__cdecl`; также есть `AlienModUnload` (stdcall, для инжектора).

```c
#include <windows.h>
#include "alienmod_api.h"

typedef uint32_t (*ApiVersionFn)(void);
typedef int32_t  (*GetStateFn)(AlienModState*);

HMODULE mod = GetModuleHandleW(L"AlienModUI.dll");
ApiVersionFn ver = (ApiVersionFn)GetProcAddress(mod, "AlienModApiVersion");
if (!ver || ver() != ALIENMOD_API_VERSION) { /* incompatible or absent */ }
```

## 2. Quickstart / Быстрый старт

**EN.** Poll loop: read the state snapshot, drain events, react. Never call the API from `DllMain`.

**RU.** Цикл опроса: читайте снапшот состояния, забирайте события, реагируйте. Не зовите API из `DllMain`.

```c
AlienModState st;
AlienModEvent ev[64];
uint64_t seq = 0, next = 0;
uint32_t lost = 0, prev_lost = 0;

for (;;) {
    st.struct_size = sizeof st;
    int32_t r = AlienModGetState(&st);
    if (r == -1) { /* mod unloaded / hot-swapped: re-discover the module */ }
    if (r == 1) {
        uint32_t n = AlienModPollEvents(seq, ev, 64, &next, &lost);
        for (uint32_t i = 0; i < n; ++i) {
            switch (ev[i].type) {
            case AMEVT_LEVEL_CHANGE:    /* st.level_name, ev[i].text = reason */ break;
            case AMEVT_INSPECT_START:   /* ... */ break;
            case AMEVT_NETWORK_CHANGE:  /* ev[i].a = effective network flag */ break;
            case AMEVT_RESYNC:          /* missed events: re-read state */ break;
            }
        }
        seq = next;
        if (lost != prev_lost) { /* ring overflowed: re-read state */ prev_lost = lost; }
    }
    Sleep(50);
}
```

## 3. Calling convention & layout / Соглашение вызова и layout

**EN.** x86 only (the game is 32-bit). All API functions are `__cdecl`. Structs use fixed-width types
with natural alignment, no `bool`, no pointers, no `#pragma pack` — MSVC and MinGW produce identical
layouts. `AlienModState` is 224 bytes, `AlienModEvent` is 112 bytes (enforced by `static_assert` in the DLL).
Every struct starts with `struct_size`: the caller sets `sizeof` of **their** header version; the DLL
copies `min(its sizeof, your struct_size)` bytes and zeroes any tail beyond its own size. This makes
older consumers survive newer DLLs (additive-only policy, §10).

**RU.** Только x86 (игра 32-битная). Все функции API — `__cdecl`. Структуры: фиксированная ширина,
естественное выравнивание, без `bool`, указателей и `#pragma pack` — layout одинаков у MSVC и MinGW.
`AlienModState` — 224 байта, `AlienModEvent` — 112 (проверяется `static_assert` в DLL). Каждая структура
начинается с `struct_size`: потребитель ставит `sizeof` **своей** версии заголовка; DLL копирует
`min(свой sizeof, ваш struct_size)` и обнуляет хвост за пределами своего размера. Старые потребители
переживают новые DLL (политика additive-only, §10).

## 4. State & events / Состояние и события

**EN.** `AlienModGetState` returns 1 (ok), 0 (bad argument/size), −1 (mod inactive — header fields still
filled). Field reference:

| Field | Meaning |
|---|---|
| `active` | hooks live; 0 after unload/hot-swap (the module stays loaded!) |
| `wrong_game` | AI.exe is not the supported Steam build (stamp `game_stamp`) |
| `cam_mode` | 0 Amanda, 1 Alien head, 2 Alien follow |
| `char_kind` | controlled character: 0 Amanda, 1 Alien, 3 facehugger |
| `inspecting`, `inspection_hint`, `inspection_progress`, `cooldown_s` | hiding-place/item inspection HUD state |
| `actions_allowed` | inspection submission gate (F) |
| `network_effective` | effective network-play flag (override or built-in MP) |
| `network_override` | −1 auto, 0 forced off, 1 forced on |
| `mp_enabled`, `mp_role`, `mp_state` | built-in multiplayer: enabled, 0 off/1 host/2 client, 0 idle/1 connecting/2 connected/3 lost |
| `mod_version`, `level_name` | UTF-8 strings; level empty in menus |
| `npc`, `player`, `loco`, `hugger` | last sampled game VAs — **may be stale**, validate vtables before use |
| `tick_ms` | mod clock, ms |

Events (`AlienModPollEvents`): 256-entry ring, monotonic `seq` from 1. Types: `LEVEL_CHANGE` (text=reason),
`CHARACTER_SWITCH` (a=new, b=old), `INSPECT_START`/`INSPECT_END` (a=hint), `NETWORK_CHANGE` (a=flag),
`MP_STATE_CHANGE` (a=role, b=state, text=status EN), `ACTIONS_CHANGE` (a=allowed), `MOD_UNLOAD`,
`RESYNC` (first ring overflow past unread events; a=lost so far). `lost` is cumulative — a jump means
you missed events: re-read the state. `seq` resets when a new DLL version is injected (§8).

**RU.** `AlienModGetState` возвращает 1 (ок), 0 (неверный аргумент/размер), −1 (мод неактивен — поля
заголовка всё равно заполнены). Назначение полей — в таблице выше (комментарии заголовка дублируют).
События: кольцо на 256 записей, монотонный `seq` с 1. Типы: `LEVEL_CHANGE` (text=причина),
`CHARACTER_SWITCH` (a=новый, b=прежний), `INSPECT_START`/`INSPECT_END` (a=подсказка), `NETWORK_CHANGE`
(a=флаг), `MP_STATE_CHANGE` (a=роль, b=состояние, text=статус EN), `ACTIONS_CHANGE` (a=разрешено),
`MOD_UNLOAD`, `RESYNC` (первое переполнение кольца мимо непрочитанных событий; a=lost на тот момент).
`lost` накопительный — скачок значит, что события потеряны: перечитайте состояние. `seq` сбрасывается
при внедрении новой версии DLL (§8).

## 5. Thread contract / Контракт потоков

**EN.** Every export may be called from any thread **except `DllMain`** (loader lock). `GetState` and
`PollEvents` are non-blocking (a leaf critical section, never the game lock). Setters are atomic stores
or queue work for the game thread. The snapshot reads atomics and per-frame mirrors only: `npc/player/
loco/hugger` are sampled once per main-loop frame and may lag or be stale after level changes — treat
them as hints and validate before dereferencing. MP fields are best-effort (the MP lock has a 1 s
bail-out). Events are appended by the producers, including the game loop, the Steam network thread
and API action setters. Polling copies the buffered events on the caller's thread.

**RU.** Любой экспорт можно звать из любого потока, **кроме `DllMain`** (замок загрузчика). `GetState`
и `PollEvents` неблокирующие (листовой критический раздел, никогда не игровой замок). Сеттеры — атомарные
записи или очередь в поток игры. Снапшот читает только атомики и покадровые зеркала: `npc/player/loco/
hugger` снимаются раз в кадр главного цикла, могут отставать и устаревать после смены уровня — считайте
их подсказками и проверяйте перед разыменованием. MP-поля best-effort (у замка MP есть выход через 1 с).
События пишут игровой цикл, сетевой поток Steam и сеттеры API. Опрос копирует события из буфера
в потоке того, кто вызвал API.

## 6. Network override & action gating / Флаг сети и запрет действий

**EN.** Inspection cooldowns (2 min per hiding-place group) apply only when `network_effective` is 1.
By default it follows the local Alien's role in the built-in MP match. An external multiplayer mod sets
`AlienModSetNetworkOverride(1)` while its own match runs and `(0)`/`(-1)` otherwise — cooldowns and
network-dependent look behavior then follow your flag. `AlienModSetActionsAllowed(0)` gates the
inspection submission (F) without touching the rest of the mod; both setters return the previous value.
An active built-in match or override `(1)` also prevents replay recording, playback and photo mode
time changes. If a match starts during a replay, playback returns to the live scene and an in-progress
recording ends as a draft.

**RU.** Кулдауны осмотра (2 мин на группу укрытий) действуют только при `network_effective == 1`.
По умолчанию флаг следует за локальной ролью Чужого во встроенном MP-матче. Внешний мультиплеер-мод ставит
`AlienModSetNetworkOverride(1)` на время своего матча и `(0)`/`(-1)` вне его — кулдауны и сетевое
поведение взгляда тогда следуют вашему флагу. `AlienModSetActionsAllowed(0)` запрещает осмотр (F),
не трогая остальной мод; оба сеттера возвращают прежнее значение.
Активный встроенный матч или override `(1)` также блокирует запись и просмотр повтора и изменение
скорости времени в фоторежиме. Если матч начался во время повтора, просмотр возвращается в игру,
а текущая запись завершается как черновик.

## 7. Built-in MP takeover / Отключение встроенного мультиплеера

**EN.** The mod ships its own Steam P2P multiplayer. To take networking over completely:

- Runtime: `AlienModSetMpEnabled(0)` closes the lobby, queues BYE/KICK for its peers, clears pending
  level starts and world events, and releases network avatars on the game tick. Hooks stay installed
  for re-enabling with `(1)`, which leaves the role off. The built-in menu is hidden in this build.
- Install-time: `AlienModUI.ini` → `[mp] enabled=0` (read at startup; the API setter also persists it).

While disabled, `MpAlienGameplay()`-driven behavior (cooldowns, avatar lock, retreat relay) is off;
use the network override (§6) to drive cooldowns from your own match state.

**RU.** В моде есть свой Steam P2P мультиплеер. Чтобы полностью забрать сеть себе:

- В рантайме `AlienModSetMpEnabled(0)` закрывает лобби, ставит в очередь BYE/KICK для участников,
  убирает отложенный запуск уровня и сетевые события. Сетевые аватары освобождаются на игровом тике.
  Хуки остаются установленными для повторного включения через `(1)`. Роль при этом остаётся выключенной.
  Встроенное меню мультиплеера в этой сборке скрыто.
- При установке: `AlienModUI.ini` → `[mp] enabled=0` (читается при старте; сеттер API тоже сохраняет его).

Пока выключено, поведение от `MpAlienGameplay()` (кулдауны, замок аватара, ретрансляция отступления)
не работает; управляйте кулдаунами через флаг сети (§6) из состояния своего матча.

## 8. Hot-reload semantics / Горячая замена

**EN.** The injector detaches the old DLL (`AlienModUnload`) and injects a new copy. The old module is
**never `FreeLibrary`'d** (the game may still sit in its trampolines), so your `HMODULE` and function
pointers stay valid — but the old copy reports `active=0` and emits `MOD_UNLOAD`. A new DLL starts with
a fresh event ring (`seq` from 1). Consumer rules: check `active` every loop; on `active=0` or a `seq`
discontinuity, re-discover the module and reset your cursor; never cache pointers across a reload.

**RU.** Инжектор отцепляет старую DLL (`AlienModUnload`) и внедряет новую копию. Старый модуль
**никогда не `FreeLibrary`'ится** (игра может стоять в его трамплинах), поэтому ваш `HMODULE` и
указатели на функции остаются валидными — но старая копия сообщает `active=0` и пишет `MOD_UNLOAD`.
Новая DLL начинает с чистого кольца событий (`seq` с 1). Правила потребителя: проверяйте `active`
каждый цикл; при `active=0` или разрыве `seq` заново найдите модуль и сбросьте курсор; не кешируйте
указатели через перезагрузку.

## 9. Coexistence with your own hooks / Сосуществование с вашими хуками

**EN.** The mod hooks `IDXGISwapChain::Present` (MinHook) and the game `WndProc` for its ImGui overlay.
If your module draws its own overlay, chain rather than replace: the mod already coexists with a second
ImGui overlay (`AlienIsolation.DevTools.asi`) this way. Input: the mod blocks game input while its menu
is open or while playing as the Alien — read `char_kind`/`cam_mode` and the UI state before forwarding
keys. One copy of the mod per process is enforced by a named mutex; your module needs no such lock.
Do not call game functions from the render thread while the mod holds its game lock — follow the same
thread contract (§5).

**RU.** Мод хукает `IDXGISwapChain::Present` (MinHook) и `WndProc` игры для своего ImGui-оверлея.
Если ваш модуль рисует свой оверлей, встраивайтесь в цепочку, а не заменяйте: мод уже сосуществует со
вторым ImGui-оверлеем (`AlienIsolation.DevTools.asi`) именно так. Ввод: мод блокирует ввод игры, пока
открыто его меню или пока играешь за Чужого — читайте `char_kind`/`cam_mode` и состояние UI, прежде чем
пробрасывать клавиши. Одна копия мода на процесс защищена именованным мьютексом; вашему модулю такой
замок не нужен. Не зовите функции игры из потока рендера, пока мод держит игровой замок, — соблюдайте
контракт потоков (§5).

## 10. Versioning policy / Политика версионирования

**EN.** `ALIENMOD_API_VERSION` (header macro and `AlienModApiVersion()`) changes only on breaking
changes. Additive fields/events keep the version; consumers pass `struct_size`, so older binaries keep
working. `AlienModVersionString()` is the mod release version (`version.h` in the source tree);
`AlienModGameStamp()` is the supported `AI.exe` PE stamp — compare it with your target build. The
release zip ships `alienmod_api.h` and this document next to the DLL.

**RU.** `ALIENMOD_API_VERSION` (макрос заголовка и `AlienModApiVersion()`) меняется только при ломающих
изменениях. Добавленные поля/события версию не меняют; потребитель передаёт `struct_size`, поэтому
старые бинарники продолжают работать. `AlienModVersionString()` — версия релиза мода (`version.h` в
исходниках); `AlienModGameStamp()` — поддерживаемый штамп PE `AI.exe`, сверяйте со своей сборкой.
Релизный zip содержит `alienmod_api.h` и этот документ рядом с DLL.

---

*Source: `api.cpp`, `alienmod_api.h`, `version.h`; design notes in `DEVELOPERS.md` (RU).
Tests: `dev/test_api.py`. / Исходники: `api.cpp`, `alienmod_api.h`, `version.h`; заметки дизайна в
`DEVELOPERS.md`. Тесты: `dev/test_api.py`.*
