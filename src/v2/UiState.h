#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cydaw/integration/AudioFiles.h>
#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#pragma once

#include "StudioTypes.h"


#include <array>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <algorithm>
#include <initializer_list>
#include <vector>

// What the panels share: the selection, the views' zoom and scroll, the
// clip shown in the editor, the waveforms already read.

namespace cydaw::v2 {

struct LibraryHub;

struct ClipRef {
    TrackRef track;
    std::uint64_t clipId {};
    // An audio track's launcher clip has no id: its slot's scene (-1: a clip
    // of the arrangement, or any MIDI clip).
    int scene { -1 };

    [[nodiscard]] bool operator==(const ClipRef& other) const noexcept
    {
        return track == other.track && clipId == other.clipId && scene == other.scene;
    }
    [[nodiscard]] bool launcherAudio() const noexcept { return scene >= 0 && !track.midi; }
};

// Drag-and-drop payload carrying a file path between panels.
inline constexpr const char* kFilePayload = "CYDAW_FILE";
// A launcher clip being dragged: its slot (a SlotRef).
inline constexpr const char* kLauncherClipPayload = "CYDAW_LAUNCHER_CLIP";

enum class Panel { none, arrangement, launcher, devices, graph, mixer, editor, browser, inspector, workshop, routing, dj,
                   foundry, cinema, processing };

// What the whole window is for: the studio (tracks, arrangement, launcher,
// their panels), the DJ mix, the Foundry (sound files edited), the VST
// workshop. The modes but the studio take the whole window.
enum class AppMode { studio, dj, foundry, workshop, cinema, processing };

// What the device workshop is asked to open (a track's device, a file of My
// devices, a new device). It asks first when the device it holds is not
// saved.
struct WorkshopRequest {
    enum class Kind { trackDevice, file, newEffect, newInstrument };
    Kind kind { Kind::trackDevice };
    TrackRef track;
    std::uint64_t nodeId {}; // 0 with a MIDI track: its instrument
    cydaw::base::File file;
    int inputChannels { 2 };  // a new effect's widths
    int outputChannels { 2 };
};

// A device's display shown large in a window of its own: the track, the
// card, which of its displays.
struct ExpandedPane {
    TrackRef track;
    std::uint64_t nodeId {};
    // The display shown large; -1: all of them at once (a device with
    // several opens on that).
    int pane {};
    // Asked once: out of the studio's window, a window of its own on the
    // desktop (as a plug-in's).
    bool detach {};
    // Asked once: to the front.
    bool focus { true };
};

// A device's window, as a plugin's: the card of a graph (0: the track's
// whole graph, an instrument's).
struct PluginWindow {
    TrackRef track;
    std::uint64_t nodeId {};
    [[nodiscard]] bool operator==(const PluginWindow& other) const noexcept
    {
        return track == other.track && nodeId == other.nodeId;
    }
};

// A right click asking for a menu: a track's, or a launcher slot's.
struct ContextRequest {
    // outputs: a track's outputs and sends, to edit.
    enum class Kind { track, launcherSlot, outputs };
    Kind kind { Kind::track };
    TrackRef track;
    int scene { -1 };
};

// A slot of the launcher: a track's cell in a scene (a clip or empty).
struct SlotRef {
    TrackRef track;
    int scene {};
    [[nodiscard]] bool operator==(const SlotRef& other) const noexcept
    {
        return track == other.track && scene == other.scene;
    }
};

struct UiState {
    // The library's loops heard at the project's tempo (stretched, in step
    // with the transport), not as they are.
    bool auditionAtTempo { true };
    std::optional<TrackRef> selectedTrack;
    // The cards whose list of values is open (the track's routing key, the
    // card's node id).
    std::set<std::pair<std::uint64_t, std::uint64_t>> valueLists;
    // The same for a plug-in's card (the track's routing key, its place).
    std::set<std::pair<std::uint64_t, std::size_t>> pluginValueLists;
    // The cards whose modulators show, a column at their left (the same
    // keys), each one's modulator whose settings show, and the modulator
    // whose arrow is armed (the track's key, its node): a knob's drag then
    // sets its amount instead of turning the knob.
    std::set<std::pair<std::uint64_t, std::uint64_t>> modulatorColumns;
    std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint64_t> shownModulator;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> armedModulator;
    // Each container's branch shown after it (the track's key, its head).
    std::map<std::pair<std::uint64_t, std::uint64_t>, int> containerBranch;
    std::vector<ClipRef> selectedClips;
    // A clip's menu asked for the processing window (Traitements) on it.
    std::optional<ClipRef> processingRequest;
    // The launcher's slots picked (a click; Ctrl or Shift adds): what its
    // menu and Ctrl+E act on.
    std::vector<SlotRef> selectedSlots;
    [[nodiscard]] bool isSlotSelected(const SlotRef& slot) const
    {
        return std::find(selectedSlots.begin(), selectedSlots.end(), slot) != selectedSlots.end();
    }
    std::optional<ClipRef> editedClip;
    // The master's launcher clip open in the editor (its scene), when no
    // track's clip is: the one opened last wins.
    std::optional<int> editedMasterScene;
    // The audio editor's face asked for (0 sample, 1 takes, 2 stretch; -1
    // none): taken by the editor at its next frame.
    int audioEditorFace { -1 };
    Panel focused { Panel::arrangement };
    std::optional<WorkshopRequest> workshopRequest;
    std::optional<ContextRequest> contextRequest;
    // The window's mode. The Plugin workshop: the whole window builds devices
    // (graph, its tools, the plugin export); no tracks, no arrangement.
    AppMode mode { AppMode::studio };
    // Kept separately for Studio, DJ and Foundry; the workshop has its own layout.
    std::array<bool, 6> bottomPanelsVisible { true, true, true, true, true, true };
    [[nodiscard]] bool bottomPanelVisible() const noexcept
    {
        return mode != AppMode::workshop && bottomPanelsVisible[static_cast<std::size_t>(mode)];
    }
    void setBottomPanelVisible(bool visible) noexcept
    {
        if (mode != AppMode::workshop)
            bottomPanelsVisible[static_cast<std::size_t>(mode)] = visible;
    }
    static bool isBottomPanel(Panel panel) noexcept
    {
        return panel == Panel::devices || panel == Panel::graph || panel == Panel::mixer
            || panel == Panel::routing || panel == Panel::editor;
    }
    [[nodiscard]] bool inWorkshop() const noexcept { return mode == AppMode::workshop; }
    // A sound file asked open in the Foundry; a file asked loaded on a deck
    // of the DJ mix (-1: the first free).
    std::optional<cydaw::base::File> foundryOpen;
    std::optional<std::pair<int, cydaw::base::File>> djLoad;
    // Asks a panel to come to the front (set by one panel, honoured by the
    // frame).
    Panel bringToFront { Panel::none };
    // The audio settings asked open on the card's inputs and outputs, or
    // closed (a bus's effects picked from them, to edit in the panels).
    bool openSoundCard {};
    bool closeAudioSettings {};
    // The sound banks' window shown; the locations asked open.
    bool showBanks {};
    bool showJsfx {};
    cydaw::base::File jsfxFileToOpen;
    // The colour themes' window.
    bool showThemes {};
    // Several instruments' windows open at once (one each), or one at a
    // time (opening another closes the last): Options, kept in the settings.
    bool manyInstrumentWindows { true };
    std::string deviceWindowNamespace;
    // A rack's pad opened in the device panel (its instrument and effects):
    // its track, its index.
    std::optional<std::pair<TrackRef, int>> openRackPad;
    // A hybrid audio track whose instrument (its companion's chain, which
    // plays its MIDI clips) the device panel shows.
    std::optional<TrackRef> openCompanion;
    bool openLocations {};
    // The semantic sound search's window (its models, licences, index).
    bool showSemantic {};
    // The library's big window: shown, brought to the front, taken out of the
    // studio's window; a kind it is asked to show (library::Kind, -1: none).
    bool showLibrary {};
    // The graph editor shows the selected track's modulation graph, not its
    // sound's.
    bool graphShowsModulation {};
    int libraryKind { -1 };
    std::set<std::uint64_t> clipReferences;
    bool libraryFocus {};
    bool libraryDetach {};
    // The library's small list asked open under the pointer (a "+", a pad, a
    // new track): only what can go there. None of the places: a new track.
    struct LibraryPick {
        enum class For { device, instrument, pad };
        For what { For::device };
        std::optional<TrackRef> track;
        std::uint64_t before {};                             // a card of the track
        std::optional<std::pair<std::uint64_t, int>> branch; // of a container
        std::optional<std::size_t> pad;                      // of a drum machine, a layer
        int note { -1 };                                     // a pad to be made there
        bool layer {};                                       // a layer to be made
        // A Replacer's head: the instrument is its own.
        std::uint64_t replacer {};
    };
    std::optional<LibraryPick> libraryPick;
    // What a preset list (a card's, in an exported plug-in too) asks of the
    // library when there is one: the favourites, a device's presets shown.
    struct LibraryHooks {
        std::function<bool(const std::string& id)> favourite;
        std::function<void(const std::string& id, bool favourite)> setFavourite;
        std::function<void(const cydaw::base::Text& device)> showPresets;
    };
    LibraryHooks libraryHooks;
    // The library its shapes share (LibraryView.h), kept by them.
    std::weak_ptr<LibraryHub> library;
    // A template chosen in the library: opened once the project is saved.
    cydaw::base::File templateToOpen;
    // The devices' displays open large, each in a window of its own: several
    // at once, as plug-ins' windows.
    std::vector<ExpandedPane> expandedPanes;
    // Opens one (or brings it to the front, on that display).
    void openExpandedPane(const ExpandedPane& wanted)
    {
        for (auto& open : expandedPanes)
            if (open.track == wanted.track && open.nodeId == wanted.nodeId) {
                open.pane = wanted.pane;
                open.focus = true;
                open.detach = open.detach || wanted.detach;
                return;
            }
        expandedPanes.push_back(wanted);
    }
    [[nodiscard]] bool expandedPaneOpen(const TrackRef& track, const std::uint64_t nodeId) const
    {
        return std::any_of(expandedPanes.begin(), expandedPanes.end(),
                           [&](const ExpandedPane& open) { return open.track == track && open.nodeId == nodeId; });
    }
    void closeExpandedPane(const TrackRef& track, const std::uint64_t nodeId)
    {
        std::erase_if(expandedPanes, [&](const ExpandedPane& open) { return open.track == track && open.nodeId == nodeId; });
    }
    // The sampler pane drawn last: files dropped from the system on it are
    // added to its card.
    struct SamplerDrop {
        TrackRef track;
        std::uint64_t nodeId {};
        float x0 {};
        float y0 {};
        float x1 {};
        float y1 {};
    };
    std::optional<SamplerDrop> samplerDrop;

