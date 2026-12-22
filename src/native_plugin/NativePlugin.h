#pragma once
#include "NativeProcessor.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
namespace cydaw::native
{
// A VST3 host gives a plug-in its controllers (sustain, pitch bend, mod
// wheel, aftertouch, every CC) only as parameters it maps them to: hidden
// ones, one per channel and controller, turned back into MIDI in process().
class Plugin final : public Steinberg::Vst::SingleComponentEffect, public Steinberg::Vst::IMidiMapping
{
  public:
    static constexpr Steinberg::Vst::ParamID midiParameterBase = 0x40000000u;
    static constexpr int midiControllers = Steinberg::Vst::kCountCtrlNumber; // 0..127, aftertouch, pitch bend
    Plugin();
    static Steinberg::FUnknown *create(void *)
    {
        return static_cast<Steinberg::Vst::IComponent *>(new Plugin);
    }
    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown *) override;
    Steinberg::tresult PLUGIN_API setupProcessing(Steinberg::Vst::ProcessSetup &) override;
    Steinberg::tresult PLUGIN_API setBusArrangements(Steinberg::Vst::SpeakerArrangement *, Steinberg::int32,
                                                     Steinberg::Vst::SpeakerArrangement *,
                                                     Steinberg::int32) override;
    Steinberg::tresult PLUGIN_API canProcessSampleSize(Steinberg::int32 s) override
    {
        return s == Steinberg::Vst::kSample32 ? Steinberg::kResultTrue : Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API setProcessing(Steinberg::TBool) override
    {
        processor_.reset();
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API process(Steinberg::Vst::ProcessData &) override;
    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream *) override;
    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream *) override;
    Steinberg::tresult PLUGIN_API setParamNormalized(Steinberg::Vst::ParamID,
                                                     Steinberg::Vst::ParamValue) override;
    Steinberg::Vst::ParamValue PLUGIN_API getParamNormalized(Steinberg::Vst::ParamID) override;
    Steinberg::uint32 PLUGIN_API getLatencySamples() override
    {
        latency_ = processor_.latency();
        return Steinberg::uint32(latency_);
    }
    Steinberg::uint32 PLUGIN_API getTailSamples() override
    {
        return Steinberg::Vst::kInfiniteTail;
    }
    Steinberg::IPlugView *PLUGIN_API createView(Steinberg::FIDString) override;
    Steinberg::tresult PLUGIN_API getMidiControllerAssignment(Steinberg::int32 busIndex, Steinberg::int16 channel,
                                                              Steinberg::Vst::CtrlNumber controller,
                                                              Steinberg::Vst::ParamID &id) override;
    OBJ_METHODS(Plugin, Steinberg::Vst::SingleComponentEffect)
    DEFINE_INTERFACES
    DEF_INTERFACE(Steinberg::Vst::IMidiMapping)
    END_DEFINE_INTERFACES(Steinberg::Vst::SingleComponentEffect)
    REFCOUNT_METHODS(Steinberg::Vst::SingleComponentEffect)
    NativeProcessor &processor()
    {
        return processor_;
    }

  private:
    // Tells the host when what it was told no longer holds (a look-ahead, an
    // oversampling turned): it compensates again. The interface's thread,
    // where hosts bring every change of value, an automation's too.
    void announceLatency();
    void applyChange(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue);
    void sendEvents(Steinberg::Vst::IEventList &, std::span<const engine::MidiEffectEvent>, Steinberg::int32 from);
    NativeProcessor processor_;
    // As last told; below 0, not asked yet.
    int latency_{-1};
    std::array<engine::MidiEffectEvent, 4096> midi_{}, midiOut_{};
    std::array<NativeBlock::Bus, 16> buses_{};
    std::array<std::array<float *, 8>, 16> pieceInputs_{};
    // A block's automation points, in the order of their time.
    struct Change
    {
        Steinberg::int32 offset{}, order{};
        Steinberg::Vst::ParamID id{};
        Steinberg::Vst::ParamValue value{};
    };
    std::array<Change, 2048> changes_{};
};
} // namespace cydaw::native
