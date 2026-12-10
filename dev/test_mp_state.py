"""Exercise the puppet pose decoder offline without the game or Steam transport."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / 'puppet.cpp').read_text(encoding='utf-8')
wire = source[source.index('enum : uint8_t {', source.index('// ---------------- провод')):source.index('// дальше: маска')]
look = source[source.index('Q PitchRotation'):source.index('// ---------------- скелет персонажа')]
pose_frame = source[source.index('struct Frame {'):source.index('enum BodyKind')]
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
#include "mp_mission_checkpoint.h"
#include "pose_math.h"
using namespace PoseMath;
constexpr int kMaxB = 256, AV_SPECTATOR = 4, AV_COUNT = 5, kFr = 6, kNamed = 68;
constexpr int kHeadBone = 8, kHeadChildBone = 9, kFirstLegBone = 10, kLastLegBone = 17;
constexpr uint64_t kGhostId = 1;
constexpr float kGhostAhead = 1;
float WrapPi(float angle) { return std::remainder(angle, 6.28318530718f); }
Q DecQ(uint8_t, const int16_t*) { return {0, 0, 0, 1}; }
struct Excl {};
uint64_t NowMs() { return 500; }
using ms_t = uint64_t;
''' + pose_frame + r'''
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
void CheckMissionCheckpointTransfer() {
  using namespace MpCheckpoint;
  std::vector<uint8_t> save(kSize, 0x5a);
  std::memcpy(save.data(), "IAAC\x12\0\0\0", 8);
  constexpr char level[] = "Production\\BSP_LV426_Pt01";
  std::memcpy(save.data() + 32, level, sizeof level);
  assert(Valid(save.data(), save.size(), 9));
  assert(!Valid(save.data(), save.size(), 8) && !Valid(save.data(), save.size(), 0));
  assert(!Valid(save.data(), save.size() - 1, 9));
  save[4] = 0;
  assert(!Valid(save.data(), save.size(), 9));
  save[4] = 0x12;
  Download receiver;
  assert(!receiver.Append(4, save.data(), kChunk) && receiver.bytes.empty());
  assert(!receiver.Append(0, save.data(), kChunk - 1) && receiver.bytes.empty());
  assert(!receiver.Append(0, save.data(), kChunk) && receiver.bytes.size() == kChunk);
  assert(!receiver.Append(2, save.data() + 2 * kChunk, kChunk) && receiver.bytes.size() == kChunk);
  for (uint8_t i = 0; i < kParts; ++i)
    assert(receiver.Append(i, save.data() + size_t(i) * kChunk, kChunk) == (i + 1 == kParts));
  assert(receiver.bytes == save);
  puts("PASS: mission 9 save format, bounds, ordered chunks and retry");
}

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

void CheckHumanPitch() {
  const Q yaw{0, std::sin(0.35f), 0, std::cos(0.35f)};
  for (const float dir : {-1.f, 1.f}) {
    Q world = QMul(yaw, PitchRotation(dir * 0.25f));
    Q bones[kNamed]{};
    for (auto& bone : bones) bone = QMul(yaw, PitchRotation(dir * 0.35f));
    uint8_t has[kNamed];
    std::fill_n(has, kNamed, uint8_t{1});
    const Q nativeHead = PitchRotation(1.40f);
    ApplyHumanPitch(dir * 0.6f, 0.7f, world, bones, has);
    assert(world.x == 0.f && world.z == 0.f && std::fabs(world.y - yaw.y) < 0.001f);
    for (int i = 0; i < kNamed; ++i)
      assert(bool(has[i]) == (i >= kHeadBone && i <= kLastLegBone));
    for (const int index : {kHeadBone, kHeadChildBone}) {
      assert(std::fabs(ForwardPitch(bones[index]) - dir * 0.6f) < 0.001f);
      const auto target = ApplyHeadDelta(bones[index], nativeHead);
      assert(std::fabs(ForwardPitch(QMul(target, QConj(nativeHead))) - dir * 0.6f) < 0.001f);
    }
    assert(std::fabs(ForwardPitch(bones[12]) - dir * 0.35f) < 0.001f);
  }
  puts("PASS: head follows pitch in both directions without pitching arms or legs");
}

int main() {
  CheckMissionCheckpointTransfer();
  CheckWorldLifecycle();
  CheckHumanPitch();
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
  state.ts = 50;
  state.flags = F_POSE;
  state.nb = 1;
  bytes.resize(sizeof state + 8);
  bytes[sizeof state] = 1;
  assert(check(10, 2));
  assert(s_slot[0].fr[s_slot[0].head].has[0]);
  state.ts = 25;
  assert(check(10, 2));
  assert(s_slot[0].fr[s_slot[0].head].ts == 50);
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
    cpp.write_text(stubs + wire + look + decoder + tests, encoding='utf-8')
    subprocess.run([str(compiler), '-std=c++17', '-O2', '-static', '-I', str(root), str(cpp), '-o', str(exe)], env=env, check=True)
    subprocess.run([str(exe)], check=True)
