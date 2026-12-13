// standalone.cpp — AlienMod.dll без DevTools: внедряется AlienInjector.exe, сама рисует меню ImGui
// (хук IDXGISwapChain::Present) и сама меняет уровни (GAME_LEVEL_MANAGER игры, без Detours).
// Логика мода и окна управления — те же файлы AlienMod/*.cpp, что и в сборке DevTools.
//
// ВАЖНО: не используй одновременно с AlienIsolation.DevTools.asi, в который мод уже встроен, — будет две копии мода.
#include "ModApi.h"
#include "game.h"
#include "interceptor.h"
#include "state.h"
#include "mp.h"
#include "photo_light.h"
#include "booster_ui.h"
#include "MinHook.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include "steam_atlas.h"
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <cstring>
#include <string>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
const std::wstring& ModBase();

// ============================ уровни (как GAME_LEVEL_MANAGER в DevTools) ============================
// Менеджер: *(*(0x016f0c88) + 0x3c). +0x40 текущий уровень, +0x50 массив уровней, +0x2d0 их число;
// имя уровня = **(0x01be1c4c) + (уровень+4) * 0x46. Функции: get_level_from_name 0x0077b340,
// queue_level 0x0077b320, request_next_level 0x0079a650 (так же делает сама игра в 0x00806070).
namespace lv {
typedef int(__thiscall* GetFn)(addr mgr, const char* name);
typedef void(__thiscall* QueueFn)(addr mgr, addr level);
typedef void(__thiscall* RequestFn)(addr mgr, bool playlist);
constexpr addr GetLevelFromName = 0x0077b340, NameTable = 0x01be1c4c;

struct Entry { addr level; std::string name; };

static addr Manager() {
  addr m = 0;
  Safe([&] {
    addr g = rp(VA(va::GameGlobals));
    if (g) m = rp(g + 0x3c);
  });
  return m;
}
static std::string Name(addr level) {
  char buf[72] = {};
  bool ok = level && Safe([&] {
    int idx = rd<int>(level + 4);
    addr table = rp(rp(VA(NameTable)));
    if (!table || idx < 0 || idx > 4096) return;
    const char* s = reinterpret_cast<const char*>(table + addr(idx) * 0x46);
    for (int i = 0; i < 0x45 && s[i] >= 32 && s[i] < 127; i++) buf[i] = s[i];
  });
  return ok ? std::string(buf) : std::string();
}
static std::vector<Entry> List() {
  std::vector<Entry> out;
  addr m = Manager();
  if (!m) return out;
  int n = 0;
  if (!Safe([&] { n = rd<int>(m + 0x2d0); }) || n < 0 || n > 160) return out;
  for (int i = 0; i < n; i++) {
    addr l = 0;
    if (!SafeRead(m + 0x50 + i * 4, l) || !l) continue;
    std::string s = Name(l);
    if (!s.empty()) out.push_back({ l, s });
  }
  return out;
}
static std::string Current() {
  addr m = Manager(), l = 0;
  return m && SafeRead(m + 0x40, l) ? Name(l) : std::string();
}
static bool Load(addr level) {
  if (ApiNetworkMatchActive()) return false;
  addr m = Manager();
  if (!m || !level) return false;
  AlienMod::OnLevelChange("menu: load level");
  Fn<QueueFn>(va::QueueLevel)(m, level);
  Fn<RequestFn>(va::RequestNextLevel)(m, false);
  Log("level requested: %s", Name(level).c_str());
  return true;
}
static bool LoadByName(std::string name) {
  addr m = Manager();
  if (!m || name.empty()) return false;
  if (_strnicmp(name.c_str(), "Production\\", 11) != 0) name = "Production\\" + name;
  int l = Fn<GetFn>(GetLevelFromName)(m, name.c_str());
  return l != 0 && Load(addr(l));  // 0 — движок не знает такого уровня
}
static std::string Short(const std::string& n) { return _strnicmp(n.c_str(), "Production\\", 11) == 0 ? n.substr(11) : n; }
// Задания — по данным игры: LEVEL_TEXT_DATABASES.XML (какие тексты заданий Mxx грузит уровень) + цели из OBJECTIVES.TXT
// (M01 -> задание 1, M04 -> 2, M06/M07 -> 4, M09/M10 -> 6, M11 -> 7, M12 -> 8, M13 -> 9, M14 -> 10, M16 -> 11, M21 -> 12,
// M22 -> 13, M25 -> 14, M27 -> 15, M30 -> 16, M32 -> 17, M33 -> 18, M34 -> 19). Задания 3 и 5 своих текстов не имеют
static const char* Hint(const std::string& n) {
  static const char* const h[][3] = {
    { "BSP_Torrens", "задания 1, 19 · Торренс", "missions 1, 19 · the Torrens" },
    { "HAB_Airport", "задания 2, 11, 17 · космопорт", "missions 2, 11, 17 · spaceflight terminal" },
    { "Tech_Hub", "задания 4, 6, 10 · башня Лоренц", "missions 4, 6, 10 · Lorenz SysTech spire" },
    { "Tech_Comms", "задания 4, 16 · центр связи Сигсон", "missions 4, 16 · Seegson Communications" },
    { "SCI_Hub", "задания 6, 8, 12, 14, 15 · Сан-Кристобаль, хаб", "missions 6, 8, 12, 14, 15 · San Cristobal hub" },
    { "SCI_HospitalUpper", "задание 6 · госпиталь, верх — на нём тестировали мод", "mission 6 · hospital, upper — the mod was tested here" },
    { "SCI_HospitalLower", "задания 6, 15 · госпиталь, низ", "missions 6, 15 · hospital, lower" },
    { "SCI_AndroidLab", "задания 7, 12 · Сигсон синтетикс", "missions 7, 12 · Seegson Synthetics" },
    { "HAB_ShoppingCentre", "задания 8, 10, 11 · галерея Соломонс", "missions 8, 10, 11 · Solomons Galleria" },
    { "BSP_LV426_Pt01", "задание 9 · LV-426, часть 1", "mission 9 · LV-426, part 1" },
    { "BSP_LV426_Pt02", "задание 9 · LV-426, часть 2", "mission 9 · LV-426, part 2" },
    { "Tech_RnD", "задание 10 · R&D Лоренц", "mission 10 · Lorenz R&D" },
    { "Tech_RnD_HzdLab", "задание 10 · R&D, лаборатория опасных материалов", "mission 10 · R&D, hazard lab" },
    { "Tech_MuthrCore", "задание 13 · ядро APOLLO", "mission 13 · APOLLO core" },
    { "ENG_ReactorCore", "задание 14 · реактор", "mission 14 · reactor core" },
    { "ENG_Alien_Nest", "задание 14 · гнездо", "mission 14 · the nest" },
    { "Solace", "задание 15 · «Анесидора»", "mission 15 · the Anesidora" },
    { "HAB_CorporatePent", "задание 17 · корпоративный пентхаус", "mission 17 · corporate penthouse" },
    { "ENG_TowPlatform", "задание 18 · буксировочная платформа", "mission 18 · tow platform" } };
  for (auto& e : h) {
    size_t k = strlen(e[0]);
    // имя целиком: перед ним начало строки или «\» (Production\Tech_Hub), чтобы короткое имя не совпало с хвостом длинного
    if (n.size() >= k && _stricmp(n.c_str() + n.size() - k, e[0]) == 0 && (n.size() == k || n[n.size() - k - 1] == '\\'))
      return g_lang ? e[2] : e[1];
  }
  return nullptr;
}
}  // namespace lv

// для мультиплеера (mp.cpp): текущий уровень («Production\Frontend» — главное меню)
std::string LevelCurrentName() { return lv::Current(); }

static void DrawLevelsBody() {
  if (ApiNetworkMatchActive()) {
    BUI::Hint("%s", TR("Загрузка уровней из меню недоступна во время матча.", "Level loading from this menu is unavailable during a match."));
    return;
  }
  static std::vector<lv::Entry> levels;
  static double at = -100;
  static int sel = -1;
  static char custom[128] = "";
  static const char* status = nullptr;
  if (ImGui::GetTime() - at > 2.0) {
    levels = lv::List();
    at = ImGui::GetTime();
    if (sel >= int(levels.size())) sel = -1;
  }
  const std::string cur = lv::Current();
  const char* curHint = cur.empty() ? nullptr : lv::Hint(lv::Short(cur));
  BUI::Row(TR("Текущий уровень", "Current level"), cur.empty() ? "—" : lv::Short(cur).c_str(), BUI::P().primary);
  if (curHint) BUI::Hint("%s", curHint);
  if (levels.empty()) {
    BUI::Hint("%s", TR("Список появится, когда игра создаст менеджер уровней.", "The list appears once the game creates its level manager."));
  } else {
    static char lfilter[64] = "";
    BUI::SearchBox("##lvfind", lfilter, sizeof lfilter, TR("Поиск уровня...", "Search levels..."));
    BUI::Space(4.f);
    ImGui::BeginChild("##lvlist", ImVec2(0, std::max(200.f, ImGui::GetContentRegionAvail().y - 150.f)), false, ImGuiWindowFlags_NoBackground);
    for (int i = 0; i < int(levels.size()); i++) {
      const std::string sh = lv::Short(levels[i].name);
      const char* h = lv::Hint(sh);
      if (lfilter[0]) {  // по имени и по подписи (номер задания, место), без учёта регистра латиницы
        std::string a = sh + " " + (h ? h : ""), b = lfilter;
        for (char& c : a) c = char(tolower(static_cast<unsigned char>(c)));
        for (char& c : b) c = char(tolower(static_cast<unsigned char>(c)));
        if (a.find(b) == std::string::npos) continue;
      }
      const std::string label = (h ? sh + "   —   " + h : sh) + "###l" + std::to_string(i);
      if (BUI::ToggleButton(label.c_str(), i == sel, true, ImGui::GetContentRegionAvail().x)) sel = i;
    }
    ImGui::EndChild();
    BUI::Space(4.f);
    if (BUI::Button(TR("Загрузить выбранный###ls", "Load selected###ls"), BUI::BtnFilled, sel >= 0) && sel >= 0)
      status = lv::Load(levels[sel].level) ? nullptr : TR("Менеджер уровней ещё не готов", "The level manager is not ready yet");
  }
  BUI::Separator(TR("По имени", "By name"));
  BUI::InputText("###ln", custom, IM_ARRAYSIZE(custom), TR("например TECH_RnD_HzdLab", "e.g. TECH_RnD_HzdLab"), 320.f);
  BUI::SameLine();
  if (BUI::Button(TR("Загрузить по имени###lb", "Load by name###lb"), BUI::BtnTinted, custom[0] != 0))
    status = lv::LoadByName(custom) ? nullptr : TR("Движок не знает такого уровня", "The engine doesn't know this level");
  if (status) BUI::TextCol(BUI::P().warning, "%s", status);
}

