"""Exercise actual ambush callbacks with fake game memory/native boundaries.

This checks ownership, arming, cancellation and unload handoff. It cannot prove
that the live game's animations/audio run; that needs the in-game M test.
"""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'vent.cpp').read_text(encoding='utf-8')


def function(name):
    start = source.index(name + '(')
    start = source.rfind('\n', 0, start) + 1
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + '\n'


prefix = r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <vector>
#define __fastcall
#define __thiscall
using addr=uint32_t;
using ms_t=long long;
struct V3 {float x,y,z;};
std::map<addr,uint32_t> mem;
std::map<addr,float> floats;
addr npc=0x1000;
ms_t now=100;
enum {G_AMBUSH};
std::vector<addr> multi[1];
namespace va {
constexpr addr VT_GATE=1,VT_BACKSTAGE_SWEEP=2,KilltrapClear=3,KilltrapAdvance=4;
constexpr addr KilltrapMaxDistance=5,KilltrapTriggerDistance=6;
}
template<class T> T rd(addr a){return T(mem[a]);}
template<class T> void wr(addr a,T v){mem[a]=uint32_t(v);}
addr rp(addr a){return mem[a];}
addr VA(addr a){return a;}
float rf(addr a){return floats[a];}
V3 rv3(addr a){return {rf(a),rf(a+4),rf(a+8)};}
template<class F> bool Safe(F f){f();return true;}
bool Alive(addr a,addr vt){return a && mem[a]==vt;}
void SetGate(addr a,bool on){mem[a+0x14]=on;}
void Log(const char*,...){}
ms_t NowMs(){return now;}
int clears=0,advances=0;
void nativeClear(addr t){++clears;mem[t+0x2c]=mem[t+0x30]=mem[t+0x28]=mem[t+0x50]=0;}
void nativeAdvance(addr,addr,float){++advances;}
template<class F> F Fn(addr a){return a==va::KilltrapClear?reinterpret_cast<F>(&nativeClear):reinterpret_cast<F>(&nativeAdvance);}
struct Invocation {
addr ecx=0,arg[6]{},result=0;
bool skip=false;
int skipPop=0;
addr retval()const{return result;}
void replaceRet(addr v){result=v;}
};
'''
state = source[source.index('static addr s_ambushActor'):source.index('// менеджер вентиляций:')]
callbacks = '\n'.join(function(name) for name in (
    'OwnedTrap', 'OnKilltrapUpdateEnter', 'OnKilltrapChooseEnter',
    'OnKilltrapUpdateLeave', 'OnSweepTickEnter', 'OnSweepShutdownLeave', 'OnAmbushGateLeave'))
tests = r'''
void reset(){
  mem.clear();floats.clear();multi[0]={0x4000};npc=0x1000;now=100;
  s_ambushActor=0;s_ambushManager=s_ambushOwner=0;s_ambushSweepActor=s_ambushSweepNode=0;
  s_ambushUnloading=false;clears=advances=0;
  mem[0x4000]=va::VT_GATE;mem[0x400c]=0x4100;mem[0x4104]=0x4200;
  mem[0x4200]=va::VT_BACKSTAGE_SWEEP;mem[0x420c]=1;
  mem[npc+0x34f0]=0x2000;mem[0x2010]=2;mem[0x201c]=0x3000;
  mem[0x3000]=npc;mem[0x302c]=11;mem[0x3030]=22;mem[0x3050]=1;
  floats[va::KilltrapMaxDistance]=15;floats[va::KilltrapTriggerDistance]=.5f;
  SetAmbush(true);s_ambushManager=0x3000;s_ambushOwner=npc;
  s_ambushHandle[0]=11;s_ambushHandle[1]=22;
  Invocation tick;tick.ecx=0x4200;tick.arg[0]=npc;OnSweepTickEnter(tick);
}
int main(){
  // Cancellation must clear our FX exactly once, then await native action shutdown.
  reset();assert(VentAmbushReady()&&mem[0x4014]);
  VentPrepareUnload();assert(!VentAmbushActive()&&!mem[0x4014]&&VentAmbushPending());
  Invocation update;update.ecx=0x3000;OnKilltrapUpdateEnter(update);
  assert(clears==1&&!mem[0x3050]&&!mem[0x2010]&&VentAmbushPending());
  OnKilltrapUpdateEnter(update);assert(clears==1);
  Invocation stop;stop.ecx=0x4200;stop.arg[0]=npc;OnSweepShutdownLeave(stop);
  assert(!VentAmbushPending());
  // Another actor's shutdown/gate/chooser cannot consume our request.
  reset();stop.arg[0]=0x9000;OnSweepShutdownLeave(stop);assert(VentAmbushPending());
  Invocation gate;gate.ecx=0x4000;gate.arg[0]=0x9000;gate.result=1;
  OnAmbushGateLeave(gate);assert(!gate.result);
  gate.arg[0]=npc;gate.result=1;OnAmbushGateLeave(gate);assert(gate.result);
  Invocation choose;choose.ecx=0x9000;OnKilltrapChooseEnter(choose);assert(!choose.skip);
  // A replaced point or a triggered native kill must not be cleared as ours.
  reset();mem[0x302c]=99;OnKilltrapUpdateEnter(update);assert(!clears&&mem[0x302c]==99);
  reset();mem[0x2010]=3;OnKilltrapUpdateEnter(update);assert(!clears&&mem[0x302c]==11);
  // Arrival arms a manual trap even with Amanda far away; heartbeat requires actual FX.
  reset();choose.ecx=0x3000;choose.arg[0]=0x5000;mem[0x3028]=3;floats[0x5070]=100;
  OnKilltrapChooseEnter(choose);assert(choose.skip&&choose.skipPop==4&&mem[0x3028]==4);
  mem[0x3050]=0;OnKilltrapUpdateLeave(update);assert(s_ambushDeadline);
  mem[0x3050]=1;OnKilltrapUpdateLeave(update);assert(!s_ambushDeadline&&s_ambushEffectsAt==now);
  mem[0x3028]=6;OnKilltrapChooseEnter(choose);assert(mem[0x3028]==4&&!advances);
  floats[0x5070]=0;OnKilltrapChooseEnter(choose);assert(advances==1);
  // Old BML must never be offered/activated through a handed-over gate.
  reset();mem[0x4200]=999;assert(!VentAmbushReady());
  puts("PASS: ambush ownership, native arming, cancellation, unload and old-BML rejection");
}
'''
with tempfile.TemporaryDirectory(prefix='alien-ambush-') as tmp:
    cpp = Path(tmp) / 'test.cpp'
    exe = Path(tmp) / 'test.exe'
    cpp.write_text(prefix + state + '\nbool SelectAmbushVent(addr){return false;}\n' + callbacks + tests,
                   encoding='utf-8')
    compiler = Path('C:/msys64/mingw32/bin/g++.exe')
    env = dict(os.environ, PATH=str(compiler.parent) + os.pathsep + os.environ['PATH'])
    subprocess.run([str(compiler), '-std=c++17', '-O0', '-static', str(cpp), '-o', str(exe)], check=True, env=env)
    subprocess.run([str(exe)], check=True, env=env)
