#include "NativeProcessor.h"
#include "NativeResources.h"
#include "ParameterBindings.h"
#include "../app/PlanSynthVoice.h"
#include <cydaw/audio/Denormals.h>
#include <cydaw/engine/SessionClock.h>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
namespace cydaw::native
{
namespace
{
// A bundle's voice data is read once per process, whatever instances play it.
std::shared_ptr<const engine::VoiceAssets> sharedVoiceAssets(const std::filesystem::path &file)
{
    if (file.empty())
        return {};
    static std::mutex lock;
    static std::map<std::filesystem::path, std::weak_ptr<const engine::VoiceAssets>> read;
    const std::scoped_lock guard(lock);
    if (auto known = read[file].lock())
        return known;
    std::ifstream in(file, std::ios::binary);
    std::string error;
    auto assets = engine::readVoiceAssets(in, error);
    if (assets.empty())
        return {};
    auto shared = std::make_shared<const engine::VoiceAssets>(std::move(assets));
    read[file] = shared;
    return shared;
}
// The song around a block, for whatever asks where a time falls in it
// (engine::SessionClock): the host's own quarter note, not the seconds times
// the tempo of the moment, which part as soon as the song changes tempo.
struct HostSong
{
    double seconds{}, quarterNotes{}, beatsPerMinute{120};
    // Where its bar starts and how long one is, in quarter notes: they go on
    // from there, on either side, for as long as the block lasts.
    double barStart{}, barLength{4};
    static double beatAt(const void *context, const double at) noexcept
    {
        const auto &song = *static_cast<const HostSong *>(context);
        return song.quarterNotes + (at - song.seconds) * song.beatsPerMinute / 60.0;
    }
    static engine::SessionClock::Bar barAt(const void *context, const double beat) noexcept
    {
        const auto &song = *static_cast<const HostSong *>(context);
        const auto start = song.barStart + std::floor((beat - song.barStart) / song.barLength) * song.barLength;
        // No host says its number the same way: as if the metre never changed.
        return {start, static_cast<int>(std::clamp(std::round(start / song.barLength), 0.0, 1.0e6))};
    }
};
// Publishes it for one block; another instance's comes back after.
class SongOfBlock
{
  public:
    SongOfBlock(HostSong &song, const NativeBlock &block) noexcept : before_(engine::SessionClock::snapshot())
    {
        using engine::SessionClock;
        SessionClock::setMetre(block.numerator, block.denominator);
        song.barLength = 4.0 * SessionClock::numerator() / SessionClock::denominator();
        song.barStart = std::isfinite(block.barStart) ? block.barStart : 0.0;
        SessionClock::setBeatMapper(&HostSong::beatAt, &song, &HostSong::barAt);
        SessionClock::setLoop({block.looping && block.loopEnd > block.loopStart, block.loopStart, block.loopEnd});
    }
    ~SongOfBlock() { engine::SessionClock::restore(before_); }
    SongOfBlock(const SongOfBlock &) = delete;
    SongOfBlock &operator=(const SongOfBlock &) = delete;

