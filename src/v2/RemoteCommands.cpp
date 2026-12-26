#include <cydaw/audio/Math.h>
#include <cydaw/base/Utilities.h>
#include <cydaw/midi/Devices.h>
#include <cydaw/midi/LiveInput.h>
#include <cydaw/audio/Devices.h>
#include <cydaw/audio/SampleBuffer.h>
#include <cydaw/base/Thread.h>
#include <cydaw/integration/AudioFiles.h>
#include <cydaw/base/File.h>
#include <cydaw/integration/CyAudioCoreAudioFormats.h>
#include "PluginFiles.h"
// The control port's commands for CyDAW 2, one function per verb, on the
// message thread. A port of CyDAW 1's WorkspaceComponentRemote.cpp: the same
// verbs, parameters, answers and messages, so tools/mcp/cydaw_mcp_server.py
// and tools/mcp/cydaw_mcp_check.py work unchanged. The session is the
// Studio; a track's graph is edited in place in its own GraphSlot and
// published to the engine after every edit; what the interface shows goes
// through RemoteUi.
#include "RemoteCommands.h"
#include "../app/ClipControllers.h"
#include "../app/ClipWindow.h"
#include "GraphRemote.h"
#include "MissingFiles.h"
#include "CustomInterface.h"
#include "InterfaceEditor.h"
#include "Presets.h"
#include "NativeDspGraphState.h"
#include "SamplerMapFile.h"
#include "SoundModelFile.h"
#include "GraphPolySynthRenderer.h"
#include "NativeDspRuntime.h"
#include "KeyLatencyProbe.h"
#include "Locations.h"

#include "ExternalSynths.h"
#include "GraphLayout.h"
#include "GraphScene.h"
#include "Localization.h"
#include "Widgets.h"
#include "ProjectImport.h"
#include "ProjectRecovery.h"
#include "VirtualAudioBus.h"

#include <cydaw/engine/ChannelLayout.h>
#include <cydaw/engine/KickSynth.h>
#include <cydaw/engine/EffectCatalogue.h>
#include <cydaw/engine/Modulators.h>
#include <cydaw/engine/DrumKit.h>
#include <cydaw/engine/SynthFamily.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace cydaw::v2 {

using PresetMenuCapture = std::function<cydaw::base::Value()>;
using PresetMenuApply = std::function<bool(const cydaw::base::Value&, cydaw::base::Text&)>;
namespace {

using Engine = app::AudioTrackController;

cydaw::base::Value object()
{
    return cydaw::base::Value(new cydaw::base::Object());
}

void set(cydaw::base::Value& target, const char* name, const cydaw::base::Value& value)
{
    if (auto* dynamic = target.getDynamicObject())
        dynamic->setProperty(name, value);
}

cydaw::base::Value ok(const cydaw::base::Value& result)
{
    auto reply = object();
    set(reply, "ok", true);
    set(reply, "result", result);
    return reply;
}

const char* offlineWord(const app::IsolatedPluginHost::Offline reason)
{
    using Offline = app::IsolatedPluginHost::Offline;
    switch (reason) {
    case Offline::missing: return "missing";
    case Offline::failed: return "failed";
    case Offline::notAllowed: return "not_allowed";
    case Offline::stateRefused: return "settings_refused";
    case Offline::none: break;
    }
    return "";
}

cydaw::base::Value fail(const cydaw::base::Text& message)
{
    auto reply = object();
    set(reply, "ok", false);
    set(reply, "error", message);
    return reply;
}

// Identifiers travel as strings: a 64-bit id does not survive JSON's
// doubles.
cydaw::base::Value idOf(const std::uint64_t id)
{
    return cydaw::base::Text(static_cast<std::int64_t>(id));
}

std::uint64_t idFrom(const cydaw::base::Value& value)
{
    return static_cast<std::uint64_t>(value.toString().getLargeIntValue());
}

cydaw::base::Value strings(const cydaw::base::TextList& values)
{
    cydaw::base::Array<cydaw::base::Value> out;
    for (const auto& value : values)
        out.add(value);
    return out;
}

cydaw::base::File fileFor(const cydaw::base::Text& path)
{
    return cydaw::base::File::isAbsolutePath(path) ? cydaw::base::File(path)
                                            : cydaw::base::File::getCurrentWorkingDirectory().getChildFile(path);
}

cydaw::base::File templatesFolder()
{
    return cydaw::base::File::getSpecialLocation(cydaw::base::File::currentExecutableFile).getSiblingFile("templates");
}

double numberOf(const cydaw::base::Value& value, const char* name, const double fallback)
{
    const auto field = value.getProperty(name, cydaw::base::Value());
    return field.isVoid() ? fallback : static_cast<double>(field);
}

cydaw::base::Text colourText(const std::uint32_t argb)
{
    return "#" + cydaw::base::Colour(argb).toDisplayString(false);
}

std::uint32_t colourFrom(const cydaw::base::Text& text)
{
    auto hex = text.trim().trimCharactersAtStart("#");
    if (hex.length() == 6)
        hex = "ff" + hex;
    return hex.length() == 8 ? static_cast<std::uint32_t>(hex.getHexValue64()) : 0u;
}

// A PNG's size, read from its header (IHDR follows the signature).
cydaw::base::Point<int> pngSize(const cydaw::base::File& file)
{
    cydaw::base::FileInputStream stream(file);
    std::array<std::uint8_t, 24> header {};
    if (!stream.openedOk() || stream.read(header.data(), static_cast<int>(header.size())) != static_cast<int>(header.size()))
        return {};
    const auto word = [&header](const std::size_t at) {
        return static_cast<int>((static_cast<std::uint32_t>(header[at]) << 24) | (static_cast<std::uint32_t>(header[at + 1]) << 16)
                                | (static_cast<std::uint32_t>(header[at + 2]) << 8) | static_cast<std::uint32_t>(header[at + 3]));
    };
    return { word(16), word(20) };
}

struct RemoteTrack {
    bool midi {};
    std::size_t index {};   // audio: the track index; MIDI: its position
    std::uint64_t id {};    // MIDI only
    std::size_t channel {}; // the combined index: audio tracks, then MIDI
    bool bus {};            // a virtual bus — "bus:<name|id>"
    std::uint64_t busId {};
    bool master {};         // the master track ("master"): its graph only

    [[nodiscard]] TrackRef ref() const noexcept
    {
        if (master)
            return Studio::masterTrack();
        return midi ? TrackRef { true, 0, id } : TrackRef { false, index, 0 };
    }
};

// The graph a command edits: a track's, or a bus's.
struct GraphTarget {
    GraphSlot* slot {};
    std::optional<TrackRef> track; // empty for a bus
    std::uint64_t busId {};
    // The device the workshop edits ("track": "workshop"), not a track's.
    bool workshop {};

    [[nodiscard]] app::GraphDocument& graph() const noexcept { return slot->graph(); }
};

class Commands final {
public:
    Commands(Studio& studio, RemoteUi& ui, const cydaw::base::Value& request, bool selectInspectedGraph)
        : studio_(studio),
          engine_(studio.engine()),
          ui_(ui),
          request_(request),
          command_(request.getProperty("cmd", cydaw::base::Value()).toString().toRawUTF8()),
          selectInspectedGraph_(selectInspectedGraph)
    {
    }

    cydaw::base::Value run();

private:
    // ---- The request -----------------------------------------------------------------
    [[nodiscard]] cydaw::base::Text text(const char* name) const
    {
        return request_.getProperty(name, cydaw::base::Value()).toString();
    }
    [[nodiscard]] bool has(const char* name) const
    {
        return !request_.getProperty(name, cydaw::base::Value()).isVoid();
    }
    [[nodiscard]] double number(const char* name, const double fallback) const
    {
        return numberOf(request_, name, fallback);
    }
    [[nodiscard]] bool flag(const char* name, const bool fallback) const
    {
        return static_cast<bool>(request_.getProperty(name, fallback));
    }

    // ---- What the session looks like ---------------------------------------------------
    [[nodiscard]] cydaw::base::TextList deviceNames(const TrackRef& track, const int limit) const
    {
        if (const auto* slot = studio_.graphFor(track))
            return slot->graph().deviceNames(limit);
        return {};
    }

    [[nodiscard]] cydaw::base::Value describeTracks() const
    {
        cydaw::base::Array<cydaw::base::Value> audioTracks;
        for (std::size_t index = 0; index < engine_.trackCount(); ++index) {
            const auto info = engine_.trackInfo(index);
            const TrackRef ref { false, index, 0 };
            auto name = studio_.trackName(ref);
            if (name.isEmpty())
                name = info.file.getFileNameWithoutExtension();
            auto entry = object();
            set(entry, "index", static_cast<int>(index));
            set(entry, "kind", "audio");
            set(entry, "name", name);
            set(entry, "file", info.file.getFullPathName());
            set(entry, "lengthSeconds", info.lengthSeconds);
            set(entry, "gainDb", info.gainDb);
            set(entry, "pan", info.pan);
            set(entry, "muted", info.muted);
            set(entry, "solo", info.solo);
            set(entry, "armed", info.armed);
            set(entry, "colour", colourText(studio_.trackColour(ref)));
            set(entry, "inputBus", idOf(info.inputBusId));
            set(entry, "inputAfterEffects", engine_.trackMixState(index).inputAfterEffects);
            set(entry, "channels", studio_.trackChannels(ref));
            set(entry, "format", cydaw::base::Text(std::string(cydaw::engine::layoutKey(studio_.trackChannels(ref)))));
            set(entry, "clips", static_cast<int>(info.clips.size()));
            set(entry, "devices", strings(deviceNames(ref, 16)));
            cydaw::base::Array<cydaw::base::Value> plugins;
            for (std::size_t plugin = 0; plugin < info.plugins.size(); ++plugin) {
                auto pluginEntry = object();
                set(pluginEntry, "index", static_cast<int>(plugin));
                set(pluginEntry, "name", info.plugins[plugin].name);
                set(pluginEntry, "file", info.plugins[plugin].file.getFullPathName());
                set(pluginEntry, "running", info.plugins[plugin].running);
                if (info.plugins[plugin].offline != app::IsolatedPluginHost::Offline::none) {
                    set(pluginEntry, "offline", offlineWord(info.plugins[plugin].offline));
                    set(pluginEntry, "status", info.plugins[plugin].status);
                }
                set(pluginEntry, "latencySamples", info.plugins[plugin].latencySamples);
                set(pluginEntry, "missedBlocks", static_cast<std::int64_t>(info.plugins[plugin].missedBlocks));
                const auto& sleep = info.plugins[plugin].sleep;
                set(pluginEntry, "sleepAvailable", sleep.available);
                set(pluginEntry, "sleeping", sleep.sleeping);
                set(pluginEntry, "processedBlocks", static_cast<std::int64_t>(sleep.processedBlocks));
                set(pluginEntry, "skippedBlocks", static_cast<std::int64_t>(sleep.skippedBlocks));
                plugins.add(pluginEntry);
            }
            set(entry, "plugins", plugins);
            // Its devices' latency, and the wait the mix gives it.
            set(entry, "latencySamples", engine_.trackLatencySamples(index));
            set(entry, "compensationSamples", engine_.trackCompensationSamples(index));
            if (studio_.isBusTrack(ref))
                set(entry, "bus", true);
            set(entry, "outputs", outputsSummary(ref));
            if (const auto inputs = studio_.trackInputs(ref); !inputs.empty())
                set(entry, "inputs", inputsSummary(ref));
            // A hybrid track's companion: the track it holds the clips of.
            if (studio_.isCompanion(ref))
                set(entry, "companionOf", studio_.trackName(studio_.shownTrackOf(ref)));
            audioTracks.add(entry);
        }
        cydaw::base::Array<cydaw::base::Value> midiTracks;
        const auto tracks = engine_.midiTracks();
        for (std::size_t position = 0; position < tracks.size(); ++position) {
            const auto& info = tracks[position];
            const TrackRef ref { true, 0, info.id };
            auto entry = object();
            set(entry, "index", static_cast<int>(engine_.trackCount() + position));
            set(entry, "kind", "midi");
            set(entry, "id", idOf(info.id));
            set(entry, "outputs", outputsSummary(ref));
            if (const auto inputs = studio_.trackInputs(ref); !inputs.empty())
                set(entry, "inputs", inputsSummary(ref));
            set(entry, "name", info.name);
            set(entry, "gainDb", info.gainDb);
            set(entry, "pan", info.pan);
            set(entry, "muted", info.muted);
            set(entry, "solo", info.solo);
            set(entry, "armed", info.armed);
            set(entry, "colour", colourText(studio_.trackColour(ref)));
            set(entry, "devices", strings(deviceNames(ref, 16)));
            set(entry, "latencySamples", engine_.midiTrackLatencySamples(info.id));
            set(entry, "compensationSamples", engine_.midiTrackCompensationSamples(info.id));
            // The MIDI effects its notes go through, by type, in order.
            {
                cydaw::base::Array<cydaw::base::Value> effects;
                if (const auto plan = engine_.midiTrackInstrumentGraph(info.id); plan.midiEffects != nullptr)
                    for (std::size_t index = 0; index < plan.midiEffects->count; ++index)
                        if (const auto* effect = engine::effectForKind(plan.midiEffects->effects[index].kind))
                            effects.add(cydaw::base::Text(std::string(effect->typeKey)));
                set(entry, "midiEffects", effects);
            }
            cydaw::base::Array<cydaw::base::Value> clips;
            for (const auto& clip : info.clips) {
                auto clipEntry = object();
                set(clipEntry, "id", idOf(clip.id));
                set(clipEntry, "name", clip.name);
                set(clipEntry, "startBeats", clip.startBeats);
                set(clipEntry, "lengthBeats", clip.lengthBeats);
                set(clipEntry, "looping", clip.looping);
                set(clipEntry, "scene", clip.launcherScene);
                set(clipEntry, "colour", colourText(clip.colour));
                set(clipEntry, "notes", static_cast<int>(clip.notes.size()));
                clips.add(clipEntry);
            }
            set(entry, "clips", clips);
            if (studio_.isCompanion(ref))
                set(entry, "companionOf", studio_.trackName(studio_.shownTrackOf(ref)));
            midiTracks.add(entry);
        }
        auto result = object();
        set(result, "audioTracks", audioTracks);
        set(result, "midiTracks", midiTracks);
        // Every track in the order shown (every kind together), by name; a
        // group track and the group each is in.
        cydaw::base::Array<cydaw::base::Value> order;
        for (const auto& shown : studio_.tracks()) {
            auto entry = object();
            set(entry, "name", studio_.trackName(shown));
            set(entry, "kind", shown.midi ? cydaw::base::Text("midi") : studio_.isBusTrack(shown) ? cydaw::base::Text("bus") : cydaw::base::Text("audio"));
            if (studio_.isGroupTrack(shown)) {
                set(entry, "group", true);
                set(entry, "folded", studio_.isFolded(shown));
            }
            if (const auto group = studio_.groupOf(shown))
                set(entry, "inGroup", studio_.trackName(*group));
            // A hybrid track: its companion's kind, named "<name>@midi" or
            // "<name>@audio" by the commands.
            if (const auto companion = studio_.companionOf(shown))
                set(entry, "hybrid", companion->midi ? cydaw::base::Text("midi") : cydaw::base::Text("audio"));
            order.add(entry);
        }
        set(result, "order", order);
        return result;
    }

    [[nodiscard]] cydaw::base::Value describeBuses() const
    {
        cydaw::base::Array<cydaw::base::Value> buses;
        for (const auto& bus : engine_.virtualBuses()) {
            auto entry = object();
            set(entry, "id", idOf(bus.id));
            set(entry, "name", bus.name);
            set(entry, "direction", bus.direction == app::VirtualBusDirection::input ? "input" : "output");
            set(entry, "channels", bus.channels);
            set(entry, "physicalA", bus.physicalChannelA);
            set(entry, "physicalB", bus.physicalChannelB);
            set(entry, "destinationA", bus.destinationChannelA);
            set(entry, "destinationB", bus.destinationChannelB);
            cydaw::base::Array<cydaw::base::Value> deviceChannels;
            for (auto channel = 0; channel < bus.channels; ++channel)
                deviceChannels.add(bus.deviceChannel(channel));
            set(entry, "deviceChannels", deviceChannels);
            set(entry, "format", cydaw::base::Text(std::string(cydaw::engine::layoutKey(bus.channels))));
            if (bus.direction == app::VirtualBusDirection::output)
                set(entry, "carriesMaster", bus.carriesMaster);
            // Its effects: the cards of its graph.
            cydaw::base::TextList effects;
            if (const auto* slot = const_cast<Studio&>(studio_).busGraph(bus.id))
                for (const auto& node : slot->graph().editorNodes())
                    if (!node.boundary)
                        effects.add(node.title.isNotEmpty() ? node.title : node.typeKey);
            set(entry, "effects", strings(effects));
            set(entry, "gainDb", bus.gainDb);
            set(entry, "muted", bus.muted);
            set(entry, "monitor", bus.monitor);
            set(entry, "exposeToSystem", bus.exposeToSystem);
            buses.add(entry);
        }
        return buses;
    }

    [[nodiscard]] cydaw::base::Value status() const
    {
        auto result = describeTracks();
        if (const auto opening = studio_.projectOpening(); opening.active) {
            auto state = object();
            set(state, "file", opening.file.getFullPathName());
            set(state, "progress", opening.progress);
            set(state, "doing", opening.doing);
            set(state, "reading", opening.reading);
            set(state, "seconds", opening.seconds);
            set(result, "opening", state);
        }
        set(result, "project", studio_.projectFile().getFullPathName());
        set(result, "dirty", studio_.isDirty());
        set(result, "tempo", engine_.tempo());
        set(result, "timeSignature", cydaw::base::Text(engine_.timeSignatureNumerator()) + "/"
                                         + cydaw::base::Text(engine_.timeSignatureDenominator()));
        set(result, "playing", engine_.isPlaying());
        set(result, "speakersSilenced", engine_.speakersSilenced());
        set(result, "position", engine_.position());
        set(result, "length", engine_.length());
        auto loop = object();
        set(loop, "start", engine_.loopStart());
        set(loop, "end", engine_.loopEnd());
        set(loop, "enabled", studio_.loopEnabled());
        set(result, "loop", loop);
        set(result, "editorMode", ui_.currentView());
        set(result, "buses", describeBuses());
        set(result, "defaultInputBus", idOf(engine_.defaultInputBusId()));
        set(result, "launchQuantization", static_cast<int>(engine_.launchQuantization()));
        set(result, "masterGainDb", engine_.masterGainDb());
        set(result, "masterMuted", engine_.isMasterMuted());
        set(result, "exporting", engine_.isMasterExporting());
        auto selected = -1;
        if (const auto current = ui_.selectedTrack()) {
            const auto all = studio_.tracks();
            for (std::size_t position = 0; position < all.size(); ++position)
                if (all[position] == *current)
                    selected = static_cast<int>(position);
        }
        set(result, "selectedTrack", selected);
        // What each track and the master put out now, in dB: is it playing,
        // does anything clip.
        const auto toDb = [](const float gain) {
            return gain > 1.0e-6f ? std::round(200.0 * std::log10(static_cast<double>(gain))) / 10.0 : -120.0;
        };
        const auto meterEntry = [&](const cydaw::base::Text& name, const MeterState& meter) {
            auto entry = object();
            set(entry, "name", name);
            set(entry, "peakDb", toDb(std::max(meter.peak[0], meter.peak[1])));
            set(entry, "rmsDb", toDb(std::max(meter.rms[0], meter.rms[1])));
            return entry;
        };
        cydaw::base::Array<cydaw::base::Value> meters;
        for (const auto& track : studio_.tracks())
            meters.add(meterEntry(studio_.trackName(track), studio_.trackMeter(track)));
        set(result, "meters", meters);
        set(result, "masterMeter", meterEntry("master", studio_.masterMeter()));
        // The latency compensation: the latest path into the master, in samples.
        set(result, "latencyCompensationSamples", engine_.mixLatencySamples());
        set(result, "language", ui::language());
        set(result, "translatedTexts", ui::translationCount());
        cydaw::base::TextList languages;
        for (const auto& language : app::Localization::availableLanguages())
            languages.add(language.code);
        set(result, "languages", strings(languages));
        return result;
    }

    // A track of the session as the commands name it.
    [[nodiscard]] RemoteTrack remoteOf(const TrackRef& track) const
    {
        if (!track.midi)
            return RemoteTrack { false, track.audioIndex, 0, track.audioIndex };
        const auto summaries = engine_.midiTrackSummaries();
        for (std::size_t position = 0; position < summaries.size(); ++position)
            if (summaries[position].id == track.midiId)
                return RemoteTrack { true, position, track.midiId, engine_.trackCount() + position };
        return RemoteTrack { true, 0, track.midiId, engine_.trackCount() };
    }

    // ---- Tracks by index (audio first, then MIDI), by name, or a bus --------------
    // "<name>@midi" / "<name>@audio": a hybrid track's clips of that kind
    // (the track itself, or its companion).
    [[nodiscard]] std::optional<RemoteTrack> resolveTrack(const cydaw::base::Value& spec) const
    {
        if (const auto named = spec.toString().trim(); spec.isString()
                                                       && (named.endsWithIgnoreCase("@midi") || named.endsWithIgnoreCase("@audio"))) {
            const auto owner = resolveTrack(named.upToLastOccurrenceOf("@", false, false).trim());
            if (!owner || owner->master || owner->bus)
                return std::nullopt;
            const auto part = studio_.partFor(owner->ref(), named.endsWithIgnoreCase("@midi"));
            return part ? std::optional<RemoteTrack>(remoteOf(*part)) : std::nullopt;
        }
        const auto summaries = engine_.midiTrackSummaries();
        const auto audioCount = engine_.trackCount();
        const auto byIndex = [&summaries, audioCount](const int index) -> std::optional<RemoteTrack> {
            if (index < 0)
                return std::nullopt;
            const auto channel = static_cast<std::size_t>(index);
            if (channel < audioCount)
                return RemoteTrack { false, channel, 0, channel };
            const auto position = channel - audioCount;
            if (position < summaries.size())
                return RemoteTrack { true, position, summaries[position].id, channel };
            return std::nullopt;
        };
        if (spec.isInt() || spec.isInt64() || spec.isDouble())
            return byIndex(static_cast<int>(spec));
        const auto name = spec.toString().trim();
        if (name.isEmpty())
            return std::nullopt;
        if (name.startsWith("track-id:")) {
            const auto digits = name.fromFirstOccurrenceOf(":", false, false).toStdString();
            const auto end = digits.data() + digits.size();
            std::uint64_t key{};
            const auto parsed = std::from_chars(digits.data(), end, key);
            if (parsed.ec != std::errc{} || parsed.ptr != end)
                return std::nullopt;
            const auto track = studio_.trackForKey(key);
            return track ? std::optional<RemoteTrack>(remoteOf(*track)) : std::nullopt;
        }
        // "master" is the master track (its devices); "bus:<name>" or
        // "bus:<id>" a bus, "bus:" alone the output one.
        if (name.equalsIgnoreCase("master")) {
            RemoteTrack master;
            master.master = true;
            return master;
        }
        if (name.startsWithIgnoreCase("bus:")) {
            const auto wanted = name.fromFirstOccurrenceOf(":", false, false).trim();
            for (const auto& bus : engine_.virtualBuses()) {
                const auto matches = wanted.isEmpty()
                                         ? bus.direction == app::VirtualBusDirection::output
                                         : bus.name.equalsIgnoreCase(wanted.toRawUTF8())
                                               || cydaw::base::Text(static_cast<std::int64_t>(bus.id)) == wanted;
                if (matches)
                    return RemoteTrack { false, 0, 0, 0, true, bus.id };
            }
            return std::nullopt;
        }
        if (name.containsOnly("0123456789"))
            return byIndex(name.getIntValue());
        std::optional<RemoteTrack> loose;
        auto looseMatches = 0;
        // By name: the tracks shown (a hybrid track's companion bears its
        // name, "<name>@midi" or "@audio" reaches it).
        for (std::size_t index = 0; index < audioCount; ++index) {
            if (studio_.isCompanion(TrackRef { false, index, 0 }))
                continue;
            const auto candidate = studio_.trackName(TrackRef { false, index, 0 });
            if (candidate.equalsIgnoreCase(name.toRawUTF8()))
                return RemoteTrack { false, index, 0, index };
            if (candidate.containsIgnoreCase(name)) {
                loose = RemoteTrack { false, index, 0, index };
                ++looseMatches;
            }
        }
        for (std::size_t position = 0; position < summaries.size(); ++position) {
            const auto channel = audioCount + position;
            if (studio_.isCompanion(TrackRef { true, 0, summaries[position].id }))
                continue;
            if (summaries[position].name.equalsIgnoreCase(name.toRawUTF8()))
                return RemoteTrack { true, position, summaries[position].id, channel };
            if (summaries[position].name.containsIgnoreCase(name)) {
                loose = RemoteTrack { true, position, summaries[position].id, channel };
                ++looseMatches;
            }
        }
        return looseMatches == 1 ? loose : std::nullopt;
    }

    // Fills `track` from the request, or returns the answer to give. Buses
    // pass only where the command says it takes them.
    cydaw::base::Value trackOrFail(std::optional<RemoteTrack>& track, const bool busAllowed = false) const
    {
        track = resolveTrack(request_.getProperty("track", cydaw::base::Value()));
        if (!track)
            return fail("no track matches \"" + text("track")
                        + "\"; status lists them by index and name, and"
                          " \"master\" or \"bus:<name>\" name a bus");
        if (track->bus && !busAllowed)
            return fail("\"" + text("track") + "\" is a bus; set_bus sets it, and the graph commands edit its graph");
        if (track->master && !busAllowed)
            return fail("the master is edited through its graph (insert_device, get_track_graph, list_parameters) and "
                        "set_master_gain");
        return {};
    }

    // ---- Graphs ------------------------------------------------------------------------
    // The graph a command edits. A track whose graph is edited is selected, as
    // CyDAW 1 put it in front of the editor; a bus nothing edited yet gets its
    // graph slot (the factory graph, as a project load gives it).
    [[nodiscard]] std::optional<GraphTarget> graphTarget(const RemoteTrack& track)
    {
        GraphTarget target;
        if (track.bus) {
            target.busId = track.busId;
            target.slot = studio_.busGraph(track.busId);
            if (target.slot != nullptr) {
                target.track = TrackRef::ofBus(track.busId);
                if (selectInspectedGraph_)
                    ui_.selectTrack(*target.track);
            }
        } else {
            target.track = track.ref();
            target.slot = studio_.graphFor(*target.track);
            if (target.slot != nullptr && selectInspectedGraph_)
                ui_.selectTrack(*target.track);
        }
        if (track.master && !track.bus && target.slot != nullptr)
            target.track = Studio::masterTrack();
        if (target.slot == nullptr)
            return std::nullopt;
        return target;
    }

    [[nodiscard]] cydaw::base::Value noGraph() const
    {
        return fail("\"" + text("track") + "\" has no graph");
    }

    // Publishes the edited graph to the engine. Structural edits notify the
    // studio, which publishes them itself; knob values do not, and a second
    // publication of the same shape only updates values.
    void commitGraph(const GraphTarget& target, const bool structural)
    {
        // The views' caches (taps, modulation targets) follow the revision.
        if (target.slot != nullptr)
            target.slot->touch();
        // A track's modulation graph: kept, never compiled for sound.
        if (target.slot != nullptr && target.slot->owner() == GraphSlot::Owner::modulation && target.track) {
            studio_.modulationGraphEdited(*target.track);
            return;
        }
        if (target.workshop) {
            // The device, then the track it is linked to, follow.
            studio_.commitWorkshop(structural);
            studio_.markDirty();
            return;
        }
        if (target.track)
            (void) studio_.publishGraph(*target.track, structural);
        else
            (void) engine_.setVirtualBusGraph(target.busId, target.graph().nativeDspGraph());
        studio_.markDirty();
    }

    // The graph, compactly: cards with their published knobs, and the cables
    // between them.
    // A track's outputs: where each goes ("master" or the track's name), at
    // what level.
    [[nodiscard]] cydaw::base::Value outputsSummary(const TrackRef& track) const
    {
        cydaw::base::Array<cydaw::base::Value> list;
        for (const auto& output : studio_.trackOutputs(track)) {
            auto entry = object();
            const auto to = studio_.trackForKey(output.destination);
            if (output.hardware != 0) {
                const auto bus = engine_.virtualBus(output.hardware);
                set(entry, "hardware", bus ? bus->name : cydaw::base::Text("(gone)"));
                set(entry, "hardwareId", idOf(output.hardware));
                if (output.hardwareAfterEffects)
                    set(entry, "hardwareAfterEffects", true);
            } else {
                set(entry, "destination", to ? studio_.trackName(*to) : cydaw::base::Text("master"));
            }
            set(entry, "gainDb", output.gainDb);
            if (output.instrumentBus != 0)
                set(entry, "instrumentBus", static_cast<int>(output.instrumentBus));
            if (to && output.input != 0)
                set(entry, "input", studio_.trackInputName(*to, output.input));
            if (output.preFader)
                set(entry, "preFader", true);
            list.add(entry);
        }
        return list;
    }

    // Its audio inputs beside the main one, by name.
    [[nodiscard]] cydaw::base::Value inputsSummary(const TrackRef& track) const
    {
        cydaw::base::TextList names;
        for (const auto& input : studio_.trackInputs(track))
            names.add(input.name);
        return strings(names);
    }

    // An input of `track` named by its name or its number (2 the first
    // beside the main one); 0 the main one, nothing when there is none.
    [[nodiscard]] std::optional<std::uint64_t> inputOf(const TrackRef& track, const cydaw::base::Value& value) const
    {
        if (value.isVoid() || value.toString().isEmpty() || value.toString().equalsIgnoreCase("main"))
            return 0;
        const auto inputs = studio_.trackInputs(track);
        for (const auto& input : inputs)
            if (input.name.equalsIgnoreCase(value.toString().toRawUTF8()))
                return input.node;
        if (value.isInt() || value.isInt64() || value.isDouble() || value.toString().containsOnly("0123456789")) {
            const auto number = static_cast<int>(value.toString().getIntValue());
            if (number == 1)
                return 0;
            if (number >= 2 && number - 2 < static_cast<int>(inputs.size()))
                return inputs[static_cast<std::size_t>(number - 2)].node;
        }
        return std::nullopt;
    }

    [[nodiscard]] cydaw::base::Value graphSummary(const GraphTarget& target) const
    {
        const auto state = target.graph().serialise();
        // The cards described once, found by id: described again for each
        // card, a graph of a thousand took seconds to answer.
        const auto cards = target.graph().editorNodes();
        std::unordered_map<std::uint64_t, const app::GraphDocument::EditorNode*> cardById;
        cardById.reserve(cards.size());
        for (const auto& card : cards)
            cardById.emplace(card.id, &card);
        cydaw::base::Array<cydaw::base::Value> nodes;
        if (const auto* list = state.getProperty("nodes", cydaw::base::Value()).getArray())
            for (const auto& node : *list) {
                auto entry = object();
                set(entry, "id", static_cast<int>(static_cast<std::int64_t>(node.getProperty("id", 0))));
                set(entry, "type", node.getProperty("type", cydaw::base::Value()).toString());
                set(entry, "title", node.getProperty("title", cydaw::base::Value()).toString());
                cydaw::base::Array<cydaw::base::Value> parameters;
                if (const auto* published
                    = node.getProperty("interface", cydaw::base::Value()).getProperty("parameters", cydaw::base::Value()).getArray())
                    for (const auto& parameter : *published) {
                        auto knob = object();
                        set(knob, "key", parameter.getProperty("key", cydaw::base::Value()).toString());
                        set(knob, "label", parameter.getProperty("label", cydaw::base::Value()).toString());
                        set(knob, "value", parameter.getProperty("value", cydaw::base::Value()));
                        parameters.add(knob);
                    }
                set(entry, "parameters", parameters);
                // A device made of a graph: open_device edits its inside.
                if (const auto module = target.graph().editorModuleOf(
                        static_cast<std::uint64_t>(static_cast<std::int64_t>(node.getProperty("id", 0)))))
                    set(entry, "graphDevice", true);
                // A designed interface: device_window opens it.
                if (const auto card = cardById.find(static_cast<std::uint64_t>(static_cast<std::int64_t>(node.getProperty("id", 0))));
                    card != cardById.end()) {
                    // The name its card shows, in the interface's language.
                    set(entry, "name", card->second->title);
                    if (card->second->hasInterface)
                        set(entry, "window", true);
                }
                nodes.add(entry);
            }
        cydaw::base::Array<cydaw::base::Value> connections;
        if (const auto* list = state.getProperty("connections", cydaw::base::Value()).getArray())
            for (const auto& connection : *list) {
                auto entry = object();
                set(entry, "source", static_cast<int>(connection.getProperty("source", 0)));
                set(entry, "destination", static_cast<int>(connection.getProperty("destination", 0)));
                set(entry, "kind", static_cast<int>(connection.getProperty("kind", 0)));
                set(entry, "sourcePort", connection.getProperty("sourcePort", 0));
                set(entry, "destinationPort", connection.getProperty("destinationPort", 0));
                if (connection.hasProperty("mode")) {
                    set(entry, "mode", static_cast<int>(connection.getProperty("mode", 0)) == 1 ? "modulate" : "set");
                    set(entry, "amount", connection.getProperty("amount", 0.5));
                }
                connections.add(entry);
            }
        auto result = object();
        set(result, "nodes", nodes);
        set(result, "connections", connections);
        // The cards switched off, as the engine is told: the node whose
        // output is replaced and the one whose input passes (0: silence).
        cydaw::base::Array<cydaw::base::Value> bypasses;
        for (const auto& bypass : target.graph().nativeDspGraph().bypasses) {
            cydaw::base::Array<cydaw::base::Value> pair;
            pair.add(static_cast<std::int64_t>(bypass.node));
            pair.add(static_cast<std::int64_t>(bypass.from));
            bypasses.add(pair);
        }
        set(result, "bypasses", bypasses);
        if (!target.track) {
            cydaw::base::TextList names;
            for (const auto& node : nodes)
                names.add(node.getProperty("type", cydaw::base::Value()).toString());
            set(result, "devices", strings(names));
        } else {
            set(result, "devices", strings(target.graph().deviceNames(32)));
        }
        if (const auto error = target.slot->lastCompileError(); error.isNotEmpty())
            set(result, "compileError", error);
        if (target.workshop) {
            cydaw::base::TextList trail;
            for (const auto& name : studio_.workshop().trail)
                trail.add(name);
            set(result, "workshopTrail", strings(trail));
        }
        return result;
    }

    // The published key of a knob on the last card of a type.
    [[nodiscard]] static cydaw::base::Text knobKey(const app::GraphDocument& graph, const cydaw::base::Text& typeKey,
                                              const cydaw::base::Text& suffix)
    {
        const auto id = graph.lastNodeIdOfType(typeKey);
        return id == 0 ? cydaw::base::Text() : "node." + cydaw::base::Text(static_cast<std::int64_t>(id)) + "." + suffix;
    }

    // The graph whose catalogue answers list_devices and describe_node_type:
    // the selected track's, else any, else a fresh one.
    [[nodiscard]] app::GraphDocument& catalogueGraph()
    {
        if (const auto selected = ui_.selectedTrack())
            if (auto* slot = studio_.graphFor(*selected))
                return slot->graph();
        for (const auto& track : studio_.tracks())
            if (auto* slot = studio_.graphFor(track))
                return slot->graph();
        for (auto& entry : studio_.busStates())
            if (entry.second.graph != nullptr)
                return entry.second.graph->graph();
        scratchGraph_ = std::make_unique<app::GraphDocument>();
        return *scratchGraph_;
    }

    // ---- MIDI and audio clips ------------------------------------------------------------
    [[nodiscard]] std::optional<Engine::MidiTrackInfo> midiInfo(const std::uint64_t id) const
    {
        for (const auto& info : engine_.midiTracks())
            if (info.id == id)
                return info;
        return std::nullopt;
    }

    [[nodiscard]] static std::optional<Engine::MidiClip> midiClipNamed(const Engine::MidiTrackInfo& info,
                                                                       const cydaw::base::Text& clipName)
    {
        if (info.clips.empty())
            return std::nullopt;
        if (clipName.isEmpty())
            return info.clips.front();
        for (const auto& clip : info.clips)
            if (clip.name.equalsIgnoreCase(clipName))
                return clip;
        return std::nullopt;
    }

    [[nodiscard]] cydaw::base::Value describeAudioClips(const std::size_t index) const
    {
        cydaw::base::Array<cydaw::base::Value> clips;
        if (const auto* list = engine_.audioClipsView(index))
            for (const auto& clip : *list) {
                auto entry = object();
                set(entry, "id", idOf(clip.id));
                set(entry, "name", clip.name);
                set(entry, "start", clip.startSeconds);
                set(entry, "duration", clip.durationSeconds);
                set(entry, "offset", clip.sourceOffsetSeconds);
                set(entry, "sourceLength", clip.sourceLengthSeconds);
                set(entry, "fadeIn", clip.fadeInSeconds);
                set(entry, "fadeOut", clip.fadeOutSeconds);
                set(entry, "looping", clip.looping);
                // (Its loop's, in its content: seconds from its left edge.)
                set(entry, "loopStart", clip.loopStartSeconds);
                set(entry, "loopEnd", clip.loopEndSeconds > clip.loopStartSeconds ? clip.loopEndSeconds : clip.durationSeconds);
                set(entry, "turn", app::clip_window::loopOf(clip).turn);
                set(entry, "sounds", static_cast<int>(clip.usesEventTimeline ? clip.events.size() : 1));
                set(entry, "sourceDuration", clip.sourceDurationSeconds);
                set(entry, "source", clip.sourceFile.getFullPathName());
                set(entry, "stretchMode", stretchModeName(clip.stretchMode));
                set(entry, "sourceTempo", clip.sourceTempoBpm);
                set(entry, "pitch", clip.pitchSemitones);
                set(entry, "takes", static_cast<int>(clip.takes.size()));
                set(entry, "activeTake", static_cast<int>(clip.activeTakeIndex));
                set(entry, "compPassages", static_cast<int>(clip.comp.size()));
                set(entry, "versions", static_cast<int>(clip.versions.size()));
                set(entry, "version", static_cast<int>(clip.version));
                clips.add(entry);
            }
        // The launcher's slots, by their scene.
        cydaw::base::Array<cydaw::base::Value> launcher;
        for (const auto& clip : engine_.launcherClips(index)) {
            auto entry = object();
            set(entry, "scene", clip.sceneIndex);
            set(entry, "name", clip.name);
            set(entry, "duration", clip.durationSeconds);
            set(entry, "offset", clip.sourceOffsetSeconds);
            set(entry, "looping", clip.looping);
            set(entry, "loopStart", clip.loopStartSeconds);
            set(entry, "loopEnd", clip.loopEndSeconds);
            set(entry, "source", clip.sourceFile.getFullPathName());
            set(entry, "events", static_cast<int>(clip.usesEventTimeline ? clip.events.size() : 1));
            set(entry, "usesEvents", clip.usesEventTimeline);
            auto points = 0;
            for (const auto& event : clip.events)
                points += static_cast<int>(event.stretchMarkers.size());
            set(entry, "stretchPoints", points);
            set(entry, "playStart", clip.playStartSeconds);
            set(entry, "playEnd", clip.playEndSeconds);
            // Its sounds: their ids (clip_lanes event), modes and own lanes.
            cydaw::base::Array<cydaw::base::Value> sounds;
            for (const auto& event : clip.events) {
                auto sound = object();
                set(sound, "id", idOf(event.id));
                set(sound, "name", event.name);
                set(sound, "start", event.startSeconds);
                set(sound, "duration", event.durationSeconds);
                set(sound, "stretchMode", stretchModeName(event.stretchMode));
                if (!event.lanes.empty())
                    set(sound, "lanes", lanesToVar(event.lanes));
                sounds.add(sound);
            }
            set(entry, "sounds", sounds);
            launcher.add(entry);
        }
        auto result = object();
        set(result, "clips", clips);
        set(result, "launcherClips", launcher);
        return result;
    }

    // The playing modes by name, and back (anything else: `fallback`).
    static cydaw::base::Text stretchModeName(const Engine::StretchMode mode)
    {
        static const char* const names[] = { "repitch", "tonal", "beats", "texture", "raw", "complex" };
        return names[std::clamp(static_cast<int>(mode), 0, Engine::stretchModeCount - 1)];
    }
    static Engine::StretchMode stretchModeNamed(const cydaw::base::Text& text, const Engine::StretchMode fallback)
    {
        const auto name = text.trim().toLowerCase();
        for (auto mode = 0; mode < Engine::stretchModeCount; ++mode)
            if (name == stretchModeName(static_cast<Engine::StretchMode>(mode)))
                return static_cast<Engine::StretchMode>(mode);
        return fallback;
    }
    // A lane's points given as [[time, value], ...], each with its shape after
    // its value when it is not straight (as describeShape numbers them), and
    // its bend.
    static std::vector<Engine::AutomationPoint> lanePoints(const cydaw::base::Value& given)
    {
        std::vector<Engine::AutomationPoint> points;
        std::uint64_t id = 1;
        if (const auto* list = given.getArray())
            for (const auto& pair : *list)
                if (const auto* values = pair.getArray(); values != nullptr && values->size() >= 2) {
                    points.push_back({ id++, static_cast<double>((*values)[0]), static_cast<float>(static_cast<double>((*values)[1])) });
                    if (values->size() >= 3)
                        points.back().curve = static_cast<Engine::AutomationCurve>(engine::clampedCurveShape(static_cast<int>((*values)[2])));
                    if (values->size() >= 4)
                        points.back().curveAmount = cydaw::base::limit(-1.0f, 1.0f, static_cast<float>(static_cast<double>((*values)[3])));
                }
        return points;
    }
    // Lanes as {name: [[seconds, value], ...]}.
    static cydaw::base::Value lanesToVar(const std::map<cydaw::base::Text, std::vector<Engine::AutomationPoint>>& lanes)
    {
        auto shown = object();
        for (const auto& [name, points] : lanes) {
            cydaw::base::Array<cydaw::base::Value> list;
            for (const auto& point : points) {
                cydaw::base::Array<cydaw::base::Value> given { point.timeSeconds, static_cast<double>(point.valueDb) };
                if (point.curve != Engine::AutomationCurve::linear) {
                    given.add(static_cast<int>(point.curve));
                    given.add(static_cast<double>(point.curveAmount));
                }
                list.add(given);
            }
            set(shown, name.toRawUTF8(), list);
        }
        return shown;
    }

    [[nodiscard]] cydaw::base::Value describeAutomation(const RemoteTrack& track) const
    {
        cydaw::base::Array<cydaw::base::Value> entries;
        for (const auto& point : studio_.automationPoints(track.ref())) {
            auto entry = object();
            set(entry, "id", idOf(point.id));
            set(entry, "time", point.timeSeconds);
            set(entry, "valueDb", point.valueDb);
            describeShape(entry, point);
            entries.add(entry);
        }
        auto result = object();
        set(result, "points", entries);
        return result;
    }

    // A point's shape when it has one: shape (0 straight, 1 bent, 2 a
    // B-spline's, 3 a Bezier one with one tangent, 4 with two, 5 a step: its
    // value held until the next), bend, and
    // handles [inTime, inValue, outTime, outValue].
    static void describeShape(cydaw::base::Value& entry, const Studio::AutomationPoint& point)
    {
        if (point.curve != Studio::AutomationCurve::linear) {
            set(entry, "shape", static_cast<int>(point.curve));
            set(entry, "bend", point.curveAmount);
        }
        if (point.handles != engine::CurveHandles {}) {
            cydaw::base::Array<cydaw::base::Value> handles;
            for (const auto value : { point.handles.inTime, point.handles.inValue, point.handles.outTime, point.handles.outValue })
                handles.add(static_cast<double>(value));
            set(entry, "handles", handles);
        }
    }

    // The shapes a request's points asked for, put on the points just added.
    void applyShapes(const TrackRef& ref, const cydaw::base::Text& lane, const std::vector<std::pair<std::uint64_t, cydaw::base::Value>>& shaped)
    {
        if (shaped.empty())
            return;
        auto points = studio_.lanePoints(ref, lane);
        for (auto& point : points)
            for (const auto& [id, spec] : shaped)
                if (point.id == id) {
                    if (spec.hasProperty("shape"))
                        point.curve = static_cast<Studio::AutomationCurve>(engine::clampedCurveShape(static_cast<int>(spec.getProperty("shape", 0))));
                    if (spec.hasProperty("bend"))
                        point.curveAmount = cydaw::base::limit(-1.0f, 1.0f, static_cast<float>(static_cast<double>(spec.getProperty("bend", 0.0))));
                    if (const auto* handles = spec.getProperty("handles", cydaw::base::Value()).getArray(); handles != nullptr && handles->size() >= 4)
                        point.handles = { static_cast<float>(static_cast<double>((*handles)[0])), static_cast<float>(static_cast<double>((*handles)[1])),
                                          static_cast<float>(static_cast<double>((*handles)[2])), static_cast<float>(static_cast<double>((*handles)[3])) };
                }
        studio_.setLanePoints(ref, lane, points);
    }

    [[nodiscard]] static bool asksShape(const cydaw::base::Value& point)
    {
        return point.hasProperty("shape") || point.hasProperty("handles") || point.hasProperty("bend");
    }

    // ---- The commands -------------------------------------------------------------------
    cydaw::base::Value onPing() const;
    cydaw::base::Value onOpenProject();
    cydaw::base::Value onSaveProject();
    cydaw::base::Value onMissingFiles();
    cydaw::base::Value onTemplates();
    cydaw::base::Value onTransport();
    cydaw::base::Value onSetTempo();
    cydaw::base::Value onSetLoop();
    cydaw::base::Value onSetMasterGain();
    cydaw::base::Value onAddMidiTrack();
    cydaw::base::Value onAddAudioTrack();
    cydaw::base::Value onSetTrack();
    cydaw::base::Value onNotes();
    cydaw::base::Value onListDevices();
    cydaw::base::Value onInsertDevice();
    cydaw::base::Value onParameters();
    cydaw::base::Value onSetView();
    cydaw::base::Value onSnapshot();
    cydaw::base::Value onExportMix();
    cydaw::base::Value onQuit();
    void waitForLaunch() const;
    cydaw::base::Value onImportProject();
    cydaw::base::Value onNewProject();
    cydaw::base::Value onRemoveTrack();
    cydaw::base::Value onGetTrackGraph();
    cydaw::base::Value onSoundMatching();
    cydaw::base::Value onProcessing();
    cydaw::base::Value onSampler();
    cydaw::base::Value onBanks();
    cydaw::base::Value onPresets();
    cydaw::base::Value onPrism();
    cydaw::base::Value onKick();
    cydaw::base::Value onExternalSynth();
    cydaw::base::Value onSynth();
    cydaw::base::Value onBatterie();
    cydaw::base::Value onGroove();
    cydaw::base::Value onLocations();
    cydaw::base::Value onSlotStop();
    cydaw::base::Value onMasterClip();
    cydaw::base::Value onRemoveDevice();
    cydaw::base::Value onGraphDevices();
    cydaw::base::Value onWorkshop();
    [[nodiscard]] cydaw::base::Value workshopStatus();
    // The graph a graph command edits: the workshop's device ("track":
    // "workshop" or "atelier"), a track's or a bus's. The answer to give
    // when there is none.
    cydaw::base::Value targetOrFail(std::optional<GraphTarget>& target);
    cydaw::base::Value onEditNotes();
    cydaw::base::Value onRemoveClip();
    cydaw::base::Value onAudioClips();
    cydaw::base::Value onClipLanes();
    cydaw::base::Value onAutomation();
    cydaw::base::Value onModulate();
    cydaw::base::Value onLaunchScene();
    cydaw::base::Value onVoiceLive();
    cydaw::base::Value onLaunchClip();
    cydaw::base::Value onArm();
    cydaw::base::Value onRecord();
    cydaw::base::Value onUndoRedo();
    cydaw::base::Value onMoveTrack();
    cydaw::base::Value onAddMidiClip();
    cydaw::base::Value onDescribeNodeType();
    cydaw::base::Value onModulator();
    cydaw::base::Value onContainer();
    cydaw::base::Value onNodes();
    cydaw::base::Value onGraphEdit();
    cydaw::base::Value onListPlugins();
    cydaw::base::Value onPlugins();
    cydaw::base::Value onEditAudioClip();
    cydaw::base::Value onListBuses();
    cydaw::base::Value onBuses();
    cydaw::base::Value onAudioSettings();
    cydaw::base::Value onImportMidi();
    cydaw::base::Value onExportMidi();
    cydaw::base::Value onSetLaunchQuantization();
    cydaw::base::Value onKeyLatency();
    cydaw::base::Value onTempoMap();
    cydaw::base::Value onRenderArrangement();
    cydaw::base::Value onBounceMidi();
    cydaw::base::Value onInstrumentChoices();
    cydaw::base::Value onRack();
    cydaw::base::Value onInstrumentExportCheck();
    cydaw::base::Value onTrackModulation();
    cydaw::base::Value onCabImpulse();
    cydaw::base::Value onSidechain();
    cydaw::base::Value onEffectChainCheck();
    cydaw::base::Value onRenderSoundModel();
    cydaw::base::Value onTrackInput();
    cydaw::base::Value onRouting();
    cydaw::base::Value onPluginValueList();
    cydaw::base::Value onValueList();
    cydaw::base::Value onUiSpots();
    cydaw::base::Value onLayout();
    cydaw::base::Value onSamples();

    Studio& studio_;
    Engine& engine_;
    RemoteUi& ui_;
    const cydaw::base::Value& request_;
    const cydaw::base::Text command_;
    const bool selectInspectedGraph_;
    std::unique_ptr<app::GraphDocument> scratchGraph_;
};

base::Value describeRender(const app::ArrangementRender& job)
{
    using State = app::ArrangementRender::State;
    const auto state = job.state.load();
    auto result = object();
    if (job.jobId.isNotEmpty())
        set(result, "jobId", job.jobId);
    set(result, "state", state == State::completed ? "completed" : state == State::failed ? "failed"
        : state == State::cancelled ? "cancelled" : state == State::cancelling ? "cancelling"
        : state == State::publishing ? "publishing" : state == State::queued ? "queued" : "running");
    set(result, "progress", job.progress.load());
    set(result, "path", job.destination.getFullPathName());
    set(result, "stems", job.stems);
    if (job.sourceJobId.isNotEmpty())
        set(result, "sourceJobId", job.sourceJobId);
    base::Array<base::Value> ranges;
    for (const auto& span : job.ranges) {
        auto range = object();
        set(range, "from", span.from);
        set(range, "to", span.to);
        ranges.add(range);
    }
    set(result, "ranges", ranges);
    if (state == State::failed)
        set(result, "error", job.error);
    if (state == State::completed) {
        set(result, "format", job.format.toUpperCase());
        set(result, "sampleRate", job.rate);
        set(result, "bitsPerSample", job.bits);
        set(result, "frames", job.frames);
        set(result, "durationSeconds", static_cast<double>(job.frames) / job.rate);
        base::Array<base::Value> files;
        for (const auto& output : job.outputs) {
            auto file = object();
            set(file, "path", output.file.getFullPathName());
            set(file, "channels", output.channels);
            files.add(file);
        }
        set(result, "files", files);
        if (job.analyze) {
            set(result, "integratedLufs", job.integratedLufs);
            set(result, "truePeakDbtp", job.truePeakDbtp);
            if (job.hasCorrelation)
                set(result, "stereoCorrelation", job.correlation);
        }
    }
    return result;
}

bool numeric(const base::Value& value)
{
    return (value.isDouble() || value.isInt() || value.isInt64()) && std::isfinite(static_cast<double>(value));
}

cydaw::base::Value Commands::run()
{
    const auto& command = command_;
    if (command == "ping")
        return onPing();
    if (command == "status")
        return ok(status());
    if (command == "render_status" || command == "cancel_render") {
        const auto id = text("jobId").trim();
        if (id.isEmpty() && (command == "cancel_render" || text("path").trim().isEmpty()))
            return fail("Provide jobId, or the exact destination path for render_status");
        const auto job = studio_.renderJob(id, id.isEmpty() ? fileFor(text("path")) : base::File {});
        if (!job)
            return fail("Unknown render. Check the instance, jobId or destination and verify the file before retrying");
        if (command == "cancel_render")
            job->cancel();
        return ok(describeRender(*job));
    }
    if (command == "key_latency")
        return onKeyLatency();
    // While a project opens, the session is not whole: only looking at it.
    if (studio_.openingProject() && command != "snapshot" && command != "quit" && command != "ui_input")
        return fail("a project is opening; try again once it is open (status: opening)");
    if (command == "open_project")
        return onOpenProject();
    if (command == "save_project" || command == "save_project_copy")
        return onSaveProject();
    if (command == "missing_files")
        return onMissingFiles();
    if (command == "arrangement_edit" || command == "question") {
        const auto answer = command == "question" ? ui_.question(request_) : ui_.arrangement(request_);
        if (answer.isString())
            return fail(answer.toString());
        return answer.isVoid() ? fail("this interface answers no " + command) : ok(answer);
    }
    if (command == "list_templates" || command == "load_template")
        return onTemplates();
    if (command == "transport")
        return onTransport();
    if (command == "set_tempo")
        return onSetTempo();
    if (command == "tempo_map")
        return onTempoMap();
    if (command == "render_arrangement" || command == "collect_media")
        return onRenderArrangement();
    if (command == "play_midi_note") {
        const auto note = static_cast<int>(number("note", -1));
        if (note < 0 || note > 127)
            return fail("A MIDI note must be between 0 and 127");
        engine_.computerKeyboardNote(note, static_cast<float>(std::clamp(number("velocity", 0.8), 0.01, 1.0)), flag("on", true));
        return ok(object());
    }
    if (command == "set_loop")
        return onSetLoop();
    if (command == "set_master_gain")
        return onSetMasterGain();
    if (command == "bounce_midi" || command == "return_to_midi" || command == "freeze_midi")
        return onBounceMidi();
    if (command == "add_midi_track")
        return onAddMidiTrack();
    if (command == "add_audio_track")
        return onAddAudioTrack();
    if (command == "add_bus_track") {
        // A bus: a track without clips that others are routed into.
        const auto track = studio_.addBusTrack(text("name"));
        if (!track)
            return fail("the bus could not be made");
        ui_.selectTrack(*track);
        auto result = object();
        set(result, "index", static_cast<int>(track->audioIndex));
        set(result, "name", studio_.trackName(*track));
        return ok(result);
    }
    if (command == "show_dialog") {
        // {name: "audio" | "soundcard" | "companion" | "sampler"}: a settings window opened, to
        // look at (sampler: the selected track's zone editor).
        const auto name = text("name");
        if (!ui_.showDialog(name))
            return fail("no dialog \"" + name + "\": audio, soundcard, companion, locations, banks, semantic, sampler, prism, kick "
                        "(the last three: the selected track's)");
        return ok(object());
    }
    if (command == "recreate_sound" || command == "sound_matching" || command == "load_sound_model"
        || command == "companion_info" || command == "readable_patch" || command == "match_synth"
        || command == "companion_install")
        return onSoundMatching();
    if (command == "factory_instruments" || command == "add_factory_instrument" || command == "new_sampler"
        || command == "load_sampler" || command == "sampler_map" || command == "sampler_status"
        || command == "sampler_file" || command == "sampler_controls")
        return onSampler();
    if (command == "banks")
        return onBanks();
    if (command == "presets")
        return onPresets();
    if (command == "prism")
        return onPrism();
    if (command == "kick")
        return onKick();
    if (command == "external_synth")
        return onExternalSynth();
    if (command == "synth")
        return onSynth();
    if (command == "batterie")
        return onBatterie();
    if (command == "instrument_choices")
        return onInstrumentChoices();
    if (command == "rack")
        return onRack();
    if (command == "groove")
        return onGroove();
    if (command == "locations")
        return onLocations();
    if (command == "instrument_export_check")
        return onInstrumentExportCheck();
    if (command == "track_modulation")
        return onTrackModulation();
    if (command == "cab_impulse")
        return onCabImpulse();
    if (command == "sidechain")
        return onSidechain();
    if (command == "effect_chain_check")
        return onEffectChainCheck();
    if (command == "render_sound_model")
        return onRenderSoundModel();
    if (command == "add_track_input" || command == "remove_track_input")
        return onTrackInput();
    if (command == "routing")
        return onRouting();
    if (command == "set_track")
        return onSetTrack();
    if (command == "add_notes" || command == "list_notes" || command == "clear_notes" || command == "add_midi_clips")
        return onNotes();
    if (command == "list_devices")
        return onListDevices();
    if (command == "insert_device")
        return onInsertDevice();
    if (command == "list_parameters" || command == "set_parameter")
        return onParameters();
    if (command == "set_view")
        return onSetView();
    if (command == "set_language") {
        // The interface and the engine's texts together, as the menu does.
        const auto code = text("code").trim();
        if (code.isEmpty() || !app::Localization::instance().setLanguage(code))
            return fail("no language \"" + code + "\"; status lists them");
        ui::setLanguage(code);
        studio_.refreshTranslations();
        return ok(status());
    }
    if (command == "value_list" && has("plugin"))
        return onPluginValueList();
    if (command == "value_list")
        return onValueList();
    if (command == "modulator")
        return onModulator();
    if (command == "container")
        return onContainer();
    if (command == "ui_spots")
        return onUiSpots();
    if (command == "device_window") {
        // {track ("master" too), nodeId (0: the track's whole graph), open}
        std::optional<GraphTarget> target;
        if (auto error = targetOrFail(target); !error.isVoid())
            return error;
        if (!target->track)
            return fail("a device window belongs to a track's device");
        if (!ui_.showDeviceWindow(*target->track, static_cast<std::uint64_t>(number("nodeId", 0.0)), flag("open", true)))
            return fail("this interface shows no device windows");
        return ok(graphSummary(*target));
    }
    if (command == "layout")
        return onLayout();
    if (command == "ui_input") {
        if (const auto error = ui_.injectInput(request_.getProperty("events", cydaw::base::Value())); error.isNotEmpty())
            return fail(error);
        return ok(status());
    }
    if (command == "frame_times")
        return ok(ui_.frameTimes());
    if (command == "snapshot")
        return onSnapshot();
    if (command == "export_mix")
        return onExportMix();
    if (command == "quit")
        return onQuit();
    if (command == "import_project")
        return onImportProject();
    if (command == "new_project")
        return onNewProject();
    if (command == "remove_track")
        return onRemoveTrack();
    if (command == "get_track_graph")
        return onGetTrackGraph();
    if (command == "remove_device")
        return onRemoveDevice();
    if (command == "create_device" || command == "list_my_devices" || command == "insert_my_device")
        return onGraphDevices();
    if (command == "workshop")
        return onWorkshop();
    if (command == "update_notes" || command == "remove_notes" || command == "set_midi_clip")
        return onEditNotes();
    if (command == "remove_clip")
        return onRemoveClip();
    if (command == "list_audio_clips" || command == "add_audio_clip" || command == "move_audio_clip"
        || command == "duplicate_audio_clip")
        return onAudioClips();
    if (command == "clip_lanes")
        return onClipLanes();
    if (command == "list_automation" || command == "add_automation" || command == "clear_automation")
        return onAutomation();
    if (command == "modulate" || command == "remove_modulation")
        return onModulate();
    if (command == "launch_scene" || command == "stop_launcher")
        return onLaunchScene();
    if (command == "voice_live")
        return onVoiceLive();
    if (command == "slot_stop")
        return onSlotStop();
    if (command == "manual" || command == "help") {
        const auto answer = ui_.manual(request_);
        return answer.isObject() ? ok(answer) : fail(answer.isString() ? answer.toString() : cydaw::base::Text("no manual interface"));
    }
    if (command == "processing")
        return onProcessing();
    if (command == "jsfx" || command == "dj" || command == "foundry" || command == "cinema" || command == "transport_sync"
        || command == "controllers") {
        // Their own actions ({"action": ...}); app_mode shows them.
        const auto answer = command == "jsfx" ? ui_.jsfx(request_) : command == "cinema" ? ui_.cinema(request_) : command == "transport_sync" ? ui_.transportSync(request_) : command == "controllers" ? ui_.controllers(request_) : command == "dj" ? ui_.dj(request_) : ui_.foundry(request_);
        if (!answer.isObject())
            return fail(answer.isString() ? answer.toString() : cydaw::base::Text("no interface"));
        return ok(answer);
    }
    if (command == "app_mode") {
        const auto mode = ui_.appMode(text("mode").trim().toLowerCase());
        if (mode.isEmpty())
            return fail("mode: studio, dj, foundry, cinema or workshop");
        auto result = object();
        set(result, "mode", mode);
        return ok(result);
    }
    if (command == "theme") {
        const auto answer = ui_.themes(request_);
        if (!answer.isObject())
            return fail(answer.isString() ? answer.toString() : cydaw::base::Text("no interface"));
        return ok(answer);
    }
    if (command == "computer_keyboard" || command == "midi_inputs") {
        const auto answer = ui_.midiInputs(command, request_);
        if (!answer.isObject())
            return fail(answer.isString() ? answer.toString() : cydaw::base::Text("no interface"));
        return ok(answer);
    }
    if (command == "master_clip")
        return onMasterClip();
    if (command == "launch_clip" || command == "stop_track")
        return onLaunchClip();
    if (command == "arm")
        return onArm();
    if (command == "record")
        return onRecord();
    if (command == "undo" || command == "redo")
        return onUndoRedo();
    if (command == "move_track")
        return onMoveTrack();
    if (command == "add_midi_clip")
        return onAddMidiClip();
    if (command == "describe_node_type")
        return onDescribeNodeType();
    if (command == "describe_node" || command == "add_node" || command == "connect" || command == "disconnect"
        || command == "set_node" || command == "set_node_parameter" || command == "expose_parameter"
        || command == "add_comment" || command == "remove_comment" || command == "move_device")
        return onNodes();
    if (command == "graph_edit")
        return onGraphEdit();
    if (command == "list_plugins")
        return onListPlugins();
    if (command == "add_plugin" || command == "remove_plugin" || command == "move_plugin" || command == "instrument_returns"
        || command == "instrument_ports"
        || command == "list_plugin_programs" || command == "select_plugin_program"
        || command == "list_plugin_parameters" || command == "set_plugin_parameter" || command == "show_plugin_editor")
        return onPlugins();
    if (command == "set_audio_clip" || command == "stretch_audio_clip" || command == "split_audio_clip"
        || command == "crossfade_audio_clip" || command == "set_audio_clip_bounds" || command == "range_edit"
        || command == "edit_audio" || command == "copy_audio" || command == "audio_clip_history" || command == "audio_takes"
        || command == "audio_events")
        return onEditAudioClip();
    if (command == "list_buses")
        return onListBuses();
    if (command == "add_bus" || command == "set_bus" || command == "remove_bus")
        return onBuses();
    if (command == "audio_settings" || command == "set_audio_device" || command == "device_channels")
        return onAudioSettings();
    if (command == "import_midi")
        return onImportMidi();
    if (command == "export_midi")
        return onExportMidi();
    if (command == "set_launch_quantization")
        return onSetLaunchQuantization();
    if (command == "samples_status" || command == "sample_folders" || command == "scan_samples"
        || command == "search_samples" || command == "classify_samples" || command == "set_sample"
        || command == "sample_cache" || command == "select_sample" || command == "preview_sample"
        || command == "ai_models" || command == "semantic_index" || command == "browse_samples"
        || command == "library_window" || command == "library_perf")
        return onSamples();
    return fail("unknown command \"" + command + "\"");
}

cydaw::base::Value Commands::onKeyLatency()
{
    namespace probe = app::key_latency;
    if (!probe::enabled) return fail("Start the isolated diagnostic session with CYDAW_KEY_LATENCY_PROBE=1");
    // Opt-in diagnostic: occupy the application dispatcher, never the audio thread.
    if(const auto stall=std::clamp(int(number("stallMs",0)),0,500);stall>0)
        cydaw::base::Thread::sleep(stall);
    if (flag("arm", false)) probe::arm(static_cast<int>(number("virtualKey", 65)));
    auto result = object();
    set(result, "nowNs", static_cast<std::int64_t>(probe::now()));
    set(result, "windowNs", static_cast<std::int64_t>(probe::windowNs.load()));
    set(result, "queuedNs", static_cast<std::int64_t>(probe::queuedNs.load()));
    set(result, "collectedNs", static_cast<std::int64_t>(probe::collectedNs.load()));
    set(result, "outputNs", static_cast<std::int64_t>(probe::outputNs.load()));
    set(result, "midiFrame", probe::offset.load());
    set(result, "signalFrame", probe::firstSignalFrame.load());
    set(result, "note", probe::note.load());
    set(result, "preSignalPeak", static_cast<double>(probe::preSignalPeak.load()));
    set(result, "armed", probe::armed.load());
    return ok(result);
}

cydaw::base::Value Commands::onTempoMap()
{
    if (const auto points = request_.getProperty("points"); points.isArray()) {
        std::vector<Engine::TempoPoint> changes;
        for (const auto& point : *points.getArray())
            changes.push_back({ numberOf(point, "beat", -1), numberOf(point, "bpm", engine_.tempo()),
                                static_cast<int>(numberOf(point, "numerator", engine_.timeSignatureNumerator())),
                                static_cast<int>(numberOf(point, "denominator", engine_.timeSignatureDenominator())) });
        engine_.setTempoChanges(std::move(changes));
        studio_.markDirty();
    }
    if (has("anchorSeconds")) {
        if (!engine_.anchorTempoBeat(number("beat", -1), number("anchorSeconds", -1)))
            return fail("The requested grid anchor is invalid or requires an out-of-range tempo");
        studio_.markDirty();
    }
    auto result = object();
    const auto beat = has("seconds") ? engine_.beatAtTime(number("seconds", 0)) : number("beat", 0);
    const auto measure = engine_.tempoMap().measureAt(beat);
    set(result, "beat", beat);
    set(result, "seconds", engine_.timeAtBeat(beat));
    set(result, "bar", measure.number);
    set(result, "numerator", measure.numerator);
    set(result, "denominator", measure.denominator);
    set(result, "bpm", engine_.tempoMap().atBeat(beat).bpm);
    return ok(result);
}

cydaw::base::Value Commands::onRenderArrangement()
{
    const auto& command = command_;
    if (!has("path") || text("path").trim().isEmpty())
        return fail("A destination path is required");
    const auto path = fileFor(text("path"));
    if (command == "collect_media") {
        const auto result = studio_.collectSessionMedia(path);
        return result.failed() ? fail(result.getErrorMessage()) : ok(object());
    }
    std::optional<TrackRef> only;
    if (has("track")) {
        const auto track = resolveTrack(request_.getProperty("track"));
        if (!track || track->master || track->bus)
            return fail("The render track was not found");
        only = track->ref();
    }
    auto job = std::make_shared<app::ArrangementRender>();
    job->destination = path;
    job->stems = flag("stems", false);
    job->analyze = flag("analyze", false);
    job->exclusive = flag("async", false);
    job->rate = static_cast<int>(number("sampleRate", job->rate));
    job->bits = static_cast<int>(number("bitsPerSample", job->bits));
    // (A single file: its extension says it.)
    if (job->stems && has("format"))
        job->format = text("format").trim().toLowerCase();
    if (has("sourceJobId")) {
        job->sourceJobId = text("sourceJobId").trim();
        if (job->sourceJobId.isEmpty() || !has("ranges"))
            return fail("To extract an existing master, supply sourceJobId and ranges");
    }
    if (has("ranges")) {
        const auto* ranges = request_["ranges"].getArray();
        if (has("from") || has("to") || !ranges || ranges->isEmpty() || ranges->size() > 64)
            return fail("Use either from/to or ranges with 1 to 64 ordered {from,to} pairs in seconds");
        for (const auto& span : *ranges) {
            if (!numeric(span["from"]) || !numeric(span["to"]))
                return fail("Each range requires numeric from and to in seconds");
            job->ranges.push_back({ numberOf(span, "from", 0), numberOf(span, "to", 0) });
        }
    } else {
        if ((has("from") && !numeric(request_["from"])) || (has("to") && !numeric(request_["to"])))
            return fail("from and to must be numbers in seconds");
        job->ranges.push_back({ number("from", 0), number("to", engine_.length()) });
    }
    const auto result = studio_.renderArrangement(job, only, flag("async", false));
    return result.failed() ? fail(result.getErrorMessage()) : ok(describeRender(*job));
}

cydaw::base::Value Commands::onBounceMidi()
{
    const auto& command = command_;
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    if (command == "return_to_midi") {
        if (const auto source = studio_.returnToMidi(track->ref())) {
            ui_.selectTrack(*source);
            return ok(status());
        }
        return fail("this audio track has no MIDI bounce source");
    }
    const auto result = command == "freeze_midi" ? studio_.freezeMidiTrack(track->ref(), number("tail", 4.0), flag("background", false))
        : studio_.bounceMidiTrack(track->ref(), flag("preFader", false), number("tail", 4.0));
    return result.wasOk() ? ok(status()) : fail(result.getErrorMessage());
}

cydaw::base::Value Commands::onInstrumentChoices()
{
    // What a pad, a layer or a Replacer can play: CyDAW's instruments
    // (catalogue keys), the factory's ("factory:<key>", with their
    // category, and whether their samples are still to download).
    cydaw::base::Array<cydaw::base::Value> listed;
    for (const auto& choice : studio_.instrumentChoices()) {
        auto entry = object();
        set(entry, "key", choice.key);
        set(entry, "name", choice.name);
        set(entry, "category", choice.category);
        set(entry, "missing", choice.missing);
        listed.add(entry);
    }
    auto result = object();
    set(result, "instruments", listed);
    return ok(result);
}

cydaw::base::Value Commands::onRack()
{
    // {track, action: "list" | "add" | "instrument" | "mix" | "sample" | "remove" | "open" | "close", note, pad,
    // instrument, file, name, playAs, gainDb, pan, mute, solo, choke, keyLow, keyHigh, velocityLow,
    // velocityHigh}: an instrument container's pads (Drum Machine) or layers (Instrument Layer,
    // Selector: by "pad", their place; "add" makes the next). An instrument is a catalogue key or
    // "factory:<key>". Answers them all, the container's kind and the layer a selector plays.
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    const auto ref = track->ref();
    if (!ref.midi)
        return fail("a rack is an instrument track's");
    const auto action = text("action").isNotEmpty() ? text("action") : cydaw::base::Text("list");
    const auto note = static_cast<int>(number("note", 36.0));
    std::optional<std::size_t> pad;
    if (has("pad"))
        pad = static_cast<std::size_t>(number("pad", 0.0));
    else
        pad = studio_.rackPadOfNote(ref, note);
    cydaw::base::Text error;
    if (action == "add") {
        if (!studio_.addRackPad(ref, note, text("instrument"), error))
            return fail(error);
    } else if (action == "instrument") {
        if (!pad || !studio_.setRackPadInstrument(ref, *pad, text("instrument"), error))
            return fail(error.isNotEmpty() ? error : cydaw::base::Text("no pad there"));
    } else if (action == "sample") {
        if (!studio_.loadRackPadSample(ref, note, fileFor(text("file")), error))
            return fail(error);
    } else if (action == "remove") {
        if (!pad || !studio_.removeRackPad(ref, *pad))
            return fail("no pad there");
    } else if (action == "mix") {
        const auto* current = pad ? studio_.rackPad(ref, *pad) : nullptr;
        if (current == nullptr)
            return fail("no pad there");
        auto mix = Studio::mixOf(*current);
        if (has("newNote"))
            mix.note = static_cast<int>(number("newNote", mix.note));
        if (has("name"))
            mix.name = text("name");
        if (has("playAs"))
            mix.playAs = static_cast<int>(number("playAs", mix.playAs));
        if (has("gainDb"))
            mix.gainDb = static_cast<float>(number("gainDb", mix.gainDb));
        if (has("pan"))
            mix.pan = static_cast<float>(number("pan", mix.pan));
        if (has("mute"))
            mix.muted = flag("mute", mix.muted);
        if (has("solo"))
            mix.solo = flag("solo", mix.solo);
        if (has("choke"))
            mix.choke = static_cast<int>(number("choke", mix.choke));
        if (has("keyLow"))
            mix.keyLow = static_cast<int>(number("keyLow", mix.keyLow));
        if (has("keyHigh"))
            mix.keyHigh = static_cast<int>(number("keyHigh", mix.keyHigh));
        if (has("velocityLow"))
            mix.velocityLow = static_cast<int>(number("velocityLow", mix.velocityLow));
        if (has("velocityHigh"))
            mix.velocityHigh = static_cast<int>(number("velocityHigh", mix.velocityHigh));
        (void) studio_.setRackPadMix(ref, *pad, mix);
    } else if (action == "open") {
        if (!pad || studio_.rackPad(ref, *pad) == nullptr)
            return fail("no pad there");
        ui_.selectTrack(ref);
        ui_.openRackPad(std::make_pair(ref.owner(), static_cast<int>(*pad)));
    } else if (action == "close") {
        ui_.openRackPad(std::nullopt);
    } else if (action != "list") {
        return fail("action is list, add, instrument, mix, sample, remove, open or close");
    }
    auto result = object();
    set(result, "rack", studio_.isRack(ref));
    set(result, "kind", cydaw::base::Text(engine::instrument_container::name(studio_.containerKind(ref))));
    set(result, "padsKind", studio_.padsKindName(ref));
    set(result, "selected", studio_.selectedLayer(ref));
    cydaw::base::Array<cydaw::base::Value> pads;
    for (std::size_t index = 0; index < studio_.rackPadCount(ref); ++index) {
        const auto* item = studio_.rackPad(ref, index);
        auto entry = object();
        set(entry, "pad", static_cast<int>(index));
        set(entry, "note", item->note);
        set(entry, "name", item->name);
        set(entry, "playAs", item->playAs);
        set(entry, "gainDb", item->gainDb);
        set(entry, "pan", item->pan);
        set(entry, "mute", item->muted);
        set(entry, "solo", item->solo);
        set(entry, "choke", item->choke);
        set(entry, "keyLow", item->keyLow);
        set(entry, "keyHigh", item->keyHigh);
        set(entry, "velocityLow", item->velocityLow);
        set(entry, "velocityHigh", item->velocityHigh);
        cydaw::base::Array<cydaw::base::Value> devices;
        cydaw::base::Array<cydaw::base::Value> cards;
        for (const auto& node : item->graph->graph().editorNodes())
            if (!node.boundary) {
                devices.add(node.typeKey);
                auto card = object();
                set(card, "id", static_cast<std::int64_t>(node.id));
                set(card, "type", node.typeKey);
                cards.add(card);
            }
        set(entry, "devices", devices);
        set(entry, "cards", cards);
        set(entry, "peak", studio_.rackPadPeak(ref, index));
        pads.add(cydaw::base::Value(entry));
    }
    set(result, "pads", pads);
    return ok(result);
}

cydaw::base::Value Commands::onInstrumentExportCheck()
{
    // {track, note, velocity, seconds}: the instrument as an exported
    // plug-in gets it — the state written into its project, restored as
    // its setStateInformation restores it (the plan, then the model and
    // the table from the graph), a note played offline by its renderer.
    // No device, no sound, no build.
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    const auto* slot = studio_.graphFor(track->ref());
    if (slot == nullptr)
        return fail("that track has no graph");
    const auto state = slot->graph().createVst3RuntimeState();
    // "stateOut": the state itself, for a host to hand to the plug-in.
    if (has("stateOut") && !fileFor(text("stateOut")).replaceWithText(cydaw::base::JSON::toString(state, true)))
        return fail("cannot write " + text("stateOut"));
    cydaw::base::Text error;
    // As the plug-in's setStateInformation: the chain after the voices
    // first (it stops there when that does not restore or compile).
    const auto native = app::restoreNativeDspGraphState(state.getProperty("native", {}), error);
    if (!native)
        return fail("the exported chain does not restore: " + error);
    {
        app::NativeDspRuntime chain;
        chain.prepare(48'000.0, 512, 2);
        if (const auto compiled = chain.setGraph(*native); compiled.failed())
            return fail("the exported chain does not compile: " + compiled.getErrorMessage());
    }
    auto plan = app::restorePolySynthGraphPlan(state.getProperty("polySynth", {}), error);
    if (!plan)
        return fail("the exported plan does not restore: " + error);
    app::attachVoiceAssets(*plan, state.getProperty("editor", {}));
    // A sampler's samples are decoded in the background: the plug-in
    // waits for them as it restores, so does this.
    const auto samplesReady = plan->sampler == nullptr
                              || app::SampleStore::instance().waitUntilReady(*plan->sampler, 60'000);
    constexpr auto rate = 48'000.0;
    constexpr auto block = 512;
    const auto samples = static_cast<int>(cydaw::base::limit(0.05, 30.0, number("seconds", 1.0)) * rate);
    app::GraphPolySynthRenderer renderer;
    renderer.prepare(rate);
    renderer.setPlan(*plan);
    cydaw::audio::SampleBuffer<float> audio(2, samples);
    audio.clear();
    cydaw::audio::SampleBuffer<float> scratch(2, block);
    // "notes": [[note, velocity, seconds, length], ...] played at their
    // times (let go after `length` seconds when given); else the one note
    // at the start. "controllers": [[number, value, seconds], ...].
    struct Hit {
        int note {};
        float velocity {};
        int at {};
        int off { -1 };
    };
    std::vector<Hit> hits;
    if (const auto* list = request_.getProperty("notes", {}).getArray())
        for (const auto& item : *list)
            if (const auto* fields = item.getArray(); fields != nullptr && fields->size() >= 3) {
                Hit hit { cydaw::base::limit(0, 127, static_cast<int>((*fields)[0])),
                          static_cast<float>(cydaw::base::limit(0.0, 1.0, static_cast<double>((*fields)[1]))),
                          static_cast<int>(cydaw::base::maximum(0.0, static_cast<double>((*fields)[2])) * rate) };
                if (fields->size() >= 4)
                    hit.off = hit.at + static_cast<int>(cydaw::base::maximum(0.0, static_cast<double>((*fields)[3])) * rate);
                hits.push_back(hit);
            }
    if (hits.empty())
        hits.push_back({ cydaw::base::limit(0, 127, static_cast<int>(number("note", 69.0))), static_cast<float>(number("velocity", 0.8)), 0 });
    std::vector<std::array<int, 3>> moves;
    if (const auto* list = request_.getProperty("controllers", {}).getArray())
        for (const auto& item : *list)
            if (const auto* fields = item.getArray(); fields != nullptr && fields->size() >= 3)
                moves.push_back({ cydaw::base::limit(0, 127, static_cast<int>((*fields)[0])), cydaw::base::limit(0, 127, static_cast<int>((*fields)[1])),
                                  static_cast<int>(cydaw::base::maximum(0.0, static_cast<double>((*fields)[2])) * rate) });
    // Faster than real time: a lane waits for frames still on the disk.
    const cydaw::base::ScopedValueSetter<bool> mayWait(engine::samplerMayWait, true);
    for (auto start = 0; start < samples; start += block) {
        const auto count = std::min(block, samples - start);
        cydaw::midi::EventBuffer midi;
        for (const auto& [controller, value, at] : moves)
            if (at >= start && at < start + count)
                midi.addEvent(cydaw::midi::Message::controllerEvent(1, controller, value), at - start);
        for (const auto& hit : hits) {
            if (hit.at >= start && hit.at < start + count)
                midi.addEvent(cydaw::midi::Message::noteOn(1, hit.note, hit.velocity), hit.at - start);
            if (hit.off >= start && hit.off < start + count)
                midi.addEvent(cydaw::midi::Message::noteOff(1, hit.note), hit.off - start);
        }
        scratch.clear();
        renderer.render(scratch, midi, 0, count);
        for (auto channel = 0; channel < 2; ++channel)
            audio.copyFrom(channel, start, scratch, channel, 0, count);
    }
    const auto settle = std::min(samples / 4, static_cast<int>(rate * 0.1));
    auto result = object();
    set(result, "waveform", static_cast<int>(plan->waveform));
    set(result, "soundModel", plan->soundModel != nullptr);
    if (plan->soundModel != nullptr)
        set(result, "description", app::describeSoundModel(*plan->soundModel));
    set(result, "wavetable", plan->wavetable != nullptr);
    set(result, "sampler", plan->sampler != nullptr);
    if (plan->sampler != nullptr) {
        set(result, "samplerZones", static_cast<int>(plan->sampler->zones.size()));
        set(result, "samplesReady", samplesReady);
        cydaw::base::Array<cydaw::base::Value> samplerValues;
        for (std::size_t index = 0; index < cydaw::engine::samplerSettingCount; ++index)
            samplerValues.add(plan->samplerValues[index]);
        set(result, "samplerValues", samplerValues);
        set(result, "rmsRight", audio.getRMSLevel(1, settle, samples - settle));
    }
    set(result, "enabled", plan->enabled);
    cydaw::base::Array<cydaw::base::Value> values;
    for (std::size_t index = 0; index < cydaw::engine::soundModelSettingCount; ++index)
        values.add(plan->soundModelValues[index]);
    set(result, "soundModelValues", values);
    set(result, "rms", audio.getRMSLevel(0, settle, samples - settle));
    // The last half second: a held note still sounding (a loop) or not.
    const auto tail = std::min(samples, static_cast<int>(rate * 0.5));
    set(result, "tailRms", audio.getRMSLevel(0, samples - tail, tail));
    set(result, "peakDb", cydaw::audio::Decibels::gainToDecibels(audio.getMagnitude(0, 0, samples), -120.0f));
    // Its level every 50 ms (dB RMS): what happens over time.
    cydaw::base::Array<cydaw::base::Value> windows;
    const auto window = static_cast<int>(rate * 0.05);
    for (auto at = 0; at + window <= samples; at += window)
        windows.add(cydaw::audio::Decibels::gainToDecibels(audio.getRMSLevel(0, at, window), -120.0f));
    set(result, "windowsDb", windows);
    set(result, "stateBytes", static_cast<std::int64_t>(cydaw::base::JSON::toString(state, true).getNumBytesAsUTF8()));
    return ok(result);
}

cydaw::base::Value Commands::onTrackModulation()
{
    // {track, lfo: {rate, depth, offset, shape}, assign: {key: amount | false}}:
    // what moves the track's parameters. Its value graph (an LFO into its
    // output by default; edit it with the graph commands and "graph":
    // "modulation"), each parameter's assignment (a key as list_parameters
    // gives it, or its binding; an amount -1..1 enables it, false turns it
    // off). Answers the LFO, the output now, whether it runs, the targets.
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    const auto ref = track->ref();
    if (studio_.modulationGraphFor(ref) == nullptr)
        return fail("only an audio track has a modulation");
    if (const auto* lfo = request_.getProperty("lfo", {}).getDynamicObject()) {
        auto settings = studio_.modulationLfo(ref);
        const auto read = [lfo](const char* name, const double fallback) {
            const auto value = lfo->getProperty(name);
            return value.isVoid() ? fallback : static_cast<double>(value);
        };
        settings.rate = read("rate", settings.rate);
        settings.depth = read("depth", settings.depth);
        settings.offset = read("offset", settings.offset);
        settings.shape = static_cast<int>(std::lround(read("shape", settings.shape)));
        studio_.setModulationLfo(ref, settings);
    }
    cydaw::base::TextList problems;
    if (const auto* assign = request_.getProperty("assign", {}).getDynamicObject())
        for (const auto& property : assign->getProperties()) {
            const auto key = property.name.toString();
            cydaw::base::Text binding;
            for (const auto& target : studio_.modulationTargets(ref))
                if (target.binding == key || target.binding.endsWith("." + key.fromFirstOccurrenceOf(".", false, false))
                    || target.binding.endsWith(key))
                    binding = target.binding;
            if (binding.isEmpty()) {
                problems.add("no parameter \"" + key + "\" to modulate");
                continue;
            }
            const auto off = property.value.isBool() && !static_cast<bool>(property.value);
            studio_.setModulationAssignment(ref, binding, !off, off ? 0.25 : static_cast<double>(property.value));
        }
    auto result = object();
    const auto lfo = studio_.modulationLfo(ref);
    auto settings = object();
    set(settings, "found", lfo.found);
    set(settings, "rate", lfo.rate);
    set(settings, "depth", lfo.depth);
    set(settings, "offset", lfo.offset);
    set(settings, "shape", lfo.shape);
    set(result, "lfo", settings);
    set(result, "output", studio_.modulationOutput(ref));
    set(result, "active", studio_.modulationActive(ref));
    cydaw::base::Array<cydaw::base::Value> targets;
    for (const auto& target : studio_.modulationTargets(ref)) {
        auto entry = object();
        set(entry, "binding", target.binding);
        set(entry, "label", target.label);
        set(entry, "enabled", target.enabled);
        set(entry, "amount", target.amount);
        targets.add(entry);
    }
    set(result, "targets", targets);
    if (!problems.isEmpty())
        set(result, "problems", strings(problems));
    return ok(result);
}

cydaw::base::Value Commands::onCabImpulse()
{
    // {track, nodeId?, file | clear: true}: a "Baffle et micro" card's
    // impulse response (or an Empreinte's, a place's) loaded from a sound
    // file, or taken out. Answers
    // what it holds: {name, channels, frames, sampleRate} or nothing.
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    auto* slot = studio_.graphFor(track->ref());
    if (slot == nullptr)
        return fail("that track has no graph");
    auto nodeId = static_cast<std::uint64_t>(static_cast<std::int64_t>(request_.getProperty("nodeId", 0)));
    if (nodeId == 0)
        for (const auto& node : slot->graph().editorNodes())
            if (node.typeKey == "cab-sim" || node.typeKey == "empreinte") {
                nodeId = node.id;
                break;
            }
    if (nodeId == 0)
        return fail("no Baffle et micro or Empreinte card on that track");
    if (has("file")) {
        cydaw::base::Text error;
        if (!studio_.loadCabImpulse(track->ref(), nodeId, fileFor(text("file")), error))
            return fail(error);
    } else if (flag("clear", false)) {
        (void) studio_.clearCabImpulse(track->ref(), nodeId);
    }
    auto result = object();
    set(result, "nodeId", static_cast<std::int64_t>(nodeId));
    if (const auto response = slot->graph().nodeImpulse(nodeId)) {
        set(result, "name", cydaw::base::Text(response->name));
        set(result, "channels", static_cast<int>(response->channels.size()));
        set(result, "frames", static_cast<std::int64_t>(response->length()));
        set(result, "sampleRate", response->sampleRate);
    }
    return ok(result);
}

cydaw::base::Value Commands::onSidechain()
{
    // {track, nodeId?, source | clear: true}: what the detector of a
    // compressor or a gate listens to, another track routed into it, or
    // its own sound. Answers {nodeId, source (name), input (node)}.
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    auto* slot = studio_.graphFor(track->ref());
    if (slot == nullptr)
        return fail("that track has no graph");
    auto nodeId = static_cast<std::uint64_t>(static_cast<std::int64_t>(request_.getProperty("nodeId", 0)));
    if (nodeId == 0)
        for (const auto& node : slot->graph().editorNodes())
            if (studio_.hasSidechain(track->ref(), node.id)) {
                nodeId = node.id;
                break;
            }
    if (nodeId == 0 || !studio_.hasSidechain(track->ref(), nodeId))
        return fail("no device with a sidechain (Compresseur Pro, Porte) on that track");
    if (has("source")) {
        const auto source = resolveTrack(request_.getProperty("source", cydaw::base::Value()));
        if (!source)
            return fail("no such source track");
        if (const auto set = studio_.setSidechainSource(track->ref(), nodeId, source->ref()); set.failed())
            return fail(set.getErrorMessage());
    } else if (flag("clear", false)) {
        if (const auto set = studio_.setSidechainSource(track->ref(), nodeId, std::nullopt); set.failed())
            return fail(set.getErrorMessage());
    }
    auto result = object();
    set(result, "nodeId", static_cast<std::int64_t>(nodeId));
    if (const auto source = studio_.sidechainSource(track->ref(), nodeId)) {
        set(result, "source", studio_.trackName(*source));
        for (const auto& output : studio_.trackOutputs(*source))
            if (output.destination == studio_.routingKey(track->ref()) && output.input != 0)
                set(result, "input", static_cast<std::int64_t>(output.input));
    }
    return ok(result);
}

cydaw::base::Value Commands::onEffectChainCheck()
{
    // {track, hz, amplitude, seconds}: the track's effects as an exported
    // plug-in gets them (the state written, restored, compiled), a sine
    // through them offline. No device, no sound. Answers the levels in
    // and out (dB RMS), the peak, and the second and third harmonics
    // against the fundamental (dB).
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    auto* slot = studio_.graphFor(track->ref());
    if (slot == nullptr)
        return fail("that track has no graph");
    std::optional<engine::NativeDspGraph> native;
    // "live": the graph as the track plays it (a Replacer's instrument
    // with it), not as an exported plug-in restores it.
    if (flag("live", false)) {
        native = slot->graph().nativeDspGraph();
        studio_.attachReplacerInstruments(track->ref(), *native);
    } else {
        const auto state = slot->graph().createVst3RuntimeState();
        cydaw::base::Text error;
        native = app::restoreNativeDspGraphState(state.getProperty("native", {}), error);
        if (!native)
            return fail("the chain does not restore: " + error);
        // A cabinet's response, as the plug-in puts it back; each
        // Replacer's instrument.
        app::attachImpulses(*native, state.getProperty("editor", {}));
        app::attachReplacerInstruments(*native, state, true);
    }
    constexpr auto rate = 48'000.0;
    constexpr auto block = 512;
    app::NativeDspRuntime chain;
    chain.prepare(rate, block, 2);
    if (const auto compiled = chain.setGraph(*native); compiled.failed())
        return fail("the chain does not compile: " + compiled.getErrorMessage());
    const auto hz = cydaw::base::limit(20.0, 20'000.0, number("hz", 220.0));
    const auto amplitude = cydaw::base::limit(0.0, 1.0, number("amplitude", 0.3));
    // "clicks": a click of `amplitude` every quarter of a second instead
    // of the sine (transients, for a Replacer).
    const auto clicks = text("signal").trim() == "clicks";
    const auto samples = static_cast<int>(cydaw::base::limit(0.1, 10.0, number("seconds", 1.0)) * rate);
    std::vector<float> out;
    out.reserve(static_cast<std::size_t>(samples));
    cydaw::audio::SampleBuffer<float> buffer(2, block);
    for (auto start = 0; start < samples; start += block) {
        const auto count = std::min(block, samples - start);
        for (auto i = 0; i < count; ++i) {
            const auto value = clicks ? ((start + i) % static_cast<int>(rate / 4.0) < 4 ? static_cast<float>(amplitude) : 0.0f)
                                      : static_cast<float>(
                                            amplitude * std::sin(2.0 * cydaw::base::MathConstants<double>::pi * hz * (start + i) / rate));
            buffer.setSample(0, i, value);
            buffer.setSample(1, i, value);
        }
        (void) chain.process(buffer, 0, count);
        out.insert(out.end(), buffer.getReadPointer(0), buffer.getReadPointer(0) + count);
    }
    // Past the first tenth of a second: what it settles to.
    const auto from = static_cast<std::size_t>(rate * 0.1);
    const auto level = [&](const double frequency) {
        const auto omega = 2.0 * cydaw::base::MathConstants<double>::pi * frequency / rate;
        const auto coefficient = 2.0 * std::cos(omega);
        double previous {};
        double before {};
        for (auto i = from; i < out.size(); ++i) {
            const auto now = static_cast<double>(out[i]) + coefficient * previous - before;
            before = previous;
            previous = now;
        }
        const auto power = previous * previous + before * before - coefficient * previous * before;
        return 20.0 * std::log10(std::max(1.0e-12, 2.0 * std::sqrt(std::max(0.0, power))
                                                        / static_cast<double>(std::max<std::size_t>(1, out.size() - from))));
    };
    auto energy = 0.0;
    auto peak = 0.0f;
    for (auto i = from; i < out.size(); ++i) {
        energy += static_cast<double>(out[i]) * out[i];
        peak = std::max(peak, std::abs(out[i]));
    }
    auto result = object();
    set(result, "inputDb", 20.0 * std::log10(amplitude / std::sqrt(2.0) + 1.0e-12));
    set(result, "outputDb", 10.0 * std::log10(energy / static_cast<double>(std::max<std::size_t>(1, out.size() - from)) + 1.0e-20));
    set(result, "peakDb", cydaw::audio::Decibels::gainToDecibels(peak, -120.0f));
    const auto fundamental = level(hz);
    set(result, "fundamentalDb", fundamental);
    set(result, "secondDb", level(hz * 2.0) - fundamental);
    set(result, "thirdDb", level(hz * 3.0) - fundamental);
    set(result, "nodes", static_cast<int>(chain.audioNodeCount()));
    return ok(result);
}

cydaw::base::Value Commands::onRenderSoundModel()
{
    // {model: .cysound, out: .wav, note, velocity, seconds, held, settings: {key: value}}:
    // the voice played offline into a file, no device, no sound.
    cydaw::base::Value json;
    cydaw::base::Text error;
    const auto model = app::loadSoundModelFile(fileFor(text("model")), json, error);
    if (model == nullptr)
        return fail(error);
    auto values = cydaw::engine::defaultSoundModelValues();
    if (const auto* settings = request_.getProperty("settings", {}).getDynamicObject())
        for (const auto& property : settings->getProperties()) {
            const auto index = cydaw::engine::soundModelSettingIndex(property.name.toString().toStdString());
            if (index < 0)
                return fail("no sound model setting \"" + property.name.toString() + "\"");
            values[static_cast<std::size_t>(index)] = static_cast<float>(static_cast<double>(property.value));
        }
    constexpr auto rate = 48'000.0;
    const auto zone = model->zones.front();
    const auto note = number("note", static_cast<double>(zone.rootNote));
    const auto velocity = number("velocity", static_cast<double>(zone.velocity));
    const auto samples = static_cast<int>(cydaw::base::limit(0.01, 60.0, number("seconds", 2.0)) * rate);
    const auto held = has("held") ? static_cast<int>(number("held", 1.0) * rate) : samples;
    auto voice = std::make_unique<cydaw::engine::SoundModelVoice>();
    voice->prepare(rate);
    voice->start(*model, values, note, velocity, rate);
    // In stereo (a model analysed from a stereo recording keeps its image).
    cydaw::audio::SampleBuffer<float> audio(2, samples);
    auto ended = -1;
    for (int index = 0; index < samples; ++index) {
        if (index == held)
            voice->release();
        auto left = 0.0;
        auto right = 0.0;
        voice->nextFrame(model.get(), values, rate, left, right);
        audio.setSample(0, index, static_cast<float>(left));
        audio.setSample(1, index, static_cast<float>(right));
        if (ended < 0 && !voice->active())
            ended = index;
    }
    const auto out = fileFor(text("out"));
    out.deleteFile();
    cydaw::integration::WaveFormat wav;
    std::unique_ptr<cydaw::base::OutputStream> stream(out.createOutputStream().release());
    if (stream == nullptr)
        return fail("cannot write " + out.getFullPathName());
    auto writer = wav.createWriterFor(
        stream, cydaw::audio::AudioFormatWriterOptions().withSampleRate(rate).withNumChannels(2).withBitsPerSample(24));
    if (writer == nullptr)
        return fail("cannot write " + out.getFullPathName());
    writer->writeFromAudioSampleBuffer(audio, 0, samples);
    writer.reset();
    auto result = object();
    set(result, "out", out.getFullPathName());
    set(result, "peakDb", cydaw::audio::Decibels::gainToDecibels(audio.getMagnitude(0, 0, samples), -120.0f));
    set(result, "endedAt", ended >= 0 ? ended / rate : -1.0);
    set(result, "description", app::describeSoundModel(*model));
    return ok(result);
}

cydaw::base::Value Commands::onTrackInput()
{
    const auto& command = command_;
    // {track, name}: an audio input beside its main one (a sidechain),
    // or that input gone (by name or number) with what is routed into it.
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    const auto ref = track->ref();
    if (track->master || track->bus)
        return fail("only a track has inputs to add (not the master, not a virtual bus)");
    if (command == "add_track_input") {
        if (!studio_.addTrackInput(ref, text("name")))
            return fail("no input could be added (3 at most beside the main one)");
    } else {
        const auto input = inputOf(ref, request_.getProperty("input", request_.getProperty("name", cydaw::base::Value())));
        if (!input || *input == 0)
            return fail("no such input; status lists them");
        if (const auto removed = studio_.removeTrackInput(ref, *input); removed.failed())
            return fail(removed.getErrorMessage());
    }
    auto result = object();
    set(result, "track", studio_.trackName(ref));
    set(result, "inputs", inputsSummary(ref));
    return ok(result);
}

cydaw::base::Value Commands::onRouting()
{
    // {track, outputs: [{destination: "master" | a track's name or index,
    //  gainDb, input: the destination's input by name or number, preFader}
    //  or {hardware: an output bus's name or id, gainDb, preFader}]}
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    const auto ref = track->ref();
    if (const auto* list = request_.getProperty("outputs", cydaw::base::Value()).getArray()) {
        std::vector<TrackOutput> outputs;
        for (const auto& item : *list) {
            TrackOutput output;
            output.gainDb = static_cast<float>(static_cast<double>(item.getProperty("gainDb", 0.0)));
            const auto destination = item.getProperty("destination", "master");
            if (const auto hardware = item.getProperty("hardware", cydaw::base::Value()); !hardware.isVoid()) {
                const auto spec = hardware.toString().trim();
                for (const auto& bus : engine_.virtualBuses())
                    if (bus.direction == app::VirtualBusDirection::output
                        && (bus.name.equalsIgnoreCase(spec.toRawUTF8()) || cydaw::base::Text(static_cast<std::int64_t>(bus.id)) == spec))
                        output.hardware = bus.id;
                if (output.hardware == 0)
                    return fail("no output bus \"" + spec + "\"; list_buses lists them");
                output.hardwareAfterEffects = static_cast<bool>(item.getProperty("hardwareAfterEffects", false));
            } else if (!destination.toString().equalsIgnoreCase("master")) {
                const auto resolved = resolveTrack(destination);
                if (!resolved || resolved->bus || resolved->master)
                    return fail("no track \"" + destination.toString() + "\" to route into");
                output.destination = studio_.routingKey(resolved->ref());
                const auto input = inputOf(resolved->ref(), item.getProperty("input", cydaw::base::Value()));
                if (!input)
                    return fail("\"" + destination.toString() + "\" has no input \"" + item.getProperty("input", "").toString()
                                + "\"; status lists its inputs");
                output.input = *input;
            }
            output.preFader = static_cast<bool>(item.getProperty("preFader", false));
            outputs.push_back(output);
        }
        if (const auto applied = studio_.setTrackOutputs(ref, std::move(outputs)); applied.failed())
            return fail(applied.getErrorMessage());
    }
    auto result = object();
    set(result, "track", studio_.trackName(ref));
    set(result, "outputs", outputsSummary(ref));
    cydaw::base::TextList senders;
    for (const auto& sender : studio_.trackSenders(ref))
        senders.add(studio_.trackName(sender));
    set(result, "senders", strings(senders));
    set(result, "bus", studio_.isBusTrack(ref));
    set(result, "inputs", inputsSummary(ref));
    return ok(result);
}

cydaw::base::Value Commands::onPluginValueList()
{
    // {track, plugin, open}: a plug-in card's list of values (every
    // parameter, searched, the last touched first).
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    const auto ref = track->ref();
    const auto plugin = static_cast<std::size_t>(number("plugin", 0.0));
    if (ref.midi || ref.master || plugin >= studio_.engine().trackPlugins(ref.audioIndex).size())
        return fail("no plug-in " + cydaw::base::Text(static_cast<int>(plugin)) + " on that audio track");
    if (!ui_.showPluginValueList(ref, plugin, flag("open", true)))
        return fail("this interface shows no lists of values");
    auto result = object();
    set(result, "open", flag("open", true));
    return ok(result);
}

cydaw::base::Value Commands::onValueList()
{
    // {track, nodeId, open}: a card's list of values in the devices' strip
    // (with "plugin" in place of nodeId: a plug-in card's).
    std::optional<GraphTarget> target;
    if (auto error = targetOrFail(target); !error.isVoid())
        return error;
    if (!target->track)
        return fail("a list of values belongs to a track's card");
    const auto nodeId = static_cast<std::uint64_t>(number("nodeId", 0.0));
    if (!ui_.showValueList(*target->track, nodeId, flag("open", true)))
        return fail("this interface shows no lists of values");
    // Its values as the list shows them: the touched first (the last at
    // the top), then the others; "filter" as its search.
    auto& graph = target->slot->graph();
    const auto nodes = graph.editorNodes();
    const auto node = std::find_if(nodes.begin(), nodes.end(), [nodeId](const auto& item) { return item.id == nodeId; });
    if (node == nodes.end())
        return fail("no card " + cydaw::base::Text(static_cast<std::int64_t>(nodeId)) + " on that track");
    const auto filter = text("filter").trim();
    std::vector<std::pair<std::uint64_t, const app::GraphDocument::EditorParameter*>> order;
    for (const auto& parameter : node->parameters)
        if ((filter.isEmpty() || parameter.label.containsIgnoreCase(filter) || parameter.binding.containsIgnoreCase(filter))
            && !parameter.binding.endsWith(".ownerLow") && !parameter.binding.endsWith(".ownerHigh"))
            order.emplace_back(graph.editorParameterTouch(parameter.binding), &parameter);
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    cydaw::base::Array<cydaw::base::Value> values;
    for (const auto& [touch, parameter] : order) {
        auto entry = object();
        set(entry, "binding", parameter->binding);
        set(entry, "label", parameter->label);
        set(entry, "value", parameter->value);
        set(entry, "unit", parameter->unit);
        set(entry, "touched", touch != 0);
        values.add(entry);
    }
    auto result = object();
    set(result, "values", values);
    return ok(result);
}

cydaw::base::Value Commands::onUiSpots()
{
    // {record, filter}: where the knobs (knob:<binding>) and the
    // modulators' arrows (modulator-arrow:<id>) were last drawn, in the
    // coordinates ui_input takes; record false stops recording.
    ui::setSpotRecording(flag("record", true));
    const auto filter = text("filter");
    cydaw::base::Array<cydaw::base::Value> spots;
    for (const auto& spot : ui::recordedSpots()) {
        if (filter.isNotEmpty() && !cydaw::base::Text(spot.key).contains(filter))
            continue;
        auto entry = object();
        set(entry, "key", cydaw::base::Text(spot.key));
        set(entry, "x", (spot.min.x + spot.max.x) * 0.5f);
        set(entry, "y", (spot.min.y + spot.max.y) * 0.5f);
        set(entry, "width", spot.max.x - spot.min.x);
        set(entry, "height", spot.max.y - spot.min.y);
        spots.add(entry);
    }
    auto result = object();
    set(result, "spots", spots);
    return ok(result);
}

cydaw::base::Value Commands::onLayout()
{
    // {"action": "list" | "save" | "load" | "delete", "name"}
    const auto action = text("action").trim().toLowerCase();
    const auto name = text("name").trim();
    if (action == "save" || action == "load") {
        const auto done = action == "save" ? ui_.saveLayoutAs(name) : ui_.loadLayout(name);
        if (done.failed())
            return fail(done.getErrorMessage());
    } else if (action == "delete") {
        if (!ui_.deleteLayout(name))
            return fail("no layout \"" + name + "\"");
    } else if (action.isNotEmpty() && action != "list") {
        return fail("action: list, save, load or delete");
    }
    auto result = object();
    set(result, "layouts", strings(ui_.layoutNames()));
    return ok(result);
}

// ---- Application and project --------------------------------------------------------------

cydaw::base::Value Commands::onPing() const
{
    auto result = object();
    set(result, "app", "CyDAW");
    set(result, "interface", "CyDAW 2");
    set(result, "version", CYDAW_APPLICATION_VERSION);
    return ok(result);
}

cydaw::base::Value Commands::onOpenProject()
{
    const auto file = fileFor(text("path"));
    // Named by whoever asks: its server is not one the open project brings.
    cydaw::base::path_trust::allowHost(cydaw::base::path_trust::hostOf(file.path()));
    if (!file.existsAsFile() || !file.hasFileExtension("cydaw"))
        return fail("no .cydaw project at " + file.getFullPathName());
    if (studio_.isRecording())
        (void) studio_.stopRecording(false);
    // "background": as the person opens it, the interface drawing its bar;
    // status says how far it is ("opening").
    if (flag("background", false)) {
        if (flag("allowPlugins", false))
            studio_.allowPluginsOnce();
        if (!ui_.openProjectInSteps(file)) {
            studio_.allowPluginsOnce(false);
            return fail("could not start opening " + file.getFullPathName());
        }
        auto result = object();
        set(result, "opening", true);
        return ok(result);
    }
    // Said by whoever asks, who knows where the project comes from: its
    // plug-ins from any folder are loaded.
    if (flag("allowPlugins", false))
        studio_.allowPluginsOnce();
    const auto loaded = studio_.loadProject(file);
    ui_.sessionReplaced();
    if (loaded.failed())
        return fail(loaded.getErrorMessage());
    auto result = status();
    if (!studio_.loadWarnings().isEmpty())
        set(result, "warnings", strings(studio_.loadWarnings()));
    return ok(result);
}

// What the project names and could not bring back, and what is done about it:
// {action: "list" | "retry" | "locate" (file, found) | "search" (folder) |
// "stop" | "allow_server" (server) | "start" (track, plugin; found: from
// another file; keepSettings: false for its default ones; it is allowed)}.
cydaw::base::Value Commands::onMissingFiles()
{
    auto& missing = studio_.missingFiles();
    const auto action = has("action") ? text("action") : cydaw::base::Text("list");
    auto result = object();
    if (action == "retry") {
        set(result, "back", static_cast<int>(missing.retry()));
    } else if (action == "locate") {
        const auto back = missing.locate(fileFor(text("file")), fileFor(text("found")));
        if (back == 0)
            return fail("that file is not missing, or the one found does not open");
        set(result, "back", static_cast<int>(back));
    } else if (action == "search") {
        if (!missing.search(fileFor(text("folder"))))
            return fail("nothing to look for, or no such folder");
    } else if (action == "stop") {
        missing.stopSearch();
    } else if (action == "allow_server") {
        const auto server = text("server").toLowerCase().toStdString();
        const auto refused = studio_.refusedHosts();
        if (std::ranges::find(refused, server) == refused.end())
            return fail("no such server is waiting");
        missing.allowServer(server);
    } else if (action == "start") {
        std::optional<RemoteTrack> track;
        if (auto error = trackOrFail(track); !error.isVoid())
            return error;
        const auto slot = static_cast<std::size_t>(std::max(0.0, number("plugin", 0.0)));
        const auto plugins = missing.plugins();
        const auto found = std::ranges::find_if(plugins, [&](const auto& plugin) { return plugin.track == track->ref() && plugin.slot == slot; });
        if (found == plugins.end())
            return fail("that plug-in is loaded, or there is none there");
        if (const auto started = missing.start(*found, has("found") ? fileFor(text("found")) : cydaw::base::File {}, flag("keepSettings", true));
            started.failed())
            return fail(started.getErrorMessage());
    } else if (action != "list") {
        return fail("action is list, retry, locate, search, stop, allow_server or start");
    }
    cydaw::base::Array<cydaw::base::Value> sounds;
    for (const auto& file : missing.audio())
        sounds.add(file.getFullPathName());
    set(result, "audio", sounds);
    cydaw::base::Array<cydaw::base::Value> plugins;
    for (const auto& plugin : missing.plugins()) {
        auto entry = object();
        set(entry, "track", studio_.trackName(plugin.track));
        set(entry, "plugin", static_cast<int>(plugin.slot));
        set(entry, "name", plugin.name);
        set(entry, "file", plugin.file.getFullPathName());
        set(entry, "reason", offlineWord(plugin.reason));
        set(entry, "status", plugin.status);
        plugins.add(entry);
    }
    set(result, "plugins", plugins);
    cydaw::base::Array<cydaw::base::Value> servers;
    for (const auto& server : studio_.refusedHosts())
        servers.add(cydaw::base::Text(server));
    set(result, "servers", servers);
    set(result, "searching", missing.searching());
    if (const auto found = missing.lastFound())
        set(result, "lastFound", static_cast<int>(*found));
    return ok(result);
}

cydaw::base::Value Commands::onSaveProject()
{
    if (command_ == "save_project_copy") {
        const auto file = fileFor(text("path"));
        if (!file.hasFileExtension("cydaw") || file.exists() || !file.getParentDirectory().isDirectory())
            return fail("Choose a new .cydaw file in an existing folder");
        const auto document = app::withFactoryModelReferences(project_io::buildDocument(studio_, file, true));
        base::TemporaryFile staged(file);
        if (const auto saved = app::ProjectRecovery::writeDocumentAtomically(staged.getFile(), document); saved.failed())
            return fail(saved.getErrorMessage());
        if (!staged.getFile().moveToNewFile(file))
            return fail("Could not publish a new project copy");
        auto result = object();
        set(result, "path", file.getFullPathName());
        return ok(result);
    }
    auto file = has("path") ? fileFor(text("path")) : studio_.projectFile();
    if (file == cydaw::base::File {})
        return fail("the project has no file yet; give a path");
    file = file.withAddedExtension("cydaw");
    if (const auto saved = studio_.saveProject(file); saved.failed())
        return fail(saved.getErrorMessage());
    if (!file.existsAsFile())
        return fail("the project was not written to " + file.getFullPathName());
    auto result = object();
    set(result, "path", file.getFullPathName());
    return ok(result);
}

cydaw::base::Value Commands::onTemplates()
{
    const auto files = ui_.modeTemplateFiles();
    if (command_ == "list_templates") {
        cydaw::base::Array<cydaw::base::Value> entries;
        for (const auto& file : files) {
            auto entry = object();
            set(entry, "name", file.getFileNameWithoutExtension());
            set(entry, "path", file.getFullPathName());
            entries.add(entry);
        }
        auto result = object();
        set(result, "folder", templatesFolder().getFullPathName());
        set(result, "templates", entries);
        return ok(result);
    }
    const auto name = text("name").trim();
    cydaw::base::File chosen;
    auto looseMatches = 0;
    for (const auto& file : files) {
        const auto candidate = file.getFileNameWithoutExtension();
        if (candidate.equalsIgnoreCase(name.toRawUTF8())) {
            chosen = file;
            looseMatches = 1;
            break;
        }
        if (candidate.containsIgnoreCase(name)) {
            chosen = file;
            ++looseMatches;
        }
    }
    if (looseMatches != 1 || chosen == cydaw::base::File {})
        return fail("no single template matches \"" + name + "\"; list_templates gives their names");
    if (const auto error = ui_.loadModeTemplate(chosen); error.isNotEmpty())
        return fail(error);
    return ok(status());
}

cydaw::base::Value Commands::onImportProject()
{
    namespace importer = app::project_import;
    const auto file = fileFor(text("file"));
    if (!file.existsAsFile())
        return fail("no project file at " + file.getFullPathName());
    if (studio_.isRecording() || engine_.isRecording() || engine_.isMidiRecording())
        return fail("a recording is running");
    // "background": as the person imports it, the interface drawing its bar;
    // status says how far it is ("opening").
    if (flag("background", false)) {
        if (!ui_.importProjectInSteps(file))
            return fail("could not start importing " + file.getFullPathName());
        auto result = object();
        set(result, "opening", true);
        return ok(result);
    }
    // Read once here for the report; the studio reads it again to build the
    // session.
    importer::ImportedProject project;
    if (const auto read = importer::importProjectFile(file, project); read.failed())
        return fail(read.getErrorMessage());
    cydaw::base::Text summary;
    const auto imported = studio_.importProject(file, summary);
    ui_.sessionReplaced();
    if (imported.failed())
        return fail(imported.getErrorMessage());

    // What the session now holds is what was imported.
    auto clipCount = 0;
    auto noteCount = 0;
    for (std::size_t index = 0; index < engine_.trackCount(); ++index) {
        if (const auto* clips = engine_.audioClipsView(index))
            clipCount += static_cast<int>(clips->size());
        clipCount += static_cast<int>(engine_.launcherClips(index).size());
    }
    const auto midiSummaries = engine_.midiTrackSummaries();
    for (const auto& midiTrack : midiSummaries)
        if (const auto* clips = engine_.midiClipsView(midiTrack.id)) {
            clipCount += static_cast<int>(clips->size());
            for (const auto& clip : *clips)
                noteCount += static_cast<int>(clip.notes.size());
        }

    auto report = object();
    set(report, "format", project.format);
    set(report, "application", project.application);
    set(report, "name", project.name);
    set(report, "source", file.getFullPathName());
    set(report, "tempo", project.tempo);
    set(report, "numerator", project.numerator);
    set(report, "denominator", project.denominator);
    set(report, "masterGainDb", project.masterGainDb);
    cydaw::base::Array<cydaw::base::Value> tracks;
    cydaw::base::TextList warnings(project.warnings);
    for (const auto& source : project.tracks) {
        auto entry = object();
        set(entry, "name", source.name);
        set(entry, "kind", source.midi ? "midi" : "audio");
        set(entry, "clips", static_cast<int>(source.midiClips.size() + source.audioClips.size()));
        auto notes = 0;
        for (const auto& clip : source.midiClips)
            notes += static_cast<int>(clip.notes.size());
        set(entry, "notes", notes);
        set(entry, "gainDb", source.gainDb);
        set(entry, "pan", source.pan);
        set(entry, "muted", source.muted);
        set(entry, "solo", source.solo);
        set(entry, "devices", strings(source.devices));
        tracks.add(entry);
        if (!source.devices.isEmpty())
            warnings.add("\"" + source.name + "\": devices not carried over: " + source.devices.joinIntoString(", "));
    }
    set(report, "tracks", tracks);
    set(report, "warnings", strings(warnings));
    set(report, "missingFiles", strings(project.missingFiles));
    auto counts = object();
    set(counts, "audioTracks", static_cast<int>(engine_.trackCount()));
    set(counts, "midiTracks", static_cast<int>(midiSummaries.size()));
    set(counts, "clips", clipCount);
    set(counts, "notes", noteCount);
    set(report, "imported", counts);
    set(report, "summary", summary);
    return ok(report);
}

cydaw::base::Value Commands::onNewProject()
{
    // An empty project, then the one MIDI track a session starts with.
    if (studio_.isRecording())
        (void) studio_.stopRecording(false);
    if (engine_.isMidiRecording())
        engine_.stopMidiRecording(false);
    studio_.newProject();
    (void) studio_.addMidiTrack(app::tr("midi.instrument") + " 1", {});
    ui_.sessionReplaced();
    return ok(status());
}

cydaw::base::Value Commands::onSetView()
{
    const auto mode = static_cast<int>(number("mode", 1.0));
    if (mode < 1 || mode > 11)
        return fail("mode is 1 arrangement, 2 clip, 4 launcher, 7 graph, 8 bus (the routing), 9 mixer, 10 samples, 11 routing");
    ui_.showView(mode);
    if (has("bus")) {
        const auto spec = text("bus").trim();
        std::uint64_t busId = 0;
        for (const auto& bus : engine_.virtualBuses())
            if (bus.name.equalsIgnoreCase(spec.toRawUTF8()) || cydaw::base::Text(static_cast<std::int64_t>(bus.id)) == spec)
                busId = bus.id;
        if (busId == 0)
            return fail("no bus \"" + spec + "\"; list_buses lists them");
        ui_.selectTrack(TrackRef::ofBus(busId));
    }
    if (flag("catalogue", false))
        ui_.showDeviceCatalogue();
    // "graph": "modulation" or "sound": what the graph editor shows of the track.
    if (has("graph"))
        ui_.showModulationGraph(text("graph").equalsIgnoreCase("modulation"));
    // "clipId" (with "track"): that clip in the editor; an audio clip on a
    // face of its editor ("face": sample, takes, stretch).
    if (has("clipId")) {
        std::optional<RemoteTrack> track;
        if (auto error = trackOrFail(track); !error.isVoid())
            return error;
        const auto face = text("face").trim().toLowerCase();
        ui_.editClip(track->ref(), idFrom(request_.getProperty("clipId", {})),
                     face == "takes" ? 1 : face == "stretch" ? 2 : face == "events" ? 3 : 0);
    }
    // "launcherScene" (with "track"): an audio track's launcher clip in the editor.
    if (has("launcherScene")) {
        std::optional<RemoteTrack> track;
        if (auto error = trackOrFail(track); !error.isVoid())
            return error;
        const auto scene = static_cast<int>(number("launcherScene", 0.0));
        if (track->ref().midi || !engine_.launcherClip(track->ref().audioIndex, scene))
            return fail("no audio launcher clip in that slot");
        ui_.editLauncherClip(track->ref(), scene);
    }
    if (has("device") && !ui_.showDeviceEditor(static_cast<std::uint64_t>(number("device", 0.0)),
                                                static_cast<int>(number("pane", -1.0)), flag("detached", false)))
        return fail("no track selected to show that device for");
    auto result = object();
    set(result, "editorMode", ui_.currentView());
    return ok(result);
}

cydaw::base::Value Commands::onSnapshot()
{
    const auto file = fileFor(text("path")).withFileExtension("png");
    (void) file.getParentDirectory().createDirectory();
    if (!ui_.snapshot(file) || !file.existsAsFile())
        return fail("the capture could not be written to " + file.getFullPathName());
    const auto size = pngSize(file);
    auto result = object();
    set(result, "path", file.getFullPathName());
    set(result, "width", size.x);
    set(result, "height", size.y);
    return ok(result);
}

cydaw::base::Value Commands::onExportMix()
{
    if (engine_.isMasterExporting())
        return fail("an export is already running");
    const auto file = fileFor(text("path")).withFileExtension("wav");
    if (!file.getParentDirectory().createDirectory())
        return fail("no folder for " + file.getFullPathName());
    // Rendered in real time through the master; Studio::tick finishes it.
    studio_.stopListening();
    if (const auto started = engine_.startMasterExport(file); started.failed())
        return fail(started.getErrorMessage());
    auto result = object();
    set(result, "path", file.getFullPathName());
    set(result, "started", engine_.isMasterExporting());
    return ok(result);
}

cydaw::base::Value Commands::onQuit()
{
    // The answer goes out first; the interface quits right after.
    ui_.requestQuit();
    auto result = object();
    set(result, "quitting", true);
    return ok(result);
}

// ---- Transport -------------------------------------------------------------------------------

cydaw::base::Value Commands::onTransport()
{
    if (engine_.isMasterExporting())
        return fail("an export is running");
    if (has("position"))
        engine_.setPosition(std::max(0.0, number("position", 0.0)));
    const auto action = text("action");
    if (action == "play" || (action == "toggle" && !engine_.isPlaying())) {
        if (!engine_.isPlaying())
            studio_.play();
    } else if (action == "stop" || action == "toggle") {
        if (studio_.isRecording())
            (void) studio_.stopRecording(true);
        studio_.stopPlayback();
    } else if (action == "rewind") {
        engine_.setPosition(0.0);
    } else if (action.isNotEmpty()) {
        return fail("unknown transport action \"" + action + "\": play, stop, toggle, rewind");
    }
    auto result = object();
    set(result, "playing", engine_.isPlaying());
    set(result, "position", engine_.position());
    return ok(result);
}

cydaw::base::Value Commands::onSetTempo()
{
    const auto bpm = cydaw::base::limit(20.0, 300.0, number("bpm", engine_.tempo()));
    engine_.setTempo(bpm);
    // The metre: {"numerator": 5, "denominator": 4}.
    if (has("numerator") || has("denominator"))
        engine_.setTimeSignature(static_cast<int>(number("numerator", engine_.timeSignatureNumerator())),
                                 static_cast<int>(number("denominator", engine_.timeSignatureDenominator())));
    studio_.markDirty();
    auto result = object();
    set(result, "tempo", engine_.tempo());
    set(result, "numerator", engine_.timeSignatureNumerator());
    set(result, "denominator", engine_.timeSignatureDenominator());
    return ok(result);
}

cydaw::base::Value Commands::onSetLoop()
{
    if (has("start") || has("end")) {
        const auto start = std::max(0.0, number("start", engine_.loopStart()));
        const auto end = std::max(start + 0.01, number("end", engine_.loopEnd()));
        // The range alone; the switch is "enabled".
        engine_.setLoopRange(start, end);
    }
    if (has("enabled"))
        studio_.setLoopEnabled(flag("enabled", false));
    studio_.markDirty();
    auto result = object();
    set(result, "start", engine_.loopStart());
    set(result, "end", engine_.loopEnd());
    set(result, "enabled", studio_.loopEnabled());
    return ok(result);
}

cydaw::base::Value Commands::onSetMasterGain()
{
    // {gainDb, muted}: the master's fader, and its mute (a probe that must stay
    // silent whatever a project restores).
    const auto gainDb = cydaw::base::limit(-60.0, 12.0, number("gainDb", engine_.masterGainDb()));
    engine_.setMasterGain(static_cast<float>(gainDb));
    if (has("muted"))
        engine_.setMasterMuted(flag("muted", false));
    studio_.markDirty();
    auto result = object();
    set(result, "masterGainDb", engine_.masterGainDb());
    set(result, "masterMuted", engine_.isMasterMuted());
    return ok(result);
}

// ---- Tracks ------------------------------------------------------------------------------------

cydaw::base::Value Commands::onAddMidiTrack()
{
    if (engine_.isMidiRecording())
        return fail("a MIDI recording is running");
    auto name = text("name").trim();
    if (name.isEmpty())
        name = app::tr("midi.instrument") + " "
               + cydaw::base::Text(static_cast<int>(engine_.midiTrackSummaries().size() + 1));
    // "instrument": a factory instrument's device key ("prism-instrument"…).
    const auto track = studio_.addMidiTrack(name, text("instrument").trim());
    if (!track)
        return fail("the MIDI track could not be added");
    ui_.selectTrack(*track);
    auto result = object();
    set(result, "id", idOf(track->midiId));
    set(result, "index", static_cast<int>(engine_.trackCount() + engine_.midiTrackSummaries().size() - 1));
    set(result, "name", name);
    return ok(result);
}

cydaw::base::Value Commands::onAddAudioTrack()
{
    const auto file = fileFor(text("file"));
    if (!file.existsAsFile())
        return fail("no audio file at " + file.getFullPathName());
    const auto track = studio_.addAudioTrack(file);
    if (!track)
        return fail("the file could not be opened as audio");
    ui_.selectTrack(*track);
    auto result = object();
    set(result, "index", static_cast<int>(track->audioIndex));
    const auto name = studio_.trackName(*track);
    set(result, "name", name.isNotEmpty() ? name : file.getFileNameWithoutExtension());
    return ok(result);
}

cydaw::base::Value Commands::onSetTrack()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    const auto ref = track->ref();
    const auto current = studio_.trackMix(ref);
    auto gainDb = current.gainDb;
    auto pan = current.pan;
    auto muted = current.muted;
    auto solo = current.solo;
    if (has("gainDb") || has("pan")) {
        gainDb = static_cast<float>(cydaw::base::limit(-60.0, 12.0, number("gainDb", current.gainDb)));
        pan = static_cast<float>(cydaw::base::limit(-1.0, 1.0, number("pan", current.pan)));
    }
    if (has("muted"))
        muted = flag("muted", current.muted);
    if (has("solo"))
        solo = flag("solo", current.solo);
    if (has("gainDb") || has("pan") || has("muted") || has("solo")) {
        if (track->midi) {
            engine_.setMidiTrackMixer(track->id, gainDb, pan, muted, solo);
        } else {
            engine_.setTrackMixer(track->index, gainDb, pan, muted);
            if (solo != current.solo)
                engine_.setTrackSolo(track->index, solo);
        }
        studio_.markDirty();
    }
    if (has("name")) {
        const auto name = text("name").trim();
        if (track->midi) {
            if (!engine_.setMidiTrackName(track->id, name))
                return fail("the MIDI track could not be renamed");
            studio_.markDirty();
        } else if (name.isNotEmpty()) {
            studio_.setTrackName(ref, name);
        }
    }
    if (has("colour"))
        if (const auto colour = colourFrom(text("colour")); colour != 0)
            studio_.setTrackColour(ref, colour);
    if (has("inputBus") && !track->midi) {
        const auto spec = text("inputBus").trim();
        std::uint64_t busId = 0;
        for (const auto& bus : engine_.virtualBuses())
            if (bus.name.equalsIgnoreCase(spec.toRawUTF8()) || cydaw::base::Text(static_cast<std::int64_t>(bus.id)) == spec)
                busId = bus.id;
        if (busId == 0 || !engine_.setTrackInputBus(track->index, busId))
            return fail("no input bus \"" + spec + "\"; status lists the buses");
        studio_.markDirty();
    }
    if (has("inputAfterEffects") && !track->midi) {
        // What it records of its input: after the input's effects, or before.
        engine_.setTrackInputAfterEffects(track->index, flag("inputAfterEffects", true));
        studio_.markDirty();
    }
    if (has("format") || has("channels")) {
        // "mono", "stereo", "lcr", "quad", "5.0", "5.1", "7.0", "7.1", or 1 to 8.
        auto channels = has("channels") ? static_cast<int>(number("channels", 2.0)) : 0;
        if (has("format"))
            channels = cydaw::engine::layoutChannels(text("format").trim().toLowerCase().toStdString());
        if (channels < 1 || channels > cydaw::engine::maximumTrackChannels)
            return fail("format: mono, stereo, lcr, quad, 5.0, 5.1, 7.0 or 7.1 (channels 1 to 8)");
        if (const auto formatted = studio_.setTrackChannels(ref, channels); formatted.failed())
            return fail(formatted.getErrorMessage());
    }
    return ok(describeTracks());
}

cydaw::base::Value Commands::onRemoveTrack()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    if (track->bus)
        return fail("remove_bus removes a bus");
    if (track->master)
        return fail("the master stays");
    if (!track->midi && engine_.isRecording())
        return fail("a recording is running");
    if (track->midi && engine_.isMidiRecording())
        return fail("a MIDI recording is running");
    const auto selected = ui_.selectedTrack();
    const auto removed = track->ref();
    if (!studio_.removeTrack(removed))
        return fail("the track could not be removed");
    ui_.tracksChanged();
    // The selection follows: a neighbour for the removed track, one index
    // up for an audio track after it.
    if (selected) {
        std::optional<TrackRef> next;
        if (*selected == removed) {
            if (!removed.midi && engine_.trackCount() > 0) {
                next = TrackRef { false, std::min(removed.audioIndex, engine_.trackCount() - 1), 0 };
            } else if (const auto summaries = engine_.midiTrackSummaries(); !summaries.empty()) {
                next = TrackRef { true, 0, summaries.front().id };
            } else if (const auto all = studio_.tracks(); !all.empty()) {
                next = all.front();
            }
        } else if (!selected->midi && !removed.midi && selected->audioIndex > removed.audioIndex) {
            next = TrackRef { false, selected->audioIndex - 1, 0 };
        } else {
            next = selected;
        }
        if (next)
            ui_.selectTrack(*next);
    }
    return ok(describeTracks());
}

cydaw::base::Value Commands::onMoveTrack()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    if (track->bus || track->master)
        return fail("buses and the master do not move");
    // In the order shown, every kind together (status's "order").
    const auto shown = studio_.tracks();
    const auto to = static_cast<int>(number("to", -1.0));
    const auto total = static_cast<int>(shown.size());
    if (to < 0 || to >= total)
        return fail("to is an index from 0 to " + cydaw::base::Text(total - 1) + " in the order shown");
    const auto found = std::find(shown.begin(), shown.end(), track->ref());
    if (found == shown.end())
        return fail("no such track");
    const auto from = static_cast<int>(std::distance(shown.begin(), found));
    if (to != from)
        (void) studio_.moveTrack(track->ref(), to - from);
    return ok(describeTracks());
}

// ---- Notes and MIDI clips -------------------------------------------------------------------------

namespace {

// A note's expression, as [[position, value(, bend)], ...] or
// [{position, value, bend}, ...] (position 0..1 along the note; semitones
// for the pitch, dB for the gain; bend -1..1, how the way to the next point
// curves: a glide's arrival toward 1).
std::vector<Engine::NoteExpressionPoint> expressionFrom(const cydaw::base::Value& value)
{
    std::vector<Engine::NoteExpressionPoint> points;
    if (const auto* items = value.getArray())
        for (const auto& item : *items) {
            double position {};
            double level {};
            double bend {};
            if (const auto* pair = item.getArray(); pair != nullptr && pair->size() >= 2) {
                position = static_cast<double>((*pair)[0]);
                level = static_cast<double>((*pair)[1]);
                if (pair->size() >= 3)
                    bend = static_cast<double>((*pair)[2]);
            } else if (item.isObject()) {
                position = static_cast<double>(item.getProperty("position", 0.0));
                level = static_cast<double>(item.getProperty("value", 0.0));
                bend = static_cast<double>(item.getProperty("bend", 0.0));
            } else {
                continue;
            }
            if (std::isfinite(position) && std::isfinite(level))
                points.push_back({ static_cast<float>(position), static_cast<float>(level), std::isfinite(bend) ? static_cast<float>(bend) : 0.0f });
        }
    return points;
}

// A note's timbre, pressure and pan curves and its chance, as given (a
// curve given replaces the note's; []: none).
void noteExtras(Engine& engine, const std::uint64_t trackId, const std::uint64_t clipId, const std::uint64_t noteId, const cydaw::base::Value& given)
{
    using Curve = Engine::NoteCurve;
    for (const auto& [name, curve] : { std::pair { "timbre", Curve::timbre }, std::pair { "pressure", Curve::pressure },
                                       std::pair { "pan", Curve::pan } })
        if (given.hasProperty(name))
            (void) engine.setMidiNoteCurve(trackId, clipId, noteId, curve, expressionFrom(given.getProperty(name, cydaw::base::Value())));
    if (given.hasProperty("chance"))
        (void) engine.setMidiNoteChance(trackId, clipId, noteId, static_cast<float>(static_cast<double>(given.getProperty("chance", 1.0))));
}

cydaw::base::Value expressionVar(const std::vector<Engine::NoteExpressionPoint>& points)
{
    cydaw::base::Array<cydaw::base::Value> values;
    for (const auto& point : points)
        values.add(point.bend != 0.0f ? cydaw::base::Array<cydaw::base::Value> { point.position, point.value, point.bend }
                                      : cydaw::base::Array<cydaw::base::Value> { point.position, point.value });
    return values;
}

} // namespace

// Validate the full batch before allocating engine IDs or changing the track.
base::Value appendScore(Studio& studio, std::uint64_t trackId, const base::Value& input)
{
    const auto* list = input.getArray();
    if (!list || list->isEmpty() || list->size() > 512)
        return fail("Provide 1 to 512 clips per track");
    const auto between = [](const base::Value& v, double low, double high) {
        return numeric(v) && static_cast<double>(v) >= low && static_cast<double>(v) <= high;
    };
    std::vector<Engine::MidiClip> clips;
    int total = 0;
    for (const auto& item : *list) {
        const auto location = "clips[" + base::Text(static_cast<int>(clips.size())) + "]";
        auto& clip = clips.emplace_back();
        clip.name = item["name"].toString().trim();
        if (!item["name"].isString() || clip.name.isEmpty() || clip.name.length() > 120
            || !between(item["startBeats"], 0, 100000) || !between(item["lengthBeats"], 0.25, 10000))
            return fail(location + " requires a name, startBeats and lengthBeats");
        clip.startBeats = static_cast<double>(item["startBeats"]);
        clip.lengthBeats = static_cast<double>(item["lengthBeats"]);
        const auto* notes = item["notes"].getArray();
        if (!notes || notes->size() > 16384 - total)
            return fail(location + ".notes must be an array, up to 16384 notes per batch");
        total += notes->size();
        for (const auto& spec : *notes) {
            const auto where = location + ".notes[" + base::Text(static_cast<int>(clip.notes.size())) + "]";
            auto& note = clip.notes.emplace_back();
            if (!between(spec["note"], 0, 127) || std::floor(double(spec["note"])) != double(spec["note"])
                || !between(spec["start"], 0, clip.lengthBeats)
                || !between(spec["length"], 0.03125, clip.lengthBeats)
                || !between(spec["velocity"], 0.01, 1) || !between(spec.getProperty("chance", 1.0), 0, 1))
                return fail(where + " requires note 0..127, start, length >= 1/32 beat and velocity 0.01..1");
            note.noteNumber = static_cast<int>(spec["note"]);
            note.startBeats = static_cast<double>(spec["start"]);
            note.durationBeats = static_cast<double>(spec["length"]);
            if (note.startBeats + note.durationBeats > clip.lengthBeats + 1.e-9)
                return fail(where + " ends outside its clip");
            note.velocity = static_cast<float>(double(spec["velocity"]));
            note.chance = static_cast<float>(numberOf(spec, "chance", 1));
            using Curve = Engine::NoteCurve;
            for (const auto& [key, curve] : { std::pair{"pitch", Curve::pitch}, std::pair{"gain", Curve::gain},
                    std::pair{"timbre", Curve::timbre}, std::pair{"pressure", Curve::pressure}, std::pair{"pan", Curve::pan} }) {
                if (!spec.hasProperty(key))
                    continue;
                const auto* points = spec[key].getArray();
                if (!points)
                    return fail(where + "." + key + " requires an array of points");
                const auto [low, high] = Engine::noteCurveRange(curve);
                double previous = 0;
                for (const auto& point : *points) {
                    const auto* values = point.getArray();
                    if (!values || (values->size() != 2 && values->size() != 3)
                        || !between((*values)[0], previous, 1) || !between((*values)[1], low, high)
                        || (values->size() == 3 && !between((*values)[2], -1, 1)))
                        return fail(where + "." + key + " requires ordered [position, value, optional bend] within range");
                    previous = static_cast<double>((*values)[0]);
                }
                Engine::noteCurveOf(note, curve) = expressionFrom(spec[key]);
            }
        }
    }
    const auto ids = studio.engine().appendMidiClips(trackId, std::move(clips));
    if (ids.empty())
        return fail("Cannot add clips to this track while recording or after removal");
    studio.markDirty();
    base::Array<base::Value> added;
    for (const auto id : ids)
        added.add(idOf(id));
    auto result = object();
    set(result, "clipIds", added);
    set(result, "notesAdded", total);
    return ok(result);
}

cydaw::base::Value Commands::onNotes()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    if (!track->midi)
        return fail("\"" + text("track") + "\" is an audio track; notes go on MIDI tracks");
    if (command_ == "add_midi_clips")
        return appendScore(studio_, track->id, request_["clips"]);
    const auto clipName = text("clip").trim();
    const auto clipIdText = text("clipId").trim();
    if (request_.hasProperty("clipId") && (clipIdText.isEmpty() || clipName.isNotEmpty()))
        return fail("Use either a nonempty clipId or a clip name");
    const auto matchesClip = [&](const auto& clip) {
        return (clipIdText.isEmpty() || idOf(clip.id).toString() == clipIdText)
            && (clipName.isEmpty() || clip.name.equalsIgnoreCase(clipName));
    };
    if (command_ == "list_notes") {
        const auto info = midiInfo(track->id);
        if (!info)
            return fail("the track is gone");
        cydaw::base::Array<cydaw::base::Value> clips;
        for (const auto& clip : info->clips) {
            if (!matchesClip(clip))
                continue;
            cydaw::base::Array<cydaw::base::Value> entries;
            for (const auto& note : clip.notes) {
                auto entry = object();
                set(entry, "id", idOf(note.id));
                set(entry, "note", note.noteNumber);
                set(entry, "start", note.startBeats);
                set(entry, "length", note.durationBeats);
                set(entry, "velocity", note.velocity);
                if (!note.pitch.empty())
                    set(entry, "pitch", expressionVar(note.pitch));
                if (!note.gain.empty())
                    set(entry, "gain", expressionVar(note.gain));
                if (!note.timbre.empty())
                    set(entry, "timbre", expressionVar(note.timbre));
                if (!note.pressure.empty())
                    set(entry, "pressure", expressionVar(note.pressure));
                if (!note.pan.empty())
                    set(entry, "pan", expressionVar(note.pan));
                if (note.chance < 1.0f)
                    set(entry, "chance", note.chance);
                entries.add(entry);
            }
            auto clipEntry = object();
            set(clipEntry, "id", idOf(clip.id));
            set(clipEntry, "name", clip.name);
            set(clipEntry, "startBeats", clip.startBeats);
            set(clipEntry, "lengthBeats", clip.lengthBeats);
            // Where it plays and loops, in its own beats (an end of 0: its
            // length).
            set(clipEntry, "playStartBeats", clip.playStartBeats);
            set(clipEntry, "playEndBeats", clip.playEndBeats);
            set(clipEntry, "loopStartBeats", clip.loopStartBeats);
            set(clipEntry, "loopEndBeats", clip.loopEndBeats);
            set(clipEntry, "looping", clip.looping);
            set(clipEntry, "scene", clip.launcherScene);
            // How long each turn of its loop is in the arrangement, when it
            // is longer than it (0: it plays through once).
            set(clipEntry, "turnBeats", clip.launcherScene < 0 ? clip.turnBeats() : 0.0);
            if (!clip.lanes.empty())
                set(clipEntry, "lanes", lanesToVar(clip.lanes));
            set(clipEntry, "notes", entries);
            clips.add(clipEntry);
        }
        auto result = object();
        set(result, "track", info->name);
        set(result, "clips", clips);
        return ok(result);
    }
    if (command_ == "clear_notes") {
        const auto info = midiInfo(track->id);
        if (!info)
            return fail("the track is gone");
        auto cleared = 0;
        bool matched = false;
        for (const auto& clip : info->clips)
            if (matchesClip(clip)) {
                matched = true;
                cleared += static_cast<int>(clip.notes.size());
                engine_.clearMidiNotes(track->id, clip.id);
            }
        if (!matched && clipIdText.isNotEmpty())
            return fail("Unknown clipId on this track. Use list_notes to find the current clip");
        studio_.markDirty();
        auto result = object();
        set(result, "cleared", cleared);
        return ok(result);
    }
    // add_notes: into the clip named, the first one, or a new one.
    const auto* list = request_.getProperty("notes", cydaw::base::Value()).getArray();
    if (list == nullptr || list->isEmpty())
        return fail("notes must be a non-empty array of {note, start, length, velocity}");
    auto info = midiInfo(track->id);
    if (!info)
        return fail("the track is gone");
    auto clip = midiClipNamed(*info, clipName);
    if (clipIdText.isNotEmpty()) {
        const auto found = std::find_if(info->clips.begin(), info->clips.end(), matchesClip);
        if (found == info->clips.end())
            return fail("Unknown clipId on this track. Use list_notes to find the current clip");
        clip = *found;
    }
    if (!clip) {
        auto lastEnd = 0.0;
        for (const auto& note : *list)
            lastEnd = std::max(lastEnd, numberOf(note, "start", 0.0) + numberOf(note, "length", 1.0));
        const auto lengthBeats = number("lengthBeats", std::max(4.0, std::ceil(lastEnd / 4.0) * 4.0));
        const auto clipId = engine_.addMidiClip(track->id,
                                                clipName.isNotEmpty() ? clipName : app::tr("midi.clip") + " 1",
                                                0.0, lengthBeats);
        if (clipId == 0)
            return fail("the clip could not be created");
        info = midiInfo(track->id);
        if (!info)
            return fail("the track is gone");
        for (const auto& candidate : info->clips)
            if (candidate.id == clipId)
                clip = candidate;
    }
    if (!clip)
        return fail("no clip named \"" + clipName + "\" on that track");
    auto added = 0;
    for (const auto& note : *list) {
        const auto pitch = static_cast<int>(numberOf(note, "note", -1.0));
        if (pitch < 0 || pitch > 127)
            continue;
        const auto noteId = engine_.addMidiNote(track->id, clip->id, pitch, std::max(0.0, numberOf(note, "start", 0.0)),
                                                std::max(0.01, numberOf(note, "length", 1.0)),
                                                static_cast<float>(cydaw::base::limit(0.01, 1.0, numberOf(note, "velocity", 0.8))));
        if (noteId == 0)
            continue;
        ++added;
        if (note.hasProperty("pitch") || note.hasProperty("gain"))
            (void) engine_.setMidiNoteExpression(track->id, clip->id, noteId, expressionFrom(note.getProperty("pitch", cydaw::base::Value())),
                                                 expressionFrom(note.getProperty("gain", cydaw::base::Value())));
        noteExtras(engine_, track->id, clip->id, noteId, note);
    }
    // The track written to is the one shown, as a MIDI recording expects.
    ui_.selectTrack(track->ref());
    studio_.markDirty();
    auto total = 0;
    if (const auto after = midiInfo(track->id))
        for (const auto& candidate : after->clips)
            if (candidate.id == clip->id)
                total = static_cast<int>(candidate.notes.size());
    auto result = object();
    set(result, "clip", clip->name);
    set(result, "clipId", idOf(clip->id));
    set(result, "added", added);
    set(result, "notesInClip", total);
    return ok(result);
}

cydaw::base::Value Commands::onEditNotes()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    if (!track->midi)
        return fail("\"" + text("track") + "\" is an audio track");
    const auto info = midiInfo(track->id);
    if (!info)
        return fail("the track is gone");
    const auto clipName = text("clip").trim();
    if (command_ == "set_midi_clip") {
        const auto clip = midiClipNamed(*info, clipName);
        if (!clip)
            return fail("no clip on that track"
                        + (clipName.isNotEmpty() ? " named \"" + clipName + "\"" : cydaw::base::Text()));
        const auto looping = has("looping") ? flag("looping", false) : clip->looping;
        auto applied = true;
        // {scene}: into that launcher slot (-1: back into the arrangement,
        // at startBeats).
        if (has("scene")) {
            const auto scene = static_cast<int>(number("scene", -1.0));
            if (scene >= Engine::maximumLauncherScenes)
                return fail("scene is 0 to " + cydaw::base::Text(Engine::maximumLauncherScenes - 1));
            if (scene >= 0 && scene != clip->launcherScene && studio_.slotHasClip(TrackRef { true, 0, track->id }, scene))
                return fail("that launcher slot holds a clip already");
            applied = engine_.setMidiClipLauncherScene(track->id, clip->id, std::max(-1, scene));
        }
        if (applied && has("startBeats"))
            applied = engine_.setMidiClipStartBeats(track->id, clip->id, number("startBeats", clip->startBeats));
        if (applied && (has("name") || has("colour")))
            applied = engine_.setMidiClipPresentation(track->id, clip->id, text("name"), colourFrom(text("colour")));
        if ((has("lengthBeats") || has("loopStartBeats") || has("loopEndBeats") || (has("looping") && looping != clip->looping))
            && (has("scene") ? static_cast<int>(number("scene", -1.0)) : clip->launcherScene) < 0) {
            // The arrangement's: its right edge, and its loop anywhere in its
            // content; longer than its loop, it repeats it.
            const auto length = std::max(0.25, number("lengthBeats", clip->lengthBeats));
            const auto end = clip->loopEndBeats > clip->loopStartBeats ? clip->loopEndBeats : clip->lengthBeats;
            const auto from = number("loopStartBeats", clip->loopStartBeats);
            applied = engine_.setMidiClipTimelineBounds(track->id, clip->id, length, 0.0, length, from,
                                                        std::max(from + 0.03125, number("loopEndBeats", end)), looping);
        } else if (has("lengthBeats") || has("loopStartBeats") || has("loopEndBeats")) {
            const auto length = std::max(0.25, number("lengthBeats", clip->lengthBeats));
            const auto loopStart = std::clamp(number("loopStartBeats", clip->loopStartBeats), 0.0, length - 0.25);
            const auto kept = has("lengthBeats") || clip->loopEndBeats <= 0.0 ? length : clip->loopEndBeats;
            applied = engine_.setMidiClipTimelineBounds(track->id, clip->id, length,
                                                        std::min(clip->playStartBeats, length - 0.25), length,
                                                        loopStart, std::clamp(number("loopEndBeats", kept), loopStart, length), looping);
        } else if (has("looping")) {
            applied = engine_.setMidiClipLooping(track->id, clip->id, looping);
        }
        if (!applied)
            return fail("the clip refused those bounds");
        studio_.markDirty();
        auto result = object();
        if (const auto after = midiInfo(track->id))
            for (const auto& candidate : after->clips)
                if (candidate.id == clip->id) {
                    set(result, "name", candidate.name);
                    set(result, "startBeats", candidate.startBeats);
                    set(result, "scene", candidate.launcherScene);
                    set(result, "lengthBeats", candidate.lengthBeats);
                    set(result, "looping", candidate.looping);
                    set(result, "loopStartBeats", candidate.loopStartBeats);
                    set(result, "loopEndBeats", candidate.loopEndBeats);
                    set(result, "colour", colourText(candidate.colour));
                }
        return ok(result);
    }
    auto touched = 0;
    if (command_ == "update_notes") {
        const auto* changes = request_.getProperty("notes", cydaw::base::Value()).getArray();
        if (changes == nullptr || changes->isEmpty())
            return fail("notes must be a non-empty array of {id, note, start, length, velocity}");
        for (const auto& change : *changes) {
            const auto noteId = idFrom(change.getProperty("id", cydaw::base::Value()));
            for (const auto& clip : info->clips)
                for (const auto& note : clip.notes)
                    if (note.id == noteId
                        && engine_.updateMidiNote(
                            track->id, clip.id, noteId,
                            cydaw::base::limit(0, 127, static_cast<int>(numberOf(change, "note", note.noteNumber))),
                            // (An arrangement clip keeps notes before its left edge.)
                            clip.launcherScene >= 0 ? std::max(0.0, numberOf(change, "start", note.startBeats))
                                                    : numberOf(change, "start", note.startBeats),
                            std::max(0.01, numberOf(change, "length", note.durationBeats)),
                            static_cast<float>(cydaw::base::limit(0.01, 1.0, numberOf(change, "velocity", note.velocity))))) {
                        ++touched;
                        // An expression given replaces the note's ([]: none).
                        if (change.hasProperty("pitch") || change.hasProperty("gain"))
                            (void) engine_.setMidiNoteExpression(
                                track->id, clip.id, noteId,
                                change.hasProperty("pitch") ? expressionFrom(change.getProperty("pitch", cydaw::base::Value())) : note.pitch,
                                change.hasProperty("gain") ? expressionFrom(change.getProperty("gain", cydaw::base::Value())) : note.gain);
                        noteExtras(engine_, track->id, clip.id, noteId, change);
                    }
        }
    } else {
        const auto* ids = request_.getProperty("ids", cydaw::base::Value()).getArray();
        const auto ranged = has("from") || has("to");
        if ((ids == nullptr || ids->isEmpty()) && !ranged)
            return fail("give ids, or a from/to range in beats");
        const auto from = number("from", -1.0e9);
        const auto to = number("to", 1.0e9);
        for (const auto& clip : info->clips) {
            if (clipName.isNotEmpty() && !clip.name.equalsIgnoreCase(clipName))
                continue;
            for (const auto& note : clip.notes) {
                auto remove = false;
                if (ids != nullptr)
                    for (const auto& id : *ids)
                        if (idFrom(id) == note.id)
                            remove = true;
                if (ranged && ids == nullptr && note.startBeats >= from && note.startBeats < to)
                    remove = true;
                if (remove && engine_.removeMidiNote(track->id, clip.id, note.id))
                    ++touched;
            }
        }
    }
    studio_.markDirty();
    auto result = object();
    set(result, command_ == "update_notes" ? "updated" : "removed", touched);
    return ok(result);
}

cydaw::base::Value Commands::onAddMidiClip()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    if (!track->midi) {
        // An audio track's MIDI clips: on its companion instrument (made: the
        // track becomes hybrid).
        const auto part = track->master || track->bus ? std::nullopt : studio_.makePartFor(track->ref(), true);
        if (!part)
            return fail("that track takes no MIDI clip");
        track = remoteOf(*part);
    }
    // {scene}: in that launcher slot; else in the arrangement at startBeats.
    const auto colour = colourFrom(text("colour"));
    const auto scene = has("scene") ? static_cast<int>(number("scene", -1.0)) : -1;
    if (scene >= Engine::maximumLauncherScenes)
        return fail("scene is 0 to " + cydaw::base::Text(Engine::maximumLauncherScenes - 1));
    if (scene >= 0 && studio_.slotHasClip(TrackRef { true, 0, track->id }, scene))
        return fail("that launcher slot holds a clip already");
    const auto clipId = engine_.addMidiClip(track->id, text("name").isNotEmpty() ? text("name") : app::tr("midi.clip"),
                                            std::max(0.0, number("startBeats", 0.0)),
                                            std::max(0.25, number("lengthBeats", 16.0)), flag("looping", false),
                                            colour != 0 ? colour : 0xff4fd3aeu, std::max(-1, scene));
    if (clipId == 0)
        return fail("the clip could not be created");
    // {loopBeats}: a loop of that length, repeated until the clip's end.
    if (const auto turn = number("loopBeats", 0.0); turn > 0.0) {
        const auto length = std::max(0.25, number("lengthBeats", 16.0));
        (void) engine_.setMidiClipTimelineBounds(track->id, clipId, length, 0.0, length, 0.0,
                                                 scene >= 0 ? std::min(turn, length) : turn, true);
    }
    studio_.markDirty();
    auto result = object();
    set(result, "clipId", idOf(clipId));
    set(result, "scene", std::max(-1, scene));
    return ok(result);
}

cydaw::base::Value Commands::onRemoveClip()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    if (track->midi) {
        const auto info = midiInfo(track->id);
        const auto clip = info ? midiClipNamed(*info, text("clip").trim()) : std::nullopt;
        if (!clip)
            return fail("no such clip on that track");
        if (clip->launcherScene >= 0 ? !studio_.clearSlot(TrackRef { true, 0, track->id }, clip->launcherScene)
                                     : !engine_.removeMidiClip(track->id, clip->id))
            return fail("the clip could not be removed");
        studio_.markDirty();
        return ok(describeTracks());
    }
    const auto clipId = idFrom(request_.getProperty("clipId", cydaw::base::Value()));
    if (clipId == 0 || !engine_.removeAudioClip(track->index, clipId))
        return fail("no audio clip with that id; list_audio_clips gives them");
    studio_.markDirty();
    return ok(describeAudioClips(track->index));
}

cydaw::base::Value Commands::onExportMidi()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    if (!track->midi)
        return fail("MIDI export takes a MIDI track");
    const auto info = midiInfo(track->id);
    const auto clip = info ? midiClipNamed(*info, text("clip").trim()) : std::nullopt;
    if (!clip)
        return fail("no such clip on that track");
    const auto file = fileFor(text("file")).withFileExtension("mid");
    if (!file.getParentDirectory().createDirectory())
        return fail("no folder for " + file.getFullPathName());
    if (const auto written = engine_.exportMidiClipToFile(track->id, clip->id, file); written.failed())
        return fail(written.getErrorMessage());
    auto result = object();
    set(result, "path", file.getFullPathName());
    set(result, "notes", static_cast<int>(clip->notes.size()));
    return ok(result);
}

cydaw::base::Value Commands::onImportMidi()
{
    const auto file = fileFor(text("file"));
    if (!file.existsAsFile())
        return fail("no MIDI file at " + file.getFullPathName());
    Engine::MidiFileImportSummary summary;
    if (const auto imported = engine_.importMidiFile(file, summary, true); imported.failed())
        return fail(imported.getErrorMessage());
    // The new tracks get a graph and an instrument, as the File menu does.
    for (const auto id : summary.trackIds) {
        (void) studio_.adoptMidiTrack(id, {});
        (void) studio_.insertDevice(TrackRef { true, 0, id }, "opale-instrument");
    }
    studio_.markDirty();
    if (!summary.trackIds.empty())
        ui_.selectTrack(TrackRef { true, 0, summary.trackIds.front() });
    auto result = describeTracks();
    set(result, "tracksAdded", static_cast<int>(summary.trackIds.size()));
    return ok(result);
}

// ---- Devices and graphs -------------------------------------------------------------------------

cydaw::base::Value Commands::onListDevices()
{
    cydaw::base::Array<cydaw::base::Value> entries;
    for (const auto& device : catalogueGraph().deviceCatalogue()) {
        auto entry = object();
        set(entry, "key", device.key);
        set(entry, "name", device.name);
        set(entry, "kind", device.kind);
        set(entry, "category", device.category);
        set(entry, "description", device.description);
        set(entry, "instrument", device.soundSource);
        set(entry, "input", device.input);
        set(entry, "output", device.output);
        entries.add(entry);
    }
    auto result = object();
    set(result, "devices", entries);
    set(result, "hint", "nothing of the track is removed: an effect or a whole chain (kind preset) goes"
                        " after what is there; an instrument (MIDI tracks) in place of the one it plays,"
                        " its effects kept");
    return ok(result);
}

cydaw::base::Value Commands::onInsertDevice()
{
    const auto key = text("key").trim();
    const auto kind = text("kind").trim();
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    const auto target = graphTarget(*track);
    if (!target)
        return noGraph();
    auto& graph = target->graph();
    const auto catalogue = graph.deviceCatalogue();
    const auto device = std::find_if(catalogue.begin(), catalogue.end(),
                                     [&](const auto& entry) { return entry.key == key && (kind.isEmpty() || entry.kind == kind); });
    if (device == catalogue.end())
        return fail("no device with key \"" + key + "\"; list_devices gives them");
    if (!track->midi && device->soundSource)
        return fail("\"" + key + "\" is an instrument; put it on a MIDI track");
    if (track->bus && device->kind == "preset" && device->input != "audio")
        return fail("\"" + key + "\" does not process audio; a bus takes effects");
    // Nothing of the track is taken away: a whole chain of effects goes after
    // what is there, as one card ({replace: true}: in its place); an
    // instrument takes the place of the one it plays, the effects after it
    // kept; a card with an input is spliced before the output; a source — an
    // LFO, an oscillator — is placed free, to be cabled by modulate.
    // A MIDI card (an arpeggiator, chords…) goes before the instrument,
    // after the MIDI cards already there.
    const auto notes = device->input == "midi" && device->output == "midi";
    if (notes && !track->midi)
        return fail("\"" + key + "\" works on notes; put it on a MIDI track");
    // A synth's own card (Opale's, Prisme's) on an instrument track: its
    // whole instrument, in place of the one it plays (as the device panel).
    // An instrument too: as the device panel puts it (a loose synth card
    // cleared, a container's pads made).
    // An explicit module choice follows the device browser. A bare key
    // still selects the original preset for existing control scripts.
    if (kind == "module" || key == engine::external_synth::typeKey || (track->midi && !track->master && !track->bus
        && ((device->kind == "preset" && device->soundSource) || (device->kind != "preset" && Studio::instrumentOfCard(key).isNotEmpty())))) {
        if (const auto inserted = studio_.insertDevice(track->ref(), key); inserted.failed())
            return fail(key + ": " + inserted.getErrorMessage());
        return ok(graphSummary(*target));
    }
    if (device->kind == "preset" && !device->soundSource) {
        const auto added = flag("replace", false) ? studio_.applyFactoryChain(track->ref(), key) : studio_.addFactoryChain(track->ref(), key);
        return added.failed() ? fail(key + ": " + added.getErrorMessage()) : ok(graphSummary(*target));
    }
    auto applied = device->kind == "preset"  ? graph.replaceInstrument(key)
                   : notes                   ? graph.insertNodeBeforeInstrument(key)
                   : device->input == "none" ? graph.insertNode(key)
                                             : graph.insertNodeBeforeOutput(key);
    if (applied.failed() && device->kind != "preset")
        applied = graph.insertFactoryDevice(key);
    if (applied.failed())
        return fail(key + ": " + applied.getErrorMessage()
                    + (track->midi && graph.editorConnections().empty() ? cydaw::base::Text(" (that track has no instrument yet: insert one first)")
                                                                        : cydaw::base::Text()));
    graph_layout::arrange(graph);
    commitGraph(*target, true);
    return ok(graphSummary(*target));
}

cydaw::base::Value Commands::onParameters()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    const auto target = graphTarget(*track);
    if (!target)
        return noGraph();
    auto& graph = target->graph();
    if (command_ == "set_parameter") {
        const auto key = text("key").trim();
        if (!has("value"))
            return fail("value is required");
        if (!graph.setGraphInterfaceParameter(key, number("value", 0.0)))
            return fail("no published parameter \"" + key + "\" on that track; list_parameters gives the keys");
        commitGraph(*target, false);
    }
    cydaw::base::Array<cydaw::base::Value> entries;
    const auto interfaceState = graph.graphInterfaceState();
    for (const auto& parameter : interfaceState.parameters) {
        if (studio_.externalSynths().unused(target->track.value_or(TrackRef {}), parameter.key))
            continue;
        auto entry = object();
        set(entry, "key", parameter.key);
        set(entry, "label", studio_.externalSynths().label(target->track.value_or(TrackRef {}), parameter.key, parameter.label));
        set(entry, "value", parameter.value);
        set(entry, "minimum", parameter.minimum);
        set(entry, "maximum", parameter.maximum);
        set(entry, "unit", parameter.unit);
        entries.add(entry);
    }
    auto result = object();
    set(result, "parameters", entries);
    return ok(result);
}

cydaw::base::Value Commands::targetOrFail(std::optional<GraphTarget>& target)
{
    const auto named = text("track").trim();
    if (named.equalsIgnoreCase("workshop") || named.equalsIgnoreCase("atelier")) {
        auto* slot = studio_.workshopGraph();
        if (slot == nullptr)
            return fail("the workshop has no device; workshop {action: \"new\"} makes one");
        GraphTarget made;
        made.slot = slot;
        made.workshop = true;
        target = made;
        return {};
    }
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    target = graphTarget(*track);
    if (!target)
        return noGraph();
    // "graph": "modulation": the track's value graph (what moves its
    // parameters), edited as any other.
    if (text("graph").equalsIgnoreCase("modulation")) {
        auto* slot = studio_.modulationGraphFor(track->ref());
        if (slot == nullptr)
            return fail("only an audio track has a modulation graph");
        target->slot = slot;
    }
    return {};
}

// The sampler: factory instruments, sample maps, SFZ.
cydaw::base::Value Commands::onSampler()
{
    const auto trackResult = [this](const TrackRef& track) {
        ui_.selectTrack(track);
        auto result = object();
        set(result, "track", studio_.trackName(track));
        set(result, "trackId", std::to_string(studio_.routingKey(track)));
        const auto card = studio_.samplerCardOf(track);
        set(result, "nodeId", static_cast<std::int64_t>(card));
        if (const auto* slot = studio_.graphFor(track))
            set(result, "description", app::describeSamplerMap(slot->graph().nodeSamplerJson(card)));
        return result;
    };
    if (command_ == "factory_instruments") {
        // The instruments CyDAW ships (Factory/catalogue.json).
        cydaw::base::Array<cydaw::base::Value> list;
        for (const auto& instrument : studio_.factoryInstruments()) {
            auto item = object();
            set(item, "key", instrument.key);
            set(item, "name", instrument.name);
            set(item, "category", instrument.categoryName);
            set(item, "range", instrument.range);
            set(item, "map", instrument.map.getFullPathName());
            if (instrument.model != cydaw::base::File())
                set(item, "model", instrument.model.getFullPathName());
            // Its samples still to download, and from which banks.
            set(item, "missingFiles", instrument.missingFiles);
            set(item, "missingBytes", instrument.missingBytes);
            set(item, "banks", cydaw::base::Value(instrument.banks));
            list.add(item);
        }
        auto result = object();
        set(result, "folder", app::factoryContentFolder().getFullPathName());
        set(result, "instruments", list);
        return ok(result);
    }
    if (command_ == "add_factory_instrument") {
        // {key, model, download, track}: a new instrument track playing it (its
        // samples, or its sound model), or on `track` in place of its
        // instrument (its effects kept); with `download`, its samples still
        // missing fetched too.
        cydaw::base::Text error;
        const auto model = static_cast<bool>(request_.getProperty("model", false));
        if (!model && flag("download", false)) {
            cydaw::base::Text ignored;
            (void) studio_.downloadFactoryInstrument(text("key"), ignored);
        }
        std::optional<TrackRef> onto;
        if (has("track")) {
            std::optional<RemoteTrack> target;
            if (auto problem = trackOrFail(target); !problem.isVoid())
                return problem;
            if (!target->midi)
                return fail("an instrument goes on an instrument (MIDI) track");
            onto = target->ref();
        }
        const auto track = studio_.addFactoryInstrument(text("key"), error, model, onto);
        if (!track)
            return fail(error);
        auto result = trackResult(*track);
        const auto missing = studio_.missingSamples(*track);
        set(result, "missingFiles", static_cast<int>(missing.files.size()));
        set(result, "missingBytes", missing.bytes);
        return ok(result);
    }
    if (command_ == "sampler_file") {
        // {file: .sfz | .cysampler, controllers: {"100": 127}}: the map it makes, read only
        // (no track, no sample decoded); an SFZ with these controllers at the start.
        cydaw::base::Text error;
        const auto file = fileFor(text("file"));
        std::map<int, double> controllers;
        if (const auto* given = request_.getProperty("controllers", {}).getDynamicObject())
            for (const auto& [name, value] : given->getProperties())
                controllers[name.toString().getIntValue()] = static_cast<double>(value);
        const auto json = file.hasFileExtension("sfz") ? app::samplerMapFromSfz(file, error, controllers)
                                                       : app::loadSamplerMapFile(file, error);
        if (!json.isObject())
            return fail(error);
        auto result = object();
        set(result, "map", json);
        set(result, "description", app::describeSamplerMap(json));
        return ok(result);
    }
    if (command_ == "new_sampler") {
        // {files: [audio...]}: a new sampler track, the files mapped by their names and pitch.
        cydaw::base::Array<cydaw::base::File> files;
        if (const auto* list = request_.getProperty("files", {}).getArray())
            for (const auto& item : *list)
                files.add(fileFor(item.toString()));
        cydaw::base::Text error;
        const auto track = studio_.newSamplerTrack(files, error);
        if (!track)
            return fail(error);
        return ok(trackResult(*track));
    }
    if (command_ == "load_sampler") {
        // {file: .sfz | .cysampler, track}: on that track's sampler, else a new track;
        // {file: a sound, track}: the one sample of that track's simple sampler.
        std::optional<TrackRef> on;
        if (has("track")) {
            std::optional<RemoteTrack> track;
            if (auto error = trackOrFail(track); !error.isVoid())
                return error;
            on = track->ref();
        }
        cydaw::base::Text error;
        const auto track = studio_.loadSamplerFile(fileFor(text("file")), on, error);
        if (!track)
            return fail(error);
        return ok(trackResult(*track));
    }
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    const auto ref = track->ref();
    const auto card = has("nodeId") ? static_cast<std::uint64_t>(static_cast<std::int64_t>(request_.getProperty("nodeId", 0)))
                                    : studio_.samplerCardOf(ref);
    const auto* slot = studio_.graphFor(ref);
    if (slot == nullptr || card == 0)
        return fail("that track has no sampler card");
    if (command_ == "sampler_map") {
        // {track, nodeId, map}: the card's zones; with "map", replaced (an edit, undoable).
        if (has("map")) {
            cydaw::base::Text error;
            if (!studio_.setSamplerMap(ref, card, request_.getProperty("map", {}), static_cast<bool>(request_.getProperty("applySettings", false)),
                                       error))
                return fail(error);
        }
        auto result = object();
        set(result, "nodeId", static_cast<std::int64_t>(card));
        set(result, "map", slot->graph().nodeSamplerJson(card));
        set(result, "description", app::describeSamplerMap(slot->graph().nodeSamplerJson(card)));
        return ok(result);
    }
    if (command_ == "sampler_controls") {
        // {track, nodeId, set: {"70": 100, "articulation": 25}}: an SFZ's controls on the card
        // (below 0: back where the instrument starts it), its articulations.
        const auto map = slot->graph().nodeSampler(card);
        auto* editable = studio_.graphFor(ref);
        if (map == nullptr || editable == nullptr)
            return fail("the sampler card holds no map");
        const auto prefix = "node." + cydaw::base::Text(static_cast<std::int64_t>(card)) + ".sampler.";
        cydaw::base::Array<cydaw::base::Value> problems;
        if (const auto* given = request_.getProperty("set", {}).getDynamicObject())
            for (const auto& [name, value] : given->getProperties()) {
                const auto key = name.toString();
                const auto controller = key.isNotEmpty() && key.containsOnly("0123456789") && key.getIntValue() < 128;
                if ((key != "articulation" && !controller)
                    || !editable->graph().editorSetParameter(prefix + (controller ? "cc" + key : key), static_cast<double>(value)))
                    problems.add("not a control: " + key);
            }
        const auto values = slot->graph().editorSamplerControls(card);
        auto result = object();
        set(result, "nodeId", static_cast<std::int64_t>(card));
        cydaw::base::Array<cydaw::base::Value> controls;
        for (const auto& control : map->controls) {
            const auto number = static_cast<std::size_t>(std::clamp(control.controller, 0, 127));
            const auto onCard = values ? values->controllers[number] : -1.0f;
            auto item = object();
            set(item, "cc", static_cast<int>(number));
            set(item, "label", cydaw::base::Text::fromUTF8(control.label.c_str()));
            set(item, "start", map->controllerStart[number]);
            set(item, "value", onCard >= 0.0f ? onCard : map->controllerStart[number]);
            set(item, "set", onCard >= 0.0f);
            controls.add(item);
        }
        set(result, "controls", controls);
        cydaw::base::Array<cydaw::base::Value> articulations;
        for (int key = 0; key < 128; ++key)
            if (map->keyswitchKeys[static_cast<std::size_t>(key)]) {
                auto item = object();
                set(item, "key", key);
                for (const auto& [labelled, name] : map->keyswitchLabels)
                    if (labelled == key)
                        set(item, "label", cydaw::base::Text::fromUTF8(name.c_str()));
                articulations.add(item);
            }
        set(result, "articulations", articulations);
        const auto chosen = values ? static_cast<int>(std::lround(values->articulation)) : -1;
        set(result, "articulation", engine::samplerKeyswitch(*map, chosen) ? chosen : map->keyswitchStart);
        auto releases = 0;
        auto ruled = 0;
        auto deferred = 0;
        for (const auto& zone : map->zones) {
            releases += zone.trigger == engine::SamplerTrigger::release ? 1 : 0;
            ruled += zone.rules.empty() ? 0 : 1;
            deferred += zone.sample != nullptr && zone.sample->asleep() ? 1 : 0;
        }
        set(result, "zones", static_cast<int>(map->zones.size()));
        set(result, "releaseZones", releases);
        set(result, "zonesWithRules", ruled);
        set(result, "deferred", deferred);
        set(result, "problems", problems);
        return ok(result);
    }
    // sampler_status {track, wait}: how far its samples are decoded (waiting up to `wait` seconds).
    const auto map = slot->graph().nodeSampler(card);
    if (map == nullptr)
        return fail("the sampler card holds no map");
    if (has("wait"))
        (void) app::SampleStore::instance().waitUntilReady(*map, static_cast<int>(number("wait", 10.0) * 1'000.0));
    auto ready = 0;
    auto failed = 0;
    auto deferred = 0;
    std::int64_t frames {};
    for (const auto& zone : map->zones) {
        if (zone.sample != nullptr && zone.sample->ready.load()) {
            ++ready;
            frames += zone.sample->frames;
        } else if (zone.sample == nullptr || zone.sample->failed.load()) {
            ++failed;
        } else if (zone.sample->asleep()) {
            ++deferred;
        }
    }
    const auto stats = app::SampleStore::instance().stats();
    auto result = object();
    set(result, "zones", static_cast<int>(map->zones.size()));
    set(result, "ready", ready);
    set(result, "failed", failed);
    // Zones the instrument does not reach with its settings now (a
    // microphone at zero, another articulation): decoded when they are.
    set(result, "deferred", deferred);
    set(result, "playable", ready + deferred + failed == static_cast<int>(map->zones.size()));
    // Its samples not downloaded yet.
    const auto missing = studio_.missingSamples(ref);
    set(result, "missingFiles", static_cast<int>(missing.files.size()));
    set(result, "missingBytes", missing.bytes);
    set(result, "seconds", static_cast<double>(frames) / 44'100.0);
    set(result, "storeLoaded", stats.loaded);
    set(result, "storePending", stats.pending);
    set(result, "storeMegabytes", static_cast<double>(stats.bytes) / 1.0e6);
    // Read from the disk: this map's long recordings (their heads in memory),
    // every track's: the rings playing now, the frames missed, rings refused.
    auto streamedZones = 0;
    std::int64_t heldBytes {};
    for (const auto& zone : map->zones)
        if (zone.sample != nullptr && zone.sample->ready.load() && zone.sample->streamed) {
            ++streamedZones;
            heldBytes += static_cast<std::int64_t>(zone.sample->pcm.size() * sizeof(std::int16_t));
        }
    auto& streams = engine::SampleStreams::instance();
    set(result, "streamedZones", streamedZones);
    set(result, "streamedHeadMegabytes", static_cast<double>(heldBytes) / 1.0e6);
    set(result, "storeStreamed", stats.streamed);
    set(result, "streamsBusy", streams.busy());
    set(result, "streamUnderruns", static_cast<std::int64_t>(streams.underruns.load()));
    set(result, "streamsRefused", static_cast<std::int64_t>(streams.refused.load()));
    return ok(result);
}

// banks {action: list | download | cancel | remove | reload, bank, instrument, count, wait}:
// the sound banks CyDAW knows, what of them is here, their download.
cydaw::base::Value Commands::onBanks()
{
    auto& banks = studio_.banks();
    const auto action = text("action").isNotEmpty() ? text("action") : cydaw::base::Text("list");
    const auto bank = text("bank");
    if (action == "reload") {
        banks.loadRegistry();
        banks.forgetDisk();
    } else if (action == "download") {
        if (has("instrument")) {
            cydaw::base::Text error;
            if (!studio_.downloadFactoryInstrument(text("instrument"), error))
                return fail(error);
        } else {
            if (banks.find(bank) == nullptr)
                return fail("no bank \"" + bank + "\"");
            const auto missing = banks.missingOfBank(bank);
            if (!missing.empty())
                banks.download(banks.find(bank)->title, missing);
        }
    } else if (action == "cancel") {
        banks.cancel();
    } else if (action == "remove") {
        cydaw::base::Text error;
        if (!banks.remove(bank, error))
            return fail(error);
    } else if (action != "list") {
        return fail("unknown action \"" + action + "\"");
    }
    // Waiting for the downloads (their threads go on meanwhile).
    if (has("wait")) {
        const auto deadline = cydaw::base::Time::getMillisecondCounterHiRes() + number("wait", 30.0) * 1'000.0;
        while (banks.busy() && cydaw::base::Time::getMillisecondCounterHiRes() < deadline)
            cydaw::base::Thread::sleep(20);
    }
    auto result = object();
    set(result, "folder", app::banksFolder().getFullPathName());
    set(result, "registry", banks.registryFile().getFullPathName());
    cydaw::base::Array<cydaw::base::Value> list;
    for (const auto& entry : banks.banks()) {
        if (bank.isNotEmpty() && entry.id != bank && action == "list")
            continue;
        auto item = object();
        set(item, "id", entry.id);
        set(item, "title", entry.title);
        set(item, "author", entry.author);
        set(item, "licence", entry.licence);
        set(item, "repository", entry.repository);
        set(item, "generator", entry.generator);
        set(item, "files", entry.count);
        set(item, "bytes", entry.bytes);
        // What is here: counted now with `count`, else as last counted.
        if (flag("count", false)) {
            const auto missing = banks.missingOfBank(entry.id);
            set(item, "here", entry.count - static_cast<int>(missing.files.size()));
            set(item, "hereBytes", entry.bytes - missing.bytes);
        } else if (const auto disk = banks.onDisk(entry.id)) {
            set(item, "here", disk->count);
            set(item, "hereBytes", disk->bytes);
        }
        list.add(item);
    }
    set(result, "banks", list);
    const auto progress = banks.progress();
    auto running = object();
    set(running, "running", progress.running);
    set(running, "label", progress.label);
    set(running, "done", progress.done);
    set(running, "total", progress.total);
    set(running, "failed", progress.failed);
    set(running, "queued", progress.queued);
    set(running, "bytesDone", progress.bytesDone);
    set(running, "bytesTotal", progress.bytesTotal);
    set(running, "error", progress.error);
    set(result, "download", running);
    return ok(result);
}

// presets {track, nodeId | plugin, action: list | save | load | delete | rename | program, name,
// newName, index}: the presets of a track's card (nodeId), of its plug-in (plugin, an index), or
// of its whole chain (neither). A plug-in's own programs come too ("programs", "program"), and
// "program" chooses one (index).
// prism {track, nodeId?, init, set: {key: value}}: a Prisme card's settings by
// their keys ("a.position", "env2.decay", "m1.source"). A slot's source and
// destination may be given by name ("lfo1", "filter.cutoff"); init puts every
// setting back to its default first. Answers every value, the sources and the
// destinations by name.
cydaw::base::Value Commands::onPrism()
{
    namespace prism = engine::prism;
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    auto* slot = studio_.graphFor(track->ref());
    if (slot == nullptr)
        return fail("that track has no graph");
    auto& graph = slot->graph();
    std::uint64_t nodeId = has("nodeId") ? static_cast<std::uint64_t>(static_cast<std::int64_t>(request_.getProperty("nodeId", 0))) : 0;
    if (nodeId == 0)
        for (const auto& node : graph.editorNodes())
            if (node.typeKey == "prism-synth") {
                nodeId = node.id;
                break;
            }
    if (!graph.editorPrismValues(nodeId))
        return fail("no Prisme card on that track");
    // An oscillator's own table: a sound file made its table, or taken out.
    const auto oscillatorOf = [](const cydaw::base::Value& value) {
        const auto text = value.toString().toLowerCase();
        return text == "b" || text == "1" ? 1 : 0;
    };
    if (const auto* import = request_.getProperty("importTable", {}).getDynamicObject()) {
        cydaw::base::Text importError;
        if (!studio_.importPrismTable(track->ref(), nodeId, oscillatorOf(import->getProperty("osc")),
                                      cydaw::base::File(import->getProperty("file").toString()), importError))
            return fail(importError);
    }
    if (has("clearTable"))
        (void) studio_.clearPrismTable(track->ref(), nodeId, oscillatorOf(request_.getProperty("clearTable", {})));
    static const char* const sourceKeys[] = { "none",     "env1",     "env2",       "env3",      "env4",  "lfo1",   "lfo2",
                                              "lfo3",     "lfo4",     "velocity",   "note",      "modWheel", "aftertouch",
                                              "pitchBend", "macro1",  "macro2",     "macro3",    "macro4", "random" };
    static_assert(sizeof(sourceKeys) / sizeof(sourceKeys[0]) == static_cast<std::size_t>(prism::Source::count));
    const auto bindingOf = [nodeId](const int index) {
        return "node." + cydaw::base::Text(static_cast<std::int64_t>(nodeId)) + ".prism." + cydaw::base::Text(prism::parameter(index).key);
    };
    const auto current = [&graph, nodeId] { return *graph.editorPrismValues(nodeId); };
    cydaw::base::TextList problems;
    if (flag("init", false)) {
        const auto defaults = prism::defaultValues();
        const auto values = current();
        for (int index = 0; index < prism::parameterCount; ++index)
            if (values[static_cast<std::size_t>(index)] != defaults[static_cast<std::size_t>(index)])
                (void) graph.editorSetParameter(bindingOf(index), defaults[static_cast<std::size_t>(index)]);
    }
    if (const auto* settings = request_.getProperty("set", {}).getDynamicObject())
        for (const auto& property : settings->getProperties()) {
            const auto key = property.name.toString();
            const auto index = prism::parameterIndex(key.toStdString());
            if (index < 0) {
                problems.add("no setting \"" + key + "\"");
                continue;
            }
            auto number = 0.0;
            if (property.value.isString()) {
                const auto text = property.value.toString();
                auto found = -1;
                if (key.endsWith(".source")) {
                    for (int at = 0; at < static_cast<int>(prism::Source::count); ++at)
                        if (text == sourceKeys[at])
                            found = at;
                } else if (key.endsWith(".destination")) {
                    if (text == "none")
                        found = 0;
                    const auto& list = prism::destinations();
                    for (std::size_t at = 1; at < list.size(); ++at)
                        if (text == cydaw::base::Text(prism::parameter(list[at]).key))
                            found = static_cast<int>(at);
                } else {
                    // A choice by its English name ("Low pass 24", "Saw up").
                    const auto& choices = prism::parameter(index).choices;
                    for (std::size_t at = 0; at < choices.size(); ++at)
                        if (text.equalsIgnoreCase(cydaw::base::Text::fromUTF8(choices[at].second.c_str()))
                            || text.equalsIgnoreCase(cydaw::base::Text::fromUTF8(choices[at].first.c_str())))
                            found = static_cast<int>(at);
                }
                if (found < 0) {
                    problems.add("\"" + text + "\" is not a value of " + key);
                    continue;
                }
                number = found;
            } else {
                number = static_cast<double>(property.value);
            }
            (void) graph.editorSetParameter(bindingOf(index), prism::clampValue(index, static_cast<float>(number)));
        }
    auto result = object();
    set(result, "nodeId", static_cast<std::int64_t>(nodeId));
    auto values = object();
    const auto now = current();
    for (int index = 0; index < prism::parameterCount; ++index)
        if (auto* fields = values.getDynamicObject())
            fields->setProperty(cydaw::base::Identifier(prism::parameter(index).key), now[static_cast<std::size_t>(index)]);
    set(result, "values", values);
    cydaw::base::TextList sources;
    for (const auto* key : sourceKeys)
        sources.add(key);
    set(result, "sources", strings(sources));
    cydaw::base::TextList destinations;
    for (std::size_t at = 1; at < prism::destinations().size(); ++at)
        destinations.add(cydaw::base::Text(prism::parameter(prism::destinations()[at]).key));
    set(result, "destinations", strings(destinations));
    cydaw::base::TextList tables;
    for (int table = 0; table < prism::factoryTableCount(); ++table)
        tables.add(cydaw::base::Text(prism::factoryTableName(table)));
    set(result, "tables", strings(tables));
    // The oscillators' own tables (imported): name and frames.
    auto own = object();
    if (const auto ownTables = graph.nodePrismTables(nodeId))
        for (int oscillator = 0; oscillator < prism::oscillatorCount; ++oscillator)
            if (const auto& table = ownTables->oscillator[static_cast<std::size_t>(oscillator)]) {
                auto entry = object();
                set(entry, "name", cydaw::base::Text(table->name));
                set(entry, "frames", table->frameCount);
                set(own, oscillator == 0 ? "a" : "b", entry);
            }
    set(result, "ownTables", own);
    if (!problems.isEmpty())
        set(result, "problems", strings(problems));
    return ok(result);
}

// kick {track, nodeId?, init, set: {key: value}}: a Kick card's settings by
// their keys ("pitchStart", "decay"); a choice may be given by name ("Noise",
// "Tube"). init puts every setting back to its default first. Answers every
// value and what the kick is, measured off the speakers: its peak (dBFS), how
// long it lasts, the pitch it ends on.
// An instrument track's hardware synth (ExternalSynths::command).
cydaw::base::Value Commands::onExternalSynth()
{
    std::optional<RemoteTrack> track;
    if (has("track"))
        if (auto error = trackOrFail(track, true); !error.isVoid())
            return error;
    cydaw::base::Text error;
    const auto answer = studio_.externalSynths().command(track ? track->ref() : TrackRef {}, request_, error);
    return error.isNotEmpty() ? fail(error) : ok(answer);
}

cydaw::base::Value Commands::onKick()
{
    namespace kick = engine::kick;
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    auto* slot = studio_.graphFor(track->ref());
    if (slot == nullptr)
        return fail("that track has no graph");
    auto& graph = slot->graph();
    std::uint64_t nodeId = has("nodeId") ? static_cast<std::uint64_t>(static_cast<std::int64_t>(request_.getProperty("nodeId", 0))) : 0;
    if (nodeId == 0)
        for (const auto& node : graph.editorNodes())
            if (node.typeKey == "kick-synth") {
                nodeId = node.id;
                break;
            }
    if (!graph.editorKickValues(nodeId))
        return fail("no Kick card on that track");
    const auto bindingOf = [nodeId](const int index) {
        return "node." + cydaw::base::Text(static_cast<std::int64_t>(nodeId)) + ".kick." + cydaw::base::Text(kick::parameter(index).key);
    };
    const auto current = [&graph, nodeId] { return *graph.editorKickValues(nodeId); };
    cydaw::base::TextList problems;
    if (flag("init", false)) {
        const auto defaults = kick::defaultValues();
        const auto values = current();
        for (int index = 0; index < kick::parameterCount; ++index)
            if (values[static_cast<std::size_t>(index)] != defaults[static_cast<std::size_t>(index)])
                (void) graph.editorSetParameter(bindingOf(index), defaults[static_cast<std::size_t>(index)]);
    }
    if (const auto* settings = request_.getProperty("set", {}).getDynamicObject())
        for (const auto& property : settings->getProperties()) {
            const auto key = property.name.toString();
            const auto index = kick::parameterIndex(key.toStdString());
            if (index < 0) {
                problems.add("no setting \"" + key + "\"");
                continue;
            }
            auto number = 0.0;
            if (property.value.isString()) {
                const auto text = property.value.toString();
                auto found = -1;
                const auto& choices = kick::parameter(index).choices;
                for (std::size_t at = 0; at < choices.size(); ++at)
                    if (text.equalsIgnoreCase(cydaw::base::Text::fromUTF8(choices[at].second.c_str()))
                        || text.equalsIgnoreCase(cydaw::base::Text::fromUTF8(choices[at].first.c_str())))
                        found = static_cast<int>(at);
                if (found < 0) {
                    problems.add("\"" + text + "\" is not a value of " + key);
                    continue;
                }
                number = found;
            } else {
                number = static_cast<double>(property.value);
            }
            (void) graph.editorSetParameter(bindingOf(index), kick::clampValue(index, static_cast<float>(number)));
        }
    auto result = object();
    set(result, "nodeId", static_cast<std::int64_t>(nodeId));
    auto values = object();
    const auto now = current();
    for (int index = 0; index < kick::parameterCount; ++index)
        if (auto* fields = values.getDynamicObject())
            fields->setProperty(cydaw::base::Identifier(kick::parameter(index).key), now[static_cast<std::size_t>(index)]);
    set(result, "values", values);
    // The kick as the voice plays it at C2, full velocity, rendered here.
    const auto samples = kick::renderKick(now, 48'000.0);
    auto peak = 0.0f;
    auto energy = 0.0;
    for (const auto x : samples) {
        peak = std::max(peak, std::abs(x));
        energy += static_cast<double>(x) * x;
    }
    set(result, "peakDb", 20.0 * std::log10(std::max(1.0e-9f, peak)));
    set(result, "rmsDb", 10.0 * std::log10(std::max(1.0e-18, energy / std::max<std::size_t>(1, samples.size()))));
    set(result, "lengthMs", kick::lengthSeconds(now) * 1'000.0);
    set(result, "endHz", static_cast<double>(now[static_cast<std::size_t>(kick::pitchEnd)]));
    if (!problems.isEmpty())
        set(result, "problems", strings(problems));
    return ok(result);
}

cydaw::base::Value Commands::onSynth()
{
    namespace synth = engine::synth;
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    auto* slot = studio_.graphFor(track->ref());
    if (slot == nullptr)
        return fail("that track has no graph");
    auto& graph = slot->graph();
    // The card: by its id, or the track's first of the family (of that
    // model when one is named: "ambre").
    const auto wanted = has("model") ? synth::modelForPrefix(text("model").trim().toLowerCase().toStdString()) : synth::Model::none;
    if (has("model") && wanted == synth::Model::none)
        return fail("no synth model \"" + text("model") + "\"");
    std::uint64_t nodeId = has("nodeId") ? static_cast<std::uint64_t>(static_cast<std::int64_t>(request_.getProperty("nodeId", 0))) : 0;
    if (nodeId == 0)
        for (const auto& node : graph.editorNodes()) {
            const auto model = synth::modelForType(node.typeKey.toStdString());
            if (model != synth::Model::none && (wanted == synth::Model::none || model == wanted)) {
                nodeId = node.id;
                break;
            }
        }
    const auto found = graph.editorSynthValues(nodeId);
    if (!found || found->first == synth::Model::none)
        return fail("no synth of the family on that track");
    const auto model = found->first;
    const auto& info = synth::info(model);
    const auto bindingOf = [nodeId, &info, model](const int index) {
        return "node." + cydaw::base::Text(static_cast<std::int64_t>(nodeId)) + "." + cydaw::base::Text(info.prefix) + "."
               + cydaw::base::Text(synth::parameter(model, index).key);
    };
    const auto current = [&graph, nodeId] { return graph.editorSynthValues(nodeId)->second; };
    cydaw::base::TextList problems;
    if (flag("init", false)) {
        const auto defaults = synth::defaultValues(model);
        const auto values = current();
        for (int index = 0; index < synth::parameterCount(model); ++index)
            if (values[static_cast<std::size_t>(index)] != defaults[static_cast<std::size_t>(index)])
                (void) graph.editorSetParameter(bindingOf(index), defaults[static_cast<std::size_t>(index)]);
    }
    if (const auto* settings = request_.getProperty("set", {}).getDynamicObject())
        for (const auto& property : settings->getProperties()) {
            const auto key = property.name.toString();
            const auto index = synth::parameterIndex(model, key.toStdString());
            if (index < 0) {
                problems.add("no setting \"" + key + "\"");
                continue;
            }
            auto number = 0.0;
            if (property.value.isString()) {
                const auto text = property.value.toString();
                auto chosen = -1;
                const auto& choices = synth::parameter(model, index).choices;
                for (std::size_t at = 0; at < choices.size(); ++at)
                    if (text.equalsIgnoreCase(cydaw::base::Text::fromUTF8(choices[at].second.c_str()))
                        || text.equalsIgnoreCase(cydaw::base::Text::fromUTF8(choices[at].first.c_str())))
                        chosen = static_cast<int>(at);
                if (chosen < 0) {
                    problems.add("\"" + text + "\" is not a value of " + key);
                    continue;
                }
                number = chosen;
            } else if (property.value.isBool()) {
                number = static_cast<bool>(property.value) ? 1.0 : 0.0;
            } else {
                number = static_cast<double>(property.value);
            }
            (void) graph.editorSetParameter(bindingOf(index), synth::clampValue(model, index, static_cast<float>(number)));
        }
    auto result = object();
    set(result, "nodeId", static_cast<std::int64_t>(nodeId));
    set(result, "model", cydaw::base::Text(info.prefix));
    auto values = object();
    const auto now = current();
    for (int index = 0; index < synth::parameterCount(model); ++index)
        if (auto* fields = values.getDynamicObject())
            fields->setProperty(cydaw::base::Identifier(synth::parameter(model, index).key), now[static_cast<std::size_t>(index)]);
    set(result, "values", values);
    // Heard here, offline (nothing reaches the speakers): the notes held
    // `seconds`, then released and left to end.
    std::vector<int> notes;
    if (const auto* list = request_.getProperty("notes", {}).getArray())
        for (const auto& note : *list)
            notes.push_back(std::clamp(static_cast<int>(note), 0, 127));
    if (notes.empty())
        notes.push_back(std::clamp(static_cast<int>(number("note", 60.0)), 0, 127));
    constexpr auto rate = 48'000.0;
    const auto held = std::clamp(number("seconds", 1.0), 0.05, 10.0);
    const auto tail = std::clamp(number("tail", 2.0), 0.0, 20.0);
    const auto velocity = static_cast<float>(std::clamp(number("velocity", 1.0), 0.0, 1.0));
    const auto frames = static_cast<std::size_t>((held + tail) * rate);
    std::vector<float> left(frames, 0.0f);
    std::vector<float> right(frames, 0.0f);
    const engine::prism::Context context;
    synth::warmUp(model);
    for (const auto note : notes) {
        synth::Voice voice;
        voice.prepare(rate);
        voice.start(model, now, note, velocity, -1.0, rate);
        for (std::size_t at = 0; at < frames; at += 256) {
            if (static_cast<double>(at) >= held * rate && !voice.releasing())
                voice.release();
            const auto count = static_cast<int>(std::min<std::size_t>(256, frames - at));
            if (!voice.render(now, context, left.data() + at, right.data() + at, count, rate))
                break;
        }
    }
    auto peak = 0.0f;
    auto energy = 0.0;
    auto side = 0.0;
    std::size_t heldFrames = 0;
    for (std::size_t at = 0; at < frames; ++at) {
        peak = std::max({ peak, std::abs(left[at]), std::abs(right[at]) });
        if (static_cast<double>(at) < held * rate) {
            energy += 0.5 * (static_cast<double>(left[at]) * left[at] + static_cast<double>(right[at]) * right[at]);
            side += 0.25 * static_cast<double>(left[at] - right[at]) * (left[at] - right[at]);
            ++heldFrames;
        }
    }
    auto last = 0.0f;
    for (auto at = frames - std::min<std::size_t>(frames, static_cast<std::size_t>(0.1 * rate)); at < frames; ++at)
        last = std::max({ last, std::abs(left[at]), std::abs(right[at]) });
    const auto toDb = [](const double power) { return 10.0 * std::log10(std::max(1.0e-18, power)); };
    set(result, "peakDb", 20.0 * std::log10(std::max(1.0e-9f, peak)));
    set(result, "rmsDb", toDb(energy / static_cast<double>(std::max<std::size_t>(1, heldFrames))));
    // How much differs between the two sides (dB under the whole).
    set(result, "sideDb", toDb(side / static_cast<double>(std::max<std::size_t>(1, heldFrames)))
                              - toDb(energy / static_cast<double>(std::max<std::size_t>(1, heldFrames))));
    set(result, "endDb", 20.0 * std::log10(std::max(1.0e-9f, last)));
    if (!problems.isEmpty())
        set(result, "problems", strings(problems));
    return ok(result);
}

cydaw::base::Value Commands::onBatterie()
{
    namespace drum = engine::drum;
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    auto* slot = studio_.graphFor(track->ref());
    if (slot == nullptr)
        return fail("that track has no graph");
    auto& graph = slot->graph();
    std::uint64_t nodeId = has("nodeId") ? static_cast<std::uint64_t>(static_cast<std::int64_t>(request_.getProperty("nodeId", 0))) : 0;
    if (nodeId == 0)
        for (const auto& node : graph.editorNodes())
            if (node.typeKey == "batterie") {
                nodeId = node.id;
                break;
            }
    if (!graph.editorDrumValues(nodeId))
        return fail("no Batterie card on that track");
    const auto bindingOf = [nodeId](const int index) {
        return "node." + cydaw::base::Text(static_cast<std::int64_t>(nodeId)) + ".batterie." + cydaw::base::Text(drum::parameter(index).key);
    };
    cydaw::base::TextList problems;
    // A kit: by its number, its name or its instrument's key.
    if (has("kit")) {
        auto kit = -1;
        const auto wanted = request_.getProperty("kit", {});
        if (wanted.isString()) {
            for (std::size_t at = 0; at < drum::kits.size(); ++at)
                if (wanted.toString().equalsIgnoreCase(cydaw::base::Text::fromUTF8(drum::kits[at].french))
                    || wanted.toString().equalsIgnoreCase(drum::kits[at].english) || wanted.toString() == drum::kits[at].instrument)
                    kit = static_cast<int>(at);
        } else {
            kit = static_cast<int>(wanted);
        }
        cydaw::base::Text error;
        if (kit < 0 || kit >= static_cast<int>(drum::kits.size()))
            problems.add("no kit \"" + wanted.toString() + "\"");
        else if (!studio_.setBatterieKit(track->ref(), nodeId, kit, error))
            problems.add(error);
    }
    if (flag("init", false)) {
        const auto neutral = drum::neutralValues();
        const auto values = *graph.editorDrumValues(nodeId);
        for (int index = 0; index < drum::valueCount; ++index)
            if (index != drum::globalBase + drum::globalKit && values[static_cast<std::size_t>(index)] != neutral[static_cast<std::size_t>(index)])
                (void) graph.editorSetParameter(bindingOf(index), neutral[static_cast<std::size_t>(index)]);
    }
    if (const auto* settings = request_.getProperty("set", {}).getDynamicObject())
        for (const auto& property : settings->getProperties()) {
            const auto key = property.name.toString();
            const auto index = drum::parameterIndex(key.toStdString());
            if (index < 0 || index == drum::globalBase + drum::globalKit) {
                problems.add(index < 0 ? "no setting \"" + key + "\"" : "the kit is chosen by \"kit\"");
                continue;
            }
            const auto number = property.value.isBool() ? (static_cast<bool>(property.value) ? 1.0 : 0.0) : static_cast<double>(property.value);
            (void) graph.editorSetParameter(bindingOf(index), drum::clampValue(index, static_cast<float>(number)));
        }
    (void) studio_.publishGraph(track->ref(), true);
    auto result = object();
    set(result, "nodeId", static_cast<std::int64_t>(nodeId));
    const auto now = *graph.editorDrumValues(nodeId);
    auto values = object();
    for (int index = 0; index < drum::valueCount; ++index)
        if (auto* fields = values.getDynamicObject())
            fields->setProperty(cydaw::base::Identifier(drum::parameter(index).key), now[static_cast<std::size_t>(index)]);
    set(result, "values", values);
    const auto kit = std::clamp(static_cast<int>(std::lround(now[static_cast<std::size_t>(drum::globalBase + drum::globalKit)])), 0,
                                static_cast<int>(drum::kits.size()) - 1);
    set(result, "kit", cydaw::base::Text::fromUTF8(drum::kits[static_cast<std::size_t>(kit)].english));
    set(result, "kitInstrument", cydaw::base::Text(drum::kits[static_cast<std::size_t>(kit)].instrument));
    set(result, "zones", graph.nodeSamplerJson(nodeId).getProperty("zones", {}).size());
    cydaw::base::TextList kits;
    for (const auto& item : drum::kits)
        kits.add(item.english);
    set(result, "kits", strings(kits));
    cydaw::base::TextList grooves;
    for (const auto& groove : drum::grooves())
        grooves.add(cydaw::base::Text(groove.key));
    set(result, "grooves", strings(grooves));
    if (!problems.isEmpty())
        set(result, "problems", strings(problems));
    return ok(result);
}

cydaw::base::Value Commands::onGroove()
{
    namespace drum = engine::drum;
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    if (!track->midi)
        return fail("grooves go on MIDI tracks");
    const auto groove = drum::grooveIndex(text("name").trim().toStdString());
    if (groove < 0)
        return fail("no groove \"" + text("name") + "\"; batterie lists them");
    auto fill = -1;
    if (has("fill")) {
        fill = drum::grooveIndex(text("fill").trim().toStdString());
        if (fill < 0)
            return fail("no fill \"" + text("fill") + "\"");
    }
    cydaw::base::Text error;
    const auto clip = studio_.addGrooveClip(track->ref(), groove, static_cast<int>(number("bars", 4.0)), fill,
                                            has("startBeats") ? number("startBeats", 0.0) : -1.0, error);
    if (clip == 0)
        return fail(error);
    auto result = object();
    set(result, "clipId", idOf(clip));
    set(result, "hits", static_cast<int>(drum::grooveHits(groove, static_cast<int>(number("bars", 4.0)), fill).size()));
    return ok(result);
}

cydaw::base::Value Commands::onPresets()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    // "pad": a pad's or a layer's chain (an instrument container's).
    auto ref = track->ref();
    if (has("pad"))
        ref.pad = static_cast<int>(number("pad", -1.0));
    std::optional<Studio::PresetHolder> holder;
    std::optional<int> pluginIndex;
    auto wholeChain = false;
    PresetMenuCapture capture;
    PresetMenuApply apply;
    if (has("nodeId")) {
        const auto nodeId = static_cast<std::uint64_t>(static_cast<std::int64_t>(request_.getProperty("nodeId", 0)));
        holder = studio_.devicePresetHolder(ref, nodeId);
        capture = [this, ref, nodeId] { return studio_.devicePresetState(ref, nodeId); };
        apply = [this, ref, nodeId](const cydaw::base::Value& state, cydaw::base::Text& error) {
            return studio_.applyDevicePreset(ref, nodeId, state, error);
        };
    } else if (has("plugin")) {
        const auto index = static_cast<int>(number("plugin", 0.0));
        pluginIndex = index;
        holder = studio_.pluginPresetHolder(ref, index);
        capture = [this, ref, index] { return studio_.pluginPresetState(ref, index); };
        apply = [this, ref, index](const cydaw::base::Value& state, cydaw::base::Text& error) {
            return studio_.applyPluginPreset(ref, index, state, error);
        };
    } else {
        wholeChain = true;
        holder = studio_.chainPresetHolder(ref);
        capture = [this, ref] { return studio_.chainPresetState(ref); };
        apply = [this, ref](const cydaw::base::Value& state, cydaw::base::Text& error) { return studio_.applyChainPreset(ref, state, error); };
    }
    if (!holder)
        return fail("nothing with presets there");
    const auto action = text("action").isNotEmpty() ? text("action") : cydaw::base::Text("list");
    const auto name = text("name").trim();
    auto entries = presets::list(holder->kind, holder->target);
    const auto* entry = presets::find(entries, name);
    cydaw::base::Text error;
    if (action == "save") {
        if (!presets::save(holder->kind, holder->target, name, capture(), error))
            return fail(error);
        studio_.setPresetName(holder->key, name);
    } else if (action == "load") {
        if (entry == nullptr)
            return fail("no preset \"" + name + "\"");
        const auto state = presets::read(*entry, holder->kind, error);
        if (!state.isObject() || !apply(state, error))
            return fail(error);
        studio_.setPresetName(holder->key, entry->name);
    } else if (action == "delete") {
        if (entry == nullptr || !presets::remove(*entry, error))
            return fail(entry == nullptr ? "no preset \"" + name + "\"" : error);
    } else if (action == "rename") {
        if (entry == nullptr || !presets::rename(*entry, text("newName"), error))
            return fail(entry == nullptr ? "no preset \"" + name + "\"" : error);
    } else if (action == "program" && pluginIndex) {
        cydaw::base::TextList names;
        auto current = -1;
        const auto index = static_cast<int>(number("index", -1.0));
        (void) studio_.pluginPrograms(ref, *pluginIndex, names, current);
        if (index < 0 || index >= names.size())
            return fail("no program " + cydaw::base::Text(index));
        if (!studio_.selectPluginProgram(ref, *pluginIndex, index, error))
            return fail(error);
        studio_.setPresetName(holder->key, names[index]);
    } else if (action == "chain" && wholeChain) {
        // One of CyDAW's whole chains in place of the track's, as its
        // preset button takes them.
        const auto key = text("key").trim();
        if (const auto applied = studio_.applyFactoryChain(ref, key); applied.failed())
            return fail(applied.getErrorMessage());
        for (const auto& [chainKey, chainName] : studio_.factoryChains(ref))
            if (chainKey == key)
                studio_.setPresetName(holder->key, chainName);
    } else if (action != "list") {
        return fail("unknown action \"" + action + "\"");
    }
    entries = presets::list(holder->kind, holder->target);
    auto result = object();
    set(result, "kind", holder->kind);
    set(result, "target", holder->target);
    set(result, "current", studio_.presetName(holder->key));
    set(result, "folder", presets::userFolder(holder->kind, holder->target).getFullPathName());
    cydaw::base::Array<cydaw::base::Value> list;
    for (const auto& item : entries) {
        auto value = object();
        set(value, "name", item.name);
        set(value, "factory", item.factory);
        list.add(value);
    }
    set(result, "presets", list);
    if (wholeChain) {
        cydaw::base::Array<cydaw::base::Value> chains;
        for (const auto& [chainKey, chainName] : studio_.factoryChains(ref)) {
            auto value = object();
            set(value, "key", chainKey);
            set(value, "name", chainName);
            chains.add(value);
        }
        set(result, "chains", chains);
    }
    if (pluginIndex) {
        cydaw::base::TextList names;
        auto current = -1;
        (void) studio_.pluginPrograms(ref, *pluginIndex, names, current);
        cydaw::base::Array<cydaw::base::Value> programs;
        for (const auto& programName : names)
            programs.add(programName);
        set(result, "programs", programs);
        set(result, "program", current);
    }
    return ok(result);
}

// locations {set, folder, take, cancel} | {all: folder, creations, take} (or
// {all: true, folder}), each folder a full path: where
// CyDAW keeps its banks, downloads, cache, companion, models, devices and
// exports; one changed (folder "" for its default), or all of them in one
// folder (each in its own folder there; `creations`: the person's too), their
// content taken along unless `take` is false.
cydaw::base::Value Commands::onLocations()
{
    if (flag("cancel", false))
        studio_.cancelLocationMove();
    if (has("all")) {
        const auto all = request_.getProperty("all", cydaw::base::Value());
        const auto folder = all.isBool() ? text("folder") : text("all");
        if (all.isBool() && !flag("all", false))
            return fail("all is the folder everything goes in");
        // A name alone would be put beside the application itself.
        if (!cydaw::base::File::isAbsolutePath(folder))
            return fail("the folder is a full path: \"" + folder + "\"");
        cydaw::base::Text error;
        if (!studio_.setAllLocations(cydaw::base::File(folder), flag("creations", false), flag("take", true), error))
            return fail(error);
    }
    if (has("set")) {
        const auto location = locations::fromKey(text("set"));
        if (!location.has_value())
            return fail("no location \"" + text("set") + "\"");
        if (text("folder").isNotEmpty() && !cydaw::base::File::isAbsolutePath(text("folder")))
            return fail("the folder is a full path: \"" + text("folder") + "\"");
        const auto folder = text("folder").isNotEmpty() ? cydaw::base::File(text("folder")) : cydaw::base::File();
        cydaw::base::Text error;
        if (!studio_.setLocation(*location, folder, flag("take", true), error))
            return fail(error);
    }
    auto result = object();
    cydaw::base::Array<cydaw::base::Value> list;
    for (const auto location : allLocations) {
        auto item = object();
        set(item, "key", locations::key(location));
        set(item, "folder", locations::folder(location).getFullPathName());
        set(item, "default", locations::defaultFolder(location).getFullPathName());
        set(item, "isDefault", locations::isDefault(location));
        set(item, "movable", locations::movable(location));
        set(item, "items", locations::contentOf(location, locations::folder(location)).size());
        list.add(item);
    }
    set(result, "locations", list);
    set(result, "settings", locations::settingsFile().getFullPathName());
    const auto move = studio_.locationMove();
    auto moving = object();
    set(moving, "active", move.active);
    if (move.active) {
        set(moving, "location", locations::key(move.location));
        set(moving, "to", move.to.getFullPathName());
        set(moving, "done", move.progress.done);
        set(moving, "total", move.progress.total);
        set(moving, "current", move.progress.current);
    }
    set(moving, "pending", studio_.pendingLocations());
    set(result, "move", moving);
    // The sample index's folder, which follows the cache.
    set(result, "sampleCache", studio_.samples().cacheFolder().getFullPathName());
    return ok(result);
}

// Sound matching: recorded notes into a playable model (the companion).
// processing: the Traitements mode's processings (audio, MIDI). Default: the
// list {kind}. {writeFactory: folder?}; {check: source, language: jsfx|notes};
// {save: processing JSON}; {delete: name}; {render: name, file, out, values,
// tail}: a sound file through it into another; {apply: name, track, clip,
// values, tail, seed}: on a clip (one undo step); {open: track, clip}: the
// apply window; {show, select, testFile, reload}: the mode's window.
cydaw::base::Value Commands::onProcessing()
{
    namespace proc = processing;
    if (flag("show", false) || has("select") || has("testFile") || has("reload") || has("state")) {
        const auto answer = ui_.processing(request_);
        if (!answer.isObject())
            return fail("no interface");
        return ok(answer);
    }
    if (has("writeFactory")) {
        const auto folder = text("writeFactory").isNotEmpty() ? fileFor(text("writeFactory")) : proc::factoryFolder();
        if (const auto written = proc::writeFactory(folder); written.failed())
            return fail(written.getErrorMessage());
        auto result = object();
        set(result, "folder", folder.getFullPathName());
        set(result, "count", static_cast<int>(folder.findChildFiles(cydaw::base::File::findFiles, false, cydaw::base::Text("*") + proc::fileExtension).size()));
        return ok(result);
    }
    if (has("check")) {
        auto result = object();
        if (text("language") == "jsfx") {
            const auto info = proc::inspectJsfx(text("check"));
            set(result, "ok", info.ok);
            set(result, "error", info.error);
            cydaw::base::Array<cydaw::base::Value> sliders;
            for (const auto& slider : info.sliders)
                sliders.add(slider.name);
            set(result, "sliders", sliders);
        } else {
            const auto error = proc::checkNoteScript(text("check"));
            set(result, "ok", error.isEmpty());
            set(result, "error", error);
            cydaw::base::Array<cydaw::base::Value> settings;
            for (const auto& setting : proc::noteScriptSettings(text("check")))
                settings.add(setting.name);
            set(result, "settings", settings);
        }
        return ok(result);
    }
    if (has("save")) {
        cydaw::base::Text error;
        auto processing = proc::fromJson(request_.getProperty("save", {}), error);
        if (!processing)
            return fail(error);
        const auto file = proc::userFolder().getChildFile(cydaw::base::File::createLegalFileName(processing->name) + proc::fileExtension);
        if (const auto saved = proc::save(*processing, file); saved.failed())
            return fail(saved.getErrorMessage());
        (void) ui_.processing(cydaw::base::JSON::parse("{\"reload\": true}"));
        auto result = object();
        set(result, "file", file.getFullPathName());
        return ok(result);
    }
    if (has("delete")) {
        const auto found = proc::find(text("delete"));
        if (!found || found->factory)
            return fail("no processing of mine named \"" + text("delete") + "\"");
        if (!found->file.moveToTrash())
            return fail("the recycle bin does not take " + found->file.getFullPathName());
        (void) ui_.processing(cydaw::base::JSON::parse("{\"reload\": true}"));
        return ok(object());
    }
    if (has("open")) {
        std::optional<RemoteTrack> track;
        if (auto error = trackOrFail(track); !error.isVoid())
            return error;
        if (!ui_.openProcessing(track->ref(), idFrom(request_.getProperty("clip", request_.getProperty("clipId", {})))))
            return fail("no interface");
        return ok(object());
    }
    if (has("render") || has("apply")) {
        const auto name = text(has("render") ? "render" : "apply");
        auto found = proc::find(name);
        if (!found)
            return fail("no processing named \"" + name + "\"");
        proc::Values values;
        if (const auto* given = request_.getProperty("values", {}).getDynamicObject())
            for (const auto& [id, value] : given->getProperties())
                values[id.toString()] = static_cast<double>(value);
        if (const auto tail = request_.getProperty("tail", {}); tail.isObject()) {
            found->tail.allow = static_cast<bool>(tail.getProperty("allow", found->tail.allow));
            found->tail.thresholdDb = static_cast<float>(static_cast<double>(tail.getProperty("thresholdDb", found->tail.thresholdDb)));
            found->tail.maxSeconds = static_cast<float>(static_cast<double>(tail.getProperty("maxSeconds", found->tail.maxSeconds)));
            found->tail.holdSeconds = static_cast<float>(static_cast<double>(tail.getProperty("holdSeconds", found->tail.holdSeconds)));
        }
        auto result = object();
        const auto report = [&](const proc::AudioResult& rendered, const double rate, const std::int64_t before) {
            set(result, "framesBefore", static_cast<std::int64_t>(before));
            set(result, "framesAfter", static_cast<std::int64_t>(rendered.channels.empty() ? 0 : rendered.channels.front().size()));
            set(result, "tailSeconds", static_cast<double>(rendered.tailFrames) / rate);
            set(result, "endless", rendered.endless);
            set(result, "channels", static_cast<int>(rendered.channels.size()));
            cydaw::base::Array<cydaw::base::Value> notes;
            for (const auto& note : rendered.notes)
                notes.add(note);
            set(result, "notes", notes);
        };
        if (has("render")) {
            engine::repair::Channels channels;
            double rate {};
            if (const auto read = proc::readAudioFile(fileFor(text("file")), channels, rate); read.failed())
                return fail(read.getErrorMessage());
            const auto before = static_cast<std::int64_t>(channels.front().size());
            const auto rendered = proc::renderAudio(proc::prepare(*found, values), std::move(channels), rate);
            if (!rendered.ok)
                return fail(rendered.error);
            if (const auto written = proc::writeAudioFile(fileFor(text("out")), rendered.channels, rate); written.failed())
                return fail(written.getErrorMessage());
            report(rendered, rate, before);
            return ok(result);
        }
        std::optional<RemoteTrack> track;
        if (auto error = trackOrFail(track); !error.isVoid())
            return error;
        const auto ref = track->ref();
        const auto clipId = idFrom(request_.getProperty("clip", request_.getProperty("clipId", {})));
        if (found->kind == proc::Kind::midi) {
            if (!ref.midi)
                return fail("a MIDI processing goes on a MIDI clip");
            double length {};
            const auto notes = studio_.midiClipNotes(ref, clipId, length);
            const auto rendered = proc::renderNotes(*found, values, notes, engine_.tempo(), length,
                                                    static_cast<std::uint32_t>(number("seed", 1.0)));
            if (!rendered.ok)
                return fail(rendered.error);
            if (const auto applied = studio_.setMidiClipNotes(ref, clipId, rendered.notes, true); applied.failed())
                return fail(applied.getErrorMessage());
            set(result, "notesBefore", static_cast<int>(notes.size()));
            set(result, "notesAfter", static_cast<int>(rendered.notes.size()));
            return ok(result);
        }
        if (ref.midi)
            return fail("an audio processing goes on an audio clip");
        engine::repair::Channels channels;
        double rate {};
        if (const auto read = studio_.readAudioClipSound(ref, clipId, channels, rate); read.failed())
            return fail(read.getErrorMessage());
        const auto before = static_cast<std::int64_t>(channels.front().size());
        const auto rendered = proc::renderAudio(proc::prepare(*found, values), std::move(channels), rate);
        if (!rendered.ok)
            return fail(rendered.error);
        if (const auto applied = studio_.applyAudioProcessing(ref, clipId, rendered, rate, before, ui::Ls("Traitement : ", "Processing: ") + found->name);
            applied.failed())
            return fail(applied.getErrorMessage());
        report(rendered, rate, before);
        return ok(result);
    }
    // The list.
    std::optional<proc::Kind> kind;
    if (text("kind") == "audio")
        kind = proc::Kind::audio;
    else if (text("kind") == "midi")
        kind = proc::Kind::midi;
    cydaw::base::Array<cydaw::base::Value> list;
    for (const auto& item : proc::library(kind)) {
        auto entry = object();
        set(entry, "name", item.name);
        set(entry, "kind", item.kind == proc::Kind::midi ? "midi" : "audio");
        set(entry, "factory", item.factory);
        set(entry, "file", item.file.getFullPathName());
        set(entry, "description", item.description);
        cydaw::base::Array<cydaw::base::Value> steps;
        for (const auto& step : item.steps)
            steps.add(cydaw::base::Text(proc::keyOf(step.type)));
        set(entry, "steps", steps);
        cydaw::base::Array<cydaw::base::Value> parameters;
        for (const auto& parameter : proc::parametersOf(item)) {
            auto p = object();
            set(p, "id", parameter.id);
            set(p, "label", parameter.label);
            set(p, "min", parameter.minimum);
            set(p, "max", parameter.maximum);
            set(p, "value", parameter.value);
            parameters.add(p);
        }
        set(entry, "parameters", parameters);
        list.add(entry);
    }
    auto result = object();
    set(result, "processings", list);
    set(result, "userFolder", proc::userFolder().getFullPathName());
    set(result, "factoryFolder", proc::factoryFolder().getFullPathName());
    return ok(result);
}

cydaw::base::Value Commands::onSoundMatching()
{
    const auto statusOf = [this] {
        const auto matching = studio_.soundMatching();
        auto value = object();
        set(value, "running", matching.running);
        set(value, "progress", matching.progress);
        set(value, "message", matching.message);
        if (matching.error.isNotEmpty())
            set(value, "error", matching.error);
        if (matching.description.isNotEmpty())
            set(value, "description", matching.description);
        if (matching.model != cydaw::base::File())
            set(value, "model", matching.model.getFullPathName());
        if (matching.track)
            set(value, "track", studio_.trackName(*matching.track));
        if (!matching.zones.isVoid())
            set(value, "zones", matching.zones);
        return value;
    };
    if (command_ == "companion_install") {
        // {component, acceptLicence}: installed into its environment (setup).
        // A licence that asks to be accepted is the person's to accept: an
        // agent passes acceptLicence only when the person said so, having
        // read it. Followed with companion_info (its job).
        cydaw::base::Text error;
        if (!studio_.companion().install(text("component"), flag("acceptLicence", false), error))
            return fail(error);
    }
    if (command_ == "companion_info" || command_ == "companion_install") {
        // {python}: which Python runs it, what it has (numpy, torch, CUDA,
        // CREPE), what it can install (with sizes, sources and licences) and
        // the job that runs (an installation's progress).
        if (has("python"))
            studio_.companion().setPythonCommand(text("python"));
        cydaw::base::Text error;
        const auto job = studio_.companion().status();
        auto info = job.running && job.command == "setup" ? cydaw::base::Value() : studio_.companion().runNow({ "info" }, error);
        auto result = object();
        set(result, "python", studio_.companion().pythonCommand());
        set(result, "package", Companion::packageFolder().getFullPathName());
        set(result, "environment", Companion::environmentFolder().getFullPathName());
        if (info.isObject())
            set(result, "info", info);
        if (error.isNotEmpty())
            set(result, "error", error);
        cydaw::base::Array<cydaw::base::Value> components;
        const auto catalogue = Companion::componentCatalogue();
        const auto listed = catalogue.getProperty("components", {});
        if (const auto* list = listed.getArray())
            for (const auto& item : *list) {
                auto entry = object();
                for (const auto* key : { "id", "title", "description", "size", "sources", "requiresAcceptance", "requires", "gpu", "packages" })
                    if (item.hasProperty(key))
                        set(entry, key, item.getProperty(key, {}));
                if (info.isObject())
                    set(entry, "installed", Companion::componentInstalled(item.getProperty("id", {}).toString(), info));
                components.add(entry);
            }
        set(result, "components", components);
        auto running = object();
        set(running, "running", job.running);
        set(running, "command", job.command);
        set(running, "progress", job.progress);
        set(running, "message", job.message);
        if (job.error.isNotEmpty())
            set(running, "error", job.error);
        set(result, "job", running);
        return ok(result);
    }
    if (command_ == "match_synth") {
        // {file: wav, synth: auto|opale|quartz, note, evaluations}: a synth
        // patch found for the note; status with sound_matching.
        if (const auto started = studio_.matchSynth(fileFor(text("file")), has("synth") ? text("synth") : cydaw::base::Text("auto"),
                                                    has("note") ? static_cast<int>(number("note", -1.0)) : -1,
                                                    has("evaluations") ? static_cast<int>(number("evaluations", 3'000.0)) : 3'000);
            started.failed())
            return fail(started.getErrorMessage());
        return ok(statusOf());
    }
    if (command_ == "recreate_sound") {
        // {files: [wav...], name, refine, kind, partials, split, pitch}: one zone per file (a longer
        // recording: per note found); status with sound_matching.
        cydaw::base::Array<cydaw::base::File> files;
        if (const auto* list = request_.getProperty("files", {}).getArray())
            for (const auto& item : *list)
                files.add(fileFor(item.toString()));
        else if (has("file"))
            files.add(fileFor(text("file")));
        cydaw::base::TextList options;
        for (const auto* option : { "kind", "partials", "split", "pitch" })
            if (has(option))
                options.addArray({ "--" + cydaw::base::Text(option), text(option) });
        if (const auto started = studio_.recreateSound(files, text("name"), static_cast<bool>(request_.getProperty("refine", false)),
                                                       options);
            started.failed())
            return fail(started.getErrorMessage());
        return ok(statusOf());
    }
    if (command_ == "load_sound_model") {
        // {file: .cysound, track}: on that track's sound-model card, else a new instrument.
        std::optional<TrackRef> on;
        if (has("track")) {
            std::optional<RemoteTrack> track;
            if (auto error = trackOrFail(track); !error.isVoid())
                return error;
            on = track->ref();
        }
        cydaw::base::Text error;
        const auto track = studio_.loadSoundModel(fileFor(text("file")), on, error);
        if (!track)
            return fail(error);
        ui_.selectTrack(*track);
        auto result = object();
        set(result, "track", studio_.trackName(*track));
        set(result, "description", studio_.soundMatching().description);
        return ok(result);
    }
    if (command_ == "readable_patch") {
        // {track | file}: the model as a wavetable instrument on a new track.
        cydaw::base::Value json;
        cydaw::base::Text error;
        if (has("file")) {
            if (app::loadSoundModelFile(fileFor(text("file")), json, error) == nullptr)
                return fail(error);
        } else {
            std::optional<RemoteTrack> track;
            if (auto failure = trackOrFail(track); !failure.isVoid())
                return failure;
            json = studio_.soundModelJsonOf(track->ref());
            if (!json.isObject())
                return fail("that track has no sound model");
        }
        const auto made = studio_.buildReadablePatch(json, error);
        if (!made)
            return fail(error);
        ui_.selectTrack(*made);
        auto result = object();
        set(result, "track", studio_.trackName(*made));
        return ok(result);
    }
    // sound_matching: {cancel} or the status.
    if (static_cast<bool>(request_.getProperty("cancel", false)))
        studio_.cancelSoundMatching();
    return ok(statusOf());
}

cydaw::base::Value Commands::onGetTrackGraph()
{
    std::optional<GraphTarget> target;
    if (auto error = targetOrFail(target); !error.isVoid())
        return error;
    auto summary = graphSummary(*target);
    // "native": what the engine runs, as compiled (nodes, cables, control
    // cables onto parameters), to tell a graph from what it became.
    if (static_cast<bool>(request_.getProperty("native", false)))
        if (auto* object = summary.getDynamicObject())
            object->setProperty("native", cydaw::app::serialiseNativeDspGraphState(target->graph().nativeDspGraph()));
    return ok(summary);
}

// Devices made of a graph: made from cards, kept in My devices and put
// back into any track.
cydaw::base::Value Commands::onGraphDevices()
{
    if (command_ == "list_my_devices") {
        cydaw::base::Array<cydaw::base::Value> devices;
        for (const auto& device : studio_.libraryDevices()) {
            auto entry = object();
            set(entry, "name", device.name);
            set(entry, "instrument", device.instrument);
            set(entry, "file", device.file.getFullPathName());
            if (device.description.isNotEmpty())
                set(entry, "description", device.description);
            devices.add(entry);
        }
        auto result = object();
        set(result, "folder", Studio::deviceLibraryFolder().getFullPathName());
        set(result, "devices", devices);
        return ok(result);
    }
    if (command_ == "create_device") {
        std::optional<GraphTarget> target;
        if (auto error = targetOrFail(target); !error.isVoid())
            return error;
        std::vector<std::uint64_t> ids;
        if (const auto* list = request_.getProperty("nodeIds", cydaw::base::Value()).getArray())
            for (const auto& id : *list)
                ids.push_back(static_cast<std::uint64_t>(static_cast<std::int64_t>(id)));
        cydaw::base::Text error;
        const auto card = studio_.createDeviceFromSelection(*target->slot, ids, text("name").trim(), error);
        if (card == 0)
            return fail(error.isNotEmpty() ? error : cydaw::base::Text("nodeIds: the cards of an audio chain to make one device of"));
        commitGraph(*target, true);
        auto result = graphSummary(*target);
        set(result, "nodeId", idOf(card));
        return ok(result);
    }
    // insert_my_device
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    const auto wanted = text("name").trim();
    for (const auto& device : studio_.libraryDevices())
        if (device.name.equalsIgnoreCase(wanted.toRawUTF8()) || device.file.getFileNameWithoutExtension().equalsIgnoreCase(wanted.toRawUTF8())) {
            if (const auto inserted = studio_.insertLibraryDevice(track->ref(), device.file); inserted.failed())
                return fail(inserted.getErrorMessage());
            const auto target = graphTarget(*track);
            return target ? ok(graphSummary(*target)) : noGraph();
        }
    return fail("no device \"" + wanted + "\" in My devices; list_my_devices lists them");
}

cydaw::base::Value Commands::workshopStatus()
{
    const auto state = studio_.workshop();
    auto result = object();
    set(result, "open", state.open);
    // The devices open, a tab each, and the simulator.
    cydaw::base::Array<cydaw::base::Value> tabs;
    for (const auto& tab : studio_.workshopTabs()) {
        auto entry = object();
        set(entry, "id", static_cast<std::int64_t>(tab.id));
        set(entry, "name", tab.name);
        set(entry, "instrument", tab.instrument);
        set(entry, "unsaved", tab.unsaved);
        set(entry, "linked", tab.linked);
        tabs.add(entry);
    }
    set(result, "tabs", tabs);
    set(result, "activeTab", static_cast<std::int64_t>(studio_.activeWorkshopTab()));
    {
        const auto& settings = studio_.simulatorSettings();
        auto simulator = object();
        set(simulator, "active", studio_.simulatorActive());
        set(simulator, "playing", studio_.simulating());
        set(simulator, "seconds", studio_.simulationSeconds());
        set(simulator, "source", settings.source);
        set(simulator, "levelDb", settings.levelDb);
        set(simulator, "toneHz", settings.toneHz);
        set(simulator, "sample", settings.sample.getFullPathName());
        set(simulator, "pattern", settings.pattern);
        set(simulator, "rootNote", settings.rootNote);
        set(simulator, "outputDb", settings.outputDb);
        set(simulator, "side", cydaw::base::TextList { "same", "silence", "kick" }[std::clamp(settings.sideSource, 0, 2)]);
        // Its output before the master, as its meter shows it.
        set(simulator, "levelDb", studio_.simulatorLevelDb());
        set(result, "simulator", simulator);
    }
    if (!state.open)
        return result;
    set(result, "name", state.name);
    set(result, "instrument", state.instrument);
    set(result, "unsaved", state.unsaved);
    {
        const auto [input, output] = studio_.workshopChannels();
        set(result, "inputChannels", input);
        set(result, "outputChannels", output);
    }
    if (state.file != cydaw::base::File())
        set(result, "file", state.file.getFullPathName());
    if (state.track)
        set(result, "track", studio_.trackName(*state.track));
    cydaw::base::TextList trail;
    for (const auto& name : state.trail)
        trail.add(name);
    set(result, "trail", strings(trail));
    if (auto* root = studio_.workshopRoot()) {
        const auto info = root->graph().editorGraphInfo();
        set(result, "description", info.description);
        set(result, "author", info.author);
        cydaw::base::Array<cydaw::base::Value> parameters;
        for (const auto& parameter : root->graph().editorGraphParameters()) {
            auto entry = object();
            set(entry, "key", parameter.binding);
            set(entry, "label", parameter.label);
            set(entry, "value", parameter.value);
            set(entry, "panel", parameter.showInDevice);
            set(entry, "vst3", parameter.publishToHost);
            parameters.add(entry);
        }
        set(result, "parameters", parameters);
        cydaw::base::TextList programs;
        for (const auto& program : root->graph().editorPrograms())
            programs.add(program.name);
        set(result, "programs", strings(programs));
    }
    if (auto* slot = studio_.workshopGraph()) {
        GraphTarget target;
        target.slot = slot;
        target.workshop = true;
        set(result, "graph", graphSummary(target));
    }
    return result;
}

// The device workshop: {action: status | new | open | open_track | link |
// unlink | save | close | tab | close_tab | simulate | note | enter | leave |
// info | programs | vst3_check | vst3_export | vst3_status}.
cydaw::base::Value Commands::onWorkshop()
{
    const auto action = text("action").trim().toLowerCase();
    ui_.showWorkshop();
    if (action.isEmpty() || action == "status")
        return ok(workshopStatus());
    if (action == "new") {
        const auto instrument = flag("instrument", false);
        auto name = text("name").trim();
        if (name.isEmpty())
            name = instrument ? "Instrument" : "Effect";
        studio_.newWorkshopDevice(instrument, name, static_cast<int>(number("inputChannels", 2.0)),
                                  static_cast<int>(number("outputChannels", 2.0)));
        return ok(workshopStatus());
    }
    if (action == "open") {
        const auto wanted = text("name").trim();
        cydaw::base::File file = has("file") ? fileFor(text("file")) : cydaw::base::File();
        if (file == cydaw::base::File())
            for (const auto& device : studio_.libraryDevices())
                if (device.name.equalsIgnoreCase(wanted.toRawUTF8()) || device.file.getFileNameWithoutExtension().equalsIgnoreCase(wanted.toRawUTF8()))
                    file = device.file;
        if (!file.existsAsFile())
            return fail("no device \"" + wanted + "\" in My devices; list_my_devices lists them");
        if (const auto opened = studio_.openWorkshopFile(file); opened.failed())
            return fail(opened.getErrorMessage());
        return ok(workshopStatus());
    }
    if (action == "open_track" || action == "link") {
        std::optional<RemoteTrack> track;
        if (auto error = trackOrFail(track); !error.isVoid())
            return error;
        const auto result = action == "link"
                                ? studio_.linkWorkshop(track->ref())
                                : studio_.openWorkshopFromTrack(track->ref(), static_cast<std::uint64_t>(number("nodeId", 0.0)));
        if (result.failed())
            return fail(result.getErrorMessage());
        return ok(workshopStatus());
    }
    if (!studio_.workshop().open)
        return fail("the workshop has no device; workshop {action: \"new\"} makes one");
    if (action == "tab" || action == "close_tab") {
        const auto id = static_cast<std::uint64_t>(number("id", 0.0));
        const auto tabs = studio_.workshopTabs();
        if (id != 0 && std::none_of(tabs.begin(), tabs.end(), [id](const auto& tab) { return tab.id == id; }))
            return fail("no tab " + cydaw::base::Text(static_cast<std::int64_t>(id)) + "; workshop status lists them");
        if (action == "tab")
            studio_.selectWorkshopTab(id);
        else
            studio_.closeWorkshopTab(id);
        return ok(workshopStatus());
    }
    if (action == "simulate") {
        // {play, source 0-7 | name, side (same | silence | kick), level, tone, sample, pattern 0-5 | name,
        //  root, velocity, output}
        auto settings = studio_.simulatorSettings();
        const auto indexOf = [](const cydaw::base::Text& name, const cydaw::base::TextList& names, const int fallback) {
            if (name.isEmpty())
                return fallback;
            if (name.containsOnly("0123456789"))
                return name.getIntValue();
            const auto found = names.indexOf(name, true);
            return found >= 0 ? found : fallback;
        };
        if (has("source"))
            settings.source = indexOf(text("source").trim(),
                                      { "none", "sine", "chords", "noise", "pink", "drums", "clicks", "sample" }, settings.source);
        if (has("side"))
            settings.sideSource = indexOf(text("side").trim(), { "same", "silence", "kick" }, settings.sideSource);
        if (has("level"))
            settings.levelDb = static_cast<float>(number("level", settings.levelDb));
        if (has("tone"))
            settings.toneHz = static_cast<float>(number("tone", settings.toneHz));
        if (has("sample")) {
            settings.sample = fileFor(text("sample"));
            if (!settings.sample.existsAsFile())
                return fail("no audio file \"" + text("sample") + "\"");
            if (!has("source"))
                settings.source = 7;
        }
        if (has("pattern"))
            settings.pattern = indexOf(text("pattern").trim(), { "none", "held", "chords", "arpeggio", "bass", "scale" },
                                       settings.pattern);
        if (has("root"))
            settings.rootNote = static_cast<int>(number("root", settings.rootNote));
        if (has("velocity"))
            settings.velocity = static_cast<float>(cydaw::base::limit(0.01, 1.0, number("velocity", settings.velocity)));
        if (has("output"))
            settings.outputDb = static_cast<float>(number("output", settings.outputDb));
        if (const auto applied = studio_.setSimulatorSettings(settings); applied.failed())
            return fail(applied.getErrorMessage());
        if (has("play"))
            studio_.setSimulating(flag("play", false));
        return ok(workshopStatus());
    }
    if (action == "note") {
        // A key of the simulator's keyboard: {note, on}.
        studio_.setSimulatorActive(true);
        studio_.simulatorNote(static_cast<int>(number("note", 60.0)), flag("on", true));
        return ok(workshopStatus());
    }
    if (action == "unlink") {
        studio_.unlinkWorkshop();
        return ok(workshopStatus());
    }
    if (action == "channels") {
        const auto now = studio_.workshopChannels();
        if (const auto set = studio_.setWorkshopChannels(static_cast<int>(number("inputChannels", now.first)),
                                                         static_cast<int>(number("outputChannels", now.second)));
            set.failed())
            return fail(set.getErrorMessage());
        return ok(workshopStatus());
    }
    if (action == "close") {
        studio_.closeWorkshop();
        return ok(workshopStatus());
    }
    if (action == "enter") {
        if (const auto entered = studio_.enterWorkshopDevice(static_cast<std::uint64_t>(number("nodeId", 0.0))); entered.failed())
            return fail(entered.getErrorMessage());
        return ok(workshopStatus());
    }
    if (action == "leave") {
        if (flag("all", false))
            studio_.leaveWorkshopDevices();
        else
            studio_.leaveWorkshopDevice();
        return ok(workshopStatus());
    }
    auto* root = studio_.workshopRoot();
    if (root == nullptr)
        return fail("the workshop has no device");
    auto& graph = root->graph();
    if(action=="runtime_state") {
        const auto state=graph.createVst3RuntimeState();
        if(state.isVoid()) {
            const auto runtime=graph.runtimeGraphExport();
            return fail(runtime.compilationResult.failed()?runtime.compilationResult.getErrorMessage():cydaw::base::Text("Graph is not ready for native export"));
        }
        return ok(state);
    }
    if(action=="instrument_interface") {
        UiState state;InterfaceEditor editor(studio_,state);
        editor.setDeviceLayout(flag("compact",false));
        if(has("type")) {
            if(!editor.addInstrumentSection(*root,text("type"),text("panel")))return fail(editor.lastError().isNotEmpty()?editor.lastError():cydaw::base::Text("unknown native instrument section"));
            return ok(app::serialiseModuleInterface(graph.editorInterface()));
        }
        if(!editor.addInstrumentInterface(*root,static_cast<std::uint64_t>(number("nodeId",0)),!has("panel"),text("panel")))
            return fail(editor.lastError().isNotEmpty()?editor.lastError():cydaw::base::Text("no native instrument layout for this node or panel"));
        return ok(app::serialiseModuleInterface(graph.editorInterface()));
    }
    if(action=="presentation") {
        if(has("state")) {
            const auto document=request_.getProperty("state",{});
            if(const auto checked=app::validateModuleInterfaceDocument(document,graph.editorInterface());checked.failed())return fail(checked.getErrorMessage());
            const auto candidate=app::restoreModuleInterface(document);
            if(const auto result=graph.editorSetInterface(candidate,true);result.failed())return fail(result.getErrorMessage());
            root->touch();
        }
        return ok(app::serialiseModuleInterface(graph.editorInterface()));
    }
    if(action=="port_exposure") {
        const auto id=static_cast<std::uint64_t>(number("nodeId",0));
        const auto port=static_cast<std::uint64_t>(number("portId",0));
        if(!graph.editorSetPortExposure(id,port,flag("exposed",true)))return fail("unknown node or port");
        if(has("name")||has("category")) {
            for(const auto& n:graph.editorNodes())if(n.id==id)for(const auto& p:n.ports)if(p.id==port)
                graph.editorSetPortDetails(id,port,has("name")?text("name"):p.name,has("category")?text("category"):p.category);
        }
        return ok(graph.serialise());
    }
    if(action=="promote_value") {
        std::uint64_t created{};
        const auto mode=has("mode")?text("mode"):cydaw::base::Text("input");
        if(mode!="input" && mode!="variable") return fail("mode must be input or variable");
        const auto result=graph.editorPromoteValue(static_cast<std::uint64_t>(number("nodeId",0)),
            static_cast<std::uint64_t>(number("portId",0)),text("binding"),mode=="input",created);
        if(result.failed())return fail(result.getErrorMessage());
        auto answer=object();set(answer,"nodeId",static_cast<std::int64_t>(created));set(answer,"state",graph.serialise());
        return ok(answer);
    }
    if(action=="remove_boundary") {
        if(!graph.editorRemoveBoundary(static_cast<std::uint64_t>(number("nodeId",0))))return fail("unknown boundary");
        return ok(workshopStatus());
    }
    if(action=="component") {
        const auto source=has("source")?text("source"):CustomInterface::example();
        if(flag("build",false))CustomInterface::build(source);
        const auto job=CustomInterface::job(source);auto result=object();
        set(result,"source",source);set(result,"status",job->status.load());set(result,"log",CustomInterface::diagnostics(job));
        set(result,"library",job->file.getFullPathName());
        if(job->status.load()==2)set(result,"loadable",CustomInterface::renderer(source)!=nullptr);
        return ok(result);
    }
    if (action == "info") {
        auto info = graph.editorGraphInfo();
        if (has("name"))
            info.name = text("name");
        if (has("description"))
            info.description = text("description");
        if (has("author"))
            info.author = text("author");
        if (has("category"))
            info.category = text("category");
        studio_.setWorkshopInfo(info);
        // Which knobs it shows: {"parameter": key, "panel": bool, "vst3": bool, "label": text}.
        if (has("parameter")) {
            const auto key = text("parameter").trim();
            for (const auto& parameter : graph.editorGraphParameters())
                if (parameter.binding == key) {
                    (void) graph.setPublishedParameterExposure(key, flag("panel", parameter.showInDevice),
                                                               flag("vst3", parameter.publishToHost));
                    if (has("label"))
                        (void) graph.setGraphMemberMetadata(key, text("label"), parameter.description);
                }
        }
        return ok(workshopStatus());
    }
    // The device's programs (its presets, the exported VST3's programs):
    // {op: list | add | load | remove | rename, name, newName, runtime}; add
    // keeps the settings as they are (a name there is replaced); runtime:
    // the programs as the exported plug-in gets them.
    if (action == "programs") {
        auto* presetSlot = studio_.workshopGraph();
        if (presetSlot == nullptr)
            return fail("no graph open");
        auto& presetGraph = presetSlot->graph();
        auto programs = presetGraph.editorPrograms();
        const auto op = text("op").isNotEmpty() ? text("op") : cydaw::base::Text("list");
        const auto name = text("name").trim();
        const auto found = std::find_if(programs.begin(), programs.end(), [&name](const auto& program) { return program.name == name; });
        if (op == "add") {
            if (name.isEmpty())
                return fail("a program needs a name");
            auto captured = presetGraph.editorCaptureProgram(name, flag("defaults", false));
            if (found != programs.end())
                *found = std::move(captured);
            else
                programs.push_back(std::move(captured));
            presetGraph.editorSetPrograms(programs);
        } else if (op == "load" || op == "remove" || op == "rename") {
            if (found == programs.end())
                return fail("no program \"" + name + "\"");
            if (op == "load") {
                (void) presetGraph.editorApplyProgram(*found);
            } else if (op == "remove") {
                programs.erase(found);
                presetGraph.editorSetPrograms(programs);
            } else {
                if (text("newName").trim().isEmpty())
                    return fail("newName is empty");
                if (std::any_of(programs.begin(), programs.end(), [&](const auto& other) { return &other != &*found && other.name == text("newName").trim(); }))
                    return fail("a program already has this name");
                found->name = text("newName").trim();
                presetGraph.editorSetPrograms(programs);
            }
        } else if (op != "list") {
            return fail("unknown op \"" + op + "\"");
        }
        auto result = object();
        cydaw::base::Array<cydaw::base::Value> list;
        for (const auto& program : presetGraph.editorPrograms()) {
            auto entry = object();
            set(entry, "name", program.name);
            auto values = object();
            for (const auto& [key, value] : program.values)
                if (auto* fields = values.getDynamicObject())
                    fields->setProperty(cydaw::base::Identifier(key), value);
            set(entry, "values", values);
            list.add(entry);
        }
        set(result, "programs", list);
        if (flag("runtime", false))
            set(result, "runtime", presetGraph.createVst3RuntimeState().getProperty("programs", {}));
        return ok(result);
    }
    if (action == "device_export") {
        if (!has("file") || text("file").trim().isEmpty())
            return fail("device_export needs file (.cydawdevice)");
        const auto file = fileFor(text("file")).withFileExtension("cydawdevice");
        cydaw::base::TextList dependencies;
        if (const auto saved = studio_.exportWorkshop(file, dependencies); saved.failed())
            return fail(saved.getErrorMessage());
        auto result = workshopStatus();
        set(result, "written", file.getFullPathName());
        set(result, "externalFiles", strings(dependencies));
        return ok(result);
    }
    if (action == "save") {
        cydaw::base::File written;
        if (const auto saved = studio_.saveWorkshop(written, flag("asNew", false)); saved.failed())
            return fail(saved.getErrorMessage());
        auto result = workshopStatus();
        set(result, "written", written.getFullPathName());
        return ok(result);
    }
    if (action == "plugin_export_batch") {
        const auto* formats=request_.getProperty("formats",{}).getArray();
        const auto* platforms=request_.getProperty("platforms",{}).getArray();
        if(!formats||formats->isEmpty()||!platforms||platforms->isEmpty())return fail("formats and platforms must be non-empty arrays");
        for(const auto& f:*formats)if(f!="VST3"&&f!="CLAP"&&f!="LV2")return fail("format is VST3, CLAP or LV2");
        for(const auto& p:*platforms)if(p!="Windows"&&p!="Linux")return fail("platform is Windows or Linux; macOS is deferred");
        auto identity=graph.pluginExportIdentity();
        if(has("productName"))identity.productName=text("productName").toStdString();
        if(has("companyName"))identity.companyName=text("companyName").toStdString();
        if(has("manufacturerCode"))identity.manufacturerCode=text("manufacturerCode").toStdString();
        if(has("pluginCode"))identity.pluginCode=text("pluginCode").toStdString();
        graph.setPluginExportIdentity(identity);
        if(!has("folder"))return fail("folder is required");
        auto* builder=ui_.vst3Build();
        if(!builder)return fail("this interface cannot build");
        if(builder->running())return fail("a build is already running");
        std::vector<Vst3Build::Job> jobs;
        cydaw::base::Array<cydaw::base::Value> targets;
        for(const auto& p:*platforms)for(const auto& f:*formats) {
            const auto destination=fileFor(text("folder")).getChildFile(p.toString()).getChildFile(f.toString());
            const auto project=destination.getChildFile("projet");
            if(const auto made=graph.generateVst3Project(project,f.toString());made.failed())return fail(made.getErrorMessage());
            jobs.push_back({project,destination,cydaw::base::Text(identity.productName),f.toString(),p.toString()});
            auto target=object();set(target,"platform",p);set(target,"format",f);set(target,"project",project.getFullPathName());targets.add(target);
        }
        if(flag("build",false)) {
            const auto tools=Vst3Build::findTools(has("sourceRoot")?fileFor(text("sourceRoot")):cydaw::base::File());
            if(!builder->startBatch(jobs,tools))return fail("could not start batch; check CMake/sourceRoot");
        }
        auto result=object();set(result,"targets",targets);return ok(result);
    }
    if (action == "vst3_check" || action == "vst3_export" || action == "clap_export" || action == "lv2_export" || action == "plugin_export") {
        if (has("productName") || has("companyName") || has("manufacturerCode") || has("pluginCode")) {
            auto identity = graph.pluginExportIdentity();
            if (has("productName"))
                identity.productName = text("productName").toStdString();
            if (has("companyName"))
                identity.companyName = text("companyName").toStdString();
            if (has("manufacturerCode"))
                identity.manufacturerCode = text("manufacturerCode").toStdString();
            if (has("pluginCode"))
                identity.pluginCode = text("pluginCode").toStdString();
            graph.setPluginExportIdentity(identity);
        }
        const auto plan = graph.planVst3Export();
        auto result = object();
        const auto identity = graph.pluginExportIdentity();
        set(result, "productName", cydaw::base::Text(identity.productName));
        set(result, "manufacturerCode", cydaw::base::Text(identity.manufacturerCode));
        set(result, "pluginCode", cydaw::base::Text(identity.pluginCode));
        cydaw::base::TextList issues;
        for (const auto& issue : plan.issues)
            issues.add(cydaw::base::Text(issue.message));
        set(result, "issues", strings(issues));
        set(result, "ready", plan.plan.has_value() && plan.issues.empty());
        if (plan.plan) {
            set(result, "category", cydaw::base::Text(plan.plan->vst3Category));
            set(result, "parameters", static_cast<int>(plan.plan->parameters.size()));
            set(result, "buses", static_cast<int>(plan.plan->buses.size()));
        }
        if (action == "vst3_check")
            return ok(result);
        // The project, into a folder given or the one of the exports.
        auto folder = has("folder") ? fileFor(text("folder"))
                                    : locations::folder(Location::pluginExports)
                                          .getChildFile(cydaw::base::File::createLegalFileName(cydaw::base::Text(identity.productName)));
        const auto format = action == "clap_export" ? cydaw::base::Text("CLAP") : action == "lv2_export" ? cydaw::base::Text("LV2") : request_.getProperty("format", "VST3").toString().toUpperCase();
        if (format != "VST3" && format != "CLAP" && format != "LV2") return fail("format is VST3, CLAP or LV2");
        // The one exported there before is made anew; a folder of that name
        // without CyDAW's manifest is somebody's.
        const auto project = folder.getChildFile("projet");
        if (project.exists()) {
            if (!project.getChildFile("GraphManifest.cydawvst3.json").existsAsFile())
                return fail(project.getFullPathName() + " exists and is not a project exported by CyDAW: give another folder");
            (void) project.deleteRecursively();
        }
        if (const auto made = graph.generateVst3Project(project, format); made.failed())
            return fail(made.getErrorMessage());
        set(result, "project", project.getFullPathName());
        // Built with CMake in the background when asked: vst3_status follows it.
        if (flag("build", false)) {
            auto* build = ui_.vst3Build();
            if (build == nullptr)
                return fail("this interface cannot build");
            const auto tools = Vst3Build::findTools(has("sourceRoot") ? fileFor(text("sourceRoot")) : cydaw::base::File());
            if (!tools.ready())
                return fail("building needs CMake and CyDAW's sources (sourceRoot)");
            if (!build->start(project, folder, cydaw::base::Text(identity.productName), tools, format))
                return fail("a build is already running");
            set(result, "building", true);
        }
        return ok(result);
    }
    if (action == "vst3_status" || action == "vst3_cancel") {
        auto* build = ui_.vst3Build();
        if (build == nullptr)
            return fail("this interface cannot build");
        if (action == "vst3_cancel")
            build->cancel();
        static constexpr const char* phases[] = { "idle", "configuring", "building", "done", "failed", "cancelled" };
        auto result = object();
        set(result, "phase", cydaw::base::Text(phases[static_cast<int>(build->phase())]));
        set(result, "seconds", build->elapsedSeconds());
        if (build->bundle() != cydaw::base::File())
            set(result, "bundle", build->bundle().getFullPathName());
        cydaw::base::Array<cydaw::base::Value> targets;
        for(const auto& target:build->results()) {
            auto entry=object();set(entry,"platform",target.platform);set(entry,"format",target.format);
            set(entry,"file",target.file.getFullPathName());set(entry,"error",target.error);targets.add(entry);
        }
        set(result,"targets",targets);
        if (build->failure().isNotEmpty())
            set(result, "failure", build->failure());
        const auto log = build->log();
        cydaw::base::TextList tail;
        for (auto index = std::max(0, log.size() - std::clamp(static_cast<int>(number("logLines",25)),1,400)); index < log.size(); ++index)
            tail.add(log[index]);
        set(result, "log", strings(tail));
        return ok(result);
    }
    return fail("unknown workshop action \"" + action + "\"");
}

cydaw::base::Value Commands::onRemoveDevice()
{
    std::optional<GraphTarget> target;
    if (auto error = targetOrFail(target); !error.isVoid())
        return error;
    auto& graph = target->graph();
    const auto nodeId = static_cast<std::uint64_t>(number("nodeId", 0.0));
    // Its neighbours are joined, as the device panel's remove button does.
    const auto removed = nodeId != 0 ? graph.removeNodeFromChain(nodeId) : graph.removeNodeFromChainByType(text("key").trim());
    if (!removed)
        return fail("no such card on that track; get_track_graph lists them");
    commitGraph(*target, true);
    return ok(graphSummary(*target));
}

cydaw::base::Value Commands::onModulate()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    const auto targetType = text("target").trim();
    const auto parameter = text("parameter").trim();
    if (targetType.isEmpty() || parameter.isEmpty())
        return fail("target (a card's type key) and parameter (its knob's suffix) are required");
    const auto target = graphTarget(*track);
    if (!target)
        return noGraph();
    auto& graph = target->graph();
    if (command_ == "remove_modulation") {
        if (!graph.removeModulationForTest(targetType, parameter))
            return fail("nothing modulates " + targetType + "." + parameter);
        commitGraph(*target, true);
        return ok(graphSummary(*target));
    }
    auto source = text("source").trim();
    if (source.isEmpty())
        source = "lfo-core";
    // A new source card (not one of that type already there, which a first-
    // of-type lookup would take, nor delete when the cable is refused).
    if (!graph.modulateWithNewSource(source, targetType, parameter)) {
        commitGraph(*target, true);
        return fail("the cable did not reach " + targetType + "." + parameter
                    + "; get_track_graph gives the cards and their knobs");
    }
    graph_layout::arrange(graph);
    commitGraph(*target, true);
    auto result = object();
    set(result, "modulated", true);
    set(result, "source", source);
    set(result, "target", targetType);
    set(result, "parameter", parameter);
    // The sweep: the LFO's rate, the range node's outputs.
    auto knobsTurned = false;
    if (has("rate") && source == "lfo-core") {
        const auto key = knobKey(graph, "lfo-core", "lfo.rate");
        if (key.isNotEmpty() && graph.setGraphInterfaceParameter(key, number("rate", 1.0))) {
            set(result, "rate", number("rate", 1.0));
            knobsTurned = true;
        }
    }
    if (has("minimum") || has("maximum")) {
        const auto low = knobKey(graph, "map-range", "map.outputMinimum");
        const auto high = knobKey(graph, "map-range", "map.outputMaximum");
        if (has("minimum") && low.isNotEmpty() && graph.setGraphInterfaceParameter(low, number("minimum", 0.0))) {
            set(result, "minimum", number("minimum", 0.0));
            knobsTurned = true;
        }
        if (has("maximum") && high.isNotEmpty() && graph.setGraphInterfaceParameter(high, number("maximum", 1.0))) {
            set(result, "maximum", number("maximum", 1.0));
            knobsTurned = true;
        }
    }
    if (knobsTurned)
        commitGraph(*target, false);
    set(result, "graph", graphSummary(*target));
    return ok(result);
}

cydaw::base::Value Commands::onModulator()
{
    // {track, action, ...}: the modulators of a track's cards (Modulators.h).
    //   add {nodeId, type}: one for the card nodeId ("lfo", "steps", "random",
    //     "adsr", "keytrack", "expressions", "macro", "button", "math",
    //     "follower"), its column shown;
    //   set {id, settings: {key: value}}: its settings (a choice by number or
    //     name: "sync": "1/8", "shape": "Triangle");
    //   modulate {id, binding | nodeId + parameter, amount}: it moves that knob
    //     (again: its amount); unmodulate {id, binding | nodeId + parameter};
    //   remove {id}; arm {id} (0: none); column {nodeId, open};
    //   list {nodeId?}: the modulators (their value now) and the modulations.
    std::optional<GraphTarget> target;
    if (auto error = targetOrFail(target); !error.isVoid())
        return error;
    if (!target->track)
        return fail("modulators belong to a track's cards");
    auto& graph = target->graph();
    const auto action = text("action").trim().toLowerCase();
    const auto id = static_cast<std::uint64_t>(number("id", 0.0));
    const auto nodeId = static_cast<std::uint64_t>(number("nodeId", 0.0));
    const auto nodes = graph.editorNodes();
    const auto isModulator = [&graph, &nodes](const std::uint64_t node) {
        const auto found = std::find_if(nodes.begin(), nodes.end(), [node](const auto& item) { return item.id == node; });
        if (found == nodes.end())
            return false;
        const auto* effect = engine::effectForType(found->typeKey.toStdString());
        return effect != nullptr && effect->control;
    };
    const auto bindingOf = [this]() -> cydaw::base::Text {
        auto binding = text("binding").trim();
        if (binding.isEmpty() && has("nodeId"))
            binding = "node." + cydaw::base::Text(static_cast<std::int64_t>(number("nodeId", 0.0))) + "." + text("parameter").trim();
        return binding;
    };
    const auto describe = [&](const std::uint64_t modulator) {
        auto entry = object();
        // As the graph is now (it may have just been made).
        const auto now = graph.editorNodes();
        const auto found = std::find_if(now.begin(), now.end(), [modulator](const auto& item) { return item.id == modulator; });
        set(entry, "id", static_cast<std::int64_t>(modulator));
        set(entry, "owner", static_cast<std::int64_t>(graph.editorModulatorOwner(modulator)));
        if (found != now.end()) {
            set(entry, "type", found->typeKey);
            set(entry, "name", found->title);
            auto settings = object();
            for (const auto& parameter : found->parameters)
                if (!parameter.binding.endsWith(".ownerLow") && !parameter.binding.endsWith(".ownerHigh"))
                    if (const auto* setting = engine::effectParameterForSuffix(
                            parameter.binding.fromFirstOccurrenceOf(".", false, false).fromFirstOccurrenceOf(".", false, false).toStdString()))
                        set(settings, std::string(setting->key).c_str(), parameter.value);
            set(entry, "settings", settings);
        }
        if (const auto value = graph.editorControlValue(modulator))
            set(entry, "value", *value);
        cydaw::base::Array<cydaw::base::Value> moves;
        for (const auto& modulation : graph.editorModulations())
            if (modulation.source == modulator) {
                auto move = object();
                set(move, "binding", modulation.binding);
                set(move, "nodeId", static_cast<std::int64_t>(modulation.node));
                set(move, "amount", modulation.amount);
                set(move, "mode", modulation.mode == 1 ? "modulate" : "set");
                moves.add(move);
            }
        set(entry, "modulations", moves);
        return entry;
    };
    if (action == "add") {
        auto type = text("type").trim().toLowerCase().replaceCharacter(' ', '-');
        if (type == "keytrack" || type == "note")
            type = "mod-note";
        else if (type == "expressions" || type == "expression")
            type = "mod-expression";
        else if (type == "envelope-follower" || type == "follower")
            type = "mod-follower";
        else if (type == "mix")
            type = "mod-math";
        else if (!type.startsWith("mod-"))
            type = "mod-" + type;
        const auto* effect = engine::effectForType(type.toStdString());
        if (effect == nullptr || !effect->control)
            return fail("no modulator \"" + text("type") + "\": lfo, steps, random, adsr, keytrack, expressions, macro, button, "
                        "math, follower");
        const auto made = graph.editorAddModulator(nodeId, type);
        if (made == 0)
            return fail("no card " + cydaw::base::Text(static_cast<std::int64_t>(nodeId)) + " to add it to");
        commitGraph(*target, true);
        (void) ui_.showModulators(*target->track, nodeId, true, made);
        return ok(describe(made));
    }
    if (action == "column") {
        if (!ui_.showModulators(*target->track, nodeId, flag("open", true), 0))
            return fail("this interface shows no modulators");
        return ok(object());
    }
    if (action == "list") {
        cydaw::base::Array<cydaw::base::Value> listed;
        for (const auto& node : nodes)
            if (isModulator(node.id) && (nodeId == 0 || graph.editorModulatorOwner(node.id) == nodeId))
                listed.add(describe(node.id));
        auto result = object();
        set(result, "modulators", listed);
        return ok(result);
    }
    if (!isModulator(id) && !(action == "arm" && id == 0))
        return fail("no modulator " + cydaw::base::Text(static_cast<std::int64_t>(id)) + " on that track; list gives them");
    if (action == "set") {
        const auto found = std::find_if(nodes.begin(), nodes.end(), [id](const auto& item) { return item.id == id; });
        const auto* effect = engine::effectForType(found->typeKey.toStdString());
        cydaw::base::TextList problems;
        if (const auto* settings = request_.getProperty("settings", {}).getDynamicObject())
            for (const auto& property : settings->getProperties()) {
                const auto key = property.name.toString();
                const auto* setting = engine::effectParameter(*effect, key.toStdString());
                if (setting == nullptr) {
                    problems.add("no setting \"" + key + "\"");
                    continue;
                }
                auto value = static_cast<double>(property.value);
                if (property.value.isString()) {
                    // A choice by its name.
                    const auto wanted = property.value.toString().trim();
                    auto index = -1;
                    for (auto choice = 0; choice < 16 && index < 0; ++choice) {
                        const char* name = key == "sync" && choice < engine::modulator::divisionCount ? engine::modulator::divisionName(choice)
                                           : key == "shape" && choice < engine::modulator::shapeCount ? engine::modulator::shapeName(choice)
                                           : key == "mode" && choice < engine::modulator::mathModeCount ? engine::modulator::mathModeName(choice)
                                                                                                         : nullptr;
                        if (name != nullptr && wanted.equalsIgnoreCase(name))
                            index = choice;
                    }
                    if (index < 0) {
                        problems.add("no choice \"" + wanted + "\" for " + key);
                        continue;
                    }
                    value = index;
                }
                const auto binding = "node." + cydaw::base::Text(static_cast<std::int64_t>(id)) + "." + cydaw::base::Text(std::string(setting->suffix));
                if (!graph.editorSetParameter(binding, value))
                    problems.add("\"" + key + "\" was refused");
            }
        commitGraph(*target, false);
        if (!problems.isEmpty())
            return fail(problems.joinIntoString("; "));
        return ok(describe(id));
    }
    if (action == "modulate" || action == "unmodulate") {
        const auto binding = bindingOf();
        if (binding.isEmpty())
            return fail("which knob: binding, or nodeId and parameter (its suffix, as list_parameters gives it)");
        if (action == "unmodulate") {
            if (!graph.editorUnmodulate(id, binding))
                return fail("that modulator does not move " + binding);
        } else if (const auto problem = graph.editorModulate(id, binding, static_cast<float>(number("amount", 0.25)));
                   problem.isNotEmpty()) {
            return fail(problem);
        }
        commitGraph(*target, action == "unmodulate");
        return ok(describe(id));
    }
    if (action == "remove") {
        if (!graph.editorRemoveNodes({ id }))
            return fail("the modulator was not removed");
        commitGraph(*target, true);
        return ok(object());
    }
    if (action == "arm") {
        if (!ui_.armModulator(*target->track, id))
            return fail("this interface arms no modulators");
        return ok(object());
    }
    return fail("action: add, set, modulate, unmodulate, remove, arm, column or list");
}

cydaw::base::Value Commands::onContainer()
{
    // {track, action, ...}: the containers of a track's chain (Containers.h).
    //   insert {type, before}: fx-chain, fx-layer, fx-selector, mid-side-split,
    //     stereo-split, multiband-2, multiband-3, xy-fx, replacer; before a
    //     card (0: the chain's end);
    //   add_device {head, branch, key, before}: a device into a branch;
    //   move {nodeId, head (0: the main chain), branch, before}: a card (a
    //     container with all it holds) moved;
    //   add_branch {head}; remove_branch {head, branch}; remove {head};
    //   rename {head, branch, name}: a branch named by hand (empty: its usual name);
    //   show {head, branch}: the branch shown after the card;
    //   list: every container, its branches' cards (and the names given them).
    std::optional<GraphTarget> target;
    if (auto error = targetOrFail(target); !error.isVoid())
        return error;
    if (!target->track)
        return fail("containers belong to a track's chain");
    auto& graph = target->graph();
    const auto action = text("action").trim().toLowerCase();
    const auto head = static_cast<std::uint64_t>(number("head", 0.0));
    const auto branch = static_cast<int>(number("branch", 0.0));
    const auto before = static_cast<std::uint64_t>(number("before", 0.0));
    const auto describe = [&](const std::uint64_t id) {
        auto entry = object();
        const auto container = graph.editorContainer(id);
        if (!container)
            return entry;
        const auto nodes = graph.editorNodes();
        set(entry, "head", static_cast<std::int64_t>(container->head));
        set(entry, "end", static_cast<std::int64_t>(container->end));
        set(entry, "blend", static_cast<std::int64_t>(container->blend));
        set(entry, "postBranch", container->postBranch);
        set(entry, "type", container->typeKey);
        cydaw::base::Array<cydaw::base::Value> branches;
        for (const auto& cards : container->branches) {
            cydaw::base::Array<cydaw::base::Value> listed;
            for (const auto card : cards) {
                auto item = object();
                set(item, "id", static_cast<std::int64_t>(card));
                if (const auto found = std::find_if(nodes.begin(), nodes.end(), [card](const auto& node) { return node.id == card; });
                    found != nodes.end()) {
                    set(item, "type", found->typeKey);
                    set(item, "title", found->title);
                }
                listed.add(item);
            }
            branches.add(listed);
        }
        set(entry, "branches", branches);
        cydaw::base::Array<cydaw::base::Value> names;
        for (int index = 0; index < static_cast<int>(container->branches.size()); ++index)
            names.add(graph.editorBranchName(id, index));
        set(entry, "names", names);
        if (container->typeKey == "replacer")
            set(entry, "instrument", studio_.replacerInstrumentName(*target->track, id));
        return entry;
    };
    const auto done = [&](const std::uint64_t id, const bool structural) {
        graph_layout::arrange(graph);
        commitGraph(*target, structural);
        return ok(describe(id));
    };
    if (action == "list") {
        cydaw::base::Array<cydaw::base::Value> listed;
        for (const auto& node : graph.editorNodes())
            if (graph.editorIsContainer(node.id))
                listed.add(describe(node.id));
        auto result = object();
        set(result, "containers", listed);
        return ok(result);
    }
    if (action == "insert") {
        const auto type = text("type").trim().toLowerCase();
        const auto* effect = engine::effectForType(type.toStdString());
        if (effect == nullptr || !effect->container)
            return fail("no container \"" + type + "\": fx-chain, fx-layer, fx-selector, mid-side-split, stereo-split, multiband-2, "
                        "multiband-3, xy-fx, replacer");
        const auto made = graph.editorInsertContainer(type, before);
        if (made == 0)
            return fail("the container could not be inserted there");
        return done(made, true);
    }
    if (action == "add_device") {
        const auto key = text("key").trim();
        if (const auto added = studio_.insertDeviceInBranch(*target->track, key, head, branch, before); added.failed())
            return fail(added.getErrorMessage());
        return ok(describe(head));
    }
    if (action == "move") {
        if (!graph.editorMoveCard(static_cast<std::uint64_t>(number("nodeId", 0.0)), head, branch, before))
            return fail("that card cannot move there (inside itself, an instrument's voice, or it is already there)");
        return done(head, true);
    }
    if (!graph.editorIsContainer(head))
        return fail("no container " + cydaw::base::Text(static_cast<std::int64_t>(head)) + " on that track; list gives them");
    if (action == "add_branch") {
        if (!graph.editorAddBranch(head))
            return fail("this container takes no more branches");
        return done(head, true);
    }
    if (action == "remove_branch") {
        if (!graph.editorRemoveBranch(head, branch))
            return fail("that branch cannot be removed");
        return done(head, true);
    }
    if (action == "rename") {
        if (!graph.editorRenameBranch(head, branch, text("name")))
            return fail("no such branch");
        return done(head, false);
    }
    if (action == "remove") {
        if (!graph.editorRemoveContainer(head))
            return fail("the container was not removed");
        graph_layout::arrange(graph);
        commitGraph(*target, true);
        return ok(object());
    }
    if (action == "show") {
        if (!ui_.showContainerBranch(*target->track, head, branch))
            return fail("this interface shows no containers");
        return ok(describe(head));
    }
    // A Replacer's instrument: chosen (an instrument of the catalogue), its
    // chain opened in the strip (as a pad's; "open": false closes it).
    if (action == "instrument") {
        if (const auto chosen = studio_.setReplacerInstrument(*target->track, head, text("key").trim()); chosen.failed())
            return fail(chosen.getErrorMessage());
        auto result = describe(head);
        set(result, "instrument", studio_.replacerInstrumentName(*target->track, head));
        return ok(result);
    }
    if (action == "open_instrument") {
        const auto opened = studio_.replacerInstrument(*target->track, head);
        if (!opened)
            return fail("that Replacer has no instrument");
        if (!ui_.openPadChain(*target->track, flag("open", true) ? opened->pad : -1))
            return fail("this interface opens no chains");
        auto result = object();
        set(result, "pad", opened->pad);
        set(result, "instrument", studio_.replacerInstrumentName(*target->track, head));
        return ok(result);
    }
    return fail("action: list, insert, add_device, move, add_branch, remove_branch, rename, remove, show, instrument or "
                "open_instrument");
}

cydaw::base::Value Commands::onDescribeNodeType()
{
    const auto description = catalogueGraph().describeNodeTypeForRemote(text("key").trim());
    if (description.isVoid())
        return fail("no node type \"" + text("key") + "\"; list_devices gives the keys");
    return ok(description);
}

cydaw::base::Value Commands::onNodes()
{
    std::optional<GraphTarget> target;
    if (auto error = targetOrFail(target); !error.isVoid())
        return error;
    auto& graph = target->graph();
    const auto nodeId = static_cast<std::uint64_t>(number("nodeId", 0.0));
    if (command_ == "describe_node") {
        const auto description = graph.describeNodeForRemote(nodeId);
        if (description.isVoid())
            return fail("no card with that id; get_track_graph lists them");
        return ok(description);
    }
    if (command_ == "add_node") {
        const auto position = has("x") && has("y") ? cydaw::base::Point<float>(static_cast<float>(number("x", 0.5)),
                                                                        static_cast<float>(number("y", 0.5)))
                                                   : cydaw::base::Point<float>(-1'000.0f, -1'000.0f);
        const auto id = graph.addNodeForRemote(text("key").trim(), position);
        if (id == 0)
            return fail("no node type \"" + text("key") + "\"; list_devices gives the keys");
        commitGraph(*target, true);
        auto result = graph.describeNodeForRemote(id);
        set(result, "graph", graphSummary(*target));
        return ok(result);
    }
    if (command_ == "connect" || command_ == "disconnect") {
        const auto source = static_cast<std::uint64_t>(number("source", 0.0));
        const auto destination = static_cast<std::uint64_t>(number("destination", 0.0));
        if (command_ == "connect") {
            if (!graph.connectNodesForRemote(source, destination,
                                             static_cast<std::uint64_t>(number("sourcePort", 0.0)),
                                             static_cast<std::uint64_t>(number("destinationPort", 0.0))))
                return fail("the cable was refused: check the ids with get_track_graph"
                            " and the ports with describe_node");
            // A control cable onto a knob: "set" its value, or "modulate" it
            // around its value by amount (-1..1) of its range.
            if (has("mode") || has("amount")) {
                const auto port = static_cast<std::uint64_t>(number("destinationPort", 0.0));
                const auto cables = graph.editorConnections();
                const auto made = std::find_if(cables.rbegin(), cables.rend(), [&](const auto& cable) {
                    return cable.source == source && cable.destination == destination
                           && (port == 0 || cable.destinationPort == port);
                });
                if (made == cables.rend() || !made->drivesParameter) {
                    commitGraph(*target, true);
                    return fail("the cable is made, but it drives no knob: a mode is for a control cable onto a parameter");
                }
                const auto modeText = text("mode").trim().toLowerCase();
                const auto mode = has("mode") ? (modeText == "modulate" || modeText == "1" ? 1 : 0) : made->mode;
                (void) graph.editorSetConnectionMode(made->source, made->sourcePort, made->destination,
                                                     made->destinationPort, mode,
                                                     has("amount") ? static_cast<float>(number("amount", 0.5))
                                                                   : made->amount);
            }
        } else if (graph.disconnectNodesForRemote(source, destination) == 0) {
            return fail("no cable between those cards");
        }
        commitGraph(*target, true);
        return ok(graphSummary(*target));
    }
    if (command_ == "move_device") {
        // move_device {track, nodeId, before}: the device moved along its
        // chain, just before the card `before` (0 or none: last), as a drag
        // in the device panel does.
        const auto before = static_cast<std::uint64_t>(number("before", 0.0));
        if (!graph.editorMoveInChain(nodeId, before))
            return fail("that device cannot move there (an instrument's voice, a card the signal does not go through, or it is "
                        "already there)");
        graph_layout::arrange(graph);
        commitGraph(*target, true);
        return ok(graphSummary(*target));
    }
    if (command_ == "set_node") {
        std::optional<cydaw::base::Point<float>> position;
        if (has("x") && has("y"))
            position = cydaw::base::Point<float>(static_cast<float>(number("x", 0.0)), static_cast<float>(number("y", 0.0)));
        if (!graph.setNodePresentationForRemote(nodeId, text("title"), position))
            return fail("no card with that id");
        // Folded to its title in the device panel and the graph.
        if (has("collapsed"))
            (void) graph.editorSetCollapsed(nodeId, flag("collapsed", false));
        // Switched off: the sound goes past it (an instrument falls silent).
        if (has("bypassed"))
            (void) graph.editorSetBypassed(nodeId, flag("bypassed", false));
        commitGraph(*target, true);
        return ok(graph.describeNodeForRemote(nodeId));
    }
    if (command_ == "set_node_parameter") {
        const auto key = "node." + cydaw::base::Text(static_cast<std::int64_t>(nodeId)) + "." + text("parameter").trim();
        if (!has("value") || !graph.setGraphInterfaceParameter(key, number("value", 0.0)))
            return fail("no parameter \"" + text("parameter") + "\" on that card; describe_node_type lists them");
        commitGraph(*target, false);
        auto result = object();
        set(result, "key", key);
        set(result, "value", number("value", 0.0));
        return ok(result);
    }
    if (command_ == "expose_parameter") {
        const auto key = text("key").trim();
        const auto interfaceState = graph.graphInterfaceState();
        const auto current = std::find_if(interfaceState.parameters.begin(), interfaceState.parameters.end(),
                                          [&key](const auto& parameter) { return parameter.key == key; });
        if (current == interfaceState.parameters.end())
            return fail("no published parameter \"" + key + "\"");
        const auto device = has("device") ? flag("device", true) : current->showInDevice;
        const auto host = has("host") ? flag("host", true) : current->publishToHost;
        if (!graph.setPublishedParameterExposure(key, device, host))
            return fail("the exposure could not be changed");
        commitGraph(*target, true);
        auto result = object();
        set(result, "key", key);
        set(result, "device", device);
        set(result, "host", host);
        return ok(result);
    }
    if (command_ == "add_comment") {
        const auto id = graph.addCommentForRemote(
            text("title"), text("text"),
            { static_cast<float>(number("x", 0.1)), static_cast<float>(number("y", 0.1)) },
            { static_cast<float>(number("width", 0.0)), static_cast<float>(number("height", 0.0)) });
        commitGraph(*target, true);
        auto result = object();
        set(result, "commentId", idOf(id));
        return ok(result);
    }
    // remove_comment
    const auto commentId = idFrom(request_.getProperty("commentId", cydaw::base::Value()));
    if (!graph.removeCommentForRemote(commentId))
        return fail("no comment with that id");
    commitGraph(*target, true);
    auto result = object();
    set(result, "removed", true);
    return ok(result);
}

cydaw::base::Value Commands::onGraphEdit()
{
    // {track ("workshop"), action, ...}: the gestures of the graph editor. A
    // cable is {source, destination} and, when several join the two cards,
    // {sourcePort, destinationPort}; positions are canvas fractions, as
    // set_node's.
    //   status: what is wrong with the graph (which card, whether the sound
    //     from before goes on), its comments, the points of its cables, the
    //     card listened to;
    //   insert {key, cable, x, y}: a new card in the way of a cable;
    //   splice {nodeId, cable}: a card already there, not cabled yet;
    //   move_cable {cable, node, port, end ("source" | "destination")};
    //   move_socket {nodeId, port, input, node, toPort} / cut_socket {nodeId, port, input};
    //   cut {cable}: that cable alone;
    //   remove {nodeIds, keepCables}: what fed them joined to what they fed;
    //   copy {nodeIds, commentIds} / cut_cards / paste {x, y} / duplicate {nodeIds};
    //   move {nodeIds, dx, dy}; align {nodeIds, how: left | right | top |
    //     bottom | column | row | spread_across | spread_down | level};
    //   bypass {nodeIds, on};
    //   comment {commentId (0: a new one), title, x, y, width, height, colour "#rrggbb"};
    //   points {cable, points: [[x, y], ...]};
    //   listen {nodeId, port} (0: the whole graph again);
    //   and those of GraphRemote.cpp (probe, find, tidy, link, function_…).
    std::optional<GraphTarget> target;
    if (auto error = targetOrFail(target); !error.isVoid())
        return error;
    auto& graph = target->graph();
    const auto action = text("action").trim().toLowerCase();
    const auto nodeId = static_cast<std::uint64_t>(number("nodeId", 0.0));
    const auto idsOf = [this](const char* name) {
        std::vector<std::uint64_t> ids;
        if (const auto* list = request_.getProperty(name, cydaw::base::Value()).getArray())
            for (const auto& item : *list)
                ids.push_back(idFrom(item));
        return ids;
    };
    auto nodeIds = idsOf("nodeIds");
    if (nodeIds.empty() && nodeId != 0)
        nodeIds.push_back(nodeId);
    const auto position = [this](const float x, const float y) {
        return cydaw::base::Point<float>(static_cast<float>(number("x", x)), static_cast<float>(number("y", y)));
    };
    const auto cable = [this, &graph]() -> std::optional<app::GraphDocument::EditorConnection> {
        const auto source = static_cast<std::uint64_t>(number("source", 0.0));
        const auto destination = static_cast<std::uint64_t>(number("destination", 0.0));
        const auto sourcePort = static_cast<std::uint64_t>(number("sourcePort", 0.0));
        const auto destinationPort = static_cast<std::uint64_t>(number("destinationPort", 0.0));
        for (const auto& item : graph.editorConnections())
            if (item.source == source && item.destination == destination && (sourcePort == 0 || item.sourcePort == sourcePort)
                && (destinationPort == 0 || item.destinationPort == destinationPort))
                return item;
        return std::nullopt;
    };
    const auto noCable = "no cable between those cards (get_track_graph lists them)";
    const auto cards = [this](const std::vector<std::uint64_t>& ids) {
        cydaw::base::Array<cydaw::base::Value> list;
        for (const auto id : ids)
            list.add(static_cast<std::int64_t>(id));
        auto result = object();
        set(result, "nodeIds", list);
        return result;
    };
    // The sound changed: told as the other graph commands do.
    const auto edited = [&](cydaw::base::Value result) {
        commitGraph(*target, true);
        set(result, "graph", graphSummary(*target));
        return ok(result);
    };
    if (action == "status") {
        auto result = object();
        // As the graph is now, whether or not it was played since.
        (void) graph.nativeDspGraph();
        const auto problem = graph.nativeDspProblem();
        using Kind = GraphSlot::Problem::Kind;
        set(result, "problem", problem.kind == Kind::broken ? "broken" : problem.kind == Kind::silent ? "silent" : "none");
        if (problem.kind != Kind::none) {
            set(result, "message", problem.message);
            set(result, "problemNode", static_cast<std::int64_t>(problem.node));
        }
        set(result, "soundHeld", target->slot->held());
        const auto listening = studio_.listening();
        set(result, "listening", static_cast<std::int64_t>(listening.slot == target->slot ? listening.node : 0));
        cydaw::base::Array<cydaw::base::Value> comments;
        for (const auto& comment : graph.editorComments()) {
            auto entry = object();
            set(entry, "commentId", idOf(comment.id));
            set(entry, "title", comment.title);
            set(entry, "x", comment.position.x);
            set(entry, "y", comment.position.y);
            set(entry, "width", comment.size.x);
            set(entry, "height", comment.size.y);
            comments.add(entry);
        }
        set(result, "comments", comments);
        cydaw::base::Array<cydaw::base::Value> places;
        for (const auto& node : graph.editorNodes()) {
            auto entry = object();
            set(entry, "id", static_cast<std::int64_t>(node.id));
            set(entry, "x", node.position.x);
            set(entry, "y", node.position.y);
            set(entry, "bypassed", node.bypassed);
            if (node.problem.isNotEmpty())
                set(entry, "problem", node.problem);
            places.add(entry);
        }
        set(result, "cards", places);
        cydaw::base::Array<cydaw::base::Value> led;
        cydaw::base::Array<cydaw::base::Value> namedCables;
        for (const auto& item : graph.editorConnections()) {
            if (item.points.empty() && item.link.isEmpty())
                continue;
            auto entry = object();
            set(entry, "source", static_cast<std::int64_t>(item.source));
            set(entry, "destination", static_cast<std::int64_t>(item.destination));
            if (item.link.isNotEmpty()) {
                set(entry, "name", item.link);
                namedCables.add(entry);
                continue;
            }
            cydaw::base::Array<cydaw::base::Value> points;
            for (const auto& point : item.points) {
                cydaw::base::Array<cydaw::base::Value> pair;
                pair.add(point.x);
                pair.add(point.y);
                points.add(pair);
            }
            set(entry, "points", points);
            led.add(entry);
        }
        set(result, "ledCables", led);
        set(result, "namedCables", namedCables);
        return ok(result);
    }
    if (action == "insert" || action == "splice" || action == "move_cable" || action == "cut" || action == "points") {
        const auto wire = cable();
        if (!wire)
            return fail(noCable);
        if (action == "insert") {
            cydaw::base::Text error;
            const auto id = graph.editorInsertOnCable(text("key").trim(), position(0.5f, 0.5f), *wire, error);
            if (id == 0)
                return fail(error.isNotEmpty() ? error : "no node type \"" + text("key") + "\"; list_devices gives the keys");
            return edited(cards({ id }));
        }
        if (action == "splice") {
            if (const auto error = graph.editorSplice(nodeId, *wire); error.isNotEmpty())
                return fail(error);
            return edited(cards({ nodeId }));
        }
        if (action == "move_cable") {
            const auto node = static_cast<std::uint64_t>(number("node", 0.0));
            const auto port = static_cast<std::uint64_t>(number("port", 0.0));
            const auto error = text("end").equalsIgnoreCase("source")
                                   ? graph.editorMoveCable(*wire, node, port, wire->destination, wire->destinationPort)
                                   : graph.editorMoveCable(*wire, wire->source, wire->sourcePort, node, port);
            if (error.isNotEmpty())
                return fail(error);
            return edited(object());
        }
        if (action == "cut") {
            (void) graph.editorDisconnect(wire->source, wire->sourcePort, wire->destination, wire->destinationPort);
            return edited(object());
        }
        std::vector<cydaw::base::Point<float>> points;
        if (const auto* list = request_.getProperty("points", cydaw::base::Value()).getArray())
            for (const auto& item : *list)
                if (const auto* pair = item.getArray(); pair != nullptr && pair->size() == 2)
                    points.push_back({ static_cast<float>(static_cast<double>((*pair)[0])), static_cast<float>(static_cast<double>((*pair)[1])) });
        if (!graph.editorSetCablePoints(*wire, points, true))
            return fail("the cable already goes that way");
        return ok(object());
    }
    if (action == "move_socket" || action == "cut_socket") {
        const auto port = static_cast<std::uint64_t>(number("port", 0.0));
        const auto input = flag("input", true);
        cydaw::base::Text error;
        const auto count = action == "cut_socket"
                               ? graph.editorCutSocketCables(nodeId, port, input)
                               : graph.editorMoveSocketCables(nodeId, port, input, static_cast<std::uint64_t>(number("node", 0.0)),
                                                              static_cast<std::uint64_t>(number("toPort", 0.0)), error);
        if (count == 0)
            return fail(error.isNotEmpty() ? error : "no cable on that socket");
        auto result = object();
        set(result, "cables", count);
        return edited(result);
    }
    if (action == "remove") {
        const auto count = graph.editorNodes().size();
        if (flag("keepCables", false))
            (void) graph.editorRemoveKeepingCables(nodeIds);
        else
            graph.editorRemoveNodes(nodeIds);
        if (graph.editorNodes().size() == count)
            return fail("no such cards, or the track's own input or output");
        return edited(object());
    }
    if (action == "copy" || action == "cut_cards") {
        auto copied = graph.editorCopy(nodeIds, idsOf("commentIds"));
        if (copied.isVoid())
            return fail("nothing to copy among those cards");
        studio_.graphClipboard() = std::move(copied);
        if (action == "copy")
            return ok(cards(nodeIds));
        graph.editorRemoveNodes(nodeIds);
        return edited(object());
    }
    if (action == "paste" || action == "duplicate") {
        const auto made = action == "duplicate" ? graph.editorDuplicate(nodeIds) : studio_.pasteCards(*target->slot, position(0.5f, 0.5f));
        if (made.empty())
            return fail(action == "paste" ? "nothing copied, or these cards cannot live in that graph" : "no card to duplicate");
        return edited(cards(made));
    }
    if (action == "move") {
        const auto dx = static_cast<float>(number("dx", 0.0));
        const auto dy = static_cast<float>(number("dy", 0.0));
        std::vector<std::pair<std::uint64_t, cydaw::base::Point<float>>> positions;
        for (const auto& node : graph.editorNodes())
            if (std::ranges::find(nodeIds, node.id) != nodeIds.end())
                positions.push_back({ node.id, { node.position.x + dx, node.position.y + dy } });
        if (positions.empty())
            return fail("no such cards");
        graph.editorMoveNodes(positions, true);
        return ok(cards(nodeIds));
    }
    if (action == "align") {
        using Align = GraphScene::Align;
        static const std::map<std::string, Align> hows { { "left", Align::left }, { "right", Align::right }, { "top", Align::top },
            { "bottom", Align::bottom }, { "column", Align::column }, { "row", Align::row }, { "spread_across", Align::spreadAcross },
            { "spread_down", Align::spreadDown }, { "level", Align::level } };
        const auto how = hows.find(text("how").trim().toLowerCase().toStdString());
        if (how == hows.end())
            return fail("how: left, right, top, bottom, column, row, spread_across, spread_down or level");
        GraphScene scene;
        scene.read(*target->slot, false);
        scene.place({});
        const auto positions = scene.aligned(nodeIds, how->second);
        if (positions.empty())
            return fail("nothing to line up among those cards");
        graph.editorMoveNodes(positions, true);
        return ok(cards(nodeIds));
    }
    if (action == "bypass") {
        const auto on = flag("on", true);
        std::vector<std::uint64_t> switched;
        {
            const app::GraphDocument::EditorGroup one(graph);
            for (const auto id : nodeIds)
                if (graph.editorSetBypassed(id, on))
                    switched.push_back(id);
        }
        if (switched.empty())
            return fail("no such card to bypass");
        return edited(cards(switched));
    }
    if (action == "comment") {
        auto id = idFrom(request_.getProperty("commentId", cydaw::base::Value()));
        const app::GraphDocument::EditorGroup one(graph);
        if (id == 0) {
            id = graph.editorAddComment(has("title") ? text("title") : cydaw::base::Text("Comment"), position(0.1f, 0.1f),
                                        { static_cast<float>(number("width", 0.15)), static_cast<float>(number("height", 0.2)) });
        } else {
            const auto comments = graph.editorComments();
            const auto found = std::ranges::find_if(comments, [id](const auto& comment) { return comment.id == id; });
            if (found == comments.end())
                return fail("no comment with that id");
            (void) graph.editorSetComment(id, has("title") ? text("title") : found->title, position(found->position.x, found->position.y),
                                          { static_cast<float>(number("width", found->size.x)),
                                            static_cast<float>(number("height", found->size.y)) },
                                          true);
        }
        if (has("colour"))
            (void) graph.editorSetCommentColour(
                id, cydaw::base::Colour(0xff000000u
                                        | static_cast<std::uint32_t>(text("colour").trim().trimCharactersAtStart("#").getHexValue32())));
        auto result = object();
        set(result, "commentId", idOf(id));
        return ok(result);
    }
    if (action == "listen") {
        if (nodeId == 0)
            studio_.stopListening();
        else if (!studio_.listenAt(*target->slot, nodeId, static_cast<std::uint64_t>(number("port", 0.0))))
            return fail("that card cannot be heard alone: it plays inside the instrument's voices, it gives no sound, or the graph is "
                        "inside a device");
        auto result = object();
        set(result, "listening", static_cast<std::int64_t>(studio_.listening().node));
        return ok(result);
    }
    // Signals, finding, functions, names of cables, sockets (GraphRemote.cpp).
    if (auto answer = graph_remote::run(studio_, *target->slot, target->track, target->workshop, action, request_)) {
        if (answer->error.isNotEmpty())
            return fail(answer->error);
        return answer->sound ? edited(answer->result) : ok(answer->result);
    }
    return fail("unknown graph_edit action \"" + action + "\"");
}

// ---- Audio clips and automation ------------------------------------------------------------------

cydaw::base::Value Commands::onClipLanes()
{
    // clip_lanes {track, scene | clipId, event?, lanes?: {name: [[seconds, value], ...]}}:
    // an audio clip's automation lanes ("volume" dB, "pan" -1..1, a card's
    // knob by its binding), read, or set lane by lane (an empty list removes
    // one); seconds of the clip's content. With event (a sound's id,
    // audio_events / list_audio_clips give them): that sound's own lanes
    // ("volume" dB, "pan" -1..1, "pitch" semitones), in its own seconds.
    // On a MIDI track {clip | clipId | scene}: a MIDI clip's lanes, in beats
    // of its content; there "cc.0" to "cc.119" (0..127), "pressure" (0..127)
    // and "pitchbend" (-1..1) too, what the clip sends its instrument beside
    // its notes. A pedal's points (cc.64 to cc.69) are steps; a pedal, a bend
    // or a pressure is at rest until its first point.
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    if (track->midi) {
        const auto info = midiInfo(track->id);
        const auto wanted = idFrom(request_.getProperty("clipId", cydaw::base::Value()));
        const auto name = text("clip").trim();
        const Engine::MidiClip* clip = nullptr;
        if (info)
            for (const auto& one : info->clips)
                if (clip == nullptr
                    && (has("scene") ? one.launcherScene == static_cast<int>(number("scene", -1.0))
                        : wanted != 0 ? one.id == wanted
                                      : name.isEmpty() || one.name.equalsIgnoreCase(name)))
                    clip = &one;
        if (clip == nullptr)
            return fail("no such MIDI clip on that track; list_notes gives them");
        auto lanes = clip->lanes;
        if (const auto* given = request_.getProperty("lanes", cydaw::base::Value()).getDynamicObject()) {
            const auto choices = studio_.clipLaneChoices(track->ref());
            for (const auto& property : given->getProperties()) {
                const auto lane = property.name.toString();
                const auto sent = app::clip_controllers::sentBy(lane);
                if (!sent && std::none_of(choices.begin(), choices.end(), [&lane](const auto& choice) { return choice.binding == lane; }))
                    return fail("no value a curve can move is named \"" + lane + "\" on that track: volume, pan, cc.0 to cc.119, pitchbend, "
                                "pressure, or a key of list_parameters (an instrument's inner voice cards have none)");
                auto points = lanePoints(property.value);
                if (sent) {
                    std::ranges::stable_sort(points, {}, &Engine::AutomationPoint::timeSeconds);
                    points = app::clip_controllers::fromRest(*sent, std::move(points));
                    for (auto& point : points) {
                        point.valueDb = static_cast<float>(
                            midi::controllers::fromMessage(*sent, midi::controllers::toMessage(*sent, point.valueDb)));
                        // (A pedal is down or up, nothing between.)
                        if (midi::controllers::isSwitch(*sent))
                            point.curve = Engine::AutomationCurve::hold;
                    }
                }
                if (points.empty())
                    lanes.erase(lane);
                else
                    lanes[lane] = std::move(points);
            }
            if (!engine_.setMidiClipLanes(track->id, clip->id, lanes))
                return fail("the lanes could not be set");
            studio_.publishParameterAutomation(track->ref());
            studio_.markDirty();
        }
        auto result = object();
        set(result, "clipId", idOf(clip->id));
        set(result, "unit", "beats");
        set(result, "lanes", lanesToVar(lanes));
        return ok(result);
    }
    const auto index = track->index;
    const auto launcher = has("scene");
    const auto scene = static_cast<int>(number("scene", -1.0));
    const auto clipId = idFrom(request_.getProperty("clipId", cydaw::base::Value()));
    std::map<cydaw::base::Text, std::vector<Engine::AutomationPoint>> lanes;
    if (has("event")) {
        // A sound's own lanes.
        const auto eventId = idFrom(request_.getProperty("event", cydaw::base::Value()));
        std::vector<Engine::AudioEvent> events;
        if (launcher) {
            const auto clip = engine_.launcherClip(index, scene);
            if (!clip)
                return fail("no launcher clip in that slot");
            events = clip->events;
        } else {
            events = engine_.audioClipEvents(index, clipId);
        }
        auto sound = std::find_if(events.begin(), events.end(), [eventId](const auto& e) { return e.id == eventId; });
        if (sound == events.end())
            return fail("no sound " + idOf(eventId).toString() + " in that clip (a clip of one sound gets its sounds when edited)");
        if (const auto* given = request_.getProperty("lanes", cydaw::base::Value()).getDynamicObject()) {
            for (const auto& property : given->getProperties()) {
                std::vector<Engine::AutomationPoint> points;
                std::uint64_t id = 1;
                if (const auto* list = property.value.getArray())
                    for (const auto& pair : *list)
                        if (const auto* values = pair.getArray(); values != nullptr && values->size() >= 2)
                            points.push_back({ id++, static_cast<double>((*values)[0]), static_cast<float>(static_cast<double>((*values)[1])) });
                if (points.empty())
                    sound->lanes.erase(property.name.toString());
                else
                    sound->lanes[property.name.toString()] = std::move(points);
            }
            const auto kept = sound->lanes;
            const auto done = launcher ? engine_.replaceLauncherClipEvents(index, scene, std::move(events))
                                       : engine_.replaceAudioClipEvents(index, clipId, std::move(events));
            if (done.failed())
                return fail(done.getErrorMessage());
            studio_.markDirty();
            auto result = object();
            set(result, "lanes", lanesToVar(kept));
            return ok(result);
        }
        auto result = object();
        set(result, "lanes", lanesToVar(sound->lanes));
        return ok(result);
    }
    if (launcher) {
        const auto clip = engine_.launcherClip(index, scene);
        if (!clip)
            return fail("no launcher clip in that slot");
        lanes = clip->lanes;
    } else {
        const auto* clips = engine_.audioClipsView(index);
        if (clips == nullptr)
            return fail("no audio clips on that track");
        const auto found = std::find_if(clips->begin(), clips->end(), [clipId](const auto& c) { return c.id == clipId; });
        if (found == clips->end())
            return fail("no audio clip " + idOf(clipId).toString() + "; list_audio_clips gives them");
        lanes = found->lanes;
    }
    if (const auto* given = request_.getProperty("lanes", cydaw::base::Value()).getDynamicObject()) {
        for (const auto& property : given->getProperties()) {
            std::vector<Engine::AutomationPoint> points;
            std::uint64_t id = 1;
            if (const auto* list = property.value.getArray())
                for (const auto& pair : *list)
                    if (const auto* values = pair.getArray(); values != nullptr && values->size() >= 2)
                        points.push_back({ id++, static_cast<double>((*values)[0]), static_cast<float>(static_cast<double>((*values)[1])) });
            if (points.empty())
                lanes.erase(property.name.toString());
            else
                lanes[property.name.toString()] = std::move(points);
        }
        const auto done = launcher ? engine_.setLauncherClipLanes(index, scene, lanes) : engine_.setAudioClipLanes(index, clipId, lanes);
        if (!done)
            return fail("the lanes could not be set");
        studio_.publishParameterAutomation(track->ref());
        studio_.markDirty();
    }
    auto result = object();
    auto shown = object();
    for (const auto& [name, points] : lanes) {
        cydaw::base::Array<cydaw::base::Value> list;
        for (const auto& point : points)
            list.add(cydaw::base::Array<cydaw::base::Value> { point.timeSeconds, static_cast<double>(point.valueDb) });
        set(shown, name.toRawUTF8(), list);
    }
    set(result, "lanes", shown);
    return ok(result);
}

cydaw::base::Value Commands::onAudioClips()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    // {scene}: the file into that launcher slot, whatever the track (an
    // instrument track's companion holds it: it becomes hybrid).
    if (command_ == "add_audio_clip" && has("scene") && !track->master && !track->bus) {
        const auto scene = static_cast<int>(number("scene", 0.0));
        // No file: an empty clip, a bar long.
        if (!has("file")) {
            if (!studio_.newSlotAudioClip(track->ref(), scene))
                return fail("the empty audio clip could not be made there");
            auto result = object();
            set(result, "scene", scene);
            set(result, "empty", true);
            return ok(result);
        }
        const auto file = fileFor(text("file"));
        if (!file.existsAsFile())
            return fail("no audio file at " + file.getFullPathName());
        if (const auto placed = studio_.placeSlotAudio(track->ref(), scene, file); placed.failed())
            return fail(placed.getErrorMessage());
        auto result = object();
        set(result, "scene", scene);
        set(result, "name", file.getFileNameWithoutExtension());
        return ok(result);
    }
    if (track->midi) {
        // An instrument track's audio clips: on its companion audio track
        // (made for a new one: the track becomes hybrid).
        const auto part = command_ == "add_audio_clip" ? studio_.makePartFor(track->ref(), false) : studio_.partFor(track->ref(), false);
        if (!part)
            return fail("\"" + text("track") + "\" is a MIDI track without audio clips; add_audio_clip makes it hybrid");
        track = remoteOf(*part);
    }
    const auto index = track->index;
    if (command_ == "list_audio_clips")
        return ok(describeAudioClips(index));
    if (command_ == "add_audio_clip") {
        const auto file = has("file") ? fileFor(text("file")) : cydaw::base::File {};
        if (file != cydaw::base::File {} && !file.existsAsFile())
            return fail("no audio file at " + file.getFullPathName());
        auto duration = number("duration", 0.0);
        if (duration <= 0.0) {
            if (file != cydaw::base::File {}) {
                const std::unique_ptr<cydaw::audio::AudioFormatReader> reader(engine_.formatManager().createReaderFor(file));
                if (reader == nullptr)
                    return fail("the file could not be read as audio");
                duration = static_cast<double>(reader->lengthInSamples) / std::max(1.0, reader->sampleRate);
            } else {
                duration = engine_.trackInfo(index).sourceLengthSeconds;
            }
        }
        if (duration <= 0.0)
            return fail("give a duration, or a file with some length");
        const auto clipId = engine_.addAudioClip(index, std::max(0.0, number("start", 0.0)),
                                                 std::max(0.0, number("offset", 0.0)), duration, text("name"),
                                                 0xffff9b2fu, file, std::max(0.0, number("fadeIn", 0.0)),
                                                 std::max(0.0, number("fadeOut", 0.0)));
        if (clipId == 0)
            return fail("the clip could not be added");
        studio_.markDirty();
        auto result = describeAudioClips(index);
        set(result, "clipId", idOf(clipId));
        return ok(result);
    }
    const auto clipId = idFrom(request_.getProperty("clipId", cydaw::base::Value()));
    if (clipId == 0)
        return fail("clipId is required; list_audio_clips gives them");
    if (command_ == "move_audio_clip") {
        if (!engine_.moveAudioClip(index, clipId, std::max(0.0, number("start", 0.0))))
            return fail("no audio clip with that id on that track");
        studio_.markDirty();
        auto result = describeAudioClips(index);
        set(result, "clipId", idOf(clipId));
        set(result, "start", number("start", 0.0));
        return ok(result);
    }
    // duplicate_audio_clip
    const auto copy = engine_.duplicateAudioClip(index, clipId, has("start") ? number("start", 0.0) : -1.0);
    if (copy == 0)
        return fail("no audio clip with that id on that track");
    studio_.markDirty();
    auto result = describeAudioClips(index);
    set(result, "clipId", idOf(copy));
    return ok(result);
}

cydaw::base::Value Commands::onEditAudioClip()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    if (track->midi || track->bus || track->master)
        return fail("\"" + text("track") + "\" is not an audio track");
    const auto index = track->index;
    if (command_ == "range_edit") {
        using Operation = Engine::ArrangementRangeOperation;
        const auto operation = text("operation");
        const auto kind = operation == "split"     ? std::optional<Operation>(Operation::splitAtBoundaries)
                          : operation == "crop"    ? std::optional<Operation>(Operation::cropToRange)
                          : operation == "silence" ? std::optional<Operation>(Operation::silenceRange)
                                                   : std::optional<Operation> {};
        if (!kind)
            return fail("operation is split, crop or silence");
        std::vector<std::uint64_t> clipIds;
        if (const auto* ids = request_.getProperty("clipIds", cydaw::base::Value()).getArray())
            for (const auto& id : *ids)
                clipIds.push_back(idFrom(id));
        if (clipIds.empty())
            if (const auto* clips = engine_.audioClipsView(index))
                for (const auto& clip : *clips)
                    clipIds.push_back(clip.id);
        (void) engine_.editAudioClipRange(index, clipIds, std::max(0.0, number("start", 0.0)),
                                          std::max(0.0, number("end", 0.0)), *kind);
        studio_.markDirty();
        return ok(describeAudioClips(index));
    }
    const auto clipId = idFrom(request_.getProperty("clipId", cydaw::base::Value()));
    const auto clip = engine_.audioClip(index, clipId);
    if (!clip)
        return fail("no audio clip with that id; list_audio_clips gives them");
    if (command_ == "edit_audio") {
        // {operation, start, length (seconds of its source), level?, curve?}:
        // a destructive edit of the clip's sound (kept in its history).
        const auto name = text("operation").trim().toLowerCase();
        using Op = app::AudioEditOperation;
        struct Kind {
            const char* key;
            Op operation;
            const char* label;
        };
        const Kind kinds[] = {
            { "fade-in", Op::fadeIn, ui::L("Fondu entrant", "Fade in") },
            { "fade-out", Op::fadeOut, ui::L("Fondu sortant", "Fade out") },
            { "silence", Op::silence, ui::L("Silence", "Silence") },
            { "reverse", Op::reverse, ui::L("Inverser", "Reverse") },
            { "gain", Op::amplify, ui::L("Gain", "Gain") },
            { "normalize", Op::normalisePeak, ui::L("Normaliser", "Normalize") },
            { "dc", Op::removeDcOffset, ui::L("Retirer le continu", "Remove the DC offset") },
            { "polarity", Op::invertPolarity, ui::L("Inverser la phase", "Invert the polarity") },
            { "swap", Op::swapStereo, ui::L("Échanger les canaux", "Swap the channels") },
            { "cut", Op::cut, ui::L("Couper", "Cut") },
            { "crop", Op::crop, ui::L("Rogner", "Crop") },
            { "insert-silence", Op::insertSilence, ui::L("Insérer du silence", "Insert silence") },
            { "paste", Op::paste, ui::L("Coller", "Paste") },
        };
        const Kind* kind = nullptr;
        for (const auto& candidate : kinds)
            if (name == candidate.key)
                kind = &candidate;
        if (kind == nullptr)
            return fail("operation is fade-in, fade-out, silence, reverse, gain, normalize, dc, polarity, swap, cut, crop, "
                        "insert-silence or paste");
        app::AudioEditRequest request;
        request.operation = kind->operation;
        request.levelDb = static_cast<float>(number("level", kind->operation == Op::normalisePeak ? -1.0 : 0.0));
        const auto curve = text("curve").trim().toLowerCase();
        request.curve = curve == "equal-power" ? app::FadeCurve::equalPower
                        : curve == "slow"      ? app::FadeCurve::slowStart
                        : curve == "fast"      ? app::FadeCurve::fastStart
                                               : app::FadeCurve::linear;
        const auto edited = studio_.editAudioClip(track->ref(), clipId, request, std::max(0.0, number("start", clip->sourceOffsetSeconds)),
                                                  std::max(0.0, number("length", clip->sourceDurationSeconds)),
                                                  cydaw::base::Text::fromUTF8(kind->label));
        if (edited.failed())
            return fail(edited.getErrorMessage());
        return ok(describeAudioClips(index));
    }
    if (command_ == "copy_audio") {
        studio_.copyAudio(clip->sourceFile, std::max(0.0, number("start", clip->sourceOffsetSeconds)),
                          std::max(0.0, number("length", clip->sourceDurationSeconds)));
        auto result = object();
        set(result, "copied", studio_.audioClipboard().has_value());
        return ok(result);
    }
    if (command_ == "audio_clip_history") {
        // {version?}: the clip's versions (its destructive edits), one of
        // them played.
        if (has("version") && !engine_.setAudioClipVersion(index, clipId, static_cast<std::size_t>(std::max(0.0, number("version", 0.0)))))
            return fail("no such version");
        if (has("version"))
            studio_.markDirty();
        const auto now = engine_.audioClip(index, clipId);
        cydaw::base::Array<cydaw::base::Value> versions;
        for (const auto& version : now->versions) {
            auto entry = object();
            set(entry, "label", version.label);
            set(entry, "file", version.file.getFullPathName());
            set(entry, "duration", version.durationSeconds);
            set(entry, "sourceLength", version.sourceLengthSeconds);
            versions.add(entry);
        }
        auto result = object();
        set(result, "versions", versions);
        set(result, "version", static_cast<int>(now->version));
        set(result, "duration", now->durationSeconds);
        return ok(result);
    }
    if (command_ == "audio_events") {
        // {action: list | add | move | trim | split | remove | duplicate | set
        //  | edit, eventId, file, start, end, at, gainDb, fadeIn, fadeOut,
        //  stretchMode, operation, level}: the sounds a clip is made of, on
        // its own timeline (seconds from its start). A clip of one sound
        // lists that sound; changing it makes the clip a timeline of events.
        const auto action = text("action").trim().toLowerCase();
        const auto eventId = idFrom(request_.getProperty("eventId", cydaw::base::Value()));
        const auto events = engine_.audioClipEvents(index, clipId);
        const auto event = std::find_if(events.begin(), events.end(), [eventId](const auto& e) { return e.id == eventId; });
        const auto needsEvent = action == "move" || action == "trim" || action == "split" || action == "remove" || action == "duplicate"
                                || action == "set" || action == "edit";
        if (needsEvent && event == events.end())
            return fail("no event with that id in that clip; action list gives them");
        auto result = object();
        if (action == "add") {
            std::uint64_t added {};
            if (const auto done = engine_.addAudioClipEventFromFile(index, clipId, fileFor(text("file")), std::max(0.0, number("start", 0.0)),
                                                                    &added);
                done.failed())
                return fail(done.getErrorMessage());
            set(result, "eventId", idOf(added));
        } else if (action == "move") {
            if (!engine_.updateAudioClipEvent(index, clipId, eventId, number("start", event->startSeconds),
                                              event->sourceOffsetSeconds, event->durationSeconds, event->sourceDurationSeconds))
                return fail("the event could not be moved");
        } else if (action == "trim") {
            // Its edges on the clip's timeline, its sound staying in place.
            const auto ratio = event->sourceDurationSeconds / std::max(1.0e-6, event->durationSeconds);
            const auto start = number("start", event->startSeconds);
            const auto stop = number("end", event->startSeconds + event->durationSeconds);
            const auto offset = event->sourceOffsetSeconds + (start - event->startSeconds) * ratio;
            if (offset < -1.0e-9 || stop - start < 0.001
                || offset + (stop - start) * ratio > std::max(event->sourceLengthSeconds, event->sourceOffsetSeconds + event->sourceDurationSeconds) + 1.0e-6)
                return fail("those edges go past the event's sound");
            if (!engine_.updateAudioClipEvent(index, clipId, eventId, start, std::max(0.0, offset), stop - start, (stop - start) * ratio))
                return fail("the event could not be trimmed");
        } else if (action == "split") {
            const auto made = engine_.splitAudioClipEvent(index, clipId, eventId, number("at", event->startSeconds));
            if (made == 0)
                return fail("the event does not split there");
            set(result, "eventId", idOf(made));
        } else if (action == "remove") {
            if (!engine_.removeAudioClipEvent(index, clipId, eventId))
                return fail("the event could not be removed");
        } else if (action == "duplicate") {
            auto all = events;
            auto copy = *event;
            copy.id = 0;
            copy.startSeconds = has("start") ? number("start", 0.0) : event->startSeconds + event->durationSeconds;
            for (auto& marker : copy.stretchMarkers)
                marker.id = 0;
            all.push_back(copy);
            if (const auto done = engine_.replaceAudioClipEvents(index, clipId, std::move(all)); done.failed())
                return fail(done.getErrorMessage());
        } else if (action == "set") {
            if (has("gainDb") || has("stretchMode")) {
                const auto stretch = stretchModeNamed(text("stretchMode"), event->stretchMode);
                if (!engine_.setAudioClipEventProperties(index, clipId, eventId, static_cast<float>(number("gainDb", event->gainDb)),
                                                         event->sourceTempoBpm, stretch))
                    return fail("the event refused those settings");
            }
            if (has("pitch")) {
                // Its own transposition, its length kept; on the events as
                // they are now (the settings above may have changed them).
                auto all = engine_.audioClipEvents(index, clipId);
                for (auto& item : all)
                    if (item.id == eventId)
                        item.pitchSemitones = cydaw::base::limit(-48.0, 48.0, number("pitch", 0.0));
                if (const auto done = engine_.replaceAudioClipEvents(index, clipId, std::move(all)); done.failed())
                    return fail(done.getErrorMessage());
            }
            if ((has("fadeIn") || has("fadeOut"))
                && !engine_.updateAudioClipEvent(index, clipId, eventId, event->startSeconds, event->sourceOffsetSeconds,
                                                 event->durationSeconds, event->sourceDurationSeconds,
                                                 has("fadeIn") ? std::max(0.0, number("fadeIn", 0.0)) : -1.0,
                                                 has("fadeOut") ? std::max(0.0, number("fadeOut", 0.0)) : -1.0))
                return fail("the event refused those fades");
        } else if (action == "edit") {
            const auto operation = text("operation").trim().toLowerCase();
            app::AudioEditRequest request;
            request.operation = operation == "normalize"  ? app::AudioEditOperation::normalisePeak
                                : operation == "reverse"  ? app::AudioEditOperation::reverse
                                : operation == "polarity" ? app::AudioEditOperation::invertPolarity
                                : operation == "gain"     ? app::AudioEditOperation::amplify
                                                          : app::AudioEditOperation::removeDcOffset;
            if (operation != "normalize" && operation != "reverse" && operation != "polarity" && operation != "gain" && operation != "dc")
                return fail("operation is normalize, reverse, polarity, gain or dc");
            request.levelDb = static_cast<float>(number("level", operation == "normalize" ? -1.0 : 0.0));
            if (const auto done = studio_.editAudioEvent(track->ref(), clipId, eventId, request); done.failed())
                return fail(done.getErrorMessage());
        } else if (action.isNotEmpty() && action != "list") {
            return fail("action is list, add, move, trim, split, remove, duplicate, set or edit");
        }
        if (action.isNotEmpty() && action != "list")
            studio_.markDirty();
        const auto now = engine_.audioClip(index, clipId);
        cydaw::base::Array<cydaw::base::Value> list;
        for (const auto& item : engine_.audioClipEvents(index, clipId)) {
            auto entry = object();
            set(entry, "id", idOf(item.id));
            set(entry, "name", item.name);
            set(entry, "file", item.sourceFile.getFullPathName());
            set(entry, "start", item.startSeconds);
            set(entry, "duration", item.durationSeconds);
            set(entry, "offset", item.sourceOffsetSeconds);
            set(entry, "sourceDuration", item.sourceDurationSeconds);
            set(entry, "gainDb", item.gainDb);
            set(entry, "fadeIn", item.fadeInSeconds);
            set(entry, "fadeOut", item.fadeOutSeconds);
            set(entry, "pitch", item.pitchSemitones);
            set(entry, "stretchMode", stretchModeName(item.stretchMode));
            if (!item.lanes.empty())
                set(entry, "lanes", lanesToVar(item.lanes));
            list.add(entry);
        }
        set(result, "events", list);
        set(result, "eventTimeline", now && now->usesEventTimeline);
        set(result, "duration", now ? now->durationSeconds : 0.0);
        return ok(result);
    }
    if (command_ == "audio_takes") {
        // {action: list | add | activate | remove | comp | flatten, file,
        //  shift, take, comp: [{start, end, take}]}: the clip's takes and the
        // passages it plays of each; flatten makes the comp one file.
        const auto action = text("action").trim().toLowerCase();
        if (action == "add") {
            std::vector<Engine::AudioTake> takes;
            takes.push_back({ {}, fileFor(text("file")), 0.0, number("shift", 0.0) });
            if (const auto added = engine_.addAudioTakes(index, clipId, std::move(takes), flag("activate", true)); added.failed())
                return fail(added.getErrorMessage());
        } else if (action == "activate") {
            if (!engine_.setActiveAudioTake(index, clipId, static_cast<std::size_t>(std::max(0.0, number("take", 0.0)))))
                return fail("no such take");
            (void) engine_.setAudioClipComp(index, clipId, {});
        } else if (action == "remove") {
            if (!engine_.removeAudioTake(index, clipId, static_cast<std::size_t>(std::max(0.0, number("take", 0.0)))))
                return fail("that take could not be removed");
        } else if (action == "comp") {
            std::vector<Engine::CompSegment> comp;
            if (const auto* parts = request_.getProperty("comp", {}).getArray())
                for (const auto& part : *parts)
                    comp.push_back({ static_cast<double>(part.getProperty("start", 0.0)), static_cast<double>(part.getProperty("end", 0.0)),
                                     static_cast<std::size_t>(std::max(0, static_cast<int>(part.getProperty("take", 0)))) });
            if (!engine_.setAudioClipComp(index, clipId, std::move(comp)))
                return fail("the passages were refused");
        } else if (action == "flatten") {
            if (const auto done = studio_.flattenAudioClipComp(track->ref(), clipId); done.failed())
                return fail(done.getErrorMessage());
        } else if (action.isNotEmpty() && action != "list") {
            return fail("action is list, add, activate, remove, comp or flatten");
        }
        if (action.isNotEmpty() && action != "list")
            studio_.markDirty();
        const auto now = engine_.audioClip(index, clipId);
        cydaw::base::Array<cydaw::base::Value> takes;
        for (const auto& take : now->takes) {
            auto entry = object();
            set(entry, "name", take.name);
            set(entry, "file", take.sourceFile.getFullPathName());
            set(entry, "shift", take.shiftSeconds);
            set(entry, "length", take.sourceLengthSeconds);
            takes.add(entry);
        }
        cydaw::base::Array<cydaw::base::Value> comp;
        for (const auto& part : now->comp) {
            auto entry = object();
            set(entry, "start", part.startSeconds);
            set(entry, "end", part.endSeconds);
            set(entry, "take", static_cast<int>(part.take));
            comp.add(entry);
        }
        auto result = object();
        set(result, "takes", takes);
        set(result, "activeTake", static_cast<int>(now->activeTakeIndex));
        set(result, "comp", comp);
        return ok(result);
    }
    if (command_ == "split_audio_clip") {
        const auto piece = engine_.splitAudioClip(index, clipId, number("at", clip->startSeconds));
        if (piece == 0)
            return fail("the clip did not split there");
        studio_.markDirty();
        auto result = describeAudioClips(index);
        set(result, "newClipId", idOf(piece));
        return ok(result);
    }
    if (command_ == "crossfade_audio_clip") {
        if (!engine_.autoCrossfadeAudioClip(index, clipId))
            return fail("no neighbour to crossfade with");
        studio_.markDirty();
        return ok(describeAudioClips(index));
    }
    if (command_ == "stretch_audio_clip") {
        if (!engine_.stretchAudioClip(index, clipId, std::max(0.01, number("duration", clip->durationSeconds))))
            return fail("the clip could not be stretched");
        studio_.markDirty();
        return ok(describeAudioClips(index));
    }
    if (command_ == "set_audio_clip_bounds") {
        // Its edges and its loop, seconds of its content (0: its left edge as
        // it is): playStart moves the left edge, the music staying in place;
        // longer than its loop, it repeats it.
        const auto duration = std::max(0.01, number("duration", clip->durationSeconds));
        const auto whole = clip->loopEndSeconds <= clip->loopStartSeconds;
        const auto loopStart = number("loopStart", whole ? 0.0 : clip->loopStartSeconds);
        if (!engine_.setAudioClipTimelineBounds(index, clipId, duration, number("playStart", 0.0), number("playEnd", duration), loopStart,
                                                number("loopEnd", whole ? clip->durationSeconds : clip->loopEndSeconds),
                                                flag("looping", clip->looping)))
            return fail("the clip refused those bounds");
        studio_.markDirty();
        return ok(describeAudioClips(index));
    }
    // set_audio_clip
    if (has("start") || has("offset") || has("duration") || has("fadeIn") || has("fadeOut") || has("sourceDuration"))
        if (!engine_.updateAudioClip(index, clipId, std::max(0.0, number("start", clip->startSeconds)),
                                     std::max(0.0, number("offset", clip->sourceOffsetSeconds)),
                                     std::max(0.01, number("duration", clip->durationSeconds)), number("fadeIn", -1.0),
                                     number("fadeOut", -1.0), number("sourceDuration", -1.0)))
            return fail("the clip refused those values");
    if (has("pitch") && !engine_.setAudioClipPitch(index, clipId, number("pitch", 0.0)))
        return fail("the transposition was refused");
    // Warp markers: "clearMarkers", then "markers": [{source, timeline}]
    // (seconds of its source, seconds from the clip's start).
    if (flag("clearMarkers", false))
        for (const auto& marker : clip->stretchMarkers)
            (void) engine_.removeAudioClipStretchMarker(index, clipId, marker.id);
    if (const auto* markers = request_.getProperty("markers", cydaw::base::Value()).getArray())
        for (const auto& marker : *markers)
            if (engine_.addAudioClipStretchMarker(index, clipId, static_cast<double>(marker.getProperty("source", 0.0)),
                                                  static_cast<double>(marker.getProperty("timeline", 0.0)))
                == 0)
                return fail("a warp marker was refused (inside the clip, in order with the others)");
    if (has("gainDb") || has("sourceTempo") || has("stretchMode")) {
        using StretchMode = Engine::StretchMode;
        const auto mode = stretchModeNamed(text("stretchMode"), clip->stretchMode);
        const auto tempo = number("sourceTempo", clip->sourceTempoBpm);
        if (clip->events.empty()) {
            if (!engine_.setAudioClipStretchSettings(index, clipId, tempo, mode))
                return fail("the stretch settings were refused");
        } else {
            for (const auto& event : clip->events)
                (void) engine_.setAudioClipEventProperties(index, clipId, event.id,
                                                           static_cast<float>(number("gainDb", event.gainDb)), tempo,
                                                           mode);
        }
    }
    studio_.markDirty();
    return ok(describeAudioClips(index));
}

cydaw::base::Value Commands::onAutomation()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    if (command_ == "add_automation") {
        const auto* points = request_["points"].getArray();
        if (!points || points->isEmpty())
            return fail("Supply at least one automation point before replacing a lane");
        if (has("plugin") && (track->midi || has("key") || !has("parameter")))
            return fail("Use plugin and parameter on an audio track, or key for a device");
        const auto* field = has("key") || has("plugin") ? "value" : "valueDb";
        for (const auto& point : *points)
            if (!numeric(point["time"]) || double(point["time"]) < 0 || !numeric(point[field]))
                return fail(base::Text("Each automation point requires time in seconds and ") + field);
    }
    // A plugin parameter as the target, on an audio track: "plugin" (its
    // index) and "parameter" (index or name).
    std::optional<std::pair<std::size_t, std::uint32_t>> pluginTarget;
    cydaw::base::Text pluginParameterName;
    if (has("plugin") && !track->midi) {
        const auto pluginIndex = static_cast<std::size_t>(number("plugin", 0.0));
        std::vector<app::IsolatedPluginHost::ParameterSnapshot> pluginParameters;
        if (engine_.refreshTrackPluginParameters(track->index, pluginIndex, pluginParameters).failed())
            return fail("no plugin " + cydaw::base::Text(static_cast<int>(pluginIndex)) + " on that track");
        const auto spec = request_.getProperty("parameter", cydaw::base::Value());
        for (const auto& parameter : pluginParameters)
            if ((spec.isInt() || spec.isDouble() || spec.isInt64())
                    ? parameter.index == static_cast<std::uint32_t>(static_cast<int>(spec))
                    : parameter.name.equalsIgnoreCase(spec.toString().trim().toRawUTF8())) {
                pluginTarget = std::make_pair(pluginIndex, parameter.index);
                pluginParameterName = parameter.name;
            }
        if (!pluginTarget)
            return fail("no parameter \"" + spec.toString() + "\" on that plugin");
    }
    const auto ref = track->ref();
    // A device's parameter as the target: "key", a published parameter of
    // the track's graph (list_parameters gives them), values in its units.
    if (has("key") && !pluginTarget) {
        const auto key = text("key").trim();
        const auto target = graphTarget(*track);
        if (!target)
            return noGraph();
        const auto parameters = target->graph().graphInterfaceState().parameters;
        const auto parameter = std::find_if(parameters.begin(), parameters.end(),
                                            [&key](const auto& item) { return item.key == key; });
        if (parameter == parameters.end())
            return fail("no published parameter \"" + key + "\" on that track; list_parameters gives the keys");
        if (!studio_.canAutomate(ref, key))
            return fail("\"" + key + "\" is a setting no lane can move (a voice card's other than its filter, table, level)");
        if (command_ == "clear_automation" || (command_ == "add_automation" && flag("clear", false)))
            studio_.setLanePoints(ref, key, {});
        auto added = 0;
        if (command_ == "add_automation") {
            const auto* points = request_.getProperty("points", cydaw::base::Value()).getArray();
            if (points == nullptr || points->isEmpty())
                return fail("points must be a non-empty array of {time, value}");
            const auto low = std::min(parameter->minimum, parameter->maximum);
            const auto high = std::max(parameter->minimum, parameter->maximum);
            std::vector<std::pair<std::uint64_t, cydaw::base::Value>> shaped;
            for (const auto& point : *points) {
                const auto id = studio_.addLanePoint(ref, key, std::max(0.0, numberOf(point, "time", 0.0)),
                                                     static_cast<float>(cydaw::base::limit(low, high, numberOf(point, "value", parameter->value))));
                if (id != 0) {
                    ++added;
                    if (numberOf(point, "curve", 0.0) != 0.0)
                        (void) studio_.setLanePointCurve(ref, key, id, Studio::AutomationCurve::bezier,
                                                         static_cast<float>(numberOf(point, "curve", 0.0)));
                    if (asksShape(point))
                        shaped.emplace_back(id, point);
                }
            }
            applyShapes(ref, key, shaped);
        }
        if (command_ != "list_automation") {
            studio_.setShownLane(ref, key);
            studio_.setAutomationVisible(ref, true);
            studio_.markDirty();
        }
        cydaw::base::Array<cydaw::base::Value> entries;
        for (const auto& point : studio_.lanePoints(ref, key)) {
            auto entry = object();
            set(entry, "id", idOf(point.id));
            set(entry, "time", point.timeSeconds);
            set(entry, "value", point.valueDb);
            describeShape(entry, point);
            entries.add(entry);
        }
        auto result = object();
        set(result, "key", key);
        set(result, "label", parameter->label);
        if (command_ == "add_automation")
            set(result, "added", added);
        set(result, "points", entries.size());
        set(result, "list", entries);
        return ok(result);
    }
    if (command_ == "clear_automation" || (command_ == "add_automation" && flag("clear", false))) {
        if (pluginTarget)
            engine_.clearPluginAutomation(track->index, pluginTarget->first, pluginTarget->second);
        else
            studio_.setAutomationPoints(ref, {});
    }
    auto added = 0;
    if (command_ == "add_automation") {
        const auto* points = request_.getProperty("points", cydaw::base::Value()).getArray();
        if (points == nullptr || points->isEmpty())
            return fail("points must be a non-empty array of {time, valueDb}");
        std::vector<std::pair<std::uint64_t, cydaw::base::Value>> shaped;
        for (const auto& point : *points) {
            const auto time = std::max(0.0, numberOf(point, "time", 0.0));
            std::uint64_t id = 0;
            if (pluginTarget) {
                id = engine_.addPluginAutomationPoint(
                    track->index, pluginTarget->first, pluginTarget->second, pluginParameterName, time,
                    static_cast<float>(cydaw::base::limit(0.0, 1.0, numberOf(point, "value", 0.0))));
            } else {
                id = studio_.addAutomationPoint(
                    ref, time, static_cast<float>(cydaw::base::limit(-60.0, 12.0, numberOf(point, "valueDb", 0.0))));
            }
            if (id != 0)
                ++added;
            if (id != 0 && asksShape(point))
                shaped.emplace_back(id, point);
        }
        applyShapes(ref, pluginTarget ? Studio::pluginLaneName(pluginTarget->first, pluginTarget->second) : cydaw::base::Text(), shaped);
    }
    if (command_ != "list_automation") {
        // The lane shows what was written.
        if (pluginTarget)
            studio_.rememberPluginParameterName(Studio::pluginLaneName(pluginTarget->first, pluginTarget->second),
                                                pluginParameterName);
        studio_.setShownLane(ref, pluginTarget ? Studio::pluginLaneName(pluginTarget->first, pluginTarget->second)
                                               : cydaw::base::Text());
        studio_.setAutomationVisible(ref, true);
        studio_.markDirty();
    }
    cydaw::base::Value result;
    if (pluginTarget) {
        cydaw::base::Array<cydaw::base::Value> entries;
        for (const auto& point : engine_.pluginAutomationPoints(track->index, pluginTarget->first, pluginTarget->second)) {
            auto entry = object();
            set(entry, "id", idOf(point.id));
            set(entry, "time", point.timeSeconds);
            set(entry, "value", point.normalisedValue);
            entries.add(entry);
        }
        result = object();
        set(result, "points", entries);
    } else {
        result = describeAutomation(*track);
    }
    if (command_ == "add_automation")
        set(result, "added", added);
    const auto list = result.getProperty("points", cydaw::base::Value());
    set(result, "points", list.size());
    set(result, "list", list);
    return ok(result);
}

// ---- Launcher, arming, recording, history --------------------------------------------------------

// The engine takes a launch at its next block: the answer says what plays
// then. One that waits for its bar stays "pending".
void Commands::waitForLaunch() const
{
    if (!engine_.isPlaying() || engine_.launchQuantization() != Engine::LaunchQuantization::none)
        return;
    for (auto waited = 0; waited < 50; waited += 2) {
        const auto tracks = studio_.tracks();
        if (std::ranges::none_of(tracks, [this](const auto& track) { return studio_.pendingScene(track) >= 0; }))
            return;
        cydaw::base::Thread::sleep(2);
    }
}

cydaw::base::Value Commands::onLaunchScene()
{
    // launch_scene {scene}: as the launcher does it (an empty slot stops its
    // track unless its stop was taken off); {query:true} only reads what
    // plays, and where (seconds into each clip). stop_launcher: every clip.
    const auto scene = static_cast<int>(number("scene", 0.0));
    auto launched = false;
    if (command_ == "launch_scene" && has("query")) {
        // Read only.
    } else if (command_ == "launch_scene") {
        if (scene < 0)
            return fail("scene is 0 or more");
        for (const auto& track : studio_.tracks())
            launched = studio_.slotHasClip(track, scene) || launched;
        launched = studio_.masterClip(scene) != nullptr || launched;
        studio_.launchScene(scene);
    } else {
        studio_.stopAllClips();
    }
    if (!has("query"))
        waitForLaunch();
    auto result = object();
    set(result, "launched", launched);
    set(result, "playing", engine_.isPlaying());
    cydaw::base::Array<cydaw::base::Value> playing;
    for (const auto& track : studio_.tracks()) {
        auto entry = object();
        set(entry, "track", studio_.trackName(track));
        set(entry, "scene", studio_.playingScene(track));
        set(entry, "pending", studio_.pendingScene(track));
        // A hybrid track's clip plays on whichever part holds it.
        const auto scene = studio_.playingScene(track);
        const auto part = (scene >= 0 ? studio_.slotPart(track, scene) : std::nullopt).value_or(track);
        set(entry, "position", part.midi ? engine_.midiLauncherClipPositionSeconds(part.midiId)
                                         : engine_.launcherClipPositionSeconds(part.audioIndex));
        playing.add(entry);
    }
    set(result, "tracks", playing);
    set(result, "masterScene", studio_.playingMasterScene());
    set(result, "masterPendingScene", studio_.pendingMasterScene());
    return ok(result);
}

cydaw::base::Value Commands::onVoiceLive()
{
    // voice_live {track}: what the track's newest voice plays now (a
    // Prisme's, a synth's of the family): the settings its own modulations
    // move, by key, where they put them; its LFOs and envelopes.
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    engine::VoiceLive live;
    const auto playing = studio_.voiceLive(track->ref(), live);
    auto result = object();
    set(result, "playing", playing);
    if (!playing)
        return ok(result);
    // The keys: the instrument card's model names its settings.
    std::function<cydaw::base::Text(int)> keyOf = [](const int index) { return cydaw::base::Text(index); };
    if (const auto* slot = studio_.graphFor(track->ref())) {
        for (const auto& card : slot->graph().editorNodes()) {
            if (const auto synth = slot->graph().editorSynthValues(card.id); synth && synth->first != engine::synth::Model::none) {
                const auto model = synth->first;
                keyOf = [model](const int index) {
                    return index < engine::synth::parameterCount(model) ? cydaw::base::Text(engine::synth::parameter(model, index).key)
                                                                         : cydaw::base::Text(index);
                };
                break;
            }
            if (slot->graph().editorPrismValues(card.id)) {
                keyOf = [](const int index) {
                    return index < engine::prism::parameterCount ? cydaw::base::Text(engine::prism::parameter(index).key) : cydaw::base::Text(index);
                };
                break;
            }
        }
    }
    auto moved = object();
    for (std::size_t index = 0; index < live.values.size(); ++index)
        if (std::isfinite(live.values[index]))
            if (auto* object = moved.getDynamicObject())
                object->setProperty(keyOf(static_cast<int>(index)), live.values[index]);
    set(result, "modulated", moved);
    const auto numbers = [](const auto& values) {
        cydaw::base::Array<cydaw::base::Value> list;
        for (const auto value : values)
            list.add(std::isfinite(value) ? cydaw::base::Value(value) : cydaw::base::Value());
        return list;
    };
    set(result, "lfos", numbers(live.lfos));
    set(result, "lfoPhases", numbers(live.lfoPhases));
    set(result, "envelopes", numbers(live.envelopes));
    return ok(result);
}

cydaw::base::Value Commands::onLaunchClip()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    auto done = false;
    if (command_ == "launch_clip") {
        const auto scene = static_cast<int>(number("scene", 0.0));
        done = studio_.launchSlot(track->ref(), scene);
    } else {
        studio_.stopTrackClips(track->ref());
        done = true;
    }
    waitForLaunch();
    auto result = object();
    set(result, command_ == "launch_clip" ? "launched" : "stopped", done);
    set(result, "scene", studio_.playingScene(track->ref()));
    return ok(result);
}

cydaw::base::Value Commands::onSlotStop()
{
    // slot_stop {track, scene, stops}: an empty slot's stop (a scene launched
    // stops the track there), read, or set with "stops". {action: "move" |
    // "copy", toTrack (the same without), toScene} takes the slot's clip to
    // another one; "clear" takes it away. Each is undone in one step.
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    const auto scene = static_cast<int>(number("scene", 0.0));
    if (scene < 0 || scene >= Engine::maximumLauncherScenes)
        return fail("scene is 0 to " + cydaw::base::Text(Engine::maximumLauncherScenes - 1));
    if (const auto action = text("action"); action == "move" || action == "copy") {
        const auto to = has("toTrack") ? resolveTrack(request_.getProperty("toTrack", cydaw::base::Value())) : track;
        if (!to || to->bus || to->master)
            return fail("no track matches \"" + text("toTrack") + "\"");
        const auto toScene = static_cast<int>(number("toScene", scene));
        if (const auto moved = studio_.moveLauncherClip(track->ref(), scene, to->ref(), toScene, action == "copy"); moved.failed())
            return fail(moved.getErrorMessage());
    } else if (action == "clear") {
        if (!studio_.clearSlot(track->ref(), scene))
            return fail("that slot has no clip");
    } else if (action.isNotEmpty()) {
        return fail("action is move, copy or clear");
    }
    if (has("stops"))
        studio_.setSlotStops(track->ref(), scene, flag("stops", true));
    auto result = object();
    set(result, "stops", studio_.slotStops(track->ref(), scene));
    set(result, "hasClip", studio_.slotHasClip(track->ref(), scene));
    return ok(result);
}

cydaw::base::Value Commands::onMasterClip()
{
    // master_clip {scene, action}: the master's launcher clip of a scene,
    // its automation. action "set" (the default when anything is given to
    // set) makes it or changes it: name, lengthBeats, looping, and a lane's
    // points {lane, points:[[beats, value]...]} (none: the lane removed;
    // lane "master.gain" is its level in dB). "remove", "launch", "stop";
    // "lanes" lists what a lane can automate. Without any: read.
    const auto scene = static_cast<int>(number("scene", 0.0));
    if (scene < 0 || scene >= Engine::maximumLauncherScenes)
        return fail("scene is 0 to " + cydaw::base::Text(Engine::maximumLauncherScenes - 1));
    auto action = text("action");
    if (action.isEmpty())
        action = has("name") || has("lengthBeats") || has("looping") || has("lane") ? "set" : "read";
    if (action == "set") {
        auto clip = studio_.masterClip(scene) != nullptr ? *studio_.masterClip(scene) : studio_.createMasterClip(scene);
        if (has("name"))
            clip.name = text("name");
        if (has("lengthBeats"))
            clip.lengthBeats = number("lengthBeats", clip.lengthBeats);
        if (has("looping"))
            clip.looping = flag("looping", clip.looping);
        if (has("lane")) {
            const auto lane = text("lane");
            const auto choices = studio_.masterLaneChoices();
            if (std::none_of(choices.begin(), choices.end(), [&lane](const auto& choice) { return choice.binding == lane; }))
                return fail("no such lane (action lanes lists them): " + lane);
            std::vector<MasterClip::Point> points;
            if (const auto* list = request_.getProperty("points", cydaw::base::Value()).getArray())
                for (const auto& entry : *list) {
                    if (const auto* pair = entry.getArray(); pair != nullptr && pair->size() >= 2)
                        points.push_back({ static_cast<double>((*pair)[0]), static_cast<float>(static_cast<double>((*pair)[1])) });
                    else if (entry.isObject())
                        points.push_back({ numberOf(entry, "beats", 0.0), static_cast<float>(numberOf(entry, "value", 0.0)) });
                }
            if (points.empty())
                clip.lanes.erase(lane);
            else
                clip.lanes[lane] = std::move(points);
        }
        studio_.setMasterClip(scene, std::move(clip));
    } else if (action == "remove") {
        studio_.removeMasterClip(scene);
    } else if (action == "launch") {
        if (!studio_.launchMasterClip(scene))
            return fail("scene " + cydaw::base::Text(scene) + " has no master clip");
    } else if (action == "stop") {
        studio_.stopMasterClip();
    } else if (action != "read" && action != "lanes") {
        return fail("action is set, remove, launch, stop, lanes or read");
    }
    auto result = object();
    set(result, "scene", scene);
    if (const auto* clip = studio_.masterClip(scene)) {
        set(result, "exists", true);
        set(result, "name", clip->name);
        set(result, "lengthBeats", clip->lengthBeats);
        set(result, "looping", clip->looping);
        cydaw::base::Array<cydaw::base::Value> lanes;
        for (const auto& [binding, points] : clip->lanes) {
            auto lane = object();
            set(lane, "lane", binding);
            cydaw::base::Array<cydaw::base::Value> list;
            for (const auto& point : points) {
                cydaw::base::Array<cydaw::base::Value> pair;
                pair.add(point.beats);
                pair.add(static_cast<double>(point.value));
                list.add(pair);
            }
            set(lane, "points", list);
            lanes.add(lane);
        }
        set(result, "lanes", lanes);
    } else {
        set(result, "exists", false);
    }
    set(result, "playingScene", studio_.playingMasterScene());
    set(result, "pendingScene", studio_.pendingMasterScene());
    set(result, "progress", static_cast<double>(studio_.masterClipProgress()));
    set(result, "masterGainDb", static_cast<double>(engine_.masterGainDb()));
    set(result, "masterClockSeconds", engine_.masterClockSeconds());
    if (action == "lanes") {
        cydaw::base::Array<cydaw::base::Value> choices;
        for (const auto& choice : studio_.masterLaneChoices()) {
            auto entry = object();
            set(entry, "lane", choice.binding);
            set(entry, "label", choice.label);
            set(entry, "unit", choice.unit);
            set(entry, "minimum", choice.minimum);
            set(entry, "maximum", choice.maximum);
            set(entry, "value", choice.value);
            choices.add(entry);
        }
        set(result, "choices", choices);
    }
    return ok(result);
}

cydaw::base::Value Commands::onSetLaunchQuantization()
{
    using Quantization = Engine::LaunchQuantization;
    const auto value = text("value");
    const auto quantization = value == "none"      ? std::optional<Quantization>(Quantization::none)
                              : value == "quarter" ? std::optional<Quantization>(Quantization::quarterBeat)
                              : value == "half"    ? std::optional<Quantization>(Quantization::halfBeat)
                              : value == "beat"    ? std::optional<Quantization>(Quantization::oneBeat)
                              : value == "bar"     ? std::optional<Quantization>(Quantization::oneBar)
                                                   : std::optional<Quantization> {};
    if (!quantization)
        return fail("value is none, quarter, half, beat or bar");
    engine_.setLaunchQuantization(*quantization);
    studio_.markDirty();
    auto result = object();
    set(result, "launchQuantization", static_cast<int>(engine_.launchQuantization()));
    return ok(result);
}

cydaw::base::Value Commands::onArm()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track); !error.isVoid())
        return error;
    const auto armed = flag("armed", true);
    if (track->midi) {
        if (engine_.setMidiTrackArmed(track->id, armed))
            studio_.markDirty();
    } else if (!engine_.isRecording()) {
        // Arming is frozen while recording.
        engine_.setTrackArmed(track->index, armed);
        studio_.markDirty();
    }
    auto result = object();
    set(result, "armed", studio_.trackMix(track->ref()).armed);
    return ok(result);
}

cydaw::base::Value Commands::onRecord()
{
    const auto mode = text("mode");
    const auto action = text("action");
    if (engine_.isMasterExporting())
        return fail("an export is running");
    if (mode != "midi" && mode != "audio")
        return fail("mode is midi or audio");
    const auto midi = mode == "midi";
    if (action == "start" && !studio_.isRecording()) {
        // The studio records the armed track first: refuse what would record
        // the other kind.
        auto midiArmed = false;
        for (const auto& summary : engine_.midiTrackSummaries())
            midiArmed = midiArmed || summary.armed;
        const auto audioArmed = engine_.armedAudioTrack().has_value();
        const auto selected = ui_.selectedTrack();
        std::optional<TrackRef> recorded;
        std::uint64_t clip {};
        if (midi) {
            if (audioArmed && !midiArmed)
                return fail("an audio track is armed; disarm it to record MIDI");
            if (!midiArmed && (!selected || !selected->midi))
                return fail("select a MIDI track first (list_parameters or add_notes do)");
            if (selected && selected->midi) {
                recorded = selected;
                // Into the track's first clip, as CyDAW 1's piano roll opens it.
                if (const auto* clips = engine_.midiClipsView(selected->midiId); clips != nullptr && !clips->empty())
                    clip = clips->front().id;
            }
            ui_.showView(2);
        } else {
            // The take goes where the studio keeps them (the project's
            // recordings folder); "file" is not used.
            if (midiArmed)
                return fail("a MIDI track is armed; disarm it to record audio");
            if (!audioArmed && (!selected || selected->midi))
                return fail("arm or select an audio track to record");
            if (selected && !selected->midi)
                recorded = selected;
        }
        if (const auto started = studio_.startRecording(recorded, clip); started.failed())
            return fail(started.getErrorMessage());
    } else if (action == "stop" && studio_.isRecording()) {
        const auto recording = studio_.recordingTrack();
        if (recording && recording->midi == midi)
            if (const auto stopped = studio_.stopRecording(true); stopped.failed())
                return fail(stopped.getErrorMessage());
    }
    auto result = object();
    set(result, "midiRecording", engine_.isMidiRecording());
    set(result, "audioRecording", engine_.isRecording());
    set(result, "recordingSession", engine_.isRecording());
    return ok(result);
}

cydaw::base::Value Commands::onUndoRedo()
{
    const auto scope = text("scope");
    const auto undo = command_ == "undo";
    auto done = true;
    if (scope == "midi") {
        if (undo ? engine_.undoMidiEdit() : engine_.redoMidiEdit())
            studio_.markDirty();
    } else if (scope == "graph") {
        done = false;
        // The selected track's graph, as the editor shows it.
        if (const auto selected = ui_.selectedTrack())
            if (auto* slot = studio_.graphFor(*selected)) {
                const auto changed = undo ? slot->graph().editorUndo() : slot->graph().editorRedo();
                if (changed) {
                    ui_.graphHistoryMoved(*selected, !undo);
                    (void) studio_.publishGraph(*selected, true);
                    studio_.markDirty();
                    done = true;
                }
            }
    } else if (scope == "arrangement") {
        done = undo ? engine_.undoArrangementEdit() : engine_.redoArrangementEdit();
        studio_.markDirty();
    } else if (scope == "track") {
        // The last track removed, back (it has no redo).
        done = undo && studio_.undoRemoveTrack();
        if (done)
            ui_.tracksChanged();
    } else if (scope.isEmpty() || scope == "all") {
        done = ui_.undoEdit(undo);
    } else {
        return fail("scope is all, midi, graph, arrangement or track");
    }
    auto result = object();
    set(result, "done", done);
    return ok(result);
}

// ---- Plugins ------------------------------------------------------------------------------------

cydaw::base::Value Commands::onListPlugins()
{
    auto folders=plugin_files::folders();
    if(has("folder"))folders.add(fileFor(text("folder")));
    cydaw::base::Array<cydaw::base::Value> entries;
    cydaw::base::TextList seen;
    for (const auto& folder : folders) {
        if (!folder.isDirectory())
            continue;
        cydaw::base::Array<cydaw::base::File> found;
        folder.findChildFiles(found, cydaw::base::File::findFilesAndDirectories, true, "*");
        for (const auto& plugin : found) {
            if (!plugin_files::candidate(plugin) || seen.contains(plugin.getFullPathName()))
                continue;
            seen.add(plugin.getFullPathName());
            auto entry = object();
            set(entry, "name", plugin.getFileNameWithoutExtension());
            set(entry, "path", plugin.getFullPathName());
            set(entry, "format", plugin_files::format(plugin));
            entries.add(entry);
        }
    }
    auto result = object();
    set(result, "plugins", entries);
    return ok(result);
}

cydaw::base::Value Commands::onPlugins()
{
    std::optional<RemoteTrack> track;
    if (auto error = trackOrFail(track, true); !error.isVoid())
        return error;
    if (track->midi) {
        const auto id = track->ref().midiId;
        if (command_ == "add_plugin") {
            if (const auto added = engine_.setMidiTrackPlugin(id, fileFor(text("file"))); added.failed())
                return fail(added.getErrorMessage());
            studio_.markDirty();
        } else if (command_ == "remove_plugin") {
            engine_.clearMidiTrackPlugin(id);
            studio_.markDirty();
            return ok(status());
        } else if (command_ == "instrument_returns") {
            if (const auto added = studio_.addInstrumentReturns(track->ref()); added.failed())
                return fail(added.getErrorMessage());
        } else if (command_ == "show_plugin_editor") {
            auto* plugin = engine_.midiTrackPlugin(id);
            if (!plugin)
                return fail("No external instrument on this track");
            if (const auto shown = plugin->showEditor(); shown.failed())
                return fail(shown.getErrorMessage());
        } else if (command_ != "instrument_ports") {
            return fail("Unsupported external instrument command");
        }
        auto result = object();
        set(result, "track", studio_.trackName(track->ref()));
        if (auto* plugin = engine_.midiTrackPlugin(id)) {
            set(result, "name", plugin->pluginName());
            set(result, "status", plugin->statusMessage());
            if (plugin->offlineReason() != app::IsolatedPluginHost::Offline::none)
                set(result, "offline", offlineWord(plugin->offlineReason()));
            cydaw::base::Array<cydaw::base::Value> ports;
            for (const auto& port : plugin->audioOutputs()) {
                auto entry = object();
                set(entry, "name", port.name);
                set(entry, "channels", port.channels);
                set(entry, "main", port.main);
                ports.add(entry);
            }
            set(result, "ports", ports);
        }
        return ok(result);
    }
    if (track->bus || track->master)
        return fail("plugins sit on audio tracks in this version");
    const auto index = track->index;
    if (command_ == "add_plugin") {
        const auto file = fileFor(text("file"));
        if (!file.exists())
            return fail("no plugin at " + file.getFullPathName());
        std::size_t pluginIndex {};
        if (const auto added = engine_.setTrackPlugin(index, file, &pluginIndex); added.failed())
            return fail(added.getErrorMessage());
        studio_.markDirty();
        auto result = object();
        set(result, "pluginIndex", static_cast<int>(pluginIndex));
        set(result, "tracks", describeTracks());
        return ok(result);
    }
    const auto info = engine_.trackPlugins(index);
    const auto pluginIndex = static_cast<std::size_t>(number("plugin", 0.0));
    if (pluginIndex >= info.size())
        return fail("no plugin " + cydaw::base::Text(static_cast<int>(pluginIndex)) + " on that track; status lists them");
    if(command_=="list_plugin_programs"||command_=="select_plugin_program") {
        if(command_=="select_plugin_program") {auto applied=engine_.setTrackPluginProgram(index,pluginIndex,int(number("program",0)));if(applied.failed())return fail(applied.getErrorMessage());studio_.markDirty();}
        cydaw::base::TextList names;int current{};auto listed=engine_.getTrackPluginPrograms(index,pluginIndex,names,current);if(listed.failed())return fail(listed.getErrorMessage());
        auto result=object();cydaw::base::Array<cydaw::base::Value> programs;for(const auto& name:names)programs.add(name);set(result,"programs",programs);set(result,"current",current);return ok(result);
    }
    if (command_ == "remove_plugin") {
        studio_.removePlugin(track->ref(), pluginIndex);
        return ok(describeTracks());
    }
    if (command_ == "move_plugin") {
        const auto direction = number("direction", 1.0) < 0.0 ? -1 : 1;
        if (!studio_.movePlugin(track->ref(), pluginIndex, direction))
            return fail("the plugin did not move");
        return ok(describeTracks());
    }
    if (command_ == "show_plugin_editor") {
        if (const auto shown = engine_.showTrackPluginEditor(index, pluginIndex); shown.failed())
            return fail(shown.getErrorMessage());
        auto result = object();
        set(result, "shown", true);
        return ok(result);
    }
    std::vector<app::IsolatedPluginHost::ParameterSnapshot> pluginParameters;
    if (const auto refreshed = engine_.refreshTrackPluginParameters(index, pluginIndex, pluginParameters);
        refreshed.failed())
        return fail(refreshed.getErrorMessage());
    if (command_ == "set_plugin_parameter") {
        const auto spec = request_.getProperty("parameter", cydaw::base::Value());
        std::optional<std::uint32_t> parameterIndex;
        if (spec.isInt() || spec.isInt64() || spec.isDouble())
            parameterIndex = static_cast<std::uint32_t>(static_cast<int>(spec));
        else
            for (const auto& parameter : pluginParameters)
                if (parameter.name.equalsIgnoreCase(spec.toString().trim().toRawUTF8()))
                    parameterIndex = parameter.index;
        if (!parameterIndex)
            return fail("no parameter \"" + spec.toString() + "\"; list_plugin_parameters gives them");
        const auto value = static_cast<float>(cydaw::base::limit(0.0, 1.0, number("value", 0.0)));
        if (const auto applied = engine_.setTrackPluginParameter(index, pluginIndex, *parameterIndex, value);
            applied.failed())
            return fail(applied.getErrorMessage());
        studio_.markDirty();
        auto result = object();
        set(result, "parameter", static_cast<int>(*parameterIndex));
        set(result, "value", value);
        return ok(result);
    }
    // list_plugin_parameters {pin: [indices]}: the knobs its card shows set first.
    if (const auto* pin = request_.getProperty("pin", {}).getArray()) {
        std::vector<std::uint32_t> pins;
        for (const auto& value : *pin)
            pins.push_back(static_cast<std::uint32_t>(static_cast<int>(value)));
        studio_.setPluginPins(track->ref(), pluginIndex, std::move(pins));
    }
    cydaw::base::Array<cydaw::base::Value> entries;
    for (const auto& parameter : pluginParameters) {
        auto entry = object();
        set(entry, "index", static_cast<int>(parameter.index));
        set(entry, "name", parameter.name);
        set(entry, "label", parameter.label);
        set(entry, "value", parameter.value);
        set(entry, "text", parameter.text);
        set(entry, "automatable", parameter.automatable);
        set(entry, "discrete", parameter.discrete);
        set(entry, "boolean", parameter.boolean);
        entries.add(entry);
    }
    auto result = object();
    set(result, "plugin", info[pluginIndex].name);
    set(result, "parameters", entries);
    if (const auto pins = studio_.pluginPins(track->ref(), pluginIndex)) {
        cydaw::base::Array<cydaw::base::Value> pinned;
        for (const auto value : *pins)
            pinned.add(static_cast<int>(value));
        set(result, "pinned", pinned);
    }
    return ok(result);
}

// ---- Buses and the audio device -----------------------------------------------------------------

cydaw::base::Value Commands::onListBuses()
{
    auto result = object();
    set(result, "buses", describeBuses());
    set(result, "defaultInputBus", idOf(engine_.defaultInputBusId()));
    return ok(result);
}

cydaw::base::Value Commands::onBuses()
{
    const auto find = [this](const cydaw::base::Text& spec) -> std::optional<app::VirtualAudioBus> {
        for (const auto& bus : engine_.virtualBuses())
            if (bus.name.equalsIgnoreCase(spec.trim()) || cydaw::base::Text(static_cast<std::int64_t>(bus.id)) == spec.trim())
                return bus;
        return std::nullopt;
    };
    std::optional<app::VirtualAudioBus> bus;
    if (command_ == "add_bus") {
        const auto direction = text("direction") == "input" ? app::VirtualBusDirection::input
                                                            : app::VirtualBusDirection::output;
        const auto id = studio_.addHardwareBus(direction);
        if (id == 0)
            return fail("no more buses can be added");
        bus = engine_.virtualBus(id);
        if (!bus)
            return fail("no more buses can be added");
    } else {
        bus = find(text("bus"));
        if (!bus)
            return fail("no bus \"" + text("bus") + "\"; status lists them");
    }
    if (command_ == "remove_bus") {
        // The tracks sent to it go back to their other outputs (the master).
        if (const auto removed = studio_.removeHardwareBus(bus->id); removed.failed())
            return fail(removed.getErrorMessage());
    } else {
        auto updated = *bus;
        if (has("name") && text("name").trim().isNotEmpty())
            updated.name = text("name").trim();
        if (has("channels"))
            updated.channels = cydaw::base::limit(1, app::VirtualAudioBus::maximumChannels, static_cast<int>(number("channels", 2.0)));
        if (has("format"))
            if (const auto channels = cydaw::engine::layoutChannels(text("format").trim().toLowerCase().toStdString()); channels > 0)
                updated.channels = channels;
        // The sound card's channels, one per bus channel (from 0).
        if (const auto* list = request_.getProperty("deviceChannels", cydaw::base::Value()).getArray()) {
            if (!has("channels") && !has("format"))
                updated.channels = cydaw::base::limit(1, app::VirtualAudioBus::maximumChannels, list->size());
            for (int channel = 0; channel < std::min(list->size(), app::VirtualAudioBus::maximumChannels); ++channel)
                updated.setDeviceChannel(channel, std::max(0, static_cast<int>((*list)[channel])));
        }
        if (has("carriesMaster"))
            updated.carriesMaster = flag("carriesMaster", true);
        if (has("physicalA"))
            updated.physicalChannelA = std::max(0, static_cast<int>(number("physicalA", 0.0)));
        if (has("physicalB"))
            updated.physicalChannelB = std::max(0, static_cast<int>(number("physicalB", 1.0)));
        if (has("destinationA"))
            updated.destinationChannelA = std::max(0, static_cast<int>(number("destinationA", 0.0)));
        if (has("destinationB"))
            updated.destinationChannelB = std::max(0, static_cast<int>(number("destinationB", 1.0)));
        if (has("gainDb"))
            updated.gainDb = static_cast<float>(cydaw::base::limit(-60.0, 12.0, number("gainDb", 0.0)));
        if (has("muted"))
            updated.muted = flag("muted", false);
        if (has("monitor"))
            updated.monitor = flag("monitor", false);
        if (has("exposeToSystem"))
            updated.exposeToSystem = flag("exposeToSystem", false);
        if (const auto applied = studio_.updateHardwareBus(updated); applied.failed())
            return fail(applied.getErrorMessage());
    }
    studio_.markDirty();
    auto result = object();
    set(result, "buses", describeBuses());
    if (command_ == "add_bus")
        set(result, "busId", idOf(bus->id));
    return ok(result);
}

cydaw::base::Value Commands::onAudioSettings()
{
    auto& manager = engine_.deviceManager();
    if (command_ == "device_channels" && (has("inputs") || has("outputs"))) {
        // {inputs, outputs}: the first so many of the device's channels open.
        const auto current = engine_.deviceChannels();
        const auto inputs = has("inputs") ? static_cast<int>(number("inputs", 2.0)) : current.activeInputs;
        const auto outputs = has("outputs") ? static_cast<int>(number("outputs", 2.0)) : current.activeOutputs;
        if (const auto applied = studio_.setDeviceChannelCounts(inputs, outputs); applied.failed())
            return fail(applied.getErrorMessage());
    }
    if (has("recordingOffsetMs"))
        studio_.setRecordingOffsetMs(number("recordingOffsetMs", 0.0));
    if (has("parallelRendering"))
        studio_.setParallelRendering(flag("parallelRendering", true));
    if (command_ == "set_audio_device" && (has("type") || has("output") || has("input") || has("sampleRate") || has("bufferSize"))) {
        if (has("type"))
            manager.setCurrentAudioDeviceType(text("type"), true);
        auto setup = manager.getAudioDeviceSetup();
        if (has("output")) {
            setup.outputDeviceName = text("output");
            setup.useDefaultOutputChannels = true;
        }
        if (has("input")) {
            setup.inputDeviceName = text("input");
            setup.useDefaultInputChannels = true;
        }
        if (has("sampleRate"))
            setup.sampleRate = number("sampleRate", setup.sampleRate);
        if (has("bufferSize"))
            setup.bufferSize = static_cast<int>(number("bufferSize", setup.bufferSize));
        if (const auto error = manager.setAudioDeviceSetup(setup, true); error.isNotEmpty())
            return fail(error);
        studio_.saveAudioSetup();
    }
    auto result = object();
    const auto setup = manager.getAudioDeviceSetup();
    const auto channels = engine_.deviceChannels();
    set(result, "inputChannels", strings(channels.inputNames));
    set(result, "outputChannels", strings(channels.outputNames));
    set(result, "availableInputs", channels.availableInputs);
    set(result, "availableOutputs", channels.availableOutputs);
    set(result, "type", manager.getCurrentAudioDeviceType());
    set(result, "output", setup.outputDeviceName);
    set(result, "input", setup.inputDeviceName);
    set(result, "sampleRate", setup.sampleRate);
    set(result, "bufferSize", setup.bufferSize);
    set(result, "overloads", static_cast<std::int64_t>(manager.overloads()));
    set(result, "parallelRendering", engine_.parallelRendering());
    set(result, "renderThreads", engine_.renderHelpers() + 1);
    set(result, "tracksRenderedTogether", engine_.tracksRenderedTogether());
    set(result, "chainsResting", engine_.chainsResting());
    set(result, "cpuUsage", manager.getCpuUsage());
    if (const auto lost = manager.lostDevice(); lost.isNotEmpty())
        set(result, "lostDevice", lost);
    if (auto* device = manager.getCurrentAudioDevice()) {
        cydaw::base::Array<cydaw::base::Value> rates;
        for (const auto rate : device->getAvailableSampleRates())
            rates.add(rate);
        cydaw::base::Array<cydaw::base::Value> sizes;
        for (const auto size : device->getAvailableBufferSizes())
            sizes.add(size);
        set(result, "availableSampleRates", rates);
        set(result, "availableBufferSizes", sizes);
        set(result, "outputLatencySamples", device->getOutputLatencyInSamples());
        set(result, "inputLatencySamples", device->getInputLatencyInSamples());
        set(result, "actualBufferSize", device->getCurrentBufferSizeSamples());
        set(result, "recordingLatencySamples", engine_.recordingLatencySamples(true));
        set(result, "recordingOffsetMs", engine_.recordingOffsetMs());
        if (const auto description = device->streamDescription()) {
            set(result, "outputLatencyKnown", description->output.latency.valid);
            set(result, "outputPeriodKnown", description->output.periodKnown);
            set(result, "outputPeriodFrames", static_cast<std::int64_t>(description->output.periodFrames));
            set(result, "outputPeriods", static_cast<int>(description->output.periods));
        }
        set(result, "latencyMs", (device->getOutputLatencyInSamples() + device->getInputLatencyInSamples())
                                     / std::max(1.0, device->getCurrentSampleRate()) * 1000.0);
    }
    cydaw::base::Array<cydaw::base::Value> types;
    for (auto* type : manager.getAvailableDeviceTypes()) {
        type->scanForDevices();
        auto entry = object();
        set(entry, "type", type->getTypeName());
        set(entry, "outputs", strings(type->getDeviceNames(false)));
        set(entry, "inputs", strings(type->getDeviceNames(true)));
        types.add(entry);
    }
    set(result, "types", types);
    return ok(result);
}

// ---- The sample library ---------------------------------------------------------------------------

cydaw::base::Value Commands::onSamples()
{
    // An automated session's library starts when it is asked about.
    studio_.ensureSamples();
    auto& library = studio_.samples();
    auto& semantic = studio_.semantic();
    auto& models = studio_.aiModels();
    const auto describe = [&library](const app::SampleRecord& record) {
        auto entry = object();
        set(entry, "path", record.path);
        set(entry, "name", record.name);
        set(entry, "folder", record.root);
        set(entry, "source", record.source);
        set(entry, "sourceTitle", library.sourceTitle(record));
        set(entry, "instrument", record.instrument);
        set(entry, "family", record.category.isNotEmpty() ? app::SampleLibrary::familyOf(record.category) : cydaw::base::Text("other"));
        set(entry, "length", record.length);
        set(entry, "sampleRate", record.sampleRate);
        set(entry, "channels", record.channels);
        set(entry, "type", record.type);
        set(entry, "category", record.category);
        set(entry, "tags", strings(record.tags));
        set(entry, "key", record.key);
        set(entry, "keySource", record.keySource);
        set(entry, "keyConfidence", record.keyConfidence);
        set(entry, "bpm", record.bpm);
        set(entry, "bpmSource", record.bpmSource);
        set(entry, "bpmConfidence", record.bpmConfidence);
        set(entry, "peakDb", record.peakDb);
        set(entry, "classifier", record.classifier);
        set(entry, "favourite", record.favourite);
        set(entry, "rating", record.rating);
        return entry;
    };
    const auto statusOf = [&library] {
        const auto progress = library.progress();
        auto result = object();
        set(result, "samples", static_cast<int>(library.samples().size()));
        set(result, "scanning", progress.scanning);
        set(result, "classifying", progress.classifying);
        set(result, "found", progress.found);
        set(result, "analysed", progress.analysed);
        set(result, "toAnalyse", progress.toAnalyse);
        set(result, "classified", progress.classified);
        set(result, "toClassify", progress.toClassify);
        set(result, "message", progress.message);
        cydaw::base::TextList folders;
        for (const auto& folder : library.folders())
            folders.add(folder.getFullPathName());
        set(result, "folders", strings(folders));
        set(result, "cacheFolder", library.cacheFolder().getFullPathName());
        set(result, "autoRescanMinutes", library.autoRescanMinutes());
        set(result, "classifierEnabled", library.classifierEnabled());
        set(result, "categories", strings(library.distinctCategories()));
        set(result, "types", strings(library.distinctTypes()));
        set(result, "tags", strings(library.distinctTags()));
        set(result, "loaded", library.loaded());
        set(result, "includeBanks", library.includeBanks());
        cydaw::base::TextList banks;
        for (const auto& bank : library.banks())
            banks.add(bank.id);
        set(result, "banks", strings(banks));
        // How many in each category, family and source.
        std::map<cydaw::base::Text, int> categories, families, sources;
        for (const auto& record : library.samples()) {
            ++categories[record.category.isNotEmpty() ? record.category : cydaw::base::Text("-")];
            ++families[record.category.isNotEmpty() ? app::SampleLibrary::familyOf(record.category) : cydaw::base::Text("other")];
            ++sources[record.source.isNotEmpty() ? record.source : cydaw::base::Text("folders")];
        }
        const auto counts = [](const std::map<cydaw::base::Text, int>& map) {
            auto value = object();
            for (const auto& [key, count] : map)
                set(value, key.toRawUTF8(), count);
            return value;
        };
        set(result, "categoryCounts", counts(categories));
        // What the catalogue says of each bank as a whole.
        auto bankHints = object();
        if (const auto hints = library.hints())
            for (const auto& [key, hint] : *hints)
                if (key.startsWith("bank:")) {
                    auto entry = object();
                    set(entry, "category", hint.category);
                    set(entry, "instrument", hint.instrument);
                    set(bankHints, key.fromFirstOccurrenceOf("bank:", false, false).toRawUTF8(), entry);
                }
        set(result, "bankHints", bankHints);
        set(result, "familyCounts", counts(families));
        set(result, "sourceCounts", counts(sources));
        return result;
    };
    const auto semanticOf = [&semantic, &models] {
        auto result = object();
        const auto status = semantic.status();
        set(result, "model", semantic.activeModel());
        set(result, "available", semantic.available());
        set(result, "running", status.running);
        set(result, "loadingModel", status.loadingModel);
        set(result, "workerUp", status.workerUp);
        set(result, "device", status.device);
        set(result, "indexed", status.indexed);
        set(result, "total", status.total);
        set(result, "done", status.done);
        set(result, "pending", status.pending);
        set(result, "failed", status.failed);
        set(result, "classified", status.classified);
        set(result, "message", status.message);
        set(result, "error", status.error);
        set(result, "autoIndex", semantic.autoIndex());
        set(result, "autoCategories", semantic.autoCategories());
        const auto engine = semantic.engine();
        auto engineValue = object();
        set(engineValue, "checking", engine.checking);
        set(engineValue, "checked", engine.checked);
        set(engineValue, "ready", engine.ready);
        set(engineValue, "python", engine.python);
        set(engineValue, "executable", engine.executable);
        set(engineValue, "torch", engine.torch);
        set(engineValue, "transformers", engine.transformers);
        set(engineValue, "cuda", engine.cuda);
        set(engineValue, "gpu", engine.gpu);
        set(engineValue, "error", engine.error);
        set(result, "engine", engineValue);
        cydaw::base::ignoreUnused(models);
        return result;
    };
    const auto modelsOf = [&models, &semantic] {
        auto result = object();
        cydaw::base::Array<cydaw::base::Value> list;
        for (const auto& model : models.models()) {
            auto entry = object();
            set(entry, "id", model.id);
            set(entry, "version", model.version);
            set(entry, "title", model.title);
            set(entry, "provider", model.provider);
            set(entry, "default", model.isDefault);
            set(entry, "validated", model.validated);
            set(entry, "description", model.describe());
            set(entry, "licence", model.licence);
            set(entry, "licenceUrl", model.licenceUrl);
            set(entry, "licencePage", model.licencePage);
            set(entry, "licenceNote", model.note());
            set(entry, "requiresAcceptance", model.requiresAcceptance);
            set(entry, "source", model.host);
            set(entry, "revision", model.revision);
            set(entry, "bytes", model.bytes());
            set(entry, "files", static_cast<int>(model.files.size()));
            set(entry, "installed", models.installed(model.id));
            set(entry, "active", semantic.activeModel() == model.id);
            const auto shared = models.shared(model.id);
            set(entry, "shared", shared);
            // Shared paths are used by the local engine/UI, not published by
            // the remote model catalogue. Keep its licence receipt metadata.
            set(entry, "folder", shared ? cydaw::base::Text() : models.folderOf(model).getFullPathName());
            auto receipt = models.receiptOf(model.id);
            if (shared && receipt.getDynamicObject()) receipt.getDynamicObject()->removeProperty("path");
            set(entry, "receipt", receipt);
            list.add(entry);
        }
        set(result, "models", list);
        set(result, "catalogue", models.catalogueFile().getFullPathName());
        const auto hub = models.hubState();
        auto shared = object();
        set(shared, "connected", hub.connected);
        set(shared, "error", hub.error);
        set(shared, "code", hub.code);
        set(shared, "total", static_cast<std::int64_t>(hub.total));
        set(shared, "setup", modelHubSetupUrl);
        cydaw::base::Array<cydaw::base::Value> entries;
        for (const auto& model : hub.entries) {
            auto item = object();
            set(item, "id", model.id); set(item, "name", model.name);
            set(item, "state", model.state); set(item, "format", model.format); set(item, "architecture", model.architecture);
            entries.add(item);
        }
        set(shared, "models", entries);
        set(result, "hub", shared);
        cydaw::base::Array<cydaw::base::Value> packages;
        for (const auto& package : models.enginePackages()) {
            auto entry = object();
            set(entry, "name", package.name);
            set(entry, "licence", package.licence);
            set(entry, "url", package.url);
            packages.add(entry);
        }
        set(result, "enginePackages", packages);
        const auto progress = models.progress();
        auto install = object();
        set(install, "running", progress.running);
        set(install, "id", progress.id);
        set(install, "step", progress.step);
        set(install, "file", progress.file);
        set(install, "done", progress.done);
        set(install, "total", progress.total);
        set(install, "error", progress.error);
        set(result, "install", install);
        return result;
    };
    if (command_ == "ai_models") {
        if (flag("refreshHub", false)) {
            cydaw::base::Text error;
            if (!models.refreshHub(text("query"), error)) return fail(error);
        }
        if (has("selectShared")) {
            cydaw::base::Text error;
            if (!models.selectShared(text("selectShared"), flag("acceptLicence", false), error)) return fail(error);
        }
        // {install: id, acceptLicence}: downloaded from its publisher. The
        // licence is the person's to accept: an agent passes acceptLicence only
        // when the person said so, having read it.
        if (has("install")) {
            cydaw::base::Text error;
            if (!models.install(text("install"), flag("acceptLicence", false), error))
                return fail(error);
        }
        if (has("import")) {
            cydaw::base::Text error;
            if (!models.importFrom(text("import"), fileFor(text("folder")), flag("acceptLicence", false), error))
                return fail(error);
        }
        if (flag("cancel", false))
            models.cancel();
        if (has("remove")) {
            cydaw::base::Text error;
            if (!models.remove(text("remove"), error))
                return fail(error);
            semantic.modelsChanged();
        }
        if (has("use"))
            semantic.setActiveModel(text("use"));
        if (flag("checkEngine", false))
            semantic.checkEngine();
        auto result = modelsOf();
        set(result, "semantic", semanticOf());
        return ok(result);
    }
    if (command_ == "semantic_index") {
        if (has("autoIndex"))
            semantic.setAutoIndex(flag("autoIndex", true));
        if (has("autoCategories"))
            semantic.setAutoCategories(flag("autoCategories", true));
        if (flag("stop", false))
            semantic.stopIndexing();
        if (flag("start", false)) {
            if (semantic.activeModel().isEmpty())
                return fail("no model installed (ai_models)");
            semantic.startIndexing();
        }
        if (flag("classify", false))
            semantic.classifyNow();
        return ok(semanticOf());
    }
    if (command_ == "sample_folders") {
        if (has("includeBanks"))
            library.setIncludeBanks(flag("includeBanks", true));
        if (has("add")) {
            const auto folder = fileFor(text("add"));
            if (text("add").isEmpty() || !folder.isDirectory())
                return fail("no folder at " + folder.getFullPathName());
            library.addFolder(folder);
        }
        if (has("remove"))
            library.removeFolder(fileFor(text("remove")));
        if (has("autoRescanMinutes"))
            library.setAutoRescanMinutes(static_cast<int>(number("autoRescanMinutes", 10.0)));
        return ok(statusOf());
    }
    if (command_ == "sample_cache") {
        if (has("folder")) {
            if (text("folder").isEmpty())
                return fail("no folder given");
            const auto folder = fileFor(text("folder"));
            (void) folder.createDirectory();
            if (!folder.isDirectory())
                return fail("no folder at " + folder.getFullPathName());
            library.setCacheFolder(folder);
        }
        library.saveNow();
        return ok(statusOf());
    }
    if (command_ == "scan_samples") {
        library.rescan(flag("full", false));
        return ok(statusOf());
    }
    if (command_ == "classify_samples" && !semantic.activeModel().isEmpty()) {
        // With a model installed, the semantic search's CLAP names them.
        semantic.classifyNow();
        auto result = statusOf();
        set(result, "semantic", semanticOf());
        return ok(result);
    }
    if (command_ == "classify_samples") {
        if (has("enabled"))
            library.setClassifierEnabled(flag("enabled", true));
        if (has("python"))
            library.setPythonCommand(text("python"));
        library.classify(!flag("all", false));
        return ok(statusOf());
    }
    if (command_ == "set_sample") {
        const auto path = fileFor(text("path")).getFullPathName();
        if (library.find(path) == nullptr)
            return fail("no sample " + path + " in the library");
        if (has("favourite"))
            library.setFavourite(path, flag("favourite", false));
        if (has("rating"))
            library.setRating(path, static_cast<int>(number("rating", 0.0)));
        if (has("category"))
            library.setCategory(path, text("category"));
        if (has("type"))
            library.setType(path, text("type"));
        if (has("bpm"))
            library.setBpm(path, number("bpm", 0.0));
        if (has("tags")) {
            cydaw::base::TextList tags;
            if (const auto* list = request_.getProperty("tags", cydaw::base::Value()).getArray())
                for (const auto& tag : *list)
                    tags.add(tag.toString());
            else
                tags.addTokens(text("tags"), ",;", "");
            library.setTags(path, tags);
        }
        return ok(describe(*library.find(path)));
    }
    if (command_ == "library_window" || command_ == "library_perf") {
        const auto answer = ui_.library(command_, request_);
        if (!answer.isObject())
            return fail("no interface");
        return ok(answer);
    }
    if (command_ == "browse_samples") {
        // The browser showing a search: {query, semantic, family, category, source}.
        if (flag("semantic", false) && semantic.activeModel().isEmpty())
            return fail("no semantic search model installed (ai_models)");
        ui_.browseSamples(text("query"), flag("semantic", false), text("family"), text("category"), text("source"));
        return ok(statusOf());
    }
    if (command_ == "preview_sample" && flag("query", false)) {
        // What is heard: the loop's place (0..1 of it) and the transport's,
        // of the same block.
        auto result = object();
        set(result, "previewing", engine_.isSamplePreviewing());
        set(result, "position", engine_.samplePreviewPositionSeconds());
        set(result, "loopBeats", engine_.samplePreviewLoopBeats());
        set(result, "transportPosition", engine_.position());
        set(result, "transportPlaying", engine_.isPlaying());
        set(result, "latencySeconds", static_cast<double>(engine_.mixLatencySamples()) / std::max(1.0, engine_.auditionSampleRate()));
        set(result, "tempo", engine_.tempo());
        return ok(result);
    }
    if (command_ == "select_sample" || command_ == "preview_sample") {
        const auto path = fileFor(text("path")).getFullPathName();
        const auto* record = library.find(path);
        if (command_ == "select_sample") {
            if (record == nullptr)
                return fail("no sample " + path + " in the library");
            ui_.selectSample(cydaw::base::File(path));
            return ok(describe(*record));
        }
        if (flag("stop", false)) {
            engine_.stopSamplePreview();
        } else {
            if (!cydaw::base::File(path).existsAsFile())
                return fail("no file at " + path);
            if (has("gainDb"))
                engine_.setSamplePreviewGainDb(static_cast<float>(cydaw::base::limit(-60.0, 6.0, number("gainDb", -6.0))));
            // atTempo: a loop with a tempo at the project's (as the library's switch).
            if (const auto started = studio_.auditionSample(path, std::max(0.0, number("start", 0.0)), flag("atTempo", false));
                started.failed())
                return fail(started.getErrorMessage());
        }
        auto result = object();
        set(result, "previewing", engine_.isSamplePreviewing());
        set(result, "position", engine_.samplePreviewPositionSeconds());
        set(result, "loopBeats", engine_.samplePreviewLoopBeats());
        set(result, "fromBpm", studio_.auditionTempoOf(path));
        set(result, "tempo", engine_.tempo());
        return ok(result);
    }
    if (command_ == "search_samples" && (has("semantic") || has("similar"))) {
        // By description or likeness: the model's answer, best first, through
        // the other filters.
        if (semantic.activeModel().isEmpty())
            return fail("no semantic search model installed (ai_models)");
        const auto limit = static_cast<int>(number("limit", 50.0));
        auto answer = has("similar")
                          ? semantic.similarNow(fileFor(text("similar")).getFullPathName(), std::max(limit * 4, 200), 120'000)
                          : semantic.searchNow(text("semantic"), std::max(limit * 4, 200), 120'000);
        if (answer.failed)
            return fail(answer.error);
        SemanticSearch::rerank(answer, library, std::max(limit * 4, 200));
        const auto category = text("category").trim().toLowerCase();
        const auto family = text("family").trim().toLowerCase();
        const auto source = text("source").trim();
        cydaw::base::Array<cydaw::base::Value> entries;
        for (const auto& hit : answer.hits) {
            const auto* record = library.find(hit.path);
            if (record == nullptr)
                continue;
            if (category.isNotEmpty() && record->category != category)
                continue;
            if (family.isNotEmpty() && app::SampleLibrary::familyOf(record->category) != family)
                continue;
            if (source.isNotEmpty() && record->source != source)
                continue;
            auto entry = describe(*record);
            set(entry, "similarity", hit.similarity);
            set(entry, "score", hit.score);
            entries.add(entry);
            if (entries.size() >= limit)
                break;
        }
        auto result = object();
        set(result, "english", answer.english);
        set(result, "matched", entries.size());
        set(result, "samples", entries);
        return ok(result);
    }
    if (command_ == "search_samples") {
        const auto query = text("query").trim().toLowerCase();
        const auto category = text("category").trim().toLowerCase();
        const auto family = text("family").trim().toLowerCase();
        const auto source = text("source").trim();
        const auto instrument = text("instrument").trim().toLowerCase();
        const auto type = text("type").trim().toLowerCase();
        const auto tag = text("tag").trim().toLowerCase();
        const auto folder = text("folder").trim();
        const auto onlyFavourites = flag("favourites", false);
        const auto minLength = number("minLength", 0.0);
        const auto maxLength = number("maxLength", 1.0e9);
        const auto limit = static_cast<int>(number("limit", 100.0));
        cydaw::base::TextList words;
        words.addTokens(query, " ", "");
        cydaw::base::Array<cydaw::base::Value> entries;
        auto matched = 0;
        for (const auto& record : library.samples()) {
            if (category.isNotEmpty() && record.category != category)
                continue;
            if (family.isNotEmpty() && app::SampleLibrary::familyOf(record.category) != family)
                continue;
            if (source.isNotEmpty() && record.source != source)
                continue;
            if (instrument.isNotEmpty() && !record.instrument.toLowerCase().contains(instrument))
                continue;
            if (type.isNotEmpty() && record.type != type)
                continue;
            if (tag.isNotEmpty() && !record.tags.contains(tag))
                continue;
            if (folder.isNotEmpty() && !record.root.containsIgnoreCase(folder))
                continue;
            if (onlyFavourites && !record.favourite)
                continue;
            if (record.length < minLength || record.length > maxLength)
                continue;
            const auto haystack = (record.name + " " + record.category + " " + record.tags.joinIntoString(" ") + " " + record.key
                                   + " " + record.instrument)
                                      .toLowerCase();
            auto all = true;
            for (const auto& word : words)
                if (word.isNotEmpty() && !haystack.contains(word))
                    all = false;
            if (!all)
                continue;
            ++matched;
            if (entries.size() < limit)
                entries.add(describe(record));
        }
        auto result = object();
        set(result, "matched", matched);
        set(result, "samples", entries);
        return ok(result);
    }
    return ok(statusOf());
}

} // namespace

cydaw::base::Value handleRemoteCommand(Studio& studio, RemoteUi& ui, const cydaw::base::Value& request, bool selectInspectedGraph)
{
    auto answer = Commands(studio, ui, request, selectInspectedGraph).run();
    // Its edits are a step of their own, even with other commands before the
    // next frame.
    ui.editsDone();
    return answer;
}

} // namespace cydaw::v2
