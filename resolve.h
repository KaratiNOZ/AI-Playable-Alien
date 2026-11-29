// resolve.h — runtime-резолв адресов игры по байтовым сигнатурам (data/signatures.inc).
// Тиры: T1 точный уникальный, T2 ослабленный (wildcard операндов), T3 нечёткий (бюджет+отрыв+sanity).
// Неоднозначность = отказ (0) → фича отключается гейтом ResolveNeed. Steam: фолбэк на константы game.h.
#pragma once
#include "common.h"
#include <initializer_list>
#include <utility>

enum SigKind { kCode, kAnchor, kDataImm, kVtable, kRel32 };
struct SigRow {
  const char* id;
  addr* slot;
  const uint8_t* bytes;
  const uint8_t* mask;
  uint16_t len;
  uint8_t kind, lead, operandOff;
  int16_t adjust;
  addr steamVA;
};
struct ResolveStats {
  int total = 0, t1 = 0, t2 = 0, t3 = 0, failed = 0;
  char skipped[512] = {};
};
void ResolveAll(bool allowFuzzy);  // InitThread: после g_base/g_modEnd, до Install*
bool ResolveSteam();               // текущая сборка — Steam из каталога
const ResolveStats& ResolveReport();
bool ResolveNeed(const char* feature, std::initializer_list<std::pair<const char*,addr>> needs);