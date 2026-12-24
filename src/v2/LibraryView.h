#include <cydaw/base/FileDialog.h>
#include <cydaw/base/Text.h>
#pragma once

#include "LibraryActions.h"
#include "LibraryAudition.h"
#include "LibraryCatalog.h"
#include "SampleCatalog.h"
#include "SampleLibrary.h"
#include "UiState.h"

#include <imgui.h>

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

// CyDAW's library: one, in three shapes. The large window and the panel on
// the right of the studio are the same view — the same place, search, filters
// and selection, laid out wide or narrow — and the small list a "+" opens is
// the same catalogue reduced to what can go there. Everywhere the same
// gestures: a click chooses and listens, a double click (or Enter) loads
// where it says, a drag puts it where it is dropped, a right click shows all
// that can be done.

namespace cydaw::v2 {

class Studio;
class ImGuiHost;
struct LibraryHub;

class LibraryView final {
public:
    using Item = LibraryCatalog::Item;
    using Kind = library::Kind;
    enum class Shape { large, narrow };

    // Where one is in the library: everything, the favourites, what was used
    // last, a kind (one of its branches; for the sounds a family, then one of
    // its categories), a folder of the disk.
    struct Where {
        enum class Section { all, favourites, recent, kind, folder };
        Section section { Section::all };
        Kind kind { Kind::sound };
        cydaw::base::Text branch;
        cydaw::base::Text sub;
        [[nodiscard]] bool operator==(const Where&) const = default;
    };

    LibraryView(Studio& studio, UiState& state, ImGuiHost& host, LibraryHub& hub);
    ~LibraryView();

    // Its content, in the window or the panel already begun.
    // `corner`: what the search leaves free at the right of the first line.
    void draw(Shape shape, float corner = 0.0f);

    void go(const Where& where, bool keepFilters = false);
    [[nodiscard]] const Where& where() const noexcept { return where_; }
    void select(const std::string& id, bool scroll = true);
    [[nodiscard]] const std::string& selected() const noexcept { return selected_; }
    void setText(const cydaw::base::Text& text, bool byMeaning);
    void setInstalledOnly(bool on);
    void setItemFilters(std::set<cydaw::base::Text> origins, std::set<cydaw::base::Text> devices);
    // The sounds' facets (SampleCatalog::Facet), their values by key.
    void setSoundFilters(const std::vector<std::pair<int, cydaw::base::TextList>>& chosen);
    void setSoundSort(int column, bool ascending);
    // The sounds of one source ("bank:vcsl"), of all the banks ("banks") or
    // all the folders ("folders"); empty: all of them.
    void setSoundSource(const cydaw::base::Text& source);
    // Fewer things than the place has (a command's); gone with the place.
    void setScope(std::function<bool(const Item&)> scope);
    void focusSearch() noexcept { focusSearch_ = true; }
    void showSimilar(const cydaw::base::Text& path);
    // Listens to what is chosen, or stops.
    void listen();
    void stopListening();
    // What a double click does (0), or another of its choices.
    bool loadSelected(int choice = 0);

