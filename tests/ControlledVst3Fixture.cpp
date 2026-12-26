// A VST3 instrument for the tests, on the format's own declarations (no SDK):
// a sine whose level follows the modulation wheel, its pitch the bend (two
// semitones), on every channel; its own pedal holds its notes and halves its
// level, to tell it from a host that holds them itself. Nothing else is
// assigned: a host that sends more is refused.
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/vstspeaker.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>

namespace {
using namespace Steinberg;
using namespace Steinberg::Vst;

const TUID fixtureId = INLINE_UID(0x9c1f64d2, 0x5b7e4a08, 0x8d3a61e4, 0x2f70b9c6);
bool same(const TUID a, const TUID b) { return std::memcmp(a, b, sizeof(TUID)) == 0; }

enum Value : ParamID { level, tune, pedal, valueCount };
constexpr const char* names[] { "Level", "Tune", "Pedal" };
constexpr double defaults[] { 1.0, 0.5, 0.0 };

void put(const char* text, String128 out)
{
    for (auto index = 0; index < 128; ++index)
        if ((out[index] = static_cast<char16>(static_cast<unsigned char>(text[index]))) == 0)
            break;
}

class Instrument final : public IComponent, public IAudioProcessor, public IEditController, public IMidiMapping {
    std::atomic<uint32> references_ { 1 };
    std::array<std::atomic<double>, valueCount> values_ { defaults[0], defaults[1], defaults[2] };
    std::array<std::bitset<128>, 16> held_;
    std::array<std::bitset<128>, 16> kept_;
    double rate_ { 48'000.0 };
    double phase_ {};

    void read(IParameterChanges* changes, const int32 frame)
    {
        for (int32 index = 0; changes != nullptr && index < changes->getParameterCount(); ++index) {
            auto* queue = changes->getParameterData(index);
            for (int32 point = 0; point < queue->getPointCount(); ++point) {
                int32 at {};
                ParamValue value {};
                if (queue->getPoint(point, at, value) != kResultOk || at != frame || queue->getParameterId() >= valueCount)
                    continue;
                values_[queue->getParameterId()] = value;
                if (queue->getParameterId() == pedal && value < 0.5)
                    for (auto& channel : kept_)
                        channel.reset();
            }
        }
    }
    void read(const Event& event)
    {
        if (event.type == Event::kNoteOnEvent)
            held_[event.noteOn.channel & 15].set(event.noteOn.pitch & 127);
        else if (event.type == Event::kNoteOffEvent) {
            held_[event.noteOff.channel & 15].reset(event.noteOff.pitch & 127);
            if (values_[pedal] >= 0.5)
                kept_[event.noteOff.channel & 15].set(event.noteOff.pitch & 127);
        }
    }

public:
    tresult PLUGIN_API queryInterface(const TUID id, void** out) override
    {
        *out = nullptr;
        if (same(id, IComponent_iid) || same(id, IPluginBase_iid) || same(id, FUnknown_iid))
            *out = static_cast<IComponent*>(this);
        else if (same(id, IAudioProcessor_iid))
            *out = static_cast<IAudioProcessor*>(this);
        else if (same(id, IEditController_iid))
            *out = static_cast<IEditController*>(this);
        else if (same(id, IMidiMapping_iid))
            *out = static_cast<IMidiMapping*>(this);
        else
            return kNoInterface;
        addRef();
        return kResultOk;
    }
    uint32 PLUGIN_API addRef() override { return ++references_; }
    uint32 PLUGIN_API release() override
    {
        const auto left = --references_;
        if (left == 0)
            delete this;
        return left;
    }

    tresult PLUGIN_API initialize(FUnknown*) override { return kResultOk; }
    tresult PLUGIN_API terminate() override { return kResultOk; }
    tresult PLUGIN_API getControllerClassId(TUID) override { return kResultFalse; }
    tresult PLUGIN_API setIoMode(IoMode) override { return kResultOk; }
    int32 PLUGIN_API getBusCount(MediaType media, BusDirection direction) override { return (media == kAudio) == (direction == kOutput) ? 1 : 0; }
    tresult PLUGIN_API getBusInfo(MediaType media, BusDirection direction, int32 index, BusInfo& info) override
    {
        if (index < 0 || index >= getBusCount(media, direction))
            return kInvalidArgument;
        info = {};
        info.mediaType = media;
        info.direction = direction;
        info.channelCount = media == kAudio ? 2 : 16;
        info.busType = kMain;
        info.flags = BusInfo::kDefaultActive;
        put(media == kAudio ? "Main" : "Keyboard", info.name);
        return kResultOk;
    }
    tresult PLUGIN_API getRoutingInfo(RoutingInfo&, RoutingInfo&) override { return kNotImplemented; }
    tresult PLUGIN_API activateBus(MediaType, BusDirection, int32, TBool) override { return kResultOk; }
    tresult PLUGIN_API setActive(TBool) override { return kResultOk; }
    tresult PLUGIN_API setState(IBStream* stream) override
    {
        for (auto& value : values_) {
            double given {};
            int32 count {};
            if (stream == nullptr || stream->read(&given, sizeof given, &count) != kResultOk || count != sizeof given)
                return kResultFalse;
            value = std::clamp(given, 0.0, 1.0);
        }
        return kResultOk;
    }
    tresult PLUGIN_API getState(IBStream* stream) override
    {
        for (const auto& value : values_) {
            double given = value;
            int32 count {};
            if (stream == nullptr || stream->write(&given, sizeof given, &count) != kResultOk)
                return kResultFalse;
        }
        return kResultOk;
    }

    tresult PLUGIN_API setBusArrangements(SpeakerArrangement*, int32 inputs, SpeakerArrangement* outputs, int32 count) override
    {
        return inputs == 0 && count == 1 && outputs[0] == SpeakerArr::kStereo ? kResultOk : kResultFalse;
    }
    tresult PLUGIN_API getBusArrangement(BusDirection direction, int32 index, SpeakerArrangement& arrangement) override
    {
        arrangement = SpeakerArr::kStereo;
        return direction == kOutput && index == 0 ? kResultOk : kInvalidArgument;
    }
    tresult PLUGIN_API canProcessSampleSize(int32 size) override { return size == kSample32 ? kResultOk : kResultFalse; }
    uint32 PLUGIN_API getLatencySamples() override { return 0; }
    uint32 PLUGIN_API getTailSamples() override { return kNoTail; }
    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override
    {
        rate_ = setup.sampleRate;
        return kResultOk;
    }
    tresult PLUGIN_API setProcessing(TBool on) override
    {
        if (!on)
            for (auto channel = 0u; channel < 16; ++channel) {
                held_[channel].reset();
                kept_[channel].reset();
            }
        return kResultOk;
    }
    tresult PLUGIN_API process(ProcessData& data) override
    {
        int32 next {};
        const auto count = data.inputEvents != nullptr ? data.inputEvents->getEventCount() : 0;
        for (int32 frame = 0; frame < data.numSamples; ++frame) {
            read(data.inputParameterChanges, frame);
            Event event {};
            for (; next < count && data.inputEvents->getEvent(next, event) == kResultOk && event.sampleOffset <= frame; ++next)
                read(event);
            auto sounds = false;
            for (auto channel = 0u; channel < 16; ++channel)
                sounds = sounds || held_[channel].any() || kept_[channel].any();
            const auto gain = sounds ? 0.25 * values_[level] * (values_[pedal] >= 0.5 ? 0.5 : 1.0) : 0.0;
            if (data.numOutputs > 0)
                for (int32 channel = 0; channel < data.outputs[0].numChannels; ++channel)
                    data.outputs[0].channelBuffers32[channel][frame] = static_cast<float>(gain * std::sin(phase_));
            phase_ += 2.0 * 3.14159265358979323846 * 480.0 * std::exp2((values_[tune] - 0.5) * 4.0 / 12.0) / rate_;
            if (phase_ > 2.0 * 3.14159265358979323846)
                phase_ -= 2.0 * 3.14159265358979323846;
        }
        return kResultOk;
    }

    tresult PLUGIN_API setComponentState(IBStream*) override { return kResultOk; }
    int32 PLUGIN_API getParameterCount() override { return valueCount; }
    tresult PLUGIN_API getParameterInfo(int32 index, ParameterInfo& info) override
    {
        if (index < 0 || index >= static_cast<int32>(valueCount))
            return kInvalidArgument;
        info = {};
        info.id = static_cast<ParamID>(index);
        info.defaultNormalizedValue = defaults[index];
        info.flags = ParameterInfo::kCanAutomate;
        put(names[index], info.title);
        return kResultOk;
    }
    tresult PLUGIN_API getParamStringByValue(ParamID, ParamValue value, String128 text) override
    {
        char written[32] {};
        std::snprintf(written, sizeof written, "%.3f", value);
        put(written, text);
        return kResultOk;
    }
    tresult PLUGIN_API getParamValueByString(ParamID, TChar*, ParamValue&) override { return kNotImplemented; }
    ParamValue PLUGIN_API normalizedParamToPlain(ParamID, ParamValue value) override { return value; }
    ParamValue PLUGIN_API plainParamToNormalized(ParamID, ParamValue value) override { return value; }
    ParamValue PLUGIN_API getParamNormalized(ParamID id) override { return id < valueCount ? values_[id].load() : 0.0; }
    tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue value) override
    {
        if (id >= valueCount)
            return kInvalidArgument;
        values_[id] = value;
        return kResultOk;
    }
    tresult PLUGIN_API setComponentHandler(IComponentHandler*) override { return kResultOk; }
    IPlugView* PLUGIN_API createView(FIDString) override { return nullptr; }

