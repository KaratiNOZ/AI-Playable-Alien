"""Compile the real inspection action transitions against a fake native API."""
from pathlib import Path
import os
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
src=(root/'inspection.cpp').read_text(encoding='utf-8')
ownership=src[src.index('addr LockerRole('):src.index('bool Available()')]
frame=src[src.index('float ItemFacingDelta('):src.index('\n}\nbool ItemInspectionActive')]
cooldown=src[src.index('std::map<uint64_t,ms_t> inspectedUntil'):src.index('\nvoid Release(')]
stub=r'''
#include <atomic>
#include <algorithm>
#include <cmath>
#include <map>
#include <cstdint>
#include <cassert>
#include <cstdio>
#include <vector>
#undef __thiscall
#undef __fastcall
#define __thiscall
#define __fastcall
using DWORD=unsigned;
using addr=uint32_t;using ms_t=long long;
using PrimToIdleFn=void(*)(addr);
namespace va{constexpr addr PrimToIdle=1,VT_GATE=0x012e4870;
constexpr addr StopRoleMove=0x00766c80,ClearJob=0x006cb240,RolePick=0x0076ea20,RoleShutdown=0x006f0970,
 RaJobResolved=0x0076eb8f,RaTaskEligibility=0x0076ed41,RaCooldownCheck=0x0075b51a,
 NativeTurn=0x007099f0,NativeIntro=0x00658740,NativeStage=0x0071d480,
 RaJobCleared=0x00766f5a,RaItemTurn=0x0072339e,RaItemIntro=0x0072813c,RaItemStageA=0x00723626,RaItemStageB=0x00727f56,
 GameTimeD=0x016410a8,TaskRegistry=0x016ee414,TaskSetupA=0x00637420,TaskSetupB=0x00636f30,RegisterTask=0x0076c690,
 QueueJob=0x006cb130,ReleaseRef=0x006f58d0;}
std::map<addr,uint32_t> memory;
constexpr addr kManager = 0x5000, kRole = 0x6000, kGate = 0x7000;
constexpr uint32_t kLockerJob = 0xA0B403D8u, kLockerTask = 0xC17751CFu;
constexpr uint32_t kSystematicSearchRole = 3, kInstance = 0xAB248B18u;
constexpr addr kPerformRoleNodeVt = 0x012b6658;
std::atomic<addr> lockerRole{0}, lockerActor{0};
std::atomic<uint32_t> lockerInstance{0};
std::atomic<bool> lockerFinished{false};
std::atomic<bool> lockerGateSeen{false}, lockerPickSeen{false};
std::atomic<unsigned> lockerSelectionTrace{0};
ms_t lockerStarted = 0;
addr actor=0x1000,npc=0x1000,player=0;
struct GameInput{addr npc=0,loco=0;int camera=0;bool available=false,photo=false,paused=false,forced=false,moving=false,rawAny=false,network=false,itemGate=false,lockerGate=false;} input;
struct V3 {float x=0,y=0,z=0;};
struct NativeItemInspection {addr stage=0,item=0;V3 position{},origin{};bool originKnown=false;int kind=0;uint32_t progress=0;};
NativeItemInspection itemInspection{}, nativeSelected{};
std::atomic<addr> itemActor{0},itemStage{0},itemRecord{0};
std::atomic<bool> itemCompleted{false},itemFacingReady{false},g_itemLog{false};
addr itemPrimary=0;
uint8_t itemPrimarySerial=0;
ms_t flareInspectionDuration=10400,noisemakerInspectionDuration=10400,itemCloseAt=0,g_itemResultUntil=0,nextItemTrace=0;
int g_itemHintKind=0,g_itemResultKind=0,g_itemResultBand=-2;
float g_itemResultBearing=0.f;
constexpr int G_ITEM_INSPECT=0, G_LOCKER_INSPECT=1;
std::vector<addr> multi[2];
bool ReadNativeItemInspection(addr,NativeItemInspection& out){out=nativeSelected;return out.item!=0;}
float facingYaw=0;
float rf(addr){return facingYaw;}
void wf(addr a,float v){assert(a==actor+0x174);facingYaw=v;}
V3 rv3(addr){return {};}
float WrapPi(float v){return std::remainder(v,6.2831853f);}
addr VA(addr a){return a;}
void ItemEstimate(const V3&,const V3&,int& band,float& bearing){band=5;bearing=1.57f;}
void ItemsGameTick(){}
bool network=false;bool MpAlienGameplay(){return network;}
std::atomic<int> g_apiNetwork{0};
std::atomic<addr> g_apiNpc{0},g_apiPlayer{0},g_apiLoco{0},g_apiHugger{0};
bool ApiNetworkEffective(){return MpAlienGameplay();}
void ApiGameTick(){}
addr loco=0x3000,hugger=0;int camMode=2,aiMode=0;
bool moving=false,alienBackstage=false,ductOn=false,ventCrawl=false,autoDuctPath=false,turnFollowBody=false;
struct{bool stay=false;}vent;struct{ms_t until=0;}attack;struct{bool rawAny=false;}lastInput;
bool locked=false;std::atomic<bool> allowActions{true},unloading{false};int clears=0, lockerStops=0;
int candidate=0,restores=0;ms_t phaseAt=0,tickAt=0,now=100;
ms_t inspectionElapsed=0,lowInspectionDuration=13340,highInspectionDuration=9800,furnitureInspectionDuration=4370;
bool armed=true;float g_inspectionProgress=0;
bool cancel=false,g_inspecting=false,available=true,paused=false,forced=false;
int g_inspectionHint=0;
struct{bool on=false;}photo;
constexpr int kHighInspection=1,kDeskInspection=2,kBedInspection=3;
struct InspectionPoint{int kind=kHighInspection;uint32_t furnitureGroup=0;} kInspectionPoints[2];
bool IsUnderFurniture(const InspectionPoint& point){return point.kind==kDeskInspection||point.kind==kBedInspection;}
const char* InspectionName(const InspectionPoint& point){return point.kind==kDeskInspection?"table":"locker";}
struct CpuContext{addr eax=0,ecx=0,esi=0,edi=0,ebx=0,eflags=0;};
struct Invocation{char text[64]{};addr ecx=0,arg[6]{},args[6]{},result=0,ra=0;CpuContext* cpu=nullptr;
 bool skip=false;unsigned skipPop=0;
 addr retval() const{return cpu->eax;}
 void replaceRet(addr v){result=v;if(cpu)cpu->eax=v;}};
addr rp(addr a){auto it=memory.find(a);return it==memory.end()?0:it->second;}
template<class T>T rd(addr a){return T(rp(a));}
bool Alive(addr a, addr vt){return a && rp(a)==vt;}
template<class T>void wr(addr a,T v){memory[a]=v;}
ms_t NowMs(){return now;}bool GameMenuPaused(){return paused;}bool Available(){return available;}
bool ForcedRetreatActive(){return forced;}
bool VentBusy(){return false;}DWORD GetCurrentThreadId(){return 77;}
void JsLock(){assert(!locked);locked=true;}void JsUnlock(){assert(locked);locked=false;}
template<class F>bool Safe(F fn){try{fn();return true;}catch(...){return false;}}
void Log(const char*,...){}
void InspectionGameTick(){assert(!locked);}
void idle(addr a){assert(!locked);++restores;memory[a+0x1a]=1;++memory[a+0x19];}
void clearJob(addr manager,uint32_t job,uint32_t instance) {
 assert(!locked&&manager==kManager&&job==kLockerJob&&instance==kInstance);
 ++clears;
 memory[manager+0x448]=memory[manager+0x44c]=memory[manager+0x458]=memory[manager+0x45c]=0;
}
void stopLocker(addr role,uint32_t immediate) {
 assert(!locked&&role==kRole&&immediate==1&&memory[kManager+0x448]==kLockerJob);
 ++lockerStops;
 memory[kManager+0x424]=memory[kRole+0x30]=0;
}
template<class T>T Fn(addr v) {
 switch(v) {
 case 1: return reinterpret_cast<T>(&idle);
 case 0x6cb240: return reinterpret_cast<T>(&clearJob);
 case 0x766c80: return reinterpret_cast<T>(&stopLocker);
 default: assert(false); return nullptr;
 }
}
'''
tests=r'''
void reset() {
 actor=npc=0x1000; candidate=0; now=phaseAt=tickAt=100;
 armed=true; g_inspectionProgress=0; allowActions=true;
 inspectionElapsed=0; lowInspectionDuration=13340; highInspectionDuration=9800; furnitureInspectionDuration=4370;
 network=false; inspectedUntil.clear();
 cancel=paused=forced=false; unloading=false; photo.on=false; available=g_inspecting=true;
 itemActor=0; itemStage=0; itemRecord=0; itemPrimary=0;
 itemCompleted=false; itemFacingReady=false; facingYaw=0;
 itemInspection=nativeSelected={}; multi[0].clear(); multi[1].clear();
 g_itemResultUntil=nextItemTrace=itemCloseAt=0;
 flareInspectionDuration=10400; noisemakerInspectionDuration=10400;
 restores=clears=lockerStops=0; lockerFinished=false; lockerStarted=0;
 lockerActor=lockerRole=0; lockerInstance=0;
 lockerSelectionTrace=0;
 memory={{0x136c,0x2000},{0x201a,1},{0x2019,0},{0x2008,0}};
 kInspectionPoints[0].kind=kHighInspection;
}
void armLocker() {
 lockerActor=actor; lockerRole=kRole; lockerInstance=kInstance;
 multi[G_LOCKER_INSPECT]={kGate};
 memory.insert({
   {actor+0x34dc,kManager},{kManager+4,0x9000},{kManager+8,0x9004},{0x9000,kRole},
   {kRole+8,0x16000003},{kRole+0xc,kSystematicSearchRole},{kRole+0x10,actor},{kRole+0x14,kManager},
   {kManager+0x448,kLockerJob},{kManager+0x44c,kInstance},
   {kManager+0x458,kLockerTask},{kManager+0x45c,kInstance},
   {kGate,va::VT_GATE},{kGate+0xc,0x9100},{0x9104,0x9200},
   {0x9200,kPerformRoleNodeVt},{0x9208,3},{0x920c,0x08000003}
 });
}
void startLockerAnimation() {
 memory[kRole+0x30]=0x9300; memory[0x9318]=0x9400;
 memory[0x9404]=kLockerJob; memory[0x9408]=kInstance;
 memory[0x201a]=18;
}
int main() {
 Invocation inv;
 reset(); armLocker(); inv.ecx=kGate; inv.arg[0]=npc+1;
 OnLockerGateLeave(inv); assert(!inv.result);
 inv.arg[0]=npc; memory[0x9208]=0;
 OnLockerGateLeave(inv); assert(!inv.result);
 memory[0x9208]=3;
 OnLockerGateLeave(inv); assert(inv.result&&memory[0x920c]==0x16000003);
 memory[kRole+8]=0x08000003; inv.result=0;
 OnLockerGateLeave(inv); assert(inv.result&&memory[0x920c]==0x08000003);
 CpuContext roleCpu; inv.cpu=&roleCpu; roleCpu.esi=kRole+4;
 OnLockerRolePick(inv); assert(!roleCpu.eflags);
 roleCpu.esi=kRole; OnLockerRolePick(inv); assert(roleCpu.eflags&0x40);
 roleCpu.esi=kRole; roleCpu.edi=kRole+0x30;
 inv.ecx=kRole+0x94; inv.ra=va::RaCooldownCheck;
 memory[kRole+0x30]=0x9300; memory[0x9318]=0x9400; memory[0x931c]=kRole;
 memory[0x9404]=kLockerJob; memory[0x9408]=kInstance;
 lockerActor=0;
 OnInspectionCooldownCheck(inv); assert(roleCpu.eax==0);
 lockerActor=actor; memory[0x9408]=kInstance+1;
 OnInspectionCooldownCheck(inv); assert(roleCpu.eax==0);
 memory[0x9408]=kInstance; memory[0x931c]=kRole+4;
 OnInspectionCooldownCheck(inv); assert(roleCpu.eax==0);
 memory[0x931c]=kRole;
 inv.ra=va::RaCooldownCheck+1;
 OnInspectionCooldownCheck(inv); assert(roleCpu.eax==0);
 inv.ra=va::RaCooldownCheck; inv.ecx=kRole+0x90;
 OnInspectionCooldownCheck(inv); assert(roleCpu.eax==0);
 inv.ecx=kRole+0x94;
 OnInspectionCooldownCheck(inv); assert(roleCpu.eax==1);
 inv.ecx=0x9200; inv.arg[1]=0xa000; inv.arg[2]=3;
 OnLockerRoleShutdown(inv); assert(inv.skip&&inv.skipPop==12&&memory[0xa004]==7&&memory[0xa024]==3);
 inv.skip=false; memory[kManager+0x424]=0xb000; memory[0xb004]=kRole;
 OnLockerRoleShutdown(inv); assert(!inv.skip);

 reset(); armLocker(); InspectionFrame(inv); assert(g_inspecting&&g_inspectionProgress==0);
 startLockerAnimation(); now+=200; InspectionFrame(inv);
 now+=4900; InspectionFrame(inv); assert(g_inspectionProgress==.5f);
 photo.on=true; now+=60000; InspectionFrame(inv); assert(g_inspectionProgress==.5f);
 photo.on=false; now+=4900; network=true;
 inv.ra=0x766f5a; inv.ecx=kManager; inv.arg[0]=kLockerJob; inv.arg[1]=kInstance;
 OnLockerJobCleared(inv); assert(lockerFinished);
 clearJob(kManager,kLockerJob,kInstance);
 InspectionFrame(inv); assert(!g_inspecting&&clears==1&&restores==0&&highInspectionDuration==9800);
 assert(CooldownSeconds(0,now)==120&&CooldownSeconds(1,now)==0);
 assert(CooldownSeconds(0,now+119999)==1&&CooldownSeconds(0,now+120000)==0);
 input.network=false; assert(CooldownSeconds(0,now)==0);

 input.network=true;
 kInspectionPoints[0].furnitureGroup=kInspectionPoints[1].furnitureGroup=56;
 inspectedUntil[CooldownKey(0)]=now+120000;
 assert(CooldownSeconds(0,now)==CooldownSeconds(1,now));
 kInspectionPoints[0].furnitureGroup=kInspectionPoints[1].furnitureGroup=0;
 for(int kind : {kDeskInspection,kBedInspection}) {
   reset(); armLocker(); kInspectionPoints[0].kind=kind;
   startLockerAnimation(); now+=200; InspectionFrame(inv);
   now+=2185; InspectionFrame(inv); assert(g_inspectionProgress==.5f);
   cancel=true; InspectionFrame(inv);
   assert(!g_inspecting&&clears==1&&furnitureInspectionDuration==4370&&inspectedUntil.empty());
 }

 reset(); armLocker(); network=true; cancel=true; InspectionFrame(inv);
 assert(!g_inspecting&&clears==1&&restores==0&&inspectedUntil.empty());
 reset(); armLocker(); startLockerAnimation(); memory[0x201a]=59;
 memory[kManager+0x424]=0xb000; memory[0xb004]=kRole; cancel=true;
 InspectionFrame(inv); assert(!g_inspecting&&lockerStops==1&&clears==1);
 reset(); armLocker(); startLockerAnimation();
 memory[kManager+0x424]=0xb000; memory[0xb004]=kRole+4; cancel=true;
 InspectionFrame(inv); assert(!g_inspecting&&lockerStops==0&&clears==1);
 reset(); armLocker(); memory[kManager+0x44c]=kInstance+1; cancel=true; InspectionFrame(inv);
 assert(!g_inspecting&&clears==0);
 reset(); armLocker(); now+=3501; InspectionFrame(inv);
 assert(!g_inspecting&&clears==1&&inspectedUntil.empty());
 reset(); armLocker(); startLockerAnimation(); memory[0x201a]=1;
 now+=3501; InspectionFrame(inv); assert(g_inspecting&&clears==0);
 now+=11500; InspectionFrame(inv); assert(!g_inspecting&&clears==1);
 reset(); armLocker(); npc=0; InspectionFrame(inv);
 assert(!g_inspecting&&clears==0);
 inv={};
 reset();multi[0]={0x8000};nativeSelected.stage=0x9000;nativeSelected.item=0xa000;
 nativeSelected.position={1,0,0};nativeSelected.progress=1;nativeSelected.kind=1;
 itemInspection=nativeSelected;itemActor=npc;itemStage=nativeSelected.stage;itemRecord=nativeSelected.item;
 inv.ecx=0x8000;inv.arg[0]=npc+1;OnItemGateLeave(inv);assert(!inv.result);
 inv.arg[0]=npc;OnItemGateLeave(inv);assert(!inv.result);
 now+=16;InspectionFrame(inv);assert(facingYaw>0&&facingYaw<.12f&&!itemFacingReady);
 for (int i=0;i<50;++i){now+=16;InspectionFrame(inv);}
 assert(itemFacingReady&&nativeSelected.progress==1);
 inv.arg[0]=npc;OnItemGateLeave(inv);assert(inv.result);
 CpuContext cpu;inv.cpu=&cpu;inv.ra=0x72339e;
 OnNativeItemTurnEnter(inv);assert(inv.skip&&inv.skipPop==8);
 inv.skip=false;inv.ra=0x723398;OnNativeItemTurnEnter(inv);assert(!inv.skip);
 inv.ecx=0x2000;inv.ra=0x72813c;inv.arg[0]=0;memory[0x2008]=4;
 OnNativeItemIntroEnter(inv);assert(inv.skip&&inv.skipPop==8);
 inv.skip=false;inv.arg[0]=1;OnNativeItemIntroEnter(inv);assert(!inv.skip);
 inv.ecx=0x8000;inv.arg[0]=npc;
 ++nativeSelected.item;OnItemGateLeave(inv);assert(!inv.result);--nativeSelected.item;
 InspectionFrame(inv);assert(g_inspecting&&g_inspectionProgress==0.f);
 nativeSelected.progress=4;memory[0x201a]=74;InspectionFrame(inv);
 assert(itemPrimary==0x2000&&itemInspection.progress==4&&g_itemResultUntil==0&&itemCloseAt==now);
 now+=5200;InspectionFrame(inv);assert(g_inspectionProgress==.5f);
 photo.on=true;now+=60000;InspectionFrame(inv);assert(g_inspectionProgress==.5f);
 photo.on=false;now+=4800;InspectionFrame(inv);
 inv.ecx=itemStage.load();inv.arg[0]=5;inv.ra=0x723626;
 OnNativeItemStageEnter(inv);assert(inv.args[0]==7&&inv.arg[0]==7);
 inv.ecx=itemStage.load();inv.arg[0]=7;memory[0x9008]=npc;memory[0x9030]=itemRecord.load();
 memory[0x9034]=6;OnNativeItemStageLeave(inv);assert(!itemCompleted.load());
 memory[0x9034]=7;OnNativeItemStageLeave(inv);assert(itemCompleted.load());
 InspectionFrame(inv);assert(!g_inspecting&&g_itemResultUntil==now+12000&&g_itemResultBand==-1&&restores==1);
 assert(flareInspectionDuration==10000&&noisemakerInspectionDuration==10400);
 reset();multi[0]={0x8000};nativeSelected.stage=0x9000;nativeSelected.item=0xa000;nativeSelected.kind=2;
 nativeSelected.progress=4;itemInspection=nativeSelected;itemFacingReady=true;
 memory[0x201a]=57;now+=2000;InspectionFrame(inv);assert(g_inspectionProgress==0.f&&itemCloseAt==0);
 memory[0x201a]=74;InspectionFrame(inv);assert(itemCloseAt==now&&g_inspectionProgress==0.f);
 now+=5200;InspectionFrame(inv);assert(g_inspectionProgress==.5f);
 puts("PASS: inspection lifecycle, cooldown and actor-scoped native item completion");}
'''
compiler=Path(os.environ.get('CXX',r'C:\msys64\mingw32\bin\g++.exe'))
env=dict(os.environ,PATH=str(compiler.parent)+os.pathsep+os.environ.get('PATH',''))
with tempfile.TemporaryDirectory(prefix='alien-inspection-test-') as tmp:
    cpp,exe=Path(tmp)/'test.cpp',Path(tmp)/'test.exe'
    cpp.write_text(stub+cooldown+ownership+frame+tests.replace('InspectionFrame(inv)','OnGameFrame(inv)'),encoding='utf-8')
    subprocess.run([str(compiler),'-std=c++17','-O2','-static',str(cpp),'-o',str(exe)],env=env,check=True)
    subprocess.run([str(exe)],check=True)
