#include "GraphRemote.h"

#include "GraphEditor.h"
#include "GraphLayout.h"
#include "GraphProbes.h"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace cydaw::v2::graph_remote {

namespace {

using app::GraphDocument;
using Value = cydaw::base::Value;

Value object() { return Value(new cydaw::base::Object()); }
void set(Value& to, const char* name, const Value& value) { to.getDynamicObject()->setProperty(name, value); }

struct Request {
    const Value& from;
    [[nodiscard]] bool has(const char* name) const { return !from.getProperty(name, Value()).isVoid(); }
    [[nodiscard]] cydaw::base::Text text(const char* name) const { return from.getProperty(name, Value()).toString(); }
    [[nodiscard]] double number(const char* name, const double otherwise = 0.0) const
    {
        const auto value = from.getProperty(name, Value());
        const auto read = value.isVoid() ? otherwise : static_cast<double>(value);
        return std::isfinite(read) ? read : otherwise;
    }
    [[nodiscard]] std::uint64_t id(const char* name) const { return static_cast<std::uint64_t>(std::max(0.0, number(name))); }
    [[nodiscard]] bool flag(const char* name, const bool otherwise) const
    {
        const auto value = from.getProperty(name, Value());
        return value.isVoid() ? otherwise : static_cast<bool>(value);
    }
    [[nodiscard]] std::vector<std::uint64_t> ids() const
    {
        std::vector<std::uint64_t> out;
        if (const auto* list = from.getProperty("nodeIds", Value()).getArray())
            for (const auto& item : *list)
                out.push_back(static_cast<std::uint64_t>(static_cast<std::int64_t>(item)));
        if (out.empty() && id("nodeId") != 0)
            out.push_back(id("nodeId"));
        return out;
    }
};

Value readingOf(const GraphProbes::Reading& reading)
{
    using State = GraphProbes::Reading::State;
    auto result = object();
    const char* states[] = { "live", "still", "in_voices", "unplugged", "not_played", "unmeasured" };
    set(result, "state", states[static_cast<std::size_t>(reading.state)]);
    if (reading.kind == 0 && (reading.state == State::live || reading.state == State::still)) {
        set(result, "leftDb", reading.leftDb);
        set(result, "rightDb", reading.rightDb);
        set(result, "wavePoints", reading.waveCount);
    }
    if (reading.hasValue) {
        set(result, "value", reading.value);
        cydaw::base::Array<Value> history;
        for (auto at = reading.historyCount - 1; at >= 0; --at)
            history.add(reading.history[static_cast<std::size_t>((reading.write - 1 - at + GraphProbes::historyLength) % GraphProbes::historyLength)]);
        set(result, "history", history);
    }
    if (reading.kind == 1) {
        cydaw::base::Array<Value> notes;
        for (const auto& note : reading.notes)
            notes.add(cydaw::base::Text::fromUTF8(GraphProbes::noteText(note).c_str()));
        set(result, "events", notes);
    }
    return result;
}

Value probesOf(const GraphSlot& slot)
{
    cydaw::base::Array<Value> list;
    for (const auto& probe : slot.graph().editorProbes()) {
        auto entry = object();
        set(entry, "nodeId", static_cast<std::int64_t>(probe.node));
        set(entry, "port", static_cast<std::int64_t>(probe.port));
        set(entry, "input", probe.input);
        if (const auto* reading = GraphProbes::latest(slot, { probe.node, probe.port, probe.input }))
            set(entry, "reading", readingOf(*reading));
        list.add(entry);
    }
    auto result = object();
    set(result, "probes", list);
    return result;
}

Value functionValue(const Studio::Function& function)
{
    auto entry = object();
    set(entry, "key", function.key);
    set(entry, "name", function.name);
    set(entry, "description", function.description);
    set(entry, "uses", function.uses);
    set(entry, "inLibrary", function.file != cydaw::base::File());
    set(entry, "differs", function.differs);
    return entry;
}

} // namespace