    // Arrangement.
    double pixelsPerSecond { 48.0 };
    // The arrangement's vertical zoom: every track's height times this.
    float laneZoom { 1.0f };
    double scrollSeconds {};
    float scrollY {};
    double snapBeats { 1.0 };   // 0: off
    // The editors' magnets (their grids kept when off).
    bool arrangementSnap { true };
    bool pianoRollSnap { true };
    bool masterClipSnap { true };
    bool audioClipSnap { true };
    // The audio clip editor's automation lanes, as tall as dragged (dp; 0:
    // as tall as they need).
    float audioClipLanesHeight {};
    // The piano roll's velocity (or gain) lane, as tall as dragged (dp; 0:
    // its usual height).
    float velocityLaneHeight {};
    // A MIDI clip's automation, under it: shown, and as tall as dragged (dp;
    // 0: as tall as it needs).
    bool midiClipLanes { true };
    float midiClipLanesHeight {};
    // The pencil: a drag in those curves draws them.
    bool curvePencil {};
    // What the launcher shows, from its options' column (as Bitwig's): the
    // clips, then over each strip the devices, the sends, the inputs and
    // outputs.
    bool launcherShowClips { true };
    bool launcherShowDevices {};
    bool launcherShowSends {};
    bool launcherShowIo {};
    bool followPlayhead { true };

