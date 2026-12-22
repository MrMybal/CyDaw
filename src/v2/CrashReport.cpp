// The handlers run in a program that is no longer sound: the heap may be
// corrupted and any lock held. What matters is written first, with no
// allocation; the names, which need both, come last.

#include "CrashReport.h"

#if defined(_WIN32)
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <dbghelp.h>
 #include <psapi.h>
 #include <shlobj.h>
 #pragma comment(lib, "dbghelp.lib")
 #pragma comment(lib, "shell32.lib")
 #pragma comment(lib, "ole32.lib")
#else
 #include <cerrno>
 #include <ctime>
 #include <cxxabi.h>
 #include <dlfcn.h>
 #include <execinfo.h>
 #include <fcntl.h>
 #include <sys/syscall.h>
 #include <unistd.h>
 #if defined(__linux__)
  #include <link.h>
  #include <ucontext.h>
 #endif
#endif

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <new>
#include <string>
#include <vector>

#ifndef CYDAW_APPLICATION_VERSION
 #define CYDAW_APPLICATION_VERSION "unknown"
#endif

namespace cydaw::v2 {
namespace {

constexpr std::size_t keptReports = 10;

// The older reports, by their names: these start with the date.
void prune(const std::filesystem::path& folder)
{
    std::error_code error;
    std::vector<std::filesystem::path> reports;
    for (std::filesystem::directory_iterator entry(folder, error), end; !error && entry != end; entry.increment(error)) {
        const auto name = entry->path().filename().native();
        if (name.size() > 6 && std::equal(name.begin(), name.begin() + 6, "cydaw-")
            && (entry->path().extension() == ".txt" || entry->path().extension() == ".dmp"))
            reports.push_back(entry->path());
    }
    std::vector<std::filesystem::path> stems;
    for (const auto& report : reports)
        stems.push_back(report.stem());
    std::sort(stems.begin(), stems.end(), std::greater<>());
    stems.erase(std::unique(stems.begin(), stems.end()), stems.end());
    if (stems.size() <= keptReports)
        return;
    const auto oldest = stems[keptReports - 1];
    for (const auto& report : reports)
        if (report.stem() < oldest)
            std::filesystem::remove(report, error);
}

} // namespace

#if defined(_WIN32)
namespace {

#if defined(_M_X64)
constexpr int mostFrames = 1024;

// Everything the report needs, made while the program is sound.
struct Report {
    wchar_t folder[MAX_PATH] {};
    wchar_t text[MAX_PATH + 64] {};
    wchar_t dump[MAX_PATH + 64] {};
    wchar_t symbols[4 * MAX_PATH] {};
    HANDLE wanted {};
    HANDLE done {};
    HANDLE thread {};
    std::atomic<bool> taken {};
    EXCEPTION_POINTERS* exception {};
    HANDLE crashed {};
    DWORD crashedId {};
    const char* reason {};
    DWORD64 frames[mostFrames] {};
    int frameCount {};
};
Report report;

class Output {
public:
    explicit Output(const wchar_t* path)
        : file_(CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)) {}
    ~Output() { if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_); }
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;

    void print(const char* format, ...)
    {
        va_list values;
        va_start(values, format);
        const auto length = _vsnprintf_s(line_, sizeof(line_), _TRUNCATE, format, values);
        va_end(values);
        DWORD written = 0;
        if (file_ != INVALID_HANDLE_VALUE)
            WriteFile(file_, line_, length < 0 ? static_cast<DWORD>(std::strlen(line_)) : static_cast<DWORD>(length),
                      &written, nullptr);
    }
    void keep() { if (file_ != INVALID_HANDLE_VALUE) FlushFileBuffers(file_); }

private:
    HANDLE file_;
    char line_[2048] {};
};

// The module an address belongs to, asked to the kernel: the loader's own
// lists are behind a lock the crashed thread may hold.
DWORD64 moduleOf(DWORD64 address)
{
    MEMORY_BASIC_INFORMATION memory {};
    if (VirtualQuery(reinterpret_cast<void*>(address), &memory, sizeof(memory)) == 0 || memory.Type != MEM_IMAGE)
        return 0;
    return reinterpret_cast<DWORD64>(memory.AllocationBase);
}

