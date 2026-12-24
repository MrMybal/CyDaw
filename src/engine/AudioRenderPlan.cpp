#include <cydaw/engine/AudioRenderPlan.h>
#include <cydaw/audio/FiniteGuard.h>
#include <cydaw/engine/EffectCatalogue.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <queue>
#include <unordered_set>

namespace cydaw::engine {

namespace {

// A stretch of a block: `frames` from `offset`.
AudioBlockView piece(const AudioBlockView& view, const std::uint32_t offset, const std::uint32_t frames) noexcept
{
    return { view.data != nullptr ? view.data + offset : nullptr, view.channelCount, frames, view.channelStride };
}

// While a node's values glide, it processes this many frames at a time.
constexpr std::uint32_t kGlidePiece = 32;

// The loudest sample of a channel.
float peak(const float* const samples, const std::uint32_t frames) noexcept
{
    auto loudest = 0.0f;
    for (std::uint32_t frame = 0; frame < frames; ++frame)
        loudest = std::max(loudest, std::abs(samples[frame]));
    return loudest;
}

// Whether a block holds only numbers.
bool finite(const AudioBlockView& view) noexcept
{
    for (std::uint32_t channel = 0; channel < view.channelCount; ++channel)
        if (!cydaw::audio::allFinite(view.channel(channel), view.frameCount))
            return false;
    return true;
}

// From 0 to 1 with no corner at either end.
float eased(const std::uint32_t at, const std::uint32_t length) noexcept
{
    if (at >= length)
        return 1.0f;
    const auto place = static_cast<float>(at) / static_cast<float>(length);
    return place * place * (3.0f - 2.0f * place);
}

// `signal` added to `into`, at `gain` (turned around: 1 - gain) sample by
// sample.
void addFaded(const AudioBlockView into, const AudioBlockView signal, const float* const gain, const bool turned) noexcept
{
    const auto channels = std::min(into.channelCount, signal.channelCount);
    for (std::uint32_t channel = 0; channel < channels; ++channel) {
        auto* to = into.channel(channel);
        const auto* from = signal.channel(channel);
        for (std::uint32_t frame = 0; frame < into.frameCount; ++frame)
            to[frame] += from[frame] * (turned ? 1.0f - gain[frame] : gain[frame]);
    }
}

// From `before` to `after` along `gain`; the two the same, that very sound.
void addCrossed(const AudioBlockView into, const AudioBlockView before, const AudioBlockView after, const float* const gain) noexcept
{
    const auto channels = std::min({ into.channelCount, before.channelCount, after.channelCount });
    for (std::uint32_t channel = 0; channel < channels; ++channel) {
        auto* to = into.channel(channel);
        const auto* was = before.channel(channel);
        const auto* is = after.channel(channel);
        for (std::uint32_t frame = 0; frame < into.frameCount; ++frame)
            to[frame] += was[frame] + (is[frame] - was[frame]) * gain[frame];
    }
}

} // namespace

void AudioRenderPlan::process(const AudioBlockView input,
                              const AudioBlockView output,
                              const ProcessContext& context) noexcept
{
    process(input, nullptr, 0, output, context);
}

void AudioRenderPlan::process(const AudioBlockView input, const AudioBlockView* const extraInputs, const std::size_t extraCount,
                              const AudioBlockView output, const ProcessContext& context) noexcept
{
    const auto frames = std::min({ input.frameCount, output.frameCount, spec_.maximumBlockSize });
    clearAudio({ output.data, output.channelCount, frames, output.channelStride });
    auto loudestInside = 0.0f;
    const auto changing = changing_;
    const auto closing = closing_;
    if (changing || closing)
        drawFades(frames);

    for (std::size_t index = 0; index < nodes_.size(); ++index) {
        auto& node = nodes_[index];
        if (node.gone && !changing)
            continue;
        const auto nodeInput = node.inputBuffer.view(frames);
        const auto nodeOutput = node.outputBuffer.view(frames);
        clearAudio(nodeInput);
        for (auto& bus : node.inputBuses)
            bus.buffer.clear(frames);
        if (node.receivesExternalInput) {
            if (node.externalBus == 0) {
                copyAudio(nodeInput, { input.data, input.channelCount, frames, input.channelStride });
            } else if (node.externalBus - 1 < extraCount && extraInputs != nullptr) {
                const auto& extra = extraInputs[node.externalBus - 1];
                if (extra.data != nullptr && extra.frameCount >= frames)
                    copyAudio(nodeInput, { extra.data, extra.channelCount, frames, extra.channelStride });
            }
            // What comes from outside (a hosted plug-in before the graph)
            // must not reach a filter's memory if it is not a number.
            if (!finite(nodeInput))
                clearAudio(nodeInput);
            if (changing && node.fresh)
                for (std::uint32_t channel = 0; channel < nodeInput.channelCount; ++channel)
                    for (std::uint32_t frame = 0; frame < frames; ++frame)
                        nodeInput.channel(channel)[frame] *= open_[frame];
        }
        // The latest of what reaches the node; what comes sooner waits for
        // it, so a dry path meets a look-ahead's output in time.
        // (What the plan before gave it keeps the wait it had there.)
        auto arrival = std::uint32_t {};
        for (const auto& predecessor : node.predecessors)
            if (predecessor.wire != Wire::leaving && predecessor.wire != Wire::outgoing)
                arrival = std::max(arrival, nodeLatency_[predecessor.sourceNodeIndex]);
        for (const auto& predecessor : node.predecessors) {
            const auto goes = predecessor.wire == Wire::leaving || predecessor.wire == Wire::outgoing;
            if (goes && !changing)
                continue;
            const auto produced = nodes_[predecessor.sourceNodeIndex].outputBuffer.view(frames);
            auto signal = produced;
            if (predecessor.delayLine != noDelay)
                signal = waitIn(delayLines_[predecessor.delayLine], produced, arrival - nodeLatency_[predecessor.sourceNodeIndex]);
            auto held = produced;
            if (changing && predecessor.heldLine != nullptr)
                held = waitIn(*predecessor.heldLine, produced, predecessor.heldWait);
            const auto give = [&](const AudioBlockView into) noexcept {
                if (!changing) {
                    if (closing && predecessor.wire == Wire::closing)
                        addFaded(into, signal, fade_.data(), true);
                    else
                        addAudio(into, signal);
                    return;
                }
                switch (predecessor.wire) {
                case Wire::steady:
                    if (predecessor.heldDestination >= 0
                        && (predecessor.heldLine != nullptr || predecessor.delayLine != noDelay))
                        addCrossed(into, held, signal, fade_.data());
                    else
                        addAudio(into, signal);
                    break;
                case Wire::opening:
                    addFaded(into, signal, open_.data(), false);
                    break;
                case Wire::entering:
                    addFaded(into, signal, fade_.data(), false);
                    break;
                case Wire::leaving:
                    addFaded(into, held, fade_.data(), true);
                    break;
                case Wire::outgoing:
                    addAudio(into, held);
                    break;
                case Wire::closing:
                    break;
                }
            };
            give(nodeInput);
            const auto bus = std::find_if(
                node.inputBuses.begin(), node.inputBuses.end(),
                [&predecessor](const RuntimeNode::InputBus& value) {
                    return value.portId == predecessor.destinationPort;
                });
            if (bus != node.inputBuses.end())
                give(bus->buffer.view(frames));
        }

        clearAudio(nodeOutput);
        auto& processor = *node.processor;
        const auto unheardYet = changing && changeAt_ + frames <= changeHold_;
        const auto run = [&node, &processor, nodeInput, nodeOutput, frames, changing, unheardYet](
                             const std::uint32_t offset, const std::uint32_t count, const ProcessContext& at) noexcept {
            if (node.multiBusProcessor != nullptr) {
                auto there = std::size_t {};
                for (auto& bus : node.inputBuses)
                    if (!(bus.leaving && !changing) && !(bus.entering && unheardYet))
                        node.inputBusViews[there++] = { bus.portId, piece(bus.buffer.view(frames), offset, count) };
                node.multiBusProcessor->processAudioBuses(std::span<const AudioInputBusView>(node.inputBusViews.data(), there),
                                                          piece(nodeOutput, offset, count), at);
            } else {
                processor.process(piece(nodeInput, offset, count), piece(nodeOutput, offset, count), at);
            }
        };
        if (!processor.valuesGliding()) {
            run(0, frames, context);
        } else {
            // A knob being turned: short pieces, its values a little
            // further each, so the change is heard as a slope, not a jump.
            const auto playing = context.transport.state == PlaybackState::playing
                                 || context.transport.state == PlaybackState::recording;
            for (std::uint32_t offset = 0; offset < frames; offset += kGlidePiece) {
                const auto count = std::min(kGlidePiece, frames - offset);
                processor.glideValues(count, spec_.sampleRate);
                auto at = context;
                if (playing && offset > 0) {
                    at.transport.samplePosition += offset;
                    at.transport.quarterNotePosition += static_cast<double>(offset) / spec_.sampleRate
                                                        * context.transport.beatsPerMinute / 60.0;
                }
                run(offset, count, at);
            }
        }
        // A node that lost its numbers (a filter driven out of its range)
        // would give them no more: it starts again from silence, and
        // nothing after it hears of it.
        if (!finite(nodeOutput)) {
            clearAudio(nodeOutput);
            processor.reset();
            repairs_.fetch_add(1, std::memory_order_relaxed);
        }
        if (!node.gone)
            nodeLatency_[index] = std::min(maximumLatency_, arrival + std::min(node.processor->latencySamples(),
                                                                               node.processor->maximumLatencySamples()));
        // Of a node switched off, what it would have given.
        if (bypasses_ != nullptr && bypasses_[index].mix > 0.0f)
            for (std::uint32_t channel = 0; channel < nodeOutput.channelCount; ++channel)
                loudestInside = std::max(loudestInside, peak(nodeOutput.channel(channel), frames));
        if (bypasses_ != nullptr
            && (anyBypass_.load(std::memory_order_relaxed) || bypasses_[index].mix > 0.0f
                || bypasses_[index].ring.maximumFrameCount() > 1))
            bypass(index, frames);
        // How loud it came out, for the meters.
        if (peaks_ != nullptr) {
            const auto produced = nodes_[index].outputBuffer.view(frames);
            auto block = 0.0f;
            for (std::uint32_t channel = 0; channel < std::min<std::uint32_t>(2, produced.channelCount); ++channel) {
                const auto loudest = peak(produced.channel(channel), frames);
                auto& kept = peaks_[index * 2 + channel];
                if (loudest > kept.load(std::memory_order_relaxed))
                    kept.store(loudest, std::memory_order_relaxed);
                block = std::max(block, loudest);
            }
            if (levels_ != nullptr)
                levels_[index].store(block, std::memory_order_relaxed);
            loudestInside = std::max(loudestInside, block);
        }
    }
    loudestInside_ = loudestInside;

    const AudioBlockView heard { output.data, output.channelCount, frames, output.channelStride };
    const auto own = nodes_[outputNodeIndex_].outputBuffer.view(frames);
    if (closing && closesOutput_)
        addFaded(heard, own, fade_.data(), true);
    else if (changing && change_->outputBefore >= 0)
        addCrossed(heard, nodes_[static_cast<std::size_t>(change_->outputBefore)].outputBuffer.view(frames), own, fade_.data());
    else if (changing && change_->closesOutput)
        addFaded(heard, own, fade_.data(), false);
    else
        copyAudio(heard, own);
    if (changing || closing)
        changeAt_ += frames;
    // (A plan that closes stays closed: the next one starts.)
    if (changing && changeAt_ >= changeHold_ + changeFade_)
        settle();
}

AudioBlockView AudioRenderPlan::waitIn(DelayLine& line, const AudioBlockView signal, const std::uint32_t longest) noexcept
{
    const auto frames = signal.frameCount;
    const auto size = line.ring.maximumFrameCount();
    const auto wait = std::min(longest, size - 1);
    const auto ring = line.ring.view(size);
    const auto delayed = line.scratch.view(frames);
    const auto channels = std::min({ ring.channelCount, delayed.channelCount, signal.channelCount });
    for (std::uint32_t channel = 0; channel < channels; ++channel) {
        const auto* from = signal.channel(channel);
        auto* stored = ring.channel(channel);
        auto* to = delayed.channel(channel);
        auto write = line.write;
        for (std::uint32_t frame = 0; frame < frames; ++frame) {
            stored[write] = from[frame];
            to[frame] = stored[write >= wait ? write - wait : write + size - wait];
            if (++write == size)
                write = 0;
        }
    }
    line.write = (line.write + frames) % size;
    return delayed;
}

void AudioRenderPlan::drawFades(const std::uint32_t frames) noexcept
{
    const auto opened = static_cast<std::uint32_t>(std::max(1.0, takeover::openSeconds * spec_.sampleRate));
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        const auto at = changeAt_ + frame + 1;
        open_[frame] = eased(at, opened);
        fade_[frame] = at <= changeHold_ ? 0.0f : eased(at - changeHold_, changeFade_);
    }
}

