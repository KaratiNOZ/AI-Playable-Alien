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
photo=(root/'photo.cpp').read_text(encoding='utf-8')
gates=mp[mp.index('bool MpSessionInProgress()'):mp.index('void MpRequestRetreat')]
gates+=mp[mp.index('bool MpAlienGameplay()'):mp.index('const char* MpOutName')]
setdis = mp[mp.index('bool MpSetDisabled'):mp.index('int MpRole()')].replace('bool MpSetDisabled', 'bool RealMpSetDisabled', 1)
time_control = photo[photo.index('static void ApplyTime()'):photo.index('float PhotoTimeLive()')]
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
#include <cmath>
#include <type_traits>
#include <vector>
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
bool MpMatchActive();
bool MpSessionInProgress();
bool mpDisabled=false;int mpRole=0,mpState=0;
bool MpDisabled(){return mpDisabled;}
int MpRole(){return mpRole;}
int MpState(){return mpState;}
int mpSetDisabledCalls=0;bool mpSetDisabledArg=false;
bool MpSetDisabled(bool off){++mpSetDisabledCalls;mpSetDisabledArg=off;const bool prev=mpDisabled;mpDisabled=off;return prev;}
int actionsSetCalls=0;bool actionsSetArg=false;
void InspectionSetActions(bool on){++actionsSetCalls;actionsSetArg=on;g_inspectionActions=on;}
void ApiEvent(uint32_t type,uint32_t a=0,uint32_t b=0,uint32_t c=0,uint32_t d=0,const char* text=nullptr);
'''
mpstub=r'''
enum{MP_OFF=0,MP_HOST=1,MP_CLIENT=2};
enum{MPS_IDLE=0,MPS_CONNECTING=1,MPS_CONNECTED=2,MPS_LOST=3};
enum{AV_HUMAN=0,AV_ALIEN=1,AV_SPECTATOR=4};
enum{MPA_ROLE=1,MPA_CLEAR=9};
std::atomic<bool> s_mpDisabled{false};
std::atomic<int> s_role{MP_OFF},s_state{MPS_IDLE};
std::atomic<bool> s_lobbyOpen{false};
bool s_avatarDone=false,s_started=false;
int s_avatar=AV_ALIEN;
std::string s_myLevel;
struct Lk{bool owned=true;};
struct Member{uint64_t id;};
constexpr int KICK_CLOSED=2;
std::vector<Member> s_members;
std::vector<std::pair<uint64_t,int>> s_kickQ;
std::vector<int> s_lobbyView,s_acceptQ,s_actRelay,s_replayQ,s_sendQ,s_forgetQ,s_hostKeys,s_sentKeys,s_rate;
int s_memberCount=0,s_startReq=-1,s_startAt=0,s_replayN=0,s_lastTI=0;
uint64_t s_byeTo=0,s_peer=0;
bool s_selfReq=false,g_forceRetreatRequested=false;
int clears=0;
bool puppetActive=true;
void PupSetActive(bool on,int){puppetActive=on;}
void PupClear(const char*){++clears;}
std::wstring Ini(){return L"Y:\\alien-test-no-config.ini";}
std::wstring savedRole,savedEnabled;
BOOL CaptureConfig(const wchar_t*,const wchar_t* key,const wchar_t* data,const wchar_t*){
 if(std::wstring(key)==L"enabled")savedEnabled=data;
 else if(std::wstring(key)==L"role")savedRole=data;
 return TRUE;
}
#define WritePrivateProfileStringW CaptureConfig
'''
photostub = r'''
struct { bool on = true, freeze = false; float timeScale = 1.f; } photo;
bool s_timeSaved = false, s_timeOnWas = false, s_timeFixLogged = false;
bool s_timeOn = false;
double s_timeWant = 1, s_timeScaleWas = 1;
float s_timeMul = 1;
namespace va { constexpr int TimeScaleOn = 1, TimeScale = 2; }
int VA(int a) { return a; }
uint8_t originalTimeFlag = 1;
double originalTimeScale = 0.75;
template<class T> T rd(int) {
 if constexpr (std::is_same_v<T,double>) return originalTimeScale;
 else return originalTimeFlag;
}
template<class T> void wr(int, T value) {
 if constexpr (std::is_same_v<T,double>) originalTimeScale = value;
 else originalTimeFlag = value;
}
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
   AlienModSetNetworkOverride(-1);assert(ApiNetworkEffective()==g&&ApiNetworkMatchActive()==g);
   AlienModSetNetworkOverride(0);assert(!ApiNetworkEffective()&&ApiNetworkMatchActive()==g);
   AlienModSetNetworkOverride(1);assert(ApiNetworkEffective()&&ApiNetworkMatchActive());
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
 assert(MpSessionInProgress()&&MpCanChangeCameraView()&&!MpSpectating());
 s_avatar=AV_SPECTATOR;
 assert(MpSpectating()&&!MpCanChangeCameraView());
 s_avatar=AV_ALIEN;
 s_mpDisabled=true;
 assert(!MpMatchActive()&&!MpAlienGameplay()&&!MpAvatarLocked());
 s_mpDisabled=false;
 s_members={{123}};s_memberCount=1;s_startReq=1;s_startAt=100;s_replayN=1;s_replayQ={1};
 s_acceptQ={1};s_sendQ={1};s_selfReq=true;g_forceRetreatRequested=true;
 assert(!RealMpSetDisabled(true)&&s_mpDisabled.load());
 assert(s_role==MP_OFF&&!s_started&&!s_lobbyOpen&&!s_avatarDone&&s_memberCount==0);
 assert(s_kickQ.size()==1&&s_kickQ.front().first==123&&s_startReq==-1&&s_startAt==0);
 assert(s_replayN==0&&s_replayQ.empty()&&s_acceptQ.empty()&&s_sendQ.empty());
 assert(!s_selfReq&&!g_forceRetreatRequested&&!puppetActive&&clears==1&&savedEnabled==L"0"&&savedRole==L"0");
 assert(RealMpSetDisabled(true)&&clears==1);
 assert(RealMpSetDisabled(false)&&!s_mpDisabled.load()&&s_role==MP_OFF&&savedEnabled==L"1");
 s_role=MP_CLIENT;s_state=MPS_CONNECTED;s_peer=234;
 assert(!RealMpSetDisabled(true)&&s_byeTo==234&&s_state==MPS_IDLE);
 AlienModSetNetworkOverride(0);
 photo.freeze=true;ApplyTime();assert(s_timeOn&&originalTimeScale<0.01);
 AlienModSetNetworkOverride(1);KeepTime();
 assert(!s_timeOn&&!photo.freeze&&photo.timeScale==1.f&&originalTimeScale==0.75&&originalTimeFlag==1);
 photo.timeScale=0.5f;ApplyTime();
 assert(!s_timeOn&&photo.timeScale==1.f&&originalTimeScale==0.75);
 puts("PASS: public C API, network gates, MP takeover and restoring photo mode time");
}
'''
compiler=Path(os.environ.get('CXX',r'C:\msys64\mingw32\bin\g++.exe'))
env=dict(os.environ,PATH=str(compiler.parent)+os.pathsep+os.environ.get('PATH',''))
with tempfile.TemporaryDirectory(prefix='alien-api-test-') as tmp:
    cpp,exe=Path(tmp)/'test.cpp',Path(tmp)/'test.exe'
    cpp.write_text(prelude+version+header+api+mpstub+gates+setdis+photostub+time_control+tests,encoding='utf-8')
    subprocess.run([str(compiler),'-std=c++17','-O2','-static',str(cpp),'-o',str(exe)],env=env,check=True)
    subprocess.run([str(exe)],check=True)
