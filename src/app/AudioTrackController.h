#include <cydaw/audio/SampleBuffer.h>
#include <cydaw/base/Utilities.h>
#include <cydaw/integration/CyAudioCoreDeviceManager.h>
#include <cydaw/midi/Controllers.h>
#include <cydaw/midi/Devices.h>
#include <cydaw/midi/LiveChannels.h>
#include <cydaw/midi/LiveInput.h>
#include <cydaw/audio/Devices.h>
#include <cydaw/audio/Sources.h>
#include <cydaw/integration/SourcePlayer.h>
#include <cydaw/base/Thread.h>
#include <cydaw/integration/AudioFiles.h>
#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#pragma once
#include <cydaw/integration/CyAudioCoreDeviceManager.h>

#include "AudioEdit.h"
#include "DjEngine.h"
#include "FoundryPlayer.h"
#include "IsolatedPluginHost.h"
#include "VirtualAudioBus.h"

#include <cydaw/audio/Transport.h>
#include <cydaw/engine/AutomationCurve.h>
#include <cydaw/engine/ClipLoop.h>
#include <cydaw/engine/AudioBuffer.h>
#include <cydaw/engine/AudioAnalysis.h>
#include <cydaw/engine/MidiEffects.h>
#include <cydaw/engine/NativeDspGraph.h>
#include <cydaw/engine/PolySynthGraph.h>
#include <cydaw/engine/TempoMap.h>
#include <cydaw/engine/VoiceLive.h>
#include <cydaw/realtime/RenderCrew.h>
#include <cydaw/realtime/RtPublisher.h>
#include <cydaw/realtime/SpscRing.h>

#include <functional>

#include <algorithm>
#include <atomic>
#include <array>
#include <cmath>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <vector>

namespace cydaw::app {

struct ArrangementRender;

// The points the audio thread reads: their shape (engine::CurveShape), its
// bend and its handles (engine/AutomationCurve.h).
struct GainAutomationPoint {
    double timeSeconds {};
    float valueDb {};
    int curve {};
    float curveAmount {};
    cydaw::engine::CurveHandles handles {};
};

struct PluginParameterAutomationPoint {
    double timeSeconds {};
    float normalisedValue {};
    int curve {};
    float curveAmount {};
    cydaw::engine::CurveHandles handles {};
};

struct PluginParameterAutomationLane {
    std::size_t pluginIndex {};
    std::uint32_t parameterIndex {};
    std::vector<PluginParameterAutomationPoint> points;
};

class LatencyCompensatingAudioSource final : public cydaw::audio::AudioSource {
public:
    static constexpr int maximumDelaySamples = 131'072;
    static constexpr int maximumChannelCount = 8;

    explicit LatencyCompensatingAudioSource(cydaw::audio::AudioSource& input) noexcept;

    // The channels its delay keeps (its track's format), taken at the next
    // prepare: set while it is out of the mixer.
    void setChannelCount(int channels) noexcept { channelCount_ = cydaw::base::limit(1, maximumChannelCount, channels); }
    void setDelaySamples(int delaySamples) noexcept;
    void requestReset() noexcept;
    [[nodiscard]] int delaySamples() const noexcept;
    void prepareToPlay(int samplesPerBlockExpected, double sampleRate) override;
    void releaseResources() override;
    void getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& bufferToFill) override;

private:
    cydaw::audio::AudioSource& input_;
    cydaw::audio::SampleBuffer<float> delayBuffer_;
    int channelCount_ { 2 };
    std::atomic<int> delaySamples_ {};
    std::atomic<bool> resetRequested_ { true };
    int writePosition_ {};
    int primedSamples_ {};
};

// A delay of whole samples, in place, on as many channels as it was
// prepared for. Its memory is taken when prepared (never on the audio
// thread); a change of length, or a reset, starts it again from silence.
class AudioDelayLine final {
public:
    void prepare(int maximumDelaySamples, int channels = 2);
    void setDelaySamples(int delaySamples) noexcept;
    [[nodiscard]] int delaySamples() const noexcept { return delay_.load(std::memory_order_acquire); }
    [[nodiscard]] int channelCount() const noexcept { return ring_.getNumChannels(); }
    void requestReset() noexcept { reset_.store(true, std::memory_order_release); }
    void process(cydaw::audio::SampleBuffer<float>& buffer, int startSample, int numSamples) noexcept;

private:
    cydaw::audio::SampleBuffer<float> ring_;
    std::atomic<int> delay_ {};
    std::atomic<bool> reset_ { true };
    int write_ {};
};

// A track that other tracks are routed into: the sum of what they send is
// handed to it, on the audio thread, just before it renders a block, and
// joins its own sound before its devices.
class RoutedInputReceiver {
public:
    // Its main input and three more (a sidechain, a second source).
    static constexpr std::size_t maximumBuses = 4;
    virtual ~RoutedInputReceiver() = default;
    // `buses[k]`: what reaches input k this block (`numSamples` from 0), or
    // null. The main input's joins the track's own sound; the others are
    // the graph's extra audio inputs.
    virtual void setRoutedInputs(const cydaw::audio::SampleBuffer<float>* const* buses, int numSamples) noexcept = 0;
    virtual std::span<const float* const> instrumentOutput(std::uint32_t, int) noexcept { return {}; }
    // What reaches each input lately: its peak, falling by half every
    // 0.2 s (at 48 kHz) when nothing comes, for the meters.
    [[nodiscard]] float inputLevel(const std::size_t bus) const noexcept
    {
        return bus < maximumBuses ? inputLevels_[bus].load(std::memory_order_relaxed) : 0.0f;
    }

protected:
    void measureRoutedInputs(const cydaw::audio::SampleBuffer<float>* const* buses, const int numSamples) noexcept
    {
        if (buses == nullptr || numSamples <= 0)
            return;
        const auto fall = std::pow(0.5f, static_cast<float>(numSamples) / 9'600.0f);
        for (std::size_t bus = 0; bus < maximumBuses; ++bus) {
            auto level = inputLevels_[bus].load(std::memory_order_relaxed) * fall;
            if (const auto* buffer = buses[bus]; buffer != nullptr && buffer->getNumSamples() > 0)
                level = std::max(level, buffer->getMagnitude(0, std::min(numSamples, buffer->getNumSamples())));
            inputLevels_[bus].store(level, std::memory_order_relaxed);
        }
    }

private:
    std::array<std::atomic<float>, maximumBuses> inputLevels_ {};
};

struct ExternalSynthSetup;
struct ExternalSynthState;
class MidiOuts;
class SongMidiClock;
class MasterOutputAudioSource;
class GainPanAudioSource final : public cydaw::audio::AudioSource, public RoutedInputReceiver {
public:
    static constexpr std::size_t maximumPluginCount = 8;

    explicit GainPanAudioSource(cydaw::audio::AudioSource& input) noexcept;
    // With where the block `input` has just rendered lies on the timeline.
    GainPanAudioSource(cydaw::audio::AudioSource& input, const cydaw::audio::BlockTimeline& timeline) noexcept;
    explicit GainPanAudioSource(cydaw::audio::AudioTransportSource& input) noexcept;
    ~GainPanAudioSource() override;

    // The song, for the plug-ins (a launched clip has a time of its own).
    void setGate(const cydaw::audio::TransportGate* gate) noexcept { gate_ = gate; }
    // A mode's session in place of the track's transport.
    void setExternalTimeline(const cydaw::audio::BlockTimeline* timeline) noexcept { external_ = timeline; }
    // How late what enters its devices is (what is routed into it, its
    // instrument): its lanes are read that far behind the transport.
    void setSourceLatency(int samples) noexcept { sourceLatency_.store(std::max(0, samples), std::memory_order_relaxed); }
    void setExternalInput(cydaw::audio::AudioSource* source) noexcept { externalInput_.store(source); }
    void setGain(float linearGain) noexcept;
    void setPan(float pan) noexcept;
    // What enters it lately (its clips, what it monitors, what is routed
    // into its main input), before its devices: a falling peak, for its
    // input meter.
    [[nodiscard]] float soundInLevel() const noexcept { return soundInLevel_.load(std::memory_order_relaxed); }
    // Its pan as it is now: a clip's pan lane moves it, else its knob.
    [[nodiscard]] float pan() const noexcept
    {
        return panAutomated_.load(std::memory_order_relaxed) ? automatedPan_.load(std::memory_order_relaxed)
                                                              : pan_.load(std::memory_order_relaxed);
    }
    // Its track's format: the channels its devices, its sends before the
    // fader and its input delay carry. Taken at the next prepare: set while
    // it is out of the mixer. The pan turns down the far side's speakers; a
    // mono track's is applied where the mixer spreads it.
    void setChannelCount(int channels) noexcept;
    [[nodiscard]] int channelCount() const noexcept { return graphChannelCount_; }
    // Its volume lane, in one of several slots: what a launched clip brings
    // is ready before it plays, and heard with its first note.
    static constexpr std::size_t automationSlots = 3;
    void setAutomation(std::shared_ptr<const std::vector<GainAutomationPoint>> automation, std::size_t slot = 0);
    void selectAutomation(std::size_t slot) noexcept { automationSlot_.store(slot, std::memory_order_relaxed); }
    // A pan lane (values -1..1 in the points' valueDb), on the same clock as
    // the volume's; empty: the pan knob.
    void setPanAutomation(std::shared_ptr<const std::vector<GainAutomationPoint>> lane);
    void setPluginAutomation(
        std::shared_ptr<const std::vector<PluginParameterAutomationLane>> automation);
    void setDrive(float driveDb) noexcept;
    void setFilterCutoff(float cutoffHz) noexcept;
    // Every card of a kind changed in the playing graph (control threads).
    void updateGraphNodes(cydaw::engine::NativeDspNodeKind kind,
                          const std::function<void(cydaw::engine::NativeDspNodeParameters&)>& change) noexcept;
    [[nodiscard]] cydaw::base::Result setNativeDspGraph(
        const cydaw::engine::NativeDspGraph& graph);
    [[nodiscard]] cydaw::base::Result updateNativeDspParameters(
        const cydaw::engine::NativeDspGraph& graph);
    [[nodiscard]] std::size_t nativeDspNodeCount() const noexcept;
    [[nodiscard]] bool tryPopLevels(cydaw::engine::LevelFrame& frame) noexcept;
    // The chain's control nodes and what each put out last block — an LFO's
    // position, a range node's mapped value. Read on the message thread.
    [[nodiscard]] std::vector<std::pair<std::uint64_t, float>>
        controlValues() const;
    // The loudest each plug-in gave out since it was last asked, in its order.
    void takePluginPeaks(std::vector<float>& left, std::vector<float>& right)
    {
        const auto count = std::min(pluginCount_.load(std::memory_order_acquire), maximumPluginCount);
        left.assign(count, 0.0f);
        right.assign(count, 0.0f);
        for (std::size_t index = 0; index < count; ++index) {
            left[index] = pluginPeaks_[index * 2].exchange(0.0f, std::memory_order_relaxed);
            right[index] = pluginPeaks_[index * 2 + 1].exchange(0.0f, std::memory_order_relaxed);
        }
    }
    [[nodiscard]] std::size_t nodeReadings(const std::uint64_t node, float* into, const std::size_t count) const
    {
        return nativeGraphSet_.load(std::memory_order_acquire) ? nativeGraph_.nodeReadings(node, into, count) : 0;
    }
    void takeNodePeaks(const std::uint64_t* nodes, std::size_t count, float* left, float* right) const
    {
        if (nativeGraphSet_.load(std::memory_order_acquire)) {
            nativeGraph_.takeNodePeaks(nodes, count, left, right);
        } else {
            std::fill_n(left, count, 0.0f);
            std::fill_n(right, count, 0.0f);
        }
    }
    // Signals of the chain's nodes, for the device panel's displays.
    void setNodeTaps(const std::vector<NativeDspRuntime::TapRequest>& taps) noexcept
    {
        nativeGraph_.setTaps(taps);
    }
    // The chain's parameters that follow the timeline.
    void setNativeAutomation(std::vector<NativeDspRuntime::AutomationLane> lanes)
    {
        nativeGraph_.setAutomation(std::move(lanes));
    }
    [[nodiscard]] bool nativeResting() const noexcept
    {
        return nativeGraphSet_.load(std::memory_order_acquire) && nativeGraph_.resting();
    }
    [[nodiscard]] bool readNodeTap(std::uint64_t nodeId, bool input,
                                   cydaw::engine::AudioAnalysisFrame& frame) const noexcept
    {
        return nativeGraph_.readTap(nodeId, input, frame);
    }
    [[nodiscard]] cydaw::base::Result addPlugin(const cydaw::base::File& pluginFile,
                                         double sampleRate,
                                         int maximumBlockSize,
                                         int channelCount,
                                         std::size_t* pluginIndex = nullptr);
    // A slot whose plug-in is not started (IsolatedPluginHost::setOffline).
    [[nodiscard]] cydaw::base::Result addPluginHost(std::unique_ptr<IsolatedPluginHost> host, std::size_t* pluginIndex = nullptr);
    // Started again, from `from` when it is named (the plug-in found
    // elsewhere), with its state unless it is to start afresh. A plug-in
    // that refuses its state is not put in the slot: the state is kept.
    cydaw::base::Result reloadPlugin(std::size_t pluginIndex, double sampleRate, int blockSize, int channels,
                                     const cydaw::base::File& from = {}, bool keepState = true);
    // whileHeld: run while no block plays the plug-ins (their automation
    // lanes renumbered with them).
    void removePlugin(std::size_t pluginIndex, const std::function<void()>& whileHeld = {});
    void clearPlugins();
    [[nodiscard]] bool movePlugin(std::size_t pluginIndex, int direction, const std::function<void()>& whileHeld = {});
    void pollPluginHealth();
    // Their settings found changed since the last call (IsolatedPluginHost).
    [[nodiscard]] bool takePluginEdits();
    // The device's rate or block size changed: the workers started with
    // others start again (their state kept). Whether one did.
    bool followDevice(double sampleRate, int blockSize, int channels);
    [[nodiscard]] cydaw::base::Result getPluginState(std::size_t pluginIndex,
                                              cydaw::base::MemoryBlock& destination);
    [[nodiscard]] cydaw::base::Result getCachedPluginState(
        std::size_t pluginIndex,
        cydaw::base::MemoryBlock& destination) const;
    [[nodiscard]] cydaw::base::Result setPluginState(std::size_t pluginIndex,
                                              const cydaw::base::MemoryBlock& state);
    [[nodiscard]] cydaw::base::Result showPluginEditor(std::size_t pluginIndex);
    [[nodiscard]] cydaw::base::Result refreshPluginParameters(
        std::size_t pluginIndex,
        std::vector<IsolatedPluginHost::ParameterSnapshot>& destination);
    [[nodiscard]] cydaw::base::Result setPluginParameter(std::size_t pluginIndex,
                                                  std::uint32_t parameterIndex,
                                                  float normalisedValue);
    [[nodiscard]] std::size_t pluginCount() const noexcept;
    [[nodiscard]] IsolatedPluginHost* pluginHost(std::size_t pluginIndex) noexcept;
    [[nodiscard]] const IsolatedPluginHost* pluginHost(std::size_t pluginIndex) const noexcept;
    [[nodiscard]] int totalPluginLatencySamples() const noexcept;
    // What the track's sound is late by: its graph's effects (look-aheads,
    // oversamplers) and its plugins'. Control thread.
    [[nodiscard]] int totalLatencySamples() const noexcept;
    void prepareToPlay(int samplesPerBlockExpected, double sampleRate) override;
    void releaseResources() override;
    void getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& bufferToFill) override;
    void setRoutedInputs(const cydaw::audio::SampleBuffer<float>* const* buses, int numSamples) noexcept override
    {
        measureRoutedInputs(buses, numSamples);
        for (std::size_t bus = 0; bus < maximumBuses; ++bus)
            routedInputs_[bus] = buses != nullptr ? buses[bus] : nullptr;
        routedSamples_ = numSamples;
    }
    // Sends taken before the fader read the sound as it was then, while
    // anything is sent that way.
    void setKeepPreFader(bool keep) noexcept { keepPreFader_.store(keep, std::memory_order_relaxed); }
    // A track muted (or out of the solo) sends nothing, before the fader either.
    void setSendsAudible(bool audible) noexcept { sendsAudible_.store(audible, std::memory_order_relaxed); }
    [[nodiscard]] bool sendsAudible() const noexcept { return sendsAudible_.load(std::memory_order_relaxed); }
    // Its own sound held back by the latency of what is routed into it, so
    // the two meet in time (plugin latency compensation through buses).
    void setInputDelaySamples(int delaySamples) noexcept { inputDelay_.setDelaySamples(delaySamples); }
    void resetInputDelay() noexcept { inputDelay_.requestReset(); }
    // The last block's sound before the fader, on the audio thread right
    // after rendering it; null when not kept.
    [[nodiscard]] const cydaw::audio::SampleBuffer<float>* preFader() const noexcept { return preFaderValid_ ? &preFader_ : nullptr; }
    // Updated only with the device callback stopped or its lock held.
    void setBounceTap(MasterOutputAudioSource* tap, bool preFader) noexcept
    {
        bounceTap_.store(tap, std::memory_order_release);
        bouncePreFader_ = preFader;
    }

private:
    std::atomic<MasterOutputAudioSource*> bounceTap_ {};
    bool bouncePreFader_ {};
    std::array<const cydaw::audio::SampleBuffer<float>*, maximumBuses> routedInputs_ {};
    int routedSamples_ {};
    std::atomic<bool> keepPreFader_ {};
    std::atomic<bool> sendsAudible_ { true };
    cydaw::audio::SampleBuffer<float> preFader_;
    bool preFaderValid_ {};
    AudioDelayLine inputDelay_;
    [[nodiscard]] bool processNativeDspGraph(
        const cydaw::audio::AudioSourceChannelInfo& bufferToFill, const cydaw::audio::BlockTimeline& timeline) noexcept;
    void processPlugins(const cydaw::audio::AudioSourceChannelInfo& bufferToFill, bool timed, int& late) noexcept;
    // Its gain, its balance and their lanes (`timeline`: where the block lies
    // there, null when it has none).
    void applyLevels(const cydaw::audio::AudioSourceChannelInfo& bufferToFill, const cydaw::audio::BlockTimeline* timeline) noexcept;
    void publishLevels(const cydaw::audio::AudioSourceChannelInfo& bufferToFill) noexcept;

