#include "CyInstaller.h"
#include <cydaw/base/Process.h>
#include <cydaw/base/Thread.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace cydaw::v2 {
using namespace cydaw::base;
namespace {
Text text(const Value& value, const char* key) { return value.getProperty(key, {}).toString(); }
#if defined(_WIN32)
std::wstring quote(const std::wstring& argument)
{
    std::wstring out = L"\"";
    unsigned slashes = 0;
    for (const auto c : argument) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L'"';
}
#endif
}
struct CyInstaller::UiProcess {
#if defined(_WIN32)
    HANDLE handle{}, job{};
    // No KILL_ON_JOB_CLOSE: the engine and its relocated window must survive CyDaw.
    ~UiProcess() { if (handle) CloseHandle(handle); if (job) CloseHandle(job); }
    bool running() const {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
        if (job && QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &info, sizeof(info), nullptr))
            return info.ActiveProcesses != 0;
        return handle && WaitForSingleObject(handle, 0) == WAIT_TIMEOUT;
    }
#else
    pid_t pid{-1};
    bool running() const {
        if(pid<=0)return false;
        int status{};
        const auto waited=waitpid(pid,&status,WNOHANG);
        if(kill(-pid,0)==0 || errno==EPERM)return true;
        return waited==0 && (kill(pid,0)==0 || errno==EPERM);
    }
#endif
};

CyInstaller::CyInstaller(File root, bool automatic)
    : root_(std::move(root)),
#if defined(_WIN32)
      cli_(root_.getChildFile("_cyinstall/cyinstall.exe")), ui_(root_.getChildFile("_cyinstall/cyinstall-ui.exe")),
#else
      cli_(root_.getChildFile("_cyinstall/cyinstall")), ui_(root_.getChildFile("_cyinstall/cyinstall-ui")),
