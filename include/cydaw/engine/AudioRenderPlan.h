#pragma once

#include <cydaw/engine/AudioGraph.h>
#include <cydaw/engine/AudioProcessor.h>

#include <atomic>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cydaw::engine {

enum class RenderPlanError : std::uint8_t {
    none,
    invalidSpec,
    invalidNode,
    duplicateNode,
    missingNode,
    duplicateConnection,
    cycleDetected,
    missingOutput
};

class AudioRenderPlan;

// A node switched off (its card bypassed): it gives out what `from` received
// at its main input, a sidechain left out; `from` 0 gives silence (an
// instrument switched off).
struct BypassedNode {
    NodeId node {};
    NodeId from {};

    [[nodiscard]] bool operator==(const BypassedNode&) const = default;
};

struct RenderPlanResult {
    RenderPlanError error { RenderPlanError::none };
    std::string message;
    std::unique_ptr<AudioRenderPlan> plan;

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return error == RenderPlanError::none && plan != nullptr;
    }
};

// Taking over from the plan that plays: how long the sound takes to go from
// one graph to the other, and how the new cards are eased in.
namespace takeover {
inline constexpr double fadeSeconds = 0.020;
// What a new card's input opens over: a delay would repeat a sudden start.
inline constexpr double openSeconds = 0.003;
// How long a new card runs unheard, its filters settling, before it is.
inline constexpr double settleSeconds = 0.010;
// The old graph's fall when the two cannot sound together.
inline constexpr double closeSeconds = 0.008;
// The longest the change is put off for a look-ahead to fill.
inline constexpr double longestHoldSeconds = 0.5;
} // namespace takeover

class AudioRenderPlan final {
public:
    // A cable, while this plan takes over from the one that played.
    enum class Wire : std::uint8_t {
        steady,   // the same in both
        opening,  // into a new node: eased in at once, before it is heard
        entering, // new: faded in
        leaving,  // no longer there: faded out
        outgoing, // between nodes only the plan before had, until they go
        closing   // of the plan that goes, when the two cannot overlap
    };
    struct DelayLine;
    struct RuntimeConnection {
        NodeId sourceNodeId {};
        std::size_t sourceNodeIndex {};
        std::uint64_t sourcePort {};
        std::uint64_t destinationPort {};
        // Its line in delayLines_ when it may have to wait for a slower
        // path into the same node, or noDelay.
        std::size_t delayLine { noDelay };
        Wire wire { Wire::steady };
        // The same cable in the plan before: where its sound waited there,
        // and how long, read until the change is over.
        DelayLine* heldLine {};
        std::uint32_t heldWait {};
        std::int32_t heldSource { -1 };
        std::int32_t heldDestination { -1 };
    };
    static constexpr std::size_t noDelay = static_cast<std::size_t>(-1);
    // What arrives early at a node that also hears a later path (a
    // look-ahead on the other branch) waits here: a ring as long as the
    // graph's whole latency can be, and the block read back from it.
    struct DelayLine {
        AudioBuffer ring;
        AudioBuffer scratch;
        std::uint32_t write {};
    };

    struct RuntimeNode {
        struct InputBus {
            std::uint64_t portId {};
            AudioBuffer buffer;
            // Fed only by cables that enter, or that leave: a sidechain is
            // not there before it is heard, nor after it was.
            bool entering {};
            bool leaving {};
        };

        NodeId id {};
        // Shared with the plan this one replaces when the node goes on in it:
        // the audio thread runs one plan at a time, so never both.
        std::shared_ptr<AudioProcessor> processor;
        MultiBusAudioProcessor* multiBusProcessor {};
        std::vector<RuntimeConnection> predecessors;
        std::vector<InputBus> inputBuses;
        std::vector<AudioInputBusView> inputBusViews;
        AudioBuffer inputBuffer;
        AudioBuffer outputBuffer;
        bool receivesExternalInput {};
        // Which external input: 0 the main one, then the extra ones.
        std::uint32_t externalBus {};
        // Only the plan before had it: it plays until the change is over.
        bool gone {};
        // Not in the plan before.
        bool fresh {};
    };

    void process(AudioBlockView input, AudioBlockView output, const ProcessContext& context) noexcept;
    // With inputs beside the main one: `extraInputs[k]` feeds the input
    // nodes of bus k + 1 (empty views give silence).
    void process(AudioBlockView input, const AudioBlockView* extraInputs, std::size_t extraCount, AudioBlockView output,
                 const ProcessContext& context) noexcept;
    // Right after process(), on the same thread: what a node received
    // (its inputs summed) and what it produced in that block. False when the
    // plan has no such node.
    [[nodiscard]] bool lastSignals(NodeId node, std::uint32_t frameCount, AudioBlockView& input,
                                   AudioBlockView& output) noexcept;
    void reset() noexcept;

