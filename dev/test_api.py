"""Compile the real public API (api.cpp) and MP takeover gates against stubs."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
api=re.sub(r'^#include[^\n]*\n','',(root/'api.cpp').read_text(encoding='utf-8'),flags=re.M)
header=(root/'alienmod_api.h').read_text(encoding='utf-8')
version=(root/'version.h').read_text(encoding='utf-8')
mp=(root/'mp.cpp').read_text(encoding='utf-8')
gates=mp[mp.index('bool MpMatchActive()'):mp.index('void MpRequestRetreat')]
gates+=mp[mp.index('bool MpAlienGameplay()'):mp.index('const char* MpOutName')]
setdis=mp[mp.index('void MpSetDisabled'):mp.index('int MpRole()')].replace('void MpSetDisabled','void RealMpSetDisabled',1)
prelude=r'''
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <atomic>
#include <string>
#include <cstring>
#include <cstdint>
#include <cstddef>
#include <mutex>
#include <cassert>
#include <cstdio>
using addr=uintptr_t;using ms_t=long long;
ms_t now=1000;
ms_t NowMs(){return now;}
void Log(const char*,...){}
template<class F>bool Safe(F fn){try{fn();return true;}catch(...){return false;}}
constexpr unsigned long kGameStamp=0x54E3199Dul;
std::string g_levelStub;
std::string LevelCurrentName(){return g_levelStub;}
std::atomic<bool> g_modActive{false},g_wrongGame{false};
std::atomic<int> camMode{0},g_inspectionHint{0},g_inspectionCooldown{0};
std::atomic<bool> g_inspecting{false},g_inspectionActions{false};
std::atomic<float> g_inspectionProgress{0};
std::atomic<addr> g_apiNpc{0},g_apiPlayer{0},g_apiLoco{0},g_apiHugger{0};
std::atomic<int> g_apiNetwork{0};
bool MpAlienGameplay();
bool mpDisabled=false;int mpRole=0,mpState=0;
bool MpDisabled(){return mpDisabled;}
int MpRole(){return mpRole;}
int MpState(){return mpState;}
int mpSetDisabledCalls=0;bool mpSetDisabledArg=false;
void MpSetDisabled(bool off){++mpSetDisabledCalls;mpSetDisabledArg=off;mpDisabled=off;}
int actionsSetCalls=0;bool actionsSetArg=false;
void InspectionSetActions(bool on){++actionsSetCalls;actionsSetArg=on;g_inspectionActions=on;}
void ApiEvent(uint32_t type,uint32_t a=0,uint32_t b=0,uint32_t c=0,uint32_t d=0,const char* text=nullptr);
'''
mpstub=r'''
enum{MP_OFF=0,MP_HOST=1,MP_CLIENT=2};
enum{MPS_IDLE=0,MPS_CONNECTING=1,MPS_CONNECTED=2,MPS_LOST=3};
enum{AV_HUMAN=0,AV_ALIEN=1};
enum{MPA_ROLE=1,MPA_CLEAR=9};
std::atomic<bool> s_mpDisabled{false};
std::atomic<int> s_role{MP_OFF},s_state{MPS_IDLE};
std::atomic<bool> s_lobbyOpen{false};
bool s_avatarDone=false,s_started=false;
int s_avatar=AV_ALIEN;
std::string s_myLevel;
struct Lk{Lk(){}};
int mpCmdCalls=0,mpCmdAction=0,mpCmdArg=0;
void MpCmd(int a,int b,uint64_t){++mpCmdCalls;mpCmdAction=a;mpCmdArg=b;}
'''
tests=r'''
int main(){
 assert(AlienModApiVersion()==ALIENMOD_API_VERSION);
 assert(std::string(AlienModVersionString())==ALIENMOD_VERSION_STR);
 assert(AlienModGameStamp()==kGameStamp);
 AlienModState st{};
 assert(AlienModGetState(nullptr)==0);
 st.struct_size=0;assert(AlienModGetState(&st)==0);
 st.struct_size=sizeof st;
 assert(AlienModGetState(&st)==-1&&st.active==0);
 g_modActive=true;
 g_apiHugger=0x1234;g_apiNpc=0x2000;g_apiPlayer=0x3000;g_apiLoco=0x4000;
 camMode=2;g_inspectionHint=3;g_inspectionCooldown=42;g_inspectionProgress=.5f;g_inspecting=true;
 mpRole=1;mpState=2;
 assert(AlienModGetState(&st)==1);
 assert(st.char_kind==3&&st.cam_mode==2&&st.inspecting==1&&st.inspection_hint==3&&st.cooldown_s==42);
 assert(st.inspection_progress==.5f&&st.mp_role==1&&st.mp_state==2&&st.mp_enabled==1);
 assert(st.npc==0x2000&&st.player==0x3000&&st.loco==0x4000&&st.hugger==0x1234);
 assert(st.network_override==-1&&st.game_stamp==kGameStamp);
 // struct_size guard: маленький буфер не переполняется, большой — обнуляется в хвосте
 unsigned char raw[sizeof(AlienModState)+16];memset(raw,0xAA,sizeof raw);
 auto*small=reinterpret_cast<AlienModState*>(raw);small->struct_size=8;
 assert(AlienModGetState(small)==1);
 for(size_t i=8;i<sizeof raw;++i)assert(raw[i]==0xAA);
 auto*big=reinterpret_cast<AlienModState*>(raw);big->struct_size=sizeof raw;
 assert(AlienModGetState(big)==1);
 for(size_t i=sizeof(AlienModState);i<sizeof raw;++i)assert(raw[i]==0);
 // override: таблица истинности против настоящего MpAlienGameplay из гейтов
 s_mpDisabled=false;s_started=true;s_myLevel="L";s_role=MP_HOST;s_lobbyOpen=true;
 s_avatarDone=true;s_avatar=AV_ALIEN;
 for(bool g:{false,true}){
   s_lobbyOpen=g;
   AlienModSetNetworkOverride(-1);assert(ApiNetworkEffective()==g);
   AlienModSetNetworkOverride(0);assert(!ApiNetworkEffective());
   AlienModSetNetworkOverride(1);assert(ApiNetworkEffective());
 }
 assert(AlienModSetNetworkOverride(5)==1);
 assert(AlienModSetNetworkOverride(-7)==1);
 s_lobbyOpen=true;
 // actions и mp enabled: возвращают прежнее значение
 g_inspectionActions=false;
 assert(AlienModSetActionsAllowed(1)==0&&actionsSetArg);
 assert(AlienModSetActionsAllowed(0)==1&&!actionsSetArg);
 mpDisabled=false;
 assert(AlienModSetMpEnabled(0)==1&&mpSetDisabledArg);
 assert(AlienModSetMpEnabled(1)==0&&!mpSetDisabledArg);
 // кольцо: 300 событий в 256 ячеек, RESYNC, lost, фильтр after_seq
 for(uint32_t i=0;i<300;++i)ApiEvent(AMEVT_LEVEL_CHANGE,i);
 AlienModEvent ev[300];uint64_t next=0;uint32_t lost=0;
 uint32_t n=AlienModPollEvents(0,ev,300,&next,&lost);
 assert(n==256&&lost==44&&next==301);
 assert(ev[0].seq==46&&ev[255].seq==301);
 bool resync=false;for(const auto&e:ev)if(e.type==AMEVT_RESYNC)resync=true;
 assert(resync);
 assert(AlienModPollEvents(next,ev,300,&next,&lost)==0);
 ApiEvent(AMEVT_ACTIONS_CHANGE,7);
 assert(AlienModPollEvents(next,ev,300,&next,&lost)==1&&ev[0].a==7&&next==302);
 // ApiGameTick: переходы осмотр/сеть/персонаж
 g_inspecting=false;g_apiNetwork=0;g_apiHugger=0;g_apiNpc=0x2000;
 g_levelStub="TESTLEVEL";
 ApiGameTick();
 const uint64_t before=next;
 g_inspecting=true;ApiGameTick();
 g_apiNetwork=1;ApiGameTick();
 g_apiHugger=0x999;ApiGameTick();
 n=AlienModPollEvents(before,ev,300,&next,&lost);
 assert(n==3);
 assert(ev[0].type==AMEVT_INSPECT_START&&ev[1].type==AMEVT_NETWORK_CHANGE&&ev[2].type==AMEVT_CHARACTER_SWITCH);
 assert(ev[2].a==3&&ev[2].b==1);
 now+=300;ApiGameTick();
 assert(AlienModGetState(&st)==1&&std::string(st.level_name)=="TESTLEVEL");
 // настоящие гейты takeover из mp.cpp
 assert(MpMatchActive()&&MpAlienGameplay()&&MpAvatarLocked());
 s_mpDisabled=true;
 assert(!MpMatchActive()&&!MpAlienGameplay()&&!MpAvatarLocked());
 // настоящий MpSetDisabled: graceful MpCmd(MPA_ROLE, MP_OFF) до флага, повторно не зовёт
 s_mpDisabled=false;mpCmdCalls=0;
 RealMpSetDisabled(true);
 assert(mpCmdCalls==1&&mpCmdAction==MPA_ROLE&&mpCmdArg==MP_OFF&&s_mpDisabled.load());
 RealMpSetDisabled(true);assert(mpCmdCalls==1);
 RealMpSetDisabled(false);assert(!s_mpDisabled.load());
 puts("PASS: public C API layout, ring buffer, overrides and MP takeover gates");
}
'''
compiler=Path(os.environ.get('CXX',r'C:\msys64\mingw32\bin\g++.exe'))
env=dict(os.environ,PATH=str(compiler.parent)+os.pathsep+os.environ.get('PATH',''))
with tempfile.TemporaryDirectory(prefix='alien-api-test-') as tmp:
    cpp,exe=Path(tmp)/'test.cpp',Path(tmp)/'test.exe'
    cpp.write_text(prelude+version+header+api+mpstub+gates+setdis+tests,encoding='utf-8')
    subprocess.run([str(compiler),'-std=c++17','-O2','-static',str(cpp),'-o',str(exe)],env=env,check=True)
    subprocess.run([str(exe)],check=True)