    std::atomic<cydaw::audio::AudioSource*> externalInput_ {};
    cydaw::audio::AudioSource& input_;
    const cydaw::audio::BlockTimeline* timeline_ {};
    const cydaw::audio::BlockTimeline* external_ {};
    const cydaw::audio::TransportGate* gate_ {};
    cydaw::audio::TimelineTrail trail_;
    std::atomic<int> sourceLatency_ {};
    // Each channel's level as the last block left it, and the volume lane's.
    std::array<float, LatencyCompensatingAudioSource::maximumChannelCount> levels_ {};
    bool levelsSet_ {};
    std::vector<float> laneGains_ = std::vector<float>(512);
    std::atomic<float> gain_ { 1.0f };
    std::atomic<float> pan_ {};
    std::atomic<float> soundInLevel_ {};
    // Automation lanes are rebuilt on the message thread and borrowed by the
    // callback: a lane edit during playback must never free the old vector
    // inside the block that is still reading it.
    std::array<cydaw::realtime::RtPublisher<std::vector<GainAutomationPoint>>, automationSlots> automation_;
    std::atomic<std::size_t> automationSlot_ {};
    cydaw::realtime::RtPublisher<std::vector<GainAutomationPoint>> panAutomation_;
    std::atomic<float> automatedPan_ {};
    std::atomic<bool> panAutomated_ {};
    cydaw::realtime::RtPublisher<std::vector<PluginParameterAutomationLane>>
        pluginAutomation_;
    std::atomic<float> driveDb_ {};
    std::atomic<float> filterCutoffHz_ { 20'000.0f };
    std::array<float, 64> filterState_ {};
    // The chain runs the runtime a bus or an instrument's chain runs. The
    // engine compiler this used directly skips every control node and knows
    // nothing of modulations: an LFO dropped on a knob of an audio track was
    // compiled nowhere, and the track had nothing to report for the ring.
    NativeDspRuntime nativeGraph_;
    // Until a chain is set the legacy drive and filter shape the track.
    std::atomic<bool> nativeGraphSet_ {};
    cydaw::engine::NativeDspGraph nativeGraphDescription_;
    int maximumBlockSize_ { 512 };
    int graphChannelCount_ { 2 };
    std::array<std::unique_ptr<IsolatedPluginHost>, maximumPluginCount> pluginHosts_;
    // The device format each slot's worker was last started again for.
    std::array<std::pair<double, int>, maximumPluginCount> followTried_ {};
    std::uint64_t pluginEditsSeen_ {};
    // The loudest each plug-in gave out since asked (two channels), for the
    // device panel's meters.
    std::array<std::atomic<float>, maximumPluginCount * 2> pluginPeaks_ {};
    std::atomic<std::size_t> pluginCount_ {};
    std::atomic<bool> pluginsAvailable_ { true };
    std::atomic<int> pluginCallbacksInFlight_ {};
    cydaw::realtime::SpscRing<cydaw::engine::LevelFrame, 8> levelFrames_;
    cydaw::engine::LevelGatherer gathered_;
    double sampleRate_ { 48'000.0 };
};

// The tracks mixed into the master, each through its outputs: the master,
// other tracks (a bus is a track that others are routed into) or an output
// of the sound card directly, each at its level. A track renders after
// every track routed into it; one routed nowhere goes to the master. Each
// track renders in its own format (mono to 7.1) and converts into what it
// goes to (the master is stereo). Inputs are added and removed as with
// audio::MixerAudioSource; the routing is published by the controller.
class TrackMixer final : public cydaw::audio::AudioSource, public DirectOutputSource {
public:
    static constexpr std::size_t buses = RoutedInputReceiver::maximumBuses;
    static constexpr int maximumChannels = LatencyCompensatingAudioSource::maximumChannelCount;
    static constexpr std::size_t maximumDirectOutputs = VirtualBusRouter::maximumBusCount;
    struct Output {
        cydaw::audio::AudioSource* destination {}; // null: the master (or a hardware output)
        float gain { 1.0f };
        std::uint32_t bus {};              // which of the destination's inputs
        bool preFader {};
        // Held back to meet the latest of what reaches the destination; null
        // when it needs nothing beyond its track's own delay.
        std::shared_ptr<AudioDelayLine> delay;
        int channels { 2 };                // the destination's format
        int hardware { -1 };               // a slot of the plan's hardware outputs
        std::uint32_t instrumentBus {};    // 0: track output, otherwise a plugin output port
        // The level it was heard at, where the next one starts from; kept
        // from a plan to the next. The audio thread's.
        std::shared_ptr<float> heard;
    };
    struct Entry {
        cydaw::audio::AudioSource* source {};
        RoutedInputReceiver* receiver {};
        GainPanAudioSource* fader {};      // where its sound before the fader is kept
        std::vector<Output> outputs;       // empty: the master
        int channels { 2 };                // its own format
        int captureLatency {};
        // How many tracks its sound goes through before it at most: those of
        // one level do not wait for each other.
        int level {};
    };
    // An output bus tracks go to directly: its channels, and whether they
    // join before its effects or after them.
    struct HardwareSlot {
        std::uint64_t busId {};
        int channels { 2 };
        bool beforeEffects {};
    };
    struct Plan {
        std::vector<Entry> entries; // senders before what they are routed into
        std::vector<HardwareSlot> hardware;
    };

    TrackMixer();
    void addInputSource(cydaw::audio::AudioSource* source, bool deleteWhenRemoved);
    void removeInputSource(cydaw::audio::AudioSource* source);
    void setPlan(std::shared_ptr<const Plan> plan);
    using OfflineTap = std::function<void(const cydaw::audio::AudioSource*, const cydaw::audio::SampleBuffer<float>&, int)>;
    void setOfflineTap(OfflineTap tap) { offlineTap_ = std::move(tap); }
    void withIdleMixer(const std::function<void()>& operation)
    {
        const cydaw::base::ScopedLock lock(lock_);
        operation();
    }

    void prepareToPlay(int samplesPerBlockExpected, double sampleRate) override;
    void releaseResources() override;
    void getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& bufferToFill) override;
    [[nodiscard]] const cydaw::audio::SampleBuffer<float>* directOutput(std::uint64_t busId, int numSamples,
                                                               bool beforeEffects) noexcept override;
    void finishDirectOutputs() noexcept override { directSamples_ = 0; }
    // How many threads render beside the callback's (0: it does it all).
    // They help only with what costs more than waking them; what is heard is
    // the same to the sample.
    void setHelpers(int count);
    [[nodiscard]] int helpers() const noexcept { return helpers_.load(std::memory_order_relaxed); }
    // Of the last block's tracks, how many were rendered beside each other.
    [[nodiscard]] int renderedTogether() const noexcept { return together_.load(std::memory_order_relaxed); }

private:
    [[nodiscard]] int indexOf(const cydaw::audio::AudioSource* source) const noexcept;
    // A track's own sound, into its buffer: on any of the threads.
    void renderInput(int index, RoutedInputReceiver* receiver, int channels, int frames) noexcept;
    struct Batch;

    cydaw::base::CriticalSection lock_;
    OfflineTap offlineTap_;
    std::vector<cydaw::audio::AudioSource*> inputs_;
    // Each track's sound and what reaches each of its inputs, in buffers of
    // the widest format; the block reads them through views of its own.
    std::vector<cydaw::audio::SampleBuffer<float>> rendered_;
    std::vector<cydaw::audio::SampleBuffer<float>> routed_;
    std::vector<cydaw::audio::SampleBuffer<float>> routedViews_;
    std::vector<char> routedUsed_;
    std::vector<char> done_;
    cydaw::audio::SampleBuffer<float> delayed_;
    // What the tracks routed to the sound card's outputs left this block.
    std::array<cydaw::audio::SampleBuffer<float>, maximumDirectOutputs> direct_;
    std::array<cydaw::audio::SampleBuffer<float>, maximumDirectOutputs> directViews_;
    std::array<std::uint64_t, maximumDirectOutputs> directBus_ {};
    std::array<char, maximumDirectOutputs> directBefore_ {};
    std::array<char, maximumDirectOutputs> directUsed_ {};
    int directSamples_ {};
    cydaw::realtime::RtPublisher<Plan> plan_;
    double sampleRate_ { 48'000.0 };
    int blockSize_ { 512 };
    bool prepared_ {};
    // One track of the level being rendered.
    struct Turn {
        int input {};
        const Entry* entry {};
    };
    std::vector<Turn> turns_;    // in the plan's order
    std::vector<int> longest_;   // the same, the longest first
    std::vector<float> cost_;    // what each input took lately, in microseconds
    cydaw::realtime::RenderCrew crew_;
    std::atomic<int> helpers_ {};
    std::atomic<int> together_ {};
};

class InputRecorder final : public cydaw::audio::DeviceCallback {
public:
    InputRecorder();
    ~InputRecorder() override;

    // The take begins with the first block the song plays. What comes in is
    // `latencySamples` behind what is heard being played along with: so many
    // frames are left out, and its first one belongs to takeStart().
    [[nodiscard]] cydaw::base::Result start(const cydaw::base::File& destination, int latencySamples = 0);
    void stop();
    [[nodiscard]] bool isRecording() const noexcept;
    // Where the last take begins on the song, in seconds, once it has.
    [[nodiscard]] std::optional<double> takeStart() const noexcept;
    [[nodiscard]] int droppedBlockCount() const noexcept;
    // Where the block just rendered lies (called after the mix).
    void setTimeline(const cydaw::audio::BlockTimeline* timeline) noexcept { timeline_ = timeline; }
    void setInputBus(
        std::optional<VirtualAudioBus> bus,
        cydaw::engine::NativeDspGraph graph = makePassthroughAudioGraph());
    // Where the input buses are taken as they are heard (the router runs
    // them earlier in the same callback), and which side of their effects.
    void setRouter(const VirtualBusRouter* router) noexcept { router_ = router; }
    void setAfterEffects(bool afterEffects) noexcept { afterEffects_.store(afterEffects, std::memory_order_release); }

    void audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                          int numInputChannels,
                                          float* const* outputChannelData,
                                          int numOutputChannels,
                                          int numSamples,
                                          const cydaw::audio::DeviceCallbackContext& context) override;
    void audioDeviceAboutToStart(cydaw::audio::Device* device) override;
    void audioDeviceStopped() override;

private:
    std::unique_ptr<cydaw::audio::AudioFormatWriter::ThreadedWriter> threadedWriter_;
    std::atomic<cydaw::audio::AudioFormatWriter::ThreadedWriter*> activeWriter_ {};
    std::atomic<int> callbacksInFlight_ {};
    std::atomic<double> sampleRate_ {};
    std::atomic<int> inputChannelCount_ {};
    std::atomic<int> recordingChannelCount_ {};
    std::atomic<int> droppedBlocks_ {};
    const cydaw::audio::BlockTimeline* timeline_ {};
    std::atomic<double> takeStart_ {};
    std::atomic<bool> begun_ {};
    std::atomic<int> latency_ {};
    int leftOut_ {}; // the audio thread's: frames still to leave out
    cydaw::realtime::RtPublisher<VirtualAudioBus> inputBus_;
    const VirtualBusRouter* router_ {};
    std::atomic<bool> afterEffects_ { true };
    cydaw::audio::SampleBuffer<float> routedInputBuffer_;
    NativeDspRuntime inputBusGraph_;
};

// A loop auditioned at the project's tempo (the sound library): stretched
// beforehand, played over and over from the device's callback, in step with
// the transport while it plays. The mix is wrapped in a clock (ClockStart
// before it, this source after it) so the message thread can read the
// transport's position together with the block it belongs to.
class LoopAuditionSource final : public cydaw::audio::AudioSource {
public:
    struct Loop {
        std::uint64_t generation {};
        // At the device's rate, `frames` long: `beats` beats at `tempo`
        // (shared by the loops that only move it in step again).
        std::shared_ptr<const std::vector<std::vector<float>>> channels;
        std::int64_t frames {};
        int beats { 1 };
        double tempo { 120.0 };
        double rate { 48'000.0 };
        // In step with the transport: its position when the clock stood at
        // `clockFrames`, and how late the mix is heard.
        bool sync {};
        std::int64_t clockFrames {};
        double positionSeconds {};
        double latencySeconds {};
        // Not in step: the frame of the loop it starts from.
        std::int64_t startFrame {};
    };
    // Before the mix: a block begins.
    class ClockStart final : public cydaw::audio::AudioSource {
    public:
        explicit ClockStart(LoopAuditionSource& owner) noexcept : owner_(owner) {}
        void prepareToPlay(int, double) override {}
        void releaseResources() override {}
        void getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& info) override
        {
            owner_.sequence_.fetch_add(1, std::memory_order_acq_rel);
            info.clearActiveBufferRegion();
        }

    private:
        LoopAuditionSource& owner_;
    };

    explicit LoopAuditionSource(const std::atomic<float>& gainDb) noexcept : gainDb_(gainDb) {}
    [[nodiscard]] ClockStart& clockStart() noexcept { return clockStart_; }
    void play(std::shared_ptr<const Loop> loop) { loop_.store(std::move(loop)); }
    void stop() { loop_.store(nullptr); }
    [[nodiscard]] bool playing() const noexcept { return playing_.load(std::memory_order_acquire); }
    // Where in the loop it is, 0..1.
    [[nodiscard]] double fraction() const noexcept { return fraction_.load(std::memory_order_relaxed); }
    [[nodiscard]] double sampleRate() const noexcept { return rate_.load(std::memory_order_acquire); }
    // The clock: frames the device has played, and its sequence (odd while
    // a block is being made). False when it did not hold still.
    [[nodiscard]] bool clock(std::int64_t& frames, const std::function<void()>& readWithIt) const;

    void prepareToPlay(int, double sampleRate) override { rate_.store(std::max(1.0, sampleRate), std::memory_order_release); }
    void releaseResources() override {}
    void getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& info) override;

private:
    const std::atomic<float>& gainDb_;
    ClockStart clockStart_ { *this };
    cydaw::realtime::RtPublisher<Loop> loop_;
    std::atomic<std::uint64_t> sequence_ {};
    std::atomic<std::int64_t> frames_ {};
    std::atomic<double> rate_ { 48'000.0 };
    std::atomic<bool> playing_ {};
    std::atomic<double> fraction_ {};
    // The audio thread's own.
    std::uint64_t generation_ {};
    std::int64_t phase_ {};
};

class MasterOutputAudioSource final : public cydaw::audio::AudioSource {
public:
    MasterOutputAudioSource(cydaw::audio::AudioSource& input, cydaw::audio::TransportGate& gate);
    ~MasterOutputAudioSource() override;

    // What the mix is late by (its tracks' compensation, the master's own
    // devices) is skipped, so the file starts with the song's first sample.
    // It begins with the first block that has taken what is asked of the
    // transport in the same TransportGate::Together.
    [[nodiscard]] cydaw::base::Result startCapture(const cydaw::base::File& destination,
                                             double durationSeconds, int skipSamples = 0);
    // Control only, after capture publication is detached; includes final I/O status.
    cydaw::audio::AudioFormatWriter::ThreadedWriter::Result stopCapture();
    [[nodiscard]] bool isCapturing() const noexcept;
    [[nodiscard]] bool captureComplete() const noexcept;
    [[nodiscard]] double captureProgress() const noexcept;
    [[nodiscard]] int droppedBlockCount() const noexcept;
    void captureBlock(const cydaw::audio::AudioSourceChannelInfo& info) noexcept;
    void setExternalCapture(bool external) noexcept { externalCapture_ = external; }
    // Told each block, before anything renders (set once, before it plays).
    void setMidiClock(SongMidiClock* clock) noexcept { midiClock_ = clock; }
    [[nodiscard]] bool tryPopLevels(cydaw::engine::LevelFrame& frame) noexcept;
    void setGain(float linearGain) noexcept;
    void setGainAutomation(std::vector<NativeDspRuntime::AutomationPoint> points) {
        gainAutomation_.store(std::make_shared<const std::vector<NativeDspRuntime::AutomationPoint>>(std::move(points)));
    }
    // The master track's devices, before its fader: what its graph does to
    // the tracks mixed. Passes the sound as it is while it has none.
    cydaw::base::Result setChainGraph(const cydaw::engine::NativeDspGraph& graph);
    cydaw::base::Result updateChainParameters(const cydaw::engine::NativeDspGraph& graph);
    [[nodiscard]] NativeDspRuntime& chain() noexcept { return chain_; }
    [[nodiscard]] const NativeDspRuntime& chain() const noexcept { return chain_; }
    // ---- The session's transport: every track follows it ----
    void play(bool on) noexcept { control_.play(on); }
    void seek(double seconds) noexcept { control_.seek(seconds); }
    [[nodiscard]] bool plays() const noexcept { return control_.plays(); }
    // Where the song is and what the session's clock says, together: the
    // clock is set where the song is sent, then goes on over the loop's
    // returns. It counts frames at `rate`.
    struct Place {
        double song {};
        std::int64_t clock {};
        double rate { 48'000.0 };
    };
    [[nodiscard]] Place place() const noexcept;
    // Where the song is as something is heard, played or let go: at that
    // moment of the steady clock, `lateSeconds` before. Any thread.
    [[nodiscard]] double songAt(std::uint64_t nanoseconds, double lateSeconds) const noexcept;
    // The block being rendered, or rendered last. The audio thread's.
    [[nodiscard]] const cydaw::audio::BlockTimeline& block() const noexcept { return block_; }
    // The clock in seconds: what the master's launcher clip follows.
    [[nodiscard]] double clock() const noexcept
    {
        const auto now = place();
        return static_cast<double>(now.clock) / now.rate;
    }
    // A mode's session in place of the transport.
    void setExternalTimeline(const cydaw::audio::BlockTimeline* timeline) noexcept { external_ = timeline; }
    // How late the tracks' mix is: the master's lanes are read that far behind.
    void setMixLatency(int samples) noexcept { mixLatency_.store(std::max(0, samples), std::memory_order_relaxed); }
    void setTempoMap(const std::shared_ptr<const cydaw::engine::TempoMap>& tempo) { tempo_.store(tempo); }
    // How late the master's devices make the mix (look-aheads).
    [[nodiscard]] int chainLatencySamples() const noexcept
    {
        return chainActive_.load(std::memory_order_acquire) ? chain_.latencySamples() : 0;
    }

    void prepareToPlay(int samplesPerBlockExpected, double sampleRate) override;
    void releaseResources() override;
    void getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& bufferToFill) override;

private:
    void publishLevels(const cydaw::audio::AudioSourceChannelInfo& bufferToFill) noexcept;
    // Where the block lies on the song: orders taken, the loop followed.
    [[nodiscard]] cydaw::audio::BlockTimeline nextBlock(int frames, double rate) noexcept;
    void blockDone(int frames, double rate) noexcept;
    // Its devices and its fader.
    void processMaster(const cydaw::audio::AudioSourceChannelInfo& bufferToFill, double rate) noexcept;

