#pragma once
#include "File.h"
namespace cydaw::base {
class ChildProcess {
  struct Native;
  std::unique_ptr<Native> native_;

public:
  enum { wantStdOut = 1, wantStdErr = 2 };
  ChildProcess();
  ~ChildProcess();
  ChildProcess(const ChildProcess &) = delete;
  ChildProcess &operator=(const ChildProcess &) = delete;
  // A program given by its name alone is looked up by findProgram: Windows
  // itself would look in the current folder first, the one of the project just
  // opened. False when there is none.
  bool start(const TextList &arguments, int flags = wantStdOut | wantStdErr);
  bool start(const Text &command, int flags = wantStdOut | wantStdErr);
  bool isRunning() const;
  bool waitForProcessToFinish(int timeoutMs);
  bool kill();
  int readProcessOutput(void *buffer, int maximumBytes);
  Text readAllProcessOutput();
  unsigned getExitCode() const;
  // The full path of a program named without a folder ("cmake", "python"):
  // next to the application, in the system's folders, then in the absolute
  // folders of PATH; never the current folder. Empty when there is none; a
  // name with a folder comes back as it is.
  static Text findProgram(const Text &name);
};
class MemoryMappedFile {
  struct Native;
  std::unique_ptr<Native> native_;

public:
  enum AccessMode { readOnly, readWrite };
  MemoryMappedFile(const File &, AccessMode, bool exclusive = false);
  ~MemoryMappedFile();
  MemoryMappedFile(const MemoryMappedFile &) = delete;
  MemoryMappedFile &operator=(const MemoryMappedFile &) = delete;
  void *getData() const noexcept;
  std::size_t getSize() const noexcept;
};
class DynamicLibrary {
  void *handle_{};

public:
  DynamicLibrary() = default;
  ~DynamicLibrary();
  DynamicLibrary(const DynamicLibrary &) = delete;
  DynamicLibrary &operator=(const DynamicLibrary &) = delete;
  // A full path: that file, whose own dependencies are looked for next to it.
  // A name alone: the application's folder and the system's, never the current
  // folder nor PATH (Windows); the loader's own rules elsewhere.
  bool open(const Text &path);
  void close();
  void *getFunction(const Text &symbol) const;
  // Called once, first thing in main: takes the current folder out of the
  // places Windows looks for libraries in, for every library of the process
  // (drivers and plug-ins included). PATH stays: some drivers count on it.
  static void ignoreCurrentFolder();
};
} // namespace cydaw::base
