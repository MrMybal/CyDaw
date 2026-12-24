#include "BrowserView.h"

#include "ImGuiHost.h"

namespace cydaw::v2 {

using cydaw::base::Text;

BrowserView::BrowserView(Studio& studio, UiState& state, ImGuiHost& host, SampleCatalog& catalog)
    : host_(host), hub_(LibraryHub::of(studio, state, host, catalog))
{
}

BrowserView::~BrowserView() = default;

void BrowserView::draw()
{
    hub_->view.draw(LibraryView::Shape::narrow);
}

void BrowserView::browse(const Text& query, const bool semantic, const Text& family, const Text& category, const Text& source)
{
    LibraryView::Where where;
    if (source.startsWith("folder:")) {
        where.section = LibraryView::Where::Section::folder;
        where.branch = source;
    } else {
        where.section = LibraryView::Where::Section::kind;
        where.kind = library::Kind::sound;
        where.branch = family;
        where.sub = category;
        // A category alone: in its family.
        if (family.isEmpty() && category.isNotEmpty())
            if (const auto* info = app::SampleLibrary::categoryInfo(category))
                where.branch = info->family;
    }
    auto& view = hub_->view;
    view.go(where);
    view.setText(query, semantic);
    view.setSoundSource(source.isEmpty() || source.startsWith("folder:")                               ? Text()
                        : source.startsWith("bank:") || source == "banks" || source == "folders" ? source
                                                                                                  : "bank:" + source);
    host_.wake();
}

void BrowserView::selectSample(const cydaw::base::File& file)
{
    LibraryView::Where where;
    where.section = LibraryView::Where::Section::kind;
    where.kind = library::Kind::sound;
    auto& view = hub_->view;
    view.go(where);
    view.setText({}, false);
    view.setSoundFilters({});
    view.select("sound:" + file.getFullPathName().toStdString());
    host_.wake();
}

} // namespace cydaw::v2
