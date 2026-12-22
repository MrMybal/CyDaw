#include <cydaw/base/Utilities.h>
#include <cydaw/audio/Sources.h>
#include <cydaw/base/Process.h>
#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#pragma once

#include "WindowsPluginBridge.h"

#include <cydaw/plugins/PluginIsolation.h>


#include <cydaw/plugins/WorkerWake.h>
#include <atomic>
#include <array>
#include <memory>
#include <vector>
#include <functional>

namespace cydaw::plugins { class NativeHostedPlugin; class NativePluginEditor; }
namespace cydaw::midi { class EventBuffer; }

namespace cydaw::app {

class IsolatedPluginHost final {
public:
    // The session's metre, told to every plug-in with the tempo (4/4 until set).
    struct SleepSnapshot {
        bool available {}, sleeping {};
        std::uint32_t processedBlocks {}, skippedBlocks {};
    };
    // Control-thread snapshot only. Reading these counters never wakes a worker.
    [[nodiscard]] SleepSnapshot sleepInfo() const noexcept;
    struct ParameterSnapshot {
        std::uint32_t index {};
        cydaw::base::Text name;
        cydaw::base::Text label;
        float value {};
        bool automatable {};
        bool discrete {};
        bool boolean {};
        // The value as the plug-in shows it ("-6.0 dB", "Hall").
        cydaw::base::Text text;
    };

    struct RealtimeParameterValue {
        std::uint32_t index {};
        float value {};
    };

    struct AudioOutput {
        cydaw::base::Text name;
        int firstChannel {}, channels {};
        bool main {};
    };
    [[nodiscard]] std::vector<AudioOutput> audioOutputs() const;
    IsolatedPluginHost();
    ~IsolatedPluginHost();

    [[nodiscard]] cydaw::base::Result startPlugin(const cydaw::base::File& pluginFile,
                                           double sampleRate,
                                           int maximumBlockSize,
                                           int channelCount, bool instrument = false);
    [[nodiscard]] cydaw::base::Result startPassthroughForTest(const cydaw::base::File& workerExecutable,
                                                       double sampleRate,
                                                       int maximumBlockSize,
                                                       int channelCount);
    [[nodiscard]] cydaw::base::Result startPluginForTest(const cydaw::base::File& workerExecutable,
                                                  const cydaw::base::File& pluginFile,
                                                  double sampleRate,
                                                  int maximumBlockSize,
                                                  int channelCount);
    void stop();
    // Why a slot holds a plug-in that was not started (none: it runs, or its
    // worker ended since).
    enum class Offline { none, missing, failed, notAllowed, stateRefused };
    // A slot without its plug-in: the file, name and state a project gives
    // it are kept, so that saving writes them back and a reload finds them.
    void setOffline(const cydaw::base::File& pluginFile, const cydaw::base::Text& name, const cydaw::base::MemoryBlock& state,
                    Offline reason, const cydaw::base::Text& message);
    [[nodiscard]] Offline offlineReason() const noexcept { return offline_; }
    // Whether the state last given (getState) may miss the latest changes:
    // the plug-in did not answer, or died before it was read again.
    [[nodiscard]] bool stateMayBeStale() const noexcept { return stateMayBeStale_; }
    // How many times its settings were found changed after it said so (a knob
    // turned in its own window), never less.
    [[nodiscard]] std::uint64_t stateEdits() const noexcept { return stateEdits_; }
    void pollWorkerHealth();
    void terminateWorkerForTest();
    [[nodiscard]] cydaw::base::Result getState(cydaw::base::MemoryBlock& destination);
    [[nodiscard]] cydaw::base::Result getCachedState(
        cydaw::base::MemoryBlock& destination) const;
    [[nodiscard]] cydaw::base::Result setState(const cydaw::base::MemoryBlock& state);
    [[nodiscard]] cydaw::base::Result refreshParameters(std::vector<ParameterSnapshot>& destination);
    [[nodiscard]] cydaw::base::Result setParameter(std::uint32_t index, float normalisedValue);
    // The plug-in's own programs (its factory presets, as a host lists them)
    // and the current one; choosing one, then the state is read again.
    [[nodiscard]] cydaw::base::Result getPrograms(cydaw::base::TextList& names, int& current);
    [[nodiscard]] cydaw::base::Result setProgram(int index);
    void publishRealtimeParameters(const RealtimeParameterValue* values,
                                   std::size_t valueCount) noexcept;
    [[nodiscard]] cydaw::base::Result showEditor();
    [[nodiscard]] cydaw::base::Result hideEditor();