void AudioRenderPlan::takeOver() noexcept
{
    if (change_ == nullptr || changing_ || settled_.load(std::memory_order_relaxed))
        return;
    auto& before = *change_->before;
    // (What a switched-off node let through is no longer here: silence.)
    const auto place = [this](const std::int32_t was) {
        if (was < 0)
            return was;
        const auto here = change_->now[static_cast<std::size_t>(was)];
        return here >= 0 ? here : -2;
    };
    for (std::size_t index = 0; index < nodes_.size(); ++index) {
        const auto was = change_->was[index];
        if (was < 0)
            continue;
        const auto there = static_cast<std::size_t>(was);
        nodeLatency_[index] = before.nodeLatency_[there];
        levels_[index].store(before.levels_[there].load(std::memory_order_relaxed), std::memory_order_relaxed);
        auto& now = bypasses_[index];
        auto& then = before.bypasses_[there];
        now.mix = then.mix;
        now.from = place(then.from);
        if (nodes_[index].gone)
            now.wanted.store(place(then.wanted.load(std::memory_order_relaxed)), std::memory_order_relaxed);
        if (now.ring.maximumFrameCount() == then.ring.maximumFrameCount() && now.ring.channelCount() == then.ring.channelCount()) {
            std::swap(now.ring, then.ring);
            now.write = then.write;
        }
    }
    for (auto& node : nodes_)
        for (auto& predecessor : node.predecessors) {
            if (predecessor.heldLine == nullptr || predecessor.heldSource < 0 || predecessor.heldDestination < 0)
                continue;
            auto arrival = std::uint32_t {};
            for (const auto& other : before.nodes_[static_cast<std::size_t>(predecessor.heldDestination)].predecessors)
                if (other.wire != Wire::leaving && other.wire != Wire::outgoing)
                    arrival = std::max(arrival, before.nodeLatency_[other.sourceNodeIndex]);
            predecessor.heldWait = arrival - std::min(arrival, before.nodeLatency_[static_cast<std::size_t>(predecessor.heldSource)]);
        }
    if (change_->unheard) {
        settle();
        return;
    }
    changing_ = true;
    changeAt_ = 0;
    changeHold_ = change_->hold;
    changeFade_ = static_cast<std::uint32_t>(std::max(1.0, takeover::fadeSeconds * spec_.sampleRate));
}