// ============================ хуки смены уровня (в DevTools их ставит Detours) ============================
static void OnQueueLevel(Invocation&) { HardReset("queue_level"); }
static void OnRequestNextLevel(Invocation&) { HardReset("request_next_level"); }

// ============================ ImGui поверх D3D11 ============================
typedef HRESULT(__stdcall* PresentFn)(IDXGISwapChain*, UINT, UINT);
static PresentFn s_present = nullptr;
static IDXGISwapChain* s_sc = nullptr;
static ID3D11Device* s_dev = nullptr;
static ID3D11DeviceContext* s_ctx = nullptr;
using HuntDrawIndexedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
static HuntDrawIndexedFn s_huntDrawIndexed = nullptr;
static ID3D11RasterizerState* s_huntScissor = nullptr;
static D3D11_RASTERIZER_DESC s_huntRasterDesc{};

static void STDMETHODCALLTYPE DrawHuntIndexed(ID3D11DeviceContext* ctx, UINT indices, UINT first, INT base) {
  const float opacity = CamHuntDrawOpacity();
  if (opacity >= 1.f || ctx != s_ctx || !s_dev) {
    s_huntDrawIndexed(ctx, indices, first, base);
    return;
  }
  // Keep the original material, depth and lighting. Reveal distributed strips of its real geometry.
  D3D11_VIEWPORT viewport[2]{};
  UINT viewCount = 2;
  ctx->RSGetViewports(&viewCount, viewport);
  if (viewCount != 1 || viewport[0].Height < 16.f) {
    s_huntDrawIndexed(ctx, indices, first, base);
    return;
  }
  ID3D11RasterizerState* original = nullptr;
  ctx->RSGetState(&original);
  D3D11_RASTERIZER_DESC desc{};
  if (original) original->GetDesc(&desc);
  else {
    desc.FillMode = D3D11_FILL_SOLID;
    desc.CullMode = D3D11_CULL_BACK;
    desc.DepthClipEnable = TRUE;
  }
  const bool hadScissor = desc.ScissorEnable != FALSE;
  D3D11_RECT saved[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
  UINT savedCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  ctx->RSGetScissorRects(&savedCount, saved);
  desc.ScissorEnable = TRUE;
  if (!s_huntScissor || memcmp(&desc, &s_huntRasterDesc, sizeof desc) != 0) {
    if (s_huntScissor) s_huntScissor->Release();
    s_huntScissor = nullptr;
    if (SUCCEEDED(s_dev->CreateRasterizerState(&desc, &s_huntScissor))) s_huntRasterDesc = desc;
  }
  if (s_huntScissor) {
    const LONG left = LONG(viewport[0].TopLeftX), top = LONG(viewport[0].TopLeftY);
    const LONG right = left + LONG(viewport[0].Width), bottom = top + LONG(viewport[0].Height);
    const LONG band = std::max<LONG>(6, (bottom - top + 55) / 56);
    ctx->RSSetState(s_huntScissor);
    for (LONG row = top, i = 0; row < bottom; row += band, ++i) {
      const LONG height = std::min(band, bottom - row);
      const LONG covered = std::clamp(LONG(opacity * height + .5f), 0L, height);
      if (!covered) continue;
      const LONG phase = LONG((UINT(i)*37u ^ UINT(i)*11u >> 1) % UINT(height));
      const auto drawBand = [&](LONG y0, LONG y1) {
        D3D11_RECT clip{left, row + y0, right, row + y1};
        if (hadScissor) {
          if (!savedCount) return;
          clip.left = std::max(clip.left, saved[0].left);
          clip.top = std::max(clip.top, saved[0].top);
          clip.right = std::min(clip.right, saved[0].right);
          clip.bottom = std::min(clip.bottom, saved[0].bottom);
        }
        if (clip.left >= clip.right || clip.top >= clip.bottom) return;
        ctx->RSSetScissorRects(1, &clip);
        s_huntDrawIndexed(ctx, indices, first, base);
      };
      drawBand(phase, std::min(height, phase + covered));
      if (phase + covered > height) drawBand(0, phase + covered - height);
    }
    ctx->RSSetScissorRects(savedCount, savedCount ? saved : nullptr);
    ctx->RSSetState(original);
  } else {
    s_huntDrawIndexed(ctx, indices, first, base);
  }
  if (original) original->Release();
}

static ID3D11Texture2D* s_fogDepthCopy = nullptr;
static ID3D11ShaderResourceView* s_fogDepthView = nullptr;
static D3D11_TEXTURE2D_DESC s_fogDepthDesc{};
static SRWLOCK s_fogDepthLock = SRWLOCK_INIT;
static ms_t s_depthStamp{};

void CapturePhotoFogDepth() {
  if (!s_ctx || !s_dev) return;
  ID3D11DepthStencilView* depth = nullptr;
  s_ctx->OMGetRenderTargets(0, nullptr, &depth);
  if (!depth) return;
  D3D11_DEPTH_STENCIL_VIEW_DESC depthDesc{};
  depth->GetDesc(&depthDesc);
  ID3D11Resource* resource = nullptr;
  depth->GetResource(&resource);
  depth->Release();
  ID3D11Texture2D* source = nullptr;
  if (resource) {
    resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&source));
    resource->Release();
  }
  if (!source) return;
  D3D11_TEXTURE2D_DESC desc{};
  source->GetDesc(&desc);
  const DXGI_FORMAT format = depthDesc.Format == DXGI_FORMAT_D24_UNORM_S8_UINT ? DXGI_FORMAT_R24G8_TYPELESS :
      depthDesc.Format == DXGI_FORMAT_D32_FLOAT ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_UNKNOWN;
  if (format == DXGI_FORMAT_UNKNOWN || desc.ArraySize != 1 || desc.MipLevels != 1 ||
      desc.SampleDesc.Count != 1 || depthDesc.ViewDimension != D3D11_DSV_DIMENSION_TEXTURE2D) {
    source->Release();
    return;
  }
  AcquireSRWLockExclusive(&s_fogDepthLock);
  if (!s_fogDepthView || s_fogDepthDesc.Width != desc.Width || s_fogDepthDesc.Height != desc.Height ||
      s_fogDepthDesc.Format != format) {
    if (s_fogDepthView) s_fogDepthView->Release();
    if (s_fogDepthCopy) s_fogDepthCopy->Release();
    s_fogDepthView = nullptr;
    s_fogDepthCopy = nullptr;
    desc.Format = format;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.CPUAccessFlags = desc.MiscFlags = 0;
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = format == DXGI_FORMAT_R24G8_TYPELESS ? DXGI_FORMAT_R24_UNORM_X8_TYPELESS : DXGI_FORMAT_R32_FLOAT;
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    if (SUCCEEDED(s_dev->CreateTexture2D(&desc, nullptr, &s_fogDepthCopy)) &&
        SUCCEEDED(s_dev->CreateShaderResourceView(s_fogDepthCopy, &view, &s_fogDepthView))) {
      s_fogDepthDesc = desc;
      Log("photo fog: depth buffer %ux%u format %d", desc.Width, desc.Height, int(depthDesc.Format));
    }
  }
  if (s_fogDepthView) {
    s_ctx->CopyResource(s_fogDepthCopy, source);
    s_depthStamp = NowMs();
  }
  ReleaseSRWLockExclusive(&s_fogDepthLock);
  source->Release();
}

static ID3D11ShaderResourceView* AcquirePhotoFogDepth() {
  AcquireSRWLockShared(&s_fogDepthLock);
  auto* view = NowMs() - s_depthStamp < 120 ? s_fogDepthView : nullptr;
  if (view) view->AddRef();
  ReleaseSRWLockShared(&s_fogDepthLock);
  return view;
}

static HWND s_hwnd = nullptr;
static WNDPROC s_origWndProc = nullptr;
static bool s_show = false, s_failed = false;
static PresentFn s_vtOrig = nullptr;  // Present через vtable swapchain (основной путь после первого кадра)
static void* s_presentTarget = nullptr;
static ms_t s_initAt = 0;
static bool s_devtools = false;  // загружен AlienIsolation.DevTools.asi — второе ImGui поверх того же Present

