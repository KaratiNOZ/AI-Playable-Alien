// runtime.cpp — основа вместо рантайма Frida: лог (AlienMod.log рядом с .asi + окно в ImGui), время, общий замок, setInterval,
// Safe() через векторный обработчик исключений, логирование вылетов (Process.setExceptionHandler в hot.js §0).
#include "interceptor.h"
#include "state.h"
#include "game.h"
#include <mmsystem.h>
#include <psapi.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

addr g_base = 0, g_modEnd = 0;
SafeCallFn g_safeCall = nullptr;
static uint8_t* g_resume = nullptr;

// ---------------- время ----------------
ms_t NowMs() {
  static const LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  return ms_t(c.QuadPart * 1000 / f.QuadPart);
}

// ---------------- лог: AlienMod.log рядом с DLL (инжектор показывает его в консоли) ----------------
static CRITICAL_SECTION g_logCs;
static HANDLE g_logFile = INVALID_HANDLE_VALUE;
static ms_t g_t0;
static bool g_logReady = false;
static std::deque<std::string> g_logRing;
static unsigned g_logSeq = 0;

// «дом» мода: папка и имя DLL без расширения — рядом с ней лог и .ini. Инжектор грузит копию из live\AlienModUI-123.dll
// (чтобы DLL можно было пересобирать при запущенной игре) — для неё дом всё равно исходная папка и имя AlienModUI.
static std::wstring g_modBase;
static std::wstring g_diagnosticsPath;
static std::atomic<ms_t> g_presentStart{0}, g_presentEnd{0}, g_schedulerAt{0};
static std::atomic<const char*> g_schedulerTask{nullptr};
static PVOID g_veh = nullptr;