void AudioRenderPlan::settle() noexcept
{
    changing_ = false;
    settled_.store(true, std::memory_order_release);
}

bool AudioRenderPlan::closeFor(const AudioRenderPlan& next, const std::uint32_t frames) noexcept
{
    if (next.change_ == nullptr || frames == 0)
        return false;
    if (!closing_) {
        // Whole blocks: the next plan starts at a block's first sample.
        const auto least = static_cast<std::uint32_t>(std::max(1.0, takeover::closeSeconds * spec_.sampleRate));
        closing_ = true;
        changeAt_ = 0;
        changeHold_ = 0;
        changeFade_ = (least + frames - 1) / frames * frames;
        closesOutput_ = next.change_->closesOutput;
        for (const auto& [node, wire] : next.change_->closing)
            nodes_[node].predecessors[wire].wire = Wire::closing;
        return true;
    }
    return changeAt_ < changeFade_;
}

void AudioRenderPlan::mainInput(const std::size_t index, const AudioBlockView into) noexcept
{
    const auto frames = into.frameCount;
    auto& node = nodes_[index];
    copyAudio(into, node.inputBuffer.view(frames));
    for (auto& bus : node.inputBuses) {
        if (bus.portId != effectSidechainPortId)
            continue;
        const auto key = bus.buffer.view(frames);
        const auto channels = std::min(into.channelCount, key.channelCount);
        for (std::uint32_t channel = 0; channel < channels; ++channel) {
            auto* to = into.channel(channel);
            const auto* from = key.channel(channel);
            for (std::uint32_t frame = 0; frame < frames; ++frame)
                to[frame] -= from[frame];
        }
    }
}

