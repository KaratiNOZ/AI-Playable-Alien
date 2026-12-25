#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <regex>
#include <sstream>
#include <set>
#include <wincrypt.h>
#include <zstd.h>

enum Result { RES_OK, RES_NO_GAME, RES_NO_SOURCE, RES_RUNNING, RES_ACCESS, RES_FAIL };
enum class Operation { Install, Restore, Verify };
enum Component : unsigned { Behaviour = 1, Levels = 2 };
using Progress = std::function<void(Text, int)>;

struct Report {
  Result code = RES_OK;
  std::wstring details;
  void Add(Result result, std::wstring text) {
    if (code == RES_OK || result == RES_ACCESS) code = result;
    if (!details.empty()) details += L"\r\n\r\n";
    details += text;
  }
};

static std::wstring SystemError(DWORD error, int language) {
  LPWSTR buffer = nullptr;
  static constexpr LANGID langs[] = {0x0409, 0x0419, 0x0c0a, 0x0411, 0x0804, 0x040c};
  auto format = [&](LANGID lang) {
    return FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
        FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, lang, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
  };
  if (!format(langs[language])) format(0);
  std::wstring result = L"[" + std::to_wstring(error) + L"]";
  if (buffer) {
    std::wstring message(buffer);
    while (!message.empty() && iswspace(message.back())) message.pop_back();
    result += L" " + message;
    LocalFree(buffer);
  }
  return result;
}

static bool WriteBytes(const std::wstring& path, const void* data, DWORD size, bool append = false) {
  HANDLE file = CreateFileW(path.c_str(), append ? FILE_APPEND_DATA : GENERIC_WRITE,
      FILE_SHARE_READ, nullptr, append ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  const bool ok = WriteFile(file, data, size, &written, nullptr) && written == size;
  CloseHandle(file);
  return ok;
}

static bool ReadWideReport(const std::wstring& path, std::wstring& report) {
  std::string bytes;
  if (!ReadFileText(path, bytes) || bytes.empty() || bytes.size() % sizeof(wchar_t)) return false;
  report.resize(bytes.size() / sizeof(wchar_t));
  std::memcpy(report.data(), bytes.data(), bytes.size());
  return true;
}

static std::string Utf8(const std::wstring& s) {
  const int size = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
  std::string out(size, '\0');
  if (size) WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), out.data(), size, nullptr, nullptr);
  return out;
}

struct FileEntry {
  std::wstring source, target, original, backup;
  bool level = false;
  std::string stockHash, avatarHash;
  uint64_t deltaSize = 0;
};
namespace fs = std::filesystem;
static constexpr auto kLevels = L"\\DATA\\ENV\\PRODUCTION";
static constexpr auto kAvatarManifest = L"\\data\\avatar-levels.tsv";

static std::string Sha256(const std::wstring& path) {
  std::ifstream stream(fs::path(path), std::ios::binary);
  if (!stream) return {};
  HCRYPTPROV provider = 0;
  if (!CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) return {};
  HCRYPTHASH hash = 0;
  std::string result;
  if (CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash)) {
    std::vector<BYTE> buffer(1024 * 1024);
    bool ok = true;
    do {
      stream.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
      const auto length = DWORD(stream.gcount());
      if (length && !CryptHashData(hash, buffer.data(), length, 0)) { ok = false; break; }
    } while (stream);
    BYTE bytes[32]{};
    DWORD length = sizeof bytes;
    if (ok && stream.eof() && !stream.bad() &&
        CryptGetHashParam(hash, HP_HASHVAL, bytes, &length, 0) && length == sizeof bytes) {
      constexpr char hex[] = "0123456789abcdef";
      for (BYTE byte : bytes) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
      }
    }
    CryptDestroyHash(hash);
  }
  CryptReleaseContext(provider, 0);
  return result;
}

