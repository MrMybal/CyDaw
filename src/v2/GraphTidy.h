#pragma once

#include <cstdint>
#include <vector>

// Where the cards of a graph go to be read: the signal from left to right,
// what sets a value just before what it sets, cables that cross and bend as
// little as can be, each card with the room it takes. Knows nothing of a
// graph but boxes and the lines between them.

namespace cydaw::v2::graph_tidy {

struct Box {
    std::uint64_t id {};
    float width {};
    float height {};
    // The graph's own ends: first and last.
    enum class Side { none, first, last } side { Side::none };
    // Where it is now: boxes nothing joins keep that order.
    float x {};
    float y {};
};
struct Line {
    std::uint64_t from {};
    std::uint64_t to {};
    float fromY {}; // of its socket, from its box's top
    float toY {};
    // The sound's way (audio, notes), kept straighter than a value's.
    bool main {};
};
struct Place {
    std::uint64_t id {};
    float x {};
    float y {};
};

// The boxes' places, from (0, 0).
[[nodiscard]] std::vector<Place> tidy(const std::vector<Box>& boxes, const std::vector<Line>& lines);

} // namespace cydaw::v2::graph_tidy