// клавиша меню (меню «Клавиши»; по умолчанию Delete) и Insert — открывают/закрывают меню всегда
static bool IsMenuKey(WPARAM vk) { return vk == WPARAM(AlienMod::MenuKey()) || vk == VK_INSERT; }
static const char* MenuKeyName() {
  static char name[32];
  static int was = -1;
  const int vk = AlienMod::MenuKey();
  if (vk != was) {
    was = vk;
    UINT sc = MapVirtualKeyW(UINT(vk), MAPVK_VK_TO_VSC);
    if (vk == VK_DELETE || vk == VK_INSERT || vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT) sc |= 0x100;
    if (!sc || GetKeyNameTextA(LONG(sc << 16), name, sizeof name) <= 0) snprintf(name, sizeof name, "0x%02X", vk);
  }
  return name;
}
static bool Swallow(UINT m, WPARAM w, LPARAM l, bool lobbyInput) {
  const ImGuiIO& io = ImGui::GetIO();
  switch (m) {
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK:
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
      return lobbyInput || io.WantCaptureMouse || GameInputBlocked();  // за Чужого клик мимо окна меню — не Аманде
    case WM_KEYDOWN: case WM_CHAR:
      return (lobbyInput || (io.WantCaptureKeyboard && w != VK_ESCAPE && !IsMenuKey(w))) && w != VK_F12 && w != VK_SNAPSHOT;
    case WM_INPUT: {
      RAWINPUT raw{};
      UINT size = sizeof raw;
      if (GetRawInputData(reinterpret_cast<HRAWINPUT>(l), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) return false;
      if (raw.header.dwType == RIM_TYPEMOUSE) {
        if (g_photoPlacement && g_photoTransforming) {
          const auto buttons = raw.data.mouse.usButtonFlags;
          if (buttons & RI_MOUSE_LEFT_BUTTON_DOWN) g_photoPlacementInput.fetch_or(PlacementConfirm);
          if (buttons & RI_MOUSE_RIGHT_BUTTON_DOWN) g_photoPlacementInput.fetch_or(PlacementCancel);
        }
        const USHORT ups = RI_MOUSE_LEFT_BUTTON_UP | RI_MOUSE_RIGHT_BUTTON_UP | RI_MOUSE_MIDDLE_BUTTON_UP | RI_MOUSE_BUTTON_4_UP | RI_MOUSE_BUTTON_5_UP;
        if (g_photoOn && g_photoPlacementLook && !(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
          photoMouseDX += raw.data.mouse.lLastX;
          photoMouseDY += raw.data.mouse.lLastY;
        }
        return (lobbyInput || io.WantCaptureMouse) && (raw.data.mouse.usButtonFlags & ups) == 0;
      }
      if (raw.header.dwType == RIM_TYPEKEYBOARD) {
        USHORT vk = raw.data.keyboard.VKey;
        return (lobbyInput || (io.WantCaptureKeyboard && vk != VK_ESCAPE && !IsMenuKey(vk))) && !(raw.data.keyboard.Flags & RI_KEY_BREAK) &&
               vk != VK_F12 && vk != VK_SNAPSHOT;  // F12 / Print Screen — скриншоты (Steam) и при открытом меню
      }
      return false;
    }
  }
  return false;
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (g_uiUnload != 0) return CallWindowProcW(s_origWndProc, h, m, w, l);  // мод отцепляется / отцеплен — мимо
  // клавиша меню / Insert; пока печатают в поле (поиск, имя уровня), они работают в поле, а не закрывают меню
  const bool lobbyInput = AlienMod::LobbyIdInputActive();
  const bool typing = lobbyInput || (s_show && ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput);
  if (m == WM_KEYUP && IsMenuKey(w) && !typing) {
    if (s_show && g_photoPlacement.exchange(false)) {
      g_photoPlacementLook = g_photoTransforming = false;
      return 0;
    }
    s_show = !s_show;
    Log("меню %s", s_show ? "открыто" : "закрыто");
  }
  if ((s_show || lobbyInput) && ImGui::GetCurrentContext()) {
    if (g_photoPlacement) {
      if ((w == VK_ESCAPE || w == VK_RETURN) && (m == WM_KEYDOWN || m == WM_KEYUP)) {
        if (m == WM_KEYDOWN && !(l & (1L << 30))) {
          const unsigned action = !g_photoTransforming ? PlacementReturn :
              w == VK_ESCAPE ? PlacementCancel : PlacementConfirm;
          g_photoPlacementInput.fetch_or(action);
        }
        return 0;
      }
      if (g_photoTransforming) {
        if (m == WM_LBUTTONDOWN || m == WM_LBUTTONDBLCLK)
          g_photoPlacementInput.fetch_or(PlacementConfirm);
        if (m == WM_RBUTTONDOWN || m == WM_RBUTTONDBLCLK)
          g_photoPlacementInput.fetch_or(PlacementCancel);
      }
    }
    if (ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return 1;
    if (Swallow(m, w, l, lobbyInput)) return m == WM_INPUT ? DefWindowProcW(h, m, w, l) : 0;
  }
  return CallWindowProcW(s_origWndProc, h, m, w, l);
}

static std::string SystemFont() {  // для недостающих символов (— … → ●) и если шрифтов игры нет
  char win[MAX_PATH] = {};
  GetWindowsDirectoryA(win, MAX_PATH);
  for (const char* f : { "segoeui.ttf", "arial.ttf", "tahoma.ttf" }) {
    std::string p = std::string(win) + "\\Fonts\\" + f;
    if (GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
  }
  return {};
}
static std::vector<unsigned char> s_fontBody, s_fontTitle, s_fontObjective;  // TTF из UI.PAK игры — живут всё время
// Из шрифта игры берём только ASCII, «» и кириллицу: остальные знаки в нём пустые или чужие (тестер: «—» не рисуется —
// двойные пробелы, «·» рисуется как «û»/«й»). Их добирает системный шрифт (merge добавляет только недостающие)
static const ImWchar kGameRanges[] = { 0x0020, 0x007E, 0x00AB, 0x00AB, 0x00BB, 0x00BB, 0x0400, 0x052F, 0 };
static ImFont* AddGameFont(ImGuiIO& io, std::vector<unsigned char>& ttf, float px, const ImWchar* ranges, const std::string& sys) {
  ImFontConfig c;
  c.FontDataOwnedByAtlas = false;
  c.OversampleH = 3, c.OversampleV = 2;
  ImFont* f = io.Fonts->AddFontFromMemoryTTF(ttf.data(), int(ttf.size()), px, &c, sys.empty() ? ranges : kGameRanges);
  if (f && !sys.empty()) {  // добрать символы, которых нет в шрифте игры
    ImFontConfig m;
    m.MergeMode = true;
    io.Fonts->AddFontFromFileTTF(sys.c_str(), px - 1.f, &m, ranges);
  }
  return f;
}
static void LoadFont(ImGuiIO& io) {
  static const ImWchar ranges[] = { 0x0020, 0x00FF, 0x0400, 0x052F, 0x2000, 0x206F, 0x2190, 0x21FF, 0x2200, 0x22FF,
                                    0x2500, 0x25FF, 0 };
  const std::string sys = SystemFont();
  ImFont* body = nullptr;
  ImFont* title = nullptr;
  ImFont* objective = nullptr;
  if (AlienMod::GameFontTTF("Isolation_Bold_RU", true, s_fontBody)) body = AddGameFont(io, s_fontBody, 18.f, ranges, sys);
  if (body && AlienMod::GameFontTTF("JixellationRU", false, s_fontTitle)) title = AddGameFont(io, s_fontTitle, 21.f, ranges, sys);
  if (AlienMod::GameFontTTF("JixellationRU", true, s_fontObjective))
    objective = AddGameFont(io, s_fontObjective, 24.f, ranges, sys);
  if (objective) Log("ImGui: objective font loaded (Jixellation Bold)");
  if (body) {
    io.FontDefault = body;
    Log("ImGui: шрифты игры (Isolation%s)", title ? " + Jixellation" : "");
  } else {
    if (!sys.empty()) body = io.Fonts->AddFontFromFileTTF(sys.c_str(), 17.f, nullptr, ranges);
    if (!body) body = io.Fonts->AddFontDefault();
    Log("ImGui: шрифты игры не нашлись (DATA\\UI.PAK) — системный шрифт");
  }
  AlienMod::SetFonts(body, title, objective);
}

static bool InitImGui(IDXGISwapChain* sc) {
  DXGI_SWAP_CHAIN_DESC d;
  if (FAILED(sc->GetDesc(&d)) || FAILED(sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&s_dev)))) return false;
  s_dev->GetImmediateContext(&s_ctx);
  s_sc = sc;
  s_hwnd = d.OutputWindow;
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;  // не писать imgui.ini в папку игры
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;  // курсор рисуем сами (AlienMod::DrawCursor)
  ImGui::StyleColorsDark();
  AlienMod::ApplyStyle();
  LoadFont(io);
  ImGui_ImplWin32_Init(s_hwnd);
  ImGui_ImplDX11_Init(s_dev, s_ctx);
  s_origWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(s_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(WndProc)));
  Log("ImGui: окно %p, %s / Insert — меню", static_cast<void*>(s_hwnd), MenuKeyName());
  return true;
}

// ============================ меню: одно окно, слева страницы ============================
enum { P_PHOTO = AlienMod::PP_COUNT, P_REPLAY, P_LEVELS, P_LOG, P_COUNT };
constexpr std::array<const wchar_t*, P_COUNT> kMenuSectionKeys{
    L"main", L"camera", L"movement", L"alien", L"attack_ai", L"facehuggers", L"vents", L"spawn",
    L"screen", L"keys", L"mod", L"photo", L"replay", L"levels", L"log"};
static_assert(AlienMod::PP_MOD + 1 == AlienMod::PP_COUNT);

static std::wstring MenuConfig() {
  const std::filesystem::path base(ModBase());
  for (auto dir = base.parent_path(); !dir.empty() && dir != dir.root_path(); dir = dir.parent_path()) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(dir / L"CMakeLists.txt", ec) &&
        std::filesystem::is_regular_file(dir / L"runUI.bat", ec))
      return (dir / base.filename()).wstring() + L".ini";
  }
  return base.wstring() + L".ini";
}

