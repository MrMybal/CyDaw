#include <cydaw/base/File.h>
#pragma once

#include "Presets.h"
#include "DeviceHost.h"
#include "UiState.h"

#include <imgui.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

// The presets of anything with settings, from a button on it (a device card,
// a plug-in, a track's chain) or a bar (a device's window): the list, CyDAW's
// then the person's, searched, by category (an instrument's basses, pads…),
// the library's favourites first when asked; a click tries one on the spot
// (one undo step for a card), Escape puts back what was there; the previous
// and the next; the current state saved under a name (a name already
// there is replaced); a preset renamed, removed (to the recycle bin), its
// folder opened. A plug-in's own programs (its factory presets) come first,
// when it has some.

namespace cydaw::v2 {

class PresetMenu final {
public:
    using Capture = std::function<cydaw::base::Value()>;
    using Apply = std::function<bool(const cydaw::base::Value&, cydaw::base::Text&)>;
    // A hosted plug-in's own programs: listed (with the current one) when
    // the list opens, one chosen. Any list of that kind (a track's factory
    // chains) under its own heading.
    struct Programs {
        std::function<bool(cydaw::base::TextList&, int&)> list;
        std::function<bool(int, cydaw::base::Text&)> select;
        const char* heading {};
    };

    PresetMenu(DeviceHost& studio, UiState& state);
    // An icon button opening the presets of `holder` (`tip`: what it is,
    // when not a card's presets).
    void button(const char* id, const PresetHolder& holder, const Capture& capture, const Apply& apply,
                ImVec2 size, const Programs* programs = nullptr, const char* tip = nullptr);
    // A bar: previous, the current name (opening the list), next, save.
    void bar(const char* id, const PresetHolder& holder, const Capture& capture, const Apply& apply, float width,
             const Programs* programs = nullptr);

private:
    void popup(const char* id, const PresetHolder& holder, const Capture& capture, const Apply& apply,
               const Programs* programs);
    void open(const char* id, const PresetHolder& holder, const Capture& capture, const Programs* programs);
    bool load(const presets::Entry& entry, const PresetHolder& holder, const Apply& apply);
    void step(int direction, const PresetHolder& holder, const Apply& apply, bool shown = false);
    // Its presets, read again once one was saved or removed.
    void refresh(const PresetHolder& holder, bool force);
    [[nodiscard]] bool shows(std::size_t entry) const;
    [[nodiscard]] std::string favouriteId(const presets::Entry& entry, const PresetHolder& holder) const;
    void report(const cydaw::base::Text& text, bool error);

    DeviceHost& studio_;
    UiState& state_;
    char search_[128] {};
    char name_[128] {};
    char newName_[128] {};
    cydaw::base::Text renaming_;
    cydaw::base::Text removing_;
    cydaw::base::TextList programNames_; // the open list's plug-in programs
    int programCurrent_ { -1 };
    // The open list: its entries, each one's branch, what filters them.
    std::vector<presets::Entry> entries_;
    std::vector<cydaw::base::Text> branches_;
    cydaw::base::Text entriesOf_;
    int generation_ { -1 };
    double readAt_ {};
    cydaw::base::Text branch_;
    bool favouritesOnly_ {};
    // What was there as the list opened: Escape puts it back.
    cydaw::base::Value before_;
    cydaw::base::Text beforeName_;
    bool tried_ {};
    bool saving_ {};
    // Whether the preset last loaded in each holder was one of CyDAW's.
    std::map<cydaw::base::Text, bool> loadedFactory_;
    bool scrollToCurrent_ {};
};

} // namespace cydaw::v2