    cydaw::audio::AudioSource& input_;
    cydaw::audio::TransportGate& gate_;
    cydaw::audio::TransportControl control_;
    const cydaw::audio::BlockTimeline* external_ {};
    std::atomic<int> mixLatency_ {};
    // The audio thread's.
    std::int64_t song_ {};
    std::int64_t clockFrame_ {};
    double frameRate_ { 48'000.0 };
    bool running_ {};
    cydaw::audio::BlockTimeline block_;
    float level_ { 1.0f };
    bool levelSet_ {};
    std::vector<float> laneGains_ = std::vector<float>(512);
    // The place as published (odd version: being written).
    std::atomic<std::uint64_t> placeVersion_ {};
    std::atomic<double> publishedSong_ {};
    std::atomic<std::int64_t> publishedClock_ {};
    std::atomic<std::uint64_t> publishedNanoseconds_ {}; // when that is
    std::atomic<bool> publishedRunning_ {};
    std::unique_ptr<cydaw::audio::AudioFormatWriter::ThreadedWriter> threadedWriter_;
    std::atomic<cydaw::audio::AudioFormatWriter::ThreadedWriter*> activeWriter_ {};
    std::atomic<int> callbacksInFlight_ {};
    std::atomic<double> sampleRate_ {};
    cydaw::realtime::RtPublisher<cydaw::engine::TempoMap> tempo_;
    std::atomic<std::uint64_t> captureSerial_ {};
    std::atomic<std::int64_t> targetSamples_ {};
    std::atomic<std::int64_t> capturedSamples_ {};
    std::atomic<std::int64_t> skipSamples_ {};
    std::atomic<bool> captureComplete_ {};
    std::atomic<int> droppedBlocks_ {};
    bool externalCapture_ {}; // changed under the device callback lock
    SongMidiClock* midiClock_ {};
    cydaw::realtime::SpscRing<cydaw::engine::LevelFrame, 8> levelFrames_;
    cydaw::engine::LevelGatherer gathered_;
    std::atomic<float> gain_ { 1.0f };
    cydaw::realtime::RtPublisher<std::vector<NativeDspRuntime::AutomationPoint>> gainAutomation_;
    NativeDspRuntime chain_;
    std::atomic<bool> chainActive_ {};
    std::atomic<int> blockSize_ { 512 };
};

class AudioTrackController final {
public:
    // The launcher's rows: as many as a large project brings (Bitwig's
    // can have hundreds).
    static constexpr int maximumLauncherScenes = 256;
    static constexpr std::size_t maximumAudioClipsPerTrack = 1'024;
    static constexpr std::size_t maximumAudioTakesPerClip = 32;

    enum class LaunchQuantization : int {
        none = 0,
        quarterBeat,
        halfBeat,
        oneBeat,
        oneBar
    };

    struct MidiSynthEngineCurves;
    // A point of a note's expression: where along the note (0 its start, 1
    // its end) and the value there (semitones for the pitch, dB for the gain);
    // how the way to the next point bends (0 straight; toward 1 quick then
    // settling, as a glide arrives; toward -1 slow then quick).
    struct NoteExpressionPoint {
        float position {};
        float value {};
        float bend {};

        [[nodiscard]] bool operator==(const NoteExpressionPoint&) const = default;

        // A part of a segment (0..1) once bent.
        [[nodiscard]] static float bent(const float part, const float bend) noexcept
        {
            const auto u = std::clamp(part, 0.0f, 1.0f);
            if (bend > 1.0e-4f)
                return 1.0f - std::pow(1.0f - u, 1.0f + 3.0f * std::min(bend, 1.0f));
            if (bend < -1.0e-4f)
                return std::pow(u, 1.0f + 3.0f * std::min(-bend, 1.0f));
            return u;
        }
        // A curve's value at a place along its note (0..1): the first
        // point's before it, the last one's after it.
        [[nodiscard]] static float valueAt(const std::vector<NoteExpressionPoint>& points, const float position) noexcept
        {
            if (points.empty())
                return 0.0f;
            if (position <= points.front().position)
                return points.front().value;
            for (std::size_t index = 1; index < points.size(); ++index)
                if (position <= points[index].position) {
                    const auto& a = points[index - 1];
                    const auto& b = points[index];
                    const auto part = (position - a.position) / std::max(1.0e-6f, b.position - a.position);
                    return a.value + (b.value - a.value) * bent(part, a.bend);
                }
            return points.back().value;
        }
    };

    struct MidiNote {
        std::uint64_t id {};
        int noteNumber { 60 };
        double startBeats {};
        double durationBeats { 1.0 };
        float velocity { 0.8f };
        // Drawn on the note itself, as Bitwig's note expressions: how its
        // pitch moves along it (a scoop, a vibrato, a fall) and its gain;
        // its timbre (0..1, MPE's CC 74), its pressure (0..1, its channel's
        // pressure) and its pan (-1..1). Empty: the note as it is.
        std::vector<NoteExpressionPoint> pitch;
        std::vector<NoteExpressionPoint> gain;
        std::vector<NoteExpressionPoint> timbre;
        std::vector<NoteExpressionPoint> pressure;
        std::vector<NoteExpressionPoint> pan;
        // How likely it plays each time it comes (0..1).
        float chance { 1.0f };
    };
    // A note's curves, by what they move.
    enum class NoteCurve { pitch, gain, timbre, pressure, pan };
    // A curve's range: semitones, dB, parts, the pan.
    [[nodiscard]] static std::pair<float, float> noteCurveRange(NoteCurve curve) noexcept
    {
        switch (curve) {
        case NoteCurve::pitch: return { -24.0f, 24.0f };
        case NoteCurve::gain: return { -48.0f, 12.0f };
        case NoteCurve::pan: return { -1.0f, 1.0f };
        case NoteCurve::timbre:
        case NoteCurve::pressure: return { 0.0f, 1.0f };
        }
        return { 0.0f, 1.0f };
    }
    // A note's value of each when it has no curve of it.
    [[nodiscard]] static float noteCurveRest(NoteCurve curve) noexcept
    {
        return curve == NoteCurve::timbre ? 0.5f : 0.0f;
    }
    [[nodiscard]] static std::vector<NoteExpressionPoint>& noteCurveOf(MidiNote& note, NoteCurve curve) noexcept
    {
        switch (curve) {
        case NoteCurve::pitch: return note.pitch;
        case NoteCurve::gain: return note.gain;
        case NoteCurve::timbre: return note.timbre;
        case NoteCurve::pressure: return note.pressure;
        case NoteCurve::pan: return note.pan;
        }
        return note.pitch;
    }
    [[nodiscard]] static const std::vector<NoteExpressionPoint>& noteCurveOf(const MidiNote& note, NoteCurve curve) noexcept
    {
        return noteCurveOf(const_cast<MidiNote&>(note), curve);
    }

    // A point's shape, as engine::CurveShape: straight, bent (bezier, by
    // curveAmount), a B-spline's, a Bezier point with one tangent or two, a
    // step (its value held until the next).
    enum class AutomationCurve : int {
        linear = 0,
        bezier = 1,
        spline = 2,
        tangent = 3,
        tangents = 4,
        hold = 5
    };

    struct AutomationPoint {
        std::uint64_t id {};
        double timeSeconds {};
        float valueDb {};
        AutomationCurve curve { AutomationCurve::linear };
        float curveAmount {};
        // A Bezier point's handles: seconds before and after it, values in
        // the lane's units.
        cydaw::engine::CurveHandles handles {};
    };

    struct MidiClip {
        std::uint64_t id {};
        cydaw::base::Text name;
        double startBeats {};
        double lengthBeats { 16.0 };
        bool looping {};
        std::uint32_t colour { 0xff4fd3ae };
        std::vector<MidiNote> notes;
        // Bounds are local to the clip, exactly like an audio clip.  A zero
        // end value is kept as the backward-compatible "use full length"
        // sentinel when loading older projects.
        double playStartBeats {};
        double playEndBeats {};
        double loopStartBeats {};
        double loopEndBeats {};
        // Clip-local gain automation (seconds from the beginning of this MIDI
        // clip), heard when it is launched.
        std::vector<AutomationPoint> automation;
        // The launcher's slot that holds it (its scene), or -1: a clip of
        // the arrangement. A launcher clip is played only when launched; the
        // arrangement neither plays nor shows it.
        int launcherScene { -1 };
        // Its automation of the track's values, played with it, as an audio
        // clip's (AudioClip::lanes): "volume" in dB over the fader, "pan"
        // -1..1, a device's knob by its binding in its own units; and what
        // its instrument gets beside the notes, its MIDI controllers
        // (ClipControllers.h): "cc.1", "pitchbend", "pressure". Its points'
        // times, and their handles', are in the clip's beats.
        std::map<cydaw::base::Text, std::vector<AutomationPoint>> lanes;

        // How the arrangement goes through its content, in beats: its notes
        // may lie before its left edge or past its right one, kept there and
        // not heard.
        [[nodiscard]] cydaw::engine::ClipLoop loop() const noexcept
        {
            return cydaw::engine::ClipLoop::of(lengthBeats, looping, loopStartBeats, loopEndBeats, 0.03125);
        }
        // How long its loop's turns are there, where the clip goes on past
        // the loop's end; 0: it plays through once.
        [[nodiscard]] double turnBeats() const noexcept { return loop().turn; }
        // What the arrangement plays of it: visit(note, start, end, from),
        // in the clip's beats, `from` where in the content the note is taken
        // up (its start, or later when the left edge cuts it). Its notes, cut
        // at its end; looping, those before its loop's end, then the loop's
        // own again and again until the clip's.
        template <class Visit>
        void eachHeard(Visit&& visit) const
        {
            const auto turns = loop();
            for (const auto& note : notes)
                turns.each([&](const double from, const double to, const double at) {
                    if (at > 0.0 && note.startBeats < from - 1.0e-9)
                        return;
                    const auto start = std::max(from, note.startBeats);
                    const auto end = std::min(to, note.startBeats + note.durationBeats);
                    if (end > start + 1.0e-6)
                        visit(note, at + (start - from), at + (end - from), start);
                });
        }
    };

    struct MidiTrackInfo {
        std::uint64_t id {};
        cydaw::base::Text name;
        float gainDb {};
        float pan {};
        bool muted {};
        bool solo {};
        bool armed {};
        std::vector<MidiClip> clips;
    };

    struct MidiFileImportSummary {
        std::vector<std::uint64_t> trackIds;
        std::size_t noteCount {};
        double tempoBpm { 120.0 };
    };

    enum class MidiRecordQuantization : int {
        none = 0,
        quarterBeat,
        eighthBeat,
        sixteenthBeat,
        thirtySecondBeat
    };

    struct PluginAutomationPoint {
        std::uint64_t id {};
        double timeSeconds {};
        float normalisedValue {};
        AutomationCurve curve { AutomationCurve::linear };
        float curveAmount {};
        cydaw::engine::CurveHandles handles {};
    };

    struct PluginAutomationLane {
        std::size_t pluginIndex {};
        std::uint32_t parameterIndex {};
        cydaw::base::Text parameterName;
        std::vector<PluginAutomationPoint> points;
    };

    struct AudioTake {
        cydaw::base::Text name;
        cydaw::base::File sourceFile;
        double sourceLengthSeconds {};
        // Where it lies against the clip's own source: its file is read this
        // much later (a take recorded from further in the clip, a pass of a
        // loop in one long recording).
        double shiftSeconds {};
    };
    // A passage of a clip played from one of its takes (comping), in
    // clip-local timeline seconds.
    struct CompSegment {
        double startSeconds {};
        double endSeconds {};
        std::size_t take {};
        [[nodiscard]] bool operator==(const CompSegment&) const = default;
    };
    // A clip's source as it was before a destructive edit, and after:
    // the versions the editor's history lists, the first the original.
    struct SourceVersion {
        cydaw::base::Text label;
        cydaw::base::File file;
        double sourceOffsetSeconds {};
        double durationSeconds {};
        double sourceDurationSeconds {};
        double sourceLengthSeconds {};
    };

    // How a sound is played when its speed is not the file's (Ableton's
    // warp modes, Bitwig's stretch modes): repitch (the pitch follows the
    // speed), tonal, beats, texture, raw (never stretched: played at the
    // file's speed, whatever its length says), complex (whole mixes).
    enum class StretchMode {
        repitch = 0,
        tonal = 1,
        beats = 2,
        texture = 3,
        raw = 4,
        complex = 5
    };
    static constexpr int stretchModeCount = 6;

    struct TempoDetectionResult {
        double bpm {};
        double confidence {};
    };

    struct StretchMarker {
        std::uint64_t id {};
        // Absolute position in the source file.
        double sourceSeconds {};
        // Position relative to the beginning of the clip on the timeline.
        double timelineSeconds {};
    };

    // An arrangement AudioClip is a window on its content: 0 of the content's
    // time is its left edge, and what lies before it or past its right edge
    // (sounds, automation) is kept and not heard. Its content may hold several
    // independent audio events; looping, it goes round its loop until its
    // right edge (engine/ClipLoop.h, app/ClipWindow.h).
    struct AudioEvent {
        std::uint64_t id {};
        cydaw::base::Text name;
        double startSeconds {};
        double sourceOffsetSeconds {};
        double durationSeconds { 1.0 };
        double sourceDurationSeconds { 1.0 };
        std::uint32_t colour { 0xffff9b2f };
        cydaw::base::File sourceFile;
        double sourceLengthSeconds {};
        double fadeInSeconds {};
        double fadeOutSeconds {};
        double sourceTempoBpm {};
        StretchMode stretchMode { StretchMode::repitch };
        std::vector<StretchMarker> stretchMarkers;
        float gainDb {};
        // Transposed without changing its length (not with repitch).
        double pitchSemitones {};
        // Its own lanes, in its own seconds (from its start, so they move
        // with it): soundVolumeLane (dB over its gain), soundPanLane
        // (-1..1), soundPitchLane (semitones over its transposition; not
        // with repitch or raw, whose pitch is their speed's).
        std::map<cydaw::base::Text, std::vector<AutomationPoint>> lanes;
    };
    static constexpr const char* soundVolumeLane = "volume";
    static constexpr const char* soundPanLane = "pan";
    static constexpr const char* soundPitchLane = "pitch";

    struct AudioClip {
        std::uint64_t id {};
        cydaw::base::Text name;
        double startSeconds {};
        double sourceOffsetSeconds {};
        double durationSeconds { 1.0 };
        // Amount of source material played over durationSeconds. A value
        // different from durationSeconds represents a non-destructive
        // timeline stretch.
        double sourceDurationSeconds { 1.0 };
        std::uint32_t colour { 0xffff9b2f };
        cydaw::base::File sourceFile;
        double sourceLengthSeconds {};
        double fadeInSeconds {};
        double fadeOutSeconds {};
        std::vector<AudioTake> takes;
        std::size_t activeTakeIndex {};
        double sourceTempoBpm {};
        StretchMode stretchMode { StretchMode::repitch };
        std::vector<StretchMarker> stretchMarkers;
        std::vector<AudioEvent> events;
        // Local timeline bounds, relative to this clip, while startSeconds
        // remains the position in the arrangement. It plays from edge to edge
        // (playStart 0, playEnd its length); its loop may start before its
        // left edge and end past its right one.
        double playStartSeconds {};
        double playEndSeconds {};
        double loopStartSeconds {};
        double loopEndSeconds {};
        bool looping {};
        // True also for an intentionally empty clip. False denotes the
        // legacy implicit single event stored in the clip source fields.
        bool usesEventTimeline {};
        // Internal render gain.  Container clips normally remain at 0 dB;
        // materialised AudioEvents copy their per-sample gain here.
        float eventGainDb {};
        // Internal too: a rendered sound's own lanes (AudioEvent::lanes),
        // from this region's start.
        std::map<cydaw::base::Text, std::vector<AutomationPoint>> soundLanes;
        // Clip-local gain automation, expressed on the container timeline.
        std::vector<AutomationPoint> automation;
        // Transposed without changing its length (not with repitch).
        double pitchSemitones {};
        // The takes' best passages, in order (empty: the active take
        // throughout). Passages meet with a short crossfade.
        std::vector<CompSegment> comp;
        // Destructive edits: every version of the source, and the one played.
        std::vector<SourceVersion> versions;
        std::size_t version {};
        // Its automation of the track's values, played with it: by lane
        // ("volume" in dB over the fader, "pan" -1..1, a device's knob by its
        // binding in its own units), points in the clip's content seconds.
        std::map<cydaw::base::Text, std::vector<AutomationPoint>> lanes;
    };

    struct LauncherClip {
        int sceneIndex {};
        cydaw::base::Text name;
        cydaw::base::File sourceFile;
        double sourceOffsetSeconds {};
        // Duration of the local clip container, not of the source file.
        double durationSeconds { 1.0 };
        bool looping { true };
        std::uint32_t colour { 0xff4fd3ae };
        std::vector<AudioEvent> events;
        double playStartSeconds {};
        double playEndSeconds {};
        double loopStartSeconds {};
        double loopEndSeconds {};
        bool usesEventTimeline {};
        // Clip-local gain automation, expressed on the launcher clip timeline.
        std::vector<AutomationPoint> automation;
        // Its automation of the track's values (as AudioClip::lanes).
        std::map<cydaw::base::Text, std::vector<AutomationPoint>> lanes;
    };

    enum class ArrangementRangeOperation {
        splitAtBoundaries,
        cropToRange,
        silenceRange
    };

    struct ArrangementRangeEditResult {
        bool succeeded {};
        bool changed {};
        std::vector<std::uint64_t> affectedClipIds;
    };

    struct ArrangementSessionMoveResult {
        bool succeeded {};
        bool changed {};
        std::vector<std::vector<std::uint64_t>> clipIdsByTrack;
    };

    struct TrackInfo {
        struct PluginInfo {
            cydaw::base::File file;
            cydaw::base::Text name;
            bool running {};
            std::uint64_t missedBlocks {};
            int latencySamples {};
            IsolatedPluginHost::SleepSnapshot sleep;
            // Why it does not run (missing, not allowed...), in words too.
            IsolatedPluginHost::Offline offline {};
            cydaw::base::Text status;
            bool stateMayBeStale {};
        };

        cydaw::base::File file;
        double lengthSeconds {};
        float gainDb {};
        float pan {};
        bool muted {};
        bool solo {};
        bool armed {};
        std::uint64_t inputBusId {};
        double clipStartSeconds {};
        double sourceOffsetSeconds {};
        double clipDurationSeconds {};
        double sourceLengthSeconds {};
        float driveDb {};
        float filterCutoffHz { 20'000.0f };
        std::vector<PluginInfo> plugins;
        int latencyCompensationSamples {};
        std::vector<AudioClip> clips;
    };

    struct RecordedTakeResult {
        std::size_t trackIndex {};
        std::uint64_t clipId {};
        double startSeconds {};
        double durationSeconds {};
        bool createdTrack {};
    };

    // What is known of a sound file without keeping it open. A file written
    // again is another one.
    struct SourceFacts {
        cydaw::base::File file;
        std::int64_t frames {};
        double rate {};
        int channels { 2 };
        std::int64_t modified {};
        std::int64_t size {};
        [[nodiscard]] double seconds() const noexcept { return static_cast<double>(frames) / rate; }
        [[nodiscard]] bool operator==(const SourceFacts&) const = default;
    };

    AudioTrackController();
    ~AudioTrackController();