static std::vector<FileEntry> AvatarFiles(const std::wstring& game, Operation operation, Report& report, int language) {
  const auto package = ExeDir();
  const auto manifest = package + kAvatarManifest;
  if (!Exists(manifest)) return {};
  std::string text;
  auto invalid = [&](const std::string& line) {
    report.Add(RES_NO_SOURCE, std::wstring(T(Text::FileOperation, language)) + L"\r\n" + manifest + L"\r\n" + Widen(line));
    return std::vector<FileEntry>{};
  };
  if (!ReadFileText(manifest, text) || text.empty()) return invalid({});
  const std::regex record(
      R"(((?:DLC/)?[A-Za-z0-9_]+)/(WORLD/(?:COMMANDS\.PAK|COLLISION\.BIN|ENVIRONMENT_ANIMATION\.DAT|MORPH_TARGET_DB\.BIN|REDS\.BIN)|RENDERABLE/(?:LEVEL_MODELS\.(?:CST|MTL|PAK)|LEVEL_SHADERS_DX11(?:_BIN|_IDX_REMAP)?\.PAK|LEVEL_TEXTURE_HEADERS\.ALL\.BIN|LEVEL_TEXTURES\.ALL\.PAK|MODELS_LEVEL\.BIN))\t([0-9a-f]{64})\t([0-9a-f]{64})(?:\t([1-9][0-9]{0,9}))?)");
  std::istringstream input(text);
  std::set<std::wstring> seen;
  std::vector<FileEntry> files;
  for (std::string line; std::getline(input, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::smatch entry;
    if (!std::regex_match(line, entry, record)) return invalid(line);
    const auto level = Trim(Widen(entry[1]));
    const auto relative = L"\\" + level + L"\\" + Trim(Widen(entry[2]));
    auto key = relative;
    std::transform(key.begin(), key.end(), key.begin(), [](wchar_t c) { return wchar_t(towupper(c)); });
    if (!seen.insert(key).second) return invalid(line);
    const auto target = game + kLevels + relative;
    const auto backup = target + L".alienmod.bak";
    if (operation == Operation::Restore && !Exists(backup) && !Exists(backup + L".zst")) continue;
    if (entry[1].str().compare(0, 4, "DLC/") == 0) {
      std::error_code error;
      if (fs::status(game + kLevels + L"\\" + level, error).type() == fs::file_type::not_found) continue;
    }
    const uint64_t deltaSize = entry[5].matched ? std::stoull(entry[5]) : 0;
    if (deltaSize > 1024ull * 1024 * 1024) return invalid(line);
    files.push_back({package + kLevels + relative + (deltaSize ? L".zst" : L""),
                     target, {}, backup, true, entry[3], entry[4], deltaSize});
  }
  return files;
}

// The shipped layout mirrors the game's directories. Only COMMANDS.PAK files
// at <level>/WORLD or DLC/<level>/WORLD are accepted as level components.
static std::vector<std::wstring> LevelFiles(const std::wstring& root, const wchar_t* filename) {
  std::vector<std::wstring> files;
  for (const std::wstring& prefix : {std::wstring(), std::wstring(L"\\DLC")}) {
    std::error_code error;
    fs::directory_iterator it(root + prefix, fs::directory_options::skip_permission_denied, error), end;
    for (; it != end && !error; it.increment(error)) {
      std::error_code typeError;
      if (!it->is_directory(typeError) || it->is_symlink(typeError)) continue;
      const std::wstring relative = prefix + L"\\" + it->path().filename().wstring() + L"\\WORLD\\";
      if (Exists(root + relative + filename)) files.push_back(relative);
    }
  }
  std::sort(files.begin(), files.end());
  return files;
}

static std::vector<FileEntry> FilesFor(const std::wstring& game, unsigned components, Operation operation,
                                       Report& report, int language) {
  std::vector<FileEntry> files;
  if (components & Behaviour) {
    const auto source = ExeDir() + kBmlRel;
    const auto target = game + kBmlRel;
    files.push_back({source, target, ExeDir() + L"\\data\\BINARY_BEHAVIOR\\_DIRECTORY_CONTENTS.original.BML",
                     target + L".bak"});
  }
  if (components & Levels) {
    const auto avatars = AvatarFiles(game, operation, report, language);
    files.insert(files.end(), avatars.begin(), avatars.end());
    const std::wstring package = ExeDir() + kLevels, installed = game + kLevels;
    const auto levels = operation == Operation::Restore ? LevelFiles(installed, L"COMMANDS.PAK.alienmod.bak") :
                                                         LevelFiles(package, L"COMMANDS.PAK");
    for (const auto& level : levels) {
      if (operation != Operation::Restore && level.compare(0, 5, L"\\DLC\\") == 0) {
        // An uninstalled DLC contributes no files. If its map directory is
        // present, keep the normal missing-file and backup checks.
        const auto directory = (fs::path(installed + level + L"COMMANDS.PAK")).parent_path().parent_path();
        std::error_code error;
        if (fs::status(directory, error).type() == fs::file_type::not_found) continue;
      }
      const auto target = installed + level + L"COMMANDS.PAK";
      if (std::any_of(avatars.begin(), avatars.end(), [&](const FileEntry& file) {
            return _wcsicmp(file.target.c_str(), target.c_str()) == 0;
          })) continue;
      files.push_back({package + level + L"COMMANDS.PAK", target, {}, target + L".alienmod.bak", true});
    }
  }
  return files;
}

// Generated level files append data and change the table offsets at bytes
// 12–27. Compare the rest against the original before allowing installation.
static bool MatchesPackageBase(const std::wstring& original, const std::wstring& patch) {
  std::string a, b;
  return ReadFileText(original, a) && ReadFileText(patch, b) && a.size() >= 28 && b.size() > a.size() &&
      a.compare(0, 12, b, 0, 12) == 0 && a.compare(28, a.size() - 28, b, 28, a.size() - 28) == 0;
}

static bool MatchesInstalledPackage(const FileEntry& file) {
  // An installed extension of this exact package already contains its changes.
  return SameFile(file.source, file.target) || (file.level && MatchesPackageBase(file.source, file.target));
}

static DWORD ReplaceFileFrom(const std::wstring& source, const std::wstring& target) {
  // Stage next to the target, so a failed copy leaves the existing file intact.
  wchar_t temporary[MAX_PATH]{};
  if (!GetTempFileNameW(Parent(target).c_str(), L"AMO", 0, temporary)) return GetLastError();
  DWORD error = ERROR_SUCCESS;
  if (!CopyFileW(source.c_str(), temporary, FALSE) ||
      !MoveFileExW(temporary, target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    error = GetLastError();
  if (error) DeleteFileW(temporary);
  return error;
}

struct MappedFile {
  HANDLE file = INVALID_HANDLE_VALUE, mapping = nullptr;
  void* bytes = nullptr;
  size_t size = 0;
  ~MappedFile() {
    if (bytes) UnmapViewOfFile(bytes);
    if (mapping) CloseHandle(mapping);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
  }
  DWORD Open(const std::wstring& path, size_t outputSize = 0) {
    const bool output = outputSize != 0;
    file = CreateFileW(path.c_str(), GENERIC_READ | (output ? GENERIC_WRITE : 0), FILE_SHARE_READ,
                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return GetLastError();
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file, &length)) return GetLastError();
    const uint64_t requested = output ? outputSize : length.QuadPart;
    if (!requested || requested > 1024ull * 1024 * 1024) return ERROR_INVALID_DATA;
    size = size_t(requested);
    mapping = CreateFileMappingW(file, nullptr, output ? PAGE_READWRITE : PAGE_READONLY, 0,
                                 output ? DWORD(outputSize) : 0, nullptr);
    if (!mapping) return GetLastError();
    bytes = MapViewOfFile(mapping, output ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, size);
    return bytes ? ERROR_SUCCESS : GetLastError();
  }
};

static DWORD DecodeAvatarDelta(const FileEntry& entry, const std::wstring& temporary) {
  MappedFile base, patch, output;
  if (DWORD error = base.Open(entry.backup)) return error;
  if (DWORD error = patch.Open(entry.source)) return error;
  const auto sizeHint = ZSTD_getFrameContentSize(patch.bytes, patch.size);
  if (!sizeHint || sizeHint > 1024ull * 1024 * 1024 || (entry.deltaSize && sizeHint != entry.deltaSize))
    return ERROR_INVALID_DATA;
  if (DWORD error = output.Open(temporary, size_t(sizeHint))) return error;
  std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> context(ZSTD_createDCtx(), &ZSTD_freeDCtx);
  if (!context) return ERROR_NOT_ENOUGH_MEMORY;
  if (ZSTD_isError(ZSTD_DCtx_refPrefix(context.get(), base.bytes, base.size))) return ERROR_INVALID_DATA;
  const auto size = ZSTD_decompressDCtx(context.get(), output.bytes, output.size, patch.bytes, patch.size);
  if (size != output.size) return ERROR_INVALID_DATA;
  if (!FlushViewOfFile(output.bytes, 0) || !FlushFileBuffers(output.file)) return GetLastError();
  return ERROR_SUCCESS;
}

struct OperationLock {
  HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\AlienModSetupOperation");
  bool held = false;
  ~OperationLock() {
    if (held) ReleaseMutex(mutex);
    if (mutex) CloseHandle(mutex);
  }
};

struct PreviousFile {
  wchar_t temporary[MAX_PATH]{};
  std::wstring target;
  ~PreviousFile() { if (*temporary) DeleteFileW(temporary); }
};

// A reverse patch reconstructs the exact original using the installed file as its dictionary.
static DWORD EncodeUndo(const std::wstring& original, const std::wstring& installed, const std::wstring& path) {
  MappedFile base, input;
  if (DWORD error = base.Open(installed)) return error;
  if (DWORD error = input.Open(original)) return error;
  std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> context(ZSTD_createCCtx(), &ZSTD_freeCCtx);
  if (!context) return ERROR_NOT_ENOUGH_MEMORY;
  auto* ctx = context.get();
  if (ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_compressionLevel, 1)) ||
      ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_windowLog, 30)) ||
      ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_enableLongDistanceMatching, 1)) ||
      ZSTD_isError(ZSTD_CCtx_setPledgedSrcSize(ctx, input.size)) ||
      ZSTD_isError(ZSTD_CCtx_refPrefix(ctx, base.bytes, base.size))) return ERROR_INVALID_DATA;
  std::ofstream out(fs::path(path), std::ios::binary | std::ios::trunc);
  if (!out) return ERROR_ACCESS_DENIED;
  ZSTD_inBuffer in{input.bytes, input.size, 0};
  std::vector<char> buffer(ZSTD_CStreamOutSize());
  size_t remaining;
  do {
    ZSTD_outBuffer chunk{buffer.data(), buffer.size(), 0};
    remaining = ZSTD_compressStream2(ctx, &chunk, &in, ZSTD_e_end);
    if (ZSTD_isError(remaining)) return ERROR_INVALID_DATA;
    if (!out.write(buffer.data(), chunk.pos)) return ERROR_DISK_FULL;
  } while (remaining);
  out.close();
  return out ? ERROR_SUCCESS : ERROR_DISK_FULL;
}

