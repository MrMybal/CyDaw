#include "InstrumentSwap.h"

#include <algorithm>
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

} // namespace cydaw::v2::instrument_swap