    tresult PLUGIN_API getMidiControllerAssignment(int32 bus, int16 channel, CtrlNumber controller, ParamID& id) override
    {
        if (bus != 0)
            return kResultFalse;
        if (controller == kCtrlModWheel)
            id = level;
        else if (controller == kPitchBend)
            id = tune;
        else if (controller == kCtrlSustainOnOff && channel == 0)
            id = pedal;
        else
            return kResultFalse;
        return kResultOk;
    }
};

class Factory final : public IPluginFactory2 {
    std::atomic<uint32> references_ { 1 };

public:
    tresult PLUGIN_API queryInterface(const TUID id, void** out) override
    {
        *out = nullptr;
        if (!same(id, IPluginFactory2_iid) && !same(id, IPluginFactory_iid) && !same(id, FUnknown_iid))
            return kNoInterface;
        *out = static_cast<IPluginFactory2*>(this);
        addRef();
        return kResultOk;
    }
    uint32 PLUGIN_API addRef() override { return ++references_; }
    uint32 PLUGIN_API release() override
    {
        const auto left = --references_;
        if (left == 0)
            delete this;
        return left;
    }
    tresult PLUGIN_API getFactoryInfo(PFactoryInfo* info) override
    {
        *info = {};
        std::snprintf(info->vendor, sizeof info->vendor, "CyDaw Test");
        return kResultOk;
    }
    int32 PLUGIN_API countClasses() override { return 1; }
    tresult PLUGIN_API getClassInfo(int32 index, PClassInfo* info) override
    {
        if (index != 0)
            return kInvalidArgument;
        *info = {};
        std::memcpy(info->cid, fixtureId, sizeof(TUID));
        info->cardinality = PClassInfo::kManyInstances;
        std::snprintf(info->category, sizeof info->category, "%s", kVstAudioEffectClass);
        std::snprintf(info->name, sizeof info->name, "CyDaw Controlled Test");
        return kResultOk;
    }
    tresult PLUGIN_API getClassInfo2(int32 index, PClassInfo2* info) override
    {
        if (index != 0)
            return kInvalidArgument;
        *info = {};
        std::memcpy(info->cid, fixtureId, sizeof(TUID));
        info->cardinality = PClassInfo::kManyInstances;
        std::snprintf(info->category, sizeof info->category, "%s", kVstAudioEffectClass);
        std::snprintf(info->name, sizeof info->name, "CyDaw Controlled Test");
        std::snprintf(info->subCategories, sizeof info->subCategories, "Instrument|Synth");
        return kResultOk;
    }
    tresult PLUGIN_API createInstance(FIDString id, FIDString interfaceId, void** out) override
    {
        *out = nullptr;
        if (!same(id, fixtureId))
            return kResultFalse;
        auto* instrument = new (std::nothrow) Instrument;
        if (instrument == nullptr)
            return kOutOfMemory;
        const auto result = instrument->queryInterface(interfaceId, out);
        instrument->release();
        return result;
    }
};
} // namespace

extern "C" SMTG_EXPORT_SYMBOL Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory() { return new (std::nothrow) Factory; }
#if !defined(_WIN32)
extern "C" SMTG_EXPORT_SYMBOL bool ModuleEntry(void*) { return true; }
extern "C" SMTG_EXPORT_SYMBOL bool ModuleExit() { return true; }
#endif
