// Per-character animation time: never change the world's clock or another NPC.
#include "game.h"
#include "state.h"
#include "interceptor.h"
#include "MinHook.h"
#include <cstring>

namespace {
using DeltaFn = double(__cdecl*)();
DeltaFn originalDelta = nullptr;
thread_local bool fastTurnPhase = false;
thread_local bool fastLookPhase = false;
double __cdecl TurnDelta() {
  const double dt = originalDelta();
  if (fastLookPhase) return dt * 3.3;
  return fastTurnPhase ? dt * 1.8 : dt;
}
void LookPhaseEnter(Invocation& inv) {
  inv.text[0] = fastLookPhase ? 1 : 0;
  fastLookPhase = inv.arg[0] == 3 && IsControlledLookAction(inv.ecx);
}
void LookPhaseLeave(Invocation& inv) { fastLookPhase = inv.text[0] != 0; }
void PhaseEnter(Invocation& inv) {
  inv.text[0] = fastTurnPhase ? 1 : 0;
  const addr actor = g_fastTurnActor.load();
  fastTurnPhase = actor && inv.ecx == actor + 0x3f0;
}
void PhaseLeave(Invocation& inv) { fastTurnPhase = inv.text[0] != 0; }
}
void InstallTurnRate() {
  if (!ResolveNeed("TurnRate", {{"TurnDeltaNative", va::TurnDeltaNative}, {"LookPhaseEnter", va::LookPhaseEnter}, {"LookPhase", va::LookPhase}})) return;

  const MH_STATUS st = MH_CreateHook(reinterpret_cast<void*>(VA(va::TurnDeltaNative)),
      reinterpret_cast<void*>(&TurnDelta), reinterpret_cast<void**>(&originalDelta));
  if (st != MH_OK) { Log("turn rate hook failed: %s", MH_StatusToString(st)); return; }
  Interceptor::Attach(VA(va::LookPhaseEnter), PhaseEnter, PhaseLeave, false);
  Interceptor::Attach(VA(va::LookPhase), LookPhaseEnter, LookPhaseLeave, false);
}
