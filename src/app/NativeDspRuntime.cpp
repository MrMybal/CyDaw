#include <cydaw/base/Text.h>
#include "NativeDspRuntime.h"
#include <algorithm>
#include <ranges>
namespace cydaw::app
{
namespace
{
cydaw::base::Result desktopResult(const cydaw::native::Result &result)
{
    return result.failed() ? cydaw::base::Result::fail(cydaw::base::Text::fromUTF8(result.error.c_str())) : cydaw::base::Result::ok();
}
// Silent once its input was for long, whatever its settings, and showing
// nothing that moves meanwhile.
bool soundsOnlyFromItsInput(const engine::NativeDspNodeKind kind) noexcept
{
    using Kind = engine::NativeDspNodeKind;
    switch (kind) {
        case Kind::passthrough: case Kind::input: case Kind::output: case Kind::drive: case Kind::gain: case Kind::lowpass:
        case Kind::highpass: case Kind::hardClip: case Kind::stereoWidth: case Kind::dcBlocker: case Kind::delay: case Kind::reverb:
        case Kind::compressor: case Kind::equalizer: case Kind::reverbRack: case Kind::vocalStrip: case Kind::mixer: case Kind::pan:
        case Kind::peakingEq: case Kind::chorus: case Kind::flanger: case Kind::phaser: case Kind::tremolo: case Kind::bitcrusher:
        case Kind::multiFilter: case Kind::threeBandEq: case Kind::limiter: case Kind::gate: case Kind::transientShaper:
        case Kind::pingPongDelay: case Kind::parametricEq: case Kind::compressorPro: case Kind::monoToStereo: case Kind::stereoToMono:
        case Kind::reverbPro: case Kind::cabSim: case Kind::micSim: case Kind::pression: case Kind::multibandPro: case Kind::velours:
        case Kind::tranche: case Kind::finition: case Kind::halo: case Kind::deEsser: case Kind::utilitaire: case Kind::stereoscope:
        case Kind::fxChain: case Kind::fxLayer: case Kind::fxSelector: case Kind::midSideSplit: case Kind::stereoSplit:
        case Kind::multiband2: case Kind::multiband3: case Kind::containerEnd: case Kind::containerTap: case Kind::externalSynth:
        case Kind::fournaise: case Kind::ampSim: case Kind::limiterPro: case Kind::decaleur: case Kind::corps: case Kind::resonateurs:
        case Kind::harmonie: case Kind::justesse: case Kind::vocoder:
            return true;
        default:
            return false;
    }
}
} // namespace
cydaw::base::Result NativeDspRuntime::setGraph(const engine::NativeDspGraph &graph)
{
    const auto result = desktopResult(Base::setGraph(graph));
    if (result.wasOk())
        passive_ = std::ranges::all_of(graph.nodes, [](const auto &node) { return soundsOnlyFromItsInput(node.kind); });
    allowRest();
    return result;
}
cydaw::base::Result NativeDspRuntime::updateParameters(const engine::NativeDspGraph &graph)
{
    const auto result = desktopResult(Base::updateParameters(graph));
    woken_.store(true, std::memory_order_release);
    return result;
}
} // namespace cydaw::app
