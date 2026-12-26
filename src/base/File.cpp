#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <array>
#include <atomic>
#include <stdexcept>
#include <string_view>
#include <cydaw/base/File.h>
#include <cydaw/base/PathTrust.h>
#include <cydaw/base/Platform.h>
#include <cydaw/base/TextEncoding.h>
#include <random>
#if defined(_WIN32)
#define NOMINMAX
// clang-format off
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
// clang-format on
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <cydaw/base/Process.h>
#endif
#endif
namespace cydaw::base {
namespace {
#if defined(_WIN32)
// Refuses each item Windows would delete for good rather than recycle: one on
// a network share or a drive without a recycle bin, one too large for it.
class RecycleOnly final : public IFileOperationProgressSink {
public:
  IFACEMETHODIMP QueryInterface(REFIID id, void **out) override {
    if (id != IID_IUnknown && id != __uuidof(IFileOperationProgressSink)) {
      *out = nullptr;
      return E_NOINTERFACE;
    }
    *out = static_cast<IFileOperationProgressSink *>(this);
    return S_OK;
  }
  // (On the stack of the one operation it watches.)
  IFACEMETHODIMP_(ULONG) AddRef() override { return 2; }
  IFACEMETHODIMP_(ULONG) Release() override { return 1; }
  IFACEMETHODIMP PreDeleteItem(DWORD flags, IShellItem *) override {
    return (flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) != 0 ? S_OK : E_ABORT;
  }
  IFACEMETHODIMP PostDeleteItem(DWORD, IShellItem *, HRESULT result, IShellItem *) override {
    if (FAILED(result))
      failed = true;
    return S_OK;
  }
  IFACEMETHODIMP StartOperations() override { return S_OK; }
  IFACEMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
  IFACEMETHODIMP PreRenameItem(DWORD, IShellItem *, LPCWSTR) override { return S_OK; }
  IFACEMETHODIMP PostRenameItem(DWORD, IShellItem *, LPCWSTR, HRESULT, IShellItem *) override { return S_OK; }
  IFACEMETHODIMP PreMoveItem(DWORD, IShellItem *, IShellItem *, LPCWSTR) override { return S_OK; }
  IFACEMETHODIMP PostMoveItem(DWORD, IShellItem *, IShellItem *, LPCWSTR, HRESULT, IShellItem *) override { return S_OK; }
  IFACEMETHODIMP PreCopyItem(DWORD, IShellItem *, IShellItem *, LPCWSTR) override { return S_OK; }
  IFACEMETHODIMP PostCopyItem(DWORD, IShellItem *, IShellItem *, LPCWSTR, HRESULT, IShellItem *) override { return S_OK; }
  IFACEMETHODIMP PreNewItem(DWORD, IShellItem *, LPCWSTR) override { return S_OK; }
  IFACEMETHODIMP PostNewItem(DWORD, IShellItem *, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem *) override { return S_OK; }
  IFACEMETHODIMP UpdateProgress(UINT, UINT) override { return S_OK; }
  IFACEMETHODIMP ResetTimer() override { return S_OK; }
  IFACEMETHODIMP PauseTimer() override { return S_OK; }
  IFACEMETHODIMP ResumeTimer() override { return S_OK; }
  bool failed{};
};
#endif
#if defined(__linux__)
bool openOnDesktop(const File& file) {
  const auto path=file.getFullPathName().toStdString();
  const auto child=fork();
  if(child==0) {
    const auto grandchild=fork();
    if(grandchild<0)_exit(1);
    if(grandchild>0)_exit(0);
    setsid();execlp("xdg-open","xdg-open",path.c_str(),static_cast<char*>(nullptr));_exit(127);
  }
  if(child<0)return false;
  int status{};return waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0;
}
#endif
Text textPath(const std::filesystem::path &p) {
  auto s = p.u8string();
  return Text::fromUTF8(reinterpret_cast<const char *>(s.data()),
                        int(s.size()));
}
bool wildcard(std::string_view p, std::string_view s) {
  std::size_t i = 0, j = 0, star = std::string_view::npos, match = 0;
  while (j < s.size()) {
    if (i < p.size() && (p[i] == '?' || std::tolower(uint8(p[i])) ==
                                            std::tolower(uint8(s[j])))) {
      ++i;
      ++j;
    } else if (i < p.size() && p[i] == '*') {
      star = i++;
      match = j;
    } else if (star != std::string_view::npos) {
      i = star + 1;
      j = ++match;
    } else
      return false;
  }
  while (i < p.size() && p[i] == '*')
    ++i;
  return i == p.size();
}
} // namespace
Text File::getFullPathName() const {
  if (path_.empty())
    return {};
  std::error_code e;
  auto p = std::filesystem::absolute(path_, e);
  return textPath((e ? path_ : p).lexically_normal());
}
Text File::getFileName() const { return textPath(path_.filename()); }
Text File::getFileNameWithoutExtension() const {
  return textPath(path_.stem());
}
Text File::getFileExtension() const { return textPath(path_.extension()); }
std::filesystem::path File::pathFrom(const Text &name) {
  try {
    return std::filesystem::u8path(name.toStdString());
  } catch (const std::system_error &) {
    return std::filesystem::u8path(asUtf8(name).toStdString());
  }
}
File File::withFileExtension(const Text &ext) const {
  auto p = path_;
  p.replace_extension(pathFrom(
      ext.isEmpty() || ext.startsWithChar('.') ? ext : "." + ext));
  return File(p);
}
File File::withAddedExtension(const Text &ext) const {
  const auto wanted = ext.isEmpty() || ext.startsWithChar('.') ? ext : "." + ext;
  const auto name = getFileName();
  if (name.isEmpty() || wanted.isEmpty() || name.endsWithIgnoreCase(wanted))
    return *this;
  return getSiblingFile(name + wanted);
}
bool File::exists() const {
  std::error_code e;
  return !path_.empty() && !path_trust::isRefused(path_) && std::filesystem::exists(path_, e);
}
bool File::existsAsFile() const {
  std::error_code e;
  return !path_trust::isRefused(path_) && std::filesystem::is_regular_file(path_, e);
}
bool File::isDirectory() const {
  std::error_code e;
  return !path_trust::isRefused(path_) && std::filesystem::is_directory(path_, e);
}
int64 File::getSize() const {
  if (path_trust::isRefused(path_))
    return 0;
  std::error_code e;
  auto n = std::filesystem::file_size(path_, e);
  return e ? 0 : int64(n);
}
bool File::hasFileExtension(const Text &extensions) const {
  auto ext = getFileExtension().trimStart().toLowerCase();
  for (auto &s : TextList::fromTokens(extensions, ";,|", {}))
    if (ext == (s.startsWithChar('.') ? s : "." + s).toLowerCase())
      return true;
  return false;
}
bool File::isHidden() const {
#if defined(_WIN32)
  auto a = GetFileAttributesW(path_.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_HIDDEN);
#else
  return getFileName().startsWithChar('.');
#endif
}
bool File::isAChildOf(const File &other) const {
  std::error_code e;
  auto child = std::filesystem::weakly_canonical(path_, e);
  if (e)
    return false;
  auto parent = std::filesystem::weakly_canonical(other.path_, e);
  if (e)
    return false;
  auto c = child.begin(), p = parent.begin();
  for (; p != parent.end(); ++p, ++c)
    if (c == child.end() || *p != *c)
      return false;
  return c != child.end();
}
Text File::getRelativePathFrom(const File &f) const {
  std::error_code e;
  auto p = std::filesystem::relative(path_, f.path_, e);
  return e || p.empty() ? getFullPathName() : textPath(p);
}
Time File::getLastModificationTime() const {
#if defined(_WIN32)
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (!GetFileAttributesExW(path_.c_str(), GetFileExInfoStandard, &data))
    return {};
  ULARGE_INTEGER ticks;
  ticks.HighPart = data.ftLastWriteTime.dwHighDateTime;
  ticks.LowPart = data.ftLastWriteTime.dwLowDateTime;
  return Time(int64((ticks.QuadPart - 116444736000000000ull) / 10000));
#else
  std::error_code e;
  auto t = std::filesystem::last_write_time(path_, e);
  return e ? Time{}
           : Time(std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::file_clock::to_sys(t).time_since_epoch())
                      .count());
#endif
}
bool File::hasWriteAccess() const {
  if (!exists())
    return getParentDirectory().isDirectory() &&
           getParentDirectory().hasWriteAccess();
  std::error_code e;
  auto p = std::filesystem::status(path_, e).permissions();
  return !e && (p & (std::filesystem::perms::owner_write |
                     std::filesystem::perms::group_write |
                     std::filesystem::perms::others_write)) !=
                   std::filesystem::perms::none;
}
Result File::createDirectory() const {
  std::error_code e;
  std::filesystem::create_directories(path_, e);
  return e ? Result::fail(e.message()) : Result::ok();
}
bool File::create() const {
  if (existsAsFile())
    return true;
  std::ofstream f(path_, std::ios::binary);
  return bool(f);
}
bool File::deleteFile() const {
  std::error_code e;
  if (!exists())
    return true;
  return std::filesystem::remove(path_, e) && !e;
}
bool File::deleteRecursively(bool) const {
  std::error_code e;
  auto p = std::filesystem::absolute(path_, e).lexically_normal();
  if (e || path_.empty() || p == p.root_path())
    return false;
  std::filesystem::remove_all(p, e);
  return !e;
}
bool File::moveFileTo(const File &to) const {
#if defined(_WIN32)
  return MoveFileExW(path_.c_str(), to.path_.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
  std::error_code e;
  std::filesystem::rename(path_, to.path_, e);
  return !e;
#endif
}
bool File::moveToNewFile(const File &to) const {
#if defined(_WIN32)
  return MoveFileExW(path_.c_str(), to.path_.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
#else
  // Atomic no-replace publication on the same filesystem.
  std::error_code error;
  std::filesystem::create_hard_link(path_, to.path_, error);
  if (error)
    return false;
  std::filesystem::remove(path_, error);
  return true;
#endif
}
bool File::copyFileTo(const File &to) const {
  std::error_code e;
  std::filesystem::copy_file(
      path_, to.path_, std::filesystem::copy_options::overwrite_existing, e);
  return !e;
}
bool File::copyDirectoryTo(const File &to) const {
  std::error_code e;
  std::filesystem::copy(path_, to.path_,
                        std::filesystem::copy_options::recursive |
                            std::filesystem::copy_options::overwrite_existing,
                        e);
  return !e;
}
bool File::flushToDisk() const {
#if defined(_WIN32)
  const auto handle =
      CreateFileW(path_.c_str(), GENERIC_WRITE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE)
    return false;
  const auto flushed = FlushFileBuffers(handle) != 0;
  return CloseHandle(handle) != 0 && flushed;
#else
  const auto handle = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
  if (handle < 0)
    return false;
  // Some file systems have no fsync: nothing more can be asked of them.
  const auto flushed = ::fsync(handle) == 0 || errno == EINVAL ||
                       errno == ENOTSUP;
  return ::close(handle) == 0 && flushed;
#endif
}
bool File::replaceFileIn(const File &to) const {
#if defined(_WIN32)
  // An antivirus or an indexer may hold the old file for a moment.
  for (int attempt = 0;; ++attempt) {
    if (moveFileTo(to))
      return true;
    const auto error = GetLastError();
    if (attempt >= 12 ||
        (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED &&
         error != ERROR_LOCK_VIOLATION))
      return false;
    Sleep(DWORD(10 + 5 * attempt));
  }
#else
  struct stat before {};
  if (::stat(to.path_.c_str(), &before) == 0)
    (void)::chmod(path_.c_str(), before.st_mode & 07777);
  if (!moveFileTo(to))
    return false;
  // The new name itself reaches the disk with its folder.
  (void)to.getParentDirectory().flushToDisk();
  return true;
#endif
}
bool File::replaceWithText(const Text &text, bool unicode, bool header,
                           const char *newlines) const {
  MemoryOutputStream bytes;
  return bytes.writeText(text, unicode, header, newlines) &&
         replaceWithData(bytes.getData(), bytes.getDataSize());
}
// Its own name for each write of each process, two threads at once included.
TemporaryFile::TemporaryFile(const File &target) : target_(target) {
  static std::atomic<unsigned> serial{};
#if defined(_WIN32)
  const auto process = Text(int64(GetCurrentProcessId()));
#else
  const auto process = Text(int64(::getpid()));
#endif
  temporary_ = target.getParentDirectory().getNonexistentChildFile(
      ".cydaw-save-" + process + "-" + Text(int64(++serial)), ".tmp", false);
}
bool File::appendText(const Text &text, bool unicode, bool header,
                      const char *newlines) const {
  FileOutputStream out(*this);
  return out.openedOk() && out.writeText(text, unicode, header, newlines);
}
// Written beside, flushed, then put in the old file's place: whatever fails (a
// full disk, a crash, a power cut), one complete file or the other is there.
bool File::replaceWithData(const void *data, std::size_t n) const {
  std::error_code e;
  if (path_.empty())
    return false;
  // A link keeps its place: the file it names is the one replaced.
  if (std::filesystem::is_symlink(path_, e)) {
    const auto real = std::filesystem::weakly_canonical(path_, e);
    return !e && real != path_ && !std::filesystem::is_symlink(real, e) &&
           File(real).replaceWithData(data, n);
  }
  // Neither a folder nor a device has an old content to keep.
  if (exists() && !existsAsFile())
    return false;
  if (existsAsFile() && !hasWriteAccess())
    return false;
  const TemporaryFile temporary(*this);
  {
    std::ofstream f(temporary.getFile().path_,
                    std::ios::binary | std::ios::trunc);
    if (n > 0)
      f.write(static_cast<const char *>(data), std::streamsize(n));
    // The close is what tells the last bytes did not fit.
    f.close();
    if (!f)
      return false;
  }
  return temporary.getFile().getSize() == int64(n) &&
         temporary.overwriteTargetFileWithTemporary();
}
Text File::loadFileAsString() const {
  FileInputStream in(*this);
  return in.openedOk() ? in.readEntireStreamAsString() : Text{};
}
bool File::loadFileAsData(MemoryBlock &b) const {
  FileInputStream in(*this);
  if (!in.openedOk())
    return false;
  MemoryBlock next;
  in.readIntoMemoryBlock(next);
  if (int64(next.getSize()) != in.getTotalLength())
    return false;
  b.swapWith(next);
  return true;
}
std::unique_ptr<FileInputStream> File::createInputStream() const {
  auto p = std::make_unique<FileInputStream>(*this);
  return p->openedOk() ? std::move(p) : nullptr;
}
std::unique_ptr<FileOutputStream>
File::createOutputStream(std::size_t b) const {
  auto p = std::make_unique<FileOutputStream>(*this, b);
  return p->openedOk() ? std::move(p) : nullptr;
}
int File::findChildFiles(Array<File> &out, int what, bool recursive,
                         const Text &mask) const {
  int before = out.size();
  auto patterns = TextList::fromTokens(mask, ";,", {});
  auto matches = [&](const Text &name) {
    return std::any_of(
        patterns.begin(), patterns.end(), [&](const Text &pattern) {
          return wildcard(pattern.trim().toStdString(), name.toStdString());
        });
  };
  auto add = [&](const auto &entry) {
    File f(entry.path());
    if ((what & ignoreHiddenFiles) && f.isHidden())
      return;
    if ((f.isDirectory() ? (what & findDirectories) : (what & findFiles)) &&
        matches(f.getFileName()))
      out.add(std::move(f));
  };
  std::error_code e;
  if (recursive) {
    std::filesystem::recursive_directory_iterator i(
        path_, std::filesystem::directory_options::skip_permission_denied, e),
        end;
    for (; !e && i != end; i.increment(e))
      add(*i);
  } else {
    std::filesystem::directory_iterator i(
        path_, std::filesystem::directory_options::skip_permission_denied, e),
        end;
    for (; !e && i != end; i.increment(e))
      add(*i);
  }
  return out.size() - before;
}
Array<File> File::findChildFiles(int what, bool recursive,
                                 const Text &mask) const {
  Array<File> out;
  findChildFiles(out, what, recursive, mask);
  return out;
}
File File::getNonexistentChildFile(const Text &prefix, const Text &suffix,
                                   bool brackets) const {
  auto f = getChildFile(prefix + suffix);
  for (int n = 2; f.exists(); ++n)
    f = getChildFile(prefix + (brackets ? " (" : "-") + Text(n) +
                     (brackets ? ")" : "") + suffix);
  return f;
}
struct RangedDirectoryIterator::Cursor {
  std::filesystem::directory_iterator flat;
  std::filesystem::recursive_directory_iterator tree;
  TextList patterns;
  Entry current;
  bool recursive{}, ended{};
  int flags{};
  Cursor(const File &root, bool recurse, const Text &mask, int what)
      : patterns(TextList::fromTokens(mask, ";,", {})), recursive(recurse),
        flags(what) {
    std::error_code error;
    auto options = std::filesystem::directory_options::skip_permission_denied;
    if (recursive)
      tree = std::filesystem::recursive_directory_iterator(root.path(), options,
                                                           error);
    else
      flat = std::filesystem::directory_iterator(root.path(), options, error);
    ended = bool(error);
    seek(false);
  }
  void seek(bool advance) {
    if (ended)
      return;
    std::error_code error;
    auto increment = [&] {
      if (recursive)
        tree.increment(error);
      else
        flat.increment(error);
    };
    if (advance)
      increment();
    for (;;) {
      if (error ||
          (recursive ? tree == std::filesystem::recursive_directory_iterator{}
                     : flat == std::filesystem::directory_iterator{})) {
        ended = true;
        return;
      }
      current.file = File(recursive ? tree->path() : flat->path());
      const auto &file = current.file;
      if (!((flags & File::ignoreHiddenFiles) && file.isHidden()) &&
          (file.isDirectory() ? (flags & File::findDirectories)
                              : (flags & File::findFiles)) &&
          std::any_of(patterns.begin(), patterns.end(), [&](const Text &mask) {
            return wildcard(mask.trim().toStdString(),
                            file.getFileName().toStdString());
          }))
        return;
      increment();
    }
  }
};
RangedDirectoryIterator::Iterator::Iterator(std::shared_ptr<Cursor> cursor)
    : cursor_(std::move(cursor)) {}
const RangedDirectoryIterator::Entry &
RangedDirectoryIterator::Iterator::operator*() const {
  return cursor_->current;
}
RangedDirectoryIterator::Iterator &
RangedDirectoryIterator::Iterator::operator++() {
  cursor_->seek(true);
  return *this;
}
bool RangedDirectoryIterator::Iterator::operator!=(End) const {
  return cursor_ && !cursor_->ended;
}
RangedDirectoryIterator::Iterator RangedDirectoryIterator::begin() const {
  return Iterator(
      std::make_shared<Cursor>(root_, recursive_, wildcard_, flags_));
}

Text SystemStats::getEnvironmentVariable(const Text &key,
                                         const Text &fallback) {
#if defined(_WIN32)
  const auto name = key.toWideString();
  SetLastError(ERROR_SUCCESS);
  auto required = GetEnvironmentVariableW(name.c_str(), nullptr, 0);
  if (!required)
    return GetLastError() == ERROR_ENVVAR_NOT_FOUND ? fallback : Text{};
  for (int attempt = 0; attempt < 3; ++attempt) {
    std::wstring value(required, L'\0');
    auto count = GetEnvironmentVariableW(name.c_str(), value.data(), required);
    if (!count)
      return GetLastError() == ERROR_ENVVAR_NOT_FOUND ? fallback : Text{};
    if (count < required) {
      value.resize(count);
      return Text(value.c_str());
    }
    required = count;
  }
  return fallback;
#else
  auto *value = std::getenv(key.toRawUTF8());
  return value ? Text::fromUTF8(value) : fallback;
#endif
}
Text SystemStats::getOperatingSystemName() {
#if defined(_WIN32)
  return "Windows";
#elif defined(__APPLE__)
  return "macOS";
#else
  return "Linux";
#endif
}
File File::getPortableRoot() {
  static const File portable = [] {
    const auto root = getSpecialLocation(currentExecutableFile).getParentDirectory();
    const auto metadata = root.getChildFile("_cyinstall/portable.json");
    if (!metadata.existsAsFile()) return File{};
    const auto marker = JSON::parse(metadata);
    // Exported plugins may run inside another application's portable host.
    const auto executable = getSpecialLocation(currentExecutableFile).getFileName();
    if (marker.getProperty("app_id", {}).toString() != "mrmybal.cydaw"
        && executable != "CyDAW 2.exe" && executable != "CyDaw") return File{};
    const auto record = JSON::parse(root.getChildFile("_cyinstall/app-install.json"));
    if (int(marker.getProperty("portable_format", 0)) != 1
        || marker.getProperty("app_id", {}).toString() != "mrmybal.cydaw"
        || record.getProperty("app_id", {}).toString() != "mrmybal.cydaw"
        || !bool(record.getProperty("portable", false))
        || record.getProperty("install_dir", {}).toString() != ".")
      throw std::runtime_error("Invalid CyDaw portable metadata; restore the complete portable archive.");
    std::error_code error;
    const auto boundary = std::filesystem::weakly_canonical(root.path(), error);
    if (error) throw std::runtime_error("Cannot resolve the portable application directory.");
    for (const auto* name : {"UserData/config", "UserData/data", "UserData/cache", "UserData/logs", "UserData/Documents"}) {
      const auto destination = std::filesystem::weakly_canonical(root.getChildFile(name).path(), error);
      if (error || std::mismatch(boundary.begin(), boundary.end(), destination.begin(), destination.end()).first != boundary.end())
        throw std::runtime_error("Portable user storage must stay inside this copy, without external symbolic links.");
    }
    return root;
  }();
  return portable;
}
File File::getSpecialLocation(SpecialLocationType kind) {
  if (kind == userApplicationDataDirectory || kind == windowsLocalAppData || kind == userDocumentsDirectory) {
    if (const auto portable = getPortableRoot(); portable != File{}) {
      if (kind == userApplicationDataDirectory) return portable.getChildFile("UserData/config");
      if (kind == windowsLocalAppData) return portable.getChildFile("UserData/data");
      return portable.getChildFile("UserData/Documents");
    }
  }
  auto env = [](const char *key) {
    return SystemStats::getEnvironmentVariable(key);
  };
  File home(env(
#if defined(_WIN32)
      "USERPROFILE"
#else
      "HOME"
#endif
      ));

#if defined(_WIN32)
  const auto known = [](REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    File result;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path)) && path) {
      result = File(std::filesystem::path(path));
      CoTaskMemFree(path);
    }
    return result;
  };
  if (kind == windowsProgramFilesCommon)
    return known(FOLDERID_ProgramFilesCommon);
  if (kind == globalApplicationsDirectory)
    return known(FOLDERID_ProgramFiles);
  const auto actualHome = known(FOLDERID_Profile);
  if (actualHome.getFullPathName().equalsIgnoreCase(home.getFullPathName())) {
    if (kind == userDocumentsDirectory)
      return known(FOLDERID_Documents);
    if (kind == userDesktopDirectory)
      return known(FOLDERID_Desktop);
    if (kind == userMusicDirectory)
      return known(FOLDERID_Music);
  }
