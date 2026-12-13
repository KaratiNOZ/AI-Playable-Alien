// puppet.h — тела игроков в мультиплеере (puppet.cpp): своё тело -> пакет STATE (mp.cpp шлёт), чужие тела -> «куклы».
// Кукла — персонаж этого мира, которого ведёт другой игрок: ИИ молчит, физическое тело переносится за ним, а поза на
// экране — его поза (поза слоя 7 подменяется сразу после того, как игра обновила мир модели, FUN_00692210).
#pragma once
#include "common.h"
#include "mp_search_hint.h"
#include <cstdint>
#include <string>
#include <vector>

// тело другого ЧЕЛОВЕКА: сначала — тот же персонаж в третьем лице, если его модель есть на уровне (DLC: экипаж «Ностромо»
// в «Экипаж — расходный материал», Ренсом и Лингард на части карт выживания). Целой модели Аманды в игре нет (у игрока —
// RIPLEY_FP без головы, других моделей Аманды нет ни на одном уровне) — тогда целый персонаж уровня по настройке
enum PupHumanBody { PB_AUTO = 0, PB_ANDROID = 1, PB_NPC = 2, PB_AMANDA_FP = 3, PB_COUNT };
const char* PupHumanBodyName(int i);

struct PupRow {
  uint64_t who = 0;
  int avatar = 0;        // MpAvatar
  std::string ident;     // кем он играет (AMANDA, DALLAS, RANSOME...), пусто — не человек / не знаем
  std::string body;      // кто его изображает здесь (уже переведено), пусто — никто
  float dist = -1;       // от моего тела, м
  int ageMs = -1;        // сколько не было пакета
  int fps = 0;           // пакетов в секунду
  bool hidden = false;   // он в вентиляции / за кулисами
  bool ghost = false;    // «зеркало» (проверка куклы своим же телом)
  bool pose = false;     // поза применяется (скелет совпал или нашлись кости по именам)
  bool same = false;     // изображает тот же персонаж (модель третьего лица)
  bool attacking = false;  // его Чужой сейчас бьёт (кукла отпущена на время удара)
};

// ---- сетевой поток (mp.cpp) ----
// своё тело: avatar — MpAvatar; false — слать нечего (нет уровня)
bool PupEncodeLocal(int avatar, uint64_t me, uint16_t level, std::vector<uint8_t>& out);
// чужое тело пришло (тело пакета без заголовка WHdr); level — хеш своего уровня
bool PupOnState(const uint8_t* body, size_t n, uint64_t me, uint16_t level,
                uint64_t sender, int senderAvatar, int campaignSkin);
void PupCaptureHostAlien(bool enabled);
bool PupEncodeHostAlien(uint16_t level, std::vector<uint8_t>& out);
bool PupOnHostAlien(const uint8_t* body, size_t n, uint16_t level);
void PupForgetHostAlien();
// NPC sync: хост захватывает ИИ-персонажей и шлёт батчи кадров WState (кадр: u16 len + blob)
void PupCaptureNpcs(bool enabled);
bool PupEncodeNpcs(uint16_t level, std::vector<std::vector<uint8_t>>& batches);
bool PupOnNpcBatch(const uint8_t* body, size_t n, uint16_t level);
void PupForget(uint64_t who);  // игрок вышел
void PupRemoteAttack(uint64_t who, uint64_t victim, bool localVictim);
void PupRemoteAlienVoice(uint64_t who, int type);
void PupRequestLocalCapture();
bool PupCaptureInProgress();
void PupNativeCaptureStarted(addr attacker, addr victim);
// кем играю я (подсказка от лобби: кампания — AMANDA, выживание — выбранный персонаж; пусто — узнать по своей модели)
void PupSetMyIdentity(const char* ident, bool weak);  // weak — только если по своей модели не узнать
void PupClear(const char* why);  // отход от лобби: отпустить тела в текущем мире
void PupResetWorld();            // смена уровня: забыть тела до обращения к новому миру
// идёт ли сейчас игра по сети (тогда своё тело ищется и куклы ведутся); avatar — кем играю я
void PupSetActive(bool on, int avatar);
uint16_t PupLevelHash(const std::string& shortLevel);

// ---- меню / отладка ----
std::vector<PupRow> PupSnapshot();
// Slot-indexed positions and facing yaw from current-world packets, including players whose model has not spawned.
void PupMapPositions(V3* positions, bool* present, float* yaws, int* floors, size_t count);
MpSearchHint PupAlienSearchHint();
void PupRevealAlienSearchHint();
struct MpHuntFloorSegment { V3 from, to; };
struct MpAlienRoute {
  std::vector<MpHuntFloorSegment> segments;
  float opacity = 0.f;
};
MpAlienRoute PupAlienRoute();
bool PupAlienSightCandidate(addr actor);
void PupSetHumanBody(int mode);
void PupPreferSamuels(bool enabled);
int PupHumanBody();
void PupGhost(bool on);  // «зеркало»: своё тело -> кукла в 2.5 м впереди (проверка без второго игрока)
bool PupGhostOn();
struct Invocation;
bool PupLocalAppearanceHidesAmanda(addr actor);
void CamSetHuntBodyOpacity(addr actor, float opacity, bool present = true);
addr PupLocalAppearanceShadowBody();
bool PupLocalAppearancePalette(Invocation& inv);
#ifdef ALIENMOD_DEV_TOOLS
void PupSetLocalAppearancePreview(int model);
void PupRequestLocalPeer(int count, bool samplePose, bool mirrorLook = false, bool mixedAppearances = false,
                         bool ripleyPose = false, bool nativeDrive = false, bool wireDrive = false);
void PupCheckNativePeerMovement(int speed);
void PupCheckNativePeerGaze();
void PupCheckNativePeerFace();
void PupCheckNativePeerThreat();
void PupCalibrateLocalPeers(bool enabled);
void PupMarkEyeCalibration(const std::string& direction);
void PupSetEyeCalibrationPitch(float degrees);
void PupToggleLocalPeerCrouch();
void PupCycleFacePreview(int step);
std::string PupFacePreviewToast();
bool PupLocalPeerTestActive();
#endif

// ---- для других частей мода ----
bool PupIsBody(addr ch);   // этот персонаж — чья-то кукла (hugger.cpp: ИИ андроида молчит)
uint64_t PupAlienOwner(addr ch);
bool PupOwnsPlayer();      // своя Аманда отдана под куклу (alien_extra.cpp не прячет её, camera.cpp прячет только FP-руки)
// camera.cpp: правка палитры «из головы» (шея Чужого в позе слоя 7 на время вызова) — нечётное значение, пока правит
inline std::atomic<uint32_t> g_palEditSeq{ 0 };
void InstallPuppet();