    struct Probe {
        cydaw::base::Text place; // "all", "favourites", "recent", "folder", a kind's key
        cydaw::base::Text branch;
        cydaw::base::Text sub;
        int rows {};
        int total {};
        double queryMs {};
        double buildMs {};
        double extractMs {};
        std::vector<std::pair<cydaw::base::Text, std::vector<std::pair<cydaw::base::Text, int>>>> facets;
        std::vector<std::string> ids; // the first rows'
        cydaw::base::TextList names;
        std::vector<Item> items;      // the rows that are not sounds
        cydaw::base::Text action;     // what a double click on the chosen one does
        cydaw::base::Text refused;
        cydaw::base::TextList choices;
        std::vector<std::pair<std::string, int>> branches; // the tree's counts
        cydaw::base::Text listening;  // "idle", "loading", "playing", "failed"
        cydaw::base::Text error;
        double listenMs {};           // putting the last one together
    };
    [[nodiscard]] Probe probe(int limit = 100'000);

    // ---- Shared with the small list ------------------------------------------------
    // The state of a thing at the end of its row ("↓ 486 MB"), and its colour.
    [[nodiscard]] static cydaw::base::Text stateText(const Item& item);
    // A row's star; true when pressed.
    static bool star(bool on);
    // The things to do that go with a kind and not with one element: folders,
    // the workshop, a file opened. In a menu already open.
    void placeMenu(std::optional<Kind> kind, const std::optional<TrackRef>& track);
    void actionMenu(const Item& item);
    // The questions asked before something is removed or renamed (once a frame).
    void drawQuestions();

private:
    friend struct LibraryHub;

    struct Row {
        enum Type { heading, item, sound };
        Type type { item };
        Kind kind { Kind::sound };
        int index {}; // of the item, of the sound
        int count {}; // a heading's
    };
    enum Column : int { cStar, cName, cShape, cKind, cCategory, cGroup, cDevice, cOrigin, cType, cLength, cTempo, cKey, cChannels, cRate,
                        cRange, cState, cScore, columnTotal };

    void update();
    void query();
    void countBranches();
    void takeAnswer();
    void drawSearch(Shape shape, float corner);
    void drawMeaningLine();
    void drawTree();
    void drawPlace(Shape shape);
    bool drawFilters(bool inPopup);
    bool filterValues(const char* id, const std::vector<std::pair<cydaw::base::Text, int>>& values, std::set<cydaw::base::Text>& chosen);
    bool soundFacetValues(int facet);
    void clearFilters();
    [[nodiscard]] int activeFilters() const;
    void drawList(Shape shape, ImVec2 size);
    void drawCell(const Row& row, int column, float width);
    void rowMenu(const Row& row);
    void clicked(const Row& row, bool twice);
    void walk(const Shape shape, bool inWindow);
    void drawDetails(ImVec2 size);
    void drawSoundDetails(const SampleCatalog::Item& sound);
    void drawItemDetails(const Item& item);
    void drawListening(const Item* item, const SampleCatalog::Item* sound, float height);
    void drawChoices(const std::vector<LibraryActions::Choice>& choices, const Item* item, const cydaw::base::Text& sound);
    void drawStrip();
    void drawFoot();
    void drawActivity(float width);
    void soundMenu(const cydaw::base::Text& path);
    void categoryMenu(const app::SampleRecord& record);
    void run(const Item& item, const LibraryActions::Choice& choice);
    void runSound(const cydaw::base::Text& path, const LibraryActions::Choice& choice);
    void addFolder();
    [[nodiscard]] const Item* itemOf(const std::string& id) const;
    [[nodiscard]] const SampleCatalog::Item* soundOf(const std::string& id) const;
    [[nodiscard]] std::string idOf(const Row& row) const;
    [[nodiscard]] cydaw::base::Text placeTitle() const;
    [[nodiscard]] bool showsSounds() const;
    // What the place shows is still being read.
    [[nodiscard]] bool reading() const;

    Studio& studio_;
    UiState& state_;
    ImGuiHost& host_;
    LibraryHub& hub_;

    Where where_;
    char search_[200] {};
    bool installedOnly_ {};
    std::set<cydaw::base::Text> origins_;
    std::set<cydaw::base::Text> devices_;
    std::string selected_;
    std::function<bool(const Item&)> scope_;
    // A source asked before the sounds were read.
    cydaw::base::Text wantedSource_;
    // The view was asked something: the sounds are read for it (a panel left
    // alone in an automated session starts nothing).
    bool wanted_ {};

    // ---- What is shown
    std::shared_ptr<const LibraryCatalog::Data> items_;
    std::shared_ptr<const SampleCatalog::Data> sounds_;
    LibraryCatalog::Result itemResult_;
    SampleCatalog::Query soundQuery_;
    SampleCatalog::Result soundResult_;
    LibraryCatalog::Sort itemSort_ { LibraryCatalog::Sort::relevance };
    bool itemAscending_ { true };
    std::vector<Row> rows_;
    int selectedRow_ { -1 };
    int shownRows_ {}; // without the headings
    bool dirty_ { true };
    int seenRevision_ { -1 };
    double queryMs_ {};
    // Things per kind, per branch ("preset/bass"), as the tree shows them.
    std::map<std::string, int> counts_;
    std::set<std::string> open_;
    bool scrollTo_[2] {};
    bool focusSearch_ {};
    bool reloadSearch_ {}; // written by a command, a button
    bool searchActive_ {};
    bool seek_ {}; // the chosen one was not picked in the list: go where it is
    bool walked_ {}; // the arrows went through the answers of what is typed
    bool sortToTable_ {};
    int tableFrames_ {};

    // ---- By meaning (SemanticSearch)
    bool meaning_ {};
    bool meaningPending_ {};
    double editedAt_ {};
    cydaw::base::Text meaningAsked_;
    cydaw::base::Text meaningEnglish_;
    cydaw::base::Text similarTo_;
    cydaw::base::Text meaningError_;
    std::vector<std::pair<cydaw::base::Text, float>> meaningHits_;

    // ---- Listening
    double listenAt_ {}; // a row reached with the arrows: once they stop
    std::string shapeOf_;
    std::vector<std::uint8_t> shape_; // what was heard, as it plays

    // ---- Questions
    std::string removing_;
    std::string renaming_;
    char newName_[160] {};
    bool ask_ {};
    // The shape being drawn, the one a question was asked in.
    Shape drawing_ { Shape::large };
    Shape askedIn_ { Shape::large };
    std::unique_ptr<cydaw::base::FileDialog> chooser_;
};

// The small list (UiState::LibraryPick).
class LibraryPicker final {
public:
    using Item = LibraryCatalog::Item;
    using Kind = library::Kind;

