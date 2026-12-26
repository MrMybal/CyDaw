#include "GraphDocument.h"
#include "GraphDocumentJson.h"

#include "Localization.h"

#include <cydaw/base/Utilities.h>
#include <cydaw/engine/MidiEffects.h>
#include <cydaw/engine/NativeDspGraph.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

// Functions: cards kept under one name, used wherever they are wanted, every
// use of a graph being the same cards. Also what a graph says of itself to be
// read: the sockets kept in view, the cables told by a name, the value an
// input takes with nothing in it, the order of a graph's own sockets, and
// where in the engine a socket's signal is.

namespace cydaw::app {
namespace {
constexpr auto functionPrefix = "function-";
constexpr auto functionFormat = "CyDAW Function";

cydaw::base::Text localText(const char *french, const char *english) {
  return Localization::instance().languageCode() == "fr"
             ? cydaw::base::Text::fromUTF8(french)
             : cydaw::base::Text(english);
}
cydaw::base::Text newKey(const char *prefix) {
  return cydaw::base::Text(prefix) +
         base::Uuid().toString().removeCharacters("{}-").toLowerCase();
}
std::uint64_t hashOf(const std::string_view text,
                     std::uint64_t hash = 14695981039346656037ull) {
  for (const auto letter : text) {
    hash ^= static_cast<unsigned char>(letter);
    hash *= 1099511628211ull;
  }
  return hash;
}

// A description without what does not change what it is: where its cards are,
// which of them are folded, what is watched.
cydaw::base::Value essence(const cydaw::base::Value &value) {
  static const std::set<std::string> looks = {
      "x",          "y",          "collapsed",    "routing",
      "link",       "title",      "comments",     "probes",
      "source",     "programs",   "version",      "author",
      "nextControlId"};
  if (const auto *array = value.getArray()) {
    cydaw::base::Array<cydaw::base::Value> items;
    for (const auto &item : *array)
      items.add(essence(item));
    return items;
  }
  if (const auto *object = value.getDynamicObject()) {
    auto copy = cydaw::base::Object::Ptr(new cydaw::base::Object());
    // A cable's source is one of its two ends, a class's its own copy.
    const auto cable = object->hasProperty(graphJson::destination);
    // A socket's name is in the language it was made in.
    const auto socket = object->hasProperty("exposure");
    for (const auto &property : object->getProperties()) {
      const auto name = property.name.toString().toStdString();
      if ((looks.contains(name) && !(cable && name == "source")) ||
          (socket && name == "name"))
        continue;
      copy->setProperty(property.name, essence(property.value));
    }
    return cydaw::base::Value(copy.get());
  }
  return value;
}
} // namespace

// ---- Functions
// -----------------------------------------------------------------

bool GraphDocument::isFunctionKey(const cydaw::base::Text &key) {
  return key.startsWith(functionPrefix);
}

GraphDocument::ModuleNode GraphDocument::moduleNodeOf(const Node &node) {
  ModuleNode child{node.id,
                   node.typeKey,
                   node.title,
                   node.position,
                   node.parameters,
                   node.inputChannels,
                   node.outputChannels,
                   node.alias,
                   node.description};
  child.interfaceState = node.interfaceState;
  child.interfaceLayoutOverridden = node.interfaceLayoutOverridden;
  child.ports = node.ports;
  child.collapsed = node.collapsed;
  child.wavetableShape = node.wavetableShape;
  child.wavetableBank = node.wavetableBank;
  child.soundModel = node.soundModel;
  child.soundModelJson = node.soundModelJson;
  child.samplerMap = node.samplerMap;
  child.samplerJson = node.samplerJson;
  child.prismTables = node.prismTables;
  child.prismTablesJson = node.prismTablesJson;
  child.impulse = node.impulse;
  child.impulseJson = node.impulseJson;
  child.bypassed = node.bypassed;
  child.instrumentJson = node.instrumentJson;
  child.branchNames = node.branchNames;
  return child;
}

bool GraphDocument::plays() const {
  const auto exported = runtimeGraphExport();
  return exported.compilationResult.wasOk() &&
         exported.problem.kind != GraphProblem::Kind::broken;
}

std::uint64_t GraphDocument::moduleFromCards(
    const std::vector<std::uint64_t> &ids, const cydaw::base::Text &name,
    const bool function, cydaw::base::Text &error) {
  if (editingLocked_) {
    error = localText("Ce graphe est verrouillé", "This graph is locked");
    return 0;
  }
  // The cards, what the containers among them hold, the modulators they
  // carry.
  std::set<NodeId> chosen;
  std::vector<NodeId> pending;
  for (const auto id : ids)
    if (const auto *node = readNode(id);
        node != nullptr && !isBoundaryNode(*node) &&
        node->typeKey != "audio-clips")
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
  if (chosen.empty()) {
    error = localText("Choisissez les cartes à réunir",
                      "Pick the cards to put together");
    return 0;
  }

  // What crosses its edge: an input for each signal that comes in, an output
  // for each one that goes out, however many cables it takes.
  struct Edge {
    NodeId node{}; // where the signal comes from
    cydaw::graph::PortId port{};
    PortKind kind{PortKind::audio};
    std::uint8_t channels{};
    int mode{};
    float amount{};
    cydaw::base::Text name;
    float top{1.0e9f};
    std::vector<Connection> cables;
    NodeId boundary{};
  };
  std::vector<Edge> inputs;
  std::vector<Edge> outputs;
  const auto socket = [this](const NodeId node,
                             const cydaw::graph::PortId port) -> const NodePort * {
    const auto *card = readNode(node);
    return card != nullptr ? findPort(*card, port) : nullptr;
  };
  for (const auto &cable : connections_) {
    const auto fromInside = chosen.contains(cable.source);
    if (fromInside == chosen.contains(cable.destination))
      continue;
    auto &edges = fromInside ? outputs : inputs;
    // A cable onto a knob keeps how it moves it, on the use's own cable: one
    // signal moving two knobs by two depths comes in twice.
    const auto mode = fromInside ? 0 : static_cast<int>(cable.mode);
    const auto amount = mode != 0 ? cable.amount : 0.0f;
    auto edge = std::ranges::find_if(edges, [&](const Edge &item) {
      return item.node == cable.source && item.port == cable.sourcePort &&
             item.mode == mode && item.amount == amount;
    });
    if (edge == edges.end()) {
      edges.push_back({cable.source, cable.sourcePort, cable.kind});
      edge = std::prev(edges.end());
      edge->mode = mode;
      edge->amount = amount;
      const auto *inner = fromInside ? socket(cable.source, cable.sourcePort)
                                     : socket(cable.destination,
                                              cable.destinationPort);
      if (cable.kind == PortKind::control && inner != nullptr)
        edge->name = inner->name.isNotEmpty() ? inner->name : inner->key;
    }
    edge->channels = std::max(
        edge->channels,
        fromInside ? audioOutputChannels(*readNode(cable.source))
                   : audioInputChannels(*readNode(cable.destination)));
    const auto *near = readNode(fromInside ? cable.source : cable.destination);
    edge->top = std::min(edge->top, near->position.y);
    edge->cables.push_back(cable);
  }
  // Sound first, then notes, then values, from the top down: the way in and
  // out of a chain is its first audio sockets.
  const auto ordered = [](std::vector<Edge> &edges, const bool in) {
    std::ranges::stable_sort(edges, [](const Edge &a, const Edge &b) {
      return a.kind != b.kind ? a.kind < b.kind : a.top < b.top;
    });
    std::map<cydaw::base::Text, int> taken;
    for (auto &edge : edges) {
      if (edge.kind != PortKind::control || edge.name.isEmpty())
        edge.name = edge.kind == PortKind::audio ? (in ? "In" : "Out")
                    : edge.kind == PortKind::midi
                        ? (in ? "MIDI In" : "MIDI Out")
                    : edge.kind == PortKind::transport ? "Transport"
                                                       : "Value";
      if (const auto count = ++taken[edge.name]; count > 1)
        edge.name += " " + cydaw::base::Text(count);
    }
  };
  ordered(inputs, true);
  ordered(outputs, false);

  EditorGroup group(*this);
  const auto played = plays();
  SavedModule module;
  module.key = newKey(function ? functionPrefix : "inline-graph-");
  module.inlineModule = !function;
  module.name = name.trim().substring(0, 128);
  if (module.name.isEmpty())
    module.name = (function ? localText("Fonction ", "Function ")
                            : localText("Périphérique ", "Device ")) +
                  cydaw::base::Text(nextModuleIndex_);
  ++nextModuleIndex_;
  module.author = graphAuthor_;

  base::Point<float> least{1.0e9f, 1.0e9f};
  base::Point<float> most{-1.0e9f, -1.0e9f};
  base::Point<float> sum;
  NodeId highest{};
  for (const auto id : chosen) {
    const auto *node = readNode(id);
    module.nodes.push_back(moduleNodeOf(*node));
    least = {std::min(least.x, node->position.x),
             std::min(least.y, node->position.y)};
    most = {std::max(most.x, node->position.x),
            std::max(most.y, node->position.y)};
    sum += node->position;
    highest = std::max(highest, id);
  }
  // Inside, the cards begin where a graph does, room left for the inputs.
  const base::Point<float> shift{0.24f - least.x, 0.12f - least.y};
  for (auto &child : module.nodes)
    child.position += shift;
  for (const auto &cable : connections_)
    if (chosen.contains(cable.source) && chosen.contains(cable.destination)) {
      module.connections.push_back(cable);
      for (auto &point : module.connections.back().routingPoints)
        point += shift;
    }
  const auto boundaries = [&](std::vector<Edge> &edges, const bool input,
                              const float left) {
    auto free = 0.0f;
    for (auto &edge : edges) {
      const auto key =
          edge.kind == PortKind::audio
              ? graphAudioBoundaryKey(input, edge.channels != 0 ? edge.channels
                                                                : 2)
          : edge.kind == PortKind::midi
              ? cydaw::base::Text(input ? "graph-midi-input"
                                        : "graph-midi-output")
          : edge.kind == PortKind::transport
              ? cydaw::base::Text(input ? "graph-transport-input"
                                        : "graph-transport-output")
              : cydaw::base::Text(input ? "graph-value-input"
                                        : "graph-value-output");
      const auto *type = findType(key);
      if (type == nullptr)
        return false;
      edge.boundary = ++highest;
      const auto top = std::max(free, edge.top + shift.y);
      free = top + 0.13f;
      ModuleNode child{edge.boundary,
                       key,
                       type->title,
                       {left, top},
                       defaultParametersForType(key),
                       type->inputChannels,
                       type->outputChannels,
                       edge.name};
      child.ports = type->ports;
      const auto outer =
          !child.ports.empty() ? child.ports.front().id : cydaw::graph::PortId{};
      module.nodes.push_back(std::move(child));
      std::set<std::pair<NodeId, cydaw::graph::PortId>> reached;
      for (const auto &cable : edge.cables) {
        const auto end =
            input ? std::pair{cable.destination, cable.destinationPort}
                  : std::pair{cable.source, cable.sourcePort};
        if (!reached.insert(end).second)
          continue;
        if (input)
          module.connections.push_back({edge.boundary, end.first, edge.kind,
                                        cable.audioChannels, outer,
                                        end.second});
        else
          module.connections.push_back({end.first, edge.boundary, edge.kind,
                                        cable.audioChannels, end.second,
                                        outer});
      }
    }
    return true;
  };
  if (!boundaries(inputs, true, 0.04f) ||
      !boundaries(outputs, false, most.x + shift.x + 0.26f)) {
    error = localText("Ces cartes n'ont pas pu être réunies",
                      "These cards could not be put together");
    group.abandon();
    return 0;
  }
  inferModulePorts(module);
  module.role = cydaw::graph::GraphRole::generic;
  module.role = inferModuleRole(module);
  module.interfaceState = createDefaultModuleInterface(module);
  const auto key = module.key;
  savedModules_.push_back(std::move(module));
  registerModuleType(savedModules_.back());
  const auto *type = findType(key);
  if (type == nullptr) {
    error = localText("Ces cartes n'ont pas pu être réunies",
                      "These cards could not be put together");
    group.abandon();
    return 0;
  }

  // Its card in their place, wired as they were.
  const auto centre = sum / static_cast<float>(chosen.size());
  std::erase_if(connections_, [&chosen](const Connection &cable) {
    return chosen.contains(cable.source) || chosen.contains(cable.destination);
  });
  std::erase_if(nodes_,
                [&chosen](const Node &node) { return chosen.contains(node.id); });
  for (const auto id : chosen)
    selectedNodes_.erase(id);
  addNodeFromType(*type, centre);
  const auto instance = nodes_.back().id;
  auto wired = true;
  const auto join = [&](const NodeId source, const cydaw::graph::PortId from,
                        const NodeId destination, const cydaw::graph::PortId to,
                        const Connection &was) {
    if (!connectNodes(source, destination, from, to)) {
      wired = false;
      return;
    }
    auto &made = connections_.back();
    made.mode = was.mode;
    made.amount = was.amount;
    made.link = was.link;
  };
  for (const auto &edge : inputs)
    join(edge.node, edge.port, instance, edge.boundary, edge.cables.front());
  for (const auto &edge : outputs)
    for (const auto &cable : edge.cables)
      join(instance, edge.boundary, cable.destination, cable.destinationPort,
           cable);
  invalidateSerialisedNodes();
  synchroniseGraphInterface();
  notifyLayoutChanged("v2-module-from-cards");
  // What played before plays after, or nothing was done.
  if (!wired || (played && !plays())) {
    error = localText("Ces cartes ne jouent pas une fois réunies : prenez-en "
                      "une de plus, ou une de moins, de part et d'autre",
                      "These cards do not play once put together: take one "
                      "more, or one less, on either side");
    group.abandon();
    return 0;
  }
  return instance;
}

std::uint64_t GraphDocument::editorCreateFunction(
    const std::vector<std::uint64_t> &ids, const cydaw::base::Text &name,
    cydaw::base::Text &error) {
  // One device alone is the function itself, not a function around it.
  if (ids.size() == 1)
    if (const auto module = editorModuleOf(ids.front());
        module && !isFunctionKey(module->key))
      return editorMakeFunction(ids.front(), name, error) ? ids.front() : 0;
  return moduleFromCards(ids, name, true, error);
}

bool GraphDocument::editorMakeFunction(const std::uint64_t nodeId,
                                       const cydaw::base::Text &name,
                                       cydaw::base::Text &error) {
  const auto *node = readNode(nodeId);
  const auto *source = node != nullptr ? findModule(node->typeKey) : nullptr;
  if (editingLocked_ || source == nullptr) {
    error = editingLocked_
                ? localText("Ce graphe est verrouillé", "This graph is locked")
                : localText("Cette carte n'est pas faite d'un graphe",
                            "This card is not made of a graph");
    return false;
  }
  SavedModule module = *source;
  module.parentClassKey = source->key;
  module.key = newKey(functionPrefix);
  module.version = {1, 0, 0};
  module.factoryModule = false;
  module.inlineModule = false;
  module.locked = false;
  module.source = cydaw::base::Value();
  module.definitionCache.reset();
  if (const auto asked = name.trim().substring(0, 128); asked.isNotEmpty())
    module.name = asked;
  const auto key = module.key;
  EditorGroup group(*this);
  savedModules_.push_back(std::move(module));
  registerModuleType(savedModules_.back());
  useModule(nodeId, key);
  synchroniseGraphInterface();
  notifyLayoutChanged("v2-make-function");
  return true;
}

void GraphDocument::useModule(const std::uint64_t nodeId,
                              const cydaw::base::Text &key) {
  auto *node = findNode(nodeId);
  const auto *type = findType(key);
  if (node == nullptr || type == nullptr)
    return;
  // The same graph under another name: its sockets keep their numbers, the
  // card its cables, its values and its own panel.
  node->typeKey = key;
  node->title = type->title;
  node->colour = type->colour;
}

cydaw::base::Text
GraphDocument::editorMakeFunctionOwn(const std::uint64_t nodeId) {
  const auto *node = readNode(nodeId);
  const auto *source = node != nullptr ? findModule(node->typeKey) : nullptr;
  if (editingLocked_ || source == nullptr)
    return {};
  if (!isFunctionKey(source->key))
    return editorMakeModuleOwn(nodeId);
  SavedModule module = *source;
  module.parentClassKey = source->key;
  module.key = newKey("graph-variant-");
  module.inlineModule = true;
  module.source = cydaw::base::Value();
  module.definitionCache.reset();
  const auto key = module.key;
  EditorGroup group(*this);
  savedModules_.push_back(std::move(module));
  registerModuleType(savedModules_.back());
  useModule(nodeId, key);
  synchroniseGraphInterface();
  notifyLayoutChanged("v2-function-own");
  return key;
}

std::set<cydaw::base::Text>
GraphDocument::classesWithin(const cydaw::base::Text &key) const {
  std::set<cydaw::base::Text> used;
  std::vector<cydaw::base::Text> pending{key};
  while (!pending.empty()) {
    const auto name = pending.back();
    pending.pop_back();
    const auto *module = findModule(name);
    if (module == nullptr || !used.insert(name).second)
      continue;
    for (const auto &child : module->nodes)
      pending.push_back(child.typeKey);
  }
  return used;
}

std::vector<GraphDocument::EditorFunction>
GraphDocument::editorFunctions() const {
  std::vector<EditorFunction> out;
  for (const auto &module : savedModules_) {
    if (!isFunctionKey(module.key))
      continue;
    EditorFunction entry;
    entry.key = module.key;
    entry.name = module.name;
    entry.description = module.description;
    for (const auto &node : nodes_)
      entry.uses += node.typeKey == module.key ? 1 : 0;
    // Inside what the graph plays: a class nobody uses any more counts for
    // nothing.
    std::set<cydaw::base::Text> seen;
    for (const auto &node : nodes_)
      if (findModule(node.typeKey) != nullptr)
        for (const auto &name : classesWithin(node.typeKey))
          if (seen.insert(name).second)
            for (const auto &child : findModule(name)->nodes)
              entry.uses += child.typeKey == module.key ? 1 : 0;
    out.push_back(std::move(entry));
  }
  return out;
}

bool GraphDocument::editorHasClass(const cydaw::base::Text &key) const {
  return findModule(key) != nullptr;
}

cydaw::base::Value
GraphDocument::editorFunctionDocument(const cydaw::base::Text &key) const {
  const auto *module = findModule(key);
  if (module == nullptr)
    return {};
  // Its graph, with the classes it is made of that are not the
  // application's; nothing of the graph it was taken from.
  const auto state = moduleGraphState(*module);
  const auto within = classesWithin(key);
  auto graph = cydaw::base::Object::Ptr(new cydaw::base::Object());
  static constexpr const char *kept[] = {
      "schema",    "nodes",         "connections",       "comments",
      "probes",    "nextNodeId",    "presentation",      "graphName",
      "graphTags", "graphCategory", "graphAuthor",       "graphDescription",
      "graphRole", "programs",      "definitionVersion"};
  const auto *root = state.getDynamicObject();
  for (const auto *name : kept)
    if (root->hasProperty(name))
      graph->setProperty(name, root->getProperty(name));
  cydaw::base::Array<cydaw::base::Value> modules;
  if (const auto *values = root->getProperty(graphJson::modules).getArray())
    for (const auto &value : *values)
      if (const auto name = value.getProperty(graphJson::key, {}).toString();
          name != key && within.contains(name) &&
          !static_cast<bool>(value.getProperty(graphJson::factory, false)))
        modules.add(value);
  graph->setProperty(graphJson::modules, modules);
  auto document = cydaw::base::Object::Ptr(new cydaw::base::Object());
  document->setProperty("format", functionFormat);
  document->setProperty("schema", 1);
  document->setProperty("key", key);
  document->setProperty("name", module->name);
  document->setProperty("description", module->description);
  document->setProperty("graph", cydaw::base::Value(graph.get()));
  auto made = graphJson::deepCopy(cydaw::base::Value(document.get()));
  made.getDynamicObject()->setProperty("stamp", functionStamp(made));
  return made;
}

cydaw::base::Text
GraphDocument::functionStamp(const cydaw::base::Value &document) {
  if (document.getProperty("format", {}).toString() != functionFormat)
    return {};
  auto what = cydaw::base::Object::Ptr(new cydaw::base::Object());
  what->setProperty("name", document.getProperty("name", {}));
  what->setProperty("description", document.getProperty("description", {}));
  const auto graph = document.getProperty("graph", {});
  for (const auto *name : {"nodes", "connections", "presentation"})
    what->setProperty(name, graph.getProperty(name, {}));
  // Those it is made of, in the same order wherever it comes from (a graph
  // has them in the order it met them).
  std::map<cydaw::base::Text, cydaw::base::Value> classes;
  if (const auto *modules =
          graph.getProperty(graphJson::modules, {}).getArray())
    for (const auto &value : *modules)
      classes[value.getProperty(graphJson::key, {}).toString()] = value;
  cydaw::base::Array<cydaw::base::Value> sorted;
  for (const auto &[key, value] : classes)
    sorted.add(value);
  what->setProperty("modules", sorted);
  // As a file gives it back.
  const auto read =
      graphJson::deepCopy(essence(cydaw::base::Value(what.get())));
  return cydaw::base::Text::toHexString(static_cast<std::int64_t>(
      hashOf(cydaw::base::JSON::toString(read, true).toStdString())));
}

cydaw::base::Text
GraphDocument::editorFunctionStamp(const cydaw::base::Text &key) const {
  return editorFunctionDocument(key).getProperty("stamp", {}).toString();
}

bool GraphDocument::functionReadable(const cydaw::base::Value &document) {
  const auto graph = document.getProperty("graph", {});
  const auto *nodes = graph.getProperty(graphJson::nodes, {}).getArray();
  return document.getProperty("format", {}).toString() == functionFormat &&
         isFunctionKey(document.getProperty("key", {}).toString()) &&
         nodes != nullptr && !nodes->isEmpty() && nodes->size() <= 4'096;
}

bool GraphDocument::functionHolds(const cydaw::base::Value &document,
                                  const cydaw::base::Text &key) {
  if (document.getProperty("key", {}).toString() == key)
    return true;
  const auto graph = document.getProperty("graph", {});
  const auto uses = [&key](const cydaw::base::Value &holder) {
    if (const auto *nodes =
            holder.getProperty(graphJson::nodes, {}).getArray())
      for (const auto &node : *nodes)
        if (node.getProperty(graphJson::type, {}).toString() == key)
          return true;
    return false;
  };
  if (uses(graph))
    return true;
  if (const auto *modules =
          graph.getProperty(graphJson::modules, {}).getArray())
    for (const auto &module : *modules)
      if (uses(module))
        return true;
  return false;
}

std::uint64_t
GraphDocument::editorInsertFunction(const cydaw::base::Value &document,
                                    const base::Point<float> position,
                                    cydaw::base::Text &error) {
  if (editingLocked_) {
    error = localText("Ce graphe est verrouillé", "This graph is locked");
    return 0;
  }
  if (!functionReadable(document)) {
    error = localText("Ce fichier n'est pas une fonction CyDAW",
                      "This file is not a CyDAW function");
    return 0;
  }
  const auto key = document.getProperty("key", {}).toString();
  EditorGroup group(*this);
  // One this graph has already is used as it is here: its other uses are the
  // same function.
  if (findModule(key) == nullptr) {
    SavedModule module;
    module.key = key;
    module.name = document.getProperty("name", {}).toString().substring(0, 128);
    if (module.name.isEmpty())
      module.name = localText("Fonction", "Function");
    // Filled by its description; a class starts with something in it.
    if (const auto *type = findType(graphAudioBoundaryKey(false, 2))) {
      module.nodes.push_back({1,
                              type->key,
                              type->title,
                              {0.7f, 0.4f},
                              defaultParametersForType(type->key),
                              type->inputChannels,
                              type->outputChannels,
                              {}});
      module.nodes.back().ports = type->ports;
    }
    savedModules_.push_back(std::move(module));
    registerModuleType(savedModules_.back());
    // Those it is made of that this graph has are used as they are here too:
    // the ones of the document may be older.
    auto graph = graphJson::deepCopy(document.getProperty("graph", {}));
    if (const auto *brought =
            graph.getProperty(graphJson::modules, {}).getArray()) {
      cydaw::base::Array<cydaw::base::Value> missing;
      for (const auto &value : *brought)
        if (findModule(value.getProperty(graphJson::key, {}).toString()) ==
            nullptr)
          missing.add(value);
      graph.getDynamicObject()->setProperty(graphJson::modules, missing);
    }
    applyModuleGraphState(key, graph, true);
  }
  const auto *type = findType(key);
  if (type == nullptr) {
    error = localText("Cette fonction n'a pas pu être ouverte",
                      "This function could not be opened");
    group.abandon();
    return 0;
  }
  addNodeFromType(*type, position);
  const auto made = nodes_.back().id;
  synchroniseGraphInterface();
  notifyLayoutChanged("v2-insert-function");
  return made;
}

bool GraphDocument::editorTakeFunction(const cydaw::base::Value &document) {
  const auto key = document.getProperty("key", {}).toString();
  if (editingLocked_ || !functionReadable(document) ||
      findModule(key) == nullptr)
    return false;
  // The same already: nothing to undo.
  if (cydaw::base::JSON::toString(editorFunctionDocument(key), true) ==
      cydaw::base::JSON::toString(document, true))
    return false;
  EditorGroup group(*this);
  applyModuleGraphState(key, document.getProperty("graph", {}), true);
  return true;
}

int GraphDocument::dropLostCables() {
  // A cable onto a socket its card no longer has.
  const auto lost = [this](const Connection &cable) {
    const auto *source = readNode(cable.source);
    const auto *destination = readNode(cable.destination);
    const auto gone = [this](const Node *node, const cydaw::graph::PortId port,
                             const bool input) {
      if (node == nullptr || findModule(node->typeKey) == nullptr)
        return false;
      const auto *found = findPort(*node, port);
      return found == nullptr || found->input != input;
    };
    return gone(source, cable.sourcePort, false) ||
           gone(destination, cable.destinationPort, true);
  };
  auto dropped = static_cast<int>(std::erase_if(connections_, lost));
  for (auto &owner : savedModules_)
    if (!owner.factoryModule)
      dropped += static_cast<int>(
          std::erase_if(owner.connections, [&](const Connection &cable) {
            const auto gone = [&](const NodeId id,
                                  const cydaw::graph::PortId port,
                                  const bool input) {
              const auto child =
                  std::ranges::find(owner.nodes, id, &ModuleNode::id);
              if (child == owner.nodes.end() ||
                  findModule(child->typeKey) == nullptr)
                return false;
              const auto found =
                  std::ranges::find(child->ports, port, &NodePort::id);
              return found == child->ports.end() || found->input != input;
            };
            return gone(cable.source, cable.sourcePort, false) ||
                   gone(cable.destination, cable.destinationPort, true);
          }));
  return dropped;
}

// ---- A graph's own sockets, and values with nothing in them
// --------------------

bool GraphDocument::editorMoveBoundary(const std::uint64_t id, const int by) {
  if (editingLocked_ || by == 0)
    return false;
  const auto direction = [this](const Node &node) {
    return isBoundaryNode(node) ? (node.hasOutput ? 1 : 2) : 0;
  };
  const auto kindOf = [](const Node &node) {
    return node.hasOutput ? node.outputKind : node.inputKind;
  };
  const auto moved = std::ranges::find(nodes_, id, &Node::id);
  if (moved == nodes_.end() || direction(*moved) == 0)
    return false;
  // Its neighbour on the same side. The sound's way through a device is its
  // first audio sockets: nothing else goes before them.
  auto at = static_cast<std::ptrdiff_t>(moved - nodes_.begin());
  const auto count = static_cast<std::ptrdiff_t>(nodes_.size());
  const auto side = direction(*moved);
  auto done = false;
  for (auto left = std::abs(by); left > 0; --left) {
    auto next = at + (by > 0 ? 1 : -1);
    while (next >= 0 && next < count &&
           direction(nodes_[static_cast<std::size_t>(next)]) != side)
      next += by > 0 ? 1 : -1;
    if (next < 0 || next >= count)
      break;
    auto &here = nodes_[static_cast<std::size_t>(at)];
    auto &there = nodes_[static_cast<std::size_t>(next)];
    if (kindOf(here) != kindOf(there) &&
        (kindOf(here) == PortKind::audio || kindOf(there) == PortKind::audio))
      break;
    std::swap(here, there);
    at = next;
    done = true;
  }
  if (!done)
    return false;
  notifyLayoutChanged("v2-boundary-order");
  return true;
}

bool GraphDocument::editorSetPortDefault(const std::uint64_t id,
                                         const std::uint64_t portId,
                                         const double value) {
  auto *node = findNode(id);
  if (node == nullptr || editingLocked_ || !std::isfinite(value))
    return false;
  const auto port = std::ranges::find(node->ports, portId, &NodePort::id);
  if (port == node->ports.end() || !port->input ||
      (port->type != cydaw::graph::PortType::value &&
       port->type != cydaw::graph::PortType::trigger))
    return false;
  const auto next = base::limit(-1'000'000.0, 1'000'000.0, value);
  // A setting that is this socket's value (a multiplication's second number)
  // is the one that is turned.
  if (const auto binding = knobOfPort(*node, *port); binding.isNotEmpty())
    return editorSetParameter(binding, next);
  if (port->defaultValue == next)
    return true;
  port->defaultValue = next;
  auto place = 0;
  for (const auto &other : node->ports) {
    if (!other.input || (other.type != cydaw::graph::PortType::value &&
                         other.type != cydaw::graph::PortType::trigger))
      continue;
    if (other.id == portId && place == 0)
      node->parameters.valueInputA = static_cast<float>(next);
    else if (other.id == portId && place == 1)
      node->parameters.valueInputB = static_cast<float>(next);
    ++place;
  }
  node->serialised = cydaw::base::Value();
  // As a knob: heard at once, the undo step once it rests.
  parameterHistoryPending_ = true;
  lastParameterUiChangeTimeMs_ = cydaw::base::Time::currentTimeMillis();
  dispatchParameterNotification();
  return true;
}

cydaw::base::Text GraphDocument::knobOfPort(const Node &node,
                                            const NodePort &port) const {
  // The second number of a sum, a product, a comparison…
  if (port.id != 2 || !(node.typeKey.startsWith("value-") ||
                        node.typeKey.startsWith("logic-")))
    return {};
  for (const auto &parameter : presentationForNode(node).parameters)
    if (parameter.key.endsWith("value.operand"))
      return parameter.key;
  return {};
}

// ---- What is watched, what is told by a name
// -----------------------------------

std::vector<GraphDocument::EditorProbe> GraphDocument::editorProbes() const {
  // A card taken out keeps its probe until it comes back or the graph is
  // saved.
  std::vector<EditorProbe> out;
  for (const auto &probe : probes_)
    if (const auto *node = readNode(probe.node);
        node != nullptr && findPort(*node, probe.port) != nullptr)
      out.push_back(probe);
  return out;
}

bool GraphDocument::editorSetProbe(const EditorProbe &probe, const bool shown) {
  const auto *node = readNode(probe.node);
  const auto *port = node != nullptr ? findPort(*node, probe.port) : nullptr;
  if (editingLocked_ || port == nullptr)
    return false;
  const auto held = std::ranges::find_if(probes_, [&probe](const auto &item) {
    return item.sameSocket(probe);
  });
  if (!shown) {
    if (held == probes_.end())
      return false;
    probes_.erase(held);
  } else {
    auto next = probe;
    next.input = port->input;
    const auto within = [](const float value) {
      return std::isfinite(value) ? base::limit(-4.0f, 4.0f, value) : 0.0f;
    };
    next.offset = {within(probe.offset.x), within(probe.offset.y)};
    if (held != probes_.end())
      *held = next;
    else if (editorProbes().size() >= mostProbes)
      return false;
    else
      probes_.push_back(next);
  }
  notifyLayoutChanged("v2-probe");
  return true;
}

cydaw::base::Value GraphDocument::serialiseProbes() const {
  cydaw::base::Array<cydaw::base::Value> values;
  for (const auto &probe : editorProbes()) {
    auto value = cydaw::base::Object::Ptr(new cydaw::base::Object());
    value->setProperty("node", static_cast<std::int64_t>(probe.node));
    value->setProperty("port", static_cast<std::int64_t>(probe.port));
    value->setProperty(graphJson::x, probe.offset.x);
    value->setProperty(graphJson::y, probe.offset.y);
    values.add(cydaw::base::Value(value.get()));
  }
  return values;
}

void GraphDocument::restoreProbes(const cydaw::base::Value &state) {
  probes_.clear();
  const auto *values = state.getArray();
  if (values == nullptr)
    return;
  for (const auto &value : *values) {
    EditorProbe probe;
    probe.node = graphJson::idOf(value, "node");
    probe.port = graphJson::idOf(value, "port");
    const auto offset = [&value](const cydaw::base::Identifier &name) {
      const auto number = static_cast<double>(value.getProperty(name, 0.0));
      return std::isfinite(number)
                 ? static_cast<float>(base::limit(-4.0, 4.0, number))
                 : 0.0f;
    };
    probe.offset = {offset(graphJson::x), offset(graphJson::y)};
    const auto *node = readNode(probe.node);
    const auto *port = node != nullptr ? findPort(*node, probe.port) : nullptr;
    if (port == nullptr || probes_.size() >= mostProbes ||
        std::ranges::any_of(probes_, [&probe](const auto &item) {
          return item.sameSocket(probe);
        }))
      continue;
    probe.input = port->input;
    probes_.push_back(probe);
  }
}

bool GraphDocument::editorSetCableLink(const EditorConnection &cable,
                                       const cydaw::base::Text &name) {
  auto *held = findCable(cable);
  if (held == nullptr || editingLocked_)
    return false;
  const auto next = name.trim().substring(0, 48);
  if (held->link == next)
    return true;
  held->link = next;
  notifyLayoutChanged("v2-cable-link");
  return true;
}

int GraphDocument::editorSetSocketLink(const std::uint64_t node,
                                       const std::uint64_t port,
                                       const bool input,
                                       const cydaw::base::Text &name) {
  if (editingLocked_)
    return 0;
  const auto next = name.trim().substring(0, 48);
  EditorGroup group(*this);
  auto count = 0;
  for (auto &cable : connections_)
    if ((input ? cable.destination : cable.source) == node &&
        (input ? cable.destinationPort : cable.sourcePort) == port) {
      ++count;
      if (cable.link == next)
        continue;
      cable.link = next;
      notifyLayoutChanged("v2-cable-link");
    }
  return count;
}

// ---- Where a socket's signal is in the engine
// ----------------------------------

namespace {
// One level of a graph, whether its own cards or a class's.
struct LevelCable {
  std::uint64_t source, sourcePort, destination, destinationPort;
};
} // namespace

GraphDocument::EditorSignal GraphDocument::editorSignalAt(
    const std::vector<std::uint64_t> &path, const std::uint64_t node,
    const std::uint64_t port, const bool input) const {
  EditorSignal signal;
  // The levels down to the card's own: this graph, then the class of each
  // card of the path.
  struct Level {
    const SavedModule *module{}; // null: this graph
    std::uint64_t key{};         // nativeDspNodeKey of what it is inside
  };
  std::vector<Level> levels(1);
  const auto typeOf = [this](const Level &level, const std::uint64_t card) {
    if (level.module == nullptr) {
      const auto *found = readNode(card);
      return found != nullptr ? found->typeKey : cydaw::base::Text{};
    }
    const auto found = std::ranges::find(level.module->nodes, card,
                                         &ModuleNode::id);
    return found != level.module->nodes.end() ? found->typeKey
                                              : cydaw::base::Text{};
  };
  const auto portOf = [this](const Level &level, const std::uint64_t card,
                             const std::uint64_t socket) -> const NodePort * {
    const std::vector<NodePort> *ports{};
    if (level.module == nullptr) {
      if (const auto *found = readNode(card))
        ports = &found->ports;
    } else if (const auto found = std::ranges::find(level.module->nodes, card,
                                                    &ModuleNode::id);
               found != level.module->nodes.end())
      ports = &found->ports;
    if (ports == nullptr)
      return nullptr;
    const auto found = std::ranges::find(*ports, socket, &NodePort::id);
    return found != ports->end() ? &*found : nullptr;
  };
  for (const auto card : path) {
    const auto *module = findModule(typeOf(levels.back(), card));
    if (module == nullptr)
      return signal;
    levels.push_back(
        {module, cydaw::engine::nativeDspNodeKey(levels.back().key, card)});
  }
  const auto *asked = portOf(levels.back(), node, port);
  if (asked == nullptr || asked->input != input)
    return signal;
  signal.kind = static_cast<int>(enginePortKind(asked->type));
  const auto cables = [this](const Level &level, const auto &visit) {
    for (const auto &cable :
         level.module == nullptr ? connections_ : level.module->connections)
      visit(LevelCable{cable.source, cable.sourcePort, cable.destination,
                       cable.destinationPort});
  };
  const auto endOf = [this](const cydaw::base::Text &type) {
    // 1 an input of a graph, 2 an output of it, 0 another card.
    bool in{};
    if (isGraphAudioBoundaryKey(type, &in))
      return in ? 1 : 2;
    if (type.startsWith("graph-") && type.endsWith("-input"))
      return 1;
    if (type.startsWith("graph-") && type.endsWith("-output"))
      return 2;
    return 0;
  };

  std::set<std::tuple<std::size_t, std::uint64_t, std::uint64_t, bool>> seen;
  // Back along the cables to what makes the signal: a socket of a card, at
  // some depth of levels.
  const auto visit = [&](const auto &self, const std::vector<Level> &at,
                         const std::uint64_t card, const std::uint64_t socket,
                         const bool into) -> void {
    if (signal.sources.size() >= mostSignalSources ||
        !seen.insert({at.size(), at.back().key ^ card, socket, into}).second)
      return;
    const auto type = typeOf(at.back(), card);
    const auto end = endOf(type);
    if (into) {
      // What its cables bring. A graph's own output has one socket.
      cables(at.back(), [&](const LevelCable &cable) {
        if (cable.destination != card ||
            (end != 2 && cable.destinationPort != socket))
          return;
        signal.fed = true;
        self(self, at, cable.source, cable.sourcePort, false);
      });
      return;
    }
    if (type.isEmpty())
      return;
    const auto key = cydaw::engine::nativeDspNodeKey(at.back().key, card);
    const auto entry = [&signal, &type](const std::uint64_t made) {
      signal.sources.push_back({made, type, {}, true});
    };
    if (end == 1 && at.size() > 1) {
      // An input of the device the card is in: what comes to that socket of
      // it, outside. Which card it is there: the one with its key.
      auto outside = at;
      outside.pop_back();
      std::uint64_t holder{};
      const auto consider = [&](const std::uint64_t candidate) {
        if (cydaw::engine::nativeDspNodeKey(outside.back().key, candidate) ==
            at.back().key)
          holder = candidate;
      };
      if (outside.back().module == nullptr)
        for (const auto &candidate : nodes_)
          consider(candidate.id);
      else
        for (const auto &candidate : outside.back().module->nodes)
          consider(candidate.id);
      if (holder != 0)
        self(self, outside, holder, card, true);
      return;
    }
    if (end == 1) {
      // The graph's own input, as either compiler keys it.
      entry(key);
      entry(cydaw::engine::nativeDspNodeKey(
          cydaw::engine::nativeDspNodeKey(0, cydaw::graph::boundaryNodeId),
          card));
      return;
    }
    if (type == "midi-input" || type == "audio-clips") {
      entry(key);
      return;
    }
    if (const auto *module = findModule(type)) {
      // A device: what reaches that output of it, inside.
      auto inside = at;
      inside.push_back({module, key});
      if (std::ranges::any_of(module->nodes, [&](const ModuleNode &child) {
            return child.id == socket && endOf(child.typeKey) == 2;
          })) {
        self(self, inside, socket, 0, true);
        return;
      }
      // One made before graphs had sockets of their own: its last card.
      for (const auto &child : module->nodes)
        if (endOf(child.typeKey) == 0 &&
            std::ranges::none_of(module->connections,
                                 [&child](const Connection &cable) {
                                   return cable.source == child.id;
                                 }))
          self(self, inside, child.id, 0, false);
      return;
    }
    const auto *made = portOf(at.back(), card, socket);
    // Notes: how many effects they went through before.
    if (cydaw::engine::isMidiEffectType(type.toStdString())) {
      if (std::ranges::find(signal.midiEffects, key) ==
          signal.midiEffects.end())
        signal.midiEffects.push_back(key);
      const std::vector<NodePort> *ports{};
      if (at.back().module == nullptr)
        ports = &readNode(card)->ports;
      else
        ports = &std::ranges::find(at.back().module->nodes, card,
                                   &ModuleNode::id)
                     ->ports;
      for (const auto &other : *ports)
        if (other.input && enginePortKind(other.type) == PortKind::midi) {
          const auto kept = signal.sources;
          const auto fed = signal.fed;
          self(self, at, card, other.id, true);
          signal.sources = kept;
          signal.fed = fed;
        }
    }
    signal.sources.push_back(
        {key, type, made != nullptr ? made->key : cydaw::base::Text{}, false});
  };
  visit(visit, levels, node, port, input);
  // The card itself: the engine sums what comes to it.
  if (input && signal.kind == static_cast<int>(PortKind::audio) &&
      findModule(typeOf(levels.back(), node)) == nullptr)
    signal.into = cydaw::engine::nativeDspNodeKey(levels.back().key, node);
  return signal;
}

std::vector<std::pair<std::uint64_t, std::uint64_t>>
GraphDocument::editorEngineNodes() const {
  std::vector<std::pair<std::uint64_t, std::uint64_t>> out;
  const auto graph = exportedNativeGraph();
  out.reserve(graph.nodes.size());
  for (const auto &node : graph.nodes)
    if (node.key != 0)
      out.emplace_back(node.key, node.id);
  return out;
}

std::uint64_t
GraphDocument::editorCardKey(const std::vector<std::uint64_t> &path,
                             const std::uint64_t card) {
  auto key = std::uint64_t{};
  for (const auto step : path)
    key = cydaw::engine::nativeDspNodeKey(key, step);
  return cydaw::engine::nativeDspNodeKey(key, card);
}

} // namespace cydaw::app
