#include <cydaw/base/Text.h>
#pragma once

#include "ClipWindow.h"
#include "CurveEditor.h"
#include "DeviceVisuals.h"
#include "Studio.h"
#include "UiState.h"

#include <imgui.h>
#include <imgui_internal.h>

// The arrangement: compact track headers, the ruler, the clips with their
// waveforms or notes, the playhead and the loop. Clips are moved, trimmed,
// split, duplicated and deleted directly; the wheel scrolls, Ctrl+wheel zooms
// around the pointer.

namespace cydaw::v2 {

class ImGuiHost;

class ArrangementView final {
public:
    ArrangementView(Studio& studio, UiState& state, WaveformCache& waveforms, ImGuiHost& host);

    void draw();
    // Files dropped on the window, at a point of the screen.
    bool dropFiles(const cydaw::base::TextList& files, ImVec2 screenPoint);

    // Commands the menus and shortcuts call.
    void deleteSelection();
    void duplicateSelection();
    void splitSelectionAtPlayhead();
    void selectAll();
    // The picked clips, of both kinds and any tracks, kept to be put
    // elsewhere: at the playhead (or `at`) on the selected track and those
    // under it, with the times and the tracks between them they had. A
    // missing track is made.
    bool copySelection();
    void cutSelection();
    void paste(std::optional<double> at = std::nullopt);
    [[nodiscard]] bool canPaste() const noexcept { return !clipboard_.empty(); }
    // For the control port: the same on clips it names ({action, clips, track,
    // at, edge}); its answer, or a string saying what failed.
    [[nodiscard]] cydaw::base::Value command(const cydaw::base::Value& request);
    void zoom(float factor, std::optional<float> anchorX = std::nullopt);
    void zoomToFit();
    // Automation edits have their own history, MIDI clips moved, duplicated,
    // deleted, cut or made in the arrangement theirs (the engine's
    // arrangement history keeps audio clips only): the last one taken back or
    // done again, whether there was one. Which history comes next is
    // EditOrder's to know: how many steps each ever took.
    bool undoAutomation();
    bool redoAutomation();
    bool undoMidiClips();
    bool redoMidiClips();
    [[nodiscard]] std::uint64_t automationSteps() const noexcept { return automationSteps_; }
    [[nodiscard]] std::uint64_t midiClipSteps() const noexcept { return midiClipSteps_; }

private:
    struct ClipHit {
        ClipRef ref;
        ImVec2 min;
        ImVec2 max;
        double startSeconds {};
        double durationSeconds {};
        bool midi {};
    };
    // How the lane shown under a track maps its values to the band's height.
    struct LaneScale {
        // The volume, in dB; otherwise a parameter of the track's graph.
        bool volume { true };
        cydaw::base::Text label;
        visual::Param parameter;
    };
    struct LaneHit {
        TrackRef track;
        float top {};
        float bottom {};
        float clipBottom {};   // the automation band starts here when shown
        bool automation {};
        // The lane shown: empty for the volume, else a parameter's binding.
        cydaw::base::Text lane;
        LaneScale scale;
    };
    enum class Drag { none, move, trimLeft, trimRight, loopRight, loopLength, slide, stretchLeft, stretchRight, fadeIn, fadeOut, seek,
                      loop, box, resizeLane, scrollbar, navigate };
    struct AutomationEdit {
        TrackRef track;
        cydaw::base::Text lane;
        std::vector<Studio::AutomationPoint> points;
    };
    // Instrument tracks' arrangement clips as they were (launcher clips
    // aside): put back whole.
    struct MidiClipsEdit {
        std::vector<std::pair<TrackRef, std::vector<app::AudioTrackController::MidiClip>>> tracks;
    };
    [[nodiscard]] MidiClipsEdit midiClipsOf(const std::vector<TrackRef>& tracks) const;
    void restoreMidiClips(const MidiClipsEdit& edit);
    // An edit of these tracks' MIDI clips: what they were kept before it (a
    // track it also changes added on the way), and one step of the history
    // after it, when something came of it.
    void rememberMidiClips(const std::vector<TrackRef>& tracks);
    void alsoRememberMidiClips(const TrackRef& track);
    void keepMidiClipsStep();
    // Clips put on a track, one in place of another; the numbers of those added.
    std::vector<std::uint64_t> addMidiClips(const TrackRef& track, std::vector<app::AudioTrackController::MidiClip> added);
    bool replaceMidiClip(const TrackRef& track, app::AudioTrackController::MidiClip clip);
    // The picked clips cut in two at a time.
    void splitSelectionAt(double seconds);
    void removeClips(const std::vector<ClipRef>& clips);
    // The clips picked, audio and MIDI, in one step.
    void colourSelection(std::uint32_t colour);
    // Clips not of the arrangement any more leave the selection and the editor.
    void forgetMissingClips();
    void report(const cydaw::base::Text& message, bool error);
    // The instrument tracks of the clips picked.
    [[nodiscard]] std::vector<TrackRef> pickedMidiTracks() const;

