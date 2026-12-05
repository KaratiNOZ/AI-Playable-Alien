"""Exercise the puppet pose decoder offline without the game or Steam transport."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / 'puppet.cpp').read_text(encoding='utf-8')
wire = source[source.index('enum : uint8_t { F_HIDDEN'):source.index('// дальше: маска')]
receive_start = source.index('// ---------------- приём ----------------')
decoder = source[source.index('#ifdef ALIENMOD_DEV_TOOLS', receive_start):source.index('// ---------------- подмена позы')]
stubs = r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>
#include "mp_world.h"
constexpr int kMaxB = 256, AV_COUNT = 4, kFr = 4;
constexpr uint64_t kGhostId = 1;
constexpr float kGhostAhead = 1;
struct Q { float x, y, z, w; };
Q QNorm(Q q) { return q; }
Q DecQ(uint8_t, const int16_t*) { return {0, 0, 0, 1}; }
struct Excl {};
uint64_t NowMs() { return 500; }
struct Frame {
  uint32_t ts, ent, inst, skelHash;
  uint64_t recv;
  uint8_t flags, avatar, has[kMaxB];
  uint16_t nb;
  float pos[3], yaw, wt[3], hips[3], restHips;
  Q wq, q[kMaxB];
  char ident[12];
};
struct Slot {
  int avatar, head, count, off, pk, fps;
  uint64_t lastRecv, offRelaxAt, fpsAt;
  bool offOk;
  Frame fr[kFr];
};
Slot s_slot[1]{};
int SlotOf(uint64_t, bool) { return 0; }
'''
tests = r'''
void CheckWorldLifecycle() {
  const MpWorldLink first{101, 501}, rejoin{101, 502}, reload{102, 503};
  MpWorldLink hostPeer{};
  assert(!MpWorldAccepts(hostPeer, first));
  assert(MpWorldUpdateReady(hostPeer, first.world, first) == MpReadyChange::ready);
  assert(MpWorldAccepts(hostPeer, first));
  assert(MpWorldUpdateReady(hostPeer, first.world, first) == MpReadyChange::ignored);

  assert(MpWorldUpdateReady(hostPeer, first.world, {first.world, 0}) == MpReadyChange::loading);
  assert(!MpWorldAccepts(hostPeer, first));
  assert(MpWorldUpdateReady(hostPeer, rejoin.world, rejoin) == MpReadyChange::ready);
  assert(!MpWorldAccepts(hostPeer, first) && MpWorldAccepts(hostPeer, rejoin));

  assert(!MpWorldCanBind(rejoin, {reload.world, rejoin.clientLoad}));
  assert(MpWorldCanBind(rejoin, reload));
  assert(MpWorldUpdateReady(hostPeer, reload.world, rejoin) == MpReadyChange::ignored);
  assert(MpWorldUpdateReady(hostPeer, reload.world, reload) == MpReadyChange::ready);
  assert(!MpWorldAccepts(hostPeer, rejoin) && MpWorldAccepts(hostPeer, reload));

  uint8_t bytes[sizeof(MpWorldLink) + 1]{};
  memcpy(bytes, &reload, sizeof reload);
  const uint8_t* packet = bytes;
  uint32_t length = sizeof(MpWorldLink) - 1;
  MpWorldLink decoded{};
  assert(!MpWorldReadLink(packet, length, decoded) && packet == bytes);
  length = sizeof bytes;
  assert(MpWorldReadLink(packet, length, decoded) && length == 1 && MpWorldAccepts(hostPeer, decoded));
  static_assert(MpPoseFitsDatagram(sizeof(WState), 155));
  static_assert(!MpPoseFitsDatagram(sizeof(WState), 256));
  puts("PASS: readiness, leave/rejoin, same-map reload, packet envelope and pose budget");
}

int main() {
  CheckWorldLifecycle();
  WState state{};
  state.who = 10;
  state.level = 13;
  state.avatar = 2;
  state.pos[1] = 1.5f;
  std::vector<uint8_t> bytes(sizeof state);
  auto check = [&](uint64_t owner, int avatar) {
    memcpy(bytes.data(), &state, sizeof state);
    return OnState(bytes.data(), bytes.size(), 19, 13, false, owner, avatar);
  };
  assert(check(10, 2));
  assert(s_slot[0].fr[s_slot[0].head].pos[1] == 1.5f);
  assert(!check(11, 2) && !check(10, 1));
  state.yaw = std::numeric_limits<float>::quiet_NaN();
  assert(!check(10, 2));
  state.yaw = 0;
  state.flags = F_POSE;
  state.nb = 1;
  bytes.resize(sizeof state + 8);
  bytes[sizeof state] = 1;
  assert(check(10, 2));
  assert(s_slot[0].fr[s_slot[0].head].has[0]);
  bytes.pop_back();
  assert(!check(10, 2));
  bytes.resize(sizeof state + 9);
  assert(!check(10, 2));
  assert(s_slot[0].count == 2);
  puts("PASS: pose identity, finite transforms and exact frame length");
}
'''

compiler = Path(os.environ.get('CXX', r'C:\msys64\mingw32\bin\g++.exe'))
env = dict(os.environ, PATH=str(compiler.parent) + os.pathsep + os.environ.get('PATH', ''))
with tempfile.TemporaryDirectory(prefix='alien-mp-state-test-') as tmp:
    cpp, exe = Path(tmp) / 'test.cpp', Path(tmp) / 'test.exe'
    cpp.write_text(stubs + wire + decoder + tests, encoding='utf-8')
    subprocess.run([str(compiler), '-std=c++17', '-O2', '-static', '-I', str(root), str(cpp), '-o', str(exe)], env=env, check=True)
    subprocess.run([str(exe)], check=True)