    [[nodiscard]] cydaw::base::Text initialiseAudio(
        const cydaw::base::XmlElement* savedState = nullptr);
    [[nodiscard]] cydaw::base::Result addAudioTrack(
        const cydaw::base::File& file,
        std::size_t* newTrackIndex = nullptr,
        double initialClipStartSeconds = 0.0);
    // A secondary mixing session, driven by the Foundry/DJ audio callback.
    // No sound card is opened. External sources outlive the track.
    void prepareModeMix(double rate, int block)
    {
        modeRate_ = std::max(1.0, rate);
        masterOutput_.setExternalTimeline(&modeBlock_);
        masterOutput_.prepareToPlay(block, rate);
    }
    void renderModeMix(const cydaw::audio::AudioSourceChannelInfo& output) { masterOutput_.getNextAudioBlock(output); }
    void setModeTrackSource(std::size_t index, cydaw::audio::AudioSource* source);
    void setModeGainAutomation(bool midi, std::uint64_t id, std::vector<GainAutomationPoint> points);
    // Where the block about to be rendered lies on the mode's timeline: from
    // the thread that renders it.
    void setModeTimeline(double seconds, bool midiPlaying = true) noexcept
    {
        modeBlock_ = { seconds, 1.0 / modeRate_ };
        modeMidiPlaying_.store(midiPlaying, std::memory_order_relaxed);
        modeTimelineEnabled_.store(true, std::memory_order_release);
    }
    [[nodiscard]] cydaw::base::Result addEmptyAudioTrack(
        std::size_t* newTrackIndex = nullptr);
    // A sample auditioned at the project's tempo: its own tempo (0: as it
    // is) and how it is stretched.
    struct SamplePreviewTempo {
        double sourceBpm {};
        int algorithm { 1 }; // StretchMode: repitch, tonal, beats, texture
    };
    // At its tempo (a loop of whole beats, 32 s at most): stretched to the
    // project's, played over and over, in step with the transport when it
    // plays; another sound, or no tempo, as it is.
    [[nodiscard]] cydaw::base::Result startSamplePreview(
        const cydaw::base::File& file, double startSeconds, const SamplePreviewTempo& tempo);
    [[nodiscard]] cydaw::base::Result startSamplePreview(
        const cydaw::base::File& file, double startSeconds = 0.0) {
        return startSamplePreview(file, startSeconds, SamplePreviewTempo{});
    }
    // The loop being auditioned at the project's tempo: its beats, else 0.
    [[nodiscard]] int samplePreviewLoopBeats() const noexcept;
    // The device's rate, as the audition plays at it.
    [[nodiscard]] double auditionSampleRate() const noexcept { return loopAudition_.sampleRate(); }
    // Now and then (the message thread): a loop auditioned at the tempo
    // comes back in step with the transport when it jumped (its loop, a
    // move of the playhead) or started.
    void followTempoPreview();
    void stopSamplePreview();
    [[nodiscard]] bool isSamplePreviewing() const noexcept;
    [[nodiscard]] double samplePreviewPositionSeconds() const noexcept;
    void setSamplePreviewGainDb(float gainDb) noexcept;
    [[nodiscard]] float samplePreviewGainDb() const noexcept;
    [[nodiscard]] cydaw::base::Result startAudioClipPreview(
        std::size_t trackIndex, std::uint64_t clipId,
        double localStartSeconds = 0.0);
    [[nodiscard]] cydaw::base::Result refreshAudioClipPreview(
        std::size_t trackIndex, std::uint64_t clipId);
    void stopAudioClipPreview();
    [[nodiscard]] bool isAudioClipPreviewing() const noexcept;
    [[nodiscard]] double audioClipPreviewPositionSeconds() const noexcept;
    void clearTracks();
    // Removes one audio track and everything the mixer held for it; the
    // tracks after it move up one index.
    [[nodiscard]] bool removeAudioTrack(std::size_t index);
    [[nodiscard]] bool moveAudioTrack(std::size_t fromIndex,
                                      std::size_t toIndex);
    [[nodiscard]] std::size_t trackCount() const noexcept;
    [[nodiscard]] TrackInfo trackInfo(std::size_t index) const;
    // The plugin list alone. The device chain asks five times a second, and
    // trackInfo copies every clip, event, automation point and take with it.
    // Light reads for an interface that draws every frame: nothing is copied
    // but the few fields asked for. The views point at the engine's own lists
    // and stay valid until the next edit on the message thread.
    struct TrackMixState {
        float gainDb {};
        float pan {};
        bool muted {};
        bool solo {};
        bool armed {};
        std::uint64_t inputBusId {};
        // The input bus taken after its effects (else before them).
        bool inputAfterEffects { true };
    };
    [[nodiscard]] TrackMixState trackMixState(std::size_t index) const;
    [[nodiscard]] const std::vector<AudioClip>* audioClipsView(std::size_t index) const;
    [[nodiscard]] cydaw::base::File trackFile(std::size_t index) const;
    struct MidiTrackSummary {
        std::uint64_t id {};
        cydaw::base::Text name;
        float gainDb {};
        float pan {};
        bool muted {};
        bool solo {};
        bool armed {};
    };
    [[nodiscard]] std::vector<MidiTrackSummary> midiTrackSummaries() const;
    [[nodiscard]] std::size_t midiTrackCount() const noexcept { return midiTracks_.size(); }
    // 0: no such track.
    [[nodiscard]] std::uint64_t midiTrackIdAt(std::size_t index) const noexcept;
    [[nodiscard]] const std::vector<MidiClip>* midiClipsView(std::uint64_t trackId) const;
    [[nodiscard]] std::vector<TrackInfo::PluginInfo> trackPlugins(
        std::size_t index) const;
    [[nodiscard]] std::vector<VirtualAudioBus> virtualBuses() const;
    [[nodiscard]] std::optional<VirtualAudioBus> virtualBus(
        std::uint64_t busId) const;
    [[nodiscard]] std::uint64_t addVirtualBus(
        VirtualBusDirection direction);
    [[nodiscard]] bool updateVirtualBus(const VirtualAudioBus& bus);
    [[nodiscard]] bool removeVirtualBus(std::uint64_t busId);
    void replaceVirtualBuses(std::vector<VirtualAudioBus> buses);
    void resetVirtualBuses();
    [[nodiscard]] std::uint64_t defaultInputBusId() const noexcept;
    [[nodiscard]] std::array<float, 2> virtualBusMeterLevels(
        std::uint64_t busId) const noexcept;
    [[nodiscard]] cydaw::base::Result setVirtualBusGraph(
        std::uint64_t busId,
        const cydaw::engine::NativeDspGraph& graph);
    [[nodiscard]] cydaw::base::Result updateVirtualBusGraphParameters(
        std::uint64_t busId,
        const cydaw::engine::NativeDspGraph& graph);
    [[nodiscard]] cydaw::engine::NativeDspGraph virtualBusGraph(
        std::uint64_t busId) const;
    [[nodiscard]] std::vector<std::pair<std::uint64_t, float>>
        virtualBusControlValues(std::uint64_t busId) const;
    [[nodiscard]] cydaw::base::TextList physicalInputChannelNames() const;
    [[nodiscard]] cydaw::base::TextList physicalOutputChannelNames() const;
    // The sound card's channels in use: the first `inputs` and `outputs` of
    // its own (a bus's channels count among them). What the device has, and
    // what is open now.
    struct DeviceChannels {
        // The channels open, in order: a bus's channel k is the k-th here.
        cydaw::base::TextList inputNames;
        cydaw::base::TextList outputNames;
        int activeInputs {};
        int activeOutputs {};
        // What the device has.
        int availableInputs {};
        int availableOutputs {};
    };
    [[nodiscard]] DeviceChannels deviceChannels() const;
    cydaw::base::Result setDeviceChannelCounts(int inputs, int outputs);