    // ---- Taking over from the plan that plays ----
    // A plan compiled to follow another (AudioRenderPlanBuilder::follow)
    // holds, beside its own nodes, those of the other still heard. It fades
    // from one graph to the other, sample by sample, then forgets the old
    // one: no cut, no jump, and what both have goes on with its state.
    // All on the audio thread, but settled().
    //
    // Before its first block: the switches, the lines and the levels of the
    // plan before, as they are then.
    void takeOver() noexcept;
    // The change over at once.
    void settle() noexcept;
    // Whether it plays its own graph only, the one before no longer needed.
    // Any thread.
    [[nodiscard]] bool settled() const noexcept { return settled_.load(std::memory_order_acquire); }
    // The two graphs cannot sound together (a card before another, now after
    // it): what goes is faded out in the plan before, then this one starts.
    [[nodiscard]] bool startsAfterFade() const noexcept { return change_ != nullptr && change_->afterFade; }
    // On the plan before, for a block of `frames`: true while it must still
    // play, what `next` no longer has fading out.
    [[nodiscard]] bool closeFor(const AudioRenderPlan& next, std::uint32_t frames) noexcept;

    [[nodiscard]] const ProcessSpec& spec() const noexcept;
    [[nodiscard]] std::size_t nodeCount() const noexcept;
    [[nodiscard]] std::size_t connectionCount() const noexcept;
    [[nodiscard]] std::size_t inputBusCount(NodeId node) const noexcept;
    [[nodiscard]] bool hasConnection(NodeId source, std::uint64_t sourcePort,
                                     NodeId destination,
                                     std::uint64_t destinationPort) const noexcept;
    // How late the output comes out: the slowest path from an input to it,
    // its nodes' latencies added. Parallel paths are aligned inside the plan
    // (the faster ones wait), so this is the whole graph's. Any thread: it
    // reads the processors' own, which are atomics.
    [[nodiscard]] std::uint32_t latencySamples() const noexcept;
    // How many times a node gave out something that is not a number and was
    // started again (its block silenced), since the plan was compiled.
    [[nodiscard]] std::uint32_t repairs() const noexcept { return repairs_.load(std::memory_order_relaxed); }
    // The longest wait a path can be given, set when the plan is compiled.
    [[nodiscard]] std::uint32_t maximumLatencySamples() const noexcept { return maximumLatency_; }
    // The nodes switched off, every other one on. Any thread: the shape does
    // not change. A switched-off node goes on processing (it comes back
    // warm) and reporting its latency, its input held back as long, so the
    // mix's alignment never moves; the change is crossfaded.
    void setBypasses(std::span<const BypassedNode> nodes) noexcept;
    // The switches where they were last set at once, not faded to: before the
    // plan plays.
    void settleBypasses() noexcept;
    // A node's processor, for the plan that replaces this one; null when it
    // has none. Any thread: the plan's shape does not change.
    [[nodiscard]] std::shared_ptr<AudioProcessor> processor(NodeId node) const noexcept;
    // The loudest each of these nodes gave out since it was last asked
    // (its first two channels; the second as the first for a mono one), for
    // an interface's meters; 0 for a node the plan has not. Any thread.
    void takePeaks(const NodeId* nodes, std::size_t count, float* left, float* right) noexcept;
    // A node's place in the plan (-1: not in it), and how loud it came out
    // in the last block (its channels' loudest); reading it leaves it: a
    // modulator follows it.
    [[nodiscard]] int nodeIndex(NodeId node) const noexcept;
    [[nodiscard]] float lastLevel(int index) const noexcept;
    // The loudest any node's processor gave out in the last block, heard at
    // the output or not. The audio thread's.
    [[nodiscard]] float loudestInside() const noexcept { return loudestInside_; }
    // What a node's processor shows of its work now (AudioProcessor::
    // readings): up to `count` values, how many; none for a node the plan
    // has not. Any thread.
    [[nodiscard]] std::size_t readings(NodeId node, float* into, std::size_t count) const noexcept;

private:
    friend class AudioRenderPlanBuilder;
    // A node's switch: what the control side wants, then the audio thread's
    // fade toward it.
    struct Bypass {
        // -1 on; -2 silence; else the index of the node whose input passes.
        std::atomic<std::int32_t> wanted { -1 };
        float mix {};
        std::int32_t from { -1 };
        // For a node with a latency: its own input, held back as long.
        AudioBuffer ring;
        std::uint32_t write {};
    };
    // The change from the plan before to this one.
    struct Change {
        AudioRenderPlan* before {};
        // Where each node was there (-1: nowhere), and where each of its
        // nodes is here.
        std::vector<std::int32_t> was;
        std::vector<std::int32_t> now;
        // The output there when it is another node than this one's: its
        // place here (-1: the same).
        std::int32_t outputBefore { -1 };
        std::uint32_t hold {};
        bool afterFade {};
        // What the plan before fades out then: its cables (the node's place,
        // the cable's), and its output.
        std::vector<std::pair<std::size_t, std::size_t>> closing;
        bool closesOutput {};
        // Nothing heard differs: over at once.
        bool unheard {};
    };
    // The block's fades, `changeAt_` frames into the change.
    void drawFades(std::uint32_t frames) noexcept;
    [[nodiscard]] static AudioBlockView waitIn(DelayLine& line, AudioBlockView signal, std::uint32_t wait) noexcept;
    void bypass(std::size_t index, std::uint32_t frames) noexcept;
    // What a node received at its main input (a sidechain left out).
    void mainInput(std::size_t index, AudioBlockView into) noexcept;