void moduleName(DWORD64 base, char (&name)[MAX_PATH * 3])
{
    wchar_t path[MAX_PATH * 2] {};
    name[0] = 0;
    if (base == 0 || K32GetMappedFileNameW(GetCurrentProcess(), reinterpret_cast<void*>(base), path, MAX_PATH * 2 - 1) == 0)
        return;
    const auto* last = std::wcsrchr(path, L'\\');
    WideCharToMultiByte(CP_UTF8, 0, last != nullptr ? last + 1 : path, -1, name, sizeof(name), nullptr, nullptr);
}

struct PdbReference {
    DWORD signature;
    GUID guid;
    DWORD age;
};

struct ImageFacts {
    DWORD stamp {};
    DWORD size {};
    GUID guid {};
    DWORD age {};
    bool pdb {};
};

// What names a build and its symbols, read from the image in memory.
ImageFacts imageFacts(DWORD64 base)
{
    ImageFacts facts;
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
            return facts;
        const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + static_cast<DWORD64>(dos->e_lfanew));
        if (headers->Signature != IMAGE_NT_SIGNATURE)
            return facts;
        facts.stamp = headers->FileHeader.TimeDateStamp;
        facts.size = headers->OptionalHeader.SizeOfImage;
        const auto& debug = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
        const auto* entries = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(base + debug.VirtualAddress);
        for (DWORD index = 0; debug.VirtualAddress != 0 && index < debug.Size / sizeof(IMAGE_DEBUG_DIRECTORY); ++index) {
            if (entries[index].Type != IMAGE_DEBUG_TYPE_CODEVIEW || entries[index].AddressOfRawData == 0)
                continue;
            const auto* pdb = reinterpret_cast<const PdbReference*>(base + entries[index].AddressOfRawData);
            if (pdb->signature != 0x53445352) // "RSDS"
                continue;
            facts.guid = pdb->guid;
            facts.age = pdb->age;
            facts.pdb = true;
            break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return facts;
}

// The identifier symbol servers and debuggers use for a PDB.
void printBuild(Output& out, const ImageFacts& facts)
{
    if (facts.pdb)
        out.print("%08lX%04X%04X%02X%02X%02X%02X%02X%02X%02X%02X%lX", facts.guid.Data1, facts.guid.Data2, facts.guid.Data3,
                  facts.guid.Data4[0], facts.guid.Data4[1], facts.guid.Data4[2], facts.guid.Data4[3], facts.guid.Data4[4],
                  facts.guid.Data4[5], facts.guid.Data4[6], facts.guid.Data4[7], facts.age);
    else
        out.print("%08lX%lx", facts.stamp, facts.size);
}

// The stack from the unwind tables alone: no symbol engine, no allocation.
void walk(CONTEXT context)
{
    report.frameCount = 0;
    __try {
        while (report.frameCount < mostFrames) {
            const auto before = context.Rsp;
            report.frames[report.frameCount++] = context.Rip;
            DWORD64 base = 0;
            if (auto* function = RtlLookupFunctionEntry(context.Rip, &base, nullptr)) {
                void* handler = nullptr;
                DWORD64 established = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, function, &context, &handler, &established, nullptr);
            } else {
                // A function without a frame, or a call to nowhere: its return
                // address is on top of the stack.
                context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
                context.Rsp += sizeof(DWORD64);
            }
            if (context.Rip == 0 || context.Rsp <= before)
                break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

const char* exceptionName(DWORD code)
{
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "access violation";
        case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer division by zero";
        case EXCEPTION_IN_PAGE_ERROR: return "a page could not be read back";
        case EXCEPTION_BREAKPOINT: return "breakpoint";
        case 0xE06D7363: return "uncaught C++ exception";
        case 0xC0000374: return "heap corruption";
        case 0xC06D007E: return "a library is missing";
        case 0xC06D007F: return "a function is missing from a library";
        default: return "exception";
    }
}

void printThreadName(Output& out)
{
    using Describe = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    // Windows 10 1607 and later.
    const auto describe = reinterpret_cast<Describe>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetThreadDescription")));
    PWSTR name = nullptr;
    if (describe == nullptr || FAILED(describe(report.crashed, &name)) || name == nullptr)
        return;
    char text[256] {};
    WideCharToMultiByte(CP_UTF8, 0, name, -1, text, sizeof(text) - 1, nullptr, nullptr);
    if (text[0] != 0)
        out.print(" \"%s\"", text);
    // (Not freed: the heap may be what broke.)
}

void printOffsets(Output& out)
{
    char name[MAX_PATH * 3] {};
    for (auto index = 0; index < report.frameCount; ++index) {
        const auto address = report.frames[index];
        const auto base = moduleOf(address);
        moduleName(base, name);
        if (base != 0)
            out.print("#%02d %s+0x%llx\r\n", index, name[0] != 0 ? name : "?", address - base);
        else
            out.print("#%02d 0x%llx (no module)\r\n", index, address);
    }
    if (report.frameCount == mostFrames)
        out.print("... the rest of the stack is left out\r\n");
}

void printModules(Output& out)
{
    static DWORD64 seen[256];
    auto count = 0;
    char name[MAX_PATH * 3] {};
    for (auto index = 0; index < report.frameCount && count < static_cast<int>(std::size(seen)); ++index) {
        const auto base = moduleOf(report.frames[index]);
        if (base == 0 || std::find(seen, seen + count, base) != seen + count)
            continue;
        seen[count++] = base;
        moduleName(base, name);
        const auto facts = imageFacts(base);
        out.print("%016llx %08lx %s ", base, facts.size, name[0] != 0 ? name : "?");
        printBuild(out, facts);
        out.print("\r\n");
    }
}

void writeDump()
{
    const auto file = CreateFileW(report.dump, GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;
    MINIDUMP_EXCEPTION_INFORMATION exception { report.crashedId, report.exception, FALSE };
    // The stacks and the modules: the rest of the memory holds the person's
    // work and is not needed to find a line.
    const auto written = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
        static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules),
        &exception, nullptr, nullptr);
    CloseHandle(file);
    if (!written)
        DeleteFileW(report.dump);
}

