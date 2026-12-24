#pragma once

#include <cydaw/engine/AudioRenderPlan.h>
#include <cydaw/engine/NativeDspGraph.h>

#include <functional>
#include <memory>

namespace cydaw::engine {

using NativeDspProcessorObserver =
    std::function<void(const NativeDspNode&, AudioProcessor*)>;
// A processor in use elsewhere for this node to go on with, already prepared
// for the same ProcessSpec; null: a new one is made.
using NativeDspProcessorKeeper =
    std::function<std::shared_ptr<AudioProcessor>(const NativeDspNode&)>;
// Given the plan's builder before it compiles, to have it take over from the
// plan that plays (AudioRenderPlanBuilder::follow).
using NativeDspPlanFollower = std::function<void(AudioRenderPlanBuilder&)>;

// The one processor factory used by CyDAW, standalone Graph preview and the
// generated plug-in wrapper. Construction and prepare happen off the audio
// callback; the returned processor owns only realtime-safe state.
[[nodiscard]] std::unique_ptr<AudioProcessor> makeNativeDspProcessor(
    const NativeDspNode& node);

// Applies a parameter payload to an already prepared processor. All mutable
// built-in DSP parameters are atomic, so editors and host automation can use
// this path without rebuilding the immutable render topology.
// `withInstrument`: a Replacer's instrument swapped too. Never from the audio
// thread (the swap locks, allocates and frees; its copy of the node may also
// hold an older instrument).
[[nodiscard]] bool updateNativeDspProcessorParameters(
    AudioProcessor& processor, const NativeDspNode& node, bool withInstrument = true) noexcept;

// Whether a processor made for `before` can go on, its state kept, as
// `after`'s, the same card compiled again: what is left to change is what a live update changes. Never a
// container's (the compiler binds its head, taps and ends to one another).
[[nodiscard]] bool canKeepNativeDspProcessor(const NativeDspNode& before, const NativeDspNode& after) noexcept;

// A kept processor is not touched here: another plan may be playing it.
[[nodiscard]] RenderPlanResult compileNativeDspGraph(
    const NativeDspGraph& graph, ProcessSpec spec,
    const NativeDspProcessorObserver& observer = {},
    const NativeDspProcessorKeeper& keeper = {},
    const NativeDspPlanFollower& follower = {});

} // namespace cydaw::engine
