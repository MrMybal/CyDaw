#pragma once

#include <cydaw/base/File.h>
#include <cydaw/base/Value.h>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>

namespace cydaw::v2 {

// Process adapter only. Release selection, trust, downloads and file changes belong to CyInstaller.
class CyInstaller final {
public:
    explicit CyInstaller(cydaw::base::File installationRoot, bool automatic);
    ~CyInstaller();
    void start();
    void poll(bool applicationReady);
    bool check();
    bool openWindow(bool rollback = false);
    bool managesInstallation() const noexcept { return managed_; }
    bool ownsIntegrations() const noexcept { return hasMetadata_; }
    bool quitRequested() const noexcept { return quitRequested_; }
    cydaw::base::Value status() const;
    cydaw::base::Text takeNotification();
    void updatedFrom(cydaw::base::Text version) { updatedFrom_ = std::move(version); }

private:
    struct Reply { int code{-1}; cydaw::base::Value result; cydaw::base::Text detail; };
    struct UiProcess;
    bool run(const char* operation, bool automatic = false);
    Reply query(const cydaw::base::TextList&) const;
    cydaw::base::File root_, cli_, ui_;
    bool automatic_{}, managed_{}, portable_{}, hasMetadata_{}, started_{}, startupDone_{}, confirmed_{}, quitRequested_{};
    bool manualCheck_{};
    std::atomic_bool stopping_{};
    std::future<Reply> job_;
    std::unique_ptr<UiProcess> window_;
    cydaw::base::Text operation_, state_, detail_, notification_, updatedFrom_;
    cydaw::base::Value result_;
    int code_{-1};
    std::chrono::steady_clock::time_point nextCheck_{};
};
}
