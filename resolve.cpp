// resolve.cpp — паттерн-сканирование .text игры и резолв va:: адресов (см. resolve.h).
// Чистое ядро (буферы, без Windows) между маркерами RESOLVE-CORE — его компилирует dev/test_resolve.py.
#include "resolve.h"
#include "game.h"
#include <cstring>

// RESOLVE-CORE-BEGIN
inline uint32_t ResolveRd32(const uint8_t* p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
inline int32_t ResolveRd32s(const uint8_t* p) { return int32_t(ResolveRd32(p)); }

// masked-поиск с prefilter по первому фикс-байту; возвращает число совпадений (до limit)
inline int ResolveMaskedCount(const uint8_t* text, size_t n, const uint8_t* pat, const uint8_t* mask,
                              size_t len, size_t* hits, int limit) {
  size_t ff = len;
  for (size_t i = 0; i < len; ++i) if (mask[i]) { ff = i; break; }
  if (ff == len || n < len) return 0;
  int count = 0;
  size_t i = 0;
  while (i + len <= n) {
    const uint8_t* h = static_cast<const uint8_t*>(memchr(text + i, pat[ff], n - i - (len - ff) + 1));
    if (!h) break;
    const size_t pos = size_t(h - text) - ff;
    bool ok = true;
    for (size_t j = 0; j < len; ++j)
      if (mask[j] && text[pos + j] != pat[j]) { ok = false; break; }
    if (ok) {
      if (count < limit) hits[count] = pos;
      ++count;
      if (count >= limit) return count;
    }
    i = size_t(h - text) + 1;
  }
  return count;
}

// T2: дополнительно wildcard rel32/указателей; operandOff >= 0 — операнд data/vtable строки
inline void ResolveRelaxMask(const uint8_t* pat, const uint8_t* mask, uint8_t* out, size_t len, int operandOff) {
  memcpy(out, mask, len);
  size_t i = 0;
  while (i < len) {
    if ((pat[i] == 0xE8 || pat[i] == 0xE9) && i + 5 <= len) { memset(out + i + 1, 0, 4); i += 5; continue; }
    if (pat[i] == 0x0F && i + 6 <= len && pat[i + 1] >= 0x80 && pat[i + 1] <= 0x8F) {
      memset(out + i + 2, 0, 4); i += 6; continue;
    }
    if (i + 4 <= len && out[i]) {
      const uint32_t v = ResolveRd32(pat + i);
      if (v >= 0x400000 && v < 0x2381000) { memset(out + i, 0, 4); i += 4; continue; }
    }
    ++i;
  }
  if (operandOff >= 0 && size_t(operandOff) + 4 <= len) memset(out + operandOff, 0, 4);
}

// T3: скоринг окон (+1 фикс-совпадение, −3 промах); лучшие два окна и их промахи
inline int ResolveFuzzy(const uint8_t* text, size_t n, const uint8_t* pat, const uint8_t* mask, size_t len,
                        int budget, size_t* bestPos, int* bestScore, int* bestMM, int* secondScore, int* secondMM) {
  size_t ff = len;
  for (size_t i = 0; i < len; ++i) if (mask[i]) { ff = i; break; }
  *bestPos = SIZE_MAX; *bestScore = -1000000; *bestMM = 1000000;
  *secondScore = -1000000; *secondMM = 1000000;
  if (ff == len || n < len) return 0;
  int within = 0;
  size_t i = 0;
  while (i + len <= n) {
    const uint8_t* h = static_cast<const uint8_t*>(memchr(text + i, pat[ff], n - i - (len - ff) + 1));
    if (!h) break;
    const size_t pos = size_t(h - text) - ff;
    int score = 0, mm = 0;
    for (size_t j = 0; j < len; ++j)
      if (mask[j]) { if (text[pos + j] == pat[j]) ++score; else { ++mm; score -= 3; } }
    if (score > *bestScore) {
      *secondScore = *bestScore; *secondMM = *bestMM;
      *bestScore = score; *bestMM = mm; *bestPos = pos;
    } else if (score > *secondScore) {
      *secondScore = score; *secondMM = mm;
    }
    if (mm <= budget) ++within;
    i = size_t(h - text) + 1;
  }
  return within;
}

inline bool ResolvePrologue(const uint8_t* p) {
  if (p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC) return true;
  if ((p[0] == 0x83 || p[0] == 0x81) && p[1] == 0xEC) return true;
  if (p[0] == 0x56 && p[1] == 0x8B && p[2] == 0xF1) return true;
  if (p[0] == 0x8B && p[1] == 0xFF) return true;
  if (p[0] == 0xE9) return true;
  if (p[0] == 0x53 || p[0] == 0x56 || p[0] == 0x57) return true;
  if (p[0] == 0x6A && p[1] == 0xFF) return true;
  if (p[0] == 0xB8 || p[0] == 0xB9) return true;
  return false;
}
// RESOLVE-CORE-END

namespace {
ResolveStats s_stats;
bool s_steam = false;
bool s_fuzzy = false;

void AppendSkipped(const char* name) {
  const size_t used = strlen(s_stats.skipped);
  if (used + strlen(name) + 2 >= sizeof s_stats.skipped) return;
  if (used) strcat(s_stats.skipped, ", ");
  strcat(s_stats.skipped, name);
}
}  // namespace

const ResolveStats& ResolveReport() { return s_stats; }
bool ResolveSteam() { return s_steam; }

bool ResolveNeed(const char* feature, std::initializer_list<std::pair<const char*,addr>> needs) {
  bool ok = true;
  for (const auto& n : needs)
    if (!n.second) {
      ok = false;
      AppendSkipped(n.first);
      Log("resolve: %s missing %s", feature, n.first);
    }
  if (!ok) Log("feature skipped: %s", feature);
  return ok;
}

void ResolveAll(bool allowFuzzy) {
  static const SigRow kSigs[] = {
#define SIG(id, slot, kind, lead, operandOff, adjust, steamVA, bytes, mask) \
    {id, slot, reinterpret_cast<const uint8_t*>(bytes), reinterpret_cast<const uint8_t*>(mask), \
     uint16_t(sizeof(bytes) - 1), uint8_t(kind), uint8_t(lead), uint8_t(operandOff), int16_t(adjust), addr(steamVA)},
#include "data/signatures.inc"
#undef SIG
  };
  s_stats = ResolveStats{};
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_base);
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(g_base + dos->e_lfanew);
  const bool steam = nt->FileHeader.TimeDateStamp == kGameStamp &&
                     nt->OptionalHeader.SizeOfImage == kGameImageSize;
  s_steam = steam;
  s_fuzzy = allowFuzzy;
  const auto* sec = IMAGE_FIRST_SECTION(nt);
  const uint8_t* text = nullptr;
  const uint8_t* rdata = nullptr;
  size_t textN = 0;
  addr textVA = 0, rdataVA = 0, rdataN = 0;
  for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
    if (sec[i].Characteristics & IMAGE_SCN_CNT_CODE) {
      text = reinterpret_cast<const uint8_t*>(g_base + sec[i].VirtualAddress);
      textN = sec[i].Misc.VirtualSize;
      textVA = g_base + sec[i].VirtualAddress;
    }
    if (!strcmp(reinterpret_cast<const char*>(sec[i].Name), ".rdata")) {
      rdata = reinterpret_cast<const uint8_t*>(g_base + sec[i].VirtualAddress);
      rdataVA = g_base + sec[i].VirtualAddress;
      rdataN = sec[i].Misc.VirtualSize;
    }
  }
  if (!text) {
    Log("resolve: no .text section — addresses unchanged");
    return;
  }
  Log("resolve: %s build, %d signature variants, .text %u bytes", steam ? "Steam" : "other",
      int(sizeof kSigs / sizeof kSigs[0]), unsigned(textN));
  const size_t N = sizeof kSigs / sizeof kSigs[0];
  for (size_t i = 0; i < N;) {
    size_t j = i;
    while (j < N && kSigs[j].slot == kSigs[i].slot) ++j;
    const SigRow& first = kSigs[i];
    if (!steam) *first.slot = 0;
    addr got = 0;
    int tier = 0;
    for (size_t k = i; k < j && !got; ++k) {
      const SigRow& r = kSigs[k];
      const uint8_t* buf = text;
      const size_t bufN = textN;
      if (!buf) continue;
      size_t hits[16];
      const int n1 = ResolveMaskedCount(buf, bufN, r.bytes, r.mask, r.len, hits, 2);
      const auto extract = [&](size_t pos) -> addr {
        if (r.kind == kCode || r.kind == kAnchor) return textVA + pos + r.lead;
        if (r.kind == kRel32) {
          const addr call = textVA + pos + r.lead;
          return call + 5 + ResolveRd32s(text + pos + r.lead + r.operandOff);
        }
        return ResolveRd32(text + pos + r.operandOff) + r.adjust;
      };
      const auto sanity = [&](addr va, bool full) -> bool {
        if (!va || !InGame(va)) return false;
        if (r.kind == kDataImm) return true;
        if (r.kind == kVtable) {
          if (!rdataN || va < rdataVA || va + 16 > rdataVA + rdataN) return false;
          for (int q = 0; q < 4; ++q) {
            addr p = 0;
            if (!SafeRead(va + q * 4, p) || !InGame(p)) return false;
          }
          return true;
        }
        uint8_t pro[8] = {};
        if (!Safe([&] { memcpy(pro, reinterpret_cast<const void*>(va), 8); })) return false;
        if (r.kind == kAnchor) return pro[0] == r.bytes[0];
        return full ? ResolvePrologue(pro) : true;  // пролог проверяем только нечёткий тир
      };
      if (n1 == 1) {
        const addr v = extract(hits[0]);
        if (sanity(v, false)) { got = v; tier = 1; }
      }
      int n2 = 0;
      if (!tier) {
        uint8_t relaxed[160];
        ResolveRelaxMask(r.bytes, r.mask, relaxed, r.len,
                         (r.kind == kDataImm || r.kind == kVtable) ? int(r.operandOff) : -1);
        n2 = ResolveMaskedCount(buf, bufN, r.bytes, relaxed, r.len, hits, 16);
        if (n2 == 1) {
          const addr v = extract(hits[0]);
          if (sanity(v, false)) { got = v; tier = 2; }
        } else if (n2 > 1 && (r.kind == kDataImm || r.kind == kVtable)) {
          addr cand = 0;
          int good = 0;
          for (int q = 0; q < n2; ++q) {
            const addr v = extract(hits[q]);
            if (sanity(v, false)) { cand = v; ++good; }
          }
          if (good == 1) { got = cand; tier = 2; }
        }
      }
      if (!tier && n1 == 0 && n2 == 0 && s_fuzzy) {
        int budget = r.len / 16;
        if (budget < 2) budget = 2;
        size_t bp;
        int bs, bm, ss, sm;
        const int within = ResolveFuzzy(buf, bufN, r.bytes, r.mask, r.len, budget, &bp, &bs, &bm, &ss, &sm);
        if (within >= 1 && bp != SIZE_MAX && bm <= budget && (sm > budget || bs - ss >= 6)) {
          const addr v = extract(bp);
          if (sanity(v, true)) { got = v; tier = 3; }
        }
      }
    }
    ++s_stats.total;
    if (got) {
      if (steam && got != first.steamVA) {
        Log("resolve: %s scan %08X != steam %08X — using steam", first.id, unsigned(got), unsigned(first.steamVA));
        got = first.steamVA;
      }
      *first.slot = got;
      ++(tier == 1 ? s_stats.t1 : tier == 2 ? s_stats.t2 : s_stats.t3);
      Log("resolve: %s tier=%d va=%08X", first.id, tier, unsigned(got));
    } else {
      if (steam) {
        *first.slot = first.steamVA;
        Log("resolve: %s FAILED — steam fallback %08X", first.id, unsigned(first.steamVA));
      } else {
        *first.slot = 0;
        Log("resolve: %s FAILED", first.id);
      }
      ++s_stats.failed;
    }
    i = j;
  }
  Log("resolve: done t1=%d t2=%d t3=%d failed=%d", s_stats.t1, s_stats.t2, s_stats.t3, s_stats.failed);
}