// Compare the reverse patch with the still-live original before replacing it.
// Only the new game file needs disk space for a full-sized output.
static DWORD VerifyUndo(const FileEntry& undo, const std::wstring& original) {
  MappedFile base, patch;
  if (DWORD error = base.Open(undo.backup)) return error;
  if (DWORD error = patch.Open(undo.source)) return error;
  std::ifstream input(fs::path(original), std::ios::binary | std::ios::ate);
  if (!input) return ERROR_ACCESS_DENIED;
  const auto size = ZSTD_getFrameContentSize(patch.bytes, patch.size);
  if (!size || size > 1024ull * 1024 * 1024 || input.tellg() != std::streamoff(size)) return ERROR_INVALID_DATA;
  input.seekg(0);
  std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> context(ZSTD_createDCtx(), &ZSTD_freeDCtx);
  if (!context) return ERROR_NOT_ENOUGH_MEMORY;
  if (ZSTD_isError(ZSTD_DCtx_setParameter(context.get(), ZSTD_d_windowLogMax, 30)) ||
      ZSTD_isError(ZSTD_DCtx_refPrefix(context.get(), base.bytes, base.size))) return ERROR_INVALID_DATA;
  ZSTD_inBuffer compressed{patch.bytes, patch.size, 0};
  std::vector<char> decoded(ZSTD_DStreamOutSize()), expected(decoded.size());
  size_t total = 0;
  for (;;) {
    ZSTD_outBuffer chunk{decoded.data(), decoded.size(), 0};
    const auto remaining = ZSTD_decompressStream(context.get(), &chunk, &compressed);
    if (ZSTD_isError(remaining) || (remaining && !chunk.pos && compressed.pos == compressed.size))
      return ERROR_INVALID_DATA;
    if (!input.read(expected.data(), chunk.pos) || std::memcmp(expected.data(), decoded.data(), chunk.pos))
      return ERROR_CRC;
    total += chunk.pos;
    if (!remaining) break;
  }
  return total == size && compressed.pos == compressed.size ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

static DWORD DecodeChecked(const FileEntry& entry, PreviousFile& output) {
  if (!GetTempFileNameW(Parent(entry.target).c_str(), L"AMD", 0, output.temporary)) return GetLastError();
  if (DWORD error = DecodeAvatarDelta(entry, output.temporary)) return error;
  return Sha256(output.temporary) == entry.avatarHash ? ERROR_SUCCESS : ERROR_CRC;
}

// A scanner may still have the freshly written file open for a few milliseconds.
static DWORD CommitStagedFile(const wchar_t* staged, const std::wstring& target) {
  for (int attempt = 0; ; ++attempt) {
    if (MoveFileExW(staged, target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
      return ERROR_SUCCESS;
    const DWORD error = GetLastError();
    if (attempt >= 5 || (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED)) return error;
    Sleep(25u << attempt);
  }
}

static DWORD ReplaceChecked(const FileEntry& entry) {
  PreviousFile output;
  if (DWORD error = DecodeChecked(entry, output)) return error;
  return CommitStagedFile(output.temporary, entry.target);
}

struct Change : PreviousFile {
  FileEntry undo;
  std::wstring originalBackup;
};

static DWORD SaveUndo(const FileEntry& file, const std::wstring& original, const std::wstring& installed,
                      bool restore, Change& change) {
  const auto compact = file.backup + L".zst";
  if (!GetTempFileNameW(Parent(file.target).c_str(), L"AMU", 0, change.temporary)) return GetLastError();
  if (DWORD error = EncodeUndo(original, installed, change.temporary)) return error;
  auto& undo = change.undo;
  undo.target = file.target;
  undo.source = change.temporary;
  undo.backup = installed;
  undo.avatarHash = restore ? file.avatarHash : file.stockHash;
  if (DWORD error = VerifyUndo(undo, original)) return error;
  undo.backup = file.target;
  if (!restore) {
    if (DWORD error = CommitStagedFile(change.temporary, compact)) return error;
    change.temporary[0] = 0;
    undo.source = compact;
  }
  return ERROR_SUCCESS;
}

static DWORD ReplaceCompact(const FileEntry& file, bool restore, Change& change) {
  const auto compact = file.backup + L".zst";
  FileEntry next = file;
  next.backup = file.target;
  if (restore) {
    next.source = compact;
    next.avatarHash = file.stockHash;
    next.deltaSize = 0;
  }
  PreviousFile output;
  if (restore || file.deltaSize) {
    if (DWORD error = DecodeChecked(next, output)) return error;
  } else {
    if (!GetTempFileNameW(Parent(file.target).c_str(), L"AMD", 0, output.temporary) ||
        !CopyFileW(file.source.c_str(), output.temporary, FALSE)) return GetLastError();
    if (Sha256(output.temporary) != file.avatarHash) return ERROR_CRC;
  }
  if (DWORD error = SaveUndo(file, file.target, output.temporary, restore, change)) return error;
  return CommitStagedFile(output.temporary, file.target);
}

static Report Perform(const std::wstring& game, Operation operation, unsigned components, int language,
                      const Progress& progress = [](Text, int) {}) {
  auto text = [&](Text key) { return std::wstring(T(key, language)); };
  Report report;
  if (!IsGameDir(game)) {
    report.Add(RES_NO_GAME, text(Text::MissingGame) + L"\r\n" + game + L"\\AI.exe\r\n" + game + kBmlRel);
    return report;
  }
  if (operation != Operation::Verify && GameRunning()) {
    report.Add(RES_RUNNING, text(Text::Running) + L"\r\n" + game + L"\\AI.exe");
    return report;
  }
  const bool restore = operation == Operation::Restore;
  const bool verify = operation == Operation::Verify;
  OperationLock lock;
  if (!lock.mutex) {
    const DWORD error = GetLastError();
    report.Add(RES_FAIL, text(Text::FileOperation) + L"\r\n" + game + L"\r\n" + SystemError(error, language));
    return report;
  }
  const DWORD acquired = WaitForSingleObject(lock.mutex, 0);
  if (acquired != WAIT_OBJECT_0 && acquired != WAIT_ABANDONED) {
    const DWORD error = acquired == WAIT_TIMEOUT ? ERROR_BUSY : GetLastError();
    report.Add(RES_FAIL, text(Text::FileOperation) + L"\r\n" + game + L"\r\n" + SystemError(error, language));
    return report;
  }
  lock.held = true;
  const auto files = FilesFor(game, components, operation, report, language);
  if (report.code != RES_OK) return report;
  if (files.empty()) {
    report.Add(RES_NO_SOURCE, text(Text::MissingLevels) + L"\r\n" + ExeDir() + kLevels);
    return report;
  }
  if (!restore) {
    for (const auto* binary : {L"\\AlienModUI.dll", L"\\AlienInjectorUI.exe"}) {
      const auto path = ExeDir() + binary;
      if (!Exists(path)) report.Add(RES_NO_SOURCE, text(Text::FileMissing) + L"\r\n" + path);
    }
  }
  std::vector<bool> installed(files.size());
  std::vector<bool> refreshBackup(files.size()), compact(files.size()), migrate(files.size());
  for (size_t i = 0; i < files.size(); ++i) {
    const auto& file = files[i];
    if (verify) progress(Text::Checking, int(i * 95 / files.size()));
    if (!file.avatarHash.empty()) {
      const auto targetHash = Sha256(file.target);
      installed[i] = targetHash == (restore ? file.stockHash : file.avatarHash);
      if (!restore && (file.deltaSize ? !Exists(file.source) : Sha256(file.source) != file.avatarHash))
        report.Add(RES_NO_SOURCE, text(Text::Mismatch) + L"\r\n" + file.source);
      if (verify) {
        if (!installed[i]) report.Add(RES_FAIL, text(Text::Mismatch) + L"\r\n" + file.target);
      } else if (!restore && installed[i]) {
        migrate[i] = Exists(file.backup) && Sha256(file.backup) == file.stockHash;
      } else {
        const bool commands = fs::path(file.target).filename() == L"COMMANDS.PAK";
        const bool backedUp = Exists(file.backup);
        const bool validBackup = backedUp && (Sha256(file.backup) == file.stockHash ||
                                              (!file.deltaSize && commands && MatchesPackageBase(file.backup, file.source)));
        const bool stock = targetHash == file.stockHash ||
                           (!file.deltaSize && commands && MatchesPackageBase(file.target, file.source));
        const bool undoAvailable = Exists(file.backup + L".zst");
        if (restore && targetHash == file.stockHash) {
          continue;
        }
        compact[i] = restore ? (undoAvailable && targetHash == file.avatarHash && !backedUp)
                             : (targetHash == file.stockHash && (!backedUp || validBackup));
        migrate[i] = !restore && compact[i] && backedUp && Sha256(file.backup) == file.stockHash;
        if (restore && !validBackup && !compact[i]) {
          report.Add(RES_FAIL, text(Text::NoBackup) + L"\r\n" + file.target);
          continue;
        }
        const bool previousCommands = commands && validBackup &&
                                      (SameFile(file.backup, file.target) || MatchesPackageBase(file.backup, file.target));
        refreshBackup[i] = !restore && file.deltaSize && stock && backedUp && !validBackup;
        if ((!stock && !(restore && targetHash == file.avatarHash) && !previousCommands) ||
            (backedUp && !validBackup && !refreshBackup[i]))
          report.Add(RES_FAIL, text(Text::NoBackup) + L"\r\n" + file.target + L"\r\n" + file.backup);
      }
      continue;
    }
    if (!restore && !Exists(file.source)) report.Add(RES_NO_SOURCE, text(Text::FileMissing) + L"\r\n" + file.source);
    if (!Exists(file.target)) report.Add(RES_FAIL, text(Text::FileMissing) + L"\r\n" + file.target);
    if (restore && !Exists(file.backup) && !Exists(file.original))
      report.Add(RES_FAIL, text(Text::NoBackup) + L"\r\n" + file.backup + L"\r\n" + file.original);
    if (restore && file.level && Exists(file.target) && !SameFile(file.backup, file.target) &&
        !MatchesPackageBase(file.backup, file.target))
      report.Add(RES_FAIL, text(Text::NoBackup) + L"\r\n" + file.backup + L"\r\n" + file.target);
    if (!restore && Exists(file.source) && Exists(file.target)) installed[i] = MatchesInstalledPackage(file);
    if (!restore && !verify && file.level && !installed[i] && Exists(file.source) && Exists(file.target)) {
      const bool backedUp = Exists(file.backup);
      const bool stock = MatchesPackageBase(file.target, file.source);
      const bool usableBackup = backedUp && MatchesPackageBase(file.backup, file.source);
      if ((!stock && !usableBackup) || (backedUp && !usableBackup) ||
          (!stock && !MatchesPackageBase(file.backup, file.target)))
        report.Add(RES_FAIL, text(Text::NoBackup) + L"\r\n" + file.target + L"\r\n" +
            file.source + L"\r\n" + file.backup);
    }
  }
  if (report.code != RES_OK) return report;

  auto reportCopy = [&](DWORD error, const std::wstring& source, const std::wstring& target) {
    if (!error) return true;
    report.Add(error == ERROR_ACCESS_DENIED || error == ERROR_PRIVILEGE_NOT_HELD ? RES_ACCESS : RES_FAIL,
        text(Text::FileOperation) + L"\r\n" + source + L"\r\n→ " + target +
        L"\r\n" + SystemError(error, language));
    return false;
  };
  auto copy = [&](const std::wstring& source, const std::wstring& target) {
    return reportCopy(ReplaceFileFrom(source, target), source, target);
  };

  if (!restore && !verify) {
    progress(Text::Backup, 8);
    for (size_t i = 0; i < files.size(); ++i) {
      const auto& file = files[i];
      if (compact[i]) continue;
      if (refreshBackup[i]) {
        // Steam has already restored the exact stock file. Keep the stale backup
        // in a separate file before using the verified original as the new base.
        PreviousFile stale;
        if (!GetTempFileNameW(Parent(file.backup).c_str(), L"AMB", 0, stale.temporary)) {
          reportCopy(GetLastError(), file.backup, Parent(file.backup));
          return report;
        }
        if (!copy(file.backup, stale.temporary) || !copy(file.target, file.backup)) return report;
        stale.temporary[0] = L'\0';
        continue;
      }
      if (!installed[i] && !Exists(file.backup)) {
        const auto& original = Exists(file.original) && !SameFile(file.target, file.original) ? file.original : file.target;
        if (!copy(original, file.backup)) return report;
      }
    }
  }
  const Text phase = verify ? Text::Checking : restore ? Text::Restoring : Text::Writing;
  std::vector<std::unique_ptr<Change>> changes;
  changes.reserve(files.size());
  auto rollback = [&] {
    for (auto i = changes.rbegin(); i != changes.rend(); ++i) {
      auto& previous = **i;
      if (!previous.originalBackup.empty()) {
        reportCopy(CommitStagedFile(previous.originalBackup.c_str(), previous.target),
                   previous.originalBackup, previous.target);
        continue;
      }
      if (!previous.undo.source.empty()) {
        if (DWORD error = ReplaceChecked(previous.undo)) {
          reportCopy(error, previous.undo.source, previous.target);
          previous.temporary[0] = 0;
        }
        continue;
      }
      if (!MoveFileExW(previous.temporary, previous.target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD error = GetLastError();
        // Keep the previous file available if Windows refuses to replace it.
        report.Add(RES_FAIL, text(Text::FileOperation) + L"\r\n" + previous.temporary +
            L"\r\n→ " + previous.target + L"\r\n" + SystemError(error, language));
        report.code = RES_FAIL;
        (*i)->temporary[0] = L'\0';
      }
    }
  };
  for (size_t i = 0; i < files.size(); ++i) {
    if (!verify) progress(phase, 20 + int(i * 65 / files.size()));
    const auto& file = files[i];
    if (installed[i]) {
      if (migrate[i]) {
        Change converted;
        if (!reportCopy(SaveUndo(file, file.backup, file.target, false, converted), file.backup, file.target)) {
          rollback();
          return report;
        }
      }
      continue;
    }
    if (compact[i]) {
      auto change = std::make_unique<Change>();
      change->target = file.target;
      const auto source = restore ? file.backup + L".zst" : file.source;
      if (!reportCopy(ReplaceCompact(file, restore, *change), source, file.target)) {
        rollback();
        return report;
      }
      changes.push_back(std::move(change));
      continue;
    }
    const auto& source = restore ? (Exists(file.backup) ? file.backup : file.original) : file.source;
    const bool delta = !restore && file.deltaSize;
    if (!delta && SameFile(source, file.target)) continue;
    if (!verify) {
      auto previous = std::make_unique<Change>();
      previous->target = file.target;
      PreviousFile decoded;
      if (delta && !reportCopy(DecodeChecked(file, decoded), source, file.target)) {
        rollback();
        return report;
      }
      const std::wstring replacement = delta ? decoded.temporary : source;
      if (!restore && SameFile(file.backup, file.target)) {
        previous->originalBackup = file.backup;
      } else {
        // An older mod or an uninstall needs the current version for rollback.
        // Keep only its differences from the replacement, even on non-NTFS volumes.
        auto current = file;
        current.avatarHash = Sha256(file.target);
        if (current.avatarHash.empty() ||
            !reportCopy(SaveUndo(current, file.target, replacement, true, *previous), file.target, replacement)) {
          if (current.avatarHash.empty()) reportCopy(ERROR_READ_FAULT, file.target, replacement);
          rollback();
          return report;
        }
      }
      const DWORD error = delta ? CommitStagedFile(decoded.temporary, file.target)
                                : ReplaceFileFrom(source, file.target);
      if (!reportCopy(error, source, file.target)) {
        rollback();
        return report;
      }
      changes.push_back(std::move(previous));
      if (delta || SameFile(source, file.target)) continue;
    }
    report.Add(RES_FAIL, text(Text::Mismatch) + L"\r\n" + source + L"\r\n" + file.target);
    if (!verify) {
      rollback();
      return report;
    }
  }
  // Only retire known backups after the whole operation succeeded. A failed
  // cleanup leaves the full backup usable on the next run.
  for (size_t i = 0; i < files.size(); ++i) {
    const auto& file = files[i];
    if (restore && compact[i]) DeleteFileW((file.backup + L".zst").c_str());
    if (migrate[i] && Exists(file.backup + L".zst") && Sha256(file.backup) == file.stockHash)
      DeleteFileW(file.backup.c_str());
  }
  progress(Text::Checking, 95);
  return report;
}
