#pragma once

#include <filesystem>

namespace ReplayAudio {
std::filesystem::path PathFor(const std::filesystem::path& take);
void StartCapture(const std::filesystem::path& take);
void StopCapture();
void StartPlayback(const std::filesystem::path& take);
void SyncPlayback(int milliseconds, float speed, bool playing, bool seek);
void StopPlayback();
}