#endif
  switch (kind) {
  case userHomeDirectory:
    return home;
  case tempDirectory:
    return File(std::filesystem::temp_directory_path());
  case userDocumentsDirectory:
    return home.getChildFile("Documents");
  case userDesktopDirectory:
    return home.getChildFile("Desktop");
  case userMusicDirectory:
    return home.getChildFile("Music");
  case userApplicationDataDirectory:
#if defined(_WIN32)
    return File(env("APPDATA"));
#elif defined(__APPLE__)
    return home.getChildFile("Library/Application Support");
#else
    return env("XDG_CONFIG_HOME").isEmpty() ? home.getChildFile(".config")
                                            : File(env("XDG_CONFIG_HOME"));
#endif
  case windowsLocalAppData:
#if defined(_WIN32)
    return File(env("LOCALAPPDATA"));
#else
    return env("XDG_DATA_HOME").isEmpty() ? home.getChildFile(".local/share") : File(env("XDG_DATA_HOME"));
#endif
  case commonApplicationDataDirectory:
#if defined(_WIN32)
    return File(env("PROGRAMDATA"));
#else
    return File(Text("/usr/share"));
#endif
  case currentApplicationFile:
  case currentExecutableFile:
  case invokedExecutableFile: {
#if defined(_WIN32)
    std::wstring name(32768, L'\0');
    auto n = GetModuleFileNameW(nullptr, name.data(), DWORD(name.size()));
    name.resize(n);
    return File(std::filesystem::path(name));
#else
    std::array<char, 4096> name{};
    auto n = readlink("/proc/self/exe", name.data(), name.size() - 1);
    return n > 0 ? File(Text::fromUTF8(name.data(), int(n))) : File{};
#endif
  }
  default:
    return getCurrentWorkingDirectory();
  }
}
File File::createTempFile(const Text &extension) {
  std::random_device random;
  return getSpecialLocation(tempDirectory)
      .getNonexistentChildFile(
          "cydaw-" + Text::toHexString(uint64(random()) << 32 | random()),
          extension, false);
}
bool File::startAsProcess(const Text &parameters) const {
#if defined(_WIN32)
  auto p = parameters.toWideString();
  return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open",
                                                 path_.c_str(), p.c_str(),
                                                 nullptr, SW_SHOWNORMAL)) > 32;