void AudioRenderPlan::bypass(const std::size_t index, const std::uint32_t frames) noexcept
{
    auto& state = bypasses_[index];
    const auto wanted = state.wanted.load(std::memory_order_relaxed);
    if (wanted != -1)
        state.from = wanted;
    const auto target = wanted != -1 ? 1.0f : 0.0f;
    // A node with a latency keeps its line filled while it plays, so what
    // passes when it is switched off comes in step at once.
    const auto size = state.ring.maximumFrameCount();
    if (state.mix == 0.0f && target == 0.0f && size <= 1)
        return;
    // What passes instead: the input of the node it starts from, held back
    // as long as this one's own latency (a node's own input only: a module's
    // inner latency is not made up).
    const auto source = state.from >= 0 ? state.from : (size > 1 ? static_cast<std::int32_t>(index) : -1);
    const auto dry = bypassScratch_.view(frames);
    clearAudio(dry);
    if (source >= 0 && static_cast<std::size_t>(source) < nodes_.size()) {
        mainInput(static_cast<std::size_t>(source), dry);
        if (size > 1) {
            auto& processor = *nodes_[index].processor;
            const auto wait = std::min(std::min(processor.latencySamples(), processor.maximumLatencySamples()), size - 1);
            const auto ring = state.ring.view(size);
            const auto channels = std::min(ring.channelCount, dry.channelCount);
            for (std::uint32_t channel = 0; channel < channels; ++channel) {
                auto* stored = ring.channel(channel);
                auto* signal = dry.channel(channel);
                auto write = state.write;
                for (std::uint32_t frame = 0; frame < frames; ++frame) {
                    stored[write] = signal[frame];
                    signal[frame] = stored[write >= wait ? write - wait : write + size - wait];
                    if (++write == size)
                        write = 0;
                }
            }
            state.write = (state.write + frames) % size;
        }
    }
    if (state.mix == 0.0f && target == 0.0f)
        return;
    // Across ten milliseconds, sample by sample.
    const auto step = static_cast<float>(1.0 / std::max(1.0, 0.01 * spec_.sampleRate));
    const auto output = nodes_[index].outputBuffer.view(frames);
    const auto channels = std::min(output.channelCount, dry.channelCount);
    auto mix = state.mix;
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        mix = target > mix ? std::min(target, mix + step) : std::max(target, mix - step);
        for (std::uint32_t channel = 0; channel < channels; ++channel) {
            auto& sample = output.channel(channel)[frame];
            sample += (dry.channel(channel)[frame] - sample) * mix;
        }
    }
    state.mix = mix;
}

void AudioRenderPlan::takePeaks(const NodeId* nodes, const std::size_t count, float* left, float* right) noexcept
{
    for (std::size_t at = 0; at < count; ++at) {
        left[at] = 0.0f;
        right[at] = 0.0f;
        if (peaks_ == nullptr)
            continue;
        for (std::size_t index = 0; index < nodes_.size(); ++index) {
            if (nodes_[index].id != nodes[at])
                continue;
            left[at] = peaks_[index * 2].exchange(0.0f, std::memory_order_relaxed);
            right[at] = nodes_[index].outputBuffer.channelCount() > 1 ? peaks_[index * 2 + 1].exchange(0.0f, std::memory_order_relaxed)
                                                                      : left[at];
            break;
        }
    }
}

int AudioRenderPlan::nodeIndex(const NodeId node) const noexcept
{
    for (std::size_t index = 0; index < nodes_.size(); ++index)
        if (nodes_[index].id == node)
            return static_cast<int>(index);
    return -1;
}

float AudioRenderPlan::lastLevel(const int index) const noexcept
{
    return levels_ != nullptr && index >= 0 && static_cast<std::size_t>(index) < nodes_.size()
               ? levels_[static_cast<std::size_t>(index)].load(std::memory_order_relaxed)
               : 0.0f;
}

std::size_t AudioRenderPlan::readings(const NodeId node, float* into, const std::size_t count) const noexcept
{
    for (const auto& candidate : nodes_)
        if (candidate.id == node)
            return candidate.processor != nullptr ? candidate.processor->readings(into, count) : 0;
    return 0;
}

void AudioRenderPlan::setBypasses(const std::span<const BypassedNode> bypassed) noexcept
{
    if (bypasses_ == nullptr)
        return;
    const auto indexOf = [this](const NodeId id) -> std::int32_t {
        for (std::size_t index = 0; index < nodes_.size(); ++index)
            if (nodes_[index].id == id)
                return static_cast<std::int32_t>(index);
        return -1;
    };
    auto any = false;
    for (std::size_t index = 0; index < nodes_.size(); ++index) {
        // What only the plan before had keeps the switch it had.
        if (nodes_[index].gone)
            continue;
        auto wanted = std::int32_t { -1 };
        for (const auto& entry : bypassed) {
            if (entry.node != nodes_[index].id)
                continue;
            const auto from = entry.from == 0 ? -2 : indexOf(entry.from);
            wanted = from == -1 ? static_cast<std::int32_t>(index) : from;
        }
        any = any || wanted != -1;
        bypasses_[index].wanted.store(wanted, std::memory_order_relaxed);
    }
    anyBypass_.store(any, std::memory_order_release);
}

void AudioRenderPlan::settleBypasses() noexcept
{
    if (bypasses_ == nullptr)
        return;
    for (std::size_t index = 0; index < nodes_.size(); ++index) {
        auto& state = bypasses_[index];
        const auto wanted = state.wanted.load(std::memory_order_relaxed);
        state.mix = wanted != -1 ? 1.0f : 0.0f;
        state.from = wanted;
    }
}

