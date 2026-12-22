#pragma once

#include <cydaw/base/File.h>

#include <atomic>
#include <vector>

namespace cydaw::app {

// Ranges are half-open, in timeline order. The worker publishes the result
// fields before setting a terminal state. Only the UI owns the job history.
struct ArrangementRender {
    struct Range { double from, to; };
    struct Output { base::File file; int channels; };
    enum class State { queued, running, cancelling, publishing, completed, cancelled, failed };
    static constexpr int rate = 48000;
    std::vector<Range> ranges;
    base::Text jobId;
    base::File destination;
    base::Text sourceJobId;
    base::File source;
    base::Time modified;
    std::int64_t sourceFrames {};
    bool isolatedTrack {};
    bool stems {}, exclusive {}, analyze {};
    std::atomic<State> state { State::queued };
    std::atomic<double> progress {};
    std::vector<Output> outputs;
    std::int64_t frames {};
    double integratedLufs {}, truePeakDbtp {}, correlation {};
    bool hasCorrelation {};
    base::Text error;

    void cancel()
    {
        auto expected = state.load();
        while (expected == State::queued || expected == State::running)
            if (state.compare_exchange_weak(expected, State::cancelling))
                break;
    }
};

// Fast excerpts of a previously verified stereo master. No live engine or
// instrument state is involved.
base::Result extractPreview(ArrangementRender& job);

// The renderer owns a separate session and drives its prepared sources from
// this thread. Hardware callbacks never enter this scope.
struct OfflineRender {
    inline static thread_local OfflineRender* current {};
    OfflineRender* previous { current };
    bool pluginFailed {};
    OfflineRender() noexcept { current = this; }
    ~OfflineRender() { current = previous; }
    OfflineRender(const OfflineRender&) = delete;
    OfflineRender& operator=(const OfflineRender&) = delete;
};

} // namespace cydaw::app
