#include "replay_audio.h"
#include "common.h"
#include "interceptor.h"
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmsystem.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

namespace ReplayAudio {
namespace {
constexpr unsigned Rate = 44100, FrameBytes = 4;
constexpr uint32_t FourCC(char a, char b, char c, char d) {
  return uint32_t(a) | (uint32_t(b) << 8) | (uint32_t(c) << 16) | (uint32_t(d) << 24);
}
struct WaveHeader {
  uint32_t riff = FourCC('R','I','F','F'), riffBytes = 36, wave = FourCC('W','A','V','E');
  uint32_t format = FourCC('f','m','t',' '), formatBytes = 16;
  uint16_t pcm = 1, channels = 2;
  uint32_t rate = Rate, bytesPerSecond = Rate * FrameBytes;
  uint16_t frameBytes = FrameBytes, bits = 16;
  uint32_t data = FourCC('d','a','t','a'), dataBytes{};
};
static_assert(sizeof(WaveHeader) == 44);
WAVEFORMATEX Format() {
  return {WAVE_FORMAT_PCM, 2, Rate, Rate * FrameBytes, FrameBytes, 16, 0};
}

std::thread captureThread, playbackThread;
std::mutex audioControl;
std::atomic<bool> stopCapture{true}, stopPlayback{true};
std::atomic<int> positionMs{};
std::atomic<float> playbackSpeed{1.f};
std::atomic<bool> playbackRunning{};
std::atomic<unsigned> playbackSeek{};

class Activation final : public IActivateAudioInterfaceCompletionHandler {
  std::atomic<ULONG> refs{1};
public:
  HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  IAudioClient* client{};
  HRESULT status = E_FAIL;
  ~Activation() {
    if (client) client->Release();
    if (ready) CloseHandle(ready);
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override {
    if (!output) return E_POINTER;
    *output = nullptr;
    constexpr GUID agile{0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
    if (iid != __uuidof(IUnknown) && iid != __uuidof(IActivateAudioInterfaceCompletionHandler) && iid != agile)
      return E_NOINTERFACE;
    *output = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto count = --refs;
    if (!count) delete this;
    return count;
  }
  HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override {
    IUnknown* service{};
    HRESULT result{};
    status = operation->GetActivateResult(&result, &service);
    if (SUCCEEDED(status)) status = result;
    if (SUCCEEDED(status) && service)
      status = service->QueryInterface(__uuidof(IAudioClient), reinterpret_cast<void**>(&client));
    if (service) service->Release();
    SetEvent(ready);
    return S_OK;
  }
};
template<class T> struct ReleaseCom { void operator()(T* ptr) const { if (ptr) ptr->Release(); } };
struct CloseAudioEvent { void operator()(void* event) const { if (event) CloseHandle(event); } };

HRESULT CaptureWave(const std::filesystem::path& path, ULONGLONG started) {
  static const auto library = LoadLibraryW(L"mmdevapi.dll");
  if (!library) return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
  using ActivateFn = HRESULT(WINAPI*)(LPCWSTR, REFIID, PROPVARIANT*,
      IActivateAudioInterfaceCompletionHandler*, IActivateAudioInterfaceAsyncOperation**);
  const auto activate = reinterpret_cast<ActivateFn>(GetProcAddress(library, "ActivateAudioInterfaceAsync"));
  if (!activate) return E_NOTIMPL;
  // AUDIOCLIENT_ACTIVATION_PARAMS for the target process tree. Older MinGW headers lack the declaration.
  DWORD processLoopback[]{1, GetCurrentProcessId(), 0};
  PROPVARIANT settings{};
  settings.vt = VT_BLOB;
  settings.blob = {sizeof processLoopback, reinterpret_cast<BYTE*>(processLoopback)};
  std::unique_ptr<Activation, ReleaseCom<Activation>> completion(new Activation);
  if (!completion->ready) return E_OUTOFMEMORY;
  IActivateAudioInterfaceAsyncOperation* rawOperation{};
  auto result = activate(L"VAD\\Process_Loopback", __uuidof(IAudioClient), &settings,
                         completion.get(), &rawOperation);
  std::unique_ptr<IActivateAudioInterfaceAsyncOperation, ReleaseCom<IActivateAudioInterfaceAsyncOperation>> operation(rawOperation);
  if (FAILED(result)) return result;
  while (WaitForSingleObject(completion->ready, 10) != WAIT_OBJECT_0) {
    if (stopCapture || GetTickCount64() - started > 3000) return E_ABORT;
  }
  if (FAILED(completion->status) || !completion->client) return completion->status;
  auto* client = completion->client;
  auto format = Format();
  std::unique_ptr<void, CloseAudioEvent> samplesReady(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (!samplesReady) return HRESULT_FROM_WIN32(GetLastError());
  result = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                              AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                  AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                              0, 0, &format, nullptr);
  if (FAILED(result)) return result;
  if (FAILED(result = client->SetEventHandle(samplesReady.get()))) return result;
  IAudioCaptureClient* rawCapture{};
  result = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&rawCapture));
  if (FAILED(result)) return result;
  std::unique_ptr<IAudioCaptureClient, ReleaseCom<IAudioCaptureClient>> capture(rawCapture);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return E_FAIL;
  WaveHeader header;
  output.write(reinterpret_cast<const char*>(&header), sizeof header);
  const std::array<char, 4096> silence{};
  const auto writeSilence = [&](unsigned bytes) {
    while (bytes && output) {
      const auto n = std::min(bytes, unsigned(silence.size()));
      output.write(silence.data(), n);
      bytes -= n;
    }
  };
  result = client->Start();
  if (FAILED(result)) return result;
  header.dataBytes = unsigned(std::min<ULONGLONG>(GetTickCount64() - started, 3000)) * Rate / 1000 * FrameBytes;
  writeSilence(header.dataBytes);
  unsigned capturedFrames{};
  while (!stopCapture && output) {
    UINT32 packets{};
    while (SUCCEEDED(result = capture->GetNextPacketSize(&packets)) && packets && output && !stopCapture) {
      BYTE* bytes{};
      UINT32 frames{};
      DWORD flags{};
      result = capture->GetBuffer(&bytes, &frames, &flags, nullptr, nullptr);
      if (FAILED(result)) break;
      const unsigned count = frames * FrameBytes;
      if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || !bytes) writeSilence(count);
      else output.write(reinterpret_cast<const char*>(bytes), count);
      capture->ReleaseBuffer(frames);
      capturedFrames += frames;
      header.dataBytes += count;
    }
    if (FAILED(result)) break;
    WaitForSingleObject(samplesReady.get(), 12);
  }
  client->Stop();
  if (!capturedFrames || !output) return FAILED(result) ? result : E_FAIL;
  header.riffBytes = header.dataBytes + sizeof(WaveHeader) - 8;
  output.seekp(0);
  output.write(reinterpret_cast<const char*>(&header), sizeof header);
  output.close();
  return output ? S_OK : E_FAIL;
}

void PlayWave(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  WaveHeader header;
  const WaveHeader expected;
  if (!input.read(reinterpret_cast<char*>(&header), sizeof header) ||
      header.riff != expected.riff || header.wave != expected.wave || header.format != expected.format ||
      header.formatBytes != expected.formatBytes || header.pcm != expected.pcm || header.rate != Rate ||
      header.frameBytes != FrameBytes || header.channels != 2 || header.bits != 16 ||
      header.data != expected.data || !header.dataBytes) return;
  HWAVEOUT device{};
  auto format = Format();
  if (waveOutOpen(&device, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) return;
  constexpr unsigned Chunk = Rate / 50;
  struct Buffer { WAVEHDR header{}; std::array<int16_t, Chunk * 2> samples{}; };
  std::array<Buffer, 3> buffers{};
  for (auto& buffer : buffers) {
    buffer.header.lpData = reinterpret_cast<char*>(buffer.samples.data());
    buffer.header.dwBufferLength = sizeof buffer.samples;
    waveOutPrepareHeader(device, &buffer.header, sizeof buffer.header);
  }
  std::array<int16_t, (Chunk * 3 + 2) * 2> source{};
  const double length = header.dataBytes / FrameBytes;
  float speed = 0.f;
  unsigned seek = unsigned(-1);
  bool running = false;
  double cursor{}, anchor{};
  while (!stopPlayback) {
    const bool active = playbackRunning.load();
    const float rate = playbackSpeed.load();
    const unsigned nextSeek = playbackSeek.load();
    const double position = positionMs.load() * (Rate / 1000.0);
    MMTIME clock{};
    clock.wType = TIME_SAMPLES;
    const bool clockOk = waveOutGetPosition(device, &clock, sizeof clock) == MMSYSERR_NOERROR && clock.wType == TIME_SAMPLES;
    const bool drifted = clockOk && active && std::fabs(anchor + clock.u.sample * speed - position) > Rate * .20;
    if (active != running || rate != speed || nextSeek != seek || drifted) {
      waveOutReset(device);
      running = active;
      speed = std::clamp(rate, .1f, 3.f);
      seek = nextSeek;
      anchor = cursor = position;
    }
    if (running) for (auto& buffer : buffers) {
      if (!(buffer.header.dwFlags & WHDR_PREPARED) || (buffer.header.dwFlags & WHDR_INQUEUE) || cursor >= length) continue;
      const auto first = unsigned(cursor);
      const auto last = unsigned(std::min(length, std::ceil(cursor + speed * Chunk) + 1));
      input.clear();
      input.seekg(sizeof(WaveHeader) + std::streamoff(first) * FrameBytes);
      const auto requested = (last - first) * FrameBytes;
      input.read(reinterpret_cast<char*>(source.data()), requested);
      const auto received = unsigned(input.gcount()) / FrameBytes;
      if (!received) { cursor = length; break; }
      unsigned output{};
      for (; output < Chunk && cursor < first + received; ++output, cursor += speed) {
        const auto index = unsigned(cursor) - first;
        const auto next = std::min(index + 1, received - 1);
        const auto t = float(cursor - std::floor(cursor));
        for (unsigned c = 0; c < 2; ++c)
          buffer.samples[2 * output + c] = int16_t(source[2 * index + c] +
              (source[2 * next + c] - source[2 * index + c]) * t);
      }
      buffer.header.dwBufferLength = output * FrameBytes;
      if (waveOutWrite(device, &buffer.header, sizeof buffer.header) != MMSYSERR_NOERROR) break;
    }
    Sleep(7);
  }
  waveOutReset(device);
  for (auto& buffer : buffers)
    if (buffer.header.dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(device, &buffer.header, sizeof buffer.header);
  waveOutClose(device);
}
void StopWorker(std::thread& worker, std::atomic<bool>& stop) {
  stop = true;
  if (worker.joinable()) worker.join();
}
}

std::filesystem::path PathFor(const std::filesystem::path& take) {
  auto audio = take;
  return audio.replace_extension(L".wav");
}

void StartCapture(const std::filesystem::path& take) {
  std::lock_guard<std::mutex> lock(audioControl);
  StopWorker(captureThread, stopCapture);
  const auto started = GetTickCount64();
  stopCapture = false;
  try {
    captureThread = std::thread([path = PathFor(take), started] {
      Interceptor::IgnoreCurrentThread();
      const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
      HRESULT result = com;
      if (SUCCEEDED(com)) {
        try { result = CaptureWave(path, started); }
        catch (const std::exception&) { result = E_FAIL; }
        CoUninitialize();
      }
      if (FAILED(result)) {
        std::error_code error;
        std::filesystem::remove(path, error);
        Log("replay audio: capture unavailable (%08X)", unsigned(result));
      } else Log("replay audio: capture finished");
    });
  } catch (const std::exception&) { stopCapture = true; }
}

void StopCapture() {
  std::lock_guard<std::mutex> lock(audioControl);
  StopWorker(captureThread, stopCapture);
}

void StartPlayback(const std::filesystem::path& take) {
  std::lock_guard<std::mutex> lock(audioControl);
  StopWorker(playbackThread, stopPlayback);
  playbackRunning = false;
  stopPlayback = false;
  try {
    playbackThread = std::thread([path = PathFor(take)] {
      Interceptor::IgnoreCurrentThread();
      try { PlayWave(path); }
      catch (const std::exception&) { Log("replay audio: playback failed"); }
    });
  } catch (const std::exception&) { stopPlayback = true; }
}

void SyncPlayback(int milliseconds, float speed, bool playing, bool seek) {
  positionMs = milliseconds;
  playbackSpeed = speed;
  playbackRunning = playing;
  if (seek) ++playbackSeek;
}

void StopPlayback() {
  std::lock_guard<std::mutex> lock(audioControl);
  playbackRunning = false;
  StopWorker(playbackThread, stopPlayback);
}
}