// Independent of the ordinary log and game-state locks. In particular an
// exception might have interrupted Log() on a different thread.
static void Diagnostic(const char* fmt, ...) {
  if (g_diagnosticsPath.empty()) return;
  char buf[1024];
  SYSTEMTIME utc{};
  GetSystemTime(&utc);
  const int header = snprintf(buf, sizeof buf, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ pid=%lu tid=%lu +%lldms ",
      unsigned(utc.wYear), unsigned(utc.wMonth), unsigned(utc.wDay), unsigned(utc.wHour),
      unsigned(utc.wMinute), unsigned(utc.wSecond), unsigned(utc.wMilliseconds), GetCurrentProcessId(), GetCurrentThreadId(),
      NowMs() - g_t0);
  if (header < 0 || size_t(header) >= sizeof buf - 3) return;
  va_list ap;
  va_start(ap, fmt);
  const int body = vsnprintf(buf + header, sizeof buf - header - 2, fmt, ap);
  va_end(ap);
  int n = header + std::clamp(body, 0, int(sizeof buf) - header - 3);
  buf[n++] = '\r';
  buf[n++] = '\n';
  const HANDLE file = CreateFileW(g_diagnosticsPath.c_str(), FILE_APPEND_DATA,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return;
  DWORD written;
  WriteFile(file, buf, DWORD(n), &written, nullptr);
  CloseHandle(file);
}

struct LevelDiagnostic {
  char level[96]{}, playable[96]{}, previous[96]{};
  int state = 0;
  ms_t sampledAt = 0, changedAt = 0;
};
static LevelDiagnostic g_level;
static std::atomic_flag g_levelBusy = ATOMIC_FLAG_INIT;

static LevelDiagnostic ReadLevelDiagnostic() {
  // A fault may interrupt the writer. Never wait for it in a diagnostic.
  if (g_levelBusy.test_and_set(std::memory_order_acquire)) return {};
  const LevelDiagnostic result = g_level;
  g_levelBusy.clear(std::memory_order_release);
  return result;
}

static void DiagnosticContext(const char* reason) {
  const LevelDiagnostic level = ReadLevelDiagnostic();
  const ms_t now = NowMs();
  Diagnostic("context reason=%s world=%s state=%d playable=%s previous=%s sample_age_ms=%lld "
      "transition_age_ms=%lld cam=%d paused=%d",
      reason, level.level[0] ? level.level : "-", level.state, level.playable[0] ? level.playable : "-",
      level.previous[0] ? level.previous : "-", level.sampledAt ? now - level.sampledAt : -1,
      level.changedAt ? now - level.changedAt : -1, camMode.load(), int(g_pausePass.load()));
}

static void DiagnosticMemory(const char* reason) {
  const HANDLE process = GetCurrentProcess();
  MEMORYSTATUSEX system{};
  system.dwLength = sizeof system;
  PERFORMANCE_INFORMATION commit{};
  PROCESS_MEMORY_COUNTERS_EX local{};
  const bool haveSystem = GlobalMemoryStatusEx(&system) != FALSE;
  const bool haveCommit = GetPerformanceInfo(&commit, sizeof commit) != FALSE;
  const bool haveLocal = GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&local),
      sizeof local) != FALSE;
  const uint64_t commitFree = commit.CommitLimit > commit.CommitTotal ?
      uint64_t(commit.CommitLimit - commit.CommitTotal) * commit.PageSize : 0;
  SYSTEM_INFO limits{};
  GetSystemInfo(&limits);
  const uint64_t end = uint64_t(uintptr_t(limits.lpMaximumApplicationAddress)) + 1;
  uint64_t totalFree = 0, largestFree = 0;
  unsigned regions = 0;
  uint64_t cursor = uintptr_t(limits.lpMinimumApplicationAddress);
  for (; cursor < end;) {
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(reinterpret_cast<const void*>(uintptr_t(cursor)), &region, sizeof region)) break;
    const uint64_t next = uint64_t(uintptr_t(region.BaseAddress)) + region.RegionSize;
    if (next <= cursor) break;
    if (region.State == MEM_FREE) {
      const uint64_t bytes = std::min(next, end) - cursor;
      largestFree = std::max(largestFree, bytes);
      totalFree += bytes;
      ++regions;
    }
    cursor = next;
  }
  Diagnostic("memory reason=%s process_ok=%d physical_ok=%d commit_ok=%d private_kib=%llu working_set_kib=%llu "
      "system_commit_available_kib=%llu physical_available_kib=%llu va_free_kib=%llu "
      "va_largest_free_kib=%llu va_free_regions=%u va_scan_complete=%d",
      reason, int(haveLocal), int(haveSystem), int(haveCommit), static_cast<unsigned long long>(local.PrivateUsage / 1024),
      static_cast<unsigned long long>(local.WorkingSetSize / 1024), static_cast<unsigned long long>(commitFree / 1024),
      system.ullAvailPhys / 1024, static_cast<unsigned long long>(totalFree / 1024),
      static_cast<unsigned long long>(largestFree / 1024), regions, int(cursor >= end));
}

void DiagnosticLevel(int state, const char* name, bool inLevel) {
  char world[sizeof g_level.level];
  snprintf(world, sizeof world, "%s", *name ? name : "-");
  if (g_levelBusy.test_and_set(std::memory_order_acquire)) return;
  const ms_t now = NowMs();
  const bool changed = !g_level.sampledAt || g_level.state != state || strcmp(g_level.level, world) != 0;
  if (changed) {
    strcpy(g_level.level, world);
    g_level.state = state;
    g_level.changedAt = now;
  }
  if (inLevel && strcmp(g_level.playable, world) != 0) {
    strcpy(g_level.previous, g_level.playable);
    strcpy(g_level.playable, world);
  }
  g_level.sampledAt = now;
  g_levelBusy.clear(std::memory_order_release);
  if (!changed) return;
  Log("level context: state=%d world=%s playable=%d", state, world, int(inLevel));
  DiagnosticContext("level_change");
  DiagnosticMemory("level_change");
}