    // ---- Track formats ------------------------------------------------------
    // An audio track's channels: 1 mono, 2 stereo, up to 8 (7.1), laid out
    // as cydaw/engine/ChannelLayout.h says. Its clips play in it (a file of
    // another format converts), its devices process every channel, and its
    // sound converts into what it is routed to.
    [[nodiscard]] int trackChannelCount(std::size_t index) const noexcept;
    cydaw::base::Result setTrackChannelCount(std::size_t index, int channels);
    [[nodiscard]] bool setTrackInputBus(std::size_t trackIndex,
                                        std::uint64_t busId);
    // What it records of its input bus: after the bus's effects (the sound
    // treated, the default) or before them (as the card gives it).
    void setTrackInputAfterEffects(std::size_t trackIndex, bool afterEffects);
    // The displays of a virtual bus's effects, as a track's.
    void setVirtualBusTaps(std::uint64_t busId, const std::vector<NativeDspRuntime::TapRequest>& taps);
    [[nodiscard]] bool readVirtualBusTap(std::uint64_t busId, std::uint64_t nodeId, bool input,
                                         cydaw::engine::AudioAnalysisFrame& frame) const;
    void virtualBusNodePeaks(std::uint64_t busId, const std::vector<std::uint64_t>& nodes, std::vector<float>& left,
                             std::vector<float>& right) const;
    void setTrackMixer(std::size_t index, float gainDb, float pan, bool muted);
    void setMasterGain(float gainDb) noexcept;
    void setMasterGainAutomation(std::vector<NativeDspRuntime::AutomationPoint> points) {
        masterOutput_.setGainAutomation(std::move(points));
    }
    // The master silenced without losing its level.
    void setMasterMuted(bool muted) noexcept;
    // The master track's devices (a graph from the tracks mixed to the
    // fader), its control values and its displays' taps, as a track's.
    cydaw::base::Result setMasterNativeDspGraph(const cydaw::engine::NativeDspGraph& graph);
    cydaw::base::Result updateMasterNativeDspParameters(const cydaw::engine::NativeDspGraph& graph);
    [[nodiscard]] std::vector<std::pair<std::uint64_t, float>> masterControlValues() const;
    // The master's devices' knobs that follow its launcher clip, on the
    // master's clock (which runs while the transport plays).
    void setMasterNativeAutomation(std::vector<NativeDspRuntime::AutomationLane> lanes);
    [[nodiscard]] double masterClockSeconds() const noexcept { return masterOutput_.clock(); }
    // The loudest each of these nodes of a chain gave out since it was last
    // asked (two channels), for the device panel's meters: a track's, an
    // instrument track's (its instrument is the chain's input), the master's.
    void masterNodePeaks(const std::vector<std::uint64_t>& nodes, std::vector<float>& left, std::vector<float>& right) const;
    void trackNodePeaks(std::size_t trackIndex, const std::vector<std::uint64_t>& nodes, std::vector<float>& left,
                        std::vector<float>& right) const;
    // The same for a track's VST3 plug-ins, in their order.
    void trackPluginPeaks(std::size_t trackIndex, std::vector<float>& left, std::vector<float>& right);
    void midiTrackNodePeaks(std::uint64_t trackId, const std::vector<std::uint64_t>& nodes, std::vector<float>& left,
                            std::vector<float>& right) const;
    // What a node of a chain shows of its work now (an equaliser's dynamic
    // bands), the master's, an audio track's, an instrument track's; empty
    // when it shows nothing.
    void masterNodeReadings(std::uint64_t node, std::vector<float>& into) const;
    void trackNodeReadings(std::size_t trackIndex, std::uint64_t node, std::vector<float>& into) const;
    void midiTrackNodeReadings(std::uint64_t trackId, std::uint64_t node, std::vector<float>& into) const;
    void setMasterNodeTaps(const std::vector<NativeDspRuntime::TapRequest>& taps);
    [[nodiscard]] bool readMasterNodeTap(std::uint64_t nodeId, bool input, cydaw::engine::AudioAnalysisFrame& frame) const;
    [[nodiscard]] bool isMasterMuted() const noexcept;
    // Nothing out of the speakers, whatever the master fader says: for the
    // probes and the captures, which need the engine running and not the
    // room listening to it.
    void silenceMasterOutput() noexcept;
    [[nodiscard]] float masterGainDb() const noexcept;
    void setTrackSolo(std::size_t index, bool solo);
    void setTrackArmed(std::size_t index, bool armed);
    [[nodiscard]] std::optional<std::size_t> armedAudioTrack() const noexcept;
    void setTrackClip(std::size_t index,
                      double clipStartSeconds,
                      double sourceOffsetSeconds,
                      double clipDurationSeconds);
    [[nodiscard]] std::vector<AudioClip> audioClips(std::size_t index) const;
    [[nodiscard]] std::optional<AudioClip> audioClip(
        std::size_t index, std::uint64_t clipId) const;
    [[nodiscard]] std::vector<AudioEvent> audioClipEvents(
        std::size_t index, std::uint64_t clipId) const;
    [[nodiscard]] std::uint64_t addAudioClip(
        std::size_t index,
        double startSeconds,
        double sourceOffsetSeconds,
        double durationSeconds,
        cydaw::base::Text name = {},
        std::uint32_t colour = 0xffff9b2f,
        cydaw::base::File sourceFile = {},
        double fadeInSeconds = 0.0,
        double fadeOutSeconds = 0.0,
        bool keepMissingSource = false);
    // A container without a sound: automation, or a place for sounds to come
    // (addAudioClip without a file plays the track's first one). 0: failed.
    [[nodiscard]] std::uint64_t addEmptyAudioClip(
        std::size_t index, double startSeconds, double durationSeconds,
        cydaw::base::Text name = {}, std::uint32_t colour = 0xffff9b2f);
    // The files clips play that are missing or cannot be read. Their clips,
    // takes and versions keep their place and their path, silent, until the
    // file is back or found elsewhere (relinkAudio).
    [[nodiscard]] std::vector<cydaw::base::File> missingAudioFiles() const;
    // A clip's name and colour (empty or 0: as they are), one arrangement step.
    [[nodiscard]] bool setAudioClipPresentation(std::size_t index, std::uint64_t clipId, cydaw::base::Text name, std::uint32_t colour);
    // Whether `file` is one of them, as last found (cheap: a view may ask
    // for every clip it draws).
    [[nodiscard]] bool isAudioMissing(const cydaw::base::File& file) const;
    // Every use of `from` plays `to` instead, in the edit history too.
    // Returns how many places changed; not an undo step.
    std::size_t relinkAudio(const cydaw::base::File& from, const cydaw::base::File& to);
    // The missing files looked for again, where they were.
    void retryMissingAudio();
    [[nodiscard]] cydaw::base::Result addAudioClipFromFile(
        std::size_t index,
        const cydaw::base::File& sourceFile,
        double startSeconds,
        std::uint64_t* newClipId = nullptr);
    [[nodiscard]] cydaw::base::Result addAudioTake(
        std::size_t index,
        std::uint64_t clipId,
        const cydaw::base::File& sourceFile,
        bool activate = true,
        bool fitClipToTake = false);
    [[nodiscard]] cydaw::base::Result replaceAudioTakes(
        std::size_t index,
        std::uint64_t clipId,
        std::vector<AudioTake> takes,
        std::size_t activeTakeIndex);
    [[nodiscard]] bool setActiveAudioTake(
        std::size_t index,
        std::uint64_t clipId,
        std::size_t takeIndex);
    [[nodiscard]] bool removeAudioTake(
        std::size_t index,
        std::uint64_t clipId,
        std::size_t takeIndex);
    [[nodiscard]] bool updateAudioClip(
        std::size_t index,
        std::uint64_t clipId,
        double startSeconds,
        double sourceOffsetSeconds,
        double durationSeconds,
        double fadeInSeconds = -1.0,
        double fadeOutSeconds = -1.0,
        double sourceDurationSeconds = -1.0);
    [[nodiscard]] bool stretchAudioClip(
        std::size_t index, std::uint64_t clipId,
        double timelineDurationSeconds);
    [[nodiscard]] bool setAudioClipStretchSettings(
        std::size_t index, std::uint64_t clipId,
        double sourceTempoBpm, StretchMode mode);
    [[nodiscard]] std::uint64_t addAudioClipStretchMarker(
        std::size_t index, std::uint64_t clipId,
        double sourceSeconds, double timelineSeconds);
    [[nodiscard]] bool applyAudioClipGroove(std::size_t index, std::uint64_t clipId,
                                            std::vector<StretchMarker> markers);
    [[nodiscard]] bool updateAudioClipStretchMarker(
        std::size_t index, std::uint64_t clipId, std::uint64_t markerId,
        double timelineSeconds);
    [[nodiscard]] bool removeAudioClipStretchMarker(
        std::size_t index, std::uint64_t clipId, std::uint64_t markerId);
    [[nodiscard]] cydaw::base::Result addAudioClipEventFromFile(
        std::size_t index, std::uint64_t clipId,
        const cydaw::base::File& sourceFile, double localStartSeconds,
        std::uint64_t* newEventId = nullptr);
    [[nodiscard]] cydaw::base::Result replaceAudioClipEvents(
        std::size_t index, std::uint64_t clipId,
        std::vector<AudioEvent> events);
    [[nodiscard]] bool updateAudioClipEvent(
        std::size_t index, std::uint64_t clipId, std::uint64_t eventId,
        double localStartSeconds, double sourceOffsetSeconds,
        double durationSeconds, double sourceDurationSeconds,
        double fadeInSeconds = -1.0, double fadeOutSeconds = -1.0);
    [[nodiscard]] bool setAudioClipEventProperties(
        std::size_t index, std::uint64_t clipId, std::uint64_t eventId,
        float gainDb, double sourceTempoBpm, StretchMode mode);
    [[nodiscard]] std::uint64_t addAudioClipAutomationPoint(
        std::size_t index, std::uint64_t clipId,
        double timeSeconds, float valueDb);
    [[nodiscard]] bool updateAudioClipAutomationPoint(
        std::size_t index, std::uint64_t clipId, std::uint64_t id,
        double timeSeconds, float valueDb);
    [[nodiscard]] bool setAudioClipAutomationPointCurve(
        std::size_t index, std::uint64_t clipId, std::uint64_t id,
        AutomationCurve curve, float curveAmount);
    [[nodiscard]] bool removeAudioClipAutomationPoint(
        std::size_t index, std::uint64_t clipId, std::uint64_t id);
    [[nodiscard]] std::vector<AutomationPoint> audioClipAutomationPoints(
        std::size_t index, std::uint64_t clipId) const;
    // Its edges (playStart, playEnd, in its content; a clip that does not
    // play on past its loop's end is `duration` long without them) and its
    // loop. False when it cannot loop: several takes, not laid flat yet.
    [[nodiscard]] bool setAudioClipTimelineBounds(
        std::size_t index, std::uint64_t clipId,
        double durationSeconds, double playStartSeconds,
        double playEndSeconds, double loopStartSeconds,
        double loopEndSeconds, bool looping);
    // A clip as it is given, in place of the one of its number (what was
    // done to a copy, app/ClipWindow.h): one undo step. New sounds and
    // points (number 0) get theirs.
    [[nodiscard]] bool replaceAudioClip(std::size_t index, AudioClip clip);
    // A clip's automation lanes (AudioClip::lanes), one undo step.
    [[nodiscard]] bool setAudioClipLanes(
        std::size_t index, std::uint64_t clipId,
        std::map<cydaw::base::Text, std::vector<AutomationPoint>> lanes);
    // What a track's volume automation and pan follow while its clips drive
    // them: a volume lane in place of its own (none: its own), a pan lane
    // (empty: its pan knob).
    void setTrackClipAutomation(std::size_t index,
                                std::optional<std::vector<AutomationPoint>> volume,
                                std::vector<AutomationPoint> pan);
    [[nodiscard]] std::uint64_t splitAudioClipEvent(
        std::size_t index, std::uint64_t clipId, std::uint64_t eventId,
        double localTimelineSeconds);
    [[nodiscard]] bool removeAudioClipEvent(
        std::size_t index, std::uint64_t clipId, std::uint64_t eventId);
    [[nodiscard]] std::uint64_t addAudioClipEventStretchMarker(
        std::size_t index, std::uint64_t clipId, std::uint64_t eventId,
        double sourceSeconds, double localTimelineSeconds);
    [[nodiscard]] bool updateAudioClipEventStretchMarker(
        std::size_t index, std::uint64_t clipId, std::uint64_t eventId,
        std::uint64_t markerId, double localTimelineSeconds);
    [[nodiscard]] bool removeAudioClipEventStretchMarker(
        std::size_t index, std::uint64_t clipId, std::uint64_t eventId,
        std::uint64_t markerId);
    [[nodiscard]] cydaw::base::Result commitAudioClipEventEdit(
        std::size_t index, std::uint64_t clipId, std::uint64_t eventId,
        const cydaw::base::File& renderedFile);
    [[nodiscard]] bool moveAudioClip(
        std::size_t index, std::uint64_t clipId, double startSeconds);
    [[nodiscard]] bool moveAudioClips(
        std::size_t index,
        const std::vector<std::uint64_t>& clipIds,
        double deltaSeconds);
    [[nodiscard]] ArrangementSessionMoveResult moveAudioClipsAcrossTracks(
        const std::vector<std::vector<std::uint64_t>>& clipIdsByTrack,
        int trackDelta,
        double deltaSeconds);
    [[nodiscard]] std::uint64_t duplicateAudioClip(
        std::size_t index, std::uint64_t clipId, double startSeconds = -1.0);
    [[nodiscard]] std::vector<std::uint64_t> duplicateAudioClips(
        std::size_t index,
        const std::vector<std::uint64_t>& clipIds);
    [[nodiscard]] std::vector<std::uint64_t> insertAudioClips(
        std::size_t index,
        const std::vector<AudioClip>& clips,
        double destinationStartSeconds);
    [[nodiscard]] std::uint64_t splitAudioClip(
        std::size_t index, std::uint64_t clipId, double timelineSeconds);
    [[nodiscard]] ArrangementRangeEditResult editAudioClipRange(
        std::size_t index,
        const std::vector<std::uint64_t>& clipIds,
        double rangeStartSeconds,
        double rangeEndSeconds,
        ArrangementRangeOperation operation);
    [[nodiscard]] bool autoCrossfadeAudioClip(
        std::size_t index, std::uint64_t clipId);
    [[nodiscard]] bool removeAudioClip(
        std::size_t index, std::uint64_t clipId);
    [[nodiscard]] bool removeAudioClips(
        std::size_t index,
        const std::vector<std::uint64_t>& clipIds);
    [[nodiscard]] bool undoArrangementEdit(std::size_t index);
    [[nodiscard]] bool redoArrangementEdit(std::size_t index);
    [[nodiscard]] bool undoArrangementEdit();
    [[nodiscard]] bool redoArrangementEdit();
    [[nodiscard]] bool canUndoArrangementEdit() const noexcept;
    [[nodiscard]] bool canRedoArrangementEdit() const noexcept;
    void beginArrangementEditBatch();
    [[nodiscard]] bool endArrangementEditBatch();
    [[nodiscard]] bool cancelArrangementEditBatch();
    [[nodiscard]] bool canUndoArrangementEdit(
        std::size_t index) const noexcept;
    [[nodiscard]] bool canRedoArrangementEdit(
        std::size_t index) const noexcept;
    void clearArrangementEditHistory(std::size_t index) noexcept;
    void clearArrangementEditHistory() noexcept;
    void setTrackEffects(std::size_t index, float driveDb, float filterCutoffHz);
    [[nodiscard]] cydaw::base::Result setTrackNativeDspGraph(
        std::size_t index,
        const cydaw::engine::NativeDspGraph& graph);
    [[nodiscard]] cydaw::base::Result updateTrackNativeDspParameters(
        std::size_t index,
        const cydaw::engine::NativeDspGraph& graph);
    [[nodiscard]] cydaw::base::Result setNativeDspGraph(
        const cydaw::engine::NativeDspGraph& graph);
    [[nodiscard]] cydaw::engine::NativeDspGraph nativeDspGraph(
        std::size_t trackIndex) const;
    [[nodiscard]] std::size_t nativeDspNodeCount(std::size_t trackIndex) const noexcept;
    // The chain's control nodes and their last values; see the MIDI twin.
    [[nodiscard]] std::vector<std::pair<std::uint64_t, float>>
        trackControlValues(std::size_t trackIndex) const;
    // What nodes of a track's chain receive and produce, for the device
    // panel's displays: the taps to keep, then the latest samples of one.
    void setTrackNodeTaps(std::size_t trackIndex,
                          const std::vector<NativeDspRuntime::TapRequest>& taps);
    // The parameters of a track's chain that follow the timeline, read by
    // the callback at each block's start.
    void setTrackNativeAutomation(std::size_t trackIndex, std::vector<NativeDspRuntime::AutomationLane> lanes);
    [[nodiscard]] bool readTrackNodeTap(std::size_t trackIndex, std::uint64_t nodeId, bool input,
                                        cydaw::engine::AudioAnalysisFrame& frame) const;
    [[nodiscard]] bool popTrackLevels(std::size_t trackIndex, cydaw::engine::LevelFrame& frame) noexcept;
    [[nodiscard]] bool popMidiTrackLevels(std::uint64_t trackId, cydaw::engine::LevelFrame& frame) noexcept;
    [[nodiscard]] bool popMasterLevels(cydaw::engine::LevelFrame& frame) noexcept;
    [[nodiscard]] cydaw::base::Result normaliseTrackRange(std::size_t index,
                                                   double sourceStartSeconds,
                                                   double durationSeconds,
                                                   float targetPeakDb = -1.0f,
                                                   float* appliedGainDb = nullptr);
    [[nodiscard]] cydaw::base::Result exportTrackRange(std::size_t index,
                                                double sourceStartSeconds,
                                                double durationSeconds,
                                                const cydaw::base::File& destination);
    [[nodiscard]] static cydaw::base::Result analyseAudioRangeGain(
        const cydaw::base::File& source,
        double sourceStartSeconds,
        double durationSeconds,
        float targetPeakDb,
        float& gainDb,
        const std::atomic<bool>* cancellation = nullptr);
    [[nodiscard]] static std::optional<TempoDetectionResult> detectAudioTempo(
        const cydaw::base::File& source,
        const std::atomic<bool>* cancellation = nullptr);
    [[nodiscard]] static cydaw::base::Result exportAudioRange(
        const cydaw::base::File& source,
        double sourceStartSeconds,
        double durationSeconds,
        const cydaw::base::File& destination,
        const std::atomic<bool>* cancellation = nullptr);
    [[nodiscard]] static cydaw::base::Result renderAudioEdit(
        const cydaw::base::File& source,
        double sourceStartSeconds,
        double durationSeconds,
        AudioEditOperation operation,
        const cydaw::base::File& destination,
        const std::atomic<bool>* cancellation = nullptr);
    [[nodiscard]] static cydaw::base::Result renderAudioEdit(
        const cydaw::base::File& source,
        double sourceStartSeconds,
        double durationSeconds,
        AudioEditRequest request,
        const cydaw::base::File& destination,
        const std::atomic<bool>* cancellation = nullptr);
    // Cut, crop, insert silence, paste: the file written again without, or
    // with, the selection (renderAudioEdit hands them here).
    [[nodiscard]] static cydaw::base::Result renderAudioSplice(
        const cydaw::base::File& source, double sourceStartSeconds, double durationSeconds,
        const AudioEditRequest& request, const cydaw::base::File& destination,
        const std::atomic<bool>* cancellation = nullptr);
    // Where a moment of a clip (seconds from its start) plays in its source,
    // through its warp markers; the same for an event of a clip, from the
    // event's start. What the interface draws the waves with.
    [[nodiscard]] static double clipSourceTime(const AudioClip& clip, double timelineSeconds);
    [[nodiscard]] static double eventSourceTime(const AudioEvent& event, double timelineSeconds);
    // A comp written into one file, as it plays: each passage from its
    // take, 10 ms crossfades where they meet, over the whole length of the
    // clip's source (outside the clip, the nearest passage's take), on the
    // source's time (no stretch, no transposition: the clip keeps those).
    [[nodiscard]] static cydaw::base::Result renderAudioClipComp(const AudioClip& clip, const cydaw::base::File& destination,
                                                          const std::atomic<bool>* cancellation = nullptr);
    // The clip then plays that file alone: one take, no comp; its history
    // gets it, named `label`. One arrangement undo step.
    [[nodiscard]] cydaw::base::Result commitAudioClipCompFlatten(std::size_t index, std::uint64_t clipId,
                                                          const cydaw::base::File& renderedFile, const cydaw::base::Text& label);
    // Why an edit of that kind cannot apply to a clip (made of events, warp
    // markers or several takes playing for a cut), or empty.
    [[nodiscard]] cydaw::base::Text audioClipEditProblem(std::size_t index, std::uint64_t clipId,
                                                    AudioEditOperation operation) const;
    // A clip's source (its active take's file) replaced by a destructive
    // edit's result: it keeps playing what it played around the edit (a cut
    // shortens it, an insert lengthens it); its history (versions) gets the
    // new one, named `label`. One arrangement undo step.
    [[nodiscard]] cydaw::base::Result commitAudioClipSourceEdit(
        std::size_t index, std::uint64_t clipId, const cydaw::base::File& renderedFile, const cydaw::base::Text& label,
        AudioEditOperation operation, double selectionStartSeconds, double selectionSeconds);
    // A clip back to one of its versions (one undo step).
    [[nodiscard]] bool setAudioClipVersion(std::size_t index, std::uint64_t clipId, std::size_t version);
    // Its history as a project kept it (no undo step, nothing replayed).
    void restoreAudioClipHistory(std::size_t index, std::uint64_t clipId, std::vector<SourceVersion> versions,
                                 std::size_t version);
    // Transposed without changing its length (semitones, -48..48).
    [[nodiscard]] bool setAudioClipPitch(std::size_t index, std::uint64_t clipId, double semitones);
    // Its takes' best passages (empty: the active take throughout).
    [[nodiscard]] bool setAudioClipComp(std::size_t index, std::uint64_t clipId, std::vector<CompSegment> comp);
    // Takes added at once, each with its own shift (a loop's passes), the
    // last one made active when asked.
    [[nodiscard]] cydaw::base::Result addAudioTakes(std::size_t index, std::uint64_t clipId, std::vector<AudioTake> takes,
                                             bool activateLast);
    [[nodiscard]] cydaw::base::Result setTrackPlugin(std::size_t index,
                                              const cydaw::base::File& pluginFile,
                                              std::size_t* pluginIndex = nullptr);
    cydaw::base::Result reloadTrackPlugin(std::size_t track, std::size_t plugin, const cydaw::base::File& from = {},
                                          bool keepState = true);
    // A project's plug-in that is not loaded (missing, not allowed, refusing
    // its state): its place in the chain, its state and its automation are
    // kept, and saved again.
    [[nodiscard]] cydaw::base::Result addOfflineTrackPlugin(std::size_t index, const cydaw::base::File& pluginFile,
                                                            const cydaw::base::Text& name, const cydaw::base::MemoryBlock& state,
                                                            IsolatedPluginHost::Offline reason, const cydaw::base::Text& message,
                                                            std::size_t* pluginIndex = nullptr);
    void clearTrackPlugin(std::size_t index, std::size_t pluginIndex);
    void clearTrackPlugins(std::size_t index);
    [[nodiscard]] bool moveTrackPlugin(std::size_t index,
                                       std::size_t pluginIndex,
                                       int direction);
    void pollPluginWorkers();
    // Counts the times a plug-in's settings were found changed by itself (its
    // own window): the project is then to be saved.
    [[nodiscard]] std::uint64_t pluginStateEdits() const noexcept { return pluginStateEdits_; }
    [[nodiscard]] cydaw::base::Result getTrackPluginState(std::size_t index,
                                                   std::size_t pluginIndex,
                                                   cydaw::base::MemoryBlock& destination);
    [[nodiscard]] cydaw::base::Result getCachedTrackPluginState(
        std::size_t index,
        std::size_t pluginIndex,
        cydaw::base::MemoryBlock& destination) const;
    [[nodiscard]] cydaw::base::Result setTrackPluginState(std::size_t index,
                                                   std::size_t pluginIndex,
                                                   const cydaw::base::MemoryBlock& state);
    [[nodiscard]] cydaw::base::Result showTrackPluginEditor(std::size_t index,
                                                     std::size_t pluginIndex);
    [[nodiscard]] cydaw::base::Result refreshTrackPluginParameters(
        std::size_t index,
        std::size_t pluginIndex,
        std::vector<IsolatedPluginHost::ParameterSnapshot>& destination);
    [[nodiscard]] cydaw::base::Result setTrackPluginParameter(std::size_t index,
                                                       std::size_t pluginIndex,
                                                       std::uint32_t parameterIndex,
                                                       float normalisedValue);
    // A hosted plug-in's own programs, and choosing one.
    [[nodiscard]] cydaw::base::Result getTrackPluginPrograms(std::size_t index, std::size_t pluginIndex,
                                                      cydaw::base::TextList& names, int& current);
    [[nodiscard]] cydaw::base::Result setTrackPluginProgram(std::size_t index, std::size_t pluginIndex, int program);