    // Called by the audio thread. Returns true only when a fresh processed
    // block was available. An active worker missing its deadline emits silence;
    // a stopped/crashed worker leaves input untouched for safety bypass.
    [[nodiscard]] bool processBlock(cydaw::audio::SampleBuffer<float>& buffer,
                                    int startSample,
                                    int numSamples, double timelineSeconds = 0.0, double tempo = 120.0, bool playing = false,
                                    const cydaw::midi::EventBuffer* midi = nullptr) noexcept;

    [[nodiscard]] bool isRunning() const noexcept;
    [[nodiscard]] cydaw::base::File pluginFile() const;
    [[nodiscard]] cydaw::base::Text pluginName() const;
    [[nodiscard]] cydaw::base::Text statusMessage() const;
    [[nodiscard]] std::uint64_t missedBlockCount() const noexcept;
    [[nodiscard]] int latencySamples() const noexcept;
    // The sample rate and block size its worker was started with (0: none).
    [[nodiscard]] double preparedSampleRate() const noexcept { return sampleRate_; }
    [[nodiscard]] int preparedBlockSize() const noexcept { return blockSize_; }

private:
    cydaw::base::Result startNative(const cydaw::base::File& worker,
        const cydaw::base::File& plugin, double rate, int frames, int channels, bool instrument);
    cydaw::base::Result nativeControl(const std::function<void()>& operation);
    std::unique_ptr<cydaw::plugins::NativeHostedPlugin> native_;
    std::unique_ptr<cydaw::plugins::NativePluginEditor> nativeEditor_;
    std::atomic<cydaw::plugins::NativeHostedPlugin*> nativeActive_{};
    std::atomic<bool> nativePresent_{};
    std::atomic<int> nativeLatency_{};
    void* nativeWorkerHandle_{}; // Owned child handle, Windows test crash injection.
    [[nodiscard]] cydaw::base::Result startWorker(PluginWorkerLaunch launch,
                                           const cydaw::base::File& pluginFile,
                                           bool passthrough,
                                           double sampleRate,
                                           int maximumBlockSize,
                                           int channelCount, bool instrument = false);
    [[nodiscard]] cydaw::base::Result sendCommand(cydaw::plugins::SharedPluginCommand command,
                                           int timeoutMilliseconds = 2'000);
    // A command still running in the worker (one that timed out): its data in
    // the shared block is not written over while it reads it.
    [[nodiscard]] static bool controlBusy(cydaw::plugins::SharedPluginAudio& shared) noexcept;

    cydaw::plugins::WorkerWake wake_;
    cydaw::base::ChildProcess process_;
    cydaw::base::File sharedFile_;
    cydaw::base::File pluginFile_;
    cydaw::base::Text pluginName_;
    cydaw::base::Text lastStatus_;
    std::unique_ptr<cydaw::base::MemoryMappedFile> mapping_;
    std::atomic<cydaw::plugins::SharedPluginAudio*> active_ {};
    std::atomic<int> callbacksInFlight_ {};
    std::atomic<std::uint64_t> missedBlocks_ {};
    std::uint64_t nextSequence_ { 1 };
    std::uint64_t lastOutputSequence_ {};
    std::uint64_t callbackCounter_ {};
    std::uint64_t submittedAtCallback_ {};
    std::uint64_t nextCommandSequence_ { 1 };
    std::atomic<int> pipelineLatencySamples_ {};
    cydaw::base::MemoryBlock cachedState_;
    Offline offline_ { Offline::none };
    bool stateMayBeStale_ {};
    std::uint64_t stateEdits_ {};
    void refreshChangedState();
    // A parameter set since the state was last read: read again once the
    // gesture rests (pollWorkerHealth), not at every notch.
    double stateStaleSince_ {};
    std::array<RealtimeParameterValue,
               cydaw::plugins::maximumSharedAutomationParameters> pendingRealtimeParameters_ {};
    std::size_t pendingRealtimeParameterCount_ {};
    double sampleRate_ {};
    int blockSize_ {};
    // The channels the worker was started with: a block may bring fewer, the
    // next more again (the shared count is what the last block brought).
    int startedChannels_ { 2 };
    // The worker's heartbeat (one per block it answers) and since when it
    // has not moved while blocks wait: a plug-in stuck in its processing.
    std::uint64_t lastHeartbeat_ {};
    double heartbeatSince_ {};

    IsolatedPluginHost(const IsolatedPluginHost&) = delete;
    IsolatedPluginHost& operator=(const IsolatedPluginHost&) = delete;
};

} // namespace cydaw::app
