#pragma once

#include "common.h"
#include <vector>

struct Invocation;
enum class ReplayMode { Empty, Recording, Ready, Playing, Paused };
enum class ReplayView { Free, Amanda, Alien, AlienFollow };
enum class ReplayCommand { Record, Stop, Play, Pause };
enum class ReplayControl { Amanda, Alien, Other };
enum class ReplayNotice { None, NeedActors, Multiplayer, CameraUnavailable, Limit, SceneChanged, NeedPoses,
                          Saved, Loaded, FileError, WrongLevel, RigMismatch };
struct ReplayMarker { int time; ReplayControl actor; };
struct ReplayStatus {
  ReplayMode mode;
  ReplayView view;
  ReplayNotice notice;
  int time, duration;
  float speed;
  bool hasAmandaPose, hasAlienPose, hasFollow;
  uint8_t amandaAction, alienAction;
  std::vector<ReplayMarker> markers;
  std::vector<std::string> files;
  std::string expectedLevel, currentLevel;
};

void ReplayRequest(ReplayCommand command);
void ReplaySeek(int milliseconds);
void ReplaySetSpeed(float speed);
void ReplaySetView(ReplayView view);
void ReplaySwitchSubject();
void ReplayToggleFreeView();
void ReplaySave();
void ReplayLoad(int index);
void ReplayRefreshFiles();
int ReplayLimitSeconds();
void ReplaySetLimitSeconds(int seconds);
std::string ReplayFolderText();
bool ReplaySetFolder(const std::string& utf8);
void ReplayStorageTick();
ReplayStatus ReplaySnapshot();
bool ReplayRecording();
bool ReplayPlaying();
bool ReplayFreeView();
void ReplayControlTick();
void ReplayGameFrame();
bool ReplayPalette(Invocation& inv);
void InstallReplayScene();
void ReplayReset();

struct PhotoAnimation {
  int first, count;
  uint8_t action;
};
struct PhotoPoseStatus {
  std::vector<PhotoAnimation> animations;
  int frame;
  bool captured, captureFailed, recording, localTake;
  float yaw, pitch;
};
PhotoPoseStatus PhotoPoseSnapshot();
void PhotoSelectFrame(int frame);
void PhotoCapturePose();
bool PhotoAnimationRecording();
void PhotoRecordAnimation(bool start);
void PhotoUseReplayAnimations();
void PhotoSetGaze(float yaw, float pitch);

struct PhotoAssetStatus {
  int index, frame, frames;
  int left, right, mouth, pipes;
  bool physicalTail;
  bool ready, failed;
};
PhotoAssetStatus PhotoAssetSnapshot();
void PhotoRequestCatalog();
void PhotoSelectAsset(int index);
void PhotoSetAssetFrame(int frame);
void PhotoSetHand(int side, int pose);
void PhotoSetMouth(int pose);
void PhotoSetPipes(int pose);
void PhotoSetTailPhysics(bool enabled);
bool PhotoAssetPending();
void PhotoAssetTick();
