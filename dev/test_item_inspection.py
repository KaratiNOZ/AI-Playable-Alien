"""Throw-origin distance bands and camera-relative direction sectors."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'items.cpp').read_text(encoding='utf-8')
start = source.index('void ItemEstimate(')
kind_start = source.index('static int NativeItemKind(')
kind_end = source.index('\n}\n', kind_start) + 3
fn = source[start:kind_end]
stub = r'''
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdint>
struct V3 { float x, y, z; };
constexpr float kPi = 3.14159265358979f;
inline float WrapPi(float a) { return std::remainder(a, 2 * kPi); }
'''
tests = r'''
static void check(V3 item, V3 origin, float yaw, int band, int sector) {
  int b = -99;
  float bearing = 0.f;
  ItemEstimate(item, origin, b, bearing);
  const int s = ItemDirectionSector(bearing, yaw);
  if (b != band || s != sector) {
    printf("FAIL item(%.1f,%.1f) origin(%.1f,%.1f) yaw %.2f -> band %d sector %d (want %d/%d)\n",
           item.x, item.z, origin.x, origin.z, yaw, b, s, band, sector);
    assert(false);
  }
}
int main() {
  assert(NativeItemKind(4) == 1);
  assert(NativeItemKind(12) == 1);
  assert(NativeItemKind(15) == 2);
  assert(NativeItemKind(5) == 0 && NativeItemKind(8) == 0);
  V3 o{0,0,0};
  // distance bands: 5 m steps
  check(o, {3,0,0}, 0, 0, 1);      // 3 m -> band 0, +x = right
  check(o, {7,0,0}, 0, 5, 1);      // 7 m -> band 5
  check(o, {12,0,0}, 0, 10, 1);    // 12 m -> band 10
  check(o, {4.99f,0,0}, 0, 0, 1);
  check(o, {5.0f,0,0}, 0, 5, 1);
  check(o, {14.99f,0,0}, 0, 10, 1);
  check(o, {15.0f,0,0}, 0, 15, 1);
  // Bearing sectors relative to camera yaw (forward = +z at yaw 0).
  check(o, {0,0,10}, 0, 10, 0);    // ahead (+z)
  check(o, {10,0,0}, 0, 10, 1);    // right (+x)
  check(o, {0,0,-10}, 0, 10, 2);   // behind (-z)
  check(o, {-10,0,0}, 0, 10, 3);   // left (-x)
  check(o, {5,0,10}, 0, 10, 0);    // mostly ahead
  check(o, {-10,0,5}, 0, 10, 3);   // mostly left
  // Turning the camera by 180 degrees reverses the displayed direction.
  check(o, {0,0,10}, kPi, 10, 2);
  check(o, {10,0,0}, kPi, 10, 3);
  // At yaw pi/2 the camera faces +x.
  check(o, {10,0,0}, kPi*0.5f, 10, 0);
  check(o, {0,0,10}, kPi*0.5f, 10, 3);  // +z is left when facing +x
  // wrap across +/-pi: alien facing -z (yaw near +/-pi), origin -z is ahead in both
  check(o, {0,0,-10}, 3.1f, 10, 0);
  check(o, {0,0,-10}, -3.1f, 10, 0);
  puts("PASS: native flare and noisemaker types, distance bands and bearing wrap");
  return 0;
}
'''
compiler = Path(os.environ.get('CXX', r'C:\msys64\mingw32\bin\g++.exe'))
env = dict(os.environ, PATH=str(compiler.parent) + os.pathsep + os.environ.get('PATH', ''))
with tempfile.TemporaryDirectory(prefix='alien-item-test-') as temp:
    cpp, exe = Path(temp) / 'test.cpp', Path(temp) / 'test.exe'
    cpp.write_text(stub + fn + tests, encoding='utf-8')
    subprocess.run([str(compiler), '-std=c++17', '-O2', '-static', str(cpp), '-o', str(exe)], env=env, check=True)
    subprocess.run([str(exe)], check=True)