#else
  (void)parameters;
#if defined(__linux__)
  return launchDesktopResource(getFullPathName());
#else
  return false;
#endif
#endif
}
void File::revealToUser() const {
#if defined(_WIN32)
  auto args = Text("/select,") + getFullPathName().quoted();
  auto wide = args.toWideString();
  ShellExecuteW(nullptr, L"open", L"explorer.exe", wide.c_str(), nullptr,
                SW_SHOWNORMAL);
#elif defined(__linux__)
  (void)launchDesktopResource((isDirectory()?*this:getParentDirectory()).getFullPathName());
#endif
}
FileInputStream::FileInputStream(const File &f)
    : size_(f.getSize()) {
  if (!path_trust::isRefused(f.path()))
    stream_.open(f.path(), std::ios::binary);
  else
    stream_.setstate(std::ios::failbit);
  if (!stream_)
    result_ = Result::fail("Cannot open " + f.getFullPathName());
}
int FileInputStream::read(void *p, int n) {
  if (n <= 0)
    return 0;
  stream_.read(static_cast<char *>(p), n);
  return int(stream_.gcount());
}
int64 FileInputStream::getPosition() {
  auto p = stream_.tellg();
  return p < 0 ? size_ : int64(p);
}
bool FileInputStream::setPosition(int64 n) {
  if (n < 0)
    return false;
  stream_.clear();
  stream_.seekg(n);
  return bool(stream_);
}
FileOutputStream::FileOutputStream(const File &file, std::size_t)
    : file_(file) {
  if (!file.exists())
    file.create();
  stream_.open(file.path(), std::ios::binary | std::ios::in | std::ios::out);
  if (!stream_)
    result_ = Result::fail("Cannot write " + file.getFullPathName());
  else
    stream_.seekp(0, std::ios::end);
}
bool FileOutputStream::write(const void *p, std::size_t n) {
  if (!stream_.write(static_cast<const char *>(p), std::streamsize(n))) {
    result_ = Result::fail("File write failed");
    return false;
  }
  return true;
}
int64 FileOutputStream::getPosition() {
  auto n = stream_.tellp();
  return n < 0 ? 0 : int64(n);
}
bool FileOutputStream::setPosition(int64 n) {
  if (n < 0)
    return false;
  stream_.clear();
  stream_.seekp(n);
  return bool(stream_);
}
void FileOutputStream::flush() {
  stream_.flush();
  if (!stream_)
    result_ = Result::fail("File flush failed");
}
Result FileOutputStream::truncate() {
  auto position = getPosition();
  flush();
  std::error_code e;
  std::filesystem::resize_file(file_.path(), uint64(position), e);
  return e ? Result::fail(e.message()) : Result::ok();
}
Result FileOutputStream::close() {
  if (stream_.is_open()) {
    flush();
    stream_.close();
    if (!stream_ && result_.wasOk())
      result_ = Result::fail("File close failed");
  }
  return result_;
}
bool OutputStream::writeText(const Text &text, bool unicode, bool header,
                             const char *newlines) {
  auto s = newlines ? text.replace("\r\n", "\n").replace("\n", newlines) : text;
  if (unicode) {
    if (header && !writeShort(short(0xfeff)))
      return false;
    for (int i = 0; i < s.length(); ++i) {
      auto c = s[i];
      if (c > 0xffff) {
        c -= 0x10000;
        if (!writeShort(short(0xd800 + (c >> 10))) ||
            !writeShort(short(0xdc00 + (c & 1023))))
          return false;
      } else if (!writeShort(short(c)))
        return false;
    }
    return true;
  }
  if (header) {
    const uint8 bom[] = {0xef, 0xbb, 0xbf};
    if (!write(bom, 3))
      return false;
  }
  return write(s.toRawUTF8(), s.getNumBytesAsUTF8());
}
Text MemoryBlock::toBase64Encoding() const {
  static constexpr char code[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((bytes_.size() + 2) / 3 * 4);
  for (std::size_t i = 0; i < bytes_.size(); i += 3) {
    uint32 n = uint32(bytes_[i]) << 16;
    if (i + 1 < bytes_.size())
      n |= uint32(bytes_[i + 1]) << 8;
    if (i + 2 < bytes_.size())
      n |= bytes_[i + 2];
    out += code[n >> 18];
    out += code[(n >> 12) & 63];
    out += i + 1 < bytes_.size() ? code[(n >> 6) & 63] : '=';
    out += i + 2 < bytes_.size() ? code[n & 63] : '=';
  }
  return out;
}
bool MemoryBlock::fromBase64Encoding(const Text &text) {
  static constexpr auto codes = [] {
    std::array<signed char, 256> made{};
    made.fill(-1);
    constexpr std::string_view letters =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (std::size_t i = 0; i < letters.size(); ++i)
      made[static_cast<unsigned char>(letters[i])] = static_cast<signed char>(i);
    return made;
  }();
  auto code = [](char c) { return int(codes[static_cast<unsigned char>(c)]); };
  std::string packed;
  std::string_view s = text.toStdString();
  if (s.find_first_of(" \r\n\t") != std::string_view::npos) {
    packed = s;
    std::erase_if(packed, [](char c) {
      return c == ' ' || c == '\r' || c == '\n' || c == '\t';
    });
    s = packed;
  }
  if (s.size() % 4)
    return false;
  MemoryBlock result;
  result.bytes_.reserve(s.size() / 4 * 3);
  for (std::size_t i = 0; i < s.size(); i += 4) {
    int a = code(s[i]), b = code(s[i + 1]),
        c = s[i + 2] == '=' ? 0 : code(s[i + 2]),
        d = s[i + 3] == '=' ? 0 : code(s[i + 3]);
    if (a < 0 || b < 0 || c < 0 || d < 0 ||
        (s[i + 2] == '=' && s[i + 3] != '=') ||
        ((s[i + 2] == '=' || s[i + 3] == '=') && i + 4 < s.size()))
      return false;
    uint32 n = uint32(a << 18 | b << 12 | c << 6 | d);
    uint8 bytes[] = {uint8(n >> 16), uint8(n >> 8), uint8(n)};
    result.append(bytes, s[i + 2] == '=' ? 1 : s[i + 3] == '=' ? 2 : 3);
  }
  swapWith(result);
  return true;
}
Text Time::formatted(const Text &pattern) const {
  auto seconds = std::time_t(milliseconds_ / 1000);
  std::tm local{};
#if defined(_WIN32)
  localtime_s(&local, &seconds);
#else
  localtime_r(&seconds, &local);
#endif
  std::ostringstream out;
  out << std::put_time(&local, pattern.toRawUTF8());
  return out.str();
}
Text Time::toISO8601(bool) const {
  auto seconds = std::time_t(milliseconds_ / 1000);
  std::tm utc{};
#if defined(_WIN32)
  gmtime_s(&utc, &seconds);
#else
  gmtime_r(&seconds, &utc);
#endif
  std::ostringstream out;
  out << std::put_time(&utc, "%Y-%m-%dT%H:%M:%S") << '.' << std::setw(3)
      << std::setfill('0') << milliseconds_ % 1000 << 'Z';
  return out.str();
}
Time Time::fromISO8601(const Text &text) {
  std::tm utc{};
  std::istringstream in(text.toStdString());
  in >> std::get_time(&utc, "%Y-%m-%dT%H:%M:%S");
  if (in.fail())
    return {};
  int ms = 0;
  if (in.peek() == '.') {
    in.get();
    std::string digits;
    while (std::isdigit(in.peek()))
      digits += char(in.get());
    while (digits.size() < 3)
      digits += '0';
    ms = std::stoi(digits.substr(0, 3));
  }
#if defined(_WIN32)
  return Time(int64(_mkgmtime(&utc)) * 1000 + ms);
#else
  return Time(int64(timegm(&utc)) * 1000 + ms);
#endif
}
} // namespace cydaw::base

