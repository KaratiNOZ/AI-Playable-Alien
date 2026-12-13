// input_block.cpp — пока камера у Чужого, Аманда не получает ввод (кроме Esc): GetAsyncKeyState из кода игры,
// WM_KEY*/WM_*BUTTON* из очереди сообщений, Raw Input клавиатура и кнопки мыши (движение мыши остаётся — им крутится камера).
// Источник: hot.js §3. Хуки без общего замка: читают только camMode (atomic).
// Сборка с DevTools: пока открыто меню ImGui (Delete), сообщения окна не трогаем — их получает ImGui через свой WndProc,
// а до игры их не пускает уже Menu.cpp. Delete (открыть/закрыть меню) и Esc не глушим никогда.
#include "interceptor.h"
#include "resolve.h"
#include "state.h"
#include "mp.h"

static constexpr unsigned kPausePrimaryHeld = 1;
static constexpr unsigned kPausePrimaryPressed = 2;
static std::atomic<unsigned> s_pausePrimary{0};

void ResetPauseMenuMouse() { s_pausePrimary = 0; }

static void OnMenuMouseButtons(Invocation& inv) {
  if (GameMenuMapActive() && MpAlienGameplay()) {
    // Scaleform uses this button mask to generate a MouseEventEx for map drag.
    const bool held = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    inv.cpu->eax = (inv.cpu->eax & ~1u) | unsigned(held);
    return;
  }
  if (!g_mpPauseMenuOpen) return;
  // UI mouse dispatch has just read its button mask into AL. Feed it LMB
  // locally, without marking the button pressed on the shared mouse device.
  const unsigned primary = s_pausePrimary.fetch_and(kPausePrimaryHeld);
  inv.cpu->eax = (inv.cpu->eax & ~1u) | unsigned(primary != 0);
}

// Esc, клавиша меню (Delete, её можно сменить) и Insert, F12 (скриншот Steam) и Print Screen до игры доходят всегда
static bool PassKey(uint32_t vk) {
  return vk == VK_ESCAPE || vk == uint32_t(g_keys[K_MENU].load()) || vk == VK_INSERT || vk == VK_F12 || vk == VK_SNAPSHOT ||
         (vk == VK_TAB && MpAlienGameplay());
}

// камера у Чужого или фоторежим — ввод не для Аманды (после Esc — снова для неё, см. EscTick в control.cpp)
static bool Blocking() {
  return !g_mpPauseMenuOpen && !(GameMenuMapActive() && MpAlienGameplay()) &&
         ((camMode != 0 && !g_amandaInput && !g_pausePass) ||
                              MpAlienHandoffPending() || g_photoOn);
}
bool GameInputBlocked() { return Blocking(); }
static bool PauseMenuKey(uint32_t vk) {
  return vk != VK_ESCAPE && (PassKey(vk) || vk == VK_RETURN || vk == VK_BACK || (vk >= VK_LEFT && vk <= VK_DOWN));
}
static void OnGetAsyncKeyStateLeave(Invocation& inv) {
  const auto key = inv.arg[0];
  if (InGame(inv.ra) && GameMenuMapActive() &&
      (key == VK_ESCAPE || ((key == VK_LBUTTON || key == VK_RBUTTON) && MpAlienGameplay()))) {
    inv.replaceRet(0);
    return;
  }
  if (g_mpPauseMenuOpen && InGame(inv.ra) && !PauseMenuKey(inv.arg[0])) {
    inv.replaceRet(0);
    return;
  }
  if (!Blocking() || !InGame(inv.ra) || PassKey(inv.arg[0])) return;
  inv.replaceRet(0);
}