static void DiagnosticPoolBlocks(addr pool) {
  // 0x008A9CF0 walks 26 free lists of 8 bytes at +0xA4. The block header's
  // low bit is a flag and the next pointer is at +4. Sample without taking
  // the game's allocator lock. A changing list can make the sample partial.
  struct FreeBin { uint32_t head, limit; };
  FreeBin bins[26]{}, confirmed[26]{};
  const HANDLE process = GetCurrentProcess();
  const auto read = [process](addr address, void* out, size_t size) {
    return ReadProcessMemory(process, reinterpret_cast<const void*>(address), out, size, nullptr) != FALSE;
  };
  uint32_t fields[4]{};
  if (!read(pool + 8, fields, sizeof fields) || !read(pool + 0xa4, bins, sizeof bins)) {
    Diagnostic("pool blocks pool_id=6 snapshot=unreadable");
    return;
  }
  uint64_t free = 0;
  uint32_t largest = 0;
  unsigned count = 0;
  bool complete = true;
  for (const FreeBin& bin : bins) {
    for (addr node = bin.head; node;) {
      uint32_t header[2]{};
      if (count >= 1024 || !read(node, header, sizeof header) || header[1] == node) {
        complete = false;
        break;
      }
      const uint32_t size = header[0] & ~1u;
      if (size < sizeof header) {
        complete = false;
        break;
      }
      free += size;
      largest = std::max(largest, size);
      ++count;
      node = header[1];
    }
    if (!complete) break;
  }
  const bool headsMatch = read(pool + 0xa4, confirmed, sizeof confirmed) && memcmp(bins, confirmed, sizeof bins) == 0;
  Diagnostic("pool blocks pool_id=6 min_alignment=%u active_blocks=%u field14=%08X free_block_count=%u "
      "listed_free_bytes=%llu largest_listed_block_bytes=%u traversal_complete=%d heads_match=%d",
      fields[0], fields[1], fields[3], count, static_cast<unsigned long long>(free), largest, int(complete), int(headsMatch));
}

static void OnPoolFailure(Invocation& inv) {
  const addr caller = InGame(inv.ra) ? ToVA(inv.ra) : 0;
  const unsigned poolId = inv.arg[0];
  addr pool = 0, vtable = 0, allocator = 0;
  if (poolId == 6 && SafeRead(VA(va::Pool6Ptr), pool) && pool &&
      SafeRead(pool, vtable) && InGame(vtable)) SafeRead(vtable + 0xc, allocator);
  // Both call sites observed while loading Tech_Comms. Leave other sizes unknown.
  const int request = poolId != 6 ? -1 : caller == 0x00a4db44 ? 232 : caller == 0x006a9395 ? 104 : -1;
  const addr allocatorVa = InGame(allocator) ? ToVA(allocator) : 0;
  Diagnostic("pool failure path pool_id=%u caller_va=%08X pool=%08X pool_vtable_va=%08X allocator_va=%08X "
      "request_bytes=%d alignment=%d",
      poolId, unsigned(caller), unsigned(pool), InGame(vtable) ? unsigned(ToVA(vtable)) : 0,
      unsigned(allocatorVa), request, request > 0 ? 8 : -1);
  if (request > 0 && allocatorVa == 0x008aad70) DiagnosticPoolBlocks(pool);
  // Some resource loaders retry. Bound the expensive snapshots across a burst.
  static std::atomic<ms_t> lastSnapshot{0};
  const ms_t now = NowMs();
  ms_t last = lastSnapshot.load();
  if ((!last || now - last >= 2000) && lastSnapshot.compare_exchange_strong(last, now)) {
    DiagnosticContext("pool_failure");
    DiagnosticMemory("pool_failure");
  }
}