namespace cydaw::base {
int File::getVolumeSerialNumber() const {
#if defined(_WIN32)
  wchar_t volume[MAX_PATH + 1]{};
  DWORD serial = 0;
  if (!GetVolumePathNameW(path_.c_str(), volume, MAX_PATH) ||
      !GetVolumeInformationW(volume, nullptr, 0, &serial, nullptr, nullptr,
                             nullptr, 0))
    return 0;
  return int(serial);
#else
  struct stat info{};
  return stat(path_.c_str(), &info) == 0 ? int(info.st_dev) : 0;
#endif
}
bool File::hasIdenticalContentTo(const File &other) const {
  if (getSize() != other.getSize())
    return false;
  FileInputStream a(*this), b(other);
  if (!a.openedOk() || !b.openedOk())
    return false;
  std::array<char, 32768> x{}, y{};
  for (;;) {
    int n = a.read(x.data(), int(x.size())),
        m = b.read(y.data(), int(y.size()));
    if (n != m)
      return false;
    if (!n)
      return true;
    if (std::memcmp(x.data(), y.data(), std::size_t(n)))
      return false;
  }
}
bool File::moveToTrash() const {
#if defined(_WIN32)
  if (path_.empty() || !exists())
    return false;
  const auto started = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  const auto recycled = [this] {
    // (The shell takes no "/".)
    const auto name = std::filesystem::path(path_).make_preferred().wstring();
    IFileOperation *operation{};
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&operation))))
      return false;
    IShellItem *item{};
    RecycleOnly recycleOnly;
    BOOL aborted{};
    const auto ok =
        SUCCEEDED(operation->SetOperationFlags(FOF_ALLOWUNDO | FOF_NO_UI | FOFX_EARLYFAILURE)) &&
        SUCCEEDED(SHCreateItemFromParsingName(name.c_str(), nullptr, IID_PPV_ARGS(&item))) &&
        SUCCEEDED(operation->DeleteItem(item, &recycleOnly)) && SUCCEEDED(operation->PerformOperations()) &&
        SUCCEEDED(operation->GetAnyOperationsAborted(&aborted)) && !aborted && !recycleOnly.failed;
    if (item != nullptr)
      item->Release();
    operation->Release();
    return ok;
  }();
  if (SUCCEEDED(started))
    CoUninitialize();
  return recycled && !exists();