static std::array<bool, P_COUNT> LoadMenuSections(const std::wstring& path) {
  std::array<bool, P_COUNT> visible{};
  for (int i = 0; i < P_COUNT; ++i) {
    visible[i] = GetPrivateProfileIntW(L"menu_sections", kMenuSectionKeys[i], 1, path.c_str()) != 0;
  }
  return visible;
}

static void SaveMenuSection(const std::wstring& path, int page, bool visible) {
  if (!WritePrivateProfileStringW(L"menu_sections", kMenuSectionKeys[page], visible ? L"1" : L"0", path.c_str()))
    Log("menu: failed to save section visibility (error %lu)", GetLastError());
}

using MenuOrder = std::array<int, P_COUNT>;
static MenuOrder LoadMenuOrder(const std::wstring& path) {
  MenuOrder order{}, rank{};
  for (int i = 0; i < P_COUNT; ++i) {
    order[i] = i;
    rank[i] = GetPrivateProfileIntW(L"menu_order", kMenuSectionKeys[i], i, path.c_str());
  }
  std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return rank[a] < rank[b]; });
  return order;
}

static void MoveMenuSection(MenuOrder& order, int from, int to, const std::wstring& path) {
  const auto a = std::find(order.begin(), order.end(), from);
  const auto b = std::find(order.begin(), order.end(), to);
  if (a == order.end() || b == order.end() || a == b) return;
  if (a < b) std::rotate(a, a + 1, b + 1);
  else std::rotate(b, a, a + 1);
  std::wstring values;
  for (int i = 0; i < P_COUNT; ++i) {
    values += std::wstring(kMenuSectionKeys[order[i]]) + L"=" + std::to_wstring(i);
    values.push_back(L'\0');
  }
  if (!WritePrivateProfileSectionW(L"menu_order", values.c_str(), path.c_str()))
    Log("menu: failed to save section order (error %lu)", GetLastError());
}

static void SaveMenuLayout(const std::wstring& path, const wchar_t* key, int value) {
  if (!WritePrivateProfileStringW(L"menu_layout", key, std::to_wstring(value).c_str(), path.c_str()))
    Log("menu: failed to save layout (error %lu)", GetLastError());
}

static bool DrawSectionSettings(const BUI::NavItem* nav, std::array<bool, P_COUNT>& visible, const std::wstring& path,
                                int& theme) {
  BUI::PageTitle(TR("Разделы меню", "Menu sections"), TR("выбери, что отображать слева", "choose what to show in the sidebar"),
                 BUI::ICO_GEAR);
  ImGui::Spacing();
  const char* const themes[]{TR("Зелёная", "Green"), TR("Лёд", "Ice"), TR("Янтарь", "Amber"), TR("Сирень", "Lilac")};
  const bool themeChanged = BUI::Combo(TR("Тема меню###menutheme", "Menu theme###menutheme"), &theme, themes, 4);
  ImGui::Spacing();
  if (BUI::Button(TR("Показать все###menuall", "Show all###menuall"), BUI::BtnGhost,
                  std::find(visible.begin(), visible.end(), false) != visible.end())) {
    for (int i = 0; i < P_COUNT; ++i) {
      if (!visible[i]) SaveMenuSection(path, i, true);
      visible[i] = true;
    }
  }
  ImGui::Spacing();
  for (int i = 0; i < P_COUNT; ++i) {
    ImGui::PushID(i);
    if (BUI::Toggle(nav[i].label, &visible[i])) SaveMenuSection(path, i, visible[i]);
    ImGui::PopID();
  }
  return themeChanged;
}

static void DrawSectionPage(int page) {
  if (s_devtools)
    BUI::TextWrappedCol(BUI::P().danger, "%s",
                        TR("Загружен старый AlienIsolation.DevTools.asi — убери его из папки игры, это второе меню.",
                           "An old AlienIsolation.DevTools.asi is loaded — remove it from the game folder, it's a second menu."));
  if (page < AlienMod::PP_COUNT) {
    const AlienMod::PanelPageInfo pi = AlienMod::PanelPage(page);
    BUI::PageTitle(pi.name, pi.sub, BUI::Icon(pi.icon));
    AlienMod::DrawPanelPage(page);
  } else if (page == P_PHOTO) {
    BUI::PageTitle(TR("Фоторежим", "Photo mode"), TR("свободная камера, машинима, постобработка",
                                                    "free camera, machinima, post-processing"), BUI::ICO_APERTURE);
    AlienMod::DrawPhotoBody();
  } else if (page == P_REPLAY) {
    BUI::PageTitle(TR("Повторы", "Replay"), TR("запись сцены и просмотр с разных камер",
                                              "record a scene and watch it from different cameras"), BUI::ICO_CAMERA);
    AlienMod::DrawReplayBody();
  } else if (page == P_LEVELS) {
    BUI::PageTitle(TR("Уровни", "Levels"), TR("загрузить уровень прямо из движка", "load a level straight from the engine"),
                   BUI::ICO_LAYERS);
    DrawLevelsBody();
  } else {
    BUI::PageTitle(TR("Лог", "Log"), TR("то же, что в AlienModUI.log", "the same as in AlienModUI.log"), BUI::ICO_TERMINAL);
    AlienMod::DrawLogBody();
  }
}

// Оформление — booster_ui (меню друга по мотивам ZDS-Booster) в палитре терминала Seegson. Окно появляется и
// прячется плавно, индикатор страницы скользит, разделы внутри раскрываются с анимацией
static void DrawMain(float openT) {
  BUI::NavItem nav[P_COUNT];
  for (int i = 0; i < AlienMod::PP_COUNT; i++) {
    const AlienMod::PanelPageInfo pi = AlienMod::PanelPage(i);
    nav[i] = { pi.name, BUI::Icon(pi.icon), pi.badge };
  }
  nav[P_PHOTO] = { TR("Фоторежим", "Photo mode"), BUI::ICO_APERTURE, photo.on ? TR("вкл", "on") : nullptr };
  nav[P_REPLAY] = { TR("Повторы", "Replay"), BUI::ICO_CAMERA, nullptr };
  nav[P_LEVELS] = { TR("Уровни", "Levels"), BUI::ICO_LAYERS, nullptr };
  nav[P_LOG] = { TR("Лог", "Log"), BUI::ICO_TERMINAL, nullptr };
  static const std::wstring config = MenuConfig();
  static auto visible = LoadMenuSections(config);
  static auto order = LoadMenuOrder(config);
  static int theme = std::clamp(int(GetPrivateProfileIntW(L"menu_layout", L"theme", 0, config.c_str())), 0, 3);
  static bool initialized = false, sizeDirty = false;
  static ImVec2 initialSize(
      std::clamp(int(GetPrivateProfileIntW(L"menu_layout", L"width", 900, config.c_str())), 640, 8192),
      std::clamp(int(GetPrivateProfileIntW(L"menu_layout", L"height", 700, config.c_str())), 380, 8192));
  static ImVec2 lastSize{};
  if (!initialized) {
    BUI::SetSectionConfig(config);
    BUI::SetTheme(theme);
    BUI::ApplyStyle();
    initialized = true;
  }
  static int top = std::clamp(int(GetPrivateProfileIntW(L"menu_layout", L"tab", 0, config.c_str())), 0, 1);
  static int page = std::clamp(int(GetPrivateProfileIntW(L"menu_layout", L"page", 0, config.c_str())), 0, P_COUNT - 1);
  const int previousTop = top, previousPage = page;
  bool open = true;
  bool themeChanged = false;
  char sub[128];
  snprintf(sub, sizeof sub, TR("SEEGSON TERMINAL  ·  %s / Insert — меню", "SEEGSON TERMINAL  ·  %s / Insert — menu"), MenuKeyName());
  if (BUI::BeginWindow("###AlienPlayable", "ALIEN PLAYABLE", sub, initialSize, &open, openT)) {
    const ImVec2 size = ImGui::GetWindowSize();
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && lastSize.x &&
        (size.x != lastSize.x || size.y != lastSize.y)) sizeDirty = true;
    if (sizeDirty && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      SaveMenuLayout(config, L"width", int(size.x));
      SaveMenuLayout(config, L"height", int(size.y));
      sizeDirty = false;
    }
    lastSize = size;
    const char* const tabs[]{TR("Управление", "Controls"), TR("Разделы", "Sections")};
    BUI::Segmented("##top-tabs", tabs, 2, &top, std::min(305.f, ImGui::GetContentRegionAvail().x));
    ImGui::Spacing();
    if (top == 1) {
      if (ImGui::BeginChild("##section-settings", ImVec2(0.f, 0.f), false))
        themeChanged = DrawSectionSettings(nav, visible, config, theme);
      ImGui::EndChild();
    } else {
      BUI::NavItem menu[P_COUNT];
      int pages[P_COUNT], count = 0, selected = 0;
      for (int i : order) {
        if (!visible[i]) continue;
        if (i == page) selected = count;
        pages[count] = i;
        menu[count++] = nav[i];
      }
      if (!count) {
        BUI::TextWrappedCol(BUI::P().textDim, "%s", TR("Все разделы скрыты. Их можно вернуть во вкладке «Разделы».",
                                                    "All sections are hidden. You can restore them in the Sections tab."));
        if (BUI::Button(TR("Настроить разделы###menuempty", "Configure sections###menuempty"), BUI::BtnTinted)) top = 1;
      } else {
        int moveFrom = -1, moveTo = -1;
        BUI::Sidebar("##nav", menu, count, &selected, 190.f, &moveFrom, &moveTo);
        if (moveFrom >= 0 && moveTo >= 0) MoveMenuSection(order, pages[moveFrom], pages[moveTo], config);
        page = pages[selected];
        ImGui::PushID(page);  // independent scroll position/content history for every page
        if (BUI::BeginContent("##page")) DrawSectionPage(page);
        BUI::EndContent();
        ImGui::PopID();
      }
    }
  }
  BUI::EndWindow();
  if (themeChanged) {
    BUI::SetTheme(theme);
    BUI::ApplyStyle();
    SaveMenuLayout(config, L"theme", theme);
  }
  if (top != previousTop) SaveMenuLayout(config, L"tab", top);
  if (page != previousPage) SaveMenuLayout(config, L"page", page);
  if (!open && s_show) {  // крестик в заголовке
    s_show = false;
    Log("меню закрыто");
  }
}

