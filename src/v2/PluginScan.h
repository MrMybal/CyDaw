#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#include <cydaw/base/Thread.h>
#pragma once

#include <atomic>
#include <mutex>
#include <vector>

// The plug-ins on this computer (VST3, CLAP, LV2, JSFX), looked for on a
// thread of its own: the standard folders and the person's own. What a file
// that is not a VST3 says of itself is asked of the plug-in worker once and
// kept (CyDAW/plugin-catalogue) until the file changes.

namespace cydaw::v2 {

class PluginScan final : private cydaw::base::Thread {
public:
    struct Plugin {
        cydaw::base::Text name;
        cydaw::base::Text vendor;
        cydaw::base::Text kind; // "Fx", "Instrument"…
        cydaw::base::Text subcategory;
        cydaw::base::Text format;
        cydaw::base::File file;
    };

    PluginScan() : cydaw::base::Thread("CyDAW plug-in list") {}
    ~PluginScan() override { stopThread(-1); }

    // The standard folders and these; while one runs, it is not done() at its
    // end when they are not the folders it read.
    void start(cydaw::base::TextList folders);
    [[nodiscard]] bool done() const noexcept { return done_.load() && !again_.load(); }
    [[nodiscard]] bool scanning() const { return isThreadRunning(); }
    [[nodiscard]] std::vector<Plugin> plugins() const;
    [[nodiscard]] int generation() const noexcept { return generation_.load(); }

private:
    void run() override;

    mutable std::mutex mutex_;
    std::vector<Plugin> plugins_;
    cydaw::base::TextList extra_;
    std::atomic<bool> done_ {};
    std::atomic<bool> again_ {};
    std::atomic<int> generation_ {};
};

} // namespace cydaw::v2
