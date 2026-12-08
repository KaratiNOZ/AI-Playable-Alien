#include "game.h"
#include "interceptor.h"
#include "mp.h"
#include "state.h"

#include <cmath>
#include <cstring>
#include <vector>

const std::wstring& ModBase();

namespace {
constexpr size_t kPayloadSize = 0x200000;
constexpr addr kTick = 0x007c7a50, kPrepare = 0x007a90b0, kLoad = 0x0078c910;
constexpr addr kBusy = 0x0077b630, kSetState = 0x0077b770, kCanSave = 0x00933a10;
constexpr addr kWriteResult = 0x007b2bb0, kReadResult = 0x007b2730, kProgression = 0x0079af70;
constexpr int kCurrent = 0xace, kPrevious = 0xad2;

struct Location { uint32_t level; V3 position; };
struct SlotHeader { char magic[4]; Location location; };
static_assert(sizeof(SlotHeader) == 20);
struct Frame { Location location; addr character, body; };
enum class Operation { Idle, Save, Load };

std::atomic<bool> s_enabled{false};
bool s_quiesced = false;
addr s_storage = 0;
Operation s_work = Operation::Idle;
addr s_manager = 0;
uint8_t s_current = 0, s_previous = 0;
char s_slotDigit = 0;
bool s_redirected = false, s_finishing = false, s_skipped = false;
Location s_target{};
Frame s_departure{}, s_stable{};
ms_t s_deadline = 0, s_since = 0;
bool s_transition = false;
Operation s_requested = Operation::Idle;
ms_t s_requestedAt = 0;
std::vector<uint8_t> s_bytes;

float Distance(const V3& a, const V3& b) {
  const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
  return std::sqrt(x * x + y * y + z * z);
}

bool Valid(const Location& location) {
  const V3& p = location.position;
  return location.level <= 4096 && std::abs(p.x) < 100000.f &&
         std::abs(p.y) < 100000.f && std::abs(p.z) < 100000.f;
}

bool PlayerFrame(Frame& out) {
  bool found = false;
  Safe([&] {
    const addr globals = rp(VA(va::GameGlobals)), game = globals ? rp(globals + 0x48) : 0;
    if (!game) return;
    const int state = rd<int>(game + 8);
    if (state != 4 && state != 5) return;
    const addr manager = rp(globals + 0x3c), level = manager ? rp(manager + 0x40) : 0;
    const addr players = rp(globals + 8);
    if (!level || !players || !rd<uint32_t>(players + 0x84)) return;
    const addr list = rp(players + 0x80), playerEntity = list ? rp(list) : 0;
    if (!playerEntity) return;
    for (int i = 0; i < 18; ++i) {
      const addr entry = VA(va::ActiveChars) + i * 0xb0;
      if (rp(entry) != playerEntity) continue;
      const addr controller = rp(entry + 0xc), body = controller ? rp(controller + 0x10) : 0;
      if (!body) return;
      out = {{rd<uint32_t>(level + 4), rv3(playerEntity + 0x70)}, playerEntity, body};
      found = Valid(out.location);
      return;
    }
  });
  return found;
}

std::wstring SlotPath() { return ModBase() + L".quick.aqs"; }

bool WriteSlot() {
  const std::wstring path = SlotPath(), temporary = path + L".tmp";
  HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  const SlotHeader header{{'A', 'Q', 'S', '1'}, s_target};
  DWORD count = 0;
  const bool written = WriteFile(file, &header, sizeof header, &count, nullptr) && count == sizeof header &&
    WriteFile(file, s_bytes.data(), kPayloadSize, &count, nullptr) && count == kPayloadSize && FlushFileBuffers(file);
  CloseHandle(file);
  if (written && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    return true;
  DeleteFileW(temporary.c_str());
  return false;
}

bool ReadSlot(uint32_t level) {
  HANDLE file = CreateFileW(SlotPath().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  DWORD count = 0;
  SlotHeader header{};
  LARGE_INTEGER size{};
  s_bytes.resize(kPayloadSize);
  const bool ok = GetFileSizeEx(file, &size) && size.QuadPart == sizeof header + kPayloadSize &&
    ReadFile(file, &header, sizeof header, &count, nullptr) && count == sizeof header &&
    !std::memcmp(header.magic, "AQS1", 4) && Valid(header.location) && header.location.level == level &&
    ReadFile(file, s_bytes.data(), kPayloadSize, &count, nullptr) && count == kPayloadSize;
  CloseHandle(file);
  if (ok) s_target = header.location;
  return ok;
}

void Return(Invocation& inv, addr result, uint16_t args) {
  inv.replaceRet(result);
  inv.skip = true;
  inv.skipPop = args;
}

bool MatchesSlot(const char* name) {
  return name && ((s_slotDigit == '0' && !_stricmp(name, "CHSV00.AIS")) ||
                  (s_slotDigit == '1' && !_stricmp(name, "CHSV01.AIS")));
}

void FileWriteHook(Invocation& inv) {
  if (s_work != Operation::Save || inv.ecx != s_storage ||
      (inv.ra != VA(0x00a63d11) && inv.ra != VA(0x00a63d2e))) return;
  const auto* name = reinterpret_cast<const char*>(inv.arg[0]);
  if (!name) return;
  const bool matched = MatchesSlot(name);
  if (!matched && _stricmp(name, "CHSV00.AIS") && _stricmp(name, "CHSV01.AIS") &&
      _stricmp(name, "PROGRESSION.AIS")) return;
  if (!matched || inv.arg[2] != kPayloadSize) {
    Return(inv, 0, 12);
    return;
  }
  std::memcpy(s_bytes.data(), reinterpret_cast<const void*>(inv.arg[1]), kPayloadSize);
  s_redirected = true;
  Return(inv, 1, 12);
}

void FileReadHook(Invocation& inv) {
  if (s_work != Operation::Load || inv.ecx != s_storage || inv.ra != VA(0x00a54c66) ||
      !MatchesSlot(reinterpret_cast<const char*>(inv.arg[0]))) return;
  if (inv.arg[2] < kPayloadSize) {
    Return(inv, addr(-1), 12);
    return;
  }
  std::memcpy(reinterpret_cast<void*>(inv.arg[1]), s_bytes.data(), kPayloadSize);
  s_redirected = true;
  Return(inv, kPayloadSize, 12);
}

void ProgressionHook(Invocation& inv) {
  if (s_work != Operation::Save || !s_finishing || inv.ecx != s_manager || inv.ra != VA(0x007b2cd4)) return;
  Fn<void(__thiscall*)(addr, int, int, int)>(kSetState)(s_manager, 0, 0, 0);
  s_skipped = true;
  Return(inv, 0, 4);
}

void ResultEnter(Invocation& inv, Operation kind) {
  if (s_work != kind || inv.ecx != s_manager || !inv.arg[0]) return;
  const uint32_t result = rd<uint32_t>(inv.arg[0]);
  if (!result) return;
  inv.text[0] = 1;
  if (result != 1) return;
  inv.text[1] = 1;
  inv.text[2] = char(rd<uint8_t>(inv.arg[0] + 0x27c));
  wr<uint8_t>(inv.arg[0] + 0x27c, s_current);
  s_finishing = true;
}
void SaveEnter(Invocation& inv) { ResultEnter(inv, Operation::Save); }
void LoadEnter(Invocation& inv) { ResultEnter(inv, Operation::Load); }

void ResultLeave(Invocation& inv) {
  if (!inv.text[0]) return;
  if (inv.text[1]) wr<uint8_t>(inv.arg[0] + 0x27c, uint8_t(inv.text[2]));
  const bool untouched = rd<uint8_t>(s_manager + kCurrent) == s_current &&
                         rd<uint8_t>(s_manager + kPrevious) == s_previous;
  const bool complete = inv.text[1] && untouched && s_redirected;
  if (s_work == Operation::Save) {
    Log("quicksave: %s", complete && s_skipped && WriteSlot() ? "saved" : "could not save");
  } else if (complete) {
    s_deadline = NowMs() + 30000;
    s_since = 0;
    Log("quicksave: game loaded the slot, waiting for player");
  } else {
    Log("quicksave: could not load");
  }
  s_work = Operation::Idle;
}

void RestorePosition() {
  const ms_t now = NowMs();
  if (now >= s_deadline) {
    s_deadline = 0;
    Log("quicksave: player did not finish respawning");
    return;
  }
  Frame frame{};
  if (!PlayerFrame(frame)) {
    s_transition = true;
    s_since = 0;
    return;
  }
  if (frame.character != s_departure.character || frame.body != s_departure.body ||
      Distance(frame.location.position, s_departure.location.position) > .75f) s_transition = true;
  if (!s_transition || frame.location.level != s_target.level) {
    s_since = 0;
    return;
  }
  if (!s_since || frame.body != s_stable.body || Distance(frame.location.position, s_stable.location.position) > .15f) {
    s_stable = frame;
    s_since = now;
    return;
  }
  if (now - s_since < 650) return;
  s_deadline = 0;
  const V3 p = s_target.position;
  Log("quicksave: %s", TpMove(frame.character, p.x, p.y, p.z) ? "position restored" : "could not restore position");
}

void PollKeys() {
  if (s_quiesced) return;
  static bool wasSave = false, wasLoad = false;
  const bool focused = GameFocused();
  const bool save = focused && (GetAsyncKeyState(VK_F5) & 0x8000);
  const bool load = focused && (GetAsyncKeyState(VK_F6) & 0x8000);
  const bool pressSave = save && !wasSave, pressLoad = load && !wasLoad;
  wasSave = save;
  wasLoad = load;
  if ((!pressSave && !pressLoad) || (GetAsyncKeyState(VK_SHIFT) & 0x8000)) return;
  const bool inMatch = ApiNetworkMatchActive();
  if (!Hot(pressSave ? VK_F5 : VK_F6) || camMode != 0 || g_photoOn || g_uiMenuShown || inMatch) {
    Log("quicksave: blocked key (camera=%d, photo=%d, menu=%d, match=%d)",
        camMode.load(), int(g_photoOn.load()), int(g_uiMenuShown.load()), int(inMatch));
    return;
  }
  if (s_work != Operation::Idle || s_deadline) return;
  s_requested = pressSave ? Operation::Save : Operation::Load;
  s_requestedAt = NowMs();
  Log("quicksave: requested %s", pressSave ? "save" : "load");
}

void Tick(Invocation& inv) {
  if (s_work == Operation::Load) {
    Frame frame{};
    if (!PlayerFrame(frame)) s_transition = true;
  }
  if (s_deadline) RestorePosition();
  if (s_quiesced || s_requested == Operation::Idle) return;
  const Operation request = s_requested;
  s_requested = Operation::Idle;
  if (NowMs() - s_requestedAt > 700 || camMode != 0 || g_photoOn || g_uiMenuShown || ApiNetworkMatchActive()) return;
  const bool pressSave = request == Operation::Save;
  const addr manager = inv.ecx;
  const auto slot = rd<uint8_t>(manager + kCurrent);
  Frame playerFrame{};
  if (slot > 1 || !rd<uint8_t>(manager + 0x824) ||
      Fn<uint8_t(__thiscall*)(addr)>(kBusy)(manager) || !Fn<uint8_t(__cdecl*)()>(kCanSave)() ||
      !PlayerFrame(playerFrame)) {
    Log("quicksave: native checkpoint unavailable (slot=%u)", unsigned(slot));
    return;
  }
  if (!pressSave && !ReadSlot(playerFrame.location.level)) {
    Log("quicksave: no usable slot for this level");
    return;
  }
  s_manager = manager;
  s_current = slot;
  s_previous = rd<uint8_t>(manager + kPrevious);
  s_redirected = s_finishing = s_skipped = s_transition = false;
  if (pressSave) {
    s_bytes.resize(kPayloadSize);
    s_target = playerFrame.location;
    s_work = Operation::Save;
    Fn<void(__thiscall*)(addr, int, int, int, int)>(kPrepare)(manager, 0, 1, 0, 0);
    if (!rd<uint8_t>(manager + 0xac0)) {
      s_work = Operation::Idle;
      Log("quicksave: game declined the save");
      return;
    }
    s_slotDigit = rd<char>(manager + 0x83d);
  } else {
    s_slotDigit = char('0' + slot);
    s_departure = playerFrame;
    s_work = Operation::Load;
    // Same-level reloads can retain the behavior tree. Keep its live nodes until the game destroys them.
    AlienReset("quicksave: loading");
    Fn<void(__thiscall*)(addr, const char*, int)>(kLoad)(manager, slot ? "CHSV01" : "CHSV00", 0);
    if (rd<uint32_t>(manager + 0x820) != 0x10) {
      s_work = Operation::Idle;
      Log("quicksave: game declined the load");
    }
  }
}
}  // namespace

bool QuickSaveEnabled() { return s_enabled.load() && !ApiNetworkMatchActive(); }

bool QuickSaveQuiesce() {
  if (!s_enabled.load()) return true;
  JsLock();
  const bool idle = s_work == Operation::Idle && !s_deadline;
  if (idle) s_quiesced = true;
  JsUnlock();
  return idle;
}

void InstallQuickSave() {
  bool compatible = false;
  Safe([&] {
    const addr pe = g_base + rd<uint32_t>(g_base + 0x3c);
    compatible = rd<uint32_t>(pe + 8) == kGameStamp && rd<uint32_t>(pe + 0x50) == kGameImageSize &&
      rd<uint32_t>(VA(kLoad)) == 0x029cec81 && rd<uint32_t>(VA(0x007b2ccf)) == 0xfe829ce8;
    if (compatible) {
      const addr accessor = rp(VA(0x0119f548));
      s_storage = reinterpret_cast<addr(__cdecl*)()>(accessor)();
    }
  });
  if (!compatible || !s_storage) return;
  addr vt = 0, write = 0, read = 0;
  if (!SafeRead(s_storage, vt) || !SafeRead(vt, write) || !SafeRead(vt + 4, read)) return;
  using Interceptor::Attach;
  s_enabled = Attach(write, FileWriteHook, nullptr) &&
    Attach(read, FileReadHook, nullptr) && Attach(VA(kProgression), ProgressionHook, nullptr) &&
    Attach(VA(kWriteResult), SaveEnter, ResultLeave) && Attach(VA(kReadResult), LoadEnter, ResultLeave) &&
    Attach(VA(kTick), nullptr, Tick);
  if (s_enabled) {
    Every(8, "quicksave_keys", PollKeys);
    Log("quicksave: F5 saves, F6 loads");
  }
}
