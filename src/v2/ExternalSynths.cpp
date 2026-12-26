#include "ExternalSynths.h"

#include "../app/ExternalSynthReturn.h"
#include "GraphLayout.h"
#include "MidiDevices.h"
#include "Studio.h"
#include "Widgets.h"

#include <algorithm>
#include <cmath>

namespace cydaw::v2 {
namespace {

using cydaw::base::Result;
using cydaw::base::Text;
using cydaw::base::Value;
namespace external = engine::external_synth;

Value object() { return Value(new cydaw::base::Object()); }
void set(const Value& into, const char* key, const Value& value) { into.getDynamicObject()->setProperty(key, value); }

// The card of a chain, with its knobs' values.
std::optional<app::GraphDocument::EditorNode> cardOf(const Studio& studio, const TrackRef& track)
{
    if (const auto* slot = studio.graphFor(track))
        for (auto& node : slot->graph().editorNodes())
            if (node.typeKey == external::typeKey && !node.bypassed)
                return std::move(node);
    return std::nullopt;
}

int knobOf(const Text& binding)
{
    const auto at = binding.lastIndexOf(".external.knob");
    return at < 0 ? -1 : binding.substring(at + 14).getIntValue() - 1;
}

std::array<float, external::knobCount> valuesOf(const app::GraphDocument::EditorNode& card)
{
    std::array<float, external::knobCount> values {};
    for (const auto& parameter : card.parameters)
        if (const auto knob = knobOf(parameter.binding); knob >= 0 && knob < external::knobCount)
            values[static_cast<std::size_t>(knob)] = static_cast<float>(parameter.value);
    return values;
}

} // namespace

struct ExternalSynths::Entry {
    Settings settings;
    std::optional<app::ExternalSynthSetup> told;
    // The knobs as they were last seen: one that is elsewhere was set.
    std::optional<std::array<float, external::knobCount>> seen;
    bool active {};
    bool measuring {};
    // Its knobs are being put somewhere, not turned by anybody.
    bool settling {};
};

ExternalSynths::ExternalSynths(Studio& studio) : studio_(studio) {}
ExternalSynths::~ExternalSynths() = default;

SynthFiles& ExternalSynths::files()
{
    if (files_ == nullptr) {
        files_ = std::make_unique<SynthFiles>();
        files_->refresh();
    }
    return *files_;
}

ExternalSynths::Entry& ExternalSynths::entry(const std::uint64_t midiTrack)
{
    auto& found = entries_[midiTrack];
    if (found == nullptr)
        found = std::make_unique<Entry>();
    return *found;
}

const ExternalSynths::Entry* ExternalSynths::find(const TrackRef& track) const
{
    const auto found = track.midi && track.pad < 0 ? entries_.find(track.midiId) : entries_.end();
    return found != entries_.end() ? found->second.get() : nullptr;
}

const ExternalSynths::Settings& ExternalSynths::settings(const TrackRef& track) const
{
    static const Settings none;
    const auto* found = find(track);
    return found != nullptr ? found->settings : none;
}

bool ExternalSynths::plays(const TrackRef& track) const
{
    return track.midi && track.pad < 0 && !track.master && studio_.engine().midiTrackHasExternalSynth(track.midiId);
}

std::uint64_t ExternalSynths::card(const TrackRef& track) const
{
    if (const auto* slot = track.midi && track.pad < 0 ? studio_.graphFor(track) : nullptr)
        for (const auto& node : slot->graph().editorNodes())
            if (node.typeKey == external::typeKey)
                return node.id;
    return 0;
}

Text ExternalSynths::binding(const std::uint64_t card, const int knob)
{
    return "node." + Text(static_cast<std::int64_t>(card)) + ".external.knob" + Text(knob + 1);
}

Text ExternalSynths::label(const TrackRef& track, const Text& binding, const Text& label) const
{
    const auto knob = knobOf(binding);
    if (knob < 0)
        return label;
    const auto* found = find(track);
    return found != nullptr && static_cast<std::size_t>(knob) < found->settings.synth.parameters.size()
               ? found->settings.synth.parameters[static_cast<std::size_t>(knob)].name
               : label;
}

bool ExternalSynths::unused(const TrackRef& track, const Text& binding) const
{
    const auto knob = knobOf(binding);
    if (knob < 0)
        return false;
    const auto* found = find(track);
    const auto place = static_cast<std::size_t>(knob);
    return found == nullptr || place >= found->settings.synth.parameters.size() || found->settings.synth.parameters[place].address.empty();
}

void ExternalSynths::nameKnobs(const TrackRef& track, std::vector<app::GraphDocument::EditorNode>& nodes) const
{
    for (auto& node : nodes) {
        if (node.typeKey != external::typeKey)
            continue;
        for (auto& parameter : node.parameters)
            if (knobOf(parameter.binding) >= 0) {
                parameter.showInDevice = !unused(track, parameter.binding);
                parameter.label = label(track, parameter.binding, parameter.label);
            }
    }
}

Result ExternalSynths::insert(const TrackRef& track)
{
    if (!track.midi || track.pad >= 0 || track.master || !studio_.isValid(track))
        return Result::fail(ui::Ls("Un synth\xc3\xa9 externe joue des notes : posez-le sur une piste instrument",
                                   "An external synth plays notes: put it on an instrument track"));
    if (card(track) != 0)
        return Result::fail(ui::Ls("La piste joue d\xc3\xa9j\xc3\xa0 un synth\xc3\xa9 externe", "The track already plays an external synth"));
    auto* slot = studio_.graphFor(track);
    if (slot == nullptr)
        return Result::fail(ui::Ls("Piste introuvable", "No such track"));
    auto& graph = slot->graph();
    // In the place of the instrument: before every effect.
    const auto inside = graph.editorContainerMembers();
    const auto voice = graph.editorVoiceNodes();
    std::uint64_t first {};
    auto left = 0.0f;
    for (const auto& node : graph.editorNodes()) {
        const auto* effect = engine::effectForType(node.typeKey.toStdString());
        if (node.boundary || voice.contains(node.id) || inside.contains(node.id) || (effect != nullptr && (effect->midi || effect->control)))
            continue;
        if (first == 0 || node.position.x < left)
            first = node.id, left = node.position.x;
    }
    if (graph.insertNodeBeforeOutput(external::typeKey).failed()) {
        // A track that plays nothing yet: the card alone, into its output.
        if (const auto added = graph.insertNode(external::typeKey); added.failed())
            return added;
        std::pair<std::uint64_t, std::uint64_t> from, to;
        for (const auto& node : graph.editorNodes())
            for (const auto& port : node.ports) {
                if (port.kind != 0)
                    continue;
                if (node.typeKey == external::typeKey && !port.input && from.first == 0)
                    from = { node.id, port.id };
                else if (port.input && to.first == 0 && (node.typeKey == "master" || node.typeKey.startsWith("graph-audio-output-")))
                    to = { node.id, port.id };
            }
        if (const auto wrong = graph.editorConnect(from.first, from.second, to.first, to.second); wrong.isNotEmpty())
            return Result::fail(wrong);
    }
    const auto made = card(track);
    if (first != 0 && made != 0 && made != first)
        (void) graph.editorMoveCard(made, 0, -1, first);
    graph_layout::arrange(graph);
    studio_.markDirty();
    auto& kept = entry(track.midiId);
    if (kept.settings.synth.parameters.empty())
        if (const auto* standard = files().find("midi-standard")) {
            kept.settings.synth = *standard;
            choose(track, *standard);
        }
    return studio_.publishGraph(track, true);
}

void ExternalSynths::remove(const TrackRef& track)
{
    const auto node = card(track);
    auto* slot = studio_.graphFor(track);
    if (node == 0 || slot == nullptr)
        return;
    (void) slot->graph().editorRemoveFromChain(node);
    graph_layout::arrange(slot->graph());
    studio_.markDirty();
    (void) studio_.publishGraph(track, true);
}

void ExternalSynths::change(const TrackRef& track, Settings settings)
{
    if (!track.midi || track.pad >= 0)
        return;
    auto& kept = entry(track.midiId);
    // Another program brings its own sound: the knobs are its own again.
    if (settings.program != kept.settings.program || settings.bankHigh != kept.settings.bankHigh || settings.bankLow != kept.settings.bankLow)
        settings.touched.reset();
    kept.settings = std::move(settings);
    studio_.markDirty();
    follow(track);
}

void ExternalSynths::choose(const TrackRef& track, const SynthFile& synth)
{
    auto settings = this->settings(track);
    settings.synth = synth;
    settings.touched.reset();
    if (synth.channel > 0)
        settings.channel = synth.channel;
    settings.programChannel = synth.programChannel;
    settings.clock = settings.clock || synth.clock;
    // Its knobs where the file puts them: none of them sent before it moves.
    auto& kept = entry(track.midiId);
    kept.settings = settings;
    kept.settling = true;
    if (auto* slot = studio_.graphFor(track))
        if (const auto node = card(track); node != 0) {
            std::array<float, external::knobCount> values {};
            for (std::size_t knob = 0; knob < values.size(); ++knob) {
                if (knob < synth.parameters.size())
                    values[knob] = static_cast<float>(synth.parameters[knob].placeOf(synth.parameters[knob].fallback));
                (void) slot->graph().editorSetParameter(binding(node, static_cast<int>(knob)), values[knob]);
            }
        }
    studio_.markDirty();
    settle(track);
}

void ExternalSynths::settle(const TrackRef& track)
{
    (void) studio_.publishGraph(track, false);
    auto& kept = entry(track.midiId);
    kept.settling = false;
    if (const auto node = cardOf(studio_, track))
        kept.seen = valuesOf(*node);
}

void ExternalSynths::setPort(const TrackRef& track, const Text& identifier)
{
    studio_.engine().setMidiTrackOutput(track.midiId, identifier);
    entry(track.midiId).settings.port = identifier;
    studio_.markDirty();
    follow(track);
}

void ExternalSynths::setKnob(const TrackRef& track, const int knob, const double place)
{
    auto* slot = studio_.graphFor(track);
    const auto node = card(track);
    if (slot == nullptr || node == 0 || knob < 0 || knob >= external::knobCount)
        return;
    (void) slot->graph().editorSetParameter(binding(node, knob), std::clamp(place, 0.0, static_cast<double>(external::knobMaximum)));
    studio_.markDirty();
}

double ExternalSynths::knob(const TrackRef& track, const int knob) const
{
    const auto found = cardOf(studio_, track);
    return found && knob >= 0 && knob < external::knobCount ? valuesOf(*found)[static_cast<std::size_t>(knob)] : 0.0;
}

// ---- The engine follows ---------------------------------------------------------------------------

void ExternalSynths::follow(const TrackRef& track)
{
    if (!track.midi || track.pad >= 0 || track.master)
        return;
    auto& engine = studio_.engine();
    if (!engine.midiTrackHasExternalSynth(track.midiId)) {
        // Taken away: the notes no longer go to its port either (it comes
        // back with the card).
        if (const auto found = entries_.find(track.midiId); found != entries_.end() && found->second->active) {
            auto& gone = *found->second;
            gone.active = false;
            gone.told.reset();
            gone.settings.port = engine.midiTrackOutput(track.midiId);
            engine.setMidiTrackExternalSynth(track.midiId, std::nullopt);
            engine.setMidiTrackOutput(track.midiId, {});
        }
        return;
    }
    auto& kept = entry(track.midiId);
    if (!std::exchange(kept.active, true) && engine.midiTrackOutput(track.midiId).isEmpty() && kept.settings.port.isNotEmpty())
        engine.setMidiTrackOutput(track.midiId, kept.settings.port);
    kept.settings.port = engine.midiTrackOutput(track.midiId);
    tell(track, kept);
}

void ExternalSynths::tell(const TrackRef& track, Entry& kept)
{
    const auto node = cardOf(studio_, track);
    if (!node)
        return;
    auto& settings = kept.settings;
    const auto values = valuesOf(*node);
    if (kept.seen && !kept.settling)
        for (std::size_t knob = 0; knob < settings.synth.parameters.size() && knob < values.size(); ++knob)
            if (std::abs((*kept.seen)[knob] - values[knob]) > 1.0e-4f)
                settings.touched.set(knob);
    kept.seen = values;

    app::ExternalSynthSetup setup;
    setup.channel = settings.channel;
    setup.programChannel = settings.programChannel;
    setup.bankHigh = settings.bankHigh;
    setup.bankLow = settings.bankLow;
    setup.program = settings.program;
    setup.transport = settings.transport;
    setup.clock = settings.clock && (clockElsewhere_.isEmpty() || clockElsewhere_ != settings.port);
    setup.returnAfterEffects = settings.afterEffects;
    // The input it was saved with may be another's here: by its name then.
    for (const auto& bus : studio_.engine().virtualBuses())
        if (bus.direction == app::VirtualBusDirection::input && settings.returnBus != 0
            && (bus.id == settings.returnBus || (setup.returnBus == 0 && bus.name == settings.returnName)))
            setup.returnBus = bus.id;
    setup.latencySeconds = settings.latencyMs * 0.001;
    setup.touched = settings.touched;
    for (const auto& parameter : settings.synth.parameters)
        setup.knobs.push_back({ parameter.address, parameter.minimum * parameter.step, parameter.maximum * parameter.step, parameter.full(),
                                parameter.step, parameter.channel });
    // A knob that moves says so itself: only what it is set to matters here.
    if (kept.told) {
        setup.values = kept.told->values;
        if (setup == *kept.told)
            return;
    }
    setup.values = values;
    studio_.engine().setMidiTrackExternalSynth(track.midiId, setup);
    kept.told = std::move(setup);
}

void ExternalSynths::tick()
{
    for (auto& [id, kept] : entries_) {
        const TrackRef track { true, 0, id };
        if (kept->active) {
            // Its port chosen in the Routing panel, or its track gone.
            if (!studio_.isValid(track)) {
                kept->active = false;
                continue;
            }
            kept->settings.port = studio_.engine().midiTrackOutput(id);
        }
        if (!kept->measuring)
            continue;
        const auto now = studio_.engine().externalSynthState(id);
        using Measure = app::ExternalSynthState::Measure;
        if (now.measure == Measure::running)
            continue;
        kept->measuring = false;
        if (now.measure == Measure::done) {
            auto settings = kept->settings;
            settings.latencyMs = std::round(now.measuredSeconds * 1.0e5) / 100.0;
            change(track, std::move(settings));
        }
    }
}

void ExternalSynths::setClockElsewhere(const Text& port)
{
    if (port == clockElsewhere_)
        return;
    clockElsewhere_ = port;
    for (const auto& [id, kept] : entries_)
        if (kept->active)
            follow({ true, 0, id });
}

Result ExternalSynths::measure(const TrackRef& track)
{
    if (!plays(track))
        return Result::fail(ui::Ls("La piste ne joue aucun synth\xc3\xa9 externe", "The track plays no external synth"));
    const auto started = studio_.engine().measureExternalSynth(track.midiId);
    if (started.wasOk())
        entry(track.midiId).measuring = true;
    return started;
}

app::ExternalSynthState ExternalSynths::state(const TrackRef& track) const
{
    return plays(track) ? studio_.engine().externalSynthState(track.midiId) : app::ExternalSynthState {};
}

Text ExternalSynths::refusal(const std::optional<TrackRef>& onlyTrack) const
{
    const auto infos = studio_.engine().midiTrackSummaries();
    for (const auto& info : infos) {
        const TrackRef track { true, 0, info.id };
        // (One bounced or frozen is muted: its audio plays instead.)
        if (!plays(track) || (onlyTrack ? *onlyTrack != track : studio_.trackMix(track).muted))
            continue;
        const auto* clips = studio_.engine().midiClipsView(info.id);
        if (clips == nullptr || std::none_of(clips->begin(), clips->end(), [](const auto& clip) { return clip.launcherScene < 0 && !clip.notes.empty(); }))
            continue;
        return Text::fromUTF8("\xc2\xab ") + studio_.trackName(track) + Text::fromUTF8(" \xc2\xbb ")
               + ui::Ls("joue un synth\xc3\xa9 mat\xc3\xa9riel, qu'un rendu plus rapide que la musique ne peut pas entendre. "
                        "Faites d'abord un Bounce en WAV de la piste (en temps r\xc3\xa9""el), ou utilisez Exporter le mix, en temps r\xc3\xa9""el lui aussi.",
                        "plays a hardware synth, which a render faster than the music cannot hear. "
                        "Bounce the track to WAV first (in real time), or use Export the mix, in real time too.");
    }
    return {};
}

// ---- With the project -----------------------------------------------------------------------------

Value ExternalSynths::toValue(const std::uint64_t midiTrack) const
{
    const auto found = entries_.find(midiTrack);
    if (found == entries_.end() || (!found->second->active && card({ true, 0, midiTrack }) == 0))
        return {};
    const auto& settings = found->second->settings;
    const auto saved = object();
    set(saved, "synth", settings.synth.toValue());
    set(saved, "channel", settings.channel);
    if (settings.programChannel > 0)
        set(saved, "programChannel", settings.programChannel);
    if (settings.bankHigh >= 0)
        set(saved, "bankHigh", settings.bankHigh);
    if (settings.bankLow >= 0)
        set(saved, "bankLow", settings.bankLow);
    if (settings.program >= 0)
        set(saved, "program", settings.program);
    set(saved, "clock", settings.clock);
    set(saved, "transport", settings.transport);
    if (settings.returnBus != 0) {
        const auto back = object();
        set(back, "bus", static_cast<std::int64_t>(settings.returnBus));
        set(back, "name", settings.returnName);
        set(back, "afterEffects", settings.afterEffects);
        set(saved, "return", back);
    }
    set(saved, "latencyMs", settings.latencyMs);
    cydaw::base::Array<Value> touched;
    for (int knob = 0; knob < external::knobCount; ++knob)
        if (settings.touched[static_cast<std::size_t>(knob)])
            touched.add(knob);
    set(saved, "touched", touched);
    // (Its port is the track's MIDI output; kept here for a card set aside.)
    if (settings.port.isNotEmpty())
        set(saved, "port", settings.port);
    return saved;
}

void ExternalSynths::restore(const std::uint64_t midiTrack, const Value& saved)
{
    if (!saved.isObject()) {
        entries_.erase(midiTrack);
        return;
    }
    auto& kept = entry(midiTrack);
    kept = {};
    auto& settings = kept.settings;
    const auto whole = [&saved](const char* key, const int fallback, const int least, const int most) {
        const auto said = saved.getProperty(key, {});
        return said.isVoid() ? fallback : std::clamp(static_cast<int>(said), least, most);
    };
    if (auto synth = SynthFile::from(saved.getProperty("synth", {})))
        settings.synth = std::move(*synth);
    settings.channel = whole("channel", 1, 1, 16);
    settings.programChannel = whole("programChannel", 0, 0, 16);
    settings.bankHigh = whole("bankHigh", -1, -1, 127);
    settings.bankLow = whole("bankLow", -1, -1, 127);
    settings.program = whole("program", -1, -1, 127);
    settings.clock = static_cast<bool>(saved.getProperty("clock", false));
    settings.transport = static_cast<bool>(saved.getProperty("transport", true));
    if (const auto back = saved.getProperty("return", {}); back.isObject()) {
        settings.returnBus = static_cast<std::uint64_t>(static_cast<std::int64_t>(back.getProperty("bus", 0)));
        settings.returnName = back.getProperty("name", {}).toString();
        settings.afterEffects = static_cast<bool>(back.getProperty("afterEffects", true));
    }
    const auto latency = static_cast<double>(saved.getProperty("latencyMs", 0.0));
    settings.latencyMs = std::isfinite(latency) ? std::clamp(latency, 0.0, 2'000.0) : 0.0;
    const auto touched = saved.getProperty("touched", {});
    if (const auto* list = touched.getArray())
        for (const auto& knob : *list)
            if (const auto index = static_cast<int>(knob); index >= 0 && index < external::knobCount)
                settings.touched.set(static_cast<std::size_t>(index));
    settings.port = cydaw::midi::portIdentifier(saved.getProperty("port", {}).toString());
}

Value ExternalSynths::presetState(const TrackRef& track) const
{
    auto saved = track.midi && track.pad < 0 ? toValue(track.midiId) : Value();
    if (auto* object = saved.getDynamicObject())
        for (const auto* key : { "port", "return", "latencyMs" })
            object->removeProperty(key);
    return saved;
}

void ExternalSynths::applyPreset(const TrackRef& track, const Value& saved)
{
    if (!saved.isObject() || !track.midi || track.pad >= 0)
        return;
    const auto wired = settings(track);
    restore(track.midiId, saved);
    auto& kept = entry(track.midiId);
    kept.active = kept.settling = true;
    kept.settings.returnBus = wired.returnBus;
    kept.settings.returnName = wired.returnName;
    kept.settings.afterEffects = wired.afterEffects;
    kept.settings.latencyMs = wired.latencyMs;
    kept.settings.port = wired.port;
}

// ---- The control port -----------------------------------------------------------------------------

Value ExternalSynths::describe(const TrackRef& track) const
{
    const auto answer = object();
    const auto node = card(track);
    set(answer, "on", plays(track));
    set(answer, "card", static_cast<std::int64_t>(node));
    if (node == 0)
        return answer;
    const auto& settings = this->settings(track);
    const auto now = state(track);
    const auto port = object();
    const auto identifier = studio_.engine().midiTrackOutput(track.midiId);
    set(port, "id", identifier);
    set(port, "name", identifier.isNotEmpty() ? midi_devices::outputName(identifier) : Text());
    set(port, "open", now.open);
    set(answer, "port", port);
    set(answer, "channel", settings.channel);
    set(answer, "programChannel", settings.programChannel);
    set(answer, "bankHigh", settings.bankHigh);
    set(answer, "bankLow", settings.bankLow);
    set(answer, "program", settings.program);
    set(answer, "clock", settings.clock);
    set(answer, "transport", settings.transport);
    set(answer, "clockElsewhere", clockElsewhere_.isNotEmpty() && clockElsewhere_ == identifier);
    const auto back = object();
    set(back, "bus", static_cast<std::int64_t>(settings.returnBus));
    set(back, "name", settings.returnName);
    set(back, "afterEffects", settings.afterEffects);
    set(answer, "return", back);
    set(answer, "latencyMs", settings.latencyMs);
    const auto measure = object();
    using Measure = app::ExternalSynthState::Measure;
    set(measure, "state", now.measure == Measure::running  ? "running"
                          : now.measure == Measure::done   ? "done"
                          : now.measure == Measure::silent ? "silent"
                                                           : "none");
    set(measure, "ms", now.measuredSeconds * 1'000.0);
    set(measure, "spreadMs", now.spreadSeconds * 1'000.0);
    set(answer, "measure", measure);
    set(answer, "level", static_cast<double>(now.level));
    const auto synth = object();
    set(synth, "id", Text(settings.synth.id));
    set(synth, "name", settings.synth.name);
    set(synth, "programs", settings.synth.programs);
    set(answer, "synth", synth);
    cydaw::base::Array<Value> knobs;
    const auto shown = cardOf(studio_, track);
    const auto values = shown ? valuesOf(*shown) : std::array<float, external::knobCount> {};
    for (std::size_t index = 0; index < settings.synth.parameters.size(); ++index) {
        const auto& parameter = settings.synth.parameters[index];
        if (parameter.address.empty())
            continue;
        const auto entry = object();
        set(entry, "index", static_cast<int>(index));
        set(entry, "name", parameter.name);
        set(entry, "group", parameter.group);
        set(entry, "address", Text(parameter.address));
        set(entry, "place", static_cast<double>(values[index]));
        set(entry, "value", parameter.valueAt(values[index]));
        set(entry, "text", parameter.text(values[index]));
        set(entry, "set", settings.touched[index]);
        set(entry, "binding", binding(node, static_cast<int>(index)));
        knobs.add(entry);
    }
    set(answer, "knobs", knobs);
    return answer;
}

Value ExternalSynths::command(const TrackRef& track, const Value& request, Text& error)
{
    // (A measure that has just ended is kept before anything is said of it.)
    tick();
    const auto action = request.getProperty("action", "status").toString();
    const auto fail = [&error](const Text& why) {
        error = why;
        return Value();
    };
    const auto fileOf = [&request] {
        const auto path = request.getProperty("file", {}).toString();
        return cydaw::base::File::isAbsolutePath(path) ? cydaw::base::File(path) : cydaw::base::File();
    };
    if (action == "synths") {
        files().refresh();
        cydaw::base::Array<Value> list;
        for (const auto& synth : files().all()) {
            const auto entry = object();
            set(entry, "id", Text(synth.id));
            set(entry, "name", synth.name);
            set(entry, "description", synth.description);
            set(entry, "shipped", synth.shipped);
            set(entry, "parameters", static_cast<int>(synth.parameters.size()));
            set(entry, "document", synth.documentUrl);
            set(entry, "file", synth.file.getFullPathName());
            list.add(entry);
        }
        const auto answer = object();
        set(answer, "synths", list);
        set(answer, "folder", SynthFiles::userFolder().getFullPathName());
        return answer;
    }
    if (action == "import_synth") {
        const auto file = fileOf();
        const auto content = file.existsAsFile() ? cydaw::base::JSON::parse(file.loadFileAsString()) : Value();
        if (const auto wrong = SynthFile::problemOf(content); wrong.isNotEmpty())
            return fail(wrong);
        auto synth = *SynthFile::from(content);
        if (synth.name.trim().isEmpty())
            synth.name = file.getFileNameWithoutExtension();
        const auto id = files().import(synth, error);
        if (id.empty())
            return {};
        const auto answer = object();
        set(answer, "id", Text(id));
        return answer;
    }
    if (action == "remove_synth")
        return files().remove(request.getProperty("synth", {}).toString().toStdString()) ? object()
                                                                                          : fail("no such synth file of yours");
    if (!track.midi || track.pad >= 0 || !studio_.isValid(track))
        return fail(ui::Ls("Piste instrument introuvable", "No such instrument track"));
    if (action == "insert") {
        if (const auto done = studio_.insertDevice(track, external::typeKey); done.failed())
            return fail(done.getErrorMessage());
    } else if (action != "status" && card(track) == 0) {
        return fail("the track plays no external synth: insert one first");
    } else if (action == "remove") {
        remove(track);
    } else if (action == "set") {
        auto settings = this->settings(track);
        const auto whole = [&request](const char* key, int& into, const int least, const int most) {
            if (const auto said = request.getProperty(key, {}); !said.isVoid())
                into = std::clamp(static_cast<int>(said), least, most);
        };
        const auto flag = [&request](const char* key, bool& into) {
            if (const auto said = request.getProperty(key, {}); !said.isVoid())
                into = static_cast<bool>(said);
        };
        if (const auto port = request.getProperty("port", {}); !port.isVoid()) {
            auto identifier = port.toString();
            if (identifier.isNotEmpty()) {
                const auto outputs = midi_devices::outputs();
                const auto known = std::find_if(outputs.begin(), outputs.end(), [&identifier](const auto& device) {
                    return device.identifier == identifier || device.name == identifier;
                });
                if (known == outputs.end())
                    return fail("no MIDI output \"" + identifier + "\"");
                identifier = known->identifier;
            }
            setPort(track, identifier);
            settings.port = identifier;
        }
        whole("channel", settings.channel, 1, 16);
        whole("programChannel", settings.programChannel, 0, 16);
        whole("bankHigh", settings.bankHigh, -1, 127);
        whole("bankLow", settings.bankLow, -1, 127);
        whole("program", settings.program, -1, 127);
        flag("clock", settings.clock);
        flag("transport", settings.transport);
        flag("afterEffects", settings.afterEffects);
        if (const auto latency = request.getProperty("latencyMs", {}); !latency.isVoid()) {
            const auto typed = static_cast<double>(latency);
            settings.latencyMs = std::isfinite(typed) ? std::clamp(typed, 0.0, 2'000.0) : 0.0;
        }
        if (const auto back = request.getProperty("return", {}); !back.isVoid()) {
            settings.returnBus = 0;
            settings.returnName = {};
            const auto wanted = back.toString();
            for (const auto& bus : studio_.engine().virtualBuses())
                if (bus.direction == app::VirtualBusDirection::input && (bus.name == wanted || Text(static_cast<std::int64_t>(bus.id)) == wanted)) {
                    settings.returnBus = bus.id;
                    settings.returnName = bus.name;
                }
            if (settings.returnBus == 0 && wanted.isNotEmpty() && wanted != "0")
                return fail("no input \"" + wanted + "\"");
        }
        change(track, std::move(settings));
    } else if (action == "synth") {
        const auto id = request.getProperty("synth", {}).toString().toStdString();
        if (const auto content = request.getProperty("content", {}); content.isObject()) {
            if (const auto wrong = SynthFile::problemOf(content); wrong.isNotEmpty())
                return fail(wrong);
            choose(track, *SynthFile::from(content));
        } else if (const auto* synth = files().find(id)) {
            choose(track, *synth);
        } else {
            return fail("no synth file \"" + Text(id) + "\"");
        }
    } else if (action == "knob") {
        const auto& parameters = settings(track).synth.parameters;
        auto index = -1;
        if (const auto said = request.getProperty("index", {}); !said.isVoid())
            index = static_cast<int>(said);
        else
            for (std::size_t at = 0; at < parameters.size(); ++at)
                if (index < 0 && !parameters[at].address.empty() && parameters[at].name.equalsIgnoreCase(request.getProperty("name", {}).toString()))
                    index = static_cast<int>(at);
        if (index < 0 || static_cast<std::size_t>(index) >= parameters.size())
            return fail("no such knob");
        setKnob(track, index, parameters[static_cast<std::size_t>(index)].placeOf(static_cast<double>(request.getProperty("value", 0.0))));
    } else if (action == "edit_knob") {
        // Its name, its address, its course: a synth made by hand.
        auto settings = this->settings(track);
        auto content = settings.synth.toValue();
        auto* list = content.getProperty("parameters", {}).getArray();
        const auto index = static_cast<int>(request.getProperty("index", list != nullptr ? list->size() : 0));
        if (list == nullptr || index < 0 || index > list->size() || index >= external::knobCount)
            return fail("no such knob");
        auto entry = index < list->size() ? list->getReference(index) : object();
        for (const auto* key : { "name", "group", "address", "minimum", "maximum", "default", "step", "unit", "channel", "values" })
            if (const auto said = request.getProperty(key, {}); !said.isVoid())
                set(entry, key, said);
        if (!synthAddressOk(entry.getProperty("address", {}).toString().trim().toLowerCase().toStdString()))
            return fail("the address is cc/<n>, cc14/<n>, nrpn/<n>, rpn/<n>, bend, pressure or sysex/<bytes with vv>");
        if (index == list->size())
            list->add(entry);
        if (auto synth = SynthFile::from(content)) {
            synth->id = settings.synth.id;
            settings.synth = std::move(*synth);
        }
        change(track, std::move(settings));
    } else if (action == "save_synth" || action == "export_synth") {
        auto synth = settings(track).synth;
        if (const auto name = request.getProperty("name", {}).toString().trim(); name.isNotEmpty())
            synth.name = name;
        if (action == "export_synth") {
            const auto file = fileOf();
            if (file == cydaw::base::File {} || !file.replaceWithText(cydaw::base::JSON::toString(synth.toValue(), false)))
                return fail("give a file's whole path to write");
        } else {
            const auto id = files().save(synth, error);
            if (id.empty())
                return {};
            auto settings = this->settings(track);
            settings.synth.name = synth.name;
            settings.synth.id = id;
            change(track, std::move(settings));
        }
    } else if (action == "send") {
        studio_.engine().recallExternalSynth(track.midiId);
    } else if (action == "measure") {
        if (const auto started = measure(track); started.failed())
            return fail(started.getErrorMessage());
    } else if (action != "status") {
        return fail("actions: status, insert, remove, set, synth, knob, edit_knob, send, measure, synths, save_synth, export_synth, "
                    "import_synth, remove_synth");
    }
    return describe(track);
}

} // namespace cydaw::v2
