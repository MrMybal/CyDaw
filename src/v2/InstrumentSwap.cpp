#include "InstrumentSwap.h"

#include <algorithm>
#include <map>
#include <set>
#include <vector>

namespace cydaw::v2::instrument_swap {

using cydaw::base::Result;
using cydaw::base::Text;
using Graph = app::GraphDocument;

namespace {

constexpr auto audioKind = 0;
constexpr auto midiKind = 1;
constexpr auto standIn = "missing-instrument";

struct Around {
    std::vector<Graph::EditorConnection> notes;
    std::vector<Graph::EditorConnection> sound;
    base::Point<float> position { 0.4f, 0.4f };
};

// What feeds these cards, and what their sound goes to.
Around around(const Graph& graph, const std::set<std::uint64_t>& cards)
{
    Around found;
    for (const auto& cable : graph.editorConnections()) {
        const auto from = cards.contains(cable.source);
        const auto to = cards.contains(cable.destination);
        if (from == to)
            continue;
        if (to && cable.kind == midiKind)
            found.notes.push_back(cable);
        else if (from && cable.kind == audioKind)
            found.sound.push_back(cable);
    }
    for (const auto& node : graph.editorNodes())
        if (cards.contains(node.id))
            found.position = node.position;
    return found;
}

std::uint64_t port(const Graph& graph, const std::uint64_t card, const bool input, const int kind)
{
    for (const auto& node : graph.editorNodes())
        if (node.id == card)
            for (const auto& socket : node.ports)
                if (socket.input == input && socket.kind == kind)
                    return socket.id;
    return 0;
}

// One card in place of these.
Result put(Graph& graph, const Text& type, const std::set<std::uint64_t>& old)
{
    const auto cables = around(graph, old);
    const auto made = graph.editorAddNode(type, cables.position);
    const auto notes = port(graph, made, true, midiKind);
    const auto sound = port(graph, made, false, audioKind);
    if (made == 0 || notes == 0 || sound == 0 || cables.notes.empty() || cables.sound.empty()) {
        if (made != 0)
            (void) graph.editorRemoveNodes({ made });
        return Result::fail("The instrument could not take the place of the other one");
    }
    (void) graph.editorRemoveNodes({ old.begin(), old.end() });
    Text error;
    for (const auto& cable : cables.notes)
        if (const auto refused = graph.editorConnect(cable.source, cable.sourcePort, made, notes); refused.isNotEmpty())
            error = refused;
    for (const auto& cable : cables.sound)
        if (const auto refused = graph.editorConnect(made, sound, cable.destination, cable.destinationPort); refused.isNotEmpty())
            error = refused;
    return error.isEmpty() ? Result::ok() : Result::fail(error);
}

} // namespace

bool oneCard(const Graph& graph, const Text& type)
{
    if (type == standIn)
        return false;
    const auto types = graph.editorNodeTypes();
    const auto found = std::find_if(types.begin(), types.end(), [&type](const auto& entry) { return entry.key == type; });
    return found != types.end() && found->module && found->inputKind == midiKind && found->outputKind == audioKind;
}

std::uint64_t playing(const Graph& graph)
{
    if (!graph.editorVoiceNodes().empty())
        return 0;
    std::set<std::uint64_t> sounding, played;
    for (const auto& cable : graph.editorConnections()) {
        if (cable.kind == audioKind)
            sounding.insert(cable.source);
        if (cable.kind == midiKind)
            played.insert(cable.destination);
    }
    for (const auto& node : graph.editorNodes())
        if (!node.boundary && sounding.contains(node.id) && played.contains(node.id) && oneCard(graph, node.typeKey))
            return node.id;
    return 0;
}

Result replace(Graph& graph, const Text& instrument)
{
    const auto before = playing(graph);
    if (oneCard(graph, instrument)) {
        if (before != 0)
            return put(graph, instrument, { before });
        if (graph.editorVoiceNodes().empty())
            return graph.insertFactoryDevice(instrument);
        // A plain voice section first: some bring cards of their own after
        // it (Nébuleuse's halo), which go with them.
        if (const auto plain = graph.replaceInstrument("opale-instrument"); plain.failed())
            return plain;
        return put(graph, instrument, graph.editorVoiceNodes());
    }
    if (before == 0)
        return graph.replaceInstrument(instrument);
    const auto devices = graph.deviceCatalogue();
    if (std::none_of(devices.begin(), devices.end(), [&instrument](const auto& entry) { return entry.key == instrument && entry.kind == "preset"; }))
        return Result::fail("Unknown instrument preset: " + instrument);
    // A missing plug-in's card is what a voice section takes the place of.
    const auto cables = around(graph, { before });
    if (const auto held = put(graph, standIn, { before }); held.failed())
        return held;
    if (const auto swapped = graph.replaceInstrument(instrument); swapped.failed())
        return swapped;
    // It has taken the notes as they come in: what stood before the
    // instrument (an arpeggiator) feeds it again.
    const auto nodes = graph.editorNodes();
    const auto typeOf = [&nodes](const std::uint64_t id) {
        const auto found = std::find_if(nodes.begin(), nodes.end(), [id](const auto& node) { return node.id == id; });
        return found != nodes.end() ? found->typeKey : Text();
    };
    const auto voice = graph.editorVoiceNodes();
    for (const auto& cable : cables.notes) {
        if (typeOf(cable.source).isEmpty() || typeOf(cable.source) == "midi-input")
            continue;
        for (const auto& now : graph.editorConnections())
            if (now.kind == midiKind && voice.contains(now.destination) && typeOf(now.source) == "midi-input") {
                (void) graph.editorDisconnect(now.source, now.sourcePort, now.destination, now.destinationPort);
                (void) graph.editorConnect(cable.source, cable.sourcePort, now.destination, now.destinationPort);
            }
    }
    return Result::ok();
}

bool replaceWhole(Graph& graph, const std::function<void()>& put, const std::function<void()>& undo)
{
    auto instrument = graph.editorVoiceNodes();
    if (const auto one = playing(graph); one != 0)
        instrument.insert(one);
    const auto cables = graph.editorConnections();
    std::set<std::uint64_t> boundaries;
    std::map<std::uint64_t, Text> types;
    for (const auto& node : graph.editorNodes()) {
        types[node.id] = node.typeKey;
        if (node.boundary)
            boundaries.insert(node.id);
    }
    const auto card = [&](const std::uint64_t id) { return !boundaries.contains(id) && !instrument.contains(id); };
    // The effects its sound goes through, the MIDI cards its notes come
    // through, and what only drives those.
    std::set<std::uint64_t> kept;
    for (auto grown = true; grown;) {
        grown = false;
        for (const auto& cable : cables) {
            if (cable.kind == audioKind && card(cable.destination) && (instrument.contains(cable.source) || kept.contains(cable.source)))
                grown = kept.insert(cable.destination).second || grown;
            if (cable.kind == midiKind && card(cable.source) && (instrument.contains(cable.destination) || kept.contains(cable.destination)))
                grown = kept.insert(cable.source).second || grown;
            if (cable.kind != audioKind && cable.kind != midiKind && card(cable.source) && kept.contains(cable.destination))
                grown = kept.insert(cable.source).second || grown;
        }
    }
    const auto copied = kept.empty() ? base::Value() : graph.editorCopy({ kept.begin(), kept.end() });
    const auto* saved = copied.getProperty("nodes", {}).getArray();
    put();
    if (saved == nullptr || saved->isEmpty())
        return true;
    const auto added = graph.editorPaste(copied, { 0.7f, 0.5f });
    if (added.size() != static_cast<std::size_t>(saved->size())) {
        undo();
        return false;
    }
    // Which card is which now, and the ends of the new graph.
    std::map<std::uint64_t, std::uint64_t> now;
    for (std::size_t index = 0; index < added.size(); ++index)
        now[static_cast<std::uint64_t>(static_cast<std::int64_t>((*saved)[static_cast<int>(index)].getProperty("id", 0)))] = added[index];
    std::map<Text, std::uint64_t> ends;
    std::set<std::uint64_t> newEnds;
    for (const auto& node : graph.editorNodes())
        if (node.boundary) {
            ends.emplace(node.typeKey, node.id);
            newEnds.insert(node.id);
        }
    const std::set<std::uint64_t> pasted(added.begin(), added.end());
    std::vector<Graph::EditorConnection> toOutput, fromNotes;
    for (const auto& cable : graph.editorConnections()) {
        if (pasted.contains(cable.source) || pasted.contains(cable.destination))
            continue;
        if (cable.kind == audioKind && newEnds.contains(cable.destination))
            toOutput.push_back(cable);
        if (cable.kind == midiKind && newEnds.contains(cable.source))
            fromNotes.push_back(cable);
    }
    const auto joined = [&graph](const std::uint64_t from, const std::uint64_t fromPort, const std::uint64_t to, const std::uint64_t toPort) {
        return graph.editorConnect(from, fromPort, to, toPort).isEmpty();
    };
    auto good = !toOutput.empty();
    auto sound = false; // through the effects
    auto direct = false; // beside them
    auto notes = false;
    for (const auto& cable : cables) {
        const auto from = kept.contains(cable.source);
        const auto to = kept.contains(cable.destination);
        sound = sound || (cable.kind == audioKind && to && instrument.contains(cable.source));
        direct = direct || (cable.kind == audioKind && instrument.contains(cable.source) && boundaries.contains(cable.destination));
        notes = notes || (cable.kind == midiKind && from && instrument.contains(cable.destination));
    }
    if (sound && !direct)
        for (const auto& cable : toOutput)
            (void) graph.editorDisconnect(cable.source, cable.sourcePort, cable.destination, cable.destinationPort);
    if (notes)
        for (const auto& cable : fromNotes)
            (void) graph.editorDisconnect(cable.source, cable.sourcePort, cable.destination, cable.destinationPort);
    std::set<std::pair<std::uint64_t, std::uint64_t>> fed, given;
    for (const auto& cable : cables) {
        const auto from = kept.contains(cable.source);
        const auto to = kept.contains(cable.destination);
        if (from == to)
            continue;
        if (to && cable.kind == audioKind && instrument.contains(cable.source)) {
            // The new instrument's sound, where the old one's went in.
            if (fed.emplace(cable.destination, cable.destinationPort).second)
                for (const auto& end : toOutput)
                    good = joined(end.source, end.sourcePort, now[cable.destination], cable.destinationPort) && good;
        } else if (from && cable.kind == audioKind && boundaries.contains(cable.destination)) {
            for (const auto& end : toOutput)
                if (given.emplace(cable.source, end.destination).second)
                    good = joined(now[cable.source], cable.sourcePort, end.destination, end.destinationPort) && good;
        } else if (from && cable.kind == midiKind && instrument.contains(cable.destination)) {
            for (const auto& end : fromNotes)
                (void) joined(now[cable.source], cable.sourcePort, end.destination, end.destinationPort);
        } else if (to && boundaries.contains(cable.source)) {
            // The notes as they come in, a side chain's input.
            if (const auto end = ends.find(types[cable.source]); end != ends.end())
                (void) joined(end->second, cable.sourcePort, now[cable.destination], cable.destinationPort);
        }
    }
    if (!good)
        undo();
    return good;
}

} // namespace cydaw::v2::instrument_swap