// видно, что наше ImGui живо, даже когда меню закрыто и уровня с Чужим нет
static void DrawWatermark() {
  ImGuiIO& io = ImGui::GetIO();
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 14, io.DisplaySize.y - 14), ImGuiCond_Always, ImVec2(1.f, 1.f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.f);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, BUI::Fade(BUI::P().surface, 0.85f));
  ImGui::PushStyleColor(ImGuiCol_Border, BUI::Fade(BUI::P().borderLight, 0.8f));
  ImGui::PushStyleColor(ImGuiCol_Text, BUI::P().text);
  const ImGuiWindowFlags f = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
  if (ImGui::Begin("##alienmark", nullptr, f)) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    BUI::DrawIcon(dl, ImVec2(p.x + 9.f, p.y + 9.f), 17.f, BUI::ICO_ALIEN, BUI::P().primary);
    ImGui::Dummy(ImVec2(22.f, 18.f));
    ImGui::SameLine();
    ImGui::Text(TR("Alien Playable — %s / Insert: меню", "Alien Playable — %s / Insert: menu"), MenuKeyName());
  }
  ImGui::End();
  ImGui::PopStyleColor(3);
  ImGui::PopStyleVar();
}

static HRESULT __stdcall VtPresent(IDXGISwapChain* sc, UINT sync, UINT flags);

// Переход с inline-хука (MinHook на начале функции Present) на подмену в vtable swapchain: начало Present правят
// и другие (Steam overlay, DevTools/Detours), и наш прыжок могли перезаписать — vtable этим не задевается.
static void SwitchToVtable(IDXGISwapChain* sc) {
  void** vt = *reinterpret_cast<void***>(sc);
  if (vt[8] == reinterpret_cast<void*>(&VtPresent)) return;
  MH_DisableHook(s_presentTarget);  // иначе оригинал из vtable снова зайдёт в наш inline-хук
  DWORD old;
  if (!VirtualProtect(&vt[8], sizeof(void*), PAGE_READWRITE, &old)) {
    MH_EnableHook(s_presentTarget);
    Log("ImGui: vtable не открылась на запись — остаюсь на inline-хуке");
    return;
  }
  s_vtOrig = reinterpret_cast<PresentFn>(vt[8]);
  vt[8] = reinterpret_cast<void*>(&VtPresent);
  VirtualProtect(&vt[8], sizeof(void*), old, &old);
  Log("ImGui: Present перехвачен через vtable swapchain");
}

static void Sharpen(ID3D11Texture2D* bb, float k, float ductLift);  // ниже: резкость фоторежима
static void SharpenRelease();
// отцепление мода (reload.cpp): в потоке рендера — выключить ImGui, вернуть Present в vtable и WndProc окна
static void UiShutdown() {
  if (s_sc && s_vtOrig) {
    void** vt = *reinterpret_cast<void***>(s_sc);
    DWORD old;
    if (vt[8] == reinterpret_cast<void*>(&VtPresent) && VirtualProtect(&vt[8], sizeof(void*), PAGE_READWRITE, &old)) {
      vt[8] = reinterpret_cast<void*>(s_vtOrig);
      VirtualProtect(&vt[8], sizeof(void*), old, &old);
    }
  }
  // WndProc возвращаем, только если сверху наш (иначе кто-то подцепился после нас — наш просто пропускает всё)
  if (s_hwnd && s_origWndProc && GetWindowLongPtrW(s_hwnd, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(&WndProc))
    SetWindowLongPtrW(s_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(s_origWndProc));
  SharpenRelease();
  if (s_huntScissor) s_huntScissor->Release(), s_huntScissor = nullptr;
  if (ImGui::GetCurrentContext()) {
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
  }
  s_show = false;
  s_failed = true;  // Present дальше идёт мимо (vtable мог перехватить кто-то ещё поверх нас)
  Log("ImGui: menu off, Present and window procedure given back");
}
// ---- отладка: кадр игры в dev\shot_N.bmp (в 2 раза меньше), без меню мода ----
static void CaptureFrame(ID3D11Texture2D* bb) {
  D3D11_TEXTURE2D_DESC d;
  bb->GetDesc(&d);
  if (d.SampleDesc.Count != 1) return Log("shot: multisampled back buffer — skipped");
  D3D11_TEXTURE2D_DESC sd = d;
  sd.Usage = D3D11_USAGE_STAGING, sd.BindFlags = 0, sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ, sd.MiscFlags = 0;
  sd.MipLevels = 1, sd.ArraySize = 1;
  ID3D11Texture2D* st = nullptr;
  if (FAILED(s_dev->CreateTexture2D(&sd, nullptr, &st)) || !st) return Log("shot: no staging texture");
  s_ctx->CopyResource(st, bb);
  D3D11_MAPPED_SUBRESOURCE m;
  if (SUCCEEDED(s_ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
    const unsigned W = d.Width / 2, H = d.Height / 2, row = (W * 3 + 3) & ~3u;
    std::vector<uint8_t> px(size_t(row) * H);
    const bool bgra = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    const bool r10 = d.Format == DXGI_FORMAT_R10G10B10A2_UNORM;
    for (unsigned y = 0; y < H; y++) {
      const uint32_t* src = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(m.pData) + size_t(y * 2) * m.RowPitch);
      uint8_t* dst = &px[size_t(H - 1 - y) * row];
      for (unsigned x = 0; x < W; x++) {
        const uint32_t v = src[x * 2];
        uint8_t r, g, b;
        if (r10) r = uint8_t((v & 0x3ff) >> 2), g = uint8_t(((v >> 10) & 0x3ff) >> 2), b = uint8_t(((v >> 20) & 0x3ff) >> 2);
        else if (bgra) b = uint8_t(v), g = uint8_t(v >> 8), r = uint8_t(v >> 16);
        else r = uint8_t(v), g = uint8_t(v >> 8), b = uint8_t(v >> 16);
        dst[x * 3] = b, dst[x * 3 + 1] = g, dst[x * 3 + 2] = r;
      }
    }
    s_ctx->Unmap(st, 0);
    const std::wstring base = ModBase();
    const size_t sl = base.find_last_of(L'\\');
    wchar_t name[32];
    swprintf(name, 32, L"\\dev\\shot_%d.bmp", g_shotIdx.load());
    const std::wstring path = (sl == std::wstring::npos ? std::wstring(L".") : base.substr(0, sl)) + name;
    if (FILE* f = _wfopen(path.c_str(), L"wb")) {
      const uint32_t fsz = 54 + uint32_t(px.size());
      uint8_t h[54] = { 'B', 'M' };
      auto put = [&](int o, uint32_t v) { memcpy(h + o, &v, 4); };
      put(2, fsz), put(10, 54), put(14, 40), put(18, W), put(22, H);
      h[26] = 1, h[28] = 24;
      put(34, uint32_t(px.size()));
      fwrite(h, 1, 54, f);
      fwrite(px.data(), 1, px.size(), f);
      fclose(f);
      Log("shot: dev\\shot_%d.bmp (%ux%u, format %d)", g_shotIdx.load(), W, H, int(d.Format));
    }
  }
  st->Release();
}
static void Frame(IDXGISwapChain* sc) {
  static bool inFrame = false;
  static unsigned frames = 0;
  if (g_uiUnload == 1 && !inFrame && s_sc && sc == s_sc) {
    UiShutdown();
    g_uiUnload = 2;
    return;
  }
  if (s_failed || inFrame || g_uiUnload != 0) return;
  inFrame = true;
  if (!s_sc) {
    if (!InitImGui(sc)) {
      s_failed = true;
      Log("ImGui: не удалось взять устройство D3D11 у swapchain");
      inFrame = false;
      return;
    }
    s_initAt = NowMs();
    s_devtools = GetModuleHandleW(L"AlienIsolation.DevTools.asi") != nullptr;
    if (s_devtools) Log("ВНИМАНИЕ: загружен AlienIsolation.DevTools.asi — два ImGui на одном Present, лучше убрать .asi из папки игры");
    SwitchToVtable(sc);
  }
  if (sc != s_sc) {  // другой swapchain (например видео) — рисуем только в основной
    inFrame = false;
    return;
  }
  frames++;
  if (frames == 1 || frames == 100 || frames == 1000) Log("ImGui: кадр %u", frames);
  ImGuiIO& io = ImGui::GetIO();
  io.MouseDrawCursor = false;  // свой курсор — AlienMod::DrawCursor
  ImGui_ImplDX11_NewFrame();
  ImGui_ImplWin32_NewFrame();
  ImGui::NewFrame();
  BUI::NewFrame();
  const bool lobbyInput = AlienMod::LobbyIdInputActive();
  AlienMod::SetUiInput(s_show || lobbyInput, lobbyInput || (s_show && io.WantTextInput));
  if (!s_show) {
    g_photoPlacement = g_photoPlacementLook = g_photoTransforming = false;
    g_photoPlacementInput = 0;
  }
  const bool roleOverlay = AlienMod::DrawHud();
  // открытие/закрытие меню — плавно: пока прогресс не догас, окно ещё рисуется (ввод при этом уже у игры)
  const float menuT = BUI::Anim(ImGui::GetID("##menuOpen"), s_show ? 1.f : 0.f, 13.f);
  if (roleOverlay) {
    s_show = false;
    AlienMod::SetUiInput(false, false);
  } else if (s_show || menuT > 0.004f) {
    if (!s_show || !AlienMod::DrawPhotoGizmoBar()) DrawMain(menuT);
    if (s_show) {
      AlienMod::DrawPhotoLightGizmo();
      AlienMod::DrawCursor();
    }
  } else if (!MpAlienGameplay() && NowMs() - s_initAt < 30000) {
    DrawWatermark();
  }
  if (!roleOverlay) {
    AlienMod::DrawLobbyIdInput();
    if (lobbyInput && !s_show) AlienMod::DrawCursor();
  }
  ImGui::Render();
  ID3D11Texture2D* bb = nullptr;
  bool drawn = false;
  if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))) && bb) {
    const float k = PhotoSharpen();
    static float ductLift = 0.f;
    const float wantLift = g_ductVisibility.load() && !PhotoActive() ? 1.f : 0.f;
    if (PhotoActive()) ductLift = 0.f;
    else ductLift += (wantLift - ductLift) * std::min(1.f, io.DeltaTime * 10.f);
    if (std::fabs(ductLift - wantLift) < 0.001f) ductLift = wantLift;
    if (k > 0.001f || ductLift > 0.f || PhotoLighting::HasFog()) Sharpen(bb, k, ductLift);  // before UI: lift shadows only inside ducts
    ID3D11RenderTargetView* rtv = nullptr;  // каждый кадр заново: так не нужен хук ResizeBuffers
    if (SUCCEEDED(s_dev->CreateRenderTargetView(bb, nullptr, &rtv)) && rtv) {
      s_ctx->OMSetRenderTargets(1, &rtv, nullptr);
      ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
      rtv->Release();
      drawn = true;
      static ms_t shotAt = 0;  // отладка: кадр вместе с HUD мода
      if (g_shotLeft > 0 && NowMs() >= shotAt) {
        shotAt = NowMs() + ms_t(g_shotEvery.load());
        CaptureFrame(bb);
        g_shotIdx++, g_shotLeft--;
      }
    }
    bb->Release();
  }
  static bool warned = false;
  if (!drawn && !warned) {
    warned = true;
    Log("ImGui: не удалось создать render target из back buffer — рисовать некуда");
  }
  inFrame = false;
}