    // The question on screen (a popup that waits for an answer): said again
    // at each frame by whoever asks it, so that the control port reads it and
    // answers as a click on one of its buttons would.
    struct Question {
        cydaw::base::Text text;
        cydaw::base::TextList answers;
        int frame { -1 };
        cydaw::base::Text answer;
    };
    Question question;
    // A mode's effects have a state of their own: their questions are said in
    // the window's.
    UiState* asksThrough {};
    void ask(const cydaw::base::Text& text, std::initializer_list<const char*> answers, const int frame)
    {
        if (asksThrough != nullptr) {
            asksThrough->ask(text, answers, frame);
            return;
        }
        question.text = text;
        question.answers.clear();
        for (const auto* answer : answers)
            question.answers.add(answer);
        question.frame = frame;
    }
    [[nodiscard]] bool answered(const char* answer)
    {
        if (asksThrough != nullptr)
            return asksThrough->answered(answer);
        if (question.answer != answer)
            return false;
        question.answer.clear();
        return true;
    }
    // A track asked to be deleted (its menu, the Track menu): asked about
    // first, once for all the ways to ask it.
    std::optional<TrackRef> deleteTrackRequest;
    // A panel's undo (false) or redo (true) button: what Ctrl+Z does, and
    // whether there is something to do.
    std::optional<bool> undoRequest;
    bool canUndo {};
    bool canRedo {};