void InstallRuntimeDiagnostics() {
  if (!ResolveNeed("RuntimeDiagnostics", {{"PoolFailureFn", va::PoolFailureFn}, {"Pool6Ptr", va::Pool6Ptr}})) return;

  const addr entry = va::PoolFailureFn;
  constexpr uint64_t signature = 0x0c8b08458bec8b55ULL;
  uint64_t actual = 0;
  const bool attached = SafeRead(VA(entry), actual) && actual == signature &&
      Interceptor::Attach(VA(entry), OnPoolFailure, nullptr, false);
  Diagnostic("pool failure observer: %s va=%08X", attached ? "registered" : "unavailable", unsigned(entry));
}

void DiagnosticPresentBegin() { g_presentStart = NowMs(); }
void DiagnosticPresentEnd() { g_presentEnd = NowMs(); }
const std::wstring& ModBase() { return g_modBase; }
static std::wstring ComputeModBase(HMODULE self) {
  wchar_t full[MAX_PATH];
  GetModuleFileNameW(self, full, MAX_PATH);
  std::wstring p = full;
  const size_t slash = p.find_last_of(L'\\');
  std::wstring dir = slash == std::wstring::npos ? L"." : p.substr(0, slash);
  std::wstring base = slash == std::wstring::npos ? p : p.substr(slash + 1);
  if (size_t dot = base.find_last_of(L'.'); dot != std::wstring::npos) base.resize(dot);
  if (dir.size() >= 5 && _wcsicmp(dir.c_str() + dir.size() - 5, L"\\live") == 0) {  // копия инжектора
    dir.resize(dir.size() - 5);
    if (size_t dash = base.find(L'-'); dash != std::wstring::npos) base.resize(dash);
  }
  // лог по имени DLL: AlienMod.dll -> AlienMod.log, AlienModUI.dll -> AlienModUI.log, DevTools .asi -> AlienMod.log
  if (base.rfind(L"AlienMod", 0) != 0) base = L"AlienMod";
  return dir + L"\\" + base;
}

void LogOpen(HMODULE self) {
  InitializeCriticalSection(&g_logCs);
  g_t0 = NowMs();
  g_modBase = ComputeModBase(self);
  g_diagnosticsPath = g_modBase + L".diagnostics.log";
  Diagnostic("log opened mod_base=%08X", unsigned(uintptr_t(self)));
  std::wstring path = g_modBase + L".log";
  // лог прошлой версии (горячая замена мода, перезапуск игры) — рядом, .prev.log: в нём то, что было до замены
  MoveFileExW(path.c_str(), (g_modBase + L".prev.log").c_str(), MOVEFILE_REPLACE_EXISTING);
  g_logFile = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  g_logReady = true;
  SYSTEMTIME utc{};
  GetSystemTime(&utc);
  Log("session start: pid=%lu module=%08X UTC=%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", GetCurrentProcessId(),
      unsigned(uintptr_t(self)), unsigned(utc.wYear), unsigned(utc.wMonth), unsigned(utc.wDay),
      unsigned(utc.wHour), unsigned(utc.wMinute), unsigned(utc.wSecond), unsigned(utc.wMilliseconds));
  DiagnosticMemory("session_start");
}

void Log(const char* fmt, ...) {
  // форматируем ДО замка: если в аргументах окажется битый указатель игры, упадём (и Safe поймает) без удержания замка
  char buf[1024];
  int n = snprintf(buf, sizeof buf, "[%9.3f] ", double(NowMs() - g_t0) / 1000.0);
  va_list ap;
  va_start(ap, fmt);
  int m = vsnprintf(buf + n, sizeof buf - n - 3, fmt, ap);
  va_end(ap);
  n += std::max(0, std::min(m, int(sizeof buf) - n - 4));
  buf[n++] = '\r';
  buf[n++] = '\n';
  buf[n] = 0;
  OutputDebugStringA(buf);
  if (!g_logReady) return;
  EnterCriticalSection(&g_logCs);
  if (g_logFile != INVALID_HANDLE_VALUE) {
    DWORD w;
    WriteFile(g_logFile, buf, DWORD(n), &w, nullptr);
  }
  buf[n - 2] = 0;  // без \r\n — для окна лога в ImGui
  g_logRing.emplace_back(buf);
  if (g_logRing.size() > 400) g_logRing.pop_front();
  g_logSeq++;
  LeaveCriticalSection(&g_logCs);
}

