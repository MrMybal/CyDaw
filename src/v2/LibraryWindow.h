#pragma once

#include "LibraryView.h"

#include <memory>
#include <string>

// The library, large (F9, Affichage › Bibliothèque, the panel's ⤢, "Voir dans
// la bibliothèque" of a small list): LibraryView in a window of the studio's,
// or out of it, as large as wanted. Opened to choose something for a place
// (a card's side, a pad), it says which and closes once that is done, unless
// kept open. The small list itself is drawn from here too: it opens over any
// panel.

namespace cydaw::v2 {

class LibraryWindow final {
public:
    LibraryWindow(Studio& studio, UiState& state, ImGuiHost& host, SampleCatalog& catalog);
    ~LibraryWindow();
    void draw();
    // The library_window command: what is asked of it done, what it shows said.
    [[nodiscard]] cydaw::base::Value control(const cydaw::base::Value& request);
    [[nodiscard]] LibraryHub& hub() noexcept { return *hub_; }
    [[nodiscard]] double frameMs() const noexcept { return frameMs_; }

private:
    [[nodiscard]] float drawHeader();
    void close();

    Studio& studio_;
    UiState& state_;
    ImGuiHost& host_;
    std::shared_ptr<LibraryHub> hub_;
    std::string windowId_;
    bool maximised_ {};
    bool shown_ {};
    int loaded_ {};
    double frameMs_ {};
    double slowestMs_ {};
};

} // namespace cydaw::v2