static void OnGetMessageLeave(Invocation& inv) {  // PeekMessage/GetMessage: MSG* = arg0
  addr ret = inv.retval();
  if (ret == 0 || ret == addr(-1) || !inv.arg[0]) return;
  addr msg = inv.arg[0];
  uint32_t m = rd<uint32_t>(msg + 4);
  const uint32_t keyCode = rd<uint32_t>(msg + 8);
  if (m == WM_MOUSEWHEEL && GameMenuMapActive() && MpAlienGameplay()) {
    GameMenuMapWheel(int16_t(keyCode >> 16), false);
    wr<uint32_t>(msg + 4, WM_NULL);
    return;
  }
  if (GameMenuMapActive() && MpAlienGameplay() &&
      (m == WM_LBUTTONDOWN || m == WM_LBUTTONDBLCLK || m == WM_RBUTTONDOWN || m == WM_RBUTTONDBLCLK)) {
    wr<uint32_t>(msg + 4, WM_NULL);
    return;
  }
  if ((m == WM_KEYDOWN || m == WM_SYSKEYDOWN) &&
      ((g_mpPauseMenuOpen && !PauseMenuKey(keyCode)) || (keyCode == VK_ESCAPE && GameMenuMapActive()))) {
    wr<uint32_t>(msg + 4, WM_KEYUP);
    return;
  }
  if (!Blocking() || g_uiMenuShown) return;
  bool key = m >= WM_KEYDOWN && m <= WM_SYSKEYUP, mouse = m >= WM_LBUTTONDOWN && m <= 0x20d;
  if (!key && !mouse) return;
  if (key && PassKey(rd<uint32_t>(msg + 8))) return;
  wr<uint32_t>(msg + 4, WM_NULL);
}

static void OnGetRawInputDataLeave(Invocation& inv) {  // (hRawInput, uiCommand, pData, pcbSize, cbSizeHeader)
  addr data = inv.arg[2];
  // открыто меню: движение мыши до игры не доходит — камера (и фоторежим) стоит, пока крутишь ползунки
  const bool pauseMenu = g_mpPauseMenuOpen;
  const bool mapOpen = GameMenuMapActive();
  if (g_uiMenuShown && InGame(inv.ra) && data && inv.arg[1] == RID_INPUT && int(inv.retval()) > 0 &&
      rd<uint32_t>(data) == RIM_TYPEMOUSE && !(rd<uint16_t>(data + sizeof(RAWINPUTHEADER)) & MOUSE_MOVE_ABSOLUTE)) {
    wr<int32_t>(data + sizeof(RAWINPUTHEADER) + 12, 0);
    wr<int32_t>(data + sizeof(RAWINPUTHEADER) + 16, 0);
  }
  // открыто меню: кнопки и клавиши до Аманды тоже не пускаем (тестер: клик мимо окна меню — Рипли бьёт); ImGui
  // читает сообщения окна, а не Raw Input — ему это не мешает. Колесо в меню — прокрутка меню, не камере
  if ((!Blocking() && !pauseMenu && !mapOpen) || inv.arg[1] != RID_INPUT || !data || int(inv.retval()) <= 0) return;
  uint32_t type = rd<uint32_t>(data);
  addr body = data + sizeof(RAWINPUTHEADER);
  if (type == RIM_TYPEKEYBOARD) {
    const uint16_t key = rd<uint16_t>(body + 6);
    const bool mapBack = mapOpen && key == VK_ESCAPE;
    if (!mapBack && (pauseMenu ? PauseMenuKey(key) : (!Blocking() || PassKey(key)))) return;
    wr<uint16_t>(body + 2, rd<uint16_t>(body + 2) | RI_KEY_BREAK);  // Flags: отпускание
    if (!pauseMenu && !mapBack) wr<uint16_t>(body + 6, 0);  // a held movement key still receives its release
    wr<uint32_t>(body + 8, WM_KEYUP);      // Message
  } else if (type == RIM_TYPEMOUSE && mapOpen && MpAlienGameplay()) {
    const uint16_t buttons = rd<uint16_t>(body + 4);
    if (buttons & RI_MOUSE_WHEEL) GameMenuMapWheel(rd<int16_t>(body + 6), true);
    wr<uint32_t>(body + 4, buttons & (RI_MOUSE_LEFT_BUTTON_UP | RI_MOUSE_RIGHT_BUTTON_UP));
    wr<uint32_t>(body + 8, 0);
  } else if (type == RIM_TYPEMOUSE && pauseMenu) {
    const uint16_t buttons = rd<uint16_t>(body + 4);
    if (buttons & RI_MOUSE_LEFT_BUTTON_DOWN)
      s_pausePrimary.fetch_or(kPausePrimaryHeld | kPausePrimaryPressed);
    if (buttons & RI_MOUSE_LEFT_BUTTON_UP) s_pausePrimary.fetch_and(~kPausePrimaryHeld);
    // Let the game release a button held before Esc. Presses stay with the menu.
    wr<uint32_t>(body + 4, buttons & RI_MOUSE_LEFT_BUTTON_UP);
    wr<uint32_t>(body + 8, 0);
  } else if (type == RIM_TYPEMOUSE && Blocking()) {
    if (!g_uiMenuShown && (rd<uint16_t>(body + 4) & RI_MOUSE_WHEEL)) {
      if (g_photoOn) photoWheel += int16_t(rd<uint16_t>(body + 6));  // фоторежим: колесо — FOV
      else camWheel += int16_t(rd<uint16_t>(body + 6));              // камера у Чужого: колесо — настройка камеры
    }
    wr<uint32_t>(body + 4, 0);  // usButtonFlags/usButtonData
    wr<uint32_t>(body + 8, 0);  // ulRawButtons
    if (!g_uiMenuShown && MpAlienHandoffPending()) {
      wr<int32_t>(body + 12, 0);
      wr<int32_t>(body + 16, 0);
      return;
    }
    if (g_photoOn && !g_uiMenuShown && !(rd<uint16_t>(body) & MOUSE_MOVE_ABSOLUTE)) {  // фоторежим: движение мыши — нашей камере
      photoMouseDX += rd<int32_t>(body + 12);
      photoMouseDY += rd<int32_t>(body + 16);
      wr<int32_t>(body + 12, 0);
      wr<int32_t>(body + 16, 0);
    } else if (!g_photoOn && !g_uiMenuShown && FpFreeActive() && !(rd<uint16_t>(body) & MOUSE_MOVE_ABSOLUTE)) {
      // свободный вид из головы: мышь крутит наш взгляд (camera.cpp), Аманда (её невидимый взгляд) стоит
      fpMouseDX += rd<int32_t>(body + 12);
      fpMouseDY += rd<int32_t>(body + 16);
      wr<int32_t>(body + 12, 0);
      wr<int32_t>(body + 16, 0);
    }
  }
}

