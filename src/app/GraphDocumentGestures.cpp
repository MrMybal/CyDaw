#include "GraphDocument.h"
#include "GraphDocumentJson.h"

#include "Localization.h"

#include <cydaw/base/Thread.h>
#include <cydaw/engine/EffectCatalogue.h>
#include <cydaw/engine/Modulators.h>

#include <algorithm>
#include <limits>
#include <set>
#include <utility>

// What the hand does to a graph in one go, each of them one undo step and one
// change of the sound: a card put in the way of a cable, a cable's end taken
// elsewhere, cards taken out with what they joined still joined, copies.

namespace cydaw::app {
namespace graphJson {

cydaw::base::Value renumbered(const cydaw::base::Value &value, const Ids &ids) {
  if (value.isString()) {
    const auto text = value.toString();
    if (!text.startsWith("node."))
      return value;
    const auto number = text.fromFirstOccurrenceOf("node.", false, false)
                            .upToFirstOccurrenceOf(".", false, false);
    if (number.isEmpty() || !number.containsOnly("0123456789"))
      return value;
    const auto found =
        ids.find(static_cast<std::uint64_t>(number.getLargeIntValue()));
    if (found == ids.end())
      return value;
    return "node." +
           cydaw::base::Text(static_cast<std::int64_t>(found->second)) +
           text.substring(5 + number.length());
  }
  if (const auto *array = value.getArray()) {
    cydaw::base::Array<cydaw::base::Value> items;
    for (const auto &item : *array)
      items.add(renumbered(item, ids));
    return items;
  }
  if (const auto *object = value.getDynamicObject()) {
    auto copy = cydaw::base::Object::Ptr(new cydaw::base::Object());
    for (const auto &property : object->getProperties())
      copy->setProperty(property.name, renumbered(property.value, ids));
    return cydaw::base::Value(copy.get());
  }
  return value;
}

namespace {
void move(cydaw::base::Object &object, const double dx, const double dy,
          const double least, const double most) {
  object.setProperty(
      x, base::limit(least, most,
                     static_cast<double>(object.getProperty(x)) + dx));
  object.setProperty(
      y, base::limit(least, most,
                     static_cast<double>(object.getProperty(y)) + dy));
}
} // namespace

void addCards(const cydaw::base::Array<cydaw::base::Value> &savedNodes,
              const cydaw::base::Array<cydaw::base::Value> &savedLinks,
              const Ids &ids, const double dx, const double dy,
              const double least, const double most,
              cydaw::base::Array<cydaw::base::Value> &nodesOut,
              cydaw::base::Array<cydaw::base::Value> &linksOut) {
  namespace modulators = cydaw::engine::modulator;
  for (const auto &value : savedNodes) {
    const auto found = ids.find(idOf(value, id));
    if (found == ids.end())
      continue;
    auto copy = renumbered(deepCopy(value), ids);
    auto *object = copy.getDynamicObject();
    if (object == nullptr)
      continue;
    object->setProperty(id, static_cast<std::int64_t>(found->second));
    move(*object, dx, dy, least, most);
    // A modulator: the card it belongs to, by its new id.
    if (const auto *effect = cydaw::engine::effectForType(
            object->getProperty(type).toString().toStdString());
        effect != nullptr && effect->control)
      if (auto *bands = object->getProperty(parameters)
                            .getProperty("eqBands", {})
                            .getArray();
          bands != nullptr && bands->size() > modulators::ownerHighSlot) {
        const auto owner = modulators::ownerOf(
            static_cast<float>(
                static_cast<double>((*bands)[modulators::ownerLowSlot])),
            static_cast<float>(
                static_cast<double>((*bands)[modulators::ownerHighSlot])));
        if (const auto moved = ids.find(owner); moved != ids.end()) {
          bands->set(modulators::ownerLowSlot,
                     modulators::ownerLowOf(moved->second));
          bands->set(modulators::ownerHighSlot,
                     modulators::ownerHighOf(moved->second));
        }
      }
    nodesOut.add(copy);
  }
  for (const auto &value : savedLinks) {
    const auto from = ids.find(idOf(value, source));
    const auto to = ids.find(idOf(value, destination));
    if (from == ids.end() || to == ids.end())
      continue;
    auto copy = deepCopy(value);
    auto *object = copy.getDynamicObject();
    if (object == nullptr)
      continue;
    object->setProperty(source, static_cast<std::int64_t>(from->second));
    object->setProperty(destination, static_cast<std::int64_t>(to->second));
    if (auto *points = object->getProperty(routing).getArray())
      for (auto &point : *points)
        if (auto *at = point.getDynamicObject())
          move(*at, dx, dy, least, most);
    linksOut.add(copy);
  }
}

} // namespace graphJson

namespace {
constexpr auto leastCoordinate = -16.0f;
constexpr auto mostCoordinate = 17.0f;

base::Point<float> onCanvas(const base::Point<float> value) noexcept {
  const auto clamp = [](const float coordinate) {
    return std::isfinite(coordinate)
               ? base::limit(leastCoordinate, mostCoordinate, coordinate)
               : 0.5f;
  };
  return {clamp(value.x), clamp(value.y)};
}
cydaw::base::Text localText(const char *french, const char *english) {
  return Localization::instance().languageCode() == "fr"
             ? cydaw::base::Text::fromUTF8(french)
             : cydaw::base::Text(english);
}
cydaw::base::Text lockedText() {
  return localText("Ce graphe est verrouillé", "This graph is locked");
}
// What a description's cards are made of, renamed (a pasted device whose name
// already means another one here).
using Names = std::map<cydaw::base::Text, cydaw::base::Text>;
cydaw::base::Value renamedTypes(const cydaw::base::Value &value,
                                const Names &names) {
  if (const auto *array = value.getArray()) {
    cydaw::base::Array<cydaw::base::Value> items;
    for (const auto &item : *array)
      items.add(renamedTypes(item, names));
    return items;
  }
  if (const auto *object = value.getDynamicObject()) {
    auto copy = cydaw::base::Object::Ptr(new cydaw::base::Object());
    for (const auto &property : object->getProperties()) {
      if ((property.name == graphJson::type ||
           property.name == graphJson::key) &&
          property.value.isString())
        if (const auto found = names.find(property.value.toString());
            found != names.end()) {
          copy->setProperty(property.name, found->second);
          continue;
        }
      copy->setProperty(property.name, renamedTypes(property.value, names));
    }
    return cydaw::base::Value(copy.get());
  }
  return value;
}
} // namespace

// ---- What keeps a graph from being heard
// ---------------------------------------

GraphDocument::GraphProblem
GraphDocument::silentProblem(const std::uint64_t output) {
  return {GraphProblem::Kind::silent,
          localText("Rien n'arrive à la sortie : ce graphe est muet",
                    "Nothing reaches the output: this graph is silent"),
          output};
}
GraphDocument::GraphProblem
GraphDocument::instrumentProblem(const cydaw::base::Text &message) const {
  const auto cabled = [this](const std::uint64_t node,
                             const std::optional<std::uint64_t> port,
                             const bool input) {
    return std::ranges::any_of(connections_, [&](const Connection &cable) {
      return (input ? cable.destination : cable.source) == node &&
             (!port ||
              (input ? cable.destinationPort : cable.sourcePort) == *port);
    });
  };
  const auto named = [this](const Node &node) {
    for (const auto &card : editorNodes())
      if (card.id == node.id)
        return card.title;
    return displayTitle(node);
  };
  const auto socket = [](const cydaw::base::Text &key, const PortKind kind) {
    return key == "gate"              ? cydaw::base::Text("Gate")
           : key == "pitch"           ? localText("Hauteur", "Pitch")
           : key == "frequency"       ? localText("Fréquence", "Frequency")
           : kind == PortKind::midi   ? cydaw::base::Text("MIDI")
                                      : cydaw::base::Text("audio");
  };
  for (const auto &node : nodes_)
    if (node.typeKey == "master" && !cabled(node.id, std::nullopt, true))
      return silentProblem(node.id);
  for (const auto &node : nodes_) {
    // Alone, a card is not part of the instrument yet.
    if (isBoundaryNode(node) || (!cabled(node.id, std::nullopt, true) &&
                                 !cabled(node.id, std::nullopt, false)))
      continue;
    const auto has = [&node](const PortKind kind, const bool input) {
      return std::ranges::any_of(node.ports, [&](const auto &port) {
        return port.input == input && enginePortKind(port.type) == kind;
      });
    };
    // What makes a sound plays the note it is given.
    const auto generator =
        has(PortKind::audio, false) && !has(PortKind::audio, true);
    for (const auto &port : node.ports) {
      const auto kind = enginePortKind(port.type);
      const auto needed =
          kind == PortKind::audio  ? !port.key.startsWith("sidechain")
          : kind == PortKind::midi ? true
          : port.key == "gate"     ? true
                                   : generator && (port.key == "pitch" ||
                                                   port.key == "frequency");
      if (port.input && needed && !cabled(node.id, port.id, true))
        return {GraphProblem::Kind::broken,
                named(node) +
                    localText(" : rien n'arrive sur son entrée ",
                              ": nothing reaches its input ") +
                    socket(port.key, kind),
                node.id};
    }
  }
  for (const auto &node : nodes_)
    if (!isBoundaryNode(node) && cabled(node.id, std::nullopt, true) &&
        !cabled(node.id, std::nullopt, false) &&
        std::ranges::any_of(node.ports,
                            [](const auto &port) { return !port.input; }))
      return {GraphProblem::Kind::broken,
              named(node) +
                  localText(" : ne mène nulle part", ": leads nowhere"),
              node.id};
  return {GraphProblem::Kind::broken, message, 0};
}

// ---- One edit out of several
// ---------------------------------------------------

GraphDocument::EditorGroup::EditorGroup(GraphDocument &graph) : graph_(graph) {
  if (graph_.editorGroupDepth_ == 0) {
    // A knob turned just before keeps an undo step of its own.
    graph_.editorInvalidateParameterGesture();
    graph_.flushParameterNotification();
  }
  ++graph_.editorGroupDepth_;
  before_ = graph_.serialise();
  changedOutside_ = std::exchange(graph_.editorGroupChanged_, false);
}
GraphDocument::EditorGroup::~EditorGroup() {
  if (!open_)
    return;
  const auto changed =
      std::exchange(graph_.editorGroupChanged_, false) || changedOutside_;
  if (--graph_.editorGroupDepth_ > 0)
    graph_.editorGroupChanged_ = changed;
  else if (changed)
    graph_.notifyLayoutChanged("v2-group");
}
void GraphDocument::EditorGroup::abandon() {
  if (!open_)
    return;
  open_ = false;
  if (graph_.editorGroupChanged_) {
    const cydaw::base::ScopedValueSetter<bool> restoring(
        graph_.restoringHistory_, true);
    graph_.restore(before_);
  }
  // Only what this group did is taken back.
  graph_.editorGroupChanged_ = changedOutside_;
  if (--graph_.editorGroupDepth_ == 0)
    graph_.editorGroupChanged_ = false;
}

// ---- Cables
// --------------------------------------------------------------------

GraphDocument::Connection *
GraphDocument::findCable(const EditorConnection &cable) {
  const auto found =
      std::ranges::find_if(connections_, [&cable](const Connection &item) {
        return item.source == cable.source &&
               item.destination == cable.destination &&
               item.sourcePort == cable.sourcePort &&
               item.destinationPort == cable.destinationPort;
      });
  return found == connections_.end() ? nullptr : &*found;
}
cydaw::base::Text GraphDocument::editorConnectProblem(
    const std::uint64_t source, const std::uint64_t sourcePort,
    const std::uint64_t destination, const std::uint64_t destinationPort,
    const EditorConnection *without, bool *converted) {
  if (converted != nullptr)
    *converted = false;
  if (editingLocked_)
    return lockedText();
  if (source == destination || findNode(source) == nullptr ||
      findNode(destination) == nullptr)
    return localText("Ces deux prises ne se relient pas",
                     "These two sockets do not connect");
  // As editorConnect: what the input holds gives way.
  const auto held = connections_;
  std::erase_if(connections_, [&](const Connection &cable) {
    return (cable.destination == destination &&
            cable.destinationPort == destinationPort) ||
           (without != nullptr && cable.source == without->source &&
            cable.sourcePort == without->sourcePort &&
            cable.destination == without->destination &&
            cable.destinationPort == without->destinationPort);
  });
  const auto result =
      validateConnection(source, destination, sourcePort, destinationPort);
  connections_ = held;
  if (result)
    return {};
  if (result.error == cydaw::engine::GraphError::incompatiblePortKinds &&
      converterBetween(source, sourcePort, destination, destinationPort)
          .isNotEmpty()) {
    if (converted != nullptr)
      *converted = true;
    return {};
  }
  return connectionProblemText(result);
}
bool GraphDocument::editorCanSplice(const std::uint64_t node,
                                    const int kind) const {
  const auto *card = readNode(node);
  if (card == nullptr || isBoundaryNode(*card))
    return false;
  auto in = false;
  auto out = false;
  for (const auto &port : card->ports) {
    if (static_cast<int>(enginePortKind(port.type)) != kind)
      continue;
    // The first of each side: the way through a card.
    if (port.input ? in : out)
      continue;
    (port.input ? in : out) = true;
    if (std::ranges::any_of(connections_, [&](const Connection &cable) {
          return port.input ? cable.destination == node &&
                                  cable.destinationPort == port.id
                            : cable.source == node &&
                                  cable.sourcePort == port.id;
        }))
      return false;
  }
  return in && out;
}
void GraphDocument::driveAs(const CableEnds &ends, const std::uint8_t mode,
                            const float amount) {
  for (auto &cable : connections_)
    if (cable.source == ends.source && cable.sourcePort == ends.sourcePort &&
        cable.destination == ends.destination &&
        cable.destinationPort == ends.destinationPort &&
        cable.kind == PortKind::control &&
        controlCableTarget(cable).has_value()) {
      cable.mode = mode;
      cable.amount = amount;
      notifyLayoutChanged("v2-cable-drive");
      return;
    }
}
cydaw::base::Text GraphDocument::editorSplice(const std::uint64_t node,
                                              const EditorConnection &cable) {
  if (editingLocked_)
    return lockedText();
  if (findCable(cable) == nullptr || cable.source == node ||
      cable.destination == node || !editorCanSplice(node, cable.kind))
    return localText("Cette carte ne se met pas sur ce câble",
                     "This card does not go on that cable");
  std::uint64_t in{};
  std::uint64_t out{};
  for (const auto &port : readNode(node)->ports)
    if (static_cast<int>(enginePortKind(port.type)) == cable.kind) {
      if (port.input && in == 0)
        in = port.id;
      else if (!port.input && out == 0)
        out = port.id;
    }
  const auto *held = findCable(cable);
  const auto mode = held->mode;
  const auto amount = held->amount;
  EditorGroup group(*this);
  (void)editorDisconnect(cable.source, cable.sourcePort, cable.destination,
                         cable.destinationPort);
  auto error = editorConnect(cable.source, cable.sourcePort, node, in);
  if (error.isEmpty())
    error = editorConnect(node, out, cable.destination, cable.destinationPort);
  if (error.isNotEmpty()) {
    group.abandon();
    return error;
  }
  // A cable that moved a knob still does, by as much, from the card put on
  // its way.
  driveAs({node, out, cable.destination, cable.destinationPort}, mode, amount);
  return error;
}
std::uint64_t GraphDocument::editorInsertOnCable(
    const cydaw::base::Text &typeKey, const base::Point<float> position,
    const EditorConnection &cable, cydaw::base::Text &error) {
  if (editingLocked_) {
    error = lockedText();
    return 0;
  }
  EditorGroup group(*this);
  const auto id = editorAddNode(typeKey, position);
  if (id == 0) {
    error = localText("Carte inconnue", "Unknown card");
    group.abandon();
    return 0;
  }
  error = editorSplice(id, cable);
  if (error.isEmpty())
    return id;
  group.abandon();
  return 0;
}
cydaw::base::Text GraphDocument::editorMoveCable(
    const EditorConnection &cable, const std::uint64_t source,
    const std::uint64_t sourcePort, const std::uint64_t destination,
    const std::uint64_t destinationPort) {
  if (editingLocked_)
    return lockedText();
  const auto *held = findCable(cable);
  if (held == nullptr)
    return localText("Ce câble n'existe plus", "That cable is gone");
  EditorConnection moved = cable;
  moved.source = source;
  moved.sourcePort = sourcePort;
  moved.destination = destination;
  moved.destinationPort = destinationPort;
  if (moved.sameEnds(cable))
    return {};
  if (findCable(moved) != nullptr)
    return localText("Ces deux prises sont déjà reliées",
                     "These two sockets are already connected");
  const auto mode = held->mode;
  const auto amount = held->amount;
  auto points = held->routingPoints;
  const auto link = held->link;
  EditorGroup group(*this);
  (void)editorDisconnect(cable.source, cable.sourcePort, cable.destination,
                         cable.destinationPort);
  auto error = editorConnect(source, sourcePort, destination, destinationPort);
  if (error.isNotEmpty()) {
    group.abandon();
    return error;
  }
  // What it was led through and how it drove a knob go with it.
  if (auto *now = findCable(moved)) {
    now->routingPoints = std::move(points);
    now->link = link;
    if (now->kind == PortKind::control &&
        controlCableTarget(*now).has_value()) {
      now->mode = mode;
      now->amount = amount;
    }
  }
  return {};
}
int GraphDocument::editorMoveSocketCables(
    const std::uint64_t node, const std::uint64_t port, const bool input,
    const std::uint64_t toNode, const std::uint64_t toPort,
    cydaw::base::Text &error) {
  if (node == toNode && port == toPort)
    return 0;
  std::vector<EditorConnection> held;
  for (const auto &cable : editorConnections())
    if (input ? cable.destination == node && cable.destinationPort == port
              : cable.source == node && cable.sourcePort == port)
      held.push_back(cable);
  EditorGroup group(*this);
  for (const auto &cable : held) {
    error = input ? editorMoveCable(cable, cable.source, cable.sourcePort,
                                    toNode, toPort)
                  : editorMoveCable(cable, toNode, toPort, cable.destination,
                                    cable.destinationPort);
    if (error.isNotEmpty()) {
      group.abandon();
      return 0;
    }
  }
  return static_cast<int>(held.size());
}
int GraphDocument::editorCutSocketCables(const std::uint64_t node,
                                         const std::uint64_t port,
                                         const bool input) {
  if (editingLocked_)
    return 0;
  EditorGroup group(*this);
  auto count = 0;
  for (const auto &cable : editorConnections())
    if (input ? cable.destination == node && cable.destinationPort == port
              : cable.source == node && cable.sourcePort == port)
      count += editorDisconnect(cable.source, cable.sourcePort,
                                cable.destination, cable.destinationPort)
                   ? 1
                   : 0;
  return count;
}
bool GraphDocument::editorSetCablePoints(
    const EditorConnection &cable,
    const std::vector<base::Point<float>> &points, const bool commit) {
  auto *held = findCable(cable);
  if (held == nullptr || editingLocked_ || points.size() > 64)
    return false;
  held->routingPoints.clear();
  for (const auto point : points)
    held->routingPoints.push_back(onCanvas(point));
  ++editorPositionSerial_;
  if (commit)
    notifyLayoutChanged("v2-cable-points");
  return true;
}

// ---- Cards
// ---------------------------------------------------------------------

bool GraphDocument::editorRemoveKeepingCables(
    const std::vector<std::uint64_t> &ids) {
  if (editingLocked_)
    return false;
  std::set<std::uint64_t> going;
  for (const auto id : ids)
    if (const auto *node = readNode(id);
        node != nullptr && !isBoundaryNode(*node))
      going.insert(id);
  if (going.empty())
    return false;
  // Where the signal of that kind comes into a card that goes: from outside,
  // through as many of them as there are.
  const auto fed = [&](std::uint64_t node,
                       const PortKind kind) -> const Connection * {
    for (std::size_t hop = 0; hop <= going.size(); ++hop) {
      const auto *card = readNode(node);
      if (card == nullptr)
        return nullptr;
      const Connection *into{};
      for (const auto &port : card->ports) {
        if (!port.input || enginePortKind(port.type) != kind)
          continue;
        for (const auto &cable : connections_)
          if (cable.destination == node && cable.destinationPort == port.id)
            into = &cable;
        break;
      }
      if (into == nullptr || !going.contains(into->source))
        return into;
      node = into->source;
    }
    return nullptr;
  };
  struct Join {
    CableEnds ends;
    std::uint8_t mode;
    float amount;
  };
  std::vector<Join> joins;
  for (const auto &cable : connections_)
    if (going.contains(cable.source) && !going.contains(cable.destination))
      if (const auto *into = fed(cable.source, cable.kind))
        joins.push_back({{into->source, into->sourcePort, cable.destination,
                          cable.destinationPort},
                         cable.mode,
                         cable.amount});
  EditorGroup group(*this);
  if (!editorRemoveNodes({going.begin(), going.end()})) {
    group.abandon();
    return false;
  }
  for (const auto &join : joins)
    if (editorConnect(join.ends.source, join.ends.sourcePort,
                      join.ends.destination, join.ends.destinationPort)
            .isEmpty())
      driveAs(join.ends, join.mode, join.amount);
  return true;
}
bool GraphDocument::editorSetCommentColour(const std::uint64_t id,
                                           const base::Colour colour) {
  for (auto &comment : comments_)
    if (comment.id == id) {
      comment.colour = colour;
      notifyLayoutChanged("v2-comment");
      return true;
    }
  return false;
}
void GraphDocument::editorReadPositions(
    std::vector<EditorNode> &nodes, std::vector<EditorConnection> &connections,
    std::vector<EditorComment> &comments) const {
  // Read in the same order as they were copied; anything else is copied
  // again whole (editorSerial).
  if (nodes.size() == nodes_.size())
    for (std::size_t index = 0; index < nodes.size(); ++index)
      if (nodes[index].id == nodes_[index].id)
        nodes[index].position = nodes_[index].position;
  if (connections.size() == connections_.size())
    for (std::size_t index = 0; index < connections.size(); ++index)
      connections[index].points = connections_[index].routingPoints;
  if (comments.size() == comments_.size())
    for (std::size_t index = 0; index < comments.size(); ++index)
      if (comments[index].id == comments_[index].id) {
        comments[index].position = comments_[index].position;
        comments[index].size = comments_[index].size;
      }
}

// ---- Copies
// --------------------------------------------------------------------

cydaw::base::Value
GraphDocument::editorCopy(const std::vector<std::uint64_t> &ids,
                          const std::vector<std::uint64_t> &comments) const {
  using cydaw::base::Array;
  using cydaw::base::Value;
  // The cards, what the containers among them hold, and the modulators they
  // carry.
  std::set<std::uint64_t> chosen;
  std::vector<std::uint64_t> pending;
  for (const auto id : ids)
    if (const auto *node = readNode(id);
        node != nullptr && !isBoundaryNode(*node))
      pending.push_back(id);
  while (!pending.empty()) {
    const auto id = pending.back();
    pending.pop_back();
    if (!chosen.insert(id).second)
      continue;
    if (const auto container = editorContainer(id)) {
      if (container->end != 0)
        chosen.insert(container->end);
      if (container->blend != 0)
        chosen.insert(container->blend);
      for (const auto &cards : container->branches)
        pending.insert(pending.end(), cards.begin(), cards.end());
    }
  }
  for (const auto &node : nodes_)
    if (const auto owner = editorModulatorOwner(node.id);
        owner != 0 && chosen.contains(owner))
      chosen.insert(node.id);
  // The end of a container goes with its head only.
  std::erase_if(chosen, [this, &chosen](const std::uint64_t id) {
    const auto *node = readNode(id);
    if (node->typeKey != "container-end")
      return false;
    return std::ranges::none_of(nodes_, [&](const Node &head) {
      if (!chosen.contains(head.id) || !editorIsContainer(head.id))
        return false;
      const auto container = editorContainer(head.id);
      return container && (container->end == id || container->blend == id);
    });
  });
  if (chosen.empty() && comments.empty())
    return {};
  const auto whole = serialise();
  Array<Value> nodes;
  Array<Value> links;
  Array<Value> notes;
  std::set<cydaw::base::Text> types;
  if (const auto *values =
          whole.getProperty(graphJson::nodes, {}).getArray())
    for (const auto &value : *values)
      if (chosen.contains(graphJson::idOf(value, graphJson::id))) {
        nodes.add(value);
        types.insert(value.getProperty(graphJson::type, {}).toString());
      }
  if (const auto *values =
          whole.getProperty(graphJson::connections, {}).getArray())
    for (const auto &value : *values)
      if (chosen.contains(graphJson::idOf(value, graphJson::source)) &&
          chosen.contains(graphJson::idOf(value, graphJson::destination)))
        links.add(value);
  if (const auto *values =
          whole.getProperty(graphJson::comments, {}).getArray())
    for (const auto &value : *values)
      if (std::ranges::find(comments, graphJson::idOf(value, graphJson::id)) !=
          comments.end())
        notes.add(value);
  // The devices they are made of, and those inside these.
  Array<Value> modules;
  if (const auto *values =
          whole.getProperty(graphJson::modules, {}).getArray()) {
    std::set<cydaw::base::Text> taken;
    for (auto more = true; more;) {
      more = false;
      for (const auto &value : *values) {
        const auto name = value.getProperty(graphJson::key, {}).toString();
        if (!types.contains(name) || !taken.insert(name).second)
          continue;
        more = true;
        modules.add(value);
        if (const auto *children =
                value.getProperty(graphJson::nodes, {}).getArray())
          for (const auto &child : *children)
            types.insert(child.getProperty(graphJson::type, {}).toString());
      }
    }
  }
  auto copied = cydaw::base::Object::Ptr(new cydaw::base::Object());
  copied->setProperty("format", "CyDAW Cards");
  copied->setProperty(graphJson::nodes, nodes);
  copied->setProperty(graphJson::connections, links);
  copied->setProperty(graphJson::comments, notes);
  copied->setProperty(graphJson::modules, modules);
  // Its own: the graph goes on changing.
  return graphJson::deepCopy(Value(copied.get()));
}
std::vector<std::uint64_t>
GraphDocument::editorPaste(const cydaw::base::Value &copied,
                           const base::Point<float> at) {
  using cydaw::base::Array;
  using cydaw::base::Value;
  const auto *savedNodes =
      copied.getProperty(graphJson::nodes, {}).getArray();
  const auto *savedLinks =
      copied.getProperty(graphJson::connections, {}).getArray();
  const auto *savedNotes =
      copied.getProperty(graphJson::comments, {}).getArray();
  if (editingLocked_ || savedNodes == nullptr || savedLinks == nullptr ||
      copied.getProperty("format", {}).toString() != "CyDAW Cards" ||
      savedNodes->size() > 4'096)
    return {};
  // Its lists are made for this call; the cards in them are not written to.
  auto whole = serialise();
  auto *root = whole.getDynamicObject();
  if (root == nullptr)
    return {};
  auto *nodes = root->getProperty(graphJson::nodes).getArray();
  auto *links = root->getProperty(graphJson::connections).getArray();
  if (nodes == nullptr || links == nullptr)
    return {};
  // A device this graph does not have comes along; one it has under the same
  // name but made otherwise comes under a name of its own.
  Names names;
  Array<Value> coming;
  if (const auto *brought =
          copied.getProperty(graphJson::modules, {}).getArray()) {
    const auto *present = root->getProperty(graphJson::modules).getArray();
    for (const auto &module : *brought) {
      const auto name = module.getProperty(graphJson::key, {}).toString();
      const Value *same{};
      if (present != nullptr)
        for (const auto &candidate : *present)
          if (candidate.getProperty(graphJson::key, {}).toString() == name)
            same = &candidate;
      if (same != nullptr &&
          cydaw::base::JSON::toString(*same, true) ==
              cydaw::base::JSON::toString(module, true))
        continue;
      if (same != nullptr) {
        // A factory device is the same everywhere, whatever is written of it;
        // a function this graph has is used as it is here.
        if (static_cast<bool>(module.getProperty(graphJson::factory, false)) ||
            isFunctionKey(name))
          continue;
        names[name] = "inline-graph-" + base::Uuid()
                                            .toString()
                                            .removeCharacters("{}-")
                                            .toLowerCase();
      }
      coming.add(module);
    }
  }
  // Its middle.
  auto least = base::Point<double>(1.0e9, 1.0e9);
  auto most = base::Point<double>(-1.0e9, -1.0e9);
  const auto cover = [&least, &most](const Value &value, const bool sized) {
    const auto left =
        static_cast<double>(value.getProperty(graphJson::x, 0.0));
    const auto top = static_cast<double>(value.getProperty(graphJson::y, 0.0));
    least = {std::min(least.x, left), std::min(least.y, top)};
    most = {std::max(most.x, left + (sized ? static_cast<double>(
                                                 value.getProperty(
                                                     graphJson::width, 0.0))
                                           : 0.0)),
            std::max(most.y, top + (sized ? static_cast<double>(
                                                value.getProperty(
                                                    graphJson::height, 0.0))
                                          : 0.0))};
  };
  for (const auto &value : *savedNodes)
    cover(value, false);
  if (savedNotes != nullptr)
    for (const auto &value : *savedNotes)
      cover(value, true);
  if (least.x > most.x)
    return {};
  const auto dx = static_cast<double>(at.x) - (least.x + most.x) * 0.5;
  const auto dy = static_cast<double>(at.y) - (least.y + most.y) * 0.5;
  auto next = std::max<std::uint64_t>(
      nextNodeId_, graphJson::idOf(whole, graphJson::nextNodeId));
  graphJson::Ids ids;
  std::vector<std::uint64_t> added;
  for (const auto &value : *savedNodes)
    if (const auto id = graphJson::idOf(value, graphJson::id);
        id != 0 && !ids.contains(id)) {
      ids[id] = next;
      added.push_back(next++);
    }
  const auto cards =
      names.empty() ? Value(*savedNodes) : renamedTypes(Value(*savedNodes), names);
  graphJson::addCards(*cards.getArray(), *savedLinks, ids, dx, dy,
                      static_cast<double>(leastCoordinate),
                      static_cast<double>(mostCoordinate), *nodes, *links);
  root->setProperty(graphJson::nextNodeId, static_cast<std::int64_t>(next));
  if (!coming.isEmpty()) {
    auto modules = root->getProperty(graphJson::modules);
    if (modules.getArray() == nullptr)
      modules = Value(Array<Value>());
    for (const auto &module : coming)
      modules.getArray()->add(names.empty() ? graphJson::deepCopy(module)
                                            : renamedTypes(module, names));
    root->setProperty(graphJson::modules, modules);
  }
  if (savedNotes != nullptr && !savedNotes->isEmpty()) {
    auto notes = root->getProperty(graphJson::comments);
    if (notes.getArray() == nullptr)
      notes = Value(Array<Value>());
    auto nextNote = std::max<std::uint64_t>(
        nextCommentId_, graphJson::idOf(whole, graphJson::nextCommentId));
    for (const auto &value : *savedNotes) {
      auto note = graphJson::deepCopy(value);
      if (auto *object = note.getDynamicObject()) {
        object->setProperty(graphJson::id,
                            static_cast<std::int64_t>(nextNote++));
        object->setProperty(
            graphJson::x,
            static_cast<double>(object->getProperty(graphJson::x)) + dx);
        object->setProperty(
            graphJson::y,
            static_cast<double>(object->getProperty(graphJson::y)) + dy);
        notes.getArray()->add(note);
      }
    }
    root->setProperty(graphJson::comments, notes);
    root->setProperty(graphJson::nextCommentId,
                      static_cast<std::int64_t>(nextNote));
  }
  if (!editorApplyState(whole))
    return {};
  std::erase_if(added, [this](const std::uint64_t id) {
    return readNode(id) == nullptr;
  });
  return added;
}

} // namespace cydaw::app