void LogClose() {  // мод отцеплен: файл лога отпускаем (новая DLL откроет его заново)
  if (g_veh) RemoveVectoredExceptionHandler(g_veh), g_veh = nullptr;
  Diagnostic("session detached");
  if (!g_logReady) return;
  EnterCriticalSection(&g_logCs);
  if (g_logFile != INVALID_HANDLE_VALUE) CloseHandle(g_logFile), g_logFile = INVALID_HANDLE_VALUE;
  LeaveCriticalSection(&g_logCs);
}

// копия последних строк лога для ImGui (свой замок, общий замок мода не нужен)
unsigned LogRingCopy(std::vector<std::string>& out, unsigned haveSeq) {
  if (!g_logReady) return 0;
  EnterCriticalSection(&g_logCs);
  unsigned seq = g_logSeq;
  if (seq != haveSeq) out.assign(g_logRing.begin(), g_logRing.end());
  LeaveCriticalSection(&g_logCs);
  return seq;
}

// ---------------- общий замок ----------------
static CRITICAL_SECTION g_js;
void JsLock() { EnterCriticalSection(&g_js); }
void JsUnlock() { LeaveCriticalSection(&g_js); }

// ---------------- состояние потока ----------------
static DWORD g_tls = TLS_OUT_OF_INDEXES;
ThreadState* TS(bool create) {
  if (g_tls == TLS_OUT_OF_INDEXES) return nullptr;
  auto* t = static_cast<ThreadState*>(TlsGetValue(g_tls));
  if (!t && create) {
    t = static_cast<ThreadState*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(ThreadState)));
    if (t) TlsSetValue(g_tls, t);
  }
  return t;
}