void printNames(Output& out)
{
    const auto process = GetCurrentProcess();
    // The folders are given: without them the symbol engine would look in the
    // current one, then on the servers of _NT_SYMBOL_PATH.
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
    if (!SymInitializeW(process, report.symbols, TRUE)) {
        out.print("(the symbol engine does not start: error %lu)\r\n", GetLastError());
        return;
    }
    static char buffer[sizeof(SYMBOL_INFO) + 1024];
    for (auto index = 0; index < report.frameCount; ++index) {
        // A return address is after its call, sometimes on the next line.
        const auto address = report.frames[index] - (index > 0 ? 1 : 0);
        std::memset(buffer, 0, sizeof(buffer));
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 1023;
        DWORD64 displacement = 0;
        IMAGEHLP_LINE64 line {};
        line.SizeOfStruct = sizeof(line);
        DWORD lineDisplacement = 0;
        const auto named = SymFromAddr(process, address, &displacement, symbol);
        const auto lined = SymGetLineFromAddr64(process, address, &lineDisplacement, &line);
        out.print("#%02d %s", index, named ? symbol->Name : "?");
        if (lined)
            out.print("  (%s:%lu)", line.FileName, line.LineNumber);
        out.print("\r\n");
    }
    SymCleanup(process);
}

void writeReport()
{
    SYSTEMTIME now {};
    GetLocalTime(&now);
    wchar_t stem[MAX_PATH + 48] {};
    _snwprintf_s(stem, _TRUNCATE, L"%ls\\cydaw-%04u%02u%02u-%02u%02u%02u-%lu", report.folder, now.wYear, now.wMonth, now.wDay,
                 now.wHour, now.wMinute, now.wSecond, GetCurrentProcessId());
    _snwprintf_s(report.text, _TRUNCATE, L"%ls.txt", stem);
    _snwprintf_s(report.dump, _TRUNCATE, L"%ls.dmp", stem);

    Output out(report.text);
    const auto& record = *report.exception->ExceptionRecord;
    const auto program = reinterpret_cast<DWORD64>(GetModuleHandleW(nullptr));
    out.print("CyDaw %s, build ", CYDAW_APPLICATION_VERSION);
    printBuild(out, imageFacts(program));
    out.print("\r\n%04u-%02u-%02u %02u:%02u:%02u\r\n", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    out.print("%s (0x%08lx)", report.reason != nullptr ? report.reason : exceptionName(record.ExceptionCode), record.ExceptionCode);
    if ((record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || record.ExceptionCode == EXCEPTION_IN_PAGE_ERROR)
        && record.NumberParameters >= 2)
        out.print(" %s address 0x%llx", record.ExceptionInformation[0] == 0 ? "reading"
                  : record.ExceptionInformation[0] == 1 ? "writing" : "running", static_cast<DWORD64>(record.ExceptionInformation[1]));
    out.print("\r\nthread %lu", report.crashedId);
    printThreadName(out);
    walk(*report.exception->ContextRecord);
    out.print("\r\n\r\nStack:\r\n");
    printOffsets(out);
    out.print("\r\nModules of the stack (address, size, name, build):\r\n");
    printModules(out);
    out.keep();
    writeDump();
    out.print("\r\nWith names:\r\n");
    printNames(out);
}

// Its own thread writes: the crashed one may have no stack left.
DWORD WINAPI reportThread(void*)
{
    WaitForSingleObject(report.wanted, INFINITE);
    writeReport();
    SetEvent(report.done);
    return 0;
}

void take(EXCEPTION_POINTERS* exception, const char* reason)
{
    // A second thread that crashes meanwhile lets the first one's report end;
    // the report's own crash does not wait for itself.
    if (report.taken.exchange(true)) {
        if (GetCurrentThreadId() != GetThreadId(report.thread) && GetCurrentThreadId() != report.crashedId)
            WaitForSingleObject(report.done, 30000);
        return;
    }
    report.exception = exception;
    report.reason = reason;
    report.crashedId = GetCurrentThreadId();
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &report.crashed, 0, FALSE, DUPLICATE_SAME_ACCESS);
    SetEvent(report.wanted);
    WaitForSingleObject(report.done, 30000);
}