    // Status line: the last thing the interface has to say.
    cydaw::base::Text status;
    bool statusIsError {};
    double statusTime {};

    [[nodiscard]] bool isSelected(const ClipRef& clip) const
    {
        return std::find(selectedClips.begin(), selectedClips.end(), clip) != selectedClips.end();
    }
    void selectTrack(const TrackRef& track)
    {
        selectedTrack = track;
        pickedTracks = { track };
    }
    // Tracks picked together (Ctrl or Shift on their headers): what a group
    // gathers. The selected one is among them.
    std::vector<TrackRef> pickedTracks;
    void pickTrack(const TrackRef& track, const bool toggle)
    {
        const auto found = std::find(pickedTracks.begin(), pickedTracks.end(), track);
        if (toggle && found != pickedTracks.end()) {
            pickedTracks.erase(found);
            if (!pickedTracks.empty())
                selectedTrack = pickedTracks.back();
            return;
        }
        if (found == pickedTracks.end())
            pickedTracks.push_back(track);
        selectedTrack = track;
    }
    [[nodiscard]] bool isTrackPicked(const TrackRef& track) const
    {
        return std::find(pickedTracks.begin(), pickedTracks.end(), track) != pickedTracks.end();
    }
    // The device panel's catalogue asked open (the control port).
    bool openDeviceCatalogue {};
    // Where the next device chosen for a track goes: before that card (a
    // small "+" between two cards picked it). None: where it goes by itself.
    std::optional<std::pair<TrackRef, std::uint64_t>> deviceInsertBefore;
    // The devices' windows open (PluginWindows draws them).
    std::vector<PluginWindow> pluginWindows;
    void togglePluginWindow(const PluginWindow& window)
    {
        if (const auto found = std::find(pluginWindows.begin(), pluginWindows.end(), window); found != pluginWindows.end())
            pluginWindows.erase(found);
        else
            pluginWindows.push_back(window);
    }
    [[nodiscard]] bool pluginWindowOpen(const PluginWindow& window) const
    {
        return std::find(pluginWindows.begin(), pluginWindows.end(), window) != pluginWindows.end();
    }
    // A track removed: the later ones moved down, so what names tracks by
    // their place no longer names the same ones.
    void forgetTrackRefs()
    {
        selectedTrack.reset();
        pickedTracks.clear();
        selectedClips.clear();
        selectedSlots.clear();
        editedClip.reset();
        libraryPick.reset();
        expandedPanes.clear();
        deviceInsertBefore.reset();
        pluginWindows.clear();
    }
};

// Peaks of audio files, read in the background and drawn per pixel.
class WaveformPeaks final {
public:
    struct Data {double rate=0;int channels=0;std::vector<std::vector<std::pair<float,float>>> peaks;};
    std::atomic<std::shared_ptr<const Data>> data;std::atomic<bool> loaded{false};
    bool isFullyLoaded()const{return loaded.load(std::memory_order_acquire);}
    double getTotalLength()const{auto d=data.load();return d&&!d->peaks.empty()?double(d->peaks[0].size()*128)/d->rate:0;}
    int getNumChannels()const{auto d=data.load();return d?d->channels:0;}
    void getApproximateMinMax(double start,double end,int channel,float& low,float& high)const;
};
class WaveformCache final {
public:
    explicit WaveformCache(cydaw::audio::AudioFormatManager& formats);
    ~WaveformCache();

    [[nodiscard]] WaveformPeaks* get(const cydaw::base::File& file);
    [[nodiscard]] bool anyLoading() const;
    void clear();

private:
    cydaw::audio::AudioFormatManager& formats_;
    struct Job {base::File file;std::shared_ptr<WaveformPeaks> target;};
    std::mutex jobMutex_;std::condition_variable jobReady_;std::deque<Job> jobs_;bool stopping_=false;
    std::array<std::thread,2> workers_;
    void run();
    std::map<cydaw::base::Text, std::shared_ptr<WaveformPeaks>> thumbnails_;
    // Whether each file is there, and when the disk was last asked (ms).
    std::map<cydaw::base::Text, std::pair<double, bool>> present_;
};

} // namespace cydaw::v2