std::optional<Answer> run(Studio& studio, GraphSlot& slot, const std::optional<TrackRef>& track, const bool workshop, const cydaw::base::Text& action,
                          const Value& request)
{
    cydaw::base::ignoreUnused(track);
    const Request asked { request };
    auto& graph = slot.graph();
    const auto fail = [](const cydaw::base::Text& why) { return Answer { {}, why, false }; };
    const auto done = [](Value result, const bool sound = false) { return Answer { std::move(result), {}, sound }; };
    const auto nodeId = asked.id("nodeId");
    const auto port = asked.id("port");

    if (action == "probe") {
        // {nodeId, port, on}: a socket's signal kept in view beside it.
        const auto on = asked.flag("on", true);
        GraphDocument::EditorProbe probe { nodeId, port, asked.flag("input", false), {} };
        const auto probes = graph.editorProbes();
        const auto known = std::ranges::find_if(probes, [&probe](const auto& other) { return other.sameSocket(probe); });
        if (known != probes.end()) {
            probe.offset = known->offset;
        } else {
            GraphScene scene;
            scene.read(slot, false);
            scene.place({ {}, { 1.0f, 1.0f }, {}, 1.0f });
            probe.offset = GraphEditor::probeOffset(scene, 1.0f, probe, probes);
        }
        if (asked.has("x") || asked.has("y"))
            probe.offset = { static_cast<float>(asked.number("x", probe.offset.x)), static_cast<float>(asked.number("y", probe.offset.y)) };
        if (!graph.editorSetProbe(probe, on))
            return fail("no such socket, it is not watched, or too many are");
        return done(probesOf(slot));
    }
    if (action == "probes")
        return done(probesOf(slot));

    if (action == "find") {
        const auto query = asked.text("text");
        if (query.trim().isEmpty())
            return fail("find needs text");
        GraphScene scene;
        scene.read(slot, false);
        const auto [cards, comments] = GraphEditor::cardsNamed(scene, query);
        cydaw::base::Array<Value> found;
        for (const auto id : cards) {
            auto entry = object();
            set(entry, "nodeId", static_cast<std::int64_t>(id));
            set(entry, "title", scene.card(id)->node->title);
            set(entry, "type", scene.card(id)->node->typeKey);
            found.add(entry);
        }
        cydaw::base::Array<Value> said;
        for (const auto id : comments)
            for (const auto& comment : scene.comments())
                if (comment.id == id)
                    said.add(comment.title);
        auto result = object();
        set(result, "cards", found);
        set(result, "comments", said);
        return done(result);
    }
    if (action == "states") {
        // The cards nothing arrives at, those that lead nowhere.
        GraphScene scene;
        scene.read(slot, false);
        cydaw::base::Array<Value> empty;
        cydaw::base::Array<Value> lost;
        for (const auto& card : scene.cards()) {
            if (card.nothingComes)
                empty.add(static_cast<std::int64_t>(card.node->id));
            if (card.leadsNowhere)
                lost.add(static_cast<std::int64_t>(card.node->id));
        }
        auto result = object();
        set(result, "nothingArrives", empty);
        set(result, "leadsNowhere", lost);
        return done(result);
    }
    if (action == "tidy") {
        const auto ids = asked.ids();
        auto result = object();
        set(result, "moved", graph_layout::arrange(graph, ids));
        return done(result);
    }
    if (action == "link") {
        // {source, destination, ...} one cable, or {nodeId, port} all those
        // of an output; name empty: drawn as a line again.
        const auto name = asked.text("name").trim();
        auto count = 0;
        if (nodeId != 0) {
            count = graph.editorSetSocketLink(nodeId, port, asked.flag("input", false), name);
        } else {
            for (const auto& cable : graph.editorConnections())
                if (cable.source == asked.id("source") && cable.destination == asked.id("destination")
                    && (asked.id("sourcePort") == 0 || cable.sourcePort == asked.id("sourcePort"))
                    && (asked.id("destinationPort") == 0 || cable.destinationPort == asked.id("destinationPort"))) {
                    (void) graph.editorSetCableLink(cable, name);
                    ++count;
                    break;
                }
        }
        if (count == 0)
            return fail("no cable there (get_track_graph lists them)");
        auto result = object();
        set(result, "cables", count);
        return done(result);
    }
    if (action == "port_default") {
        if (!asked.has("value") || !graph.editorSetPortDefault(nodeId, port, asked.number("value")))
            return fail("port_default needs nodeId, port (a value input) and value");
        return done(object(), true);
    }
    if (action == "add_socket") {
        // {kind audio|midi|value|transport, input, channels, title}: an input
        // or output of the graph itself.
        const auto input = asked.flag("input", true);
        const auto kind = asked.text("kind").trim().toLowerCase();
        const auto end = cydaw::base::Text(input ? "-input" : "-output");
        const auto key = kind == "midi" || kind == "value" || kind == "transport"
                             ? "graph-" + kind + end
                             : "graph-audio" + end + "-" + cydaw::base::Text(std::clamp(static_cast<int>(asked.number("channels", 2.0)), 1, 8));
        const GraphDocument::EditorGroup one(graph);
        const auto place = GraphEditor::boundaryPlace(graph, input);
        const auto id = graph.editorAddNode(key, { static_cast<float>(asked.number("x", place.x)), static_cast<float>(asked.number("y", place.y)) });
        if (id == 0)
            return fail("this graph takes no such input or output");
        if (asked.text("title").trim().isNotEmpty())
            graph.editorSetAlias(id, asked.text("title").trim());
        auto result = object();
        set(result, "nodeId", static_cast<std::int64_t>(id));
        return done(result, true);
    }
    if (action == "rename_socket" || action == "move_boundary" || action == "remove_socket") {
        const auto nodes = graph.editorNodes();
        const auto found = std::ranges::find_if(nodes, [nodeId](const auto& node) { return node.id == nodeId && node.boundary; });
        if (found == nodes.end())
            return fail("that card is not an input or output of the graph");
        if (action == "rename_socket")
            graph.editorSetAlias(nodeId, asked.text("title").trim());
        else if (action == "remove_socket")
            graph.editorRemoveBoundary(nodeId);
        else if (!graph.editorMoveBoundary(nodeId, static_cast<int>(asked.number("by", 1.0))))
            return fail("it cannot go further");
        return done(object(), true);
    }

    if (action == "undo" || action == "redo") {
        // The workshop's own (a track's graph: the undo command).
        if (!workshop)
            return fail("undo and redo here are the workshop's; the undo command takes back a track's graph");
        const auto moved = action == "undo" ? graph.editorUndo() : graph.editorRedo();
        auto result = object();
        set(result, "done", moved);
        return done(result, true);
    }

    // ---- Functions
    if (action == "functions") {
        cydaw::base::Array<Value> list;
        for (const auto& function : studio.functions())
            list.add(functionValue(function));
        auto result = object();
        set(result, "functions", list);
        set(result, "open", workshop ? studio.workshopFunction() : cydaw::base::Text());
        return done(result);
    }
    if (action == "function_create") {
        cydaw::base::Text error;
        const auto id = studio.createFunction(slot, asked.ids(), asked.text("name"), error);
        if (id == 0)
            return fail(error.isNotEmpty() ? error : "function_create needs nodeIds");
        auto result = object();
        set(result, "nodeId", static_cast<std::int64_t>(id));
        set(result, "key", graph.editorNodeTypeKey(id));
        if (error.isNotEmpty())
            set(result, "library", error);
        return done(result, true);
    }
    const auto named = [&]() -> cydaw::base::Text {
        const auto wanted = asked.text("key").trim();
        for (const auto& function : studio.functions())
            if (function.key == wanted || (wanted.isEmpty() && function.name.equalsIgnoreCase(asked.text("name").trim())))
                return function.key;
        return {};
    };
    if (action == "function_insert") {
        cydaw::base::Text error;
        const auto id = studio.insertFunction(slot, named(), { static_cast<float>(asked.number("x", 0.4)), static_cast<float>(asked.number("y", 0.4)) }, error);
        if (id == 0)
            return fail(error);
        auto result = object();
        set(result, "nodeId", static_cast<std::int64_t>(id));
        return done(result, true);
    }
    if (action == "function_own") {
        if (nodeId == 0 && workshop) {
            if (const auto own = studio.makeWorkshopFunctionOwn(); own.failed())
                return fail(own.getErrorMessage());
            return done(object(), true);
        }
        if (!GraphDocument::isFunctionKey(graph.editorNodeTypeKey(nodeId)))
            return fail("that card is not a function");
        auto result = object();
        set(result, "key", graph.editorMakeFunctionOwn(nodeId));
        return done(result, true);
    }
    if (action == "function_save" || action == "function_take" || action == "function_forget") {
        const auto key = named();
        const auto result = action == "function_save"   ? studio.saveFunction(key)
                            : action == "function_take" ? studio.takeLibraryFunction(key)
                                                        : studio.removeLibraryFunction(key);
        if (result.failed())
            return fail(result.getErrorMessage());
        return done(object(), action == "function_take");
    }
    if (action == "palette") {
        // {text, kind audio|midi|control, into}: the nodes in the order the
        // palette gives them.
        const auto query = GraphEditor::folded(asked.text("text").trim());
        const auto wanted = asked.text("kind").trim().toLowerCase();
        const auto kind = wanted == "audio" ? 0 : wanted == "midi" ? 1 : wanted == "control" ? 2 : -1;
        const auto into = asked.flag("into", true);
        const auto uses = GraphEditor::nodeUses(studio);
        std::vector<std::tuple<int, int, cydaw::base::Text>> ranked;
        for (const auto& type : graph.editorNodeTypes()) {
            const auto& kinds = into ? type.inputKinds : type.outputKinds;
            if (type.hidden || (kind >= 0 && std::ranges::find(kinds, kind) == kinds.end()))
                continue;
            const auto used = uses.find(type.key.toStdString());
            if (const auto score = GraphEditor::matchScore(type, query, used != uses.end() ? used->second : 0, kind, into); score > 0)
                ranked.push_back({ -score, type.title.length(), type.key });
        }
        std::ranges::stable_sort(ranked, [](const auto& a, const auto& b) {
            return std::pair(std::get<0>(a), std::get<1>(a)) < std::pair(std::get<0>(b), std::get<1>(b));
        });
        cydaw::base::Array<Value> keys;
        for (std::size_t at = 0; at < ranked.size() && at < 40; ++at)
            keys.add(std::get<2>(ranked[at]));
        auto result = object();
        set(result, "keys", keys);
        return done(result);
    }
    return std::nullopt;
}

} // namespace cydaw::v2::graph_remote
