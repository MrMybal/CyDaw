// Crashes a copy of itself in each way a program ends badly, and reads what
// the report says of it.

#include "CrashReport.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#else
 #include <sys/wait.h>
 #include <unistd.h>
#endif

namespace {

int failures = 0;

void check(bool ok, const std::string& what)
{
    std::cout << (ok ? "ok   " : "FAIL ") << what << std::endl;
    if (!ok)
        ++failures;
}

struct Base {
    Base() { call(); }
    virtual ~Base() = default;
    void call() { missing(); }
    virtual void missing() = 0;
};
struct Derived final : Base {
    void missing() override {}
};

// (Recognisable in the stack: neither inlined nor merged.)
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
void crashReportWriteToNowhere(volatile int* place)
{
    *place = 1;
    std::printf("still here\n");
}

#if defined(_MSC_VER)
 #pragma warning(push)
 #pragma warning(disable: 4717) // recursive on purpose
__declspec(noinline)
#else
__attribute__((noinline))
#endif
int endless(volatile int depth)
{
    volatile char room[512] {};
    room[static_cast<std::size_t>(depth) % sizeof(room)] = 1;
    return endless(depth + 1) + room[0];
}
#if defined(_MSC_VER)
 #pragma warning(pop)
#endif

int crash(const std::string& how)
{
#if defined(_WIN32)
    // No window of Windows' own.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
    cydaw::v2::installCrashReport();
    volatile int* volatile nowhere = nullptr;
    if (how == "memory")
        crashReportWriteToNowhere(nowhere);
    else if (how == "thread")
        std::thread([&] { crashReportWriteToNowhere(nowhere); }).join();
    else if (how == "exception")
        throw std::runtime_error("nothing catches this");
    else if (how == "terminate")
        std::thread([] { throw std::runtime_error("nothing catches this"); }).join();
    else if (how == "abort")
        std::abort();
    else if (how == "stack")
        return endless(0);
#if defined(_WIN32)
    else if (how == "pure")
        Derived {};
    else if (how == "argument") {
        FILE* file = nullptr;
        fopen_s(&file, nullptr, "r");
    }
#endif
    return 0;
}

// The child's exit code; it has this process's environment.
int run(const std::string& program, const std::string& how)
{
#if defined(_WIN32)
    const auto wide = std::filesystem::path(program).wstring();
    auto line = L"\"" + wide + L"\" --crash " + std::wstring(how.begin(), how.end());
    STARTUPINFOW start {};
    start.cb = sizeof(start);
    PROCESS_INFORMATION process {};
    if (!CreateProcessW(wide.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &start, &process))
        return 0;
    DWORD code = 0;
    if (WaitForSingleObject(process.hProcess, 60000) != WAIT_OBJECT_0)
        TerminateProcess(process.hProcess, 0);
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int>(code);
#else
    const auto child = ::fork();
    if (child == 0) {
        ::execl(program.c_str(), program.c_str(), "--crash", how.c_str(), static_cast<char*>(nullptr));
        ::_exit(0);
    }
    int status = 0;
    ::waitpid(child, &status, 0);
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
#endif
}

std::vector<std::filesystem::path> files(const std::filesystem::path& folder, const char* extension)
{
    std::vector<std::filesystem::path> found;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error))
        if (entry.path().extension() == extension)
            found.push_back(entry.path());
    return found;
}

std::string read(const std::filesystem::path& file)
{
    std::ifstream stream(file, std::ios::binary);
    return { std::istreambuf_iterator<char>(stream), {} };
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 3 && std::strcmp(argv[1], "--crash") == 0)
        return crash(argv[2]);

    namespace fs = std::filesystem;
    const auto program = fs::absolute(argv[0]).string();
    const auto profile = fs::temp_directory_path() / ("cydaw-crash-tests-" + std::to_string(
#if defined(_WIN32)
        GetCurrentProcessId()
#else
        ::getpid()
#endif
        ));
    fs::create_directories(profile);
#if defined(_WIN32)
    _wputenv_s(L"LOCALAPPDATA", profile.c_str());
    SetEnvironmentVariableW(L"LOCALAPPDATA", profile.c_str());
#else
    ::setenv("XDG_DATA_HOME", profile.c_str(), 1);
#endif
    const auto folder = cydaw::v2::crashReportFolder();
    check(folder == profile / "CyDAW" / "crash", "the reports go to the person's private data: " + folder.string());

    const std::vector<std::pair<std::string, std::string>> ways {
#if defined(_WIN32)
        { "memory", "access violation (0xc0000005) writing address 0x0" },
        { "thread", "access violation (0xc0000005) writing address 0x0" },
        { "exception", "exception" },
        { "terminate", "abort" },
        { "abort", "abort" },
        { "stack", "stack overflow (0xc00000fd)" },
        { "pure", "pure virtual call" },
        { "argument", "bad argument to the C library" },
#else
        { "memory", "segmentation fault" },
        { "thread", "segmentation fault" },
        { "exception", "abort" },
        { "terminate", "abort" },
        { "abort", "abort" },
        { "stack", "segmentation fault" },
#endif
    };
    for (const auto& [how, said] : ways) {
        std::error_code error;
        fs::remove_all(folder, error);
        const auto code = run(program, how);
        const auto reports = files(folder, ".txt");
        const auto text = reports.size() == 1 ? read(reports.front()) : std::string {};
        check(code != 0 && reports.size() == 1, how + ": the program ends badly (" + std::to_string(code) + "), one report");
        check(text.find("CyDaw " CYDAW_APPLICATION_VERSION ", build ") == 0 && text.find(said) != std::string::npos
              && text.find("\nthread ") != std::string::npos, how + ": says the version, \"" + said + "\" and the thread");
        const auto itself = fs::path(program).stem().string();
        check(text.find(itself, text.find("Stack:")) != std::string::npos, how + ": the stack names this program");
#if defined(_WIN32)
        check(text.find(".exe+0x") != std::string::npos, how + ": the frames are module+offset");
        const auto dumps = files(folder, ".dmp");
        check(dumps.size() == 1 && read(dumps.front()).compare(0, 4, "MDMP") == 0, how + ": a minidump beside it");
        if (how == "memory" || how == "thread")
            check(text.find("crashReportWriteToNowhere") != std::string::npos
                  || text.find("With names:\r\n#00 ?") != std::string::npos,
                  how + ": the function is named when its symbols are there");
#endif
        if (text.empty() || failures > 0)
            std::cout << text.substr(0, 1500) << std::endl;
    }

    // Old reports: the ten most recent are kept.
    std::error_code error;
    fs::remove_all(folder, error);
    fs::create_directories(folder);
    for (auto index = 10; index < 25; ++index)
        for (const auto* extension : { ".txt", ".dmp" })
            std::ofstream(folder / ("cydaw-202601" + std::to_string(index) + "-120000-1" + extension)) << "old";
    std::ofstream(folder / "a note of the person.txt") << "kept";
    cydaw::v2::installCrashReport();
    check(files(folder, ".dmp").size() == 10 && files(folder, ".txt").size() == 11, "ten reports are kept, nothing else is touched");
    check(!fs::exists(folder / "cydaw-20260114-120000-1.txt") && fs::exists(folder / "cydaw-20260115-120000-1.txt"),
          "the oldest go first");
    fs::remove_all(profile, error);
    std::cout << (failures == 0 ? "all passed" : std::to_string(failures) + " failure(s)") << std::endl;
    return failures == 0 ? 0 : 1;
}