    [[nodiscard]] std::uint64_t addMidiNote(int noteNumber,
                                            double startBeats,
                                            double durationBeats,
                                            float velocity = 0.8f);
    [[nodiscard]] bool updateMidiNote(std::uint64_t id,
                                      int noteNumber,
                                      double startBeats,
                                      double durationBeats,
                                      float velocity);
    [[nodiscard]] bool removeMidiNote(std::uint64_t id);
    void clearMidiNotes();
    [[nodiscard]] std::vector<MidiNote> midiNotes() const;
    // `wantedId`: the id a removed track had, free since.
    [[nodiscard]] std::uint64_t addMidiTrack(cydaw::base::Text name = {}, std::uint64_t wantedId = 0);
    [[nodiscard]] bool moveMidiTrack(std::size_t fromIndex,
                                     std::size_t toIndex);
    [[nodiscard]] bool removeMidiTrack(std::uint64_t trackId);
    void clearMidiTracks();
    [[nodiscard]] std::vector<MidiTrackInfo> midiTracks() const;
    // Append a validated score in one publication. IDs follow input order.
    [[nodiscard]] std::vector<std::uint64_t> appendMidiClips(std::uint64_t trackId, std::vector<MidiClip> clips);
    // A whole clip in a launcher slot, with its notes, their expression, its
    // envelope and its lanes. It keeps its number, unless another clip has it.
    [[nodiscard]] std::uint64_t placeLauncherMidiClip(std::uint64_t trackId, MidiClip clip, int launcherScene);
    // `launcherScene`: the launcher's slot it goes in, -1 for the
    // arrangement (then at `startBeats`).
    [[nodiscard]] std::uint64_t addMidiClip(std::uint64_t trackId,
                                            cydaw::base::Text name,
                                            double startBeats = 0.0,
                                            double lengthBeats = 16.0,
                                            bool looping = false,
                                            std::uint32_t colour = 0xff4fd3ae,
                                            int launcherScene = -1);
    // A MIDI clip moved into a launcher slot (-1: into the arrangement).
    [[nodiscard]] bool setMidiClipLauncherScene(std::uint64_t trackId, std::uint64_t clipId, int launcherScene);
    // A clip as it is given, in place of the one of its number, one undo
    // step. False when it is the same, or gone.
    [[nodiscard]] bool replaceMidiClip(std::uint64_t trackId, MidiClip clip);
    // A clip's automation lanes (MidiClip::lanes, in beats), one undo step.
    [[nodiscard]] bool setMidiClipLanes(std::uint64_t trackId, std::uint64_t clipId,
                                        std::map<cydaw::base::Text, std::vector<AutomationPoint>> lanes);
    // A lane of a clip of the arrangement as it is heard there, its loop's
    // turns written out, in the song's seconds.
    [[nodiscard]] std::vector<AutomationPoint> midiLaneHeard(const MidiClip& clip, const std::vector<AutomationPoint>& points,
                                                             bool logarithmic = false) const;
    // What a MIDI track's clips drive of it, as setTrackClipAutomation, in
    // seconds. (The volume of a clip played alone or launched is its own
    // lane's: the engine takes it with the clip.)
    void setMidiTrackClipAutomation(std::uint64_t trackId, std::optional<std::vector<AutomationPoint>> volume,
                                    std::vector<AutomationPoint> pan);
    // The clip a MIDI track plays in the arrangement's place, launched or
    // alone from its editor, and the tempo its beats go at.
    struct MidiClipPlayed {
        std::uint64_t clipId {};
        double bpm {};
    };
    [[nodiscard]] std::optional<MidiClipPlayed> playedMidiClip(std::uint64_t trackId) const noexcept;
    // Points in beats, at this length of a beat.
    [[nodiscard]] static std::vector<AutomationPoint> inSeconds(std::vector<AutomationPoint> points, double beatSeconds);
    [[nodiscard]] bool removeMidiClip(std::uint64_t trackId,
                                      std::uint64_t clipId);
    // Where a MIDI clip of the arrangement sits, in beats.
    [[nodiscard]] bool setMidiClipStartBeats(std::uint64_t trackId,
                                             std::uint64_t clipId,
                                             double startBeats);
    // Its name and colour; an empty name or a zero colour leaves that one.
    [[nodiscard]] bool setMidiClipPresentation(std::uint64_t trackId,
                                               std::uint64_t clipId,
                                               cydaw::base::Text name,
                                               std::uint32_t colour);
    [[nodiscard]] bool setMidiClipLooping(std::uint64_t trackId,
                                          std::uint64_t clipId,
                                          bool looping);
    [[nodiscard]] bool setMidiClipTimelineBounds(
        std::uint64_t trackId, std::uint64_t clipId,
        double lengthBeats, double playStartBeats,
        double playEndBeats, double loopStartBeats,
        double loopEndBeats, bool looping);
    [[nodiscard]] std::uint64_t addMidiNote(std::uint64_t trackId,
                                            std::uint64_t clipId,
                                            int noteNumber,
                                            double startBeats,
                                            double durationBeats,
                                            float velocity = 0.8f);
    [[nodiscard]] bool updateMidiNote(std::uint64_t trackId,
                                      std::uint64_t clipId,
                                      std::uint64_t noteId,
                                      int noteNumber,
                                      double startBeats,
                                      double durationBeats,
                                      float velocity);
    [[nodiscard]] bool removeMidiNote(std::uint64_t trackId,
                                      std::uint64_t clipId,
                                      std::uint64_t noteId);
    // A note copied with all it carries (its expressions too), at a start.
    [[nodiscard]] std::uint64_t copyMidiNote(std::uint64_t trackId, std::uint64_t clipId, MidiNote note, double startBeats);
    // One of a note's curves (its points kept in order, inside the note and
    // its range), and how likely it plays.
    [[nodiscard]] bool setMidiNoteCurve(std::uint64_t trackId, std::uint64_t clipId, std::uint64_t noteId, NoteCurve curve,
                                        std::vector<NoteExpressionPoint> points);
    [[nodiscard]] bool setMidiNoteChance(std::uint64_t trackId, std::uint64_t clipId, std::uint64_t noteId, float chance);
    // A note's expressions (pitch in semitones, gain in dB, along it).
    [[nodiscard]] bool setMidiNoteExpression(std::uint64_t trackId, std::uint64_t clipId, std::uint64_t noteId,
                                             std::vector<NoteExpressionPoint> pitch, std::vector<NoteExpressionPoint> gain);
    void clearMidiNotes(std::uint64_t trackId, std::uint64_t clipId);
    [[nodiscard]] bool replaceMidiNotes(
        std::uint64_t trackId,
        std::uint64_t clipId,
        std::vector<MidiNote> notes);
    [[nodiscard]] cydaw::base::Result importMidiFile(
        const cydaw::base::File& file,
        MidiFileImportSummary& summary,
        bool adoptFileTempo = true);
    [[nodiscard]] cydaw::base::Result exportMidiClipToFile(
        std::uint64_t trackId,
        std::uint64_t clipId,
        const cydaw::base::File& file) const;
    [[nodiscard]] std::vector<MidiNote> midiNotes(std::uint64_t trackId,
                                                  std::uint64_t clipId) const;
    [[nodiscard]] bool beginMidiEdit(std::uint64_t trackId,
                                     std::uint64_t clipId);
    [[nodiscard]] bool endMidiEdit();
    // How many steps were added to the undo history since the start: an
    // undo, a redo or a cleared history leaves them (AppUi orders the
    // different histories by them).
    [[nodiscard]] std::uint64_t midiEditSteps() const noexcept { return midiEditSteps_; }
    [[nodiscard]] std::uint64_t arrangementEditSteps() const noexcept { return arrangementEditSteps_; }
    // Every arrangement clip of the track replaced (its launcher clips are
    // left alone), its undo history kept: clips, notes and points with an id
    // keep it, the others get one; `ids`: the clips', in order.
    [[nodiscard]] bool setArrangementMidiClips(std::uint64_t trackId, std::vector<MidiClip> clips,
                                               std::vector<std::uint64_t>* ids = nullptr);
    void cancelMidiEdit();
    // The edit stays, with no step to undo it by (a project read back).
    void dropMidiEdit() noexcept { midiEditBatch_.reset(); }
    [[nodiscard]] bool undoMidiEdit();
    [[nodiscard]] bool redoMidiEdit();
    [[nodiscard]] bool canUndoMidiEdit() const noexcept;
    [[nodiscard]] bool canRedoMidiEdit() const noexcept;
    void clearMidiEditHistory() noexcept;
    [[nodiscard]] cydaw::base::Result startMidiRecording(
        std::uint64_t trackId,
        std::uint64_t clipId,
        bool overdub,
        MidiRecordQuantization quantization);
    [[nodiscard]] bool pollMidiRecording();
    void stopMidiRecording(bool commit = true);
    [[nodiscard]] bool isMidiRecording() const noexcept;
    [[nodiscard]] int droppedMidiRecordingEvents() const noexcept;
    [[nodiscard]] std::size_t midiRecordingNoteCount() const noexcept;
    // A note or a controller the live track hears: kept, while it records,
    // where it was played on what was heard. Any thread.
    void recordLive(const cydaw::midi::Message& message) noexcept;
    void setMidiTrackMixer(std::uint64_t trackId,
                           float gainDb,
                           float pan,
                           bool muted,
                           bool solo);
    [[nodiscard]] std::uint64_t addMidiAutomationPoint(
        std::uint64_t trackId, double timeSeconds, float valueDb);
    [[nodiscard]] bool updateMidiAutomationPoint(
        std::uint64_t trackId, std::uint64_t id,
        double timeSeconds, float valueDb);
    [[nodiscard]] bool setMidiAutomationPointCurve(
        std::uint64_t trackId, std::uint64_t id,
        AutomationCurve curve, float curveAmount);
    [[nodiscard]] bool removeMidiAutomationPoint(
        std::uint64_t trackId, std::uint64_t id);
    [[nodiscard]] std::vector<AutomationPoint> midiAutomationPoints(
        std::uint64_t trackId) const;
    // A whole lane at once (a curve editor's edit): its points' ids kept (0:
    // a fresh one), their shapes and handles too, in time order.
    void replaceMidiAutomationPoints(std::uint64_t trackId, std::vector<AutomationPoint> points);
    [[nodiscard]] std::uint64_t addMidiClipAutomationPoint(
        std::uint64_t trackId, std::uint64_t clipId,
        double timeSeconds, float valueDb);
    [[nodiscard]] bool updateMidiClipAutomationPoint(
        std::uint64_t trackId, std::uint64_t clipId, std::uint64_t id,
        double timeSeconds, float valueDb);
    [[nodiscard]] bool setMidiClipAutomationPointCurve(
        std::uint64_t trackId, std::uint64_t clipId, std::uint64_t id,
        AutomationCurve curve, float curveAmount);
    [[nodiscard]] bool removeMidiClipAutomationPoint(
        std::uint64_t trackId, std::uint64_t clipId, std::uint64_t id);
    [[nodiscard]] std::vector<AutomationPoint> midiClipAutomationPoints(
        std::uint64_t trackId, std::uint64_t clipId) const;
    [[nodiscard]] bool setMidiTrackArmed(std::uint64_t trackId,
                                         bool armed) noexcept;
    // The name the launcher, the mixer and the project show for the track.
    [[nodiscard]] bool setMidiTrackName(std::uint64_t trackId,
                                        cydaw::base::Text name);
    [[nodiscard]] cydaw::base::Result setMidiTrackInstrumentGraph(
        std::uint64_t trackId,
        const cydaw::engine::PolySynthGraphPlan& graph);
    [[nodiscard]] cydaw::engine::PolySynthGraphPlan midiTrackInstrumentGraph(
        std::uint64_t trackId) const;
    [[nodiscard]] cydaw::base::Result setMidiTrackPlugin(std::uint64_t trackId, const cydaw::base::File&,
                                                       const cydaw::base::MemoryBlock* state = nullptr);
    // The same for an instrument that is not loaded: silent, kept.
    [[nodiscard]] cydaw::base::Result setMidiTrackPluginOffline(std::uint64_t trackId, const cydaw::base::File& pluginFile,
                                                                const cydaw::base::Text& name, const cydaw::base::MemoryBlock& state,
                                                                IsolatedPluginHost::Offline reason, const cydaw::base::Text& message);
    void clearMidiTrackPlugin(std::uint64_t trackId);
    void setMidiTrackFrozen(std::uint64_t trackId, bool frozen) noexcept;
    [[nodiscard]] IsolatedPluginHost* midiTrackPlugin(std::uint64_t trackId) const noexcept;
    // What the graph places after the instrument on a MIDI track: the chain
    // an Ableton or Bitwig user drops behind their synth.
    [[nodiscard]] cydaw::base::Result setMidiTrackEffectGraph(
        std::uint64_t trackId, const cydaw::engine::NativeDspGraph& graph);
    [[nodiscard]] cydaw::engine::NativeDspGraph midiTrackEffectGraph(
        std::uint64_t trackId) const;
    // Values only, the way a knob changes them: no recompilation when the
    // chain's shape is unchanged. Fails when it is, and the caller recompiles.
    [[nodiscard]] cydaw::base::Result updateMidiTrackEffectParameters(
        std::uint64_t trackId, const cydaw::engine::NativeDspGraph& graph);
    // The chain's control nodes and what each put out last block — an LFO's
    // position, a range node's mapped value. Read on the message thread.
    [[nodiscard]] std::vector<std::pair<std::uint64_t, float>>
        midiTrackControlValues(std::uint64_t trackId) const;
    // The same taps on an instrument track's effect chain; the instrument
    // itself is that chain's input node.
    void setMidiTrackNodeTaps(std::uint64_t trackId,
                              const std::vector<NativeDspRuntime::TapRequest>& taps);
    // The same automation on an instrument track's effect chain.
    void setMidiTrackNativeAutomation(std::uint64_t trackId, std::vector<NativeDspRuntime::AutomationLane> lanes);
    // A parameter of an instrument's voice following the timeline (its
    // filter's cutoff, a wavetable's position...), heard on every voice.
    struct VoiceAutomationLane {
        cydaw::engine::PolyVoiceTarget target {};
        // Which of an instrument's own settings (Prisme's, Kick's...).
        std::uint16_t index {};
        bool logarithmic {};
        std::vector<NativeDspRuntime::AutomationPoint> points;
        // The setting's range: a curve swinging past its points stays in it.
        float minimum { -std::numeric_limits<float>::max() };
        float maximum { std::numeric_limits<float>::max() };
    };
    void setMidiTrackVoiceAutomation(std::uint64_t trackId, std::vector<VoiceAutomationLane> lanes);
    // The control cables of an instrument's graph that move its voices.
    void setMidiTrackVoiceModulations(std::uint64_t trackId,
                                      std::vector<cydaw::engine::PolyVoiceModulation> modulations);
    // ---- An instrument container's pads (InstrumentContainers.h) ----
    // A Drum Machine's pads, an Instrument Layer's or Selector's layers: the
    // track's instrument card says how they hear its notes.
    // Pad `pad`: its instrument's plan and the effects after it (values only
    // when its chain keeps its shape; else compiled again).
    static constexpr std::size_t maximumRackPads = 128;
    [[nodiscard]] cydaw::base::Result setMidiTrackRackPad(std::uint64_t trackId, std::size_t pad,
                                                   const cydaw::engine::PolySynthGraphPlan& plan,
                                                   const cydaw::engine::NativeDspGraph& effects);
    struct PadMix {
        // Its key on a drum machine; on a layer, any key (0): whether it
        // sounds at all (-1: the pad is empty, or its container is not the
        // track's instrument).
        int note { -1 };
        // The note a drum pad plays (-1: its key).
        int playAs { -1 };
        float gainDb {};
        float pan {};
        bool muted {};
        bool solo {};
        // Pads of one group cut each other; 0: none.
        int choke {};
        // A layer's keys and velocities (the notes it plays).
        int keyLow {};
        int keyHigh { 127 };
        int velocityLow { 1 };
        int velocityHigh { 127 };
    };
    void setMidiTrackRackPadMix(std::uint64_t trackId, std::size_t pad, const PadMix& mix);
    // How loud it sounds now (linear, falling).
    [[nodiscard]] float midiTrackRackPadPeak(std::uint64_t trackId, std::size_t pad) const;
    // The layer an Instrument Selector plays now (0-based; -1: none).
    [[nodiscard]] int midiTrackSelectedLayer(std::uint64_t trackId) const;
    [[nodiscard]] bool readMidiTrackNodeTap(std::uint64_t trackId, std::uint64_t nodeId, bool input,
                                            cydaw::engine::AudioAnalysisFrame& frame) const;
    // The notes that go through its MIDI effects, or the simulator's (0): the
    // stages looked at (MidiTap), and those since `from`.
    void setMidiTapStages(std::uint64_t trackId, std::uint32_t stages);
    std::uint64_t readMidiTap(std::uint64_t trackId, std::uint64_t from, std::vector<cydaw::engine::MidiTap::Event>& into,
                              std::uint32_t& now) const;
    [[nodiscard]] bool setLiveMidiTrack(std::uint64_t trackId) noexcept;
    [[nodiscard]] std::uint64_t liveMidiTrackId() const noexcept;
    // ---- An instrument track's MIDI inputs and output ----
    // What it hears while it is the live one (armed, else picked):
    // allMidiInputs (every keyboard plugged in and the computer's),
    // computerKeyboardInput (the computer's alone), or a device's
    // identifier; none: nothing.
    static constexpr const char* allMidiInputs = "*";
    static constexpr const char* computerKeyboardInput = "keyboard";
    void setMidiTrackInputs(std::uint64_t trackId, std::vector<cydaw::base::Text> inputs);
    [[nodiscard]] std::vector<cydaw::base::Text> midiTrackInputs(std::uint64_t trackId) const;
    // Its notes (after its MIDI effects) also sent to a MIDI output: a
    // device's identifier, empty for none.
    void setMidiTrackOutput(std::uint64_t trackId, const cydaw::base::Text& identifier);
    [[nodiscard]] cydaw::base::Text midiTrackOutput(std::uint64_t trackId) const;
    // ---- A hardware synth in the instrument's place (ExternalSynthReturn.h) ----
    // Its graph holds an External Synth card: the notes go to the track's MIDI
    // output, and what comes back is the instrument's sound.
    [[nodiscard]] bool midiTrackHasExternalSynth(std::uint64_t trackId) const noexcept;
    void setMidiTrackExternalSynth(std::uint64_t trackId, const std::optional<ExternalSynthSetup>& setup);
    [[nodiscard]] ExternalSynthState externalSynthState(std::uint64_t trackId) const;
    // Plays a few notes and times their sound's return (the state says when
    // it is done).
    [[nodiscard]] cydaw::base::Result measureExternalSynth(std::uint64_t trackId);
    // Its bank, program and knobs sent again.
    void recallExternalSynth(std::uint64_t trackId);
    // The computer's keys: on the live track when it hears them.
    void controllerMidiMessage(const cydaw::midi::Message& message);
    void computerKeyboardNote(int note, float velocity, bool on);
    // A key of a keyboard on the screen: always on the live track.
    void screenKeyboardNote(int note, float velocity, bool on);
    // ---- Activity, for the lights: counters that move with each message ----
    [[nodiscard]] std::uint32_t midiInputActivity(const cydaw::base::Text& identifier) const noexcept;
    [[nodiscard]] std::uint32_t computerKeyboardActivity() const noexcept;
    [[nodiscard]] std::uint32_t midiInActivity() const noexcept;
    [[nodiscard]] std::uint32_t midiOutActivity() const noexcept;
    // The notes an instrument track's clips played.
    [[nodiscard]] std::uint32_t midiTrackClipActivity(std::uint64_t trackId) const noexcept;
    // Whether it is the track the MIDI inputs play now.
    [[nodiscard]] bool midiTrackHearsInputs(std::uint64_t trackId) const noexcept;
    // A message sent out by another part (the transport's clock).
    void noteMidiOut() noexcept { midiOutCount_.fetch_add(1, std::memory_order_relaxed); }
    // ---- A track's audio inputs: the main one and three more (routed into
    // it), their levels lately (peaks, falling) ----
    [[nodiscard]] std::array<float, 4> trackInputLevels(std::size_t trackIndex) const noexcept;
    [[nodiscard]] std::array<float, 4> midiTrackInputLevels(std::uint64_t trackId) const noexcept;
    // Whether arming follows the track the keyboard plays (CyDAW 1: the live
    // track is the armed one, one at a time) or is the person's own (CyDAW 2:
    // tracks are armed by hand, several at once; the keyboard plays the
    // selected track, or the armed ones' when some are armed).
    void setArmFollowsMidiInput(bool follows) noexcept;
    // Which messages of the MIDI inputs reach the instruments: the
    // controllers keep those they map, and a device set to control only.
    // Called on the MIDI thread; null lets everything through.
    using MidiInputGate = std::function<bool(const cydaw::base::Text& identifier, const cydaw::midi::Message& message)>;
    void setMidiInputGate(MidiInputGate gate);
    // The track the keyboard and the MIDI input play now.
    [[nodiscard]] std::uint64_t midiInputTrackId() const noexcept;
    [[nodiscard]] bool startMidiClipPreview(std::uint64_t trackId,
                                            std::uint64_t clipId,
                                            int sceneIndex);
    // `quantized`: at the next launch boundary (else now).
    [[nodiscard]] bool stopMidiClipPreview(std::uint64_t trackId, bool quantized = false);
    // The scene waiting for its boundary; -2: a stop waits; -1: nothing.
    [[nodiscard]] int pendingMidiLauncherScene(std::uint64_t trackId) const noexcept;
    [[nodiscard]] bool startMidiClipEditorPreview(
        std::uint64_t trackId, std::uint64_t clipId,
        double localStartSeconds = 0.0);
    [[nodiscard]] bool stopMidiClipEditorPreview(std::uint64_t trackId);
    [[nodiscard]] bool isMidiClipEditorPreviewing(
        std::uint64_t trackId, std::uint64_t clipId) const noexcept;
    [[nodiscard]] double midiClipEditorPreviewPositionSeconds(
        std::uint64_t trackId) const noexcept;
    [[nodiscard]] int activeMidiLauncherScene(
        std::uint64_t trackId) const noexcept;
    [[nodiscard]] float midiLauncherClipProgress(
        std::uint64_t trackId) const noexcept;
    [[nodiscard]] double midiLauncherClipPositionSeconds(
        std::uint64_t trackId) const noexcept;
    // What the track's newest voice plays now (a Prisme's, a synth's of the
    // family): its modulated settings, LFOs and envelopes. False when no
    // voice of theirs plays.
    [[nodiscard]] bool midiTrackVoiceLive(std::uint64_t trackId, cydaw::engine::VoiceLive& out) const noexcept;
    void setTempo(double beatsPerMinute);
    // The tempo the project begins with.
    [[nodiscard]] double tempo() const noexcept;
    // The one in force where the song is (stopped: the first).
    [[nodiscard]] double tempoNow() const noexcept;
    // The launched clips are played at it: to call regularly.
    void followTempo();
    using TempoPoint = cydaw::engine::TempoMap::Point;
    [[nodiscard]] const std::vector<TempoPoint>& tempoChanges() const noexcept { return tempoChanges_; }
    [[nodiscard]] const cydaw::engine::TempoMap& tempoMap() const noexcept { return *tempoMap_; }
    [[nodiscard]] double beatAtTime(double seconds) const noexcept { return tempoMap().beatAt(seconds); }
    [[nodiscard]] double timeAtBeat(double beat) const noexcept { return tempoMap().secondsAt(beat); }
    void setTempoChanges(std::vector<TempoPoint> changes);
    [[nodiscard]] bool anchorTempoBeat(double beat, double seconds);
    // The project's metre: how many beats a bar has (numerator) and their
    // value (denominator). The tempo counts quarter notes, so a bar lasts
    // numerator * 4 / denominator of them (5/4: five, 7/8: three and a half).
    void setTimeSignature(int numerator, int denominator);
    [[nodiscard]] int timeSignatureNumerator() const noexcept { return timeSignatureNumerator_; }
    [[nodiscard]] int timeSignatureDenominator() const noexcept { return timeSignatureDenominator_; }
    [[nodiscard]] double beatsPerBar() const noexcept
    {
        return static_cast<double>(timeSignatureNumerator_) * 4.0 / static_cast<double>(timeSignatureDenominator_);
    }
    [[nodiscard]] double midiLengthSeconds() const noexcept;
    [[nodiscard]] std::uint64_t addAutomationPoint(std::size_t trackIndex,
                                                    double timeSeconds,
                                                    float valueDb);
    [[nodiscard]] bool updateAutomationPoint(std::size_t trackIndex,
                                             std::uint64_t id,
                                             double timeSeconds,
                                             float valueDb);
    [[nodiscard]] bool setAutomationPointCurve(
        std::size_t trackIndex, std::uint64_t id,
        AutomationCurve curve, float curveAmount);
    [[nodiscard]] bool removeAutomationPoint(std::size_t trackIndex, std::uint64_t id);
    void clearAutomation(std::size_t trackIndex);
    [[nodiscard]] std::vector<AutomationPoint> automationPoints(std::size_t trackIndex) const;
    void replaceAutomationPoints(std::size_t trackIndex, std::vector<AutomationPoint> points);
    [[nodiscard]] std::uint64_t addPluginAutomationPoint(std::size_t trackIndex,
                                                          std::size_t pluginIndex,
                                                          std::uint32_t parameterIndex,
                                                          cydaw::base::Text parameterName,
                                                          double timeSeconds,
                                                          float normalisedValue);
    [[nodiscard]] bool updatePluginAutomationPoint(std::size_t trackIndex,
                                                    std::size_t pluginIndex,
                                                    std::uint32_t parameterIndex,
                                                    std::uint64_t id,
                                                    double timeSeconds,
                                                    float normalisedValue);
    [[nodiscard]] bool setPluginAutomationPointCurve(
        std::size_t trackIndex, std::size_t pluginIndex,
        std::uint32_t parameterIndex, std::uint64_t id,
        AutomationCurve curve, float curveAmount);
    [[nodiscard]] bool removePluginAutomationPoint(std::size_t trackIndex,
                                                    std::size_t pluginIndex,
                                                    std::uint32_t parameterIndex,
                                                    std::uint64_t id);
    void clearPluginAutomation(std::size_t trackIndex,
                               std::size_t pluginIndex,
                               std::uint32_t parameterIndex);
    void replacePluginAutomationPoints(std::size_t trackIndex,
                                       std::size_t pluginIndex,
                                       std::uint32_t parameterIndex,
                                       cydaw::base::Text parameterName,
                                       std::vector<PluginAutomationPoint> points);
    [[nodiscard]] std::vector<PluginAutomationPoint> pluginAutomationPoints(
        std::size_t trackIndex,
        std::size_t pluginIndex,
        std::uint32_t parameterIndex) const;
    [[nodiscard]] std::vector<PluginAutomationLane> pluginAutomationLanes(
        std::size_t trackIndex) const;
    [[nodiscard]] bool setLauncherClip(std::size_t trackIndex,
                                       int sceneIndex,
                                       cydaw::base::Text name,
                                       double sourceOffsetSeconds,
                                       double durationSeconds,
                                       bool looping = true,
                                       std::uint32_t colour = 0xff4fd3ae,
                                       const cydaw::base::File& sourceFile = {},
                                       bool keepMissingSource = false);
    [[nodiscard]] bool createEmptyLauncherClip(
        std::size_t trackIndex, int sceneIndex, cydaw::base::Text name,
        double durationSeconds = 4.0,
        std::uint32_t colour = 0xff4fd3ae);
    [[nodiscard]] std::optional<LauncherClip> launcherClip(
        std::size_t trackIndex, int sceneIndex) const;
    [[nodiscard]] bool setLauncherClipTimelineBounds(
        std::size_t trackIndex, int sceneIndex, double durationSeconds,
        double playStartSeconds, double playEndSeconds,
        double loopStartSeconds, double loopEndSeconds, bool looping);
    [[nodiscard]] cydaw::base::Result addLauncherClipEventFromFile(
        std::size_t trackIndex, int sceneIndex,
        const cydaw::base::File& sourceFile, double localStartSeconds,
        std::uint64_t* newEventId = nullptr);
    [[nodiscard]] cydaw::base::Result replaceLauncherClipEvents(
        std::size_t trackIndex, int sceneIndex,
        std::vector<AudioEvent> events);
    [[nodiscard]] bool updateLauncherClipEvent(
        std::size_t trackIndex, int sceneIndex, std::uint64_t eventId,
        double localStartSeconds, double sourceOffsetSeconds,
        double durationSeconds, double sourceDurationSeconds,
        double fadeInSeconds = -1.0, double fadeOutSeconds = -1.0);
    [[nodiscard]] bool setLauncherClipEventProperties(
        std::size_t trackIndex, int sceneIndex, std::uint64_t eventId,
        float gainDb, double sourceTempoBpm, StretchMode mode);
    [[nodiscard]] std::uint64_t addLauncherClipAutomationPoint(
        std::size_t trackIndex, int sceneIndex,
        double timeSeconds, float valueDb);
    [[nodiscard]] bool updateLauncherClipAutomationPoint(
        std::size_t trackIndex, int sceneIndex, std::uint64_t id,
        double timeSeconds, float valueDb);
    [[nodiscard]] bool setLauncherClipAutomationPointCurve(
        std::size_t trackIndex, int sceneIndex, std::uint64_t id,
        AutomationCurve curve, float curveAmount);
    [[nodiscard]] bool removeLauncherClipAutomationPoint(
        std::size_t trackIndex, int sceneIndex, std::uint64_t id);
    [[nodiscard]] std::vector<AutomationPoint> launcherClipAutomationPoints(
        std::size_t trackIndex, int sceneIndex) const;
    [[nodiscard]] std::uint64_t splitLauncherClipEvent(
        std::size_t trackIndex, int sceneIndex, std::uint64_t eventId,
        double localTimelineSeconds);
    [[nodiscard]] bool removeLauncherClipEvent(
        std::size_t trackIndex, int sceneIndex, std::uint64_t eventId);
    [[nodiscard]] std::uint64_t addLauncherClipEventStretchMarker(
        std::size_t trackIndex, int sceneIndex, std::uint64_t eventId,
        double sourceSeconds, double localTimelineSeconds);
    [[nodiscard]] bool updateLauncherClipEventStretchMarker(
        std::size_t trackIndex, int sceneIndex, std::uint64_t eventId,
        std::uint64_t markerId, double localTimelineSeconds);
    [[nodiscard]] bool removeLauncherClipEventStretchMarker(
        std::size_t trackIndex, int sceneIndex, std::uint64_t eventId,
        std::uint64_t markerId);
    [[nodiscard]] bool clearLauncherClip(std::size_t trackIndex, int sceneIndex);
    // A launcher clip put back whole, as it was (an editor's undo): the slot
    // of its scene takes it.
    [[nodiscard]] bool restoreLauncherClip(std::size_t trackIndex, const LauncherClip& clip);
    // A launcher clip's automation lanes (LauncherClip::lanes).
    [[nodiscard]] bool setLauncherClipLanes(
        std::size_t trackIndex, int sceneIndex,
        std::map<cydaw::base::Text, std::vector<AutomationPoint>> lanes);
    [[nodiscard]] bool transferLauncherClip(
        std::size_t sourceTrackIndex, int sourceSceneIndex,
        std::size_t targetTrackIndex, int targetSceneIndex,
        bool copy);
    [[nodiscard]] std::vector<LauncherClip> launcherClips(std::size_t trackIndex) const;
    [[nodiscard]] bool launchClip(std::size_t trackIndex, int sceneIndex);
    // While one lives, what is launched or stopped does so on one frame: the
    // boundary as it was when it began.
    class Launching final {
    public:
        // `several`: without a quantisation they start a moment later rather
        // than each as soon as it is ready.
        explicit Launching(AudioTrackController& engine, const bool several = false)
            : together_(engine.gate_), engine_(engine), first_(!engine.launchingDue_.has_value())
        {
            if (!first_)
                return;
            auto due = engine.launchDue();
            if (several && due < 0 && engine.masterOutput_.plays())
                due = engine.launchDueIn(0.02);
            engine.launchingDue_ = due;
        }
        ~Launching()
        {
            if (first_)
                engine_.launchingDue_.reset();
        }
        Launching(const Launching&) = delete;
        Launching& operator=(const Launching&) = delete;