// ---- курсор для меню ImGui ----
// Игра держит системный курсор: запирает его (ClipCursor) и возвращает в центр (SetCursorPos) — тогда курсор ImGui
// (он рисуется по позиции системного) стоит на месте, и ползунки меню не потянуть. Пока меню открыто, игре это не даём,
// а её последнее ограничение запоминаем и возвращаем, когда меню закрыли.
static RECT s_gameClip;
static bool s_gameClipOn = false;
static void OnClipCursorEnter(Invocation& inv) {  // BOOL ClipCursor(const RECT*)
  if (!InGame(inv.ra)) return;
  const RECT* r = reinterpret_cast<const RECT*>(inv.args[0]);
  s_gameClipOn = r != nullptr;
  if (r) s_gameClip = *r;
  if (g_uiMenuShown || (GameMenuMapActive() && MpAlienGameplay())) inv.args[0] = 0;
}
static void OnSetCursorPosEnter(Invocation& inv) {  // BOOL SetCursorPos(int, int)
  if (!InGame(inv.ra) || (!g_uiMenuShown && !(GameMenuMapActive() && MpAlienGameplay()))) return;
  inv.cpu->eax = TRUE;
  inv.skip = true;
  inv.skipPop = 8;  // stdcall, 2 аргумента
}
void MenuCursor(bool menuShown) {  // из SetUiInput (поток рендера): меню открыли/закрыли
  if (menuShown) ClipCursor(nullptr);
  else if (s_gameClipOn) ClipCursor(&s_gameClip);
}

void InstallInputBlock() {
  HMODULE u32 = GetModuleHandleW(L"user32.dll");
  auto fn = [&](const char* name) { return addr(GetProcAddress(u32, name)); };
  using Interceptor::Attach;
  constexpr addr uiMouseButtonRead = 0x0082157e;
  uint32_t signature = 0;
  if (ResolveSteam() && SafeRead(VA(uiMouseButtonRead), signature) && signature == 0x456E0F66u)
    Attach(VA(uiMouseButtonRead), OnMenuMouseButtons, nullptr, false);
  Attach(fn("GetAsyncKeyState"), nullptr, OnGetAsyncKeyStateLeave, false);
  for (const char* n : { "PeekMessageW", "PeekMessageA", "GetMessageW", "GetMessageA" }) Attach(fn(n), nullptr, OnGetMessageLeave, false);
  Attach(fn("GetRawInputData"), nullptr, OnGetRawInputDataLeave, false);
  Attach(fn("ClipCursor"), OnClipCursorEnter, nullptr, false);
  Attach(fn("SetCursorPos"), OnSetCursorPosEnter, nullptr, false);
}
