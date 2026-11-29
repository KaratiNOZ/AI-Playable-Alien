"""Compile the real resolver core (resolve.cpp RESOLVE-CORE) against synthetic buffers."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / 'resolve.cpp').read_text(encoding='utf-8')
core = src[src.index('// RESOLVE-CORE-BEGIN'):src.index('// RESOLVE-CORE-END')]
stub = r'''
#include <cstdint>
#include <cstring>
#include <cassert>
#include <cstdio>
'''
tests = r'''
static const uint8_t pat[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0, 0xE8, 0x11, 0x22, 0x33, 0x44, 0x56};
static const uint8_t mask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF};
int main() {
  assert(ResolveRd32((const uint8_t*)"\x78\x56\x34\x12") == 0x12345678);
  assert(ResolveRd32s((const uint8_t*)"\xFF\xFF\xFF\xFF") == -1);
  uint8_t text[64];
  memset(text, 0xCC, sizeof text);
  memcpy(text + 10, pat, sizeof pat);
  size_t hits[4];
  assert(ResolveMaskedCount(text, sizeof text, pat, mask, sizeof pat, hits, 2) == 1 && hits[0] == 10);
  // второй кандидат -> неоднозначность
  memcpy(text + 40, pat, sizeof pat);
  assert(ResolveMaskedCount(text, sizeof text, pat, mask, sizeof pat, hits, 2) == 2);
  // T2: relax маскирует rel32 вызова
  uint8_t relaxed[16];
  ResolveRelaxMask(pat, mask, relaxed, sizeof pat, -1);
  assert(relaxed[7] == 0 && relaxed[10] == 0 && relaxed[0] == 0xFF);
  // data-operand wildcard
  const uint8_t dpat[] = {0xB9, 0x48, 0x7A, 0x70, 0x01, 0x89, 0x01};
  const uint8_t dmask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  ResolveRelaxMask(dpat, dmask, relaxed, 7, 1);
  assert(relaxed[1] == 0 && relaxed[4] == 0 && relaxed[0] == 0xFF && relaxed[5] == 0xFF);
  // T3: одна мутация в бюджете, лучший — мутировавший оригинал
  memset(text, 0xCC, sizeof text);
  memcpy(text + 10, pat, sizeof pat);
  text[15] ^= 0x01;  // один промах в фикс-байте
  size_t bp; int bs, bm, ss, sm;
  int within = ResolveFuzzy(text, sizeof text, pat, mask, sizeof pat, 2, &bp, &bs, &bm, &ss, &sm);
  assert(within == 1 && bp == 10 && bm == 1);
  // два одинаковых кандидата -> отрыв 0 (правило слоя отвергнет)
  memcpy(text + 40, pat, sizeof pat);
  text[45] ^= 0x01;
  within = ResolveFuzzy(text, sizeof text, pat, mask, sizeof pat, 2, &bp, &bs, &bm, &ss, &sm);
  assert(within == 2 && bs - ss == 0);
  // прологи
  assert(ResolvePrologue((const uint8_t*)"\x55\x8B\xEC"));
  assert(ResolvePrologue((const uint8_t*)"\x83\xEC\x20"));
  assert(ResolvePrologue((const uint8_t*)"\xE9\x00\x00\x00\x00"));
  assert(!ResolvePrologue((const uint8_t*)"\x00\x00\x00"));
  puts("PASS: resolver core masked/relaxed/fuzzy matching, extraction helpers, prologue sanity");
}
'''
compiler = Path(os.environ.get('CXX', r'C:\msys64\mingw32\bin\g++.exe'))
env = dict(os.environ, PATH=str(compiler.parent) + os.pathsep + os.environ.get('PATH', ''))
with tempfile.TemporaryDirectory(prefix='alien-resolve-test-') as tmp:
    cpp, exe = Path(tmp) / 'test.cpp', Path(tmp) / 'test.exe'
    cpp.write_text(stub + core + tests, encoding='utf-8')
    subprocess.run([str(compiler), '-std=c++17', '-O2', '-static', str(cpp), '-o', str(exe)], env=env, check=True)
    subprocess.run([str(exe)], check=True)