LONG WINAPI onException(EXCEPTION_POINTERS* exception)
{
    take(exception, nullptr);
    return EXCEPTION_CONTINUE_SEARCH;
}

// What ends the program without an exception: abort (std::terminate comes to
// it, on every thread), a bad argument to the C library, a pure virtual call.
[[noreturn]] void end(const char* reason)
{
    CONTEXT context {};
    RtlCaptureContext(&context);
    EXCEPTION_RECORD record {};
    record.ExceptionCode = 0xC0000409; // what Windows reports for them
    record.ExceptionAddress = reinterpret_cast<void*>(context.Rip);
    EXCEPTION_POINTERS pointers { &record, &context };
    take(&pointers, reason);
    TerminateProcess(GetCurrentProcess(), record.ExceptionCode);
    std::_Exit(3);
}

void onAbort(int) { end("abort (an exception nothing caught, or a failed check)"); }
void onInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) { end("bad argument to the C library"); }
void onPureCall() { end("pure virtual call"); }
#endif

} // namespace

std::filesystem::path crashReportFolder()
{
    // The variable first: a test's private profile is only there.
    wchar_t local[MAX_PATH] {};
    const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    std::filesystem::path folder;
    if (length > 0 && length < MAX_PATH) {
        folder = local;
    } else {
        PWSTR known = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known)) && known != nullptr)
            folder = known;
        CoTaskMemFree(known);
    }
    return folder.is_absolute() ? folder / L"CyDAW" / L"crash" : std::filesystem::path {};
}