    private:
        cydaw::audio::TransportGate::Together together_;
        AudioTrackController& engine_;
        bool first_ {};
    };
    // When what is launched now would start, on the master's clock.
    [[nodiscard]] double nextLaunchSeconds() const noexcept;
    // Clips started together, at once and from their start, the
    // arrangement off: what played when the transport stopped, on play.
    struct ClipToRestart {
        bool midi {};
        std::size_t trackIndex {};
        std::uint64_t midiTrackId {};
        std::uint64_t midiClipId {};
        int sceneIndex {};
    };
    [[nodiscard]] bool restartLauncherClips(const std::vector<ClipToRestart>& clips);
    [[nodiscard]] bool stopLauncherTrack(std::size_t trackIndex,
                                         bool quantized = true);
    void stopLauncher();
    [[nodiscard]] int activeLauncherScene(std::size_t trackIndex) const noexcept;
    [[nodiscard]] int pendingLauncherScene(std::size_t trackIndex) const noexcept;
    [[nodiscard]] float launcherClipProgress(
        std::size_t trackIndex) const noexcept;
    [[nodiscard]] double launcherClipPositionSeconds(
        std::size_t trackIndex) const noexcept;
    void setLaunchQuantization(LaunchQuantization quantization) noexcept;
    [[nodiscard]] LaunchQuantization launchQuantization() const noexcept;

    void play();
    void stop();
    // While a project loads, every clip restored on a track rebuilds that
    // track's arrangement plan, and each rebuild waits for the read-ahead
    // buffers to fill — five waits per track. Between these two calls the
    // rebuilds are only noted, and done once per track at the end, which
    // returns the first failure among them. The launcher's plans likewise.
    void beginArrangementBatch() noexcept;
    [[nodiscard]] cydaw::base::Result endArrangementBatch();
    // The same for MIDI tracks: each publishes its notes once, at the end.
    void beginMidiBatch() noexcept { ++midiBatchDepth_; }
    void endMidiBatch();
    void setPosition(double seconds);
    void setArrangementPlaybackEnabled(bool enabled) noexcept;
    [[nodiscard]] bool arrangementPlaybackEnabled() const noexcept;
    void setLooping(bool shouldLoop);
    void setLoopRange(double startSeconds, double endSeconds);
    void resetLoopRange();
    [[nodiscard]] double loopStart() const noexcept;
    [[nodiscard]] double loopEnd() const noexcept;
    [[nodiscard]] bool hasExplicitLoopRange() const noexcept;

    [[nodiscard]] cydaw::base::Result startRecording(
        const cydaw::base::File& destination);
    void stopRecording();
    [[nodiscard]] bool isRecording() const noexcept;
    // Where the last take begins on the song, in seconds, once it has.
    [[nodiscard]] std::optional<double> takeStart() const noexcept { return recorder_.takeStart(); }
    // How far behind the song what is recorded comes: the mix, the sound card
    // and its input (`audio`), then what the person adds to it.
    [[nodiscard]] int recordingLatencySamples(bool audio);
    void setRecordingOffsetMs(double milliseconds) noexcept { recordingOffsetMs_ = cydaw::base::limit(-500.0, 500.0, milliseconds); }
    // The tracks rendered by several threads when it is worth it.
    void setParallelRendering(bool on);
    [[nodiscard]] bool parallelRendering() const noexcept { return mixerSource_.helpers() > 0; }
    [[nodiscard]] int renderHelpers() const noexcept { return mixerSource_.helpers(); }
    // Tracks and buses whose effects rest (nothing comes in, nothing rings).
    [[nodiscard]] int chainsResting() const noexcept;
    [[nodiscard]] int tracksRenderedTogether() const noexcept { return mixerSource_.renderedTogether(); }
    [[nodiscard]] double recordingOffsetMs() const noexcept { return recordingOffsetMs_; }
    [[nodiscard]] cydaw::base::Result commitRecordedTake(
        const cydaw::base::File& recordedFile,
        std::optional<std::size_t> targetTrack,
        double startSeconds,
        RecordedTakeResult& result,
        std::optional<std::uint64_t> targetClipId = std::nullopt);

    [[nodiscard]] cydaw::base::Result startMasterExport(const cydaw::base::File& destination);
    [[nodiscard]] cydaw::base::Result startMidiBounce(std::uint64_t track, const cydaw::base::File& destination,
                                                     double from, double duration, bool preFader);
    [[nodiscard]] cydaw::base::Result finishMasterExport();
    void cancelMasterExport();
    [[nodiscard]] bool isMasterExporting() const noexcept;
    // Nothing to the sound card (an automated session): the mix, its meters
    // and an export of it go on as before, the speakers stay quiet.
    void setSpeakersSilenced(const bool silenced) noexcept { sourcePlayer_.setGain(silenced ? 0.0f : 1.0f); }
    [[nodiscard]] bool speakersSilenced() const noexcept { return sourcePlayer_.getGain() <= 0.0f; }
    [[nodiscard]] bool masterExportComplete() const noexcept;
    [[nodiscard]] double masterExportProgress() const noexcept;
    [[nodiscard]] int droppedMasterExportBlocks() const noexcept;

    [[nodiscard]] bool hasAudioFile() const noexcept;
    [[nodiscard]] bool isPlaying() const noexcept;
    [[nodiscard]] double position() const noexcept;
    [[nodiscard]] double length() const noexcept;
    [[nodiscard]] cydaw::base::Text audioDeviceDescription();
    [[nodiscard]] int droppedRecordingBlocks() const noexcept;
    [[nodiscard]] int mixLatencySamples() const noexcept;
    // What a track's own devices make it late by (look-aheads, oversamplers,
    // plugins), and what the mix holds it back by to meet the others.
    [[nodiscard]] int trackLatencySamples(std::size_t index) const noexcept;
    [[nodiscard]] int midiTrackLatencySamples(std::uint64_t trackId) const noexcept;
    [[nodiscard]] int trackCompensationSamples(std::size_t index) const noexcept;
    [[nodiscard]] int midiTrackCompensationSamples(std::uint64_t trackId) const noexcept;

    [[nodiscard]] cydaw::integration::DeviceManager& deviceManager() noexcept;
    [[nodiscard]] cydaw::audio::AudioFormatManager& formatManager() noexcept;
    [[nodiscard]] cydaw::midi::KeyboardState& keyboardState() noexcept;