// ============================ резкость фоторежима ============================
// В движке своей резкости на ПК нет (local_contrast_factor никуда не идёт), поэтому — свой проход по готовому кадру.
static ID3D11VertexShader* s_shVs = nullptr;
static ID3D11PixelShader* s_shPs = nullptr;
static ID3D11Buffer* s_shCb = nullptr;
static ID3D11SamplerState* s_shSmp = nullptr;
static ID3D11Texture2D* s_shCopy = nullptr;
static ID3D11ShaderResourceView* s_shSrv = nullptr;
static ID3D11ShaderResourceView* s_steamAtlas = nullptr;
static bool s_steamAtlasAttempted = false;
static D3D11_TEXTURE2D_DESC s_shDesc{};
static bool s_shFailed = false;
struct alignas(16) PhotoPassConstants {
  float image[4], camera[4], forward[4], right[4], up[4], fogParams[4];
  struct Volume { float sphere[4], tint[4], flow[4]; } fog[PhotoLighting::MaxFog];
};
static_assert(PhotoLighting::MaxFog == 8);
static const char kSharpenHlsl[] =
    "struct VO { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
    "VO VS(uint id : SV_VertexID) { VO o; o.uv = float2((id << 1) & 2, id & 2);"
    " o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
    "Texture2D t0 : register(t0); SamplerState s0 : register(s0);\n"
    "Texture2D<float> depthTexture : register(t1);\n"
    "Texture2D steamAtlas : register(t2);\n"
    "struct Volume { float4 sphere; float4 tint; float4 flow; };\n"
    "cbuffer C : register(b0) { float4 p, camera, forward, right, up, fogParams; Volume fog[8]; };\n"
    "float SteamOpacity(Volume v, float3 ray, float scene, float nearZ) {"
    " float3 q = v.sphere.xyz - camera.xyz, axis = v.flow.xyz;"
    " float size = v.sphere.w, bound = size * 1.30;"
    " float3 mid = q + axis * (size * 0.60);"
    " float along = dot(mid,ray);"
    " if (along+bound <= nearZ || along-bound >= scene || dot(mid,mid)-along*along >= bound*bound) return 0;"
    " float3 lateral = normalize(cross(abs(axis.y) < 0.95 ? float3(0,1,0) : float3(1,0,0),axis));"
    " float3 vertical = cross(axis,lateral);"
    " float3 viewRight = normalize(right.xyz), viewUp = normalize(up.xyz);"
    " float depthFactor = dot(ray,forward.xyz), transmittance = 1;"
    " [loop] for (int j = 0; j < 24; ++j) {"
    "  float f = float(j), sequence = (v.flow.w + f * 0.50) / 12;"
    "  float age = frac(sequence), seed = frac((f+floor(sequence)*23.39)*0.618034);"
    "  float travel = 0.67*(1-exp(-36*age)) + 0.48*age;"
    "  float angle = seed*6.283185, spread = (0.02+0.27*age)*(0.40+0.60*frac(seed*17.93));"
    "  float3 center = q + size*(axis*travel + (lateral*cos(angle)+vertical*sin(angle))*spread);"
    "  float radius = size*lerp(0.05,0.50,age);"
    "  float at = dot(center,forward.xyz) / max(0.01,depthFactor);"
    "  if (at <= nearZ || at >= scene) continue;"
    "  float3 delta = ray*at-center;"
    "  float2 sprite = float2(dot(delta,viewRight), -dot(delta,viewUp))/radius;"
    "  if (dot(sprite,sprite) >= 1) continue;"
    "  float2 twist = float2(cos(angle),sin(angle));"
    "  sprite = float2(dot(sprite,twist),dot(sprite,float2(-twist.y,twist.x)));"
    "  float frame = floor(frac(age*2 + seed)*16);"
    "  float2 cell = float2(fmod(frame,4),floor(frame*0.25));"
    "  float2 tile = (cell*256 + (sprite*0.5+0.5)*255 + 0.5) / 1024;"
    "  float fade = saturate(age*10)*saturate((1-age)*5)*saturate((scene-at)/max(0.02,radius));"
    "  float alpha = steamAtlas.SampleLevel(s0,tile,0).a * fade * saturate(1-dot(sprite,sprite));"
    "  transmittance *= 1-saturate(alpha*v.tint.w*0.36);"
    " }"
    " return -log(max(0.0001,transmittance));"
    "}\n"
    "float3 ApplyFog(float3 c, float2 uv) {"
    " float2 ndc = uv * float2(2, -2) + float2(-1, 1);"
    " float3 d = normalize(forward.xyz + ndc.x * right.xyz + ndc.y * up.xyz);"
    " float z = depthTexture.Sample(s0, uv);"
    " float nearZ = fogParams.x, farZ = fogParams.y;"
    " float scene = (nearZ * farZ) / max(nearZ, farZ - z*(farZ-nearZ));"
    " scene /= max(0.01, dot(d, forward.xyz));"
    " float extinction = 0; float3 tint = 0;"
    " [loop] for (int v = 0; v < (int)camera.w; ++v) {"
    "  if (((uint)fogParams.z & (1u << (uint)v)) != 0) {"
    "   if (fogParams.w > 0) {"
    "    float steam = SteamOpacity(fog[v],d,scene,nearZ);"
    "    tint += steam*fog[v].tint.rgb; extinction += steam;"
    "   }"
    "   continue;"
    "  }"
    "  float3 axis = fog[v].flow.xyz;"
    "  float3 q = fog[v].sphere.xyz - camera.xyz;"
    "  float3 qe = q - axis * (dot(q,axis)*0.39);"
    "  float3 de = d - axis * (dot(d,axis)*0.39);"
    "  float dd = dot(de,de), along = dot(qe,de)/dd;"
    "  float r2 = fog[v].sphere.w*fog[v].sphere.w;"
    "  float radial = max(0, dot(qe,qe)-along*along*dd);"
    "  if (radial >= r2) continue;"
    "  float h = sqrt((r2-radial)/dd);"
    "  float a = max(nearZ,along-h), b = min(scene,along+h);"
    "  if (b <= a) continue;"
    "  float stepSize = (b-a)/7, contribution = 0;"
    "  [unroll] for (int j=0; j<7; ++j) {"
    "   float ray = a+(j+0.5)*stepSize;"
    "   float3 p = ray*d-q;"
    "   float3 flow = p + axis*fog[v].flow.w;"
    "   float n = sin(dot(flow,float3(2.5,3.1,1.6)) + 1.1*sin(dot(flow,float3(-2.6,1.4,1.9))));"
    "   float n2 = sin(dot(flow,float3(-4.8,3.9,5.7))+1.8*n);"
    "   float edge = saturate(1-(radial+dd*(ray-along)*(ray-along))/r2);"
    "   contribution += edge*saturate(0.55+0.34*n+0.19*n2);"
    "  }"
    "  contribution *= stepSize*fog[v].tint.w*1.6;"
    "  tint += contribution*fog[v].tint.rgb; extinction += contribution;"
    " }"
    " return lerp(c,tint/max(0.0001,extinction),1-exp(-extinction));"
    "}\n"
    "float4 PS(VO i) : SV_Target { float3 c = t0.Sample(s0, i.uv).rgb;"
    " float3 n = t0.Sample(s0, i.uv + float2(p.y, 0)).rgb + t0.Sample(s0, i.uv - float2(p.y, 0)).rgb"
    " + t0.Sample(s0, i.uv + float2(0, p.z)).rgb + t0.Sample(s0, i.uv - float2(0, p.z)).rgb;"
    " float3 d = c - n * 0.25; d = clamp(d, -0.2, 0.2);"
    " c = saturate(c + d * p.x);"
    " if (p.w > 0) { float3 lit = sqrt(c) * 0.95 + 0.05; c = lerp(c, lit, p.w); }"
    " if (camera.w > 0) c = ApplyFog(c, i.uv);"
    " return float4(saturate(c), 1); }\n";