// ---------------- исполняемая память под заглушки ----------------
static uint8_t* g_code = nullptr;
static size_t g_codeUsed = 0;
enum { kCodeSize = 0x10000 };
uint8_t* CodeAlloc(size_t n) {
  if (!g_code) g_code = static_cast<uint8_t*>(VirtualAlloc(nullptr, kCodeSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  n = (n + 15) & ~size_t(15);
  if (!g_code || g_codeUsed + n > kCodeSize) return nullptr;
  uint8_t* p = g_code + g_codeUsed;
  g_codeUsed += n;
  return p;
}

bool Readable(const MEMORY_BASIC_INFORMATION& m) {
  const DWORD R = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
  return m.State == MEM_COMMIT && !(m.Protect & (PAGE_GUARD | PAGE_NOACCESS)) && (m.Protect & R);
}

// ---------------- Safe: охрана ----------------
static void*& ExceptionListRef() { return reinterpret_cast<void*&>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->ExceptionList); }

extern "C" void __cdecl GuardEnter(uint32_t esp, uint32_t ebp) {
  ThreadState* t = TS(true);
  if (!t) return;
  if (t->gdepth < kMaxGuards) t->guards[t->gdepth] = { esp, ebp, ExceptionListRef() };
  t->gdepth++;
}
extern "C" void __cdecl GuardLeave() {
  ThreadState* t = TS(false);
  if (t && t->gdepth > 0) t->gdepth--;
}
extern "C" void __cdecl GuardFault() {
  ThreadState* t = TS(false);
  if (!t || t->gdepth <= 0) return;
  if (t->gdepth <= kMaxGuards) ExceptionListRef() = t->guards[t->gdepth - 1].exList;  // кадры SEH прерванного кода мертвы
  t->gdepth--;
}

// int SafeCall(fn, arg): сохраняет ebx/esi/edi/ebp и слово управления FPU, регистрирует охрану, вызывает fn(arg).
// При ошибке доступа обработчик переставляет esp/ebp/eip на метку resume -> возврат 0.
static void BuildSafeCall() {
  uint8_t* s = CodeAlloc(96);
  if (!s) return;
  Asm a{ s };
  a.b({ 0x55, 0x89, 0xE5, 0x53, 0x56, 0x57 });  // push ebp; mov ebp,esp; push ebx; push esi; push edi
  a.b({ 0x83, 0xEC, 0x04, 0xD9, 0x7D, 0xF0 });  // sub esp,4; fnstcw [ebp-16]
  a.b({ 0x55, 0x8D, 0x45, 0xF0, 0x50 });        // push ebp; lea eax,[ebp-16]; push eax
  a.call(reinterpret_cast<const void*>(&GuardEnter));
  a.b({ 0x83, 0xC4, 0x08 });                    // add esp,8
  a.b({ 0xFF, 0x75, 0x0C, 0xFF, 0x55, 0x08 });  // push [ebp+12]; call [ebp+8]
  a.b({ 0x83, 0xC4, 0x04 });                    // add esp,4
  a.call(reinterpret_cast<const void*>(&GuardLeave));
  a.b({ 0xB8, 0x01, 0x00, 0x00, 0x00 });        // mov eax,1
  uint8_t* epilogue = a.p;
  a.b({ 0x83, 0xC4, 0x04, 0x5F, 0x5E, 0x5B, 0x5D, 0xC3 });  // add esp,4; pop edi; pop esi; pop ebx; pop ebp; ret
  g_resume = a.p;
  a.b({ 0xDB, 0xE3, 0xD9, 0x6D, 0xF0 });        // fninit; fldcw [ebp-16]
  a.call(reinterpret_cast<const void*>(&GuardFault));
  a.b({ 0x31, 0xC0, 0xEB });                    // xor eax,eax; jmp epilogue
  *a.p = uint8_t(epilogue - (a.p + 1));
  a.p++;
  FlushInstructionCache(GetCurrentProcess(), s, size_t(a.p - s));
  g_safeCall = reinterpret_cast<SafeCallFn>(s);
}

// цепочка адресов возврата в коде игры со стека (для разбора вылетов)
void LogStackChain(const char* tag, uint32_t esp) {
  char chain[240];
  int n = 0, k = 0;
  const uint32_t* sp = reinterpret_cast<const uint32_t*>(uintptr_t(esp));
  for (int i = 0; i < 512 && k < 12; i++) {
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery(sp + i, &m, sizeof m) || !Readable(m)) break;
    const uint32_t v = sp[i];
    if (InGame(v)) n += snprintf(chain + n, sizeof chain - n, " %08X", unsigned(ToVA(v))), k++;
  }
  chain[n] = 0;
  Log("%s, stack:%s", tag, n ? chain : " -");
}
// исключение C++ игры (0xE06D7363): без обработчика игра зовёт terminate() -> abort() (Windows: код 0x40000015 в _abort).
// Пишем, какого типа и откуда брошено — первые 20
static void LogCppThrow(EXCEPTION_POINTERS* ep) {
  static LONG s_n = 0;
  const EXCEPTION_RECORD* er = ep->ExceptionRecord;
  if (InterlockedIncrement(&s_n) > 20 || er->NumberParameters < 3) return;
  char type[96] = "?";
  const uintptr_t ti = er->ExceptionInformation[2];
  auto rdp = [](uintptr_t a, uintptr_t& v) {
    return a && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(a), &v, sizeof v, nullptr);
  };
  uintptr_t cta = 0, ct = 0, td = 0;
  if (rdp(ti + 0xc, cta) && rdp(cta + 4, ct) && rdp(ct + 4, td) && td) {
    char name[sizeof type]{};
    if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(td + 8), name, sizeof name - 1, nullptr))
      memcpy(type, name, sizeof type);
  }
  char chain[200];
  int n = 0, k = 0;
  uint32_t stack[256]{};
  SIZE_T bytes = 0;
  ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(uintptr_t(ep->ContextRecord->Esp)),
      stack, sizeof stack, &bytes);
  for (size_t i = 0; i < bytes / sizeof stack[0] && k < 10; i++) {
    const uint32_t v = stack[i];
    if (InGame(v)) n += snprintf(chain + n, sizeof chain - n, " %08X", unsigned(ToVA(v))), k++;
  }
  chain[n] = 0;
  Diagnostic("exception C++ first-chance type=%s stack_game_va:%s", type, n ? chain : " -");
}

