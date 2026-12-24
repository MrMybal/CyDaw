#pragma once

#include "GraphDocument.h"

#include <map>

// Cards taken out of a graph's description and put into another's: what the
// containers' presets and the clipboard share.

namespace cydaw::app::graphJson {

inline const cydaw::base::Identifier comments("comments");
inline const cydaw::base::Identifier connections("connections");
inline const cydaw::base::Identifier destination("destination");
inline const cydaw::base::Identifier destinationPort("destinationPort");
inline const cydaw::base::Identifier factory("factory");
inline const cydaw::base::Identifier height("height");
inline const cydaw::base::Identifier id("id");
inline const cydaw::base::Identifier key("key");
inline const cydaw::base::Identifier kind("kind");
inline const cydaw::base::Identifier modules("modules");
inline const cydaw::base::Identifier nextNodeId("nextNodeId");
inline const cydaw::base::Identifier nextCommentId("nextCommentId");
inline const cydaw::base::Identifier nodes("nodes");
inline const cydaw::base::Identifier parameters("parameters");
inline const cydaw::base::Identifier routing("routing");
inline const cydaw::base::Identifier source("source");
inline const cydaw::base::Identifier sourcePort("sourcePort");
inline const cydaw::base::Identifier type("type");
inline const cydaw::base::Identifier width("width");
inline const cydaw::base::Identifier x("x");
inline const cydaw::base::Identifier y("y");

using Ids = std::map<std::uint64_t, std::uint64_t>;

inline std::uint64_t idOf(const cydaw::base::Value &value,
                          const cydaw::base::Identifier &property) {
  return static_cast<std::uint64_t>(
      static_cast<std::int64_t>(value.getProperty(property, 0)));
}
inline cydaw::base::Value deepCopy(const cydaw::base::Value &value) {
  return cydaw::base::JSON::parse(cydaw::base::JSON::toString(value, true));
}

// The same description, what it binds to card N ("node.N.") bound to the
// card's new number.
cydaw::base::Value renumbered(const cydaw::base::Value &value, const Ids &ids);

// Cards and the cables between them added to a description under new
// numbers, moved by dx, dy (kept within the two limits).
void addCards(const cydaw::base::Array<cydaw::base::Value> &savedNodes,
              const cydaw::base::Array<cydaw::base::Value> &savedLinks,
              const Ids &ids, double dx, double dy, double least, double most,
              cydaw::base::Array<cydaw::base::Value> &nodes,
              cydaw::base::Array<cydaw::base::Value> &links);

} // namespace cydaw::app::graphJson