std::shared_ptr<AudioProcessor> AudioRenderPlan::processor(const NodeId node) const noexcept
{
    for (const auto& candidate : nodes_)
        if (candidate.id == node)
            return candidate.processor;
    return {};
}

bool AudioRenderPlan::lastSignals(const NodeId node, const std::uint32_t frameCount, AudioBlockView& input,
                                  AudioBlockView& output) noexcept
{
    const auto frames = std::min(frameCount, spec_.maximumBlockSize);
    for (auto& candidate : nodes_)
        if (candidate.id == node) {
            input = candidate.inputBuffer.view(frames);
            output = candidate.outputBuffer.view(frames);
            return true;
        }
    return false;
}

void AudioRenderPlan::reset() noexcept
{
    for (auto& node : nodes_) {
        if (node.gone)
            continue;
        node.processor->reset();
        node.inputBuffer.clear(spec_.maximumBlockSize);
        node.outputBuffer.clear(spec_.maximumBlockSize);
    }
    for (auto& line : delayLines_) {
        line.ring.clear(line.ring.maximumFrameCount());
        line.write = 0;
    }
    if (change_ != nullptr)
        settle();
    // What waits in a switched-off node's line is the past too.
    if (bypasses_ != nullptr)
        for (std::size_t index = 0; index < nodes_.size(); ++index) {
            bypasses_[index].ring.clear(bypasses_[index].ring.maximumFrameCount());
            bypasses_[index].write = 0;
        }
}

std::uint32_t AudioRenderPlan::latencySamples() const noexcept
{
    // The nodes are in processing order: a node's sources come before it.
    // Not the audio thread's own figures (nodeLatency_), which it is writing.
    // An exported plug-in asks from its audio thread: a graph of a usual
    // size is worked out on the stack.
    if (maximumLatency_ == 0)
        return 0;
    std::array<std::uint32_t, 512> few;
    std::vector<std::uint32_t> many;
    auto* latencies = few.data();
    if (nodes_.size() > few.size()) {
        try {
            many.resize(nodes_.size());
        } catch (...) {
            return maximumLatency_;
        }
        latencies = many.data();
    }
    for (std::size_t index = 0; index < nodes_.size(); ++index) {
        latencies[index] = 0;
        if (nodes_[index].gone)
            continue;
        auto arrival = std::uint32_t {};
        for (const auto& predecessor : nodes_[index].predecessors)
            if (predecessor.wire != Wire::leaving && predecessor.wire != Wire::outgoing)
                arrival = std::max(arrival, latencies[predecessor.sourceNodeIndex]);
        const auto& processor = *nodes_[index].processor;
        latencies[index] = std::min(maximumLatency_, arrival + std::min(processor.latencySamples(), processor.maximumLatencySamples()));
    }
    return latencies[outputNodeIndex_];
}

const ProcessSpec& AudioRenderPlan::spec() const noexcept { return spec_; }
std::size_t AudioRenderPlan::nodeCount() const noexcept
{
    return static_cast<std::size_t>(std::count_if(nodes_.begin(), nodes_.end(), [](const RuntimeNode& node) { return !node.gone; }));
}

std::size_t AudioRenderPlan::connectionCount() const noexcept
{
    auto count = std::size_t {};
    for (const auto& node : nodes_)
        count += static_cast<std::size_t>(std::count_if(
            node.predecessors.begin(), node.predecessors.end(),
            [](const RuntimeConnection& wire) { return wire.wire != Wire::leaving && wire.wire != Wire::outgoing; }));
    return count;
}

std::size_t AudioRenderPlan::inputBusCount(const NodeId node) const noexcept
{
    const auto found = std::find_if(
        nodes_.begin(), nodes_.end(), [node](const RuntimeNode& value) {
            return value.id == node;
        });
    return found == nodes_.end() ? 0
                                 : static_cast<std::size_t>(std::count_if(found->inputBuses.begin(), found->inputBuses.end(),
                                                                          [](const RuntimeNode::InputBus& bus) { return !bus.leaving; }));
}

bool AudioRenderPlan::hasConnection(const NodeId source,
                                    const std::uint64_t sourcePort,
                                    const NodeId destination,
                                    const std::uint64_t destinationPort) const noexcept
{
    const auto node = std::find_if(
        nodes_.begin(), nodes_.end(), [destination](const RuntimeNode& value) {
            return value.id == destination;
        });
    if (node == nodes_.end())
        return false;
    return std::any_of(
        node->predecessors.begin(), node->predecessors.end(),
        [source, sourcePort, destinationPort](const RuntimeConnection& value) {
            return value.wire != Wire::leaving && value.sourceNodeId == source
                   && value.sourcePort == sourcePort
                   && value.destinationPort == destinationPort;
        });
}

RenderPlanError AudioRenderPlanBuilder::addNode(const NodeId id,
                                                 std::shared_ptr<AudioProcessor> processor,
                                                 const bool receivesExternalInput,
                                                 const std::uint32_t externalBus,
                                                 const bool prepared)
{
    if (id == 0 || processor == nullptr)
        return RenderPlanError::invalidNode;
    if (nodes_.contains(id))
        return RenderPlanError::duplicateNode;
    nodes_.emplace(id, BuildNode { std::move(processor), receivesExternalInput, externalBus, prepared });
    return RenderPlanError::none;
}

RenderPlanError AudioRenderPlanBuilder::connect(
    const NodeId source, const NodeId destination,
    const std::uint64_t sourcePort, const std::uint64_t destinationPort)
{
    if (!nodes_.contains(source) || !nodes_.contains(destination))
        return RenderPlanError::missingNode;
    const BuildConnection connection { source, destination, sourcePort,
                                       destinationPort };
    if (std::find(connections_.begin(), connections_.end(), connection) != connections_.end())
        return RenderPlanError::duplicateConnection;
    connections_.push_back(connection);
    return RenderPlanError::none;
}