#elif defined(__linux__)
  if (path_.empty() || !exists())
    return false;
  // Let GIO keep the original location and restore metadata. Never unlink
  // the file when the desktop has no trash service for this volume.
  ChildProcess trash;
  return trash.start(TextList{"/usr/bin/gio", "trash", "--", getFullPathName()}, 0) &&
         trash.waitForProcessToFinish(-1) && trash.getExitCode() == 0;
#else
  return false; // A platform without a trash service must preserve the file.
#endif
}
} // namespace cydaw::base

namespace cydaw::base {
bool File::setLastModificationTime(Time time) const {
#if defined(_WIN32)
  HANDLE file =
      CreateFileW(path_.c_str(), FILE_WRITE_ATTRIBUTES,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                  nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (file == INVALID_HANDLE_VALUE)
    return false;
  ULARGE_INTEGER ticks;
  ticks.QuadPart =
      uint64(time.toMilliseconds()) * 10000 + 116444736000000000ull;
  FILETIME stamp{ticks.LowPart, ticks.HighPart};
  bool ok = SetFileTime(file, nullptr, nullptr, &stamp) != 0;
  CloseHandle(file);
  return ok;
#else
  std::error_code e;
  auto system = std::chrono::system_clock::time_point(
      std::chrono::milliseconds(time.toMilliseconds()));
  std::filesystem::last_write_time(
      path_, std::chrono::file_clock::from_sys(system), e);
  return !e;
#endif
}
} // namespace cydaw::base
