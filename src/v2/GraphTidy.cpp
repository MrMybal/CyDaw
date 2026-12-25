#include "GraphTidy.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <unordered_map>

namespace cydaw::v2::graph_tidy {

namespace {

constexpr float kColumnGap = 72.0f;
constexpr float kRowGap = 26.0f;
constexpr float kGroupGap = 60.0f;
constexpr float kGrid = 4.0f;
// A long line's place in the columns it goes through.
constexpr float kPassage = 14.0f;

struct Item {
    int box { -1 }; // -1: a line passing through its column
    float width {};
    float height {};
    int layer {};
    float y {};
    float order {};
};
struct Edge {
    int from {};
    int to {};
    float fromY {};
    float toY {};
    float weight { 1.0f };
};

// The heights nearest what each wants, in that order and never one over
// another (pool adjacent violators).
void settle(std::vector<Item>& items, const std::vector<int>& column, const std::vector<float>& wanted, const std::vector<float>& weight)
{
    struct Pool {
        double sum {};
        double weight {};
        std::size_t count {};
        [[nodiscard]] double value() const { return sum / weight; }
    };
    std::vector<Pool> pools;
    std::vector<float> offset(column.size());
    auto down = 0.0f;
    for (std::size_t at = 0; at < column.size(); ++at) {
        offset[at] = down;
        const auto gap = items[static_cast<std::size_t>(column[at])].box < 0
                                 || (at + 1 < column.size() && items[static_cast<std::size_t>(column[at + 1])].box < 0)
                             ? kRowGap * 0.5f
                             : kRowGap;
        down += items[static_cast<std::size_t>(column[at])].height + gap;
        pools.push_back({ static_cast<double>(wanted[at] - offset[at]) * weight[at], weight[at], 1 });
        while (pools.size() > 1 && pools[pools.size() - 2].value() > pools.back().value()) {
            const auto last = pools.back();
            pools.pop_back();
            pools.back().sum += last.sum;
            pools.back().weight += last.weight;
            pools.back().count += last.count;
        }
    }
    std::size_t at = 0;
    for (const auto& pool : pools)
        for (std::size_t inside = 0; inside < pool.count; ++inside, ++at)
            items[static_cast<std::size_t>(column[at])].y = static_cast<float>(pool.value()) + offset[at];
}

} // namespace

std::vector<Place> tidy(const std::vector<Box>& boxes, const std::vector<Line>& lines)
{
    const auto count = static_cast<int>(boxes.size());
    std::unordered_map<std::uint64_t, int> index;
    for (auto at = 0; at < count; ++at)
        index.emplace(boxes[static_cast<std::size_t>(at)].id, at);

    struct Way {
        int from, to;
        const Line* line;
    };
    std::vector<Way> ways;
    std::vector<std::vector<int>> after(boxes.size());
    std::vector<std::vector<int>> before(boxes.size());
    for (const auto& line : lines) {
        const auto from = index.find(line.from);
        const auto to = index.find(line.to);
        if (from == index.end() || to == index.end() || from->second == to->second)
            continue;
        ways.push_back({ from->second, to->second, &line });
        after[static_cast<std::size_t>(from->second)].push_back(to->second);
    }
    // A loop is cut where it closes: a line back to what it came from does not
    // say who is first.
    std::vector<int> mark(boxes.size());
    std::vector<int> order; // each after what it leads to
    std::vector<std::pair<int, int>> back;
    const auto starts = [&] {
        std::vector<int> all(boxes.size());
        std::iota(all.begin(), all.end(), 0);
        std::vector<int> into(boxes.size());
        for (const auto& way : ways)
            ++into[static_cast<std::size_t>(way.to)];
        std::ranges::stable_sort(all, [&](const int a, const int b) {
            return (into[static_cast<std::size_t>(a)] == 0) > (into[static_cast<std::size_t>(b)] == 0);
        });
        return all;
    }();
    for (const auto start : starts) {
        if (mark[static_cast<std::size_t>(start)] != 0)
            continue;
        std::vector<std::pair<int, std::size_t>> stack { { start, 0 } };
        mark[static_cast<std::size_t>(start)] = 1;
        while (!stack.empty()) {
            const auto here = stack.back().first;
            auto& next = after[static_cast<std::size_t>(here)];
            if (stack.back().second == next.size()) {
                mark[static_cast<std::size_t>(here)] = 2;
                order.push_back(here);
                stack.pop_back();
                continue;
            }
            const auto to = next[stack.back().second++];
            if (mark[static_cast<std::size_t>(to)] == 1)
                back.push_back({ here, to });
            else if (mark[static_cast<std::size_t>(to)] == 0) {
                mark[static_cast<std::size_t>(to)] = 1;
                stack.push_back({ to, 0 });
            }
        }
    }
    std::erase_if(ways, [&back](const Way& way) {
        return std::ranges::any_of(back, [&way](const auto& pair) { return pair.first == way.from && pair.second == way.to; });
    });
    for (auto& list : after)
        list.clear();
    std::vector<bool> carried(boxes.size()); // on the sound's way, or an end
    for (const auto& way : ways) {
        after[static_cast<std::size_t>(way.from)].push_back(way.to);
        before[static_cast<std::size_t>(way.to)].push_back(way.from);
        if (way.line->main)
            carried[static_cast<std::size_t>(way.from)] = carried[static_cast<std::size_t>(way.to)] = true;
    }

    // The groups nothing joins.
    std::vector<int> group(boxes.size(), -1);
    auto groups = 0;
    for (auto at = 0; at < count; ++at) {
        if (group[static_cast<std::size_t>(at)] >= 0)
            continue;
        std::vector<int> pending { at };
        group[static_cast<std::size_t>(at)] = groups;
        while (!pending.empty()) {
            const auto here = pending.back();
            pending.pop_back();
            for (const auto* side : { &after, &before })
                for (const auto other : (*side)[static_cast<std::size_t>(here)])
                    if (group[static_cast<std::size_t>(other)] < 0) {
                        group[static_cast<std::size_t>(other)] = groups;
                        pending.push_back(other);
                    }
        }
        ++groups;
    }

    // Its column: after all that comes to it; what only sets values, as near
    // as can be to what it sets.
    std::vector<int> layer(boxes.size());
    for (auto at = order.rbegin(); at != order.rend(); ++at)
        for (const auto from : before[static_cast<std::size_t>(*at)])
            layer[static_cast<std::size_t>(*at)] = std::max(layer[static_cast<std::size_t>(*at)], layer[static_cast<std::size_t>(from)] + 1);
    std::vector<int> deepest(static_cast<std::size_t>(groups));
    for (auto at = 0; at < count; ++at) {
        auto& last = deepest[static_cast<std::size_t>(group[static_cast<std::size_t>(at)])];
        last = std::max(last, layer[static_cast<std::size_t>(at)]);
    }
    for (const auto at : order) {
        const auto here = static_cast<std::size_t>(at);
        if (boxes[here].side == Box::Side::last && !before[here].empty()) {
            layer[here] = deepest[static_cast<std::size_t>(group[here])];
            continue;
        }
        if (carried[here] || boxes[here].side == Box::Side::first || after[here].empty())
            continue;
        auto nearest = 1'000'000;
        for (const auto to : after[here])
            nearest = std::min(nearest, layer[static_cast<std::size_t>(to)]);
        layer[here] = std::max(layer[here], nearest - 1);
    }

    std::vector<Place> places(boxes.size());
    auto top = 0.0f;
    // The group with the graph's ends first, then the large ones; cards alone
    // together at the foot.
    std::vector<int> sizes(static_cast<std::size_t>(groups));
    std::vector<int> ends(static_cast<std::size_t>(groups));
    for (auto at = 0; at < count; ++at) {
        const auto of = static_cast<std::size_t>(group[static_cast<std::size_t>(at)]);
        ++sizes[of];
        if (boxes[static_cast<std::size_t>(at)].side == Box::Side::last)
            ends[of] = 1;
    }
    std::vector<int> turn(static_cast<std::size_t>(groups));
    std::iota(turn.begin(), turn.end(), 0);
    std::ranges::stable_sort(turn, [&](const int a, const int b) {
        const auto rank = [&](const int of) { return std::pair { ends[static_cast<std::size_t>(of)], sizes[static_cast<std::size_t>(of)] }; };
        return rank(a) > rank(b);
    });

    std::vector<int> alone;
    for (const auto of : turn) {
        std::vector<Item> items;
        std::vector<int> item(boxes.size(), -1);
        for (auto at = 0; at < count; ++at) {
            const auto here = static_cast<std::size_t>(at);
            if (group[here] != of)
                continue;
            if (sizes[static_cast<std::size_t>(of)] == 1) {
                alone.push_back(at);
                continue;
            }
            item[here] = static_cast<int>(items.size());
            items.push_back({ at, boxes[here].width, boxes[here].height, layer[here], 0.0f, 0.0f });
        }
        if (items.empty())
            continue;
        std::vector<Edge> edges;
        for (const auto& way : ways) {
            if (group[static_cast<std::size_t>(way.from)] != of)
                continue;
            const auto weight = way.line->main ? 6.0f : 1.0f;
            auto from = item[static_cast<std::size_t>(way.from)];
            auto fromY = way.line->fromY;
            const auto to = item[static_cast<std::size_t>(way.to)];
            for (auto column = items[static_cast<std::size_t>(from)].layer + 1; column < items[static_cast<std::size_t>(to)].layer; ++column) {
                items.push_back({ -1, 0.0f, kPassage, column, 0.0f, 0.0f });
                const auto passing = static_cast<int>(items.size()) - 1;
                edges.push_back({ from, passing, fromY, kPassage * 0.5f, weight });
                from = passing;
                fromY = kPassage * 0.5f;
            }
            edges.push_back({ from, to, fromY, way.line->toY, weight });
        }
        const auto columns = 1 + std::ranges::max(items, {}, &Item::layer).layer;
        std::vector<std::vector<int>> column(static_cast<std::size_t>(columns));
        // First as the lines lead, from the ends back.
        {
            std::vector<std::vector<int>> into(items.size());
            for (std::size_t edge = 0; edge < edges.size(); ++edge)
                into[static_cast<std::size_t>(edges[edge].to)].push_back(static_cast<int>(edge));
            for (auto& list : into)
                std::ranges::stable_sort(list, [&edges](const int a, const int b) {
                    return edges[static_cast<std::size_t>(a)].toY < edges[static_cast<std::size_t>(b)].toY;
                });
            std::vector<bool> seen(items.size());
            std::vector<int> roots(items.size());
            std::iota(roots.begin(), roots.end(), 0);
            std::ranges::stable_sort(roots, [&items](const int a, const int b) {
                return items[static_cast<std::size_t>(a)].layer > items[static_cast<std::size_t>(b)].layer;
            });
            for (const auto root : roots) {
                std::vector<int> pending { root };
                while (!pending.empty()) {
                    const auto here = pending.back();
                    pending.pop_back();
                    if (seen[static_cast<std::size_t>(here)])
                        continue;
                    seen[static_cast<std::size_t>(here)] = true;
                    column[static_cast<std::size_t>(items[static_cast<std::size_t>(here)].layer)].push_back(here);
                    const auto& list = into[static_cast<std::size_t>(here)];
                    for (auto at = list.rbegin(); at != list.rend(); ++at)
                        pending.push_back(edges[static_cast<std::size_t>(*at)].from);
                }
            }
        }
        const auto number = [&items](const std::vector<int>& of_) {
            for (std::size_t at = 0; at < of_.size(); ++at)
                items[static_cast<std::size_t>(of_[at])].order = static_cast<float>(at);
        };
        for (const auto& list : column)
            number(list);
        std::vector<std::vector<int>> in(items.size());
        std::vector<std::vector<int>> out(items.size());
        for (std::size_t edge = 0; edge < edges.size(); ++edge) {
            in[static_cast<std::size_t>(edges[edge].to)].push_back(static_cast<int>(edge));
            out[static_cast<std::size_t>(edges[edge].from)].push_back(static_cast<int>(edge));
        }
        // How many lines cross, between two columns.
        const auto crossings = [&] {
            auto total = 0;
            std::vector<std::vector<std::pair<float, float>>> between(static_cast<std::size_t>(columns));
            for (const auto& edge : edges) {
                const auto& from = items[static_cast<std::size_t>(edge.from)];
                const auto& to = items[static_cast<std::size_t>(edge.to)];
                between[static_cast<std::size_t>(from.layer)].push_back({ from.order + edge.fromY / (from.height + 1.0f) * 0.9f,
                                                                          to.order + edge.toY / (to.height + 1.0f) * 0.9f });
            }
            for (auto& list : between) {
                std::ranges::sort(list);
                for (std::size_t a = 0; a < list.size() && list.size() < 400; ++a)
                    for (std::size_t b = a + 1; b < list.size(); ++b)
                        total += list[a].second > list[b].second + 1.0e-4f ? 1 : 0;
            }
            return total;
        };
        auto best = column;
        auto least = crossings();
        for (auto sweep = 0; sweep < 10 && least > 0; ++sweep) {
            const auto forward = sweep % 2 == 0;
            for (auto step = 1; step < columns; ++step) {
                auto& list = column[static_cast<std::size_t>(forward ? step : columns - 1 - step)];
                std::vector<std::pair<float, int>> keyed;
                for (const auto one : list) {
                    const auto& near = forward ? in[static_cast<std::size_t>(one)] : out[static_cast<std::size_t>(one)];
                    auto sum = 0.0f;
                    auto weight = 0.0f;
                    for (const auto at : near) {
                        const auto& edge = edges[static_cast<std::size_t>(at)];
                        const auto& other = items[static_cast<std::size_t>(forward ? edge.from : edge.to)];
                        sum += (other.order + (forward ? edge.fromY : edge.toY) / (other.height + 1.0f) * 0.9f) * edge.weight;
                        weight += edge.weight;
                    }
                    keyed.push_back({ weight > 0.0f ? sum / weight : items[static_cast<std::size_t>(one)].order, one });
                }
                std::ranges::stable_sort(keyed, [](const auto& a, const auto& b) { return a.first < b.first; });
                for (std::size_t at = 0; at < list.size(); ++at)
                    list[at] = keyed[at].second;
                number(list);
            }
            if (const auto now = crossings(); now < least) {
                least = now;
                best = column;
            }
        }
        column = std::move(best);
        for (const auto& list : column) {
            number(list);
            auto y = 0.0f;
            for (const auto one : list) {
                items[static_cast<std::size_t>(one)].y = y;
                y += items[static_cast<std::size_t>(one)].height + kRowGap;
            }
        }
        // Then the height that makes the lines straight, the sound's first.
        for (auto sweep = 0; sweep < 14; ++sweep) {
            const auto forward = sweep % 2 == 0;
            for (auto step = 0; step < columns; ++step) {
                const auto& list = column[static_cast<std::size_t>(forward ? step : columns - 1 - step)];
                std::vector<float> wanted;
                std::vector<float> weights;
                for (const auto one : list) {
                    auto sum = 0.0f;
                    auto weight = 0.0f;
                    const auto take = [&](const std::vector<int>& near, const bool from, const float share) {
                        for (const auto at : near) {
                            const auto& edge = edges[static_cast<std::size_t>(at)];
                            const auto& other = items[static_cast<std::size_t>(from ? edge.from : edge.to)];
                            const auto level = other.y + (from ? edge.fromY : edge.toY) - (from ? edge.toY : edge.fromY);
                            sum += level * edge.weight * share;
                            weight += edge.weight * share;
                        }
                    };
                    take(in[static_cast<std::size_t>(one)], true, forward ? 1.0f : 0.3f);
                    take(out[static_cast<std::size_t>(one)], false, forward ? 0.3f : 1.0f);
                    wanted.push_back(weight > 0.0f ? sum / weight : items[static_cast<std::size_t>(one)].y);
                    weights.push_back(std::max(0.05f, weight));
                }
                settle(items, list, wanted, weights);
            }
        }
        auto high = 1.0e9f;
        auto low = -1.0e9f;
        for (const auto& one : items)
            if (one.box >= 0) {
                high = std::min(high, one.y);
                low = std::max(low, one.y + one.height);
            }
        auto x = 0.0f;
        for (const auto& list : column) {
            auto width = 0.0f;
            for (const auto one : list)
                width = std::max(width, items[static_cast<std::size_t>(one)].width);
            for (const auto one : list) {
                const auto& here = items[static_cast<std::size_t>(one)];
                if (here.box < 0)
                    continue;
                // What sets a value stands against the column it feeds.
                const auto box = static_cast<std::size_t>(here.box);
                const auto right = !carried[box] && boxes[box].side == Box::Side::none && !after[box].empty();
                places[box] = { boxes[box].id, x + (right ? width - here.width : 0.0f),
                                std::round((top + here.y - high) / kGrid) * kGrid };
            }
            x += width + kColumnGap;
        }
        top += low - high + kGroupGap;
    }
    // Those nothing joins: a row under the rest, as they were beside one
    // another.
    std::ranges::stable_sort(alone, [&boxes](const int a, const int b) {
        return boxes[static_cast<std::size_t>(a)].x < boxes[static_cast<std::size_t>(b)].x;
    });
    auto widest = 0.0f;
    for (const auto& place : places)
        widest = std::max(widest, place.x);
    widest = std::max(widest, 900.0f);
    auto x = 0.0f;
    auto row = 0.0f;
    for (const auto at : alone) {
        const auto& box = boxes[static_cast<std::size_t>(at)];
        if (x > 0.0f && x + box.width > widest) {
            x = 0.0f;
            top += row + kRowGap;
            row = 0.0f;
        }
        places[static_cast<std::size_t>(at)] = { box.id, x, std::round(top / kGrid) * kGrid };
        x += box.width + kRowGap;
        row = std::max(row, box.height);
    }
    return places;
}

} // namespace cydaw::v2::graph_tidy