void AudioRenderPlanBuilder::follow(AudioRenderPlan& before, std::vector<std::pair<NodeId, NodeId>> same)
{
    before_ = &before;
    same_ = std::move(same);
}

RenderPlanResult AudioRenderPlanBuilder::compile(const ProcessSpec spec, const NodeId outputNodeId)
{
    if (!std::isfinite(spec.sampleRate) || spec.sampleRate <= 0.0
        || spec.maximumBlockSize == 0 || spec.channelCount == 0)
        return { RenderPlanError::invalidSpec, "The audio process specification is invalid", nullptr };
    if (!nodes_.contains(outputNodeId))
        return { RenderPlanError::missingOutput, "The output node does not exist", nullptr };

    using Wire = AudioRenderPlan::Wire;
    // A cable as the plan holds it, with its place in the plan before.
    struct PlanWire {
        BuildConnection cable;
        Wire wire { Wire::steady };
        std::int32_t heldSource { -1 };
        std::int32_t heldDestination { -1 };
        AudioRenderPlan::DelayLine* heldLine {};
    };
    std::vector<PlanWire> wires;
    wires.reserve(connections_.size());
    for (const auto& connection : connections_)
        wires.push_back({ connection });

    // The nodes in processing order: a node after its sources, the lowest id
    // first. Shorter than the nodes when the cables make a loop.
    const auto ordered = [](const std::vector<NodeId>& nodes, const std::vector<PlanWire>& cables) {
        std::unordered_map<NodeId, std::size_t> incoming;
        std::unordered_map<NodeId, std::vector<NodeId>> outgoing;
        for (const auto id : nodes)
            incoming.emplace(id, 0);
        for (const auto& [cable, wire, source, destination, line] : cables) {
            (void) wire, (void) source, (void) destination, (void) line;
            ++incoming[cable.destination];
            outgoing[cable.source].push_back(cable.destination);
        }
        std::priority_queue<NodeId, std::vector<NodeId>, std::greater<>> ready;
        for (const auto& [id, count] : incoming)
            if (count == 0) ready.push(id);
        std::vector<NodeId> order;
        order.reserve(nodes.size());
        while (!ready.empty()) {
            const auto id = ready.top();
            ready.pop();
            order.push_back(id);
            for (const auto destination : outgoing[id])
                if (--incoming[destination] == 0) ready.push(destination);
        }
        return order;
    };
    std::vector<NodeId> live;
    live.reserve(nodes_.size());
    for (const auto& [id, unused] : nodes_) {
        (void) unused;
        live.push_back(id);
    }
    auto processingOrder = ordered(live, wires);
    if (processingOrder.size() != nodes_.size())
        return { RenderPlanError::cycleDetected, "The render graph contains a cycle", nullptr };

    // ---- What the plan before leaves behind ----
    std::unique_ptr<AudioRenderPlan::Change> change;
    // A node of the plan before that plays on in this one a moment, by its
    // place there; its id here is out of the way of any other.
    constexpr auto goneIds = NodeId { 1 } << 63;
    std::unordered_map<NodeId, std::int32_t> placeBefore;
    std::unordered_set<std::int32_t> gone;
    auto entersFresh = false;
    if (before_ != nullptr && before_->spec_ == spec) {
        change = std::make_unique<AudioRenderPlan::Change>();
        change->before = before_;
        std::unordered_map<NodeId, std::int32_t> indices;
        for (std::size_t index = 0; index < before_->nodes_.size(); ++index)
            if (!before_->nodes_[index].gone)
                indices.emplace(before_->nodes_[index].id, static_cast<std::int32_t>(index));
        // Each node there: its id here, 0 when it does not go on.
        std::vector<NodeId> heir(before_->nodes_.size());
        for (const auto& [id, was] : same_)
            if (const auto found = indices.find(was); found != indices.end() && nodes_.contains(id)
                && heir[static_cast<std::size_t>(found->second)] == 0 && !placeBefore.contains(id)) {
                heir[static_cast<std::size_t>(found->second)] = id;
                placeBefore.emplace(id, found->second);
            }
        const auto idOf = [&heir](const std::int32_t place) {
            const auto id = heir[static_cast<std::size_t>(place)];
            return id != 0 ? id : goneIds + static_cast<NodeId>(place);
        };
        for (auto& wire : wires)
            wire.wire = !placeBefore.contains(wire.cable.destination) ? Wire::opening : Wire::entering;

        // The cables there: kept, or on their way out.
        std::vector<PlanWire> old;
        std::vector<std::pair<std::size_t, std::size_t>> oldPlaces;
        for (std::size_t index = 0; index < before_->nodes_.size(); ++index) {
            const auto& node = before_->nodes_[index];
            if (node.gone)
                continue;
            for (std::size_t at = 0; at < node.predecessors.size(); ++at) {
                const auto& cable = node.predecessors[at];
                if (cable.wire == Wire::leaving || cable.wire == Wire::outgoing)
                    continue;
                PlanWire was;
                was.heldSource = static_cast<std::int32_t>(cable.sourceNodeIndex);
                was.heldDestination = static_cast<std::int32_t>(index);
                was.heldLine = cable.delayLine != AudioRenderPlan::noDelay ? &before_->delayLines_[cable.delayLine] : nullptr;
                was.cable = { idOf(was.heldSource), idOf(was.heldDestination), cable.sourcePort, cable.destinationPort };
                was.wire = heir[index] != 0 ? Wire::leaving : Wire::outgoing;
                const auto stays = std::find_if(wires.begin(), wires.end(),
                                                [&was](const PlanWire& wire) { return wire.cable == was.cable; });
                if (stays != wires.end()) {
                    stays->wire = Wire::steady;
                    stays->heldSource = was.heldSource;
                    stays->heldDestination = was.heldDestination;
                    stays->heldLine = was.heldLine;
                    continue;
                }
                old.push_back(was);
                oldPlaces.emplace_back(index, at);
            }
        }

        const auto outputThere = static_cast<std::int32_t>(before_->outputNodeIndex_);
        const auto otherOutput = heir[before_->outputNodeIndex_] != outputNodeId;
        // What goes and is still heard: the way back up from the cables that
        // leave a node that stays, and from an output that is no longer one.
        std::vector<std::int32_t> toVisit;
        const auto keepSounding = [&](const std::int32_t place) {
            if (place >= 0 && heir[static_cast<std::size_t>(place)] == 0 && gone.insert(place).second)
                toVisit.push_back(place);
        };
        for (const auto& wire : old)
            if (wire.wire == Wire::leaving)
                keepSounding(wire.heldSource);
        if (otherOutput)
            keepSounding(outputThere);
        while (!toVisit.empty()) {
            const auto place = toVisit.back();
            toVisit.pop_back();
            for (const auto& wire : old)
                if (wire.heldDestination == place)
                    keepSounding(wire.heldSource);
            // Switched off, it gives out what another received.
            const auto& bypass = before_->bypasses_[static_cast<std::size_t>(place)];
            keepSounding(bypass.wanted.load(std::memory_order_relaxed));
        }

        auto both = wires;
        for (const auto& wire : old)
            if (wire.wire == Wire::leaving || gone.contains(wire.heldDestination))
                both.push_back(wire);
        auto all = live;
        for (const auto place : gone)
            all.push_back(goneIds + static_cast<NodeId>(place));
        auto order = ordered(all, both);
        if (order.size() == all.size()) {
            processingOrder = std::move(order);
            wires = std::move(both);
        } else {
            // Together they would make a loop: one after the other.
            change->afterFade = true;
            change->closesOutput = otherOutput;
            for (std::size_t index = 0; index < old.size(); ++index)
                change->closing.push_back(oldPlaces[index]);
            gone.clear();
        }
        change->was.assign(processingOrder.size(), -1);
        change->now.assign(before_->nodes_.size(), -1);
        for (std::size_t index = 0; index < processingOrder.size(); ++index) {
            const auto id = processingOrder[index];
            auto place = std::int32_t { -1 };
            if (id >= goneIds)
                place = static_cast<std::int32_t>(id - goneIds);
            else if (const auto found = placeBefore.find(id); found != placeBefore.end())
                place = found->second;
            change->was[index] = place;
            if (place >= 0)
                change->now[static_cast<std::size_t>(place)] = static_cast<std::int32_t>(index);
        }
        if (otherOutput && !change->afterFade)
            change->outputBefore = change->now[static_cast<std::size_t>(outputThere)];
        for (const auto& wire : wires)
            entersFresh = entersFresh || (wire.wire == Wire::entering && !placeBefore.contains(wire.cable.source));
        entersFresh = entersFresh || (otherOutput && !placeBefore.contains(outputNodeId));
        change->unheard = !otherOutput && gone.empty() && placeBefore.size() == nodes_.size()
                          && std::ranges::all_of(wires, [](const PlanWire& wire) {
                                 return wire.wire == Wire::steady && wire.heldLine == nullptr;
                             });
    }

    auto plan = std::make_unique<AudioRenderPlan>();
    plan->spec_ = spec;
    plan->nodes_.reserve(processingOrder.size());
    std::unordered_map<NodeId, std::size_t> runtimeIndices;
    std::unordered_map<NodeId, std::vector<const PlanWire*>> predecessors;
    for (const auto& wire : wires)
        predecessors[wire.cable.destination].push_back(&wire);
    for (const auto id : processingOrder) {
        const auto index = plan->nodes_.size();
        runtimeIndices.emplace(id, index);
        AudioRenderPlan::RuntimeNode runtimeNode;
        runtimeNode.id = id;
        if (id >= goneIds) {
            const auto& was = before_->nodes_[static_cast<std::size_t>(id - goneIds)];
            runtimeNode.processor = was.processor;
            runtimeNode.receivesExternalInput = was.receivesExternalInput;
            runtimeNode.externalBus = was.externalBus;
            runtimeNode.gone = true;
        } else {
            auto& buildNode = nodes_.at(id);
            if (!buildNode.prepared)
                buildNode.processor->prepare(spec);
            runtimeNode.processor = std::move(buildNode.processor);
            runtimeNode.receivesExternalInput = buildNode.receivesExternalInput;
            runtimeNode.externalBus = buildNode.externalBus;
            runtimeNode.fresh = change != nullptr && !placeBefore.contains(id);
        }
        runtimeNode.multiBusProcessor =
            dynamic_cast<MultiBusAudioProcessor*>(runtimeNode.processor.get());
        runtimeNode.inputBuffer = AudioBuffer(spec.channelCount,
                                              spec.maximumBlockSize);
        runtimeNode.outputBuffer = AudioBuffer(spec.channelCount,
                                               spec.maximumBlockSize);
        plan->nodes_.push_back(std::move(runtimeNode));
    }

    for (auto& runtimeNode : plan->nodes_) {
        for (const auto* const wire : predecessors[runtimeNode.id]) {
            const auto& predecessor = wire->cable;
            AudioRenderPlan::RuntimeConnection connection;
            connection.sourceNodeId = predecessor.source;
            connection.sourceNodeIndex = runtimeIndices.at(predecessor.source);
            connection.sourcePort = predecessor.sourcePort;
            connection.destinationPort = predecessor.destinationPort;
            connection.wire = wire->wire;
            connection.heldLine = wire->heldLine;
            connection.heldSource = wire->heldSource;
            connection.heldDestination = wire->heldDestination;
            runtimeNode.predecessors.push_back(connection);
            const auto enters = wire->wire == Wire::entering;
            const auto leaves = wire->wire == Wire::leaving;
            const auto existingBus = std::find_if(
                runtimeNode.inputBuses.begin(), runtimeNode.inputBuses.end(),
                [&predecessor](
                    const AudioRenderPlan::RuntimeNode::InputBus& bus) {
                    return bus.portId == predecessor.destinationPort;
                });
            if (existingBus == runtimeNode.inputBuses.end()) {
                runtimeNode.inputBuses.push_back(
                    { predecessor.destinationPort,
                      AudioBuffer(spec.channelCount, spec.maximumBlockSize), enters, leaves });
            } else {
                existingBus->entering = existingBus->entering && enters;
                existingBus->leaving = existingBus->leaving && leaves;
            }
        }
        runtimeNode.inputBusViews.resize(runtimeNode.inputBuses.size());
    }
    plan->outputNodeIndex_ = runtimeIndices.at(outputNodeId);

    // The latency compensation inside the graph. No path can be later than
    // all the nodes' latencies added; when none can have any, nothing is
    // kept. Otherwise every cable into a node that more than one path
    // reaches gets a line to wait in.
    auto total = std::uint64_t {};
    for (const auto& runtimeNode : plan->nodes_)
        if (!runtimeNode.gone)
            total += runtimeNode.processor->maximumLatencySamples();
    constexpr std::uint64_t longestWait = 1u << 17;
    plan->maximumLatency_ = static_cast<std::uint32_t>(std::min(total, longestWait));
    plan->nodeLatency_.assign(plan->nodes_.size(), 0);
    const auto goes = [](const AudioRenderPlan::RuntimeConnection& connection) {
        return connection.wire == Wire::leaving || connection.wire == Wire::outgoing;
    };
    if (plan->maximumLatency_ > 0)
        for (auto& runtimeNode : plan->nodes_) {
            const auto paths = static_cast<std::size_t>(std::count_if(runtimeNode.predecessors.begin(), runtimeNode.predecessors.end(),
                                                                      [&goes](const auto& cable) { return !goes(cable); }))
                               + (runtimeNode.receivesExternalInput ? 1 : 0);
            if (runtimeNode.gone || paths < 2)
                continue;
            for (auto& predecessor : runtimeNode.predecessors) {
                if (goes(predecessor))
                    continue;
                predecessor.delayLine = plan->delayLines_.size();
                AudioRenderPlan::DelayLine line;
                line.ring = AudioBuffer(spec.channelCount, plan->maximumLatency_ + 1);
                line.scratch = AudioBuffer(spec.channelCount, spec.maximumBlockSize);
                plan->delayLines_.push_back(std::move(line));
            }
        }
    // The switches, each node on; a node with a latency keeps a line for
    // its input to wait in when it is switched off.
    plan->bypasses_ = std::make_unique<AudioRenderPlan::Bypass[]>(plan->nodes_.size());
    for (std::size_t index = 0; index < plan->nodes_.size(); ++index)
        if (const auto latency = plan->nodes_[index].processor->maximumLatencySamples(); latency > 0)
            plan->bypasses_[index].ring = AudioBuffer(spec.channelCount, std::min<std::uint32_t>(latency, 1u << 17) + 1);
    plan->bypassScratch_ = AudioBuffer(spec.channelCount, spec.maximumBlockSize);
    plan->peaks_ = std::make_unique<std::atomic<float>[]>(plan->nodes_.size() * 2);
    plan->levels_ = std::make_unique<std::atomic<float>[]>(plan->nodes_.size());
    plan->fade_.assign(spec.maximumBlockSize, 0.0f);
    plan->open_.assign(spec.maximumBlockSize, 0.0f);
    if (change != nullptr) {
        // How long the change waits: a new card's filters settling, a
        // look-ahead filling, the lines the other paths wait in too.
        std::vector<std::uint32_t> latencies(plan->nodes_.size());
        auto longest = std::uint32_t {};
        auto fresh = std::uint32_t {};
        for (std::size_t index = 0; index < plan->nodes_.size(); ++index) {
            const auto& node = plan->nodes_[index];
            if (node.gone)
                continue;
            auto arrival = std::uint32_t {};
            for (const auto& predecessor : node.predecessors)
                if (!goes(predecessor))
                    arrival = std::max(arrival, latencies[predecessor.sourceNodeIndex]);
            for (const auto& predecessor : node.predecessors)
                if (predecessor.delayLine != AudioRenderPlan::noDelay) {
                    longest = std::max(longest, arrival - latencies[predecessor.sourceNodeIndex]);
                    change->unheard = false;
                }
            latencies[index] = std::min(plan->maximumLatency_, arrival + std::min(node.processor->latencySamples(),
                                                                                  node.processor->maximumLatencySamples()));
            if (node.fresh)
                fresh = std::max(fresh, latencies[index]);
        }
        auto hold = longest;
        if (entersFresh && !change->afterFade)
            hold = std::max(hold, fresh + static_cast<std::uint32_t>(takeover::settleSeconds * spec.sampleRate));
        change->hold = std::min(hold, static_cast<std::uint32_t>(takeover::longestHoldSeconds * spec.sampleRate));
        plan->change_ = std::move(change);
        plan->settled_.store(false, std::memory_order_relaxed);
    }
    return { RenderPlanError::none, {}, std::move(plan) };
}

} // namespace cydaw::engine
