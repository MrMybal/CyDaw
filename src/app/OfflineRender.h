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
    // What the file is made of. 32 bits: floating point, in a WAV only.
    int rate { 48'000 };
    int bits { 24 };
    base::Text format { "wav" }; // wav, flac, aiff or ogg (a stem's extension too)
    // Said in a line when it cannot be made (empty: it can).
    [[nodiscard]] base::Text invalidFormat() const
    {
        if (format != "wav" && format != "flac" && format != "aiff" && format != "ogg")
            return "The format is wav, flac, aiff or ogg";
        if (rate != 44'100 && rate != 48'000 && rate != 88'200 && rate != 96'000 && rate != 176'400 && rate != 192'000)
            return "The sample rate is 44100, 48000, 88200, 96000, 176400 or 192000";
        if (bits != 16 && bits != 24 && !(bits == 32 && format == "wav"))
            return "The resolution is 16 or 24 bits, or 32 (floating point) in a WAV";
        return {};
    }
    // What a destination's extension says.
    [[nodiscard]] static base::Text formatOf(const base::File& file)
    {
        const auto extension = file.getFileExtension().toLowerCase();
        return extension == ".flac" ? "flac" : extension == ".aif" || extension == ".aiff" ? "aiff" : extension == ".ogg" ? "ogg" : "wav";
    }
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
    std::atomic<bool> pluginFailed {}; // by any of the threads that render
    OfflineRender() noexcept { current = this; }
    ~OfflineRender() { current = previous; }
    OfflineRender(const OfflineRender&) = delete;
    OfflineRender& operator=(const OfflineRender&) = delete;
};

} // namespace cydaw::app
