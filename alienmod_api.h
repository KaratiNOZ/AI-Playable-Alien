/* alienmod_api.h — public C ABI of the "AI Playable Alien" mod (AlienModUI.dll).
 *
 * Audience: external modules injected into AI.exe (e.g. a separate multiplayer mod).
 * Pure C, fixed-width types, natural alignment, no pointers inside structs — the layout
 * is identical for MSVC and MinGW x86 consumers. See API.md for the full guide (EN/RU).
 *
 * Discovery: GetModuleHandleW(L"AlienModUI.dll") + GetProcAddress, or enumerate modules
 * and probe AlienModApiVersion. The DLL is NEVER FreeLibrary'd by the game process:
 * after a hot-swap the old module stays loaded but reports active=0 — always check it.
 *
 * Calling convention: __cdecl (default on x86). All functions may be called from any
 * thread except DllMain. GetState/PollEvents are non-blocking; setters are atomic.
 *
 * Версия публичного C ABI мода. Чистый C, фиксированная ширина, естественное выравнивание.
 * Обнаружение: GetModuleHandleW + GetProcAddress. DLL никогда не выгружается из процесса:
 * после горячей замены старый модуль сообщает active=0. Соглашение вызова: __cdecl.
 * Полный гид: API.md (EN/RU).
 */
#ifndef ALIENMOD_API_H
#define ALIENMOD_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ALIENMOD_API_VERSION 1u

/* ---- state snapshot / снапшот состояния ---- */
typedef struct AlienModState {
  uint32_t struct_size;          /* caller sets sizeof(AlienModState); DLL overwrites with its own sizeof */
  uint32_t api_version;          /* ALIENMOD_API_VERSION of the DLL */
  uint32_t active;               /* 1 = mod hooks live; 0 = unloaded / hot-swapped away */
  uint32_t wrong_game;           /* 1 = AI.exe is not the supported Steam build */
  int32_t  cam_mode;             /* 0 Amanda, 1 Alien head, 2 Alien follow */
  int32_t  char_kind;            /* controlled character: 0 Amanda, 1 Alien, 3 facehugger */
  uint32_t inspecting;           /* hiding-place / item inspection in progress */
  uint32_t actions_allowed;      /* inspection submission gate (F) */
  int32_t  inspection_hint;      /* HUD hint id (0 none, 1 locker, 3 active, 4 cooldown, 7 item, 8 approach, 9 desk, 10 bed) */
  int32_t  cooldown_s;           /* seconds until the current hiding place can be inspected again (MP) */
  float    inspection_progress;  /* 0..1 hold-F progress */
  int32_t  network_effective;    /* effective network-play flag (override or built-in MP) */
  int32_t  network_override;     /* -1 auto, 0 forced off, 1 forced on */
  uint32_t mp_enabled;           /* built-in multiplayer enabled (0 = external takeover) */
  uint32_t mp_role;              /* 0 off, 1 host, 2 client */
  uint32_t mp_state;             /* 0 idle, 1 connecting, 2 connected, 3 lost */
  uint32_t game_stamp;           /* supported AI.exe PE TimeDateStamp */
  char     mod_version[32];      /* UTF-8, NUL-terminated */
  char     level_name[96];       /* current level, UTF-8, NUL-terminated; empty in menus */
  uint32_t npc, player, loco, hugger; /* last sampled game VAs; MAY BE STALE — validate before use */
  uint64_t tick_ms;              /* mod clock, ms */
} AlienModState;

/* ---- events / события ---- */
enum {
  AMEVT_LEVEL_CHANGE    = 1,  /* text = reason; mirrors zeroed */
  AMEVT_CHARACTER_SWITCH = 2, /* a = new char_kind, b = previous */
  AMEVT_INSPECT_START   = 3,  /* a = hint id */
  AMEVT_INSPECT_END     = 4,  /* a = hint id at end */
  AMEVT_NETWORK_CHANGE  = 5,  /* a = effective network flag */
  AMEVT_MP_STATE_CHANGE = 6,  /* a = role, b = state, text = status (EN) */
  AMEVT_ACTIONS_CHANGE  = 7,  /* a = actions allowed */
  AMEVT_MOD_UNLOAD      = 8,  /* hooks detached; module stays loaded, active becomes 0 */
  AMEVT_RESYNC          = 9   /* ring first overflowed past unread events; a = lost so far; re-read state.
                                 Later overflows: watch the lost counter returned by PollEvents. */
};

typedef struct AlienModEvent {
  uint32_t struct_size;  /* sizeof(AlienModEvent) */
  uint32_t type;         /* AMEVT_* */
  uint32_t flags;        /* reserved, 0 */
  uint64_t seq;          /* monotonic, starts at 1; resets when a new DLL version is injected */
  uint64_t time_ms;
  uint32_t a, b, c, d;   /* type-specific payload */
  char     text[64];     /* UTF-8, NUL-terminated */
} AlienModEvent;

/* ---- exports / экспорты ----
 * All __cdecl. Resolve via GetProcAddress; names are undecorated. */

uint32_t    AlienModApiVersion(void);      /* ALIENMOD_API_VERSION this DLL was built with */
const char* AlienModVersionString(void);   /* static string, valid for the process lifetime */
uint32_t    AlienModGameStamp(void);       /* supported AI.exe PE stamp */

/* Fill *out. Caller MUST set out->struct_size = sizeof(their AlienModState).
 * Returns 1 ok, 0 invalid argument/size, -1 mod inactive (header fields still filled).
 * Fields beyond the DLL's struct size are zeroed; a smaller consumer struct is copied partially. */
int32_t     AlienModGetState(AlienModState* out);

/* Copy events with seq > after_seq still retained in the 256-entry ring, oldest first.
 * *next_seq = seq of the last copied event (or after_seq when none). *lost = cumulative count
 * of events overwritten before any consumer polled them (monotonic; compare with your previous
 * value — a jump means you missed events: re-read state). Returns the number copied. */
uint32_t    AlienModPollEvents(uint64_t after_seq, AlienModEvent* buf, uint32_t max,
                               uint64_t* next_seq, uint32_t* lost);

/* Network-play flag used by inspection cooldowns: -1 auto (built-in MP), 0 forced off, 1 forced on.
 * Returns the previous mode. An external MP mod sets 1 while its own match runs. */
int32_t     AlienModSetNetworkOverride(int32_t mode);

/* Gate the inspection submission (F). Returns the previous value (0/1). */
int32_t     AlienModSetActionsAllowed(int32_t on);

/* Built-in multiplayer: 0 = takeover (graceful BYE/KICK to peers first, then all replication,
 * lobby and avatar logic stop; hooks stay installed), 1 = re-enable (role stays off).
 * Returns the previous value (0/1). Also configurable via AlienModUI.ini [mp] enabled. */
int32_t     AlienModSetMpEnabled(int32_t on);

#ifdef __cplusplus
}
#endif

#endif /* ALIENMOD_API_H */