static LONG CALLBACK Veh(EXCEPTION_POINTERS* ep) {
  DWORD code = ep->ExceptionRecord->ExceptionCode;
  if (code == 0xE06D7363) {
    const DWORD le = GetLastError();
    LogCppThrow(ep);
    SetLastError(le);
    return EXCEPTION_CONTINUE_SEARCH;
  }
  switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: case EXCEPTION_ILLEGAL_INSTRUCTION: case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO: case EXCEPTION_DATATYPE_MISALIGNMENT: case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: break;
    default: return EXCEPTION_CONTINUE_SEARCH;
  }
  DWORD le = GetLastError();
  CONTEXT* c = ep->ContextRecord;
  ThreadState* t = TS(false);
  if (t && t->gdepth > 0 && t->gdepth <= kMaxGuards) {
    const GuardRec& r = t->guards[t->gdepth - 1];
    c->Esp = r.esp;
    c->Ebp = r.ebp;
    c->Eip = DWORD(uintptr_t(g_resume));
    SetLastError(le);
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  static LONG s_logged = 0;
  const LONG count = InterlockedIncrement(&s_logged);
  const addr gameVa = InGame(c->Eip) ? ToVA(c->Eip) : 0;
  const bool knownPoolCrash = gameVa == 0x00a4db4c && code == EXCEPTION_ACCESS_VIOLATION && c->Eax == 0;
  if (count <= 50 || knownPoolCrash) {
    const auto& record = *ep->ExceptionRecord;
    const bool memory = (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR) && record.NumberParameters >= 2;
    // цепочка вызовов: адреса возврата в коде игры со стека (для разбора — DEVELOPERS.md)
    char chain[200];
    int n = 0, k = 0;
    uint32_t stack[256]{};
    SIZE_T bytes = 0;
    ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(uintptr_t(c->Esp)), stack, sizeof stack, &bytes);
    for (size_t i = 0; i < bytes / sizeof stack[0] && k < 8; i++) {
      const uint32_t v = stack[i];
      if (InGame(v)) n += snprintf(chain + n, sizeof chain - n, " %08X", unsigned(ToVA(v))), k++;
    }
    chain[n] = 0;
    const char* task = g_schedulerTask.load();
    Diagnostic("exception first-chance code=%08lX pc=%08lX game_va=%08X access=%s address=%08X "
        "eax=%08lX ebx=%08lX ecx=%08lX edx=%08lX esi=%08lX edi=%08lX esp=%08lX ebp=%08lX scheduler=%s stack_game_va:%s",
        code, c->Eip, unsigned(gameVa),
        !memory ? "-" : record.ExceptionInformation[0] == 0 ? "read" : record.ExceptionInformation[0] == 1 ? "write" : "execute",
        memory ? unsigned(record.ExceptionInformation[1]) : 0u,
        c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Esp, c->Ebp, task ? task : "-", n ? chain : " -");
    DiagnosticContext("exception");
    if (knownPoolCrash || (memory && count <= 3)) DiagnosticMemory("exception");
  }
  SetLastError(le);
  return EXCEPTION_CONTINUE_SEARCH;
}