void installCrashReport()
{
#if defined(_M_X64)
    if (report.thread != nullptr)
        return;
    const auto folder = crashReportFolder();
    if (folder.empty() || folder.native().size() >= MAX_PATH)
        return;
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    prune(folder);
    wcscpy_s(report.folder, folder.c_str());

    // The symbols: beside the program, in a "symbols" folder there (an
    // archive unpacked by hand), or where a build tree puts them.
    wchar_t program[MAX_PATH] {};
    const auto length = GetModuleFileNameW(nullptr, program, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        const auto beside = std::filesystem::path(program).parent_path();
        const auto wanted = beside.native() + L";" + (beside / L"symbols").native();
        if (wanted.size() < std::size(report.symbols))
            wcscpy_s(report.symbols, wanted.c_str());
    }

    report.wanted = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    report.done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (report.wanted != nullptr && report.done != nullptr)
        report.thread = CreateThread(nullptr, 512 * 1024, reportThread, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (report.thread == nullptr)
        return;
    // Room to call the handler when this thread's stack is what ran out.
    ULONG kept = 32 * 1024;
    SetThreadStackGuarantee(&kept);
    SetUnhandledExceptionFilter(onException);
    std::signal(SIGABRT, onAbort);
    _set_abort_behavior(0, _WRITE_ABORT_MSG);
    _set_invalid_parameter_handler(onInvalidParameter);
    _set_purecall_handler(onPureCall);
#endif
}

#else // Linux, macOS

namespace {

struct Report {
    char folder[1024] {};
    char build[96] {};
    int first {};
};
Report report;
std::atomic<bool> taken {};
constexpr int signals[] { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT };

// Only what a signal handler may call.
class Output {
public:
    explicit Output(const char* path) : file_(::open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600)) {}
    ~Output() { if (file_ >= 0) ::close(file_); }
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;
    int file() const { return file_; }

    Output& operator<<(const char* text)
    {
        auto left = std::strlen(text);
        while (file_ >= 0 && left > 0) {
            const auto written = ::write(file_, text, left);
            if (written <= 0) {
                if (written < 0 && errno == EINTR)
                    continue;
                break;
            }
            text += written;
            left -= static_cast<std::size_t>(written);
        }
        return *this;
    }
    Output& number(std::uint64_t value, unsigned base = 10, int digits = 1)
    {
        char text[24] {};
        auto at = static_cast<int>(sizeof(text)) - 1;
        do {
            text[--at] = "0123456789abcdef"[value % base];
            value /= base;
            --digits;
        } while ((value != 0 || digits > 0) && at > 0);
        return *this << text + at;
    }

private:
    int file_;
};

const char* signalName(int signal)
{
    switch (signal) {
        case SIGSEGV: return "segmentation fault";
        case SIGBUS: return "bus error";
        case SIGFPE: return "arithmetic error";
        case SIGILL: return "illegal instruction";
        case SIGABRT: return "abort (an exception nothing caught, or a failed check)";
        default: return "signal";
    }
}

void onSignal(int signal, siginfo_t* info, void* state)
{
    // The report's own crash, or another thread's meanwhile, ends the program.
    if (!taken.exchange(true)) {
        // (localtime_r is not for a handler: the date is UTC, made by hand.)
        timespec clock {};
        ::clock_gettime(CLOCK_REALTIME, &clock);
        const auto seconds = static_cast<std::uint64_t>(clock.tv_sec);
        const auto days = static_cast<std::int64_t>(seconds / 86400) + 719468;
        const auto era = days / 146097;
        const auto dayOfEra = days - era * 146097;
        const auto yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
        const auto dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
        const auto shifted = (5 * dayOfYear + 2) / 153;
        const auto day = dayOfYear - (153 * shifted + 2) / 5 + 1;
        const auto month = shifted < 10 ? shifted + 3 : shifted - 9;
        const auto year = yearOfEra + era * 400 + (month <= 2 ? 1 : 0);

        char path[1200] {};
        std::size_t at = 0;
        const auto add = [&](const char* text) {
            while (*text != 0 && at + 1 < sizeof(path))
                path[at++] = *text++;
        };
        const auto addNumber = [&](std::uint64_t value, int digits) {
            char text[24] {};
            auto place = static_cast<int>(sizeof(text)) - 1;
            do {
                text[--place] = static_cast<char>('0' + value % 10);
                value /= 10;
                --digits;
            } while ((value != 0 || digits > 0) && place > 0);
            add(text + place);
        };
        add(report.folder);
        add("/cydaw-");
        addNumber(static_cast<std::uint64_t>(year), 4);
        addNumber(static_cast<std::uint64_t>(month), 2);
        addNumber(static_cast<std::uint64_t>(day), 2);
        add("-");
        addNumber(seconds % 86400 / 3600, 2);
        addNumber(seconds % 3600 / 60, 2);
        addNumber(seconds % 60, 2);
        add("-");
        addNumber(static_cast<std::uint64_t>(::getpid()), 1);
        add(".txt");

        Output out(path);
        out << "CyDaw " CYDAW_APPLICATION_VERSION ", build " << (report.build[0] != 0 ? report.build : "unknown") << "\n";
        out << signalName(signal) << " (signal ";
        out.number(static_cast<std::uint64_t>(signal)) << ", code ";
        out.number(static_cast<std::uint64_t>(info != nullptr && info->si_code > 0 ? info->si_code : 0)) << ")";
        if (info != nullptr && (signal == SIGSEGV || signal == SIGBUS)) {
            out << " address 0x";
            out.number(reinterpret_cast<std::uintptr_t>(info->si_addr), 16);
        }
        out << "\nthread ";
 #if defined(__linux__)
        out.number(static_cast<std::uint64_t>(::syscall(SYS_gettid)));
        char name[32] {};
        const auto comm = ::open("/proc/thread-self/comm", O_RDONLY | O_CLOEXEC);
        if (comm >= 0) {
            const auto length = ::read(comm, name, sizeof(name) - 1);
            ::close(comm);
            if (length > 1) {
                name[length - 1] = 0;
                out << " \"" << name << "\"";
            }
        }
 #else
        out << "?";
 #endif
        std::uintptr_t fault = 0;
 #if defined(__linux__) && defined(__x86_64__)
        fault = static_cast<std::uintptr_t>(static_cast<const ucontext_t*>(state)->uc_mcontext.gregs[REG_RIP]);
 #elif defined(__linux__) && defined(__aarch64__)
        fault = static_cast<std::uintptr_t>(static_cast<const ucontext_t*>(state)->uc_mcontext.pc);
 #else
        (void) state;
 #endif
        static void* frames[1024];
        const auto count = ::backtrace(frames, static_cast<int>(std::size(frames)));
        if (fault != 0) {
            out << "\n\nAt:\n";
            void* const place[] { reinterpret_cast<void*>(fault) };
            ::backtrace_symbols_fd(place, 1, out.file());
        }
        // module(function+offset) [address], the handler's own frames first.
        out << "\nStack:\n";
        ::backtrace_symbols_fd(frames, count, out.file());
    }
    ::signal(signal, SIG_DFL);
    ::raise(signal);
}

 #if defined(__linux__)
// The program's build id: what its separate symbols are found by.
int readBuild(dl_phdr_info* info, std::size_t, void*)
{
    for (auto index = 0; index < info->dlpi_phnum; ++index) {
        const auto& header = info->dlpi_phdr[index];
        if (header.p_type != PT_NOTE)
            continue;
        const auto* note = reinterpret_cast<const unsigned char*>(info->dlpi_addr + header.p_vaddr);
        const auto* end = note + header.p_memsz;
        while (note + sizeof(ElfW(Nhdr)) <= end) {
            ElfW(Nhdr) head {};
            std::memcpy(&head, note, sizeof(head));
            const auto* name = note + sizeof(head);
            const auto* value = name + ((head.n_namesz + 3u) & ~3u);
            const auto* next = value + ((head.n_descsz + 3u) & ~3u);
            if (next > end)
                break;
            if (head.n_type == NT_GNU_BUILD_ID && head.n_namesz == 4 && std::memcmp(name, "GNU", 4) == 0) {
                for (std::size_t byte = 0; byte < head.n_descsz && 2 * byte + 2 < sizeof(report.build); ++byte)
                    std::snprintf(report.build + 2 * byte, 3, "%02x", value[byte]);
                return 1;
            }
            note = next;
        }
    }
    return 1; // the program is the first one listed
}
 #endif

} // namespace