    void drawToolbar();
    void drawCanvas();
    void drawRuler(ImDrawList* list, ImVec2 min, ImVec2 max);
    // Over the times, the band to grab: left and right move through the
    // song, up and down zoom (around where it was grabbed).
    void drawNavigator(ImDrawList* list, ImVec2 min, ImVec2 max);
    void drawGrid(ImDrawList* list, ImVec2 min, ImVec2 max);
    void drawAudioClip(ImDrawList* list, const ClipHit& hit, const app::AudioTrackController::AudioClip& clip,
                       bool selected, bool hovered);
    void drawMidiClip(ImDrawList* list, const ClipHit& hit, const app::AudioTrackController::MidiClip& clip,
                      bool selected, bool hovered);
    void drawHeader(const TrackRef& track, ImVec2 min, ImVec2 max, int index);
    void handleLaneInput(const std::vector<ClipHit>& clips, const std::vector<LaneHit>& lanes, bool clicksTaken);
    void drawAutomation(ImDrawList* list, const LaneHit& lane);
    bool handleAutomationInput(const std::vector<LaneHit>& lanes);
    void laneChooserMenu();
    void rememberAutomation(const TrackRef& track, const cydaw::base::Text& lane);
    [[nodiscard]] LaneScale laneScale(const TrackRef& track, cydaw::base::Text& lane) const;
    [[nodiscard]] static cydaw::base::Text formatLaneValue(float value, const LaneScale& scale);
    // The lanes' curve editors (CurveEditor.h): a lane as one sees it, the
    // timeline, a lane's points and back, and the bar of the picked points
    // over the canvas.
    [[nodiscard]] static cydaw::base::Text curveKey(const TrackRef& track, const cydaw::base::Text& lane);
    [[nodiscard]] curves::Lane curveLane(const TrackRef& track, const cydaw::base::Text& lane, const LaneScale& scale) const;
    [[nodiscard]] curves::View curveView() const;
    [[nodiscard]] std::vector<curves::Point> laneCurve(const TrackRef& track, const cydaw::base::Text& lane) const;
    void setLaneCurve(const TrackRef& track, const cydaw::base::Text& lane, const std::vector<curves::Point>& points);
    void drawCurveBar();
    void unfocusCurves();
    // Where the lane's name is drawn, a button that chooses the lane.
    [[nodiscard]] ImRect laneLabelRect(const LaneHit& lane) const;
    void handleKeys();
    void clipContextMenu();
    void grooveMenu(const ClipRef& clip);
    void trackContextMenu();
    // (`grabbed`: the clip under the pointer.)
    void beginDrag(Drag drag, const std::optional<ClipRef>& grabbed = {});
    void applyDrag(const std::vector<LaneHit>& lanes);
    // The dragged edge of the clip held, put at a time.
    // The handle held (an edge, the loop's, its content) put at a time.
    void applyHandle(double seconds);
    // Where a clip's loop first comes back, on screen; far off without one.
    [[nodiscard]] float loopEndX(const ClipRef& ref) const;
    // Its loop's turns told, and the corner its loop is pulled from.
    template <class ToX>
    void drawLoop(ImDrawList* list, const ClipHit& hit, const engine::ClipLoop& loop, const ToX& toX, float top, float bottom, ImU32 colour,
                  bool hovered);
    // The clips picked, each made what these give, one undo step.
    void eachPicked(const std::function<app::AudioTrackController::AudioClip(const TrackRef&, app::AudioTrackController::AudioClip)>& audio,
                    const std::function<app::AudioTrackController::MidiClip(const TrackRef&, app::AudioTrackController::MidiClip)>& midi);
    [[nodiscard]] app::clip_window::Logarithmic logarithmicLanes(const TrackRef& track) const;
    void consolidateSelection();
    void doubleSelection();
    void endDrag(const std::vector<LaneHit>& lanes);
    void createMidiClipAt(const TrackRef& track, double seconds);
    // A bus track's clip of automation alone (its lanes move the bus's
    // volume, pan, effects), four bars from the bar under `seconds`.
    void createAutomationClipAt(const TrackRef& track, double seconds);
    // An empty audio clip, a bar long, at that time (an instrument track's
    // companion holds it: the track becomes hybrid).
    void createAudioClipAt(const TrackRef& track, double seconds);
    void openInEditor(const ClipRef& clip);
    // The items of a clip's menu and of an empty lane's: cut, copy, paste.
    void clipboardMenu(bool onClip);

