#pragma once

#include "LibraryView.h"

#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>

#include <memory>

// The browser, at the right of the studio: the library, narrow. The same
// place, search, filters and selection as the large window (LibraryWindow),
// one under the other instead of side by side.

namespace cydaw::v2 {

class BrowserView final {
public:
    BrowserView(Studio& studio, UiState& state, ImGuiHost& host, SampleCatalog& catalog);
    ~BrowserView();
    void draw();
    // The sounds in front with this file selected (control port).
    void selectSample(const cydaw::base::File& file);
    // The sounds in front showing a search and a filter (control port).
    void browse(const cydaw::base::Text& query, bool semantic, const cydaw::base::Text& family, const cydaw::base::Text& category,
                const cydaw::base::Text& source);

private:
    ImGuiHost& host_;
    std::shared_ptr<LibraryHub> hub_;
};

} // namespace cydaw::v2
