#include <cassert>
#include <cydaw/audio/SampleBuffer.h>
#include <cydaw/audio/Math.h>
#include <cydaw/base/Utilities.h>
#include <cydaw/integration/CyAudioCoreDeviceManager.h>
#include <cydaw/midi/Devices.h>
#include <cydaw/midi/LiveChannels.h>
#include <cydaw/midi/LiveInput.h>
#include <cydaw/audio/Devices.h>
#include <cydaw/audio/Sources.h>
#include <cydaw/midi/StandardMidiFile.h>
#include <cydaw/base/Thread.h>
#include <cydaw/integration/AudioFiles.h>
#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#include <cydaw/integration/CyAudioCoreAudioFormats.h>
#include "MidiEffectsHost.h"
#include <cydaw/engine/Modulators.h>
#include "AudioTrackController.h"
#include "ClipControllers.h"
#include "ClipWindow.h"
#include "OfflineRender.h"
#include "PlanSynthesiser.h"
#include "KeyLatencyProbe.h"
#include "ExternalSynthReturn.h"
#include "MidiOuts.h"
#include "Localization.h"

#include <cydaw/engine/TimeStretch.h>
#include <cydaw/engine/PolyVoice.h>
#include <cydaw/engine/BuiltinProcessors.h>
#include <cydaw/engine/ChannelLayout.h>
#include <cydaw/engine/Loudness.h>
#include <cydaw/engine/NativeDspCompiler.h>
#include <cydaw/audio/Denormals.h>
#include <cydaw/engine/SessionClock.h>
#include <cydaw/audio/FiniteGuard.h>

#include <algorithm>
#include <bitset>
#include <cmath>
#include <limits>
#include <numbers>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace cydaw::app {

namespace controllers = cydaw::midi::controllers;

namespace {
constexpr double transportHorizonSeconds = 24.0 * 60.0 * 60.0;

// Each lane's points as the shared curve reads them (engine/AutomationCurve.h).
cydaw::engine::CurveKnot knotOf(const GainAutomationPoint& point) noexcept
{
    return { point.timeSeconds, point.valueDb, point.curve, point.curveAmount, point.handles };
}

cydaw::engine::CurveKnot knotOf(const PluginParameterAutomationPoint& point) noexcept
{
    return { point.timeSeconds, point.normalisedValue, point.curve, point.curveAmount, point.handles };
}

cydaw::engine::CurveKnot knotOf(const AudioTrackController::AutomationPoint& point) noexcept
{
    return { point.timeSeconds, point.valueDb, static_cast<int>(point.curve), point.curveAmount, point.handles };
}

// Gains along a block from what gives decibels: read every sixteenth frame,
// straight in between (nothing a curve in decibels does in a third of a
// millisecond is heard, and a step becomes the shortest of ramps).
template <typename Decibels>
void fillGains(float* const gains, const int count, Decibels&& decibelsAt) noexcept
{
    constexpr int stride = 16;
    const auto gainAt = [&](const int frame) { return cydaw::audio::Decibels::decibelsToGain(static_cast<float>(decibelsAt(frame)), -60.0f); };
    auto from = gainAt(0);
    for (int at = 0; at < count; at += stride) {
        const auto run = std::min(stride, count - at);
        const auto to = gainAt(at + run);
        const auto step = (to - from) / static_cast<float>(run);
        for (int frame = 0; frame < run; ++frame)
            gains[at + frame] = from + step * static_cast<float>(frame);
        from = to;
    }
}

template <typename Points>
double laneValueAt(const Points& points, const double time, std::size_t* hint = nullptr)
{
    return cydaw::engine::curveValueAt(
        points, [](const auto& point) { return knotOf(point); }, time, false, hint);
}

bool sameAutomation(
    const std::vector<AudioTrackController::AutomationPoint>& first,
    const std::vector<AudioTrackController::AutomationPoint>& second)
{
    if (first.size() != second.size())
        return false;
    constexpr double tolerance = 0.0000001;
    for (std::size_t index = 0; index < first.size(); ++index) {
        const auto& left = first[index];
        const auto& right = second[index];
        if (left.id != right.id
            || std::abs(left.timeSeconds - right.timeSeconds) > tolerance
            || std::abs(left.valueDb - right.valueDb) > 0.000001f
            || left.curve != right.curve
            || std::abs(left.curveAmount - right.curveAmount) > 0.000001f
            || !(left.handles == right.handles))
            return false;
    }
    return true;
}

float automationValueAt(
    const std::vector<AudioTrackController::AutomationPoint>& points,
    const double timeSeconds) noexcept
{
    if (points.empty())
        return 0.0f;
    return static_cast<float>(laneValueAt(points, timeSeconds));
}

void shiftAutomation(
    std::vector<AudioTrackController::AutomationPoint>& points,
    const double deltaSeconds)
{
    for (auto& point : points)
        point.timeSeconds += deltaSeconds;
}

void shiftLanes(std::map<cydaw::base::Text, std::vector<AudioTrackController::AutomationPoint>>& lanes, const double deltaSeconds)
{
    for (auto& [name, points] : lanes)
        shiftAutomation(points, deltaSeconds);
}

bool sameAudioTakes(
    const std::vector<AudioTrackController::AudioTake>& first,
    const std::vector<AudioTrackController::AudioTake>& second)
{
    if (first.size() != second.size())
        return false;
    constexpr double tolerance = 0.0000001;
    for (std::size_t index = 0; index < first.size(); ++index) {
        const auto& left = first[index];
        const auto& right = second[index];
        if (left.name != right.name || left.sourceFile != right.sourceFile
            || std::abs(left.sourceLengthSeconds
                        - right.sourceLengthSeconds) > tolerance
            || std::abs(left.shiftSeconds - right.shiftSeconds) > tolerance)
            return false;
    }
    return true;
}

bool sameStretchMarkers(
    const std::vector<AudioTrackController::StretchMarker>& first,
    const std::vector<AudioTrackController::StretchMarker>& second)
{
    if (first.size() != second.size())
        return false;
    constexpr double tolerance = 0.0000001;
    for (std::size_t index = 0; index < first.size(); ++index)
        if (first[index].id != second[index].id
            || std::abs(first[index].sourceSeconds
                        - second[index].sourceSeconds) > tolerance
            || std::abs(first[index].timelineSeconds
                        - second[index].timelineSeconds) > tolerance)
            return false;
    return true;
}

bool sameLanes(const std::map<cydaw::base::Text, std::vector<AudioTrackController::AutomationPoint>>& first,
               const std::map<cydaw::base::Text, std::vector<AudioTrackController::AutomationPoint>>& second)
{
    return first.size() == second.size()
           && std::equal(first.begin(), first.end(), second.begin(),
                         [](const auto& a, const auto& b) { return a.first == b.first && sameAutomation(a.second, b.second); });
}

bool sameAudioEvents(
    const std::vector<AudioTrackController::AudioEvent>& first,
    const std::vector<AudioTrackController::AudioEvent>& second)
{
    if (first.size() != second.size())
        return false;
    constexpr double tolerance = 0.0000001;
    for (std::size_t index = 0; index < first.size(); ++index) {
        const auto& left = first[index];
        const auto& right = second[index];
        if (left.id != right.id || left.name != right.name
            || left.colour != right.colour
            || left.sourceFile != right.sourceFile
            || std::abs(left.startSeconds - right.startSeconds) > tolerance
            || std::abs(left.sourceOffsetSeconds
                        - right.sourceOffsetSeconds) > tolerance
            || std::abs(left.durationSeconds - right.durationSeconds)
                   > tolerance
            || std::abs(left.sourceDurationSeconds
                        - right.sourceDurationSeconds) > tolerance
            || std::abs(left.fadeInSeconds - right.fadeInSeconds) > tolerance
            || std::abs(left.fadeOutSeconds - right.fadeOutSeconds) > tolerance
            || std::abs(left.sourceTempoBpm - right.sourceTempoBpm) > tolerance
            || std::abs(left.gainDb - right.gainDb) > 0.000001f
            || left.stretchMode != right.stretchMode
            || std::abs(left.pitchSemitones - right.pitchSemitones) > tolerance
            || !sameLanes(left.lanes, right.lanes)
            || !sameStretchMarkers(left.stretchMarkers,
                                   right.stretchMarkers))
            return false;
    }
    return true;
}

void normaliseAudioClipTimeline(AudioTrackController::AudioClip& clip)
{
    clip.durationSeconds = cydaw::base::limit(
        0.001, 86'400.0, clip.durationSeconds);
    // It plays from edge to edge; what is past them stays in it.
    clip.playStartSeconds = 0.0;
    clip.playEndSeconds = clip.durationSeconds;
    if (!(clip.loopEndSeconds - clip.loopStartSeconds >= 0.001)) {
        clip.loopStartSeconds = 0.0;
        clip.loopEndSeconds = clip.durationSeconds;
    }
    std::sort(clip.automation.begin(), clip.automation.end(),
              [](const auto& left, const auto& right) {
                  return left.timeSeconds < right.timeSeconds;
              });
}

// A sound that ends further than it did makes its clip as long as it needs; a
// clip that loops keeps its length.
void growForSound(AudioTrackController::AudioClip& clip, const double endBefore, const double end)
{
    if (!clip.looping && end > endBefore + 0.000001 && end > clip.durationSeconds) {
        if (std::abs(clip.loopEndSeconds - clip.durationSeconds) < 0.001)
            clip.loopEndSeconds = end;
        clip.durationSeconds = end;
    }
    normaliseAudioClipTimeline(clip);
}

void materialiseLegacyAudioEvent(AudioTrackController::AudioClip& clip)
{
    if (clip.usesEventTimeline)
        return;
    if (clip.sourceFile != cydaw::base::File {})
        clip.events.push_back({
            clip.id, clip.name, 0.0, clip.sourceOffsetSeconds,
            clip.durationSeconds, clip.sourceDurationSeconds,
            clip.colour, clip.sourceFile, clip.sourceLengthSeconds,
            clip.fadeInSeconds, clip.fadeOutSeconds,
            clip.sourceTempoBpm, clip.stretchMode,
            clip.stretchMarkers, 0.0f, clip.pitchSemitones });
    // Its fades go with its sound.
    clip.fadeInSeconds = 0.0;
    clip.fadeOutSeconds = 0.0;
    clip.usesEventTimeline = true;
}

void normaliseLauncherClipTimeline(
    AudioTrackController::LauncherClip& clip)
{
    if (clip.usesEventTimeline) {
        if (clip.events.empty()) {
            clip.sourceFile = cydaw::base::File {};
            clip.sourceOffsetSeconds = 0.0;
        } else {
            clip.sourceFile = clip.events.front().sourceFile;
            clip.sourceOffsetSeconds
                = clip.events.front().sourceOffsetSeconds;
        }
    }
    clip.durationSeconds = cydaw::base::limit(
        0.001, 86'400.0, clip.durationSeconds);
    clip.playStartSeconds = cydaw::base::limit(
        0.0, std::max(0.0, clip.durationSeconds - 0.001),
        clip.playStartSeconds);
    const auto playEnd = clip.playEndSeconds
                                 > clip.playStartSeconds + 0.000001
                             ? clip.playEndSeconds
                             : clip.durationSeconds;
    clip.playEndSeconds = cydaw::base::limit(
        clip.playStartSeconds + 0.001, clip.durationSeconds, playEnd);
    clip.loopStartSeconds = cydaw::base::limit(
        clip.playStartSeconds,
        std::max(clip.playStartSeconds,
                 clip.playEndSeconds - 0.001),
        clip.loopStartSeconds);
    const auto loopEnd = clip.loopEndSeconds
                                 > clip.loopStartSeconds + 0.000001
                             ? clip.loopEndSeconds
                             : clip.playEndSeconds;
    clip.loopEndSeconds = cydaw::base::limit(
        clip.loopStartSeconds + 0.001, clip.playEndSeconds, loopEnd);
    for (auto& point : clip.automation)
        point.timeSeconds = cydaw::base::limit(
            0.0, clip.durationSeconds, point.timeSeconds);
    std::sort(clip.automation.begin(), clip.automation.end(),
              [](const auto& left, const auto& right) {
                  return left.timeSeconds < right.timeSeconds;
              });
}

void materialiseLegacyLauncherEvent(
    AudioTrackController::LauncherClip& clip)
{
    if (clip.usesEventTimeline)
        return;
    if (clip.sourceFile != cydaw::base::File {})
        clip.events.push_back({
            0, clip.name, 0.0, clip.sourceOffsetSeconds,
            clip.durationSeconds, clip.durationSeconds, clip.colour,
            clip.sourceFile, 0.0 });
    clip.usesEventTimeline = true;
}

bool sameArrangement(
    const std::vector<AudioTrackController::AudioClip>& first,
    const std::vector<AudioTrackController::AudioClip>& second)
{
    if (first.size() != second.size())
        return false;
    constexpr double tolerance = 0.0000001;
    for (std::size_t index = 0; index < first.size(); ++index) {
        const auto& left = first[index];
        const auto& right = second[index];
        if (left.id != right.id || left.name != right.name
            || left.colour != right.colour
            || left.sourceFile != right.sourceFile
            || std::abs(left.startSeconds - right.startSeconds) > tolerance
            || std::abs(left.sourceOffsetSeconds
                        - right.sourceOffsetSeconds) > tolerance
            || std::abs(left.durationSeconds - right.durationSeconds)
                   > tolerance
            || std::abs(left.sourceDurationSeconds
                        - right.sourceDurationSeconds) > tolerance
            || std::abs(left.sourceTempoBpm - right.sourceTempoBpm) > tolerance
            || left.stretchMode != right.stretchMode
            || !sameStretchMarkers(left.stretchMarkers,
                                   right.stretchMarkers)
            || !sameAudioEvents(left.events, right.events)
            || !sameAutomation(left.automation, right.automation)
            || left.lanes.size() != right.lanes.size()
            || !std::equal(left.lanes.begin(), left.lanes.end(), right.lanes.begin(),
                           [](const auto& a, const auto& b) { return a.first == b.first && sameAutomation(a.second, b.second); })
            || std::abs(left.playStartSeconds
                        - right.playStartSeconds) > tolerance
            || std::abs(left.playEndSeconds
                        - right.playEndSeconds) > tolerance
            || std::abs(left.loopStartSeconds
                        - right.loopStartSeconds) > tolerance
            || std::abs(left.loopEndSeconds
                        - right.loopEndSeconds) > tolerance
            || left.looping != right.looping
            || left.usesEventTimeline != right.usesEventTimeline
            || std::abs(left.fadeInSeconds - right.fadeInSeconds) > tolerance
            || std::abs(left.fadeOutSeconds - right.fadeOutSeconds)
                   > tolerance
            || left.activeTakeIndex != right.activeTakeIndex
            || !sameAudioTakes(left.takes, right.takes)
            || std::abs(left.pitchSemitones - right.pitchSemitones) > tolerance
            || left.comp != right.comp
            || left.version != right.version
            || left.versions.size() != right.versions.size())
            return false;
    }
    return true;
}

double sourceTimeForClipTimeline(
    const AudioTrackController::AudioClip& clip,
    const double timelineSeconds)
{
    struct Point { double timeline; double source; };
    std::vector<Point> points;
    points.reserve(clip.stretchMarkers.size() + 2);
    points.push_back({ 0.0, clip.sourceOffsetSeconds });
    for (const auto& marker : clip.stretchMarkers)
        if (marker.timelineSeconds > 0.0
            && marker.timelineSeconds < clip.durationSeconds)
            points.push_back(
                { marker.timelineSeconds, marker.sourceSeconds });
    points.push_back(
        { clip.durationSeconds,
          clip.sourceOffsetSeconds + clip.sourceDurationSeconds });
    std::sort(points.begin(), points.end(),
              [](const auto& left, const auto& right) {
                  return left.timeline < right.timeline;
              });
    const auto safeTime = cydaw::base::limit(0.0, clip.durationSeconds,
                                       timelineSeconds);
    for (std::size_t index = 1; index < points.size(); ++index) {
        if (safeTime > points[index].timeline)
            continue;
        const auto amount = (safeTime - points[index - 1].timeline)
                            / std::max(0.000001,
                                       points[index].timeline
                                           - points[index - 1].timeline);
        return points[index - 1].source
               + amount * (points[index].source
                           - points[index - 1].source);
    }
    return clip.sourceOffsetSeconds + clip.sourceDurationSeconds;
}

std::vector<AudioTrackController::StretchMarker> stretchMarkersForSlice(
    const AudioTrackController::AudioClip& clip,
    const double sliceStart, const double sliceDuration)
{
    std::vector<AudioTrackController::StretchMarker> markers;
    const auto sliceEnd = sliceStart + sliceDuration;
    for (const auto& marker : clip.stretchMarkers)
        if (marker.timelineSeconds > sliceStart + 0.0005
            && marker.timelineSeconds < sliceEnd - 0.0005)
            markers.push_back(
                { marker.id, marker.sourceSeconds,
                  marker.timelineSeconds - sliceStart });
    return markers;
}

bool sameMidiNotes(
    const std::vector<AudioTrackController::MidiNote>& first,
    const std::vector<AudioTrackController::MidiNote>& second)
{
    if (first.size() != second.size())
        return false;
    constexpr double tolerance = 0.0000001;
    for (std::size_t index = 0; index < first.size(); ++index) {
        const auto& left = first[index];
        const auto& right = second[index];
        if (left.id != right.id || left.noteNumber != right.noteNumber
            || std::abs(left.startBeats - right.startBeats) > tolerance
            || std::abs(left.durationBeats - right.durationBeats) > tolerance
            || std::abs(left.velocity - right.velocity) > 0.000001f
            || std::abs(left.chance - right.chance) > 0.000001f || left.pitch != right.pitch || left.gain != right.gain
            || left.timbre != right.timbre || left.pressure != right.pressure || left.pan != right.pan)
            return false;
    }
    return true;
}
} // namespace

LatencyCompensatingAudioSource::LatencyCompensatingAudioSource(cydaw::audio::AudioSource& input) noexcept
    : input_(input)
{
}

void LatencyCompensatingAudioSource::setDelaySamples(const int delaySamples) noexcept
{
    const auto clamped = cydaw::base::limit(0, maximumDelaySamples, delaySamples);
    if (delaySamples_.exchange(clamped, std::memory_order_acq_rel) != clamped)
        requestReset();
}

void LatencyCompensatingAudioSource::requestReset() noexcept
{
    resetRequested_.store(true, std::memory_order_release);
}

int LatencyCompensatingAudioSource::delaySamples() const noexcept
{
    return delaySamples_.load(std::memory_order_acquire);
}

void LatencyCompensatingAudioSource::prepareToPlay(const int samplesPerBlockExpected,
                                                    const double sampleRate)
{
    delayBuffer_.setSize(channelCount_, maximumDelaySamples + 1,
                         false, true, false);
    delayBuffer_.clear();
    writePosition_ = 0;
    primedSamples_ = 0;
    resetRequested_.store(false, std::memory_order_release);
    input_.prepareToPlay(samplesPerBlockExpected, sampleRate);
}

void LatencyCompensatingAudioSource::releaseResources()
{
    input_.releaseResources();
    delayBuffer_.clear();
    writePosition_ = 0;
    primedSamples_ = 0;
    resetRequested_.store(true, std::memory_order_release);
}

void LatencyCompensatingAudioSource::getNextAudioBlock(
    const cydaw::audio::AudioSourceChannelInfo& bufferToFill)
{
    input_.getNextAudioBlock(bufferToFill);
    if (bufferToFill.buffer == nullptr || bufferToFill.numSamples <= 0
        || delayBuffer_.getNumSamples() == 0)
        return;

    if (resetRequested_.exchange(false, std::memory_order_acq_rel)) {
        writePosition_ = 0;
        primedSamples_ = 0;
    }

    const auto delay = delaySamples_.load(std::memory_order_acquire);
    const auto channels = std::min(bufferToFill.buffer->getNumChannels(),
                                   delayBuffer_.getNumChannels());
    const auto ringSize = delayBuffer_.getNumSamples();
    for (int done = 0; done < bufferToFill.numSamples;) {
        // (What is read must not be written over first.)
        const auto count = std::min(bufferToFill.numSamples - done, std::max(1, ringSize - delay));
        const auto toEnd = std::min(count, ringSize - writePosition_);
        // Silent until as much went in as it holds back.
        const auto silent = cydaw::base::limit(0, count, delay - primedSamples_);
        auto readPosition = writePosition_ - delay + silent;
        if (readPosition < 0)
            readPosition += ringSize;
        else if (readPosition >= ringSize)
            readPosition -= ringSize;
        const auto readToEnd = std::min(count - silent, ringSize - readPosition);
        for (int channel = 0; channel < channels; ++channel) {
            auto* sound = bufferToFill.buffer->getWritePointer(channel, bufferToFill.startSample) + done;
            auto* ring = delayBuffer_.getWritePointer(channel);
            std::copy_n(sound, toEnd, ring + writePosition_);
            std::copy_n(sound + toEnd, count - toEnd, ring);
            if (delay == 0)
                continue;
            std::fill_n(sound, silent, 0.0f);
            std::copy_n(ring + readPosition, readToEnd, sound + silent);
            std::copy_n(ring, count - silent - readToEnd, sound + silent + readToEnd);
        }
        writePosition_ = (writePosition_ + count) % ringSize;
        primedSamples_ = std::min(maximumDelaySamples, primedSamples_ + count);
        done += count;
    }
}

void AudioDelayLine::prepare(const int maximumDelaySamples, const int channels)
{
    const auto size = std::max(1, maximumDelaySamples) + 1;
    const auto width = cydaw::base::limit(1, LatencyCompensatingAudioSource::maximumChannelCount, channels);
    if (ring_.getNumSamples() >= size && ring_.getNumChannels() >= width)
        return;
    ring_.setSize(std::max(width, ring_.getNumChannels()), std::max(size, ring_.getNumSamples()), false, true, false);
    write_ = 0;
    reset_.store(true, std::memory_order_release);
}

void AudioDelayLine::setDelaySamples(const int delaySamples) noexcept
{
    const auto clamped = cydaw::base::limit(0, LatencyCompensatingAudioSource::maximumDelaySamples, delaySamples);
    if (delay_.exchange(clamped, std::memory_order_acq_rel) != clamped)
        requestReset();
}

void AudioDelayLine::process(cydaw::audio::SampleBuffer<float>& buffer, const int startSample, const int numSamples) noexcept
{
    const auto size = ring_.getNumSamples();
    const auto delay = std::min(delay_.load(std::memory_order_acquire), size - 1);
    if (delay <= 0 || numSamples <= 0)
        return;
    if (reset_.exchange(false, std::memory_order_acq_rel)) {
        ring_.clear();
        write_ = 0;
    }
    const auto channels = std::min(buffer.getNumChannels(), ring_.getNumChannels());
    for (auto channel = 0; channel < channels; ++channel) {
        auto* samples = buffer.getWritePointer(channel, startSample);
        auto* ring = ring_.getWritePointer(channel);
        auto write = write_;
        for (auto index = 0; index < numSamples; ++index) {
            auto read = write - delay;
            if (read < 0)
                read += size;
            const auto incoming = samples[index];
            samples[index] = ring[read];
            ring[write] = incoming;
            if (++write >= size)
                write = 0;
        }
    }
    write_ = (write_ + numSamples) % size;
}

GainPanAudioSource::GainPanAudioSource(cydaw::audio::AudioSource& input) noexcept
    : input_(input)
{
    pluginAutomation_.store(
        std::make_shared<const std::vector<PluginParameterAutomationLane>>());
}

GainPanAudioSource::GainPanAudioSource(cydaw::audio::AudioSource& input,
                                       const cydaw::audio::BlockTimeline& timeline) noexcept
    : GainPanAudioSource(input)
{
    timeline_ = &timeline;
}

GainPanAudioSource::GainPanAudioSource(cydaw::audio::AudioTransportSource& input) noexcept
    : GainPanAudioSource(input, input.blockTimeline())
{
}

GainPanAudioSource::~GainPanAudioSource() = default;

void GainPanAudioSource::setGain(const float linearGain) noexcept
{
    gain_.store(std::max(0.0f, linearGain), std::memory_order_relaxed);
}

void GainPanAudioSource::setPan(const float pan) noexcept
{
    pan_.store(cydaw::base::limit(-1.0f, 1.0f, pan), std::memory_order_relaxed);
}

void GainPanAudioSource::setChannelCount(const int channels) noexcept
{
    graphChannelCount_ = cydaw::base::limit(1, LatencyCompensatingAudioSource::maximumChannelCount, channels);
}

void GainPanAudioSource::setAutomation(
    std::shared_ptr<const std::vector<GainAutomationPoint>> automation, const std::size_t slot)
{
    automation_[std::min(slot, automationSlots - 1)].store(std::move(automation));
}

void GainPanAudioSource::setPanAutomation(
    std::shared_ptr<const std::vector<GainAutomationPoint>> lane)
{
    const auto on = lane != nullptr && !lane->empty();
    panAutomation_.store(std::move(lane));
    panAutomated_.store(on, std::memory_order_relaxed);
}

void GainPanAudioSource::setPluginAutomation(
    std::shared_ptr<const std::vector<PluginParameterAutomationLane>> automation)
{
    pluginAutomation_.store(std::move(automation));
}

void GainPanAudioSource::setDrive(const float driveDb) noexcept
{
    const auto value = cydaw::base::limit(0.0f, 36.0f, driveDb);
    driveDb_.store(value, std::memory_order_relaxed);
    // The track's drive fader reaches every drive card of the chain. Through
    // the runtime's control-thread path: this runs on the message thread or
    // a project's loading thread, and the realtime one is the audio thread's
    // alone (a second reader there could free the graph it plays).
    updateGraphNodes(cydaw::engine::NativeDspNodeKind::drive,
                     [value](cydaw::engine::NativeDspNodeParameters& parameters) { parameters.driveDb = value; });
}

void GainPanAudioSource::setFilterCutoff(const float cutoffHz) noexcept
{
    const auto value = cydaw::base::limit(20.0f, 20'000.0f, cutoffHz);
    filterCutoffHz_.store(value, std::memory_order_relaxed);
    updateGraphNodes(cydaw::engine::NativeDspNodeKind::lowpass,
                     [value](cydaw::engine::NativeDspNodeParameters& parameters) { parameters.cutoffHz = value; });
}

void GainPanAudioSource::updateGraphNodes(const cydaw::engine::NativeDspNodeKind kind,
                                          const std::function<void(cydaw::engine::NativeDspNodeParameters&)>& change) noexcept
{
    try {
        auto graph = nativeGraph_.graph();
        auto changed = false;
        for (auto& node : graph.nodes)
            if (node.kind == kind) {
                change(node.parameters);
                changed = true;
            }
        if (changed)
            (void) nativeGraph_.updateParameters(graph);
    } catch (...) {
    }
}

cydaw::base::Result GainPanAudioSource::setNativeDspGraph(
    const cydaw::engine::NativeDspGraph& graph)
{
    const auto result = nativeGraph_.setGraph(graph);
    if (result.wasOk()) {
        nativeGraphDescription_ = graph;
        nativeGraphSet_.store(true, std::memory_order_release);
    }
    return result;
}

cydaw::base::Result GainPanAudioSource::updateNativeDspParameters(
    const cydaw::engine::NativeDspGraph& graph)
{
    // One parameter vocabulary for every chain: the runtime applies the
    // engine's own update, which knows every node the compiler can make. The
    // switch that lived here knew fewer.
    const auto result = nativeGraph_.updateParameters(graph);
    if (result.wasOk())
        nativeGraphDescription_ = graph;
    return result;
}

std::size_t GainPanAudioSource::nativeDspNodeCount() const noexcept
{
    return nativeGraphSet_.load(std::memory_order_acquire)
               ? nativeGraph_.audioNodeCount()
               : 0;
}

std::vector<std::pair<std::uint64_t, float>>
GainPanAudioSource::controlValues() const
{
    return nativeGraphSet_.load(std::memory_order_acquire)
               ? nativeGraph_.controlValues()
               : std::vector<std::pair<std::uint64_t, float>> {};
}

bool GainPanAudioSource::tryPopLevels(cydaw::engine::LevelFrame& frame) noexcept
{
    return levelFrames_.tryPop(frame);
}

bool GainPanAudioSource::processNativeDspGraph(const cydaw::audio::AudioSourceChannelInfo& bufferToFill,
                                               const cydaw::audio::BlockTimeline& timeline) noexcept
{
    if (!nativeGraphSet_.load(std::memory_order_acquire)
        || bufferToFill.buffer == nullptr)
        return false;
    // In pieces it can take (an offline render can hand over more than the
    // device's block), cut where the song's loop comes back.
    auto processed = false;
    cydaw::audio::overPieces(timeline, bufferToFill.numSamples, maximumBlockSize_, [&](const int offset, const int count, const double seconds) {
        nativeGraph_.setExtraInputs(routedInputs_.data() + 1, maximumBuses - 1, offset);
        processed = nativeGraph_.process(*bufferToFill.buffer, bufferToFill.startSample + offset, count, seconds) || processed;
    });
    return processed;
}

cydaw::base::Result GainPanAudioSource::addPlugin(const cydaw::base::File& pluginFile,
                                           const double sampleRate,
                                           const int maximumBlockSize,
                                           const int channelCount,
                                           std::size_t* const pluginIndex)
{
    if (pluginCount_.load(std::memory_order_acquire) >= maximumPluginCount)
        return cydaw::base::Result::fail(tr("error.pluginChainFull",
                                     "count", cydaw::base::Text(maximumPluginCount)));

    auto host = std::make_unique<IsolatedPluginHost>();
    const auto result = host->startPlugin(pluginFile, sampleRate, maximumBlockSize, channelCount);
    if (result.failed())
        return result;
    return addPluginHost(std::move(host), pluginIndex);
}

cydaw::base::Result GainPanAudioSource::addPluginHost(std::unique_ptr<IsolatedPluginHost> host, std::size_t* const pluginIndex)
{
    const auto currentCount = pluginCount_.load(std::memory_order_acquire);
    if (currentCount >= maximumPluginCount)
        return cydaw::base::Result::fail(tr("error.pluginChainFull",
                                     "count", cydaw::base::Text(maximumPluginCount)));
    pluginsAvailable_.store(false);
    while (pluginCallbacksInFlight_.load() != 0)
        std::this_thread::yield();
    pluginHosts_[currentCount] = std::move(host);
    pluginCount_.store(currentCount + 1, std::memory_order_release);
    pluginsAvailable_.store(true, std::memory_order_release);
    if (pluginIndex != nullptr)
        *pluginIndex = currentCount;
    return cydaw::base::Result::ok();
}

cydaw::base::Result GainPanAudioSource::reloadPlugin(const std::size_t index, const double rate, const int block, const int channels,
                                                     const cydaw::base::File& from, const bool keepState)
{
    auto* old = pluginHost(index);
    if (old == nullptr)
        return cydaw::base::Result::fail("Unknown plugin");
    auto replacement = std::make_unique<IsolatedPluginHost>();
    if (const auto started = replacement->startPlugin(from != cydaw::base::File {} ? from : old->pluginFile(), rate, block, channels);
        started.failed())
        return started;
    cydaw::base::MemoryBlock state;
    if (keepState && old->getState(state).wasOk() && !state.isEmpty())
        if (const auto restored = replacement->setState(state); restored.failed())
            return cydaw::base::Result::fail("The plugin refused its saved state: " + restored.getErrorMessage());
    pluginsAvailable_.store(false);
    while (pluginCallbacksInFlight_.load() != 0)
        std::this_thread::yield();
    auto removed = std::move(pluginHosts_[index]);
    pluginHosts_[index] = std::move(replacement);
    pluginsAvailable_.store(true, std::memory_order_release);
    removed->stop();
    return cydaw::base::Result::ok();
}

void GainPanAudioSource::removePlugin(const std::size_t pluginIndex, const std::function<void()>& whileHeld)
{
    const auto currentCount = pluginCount_.load(std::memory_order_acquire);
    if (pluginIndex >= currentCount)
        return;

    pluginsAvailable_.store(false);
    while (pluginCallbacksInFlight_.load() != 0)
        std::this_thread::yield();
    auto removed = std::move(pluginHosts_[pluginIndex]);
    for (auto index = pluginIndex; index + 1 < currentCount; ++index)
        pluginHosts_[index] = std::move(pluginHosts_[index + 1]);
    pluginHosts_[currentCount - 1].reset();
    pluginCount_.store(currentCount - 1, std::memory_order_release);
    if (whileHeld)
        whileHeld();
    pluginsAvailable_.store(true, std::memory_order_release);
    if (removed != nullptr)
        removed->stop();
}

void GainPanAudioSource::clearPlugins()
{
    pluginsAvailable_.store(false);
    while (pluginCallbacksInFlight_.load() != 0)
        std::this_thread::yield();
    std::array<std::unique_ptr<IsolatedPluginHost>, maximumPluginCount> removed;
    for (std::size_t index = 0; index < pluginHosts_.size(); ++index)
        removed[index] = std::move(pluginHosts_[index]);
    pluginCount_.store(0, std::memory_order_release);
    pluginsAvailable_.store(true, std::memory_order_release);
    for (auto& host : removed)
        if (host != nullptr)
            host->stop();
}

bool GainPanAudioSource::movePlugin(const std::size_t pluginIndex, const int direction,
                                    const std::function<void()>& whileHeld)
{
    const auto currentCount = pluginCount_.load(std::memory_order_acquire);
    if (pluginIndex >= currentCount || direction == 0)
        return false;
    const auto destination = static_cast<std::ptrdiff_t>(pluginIndex) + (direction < 0 ? -1 : 1);
    if (destination < 0 || destination >= static_cast<std::ptrdiff_t>(currentCount))
        return false;

    pluginsAvailable_.store(false);
    while (pluginCallbacksInFlight_.load() != 0)
        std::this_thread::yield();
    std::swap(pluginHosts_[pluginIndex], pluginHosts_[static_cast<std::size_t>(destination)]);
    if (whileHeld)
        whileHeld();
    pluginsAvailable_.store(true, std::memory_order_release);
    return true;
}

void GainPanAudioSource::pollPluginHealth()
{
    const auto count = pluginCount_.load(std::memory_order_acquire);
    for (std::size_t index = 0; index < count; ++index)
        if (pluginHosts_[index] != nullptr)
            pluginHosts_[index]->pollWorkerHealth();
}

bool GainPanAudioSource::takePluginEdits()
{
    std::uint64_t edits = 0;
    const auto count = pluginCount_.load(std::memory_order_acquire);
    for (std::size_t index = 0; index < count; ++index)
        if (pluginHosts_[index] != nullptr)
            edits += pluginHosts_[index]->stateEdits();
    // (Less: one of them went away.)
    return edits > std::exchange(pluginEditsSeen_, edits);
}

bool GainPanAudioSource::followDevice(const double sampleRate, const int blockSize, const int channels)
{
    auto restarted = false;
    const auto count = pluginCount_.load(std::memory_order_acquire);
    for (std::size_t index = 0; index < count; ++index) {
        const auto* host = pluginHosts_[index].get();
        if (host == nullptr || !host->isRunning() || host->pluginFile() == cydaw::base::File {}
            || (host->preparedSampleRate() == sampleRate && host->preparedBlockSize() == blockSize))
            continue;
        // Tried once for this format: a worker that cannot start at it is
        // not started again at every poll.
        auto& tried = followTried_[index];
        if (tried.first == sampleRate && tried.second == blockSize)
            continue;
        tried = { sampleRate, blockSize };
        restarted = reloadPlugin(index, sampleRate, blockSize, channels).wasOk() || restarted;
    }
    return restarted;
}

cydaw::base::Result GainPanAudioSource::getPluginState(const std::size_t pluginIndex,
                                                cydaw::base::MemoryBlock& destination)
{
    if (auto* host = pluginHost(pluginIndex))
        return host->getState(destination);
    return cydaw::base::Result::fail("Unknown plugin slot");
}

cydaw::base::Result GainPanAudioSource::getCachedPluginState(
    const std::size_t pluginIndex, cydaw::base::MemoryBlock& destination) const
{
    if (const auto* host = pluginHost(pluginIndex))
        return host->getCachedState(destination);
    return cydaw::base::Result::fail("Unknown plugin slot");
}

cydaw::base::Result GainPanAudioSource::setPluginState(const std::size_t pluginIndex,
                                                const cydaw::base::MemoryBlock& state)
{
    if (auto* host = pluginHost(pluginIndex))
        return host->setState(state);
    return cydaw::base::Result::fail("Unknown plugin slot");
}

cydaw::base::Result GainPanAudioSource::showPluginEditor(const std::size_t pluginIndex)
{
    if (auto* host = pluginHost(pluginIndex))
        return host->showEditor();
    return cydaw::base::Result::fail("Unknown plugin slot");
}

cydaw::base::Result GainPanAudioSource::refreshPluginParameters(
    const std::size_t pluginIndex,
    std::vector<IsolatedPluginHost::ParameterSnapshot>& destination)
{
    if (auto* host = pluginHost(pluginIndex))
        return host->refreshParameters(destination);
    return cydaw::base::Result::fail("Unknown plugin slot");
}

cydaw::base::Result GainPanAudioSource::setPluginParameter(const std::size_t pluginIndex,
                                                    const std::uint32_t parameterIndex,
                                                    const float normalisedValue)
{
    if (auto* host = pluginHost(pluginIndex))
        return host->setParameter(parameterIndex, normalisedValue);
    return cydaw::base::Result::fail("Unknown plugin slot");
}

std::size_t GainPanAudioSource::pluginCount() const noexcept
{
    return pluginCount_.load(std::memory_order_acquire);
}

IsolatedPluginHost* GainPanAudioSource::pluginHost(const std::size_t pluginIndex) noexcept
{
    return pluginIndex < pluginCount_.load(std::memory_order_acquire)
               ? pluginHosts_[pluginIndex].get() : nullptr;
}

const IsolatedPluginHost* GainPanAudioSource::pluginHost(const std::size_t pluginIndex) const noexcept
{
    return pluginIndex < pluginCount_.load(std::memory_order_acquire)
               ? pluginHosts_[pluginIndex].get() : nullptr;
}

int GainPanAudioSource::totalPluginLatencySamples() const noexcept
{
    auto latency = 0;
    const auto count = pluginCount_.load(std::memory_order_acquire);
    for (std::size_t index = 0; index < count; ++index)
        if (pluginHosts_[index] != nullptr)
            latency += pluginHosts_[index]->latencySamples();
    return latency;
}

int GainPanAudioSource::totalLatencySamples() const noexcept
{
    const auto graph = nativeGraphSet_.load(std::memory_order_acquire) ? nativeGraph_.latencySamples() : 0;
    return totalPluginLatencySamples() + graph;
}

void GainPanAudioSource::prepareToPlay(const int samplesPerBlockExpected, const double sampleRate)
{
    sampleRate_ = sampleRate;
    maximumBlockSize_ = std::max(1, samplesPerBlockExpected);
    nativeGraph_.prepare(sampleRate, maximumBlockSize_, graphChannelCount_);
    laneGains_.resize(static_cast<std::size_t>(maximumBlockSize_));
    preFader_.setSize(graphChannelCount_, maximumBlockSize_, false, false, true);
    inputDelay_.prepare(LatencyCompensatingAudioSource::maximumDelaySamples, graphChannelCount_);
    filterState_.fill(0.0f);
    input_.prepareToPlay(samplesPerBlockExpected, sampleRate);
}

void GainPanAudioSource::releaseResources()
{
    filterState_.fill(0.0f);
    input_.releaseResources();
}

namespace {
// A block's levels added to those gathered; sent on once there is enough for
// the screen.
void gatherLevels(const cydaw::audio::AudioSourceChannelInfo& block, const double sampleRate, cydaw::engine::LevelGatherer& gathered,
                  cydaw::realtime::SpscRing<cydaw::engine::LevelFrame, 8>& frames) noexcept
{
    if (block.buffer == nullptr || block.numSamples <= 0)
        return;
    const auto channels = std::min(static_cast<int>(cydaw::engine::LevelGatherer::maximumChannels), block.buffer->getNumChannels());
    for (int channel = 0; channel < channels; ++channel)
        gathered.add(block.buffer->getReadPointer(channel, block.startSample), block.numSamples, static_cast<std::size_t>(channel));
    if (!gathered.enough(block.numSamples, sampleRate))
        return;
    cydaw::engine::LevelFrame frame;
    frame.channelCount = static_cast<std::uint32_t>(channels);
    gathered.take(frame.peak, frame.rms, static_cast<std::size_t>(channels));
    if (channels == 1) {
        frame.peak[1] = frame.peak[0];
        frame.rms[1] = frame.rms[0];
    }
    (void) frames.tryPush(frame);
}
} // namespace

void GainPanAudioSource::publishLevels(const cydaw::audio::AudioSourceChannelInfo& bufferToFill) noexcept
{
    gatherLevels(bufferToFill, sampleRate_, gathered_, levelFrames_);
}

void GainPanAudioSource::getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& bufferToFill)
{
    if (auto* source = externalInput_.load(std::memory_order_acquire))
        source->getNextAudioBlock(bufferToFill);
    else
        input_.getNextAudioBlock(bufferToFill);
    // Its own sound waits for what is routed into it.
    if (bufferToFill.buffer != nullptr)
        inputDelay_.process(*bufferToFill.buffer, bufferToFill.startSample, bufferToFill.numSamples);
    // Other tracks routed into this one: into its main input, joined to its
    // sound before its devices; into its other inputs, the graph's own.
    if (const auto* main = routedInputs_[0]; main != nullptr && bufferToFill.buffer != nullptr) {
        const auto count = std::min(bufferToFill.numSamples, routedSamples_);
        const auto sourceChannels = main->getNumChannels();
        for (auto channel = 0; channel < bufferToFill.buffer->getNumChannels() && sourceChannels > 0; ++channel)
            bufferToFill.buffer->addFrom(channel, bufferToFill.startSample, *main, std::min(channel, sourceChannels - 1), 0, count);
    }
    // What enters it, before its devices: its meter's falling peak.
    if (bufferToFill.buffer != nullptr && bufferToFill.numSamples > 0) {
        const auto fall = std::pow(0.5f, static_cast<float>(bufferToFill.numSamples) / 9'600.0f);
        const auto now = bufferToFill.buffer->getMagnitude(bufferToFill.startSample, bufferToFill.numSamples);
        soundInLevel_.store(std::max(soundInLevel_.load(std::memory_order_relaxed) * fall, now), std::memory_order_relaxed);
    }
    if (bufferToFill.buffer == nullptr || bufferToFill.numSamples <= 0)
        return;
    const auto channels = bufferToFill.buffer->getNumChannels();
    // A sound that is not one (a damaged file) stops here.
    for (int channel = 0; channel < channels; ++channel)
        (void) cydaw::audio::sanitise(bufferToFill.buffer->getWritePointer(channel, bufferToFill.startSample),
                                      static_cast<std::size_t>(bufferToFill.numSamples));
    // Where the block lies on the timeline: each stage reads its lanes as
    // late as the sound reaches it.
    const auto* const timeline = external_ != nullptr ? external_ : timeline_;
    if (timeline != nullptr)
        trail_.follow(*timeline, bufferToFill.numSamples);
    auto late = sourceLatency_.load(std::memory_order_relaxed);
    if (processNativeDspGraph(bufferToFill, timeline != nullptr
                                                ? trail_.behind(late)
                                                : cydaw::audio::BlockTimeline { std::numeric_limits<double>::quiet_NaN() })) {
        late += nativeGraph_.latencySamplesRealtime();
    } else {
        const auto driveDb = driveDb_.load(std::memory_order_relaxed);
        const auto cutoff = filterCutoffHz_.load(std::memory_order_relaxed);
        const auto driveGain = cydaw::audio::Decibels::decibelsToGain(driveDb);
        const auto driveNormalisation = driveDb > 0.001f ? 1.0f / std::tanh(driveGain) : 1.0f;
        const auto shouldFilter = cutoff < static_cast<float>(sampleRate_ * 0.45);
        const auto filterAmount = shouldFilter
                                      ? static_cast<float>(1.0 - std::exp(-cydaw::base::MathConstants<double>::twoPi
                                                                          * cutoff / sampleRate_))
                                      : 1.0f;

        for (int channel = 0; channel < std::min(channels, static_cast<int>(filterState_.size())); ++channel) {
            auto* samples = bufferToFill.buffer->getWritePointer(channel, bufferToFill.startSample);
            auto state = filterState_[static_cast<std::size_t>(channel)];
            for (int sample = 0; sample < bufferToFill.numSamples; ++sample) {
                auto value = samples[sample];
                if (driveDb > 0.001f)
                    value = std::tanh(value * driveGain) * driveNormalisation;
                if (shouldFilter) {
                    state += filterAmount * (value - state);
                    value = state;
                } else {
                    state = value;
                }
                samples[sample] = value;
            }
            filterState_[static_cast<std::size_t>(channel)] = state;
        }
    }

    processPlugins(bufferToFill, timeline != nullptr, late);

    auto* const bounce = bounceTap_.load(std::memory_order_acquire);
    if (bounce != nullptr && bouncePreFader_)
        bounce->captureBlock(bufferToFill);
    preFaderValid_ = false;
    if (keepPreFader_.load(std::memory_order_relaxed) && channels > 0) {
        if (preFader_.getNumSamples() < bufferToFill.numSamples)
            preFader_.setSize(preFader_.getNumChannels(), bufferToFill.numSamples, false, false, true);
        const auto audible = sendsAudible_.load(std::memory_order_relaxed);
        for (auto channel = 0; channel < preFader_.getNumChannels(); ++channel) {
            if (audible)
                preFader_.copyFrom(channel, 0, *bufferToFill.buffer, std::min(channel, channels - 1), bufferToFill.startSample,
                                   bufferToFill.numSamples);
            else
                preFader_.clear(channel, 0, bufferToFill.numSamples);
        }
        preFaderValid_ = true;
    }

    if (timeline != nullptr) {
        const auto heard = trail_.behind(late);
        applyLevels(bufferToFill, &heard);
    } else {
        applyLevels(bufferToFill, nullptr);
    }
    publishLevels(bufferToFill);
    if (bounce != nullptr && !bouncePreFader_)
        bounce->captureBlock(bufferToFill);
}

void GainPanAudioSource::processPlugins(const cydaw::audio::AudioSourceChannelInfo& bufferToFill, const bool timed, int& late) noexcept
{
    if (!pluginsAvailable_.load(std::memory_order_acquire))
        return;
    pluginCallbacksInFlight_.fetch_add(1);
    if (pluginsAvailable_.load()) {
        const auto count = pluginCount_.load(std::memory_order_acquire);
        const auto automation = pluginAutomation_.read();
        for (std::size_t index = 0; index < count; ++index) {
            auto* const host = pluginHosts_[index].get();
            if (host == nullptr)
                continue;
            const auto here = timed ? trail_.behind(late).at(0) : 0.0;
            std::array<IsolatedPluginHost::RealtimeParameterValue,
                       cydaw::plugins::maximumSharedAutomationParameters> values {};
            std::size_t valueCount {};
            if (automation != nullptr)
                for (const auto& lane : *automation) {
                    if (lane.pluginIndex != index || lane.points.empty() || valueCount >= values.size())
                        continue;
                    values[valueCount++] = { lane.parameterIndex,
                                             cydaw::base::limit(0.0f, 1.0f, static_cast<float>(laneValueAt(lane.points, here))) };
                }
            if (valueCount > 0)
                host->publishRealtimeParameters(values.data(), valueCount);
            // The song's time, a launched clip's own is not the host's.
            const auto song = external_ == nullptr && gate_ != nullptr ? gate_->songBehind(late).at(0) : here;
            (void) host->processBlock(*bufferToFill.buffer, bufferToFill.startSample, bufferToFill.numSamples, song,
                                      NativeDspRuntime::sessionTempo(), NativeDspRuntime::sessionPlaying());
            late += host->latencySamples();
            // How loud it came out, for its meter.
            for (int channel = 0; channel < std::min(2, bufferToFill.buffer->getNumChannels()); ++channel) {
                const auto loudest = bufferToFill.buffer->getMagnitude(channel, bufferToFill.startSample, bufferToFill.numSamples);
                auto& kept = pluginPeaks_[index * 2 + static_cast<std::size_t>(channel)];
                if (loudest > kept.load(std::memory_order_relaxed))
                    kept.store(loudest, std::memory_order_relaxed);
            }
            if (bufferToFill.buffer->getNumChannels() == 1)
                pluginPeaks_[index * 2 + 1].store(pluginPeaks_[index * 2].load(std::memory_order_relaxed),
                                                  std::memory_order_relaxed);
        }
    }
    pluginCallbacksInFlight_.fetch_sub(1, std::memory_order_acq_rel);
}

void GainPanAudioSource::applyLevels(const cydaw::audio::AudioSourceChannelInfo& bufferToFill,
                                     const cydaw::audio::BlockTimeline* const timeline) noexcept
{
    auto& buffer = *bufferToFill.buffer;
    const auto frames = bufferToFill.numSamples;
    const auto channels = std::min(buffer.getNumChannels(), static_cast<int>(levels_.size()));
    const auto gain = gain_.load(std::memory_order_relaxed);
    auto pan = pan_.load(std::memory_order_relaxed);
    const auto panLane = panAutomation_.read();
    const auto panMoves = timeline != nullptr && panLane != nullptr && !panLane->empty();
    // A knob turned, a mute: over five milliseconds, never a step. A pan
    // lane: every 64 frames, straight in between.
    auto run = panMoves ? 64 : std::max(1, static_cast<int>(sampleRate_ * 0.005));
    for (int done = 0; done < frames;) {
        const auto count = std::min(run, frames - done);
        if (panMoves)
            pan = cydaw::base::limit(-1.0f, 1.0f, static_cast<float>(laneValueAt(*panLane, timeline->at(done + count))));
        for (int channel = 0; channel < channels; ++channel) {
            // The balance turns down the far side's speakers, whatever the
            // format; a mono track's is applied where the mixer spreads it.
            const auto wanted = gain * cydaw::engine::balanceGain(cydaw::engine::speakerRole(channels, channel), channels > 1 ? pan : 0.0f);
            auto& level = levels_[static_cast<std::size_t>(channel)];
            if (!levelsSet_)
                level = wanted;
            if (level != wanted)
                buffer.applyGainRamp(channel, bufferToFill.startSample + done, count, level, wanted);
            else if (wanted != 1.0f)
                buffer.applyGain(channel, bufferToFill.startSample + done, count, wanted);
            level = wanted;
        }
        levelsSet_ = true;
        done += count;
        if (!panMoves)
            run = frames;
    }
    if (panMoves)
        automatedPan_.store(pan, std::memory_order_relaxed);

    const auto lane = automation_[std::min(automationSlot_.load(std::memory_order_relaxed), automationSlots - 1)].read();
    if (timeline == nullptr || lane == nullptr || lane->empty())
        return;
    cydaw::audio::overPieces(*timeline, frames, static_cast<int>(laneGains_.size()), [&](const int offset, const int count, const double seconds) {
        std::size_t hint {};
        // A curve swinging past its points stays in the lane's range.
        fillGains(laneGains_.data(), count, [&](const int frame) {
            return cydaw::base::limit(-60.0, 12.0, laneValueAt(*lane, seconds + static_cast<double>(frame) * timeline->step, &hint));
        });
        for (int channel = 0; channel < buffer.getNumChannels(); ++channel) {
            auto* const samples = buffer.getWritePointer(channel, bufferToFill.startSample + offset);
            for (int frame = 0; frame < count; ++frame)
                samples[frame] *= laneGains_[static_cast<std::size_t>(frame)];
        }
    });
}

InputRecorder::InputRecorder()
{
}

InputRecorder::~InputRecorder()
{
    stop();
}

cydaw::base::Result InputRecorder::start(const cydaw::base::File& destination, const int latencySamples)
{
    stop();
    const auto sampleRate = sampleRate_.load(std::memory_order_acquire);
    const auto route = inputBus_.current();
    const auto channelCount = route != nullptr
        ? cydaw::base::limit(1, VirtualAudioBus::maximumChannels, route->channels)
        : inputChannelCount_.load(std::memory_order_acquire);
    if (sampleRate <= 0.0 || channelCount <= 0)
        return cydaw::base::Result::fail(tr("error.recordInput"));

    auto fileOutput = destination.createOutputStream();
    if (fileOutput == nullptr)
        return cydaw::base::Result::fail(tr("error.recordFile", "file", destination.getFullPathName()));

    if (!fileOutput->setPosition(0) || fileOutput->truncate().failed())
        return cydaw::base::Result::fail(tr("error.recordFile", "file", destination.getFullPathName()));

    std::unique_ptr<cydaw::base::OutputStream> output { std::move(fileOutput) };

    cydaw::integration::WaveFormat wav;
    const auto options = cydaw::audio::AudioFormatWriterOptions()
                             .withSampleRate(sampleRate)
                             .withNumChannels(channelCount)
                             .withBitsPerSample(24);
    auto writer = wav.createWriterFor(output, options);
    if (writer == nullptr)
        return cydaw::base::Result::fail(tr("error.recordWriter"));

    droppedBlocks_.store(0, std::memory_order_relaxed);
    threadedWriter_ = std::make_unique<cydaw::audio::AudioFormatWriter::ThreadedWriter>(
        writer.release(), static_cast<int>(sampleRate * 4.0));
    latency_.store(latencySamples, std::memory_order_relaxed);
    begun_.store(false, std::memory_order_release);
    recordingChannelCount_.store(channelCount, std::memory_order_release);
    activeWriter_.store(threadedWriter_.get(), std::memory_order_release);
    return cydaw::base::Result::ok();
}

void InputRecorder::stop()
{
    activeWriter_.store(nullptr);
    while (callbacksInFlight_.load() != 0)
        std::this_thread::yield();
    threadedWriter_.reset();
    recordingChannelCount_.store(0, std::memory_order_release);
}

bool InputRecorder::isRecording() const noexcept
{
    return activeWriter_.load(std::memory_order_acquire) != nullptr;
}

std::optional<double> InputRecorder::takeStart() const noexcept
{
    return begun_.load(std::memory_order_acquire) ? std::optional(takeStart_.load(std::memory_order_relaxed)) : std::nullopt;
}

int InputRecorder::droppedBlockCount() const noexcept
{
    return droppedBlocks_.load(std::memory_order_relaxed);
}

void InputRecorder::setInputBus(
    std::optional<VirtualAudioBus> bus,
    cydaw::engine::NativeDspGraph graph)
{
    if (bus.has_value()) {
        inputBusGraph_.prepare(
            std::max(1.0, sampleRate_.load(std::memory_order_acquire)),
            std::max(1, routedInputBuffer_.getNumSamples()),
            bus->channels);
        (void) inputBusGraph_.setGraph(graph);
    }
    inputBus_.store(bus.has_value()
                        ? std::make_shared<const VirtualAudioBus>(*bus)
                        : std::shared_ptr<const VirtualAudioBus> {});
}

void InputRecorder::audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                                     const int numInputChannels,
                                                     float* const* outputChannelData,
                                                     const int numOutputChannels,
                                                     const int numSamples,
                                                     const cydaw::audio::DeviceCallbackContext&)
{
    // AudioDeviceManager mixes secondary callbacks into the device output, so
    // a recorder callback must explicitly contribute silence.
    for (int channel = 0; channel < numOutputChannels; ++channel)
        if (outputChannelData != nullptr && outputChannelData[channel] != nullptr)
            cydaw::audio::VectorMath::clear(outputChannelData[channel], numSamples);

    if (numInputChannels <= 0 || inputChannelData == nullptr)
        return;

    for (;;) {
        auto* writer = activeWriter_.load(std::memory_order_acquire);
        if (writer == nullptr)
            return;

        const auto inputBus = inputBus_.read();
        if (inputBus == nullptr
            && numInputChannels < recordingChannelCount_.load(std::memory_order_acquire)) {
            droppedBlocks_.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        callbacksInFlight_.fetch_add(1);
        if (writer != activeWriter_.load()) {
            callbacksInFlight_.fetch_sub(1, std::memory_order_release);
            continue;
        }

        if (!begun_.load(std::memory_order_relaxed)) {
            // Once the song plays.
            if (timeline_ != nullptr && !timeline_->moving()) {
                callbacksInFlight_.fetch_sub(1, std::memory_order_release);
                return;
            }
            const auto latency = latency_.load(std::memory_order_relaxed);
            leftOut_ = std::max(0, latency);
            takeStart_.store((timeline_ != nullptr ? timeline_->start : 0.0)
                                 + std::max(0, -latency) / std::max(1.0, sampleRate_.load(std::memory_order_relaxed)),
                             std::memory_order_relaxed);
            begun_.store(true, std::memory_order_release);
        }
        const auto sourceOffset = std::min(leftOut_, numSamples);
        leftOut_ -= sourceOffset;
        const auto samplesToWrite = numSamples - sourceOffset;
        if (samplesToWrite == 0) {
            callbacksInFlight_.fetch_sub(1, std::memory_order_release);
            return;
        }

        std::array<const float*, 64> offsetChannels {};
        std::array<const float*, VirtualAudioBus::maximumChannels> routedChannels {};
        const float* const* channels = inputChannelData;
        auto routedChannelCount = numInputChannels;
        if (inputBus != nullptr) {
            if (numSamples > routedInputBuffer_.getNumSamples()) {
                droppedBlocks_.fetch_add(1, std::memory_order_relaxed);
                callbacksInFlight_.fetch_sub(1, std::memory_order_release);
                return;
            }
            routedChannelCount = cydaw::base::limit(1, std::min(VirtualAudioBus::maximumChannels, routedInputBuffer_.getNumChannels()),
                                              inputBus->channels);
            const auto afterEffects = afterEffects_.load(std::memory_order_acquire);
            // As the router ran it this block (what is heard is what is
            // recorded); without it, read and treated here.
            auto taken = 0;
            if (router_ == nullptr
                || !router_->inputBusBlock(inputBus->id, afterEffects, numSamples, routedChannels, taken)
                || taken != routedChannelCount) {
                std::array<float*, VirtualAudioBus::maximumChannels> lanes {};
                for (auto channel = 0; channel < routedChannelCount; ++channel)
                    lanes[static_cast<std::size_t>(channel)] = routedInputBuffer_.getWritePointer(channel);
                auto bus = *inputBus;
                bus.channels = routedChannelCount;
                VirtualBusRouter::renderInputBus(bus, inputChannelData, numInputChannels, lanes.data(), numSamples);
                if (afterEffects) {
                    cydaw::audio::SampleBuffer<float> view(lanes.data(), routedChannelCount, numSamples);
                    (void) inputBusGraph_.process(view, 0, numSamples);
                }
                for (auto channel = 0; channel < routedChannelCount; ++channel)
                    routedChannels[static_cast<std::size_t>(channel)] = lanes[static_cast<std::size_t>(channel)];
            }
            channels = routedChannels.data();
        }
        if (sourceOffset > 0) {
            if (routedChannelCount > static_cast<int>(offsetChannels.size())) {
                droppedBlocks_.fetch_add(1, std::memory_order_relaxed);
                callbacksInFlight_.fetch_sub(1, std::memory_order_release);
                return;
            }
            for (int channel = 0; channel < routedChannelCount; ++channel)
                offsetChannels[static_cast<std::size_t>(channel)]
                    = channels[channel] + sourceOffset;
            channels = offsetChannels.data();
        }
        if (!writer->write(channels, samplesToWrite))
            droppedBlocks_.fetch_add(1, std::memory_order_relaxed);
        callbacksInFlight_.fetch_sub(1, std::memory_order_release);
        return;
    }
}

void InputRecorder::audioDeviceAboutToStart(cydaw::audio::Device* device)
{
    sampleRate_.store(device != nullptr ? device->getCurrentSampleRate() : 0.0, std::memory_order_release);
    inputChannelCount_.store(device != nullptr ? device->getActiveInputChannels().countNumberOfSetBits() : 0,
                             std::memory_order_release);
    routedInputBuffer_.setSize(
        VirtualAudioBus::maximumChannels, device != nullptr
               ? std::max(1, device->getCurrentBufferSizeSamples()) : 1,
        false, false, true);
    if (const auto bus = inputBus_.current())
        inputBusGraph_.prepare(
            device != nullptr ? device->getCurrentSampleRate() : 48'000.0,
            device != nullptr
                ? std::max(1, device->getCurrentBufferSizeSamples()) : 1,
            bus->channels);
}

void InputRecorder::audioDeviceStopped()
{
    sampleRate_.store(0.0, std::memory_order_release);
    inputChannelCount_.store(0, std::memory_order_release);
}

// ---- The tracks' mixer ---------------------------------------------------------------------------

TrackMixer::TrackMixer()
{
    plan_.store(std::make_shared<const Plan>());
}

void TrackMixer::addInputSource(cydaw::audio::AudioSource* source, const bool deleteWhenRemoved)
{
    assert(!deleteWhenRemoved);
    cydaw::base::ignoreUnused(deleteWhenRemoved);
    if (source == nullptr)
        return;
    int block {};
    double rate {};
    bool prepared {};
    {
        const cydaw::base::ScopedLock lock(lock_);
        block = blockSize_;
        rate = sampleRate_;
        prepared = prepared_;
    }
    if (prepared)
        source->prepareToPlay(block, rate);
    cydaw::audio::SampleBuffer<float> rendered(maximumChannels, std::max(1, block));
    std::vector<cydaw::audio::SampleBuffer<float>> routed;
    for (std::size_t bus = 0; bus < buses; ++bus)
        routed.emplace_back(maximumChannels, std::max(1, block));
    const cydaw::base::ScopedLock lock(lock_);
    inputs_.push_back(source);
    rendered_.push_back(std::move(rendered));
    for (auto& buffer : routed) {
        routed_.push_back(std::move(buffer));
        routedViews_.emplace_back();
        routedUsed_.push_back(0);
    }
    done_.push_back(0);
    cost_.push_back(0.0f);
    turns_.reserve(inputs_.capacity());
    longest_.reserve(inputs_.capacity());
}

void TrackMixer::setHelpers(const int count)
{
    const auto wanted = std::clamp(count, 0, 31);
    const cydaw::base::ScopedLock lock(lock_);
    crew_.start(wanted);
    helpers_.store(wanted, std::memory_order_relaxed);
}

void TrackMixer::removeInputSource(cydaw::audio::AudioSource* source)
{
    {
        const cydaw::base::ScopedLock lock(lock_);
        const auto index = indexOf(source);
        if (index < 0)
            return;
        const auto at = static_cast<std::ptrdiff_t>(index);
        inputs_.erase(inputs_.begin() + at);
        rendered_.erase(rendered_.begin() + at);
        const auto first = at * static_cast<std::ptrdiff_t>(buses);
        routed_.erase(routed_.begin() + first, routed_.begin() + first + static_cast<std::ptrdiff_t>(buses));
        routedViews_.erase(routedViews_.begin() + first, routedViews_.begin() + first + static_cast<std::ptrdiff_t>(buses));
        routedUsed_.erase(routedUsed_.begin() + first, routedUsed_.begin() + first + static_cast<std::ptrdiff_t>(buses));
        done_.erase(done_.begin() + at);
        cost_.erase(cost_.begin() + at);
    }
    // Nothing of the routing may name it any more: a track made later at the
    // same address would be taken for it.
    if (const auto current = plan_.current()) {
        auto pruned = std::make_shared<Plan>();
        pruned->hardware = current->hardware;
        for (const auto& entry : current->entries) {
            if (entry.source == source)
                continue;
            auto kept = entry;
            std::erase_if(kept.outputs, [source](const Output& output) { return output.destination == source; });
            pruned->entries.push_back(std::move(kept));
        }
        plan_.store(std::move(pruned));
    }
    source->releaseResources();
}

void TrackMixer::setPlan(std::shared_ptr<const Plan> plan)
{
    plan_.store(plan != nullptr ? std::move(plan) : std::make_shared<const Plan>());
}

int TrackMixer::indexOf(const cydaw::audio::AudioSource* source) const noexcept
{
    for (std::size_t index = 0; index < inputs_.size(); ++index)
        if (inputs_[index] == source)
            return static_cast<int>(index);
    return -1;
}

void TrackMixer::prepareToPlay(const int samplesPerBlockExpected, const double sampleRate)
{
    std::vector<cydaw::audio::AudioSource*> inputs;
    {
        const cydaw::base::ScopedLock lock(lock_);
        blockSize_ = std::max(1, samplesPerBlockExpected);
        sampleRate_ = sampleRate;
        prepared_ = true;
        for (auto& buffer : rendered_)
            buffer.setSize(maximumChannels, blockSize_, false, false, true);
        for (auto& buffer : routed_)
            buffer.setSize(maximumChannels, blockSize_, false, false, true);
        delayed_.setSize(maximumChannels, blockSize_, false, false, true);
        for (auto& buffer : direct_)
            buffer.setSize(maximumChannels, blockSize_, false, false, true);
        directSamples_ = 0;
        inputs = inputs_;
    }
    // (each track's inputs: `buses` buffers in a row)
    for (auto* input : inputs)
        input->prepareToPlay(samplesPerBlockExpected, sampleRate);
}

void TrackMixer::releaseResources()
{
    std::vector<cydaw::audio::AudioSource*> inputs;
    {
        const cydaw::base::ScopedLock lock(lock_);
        prepared_ = false;
        inputs = inputs_;
    }
    for (auto* input : inputs)
        input->releaseResources();
}

const cydaw::audio::SampleBuffer<float>* TrackMixer::directOutput(const std::uint64_t busId, const int numSamples,
                                                         const bool beforeEffects) noexcept
{
    if (directSamples_ != numSamples || busId == 0)
        return nullptr;
    for (std::size_t slot = 0; slot < maximumDirectOutputs; ++slot)
        if (directBus_[slot] == busId && (directBefore_[slot] != 0) == beforeEffects && directUsed_[slot] != 0)
            return &directViews_[slot];
    return nullptr;
}

void TrackMixer::renderInput(const int index, RoutedInputReceiver* const receiver, const int channels, const int frames) noexcept
{
    const auto slot = static_cast<std::size_t>(index);
    const auto began = std::chrono::steady_clock::now();
    cydaw::audio::SampleBuffer<float> buffer(rendered_[slot].getArrayOfWritePointers(), channels, frames);
    buffer.clear();
    std::array<const cydaw::audio::SampleBuffer<float>*, buses> reaching {};
    for (std::size_t bus = 0; bus < buses; ++bus)
        if (routedUsed_[slot * buses + bus] != 0)
            reaching[bus] = &routedViews_[slot * buses + bus];
    if (receiver != nullptr)
        receiver->setRoutedInputs(reaching.data(), frames);
    try {
        inputs_[slot]->getNextAudioBlock(cydaw::audio::AudioSourceChannelInfo(&buffer, 0, frames));
    } catch (...) {
        // One track's silence, not everybody's.
        buffer.clear();
    }
    if (receiver != nullptr)
        receiver->setRoutedInputs(nullptr, 0);
    const auto took = std::chrono::duration<float, std::micro>(std::chrono::steady_clock::now() - began).count();
    cost_[slot] += (took - cost_[slot]) * 0.1f;
}

// A level's tracks handed to the crew, with what the callback's thread keeps
// for itself: where the song is, its tempo, the card's clock.
struct TrackMixer::Batch {
    TrackMixer& mixer;
    int frames {};
    cydaw::engine::SessionClock::Snapshot clock { cydaw::engine::SessionClock::snapshot() };
    double tempo { NativeDspRuntime::sessionTempo() };
    bool playing { NativeDspRuntime::sessionPlaying() };
    bool mayWait { cydaw::engine::samplerMayWait };
    OfflineRender* offline { OfflineRender::current };
    const cyaudio::AudioClockAnchor* anchor { cydaw::midi::AudioClockScope::current() };

    static void piece(void* const context, const int index, const bool helper) noexcept
    {
        auto& batch = *static_cast<Batch*>(context);
        const auto& turn = batch.mixer.turns_[static_cast<std::size_t>(batch.mixer.longest_[static_cast<std::size_t>(index)])];
        const auto render = [&] {
            batch.mixer.renderInput(turn.input, turn.entry->receiver, cydaw::base::limit(1, maximumChannels, turn.entry->channels),
                                    batch.frames);
        };
        if (!helper) {
            render();
            return;
        }
        cydaw::engine::SessionClock::restore(batch.clock);
        NativeDspRuntime::setSessionTempo(batch.tempo);
        NativeDspRuntime::setSessionPlaying(batch.playing);
        cydaw::engine::samplerMayWait = batch.mayWait;
        OfflineRender::current = batch.offline;
        std::optional<cydaw::midi::AudioClockScope> scope;
        if (batch.anchor != nullptr)
            scope.emplace(*batch.anchor);
        render();
        // Nothing of this block may be looked at after it.
        OfflineRender::current = nullptr;
        cydaw::engine::SessionClock::restore({});
    }
};

void TrackMixer::getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& output)
{
    const cydaw::base::ScopedLock lock(lock_);
    output.clearActiveBufferRegion();
    directSamples_ = 0;
    if (output.buffer == nullptr || output.numSamples <= 0)
        return;
    const auto count = output.numSamples;
    const auto masterChannels = std::min(2, output.buffer->getNumChannels());
    for (auto index = std::size_t {}; index < inputs_.size(); ++index) {
        // A block longer than prepared (rare): the buffers grow once.
        if (rendered_[index].getNumSamples() < count)
            rendered_[index].setSize(maximumChannels, count, false, false, true);
        done_[index] = 0;
    }
    for (auto index = std::size_t {}; index < routed_.size(); ++index) {
        if (routed_[index].getNumSamples() < count)
            routed_[index].setSize(maximumChannels, count, false, false, true);
        routedUsed_[index] = 0;
    }
    if (delayed_.getNumSamples() < count)
        delayed_.setSize(maximumChannels, count, false, false, true);
    const auto plan = plan_.read();
    // The sound card's outputs the tracks go to directly this block.
    directUsed_.fill(0);
    directBus_.fill(0);
    if (plan != nullptr)
        for (std::size_t slot = 0; slot < std::min(plan->hardware.size(), maximumDirectOutputs); ++slot) {
            if (direct_[slot].getNumSamples() < count)
                direct_[slot].setSize(maximumChannels, count, false, false, true);
            directBus_[slot] = plan->hardware[slot].busId;
            directBefore_[slot] = plan->hardware[slot].beforeEffects ? 1 : 0;
        }
    // `from` (its `fromChannels`) added into `into` (its `toChannels`) at a
    // level; a mono sound spreads by its track's pan.
    const auto send = [count](const float* const* from, const int fromChannels, float* const* into, const int toChannels,
                              const float gain, const float pan) {
        if (fromChannels == toChannels && (fromChannels != 1 || pan == 0.0f)) {
            for (auto channel = 0; channel < toChannels; ++channel)
                cydaw::audio::VectorMath::addWithMultiply(into[channel], from[channel], gain, count);
            return;
        }
        cydaw::engine::convertChannels(cydaw::engine::channelConversion(fromChannels, toChannels), from, into, count, gain,
                                       true, fromChannels == 1 ? pan : 0.0f);
    };
    std::array<float*, maximumChannels> masterLanes {};
    for (auto channel = 0; channel < masterChannels; ++channel)
        masterLanes[static_cast<std::size_t>(channel)] = output.buffer->getWritePointer(channel, output.startSample);
    // A track rendered, sent where it goes: one after the other, always in
    // the same order.
    const auto distribute = [&](const int index, RoutedInputReceiver* receiver, GainPanAudioSource* fader,
                                const std::vector<Output>* outputs, const int ownChannels, const int captureLatency) {
        const auto slot = static_cast<std::size_t>(index);
        const auto channels = cydaw::base::limit(1, maximumChannels, ownChannels);
        cydaw::audio::SampleBuffer<float> buffer(rendered_[slot].getArrayOfWritePointers(), channels, count);
        if (offlineTap_)
            offlineTap_(inputs_[slot], buffer, captureLatency);
        done_[slot] = 1;
        const auto pan = channels == 1 && fader != nullptr ? fader->pan() : 0.0f;
        if (outputs == nullptr || outputs->empty()) {
            send(buffer.getArrayOfReadPointers(), channels, masterLanes.data(), masterChannels, 1.0f, pan);
            return;
        }
        const auto* beforeFader = fader != nullptr ? fader->preFader() : nullptr;
        for (const auto& out : *outputs) {
            const auto* source = out.preFader && beforeFader != nullptr ? beforeFader : &buffer;
            const auto extra = out.instrumentBus != 0 && receiver != nullptr && fader != nullptr && fader->sendsAudible()
                ? receiver->instrumentOutput(out.instrumentBus, count) : std::span<const float* const> {};
            const auto sourceChannels = out.instrumentBus == 0 ? std::min(channels, source->getNumChannels())
                : std::min(maximumChannels, static_cast<int>(extra.size()));
            std::array<const float*, maximumChannels> from {};
            if (sourceChannels == 0)
                continue;
            for (auto channel = 0; channel < sourceChannels; ++channel)
                from[static_cast<std::size_t>(channel)] = out.instrumentBus == 0 ? source->getReadPointer(channel) : extra[channel];
            if (out.delay != nullptr) {
                // Lined up with the latest of what reaches its destination;
                // fed every block, whatever follows.
                cydaw::audio::SampleBuffer<float> held(delayed_.getArrayOfWritePointers(), sourceChannels, count);
                for (auto channel = 0; channel < sourceChannels; ++channel)
                    held.copyFrom(channel, 0, from[static_cast<std::size_t>(channel)], count);
                out.delay->process(held, 0, count);
                for (auto channel = 0; channel < sourceChannels; ++channel)
                    from[static_cast<std::size_t>(channel)] = held.getReadPointer(channel);
            }
            // A level just changed: from the one heard, over the block.
            auto level = out.gain;
            if (out.heard != nullptr)
                if (const auto before = std::exchange(*out.heard, out.gain); before >= 0.0f && before != out.gain) {
                    cydaw::audio::SampleBuffer<float> held(delayed_.getArrayOfWritePointers(), sourceChannels, count);
                    for (auto channel = 0; channel < sourceChannels; ++channel) {
                        if (out.delay == nullptr)
                            held.copyFrom(channel, 0, from[static_cast<std::size_t>(channel)], count);
                        held.applyGainRamp(channel, 0, count, before, out.gain);
                        from[static_cast<std::size_t>(channel)] = held.getReadPointer(channel);
                    }
                    level = 1.0f;
                }
            const auto spread = out.preFader || out.instrumentBus != 0 ? 0.0f : pan;
            if (out.hardware >= 0) {
                const auto at = static_cast<std::size_t>(out.hardware);
                if (at >= maximumDirectOutputs)
                    continue;
                const auto width = cydaw::base::limit(1, maximumChannels, out.channels);
                if (directUsed_[at] == 0) {
                    directViews_[at].setDataToReferTo(direct_[at].getArrayOfWritePointers(), width, count);
                     // a view widened keeps its old flag
                    directViews_[at].clear();
                    directUsed_[at] = 1;
                }
                send(from.data(), sourceChannels, directViews_[at].getArrayOfWritePointers(), width, level, spread);
                continue;
            }
            if (out.destination == nullptr) {
                send(from.data(), sourceChannels, masterLanes.data(), masterChannels, level, spread);
                continue;
            }
            const auto target = indexOf(out.destination);
            if (target < 0 || done_[static_cast<std::size_t>(target)] != 0)
                continue;
            const auto at = static_cast<std::size_t>(target) * buses + std::min<std::size_t>(out.bus, buses - 1);
            const auto width = cydaw::base::limit(1, maximumChannels, out.channels);
            auto& into = routedViews_[at];
            if (routedUsed_[at] == 0) {
                into.setDataToReferTo(routed_[at].getArrayOfWritePointers(), width, count);
                
                into.clear();
                routedUsed_[at] = 1;
            }
            send(from.data(), sourceChannels, into.getArrayOfWritePointers(), into.getNumChannels(), level, spread);
        }
    };
    auto together = 0;
    if (plan != nullptr)
        for (std::size_t first = 0; first < plan->entries.size();) {
            // The tracks that wait for none of each other.
            const auto level = plan->entries[first].level;
            turns_.clear();
            auto cost = 0.0f;
            auto longest = 0.0f;
            for (; first < plan->entries.size() && plan->entries[first].level == level; ++first)
                if (const auto index = indexOf(plan->entries[first].source); index >= 0 && done_[static_cast<std::size_t>(index)] == 0
                    && turns_.size() < turns_.capacity()) {
                    turns_.push_back({ index, &plan->entries[first] });
                    cost += cost_[static_cast<std::size_t>(index)];
                    longest = std::max(longest, cost_[static_cast<std::size_t>(index)]);
                }
            // Beside each other, once that gains more than waking the others
            // costs (some thirty microseconds).
            if (crew_.size() > 0 && turns_.size() > 1 && cost - longest > 60.0f) {
                longest_.clear();
                for (std::size_t turn = 0; turn < turns_.size(); ++turn)
                    longest_.push_back(static_cast<int>(turn));
                std::ranges::sort(longest_, std::greater {}, [this](const int turn) {
                    return cost_[static_cast<std::size_t>(turns_[static_cast<std::size_t>(turn)].input)];
                });
                Batch batch { *this, count };
                crew_.run(&Batch::piece, &batch, static_cast<int>(turns_.size()));
                together += static_cast<int>(turns_.size());
            } else {
                for (const auto& turn : turns_)
                    renderInput(turn.input, turn.entry->receiver, cydaw::base::limit(1, maximumChannels, turn.entry->channels), count);
            }
            for (const auto& [index, entry] : turns_)
                distribute(index, entry->receiver, entry->fader, &entry->outputs, entry->channels, entry->captureLatency);
        }
    together_.store(together, std::memory_order_relaxed);
    // What the routing does not name (the simulator, a track just added).
    for (auto index = std::size_t {}; index < inputs_.size(); ++index)
        if (done_[index] == 0) {
            renderInput(static_cast<int>(index), nullptr, 2, count);
            distribute(static_cast<int>(index), nullptr, nullptr, nullptr, 2, 0);
        }
    directSamples_ = count;
}

MasterOutputAudioSource::MasterOutputAudioSource(cydaw::audio::AudioSource& input, cydaw::audio::TransportGate& gate)
    : input_(input), gate_(gate)
{
    control_.setGate(&gate_);
}

MasterOutputAudioSource::~MasterOutputAudioSource()
{
    stopCapture();
}

cydaw::base::Result MasterOutputAudioSource::startCapture(
    const cydaw::base::File& destination,
    const double durationSeconds,
    const int skipSamples)
{
    stopCapture();
    const auto sampleRate = sampleRate_.load(std::memory_order_acquire);
    if (sampleRate <= 0.0)
        return cydaw::base::Result::fail(tr("error.masterExportDevice"));
    if (durationSeconds <= 0.0)
        return cydaw::base::Result::fail(tr("error.masterExportEmpty"));

    auto fileOutput = destination.createOutputStream();
    if (fileOutput == nullptr
        || !fileOutput->setPosition(0)
        || fileOutput->truncate().failed())
        return cydaw::base::Result::fail(tr("error.masterExportCreate", "file",
                                     destination.getFullPathName()));

    std::unique_ptr<cydaw::base::OutputStream> output { std::move(fileOutput) };
    cydaw::integration::WaveFormat wav;
    auto writer = wav.createWriterFor(
        output, cydaw::audio::AudioFormatWriterOptions()
                    .withSampleRate(sampleRate)
                    .withNumChannels(2)
                    .withBitsPerSample(24));
    if (writer == nullptr)
        return cydaw::base::Result::fail(tr("error.masterExportCreate", "file",
                                     destination.getFullPathName()));

    targetSamples_.store(std::max<std::int64_t>(
                             1, static_cast<std::int64_t>(
                                    std::llround(durationSeconds * sampleRate))),
                         std::memory_order_release);
    capturedSamples_.store(0, std::memory_order_release);
    skipSamples_.store(std::max(0, skipSamples), std::memory_order_release);
    captureComplete_.store(false, std::memory_order_release);
    droppedBlocks_.store(0, std::memory_order_relaxed);
    threadedWriter_ = std::make_unique<cydaw::audio::AudioFormatWriter::ThreadedWriter>(
        writer.release(), static_cast<int>(sampleRate * 4.0));
    captureSerial_.store(gate_.serial(), std::memory_order_relaxed);
    activeWriter_.store(threadedWriter_.get(), std::memory_order_release);
    return cydaw::base::Result::ok();
}

cydaw::audio::AudioFormatWriter::ThreadedWriter::Result MasterOutputAudioSource::stopCapture()
{
    activeWriter_.store(nullptr);
    while (callbacksInFlight_.load() != 0)
        std::this_thread::yield();
    const auto result = threadedWriter_ ? threadedWriter_->finish()
        : cydaw::audio::AudioFormatWriter::ThreadedWriter::Result {};
    threadedWriter_.reset();
    return result;
}

bool MasterOutputAudioSource::isCapturing() const noexcept
{
    return activeWriter_.load(std::memory_order_acquire) != nullptr;
}

bool MasterOutputAudioSource::captureComplete() const noexcept
{
    return captureComplete_.load(std::memory_order_acquire);
}

double MasterOutputAudioSource::captureProgress() const noexcept
{
    const auto target = targetSamples_.load(std::memory_order_acquire);
    if (target <= 0)
        return 0.0;
    return cydaw::base::limit(
        0.0, 1.0,
        static_cast<double>(capturedSamples_.load(std::memory_order_acquire))
            / static_cast<double>(target));
}

int MasterOutputAudioSource::droppedBlockCount() const noexcept
{
    return droppedBlocks_.load(std::memory_order_relaxed);
}

bool MasterOutputAudioSource::tryPopLevels(cydaw::engine::LevelFrame& frame) noexcept
{
    return levelFrames_.tryPop(frame);
}

void MasterOutputAudioSource::setGain(const float linearGain) noexcept
{
    gain_.store(cydaw::base::limit(0.0f, 4.0f, linearGain),
                std::memory_order_release);
}

void MasterOutputAudioSource::publishLevels(const cydaw::audio::AudioSourceChannelInfo& bufferToFill) noexcept
{
    gatherLevels(bufferToFill, sampleRate_.load(std::memory_order_relaxed), gathered_, levelFrames_);
}

void MasterOutputAudioSource::prepareToPlay(const int samplesPerBlockExpected,
                                             const double sampleRate)
{
    input_.prepareToPlay(samplesPerBlockExpected, sampleRate);
    sampleRate_.store(sampleRate, std::memory_order_release);
    blockSize_.store(std::max(1, samplesPerBlockExpected), std::memory_order_release);
    laneGains_.resize(static_cast<std::size_t>(std::max(1, samplesPerBlockExpected)));
    chain_.prepare(sampleRate, std::max(1, samplesPerBlockExpected), 2);
}

cydaw::base::Result MasterOutputAudioSource::setChainGraph(const cydaw::engine::NativeDspGraph& graph)
{
    const auto rate = sampleRate_.load(std::memory_order_acquire);
    // (setGraph compiles it: once, for this format.)
    chain_.configure(rate > 0.0 ? rate : 48'000.0, blockSize_.load(std::memory_order_acquire), 2);
    const auto result = chain_.setGraph(graph);
    chainActive_.store(result.wasOk() && !graph.nodes.empty(), std::memory_order_release);
    return result;
}

cydaw::base::Result MasterOutputAudioSource::updateChainParameters(const cydaw::engine::NativeDspGraph& graph)
{
    return chain_.updateParameters(graph);
}

void MasterOutputAudioSource::releaseResources()
{
    stopCapture();
    sampleRate_.store(0.0, std::memory_order_release);
    input_.releaseResources();
}

MasterOutputAudioSource::Place MasterOutputAudioSource::place() const noexcept
{
    const auto rate = sampleRate_.load(std::memory_order_acquire);
    Place now;
    now.rate = rate > 0.0 ? rate : 48'000.0;
    for (;;) {
        const auto version = placeVersion_.load(std::memory_order_acquire);
        now.song = publishedSong_.load(std::memory_order_relaxed);
        now.clock = publishedClock_.load(std::memory_order_relaxed);
        const auto asked = control_.pending();
        std::atomic_thread_fence(std::memory_order_acquire);
        if ((version & 1u) != 0 || placeVersion_.load(std::memory_order_relaxed) != version) {
            std::this_thread::yield();
            continue;
        }
        // Sent elsewhere: there already, for who asks.
        if (asked) {
            now.song = control_.position();
            now.clock = std::llround(now.song * now.rate);
        }
        return now;
    }
}

double MasterOutputAudioSource::songAt(const std::uint64_t nanoseconds, const double lateSeconds) const noexcept
{
    const auto prepared = sampleRate_.load(std::memory_order_acquire);
    const auto rate = prepared > 0.0 ? prepared : 48'000.0;
    double song {};
    std::int64_t clock {};
    std::uint64_t when {};
    bool runs {};
    for (;;) {
        const auto version = placeVersion_.load(std::memory_order_acquire);
        song = publishedSong_.load(std::memory_order_relaxed);
        clock = publishedClock_.load(std::memory_order_relaxed);
        when = publishedNanoseconds_.load(std::memory_order_relaxed);
        runs = publishedRunning_.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if ((version & 1u) == 0 && placeVersion_.load(std::memory_order_relaxed) == version)
            break;
        std::this_thread::yield();
    }
    if (!runs)
        return song;
    auto at = song + static_cast<double>(static_cast<std::int64_t>(nanoseconds - when)) * 1.0e-9 - lateSeconds;
    if (const auto loop = gate_.loop(rate); loop.on) {
        const auto start = static_cast<double>(loop.start) / rate;
        const auto length = static_cast<double>(loop.end - loop.start) / rate;
        // Just after a return, what was heard is the end of the pass before
        // (the clock has gone further than the song: it did come back).
        if (at >= start + length || (at < start && clock > std::llround(song * rate) + 1))
            at = start + std::fmod(std::fmod(at - start, length) + length, length);
    }
    return std::max(0.0, at);
}

cydaw::audio::BlockTimeline MasterOutputAudioSource::nextBlock(const int frames, const double rate) noexcept
{
    if (rate != frameRate_) {
        song_ = std::llround(static_cast<double>(song_) * rate / frameRate_);
        clockFrame_ = std::llround(static_cast<double>(clockFrame_) * rate / frameRate_);
        frameRate_ = rate;
    }
    if (external_ != nullptr) {
        song_ = clockFrame_ = std::llround(external_->start * rate);
        running_ = true;
        return *external_;
    }
    if (double seconds {}; control_.takeSeek(seconds))
        song_ = clockFrame_ = std::llround(seconds * rate);
    running_ = control_.takeOrder(running_);
    const auto loop = gate_.loop(rate);
    if (running_)
        song_ = loop.wrapped(song_);
    cydaw::audio::BlockTimeline block { static_cast<double>(song_) / rate, running_ ? 1.0 / rate : 0.0 };
    if (running_ && loop.on && song_ + frames > loop.end) {
        block.wrapAt = static_cast<int>(loop.end - song_);
        block.wrapTo = static_cast<double>(loop.start) / rate;
    }
    return block;
}

void MasterOutputAudioSource::blockDone(const int frames, const double rate) noexcept
{
    if (running_) {
        song_ = external_ != nullptr ? song_ + frames : gate_.loop(rate).wrapped(song_ + frames);
        clockFrame_ += frames;
    }
    placeVersion_.fetch_add(1, std::memory_order_acq_rel);
    publishedSong_.store(static_cast<double>(song_) / rate, std::memory_order_relaxed);
    publishedClock_.store(clockFrame_, std::memory_order_relaxed);
    const auto* const anchor = cydaw::midi::AudioClockScope::current();
    publishedNanoseconds_.store((anchor != nullptr ? anchor->monotonicNanoseconds : cydaw::midi::monotonicNanoseconds())
                                    + static_cast<std::uint64_t>(static_cast<double>(frames) / rate * 1.0e9),
                                std::memory_order_relaxed);
    publishedRunning_.store(running_, std::memory_order_relaxed);
    control_.publish(static_cast<double>(song_) / rate);
    placeVersion_.fetch_add(1, std::memory_order_release);
}

void MasterOutputAudioSource::getNextAudioBlock(
    const cydaw::audio::AudioSourceChannelInfo& bufferToFill)
{
    const auto prepared = sampleRate_.load(std::memory_order_relaxed);
    const auto rate = prepared > 0.0 ? prepared : 48'000.0;
    const auto frames = std::max(0, bufferToFill.numSamples);
    gate_.beginBlock();
    const auto block = nextBlock(frames, rate);
    block_ = block;
    gate_.setSession(block, frames, clockFrame_);
    auto* const midiClock = OfflineRender::current == nullptr ? midiClock_ : nullptr;
    if (midiClock != nullptr)
        midiClock->beginBlock(frames, rate);
    // DSP transport is intentionally per render thread (independent plugin
    // instances can have different hosts). Publish this session on its actual
    // callback thread, rather than changing only the UI thread's TLS values.
    // The map is held for the whole block: whoever follows the beat asks it.
    const auto map = tempo_.read();
    const auto before = cydaw::engine::SessionClock::snapshot();
    if (map) {
        const auto& point = map->atBeat(map->beatAt(block.start));
        NativeDspRuntime::setSessionTempo(point.bpm);
        cydaw::engine::SessionClock::setMetre(point.numerator, point.denominator);
        cydaw::engine::SessionClock::setBeatMapper(
            [](const void* const context, const double seconds) noexcept {
                return static_cast<const cydaw::engine::TempoMap*>(context)->beatAt(seconds);
            },
            map.get(),
            [](const void* const context, const double beat) noexcept {
                const auto measure = static_cast<const cydaw::engine::TempoMap*>(context)->measureAt(beat);
                return cydaw::engine::SessionClock::Bar { measure.start, measure.number - 1 };
            });
        const auto loop = gate_.loop(rate);
        cydaw::engine::SessionClock::setLoop({ loop.on, map->beatAt(static_cast<double>(loop.start) / rate),
                                               map->beatAt(static_cast<double>(loop.end) / rate) });
    } else {
        NativeDspRuntime::setSessionTempo(120.0);
        cydaw::engine::SessionClock::clearBeatMapper();
    }
    if (midiClock != nullptr)
        midiClock->block(block, frames, rate, map ? map.get() : nullptr);
    NativeDspRuntime::setSessionPlaying(running_);
    input_.getNextAudioBlock(bufferToFill);
    if (bufferToFill.buffer != nullptr && frames > 0) {
        processMaster(bufferToFill, rate);
        key_latency::output(*bufferToFill.buffer, bufferToFill.startSample, frames);
    }
    blockDone(frames, rate);
    cydaw::engine::SessionClock::restore(before);
    publishLevels(bufferToFill);
    if (!externalCapture_)
        captureBlock(bufferToFill);
}

void MasterOutputAudioSource::processMaster(const cydaw::audio::AudioSourceChannelInfo& bufferToFill, const double rate) noexcept
{
    auto& buffer = *bufferToFill.buffer;
    const auto frames = bufferToFill.numSamples;
    // The mix is late by its tracks' latency, and later still once through
    // the master's devices. Nowhere while stopped: the lanes then rest.
    const auto mixLatency = mixLatency_.load(std::memory_order_relaxed);
    const auto nowhere = cydaw::audio::BlockTimeline { std::numeric_limits<double>::quiet_NaN() };
    const auto chained = chainActive_.load(std::memory_order_acquire);
    if (chained)
        cydaw::audio::overPieces(running_ ? gate_.songBehind(mixLatency) : nowhere, frames, blockSize_.load(std::memory_order_relaxed),
                                 [&](const int offset, const int count, const double seconds) {
                                     // Its launcher clip counts on the clock, which no loop brings back.
                                     const auto clock = static_cast<double>(clockFrame_ + offset - mixLatency) / rate;
                                     chain_.setClipClockOffset(std::isfinite(seconds) ? clock - seconds : 0.0);
                                     (void) chain_.process(buffer, bufferToFill.startSample + offset, count, seconds);
                                 });
    const auto envelope = gainAutomation_.read();
    const auto baseGain = gain_.load(std::memory_order_relaxed);
    const auto followed = envelope != nullptr && !envelope->empty() && running_ && baseGain != 0.0f;
    if (followed) {
        const auto heard = gate_.songBehind(mixLatency + (chained ? chain_.latencySamplesRealtime() : 0));
        cydaw::audio::overPieces(heard, frames, static_cast<int>(laneGains_.size()), [&](const int offset, const int count, const double seconds) {
            fillGains(laneGains_.data(), count, [&](const int frame) {
                return std::clamp(NativeDspRuntime::automationValueAt(*envelope, seconds + static_cast<double>(frame) * heard.step), -60.0f, 12.0f);
            });
            for (int channel = 0; channel < buffer.getNumChannels(); ++channel) {
                auto* const samples = buffer.getWritePointer(channel, bufferToFill.startSample + offset);
                for (int frame = 0; frame < count; ++frame)
                    samples[frame] *= laneGains_[static_cast<std::size_t>(frame)];
            }
        });
    }
    // Its knob, when no lane has it: over five milliseconds, never a step.
    const auto wanted = followed ? 1.0f : baseGain;
    if (!std::exchange(levelSet_, true))
        level_ = wanted;
    const auto ramp = level_ == wanted ? 0 : std::min(frames, std::max(1, static_cast<int>(rate * 0.005)));
    buffer.applyGainRamp(bufferToFill.startSample, ramp, level_, wanted);
    buffer.applyGain(bufferToFill.startSample + ramp, frames - ramp, wanted);
    level_ = wanted;
    // What the sound card gets is a sound, whatever went wrong before.
    for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
        (void) cydaw::audio::sanitise(buffer.getWritePointer(channel, bufferToFill.startSample), static_cast<std::size_t>(frames));
}

void MasterOutputAudioSource::captureBlock(const cydaw::audio::AudioSourceChannelInfo& bufferToFill) noexcept
{
    if (bufferToFill.buffer == nullptr || bufferToFill.numSamples <= 0
        || bufferToFill.buffer->getNumChannels() <= 0
        || captureComplete_.load(std::memory_order_acquire))
        return;

    for (;;) {
        auto* writer = activeWriter_.load(std::memory_order_acquire);
        if (writer == nullptr)
            return;

        callbacksInFlight_.fetch_add(1);
        if (writer != activeWriter_.load()) {
            callbacksInFlight_.fetch_sub(1, std::memory_order_release);
            continue;
        }

        // Not before the transport went where the capture starts.
        if (!gate_.admits(captureSerial_.load(std::memory_order_relaxed))) {
            callbacksInFlight_.fetch_sub(1, std::memory_order_release);
            return;
        }

        const auto captured = capturedSamples_.load(std::memory_order_relaxed);
        const auto remaining = targetSamples_.load(std::memory_order_acquire)
                               - captured;
        if (remaining <= 0) {
            captureComplete_.store(true, std::memory_order_release);
            callbacksInFlight_.fetch_sub(1, std::memory_order_release);
            return;
        }

        // The mix's latency first: what comes out before the song does.
        auto offset = 0;
        if (const auto skip = skipSamples_.load(std::memory_order_acquire); skip > 0) {
            offset = static_cast<int>(std::min<std::int64_t>(skip, bufferToFill.numSamples));
            skipSamples_.store(skip - offset, std::memory_order_release);
        }
        if (offset >= bufferToFill.numSamples) {
            callbacksInFlight_.fetch_sub(1, std::memory_order_release);
            return;
        }
        const auto sampleCount = static_cast<int>(std::min<std::int64_t>(
            remaining, bufferToFill.numSamples - offset));
        const auto* left = bufferToFill.buffer->getReadPointer(
            0, bufferToFill.startSample + offset);
        const auto* right = bufferToFill.buffer->getNumChannels() > 1
                                ? bufferToFill.buffer->getReadPointer(
                                      1, bufferToFill.startSample + offset)
                                : left;
        const std::array<const float*, 2> channels { left, right };
        if (!writer->write(channels.data(), sampleCount))
            droppedBlocks_.fetch_add(1, std::memory_order_relaxed);
        const auto total = capturedSamples_.fetch_add(
                               sampleCount, std::memory_order_acq_rel)
                           + sampleCount;
        if (total >= targetSamples_.load(std::memory_order_acquire))
            captureComplete_.store(true, std::memory_order_release);
        callbacksInFlight_.fetch_sub(1, std::memory_order_release);
        return;
    }
}

// A stretch of a file, read at the output's rate (repitched or stretched,
// TimeStretch.h), its channels converted into those it is asked for: a mono
// file spreads on a stereo track, a 5.1 one folds onto it, each as
// ChannelLayout.h says.
namespace {

// The stretcher a mode plays with: raw plays the file at its speed (a
// repitch never sped up), the others their own.
cydaw::engine::StretchAlgorithm algorithmFor(const AudioTrackController::StretchMode mode) noexcept
{
    using Mode = AudioTrackController::StretchMode;
    using Algorithm = cydaw::engine::StretchAlgorithm;
    switch (mode) {
    case Mode::tonal: return Algorithm::tonal;
    case Mode::beats: return Algorithm::beats;
    case Mode::texture: return Algorithm::texture;
    case Mode::complex: return Algorithm::complex;
    default: return Algorithm::repitch;
    }
}

// A sound's pitch lane as the stretcher reads it: its semitones every 5 ms
// of the region from its start (none: no lane, or a mode whose pitch is its
// speed's).
std::shared_ptr<const std::vector<float>> soundPitchCurve(const AudioTrackController::AudioClip& clip, const double seconds)
{
    using Mode = AudioTrackController::StretchMode;
    if (clip.stretchMode == Mode::repitch || clip.stretchMode == Mode::raw)
        return {};
    const auto lane = clip.soundLanes.find(AudioTrackController::soundPitchLane);
    if (lane == clip.soundLanes.end() || lane->second.empty())
        return {};
    constexpr auto step = 0.005;
    const auto count = std::min<std::size_t>(static_cast<std::size_t>(std::ceil(std::max(0.0, seconds) / step)) + 2, 8'000'000);
    auto curve = std::make_shared<std::vector<float>>(count);
    std::size_t hint {};
    for (std::size_t index = 0; index < count; ++index)
        (*curve)[index] = static_cast<float>(laneValueAt(lane->second, static_cast<double>(index) * step, &hint));
    return curve;
}

// A sound's own volume and pan lanes over a block of it (`relative`: the
// block's first frame from its region's start): the volume on every
// channel, the pan as a balance of the first two.
void applySoundLanes(cydaw::audio::SampleBuffer<float>& buffer, const int channels, const int offset, const int samples, const std::int64_t relative,
                     const double rate, const AudioTrackController::AudioClip& clip) noexcept
{
    if (clip.soundLanes.empty() || samples <= 0 || rate <= 0.0)
        return;
    const auto volume = clip.soundLanes.find(AudioTrackController::soundVolumeLane);
    const auto pan = clip.soundLanes.find(AudioTrackController::soundPanLane);
    const auto* volumePoints = volume != clip.soundLanes.end() && !volume->second.empty() ? &volume->second : nullptr;
    const auto* panPoints = pan != clip.soundLanes.end() && !pan->second.empty() && channels >= 2 ? &pan->second : nullptr;
    if (volumePoints == nullptr && panPoints == nullptr)
        return;
    struct Sides {
        float left { 1.0f };
        float right { 1.0f };
        [[nodiscard]] float of(const int channel) const noexcept
        {
            return channel == 1 ? right : channel == 0 ? left : 0.5f * (left + right);
        }
    };
    std::size_t volumeHint {};
    std::size_t panHint {};
    const auto sidesAt = [&](const int sample) {
        const auto seconds = static_cast<double>(relative + sample) / rate;
        Sides sides;
        if (volumePoints != nullptr) {
            const auto gain = cydaw::audio::Decibels::decibelsToGain(
                cydaw::base::limit(-60.0f, 12.0f, static_cast<float>(laneValueAt(*volumePoints, seconds, &volumeHint))), -60.0f);
            sides = { gain, gain };
        }
        if (panPoints != nullptr) {
            const auto balance = cydaw::base::limit(-1.0f, 1.0f, static_cast<float>(laneValueAt(*panPoints, seconds, &panHint)));
            if (balance > 0.0f)
                sides.left *= 1.0f - balance;
            else
                sides.right *= 1.0f + balance;
        }
        return sides;
    };
    // Read every sixteenth frame, straight in between, as fillGains does.
    constexpr int stride = 16;
    auto from = sidesAt(0);
    for (int at = 0; at < samples; at += stride) {
        const auto run = std::min(stride, samples - at);
        const auto to = sidesAt(at + run);
        for (int channel = 0; channel < channels; ++channel) {
            const auto first = from.of(channel);
            const auto step = (to.of(channel) - first) / static_cast<float>(run);
            auto* const out = buffer.getWritePointer(channel, offset + at);
            for (int frame = 0; frame < run; ++frame)
                out[frame] *= first + step * static_cast<float>(frame);
        }
        from = to;
    }
}

} // namespace

// A looping clip's turns, in frames: each starts on the frame nearest its
// time, so that they do not drift, whatever their length.
struct TurnFrames {
    double length {};

    [[nodiscard]] std::int64_t start(const std::int64_t turn) const noexcept
    {
        return static_cast<std::int64_t>(std::llround(static_cast<double>(turn) * length));
    }
    [[nodiscard]] std::int64_t at(const std::int64_t position) const noexcept
    {
        auto turn = static_cast<std::int64_t>(static_cast<double>(position) / length);
        while (turn > 0 && start(turn) > position)
            --turn;
        while (start(turn + 1) <= position)
            ++turn;
        return turn;
    }
};

class SegmentReaderSource final : public cydaw::audio::PositionableAudioSource {
public:
    using Opener = std::function<std::unique_ptr<cydaw::audio::AudioFormatReader>()>;

    explicit SegmentReaderSource(std::unique_ptr<cydaw::audio::AudioFormatReader> reader)
        : reader_(std::move(reader)),
          sourceLengthSamples_(reader_->lengthInSamples),
          readerSampleRate_(reader_->sampleRate),
          fileChannels_(cydaw::base::limit(1, cydaw::engine::maximumTrackChannels, static_cast<int>(reader_->numChannels)))
    {
        durationSamples_.store(std::max<std::int64_t>(1, sourceLengthSamples_),
                               std::memory_order_relaxed);
    }
    // The file opened the first time it is read, by whoever reads it (the
    // read-ahead thread): laying out a track of a thousand clips opens none.
    SegmentReaderSource(Opener open, const AudioTrackController::SourceFacts& facts)
        : open_(std::move(open)),
          sourceLengthSamples_(facts.frames),
          readerSampleRate_(facts.rate),
          fileChannels_(cydaw::base::limit(1, cydaw::engine::maximumTrackChannels, facts.channels))
    {
    }

    void configureSeconds(const double sourceOffsetSeconds,
                          const double sourceDurationSeconds,
                          const double timelineDurationSeconds,
                          const AudioTrackController::StretchMode stretchMode
                              = AudioTrackController::StretchMode::repitch,
                          const double pitchSemitones = 0.0,
                          std::shared_ptr<const std::vector<float>> pitchCurve = {}) noexcept
    {
        pitchCurve_.store(std::move(pitchCurve), std::memory_order_release);
        const auto sourceLengthSeconds = static_cast<double>(
            sourceLengthSamples_) / readerSampleRate_;
        const auto minimumSourceDuration = 1.0 / readerSampleRate_;
        const auto safeOffset = cydaw::base::limit(
            0.0,
            std::max(0.0, sourceLengthSeconds - minimumSourceDuration),
            sourceOffsetSeconds);
        const auto safeSourceDuration = cydaw::base::limit(
            minimumSourceDuration,
            std::max(minimumSourceDuration,
                     sourceLengthSeconds - safeOffset),
            sourceDurationSeconds);
        const auto safeTimelineDuration = cydaw::base::limit(
            0.001, 86'400.0, timelineDurationSeconds);
        sourceOffsetSeconds_.store(safeOffset,
                                   std::memory_order_release);
        sourceDurationSeconds_.store(safeSourceDuration,
                                     std::memory_order_release);
        timelineDurationSeconds_.store(safeTimelineDuration,
                                       std::memory_order_release);
        stretchMode_.store(static_cast<int>(stretchMode),
                           std::memory_order_release);
        pitchSemitones_.store(cydaw::base::limit(-48.0, 48.0, pitchSemitones), std::memory_order_release);
        const auto outputSampleRate = std::max(
            1.0, outputSampleRate_.load(std::memory_order_relaxed));
        durationSamples_.store(
            std::max<std::int64_t>(
                1, static_cast<std::int64_t>(std::llround(
                       safeTimelineDuration * outputSampleRate))),
            std::memory_order_release);
        nextReadPosition_.store(0, std::memory_order_release);
    }

    // The sound again and again, every `seconds` (0: once): a clip's loop.
    void setTurn(const double seconds) noexcept { turnSeconds_.store(std::max(0.0, seconds), std::memory_order_release); }

    void prepareToPlay(const int, const double outputSampleRate) override
    {
        const auto safeOutputSampleRate = outputSampleRate > 0.0
                                              ? outputSampleRate
                                              : readerSampleRate_;
        outputSampleRate_.store(safeOutputSampleRate,
                                std::memory_order_release);
        // A whole file played as it is (a preview) is as long as the file.
        const auto timelineDuration = timelineDurationSeconds_.load(std::memory_order_acquire);
        const auto seconds = timelineDuration > 0.0 ? std::max(0.001, timelineDuration)
                                                    : static_cast<double>(sourceLengthSamples_) / readerSampleRate_;
        durationSamples_.store(std::max<std::int64_t>(1, std::llround(seconds * safeOutputSampleRate)),
                               std::memory_order_release);
    }
    void releaseResources() override
    {
        sourceScratch_.setSize(0, 0);
        rendered_.setSize(0, 0);
    }

    void getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& output) override
    {
        output.clearActiveBufferRegion();
        if (output.buffer == nullptr || output.numSamples <= 0)
            return;
        const auto duration = durationSamples_.load(std::memory_order_acquire);
        const auto shouldLoop = looping_.load(std::memory_order_acquire);
        // The stretchers follow the settings (made again when they change).
        cydaw::engine::StretchSettings settings;
        const auto mode = static_cast<AudioTrackController::StretchMode>(stretchMode_.load(std::memory_order_acquire));
        settings.algorithm = algorithmFor(mode);
        settings.sourceRate = readerSampleRate_;
        settings.outputRate = std::max(1.0, outputSampleRate_.load(std::memory_order_acquire));
        settings.sourceStart = sourceOffsetSeconds_.load(std::memory_order_acquire) * readerSampleRate_;
        // Raw: the file at its own speed, whatever the length.
        const auto timelineDuration = timelineDurationSeconds_.load(std::memory_order_acquire);
        settings.speed = mode == AudioTrackController::StretchMode::raw || timelineDuration <= 0.0
                             ? 1.0
                             : sourceDurationSeconds_.load(std::memory_order_acquire) / std::max(0.001, timelineDuration);
        settings.pitch = std::pow(2.0, pitchSemitones_.load(std::memory_order_acquire) / 12.0);
        settings.pitchCurve = pitchCurve_.load(std::memory_order_acquire);
        settings.channels = fileChannels_;
        if (!(settings == stretcherSettings_)) {
            for (auto& run : runs_)
                run = {};
            stretcherSettings_ = settings;
        }
        if (rendered_.getNumChannels() < fileChannels_ || rendered_.getNumSamples() < output.numSamples)
            rendered_.setSize(fileChannels_, output.numSamples, false, false, true);
        const auto destinationChannels = std::min(output.buffer->getNumChannels(),
                                                  cydaw::engine::maximumTrackChannels);
        const auto matrix = cydaw::engine::channelConversion(fileChannels_, destinationChannels);
        const auto direct = fileChannels_ == destinationChannels;
        const TurnFrames turns { turnSeconds_.load(std::memory_order_acquire) * settings.outputRate };
        auto position = nextReadPosition_.load(std::memory_order_relaxed);
        auto written = 0;
        while (written < output.numSamples) {
            auto from = position;
            auto room = duration - position;
            if (turns.length >= 1.0) {
                const auto turn = turns.at(position);
                const auto next = turns.start(turn + 1);
                from = position - turns.start(turn);
                room = std::min(duration - from, next - position);
                if (room <= 0) {
                    // Past the sound, silent until its next turn. A turn a
                    // frame longer than it (they are not whole frames): its
                    // last frame held, not a hole.
                    if (from == duration && next - position == 1 && lastFrameAt_ == position - 1)
                        writeFrame(output, output.startSample + written, lastFrame_, destinationChannels, matrix, direct);
                    const auto silent = static_cast<int>(std::min<std::int64_t>(output.numSamples - written, next - position));
                    written += silent;
                    position += silent;
                    continue;
                }
            } else if (position >= duration) {
                if (!shouldLoop)
                    break;
                position %= duration;
                from = position;
                room = duration - position;
            }
            const auto count = static_cast<int>(std::min<std::int64_t>(
                output.numSamples - written, room));
            if (count <= 0)
                break;
            auto& run = runFrom(from);
            run.stretcher->render(fileSource_, from, count, rendered_.getArrayOfWritePointers());
            run.next = from + count;
            // (The region was cleared above: what is not written is silent.)
            for (int channel = 0; channel < destinationChannels; ++channel) {
                const auto at = output.startSample + written;
                if (direct) {
                    output.buffer->copyFrom(channel, at, rendered_, channel, 0, count);
                    continue;
                }
                for (int source = 0; source < matrix.from; ++source)
                    if (const auto gain = matrix.gain(channel, source); gain != 0.0f)
                        output.buffer->addFrom(channel, at, rendered_, source, 0, count, gain);
            }
            lastFrame_ = {};
            for (int channel = 0; channel < fileChannels_; ++channel)
                lastFrame_[static_cast<std::size_t>(channel)] = rendered_.getSample(channel, count - 1);
            written += count;
            position += count;
            lastFrameAt_ = position - 1;
        }
        // Past its end it goes on, silent, as far as it was asked.
        if (!shouldLoop)
            position += output.numSamples - written;
        nextReadPosition_.store(position, std::memory_order_relaxed);
    }

    void setNextReadPosition(const std::int64_t position) override
    {
        nextReadPosition_.store(std::max<std::int64_t>(0, position),
                                std::memory_order_release);
    }
    [[nodiscard]] std::int64_t getNextReadPosition() const override
    {
        return nextReadPosition_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::int64_t getTotalLength() const override
    {
        return turnSeconds_.load(std::memory_order_acquire) > 0.0 ? std::numeric_limits<std::int64_t>::max() / 4
                                                                  : durationSamples_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool isLooping() const override
    {
        return looping_.load(std::memory_order_acquire);
    }
    void setLooping(const bool shouldLoop) override
    {
        looping_.store(shouldLoop, std::memory_order_release);
    }

private:
    // The file as the stretcher reads it: silence before its start and
    // after its end.
    struct FileSource final : cydaw::engine::StretchSource {
        explicit FileSource(SegmentReaderSource& owner) : owner_(owner) {}
        void read(const std::int64_t start, const int count, float* const* channels, const int channelCount) override
        {
            auto& scratch = owner_.sourceScratch_;
            if (scratch.getNumChannels() < owner_.fileChannels_ || scratch.getNumSamples() < count)
                scratch.setSize(owner_.fileChannels_, count, false, false, true);
            if (owner_.reader_ == nullptr && !std::exchange(owner_.tried_, true) && owner_.open_)
                owner_.reader_ = owner_.open_();
            if (owner_.reader_ != nullptr)
                owner_.reader_->read(&scratch, 0, count, start, true, true);
            else
                scratch.clear(0, count);
            for (int channel = 0; channel < channelCount; ++channel)
                std::copy_n(scratch.getReadPointer(std::min(channel, owner_.fileChannels_ - 1)), count, channels[channel]);
        }
        SegmentReaderSource& owner_;
    };

    // A stretched sound goes on from what was rendered before: what plays,
    // what is kept ready where the loop starts and where playback is about to
    // jump are each followed by a stretcher of their own, so that filling one
    // does not break another.
    struct Run {
        std::unique_ptr<cydaw::engine::TimeStretcher> stretcher;
        std::int64_t next { -1 };
        std::uint64_t used {};
    };
    Run& runFrom(const std::int64_t position)
    {
        auto* chosen = &runs_.front();
        const auto stretched = stretcherSettings_.algorithm != cydaw::engine::StretchAlgorithm::repitch;
        if (stretched) {
            for (auto& run : runs_)
                if (run.stretcher != nullptr && run.next == position) {
                    chosen = &run;
                    break;
                }
            if (chosen->next != position)
                for (auto& run : runs_)
                    if (run.used < chosen->used)
                        chosen = &run;
        }
        if (chosen->stretcher == nullptr) {
            chosen->stretcher = std::make_unique<cydaw::engine::TimeStretcher>();
            chosen->stretcher->prepare(stretcherSettings_);
        }
        chosen->used = ++uses_;
        return *chosen;
    }

    // One frame of the file's channels, in the output's.
    static void writeFrame(const cydaw::audio::AudioSourceChannelInfo& output, const int at,
                           const std::array<float, cydaw::engine::maximumTrackChannels>& frame,
                           const int destinationChannels, const cydaw::engine::ChannelMatrix& matrix,
                           const bool direct) noexcept
    {
        for (int channel = 0; channel < destinationChannels; ++channel) {
            auto value = 0.0f;
            if (direct) {
                value = frame[static_cast<std::size_t>(channel)];
            } else {
                for (int source = 0; source < matrix.from; ++source)
                    value += matrix.gain(channel, source) * frame[static_cast<std::size_t>(source)];
            }
            output.buffer->setSample(channel, at, value);
        }
    }

    Opener open_;
    bool tried_ {};
    std::unique_ptr<cydaw::audio::AudioFormatReader> reader_;
    const std::int64_t sourceLengthSamples_ {};
    const double readerSampleRate_ {};
    const int fileChannels_ { 2 };
    std::atomic<double> outputSampleRate_ { 48'000.0 };
    cydaw::audio::SampleBuffer<float> sourceScratch_;
    cydaw::audio::SampleBuffer<float> rendered_;
    FileSource fileSource_ { *this };
    std::array<Run, 1 + cydaw::audio::BufferingAudioSource::cueCount> runs_;
    std::uint64_t uses_ {};
    cydaw::engine::StretchSettings stretcherSettings_;
    std::atomic<double> sourceOffsetSeconds_ {};
    std::atomic<double> sourceDurationSeconds_ {};
    std::atomic<double> timelineDurationSeconds_ {};
    std::atomic<int> stretchMode_ {
        static_cast<int>(AudioTrackController::StretchMode::repitch)
    };
    std::atomic<double> pitchSemitones_ {};
    // A sound's pitch lane, its semitones every 5 ms (soundPitchCurve).
    std::atomic<std::shared_ptr<const std::vector<float>>> pitchCurve_;
    std::atomic<std::int64_t> durationSamples_ { 1 };
    std::atomic<std::int64_t> nextReadPosition_ {};
    std::atomic<bool> looping_ {};
    std::atomic<double> turnSeconds_ {};
    // The last frame of the file rendered, and where: the reader's.
    std::array<float, cydaw::engine::maximumTrackChannels> lastFrame_ {};
    std::int64_t lastFrameAt_ { -1 };
};

struct PreparedArrangementRegion {
    AudioTrackController::AudioClip clip;
    AudioTrackController::SourceFacts source;
    // Heard again every `turn`, for `total` (seconds; 0: once): the loop of
    // its clip.
    double turnSeconds {};
    double totalSeconds {};
    // How much of its fades lies before it and past it (seconds): cut there.
    double fadeInBefore {};
    double fadeOutAfter {};
    // Its clip's edges in the song, faded too (with no fade: left aside).
    double edgeStart {};
    double edgeEnd {};
    double edgeFadeIn {};
    double edgeFadeOut {};
};

// A launcher scene of a track: its sounds and where it plays and loops.
struct PreparedLauncherScene {
    int scene {};
    std::vector<PreparedArrangementRegion> regions;
    double durationSeconds {};
    double playStartSeconds {};
    double playEndSeconds {};
    double loopStartSeconds {};
    double loopEndSeconds {};
    bool looping { true };
};

// What an audio track plays: its arrangement, or one of its launcher scenes.
// Both are plans made by the control thread and handed whole to the audio
// thread. Times are kept in seconds and laid out in frames of the output's
// rate. A sound an edit leaves as it was keeps its deck from one plan to the
// next (its file open, what is read ahead of it), and a new one is read
// before its plan is handed over: an edit made while playing is not heard.
class ClipAudioSource final : public cydaw::audio::PositionableAudioSource {
public:
    using Opener = std::function<std::unique_ptr<cydaw::audio::AudioFormatReader>(const cydaw::base::File&)>;

    // `channels`: its track's format, every deck's.
    ClipAudioSource(cydaw::audio::ReadAheadScheduler& readAheadThread, Opener open, const int channels = 2)
        : readAheadThread_(readAheadThread), open_(std::move(open)),
          channels_(cydaw::engine::clampTrackChannels(channels)), offline_(OfflineRender::current)
    {
        arrangement_.store(std::make_shared<const Plan>());
        scenes_.store(std::make_shared<const Scenes>());
    }

    void setGate(const cydaw::audio::TransportGate* const gate) noexcept { gate_ = gate; }

    // ---- The control thread ----
    // `playing`: the track plays, what the new plan sounds now is read first.
    void setArrangement(std::vector<PreparedArrangementRegion> regions, const bool playing)
    {
        const std::lock_guard lock(planLock_);
        auto next = std::make_shared<Plan>();
        const auto current = arrangement_.current();
        next->regions = makeRegions(std::move(regions), current->regions);
        next->layOut(rate_);
        if (playing && activeLauncherScene() < 0)
            await(readyAt(*next, nextReadPosition_.load(std::memory_order_acquire)), 80);
        contentSeconds_.store(next->contentSeconds(), std::memory_order_release);
        publish(arrangement_, std::move(next));
    }

    // Every scene at once.
    void setScenes(std::vector<PreparedLauncherScene> scenes, const bool playing)
    {
        const std::lock_guard lock(planLock_);
        const auto current = scenes_.current();
        auto next = std::make_shared<Scenes>();
        for (auto& scene : scenes) {
            if (scene.scene < 0 || scene.scene >= AudioTrackController::maximumLauncherScenes)
                continue;
            const auto& before = (*current)[static_cast<std::size_t>(scene.scene)];
            auto plan = std::make_shared<Plan>();
            plan->regions = makeRegions(std::move(scene.regions), before != nullptr ? before->regions : std::vector<Region> {});
            plan->launcher = true;
            plan->durationSeconds = cydaw::base::limit(0.001, 86'400.0, scene.durationSeconds);
            plan->playStartSeconds = scene.playStartSeconds;
            plan->playEndSeconds = scene.playEndSeconds;
            plan->loopStartSeconds = scene.loopStartSeconds;
            plan->loopEndSeconds = scene.loopEndSeconds;
            plan->looping = scene.looping;
            plan->layOut(rate_);
            // Ready to be launched at any time.
            for (const auto& region : plan->regions)
                if (region.start <= plan->playStart && region.end() > plan->playStart)
                    region.deck->cue(jumpCue, plan->playStart - region.start);
            if (playing && activeLauncherScene() == scene.scene)
                await(readyAt(*plan, nextReadPosition_.load(std::memory_order_acquire)), 80);
            (*next)[static_cast<std::size_t>(scene.scene)] = std::move(plan);
        }
        publish(scenes_, std::move(next));
    }

    // Playback is about to go there: what sounds there is read first. What
    // to wait for (nothing once it is ready).
    [[nodiscard]] std::function<bool()> aboutToPlay(const double seconds)
    {
        if (offline_)
            return {};
        const std::lock_guard lock(planLock_);
        return readyAt(*arrangement_.current(), secondsToFrames(seconds, rate_));
    }

    // The same for a scene about to be launched.
    [[nodiscard]] std::function<bool()> aboutToLaunch(const int scene, const double localStartSeconds)
    {
        if (offline_ || scene < 0 || scene >= AudioTrackController::maximumLauncherScenes)
            return {};
        const std::lock_guard lock(planLock_);
        const auto& plan = (*scenes_.current())[static_cast<std::size_t>(scene)];
        return plan != nullptr ? readyAt(*plan, plan->startFrom(localStartSeconds, rate_)) : std::function<bool()> {};
    }

    [[nodiscard]] int channelCount() const noexcept { return channels_; }
    [[nodiscard]] double arrangementLengthSeconds() const noexcept { return contentSeconds_.load(std::memory_order_acquire); }

    void setTransportRange(const double sessionLengthSeconds,
                           const double loopStartSeconds,
                           const double loopEndSeconds) noexcept
    {
        const std::lock_guard lock(planLock_);
        sessionSeconds_ = std::max(0.0, sessionLengthSeconds);
        loopStartSeconds_ = std::max(0.0, loopStartSeconds);
        loopEndSeconds_ = std::max(loopStartSeconds_, loopEndSeconds);
        layOutRange();
    }

    // `dueFrame`: when, on the session's clock (negative: at once, as soon
    // as it is ready). `localStartSeconds`: from where in the clip (0: where
    // it starts).
    void scheduleLauncherClip(const int sceneIndex, const std::int64_t dueFrame, const double localStartSeconds = 0.0)
    {
        {
            const std::lock_guard lock(planLock_);
            const auto scenes = scenes_.current();
            if (sceneIndex >= 0 && sceneIndex < AudioTrackController::maximumLauncherScenes)
                if (const auto& plan = (*scenes)[static_cast<std::size_t>(sceneIndex)]; plan != nullptr) {
                    const auto start = plan->startFrom(localStartSeconds, rate_);
                    for (const auto& region : plan->regions) {
                        region.deck->setAwake(true);
                        if (region.start <= start && region.end() > start)
                            region.deck->cue(jumpCue, start - region.start);
                    }
                }
        }
        give({ .kind = Order::Kind::launch, .scene = sceneIndex, .dueFrame = dueFrame, .startSeconds = localStartSeconds });
    }

    void scheduleLauncherStop(const std::int64_t dueFrame) { give({ .kind = Order::Kind::stop, .scene = -2, .dueFrame = dueFrame }); }

    // Back to the arrangement. Given with a stop or a new position.
    void clearLauncherClip()
    {
        if (activeLauncherScene() >= 0 || pendingLauncherScene() != -1 || silent_.load(std::memory_order_acquire))
            give({ .kind = Order::Kind::clear });
    }

    // ---- Any thread ----
    [[nodiscard]] int activeLauncherScene() const noexcept
    {
        return askedKind_.load(std::memory_order_acquire) == Order::Kind::clear && pending() ? -1
                                                                                            : activeScene_.load(std::memory_order_acquire);
    }
    // The scene waiting to be launched; -2: a stop waits; -1: nothing.
    [[nodiscard]] int pendingLauncherScene() const noexcept
    {
        return pending() && askedKind_.load(std::memory_order_acquire) != Order::Kind::clear ? askedScene_.load(std::memory_order_acquire) : -1;
    }
    [[nodiscard]] float launcherProgress() const noexcept
    {
        if (activeLauncherScene() < 0)
            return 0.0f;
        const auto duration = std::max<std::int64_t>(1, activeDuration_.load(std::memory_order_acquire));
        return cydaw::base::limit(0.0f, 1.0f,
                                  static_cast<float>(nextReadPosition_.load(std::memory_order_acquire)) / static_cast<float>(duration));
    }
    [[nodiscard]] double launcherPositionSeconds() const noexcept
    {
        return activeLauncherScene() >= 0 ? static_cast<double>(nextReadPosition_.load(std::memory_order_acquire))
                                                / publishedRate_.load(std::memory_order_acquire)
                                          : 0.0;
    }
    void setArrangementPlaybackEnabled(const bool enabled) noexcept
    {
        arrangementPlaybackEnabled_.store(enabled, std::memory_order_release);
    }

    // ---- The device's: no block is being rendered (the transport sees to it) ----
    void prepareToPlay(const int samplesPerBlockExpected, const double outputSampleRate) override
    {
        const std::lock_guard lock(planLock_);
        blockSize_ = std::max(1, samplesPerBlockExpected);
        const auto rate = outputSampleRate > 0.0 ? outputSampleRate : 48'000.0;
        const auto otherRate = rate != rate_;
        // Where a launcher clip is, on the new rate.
        if (otherRate)
            nextReadPosition_.store(std::llround(static_cast<double>(nextReadPosition_.load()) * rate / rate_));
        rate_ = rate;
        publishedRate_.store(rate, std::memory_order_release);
        dueAt(rate);
        prepared_ = true;
        scratch_.setSize(channels_, blockSize_, false, false, true);
        gains_.resize(static_cast<std::size_t>(blockSize_));
        const auto prepare = [this](const Plan& plan) {
            for (const auto& region : plan.regions)
                region.deck->prepare(blockSize_, rate_);
        };
        auto arrangement = std::make_shared<Plan>(*arrangement_.current());
        prepare(*arrangement);
        arrangement->layOut(rate_);
        arrangement_.store(std::move(arrangement));
        auto scenes = std::make_shared<Scenes>();
        const auto current = scenes_.current();
        for (std::size_t scene = 0; scene < scenes->size(); ++scene)
            if (const auto& plan = (*current)[scene]; plan != nullptr) {
                auto next = std::make_shared<Plan>(*plan);
                prepare(*next);
                next->layOut(rate_);
                (*scenes)[scene] = std::move(next);
            }
        scenes_.store(std::move(scenes));
        layOutRange();
        untilTended_ = 0;
    }

    void releaseResources() override
    {
        const std::lock_guard lock(planLock_);
        prepared_ = false;
        for (const auto& region : arrangement_.current()->regions)
            region.deck->release();
        for (const auto& plan : *scenes_.current())
            if (plan != nullptr)
                for (const auto& region : plan->regions)
                    region.deck->release();
        scratch_.setSize(0, 0);
    }

    // ---- The audio thread ----
    void takeOrders() override
    {
        if (const auto order = order_.read(); order != nullptr && order->number != taken_
                                              && (gate_ == nullptr || gate_->admits(order->serial))) {
            taken_ = order->number;
            due_ = *order.get();
            dueAt(publishedRate_.load(std::memory_order_relaxed));
            waited_ = 0;
            // Back to the arrangement: at once, a stop or a jump comes with it.
            if (due_.kind == Order::Kind::clear)
                play(State::arrangement, -1, nextReadPosition_.load(std::memory_order_relaxed));
        }
        sounding_ = std::exchange(rendered_, false);
        if (!offline_ && --untilTended_ < 0) {
            untilTended_ = 8;
            if (const auto plan = arrangement_.read(); plan != nullptr && state_ == State::arrangement)
                tend(*plan, nextReadPosition_.load(std::memory_order_relaxed));
        }
    }

    void getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& output) override
    {
        output.clearActiveBufferRegion();
        jump_ = {};
        if (output.buffer == nullptr || output.numSamples <= 0)
            return;
        const auto arrangement = arrangement_.read();
        const auto scenes = scenes_.read();
        const auto audible = arrangementPlaybackEnabled_.load(std::memory_order_acquire);
        // (Only what was heard goes out: not where a stopped song waits.)
        const auto sounded = std::exchange(sounding_, true);
        rendered_ = true;
        // The arrangement silenced (the launcher takes over): it goes out over
        // a few frames.
        if (std::exchange(wasAudible_, audible) && !audible && state_ == State::arrangement && sounded)
            fadeOut(*arrangement, *scenes, true, output, 0);
        for (int done = 0; done < output.numSamples;) {
            auto count = output.numSamples - done;
            if (due_.kind != Order::Kind::none) {
                const auto wait = due_.dueFrame < 0 || gate_ == nullptr
                                      ? std::int64_t {}
                                      : std::max<std::int64_t>(0, due_.dueFrame - (gate_->clockFrame() + done));
                if (wait == 0) {
                    if (ready(*scenes)) {
                        if (sounded || done > 0)
                            fadeOut(*arrangement, *scenes, audible, output, done);
                        obey(*scenes, due_.dueFrame < 0 || gate_ == nullptr ? 0 : gate_->clockFrame() + done - due_.dueFrame);
                        jump_ = { done, nextReadPosition_.load(std::memory_order_relaxed) };
                    } else {
                        waited_ += count;
                    }
                } else {
                    count = static_cast<int>(std::min<std::int64_t>(count, wait));
                }
            }
            render(*arrangement, *scenes, audible, output, done, count, {});
            done += count;
        }
    }

    void setNextReadPosition(const std::int64_t position) override
    {
        const auto at = std::max<std::int64_t>(0, position);
        nextReadPosition_.store(at, std::memory_order_release);
        if (state_ == State::launcher) {
            if (const auto scenes = scenes_.read(); scenes != nullptr)
                if (const auto& plan = (*scenes)[static_cast<std::size_t>(scene_)]; plan != nullptr)
                    place(*plan, at, plan->loop());
        } else if (const auto plan = arrangement_.read(); plan != nullptr) {
            place(*plan, at, loop());
        }
    }
    [[nodiscard]] std::int64_t getNextReadPosition() const override
    {
        return nextReadPosition_.load(std::memory_order_acquire);
    }
    // The launcher has no end: a clip that comes to its own leaves silence.
    [[nodiscard]] std::int64_t getTotalLength() const override
    {
        return state_ == State::arrangement && arrangementPlaybackEnabled_.load(std::memory_order_acquire)
                   ? sessionFrames_.load(std::memory_order_acquire)
                   : std::numeric_limits<std::int64_t>::max() / 4;
    }
    [[nodiscard]] bool isLooping() const override
    {
        return state_ == State::arrangement && loop().on;
    }
    void setLooping(const bool shouldLoop) override { looping_.store(shouldLoop, std::memory_order_release); }
    [[nodiscard]] Jump lastJump() const override { return jump_; }

private:
    static constexpr int loopCue = 0;
    static constexpr int jumpCue = 1;
    static constexpr int fadeFrames = 128;

    [[nodiscard]] static std::int64_t secondsToFrames(const double seconds, const double rate) noexcept
    {
        return static_cast<std::int64_t>(std::llround(std::max(0.0, seconds) * rate));
    }

    // One sound of a file, read ahead of what plays.
    struct Deck {
        // What it reads: another plan asking for the same takes this deck.
        struct Reading {
            AudioTrackController::SourceFacts source;
            double offsetSeconds {};
            double sourceDurationSeconds {};
            double durationSeconds {};
            AudioTrackController::StretchMode mode {};
            double pitch {};
            std::shared_ptr<const std::vector<float>> curve;
            double turnSeconds {};

            [[nodiscard]] bool same(const Reading& other) const
            {
                // (The file last: comparing paths is slow, and each sound of a
                // clip cut in hundreds is looked for among all of them.)
                return offsetSeconds == other.offsetSeconds
                       && sourceDurationSeconds == other.sourceDurationSeconds && durationSeconds == other.durationSeconds
                       && mode == other.mode && pitch == other.pitch && turnSeconds == other.turnSeconds
                       && (curve == other.curve || (curve != nullptr && other.curve != nullptr && *curve == *other.curve))
                       && source == other.source;
            }
        };

        Deck(Reading what, const Opener& open, cydaw::audio::ReadAheadScheduler& thread, const int channels, const bool offline)
            : reading(std::move(what)),
              segment([open, file = reading.source.file] { return open(file); }, reading.source)
        {
            segment.configureSeconds(reading.offsetSeconds, reading.sourceDurationSeconds, reading.durationSeconds, reading.mode,
                                     reading.pitch, reading.curve);
            segment.setTurn(reading.turnSeconds);
            if (offline)
                return;
            buffer = std::make_unique<cydaw::audio::BufferingAudioSource>(&segment, thread, false, 32'768, channels, false);
            buffer->setAwake(false);
        }

        [[nodiscard]] cydaw::audio::PositionableAudioSource& source() noexcept
        {
            return buffer ? static_cast<cydaw::audio::PositionableAudioSource&>(*buffer) : segment;
        }
        void prepare(const int blockSize, const double rate)
        {
            source().prepareToPlay(blockSize, rate);
            prepared = true;
        }
        void release()
        {
            if (std::exchange(prepared, false))
                source().releaseResources();
        }
        void cue(const int slot, const std::int64_t at) noexcept
        {
            if (buffer)
                buffer->setCue(slot, at);
        }
        void setAwake(const bool awake) noexcept
        {
            if (buffer)
                buffer->setAwake(awake);
        }
        [[nodiscard]] bool holds(const std::int64_t at, const int frames) const noexcept { return !buffer || buffer->holds(at, frames); }

        const Reading reading;
        SegmentReaderSource segment;
        std::unique_ptr<cydaw::audio::BufferingAudioSource> buffer;
        bool prepared {}; // the control thread's
    };

    struct Region {
        std::shared_ptr<const AudioTrackController::AudioClip> clip;
        std::shared_ptr<Deck> deck;
        double startSeconds {};
        float gain { 1.0f };
        std::int64_t start {};
        std::int64_t duration { 1 };
        std::int64_t fadeIn {};
        std::int64_t fadeOut {};
        // Of a clip that loops: heard again every turn, `total` frames in
        // all. Its deck is read straight on: it goes round by itself.
        double turnSeconds {};
        double totalSeconds {};
        TurnFrames turns;
        std::int64_t total {};
        // Its fades' part cut away before it, after it.
        double fadeInBeforeSeconds {};
        double fadeOutAfterSeconds {};
        std::int64_t fadeInBefore {};
        std::int64_t fadeOutAfter {};
        // Its clip's edges and their fades (none: 0).
        double edgeStartSeconds {};
        double edgeEndSeconds {};
        double edgeFadeInSeconds {};
        double edgeFadeOutSeconds {};
        std::int64_t edgeStart {};
        std::int64_t edgeEnd {};
        std::int64_t edgeFadeIn {};
        std::int64_t edgeFadeOut {};

        [[nodiscard]] bool goesRound() const noexcept { return turns.length >= 1.0; }
        [[nodiscard]] std::int64_t end() const noexcept { return start + (goesRound() ? total : duration); }
    };

    struct Plan {
        std::vector<Region> regions; // by their start
        bool launcher {};
        // A launcher scene's.
        double durationSeconds {};
        double playStartSeconds {};
        double playEndSeconds {};
        double loopStartSeconds {};
        double loopEndSeconds {};
        bool looping {};
        std::int64_t duration { 1 };
        std::int64_t playStart {};
        std::int64_t playEnd { 1 };
        std::int64_t loopStart {};
        std::int64_t loopEnd { 1 };

        void layOut(const double rate)
        {
            for (auto& region : regions) {
                region.start = secondsToFrames(region.startSeconds, rate);
                region.duration = std::max<std::int64_t>(1, secondsToFrames(region.clip->durationSeconds, rate));
                region.fadeInBefore = secondsToFrames(region.fadeInBeforeSeconds, rate);
                region.fadeOutAfter = secondsToFrames(region.fadeOutAfterSeconds, rate);
                region.fadeIn = std::min(region.duration + region.fadeInBefore, secondsToFrames(region.clip->fadeInSeconds, rate));
                region.fadeOut = std::min(region.duration + region.fadeOutAfter, secondsToFrames(region.clip->fadeOutSeconds, rate));
                region.turns.length = region.turnSeconds * rate;
                region.total = std::max<std::int64_t>(1, secondsToFrames(region.totalSeconds, rate));
                region.edgeStart = secondsToFrames(region.edgeStartSeconds, rate);
                region.edgeEnd = secondsToFrames(region.edgeEndSeconds, rate);
                region.edgeFadeIn = secondsToFrames(region.edgeFadeInSeconds, rate);
                region.edgeFadeOut = secondsToFrames(region.edgeFadeOutSeconds, rate);
            }
            std::stable_sort(regions.begin(), regions.end(), [](const Region& a, const Region& b) { return a.start < b.start; });
            if (!launcher)
                return;
            duration = std::max<std::int64_t>(1, secondsToFrames(durationSeconds, rate));
            playStart = cydaw::base::limit<std::int64_t>(0, duration - 1, secondsToFrames(playStartSeconds, rate));
            playEnd = cydaw::base::limit<std::int64_t>(playStart + 1, duration, secondsToFrames(playEndSeconds, rate));
            loopStart = cydaw::base::limit<std::int64_t>(playStart, playEnd - 1, secondsToFrames(loopStartSeconds, rate));
            loopEnd = cydaw::base::limit<std::int64_t>(loopStart + 1, playEnd, secondsToFrames(loopEndSeconds, rate));
        }
        [[nodiscard]] double contentSeconds() const noexcept
        {
            auto seconds = 0.0;
            for (const auto& region : regions)
                seconds = std::max(seconds, region.startSeconds + (region.turnSeconds > 0.0 ? region.totalSeconds : region.clip->durationSeconds));
            return seconds;
        }
        [[nodiscard]] std::int64_t startFrom(const double localSeconds, const double rate) const noexcept
        {
            const auto asked = secondsToFrames(localSeconds, rate);
            return asked <= 0 ? playStart : cydaw::base::limit(playStart, std::max(playStart, playEnd - 1), asked);
        }
        [[nodiscard]] cydaw::audio::LoopFrames loop() const noexcept { return { looping, loopStart, loopEnd }; }
    };
    using Scenes = std::array<std::shared_ptr<const Plan>, AudioTrackController::maximumLauncherScenes>;

    struct Order {
        enum class Kind { none, launch, stop, clear };
        Kind kind { Kind::none };
        int scene { -1 };
        std::int64_t dueFrame { -1 };
        double rate {}; // the clock's, when that was said
        double startSeconds {};
        std::uint64_t number {};
        std::uint64_t serial {};
    };
    enum class State { arrangement, launcher, silent };
    // A level along what is rendered.
    struct Fade {
        float from { 1.0f };
        float to { 1.0f };
        [[nodiscard]] bool flat() const noexcept { return from == 1.0f && to == 1.0f; }
    };

    // ---- The control thread's, under planLock_ ----
    [[nodiscard]] std::vector<Region> makeRegions(std::vector<PreparedArrangementRegion> prepared, const std::vector<Region>& before)
    {
        std::vector<char> taken(before.size(), 0);
        std::vector<Region> regions;
        regions.reserve(prepared.size());
        for (auto& part : prepared) {
            auto& clip = part.clip;
            const auto& source = part.source;
            if (source.frames <= 0 || source.rate <= 0.0)
                continue;
            const auto length = source.seconds();
            const auto minimum = 1.0 / source.rate;
            clip.startSeconds = std::max(0.0, clip.startSeconds);
            clip.sourceOffsetSeconds = cydaw::base::limit(0.0, std::max(0.0, length - minimum), clip.sourceOffsetSeconds);
            clip.sourceDurationSeconds = cydaw::base::limit(
                minimum, std::max(minimum, length - clip.sourceOffsetSeconds),
                clip.sourceDurationSeconds > 0.0 ? clip.sourceDurationSeconds : clip.durationSeconds);
            clip.durationSeconds = cydaw::base::limit(0.001, 86'400.0, clip.durationSeconds);
            clip.fadeInSeconds = cydaw::base::limit(0.0, clip.durationSeconds, clip.fadeInSeconds);
            clip.fadeOutSeconds = cydaw::base::limit(0.0, clip.durationSeconds, clip.fadeOutSeconds);
            clip.sourceLengthSeconds = length;
            typename Deck::Reading reading { source, clip.sourceOffsetSeconds, clip.sourceDurationSeconds, clip.durationSeconds,
                                             clip.stretchMode, clip.pitchSemitones, soundPitchCurve(clip, clip.durationSeconds),
                                             part.turnSeconds };
            Region region;
            region.turnSeconds = part.turnSeconds;
            region.totalSeconds = part.totalSeconds;
            region.fadeInBeforeSeconds = part.fadeInBefore;
            region.fadeOutAfterSeconds = part.fadeOutAfter;
            region.edgeStartSeconds = part.edgeStart;
            region.edgeEndSeconds = part.edgeEnd;
            region.edgeFadeInSeconds = part.edgeFadeIn;
            region.edgeFadeOutSeconds = part.edgeFadeOut;
            for (std::size_t index = 0; index < before.size() && region.deck == nullptr; ++index)
                if (taken[index] == 0 && before[index].deck->reading.same(reading)) {
                    region.deck = before[index].deck;
                    taken[index] = 1;
                }
            if (region.deck == nullptr) {
                region.deck = std::make_shared<Deck>(std::move(reading), open_, readAheadThread_, channels_, offline_);
                if (prepared_)
                    region.deck->prepare(blockSize_, rate_);
            }
            region.startSeconds = clip.startSeconds;
            region.gain = cydaw::audio::Decibels::decibelsToGain(clip.eventGainDb, -60.0f);
            // What only the editor needs is not kept with what plays.
            clip.takes.clear();
            clip.versions.clear();
            clip.events.clear();
            region.clip = std::make_shared<const AudioTrackController::AudioClip>(std::move(clip));
            regions.push_back(std::move(region));
        }
        return regions;
    }

    // What sounds at `at` (and begins just after) asked for; whether it has
    // come.
    [[nodiscard]] std::function<bool()> readyAt(const Plan& plan, const std::int64_t at) const
    {
        std::vector<std::pair<std::shared_ptr<Deck>, std::int64_t>> wanted;
        if (!offline_ && prepared_)
            for (const auto& region : plan.regions) {
                if (region.start > at + blockSize_)
                    break;
                if (region.end() <= at)
                    continue;
                const auto from = std::max<std::int64_t>(0, at - region.start);
                region.deck->setAwake(true);
                region.deck->cue(jumpCue, from);
                wanted.emplace_back(region.deck, from);
            }
        if (wanted.empty())
            return {};
        return [wanted = std::move(wanted), frames = std::max(1'024, blockSize_ * 2)] {
            return std::ranges::all_of(wanted, [frames](const auto& deck) { return deck.first->holds(deck.second, frames); });
        };
    }
    static void await(const std::function<bool()>& ready, const int milliseconds)
    {
        if (!ready)
            return;
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
        while (!ready() && std::chrono::steady_clock::now() < end)
            cydaw::base::Thread::sleep(1);
    }
    // The one before is let go of here (its decks close their files), once
    // the block that reads it is over.
    template <typename Published>
    static void publish(cydaw::realtime::RtPublisher<Published>& publisher, std::type_identity_t<std::shared_ptr<const Published>> next)
    {
        publisher.store(std::move(next));
        for (int tries = 0; tries < 50 && publisher.retiredCountApprox() != 0; ++tries) {
            cydaw::base::Thread::sleep(1);
            publisher.collect();
        }
    }
    void layOutRange() noexcept
    {
        const auto session = std::max<std::int64_t>(1, secondsToFrames(sessionSeconds_, rate_));
        const auto start = cydaw::base::limit<std::int64_t>(0, session - 1, secondsToFrames(loopStartSeconds_, rate_));
        sessionFrames_.store(session, std::memory_order_release);
        loopStart_.store(start, std::memory_order_release);
        loopEnd_.store(cydaw::base::limit<std::int64_t>(start + 1, session, secondsToFrames(loopEndSeconds_, rate_)),
                       std::memory_order_release);
    }
    void give(Order order)
    {
        order.number = asked_.load(std::memory_order_relaxed) + 1;
        order.serial = gate_ != nullptr ? gate_->serial() : 0;
        order.rate = publishedRate_.load(std::memory_order_acquire);
        askedScene_.store(order.scene, std::memory_order_relaxed);
        askedKind_.store(order.kind, std::memory_order_release);
        order_.store(std::make_shared<const Order>(order));
        asked_.store(order.number, std::memory_order_release);
    }
    [[nodiscard]] bool pending() const noexcept
    {
        return obeyed_.load(std::memory_order_acquire) != asked_.load(std::memory_order_acquire);
    }

    // ---- The audio thread's ----
    // The song's, which every track shares; its own when it plays alone.
    [[nodiscard]] cydaw::audio::LoopFrames loop() const noexcept
    {
        if (gate_ != nullptr)
            return gate_->loop(publishedRate_.load(std::memory_order_relaxed));
        const auto start = loopStart_.load(std::memory_order_relaxed);
        return { looping_.load(std::memory_order_relaxed), start,
                 std::max(start + 1, loopEnd_.load(std::memory_order_relaxed)) };
    }
    // Every deck where it will next be needed: under the playhead, at the
    // start of what comes; of what is behind, where the loop comes back.
    static void place(const Plan& plan, const std::int64_t at, const cydaw::audio::LoopFrames& loop) noexcept
    {
        for (const auto& region : plan.regions) {
            const auto from = at < region.end() ? at : loop.on ? loop.start : std::int64_t {};
            region.deck->source().setNextReadPosition(from < region.end() ? std::max<std::int64_t>(0, from - region.start) : 0);
        }
    }
    // What is near is read ahead, and where the loop comes back; the rest
    // gives its memory back.
    void tend(const Plan& plan, const std::int64_t at) noexcept
    {
        const auto rate = static_cast<std::int64_t>(publishedRate_.load(std::memory_order_relaxed));
        const auto ahead = 4 * rate;
        const auto back = loop();
        for (const auto& region : plan.regions) {
            const auto near = region.start < at + ahead && region.end() > at - rate / 2;
            const auto comesBack = back.on && region.start < back.start + ahead && region.end() > back.start;
            region.deck->setAwake(near || (comesBack && at >= back.start && at > back.end - ahead));
            region.deck->cue(loopCue, comesBack ? std::max<std::int64_t>(0, back.start - region.start) : -1);
        }
    }
    void play(const State state, const int scene, const std::int64_t at) noexcept
    {
        state_ = state;
        scene_ = scene;
        nextReadPosition_.store(at, std::memory_order_release);
        activeScene_.store(scene, std::memory_order_release);
        silent_.store(state == State::silent, std::memory_order_release);
        obeyed_.store(taken_, std::memory_order_release);
        due_ = {};
    }
    // The session's clock counts the card's frames: with another card's, what
    // waits is due at another frame.
    void dueAt(const double rate) noexcept
    {
        if (due_.dueFrame >= 0 && due_.rate > 0.0 && rate > 0.0 && due_.rate != rate)
            due_.dueFrame = std::llround(static_cast<double>(due_.dueFrame) * rate / due_.rate);
        due_.rate = rate;
    }
    // Whether what is due can start: at once when it has its time (what is
    // missing of it is silent, the rest in time), as soon as it has been read
    // otherwise.
    [[nodiscard]] bool ready(const Scenes& scenes) const noexcept
    {
        if (due_.kind != Order::Kind::launch || due_.dueFrame >= 0)
            return true;
        const auto rate = publishedRate_.load(std::memory_order_relaxed);
        const auto& plan = scenes[static_cast<std::size_t>(due_.scene)];
        if (plan == nullptr || waited_ > static_cast<std::int64_t>(rate / 4.0))
            return true;
        const auto start = plan->startFrom(due_.startSeconds, rate);
        for (const auto& region : plan->regions)
            if (region.start <= start && region.end() > start
                && !region.deck->holds(start - region.start, std::max(1, scratch_.getNumSamples())))
                return false;
        return true;
    }
    // `late`: since when it should have started. It is then where it would
    // have been, in time with the rest.
    void obey(const Scenes& scenes, const std::int64_t late) noexcept
    {
        const auto order = due_;
        const auto* plan = order.kind == Order::Kind::launch ? scenes[static_cast<std::size_t>(order.scene)].get() : nullptr;
        if (plan == nullptr) {
            play(State::silent, -1, nextReadPosition_.load(std::memory_order_relaxed));
            return;
        }
        const auto start = plan->loop().wrapped(
            plan->startFrom(order.startSeconds, publishedRate_.load(std::memory_order_relaxed)) + std::max<std::int64_t>(0, late));
        activeDuration_.store(plan->duration, std::memory_order_release);
        place(*plan, start, plan->loop());
        for (const auto& region : plan->regions)
            region.deck->cue(loopCue, plan->looping && region.end() > plan->loopStart && region.start < plan->loopEnd
                                          ? std::max<std::int64_t>(0, plan->loopStart - region.start)
                                          : -1);
        play(State::launcher, order.scene, start);
    }

    // What sounds now gone over a few frames, under what takes its place.
    void fadeOut(const Plan& arrangement, const Scenes& scenes, const bool audible, const cydaw::audio::AudioSourceChannelInfo& output,
                 const int offset) noexcept
    {
        const auto at = nextReadPosition_.load(std::memory_order_relaxed);
        const auto state = state_;
        const auto scene = scene_;
        const auto due = due_;
        render(arrangement, scenes, audible, output, offset, std::min(fadeFrames, output.numSamples - offset), { 1.0f, 0.0f });
        state_ = state;
        scene_ = scene;
        due_ = due;
        nextReadPosition_.store(at, std::memory_order_relaxed);
        jump_ = {};
    }

    void render(const Plan& arrangement, const Scenes& scenes, const bool audible, const cydaw::audio::AudioSourceChannelInfo& output,
                const int offset, const int count, const Fade fade) noexcept
    {
        const Plan* plan = &arrangement;
        auto repeats = loop();
        auto from = std::int64_t {};
        auto to = sessionFrames_.load(std::memory_order_relaxed);
        if (state_ == State::launcher) {
            plan = scenes[static_cast<std::size_t>(scene_)].get();
            if (plan == nullptr) {
                // Taken out of the launcher while it played. (What was asked
                // for since still comes when it is due.)
                state_ = State::silent;
                scene_ = -1;
                activeScene_.store(-1, std::memory_order_release);
                silent_.store(true, std::memory_order_release);
            } else {
                repeats = plan->loop();
                from = plan->playStart;
                to = plan->playEnd;
            }
        }
        auto position = nextReadPosition_.load(std::memory_order_relaxed);
        if (state_ == State::silent || (state_ == State::arrangement && !audible)) {
            nextReadPosition_.store(position + count, std::memory_order_relaxed);
            return;
        }
        position = std::max(position, from);
        const auto room = std::min(scratch_.getNumSamples(), static_cast<int>(gains_.size()));
        for (int done = 0; done < count;) {
            if (repeats.on && position >= repeats.end) {
                position = repeats.wrapped(position);
                jump_ = { offset + done, position };
                place(*plan, position, repeats);
            }
            const auto left = (repeats.on ? repeats.end : to) - position;
            if (left <= 0) {
                position += count - done;
                break;
            }
            const auto run = static_cast<int>(std::min<std::int64_t>({ count - done, left, std::max(1, room) }));
            if (room > 0) {
                const auto levelAt = [&](const int frame) {
                    return fade.from + (fade.to - fade.from) * static_cast<float>(frame) / static_cast<float>(count);
                };
                mix(*plan, position, run, output, offset + done, fade.flat() ? fade : Fade { levelAt(done), levelAt(done + run) });
            }
            done += run;
            position += run;
        }
        if (repeats.on && position >= repeats.end) {
            position = repeats.wrapped(position);
            jump_ = { offset + count, position };
            place(*plan, position, repeats);
        }
        nextReadPosition_.store(position, std::memory_order_relaxed);
        // A clip that plays once is over.
        if (state_ == State::launcher && !repeats.on && position >= to) {
            state_ = State::silent;
            scene_ = -1;
            activeScene_.store(-1, std::memory_order_release);
            silent_.store(true, std::memory_order_release);
        }
    }

    void mix(const Plan& plan, const std::int64_t at, const int count, const cydaw::audio::AudioSourceChannelInfo& output, const int offset,
             const Fade fade) noexcept
    {
        const auto channels = std::min(output.buffer->getNumChannels(), scratch_.getNumChannels());
        const auto rate = publishedRate_.load(std::memory_order_relaxed);
        for (const auto& region : plan.regions) {
            if (region.start >= at + count)
                break;
            const auto first = std::max(at, region.start);
            const auto frames = static_cast<int>(std::min(at + count, region.end()) - first);
            if (frames <= 0)
                continue;
            const auto relative = first - region.start;
            auto& source = region.deck->source();
            if (source.getNextReadPosition() != relative)
                source.setNextReadPosition(relative);
            scratch_.clear(0, frames);
            source.getNextAudioBlock({ &scratch_, 0, frames });
            if (region.goesRound()) {
                // Each turn of its clip's loop with what is the sound's own.
                for (int done = 0; done < frames;) {
                    const auto turn = region.turns.at(relative + done);
                    const auto run = static_cast<int>(std::min<std::int64_t>(frames - done, region.turns.start(turn + 1) - relative - done));
                    shape(region, relative + done - region.turns.start(turn), done, run, channels, rate);
                    done += run;
                }
            } else {
                shape(region, relative, 0, frames, channels, rate);
            }
            if (region.edgeFadeIn > 0 || region.edgeFadeOut > 0)
                fadeEdges(region.edgeEnd - region.edgeStart, region.edgeFadeIn, 0, region.edgeFadeOut, 0, first - region.edgeStart, 0, frames,
                          channels);
            if (!fade.flat()) {
                const auto slope = (fade.to - fade.from) / static_cast<float>(count);
                const auto from = fade.from + slope * static_cast<float>(first - at);
                scratch_.applyGainRamp(0, frames, from, from + slope * static_cast<float>(frames));
            }
            for (int channel = 0; channel < channels; ++channel)
                output.buffer->addFrom(channel, output.startSample + offset + static_cast<int>(first - at), scratch_, channel, 0, frames);
        }
    }

    // A sound's own shape over frames of the scratch from `offset`, `relative`
    // where it is there: its fades, its gain, its clip's gain and its lanes.
    void shape(const Region& region, const std::int64_t relative, const int offset, const int frames, const int channels,
               const double rate) noexcept
    {
        fadeEdges(region.duration, region.fadeIn, region.fadeInBefore, region.fadeOut, region.fadeOutAfter, relative, offset, frames, channels);
        if (std::abs(region.gain - 1.0f) > 1.0e-6f)
            for (int channel = 0; channel < channels; ++channel)
                scratch_.applyGain(channel, offset, frames, region.gain);
        if (!region.clip->automation.empty()) {
            fillGains(gains_.data(), frames, [&](const int frame) {
                return automationValueAt(region.clip->automation, static_cast<double>(relative + frame) / rate);
            });
            for (int channel = 0; channel < channels; ++channel) {
                auto* const samples = scratch_.getWritePointer(channel, offset);
                for (int frame = 0; frame < frames; ++frame)
                    samples[frame] *= gains_[static_cast<std::size_t>(frame)];
            }
        }
        applySoundLanes(scratch_, channels, offset, frames, relative, rate, *region.clip);
    }

    // The fades of something `duration` long, on frames of the scratch from
    // `offset`, `relative` where it is there: only the frames within them.
    // `before`, `after`: how much of a fade was cut away with the sound.
    void fadeEdges(const std::int64_t duration, const std::int64_t fadeIn, const std::int64_t before, const std::int64_t fadeOut,
                   const std::int64_t after, const std::int64_t relative, const int offset, const int frames, const int channels) noexcept
    {
        const auto scale = [&](const std::int64_t from, const std::int64_t to, const auto& gainAt) {
            const auto first = static_cast<int>(std::clamp<std::int64_t>(from - relative, 0, frames));
            const auto last = static_cast<int>(std::clamp<std::int64_t>(to - relative, 0, frames));
            for (int frame = first; frame < last; ++frame) {
                const auto gain = cydaw::base::limit(0.0f, 1.0f, gainAt(relative + frame));
                for (int channel = 0; channel < channels; ++channel)
                    scratch_.getWritePointer(channel)[offset + frame] *= gain;
            }
        };
        if (fadeIn > before)
            scale(0, fadeIn - before, [&](const std::int64_t frame) {
                return static_cast<float>(before + frame) / static_cast<float>(std::max<std::int64_t>(1, fadeIn - 1));
            });
        if (fadeOut > after)
            scale(duration - (fadeOut - after), duration, [&](const std::int64_t frame) {
                return static_cast<float>(duration + after - 1 - frame) / static_cast<float>(std::max<std::int64_t>(1, fadeOut - 1));
            });
    }

    cydaw::audio::ReadAheadScheduler& readAheadThread_;
    const Opener open_;
    const int channels_ { 2 };
    // An offline render reads the files as it goes.
    const bool offline_ {};
    const cydaw::audio::TransportGate* gate_ {};

    // The control thread's.
    std::mutex planLock_;
    bool prepared_ {};
    int blockSize_ { 512 };
    double rate_ { 48'000.0 };
    double sessionSeconds_ {};
    double loopStartSeconds_ {};
    double loopEndSeconds_ {};

    // Shared.
    cydaw::realtime::RtPublisher<Plan> arrangement_;
    cydaw::realtime::RtPublisher<Scenes> scenes_;
    cydaw::realtime::RtPublisher<Order> order_;
    std::atomic<double> publishedRate_ { 48'000.0 };
    std::atomic<double> contentSeconds_ {};
    std::atomic<std::int64_t> sessionFrames_ { 1 };
    std::atomic<std::int64_t> loopStart_ {};
    std::atomic<std::int64_t> loopEnd_ { 1 };
    std::atomic<bool> looping_ {};
    std::atomic<bool> arrangementPlaybackEnabled_ { true };
    std::atomic<std::uint64_t> asked_ {};
    std::atomic<typename Order::Kind> askedKind_ { Order::Kind::none };
    std::atomic<int> askedScene_ { -1 };
    std::atomic<std::uint64_t> obeyed_ {};
    std::atomic<int> activeScene_ { -1 };
    std::atomic<bool> silent_ {};
    std::atomic<std::int64_t> activeDuration_ { 1 };
    std::atomic<std::int64_t> nextReadPosition_ {};

    // The audio thread's.
    State state_ { State::arrangement };
    int scene_ { -1 };
    Order due_;
    std::uint64_t taken_ {};
    std::int64_t waited_ {};
    int untilTended_ {};
    bool wasAudible_ { true };
    // Whether the last block, the one under way were heard.
    bool sounding_ {};
    bool rendered_ {};
    Jump jump_;
    cydaw::audio::SampleBuffer<float> scratch_;
    std::vector<float> gains_;
};

class GraphSynthSound final : public cydaw::audio::VoiceSound {
public:
    bool appliesToNote(int) override { return true; }
    bool appliesToChannel(int) override { return true; }
};

// A thin host: native voice allocation around the engine's PolyVoice,
// which is the same one the graph editor's preview plays.
// What the instrument's control cables put on its voices this block. Written
// and read on the audio thread only, before the voices render.
struct VoiceModulationState {
    // Lanes and cables together: an instrument's settings automated, its
    // filter and table moved by the graph.
    static constexpr std::size_t capacity = 32;
    std::size_t count {};
    std::array<cydaw::engine::PolyVoiceTarget, capacity> targets {};
    std::array<std::uint16_t, capacity> indices {};
    std::array<float, capacity> values {};
    // 0: the value is set; otherwise it modulates the voice's own by that much.
    std::array<float, capacity> depths {};
    // An instrument setting's knob: its range, its scale.
    std::array<float, capacity> minimums {};
    std::array<float, capacity> maximums {};
    std::array<bool, capacity> logarithmic {};
    // The plan as they leave it, made once for every voice; it shares the
    // plan's tables, so it lives only within the block's borrow (release()).
    cydaw::engine::PolySynthGraphPlan playing;

    [[nodiscard]] const cydaw::engine::PolySynthGraphPlan& apply(const cydaw::engine::PolySynthGraphPlan& plan) noexcept
    {
        playing = plan;
        for (std::size_t index = 0; index < count; ++index) {
            if (!std::isfinite(values[index]))
                continue;
            if (depths[index] != 0.0f)
                cydaw::engine::modulatePolyVoice(playing, targets[index], values[index], depths[index], indices[index],
                                                 minimums[index], maximums[index], logarithmic[index]);
            else
                cydaw::engine::applyPolyVoiceModulation(playing, targets[index], values[index], indices[index]);
        }
        return playing;
    }
    void release() noexcept
    {
        playing.wavetable = {};
        playing.soundModel = {};
        playing.sampler = {};
        playing.prismTables = {};
        playing.midiEffects = {};
    }
};

namespace {

// Which of an instrument's settings jump when they are set rather than
// glide: its choices, switches and whole numbers. Built once, off the audio
// thread (the engine asks when it is made).
struct GlideKinds {
    std::array<bool, cydaw::engine::prism::parameterCount> prism {};
    std::array<bool, cydaw::engine::kick::parameterCount> kick {};
    std::array<std::array<bool, cydaw::engine::synth::valueCapacity>, cydaw::engine::synth::modelCount> synth {};
    std::array<bool, cydaw::engine::drum::valueCount> drum {};
    std::array<bool, std::tuple_size_v<cydaw::engine::SamplerValues>> sampler {};
};

// One answer for each value: a setting added to an instrument has its own.
template <typename Values, typename Jumps>
inline constexpr bool oneForEach = std::tuple_size_v<std::remove_cvref_t<Values>> == std::tuple_size_v<std::remove_cvref_t<Jumps>>;

const GlideKinds& glideKinds()
{
    static const GlideKinds kinds = [] {
        namespace engine = cydaw::engine;
        GlideKinds made;
        for (int index = 0; index < engine::prism::parameterCount; ++index)
            made.prism[static_cast<std::size_t>(index)] = engine::prism::parameter(index).kind != engine::prism::Kind::continuous;
        for (int index = 0; index < engine::kick::parameterCount; ++index)
            made.kick[static_cast<std::size_t>(index)] = !engine::kick::parameter(index).choices.empty();
        for (auto& jumps : made.synth)
            jumps.fill(true);
        for (int model = 1; model < engine::synth::modelCount; ++model) {
            const auto which = static_cast<engine::synth::Model>(model);
            auto& jumps = made.synth[static_cast<std::size_t>(model)];
            const auto count = std::min(engine::synth::parameterCount(which), engine::synth::valueCapacity);
            for (int index = 0; index < count; ++index)
                jumps[static_cast<std::size_t>(index)] = engine::synth::parameter(which, index).kind != engine::synth::Kind::continuous;
        }
        made.drum.fill(true);
        const auto& drums = engine::drum::parameters();
        for (std::size_t index = 0; index < drums.size() && index < made.drum.size(); ++index)
            made.drum[index] = drums[index].kind != engine::drum::Kind::continuous;
        made.sampler.fill(true);
        for (const auto setting : { engine::SamplerSetting::transpose, engine::SamplerSetting::fine, engine::SamplerSetting::velocityDb,
                                    engine::SamplerSetting::velocityCrossfade, engine::SamplerSetting::width })
            made.sampler[static_cast<std::size_t>(setting)] = false;
        return made;
    }();
    return kinds;
}

// What a track's newest voice plays, from the audio thread to the
// interface: a sequence lock over atomics (the writer never waits, a reader
// tries again while a write is under way).
class VoiceLiveFeed final {
public:
    void write(const cydaw::engine::VoiceLive* live) noexcept
    {
        sequence_.fetch_add(1, std::memory_order_acq_rel);
        playing_.store(live != nullptr, std::memory_order_relaxed);
        if (live != nullptr) {
            for (std::size_t index = 0; index < live->values.size(); ++index)
                values_[index].store(live->values[index], std::memory_order_relaxed);
            for (std::size_t index = 0; index < live->lfos.size(); ++index) {
                lfos_[index].store(live->lfos[index], std::memory_order_relaxed);
                phases_[index].store(live->lfoPhases[index], std::memory_order_relaxed);
            }
            for (std::size_t index = 0; index < live->envelopes.size(); ++index)
                envelopes_[index].store(live->envelopes[index], std::memory_order_relaxed);
        }
        sequence_.fetch_add(1, std::memory_order_release);
    }
    // False when no voice plays.
    bool read(cydaw::engine::VoiceLive& out) const noexcept
    {
        for (int attempt = 0; attempt < 8; ++attempt) {
            const auto before = sequence_.load(std::memory_order_acquire);
            if ((before & 1u) != 0)
                continue;
            const auto playing = playing_.load(std::memory_order_relaxed);
            if (playing) {
                for (std::size_t index = 0; index < out.values.size(); ++index)
                    out.values[index] = values_[index].load(std::memory_order_relaxed);
                for (std::size_t index = 0; index < out.lfos.size(); ++index) {
                    out.lfos[index] = lfos_[index].load(std::memory_order_relaxed);
                    out.lfoPhases[index] = phases_[index].load(std::memory_order_relaxed);
                }
                for (std::size_t index = 0; index < out.envelopes.size(); ++index)
                    out.envelopes[index] = envelopes_[index].load(std::memory_order_relaxed);
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            if (sequence_.load(std::memory_order_relaxed) == before)
                return playing;
        }
        return false;
    }

private:
    std::atomic<std::uint32_t> sequence_ {};
    std::atomic<bool> playing_ {};
    std::array<std::atomic<float>, cydaw::engine::VoiceLive::valueCount> values_ {};
    std::array<std::atomic<float>, cydaw::engine::VoiceLive::lfoCount> lfos_ {};
    std::array<std::atomic<float>, cydaw::engine::VoiceLive::lfoCount> phases_ {};
    std::array<std::atomic<float>, cydaw::engine::VoiceLive::envelopeCount> envelopes_ {};
};

// An instrument's settings as heard: a knob turned glides there in a few
// milliseconds instead of jumping at the next block (a click on a level, a
// cutoff, a sustain). The engine renders its voices in short pieces while
// it glides. Audio thread only. Choices, switches, and a plan that plays
// something else (another model, other tables) are taken at once.
class PlanGlide final {
public:
    // At the start of a block, under its borrow of `plan`: whether the
    // values still move toward it.
    [[nodiscard]] bool begin(const cydaw::engine::PolySynthGraphPlan& plan) noexcept
    {
        const Identity identity { plan.enabled, plan.waveform, plan.synthModel, plan.drumKit,
                                  plan.wavetable.get(), plan.soundModel.get(), plan.sampler.get(), plan.prismTables.get() };
        if (!primed_ || !(identity == identity_)) {
            primed_ = true;
            identity_ = identity;
            take(plan);
            return false;
        }
        const auto& kinds = glideKinds();
        const auto differs = [](const auto& heard, const auto& wanted, const auto& jumps) {
            static_assert(oneForEach<decltype(wanted), decltype(jumps)>);
            for (std::size_t index = 0; index < heard.size() && index < wanted.size(); ++index)
                if (!jumps[index] && heard[index] != wanted[index])
                    return true;
            return false;
        };
        const auto model = static_cast<std::size_t>(plan.synthModel);
        return heard_.oscillatorLevel != plan.oscillatorLevel || heard_.filterCutoffHz != plan.filterCutoffHz
               || heard_.filterResonance != plan.filterResonance || heard_.sustainLevel != plan.sustainLevel
               || heard_.wavetablePosition != plan.wavetablePosition || heard_.wavetableDetuneCents != plan.wavetableDetuneCents
               || heard_.stringDamping != plan.stringDamping || heard_.velocityScale != plan.velocityScale
               || differs(heard_.prismValues, plan.prismValues, kinds.prism) || differs(heard_.kickValues, plan.kickValues, kinds.kick)
               || (model < kinds.synth.size() && differs(heard_.synthValues, plan.synthValues, kinds.synth[model]))
               || differs(heard_.drumValues, plan.drumValues, kinds.drum)
               || differs(heard_.samplerValues, plan.samplerValues, kinds.sampler);
    }

    // `frames` further toward `plan`: what the voices play for them. It
    // shares the plan's tables, so it lives only within the block's borrow.
    [[nodiscard]] const cydaw::engine::PolySynthGraphPlan& step(const cydaw::engine::PolySynthGraphPlan& plan, const int frames,
                                                               const double sampleRate) noexcept
    {
        const auto amount = static_cast<float>(1.0 - std::exp(-static_cast<double>(frames) / (0.006 * std::max(1.0, sampleRate))));
        const auto& kinds = glideKinds();
        const auto move = [amount](float& heard, const float wanted, const float tolerance) {
            heard += (wanted - heard) * amount;
            if (std::abs(wanted - heard) <= tolerance)
                heard = wanted;
        };
        const auto moveAll = [&move](auto& heard, const auto& wanted, const auto& jumps) {
            static_assert(oneForEach<decltype(wanted), decltype(jumps)>);
            for (std::size_t index = 0; index < heard.size() && index < wanted.size(); ++index) {
                if (jumps[index])
                    heard[index] = wanted[index];
                else
                    move(heard[index], wanted[index], 1.0e-5f * std::max(1.0f, std::abs(wanted[index])));
            }
        };
        move(heard_.oscillatorLevel, plan.oscillatorLevel, 1.0e-6f);
        move(heard_.filterCutoffHz, plan.filterCutoffHz, 0.01f);
        move(heard_.filterResonance, plan.filterResonance, 1.0e-5f);
        move(heard_.sustainLevel, plan.sustainLevel, 1.0e-6f);
        move(heard_.wavetablePosition, plan.wavetablePosition, 1.0e-6f);
        move(heard_.wavetableDetuneCents, plan.wavetableDetuneCents, 1.0e-4f);
        move(heard_.stringDamping, plan.stringDamping, 1.0e-6f);
        move(heard_.velocityScale, plan.velocityScale, 1.0e-6f);
        moveAll(heard_.prismValues, plan.prismValues, kinds.prism);
        moveAll(heard_.kickValues, plan.kickValues, kinds.kick);
        if (const auto model = static_cast<std::size_t>(plan.synthModel); model < kinds.synth.size())
            moveAll(heard_.synthValues, plan.synthValues, kinds.synth[model]);
        moveAll(heard_.drumValues, plan.drumValues, kinds.drum);
        moveAll(heard_.samplerValues, plan.samplerValues, kinds.sampler);
        playing_ = plan;
        playing_.oscillatorLevel = heard_.oscillatorLevel;
        playing_.filterCutoffHz = heard_.filterCutoffHz;
        playing_.filterResonance = heard_.filterResonance;
        playing_.sustainLevel = heard_.sustainLevel;
        playing_.wavetablePosition = heard_.wavetablePosition;
        playing_.wavetableDetuneCents = heard_.wavetableDetuneCents;
        playing_.stringDamping = heard_.stringDamping;
        playing_.velocityScale = heard_.velocityScale;
        playing_.prismValues = heard_.prismValues;
        playing_.kickValues = heard_.kickValues;
        playing_.synthValues = heard_.synthValues;
        playing_.drumValues = heard_.drumValues;
        playing_.samplerValues = heard_.samplerValues;
        return playing_;
    }

    // At the end of the block, still under its borrow: the plan's shared
    // parts let go of while the plan itself still holds them (so they are
    // never freed here).
    void end() noexcept
    {
        playing_.wavetable = {};
        playing_.soundModel = {};
        playing_.sampler = {};
        playing_.prismTables = {};
        playing_.midiEffects = {};
    }

private:
    struct Identity {
        bool enabled {};
        cydaw::engine::PolyOscillatorWaveform waveform {};
        cydaw::engine::synth::Model model {};
        bool drumKit {};
        const void* wavetable {};
        const void* soundModel {};
        const void* sampler {};
        const void* tables {};
        [[nodiscard]] bool operator==(const Identity&) const = default;
    };
    struct Heard {
        float oscillatorLevel {};
        float filterCutoffHz {};
        float filterResonance {};
        float sustainLevel {};
        float wavetablePosition {};
        float wavetableDetuneCents {};
        float stringDamping {};
        float velocityScale {};
        cydaw::engine::prism::PrismValues prismValues {};
        cydaw::engine::kick::KickValues kickValues {};
        cydaw::engine::synth::Values synthValues {};
        cydaw::engine::drum::Values drumValues {};
        cydaw::engine::SamplerValues samplerValues {};
    };

    void take(const cydaw::engine::PolySynthGraphPlan& plan) noexcept
    {
        heard_.oscillatorLevel = plan.oscillatorLevel;
        heard_.filterCutoffHz = plan.filterCutoffHz;
        heard_.filterResonance = plan.filterResonance;
        heard_.sustainLevel = plan.sustainLevel;
        heard_.wavetablePosition = plan.wavetablePosition;
        heard_.wavetableDetuneCents = plan.wavetableDetuneCents;
        heard_.stringDamping = plan.stringDamping;
        heard_.velocityScale = plan.velocityScale;
        heard_.prismValues = plan.prismValues;
        heard_.kickValues = plan.kickValues;
        heard_.synthValues = plan.synthValues;
        heard_.drumValues = plan.drumValues;
        heard_.samplerValues = plan.samplerValues;
    }

    bool primed_ {};
    Identity identity_ {};
    Heard heard_ {};
    cydaw::engine::PolySynthGraphPlan playing_ {};
};

} // namespace

class GraphSynthVoice final : public cydaw::audio::AllocatedVoice, public PlanVoice {
public:
    GraphSynthVoice(const cydaw::realtime::RtPublisher<cydaw::engine::PolySynthGraphPlan>& graph,
                    const VoiceModulationState& modulation, const cydaw::engine::prism::Context* context = nullptr)
        : graph_(graph), modulation_(modulation)
    {
        voice_.setPrismContext(context);
    }

    // The plan the engine points its voices at this block (null: they
    // borrow the publisher's themselves).
    void hearFrom(const cydaw::engine::PolySynthGraphPlan* const* heard) noexcept { heard_ = heard; }

    [[nodiscard]] double voicePitch() const noexcept override { return voice_.currentPitch(); }
    bool live(cydaw::engine::VoiceLive& out) const noexcept { return isVoiceActive() && voice_.live(out); }
    [[nodiscard]] int chokedBy() const noexcept override
    {
        if (heard_ != nullptr && *heard_ != nullptr)
            return voice_.chokedBy(**heard_);
        const auto graph = graph_.read();
        return graph != nullptr ? voice_.chokedBy(*graph) : 0;
    }

    bool canPlaySound(cydaw::audio::VoiceSound* sound) override
    {
        return dynamic_cast<GraphSynthSound*>(sound) != nullptr;
    }

    void startNote(const int midiNoteNumber,
                   const float velocity,
                   cydaw::audio::VoiceSound*,
                   const int pitchWheel) override
    {
        // A note starts from the automated values too (what an envelope or
        // a unison reads once, at its start).
        const auto started = withPlan([&](const auto& plan) {
            return legato ? voice_.retarget(plan, midiNoteNumber, velocity, std::max(1.0, getSampleRate()))
                          : voice_.startNote(plan, midiNoteNumber, velocity, std::max(1.0, getSampleRate()), glideFrom,
                                             softAttack);
        });
        legato = false;
        glideFrom = -1.0;
        softAttack = false;
        expressive_ = !isPlayingChannel(1);
        expressionPitch_ = expressive_ ? (static_cast<double>(pitchWheel) - 8'192.0) / 8'192.0 * 24.0 : 0.0;
        expressionGainDb_ = 0.0;
        gainLow_ = 0;
        // Its pan: centred until its channel says (CC 10, right after it).
        pan_ = 0.0f;
        panNow_ = 0.0f;
        panFresh_ = true;
        voice_.setExpression(expressionPitch_, expressionGainDb_);
        if (!started)
            clearCurrentNote();
    }

    void setCurrentPlaybackSampleRate(const double rate) override
    {
        cydaw::audio::AllocatedVoice::setCurrentPlaybackSampleRate(rate);
        // Off the audio thread: sizes the string's delay line and builds the
        // wavetable bank before any note can ask for either; and the room a
        // panned note is rendered in.
        const auto plan = graph_.current();
        voice_.prepare(std::max(1.0, rate), plan != nullptr ? plan->synthModel : cydaw::engine::synth::Model::none);
        if (scratch_.getNumSamples() == 0)
            scratch_.setSize(2, 2'048);
    }

    // Control thread: the synth a plan about to be published plays (each
    // voice keeps the engines of those it was asked for, no other).
    void makeReady(const cydaw::engine::synth::Model model)
    {
        if (model != cydaw::engine::synth::Model::none)
            voice_.prepareModel(model);
    }

    void stopNote(float, const bool allowTailOff) override
    {
        // Legato preserves the sounding voice across a new start.
        if (legato)
            return;
        // Choked, or one note at a time: this one gives way, quickly.
        if ((choke || quickRelease) && allowTailOff) {
            voice_.fadeOut(choke ? 0.006 : 0.03);
            choke = false;
            quickRelease = false;
            if (!voice_.isActive())
                clearCurrentNote();
            return;
        }
        voice_.stopNote(allowTailOff);
        if (!voice_.isActive())
            clearCurrentNote();
    }

    // A note on a channel of its own (2..16) has an expression: its pitch
    // bend and its gain (CC 11 and 43) move it alone.
    void pitchWheelMoved(const int value) override
    {
        if (!expressive_)
            return;
        expressionPitch_ = (static_cast<double>(value) - 8'192.0) / 8'192.0 * 24.0;
        voice_.setExpression(expressionPitch_, expressionGainDb_);
    }
    void controllerMoved(const int controller, const int value) override
    {
        if (!expressive_)
            return;
        if (controller == 43) {
            gainLow_ = value;
        } else if (controller == 11) {
            expressionGainDb_ = static_cast<double>((value << 7) | gainLow_) / 16'383.0 * 60.0 - 48.0;
            voice_.setExpression(expressionPitch_, expressionGainDb_);
        } else if (controller == 10) {
            pan_ = std::clamp((static_cast<float>(value) - 64.0f) / 63.0f, -1.0f, 1.0f);
            // Its first: where it starts, no glide from the middle.
            if (panFresh_)
                panNow_ = pan_;
        }
    }

    void renderNextBlock(cydaw::audio::SampleBuffer<float>& output,
                         int startSample,
                         const int numSamples) override
    {
        if (!voice_.isActive())
            return;
        panFresh_ = false;
        // Panned (a note's pan): rendered aside, then into the output.
        if (output.getNumChannels() >= 2 && (std::abs(pan_) > 1.0e-4f || std::abs(panNow_) > 1.0e-4f)
            && scratch_.getNumSamples() > 0) {
            auto rendered = true;
            for (auto done = 0; done < numSamples && rendered;) {
                const auto count = std::min(numSamples - done, scratch_.getNumSamples());
                scratch_.clear(0, count);
                rendered = withPlan([&](const auto& plan) {
                    return voice_.render(plan, scratch_.getArrayOfWritePointers(), 2, 0, count, std::max(1.0, getSampleRate()));
                });
                const auto* left = scratch_.getReadPointer(0);
                const auto* right = scratch_.getReadPointer(1);
                auto* outLeft = output.getWritePointer(0, startSample + done);
                auto* outRight = output.getWritePointer(1, startSample + done);
                for (auto sample = 0; sample < count; ++sample) {
                    panNow_ += (pan_ - panNow_) * 0.002f;
                    // Balance: the far side lowered, the near one kept.
                    outLeft[sample] += left[sample] * std::min(1.0f, 1.0f - panNow_);
                    outRight[sample] += right[sample] * std::min(1.0f, 1.0f + panNow_);
                }
                done += count;
            }
            if (!rendered)
                clearCurrentNote();
            return;
        }
        const auto rendered = withPlan([&](const auto& plan) {
            return voice_.render(plan, output.getArrayOfWritePointers(), output.getNumChannels(), startSample, numSamples,
                                 std::max(1.0, getSampleRate()));
        });
        if (!rendered)
            clearCurrentNote();
    }

private:
    // The plan this block: the engine's when it gives one, else the
    // publisher's, borrowed for the call.
    template <typename Use>
    bool withPlan(Use&& use)
    {
        if (heard_ != nullptr && *heard_ != nullptr)
            return use(**heard_);
        const auto graph = graph_.read();
        return use(graph != nullptr ? *graph : silentPlan());
    }

    // What a voice plays when no plan has been published: nothing.
    static const cydaw::engine::PolySynthGraphPlan& silentPlan()
    {
        static const cydaw::engine::PolySynthGraphPlan plan {};
        return plan;
    }

    // All voices share one publisher and borrow it in turn on the audio
    // thread, so an instrument edit never frees a plan mid-voice.
    const cydaw::realtime::RtPublisher<cydaw::engine::PolySynthGraphPlan>& graph_;
    const cydaw::engine::PolySynthGraphPlan* const* heard_ {};
    const VoiceModulationState& modulation_;
    cydaw::engine::PolyVoice voice_;
    bool expressive_ {};
    double expressionPitch_ {};
    double expressionGainDb_ {};
    int gainLow_ {};
    // Its pan (-1..1, from its channel's CC 10), as it moves now; its
    // first value not glided to.
    float pan_ {};
    float panNow_ {};
    bool panFresh_ {};
    cydaw::audio::SampleBuffer<float> scratch_;
};

// A note's expression as the audio thread reads it.
struct AudioTrackController::MidiSynthEngineCurves {
    std::vector<NoteExpressionPoint> pitch;
    std::vector<NoteExpressionPoint> gain;
    std::vector<NoteExpressionPoint> timbre;
    std::vector<NoteExpressionPoint> pressure;
    std::vector<NoteExpressionPoint> pan;
};

struct AudioTrackController::MidiSynthEngine final : public cydaw::audio::AudioSource, public RoutedInputReceiver, public cydaw::engine::external_synth::KnobSink {
    struct HostedInstrument {
        IsolatedPluginHost host;
        std::vector<IsolatedPluginHost::AudioOutput> ports;
        cydaw::audio::SampleBuffer<float> audio;
        std::size_t main {};
        int renderedSamples {};
    };
    std::unique_ptr<HostedInstrument> hosted;
    std::atomic<bool> frozen {};

    std::span<const float* const> instrumentOutput(std::uint32_t bus, int count) noexcept override
    {
        if (!hosted || frozen.load(std::memory_order_relaxed) || bus == 0
            || bus > hosted->ports.size() || hosted->renderedSamples != count)
            return {};
        const auto& port = hosted->ports[bus - 1];
        return { hosted->audio.getArrayOfReadPointers() + port.firstChannel, static_cast<std::size_t>(port.channels) };
    }

    void setRoutedInputs(const cydaw::audio::SampleBuffer<float>* const* buses, const int numSamples) noexcept override
    {
        measureRoutedInputs(buses, numSamples);
        for (std::size_t bus = 0; bus < maximumBuses; ++bus)
            routedInputs[bus] = buses != nullptr ? buses[bus] : nullptr;
        routedSamples = numSamples;
    }
    std::array<const cydaw::audio::SampleBuffer<float>*, RoutedInputReceiver::maximumBuses> routedInputs {};
    int routedSamples {};
    // Its voices held back by the latency of what is routed into it.
    AudioDelayLine voicesDelay;
    void setInputDelaySamples(const int delaySamples) noexcept { voicesDelay.setDelaySamples(delaySamples); }
    void resetInputDelay() noexcept { voicesDelay.requestReset(); }

    using NoteCurves = MidiSynthEngineCurves;

    struct ScheduledNote {
        int noteNumber {};
        double startSeconds {};
        double endSeconds {};
        float velocity {};
        // A note with an expression plays on a channel of its own (2..16),
        // where its pitch bend and gain move it alone, as MPE does.
        int channel { 1 };
        std::shared_ptr<const NoteCurves> curves;
        // How likely it plays each time it comes.
        float chance { 1.0f };
    };

    // What it plays: the notes of the track's arrangement, or a clip's (the
    // launcher's, the editor's), and where they end and come back.
    struct Range {
        // The song's: it stops, and loops, as every track does.
        bool song {};
        double endSeconds { 0.000001 };
        double loopStartSeconds {};
        double loopEndSeconds { 0.000001 };
        bool looping {};
        // Written in beats: how long one is. Another while it plays (the
        // tempo changed), it goes on from the same beat. 0: in seconds.
        double beatSeconds {};
        [[nodiscard]] bool operator==(const Range&) const = default;
    };
    struct Part {
        std::shared_ptr<const std::vector<ScheduledNote>> notes { std::make_shared<const std::vector<ScheduledNote>>() }; // by their start
        // What its clips send beside the notes (null: nothing), and how many
        // channels its notes are on.
        std::shared_ptr<const clip_controllers::Lanes> controllers;
        int channels { 1 };
        Range range;
        std::uint64_t number {};
    };
    // One part in the place of another: now, or at a frame of the session's
    // clock.
    struct Order {
        std::size_t slot {};
        std::int64_t dueFrame { -1 };
        double rate {}; // the clock's, when that was said
        // Where in the part; not a number: wherever the transport is.
        double startSeconds { std::numeric_limits<double>::quiet_NaN() };
        // The part's beat when that was said.
        double beatSeconds {};
        // The same clip at another tempo: it goes on from the beat it is
        // on, its notes held, playing or not as it was.
        bool carriesOn {};
        // Whether it plays from then on (what is due now: as the transport's
        // own order says).
        bool play {};
        // Nothing played before: silent until then.
        bool quiet {};
        std::uint64_t number {};
        std::uint64_t serial {};
    };
    static constexpr std::size_t slots = GainPanAudioSource::automationSlots;

    // A curve's value at a time of its note (0..1), between its points
    // (each way bent as its first point says).
    [[nodiscard]] static double curveAt(const std::vector<NoteExpressionPoint>& points, const double position) noexcept
    {
        return NoteExpressionPoint::valueAt(points, static_cast<float>(position));
    }

    MidiSynthEngine(AudioTrackController& controller,
                    cydaw::midi::MessageCollector& sharedCollector,
                    cydaw::midi::KeyboardState& sharedKeyboard)
        : owner(controller), collector(sharedCollector), keyboard(sharedKeyboard)
    {
        instrumentGraph.store(
            std::make_shared<const cydaw::engine::PolySynthGraphPlan>());
        voiceModulations.store(std::make_shared<const std::vector<cydaw::engine::PolyVoiceModulation>>());
        // As many as the exported plug-in has: a piano held by its pedal
        // rings on many keys at once.
        (void) glideKinds();
        for (int voice = 0; voice < 32; ++voice) {
            auto* made = new GraphSynthVoice(instrumentGraph, voiceModulation, &synthesiser.context);
            made->hearFrom(&heardPlan);
            synthesiser.addVoice(made);
        }
        synthesiser.addSound(new GraphSynthSound());
        // Prisme's voicing (mono, legato, glide, its voice limit), read off
        // the plan the voices play.
        synthesiser.voicing = [this] {
            if (heardPlan != nullptr)
                return PlanSynthesiser::voicingOf(*heardPlan);
            const auto plan = instrumentGraph.read();
            return plan != nullptr ? PlanSynthesiser::voicingOf(*plan) : PlanSynthesiser::Voicing {};
        };
        synthesiser.noteInfo = [this](const int note, const float velocity) {
            if (heardPlan != nullptr)
                return PlanSynthesiser::noteInfoOf(*heardPlan, note, velocity, synthesiser.context.sampler);
            const auto plan = instrumentGraph.read();
            return plan != nullptr ? PlanSynthesiser::noteInfoOf(*plan, note, velocity, synthesiser.context.sampler)
                                   : PlanSynthesiser::NoteInfo {};
        };
        for (auto& part : parts)
            part.store(std::make_shared<const Part>());
    }

    // The session it belongs to, and its track's fader (its automation comes
    // with the part it plays).
    void follow(const cydaw::audio::TransportGate& session, GainPanAudioSource& trackFader) noexcept
    {
        gate = &session;
        fader = &trackFader;
        control.setGate(&session);
    }

    void prepareToPlay(const int samplesPerBlockExpected,
                       const double sampleRate) override
    {
        // Where it is, on the new rate.
        frame = std::llround(control.position() * std::max(1.0, sampleRate));
        dueAt(sampleRate);
        // Every compiled effect chain takes pieces of this at most.
        effectFrames = std::max(1, samplesPerBlockExpected);
        synthesiser.setCurrentPlaybackSampleRate(sampleRate);
        blockSize.store(std::max(1, samplesPerBlockExpected),
                        std::memory_order_release);
        sampleRateHz.store(sampleRate, std::memory_order_release);
        effects.prepare(sampleRate, std::max(1, samplesPerBlockExpected), 2);
        voicesDelay.prepare(LatencyCompensatingAudioSource::maximumDelaySamples);
        midiEffects.prepare(sampleRate);
        for (auto& pad : padStore)
            if (pad != nullptr)
                pad->prepare(sampleRate, samplesPerBlockExpected);
        if (liveInput.load(std::memory_order_acquire))
            collector.reset(sampleRate);
        blockMidi_.ensureSize(16'384);
        incomingMidi_.ensureSize(4'096);
        liveChannels.reset();
    }

    void releaseResources() override
    {
        synthesiser.allNotesOff(0, false);
        heldCount = 0;
        needsChase.store(true, std::memory_order_release);
        if (liveInput.load(std::memory_order_acquire))
            collector.reset(44'100.0);
    }

    void getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& output) override
    {
        output.clearActiveBufferRegion();
        if (output.buffer == nullptr || output.numSamples <= 0)
            return;
        // Kept from block to block (their room made in prepareToPlay): none
        // allocated on the audio thread for the notes it carries.
        auto& midi = blockMidi_;
        midi.clear();
        if (frozen.load(std::memory_order_acquire)) {
            // It keeps its place, unheard.
            takeOrders();
            playNotes(midi, output.numSamples);
            midi.clear();
            sentControllers.fill(-1);
            return;
        }
        // Reset old voices before accepting the first new key on this block.
        // A panic queued after that key at the same sample would silence it.
        if (needsAllNotesOff.exchange(false, std::memory_order_acq_rel)) {
            for (int channel = 1; channel <= 16; ++channel)
                midi.addEvent(cydaw::midi::Message::allNotesOff(channel), 0);
            for (auto& held : liveHeld)
                held.reset();
            liveSustain.reset();
            heldCount = 0;
            settleControllers(midi, 0);
        }
        takeOrders();
        // The notes heard live, apart from the clips', for the lights.
        auto liveNoteOns = 0;
        // (One track at a time takes what comes in: while another is picked,
        // two rendered side by side may both be the live one.)
        if (liveInput.load(std::memory_order_acquire) && !owner.liveInputTaken_.test_and_set(std::memory_order_acquire)) {
            auto& incoming = incomingMidi_;
            const auto hear = [&](cydaw::midi::MessageCollector& from) {
                from.removeNextBlockOfMessages(incoming, output.numSamples);
                // (A plug-in's channels are its own affair.)
                if (hosted)
                    midi.addEvents(incoming, 0, output.numSamples, 0);
                else
                    liveChannels.add(incoming, midi);
            };
            hear(collector);
            if (auto* extra = hardware.load(std::memory_order_acquire))
                hear(*extra);
            keyboard.processNextMidiBuffer(midi, 0, output.numSamples, true);
            // What the keyboard holds down, to let go of it alone later.
            for (const auto metadata : midi) {
                const auto message = metadata.getMessage();
                if (message.isNoteOn()) {
                    ++liveNoteOns;
                    key_latency::collected(message.getNoteNumber(), metadata.samplePosition);
                }
                const auto channel = static_cast<std::size_t>(cydaw::base::limit(1, 16, message.getChannel()) - 1);
                if (message.isNoteOn())
                    liveHeld[channel].set(static_cast<std::size_t>(message.getNoteNumber()));
                else if (message.isNoteOff())
                    liveHeld[channel].reset(static_cast<std::size_t>(message.getNoteNumber()));
                else if (message.isSustainPedalOn())
                    liveSustain.set(channel);
                else if (message.isSustainPedalOff())
                    liveSustain.reset(channel);
                else if (message.isAllNotesOff() || message.isAllSoundOff())
                    liveHeld[channel].reset();
            }
            owner.liveInputTaken_.clear(std::memory_order_release);
        }

        if (needsLiveNotesOff.exchange(false, std::memory_order_acq_rel)) {
            for (std::size_t channel = 0; channel < liveHeld.size(); ++channel) {
                for (std::size_t note = 0; note < 128; ++note)
                    if (liveHeld[channel].test(note))
                        midi.addEvent(cydaw::midi::Message::noteOff(static_cast<int>(channel) + 1, static_cast<int>(note)), 0);
                if (liveSustain.test(channel))
                    midi.addEvent(cydaw::midi::Message::controllerEvent(static_cast<int>(channel) + 1, 64, 0), 0);
                liveHeld[channel].reset();
            }
            liveSustain.reset();
        }

        playNotes(midi, output.numSamples);
        // Where this block lies, for its lanes; on the song, for what follows
        // the beat (a launched clip has a time of its own).
        const auto song = gate != nullptr && !owner.modeTimelineEnabled_.load(std::memory_order_acquire) ? gate->songBehind(0) : timeline;
        readVoiceModulations(timeline.start);
        synthesiser.advance(static_cast<double>(output.numSamples) / std::max(1.0, synthesiser.getSampleRate()),
                            NativeDspRuntime::sessionTempo(), nullptr, song.moving() ? song.start : -1.0);
        auto instrumentPlays = false;
        {
            // The block's one borrow of the plan: the voices, the voicing
            // and the sampler's card read it through heardPlan.
            const auto published = instrumentGraph.read();
            instrumentPlays = published != nullptr && published->enabled;
            followSamplerCard(published.get());
            // The notes its clips played this block, for the lights.
            {
                auto noteOns = 0;
                for (const auto metadata : midi)
                    if (metadata.numBytes == 3 && (metadata.data[0] & 0xf0) == 0x90 && metadata.data[2] > 0)
                        ++noteOns;
                if (noteOns > liveNoteOns)
                    clipNotes.fetch_add(static_cast<std::uint32_t>(noteOns - liveNoteOns), std::memory_order_relaxed);
            }
            // The MIDI effects between the notes and the voices, on the
            // transport's beat while it plays.
            {
                cydaw::engine::MidiEffectClock clock;
                clock.sampleRate = std::max(1.0, synthesiser.getSampleRate());
                clock.beatsPerMinute = NativeDspRuntime::sessionTempo();
                clock.playing = running && NativeDspRuntime::sessionPlaying();
                cydaw::audio::overPieces(song, output.numSamples, output.numSamples, [&](const int offset, const int count, const double seconds) {
                    clock.quarterNotes = cydaw::engine::SessionClock::beatAt(seconds, clock.beatsPerMinute);
                    midiEffects.apply(midi, offset, count, published != nullptr ? published->midiEffects.get() : nullptr, clock);
                });
            }
            // Its MIDI output: the notes as its voices hear them.
            queueNotes(midi);
            if (external.load(std::memory_order_acquire)) {
                instrumentPlays = true;
                externalSynth.render(owner.virtualBusRouter_, output, synthesiser.getSampleRate(),
                                     [this](const std::uint8_t status, const std::uint8_t note, const std::uint8_t velocity) {
                                         queueOut({ { status, note, velocity }, 3 }, 0);
                                     });
            } else if (hosted) {
                instrumentPlays = true;
                hosted->renderedSamples = 0;
                if (output.numSamples <= hosted->audio.getNumSamples()) {
                    hosted->audio.clear(0, output.numSamples);
                    (void) hosted->host.processBlock(hosted->audio, 0, output.numSamples, song.start,
                        NativeDspRuntime::sessionTempo(), NativeDspRuntime::sessionPlaying(), &midi);
                    hosted->renderedSamples = output.numSamples;
                    const auto& main = hosted->ports[hosted->main];
                    for (auto channel = 0; channel < output.buffer->getNumChannels(); ++channel)
                        output.buffer->copyFrom(channel, output.startSample, hosted->audio,
                            main.firstChannel + std::min(channel, main.channels - 1), 0, output.numSamples);
                }
            } else {
                renderVoices(published.get(), *output.buffer, midi, output.startSample, output.numSamples);
                renderPads(published.get(), midi, output, timeline.start, song.moving() ? song.start : -1.0);
                followExpression(published.get(), midi, output);
            }
            // What the notes say, for the modulators (as the voices heard them).
            followNotes(midi);
        }
        publishVoiceLive(output.numSamples);
        voicesDelay.process(*output.buffer, output.startSample, output.numSamples);
        // What is routed into its main input (a hybrid track's audio clips):
        // mixed after the instrument, before what follows it. Without an
        // instrument that chain has no sound to start from (it reads the
        // instrument's): the routed sound goes past it then.
        const auto mixRouted = [&] {
            if (const auto* main = routedInputs[0]; main != nullptr) {
                const auto count = std::min(output.numSamples, routedSamples);
                const auto sourceChannels = main->getNumChannels();
                for (auto channel = 0; channel < output.buffer->getNumChannels() && sourceChannels > 0; ++channel)
                    output.buffer->addFrom(channel, output.startSample, *main, std::min(channel, sourceChannels - 1), 0, count);
            }
        };
        if (instrumentPlays)
            mixRouted();
        effects.setControlNotes(controlNotes);
        // The region was cleared at the top of this block and only this
        // track's voices have written to it, so what follows the instrument
        // can be processed in place. No scratch buffer, no allocation.
        trail.follow(timeline, output.numSamples);
        cydaw::audio::overPieces(trail.behind(voicesDelay.delaySamples() + instrumentLatencySamples()), output.numSamples, effectFrames,
                                 [&](const int offset, const int count, const double seconds) {
                                     effects.setExtraInputs(routedInputs.data() + 1, RoutedInputReceiver::maximumBuses - 1, offset);
                                     knobsAt = offset;
                                     const cydaw::engine::external_synth::KnobScope knobs(external.load(std::memory_order_relaxed) ? this : nullptr);
                                     (void) effects.process(*output.buffer, output.startSample + offset, count, seconds);
                                 });
        if (!instrumentPlays)
            mixRouted();
    }

    // ---- What leaves for its MIDI output (the audio thread) ----
    // A message of this block, at its frame on the sound card's time.
    void queueOut(TrackMidiOut::Event event, const int frame) noexcept
    {
        event.at = owner.midiClock_->blockTime()
                   + static_cast<std::uint64_t>(std::max(0, frame) * 1.0e9 / std::max(1.0, synthesiser.getSampleRate()));
        (void) outQueue->ring.tryPush(event);
    }
    [[nodiscard]] bool sendsOut() const noexcept
    {
        // An export goes faster than any synth plays.
        return outQueue->on.load(std::memory_order_acquire) && OfflineRender::current == nullptr;
    }
    void queueNotes(const cydaw::midi::EventBuffer& midi) noexcept
    {
        if (!sendsOut())
            return;
        for (const auto metadata : midi)
            if (metadata.numBytes > 0 && metadata.numBytes <= 3) {
                TrackMidiOut::Event event;
                std::copy_n(metadata.data, metadata.numBytes, event.bytes.begin());
                event.size = static_cast<std::uint8_t>(metadata.numBytes);
                queueOut(event, metadata.samplePosition);
            }
    }
    // A knob of its external synth's card moved.
    void synthKnob(const int knob, const float value, const int frame) noexcept override
    {
        if (!sendsOut())
            return;
        TrackMidiOut::Event event;
        event.knob = static_cast<std::int8_t>(knob);
        event.value = value;
        queueOut(event, knobsAt + frame);
    }

    // ---- What its clips play (the audio thread) ----
    // A note of a clip that sounds: until when, and which of the part's it is.
    struct HeldNote {
        int channel { 1 };
        int note {};
        std::int64_t start {};
        std::int64_t end {};
        std::size_t index {};
    };

    [[nodiscard]] cydaw::audio::LoopFrames loopOf(const Part& part, const double rate) const noexcept
    {
        if (owner.modeTimelineEnabled_.load(std::memory_order_acquire))
            return {};
        const auto& range = part.range;
        if (range.song)
            return gate != nullptr ? gate->loop(rate) : cydaw::audio::LoopFrames {};
        return cydaw::audio::LoopFrames::of(range.looping, range.loopStartSeconds, std::min(range.loopEndSeconds, range.endSeconds), rate);
    }

    // At the start of a block: what was asked since the last one.
    void takeOrders() noexcept
    {
        const auto rate = std::max(1.0, synthesiser.getSampleRate());
        if (needsChase.exchange(false, std::memory_order_acq_rel))
            chase = true;
        if (owner.modeTimelineEnabled_.load(std::memory_order_acquire)) {
            // A mode's session says where it is.
            const auto at = static_cast<std::int64_t>(std::llround(owner.modeBlock_.start * rate));
            const auto plays = owner.modeMidiPlaying_.load(std::memory_order_relaxed);
            if (plays != running || std::abs(at - frame) > 2) {
                letGo = true;
                frame = at;
            }
            running = plays;
            return;
        }
        if (const auto order = orders.read(); order != nullptr && order->number != takenOrder
                                              && (gate == nullptr || gate->admits(order->serial))) {
            takenOrder = order->number;
            due = *order.get();
            dueAt(rate);
            letGo = letGo || due.quiet;
            if (due.dueFrame < 0)
                obey(rate, 0);
        }
        double seconds {};
        if (control.takeSeek(seconds)) {
            letGo = true;
            frame = std::llround(seconds * rate);
        }
        const auto was = running;
        running = control.takeOrder(was);
        if (was != running)
            letGo = true;
    }

    // What waits, on the clock of another card.
    void dueAt(const double rate) noexcept
    {
        if (due.dueFrame >= 0 && due.rate > 0.0 && rate > 0.0 && due.rate != rate)
            due.dueFrame = std::llround(static_cast<double>(due.dueFrame) * rate / due.rate);
        due.rate = rate;
    }

    // What was due takes its place, `late` frames after its time (it is then
    // where it would have been).
    void obey(const double rate, const std::int64_t late) noexcept
    {
        slot = due.slot;
        playedSlot.store(slot, std::memory_order_release);
        letGo = letGo || !due.carriesOn;
        if (fader != nullptr)
            fader->selectAutomation(slot);
        {
            const auto part = parts[slot].read();
            const auto before = std::exchange(partBeat, part->range.beatSeconds);
            if (due.carriesOn) {
                if (before > 0.0 && partBeat > 0.0)
                    frame = std::llround(static_cast<double>(frame - std::max<std::int64_t>(0, late)) * partBeat / before)
                            + std::max<std::int64_t>(0, late);
            } else if (std::isfinite(due.startSeconds)) {
                const auto scale = partBeat > 0.0 && due.beatSeconds > 0.0 ? partBeat / due.beatSeconds : 1.0;
                frame = loopOf(*part, rate).wrapped(std::llround(due.startSeconds * scale * rate) + std::max<std::int64_t>(0, late));
            }
        }
        if (due.dueFrame >= 0 && !due.carriesOn) {
            running = due.play;
            if (!running)
                control.ended();
        }
        due = {};
        obeyedOrder.store(takenOrder, std::memory_order_release);
    }

    // The notes of the part over this block, into `midi`; where the block
    // lies on the part's timeline.
    void playNotes(cydaw::midi::EventBuffer& midi, const int frames) noexcept
    {
        const auto rate = std::max(1.0, synthesiser.getSampleRate());
        const auto secondsAt = [rate](const std::int64_t at) { return static_cast<double>(at) / rate; };
        const auto quiet = [this] { return due.number != 0 && due.quiet; };
        timeline = { secondsAt(frame), running && !quiet() ? 1.0 / rate : 0.0 };
        const auto jumped = [&](const int offset) {
            if (offset == 0) {
                timeline.start = secondsAt(frame);
            } else {
                timeline.wrapAt = offset;
                timeline.wrapTo = secondsAt(frame);
            }
            timeline.step = running && !quiet() ? 1.0 / rate : timeline.step;
        };
        for (int done = 0; done < frames;) {
            auto count = frames - done;
            if (due.number != 0) {
                const auto wait = gate != nullptr ? due.dueFrame - (gate->clockFrame() + done) : 0;
                if (wait <= 0) {
                    obey(rate, -wait);
                    jumped(done);
                } else {
                    count = static_cast<int>(std::min<std::int64_t>(count, wait));
                }
            }
            if (std::exchange(letGo, false)) {
                release(midi, done);
                settleControllers(midi, done);
                chase = true;
            }
            if (!running || quiet()) {
                // Still: the voices ring, the place does not move.
                done += count;
                continue;
            }
            const auto part = parts[slot].read();
            if (const auto beat = part->range.beatSeconds; beat != partBeat) {
                if (beat > 0.0 && partBeat > 0.0) {
                    frame = std::llround(static_cast<double>(frame) * beat / partBeat);
                    jumped(done);
                }
                partBeat = beat;
            }
            const auto loop = loopOf(*part, rate);
            if (loop.on && frame >= loop.end) {
                frame = loop.wrapped(frame);
                jumped(done);
                release(midi, done);
                chase = true;
            }
            const auto end = loop.on ? loop.end
                             : part->range.song || owner.modeTimelineEnabled_.load(std::memory_order_acquire)
                                 ? std::numeric_limits<std::int64_t>::max()
                                 : static_cast<std::int64_t>(std::llround(part->range.endSeconds * rate));
            if (frame >= end) {
                // A clip that plays once is over.
                release(midi, done);
                settleControllers(midi, done);
                running = false;
                control.ended();
                continue;
            }
            count = static_cast<int>(std::min<std::int64_t>(count, end - frame));
            if (part->number != std::exchange(partNumber, part->number))
                reconcile(*part, midi, done, rate);
            // (Before the notes: one that begins where a controller moves is
            // played with it there.)
            addControllers(*part, midi, done, count, rate);
            addNotes(*part, midi, done, count, rate);
            frame += count;
            done += count;
        }
        control.publish(secondsAt([&] {
            const auto part = parts[slot].read();
            return loopOf(*part, rate).wrapped(frame);
        }()));
    }

    [[nodiscard]] static std::int64_t startOf(const ScheduledNote& note, const double rate) noexcept
    {
        return std::llround(note.startSeconds * rate);
    }
    [[nodiscard]] static std::int64_t endOf(const ScheduledNote& note, const double rate) noexcept
    {
        return std::max<std::int64_t>(startOf(note, rate) + 1, std::llround(note.endSeconds * rate));
    }

    void endNote(const HeldNote& held, cydaw::midi::EventBuffer& midi, const int at) noexcept
    {
        // The same key held on the keyboard goes on.
        if (!liveHeld[static_cast<std::size_t>(held.channel - 1)].test(static_cast<std::size_t>(held.note)))
            midi.addEvent(cydaw::midi::Message::noteOff(held.channel, held.note), at);
    }
    // Only what its clips play is let go: what the keyboard holds goes on.
    void release(cydaw::midi::EventBuffer& midi, const int at) noexcept
    {
        for (std::size_t index = 0; index < heldCount; ++index)
            endNote(heldNotes[index], midi, at);
        heldCount = 0;
        // Stopped, with nothing played live: nothing may hang.
        if (!running && !liveSustain.any() && std::ranges::none_of(liveHeld, [](const auto& keys) { return keys.any(); }))
            for (int channel = 1; channel <= 16; ++channel)
                midi.addEvent(cydaw::midi::Message::allNotesOff(channel), at);
    }
    void forget(const std::size_t index) noexcept { heldNotes[index] = heldNotes[--heldCount]; }

    // ---- Its clips' controllers (the audio thread) ----
    void sendController(const int what, const int value, cydaw::midi::EventBuffer& midi, const int at) noexcept
    {
        sentControllers[static_cast<std::size_t>(what)] = value;
        // The pedal held on the keyboard stays down.
        if (what == controllers::sustain && value < 64 && liveSustain.test(0))
            return;
        // On the first channel, every note's; a pedal on those of the notes
        // that have one of their own too.
        const auto channels = controllers::isSwitch(what) ? controllerChannels : 1;
        for (int channel = 1; channel <= channels; ++channel)
            midi.addEvent(controllers::messageFor(what, channel, value), at);
    }
    // What its clips no longer hold goes back to its rest: a pedal comes up,
    // a bend goes to the middle. All of them, or those `part` has not.
    void settleControllers(cydaw::midi::EventBuffer& midi, const int at, const Part* part = nullptr) noexcept
    {
        for (int what = 0; what < controllers::count; ++what) {
            auto& sent = sentControllers[static_cast<std::size_t>(what)];
            if (sent < 0
                || (part != nullptr && part->controllers != nullptr
                    && std::ranges::any_of(*part->controllers, [what](const auto& lane) { return lane.what == what; })))
                continue;
            if (const auto rest = controllers::restOf(what); rest >= 0 && sent != rest)
                sendController(what, rest, midi, at);
            sent = -1;
        }
        if (part == nullptr)
            controllerChannels = 1;
    }
    // Those of the part over `count` frames from `frame`: what changes, every
    // 64 frames of the timeline and where a curve turns; to a port, whose
    // cable carries a thousand messages a second, every 256.
    void addControllers(const Part& part, cydaw::midi::EventBuffer& midi, const int offset, const int count, const double rate) noexcept
    {
        if (part.controllers == nullptr)
            return;
        if (part.channels > controllerChannels) {
            controllerChannels = part.channels;
            for (int what = 0; what < controllers::count; ++what)
                if (controllers::isSwitch(what))
                    sentControllers[static_cast<std::size_t>(what)] = -1;
        }
        const auto from = frame;
        const auto to = frame + count;
        for (const auto& lane : *part.controllers) {
            const auto place = static_cast<std::size_t>(lane.what);
            // Moved by hand while it records: the hand has it.
            if ((handControllers[place / 64].load(std::memory_order_relaxed) >> (place % 64) & 1u) != 0) {
                sentControllers[place] = -1;
                continue;
            }
            const auto look = [&](const std::int64_t at) {
                // (In the middle of the frame: a step at its very time is taken.)
                const auto value = clip_controllers::valueAt(lane, (static_cast<double>(at) + 0.5) / rate);
                if (value >= 0 && value != sentControllers[place])
                    sendController(lane.what, value, midi, offset + static_cast<int>(at - from));
            };
            if (chase)
                look(from);
            const std::int64_t tick = external.load(std::memory_order_relaxed) ? 256 : 64;
            for (auto at = from; at < to; ++at) {
                at = std::min((at + tick - 1) / tick * tick, clip_controllers::nextTurn(lane, at, rate));
                if (at < to)
                    look(at);
            }
        }
    }
    // The expression controller (CC 11, on the first channel: the others' is
    // their notes' own gain): how loud the instrument is, on General MIDI's
    // curve. Something that reads it, its SFZ, a modulator, does with it what
    // it says instead.
    void followExpression(const cydaw::engine::PolySynthGraphPlan* plan, const cydaw::midi::EventBuffer& midi,
                          const cydaw::audio::AudioSourceChannelInfo& output) noexcept
    {
        const auto taken = expressionRead.load(std::memory_order_relaxed)
                           || (plan != nullptr && plan->sampler != nullptr
                               && std::ranges::any_of(plan->sampler->controls,
                                                      [](const auto& control) { return control.controller == controllers::expression; }));
        const auto glide = static_cast<float>(1.0 - std::exp(-1.0 / (0.005 * std::max(1.0, synthesiser.getSampleRate()))));
        auto done = 0;
        const auto carryTo = [&](const int end) {
            if (expressionNow == expressionWanted && expressionNow == 1.0f) {
                done = std::max(done, end);
                return;
            }
            for (; done < end; ++done) {
                expressionNow += (expressionWanted - expressionNow) * glide;
                if (std::abs(expressionWanted - expressionNow) < 1.0e-5f)
                    expressionNow = expressionWanted;
                for (auto channel = 0; channel < output.buffer->getNumChannels(); ++channel)
                    output.buffer->getWritePointer(channel, output.startSample)[done] *= expressionNow;
            }
        };
        for (const auto metadata : midi) {
            if (metadata.numBytes < 3 || metadata.data[0] != 0xb0 || (metadata.data[1] != controllers::expression && metadata.data[1] != 121))
                continue;
            carryTo(std::min(metadata.samplePosition, output.numSamples));
            const auto part = metadata.data[1] == 121 ? 1.0f : static_cast<float>(metadata.data[2]) / 127.0f;
            expressionWanted = part * part;
        }
        if (taken)
            expressionWanted = 1.0f;
        carryTo(output.numSamples);
    }
    // Whether one of its modulators reads the expression controller.
    void findExpressionReader(const cydaw::engine::NativeDspGraph& graph) noexcept
    {
        expressionRead.store(std::ranges::any_of(graph.nodes, [](const auto& node) {
                                 return node.kind == cydaw::engine::NativeDspNodeKind::modExpression
                                        && std::lround(node.parameters.effect1) == static_cast<long>(cydaw::engine::modulator::ExpressionSource::controller)
                                        && std::lround(node.parameters.effect2) == controllers::expression;
                             }),
                             std::memory_order_relaxed);
    }

    // The notes changed under it (an edit): what sounds and is still there
    // goes on, the rest is let go.
    void reconcile(const Part& part, cydaw::midi::EventBuffer& midi, const int at, const double rate) noexcept
    {
        for (std::size_t index = 0; index < heldCount;) {
            auto& held = heldNotes[index];
            auto found = false;
            for (std::size_t place = 0; place < part.notes->size() && !found; ++place) {
                const auto& note = (*part.notes)[place];
                const auto start = startOf(note, rate);
                if (start > frame)
                    break;
                if (note.noteNumber != held.note || note.channel != held.channel || endOf(note, rate) <= frame)
                    continue;
                held.start = start;
                held.end = endOf(note, rate);
                held.index = place;
                found = true;
            }
            if (found) {
                ++index;
            } else {
                endNote(held, midi, at);
                forget(index);
            }
        }
        settleControllers(midi, at, &part);
        chase = true;
        edited = true;
    }

    // A note with a chance plays this time or not: rolled as it comes.
    [[nodiscard]] bool roll(const ScheduledNote& note) noexcept
    {
        if (note.chance >= 1.0f)
            return true;
        chanceSeed ^= chanceSeed << 13;
        chanceSeed ^= chanceSeed >> 17;
        chanceSeed ^= chanceSeed << 5;
        return static_cast<float>(chanceSeed & 0xffffffu) / 16'777'216.0f < note.chance;
    }

    // A note's expression at a time, as its channel carries it: its pitch
    // bend (24 semitones each way, 14 bits), its gain (CC 11 then 43, 14 bits
    // over -48..+12 dB), its timbre (CC 74), its pressure (the channel's) and
    // its pan (CC 10), 0..127: what the curve says, its rest when it has none.
    struct Expression {
        int bend {}, gain {}, timbre {}, pressure {}, pan {};
    };
    [[nodiscard]] static Expression expressionOf(const ScheduledNote& note, const HeldNote& held, const std::int64_t at) noexcept
    {
        const auto position = static_cast<double>(at - held.start) / static_cast<double>(std::max<std::int64_t>(1, held.end - held.start));
        const auto part = [position](const std::vector<NoteExpressionPoint>& points, const double rest, const double low, const double high) {
            const auto value = points.empty() ? rest : curveAt(points, position);
            return cydaw::base::limit(0, 127, static_cast<int>(std::lround((value - low) / (high - low) * 127.0)));
        };
        const auto& curves = *note.curves;
        return { cydaw::base::limit(0, 16'383, static_cast<int>(std::lround(8'192.0 + curveAt(curves.pitch, position) / 24.0 * 8'192.0))),
                 cydaw::base::limit(0, 16'383, static_cast<int>(std::lround((curveAt(curves.gain, position) + 48.0) / 60.0 * 16'383.0))),
                 part(curves.timbre, 0.5, 0.0, 1.0), part(curves.pressure, 0.0, 0.0, 1.0), part(curves.pan, 0.0, -1.0, 1.0) };
    }
    static void sendGain(cydaw::midi::EventBuffer& midi, const int channel, const int value, const int at) noexcept
    {
        midi.addEvent(cydaw::midi::Message::controllerEvent(channel, 43, value & 127), at);
        midi.addEvent(cydaw::midi::Message::controllerEvent(channel, 11, value >> 7), at);
    }

    // `note` begins to sound at `from` (its start, or where playback came in
    // the middle of it).
    void strike(const ScheduledNote& note, const std::size_t index, const std::int64_t from, cydaw::midi::EventBuffer& midi, const int at,
                const double rate) noexcept
    {
        // The same key again: the one before ends here.
        for (std::size_t other = 0; other < heldCount; ++other)
            if (heldNotes[other].note == note.noteNumber && heldNotes[other].channel == note.channel) {
                endNote(heldNotes[other], midi, at);
                forget(other);
                break;
            }
        if (heldCount == heldNotes.size())
            return;
        const auto& held = heldNotes[heldCount++] = { note.channel, note.noteNumber, startOf(note, rate), endOf(note, rate), index };
        // Bend and timbre before the note-on (the voice starts on them),
        // gain, pressure and pan after it (its voice there to take them).
        const auto expression = note.curves != nullptr ? expressionOf(note, held, from) : Expression {};
        if (note.curves != nullptr) {
            midi.addEvent(cydaw::midi::Message::pitchWheel(note.channel, expression.bend), at);
            midi.addEvent(cydaw::midi::Message::controllerEvent(note.channel, 74, expression.timbre), at);
        }
        midi.addEvent(cydaw::midi::Message::noteOn(note.channel, note.noteNumber, note.velocity), at);
        if (note.curves != nullptr) {
            sendGain(midi, note.channel, expression.gain, at);
            midi.addEvent(cydaw::midi::Message::channelPressureChange(note.channel, expression.pressure), at);
            midi.addEvent(cydaw::midi::Message::controllerEvent(note.channel, 10, expression.pan), at);
        }
    }

    // Along a note, from `from` to `to`: every 64 frames of the timeline,
    // what changed.
    static void express(const ScheduledNote& note, const HeldNote& held, const std::int64_t from, const std::int64_t to,
                        cydaw::midi::EventBuffer& midi, const std::int64_t blockStart, const int offset) noexcept
    {
        if (note.curves == nullptr)
            return;
        constexpr std::int64_t tick = 64;
        for (auto at = std::max((from + tick - 1) / tick * tick, held.start + 1); at < to; at = (at / tick + 1) * tick) {
            if (at % tick != 0)
                continue;
            const auto before = expressionOf(note, held, std::max(held.start, at - tick));
            const auto now = expressionOf(note, held, at);
            const auto place = offset + static_cast<int>(at - blockStart);
            if (now.bend != before.bend)
                midi.addEvent(cydaw::midi::Message::pitchWheel(note.channel, now.bend), place);
            if (now.gain != before.gain)
                sendGain(midi, note.channel, now.gain, place);
            if (now.timbre != before.timbre)
                midi.addEvent(cydaw::midi::Message::controllerEvent(note.channel, 74, now.timbre), place);
            if (now.pressure != before.pressure)
                midi.addEvent(cydaw::midi::Message::channelPressureChange(note.channel, now.pressure), place);
            if (now.pan != before.pan)
                midi.addEvent(cydaw::midi::Message::controllerEvent(note.channel, 10, now.pan), place);
        }
    }

    // `count` frames of the part from `frame`, at `offset` of the block.
    void addNotes(const Part& part, cydaw::midi::EventBuffer& midi, const int offset, const int count, const double rate) noexcept
    {
        const auto& notes = *part.notes;
        const auto from = frame;
        const auto to = frame + count;
        const auto placeOf = [&](const std::int64_t at) { return offset + static_cast<int>(at - from); };
        const auto first = static_cast<std::size_t>(
            std::ranges::partition_point(notes, [&](const auto& note) { return startOf(note, rate) < from; }) - notes.begin());
        // Come in the middle of notes: they sound from here. After an edit,
        // only those that always play.
        if (std::exchange(chase, false)) {
            const auto afterEdit = std::exchange(edited, false);
            for (std::size_t index = 0; index < first; ++index) {
                const auto& note = notes[index];
                if (endOf(note, rate) <= from
                    || std::any_of(heldNotes.begin(), heldNotes.begin() + static_cast<std::ptrdiff_t>(heldCount),
                                   [index](const auto& held) { return held.index == index; })
                    || (afterEdit && note.chance < 1.0f) || !roll(note))
                    continue;
                strike(note, index, from, midi, offset, rate);
            }
        }
        for (std::size_t index = 0; index < heldCount;) {
            const auto held = heldNotes[index];
            express(notes[held.index], held, from, std::min(to, held.end), midi, from, offset);
            if (held.end < to) {
                endNote(held, midi, placeOf(std::max(from, held.end)));
                forget(index);
            } else {
                ++index;
            }
        }
        for (auto index = first; index < notes.size(); ++index) {
            const auto& note = notes[index];
            const auto start = startOf(note, rate);
            if (start >= to)
                break;
            if (!roll(note))
                continue;
            strike(note, index, start, midi, placeOf(start), rate);
            if (heldCount == 0 || heldNotes[heldCount - 1].index != index)
                continue;
            const auto held = heldNotes[heldCount - 1];
            express(note, held, start, std::min(to, held.end), midi, from, offset);
            if (held.end < to) {
                endNote(held, midi, placeOf(held.end));
                --heldCount;
            }
        }
    }

    // Everything the graph places after the instrument. Compiled here, on the
    // message thread; the audio thread only ever reads the published plan.
    static cydaw::engine::NativeDspGraph hostEffects(cydaw::engine::NativeDspGraph graph)
    {
        using Kind = cydaw::engine::NativeDspNodeKind;
        if (std::ranges::any_of(graph.nodes, [](const auto& node) { return node.kind == Kind::input && node.inputBus == 0; }))
            return graph;
        if (graph.outputNodeId == 0)
            return {};
        std::uint64_t newId = 1;
        for (const auto& node : graph.nodes)
            newId = std::max(newId, node.id + 1);
        std::vector<std::uint64_t> pending { graph.outputNodeId };
        std::set<std::uint64_t> visited;
        std::vector<std::uint64_t> roots;
        while (!pending.empty()) {
            const auto id = pending.back();
            pending.pop_back();
            if (!visited.insert(id).second)
                continue;
            bool hasInput = false;
            for (const auto& wire : graph.connections)
                if (wire.destination == id) {
                    pending.push_back(wire.source);
                    hasInput = true;
                }
            if (!hasInput) {
                const auto node = std::ranges::find(graph.nodes, id, &cydaw::engine::NativeDspNode::id);
                if (node != graph.nodes.end() && node->kind != Kind::input)
                    roots.push_back(id);
            }
        }
        if (roots.empty())
            return graph;
        graph.nodes.push_back({ newId, Kind::input });
        // The same card each time the graph is hosted, whatever its number.
        graph.nodes.back().key = cydaw::engine::nativeDspNodeKey(0, ~std::uint64_t {});
        for (const auto root : roots)
            graph.connections.push_back({ newId, root, 0, 0 });
        return graph;
    }

    cydaw::base::Result setEffectGraph(const cydaw::engine::NativeDspGraph& graph)
    {
        effects.configure(sampleRateHz.load(std::memory_order_acquire),
                          blockSize.load(std::memory_order_acquire), 2);
        // An External Synth card: the hardware plays, not its voices.
        const auto plays = std::ranges::any_of(graph.nodes, [](const auto& node) {
            return node.kind == cydaw::engine::NativeDspNodeKind::externalSynth;
        });
        const auto result = hosted || plays ? effects.setGraph(hostEffects(graph)) : effects.setGraph(graph);
        if (result.wasOk()) {
            external.store(plays, std::memory_order_release);
            findExpressionReader(graph);
        }
        return result;
    }

    cydaw::base::Result updateEffectParameters(
        const cydaw::engine::NativeDspGraph& graph)
    {
        findExpressionReader(graph);
        return hosted || external.load(std::memory_order_relaxed) ? effects.updateParameters(hostEffects(graph))
                                                                  : effects.updateParameters(graph);
    }

    // How late what follows the instrument makes its sound.
    [[nodiscard]] int instrumentLatencySamples() const noexcept
    {
        if (external.load(std::memory_order_relaxed))
            return externalSynth.latencySamples(sampleRateHz.load(std::memory_order_relaxed));
        return hosted ? hosted->host.latencySamples() : 0;
    }
    [[nodiscard]] int effectLatencySamples() const noexcept { return effects.latencySamples() + instrumentLatencySamples(); }

    // ---- What it plays (the control thread) ----
    // The part it plays, or will once its order is due, as it is now.
    void setPart(std::shared_ptr<const std::vector<ScheduledNote>> notes, const Range& range,
                 std::shared_ptr<const clip_controllers::Lanes> sent = nullptr)
    {
        auto next = std::make_shared<Part>();
        next->notes = std::move(notes);
        for (const auto& note : *next->notes)
            next->channels = std::max(next->channels, note.channel);
        next->controllers = std::move(sent);
        next->range = range;
        next->number = ++partCount;
        parts[wanted].store(std::move(next));
    }
    // Only where it ends and loops.
    void setRange(const Range& range)
    {
        const auto current = parts[wanted].current();
        if (!(current->range == range))
            setPart(current->notes, range, current->controllers);
    }
    // What setPart gives next is another part, not an edit of this one: it
    // takes its place when its order says.
    void beginPart() noexcept
    {
        const auto played = playedSlot.load(std::memory_order_acquire);
        for (std::size_t candidate = 0; candidate < slots; ++candidate)
            if (candidate != played && candidate != wanted) {
                wanted = candidate;
                return;
            }
    }
    void give(const std::int64_t dueFrame, const double startSeconds, const bool play, const bool quiet, const bool carriesOn = false)
    {
        auto order = std::make_shared<Order>();
        order->slot = wanted;
        order->dueFrame = dueFrame;
        order->rate = sampleRateHz.load(std::memory_order_acquire);
        order->startSeconds = startSeconds;
        order->beatSeconds = parts[wanted].current()->range.beatSeconds;
        order->play = play;
        order->quiet = quiet;
        order->carriesOn = carriesOn;
        order->number = askedOrder.load(std::memory_order_relaxed) + 1;
        order->serial = gate != nullptr ? gate->serial() : 0;
        askedOrder.store(order->number, std::memory_order_release);
        orders.store(std::move(order));
    }
    [[nodiscard]] bool orderPending() const noexcept
    {
        return obeyedOrder.load(std::memory_order_acquire) != askedOrder.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::size_t wantedSlot() const noexcept { return wanted; }
    void setPlaying(const bool shouldPlay) noexcept { control.play(shouldPlay); }
    void setPosition(const double seconds) noexcept { control.seek(seconds); }
    void join() noexcept { control.join(); }
    [[nodiscard]] bool isPlaying() const noexcept { return control.plays(); }
    [[nodiscard]] double position() const noexcept { return control.position(); }

    void setLiveInput(const bool shouldAcceptInput) noexcept
    {
        if (liveInput.exchange(shouldAcceptInput, std::memory_order_acq_rel) == shouldAcceptInput)
            return;
        // Only what the keyboard holds is let go: the notes the track's clip
        // plays go on (they were cut when another track was picked).
        if (!shouldAcceptInput)
            needsLiveNotesOff.store(true, std::memory_order_release);
    }

    void setInstrumentGraph(cydaw::engine::PolySynthGraphPlan graph)
    {
        // The plan's count is a label (the plan as compared and saved); the
        // synthesiser has its 32 voices whatever it says.
        graph.voiceCount = 16;
        // A sound model and a sampler play at their recording's level: up to
        // unity.
        graph.oscillatorLevel = cydaw::base::limit(
            0.0f, cydaw::engine::playsRecordingLevel(graph.waveform) ? 1.0f : 0.5f, graph.oscillatorLevel);
        graph.attackSeconds = cydaw::base::limit(0.0001f, 5.0f, graph.attackSeconds);
        graph.decaySeconds = cydaw::base::limit(0.0001f, 5.0f, graph.decaySeconds);
        graph.sustainLevel = cydaw::base::limit(0.0f, 1.0f, graph.sustainLevel);
        graph.releaseSeconds = cydaw::base::limit(0.0001f, 10.0f, graph.releaseSeconds);
        graph.filterCutoffHz = cydaw::base::limit(20.0f, 20'000.0f,
                                            graph.filterCutoffHz);
        const auto model = graph.synthModel;
        makeVoicesReady(synthesiser, model);
        instrumentGraph.store(
            std::make_shared<const cydaw::engine::PolySynthGraphPlan>(std::move(graph)));
        // (The sound card may have been opened meanwhile, for the plan before.)
        makeVoicesReady(synthesiser, model);
    }

    static void makeVoicesReady(PlanSynthesiser& voices, const cydaw::engine::synth::Model model)
    {
        for (int index = 0; index < voices.getNumVoices(); ++index)
            if (auto* voice = dynamic_cast<GraphSynthVoice*>(voices.getVoice(index)))
                voice->makeReady(model);
    }

    [[nodiscard]] cydaw::engine::PolySynthGraphPlan instrumentPlan() const
    {
        if (const auto graph = instrumentGraph.current())
            return *graph;
        return {};
    }

    // The instrument's control cables that reach its voices, and what they
    // carry this block: the effect chain's control nodes, read before the
    // voices render (they were evaluated by the chain the block before).
    // What moves the voices this block: the automation lanes at the block's
    // place on the timeline, then the cables, which win on the same knob as
    // the voices apply them in order.
    // A sampler's controllers and articulation follow its card, as the lanes
    // leave them this block.
    void followSamplerCard(const cydaw::engine::PolySynthGraphPlan* plan) noexcept
    {
        if (plan == nullptr || plan->waveform != cydaw::engine::PolyOscillatorWaveform::sampler)
            return;
        auto card = plan->samplerControllers;
        auto articulation = cydaw::engine::samplerValue(plan->samplerValues, cydaw::engine::SamplerSetting::articulation);
        for (std::size_t index = 0; index < voiceModulation.count; ++index) {
            const auto value = voiceModulation.values[index];
            if (!std::isfinite(value) || voiceModulation.depths[index] != 0.0f)
                continue;
            const auto at = static_cast<std::size_t>(voiceModulation.indices[index]);
            if (voiceModulation.targets[index] == cydaw::engine::PolyVoiceTarget::samplerController && at < card.size())
                card[at] = std::clamp(value, 0.0f, 127.0f);
            else if (voiceModulation.targets[index] == cydaw::engine::PolyVoiceTarget::samplerValue
                     && at == static_cast<std::size_t>(cydaw::engine::SamplerSetting::articulation))
                articulation = value;
        }
        synthesiser.context.sampler.follow(plan->sampler.get(), card, articulation);
    }

    // What the newest voice plays (a Prisme's, a synth's of the family), for
    // the interface: about fifty times a second, the audio thread's to write.
    void publishVoiceLive(const int frames) noexcept
    {
        liveCountdown -= frames;
        if (liveCountdown > 0)
            return;
        liveCountdown = std::max(256, static_cast<int>(synthesiser.getSampleRate() / 50.0));
        const GraphSynthVoice* newest {};
        for (int index = 0; index < synthesiser.getNumVoices(); ++index) {
            const auto* voice = dynamic_cast<const GraphSynthVoice*>(synthesiser.getVoice(index));
            if (voice != nullptr && voice->isVoiceActive() && (newest == nullptr || newest->wasStartedBefore(*voice)))
                newest = voice;
        }
        const auto playing = newest != nullptr && newest->live(liveScratch);
        live.write(playing ? &liveScratch : nullptr);
    }

    // The voices, rendered from `plan`: in pieces of 32 frames while its
    // values glide toward it (a knob turned), whole otherwise.
    void renderVoices(const cydaw::engine::PolySynthGraphPlan* plan, cydaw::audio::SampleBuffer<float>& buffer, const cydaw::midi::EventBuffer& midi,
                      const int start, const int count) noexcept
    {
        // As the lanes and the cables leave it: once for all the voices.
        const auto moved = [this](const cydaw::engine::PolySynthGraphPlan& played) {
            return voiceModulation.count == 0 ? &played : &voiceModulation.apply(played);
        };
        if (plan == nullptr || !glide.begin(*plan)) {
            heardPlan = plan != nullptr ? moved(*plan) : nullptr;
            synthesiser.renderNextBlock(buffer, midi, start, count);
        } else {
            const auto rate = std::max(1.0, synthesiser.getSampleRate());
            for (int done = 0; done < count; done += 32) {
                const auto frames = std::min(32, count - done);
                heardPlan = moved(glide.step(*plan, frames, rate));
                synthesiser.renderNextBlock(buffer, midi, start + done, frames);
            }
            glide.end();
        }
        voiceModulation.release();
        heardPlan = nullptr;
    }

    // The block's notes and controllers into what the modulators read: the
    // keys held, the last note struck, the wheels, every controller.
    void followNotes(const cydaw::midi::EventBuffer& midi) noexcept
    {
        for (const auto metadata : midi) {
            const auto message = metadata.getMessage();
            if (message.isNoteOn()) {
                ++controlNotes.noteOns;
                keysDown.set(static_cast<std::size_t>(message.getNoteNumber() & 127));
                controlNotes.note = static_cast<float>(message.getNoteNumber());
                controlNotes.velocity = message.getFloatVelocity();
            } else if (message.isNoteOff()) {
                keysDown.reset(static_cast<std::size_t>(message.getNoteNumber() & 127));
            } else if (message.isAllNotesOff() || message.isAllSoundOff()) {
                keysDown.reset();
            } else if (message.isController()) {
                const auto number = message.getControllerNumber() & 127;
                const auto value = static_cast<float>(message.getControllerValue()) / 127.0f;
                controlNotes.controllers[static_cast<std::size_t>(number)] = value;
                if (number == 1)
                    controlNotes.modWheel = value;
            } else if (message.isChannelPressure()) {
                controlNotes.aftertouch = static_cast<float>(message.getChannelPressureValue()) / 127.0f;
            } else if (message.isAftertouch()) {
                controlNotes.aftertouch = static_cast<float>(message.getAfterTouchValue()) / 127.0f;
            } else if (message.isPitchWheel()) {
                controlNotes.pitchBend = static_cast<float>(message.getPitchWheelValue() - 8'192) / 8'192.0f;
            }
        }
        controlNotes.held = static_cast<int>(keysDown.count());
    }

    void readVoiceModulations(const double seconds) noexcept
    {
        voiceModulation.count = 0;
        if (const auto lanes = voiceAutomation.read(); lanes != nullptr && std::isfinite(seconds))
            for (const auto& lane : *lanes) {
                if (voiceModulation.count >= VoiceModulationState::capacity)
                    break;
                voiceModulation.targets[voiceModulation.count] = lane.target;
                voiceModulation.indices[voiceModulation.count] = lane.index;
                voiceModulation.depths[voiceModulation.count] = 0.0f;
                voiceModulation.values[voiceModulation.count]
                    = std::clamp(NativeDspRuntime::automationValueAt(lane.points, seconds, lane.logarithmic), lane.minimum, lane.maximum);
                ++voiceModulation.count;
            }
        const auto routes = voiceModulations.read();
        if (routes == nullptr || routes->empty())
            return;
        const auto first = voiceModulation.count;
        std::array<std::uint64_t, VoiceModulationState::capacity> ids {};
        const auto count = std::min(routes->size(), VoiceModulationState::capacity - first);
        for (std::size_t index = 0; index < count; ++index) {
            const auto& route = (*routes)[index];
            ids[index] = route.controlNodeId;
            voiceModulation.targets[first + index] = route.target;
            voiceModulation.indices[first + index] = route.index;
            voiceModulation.depths[first + index] = route.depth;
            voiceModulation.minimums[first + index] = route.minimum;
            voiceModulation.maximums[first + index] = route.maximum;
            voiceModulation.logarithmic[first + index] = route.logarithmic;
        }
        effects.controlValuesNow(ids.data(), voiceModulation.values.data() + first, count);
        voiceModulation.count = first + count;
    }

    cydaw::realtime::RtPublisher<cydaw::engine::PolySynthGraphPlan> instrumentGraph;
    // What the voices play this block, while it renders (audio thread).
    const cydaw::engine::PolySynthGraphPlan* heardPlan {};
    PlanGlide glide;
    // What the newest voice plays, published for the interface.
    VoiceLiveFeed live;
    cydaw::engine::VoiceLive liveScratch {};
    int liveCountdown {};
    cydaw::realtime::RtPublisher<std::vector<cydaw::engine::PolyVoiceModulation>> voiceModulations;
    cydaw::realtime::RtPublisher<std::vector<AudioTrackController::VoiceAutomationLane>> voiceAutomation;
    VoiceModulationState voiceModulation;
    NativeDspRuntime effects;
    MidiEffectsHost midiEffects;
    // The notes as the modulators hear them (audio thread).
    cydaw::engine::modulator::ControlNotes controlNotes;
    std::bitset<128> keysDown;

    // ---- A rack of pads (the "drum-rack" card) ----
    // A pad: an instrument and its effects of their own, played by the
    // track's notes of its key (as another note when it says so), summed
    // with the others before the track's effects. Made on the message
    // thread; never freed while the engine lives (the audio thread may hold
    // it), only emptied.
    struct RackPad {
        RackPad()
        {
            plan.store(std::make_shared<const cydaw::engine::PolySynthGraphPlan>());
            for (int voice = 0; voice < 12; ++voice)
                synthesiser.addVoice(new GraphSynthVoice(plan, modulation, &synthesiser.context));
            synthesiser.addSound(new GraphSynthSound());
            synthesiser.voicing = [this] {
                const auto current = plan.read();
                return current != nullptr ? PlanSynthesiser::voicingOf(*current) : PlanSynthesiser::Voicing {};
            };
            synthesiser.noteInfo = [this](const int note, const float velocity) {
                const auto current = plan.read();
                return current != nullptr ? PlanSynthesiser::noteInfoOf(*current, note, velocity, synthesiser.context.sampler)
                                          : PlanSynthesiser::NoteInfo {};
            };
            notes.ensureSize(2'048);
        }
        void prepare(const double rate, const int block)
        {
            synthesiser.setCurrentPlaybackSampleRate(std::max(1.0, rate));
            effects.prepare(std::max(1.0, rate), std::max(1, block), 2);
            buffer.setSize(2, std::max(8'192, block), false, true, true);
        }
        cydaw::realtime::RtPublisher<cydaw::engine::PolySynthGraphPlan> plan;
        VoiceModulationState modulation;
        PlanSynthesiser synthesiser;
        NativeDspRuntime effects;
        cydaw::audio::SampleBuffer<float> buffer;
        cydaw::midi::EventBuffer notes;
        std::atomic<int> note { -1 };   // the key that plays it; -1: none
        std::atomic<int> playAs { -1 }; // the note it plays; -1: the key's own
        std::atomic<float> gain { 1.0f };
        std::atomic<float> pan {};
        std::atomic<bool> muted {};
        std::atomic<bool> solo {};
        std::atomic<int> choke {};      // pads of one group cut each other; 0: none
        // A layer's keys and velocities.
        std::atomic<int> keyLow {};
        std::atomic<int> keyHigh { 127 };
        std::atomic<int> velocityLow { 1 };
        std::atomic<int> velocityHigh { 127 };
        std::atomic<float> peak {};     // for its meter
        // The levels it was last heard at (audio thread; negative: not yet).
        std::array<float, 2> heard { -1.0f, -1.0f };
    };
    static constexpr std::size_t maximumPads = AudioTrackController::maximumRackPads;
    // An Instrument Selector's choice (audio thread): the layer a new note
    // goes to, where each sounding note began, the turn and the dice.
    int selectorLayer {};
    int selectorManual { -1 };
    int selectorTurn {};
    std::uint32_t selectorDice { 0x9e3779b9u };
    std::array<std::array<std::int8_t, 128>, 16> noteLayers = [] {
        std::array<std::array<std::int8_t, 128>, 16> layers {};
        for (auto& channel : layers)
            channel.fill(-1);
        return layers;
    }();
    // The layer it plays now, for the interface.
    std::atomic<int> selectedLayer { -1 };
    std::array<std::atomic<RackPad*>, maximumPads> pads {};
    std::array<std::unique_ptr<RackPad>, maximumPads> padStore;

    // The pad at `index`, made (and prepared) the first time it is asked for.
    RackPad* padAt(const std::size_t index)
    {
        if (index >= maximumPads)
            return nullptr;
        if (padStore[index] == nullptr) {
            auto made = std::make_unique<RackPad>();
            made->prepare(sampleRateHz.load(std::memory_order_acquire), blockSize.load(std::memory_order_acquire));
            padStore[index] = std::move(made);
            pads[index].store(padStore[index].get(), std::memory_order_release);
        }
        return padStore[index].get();
    }

    // The pads' sound, added into the block (before the track's effects):
    // as the track's instrument card has them hear its notes (`trackPlan`).
    // `songSeconds`: where the song is, below 0 while it stands.
    void renderPads(const cydaw::engine::PolySynthGraphPlan* trackPlan, const cydaw::midi::EventBuffer& midi, const cydaw::audio::AudioSourceChannelInfo& output,
                    const double timelineSeconds, const double songSeconds) noexcept
    {
        namespace container = cydaw::engine::instrument_container;
        std::array<RackPad*, maximumPads> playing {};
        // Each pad by its place (a layer's number), null when it is silent.
        std::array<RackPad*, maximumPads> byPlace {};
        std::size_t count = 0;
        auto layers = 0;
        auto soloed = false;
        for (std::size_t place = 0; place < maximumPads; ++place)
            if (auto* pad = pads[place].load(std::memory_order_acquire); pad != nullptr && pad->note.load(std::memory_order_relaxed) >= 0) {
                playing[count++] = pad;
                byPlace[place] = pad;
                layers = static_cast<int>(place) + 1;
                soloed = soloed || pad->solo.load(std::memory_order_relaxed);
            }
        const auto kind = trackPlan != nullptr && trackPlan->containerKind != container::Kind::none ? trackPlan->containerKind
                                                                                                    : container::Kind::drum;
        if (count == 0 || kind != container::Kind::selector)
            selectedLayer.store(-1, std::memory_order_relaxed);
        if (count == 0)
            return;
        const auto frames = output.numSamples;
        for (std::size_t index = 0; index < count; ++index)
            playing[index]->notes.clear();
        // An Instrument Layer: every layer each note in its keys and
        // velocities (the note's end to every layer of its keys), the
        // controllers to all.
        // An Instrument Selector: each note to one layer (its end where it
        // began), the controllers to all.
        if (kind == container::Kind::layer || kind == container::Kind::selector) {
            const auto& values = trackPlan->containerValues;
            const auto mode = static_cast<container::Selection>(std::clamp(static_cast<int>(values[container::mode]), 0,
                                                                            container::selectionCount - 1));
            const auto manual = std::clamp(static_cast<int>(values[container::layer]) - 1, 0, layers - 1);
            // The knob turned: it chooses (and is where a switch starts from).
            if (manual != selectorManual) {
                selectorManual = manual;
                selectorLayer = manual;
            }
            selectorLayer = std::clamp(selectorLayer, 0, layers - 1);
            const auto controllerNumber = static_cast<int>(values[container::controller]);
            const auto lowestSwitch = static_cast<int>(values[container::keyswitch]);
            const auto send = [](RackPad* pad, const std::uint8_t* data, const int size, const int at) {
                if (pad != nullptr)
                    pad->notes.addEvent(data, size, at);
            };
            for (const auto metadata : midi) {
                const auto* data = metadata.data;
                const auto size = metadata.numBytes;
                if (size < 1)
                    continue;
                const auto type = data[0] & 0xF0;
                const auto channel = data[0] & 0x0F;
                const auto isNote = (type == 0x90 || type == 0x80) && size >= 3;
                if (!isNote) {
                    if (kind == container::Kind::selector) {
                        if (mode == container::Selection::controller && type == 0xB0 && size >= 3 && data[1] == controllerNumber)
                            selectorLayer = std::min(layers - 1, data[2] * layers / 128);
                        if (mode == container::Selection::program && type == 0xC0 && size >= 2)
                            selectorLayer = data[1] % layers;
                        // Every note let go: none sounds anywhere any more.
                        if (type == 0xB0 && size >= 3 && (data[1] == 120 || data[1] == 123))
                            noteLayers[static_cast<std::size_t>(channel)].fill(-1);
                    }
                    for (std::size_t index = 0; index < count; ++index)
                        send(playing[index], data, size, metadata.samplePosition);
                    continue;
                }
                const auto key = static_cast<int>(data[1]);
                const auto on = type == 0x90 && data[2] > 0;
                if (kind == container::Kind::layer) {
                    for (std::size_t index = 0; index < count; ++index) {
                        auto* pad = playing[index];
                        if (key < pad->keyLow.load(std::memory_order_relaxed) || key > pad->keyHigh.load(std::memory_order_relaxed))
                            continue;
                        if (on && (data[2] < pad->velocityLow.load(std::memory_order_relaxed)
                                   || data[2] > pad->velocityHigh.load(std::memory_order_relaxed)))
                            continue;
                        send(pad, data, 3, metadata.samplePosition);
                    }
                    continue;
                }
                // A key switch chooses and plays nothing.
                if (mode == container::Selection::keyswitch && key >= lowestSwitch && key < lowestSwitch + layers) {
                    if (on)
                        selectorLayer = key - lowestSwitch;
                    continue;
                }
                auto& began = noteLayers[static_cast<std::size_t>(channel)][static_cast<std::size_t>(key)];
                if (!on) {
                    if (began >= 0)
                        send(byPlace[static_cast<std::size_t>(began)], data, 3, metadata.samplePosition);
                    began = -1;
                    continue;
                }
                auto chosen = selectorLayer;
                if (mode == container::Selection::manual)
                    chosen = manual;
                else if (mode == container::Selection::roundRobin) {
                    chosen = selectorTurn % layers;
                    selectorTurn = (selectorTurn + 1) % layers;
                } else if (mode == container::Selection::random && layers > 1) {
                    // Another layer than the last, at random.
                    selectorDice ^= selectorDice << 13;
                    selectorDice ^= selectorDice >> 17;
                    selectorDice ^= selectorDice << 5;
                    chosen = (selectorLayer + 1 + static_cast<int>(selectorDice % static_cast<std::uint32_t>(layers - 1))) % layers;
                }
                selectorLayer = chosen;
                // The same key still sounding elsewhere ends there first.
                if (began >= 0 && began != chosen) {
                    const std::uint8_t off[3] { static_cast<std::uint8_t>(0x80 | channel), data[1], 0 };
                    send(byPlace[static_cast<std::size_t>(began)], off, 3, metadata.samplePosition);
                }
                began = static_cast<std::int8_t>(chosen);
                send(byPlace[static_cast<std::size_t>(chosen)], data, 3, metadata.samplePosition);
            }
            if (kind == container::Kind::selector)
                selectedLayer.store(mode == container::Selection::manual ? manual : selectorLayer, std::memory_order_relaxed);
        }
        // A Drum Machine: each pad its key's notes (as its own note, or the
        // one it plays), the controllers to all; a pad's note cuts the others
        // of its group.
        for (const auto metadata : midi) {
            if (kind != container::Kind::drum)
                break;
            const auto* data = metadata.data;
            const auto size = metadata.numBytes;
            if (size < 1)
                continue;
            const auto type = data[0] & 0xF0;
            const auto isNote = (type == 0x90 || type == 0x80) && size >= 3;
            for (std::size_t index = 0; index < count; ++index) {
                auto* pad = playing[index];
                if (!isNote) {
                    pad->notes.addEvent(data, size, metadata.samplePosition);
                    continue;
                }
                if (data[1] != pad->note.load(std::memory_order_relaxed))
                    continue;
                const auto as = pad->playAs.load(std::memory_order_relaxed);
                const std::uint8_t raw[3] { data[0], static_cast<std::uint8_t>(as >= 0 ? std::min(as, 127) : data[1]), data[2] };
                pad->notes.addEvent(raw, 3, metadata.samplePosition);
                const auto group = pad->choke.load(std::memory_order_relaxed);
                if (type == 0x90 && data[2] > 0 && group > 0)
                    for (std::size_t other = 0; other < count; ++other)
                        if (other != index && playing[other]->choke.load(std::memory_order_relaxed) == group)
                            playing[other]->notes.addEvent(cydaw::midi::Message::allNotesOff((data[0] & 0x0F) + 1), metadata.samplePosition);
            }
        }
        const auto rate = std::max(1.0, synthesiser.getSampleRate());
        for (std::size_t index = 0; index < count; ++index) {
            auto* pad = playing[index];
            if (frames > pad->buffer.getNumSamples())
                continue;
            {
                // (Its voices read the plan themselves, below: one reader of
                // it at a time.)
                const auto plan = pad->plan.read();
                pad->synthesiser.advance(static_cast<double>(frames) / rate, NativeDspRuntime::sessionTempo(), plan.get(), songSeconds);
            }
            pad->buffer.clear(0, frames);
            pad->synthesiser.renderNextBlock(pad->buffer, pad->notes, 0, frames);
            (void) pad->effects.process(pad->buffer, 0, frames, timelineSeconds);
            const auto audible = !pad->muted.load(std::memory_order_relaxed)
                                 && (!soloed || pad->solo.load(std::memory_order_relaxed));
            const auto gain = audible ? pad->gain.load(std::memory_order_relaxed) : 0.0f;
            const auto pan = std::clamp(pad->pan.load(std::memory_order_relaxed), -1.0f, 1.0f);
            const auto left = gain * std::min(1.0f, 1.0f - pan);
            const auto right = gain * std::min(1.0f, 1.0f + pan);
            // A level just changed glides from the one heard, over the block.
            const auto add = [&](const int channel, const float level) {
                auto& heard = pad->heard[static_cast<std::size_t>(channel)];
                const auto before = std::exchange(heard, level);
                if (before >= 0.0f && before != level) {
                    pad->buffer.applyGainRamp(channel, 0, frames, before, level);
                    output.buffer->addFrom(channel, output.startSample, pad->buffer, channel, 0, frames, 1.0f);
                    return pad->buffer.getMagnitude(channel, 0, frames);
                }
                output.buffer->addFrom(channel, output.startSample, pad->buffer, channel, 0, frames, level);
                return pad->buffer.getMagnitude(channel, 0, frames) * level;
            };
            auto peak = 0.0f;
            const auto channels = output.buffer->getNumChannels();
            if (channels > 0)
                peak = std::max(peak, add(0, left));
            if (channels > 1)
                peak = std::max(peak, add(1, right));
            const auto falling = pad->peak.load(std::memory_order_relaxed) * std::pow(0.5f, static_cast<float>(frames) / static_cast<float>(rate * 0.15));
            pad->peak.store(std::max(peak, falling), std::memory_order_relaxed);
        }
    }

    std::atomic<int> blockSize { 512 };
    std::atomic<double> sampleRateHz { 48'000.0 };
    PlanSynthesiser synthesiser;
    AudioTrackController& owner;
    cydaw::midi::MessageCollector& collector;
    cydaw::midi::EventBuffer blockMidi_;
    cydaw::midi::EventBuffer incomingMidi_;
    cydaw::midi::LiveChannels liveChannels;
    cydaw::midi::KeyboardState& keyboard;
    const cydaw::audio::TransportGate* gate {};
    GainPanAudioSource* fader {};
    cydaw::audio::TransportControl control;
    std::array<cydaw::realtime::RtPublisher<Part>, slots> parts;
    cydaw::realtime::RtPublisher<Order> orders;
    std::atomic<std::uint64_t> askedOrder {};
    std::atomic<std::uint64_t> obeyedOrder {};
    std::atomic<std::size_t> playedSlot {};
    // The control thread's: the slot of the part it gave last, how many it
    // made.
    std::size_t wanted {};
    std::uint64_t partCount {};
    // The audio thread's: which part it plays and where, what waits, the
    // notes its clips hold.
    std::size_t slot {};
    std::int64_t frame {};
    bool running {};
    bool letGo {};
    bool chase {};
    bool edited {};
    Order due;
    std::uint64_t takenOrder {};
    std::uint64_t partNumber {};
    double partBeat {}; // of the part played, as it was written
    std::array<HeldNote, 256> heldNotes {};
    std::size_t heldCount {};
    // The last value its clips sent of each controller, -1: none that is
    // known to hold; the channels a pedal goes to.
    std::array<int, controllers::count> sentControllers = [] {
        std::array<int, controllers::count> none {};
        none.fill(-1);
        return none;
    }();
    int controllerChannels { 1 };
    // Those the hand moves while they are recorded, a bit each (the control
    // thread's to say).
    std::array<std::atomic<std::uint64_t>, 3> handControllers {};
    // CC 11 as a level: where it is, where it goes; whether something else
    // reads it.
    float expressionNow { 1.0f };
    float expressionWanted { 1.0f };
    std::atomic<bool> expressionRead {};
    int effectFrames { 512 };
    // Where the block it has just played lies, and the blocks before.
    cydaw::audio::BlockTimeline timeline;
    cydaw::audio::TimelineTrail trail;
    // Asked by who changed its instrument: the notes it is in the middle of
    // again.
    std::atomic<bool> needsChase {};
    // The notes' chance: a roll each time one comes (the audio thread's).
    std::uint32_t chanceSeed { 0x9e3779b9u };
    std::atomic<bool> needsAllNotesOff {};
    std::atomic<bool> liveInput {};
    // The notes and pedals the live input holds (audio thread only).
    std::array<std::bitset<128>, 16> liveHeld {};
    std::bitset<16> liveSustain {};
    std::atomic<bool> needsLiveNotesOff {};
    // The MIDI keyboards' collector as well as its own (the simulator's).
    std::atomic<cydaw::midi::MessageCollector*> hardware {};
    // The notes its clips played (a counter, for the lights).
    std::atomic<std::uint32_t> clipNotes {};
    // Its notes on their way to its MIDI output.
    std::shared_ptr<TrackMidiOut> outQueue { std::make_shared<TrackMidiOut>() };
    // Its instrument is a hardware synth (an External Synth card).
    std::atomic<bool> external {};
    ExternalSynthReturn externalSynth;
    int knobsAt {}; // where the piece being processed starts in the block
};

struct AudioTrackController::MidiPlaybackTrack final {
    MidiPlaybackTrack(AudioTrackController& controller,
                      const std::uint64_t trackId,
                      cydaw::base::Text trackName,
                      cydaw::midi::MessageCollector& collector,
                      cydaw::midi::KeyboardState& keyboard)
        : id(trackId), name(std::move(trackName)),
          synth(controller, collector, keyboard),
          gainPanSource(synth, synth.timeline),
          latencySource(gainPanSource)
    {
        synth.follow(controller.gate_, gainPanSource);
        gainPanSource.setGate(&controller.gate_);
    }

    std::uint64_t id {};
    cydaw::base::Text name;
    // What it hears while it is the live track, and where its notes also go.
    std::vector<cydaw::base::Text> midiInputs { AudioTrackController::allMidiInputs };
    cydaw::base::Text midiOutput;
    std::optional<ExternalSynthSetup> externalSynth;
    float gainDb {};
    float pan {};
    bool muted {};
    bool solo {};
    bool armed {};
    std::vector<AutomationPoint> automation;
    // Its arrangement clips' volume lanes laid over its own, when they have some.
    std::optional<std::vector<AutomationPoint>> clipVolume;
    // What the graph puts after the instrument, kept so the project can be
    // saved and queried without asking the audio thread.
    cydaw::engine::NativeDspGraph effectGraph;
    std::uint64_t nextAutomationId { 1 };
    // The launcher's clip it plays, or will once its boundary comes
    // (`before`: what plays until then), and the clip its editor plays.
    struct Launched {
        int scene { -1 };
        std::uint64_t clipId {};
        double startSeconds {};
        double endSeconds {};
        double bpm {}; // the tempo its times are at
    };
    Launched launched;
    Launched before;
    // What is asked for is only the same clip at the tempo to come.
    bool retuned {};
    std::uint64_t editorClipId {};

    // What plays now, and what is asked for (scene -2: a stop).
    [[nodiscard]] const Launched& current() const noexcept { return synth.orderPending() ? before : launched; }
    void ask(const Launched& next)
    {
        if (!synth.orderPending())
            before = launched;
        launched = next;
        retuned = false;
    }
    // The end of its arrangement's last note.
    double contentSeconds {};
    // Its notes changed during a batch (endMidiBatch publishes them).
    bool sequencePending {};
    std::vector<MidiClip> clips;
    MidiSynthEngine synth;
    GainPanAudioSource gainPanSource;
    LatencyCompensatingAudioSource latencySource;
};

// ---- The workshop's simulator ---------------------------------------------------------------

// A device tried on its own. An effect hears a test signal made here, block
// by block; an instrument plays a looped pattern and the on-screen keyboard
// through the same synthesiser the MIDI tracks use. The result goes into the
// master's mixer with the tracks, which the workshop leaves stopped.
struct AudioTrackController::Simulation final : public cydaw::audio::AudioSource {
    struct Sample {
        cydaw::audio::SampleBuffer<float> audio;
        double sampleRate { 44'100.0 };
    };

    explicit Simulation(AudioTrackController& controller) : synth(controller, collector, keyboard)
    {
        samples.store(std::make_shared<const Sample>());
    }

    void prepareToPlay(const int samplesPerBlockExpected, const double sampleRate) override
    {
        rate = std::max(1.0, sampleRate);
        blockSize.store(std::max(1, samplesPerBlockExpected), std::memory_order_release);
        sampleRateHz.store(rate, std::memory_order_release);
        synth.prepareToPlay(samplesPerBlockExpected, sampleRate);
        effect.prepare(rate, std::max(1, samplesPerBlockExpected), 2);
        side.setSize(2, std::max(1, samplesPerBlockExpected), false, false, true);
        collector.reset(rate);
    }

    void releaseResources() override { synth.releaseResources(); }

    void getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& output) override
    {
        output.clearActiveBufferRegion();
        if (!active.load(std::memory_order_acquire) || output.buffer == nullptr || output.numSamples <= 0)
            return;
        auto& buffer = *output.buffer;
        const auto start = output.startSample;
        const auto count = output.numSamples;
        const auto playingNow = playing.load(std::memory_order_acquire);
        // An audition plays its signal once; its clock runs on over the tail.
        const auto once = playFor.load(std::memory_order_relaxed);
        const auto running = playingNow && (once <= 0.0 || seconds.load(std::memory_order_relaxed) < once);
        if (restart.exchange(false, std::memory_order_acq_rel)) {
            phases.fill(0.0);
            lastStep = -1;
            kick = snare = snareTone = hat = click = 0.0f;
            samplePosition = 0.0;
            sidePhase = 0.0;
            sideKick = sideKickPitch = 0.0f;
            sideLastBeat = -1;
        }
        const auto at = seconds.load(std::memory_order_relaxed);
        if (instrument.load(std::memory_order_acquire)) {
            // Its other inputs after its voices.
            const auto* other = sideInput(buffer, start, count, at, running, true);
            const std::array<const cydaw::audio::SampleBuffer<float>*, RoutedInputReceiver::maximumBuses> buses { nullptr, other, other, other };
            synth.setRoutedInputs(buses.data(), count);
            synth.getNextAudioBlock(output);
            synth.setRoutedInputs(nullptr, 0);
        } else {
            if (running)
                generate(buffer, start, count, at);
            const auto* other = sideInput(buffer, start, count, at, running, false);
            const std::array<const cydaw::audio::SampleBuffer<float>*, NativeDspRuntime::maximumExtraInputs> buses { other, other, other };
            effect.setExtraInputs(buses.data(), buses.size());
            (void) effect.process(buffer, start, count, at);
            if (monoOutput.load(std::memory_order_relaxed) && buffer.getNumChannels() > 1)
                buffer.copyFrom(1, start, buffer, 0, start, count);
        }
        if (playingNow)
            seconds.store(at + static_cast<double>(count) / rate, std::memory_order_relaxed);
        const auto fading = fade.load(std::memory_order_acquire);
        const auto gain = fading ? 0.0f : outputGain.load(std::memory_order_relaxed);
        auto peak = 0.0f;
        for (auto channel = 0; channel < buffer.getNumChannels(); ++channel) {
            buffer.applyGainRamp(channel, start, count, lastGain, gain);
            peak = std::max(peak, buffer.getMagnitude(channel, start, count));
        }
        lastGain = gain;
        auto previous = outputPeak.load(std::memory_order_relaxed);
        while (peak > previous && !outputPeak.compare_exchange_weak(previous, peak, std::memory_order_relaxed)) {
        }
        if (once <= 0.0)
            return;
        // It ends faded out, once its tail is silent, or at its longest.
        quiet = peak < 0.0003f ? quiet + static_cast<double>(count) / rate : 0.0;
        if (fading) {
            playing.store(false, std::memory_order_relaxed);
            active.store(false, std::memory_order_release);
        } else if (at > once && (quiet > 0.4 || at > once + tailFor.load(std::memory_order_relaxed))) {
            fade.store(true, std::memory_order_release);
        }
    }

    // ---- The sources, on the audio thread ----
    float white() noexcept
    {
        noiseState ^= noiseState << 13;
        noiseState ^= noiseState >> 17;
        noiseState ^= noiseState << 5;
        return static_cast<float>(noiseState) / 2'147'483'648.0f - 1.0f;
    }

    static double noteHz(const int note) noexcept { return 440.0 * std::pow(2.0, (note - 69) / 12.0); }

    // What the device's other inputs hear this block, from 0, or null.
    const cydaw::audio::SampleBuffer<float>* sideInput(const cydaw::audio::SampleBuffer<float>& buffer, const int start, const int count,
                                              const double at, const bool running, const bool forInstrument) noexcept
    {
        const auto kind = static_cast<SimulationSideSource>(sideSource.load(std::memory_order_relaxed));
        if (kind == SimulationSideSource::silence || count > side.getNumSamples())
            return nullptr;
        if (kind == SimulationSideSource::same) {
            // An instrument has no source to share.
            if (forInstrument)
                return nullptr;
            for (auto channel = 0; channel < 2; ++channel)
                side.copyFrom(channel, 0, buffer, std::min(channel, buffer.getNumChannels() - 1), start, count);
            return &side;
        }
        if (!running)
            return nullptr;
        // A kick on every beat, at the source's level.
        constexpr auto twoPi = 6.283185307179586;
        const auto beat = 60.0 / std::max(20.0, NativeDspRuntime::sessionTempo());
        const auto level = sourceGain.load(std::memory_order_relaxed);
        const auto decay = [this](const double seconds) { return static_cast<float>(std::exp(-1.0 / (seconds * rate))); };
        const auto kickDecay = decay(0.28);
        const auto pitchDecay = decay(0.035);
        auto* left = side.getWritePointer(0);
        auto* right = side.getWritePointer(1);
        for (auto index = 0; index < count; ++index) {
            const auto t = at + static_cast<double>(index) / rate;
            if (const auto step = static_cast<long long>(t / beat); step != sideLastBeat) {
                sideLastBeat = step;
                sideKick = 1.0f;
                sideKickPitch = 1.0f;
            }
            sidePhase = std::fmod(sidePhase + twoPi * (48.0 + 110.0 * static_cast<double>(sideKickPitch)) / rate, twoPi);
            const auto value = static_cast<float>(std::sin(sidePhase)) * sideKick * 0.9f * level;
            sideKick *= kickDecay;
            sideKickPitch *= pitchDecay;
            left[index] = right[index] = value;
        }
        return &side;
    }

    void generate(cydaw::audio::SampleBuffer<float>& buffer, const int start, const int count, const double at) noexcept
    {
        const auto kind = static_cast<SimulationSource>(source.load(std::memory_order_relaxed));
        const auto level = sourceGain.load(std::memory_order_relaxed);
        const auto tone = static_cast<double>(toneHz.load(std::memory_order_relaxed));
        const auto beat = 60.0 / std::max(20.0, NativeDspRuntime::sessionTempo());
        auto* left = buffer.getWritePointer(0, start);
        auto* right = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1, start) : nullptr;
        const auto loaded = samples.read();
        const auto* sample = kind == SimulationSource::sample && loaded != nullptr && loaded->audio.getNumSamples() > 1
                                 ? &*loaded : nullptr;
        constexpr auto twoPi = 6.283185307179586;
        // Am, F, C, G: a bar each, three voices and the bass.
        static constexpr int chords[4][4] = { { 45, 57, 60, 64 }, { 41, 57, 60, 65 }, { 48, 55, 60, 64 }, { 43, 55, 59, 62 } };
        for (auto index = 0; index < count; ++index) {
            const auto t = at + static_cast<double>(index) / rate;
            auto l = 0.0f;
            auto r = 0.0f;
            switch (kind) {
            case SimulationSource::sine: {
                const auto value = static_cast<float>(std::sin(phases[0])) * 0.5f;
                phases[0] = std::fmod(phases[0] + twoPi * tone / rate, twoPi);
                l = r = value;
                break;
            }
            case SimulationSource::noise:
                l = white() * 0.35f;
                r = white() * 0.35f;
                break;
            case SimulationSource::pinkNoise: {
                // Paul Kellet's filter, one per side.
                for (auto side = 0; side < 2; ++side) {
                    auto* b = pink[static_cast<std::size_t>(side)].data();
                    const auto w = white();
                    b[0] = 0.99886f * b[0] + w * 0.0555179f;
                    b[1] = 0.99332f * b[1] + w * 0.0750759f;
                    b[2] = 0.96900f * b[2] + w * 0.1538520f;
                    b[3] = 0.86650f * b[3] + w * 0.3104856f;
                    b[4] = 0.55000f * b[4] + w * 0.5329522f;
                    b[5] = -0.7616f * b[5] - w * 0.0168980f;
                    const auto value = (b[0] + b[1] + b[2] + b[3] + b[4] + b[5] + b[6] + w * 0.5362f) * 0.06f;
                    b[6] = w * 0.115926f;
                    (side == 0 ? l : r) = value;
                }
                break;
            }
            case SimulationSource::chords: {
                const auto bar = static_cast<long long>(t / (beat * 4.0));
                const auto inBar = t - static_cast<double>(bar) * beat * 4.0;
                const auto& chord = chords[static_cast<std::size_t>(bar % 4)];
                const auto envelope = static_cast<float>(std::min(1.0, inBar / 0.02) * std::min(1.0, (beat * 4.0 - inBar) / 0.05));
                for (std::size_t voice = 0; voice < 4; ++voice) {
                    const auto saw = static_cast<float>(phases[voice] / twoPi * 2.0 - 1.0);
                    phases[voice] = std::fmod(phases[voice] + twoPi * noteHz(chord[voice]) * (voice == 0 ? 1.0 : 1.0015) / rate, twoPi);
                    const auto pan = voice == 1 ? 0.25f : voice == 3 ? 0.75f : 0.5f;
                    l += saw * (1.0f - pan) * 0.3f;
                    r += saw * pan * 0.3f;
                }
                // Softened: a one-pole low-pass near 2 kHz.
                const auto coefficient = static_cast<float>(1.0 - std::exp(-twoPi * 2'000.0 / rate));
                smooth[0] += coefficient * (l * envelope - smooth[0]);
                smooth[1] += coefficient * (r * envelope - smooth[1]);
                l = smooth[0];
                r = smooth[1];
                break;
            }
            case SimulationSource::drums: {
                const auto step = static_cast<long long>(t / (beat * 0.25));
                if (step != lastStep) {
                    lastStep = step;
                    const auto inBar = static_cast<int>(step % 16);
                    if (inBar % 4 == 0) {
                        kick = 1.0f;
                        kickPitch = 1.0f;
                    }
                    if (inBar == 4 || inBar == 12) {
                        snare = 1.0f;
                        snareTone = 1.0f;
                    }
                    if (inBar % 2 == 0)
                        hat = inBar % 4 == 2 ? 0.9f : 0.45f;
                    hatOpen = inBar == 14;
                }
                const auto kickHz = 48.0 + 110.0 * static_cast<double>(kickPitch);
                phases[0] = std::fmod(phases[0] + twoPi * kickHz / rate, twoPi);
                const auto kickValue = static_cast<float>(std::sin(phases[0])) * kick * 0.9f;
                phases[1] = std::fmod(phases[1] + twoPi * 185.0 / rate, twoPi);
                const auto noise = white();
                const auto snareValue = noise * snare * 0.45f + static_cast<float>(std::sin(phases[1])) * snareTone * 0.35f;
                const auto bright = noise - hatLast;
                hatLast = noise;
                const auto hatValue = bright * hat * 0.18f;
                const auto decay = [this](const double seconds) {
                    return static_cast<float>(std::exp(-1.0 / (seconds * rate)));
                };
                kick *= decay(0.28);
                kickPitch *= decay(0.035);
                snare *= decay(0.12);
                snareTone *= decay(0.05);
                hat *= decay(hatOpen ? 0.22 : 0.035);
                l = kickValue + snareValue + hatValue * 0.8f;
                r = kickValue + snareValue + hatValue * 1.2f;
                break;
            }
            case SimulationSource::pulse: {
                const auto step = static_cast<long long>(t / beat);
                if (step != lastStep) {
                    lastStep = step;
                    click = 1.0f;
                    phases[0] = 0.0;
                }
                phases[0] = std::fmod(phases[0] + twoPi * 1'000.0 / rate, twoPi);
                l = r = static_cast<float>(std::sin(phases[0])) * click * 0.7f;
                click *= static_cast<float>(std::exp(-1.0 / (0.006 * rate)));
                break;
            }
            case SimulationSource::sample:
                if (sample != nullptr) {
                    const auto length = sample->audio.getNumSamples();
                    const auto at0 = static_cast<int>(samplePosition);
                    const auto fraction = static_cast<float>(samplePosition - at0);
                    const auto at1 = (at0 + 1) % length;
                    const auto read = [&](const int channel) {
                        const auto* data = sample->audio.getReadPointer(std::min(channel, sample->audio.getNumChannels() - 1));
                        return data[at0] + (data[at1] - data[at0]) * fraction;
                    };
                    l = read(0);
                    r = read(1);
                    samplePosition += sample->sampleRate / rate;
                    if (samplePosition >= length)
                        samplePosition = std::fmod(samplePosition, static_cast<double>(length));
                }
                break;
            case SimulationSource::none:
                break;
            }
            left[index] = l * level;
            if (right != nullptr)
                right[index] = r * level;
        }
    }

    cydaw::midi::MessageCollector collector;
    cydaw::midi::KeyboardState keyboard;
    MidiSynthEngine synth;
    NativeDspRuntime effect;
    cydaw::realtime::RtPublisher<Sample> samples;
    std::atomic<bool> active {};
    std::atomic<bool> playing {};
    std::atomic<bool> restart {};
    std::atomic<bool> instrument {};
    std::atomic<bool> monoOutput {};
    std::atomic<int> source { static_cast<int>(SimulationSource::chords) };
    std::atomic<int> sideSource { static_cast<int>(SimulationSideSource::same) };
    std::atomic<float> sourceGain { 0.25f };
    std::atomic<float> toneHz { 220.0f };
    std::atomic<float> outputGain { 1.0f };
    std::atomic<float> outputPeak {};
    std::atomic<double> seconds {};
    std::atomic<int> blockSize { 512 };
    std::atomic<double> sampleRateHz { 48'000.0 };
    // An audition: how long it plays, how long it may ring, let go of.
    std::atomic<double> playFor {};
    std::atomic<double> tailFor {};
    std::atomic<bool> fade {};
    double quiet {};
    // The audio thread's own.
    double rate { 48'000.0 };
    float lastGain { 1.0f };
    std::array<double, 4> phases {};
    std::array<std::array<float, 7>, 2> pink {};
    std::array<float, 2> smooth {};
    std::uint32_t noiseState { 0x2545F491u };
    long long lastStep { -1 };
    float kick {};
    float kickPitch {};
    float snare {};
    float snareTone {};
    float hat {};
    float hatLast {};
    bool hatOpen {};
    float click {};
    double samplePosition {};
    // The other inputs' sound, and their kick.
    cydaw::audio::SampleBuffer<float> side;
    double sidePhase {};
    float sideKick {};
    float sideKickPitch {};
    long long sideLastBeat { -1 };
};

void AudioTrackController::setSimulationActive(const bool active) noexcept
{
    simulation_->active.store(active, std::memory_order_release);
    applySimulationMidi();
    if (!active)
        setSimulationPlaying(false);
}

bool AudioTrackController::isSimulationActive() const noexcept
{
    return simulation_->active.load(std::memory_order_acquire);
}

void AudioTrackController::setSimulationPlaying(const bool playing) noexcept
{
    if (playing) {
        simulation_->seconds.store(0.0, std::memory_order_relaxed);
        simulation_->restart.store(true, std::memory_order_release);
        simulation_->synth.setPosition(0.0);
    }
    simulation_->playing.store(playing, std::memory_order_release);
    simulation_->synth.setPlaying(playing && !simulationPattern_.empty());
}

bool AudioTrackController::isSimulationPlaying() const noexcept
{
    return simulation_->playing.load(std::memory_order_acquire);
}

double AudioTrackController::simulationSeconds() const noexcept
{
    return simulation_->seconds.load(std::memory_order_relaxed);
}

cydaw::base::Result AudioTrackController::setSimulationEffect(const cydaw::engine::NativeDspGraph& graph, const bool monoOutput)
{
    simulation_->effect.configure(simulation_->sampleRateHz.load(std::memory_order_acquire),
                                  simulation_->blockSize.load(std::memory_order_acquire), 2);
    const auto result = simulation_->effect.setGraph(graph);
    simulation_->monoOutput.store(monoOutput, std::memory_order_release);
    simulation_->instrument.store(false, std::memory_order_release);
    applySimulationMidi();
    return result;
}

cydaw::base::Result AudioTrackController::setSimulationInstrument(const cydaw::engine::PolySynthGraphPlan& plan,
                                                           const cydaw::engine::NativeDspGraph& chain,
                                                           std::vector<cydaw::engine::PolyVoiceModulation> modulations)
{
    auto& synth = simulation_->synth;
    synth.setInstrumentGraph(plan);
    synth.voiceModulations.store(
        std::make_shared<const std::vector<cydaw::engine::PolyVoiceModulation>>(std::move(modulations)));
    const auto result = synth.updateEffectParameters(chain).wasOk() ? cydaw::base::Result::ok() : synth.setEffectGraph(chain);
    simulation_->instrument.store(true, std::memory_order_release);
    applySimulationMidi();
    return result;
}

cydaw::base::Result AudioTrackController::updateSimulationParameters(const cydaw::engine::NativeDspGraph& graph)
{
    return simulation_->instrument.load(std::memory_order_acquire) ? simulation_->synth.updateEffectParameters(graph)
                                                                   : simulation_->effect.updateParameters(graph);
}

void AudioTrackController::setSimulationSideSource(const SimulationSideSource source) noexcept
{
    simulation_->sideSource.store(static_cast<int>(source), std::memory_order_relaxed);
}

void AudioTrackController::setSimulationSource(const SimulationSource source, const float levelDb, const float toneHz) noexcept
{
    simulation_->source.store(static_cast<int>(source), std::memory_order_relaxed);
    simulation_->sourceGain.store(cydaw::audio::Decibels::decibelsToGain(cydaw::base::limit(-60.0f, 6.0f, levelDb), -60.0f),
                                  std::memory_order_relaxed);
    simulation_->toneHz.store(cydaw::base::limit(20.0f, 20'000.0f, toneHz), std::memory_order_relaxed);
}

cydaw::base::Result AudioTrackController::setSimulationSample(const cydaw::base::File& file)
{
    return readSimulationSample(formatManager_, file, *simulation_);
}

cydaw::base::Result AudioTrackController::setAuditionSample(const cydaw::base::File& file)
{
    return readSimulationSample(formatManager_, file, *libraryAudition_);
}

cydaw::base::Result AudioTrackController::startAudition(Audition audition)
{
    auto& heard = *libraryAudition_;
    if (heard.active.load(std::memory_order_acquire))
        return cydaw::base::Result::fail("an audition still sounds");
    // Silent now: nothing of the last one stays (its voices, its tail).
    const auto block = heard.blockSize.load(std::memory_order_acquire);
    const auto rate = heard.sampleRateHz.load(std::memory_order_acquire);
    heard.synth.releaseResources();
    heard.prepareToPlay(block, rate);
    auto result = cydaw::base::Result::ok();
    if (audition.instrument) {
        if (audition.plan == nullptr)
            return cydaw::base::Result::fail("an instrument needs its voices");
        heard.synth.setInstrumentGraph(*audition.plan);
        heard.synth.voiceModulations.store(
            std::make_shared<const std::vector<cydaw::engine::PolyVoiceModulation>>(std::move(audition.modulations)));
        result = heard.synth.setEffectGraph(audition.chain);
    } else {
        heard.effect.configure(rate, block, 2);
        result = heard.effect.setGraph(audition.chain);
        heard.source.store(static_cast<int>(audition.source), std::memory_order_relaxed);
        heard.sourceGain.store(cydaw::audio::Decibels::decibelsToGain(cydaw::base::limit(-60.0f, 6.0f, audition.sourceDb), -60.0f),
                               std::memory_order_relaxed);
    }
    if (result.failed())
        return result;
    heard.instrument.store(audition.instrument, std::memory_order_release);
    heard.monoOutput.store(audition.monoOutput, std::memory_order_release);
    const auto beat = 60.0 / std::max(1.0, tempoBpm_);
    const auto length = std::max(0.25, audition.lengthBeats) * beat;
    auto scheduled = std::make_shared<std::vector<MidiSynthEngine::ScheduledNote>>();
    for (const auto& note : audition.notes)
        scheduled->push_back({ cydaw::base::limit(0, 127, note.noteNumber), note.startBeats * beat,
                               (note.startBeats + std::max(0.01, note.lengthBeats)) * beat,
                               cydaw::base::limit(0.01f, 1.0f, note.velocity) });
    std::ranges::stable_sort(*scheduled, {}, &MidiSynthEngine::ScheduledNote::startSeconds);
    const auto end = length + std::max(0.0, audition.tailSeconds) + 1.0;
    heard.synth.setPart(std::move(scheduled), { .endSeconds = end, .loopEndSeconds = end, .looping = false, .beatSeconds = beat });
    heard.playFor.store(length, std::memory_order_relaxed);
    heard.tailFor.store(std::max(0.0, audition.tailSeconds), std::memory_order_relaxed);
    heard.fade.store(false, std::memory_order_relaxed);
    heard.quiet = 0.0;
    heard.lastGain = heard.outputGain.load(std::memory_order_relaxed);
    heard.seconds.store(0.0, std::memory_order_relaxed);
    heard.restart.store(true, std::memory_order_release);
    heard.synth.setPosition(0.0);
    heard.synth.setPlaying(audition.instrument);
    heard.playing.store(true, std::memory_order_release);
    heard.active.store(true, std::memory_order_release);
    return cydaw::base::Result::ok();
}

void AudioTrackController::stopAudition() noexcept
{
    libraryAudition_->fade.store(true, std::memory_order_release);
}

bool AudioTrackController::isAuditioning() const noexcept
{
    return libraryAudition_->active.load(std::memory_order_acquire);
}

double AudioTrackController::auditionProgress() const noexcept
{
    const auto length = libraryAudition_->playFor.load(std::memory_order_relaxed);
    return length > 0.0 ? std::clamp(libraryAudition_->seconds.load(std::memory_order_relaxed) / length, 0.0, 1.0) : 0.0;
}

void AudioTrackController::clearAudition()
{
    if (isAuditioning())
        return;
    libraryAudition_->synth.setPart(std::make_shared<std::vector<MidiSynthEngine::ScheduledNote>>(), {});
    libraryAudition_->synth.setInstrumentGraph({});
    (void) libraryAudition_->synth.setEffectGraph({});
    (void) libraryAudition_->effect.setGraph({});
    libraryAudition_->samples.store(std::make_shared<const Simulation::Sample>());
}

float AudioTrackController::takeAuditionPeak() noexcept
{
    return libraryAudition_->outputPeak.exchange(0.0f, std::memory_order_relaxed);
}

cydaw::base::Result AudioTrackController::readSimulationSample(cydaw::audio::AudioFormatManager& formats, const cydaw::base::File& file,
                                                              Simulation& simulation)
{
    std::unique_ptr<cydaw::audio::AudioFormatReader> reader(formats.createReaderFor(file));
    if (reader == nullptr)
        return cydaw::base::Result::fail("unreadable audio file: " + file.getFileName());
    const auto length = static_cast<int>(std::min<std::int64_t>(reader->lengthInSamples,
                                                               static_cast<std::int64_t>(reader->sampleRate * 300.0)));
    if (length < 2)
        return cydaw::base::Result::fail("empty audio file: " + file.getFileName());
    auto sample = std::make_shared<Simulation::Sample>();
    sample->sampleRate = reader->sampleRate > 0.0 ? reader->sampleRate : 44'100.0;
    sample->audio.setSize(static_cast<int>(std::clamp<unsigned int>(reader->numChannels, 1u, 2u)), length);
    reader->read(&sample->audio, 0, length, 0, true, true);
    simulation.samples.store(std::move(sample));
    return cydaw::base::Result::ok();
}

void AudioTrackController::setSimulationPattern(std::vector<SimulationNote> notes, const double lengthBeats)
{
    simulationPattern_ = std::move(notes);
    simulationPatternBeats_ = std::max(0.25, lengthBeats);
    publishSimulationPattern();
    simulation_->synth.setPlaying(simulation_->playing.load(std::memory_order_acquire) && !simulationPattern_.empty());
}

void AudioTrackController::publishSimulationPattern()
{
    const auto beat = 60.0 / std::max(1.0, tempoBpm_);
    auto scheduled = std::make_shared<std::vector<MidiSynthEngine::ScheduledNote>>();
    for (const auto& note : simulationPattern_)
        scheduled->push_back({ cydaw::base::limit(0, 127, note.noteNumber), note.startBeats * beat,
                               (note.startBeats + std::max(0.01, note.lengthBeats)) * beat,
                               cydaw::base::limit(0.01f, 1.0f, note.velocity) });
    const auto length = simulationPatternBeats_ * beat;
    auto& synth = simulation_->synth;
    std::ranges::stable_sort(*scheduled, {}, &MidiSynthEngine::ScheduledNote::startSeconds);
    synth.setPart(std::move(scheduled), { .endSeconds = length, .loopEndSeconds = length, .looping = true, .beatSeconds = beat });
}

bool AudioTrackController::simulationTakesMidi() const noexcept
{
    return simulation_ != nullptr && simulation_->active.load(std::memory_order_acquire)
           && simulation_->instrument.load(std::memory_order_acquire);
}

void AudioTrackController::applySimulationMidi() noexcept
{
    const auto takes = simulationTakesMidi();
    simulation_->synth.setLiveInput(takes);
    simulation_->synth.hardware.store(takes ? &midiCollector_ : nullptr, std::memory_order_release);
    refreshMidiInputs();
}

std::uint64_t AudioTrackController::midiInputTrackId() const noexcept
{
    const auto selected = liveMidiTrackId_.load(std::memory_order_acquire);
    if (armFollowsMidiInput_)
        return selected;
    // Recording: the track recorded. Else an armed track (the selected one
    // when it is armed), else the selected track.
    if (midiRecordingActive_.load(std::memory_order_acquire) && midiRecordingTrackId_ != 0)
        return midiRecordingTrackId_;
    std::uint64_t firstArmed {};
    for (const auto& track : midiTracks_)
        if (track->armed) {
            if (track->id == selected)
                return selected;
            if (firstArmed == 0)
                firstArmed = track->id;
        }
    return firstArmed != 0 ? firstArmed : selected;
}

void AudioTrackController::refreshMidiInputs() noexcept
{
    const auto takes = simulationTakesMidi();
    const auto target = midiInputTrackId();
    for (auto& track : midiTracks_)
        track->synth.setLiveInput(!takes && track->id == target);
    // What the live track hears (the simulator: everything).
    auto route = std::make_shared<LiveMidiRoute>();
    route->trackId = takes ? 0 : target;
    if (!takes)
        for (const auto& track : midiTracks_)
            if (track->id == target) {
                route->all = std::find(track->midiInputs.begin(), track->midiInputs.end(), cydaw::base::Text(allMidiInputs)) != track->midiInputs.end();
                route->keyboard = route->all
                                  || std::find(track->midiInputs.begin(), track->midiInputs.end(), cydaw::base::Text(computerKeyboardInput))
                                         != track->midiInputs.end();
                for (const auto& input : track->midiInputs)
                    if (input != allMidiInputs && input != computerKeyboardInput)
                        route->devices.push_back(input);
            }
    std::shared_ptr<const LiveMidiRoute> shared = std::move(route);
    const cydaw::base::SpinLock::ScopedLockType hold(midiGateLock_);
    liveRoute_.swap(shared);
}

void AudioTrackController::countMidiSource(const cydaw::base::Text& identifier) noexcept
{
    midiInCount_.fetch_add(1, std::memory_order_relaxed);
    const auto key = static_cast<std::uint64_t>(identifier.hashCode64()) | 1u;
    for (auto& slot : midiSources_) {
        auto current = slot.key.load(std::memory_order_acquire);
        if (current == 0) {
            std::uint64_t expected {};
            if (slot.key.compare_exchange_strong(expected, key, std::memory_order_acq_rel))
                current = key;
            else
                current = expected;
        }
        if (current == key) {
            slot.count.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}

std::uint32_t AudioTrackController::midiInputActivity(const cydaw::base::Text& identifier) const noexcept
{
    const auto key = static_cast<std::uint64_t>(identifier.hashCode64()) | 1u;
    for (const auto& slot : midiSources_)
        if (slot.key.load(std::memory_order_acquire) == key)
            return slot.count.load(std::memory_order_relaxed);
    return 0;
}

std::uint32_t AudioTrackController::computerKeyboardActivity() const noexcept
{
    return keyboardCount_.load(std::memory_order_relaxed);
}

std::uint32_t AudioTrackController::midiInActivity() const noexcept
{
    return midiInCount_.load(std::memory_order_relaxed);
}

std::uint32_t AudioTrackController::midiOutActivity() const noexcept
{
    return midiOutCount_.load(std::memory_order_relaxed);
}

std::uint32_t AudioTrackController::midiTrackClipActivity(const std::uint64_t trackId) const noexcept
{
    for (const auto& track : midiTracks_)
        if (track->id == trackId)
            return track->synth.clipNotes.load(std::memory_order_relaxed);
    return 0;
}

bool AudioTrackController::midiTrackHearsInputs(const std::uint64_t trackId) const noexcept
{
    return !simulationTakesMidi() && trackId != 0 && midiInputTrackId() == trackId;
}

void AudioTrackController::setMidiTrackInputs(const std::uint64_t trackId, std::vector<cydaw::base::Text> inputs)
{
    // Every input holds the computer's keyboard: it is not listed twice.
    if (std::find(inputs.begin(), inputs.end(), cydaw::base::Text(allMidiInputs)) != inputs.end())
        std::erase(inputs, cydaw::base::Text(computerKeyboardInput));
    std::vector<cydaw::base::Text> unique;
    for (auto& input : inputs)
        if (std::find(unique.begin(), unique.end(), input) == unique.end())
            unique.push_back(std::move(input));
    inputs = std::move(unique);
    for (auto& track : midiTracks_)
        if (track->id == trackId)
            track->midiInputs = std::move(inputs);
    refreshMidiInputs();
}

std::vector<cydaw::base::Text> AudioTrackController::midiTrackInputs(const std::uint64_t trackId) const
{
    for (const auto& track : midiTracks_)
        if (track->id == trackId)
            return track->midiInputs;
    return {};
}

void AudioTrackController::setMidiTrackOutput(const std::uint64_t trackId, const cydaw::base::Text& identifier)
{
    for (auto& track : midiTracks_)
        if (track->id == trackId)
            track->midiOutput = identifier;
    publishMidiOutputs();
}

cydaw::base::Text AudioTrackController::midiTrackOutput(const std::uint64_t trackId) const
{
    for (const auto& track : midiTracks_)
        if (track->id == trackId)
            return track->midiOutput;
    return {};
}

void AudioTrackController::publishMidiOutputs()
{
    // A copy made to export plays no hardware.
    if (OfflineRender::current != nullptr)
        return;
    std::vector<MidiOuts::Route> routes;
    for (const auto& track : midiTracks_)
        if (track->midiOutput.isNotEmpty())
            routes.push_back({ track->synth.outQueue, track->midiOutput,
                               track->synth.external.load(std::memory_order_relaxed) ? track->externalSynth : std::nullopt });
    if (routes.empty() && midiOutputs_ == nullptr)
        return;
    if (midiOutputs_ == nullptr)
        midiOutputs_ = std::make_unique<MidiOuts>(midiOutCount_, *midiClock_);
    midiOutputs_->setRoutes(std::move(routes));
}

bool AudioTrackController::midiTrackHasExternalSynth(const std::uint64_t trackId) const noexcept
{
    const auto* track = findMidiTrack(trackId);
    return track != nullptr && track->synth.external.load(std::memory_order_acquire);
}

void AudioTrackController::setMidiTrackExternalSynth(const std::uint64_t trackId, const std::optional<ExternalSynthSetup>& setup)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return;
    track->externalSynth = setup;
    track->synth.externalSynth.follow(setup ? *setup : ExternalSynthSetup {});
    publishMidiOutputs();
    refreshLatencyCompensation();
}

ExternalSynthState AudioTrackController::externalSynthState(const std::uint64_t trackId) const
{
    const auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return {};
    auto state = track->synth.externalSynth.state();
    state.open = track->midiOutput.isNotEmpty() && midiOutputs_ != nullptr && midiOutputs_->isOpen(track->midiOutput);
    return state;
}

cydaw::base::Result AudioTrackController::measureExternalSynth(const std::uint64_t trackId)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr || !track->synth.external.load(std::memory_order_acquire))
        return cydaw::base::Result::fail("The track plays no external synth");
    if (isPlaying() || isRecording() || isMidiRecording() || isMasterExporting())
        return cydaw::base::Result::fail("Stop playback or recording before measuring");
    if (!externalSynthState(trackId).open)
        return cydaw::base::Result::fail("The MIDI port is not open");
    if (!track->externalSynth || track->externalSynth->returnBus == 0)
        return cydaw::base::Result::fail("Choose the input the synth comes back through");
    if (deviceManager_.getCurrentAudioDevice() == nullptr)
        return cydaw::base::Result::fail("No sound card is open");
    track->synth.externalSynth.measure();
    return cydaw::base::Result::ok();
}

void AudioTrackController::recallExternalSynth(const std::uint64_t trackId)
{
    if (const auto* track = findMidiTrack(trackId); track != nullptr && midiOutputs_ != nullptr)
        midiOutputs_->recall(track->synth.outQueue.get());
}

void AudioTrackController::controllerMidiMessage(const cydaw::midi::Message& message)
{
    if(message.isNoteOn())key_latency::queued(message.getNoteNumber());
    midiInCount_.fetch_add(1,std::memory_order_relaxed);
    recordLive(message);
    midiCollector_.addMessageToQueue(message);
}

void AudioTrackController::computerKeyboardNote(const int note, const float velocity, const bool on)
{
    if (on) key_latency::queued(note);
    keyboardCount_.fetch_add(1, std::memory_order_relaxed);
    midiInCount_.fetch_add(1, std::memory_order_relaxed);
    std::shared_ptr<const LiveMidiRoute> route;
    {
        const cydaw::base::SpinLock::ScopedLockType hold(midiGateLock_);
        route = liveRoute_;
    }
    // A key let go always reaches it (it may have been pressed before the
    // route changed).
    if (on && route != nullptr && !route->keyboard)
        return;
    screenKeyboardNote(note, velocity, on);
}

void AudioTrackController::screenKeyboardNote(const int note, const float velocity, const bool on)
{
    const auto key = cydaw::base::limit(0, 127, note);
    recordLive(on ? cydaw::midi::Message::noteOn(1, key, cydaw::base::limit(0.0f, 1.0f, velocity))
                      : cydaw::midi::Message::noteOff(1, key));
    if (on)
        midiKeyboardState_.noteOn(1, cydaw::base::limit(0, 127, note), cydaw::base::limit(0.0f, 1.0f, velocity));
    else
        midiKeyboardState_.noteOff(1, cydaw::base::limit(0, 127, note), 0.0f);
}

std::array<float, 4> AudioTrackController::midiTrackInputLevels(const std::uint64_t trackId) const noexcept
{
    std::array<float, 4> levels {};
    for (const auto& track : midiTracks_)
        if (track->id == trackId)
            for (std::size_t bus = 0; bus < levels.size(); ++bus)
                levels[bus] = track->synth.inputLevel(bus);
    return levels;
}

void AudioTrackController::setMidiInputGate(MidiInputGate gate)
{
    auto shared = gate ? std::make_shared<const MidiInputGate>(std::move(gate)) : nullptr;
    const cydaw::base::SpinLock::ScopedLockType hold(midiGateLock_);
    midiGate_.swap(shared);
}

void AudioTrackController::GatedMidiInput::handleIncomingMidiMessage(cydaw::midi::Input* source, const cydaw::midi::Message& message)
{
    std::shared_ptr<const MidiInputGate> gate;
    {
        const cydaw::base::SpinLock::ScopedLockType hold(owner_.midiGateLock_);
        gate = owner_.midiGate_;
    }
    const auto identifier = source != nullptr ? cydaw::base::Text(source->getIdentifier()) : cydaw::base::Text();
    // Counted as it arrives (a controller's message too), for the lights.
    owner_.countMidiSource(identifier);
    if (gate != nullptr && *gate && !(*gate)(identifier, message))
        return;
    // The live track hears it when it listens to that keyboard.
    std::shared_ptr<const LiveMidiRoute> route;
    {
        const cydaw::base::SpinLock::ScopedLockType hold(owner_.midiGateLock_);
        route = owner_.liveRoute_;
    }
    if (route != nullptr && !route->all && std::find(route->devices.begin(), route->devices.end(), identifier) == route->devices.end())
        return;
    owner_.recordLive(message);
    owner_.midiCollector_.addMessageToQueue(message);
}

void AudioTrackController::setArmFollowsMidiInput(const bool follows) noexcept
{
    armFollowsMidiInput_ = follows;
    refreshMidiInputs();
}

void AudioTrackController::simulationNoteOn(const int noteNumber, const float velocity)
{
    simulation_->keyboard.noteOn(1, cydaw::base::limit(0, 127, noteNumber), cydaw::base::limit(0.01f, 1.0f, velocity));
}

void AudioTrackController::simulationNoteOff(const int noteNumber)
{
    simulation_->keyboard.noteOff(1, cydaw::base::limit(0, 127, noteNumber), 0.0f);
}

void AudioTrackController::setSimulationOutputGainDb(const float gainDb) noexcept
{
    simulation_->outputGain.store(cydaw::audio::Decibels::decibelsToGain(cydaw::base::limit(-60.0f, 12.0f, gainDb), -60.0f),
                                  std::memory_order_relaxed);
}

float AudioTrackController::takeSimulationPeak() noexcept
{
    return simulation_->outputPeak.exchange(0.0f, std::memory_order_relaxed);
}

void AudioTrackController::setSimulationTaps(const std::vector<NativeDspRuntime::TapRequest>& taps)
{
    const auto instrument = simulation_->instrument.load(std::memory_order_acquire);
    simulation_->synth.effects.setTaps(instrument ? taps : std::vector<NativeDspRuntime::TapRequest> {});
    simulation_->effect.setTaps(instrument ? std::vector<NativeDspRuntime::TapRequest> {} : taps);
}

bool AudioTrackController::readSimulationTap(const std::uint64_t nodeId, const bool input,
                                             cydaw::engine::AudioAnalysisFrame& frame) const
{
    return simulation_->instrument.load(std::memory_order_acquire) ? simulation_->synth.effects.readTap(nodeId, input, frame)
                                                                   : simulation_->effect.readTap(nodeId, input, frame);
}

void AudioTrackController::simulationNodePeaks(const std::vector<std::uint64_t>& nodes, std::vector<float>& left,
                                               std::vector<float>& right) const
{
    left.assign(nodes.size(), 0.0f);
    right.assign(nodes.size(), 0.0f);
    const auto& chain = simulation_->instrument.load(std::memory_order_acquire) ? simulation_->synth.effects : simulation_->effect;
    chain.takeNodePeaks(nodes.data(), nodes.size(), left.data(), right.data());
}

std::vector<std::pair<std::uint64_t, float>> AudioTrackController::simulationControlValues() const
{
    return simulation_->instrument.load(std::memory_order_acquire) ? simulation_->synth.effects.controlValues()
                                                                   : simulation_->effect.controlValues();
}

struct AudioTrackController::PlaybackTrack final {
    // Rebuilds deferred by an arrangement batch, owed at its end.
    bool arrangementPlanPending {};
    bool launcherPlansPending {};
    // The files its clips and its scenes play, not found at the last rebuild.
    std::vector<cydaw::base::File> missingArrangement;
    std::vector<cydaw::base::File> missingLauncher;

    // `transportGate`: the session's; none: it plays on its own (a preview).
    PlaybackTrack(cydaw::base::File sourceFile, cydaw::audio::ReadAheadScheduler& readAheadThread, ClipAudioSource::Opener open,
                  const cydaw::audio::TransportGate* const transportGate, const int channels = 2)
        : gainPanSource(transportSource), latencySource(gainPanSource), file(std::move(sourceFile)), readAhead(readAheadThread),
          opener(std::move(open)), gate(transportGate)
    {
        transportSource.setGate(gate);
        gainPanSource.setGate(gate);
        // A stop or a jump cuts nothing short.
        transportSource.setFadeFrames(128);
        setChannels(channels);
    }

    ~PlaybackTrack()
    {
        transportSource.stop();
        transportSource.setSource(nullptr);
    }

    // Its format, and a source of that width (its clips are to be given
    // again). Out of the mixer.
    void setChannels(const int channels)
    {
        channelCount = cydaw::engine::clampTrackChannels(channels);
        gainPanSource.setChannelCount(channelCount);
        latencySource.setChannelCount(channelCount);
        transportSource.setSource(nullptr);
        clipSource = std::make_unique<ClipAudioSource>(readAhead, opener, channelCount);
        clipSource->setGate(gate);
        // The source lays its clips out at the output's own rate.
        transportSource.setSource(clipSource.get(), 0, nullptr, 0.0, cydaw::engine::maximumTrackChannels);
    }

    cydaw::audio::AudioTransportSource transportSource;
    GainPanAudioSource gainPanSource;
    LatencyCompensatingAudioSource latencySource;
    std::unique_ptr<ClipAudioSource> clipSource;
    cydaw::base::File file;
    cydaw::audio::ReadAheadScheduler& readAhead;
    ClipAudioSource::Opener opener;
    const cydaw::audio::TransportGate* gate {};
    // Its format: 1 mono to 8 (7.1).
    int channelCount { 2 };
    cydaw::engine::NativeDspGraph nativeDspGraph;
    float gainDb {};
    float pan {};
    bool muted {};
    bool solo {};
    bool armed {};
    std::uint64_t inputBusId {};
    // Its input bus taken after the bus's effects (else before them).
    bool inputAfterEffects { true };
    float driveDb {};
    float filterCutoffHz { 20'000.0f };
    std::vector<AutomationPoint> automation;
    std::uint64_t nextAutomationId { 1 };
    // Its clips' volume automation while they drive it (none: its own).
    std::optional<std::vector<AutomationPoint>> clipVolume;
    std::vector<PluginAutomationLane> pluginAutomation;
    std::uint64_t nextPluginAutomationId { 1 };
    std::vector<AudioClip> audioClips;
    std::vector<LauncherClip> launcherClips;
    std::vector<std::vector<AudioClip>> arrangementEditUndoStates;
    std::vector<std::vector<AudioClip>> arrangementEditRedoStates;
};

// ---- A loop auditioned at the tempo --------------------------------------------------------

bool LoopAuditionSource::clock(std::int64_t& frames, const std::function<void()>& readWithIt) const
{
    for (int tries = 0; tries < 200; ++tries) {
        const auto before = sequence_.load(std::memory_order_acquire);
        if ((before & 1u) != 0u) {
            cydaw::base::Thread::sleep(1);
            continue;
        }
        frames = frames_.load(std::memory_order_acquire);
        readWithIt();
        if (sequence_.load(std::memory_order_acquire) == before)
            return true;
    }
    return false;
}

void LoopAuditionSource::getNextAudioBlock(const cydaw::audio::AudioSourceChannelInfo& info)
{
    const auto blockStart = frames_.load(std::memory_order_relaxed);
    {
        const auto loop = loop_.read();
        if (loop == nullptr || loop->frames <= 0 || loop->channels == nullptr || loop->channels->empty()) {
            info.clearActiveBufferRegion();
            playing_.store(false, std::memory_order_release);
        } else {
            const auto frames = loop->frames;
            if (loop->generation != generation_) {
                // Where it comes in: on the transport's beat (as heard,
                // after the mix's latency), else where it was asked to.
                generation_ = loop->generation;
                if (loop->sync) {
                    const auto elapsed = static_cast<double>(blockStart - loop->clockFrames) / loop->rate;
                    const auto beats = (loop->positionSeconds + elapsed - loop->latencySeconds) * loop->tempo / 60.0;
                    auto inLoop = std::fmod(beats, static_cast<double>(loop->beats));
                    if (inLoop < 0.0)
                        inLoop += static_cast<double>(loop->beats);
                    phase_ = static_cast<std::int64_t>(std::llround(inLoop / static_cast<double>(loop->beats)
                                                                    * static_cast<double>(frames)))
                             % frames;
                } else {
                    phase_ = ((loop->startFrame % frames) + frames) % frames;
                }
            }
            const auto gain = cydaw::audio::Decibels::decibelsToGain(gainDb_.load(std::memory_order_relaxed));
            const auto& rendered = *loop->channels;
            const auto channels = static_cast<int>(rendered.size());
            for (int channel = 0; channel < info.buffer->getNumChannels(); ++channel) {
                const auto& from = rendered[static_cast<std::size_t>(std::min(channel, channels - 1))];
                auto* out = info.buffer->getWritePointer(channel, info.startSample);
                auto at = phase_;
                for (int i = 0; i < info.numSamples; ++i) {
                    out[i] = from[static_cast<std::size_t>(at)] * gain;
                    if (++at >= frames)
                        at = 0;
                }
            }
            phase_ = (phase_ + info.numSamples) % frames;
            fraction_.store(static_cast<double>(phase_) / static_cast<double>(frames), std::memory_order_relaxed);
            playing_.store(true, std::memory_order_release);
        }
    }
    frames_.fetch_add(info.numSamples, std::memory_order_acq_rel);
    sequence_.fetch_add(1, std::memory_order_acq_rel);
}

AudioTrackController::AudioTrackController()
{
    cydaw::integration::registerCyAudioCoreReaders(formatManager_);
    midiClock_ = std::make_unique<SongMidiClock>();
    readAheadThread_.startThread(cydaw::base::Thread::Priority::normal);
    (void) addMidiTrack("Instrument 1");
    simulation_ = std::make_unique<Simulation>(*this);
    mixerSource_.addInputSource(simulation_.get(), false);
    dj_ = std::make_unique<DjEngine>();
    mixerSource_.addInputSource(dj_.get(), false);
    foundryPlayer_ = std::make_unique<FoundryPlayer>();
    mixerSource_.addInputSource(foundryPlayer_.get(), false);
    cinemaPlayer_ = std::make_unique<FoundryPlayer>();
    mixerSource_.addInputSource(cinemaPlayer_.get(), false);
    processingPlayer_ = std::make_unique<FoundryPlayer>();
    mixerSource_.addInputSource(processingPlayer_.get(), false);
    // The clock around the mix: it starts before it, ends with the loop
    // auditioned after it.
    auditionMixer_.addInputSource(&loopAudition_.clockStart(), false);
    auditionMixer_.addInputSource(&masterOutput_, false);
    auditionMixer_.addInputSource(&samplePreviewTransport_, false);
    auditionMixer_.addInputSource(&loopAudition_, false);
    libraryAudition_ = std::make_unique<Simulation>(*this);
    auditionMixer_.addInputSource(libraryAudition_.get(), false);
    masterOutput_.setMidiClock(midiClock_.get());
    virtualBusRouter_.setDirectOutputs(&mixerSource_);
    recorder_.setRouter(&virtualBusRouter_);
    recorder_.setTimeline(&masterOutput_.block());
    sourcePlayer_.setSource(&virtualBusRouter_);
}

AudioTrackController::~AudioTrackController()
{
    midiOutputs_.reset();
    stopMidiRecording(false);
    recorder_.stop();
    masterOutput_.stopCapture();
    deviceManager_.removeMidiInputDeviceCallback({}, &gatedMidiInput_);
    deviceManager_.removeAudioCallback(&recorder_);
    deviceManager_.removeAudioCallback(&virtualBusRouter_);
    deviceManager_.removeAudioCallback(&sourcePlayer_);
    sourcePlayer_.setSource(nullptr);
    virtualBusRouter_.setDirectOutputs(nullptr);
    stopAudioClipPreview();
    stopSamplePreview();
    auditionMixer_.removeInputSource(libraryAudition_.get());
    auditionMixer_.removeInputSource(&loopAudition_);
    auditionMixer_.removeInputSource(&samplePreviewTransport_);
    auditionMixer_.removeInputSource(&masterOutput_);
    auditionMixer_.removeInputSource(&loopAudition_.clockStart());
    mixerSource_.removeInputSource(simulation_.get());
    mixerSource_.removeInputSource(dj_.get());
    mixerSource_.removeInputSource(foundryPlayer_.get());
    mixerSource_.removeInputSource(cinemaPlayer_.get());
    mixerSource_.removeInputSource(processingPlayer_.get());
    clearTracks();
    clearMidiTracks();
    readAheadThread_.stopThread(3'000);
}

cydaw::base::Text AudioTrackController::initialiseAudio(
    const cydaw::base::XmlElement* const savedState)
{
    auto error = deviceManager_.initialise(
        savedState == nullptr ? 2 : 0, 2, savedState, true);
    if (error.isNotEmpty() && savedState == nullptr) {
        deviceManager_.closeAudioDevice();
        error = deviceManager_.initialise(0, 2, nullptr, true);
    }
    // The last added is called first: what comes in, the mix, then the take
    // (it is placed where the block that was just rendered lies).
    deviceManager_.addAudioCallback(&recorder_);
    deviceManager_.addAudioCallback(&sourcePlayer_);
    deviceManager_.addAudioCallback(&virtualBusRouter_);
    deviceManager_.addMidiInputDeviceCallback({}, &gatedMidiInput_);
    return error;
}

cydaw::base::Result AudioTrackController::addAudioTrack(
    const cydaw::base::File& file, std::size_t* const newTrackIndex,
    const double initialClipStartSeconds)
{
    const auto facts = sourceFacts(file, ++sourcePass_);
    if (!facts)
        return cydaw::base::Result::fail(tr("error.openAudio", "file", file.getFileName()));

    // A stereo track, unless the file has more channels (a quad or 5.1
    // recording keeps them); a mono file spreads on it.
    auto track = std::make_unique<PlaybackTrack>(
        file, readAheadThread_, [this](const cydaw::base::File& source) { return openSource(source); }, &gate_,
        facts->channels > 2 ? cydaw::engine::clampTrackChannels(facts->channels) : 2);
    track->inputBusId = virtualBusRouter_.defaultInputBusId();
    static constexpr std::array<std::uint32_t, 8> clipColours {
        0xffff9b2f, 0xff66b5ff, 0xffd67cf2, 0xff74c96b,
        0xffffd15a, 0xff53d0c2, 0xffff7373, 0xff9d91ff
    };
    track->audioClips.push_back({
        nextAudioClipId_++, file.getFileNameWithoutExtension(),
        std::max(0.0, initialClipStartSeconds), 0.0,
        facts->seconds(), facts->seconds(),
        clipColours[tracks_.size() % clipColours.size()], file,
        facts->seconds() });
    track->audioClips.back().playEndSeconds =
        track->audioClips.back().durationSeconds;
    track->audioClips.back().loopEndSeconds =
        track->audioClips.back().durationSeconds;
    normaliseAudioClipTimeline(track->audioClips.back());
    const auto arrangementResult = rebuildArrangementPlan(*track);
    if (arrangementResult.failed())
        return arrangementResult;
    track->clipSource->setArrangementPlaybackEnabled(
        arrangementPlaybackEnabled_.load(std::memory_order_acquire));
    mixerSource_.addInputSource(&track->latencySource, false);
    tracks_.push_back(std::move(track));
    refreshTransportRanges();
    joinSession(*tracks_.back());
    if (!defaultNativeDspGraph_.nodes.empty()) {
        const auto graphResult = tracks_.back()->gainPanSource.setNativeDspGraph(
            defaultNativeDspGraph_);
        if (graphResult.wasOk())
            tracks_.back()->nativeDspGraph = defaultNativeDspGraph_;
    }
    refreshLatencyCompensation();
    if (newTrackIndex != nullptr)
        *newTrackIndex = tracks_.size() - 1;
    return cydaw::base::Result::ok();
}

void AudioTrackController::setModeTrackSource(const std::size_t index, cydaw::audio::AudioSource* source)
{
    if (auto* track = findTrack(index)) {
        track->gainPanSource.setExternalTimeline(&modeBlock_);
        track->gainPanSource.setExternalInput(source);
    }
}

void AudioTrackController::setModeGainAutomation(const bool midi, const std::uint64_t id, std::vector<GainAutomationPoint> points)
{
    // Foundry audio tracks have no transport file: its length must not clamp
    // points to zero. Their authoritative timeline belongs to the session.
    auto published=std::make_shared<const std::vector<GainAutomationPoint>>(std::move(points));
    if(midi) {if(auto* track=findMidiTrack(id))track->gainPanSource.setAutomation(std::move(published));}
    else if(auto* track=findTrack(static_cast<std::size_t>(id)))track->gainPanSource.setAutomation(std::move(published));
}

cydaw::base::Result AudioTrackController::addEmptyAudioTrack(
    std::size_t* const newTrackIndex)
{
    auto track = std::make_unique<PlaybackTrack>(
        cydaw::base::File {}, readAheadThread_, [this](const cydaw::base::File& source) { return openSource(source); }, &gate_);
    track->inputBusId = virtualBusRouter_.defaultInputBusId();
    const auto arrangementResult = rebuildArrangementPlan(*track);
    if (arrangementResult.failed())
        return arrangementResult;
    track->clipSource->setArrangementPlaybackEnabled(
        arrangementPlaybackEnabled_.load(std::memory_order_acquire));
    mixerSource_.addInputSource(&track->latencySource, false);
    tracks_.push_back(std::move(track));
    refreshTransportRanges();
    joinSession(*tracks_.back());
    if (!defaultNativeDspGraph_.nodes.empty()) {
        const auto graphResult = tracks_.back()->gainPanSource.setNativeDspGraph(
            defaultNativeDspGraph_);
        if (graphResult.wasOk())
            tracks_.back()->nativeDspGraph = defaultNativeDspGraph_;
    }
    refreshLatencyCompensation();
    if (newTrackIndex != nullptr)
        *newTrackIndex = tracks_.size() - 1;
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::startSamplePreview(
    const cydaw::base::File& file, const double startSeconds, const SamplePreviewTempo& tempo)
{
    if (tempo.sourceBpm > 0.0)
        if (startTempoPreview(file, startSeconds, tempo).wasOk())
            return cydaw::base::Result::ok();
    auto reader = std::unique_ptr<cydaw::audio::AudioFormatReader>(
        formatManager_.createReaderFor(file));
    if (reader == nullptr || reader->sampleRate <= 0.0
        || reader->lengthInSamples <= 0)
        return cydaw::base::Result::fail(
            tr("error.openAudio", "file", file.getFileName()));

    const auto sourceSampleRate = reader->sampleRate;
    const auto sourceLengthSeconds = static_cast<double>(reader->lengthInSamples)
                                     / sourceSampleRate;
    auto source = std::make_unique<SegmentReaderSource>(std::move(reader));
    stopSamplePreview();
    samplePreviewReader_ = std::move(source);
    samplePreviewTransport_.setSource(samplePreviewReader_.get(), 32'768,
                                      &readAheadThread_, sourceSampleRate);
    samplePreviewTransport_.setGain(cydaw::audio::Decibels::decibelsToGain(
        samplePreviewGainDb_.load(std::memory_order_relaxed)));
    samplePreviewTransport_.setPosition(cydaw::base::limit(
        0.0, cydaw::base::maximum(0.0, sourceLengthSeconds - 0.001), startSeconds));
    samplePreviewTransport_.start();
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::startTempoPreview(const cydaw::base::File& file, const double startSeconds,
                                                     const SamplePreviewTempo& tempo)
{
    std::unique_ptr<cydaw::audio::AudioFormatReader> reader(formatManager_.createReaderFor(file));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
        return cydaw::base::Result::fail(tr("error.openAudio", "file", file.getFileName()));
    // A loop of whole beats: the file's length in beats, rounded.
    const auto seconds = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    const auto beats = static_cast<int>(std::lround(seconds * tempo.sourceBpm / 60.0));
    if (beats < 1 || seconds > 32.0)
        return cydaw::base::Result::fail("not a loop");
    const auto loopSeconds = static_cast<double>(beats) * 60.0 / tempo.sourceBpm;
    const auto frames = std::min<std::int64_t>(reader->lengthInSamples,
                                              static_cast<std::int64_t>(std::ceil(loopSeconds * reader->sampleRate)));
    const auto channels = std::clamp(static_cast<int>(reader->numChannels), 1, 2);
    cydaw::audio::SampleBuffer<float> decoded(channels, static_cast<int>(frames));
    if (!reader->read(&decoded, 0, static_cast<int>(frames), 0, true, channels > 1))
        return cydaw::base::Result::fail(tr("error.openAudio", "file", file.getFileName()));
    std::vector<std::vector<float>> source(static_cast<std::size_t>(channels));
    for (int channel = 0; channel < channels; ++channel)
        source[static_cast<std::size_t>(channel)].assign(decoded.getReadPointer(channel),
                                                         decoded.getReadPointer(channel) + frames);
    const auto rate = loopAudition_.sampleRate();
    auto loop = std::make_shared<LoopAuditionSource::Loop>();
    auto rendered = std::make_shared<std::vector<std::vector<float>>>(cydaw::engine::renderStretchedLoop(
        source, reader->sampleRate, tempo.sourceBpm, beats, tempoBpm_, rate,
        static_cast<cydaw::engine::StretchAlgorithm>(std::clamp(tempo.algorithm, 0, 3))));
    if (rendered->empty() || rendered->front().empty())
        return cydaw::base::Result::fail("could not stretch " + file.getFileName());
    loop->frames = static_cast<std::int64_t>(rendered->front().size());
    loop->channels = std::move(rendered);
    loop->beats = beats;
    loop->tempo = tempoBpm_;
    loop->rate = rate;
    loop->generation = ++tempoPreview_.generation;
    // In step with the transport while it plays; else from where it was
    // asked (in the file's seconds).
    loop->sync = isPlaying();
    if (loop->sync) {
        std::int64_t clockFrames {};
        double position {};
        if (loopAudition_.clock(clockFrames, [this, &position] { position = this->position(); })) {
            loop->clockFrames = clockFrames;
            loop->positionSeconds = position;
            loop->latencySeconds = static_cast<double>(mixLatencySamples()) / rate;
        } else {
            loop->sync = false;
        }
    }
    loop->startFrame = static_cast<std::int64_t>(std::clamp(startSeconds / loopSeconds, 0.0, 1.0)
                                                 * static_cast<double>(loop->frames));
    samplePreviewTransport_.stop();
    samplePreviewTransport_.setSource(nullptr);
    samplePreviewReader_.reset();
    tempoPreview_.file = file;
    tempoPreview_.tempo = tempo;
    tempoPreview_.beats = beats;
    tempoPreview_.sourceSeconds = loopSeconds;
    tempoPreview_.loop = loop;
    loopAudition_.play(std::move(loop));
    return cydaw::base::Result::ok();
}

void AudioTrackController::followTempoPreview()
{
    const auto current = tempoPreview_.loop;
    if (tempoPreview_.file == cydaw::base::File() || current == nullptr || !isPlaying() || !loopAudition_.playing())
        return;
    // Five times a second is enough.
    const auto now = cydaw::base::Time::getMillisecondCounter();
    if (now - tempoPreview_.checked < 200)
        return;
    tempoPreview_.checked = now;
    // Where it is and where the transport is, at the end of the same block.
    std::int64_t clockFrames {};
    double position {};
    double fraction {};
    if (!loopAudition_.clock(clockFrames, [this, &position, &fraction] {
            position = this->position();
            fraction = loopAudition_.fraction();
        }))
        return;
    const auto latency = static_cast<double>(mixLatencySamples()) / current->rate;
    const auto beats = static_cast<double>(current->beats);
    auto expected = std::fmod((position - latency) * current->tempo / 60.0, beats) / beats;
    if (expected < 0.0)
        expected += 1.0;
    auto error = fraction - expected;
    error -= std::round(error);
    // Within a few milliseconds: in step.
    if (current->sync && std::abs(error) * beats * 60.0 / current->tempo < 0.004)
        return;
    auto again = std::make_shared<LoopAuditionSource::Loop>(*current);
    again->generation = ++tempoPreview_.generation;
    again->sync = true;
    again->clockFrames = clockFrames;
    again->positionSeconds = position;
    again->latencySeconds = latency;
    tempoPreview_.loop = again;
    loopAudition_.play(std::move(again));
}

int AudioTrackController::samplePreviewLoopBeats() const noexcept
{
    return tempoPreview_.file != cydaw::base::File() ? tempoPreview_.beats : 0;
}

void AudioTrackController::stopSamplePreview()
{
    samplePreviewTransport_.stop();
    samplePreviewTransport_.setSource(nullptr);
    samplePreviewReader_.reset();
    loopAudition_.stop();
    tempoPreview_.file = cydaw::base::File();
    tempoPreview_.loop.reset();
}

bool AudioTrackController::isSamplePreviewing() const noexcept
{
    return samplePreviewTransport_.isPlaying() || tempoPreview_.file != cydaw::base::File();
}

double AudioTrackController::samplePreviewPositionSeconds() const noexcept
{
    if (tempoPreview_.file != cydaw::base::File())
        return loopAudition_.fraction() * tempoPreview_.sourceSeconds;
    return samplePreviewTransport_.getCurrentPosition();
}

void AudioTrackController::setSamplePreviewGainDb(const float gainDb) noexcept
{
    const auto value = cydaw::base::limit(-48.0f, 6.0f, gainDb);
    samplePreviewGainDb_.store(value, std::memory_order_relaxed);
    samplePreviewTransport_.setGain(
        cydaw::audio::Decibels::decibelsToGain(value));
}

float AudioTrackController::samplePreviewGainDb() const noexcept
{
    return samplePreviewGainDb_.load(std::memory_order_relaxed);
}

cydaw::base::Result AudioTrackController::startAudioClipPreview(
    const std::size_t trackIndex, const std::uint64_t clipId,
    const double localStartSeconds)
{
    const auto clipValue = audioClip(trackIndex, clipId);
    if (!clipValue.has_value())
        return cydaw::base::Result::fail("Clip not found");

    stopSamplePreview();
    stopAudioClipPreview();
    auto preview = std::make_unique<PlaybackTrack>(
        cydaw::base::File {}, readAheadThread_, [this](const cydaw::base::File& source) { return openSource(source); }, nullptr);
    auto clip = *clipValue;
    normaliseAudioClipTimeline(clip);
    clip.startSeconds = 0.0;
    preview->audioClips.push_back(std::move(clip));
    if (const auto result = rebuildArrangementPlan(*preview);
        result.failed())
        return result;

    const auto& bounds = preview->audioClips.front();
    preview->clipSource->setTransportRange(
        bounds.playEndSeconds, bounds.loopStartSeconds,
        bounds.loopEndSeconds);
    preview->clipSource->setLooping(bounds.looping);
    preview->transportSource.setPosition(cydaw::base::limit(
        bounds.playStartSeconds, bounds.playEndSeconds,
        localStartSeconds));
    auditionMixer_.addInputSource(&preview->latencySource, false);
    clipPreviewTrack_ = std::move(preview);
    await({ clipPreviewTrack_->clipSource->aboutToPlay(clipPreviewTrack_->transportSource.getCurrentPosition()) }, 100);
    clipPreviewTrack_->transportSource.start();
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::refreshAudioClipPreview(
    const std::size_t trackIndex, const std::uint64_t clipId)
{
    if (clipPreviewTrack_ == nullptr)
        return cydaw::base::Result::fail("Clip preview is not active");
    const auto clipValue = audioClip(trackIndex, clipId);
    if (!clipValue.has_value())
        return cydaw::base::Result::fail("Clip not found");

    auto clip = *clipValue;
    normaliseAudioClipTimeline(clip);
    clip.startSeconds = 0.0;
    auto previous = clipPreviewTrack_->audioClips;
    clipPreviewTrack_->audioClips = { std::move(clip) };
    if (const auto result = rebuildArrangementPlan(*clipPreviewTrack_);
        result.failed()) {
        clipPreviewTrack_->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*clipPreviewTrack_);
        return result;
    }

    const auto& bounds = clipPreviewTrack_->audioClips.front();
    clipPreviewTrack_->clipSource->setTransportRange(
        bounds.playEndSeconds, bounds.loopStartSeconds,
        bounds.loopEndSeconds);
    clipPreviewTrack_->clipSource->setLooping(bounds.looping);
    // Where it is, unless the edit left it out.
    const auto position = clipPreviewTrack_->transportSource.getCurrentPosition();
    if (const auto within = cydaw::base::limit(bounds.playStartSeconds, bounds.playEndSeconds, position); within != position)
        clipPreviewTrack_->transportSource.setPosition(within);
    return cydaw::base::Result::ok();
}

void AudioTrackController::stopAudioClipPreview()
{
    if (clipPreviewTrack_ == nullptr)
        return;
    clipPreviewTrack_->transportSource.stop();
    auditionMixer_.removeInputSource(&clipPreviewTrack_->latencySource);
    clipPreviewTrack_.reset();
}

bool AudioTrackController::isAudioClipPreviewing() const noexcept
{
    return clipPreviewTrack_ != nullptr
           && clipPreviewTrack_->transportSource.isPlaying();
}

double AudioTrackController::audioClipPreviewPositionSeconds() const noexcept
{
    return clipPreviewTrack_ != nullptr
               ? clipPreviewTrack_->transportSource.getCurrentPosition()
               : 0.0;
}

std::unique_ptr<cydaw::audio::AudioFormatReader> AudioTrackController::openSource(const cydaw::base::File& file)
{
    if (!file.existsAsFile())
        return {};
    auto reader = std::unique_ptr<cydaw::audio::AudioFormatReader>(formatManager_.createReaderFor(file));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
        return {};
    return reader;
}

std::optional<AudioTrackController::SourceFacts> AudioTrackController::sourceFacts(const cydaw::base::File& file, const std::uint64_t pass)
{
    if (file == cydaw::base::File {})
        return {};
    auto& known = knownSources_[file.getFullPathName()];
    if (known.pass == pass)
        return known.facts;
    known.pass = pass;
    if (!file.existsAsFile()) {
        known.facts.reset();
        return {};
    }
    const auto modified = static_cast<std::int64_t>(file.getLastModificationTime().toMilliseconds());
    const auto size = static_cast<std::int64_t>(file.getSize());
    if (known.facts && known.facts->modified == modified && known.facts->size == size)
        return known.facts;
    known.facts.reset();
    if (const auto reader = openSource(file))
        known.facts = SourceFacts { file, reader->lengthInSamples, reader->sampleRate,
                                    static_cast<int>(reader->numChannels), modified, size };
    return known.facts;
}

std::vector<cydaw::base::File> AudioTrackController::missingAudioFiles() const
{
    std::vector<cydaw::base::File> files;
    const auto add = [&files](const cydaw::base::File& file) {
        if (std::ranges::find(files, file) == files.end())
            files.push_back(file);
    };
    for (const auto& track : tracks_) {
        std::ranges::for_each(track->missingArrangement, add);
        std::ranges::for_each(track->missingLauncher, add);
    }
    return files;
}

bool AudioTrackController::isAudioMissing(const cydaw::base::File& file) const
{
    return std::ranges::any_of(tracks_, [&file](const auto& track) {
        return std::ranges::find(track->missingArrangement, file) != track->missingArrangement.end()
               || std::ranges::find(track->missingLauncher, file) != track->missingLauncher.end();
    });
}

std::size_t AudioTrackController::relinkAudio(const cydaw::base::File& from, const cydaw::base::File& to)
{
    if (from == to || from == cydaw::base::File {} || openSource(to) == nullptr)
        return 0;
    std::size_t changed {};
    const auto relink = [&](cydaw::base::File& file, double* const length = nullptr) {
        if (file != from)
            return;
        file = to;
        if (length != nullptr)
            *length = 0.0; // read again with the new file
        ++changed;
    };
    const auto relinkClips = [&](std::vector<AudioClip>& clips) {
        for (auto& clip : clips) {
            relink(clip.sourceFile, &clip.sourceLengthSeconds);
            for (auto& take : clip.takes)
                relink(take.sourceFile, &take.sourceLengthSeconds);
            for (auto& event : clip.events)
                relink(event.sourceFile, &event.sourceLengthSeconds);
            for (auto& version : clip.versions)
                relink(version.file);
        }
    };
    // The edit history first: an undo must not bring the lost path back.
    for (auto* const states : { &arrangementSessionUndoStates_, &arrangementSessionRedoStates_ })
        for (auto& state : *states)
            for (auto& track : state.tracks)
                relinkClips(track.clips);
    for (auto& track : tracks_) {
        for (auto* const states : { &track->arrangementEditUndoStates, &track->arrangementEditRedoStates })
            for (auto& state : *states)
                relinkClips(state);
        const auto before = changed;
        relink(track->file);
        relinkClips(track->audioClips);
        for (auto& clip : track->launcherClips) {
            relink(clip.sourceFile);
            for (auto& event : clip.events)
                relink(event.sourceFile, &event.sourceLengthSeconds);
        }
        if (changed != before) {
            (void) rebuildArrangementPlan(*track);
            (void) rebuildLauncherPlans(*track);
        }
    }
    return changed;
}

void AudioTrackController::retryMissingAudio()
{
    for (auto& track : tracks_) {
        if (!track->missingArrangement.empty())
            (void) rebuildArrangementPlan(*track);
        if (!track->missingLauncher.empty())
            (void) rebuildLauncherPlans(*track);
    }
}

cydaw::base::Result AudioTrackController::rebuildArrangementPlan(PlaybackTrack& track)
{
    if (arrangementBatchDepth_ > 0) {
        track.arrangementPlanPending = true;
        return cydaw::base::Result::ok();
    }
    // Files gone since: their clips stay, silent (missingAudioFiles).
    const auto pass = ++sourcePass_;
    std::vector<cydaw::base::File> missing;
    const auto noteMissing = [&missing](const cydaw::base::File& file) {
        if (std::ranges::find(missing, file) == missing.end())
            missing.push_back(file);
    };
    std::vector<PreparedArrangementRegion> prepared;
    std::size_t renderClipCount {};
    for (const auto& clip : track.audioClips) {
        if (clip.events.empty()) {
            if (!clip.usesEventTimeline
                && (clip.sourceFile != cydaw::base::File {}
                    || track.file != cydaw::base::File {}))
                ++renderClipCount;
        } else {
            renderClipCount += clip.events.size();
        }
    }
    prepared.reserve(renderClipCount * 2);

    // A sound to play: a clip of its own, or one of a clip's, the part of it
    // its clip lets hear. Its place is the song's; its times are the sound's.
    struct Heard {
        AudioClip* clip {};
        double start {};
        double from {};
        double to { std::numeric_limits<double>::infinity() };
        // Its clip's loop: every `turn`, until `until` in the song.
        double turn {};
        double until {};
        double edgeStart {};
        double edgeEnd {};
        double edgeFadeIn {};
        double edgeFadeOut {};
    };
    std::vector<AudioClip> eventClips;
    eventClips.reserve(renderClipCount * 2);
    std::vector<Heard> heardEvents;
    heardEvents.reserve(renderClipCount * 2);
    std::vector<Heard> clipsToRender;
    clipsToRender.reserve(renderClipCount * 2);
    for (auto& container : track.audioClips) {
        if (container.events.empty()) {
            if (!container.usesEventTimeline
                && (container.sourceFile != cydaw::base::File {}
                    || track.file != cydaw::base::File {})) {
                container.startSeconds = std::max(0.0, container.startSeconds);
                clipsToRender.push_back({ &container, container.startSeconds });
            }
            continue;
        }
        container.startSeconds = std::max(0.0, container.startSeconds);
        // What is heard of its content: once from edge to edge; looping, up
        // to the loop's end, then the loop (all in one when it starts with
        // the clip).
        const auto loop = clip_window::loopOf(container);
        struct Window {
            double from {};
            double to {};
            double at {};
            double turn {};
        };
        std::vector<Window> windows;
        if (loop.turn <= 0.0)
            windows.push_back({ 0.0, container.durationSeconds });
        else if (std::abs(loop.start) < 1.0e-9)
            windows.push_back({ 0.0, loop.end, 0.0, loop.turn });
        else
            windows = { { 0.0, loop.end }, { loop.start, loop.end, loop.end, loop.turn } };
        const auto containerEnd = container.startSeconds + container.durationSeconds;
        // What each of its sounds is rendered from: the clip without its
        // sounds, its takes and its versions (copied for each sound, they
        // made an edit slower with the square of their number).
        AudioClip bare;
        {
            auto events = std::exchange(container.events, {});
            auto takes = std::exchange(container.takes, {});
            auto versions = std::exchange(container.versions, {});
            auto comp = std::exchange(container.comp, {});
            bare = container;
            bare.activeTakeIndex = 0;
            container.events = std::move(events);
            container.takes = std::move(takes);
            container.versions = std::move(versions);
            container.comp = std::move(comp);
        }
        for (const auto& window : windows) {
            for (const auto& event : container.events) {
                const auto from = std::max(window.from, event.startSeconds) - event.startSeconds;
                // (To its end, whatever the sums give.)
                const auto to = event.startSeconds + event.durationSeconds <= window.to + 1.0e-9
                                    ? event.durationSeconds : window.to - event.startSeconds;
                if (to - from < 1.0e-6)
                    continue;
                const auto start = container.startSeconds + event.startSeconds + (window.at - window.from);
                if (start + from >= containerEnd - 1.0e-6)
                    continue;
                auto render = bare;
                render.id = event.id;
                render.name = event.name;
                render.startSeconds = std::max(0.0, start);
                render.sourceOffsetSeconds = event.sourceOffsetSeconds;
                render.durationSeconds = event.durationSeconds;
                render.sourceDurationSeconds = event.sourceDurationSeconds;
                render.colour = event.colour;
                render.sourceFile = event.sourceFile;
                render.sourceLengthSeconds = event.sourceLengthSeconds;
                render.fadeInSeconds = event.fadeInSeconds;
                render.fadeOutSeconds = event.fadeOutSeconds;
                render.sourceTempoBpm = event.sourceTempoBpm;
                render.stretchMode = event.stretchMode;
                render.pitchSemitones = event.pitchSemitones;
                render.stretchMarkers = event.stretchMarkers;
                render.eventGainDb = event.gainDb;
                render.soundLanes = event.lanes;
                // Container automation remains expressed in clip-local time.
                // Rendering this event uses event-local time, so translate the
                // immutable render copy without touching the editor model.
                shiftAutomation(render.automation, -event.startSeconds);
                eventClips.push_back(std::move(render));
                heardEvents.push_back({ nullptr, start, from, to, window.turn, containerEnd, container.startSeconds, containerEnd,
                                        std::max(0.0, container.fadeInSeconds), std::max(0.0, container.fadeOutSeconds) });
            }
        }
    }
    for (std::size_t index = 0; index < eventClips.size(); ++index) {
        heardEvents[index].clip = &eventClips[index];
        clipsToRender.push_back(heardEvents[index]);
    }

    for (const auto& heard : clipsToRender) {
        auto& clip = *heard.clip;
        if (clip.sourceFile == cydaw::base::File {})
            clip.sourceFile = track.file;
        if (clip.takes.empty())
            clip.takes.push_back({
                clip.name.isNotEmpty()
                    ? clip.name
                    : clip.sourceFile.getFileNameWithoutExtension(),
                clip.sourceFile,
                clip.sourceLengthSeconds
            });
        clip.activeTakeIndex = std::min(
            clip.activeTakeIndex, clip.takes.size() - 1);
        auto& activeTake = clip.takes[clip.activeTakeIndex];
        if (activeTake.sourceFile == cydaw::base::File {})
            activeTake.sourceFile = clip.sourceFile;
        clip.sourceFile = activeTake.sourceFile;
        const auto facts = sourceFacts(clip.sourceFile, pass);
        if (!facts)
            noteMissing(clip.sourceFile);
        // A missing file is taken to be as long as what the clip plays of it.
        const auto sourceLength = facts
                                      ? facts->seconds()
                                      : std::max({ 0.001, clip.sourceLengthSeconds,
                                                   std::max(0.0, clip.sourceOffsetSeconds)
                                                       + (clip.sourceDurationSeconds > 0.0 ? clip.sourceDurationSeconds
                                                                                           : clip.durationSeconds) });
        const auto minimumDuration = 1.0 / (facts ? facts->rate : 48'000.0);
        clip.startSeconds = std::max(0.0, clip.startSeconds);
        clip.sourceOffsetSeconds = cydaw::base::limit(
            0.0, std::max(0.0, sourceLength - minimumDuration),
            clip.sourceOffsetSeconds);
        clip.sourceDurationSeconds = cydaw::base::limit(
            minimumDuration,
            std::max(minimumDuration, sourceLength - clip.sourceOffsetSeconds),
            clip.sourceDurationSeconds > 0.0
                ? clip.sourceDurationSeconds
                : clip.durationSeconds);
        clip.durationSeconds = cydaw::base::limit(
            0.001, 86'400.0, clip.durationSeconds);
        clip.fadeInSeconds = cydaw::base::limit(
            0.0, clip.durationSeconds, clip.fadeInSeconds);
        clip.fadeOutSeconds = cydaw::base::limit(
            0.0, clip.durationSeconds, clip.fadeOutSeconds);
        if (clip.name.isEmpty())
            clip.name = clip.sourceFile.getFileNameWithoutExtension();
        clip.sourceLengthSeconds = sourceLength;
        activeTake.sourceLengthSeconds = sourceLength;
        if (activeTake.name.isEmpty())
            activeTake.name = clip.sourceFile.getFileNameWithoutExtension();
        struct WarpPoint {
            double source {};
            double timeline {};
        };
        std::vector<WarpPoint> warpPoints;
        warpPoints.reserve(clip.stretchMarkers.size() + 2);
        warpPoints.push_back({ clip.sourceOffsetSeconds, 0.0 });
        std::sort(clip.stretchMarkers.begin(), clip.stretchMarkers.end(),
                  [](const auto& left, const auto& right) {
                      return left.sourceSeconds < right.sourceSeconds;
                  });
        auto previousSource = clip.sourceOffsetSeconds;
        auto previousTimeline = 0.0;
        const auto sourceEnd = clip.sourceOffsetSeconds
                               + clip.sourceDurationSeconds;
        for (const auto& marker : clip.stretchMarkers) {
            // Raw: never stretched, its points (if any) left aside.
            if (clip.stretchMode == StretchMode::raw)
                break;
            if (marker.sourceSeconds <= previousSource + minimumDuration
                || marker.sourceSeconds >= sourceEnd - minimumDuration
                || marker.timelineSeconds <= previousTimeline + 0.0005
                || marker.timelineSeconds >= clip.durationSeconds - 0.0005)
                continue;
            warpPoints.push_back(
                { marker.sourceSeconds, marker.timelineSeconds });
            previousSource = marker.sourceSeconds;
            previousTimeline = marker.timelineSeconds;
        }
        warpPoints.push_back({ sourceEnd, clip.durationSeconds });

        // The passages it plays: its comp's (each from a take, meeting the
        // next with a short crossfade), or the active take throughout.
        struct Passage {
            double from {};
            double to {};
            std::size_t take {};
            double fadeIn {};
            double fadeOut {};
            // What its clip's edge cut of its fades.
            double fadeInBefore {};
            double fadeOutAfter {};
        };
        std::vector<Passage> passages;
        if (clip.comp.empty() || clip.takes.size() < 2) {
            const auto from = std::max(0.0, heard.from);
            const auto to = std::min(clip.durationSeconds, heard.to);
            passages.push_back({ from, to, clip.activeTakeIndex, clip.fadeInSeconds, clip.fadeOutSeconds, from, clip.durationSeconds - to });
        } else {
            constexpr double crossfade = 0.01;
            for (const auto& part : clip.comp) {
                const auto from = cydaw::base::limit(0.0, clip.durationSeconds, part.startSeconds);
                const auto to = cydaw::base::limit(from, clip.durationSeconds, part.endSeconds);
                if (to - from < 0.0005)
                    continue;
                const auto atStart = from <= 1.0e-6;
                const auto atEnd = to >= clip.durationSeconds - 1.0e-6;
                passages.push_back({ atStart ? 0.0 : std::max(0.0, from - crossfade * 0.5),
                                     atEnd ? clip.durationSeconds : std::min(clip.durationSeconds, to + crossfade * 0.5),
                                     std::min(part.take, clip.takes.size() - 1),
                                     atStart ? clip.fadeInSeconds : crossfade,
                                     atEnd ? clip.fadeOutSeconds : crossfade });
            }
        }
        for (const auto& passage : passages) {
            const auto& take = clip.takes[passage.take];
            const auto file = take.sourceFile != cydaw::base::File {} ? take.sourceFile : clip.sourceFile;
            for (std::size_t segmentIndex = 1; segmentIndex < warpPoints.size(); ++segmentIndex) {
                const auto& first = warpPoints[segmentIndex - 1];
                const auto& last = warpPoints[segmentIndex];
                auto from = std::max(passage.from, first.timeline);
                const auto to = std::min(passage.to, last.timeline);
                if (to - from < 1.0e-6)
                    continue;
                const auto speed = (last.source - first.source) / std::max(1.0e-9, last.timeline - first.timeline);
                // In the take's file: where the clip's own source is, moved by
                // the take's shift (before the file's start: later).
                auto sourceFrom = first.source + (from - first.timeline) * speed + take.shiftSeconds;
                if (sourceFrom < 0.0) {
                    from += -sourceFrom / std::max(1.0e-9, speed);
                    sourceFrom = 0.0;
                    if (to - from < 1.0e-6)
                        continue;
                }
                auto segment = clip;
                segment.comp.clear();
                segment.versions.clear();
                segment.sourceFile = file;
                segment.startSeconds = heard.start + from;
                segment.sourceOffsetSeconds = sourceFrom;
                segment.sourceDurationSeconds = (to - from) * speed;
                segment.durationSeconds = to - from;
                segment.fadeInSeconds = from <= passage.from + 1.0e-9 ? passage.fadeIn : 0.0;
                segment.fadeOutSeconds = to >= passage.to - 1.0e-9 ? passage.fadeOut : 0.0;
                shiftAutomation(segment.automation, -from);
                shiftLanes(segment.soundLanes, -from);
                const auto read = sourceFacts(file, pass);
                if (!read) {
                    noteMissing(file);
                    break;
                }
                const auto begins = segment.fadeInSeconds > 0.0;
                const auto ends = segment.fadeOutSeconds > 0.0;
                const auto total = heard.turn > 0.0 ? heard.until - segment.startSeconds : 0.0;
                prepared.push_back({ std::move(segment), *read, heard.turn, total, begins ? passage.fadeInBefore : 0.0,
                                     ends ? passage.fadeOutAfter : 0.0, heard.edgeStart, heard.edgeEnd, heard.edgeFadeIn,
                                     heard.edgeFadeOut });
            }
        }
    }
    track.clipSource->setArrangement(std::move(prepared), track.transportSource.isPlaying());
    track.missingArrangement = std::move(missing);
    refreshTransportRanges();
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::rebuildLauncherPlans(PlaybackTrack& track)
{
    if (arrangementBatchDepth_ > 0) {
        track.launcherPlansPending = true;
        return cydaw::base::Result::ok();
    }
    const auto pass = ++sourcePass_;
    std::vector<cydaw::base::File> missing;
    std::vector<PreparedLauncherScene> scenes;
    scenes.reserve(track.launcherClips.size());
    for (auto& clip : track.launcherClips) {
        if (clip.sourceFile == cydaw::base::File {})
            clip.sourceFile = track.file;
        normaliseLauncherClipTimeline(clip);
        std::vector<AudioEvent> events = clip.events;
        if (!clip.usesEventTimeline && events.empty()
            && clip.sourceFile != cydaw::base::File {})
            events.push_back({
                0, clip.name, 0.0, clip.sourceOffsetSeconds,
                clip.durationSeconds, clip.durationSeconds, clip.colour,
                clip.sourceFile, 0.0 });
        std::vector<PreparedArrangementRegion> prepared;
        for (const auto& event : events) {
            const auto facts = sourceFacts(event.sourceFile, pass);
            if (!facts) {
                if (std::ranges::find(missing, event.sourceFile) == missing.end())
                    missing.push_back(event.sourceFile);
                continue;
            }
            AudioClip render;
            render.id = event.id;
            render.name = event.name;
            render.startSeconds = std::max(0.0, event.startSeconds);
            render.sourceOffsetSeconds = event.sourceOffsetSeconds;
            render.durationSeconds = event.durationSeconds;
            render.sourceDurationSeconds = event.sourceDurationSeconds;
            render.colour = event.colour;
            render.sourceFile = event.sourceFile;
            render.sourceLengthSeconds = event.sourceLengthSeconds;
            render.fadeInSeconds = event.fadeInSeconds;
            render.fadeOutSeconds = event.fadeOutSeconds;
            render.sourceTempoBpm = event.sourceTempoBpm;
            render.stretchMode = event.stretchMode;
            render.pitchSemitones = event.pitchSemitones;
            render.stretchMarkers = event.stretchMarkers;
            render.eventGainDb = event.gainDb;
            render.soundLanes = event.lanes;
            render.automation = clip.automation;
            shiftAutomation(render.automation, -event.startSeconds);
            // Raw: never stretched, its points (if any) left aside.
            if (event.stretchMarkers.empty() || event.stretchMode == StretchMode::raw) {
                prepared.push_back({ std::move(render), *facts });
                continue;
            }
            struct WarpPoint { double source; double timeline; };
            std::vector<WarpPoint> points;
            points.push_back({ event.sourceOffsetSeconds, 0.0 });
            auto markers = event.stretchMarkers;
            std::sort(markers.begin(), markers.end(),
                      [](const auto& left, const auto& right) {
                          return left.sourceSeconds < right.sourceSeconds;
                      });
            for (const auto& marker : markers)
                if (marker.sourceSeconds > points.back().source + 0.000001
                    && marker.timelineSeconds
                           > points.back().timeline + 0.000001)
                    points.push_back({ marker.sourceSeconds,
                                       marker.timelineSeconds });
            points.push_back({ event.sourceOffsetSeconds
                                   + event.sourceDurationSeconds,
                               event.durationSeconds });
            for (std::size_t index = 1; index < points.size(); ++index) {
                auto segment = render;
                segment.startSeconds = render.startSeconds
                                       + points[index - 1].timeline;
                segment.sourceOffsetSeconds = points[index - 1].source;
                segment.sourceDurationSeconds = points[index].source
                                                - points[index - 1].source;
                segment.durationSeconds = points[index].timeline
                                          - points[index - 1].timeline;
                segment.fadeInSeconds = index == 1
                                            ? render.fadeInSeconds : 0.0;
                segment.fadeOutSeconds = index + 1 == points.size()
                                             ? render.fadeOutSeconds : 0.0;
                shiftAutomation(segment.automation,
                                -points[index - 1].timeline);
                shiftLanes(segment.soundLanes, -points[index - 1].timeline);
                prepared.push_back({ std::move(segment), *facts });
            }
        }
        scenes.push_back({ clip.sceneIndex, std::move(prepared), clip.durationSeconds, clip.playStartSeconds, clip.playEndSeconds,
                           clip.loopStartSeconds, clip.loopEndSeconds, clip.looping });
    }
    track.clipSource->setScenes(std::move(scenes), track.transportSource.isPlaying());
    track.missingLauncher = std::move(missing);
    return cydaw::base::Result::ok();
}

void AudioTrackController::recordArrangementEdit(
    PlaybackTrack& track,
    std::vector<AudioClip> previous)
{
    if (sameArrangement(previous, track.audioClips))
        return;
    static constexpr std::size_t maximumHistorySize = 32;
    const auto foundTrack = std::find_if(
        tracks_.begin(), tracks_.end(), [&track](const auto& candidate) {
            return candidate.get() == &track;
        });
    if (foundTrack != tracks_.end()) {
        const auto trackIndex = static_cast<std::size_t>(
            std::distance(tracks_.begin(), foundTrack));
        if (arrangementEditBatch_.has_value()) {
            const auto alreadyCaptured = std::any_of(
                arrangementEditBatch_->tracks.begin(),
                arrangementEditBatch_->tracks.end(),
                [trackIndex](const auto& state) {
                    return state.trackIndex == trackIndex;
                });
            if (!alreadyCaptured)
                arrangementEditBatch_->tracks.push_back(
                    { trackIndex, previous });
        } else {
            ArrangementSessionState state;
            state.tracks.push_back({ trackIndex, previous });
            arrangementSessionUndoStates_.push_back(std::move(state));
            ++arrangementEditSteps_;
            if (arrangementSessionUndoStates_.size() > maximumHistorySize)
                arrangementSessionUndoStates_.erase(
                    arrangementSessionUndoStates_.begin());
            arrangementSessionRedoStates_.clear();
        }
    }
    track.arrangementEditUndoStates.push_back(std::move(previous));
    if (track.arrangementEditUndoStates.size() > maximumHistorySize)
        track.arrangementEditUndoStates.erase(
            track.arrangementEditUndoStates.begin());
    track.arrangementEditRedoStates.clear();
}

bool AudioTrackController::restoreArrangementSessionState(
    const ArrangementSessionState& state,
    ArrangementSessionState& inverse)
{
    inverse.tracks.clear();
    inverse.tracks.reserve(state.tracks.size());
    for (const auto& target : state.tracks) {
        const auto* track = findTrack(target.trackIndex);
        if (track == nullptr)
            return false;
        inverse.tracks.push_back(
            { target.trackIndex, track->audioClips });
    }

    std::size_t restoredCount {};
    for (const auto& target : state.tracks) {
        auto* track = findTrack(target.trackIndex);
        if (track == nullptr
            || !restoreArrangementEditState(*track, target.clips)) {
            for (std::size_t rollbackIndex = 0;
                 rollbackIndex < restoredCount; ++rollbackIndex) {
                if (auto* rollbackTrack = findTrack(
                        inverse.tracks[rollbackIndex].trackIndex))
                    (void) restoreArrangementEditState(
                        *rollbackTrack,
                        inverse.tracks[rollbackIndex].clips);
            }
            return false;
        }
        ++restoredCount;
    }
    return true;
}

bool AudioTrackController::restoreArrangementEditState(
    PlaybackTrack& track,
    const std::vector<AudioClip>& state)
{
    const auto previous = track.audioClips;
    track.audioClips = state;
    if (rebuildArrangementPlan(track).failed()) {
        track.audioClips = previous;
        (void) rebuildArrangementPlan(track);
        return false;
    }
    return true;
}

void AudioTrackController::clearTracks()
{
    stop();
    stopAudioClipPreview();
    arrangementEditBatch_.reset();
    arrangementSessionUndoStates_.clear();
    arrangementSessionRedoStates_.clear();
    for (auto& track : tracks_)
        mixerSource_.removeInputSource(&track->latencySource);
    tracks_.clear();
    refreshTransportRanges();
    refreshLatencyCompensation();
}

bool AudioTrackController::removeAudioTrack(const std::size_t index)
{
    if (index >= tracks_.size())
        return false;
    stopAudioClipPreview();
    arrangementEditBatch_.reset();
    arrangementSessionUndoStates_.clear();
    arrangementSessionRedoStates_.clear();
    mixerSource_.removeInputSource(&tracks_[index]->latencySource);
    tracks_.erase(tracks_.begin() + static_cast<std::ptrdiff_t>(index));
    refreshTransportRanges();
    refreshLatencyCompensation();
    return true;
}

bool AudioTrackController::setMidiClipStartBeats(const std::uint64_t trackId,
                                                 const std::uint64_t clipId,
                                                 const double startBeats)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return false;
    clip->startBeats = std::max(0.0, startBeats);
    publishMidiSequence(*track);
    return true;
}

bool AudioTrackController::setArrangementMidiClips(const std::uint64_t trackId, std::vector<MidiClip> clips,
                                                   std::vector<std::uint64_t>* const ids)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr || (midiRecordingActive_.load(std::memory_order_acquire) && midiRecordingTrackId_ == trackId))
        return false;
    std::vector<MidiClip> next;
    next.reserve(track->clips.size() + clips.size());
    for (auto& clip : track->clips)
        if (clip.launcherScene >= 0)
            next.push_back(clip);
    if (ids != nullptr)
        ids->clear();
    for (auto& clip : clips) {
        clip.launcherScene = -1;
        if (clip.id == 0)
            clip.id = nextMidiClipId_++;
        nextMidiClipId_ = std::max(nextMidiClipId_, clip.id + 1);
        giveNumbers(clip);
        if (ids != nullptr)
            ids->push_back(clip.id);
        next.push_back(std::move(clip));
    }
    track->clips = std::move(next);
    publishMidiSequence(*track);
    return true;
}

bool AudioTrackController::setMidiClipPresentation(const std::uint64_t trackId,
                                                   const std::uint64_t clipId,
                                                   cydaw::base::Text name,
                                                   const std::uint32_t colour)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return false;
    if (name.trim().isNotEmpty())
        clip->name = name.trim();
    if (colour != 0)
        clip->colour = colour;
    return true;
}

bool AudioTrackController::moveAudioTrack(const std::size_t fromIndex,
                                          const std::size_t toIndex)
{
    if (fromIndex >= tracks_.size() || toIndex >= tracks_.size())
        return false;
    if (fromIndex == toIndex)
        return true;
    auto moving = std::move(tracks_[fromIndex]);
    tracks_.erase(tracks_.begin() + static_cast<std::ptrdiff_t>(fromIndex));
    tracks_.insert(tracks_.begin() + static_cast<std::ptrdiff_t>(toIndex),
                   std::move(moving));
    arrangementEditBatch_.reset();
    arrangementSessionUndoStates_.clear();
    arrangementSessionRedoStates_.clear();
    refreshLatencyCompensation();
    return true;
}

std::size_t AudioTrackController::trackCount() const noexcept
{
    return tracks_.size();
}

AudioTrackController::TrackInfo AudioTrackController::trackInfo(const std::size_t index) const
{
    const auto* track = findTrack(index);
    if (track == nullptr)
        return {};

    TrackInfo result;
    result.file = track->file;
    result.lengthSeconds = track->clipSource->arrangementLengthSeconds();
    result.gainDb = track->gainDb;
    result.pan = track->pan;
    result.muted = track->muted;
    result.solo = track->solo;
    result.armed = track->armed;
    result.inputBusId = track->inputBusId;
    if (!track->audioClips.empty()) {
        const auto& clip = track->audioClips.front();
        result.clipStartSeconds = clip.startSeconds;
        result.sourceOffsetSeconds = clip.sourceOffsetSeconds;
        result.clipDurationSeconds = clip.durationSeconds;
        result.sourceLengthSeconds = clip.sourceLengthSeconds;
    }
    result.driveDb = track->driveDb;
    result.filterCutoffHz = track->filterCutoffHz;
    result.latencyCompensationSamples = track->latencySource.delaySamples();
    result.clips = track->audioClips;
    result.plugins.reserve(track->gainPanSource.pluginCount());
    for (std::size_t pluginIndex = 0; pluginIndex < track->gainPanSource.pluginCount(); ++pluginIndex)
        if (const auto* host = track->gainPanSource.pluginHost(pluginIndex))
            result.plugins.push_back({ host->pluginFile(), host->pluginName(), host->isRunning(),
                                       host->missedBlockCount(), host->latencySamples(), host->sleepInfo(),
                                       host->offlineReason(), host->statusMessage(), host->stateMayBeStale() });
    return result;
}

AudioTrackController::TrackMixState AudioTrackController::trackMixState(const std::size_t index) const
{
    const auto* track = findTrack(index);
    if (track == nullptr)
        return {};
    return { track->gainDb, track->pan, track->muted, track->solo, track->armed, track->inputBusId, track->inputAfterEffects };
}

const std::vector<AudioTrackController::AudioClip>* AudioTrackController::audioClipsView(const std::size_t index) const
{
    const auto* track = findTrack(index);
    return track != nullptr ? &track->audioClips : nullptr;
}

cydaw::base::File AudioTrackController::trackFile(const std::size_t index) const
{
    const auto* track = findTrack(index);
    return track != nullptr ? track->file : cydaw::base::File {};
}

std::vector<AudioTrackController::MidiTrackSummary> AudioTrackController::midiTrackSummaries() const
{
    std::vector<MidiTrackSummary> result;
    result.reserve(midiTracks_.size());
    for (const auto& track : midiTracks_)
        result.push_back({ track->id, track->name, track->gainDb, track->pan, track->muted, track->solo,
                           track->armed });
    return result;
}

std::uint64_t AudioTrackController::midiTrackIdAt(const std::size_t index) const noexcept
{
    return index < midiTracks_.size() ? midiTracks_[index]->id : 0;
}

const std::vector<AudioTrackController::MidiClip>* AudioTrackController::midiClipsView(const std::uint64_t trackId) const
{
    for (const auto& track : midiTracks_)
        if (track->id == trackId)
            return &track->clips;
    return nullptr;
}

std::vector<AudioTrackController::TrackInfo::PluginInfo>
AudioTrackController::trackPlugins(const std::size_t index) const
{
    std::vector<TrackInfo::PluginInfo> plugins;
    const auto* track = findTrack(index);
    if (track == nullptr)
        return plugins;
    plugins.reserve(track->gainPanSource.pluginCount());
    for (std::size_t pluginIndex = 0;
         pluginIndex < track->gainPanSource.pluginCount(); ++pluginIndex)
        if (const auto* host = track->gainPanSource.pluginHost(pluginIndex))
            plugins.push_back({ host->pluginFile(), host->pluginName(),
                                host->isRunning(), host->missedBlockCount(),
                                host->latencySamples(), host->sleepInfo(),
                                host->offlineReason(), host->statusMessage(), host->stateMayBeStale() });
    return plugins;
}

std::vector<VirtualAudioBus> AudioTrackController::virtualBuses() const
{
    return virtualBusRouter_.buses();
}

std::optional<VirtualAudioBus> AudioTrackController::virtualBus(
    const std::uint64_t busId) const
{
    return virtualBusRouter_.bus(busId);
}

std::uint64_t AudioTrackController::addVirtualBus(
    const VirtualBusDirection direction)
{
    return virtualBusRouter_.addBus(direction);
}

bool AudioTrackController::updateVirtualBus(const VirtualAudioBus& bus)
{
    if (!virtualBusRouter_.updateBus(bus))
        return false;
    if (recorder_.isRecording()) {
        const auto armed = armedAudioTrack();
        if (armed.has_value()
            && tracks_[*armed]->inputBusId == bus.id)
            recorder_.setInputBus(virtualBusRouter_.bus(bus.id),
                                  virtualBusRouter_.graph(bus.id));
    }
    return true;
}

bool AudioTrackController::removeVirtualBus(const std::uint64_t busId)
{
    if (!virtualBusRouter_.removeBus(busId))
        return false;
    for (auto& track : tracks_)
        if (track->inputBusId == busId)
            track->inputBusId = virtualBusRouter_.defaultInputBusId();
    if (recorder_.isRecording()) {
        const auto armed = armedAudioTrack();
        if (armed.has_value())
            recorder_.setInputBus(
                virtualBusRouter_.bus(tracks_[*armed]->inputBusId),
                virtualBusRouter_.graph(tracks_[*armed]->inputBusId));
    }
    return true;
}

void AudioTrackController::replaceVirtualBuses(
    std::vector<VirtualAudioBus> buses)
{
    virtualBusRouter_.replaceBuses(std::move(buses));
    for (auto& track : tracks_) {
        const auto bus = virtualBusRouter_.bus(track->inputBusId);
        if (!bus.has_value()
            || bus->direction != VirtualBusDirection::input)
            track->inputBusId = virtualBusRouter_.defaultInputBusId();
    }
    if (recorder_.isRecording()) {
        const auto armed = armedAudioTrack();
        if (armed.has_value())
            recorder_.setInputBus(
                virtualBusRouter_.bus(tracks_[*armed]->inputBusId),
                virtualBusRouter_.graph(tracks_[*armed]->inputBusId));
    }
}

void AudioTrackController::resetVirtualBuses()
{
    virtualBusRouter_.resetToDefaults();
    for (auto& track : tracks_)
        track->inputBusId = virtualBusRouter_.defaultInputBusId();
    if (recorder_.isRecording())
        recorder_.setInputBus(
            virtualBusRouter_.bus(virtualBusRouter_.defaultInputBusId()),
            virtualBusRouter_.graph(virtualBusRouter_.defaultInputBusId()));
}

std::uint64_t AudioTrackController::defaultInputBusId() const noexcept
{
    return virtualBusRouter_.defaultInputBusId();
}

std::array<float, 2> AudioTrackController::virtualBusMeterLevels(
    const std::uint64_t busId) const noexcept
{
    return virtualBusRouter_.meterLevels(busId);
}

cydaw::base::Result AudioTrackController::setVirtualBusGraph(
    const std::uint64_t busId,
    const cydaw::engine::NativeDspGraph& graph)
{
    const auto result = virtualBusRouter_.setGraph(busId, graph);
    if (result.wasOk() && recorder_.isRecording()) {
        const auto armed = armedAudioTrack();
        if (armed.has_value() && tracks_[*armed]->inputBusId == busId)
            recorder_.setInputBus(virtualBusRouter_.bus(busId), graph);
    }
    return result;
}

cydaw::base::Result AudioTrackController::updateVirtualBusGraphParameters(
    const std::uint64_t busId,
    const cydaw::engine::NativeDspGraph& graph)
{
    return virtualBusRouter_.updateGraphParameters(busId, graph);
}

cydaw::engine::NativeDspGraph AudioTrackController::virtualBusGraph(
    const std::uint64_t busId) const
{
    return virtualBusRouter_.graph(busId);
}

std::vector<std::pair<std::uint64_t, float>>
AudioTrackController::virtualBusControlValues(const std::uint64_t busId) const
{
    return virtualBusRouter_.controlValues(busId);
}

cydaw::base::TextList AudioTrackController::physicalInputChannelNames() const
{
    if (auto* device = deviceManager_.getCurrentAudioDevice())
        return device->getInputChannelNames();
    return {};
}

cydaw::base::TextList AudioTrackController::physicalOutputChannelNames() const
{
    if (auto* device = deviceManager_.getCurrentAudioDevice())
        return device->getOutputChannelNames();
    return {};
}

AudioTrackController::DeviceChannels AudioTrackController::deviceChannels() const
{
    DeviceChannels channels;
    auto* device = deviceManager_.getCurrentAudioDevice();
    if (device == nullptr)
        return channels;
    // A bus counts the channels open, in order: those are the names it sees.
    const auto names = [](const cydaw::base::TextList& all, const cydaw::audio::ChannelSet& active) {
        cydaw::base::TextList open;
        for (auto index = 0; index < all.size(); ++index)
            if (active[index])
                open.add(all[index]);
        return open;
    };
    channels.inputNames = names(device->getInputChannelNames(), device->getActiveInputChannels());
    channels.outputNames = names(device->getOutputChannelNames(), device->getActiveOutputChannels());
    channels.activeInputs = channels.inputNames.size();
    channels.activeOutputs = channels.outputNames.size();
    channels.availableInputs = device->getInputChannelNames().size();
    channels.availableOutputs = device->getOutputChannelNames().size();
    return channels;
}

cydaw::base::Result AudioTrackController::setDeviceChannelCounts(const int inputs, const int outputs)
{
    auto* device = deviceManager_.getCurrentAudioDevice();
    if (device == nullptr)
        return cydaw::base::Result::fail(tr("error.recordInput"));
    auto setup = deviceManager_.getAudioDeviceSetup();
    const auto inputCount = cydaw::base::limit(0, device->getInputChannelNames().size(), inputs);
    const auto outputCount = cydaw::base::limit(1, std::max(1, device->getOutputChannelNames().size()), outputs);
    setup.useDefaultInputChannels = false;
    setup.useDefaultOutputChannels = false;
    setup.inputChannels.clear();
    setup.outputChannels.clear();
    if (inputCount > 0)
        setup.inputChannels.setRange(0, inputCount, true);
    setup.outputChannels.setRange(0, outputCount, true);
    if (const auto error = deviceManager_.setAudioDeviceSetup(setup, true); error.isNotEmpty())
        return cydaw::base::Result::fail(error);
    return cydaw::base::Result::ok();
}

int AudioTrackController::trackChannelCount(const std::size_t index) const noexcept
{
    const auto* track = findTrack(index);
    return track != nullptr ? track->channelCount : 2;
}

cydaw::base::Result AudioTrackController::setTrackChannelCount(const std::size_t index, const int channels)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.exportNoTrack"));
    const auto count = cydaw::engine::clampTrackChannels(channels);
    if (track->channelCount == count)
        return cydaw::base::Result::ok();
    // Out of the mixer while it changes: its chain is prepared again, in the
    // new format, as it goes back in; its clips and scenes are read again
    // into decks of that width.
    mixerSource_.removeInputSource(&track->latencySource);
    track->setChannels(count);
    track->clipSource->setArrangementPlaybackEnabled(arrangementPlaybackEnabled_.load(std::memory_order_acquire));
    auto result = rebuildArrangementPlan(*track);
    if (result.wasOk())
        result = rebuildLauncherPlans(*track);
    mixerSource_.addInputSource(&track->latencySource, false);
    joinSession(*track);
    refreshTransportRanges();
    (void) rebuildRouting();
    refreshLatencyCompensation();
    return result;
}

void AudioTrackController::setTrackInputAfterEffects(const std::size_t trackIndex, const bool afterEffects)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return;
    track->inputAfterEffects = afterEffects;
    if (recorder_.isRecording() && track->armed)
        recorder_.setAfterEffects(afterEffects);
}

void AudioTrackController::setVirtualBusTaps(const std::uint64_t busId,
                                             const std::vector<NativeDspRuntime::TapRequest>& taps)
{
    virtualBusRouter_.setTaps(busId, taps);
}

bool AudioTrackController::readVirtualBusTap(const std::uint64_t busId, const std::uint64_t nodeId, const bool input,
                                             cydaw::engine::AudioAnalysisFrame& frame) const
{
    return virtualBusRouter_.readTap(busId, nodeId, input, frame);
}

void AudioTrackController::virtualBusNodePeaks(const std::uint64_t busId, const std::vector<std::uint64_t>& nodes,
                                               std::vector<float>& left, std::vector<float>& right) const
{
    left.assign(nodes.size(), 0.0f);
    right.assign(nodes.size(), 0.0f);
    virtualBusRouter_.takeNodePeaks(busId, nodes.data(), nodes.size(), left.data(), right.data());
}

bool AudioTrackController::setTrackInputBus(const std::size_t trackIndex,
                                             const std::uint64_t busId)
{
    auto* track = findTrack(trackIndex);
    const auto bus = virtualBusRouter_.bus(busId);
    if (track == nullptr || !bus.has_value()
        || bus->direction != VirtualBusDirection::input)
        return false;
    track->inputBusId = busId;
    if (recorder_.isRecording() && track->armed)
        recorder_.setInputBus(bus, virtualBusRouter_.graph(busId));
    return true;
}

void AudioTrackController::setTrackMixer(const std::size_t index,
                                         const float gainDb,
                                         const float pan,
                                         const bool muted)
{
    if (auto* track = findTrack(index)) {
        track->gainDb = cydaw::base::limit(-60.0f, 12.0f, gainDb);
        track->pan = cydaw::base::limit(-1.0f, 1.0f, pan);
        track->muted = muted;
        track->gainPanSource.setPan(track->pan);
        refreshTrackGains();
    }
}

void AudioTrackController::setMasterGain(const float gainDb) noexcept
{
    const auto value = cydaw::base::limit(-60.0f, 12.0f, gainDb);
    masterGainDb_.store(value, std::memory_order_release);
    masterOutput_.setGain(masterMuted_.load(std::memory_order_acquire) ? 0.0f : cydaw::audio::Decibels::decibelsToGain(value));
}

void AudioTrackController::setMasterMuted(const bool muted) noexcept
{
    masterMuted_.store(muted, std::memory_order_release);
    setMasterGain(masterGainDb_.load(std::memory_order_acquire));
}

bool AudioTrackController::isMasterMuted() const noexcept
{
    return masterMuted_.load(std::memory_order_acquire);
}

cydaw::base::Result AudioTrackController::setMasterNativeDspGraph(const cydaw::engine::NativeDspGraph& graph)
{
    return masterOutput_.setChainGraph(graph);
}

cydaw::base::Result AudioTrackController::updateMasterNativeDspParameters(const cydaw::engine::NativeDspGraph& graph)
{
    return masterOutput_.updateChainParameters(graph);
}

void AudioTrackController::masterNodePeaks(const std::vector<std::uint64_t>& nodes, std::vector<float>& left,
                                           std::vector<float>& right) const
{
    left.assign(nodes.size(), 0.0f);
    right.assign(nodes.size(), 0.0f);
    masterOutput_.chain().takeNodePeaks(nodes.data(), nodes.size(), left.data(), right.data());
}

void AudioTrackController::trackNodePeaks(const std::size_t trackIndex, const std::vector<std::uint64_t>& nodes,
                                          std::vector<float>& left, std::vector<float>& right) const
{
    left.assign(nodes.size(), 0.0f);
    right.assign(nodes.size(), 0.0f);
    if (const auto* track = findTrack(trackIndex))
        track->gainPanSource.takeNodePeaks(nodes.data(), nodes.size(), left.data(), right.data());
}

void AudioTrackController::trackPluginPeaks(const std::size_t trackIndex, std::vector<float>& left, std::vector<float>& right)
{
    left.clear();
    right.clear();
    if (auto* track = findTrack(trackIndex))
        track->gainPanSource.takePluginPeaks(left, right);
}

void AudioTrackController::midiTrackNodePeaks(const std::uint64_t trackId, const std::vector<std::uint64_t>& nodes,
                                              std::vector<float>& left, std::vector<float>& right) const
{
    left.assign(nodes.size(), 0.0f);
    right.assign(nodes.size(), 0.0f);
    if (const auto* track = findMidiTrack(trackId))
        track->synth.effects.takeNodePeaks(nodes.data(), nodes.size(), left.data(), right.data());
}

namespace {
constexpr std::size_t kMostReadings = 1'024;
}

void AudioTrackController::masterNodeReadings(const std::uint64_t node, std::vector<float>& into) const
{
    into.resize(kMostReadings);
    into.resize(masterOutput_.chain().nodeReadings(node, into.data(), into.size()));
}

void AudioTrackController::trackNodeReadings(const std::size_t trackIndex, const std::uint64_t node, std::vector<float>& into) const
{
    into.resize(kMostReadings);
    const auto* track = findTrack(trackIndex);
    into.resize(track != nullptr ? track->gainPanSource.nodeReadings(node, into.data(), into.size()) : 0);
}

void AudioTrackController::midiTrackNodeReadings(const std::uint64_t trackId, const std::uint64_t node, std::vector<float>& into) const
{
    into.resize(kMostReadings);
    const auto* track = findMidiTrack(trackId);
    into.resize(track != nullptr ? track->synth.effects.nodeReadings(node, into.data(), into.size()) : 0);
}

void AudioTrackController::setMasterNativeAutomation(std::vector<NativeDspRuntime::AutomationLane> lanes)
{
    masterOutput_.chain().setAutomation(std::move(lanes));
}

std::vector<std::pair<std::uint64_t, float>> AudioTrackController::masterControlValues() const
{
    return masterOutput_.chain().controlValues();
}

void AudioTrackController::setMasterNodeTaps(const std::vector<NativeDspRuntime::TapRequest>& taps)
{
    masterOutput_.chain().setTaps(taps);
}

bool AudioTrackController::readMasterNodeTap(const std::uint64_t nodeId, const bool input,
                                             cydaw::engine::AudioAnalysisFrame& frame) const
{
    return masterOutput_.chain().readTap(nodeId, input, frame);
}

void AudioTrackController::silenceMasterOutput() noexcept
{
    masterOutput_.setGain(0.0f);
}

float AudioTrackController::masterGainDb() const noexcept
{
    return masterGainDb_.load(std::memory_order_acquire);
}

void AudioTrackController::setTrackSolo(const std::size_t index, const bool solo)
{
    if (auto* track = findTrack(index)) {
        track->solo = solo;
        refreshTrackGains();
    }
}

void AudioTrackController::setTrackArmed(const std::size_t index,
                                         const bool armed)
{
    if (index >= tracks_.size())
        return;
    for (std::size_t trackIndex = 0; trackIndex < tracks_.size(); ++trackIndex)
        tracks_[trackIndex]->armed = armed && trackIndex == index;
}

std::optional<std::size_t> AudioTrackController::armedAudioTrack() const noexcept
{
    for (std::size_t index = 0; index < tracks_.size(); ++index)
        if (tracks_[index]->armed)
            return index;
    return std::nullopt;
}

void AudioTrackController::setTrackClip(const std::size_t index,
                                        const double clipStartSeconds,
                                        const double sourceOffsetSeconds,
                                        const double clipDurationSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return;
    if (track->audioClips.empty()) {
        (void) addAudioClip(index, clipStartSeconds, sourceOffsetSeconds,
                            clipDurationSeconds,
                            track->file.getFileNameWithoutExtension());
        return;
    }
    (void) updateAudioClip(index, track->audioClips.front().id,
                           clipStartSeconds, sourceOffsetSeconds,
                           clipDurationSeconds);
}

std::vector<AudioTrackController::AudioClip>
AudioTrackController::audioClips(const std::size_t index) const
{
    const auto* track = findTrack(index);
    auto clips = track != nullptr ? track->audioClips
                                  : std::vector<AudioClip> {};
    for (auto& clip : clips)
        normaliseAudioClipTimeline(clip);
    return clips;
}

std::optional<AudioTrackController::AudioClip> AudioTrackController::audioClip(
    const std::size_t index, const std::uint64_t clipId) const
{
    const auto* track = findTrack(index);
    if (track == nullptr)
        return std::nullopt;
    const auto found = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return std::nullopt;
    auto result = *found;
    normaliseAudioClipTimeline(result);
    return result;
}

std::vector<AudioTrackController::AudioEvent>
AudioTrackController::audioClipEvents(
    const std::size_t index, const std::uint64_t clipId) const
{
    const auto clip = audioClip(index, clipId);
    if (!clip.has_value())
        return {};
    if (clip->usesEventTimeline || !clip->events.empty())
        return clip->events;
    if (clip->sourceFile == cydaw::base::File {})
        return {};
    return { AudioEvent {
        clip->id, clip->name, 0.0, clip->sourceOffsetSeconds,
        clip->durationSeconds, clip->sourceDurationSeconds, clip->colour,
        clip->sourceFile, clip->sourceLengthSeconds, clip->fadeInSeconds,
        clip->fadeOutSeconds, clip->sourceTempoBpm, clip->stretchMode,
        clip->stretchMarkers } };
}

std::uint64_t AudioTrackController::addAudioClip(
    const std::size_t index,
    const double startSeconds,
    const double sourceOffsetSeconds,
    const double durationSeconds,
    cydaw::base::Text name,
    const std::uint32_t colour,
    cydaw::base::File sourceFile,
    const double fadeInSeconds,
    const double fadeOutSeconds,
    const bool keepMissingSource)
{
    auto* track = findTrack(index);
    if (track == nullptr
        || track->audioClips.size() >= maximumAudioClipsPerTrack)
        return 0;
    if (!keepMissingSource && sourceFile != cydaw::base::File {} && openSource(sourceFile) == nullptr)
        return 0;
    auto previous = track->audioClips;
    const auto id = nextAudioClipId_++;
    const auto emptyContainer = sourceFile == cydaw::base::File {}
                                && track->file == cydaw::base::File {};
    if (sourceFile == cydaw::base::File {})
        sourceFile = track->file;
    track->audioClips.push_back({ id, std::move(name), startSeconds,
                                  sourceOffsetSeconds, durationSeconds,
                                  durationSeconds,
                                  colour, std::move(sourceFile), 0.0,
                                  fadeInSeconds, fadeOutSeconds });
    auto& added = track->audioClips.back();
    added.playEndSeconds = added.durationSeconds;
    added.loopEndSeconds = added.durationSeconds;
    added.usesEventTimeline = emptyContainer;
    normaliseAudioClipTimeline(added);
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips.pop_back();
        return 0;
    }
    recordArrangementEdit(*track, std::move(previous));
    return id;
}

std::uint64_t AudioTrackController::addEmptyAudioClip(
    const std::size_t index, const double startSeconds, const double durationSeconds,
    cydaw::base::Text name, const std::uint32_t colour)
{
    auto* track = findTrack(index);
    if (track == nullptr || track->audioClips.size() >= maximumAudioClipsPerTrack)
        return 0;
    auto previous = track->audioClips;
    AudioClip clip;
    clip.id = nextAudioClipId_++;
    clip.name = std::move(name);
    clip.startSeconds = std::max(0.0, startSeconds);
    clip.durationSeconds = durationSeconds;
    clip.sourceDurationSeconds = durationSeconds;
    clip.colour = colour;
    clip.playEndSeconds = durationSeconds;
    clip.loopEndSeconds = durationSeconds;
    clip.usesEventTimeline = true;
    normaliseAudioClipTimeline(clip);
    const auto id = clip.id;
    track->audioClips.push_back(std::move(clip));
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips.pop_back();
        return 0;
    }
    recordArrangementEdit(*track, std::move(previous));
    return id;
}

bool AudioTrackController::setAudioClipPresentation(const std::size_t index, const std::uint64_t clipId,
                                                    cydaw::base::Text name, const std::uint32_t colour)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto found = std::ranges::find_if(track->audioClips, [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return false;
    auto previous = track->audioClips;
    if (name.trim().isNotEmpty())
        found->name = name.trim();
    if (colour != 0)
        found->colour = colour;
    // Nothing heard changes: no plan to make again.
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

cydaw::base::Result AudioTrackController::addAudioClipFromFile(
    const std::size_t index,
    const cydaw::base::File& sourceFile,
    const double startSeconds,
    std::uint64_t* const newClipId)
{
    if (findTrack(index) == nullptr)
        return cydaw::base::Result::fail(tr("error.exportNoTrack"));
    auto reader = std::unique_ptr<cydaw::audio::AudioFormatReader>(
        formatManager_.createReaderFor(sourceFile));
    if (reader == nullptr || reader->sampleRate <= 0.0
        || reader->lengthInSamples <= 0)
        return cydaw::base::Result::fail(tr("error.openAudio", "file",
                                     sourceFile.getFileName()));
    const auto duration = static_cast<double>(reader->lengthInSamples)
                          / reader->sampleRate;
    const auto id = addAudioClip(
        index, startSeconds, 0.0, duration,
        sourceFile.getFileNameWithoutExtension(), 0xff53d0c2, sourceFile);
    if (id == 0)
        return cydaw::base::Result::fail("Could not add the audio region to this track");
    if (newClipId != nullptr)
        *newClipId = id;
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::addAudioTake(
    const std::size_t index,
    const std::uint64_t clipId,
    const cydaw::base::File& sourceFile,
    const bool activate,
    const bool fitClipToTake)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.recordedTakeTrack"));
    const auto found = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return cydaw::base::Result::fail(tr("error.audioTakeClip"));
    if (found->takes.size() >= maximumAudioTakesPerClip)
        return cydaw::base::Result::fail(
            tr("error.audioTakeLimit", "count",
               cydaw::base::Text(static_cast<int>(maximumAudioTakesPerClip))));

    auto reader = std::unique_ptr<cydaw::audio::AudioFormatReader>(
        formatManager_.createReaderFor(sourceFile));
    if (reader == nullptr || reader->sampleRate <= 0.0
        || reader->lengthInSamples <= 0)
        return cydaw::base::Result::fail(
            tr("error.openAudio", "file", sourceFile.getFileName()));
    const auto sourceLength = static_cast<double>(reader->lengthInSamples)
                              / reader->sampleRate;

    auto previous = track->audioClips;
    auto clipBefore = *found;
    auto takeName = sourceFile.getFileNameWithoutExtension();
    if (takeName.isEmpty())
        takeName = tr("audioTake.defaultName", "count",
                      cydaw::base::Text(static_cast<int>(found->takes.size() + 1)));
    found->takes.push_back({ takeName, sourceFile, sourceLength });
    if (activate) {
        found->activeTakeIndex = found->takes.size() - 1;
        found->sourceFile = sourceFile;
        found->sourceLengthSeconds = sourceLength;
        if (fitClipToTake) {
            found->sourceOffsetSeconds = 0.0;
            found->durationSeconds = sourceLength;
            found->sourceDurationSeconds = sourceLength;
        }
    }
    if (const auto result = rebuildArrangementPlan(*track); result.failed()) {
        *found = std::move(clipBefore);
        (void) rebuildArrangementPlan(*track);
        return result;
    }
    recordArrangementEdit(*track, std::move(previous));
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::replaceAudioTakes(
    const std::size_t index,
    const std::uint64_t clipId,
    std::vector<AudioTake> takes,
    const std::size_t activeTakeIndex)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.recordedTakeTrack"));
    const auto found = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return cydaw::base::Result::fail(tr("error.audioTakeClip"));
    if (takes.empty() || takes.size() > maximumAudioTakesPerClip
        || activeTakeIndex >= takes.size())
        return cydaw::base::Result::fail(tr("error.audioTakeState"));

    for (auto& take : takes) {
        // A take whose file is missing keeps its place and its path.
        if (const auto reader = openSource(take.sourceFile); reader != nullptr)
            take.sourceLengthSeconds = static_cast<double>(reader->lengthInSamples)
                                       / reader->sampleRate;
        if (take.name.isEmpty())
            take.name = take.sourceFile.getFileNameWithoutExtension();
    }

    auto previous = track->audioClips;
    const auto clipBefore = *found;
    found->takes = std::move(takes);
    found->activeTakeIndex = activeTakeIndex;
    found->sourceFile = found->takes[activeTakeIndex].sourceFile;
    found->sourceLengthSeconds =
        found->takes[activeTakeIndex].sourceLengthSeconds;
    if (const auto result = rebuildArrangementPlan(*track); result.failed()) {
        *found = clipBefore;
        (void) rebuildArrangementPlan(*track);
        return result;
    }
    recordArrangementEdit(*track, std::move(previous));
    return cydaw::base::Result::ok();
}

bool AudioTrackController::setActiveAudioTake(
    const std::size_t index,
    const std::uint64_t clipId,
    const std::size_t takeIndex)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end() || takeIndex >= found->takes.size())
        return false;
    if (found->activeTakeIndex == takeIndex)
        return true;

    auto previous = track->audioClips;
    const auto clipBefore = *found;
    found->activeTakeIndex = takeIndex;
    found->sourceFile = found->takes[takeIndex].sourceFile;
    found->sourceLengthSeconds = found->takes[takeIndex].sourceLengthSeconds;
    if (rebuildArrangementPlan(*track).failed()) {
        *found = clipBefore;
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

bool AudioTrackController::removeAudioTake(
    const std::size_t index,
    const std::uint64_t clipId,
    const std::size_t takeIndex)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end() || found->takes.size() <= 1
        || takeIndex >= found->takes.size())
        return false;

    auto previous = track->audioClips;
    const auto clipBefore = *found;
    found->takes.erase(found->takes.begin()
                       + static_cast<std::ptrdiff_t>(takeIndex));
    if (takeIndex < found->activeTakeIndex)
        --found->activeTakeIndex;
    else if (takeIndex == found->activeTakeIndex)
        found->activeTakeIndex = std::min(takeIndex, found->takes.size() - 1);
    found->sourceFile = found->takes[found->activeTakeIndex].sourceFile;
    found->sourceLengthSeconds =
        found->takes[found->activeTakeIndex].sourceLengthSeconds;
    if (rebuildArrangementPlan(*track).failed()) {
        *found = clipBefore;
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

bool AudioTrackController::updateAudioClip(
    const std::size_t index,
    const std::uint64_t clipId,
    const double startSeconds,
    const double sourceOffsetSeconds,
    const double durationSeconds,
    const double fadeInSeconds,
    const double fadeOutSeconds,
    const double sourceDurationSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return false;
    auto previousClips = track->audioClips;
    const auto previous = *found;
    if (found->usesEventTimeline || !found->events.empty()) {
        const auto by = startSeconds - found->startSeconds;
        const auto longer = durationSeconds - found->durationSeconds;
        if (std::abs(by) < 0.000001 && sourceDurationSeconds >= 0.0
            && std::abs(sourceDurationSeconds - found->sourceDurationSeconds) < 0.000001
            && std::abs(longer) > 0.000001) {
            // As much of its source, over another length: stretched.
            clip_window::stretch(*found, durationSeconds);
        } else {
            // Its left edge moved over its content (with another length), or
            // the clip itself; then its right edge.
            if (std::abs(by) > 0.000001 && std::abs(longer) > 0.000001)
                (void) clip_window::moveLeftEdge(*found, by);
            (void) clip_window::moveRightEdge(*found, durationSeconds);
        }
    }
    const auto wholeLoop = !found->looping && std::abs(found->loopStartSeconds) < 0.000001
                           && std::abs(found->loopEndSeconds - found->durationSeconds) < 0.000001;
    found->startSeconds = startSeconds;
    found->sourceOffsetSeconds = sourceOffsetSeconds;
    found->durationSeconds = durationSeconds;
    found->sourceDurationSeconds = sourceDurationSeconds >= 0.0
                                       ? sourceDurationSeconds
                                       : durationSeconds;
    std::erase_if(
        found->stretchMarkers,
        [found](const auto& marker) {
            return marker.sourceSeconds
                           <= found->sourceOffsetSeconds + 0.0005
                   || marker.sourceSeconds
                          >= found->sourceOffsetSeconds
                                 + found->sourceDurationSeconds - 0.0005
                   || marker.timelineSeconds <= 0.0005
                   || marker.timelineSeconds
                          >= found->durationSeconds - 0.0005;
        });
    if (fadeInSeconds >= 0.0)
        found->fadeInSeconds = fadeInSeconds;
    if (fadeOutSeconds >= 0.0)
        found->fadeOutSeconds = fadeOutSeconds;
    if (wholeLoop)
        found->loopEndSeconds = found->durationSeconds;
    // Longer than its loop: it goes round it.
    if (clip_window::loopOf(*found).turn > 0.0 && !clip_window::holdSounds(*found))
        found->looping = false;
    if (rebuildArrangementPlan(*track).failed()) {
        *found = previous;
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previousClips));
    return true;
}

bool AudioTrackController::stretchAudioClip(
    const std::size_t index, const std::uint64_t clipId,
    const double timelineDurationSeconds)
{
    const auto clip = audioClip(index, clipId);
    if (!clip.has_value())
        return false;
    auto stretched = *clip;
    clip_window::stretch(stretched, timelineDurationSeconds);
    return replaceAudioClip(index, std::move(stretched));
}

bool AudioTrackController::setAudioClipStretchSettings(
    const std::size_t index, const std::uint64_t clipId,
    const double sourceTempoBpm, const StretchMode mode)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return false;
    const auto safeTempo = sourceTempoBpm > 0.0
                               ? cydaw::base::limit(30.0, 400.0, sourceTempoBpm)
                               : 0.0;
    if (std::abs(found->sourceTempoBpm - safeTempo) < 0.0000001
        && found->stretchMode == mode)
        return true;
    auto previousClips = track->audioClips;
    const auto previous = *found;
    found->sourceTempoBpm = safeTempo;
    found->stretchMode = mode;
    if (rebuildArrangementPlan(*track).failed()) {
        *found = previous;
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previousClips));
    return true;
}

bool AudioTrackController::applyAudioClipGroove(const std::size_t index, const std::uint64_t clipId,
                                               std::vector<StretchMarker> markers)
{
    auto* track = findTrack(index);
    if (!track || markers.empty())
        return false;
    const auto clip = std::ranges::find(track->audioClips, clipId, &AudioClip::id);
    if (clip == track->audioClips.end() || clip->events.size() > 1 || !clip->comp.empty())
        return false;
    auto* event = clip->events.empty() ? nullptr : &clip->events.front();
    auto& existing = event ? event->stretchMarkers : clip->stretchMarkers;
    auto& mode = event ? event->stretchMode : clip->stretchMode;
    const auto source = event ? event->sourceFile : clip->sourceFile;
    const auto offset = event ? event->sourceOffsetSeconds : clip->sourceOffsetSeconds;
    const auto sourceDuration = event ? event->sourceDurationSeconds : clip->sourceDurationSeconds;
    const auto duration = event ? event->durationSeconds : clip->durationSeconds;
    if (!existing.empty() || !source.existsAsFile())
        return false;
    auto lastSource = offset;
    auto lastTime = 0.0;
    for (auto& marker : markers) {
        if (marker.sourceSeconds <= lastSource || marker.sourceSeconds >= offset + sourceDuration
            || marker.timelineSeconds <= lastTime || marker.timelineSeconds >= duration)
            return false;
        marker.id = nextStretchMarkerId_++;
        lastSource = marker.sourceSeconds;
        lastTime = marker.timelineSeconds;
    }
    auto previous = track->audioClips;
    existing = std::move(markers);
    if (mode == StretchMode::raw || mode == StretchMode::repitch)
        mode = StretchMode::beats;
    const auto result = rebuildArrangementPlan(*track);
    if (result.failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
    } else {
        recordArrangementEdit(*track, std::move(previous));
    }
    return result.wasOk();
}

std::uint64_t AudioTrackController::addAudioClipStretchMarker(
    const std::size_t index, const std::uint64_t clipId,
    const double sourceSeconds, const double timelineSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return 0;
    const auto found = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return 0;
    const auto sourceMinimum = found->sourceOffsetSeconds + 0.001;
    const auto sourceMaximum = found->sourceOffsetSeconds
                               + found->sourceDurationSeconds - 0.001;
    if (sourceMaximum <= sourceMinimum)
        return 0;
    const auto safeSource = cydaw::base::limit(sourceMinimum, sourceMaximum,
                                         sourceSeconds);
    const auto globalRate = found->durationSeconds
                            / std::max(0.001,
                                       found->sourceDurationSeconds);
    auto safeTimeline = timelineSeconds >= 0.0
                            ? timelineSeconds
                            : (safeSource - found->sourceOffsetSeconds)
                                  * globalRate;
    safeTimeline = cydaw::base::limit(0.001,
                                found->durationSeconds - 0.001,
                                safeTimeline);

    auto previous = track->audioClips;
    const auto markerId = nextStretchMarkerId_++;
    found->stretchMarkers.push_back(
        { markerId, safeSource, safeTimeline });
    std::sort(found->stretchMarkers.begin(), found->stretchMarkers.end(),
              [](const auto& left, const auto& right) {
                  return left.sourceSeconds < right.sourceSeconds;
              });
    auto lastTimeline = 0.0;
    for (const auto& marker : found->stretchMarkers) {
        if (marker.timelineSeconds <= lastTimeline + 0.0005) {
            track->audioClips = std::move(previous);
            return 0;
        }
        lastTimeline = marker.timelineSeconds;
    }
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return 0;
    }
    recordArrangementEdit(*track, std::move(previous));
    return markerId;
}

bool AudioTrackController::updateAudioClipStretchMarker(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t markerId, const double timelineSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return false;
    const auto marker = std::find_if(
        clip->stretchMarkers.begin(), clip->stretchMarkers.end(),
        [markerId](const auto& value) { return value.id == markerId; });
    if (marker == clip->stretchMarkers.end())
        return false;
    const auto position = static_cast<std::size_t>(
        std::distance(clip->stretchMarkers.begin(), marker));
    const auto minimum = position == 0
                             ? 0.001
                             : clip->stretchMarkers[position - 1]
                                       .timelineSeconds
                                   + 0.001;
    const auto maximum = position + 1 == clip->stretchMarkers.size()
                             ? clip->durationSeconds - 0.001
                             : clip->stretchMarkers[position + 1]
                                       .timelineSeconds
                                   - 0.001;
    if (maximum <= minimum)
        return false;
    auto previous = track->audioClips;
    marker->timelineSeconds = cydaw::base::limit(minimum, maximum,
                                          timelineSeconds);
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

bool AudioTrackController::removeAudioClipStretchMarker(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t markerId)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return false;
    const auto marker = std::find_if(
        clip->stretchMarkers.begin(), clip->stretchMarkers.end(),
        [markerId](const auto& value) { return value.id == markerId; });
    if (marker == clip->stretchMarkers.end())
        return false;
    auto previous = track->audioClips;
    clip->stretchMarkers.erase(marker);
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

cydaw::base::Result AudioTrackController::addAudioClipEventFromFile(
    const std::size_t index, const std::uint64_t clipId,
    const cydaw::base::File& sourceFile, const double localStartSeconds,
    std::uint64_t* const newEventId)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.exportNoTrack"));
    auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return cydaw::base::Result::fail("Clip not found");
    auto reader = std::unique_ptr<cydaw::audio::AudioFormatReader>(
        formatManager_.createReaderFor(sourceFile));
    if (reader == nullptr || reader->sampleRate <= 0.0
        || reader->lengthInSamples <= 0)
        return cydaw::base::Result::fail(
            tr("error.openAudio", "file", sourceFile.getFileName()));
    const auto sourceLength = static_cast<double>(reader->lengthInSamples)
                              / reader->sampleRate;
    auto previous = track->audioClips;
    materialiseLegacyAudioEvent(*clip);
    const auto eventId = nextAudioEventId_++;
    const auto safeStart = std::max(0.0, localStartSeconds);
    clip->events.push_back({
        eventId, sourceFile.getFileNameWithoutExtension(), safeStart,
        0.0, sourceLength, sourceLength, 0xff53d0c2, sourceFile,
        sourceLength });
    growForSound(*clip, 0.0, safeStart + sourceLength);
    if (const auto result = rebuildArrangementPlan(*track); result.failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return result;
    }
    recordArrangementEdit(*track, std::move(previous));
    if (newEventId != nullptr)
        *newEventId = eventId;
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::replaceAudioClipEvents(
    const std::size_t index, const std::uint64_t clipId,
    std::vector<AudioEvent> events)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.exportNoTrack"));
    auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return cydaw::base::Result::fail("Invalid clip content");
    for (auto& event : events) {
        // A sound whose file is missing keeps its place and its path.
        const auto reader = openSource(event.sourceFile);
        event.sourceLengthSeconds
            = reader != nullptr ? static_cast<double>(reader->lengthInSamples) / reader->sampleRate
                                : std::max(event.sourceLengthSeconds,
                                           std::max(0.0, event.sourceOffsetSeconds) + event.sourceDurationSeconds);
        if (event.id == 0)
            event.id = nextAudioEventId_++;
        else
            nextAudioEventId_ = std::max(nextAudioEventId_, event.id + 1);
        for (auto& marker : event.stretchMarkers) {
            if (marker.id == 0)
                marker.id = nextStretchMarkerId_++;
            else
                nextStretchMarkerId_ = std::max(nextStretchMarkerId_,
                                                marker.id + 1);
        }
    }
    auto previous = track->audioClips;
    // A sound that comes or goes further makes the clip longer; not what its
    // edges hide already, nor a clip that loops.
    auto needed = clip->durationSeconds;
    if (!clip->looping)
        for (const auto& event : events) {
            const auto end = event.startSeconds + event.durationSeconds;
            const auto before = std::ranges::find(clip->events, event.id, &AudioEvent::id);
            if (before == clip->events.end() || end > before->startSeconds + before->durationSeconds + 0.000001)
                needed = std::max(needed, end);
        }
    if (!clip->looping && std::abs(clip->loopEndSeconds - clip->durationSeconds) < 0.000001)
        clip->loopEndSeconds = needed;
    clip->durationSeconds = needed;
    // The clip's own fades go with the sound it was, if it is still there.
    if (!clip->usesEventTimeline) {
        clip->fadeInSeconds = 0.0;
        clip->fadeOutSeconds = 0.0;
    }
    clip->events = std::move(events);
    clip->usesEventTimeline = true;
    if (const auto result = rebuildArrangementPlan(*track); result.failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return result;
    }
    recordArrangementEdit(*track, std::move(previous));
    return cydaw::base::Result::ok();
}

bool AudioTrackController::updateAudioClipEvent(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t eventId, const double localStartSeconds,
    const double sourceOffsetSeconds, const double durationSeconds,
    const double sourceDurationSeconds, const double fadeInSeconds,
    const double fadeOutSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return false;
    auto previous = track->audioClips;
    materialiseLegacyAudioEvent(*clip);
    auto event = std::find_if(
        clip->events.begin(), clip->events.end(),
        [eventId](const auto& value) { return value.id == eventId; });
    if (event == clip->events.end())
        return false;
    const auto endBefore = event->startSeconds + event->durationSeconds;
    const auto before = *event;
    // (Before the clip's left edge: partly hidden behind it.)
    event->startSeconds = cydaw::base::limit(-86'400.0, 86'400.0, localStartSeconds);
    event->sourceOffsetSeconds = std::max(0.0, sourceOffsetSeconds);
    event->durationSeconds = cydaw::base::limit(0.001, 86'400.0,
                                         durationSeconds);
    event->sourceDurationSeconds = cydaw::base::limit(
        0.001, 86'400.0, sourceDurationSeconds);
    clip_window::keepUnderEdges(*event, before);
    if (fadeInSeconds >= 0.0)
        event->fadeInSeconds = cydaw::base::limit(
            0.0, event->durationSeconds, fadeInSeconds);
    if (fadeOutSeconds >= 0.0)
        event->fadeOutSeconds = cydaw::base::limit(
            0.0, event->durationSeconds, fadeOutSeconds);
    std::erase_if(event->stretchMarkers, [event](const auto& marker) {
        return marker.sourceSeconds <= event->sourceOffsetSeconds + 0.0005
               || marker.sourceSeconds
                      >= event->sourceOffsetSeconds
                             + event->sourceDurationSeconds - 0.0005
               || marker.timelineSeconds <= 0.0005
               || marker.timelineSeconds
                      >= event->durationSeconds - 0.0005;
    });
    growForSound(*clip, endBefore, event->startSeconds + event->durationSeconds);
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

bool AudioTrackController::setAudioClipEventProperties(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t eventId, const float gainDb,
    const double sourceTempoBpm, const StretchMode mode)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(track->audioClips.begin(), track->audioClips.end(),
                             [clipId](const auto& value) {
                                 return value.id == clipId;
                             });
    if (clip == track->audioClips.end())
        return false;
    auto previous = track->audioClips;
    materialiseLegacyAudioEvent(*clip);
    auto event = std::find_if(clip->events.begin(), clip->events.end(),
                              [eventId](const auto& value) {
                                  return value.id == eventId;
                              });
    if (event == clip->events.end() && clip->events.size() == 1
        && clip->events.front().id == 0) {
        clip->events.front().id = eventId;
        event = clip->events.begin();
    }
    if (event == clip->events.end())
        return false;
    event->gainDb = cydaw::base::limit(-60.0f, 24.0f, gainDb);
    event->sourceTempoBpm = cydaw::base::limit(0.0, 400.0, sourceTempoBpm);
    event->stretchMode = mode;
    if (mode == StretchMode::raw) {
        // Never stretched: as long as its part of the file, no stretch
        // point left.
        event->durationSeconds = std::max(0.001, event->sourceDurationSeconds);
        event->stretchMarkers.clear();
        event->fadeInSeconds = std::min(event->fadeInSeconds, event->durationSeconds * 0.5);
        event->fadeOutSeconds = std::min(event->fadeOutSeconds, event->durationSeconds * 0.5);
    }
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

std::uint64_t AudioTrackController::addAudioClipAutomationPoint(
    const std::size_t index, const std::uint64_t clipId,
    const double timeSeconds, const float valueDb)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return 0;
    const auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return 0;
    const auto previous = track->audioClips;
    const auto id = nextClipAutomationPointId_++;
    clip->automation.push_back(
        { id, cydaw::base::limit(-86'400.0, 86'400.0, timeSeconds),
          cydaw::base::limit(-60.0f, 12.0f, valueDb) });
    std::sort(clip->automation.begin(), clip->automation.end(),
              [](const auto& left, const auto& right) {
                  return left.timeSeconds < right.timeSeconds;
              });
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = previous;
        (void) rebuildArrangementPlan(*track);
        return 0;
    }
    recordArrangementEdit(*track, previous);
    return id;
}

bool AudioTrackController::updateAudioClipAutomationPoint(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t id, const double timeSeconds, const float valueDb)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return false;
    const auto point = std::find_if(
        clip->automation.begin(), clip->automation.end(),
        [id](const auto& value) { return value.id == id; });
    if (point == clip->automation.end())
        return false;
    const auto previous = track->audioClips;
    point->timeSeconds = cydaw::base::limit(-86'400.0, 86'400.0, timeSeconds);
    point->valueDb = cydaw::base::limit(-60.0f, 12.0f, valueDb);
    std::sort(clip->automation.begin(), clip->automation.end(),
              [](const auto& left, const auto& right) {
                  return left.timeSeconds < right.timeSeconds;
              });
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = previous;
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, previous);
    return true;
}

bool AudioTrackController::setAudioClipAutomationPointCurve(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t id, const AutomationCurve curve,
    const float curveAmount)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return false;
    const auto point = std::find_if(
        clip->automation.begin(), clip->automation.end(),
        [id](const auto& value) { return value.id == id; });
    if (point == clip->automation.end())
        return false;
    const auto previous = track->audioClips;
    point->curve = curve;
    point->curveAmount = cydaw::base::limit(-1.0f, 1.0f, curveAmount);
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = previous;
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, previous);
    return true;
}

bool AudioTrackController::removeAudioClipAutomationPoint(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t id)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return false;
    const auto previous = track->audioClips;
    const auto oldSize = clip->automation.size();
    std::erase_if(clip->automation, [id](const auto& point) {
        return point.id == id;
    });
    if (clip->automation.size() == oldSize)
        return false;
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = previous;
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, previous);
    return true;
}

std::vector<AudioTrackController::AutomationPoint>
AudioTrackController::audioClipAutomationPoints(
    const std::size_t index, const std::uint64_t clipId) const
{
    const auto clip = audioClip(index, clipId);
    return clip.has_value() ? clip->automation
                            : std::vector<AutomationPoint> {};
}

bool AudioTrackController::setAudioClipLanes(
    const std::size_t index, const std::uint64_t clipId,
    std::map<cydaw::base::Text, std::vector<AutomationPoint>> lanes)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return false;
    auto previous = track->audioClips;
    for (auto& [name, points] : lanes)
        std::sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.timeSeconds < b.timeSeconds; });
    std::erase_if(lanes, [](const auto& lane) { return lane.second.empty(); });
    clip->lanes = std::move(lanes);
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

namespace {

// A pan lane as the fader plays it.
std::shared_ptr<std::vector<GainAutomationPoint>> panPoints(std::vector<AudioTrackController::AutomationPoint> pan)
{
    std::sort(pan.begin(), pan.end(), [](const auto& a, const auto& b) { return a.timeSeconds < b.timeSeconds; });
    auto lane = std::make_shared<std::vector<GainAutomationPoint>>();
    for (const auto& point : pan)
        lane->push_back({ point.timeSeconds, cydaw::base::limit(-1.0f, 1.0f, point.valueDb), static_cast<int>(point.curve), point.curveAmount,
                          point.handles });
    return lane;
}

// A lane's points: numbered in their lane, as its editor does.
void numberLanes(std::map<cydaw::base::Text, std::vector<AudioTrackController::AutomationPoint>>& lanes)
{
    for (auto& [name, points] : lanes) {
        std::uint64_t next = 1;
        for (const auto& point : points)
            next = std::max(next, point.id + 1);
        for (auto& point : points)
            if (point.id == 0)
                point.id = next++;
    }
}

} // namespace

void AudioTrackController::setTrackClipAutomation(
    const std::size_t index,
    std::optional<std::vector<AutomationPoint>> volume,
    std::vector<AutomationPoint> pan)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return;
    track->clipVolume = std::move(volume);
    publishTrackAutomation(*track);
    track->gainPanSource.setPanAutomation(panPoints(std::move(pan)));
}

bool AudioTrackController::setAudioClipTimelineBounds(
    const std::size_t index, const std::uint64_t clipId,
    const double durationSeconds, const double playStartSeconds,
    const double playEndSeconds, const double loopStartSeconds,
    const double loopEndSeconds, const bool looping)
{
    auto clip = audioClip(index, clipId);
    if (!clip || !clip_window::setLoop(*clip, looping, loopStartSeconds, loopEndSeconds))
        return false;
    (void) clip_window::moveRightEdge(*clip, playEndSeconds > playStartSeconds + 0.001 ? playEndSeconds : durationSeconds);
    (void) clip_window::moveLeftEdge(*clip, playStartSeconds);
    return replaceAudioClip(index, std::move(*clip));
}

bool AudioTrackController::replaceAudioClip(const std::size_t index, AudioClip clip)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto found = std::ranges::find(track->audioClips, clip.id, &AudioClip::id);
    if (found == track->audioClips.end())
        return false;
    normaliseAudioClipTimeline(clip);
    if (clip_window::loopOf(clip).turn > 0.0 && !clip_window::holdSounds(clip))
        return false;
    giveNumbers(clip);
    for (auto& event : clip.events)
        if (event.sourceLengthSeconds <= 0.0) {
            const auto facts = sourceFacts(event.sourceFile, ++sourcePass_);
            event.sourceLengthSeconds = facts ? facts->seconds() : std::max(0.0, event.sourceOffsetSeconds) + event.sourceDurationSeconds;
        }
    auto previous = track->audioClips;
    *found = std::move(clip);
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

void AudioTrackController::giveNumbers(AudioClip& clip)
{
    std::unordered_set<std::uint64_t> used;
    for (auto& event : clip.events)
        nextAudioEventId_ = std::max(nextAudioEventId_, event.id + 1);
    for (auto& event : clip.events) {
        if (event.id == 0 || !used.insert(event.id).second) {
            event.id = nextAudioEventId_++;
            used.insert(event.id);
        }
        for (auto& marker : event.stretchMarkers)
            if (marker.id == 0)
                marker.id = nextStretchMarkerId_++;
    }
    for (auto& point : clip.automation)
        if (point.id == 0)
            point.id = nextClipAutomationPointId_++;
    numberLanes(clip.lanes);
}

std::uint64_t AudioTrackController::splitAudioClipEvent(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t eventId, const double localTimelineSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return 0;
    auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return 0;
    auto previous = track->audioClips;
    materialiseLegacyAudioEvent(*clip);
    auto event = std::find_if(
        clip->events.begin(), clip->events.end(),
        [eventId](const auto& value) { return value.id == eventId; });
    if (event == clip->events.end())
        return 0;
    const auto splitLocal = localTimelineSeconds - event->startSeconds;
    if (splitLocal <= 0.001
        || splitLocal >= event->durationSeconds - 0.001)
        return 0;
    AudioClip mapping;
    mapping.durationSeconds = event->durationSeconds;
    mapping.sourceOffsetSeconds = event->sourceOffsetSeconds;
    mapping.sourceDurationSeconds = event->sourceDurationSeconds;
    mapping.stretchMarkers = event->stretchMarkers;
    const auto splitSource = sourceTimeForClipTimeline(mapping, splitLocal);
    auto right = *event;
    right.id = nextAudioEventId_++;
    right.startSeconds = event->startSeconds + splitLocal;
    right.sourceOffsetSeconds = splitSource;
    right.durationSeconds = event->durationSeconds - splitLocal;
    right.sourceDurationSeconds = event->sourceOffsetSeconds
                                  + event->sourceDurationSeconds
                                  - splitSource;
    right.fadeInSeconds = 0.0;
    right.stretchMarkers = stretchMarkersForSlice(
        mapping, splitLocal, right.durationSeconds);
    for (auto& [name, points] : right.lanes)
        points = clip_window::pointsBetween(std::move(points), splitLocal, event->durationSeconds);
    for (auto& [name, points] : event->lanes)
        points = clip_window::pointsBetween(std::move(points), 0.0, splitLocal);
    event->durationSeconds = splitLocal;
    event->sourceDurationSeconds = splitSource
                                   - event->sourceOffsetSeconds;
    event->fadeOutSeconds = 0.0;
    event->stretchMarkers = stretchMarkersForSlice(
        mapping, 0.0, splitLocal);
    clip->events.push_back(std::move(right));
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return 0;
    }
    recordArrangementEdit(*track, std::move(previous));
    return clip->events.back().id;
}

bool AudioTrackController::removeAudioClipEvent(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t eventId)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return false;
    auto previous = track->audioClips;
    materialiseLegacyAudioEvent(*clip);
    const auto event = std::find_if(
        clip->events.begin(), clip->events.end(),
        [eventId](const auto& value) { return value.id == eventId; });
    if (event == clip->events.end())
        return false;
    clip->events.erase(event);
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

std::uint64_t AudioTrackController::addAudioClipEventStretchMarker(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t eventId, const double sourceSeconds,
    const double localTimelineSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return 0;
    auto clip = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return 0;
    auto previous = track->audioClips;
    materialiseLegacyAudioEvent(*clip);
    auto event = std::find_if(
        clip->events.begin(), clip->events.end(),
        [eventId](const auto& value) { return value.id == eventId; });
    if (event == clip->events.end())
        return 0;
    const auto markerId = nextStretchMarkerId_++;
    event->stretchMarkers.push_back({
        markerId,
        cydaw::base::limit(event->sourceOffsetSeconds + 0.001,
                     event->sourceOffsetSeconds
                         + event->sourceDurationSeconds - 0.001,
                     sourceSeconds),
        cydaw::base::limit(0.001, event->durationSeconds - 0.001,
                     localTimelineSeconds) });
    std::sort(event->stretchMarkers.begin(), event->stretchMarkers.end(),
              [](const auto& left, const auto& right) {
                  return left.sourceSeconds < right.sourceSeconds;
              });
    auto previousTimeline = 0.0;
    for (const auto& marker : event->stretchMarkers) {
        if (marker.timelineSeconds <= previousTimeline + 0.0005) {
            track->audioClips = std::move(previous);
            return 0;
        }
        previousTimeline = marker.timelineSeconds;
    }
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return 0;
    }
    recordArrangementEdit(*track, std::move(previous));
    return markerId;
}

bool AudioTrackController::updateAudioClipEventStretchMarker(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t eventId, const std::uint64_t markerId,
    const double localTimelineSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(track->audioClips.begin(),
                             track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return false;
    auto previous = track->audioClips;
    materialiseLegacyAudioEvent(*clip);
    auto event = std::find_if(clip->events.begin(), clip->events.end(),
        [eventId](const auto& value) { return value.id == eventId; });
    if (event == clip->events.end())
        return false;
    auto marker = std::find_if(event->stretchMarkers.begin(),
                               event->stretchMarkers.end(),
        [markerId](const auto& value) { return value.id == markerId; });
    if (marker == event->stretchMarkers.end())
        return false;
    const auto position = static_cast<std::size_t>(
        std::distance(event->stretchMarkers.begin(), marker));
    const auto minimum = position == 0 ? 0.001
        : event->stretchMarkers[position - 1].timelineSeconds + 0.001;
    const auto maximum = position + 1 == event->stretchMarkers.size()
        ? event->durationSeconds - 0.001
        : event->stretchMarkers[position + 1].timelineSeconds - 0.001;
    if (maximum <= minimum)
        return false;
    marker->timelineSeconds = cydaw::base::limit(minimum, maximum,
                                          localTimelineSeconds);
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

bool AudioTrackController::removeAudioClipEventStretchMarker(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t eventId, const std::uint64_t markerId)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(track->audioClips.begin(),
                             track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return false;
    auto previous = track->audioClips;
    materialiseLegacyAudioEvent(*clip);
    auto event = std::find_if(clip->events.begin(), clip->events.end(),
        [eventId](const auto& value) { return value.id == eventId; });
    if (event == clip->events.end())
        return false;
    const auto marker = std::find_if(event->stretchMarkers.begin(),
                                     event->stretchMarkers.end(),
        [markerId](const auto& value) { return value.id == markerId; });
    if (marker == event->stretchMarkers.end())
        return false;
    event->stretchMarkers.erase(marker);
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

cydaw::base::Result AudioTrackController::commitAudioClipEventEdit(
    const std::size_t index, const std::uint64_t clipId,
    const std::uint64_t eventId, const cydaw::base::File& renderedFile)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.exportNoTrack"));
    auto clip = std::find_if(track->audioClips.begin(),
                             track->audioClips.end(),
        [clipId](const auto& value) { return value.id == clipId; });
    if (clip == track->audioClips.end())
        return cydaw::base::Result::fail("Clip not found");
    auto reader = std::unique_ptr<cydaw::audio::AudioFormatReader>(
        formatManager_.createReaderFor(renderedFile));
    if (reader == nullptr || reader->sampleRate <= 0.0
        || reader->lengthInSamples <= 0)
        return cydaw::base::Result::fail(
            tr("error.openAudio", "file", renderedFile.getFileName()));
    auto previous = track->audioClips;
    materialiseLegacyAudioEvent(*clip);
    auto event = std::find_if(clip->events.begin(), clip->events.end(),
        [eventId](const auto& value) { return value.id == eventId; });
    if (event == clip->events.end())
        return cydaw::base::Result::fail("Audio event not found");
    event->sourceFile = renderedFile;
    event->sourceLengthSeconds
        = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    if (const auto result = rebuildArrangementPlan(*track); result.failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return result;
    }
    recordArrangementEdit(*track, std::move(previous));
    return cydaw::base::Result::ok();
}

bool AudioTrackController::moveAudioClip(const std::size_t index,
                                         const std::uint64_t clipId,
                                         const double startSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return false;
    const auto safeStart = std::max(0.0, startSeconds);
    if (std::abs(found->startSeconds - safeStart) < 0.0000001)
        return true;
    auto previous = track->audioClips;
    const auto previousStart = found->startSeconds;
    found->startSeconds = safeStart;
    if (rebuildArrangementPlan(*track).failed()) {
        found->startSeconds = previousStart;
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    refreshTransportRanges();
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

bool AudioTrackController::moveAudioClips(
    const std::size_t index,
    const std::vector<std::uint64_t>& clipIds,
    const double deltaSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr || clipIds.empty())
        return false;
    std::vector<std::uint64_t> uniqueIds;
    uniqueIds.reserve(clipIds.size());
    for (const auto id : clipIds)
        if (id != 0
            && std::find(uniqueIds.begin(), uniqueIds.end(), id)
                   == uniqueIds.end())
            uniqueIds.push_back(id);
    if (uniqueIds.empty())
        return false;

    auto minimumStart = std::numeric_limits<double>::max();
    std::vector<AudioClip*> targets;
    targets.reserve(uniqueIds.size());
    for (const auto id : uniqueIds) {
        const auto found = std::find_if(
            track->audioClips.begin(), track->audioClips.end(),
            [id](const auto& clip) { return clip.id == id; });
        if (found == track->audioClips.end())
            return false;
        targets.push_back(&*found);
        minimumStart = std::min(minimumStart, found->startSeconds);
    }
    const auto safeDelta = std::max(deltaSeconds, -minimumStart);
    if (std::abs(safeDelta) < 0.0000001)
        return true;

    auto previous = track->audioClips;
    for (auto* clip : targets)
        clip->startSeconds += safeDelta;
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

AudioTrackController::ArrangementSessionMoveResult
AudioTrackController::moveAudioClipsAcrossTracks(
    const std::vector<std::vector<std::uint64_t>>& clipIdsByTrack,
    const int trackDelta,
    const double deltaSeconds)
{
    ArrangementSessionMoveResult result;
    if (tracks_.empty() || clipIdsByTrack.empty())
        return result;

    struct MoveGroup {
        std::size_t sourceTrack {};
        std::size_t destinationTrack {};
        std::vector<std::uint64_t> ids;
        std::vector<AudioClip> clips;
    };
    std::vector<MoveGroup> groups;
    auto minimumStart = std::numeric_limits<double>::max();
    for (std::size_t sourceTrack = 0;
         sourceTrack < clipIdsByTrack.size(); ++sourceTrack) {
        if (clipIdsByTrack[sourceTrack].empty())
            continue;
        if (sourceTrack >= tracks_.size())
            return result;
        const auto destination = static_cast<long long>(sourceTrack)
                                 + static_cast<long long>(trackDelta);
        if (destination < 0
            || destination >= static_cast<long long>(tracks_.size()))
            return result;

        MoveGroup group;
        group.sourceTrack = sourceTrack;
        group.destinationTrack = static_cast<std::size_t>(destination);
        group.ids.reserve(clipIdsByTrack[sourceTrack].size());
        group.clips.reserve(clipIdsByTrack[sourceTrack].size());
        for (const auto id : clipIdsByTrack[sourceTrack]) {
            if (id == 0
                || std::find(group.ids.begin(), group.ids.end(), id)
                       != group.ids.end())
                continue;
            const auto found = std::find_if(
                tracks_[sourceTrack]->audioClips.begin(),
                tracks_[sourceTrack]->audioClips.end(),
                [id](const auto& clip) { return clip.id == id; });
            if (found == tracks_[sourceTrack]->audioClips.end())
                return result;
            group.ids.push_back(id);
            group.clips.push_back(*found);
            minimumStart = std::min(minimumStart, found->startSeconds);
        }
        if (!group.ids.empty())
            groups.push_back(std::move(group));
    }
    if (groups.empty()
        || minimumStart == std::numeric_limits<double>::max())
        return result;

    const auto safeDelta = std::max(deltaSeconds, -minimumStart);
    result.clipIdsByTrack.resize(tracks_.size());
    if (trackDelta == 0 && std::abs(safeDelta) < 0.0000001) {
        for (const auto& group : groups)
            result.clipIdsByTrack[group.sourceTrack] = group.ids;
        result.succeeded = true;
        return result;
    }

    std::vector<std::vector<AudioClip>> previousStates;
    previousStates.reserve(tracks_.size());
    for (const auto& track : tracks_)
        previousStates.push_back(track->audioClips);
    auto nextStates = previousStates;
    auto candidateNextClipId = nextAudioClipId_;

    if (trackDelta == 0) {
        for (const auto& group : groups) {
            for (const auto id : group.ids) {
                const auto found = std::find_if(
                    nextStates[group.sourceTrack].begin(),
                    nextStates[group.sourceTrack].end(),
                    [id](const auto& clip) { return clip.id == id; });
                if (found == nextStates[group.sourceTrack].end())
                    return {};
                found->startSeconds += safeDelta;
            }
            result.clipIdsByTrack[group.sourceTrack] = group.ids;
        }
    } else {
        for (const auto& group : groups)
            std::erase_if(nextStates[group.sourceTrack], [&group](const auto& clip) {
                return std::find(group.ids.begin(), group.ids.end(), clip.id)
                       != group.ids.end();
            });
        for (const auto& group : groups) {
            auto& destination = nextStates[group.destinationTrack];
            auto& movedIds = result.clipIdsByTrack[group.destinationTrack];
            movedIds.reserve(movedIds.size() + group.clips.size());
            for (const auto& source : group.clips) {
                auto moved = source;
                moved.id = candidateNextClipId++;
                moved.startSeconds += safeDelta;
                movedIds.push_back(moved.id);
                destination.push_back(std::move(moved));
            }
        }
    }

    if (std::any_of(nextStates.begin(), nextStates.end(), [](const auto& clips) {
            return clips.size() > maximumAudioClipsPerTrack;
        }))
        return {};

    std::vector<std::size_t> impactedTracks;
    for (std::size_t index = 0; index < tracks_.size(); ++index)
        if (!sameArrangement(previousStates[index], nextStates[index]))
            impactedTracks.push_back(index);
    if (impactedTracks.empty()) {
        result.succeeded = true;
        return result;
    }

    for (const auto index : impactedTracks)
        tracks_[index]->audioClips = nextStates[index];

    auto rebuiltCount = std::size_t {};
    for (const auto index : impactedTracks) {
        if (rebuildArrangementPlan(*tracks_[index]).failed())
            break;
        ++rebuiltCount;
    }
    if (rebuiltCount != impactedTracks.size()) {
        for (const auto index : impactedTracks) {
            tracks_[index]->audioClips = previousStates[index];
            (void) rebuildArrangementPlan(*tracks_[index]);
        }
        return {};
    }

    nextAudioClipId_ = candidateNextClipId;
    const auto ownsBatch = !arrangementEditBatch_.has_value();
    if (ownsBatch)
        beginArrangementEditBatch();
    for (const auto index : impactedTracks)
        recordArrangementEdit(*tracks_[index], previousStates[index]);
    if (ownsBatch && !endArrangementEditBatch())
        return {};

    result.succeeded = true;
    result.changed = true;
    return result;
}

std::uint64_t AudioTrackController::duplicateAudioClip(
    const std::size_t index,
    const std::uint64_t clipId,
    const double startSeconds)
{
    const auto clip = audioClip(index, clipId);
    if (!clip.has_value())
        return 0;
    const auto destination = startSeconds >= 0.0
                                 ? startSeconds
                                 : clip->startSeconds + clip->durationSeconds;
    auto copy = *clip;
    copy.name += " Copy";
    const auto inserted = insertAudioClips(index, { std::move(copy) }, destination);
    return inserted.empty() ? 0 : inserted.front();
}

std::vector<std::uint64_t> AudioTrackController::duplicateAudioClips(
    const std::size_t index,
    const std::vector<std::uint64_t>& clipIds)
{
    auto* track = findTrack(index);
    if (track == nullptr || clipIds.empty())
        return {};
    std::vector<AudioClip> sources;
    sources.reserve(clipIds.size());
    for (const auto id : clipIds) {
        if (id == 0
            || std::any_of(sources.begin(), sources.end(), [id](const auto& clip) {
                   return clip.id == id;
               }))
            continue;
        const auto found = std::find_if(
            track->audioClips.begin(), track->audioClips.end(),
            [id](const auto& clip) { return clip.id == id; });
        if (found == track->audioClips.end())
            return {};
        sources.push_back(*found);
    }
    if (sources.empty()
        || track->audioClips.size() + sources.size()
               > maximumAudioClipsPerTrack)
        return {};

    auto firstStart = std::numeric_limits<double>::max();
    auto lastEnd = 0.0;
    for (const auto& clip : sources) {
        firstStart = std::min(firstStart, clip.startSeconds);
        lastEnd = std::max(lastEnd,
                           clip.startSeconds + clip.durationSeconds);
    }
    const auto offset = std::max(0.001, lastEnd - firstStart);
    auto previous = track->audioClips;
    std::vector<std::uint64_t> duplicates;
    duplicates.reserve(sources.size());
    for (const auto& source : sources) {
        const auto id = nextAudioClipId_++;
        duplicates.push_back(id);
        auto copy = source;
        copy.id = id;
        for (auto& event : copy.events)
            event.id = nextAudioEventId_++;
        copy.name += " Copy";
        copy.startSeconds += offset;
        track->audioClips.push_back(std::move(copy));
    }
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return {};
    }
    recordArrangementEdit(*track, std::move(previous));
    return duplicates;
}

std::vector<std::uint64_t> AudioTrackController::insertAudioClips(
    const std::size_t index,
    const std::vector<AudioClip>& clips,
    const double destinationStartSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr || clips.empty()
        || track->audioClips.size() + clips.size()
               > maximumAudioClipsPerTrack)
        return {};

    auto firstStart = std::numeric_limits<double>::max();
    for (const auto& clip : clips) {
        // One that holds its sounds as events needs no file of its own.
        if (clip.durationSeconds <= 0.0
            || (clip.sourceFile == cydaw::base::File {}
                && track->file == cydaw::base::File {} && !clip.usesEventTimeline))
            return {};
        firstStart = std::min(firstStart, clip.startSeconds);
    }

    auto previous = track->audioClips;
    std::vector<std::uint64_t> inserted;
    inserted.reserve(clips.size());
    const auto destination = std::max(0.0, destinationStartSeconds);
    for (const auto& source : clips) {
        auto copy = source;
        copy.id = nextAudioClipId_++;
        for (auto& event : copy.events)
            event.id = nextAudioEventId_++;
        copy.startSeconds = destination
                            + std::max(0.0, source.startSeconds - firstStart);
        copy.sourceLengthSeconds = 0.0;
        if (copy.sourceFile == cydaw::base::File {} && !copy.usesEventTimeline)
            copy.sourceFile = track->file;
        inserted.push_back(copy.id);
        track->audioClips.push_back(std::move(copy));
    }
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return {};
    }
    recordArrangementEdit(*track, std::move(previous));
    return inserted;
}

std::uint64_t AudioTrackController::splitAudioClip(
    const std::size_t index,
    const std::uint64_t clipId,
    const double timelineSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr
        || track->audioClips.size() >= maximumAudioClipsPerTrack)
        return 0;
    const auto found = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return 0;
    const auto clip = *found;
    const auto leftDuration = timelineSeconds - clip.startSeconds;
    if (leftDuration < clip_window::shortestAudio || clip.durationSeconds - leftDuration < clip_window::shortestAudio)
        return 0;
    // Each half keeps all the content, hidden behind its new edge.
    auto previous = track->audioClips;
    auto right = clip_window::part(clip, leftDuration, clip.durationSeconds);
    right.id = nextAudioClipId_++;
    right.name = clip.name + " B";
    right.startSeconds = timelineSeconds;
    for (auto& event : right.events)
        event.id = nextAudioEventId_++;
    const auto rightId = right.id;
    *found = clip_window::part(clip, 0.0, leftDuration);
    track->audioClips.push_back(std::move(right));
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return 0;
    }
    recordArrangementEdit(*track, std::move(previous));
    return rightId;
}

AudioTrackController::ArrangementRangeEditResult
AudioTrackController::editAudioClipRange(
    const std::size_t index,
    const std::vector<std::uint64_t>& clipIds,
    const double rangeStartSeconds,
    const double rangeEndSeconds,
    const ArrangementRangeOperation operation)
{
    ArrangementRangeEditResult result;
    auto* track = findTrack(index);
    if (track == nullptr || clipIds.empty())
        return result;

    constexpr auto minimumDuration = clip_window::shortestAudio;
    constexpr double comparisonTolerance = 0.0000001;
    const auto rangeStart = std::max(
        0.0, std::min(rangeStartSeconds, rangeEndSeconds));
    const auto rangeEnd = std::max(
        rangeStart, std::max(rangeStartSeconds, rangeEndSeconds));
    if (rangeEnd - rangeStart < minimumDuration)
        return result;

    std::vector<std::uint64_t> uniqueIds;
    uniqueIds.reserve(clipIds.size());
    for (const auto id : clipIds)
        if (id != 0
            && std::find(uniqueIds.begin(), uniqueIds.end(), id)
                   == uniqueIds.end())
            uniqueIds.push_back(id);
    if (uniqueIds.empty()
        || std::any_of(uniqueIds.begin(), uniqueIds.end(), [track](const auto id) {
               return std::none_of(
                   track->audioClips.begin(), track->audioClips.end(),
                   [id](const auto& clip) { return clip.id == id; });
           }))
        return result;

    const auto previous = track->audioClips;
    std::vector<AudioClip> edited;
    edited.reserve(previous.size() + uniqueIds.size() * 2);
    auto candidateNextClipId = nextAudioClipId_;
    auto changed = false;

    const auto renumber = [this](AudioClip& clip) {
        for (auto& event : clip.events)
            event.id = nextAudioEventId_++;
    };
    const auto isTarget = [&uniqueIds](const auto id) {
        return std::find(uniqueIds.begin(), uniqueIds.end(), id)
               != uniqueIds.end();
    };
    const auto overlapsRange = [rangeStart, rangeEnd](
                                   const double start,
                                   const double end) {
        return std::min(end, rangeEnd) - std::max(start, rangeStart)
               > comparisonTolerance;
    };

    for (const auto& clip : previous) {
        const auto clipStart = clip.startSeconds;
        const auto clipEnd = clip.startSeconds + clip.durationSeconds;
        const auto overlapStart = std::max(clipStart, rangeStart);
        const auto overlapEnd = std::min(clipEnd, rangeEnd);
        const auto overlapDuration = overlapEnd - overlapStart;
        if (!isTarget(clip.id) || overlapDuration < minimumDuration) {
            edited.push_back(clip);
            continue;
        }

        if (operation == ArrangementRangeOperation::splitAtBoundaries) {
            std::vector<double> boundaries { clipStart };
            for (const auto boundary : { rangeStart, rangeEnd }) {
                if (boundary - boundaries.back() >= minimumDuration
                    && clipEnd - boundary >= minimumDuration)
                    boundaries.push_back(boundary);
            }
            boundaries.push_back(clipEnd);
            changed = boundaries.size() > 2 || changed;
            for (std::size_t segmentIndex = 0;
                 segmentIndex + 1 < boundaries.size(); ++segmentIndex) {
                const auto segmentStart = boundaries[segmentIndex];
                const auto segmentEnd = boundaries[segmentIndex + 1];
                auto segment = clip_window::part(clip, segmentStart - clipStart, segmentEnd - clipStart);
                if (segmentIndex != 0)
                    renumber(segment);
                segment.id = segmentIndex == 0
                                 ? clip.id
                                 : candidateNextClipId++;
                if (segmentIndex != 0)
                    segment.name = clip.name + " "
                                   + cydaw::base::Text(
                                       static_cast<int>(segmentIndex + 1));
                segment.startSeconds = segmentStart;
                if (overlapsRange(segmentStart, segmentEnd))
                    result.affectedClipIds.push_back(segment.id);
                edited.push_back(std::move(segment));
            }
            continue;
        }

        if (operation == ArrangementRangeOperation::cropToRange) {
            auto cropped = clip_window::part(clip, overlapStart - clipStart, overlapEnd - clipStart);
            cropped.startSeconds = overlapStart;
            changed = changed
                      || std::abs(cropped.startSeconds - clip.startSeconds)
                             > comparisonTolerance
                      || std::abs(cropped.sourceOffsetSeconds
                                  - clip.sourceOffsetSeconds)
                             > comparisonTolerance
                      || std::abs(cropped.durationSeconds
                                  - clip.durationSeconds)
                             > comparisonTolerance;
            result.affectedClipIds.push_back(cropped.id);
            edited.push_back(std::move(cropped));
            continue;
        }

        const auto leftDuration = rangeStart - clipStart;
        const auto rightDuration = clipEnd - rangeEnd;
        const auto keepLeft = leftDuration >= minimumDuration;
        const auto keepRight = rightDuration >= minimumDuration;
        if (keepLeft) {
            auto left = clip_window::part(clip, 0.0, leftDuration);
            edited.push_back(std::move(left));
        }
        if (keepRight) {
            auto right = clip_window::part(clip, rangeEnd - clipStart, clip.durationSeconds);
            right.id = keepLeft ? candidateNextClipId++ : clip.id;
            if (keepLeft) {
                right.name = clip.name + " 2";
                renumber(right);
            }
            right.startSeconds = rangeEnd;
            edited.push_back(std::move(right));
        }
        changed = true;
    }

    result.succeeded = true;
    result.changed = changed;
    if (!changed)
        return result;
    if (edited.size() > maximumAudioClipsPerTrack) {
        result = {};
        return result;
    }

    track->audioClips = std::move(edited);
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = previous;
        (void) rebuildArrangementPlan(*track);
        result = {};
        return result;
    }
    nextAudioClipId_ = candidateNextClipId;

    recordArrangementEdit(*track, previous);
    return result;
}

bool AudioTrackController::autoCrossfadeAudioClip(
    const std::size_t index,
    const std::uint64_t clipId)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto selected = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& clip) { return clip.id == clipId; });
    if (selected == track->audioClips.end())
        return false;
    auto previous = track->audioClips;

    auto neighbour = track->audioClips.end();
    auto largestOverlap = 0.0;
    const auto selectedEnd = selected->startSeconds + selected->durationSeconds;
    for (auto candidate = track->audioClips.begin();
         candidate != track->audioClips.end(); ++candidate) {
        if (candidate == selected)
            continue;
        const auto overlap = std::min(
                                 selectedEnd,
                                 candidate->startSeconds
                                     + candidate->durationSeconds)
                             - std::max(selected->startSeconds,
                                        candidate->startSeconds);
        if (overlap > largestOverlap) {
            largestOverlap = overlap;
            neighbour = candidate;
        }
    }
    if (neighbour == track->audioClips.end() || largestOverlap < 0.001)
        return false;

    auto* outgoing = &*selected;
    auto* incoming = &*neighbour;
    if (incoming->startSeconds < outgoing->startSeconds)
        std::swap(outgoing, incoming);
    outgoing->fadeOutSeconds = std::min(largestOverlap,
                                        outgoing->durationSeconds);
    incoming->fadeInSeconds = std::min(largestOverlap,
                                       incoming->durationSeconds);

    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

bool AudioTrackController::removeAudioClip(const std::size_t index,
                                           const std::uint64_t clipId)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(
        track->audioClips.begin(), track->audioClips.end(),
        [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return false;
    auto previous = track->audioClips;
    track->audioClips.erase(found);
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

bool AudioTrackController::removeAudioClips(
    const std::size_t index,
    const std::vector<std::uint64_t>& clipIds)
{
    auto* track = findTrack(index);
    if (track == nullptr || clipIds.empty())
        return false;
    std::vector<std::uint64_t> uniqueIds;
    uniqueIds.reserve(clipIds.size());
    for (const auto id : clipIds)
        if (id != 0
            && std::find(uniqueIds.begin(), uniqueIds.end(), id)
                   == uniqueIds.end())
            uniqueIds.push_back(id);
    if (uniqueIds.empty()
        || std::any_of(uniqueIds.begin(), uniqueIds.end(), [track](const auto id) {
               return std::none_of(
                   track->audioClips.begin(), track->audioClips.end(),
                   [id](const auto& clip) { return clip.id == id; });
           }))
        return false;

    auto previous = track->audioClips;
    std::erase_if(track->audioClips, [&uniqueIds](const auto& clip) {
        return std::find(uniqueIds.begin(), uniqueIds.end(), clip.id)
               != uniqueIds.end();
    });
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = std::move(previous);
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

bool AudioTrackController::undoArrangementEdit(const std::size_t index)
{
    arrangementEditBatch_.reset();
    arrangementSessionUndoStates_.clear();
    arrangementSessionRedoStates_.clear();
    auto* track = findTrack(index);
    if (track == nullptr || track->arrangementEditUndoStates.empty())
        return false;
    auto current = track->audioClips;
    const auto& previous = track->arrangementEditUndoStates.back();
    if (!restoreArrangementEditState(*track, previous))
        return false;
    track->arrangementEditUndoStates.pop_back();
    track->arrangementEditRedoStates.push_back(std::move(current));
    if (track->arrangementEditRedoStates.size() > 32)
        track->arrangementEditRedoStates.erase(
            track->arrangementEditRedoStates.begin());
    return true;
}

bool AudioTrackController::redoArrangementEdit(const std::size_t index)
{
    arrangementEditBatch_.reset();
    arrangementSessionUndoStates_.clear();
    arrangementSessionRedoStates_.clear();
    auto* track = findTrack(index);
    if (track == nullptr || track->arrangementEditRedoStates.empty())
        return false;
    auto current = track->audioClips;
    const auto& next = track->arrangementEditRedoStates.back();
    if (!restoreArrangementEditState(*track, next))
        return false;
    track->arrangementEditRedoStates.pop_back();
    track->arrangementEditUndoStates.push_back(std::move(current));
    if (track->arrangementEditUndoStates.size() > 32)
        track->arrangementEditUndoStates.erase(
            track->arrangementEditUndoStates.begin());
    return true;
}

bool AudioTrackController::undoArrangementEdit()
{
    if (arrangementEditBatch_.has_value()
        || arrangementSessionUndoStates_.empty())
        return false;
    const auto& target = arrangementSessionUndoStates_.back();
    ArrangementSessionState inverse;
    if (!restoreArrangementSessionState(target, inverse))
        return false;
    static constexpr std::size_t maximumHistorySize = 32;
    for (std::size_t index = 0; index < target.tracks.size(); ++index) {
        auto* track = findTrack(target.tracks[index].trackIndex);
        if (track == nullptr)
            continue;
        if (!track->arrangementEditUndoStates.empty()
            && sameArrangement(track->arrangementEditUndoStates.back(),
                               target.tracks[index].clips))
            track->arrangementEditUndoStates.pop_back();
        else
            track->arrangementEditUndoStates.clear();
        track->arrangementEditRedoStates.push_back(
            inverse.tracks[index].clips);
        if (track->arrangementEditRedoStates.size() > maximumHistorySize)
            track->arrangementEditRedoStates.erase(
                track->arrangementEditRedoStates.begin());
    }
    arrangementSessionUndoStates_.pop_back();
    arrangementSessionRedoStates_.push_back(std::move(inverse));
    if (arrangementSessionRedoStates_.size() > maximumHistorySize)
        arrangementSessionRedoStates_.erase(
            arrangementSessionRedoStates_.begin());
    return true;
}

bool AudioTrackController::redoArrangementEdit()
{
    if (arrangementEditBatch_.has_value()
        || arrangementSessionRedoStates_.empty())
        return false;
    const auto& target = arrangementSessionRedoStates_.back();
    ArrangementSessionState inverse;
    if (!restoreArrangementSessionState(target, inverse))
        return false;
    static constexpr std::size_t maximumHistorySize = 32;
    for (std::size_t index = 0; index < target.tracks.size(); ++index) {
        auto* track = findTrack(target.tracks[index].trackIndex);
        if (track == nullptr)
            continue;
        if (!track->arrangementEditRedoStates.empty()
            && sameArrangement(track->arrangementEditRedoStates.back(),
                               target.tracks[index].clips))
            track->arrangementEditRedoStates.pop_back();
        else
            track->arrangementEditRedoStates.clear();
        track->arrangementEditUndoStates.push_back(
            inverse.tracks[index].clips);
        if (track->arrangementEditUndoStates.size() > maximumHistorySize)
            track->arrangementEditUndoStates.erase(
                track->arrangementEditUndoStates.begin());
    }
    arrangementSessionRedoStates_.pop_back();
    arrangementSessionUndoStates_.push_back(std::move(inverse));
    if (arrangementSessionUndoStates_.size() > maximumHistorySize)
        arrangementSessionUndoStates_.erase(
            arrangementSessionUndoStates_.begin());
    return true;
}

bool AudioTrackController::canUndoArrangementEdit() const noexcept
{
    return !arrangementEditBatch_.has_value()
           && !arrangementSessionUndoStates_.empty();
}

bool AudioTrackController::canRedoArrangementEdit() const noexcept
{
    return !arrangementEditBatch_.has_value()
           && !arrangementSessionRedoStates_.empty();
}

void AudioTrackController::beginArrangementEditBatch()
{
    if (!arrangementEditBatch_.has_value())
        arrangementEditBatch_.emplace();
}

bool AudioTrackController::endArrangementEditBatch()
{
    if (!arrangementEditBatch_.has_value())
        return false;
    auto state = std::move(*arrangementEditBatch_);
    arrangementEditBatch_.reset();
    if (state.tracks.empty())
        return false;
    static constexpr std::size_t maximumHistorySize = 32;
    arrangementSessionUndoStates_.push_back(std::move(state));
    ++arrangementEditSteps_;
    if (arrangementSessionUndoStates_.size() > maximumHistorySize)
        arrangementSessionUndoStates_.erase(
            arrangementSessionUndoStates_.begin());
    arrangementSessionRedoStates_.clear();
    return true;
}

bool AudioTrackController::cancelArrangementEditBatch()
{
    if (!arrangementEditBatch_.has_value())
        return false;
    auto state = std::move(*arrangementEditBatch_);
    arrangementEditBatch_.reset();
    if (state.tracks.empty())
        return true;
    ArrangementSessionState inverse;
    if (!restoreArrangementSessionState(state, inverse))
        return false;
    for (const auto& target : state.tracks) {
        if (auto* track = findTrack(target.trackIndex)) {
            if (!track->arrangementEditUndoStates.empty()
                && sameArrangement(
                    track->arrangementEditUndoStates.back(),
                    target.clips))
                track->arrangementEditUndoStates.pop_back();
        }
    }
    return true;
}

bool AudioTrackController::canUndoArrangementEdit(
    const std::size_t index) const noexcept
{
    const auto* track = findTrack(index);
    return track != nullptr && !track->arrangementEditUndoStates.empty();
}

bool AudioTrackController::canRedoArrangementEdit(
    const std::size_t index) const noexcept
{
    const auto* track = findTrack(index);
    return track != nullptr && !track->arrangementEditRedoStates.empty();
}

void AudioTrackController::clearArrangementEditHistory(
    const std::size_t index) noexcept
{
    arrangementEditBatch_.reset();
    arrangementSessionUndoStates_.clear();
    arrangementSessionRedoStates_.clear();
    if (auto* track = findTrack(index)) {
        track->arrangementEditUndoStates.clear();
        track->arrangementEditRedoStates.clear();
    }
}

void AudioTrackController::clearArrangementEditHistory() noexcept
{
    arrangementEditBatch_.reset();
    arrangementSessionUndoStates_.clear();
    arrangementSessionRedoStates_.clear();
    for (auto& track : tracks_) {
        track->arrangementEditUndoStates.clear();
        track->arrangementEditRedoStates.clear();
    }
}

void AudioTrackController::setTrackEffects(const std::size_t index,
                                            const float driveDb,
                                            const float filterCutoffHz)
{
    if (auto* track = findTrack(index)) {
        track->driveDb = cydaw::base::limit(0.0f, 36.0f, driveDb);
        track->filterCutoffHz = cydaw::base::limit(20.0f, 20'000.0f, filterCutoffHz);
        track->gainPanSource.setDrive(track->driveDb);
        track->gainPanSource.setFilterCutoff(track->filterCutoffHz);
    }
}

cydaw::base::Result AudioTrackController::setNativeDspGraph(
    const cydaw::engine::NativeDspGraph& graph)
{
    for (auto& track : tracks_) {
        const auto result = track->gainPanSource.setNativeDspGraph(graph);
        if (result.failed())
            return result;
        track->nativeDspGraph = graph;
    }
    defaultNativeDspGraph_ = graph;
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::setTrackNativeDspGraph(
    const std::size_t index,
    const cydaw::engine::NativeDspGraph& graph)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail("The selected audio track does not exist");

    const auto result = track->gainPanSource.setNativeDspGraph(graph);
    if (result.wasOk())
        track->nativeDspGraph = graph;
    return result;
}

cydaw::base::Result AudioTrackController::updateTrackNativeDspParameters(
    const std::size_t index,
    const cydaw::engine::NativeDspGraph& graph)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail("The selected audio track does not exist");

    const auto result = track->gainPanSource.updateNativeDspParameters(graph);
    if (result.wasOk())
        track->nativeDspGraph = graph;
    return result;
}

cydaw::engine::NativeDspGraph AudioTrackController::nativeDspGraph(
    const std::size_t trackIndex) const
{
    const auto* track = findTrack(trackIndex);
    return track != nullptr ? track->nativeDspGraph
                            : cydaw::engine::NativeDspGraph {};
}

std::size_t AudioTrackController::nativeDspNodeCount(
    const std::size_t trackIndex) const noexcept
{
    const auto* track = findTrack(trackIndex);
    return track != nullptr ? track->gainPanSource.nativeDspNodeCount() : 0;
}

std::vector<std::pair<std::uint64_t, float>>
AudioTrackController::trackControlValues(const std::size_t trackIndex) const
{
    if (const auto* track = findTrack(trackIndex))
        return track->gainPanSource.controlValues();
    return {};
}

void AudioTrackController::setTrackNodeTaps(
    const std::size_t trackIndex,
    const std::vector<NativeDspRuntime::TapRequest>& taps)
{
    if (auto* track = findTrack(trackIndex))
        track->gainPanSource.setNodeTaps(taps);
}

void AudioTrackController::setTrackNativeAutomation(const std::size_t trackIndex,
                                                    std::vector<NativeDspRuntime::AutomationLane> lanes)
{
    if (auto* track = findTrack(trackIndex))
        track->gainPanSource.setNativeAutomation(std::move(lanes));
}

bool AudioTrackController::readTrackNodeTap(
    const std::size_t trackIndex, const std::uint64_t nodeId, const bool input,
    cydaw::engine::AudioAnalysisFrame& frame) const
{
    if (const auto* track = findTrack(trackIndex))
        return track->gainPanSource.readNodeTap(nodeId, input, frame);
    return false;
}

bool AudioTrackController::popTrackLevels(const std::size_t trackIndex, cydaw::engine::LevelFrame& frame) noexcept
{
    if (auto* track = findTrack(trackIndex))
        return track->gainPanSource.tryPopLevels(frame);
    return false;
}

bool AudioTrackController::popMidiTrackLevels(const std::uint64_t trackId, cydaw::engine::LevelFrame& frame) noexcept
{
    if (auto* track = findMidiTrack(trackId))
        return track->gainPanSource.tryPopLevels(frame);
    return false;
}

bool AudioTrackController::popMasterLevels(cydaw::engine::LevelFrame& frame) noexcept
{
    return masterOutput_.tryPopLevels(frame);
}

cydaw::base::Result AudioTrackController::normaliseTrackRange(
    const std::size_t index,
    const double sourceStartSeconds,
    const double durationSeconds,
    const float targetPeakDb,
    float* const appliedGainDb)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.normalizeNoTrack"));
    const auto source = track->file;
    const auto pan = track->pan;
    const auto muted = track->muted;
    auto gainDb = 0.0f;
    const auto result = analyseAudioRangeGain(
        source, sourceStartSeconds, durationSeconds, targetPeakDb, gainDb);
    if (result.failed())
        return result;
    track = findTrack(index);
    if (track == nullptr || track->file != source)
        return cydaw::base::Result::fail(tr("error.normalizeNoTrack"));
    setTrackMixer(index, gainDb, pan, muted);
    if (appliedGainDb != nullptr)
        *appliedGainDb = gainDb;
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::exportTrackRange(
    const std::size_t index,
    const double sourceStartSeconds,
    const double durationSeconds,
    const cydaw::base::File& destination)
{
    const auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.exportNoTrack"));
    return exportAudioRange(track->file, sourceStartSeconds, durationSeconds,
                            destination);
}

cydaw::base::Result AudioTrackController::analyseAudioRangeGain(
    const cydaw::base::File& source,
    const double sourceStartSeconds,
    const double durationSeconds,
    const float targetPeakDb,
    float& gainDb,
    const std::atomic<bool>* const cancellation)
{
    cydaw::audio::AudioFormatManager formats;
    cydaw::integration::registerCyAudioCoreReaders(formats);
    auto reader = std::unique_ptr<cydaw::audio::AudioFormatReader>(
        formats.createReaderFor(source));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->numChannels == 0)
        return cydaw::base::Result::fail(tr("error.openAudio", "file", source.getFileName()));

    const auto startSample = cydaw::base::limit<std::int64_t>(
        0, reader->lengthInSamples,
        static_cast<std::int64_t>(std::llround(std::max(0.0, sourceStartSeconds)
                                              * reader->sampleRate)));
    const auto requestedSamples = static_cast<std::int64_t>(std::llround(
        std::max(0.0, durationSeconds) * reader->sampleRate));
    const auto sampleCount = std::min(requestedSamples,
                                      reader->lengthInSamples - startSample);
    if (sampleCount <= 0)
        return cydaw::base::Result::fail(tr("error.normalizeEmpty"));

    constexpr int blockSize = 65'536;
    const auto channelCount = static_cast<int>(reader->numChannels);
    cydaw::audio::SampleBuffer<float> buffer(channelCount, blockSize);
    auto peak = 0.0f;
    std::int64_t readPosition = startSample;
    std::int64_t remaining = sampleCount;
    while (remaining > 0) {
        if (cancellation != nullptr
            && cancellation->load(std::memory_order_acquire))
            return cydaw::base::Result::fail(tr("error.audioEditCancelled"));
        const auto currentBlock = static_cast<int>(std::min<std::int64_t>(
            remaining, blockSize));
        buffer.clear();
        if (!reader->read(&buffer, 0, currentBlock, readPosition, true, true))
            return cydaw::base::Result::fail(tr("error.audioEditRead"));
        for (int channel = 0; channel < channelCount; ++channel)
            peak = std::max(peak, buffer.getMagnitude(channel, 0, currentBlock));
        readPosition += currentBlock;
        remaining -= currentBlock;
    }
    if (peak <= 1.0e-7f)
        return cydaw::base::Result::fail(tr("error.normalizeSilent"));

    const auto measuredDb = cydaw::audio::Decibels::gainToDecibels(peak, -120.0f);
    gainDb = cydaw::base::limit(-60.0f, 12.0f,
                          cydaw::base::limit(-12.0f, 0.0f, targetPeakDb)
                              - measuredDb);
    return cydaw::base::Result::ok();
}

std::optional<AudioTrackController::TempoDetectionResult>
AudioTrackController::detectAudioTempo(
    const cydaw::base::File& source,
    const std::atomic<bool>* const cancellation)
{
    cydaw::audio::AudioFormatManager formats;
    cydaw::integration::registerCyAudioCoreReaders(formats);
    auto reader = std::unique_ptr<cydaw::audio::AudioFormatReader>(
        formats.createReaderFor(source));
    if (reader == nullptr || reader->sampleRate <= 0.0
        || reader->numChannels == 0 || reader->lengthInSamples <= 0)
        return std::nullopt;

    constexpr double envelopeRate = 200.0;
    constexpr double maximumAnalysisSeconds = 240.0;
    const auto hopSamples = std::max(
        1, static_cast<int>(std::llround(reader->sampleRate / envelopeRate)));
    const auto analysisSamples = std::min<std::int64_t>(
        reader->lengthInSamples,
        static_cast<std::int64_t>(std::llround(
            maximumAnalysisSeconds * reader->sampleRate)));
    if (analysisSamples < static_cast<std::int64_t>(reader->sampleRate * 2.0))
        return std::nullopt;

    std::vector<float> envelope;
    envelope.reserve(static_cast<std::size_t>(analysisSamples / hopSamples + 1));
    constexpr int blockSize = 32'768;
    cydaw::audio::SampleBuffer<float> block(
        static_cast<int>(reader->numChannels), blockSize);
    auto accumulated = 0.0;
    auto accumulatedSamples = 0;
    auto readPosition = std::int64_t {};
    while (readPosition < analysisSamples) {
        if (cancellation != nullptr
            && cancellation->load(std::memory_order_acquire))
            return std::nullopt;
        const auto samples = static_cast<int>(std::min<std::int64_t>(
            blockSize, analysisSamples - readPosition));
        block.clear();
        if (!reader->read(&block, 0, samples, readPosition, true, true))
            return std::nullopt;
        for (int sample = 0; sample < samples; ++sample) {
            auto mono = 0.0f;
            for (int channel = 0; channel < block.getNumChannels(); ++channel)
                mono += std::abs(block.getSample(channel, sample));
            mono /= static_cast<float>(block.getNumChannels());
            accumulated += static_cast<double>(mono);
            ++accumulatedSamples;
            if (accumulatedSamples >= hopSamples) {
                envelope.push_back(static_cast<float>(
                    accumulated / static_cast<double>(accumulatedSamples)));
                accumulated = 0.0;
                accumulatedSamples = 0;
            }
        }
        readPosition += samples;
    }
    if (envelope.size() < 400)
        return std::nullopt;

    std::vector<float> onset(envelope.size());
    auto previousCompressed = 0.0f;
    auto onsetEnergy = 0.0;
    for (std::size_t index = 0; index < envelope.size(); ++index) {
        const auto compressed = std::sqrt(std::max(0.0f, envelope[index]));
        const auto flux = std::max(0.0f, compressed - previousCompressed);
        onset[index] = flux;
        onsetEnergy += static_cast<double>(flux) * flux;
        previousCompressed = compressed;
    }
    if (onsetEnergy <= 1.0e-10)
        return std::nullopt;

    constexpr double minimumBpm = 55.0;
    constexpr double maximumBpm = 210.0;
    const auto minimumLag = std::max(
        2, static_cast<int>(std::floor(envelopeRate * 60.0 / maximumBpm)));
    const auto maximumLag = std::min(
        static_cast<int>(onset.size() / 3),
        static_cast<int>(std::ceil(envelopeRate * 60.0 / minimumBpm)));
    if (maximumLag <= minimumLag)
        return std::nullopt;

    const auto correlationAt = [&onset](const int lag) {
        if (lag <= 0 || static_cast<std::size_t>(lag) >= onset.size())
            return 0.0;
        auto product = 0.0;
        auto firstEnergy = 0.0;
        auto secondEnergy = 0.0;
        for (std::size_t index = static_cast<std::size_t>(lag);
             index < onset.size(); ++index) {
            const auto first = static_cast<double>(onset[index]);
            const auto second = static_cast<double>(
                onset[index - static_cast<std::size_t>(lag)]);
            product += first * second;
            firstEnergy += first * first;
            secondEnergy += second * second;
        }
        const auto normaliser = std::sqrt(firstEnergy * secondEnergy);
        return normaliser > 1.0e-12 ? product / normaliser : 0.0;
    };

    std::vector<double> scores(static_cast<std::size_t>(maximumLag + 1));
    auto bestLag = minimumLag;
    auto bestScore = -1.0;
    for (int lag = minimumLag; lag <= maximumLag; ++lag) {
        const auto bpm = envelopeRate * 60.0 / static_cast<double>(lag);
        auto score = correlationAt(lag);
        if (lag * 2 <= maximumLag)
            score += 0.18 * correlationAt(lag * 2);
        if (lag / 2 >= minimumLag)
            score += 0.08 * correlationAt(lag / 2);
        if (bpm < 70.0 || bpm > 190.0)
            score *= 0.96;
        scores[static_cast<std::size_t>(lag)] = score;
        if (score > bestScore) {
            bestScore = score;
            bestLag = lag;
        }
    }
    if (bestScore <= 0.01)
        return std::nullopt;

    auto refinedLag = static_cast<double>(bestLag);
    if (bestLag > minimumLag && bestLag < maximumLag) {
        const auto left = scores[static_cast<std::size_t>(bestLag - 1)];
        const auto centre = scores[static_cast<std::size_t>(bestLag)];
        const auto right = scores[static_cast<std::size_t>(bestLag + 1)];
        const auto denominator = left - 2.0 * centre + right;
        if (std::abs(denominator) > 1.0e-9)
            refinedLag += cydaw::base::limit(-0.5, 0.5,
                                       0.5 * (left - right) / denominator);
    }
    auto bpm = envelopeRate * 60.0 / refinedLag;
    if (bpm < 72.0 && bpm * 2.0 <= maximumBpm)
        bpm *= 2.0;
    if (bpm > 195.0 && bpm * 0.5 >= minimumBpm)
        bpm *= 0.5;
    bpm = std::round(bpm * 10.0) / 10.0;
    return TempoDetectionResult {
        bpm,
        cydaw::base::limit(0.0, 1.0, bestScore)
    };
}

cydaw::base::Result AudioTrackController::exportAudioRange(
    const cydaw::base::File& source,
    const double sourceStartSeconds,
    const double durationSeconds,
    const cydaw::base::File& destination,
    const std::atomic<bool>* const cancellation)
{
    if (source == cydaw::base::File {} || destination == cydaw::base::File {}
        || destination == source)
        return cydaw::base::Result::fail(tr("error.exportSource"));
    cydaw::audio::AudioFormatManager formats;
    cydaw::integration::registerCyAudioCoreReaders(formats);
    auto reader = std::unique_ptr<cydaw::audio::AudioFormatReader>(
        formats.createReaderFor(source));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->numChannels == 0)
        return cydaw::base::Result::fail(tr("error.openAudio", "file", source.getFileName()));

    const auto startSample = cydaw::base::limit<std::int64_t>(
        0, reader->lengthInSamples,
        static_cast<std::int64_t>(std::llround(std::max(0.0, sourceStartSeconds)
                                              * reader->sampleRate)));
    const auto requestedSamples = static_cast<std::int64_t>(std::llround(
        std::max(0.0, durationSeconds) * reader->sampleRate));
    const auto sampleCount = std::min(requestedSamples,
                                      reader->lengthInSamples - startSample);
    if (sampleCount <= 0)
        return cydaw::base::Result::fail(tr("error.exportEmpty"));
    if (!destination.getParentDirectory().createDirectory())
        return cydaw::base::Result::fail(tr("error.exportCreate", "file",
                                     destination.getFullPathName()));

    auto fileOutput = destination.createOutputStream();
    if (fileOutput == nullptr || !fileOutput->setPosition(0)
        || fileOutput->truncate().failed())
        return cydaw::base::Result::fail(tr("error.exportCreate", "file",
                                     destination.getFullPathName()));
    std::unique_ptr<cydaw::base::OutputStream> output { std::move(fileOutput) };
    cydaw::integration::WaveFormat format;
    auto writer = format.createWriterFor(
        output,
        cydaw::audio::AudioFormatWriterOptions()
            .withSampleRate(reader->sampleRate)
            .withNumChannels(static_cast<int>(reader->numChannels))
            .withBitsPerSample(24));
    if (writer == nullptr) {
        destination.deleteFile();
        return cydaw::base::Result::fail(tr("error.exportCreate", "file",
                                     destination.getFullPathName()));
    }

    constexpr int blockSize = 8'192;
    cydaw::audio::SampleBuffer<float> buffer(static_cast<int>(reader->numChannels), blockSize);
    std::int64_t readPosition = startSample;
    std::int64_t remaining = sampleCount;
    while (remaining > 0) {
        if (cancellation != nullptr
            && cancellation->load(std::memory_order_acquire)) {
            writer.reset();
            destination.deleteFile();
            return cydaw::base::Result::fail(tr("error.audioEditCancelled"));
        }
        const auto currentBlock = static_cast<int>(std::min<std::int64_t>(remaining,
                                                                         blockSize));
        buffer.clear();
        if (!reader->read(&buffer, 0, currentBlock, readPosition, true, true)
            || !writer->writeFromAudioSampleBuffer(buffer, 0, currentBlock)) {
            writer.reset();
            destination.deleteFile();
            return cydaw::base::Result::fail(tr("error.exportWrite"));
        }
        readPosition += currentBlock;
        remaining -= currentBlock;
    }
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::renderAudioEdit(
    const cydaw::base::File& source,
    const double sourceStartSeconds,
    const double durationSeconds,
    const AudioEditOperation operation,
    const cydaw::base::File& destination,
    const std::atomic<bool>* const cancellation)
{
    const auto defaultLevel = operation == AudioEditOperation::normalisePeak
                                  ? -1.0f
                                  : 0.0f;
    return renderAudioEdit(source, sourceStartSeconds, durationSeconds,
                           AudioEditRequest { operation, defaultLevel }, destination,
                           cancellation);
}

cydaw::base::Result AudioTrackController::renderAudioEdit(
    const cydaw::base::File& source,
    const double sourceStartSeconds,
    const double durationSeconds,
    const AudioEditRequest request,
    const cydaw::base::File& destination,
    const std::atomic<bool>* const cancellation)
{
    if (source == cydaw::base::File {} || destination == cydaw::base::File {}
        || source == destination)
        return cydaw::base::Result::fail(tr("error.audioEditDestination"));
    if (changesLength(request.operation))
        return renderAudioSplice(source, sourceStartSeconds, durationSeconds, request, destination, cancellation);

    cydaw::audio::AudioFormatManager formats;
    cydaw::integration::registerCyAudioCoreReaders(formats);
    auto reader = std::unique_ptr<cydaw::audio::AudioFormatReader>(
        formats.createReaderFor(source));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->numChannels == 0)
        return cydaw::base::Result::fail(tr("error.openAudio", "file",
                                     source.getFileName()));

    const auto selectionStart = cydaw::base::limit<std::int64_t>(
        0, reader->lengthInSamples,
        static_cast<std::int64_t>(std::llround(
            std::max(0.0, sourceStartSeconds) * reader->sampleRate)));
    const auto requestedSamples = static_cast<std::int64_t>(std::llround(
        std::max(0.0, durationSeconds) * reader->sampleRate));
    const auto selectionLength = std::min(
        requestedSamples, reader->lengthInSamples - selectionStart);
    if (selectionLength <= 0)
        return cydaw::base::Result::fail(tr("error.audioEditEmpty"));
    const auto selectionEnd = selectionStart + selectionLength;
    const auto channelCount = static_cast<int>(reader->numChannels);

    if (request.operation == AudioEditOperation::swapStereo
        && channelCount < 2)
        return cydaw::base::Result::fail(tr("error.audioEditStereoRequired"));

    std::vector<double> dcOffsets(static_cast<std::size_t>(channelCount), 0.0);
    auto renderedGain = 1.0f;
    if (request.operation == AudioEditOperation::amplify) {
        renderedGain = cydaw::audio::Decibels::decibelsToGain(
            cydaw::base::limit(-60.0f, 24.0f, request.levelDb), -60.0f);
    } else if (request.operation == AudioEditOperation::normalisePeak
               || request.operation == AudioEditOperation::removeDcOffset) {
        constexpr int analysisBlockSize = 65'536;
        cydaw::audio::SampleBuffer<float> analysisBuffer(channelCount,
                                                analysisBlockSize);
        auto peak = 0.0f;
        std::int64_t readPosition = selectionStart;
        std::int64_t remaining = selectionLength;
        while (remaining > 0) {
            if (cancellation != nullptr
                && cancellation->load(std::memory_order_acquire))
                return cydaw::base::Result::fail(tr("error.audioEditCancelled"));
            const auto currentBlock = static_cast<int>(std::min<std::int64_t>(
                remaining, analysisBlockSize));
            analysisBuffer.clear();
            if (!reader->read(&analysisBuffer, 0, currentBlock, readPosition,
                              true, true))
                return cydaw::base::Result::fail(tr("error.audioEditRead"));
            for (int channel = 0; channel < channelCount; ++channel) {
                if (request.operation == AudioEditOperation::normalisePeak) {
                    peak = std::max(
                        peak,
                        analysisBuffer.getMagnitude(channel, 0, currentBlock));
                } else {
                    auto sum = 0.0;
                    const auto* samples = analysisBuffer.getReadPointer(channel);
                    for (int sample = 0; sample < currentBlock; ++sample)
                        sum += samples[sample];
                    dcOffsets[static_cast<std::size_t>(channel)] += sum;
                }
            }
            readPosition += currentBlock;
            remaining -= currentBlock;
        }
        if (request.operation == AudioEditOperation::normalisePeak) {
            if (peak <= 1.0e-7f)
                return cydaw::base::Result::fail(tr("error.normalizeSilent"));
            const auto targetDb = cydaw::base::limit(-24.0f, 0.0f,
                                                request.levelDb);
            const auto measuredDb = cydaw::audio::Decibels::gainToDecibels(
                peak, -120.0f);
            renderedGain = cydaw::audio::Decibels::decibelsToGain(
                cydaw::base::limit(-60.0f, 24.0f, targetDb - measuredDb), -60.0f);
        } else {
            for (auto& offset : dcOffsets)
                offset /= static_cast<double>(selectionLength);
        }
    }

    if (!destination.getParentDirectory().createDirectory())
        return cydaw::base::Result::fail(tr("error.exportCreate", "file",
                                     destination.getFullPathName()));
    auto fileOutput = destination.createOutputStream();
    if (fileOutput == nullptr || !fileOutput->setPosition(0)
        || fileOutput->truncate().failed())
        return cydaw::base::Result::fail(tr("error.exportCreate", "file",
                                     destination.getFullPathName()));
    std::unique_ptr<cydaw::base::OutputStream> output { std::move(fileOutput) };
    cydaw::integration::WaveFormat format;
    auto writer = format.createWriterFor(
        output,
        cydaw::audio::AudioFormatWriterOptions()
            .withSampleRate(reader->sampleRate)
            .withNumChannels(static_cast<int>(reader->numChannels))
            .withBitsPerSample(24));
    if (writer == nullptr) {
        destination.deleteFile();
        return cydaw::base::Result::fail(tr("error.exportCreate", "file",
                                     destination.getFullPathName()));
    }

    constexpr int blockSize = 8'192;
    cydaw::audio::SampleBuffer<float> buffer(channelCount, blockSize);
    cydaw::audio::SampleBuffer<float> reverseBuffer(channelCount, blockSize);
    const auto fadeDenominator = static_cast<double>(
        std::max<std::int64_t>(1, selectionLength - 1));

    for (std::int64_t blockStart = 0; blockStart < reader->lengthInSamples;
         blockStart += blockSize) {
        if (cancellation != nullptr
            && cancellation->load(std::memory_order_acquire)) {
            writer.reset();
            destination.deleteFile();
            return cydaw::base::Result::fail(tr("error.audioEditCancelled"));
        }

        const auto currentBlock = static_cast<int>(std::min<std::int64_t>(
            blockSize, reader->lengthInSamples - blockStart));
        buffer.clear();
        if (!reader->read(&buffer, 0, currentBlock, blockStart, true, true)) {
            writer.reset();
            destination.deleteFile();
            return cydaw::base::Result::fail(tr("error.audioEditRead"));
        }

        const auto overlapStart = std::max(blockStart, selectionStart);
        const auto overlapEnd = std::min(blockStart + currentBlock, selectionEnd);
        if (overlapEnd > overlapStart) {
            const auto destinationOffset = static_cast<int>(overlapStart - blockStart);
            const auto overlapLength = static_cast<int>(overlapEnd - overlapStart);
            if (request.operation == AudioEditOperation::silence) {
                for (int channel = 0; channel < channelCount; ++channel)
                    buffer.clear(channel, destinationOffset, overlapLength);
            } else if (request.operation == AudioEditOperation::reverse) {
                const auto reverseReadStart = selectionStart
                                              + (selectionEnd - overlapEnd);
                reverseBuffer.clear();
                if (!reader->read(&reverseBuffer, 0, overlapLength,
                                  reverseReadStart, true, true)) {
                    writer.reset();
                    destination.deleteFile();
                    return cydaw::base::Result::fail(tr("error.audioEditRead"));
                }
                for (int channel = 0; channel < channelCount; ++channel)
                    for (int sample = 0; sample < overlapLength; ++sample)
                        buffer.setSample(
                            channel, destinationOffset + sample,
                            reverseBuffer.getSample(channel,
                                                    overlapLength - sample - 1));
            } else if (request.operation == AudioEditOperation::fadeIn
                       || request.operation == AudioEditOperation::fadeOut) {
                for (int sample = 0; sample < overlapLength; ++sample) {
                    const auto selectionPosition = static_cast<double>(
                        overlapStart + sample - selectionStart);
                    const auto amount = selectionPosition / fadeDenominator;
                    const auto rising = request.operation == AudioEditOperation::fadeIn ? amount : 1.0 - amount;
                    // The shape: straight, equal power, slow start, fast start.
                    const auto shaped = request.curve == FadeCurve::equalPower ? std::sin(rising * cydaw::base::MathConstants<double>::halfPi)
                                        : request.curve == FadeCurve::slowStart ? rising * rising
                                        : request.curve == FadeCurve::fastStart ? 1.0 - (1.0 - rising) * (1.0 - rising)
                                                                                : rising;
                    const auto gain = static_cast<float>(shaped);
                    for (int channel = 0; channel < channelCount; ++channel)
                        buffer.setSample(
                            channel, destinationOffset + sample,
                            buffer.getSample(channel, destinationOffset + sample)
                                * gain);
                }
            } else if (request.operation == AudioEditOperation::swapStereo) {
                for (int sample = 0; sample < overlapLength; ++sample) {
                    const auto position = destinationOffset + sample;
                    const auto left = buffer.getSample(0, position);
                    buffer.setSample(0, position,
                                     buffer.getSample(1, position));
                    buffer.setSample(1, position, left);
                }
            } else {
                for (int channel = 0; channel < channelCount; ++channel) {
                    const auto offset = static_cast<float>(
                        dcOffsets[static_cast<std::size_t>(channel)]);
                    auto* samples = buffer.getWritePointer(channel,
                                                           destinationOffset);
                    for (int sample = 0; sample < overlapLength; ++sample) {
                        auto value = samples[sample];
                        if (request.operation
                            == AudioEditOperation::invertPolarity)
                            value = -value;
                        else if (request.operation
                                 == AudioEditOperation::removeDcOffset)
                            value -= offset;
                        else
                            value *= renderedGain;
                        samples[sample] = cydaw::base::limit(-1.0f, 1.0f, value);
                    }
                }
            }
        }

        if (!writer->writeFromAudioSampleBuffer(buffer, 0, currentBlock)) {
            writer.reset();
            destination.deleteFile();
            return cydaw::base::Result::fail(tr("error.exportWrite"));
        }
    }

    return cydaw::base::Result::ok();
}

// ---- Destructive edits that change the length, takes, comping, versions ------------------------

cydaw::base::Result AudioTrackController::renderAudioSplice(
    const cydaw::base::File& source,
    const double sourceStartSeconds,
    const double durationSeconds,
    const AudioEditRequest& request,
    const cydaw::base::File& destination,
    const std::atomic<bool>* const cancellation)
{
    if (source == cydaw::base::File {} || destination == cydaw::base::File {} || source == destination)
        return cydaw::base::Result::fail(tr("error.audioEditDestination"));
    cydaw::audio::AudioFormatManager formats;
    cydaw::integration::registerCyAudioCoreReaders(formats);
    const std::unique_ptr<cydaw::audio::AudioFormatReader> reader(formats.createReaderFor(source));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->numChannels == 0)
        return cydaw::base::Result::fail(tr("error.openAudio", "file", source.getFileName()));
    const auto rate = reader->sampleRate;
    const auto length = reader->lengthInSamples;
    const auto channels = static_cast<int>(reader->numChannels);
    const auto a = cydaw::base::limit<std::int64_t>(0, length, static_cast<std::int64_t>(std::llround(std::max(0.0, sourceStartSeconds) * rate)));
    auto selection = static_cast<std::int64_t>(std::llround(std::max(0.0, durationSeconds) * rate));
    if (request.operation != AudioEditOperation::insertSilence && request.operation != AudioEditOperation::paste)
        selection = std::min(selection, length - a);
    if (selection <= 0 && request.operation != AudioEditOperation::paste)
        return cydaw::base::Result::fail(tr("error.audioEditEmpty"));
    const auto b = std::min(length, a + selection);

    // What is pasted: read whole (a clipboard is short), its channels spread
    // onto the file's.
    cydaw::audio::SampleBuffer<float> pasted;
    if (request.operation == AudioEditOperation::paste) {
        const std::unique_ptr<cydaw::audio::AudioFormatReader> from(formats.createReaderFor(request.pasteFile));
        if (from == nullptr || from->sampleRate <= 0.0)
            return cydaw::base::Result::fail(tr("error.openAudio", "file", request.pasteFile.getFileName()));
        if (std::abs(from->sampleRate - rate) > 0.5)
            return cydaw::base::Result::fail("The pasted sound is at another sample rate (" + cydaw::base::Text(from->sampleRate, 0) + " Hz)");
        const auto start = cydaw::base::limit<std::int64_t>(0, from->lengthInSamples,
                                                     static_cast<std::int64_t>(std::llround(request.pasteStartSeconds * rate)));
        const auto count = static_cast<int>(cydaw::base::limit<std::int64_t>(
            0, std::min<std::int64_t>(from->lengthInSamples - start, static_cast<std::int64_t>(rate * 600.0)),
            static_cast<std::int64_t>(std::llround(request.pasteDurationSeconds * rate))));
        if (count <= 0)
            return cydaw::base::Result::fail(tr("error.audioEditEmpty"));
        cydaw::audio::SampleBuffer<float> read(static_cast<int>(from->numChannels), count);
        (void) from->read(&read, 0, count, start, true, true);
        pasted.setSize(channels, count);
        for (int channel = 0; channel < channels; ++channel)
            pasted.copyFrom(channel, 0, read, std::min(channel, read.getNumChannels() - 1), 0, count);
    }

    if (!destination.getParentDirectory().createDirectory())
        return cydaw::base::Result::fail(tr("error.exportCreate", "file", destination.getFullPathName()));
    auto fileOutput = destination.createOutputStream();
    if (fileOutput == nullptr || !fileOutput->setPosition(0) || fileOutput->truncate().failed())
        return cydaw::base::Result::fail(tr("error.exportCreate", "file", destination.getFullPathName()));
    std::unique_ptr<cydaw::base::OutputStream> output { std::move(fileOutput) };
    cydaw::integration::WaveFormat format;
    auto writer = format.createWriterFor(
        output, cydaw::audio::AudioFormatWriterOptions().withSampleRate(rate).withNumChannels(channels).withBitsPerSample(24));
    if (writer == nullptr) {
        destination.deleteFile();
        return cydaw::base::Result::fail(tr("error.exportCreate", "file", destination.getFullPathName()));
    }
    // The pieces written in turn, each with a short fade where it meets
    // another (no click at a join).
    const auto fade = static_cast<int>(std::max(8.0, rate * 0.0015));
    constexpr int blockSize = 8'192;
    cydaw::audio::SampleBuffer<float> buffer(channels, blockSize);
    const auto copy = [&](const std::int64_t from, const std::int64_t to, const bool fadeInAtStart, const bool fadeOutAtEnd) {
        for (auto start = from; start < to; start += blockSize) {
            if (cancellation != nullptr && cancellation->load(std::memory_order_acquire))
                return false;
            const auto count = static_cast<int>(std::min<std::int64_t>(blockSize, to - start));
            buffer.clear();
            if (!reader->read(&buffer, 0, count, start, true, true))
                return false;
            for (int i = 0; i < count; ++i) {
                const auto at = start + i;
                auto gain = 1.0f;
                if (fadeInAtStart && at - from < fade)
                    gain *= std::sin(static_cast<float>(at - from) / static_cast<float>(fade) * cydaw::base::MathConstants<float>::halfPi);
                if (fadeOutAtEnd && to - at <= fade)
                    gain *= std::sin(static_cast<float>(to - at - 1) / static_cast<float>(fade) * cydaw::base::MathConstants<float>::halfPi);
                if (gain < 1.0f)
                    for (int channel = 0; channel < channels; ++channel)
                        buffer.setSample(channel, i, buffer.getSample(channel, i) * gain);
            }
            if (!writer->writeFromAudioSampleBuffer(buffer, 0, count))
                return false;
        }
        return true;
    };
    const auto silence = [&](std::int64_t count) {
        buffer.clear();
        while (count > 0) {
            const auto block = static_cast<int>(std::min<std::int64_t>(blockSize, count));
            if (!writer->writeFromAudioSampleBuffer(buffer, 0, block))
                return false;
            count -= block;
        }
        return true;
    };
    auto written = true;
    switch (request.operation) {
    case AudioEditOperation::cut:
        written = copy(0, a, false, a > 0 && b < length) && copy(b, length, a > 0 && b < length, false);
        break;
    case AudioEditOperation::crop:
        written = copy(a, b, a > 0, b < length);
        break;
    case AudioEditOperation::insertSilence:
        written = copy(0, a, false, a > 0) && silence(selection) && copy(a, length, a < length, false);
        break;
    case AudioEditOperation::paste: {
        written = copy(0, a, false, a > 0);
        if (written) {
            // The pasted sound faded at both ends.
            const auto count = pasted.getNumSamples();
            for (int i = 0; i < std::min(fade, count); ++i) {
                const auto gain = std::sin(static_cast<float>(i) / static_cast<float>(fade) * cydaw::base::MathConstants<float>::halfPi);
                for (int channel = 0; channel < channels; ++channel) {
                    pasted.setSample(channel, i, pasted.getSample(channel, i) * gain);
                    pasted.setSample(channel, count - 1 - i, pasted.getSample(channel, count - 1 - i) * gain);
                }
            }
            written = writer->writeFromAudioSampleBuffer(pasted, 0, count) && copy(a, length, a < length, false);
        }
        break;
    }
    default:
        written = false;
    }
    writer.reset();
    if (!written) {
        destination.deleteFile();
        return cydaw::base::Result::fail(cancellation != nullptr && cancellation->load() ? tr("error.audioEditCancelled")
                                                                                   : tr("error.exportWrite"));
    }
    return cydaw::base::Result::ok();
}

double AudioTrackController::clipSourceTime(const AudioClip& clip, const double timelineSeconds)
{
    return sourceTimeForClipTimeline(clip, timelineSeconds);
}

double AudioTrackController::eventSourceTime(const AudioEvent& event, const double timelineSeconds)
{
    AudioClip mapping;
    mapping.durationSeconds = event.durationSeconds;
    mapping.sourceOffsetSeconds = event.sourceOffsetSeconds;
    mapping.sourceDurationSeconds = event.sourceDurationSeconds;
    mapping.stretchMarkers = event.stretchMarkers;
    return sourceTimeForClipTimeline(mapping, timelineSeconds);
}

cydaw::base::Result AudioTrackController::renderAudioClipComp(const AudioClip& clip, const cydaw::base::File& destination,
                                                       const std::atomic<bool>* const cancellation)
{
    if (clip.takes.size() < 2 || clip.comp.empty())
        return cydaw::base::Result::fail("The clip plays one take: there is nothing to join");
    if (destination == cydaw::base::File {})
        return cydaw::base::Result::fail(tr("error.audioEditDestination"));
    cydaw::audio::AudioFormatManager formats;
    cydaw::integration::registerCyAudioCoreReaders(formats);
    // Every take's file, at one rate; the widest gives the file its channels.
    std::vector<std::unique_ptr<cydaw::audio::AudioFormatReader>> readers;
    auto rate = 0.0;
    auto channels = 1;
    for (const auto& take : clip.takes) {
        const auto file = take.sourceFile != cydaw::base::File {} ? take.sourceFile : clip.sourceFile;
        if (file == destination)
            return cydaw::base::Result::fail(tr("error.audioEditDestination"));
        std::unique_ptr<cydaw::audio::AudioFormatReader> reader(formats.createReaderFor(file));
        if (reader == nullptr || reader->sampleRate <= 0.0 || reader->numChannels == 0)
            return cydaw::base::Result::fail(tr("error.openAudio", "file", file.getFileName()));
        if (rate <= 0.0)
            rate = reader->sampleRate;
        else if (std::abs(reader->sampleRate - rate) > 0.5)
            return cydaw::base::Result::fail("The takes are at different sample rates (" + cydaw::base::Text(rate, 0) + " and "
                                      + cydaw::base::Text(reader->sampleRate, 0) + " Hz): join them in one rate first");
        channels = std::max(channels, static_cast<int>(reader->numChannels));
        readers.push_back(std::move(reader));
    }
    channels = std::min(channels, 8);
    // On the clip's own source time, as long as its source, or as far as it
    // plays.
    const auto lengthSeconds = std::max(clip.sourceLengthSeconds, clip.sourceOffsetSeconds + clip.sourceDurationSeconds);
    const auto length = static_cast<std::int64_t>(std::llround(lengthSeconds * rate));
    if (length <= 0)
        return cydaw::base::Result::fail(tr("error.audioEditEmpty"));

    // The passages in source time, each heard between its ends; where two
    // meet they cross over 10 ms of the clip's time, as when it plays. The
    // first reaches back to the file's start when it starts the clip, the
    // last on to its end when it ends it.
    struct Span {
        double from {};
        double to {};
        bool open[2] {};
        std::size_t take {};
        std::int64_t shift {};
    };
    const auto speed = clip.sourceDurationSeconds / std::max(1.0e-6, clip.durationSeconds);
    const auto crossfade = 0.01 * speed * rate;
    std::vector<CompSegment> comp = clip.comp;
    std::sort(comp.begin(), comp.end(), [](const auto& left, const auto& right) { return left.startSeconds < right.startSeconds; });
    std::vector<Span> spans;
    for (std::size_t index = 0; index < comp.size(); ++index) {
        const auto& part = comp[index];
        if (part.endSeconds - part.startSeconds < 0.0005)
            continue;
        Span span;
        span.take = std::min(part.take, clip.takes.size() - 1);
        span.from = clipSourceTime(clip, part.startSeconds) * rate - crossfade * 0.5;
        span.to = clipSourceTime(clip, part.endSeconds) * rate + crossfade * 0.5;
        span.open[0] = index == 0 && part.startSeconds <= 1.0e-6;
        span.open[1] = index + 1 == comp.size() && part.endSeconds >= clip.durationSeconds - 1.0e-6;
        span.shift = static_cast<std::int64_t>(std::llround(clip.takes[span.take].shiftSeconds * rate));
        spans.push_back(span);
    }
    const auto weight = [crossfade](const Span& span, const double at) {
        auto gain = 1.0;
        if (!span.open[0])
            gain *= std::clamp((at - span.from) / std::max(1.0, crossfade), 0.0, 1.0);
        if (!span.open[1])
            gain *= std::clamp((span.to - at) / std::max(1.0, crossfade), 0.0, 1.0);
        return gain;
    };

    if (!destination.getParentDirectory().createDirectory())
        return cydaw::base::Result::fail(tr("error.exportCreate", "file", destination.getFullPathName()));
    auto fileOutput = destination.createOutputStream();
    if (fileOutput == nullptr || !fileOutput->setPosition(0) || fileOutput->truncate().failed())
        return cydaw::base::Result::fail(tr("error.exportCreate", "file", destination.getFullPathName()));
    std::unique_ptr<cydaw::base::OutputStream> output { std::move(fileOutput) };
    cydaw::integration::WaveFormat format;
    auto writer = format.createWriterFor(
        output, cydaw::audio::AudioFormatWriterOptions().withSampleRate(rate).withNumChannels(channels).withBitsPerSample(24));
    if (writer == nullptr) {
        destination.deleteFile();
        return cydaw::base::Result::fail(tr("error.exportCreate", "file", destination.getFullPathName()));
    }
    constexpr int blockSize = 8'192;
    cydaw::audio::SampleBuffer<float> mix(channels, blockSize);
    cydaw::audio::SampleBuffer<float> read(8, blockSize);
    auto written = true;
    for (std::int64_t start = 0; start < length && written; start += blockSize) {
        if (cancellation != nullptr && cancellation->load(std::memory_order_acquire)) {
            written = false;
            break;
        }
        const auto count = static_cast<int>(std::min<std::int64_t>(blockSize, length - start));
        mix.clear();
        for (const auto& span : spans) {
            if (!span.open[1] && static_cast<double>(start) >= span.to)
                continue;
            if (!span.open[0] && static_cast<double>(start + count) <= span.from)
                continue;
            auto& reader = *readers[span.take];
            const auto width = static_cast<int>(std::min<unsigned int>(8, reader.numChannels));
            read.clear();
            if (!reader.read(&read, 0, count, start + span.shift, true, true)) {
                written = false;
                break;
            }
            for (int channel = 0; channel < channels; ++channel) {
                const auto* from = read.getReadPointer(std::min(channel, width - 1));
                auto* to = mix.getWritePointer(channel);
                for (int i = 0; i < count; ++i)
                    to[i] += static_cast<float>(weight(span, static_cast<double>(start + i))) * from[i];
            }
        }
        written = written && writer->writeFromAudioSampleBuffer(mix, 0, count);
    }
    writer.reset();
    if (!written) {
        destination.deleteFile();
        return cydaw::base::Result::fail(cancellation != nullptr && cancellation->load() ? tr("error.audioEditCancelled")
                                                                                   : tr("error.exportWrite"));
    }
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::commitAudioClipCompFlatten(const std::size_t index, const std::uint64_t clipId,
                                                              const cydaw::base::File& renderedFile, const cydaw::base::Text& label)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.exportNoTrack"));
    const auto found = std::find_if(track->audioClips.begin(), track->audioClips.end(),
                                    [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return cydaw::base::Result::fail(tr("error.audioTakeClip"));
    const std::unique_ptr<cydaw::audio::AudioFormatReader> reader(formatManager_.createReaderFor(renderedFile));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
        return cydaw::base::Result::fail(tr("error.openAudio", "file", renderedFile.getFileName()));
    const auto newLength = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    auto previous = track->audioClips;
    const auto clipBefore = *found;
    auto& clip = *found;
    if (clip.versions.empty())
        clip.versions.push_back({ "Original", clip.sourceFile, clip.sourceOffsetSeconds, clip.durationSeconds,
                                  clip.sourceDurationSeconds, clip.sourceLengthSeconds });
    clip.versions.resize(std::min(clip.versions.size(), clip.version + 1));
    // One take, the joined one, on the same time as the clip's source: the
    // clip plays the same moments of it.
    clip.sourceFile = renderedFile;
    clip.sourceLengthSeconds = newLength;
    clip.takes = { AudioTake { label, renderedFile, newLength, 0.0 } };
    clip.activeTakeIndex = 0;
    clip.comp.clear();
    clip.versions.push_back({ label, renderedFile, clip.sourceOffsetSeconds, clip.durationSeconds, clip.sourceDurationSeconds, newLength });
    clip.version = clip.versions.size() - 1;
    if (const auto result = rebuildArrangementPlan(*track); result.failed()) {
        clip = clipBefore;
        (void) rebuildArrangementPlan(*track);
        return result;
    }
    recordArrangementEdit(*track, std::move(previous));
    return cydaw::base::Result::ok();
}

cydaw::base::Text AudioTrackController::audioClipEditProblem(const std::size_t index, const std::uint64_t clipId,
                                                        const AudioEditOperation operation) const
{
    const auto* track = findTrack(index);
    if (track == nullptr)
        return tr("error.exportNoTrack");
    const auto found = std::find_if(track->audioClips.begin(), track->audioClips.end(),
                                    [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return tr("error.audioTakeClip");
    if (!found->events.empty() || found->usesEventTimeline)
        return "This clip is made of events: edit each event";
    if (changesLength(operation)) {
        if (!found->stretchMarkers.empty())
            return "Remove the clip's warp markers first: cutting would move them";
        if (!found->comp.empty())
            return "The clip plays several takes: choose one take first";
    }
    return {};
}

cydaw::base::Result AudioTrackController::commitAudioClipSourceEdit(
    const std::size_t index,
    const std::uint64_t clipId,
    const cydaw::base::File& renderedFile,
    const cydaw::base::Text& label,
    const AudioEditOperation operation,
    const double selectionStartSeconds,
    const double selectionSeconds)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.exportNoTrack"));
    if (const auto problem = audioClipEditProblem(index, clipId, operation); problem.isNotEmpty())
        return cydaw::base::Result::fail(problem);
    const auto found = std::find_if(track->audioClips.begin(), track->audioClips.end(),
                                    [clipId](const auto& clip) { return clip.id == clipId; });
    const std::unique_ptr<cydaw::audio::AudioFormatReader> reader(formatManager_.createReaderFor(renderedFile));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
        return cydaw::base::Result::fail(tr("error.openAudio", "file", renderedFile.getFileName()));
    const auto newLength = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;

    auto previous = track->audioClips;
    const auto clipBefore = *found;
    auto& clip = *found;
    // Its history: the original first, the versions after the one played
    // dropped (a new branch), this one added and played.
    if (clip.versions.empty())
        clip.versions.push_back({ "Original", clip.sourceFile, clip.sourceOffsetSeconds, clip.durationSeconds,
                                  clip.sourceDurationSeconds, clip.sourceLengthSeconds });
    clip.versions.resize(std::min(clip.versions.size(), clip.version + 1));
    // The clip keeps playing what it played around the edit.
    const auto speed = clip.sourceDurationSeconds / std::max(1.0e-6, clip.durationSeconds);
    auto start = clip.sourceOffsetSeconds;
    auto end = clip.sourceOffsetSeconds + clip.sourceDurationSeconds;
    const auto a = std::max(0.0, selectionStartSeconds);
    const auto length = std::max(0.0, selectionSeconds);
    switch (operation) {
    case AudioEditOperation::cut: {
        const auto map = [a, length](const double x) { return x < a ? x : (x < a + length ? a : x - length); };
        start = map(start);
        end = map(end);
        break;
    }
    case AudioEditOperation::crop:
        start = cydaw::base::limit(0.0, length, start - a);
        end = cydaw::base::limit(0.0, length, end - a);
        break;
    case AudioEditOperation::insertSilence:
    case AudioEditOperation::paste: {
        const auto inserted = newLength - clip.sourceLengthSeconds;
        if (a <= start && !(a >= start && a <= end))
            start += inserted;
        if (a <= end)
            end += inserted;
        break;
    }
    default:
        break;
    }
    if (end - start < 0.001) {
        clip = clipBefore;
        return cydaw::base::Result::fail("Nothing of the clip would be left");
    }
    clip.sourceFile = renderedFile;
    if (!clip.takes.empty())
        clip.takes[std::min(clip.activeTakeIndex, clip.takes.size() - 1)].sourceFile = renderedFile;
    clip.sourceOffsetSeconds = start;
    clip.sourceDurationSeconds = end - start;
    clip.durationSeconds = (end - start) / std::max(1.0e-6, speed);
    clip.sourceLengthSeconds = newLength;
    if (!clip.takes.empty())
        clip.takes[std::min(clip.activeTakeIndex, clip.takes.size() - 1)].sourceLengthSeconds = newLength;
    clip.fadeInSeconds = std::min(clip.fadeInSeconds, clip.durationSeconds);
    clip.fadeOutSeconds = std::min(clip.fadeOutSeconds, clip.durationSeconds);
    clip.versions.push_back({ label, renderedFile, clip.sourceOffsetSeconds, clip.durationSeconds, clip.sourceDurationSeconds, newLength });
    clip.version = clip.versions.size() - 1;
    if (const auto result = rebuildArrangementPlan(*track); result.failed()) {
        clip = clipBefore;
        (void) rebuildArrangementPlan(*track);
        return result;
    }
    recordArrangementEdit(*track, std::move(previous));
    return cydaw::base::Result::ok();
}

bool AudioTrackController::setAudioClipVersion(const std::size_t index, const std::uint64_t clipId, const std::size_t version)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(track->audioClips.begin(), track->audioClips.end(),
                                    [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end() || version >= found->versions.size())
        return false;
    if (found->version == version)
        return true;
    auto previous = track->audioClips;
    const auto clipBefore = *found;
    const auto& chosen = found->versions[version];
    found->sourceFile = chosen.file;
    if (!found->takes.empty()) {
        auto& take = found->takes[std::min(found->activeTakeIndex, found->takes.size() - 1)];
        take.sourceFile = chosen.file;
        take.sourceLengthSeconds = chosen.sourceLengthSeconds;
    }
    found->sourceOffsetSeconds = chosen.sourceOffsetSeconds;
    found->durationSeconds = chosen.durationSeconds;
    found->sourceDurationSeconds = chosen.sourceDurationSeconds;
    found->sourceLengthSeconds = chosen.sourceLengthSeconds;
    found->fadeInSeconds = std::min(found->fadeInSeconds, found->durationSeconds);
    found->fadeOutSeconds = std::min(found->fadeOutSeconds, found->durationSeconds);
    found->version = version;
    if (rebuildArrangementPlan(*track).failed()) {
        *found = clipBefore;
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

void AudioTrackController::restoreAudioClipHistory(const std::size_t index, const std::uint64_t clipId,
                                                   std::vector<SourceVersion> versions, const std::size_t version)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return;
    const auto found = std::find_if(track->audioClips.begin(), track->audioClips.end(),
                                    [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return;
    found->versions = std::move(versions);
    found->version = found->versions.empty() ? 0 : std::min(version, found->versions.size() - 1);
}

bool AudioTrackController::setAudioClipPitch(const std::size_t index, const std::uint64_t clipId, const double semitones)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(track->audioClips.begin(), track->audioClips.end(),
                                    [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return false;
    const auto pitch = cydaw::base::limit(-48.0, 48.0, semitones);
    if (std::abs(found->pitchSemitones - pitch) < 1.0e-9)
        return true;
    auto previous = track->audioClips;
    found->pitchSemitones = pitch;
    for (auto& event : found->events)
        event.pitchSemitones = pitch;
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = previous;
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

bool AudioTrackController::setAudioClipComp(const std::size_t index, const std::uint64_t clipId, std::vector<CompSegment> comp)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(track->audioClips.begin(), track->audioClips.end(),
                                    [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return false;
    // In order, inside the clip, each passage from a take it has; neighbours
    // from the same take joined.
    std::sort(comp.begin(), comp.end(), [](const auto& left, const auto& right) { return left.startSeconds < right.startSeconds; });
    std::vector<CompSegment> clean;
    for (auto segment : comp) {
        segment.startSeconds = cydaw::base::limit(0.0, found->durationSeconds, segment.startSeconds);
        segment.endSeconds = cydaw::base::limit(segment.startSeconds, found->durationSeconds, segment.endSeconds);
        if (segment.endSeconds - segment.startSeconds < 0.001 || segment.take >= std::max<std::size_t>(1, found->takes.size()))
            continue;
        if (!clean.empty() && segment.startSeconds < clean.back().endSeconds)
            segment.startSeconds = clean.back().endSeconds;
        if (segment.endSeconds - segment.startSeconds < 0.001)
            continue;
        if (!clean.empty() && clean.back().take == segment.take && std::abs(clean.back().endSeconds - segment.startSeconds) < 1.0e-6)
            clean.back().endSeconds = segment.endSeconds;
        else
            clean.push_back(segment);
    }
    // One passage of one take over the whole clip: that take, active.
    if (clean.size() == 1 && clean.front().startSeconds <= 1.0e-6 && clean.front().endSeconds >= found->durationSeconds - 1.0e-6) {
        const auto take = clean.front().take;
        clean.clear();
        if (take != found->activeTakeIndex && take < found->takes.size()) {
            found->activeTakeIndex = take;
            found->sourceFile = found->takes[take].sourceFile;
            found->sourceLengthSeconds = found->takes[take].sourceLengthSeconds;
        }
    }
    if (clean == found->comp)
        return true;
    auto previous = track->audioClips;
    found->comp = std::move(clean);
    if (rebuildArrangementPlan(*track).failed()) {
        track->audioClips = previous;
        (void) rebuildArrangementPlan(*track);
        return false;
    }
    recordArrangementEdit(*track, std::move(previous));
    return true;
}

cydaw::base::Result AudioTrackController::addAudioTakes(const std::size_t index, const std::uint64_t clipId, std::vector<AudioTake> takes,
                                                 const bool activateLast)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.recordedTakeTrack"));
    const auto found = std::find_if(track->audioClips.begin(), track->audioClips.end(),
                                    [clipId](const auto& clip) { return clip.id == clipId; });
    if (found == track->audioClips.end())
        return cydaw::base::Result::fail(tr("error.audioTakeClip"));
    if (takes.empty())
        return cydaw::base::Result::ok();
    for (auto& take : takes) {
        const std::unique_ptr<cydaw::audio::AudioFormatReader> reader(formatManager_.createReaderFor(take.sourceFile));
        if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
            return cydaw::base::Result::fail(tr("error.openAudio", "file", take.sourceFile.getFileName()));
        take.sourceLengthSeconds = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
        if (take.name.isEmpty())
            take.name = take.sourceFile.getFileNameWithoutExtension();
    }
    auto previous = track->audioClips;
    const auto clipBefore = *found;
    // The clip's own source as its first take.
    if (found->takes.empty())
        found->takes.push_back({ found->name.isNotEmpty() ? found->name : found->sourceFile.getFileNameWithoutExtension(),
                                 found->sourceFile, found->sourceLengthSeconds, 0.0 });
    for (auto& take : takes) {
        if (found->takes.size() >= maximumAudioTakesPerClip)
            break;
        found->takes.push_back(std::move(take));
    }
    if (activateLast) {
        found->activeTakeIndex = found->takes.size() - 1;
        found->comp.clear();
    }
    if (const auto result = rebuildArrangementPlan(*track); result.failed()) {
        *found = clipBefore;
        (void) rebuildArrangementPlan(*track);
        return result;
    }
    recordArrangementEdit(*track, std::move(previous));
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::setTrackPlugin(const std::size_t index,
                                                   const cydaw::base::File& pluginFile,
                                                   std::size_t* const pluginIndex)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail("Unknown audio track");
    auto* device = deviceManager_.getCurrentAudioDevice();
    const auto sampleRate = device != nullptr ? device->getCurrentSampleRate() : 48'000.0;
    const auto blockSize = device != nullptr ? device->getCurrentBufferSizeSamples() : 512;
    const auto channels = track->channelCount;
    const auto result = track->gainPanSource.addPlugin(pluginFile, sampleRate,
                                                       cydaw::base::limit(1, 2'048, blockSize), channels,
                                                       pluginIndex);
    refreshLatencyCompensation();
    return result;
}

cydaw::base::Result AudioTrackController::reloadTrackPlugin(const std::size_t index, const std::size_t plugin,
                                                            const cydaw::base::File& from, const bool keepState)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail("Unknown audio track");
    auto* device = deviceManager_.getCurrentAudioDevice();
    const auto result = track->gainPanSource.reloadPlugin(plugin, device != nullptr ? device->getCurrentSampleRate() : 48'000.0,
                                                          cydaw::base::limit(1, 2'048, device != nullptr ? device->getCurrentBufferSizeSamples() : 512),
                                                          track->channelCount, from, keepState);
    refreshLatencyCompensation();
    return result;
}

cydaw::base::Result AudioTrackController::addOfflineTrackPlugin(const std::size_t index, const cydaw::base::File& pluginFile,
                                                                const cydaw::base::Text& name, const cydaw::base::MemoryBlock& state,
                                                                const IsolatedPluginHost::Offline reason, const cydaw::base::Text& message,
                                                                std::size_t* const pluginIndex)
{
    auto* track = findTrack(index);
    if (track == nullptr)
        return cydaw::base::Result::fail("Unknown audio track");
    auto host = std::make_unique<IsolatedPluginHost>();
    host->setOffline(pluginFile, name, state, reason, message);
    return track->gainPanSource.addPluginHost(std::move(host), pluginIndex);
}

void AudioTrackController::clearTrackPlugin(const std::size_t index,
                                            const std::size_t pluginIndex)
{
    if (auto* track = findTrack(index)) {
        // The lanes renumbered with the plug-ins, before a block plays them:
        // the removed one's would land on the next plug-in.
        track->gainPanSource.removePlugin(pluginIndex, [this, track, pluginIndex] {
            std::erase_if(track->pluginAutomation, [pluginIndex](const auto& lane) {
                return lane.pluginIndex == pluginIndex;
            });
            for (auto& lane : track->pluginAutomation)
                if (lane.pluginIndex > pluginIndex)
                    --lane.pluginIndex;
            publishTrackPluginAutomation(*track);
        });
        refreshLatencyCompensation();
    }
}

void AudioTrackController::clearTrackPlugins(const std::size_t index)
{
    if (auto* track = findTrack(index)) {
        track->gainPanSource.clearPlugins();
        track->pluginAutomation.clear();
        publishTrackPluginAutomation(*track);
        refreshLatencyCompensation();
    }
}

bool AudioTrackController::moveTrackPlugin(const std::size_t index,
                                           const std::size_t pluginIndex,
                                           const int direction)
{
    if (auto* track = findTrack(index)) {
        const auto destination = static_cast<std::size_t>(
            std::max<std::ptrdiff_t>(0, static_cast<std::ptrdiff_t>(pluginIndex) + (direction < 0 ? -1 : 1)));
        const auto moved = track->gainPanSource.movePlugin(pluginIndex, direction, [this, track, pluginIndex, destination] {
            for (auto& lane : track->pluginAutomation) {
                if (lane.pluginIndex == pluginIndex)
                    lane.pluginIndex = destination;
                else if (lane.pluginIndex == destination)
                    lane.pluginIndex = pluginIndex;
            }
            publishTrackPluginAutomation(*track);
        });
        if (moved)
            refreshLatencyCompensation();
        return moved;
    }
    return false;
}

void AudioTrackController::pollPluginWorkers()
{
    // The device's rate or block size changed (another device, other
    // settings): the plug-ins started for the old ones start again.
    if (auto* device = deviceManager_.getCurrentAudioDevice()) {
        const auto rate = device->getCurrentSampleRate();
        const auto block = cydaw::base::limit(1, 2'048, device->getCurrentBufferSizeSamples());
        if (rate > 0.0)
            for (auto& track : tracks_)
                (void) track->gainPanSource.followDevice(rate, block, track->channelCount);
    }
    for (auto& track : tracks_) {
        track->gainPanSource.pollPluginHealth();
        pluginStateEdits_ += track->gainPanSource.takePluginEdits() ? 1 : 0;
    }
    for (auto& track : midiTracks_)
        if (auto* plugin = midiTrackPlugin(track->id); plugin && plugin->isRunning()) {
            const auto rate = track->synth.sampleRateHz.load();
            const auto block = cydaw::base::limit(1, 2048, track->synth.blockSize.load());
            if (rate > 0.0 && (plugin->preparedSampleRate() != rate || plugin->preparedBlockSize() != block)) {
                cydaw::base::MemoryBlock state;
                (void) plugin->getCachedState(state);
                (void) setMidiTrackPlugin(track->id, plugin->pluginFile(), &state);
            } else {
                const auto edits = plugin->stateEdits();
                plugin->pollWorkerHealth();
                pluginStateEdits_ += plugin->stateEdits() > edits ? 1 : 0;
            }
        }
    refreshLatencyCompensation();
    if (midiOutputs_ != nullptr)
        if (auto* device = deviceManager_.getCurrentAudioDevice(); device != nullptr && device->getCurrentSampleRate() > 0.0)
            midiOutputs_->setDelay(recordingLatencySamples(false) / device->getCurrentSampleRate());
}

cydaw::base::Result AudioTrackController::getTrackPluginState(const std::size_t index,
                                                        const std::size_t pluginIndex,
                                                        cydaw::base::MemoryBlock& destination)
{
    if (auto* track = findTrack(index))
        return track->gainPanSource.getPluginState(pluginIndex, destination);
    return cydaw::base::Result::fail("Unknown audio track");
}

cydaw::base::Result AudioTrackController::getCachedTrackPluginState(
    const std::size_t index, const std::size_t pluginIndex,
    cydaw::base::MemoryBlock& destination) const
{
    if (const auto* track = findTrack(index))
        return track->gainPanSource.getCachedPluginState(pluginIndex,
                                                         destination);
    return cydaw::base::Result::fail("Unknown audio track");
}

cydaw::base::Result AudioTrackController::setTrackPluginState(const std::size_t index,
                                                        const std::size_t pluginIndex,
                                                        const cydaw::base::MemoryBlock& state)
{
    if (auto* track = findTrack(index))
        return track->gainPanSource.setPluginState(pluginIndex, state);
    return cydaw::base::Result::fail("Unknown audio track");
}

cydaw::base::Result AudioTrackController::showTrackPluginEditor(const std::size_t index,
                                                         const std::size_t pluginIndex)
{
    if (auto* track = findTrack(index))
        return track->gainPanSource.showPluginEditor(pluginIndex);
    return cydaw::base::Result::fail("Unknown audio track");
}

cydaw::base::Result AudioTrackController::refreshTrackPluginParameters(
    const std::size_t index,
    const std::size_t pluginIndex,
    std::vector<IsolatedPluginHost::ParameterSnapshot>& destination)
{
    if (auto* track = findTrack(index))
        return track->gainPanSource.refreshPluginParameters(pluginIndex, destination);
    return cydaw::base::Result::fail("Unknown audio track");
}

cydaw::base::Result AudioTrackController::setTrackPluginParameter(const std::size_t index,
                                                            const std::size_t pluginIndex,
                                                            const std::uint32_t parameterIndex,
                                                            const float normalisedValue)
{
    if (auto* track = findTrack(index))
        return track->gainPanSource.setPluginParameter(pluginIndex, parameterIndex,
                                                       normalisedValue);
    return cydaw::base::Result::fail("Unknown audio track");
}

cydaw::base::Result AudioTrackController::getTrackPluginPrograms(const std::size_t index, const std::size_t pluginIndex,
                                                          cydaw::base::TextList& names, int& current)
{
    names.clear();
    current = -1;
    if (auto* track = findTrack(index))
        if (auto* host = track->gainPanSource.pluginHost(pluginIndex))
            return host->getPrograms(names, current);
    return cydaw::base::Result::fail("Unknown plugin slot");
}

cydaw::base::Result AudioTrackController::setTrackPluginProgram(const std::size_t index, const std::size_t pluginIndex,
                                                         const int program)
{
    if (auto* track = findTrack(index))
        if (auto* host = track->gainPanSource.pluginHost(pluginIndex))
            return host->setProgram(program);
    return cydaw::base::Result::fail("Unknown plugin slot");
}

std::uint64_t AudioTrackController::addMidiNote(const int noteNumber,
                                                const double startBeats,
                                                const double durationBeats,
                                                const float velocity)
{
    if (midiTracks_.empty())
        (void) addMidiTrack("Instrument 1");
    auto& track = *midiTracks_.front();
    if (track.clips.empty())
        (void) addMidiClip(track.id, "Clip 1");
    return addMidiNote(track.id, track.clips.front().id, noteNumber,
                       startBeats, durationBeats, velocity);
}

bool AudioTrackController::updateMidiNote(const std::uint64_t id,
                                          const int noteNumber,
                                          const double startBeats,
                                          const double durationBeats,
                                          const float velocity)
{
    for (auto& track : midiTracks_)
        for (auto& clip : track->clips)
            if (updateMidiNote(track->id, clip.id, id, noteNumber, startBeats,
                               durationBeats, velocity))
                return true;
    return false;
}

bool AudioTrackController::removeMidiNote(const std::uint64_t id)
{
    for (auto& track : midiTracks_)
        for (auto& clip : track->clips)
            if (removeMidiNote(track->id, clip.id, id))
                return true;
    return false;
}

void AudioTrackController::clearMidiNotes()
{
    if (!midiTracks_.empty() && !midiTracks_.front()->clips.empty())
        clearMidiNotes(midiTracks_.front()->id,
                       midiTracks_.front()->clips.front().id);
}

std::vector<AudioTrackController::MidiNote> AudioTrackController::midiNotes() const
{
    if (!midiTracks_.empty() && !midiTracks_.front()->clips.empty())
        return midiTracks_.front()->clips.front().notes;
    return {};
}

std::uint64_t AudioTrackController::addMidiTrack(cydaw::base::Text name, const std::uint64_t wantedId)
{
    const auto id = wantedId != 0 && findMidiTrack(wantedId) == nullptr ? wantedId : nextMidiTrackId_;
    nextMidiTrackId_ = std::max(nextMidiTrackId_, id + 1);
    if (name.isEmpty())
        name = "Instrument " + cydaw::base::Text(static_cast<int>(midiTracks_.size() + 1));
    auto track = std::make_unique<MidiPlaybackTrack>(
        *this, id, std::move(name), midiCollector_, midiKeyboardState_);
    track->clips.push_back({ nextMidiClipId_++, "Clip 1", 0.0, 16.0,
                             false, 0xff4fd3ae, {} });
    mixerSource_.addInputSource(&track->latencySource, false);
    midiTracks_.push_back(std::move(track));
    if (liveMidiTrackId_.load(std::memory_order_acquire) == 0)
        (void) setLiveMidiTrack(id);
    publishMidiSequence(*midiTracks_.back());
    if (arrangementPlays()) {
        const cydaw::audio::TransportGate::Together together(gate_);
        midiTracks_.back()->synth.join();
        midiTracks_.back()->synth.setPlaying(true);
    }
    refreshTrackGains();
    refreshLatencyCompensation();
    return id;
}

bool AudioTrackController::moveMidiTrack(const std::size_t fromIndex,
                                         const std::size_t toIndex)
{
    if (fromIndex >= midiTracks_.size() || toIndex >= midiTracks_.size())
        return false;
    if (fromIndex == toIndex)
        return true;
    auto moving = std::move(midiTracks_[fromIndex]);
    midiTracks_.erase(midiTracks_.begin()
                      + static_cast<std::ptrdiff_t>(fromIndex));
    midiTracks_.insert(midiTracks_.begin()
                           + static_cast<std::ptrdiff_t>(toIndex),
                       std::move(moving));
    refreshTrackGains();
    refreshLatencyCompensation();
    return true;
}

bool AudioTrackController::removeMidiTrack(const std::uint64_t trackId)
{
    if (bounceTrack_ != 0 && bounceTrack_ == trackId)
        cancelMasterExport();
    if (midiRecordingTrackId_ == trackId)
        stopMidiRecording(false);
    const auto found = std::find_if(midiTracks_.begin(), midiTracks_.end(),
                                    [trackId](const auto& track) {
                                        return track->id == trackId;
                                    });
    if (found == midiTracks_.end())
        return false;
    (*found)->synth.setPlaying(false);
    mixerSource_.removeInputSource(&(*found)->latencySource);
    const auto sentOut = (*found)->midiOutput.isNotEmpty();
    midiTracks_.erase(found);
    if (sentOut)
        publishMidiOutputs();
    if (liveMidiTrackId_.load(std::memory_order_acquire) == trackId) {
        liveMidiTrackId_.store(0, std::memory_order_release);
        if (!midiTracks_.empty())
            (void) setLiveMidiTrack(midiTracks_.front()->id);
    }
    refreshTransportRanges();
    refreshTrackGains();
    refreshLatencyCompensation();
    clearMidiEditHistory();
    return true;
}

void AudioTrackController::clearMidiTracks()
{
    stopMidiRecording(false);
    for (auto& track : midiTracks_) {
        track->synth.setPlaying(false);
        mixerSource_.removeInputSource(&track->latencySource);
    }
    midiTracks_.clear();
    liveMidiTrackId_.store(0, std::memory_order_release);
    clearMidiEditHistory();
    refreshTransportRanges();
    refreshLatencyCompensation();
}

std::vector<AudioTrackController::MidiTrackInfo> AudioTrackController::midiTracks() const
{
    std::vector<MidiTrackInfo> result;
    result.reserve(midiTracks_.size());
    for (const auto& track : midiTracks_)
        result.push_back({ track->id, track->name, track->gainDb, track->pan,
                           track->muted, track->solo, track->armed, track->clips });
    return result;
}

std::vector<std::uint64_t> AudioTrackController::appendMidiClips(const std::uint64_t trackId,
                                                               std::vector<MidiClip> clips)
{
    auto* track = findMidiTrack(trackId);
    if (!track || clips.empty() || isMidiRecording())
        return {};
    std::vector<std::uint64_t> ids;
    ids.reserve(clips.size());
    track->clips.reserve(track->clips.size() + clips.size());
    for (auto& clip : clips) {
        clip.id = nextMidiClipId_++;
        ids.push_back(clip.id);
        for (auto& note : clip.notes)
            note.id = nextMidiNoteId_++;
        track->clips.push_back(std::move(clip));
    }
    publishMidiSequence(*track);
    return ids;
}

std::uint64_t AudioTrackController::placeLauncherMidiClip(const std::uint64_t trackId, MidiClip clip, const int launcherScene)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr || launcherScene < 0 || launcherScene >= maximumLauncherScenes)
        return 0;
    if (clip.id == 0 || std::ranges::any_of(midiTracks_, [&](const auto& other) { return findMidiClip(*other, clip.id) != nullptr; })) {
        clip.id = nextMidiClipId_++;
        for (auto& note : clip.notes)
            note.id = 0;
    }
    nextMidiClipId_ = std::max(nextMidiClipId_, clip.id + 1);
    clip.launcherScene = launcherScene;
    clip.startBeats = 0.0;
    giveNumbers(clip);
    const auto id = clip.id;
    track->clips.push_back(std::move(clip));
    publishMidiSequence(*track);
    return id;
}

void AudioTrackController::endMidiBatch()
{
    if (midiBatchDepth_ == 0 || --midiBatchDepth_ > 0)
        return;
    for (auto& track : midiTracks_)
        if (std::exchange(track->sequencePending, false))
            publishMidiSequence(*track);
}

std::uint64_t AudioTrackController::addMidiClip(
    const std::uint64_t trackId,
    cydaw::base::Text name,
    const double startBeats,
    const double lengthBeats,
    const bool looping,
    const std::uint32_t colour,
    const int launcherScene)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr || launcherScene >= maximumLauncherScenes)
        return 0;
    const auto id = nextMidiClipId_++;
    if (name.isEmpty())
        name = "Clip " + cydaw::base::Text(static_cast<int>(track->clips.size() + 1));
    MidiClip clip;
    clip.id = id;
    clip.name = std::move(name);
    clip.startBeats = launcherScene >= 0 ? 0.0 : std::max(0.0, startBeats);
    clip.lengthBeats = std::max(0.25, lengthBeats);
    clip.looping = looping;
    clip.colour = colour;
    clip.launcherScene = std::max(-1, launcherScene);
    track->clips.push_back(std::move(clip));
    publishMidiSequence(*track);
    return id;
}

bool AudioTrackController::setMidiClipLauncherScene(const std::uint64_t trackId, const std::uint64_t clipId,
                                                    const int launcherScene)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr || launcherScene >= maximumLauncherScenes)
        return false;
    if (clip->launcherScene < 0 && launcherScene >= 0)
        clip_window::forLauncher(*clip, 60.0 / std::max(20.0, tempoBpm_));
    clip->launcherScene = std::max(-1, launcherScene);
    if (clip->launcherScene >= 0)
        clip->startBeats = 0.0;
    publishMidiSequence(*track);
    return true;
}

bool AudioTrackController::setMidiTrackName(const std::uint64_t trackId,
                                            cydaw::base::Text name)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr || name.trim().isEmpty())
        return false;
    track->name = name.trim();
    return true;
}

bool AudioTrackController::removeMidiClip(const std::uint64_t trackId,
                                          const std::uint64_t clipId)
{
    if (midiRecordingTrackId_ == trackId
        && midiRecordingClipId_ == clipId)
        stopMidiRecording(false);
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return false;
    const auto previousSize = track->clips.size();
    std::erase_if(track->clips, [clipId](const auto& clip) {
        return clip.id == clipId;
    });
    if (track->clips.size() == previousSize)
        return false;
    publishMidiSequence(*track);
    return true;
}

bool AudioTrackController::setMidiClipLooping(
    const std::uint64_t trackId, const std::uint64_t clipId,
    const bool looping)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return false;
    clip->looping = looping;
    publishMidiSequence(*track);
    return true;
}

bool AudioTrackController::setMidiClipTimelineBounds(
    const std::uint64_t trackId, const std::uint64_t clipId,
    const double lengthBeats, const double playStartBeats,
    const double playEndBeats, const double loopStartBeats,
    const double loopEndBeats, const bool looping)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return false;
    if (clip->launcherScene < 0) {
        // The arrangement's plays from edge to edge: its start and its stop
        // are its edges, its loop is anywhere in its content.
        clip_window::setLoop(*clip, looping, loopStartBeats, loopEndBeats);
        (void) clip_window::moveRightEdge(*clip, playEndBeats > playStartBeats ? playEndBeats : lengthBeats);
        (void) clip_window::moveLeftEdge(*clip, playStartBeats, 60.0 / std::max(20.0, tempoBpm_));
        publishMidiSequence(*track);
        return true;
    }
    const auto length = cydaw::base::limit(0.25, 86'400.0, lengthBeats);
    const auto start = cydaw::base::limit(0.0, std::max(0.0, length - 0.03125),
                                    playStartBeats);
    const auto end = cydaw::base::limit(start + 0.03125, length,
                                  playEndBeats > start ? playEndBeats
                                                       : length);
    const auto loopStart = cydaw::base::limit(
        start, std::max(start, end - 0.03125), loopStartBeats);
    const auto loopEnd = cydaw::base::limit(
        loopStart + 0.03125, end,
        loopEndBeats > loopStart ? loopEndBeats : end);
    clip->lengthBeats = length;
    clip->playStartBeats = start;
    clip->playEndBeats = end;
    clip->loopStartBeats = loopStart;
    clip->loopEndBeats = loopEnd;
    clip->looping = looping;
    publishMidiSequence(*track);
    return true;
}

namespace {

// Where a note may start in a clip: from its first beat in the launcher; in
// the arrangement, behind its left edge too.
double noteStartIn(const AudioTrackController::MidiClip& clip, const double beat)
{
    const auto far = 86'400.0;
    return cydaw::base::limit(clip.launcherScene >= 0 ? 0.0 : -far, std::max(far, beat), beat);
}

// A note that ends further than it did, past the clip's end, makes the clip
// longer, by bars of four beats. One the clip hides already does not, nor one
// in a clip of the arrangement that loops.
void growForNote(AudioTrackController::MidiClip& clip, const double endBefore, const double end)
{
    if (end <= endBefore + 0.0000001 || end <= clip.lengthBeats || (clip.launcherScene < 0 && clip.looping))
        return;
    const auto length = std::ceil(end / 4.0) * 4.0;
    if (clip.launcherScene < 0 && std::abs(clip.loopEndBeats - clip.lengthBeats) < 0.0000001)
        clip.loopEndBeats = length;
    clip.lengthBeats = length;
}

} // namespace

std::uint64_t AudioTrackController::addMidiNote(
    const std::uint64_t trackId,
    const std::uint64_t clipId,
    const int noteNumber,
    const double startBeats,
    const double durationBeats,
    const float velocity)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (track == nullptr || clip == nullptr)
        return 0;
    prepareMidiMutation(trackId, clipId);
    const auto id = nextMidiNoteId_++;
    const auto safeStart = noteStartIn(*clip, startBeats);
    const auto length = std::max(0.03125, durationBeats);
    growForNote(*clip, 0.0, safeStart + length);
    clip->notes.push_back({ id, cydaw::base::limit(0, 127, noteNumber), safeStart, length,
                            cydaw::base::limit(0.01f, 1.0f, velocity) });
    publishMidiSequence(*track);
    return id;
}

bool AudioTrackController::updateMidiNote(
    const std::uint64_t trackId,
    const std::uint64_t clipId,
    const std::uint64_t noteId,
    const int noteNumber,
    const double startBeats,
    const double durationBeats,
    const float velocity)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (track == nullptr || clip == nullptr)
        return false;
    const auto found = std::find_if(clip->notes.begin(), clip->notes.end(),
                                    [noteId](const auto& note) {
                                        return note.id == noteId;
                                    });
    if (found == clip->notes.end())
        return false;
    prepareMidiMutation(trackId, clipId);
    const auto endBefore = found->startBeats + found->durationBeats;
    found->noteNumber = cydaw::base::limit(0, 127, noteNumber);
    found->startBeats = noteStartIn(*clip, startBeats);
    found->durationBeats = std::max(0.03125, durationBeats);
    growForNote(*clip, endBefore, found->startBeats + found->durationBeats);
    found->velocity = cydaw::base::limit(0.01f, 1.0f, velocity);
    publishMidiSequence(*track);
    return true;
}

bool AudioTrackController::removeMidiNote(const std::uint64_t trackId,
                                          const std::uint64_t clipId,
                                          const std::uint64_t noteId)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (track == nullptr || clip == nullptr)
        return false;
    const auto previousSize = clip->notes.size();
    if (previousSize == 0
        || std::none_of(clip->notes.begin(), clip->notes.end(),
                        [noteId](const auto& note) {
                            return note.id == noteId;
                        }))
        return false;
    prepareMidiMutation(trackId, clipId);
    std::erase_if(clip->notes, [noteId](const auto& note) {
        return note.id == noteId;
    });
    publishMidiSequence(*track);
    return true;
}

void AudioTrackController::clearMidiNotes(const std::uint64_t trackId,
                                          const std::uint64_t clipId)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (track == nullptr || clip == nullptr)
        return;
    if (clip->notes.empty())
        return;
    prepareMidiMutation(trackId, clipId);
    clip->notes.clear();
    publishMidiSequence(*track);
}

std::uint64_t AudioTrackController::copyMidiNote(const std::uint64_t trackId, const std::uint64_t clipId, MidiNote note,
                                                const double startBeats)
{
    const auto id = addMidiNote(trackId, clipId, note.noteNumber, startBeats, note.durationBeats, note.velocity);
    if (id != 0 && (!note.pitch.empty() || !note.gain.empty()))
        (void) setMidiNoteExpression(trackId, clipId, id, std::move(note.pitch), std::move(note.gain));
    if (id != 0) {
        for (const auto curve : { NoteCurve::timbre, NoteCurve::pressure, NoteCurve::pan })
            if (!noteCurveOf(note, curve).empty())
                (void) setMidiNoteCurve(trackId, clipId, id, curve, noteCurveOf(note, curve));
        if (note.chance < 1.0f)
            (void) setMidiNoteChance(trackId, clipId, id, note.chance);
    }
    return id;
}

bool AudioTrackController::setMidiNoteCurve(const std::uint64_t trackId, const std::uint64_t clipId, const std::uint64_t noteId,
                                            const NoteCurve curve, std::vector<NoteExpressionPoint> points)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return false;
    const auto note = std::find_if(clip->notes.begin(), clip->notes.end(), [noteId](const auto& item) { return item.id == noteId; });
    if (note == clip->notes.end())
        return false;
    // In order along the note, inside it and its range.
    const auto [low, high] = noteCurveRange(curve);
    for (auto& point : points) {
        point.position = cydaw::base::limit(0.0f, 1.0f, point.position);
        point.value = cydaw::base::limit(low, high, point.value);
        point.bend = std::isfinite(point.bend) ? cydaw::base::limit(-1.0f, 1.0f, point.bend) : 0.0f;
    }
    std::stable_sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.position < b.position; });
    if (points.size() > 256)
        points.resize(256);
    auto& held = noteCurveOf(*note, curve);
    if (held == points)
        return true;
    prepareMidiMutation(trackId, clipId);
    held = std::move(points);
    publishMidiSequence(*track);
    return true;
}

bool AudioTrackController::setMidiNoteChance(const std::uint64_t trackId, const std::uint64_t clipId, const std::uint64_t noteId,
                                             const float chance)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return false;
    const auto note = std::find_if(clip->notes.begin(), clip->notes.end(), [noteId](const auto& item) { return item.id == noteId; });
    if (note == clip->notes.end())
        return false;
    const auto value = std::isfinite(chance) ? cydaw::base::limit(0.0f, 1.0f, chance) : 1.0f;
    if (std::abs(note->chance - value) < 1.0e-6f)
        return true;
    prepareMidiMutation(trackId, clipId);
    note->chance = value;
    publishMidiSequence(*track);
    return true;
}

bool AudioTrackController::setMidiNoteExpression(const std::uint64_t trackId, const std::uint64_t clipId,
                                                 const std::uint64_t noteId, std::vector<NoteExpressionPoint> pitch,
                                                 std::vector<NoteExpressionPoint> gain)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return false;
    const auto note = std::find_if(clip->notes.begin(), clip->notes.end(), [noteId](const auto& item) { return item.id == noteId; });
    if (note == clip->notes.end())
        return false;
    // In order along the note, inside it, within what the voices take.
    const auto tidy = [](std::vector<NoteExpressionPoint>& points, const float low, const float high) {
        for (auto& point : points) {
            point.position = cydaw::base::limit(0.0f, 1.0f, point.position);
            point.value = cydaw::base::limit(low, high, point.value);
            point.bend = std::isfinite(point.bend) ? cydaw::base::limit(-1.0f, 1.0f, point.bend) : 0.0f;
        }
        std::stable_sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.position < b.position; });
        if (points.size() > 256)
            points.resize(256);
    };
    tidy(pitch, -24.0f, 24.0f);
    tidy(gain, -48.0f, 12.0f);
    if (note->pitch == pitch && note->gain == gain)
        return true;
    prepareMidiMutation(trackId, clipId);
    note->pitch = std::move(pitch);
    note->gain = std::move(gain);
    publishMidiSequence(*track);
    return true;
}

bool AudioTrackController::replaceMidiNotes(
    const std::uint64_t trackId,
    const std::uint64_t clipId,
    std::vector<MidiNote> notes)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (track == nullptr || clip == nullptr)
        return false;

    // (Where each one ended.)
    std::unordered_map<std::uint64_t, double> existingIds;
    existingIds.reserve(clip->notes.size());
    for (const auto& note : clip->notes)
        existingIds.emplace(note.id, note.startBeats + note.durationBeats);

    std::unordered_set<std::uint64_t> usedIds;
    usedIds.reserve(notes.size());
    auto grown = *clip;
    for (auto& note : notes) {
        if (note.id == 0 || !existingIds.contains(note.id)
            || !usedIds.insert(note.id).second) {
            do {
                note.id = nextMidiNoteId_++;
            } while (existingIds.contains(note.id)
                     || usedIds.contains(note.id));
            usedIds.insert(note.id);
        }
        note.noteNumber = cydaw::base::limit(0, 127, note.noteNumber);
        note.startBeats = noteStartIn(*clip, note.startBeats);
        note.durationBeats = std::max(0.03125, note.durationBeats);
        note.velocity = cydaw::base::limit(0.01f, 1.0f, note.velocity);
        const auto before = existingIds.find(note.id);
        growForNote(grown, before != existingIds.end() ? before->second : 0.0, note.startBeats + note.durationBeats);
    }
    const auto targetLength = grown.lengthBeats;

    if (std::abs(targetLength - clip->lengthBeats) <= 0.0000001
        && sameMidiNotes(notes, clip->notes))
        return false;

    prepareMidiMutation(trackId, clipId);
    clip->lengthBeats = targetLength;
    clip->loopEndBeats = grown.loopEndBeats;
    clip->notes = std::move(notes);
    publishMidiSequence(*track);
    return true;
}

cydaw::base::Result AudioTrackController::importMidiFile(
    const cydaw::base::File& file,
    MidiFileImportSummary& summary,
    const bool adoptFileTempo)
{
    summary = {};
    summary.tempoBpm = tempoBpm_;
    if (midiRecordingActive_.load(std::memory_order_acquire))
        return cydaw::base::Result::fail(tr("error.midiImportRecording"));
    if (!file.existsAsFile())
        return cydaw::base::Result::fail(tr("error.midiImportMissing"));
    cyaudio::MidiFile midiFile;
    if (cydaw::midi::loadStandardFile(file,midiFile).failed() || midiFile.tracks.empty())
        return cydaw::base::Result::fail(tr("error.midiImportInvalid"));
    auto importedTempo = tempoBpm_;
    auto earliestTempoTime = std::numeric_limits<std::uint64_t>::max();
    for (const auto& events : midiFile.tracks)
        for (const auto& event : events)
            if (const auto bpm = cydaw::midi::tempo(event); bpm && event.tick < earliestTempoTime) {
                importedTempo = std::clamp(*bpm,20.0,400.0); earliestTempoTime = event.tick;
            }
    summary.tempoBpm = importedTempo;

    const auto timeFormat = static_cast<std::int16_t>(midiFile.division);
    if (timeFormat == 0)
        return cydaw::base::Result::fail(tr("error.midiImportInvalid"));
    const auto timestampToBeats = [timeFormat, importedTempo](
                                      const double timestamp) {
        if (!std::isfinite(timestamp) || timestamp <= 0.0)
            return 0.0;
        if (timeFormat > 0)
            return timestamp / static_cast<double>(timeFormat);
        const auto encoded = static_cast<unsigned short>(timeFormat);
        const auto frameCode = -static_cast<int>(
            static_cast<std::int8_t>((encoded >> 8) & 0xff));
        const auto ticksPerFrame = static_cast<int>(encoded & 0xff);
        if (frameCode <= 0 || ticksPerFrame <= 0)
            return 0.0;
        const auto framesPerSecond = frameCode == 29 ? 29.97
                                                      : static_cast<double>(
                                                            frameCode);
        const auto seconds = timestamp
                             / (framesPerSecond
                                * static_cast<double>(ticksPerFrame));
        return seconds * importedTempo / 60.0;
    };

    struct ImportedGroup {
        int sourceTrack {};
        int channel { 1 };
        cydaw::base::Text name;
        std::vector<MidiNote> notes;
        double requiredEndBeats {};
        std::map<cydaw::base::Text, std::vector<AutomationPoint>> lanes;
    };
    constexpr std::size_t maximumImportedNotes = 1'000'000;
    constexpr std::size_t maximumImportedTracks = 256;
    constexpr double maximumImportedBeat = 1'000'000.0;
    std::vector<ImportedGroup> groups;
    const auto fileBaseName = file.getFileNameWithoutExtension();
    auto totalNotes = std::size_t {};

    for (std::size_t trackIndex = 0; trackIndex < midiFile.tracks.size(); ++trackIndex) {
        const auto& sequence = midiFile.tracks[trackIndex];
        auto sourceName = cydaw::midi::trackName(sequence);
        if (sourceName.isEmpty()) {
            sourceName = fileBaseName;
            if (midiFile.tracks.size() > 1)
                sourceName += " " + cydaw::base::Text(trackIndex + 1);
        }

        std::array<int, 16> channelGroupIndices;
        channelGroupIndices.fill(-1);
        for (const auto& note : cydaw::midi::pairedNotes(sequence)) {
            if (++totalNotes > maximumImportedNotes)
                return cydaw::base::Result::fail(tr("error.midiImportTooLarge"));
            const auto channel = cydaw::base::limit(
                1, 16, int(note.channel));
            auto& groupIndex = channelGroupIndices[
                static_cast<std::size_t>(channel - 1)];
            if (groupIndex < 0) {
                if (groups.size() >= maximumImportedTracks)
                    return cydaw::base::Result::fail(
                        tr("error.midiImportTooLarge"));
                groupIndex = static_cast<int>(groups.size());
                groups.push_back(
                    { int(trackIndex), channel, sourceName, {}, 0.0, {} });
            }
            auto startBeats = timestampToBeats(
                double(note.tick));
            auto endBeats = startBeats + 0.25;
            if (note.end)
                endBeats = timestampToBeats(double(*note.end));
            startBeats = std::max(0.0, startBeats);
            const auto durationBeats = std::max(
                0.03125, endBeats - startBeats);
            if (startBeats > maximumImportedBeat
                || durationBeats > maximumImportedBeat
                || startBeats + durationBeats > maximumImportedBeat)
                return cydaw::base::Result::fail(tr("error.midiImportTooLarge"));
            auto& group = groups[static_cast<std::size_t>(groupIndex)];
            group.notes.push_back(
                { 0, int(note.key), startBeats,
                  durationBeats, cydaw::base::limit(
                                     0.01f, 1.0f,
                                     float(note.velocity)/127.f) });
            group.requiredEndBeats = std::max(
                group.requiredEndBeats, startBeats + durationBeats);
        }
    }
    if (groups.empty())
        return cydaw::base::Result::fail(tr("error.midiImportEmpty"));

    // Its controllers, bends and pressures, with the notes of their channel:
    // those of the same track, or, in a track without any, wherever that
    // channel has some.
    for (std::size_t trackIndex = 0; trackIndex < midiFile.tracks.size(); ++trackIndex)
        for (const auto& moved : cydaw::midi::movedControllers(midiFile.tracks[trackIndex])) {
            std::vector<controllers::Sample> samples;
            samples.reserve(moved.values.size());
            for (const auto& value : moved.values)
                samples.push_back({ std::min(maximumImportedBeat, timestampToBeats(double(value.tick))),
                                    controllers::fromMessage(moved.what, value.value) });
            const auto points = clip_controllers::fromRest(moved.what, clip_controllers::curveThrough(moved.what, samples, 0.05 * importedTempo / 60.0));
            const auto name = clip_controllers::laneFor(moved.what);
            const auto own = std::ranges::any_of(groups, [&](const auto& group) {
                return group.sourceTrack == int(trackIndex) && group.channel == int(moved.channel);
            });
            for (auto& group : groups)
                if (group.channel == int(moved.channel) && (!own || group.sourceTrack == int(trackIndex)))
                    group.lanes.try_emplace(name, points);
        }

    static constexpr std::array<std::uint32_t, 8> colours {
        0xff4fd3ae, 0xffff8a00, 0xff8e9dff, 0xffff657a,
        0xff55b8ff, 0xffffd166, 0xffc77dff, 0xff66d9e8
    };
    summary.trackIds.reserve(groups.size());
    for (auto& group : groups) {
        const auto sameSourceCount = std::count_if(
            groups.begin(), groups.end(), [&group](const auto& candidate) {
                return candidate.sourceTrack == group.sourceTrack;
            });
        if (sameSourceCount > 1)
            group.name += " - Ch " + cydaw::base::Text(group.channel);
        std::stable_sort(group.notes.begin(), group.notes.end(),
                         [](const auto& first, const auto& second) {
                             if (first.startBeats != second.startBeats)
                                 return first.startBeats < second.startBeats;
                             return first.noteNumber < second.noteNumber;
                         });
        for (auto& note : group.notes)
            note.id = nextMidiNoteId_++;
        const auto trackId = nextMidiTrackId_++;
        const auto clipId = nextMidiClipId_++;
        const auto clipLength = std::max(
            4.0, std::ceil(group.requiredEndBeats / 4.0) * 4.0);
        auto track = std::make_unique<MidiPlaybackTrack>(
            *this, trackId, group.name, midiCollector_, midiKeyboardState_);
        track->clips.push_back(
            { clipId, fileBaseName, 0.0, clipLength, false,
              colours[summary.trackIds.size() % colours.size()],
              std::move(group.notes) });
        numberLanes(group.lanes);
        track->clips.back().lanes = std::move(group.lanes);
        mixerSource_.addInputSource(&track->latencySource, false);
        midiTracks_.push_back(std::move(track));
        summary.trackIds.push_back(trackId);
    }
    summary.noteCount = totalNotes;
    if (adoptFileTempo)
        setTempo(importedTempo);
    (void) setLiveMidiTrack(summary.trackIds.front());
    clearMidiEditHistory();
    publishAllMidiSequences();
    refreshTrackGains();
    refreshLatencyCompensation();
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::exportMidiClipToFile(
    const std::uint64_t trackId,
    const std::uint64_t clipId,
    const cydaw::base::File& file) const
{
    const auto* track = findMidiTrack(trackId);
    const auto* clip = track != nullptr ? findMidiClip(*track, clipId)
                                        : nullptr;
    if (track == nullptr || clip == nullptr)
        return cydaw::base::Result::fail(tr("error.midiExportNoClip"));
    if (clip->notes.empty()
        && std::ranges::none_of(clip->lanes, [](const auto& lane) { return clip_controllers::sentBy(lane.first).has_value(); }))
        return cydaw::base::Result::fail(tr("error.midiExportEmpty"));
    if (file == cydaw::base::File {})
        return cydaw::base::Result::fail(tr("error.midiExportCreate"));

    constexpr int ticksPerQuarterNote = 960;
    cyaudio::MidiFile midiFile; midiFile.format=0; midiFile.division=ticksPerQuarterNote;
    auto& events=midiFile.tracks.emplace_back();
    const auto addMeta=[&](std::uint64_t tick,std::uint8_t type,std::vector<std::uint8_t> data){events.push_back({tick,cyaudio::MidiFileEventKind::meta,type,std::move(data)});};
    const auto name=(track->name+" - "+clip->name).toStdString();
    addMeta(0,3,{name.begin(),name.end()});
    const auto micros=static_cast<unsigned>(std::lround(60000000./std::clamp(tempoBpm_,20.,400.)));
    addMeta(0,0x51,{std::uint8_t(micros>>16),std::uint8_t(micros>>8),std::uint8_t(micros)});
    unsigned denominatorPower=0;while((1u<<denominatorPower)<unsigned(timeSignatureDenominator_)&&denominatorPower<7)++denominatorPower;
    addMeta(0,0x58,{std::uint8_t(timeSignatureNumerator_),std::uint8_t(denominatorPower),24,8});
    auto latestEndBeats=0.;
    const auto addMessage=[&](double beat,cyaudio::ShortMidiMessage message){events.push_back({static_cast<std::uint64_t>(std::llround(beat*ticksPerQuarterNote)),cyaudio::MidiFileEventKind::message,0,{message.bytes().begin(),message.bytes().end()}});};
    // A clip of the arrangement as it is heard, its loop's turns written out.
    const auto written=clip->launcherScene<0?clip_window::consolidated(*clip,60./std::clamp(tempoBpm_,20.,400.)):*clip;
    // Its controllers before its notes: those of a same time are there when
    // the note begins. A pedal still down at the end comes up there.
    for(const auto& [name,points]:written.lanes)
        if(const auto what=clip_controllers::sentBy(name);what&&!points.empty()){
            const auto send=[&](const double beat,const int value){
                const auto message=controllers::messageFor(*what,1,value);
                events.push_back({static_cast<std::uint64_t>(std::llround(beat*ticksPerQuarterNote)),cyaudio::MidiFileEventKind::message,0,
                                  {message.getRawData(),message.getRawData()+message.getRawDataSize()}});
            };
            const auto sent=clip_controllers::messagesOf(*what,points,clip->lengthBeats,1./96.);
            for(const auto& one:sent)send(one.time,one.value);
            if(const auto rest=controllers::restOf(*what);rest>=0&&!sent.empty()&&sent.back().value!=rest)send(clip->lengthBeats,rest);
        }
    for(const auto& note:written.notes){
        const auto start=std::max(0.,note.startBeats);
        const auto end=std::max(start+.03125,note.startBeats+note.durationBeats);
        addMessage(start,cyaudio::midiNoteOn(1,std::clamp(note.noteNumber,0,127),unsigned(std::lround(std::clamp(note.velocity,.01f,1.f)*127.f))));
        addMessage(end,cyaudio::midiNoteOff(1,std::clamp(note.noteNumber,0,127)));
        latestEndBeats=std::max(latestEndBeats,end);
    }
    addMeta(static_cast<std::uint64_t>(std::llround(std::max(latestEndBeats,clip->lengthBeats)*ticksPerQuarterNote)),0x2f,{});
    if(cydaw::midi::saveStandardFile(file,std::move(midiFile)).failed())
        return cydaw::base::Result::fail(tr("error.midiExportWrite"));
    return cydaw::base::Result::ok();
}

std::vector<AudioTrackController::MidiNote> AudioTrackController::midiNotes(
    const std::uint64_t trackId,
    const std::uint64_t clipId) const
{
    const auto* track = findMidiTrack(trackId);
    const auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    return clip != nullptr ? clip->notes : std::vector<MidiNote> {};
}

bool AudioTrackController::beginMidiEdit(const std::uint64_t trackId,
                                         const std::uint64_t clipId)
{
    if (midiEditBatch_.has_value() || midiRecordingActive_.load(
            std::memory_order_acquire))
        return false;
    const auto state = captureMidiEditState(trackId, clipId);
    if (state.trackId == 0 || state.clipId == 0)
        return false;
    midiEditBatch_ = state;
    return true;
}

bool AudioTrackController::endMidiEdit()
{
    if (!midiEditBatch_.has_value())
        return false;
    const auto previous = std::move(*midiEditBatch_);
    midiEditBatch_.reset();
    auto current = captureMidiEditState(previous.trackId,
                                              previous.clipId);
    if (!previous.whole)
        current.startBeats = previous.startBeats;
    const auto sameBounds = std::abs(current.startBeats - previous.startBeats) <= 0.0000001
                            && std::abs(current.playStartBeats - previous.playStartBeats) <= 0.0000001
                            && std::abs(current.playEndBeats - previous.playEndBeats) <= 0.0000001
                            && std::abs(current.loopStartBeats - previous.loopStartBeats) <= 0.0000001
                            && std::abs(current.loopEndBeats - previous.loopEndBeats) <= 0.0000001
                            && current.looping == previous.looping;
    if (current.trackId == 0
        || (std::abs(current.clipLengthBeats - previous.clipLengthBeats)
                <= 0.0000001
            && sameMidiNotes(current.notes, previous.notes) && sameBounds
            && clip_window::sameLanes(current.lanes, previous.lanes)))
        return false;
    static constexpr std::size_t maximumHistorySize = 32;
    midiEditUndoStates_.push_back(previous);
    ++midiEditSteps_;
    if (midiEditUndoStates_.size() > maximumHistorySize)
        midiEditUndoStates_.erase(midiEditUndoStates_.begin());
    midiEditRedoStates_.clear();
    return true;
}

void AudioTrackController::cancelMidiEdit()
{
    if (!midiEditBatch_.has_value())
        return;
    const auto previous = std::move(*midiEditBatch_);
    midiEditBatch_.reset();
    (void) restoreMidiEditState(previous);
}

bool AudioTrackController::undoMidiEdit()
{
    if (midiRecordingActive_.load(std::memory_order_acquire)
        || midiEditBatch_.has_value() || midiEditUndoStates_.empty())
        return false;
    const auto previous = midiEditUndoStates_.back();
    auto current = captureMidiEditState(previous.trackId,
                                              previous.clipId);
    current.whole = previous.whole;
    if (current.trackId == 0 || !restoreMidiEditState(previous)) {
        // Its track or clip is gone: the step with it.
        midiEditUndoStates_.pop_back();
        return false;
    }
    midiEditUndoStates_.pop_back();
    midiEditRedoStates_.push_back(current);
    if (midiEditRedoStates_.size() > 32)
        midiEditRedoStates_.erase(midiEditRedoStates_.begin());
    return true;
}

bool AudioTrackController::redoMidiEdit()
{
    if (midiRecordingActive_.load(std::memory_order_acquire)
        || midiEditBatch_.has_value() || midiEditRedoStates_.empty())
        return false;
    const auto next = midiEditRedoStates_.back();
    auto current = captureMidiEditState(next.trackId, next.clipId);
    current.whole = next.whole;
    if (current.trackId == 0 || !restoreMidiEditState(next)) {
        midiEditRedoStates_.pop_back();
        return false;
    }
    midiEditRedoStates_.pop_back();
    midiEditUndoStates_.push_back(current);
    if (midiEditUndoStates_.size() > 32)
        midiEditUndoStates_.erase(midiEditUndoStates_.begin());
    return true;
}

bool AudioTrackController::canUndoMidiEdit() const noexcept
{
    return !midiEditUndoStates_.empty()
           && !midiRecordingActive_.load(std::memory_order_acquire)
           && !midiEditBatch_.has_value();
}

bool AudioTrackController::canRedoMidiEdit() const noexcept
{
    return !midiEditRedoStates_.empty()
           && !midiRecordingActive_.load(std::memory_order_acquire)
           && !midiEditBatch_.has_value();
}

void AudioTrackController::clearMidiEditHistory() noexcept
{
    midiEditUndoStates_.clear();
    midiEditRedoStates_.clear();
    midiEditBatch_.reset();
}

cydaw::base::Result AudioTrackController::startMidiRecording(
    const std::uint64_t trackId,
    const std::uint64_t clipId,
    const bool overdub,
    const MidiRecordQuantization quantization)
{
    if (midiRecordingActive_.load(std::memory_order_acquire))
        return cydaw::base::Result::fail(tr("error.midiRecordActive"));
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (track == nullptr || clip == nullptr)
        return cydaw::base::Result::fail(tr("error.midiRecordNoClip"));
    if (midiEditBatch_.has_value())
        return cydaw::base::Result::fail(tr("error.midiRecordEditActive"));
    if (!setLiveMidiTrack(trackId))
        return cydaw::base::Result::fail(tr("error.midiRecordNoClip"));

    MidiRecordingEvent stale;
    while (midiRecordingEvents_.tryPop(stale)) {}
    activeMidiRecordingNotes_.fill({});
    droppedMidiRecordingEvents_.store(0, std::memory_order_release);
    recordedControllers_.clear();
    {
        const cydaw::base::SpinLock::ScopedLockType hold(midiRecordingLock_);
        midiRecordingChannels_ = {};
    }
    if (auto* const device = deviceManager_.getCurrentAudioDevice(); device != nullptr && device->getCurrentSampleRate() > 0.0)
        midiRecordingLate_.store(recordingLatencySamples(false) / device->getCurrentSampleRate(), std::memory_order_relaxed);
    midiRecordingTrackId_ = trackId;
    midiRecordingClipId_ = clipId;
    midiRecordQuantization_ = quantization;
    midiRecordingNoteCount_ = 0;
    midiEditBatch_ = captureMidiEditState(trackId, clipId);
    if (!overdub) {
        const auto sent = std::erase_if(clip->lanes, [](const auto& lane) { return clip_controllers::sentBy(lane.first).has_value(); });
        if (sent > 0 || !clip->notes.empty()) {
            clip->notes.clear();
            publishMidiSequence(*track);
        }
    }
    midiRecordingActive_.store(true, std::memory_order_release);
    // The keyboard plays the track recorded while it records.
    refreshMidiInputs();
    refreshTransportRanges();
    return cydaw::base::Result::ok();
}

void AudioTrackController::recordLive(const cydaw::midi::Message& message) noexcept
{
    if (!midiRecordingActive_.load(std::memory_order_acquire))
        return;
    const auto moved = message.isNoteOnOrOff() ? controllers::Moved {} : controllers::movedBy(message.getRawData(), message.getRawDataSize());
    if (!message.isNoteOnOrOff() && (moved.what < 0 || controllers::isPartOfAnother(moved.what)))
        return;
    {
        // The simulator plays in its place.
        const cydaw::base::SpinLock::ScopedLockType hold(midiGateLock_);
        if (liveRoute_ == nullptr || liveRoute_->trackId == 0)
            return;
    }
    const MidiRecordingEvent event {
        masterOutput_.songAt(cydaw::midi::arrivalNanoseconds(message), midiRecordingLate_.load(std::memory_order_relaxed)),
        cydaw::base::limit(0.01f, 1.0f, message.getFloatVelocity()),
        static_cast<std::uint8_t>(cydaw::base::limit(0, 127, message.getNoteNumber())),
        static_cast<std::uint8_t>(cydaw::base::limit(1, 16, message.getChannel())),
        message.isNoteOn(),
        static_cast<std::int16_t>(moved.what),
        static_cast<std::int16_t>(moved.value)
    };
    const cydaw::base::SpinLock::ScopedLockType hold(midiRecordingLock_);
    // What a keyboard with a channel for each note says of one of them is not
    // the clip's.
    if (midiRecordingChannels_.heard(message.getRawData(), message.getRawDataSize()) != 0 && moved.what >= 0)
        return;
    if (!midiRecordingEvents_.tryPush(event))
        droppedMidiRecordingEvents_.fetch_add(1, std::memory_order_relaxed);
}

bool AudioTrackController::pollMidiRecording()
{
    if (midiRecordingTrackId_ == 0 || midiRecordingClipId_ == 0)
        return false;
    auto* track = findMidiTrack(midiRecordingTrackId_);
    auto* clip = track != nullptr
                     ? findMidiClip(*track, midiRecordingClipId_)
                     : nullptr;
    if (track == nullptr || clip == nullptr)
        return false;

    auto changed = false;
    MidiRecordingEvent event;
    while (midiRecordingEvents_.tryPop(event)) {
        if (event.controller >= 0) {
            if (const auto beat = beatAtTime(event.timelineSeconds) - clip->startBeats; beat >= -0.125) {
                recordController(*track, *clip, event.controller, std::max(0.0, beat), event.value);
                changed = true;
            }
            continue;
        }
        const auto channel = cydaw::base::limit(1, 16,
                                          static_cast<int>(event.channel));
        const auto noteNumber = cydaw::base::limit(
            0, 127, static_cast<int>(event.noteNumber));
        const auto activeIndex = static_cast<std::size_t>(
            (channel - 1) * 128 + noteNumber);
        auto& active = activeMidiRecordingNotes_[activeIndex];
        if (event.noteOn) {
            if (active.active)
                changed = closeRecordedMidiNote(channel, noteNumber,
                                                event.timelineSeconds)
                          || changed;
            const auto localBeat = beatAtTime(event.timelineSeconds)
                                   - clip->startBeats;
            // A hair before the clip: its first note, played early.
            if (localBeat < -0.125)
                continue;
            const auto startBeat = quantiseRecordedBeat(
                std::max(0.0, localBeat));
            const auto noteId = addMidiNote(
                midiRecordingTrackId_, midiRecordingClipId_, noteNumber,
                startBeat, 0.03125, event.velocity);
            if (noteId == 0)
                continue;
            active = { noteId, event.timelineSeconds, startBeat,
                       event.velocity, true };
            ++midiRecordingNoteCount_;
            changed = true;
        } else if (active.active) {
            changed = closeRecordedMidiNote(channel, noteNumber,
                                            event.timelineSeconds)
                      || changed;
        }
    }

    for (auto& [what, recorded] : recordedControllers_)
        if (std::exchange(recorded.fresh, false))
            writeRecordedController(*clip, what, recorded, recorded.samples.back().time);
    if (midiRecordingActive_.load(std::memory_order_acquire)
        && isPlaying()) {
        const auto now = masterOutput_.songAt(cydaw::midi::monotonicNanoseconds(), midiRecordingLate_.load(std::memory_order_relaxed));
        for (std::size_t index = 0;
             index < activeMidiRecordingNotes_.size(); ++index) {
            auto& active = activeMidiRecordingNotes_[index];
            if (!active.active)
                continue;
            const auto channel = static_cast<int>(index / 128) + 1;
            const auto noteNumber = static_cast<int>(index % 128);
            const auto adjustedNow = recordingLoopAdjustedTime(
                now, active.startTimelineSeconds);
            const auto endBeat = beatAtTime(adjustedNow)
                                 - clip->startBeats;
            const auto quantisedEnd = quantiseRecordedBeat(
                std::max(active.startBeats, endBeat));
            const auto duration = std::max(
                std::max(0.03125, midiRecordQuantizationStep()),
                quantisedEnd - active.startBeats);
            const auto found = std::find_if(
                clip->notes.begin(), clip->notes.end(),
                [&active](const auto& note) {
                    return note.id == active.noteId;
                });
            if (found != clip->notes.end()
                && std::abs(found->durationBeats - duration) > 0.0001) {
                changed = updateMidiNote(
                              midiRecordingTrackId_, midiRecordingClipId_,
                              active.noteId, noteNumber, active.startBeats,
                              duration, active.velocity)
                          || changed;
            }
            cydaw::base::ignoreUnused(channel);
        }
    }
    return changed;
}

void AudioTrackController::recordController(MidiPlaybackTrack& track, MidiClip& clip, const int what, const double beat, const int value)
{
    // Gone back in the song: what it recorded is the clip's, and is heard;
    // the hand begins again where it moves next.
    if (const auto known = recordedControllers_.find(what); known != recordedControllers_.end() && beat < known->second.samples.back().time - 0.01)
        endRecordedControllers(track, clip, known->second.samples.back().time);
    const auto [entry, begins] = recordedControllers_.try_emplace(what);
    auto& recorded = entry->second;
    if (begins) {
        recorded.from = beat;
        if (const auto lane = clip.lanes.find(clip_controllers::laneFor(what)); lane != clip.lanes.end())
            recorded.before = lane->second;
        const auto place = static_cast<std::size_t>(what);
        track.synth.handControllers[place / 64].fetch_or(std::uint64_t { 1 } << (place % 64), std::memory_order_relaxed);
    }
    recorded.samples.push_back({ std::max(beat, begins ? beat : recorded.samples.back().time), controllers::fromMessage(what, value) });
    recorded.fresh = true;
    // What is long past does not change any more: only the end is looked at
    // again at each picture.
    constexpr std::size_t settles = 512;
    if (recorded.samples.size() > 2 * settles && !controllers::isSwitch(what)) {
        auto points = clip_controllers::curveThrough(what, { recorded.samples.begin(), recorded.samples.begin() + settles + 1 },
                                                     0.05 * tempoBpm_ / 60.0);
        points.pop_back();
        recorded.settled.insert(recorded.settled.end(), points.begin(), points.end());
        recorded.samples.erase(recorded.samples.begin(), recorded.samples.begin() + settles);
    }
}

void AudioTrackController::writeRecordedController(MidiClip& clip, const int what, RecordedController& recorded, const double to)
{
    auto points = recorded.settled;
    // Fifty milliseconds between two values: a hand that moves.
    const auto last = clip_controllers::curveThrough(what, recorded.samples, 0.05 * tempoBpm_ / 60.0);
    points.insert(points.end(), last.begin(), last.end());
    growForNote(clip, 0.0, recorded.samples.back().time);
    clip.lanes[clip_controllers::laneFor(what)]
        = clip_controllers::fromRest(what, clip_controllers::replaced(recorded.before, recorded.from, to, std::move(points)));
    numberLanes(clip.lanes);
}

void AudioTrackController::endRecordedControllers(MidiPlaybackTrack& track, MidiClip& clip, const double to)
{
    if (recordedControllers_.empty())
        return;
    for (auto& [what, recorded] : recordedControllers_)
        writeRecordedController(clip, what, recorded, std::max(to, recorded.samples.back().time));
    recordedControllers_.clear();
    publishMidiSequence(track);
    for (auto& held : track.synth.handControllers)
        held.store(0, std::memory_order_relaxed);
}

void AudioTrackController::stopMidiRecording(const bool commit)
{
    if (midiRecordingTrackId_ == 0 || midiRecordingClipId_ == 0)
        return;
    midiRecordingActive_.store(false, std::memory_order_release);
    (void) pollMidiRecording();
    const auto stopTime = masterOutput_.songAt(cydaw::midi::monotonicNanoseconds(), midiRecordingLate_.load(std::memory_order_relaxed));
    for (std::size_t index = 0;
         index < activeMidiRecordingNotes_.size(); ++index) {
        if (!activeMidiRecordingNotes_[index].active)
            continue;
        (void) closeRecordedMidiNote(static_cast<int>(index / 128) + 1,
                                     static_cast<int>(index % 128),
                                     stopTime);
    }
    activeMidiRecordingNotes_.fill({});
    if (auto* track = findMidiTrack(midiRecordingTrackId_); track != nullptr)
        if (auto* clip = findMidiClip(*track, midiRecordingClipId_); clip != nullptr)
            endRecordedControllers(*track, *clip, beatAtTime(stopTime) - clip->startBeats);
    recordedControllers_.clear();
    if (commit)
        (void) endMidiEdit();
    else
        cancelMidiEdit();
    midiRecordingTrackId_ = 0;
    refreshMidiInputs();
    midiRecordingClipId_ = 0;
    refreshTransportRanges();
}

bool AudioTrackController::isMidiRecording() const noexcept
{
    return midiRecordingActive_.load(std::memory_order_acquire);
}

int AudioTrackController::droppedMidiRecordingEvents() const noexcept
{
    return droppedMidiRecordingEvents_.load(std::memory_order_acquire);
}

std::size_t AudioTrackController::midiRecordingNoteCount() const noexcept
{
    return midiRecordingNoteCount_;
}

void AudioTrackController::setMidiTrackMixer(const std::uint64_t trackId,
                                             const float gainDb,
                                             const float pan,
                                             const bool muted,
                                             const bool solo)
{
    if (auto* track = findMidiTrack(trackId)) {
        track->gainDb = cydaw::base::limit(-60.0f, 12.0f, gainDb);
        track->pan = cydaw::base::limit(-1.0f, 1.0f, pan);
        track->muted = muted;
        track->solo = solo;
        track->gainPanSource.setPan(track->pan);
        refreshTrackGains();
    }
}

std::uint64_t AudioTrackController::addMidiAutomationPoint(
    const std::uint64_t trackId, const double timeSeconds,
    const float valueDb)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return 0;
    const auto id = track->nextAutomationId++;
    track->automation.push_back(
        { id, cydaw::base::limit(0.0, transportHorizonSeconds, timeSeconds),
          cydaw::base::limit(-60.0f, 12.0f, valueDb) });
    publishMidiTrackAutomation(*track);
    return id;
}

bool AudioTrackController::updateMidiAutomationPoint(
    const std::uint64_t trackId, const std::uint64_t id,
    const double timeSeconds, const float valueDb)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(
        track->automation.begin(), track->automation.end(),
        [id](const auto& point) { return point.id == id; });
    if (found == track->automation.end())
        return false;
    found->timeSeconds = cydaw::base::limit(0.0, transportHorizonSeconds, timeSeconds);
    found->valueDb = cydaw::base::limit(-60.0f, 12.0f, valueDb);
    publishMidiTrackAutomation(*track);
    return true;
}

bool AudioTrackController::setMidiAutomationPointCurve(
    const std::uint64_t trackId, const std::uint64_t id,
    const AutomationCurve curve, const float curveAmount)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(
        track->automation.begin(), track->automation.end(),
        [id](const auto& point) { return point.id == id; });
    if (found == track->automation.end())
        return false;
    found->curve = curve;
    found->curveAmount = cydaw::base::limit(-1.0f, 1.0f, curveAmount);
    publishMidiTrackAutomation(*track);
    return true;
}

bool AudioTrackController::removeMidiAutomationPoint(
    const std::uint64_t trackId, const std::uint64_t id)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return false;
    const auto previousSize = track->automation.size();
    std::erase_if(track->automation, [id](const auto& point) {
        return point.id == id;
    });
    if (previousSize == track->automation.size())
        return false;
    publishMidiTrackAutomation(*track);
    return true;
}

std::vector<AudioTrackController::AutomationPoint>
AudioTrackController::midiAutomationPoints(
    const std::uint64_t trackId) const
{
    if (const auto* track = findMidiTrack(trackId))
        return track->automation;
    return {};
}

namespace {

// A lane's points made ready to keep: ids unique (0 or taken: a fresh one),
// times and values in range, in time order.
template <typename Point, typename Value>
void tidyLane(std::vector<Point>& points, std::uint64_t& nextId, const double length, Value&& value)
{
    std::unordered_set<std::uint64_t> seen;
    for (auto& point : points) {
        if (point.id == 0 || seen.contains(point.id))
            point.id = nextId++;
        seen.insert(point.id);
        nextId = std::max(nextId, point.id + 1);
        point.timeSeconds = cydaw::base::limit(0.0, std::max(0.001, length), point.timeSeconds);
        value(point);
        point.curveAmount = cydaw::base::limit(-1.0f, 1.0f, point.curveAmount);
    }
    std::stable_sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.timeSeconds < b.timeSeconds; });
}

} // namespace

void AudioTrackController::replaceMidiAutomationPoints(const std::uint64_t trackId, std::vector<AutomationPoint> points)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return;
    tidyLane(points, track->nextAutomationId, transportHorizonSeconds,
             [](AutomationPoint& point) { point.valueDb = cydaw::base::limit(-60.0f, 12.0f, point.valueDb); });
    track->automation = std::move(points);
    publishMidiTrackAutomation(*track);
}

std::uint64_t AudioTrackController::addMidiClipAutomationPoint(
    const std::uint64_t trackId, const std::uint64_t clipId,
    const double timeSeconds, const float valueDb)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return 0;
    const auto duration = std::max(
        0.001, clip->lengthBeats * 60.0 / std::max(20.0, tempoBpm_));
    const auto id = nextClipAutomationPointId_++;
    clip->automation.push_back(
        { id, cydaw::base::limit(0.0, duration, timeSeconds),
          cydaw::base::limit(-60.0f, 12.0f, valueDb) });
    std::sort(clip->automation.begin(), clip->automation.end(),
              [](const auto& left, const auto& right) {
                  return left.timeSeconds < right.timeSeconds;
              });
    if (playedMidiClip(*track) == clip)
        publishMidiClipAutomation(*track, *clip);
    return id;
}

bool AudioTrackController::updateMidiClipAutomationPoint(
    const std::uint64_t trackId, const std::uint64_t clipId,
    const std::uint64_t id, const double timeSeconds, const float valueDb)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return false;
    const auto found = std::find_if(
        clip->automation.begin(), clip->automation.end(),
        [id](const auto& point) { return point.id == id; });
    if (found == clip->automation.end())
        return false;
    const auto duration = std::max(
        0.001, clip->lengthBeats * 60.0 / std::max(20.0, tempoBpm_));
    found->timeSeconds = cydaw::base::limit(0.0, duration, timeSeconds);
    found->valueDb = cydaw::base::limit(-60.0f, 12.0f, valueDb);
    std::sort(clip->automation.begin(), clip->automation.end(),
              [](const auto& left, const auto& right) {
                  return left.timeSeconds < right.timeSeconds;
              });
    if (playedMidiClip(*track) == clip)
        publishMidiClipAutomation(*track, *clip);
    return true;
}

bool AudioTrackController::setMidiClipAutomationPointCurve(
    const std::uint64_t trackId, const std::uint64_t clipId,
    const std::uint64_t id, const AutomationCurve curve,
    const float curveAmount)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return false;
    const auto found = std::find_if(
        clip->automation.begin(), clip->automation.end(),
        [id](const auto& point) { return point.id == id; });
    if (found == clip->automation.end())
        return false;
    found->curve = curve;
    found->curveAmount = cydaw::base::limit(-1.0f, 1.0f, curveAmount);
    if (playedMidiClip(*track) == clip)
        publishMidiClipAutomation(*track, *clip);
    return true;
}

bool AudioTrackController::removeMidiClipAutomationPoint(
    const std::uint64_t trackId, const std::uint64_t clipId,
    const std::uint64_t id)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return false;
    const auto previousSize = clip->automation.size();
    std::erase_if(clip->automation, [id](const auto& point) {
        return point.id == id;
    });
    const auto changed = clip->automation.size() != previousSize;
    if (changed && playedMidiClip(*track) == clip)
        publishMidiClipAutomation(*track, *clip);
    return changed;
}

std::vector<AudioTrackController::AutomationPoint>
AudioTrackController::midiClipAutomationPoints(
    const std::uint64_t trackId, const std::uint64_t clipId) const
{
    const auto* track = findMidiTrack(trackId);
    const auto* clip = track != nullptr ? findMidiClip(*track, clipId)
                                        : nullptr;
    return clip != nullptr ? clip->automation
                           : std::vector<AutomationPoint> {};
}

bool AudioTrackController::setMidiTrackArmed(
    const std::uint64_t trackId, const bool armed) noexcept
{
    if (midiRecordingActive_.load(std::memory_order_acquire)
        && trackId != midiRecordingTrackId_)
        return false;
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return false;
    if (!armFollowsMidiInput_) {
        // Each track armed on its own, several at once.
        track->armed = armed;
        refreshMidiInputs();
        return true;
    }
    if (armed)
        return setLiveMidiTrack(trackId);
    track->armed = false;
    track->synth.setLiveInput(false);
    if (liveMidiTrackId_.load(std::memory_order_acquire) == trackId)
        liveMidiTrackId_.store(0, std::memory_order_release);
    return true;
}

cydaw::base::Result AudioTrackController::setMidiTrackPlugin(
    const std::uint64_t trackId, const cydaw::base::File& file, const cydaw::base::MemoryBlock* state)
{
    auto* track = findMidiTrack(trackId);
    if (!track)
        return cydaw::base::Result::fail("MIDI instrument track not found");
    auto instrument = std::make_unique<MidiSynthEngine::HostedInstrument>();
    const auto rate = track->synth.sampleRateHz.load();
    const auto bufferSize = track->synth.blockSize.load();
    const auto block = cydaw::base::limit(1, 2048, bufferSize);
    if (const auto result = instrument->host.startPlugin(file, rate > 0 ? rate : 48000.0, block, 2, true); result.failed())
        return result;
    instrument->ports = instrument->host.audioOutputs();
    const auto main = std::ranges::find(instrument->ports, true, &IsolatedPluginHost::AudioOutput::main);
    if (main == instrument->ports.end() || main->channels <= 0)
        return cydaw::base::Result::fail("The instrument has no main audio output");
    if (std::ranges::any_of(instrument->ports, [](const auto& port) { return port.channels > TrackMixer::maximumChannels; }))
        return cydaw::base::Result::fail("The instrument has a bus wider than the mixer supports");
    instrument->main = static_cast<std::size_t>(main - instrument->ports.begin());
    const auto& last = instrument->ports.back();
    instrument->audio.setSize(last.firstChannel + last.channels, std::max(bufferSize, 2048));
    if (state && state->getSize() != 0)
        if (const auto restored = instrument->host.setState(*state); restored.failed())
            return restored;
    mixerSource_.withIdleMixer([&] { track->synth.hosted.swap(instrument); });
    // Project loading publishes the graph after restoring all track identities.
    if (track->effectGraph.outputNodeId != 0) {
        if (const auto applied = track->synth.setEffectGraph(track->effectGraph); applied.failed()) {
            mixerSource_.withIdleMixer([&] { track->synth.hosted.swap(instrument); });
            (void) track->synth.setEffectGraph(track->effectGraph);
            return applied;
        }
    }
    track->synth.needsAllNotesOff.store(true);
    track->synth.needsChase.store(true);
    refreshLatencyCompensation();
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::setMidiTrackPluginOffline(const std::uint64_t trackId, const cydaw::base::File& pluginFile,
                                                                    const cydaw::base::Text& name, const cydaw::base::MemoryBlock& state,
                                                                    const IsolatedPluginHost::Offline reason,
                                                                    const cydaw::base::Text& message)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return cydaw::base::Result::fail("MIDI instrument track not found");
    auto instrument = std::make_unique<MidiSynthEngine::HostedInstrument>();
    instrument->host.setOffline(pluginFile, name, state, reason, message);
    instrument->ports.push_back({ "Main", 0, 2, true });
    instrument->audio.setSize(2, std::max(track->synth.blockSize.load(), 2048));
    instrument->audio.clear();
    mixerSource_.withIdleMixer([&] { track->synth.hosted.swap(instrument); });
    refreshLatencyCompensation();
    return cydaw::base::Result::ok();
}

void AudioTrackController::clearMidiTrackPlugin(const std::uint64_t trackId)
{
    if (auto* track = findMidiTrack(trackId)) {
        std::unique_ptr<MidiSynthEngine::HostedInstrument> previous;
        mixerSource_.withIdleMixer([&] { track->synth.hosted.swap(previous); });
        (void) track->synth.setEffectGraph(track->effectGraph);
        track->synth.needsAllNotesOff.store(true);
        track->synth.needsChase.store(true);
        refreshLatencyCompensation();
    }
}

IsolatedPluginHost* AudioTrackController::midiTrackPlugin(const std::uint64_t trackId) const noexcept
{
    const auto* track = findMidiTrack(trackId);
    return track && track->synth.hosted ? &track->synth.hosted->host : nullptr;
}

void AudioTrackController::setMidiTrackFrozen(const std::uint64_t trackId, const bool frozen) noexcept
{
    if (auto* track = findMidiTrack(trackId)) {
        track->synth.needsAllNotesOff.store(true);
        track->synth.needsChase.store(true);
        track->synth.frozen.store(frozen, std::memory_order_release);
    }
}

cydaw::base::Result AudioTrackController::setMidiTrackInstrumentGraph(
    const std::uint64_t trackId,
    const cydaw::engine::PolySynthGraphPlan& graph)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return cydaw::base::Result::fail("MIDI instrument track not found.");
    track->synth.setInstrumentGraph(graph);
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::setMidiTrackEffectGraph(
    const std::uint64_t trackId, const cydaw::engine::NativeDspGraph& graph)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return cydaw::base::Result::fail("MIDI instrument track not found.");
    const auto result = track->synth.setEffectGraph(graph);
    if (result.wasOk())
        track->effectGraph = graph;
    return result;
}

cydaw::base::Result AudioTrackController::updateMidiTrackEffectParameters(
    const std::uint64_t trackId, const cydaw::engine::NativeDspGraph& graph)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return cydaw::base::Result::fail("MIDI instrument track not found.");
    const auto result = track->synth.updateEffectParameters(graph);
    if (result.wasOk())
        track->effectGraph = graph;
    return result;
}

std::vector<std::pair<std::uint64_t, float>>
AudioTrackController::midiTrackControlValues(const std::uint64_t trackId) const
{
    if (const auto* track = findMidiTrack(trackId))
        return track->synth.effects.controlValues();
    return {};
}

cydaw::base::Result AudioTrackController::setMidiTrackRackPad(const std::uint64_t trackId, const std::size_t pad,
                                                      const cydaw::engine::PolySynthGraphPlan& plan,
                                                      const cydaw::engine::NativeDspGraph& effects)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return cydaw::base::Result::fail("MIDI instrument track not found.");
    auto* slot = track->synth.padAt(pad);
    if (slot == nullptr)
        return cydaw::base::Result::fail("No such pad.");
    auto voices = plan;
    voices.voiceCount = 12;
    voices.oscillatorLevel = cydaw::base::limit(0.0f, cydaw::engine::playsRecordingLevel(voices.waveform) ? 1.0f : 0.5f, voices.oscillatorLevel);
    voices.attackSeconds = cydaw::base::limit(0.0001f, 5.0f, voices.attackSeconds);
    voices.decaySeconds = cydaw::base::limit(0.0001f, 5.0f, voices.decaySeconds);
    voices.sustainLevel = cydaw::base::limit(0.0f, 1.0f, voices.sustainLevel);
    voices.releaseSeconds = cydaw::base::limit(0.0001f, 10.0f, voices.releaseSeconds);
    voices.filterCutoffHz = cydaw::base::limit(20.0f, 20'000.0f, voices.filterCutoffHz);
    // A pad's notes reach it already through the track's MIDI effects.
    voices.midiEffects.reset();
    const auto model = voices.synthModel;
    MidiSynthEngine::makeVoicesReady(slot->synthesiser, model);
    slot->plan.store(std::make_shared<const cydaw::engine::PolySynthGraphPlan>(std::move(voices)));
    MidiSynthEngine::makeVoicesReady(slot->synthesiser, model);
    if (slot->effects.updateParameters(effects).wasOk())
        return cydaw::base::Result::ok();
    slot->effects.configure(track->synth.sampleRateHz.load(std::memory_order_acquire), track->synth.blockSize.load(std::memory_order_acquire), 2);
    return slot->effects.setGraph(effects);
}

void AudioTrackController::setMidiTrackRackPadMix(const std::uint64_t trackId, const std::size_t pad, const PadMix& mix)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return;
    auto* slot = mix.note >= 0 ? track->synth.padAt(pad)
                               : (pad < MidiSynthEngine::maximumPads ? track->synth.padStore[pad].get() : nullptr);
    if (slot == nullptr)
        return;
    slot->playAs.store(mix.playAs, std::memory_order_relaxed);
    slot->gain.store(cydaw::audio::Decibels::decibelsToGain(mix.gainDb, -96.0f), std::memory_order_relaxed);
    slot->pan.store(cydaw::base::limit(-1.0f, 1.0f, mix.pan), std::memory_order_relaxed);
    slot->muted.store(mix.muted, std::memory_order_relaxed);
    slot->solo.store(mix.solo, std::memory_order_relaxed);
    slot->choke.store(mix.choke, std::memory_order_relaxed);
    slot->keyLow.store(cydaw::base::limit(0, 127, mix.keyLow), std::memory_order_relaxed);
    slot->keyHigh.store(cydaw::base::limit(0, 127, mix.keyHigh), std::memory_order_relaxed);
    slot->velocityLow.store(cydaw::base::limit(1, 127, mix.velocityLow), std::memory_order_relaxed);
    slot->velocityHigh.store(cydaw::base::limit(1, 127, mix.velocityHigh), std::memory_order_relaxed);
    slot->note.store(mix.note >= 0 && mix.note < 128 ? mix.note : -1, std::memory_order_release);
}

int AudioTrackController::midiTrackSelectedLayer(const std::uint64_t trackId) const
{
    const auto* track = findMidiTrack(trackId);
    return track != nullptr ? track->synth.selectedLayer.load(std::memory_order_relaxed) : -1;
}

float AudioTrackController::midiTrackRackPadPeak(const std::uint64_t trackId, const std::size_t pad) const
{
    if (const auto* track = findMidiTrack(trackId))
        if (pad < MidiSynthEngine::maximumPads && track->synth.padStore[pad] != nullptr)
            return track->synth.padStore[pad]->peak.load(std::memory_order_relaxed);
    return 0.0f;
}

void AudioTrackController::setMidiTrackVoiceModulations(
    const std::uint64_t trackId,
    std::vector<cydaw::engine::PolyVoiceModulation> modulations)
{
    if (auto* track = findMidiTrack(trackId)) {
        const auto current = track->synth.voiceModulations.current();
        if (current != nullptr && *current == modulations)
            return;
        track->synth.voiceModulations.store(
            std::make_shared<const std::vector<cydaw::engine::PolyVoiceModulation>>(std::move(modulations)));
    }
}

void AudioTrackController::setMidiTrackNodeTaps(
    const std::uint64_t trackId,
    const std::vector<NativeDspRuntime::TapRequest>& taps)
{
    if (auto* track = findMidiTrack(trackId))
        track->synth.effects.setTaps(taps);
}

void AudioTrackController::setMidiTrackNativeAutomation(const std::uint64_t trackId,
                                                        std::vector<NativeDspRuntime::AutomationLane> lanes)
{
    if (auto* track = findMidiTrack(trackId))
        track->synth.effects.setAutomation(std::move(lanes));
}

void AudioTrackController::setMidiTrackVoiceAutomation(const std::uint64_t trackId, std::vector<VoiceAutomationLane> lanes)
{
    if (auto* track = findMidiTrack(trackId)) {
        std::erase_if(lanes, [](const auto& lane) { return lane.points.empty(); });
        track->synth.voiceAutomation.store(
            lanes.empty() ? nullptr : std::make_shared<const std::vector<VoiceAutomationLane>>(std::move(lanes)));
    }
}

bool AudioTrackController::readMidiTrackNodeTap(
    const std::uint64_t trackId, const std::uint64_t nodeId, const bool input,
    cydaw::engine::AudioAnalysisFrame& frame) const
{
    if (const auto* track = findMidiTrack(trackId))
        return track->synth.effects.readTap(nodeId, input, frame);
    return false;
}

void AudioTrackController::setMidiTapStages(const std::uint64_t trackId, const std::uint32_t stages)
{
    if (trackId == 0)
        simulation_->synth.midiEffects.tap().want(stages);
    else if (auto* track = findMidiTrack(trackId))
        track->synth.midiEffects.tap().want(stages);
}

std::uint64_t AudioTrackController::readMidiTap(const std::uint64_t trackId, const std::uint64_t from,
                                                std::vector<cydaw::engine::MidiTap::Event>& into, std::uint32_t& now) const
{
    const auto* track = trackId != 0 ? findMidiTrack(trackId) : nullptr;
    if (trackId != 0 && track == nullptr)
        return from;
    const auto& tap = (track != nullptr ? track->synth : simulation_->synth).midiEffects.tap();
    now = tap.now();
    return tap.read(from, [&into](const cydaw::engine::MidiTap::Event& event) { into.push_back(event); });
}

cydaw::engine::NativeDspGraph AudioTrackController::midiTrackEffectGraph(
    const std::uint64_t trackId) const
{
    if (const auto* track = findMidiTrack(trackId))
        return track->effectGraph;
    return {};
}

cydaw::engine::PolySynthGraphPlan AudioTrackController::midiTrackInstrumentGraph(
    const std::uint64_t trackId) const
{
    if (const auto* track = findMidiTrack(trackId))
        return track->synth.instrumentPlan();
    return {};
}

bool AudioTrackController::setLiveMidiTrack(const std::uint64_t trackId) noexcept
{
    if (midiRecordingActive_.load(std::memory_order_acquire)
        && trackId != midiRecordingTrackId_)
        return false;
    if (findMidiTrack(trackId) == nullptr)
        return false;
    liveMidiTrackId_.store(trackId, std::memory_order_release);
    if (!armFollowsMidiInput_) {
        // Picking a track arms nothing: the arms are the person's.
        refreshMidiInputs();
        return true;
    }
    for (auto& track : midiTracks_) {
        track->armed = track->id == trackId;
        track->synth.setLiveInput(track->armed && !simulationTakesMidi());
    }
    return true;
}

std::uint64_t AudioTrackController::liveMidiTrackId() const noexcept
{
    return liveMidiTrackId_.load(std::memory_order_acquire);
}

AudioTrackController::MidiClipRange AudioTrackController::midiClipRange(const MidiClip& clip, const double bpm) const noexcept
{
    constexpr auto shortest = 0.03125;
    const auto start = cydaw::base::limit(0.0, std::max(0.0, clip.lengthBeats - shortest), clip.playStartBeats);
    const auto end = std::max(start + shortest, std::min(clip.lengthBeats, clip.playEndBeats > start ? clip.playEndBeats : clip.lengthBeats));
    const auto loopStart = cydaw::base::limit(start, std::max(start, end - shortest), clip.loopStartBeats);
    const auto loopEnd = std::max(loopStart + shortest, std::min(end, clip.loopEndBeats > loopStart ? clip.loopEndBeats : end));
    const auto beat = 60.0 / std::max(20.0, bpm);
    return { start * beat, end * beat, loopStart * beat, loopEnd * beat };
}

const AudioTrackController::MidiClip* AudioTrackController::playedMidiClip(const MidiPlaybackTrack& track) const noexcept
{
    const auto id = track.editorClipId != 0 ? track.editorClipId : track.launched.scene >= 0 ? track.launched.clipId : 0;
    return id != 0 ? findMidiClip(track, id) : nullptr;
}

void AudioTrackController::returnToArrangement(MidiPlaybackTrack& track, const double seconds, const bool plays)
{
    auto& synth = track.synth;
    if (track.editorClipId != 0 || track.launched.scene != -1 || synth.orderPending()) {
        track.editorClipId = 0;
        track.launched = {};
        track.before = {};
        synth.beginPart();
        publishMidiSequence(track);
        publishMidiTrackAutomation(track);
        synth.give(-1, std::numeric_limits<double>::quiet_NaN(), plays, false);
    }
    if (std::isfinite(seconds))
        synth.setPosition(seconds);
    else
        synth.join();
    synth.setPlaying(plays);
}

void AudioTrackController::launchMidiClip(MidiPlaybackTrack& track, const MidiClip& clip, const int sceneIndex,
                                          const std::int64_t dueFrame)
{
    // Nothing of the launcher heard on it: silent until its time.
    const auto quiet = activeMidiLauncherScene(track.id) < 0;
    // At the tempo there will be then.
    auto bpm = tempoNow();
    if (dueFrame >= 0 && !tempoChanges_.empty()) {
        const auto now = masterOutput_.place();
        bpm = tempoMap().atBeat(beatAtTime(now.song + static_cast<double>(std::max<std::int64_t>(0, dueFrame - now.clock)) / now.rate)
                                + 1.0e-6).bpm;
    }
    const auto range = midiClipRange(clip, bpm);
    track.editorClipId = 0;
    track.ask({ sceneIndex, clip.id, range.start, range.end, bpm });
    track.synth.beginPart();
    publishMidiClipPart(track, clip, bpm);
    track.synth.give(dueFrame, range.start, true, quiet);
    track.synth.setPlaying(true);
}

bool AudioTrackController::startMidiClipPreview(
    const std::uint64_t trackId, const std::uint64_t clipId,
    const int sceneIndex)
{
    auto* track = findMidiTrack(trackId);
    const auto* clip = track != nullptr
                           ? findMidiClip(*track, clipId) : nullptr;
    if (track == nullptr || clip == nullptr || sceneIndex < 0
        || sceneIndex >= maximumLauncherScenes)
        return false;
    setArrangementPlaybackEnabled(false);
    if (!masterOutput_.plays())
        play();
    const Launching together(*this);
    launchMidiClip(*track, *clip, sceneIndex, launchDue());
    return true;
}

bool AudioTrackController::stopMidiClipPreview(
    const std::uint64_t trackId, const bool quantized)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return false;
    if (track->editorClipId == 0 && track->launched.scene < 0 && !track->synth.orderPending())
        return true;
    const Launching together(*this);
    const auto due = quantized && masterOutput_.plays() ? launchDue() : -1;
    if (due < 0 || activeMidiLauncherScene(trackId) < 0) {
        returnToArrangement(*track, std::numeric_limits<double>::quiet_NaN(), arrangementPlays());
        return true;
    }
    track->ask({ .scene = -2 });
    track->synth.beginPart();
    publishMidiSequence(*track);
    publishMidiTrackAutomation(*track);
    track->synth.give(due, std::numeric_limits<double>::quiet_NaN(), false, false);
    return true;
}

bool AudioTrackController::startMidiClipEditorPreview(
    const std::uint64_t trackId, const std::uint64_t clipId,
    const double localStartSeconds)
{
    auto* track = findMidiTrack(trackId);
    const auto* clip = track != nullptr ? findMidiClip(*track, clipId)
                                        : nullptr;
    if (track == nullptr || clip == nullptr)
        return false;
    // Alone: the song stops for it.
    if (masterOutput_.plays())
        stop();
    const auto range = midiClipRange(*clip, tempoBpm_);
    auto position = cydaw::base::limit(range.start, range.end, std::max(0.0, localStartSeconds));
    if (clip->looping && position >= range.loopEnd)
        position = range.loopStart;
    const cydaw::audio::TransportGate::Together together(gate_);
    track->launched = {};
    track->before = {};
    track->editorClipId = clipId;
    track->synth.beginPart();
    publishMidiClipPart(*track, *clip);
    track->synth.give(-1, position, true, false);
    track->synth.setPosition(position);
    track->synth.setPlaying(position < range.end);
    return position < range.end;
}

bool AudioTrackController::stopMidiClipEditorPreview(
    const std::uint64_t trackId)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr || track->editorClipId == 0)
        return false;
    return stopMidiClipPreview(trackId);
}

bool AudioTrackController::isMidiClipEditorPreviewing(
    const std::uint64_t trackId, const std::uint64_t clipId) const noexcept
{
    const auto* track = findMidiTrack(trackId);
    return track != nullptr && clipId != 0 && track->synth.isPlaying()
           && track->editorClipId == clipId;
}

double AudioTrackController::midiClipEditorPreviewPositionSeconds(
    const std::uint64_t trackId) const noexcept
{
    const auto* track = findMidiTrack(trackId);
    return track != nullptr && track->editorClipId != 0
               ? std::max(0.0, track->synth.position()) : -1.0;
}

int AudioTrackController::activeMidiLauncherScene(
    const std::uint64_t trackId) const noexcept
{
    const auto* track = findMidiTrack(trackId);
    return track != nullptr && track->synth.isPlaying() ? std::max(-1, track->current().scene) : -1;
}

int AudioTrackController::pendingMidiLauncherScene(
    const std::uint64_t trackId) const noexcept
{
    const auto* track = findMidiTrack(trackId);
    return track != nullptr && !track->retuned && track->synth.orderPending() ? track->launched.scene : -1;
}

double AudioTrackController::midiLauncherClipPositionSeconds(
    const std::uint64_t trackId) const noexcept
{
    const auto* track = findMidiTrack(trackId);
    if (track == nullptr || track->current().scene < 0)
        return 0.0;
    // As the clip's own times are said: at the project's first tempo.
    const auto& played = track->current();
    return std::max(0.0, track->synth.position() - played.startSeconds) * (played.bpm > 0.0 ? played.bpm / tempoBpm_ : 1.0);
}

bool AudioTrackController::midiTrackVoiceLive(const std::uint64_t trackId, cydaw::engine::VoiceLive& out) const noexcept
{
    const auto* track = findMidiTrack(trackId);
    return track != nullptr && track->synth.live.read(out);
}

float AudioTrackController::midiLauncherClipProgress(
    const std::uint64_t trackId) const noexcept
{
    const auto* track = findMidiTrack(trackId);
    if (track == nullptr || track->current().scene < 0)
        return 0.0f;
    const auto& played = track->current();
    return cydaw::base::limit(
        0.0f, 1.0f,
        static_cast<float>((track->synth.position() - played.startSeconds)
                           / std::max(0.000001, played.endSeconds - played.startSeconds)));
}

void AudioTrackController::setTimeSignature(const int numerator, const int denominator)
{
    timeSignatureNumerator_ = cydaw::base::limit(1, 32, numerator);
    timeSignatureDenominator_ = denominator == 1 || denominator == 2 || denominator == 8 || denominator == 16
                                        || denominator == 32
                                    ? denominator
                                    : 4;
    publishTempoMap();
}

void AudioTrackController::publishTempoMap()
{
    tempoMap_ = std::make_shared<const cydaw::engine::TempoMap>(
        TempoPoint { 0, tempoBpm_, timeSignatureNumerator_, timeSignatureDenominator_ }, tempoChanges_);
    masterOutput_.setTempoMap(tempoMap_);
}

void AudioTrackController::setTempoChanges(std::vector<TempoPoint> changes)
{
    std::erase_if(changes, [](const auto& p) { return !std::isfinite(p.beat) || p.beat <= 0 || p.beat > 1.0e6
                                               || !std::isfinite(p.bpm); });
    for (auto& p : changes) {
        p.bpm = std::clamp(p.bpm, 20.0, 400.0);
        p.numerator = std::clamp(p.numerator, 1, 32);
        if (p.denominator <= 0 || p.denominator > 32 || (p.denominator & (p.denominator - 1)) != 0)
            p.denominator = 4;
    }
    std::stable_sort(changes.begin(), changes.end(), [](const auto& a, const auto& b) { return a.beat < b.beat; });
    changes.erase(std::unique(changes.begin(), changes.end(), [](const auto& a, const auto& b) { return a.beat == b.beat; }),
                  changes.end());
    tempoChanges_ = std::move(changes);
    publishTempoMap();
    publishAllMidiSequences();
}

bool AudioTrackController::anchorTempoBeat(const double beat, const double seconds)
{
    if (!std::isfinite(beat) || !std::isfinite(seconds) || beat <= 0.0 || seconds <= 0.0)
        return false;
    auto changes = tempoChanges_;
    auto next = std::ranges::lower_bound(changes, beat, {}, &TempoPoint::beat);
    const auto previous = next == changes.begin() ? TempoPoint { 0, tempoBpm_, timeSignatureNumerator_, timeSignatureDenominator_ }
                                                   : *std::prev(next);
    const auto span = seconds - timeAtBeat(previous.beat);
    const auto bpm = (beat - previous.beat) * 60.0 / span;
    if (span <= 0 || bpm < 20 || bpm > 400)
        return false;
    const auto& current = tempoMap().atBeat(beat);
    if (next != changes.begin())
        std::prev(next)->bpm = bpm;
    else
        tempoBpm_ = bpm;
    if (next == changes.end() || next->beat != beat)
        changes.insert(next, TempoPoint { beat, current.bpm, current.numerator, current.denominator });
    setTempoChanges(std::move(changes));
    return true;
}

void AudioTrackController::setTempo(const double beatsPerMinute)
{
    const auto before = tempoBpm_;
    tempoBpm_ = cydaw::base::limit(20.0, 400.0, beatsPerMinute);
    NativeDspRuntime::setSessionTempo(tempoBpm_);
    publishTempoMap();
    // A loop auditioned at the tempo follows it.
    if (tempoPreview_.file != cydaw::base::File() && before != tempoBpm_)
        (void) startTempoPreview(tempoPreview_.file, samplePreviewPositionSeconds(), tempoPreview_.tempo);
    publishAllMidiSequences();
    if (simulation_ != nullptr && !simulationPattern_.empty())
        publishSimulationPattern();
}

double AudioTrackController::tempo() const noexcept { return tempoBpm_; }

double AudioTrackController::tempoNow() const noexcept
{
    if (tempoChanges_.empty() || !masterOutput_.plays())
        return tempoBpm_;
    return tempoMap().atBeat(beatAtTime(masterOutput_.place().song)).bpm;
}

void AudioTrackController::followTempo()
{
    if (tempoChanges_.empty() || !masterOutput_.plays())
        return;
    const auto now = masterOutput_.place();
    const auto bpm = tempoMap().atBeat(beatAtTime(now.song)).bpm;
    // What it will be, and when: the next change, or the loop's start.
    auto at = std::numeric_limits<double>::infinity();
    auto next = bpm;
    for (const auto& change : tempoChanges_)
        if (const auto seconds = timeAtBeat(change.beat); seconds > now.song) {
            at = seconds;
            next = change.bpm;
            break;
        }
    if (looping_ && arrangementPlaybackEnabled_.load(std::memory_order_acquire) && now.song < loopEndSeconds_ && loopEndSeconds_ <= at) {
        at = loopEndSeconds_;
        next = tempoMap().atBeat(beatAtTime(loopStartSeconds_)).bpm;
    }
    // Said a little ahead: it is then to the sample.
    const auto soon = std::abs(next - bpm) > 1.0e-6 && at - now.song < 0.3;
    for (auto& track : midiTracks_) {
        if (track->editorClipId != 0 || track->launched.scene < 0 || track->synth.orderPending())
            continue;
        const auto* clip = findMidiClip(*track, track->launched.clipId);
        if (clip == nullptr)
            continue;
        if (std::abs(track->launched.bpm - bpm) > 1.0e-6) {
            // (Said too late: from now on.)
            publishMidiClipPart(*track, *clip, bpm);
        } else if (soon) {
            auto same = track->launched;
            same.bpm = next;
            track->ask(same);
            track->retuned = true;
            track->synth.beginPart();
            publishMidiClipPart(*track, *clip, next);
            track->synth.give(now.clock + std::llround((at - now.song) * now.rate), std::numeric_limits<double>::quiet_NaN(), true, false,
                              true);
        }
    }
}

double AudioTrackController::midiLengthSeconds() const noexcept
{
    double lengthSeconds = 0.0;
    for (const auto& track : midiTracks_)
        lengthSeconds = std::max(lengthSeconds, track->contentSeconds);
    return lengthSeconds;
}

std::uint64_t AudioTrackController::addAutomationPoint(const std::size_t trackIndex,
                                                       const double timeSeconds,
                                                       const float valueDb)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return 0;
    const auto id = track->nextAutomationId++;
    track->automation.push_back({ id,
                                  cydaw::base::limit(0.0, transportHorizonSeconds, timeSeconds),
                                  cydaw::base::limit(-60.0f, 12.0f, valueDb) });
    publishTrackAutomation(*track);
    return id;
}

bool AudioTrackController::updateAutomationPoint(const std::size_t trackIndex,
                                                 const std::uint64_t id,
                                                 const double timeSeconds,
                                                 const float valueDb)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(track->automation.begin(), track->automation.end(), [id](const auto& point) {
        return point.id == id;
    });
    if (found == track->automation.end())
        return false;
    found->timeSeconds = cydaw::base::limit(0.0, transportHorizonSeconds, timeSeconds);
    found->valueDb = cydaw::base::limit(-60.0f, 12.0f, valueDb);
    publishTrackAutomation(*track);
    return true;
}

bool AudioTrackController::setAutomationPointCurve(
    const std::size_t trackIndex, const std::uint64_t id,
    const AutomationCurve curve, const float curveAmount)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    const auto found = std::find_if(
        track->automation.begin(), track->automation.end(),
        [id](const auto& point) { return point.id == id; });
    if (found == track->automation.end())
        return false;
    found->curve = curve;
    found->curveAmount = cydaw::base::limit(-1.0f, 1.0f, curveAmount);
    publishTrackAutomation(*track);
    return true;
}

bool AudioTrackController::removeAutomationPoint(const std::size_t trackIndex, const std::uint64_t id)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    const auto oldSize = track->automation.size();
    std::erase_if(track->automation, [id](const auto& point) { return point.id == id; });
    if (track->automation.size() == oldSize)
        return false;
    publishTrackAutomation(*track);
    return true;
}

void AudioTrackController::clearAutomation(const std::size_t trackIndex)
{
    if (auto* track = findTrack(trackIndex)) {
        track->automation.clear();
        publishTrackAutomation(*track);
    }
}

std::array<float, 4> AudioTrackController::trackInputLevels(const std::size_t trackIndex) const noexcept
{
    std::array<float, 4> levels {};
    if (const auto* track = findTrack(trackIndex)) {
        for (std::size_t bus = 0; bus < levels.size(); ++bus)
            levels[bus] = track->gainPanSource.inputLevel(bus);
        // The main input: what enters the track, its clips with it.
        levels[0] = std::max(levels[0], track->gainPanSource.soundInLevel());
    }
    return levels;
}

std::vector<AudioTrackController::AutomationPoint>
AudioTrackController::automationPoints(const std::size_t trackIndex) const
{
    if (const auto* track = findTrack(trackIndex))
        return track->automation;
    return {};
}

void AudioTrackController::replaceAutomationPoints(const std::size_t trackIndex, std::vector<AutomationPoint> points)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return;
    tidyLane(points, track->nextAutomationId, transportHorizonSeconds,
             [](AutomationPoint& point) { point.valueDb = cydaw::base::limit(-60.0f, 12.0f, point.valueDb); });
    track->automation = std::move(points);
    publishTrackAutomation(*track);
}

void AudioTrackController::replacePluginAutomationPoints(const std::size_t trackIndex, const std::size_t pluginIndex,
                                                         const std::uint32_t parameterIndex, cydaw::base::Text parameterName,
                                                         std::vector<PluginAutomationPoint> points)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr || pluginIndex >= track->gainPanSource.pluginCount())
        return;
    auto lane = std::find_if(track->pluginAutomation.begin(), track->pluginAutomation.end(),
                             [pluginIndex, parameterIndex](const auto& candidate) {
                                 return candidate.pluginIndex == pluginIndex && candidate.parameterIndex == parameterIndex;
                             });
    if (points.empty()) {
        if (lane != track->pluginAutomation.end())
            track->pluginAutomation.erase(lane);
        publishTrackPluginAutomation(*track);
        return;
    }
    if (lane == track->pluginAutomation.end()) {
        track->pluginAutomation.push_back({ pluginIndex, parameterIndex, std::move(parameterName), {} });
        lane = std::prev(track->pluginAutomation.end());
    } else if (parameterName.isNotEmpty()) {
        lane->parameterName = std::move(parameterName);
    }
    tidyLane(points, track->nextPluginAutomationId, transportHorizonSeconds,
             [](PluginAutomationPoint& point) { point.normalisedValue = cydaw::base::limit(0.0f, 1.0f, point.normalisedValue); });
    lane->points = std::move(points);
    publishTrackPluginAutomation(*track);
}

std::uint64_t AudioTrackController::addPluginAutomationPoint(
    const std::size_t trackIndex,
    const std::size_t pluginIndex,
    const std::uint32_t parameterIndex,
    cydaw::base::Text parameterName,
    const double timeSeconds,
    const float normalisedValue)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr || pluginIndex >= track->gainPanSource.pluginCount())
        return 0;

    auto lane = std::find_if(track->pluginAutomation.begin(),
                             track->pluginAutomation.end(),
                             [pluginIndex, parameterIndex](const auto& candidate) {
                                 return candidate.pluginIndex == pluginIndex
                                        && candidate.parameterIndex == parameterIndex;
                             });
    if (lane == track->pluginAutomation.end()) {
        track->pluginAutomation.push_back({ pluginIndex, parameterIndex,
                                            std::move(parameterName), {} });
        lane = std::prev(track->pluginAutomation.end());
    } else if (parameterName.isNotEmpty()) {
        lane->parameterName = std::move(parameterName);
    }

    const auto id = track->nextPluginAutomationId++;
    lane->points.push_back({ id,
                             cydaw::base::limit(0.0, transportHorizonSeconds, timeSeconds),
                             cydaw::base::limit(0.0f, 1.0f, normalisedValue) });
    publishTrackPluginAutomation(*track);
    return id;
}

bool AudioTrackController::updatePluginAutomationPoint(
    const std::size_t trackIndex,
    const std::size_t pluginIndex,
    const std::uint32_t parameterIndex,
    const std::uint64_t id,
    const double timeSeconds,
    const float normalisedValue)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    const auto lane = std::find_if(track->pluginAutomation.begin(),
                                   track->pluginAutomation.end(),
                                   [pluginIndex, parameterIndex](const auto& candidate) {
                                       return candidate.pluginIndex == pluginIndex
                                              && candidate.parameterIndex == parameterIndex;
                                   });
    if (lane == track->pluginAutomation.end())
        return false;
    const auto point = std::find_if(lane->points.begin(), lane->points.end(), [id](const auto& candidate) {
        return candidate.id == id;
    });
    if (point == lane->points.end())
        return false;
    point->timeSeconds = cydaw::base::limit(0.0, transportHorizonSeconds, timeSeconds);
    point->normalisedValue = cydaw::base::limit(0.0f, 1.0f, normalisedValue);
    publishTrackPluginAutomation(*track);
    return true;
}

bool AudioTrackController::setPluginAutomationPointCurve(
    const std::size_t trackIndex, const std::size_t pluginIndex,
    const std::uint32_t parameterIndex, const std::uint64_t id,
    const AutomationCurve curve, const float curveAmount)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    const auto lane = std::find_if(
        track->pluginAutomation.begin(), track->pluginAutomation.end(),
        [pluginIndex, parameterIndex](const auto& candidate) {
            return candidate.pluginIndex == pluginIndex
                   && candidate.parameterIndex == parameterIndex;
        });
    if (lane == track->pluginAutomation.end())
        return false;
    const auto point = std::find_if(
        lane->points.begin(), lane->points.end(),
        [id](const auto& candidate) { return candidate.id == id; });
    if (point == lane->points.end())
        return false;
    point->curve = curve;
    point->curveAmount = cydaw::base::limit(-1.0f, 1.0f, curveAmount);
    publishTrackPluginAutomation(*track);
    return true;
}

bool AudioTrackController::removePluginAutomationPoint(
    const std::size_t trackIndex,
    const std::size_t pluginIndex,
    const std::uint32_t parameterIndex,
    const std::uint64_t id)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    const auto lane = std::find_if(track->pluginAutomation.begin(),
                                   track->pluginAutomation.end(),
                                   [pluginIndex, parameterIndex](const auto& candidate) {
                                       return candidate.pluginIndex == pluginIndex
                                              && candidate.parameterIndex == parameterIndex;
                                   });
    if (lane == track->pluginAutomation.end())
        return false;
    const auto previousSize = lane->points.size();
    std::erase_if(lane->points, [id](const auto& point) { return point.id == id; });
    if (lane->points.size() == previousSize)
        return false;
    if (lane->points.empty())
        track->pluginAutomation.erase(lane);
    publishTrackPluginAutomation(*track);
    return true;
}

void AudioTrackController::clearPluginAutomation(const std::size_t trackIndex,
                                                  const std::size_t pluginIndex,
                                                  const std::uint32_t parameterIndex)
{
    if (auto* track = findTrack(trackIndex)) {
        std::erase_if(track->pluginAutomation, [pluginIndex, parameterIndex](const auto& lane) {
            return lane.pluginIndex == pluginIndex && lane.parameterIndex == parameterIndex;
        });
        publishTrackPluginAutomation(*track);
    }
}

std::vector<AudioTrackController::PluginAutomationPoint>
AudioTrackController::pluginAutomationPoints(const std::size_t trackIndex,
                                              const std::size_t pluginIndex,
                                              const std::uint32_t parameterIndex) const
{
    const auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return {};
    const auto lane = std::find_if(track->pluginAutomation.begin(),
                                   track->pluginAutomation.end(),
                                   [pluginIndex, parameterIndex](const auto& candidate) {
                                       return candidate.pluginIndex == pluginIndex
                                              && candidate.parameterIndex == parameterIndex;
                                   });
    return lane != track->pluginAutomation.end() ? lane->points
                                                  : std::vector<PluginAutomationPoint> {};
}

std::vector<AudioTrackController::PluginAutomationLane>
AudioTrackController::pluginAutomationLanes(const std::size_t trackIndex) const
{
    if (const auto* track = findTrack(trackIndex))
        return track->pluginAutomation;
    return {};
}

bool AudioTrackController::setLauncherClip(const std::size_t trackIndex,
                                           const int sceneIndex,
                                           cydaw::base::Text name,
                                           const double sourceOffsetSeconds,
                                           const double durationSeconds,
                                           const bool looping,
                                           const std::uint32_t colour,
                                           const cydaw::base::File& sourceFile,
                                           const bool keepMissingSource)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr || sceneIndex < 0 || sceneIndex >= maximumLauncherScenes)
        return false;
    // No file named: the track's own. One named and missing is never
    // replaced by another sound.
    const auto resolvedSource = sourceFile != cydaw::base::File {}
                                    ? sourceFile
                                    : track->file;
    const auto reader = openSource(resolvedSource);
    if (reader == nullptr && (!keepMissingSource || resolvedSource == cydaw::base::File {}))
        return false;
    const auto sourceLength = reader != nullptr
                                  ? static_cast<double>(reader->lengthInSamples) / reader->sampleRate
                                  : std::max(0.0, sourceOffsetSeconds) + std::max(0.001, durationSeconds);
    const auto minimumDuration = 1.0 / (reader != nullptr ? reader->sampleRate : 48'000.0);
    const auto offset = cydaw::base::limit(
        0.0, std::max(0.0, sourceLength - minimumDuration),
        sourceOffsetSeconds);
    const auto duration = cydaw::base::limit(
        minimumDuration,
        std::max(minimumDuration, sourceLength - offset), durationSeconds);
    auto clip = std::find_if(track->launcherClips.begin(), track->launcherClips.end(),
                             [sceneIndex](const auto& candidate) {
                                 return candidate.sceneIndex == sceneIndex;
                             });
    const auto previous = track->launcherClips;
    if (clip != track->launcherClips.end()
        && clip->sourceFile == resolvedSource && clip->usesEventTimeline) {
        clip->name = name.isNotEmpty() ? std::move(name) : clip->name;
        clip->looping = looping;
        clip->colour = colour;
        normaliseLauncherClipTimeline(*clip);
    } else {
        LauncherClip value;
        value.sceneIndex = sceneIndex;
        value.name = name.isNotEmpty()
                         ? std::move(name)
                         : "Scene " + cydaw::base::Text(sceneIndex + 1);
        value.sourceFile = resolvedSource;
        value.sourceOffsetSeconds = offset;
        value.durationSeconds = duration;
        value.looping = looping;
        value.colour = colour;
        value.playEndSeconds = duration;
        value.loopEndSeconds = duration;
        value.usesEventTimeline = true;
        value.events.push_back({
            nextAudioEventId_++, value.name, 0.0, offset,
            duration, duration, colour, resolvedSource, sourceLength });
        if (clip == track->launcherClips.end())
            track->launcherClips.push_back(std::move(value));
        else
            *clip = std::move(value);
    }
    std::sort(track->launcherClips.begin(), track->launcherClips.end(),
              [](const auto& first, const auto& second) {
                  return first.sceneIndex < second.sceneIndex;
              });
    if (const auto result = rebuildLauncherPlans(*track); result.failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return false;
    }
    return true;
}

bool AudioTrackController::createEmptyLauncherClip(
    const std::size_t trackIndex, const int sceneIndex, cydaw::base::Text name,
    const double durationSeconds, const std::uint32_t colour)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr || sceneIndex < 0
        || sceneIndex >= maximumLauncherScenes)
        return false;
    auto clip = std::find_if(track->launcherClips.begin(),
                             track->launcherClips.end(),
                             [sceneIndex](const auto& value) {
                                 return value.sceneIndex == sceneIndex;
                             });
    if (clip != track->launcherClips.end())
        return false;
    const auto previous = track->launcherClips;
    LauncherClip value;
    value.sceneIndex = sceneIndex;
    value.name = name.isNotEmpty() ? std::move(name)
                                   : "Clip " + cydaw::base::Text(sceneIndex + 1);
    value.durationSeconds = cydaw::base::limit(0.001, 86'400.0,
                                         durationSeconds);
    value.playEndSeconds = value.durationSeconds;
    value.loopEndSeconds = value.durationSeconds;
    value.looping = true;
    value.colour = colour;
    value.usesEventTimeline = true;
    track->launcherClips.push_back(std::move(value));
    std::sort(track->launcherClips.begin(), track->launcherClips.end(),
              [](const auto& first, const auto& second) {
                  return first.sceneIndex < second.sceneIndex;
              });
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return false;
    }
    return true;
}

std::optional<AudioTrackController::LauncherClip>
AudioTrackController::launcherClip(const std::size_t trackIndex,
                                   const int sceneIndex) const
{
    const auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return std::nullopt;
    const auto clip = std::find_if(track->launcherClips.begin(),
                                   track->launcherClips.end(),
                                   [sceneIndex](const auto& value) {
                                       return value.sceneIndex == sceneIndex;
                                   });
    if (clip == track->launcherClips.end())
        return std::nullopt;
    auto result = *clip;
    normaliseLauncherClipTimeline(result);
    return result;
}

bool AudioTrackController::setLauncherClipTimelineBounds(
    const std::size_t trackIndex, const int sceneIndex,
    const double durationSeconds, const double playStartSeconds,
    const double playEndSeconds, const double loopStartSeconds,
    const double loopEndSeconds, const bool looping)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(track->launcherClips.begin(),
                             track->launcherClips.end(),
                             [sceneIndex](const auto& value) {
                                 return value.sceneIndex == sceneIndex;
                             });
    if (clip == track->launcherClips.end())
        return false;
    const auto previous = track->launcherClips;
    clip->durationSeconds = durationSeconds;
    clip->playStartSeconds = playStartSeconds;
    clip->playEndSeconds = playEndSeconds;
    clip->loopStartSeconds = loopStartSeconds;
    clip->loopEndSeconds = loopEndSeconds;
    clip->looping = looping;
    normaliseLauncherClipTimeline(*clip);
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return false;
    }
    return true;
}

cydaw::base::Result AudioTrackController::addLauncherClipEventFromFile(
    const std::size_t trackIndex, const int sceneIndex,
    const cydaw::base::File& sourceFile, const double localStartSeconds,
    std::uint64_t* const newEventId)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.exportNoTrack"));
    auto clip = std::find_if(track->launcherClips.begin(),
                             track->launcherClips.end(),
                             [sceneIndex](const auto& value) {
                                 return value.sceneIndex == sceneIndex;
                             });
    if (clip == track->launcherClips.end())
        return cydaw::base::Result::fail("Launcher clip not found");
    auto reader = std::unique_ptr<cydaw::audio::AudioFormatReader>(
        formatManager_.createReaderFor(sourceFile));
    if (reader == nullptr || reader->sampleRate <= 0.0
        || reader->lengthInSamples <= 0)
        return cydaw::base::Result::fail(
            tr("error.openAudio", "file", sourceFile.getFileName()));
    const auto sourceLength = static_cast<double>(reader->lengthInSamples)
                              / reader->sampleRate;
    const auto previous = track->launcherClips;
    materialiseLegacyLauncherEvent(*clip);
    for (auto& event : clip->events)
        if (event.id == 0)
            event.id = nextAudioEventId_++;
    const auto eventId = nextAudioEventId_++;
    const auto start = std::max(0.0, localStartSeconds);
    clip->events.push_back({ eventId,
                             sourceFile.getFileNameWithoutExtension(),
                             start, 0.0, sourceLength, sourceLength,
                             0xff53d0c2, sourceFile, sourceLength });
    const auto oldDuration = clip->durationSeconds;
    clip->durationSeconds = std::max(oldDuration, start + sourceLength);
    if (clip->playEndSeconds >= oldDuration - 0.001)
        clip->playEndSeconds = clip->durationSeconds;
    if (clip->loopEndSeconds >= oldDuration - 0.001)
        clip->loopEndSeconds = clip->durationSeconds;
    normaliseLauncherClipTimeline(*clip);
    if (const auto result = rebuildLauncherPlans(*track); result.failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return result;
    }
    if (newEventId != nullptr)
        *newEventId = eventId;
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::replaceLauncherClipEvents(
    const std::size_t trackIndex, const int sceneIndex,
    std::vector<AudioEvent> events)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return cydaw::base::Result::fail(tr("error.exportNoTrack"));
    auto clip = std::find_if(track->launcherClips.begin(),
                             track->launcherClips.end(),
                             [sceneIndex](const auto& value) {
                                 return value.sceneIndex == sceneIndex;
                             });
    if (clip == track->launcherClips.end())
        return cydaw::base::Result::fail("Launcher clip not found");
    for (auto& event : events) {
        // A sound whose file is missing keeps its place and its path.
        const auto reader = openSource(event.sourceFile);
        event.sourceLengthSeconds
            = reader != nullptr ? static_cast<double>(reader->lengthInSamples) / reader->sampleRate
                                : std::max(event.sourceLengthSeconds,
                                           std::max(0.0, event.sourceOffsetSeconds) + event.sourceDurationSeconds);
        if (event.id == 0)
            event.id = nextAudioEventId_++;
        else
            nextAudioEventId_ = std::max(nextAudioEventId_, event.id + 1);
        for (auto& marker : event.stretchMarkers) {
            if (marker.id == 0)
                marker.id = nextStretchMarkerId_++;
            else
                nextStretchMarkerId_ = std::max(nextStretchMarkerId_,
                                                marker.id + 1);
        }
    }
    const auto previous = track->launcherClips;
    clip->events = std::move(events);
    clip->usesEventTimeline = true;
    normaliseLauncherClipTimeline(*clip);
    if (const auto result = rebuildLauncherPlans(*track); result.failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return result;
    }
    return cydaw::base::Result::ok();
}

bool AudioTrackController::updateLauncherClipEvent(
    const std::size_t trackIndex, const int sceneIndex,
    const std::uint64_t eventId, const double localStartSeconds,
    const double sourceOffsetSeconds, const double durationSeconds,
    const double sourceDurationSeconds, const double fadeInSeconds,
    const double fadeOutSeconds)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(track->launcherClips.begin(),
                             track->launcherClips.end(),
                             [sceneIndex](const auto& value) {
                                 return value.sceneIndex == sceneIndex;
                             });
    if (clip == track->launcherClips.end())
        return false;
    const auto previous = track->launcherClips;
    materialiseLegacyLauncherEvent(*clip);
    for (auto& value : clip->events)
        if (value.id == 0)
            value.id = eventId == std::numeric_limits<std::uint64_t>::max()
                           ? eventId
                           : nextAudioEventId_++;
    auto event = std::find_if(clip->events.begin(), clip->events.end(),
                              [eventId](const auto& value) {
                                  return value.id == eventId;
                              });
    if (event == clip->events.end() && clip->events.size() == 1
        && clip->events.front().id == 0) {
        clip->events.front().id = eventId;
        event = clip->events.begin();
    }
    if (event == clip->events.end())
        return false;
    const auto before = *event;
    event->startSeconds = std::max(0.0, localStartSeconds);
    event->sourceOffsetSeconds = std::max(0.0, sourceOffsetSeconds);
    event->durationSeconds = cydaw::base::limit(0.001, 86'400.0,
                                         durationSeconds);
    event->sourceDurationSeconds = cydaw::base::limit(
        0.001, 86'400.0, sourceDurationSeconds);
    clip_window::keepUnderEdges(*event, before);
    if (fadeInSeconds >= 0.0)
        event->fadeInSeconds = cydaw::base::limit(
            0.0, event->durationSeconds, fadeInSeconds);
    if (fadeOutSeconds >= 0.0)
        event->fadeOutSeconds = cydaw::base::limit(
            0.0, event->durationSeconds, fadeOutSeconds);
    std::erase_if(event->stretchMarkers, [event](const auto& marker) {
        return marker.sourceSeconds <= event->sourceOffsetSeconds + 0.0005
               || marker.sourceSeconds >= event->sourceOffsetSeconds
                                              + event->sourceDurationSeconds
                                              - 0.0005
               || marker.timelineSeconds <= 0.0005
               || marker.timelineSeconds
                      >= event->durationSeconds - 0.0005;
    });
    const auto oldDuration = clip->durationSeconds;
    clip->durationSeconds = std::max(
        oldDuration, event->startSeconds + event->durationSeconds);
    if (clip->playEndSeconds >= oldDuration - 0.001)
        clip->playEndSeconds = clip->durationSeconds;
    if (clip->loopEndSeconds >= oldDuration - 0.001)
        clip->loopEndSeconds = clip->durationSeconds;
    normaliseLauncherClipTimeline(*clip);
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return false;
    }
    return true;
}

bool AudioTrackController::setLauncherClipEventProperties(
    const std::size_t trackIndex, const int sceneIndex,
    const std::uint64_t eventId, const float gainDb,
    const double sourceTempoBpm, const StretchMode mode)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(track->launcherClips.begin(),
                             track->launcherClips.end(),
                             [sceneIndex](const auto& value) {
                                 return value.sceneIndex == sceneIndex;
                             });
    if (clip == track->launcherClips.end())
        return false;
    const auto previous = track->launcherClips;
    materialiseLegacyLauncherEvent(*clip);
    auto event = std::find_if(clip->events.begin(), clip->events.end(),
                              [eventId](const auto& value) {
                                  return value.id == eventId;
                              });
    if (event == clip->events.end() && clip->events.size() == 1
        && clip->events.front().id == 0) {
        clip->events.front().id = eventId;
        event = clip->events.begin();
    }
    if (event == clip->events.end())
        return false;
    event->gainDb = cydaw::base::limit(-60.0f, 24.0f, gainDb);
    event->sourceTempoBpm = cydaw::base::limit(0.0, 400.0, sourceTempoBpm);
    event->stretchMode = mode;
    if (mode == StretchMode::raw) {
        // Never stretched: as long as its part of the file, no stretch
        // point left.
        event->durationSeconds = std::max(0.001, event->sourceDurationSeconds);
        event->stretchMarkers.clear();
        event->fadeInSeconds = std::min(event->fadeInSeconds, event->durationSeconds * 0.5);
        event->fadeOutSeconds = std::min(event->fadeOutSeconds, event->durationSeconds * 0.5);
    }
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return false;
    }
    return true;
}

std::uint64_t AudioTrackController::addLauncherClipAutomationPoint(
    const std::size_t trackIndex, const int sceneIndex,
    const double timeSeconds, const float valueDb)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return 0;
    const auto clip = std::find_if(
        track->launcherClips.begin(), track->launcherClips.end(),
        [sceneIndex](const auto& value) {
            return value.sceneIndex == sceneIndex;
        });
    if (clip == track->launcherClips.end())
        return 0;
    const auto previous = track->launcherClips;
    const auto id = nextClipAutomationPointId_++;
    clip->automation.push_back(
        { id, cydaw::base::limit(0.0, clip->durationSeconds, timeSeconds),
          cydaw::base::limit(-60.0f, 12.0f, valueDb) });
    std::sort(clip->automation.begin(), clip->automation.end(),
              [](const auto& left, const auto& right) {
                  return left.timeSeconds < right.timeSeconds;
              });
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return 0;
    }
    return id;
}

bool AudioTrackController::updateLauncherClipAutomationPoint(
    const std::size_t trackIndex, const int sceneIndex,
    const std::uint64_t id, const double timeSeconds, const float valueDb)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    const auto clip = std::find_if(
        track->launcherClips.begin(), track->launcherClips.end(),
        [sceneIndex](const auto& value) {
            return value.sceneIndex == sceneIndex;
        });
    if (clip == track->launcherClips.end())
        return false;
    const auto point = std::find_if(
        clip->automation.begin(), clip->automation.end(),
        [id](const auto& value) { return value.id == id; });
    if (point == clip->automation.end())
        return false;
    const auto previous = track->launcherClips;
    point->timeSeconds = cydaw::base::limit(0.0, clip->durationSeconds,
                                      timeSeconds);
    point->valueDb = cydaw::base::limit(-60.0f, 12.0f, valueDb);
    std::sort(clip->automation.begin(), clip->automation.end(),
              [](const auto& left, const auto& right) {
                  return left.timeSeconds < right.timeSeconds;
              });
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return false;
    }
    return true;
}

bool AudioTrackController::setLauncherClipAutomationPointCurve(
    const std::size_t trackIndex, const int sceneIndex,
    const std::uint64_t id, const AutomationCurve curve,
    const float curveAmount)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    const auto clip = std::find_if(
        track->launcherClips.begin(), track->launcherClips.end(),
        [sceneIndex](const auto& value) {
            return value.sceneIndex == sceneIndex;
        });
    if (clip == track->launcherClips.end())
        return false;
    const auto point = std::find_if(
        clip->automation.begin(), clip->automation.end(),
        [id](const auto& value) { return value.id == id; });
    if (point == clip->automation.end())
        return false;
    const auto previous = track->launcherClips;
    point->curve = curve;
    point->curveAmount = cydaw::base::limit(-1.0f, 1.0f, curveAmount);
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return false;
    }
    return true;
}

bool AudioTrackController::removeLauncherClipAutomationPoint(
    const std::size_t trackIndex, const int sceneIndex,
    const std::uint64_t id)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    const auto clip = std::find_if(
        track->launcherClips.begin(), track->launcherClips.end(),
        [sceneIndex](const auto& value) {
            return value.sceneIndex == sceneIndex;
        });
    if (clip == track->launcherClips.end())
        return false;
    const auto previous = track->launcherClips;
    const auto previousSize = clip->automation.size();
    std::erase_if(clip->automation, [id](const auto& point) {
        return point.id == id;
    });
    if (clip->automation.size() == previousSize)
        return false;
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return false;
    }
    return true;
}

std::vector<AudioTrackController::AutomationPoint>
AudioTrackController::launcherClipAutomationPoints(
    const std::size_t trackIndex, const int sceneIndex) const
{
    const auto clip = launcherClip(trackIndex, sceneIndex);
    return clip.has_value() ? clip->automation
                            : std::vector<AutomationPoint> {};
}

std::uint64_t AudioTrackController::splitLauncherClipEvent(
    const std::size_t trackIndex, const int sceneIndex,
    const std::uint64_t eventId, const double localTimelineSeconds)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return 0;
    auto clip = std::find_if(track->launcherClips.begin(),
                             track->launcherClips.end(),
                             [sceneIndex](const auto& value) {
                                 return value.sceneIndex == sceneIndex;
                             });
    if (clip == track->launcherClips.end())
        return 0;
    const auto previous = track->launcherClips;
    materialiseLegacyLauncherEvent(*clip);
    for (auto& value : clip->events)
        if (value.id == 0)
            value.id = nextAudioEventId_++;
    auto event = std::find_if(clip->events.begin(), clip->events.end(),
                              [eventId](const auto& value) {
                                  return value.id == eventId;
                              });
    if (event == clip->events.end())
        return 0;
    const auto split = localTimelineSeconds - event->startSeconds;
    if (split <= 0.001 || split >= event->durationSeconds - 0.001)
        return 0;
    AudioClip mapping;
    mapping.durationSeconds = event->durationSeconds;
    mapping.sourceOffsetSeconds = event->sourceOffsetSeconds;
    mapping.sourceDurationSeconds = event->sourceDurationSeconds;
    mapping.stretchMarkers = event->stretchMarkers;
    const auto splitSource = sourceTimeForClipTimeline(mapping, split);
    auto right = *event;
    right.id = nextAudioEventId_++;
    const auto rightId = right.id;
    right.startSeconds = event->startSeconds + split;
    right.sourceOffsetSeconds = splitSource;
    right.durationSeconds = event->durationSeconds - split;
    right.sourceDurationSeconds = event->sourceOffsetSeconds
                                  + event->sourceDurationSeconds
                                  - splitSource;
    right.fadeInSeconds = 0.0;
    right.stretchMarkers = stretchMarkersForSlice(
        mapping, split, right.durationSeconds);
    for (auto& [name, points] : right.lanes)
        points = clip_window::pointsBetween(std::move(points), split, event->durationSeconds);
    for (auto& [name, points] : event->lanes)
        points = clip_window::pointsBetween(std::move(points), 0.0, split);
    event->durationSeconds = split;
    event->sourceDurationSeconds = splitSource
                                   - event->sourceOffsetSeconds;
    event->fadeOutSeconds = 0.0;
    event->stretchMarkers = stretchMarkersForSlice(mapping, 0.0, split);
    clip->events.push_back(std::move(right));
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return 0;
    }
    return rightId;
}

bool AudioTrackController::removeLauncherClipEvent(
    const std::size_t trackIndex, const int sceneIndex,
    const std::uint64_t eventId)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(track->launcherClips.begin(),
                             track->launcherClips.end(),
                             [sceneIndex](const auto& value) {
                                 return value.sceneIndex == sceneIndex;
                             });
    if (clip == track->launcherClips.end())
        return false;
    const auto previous = track->launcherClips;
    materialiseLegacyLauncherEvent(*clip);
    for (auto& value : clip->events)
        if (value.id == 0)
            value.id = nextAudioEventId_++;
    const auto oldSize = clip->events.size();
    std::erase_if(clip->events, [eventId](const auto& value) {
        return value.id == eventId;
    });
    if (clip->events.size() == oldSize)
        return false;
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return false;
    }
    return true;
}

std::uint64_t AudioTrackController::addLauncherClipEventStretchMarker(
    const std::size_t trackIndex, const int sceneIndex,
    const std::uint64_t eventId, const double sourceSeconds,
    const double localTimelineSeconds)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return 0;
    auto clip = std::find_if(track->launcherClips.begin(),
                             track->launcherClips.end(),
                             [sceneIndex](const auto& value) {
                                 return value.sceneIndex == sceneIndex;
                             });
    if (clip == track->launcherClips.end())
        return 0;
    const auto previous = track->launcherClips;
    materialiseLegacyLauncherEvent(*clip);
    for (auto& value : clip->events)
        if (value.id == 0)
            value.id = nextAudioEventId_++;
    auto event = std::find_if(clip->events.begin(), clip->events.end(),
                              [eventId](const auto& value) {
                                  return value.id == eventId;
                              });
    if (event == clip->events.end()
        || event->durationSeconds <= 0.002
        || event->sourceDurationSeconds <= 0.002)
        return 0;
    const auto markerId = nextStretchMarkerId_++;
    event->stretchMarkers.push_back({
        markerId,
        cydaw::base::limit(event->sourceOffsetSeconds + 0.001,
                     event->sourceOffsetSeconds
                         + event->sourceDurationSeconds - 0.001,
                     sourceSeconds),
        cydaw::base::limit(0.001, event->durationSeconds - 0.001,
                     localTimelineSeconds) });
    std::sort(event->stretchMarkers.begin(), event->stretchMarkers.end(),
              [](const auto& left, const auto& right) {
                  return left.sourceSeconds < right.sourceSeconds;
              });
    auto previousTimeline = 0.0;
    for (const auto& marker : event->stretchMarkers) {
        if (marker.timelineSeconds <= previousTimeline + 0.0005) {
            track->launcherClips = previous;
            return 0;
        }
        previousTimeline = marker.timelineSeconds;
    }
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return 0;
    }
    return markerId;
}

bool AudioTrackController::updateLauncherClipEventStretchMarker(
    const std::size_t trackIndex, const int sceneIndex,
    const std::uint64_t eventId, const std::uint64_t markerId,
    const double localTimelineSeconds)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(track->launcherClips.begin(),
                             track->launcherClips.end(),
                             [sceneIndex](const auto& value) {
                                 return value.sceneIndex == sceneIndex;
                             });
    if (clip == track->launcherClips.end())
        return false;
    const auto previous = track->launcherClips;
    materialiseLegacyLauncherEvent(*clip);
    auto event = std::find_if(clip->events.begin(), clip->events.end(),
                              [eventId](const auto& value) {
                                  return value.id == eventId;
                              });
    if (event == clip->events.end())
        return false;
    auto marker = std::find_if(event->stretchMarkers.begin(),
                               event->stretchMarkers.end(),
                               [markerId](const auto& value) {
                                   return value.id == markerId;
                               });
    if (marker == event->stretchMarkers.end())
        return false;
    const auto index = static_cast<std::size_t>(
        std::distance(event->stretchMarkers.begin(), marker));
    const auto minimum = index == 0
                             ? 0.001
                             : event->stretchMarkers[index - 1]
                                       .timelineSeconds + 0.001;
    const auto maximum = index + 1 == event->stretchMarkers.size()
                             ? event->durationSeconds - 0.001
                             : event->stretchMarkers[index + 1]
                                       .timelineSeconds - 0.001;
    if (maximum <= minimum)
        return false;
    marker->timelineSeconds = cydaw::base::limit(
        minimum, maximum, localTimelineSeconds);
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return false;
    }
    return true;
}

bool AudioTrackController::removeLauncherClipEventStretchMarker(
    const std::size_t trackIndex, const int sceneIndex,
    const std::uint64_t eventId, const std::uint64_t markerId)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(track->launcherClips.begin(),
                             track->launcherClips.end(),
                             [sceneIndex](const auto& value) {
                                 return value.sceneIndex == sceneIndex;
                             });
    if (clip == track->launcherClips.end())
        return false;
    const auto previous = track->launcherClips;
    materialiseLegacyLauncherEvent(*clip);
    auto event = std::find_if(clip->events.begin(), clip->events.end(),
                              [eventId](const auto& value) {
                                  return value.id == eventId;
                              });
    if (event == clip->events.end())
        return false;
    const auto oldSize = event->stretchMarkers.size();
    std::erase_if(event->stretchMarkers, [markerId](const auto& value) {
        return value.id == markerId;
    });
    if (event->stretchMarkers.size() == oldSize)
        return false;
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return false;
    }
    return true;
}

bool AudioTrackController::clearLauncherClip(const std::size_t trackIndex,
                                             const int sceneIndex)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    const auto previousSize = track->launcherClips.size();
    std::erase_if(track->launcherClips, [sceneIndex](const auto& clip) {
        return clip.sceneIndex == sceneIndex;
    });
    if (track->launcherClips.size() == previousSize)
        return false;
    if (track->clipSource->activeLauncherScene() == sceneIndex
        || track->clipSource->pendingLauncherScene() == sceneIndex)
        (void) stopLauncherTrack(trackIndex, false);
    return rebuildLauncherPlans(*track).wasOk();
}

bool AudioTrackController::setLauncherClipLanes(
    const std::size_t trackIndex, const int sceneIndex,
    std::map<cydaw::base::Text, std::vector<AutomationPoint>> lanes)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    auto clip = std::find_if(track->launcherClips.begin(), track->launcherClips.end(),
                             [sceneIndex](const auto& value) { return value.sceneIndex == sceneIndex; });
    if (clip == track->launcherClips.end())
        return false;
    for (auto& [name, points] : lanes)
        std::sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.timeSeconds < b.timeSeconds; });
    std::erase_if(lanes, [](const auto& lane) { return lane.second.empty(); });
    clip->lanes = std::move(lanes);
    return true;
}

bool AudioTrackController::restoreLauncherClip(const std::size_t trackIndex,
                                               const LauncherClip& clip)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr || clip.sceneIndex < 0
        || clip.sceneIndex >= maximumLauncherScenes)
        return false;
    const auto previous = track->launcherClips;
    auto slot = std::find_if(track->launcherClips.begin(),
                             track->launcherClips.end(),
                             [&clip](const auto& candidate) {
                                 return candidate.sceneIndex == clip.sceneIndex;
                             });
    if (slot == track->launcherClips.end())
        slot = track->launcherClips.insert(track->launcherClips.end(), clip);
    else
        *slot = clip;
    for (const auto& event : slot->events) {
        nextAudioEventId_ = std::max(nextAudioEventId_, event.id + 1);
        for (const auto& marker : event.stretchMarkers)
            nextStretchMarkerId_ = std::max(nextStretchMarkerId_, marker.id + 1);
    }
    normaliseLauncherClipTimeline(*slot);
    if (rebuildLauncherPlans(*track).failed()) {
        track->launcherClips = previous;
        (void) rebuildLauncherPlans(*track);
        return false;
    }
    return true;
}

bool AudioTrackController::transferLauncherClip(
    const std::size_t sourceTrackIndex, const int sourceSceneIndex,
    const std::size_t targetTrackIndex, const int targetSceneIndex,
    const bool copy)
{
    auto* sourceTrack = findTrack(sourceTrackIndex);
    auto* targetTrack = findTrack(targetTrackIndex);
    if (sourceSceneIndex < 0 || sourceSceneIndex >= maximumLauncherScenes
        || targetSceneIndex < 0 || targetSceneIndex >= maximumLauncherScenes
        || sourceTrack == nullptr || targetTrack == nullptr
        || (sourceTrackIndex == targetTrackIndex
            && sourceSceneIndex == targetSceneIndex))
        return false;
    const auto source = std::find_if(
        sourceTrack->launcherClips.begin(), sourceTrack->launcherClips.end(),
        [sourceSceneIndex](const auto& clip) {
            return clip.sceneIndex == sourceSceneIndex;
        });
    if (source == sourceTrack->launcherClips.end())
        return false;
    auto value = *source;
    value.sceneIndex = targetSceneIndex;
    if (copy)
        for (auto& event : value.events) {
            event.id = nextAudioEventId_++;
            for (auto& marker : event.stretchMarkers)
                marker.id = nextStretchMarkerId_++;
        }
    const auto sourcePrevious = sourceTrack->launcherClips;
    const auto targetPrevious = targetTrack->launcherClips;
    std::erase_if(targetTrack->launcherClips,
                  [targetSceneIndex](const auto& clip) {
                      return clip.sceneIndex == targetSceneIndex;
                  });
    targetTrack->launcherClips.push_back(std::move(value));
    if (!copy)
        std::erase_if(sourceTrack->launcherClips,
                      [sourceSceneIndex](const auto& clip) {
                          return clip.sceneIndex == sourceSceneIndex;
                      });
    const auto sortClips = [](auto& clips) {
        std::sort(clips.begin(), clips.end(),
                  [](const auto& first, const auto& second) {
                      return first.sceneIndex < second.sceneIndex;
                  });
    };
    sortClips(targetTrack->launcherClips);
    if (sourceTrack != targetTrack)
        sortClips(sourceTrack->launcherClips);
    const auto targetResult = rebuildLauncherPlans(*targetTrack);
    const auto sourceResult = sourceTrack == targetTrack
                                  ? cydaw::base::Result::ok()
                                  : rebuildLauncherPlans(*sourceTrack);
    if (targetResult.failed() || sourceResult.failed()) {
        sourceTrack->launcherClips = sourcePrevious;
        targetTrack->launcherClips = targetPrevious;
        (void) rebuildLauncherPlans(*sourceTrack);
        if (sourceTrack != targetTrack)
            (void) rebuildLauncherPlans(*targetTrack);
        return false;
    }
    return true;
}

std::vector<AudioTrackController::LauncherClip>
AudioTrackController::launcherClips(const std::size_t trackIndex) const
{
    if (const auto* track = findTrack(trackIndex)) {
        auto clips = track->launcherClips;
        for (auto& clip : clips)
            normaliseLauncherClipTimeline(clip);
        return clips;
    }
    return {};
}

bool AudioTrackController::launchClip(const std::size_t trackIndex,
                                       const int sceneIndex)
{
    const auto* track = findTrack(trackIndex);
    if (track == nullptr
        || std::none_of(track->launcherClips.begin(),
                        track->launcherClips.end(),
                        [sceneIndex](const auto& clip) {
                            return clip.sceneIndex == sceneIndex;
                        }))
        return false;

    setArrangementPlaybackEnabled(false);
    if (!masterOutput_.plays())
        play();
    const Launching together(*this);
    return scheduleLauncherClip(trackIndex, sceneIndex, launchDue());
}

bool AudioTrackController::restartLauncherClips(const std::vector<ClipToRestart>& clips)
{
    if (clips.empty())
        return false;
    setArrangementPlaybackEnabled(false);
    std::vector<std::function<bool()>> ready;
    for (const auto& clip : clips)
        if (const auto launched = clip.midi ? std::nullopt : launcherClip(clip.trackIndex, clip.sceneIndex))
            ready.push_back(tracks_[clip.trackIndex]->clipSource->aboutToLaunch(clip.sceneIndex, launched->playStartSeconds));
    await(ready, 150);
    // With the transport's first frame, all of them.
    const cydaw::audio::TransportGate::Together together(gate_);
    if (!masterOutput_.plays())
        play();
    const auto now = masterOutput_.place().clock;
    auto restarted = false;
    for (const auto& clip : clips) {
        if (clip.midi) {
            auto* track = findMidiTrack(clip.midiTrackId);
            const auto* midiClip = track != nullptr ? findMidiClip(*track, clip.midiClipId) : nullptr;
            if (midiClip == nullptr)
                continue;
            launchMidiClip(*track, *midiClip, clip.sceneIndex, now);
            restarted = true;
        } else if (const auto launched = launcherClip(clip.trackIndex, clip.sceneIndex)) {
            restarted = scheduleLauncherClip(clip.trackIndex, clip.sceneIndex, now, launched->playStartSeconds)
                        || restarted;
        }
    }
    return restarted;
}

bool AudioTrackController::stopLauncherTrack(
    const std::size_t trackIndex, const bool quantized)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr)
        return false;
    auto& source = *track->clipSource;
    if (source.activeLauncherScene() < 0 && source.pendingLauncherScene() < 0)
        return true;
    const Launching together(*this);
    if (!masterOutput_.plays())
        source.clearLauncherClip();
    else
        source.scheduleLauncherStop(quantized ? launchDue() : -1);
    return true;
}

void AudioTrackController::beginArrangementBatch() noexcept
{
    ++arrangementBatchDepth_;
}

cydaw::base::Result AudioTrackController::endArrangementBatch()
{
    if (arrangementBatchDepth_ == 0 || --arrangementBatchDepth_ > 0)
        return cydaw::base::Result::ok();
    auto result = cydaw::base::Result::ok();
    const auto keepFirst = [&result](const cydaw::base::Result& rebuilt) {
        if (result.wasOk() && rebuilt.failed())
            result = rebuilt;
    };
    for (auto& track : tracks_) {
        if (std::exchange(track->arrangementPlanPending, false))
            keepFirst(rebuildArrangementPlan(*track));
        if (std::exchange(track->launcherPlansPending, false))
            keepFirst(rebuildLauncherPlans(*track));
    }
    refreshTransportRanges();
    return result;
}

void AudioTrackController::stopLauncher()
{
    const Launching together(*this);
    for (std::size_t index = 0; index < tracks_.size(); ++index)
        (void) stopLauncherTrack(index, false);
    for (auto& track : midiTracks_)
        if (track->launched.scene != -1 || track->current().scene >= 0)
            (void) stopMidiClipPreview(track->id, false);
}

int AudioTrackController::activeLauncherScene(const std::size_t trackIndex) const noexcept
{
    if (const auto* track = findTrack(trackIndex))
        return track->clipSource->activeLauncherScene();
    return -1;
}

int AudioTrackController::pendingLauncherScene(const std::size_t trackIndex) const noexcept
{
    if (const auto* track = findTrack(trackIndex))
        return track->clipSource->pendingLauncherScene();
    return -1;
}

float AudioTrackController::launcherClipProgress(
    const std::size_t trackIndex) const noexcept
{
    if (const auto* track = findTrack(trackIndex))
        return track->clipSource->launcherProgress();
    return 0.0f;
}

double AudioTrackController::launcherClipPositionSeconds(
    const std::size_t trackIndex) const noexcept
{
    if (const auto* track = findTrack(trackIndex))
        return track->clipSource->launcherPositionSeconds();
    return 0.0;
}

void AudioTrackController::setLaunchQuantization(
    const LaunchQuantization quantization) noexcept
{
    launchQuantization_ = static_cast<LaunchQuantization>(cydaw::base::limit(
        static_cast<int>(LaunchQuantization::none),
        static_cast<int>(LaunchQuantization::oneBar),
        static_cast<int>(quantization)));
}

AudioTrackController::LaunchQuantization
AudioTrackController::launchQuantization() const noexcept
{
    return launchQuantization_;
}

std::int64_t AudioTrackController::launchDue() const noexcept
{
    if (launchingDue_)
        return *launchingDue_;
    if (!masterOutput_.plays() || launchQuantization_ == LaunchQuantization::none)
        return -1;
    const auto now = masterOutput_.place();
    const auto beat = beatAtTime(now.song);
    const auto measure = tempoMap().measureAt(beat);
    const auto interval = launchQuantization_ == LaunchQuantization::oneBar ? measure.end - measure.start
        : launchQuantization_ == LaunchQuantization::oneBeat ? 1.0
        : launchQuantization_ == LaunchQuantization::halfBeat ? 0.5 : 0.25;
    const auto target = measure.start + std::ceil((beat - measure.start) / interval - 1.0e-7) * interval;
    return now.clock + std::max<std::int64_t>(0, std::llround((timeAtBeat(std::min(target, measure.end)) - now.song) * now.rate));
}

double AudioTrackController::nextLaunchSeconds() const noexcept
{
    const auto due = launchDue();
    const auto now = masterOutput_.place();
    return static_cast<double>(due < 0 ? now.clock : due) / now.rate;
}

bool AudioTrackController::scheduleLauncherClip(const std::size_t trackIndex,
                                                const int sceneIndex,
                                                const std::int64_t dueFrame,
                                                const double localStartSeconds)
{
    auto* track = findTrack(trackIndex);
    if (track == nullptr
        || std::ranges::none_of(track->launcherClips, [sceneIndex](const auto& clip) { return clip.sceneIndex == sceneIndex; }))
        return false;
    if (!track->transportSource.isPlaying()) {
        track->transportSource.join();
        track->transportSource.start();
    }
    track->clipSource->scheduleLauncherClip(sceneIndex, dueFrame, localStartSeconds);
    return true;
}

// ---- The transport ----------------------------------------------------------------------

bool AudioTrackController::arrangementPlays() const noexcept
{
    return masterOutput_.plays() && arrangementPlaybackEnabled_.load(std::memory_order_acquire);
}

void AudioTrackController::await(const std::vector<std::function<bool()>>& ready, const int milliseconds)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (std::ranges::any_of(ready, [](const auto& come) { return come && !come(); }) && std::chrono::steady_clock::now() < end)
        cydaw::base::Thread::sleep(1);
}

void AudioTrackController::readAheadOf(const double seconds, const int milliseconds)
{
    if (!arrangementPlaybackEnabled())
        return;
    std::vector<std::function<bool()>> ready;
    ready.reserve(tracks_.size());
    for (auto& track : tracks_)
        ready.push_back(track->clipSource->aboutToPlay(seconds));
    await(ready, milliseconds);
}

void AudioTrackController::joinSession(PlaybackTrack& track)
{
    if (!masterOutput_.plays())
        return;
    if (arrangementPlaybackEnabled())
        await({ track.clipSource->aboutToPlay(position()) }, 100);
    const cydaw::audio::TransportGate::Together together(gate_);
    track.transportSource.join();
    track.transportSource.start();
}

void AudioTrackController::play()
{
    refreshTransportRanges();
    auto from = position();
    if (looping_ && arrangementPlaybackEnabled() && from >= loopEndSeconds_)
        from = loopStartSeconds_;
    else if (from >= std::max(transportLength(), transportHorizonSeconds))
        from = 0.0;
    readAheadOf(from, 150);
    // Every track in the same block, from the same frame.
    const cydaw::audio::TransportGate::Together together(gate_);
    masterOutput_.seek(from);
    masterOutput_.play(true);
    for (auto& track : tracks_) {
        track->clipSource->clearLauncherClip();
        track->transportSource.setPosition(from);
        track->transportSource.start();
    }
    for (auto& track : midiTracks_)
        returnToArrangement(*track, from, arrangementPlaybackEnabled());
    NativeDspRuntime::setSessionPlaying(true);
    resetLatencyCompensation();
}

void AudioTrackController::stop()
{
    NativeDspRuntime::setSessionPlaying(false);
    const auto at = position();
    const cydaw::audio::TransportGate::Together together(gate_);
    masterOutput_.play(false);
    for (auto& track : tracks_) {
        track->transportSource.stop();
        track->clipSource->clearLauncherClip();
    }
    for (auto& track : midiTracks_)
        returnToArrangement(*track, at, false);
}

void AudioTrackController::setPosition(const double seconds)
{
    const auto to = cydaw::base::limit(0.0, std::max(transportLength(), transportHorizonSeconds),
                                       std::isfinite(seconds) ? seconds : 0.0);
    if (masterOutput_.plays())
        readAheadOf(to, 60);
    const cydaw::audio::TransportGate::Together together(gate_);
    masterOutput_.seek(to);
    for (auto& track : tracks_) {
        track->clipSource->clearLauncherClip();
        track->transportSource.setPosition(to);
    }
    for (auto& track : midiTracks_)
        returnToArrangement(*track, to, arrangementPlays());
    resetLatencyCompensation();
}

void AudioTrackController::setArrangementPlaybackEnabled(
    const bool enabled) noexcept
{
    if (arrangementPlaybackEnabled_.load(std::memory_order_acquire) == enabled)
        return;
    if (enabled && masterOutput_.plays()) {
        std::vector<std::function<bool()>> ready;
        for (auto& track : tracks_)
            ready.push_back(track->clipSource->aboutToPlay(position()));
        await(ready, 60);
    }
    const cydaw::audio::TransportGate::Together together(gate_);
    arrangementPlaybackEnabled_.store(enabled, std::memory_order_release);
    // The loop is the arrangement's: the launcher's clips have their own.
    gate_.setLoop(looping_ && enabled, loopStartSeconds_, loopEndSeconds_);
    for (auto& track : tracks_) {
        track->clipSource->setArrangementPlaybackEnabled(enabled);
        if (!enabled)
            continue;
        track->clipSource->clearLauncherClip();
        track->transportSource.join();
    }
    for (auto& track : midiTracks_)
        if (enabled || track->launched.scene < 0)
            returnToArrangement(*track, std::numeric_limits<double>::quiet_NaN(), arrangementPlays());
}

bool AudioTrackController::arrangementPlaybackEnabled() const noexcept
{
    return arrangementPlaybackEnabled_.load(std::memory_order_acquire);
}

void AudioTrackController::setLooping(const bool shouldLoop)
{
    looping_ = shouldLoop;
    refreshTransportRanges();
}

void AudioTrackController::setLoopRange(const double startSeconds,
                                        const double endSeconds)
{
    loopRangeExplicit_ = true;
    loopStartSeconds_ = std::max(0.0, startSeconds);
    loopEndSeconds_ = std::max(loopStartSeconds_ + 0.000001,
                               endSeconds);
    refreshTransportRanges();
}

void AudioTrackController::resetLoopRange()
{
    loopRangeExplicit_ = false;
    loopStartSeconds_ = 0.0;
    loopEndSeconds_ = 0.0;
    refreshTransportRanges();
}

double AudioTrackController::loopStart() const noexcept
{
    return loopStartSeconds_;
}

double AudioTrackController::loopEnd() const noexcept
{
    return loopEndSeconds_;
}

bool AudioTrackController::hasExplicitLoopRange() const noexcept
{
    return loopRangeExplicit_;
}

int AudioTrackController::chainsResting() const noexcept
{
    auto resting = 0;
    for (const auto& track : tracks_)
        resting += track->gainPanSource.nativeResting() ? 1 : 0;
    for (const auto& track : midiTracks_)
        resting += track->synth.effects.resting() ? 1 : 0;
    return resting;
}

void AudioTrackController::setParallelRendering(const bool on)
{
    mixerSource_.setHelpers(on ? cydaw::realtime::RenderCrew::fitting() : 0);
}

int AudioTrackController::recordingLatencySamples(const bool audio)
{
    auto* const device = deviceManager_.getCurrentAudioDevice();
    auto late = mixLatencySamples() + masterOutput_.chainLatencySamples();
    for (const auto& bus : virtualBusRouter_.buses())
        if (bus.direction == VirtualBusDirection::output && bus.carriesMaster) {
            late += virtualBusRouter_.latencySamples(bus.id);
            break;
        }
    if (device != nullptr)
        late += device->getOutputLatencyInSamples();
    if (!audio)
        return late;
    if (const auto armed = armedAudioTrack(); armed && tracks_[*armed]->inputAfterEffects)
        late += virtualBusRouter_.latencySamples(tracks_[*armed]->inputBusId);
    if (device != nullptr)
        late += device->getInputLatencyInSamples()
                + static_cast<int>(std::lround(recordingOffsetMs_ * 0.001 * device->getCurrentSampleRate()));
    return late;
}

cydaw::base::Result AudioTrackController::startRecording(const cydaw::base::File& destination)
{
    auto busId = virtualBusRouter_.defaultInputBusId();
    auto afterEffects = true;
    if (const auto armed = armedAudioTrack(); armed.has_value()) {
        busId = tracks_[*armed]->inputBusId;
        afterEffects = tracks_[*armed]->inputAfterEffects;
    }
    recorder_.setAfterEffects(afterEffects);
    auto bus = virtualBusRouter_.bus(busId);
    if (bus.has_value() && bus->direction == VirtualBusDirection::input)
        recorder_.setInputBus(std::move(bus),
                              virtualBusRouter_.graph(busId));
    else
        recorder_.setInputBus(std::nullopt);
    return recorder_.start(destination, recordingLatencySamples(true));
}

void AudioTrackController::stopRecording() { recorder_.stop(); }
bool AudioTrackController::isRecording() const noexcept { return recorder_.isRecording(); }

cydaw::base::Result AudioTrackController::commitRecordedTake(
    const cydaw::base::File& recordedFile,
    const std::optional<std::size_t> targetTrack,
    const double startSeconds,
    RecordedTakeResult& result,
    const std::optional<std::uint64_t> targetClipId)
{
    result = {};
    auto reader = std::unique_ptr<cydaw::audio::AudioFormatReader>(
        formatManager_.createReaderFor(recordedFile));
    if (reader == nullptr || reader->sampleRate <= 0.0
        || reader->lengthInSamples <= 0)
        return cydaw::base::Result::fail(
            tr("error.recordedTakeInvalid", "file",
               recordedFile.getFileName()));

    const auto safeStart = std::max(0.0, startSeconds);
    const auto duration = static_cast<double>(reader->lengthInSamples)
                          / reader->sampleRate;
    if (targetClipId.has_value()) {
        if (!targetTrack.has_value() || *targetTrack >= tracks_.size())
            return cydaw::base::Result::fail(tr("error.recordedTakeTrack"));
        const auto clip = audioClip(*targetTrack, *targetClipId);
        if (!clip.has_value())
            return cydaw::base::Result::fail(tr("error.audioTakeClip"));
        const auto addResult = addAudioTake(
            *targetTrack, *targetClipId, recordedFile, true, true);
        if (addResult.failed())
            return addResult;
        result = { *targetTrack, *targetClipId, clip->startSeconds,
                   duration, false };
        return cydaw::base::Result::ok();
    }
    if (targetTrack.has_value()) {
        if (*targetTrack >= tracks_.size())
            return cydaw::base::Result::fail(tr("error.recordedTakeTrack"));
        std::uint64_t clipId {};
        const auto addResult = addAudioClipFromFile(
            *targetTrack, recordedFile, safeStart, &clipId);
        if (addResult.failed())
            return addResult;
        result = { *targetTrack, clipId, safeStart, duration, false };
        return cydaw::base::Result::ok();
    }

    std::size_t newTrackIndex {};
    const auto addResult = addAudioTrack(
        recordedFile, &newTrackIndex, safeStart);
    if (addResult.failed())
        return addResult;
    const auto clips = audioClips(newTrackIndex);
    if (clips.empty())
        return cydaw::base::Result::fail(tr("error.recordedTakeTrack"));
    setTrackArmed(newTrackIndex, true);
    result = { newTrackIndex, clips.front().id, safeStart, duration, true };
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::startMasterExport(
    const cydaw::base::File& destination)
{
    if (isMasterExporting())
        return cydaw::base::Result::fail("An audio export is already running");
    if (isRecording())
        return cydaw::base::Result::fail(tr("error.masterExportRecording"));
    if (contentLength() <= 0.0)
        return cydaw::base::Result::fail(tr("error.masterExportEmpty"));
    for (const auto& track : tracks_)
        if (track->file == destination)
            return cydaw::base::Result::fail(tr("error.masterExportSource"));

    const cydaw::audio::TransportGate::Together together(gate_);
    stop();
    setPosition(0.0);
    masterExportPreviousLooping_ = looping_;
    setLooping(false);
    constexpr double effectTailSeconds = 2.0;
    const auto result = masterOutput_.startCapture(
        destination, contentLength() + effectTailSeconds,
        mixLatencySamples() + masterOutput_.chainLatencySamples());
    if (result.failed())
    {
        setLooping(masterExportPreviousLooping_);
        return result;
    }
    masterExportDestination_ = destination;
    play();
    return cydaw::base::Result::ok();
}

void AudioTrackController::prepareOfflineSession(const double rate)
{
    if (OfflineRender::current && !deviceManager_.getCurrentAudioDevice())
        masterOutput_.prepareToPlay(512, rate);
}

namespace {
// Measure the quantized stereo file, including the joins of a preview.
// Peak is a 4x estimate using three fractional phases of a windowed sinc.
bool analyzeMaster(audio::AudioFormatReader& reader, ArrangementRender& job)
{
    constexpr int radius = 12;
    constexpr int block = 32'768;
    double kernel[3][2 * radius] {};
    for (int phase = 0; phase < 3; ++phase) {
        double sum = 0;
        for (int tap = 0; tap < 2 * radius; ++tap) {
            const auto x = std::numbers::pi * (tap - radius + 1 - (phase + 1) * 0.25);
            sum += kernel[phase][tap] = std::sin(x) / x * (0.5 + 0.5 * std::cos(x / radius));
        }
        for (auto& coefficient : kernel[phase])
            coefficient /= sum;
    }
    engine::LoudnessMeter loudness(2, reader.sampleRate);
    // A block with what the interpolation reads on each side of it.
    audio::SampleBuffer<float> data(2, block + 2 * radius);
    double peak = 0, ll = 0, rr = 0, lr = 0;
    for (std::int64_t at = 0; at < reader.lengthInSamples; at += block) {
        if (job.state == ArrangementRender::State::cancelling)
            return false;
        const auto count = static_cast<int>(std::min<std::int64_t>(block, reader.lengthInSamples - at));
        // (Outside the file: silence.)
        const auto before = static_cast<int>(std::min<std::int64_t>(radius, at));
        const auto after = static_cast<int>(std::min<std::int64_t>(radius, reader.lengthInSamples - at - count));
        data.clear();
        if (!reader.read(&data, radius - before, before + count + after, at - before, true, true))
            return false;
        const float* channels[] = { data.getReadPointer(0) + radius, data.getReadPointer(1) + radius };
        loudness.add(channels, count);
        for (int i = 0; i < count; ++i) {
            const double left = channels[0][i], right = channels[1][i];
            ll += left * left;
            rr += right * right;
            lr += left * right;
            for (const auto* channel : channels) {
                peak = std::max(peak, std::abs(double(channel[i])));
                for (const auto& phase : kernel) {
                    double interpolated = 0;
                    for (int tap = 0; tap < 2 * radius; ++tap)
                        interpolated += phase[tap] * channel[i + tap - radius + 1];
                    peak = std::max(peak, std::abs(interpolated));
                }
            }
        }
    }
    job.integratedLufs = loudness.integrated();
    job.truePeakDbtp = 20 * std::log10(std::max(peak, 1.e-9));
    job.hasCorrelation = ll > 0 && rr > 0;
    if (job.hasCorrelation)
        job.correlation = std::clamp(lr / std::sqrt(ll * rr), -1.0, 1.0);
    return true;
}

struct OfflineDestination {
    const cydaw::audio::AudioSource* source {};
    std::unique_ptr<cydaw::base::TemporaryFile> temp;
    std::unique_ptr<cydaw::audio::AudioFormatWriter> writer;
    std::int64_t frames {};
    std::size_t span {};
    int bits { 24 };
    std::uint64_t seed { 0x9e3779b97f4a7c15ull };
    cydaw::audio::SampleBuffer<float> rounded;

    bool open(const base::File& destination, int channels, const ArrangementRender& job)
    {
        using Options = cydaw::audio::AudioFormatWriterOptions;
        bits = job.format == "ogg" ? 32 : job.bits;
        temp = std::make_unique<cydaw::base::TemporaryFile>(destination);
        auto stream = temp->getFile().createOutputStream();
        if (stream == nullptr)
            return false;
        std::unique_ptr<cydaw::base::OutputStream> bytes { std::move(stream) };
        std::unique_ptr<cydaw::audio::AudioFormat> format;
        if (job.format == "flac")
            format = std::make_unique<cydaw::integration::FlacFormat>();
        else if (job.format == "aiff")
            format = std::make_unique<cydaw::integration::AiffFormat>();
        else if (job.format == "ogg")
            format = std::make_unique<cydaw::integration::OggFormat>();
        else
            format = std::make_unique<cydaw::integration::WaveFormat>();
        auto options = Options().withNumChannels(channels).withSampleRate(job.rate).withBitsPerSample(job.format == "ogg" ? 24 : job.bits);
        if (job.format == "ogg") {
            // As good as the Foundry's.
            if (const auto qualities = format->getQualityOptions().size(); qualities > 0)
                options = options.withQualityOptionIndex(std::min(8, qualities - 1));
        } else if (job.bits == 32) {
            options = options.withSampleFormat(Options::SampleFormat::floatingPoint);
        }
        writer = format->createWriterFor(bytes, options);
        return writer != nullptr;
    }

    // `dithered`: rounded to 16 bits for the first time (what is copied from
    // such a file was already). A noise of a bit each way hides the steps;
    // silence stays silent.
    bool write(const cydaw::audio::SampleBuffer<float>& audio, const int start, const int count, const bool dithered = true)
    {
        frames += count;
        if (bits != 16 || !dithered)
            return writer->writeFromAudioSampleBuffer(audio, start, count);
        const auto channels = audio.getNumChannels();
        if (rounded.getNumChannels() < channels || rounded.getNumSamples() < count)
            rounded.setSize(channels, count);
        const auto random = [this] {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            return static_cast<float>(static_cast<std::uint32_t>(seed >> 32)) * (1.0f / 4'294'967'296.0f);
        };
        for (int channel = 0; channel < channels; ++channel) {
            const auto* from = audio.getReadPointer(channel, start);
            auto* to = rounded.getWritePointer(channel);
            for (int index = 0; index < count; ++index)
                to[index] = from[index] == 0.0f ? 0.0f : from[index] + (random() - random()) * (1.0f / 32'768.0f);
        }
        return writer->writeFromAudioSampleBuffer(rounded, 0, count);
    }
};

base::Result publishWaves(std::vector<OfflineDestination>& files, ArrangementRender& job)
{
    using Result = base::Result;
    using State = ArrangementRender::State;
    // Close and check every staged file before publishing any destination.
    for (std::size_t i = 0; i < files.size(); ++i) {
        if (!files[i].writer->finish())
            return Result::fail("Could not finalize the rendered file");
        files[i].writer.reset();
        auto stream = files[i].temp->getFile().createInputStream();
        integration::WaveFormat wav;
        std::unique_ptr<audio::AudioFormatReader> reader(wav.createReaderFor(stream.release(), true));
        audio::SampleBuffer<float> tail(job.outputs[i].channels, 1);
        if (!reader || reader->lengthInSamples != job.frames || reader->sampleRate != job.rate
            // (The others' readers say what they decode to.)
            || (job.format == "wav" && static_cast<int>(reader->bitsPerSample) != job.bits)
            || static_cast<int>(reader->numChannels) != job.outputs[i].channels
            || !reader->read(&tail, 0, 1, job.frames - 1))
            return Result::fail("The rendered file failed verification");
        if (job.analyze && !analyzeMaster(*reader, job))
            return Result::fail("Could not analyze the rendered file");
    }
    auto expected = State::running;
    if (!job.state.compare_exchange_strong(expected, State::publishing))
        return Result::fail("Render cancelled");
    for (std::size_t i = 0; i < files.size(); ++i) {
        const auto installed = job.exclusive
            ? files[i].temp->getFile().moveToNewFile(job.outputs[i].file)
            : files[i].temp->overwriteTargetFileWithTemporary();
        if (!installed)
            return Result::fail("Cannot install the rendered file at " + job.outputs[i].file.getFullPathName());
    }
    job.modified = job.outputs.front().file.getLastModificationTime();
    return Result::ok();
}
} // namespace

base::Result extractPreview(ArrangementRender& job)
{
    using Result = base::Result;
    if (job.source.getLastModificationTime() != job.modified)
        return Result::fail("The source master changed or is no longer available");
    auto stream = job.source.createInputStream();
    integration::WaveFormat wav;
    std::unique_ptr<audio::AudioFormatReader> reader(wav.createReaderFor(stream.release(), true));
    if (!reader || reader->numChannels != 2 || reader->sampleRate != job.rate
        || reader->lengthInSamples != job.sourceFrames)
        return Result::fail("The original stereo master is no longer available");
    std::vector<OfflineDestination> files(1);
    auto& output = files.front();
    if (!output.open(job.destination, 2, job))
        return Result::fail("Cannot create " + job.destination.getFullPathName());
    job.outputs.push_back({ job.destination, 2 });
    constexpr int block = 8192;
    audio::SampleBuffer<float> samples(2, block);
    for (const auto& range : job.ranges) {
        const auto end = std::llround(range.to * job.rate);
        for (auto at = std::llround(range.from * job.rate); at < end; at += block) {
            if (job.state == ArrangementRender::State::cancelling)
                return Result::fail("Preview cancelled");
            const auto count = static_cast<int>(std::min<long long>(block, end - at));
            if (!reader->read(&samples, 0, count, at)
                || !output.write(samples, 0, count, false))
                return Result::fail("Could not extract the requested audio");
            job.progress = 0.99 * static_cast<double>(output.frames) / static_cast<double>(job.frames);
        }
    }
    if (job.source.getLastModificationTime() != job.modified)
        return Result::fail("The source master changed while extracting the preview");
    return publishWaves(files, job);
}

cydaw::base::Result AudioTrackController::renderOfflineWaves(const std::vector<OfflineTarget>& targets,
                                                            ArrangementRender& job)
{
    using cydaw::base::File;
    using cydaw::base::Result;
    using State = ArrangementRender::State;
    auto* context = OfflineRender::current;
    if (!context || deviceManager_.getCurrentAudioDevice() || targets.empty()
        || job.ranges.empty() || job.frames <= 0)
        return Result::fail("Invalid offline render request");

    // As the live callback does: numbers too small to hear are zero.
    const cydaw::audio::ScopedNoDenormals noDenormals;
    // The song goes faster than the disk may follow: a sampler waits for its
    // samples, here and on the crew's threads.
    const cydaw::base::ScopedValueSetter<bool> mayWait(cydaw::engine::samplerMayWait, true);
    constexpr int blockSize = 512;
    const double rate = job.rate;
    struct Span { std::int64_t first, end; };
    std::vector<Span> spans;
    for (const auto& range : job.ranges)
        spans.push_back({ std::llround(range.from * rate), std::llround(range.to * rate) });
    std::vector<OfflineDestination> files;
    files.reserve(targets.size());
    for (const auto& target : targets) {
        const auto isMediaSource = [&](const auto& item) { return item.sourceFile == target.file; };
        for (const auto& track : tracks_)
            if (track->file == target.file || std::ranges::any_of(track->audioClips, [&](const auto& clip) {
                    return isMediaSource(clip) || std::ranges::any_of(clip.events, isMediaSource)
                        || std::ranges::any_of(clip.takes, isMediaSource)
                        || std::ranges::any_of(clip.versions, [&](const auto& version) { return version.file == target.file; });
                }))
                return Result::fail("The destination is a source file of the current project");
        OfflineDestination output;
        auto channels = 2;
        if (target.track) {
            if (target.track->midi) {
                const auto* track = findMidiTrack(target.track->id);
                if (!track)
                    return Result::fail("An instrument track to render is missing");
                output.source = &track->latencySource;
            } else {
                const auto* track = findTrack(target.track->index);
                if (!track)
                    return Result::fail("An audio track to render is missing");
                output.source = &track->latencySource;
                channels = track->channelCount;
            }
        }
        if (!output.open(target.file, channels, job))
            return Result::fail("Cannot create " + target.file.getFullPathName());
        job.outputs.push_back({ target.file, channels });
        files.push_back(std::move(output));
    }
    const auto last = spans.back().end;
    const auto masterLatency = mixLatencySamples() + masterOutput_.chainLatencySamples();
    constexpr auto maximumLatency = 2 * LatencyCompensatingAudioSource::maximumDelaySamples;
    std::int64_t position = 0;
    auto writeFailed = false;
    const auto write = [&](OfflineDestination& target, const cydaw::audio::SampleBuffer<float>& audio, const int latency) {
        const auto blockEnd = position + audio.getNumSamples();
        while (target.span < spans.size()) {
            const auto& span = spans[target.span];
            const auto begin = std::max(position, span.first + latency);
            const auto end = std::min(blockEnd, span.end + latency);
            if (end > begin) {
                writeFailed |= !target.write(audio, static_cast<int>(begin - position), static_cast<int>(end - begin));
            }
            if (blockEnd < span.end + latency)
                break;
            ++target.span;
        }
    };
    mixerSource_.setOfflineTap([&](const auto* source, const auto& audio, const int latency) {
        for (auto& target : files)
            if (target.source == source)
                write(target, audio, latency);
    });
    setArrangementPlaybackEnabled(true);
    setLooping(false);
    setPosition(0);
    play();
    cydaw::audio::SampleBuffer<float> audio(2, blockSize);
    for (; position < last + maximumLatency && !writeFailed && !context->pluginFailed; position += blockSize) {
        if (job.state == State::cancelling)
            break;
        job.progress = std::min(0.99, static_cast<double>(position) / static_cast<double>(last));
        masterOutput_.getNextAudioBlock({ &audio, 0, blockSize });
        for (auto& target : files)
            if (target.source == nullptr)
                write(target, audio, masterLatency);
        if (std::ranges::all_of(files, [&](const auto& target) { return target.frames == job.frames; }))
            break;
    }
    mixerSource_.setOfflineTap({});
    stop();
    if (job.state == State::cancelling)
        return Result::fail("Render cancelled");
    if (context->pluginFailed)
        return Result::fail("A hosted plug-in could not process the offline render");
    if (writeFailed || std::ranges::any_of(files, [&](const auto& target) { return target.frames != job.frames; }))
        return Result::fail("The offline render could not write all audio frames");
    return publishWaves(files, job);
}

cydaw::base::Result AudioTrackController::startMidiBounce(const std::uint64_t trackId,
                                                         const cydaw::base::File& destination,
                                                         const double from, const double duration,
                                                         const bool preFader)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr || !(duration > 0.0) || !(from >= 0.0))
        return cydaw::base::Result::fail("The instrument has no arrangement to bounce");
    if (isPlaying() || isRecording() || isMidiRecording() || isMasterExporting())
        return cydaw::base::Result::fail("Stop playback or recording before bouncing");
    if (!preFader && (track->muted || (!track->solo
          && (std::ranges::any_of(tracks_, [](const auto& other) { return other->solo; })
              || std::ranges::any_of(midiTracks_, [](const auto& other) { return other->solo; })))))
        return cydaw::base::Result::fail("The track must be audible for a post-fader bounce");
    if (destination.existsAsFile())
        return cydaw::base::Result::fail("The bounce file already exists");
    const cydaw::audio::TransportGate::Together together(gate_);
    const auto previousPosition = position();
    stop();
    const auto started = masterOutput_.startCapture(destination, duration, midiTrackLatencySamples(trackId));
    if (started.failed()) {
        (void) destination.deleteFile();
        return started;
    }
    masterExportDestination_ = destination;
    masterExportPreviousLooping_ = looping_;
    bouncePreviousPosition_ = previousPosition;
    bounceTrack_ = trackId;
    masterOutput_.setExternalCapture(true);
    track->gainPanSource.setBounceTap(&masterOutput_, preFader);
    setLooping(false);
    setPosition(from);
    play();
    return cydaw::base::Result::ok();
}

void AudioTrackController::detachBounceTap() noexcept
{
    if (bounceTrack_ == 0)
        return;
    if (auto* track = findMidiTrack(bounceTrack_))
        track->gainPanSource.setBounceTap(nullptr, false);
    masterOutput_.setExternalCapture(false);
    bounceTrack_ = 0;
}

cydaw::base::Result AudioTrackController::finishMasterExport()
{
    if (!masterOutput_.isCapturing())
        return cydaw::base::Result::fail(tr("error.masterExportInactive"));
    const auto destination = masterExportDestination_;
    const auto positionToRestore = bounceTrack_ != 0 ? bouncePreviousPosition_ : 0.0;
    detachBounceTap();
    const auto result = masterOutput_.stopCapture();
    const auto dropped = masterOutput_.droppedBlockCount();
    const auto complete = masterOutput_.captureComplete();
    {
        const cydaw::audio::TransportGate::Together together(gate_);
        stop();
        setPosition(positionToRestore);
        setLooping(masterExportPreviousLooping_);
    }
    masterExportDestination_ = cydaw::base::File {};
    if (!destination.existsAsFile())
        return cydaw::base::Result::fail(tr("error.masterExportCreate", "file",
                                     destination.getFullPathName()));
    if (dropped > 0)
        return cydaw::base::Result::fail(tr("error.masterExportDropped", "count",
                                     cydaw::base::Text(dropped)));
    if (!complete || !result.complete())
        return cydaw::base::Result::fail(tr("error.exportWrite"));
    return cydaw::base::Result::ok();
}

void AudioTrackController::cancelMasterExport()
{
    const auto destination = masterExportDestination_;
    const auto positionToRestore = bounceTrack_ != 0 ? bouncePreviousPosition_ : 0.0;
    detachBounceTap();
    masterOutput_.stopCapture();
    {
        const cydaw::audio::TransportGate::Together together(gate_);
        stop();
        setPosition(positionToRestore);
        setLooping(masterExportPreviousLooping_);
    }
    masterExportDestination_ = cydaw::base::File {};
    if (destination.existsAsFile())
        (void) destination.deleteFile();
}

bool AudioTrackController::isMasterExporting() const noexcept
{
    return masterOutput_.isCapturing();
}

bool AudioTrackController::masterExportComplete() const noexcept
{
    return masterOutput_.captureComplete();
}

double AudioTrackController::masterExportProgress() const noexcept
{
    return masterOutput_.captureProgress();
}

int AudioTrackController::droppedMasterExportBlocks() const noexcept
{
    return masterOutput_.droppedBlockCount();
}

bool AudioTrackController::hasAudioFile() const noexcept { return !tracks_.empty(); }

bool AudioTrackController::isPlaying() const noexcept
{
    return masterOutput_.plays() || std::ranges::any_of(midiTracks_, [](const auto& track) {
               return track->editorClipId != 0 && track->synth.isPlaying();
           });
}

double AudioTrackController::position() const noexcept
{
    return masterOutput_.place().song;
}

double AudioTrackController::length() const noexcept
{
    return transportLength();
}

double AudioTrackController::contentLength() const noexcept
{
    double longest = 0.0;
    for (const auto& track : tracks_)
        longest = std::max(longest, track->clipSource->arrangementLengthSeconds());
    for (const auto& track : midiTracks_)
        longest = std::max(longest, track->contentSeconds);
    if (midiRecordingTrackId_ != 0 && midiRecordingClipId_ != 0) {
        const auto* track = findMidiTrack(midiRecordingTrackId_);
        const auto* clip = track != nullptr
                               ? findMidiClip(*track, midiRecordingClipId_)
                               : nullptr;
        if (clip != nullptr)
            longest = std::max(
                longest,
                timeAtBeat(clip->startBeats + clip->lengthBeats));
    }
    return longest;
}

double AudioTrackController::transportLength() const noexcept
{
    return std::max(contentLength(),
                    loopRangeExplicit_ ? loopEndSeconds_ : 0.0);
}

void AudioTrackController::refreshTransportRanges() noexcept
{
    const auto contentEnd = contentLength();
    if (!loopRangeExplicit_) {
        loopStartSeconds_ = 0.0;
        loopEndSeconds_ = std::max(0.000001, contentEnd);
    } else {
        loopStartSeconds_ = std::max(0.0, loopStartSeconds_);
        loopEndSeconds_ = std::max(loopStartSeconds_ + 0.000001,
                                   loopEndSeconds_);
    }
    const auto sessionEnd = std::max(
        { transportHorizonSeconds, contentEnd, loopEndSeconds_ });
    for (auto& track : tracks_)
        track->clipSource->setTransportRange(
            sessionEnd, loopStartSeconds_, loopEndSeconds_);
    gate_.setLoop(looping_ && arrangementPlaybackEnabled_.load(std::memory_order_acquire), loopStartSeconds_, loopEndSeconds_);
}

int AudioTrackController::droppedRecordingBlocks() const noexcept { return recorder_.droppedBlockCount(); }
int AudioTrackController::mixLatencySamples() const noexcept
{
    return mixLatencySamples_.load(std::memory_order_acquire);
}

int AudioTrackController::trackLatencySamples(const std::size_t index) const noexcept
{
    const auto* track = findTrack(index);
    return track != nullptr ? track->gainPanSource.totalLatencySamples() : 0;
}

int AudioTrackController::midiTrackLatencySamples(const std::uint64_t trackId) const noexcept
{
    const auto* track = findMidiTrack(trackId);
    return track != nullptr ? track->gainPanSource.totalLatencySamples() + track->synth.effectLatencySamples() : 0;
}

int AudioTrackController::trackCompensationSamples(const std::size_t index) const noexcept
{
    const auto* track = findTrack(index);
    return track != nullptr ? track->latencySource.delaySamples() : 0;
}

int AudioTrackController::midiTrackCompensationSamples(const std::uint64_t trackId) const noexcept
{
    const auto* track = findMidiTrack(trackId);
    return track != nullptr ? track->latencySource.delaySamples() : 0;
}

cydaw::base::Text AudioTrackController::audioDeviceDescription()
{
    if (auto* device = deviceManager_.getCurrentAudioDevice())
        return deviceManager_.getCurrentAudioDeviceType() + "  |  " + device->getName()
               + "  |  " + cydaw::base::Text(device->getCurrentSampleRate() / 1'000.0, 1)
               + " kHz / " + cydaw::base::Text(device->getCurrentBufferSizeSamples())
               + "  |  "
               + cydaw::base::Text(device->getActiveInputChannels()
                                  .countNumberOfSetBits())
               + " IN / "
               + cydaw::base::Text(device->getActiveOutputChannels()
                                  .countNumberOfSetBits())
               + " OUT"
               + "  |  I/O " + cydaw::base::Text(device->getInputLatencyInSamples())
               + "/" + cydaw::base::Text(device->getOutputLatencyInSamples()) + " smp";
    return tr("status.offline");
}

cydaw::integration::DeviceManager& AudioTrackController::deviceManager() noexcept { return deviceManager_; }
cydaw::audio::AudioFormatManager& AudioTrackController::formatManager() noexcept { return formatManager_; }
cydaw::midi::KeyboardState& AudioTrackController::keyboardState() noexcept { return midiKeyboardState_; }

AudioTrackController::PlaybackTrack* AudioTrackController::findTrack(const std::size_t index) noexcept
{
    return index < tracks_.size() ? tracks_[index].get() : nullptr;
}

const AudioTrackController::PlaybackTrack* AudioTrackController::findTrack(const std::size_t index) const noexcept
{
    return index < tracks_.size() ? tracks_[index].get() : nullptr;
}

AudioTrackController::MidiPlaybackTrack* AudioTrackController::findMidiTrack(
    const std::uint64_t id) noexcept
{
    const auto found = std::find_if(midiTracks_.begin(), midiTracks_.end(),
                                    [id](const auto& track) {
                                        return track->id == id;
                                    });
    return found != midiTracks_.end() ? found->get() : nullptr;
}

const AudioTrackController::MidiPlaybackTrack* AudioTrackController::findMidiTrack(
    const std::uint64_t id) const noexcept
{
    const auto found = std::find_if(midiTracks_.begin(), midiTracks_.end(),
                                    [id](const auto& track) {
                                        return track->id == id;
                                    });
    return found != midiTracks_.end() ? found->get() : nullptr;
}

AudioTrackController::MidiClip* AudioTrackController::findMidiClip(
    MidiPlaybackTrack& track, const std::uint64_t clipId) noexcept
{
    const auto found = std::find_if(track.clips.begin(), track.clips.end(),
                                    [clipId](const auto& clip) {
                                        return clip.id == clipId;
                                    });
    return found != track.clips.end() ? &*found : nullptr;
}

const AudioTrackController::MidiClip* AudioTrackController::findMidiClip(
    const MidiPlaybackTrack& track, const std::uint64_t clipId) const noexcept
{
    const auto found = std::find_if(track.clips.begin(), track.clips.end(),
                                    [clipId](const auto& clip) {
                                        return clip.id == clipId;
                                    });
    return found != track.clips.end() ? &*found : nullptr;
}

void AudioTrackController::refreshTrackGains() noexcept
{
    const auto anySolo = std::any_of(tracks_.begin(), tracks_.end(), [](const auto& track) {
                             return track->solo;
                         })
                         || std::any_of(midiTracks_.begin(), midiTracks_.end(), [](const auto& track) {
                                return track->solo;
                            });

    // What a soloed track is routed into, at any distance, is heard too.
    std::vector<const cydaw::audio::AudioSource*> reached;
    if (anySolo) {
        std::vector<const cydaw::audio::AudioSource*> pending;
        for (const auto& track : tracks_)
            if (track->solo)
                pending.push_back(&track->latencySource);
        for (const auto& track : midiTracks_)
            if (track->solo)
                pending.push_back(&track->latencySource);
        while (!pending.empty()) {
            const auto* source = pending.back();
            pending.pop_back();
            for (const auto& [from, destinations] : routingEdges_)
                if (from == source)
                    for (const auto* destination : destinations)
                        if (std::find(reached.begin(), reached.end(), destination) == reached.end()) {
                            reached.push_back(destination);
                            pending.push_back(destination);
                        }
        }
    }
    const auto soloReached = [&reached](const cydaw::audio::AudioSource* source) {
        return std::find(reached.begin(), reached.end(), source) != reached.end();
    };
    for (auto& track : tracks_) {
        const auto audible = !track->muted && (!anySolo || track->solo || soloReached(&track->latencySource));
        const auto gain = audible ? cydaw::audio::Decibels::decibelsToGain(track->gainDb, -60.0f) : 0.0f;
        track->gainPanSource.setGain(gain);
        track->gainPanSource.setSendsAudible(audible);
    }
    for (auto& track : midiTracks_) {
        const auto audible = !track->muted && (!anySolo || track->solo || soloReached(&track->latencySource));
        const auto gain = audible ? cydaw::audio::Decibels::decibelsToGain(track->gainDb, -60.0f) : 0.0f;
        track->gainPanSource.setGain(gain);
        track->gainPanSource.setSendsAudible(audible);
        track->gainPanSource.setPan(track->pan);
    }
}

void AudioTrackController::refreshLatencyCompensation() noexcept
{
    // Polled with the plugins: the plan is made again only when a latency,
    // or the set of tracks, changed.
    try {
        std::vector<std::pair<RoutingKey, int>> latencies;
        latencies.reserve(tracks_.size() + midiTracks_.size());
        for (const auto& track : tracks_)
            latencies.emplace_back(RoutingKey { track.get(), 0 }, track->gainPanSource.totalLatencySamples());
        for (const auto& track : midiTracks_)
            latencies.emplace_back(RoutingKey { nullptr, track->id },
                                   track->gainPanSource.totalLatencySamples() + track->synth.effectLatencySamples());
        if (latencies == plannedLatencies_)
            return;
        if (rebuildRouting().failed()) {
            routing_.clear();
            (void) rebuildRouting();
        }
    } catch (...) {
    }
}

void AudioTrackController::resetLatencyCompensation() noexcept
{
    for (auto& track : tracks_) {
        track->latencySource.requestReset();
        track->gainPanSource.resetInputDelay();
    }
    for (auto& track : midiTracks_) {
        track->latencySource.requestReset();
        track->synth.resetInputDelay();
    }
    for (auto& edge : edgeDelays_)
        edge.line->requestReset();
}

AudioTrackController::MidiEditState
AudioTrackController::captureMidiEditState(
    const std::uint64_t trackId,
    const std::uint64_t clipId) const
{
    const auto* track = findMidiTrack(trackId);
    const auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return {};
    return { trackId, clipId, clip->lengthBeats, clip->notes, clip->playStartBeats, clip->playEndBeats,
             clip->loopStartBeats, clip->loopEndBeats, clip->looping, clip->startBeats, clip->automation, clip->lanes };
}

bool AudioTrackController::replaceMidiClip(const std::uint64_t trackId, MidiClip clip)
{
    auto* track = findMidiTrack(trackId);
    auto* held = track != nullptr ? findMidiClip(*track, clip.id) : nullptr;
    if (held == nullptr)
        return false;
    clip.launcherScene = held->launcherScene;
    if (clip_window::same(*held, clip))
        return false;
    prepareMidiMutation(trackId, clip.id);
    if (midiEditBatch_.has_value())
        midiEditBatch_->whole = true;
    else if (!midiEditUndoStates_.empty())
        midiEditUndoStates_.back().whole = true;
    giveNumbers(clip);
    *held = std::move(clip);
    publishMidiSequence(*track);
    return true;
}

void AudioTrackController::giveNumbers(MidiClip& clip)
{
    std::unordered_set<std::uint64_t> used;
    used.reserve(clip.notes.size());
    for (const auto& note : clip.notes)
        nextMidiNoteId_ = std::max(nextMidiNoteId_, note.id + 1);
    for (auto& note : clip.notes)
        if (note.id == 0 || !used.insert(note.id).second)
            note.id = nextMidiNoteId_++;
    for (auto& point : clip.automation) {
        if (point.id == 0)
            point.id = nextClipAutomationPointId_++;
        nextClipAutomationPointId_ = std::max(nextClipAutomationPointId_, point.id + 1);
    }
    numberLanes(clip.lanes);
}

bool AudioTrackController::setMidiClipLanes(const std::uint64_t trackId, const std::uint64_t clipId,
                                            std::map<cydaw::base::Text, std::vector<AutomationPoint>> lanes)
{
    auto* track = findMidiTrack(trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, clipId) : nullptr;
    if (clip == nullptr)
        return false;
    for (auto& [name, points] : lanes)
        std::sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.timeSeconds < b.timeSeconds; });
    std::erase_if(lanes, [](const auto& lane) { return lane.second.empty(); });
    numberLanes(lanes);
    if (clip_window::sameLanes(clip->lanes, lanes))
        return true;
    prepareMidiMutation(trackId, clipId);
    // Its controllers go to the instrument with the notes; the others drive
    // the track.
    const auto controllersIn = [](const auto& all) {
        std::remove_cvref_t<decltype(all)> sent;
        for (const auto& [name, points] : all)
            if (clip_controllers::sentBy(name))
                sent.emplace(name, points);
        return sent;
    };
    const auto resend = !clip_window::sameLanes(controllersIn(clip->lanes), controllersIn(lanes));
    clip->lanes = std::move(lanes);
    if (resend)
        publishMidiSequence(*track);
    else if (playedMidiClip(*track) == clip)
        publishMidiClipAutomation(*track, *clip);
    return true;
}

void AudioTrackController::setMidiTrackClipAutomation(const std::uint64_t trackId, std::optional<std::vector<AutomationPoint>> volume,
                                                      std::vector<AutomationPoint> pan)
{
    auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return;
    track->clipVolume = std::move(volume);
    publishMidiTrackAutomation(*track);
    track->gainPanSource.setPanAutomation(panPoints(std::move(pan)));
}

std::optional<AudioTrackController::MidiClipPlayed> AudioTrackController::playedMidiClip(const std::uint64_t trackId) const noexcept
{
    const auto* track = findMidiTrack(trackId);
    if (track == nullptr)
        return std::nullopt;
    if (track->editorClipId != 0)
        return MidiClipPlayed { track->editorClipId, tempoBpm_ };
    if (activeMidiLauncherScene(trackId) < 0)
        return std::nullopt;
    const auto& heard = track->current();
    return MidiClipPlayed { heard.clipId, heard.bpm > 0.0 ? heard.bpm : tempoBpm_ };
}

bool AudioTrackController::restoreMidiEditState(const MidiEditState& state)
{
    auto* track = findMidiTrack(state.trackId);
    auto* clip = track != nullptr ? findMidiClip(*track, state.clipId) : nullptr;
    if (track == nullptr || clip == nullptr)
        return false;
    clip->lengthBeats = std::max(0.25, state.clipLengthBeats);
    clip->notes = state.notes;
    clip->playStartBeats = state.playStartBeats;
    clip->playEndBeats = state.playEndBeats;
    clip->loopStartBeats = state.loopStartBeats;
    clip->loopEndBeats = state.loopEndBeats;
    clip->looping = state.looping;
    clip->lanes = state.lanes;
    if (state.whole) {
        clip->startBeats = state.startBeats;
        clip->automation = state.automation;
    }
    for (const auto& note : clip->notes)
        nextMidiNoteId_ = std::max(nextMidiNoteId_, note.id + 1);
    publishMidiSequence(*track);
    return true;
}

void AudioTrackController::prepareMidiMutation(
    const std::uint64_t trackId,
    const std::uint64_t clipId)
{
    if (midiEditBatch_.has_value()) {
        if (midiEditBatch_->trackId == trackId
            && midiEditBatch_->clipId == clipId)
            return;
        (void) endMidiEdit();
    }
    const auto previous = captureMidiEditState(trackId, clipId);
    if (previous.trackId == 0)
        return;
    midiEditUndoStates_.push_back(previous);
    ++midiEditSteps_;
    if (midiEditUndoStates_.size() > 32)
        midiEditUndoStates_.erase(midiEditUndoStates_.begin());
    midiEditRedoStates_.clear();
}

bool AudioTrackController::closeRecordedMidiNote(
    const int channel,
    const int noteNumber,
    const double timelineSeconds)
{
    const auto safeChannel = cydaw::base::limit(1, 16, channel);
    const auto safeNote = cydaw::base::limit(0, 127, noteNumber);
    auto& active = activeMidiRecordingNotes_[static_cast<std::size_t>(
        (safeChannel - 1) * 128 + safeNote)];
    if (!active.active)
        return false;
    auto* track = findMidiTrack(midiRecordingTrackId_);
    auto* clip = track != nullptr
                     ? findMidiClip(*track, midiRecordingClipId_)
                     : nullptr;
    if (clip == nullptr) {
        active = {};
        return false;
    }
    const auto adjustedEnd = recordingLoopAdjustedTime(
        timelineSeconds, active.startTimelineSeconds);
    const auto localEndBeat = beatAtTime(adjustedEnd)
                              - clip->startBeats;
    const auto endBeat = quantiseRecordedBeat(
        std::max(active.startBeats, localEndBeat));
    const auto duration = std::max(
        std::max(0.03125, midiRecordQuantizationStep()),
        endBeat - active.startBeats);
    const auto updated = updateMidiNote(
        midiRecordingTrackId_, midiRecordingClipId_, active.noteId,
        safeNote, active.startBeats, duration, active.velocity);
    active = {};
    return updated;
}

double AudioTrackController::quantiseRecordedBeat(
    const double beat) const noexcept
{
    const auto step = midiRecordQuantizationStep();
    if (step <= 0.0)
        return std::max(0.0, beat);
    return std::max(0.0, std::round(beat / step) * step);
}

double AudioTrackController::midiRecordQuantizationStep() const noexcept
{
    switch (midiRecordQuantization_) {
        case MidiRecordQuantization::none:
            return 0.0;
        case MidiRecordQuantization::quarterBeat:
            return 1.0;
        case MidiRecordQuantization::eighthBeat:
            return 0.5;
        case MidiRecordQuantization::sixteenthBeat:
            return 0.25;
        case MidiRecordQuantization::thirtySecondBeat:
            return 0.125;
    }
    return 0.0;
}

double AudioTrackController::recordingLoopAdjustedTime(
    const double timelineSeconds,
    const double noteStartSeconds) const noexcept
{
    auto adjusted = std::max(0.0, timelineSeconds);
    if (!looping_ || loopEndSeconds_ <= loopStartSeconds_)
        return std::max(adjusted, noteStartSeconds);
    const auto loopLength = loopEndSeconds_ - loopStartSeconds_;
    while (adjusted + 0.0000001 < noteStartSeconds)
        adjusted += loopLength;
    return adjusted;
}

namespace {

// A note's curves, shared with the audio thread (null: none).
std::shared_ptr<const AudioTrackController::MidiSynthEngineCurves> curvesOf(const AudioTrackController::MidiNote& note)
{
    if (note.pitch.empty() && note.gain.empty() && note.timbre.empty() && note.pressure.empty() && note.pan.empty())
        return nullptr;
    auto curves = std::make_shared<AudioTrackController::MidiSynthEngineCurves>();
    curves->pitch = note.pitch;
    curves->gain = note.gain;
    curves->timbre = note.timbre;
    curves->pressure = note.pressure;
    curves->pan = note.pan;
    return curves;
}

} // namespace

// The notes with an expression get a channel each (2..16), the one free
// longest; two at once never share one unless sixteen sound together.
template <typename Notes>
void assignExpressionChannels(Notes& notes)
{
    std::array<double, 17> busyUntil {};
    busyUntil.fill(-1.0e9);
    for (auto& note : notes) {
        if (note.curves == nullptr)
            continue;
        auto chosen = 2;
        for (int channel = 2; channel <= 16; ++channel)
            if (busyUntil[static_cast<std::size_t>(channel)] < busyUntil[static_cast<std::size_t>(chosen)])
                chosen = channel;
        note.channel = chosen;
        busyUntil[static_cast<std::size_t>(chosen)] = note.endSeconds + 0.5;
    }
}

std::vector<AudioTrackController::AutomationPoint> AudioTrackController::midiLaneHeard(
    const MidiClip& clip, const std::vector<AutomationPoint>& points, const bool logarithmic) const
{
    auto heard = clip_window::pointsHeard(points, clip.loop(), logarithmic);
    for (auto& point : heard) {
        const auto beat = clip.startBeats + point.timeSeconds;
        point.timeSeconds = timeAtBeat(beat);
        const auto beatSeconds = timeAtBeat(beat + 1.0) - point.timeSeconds;
        point.handles.inTime = static_cast<float>(point.handles.inTime * beatSeconds);
        point.handles.outTime = static_cast<float>(point.handles.outTime * beatSeconds);
    }
    return heard;
}

namespace {

// Which lane of `lanes` sends that controller, made when none does yet.
clip_controllers::Lane& laneSending(clip_controllers::Lanes& lanes, const int what)
{
    const auto found = std::ranges::find(lanes, what, &clip_controllers::Lane::what);
    return found != lanes.end() ? *found : lanes.emplace_back(clip_controllers::Lane { what, {} });
}

std::shared_ptr<const clip_controllers::Lanes> controllersOf(clip_controllers::Lanes lanes)
{
    if (lanes.empty())
        return nullptr;
    for (auto& lane : lanes)
        std::ranges::stable_sort(lane.spans, {}, &clip_controllers::Span::start);
    return std::make_shared<const clip_controllers::Lanes>(std::move(lanes));
}

} // namespace

void AudioTrackController::publishMidiSequence(MidiPlaybackTrack& track)
{
    if (midiBatchDepth_ > 0) {
        track.sequencePending = true;
        return;
    }
    if (const auto* clip = playedMidiClip(track)) {
        publishMidiClipPart(track, *clip);
        // How long the arrangement is all the same.
        track.contentSeconds = 0.0;
        for (const auto& other : track.clips)
            if (other.launcherScene < 0)
                other.eachHeard([&](const auto&, double, const double end, double) {
                    track.contentSeconds = std::max(track.contentSeconds, timeAtBeat(other.startBeats + end));
                });
        refreshTransportRanges();
        return;
    }
    if (track.editorClipId != 0 || track.launched.scene >= 0) {
        // Its clip is gone.
        const cydaw::audio::TransportGate::Together together(gate_);
        returnToArrangement(track, std::numeric_limits<double>::quiet_NaN(), arrangementPlays());
        return;
    }
    // The arrangement plays its own clips; the launcher's wait to be
    // launched.
    auto scheduled = std::make_shared<std::vector<MidiSynthEngine::ScheduledNote>>();
    auto noteCount = std::size_t {};
    for (const auto& clip : track.clips)
        if (clip.launcherScene < 0)
            noteCount += clip.notes.size();
    scheduled->reserve(noteCount);
    double lengthSeconds = 0.0;
    clip_controllers::Lanes sent;
    for (const auto& clip : track.clips) {
        if (clip.launcherScene >= 0)
            continue;
        for (const auto& [name, points] : clip.lanes)
            if (const auto what = clip_controllers::sentBy(name); what && !points.empty())
                if (auto heard = midiLaneHeard(clip, points); !heard.empty())
                    laneSending(sent, *what).spans.push_back(
                        { timeAtBeat(clip.startBeats), timeAtBeat(clip.startBeats + clip.lengthBeats), std::move(heard) });
        // Its loop's turns included. (One note's curves serve all of them.)
        // One that the left edge cuts: the curves of what is left of it.
        const MidiNote* of = nullptr;
        std::shared_ptr<const MidiSynthEngine::NoteCurves> curves;
        clip.eachHeard([&](const MidiNote& note, const double from, const double until, const double at) {
            if (std::exchange(of, &note) != &note)
                curves = curvesOf(note);
            const auto cut = at > note.startBeats + 1.0e-9 && curves != nullptr;
            const auto left = cut ? clip_window::notePart(note, at, note.startBeats + note.durationBeats) : std::nullopt;
            const auto start = timeAtBeat(clip.startBeats + from);
            const auto end = timeAtBeat(clip.startBeats + until);
            scheduled->push_back({ note.noteNumber, start, end, note.velocity, 1, left ? curvesOf(*left) : curves,
                                   std::clamp(note.chance, 0.0f, 1.0f) });
            lengthSeconds = std::max(lengthSeconds, end);
        });
    }
    std::sort(scheduled->begin(), scheduled->end(), [](const auto& first, const auto& second) {
        return first.startSeconds < second.startSeconds;
    });
    assignExpressionChannels(*scheduled);
    track.contentSeconds = lengthSeconds;
    track.synth.setPart(std::move(scheduled), { .song = true }, controllersOf(std::move(sent)));
    refreshTransportRanges();
}

void AudioTrackController::publishMidiTrackAutomation(
    MidiPlaybackTrack& track)
{
    std::sort(track.automation.begin(), track.automation.end(),
              [](const auto& first, const auto& second) {
                  return first.timeSeconds < second.timeSeconds;
              });
    // Its clips' volume lanes, when they drive it, in place of its own.
    const auto& points = track.clipVolume ? *track.clipVolume : track.automation;
    auto published = std::make_shared<
        std::vector<GainAutomationPoint>>();
    published->reserve(points.size());
    for (const auto& point : points)
        published->push_back({ point.timeSeconds, point.valueDb,
                               static_cast<int>(point.curve),
                               point.curveAmount, point.handles });
    // A clip in the arrangement's place brings its own.
    if (track.editorClipId == 0 && track.launched.scene < 0)
        track.gainPanSource.setAutomation(std::move(published), track.synth.wantedSlot());
}

std::vector<AudioTrackController::AutomationPoint> AudioTrackController::inSeconds(std::vector<AutomationPoint> points,
                                                                                   const double beatSeconds)
{
    for (auto& point : points) {
        point.timeSeconds *= beatSeconds;
        point.handles.inTime = static_cast<float>(point.handles.inTime * beatSeconds);
        point.handles.outTime = static_cast<float>(point.handles.outTime * beatSeconds);
    }
    return points;
}

void AudioTrackController::publishMidiClipAutomation(
    MidiPlaybackTrack& track, const MidiClip& clip)
{
    auto published = std::make_shared<
        std::vector<GainAutomationPoint>>();
    published->reserve(clip.automation.size());
    // (Its points are at the project's first tempo.)
    const auto scale = track.editorClipId == 0 && track.launched.clipId == clip.id && track.launched.bpm > 0.0
                           ? tempoBpm_ / track.launched.bpm : 1.0;
    if (const auto volume = clip.lanes.find("volume"); volume != clip.lanes.end() && !volume->second.empty()) {
        // Its volume lane, in beats, as the track's own: in its place.
        for (const auto& point : inSeconds(volume->second, 60.0 / std::max(20.0, tempoBpm_) * scale))
            published->push_back({ point.timeSeconds, point.valueDb, static_cast<int>(point.curve), point.curveAmount, point.handles });
    } else {
        for (const auto& point : clip.automation)
            published->push_back({ point.timeSeconds * scale, point.valueDb,
                                   static_cast<int>(point.curve),
                                   point.curveAmount, point.handles });
    }
    std::sort(published->begin(), published->end(),
              [](const auto& first, const auto& second) {
                  return first.timeSeconds < second.timeSeconds;
              });
    track.gainPanSource.setAutomation(std::move(published), track.synth.wantedSlot());
}

void AudioTrackController::publishMidiClipPart(
    MidiPlaybackTrack& track, const MidiClip& clip, double bpm)
{
    auto scheduled = std::make_shared<
        std::vector<MidiSynthEngine::ScheduledNote>>();
    scheduled->reserve(clip.notes.size());
    // Launched: at the tempo in force where the song is.
    if (bpm <= 0.0)
        bpm = track.editorClipId != 0 ? tempoBpm_
            : !tempoChanges_.empty() && track.synth.orderPending() && track.launched.bpm > 0.0 ? track.launched.bpm : tempoNow();
    const auto secondsPerBeat = 60.0 / std::max(20.0, bpm);
    const auto range = midiClipRange(clip, bpm);
    const auto playStart = range.start / secondsPerBeat;
    const auto playEnd = range.end / secondsPerBeat;
    for (const auto& note : clip.notes) {
        const auto clippedStartBeats = cydaw::base::limit(
            playStart, playEnd, note.startBeats);
        const auto clippedEndBeats = cydaw::base::limit(
            clippedStartBeats, playEnd,
            note.startBeats + note.durationBeats);
        if (clippedEndBeats <= clippedStartBeats + 0.000001)
            continue;
        const auto left = clippedStartBeats > note.startBeats + 1.0e-9 && curvesOf(note) != nullptr
                              ? clip_window::notePart(note, clippedStartBeats, note.startBeats + note.durationBeats) : std::nullopt;
        scheduled->push_back({
            note.noteNumber,
            clippedStartBeats * secondsPerBeat,
            clippedEndBeats * secondsPerBeat,
            note.velocity,
            1,
            curvesOf(left ? *left : note),
            std::clamp(note.chance, 0.0f, 1.0f)
        });
    }
    std::sort(scheduled->begin(), scheduled->end(),
              [](const auto& first, const auto& second) {
                  return first.startSeconds < second.startSeconds;
              });
    assignExpressionChannels(*scheduled);
    // Its lanes over all the time it plays.
    clip_controllers::Lanes sent;
    for (const auto& [name, points] : clip.lanes)
        if (const auto what = clip_controllers::sentBy(name); what && !points.empty())
            laneSending(sent, *what).spans.push_back({ -1.0e6, 1.0e6, inSeconds(points, secondsPerBeat) });
    track.synth.setPart(std::move(scheduled), { .endSeconds = range.end, .loopStartSeconds = range.loopStart,
                                                .loopEndSeconds = range.loopEnd, .looping = clip.looping,
                                                .beatSeconds = secondsPerBeat },
                        controllersOf(std::move(sent)));
    if (track.launched.clipId == clip.id) {
        track.launched.startSeconds = range.start;
        track.launched.endSeconds = range.end;
        track.launched.bpm = bpm;
    }
    publishMidiClipAutomation(track, clip);
}

void AudioTrackController::publishAllMidiSequences()
{
    for (auto& track : midiTracks_)
        publishMidiSequence(*track);
}

void AudioTrackController::publishTrackAutomation(PlaybackTrack& track)
{
    std::sort(track.automation.begin(), track.automation.end(), [](const auto& first, const auto& second) {
        return first.timeSeconds < second.timeSeconds;
    });
    // Its clips' volume lanes, when they drive it, in place of its own.
    const auto& points = track.clipVolume ? *track.clipVolume : track.automation;
    auto published = std::make_shared<std::vector<GainAutomationPoint>>();
    published->reserve(points.size());
    for (const auto& point : points)
        published->push_back({ point.timeSeconds, point.valueDb,
                               static_cast<int>(point.curve),
                               point.curveAmount, point.handles });
    track.gainPanSource.setAutomation(std::move(published));
}

void AudioTrackController::publishTrackPluginAutomation(PlaybackTrack& track)
{
    auto published = std::make_shared<std::vector<PluginParameterAutomationLane>>();
    published->reserve(track.pluginAutomation.size());
    for (auto& lane : track.pluginAutomation) {
        std::sort(lane.points.begin(), lane.points.end(), [](const auto& first, const auto& second) {
            return first.timeSeconds < second.timeSeconds;
        });
        PluginParameterAutomationLane publishedLane;
        publishedLane.pluginIndex = lane.pluginIndex;
        publishedLane.parameterIndex = lane.parameterIndex;
        publishedLane.points.reserve(lane.points.size());
        for (const auto& point : lane.points)
            publishedLane.points.push_back({ point.timeSeconds,
                                              point.normalisedValue,
                                              static_cast<int>(point.curve),
                                              point.curveAmount, point.handles });
        published->push_back(std::move(publishedLane));
    }
    track.gainPanSource.setPluginAutomation(std::move(published));
}

cydaw::base::Result AudioTrackController::setTrackRouting(const std::vector<TrackRouting>& routing)
{
    // Kept by identity: a track that moves keeps its routing, one removed
    // leaves it, and the plan can be made again for a new latency.
    const auto keyOf = [this](const TrackRoute& route) -> std::optional<RoutingKey> {
        if (route.midi) {
            if (findMidiTrack(route.id) == nullptr)
                return std::nullopt;
            return RoutingKey { nullptr, route.id };
        }
        if (route.index < tracks_.size())
            return RoutingKey { tracks_[route.index].get(), 0 };
        return std::nullopt;
    };
    std::vector<KeptRouting> kept;
    for (const auto& entry : routing) {
        const auto track = keyOf(entry.track);
        if (!track)
            continue;
        KeptRouting keptEntry { *track, {} };
        for (const auto& out : entry.outputs) {
            KeptOutput output;
            output.gainDb = out.gainDb;
            output.inputBus = std::min<std::uint32_t>(out.inputBus, RoutedInputReceiver::maximumBuses - 1);
            output.preFader = out.preFader;
            output.hardwareBus = out.hardwareBus;
            output.hardwareAfterEffects = out.hardwareAfterEffects;
            output.instrumentBus = track->midi != 0 ? out.instrumentBus : 0;
            if (out.hardwareBus != 0) {
                const auto bus = virtualBusRouter_.bus(out.hardwareBus);
                if (!bus || bus->direction != VirtualBusDirection::output)
                    return cydaw::base::Result::fail("a track is routed to an output of the sound card that does not exist");
            } else if (out.destination) {
                const auto destination = keyOf(*out.destination);
                if (!destination || *destination == *track)
                    return cydaw::base::Result::fail("a track is routed into itself or into a track that does not exist");
                output.destination = destination;
            }
            keptEntry.outputs.push_back(output);
        }
        kept.push_back(std::move(keptEntry));
    }
    auto previous = std::exchange(routing_, std::move(kept));
    if (auto built = rebuildRouting(); built.failed()) {
        routing_ = std::move(previous);
        return built;
    }
    return cydaw::base::Result::ok();
}

cydaw::base::Result AudioTrackController::rebuildRouting()
{
    constexpr auto maximumDelay = LatencyCompensatingAudioSource::maximumDelaySamples;
    struct NodeOutput {
        std::optional<std::size_t> to; // none: the master (or a hardware output)
        float gain {};
        std::uint32_t bus {};
        bool preFader {};
        std::uint64_t hardware {};     // an output bus of the sound card
        bool hardwareAfterEffects {};  // joining it after its effects
        std::uint32_t instrumentBus {};
    };
    struct Node {
        RoutingKey key;
        PlaybackTrack* audio {};
        MidiPlaybackTrack* midi {};
        cydaw::audio::AudioSource* source {};
        RoutedInputReceiver* receiver {};
        GainPanAudioSource* fader {};
        LatencyCompensatingAudioSource* output {};
        int latency {};
        std::vector<NodeOutput> outputs;
    };
    // Every track, routed or not yet (that one goes to the master).
    std::vector<Node> nodes;
    std::vector<std::pair<RoutingKey, int>> latencies;
    for (auto& track : tracks_) {
        Node node;
        node.key = { track.get(), 0 };
        node.audio = track.get();
        node.source = &track->latencySource;
        node.receiver = &track->gainPanSource;
        node.fader = &track->gainPanSource;
        node.output = &track->latencySource;
        node.latency = track->gainPanSource.totalLatencySamples();
        latencies.emplace_back(node.key, node.latency);
        nodes.push_back(std::move(node));
    }
    for (auto& track : midiTracks_) {
        Node node;
        node.key = { nullptr, track->id };
        node.midi = track.get();
        node.source = &track->latencySource;
        node.receiver = &track->synth;
        node.fader = &track->gainPanSource;
        node.output = &track->latencySource;
        node.latency = track->gainPanSource.totalLatencySamples() + track->synth.effectLatencySamples();
        latencies.emplace_back(node.key, node.latency);
        nodes.push_back(std::move(node));
    }
    const auto nodeOf = [&nodes](const RoutingKey& key) -> std::optional<std::size_t> {
        for (std::size_t index = 0; index < nodes.size(); ++index)
            if (nodes[index].key == key)
                return index;
        return std::nullopt;
    };
    for (const auto& entry : routing_) {
        const auto from = nodeOf(entry.track);
        if (!from)
            continue;
        for (const auto& out : entry.outputs) {
            const auto gain = cydaw::audio::Decibels::decibelsToGain(cydaw::base::limit(-60.0f, 12.0f, out.gainDb), -60.0f);
            if (out.hardwareBus != 0) {
                // A bus removed since: that output went with it.
                if (const auto bus = virtualBusRouter_.bus(out.hardwareBus); bus && bus->direction == VirtualBusDirection::output)
                    nodes[*from].outputs.push_back({ std::nullopt, gain, 0, out.preFader, out.hardwareBus,
                                                     out.hardwareAfterEffects, out.instrumentBus });
                continue;
            }
            if (!out.destination) {
                nodes[*from].outputs.push_back({ std::nullopt, gain, 0, out.preFader, 0, false, out.instrumentBus });
                continue;
            }
            // A destination removed since: that output went with it.
            if (const auto to = nodeOf(*out.destination); to && *to != *from)
                nodes[*from].outputs.push_back({ *to, gain, out.inputBus, out.preFader, 0, false, out.instrumentBus });
        }
    }
    // Senders before what they are routed into; a loop has no such order.
    std::vector<int> incoming(nodes.size(), 0);
    for (const auto& node : nodes)
        for (const auto& out : node.outputs)
            if (out.to)
                ++incoming[*out.to];
    std::vector<std::size_t> order;
    std::vector<std::size_t> ready;
    for (std::size_t index = 0; index < nodes.size(); ++index)
        if (incoming[index] == 0)
            ready.push_back(index);
    while (!ready.empty()) {
        const auto index = ready.front();
        ready.erase(ready.begin());
        order.push_back(index);
        for (const auto& out : nodes[index].outputs)
            if (out.to && --incoming[*out.to] == 0)
                ready.push_back(*out.to);
    }
    if (order.size() != nodes.size())
        return cydaw::base::Result::fail("the routing makes a loop");

    // The latency each track's sound arrives with (the latest of what is
    // routed into it; its own sound waits for that) and leaves with (plus
    // its plugins'), and the latest path into the master.
    std::vector<int> arrival(nodes.size(), 0);
    std::vector<int> leaving(nodes.size(), 0);
    std::vector<int> levels(nodes.size(), 0);
    for (const auto index : order)
        for (const auto& out : nodes[index].outputs)
            if (out.to)
                levels[*out.to] = std::max(levels[*out.to], levels[index] + 1);
    std::ranges::stable_sort(order, {}, [&levels](const std::size_t index) { return levels[index]; });
    const auto routeArrival = [&](std::size_t index, const NodeOutput& out) {
        if (out.instrumentBus != 0 && nodes[index].midi)
            return std::min(maximumDelay, nodes[index].midi->synth.instrumentLatencySamples());
        return leaving[index];
    };
    auto masterArrival = 0;
    for (const auto index : order) {
        leaving[index] = std::min(maximumDelay, arrival[index] + std::max(0, nodes[index].latency));
        if (nodes[index].outputs.empty())
            masterArrival = std::max(masterArrival, leaving[index]);
        for (const auto& out : nodes[index].outputs) {
            if (out.to)
                arrival[*out.to] = std::max(arrival[*out.to], routeArrival(index, out));
            else
                masterArrival = std::max(masterArrival, routeArrival(index, out));
        }
    }

    // Each cable waits for the latest of what reaches its destination. What
    // all of a track's cables after its fader share is its own delay; the
    // rest, and a cable taken before the fader (ahead of that delay), get a
    // delay line of their own, kept while its length holds.
    std::vector<EdgeDelay> delays;
    const auto delayFor = [&](const cydaw::audio::AudioSource* from, const cydaw::audio::AudioSource* to, const std::uint32_t bus,
                              const bool preFader, const int samples, const int channels,
                              const std::uint32_t instrumentBus) -> std::shared_ptr<AudioDelayLine> {
        if (samples <= 0)
            return {};
        const auto taken = [&delays](const std::shared_ptr<AudioDelayLine>& line) {
            return std::any_of(delays.begin(), delays.end(), [&line](const EdgeDelay& edge) { return edge.line == line; });
        };
        for (const auto& existing : edgeDelays_)
            if (existing.from == from && existing.to == to && existing.bus == bus && existing.preFader == preFader
                && existing.instrumentBus == instrumentBus
                && existing.line->delaySamples() == samples && existing.line->channelCount() >= channels
                && !taken(existing.line)) {
                delays.push_back(existing);
                return existing.line;
            }
        auto line = std::make_shared<AudioDelayLine>();
        line->prepare(samples, channels);
        line->setDelaySamples(samples);
        delays.push_back({ from, to, bus, preFader, line, instrumentBus });
        return line;
    };
    std::vector<EdgeLevel> heardLevels;
    const auto levelOf = [&](const cydaw::audio::AudioSource* from, const cydaw::audio::AudioSource* to, const NodeOutput& out) {
        EdgeLevel edge { from, to, out.bus, out.preFader, out.instrumentBus, out.hardware, out.hardwareAfterEffects, {} };
        const auto same = [&edge](const EdgeLevel& other) {
            return other.from == edge.from && other.to == edge.to && other.bus == edge.bus && other.preFader == edge.preFader
                   && other.instrumentBus == edge.instrumentBus && other.hardware == edge.hardware && other.afterEffects == edge.afterEffects;
        };
        // (The second of two alike cables: a level of its own.)
        if (const auto kept = std::ranges::find_if(edgeLevels_, same); kept != edgeLevels_.end() && std::ranges::none_of(heardLevels, same))
            edge.heard = kept->heard;
        else
            edge.heard = std::make_shared<float>(-1.0f);
        heardLevels.push_back(edge);
        return edge.heard;
    };
    const auto formatOf = [](const Node& node) { return node.audio != nullptr ? node.audio->channelCount : 2; };
    auto plan = std::make_shared<TrackMixer::Plan>();
    // The output buses tracks go to directly, a slot each.
    const auto hardwareSlot = [this, &plan](const std::uint64_t busId, const bool afterEffects, int& channels) {
        channels = 2;
        if (const auto bus = virtualBusRouter_.bus(busId))
            channels = cydaw::base::limit(1, VirtualAudioBus::maximumChannels, bus->channels);
        for (std::size_t slot = 0; slot < plan->hardware.size(); ++slot)
            if (plan->hardware[slot].busId == busId && plan->hardware[slot].beforeEffects == !afterEffects)
                return static_cast<int>(slot);
        if (plan->hardware.size() >= TrackMixer::maximumDirectOutputs)
            return -1;
        plan->hardware.push_back({ busId, channels, !afterEffects });
        return static_cast<int>(plan->hardware.size() - 1);
    };
    routingEdges_.clear();
    for (const auto index : order) {
        auto& node = nodes[index];
        const auto cableDelay = [&](const NodeOutput& out) {
            return std::max(0, (out.to ? arrival[*out.to] : masterArrival) - routeArrival(index, out));
        };
        auto shared = node.outputs.empty() ? masterArrival - leaving[index] : -1;
        for (const auto& out : node.outputs)
            if (!out.preFader && out.instrumentBus == 0)
                shared = shared < 0 ? cableDelay(out) : std::min(shared, cableDelay(out));
        shared = std::max(0, shared);
        node.output->setDelaySamples(shared);
        if (node.audio != nullptr)
            node.audio->gainPanSource.setInputDelaySamples(arrival[index]);
        if (node.midi != nullptr)
            node.midi->synth.setInputDelaySamples(arrival[index]);
        node.fader->setSourceLatency(arrival[index] + (node.midi != nullptr ? node.midi->synth.effectLatencySamples() : 0));

        TrackMixer::Entry entry;
        entry.source = node.source;
        entry.receiver = node.receiver;
        entry.fader = node.fader;
        entry.channels = formatOf(node);
        entry.captureLatency = leaving[index] + shared;
        entry.level = levels[index];
        std::vector<const cydaw::audio::AudioSource*> destinations;
        auto preFader = false;
        for (const auto& out : node.outputs) {
            auto* to = out.to ? nodes[*out.to].source : nullptr;
            const auto own = cableDelay(out) - (out.preFader || out.instrumentBus != 0 ? 0 : shared);
            auto channels = out.to ? formatOf(nodes[*out.to]) : 2;
            auto hardware = -1;
            if (out.hardware != 0) {
                hardware = hardwareSlot(out.hardware, out.hardwareAfterEffects, channels);
                if (hardware < 0)
                    continue;
            }
            entry.outputs.push_back({ to, out.gain, out.bus, out.preFader,
                                      delayFor(node.source, to, out.bus, out.preFader, own,
                                               out.instrumentBus != 0 ? TrackMixer::maximumChannels : entry.channels,
                                               out.instrumentBus),
                                      channels, hardware, out.instrumentBus, levelOf(node.source, to, out) });
            preFader = preFader || (out.preFader && out.instrumentBus == 0);
            if (to != nullptr)
                destinations.push_back(to);
        }
        if (entry.fader != nullptr)
            entry.fader->setKeepPreFader(preFader);
        plan->entries.push_back(std::move(entry));
        routingEdges_.emplace_back(node.source, std::move(destinations));
    }
    edgeDelays_ = std::move(delays);
    edgeLevels_ = std::move(heardLevels);
    plannedLatencies_ = std::move(latencies);
    mixLatencySamples_.store(masterArrival, std::memory_order_release);
    masterOutput_.setMixLatency(masterArrival);
    mixerSource_.setPlan(std::move(plan));
    refreshTrackGains();
    return cydaw::base::Result::ok();
}

} // namespace cydaw::app