// ---------------- setInterval ----------------
struct Task { int period; const char* name; void (*fn)(); ms_t next; int errs; };
static std::vector<Task> g_tasks;
void Every(int periodMs, const char* name, void (*fn)()) { g_tasks.push_back({ periodMs, name, fn, 0, 0 }); }

static std::atomic<bool> g_schedStop{ false };
static HANDLE g_schedThread = nullptr;
static HANDLE g_watchdogThread = nullptr;
static DWORD WINAPI SchedThread(void*) {
  Interceptor::IgnoreCurrentThread();
  timeBeginPeriod(1);
  while (!g_schedStop) {
    ms_t now = NowMs();
    g_schedulerAt = now;
    for (Task& t : g_tasks) {
      if (now < t.next) continue;
      t.next = now + t.period;
      g_schedulerTask = t.name;
      JsLock();
      bool ok = Safe([&] { t.fn(); });
      JsUnlock();
      g_schedulerTask = nullptr;
      if (!ok && t.errs++ < 5) Log("err: задача %s (ошибка доступа к памяти)", t.name);
    }
    Sleep(1);
  }
  timeEndPeriod(1);
  return 0;
}
static DWORD WINAPI WatchdogThread(void*) {
  Interceptor::IgnoreCurrentThread();
  unsigned reported = 0;
  while (!g_schedStop) {
    Sleep(500);
    if (g_schedStop) break;
    const ms_t now = NowMs();
    auto age = [now](ms_t t) { return t ? (now > t ? now - t : 0) : -1; };
    const ms_t game = age(g_gameTickAt), render = age(g_presentEnd), start = age(g_presentStart), sched = age(g_schedulerAt);
    const unsigned stalled = (sched >= 5000 ? 1u : 0u) |
        (start >= 0 && (render >= 5000 || (render < 0 && start >= 5000)) ? 2u : 0u) |
        (game >= 5000 && render >= 0 && render < 5000 && camMode && !g_pausePass ? 4u : 0u);
    if (stalled == reported) continue;
    const char* task = g_schedulerTask.load();
    Diagnostic("watchdog %s flags=%u (1=scheduler 2=render 4=game-update) game_ms=%lld present_begin_ms=%lld "
        "present_end_ms=%lld scheduler_ms=%lld task=%s cam=%d pause_pass=%d",
        stalled ? "possible stall (pause/loading possible)" : "recovered", stalled,
        game, start, render, sched, task ? task : "-", camMode.load(), int(g_pausePass.load()));
    DiagnosticContext(stalled ? "watchdog_stall" : "watchdog_recovered");
    if (stalled) DiagnosticMemory("watchdog_stall");
    reported = stalled;
  }
  return 0;
}
void StartScheduler() {
  g_schedThread = CreateThread(nullptr, 0, SchedThread, nullptr, 0, nullptr);
  g_watchdogThread = CreateThread(nullptr, 0, WatchdogThread, nullptr, 0, nullptr);
}
bool StopScheduler() {  // отцепление мода: задачи больше не зовутся (ждём, пока текущая досчитает)
  g_schedStop = true;
  if (g_watchdogThread) {
    WaitForSingleObject(g_watchdogThread, 1000);
    CloseHandle(g_watchdogThread);
    g_watchdogThread = nullptr;
  }
  if (!g_schedThread) return true;
  const bool ok = WaitForSingleObject(g_schedThread, 5000) == WAIT_OBJECT_0;
  CloseHandle(g_schedThread);
  g_schedThread = nullptr;
  return ok;
}

bool RuntimeInit() {
  InitializeCriticalSection(&g_js);
  g_tls = TlsAlloc();
  if (g_tls == TLS_OUT_OF_INDEXES) return false;
  BuildSafeCall();
  if (!g_safeCall) return false;
  g_veh = AddVectoredExceptionHandler(1, Veh);
  if (g_veh) Diagnostic("exception monitoring started game_base=%08X", unsigned(g_base));
  return g_veh != nullptr;
}
