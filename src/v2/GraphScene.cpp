#include "GraphScene.h"

#include "Widgets.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_set>
#include <utility>

namespace cydaw::v2 {

namespace {

// What a card shows is worked out from its settings: the same ones, the same
// content.
bool sameContent(const GraphScene::EditorNode& a, const GraphScene::EditorNode& b)
{
    return a.typeKey == b.typeKey && a.collapsed == b.collapsed && a.boundary == b.boundary
           && std::ranges::equal(a.parameters, b.parameters, [](const auto& x, const auto& y) {
                  return x.value == y.value && x.minimum == y.minimum && x.maximum == y.maximum && x.binding == y.binding
                         && x.label == y.label;
              });
}

// A module's sockets are named after their ids ("input-37001"): the kind of
// signal says more. A value input takes the name of the knob it drives.
cydaw::base::Text portLabel(const GraphScene::EditorPort& port, const GraphScene::EditorNode& node)
{
    const auto name = port.name.trim();
    const auto lower = name.toLowerCase();
    if ((port.kind == 0 && (lower == "audio-in" || lower == "audio-out" || lower == "audio")) || lower == "input" || lower == "output"
        || lower == "mapped" || lower == "result" || lower == "out")
        return port.input ? ui::Ls("Entrée", "In") : ui::Ls("Sortie", "Out");
    if (port.kind == 2 && port.input) {
        for (const auto& parameter : node.parameters)
            if (parameter.binding.endsWith("." + port.key))
                return parameter.label;
        if (port.key == "gain")
            for (const auto& parameter : node.parameters)
                if (parameter.binding.endsWith("gain.db"))
                    return parameter.label;
        if (port.key == "drive")
            for (const auto& parameter : node.parameters)
                if (parameter.binding.endsWith("drive.db"))
                    return parameter.label;
    }
    static const char* known[][3] = {
        { "gate", "Gate", "Gate" },           { "pitch", "Hauteur", "Pitch" },        { "velocity", "Vélocité", "Velocity" },
        { "envelope", "Enveloppe", "Envelope" }, { "reset", "Remise à zéro", "Reset" }, { "value", "Valeur", "Value" },
        { "sidechain", "Sidechain", "Sidechain" }, { "sidechain-in", "Sidechain", "Sidechain" },
        { "reduction", "Réduction", "Reduction" }, { "midi", "MIDI", "MIDI" },
        { "trigger", "Déclencheur", "Trigger" },  { "sum", "Somme", "Sum" },             { "level", "Niveau", "Level" },
    };
    for (const auto& entry : known)
        if (name == entry[0])
            return cydaw::base::Text::fromUTF8(ui::french() ? entry[1] : entry[2]);
    const auto generated = (name.startsWith("input-") || name.startsWith("output-"))
                           && name.fromFirstOccurrenceOf("-", false, false).containsOnly("0123456789");
    if (!generated && name.isNotEmpty())
        return name;
    switch (port.kind) {
        case 0: return port.channels == 2 ? "Audio" : "Audio " + cydaw::base::Text(port.channels);
        case 1: return "MIDI";
        case 2: return ui::Ls("Contrôle", "Control");
        default: return "Transport";
    }
}

struct End {
    std::uint64_t node {};
    std::uint64_t port {};
    bool input {};
    bool operator==(const End&) const = default;
};
struct EndHash {
    std::size_t operator()(const End& end) const noexcept
    {
        return std::hash<std::uint64_t> {}(end.node * 0x9E3779B97F4A7C15ull + end.port * 2u + (end.input ? 1u : 0u));
    }
};

float length(const ImVec2 v) { return std::sqrt(v.x * v.x + v.y * v.y); }

} // namespace

void GraphScene::read(const GraphSlot& slot, const bool everySocket)
{
    const auto& graph = slot.graph();
    const auto stale = std::exchange(stale_, 0);
    const auto same = stale == 0 && slot_ == &slot && revision_ == slot.revision() && serial_ == graph.editorSerial()
                      && language_ == ui::languageRevision();
    if (!same) {
        ++reads_;
        const auto sameGraph = slot_ == &slot && language_ == ui::languageRevision();
        slot_ = &slot;
        revision_ = slot.revision();
        serial_ = graph.editorSerial();
        positions_ = graph.editorPositionSerial();
        language_ = ui::languageRevision();
        auto before = std::move(nodes_);
        auto contents = std::move(contents_);
        const auto places = std::move(index_);
        nodes_ = graph.editorNodes();
        cables_ = graph.editorConnections();
        comments_ = graph.editorComments();
        contents_.clear();
        contents_.reserve(nodes_.size());
        index_.clear();
        index_.reserve(nodes_.size());
        for (std::size_t at = 0; at < nodes_.size(); ++at) {
            const auto& node = nodes_[at];
            index_.emplace(node.id, at);
            const auto was = places.find(node.id);
            if (sameGraph && node.id != stale && was != places.end() && sameContent(before[was->second], node))
                contents_.push_back(std::move(contents[was->second]));
            else
                contents_.push_back(graph_layout::content(node));
        }
        measure(everySocket);
        return;
    }
    if (positions_ != graph.editorPositionSerial()) {
        positions_ = graph.editorPositionSerial();
        graph.editorReadPositions(nodes_, cables_, comments_);
    }
    if (everySocket != everySocket_)
        measure(everySocket);
}

void GraphScene::measure(const bool everySocket)
{
    everySocket_ = everySocket;
    std::unordered_set<End, EndHash> cabled;
    cabled.reserve(cables_.size() * 2);
    for (const auto& cable : cables_) {
        cabled.insert({ cable.destination, cable.destinationPort, true });
        cabled.insert({ cable.source, cable.sourcePort, false });
    }
    cards_.assign(nodes_.size(), {});
    for (std::size_t at = 0; at < nodes_.size(); ++at) {
        auto& card = cards_[at];
        const auto& node = nodes_[at];
        card.node = &node;
        card.content = &contents_[at];
        for (const auto& port : node.ports) {
            // Value inputs nothing feeds stay out of the way, except while a
            // control cable looks for somewhere to land.
            const auto fed = cabled.contains({ node.id, port.id, port.input });
            if (!fed && port.exposure != 1 && (port.exposure == 0 || (port.input && port.kind == 2 && !everySocket)))
                continue;
            (port.input ? card.inputs : card.outputs).push_back({ &port, {}, portLabel(port, node).toStdString(), fed });
        }
        card.rows = static_cast<int>(std::max(card.inputs.size(), card.outputs.size()));
        card.size = { graph_layout::width(node, *card.content), graph_layout::height(node, *card.content, card.rows) };
    }
    wires_.clear();
    wires_.reserve(cables_.size());
    for (const auto& cable : cables_) {
        const auto from = index_.find(cable.source);
        const auto to = index_.find(cable.destination);
        if (from == index_.end() || to == index_.end())
            continue;
        const auto& outputs = cards_[from->second].outputs;
        const auto& inputs = cards_[to->second].inputs;
        const auto output = std::ranges::find_if(outputs, [&cable](const auto& socket) { return socket.port->id == cable.sourcePort; });
        const auto input = std::ranges::find_if(inputs, [&cable](const auto& socket) { return socket.port->id == cable.destinationPort; });
        if (output == outputs.end() || input == inputs.end())
            continue;
        Wire wire;
        wire.cable = &cable;
        wire.from = from->second;
        wire.to = to->second;
        wire.output = static_cast<std::size_t>(output - outputs.begin());
        wire.input = static_cast<std::size_t>(input - inputs.begin());
        wires_.push_back(std::move(wire));
    }
}

GraphScene::Curve GraphScene::curve(const ImVec2 from, const ImVec2 to, const float scale)
{
    const auto dx = std::max(50.0f * scale, std::abs(to.x - from.x) * 0.5f);
    return { from, { from.x + dx, from.y }, { to.x - dx, to.y }, to };
}

void GraphScene::place(const View& view)
{
    using namespace graph_layout;
    const auto s = view.scale;
    scale_ = s;
    constexpr auto margin = 40.0f;
    const auto shown = [&view](const ImVec2 min, const ImVec2 max) {
        return max.x >= view.canvasMin.x - margin && min.x <= view.canvasMax.x + margin && max.y >= view.canvasMin.y - margin
               && min.y <= view.canvasMax.y + margin;
    };
    for (auto& card : cards_) {
        const auto& position = card.node->position;
        card.min = view.screen({ position.x * worldX, position.y * worldY });
        card.max = { card.min.x + card.size.x * s, card.min.y + card.size.y * s };
        card.headerHeight = header * s;
        card.bodyTop = card.min.y + (header + (card.rows > 0 ? static_cast<float>(card.rows) * portRow + 8.0f : 0.0f)) * s;
        card.visible = shown(card.min, card.max);
        const auto line = [&](std::vector<Socket>& sockets, const float x) {
            for (std::size_t row = 0; row < sockets.size(); ++row)
                sockets[row].centre = { x, card.node->collapsed
                                               ? card.min.y + card.headerHeight * 0.5f + static_cast<float>(row) * 3.0f * s
                                               : card.min.y + (header + 4.0f + (static_cast<float>(row) + 0.5f) * portRow) * s };
        };
        line(card.inputs, card.min.x);
        line(card.outputs, card.max.x);
    }
    for (auto& wire : wires_) {
        wire.path.clear();
        wire.path.push_back(cards_[wire.from].outputs[wire.output].centre);
        for (const auto& point : wire.cable->points)
            wire.path.push_back(view.screen({ point.x * worldX, point.y * worldY }));
        wire.path.push_back(cards_[wire.to].inputs[wire.input].centre);
        wire.curves.clear();
        const auto last = wire.path.size() - 1;
        if (last == 1) {
            wire.curves.push_back(curve(wire.path[0], wire.path[1], s));
        } else {
            // Led through points: out of its socket and into the other one
            // level, through each point along the way from the one before to
            // the one after.
            const auto along = [&wire, last](const std::size_t at) {
                if (at == 0 || at == last)
                    return ImVec2(1.0f, 0.0f);
                const ImVec2 way(wire.path[at + 1].x - wire.path[at - 1].x, wire.path[at + 1].y - wire.path[at - 1].y);
                const auto size = std::max(1.0e-3f, length(way));
                return ImVec2(way.x / size, way.y / size);
            };
            for (std::size_t at = 0; at < last; ++at) {
                const auto a = wire.path[at];
                const auto b = wire.path[at + 1];
                const auto reach = length({ b.x - a.x, b.y - a.y }) * 0.36f;
                const auto out = along(at);
                const auto in = along(at + 1);
                wire.curves.push_back({ a, { a.x + out.x * reach, a.y + out.y * reach }, { b.x - in.x * reach, b.y - in.y * reach }, b });
            }
        }
        // A curve stays inside its four points.
        wire.boxMin = wire.boxMax = wire.path.front();
        for (const auto& part : wire.curves)
            for (const auto point : { part.a, part.c1, part.c2, part.b }) {
                wire.boxMin = { std::min(wire.boxMin.x, point.x), std::min(wire.boxMin.y, point.y) };
                wire.boxMax = { std::max(wire.boxMax.x, point.x), std::max(wire.boxMax.y, point.y) };
            }
        wire.visible = shown(wire.boxMin, wire.boxMax);
    }
}

ImVec2 GraphScene::Wire::at(const float t) const
{
    if (curves.empty())
        return {};
    const auto whole = std::clamp(t, 0.0f, 1.0f) * static_cast<float>(curves.size());
    const auto part = std::min(curves.size() - 1, static_cast<std::size_t>(whole));
    const auto& on = curves[part];
    return ImBezierCubicCalc(on.a, on.c1, on.c2, on.b, whole - static_cast<float>(part));
}

const GraphScene::Card* GraphScene::card(const std::uint64_t id) const
{
    const auto found = index_.find(id);
    return found != index_.end() && found->second < cards_.size() ? &cards_[found->second] : nullptr;
}

float GraphScene::distance(const Wire& wire, const ImVec2 point, const float reach)
{
    if (point.x < wire.boxMin.x - reach || point.x > wire.boxMax.x + reach || point.y < wire.boxMin.y - reach || point.y > wire.boxMax.y + reach)
        return reach;
    auto best = reach;
    for (const auto& part : wire.curves) {
        const auto closest = ImBezierCubicClosestPointCasteljau(part.a, part.c1, part.c2, part.b, point,
                                                                 ImGui::GetStyle().CurveTessellationMaxError);
        best = std::min(best, length({ closest.x - point.x, closest.y - point.y }));
    }
    return best;
}

const GraphScene::Wire* GraphScene::wireAt(const ImVec2 point, const float reach) const
{
    const Wire* found = nullptr;
    auto best = reach;
    for (const auto& wire : wires_) {
        if (!wire.visible)
            continue;
        if (const auto away = distance(wire, point, best); away < best) {
            best = away;
            found = &wire;
        }
    }
    return found;
}

std::vector<std::pair<std::uint64_t, cydaw::base::Point<float>>> GraphScene::aligned(const std::vector<std::uint64_t>& ids,
                                                                                  const Align how) const
{
    const auto worldOf = [](const EditorNode& node) {
        return ImVec2(node.position.x * graph_layout::worldX, node.position.y * graph_layout::worldY);
    };
    std::vector<const Card*> picked;
    std::map<std::uint64_t, ImVec2> places;
    auto low = ImVec2(1.0e9f, 1.0e9f);
    auto high = ImVec2(-1.0e9f, -1.0e9f);
    auto filled = ImVec2(0.0f, 0.0f);
    for (const auto id : ids) {
        const auto* found = card(id);
        if (found == nullptr || places.contains(id))
            continue;
        const auto at = worldOf(*found->node);
        picked.push_back(found);
        places[id] = at;
        low = ImVec2(std::min(low.x, at.x), std::min(low.y, at.y));
        high = ImVec2(std::max(high.x, at.x + found->size.x), std::max(high.y, at.y + found->size.y));
        filled = ImVec2(filled.x + found->size.x, filled.y + found->size.y);
    }
    if (picked.empty() || (picked.size() < 2 && how != Align::level))
        return {};
    const auto across = how != Align::spreadDown;
    std::ranges::stable_sort(picked, [&places, across](const Card* a, const Card* b) {
        const auto first = places[a->node->id];
        const auto second = places[b->node->id];
        return across ? first.x < second.x : first.y < second.y;
    });
    // Spread evenly, the first and the last where they are; never one over
    // the other.
    const auto count = static_cast<float>(picked.size() - 1);
    const auto gap = ImVec2(count > 0.0f ? std::max(24.0f, (high.x - low.x - filled.x) / count) : 0.0f,
                            count > 0.0f ? std::max(24.0f, (high.y - low.y - filled.y) / count) : 0.0f);
    auto next = low;
    for (const auto* one : picked) {
        auto& at = places[one->node->id];
        switch (how) {
            case Align::left: at.x = low.x; break;
            case Align::right: at.x = high.x - one->size.x; break;
            case Align::top: at.y = low.y; break;
            case Align::bottom: at.y = high.y - one->size.y; break;
            case Align::column: at.x = (low.x + high.x - one->size.x) * 0.5f; break;
            case Align::row: at.y = (low.y + high.y - one->size.y) * 0.5f; break;
            case Align::spreadAcross:
                at.x = next.x;
                next.x += one->size.x + gap.x;
                break;
            case Align::spreadDown:
                at.y = next.y;
                next.y += one->size.y + gap.y;
                break;
            case Align::level: {
                const Wire* into = nullptr;
                for (const auto& wire : wires_)
                    if (wire.cable->destination == one->node->id && (picked.size() == 1 || places.contains(wire.cable->source))
                        && (into == nullptr || wire.input < into->input))
                        into = &wire;
                if (into == nullptr)
                    break;
                const auto& from = cards_[into->from];
                const auto source = places.contains(from.node->id) ? places[from.node->id] : worldOf(*from.node);
                at.y = source.y + (from.outputs[into->output].centre.y - from.min.y) / scale_
                       - (one->inputs[into->input].centre.y - one->min.y) / scale_;
                break;
            }
        }
    }
    std::vector<std::pair<std::uint64_t, cydaw::base::Point<float>>> positions;
    positions.reserve(places.size());
    for (const auto& [id, at] : places)
        positions.push_back({ id, { at.x / graph_layout::worldX, at.y / graph_layout::worldY } });
    return positions;
}

std::size_t GraphScene::segmentAt(const Wire& wire, const ImVec2 point)
{
    auto best = 1.0e9f;
    std::size_t found {};
    for (std::size_t at = 0; at < wire.curves.size(); ++at) {
        const auto& part = wire.curves[at];
        const auto closest = ImBezierCubicClosestPointCasteljau(part.a, part.c1, part.c2, part.b, point,
                                                                 ImGui::GetStyle().CurveTessellationMaxError);
        const auto away = length({ closest.x - point.x, closest.y - point.y });
        if (away < best) {
            best = away;
            found = at;
        }
    }
    return found;
}

} // namespace cydaw::v2
