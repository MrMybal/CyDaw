#pragma once

#include "Studio.h"

#include <optional>

// The graph editor's readings and tidying, for the control port's graph_edit:
// what goes through a socket, finding a card, functions, names of cables, the
// graph's own sockets, the order of the palette.

namespace cydaw::v2::graph_remote {

struct Answer {
    cydaw::base::Value result;
    cydaw::base::Text error;
    bool sound {}; // what is heard may have changed
};
// Nothing when that action is not one of these.
[[nodiscard]] std::optional<Answer> run(Studio& studio, GraphSlot& slot, const std::optional<TrackRef>& track, bool workshop,
                                        const cydaw::base::Text& action, const cydaw::base::Value& request);

} // namespace cydaw::v2::graph_remote