static DXGI_FORMAT ViewFormat(DXGI_FORMAT f) {
  switch (f) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return f;
  }
}
// компилятор шейдеров — из системы по имени, а не импортом: без d3dcompiler_47.dll (старые Windows) мод всё равно
// грузится, просто без резкости фоторежима
typedef HRESULT(WINAPI* D3DCompileFn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT,
                                      UINT, ID3DBlob**, ID3DBlob**);
static D3DCompileFn LoadD3DCompile() {
  for (const wchar_t* n : { L"d3dcompiler_47.dll", L"d3dcompiler_46.dll", L"d3dcompiler_43.dll" })
    if (HMODULE m = LoadLibraryW(n))
      if (auto f = reinterpret_cast<D3DCompileFn>(GetProcAddress(m, "D3DCompile"))) return f;
  return nullptr;
}
static bool SharpenInit() {
  if (s_shPs) return true;
  if (s_shFailed) return false;
  s_shFailed = true;
  const D3DCompileFn D3DCompile = LoadD3DCompile();
  if (!D3DCompile) return Log("sharpen: no d3dcompiler_47/46/43.dll — photo sharpness is off"), false;
  ID3DBlob *vs = nullptr, *ps = nullptr, *err = nullptr;
  if (FAILED(D3DCompile(kSharpenHlsl, sizeof kSharpenHlsl - 1, "sharpen", nullptr, nullptr, "VS", "vs_4_0", 0, 0, &vs, &err)) ||
      FAILED(D3DCompile(kSharpenHlsl, sizeof kSharpenHlsl - 1, "sharpen", nullptr, nullptr, "PS", "ps_4_0", 0, 0, &ps, &err))) {
    Log("sharpen: shader compile failed: %s", err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
    if (err) err->Release();
    if (vs) vs->Release();
    return false;
  }
  bool ok = SUCCEEDED(s_dev->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &s_shVs)) &&
            SUCCEEDED(s_dev->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &s_shPs));
  vs->Release(), ps->Release();
  D3D11_BUFFER_DESC bd{ sizeof(PhotoPassConstants), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
  ok = ok && SUCCEEDED(s_dev->CreateBuffer(&bd, nullptr, &s_shCb));
  D3D11_SAMPLER_DESC sd{};
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.MaxLOD = D3D11_FLOAT32_MAX;
  ok = ok && SUCCEEDED(s_dev->CreateSamplerState(&sd, &s_shSmp));
  if (!ok) return Log("sharpen: D3D11 objects failed"), false;
  s_shFailed = false;
  Log("sharpen: ready");
  return true;
}
static void LoadSteamAtlas() {
  if (s_steamAtlasAttempted) return;
  s_steamAtlasAttempted = true;
  wchar_t executable[32768];
  const DWORD n = GetModuleFileNameW(nullptr, executable, DWORD(std::size(executable)));
  if (!n || n >= std::size(executable)) return;
  const auto bytes = SteamAtlas::Read(std::filesystem::path(executable).parent_path());
  if (bytes.empty()) {
    Log("photo steam: game texture FX_Muzzle_smoke_anim_2 not found");
    return;
  }
  D3D11_TEXTURE2D_DESC d{};
  d.Width = d.Height = SteamAtlas::Size;
  d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
  d.Format = DXGI_FORMAT_BC7_UNORM;
  d.Usage = D3D11_USAGE_IMMUTABLE;
  d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  const D3D11_SUBRESOURCE_DATA upload{bytes.data(), SteamAtlas::Size * 4, 0};
  ID3D11Texture2D* texture = nullptr;
  if (SUCCEEDED(s_dev->CreateTexture2D(&d, &upload, &texture))) {
    s_dev->CreateShaderResourceView(texture, nullptr, &s_steamAtlas);
    texture->Release();
  }
  Log("photo steam: FX_Muzzle_smoke_anim_2 %s", s_steamAtlas ? "ready" : "D3D11 upload failed");
}