    LibraryPicker(Studio& studio, UiState& state, ImGuiHost& host, LibraryHub& hub);
    // Once a frame, outside any window.
    void draw();
    [[nodiscard]] bool open() const noexcept { return open_; }
    // What it chooses for, in words.
    [[nodiscard]] cydaw::base::Text title() const;

    struct Probe {
        bool open {};
        int rows {};
        cydaw::base::Text action;
        cydaw::base::TextList names;
    };
    [[nodiscard]] Probe probe() const;

private:
    void begin(const UiState::LibraryPick& pick);
    void query();
    void drawItem(const Item& item, bool flat);
    bool load(const Item& item);

    Studio& studio_;
    UiState& state_;
    ImGuiHost& host_;
    LibraryHub& hub_;
    bool open_ {};
    bool opening_ {};
    ImVec2 at_ {};
    UiState::LibraryPick pick_;
    LibraryActions::Place place_;
    std::uint64_t serial_ {}; // of the tracks, as it opened
    std::function<bool(const Item&)> scope_;
    char search_[160] {};
    int kind_ { -1 };
    bool favouritesOnly_ {};
    bool focus_ {};
    bool dirty_ { true };
    int seenRevision_ { -1 };
    std::shared_ptr<const LibraryCatalog::Data> items_;
    LibraryCatalog::Result result_;
    std::array<int, library::kindCount> kindCounts_ {};
    std::string selected_;
    bool scroll_ {};
};

// Inside a drag and drop target: a thing of the library let go there is put
// at `place` once the frame's panels are drawn. True when it was.
bool acceptLibraryDrop(UiState& state, const LibraryActions::Place& place);
// The same over a part of a panel drawn already.
bool acceptLibraryDropOver(UiState& state, ImVec2 min, ImVec2 max, const LibraryActions::Place& place);

// What the shapes share, made by the first of them.
struct LibraryHub final : private app::SampleLibrary::Listener {
    LibraryHub(Studio& studio, UiState& state, ImGuiHost& host, SampleCatalog& sounds);
    ~LibraryHub() override;
    // The state's one, made when there is none.
    static std::shared_ptr<LibraryHub> of(Studio& studio, UiState& state, ImGuiHost& host, SampleCatalog& sounds);

    // Once a frame, whichever shape is drawn first.
    void tick();
    void openLarge();

    Studio& studio;
    UiState& state;
    ImGuiHost& host;
    SampleCatalog& sounds;
    LibraryCatalog catalog;
    LibraryAudition audition;
    LibraryActions actions;
    LibraryView view;
    LibraryPicker picker;
    // Kept from one session to the next.
    bool listenOnClick { true };
    // What the large window was opened to choose for: it closes once chosen,
    // unless kept open.
    bool choosing {};
    bool keepOpen {};
    int ticked { -1 };
    // Dropped somewhere this frame (acceptLibraryDrop).
    std::optional<std::pair<std::string, LibraryActions::Place>> dropped;

private:
    void sampleLibraryChanged(bool structure) override;
    void sampleLibraryProgress() override;
    std::shared_ptr<int> alive_ { std::make_shared<int>(0) };
};

} // namespace cydaw::v2