    ProcessSpec spec_;
    std::vector<RuntimeNode> nodes_;
    std::unique_ptr<Bypass[]> bypasses_;
    AudioBuffer bypassScratch_;
    // Two a node: its channels' loudest since takePeaks().
    std::unique_ptr<std::atomic<float>[]> peaks_;
    // One a node: its loudest in the last block.
    std::unique_ptr<std::atomic<float>[]> levels_;
    // Whether any node may be switched off: nothing to look at otherwise.
    std::atomic<bool> anyBypass_ {};
    std::size_t outputNodeIndex_ {};
    std::vector<DelayLine> delayLines_;
    // Each node's output latency this block (the audio thread's).
    std::vector<std::uint32_t> nodeLatency_;
    std::uint32_t maximumLatency_ {};
    std::atomic<std::uint32_t> repairs_ {};
    float loudestInside_ {};
    std::unique_ptr<Change> change_;
    std::atomic<bool> settled_ { true };
    // The audio thread's: a change is being heard, how far into it, and the
    // fades of the block (what enters, what opens).
    bool changing_ {};
    // Or: what the next plan no longer has fades out.
    bool closing_ {};
    std::uint32_t changeAt_ {};
    std::uint32_t changeHold_ {};
    std::uint32_t changeFade_ { 1 };
    bool closesOutput_ {};
    std::vector<float> fade_;
    std::vector<float> open_;
};

class AudioRenderPlanBuilder final {
public:
    // `prepared`: it already is, for the spec compile() is given, and may be
    // playing in another plan: it is taken as it stands.
    [[nodiscard]] RenderPlanError addNode(NodeId id,
                                          std::shared_ptr<AudioProcessor> processor,
                                          bool receivesExternalInput = false,
                                          std::uint32_t externalBus = 0,
                                          bool prepared = false);
    [[nodiscard]] RenderPlanError connect(NodeId source, NodeId destination,
                                          std::uint64_t sourcePort = 0,
                                          std::uint64_t destinationPort = 0);
    // The plan that plays now, for the one compiled to take over from it
    // without a cut; `same`: a node here and the node there it goes on from
    // (its processor shared). Ignored when it was prepared for another spec.
    // `before` lives until the new plan is settled().
    void follow(AudioRenderPlan& before, std::vector<std::pair<NodeId, NodeId>> same);
    [[nodiscard]] RenderPlanResult compile(ProcessSpec spec, NodeId outputNodeId);

private:
    struct BuildNode {
        std::shared_ptr<AudioProcessor> processor;
        bool receivesExternalInput {};
        std::uint32_t externalBus {};
        bool prepared {};
    };
    struct BuildConnection {
        NodeId source {};
        NodeId destination {};
        std::uint64_t sourcePort {};
        std::uint64_t destinationPort {};
        [[nodiscard]] bool operator==(const BuildConnection&) const = default;
    };

    std::unordered_map<NodeId, BuildNode> nodes_;
    std::vector<BuildConnection> connections_;
    AudioRenderPlan* before_ {};
    std::vector<std::pair<NodeId, NodeId>> same_;
};

} // namespace cydaw::engine