    // ---- Routing between tracks -----------------------------------------------
    // A track, as the routing names it: an audio track by its index, a MIDI
    // track by its id.
    struct TrackRoute {
        bool midi {};
        std::size_t index {};
        std::uint64_t id {};
    };
    struct TrackOutputRoute {
        std::optional<TrackRoute> destination; // none: the master
        float gainDb {};
        std::uint32_t inputBus {};             // the destination's input: 0 its main one
        bool preFader {};
        // An output bus of the sound card instead, straight from the track
        // (not through the master): 0 for none.
        std::uint64_t hardwareBus {};
        // Into it after its effects (they skip them), rather than before.
        bool hardwareAfterEffects {};
        std::uint32_t instrumentBus {};
    };
    struct TrackRouting {
        TrackRoute track;
        std::vector<TrackOutputRoute> outputs; // empty: the master
    };
    struct OfflineTarget {
        std::optional<TrackRoute> track; // none: the master mix
        cydaw::base::File file;
    };
    void prepareOfflineSession(double rate = 48'000.0);
    [[nodiscard]] cydaw::base::Result renderOfflineWaves(const std::vector<OfflineTarget>& targets, ArrangementRender& render);
    // Every track's outputs at once: into the master, or into other tracks
    // (their sound joins the destination's own, before its devices). Fails,
    // changing nothing, on a loop.
    cydaw::base::Result setTrackRouting(const std::vector<TrackRouting>& routing);

    // ---- The DJ mode and the Foundry -----------------------------------------
    // Their sound joins the master's mixer with the tracks (the master's
    // effects, gain and meter apply).
    [[nodiscard]] DjEngine& dj() noexcept { return *dj_; }
    [[nodiscard]] FoundryPlayer& foundryPlayer() noexcept { return *foundryPlayer_; }
    [[nodiscard]] FoundryPlayer& cinemaPlayer() noexcept { return *cinemaPlayer_; }
    // The Processing mode's: a sound before or after its processing.
    [[nodiscard]] FoundryPlayer& processingPlayer() noexcept { return *processingPlayer_; }

    // ---- The workshop's simulator ------------------------------------------
    // A device tried on its own, apart from the tracks: test signals into an
    // effect, a looped pattern or a keyboard into an instrument, the result
    // into the master (whose gain applies). Silent while inactive.
    enum class SimulationSource : int { none, sine, chords, noise, pinkNoise, drums, pulse, sample };
    struct SimulationNote {
        int noteNumber { 60 };
        double startBeats {};
        double lengthBeats { 1.0 };
        float velocity { 0.8f };
    };
    // Active while the workshop shows a device: the keyboard plays, the
    // effect's tail rings; playing runs the sources and the pattern.
    void setSimulationActive(bool active) noexcept;
    [[nodiscard]] bool isSimulationActive() const noexcept;
    void setSimulationPlaying(bool playing) noexcept;
    [[nodiscard]] bool isSimulationPlaying() const noexcept;
    // Seconds since play.
    [[nodiscard]] double simulationSeconds() const noexcept;
    // The device: an effect's graph (its input fed by the source), or an
    // instrument's voices and what its graph puts after them.
    cydaw::base::Result setSimulationEffect(const cydaw::engine::NativeDspGraph& graph, bool monoOutput);
    cydaw::base::Result setSimulationInstrument(const cydaw::engine::PolySynthGraphPlan& plan,
                                         const cydaw::engine::NativeDspGraph& chain,
                                         std::vector<cydaw::engine::PolyVoiceModulation> modulations);
    // Values only, the shape unchanged; fails when the shape changed.
    cydaw::base::Result updateSimulationParameters(const cydaw::engine::NativeDspGraph& graph);
    void setSimulationSource(SimulationSource source, float levelDb, float toneHz) noexcept;
    // What the device's other audio inputs (a sidechain) hear: the source
    // again, nothing, or a kick on every beat.
    enum class SimulationSideSource : int { same, silence, kick };
    void setSimulationSideSource(SimulationSideSource source) noexcept;
    // An audio file looped as the source (read whole, up to five minutes).
    cydaw::base::Result setSimulationSample(const cydaw::base::File& file);
    // Notes looped over lengthBeats at the session tempo; empty for none.
    void setSimulationPattern(std::vector<SimulationNote> notes, double lengthBeats);
    void simulationNoteOn(int noteNumber, float velocity);
    void simulationNoteOff(int noteNumber);
    void setSimulationOutputGainDb(float gainDb) noexcept;
    // The highest output peak (linear) since the last call.
    [[nodiscard]] float takeSimulationPeak() noexcept;
    // For the graph's displays and its knobs' live values.
    void setSimulationTaps(const std::vector<NativeDspRuntime::TapRequest>& taps);
    [[nodiscard]] bool readSimulationTap(std::uint64_t nodeId, bool input, cydaw::engine::AudioAnalysisFrame& frame) const;
    void simulationNodePeaks(const std::vector<std::uint64_t>& nodes, std::vector<float>& left, std::vector<float>& right) const;
    [[nodiscard]] std::vector<std::pair<std::uint64_t, float>> simulationControlValues() const;

    // ---- The library: an instrument or an effect heard before it is loaded ----
    // A second simulator, beside the tracks and after the master (as a sound
    // file's preview): the notes, or the test signal, once and not looped,
    // then what rings after them, then nothing. It takes no keyboard and
    // changes neither the project nor the transport.
    struct Audition {
        bool instrument {};
        cydaw::engine::NativeDspGraph chain;
        const cydaw::engine::PolySynthGraphPlan* plan {}; // an instrument's
        std::vector<cydaw::engine::PolyVoiceModulation> modulations;
        bool monoOutput {};
        std::vector<SimulationNote> notes;
        SimulationSource source { SimulationSource::chords };
        float sourceDb { -9.0f };
        double lengthBeats { 4.0 };
        double tailSeconds { 4.0 };
    };
    // Only while none sounds (see isAuditioning): the last one is left to
    // fade first.
    cydaw::base::Result startAudition(Audition audition);
    // Fades out in a few milliseconds.
    void stopAudition() noexcept;
    [[nodiscard]] bool isAuditioning() const noexcept;
    // Where it is, 0..1 over its notes (its tail: 1).
    [[nodiscard]] double auditionProgress() const noexcept;
    [[nodiscard]] float takeAuditionPeak() noexcept;
    // Lets go of what the last one played (its samples), once it is over.
    void clearAudition();
    cydaw::base::Result setAuditionSample(const cydaw::base::File& file);

private:
    struct Simulation;
    std::unique_ptr<Simulation> simulation_;
    std::unique_ptr<Simulation> libraryAudition_;
    static cydaw::base::Result readSimulationSample(cydaw::audio::AudioFormatManager& formats, const cydaw::base::File& file, Simulation& simulation);
    std::unique_ptr<DjEngine> dj_;
    std::unique_ptr<FoundryPlayer> foundryPlayer_;
    std::unique_ptr<FoundryPlayer> cinemaPlayer_;
    std::unique_ptr<FoundryPlayer> processingPlayer_;
    std::vector<SimulationNote> simulationPattern_;
    double simulationPatternBeats_ {};
    void publishSimulationPattern();
    // An instrument in the simulator takes the MIDI keyboards from the
    // tracks while it is active, and gives them back.
    void applySimulationMidi() noexcept;
    [[nodiscard]] bool simulationTakesMidi() const noexcept;
    // Which track takes the live input, after a selection, an arm, a
    // recording or the simulator changed.
    void refreshMidiInputs() noexcept;
    struct PlaybackTrack;
    struct ArrangementSessionTrackState {
        std::size_t trackIndex {};
        std::vector<AudioClip> clips;
    };
    struct ArrangementSessionState {
        std::vector<ArrangementSessionTrackState> tracks;
    };
    struct MidiSynthEngine;
    struct MidiPlaybackTrack;
    // What the live track hears, read by the inputs' callback.
    struct LiveMidiRoute {
        std::uint64_t trackId {};
        bool all { true };
        bool keyboard { true };
        std::vector<cydaw::base::Text> devices;
    };
    struct MidiSourceSlot {
        std::atomic<std::uint64_t> key {};
        std::atomic<std::uint32_t> count {};
    };
    void countMidiSource(const cydaw::base::Text& identifier) noexcept;
    void publishMidiOutputs();
    struct MidiEditState {
        std::uint64_t trackId {};
        std::uint64_t clipId {};
        double clipLengthBeats {};
        std::vector<MidiNote> notes;
        // Its start, stop and loop (an undo brings them back too).
        double playStartBeats {};
        double playEndBeats {};
        double loopStartBeats {};
        double loopEndBeats {};
        bool looping {};
        double startBeats {};
        std::vector<AutomationPoint> automation;
        std::map<cydaw::base::Text, std::vector<AutomationPoint>> lanes;
        // The clip was given whole (replaceMidiClip): its place and its gain
        // curve go back too.
        bool whole {};
    };
    struct MidiRecordingEvent {
        double timelineSeconds {};
        float velocity {};
        std::uint8_t noteNumber {};
        std::uint8_t channel { 1 };
        bool noteOn {};
        // A controller moved instead of a key (midi::controllers' numbers),
        // and where to; -1: a key.
        std::int16_t controller { -1 };
        std::int16_t value {};
    };
    // A controller moved while it records: the lane as it was, and what has
    // come since `from` (in the clip's beats), the hand's until the end.
    struct RecordedController {
        std::vector<AutomationPoint> before;
        double from {};
        std::vector<AutomationPoint> settled;
        std::vector<cydaw::midi::controllers::Sample> samples;
        bool fresh {}; // since the lane was last written
    };
    struct ActiveMidiRecordingNote {
        std::uint64_t noteId {};
        double startTimelineSeconds {};
        double startBeats {};
        float velocity {};
        bool active {};
    };

    // Whether the arrangement is what plays now.
    [[nodiscard]] bool arrangementPlays() const noexcept;
    // What plays from `seconds` read before it is asked to (bounded: a slow
    // disk is waited for no longer than that).
    void readAheadOf(double seconds, int milliseconds);
    static void await(const std::vector<std::function<bool()>>& ready, int milliseconds);
    // An audio track put in while the session plays: in step with it.
    void joinSession(PlaybackTrack& track);
    // The track off its clip, back to the arrangement: at `seconds` (not a
    // number: where the session is). Under a TransportGate::Together.
    void returnToArrangement(MidiPlaybackTrack& track, double seconds, bool plays);
    void launchMidiClip(MidiPlaybackTrack& track, const MidiClip& clip, int sceneIndex, std::int64_t dueFrame);
    // The clip a track plays in place of its arrangement, or null.
    [[nodiscard]] const MidiClip* playedMidiClip(const MidiPlaybackTrack& track) const noexcept;
    // Where a clip plays and loops, in seconds from its start.
    struct MidiClipRange {
        double start {};
        double end {};
        double loopStart {};
        double loopEnd {};
    };
    [[nodiscard]] MidiClipRange midiClipRange(const MidiClip& clip, double bpm) const noexcept;
    int arrangementBatchDepth_ {};
    int midiBatchDepth_ {};
    [[nodiscard]] PlaybackTrack* findTrack(std::size_t index) noexcept;
    [[nodiscard]] const PlaybackTrack* findTrack(std::size_t index) const noexcept;
    [[nodiscard]] MidiPlaybackTrack* findMidiTrack(std::uint64_t id) noexcept;
    [[nodiscard]] const MidiPlaybackTrack* findMidiTrack(
        std::uint64_t id) const noexcept;
    [[nodiscard]] MidiClip* findMidiClip(MidiPlaybackTrack& track,
                                         std::uint64_t clipId) noexcept;
    [[nodiscard]] const MidiClip* findMidiClip(
        const MidiPlaybackTrack& track,
        std::uint64_t clipId) const noexcept;
    void refreshTrackGains() noexcept;
    // The latency compensation follows the routing: a track waits for the
    // latest of what is routed into it, every cable for the latest of what
    // reaches its destination, the master for the latest path of all.
    void refreshLatencyCompensation() noexcept;
    void resetLatencyCompensation() noexcept;
    // The mixer's plan from routing_ and the tracks' latencies as they are.
    cydaw::base::Result rebuildRouting();
    void publishMidiSequence(MidiPlaybackTrack& track);
    void publishMidiTrackAutomation(MidiPlaybackTrack& track);
    void publishMidiClipAutomation(MidiPlaybackTrack& track,
                                   const MidiClip& clip);
    // `bpm`: the tempo it is written at (0: the one it plays at).
    void publishMidiClipPart(MidiPlaybackTrack& track, const MidiClip& clip, double bpm = 0.0);
    void publishAllMidiSequences();
    [[nodiscard]] MidiEditState captureMidiEditState(
        std::uint64_t trackId,
        std::uint64_t clipId) const;
    [[nodiscard]] bool restoreMidiEditState(const MidiEditState& state);
    void prepareMidiMutation(std::uint64_t trackId, std::uint64_t clipId);
    // A controller's value at a beat of the clip recorded; its lane written
    // up to `to`; everything recorded written and given back to the clip.
    void recordController(MidiPlaybackTrack& track, MidiClip& clip, int what, double beat, int value);
    void writeRecordedController(MidiClip& clip, int what, RecordedController& recorded, double to);
    void endRecordedControllers(MidiPlaybackTrack& track, MidiClip& clip, double to);
    [[nodiscard]] bool closeRecordedMidiNote(int channel,
                                             int noteNumber,
        double timelineSeconds);
    [[nodiscard]] double quantiseRecordedBeat(double beat) const noexcept;
    [[nodiscard]] double midiRecordQuantizationStep() const noexcept;
    [[nodiscard]] double recordingLoopAdjustedTime(
        double timelineSeconds,
        double noteStartSeconds) const noexcept;
    void publishTrackAutomation(PlaybackTrack& track);
    void publishTrackPluginAutomation(PlaybackTrack& track);
    [[nodiscard]] cydaw::base::Result rebuildArrangementPlan(PlaybackTrack& track);
    [[nodiscard]] cydaw::base::Result rebuildLauncherPlans(PlaybackTrack& track);
    // A file a clip plays, opened; null when it is missing or unreadable.
    [[nodiscard]] std::unique_ptr<cydaw::audio::AudioFormatReader> openSource(const cydaw::base::File& file);
    // The same without opening it again: looked at once a plan (a pass), read
    // when it changed.
    [[nodiscard]] std::optional<SourceFacts> sourceFacts(const cydaw::base::File& file, std::uint64_t pass);
    void refreshTransportRanges() noexcept;
    [[nodiscard]] double contentLength() const noexcept;
    [[nodiscard]] double transportLength() const noexcept;
    void giveNumbers(AudioClip& clip);
    void giveNumbers(MidiClip& clip);
    void recordArrangementEdit(
        PlaybackTrack& track, std::vector<AudioClip> previous);
    [[nodiscard]] bool restoreArrangementSessionState(
        const ArrangementSessionState& state,
        ArrangementSessionState& inverse);
    [[nodiscard]] bool restoreArrangementEditState(
        PlaybackTrack& track, const std::vector<AudioClip>& state);
    // The next launch boundary, a frame of the session's clock; -1: at once.
    [[nodiscard]] std::int64_t launchDue() const noexcept;
    [[nodiscard]] std::int64_t launchDueIn(double seconds) const noexcept
    {
        const auto now = masterOutput_.place();
        return now.clock + static_cast<std::int64_t>(now.rate * seconds);
    }
    [[nodiscard]] bool scheduleLauncherClip(std::size_t trackIndex, int sceneIndex, std::int64_t dueFrame,
                                            double localStartSeconds = 0.0);

    cydaw::integration::DeviceManager deviceManager_;
    cydaw::audio::AudioFormatManager formatManager_;
    cydaw::audio::ReadAheadScheduler readAheadThread_ { "CyDAW audio read-ahead" };
    // What the transports share: the blocks, the song's loop, its clock.
    cydaw::audio::TransportGate gate_;
    std::optional<std::int64_t> launchingDue_;
    struct KnownSource {
        std::optional<SourceFacts> facts;
        std::uint64_t pass {};
    };
    std::map<cydaw::base::Text, KnownSource> knownSources_;
    std::uint64_t sourcePass_ {};
    TrackMixer mixerSource_;
    MasterOutputAudioSource masterOutput_ { mixerSource_, gate_ };
    // Where each track's outputs go, for the solo: a bus a soloed track is
    // routed into is heard with it.
    std::vector<std::pair<const cydaw::audio::AudioSource*, std::vector<const cydaw::audio::AudioSource*>>> routingEdges_;
    // The routing as last published, by track identity rather than position:
    // a track moved keeps it, one removed leaves it, and the plan can be made
    // again when a plugin's latency changes.
    struct RoutingKey {
        const PlaybackTrack* audio {};
        std::uint64_t midi {};
        [[nodiscard]] bool operator==(const RoutingKey&) const = default;
    };
    struct KeptOutput {
        std::optional<RoutingKey> destination; // none: the master
        float gainDb {};
        std::uint32_t inputBus {};
        bool preFader {};
        std::uint64_t hardwareBus {};
        bool hardwareAfterEffects {};
        std::uint32_t instrumentBus {};
    };
    struct KeptRouting {
        RoutingKey track;
        std::vector<KeptOutput> outputs;
    };
    std::vector<KeptRouting> routing_;
    // The latencies the plan was made for: the plugins' poll makes it again
    // only when one changed.
    std::vector<std::pair<RoutingKey, int>> plannedLatencies_;
    // A cable's delay, kept while its length holds: a change of level must
    // not start it again.
    struct EdgeDelay {
        const cydaw::audio::AudioSource* from {};
        const cydaw::audio::AudioSource* to {};
        std::uint32_t bus {};
        bool preFader {};
        std::shared_ptr<AudioDelayLine> line;
        std::uint32_t instrumentBus {};
    };
    std::vector<EdgeDelay> edgeDelays_;
    // The level each cable is heard at, kept as long as the cable: a knob
    // moved glides from there.
    struct EdgeLevel {
        const cydaw::audio::AudioSource* from {};
        const cydaw::audio::AudioSource* to {};
        std::uint32_t bus {};
        bool preFader {};
        std::uint32_t instrumentBus {};
        std::uint64_t hardware {};
        bool afterEffects {};
        std::shared_ptr<float> heard;
    };
    std::vector<EdgeLevel> edgeLevels_;
    double modeRate_{48000};
    // The mode's block (the rendering thread's).
    cydaw::audio::BlockTimeline modeBlock_;
    std::atomic<bool> modeTimelineEnabled_{};
    std::atomic<bool> modeMidiPlaying_{true};
    std::atomic<float> masterGainDb_ {};
    std::atomic<bool> masterMuted_ {};
    cydaw::audio::AudioTransportSource samplePreviewTransport_;
    std::unique_ptr<cydaw::audio::PositionableAudioSource> samplePreviewReader_;
    std::atomic<float> samplePreviewGainDb_ { -3.0f };
    LoopAuditionSource loopAudition_ { samplePreviewGainDb_ };
    // The loop auditioned at the tempo, made again when the tempo moves.
    struct TempoPreview {
        cydaw::base::File file;
        SamplePreviewTempo tempo;
        int beats {};
        double sourceSeconds {};
        std::uint64_t generation {};
        std::shared_ptr<const LoopAuditionSource::Loop> loop;
        std::uint32_t checked {};
    } tempoPreview_;
    [[nodiscard]] cydaw::base::Result startTempoPreview(const cydaw::base::File& file, double startSeconds, const SamplePreviewTempo& tempo);
    std::unique_ptr<PlaybackTrack> clipPreviewTrack_;
    cydaw::audio::MixerAudioSource auditionMixer_;
    VirtualBusRouter virtualBusRouter_ { auditionMixer_ };
    cydaw::midi::MessageCollector midiCollector_;
    std::atomic_flag liveInputTaken_ {};
    // The inputs' messages through the gate, then into the collector.
    struct GatedMidiInput final : cydaw::midi::InputCallback {
        explicit GatedMidiInput(AudioTrackController& owner) : owner_(owner) {}
        void handleIncomingMidiMessage(cydaw::midi::Input* source, const cydaw::midi::Message& message) override;
        AudioTrackController& owner_;
    } gatedMidiInput_ { *this };
    cydaw::base::SpinLock midiGateLock_;
    std::shared_ptr<const MidiInputGate> midiGate_;
    // Guarded by midiGateLock_ too.
    std::shared_ptr<const LiveMidiRoute> liveRoute_;
    std::array<MidiSourceSlot, 32> midiSources_ {};
    std::atomic<std::uint32_t> midiInCount_ {};
    std::atomic<std::uint32_t> midiOutCount_ {};
    std::atomic<std::uint32_t> keyboardCount_ {};
    // What leaves for the hardware (MidiOuts.h).
    std::unique_ptr<SongMidiClock> midiClock_;
    std::unique_ptr<MidiOuts> midiOutputs_;
    cydaw::midi::KeyboardState midiKeyboardState_;
    cydaw::integration::SourcePlayer sourcePlayer_;
    InputRecorder recorder_;
    std::vector<std::unique_ptr<PlaybackTrack>> tracks_;
    std::vector<ArrangementSessionState> arrangementSessionUndoStates_;
    std::vector<ArrangementSessionState> arrangementSessionRedoStates_;
    std::optional<ArrangementSessionState> arrangementEditBatch_;
    std::vector<std::unique_ptr<MidiPlaybackTrack>> midiTracks_;
    std::uint64_t nextMidiTrackId_ { 1 };
    std::uint64_t nextMidiClipId_ { 1 };
    std::uint64_t nextMidiNoteId_ { 1 };
    std::uint64_t nextAudioClipId_ { 1 };
    std::uint64_t nextStretchMarkerId_ { 1 };
    std::uint64_t nextAudioEventId_ { 1'000'000 };
    std::uint64_t nextClipAutomationPointId_ { 2'000'000 };
    std::atomic<std::uint64_t> liveMidiTrackId_ {};
    bool armFollowsMidiInput_ { true };
    std::uint64_t midiEditSteps_ {};
    std::uint64_t arrangementEditSteps_ {};
    std::vector<MidiEditState> midiEditUndoStates_;
    std::vector<MidiEditState> midiEditRedoStates_;
    std::optional<MidiEditState> midiEditBatch_;
    cydaw::realtime::SpscRing<MidiRecordingEvent, 2'048>
        midiRecordingEvents_;
    // Several inputs may play at once.
    cydaw::base::SpinLock midiRecordingLock_;
    // Which of the channels played are the clip's own (under that lock).
    cydaw::midi::LiveChannels midiRecordingChannels_;
    std::map<int, RecordedController> recordedControllers_;
    std::atomic<double> midiRecordingLate_ {};
    double recordingOffsetMs_ {};
    std::array<ActiveMidiRecordingNote, 16 * 128>
        activeMidiRecordingNotes_ {};
    std::atomic<bool> midiRecordingActive_ {};
    std::atomic<int> droppedMidiRecordingEvents_ {};
    std::uint64_t midiRecordingTrackId_ {};
    std::uint64_t pluginStateEdits_ {};
    std::uint64_t midiRecordingClipId_ {};
    MidiRecordQuantization midiRecordQuantization_ {
        MidiRecordQuantization::sixteenthBeat
    };
    std::size_t midiRecordingNoteCount_ {};
    double tempoBpm_ { 120.0 };
    void publishTempoMap();
    std::vector<TempoPoint> tempoChanges_;
    std::shared_ptr<const cydaw::engine::TempoMap> tempoMap_ { std::make_shared<const cydaw::engine::TempoMap>() };
    int timeSignatureNumerator_ { 4 };
    int timeSignatureDenominator_ { 4 };
    bool looping_ {};
    bool loopRangeExplicit_ {};
    double loopStartSeconds_ {};
    double loopEndSeconds_ {};
    LaunchQuantization launchQuantization_ { LaunchQuantization::oneBar };
    std::atomic<bool> arrangementPlaybackEnabled_ { true };
    std::atomic<int> mixLatencySamples_ {};
    cydaw::engine::NativeDspGraph defaultNativeDspGraph_;
    cydaw::base::File masterExportDestination_;
    std::uint64_t bounceTrack_ {};
    double bouncePreviousPosition_ {};
    void detachBounceTap() noexcept;
    bool masterExportPreviousLooping_ {};
};

} // namespace cydaw::app