std::filesystem::path crashReportFolder()
{
    if (const auto* data = std::getenv("XDG_DATA_HOME"); data != nullptr && data[0] == '/')
        return std::filesystem::path(data) / "CyDAW" / "crash";
    if (const auto* home = std::getenv("HOME"); home != nullptr && home[0] == '/')
        return std::filesystem::path(home) / ".local" / "share" / "CyDAW" / "crash";
    return {};
}

void installCrashReport()
{
    if (report.folder[0] != 0)
        return;
    const auto folder = crashReportFolder();
    if (folder.empty() || folder.native().size() >= sizeof(report.folder))
        return;
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    prune(folder);
 #if defined(__linux__)
    ::dl_iterate_phdr(readBuild, nullptr);
 #endif
    // Its first call loads a library: not in a handler.
    void* warm[4];
    (void) ::backtrace(warm, 4);

    // A stack of its own, for a crash that is this thread's stack running out.
    static char stack[256 * 1024];
    stack_t alternate {};
    alternate.ss_sp = stack;
    alternate.ss_size = sizeof(stack);
    ::sigaltstack(&alternate, nullptr);
    struct sigaction action {};
    action.sa_sigaction = onSignal;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    ::sigemptyset(&action.sa_mask);
    for (const auto signal : signals)
        ::sigaction(signal, &action, nullptr);
    std::memcpy(report.folder, folder.c_str(), folder.native().size() + 1);
}
#endif

} // namespace cydaw::v2