#endif
      automatic_(automatic)
{
    const auto metadata = root_.getChildFile("_cyinstall/app-install.json");
    hasMetadata_ = root_.getChildFile("_cyinstall").exists();
    const auto record = JSON::parse(metadata);
    const auto marker = JSON::parse(root_.getChildFile("_cyinstall/portable.json"));
    portable_ = bool(record.getProperty("portable", false)) && int(marker.getProperty("portable_format", 0)) == 1
        && text(marker, "app_id") == "mrmybal.cydaw" && text(record, "install_dir") == ".";
    managed_ = cli_.existsAsFile() && ui_.existsAsFile() && text(record, "app_id") == "mrmybal.cydaw"
        && (portable_ || (!bool(record.getProperty("portable", false)) && File(text(record, "install_dir")) == root_));
    state_ = managed_ ? "idle" : hasMetadata_ ? "repair_required" : "unmanaged";
    if (!managed_)
        detail_ = hasMetadata_ ? "Installation CyInstaller incomplete: use the trusted setup to repair it."
                              : "This copy is portable or a development build. Install the CyInstaller setup to enable updates.";
}
CyInstaller::~CyInstaller()
{
    stopping_.store(true);
    if (job_.valid()) job_.wait();
}
CyInstaller::Reply CyInstaller::query(const TextList& arguments) const
{
    ChildProcess process;
    if (!process.start(arguments)) return {-1, {}, "Cannot launch the installed CyInstaller engine."};
    std::string output;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    char buffer[4096];
    for (;;) {
        const auto count = process.readProcessOutput(buffer, sizeof(buffer));
        if (count > 0) output.append(buffer, static_cast<std::size_t>(count));
        if (output.size() > 1024 * 1024 || stopping_.load() || std::chrono::steady_clock::now() > deadline) {
            process.kill();
            process.waitForProcessToFinish(2000);
            return {-1, {}, "CyInstaller query cancelled, timed out or exceeded its output limit."};
        }
        if (!process.isRunning() && count == 0) break;
        if (count == 0) Thread::sleep(10);
    }
    Reply reply;
    reply.code = static_cast<int>(process.getExitCode());
    for (const auto& line : TextList::fromLines(Text::fromUTF8(output.data(), static_cast<int>(output.size())))) {
        const auto event = JSON::parse(line);
        if (text(event, "type") == "result") reply.result = event;
        if (text(event, "type") == "log" && text(event, "level") == "error") reply.detail = text(event, "message");
    }
    if (!reply.result.isObject() || static_cast<int>(reply.result.getProperty("code", -1)) != reply.code) {
        reply.code = -1;
        reply.detail = "CyInstaller did not return a valid final result. " + Text::fromUTF8(output.c_str()).substring(0, 2000);
    } else if (text(reply.result, "message").isNotEmpty()) {
        reply.detail = text(reply.result, "message");
    }
    return reply;
}
bool CyInstaller::run(const char* operation, bool automatic)
{
    if (!managed_ || job_.valid() || (window_ && window_->running())) return false;
    operation_ = operation;
    state_ = "busy";
    TextList arguments{cli_.getFullPathName(), "--json", operation};
    if (automatic) arguments.add("--auto");
    job_ = std::async(std::launch::async, [this, arguments] { return query(arguments); });
    return true;
}
void CyInstaller::start()
{
    if (started_) return;
    started_ = true;
    if (managed_) run("startup");
}
bool CyInstaller::check()
{
    if (!managed_ || (window_ && window_->running())) return false;
    manualCheck_ = true;
    if (job_.valid()) return true;
    if (!startupDone_) return run("startup");
    state_ = "idle";
    return true; // Queued until startup confirmation; explicit checks never carry --auto.
}
bool CyInstaller::openWindow(bool rollback)
{
    if (!managed_ || job_.valid() || (window_ && window_->running())) return false;
#if defined(_WIN32)
    std::wstring command = quote(ui_.getFullPathName().toWideString())
        + (rollback ? L" startup" : L" update ui") + L" --wait-pid "
        + std::to_wstring(GetCurrentProcessId()) + L" --relaunch";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    auto tracking = std::make_unique<UiProcess>();
    tracking->job = CreateJobObjectW(nullptr, nullptr);
    auto flags = CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | CREATE_BREAKAWAY_FROM_JOB | CREATE_SUSPENDED;
    auto launched = tracking->job && CreateProcessW(ui_.getFullPathName().toWideString().c_str(), command.data(), nullptr, nullptr,
        FALSE, flags, nullptr, ui_.getParentDirectory().getFullPathName().toWideString().c_str(), &startup, &process);
    if (!launched && tracking->job)
        launched = CreateProcessW(ui_.getFullPathName().toWideString().c_str(), command.data(), nullptr, nullptr,
            FALSE, flags & ~CREATE_BREAKAWAY_FROM_JOB, nullptr,
            ui_.getParentDirectory().getFullPathName().toWideString().c_str(), &startup, &process);
    // CyInstaller relocates itself. A non-killing job tracks all descendants, including
    // that detached relay, instead of mistaking the short-lived launcher for the window.
    if (launched && (!AssignProcessToJobObject(tracking->job, process.hProcess) || ResumeThread(process.hThread) == DWORD(-1))) {
        const auto error = GetLastError();
        TerminateProcess(process.hProcess, 1); // Our still-suspended launcher only.
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        launched = false;
        SetLastError(error);
    }
    if (!launched) {
        state_ = "error";
        detail_ = "Cannot open the installed CyInstaller window (Windows error " + Text(static_cast<int>(GetLastError())) + ").";
        notification_ = detail_;
        return false;
    }
    CloseHandle(process.hThread);
    tracking->handle = process.hProcess;
#else
    auto tracking=std::make_unique<UiProcess>();
    const auto executable=ui_.getFullPathName().toStdString();
    const auto directory=ui_.getParentDirectory().getFullPathName().toStdString();
    const auto parent=std::to_string(getpid());
    const auto pid=fork();
    if(pid==0) {
        if(setsid()<0 || chdir(directory.c_str())!=0)_exit(127);
        if(rollback)execl(executable.c_str(),executable.c_str(),"startup","--wait-pid",parent.c_str(),"--relaunch",static_cast<char*>(nullptr));
        else execl(executable.c_str(),executable.c_str(),"update","ui","--wait-pid",parent.c_str(),"--relaunch",static_cast<char*>(nullptr));
        _exit(127);
    }
    if(pid<0) {
        state_="error";detail_="Cannot open the installed CyInstaller window.";notification_=detail_;return false;
    }
    // A separate session survives the application and tracks relocated descendants.
    tracking->pid=pid;
#endif
    window_ = std::move(tracking);
    state_ = rollback ? "rollback_window" : "update_window";
    return true; // Opening the window alone must not close CyDaw.
}
void CyInstaller::poll(bool applicationReady)
{
    if (window_ && !window_->running() && state_ == "update_window") {
        window_.reset();
        state_ = "idle";
    }
    if (job_.valid() && job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto reply = job_.get();
        code_ = reply.code;
        result_ = std::move(reply.result);
        detail_ = std::move(reply.detail);
        const auto operation = operation_;
        if (operation == "startup" && code_ == 103) {
            state_ = "rollback_required";
            if (openWindow(true)) quitRequested_ = true;
            return;
        }
        const auto success = code_ == 0 || (operation == "check" && (code_ == 100 || code_ == 102));
        if (!success) {
            state_ = code_ == 11 ? "repair_required" : "error";
            if (detail_.isEmpty()) detail_ = "CyInstaller failed (code " + Text(code_) + ").";
            notification_ = detail_;
            return;
        }
        if (operation == "startup") startupDone_ = true;
        if (operation == "confirm") {
            confirmed_ = true;
            nextCheck_ = std::chrono::steady_clock::now();
            if (updatedFrom_.isNotEmpty()) notification_ = "CyDaw updated from " + updatedFrom_ + ".";
        }
        state_ = operation == "check" ? text(result_, "status") : "idle";
        if (operation == "check" && (code_ == 100 || code_ == 102))
            notification_ = "CyDaw " + text(result_, "latest_version") + " is available in Help > Updates.";
    }
    if (job_.valid() || (window_ && window_->running()) || state_ == "error" || state_ == "repair_required"
        || state_ == "rollback_window" || state_ == "rollback_required") return;
    if (startupDone_ && !confirmed_ && applicationReady) run("confirm");
    else if (confirmed_ && manualCheck_) {
        manualCheck_ = false;
        run("check");
    } else if (confirmed_ && automatic_ && std::chrono::steady_clock::now() >= nextCheck_) {
        nextCheck_ = std::chrono::steady_clock::now() + std::chrono::hours(1);
        run("check", true);
    }
}
Value CyInstaller::status() const
{
    auto* value = new Object();
    value->setProperty("managed", managed_);
    value->setProperty("portable", portable_);
    value->setProperty("applicationVersion", CYDAW_APPLICATION_VERSION);
    value->setProperty("state", state_);
    value->setProperty("busy", job_.valid() || (window_ && window_->running()));
    value->setProperty("confirmed", confirmed_);
    value->setProperty("code", code_);
    value->setProperty("detail", detail_);
    value->setProperty("updatedFrom", updatedFrom_);
    value->setProperty("result", result_);
    return Value(value);
}
Text CyInstaller::takeNotification() { auto out = notification_; notification_ = {}; return out; }
}