static void SharpenRelease() {
  if (s_steamAtlas) s_steamAtlas->Release(), s_steamAtlas = nullptr;
  s_steamAtlasAttempted = false;
  for (IUnknown* o : std::initializer_list<IUnknown*>{ s_shVs, s_shPs, s_shCb, s_shSmp, s_shSrv, s_shCopy })
    if (o) o->Release();
  s_shVs = nullptr, s_shPs = nullptr, s_shCb = nullptr, s_shSmp = nullptr, s_shSrv = nullptr, s_shCopy = nullptr;
  AcquireSRWLockExclusive(&s_fogDepthLock);
  if (s_fogDepthView) s_fogDepthView->Release();
  if (s_fogDepthCopy) s_fogDepthCopy->Release();
  s_fogDepthView = nullptr;
  s_fogDepthCopy = nullptr;
  s_depthStamp = 0;
  ReleaseSRWLockExclusive(&s_fogDepthLock);
}
static void Sharpen(ID3D11Texture2D* bb, float k, float ductLift) {
  D3D11_TEXTURE2D_DESC d;
  bb->GetDesc(&d);
  if (d.SampleDesc.Count > 1 || !SharpenInit()) return;
  if (!s_shCopy || d.Width != s_shDesc.Width || d.Height != s_shDesc.Height || d.Format != s_shDesc.Format) {
    if (s_shSrv) s_shSrv->Release(), s_shSrv = nullptr;
    if (s_shCopy) s_shCopy->Release(), s_shCopy = nullptr;
    D3D11_TEXTURE2D_DESC c = d;
    c.BindFlags = D3D11_BIND_SHADER_RESOURCE, c.CPUAccessFlags = 0, c.MiscFlags = 0, c.Usage = D3D11_USAGE_DEFAULT;
    c.MipLevels = 1, c.ArraySize = 1;
    D3D11_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = ViewFormat(d.Format), v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, v.Texture2D.MipLevels = 1;
    if (FAILED(s_dev->CreateTexture2D(&c, nullptr, &s_shCopy)) || FAILED(s_dev->CreateShaderResourceView(s_shCopy, &v, &s_shSrv))) {
      if (s_shCopy) s_shCopy->Release(), s_shCopy = nullptr;
      s_shFailed = true;
      Log("sharpen: copy texture failed (format %d)", int(d.Format));
      return;
    }
    s_shDesc = d;
  }
  ID3D11RenderTargetView* rtv = nullptr;
  D3D11_RENDER_TARGET_VIEW_DESC rd{};
  rd.Format = ViewFormat(d.Format), rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
  if (FAILED(s_dev->CreateRenderTargetView(bb, &rd, &rtv)) || !rtv) return;
  const auto fog = PhotoLighting::CaptureFog();
  ID3D11ShaderResourceView* depth = fog.count ? AcquirePhotoFogDepth() : nullptr;
  unsigned steamMask = 0;
  for (unsigned i = 0; i < fog.count; ++i)
    if (fog.volumes[i].steam) steamMask |= 1u << i;
  if (steamMask && depth) LoadSteamAtlas();
  if (!depth && k <= .001f && ductLift <= 0.f) { rtv->Release(); return; }
  s_ctx->CopyResource(s_shCopy, bb);
  D3D11_MAPPED_SUBRESOURCE m;
  if (SUCCEEDED(s_ctx->Map(s_shCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
    PhotoPassConstants data{};
    data.image[0] = k * 1.5f; data.image[1] = 1.f / float(d.Width);
    data.image[2] = 1.f / float(d.Height); data.image[3] = ductLift;
    if (depth) {
      const auto put = [](float* to, V3 v, float factor = 1.f) {
        to[0] = v.x * factor; to[1] = v.y * factor; to[2] = v.z * factor;
      };
      put(data.camera, fog.position);
      data.camera[3] = float(fog.count);
      put(data.forward, fog.forward);
      put(data.right, fog.right, fog.halfFov * float(d.Width) / d.Height);
      put(data.up, fog.up, fog.halfFov);
      data.fogParams[0] = fog.nearPlane;
      data.fogParams[1] = fog.farPlane;
      data.fogParams[2] = float(steamMask);
      data.fogParams[3] = s_steamAtlas ? 1.f : 0.f;
      for (unsigned i = 0; i < fog.count; ++i) {
        const auto& v = fog.volumes[i];
        put(data.fog[i].sphere, v.position);
        data.fog[i].sphere[3] = v.radius;
        std::copy_n(v.color, 3, data.fog[i].tint);
        data.fog[i].tint[3] = v.density;
        const float pitch = v.rotation.x, yaw = v.rotation.y;
        const V3 axis = v.steam ? V3{std::cos(pitch)*std::sin(yaw), std::sin(pitch), std::cos(pitch)*std::cos(yaw)} :
                                 PhotoLighting::ObjectUp(v.rotation);
        put(data.fog[i].flow, axis);
        data.fog[i].flow[3] = v.flowPhase;
      }
    }
    std::memcpy(m.pData, &data, sizeof data);
    s_ctx->Unmap(s_shCb, 0);
  } else {
    if (depth) depth->Release();
    rtv->Release();
    return;
  }
  // сохранить то, что трогаем (ImGui дальше сохраняет уже наше состояние — возвращаем игре её собственное)
  ID3D11RenderTargetView* oRtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
  ID3D11DepthStencilView* oDsv = nullptr;
  s_ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, oRtv, &oDsv);
  UINT nvp = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  D3D11_VIEWPORT oVp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
  s_ctx->RSGetViewports(&nvp, oVp);
  ID3D11RasterizerState* oRs = nullptr;
  s_ctx->RSGetState(&oRs);
  ID3D11BlendState* oBs = nullptr;
  FLOAT oBf[4];
  UINT oMask = 0;
  s_ctx->OMGetBlendState(&oBs, oBf, &oMask);
  ID3D11DepthStencilState* oDs = nullptr;
  UINT oRef = 0;
  s_ctx->OMGetDepthStencilState(&oDs, &oRef);
  ID3D11ShaderResourceView* oSrv[3]{};
  s_ctx->PSGetShaderResources(0, 3, oSrv);
  ID3D11SamplerState* oSmp = nullptr;
  s_ctx->PSGetSamplers(0, 1, &oSmp);
  ID3D11Buffer* oCb = nullptr;
  s_ctx->PSGetConstantBuffers(0, 1, &oCb);
  ID3D11PixelShader* oPs = nullptr;
  ID3D11VertexShader* oVs = nullptr;
  ID3D11ClassInstance* oPsI[256];
  ID3D11ClassInstance* oVsI[256];
  UINT nPsI = 256, nVsI = 256;
  s_ctx->PSGetShader(&oPs, oPsI, &nPsI);
  s_ctx->VSGetShader(&oVs, oVsI, &nVsI);
  ID3D11InputLayout* oIl = nullptr;
  s_ctx->IAGetInputLayout(&oIl);
  D3D11_PRIMITIVE_TOPOLOGY oTopo;
  s_ctx->IAGetPrimitiveTopology(&oTopo);
  ID3D11GeometryShader* oGs = nullptr;
  s_ctx->GSGetShader(&oGs, nullptr, nullptr);

  D3D11_VIEWPORT vp{ 0, 0, float(d.Width), float(d.Height), 0, 1 };
  s_ctx->OMSetRenderTargets(1, &rtv, nullptr);
  s_ctx->RSSetViewports(1, &vp);
  s_ctx->RSSetState(nullptr);
  s_ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  s_ctx->OMSetDepthStencilState(nullptr, 0);
  s_ctx->IASetInputLayout(nullptr);
  s_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  s_ctx->VSSetShader(s_shVs, nullptr, 0);
  s_ctx->GSSetShader(nullptr, nullptr, 0);
  s_ctx->PSSetShader(s_shPs, nullptr, 0);
  ID3D11ShaderResourceView* inputs[]{s_shSrv, depth, s_steamAtlas};
  s_ctx->PSSetShaderResources(0, 3, inputs);
  s_ctx->PSSetSamplers(0, 1, &s_shSmp);
  s_ctx->PSSetConstantBuffers(0, 1, &s_shCb);
  s_ctx->Draw(3, 0);
  ID3D11ShaderResourceView* none[3]{};
  s_ctx->PSSetShaderResources(0, 3, none);

  s_ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, oRtv, oDsv);
  s_ctx->RSSetViewports(nvp, oVp);
  s_ctx->RSSetState(oRs);
  s_ctx->OMSetBlendState(oBs, oBf, oMask);
  s_ctx->OMSetDepthStencilState(oDs, oRef);
  s_ctx->PSSetShaderResources(0, 3, oSrv);
  s_ctx->PSSetSamplers(0, 1, &oSmp);
  s_ctx->PSSetConstantBuffers(0, 1, &oCb);
  s_ctx->PSSetShader(oPs, oPsI, nPsI);
  s_ctx->VSSetShader(oVs, oVsI, nVsI);
  s_ctx->GSSetShader(oGs, nullptr, 0);
  s_ctx->IASetInputLayout(oIl);
  s_ctx->IASetPrimitiveTopology(oTopo);
  for (auto* r : oRtv)
    if (r) r->Release();
  if (oDsv) oDsv->Release();
  if (oRs) oRs->Release();
  if (oBs) oBs->Release();
  if (oDs) oDs->Release();
  for (auto* resource : oSrv) if (resource) resource->Release();
  if (depth) depth->Release();
  if (oSmp) oSmp->Release();
  if (oCb) oCb->Release();
  if (oPs) oPs->Release();
  if (oVs) oVs->Release();
  for (UINT i = 0; i < nPsI; i++)
    if (oPsI[i]) oPsI[i]->Release();
  for (UINT i = 0; i < nVsI; i++)
    if (oVsI[i]) oVsI[i]->Release();
  if (oIl) oIl->Release();
  if (oGs) oGs->Release();
  rtv->Release();
}

static HRESULT __stdcall HookPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
  DiagnosticPresentBegin();
  Frame(sc);
  const HRESULT result = s_present(sc, sync, flags);
  DiagnosticPresentEnd();
  return result;
}
static HRESULT __stdcall VtPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
  DiagnosticPresentBegin();
  Frame(sc);
  const HRESULT result = s_vtOrig(sc, sync, flags);
  DiagnosticPresentEnd();
  return result;
}

// адрес Present — из vtable временного swapchain на скрытом окне
static bool InstallPresentHook() {
  HMODULE d3d = GetModuleHandleW(L"d3d11.dll");
  if (!d3d) d3d = LoadLibraryW(L"d3d11.dll");
  auto create = reinterpret_cast<decltype(&D3D11CreateDeviceAndSwapChain)>(GetProcAddress(d3d, "D3D11CreateDeviceAndSwapChain"));
  if (!create) return Log("ImGui: нет D3D11CreateDeviceAndSwapChain"), false;
  WNDCLASSW wc{};
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"AlienModDummyD3D";
  RegisterClassW(&wc);
  HWND w = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 16, 16, nullptr, nullptr, wc.hInstance, nullptr);
  DXGI_SWAP_CHAIN_DESC sd{};
  sd.BufferCount = 1;
  sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sd.OutputWindow = w;
  sd.SampleDesc.Count = 1;
  sd.Windowed = TRUE;
  IDXGISwapChain* sc = nullptr;
  ID3D11Device* dev = nullptr;
  ID3D11DeviceContext* ctx = nullptr;
  HRESULT hr = create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
  if (FAILED(hr)) hr = create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
  void* present = nullptr;
  void* drawIndexed = nullptr;
  if (SUCCEEDED(hr) && sc) present = (*reinterpret_cast<void***>(sc))[8];
  if (SUCCEEDED(hr) && ctx) drawIndexed = (*reinterpret_cast<void***>(ctx))[12];
  if (sc) sc->Release();
  if (ctx) ctx->Release();
  if (dev) dev->Release();
  DestroyWindow(w);
  UnregisterClassW(wc.lpszClassName, wc.hInstance);
  if (!present) return Log("ImGui: временный swapchain не создался (hr %08lX)", static_cast<unsigned long>(hr)), false;
  s_presentTarget = present;
  MH_STATUS s = MH_CreateHook(present, reinterpret_cast<void*>(&HookPresent), reinterpret_cast<void**>(&s_present));
  if (s != MH_OK) return Log("ImGui: MH_CreateHook(Present): %s", MH_StatusToString(s)), false;
  if (drawIndexed) {
    s = MH_CreateHook(drawIndexed, reinterpret_cast<void*>(&DrawHuntIndexed), reinterpret_cast<void**>(&s_huntDrawIndexed));
    if (s != MH_OK) Log("mp hunt: DrawIndexed fade hook unavailable (%s)", MH_StatusToString(s));
  }
  return true;  // включится вместе со всеми хуками мода (Interceptor::Commit)
}

static void ExtraInstall() {
  Interceptor::Attach(VA(va::QueueLevel), OnQueueLevel, nullptr);
  Interceptor::Attach(VA(va::RequestNextLevel), OnRequestNextLevel, nullptr);
  InstallPresentHook();
}

// 0 — ошибка/отцепление ещё идёт, 1 — отцепили, 2 — уже был отцеплен.
extern "C" __declspec(dllexport) DWORD WINAPI AlienModUnload(LPVOID) {
  if (AlienMod::Unload()) return 1;
  return AlienMod::Unloaded() ? 2 : 0;
}
#ifdef _MSC_VER
#pragma comment(linker, "/EXPORT:AlienModUnload=_AlienModUnload@4")
#endif

extern "C" BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(self);
    // старая сборка (AlienMod.dll) уже в игре — не лезем: две копии мода = вылет. Перезапусти игру.
    if (GetModuleHandleW(L"AlienMod.dll") && GetModuleHandleW(L"AlienMod.dll") != self) return FALSE;
    if (!AlienMod::Start(self, ExtraInstall)) return FALSE;
  }
  return TRUE;
}