    [[nodiscard]] double secondsPerBeat() const;
    [[nodiscard]] double snap(double seconds, bool force = false) const;
    [[nodiscard]] float timeToX(double seconds) const;
    [[nodiscard]] double xToTime(float x) const;
    [[nodiscard]] float laneDisplayHeight(const TrackRef& track) const;
    [[nodiscard]] double contentEndSeconds() const;
    [[nodiscard]] const LaneHit* laneAt(const std::vector<LaneHit>& lanes, float y) const;

    Studio& studio_;
    UiState& state_;
    WaveformCache& waveforms_;
    // The sounds the project names that are not there, this frame.
    std::vector<cydaw::base::File> missingAudio_;
    ImGuiHost& host_;

    // Geometry of the last frame.
    ImVec2 lanesMin_ {};
    ImVec2 lanesMax_ {};
    float headerWidth_ {};

    Drag drag_ { Drag::none };
    // What the pointer would take, or holds, of the clip under it.
    Drag handleUnder_ { Drag::none };
    // Ctrl pressed on a clip: whether it leaves the selection when it is let
    // go without being dragged.
    std::optional<bool> dropOnRelease_;
    ImVec2 dragStartMouse_ {};
    double dragStartTime_ {};
    struct Origin {
        ClipRef ref;
        double start {};
        double duration {};
        // The clip as it was (not when it is only moved): each move of a
        // handle starts again from it.
        app::AudioTrackController::MidiClip midi;
        app::AudioTrackController::AudioClip audio;
    };
    std::vector<Origin> dragOrigins_;
    std::optional<TrackRef> dragLaneTrack_;
    TrackRef resizeTrack_ {};
    float resizeStartHeight_ {};
    double loopAnchor_ {};
    double tempoEditBeat_ {};
    double tempoAnchorSeconds_ {};
    float tempoEditBpm_ { 120.0f };
    float grooveStrength_ { 100.0f };
    int tempoEditNumerator_ { 4 }, tempoEditDenominator_ { 4 };
    // The time grabbed in the navigator, kept under the pointer.
    double navigateAnchor_ {};
    // Following the playhead waits while the person moves through the song
    // during playback, until the next play or the follow button.
    bool followPaused_ {};
    ImGuiID clipPopupId_ {};
    ImGuiID trackPopupId_ {};
    ImGuiID laneChooserId_ {};
    std::optional<TrackRef> laneChooserTrack_;
    // A plugin's parameters as its worker last reported them, for the lane
    // chooser and the lanes' names: when, and what.
    struct PluginParameters {
        double fetchedAt { -1.0e9 };
        std::vector<app::IsolatedPluginHost::ParameterSnapshot> values;
    };
    mutable std::map<cydaw::base::Text, PluginParameters> pluginParameters_;
    const std::vector<app::IsolatedPluginHost::ParameterSnapshot>& pluginParameters(std::size_t trackIndex,
                                                                                   std::size_t plugin, bool refresh) const;
    // Automation editing: each lane's curve editor (by curveKey), the one
    // last clicked (it has the keys), whether the canvas has the pointer,
    // and a lane whose chooser its menu asked for.
    std::map<cydaw::base::Text, curves::Editor> curveEditors_;
    cydaw::base::Text focusedCurve_;
    std::optional<TrackRef> focusedCurveTrack_;
    cydaw::base::Text focusedCurveLane_;
    bool canvasHovered_ {};
    std::optional<TrackRef> chooseLaneFor_;
    std::vector<AutomationEdit> automationUndo_;
    std::vector<AutomationEdit> automationRedo_;
    std::uint64_t automationSteps_ {};
    std::vector<MidiClipsEdit> midiClipsUndo_;
    std::vector<MidiClipsEdit> midiClipsRedo_;
    std::uint64_t midiClipSteps_ {};
    std::optional<MidiClipsEdit> midiClipsBefore_;
    // What was copied: each clip with the track it was on, counted from the
    // topmost one, and its start from the earliest one's.
    struct CopiedClip {
        int trackOffset {};
        bool midi {};
        double offsetSeconds {};
        double offsetBeats {};
        app::AudioTrackController::AudioClip audioClip;
        app::AudioTrackController::MidiClip midiClip;
    };
    std::vector<CopiedClip> clipboard_;
    // Studio::trackRefsSerial when the edits above and the curve editors
    // were made: a track gone or another project, and they are dropped.
    std::uint64_t refsSerial_ {};
    void dropStaleRefs();
    std::optional<ClipRef> contextClip_;
    std::optional<TrackRef> contextTrack_;
    // Where the empty lane was clicked for its menu.
    double contextSeconds_ {};
    std::optional<TrackRef> renamingTrack_;
    char renameBuffer_[128] {};
    bool focusRename_ {};
};

} // namespace cydaw::v2
