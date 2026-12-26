// Functions (cards kept under one name, every use of them the same), a graph's
// own sockets, values with nothing plugged into them, probes and cables told by
// a name. What is checked is the sound itself, wherever it could change.
#include "GraphDocument.h"
#include "NativeDspRuntime.h"
#include "SamplerMapFile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

using namespace cydaw;
using app::GraphDocument;

namespace {

int failures {};
void expect(const bool okay, const std::string_view message)
{
    if (!okay) {
        ++failures;
        std::cerr << "FAILED: " << message << '\n';
    }
}

using Id = std::uint64_t;

Id end(const GraphDocument& graph, const char* const prefix)
{
    for (const auto& node : graph.editorNodes())
        if (node.typeKey.startsWith(prefix))
            return node.id;
    return 0;
}
const GraphDocument::EditorNode* find(const std::vector<GraphDocument::EditorNode>& nodes, const Id id)
{
    const auto found = std::ranges::find(nodes, id, &GraphDocument::EditorNode::id);
    return found != nodes.end() ? &*found : nullptr;
}
// The nth socket of a kind on a side.
Id socket(const GraphDocument& graph, const Id id, const bool input, const int kind = 0, int nth = 0)
{
    const auto nodes = graph.editorNodes();
    if (const auto* node = find(nodes, id))
        for (const auto& port : node->ports)
            if (port.input == input && port.kind == kind && !port.key.startsWith("knob.") && nth-- == 0)
                return port.id;
    return 0;
}
Id socketKey(const GraphDocument& graph, const Id id, const char* const key)
{
    const auto nodes = graph.editorNodes();
    if (const auto* node = find(nodes, id))
        for (const auto& port : node->ports)
            if (port.key == key)
                return port.id;
    return 0;
}
bool wire(GraphDocument& graph, const Id from, const Id to, const int kind = 0)
{
    const auto error = graph.editorConnect(from, socket(graph, from, false, kind), to, socket(graph, to, true, kind));
    if (error.isNotEmpty())
        std::cerr << "  not wired: " << error << '\n';
    return error.isEmpty();
}
void row(GraphDocument& graph, const std::vector<Id>& cards)
{
    for (const auto& cable : graph.editorConnections())
        if (cable.kind == 0)
            (void) graph.editorDisconnect(cable.source, cable.sourcePort, cable.destination, cable.destinationPort);
    for (std::size_t index = 1; index < cards.size(); ++index)
        expect(wire(graph, cards[index - 1], cards[index]), "a row of cards is wired");
}
void turn(GraphDocument& graph, const Id card, const char* const key, const double value)
{
    expect(graph.editorSetParameter("node." + base::Text(static_cast<std::int64_t>(card)) + "." + key, value),
           std::string("a setting is known: ") + key);
}

// Half a second of a tone through the graph, from rest; both sides.
std::vector<float> heard(const GraphDocument& graph)
{
    constexpr int block = 256;
    app::NativeDspRuntime runtime;
    runtime.configure(48'000.0, block, 2);
    const auto set = runtime.setGraph(graph.nativeDspGraph());
    expect(set.wasOk(), "the graph plays");
    std::vector<float> out;
    std::array<std::array<float, block>, 2> data {};
    float* channels[] { data[0].data(), data[1].data() };
    auto frame = 0;
    for (int at = 0; at < 94; ++at) {
        for (int index = 0; index < block; ++index, ++frame) {
            data[0][static_cast<std::size_t>(index)] = 0.5f * static_cast<float>(std::sin(0.031 * frame) * std::sin(0.0007 * frame));
            data[1][static_cast<std::size_t>(index)] = 0.4f * static_cast<float>(std::sin(0.047 * frame));
        }
        native::PlanarBuffer buffer { channels, 2, block };
        (void) static_cast<native::NativeDspRuntime&>(runtime).process(buffer, 0, block);
        for (const auto& side : data)
            out.insert(out.end(), side.begin(), side.end());
    }
    return out;
}
double apart(const std::vector<float>& a, const std::vector<float>& b)
{
    auto worst = a.size() == b.size() ? 0.0 : 1.0e9;
    for (std::size_t index = 0; index < std::min(a.size(), b.size()); ++index)
        worst = std::max(worst, std::abs(static_cast<double>(a[index]) - b[index]));
    return worst;
}
double loudest(const std::vector<float>& a)
{
    auto most = 0.0;
    for (const auto sample : a)
        most = std::max(most, std::abs(static_cast<double>(sample)));
    return most;
}

// input -> drive -> filter -> delay -> output, an LFO moving the filter and a
// constant setting the delay's mix.
struct Chain {
    GraphDocument graph;
    Id input {}, output {}, drive {}, filter {}, delay {}, lfo {}, constant {};
    Chain()
    {
        graph.setLayoutChangedHandler([] {});
        input = end(graph, "graph-audio-input-");
        output = end(graph, "graph-audio-output-");
        drive = graph.editorAddNode("drive", { 0.30f, 0.40f });
        filter = graph.editorAddNode("lowpass", { 0.50f, 0.40f });
        delay = graph.editorAddNode("delay", { 0.70f, 0.40f });
        lfo = graph.editorAddNode("lfo", { 0.30f, 0.70f });
        constant = graph.editorAddNode("value-constant", { 0.50f, 0.80f });
        row(graph, { input, drive, filter, delay, output });
        turn(graph, drive, "drive.db", 12.0);
        turn(graph, constant, "value.constant", 0.4);
        const auto cutoff = socketKey(graph, filter, "cutoff");
        const auto lfoOut = socket(graph, lfo, false, 2);
        expect(graph.editorConnect(lfo, lfoOut, filter, cutoff).isEmpty(), "an LFO goes to a cutoff");
        expect(graph.editorSetConnectionMode(lfo, lfoOut, filter, cutoff, 1, 0.35f), "it moves it around its value");
        expect(graph.editorConnect(constant, socket(graph, constant, false, 2), delay, socketKey(graph, delay, "mix")).isEmpty(),
               "a constant sets a mix");
    }
};

void selectionToFunction()
{
    Chain chain;
    auto& graph = chain.graph;
    const auto before = heard(graph);
    expect(loudest(before) > 0.01, "the chain is heard");
    const auto steps = graph.editorHistorySteps();
    const auto cards = graph.editorNodes().size();
    base::Text error;
    const auto made = graph.editorCreateFunction({ chain.drive, chain.filter, chain.delay }, "Colour", error);
    expect(made != 0, "cards become a function (" + error.toStdString() + ")");
    expect(graph.editorHistorySteps() == steps + 1, "making a function is one step");
    expect(graph.editorNodes().size() == cards - 2, "one card in the place of three");
    expect(apart(before, heard(graph)) < 1.0e-6, "a function sounds as its cards did, what moved its settings included");
    const auto functions = graph.editorFunctions();
    expect(functions.size() == 1 && functions.front().uses == 1 && functions.front().name == "Colour",
           "the graph knows its function and its use");
    const auto nodes = graph.editorNodes();
    const auto* card = find(nodes, made);
    expect(card != nullptr && card->composite && GraphDocument::isFunctionKey(card->typeKey), "its card is the function's");
    // In (audio), then the two values that came in, named as the settings they
    // move.
    std::vector<std::string> names;
    if (card != nullptr)
        for (const auto& port : card->ports)
            if (!port.key.startsWith("knob."))
                names.push_back((port.input ? "in " : "out ") + port.name.toStdString());
    expect(names.size() == 4 && names[0] == "in In" && names[3] == "out Out", "its sockets are what crossed its edge");
    if (failures != 0)
        for (const auto& name : names)
            std::cerr << "  socket: " << name << '\n';
    // The depth of a cable that went in is still the use's own to turn.
    for (const auto& cable : graph.editorConnections())
        if (cable.source == chain.lfo)
            expect(cable.destination == made && cable.mode == 1 && std::abs(cable.amount - 0.35f) < 1.0e-5f, "the modulation keeps its depth");

    // Saved and opened again; undone.
    GraphDocument again;
    again.restore(base::JSON::parse(base::JSON::toString(graph.serialise())));
    expect(apart(before, heard(again)) < 1.0e-6, "a function sounds the same once saved and opened");
    expect(again.editorFunctionStamp(functions.front().key) == graph.editorFunctionStamp(functions.front().key),
           "a function's stamp survives being saved");
    expect(graph.editorUndo() && graph.editorNodes().size() == cards && apart(before, heard(graph)) < 1.0e-6, "undone in one go");
    expect(graph.editorRedo() && graph.editorFunctions().size() == 1, "and done again");
}

void everyUseFollows()
{
    Chain chain;
    auto& graph = chain.graph;
    base::Text error;
    const auto first = graph.editorCreateFunction({ chain.drive }, "Heat", error);
    expect(first != 0, "one card alone makes a function");
    const auto key = graph.editorNodeTypeKey(first);
    const auto document = graph.editorFunctionDocument(key);
    expect(GraphDocument::functionReadable(document), "a function's document is readable");
    const auto second = graph.editorInsertFunction(document, { 0.6f, 0.2f }, error);
    expect(second != 0 && graph.editorFunctions().front().uses == 2, "a second use is the same function");
    row(graph, { chain.input, first, chain.filter, second, chain.delay, chain.output });
    const auto before = heard(graph);

    // Opened in place: its drive turned down, a filter added after it.
    GraphDocument inside;
    inside.setLayoutChangedHandler([] {});
    inside.restore(graph.editorModuleGraphState(key));
    const auto inCard = end(inside, "graph-audio-input-");
    const auto outCard = end(inside, "graph-audio-output-");
    const auto drive = end(inside, "drive");
    expect(inCard != 0 && outCard != 0 && drive != 0, "opened, it has its cards and its own ends");
    const auto highpass = inside.editorAddNode("highpass", { 0.6f, 0.4f });
    row(inside, { inCard, drive, highpass, outCard });
    turn(inside, drive, "drive.db", 3.0);
    (void) inside.editorAddComment("Why", { 0.2f, 0.2f }, { 0.3f, 0.3f });
    expect(inside.editorSetProbe({ drive, socket(inside, drive, false), false, { 0.02f, 0.03f } }, true), "a socket is watched inside");
    graph.editorApplyModuleGraphState(key, inside.serialise(), true);
    const auto after = heard(graph);
    expect(apart(before, after) > 0.01, "both uses changed");
    // The same thing by hand.
    Chain hand;
    const auto lay = [&](const Id left) {
        const auto d = hand.graph.editorAddNode("drive", { 0.2f, 0.2f });
        const auto h = hand.graph.editorAddNode("highpass", { 0.2f, 0.2f });
        turn(hand.graph, d, "drive.db", 3.0);
        expect(wire(hand.graph, left, d) && wire(hand.graph, d, h), "by hand");
        return h;
    };
    for (const auto& cable : hand.graph.editorConnections())
        if (cable.kind == 0)
            (void) hand.graph.editorDisconnect(cable.source, cable.sourcePort, cable.destination, cable.destinationPort);
    const auto one = lay(hand.input);
    expect(wire(hand.graph, one, hand.filter), "by hand");
    const auto two = lay(hand.filter);
    expect(wire(hand.graph, two, hand.delay) && wire(hand.graph, hand.delay, hand.output), "by hand");
    expect(apart(after, heard(hand.graph)) < 1.0e-6, "every use plays the function as it is now");
    // What is beside the cards stays with the function.
    GraphDocument back;
    back.restore(graph.editorModuleGraphState(key));
    expect(back.editorComments().size() == 1 && back.editorProbes().size() == 1, "a function keeps its comments and what is watched in it");

    // Another graph follows with what it is given; the same again is nothing.
    GraphDocument other;
    other.setLayoutChangedHandler([] {});
    const auto use = other.editorInsertFunction(document, { 0.5f, 0.4f }, error);
    row(other, { end(other, "graph-audio-input-"), use, end(other, "graph-audio-output-") });
    const auto now = graph.editorFunctionDocument(key);
    expect(GraphDocument::functionStamp(now) != GraphDocument::functionStamp(document), "a changed function has another stamp");
    const auto steps = other.editorHistorySteps();
    expect(other.editorTakeFunction(now), "another graph takes the change");
    expect(other.editorHistorySteps() == steps + 1, "in one step");
    expect(!other.editorTakeFunction(now), "it has it already");
    expect(other.editorFunctionStamp(key) == GraphDocument::functionStamp(now), "both have the same function");
    expect(!GraphDocument().editorTakeFunction(now), "a graph without it is left alone");

    // This one goes its own way.
    const auto own = graph.editorMakeFunctionOwn(second);
    expect(own.isNotEmpty() && !GraphDocument::isFunctionKey(own) && graph.editorFunctions().front().uses == 1, "one use made its own");
    expect(apart(after, heard(graph)) < 1.0e-6, "it sounds as it did");
    GraphDocument louder;
    louder.setLayoutChangedHandler([] {});
    louder.restore(graph.editorModuleGraphState(key));
    turn(louder, end(louder, "drive"), "drive.db", 20.0);
    const auto cards = [&] { return base::JSON::toString(graph.editorModuleGraphState(own).getProperty("nodes", {}), true); };
    const auto ownBefore = cards();
    graph.editorApplyModuleGraphState(key, louder.serialise(), true);
    expect(cards() == ownBefore, "and no longer follows the function");
}

void socketsOfAFunction()
{
    Chain chain;
    auto& graph = chain.graph;
    base::Text error;
    const auto made = graph.editorCreateFunction({ chain.filter, chain.delay }, "Space", error);
    const auto key = graph.editorNodeTypeKey(made);
    GraphDocument inside;
    inside.setLayoutChangedHandler([] {});
    inside.restore(graph.editorModuleGraphState(key));
    std::vector<Id> values;
    for (const auto& node : inside.editorNodes())
        if (node.typeKey == "graph-value-input")
            values.push_back(node.id);
    expect(values.size() == 2, "two values come in");
    if (values.size() != 2)
        return;
    // Order and names.
    expect(inside.editorMoveBoundary(values[1], -1), "an input goes up");
    expect(!inside.editorMoveBoundary(values[1], -1), "not before the sound");
    expect(inside.editorSetAlias(values[1], "Wet"), "an input takes a name");
    const auto before = heard(graph);
    graph.editorApplyModuleGraphState(key, inside.serialise(), true);
    std::vector<std::string> names;
    for (const auto& node : graph.editorNodes())
        if (node.id == made)
            for (const auto& port : node.ports)
                if (port.input && !port.key.startsWith("knob."))
                    names.push_back(port.name.toStdString());
    expect(names.size() == 3 && names[1] == "Wet", "its card has them in that order, by that name");
    expect(apart(before, heard(graph)) < 1.0e-6, "its cables stay on the sockets they were on");
    // One less: its cable goes with it, the rest plays on.
    const auto cables = graph.editorConnections().size();
    expect(inside.editorRemoveBoundary(values[1]), "an input taken away");
    graph.editorApplyModuleGraphState(key, inside.serialise(), true);
    expect(graph.editorConnections().size() == cables - 1, "a cable onto a socket that is gone goes too");
    expect(loudest(heard(graph)) > 0.01, "the rest is still heard");

    // A knob of a card inside, shown as a socket and a socket hidden: as the
    // person left them once saved and opened again, inside a function too.
    const auto shown = [](const GraphDocument& document, const Id card) {
        std::vector<int> found;
        for (const auto& node : document.editorNodes())
            if (node.id == card)
                for (const auto& port : node.ports)
                    found.push_back(port.exposure);
        return found;
    };
    const auto outer = graph.editorCreateFunction({ chain.drive, made }, "Outer", error);
    GraphDocument around;
    around.setLayoutChangedHandler([] {});
    around.restore(graph.editorModuleGraphState(graph.editorNodeTypeKey(outer)));
    const auto card = [&]() -> Id {
        for (const auto& node : around.editorNodes())
            if (node.typeKey == key)
                return node.id;
        return 0;
    }();
    auto turned = 0;
    for (const auto& node : around.editorNodes())
        if (node.id == card)
            for (const auto& port : node.ports)
                if (port.input)
                    (void) around.editorSetPortExposure(card, port.id, ++turned % 2 == 0);
    const auto left = shown(around, card);
    GraphDocument again;
    again.setLayoutChangedHandler([] {});
    again.restore(base::JSON::parse(base::JSON::toString(around.serialise(), true)));
    expect(card != 0 && std::ranges::count(left, 0) > 0 && std::ranges::count(left, 1) > 0 && shown(again, card) == left,
           "the sockets shown and hidden on a function's card stay so once opened again");
}

void insideOneAnother()
{
    Chain chain;
    auto& graph = chain.graph;
    base::Text error;
    const auto before = heard(graph);
    const auto inner = graph.editorCreateFunction({ chain.filter }, "Inner", error);
    const auto innerKey = graph.editorNodeTypeKey(inner);
    const auto outer = graph.editorCreateFunction({ chain.drive, inner, chain.delay }, "Outer", error);
    expect(outer != 0, "a function goes inside another");
    const auto outerKey = graph.editorNodeTypeKey(outer);
    expect(apart(before, heard(graph)) < 1.0e-6, "nested functions sound the same");
    const auto document = graph.editorFunctionDocument(outerKey);
    expect(GraphDocument::functionHolds(document, innerKey) && !GraphDocument::functionHolds(graph.editorFunctionDocument(innerKey), outerKey),
           "which one is inside the other is known");
    GraphDocument other;
    other.setLayoutChangedHandler([] {});
    const auto use = other.editorInsertFunction(base::JSON::parse(base::JSON::toString(document)), { 0.5f, 0.4f }, error);
    expect(use != 0 && other.editorHasClass(innerKey), "a function brings those it is made of");
    // Where the signal inside is made in the engine.
    std::set<std::uint64_t> engine;
    for (const auto& [nodeKey, id] : graph.editorEngineNodes())
        engine.insert(nodeKey);
    const auto there = [&](const GraphDocument::EditorSignal& signal) {
        return std::ranges::any_of(signal.sources, [&](const auto& source) { return engine.contains(source.key); });
    };
    expect(there(graph.editorSignalAt({}, outer, socket(graph, outer, false), false)), "a function's output is found in the engine");
    expect(there(graph.editorSignalAt({ outer }, chain.drive, socket(chain.graph, chain.drive, false), false))
               || !graph.editorSignalAt({ outer }, chain.drive, 2, false).sources.empty(),
           "a card inside is found too");
    GraphDocument innerGraph;
    innerGraph.restore(graph.editorModuleGraphState(innerKey));
    const auto filterIn = graph.editorSignalAt({ outer, inner }, chain.filter, socket(innerGraph, chain.filter, true), true);
    expect(filterIn.fed && filterIn.sources.size() == 1 && filterIn.sources.front().type == "drive" && there(filterIn),
           "what reaches a card two levels down comes from the card outside");
    const auto cutoff = graph.editorSignalAt({ outer, inner }, chain.filter, socketKey(innerGraph, chain.filter, "cutoff"), true);
    expect(cutoff.kind == 2 && cutoff.sources.size() == 1 && cutoff.sources.front().type == "lfo-core" && there(cutoff),
           "and a value from the LFO outside both");
}

// What a function brings with it, and what the graph has already.
void broughtAlong()
{
    // An older version of an inner function, inside a document, does not put
    // the graph's own back.
    Chain chain;
    auto& graph = chain.graph;
    base::Text error;
    const auto inner = graph.editorCreateFunction({ chain.drive }, "Inner", error);
    const auto innerKey = graph.editorNodeTypeKey(inner);
    const auto outer = graph.editorCreateFunction({ inner, chain.filter }, "Outer", error);
    const auto older = graph.editorFunctionDocument(graph.editorNodeTypeKey(outer));

    Chain now;
    const auto kept = now.graph.editorInsertFunction(graph.editorFunctionDocument(innerKey), { 0.5f, 0.5f }, error);
    GraphDocument inside;
    inside.setLayoutChangedHandler([] {});
    inside.restore(now.graph.editorModuleGraphState(innerKey));
    turn(inside, end(inside, "drive"), "drive.db", 20.0);
    now.graph.editorApplyModuleGraphState(innerKey, inside.serialise(), true);
    const auto stamp = now.graph.editorFunctionStamp(innerKey);
    expect(kept != 0 && stamp != graph.editorFunctionStamp(innerKey), "an inner function changed here");
    expect(now.graph.editorInsertFunction(older, { 0.6f, 0.6f }, error) != 0 && now.graph.editorFunctionStamp(innerKey) == stamp,
           "a function brought in leaves those the graph has as they are");

    // The devices it is made of, in whatever order they are written.
    auto shuffled = base::JSON::parse(base::JSON::toString(older, true));
    auto* holder = shuffled.getProperty("graph", {}).getDynamicObject();
    base::Array<base::Value> turned;
    if (const auto* modules = holder->getProperty("modules").getArray())
        for (int index = static_cast<int>(modules->size()); --index >= 0;)
            turned.add((*modules)[index]);
    holder->setProperty("modules", turned);
    expect(GraphDocument::functionStamp(shuffled) == GraphDocument::functionStamp(older), "a function is the same in any order");

    // Pasted where it is known: another use of the same one.
    Chain other;
    (void) other.graph.editorInsertFunction(graph.editorFunctionDocument(innerKey), { 0.5f, 0.5f }, error);
    const auto pasted = other.graph.editorPaste(now.graph.editorCopy({ kept }), { 0.4f, 0.4f });
    expect(pasted.size() == 1 && other.graph.editorNodeTypeKey(pasted.front()) == innerKey, "a function's card pasted stays the function's");
}

// A device inside a device written before the one it holds.
void outerFirst()
{
    Chain chain;
    auto& graph = chain.graph;
    base::Text error;
    const auto before = heard(graph);
    const auto inner = graph.editorCreateFunction({ chain.drive }, "Inner", error);
    const auto middle = graph.editorCreateFunction({ inner }, "Middle", error);
    const auto outer = graph.editorCreateFunction({ middle, chain.filter }, "Outer", error);
    expect(outer != 0 && apart(before, heard(graph)) < 1.0e-6, "three functions inside one another sound the same");
    const auto key = graph.editorNodeTypeKey(outer);
    for (const auto forward : { true, false }) {
        auto document = base::JSON::parse(base::JSON::toString(graph.editorFunctionDocument(key), true));
        auto* holder = document.getProperty("graph", {}).getDynamicObject();
        base::Array<base::Value> modules;
        if (const auto* values = holder->getProperty("modules").getArray())
            for (int index = 0; index < static_cast<int>(values->size()); ++index)
                modules.add((*values)[forward ? index : static_cast<int>(values->size()) - 1 - index]);
        holder->setProperty("modules", modules);
        // Its cables kept: its inside is wired as it was.
        GraphDocument taken;
        taken.setLayoutChangedHandler([] {});
        const auto use = taken.editorInsertFunction(document, { 0.5f, 0.5f }, error);
        expect(use != 0 && GraphDocument::functionStamp(taken.editorFunctionDocument(key)) == GraphDocument::functionStamp(document),
               forward ? "a function brought with those inside it is whole" : "whatever the order they are written in");
    }
}

// Cables that move a knob, and a container with two ends.
void gestures()
{
    Chain chain;
    auto& graph = chain.graph;
    const auto cables = graph.editorConnections();
    const auto wobble = std::ranges::find_if(cables, [&](const auto& cable) { return cable.destination == chain.filter && cable.mode == 1; });
    expect(wobble != cables.end(), "a cable moves the cutoff");
    if (wobble == cables.end())
        return;
    base::Text error;
    const auto between = graph.editorInsertOnCable("value-multiply", { 0.4f, 0.8f }, *wobble, error);
    const auto depth = [&](const Id from) {
        for (const auto& cable : graph.editorConnections())
            if (cable.source == from && cable.destination == chain.filter)
                return cable.mode == 1 ? cable.amount : -1.0f;
        return -2.0f;
    };
    if (between != 0) {
        expect(std::abs(depth(between) - 0.35f) < 1.0e-5f, "a card put on it: it still moves it, by as much");
        expect(graph.editorRemoveKeepingCables({ between }) && std::abs(depth(wobble->source) - 0.35f) < 1.0e-5f,
               "taken out again: it does as well");
    } else {
        std::cerr << "  no card goes on it: " << error << '\n';
        expect(false, "a card goes on a cable that moves a knob");
    }

    // XY FX has two ends: its corners' mix, then its post chain's.
    GraphDocument rack;
    rack.setLayoutChangedHandler([] {});
    const auto head = rack.editorInsertContainer("xy-fx", 0);
    const auto whole = rack.editorContainer(head);
    expect(head != 0 && whole && whole->blend != 0, "XY FX has two ends");
    if (!whole)
        return;
    std::vector<Id> all { head, whole->end, whole->blend };
    for (const auto& branch : whole->branches)
        all.insert(all.end(), branch.begin(), branch.end());
    GraphDocument there;
    there.setLayoutChangedHandler([] {});
    const auto added = there.editorPaste(rack.editorCopy(all), { 0.5f, 0.5f });
    const auto copy = std::ranges::find_if(added, [&](const Id id) { return there.editorIsContainer(id); });
    const auto again = copy != added.end() ? there.editorContainer(*copy) : std::nullopt;
    expect(again && again->end != 0 && again->blend != 0 && again->branches.size() == whole->branches.size(), "copied and pasted, it has both still");
}

void instruments()
{
    GraphDocument graph;
    graph.setLayoutChangedHandler([] {});
    expect(graph.insertFactoryDevice("subtractive-synth").wasOk() || graph.insertFactoryDevice("ambre-instrument").wasOk(),
           "an instrument to start from");
    engine::PolySynthGraphPlan plan;
    expect(graph.compilePolySynthGraph(plan).wasOk() && plan.enabled, "it plays notes");
    std::vector<Id> voice;
    for (const auto& node : graph.editorNodes())
        if (!node.boundary)
            voice.push_back(node.id);
    base::Text error;
    const auto made = graph.editorCreateFunction(voice, "Voice", error);
    expect(made != 0, "an instrument's cards become a function (" + error.toStdString() + ")");
    engine::PolySynthGraphPlan after;
    expect(graph.compilePolySynthGraph(after).wasOk() && after.enabled, "which still plays notes");
}

void valuesWithNothingPlugged()
{
    GraphDocument graph;
    graph.setLayoutChangedHandler([] {});
    const auto input = end(graph, "graph-audio-input-");
    const auto output = end(graph, "graph-audio-output-");
    const auto gain = graph.editorAddNode("gain", { 0.5f, 0.4f });
    const auto product = graph.editorAddNode("value-multiply", { 0.3f, 0.7f });
    row(graph, { input, gain, output });
    expect(graph.editorConnect(product, socket(graph, product, false, 2), gain, socketKey(graph, gain, "gain")).isEmpty(),
           "a product sets a gain");
    const auto a = socket(graph, product, true, 2, 0);
    const auto b = socket(graph, product, true, 2, 1);
    expect(a != 0 && b != 0 && graph.editorSetPortDefault(product, a, 3.0) && graph.editorSetPortDefault(product, b, -4.0),
           "both numbers are written on the sockets");
    // Once a value set from the start is reached.
    const auto settled = [](const GraphDocument& played) {
        const auto all = heard(played);
        return loudest({ all.begin() + static_cast<std::ptrdiff_t>(all.size() / 2), all.end() });
    };
    const auto level = [&] { return settled(graph); };
    const auto twelveDown = level();
    expect(graph.editorSetPortDefault(product, b, 0.0), "one is changed");
    const auto whole = level();
    expect(std::abs(20.0 * std::log10(twelveDown / whole) + 12.0) < 0.1, "3 x -4 is 12 dB down");
    GraphDocument again;
    expect(graph.editorSetPortDefault(product, b, -4.0), "changed back");
    again.restore(base::JSON::parse(base::JSON::toString(graph.serialise())));
    expect(std::abs(settled(again) - twelveDown) < 1.0e-6, "the numbers are saved");
}

void looks()
{
    Chain chain;
    auto& graph = chain.graph;
    const auto sound = graph.editorSoundSerial();
    const auto probe = GraphDocument::EditorProbe { chain.filter, socket(graph, chain.filter, false), false, { 0.05f, -0.1f } };
    const auto steps = graph.editorHistorySteps();
    expect(graph.editorSetProbe(probe, true) && graph.editorHistorySteps() == steps + 1, "a socket is watched, in one step");
    const auto cables = graph.editorConnections();
    const auto cable = std::ranges::find_if(cables, [&](const auto& item) { return item.source == chain.lfo; });
    expect(cable != cables.end() && graph.editorSetCableLink(*cable, "Wobble"), "a cable is told by a name");
    expect(graph.editorSoundSerial() == sound, "neither touches the sound");
    GraphDocument again;
    again.restore(base::JSON::parse(base::JSON::toString(graph.serialise())));
    const auto kept = again.editorConnections();
    expect(again.editorProbes().size() == 1 && again.editorProbes().front().sameSocket(probe)
               && std::abs(again.editorProbes().front().offset.x - 0.05f) < 1.0e-5f,
           "what is watched is saved");
    expect(std::ranges::any_of(kept, [&](const auto& item) { return item.link == "Wobble"; }), "and the cable's name");
    expect(graph.editorRemoveNodes({ chain.filter }) && graph.editorProbes().empty(), "a card taken out is no longer watched");
    expect(graph.editorUndo() && graph.editorProbes().size() == 1, "until it comes back");
    expect(graph.editorSetProbe(probe, false) && graph.editorProbes().empty(), "watched no more");
}

} // namespace

int main()
{
    selectionToFunction();
    everyUseFollows();
    socketsOfAFunction();
    insideOneAnother();
    broughtAlong();
    outerFirst();
    gestures();
    instruments();
    valuesWithNothingPlugged();
    looks();
    app::SampleStore::shutdown();
    if (failures == 0)
        std::cout << "Functions, sockets, probes and names: all passed\n";
    return failures == 0 ? 0 : 1;
}
