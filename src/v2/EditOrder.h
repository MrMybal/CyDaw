#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <utility>
#include <vector>

// Ctrl+Z in the studio follows the order things were done in, whatever kind
// they are and whichever panel has the keys. Each editor keeps its own
// history (the engine's clips and notes, the automation lanes, each track's
// devices...) and says how many steps it ever took; this list says in which
// order they came, and which of them to take back next.
//   watch(): once a frame, no gesture in progress: the steps taken since are
//   one step of the session (clips of both kinds dragged together, a device
//   put with its cables).
//   run(): takes the last one back (or does it again), through the editor
//   that made it. One its editor no longer has (its history is shorter, was
//   cleared, or was used by a button of its own) is dropped for the next.

namespace cydaw::v2 {

class EditOrder final {
public:
    enum class Kind { removedTrack, arrangement, midiClips, notes, automation, launcherSlots, launcherAudio, masterClip, graph };
    struct Source {
        Kind kind {};
        // A graph's: its track (Studio::routingKey), its pad's own number
        // (RackPadState::serial: the pads move when one goes).
        std::uint64_t key {};
        int pad { -1 };
        [[nodiscard]] auto operator<=>(const Source&) const = default;
    };
    // How many steps each editor ever took (undoing takes none away).
    using Counts = std::map<Source, std::uint64_t>;

    // Another project: nothing before now can be taken back.
    void reset(const Counts& now)
    {
        known_ = now;
        undo_.clear();
        redo_.clear();
    }

    void watch(const Counts& now)
    {
        Group group;
        for (const auto& [source, count] : now) {
            const auto [known, added] = known_.try_emplace(source, count);
            if (added)
                continue;
            if (count < known->second)
                forget(source);
            else
                group.insert(group.end(), static_cast<std::size_t>(std::min<std::uint64_t>(count - known->second, 64)), source);
            known->second = count;
        }
        if (group.empty())
            return;
        undo_.push_back(std::move(group));
        if (undo_.size() > maximumSteps)
            undo_.erase(undo_.begin());
        redo_.clear();
    }

    // `act` takes one step of that editor back (or does it again) and says
    // whether it did; `count` counts the steps again afterwards. What was
    // done, empty when nothing was left to.
    std::vector<Source> run(const bool redo, const std::function<bool(const Source&)>& act, const std::function<Counts()>& count)
    {
        auto& from = redo ? redo_ : undo_;
        auto& to = redo ? undo_ : redo_;
        Group done;
        while (done.empty() && !from.empty()) {
            auto group = std::move(from.back());
            from.pop_back();
            // Taken back in the reverse order, done again in that order.
            if (!redo)
                std::reverse(group.begin(), group.end());
            for (const auto& source : group)
                if (act(source))
                    done.push_back(source);
            if (!redo)
                std::reverse(done.begin(), done.end());
        }
        if (!done.empty())
            to.push_back(done);
        for (const auto& [source, value] : count()) {
            const auto known = known_.find(source);
            if (known != known_.end() && value < known->second)
                forget(source);
            known_[source] = value;
        }
        return done;
    }

    // A scoped command has already taken exactly one step in its editor.
    // Move just that entry, leaving any other editors in the group alone.
    void moved(const Source& source, const bool redo)
    {
        auto& from = redo ? redo_ : undo_;
        auto& to = redo ? undo_ : redo_;
        for (auto group = from.end(); group != from.begin();) {
            --group;
            const auto entry = std::find(group->begin(), group->end(), source);
            if (entry == group->end())
                continue;
            group->erase(entry);
            if (group->empty())
                from.erase(group);
            break;
        }
        to.push_back({ source });
        if (to.size() > maximumSteps)
            to.erase(to.begin());
    }

    // Whether the next step to take back (or do again) is one of that editor.
    [[nodiscard]] bool nextIs(const bool redo, const Kind kind) const
    {
        const auto& from = redo ? redo_ : undo_;
        return !from.empty() && std::ranges::any_of(from.back(), [kind](const auto& source) { return source.kind == kind; });
    }

    [[nodiscard]] bool canUndo() const noexcept { return !undo_.empty(); }
    [[nodiscard]] bool canRedo() const noexcept { return !redo_.empty(); }

private:
    using Group = std::vector<Source>;
    static constexpr std::size_t maximumSteps = 512;

    // An editor started over: its steps from before are not there any more.
    void forget(const Source& source)
    {
        for (auto* list : { &undo_, &redo_ }) {
            for (auto& group : *list)
                std::erase(group, source);
            std::erase_if(*list, [](const Group& group) { return group.empty(); });
        }
    }

    Counts known_;
    std::vector<Group> undo_;
    std::vector<Group> redo_;
};

} // namespace cydaw::v2