  private:
    engine::SessionClock::Snapshot before_;
};
// A block's events as the voice allocator reads them.
struct VoiceEvents
{
    struct Event
    {
        const std::uint8_t *data{};
        int numBytes{}, samplePosition{};
    };
    struct Iterator
    {
        const engine::MidiEffectEvent *at{};
        int last{};
        Event operator*() const noexcept
        {
            static_assert(offsetof(engine::MidiEffectEvent, data2) == offsetof(engine::MidiEffectEvent, status) + 2);
            const auto type = at->status & 0xf0;
            return {&at->status, type == 0xc0 || type == 0xd0 ? 2 : 3, std::min(static_cast<int>(at->offset), last)};
        }
        Iterator &operator++() noexcept
        {
            ++at;
            return *this;
        }
        bool operator!=(const Iterator &other) const noexcept { return at != other.at; }
    };
    std::span<const engine::MidiEffectEvent> events;
    int last{};
    [[nodiscard]] Iterator begin() const noexcept { return {events.data(), last}; }
    [[nodiscard]] Iterator end() const noexcept { return {events.data() + events.size(), last}; }
};
// The frames played at a time when something modulates the sound: as fine
// whatever block the host asks for.
constexpr int modulationStep = 128;
} // namespace
struct NativeProcessor::Target
{
    int node{-1};
    std::optional<NativeParameterField> field;
    InstrumentParameterField instrument{InstrumentParameterField::none};
};
struct NativeProcessor::Voices
{
    // The plan of the frames being played.
    const engine::PolySynthGraphPlan *heard{};
    app::PlanSynthesiser synth;
    // The instrument as the graph's controls move it.
    engine::PolySynthGraphPlan modulated;
};
NativeProcessor::NativeProcessor()
    : definition_(makeDefinition()), graph_(makeAudioGraph()), instrument_(makeInstrumentPlan())
{
    values_ = std::make_unique<std::atomic<double>[]>(definition_.parameters.size());
    for (std::size_t i = 0; i < definition_.parameters.size(); ++i)
    {
        const auto &p = definition_.parameters[i];
        values_[i].store(p.initial);
        indices_.emplace(p.id, static_cast<int>(i));
        Target t;
        t.field = fieldForBinding(p.key);
        if (!t.field)
            t.field = fieldForBinding(p.binding);
        t.instrument = instrumentFieldForBinding(p.key);
        if (t.instrument == InstrumentParameterField::none)
            t.instrument = instrumentFieldForBinding(p.binding);
        for (std::size_t n = 0; n < graph_.nodes.size(); ++n)
            if (graph_.nodes[n].id == p.node)
                t.node = static_cast<int>(n);
        targets_.push_back(t);
    }
}
NativeProcessor::~NativeProcessor() = default;
void NativeProcessor::applyProgram(int index)
{
    if (index < 0 || index >= static_cast<int>(definition_.programs.size()))
        return;
    program_.store(index, std::memory_order_relaxed);
    const auto &preset = definition_.programs[index];
    const auto complete = preset.allValues.size() == definition_.parameters.size();
    const auto &values = complete ? preset.allValues : preset.values;
    std::size_t n = 0;
    for (std::size_t i = 0; i < definition_.parameters.size(); ++i)
    {
        const auto &p = definition_.parameters[i];
        if (!complete && !p.host)
            continue;
        if (n < values.size())
            values_[i].store(p.minimum + std::clamp(values[n], 0.0, 1.0) * (p.maximum - p.minimum),
                             std::memory_order_relaxed);
        ++n;
    }
    valuesChanged_.store(true, std::memory_order_release);
}
int NativeProcessor::parameterIndex(uint32_t id) const
{
    const auto found = indices_.find(id);
    return found != indices_.end() ? found->second : -1;
}
double NativeProcessor::value(const char *key) const
{
    for (std::size_t i = 0; i < definition_.parameters.size(); ++i)
        if (definition_.parameters[i].key == key)
            return values_[i].load(std::memory_order_relaxed);
    return 0;
}
void NativeProcessor::setParameter(uint32_t id, double v)
{
    if (!std::isfinite(v))
        return;
    int i = parameterIndex(id);
    if (i < 0)
        return;
    const auto &p = definition_.parameters[i];
    values_[i].store(std::clamp(v, p.minimum, p.maximum), std::memory_order_relaxed);
    valuesChanged_.store(true, std::memory_order_release);
}
double NativeProcessor::parameterValue(uint32_t id) const
{
    int i = parameterIndex(id);
    return i >= 0 ? values_[i].load(std::memory_order_relaxed) : 0;
}
void NativeProcessor::edit(const char *key, double v)
{
    for (const auto &p : definition_.parameters)
        if (p.key == key)
        {
            setParameter(p.id, v);
            if (p.host && edited)
                edited(p.id, parameterValue(p.id));
            return;
        }
}
void NativeProcessor::applyValues()
{
    for (std::size_t i = 0; i < targets_.size(); ++i)
    {
        const auto v = static_cast<float>(values_[i].load(std::memory_order_relaxed));
        const auto &t = targets_[i];
        if (t.node >= 0 && t.field)
            applyParameter(graph_.nodes[t.node].parameters, *t.field, v);
        if (instrument_.enabled && t.instrument != InstrumentParameterField::none)
            applyInstrumentParameter(instrument_, t.instrument, v);
    }
    for (const auto &node : graph_.nodes)
        (void)runtime_.updateNodeParametersRealtime(node);
}
bool NativeProcessor::movesLatency(uint32_t id) const
{
    if (id == programId)
        return !delaying_.empty();
    const auto index = parameterIndex(id);
    return index >= 0 && static_cast<std::size_t>(index) < delayingOf_.size() && delayingOf_[index] >= 0;
}
int NativeProcessor::latency()
{
    for (std::size_t i = 0; i < delayingOf_.size(); ++i)
        if (delayingOf_[i] >= 0)
            applyParameter(delaying_[delayingOf_[i]].parameters, *targets_[i].field,
                           static_cast<float>(values_[i].load(std::memory_order_relaxed)));
    return std::max(0, runtime_.latencyWith(delaying_));
}
bool NativeProcessor::prepare(double rate, int maximumBlock)
{
    if (!std::isfinite(rate) || rate < 1 || maximumBlock < 1 || maximumBlock > 1048576)
        return false;
    rate_ = rate;
    maximumBlock_ = maximumBlock;
    int channels = 2;
    for (const auto &b : definition_.buses)
        if (!b.input)
            channels = b.channels;
    if (channels < 1 || channels > 8)
        return false;
    preparedChannels_ = channels;
    scratch_.assign(static_cast<std::size_t>(channels * maximumBlock_), 0);
    for (int c = 0; c < channels; ++c)
        pointers_[c] = scratch_.data() + c * maximumBlock_;
    loadVoice();
    runtime_.configure(rate_, maximumBlock_, channels);
    // Activated again, it starts from silence.
    const auto result = runtime_.setGraph(graph_, true);
    if (result.failed())
        return false;
    delaying_.clear();
    delayingOf_.assign(targets_.size(), -1);
    for (std::size_t i = 0; i < targets_.size(); ++i)
    {
        const auto &t = targets_[i];
        if (t.node < 0 || !t.field || !runtime_.mayDelay(graph_.nodes[t.node].id))
            continue;
        const auto id = graph_.nodes[t.node].id;
        auto at = std::find_if(delaying_.begin(), delaying_.end(), [id](const auto &node) { return node.id == id; });
        if (at == delaying_.end())
            at = delaying_.insert(at, graph_.nodes[t.node]);
        delayingOf_[i] = static_cast<int>(at - delaying_.begin());
    }
    prepareVoices();
    std::vector<NativeDspRuntime::TapRequest> taps{{graph_.outputNodeId, false}};
    for (const auto &c : definition_.controls)
        if (c.kind == "native-panel" && !c.extra.empty())
        {
            for (const auto &p : definition_.parameters)
                if (p.key == c.extra[0])
                {
                    if (std::none_of(taps.begin(), taps.end(),
                                     [&](const auto &t) { return t.nodeId == p.node; }))
                    {
                        if (taps.size() + 2 <= NativeDspRuntime::tapCount)
                        {
                            taps.push_back({p.node, true});
                            taps.push_back({p.node, false});
                        }
                    }
                    break;
                }
        }
    runtime_.setTaps(taps);
    midiEffects_.prepare(rate_);
    applyValues();
    reset();
    return true;
}
void NativeProcessor::prepareVoices()
{
    // What the controllers said before goes on with the new voices.
    const auto context = voices_ != nullptr ? voices_->synth.context : engine::prism::Context{};
    voices_.reset();
    if (!instrument_.enabled)
        return;
    voices_ = std::make_unique<Voices>();
    auto &voices = *voices_;
    voices.synth.context = context;
    voices.synth.everyChannelBends = true;
    voices.synth.setCurrentPlaybackSampleRate(rate_);
    // Prisme and the synth family limit their voices themselves; the others
    // have the plan's count, and a few more than one to play a line: the
    // last note fades under the next.
    const auto own = app::PlanSynthesiser::voicingOf(instrument_).prism;
    const auto count = own ? 32 : std::clamp(instrument_.voiceCount, instrument_.voiceMode != 0 ? 4 : 1, 64);
    for (int i = 0; i < count; ++i)
        voices.synth.addVoice(
            new app::PlanSynthVoice(voices.heard, voices.synth.context, app::PlanSynthVoice::Channels::keyboards,
                                    instrument_.synthModel));
    voices.synth.addSound(new app::PlanSynthSound);
    voices.synth.voicing = [&voices] {
        return voices.heard != nullptr ? app::PlanSynthesiser::voicingOf(*voices.heard) : app::PlanSynthesiser::Voicing{};
    };
    voices.synth.noteInfo = [&voices](const int note, const float velocity) {
        return voices.heard != nullptr
                   ? app::PlanSynthesiser::noteInfoOf(*voices.heard, note, velocity, voices.synth.context.sampler)
                   : app::PlanSynthesiser::NoteInfo{};
    };
}
void NativeProcessor::loadVoice()
{
    // Before the first block: a sampler's samples, a sound model, whole. The
    // host waits here, so that none is missing from the first note on. A file
    // not there (a plug-in copied without its Resources folder) is said in
    // the window, and looked for again at the next start.
    if (voiceLoaded_)
        return;
    std::string missing;
    if (!definition_.voiceAssets.empty() && voice_ == nullptr &&
        (voice_ = sharedVoiceAssets(findResource(definition_.voiceAssets))) == nullptr)
        missing = definition_.voiceAssets;
    if (voice_ != nullptr)
    {
        if (voice_->sampler != nullptr)
            instrument_.sampler = voice_->sampler;
        if (voice_->soundModel != nullptr)
            instrument_.soundModel = voice_->soundModel;
    }
    // Each Replacer's instrument: its own samples, onto its plan.
    for (const auto &replacer : definition_.replacerVoices)
    {
        auto assets = sharedVoiceAssets(findResource(replacer.assets));
        if (assets == nullptr)
        {
            if (!replacer.assets.empty())
                missing = replacer.assets;
            continue;
        }
        for (auto &node : graph_.nodes)
            if (node.id == replacer.node && node.instrument != nullptr)
            {
                auto plan = std::make_shared<engine::PolySynthGraphPlan>(*node.instrument);
                if (assets->sampler != nullptr)
                    plan->sampler = assets->sampler;
                if (assets->soundModel != nullptr)
                    plan->soundModel = assets->soundModel;
                node.instrument = std::move(plan);
            }
        if (std::find(replacerVoices_.begin(), replacerVoices_.end(), assets) == replacerVoices_.end())
            replacerVoices_.push_back(std::move(assets));
    }
    voiceLoaded_ = missing.empty();
    const std::scoped_lock guard(voiceMissingLock_);
    voiceMissing_ = std::move(missing);
}
std::string NativeProcessor::notice() const
{
    const std::scoped_lock guard(voiceMissingLock_);
    return voiceMissing_.empty() ? std::string{}
                                 : "Samples missing: " + voiceMissing_ +
                                       " could not be read from this plug-in's Resources folder. Install the whole plug-in again.";
}
void NativeProcessor::reset()
{
    runtime_.resetRealtime();
    if (voices_ != nullptr)
    {
        auto &synth = voices_->synth;
        synth.allNotesOff(0, false);
        for (int channel = 1; channel <= 16; ++channel)
            synth.handlePitchWheel(channel, 8192);
        synth.context.clockSeconds = 0;
        synth.context.beats = -1;
    }
    midiEffects_.reset();
    down_.fill(false);
    downCount_ = 0;
    controlNotes_.pitchBend = 0;
    controlNotes_.held = 0;
}
// What the graph's modulators read of the notes; the voices hear them from
// their allocator.
void NativeProcessor::hear(const engine::MidiEffectEvent &e)
{
    const auto type = e.status & 0xf0;
    const auto key = static_cast<std::size_t>(e.data1 & 127);
    if (e.isNoteOn())
    {
        if (!down_[key])
        {
            down_[key] = true;
            ++downCount_;
        }
        ++controlNotes_.noteOns;
        controlNotes_.note = static_cast<float>(key);
        controlNotes_.velocity = e.data2 / 127.0f;
    }
    else if (e.isNoteOff())
    {
        if (down_[key])
        {
            down_[key] = false;
            --downCount_;
        }
    }
    else if (e.isAllNotesOff())
    {
        down_.fill(false);
        downCount_ = 0;
    }
    else if (type == 0xb0)
    {
        controlNotes_.controllers[key] = e.data2 / 127.0f;
        if (key == 1)
            controlNotes_.modWheel = e.data2 / 127.0f;
    }
    else if (type == 0xe0)
        controlNotes_.pitchBend = static_cast<float>((e.data1 | (e.data2 << 7)) - 8192) / 8192.0f;
    else if (type == 0xd0)
        controlNotes_.aftertouch = e.data1 / 127.0f;
    controlNotes_.held = downCount_;
}
const engine::PolySynthGraphPlan &NativeProcessor::modulatedPlan()
{
    if (definition_.voiceModulations.empty())
        return instrument_;
    auto &plan = voices_->modulated;
    plan = instrument_;
    for (const auto &route : definition_.voiceModulations)
    {
        float value{};
        runtime_.controlValuesNow(&route.controlNodeId, &value, 1);
        if (!std::isfinite(value))
            continue;
        if (route.depth != 0.0f)
            engine::modulatePolyVoice(plan, route.target, value, route.depth, route.index, route.minimum,
                                      route.maximum, route.logarithmic);
        else
            engine::applyPolyVoiceModulation(plan, route.target, value, route.index);
    }
    return plan;
}
bool NativeProcessor::process(NativeBlock &data)
{
    // The host's thread may not flush them: a tail dying away would cost
    // many times what the sound did.
    const cydaw::audio::ScopedNoDenormals noDenormals;
    if (valuesChanged_.exchange(false, std::memory_order_acquire))
        applyValues();
    const int nc = data.channels, frames = data.frames;
    if (frames == 0)
        return true;
    if (frames < 0 || frames > maximumBlock_ || nc < 1 || nc > preparedChannels_ || !data.output)
        return false;
    auto *const *output = pointers_.data();
    for (int c = 0; c < nc; ++c)
    {
        if (!instrument_.enabled && !data.inputs.empty() && data.inputs[0].count > 0 &&
            data.inputs[0].channels && data.inputs[0].channels[std::min(c, data.inputs[0].count - 1)])
            std::copy_n(data.inputs[0].channels[std::min(c, data.inputs[0].count - 1)], frames, output[c]);
        else
            std::fill_n(output[c], frames, 0.f);
    }
    auto incoming = std::min(data.midi.size(), midiIn_.size());
    std::copy_n(data.midi.begin(), incoming, midiIn_.begin());
    // In the order of their time, those of one sample as they came (a
    // note-off and a note-on of one key). By insertion: they come sorted
    // almost always, and the library's stable sort allocates.
    for (std::size_t i = 1; i < incoming; ++i)
        for (auto at = i; at > 0 && midiIn_[at].offset < midiIn_[at - 1].offset; --at)
            std::swap(midiIn_[at], midiIn_[at - 1]);
    auto clock = data.clock;
    clock.sampleRate = rate_;
    HostSong song{data.seconds, clock.quarterNotes, clock.beatsPerMinute};
    const SongOfBlock published(song, data);
    NativeDspRuntime::setSessionTempo(clock.beatsPerMinute);
    NativeDspRuntime::setSessionPlaying(clock.playing);
    const auto count = midiEffects_.process(midiIn_.data(), incoming, midiOut_.data(), midiOut_.size(),
                                            frames, clock, instrument_.midiEffects.get());
    const std::span<const engine::MidiEffectEvent> events{midiOut_.data(), count};
    data.midiCount = 0;
    if (definition_.producesMidi && data.midiOutput)
    {
        data.midiCount = std::min(count, data.midiCapacity);
        std::copy_n(events.begin(), data.midiCount, data.midiOutput);
    }
    // A sidechain the host leaves inactive may come with null channels.
    const auto usable = [](const auto &bus) {
        if (bus.channels == nullptr || bus.count <= 0 || bus.count > 8)
            return false;
        for (int c = 0; c < bus.count; ++c)
            if (bus.channels[c] == nullptr)
                return false;
        return true;
    };
    const auto step = graph_.modulations.empty() && definition_.voiceModulations.empty() ? frames : modulationStep;
    std::size_t heard = 0;
    for (int done = 0; done < frames;)
    {
        const auto length = std::min(step, frames - done);
        const auto seconds = data.seconds + done / rate_;
        if (voices_ != nullptr)
        {
            auto &voices = *voices_;
            voices.heard = &modulatedPlan();
            // A sampler's controllers and articulation follow its card.
            voices.synth.advance(length / rate_, clock.beatsPerMinute, &instrument_, clock.playing ? seconds : -1.0);
            cydaw::audio::SampleBuffer<float> buffer(output, nc, frames);
            voices.synth.renderNextBlock(buffer, VoiceEvents{events, frames - 1}, done, length);
            voices.heard = nullptr;
        }
        for (; heard < count && (static_cast<int>(events[heard].offset) < done + length || done + length >= frames); ++heard)
            hear(events[heard]);
        std::array<std::array<float *, 8>, NativeDspRuntime::maximumExtraInputs> channels{};
        std::array<PlanarBuffer, NativeDspRuntime::maximumExtraInputs> extra;
        std::array<const PlanarBuffer *, NativeDspRuntime::maximumExtraInputs> ptrs{};
        for (size_t i = 1; i < data.inputs.size() && i <= extra.size(); ++i)
            if (usable(data.inputs[i]))
            {
                for (int c = 0; c < data.inputs[i].count; ++c)
                    channels[i - 1][c] = data.inputs[i].channels[c] + done;
                extra[i - 1] = {channels[i - 1].data(), data.inputs[i].count, length};
                ptrs[i - 1] = &extra[i - 1];
            }
        runtime_.setExtraInputs(ptrs.data(), ptrs.size());
        runtime_.setControlNotes(controlNotes_);
        PlanarBuffer buffer{output, nc, frames};
        if (!runtime_.process(buffer, done, length, seconds))
            for (int c = 0; c < nc; ++c)
                std::fill_n(output[c] + done, length, 0.f);
        done += length;
    }
    for (int c = 0; c < nc; ++c)
        std::copy_n(output[c], frames, data.output[c]);
    return true;
}
std::vector<uint8_t> NativeProcessor::save() const
{
    std::vector<uint8_t> bytes;
    auto write = [&](auto v)
    {
        auto *p = reinterpret_cast<const uint8_t *>(&v);
        bytes.insert(bytes.end(), p, p + sizeof(v));
    };
    write(uint32_t(0x43594e31));
    write(uint32_t(1));
    write(uint32_t(definition_.parameters.size() + 1));
    for (size_t i = 0; i < definition_.parameters.size(); ++i)
    {
        write(definition_.parameters[i].id);
        write(values_[i].load());
    }
    write(programId);
    write(double(program_.load()));
    return bytes;
}
bool NativeProcessor::load(std::span<const uint8_t> bytes)
{
    if (bytes.size() < 12)
        return false;
    size_t offset = 0;
    auto read = [&](auto &v)
    {
        if (offset + sizeof(v) > bytes.size())
            return false;
        std::memcpy(&v, bytes.data() + offset, sizeof(v));
        offset += sizeof(v);
        return true;
    };
    uint32_t magic, version, count;
    read(magic);
    read(version);
    read(count);
    if (magic != 0x43594e31 || version != 1 || count > 65536 || bytes.size() != 12 + size_t(count) * 12)
        return false;
    std::vector<std::pair<uint32_t, double>> pending;
    for (uint32_t n = 0; n < count; ++n)
    {
        uint32_t id;
        double v;
        read(id);
        read(v);
        if (!std::isfinite(v))
            return false;
        pending.emplace_back(id, v);
    }
    for (auto [id, v] : pending)
        if (id == programId)
            program_ =
                int(std::clamp(v, 0.0, double(std::max<int>(0, int(definition_.programs.size()) - 1))));
        else
            setParameter(id, v);
    return true;
}
} // namespace cydaw::native
