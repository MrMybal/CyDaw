#include <cydaw/base/Utilities.h>
#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#include "ArrangementView.h"
#include "ControlTargets.h"
#include "ExternalSynths.h"
#include "AddTrackMenu.h"
#include "Locations.h"
#include "ClipWindow.h"

#include "Icons.h"
#include "LibraryView.h"
#include "ImGuiHost.h"
#include "Theme.h"
#include "Widgets.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace cydaw::v2 {

using ui::dp;
using ui::L;
using AudioClip = app::AudioTrackController::AudioClip;
using MidiClip = app::AudioTrackController::MidiClip;
namespace window = app::clip_window;

namespace {

constexpr float kLaneScale = 0.7f;
constexpr double kMinimumClipSeconds = 0.02;
constexpr float kAutomationMinimumDb = -60.0f;
constexpr float kAutomationMaximumDb = 12.0f;

// Volume on the automation band: squared, so the useful range (-24..+6 dB)
// gets most of the height.
float automationPosition(const float valueDb)
{
    const auto t = std::clamp((valueDb - kAutomationMinimumDb) / (kAutomationMaximumDb - kAutomationMinimumDb), 0.0f, 1.0f);
    return t * t;
}

float automationValue(const float position)
{
    return std::sqrt(std::clamp(position, 0.0f, 1.0f)) * (kAutomationMaximumDb - kAutomationMinimumDb) + kAutomationMinimumDb;
}

const AudioClip* findAudioClip(const app::AudioTrackController& engine, const std::size_t index,
                               const std::uint64_t id)
{
    if (const auto* clips = engine.audioClipsView(index))
        for (const auto& clip : *clips)
            if (clip.id == id)
                return &clip;
    return nullptr;
}

const MidiClip* findMidiClip(const app::AudioTrackController& engine, const std::uint64_t trackId,
                             const std::uint64_t id)
{
    if (const auto* clips = engine.midiClipsView(trackId))
        for (const auto& clip : *clips)
            if (clip.id == id)
                return &clip;
    return nullptr;
}

ImU32 darker(const ImU32 colour, const float amount)
{
    return theme::mix(colour, theme::palette().bg0 | 0xff000000u, amount);
}

bool readableOnColour(const ImU32 colour)
{
    const auto r = static_cast<float>(colour & 0xffu);
    const auto g = static_cast<float>((colour >> 8) & 0xffu);
    const auto b = static_cast<float>((colour >> 16) & 0xffu);
    return 0.299f * r + 0.587f * g + 0.114f * b > 150.0f;
}

// Where a clip's loop comes back, across its body: dashes the first time (to
// drag: the loop's length), dots after.
void loopLine(ImDrawList* list, const float x, const float top, const float bottom, const bool first, const ImU32 colour)
{
    const auto dash = first ? dp(4.0f) : dp(1.5f);
    const auto gap = dp(3.0f);
    const auto width = first ? dp(1.5f) : dp(1.0f);
    for (auto y = top; y < bottom; y += dash + gap)
        list->AddRectFilled(ImVec2(x - width * 0.5f, y), ImVec2(x + width * 0.5f, std::min(bottom, y + dash)), colour);
}

} // namespace

ArrangementView::ArrangementView(Studio& studio, UiState& state, WaveformCache& waveforms, ImGuiHost& host)
    : studio_(studio), state_(state), waveforms_(waveforms), host_(host)
{
}

double ArrangementView::secondsPerBeat() const
{
    const auto& engine = studio_.engine();
    return 60.0 / engine.tempoMap().atBeat(engine.beatAtTime(state_.scrollSeconds)).bpm;
}

double ArrangementView::snap(const double seconds, const bool force) const
{
    if ((state_.snapBeats <= 0.0 || !ui::snapping(state_.arrangementSnap)) && !force)
        return std::max(0.0, seconds);
    const auto& engine = studio_.engine();
    const auto step = std::max(0.25, state_.snapBeats > 0.0 ? state_.snapBeats : 1.0);
    const auto beat = engine.beatAtTime(seconds);
    const auto bar = engine.tempoMap().measureAt(beat);
    return std::max(0.0, engine.timeAtBeat(std::min(bar.end, bar.start + std::round((beat - bar.start) / step) * step)));
}

float ArrangementView::timeToX(const double seconds) const
{
    return lanesMin_.x + static_cast<float>((seconds - state_.scrollSeconds) * state_.pixelsPerSecond);
}

double ArrangementView::xToTime(const float x) const
{
    return state_.scrollSeconds + static_cast<double>(x - lanesMin_.x) / state_.pixelsPerSecond;
}

float ArrangementView::laneDisplayHeight(const TrackRef& track) const
{
    // A shown automation lane needs room for its curve, whatever height the
    // track was saved at.
    const auto minimum = studio_.automationVisible(track) ? dp(140.0f) : dp(34.0f);
    return std::max(minimum, dp(static_cast<float>(studio_.laneHeight(track)) * kLaneScale) * state_.laneZoom);
}

double ArrangementView::contentEndSeconds() const
{
    auto end = 0.0;
    auto& engine = studio_.engine();
    for (std::size_t index = 0; index < engine.trackCount(); ++index)
        if (const auto* clips = engine.audioClipsView(index))
            for (const auto& clip : *clips)
                end = std::max(end, clip.startSeconds + clip.durationSeconds);
    for (const auto& summary : engine.midiTrackSummaries())
        if (const auto* clips = engine.midiClipsView(summary.id))
            for (const auto& clip : *clips)
                if (clip.launcherScene < 0)
                    end = std::max(end, studio_.engine().timeAtBeat(clip.startBeats + clip.lengthBeats));
    for (const auto& [binding, points] : studio_.masterArrangementLanes().lanes)
        for (const auto& p : points) end = std::max(end, p.timeSeconds);
    return end;
}

const ArrangementView::LaneHit* ArrangementView::laneAt(const std::vector<LaneHit>& lanes, const float y) const
{
    for (const auto& lane : lanes)
        if (y >= lane.top && y < lane.bottom)
            return &lane;
    return nullptr;
}

void ArrangementView::zoom(const float factor, const std::optional<float> anchorX)
{
    const auto anchor = anchorX.value_or((lanesMin_.x + lanesMax_.x) * 0.5f);
    const auto anchorTime = xToTime(anchor);
    state_.pixelsPerSecond = std::clamp(state_.pixelsPerSecond * factor, 2.0, 2'000.0);
    state_.scrollSeconds = std::max(0.0, anchorTime - static_cast<double>(anchor - lanesMin_.x) / state_.pixelsPerSecond);
}

void ArrangementView::zoomToFit()
{
    const auto end = std::max(contentEndSeconds(), 8.0 * secondsPerBeat());
    const auto width = std::max(100.0f, lanesMax_.x - lanesMin_.x);
    state_.pixelsPerSecond = std::clamp(static_cast<double>(width) * 0.95 / end, 2.0, 2'000.0);
    state_.scrollSeconds = 0.0;
}

// ---- Drawing ------------------------------------------------------------------------

void ArrangementView::dropStaleRefs()
{
    if (refsSerial_ == studio_.trackRefsSerial())
        return;
    refsSerial_ = studio_.trackRefsSerial();
    automationUndo_.clear();
    automationRedo_.clear();
    midiClipsUndo_.clear();
    midiClipsRedo_.clear();
    midiClipsBefore_.reset();
    curveEditors_.clear();
    focusedCurve_.clear();
    focusedCurveTrack_.reset();
    chooseLaneFor_.reset();
    contextClip_.reset();
    contextTrack_.reset();
}

void ArrangementView::draw()
{
    dropStaleRefs();
    // The menus open from inside the canvas child but live at window level.
    clipPopupId_ = ImGui::GetID("##clipContext");
    trackPopupId_ = ImGui::GetID("##trackContext");
    laneChooserId_ = ImGui::GetID("##laneChooser");
    drawToolbar();
    drawCurveBar();
    missingAudio_ = studio_.engine().missingAudioFiles();
    drawCanvas();
    clipContextMenu();
    trackContextMenu();
    // A lane's menu asked for its chooser.
    if (const auto track = std::exchange(chooseLaneFor_, std::nullopt)) {
        laneChooserTrack_ = *track;
        ImGui::OpenPopup(laneChooserId_);
    }
    laneChooserMenu();
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
        handleKeys();
}

void ArrangementView::drawToolbar()
{
    const auto& p = theme::palette();
    // A track added: instrument, audio, bus, or an instrument of one's choice.
    add_track::button(studio_, state_, "arrangementAdd", ImVec2(ImGui::GetFrameHeight() * 1.4f, ImGui::GetFrameHeight()));
    ImGui::SameLine(0.0f, dp(4.0f));
    ImGui::TextDisabled("%s", L("Piste", "Track"));

    ui::toolbarSeparator();
    (void) ui::snapToggle("arrangementSnap", &state_.arrangementSnap);
    ImGui::SameLine(0.0f, dp(4.0f));
    ImGui::TextDisabled("%s", L("Grille", "Grid"));
    ImGui::SameLine();
    static constexpr double snaps[] = { 0.0, 4.0, 2.0, 1.0, 0.5, 0.25 };
    const char* snapNames[] = { L("Libre", "Off"), L("Mesure", "Bar"), "1/2", "1/4", "1/8", "1/16" };
    auto current = 3;
    for (auto index = 0; index < 6; ++index)
        if (std::abs(state_.snapBeats - snaps[index]) < 1.0e-6)
            current = index;
    ImGui::SetNextItemWidth(dp(82.0f));
    if (ImGui::Combo("##snap", &current, snapNames, 6))
        state_.snapBeats = snaps[current];
    ui::tooltip(L("Aimantation des clips (Alt pour la désactiver pendant un geste)",
                  "Clip snapping (hold Alt to bypass during a gesture)"));

    ui::toolbarSeparator();
    if (ui::iconButton(icon::zoomOut, L("Dézoomer (Ctrl+molette)", "Zoom out (Ctrl+wheel)")))
        zoom(1.0f / 1.4f);
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ui::iconButton(icon::zoomIn, L("Zoomer (Ctrl+molette)", "Zoom in (Ctrl+wheel)")))
        zoom(1.4f);
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ui::iconButton(icon::fullScreen, L("Tout voir", "Zoom to fit")))
        zoomToFit();
    ImGui::SameLine(0.0f, dp(2.0f));
    const auto paused = state_.followPlayhead && followPaused_;
    if (ui::iconButton(icon::forward,
                       paused ? L("Suivi en pause (vous vous êtes déplacé pendant la lecture) : clic pour le reprendre",
                                  "Following paused (you moved during playback): click to resume it")
                              : L("Suivre la lecture", "Follow playback"),
                       state_.followPlayhead && !followPaused_)) {
        if (paused)
            followPaused_ = false;
        else
            state_.followPlayhead = !state_.followPlayhead;
    }

    ui::toolbarSeparator();
    const auto selected = state_.selectedClips.size();
    ImGui::BeginDisabled(selected == 0);
    if (ui::iconButton(icon::cut, L("Scinder à la tête de lecture (S)", "Split at the playhead (S)")))
        splitSelectionAtPlayhead();
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ui::iconButton(icon::copy, L("Dupliquer (Ctrl+D)", "Duplicate (Ctrl+D)")))
        duplicateSelection();
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ui::iconButton(icon::trash, L("Supprimer (Suppr)", "Delete (Del)")))
        deleteSelection();
    ImGui::EndDisabled();
    if (selected > 0) {
        ImGui::SameLine();
        ImGui::TextColored(theme::vec(p.textFaint), "%d %s", static_cast<int>(selected),
                           selected > 1 ? L("clips", "clips") : L("clip", "clip"));
    }
}

void ArrangementView::drawCanvas()
{
    const auto& p = theme::palette();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, p.bg0);
    const auto open = ImGui::BeginChild("##arrangementCanvas", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (!open) {
        ImGui::EndChild();
        return;
    }
    auto* list = ImGui::GetWindowDrawList();
    const auto origin = ImGui::GetCursorScreenPos();
    const auto size = ImGui::GetContentRegionAvail();
    headerWidth_ = dp(188.0f);
    // The ruler: the band to grab on top, the times under it.
    const auto navigatorHeight = dp(14.0f);
    const auto rulerHeight = navigatorHeight + dp(22.0f);
    const auto scrollbarHeight = dp(12.0f);
    const auto scrollbarWidth = dp(12.0f);
    // Between the headers and the lanes, the band to grab for the tracks'
    // height (as the ruler's is for time); the scrollbar at the right.
    const auto rowsBandWidth = dp(16.0f);
    const auto headersRight = origin.x + headerWidth_;
    lanesMin_ = ImVec2(headersRight + rowsBandWidth, origin.y + rulerHeight);
    lanesMax_ = ImVec2(origin.x + size.x - scrollbarWidth, origin.y + size.y - scrollbarHeight);
    auto& engine = studio_.engine();

    // Follow the playhead while playing, unless the person moved away
    // during this playback.
    if (!engine.isPlaying())
        followPaused_ = false;
    if (state_.followPlayhead && !followPaused_ && engine.isPlaying() && drag_ == Drag::none) {
        const auto playX = timeToX(engine.position());
        const auto width = lanesMax_.x - lanesMin_.x;
        if (playX > lanesMin_.x + width * 0.88f || playX < lanesMin_.x)
            state_.scrollSeconds = std::max(0.0, engine.position() - width * 0.1 / state_.pixelsPerSecond);
    }
    const auto scrollBefore = state_.scrollSeconds;
    const auto zoomBefore = state_.pixelsPerSecond;

    // Lanes and their content height (a folded group's tracks left out).
    auto tracks = studio_.shownTracks();
    tracks.push_back(Studio::masterTrack());
    std::vector<LaneHit> lanes;
    auto y = lanesMin_.y - state_.scrollY;
    for (const auto& track : tracks) {
        const auto height = laneDisplayHeight(track);
        const auto automation = studio_.automationVisible(track);
        // The automation band grows with the track (drag its bottom edge),
        // its clips keeping a row above it.
        const auto band = automation ? std::clamp(height * 0.55f, dp(72.0f), std::max(dp(72.0f), height - dp(40.0f))) : 0.0f;
        LaneHit hit { track, y, y + height, y + height - band, automation, {}, {} };
        if (automation) {
            hit.scale = laneScale(track, hit.lane);
            // A lane whose parameter went with its device: back to the volume.
            if (hit.lane.isEmpty() && studio_.shownLane(track).isNotEmpty())
                studio_.setShownLane(track, {});
        }
        lanes.push_back(std::move(hit));
        y += height;
    }
    const auto contentHeight = y + state_.scrollY - lanesMin_.y + dp(60.0f);
    const auto visibleHeight = lanesMax_.y - lanesMin_.y;
    state_.scrollY = std::clamp(state_.scrollY, 0.0f, std::max(0.0f, contentHeight - visibleHeight));

    // Backgrounds.
    list->AddRectFilled(ImVec2(origin.x, lanesMin_.y), ImVec2(headersRight, lanesMax_.y), p.bg1);
    list->PushClipRect(lanesMin_, lanesMax_, true);
    // A folded group's clips of its tracks, drawn over the grid.
    struct Shadow {
        ImVec2 min, max;
        ImU32 colour;
    };
    std::vector<Shadow> shadows;
    for (std::size_t index = 0; index < lanes.size(); ++index) {
        const auto& lane = lanes[index];
        if (lane.bottom < lanesMin_.y || lane.top > lanesMax_.y)
            continue;
        const auto selected = state_.selectedTrack && *state_.selectedTrack == lane.track;
        auto fill = selected ? theme::mix(p.bg0, p.bg2, 0.8f) : (index % 2 == 0 ? p.bg0 : theme::mix(p.bg0, p.bg1, 0.5f));
        // A group's lane and its tracks' take its colour, lightly.
        const auto group = studio_.isGroupTrack(lane.track);
        if (const auto owner = group ? std::optional<TrackRef>(lane.track) : studio_.groupOf(lane.track))
            fill = theme::mix(fill, theme::fromArgb(studio_.trackColour(*owner)) | 0xff000000u, group ? 0.1f : 0.05f);
        list->AddRectFilled(ImVec2(lanesMin_.x, lane.top), ImVec2(lanesMax_.x, lane.bottom), fill);
        list->AddLine(ImVec2(lanesMin_.x, lane.bottom - 0.5f), ImVec2(lanesMax_.x, lane.bottom - 0.5f), p.grid);
        // Folded: its tracks' clips, as shadows, so the group says what it holds.
        if (group && studio_.isFolded(lane.track)) {
            const auto members = studio_.groupMembers(lane.track);
            const auto rows = static_cast<float>(std::max<std::size_t>(1, members.size()));
            const auto rowHeight = (lane.clipBottom - lane.top - dp(4.0f)) / rows;
            for (std::size_t row = 0; row < members.size(); ++row) {
                const auto shade = theme::alpha(theme::fromArgb(studio_.trackColour(members[row])), 0.45f);
                const auto rowTop = lane.top + dp(2.0f) + static_cast<float>(row) * rowHeight;
                const auto shadow = [&](const double start, const double length) {
                    const auto x0 = timeToX(start);
                    const auto x1 = timeToX(start + length);
                    if (x1 >= lanesMin_.x && x0 <= lanesMax_.x)
                        shadows.push_back({ ImVec2(x0, rowTop + 1.0f), ImVec2(std::max(x0 + 2.0f, x1), rowTop + rowHeight - 1.0f), shade });
                };
                std::vector<TrackRef> parts { members[row] };
                if (const auto companion = studio_.companionOf(members[row]))
                    parts.push_back(*companion);
                for (const auto& part : parts) {
                    if (!part.midi) {
                        if (const auto* clips = engine.audioClipsView(part.audioIndex))
                            for (const auto& clip : *clips)
                                shadow(clip.startSeconds, clip.durationSeconds);
                    } else if (const auto* clips = engine.midiClipsView(part.midiId)) {
                        for (const auto& clip : *clips)
                            if (clip.launcherScene < 0)
                                shadow(engine.timeAtBeat(clip.startBeats),
                                       engine.timeAtBeat(clip.startBeats + clip.lengthBeats) - engine.timeAtBeat(clip.startBeats));
                    }
                }
            }
        }
    }
    drawGrid(list, lanesMin_, lanesMax_);
    for (const auto& shadow : shadows)
        list->AddRectFilled(shadow.min, shadow.max, shadow.colour, dp(2.0f));

    // Loop region over the lanes.
    if (studio_.loopEnabled() && engine.hasExplicitLoopRange()) {
        const auto x0 = timeToX(engine.loopStart());
        const auto x1 = timeToX(engine.loopEnd());
        list->AddRectFilled(ImVec2(x0, lanesMin_.y), ImVec2(x1, lanesMax_.y), theme::alpha(p.accent, 0.045f));
    }

    // Clips. The master holds timeline automation only.
    std::vector<ClipHit> hits;
    const auto spb = secondsPerBeat();
    for (const auto& lane : lanes) {
        if (lane.track.master) continue;
        if (lane.bottom < lanesMin_.y || lane.top > lanesMax_.y)
            continue;
        const auto top = lane.top + dp(1.0f);
        const auto bottom = lane.clipBottom - dp(1.0f);
        // A hybrid track's lane: its companion's clips (the other kind) too;
        // with both kinds in it, the audio clips above, the notes below.
        std::vector<TrackRef> parts { lane.track };
        if (const auto companion = studio_.companionOf(lane.track))
            parts.push_back(*companion);
        auto hasAudio = false;
        auto hasNotes = false;
        for (const auto& part : parts) {
            if (!part.midi) {
                const auto* clips = engine.audioClipsView(part.audioIndex);
                hasAudio = hasAudio || (clips != nullptr && !clips->empty());
            } else if (const auto* clips = engine.midiClipsView(part.midiId)) {
                hasNotes = hasNotes
                           || std::any_of(clips->begin(), clips->end(), [](const auto& clip) { return clip.launcherScene < 0; });
            }
        }
        const auto split = parts.size() > 1 && hasAudio && hasNotes;
        const auto middle = (top + bottom) * 0.5f;
        for (const auto& part : parts) {
            if (!part.midi) {
                if (const auto* clips = engine.audioClipsView(part.audioIndex))
                    for (const auto& clip : *clips) {
                        const auto x0 = timeToX(clip.startSeconds);
                        const auto x1 = timeToX(clip.startSeconds + clip.durationSeconds);
                        if (x1 < lanesMin_.x || x0 > lanesMax_.x)
                            continue;
                        hits.push_back({ { part, clip.id }, ImVec2(x0, top), ImVec2(std::max(x0 + 3.0f, x1), split ? middle - 1.0f : bottom),
                                         clip.startSeconds, clip.durationSeconds, false });
                    }
            } else if (const auto* clips = engine.midiClipsView(part.midiId)) {
                for (const auto& clip : *clips) {
                    // The launcher's clips live in its slots, not here.
                    if (clip.launcherScene >= 0)
                        continue;
                    const auto start = engine.timeAtBeat(clip.startBeats);
                    const auto duration = engine.timeAtBeat(clip.startBeats + clip.lengthBeats) - start;
                    const auto x0 = timeToX(start);
                    const auto x1 = timeToX(start + duration);
                    if (x1 < lanesMin_.x || x0 > lanesMax_.x)
                        continue;
                    hits.push_back({ { part, clip.id }, ImVec2(x0, split ? middle + 1.0f : top), ImVec2(std::max(x0 + 3.0f, x1), bottom),
                                     start, duration, true });
                }
            }
        }
    }

    // Input before drawing the clips, so a drag shows where it lands now.
    ImGui::SetCursorScreenPos(lanesMin_);
    ImGui::InvisibleButton("##lanes", ImVec2(std::max(1.0f, lanesMax_.x - lanesMin_.x), std::max(1.0f, lanesMax_.y - lanesMin_.y)),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    canvasHovered_ = ImGui::IsItemHovered();
    // A sample dragged from the browser.
    if (ImGui::BeginDragDropTarget()) {
        if (const auto* payload = ImGui::AcceptDragDropPayload(kFilePayload)) {
            const auto path = cydaw::base::Text::fromUTF8(static_cast<const char*>(payload->Data));
            dropFiles(cydaw::base::TextList(path), ImGui::GetIO().MousePos);
        }
        // Anything else of the library: on the track under it (below, its
        // whole lane), else a new one.
        if (laneAt(lanes, ImGui::GetIO().MousePos.y) == nullptr) {
            LibraryActions::Place place;
            place.newTrack = true;
            (void) acceptLibraryDrop(state_, place);
        }
        ImGui::EndDragDropTarget();
    }
    const auto automationTook = handleAutomationInput(lanes);
    handleLaneInput(hits, lanes, automationTook);

    // Recompute the rectangles after the edits of this frame.
    const auto mouse = ImGui::GetIO().MousePos;
    for (auto& hit : hits) {
        if (!hit.midi) {
            if (const auto* clip = findAudioClip(engine, hit.ref.track.audioIndex, hit.ref.clipId)) {
                hit.startSeconds = clip->startSeconds;
                hit.durationSeconds = clip->durationSeconds;
            }
        } else if (const auto* clip = findMidiClip(engine, hit.ref.track.midiId, hit.ref.clipId)) {
            hit.startSeconds = engine.timeAtBeat(clip->startBeats);
            hit.durationSeconds = engine.timeAtBeat(clip->startBeats + clip->lengthBeats) - hit.startSeconds;
        }
        hit.min.x = timeToX(hit.startSeconds);
        hit.max.x = std::max(hit.min.x + 3.0f, timeToX(hit.startSeconds + hit.durationSeconds));
    }
    for (const auto& hit : hits) {
        const auto selected = state_.isSelected(hit.ref);
        const auto hovered = drag_ == Drag::none && ImGui::IsItemHovered() && mouse.x >= hit.min.x && mouse.x < hit.max.x
                             && mouse.y >= hit.min.y && mouse.y < hit.max.y;
        if (!hit.midi) {
            if (const auto* clip = findAudioClip(engine, hit.ref.track.audioIndex, hit.ref.clipId))
                drawAudioClip(list, hit, *clip, selected, hovered);
        } else if (const auto* clip = findMidiClip(engine, hit.ref.track.midiId, hit.ref.clipId)) {
            drawMidiClip(list, hit, *clip, selected, hovered);
        }
    }

    for (const auto& lane : lanes)
        if (lane.automation && lane.bottom >= lanesMin_.y && lane.top <= lanesMax_.y)
            drawAutomation(list, lane);

    // Moving between lanes: where the clips will land.
    if (drag_ == Drag::move && dragLaneTrack_ && !dragOrigins_.empty()
        && !(*dragLaneTrack_ == studio_.shownTrackOf(dragOrigins_.front().ref.track)))
        if (const auto* lane = laneAt(lanes, mouse.y)) {
            for (const auto& origin : dragOrigins_) {
                const auto* hit = std::find_if(hits.data(), hits.data() + hits.size(),
                                               [&origin](const ClipHit& h) { return h.ref == origin.ref; });
                if (hit == hits.data() + hits.size())
                    continue;
                list->AddRect(ImVec2(hit->min.x, lane->top + dp(2.0f)), ImVec2(hit->max.x, lane->bottom - dp(2.0f)),
                              p.accent, dp(3.0f), dp(1.5f));
            }
        }

    // Box selection.
    if (drag_ == Drag::box) {
        const ImVec2 a(std::min(dragStartMouse_.x, mouse.x), std::min(dragStartMouse_.y, mouse.y));
        const ImVec2 b(std::max(dragStartMouse_.x, mouse.x), std::max(dragStartMouse_.y, mouse.y));
        list->AddRectFilled(a, b, theme::alpha(p.accent, 0.08f));
        list->AddRect(a, b, theme::alpha(p.accent, 0.7f));
    }

    // Playhead.
    const auto playX = timeToX(engine.position());
    if (playX >= lanesMin_.x && playX <= lanesMax_.x)
        list->AddLine(ImVec2(playX, lanesMin_.y), ImVec2(playX, lanesMax_.y),
                      engine.isPlaying() ? p.play : p.accent, dp(1.0f));
    list->PopClipRect();

    // Headers, scrolled with the lanes.
    ImGui::PushClipRect(ImVec2(origin.x, lanesMin_.y), ImVec2(headersRight, lanesMax_.y), true);
    for (std::size_t index = 0; index < lanes.size(); ++index) {
        const auto& lane = lanes[index];
        if (lane.bottom < lanesMin_.y || lane.top > lanesMax_.y)
            continue;
        drawHeader(lane.track, ImVec2(origin.x, lane.top), ImVec2(headersRight, lane.bottom), static_cast<int>(index));
    }
    ImGui::PopClipRect();
    if (const auto* lane = laneAt(lanes, mouse.y))
        (void) acceptLibraryDropOver(state_, ImVec2(origin.x, std::max(lane->top, lanesMin_.y)), ImVec2(lanesMax_.x, std::min(lane->bottom, lanesMax_.y)),
                                     { lane->track });
    list->AddLine(ImVec2(lanesMin_.x - 0.5f, lanesMin_.y), ImVec2(lanesMin_.x - 0.5f, lanesMax_.y), p.lineStrong);
    // The wheel over the tracks' headers scrolls them up and down too (a
    // knob there keeps it).
    if (auto& io = ImGui::GetIO(); io.MouseWheel != 0.0f && !io.KeyCtrl && !io.KeyShift && ImGui::IsWindowHovered()
                                   && !ui::wheelTaken() && io.MousePos.x >= origin.x && io.MousePos.x < headersRight
                                   && io.MousePos.y >= lanesMin_.y && io.MousePos.y < lanesMax_.y)
        state_.scrollY -= io.MouseWheel * dp(48.0f);

    // Empty session: what to do first.
    if (tracks.size() == 1) {
        const ImVec2 centre((lanesMin_.x + lanesMax_.x) * 0.5f, (lanesMin_.y + lanesMax_.y) * 0.45f);
        ImGui::PushFont(theme::boldFont(), ImGui::GetStyle().FontSizeBase * 1.1f);
        ui::centredText(list, ImVec2(lanesMin_.x, centre.y - dp(26.0f)), ImVec2(lanesMax_.x, centre.y), p.textDim,
                        L("Projet vide", "Empty project"));
        ImGui::PopFont();
        ui::centredText(list, ImVec2(lanesMin_.x, centre.y), ImVec2(lanesMax_.x, centre.y + dp(20.0f)), p.textFaint,
                        L("Glissez des fichiers audio ici, ou ajoutez une piste avec + Audio / + Instrument.",
                          "Drop audio files here, or add a track with + Audio / + Instrument."));
    }

    // Ruler on top: the band to grab, then the times.
    drawNavigator(list, ImVec2(lanesMin_.x, origin.y), ImVec2(lanesMax_.x, origin.y + navigatorHeight));
    drawRuler(list, ImVec2(lanesMin_.x, origin.y + navigatorHeight), ImVec2(lanesMax_.x, lanesMin_.y));
    list->AddRectFilled(origin, ImVec2(headersRight, lanesMin_.y), p.bg1);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f);
    char header[64];
    std::snprintf(header, sizeof(header), "%d %s", static_cast<int>(tracks.size() - 1),
                  tracks.size() > 2 ? L("pistes", "tracks") : L("piste", "track"));
    list->AddText(ImVec2(origin.x + dp(8.0f), origin.y + (rulerHeight - ImGui::GetFontSize()) * 0.5f), p.textFaint, header);
    ImGui::PopFont();

    // Horizontal scrollbar.
    {
        const auto end = std::max(contentEndSeconds() + 16.0 * spb, xToTime(lanesMax_.x));
        const auto width = lanesMax_.x - lanesMin_.x;
        const auto visible = static_cast<double>(width) / state_.pixelsPerSecond;
        const ImVec2 barMin(lanesMin_.x, lanesMax_.y + dp(2.0f));
        const ImVec2 barMax(lanesMax_.x, lanesMax_.y + scrollbarHeight - dp(2.0f));
        list->AddRectFilled(barMin, barMax, p.bg1, dp(3.0f));
        const auto thumbStart = barMin.x + static_cast<float>(state_.scrollSeconds / end) * width;
        const auto thumbWidth = std::max(dp(24.0f), static_cast<float>(visible / end) * width);
        ImGui::SetCursorScreenPos(barMin);
        ImGui::InvisibleButton("##hscroll", ImVec2(width, barMax.y - barMin.y));
        if (ImGui::IsItemActive()) {
            state_.scrollSeconds = std::clamp(state_.scrollSeconds + ImGui::GetIO().MouseDelta.x / width * end, 0.0,
                                              std::max(0.0, end - visible * 0.5));
        }
        const auto active = ImGui::IsItemActive() || ImGui::IsItemHovered();
        list->AddRectFilled(ImVec2(thumbStart, barMin.y), ImVec2(std::min(barMax.x, thumbStart + thumbWidth), barMax.y),
                            active ? p.accentDim : theme::mix(p.bg5, p.textDim, 0.35f), dp(3.0f));
    }

    // The band for the tracks' height: up and down move, right (toward
    // them) makes them bigger, left smaller; a double click brings them back.
    if (ui::rowsBand("##rowsBand", ImVec2(headersRight, lanesMin_.y), ImVec2(lanesMin_.x, lanesMax_.y), state_.scrollY, state_.laneZoom,
                     0.35f, 5.0f, true)) {
        state_.laneZoom = 1.0f;
        state_.scrollY = 0.0f;
    }
    if (ui::bandCorner("##bandCorner", ImVec2(headersRight, origin.y), ImVec2(lanesMin_.x, origin.y + navigatorHeight))) {
        zoomToFit();
        state_.laneZoom = 1.0f;
        state_.scrollY = 0.0f;
    }
    list->AddRectFilled(ImVec2(headersRight, origin.y + navigatorHeight), ImVec2(lanesMin_.x, lanesMin_.y), p.bg1);

    // Vertical scrollbar: the tracks, up and down (a click beside the thumb
    // brings it there).
    {
        const ImVec2 barMin(lanesMax_.x + dp(2.0f), lanesMin_.y);
        const ImVec2 barMax(origin.x + size.x - dp(1.0f), lanesMax_.y);
        const auto height = std::max(1.0f, barMax.y - barMin.y);
        const auto maximum = std::max(0.0f, contentHeight - visibleHeight);
        const auto thumbHeight = std::clamp(visibleHeight / std::max(contentHeight, visibleHeight) * height, dp(32.0f), height);
        const auto travel = height - thumbHeight;
        const auto scroll = std::clamp(state_.scrollY, 0.0f, maximum);
        list->AddRectFilled(barMin, barMax, p.bg1, dp(3.0f));
        ImGui::SetCursorScreenPos(barMin);
        ImGui::InvisibleButton("##vscroll", ImVec2(std::max(1.0f, barMax.x - barMin.x), height));
        const auto& io = ImGui::GetIO();
        auto thumbTop = barMin.y + (maximum > 0.0f ? scroll / maximum * travel : 0.0f);
        if (ImGui::IsItemActivated() && maximum > 0.0f && (io.MousePos.y < thumbTop || io.MousePos.y > thumbTop + thumbHeight))
            state_.scrollY = std::clamp((io.MousePos.y - barMin.y - thumbHeight * 0.5f) / std::max(1.0f, travel) * maximum, 0.0f,
                                        maximum);
        else if (ImGui::IsItemActive() && travel > 0.0f)
            state_.scrollY = std::clamp(scroll + io.MouseDelta.y / travel * maximum, 0.0f, maximum);
        if (ImGui::IsItemHovered() && io.MouseWheel != 0.0f)
            state_.scrollY = std::clamp(scroll - io.MouseWheel * dp(48.0f), 0.0f, maximum);
        thumbTop = barMin.y + (maximum > 0.0f ? std::clamp(state_.scrollY, 0.0f, maximum) / maximum * travel : 0.0f);
        const auto active = ImGui::IsItemActive() || ImGui::IsItemHovered();
        list->AddRectFilled(ImVec2(barMin.x, thumbTop), ImVec2(barMax.x, thumbTop + thumbHeight),
                            active ? p.accentDim : theme::mix(p.bg5, p.textDim, 0.35f), dp(3.0f));
    }

    // Moving through the song during playback pauses the following.
    if (engine.isPlaying() && (state_.scrollSeconds != scrollBefore || state_.pixelsPerSecond != zoomBefore))
        followPaused_ = true;

    ImGui::EndChild();
}

void ArrangementView::drawNavigator(ImDrawList* list, const ImVec2 min, const ImVec2 max)
{
    const auto& p = theme::palette();
    ImGui::SetCursorScreenPos(min);
    ImGui::InvisibleButton("##navigator", ImVec2(std::max(1.0f, max.x - min.x), std::max(1.0f, max.y - min.y)));
    const auto hovered = ImGui::IsItemHovered();
    const auto active = ImGui::IsItemActive();
    const auto& io = ImGui::GetIO();
    if (hovered || active)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    if (ImGui::IsItemActivated()) {
        navigateAnchor_ = xToTime(io.MousePos.x);
        drag_ = Drag::navigate;
    }
    if (active && drag_ == Drag::navigate) {
        // Down zooms in, up zooms out; the time grabbed stays under the
        // pointer, so moving sideways moves through the song.
        if (io.MouseDelta.y != 0.0f)
            state_.pixelsPerSecond = std::clamp(state_.pixelsPerSecond * std::exp(static_cast<double>(io.MouseDelta.y) * 0.012),
                                                2.0, 2'000.0);
        state_.scrollSeconds = std::max(0.0, navigateAnchor_ - static_cast<double>(io.MousePos.x - lanesMin_.x)
                                                                    / state_.pixelsPerSecond);
    }
    if (ImGui::IsItemDeactivated() && drag_ == Drag::navigate)
        drag_ = Drag::none;
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        zoomToFit();

    list->AddRectFilled(min, max, active ? p.bg3 : (hovered ? theme::mix(p.bg2, p.bg3, 0.5f) : p.bg2));
    // Its ticks: the beats, lighter than the times' bars under it.
    const auto spb = secondsPerBeat();
    const auto beatPixels = spb * state_.pixelsPerSecond;
    auto step = 1.0;
    while (beatPixels * step < 8.0)
        step *= 2.0;
    const auto& engine = studio_.engine();
    const auto firstBeat = std::max(0.0, std::floor(engine.beatAtTime(xToTime(min.x)) / step) * step);
    for (auto beat = firstBeat;; beat += step) {
        const auto x = timeToX(engine.timeAtBeat(beat));
        if (x > max.x)
            break;
        const auto bar = std::abs(beat - engine.tempoMap().measureAt(beat).start) < 1.0e-6;
        list->AddLine(ImVec2(x, bar ? min.y + dp(3.0f) : (min.y + max.y) * 0.5f), ImVec2(x, max.y - dp(1.0f)),
                      theme::alpha(p.textFaint, bar ? 0.55f : 0.25f));
    }
    list->AddLine(ImVec2(min.x, max.y - 0.5f), ImVec2(max.x, max.y - 0.5f), p.line);
    if (hovered && !active)
        ui::tooltip(L("Glisser : à gauche et à droite pour se déplacer, vers le bas pour zoomer, vers le haut pour "
                      "dézoomer. Double-clic : tout voir.",
                      "Drag: left and right to move, down to zoom in, up to zoom out. Double click: zoom to fit."));
}

void ArrangementView::drawGrid(ImDrawList* list, const ImVec2 min, const ImVec2 max)
{
    const auto& p = theme::palette();
    const auto spb = secondsPerBeat();
    const auto beatPixels = spb * state_.pixelsPerSecond;
    auto step = 1.0;
    while (beatPixels * step < 10.0)
        step *= 2.0;
    while (beatPixels * step > 80.0 && step > 0.25)
        step *= 0.5;
    const auto& engine = studio_.engine();
    const auto firstBeat = std::max(0.0, std::floor(engine.beatAtTime(xToTime(min.x)) / step) * step);
    for (auto beat = firstBeat; ; beat += step) {
        const auto x = timeToX(engine.timeAtBeat(beat));
        if (x > max.x)
            break;
        if (x < min.x)
            continue;
        const auto isBar = std::abs(beat - engine.tempoMap().measureAt(beat).start) < 1.0e-6;
        list->AddLine(ImVec2(x, min.y), ImVec2(x, max.y), isBar ? p.gridStrong : p.grid);
    }
}

void ArrangementView::drawRuler(ImDrawList* list, const ImVec2 min, const ImVec2 max)
{
    const auto& p = theme::palette();
    auto& engine = studio_.engine();
    list->AddRectFilled(min, max, p.bg1);
    list->AddLine(ImVec2(min.x, max.y - 0.5f), ImVec2(max.x, max.y - 0.5f), p.lineStrong);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.82f);
    auto lastLabel = min.x - dp(44.0f);
    auto beat = engine.tempoMap().measureAt(std::max(0.0, engine.beatAtTime(xToTime(min.x)))).start;
    const auto finalBeat = engine.beatAtTime(xToTime(max.x));
    for (; beat <= finalBeat + 1.0e-8;) {
        const auto measure = engine.tempoMap().measureAt(beat);
        const auto x = timeToX(engine.timeAtBeat(beat));
        if (x > max.x)
            break;
        const auto labelled = x >= lastLabel + dp(44.0f);
        if (labelled) {
            char text[16];
            std::snprintf(text, sizeof(text), "%d", measure.number);
            list->AddText(ImVec2(x + dp(3.0f), min.y + dp(2.0f)), p.textDim, text);
            lastLabel = x;
        }
        if (x >= min.x)
            list->AddLine(ImVec2(x, max.y - dp(labelled ? 12.0f : 5.0f)), ImVec2(x, max.y), p.gridStrong);
        // At very wide zooms skip bars hidden within a single pixel.
        const auto visibleBeat = engine.beatAtTime(xToTime(x + 1.0f));
        const auto next = visibleBeat > measure.end ? engine.tempoMap().measureAt(visibleBeat).start : measure.end;
        if (next <= beat + 1.0e-9)
            break;
        beat = next;
    }
    for (const auto& change : engine.tempoChanges()) {
        const auto x = timeToX(engine.timeAtBeat(change.beat));
        if (x >= min.x && x <= max.x)
            list->AddTriangleFilled(ImVec2(x - dp(3.0f), min.y), ImVec2(x + dp(3.0f), min.y),
                                    ImVec2(x, min.y + dp(6.0f)), p.accent);
    }
    ImGui::PopFont();

    if (engine.hasExplicitLoopRange()) {
        const auto x0 = timeToX(engine.loopStart());
        const auto x1 = timeToX(engine.loopEnd());
        const auto colour = studio_.loopEnabled() ? p.accent : p.textFaint;
        list->AddRectFilled(ImVec2(x0, min.y + dp(1.0f)), ImVec2(x1, min.y + dp(6.0f)), theme::alpha(colour, 0.85f), dp(2.0f));
    }
    // The playhead's handle.
    const auto playX = timeToX(engine.position());
    if (playX >= min.x - dp(6.0f) && playX <= max.x + dp(6.0f)) {
        const auto colour = engine.isPlaying() ? p.play : p.accent;
        list->AddTriangleFilled(ImVec2(playX - dp(5.0f), max.y - dp(8.0f)), ImVec2(playX + dp(5.0f), max.y - dp(8.0f)),
                                ImVec2(playX, max.y), colour);
    }

    // Click or drag to place the playhead; drag in the top band to draw the
    // loop.
    ImGui::SetCursorScreenPos(min);
    ImGui::InvisibleButton("##ruler", ImVec2(std::max(1.0f, max.x - min.x), std::max(1.0f, max.y - min.y)));
    const auto& io = ImGui::GetIO();
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        tempoAnchorSeconds_ = xToTime(io.MousePos.x);
        tempoEditBeat_ = std::max(0.0, engine.beatAtTime(snap(xToTime(io.MousePos.x), true)));
        const auto& point = engine.tempoMap().atBeat(tempoEditBeat_);
        tempoEditBpm_ = static_cast<float>(point.bpm);
        tempoEditNumerator_ = point.numerator;
        tempoEditDenominator_ = point.denominator;
        ImGui::OpenPopup("##tempoPoint");
    }
    if (ImGui::IsItemActivated()) {
        const auto inLoopBand = io.MousePos.y < min.y + (max.y - min.y) * 0.4f || io.KeyShift;
        drag_ = inLoopBand ? Drag::loop : Drag::seek;
        loopAnchor_ = snap(xToTime(io.MousePos.x), true);
    }
    if (ImGui::IsItemActive()) {
        const auto time = std::max(0.0, xToTime(io.MousePos.x));
        if (drag_ == Drag::seek) {
            engine.setPosition(snap(time));
        } else if (drag_ == Drag::loop) {
            const auto other = snap(time, true);
            if (std::abs(other - loopAnchor_) > 1.0e-3)
                studio_.setLoopRange(loopAnchor_, other);
        }
    }
    if (ImGui::IsItemDeactivated())
        drag_ = Drag::none;
    if (ImGui::IsItemHovered())
        ui::tooltip(L("Clic : placer la tête de lecture. Haut de la règle ou Maj : tracer la boucle.",
                      "Click: place the playhead. Top of the ruler or Shift: draw the loop."));
    if (ImGui::BeginPopup("##tempoPoint")) {
        ImGui::Text("%s · %s", L("Tempo et signature", "Tempo and meter"),
                    cydaw::base::Text(tempoEditBeat_, 2).toRawUTF8());
        ImGui::SetNextItemWidth(dp(90.0f));
        (void) ImGui::InputDouble(L("Position en noires", "Quarter-note position"), &tempoEditBeat_, 0.25, 1.0, "%.2f");
        if (!std::isfinite(tempoEditBeat_))
            tempoEditBeat_ = 0;
        tempoEditBeat_ = std::clamp(tempoEditBeat_, 0.0, 1.0e6);
        ui::dragNumber("BPM", &tempoEditBpm_, 0.1f, 20.0f, 400.0f, "%.2f", dp(90.0f));
        ImGui::SetNextItemWidth(dp(90.0f));
        ImGui::DragInt(L("Temps", "Beats"), &tempoEditNumerator_, 1.0f, 1, 32);
        const auto denominator = std::clamp(static_cast<int>(std::log2(tempoEditDenominator_)), 0, 5);
        auto choice = denominator;
        ImGui::SetNextItemWidth(dp(90.0f));
        if (ImGui::Combo(L("Valeur de temps", "Beat unit"), &choice, "1\0" "2\0" "4\0" "8\0" "16\0" "32\0"))
            tempoEditDenominator_ = 1 << choice;
        auto changes = engine.tempoChanges();
        const auto existed = std::erase_if(changes, [&](const auto& p) { return std::abs(p.beat - tempoEditBeat_) < 1.0e-6; }) != 0;
        if (ImGui::Button(L("Appliquer", "Apply"))) {
            if (tempoEditBeat_ < 1.0e-6) {
                engine.setTempo(tempoEditBpm_);
                engine.setTimeSignature(tempoEditNumerator_, tempoEditDenominator_);
            } else {
                changes.push_back({ tempoEditBeat_, tempoEditBpm_, tempoEditNumerator_, tempoEditDenominator_ });
                engine.setTempoChanges(std::move(changes));
            }
            studio_.markDirty();
            ImGui::CloseCurrentPopup();
        }
        if (existed) {
            ImGui::SameLine();
            if (ImGui::Button(L("Supprimer le repère", "Remove marker"))) {
                engine.setTempoChanges(std::move(changes));
                studio_.markDirty();
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::BeginDisabled(tempoEditBeat_ <= 0 || tempoAnchorSeconds_ <= 0);
        if (ImGui::Button(L("Caler le temps sur le clic", "Align beat to clicked time"))) {
            if (engine.anchorTempoBeat(tempoEditBeat_, tempoAnchorSeconds_)) {
                studio_.markDirty();
                ImGui::CloseCurrentPopup();
            } else {
                state_.status = L("Cet ancrage demande un tempo hors plage", "This anchor would require an out-of-range tempo");
                state_.statusIsError = true;
                state_.statusTime = ImGui::GetTime();
            }
        }
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }
}

void ArrangementView::drawAudioClip(ImDrawList* list, const ClipHit& hit, const AudioClip& clip, const bool selected,
                                    const bool hovered)
{
    const auto& p = theme::palette();
    const auto colour = theme::fromArgb(clip.colour != 0 ? clip.colour : 0xffff9b2fu);
    const auto rounding = dp(3.0f);
    const auto headerHeight = std::min(dp(14.0f), (hit.max.y - hit.min.y) * 0.35f);
    list->AddRectFilled(hit.min, hit.max, darker(colour, hovered ? 0.62f : 0.70f), rounding);
    list->AddRectFilled(hit.min, ImVec2(hit.max.x, hit.min.y + headerHeight), darker(colour, 0.15f), rounding,
                        ImDrawFlags_RoundCornersTop);

    // Waveform: one column per pixel, the source mapped through the stretch
    // and each warp marker, as the engine reads it.
    const auto bodyTop = hit.min.y + headerHeight + dp(1.0f);
    const auto bodyBottom = hit.max.y - dp(2.0f);
    const auto centre = (bodyTop + bodyBottom) * 0.5f;
    const auto half = (bodyBottom - bodyTop) * 0.5f;
    const auto waveColour = theme::brighter(colour, 0.25f);
    list->PushClipRect(ImVec2(std::max(hit.min.x, lanesMin_.x), hit.min.y), ImVec2(std::min(hit.max.x, lanesMax_.x), hit.max.y), true);
    // `sourceAt`: where a moment of the segment (from its start) plays in
    // the file.
    // `shownFrom`, `shownTo`: the part of the song it is heard in.
    const auto drawSegment = [&](const cydaw::base::File& file, const double timelineStart, const double timelineDuration,
                                 const double shownFrom, const double shownTo, const ImU32 tint, const auto& sourceAt) {
        // A sound the project names and that is not there: silent, and said.
        if (std::ranges::find(missingAudio_, file) != missingAudio_.end()) {
            const auto left = std::max(lanesMin_.x, timeToX(shownFrom)) + dp(5.0f);
            const auto right = std::min(lanesMax_.x, timeToX(shownTo)) - dp(3.0f);
            if (right > left)
                ui::clippedText(list, ImVec2(left, centre - ImGui::GetFontSize() * 0.5f), right - left, p.record,
                                L("Son introuvable", "Sound not found"));
            return;
        }
        auto* thumbnail = waveforms_.get(file);
        if (thumbnail == nullptr || timelineDuration <= 0.0)
            return;
        if (!thumbnail->isFullyLoaded())
            host_.wake(2);
        const auto x0 = std::max(lanesMin_.x, timeToX(shownFrom));
        const auto x1 = std::min(lanesMax_.x, timeToX(shownTo));
        const auto channels = std::max(1, thumbnail->getNumChannels());
        const auto pixelSeconds = 1.0 / state_.pixelsPerSecond;
        for (auto x = std::floor(x0); x < x1; x += 1.0f) {
            const auto t = xToTime(x) - timelineStart;
            const auto a = sourceAt(t);
            const auto b = sourceAt(std::min(timelineDuration, t + pixelSeconds));
            const auto s0 = std::min(a, b);
            const auto s1 = std::max(std::max(a, b), s0 + 1.0e-5);
            auto low = 0.0f;
            auto high = 0.0f;
            for (auto channel = 0; channel < std::min(2, channels); ++channel) {
                float mn = 0.0f;
                float mx = 0.0f;
                thumbnail->getApproximateMinMax(s0, s1, channel, mn, mx);
                low = std::min(low, mn);
                high = std::max(high, mx);
            }
            if (high - low < 0.002f)
                continue;
            list->AddRectFilled(ImVec2(x, centre - high * half), ImVec2(x + 1.0f, centre - low * half + 1.0f), tint);
        }
    };
    const auto sourceDuration = clip.sourceDurationSeconds > 0.0 ? clip.sourceDurationSeconds : clip.durationSeconds;
    // A moment of the clip in its source: straight when it has no warp
    // marker (no allocation), else through them.
    const auto speed = sourceDuration / std::max(1.0e-6, clip.durationSeconds);
    const auto clipSource = [&clip, speed](const double t) {
        return clip.stretchMarkers.empty() ? clip.sourceOffsetSeconds + std::clamp(t, 0.0, clip.durationSeconds) * speed
                                           : app::AudioTrackController::clipSourceTime(clip, t);
    };
    const auto loop = window::loopOf(clip);
    if (clip.usesEventTimeline && !clip.events.empty()) {
        // As it is heard: up to its loop's end, then its loop again and again,
        // lighter.
        loop.each([&](const double from, const double to, const double at) {
            const auto x0 = timeToX(clip.startSeconds + at);
            const auto x1 = timeToX(clip.startSeconds + at + (to - from));
            if (x1 < lanesMin_.x || x0 > lanesMax_.x || x1 - x0 < 1.0f)
                return;
            for (const auto& event : clip.events) {
                const auto a = std::max(from, event.startSeconds);
                const auto b = std::min(to, event.startSeconds + event.durationSeconds);
                if (b <= a)
                    continue;
                const auto offset = clip.startSeconds + at - from;
                const auto eventSpeed = event.sourceDurationSeconds / std::max(1.0e-6, event.durationSeconds);
                drawSegment(event.sourceFile, offset + event.startSeconds, event.durationSeconds, offset + a, offset + b,
                            at > 0.0 ? theme::alpha(waveColour, 0.55f) : waveColour, [&event, eventSpeed](const double t) {
                                return event.stretchMarkers.empty()
                                           ? event.sourceOffsetSeconds + std::clamp(t, 0.0, event.durationSeconds) * eventSpeed
                                           : app::AudioTrackController::eventSourceTime(event, t);
                            });
                // Where one starts, a faint line.
                if (event.startSeconds > from + 1.0e-6) {
                    const auto x = timeToX(offset + event.startSeconds);
                    list->AddLine(ImVec2(x, bodyTop), ImVec2(x, bodyBottom), theme::alpha(p.text, at > 0.0 ? 0.15f : 0.3f), 1.0f);
                }
            }
        });
    } else if (!clip.comp.empty() && clip.takes.size() > 1) {
        // Each passage from the take that plays it.
        for (const auto& passage : clip.comp) {
            const auto& take = clip.takes[std::min(passage.take, clip.takes.size() - 1)];
            const auto length = passage.endSeconds - passage.startSeconds;
            const auto start = clip.startSeconds + passage.startSeconds;
            drawSegment(take.sourceFile, start, length, start, start + length, waveColour, [&](const double t) {
                return clipSource(passage.startSeconds + t) + take.shiftSeconds;
            });
            if (passage.startSeconds > 1.0e-6) {
                const auto x = timeToX(clip.startSeconds + passage.startSeconds);
                list->AddLine(ImVec2(x, bodyTop), ImVec2(x, bodyBottom), theme::alpha(p.text, 0.45f), 1.0f);
            }
        }
    } else {
        drawSegment(clip.sourceFile, clip.startSeconds, clip.durationSeconds, clip.startSeconds, clip.startSeconds + clip.durationSeconds,
                    waveColour, clipSource);
        // Its warp markers, small, on the header's edge.
        for (const auto& marker : clip.stretchMarkers)
            if (marker.timelineSeconds > 0.0 && marker.timelineSeconds < clip.durationSeconds) {
                const auto x = timeToX(clip.startSeconds + marker.timelineSeconds);
                list->AddTriangleFilled(ImVec2(x - dp(3.0f), bodyTop), ImVec2(x + dp(3.0f), bodyTop), ImVec2(x, bodyTop + dp(4.0f)),
                                        theme::alpha(p.text, 0.7f));
            }
    }
    drawLoop(list, hit, loop, [&](const double at) { return timeToX(clip.startSeconds + at); }, bodyTop, bodyBottom, p.text, hovered);
    // Fades.
    if (clip.fadeInSeconds > 0.0)
        list->AddLine(ImVec2(hit.min.x, bodyBottom), ImVec2(timeToX(clip.startSeconds + clip.fadeInSeconds), bodyTop),
                      theme::alpha(p.text, 0.6f), 1.0f);
    if (clip.fadeOutSeconds > 0.0)
        list->AddLine(ImVec2(timeToX(clip.startSeconds + clip.durationSeconds - clip.fadeOutSeconds), bodyTop),
                      ImVec2(hit.max.x, bodyBottom), theme::alpha(p.text, 0.6f), 1.0f);
    // Its fades' handles, to drag.
    if (hovered || selected) {
        const auto handle = dp(3.5f);
        const auto inX = timeToX(clip.startSeconds + clip.fadeInSeconds);
        const auto outX = timeToX(clip.startSeconds + clip.durationSeconds - clip.fadeOutSeconds);
        list->AddRectFilled(ImVec2(inX - handle, hit.min.y + headerHeight - handle), ImVec2(inX + handle, hit.min.y + headerHeight + handle),
                            p.text, dp(1.0f));
        list->AddRectFilled(ImVec2(outX - handle, hit.min.y + headerHeight - handle), ImVec2(outX + handle, hit.min.y + headerHeight + handle),
                            p.text, dp(1.0f));
    }
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.8f);
    // What it does beyond its sound: takes, transposition, stretch.
    cydaw::base::Text badges;
    if (clip.takes.size() > 1)
        badges << static_cast<int>(clip.takes.size()) << cydaw::base::Text::fromUTF8(L(" prises", " takes")) << (clip.comp.empty() ? "" : "*")
               << "  ";
    if (std::abs(clip.pitchSemitones) > 1.0e-6)
        badges << (clip.pitchSemitones > 0 ? "+" : "") << cydaw::base::Text(clip.pitchSemitones, std::abs(clip.pitchSemitones - std::round(clip.pitchSemitones)) > 1.0e-6 ? 2 : 0)
               << " st  ";
    // A clip of events has no speed of its own (each event has its own).
    if (clip.usesEventTimeline) {
        const auto heard = std::ranges::count_if(clip.events, [&clip](const auto& event) {
            return event.startSeconds < clip.durationSeconds && event.startSeconds + event.durationSeconds > std::min(0.0, clip.loopStartSeconds);
        });
        if (heard > 1)
            badges << static_cast<int>(heard) << cydaw::base::Text::fromUTF8(L(" sons", " sounds"));
    } else if (std::abs(sourceDuration - clip.durationSeconds) > 1.0e-4)
        badges << cydaw::base::Text(clip.durationSeconds / std::max(1.0e-6, sourceDuration) * 100.0, 0) << " %";
    if (badges.isNotEmpty() && hit.max.x - hit.min.x > dp(90.0f)) {
        const auto width = ImGui::CalcTextSize(badges.toRawUTF8()).x;
        list->AddText(ImVec2(std::min(hit.max.x, lanesMax_.x) - width - dp(4.0f), hit.min.y + (headerHeight - ImGui::GetFontSize()) * 0.5f),
                      readableOnColour(darker(colour, 0.15f)) ? p.bg0 : p.text, badges.toRawUTF8());
    }
    const auto name = clip.name.isNotEmpty() ? clip.name : clip.sourceFile.getFileNameWithoutExtension();
    ui::clippedText(list, ImVec2(std::max(hit.min.x, lanesMin_.x) + dp(4.0f), hit.min.y + (headerHeight - ImGui::GetFontSize()) * 0.5f),
                    hit.max.x - std::max(hit.min.x, lanesMin_.x) - dp(8.0f),
                    readableOnColour(darker(colour, 0.15f)) ? p.bg0 : p.text, name.toRawUTF8());
    ImGui::PopFont();
    list->PopClipRect();
    if (selected)
        list->AddRect(hit.min, hit.max, p.text, rounding, dp(1.5f));
    else if (hovered)
        list->AddRect(hit.min, hit.max, theme::alpha(p.text, 0.35f), rounding);
}

template <class ToX>
void ArrangementView::drawLoop(ImDrawList* list, const ClipHit& hit, const engine::ClipLoop& loop, const ToX& toX, const float top,
                               const float bottom, const ImU32 colour, const bool hovered)
{
    if (loop.turn > 0.0) {
        auto last = -1.0e9f;
        for (auto at = loop.end; at < loop.length - 1.0e-6; at += loop.turn) {
            const auto x = toX(at);
            if (x > lanesMax_.x)
                break;
            const auto first = at == loop.end;
            // (Turns too short to tell apart: none.)
            if (x >= lanesMin_.x && (first || x - last > dp(6.0f)))
                loopLine(list, x, top, bottom, first, theme::alpha(colour, first ? 0.75f : 0.35f));
            last = x;
        }
    }
    // Its loop is pulled out of the lower right corner: said there.
    if (hovered && hit.max.x - hit.min.x > dp(44.0f) && bottom - top > dp(20.0f)) {
        const auto side = dp(13.0f);
        const ImVec2 corner(hit.max.x - side - dp(3.0f), bottom - side);
        ui::picture::loop(list, corner, ImVec2(corner.x + side, corner.y + side), theme::alpha(colour, handleUnder_ == Drag::loopRight ? 1.0f : 0.6f));
    }
}

void ArrangementView::drawMidiClip(ImDrawList* list, const ClipHit& hit, const MidiClip& clip, const bool selected,
                                   const bool hovered)
{
    const auto& p = theme::palette();
    const auto colour = theme::fromArgb(clip.colour != 0 ? clip.colour : 0xff4fd3aeu);
    const auto rounding = dp(3.0f);
    const auto headerHeight = std::min(dp(14.0f), (hit.max.y - hit.min.y) * 0.35f);
    list->AddRectFilled(hit.min, hit.max, darker(colour, hovered ? 0.62f : 0.70f), rounding);
    list->AddRectFilled(hit.min, ImVec2(hit.max.x, hit.min.y + headerHeight), darker(colour, 0.15f), rounding,
                        ImDrawFlags_RoundCornersTop);
    list->PushClipRect(ImVec2(std::max(hit.min.x, lanesMin_.x), hit.min.y), ImVec2(std::min(hit.max.x, lanesMax_.x), hit.max.y), true);
    const auto loop = clip.loop();
    if (!clip.notes.empty()) {
        auto low = 127;
        auto high = 0;
        for (const auto& note : clip.notes) {
            low = std::min(low, note.noteNumber);
            high = std::max(high, note.noteNumber);
        }
        low = std::max(0, low - 2);
        high = std::min(127, high + 2);
        const auto range = std::max(6, high - low + 1);
        const auto bodyTop = hit.min.y + headerHeight + dp(2.0f);
        const auto bodyHeight = hit.max.y - dp(2.0f) - bodyTop;
        const auto noteHeight = std::max(1.5f, bodyHeight / static_cast<float>(range));
        const auto& engine = studio_.engine();
        const auto noteColour = theme::brighter(colour, 0.3f);
        // As it is heard, its loop's turns included.
        clip.eachHeard([&](const auto& note, const double start, const double end, double) {
            const auto x0 = timeToX(engine.timeAtBeat(clip.startBeats + start));
            if (x0 > lanesMax_.x)
                return;
            const auto x1 = std::max(x0 + 1.5f, timeToX(engine.timeAtBeat(clip.startBeats + end)));
            if (x1 < lanesMin_.x)
                return;
            const auto yy = bodyTop + static_cast<float>(high - note.noteNumber) / static_cast<float>(range) * bodyHeight;
            // (Its loop's turns lighter.)
            list->AddRectFilled(ImVec2(x0, yy), ImVec2(x1, yy + noteHeight),
                                loop.turn > 0.0 && start >= loop.end - 1.0e-9 ? theme::alpha(noteColour, 0.55f) : noteColour, 1.0f);
        });
    }
    drawLoop(list, hit, loop, [&](const double at) { return timeToX(studio_.engine().timeAtBeat(clip.startBeats + at)); },
             hit.min.y + headerHeight + dp(2.0f), hit.max.y - dp(2.0f), p.text, hovered);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.8f);
    ui::clippedText(list, ImVec2(std::max(hit.min.x, lanesMin_.x) + dp(4.0f), hit.min.y + (headerHeight - ImGui::GetFontSize()) * 0.5f),
                    hit.max.x - std::max(hit.min.x, lanesMin_.x) - dp(8.0f),
                    readableOnColour(darker(colour, 0.15f)) ? p.bg0 : p.text, clip.name.toRawUTF8());
    ImGui::PopFont();
    list->PopClipRect();
    const auto edited = state_.editedClip && state_.editedClip->clipId == clip.id && state_.editedClip->track.midi;
    if (selected)
        list->AddRect(hit.min, hit.max, p.text, rounding, dp(1.5f));
    else if (hovered || edited)
        list->AddRect(hit.min, hit.max, theme::alpha(edited ? colour : p.text, edited ? 0.9f : 0.35f), rounding);
}

void ArrangementView::drawHeader(const TrackRef& track, const ImVec2 min, const ImVec2 max, const int index)
{
    const auto& p = theme::palette();
    auto* list = ImGui::GetWindowDrawList();
    const auto selected = state_.selectedTrack && *state_.selectedTrack == track;
    const auto colour = theme::fromArgb(studio_.trackColour(track));
    // A group: tinted with its colour; its tracks one step in, its colour
    // on their left.
    const auto group = studio_.isGroupTrack(track);
    const auto inGroup = studio_.groupOf(track);
    const auto groupColour = group ? colour : inGroup ? theme::fromArgb(studio_.trackColour(*inGroup)) : colour;
    auto fill = selected ? p.bg3 : p.bg2;
    if (group || inGroup)
        fill = theme::mix(fill, groupColour | 0xff000000u, group ? 0.26f : 0.1f);
    list->AddRectFilled(min, max, fill);
    if (inGroup) {
        list->AddRectFilled(min, ImVec2(min.x + dp(4.0f), max.y), groupColour);
        list->AddRectFilled(ImVec2(min.x + dp(8.0f), min.y + dp(3.0f)), ImVec2(min.x + dp(11.0f), max.y - dp(3.0f)), colour, dp(1.5f));
    } else {
        list->AddRectFilled(min, ImVec2(min.x + dp(4.0f), max.y), colour);
    }
    list->AddLine(ImVec2(min.x, max.y - 0.5f), ImVec2(max.x, max.y - 0.5f), p.line);

    ImGui::PushID(index);
    ImGui::PushID(track.midi ? "m" : "a");
    // Clicking the header selects the track; the controls sit on top.
    ImGui::SetCursorScreenPos(min);
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##headerSelect", ImVec2(max.x - min.x, std::max(1.0f, max.y - min.y)));
    ui::recordSpot("track-header:" + studio_.trackName(track).toStdString());
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        // Ctrl: one more or one less; Shift: one more (Ctrl+G groups them).
        if (ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift)
            state_.pickTrack(track, ImGui::GetIO().KeyCtrl);
        else
            state_.selectTrack(track);
        state_.focused = Panel::arrangement;
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        if (!state_.isTrackPicked(track))
            state_.selectTrack(track);
        state_.contextRequest = ContextRequest { ContextRequest::Kind::track, track };
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        renamingTrack_ = track;
        focusRename_ = true;
        std::snprintf(renameBuffer_, sizeof(renameBuffer_), "%s", studio_.trackName(track).toRawUTF8());
    }

    const auto padding = dp(inGroup ? 17.0f : 10.0f);
    const auto name = studio_.trackName(track);
    if (renamingTrack_ && *renamingTrack_ == track) {
        ImGui::SetCursorScreenPos(ImVec2(min.x + padding, min.y + dp(4.0f)));
        ImGui::SetNextItemWidth(max.x - min.x - padding - dp(8.0f));
        if (focusRename_) {
            ImGui::SetKeyboardFocusHere();
            focusRename_ = false;
        }
        if (ImGui::InputText("##rename", renameBuffer_, sizeof(renameBuffer_),
                             ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
            studio_.setTrackName(track, cydaw::base::Text::fromUTF8(renameBuffer_));
            renamingTrack_.reset();
        } else if (ImGui::IsItemDeactivated()) {
            renamingTrack_.reset();
        }
    } else {
        auto nameLeft = min.x + padding;
        auto nameRight = max.x - dp(30.0f);
        if (group) {
            // Its folder; on the right, how many tracks it holds and its fold.
            const auto folded = studio_.isFolded(track);
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.85f);
            list->AddText(ImVec2(nameLeft, min.y + dp(6.0f)), p.text, icon::folder);
            nameLeft += ImGui::CalcTextSize(icon::folder).x + dp(5.0f);
            const auto count = std::to_string(studio_.groupMembers(track).size());
            const auto countWidth = ImGui::CalcTextSize(count.c_str()).x;
            const ImVec2 badge(max.x - dp(26.0f) - countWidth - dp(6.0f), min.y + dp(5.0f));
            list->AddRectFilled(badge, ImVec2(badge.x + countWidth + dp(6.0f), badge.y + ImGui::GetFontSize() + dp(2.0f)),
                                colour | 0xff000000u, dp(3.0f));
            list->AddText(ImVec2(badge.x + dp(3.0f), badge.y + dp(1.0f)), p.bg0 | 0xff000000u, count.c_str());
            ImGui::PopFont();
            nameRight = badge.x - dp(4.0f);
            ImGui::SetCursorScreenPos(ImVec2(max.x - dp(24.0f), min.y + dp(2.0f)));
            if (ImGui::InvisibleButton("##fold", ImVec2(dp(20.0f), dp(20.0f))))
                studio_.setFolded(track, !folded);
            const auto foldHovered = ImGui::IsItemHovered();
            ui::tooltip(folded ? L("Montrer les pistes du groupe", "Show the group's tracks")
                               : L("Replier les pistes du groupe", "Fold the group's tracks"));
            const ImVec2 c(max.x - dp(14.0f), min.y + dp(12.0f));
            const auto r = dp(4.0f);
            const auto ink = foldHovered ? p.accent : p.text;
            if (folded)
                list->AddTriangleFilled(ImVec2(c.x - r * 0.6f, c.y - r), ImVec2(c.x - r * 0.6f, c.y + r), ImVec2(c.x + r, c.y), ink);
            else
                list->AddTriangleFilled(ImVec2(c.x - r, c.y - r * 0.6f), ImVec2(c.x + r, c.y - r * 0.6f), ImVec2(c.x, c.y + r), ink);
        }
        ImGui::PushFont(theme::boldFont(), 0.0f);
        ui::clippedText(list, ImVec2(nameLeft, min.y + dp(5.0f)), nameRight - nameLeft, p.text, name.toRawUTF8());
        ImGui::PopFont();
        if (!group) {
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.78f);
            const auto hybrid = studio_.companionOf(track).has_value();
            list->AddText(ImVec2(max.x - dp(30.0f), min.y + dp(7.0f)), hybrid ? p.accent : track.midi ? p.midi : p.audio,
                          track.isMaster() ? "MAIN" : studio_.isBusTrack(track) ? "BUS" : hybrid ? "HYB" : track.midi ? "MIDI" : "AUDIO");
            ImGui::PopFont();
        }
    }

    // Mute, solo, arm and a level, when the lane is tall enough.
    if (max.y - min.y >= dp(40.0f)) {
        auto mix = studio_.trackMix(track);
        const auto size = ImVec2(dp(20.0f), dp(17.0f));
        ImGui::SetCursorScreenPos(ImVec2(min.x + padding, max.y - size.y - dp(6.0f)));
        ImGui::PushFont(theme::boldFont(), ImGui::GetStyle().FontSizeBase * 0.78f);
        auto changed = false;
        {
            const auto [key, name] = control_targets::forTrackLearn(studio_, track, "mute", ui::Ls("Muet", "Mute"));
            const ui::LearnScope learn(key, name);
            changed |= ui::toggle("M", &mix.muted, p.mute, size, L("Muet", "Mute"));
        }
        ImGui::SameLine(0.0f, dp(3.0f));
        {
            const auto [key, name] = control_targets::forTrackLearn(studio_, track, "solo", "Solo");
            const ui::LearnScope learn(key, name);
            ImGui::BeginDisabled(track.master);
            changed |= ui::toggle("S", &mix.solo, p.solo, size, L("Solo", "Solo"));
            ImGui::EndDisabled();
        }
        ImGui::SameLine(0.0f, dp(3.0f));
        {
            const auto [key, name] = control_targets::forTrackLearn(studio_, track, "arm", ui::Ls("Armer", "Arm"));
            const ui::LearnScope learn(key, name);
            ImGui::BeginDisabled(track.master || studio_.isBusTrack(track));
            changed |= ui::toggle("R", &mix.armed, p.record, size,
                                  track.midi ? L("Armer : le clavier joue cette piste", "Arm: the keyboard plays this track")
                                             : L("Armer pour l'enregistrement", "Arm for recording"));
            ImGui::EndDisabled();
        }
        ImGui::SameLine(0.0f, dp(3.0f));
        auto automation = studio_.automationVisible(track);
        if (ui::toggle("A", &automation, p.control, size,
                       L("Automation : le volume ou un paramètre d'un périphérique", "Automation: the volume or a device's parameter")))
            studio_.setAutomationVisible(track, automation);
        ImGui::PopFont();
        if (changed)
            studio_.setTrackMix(track, mix);
        ImGui::SameLine(0.0f, dp(6.0f));
        const auto meterState = studio_.trackMeter(track);
        const auto meterPos = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(meterPos.x, meterPos.y + size.y * 0.25f));
        ui::meter("##laneMeter", ImVec2(max.x - meterPos.x - dp(8.0f), size.y * 0.5f), meterState.peak[0], meterState.peak[1],
                  meterState.rms[0], meterState.rms[1], false);
    }

    // The bottom edge resizes the lane.
    ImGui::SetCursorScreenPos(ImVec2(min.x, max.y - dp(3.0f)));
    ImGui::InvisibleButton("##laneResize", ImVec2(max.x - min.x, dp(5.0f)));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    if (ImGui::IsItemActivated()) {
        resizeTrack_ = track;
        resizeStartHeight_ = laneDisplayHeight(track);
    }
    if (ImGui::IsItemActive()) {
        const auto height = resizeStartHeight_ + ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f).y;
        studio_.setLaneHeight(track, static_cast<int>(height / ImGui::GetStyle().FontScaleDpi / kLaneScale
                                                      / std::max(0.1f, state_.laneZoom)));
    }
    ImGui::PopID();
    ImGui::PopID();
}

// ---- Input -------------------------------------------------------------------------------------

void ArrangementView::handleLaneInput(const std::vector<ClipHit>& clips, const std::vector<LaneHit>& lanes,
                                      const bool clicksTaken)
{
    auto& io = ImGui::GetIO();
    const auto hovered = ImGui::IsItemHovered();
    const auto clickable = hovered && !clicksTaken;
    const auto mouse = io.MousePos;
    const auto edge = dp(6.0f);

    const ClipHit* under = nullptr;
    for (auto it = clips.rbegin(); it != clips.rend(); ++it)
        if (mouse.x >= it->min.x && mouse.x < it->max.x && mouse.y >= it->min.y && mouse.y < it->max.y) {
            under = &*it;
            break;
        }

    // Wheel: scroll, Shift sideways, Ctrl zooms around the pointer.
    if (hovered && io.MouseWheel != 0.0f) {
        if (io.KeyCtrl)
            zoom(io.MouseWheel > 0.0f ? 1.18f : 1.0f / 1.18f, mouse.x);
        else if (io.KeyShift)
            state_.scrollSeconds = std::max(0.0, state_.scrollSeconds - io.MouseWheel * 80.0 / state_.pixelsPerSecond);
        else
            state_.scrollY -= io.MouseWheel * dp(48.0f);
    }
    if (hovered && io.MouseWheelH != 0.0f)
        state_.scrollSeconds = std::max(0.0, state_.scrollSeconds - io.MouseWheelH * 80.0 / state_.pixelsPerSecond);
    // Middle drag pans.
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f)) {
        state_.scrollSeconds = std::max(0.0, state_.scrollSeconds - io.MouseDelta.x / state_.pixelsPerSecond);
        state_.scrollY -= io.MouseDelta.y;
    }

    // An audio clip's fade handle under the pointer: at the top, where its
    // fade in ends or its fade out starts.
    // Anything else of a clip to take: its loop's first turn, where it ends;
    // its edges, over their lower half for its loop on the right; with Alt,
    // to stretch it.
    const auto handleOf = [&](const Drag fade) -> Drag {
        if (under == nullptr || fade != Drag::none)
            return fade;
        const auto height = under->max.y - under->min.y;
        const auto low = mouse.y > under->min.y + height * 0.5f;
        // (A clip two edges wide: its middle still moves it.)
        const auto reach = std::min(edge, (under->max.x - under->min.x) * 0.3f);
        if (mouse.x - under->min.x < reach)
            return io.KeyAlt ? Drag::stretchLeft : Drag::trimLeft;
        if (under->max.x - mouse.x < reach)
            return io.KeyAlt ? Drag::stretchRight : low && height > dp(26.0f) ? Drag::loopRight : Drag::trimRight;
        if (low && std::abs(mouse.x - loopEndX(under->ref)) < dp(4.0f))
            return Drag::loopLength;
        return io.KeyCtrl ? Drag::slide : Drag::move;
    };
    const auto fadeUnder = [&]() -> Drag {
        if (under == nullptr || under->ref.track.midi)
            return Drag::none;
        const auto* clip = findAudioClip(studio_.engine(), under->ref.track.audioIndex, under->ref.clipId);
        if (clip == nullptr)
            return Drag::none;
        const auto headerHeight = std::min(dp(14.0f), (under->max.y - under->min.y) * 0.35f);
        if (std::abs(mouse.y - (under->min.y + headerHeight)) > dp(6.0f))
            return Drag::none;
        if (std::abs(mouse.x - timeToX(clip->startSeconds + clip->fadeInSeconds)) < dp(6.0f))
            return Drag::fadeIn;
        if (std::abs(mouse.x - timeToX(clip->startSeconds + clip->durationSeconds - clip->fadeOutSeconds)) < dp(6.0f))
            return Drag::fadeOut;
        return Drag::none;
    }();
    const auto handle = handleOf(fadeUnder);
    // Cursor feedback.
    handleUnder_ = drag_ != Drag::none ? drag_ : clickable && under != nullptr ? handle : Drag::none;
    switch (handleUnder_) {
    case Drag::fadeIn:
    case Drag::fadeOut:
    case Drag::slide:
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        break;
    case Drag::trimLeft:
    case Drag::trimRight:
    case Drag::loopRight:
    case Drag::loopLength:
    case Drag::stretchLeft:
    case Drag::stretchRight:
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        break;
    default:
        break;
    }
    // What its handle does, after a moment on it.
    if (drag_ == Drag::none && handleUnder_ != Drag::none && handleUnder_ != Drag::move && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
        const auto* text = handleUnder_ == Drag::trimLeft       ? L("Début du clip\nAlt : étirer", "Start of the clip\nAlt: stretch")
                           : handleUnder_ == Drag::trimRight    ? L("Fin du clip\nAlt : étirer", "End of the clip\nAlt: stretch")
                           : handleUnder_ == Drag::loopRight    ? L("Répéter le clip", "Repeat the clip")
                           : handleUnder_ == Drag::loopLength   ? L("Longueur de la boucle", "Length of the loop")
                           : handleUnder_ == Drag::slide        ? L("Glisser : décaler le contenu\nClic : ajouter à la sélection",
                                                                    "Drag: slide the content\nClick: add to the selection")
                           : handleUnder_ == Drag::fadeIn       ? L("Fondu d'entrée", "Fade in")
                           : handleUnder_ == Drag::fadeOut      ? L("Fondu de sortie", "Fade out")
                                                                : L("Étirer", "Stretch");
        ImGui::SetTooltip("%s", text);
    }

    if (clickable && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        state_.focused = Panel::arrangement;
        const auto* lane = laneAt(lanes, mouse.y);
        if (lane != nullptr)
            state_.selectTrack(lane->track);
        if (under != nullptr) {
            if (under->midi)
                state_.editedClip = under->ref;
            // Ctrl: one more or one less picked, or its content slid when
            // it is dragged. (One less: when it is let go where it was.)
            dropOnRelease_ = handle == Drag::slide && state_.isSelected(under->ref);
            if (handle == Drag::slide) {
                if (!state_.isSelected(under->ref))
                    state_.selectedClips.push_back(under->ref);
            } else if (handle != Drag::move || !state_.isSelected(under->ref)) {
                state_.selectedClips = { under->ref };
            }
            beginDrag(handle, under->ref);
        } else {
            if (!io.KeyCtrl)
                state_.selectedClips.clear();
            beginDrag(Drag::box);
        }
    }
    if (clickable && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        if (under != nullptr) {
            openInEditor(under->ref);
        } else if (const auto* lane = laneAt(lanes, mouse.y); lane != nullptr && mouse.y < lane->clipBottom) {
            if (lane->track.isMaster())
                studio_.setAutomationVisible(lane->track, true);
            else if (lane->track.midi)
                createMidiClipAt(lane->track, xToTime(mouse.x));
            else if (studio_.isBusTrack(lane->track))
                createAutomationClipAt(lane->track, xToTime(mouse.x));
        }
    }
    if (clickable && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (under != nullptr) {
            if (!state_.isSelected(under->ref))
                state_.selectedClips = { under->ref };
            contextClip_ = under->ref;
            ImGui::OpenPopup(clipPopupId_);
        } else if (const auto* lane = laneAt(lanes, mouse.y)) {
            state_.selectTrack(lane->track);
            contextTrack_ = lane->track;
            contextSeconds_ = xToTime(mouse.x);
            ImGui::OpenPopup(trackPopupId_);
        }
    }

    if (drag_ != Drag::none && drag_ != Drag::seek && drag_ != Drag::loop && drag_ != Drag::navigate) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
            applyDrag(lanes);
        else
            endDrag(lanes);
    }

    // Box selection follows the pointer.
    if (drag_ == Drag::box) {
        const ImVec2 a(std::min(dragStartMouse_.x, mouse.x), std::min(dragStartMouse_.y, mouse.y));
        const ImVec2 b(std::max(dragStartMouse_.x, mouse.x), std::max(dragStartMouse_.y, mouse.y));
        if (b.x - a.x > 3.0f || b.y - a.y > 3.0f) {
            std::vector<ClipRef> inside;
            for (const auto& clip : clips)
                if (clip.max.x >= a.x && clip.min.x <= b.x && clip.max.y >= a.y && clip.min.y <= b.y)
                    inside.push_back(clip.ref);
            state_.selectedClips = inside;
        }
    }
}

float ArrangementView::loopEndX(const ClipRef& ref) const
{
    const auto& engine = studio_.engine();
    if (ref.track.midi) {
        const auto* clip = findMidiClip(engine, ref.track.midiId, ref.clipId);
        return clip != nullptr && clip->turnBeats() > 0.0 ? timeToX(engine.timeAtBeat(clip->startBeats + clip->loopEndBeats)) : -1.0e9f;
    }
    const auto* clip = findAudioClip(engine, ref.track.audioIndex, ref.clipId);
    return clip != nullptr && window::loopOf(*clip).turn > 0.0 ? timeToX(clip->startSeconds + clip->loopEndSeconds) : -1.0e9f;
}

void ArrangementView::beginDrag(const Drag drag, const std::optional<ClipRef>& grabbed)
{
    drag_ = drag;
    dragStartMouse_ = ImGui::GetIO().MousePos;
    dragStartTime_ = xToTime(dragStartMouse_.x);
    dragOrigins_.clear();
    dragLaneTrack_.reset();
    if (drag == Drag::box)
        return;
    auto& engine = studio_.engine();
    // The one grabbed first: the grid is its own. Only moving takes the
    // others along.
    auto refs = state_.selectedClips;
    if (grabbed) {
        std::erase(refs, *grabbed);
        if (drag != Drag::move)
            refs.clear();
        refs.insert(refs.begin(), *grabbed);
    }
    for (const auto& ref : refs) {
        Origin origin;
        origin.ref = ref;
        if (!ref.track.midi) {
            const auto* clip = findAudioClip(engine, ref.track.audioIndex, ref.clipId);
            if (clip == nullptr)
                continue;
            origin.start = clip->startSeconds;
            origin.duration = clip->durationSeconds;
            if (drag != Drag::move)
                origin.audio = *clip;
        } else {
            const auto* clip = findMidiClip(engine, ref.track.midiId, ref.clipId);
            if (clip == nullptr)
                continue;
            origin.start = engine.timeAtBeat(clip->startBeats);
            origin.duration = engine.timeAtBeat(clip->startBeats + clip->lengthBeats) - origin.start;
            if (drag != Drag::move)
                origin.midi = *clip;
        }
        dragOrigins_.push_back(origin);
    }
    if (dragOrigins_.empty()) {
        drag_ = Drag::none;
        return;
    }
    if (drag != Drag::box)
        if (const auto tracks = pickedMidiTracks(); !tracks.empty())
            rememberMidiClips(tracks);
    engine.beginArrangementEditBatch();
}

void ArrangementView::applyDrag(const std::vector<LaneHit>& lanes)
{
    auto& engine = studio_.engine();
    const auto& io = ImGui::GetIO();
    if (drag_ == Drag::box || dragOrigins_.empty())
        return;
    const auto& lead = dragOrigins_.front();
    const auto mouseTime = xToTime(io.MousePos.x);
    if (drag_ == Drag::move) {
        if (std::abs(io.MousePos.x - dragStartMouse_.x) < 3.0f && std::abs(io.MousePos.y - dragStartMouse_.y) < 3.0f)
            return;
        auto delta = snap(lead.start + (mouseTime - dragStartTime_)) - lead.start;
        for (const auto& origin : dragOrigins_)
            delta = std::max(delta, -origin.start);
        for (const auto& origin : dragOrigins_) {
            if (!origin.ref.track.midi)
                (void) engine.moveAudioClip(origin.ref.track.audioIndex, origin.ref.clipId, origin.start + delta);
            else
                (void) engine.setMidiClipStartBeats(origin.ref.track.midiId, origin.ref.clipId, engine.beatAtTime(origin.start + delta));
        }
        // Any track's lane takes the clips (a hybrid track's companion the
        // other kind); a bus, its own kind only.
        if (const auto* lane = laneAt(lanes, io.MousePos.y);
            lane != nullptr && !lane->track.master && (lane->track.midi == lead.ref.track.midi || !studio_.isBusTrack(lane->track)))
            dragLaneTrack_ = lane->track;
        studio_.markDirty();
    } else if (drag_ == Drag::fadeIn || drag_ == Drag::fadeOut) {
        if (lead.ref.track.midi)
            return;
        // A fade as long as dragged (not past the other one).
        auto clip = lead.audio;
        const auto inside = std::clamp(mouseTime - lead.start, 0.0, lead.duration);
        if (drag_ == Drag::fadeIn)
            clip.fadeInSeconds = std::min(inside, lead.duration - clip.fadeOutSeconds);
        else
            clip.fadeOutSeconds = std::min(lead.duration - inside, lead.duration - clip.fadeInSeconds);
        (void) engine.replaceAudioClip(lead.ref.track.audioIndex, std::move(clip));
        studio_.markDirty();
    } else {
        // (Ctrl and a click pick: the content moves only once dragged.)
        if (drag_ == Drag::slide && std::abs(io.MousePos.x - dragStartMouse_.x) < 3.0f && dropOnRelease_.value_or(true))
            return;
        if (drag_ == Drag::slide)
            dropOnRelease_ = false;
        const auto end = drag_ == Drag::trimRight || drag_ == Drag::loopRight || drag_ == Drag::stretchRight;
        const auto from = drag_ == Drag::loopLength ? xToTime(dragStartMouse_.x) : lead.start + (end ? lead.duration : 0.0);
        const auto wanted = from + (mouseTime - dragStartTime_);
        // (Alt is what stretches, there: not the magnet's opposite.)
        if (drag_ == Drag::stretchLeft || drag_ == Drag::stretchRight)
            applyHandle(state_.arrangementSnap && state_.snapBeats > 0.0 ? snap(wanted, true) : std::max(0.0, wanted));
        else
            applyHandle(snap(wanted));
    }
}

void ArrangementView::applyHandle(const double seconds)
{
    if (dragOrigins_.empty())
        return;
    // Always from the clip as it was: what an edge passed over comes back
    // when it does.
    auto& engine = studio_.engine();
    const auto& lead = dragOrigins_.front();
    const auto by = seconds - lead.start;
    // A loop pulled out of a clip that had none is all it plays; pushed back
    // inside it, only its length.
    const auto beatSeconds = 60.0 / std::max(20.0, engine.tempo());
    if (!lead.ref.track.midi) {
        auto clip = lead.audio;
        switch (drag_) {
        case Drag::trimLeft:
            (void) window::moveLeftEdge(clip, std::min(by, lead.duration - kMinimumClipSeconds));
            break;
        case Drag::trimRight:
            (void) window::moveRightEdge(clip, std::max(kMinimumClipSeconds, by));
            break;
        case Drag::loopRight:
            if (!clip.looping && by > lead.duration + 1.0e-6 && !window::setLoop(clip, true, 0.0, lead.duration)) {
                report(ui::Ls("Ce clip a plusieurs prises : aplatissez-les pour le répéter", "This clip has several takes: flatten them to repeat it"),
                       true);
                return;
            }
            (void) window::moveRightEdge(clip, std::max(kMinimumClipSeconds, by));
            break;
        case Drag::loopLength:
            (void) window::setLoop(clip, true, clip.loopStartSeconds,
                                   std::clamp(by, std::max(0.0, clip.loopStartSeconds) + window::shortestTurn, lead.duration));
            break;
        case Drag::slide:
            (void) window::slideContent(clip, by);
            break;
        case Drag::stretchRight:
            window::stretch(clip, std::max(kMinimumClipSeconds, by));
            break;
        case Drag::stretchLeft: {
            const auto length = std::max(kMinimumClipSeconds, lead.duration - by);
            window::stretch(clip, length);
            clip.startSeconds = std::max(0.0, lead.start + lead.duration - length);
            break;
        }
        default:
            return;
        }
        (void) engine.replaceAudioClip(lead.ref.track.audioIndex, std::move(clip));
    } else {
        auto clip = lead.midi;
        const auto beats = engine.beatAtTime(std::max(0.0, seconds)) - clip.startBeats;
        switch (drag_) {
        case Drag::trimLeft:
            (void) window::moveLeftEdge(clip, beats, beatSeconds);
            break;
        case Drag::trimRight:
            (void) window::moveRightEdge(clip, beats);
            break;
        case Drag::loopRight:
            if (!clip.looping && beats > clip.lengthBeats + 1.0e-6)
                window::setLoop(clip, true, 0.0, clip.lengthBeats);
            (void) window::moveRightEdge(clip, beats);
            break;
        case Drag::loopLength:
            window::setLoop(clip, true, clip.loopStartBeats,
                            std::clamp(beats, std::max(0.0, clip.loopStartBeats) + window::shortestNote, clip.lengthBeats));
            break;
        case Drag::slide:
            (void) window::slideContent(clip, beats, beatSeconds);
            break;
        case Drag::stretchRight:
            window::stretch(clip, beats);
            break;
        case Drag::stretchLeft: {
            const auto end = clip.startBeats + clip.lengthBeats;
            window::stretch(clip, clip.lengthBeats - beats);
            clip.startBeats = std::max(0.0, end - clip.lengthBeats);
            break;
        }
        default:
            return;
        }
        (void) replaceMidiClip(lead.ref.track, std::move(clip));
    }
    studio_.markDirty();
}

void ArrangementView::endDrag(const std::vector<LaneHit>&)
{
    auto& engine = studio_.engine();
    // Clips moved to another lane: onto that track's part of their kind (its
    // companion made when it has none: the track becomes hybrid).
    std::optional<TrackRef> landing;
    if (drag_ == Drag::move && dragLaneTrack_ && !dragOrigins_.empty()
        && !(*dragLaneTrack_ == studio_.shownTrackOf(dragOrigins_.front().ref.track)))
        if (const auto part = studio_.makePartFor(*dragLaneTrack_, dragOrigins_.front().ref.track.midi);
            part && !(*part == dragOrigins_.front().ref.track))
            landing = part;
    // Clips of several tracks keep their tracks: shifted by an offset of the
    // engine's places they would land on others than shown (a bus, a hybrid
    // track's hidden part, tracks reordered).
    if (landing
        && std::any_of(dragOrigins_.begin(), dragOrigins_.end(), [this](const auto& origin) {
               return !(origin.ref.track == dragOrigins_.front().ref.track);
           }))
        landing.reset();
    if (landing && !landing->midi) {
        // Audio clips moved to another audio track.
        const auto from = static_cast<int>(dragOrigins_.front().ref.track.audioIndex);
        const auto to = static_cast<int>(landing->audioIndex);
        std::vector<std::vector<std::uint64_t>> byTrack(engine.trackCount());
        for (const auto& origin : dragOrigins_)
            if (!origin.ref.track.midi && origin.ref.track.audioIndex < byTrack.size())
                byTrack[origin.ref.track.audioIndex].push_back(origin.ref.clipId);
        const auto moved = engine.moveAudioClipsAcrossTracks(byTrack, to - from, 0.0);
        if (moved.succeeded) {
            state_.selectedClips.clear();
            for (std::size_t index = 0; index < moved.clipIdsByTrack.size(); ++index)
                for (const auto id : moved.clipIdsByTrack[index])
                    state_.selectedClips.push_back({ { false, index, 0 }, id });
        }
    } else if (landing && landing->midi) {
        // MIDI clips moved to another instrument track: copied, then removed.
        std::vector<ClipRef> moved;
        alsoRememberMidiClips(*landing);
        for (const auto& origin : dragOrigins_) {
            if (!origin.ref.track.midi)
                continue;
            const auto* clip = findMidiClip(engine, origin.ref.track.midiId, origin.ref.clipId);
            if (clip == nullptr)
                continue;
            const auto added = addMidiClips(*landing, { *clip });
            if (added.empty())
                continue;
            (void) engine.removeMidiClip(origin.ref.track.midiId, origin.ref.clipId);
            if (state_.editedClip && *state_.editedClip == origin.ref)
                state_.editedClip = ClipRef { *landing, added.front() };
            moved.push_back({ *landing, added.front() });
        }
        if (!moved.empty())
            state_.selectedClips = moved;
    }
    if (drag_ != Drag::box && drag_ != Drag::none) {
        (void) engine.endArrangementEditBatch();
        keepMidiClipsStep();
    }
    // Ctrl and a click on one that was picked: one less.
    if (drag_ == Drag::slide && dropOnRelease_.value_or(false) && !dragOrigins_.empty())
        std::erase(state_.selectedClips, dragOrigins_.front().ref);
    dropOnRelease_.reset();
    drag_ = Drag::none;
    dragOrigins_.clear();
    dragLaneTrack_.reset();
}

void ArrangementView::handleKeys()
{
    const auto& io = ImGui::GetIO();
    // An automation lane clicked last has the keys (its points).
    if (io.WantTextInput || !focusedCurve_.isEmpty())
        return;
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false))
        deleteSelection();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false))
        duplicateSelection();
    if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false))
        splitSelectionAtPlayhead();
    // (Ctrl+J is the bottom panel's.)
    if (io.KeyCtrl && io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_J, false))
        consolidateSelection();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false))
        selectAll();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false))
        (void) copySelection();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_X, false))
        cutSelection();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false))
        paste();
}

// ---- Commands ----------------------------------------------------------------------------------

void ArrangementView::report(const cydaw::base::Text& message, const bool error)
{
    state_.status = message;
    state_.statusIsError = error;
    state_.statusTime = ImGui::GetTime();
}

void ArrangementView::removeClips(const std::vector<ClipRef>& clips)
{
    auto& engine = studio_.engine();
    std::vector<TrackRef> midiTracks;
    for (const auto& ref : clips)
        if (ref.track.midi && std::find(midiTracks.begin(), midiTracks.end(), ref.track) == midiTracks.end())
            midiTracks.push_back(ref.track);
    if (!midiTracks.empty())
        rememberMidiClips(midiTracks);
    engine.beginArrangementEditBatch();
    for (const auto& ref : clips) {
        if (!ref.track.midi)
            (void) engine.removeAudioClip(ref.track.audioIndex, ref.clipId);
        else
            (void) engine.removeMidiClip(ref.track.midiId, ref.clipId);
    }
    (void) engine.endArrangementEditBatch();
    keepMidiClipsStep();
    forgetMissingClips();
    studio_.markDirty();
}

void ArrangementView::colourSelection(const std::uint32_t colour)
{
    auto& engine = studio_.engine();
    std::vector<TrackRef> midiTracks;
    for (const auto& ref : state_.selectedClips)
        if (ref.track.midi && std::find(midiTracks.begin(), midiTracks.end(), ref.track) == midiTracks.end())
            midiTracks.push_back(ref.track);
    if (!midiTracks.empty())
        rememberMidiClips(midiTracks);
    engine.beginArrangementEditBatch();
    for (const auto& ref : state_.selectedClips)
        if (ref.track.midi)
            (void) engine.setMidiClipPresentation(ref.track.midiId, ref.clipId, {}, colour);
        else
            (void) engine.setAudioClipPresentation(ref.track.audioIndex, ref.clipId, {}, colour);
    (void) engine.endArrangementEditBatch();
    keepMidiClipsStep();
    studio_.markDirty();
}

void ArrangementView::eachPicked(const std::function<AudioClip(const TrackRef&, AudioClip)>& audio,
                                 const std::function<MidiClip(const TrackRef&, MidiClip)>& midi)
{
    auto& engine = studio_.engine();
    if (state_.selectedClips.empty())
        return;
    if (const auto tracks = pickedMidiTracks(); !tracks.empty())
        rememberMidiClips(tracks);
    engine.beginArrangementEditBatch();
    for (const auto& ref : state_.selectedClips)
        if (!ref.track.midi) {
            if (const auto* clip = findAudioClip(engine, ref.track.audioIndex, ref.clipId))
                (void) engine.replaceAudioClip(ref.track.audioIndex, audio(ref.track, *clip));
        } else if (const auto* clip = findMidiClip(engine, ref.track.midiId, ref.clipId)) {
            (void) replaceMidiClip(ref.track, midi(ref.track, *clip));
        }
    (void) engine.endArrangementEditBatch();
    keepMidiClipsStep();
    studio_.markDirty();
}

window::Logarithmic ArrangementView::logarithmicLanes(const TrackRef& track) const
{
    return [this, track](const cydaw::base::Text& lane) { return studio_.parameterIsLogarithmic(track, lane); };
}

void ArrangementView::consolidateSelection()
{
    const auto beatSeconds = 60.0 / std::max(20.0, studio_.engine().tempo());
    eachPicked([this](const TrackRef& track, AudioClip clip) { return window::consolidated(std::move(clip), logarithmicLanes(track)); },
               [&](const TrackRef& track, MidiClip clip) { return window::consolidated(std::move(clip), beatSeconds, logarithmicLanes(track)); });
}

void ArrangementView::doubleSelection()
{
    const auto beatSeconds = 60.0 / std::max(20.0, studio_.engine().tempo());
    auto refused = false;
    eachPicked([&](const TrackRef& track, AudioClip clip) {
                   refused = refused || !window::canHoldSounds(clip);
                   return window::doubled(std::move(clip), logarithmicLanes(track));
               },
               [&](const TrackRef& track, MidiClip clip) { return window::doubled(std::move(clip), beatSeconds, logarithmicLanes(track)); });
    if (refused)
        report(ui::Ls("Ce clip a plusieurs prises : aplatissez-les pour le doubler", "This clip has several takes: flatten them to double it"), true);
}

void ArrangementView::deleteSelection()
{
    if (state_.selectedClips.empty())
        return;
    const auto clips = std::exchange(state_.selectedClips, {});
    removeClips(clips);
}

std::vector<std::uint64_t> ArrangementView::addMidiClips(const TrackRef& track, std::vector<MidiClip> added)
{
    auto clips = std::move(midiClipsOf({ track }).tracks.front().second);
    const auto before = clips.size();
    for (auto& clip : added)
        clips.push_back(window::copyOf(std::move(clip)));
    std::vector<std::uint64_t> ids;
    if (!studio_.engine().setArrangementMidiClips(track.midiId, std::move(clips), &ids) || ids.size() < before)
        return {};
    return { ids.begin() + static_cast<std::ptrdiff_t>(before), ids.end() };
}

bool ArrangementView::replaceMidiClip(const TrackRef& track, MidiClip clip)
{
    auto clips = std::move(midiClipsOf({ track }).tracks.front().second);
    const auto found = std::find_if(clips.begin(), clips.end(), [&clip](const auto& kept) { return kept.id == clip.id; });
    if (found == clips.end())
        return false;
    *found = std::move(clip);
    return studio_.engine().setArrangementMidiClips(track.midiId, std::move(clips));
}

void ArrangementView::duplicateSelection()
{
    auto& engine = studio_.engine();
    // The whole selection again right after itself: clips picked together
    // keep the times between them.
    struct Picked {
        ClipRef ref;
        double startBeats {};
        MidiClip midi;
    };
    std::vector<Picked> picked;
    auto first = std::numeric_limits<double>::max();
    auto last = 0.0;
    for (const auto& ref : state_.selectedClips) {
        Picked entry { ref, 0.0, {} };
        auto endBeats = 0.0;
        if (!ref.track.midi) {
            const auto* clip = findAudioClip(engine, ref.track.audioIndex, ref.clipId);
            if (clip == nullptr)
                continue;
            entry.startBeats = engine.beatAtTime(clip->startSeconds);
            endBeats = engine.beatAtTime(clip->startSeconds + clip->durationSeconds);
        } else {
            const auto* clip = findMidiClip(engine, ref.track.midiId, ref.clipId);
            if (clip == nullptr || clip->launcherScene >= 0)
                continue;
            entry.midi = *clip;
            entry.startBeats = clip->startBeats;
            endBeats = clip->startBeats + clip->lengthBeats;
        }
        first = std::min(first, entry.startBeats);
        last = std::max(last, endBeats);
        picked.push_back(std::move(entry));
    }
    if (picked.empty())
        return;
    const auto span = last - first;
    if (const auto tracks = pickedMidiTracks(); !tracks.empty())
        rememberMidiClips(tracks);
    std::vector<ClipRef> copies;
    engine.beginArrangementEditBatch();
    for (auto& entry : picked) {
        if (!entry.ref.track.midi) {
            if (const auto id = engine.duplicateAudioClip(entry.ref.track.audioIndex, entry.ref.clipId, engine.timeAtBeat(entry.startBeats + span)))
                copies.push_back({ entry.ref.track, id });
        } else {
            entry.midi.startBeats += span;
            for (const auto id : addMidiClips(entry.ref.track, { std::move(entry.midi) }))
                copies.push_back({ entry.ref.track, id });
        }
    }
    (void) engine.endArrangementEditBatch();
    keepMidiClipsStep();
    if (copies.size() < picked.size())
        report(ui::Ls("Des clips n'ont pas pu être dupliqués (trop de clips audio sur une piste)",
                      "Some clips could not be duplicated (too many audio clips on a track)"), true);
    if (!copies.empty())
        state_.selectedClips = copies;
    studio_.markDirty();
}

void ArrangementView::splitSelectionAtPlayhead()
{
    splitSelectionAt(studio_.engine().position());
}

void ArrangementView::splitSelectionAt(const double seconds)
{
    auto& engine = studio_.engine();
    if (state_.selectedClips.empty())
        return;
    if (const auto tracks = pickedMidiTracks(); !tracks.empty())
        rememberMidiClips(tracks);
    auto cut = false;
    std::vector<ClipRef> after;
    engine.beginArrangementEditBatch();
    for (const auto& ref : state_.selectedClips) {
        after.push_back(ref);
        if (!ref.track.midi) {
            if (const auto right = engine.splitAudioClip(ref.track.audioIndex, ref.clipId, seconds)) {
                after.push_back({ ref.track, right });
                cut = true;
            }
        } else if (const auto* clip = findMidiClip(engine, ref.track.midiId, ref.clipId)) {
            // Each half keeps all the content, hidden behind its new edge.
            const auto beat = engine.beatAtTime(seconds) - clip->startBeats;
            const auto beatSeconds = 60.0 / std::max(20.0, engine.tempo());
            if (beat < window::shortestMidi || clip->lengthBeats - beat < window::shortestMidi)
                continue;
            auto right = window::part(*clip, beat, clip->lengthBeats, beatSeconds);
            if (!replaceMidiClip(ref.track, window::part(*clip, 0.0, beat, beatSeconds)))
                continue;
            for (const auto id : addMidiClips(ref.track, { std::move(right) }))
                after.push_back({ ref.track, id });
            cut = true;
        }
    }
    (void) engine.endArrangementEditBatch();
    keepMidiClipsStep();
    if (!cut) {
        report(ui::Ls("La tête de lecture n'est dans aucun des clips choisis", "The playhead is in none of the picked clips"), false);
        return;
    }
    // Both halves stay picked.
    state_.selectedClips = after;
    studio_.markDirty();
}

// ---- Cut, copy, paste ----------------------------------------------------------------------------

bool ArrangementView::copySelection()
{
    const auto& engine = studio_.engine();
    const auto shown = studio_.shownTracks();
    const auto row = [&](const TrackRef& track) {
        const auto owner = studio_.shownTrackOf(track);
        const auto found = std::find(shown.begin(), shown.end(), owner);
        return found != shown.end() ? static_cast<int>(found - shown.begin()) : 0;
    };
    std::vector<CopiedClip> copied;
    auto firstRow = std::numeric_limits<int>::max();
    auto first = std::numeric_limits<double>::max();
    for (const auto& ref : state_.selectedClips) {
        CopiedClip entry;
        entry.midi = ref.track.midi;
        entry.trackOffset = row(ref.track);
        if (!ref.track.midi) {
            const auto* clip = findAudioClip(engine, ref.track.audioIndex, ref.clipId);
            if (clip == nullptr)
                continue;
            entry.audioClip = *clip;
            // A clip of its track's own file names it: it plays it anywhere.
            if (entry.audioClip.sourceFile == cydaw::base::File {} && !entry.audioClip.usesEventTimeline)
                entry.audioClip.sourceFile = engine.trackInfo(ref.track.audioIndex).file;
            entry.offsetSeconds = clip->startSeconds;
            entry.offsetBeats = engine.beatAtTime(clip->startSeconds);
        } else {
            const auto* clip = findMidiClip(engine, ref.track.midiId, ref.clipId);
            if (clip == nullptr || clip->launcherScene >= 0)
                continue;
            entry.midiClip = window::copyOf(*clip);
            entry.offsetSeconds = engine.timeAtBeat(clip->startBeats);
            entry.offsetBeats = clip->startBeats;
        }
        firstRow = std::min(firstRow, entry.trackOffset);
        first = std::min(first, entry.offsetSeconds);
        copied.push_back(std::move(entry));
    }
    if (copied.empty())
        return false;
    const auto firstBeat = engine.beatAtTime(first);
    for (auto& entry : copied) {
        entry.trackOffset -= firstRow;
        entry.offsetSeconds -= first;
        entry.offsetBeats -= firstBeat;
    }
    clipboard_ = std::move(copied);
    report(clipboard_.size() == 1 ? ui::Ls("Clip copié", "Clip copied")
                                  : cydaw::base::Text(static_cast<int>(clipboard_.size())) + ui::Ls(" clips copiés", " clips copied"), false);
    return true;
}

void ArrangementView::cutSelection()
{
    if (copySelection())
        deleteSelection();
}

void ArrangementView::paste(const std::optional<double> at)
{
    if (clipboard_.empty())
        return;
    auto& engine = studio_.engine();
    const auto selected = state_.selectedTrack ? studio_.shownTrackOf(*state_.selectedTrack) : TrackRef {};
    const auto shown = studio_.shownTracks();
    const auto top = std::find(shown.begin(), shown.end(), selected);
    if (!state_.selectedTrack || state_.selectedTrack->master || top == shown.end()) {
        report(ui::Ls("Choisissez la piste où coller", "Pick the track to paste on"), true);
        return;
    }
    const auto start = std::max(0.0, at ? *at : snap(engine.position()));
    const auto startBeat = engine.beatAtTime(start);
    // Each clip's track: as far under the selected one as it was under the
    // topmost copied. One that is not there is made, of the clip's kind.
    auto rows = std::vector<std::optional<TrackRef>>(top, shown.end());
    const auto partFor = [&](const CopiedClip& entry) -> std::optional<TrackRef> {
        const auto row = static_cast<std::size_t>(entry.trackOffset);
        if (rows.size() <= row)
            rows.resize(row + 1);
        if (!rows[row])
            rows[row] = entry.midi ? studio_.addMidiTrack({}, "opale-instrument") : studio_.addAudioTrack();
        if (!rows[row])
            return std::nullopt;
        // A bus holds automation alone.
        if (studio_.isBusTrack(*rows[row]))
            return !entry.midi && entry.audioClip.usesEventTimeline && entry.audioClip.events.empty() ? rows[row] : std::nullopt;
        return studio_.makePartFor(*rows[row], entry.midi);
    };
    std::vector<std::pair<TrackRef, std::vector<AudioClip>>> audio;
    std::vector<std::pair<TrackRef, std::vector<MidiClip>>> midi;
    const auto listFor = [](auto& lists, const TrackRef& track) -> auto& {
        const auto found = std::find_if(lists.begin(), lists.end(), [&track](const auto& entry) { return entry.first == track; });
        return found != lists.end() ? found->second : lists.emplace_back(track, typename std::decay_t<decltype(lists)>::value_type::second_type {}).second;
    };
    for (const auto& entry : clipboard_) {
        const auto part = partFor(entry);
        if (!part)
            continue;
        if (entry.midi) {
            auto clip = entry.midiClip;
            clip.startBeats = startBeat + entry.offsetBeats;
            listFor(midi, *part).push_back(std::move(clip));
        } else {
            auto clip = entry.audioClip;
            // On the same beats, as the MIDI clips: the tempo may be another
            // there.
            clip.startSeconds = engine.timeAtBeat(startBeat + entry.offsetBeats);
            listFor(audio, *part).push_back(std::move(clip));
        }
    }
    std::vector<ClipRef> pasted;
    if (!midi.empty()) {
        std::vector<TrackRef> tracks;
        for (const auto& [track, clips] : midi)
            tracks.push_back(track);
        rememberMidiClips(tracks);
    }
    engine.beginArrangementEditBatch();
    for (const auto& [track, clips] : audio) {
        auto first = std::numeric_limits<double>::max();
        for (const auto& clip : clips)
            first = std::min(first, clip.startSeconds);
        for (const auto id : engine.insertAudioClips(track.audioIndex, clips, first))
            pasted.push_back({ track, id });
    }
    for (auto& [track, clips] : midi)
        for (const auto id : addMidiClips(track, std::move(clips)))
            pasted.push_back({ track, id });
    (void) engine.endArrangementEditBatch();
    keepMidiClipsStep();
    if (pasted.size() < clipboard_.size())
        report(ui::Ls("Des clips n'ont pas pu être collés (un bus ne prend que de l'automation, ou une piste a trop de clips audio)",
                      "Some clips could not be pasted (a bus takes automation only, or a track has too many audio clips)"), true);
    if (pasted.empty())
        return;
    state_.selectedClips = pasted;
    studio_.markDirty();
}

void ArrangementView::clipboardMenu(const bool onClip)
{
    if (onClip) {
        if (ImGui::MenuItem(L("Couper", "Cut"), "Ctrl+X"))
            cutSelection();
        if (ImGui::MenuItem(L("Copier", "Copy"), "Ctrl+C"))
            (void) copySelection();
    } else if (ImGui::MenuItem(L("Coller ici", "Paste here"), nullptr, false, canPaste())) {
        paste(snap(contextSeconds_));
    }
    if (ImGui::MenuItem(L("Coller à la tête de lecture", "Paste at the playhead"), "Ctrl+V", false, canPaste()))
        paste();
}

cydaw::base::Value ArrangementView::command(const cydaw::base::Value& request)
{
    const auto action = request.getProperty("action", "status").toString().trim().toLowerCase();
    // A track by its index among the tracks shown, or its name.
    const auto trackNamed = [this](const cydaw::base::Value& value) -> std::optional<TrackRef> {
        const auto shown = studio_.shownTracks();
        if (value.isString()) {
            for (const auto& track : shown)
                if (studio_.trackName(track) == value.toString())
                    return track;
            return std::nullopt;
        }
        const auto index = static_cast<int>(value);
        return index >= 0 && index < static_cast<int>(shown.size()) ? std::optional(shown[static_cast<std::size_t>(index)]) : std::nullopt;
    };
    auto& engine = studio_.engine();
    if (const auto* clips = request.getProperty("clips", {}).getArray()) {
        std::vector<ClipRef> picked;
        for (const auto& entry : *clips) {
            const auto id = static_cast<std::uint64_t>(entry.getProperty("clip", {}).toString().getLargeIntValue());
            const auto track = trackNamed(entry.getProperty("track", 0));
            if (!track)
                return cydaw::base::Text("unknown track");
            auto found = false;
            for (const auto& part : { std::optional(*track), studio_.companionOf(*track) })
                if (part && (part->midi ? findMidiClip(engine, part->midiId, id) != nullptr : findAudioClip(engine, part->audioIndex, id) != nullptr)
                    && (!entry.hasProperty("midi") || static_cast<bool>(entry.getProperty("midi", false)) == part->midi)) {
                    picked.push_back({ *part, id });
                    found = true;
                    break;
                }
            if (!found)
                return "no clip " + cydaw::base::Text(static_cast<std::int64_t>(id)) + " on that track";
        }
        state_.selectedClips = std::move(picked);
    }
    if (request.hasProperty("track")) {
        const auto track = trackNamed(request.getProperty("track", {}));
        if (!track)
            return cydaw::base::Text("unknown track");
        state_.selectTrack(*track);
    }
    const auto at = request.hasProperty("at") ? std::optional(static_cast<double>(request.getProperty("at", 0.0))) : std::nullopt;
    if (at && (!std::isfinite(*at) || *at < 0.0))
        return cydaw::base::Text("at: seconds from the start");
    if (action == "copy")
        (void) copySelection();
    else if (action == "cut")
        cutSelection();
    else if (action == "paste")
        paste(at);
    else if (action == "duplicate")
        duplicateSelection();
    else if (action == "split")
        splitSelectionAt(at.value_or(engine.position()));
    else if (action == "delete")
        deleteSelection();
    else if (action == "colour")
        colourSelection(theme::toArgb(theme::trackColour(static_cast<int>(request.getProperty("index", 0)))));
    else if (action == "consolidate")
        consolidateSelection();
    else if (action == "double")
        doubleSelection();
    else if (action == "trim" || action == "repeat" || action == "loop_end" || action == "slide" || action == "stretch") {
        // A handle of the clips picked put at a time, as its drag does.
        if (!at || state_.selectedClips.empty())
            return action + ": clips and at (seconds)";
        const auto left = request.getProperty("edge", action == "trim" ? "left" : "right").toString() == "left";
        const auto handle = action == "trim"       ? (left ? Drag::trimLeft : Drag::trimRight)
                            : action == "stretch"  ? (left ? Drag::stretchLeft : Drag::stretchRight)
                            : action == "repeat"   ? Drag::loopRight
                            : action == "loop_end" ? Drag::loopLength
                                                   : Drag::slide;
        const auto refs = state_.selectedClips;
        for (const auto& ref : refs) {
            state_.selectedClips = { ref };
            beginDrag(handle, ref);
            if (drag_ == Drag::none)
                continue;
            applyHandle(*at);
            endDrag({});
        }
        state_.selectedClips = refs;
    } else if (action != "select" && action != "status")
        return "unknown action " + action;
    cydaw::base::Array<cydaw::base::Value> selected;
    const auto shown = studio_.shownTracks();
    for (const auto& ref : state_.selectedClips) {
        const auto owner = std::find(shown.begin(), shown.end(), studio_.shownTrackOf(ref.track));
        auto* entry = new cydaw::base::Object();
        entry->setProperty("track", owner != shown.end() ? static_cast<int>(owner - shown.begin()) : -1);
        entry->setProperty("midi", ref.track.midi);
        entry->setProperty("clip", cydaw::base::Text(static_cast<std::int64_t>(ref.clipId)));
        if (!ref.track.midi) {
            if (const auto* clip = findAudioClip(engine, ref.track.audioIndex, ref.clipId)) {
                entry->setProperty("start", clip->startSeconds);
                entry->setProperty("duration", clip->durationSeconds);
                entry->setProperty("looping", clip->looping);
                entry->setProperty("loopStart", clip->loopStartSeconds);
                entry->setProperty("loopEnd", clip->loopEndSeconds);
                entry->setProperty("events", static_cast<int>(clip->events.size()));
                entry->setProperty("colour", static_cast<std::int64_t>(clip->colour));
            }
        } else if (const auto* clip = findMidiClip(engine, ref.track.midiId, ref.clipId)) {
            entry->setProperty("start", engine.timeAtBeat(clip->startBeats));
            entry->setProperty("duration", engine.timeAtBeat(clip->startBeats + clip->lengthBeats) - engine.timeAtBeat(clip->startBeats));
            entry->setProperty("notes", static_cast<int>(clip->notes.size()));
            entry->setProperty("looping", clip->looping);
            entry->setProperty("loopStartBeats", clip->loopStartBeats);
            entry->setProperty("loopEndBeats", clip->loopEndBeats > clip->loopStartBeats ? clip->loopEndBeats : clip->lengthBeats);
            entry->setProperty("colour", static_cast<std::int64_t>(clip->colour));
        }
        selected.add(cydaw::base::Value(entry));
    }
    auto* result = new cydaw::base::Object();
    result->setProperty("selected", selected);
    result->setProperty("clipboard", static_cast<int>(clipboard_.size()));
    return cydaw::base::Value(result);
}

void ArrangementView::selectAll()
{
    auto& engine = studio_.engine();
    state_.selectedClips.clear();
    for (const auto& track : studio_.allTracks()) {
        if (!track.midi) {
            if (const auto* clips = engine.audioClipsView(track.audioIndex))
                for (const auto& clip : *clips)
                    state_.selectedClips.push_back({ track, clip.id });
        } else if (const auto* clips = engine.midiClipsView(track.midiId)) {
            for (const auto& clip : *clips)
                if (clip.launcherScene < 0)
                    state_.selectedClips.push_back({ track, clip.id });
        }
    }
}

void ArrangementView::createMidiClipAt(const TrackRef& track, const double seconds)
{
    auto& engine = studio_.engine();
    const auto measure = engine.tempoMap().measureAt(engine.beatAtTime(snap(seconds, true)));
    const auto startBeats = measure.start;
    // An audio track's: on its companion instrument (made: it becomes hybrid).
    const auto part = studio_.makePartFor(track, true);
    if (!part)
        return;
    rememberMidiClips({ *part });
    const auto id = engine.addMidiClip(part->midiId, {}, std::max(0.0, startBeats), measure.end - measure.start, false,
                                       studio_.trackColour(track));
    keepMidiClipsStep();
    if (id == 0)
        return;
    const ClipRef ref { *part, id };
    state_.selectedClips = { ref };
    openInEditor(ref);
    studio_.markDirty();
}

void ArrangementView::createAutomationClipAt(const TrackRef& track, const double seconds)
{
    auto& engine = studio_.engine();
    const auto measure = engine.tempoMap().measureAt(engine.beatAtTime(snap(seconds, true)));
    const auto start = engine.timeAtBeat(measure.start);
    auto end = measure.end;
    for (int bar = 1; bar < 4; ++bar)
        end = engine.tempoMap().measureAt(end).end;
    // No sound: a container of lanes alone.
    const auto id = engine.addEmptyAudioClip(track.audioIndex, start, engine.timeAtBeat(end) - start, ui::Ls("Automation", "Automation"),
                                             studio_.trackColour(track));
    if (id == 0)
        return;
    const ClipRef ref { track, id };
    state_.selectedClips = { ref };
    openInEditor(ref);
    studio_.markDirty();
}

void ArrangementView::createAudioClipAt(const TrackRef& track, const double seconds)
{
    auto& engine = studio_.engine();
    const auto part = studio_.makePartFor(track, false);
    if (!part)
        return;
    const auto measure = engine.tempoMap().measureAt(engine.beatAtTime(snap(seconds, true)));
    const auto start = engine.timeAtBeat(measure.start);
    const auto bar = engine.timeAtBeat(measure.end) - start;
    // No sound yet, whatever the track plays: a bar to record or paste into.
    const auto id = engine.addEmptyAudioClip(part->audioIndex, start, bar, ui::Ls("Clip audio", "Audio clip"), studio_.trackColour(track));
    if (id == 0)
        return;
    const ClipRef ref { *part, id };
    state_.selectedClips = { ref };
    openInEditor(ref);
    studio_.markDirty();
}

void ArrangementView::openInEditor(const ClipRef& clip)
{
    state_.editedClip = clip;
    state_.selectTrack(studio_.shownTrackOf(clip.track));
    state_.bringToFront = Panel::editor;
}

bool ArrangementView::dropFiles(const cydaw::base::TextList& files, const ImVec2 screenPoint)
{
    if (screenPoint.x < lanesMin_.x || screenPoint.x > lanesMax_.x || screenPoint.y < lanesMin_.y - dp(30.0f)
        || screenPoint.y > lanesMax_.y)
        return false;
    auto& engine = studio_.engine();
    const auto time = snap(xToTime(screenPoint.x), true);
    // The lane under the drop (an instrument track's companion holds the
    // audio: it becomes hybrid); a new track below otherwise.
    std::optional<TrackRef> lane;
    auto y = lanesMin_.y - state_.scrollY;
    for (const auto& track : studio_.shownTracks()) {
        const auto height = laneDisplayHeight(track);
        if (screenPoint.y >= y && screenPoint.y < y + height)
            lane = track;
        y += height;
    }
    std::optional<std::size_t> target;
    if (lane)
        if (const auto part = studio_.makePartFor(*lane, false))
            target = part->audioIndex;
    auto added = false;
    for (const auto& path : files) {
        const cydaw::base::File file(path);
        if (!file.existsAsFile())
            continue;
        if (target) {
            std::uint64_t clipId {};
            if (engine.addAudioClipFromFile(*target, file, time, &clipId).wasOk()) {
                added = true;
                continue;
            }
        }
        if (const auto track = studio_.addAudioTrack(file, time)) {
            state_.selectedTrack = track;
            added = true;
        }
    }
    if (added)
        studio_.markDirty();
    return added;
}

// ---- Context menus -----------------------------------------------------------------------------

void ArrangementView::grooveMenu(const ClipRef& ref)
{
    if (!ImGui::BeginMenu("Groove"))
        return;
    auto& engine = studio_.engine();
    constexpr std::size_t steps = 16;
    constexpr double step = 0.25;
    const auto folder = locations::folder(Location::presets).getChildFile("Grooves");
    const auto report = [&](const char* message, const bool error) {
        state_.status = message;
        state_.statusIsError = error;
        state_.statusTime = ImGui::GetTime();
    };
    const auto* midi = ref.track.midi ? findMidiClip(engine, ref.track.midiId, ref.clipId) : nullptr;
    const auto* audio = ref.track.midi ? nullptr : findAudioClip(engine, ref.track.audioIndex, ref.clipId);
    if (midi && !midi->notes.empty() && ImGui::MenuItem(L("Créer un groove depuis ce clip", "Capture groove from clip"))) {
        std::array<double, steps> sum {};
        std::array<unsigned, steps> count {};
        for (const auto& note : midi->notes) {
            // (What its edges hide is not heard: left aside.)
            if (note.startBeats < 0.0 || note.startBeats >= midi->lengthBeats)
                continue;
            const auto grid = static_cast<std::size_t>(std::max(0.0, std::round(note.startBeats / step)));
            sum[grid % steps] += note.startBeats - static_cast<double>(grid) * step;
            ++count[grid % steps];
        }
        cydaw::base::Array<cydaw::base::Value> values;
        for (std::size_t i = 0; i < steps; ++i)
            values.add(count[i] == 0 ? 0.0 : std::clamp(sum[i] / count[i], -step * 0.49, step * 0.49));
        const auto saved = folder.createDirectory().wasOk() && folder.getNonexistentChildFile(
            cydaw::base::File::createLegalFileName(midi->name), ".cydawgroove", false).replaceWithText(
                cydaw::base::JSON::toString(cydaw::base::Value(values)));
        report(saved ? L("Groove enregistré", "Groove saved") : L("Groove non enregistré", "Could not save groove"), !saved);
    }
    ui::dragNumber(L("Intensité", "Amount"), &grooveStrength_, 1.0f, 0.0f, 100.0f, "%.0f %%", dp(90.0f));
    const auto* event = audio && audio->events.size() == 1 ? &audio->events.front() : nullptr;
    const auto compatibleAudio = audio && audio->events.size() <= 1 && audio->comp.empty()
        && (event ? event->stretchMarkers.empty() && event->sourceDurationSeconds > 0 && event->durationSeconds > 0
                  : audio->stretchMarkers.empty() && audio->sourceDurationSeconds > 0 && audio->durationSeconds > 0);
    ImGui::BeginDisabled((!midi && !compatibleAudio) || grooveStrength_ <= 0.0f);
    for (const auto& file : folder.findChildFiles(cydaw::base::File::findFiles, false, "*.cydawgroove")) {
        if (!ImGui::MenuItem(file.getFileNameWithoutExtension().toRawUTF8()))
            continue;
        const auto document = cydaw::base::JSON::parse(file);
        const auto* values = document.getArray();
        if (!values || values->size() != static_cast<int>(steps)) {
            report(L("Fichier de groove invalide", "Invalid groove file"), true);
            continue;
        }
        std::array<double, steps> offsets {};
        for (std::size_t i = 0; i < steps; ++i) {
            const auto amount = static_cast<double>((*values)[static_cast<int>(i)]);
            offsets[i] = std::isfinite(amount) ? std::clamp(amount, -step * 0.49, step * 0.49) : 0.0;
        }
        bool applied = false;
        if (midi) {
            const auto notes = midi->notes;
            const auto length = midi->lengthBeats;
            rememberMidiClips({ ref.track });
            const auto held = engine.beginMidiEdit(ref.track.midiId, ref.clipId);
            for (const auto& note : notes) {
                // What its edges hide stays hidden where it was.
                if (note.startBeats < 0.0 || note.startBeats >= length)
                    continue;
                const auto grid = static_cast<std::size_t>(std::max(0.0, std::round(note.startBeats / step)));
                const auto target = static_cast<double>(grid) * step + offsets[grid % steps];
                const auto at = std::clamp(std::lerp(note.startBeats, target, grooveStrength_ / 100.0),
                                           0.0, std::max(0.0, length - 0.03125));
                applied |= engine.updateMidiNote(ref.track.midiId, ref.clipId, note.id, note.noteNumber, at,
                                                 std::min(note.durationBeats, length - at), note.velocity);
            }
            if (held)
                engine.dropMidiEdit();
            keepMidiClipsStep();
        } else if (compatibleAudio) {
            std::vector<app::AudioTrackController::StretchMarker> markers;
            const auto origin = audio->startSeconds + (event ? event->startSeconds : 0.0);
            const auto duration = event ? event->durationSeconds : audio->durationSeconds;
            const auto sourceDuration = event ? event->sourceDurationSeconds : audio->sourceDurationSeconds;
            const auto offset = event ? event->sourceOffsetSeconds : audio->sourceOffsetSeconds;
            const auto start = engine.beatAtTime(origin);
            for (std::size_t stepIndex = 1; stepIndex <= 4096; ++stepIndex) {
                const auto beat = start + static_cast<double>(stepIndex) * step;
                const auto straight = engine.timeAtBeat(beat) - origin;
                if (straight >= duration)
                    break;
                const auto shifted = engine.timeAtBeat(beat + offsets[stepIndex % steps] * grooveStrength_ / 100.0) - origin;
                if (shifted > 0.0 && shifted < duration)
                    markers.push_back({ 0, offset + straight * sourceDuration / duration, shifted });
            }
            applied = engine.applyAudioClipGroove(ref.track.audioIndex, ref.clipId, std::move(markers));
        }
        if (applied)
            studio_.markDirty();
        else
            report(L("Aucune modification de groove appliquée", "No groove edit was applied"), true);
    }
    ImGui::EndDisabled();
    ImGui::EndMenu();
}

void ArrangementView::clipContextMenu()
{
    if (!ImGui::BeginPopup("##clipContext"))
        return;
    auto& engine = studio_.engine();
    if (contextClip_) {
        if (contextClip_->track.midi && ImGui::MenuItem(L("Ouvrir dans l'éditeur", "Open in the editor"), L("Double-clic", "Double click")))
            openInEditor(*contextClip_);
        if (ImGui::MenuItem(contextClip_->track.midi ? L("Appliquer un traitement MIDI…", "Apply a MIDI processing…")
                                                     : L("Appliquer un traitement…", "Apply a processing…")))
            state_.processingRequest = *contextClip_;
        grooveMenu(*contextClip_);
        if (!contextClip_->track.midi)
            if (const auto* found = findAudioClip(engine, contextClip_->track.audioIndex, contextClip_->clipId)) {
                // A copy: what an item does may move the engine's clips.
                const auto kept = *found;
                const auto* clip = &kept;
                const auto index = contextClip_->track.audioIndex;
                const auto id = clip->id;
                const auto reportStatus = [this](const cydaw::base::Text& message) { report(message, true); };
                const auto open = [this](const ClipRef& ref, const int face) {
                    state_.editedClip = ref;
                    state_.audioEditorFace = face;
                    state_.bringToFront = Panel::editor;
                };
                if (ImGui::MenuItem(L("Éditer le son", "Edit the sound"), L("Double-clic", "Double click")))
                    open(*contextClip_, 0);
                if (ImGui::MenuItem(L("Prises et comping", "Takes and comping")))
                    open(*contextClip_, 1);
                if (ImGui::MenuItem(L("Étirement et transposition", "Stretch and transpose")))
                    open(*contextClip_, 2);
                if (ImGui::MenuItem(L("Ouvrir son fichier dans la Fonderie", "Open its file in the Foundry"))) {
                    state_.foundryOpen = clip->sourceFile;
                    state_.mode = AppMode::foundry;
                }
                if (ImGui::MenuItem(L("Charger sur une platine (Mix DJ)", "Load on a deck (DJ mix)"))) {
                    state_.djLoad = std::pair { -1, clip->sourceFile };
                    state_.mode = AppMode::dj;
                }
                if (clip->takes.size() > 1 && ImGui::BeginMenu(L("Prise jouée", "Take played"))) {
                    for (std::size_t take = 0; take < clip->takes.size(); ++take) {
                        char label[160];
                        std::snprintf(label, sizeof(label), "%d  %s", static_cast<int>(take) + 1, clip->takes[take].name.toRawUTF8());
                        if (ImGui::MenuItem(label, nullptr, clip->comp.empty() && take == clip->activeTakeIndex)) {
                            (void) engine.setActiveAudioTake(index, id, take);
                            (void) engine.setAudioClipComp(index, id, {});
                            studio_.markDirty();
                        }
                    }
                    ImGui::EndMenu();
                }
                if (ImGui::MenuItem(L("Fondu enchaîné avec le voisin", "Crossfade with the neighbour"))) {
                    if (engine.autoCrossfadeAudioClip(index, id))
                        studio_.markDirty();
                    else
                        reportStatus(ui::Ls("Aucun clip ne chevauche celui-ci", "No clip overlaps this one"));
                }
                if (clip->sourceTempoBpm > 0.0 && ImGui::MenuItem(L("Caler sur le tempo du projet", "Fit to the project's tempo"))) {
                    const auto source = clip->sourceDurationSeconds > 0.0 ? clip->sourceDurationSeconds : clip->durationSeconds;
                    // The tempo where the clip is: a song may have several.
                    const auto beat = engine.beatAtTime(clip->startSeconds);
                    const auto tempo = 60.0 / std::max(1.0e-3, engine.timeAtBeat(beat + 1.0) - engine.timeAtBeat(beat));
                    if (engine.stretchAudioClip(index, id, source * clip->sourceTempoBpm / std::max(1.0, tempo)))
                        studio_.markDirty();
                }
                if (ImGui::MenuItem(L("Normaliser", "Normalize"))) {
                    app::AudioEditRequest request;
                    request.operation = app::AudioEditOperation::normalisePeak;
                    request.levelDb = -1.0f;
                    if (const auto done = studio_.editAudioClip(contextClip_->track, id, request, clip->sourceOffsetSeconds,
                                                                clip->sourceDurationSeconds > 0.0 ? clip->sourceDurationSeconds : clip->durationSeconds,
                                                                ui::Ls("Normaliser", "Normalize"));
                        done.failed())
                        reportStatus(done.getErrorMessage());
                }
                if (ImGui::MenuItem(L("Inverser le clip (Reverse)", "Reverse clip")))
                    if(const auto done=studio_.reverseAudioClip(contextClip_->track,id);done.failed())reportStatus(done.getErrorMessage());
                ImGui::Separator();
            }
        clipboardMenu(true);
        if (ImGui::MenuItem(L("Dupliquer", "Duplicate"), "Ctrl+D"))
            duplicateSelection();
        if (ImGui::MenuItem(L("Scinder à la tête de lecture", "Split at the playhead"), "S"))
            splitSelectionAtPlayhead();
        if (ImGui::MenuItem(L("Doubler le contenu", "Double the content")))
            doubleSelection();
        if (ImGui::MenuItem(L("Consolider", "Consolidate"), ui::L("Ctrl+Maj+J", "Ctrl+Shift+J")))
            consolidateSelection();
        ImGui::SetItemTooltip("%s", L("Écrire les répétitions et retirer ce que les bords cachent", "Write the repeats out and drop what the edges hide"));
        if (ImGui::BeginMenu(L("Couleur", "Colour"))) {
            for (auto index = 0; index < 12; ++index) {
                ImGui::PushID(index);
                const auto colour = theme::trackColour(index);
                if (ui::colourChip("##c", colour, ImVec2(dp(18.0f), dp(18.0f)))) {
                    colourSelection(theme::toArgb(colour));
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
                if (index % 6 != 5)
                    ImGui::SameLine(0.0f, dp(3.0f));
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem(L("Supprimer", "Delete"), L("Suppr", "Del")))
            deleteSelection();
    }
    ImGui::EndPopup();
}

// ---- Automation ----------------------------------------------------------------------------------

// The lane shown under a track and how it maps values: the volume, or the
// parameter of the track's graph it names; one whose parameter is gone
// shows the volume and `lane` comes back empty.
const std::vector<app::IsolatedPluginHost::ParameterSnapshot>&
ArrangementView::pluginParameters(const std::size_t trackIndex, const std::size_t plugin, const bool refresh) const
{
    const auto plugins = studio_.engine().trackPlugins(trackIndex);
    const auto key = cydaw::base::Text(static_cast<std::int64_t>(trackIndex)) + ":" + cydaw::base::Text(static_cast<std::int64_t>(plugin)) + ":"
                     + (plugin < plugins.size() ? plugins[plugin].file.getFullPathName() : cydaw::base::Text());
    auto& entry = pluginParameters_[key];
    const auto now = cydaw::base::Time::getMillisecondCounterHiRes() * 0.001;
    if (refresh && now - entry.fetchedAt > 3.0 && plugin < plugins.size() && plugins[plugin].running) {
        entry.fetchedAt = now;
        std::vector<app::IsolatedPluginHost::ParameterSnapshot> fresh;
        if (studio_.engine().refreshTrackPluginParameters(trackIndex, plugin, fresh).wasOk())
            entry.values = std::move(fresh);
    }
    return entry.values;
}

ArrangementView::LaneScale ArrangementView::laneScale(const TrackRef& track, cydaw::base::Text& lane) const
{
    LaneScale scale;
    scale.label = ui::Ls("Volume", "Volume");
    lane = studio_.shownLane(track);
    if (lane.isEmpty())
        return scale;
    // A plugin's parameter: 0 to 1, named by the plugin.
    std::size_t plugin {};
    std::uint32_t parameterIndex {};
    if (Studio::parsePluginLane(lane, plugin, parameterIndex)) {
        const auto plugins = (track.midi || track.master) ? std::vector<app::AudioTrackController::TrackInfo::PluginInfo> {}
                                        : studio_.engine().trackPlugins(track.audioIndex);
        if (plugin >= plugins.size()) {
            lane.clear();
            return scale;
        }
        auto value = 0.5;
        for (const auto& snapshot : pluginParameters(track.audioIndex, plugin, false))
            if (snapshot.index == parameterIndex)
                value = snapshot.value;
        const auto name = studio_.pluginParameterName(track, lane);
        scale.volume = false;
        scale.parameter = { lane, name, {}, 0.0, 1.0, value, 0.5 };
        scale.label = plugins[plugin].name + cydaw::base::Text::fromUTF8(" \xc2\xb7 ") + name;
        return scale;
    }
    if (const auto* slot = studio_.graphFor(track))
        for (const auto& node : slot->graph().editorNodes())
            for (const auto& parameter : node.parameters)
                if (parameter.binding == lane) {
                    scale.volume = false;
                    const auto label = studio_.externalSynths().label(track, parameter.binding, parameter.label);
                    scale.parameter = { parameter.binding, label, parameter.unit, parameter.minimum,
                                        parameter.maximum, parameter.value, parameter.defaultValue };
                    scale.label = node.title + cydaw::base::Text::fromUTF8(" \xc2\xb7 ") + label;
                    return scale;
                }
    lane.clear();
    return scale;
}

cydaw::base::Text ArrangementView::formatLaneValue(const float value, const LaneScale& scale)
{
    if (scale.volume)
        return cydaw::base::Text(value, 1) + " dB";
    return visual::formatValue(scale.parameter, value);
}

cydaw::base::Text ArrangementView::curveKey(const TrackRef& track, const cydaw::base::Text& lane)
{
    const auto owner = track.master ? cydaw::base::Text("master")
                       : track.midi ? "midi" + cydaw::base::Text(static_cast<std::int64_t>(track.midiId))
                                    : "audio" + cydaw::base::Text(static_cast<std::int64_t>(track.audioIndex));
    return owner + "|" + lane;
}

curves::Lane ArrangementView::curveLane(const TrackRef& track, const cydaw::base::Text& name, const LaneScale& scale) const
{
    const auto& p = theme::palette();
    curves::Lane lane;
    if (scale.volume) {
        // The volume on its squared scale, as the band always showed it.
        lane.minimum = kAutomationMinimumDb;
        lane.maximum = kAutomationMaximumDb;
        lane.toPart = [](const double value) { return static_cast<double>(automationPosition(static_cast<float>(value))); };
        lane.fromPart = [](const double part) { return static_cast<double>(automationValue(static_cast<float>(part))); };
        lane.fallback = studio_.trackMix(track).gainDb;
        lane.colour = p.control;
    } else {
        const auto parameter = scale.parameter;
        lane.minimum = std::min(parameter.minimum, parameter.maximum);
        lane.maximum = std::max(parameter.minimum, parameter.maximum);
        lane.toPart = [parameter](const double value) { return visual::positionOf(parameter, value); };
        lane.fromPart = [parameter](const double part) { return visual::valueAtPosition(parameter, part); };
        // It glides as the engine plays it: a frequency, a time on their
        // logarithmic scale.
        lane.logarithmic = !name.startsWith("plugin:") && studio_.parameterIsLogarithmic(track, name);
        lane.fallback = parameter.value;
        lane.colour = p.modulation;
    }
    lane.formatValue = [scale](const double value) { return formatLaneValue(static_cast<float>(value), scale); };
    const auto secondsPerBeat = this->secondsPerBeat();
    const auto beatsPerBar = std::max(1.0, static_cast<double>(studio_.engine().beatsPerBar()));
    lane.formatTime = [secondsPerBeat, beatsPerBar](const double seconds) {
        const auto beats = seconds / std::max(1.0e-9, secondsPerBeat);
        const auto bar = std::floor(beats / beatsPerBar + 1.0e-9);
        const auto inBar = beats - bar * beatsPerBar;
        const auto beat = std::floor(inBar + 1.0e-6);
        const auto sixteenth = std::floor((inBar - beat) * 4.0 + 1.0e-6);
        return cydaw::base::Text(static_cast<int>(bar) + 1) + "." + cydaw::base::Text(static_cast<int>(beat) + 1) + "."
               + cydaw::base::Text(static_cast<int>(sixteenth) + 1) + "  (" + cydaw::base::Text(seconds, 3) + " s)";
    };
    return lane;
}

curves::View ArrangementView::curveView() const
{
    curves::View view;
    view.xOf = [this](const double seconds) { return timeToX(seconds); };
    view.timeAt = [this](const float x) { return xToTime(x); };
    view.snap = [this](const double seconds) { return snap(seconds); };
    view.cursor = studio_.engine().position();
    view.minimumTime = 0.0;
    view.hostInput = true;
    return view;
}

std::vector<curves::Point> ArrangementView::laneCurve(const TrackRef& track, const cydaw::base::Text& lane) const
{
    std::vector<curves::Point> points;
    for (const auto& point : studio_.lanePoints(track, lane))
        points.push_back({ point.id, point.timeSeconds, point.valueDb, static_cast<int>(point.curve), point.curveAmount, point.handles });
    return points;
}

void ArrangementView::setLaneCurve(const TrackRef& track, const cydaw::base::Text& lane, const std::vector<curves::Point>& points)
{
    rememberAutomation(track, lane);
    std::vector<Studio::AutomationPoint> stored;
    for (const auto& point : points)
        stored.push_back({ point.id, std::max(0.0, point.time), static_cast<float>(point.value),
                           static_cast<Studio::AutomationCurve>(engine::clampedCurveShape(point.shape)), point.bend, point.handles });
    studio_.setLanePoints(track, lane, stored);
}

void ArrangementView::unfocusCurves()
{
    for (auto& [key, editor] : curveEditors_)
        editor.setFocused(false);
    focusedCurve_.clear();
    focusedCurveTrack_.reset();
    focusedCurveLane_.clear();
}

// Over the canvas while lanes are shown: the points picked in the lane last
// clicked, their values to read and edit (the row stays, so the lanes do
// not move under the pointer when one is clicked).
void ArrangementView::drawCurveBar()
{
    const auto& p = theme::palette();
    auto tracks = studio_.tracks();
    tracks.push_back(Studio::masterTrack());
    if (std::none_of(tracks.begin(), tracks.end(), [this](const TrackRef& track) { return studio_.automationVisible(track); })) {
        unfocusCurves();
        return;
    }
    ImGui::AlignTextToFramePadding();
    const auto found = curveEditors_.find(focusedCurve_);
    if (found == curveEditors_.end() || !focusedCurveTrack_ || (!focusedCurveTrack_->isMaster() && !studio_.isValid(*focusedCurveTrack_))
        || !studio_.automationVisible(*focusedCurveTrack_)) {
        ImGui::TextDisabled("%s", L("Automation : cliquez un point d'un couloir pour lire et modifier ses valeurs, encadrez-en plusieurs pour les modifier ensemble.",
                                    "Automation: click a lane's point to read and edit its values, frame several to edit them together."));
        return;
    }
    const auto track = *focusedCurveTrack_;
    auto shown = focusedCurveLane_;
    const auto scale = laneScale(track, shown);
    ImGui::TextColored(theme::vec(scale.volume ? p.control : p.modulation), "%s",
                       (studio_.trackName(track) + cydaw::base::Text::fromUTF8(" \xc2\xb7 ") + scale.label).toRawUTF8());
    ImGui::SameLine(0.0f, dp(10.0f));
    auto points = laneCurve(track, focusedCurveLane_);
    const auto gridSeconds = state_.snapBeats > 0.0 ? state_.snapBeats * secondsPerBeat() : secondsPerBeat();
    if (found->second.drawBar(points, curveLane(track, focusedCurveLane_, scale), gridSeconds))
        setLaneCurve(track, focusedCurveLane_, points);
}

ImRect ArrangementView::laneLabelRect(const LaneHit& lane) const
{
    const auto size = ImGui::GetStyle().FontSizeBase * 0.78f * ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi;
    const auto text = lane.scale.label + "  " + cydaw::base::Text::fromUTF8(icon::chevronDown);
    const auto width = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, text.toRawUTF8()).x;
    const ImVec2 min(lanesMin_.x + dp(3.0f), lane.clipBottom + dp(1.0f));
    return { min, ImVec2(min.x + width + dp(8.0f), min.y + size + dp(3.0f)) };
}

// The lane over time, its curve editor: the curve as the engine plays it,
// its points to pick, move, shape. Its name, top left, is the button that
// chooses which lane the track shows.
void ArrangementView::drawAutomation(ImDrawList* list, const LaneHit& lane)
{
    const auto& p = theme::palette();
    const ImVec2 min(lanesMin_.x, lane.clipBottom);
    const ImVec2 max(lanesMax_.x, lane.bottom - 1.0f);
    // The editor under the lane's name.
    const ImVec2 editorMin(min.x, lane.clipBottom + dp(12.0f));
    list->AddRectFilled(min, max, theme::alpha(0xff000000u, 0.22f));
    list->AddLine(min, ImVec2(max.x, min.y), p.grid);
    const auto description = curveLane(lane.track, lane.lane, lane.scale);
    if (lane.scale.volume) {
        // 0 dB, dashed.
        const auto pad = dp(5.0f);
        const auto zero = max.y - pad - static_cast<float>(curves::Editor::partOf(description, 0.0)) * std::max(1.0f, max.y - editorMin.y - pad * 2.0f);
        for (auto x = min.x; x < max.x; x += dp(8.0f))
            list->AddLine(ImVec2(x, zero), ImVec2(std::min(max.x, x + dp(4.0f)), zero), theme::alpha(p.textFaint, 0.35f));
    }

    // A device's lane in its own colour, so it reads apart from the volume.
    const auto colour = lane.scale.volume ? p.control : p.modulation;
    auto points = laneCurve(lane.track, lane.lane);
    const auto label = laneLabelRect(lane);
    const auto key = curveKey(lane.track, lane.lane);
    auto& editor = curveEditors_[key];
    auto view = curveView();
    view.hostHovered = canvasHovered_ && drag_ == Drag::none && !label.Contains(ImGui::GetIO().MousePos);
    view.menu = [this, track = lane.track, name = lane.lane] {
        if (ImGui::MenuItem(L("Effacer l'automation", "Clear automation"), nullptr, false, !studio_.lanePoints(track, name).empty())) {
            rememberAutomation(track, name);
            studio_.setLanePoints(track, name, {});
        }
        if (ImGui::MenuItem(L("Choisir le paramètre…", "Choose the parameter…")))
            chooseLaneFor_ = track;
        if (ImGui::MenuItem(L("Masquer le couloir", "Hide the lane")))
            studio_.setAutomationVisible(track, false);
    };
    const auto wasFocused = editor.focused();
    if (editor.draw(key.toRawUTF8(), editorMin, max, points, description, view))
        setLaneCurve(lane.track, lane.lane, points);
    // One lane takes the keys at a time: the one last clicked.
    if (editor.focused() && (!wasFocused || focusedCurve_ != key)) {
        for (auto& [other, otherEditor] : curveEditors_)
            if (other != key)
                otherEditor.setFocused(false);
        focusedCurve_ = key;
        focusedCurveTrack_ = lane.track;
        focusedCurveLane_ = lane.lane;
        state_.focused = Panel::arrangement;
        state_.selectTrack(lane.track);
    }

    // The lane's name, over the curve: the button that chooses the lane.
    const auto labelHovered = (laneChooserTrack_ && *laneChooserTrack_ == lane.track && ImGui::IsPopupOpen(laneChooserId_, 0))
                              || ImGui::IsMouseHoveringRect(label.Min, label.Max);
    list->AddRectFilled(label.Min, label.Max, labelHovered ? theme::mix(p.bg2, colour, 0.35f) : theme::alpha(p.bg1, 0.92f), dp(3.0f));
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.78f);
    const auto text = lane.scale.label + "  " + cydaw::base::Text::fromUTF8(icon::chevronDown);
    list->AddText(ImVec2(label.Min.x + dp(4.0f), label.Min.y + dp(1.0f)), labelHovered ? p.text : theme::alpha(colour, 0.95f), text.toRawUTF8());
    if (points.empty())
        list->AddText(ImVec2(label.Max.x + dp(8.0f), label.Min.y + dp(1.0f)), p.textFaint,
                      L("double-clic : ajouter un point", "double click: add a point"));
    ImGui::PopFont();
}

void ArrangementView::rememberAutomation(const TrackRef& track, const cydaw::base::Text& lane)
{
    dropStaleRefs();
    automationUndo_.push_back({ track, lane, studio_.lanePoints(track, lane) });
    if (automationUndo_.size() > 64)
        automationUndo_.erase(automationUndo_.begin());
    automationRedo_.clear();
    ++automationSteps_;
}

std::vector<TrackRef> ArrangementView::pickedMidiTracks() const
{
    std::vector<TrackRef> tracks;
    for (const auto& ref : state_.selectedClips)
        if (ref.track.midi && std::find(tracks.begin(), tracks.end(), ref.track) == tracks.end())
            tracks.push_back(ref.track);
    return tracks;
}

ArrangementView::MidiClipsEdit ArrangementView::midiClipsOf(const std::vector<TrackRef>& tracks) const
{
    MidiClipsEdit edit;
    const auto& engine = studio_.engine();
    for (const auto& track : tracks) {
        std::vector<MidiClip> clips;
        if (const auto* all = engine.midiClipsView(track.midiId))
            for (const auto& clip : *all)
                if (clip.launcherScene < 0)
                    clips.push_back(clip);
        edit.tracks.emplace_back(track, std::move(clips));
    }
    return edit;
}

void ArrangementView::restoreMidiClips(const MidiClipsEdit& edit)
{
    // Whole, under the numbers they had: a clip still there stays open in
    // the editor, its notes' history with it.
    for (const auto& [track, clips] : edit.tracks)
        if (studio_.isValid(track))
            (void) studio_.engine().setArrangementMidiClips(track.midiId, clips);
    forgetMissingClips();
    studio_.markDirty();
}

void ArrangementView::forgetMissingClips()
{
    const auto& engine = studio_.engine();
    const auto missing = [&engine](const ClipRef& ref) {
        if (ref.launcherAudio())
            return false;
        return ref.track.midi ? findMidiClip(engine, ref.track.midiId, ref.clipId) == nullptr
                              : findAudioClip(engine, ref.track.audioIndex, ref.clipId) == nullptr;
    };
    std::erase_if(state_.selectedClips, missing);
    if (state_.editedClip && missing(*state_.editedClip))
        state_.editedClip.reset();
}

void ArrangementView::rememberMidiClips(const std::vector<TrackRef>& tracks)
{
    dropStaleRefs();
    midiClipsBefore_ = midiClipsOf(tracks);
}

void ArrangementView::alsoRememberMidiClips(const TrackRef& track)
{
    if (!midiClipsBefore_)
        midiClipsBefore_.emplace();
    auto& tracks = midiClipsBefore_->tracks;
    if (std::none_of(tracks.begin(), tracks.end(), [&track](const auto& kept) { return kept.first == track; }))
        tracks.push_back(std::move(midiClipsOf({ track }).tracks.front()));
}

void ArrangementView::keepMidiClipsStep()
{
    auto before = std::exchange(midiClipsBefore_, std::nullopt);
    if (!before)
        return;
    std::vector<TrackRef> tracks;
    for (const auto& entry : before->tracks)
        tracks.push_back(entry.first);
    const auto now = midiClipsOf(tracks);
    const auto changed = !std::equal(before->tracks.begin(), before->tracks.end(), now.tracks.begin(), now.tracks.end(),
                                     [](const auto& a, const auto& b) {
                                         return std::equal(a.second.begin(), a.second.end(), b.second.begin(), b.second.end(),
                                                           window::same);
                                     });
    if (!changed)
        return;
    midiClipsUndo_.push_back(std::move(*before));
    if (midiClipsUndo_.size() > 64)
        midiClipsUndo_.erase(midiClipsUndo_.begin());
    midiClipsRedo_.clear();
    ++midiClipSteps_;
}

bool ArrangementView::undoMidiClips()
{
    dropStaleRefs();
    if (midiClipsUndo_.empty())
        return false;
    auto edit = std::move(midiClipsUndo_.back());
    midiClipsUndo_.pop_back();
    std::vector<TrackRef> tracks;
    for (const auto& entry : edit.tracks)
        tracks.push_back(entry.first);
    midiClipsRedo_.push_back(midiClipsOf(tracks));
    restoreMidiClips(edit);
    return true;
}

bool ArrangementView::redoMidiClips()
{
    dropStaleRefs();
    if (midiClipsRedo_.empty())
        return false;
    auto edit = std::move(midiClipsRedo_.back());
    midiClipsRedo_.pop_back();
    std::vector<TrackRef> tracks;
    for (const auto& entry : edit.tracks)
        tracks.push_back(entry.first);
    midiClipsUndo_.push_back(midiClipsOf(tracks));
    restoreMidiClips(edit);
    return true;
}

bool ArrangementView::undoAutomation()
{
    dropStaleRefs();
    if (automationUndo_.empty())
        return false;
    auto edit = std::move(automationUndo_.back());
    automationUndo_.pop_back();
    if (!edit.track.isMaster() && !studio_.isValid(edit.track))
        return false;
    automationRedo_.push_back({ edit.track, edit.lane, studio_.lanePoints(edit.track, edit.lane) });
    studio_.setLanePoints(edit.track, edit.lane, edit.points);
    return true;
}

bool ArrangementView::redoAutomation()
{
    dropStaleRefs();
    if (automationRedo_.empty())
        return false;
    auto edit = std::move(automationRedo_.back());
    automationRedo_.pop_back();
    if (!edit.track.isMaster() && !studio_.isValid(edit.track))
        return false;
    automationUndo_.push_back({ edit.track, edit.lane, studio_.lanePoints(edit.track, edit.lane) });
    studio_.setLanePoints(edit.track, edit.lane, edit.points);
    return true;
}

// Clicks on an automation band: its name chooses the lane; the rest is its
// curve editor's (drawn with the lane). True when the band took the click.
bool ArrangementView::handleAutomationInput(const std::vector<LaneHit>& lanes)
{
    const auto mouse = ImGui::GetIO().MousePos;
    // A curve editor in a gesture keeps the pointer.
    if (std::any_of(curveEditors_.begin(), curveEditors_.end(), [](const auto& entry) { return entry.second.busy(); }))
        return true;
    if (!ImGui::IsItemHovered())
        return false;
    const LaneHit* lane = nullptr;
    for (const auto& candidate : lanes)
        if (candidate.automation && mouse.y >= candidate.clipBottom && mouse.y < candidate.bottom - dp(3.0f)) {
            lane = &candidate;
            break;
        }
    if (lane == nullptr) {
        // A click among the clips: the keys go back to them.
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            unfocusCurves();
        return false;
    }

    // The lane's name chooses the lane.
    if (const auto label = laneLabelRect(*lane); label.Contains(mouse)) {
        ImGui::SetTooltip("%s", L("Choisir ce que le couloir automatise", "Choose what the lane automates"));
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            state_.selectTrack(lane->track);
            laneChooserTrack_ = lane->track;
            ImGui::OpenPopup(laneChooserId_);
        }
        return true;
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        state_.selectTrack(lane->track);
    return true;
}

// The lanes a track can show: its volume, the parameters already automated,
// then every device of its chain with its parameters.
void ArrangementView::laneChooserMenu()
{
    if (!ImGui::BeginPopup("##laneChooser"))
        return;
    if (!laneChooserTrack_ || (!laneChooserTrack_->isMaster() && !studio_.isValid(*laneChooserTrack_))) {
        ImGui::EndPopup();
        return;
    }
    const auto track = *laneChooserTrack_;
    const auto shown = studio_.shownLane(track);
    const auto automated = studio_.automatedParameters(track);
    const auto isAutomated = [&automated](const cydaw::base::Text& binding) {
        return std::find(automated.begin(), automated.end(), binding) != automated.end();
    };
    const auto mark = "\xe2\x97\x8f";
    if (ImGui::MenuItem(L("Volume", "Volume"), studio_.lanePoints(track, {}).empty() ? nullptr : mark, shown.isEmpty()))
        studio_.setShownLane(track, {});
    const auto* slot = studio_.graphFor(track);
    if (slot == nullptr) {
        ImGui::EndPopup();
        return;
    }
    auto nodes = slot->graph().editorNodes();
    // A hardware synth's knobs by their own names, those that stand for
    // nothing left out.
    auto& hardware = studio_.externalSynths();
    hardware.nameKnobs(track, nodes);
    for (auto& node : nodes)
        std::erase_if(node.parameters, [&](const auto& parameter) { return hardware.unused(track, parameter.binding); });
    std::erase_if(nodes, [](const auto& node) { return node.boundary || node.parameters.empty(); });
    std::stable_sort(nodes.begin(), nodes.end(), [](const auto& a, const auto& b) {
        if (std::abs(a.position.x - b.position.x) > 0.02f)
            return a.position.x < b.position.x;
        return a.position.y < b.position.y;
    });
    const auto nameOf = [](const auto& node, const auto& parameter) {
        return node.title + cydaw::base::Text::fromUTF8(" \xc2\xb7 ") + parameter.label;
    };
    if (!automated.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("%s", L("Automatisés", "Automated"));
        for (const auto& node : nodes)
            for (const auto& parameter : node.parameters)
                if (isAutomated(parameter.binding)
                    && ImGui::MenuItem(nameOf(node, parameter).toRawUTF8(), mark, shown == parameter.binding))
                    studio_.setShownLane(track, parameter.binding);
    }
    for (const auto& binding : automated) {
        std::size_t plugin {};
        std::uint32_t parameter {};
        if (!Studio::parsePluginLane(binding, plugin, parameter))
            continue;
        const auto plugins = studio_.engine().trackPlugins(track.audioIndex);
        const auto name = (plugin < plugins.size() ? plugins[plugin].name : cydaw::base::Text("Plugin"))
                          + cydaw::base::Text::fromUTF8(" \xc2\xb7 ") + studio_.pluginParameterName(track, binding);
        if (ImGui::MenuItem(name.toRawUTF8(), mark, shown == binding))
            studio_.setShownLane(track, binding);
    }
    if (!nodes.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("%s", L("Périphériques", "Devices"));
    }
    for (const auto& node : nodes) {
        ImGui::PushID(static_cast<int>(node.id));
        if (ImGui::BeginMenu(node.title.toRawUTF8())) {
            // What the engine can follow: the chain's cards, the knobs
            // inside its modules, the instrument's own settings.
            const auto item = [&](const auto& parameter, const cydaw::base::Text& label) {
                const auto reachable = studio_.canAutomate(track, parameter.binding);
                if (ImGui::MenuItem(label.toRawUTF8(), isAutomated(parameter.binding) ? mark : nullptr, shown == parameter.binding,
                                    reachable))
                    studio_.setShownLane(track, parameter.binding);
            };
            // Many values (an equaliser's eight bands and their dynamics):
            // a menu for each group their names start with ("Bande 3 · Gain").
            const auto grouped = node.parameters.size() > 16;
            const auto separator = cydaw::base::Text::fromUTF8(" \xc2\xb7 ");
            std::vector<cydaw::base::Text> groups;
            for (const auto& parameter : node.parameters) {
                const auto at = parameter.label.indexOf(separator);
                if (!grouped || at <= 0) {
                    item(parameter, parameter.label);
                    continue;
                }
                const auto group = parameter.label.substring(0, at);
                if (std::find(groups.begin(), groups.end(), group) != groups.end())
                    continue;
                groups.push_back(group);
                if (ImGui::BeginMenu(group.toRawUTF8())) {
                    for (const auto& member : node.parameters)
                        if (member.label.startsWith(group + separator))
                            item(member, member.label.substring(group.length() + separator.length()));
                    ImGui::EndMenu();
                }
            }
            ImGui::EndMenu();
        }
        ImGui::PopID();
    }
    // The plugins of an audio track, with what their workers report.
    const auto plugins = (track.midi || track.master) ? std::vector<app::AudioTrackController::TrackInfo::PluginInfo> {}
                                    : studio_.engine().trackPlugins(track.audioIndex);
    if (!plugins.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("%s", L("Plugins", "Plugins"));
        for (std::size_t plugin = 0; plugin < plugins.size(); ++plugin) {
            ImGui::PushID(static_cast<int>(1'000 + plugin));
            if (ImGui::BeginMenu(plugins[plugin].name.toRawUTF8(), plugins[plugin].running)) {
                const auto& parameters = pluginParameters(track.audioIndex, plugin, true);
                if (parameters.empty())
                    ImGui::TextDisabled("%s", L("Aucun paramètre lu", "No parameter read"));
                for (const auto& parameter : parameters) {
                    if (!parameter.automatable)
                        continue;
                    const auto lane = Studio::pluginLaneName(plugin, parameter.index);
                    ImGui::PushID(static_cast<int>(parameter.index));
                    if (ImGui::MenuItem(parameter.name.isNotEmpty() ? parameter.name.toRawUTF8() : "?",
                                        isAutomated(lane) ? mark : nullptr, shown == lane)) {
                        studio_.rememberPluginParameterName(lane, parameter.name);
                        studio_.setShownLane(track, lane);
                    }
                    ImGui::PopID();
                }
                ImGui::EndMenu();
            }
            ImGui::PopID();
        }
    }
    ImGui::EndPopup();
}

void ArrangementView::trackContextMenu()
{
    if (!ImGui::BeginPopup("##trackContext"))
        return;
    if (contextTrack_ && contextTrack_->isMaster()) {
        if (ImGui::MenuItem(L("Automation du master", "Master automation"), nullptr, studio_.automationVisible(*contextTrack_)))
            studio_.setAutomationVisible(*contextTrack_, !studio_.automationVisible(*contextTrack_));
        if (ImGui::MenuItem(L("Choisir le paramètre…", "Choose parameter…"))) {
            studio_.setAutomationVisible(*contextTrack_, true);
            chooseLaneFor_ = *contextTrack_;
        }
    } else if (contextTrack_ && studio_.isValid(*contextTrack_)) {
        const auto track = *contextTrack_;
        ImGui::TextDisabled("%s", studio_.trackName(track).toRawUTF8());
        ImGui::Separator();
        if (ImGui::MenuItem(L("Renommer", "Rename"), L("Double-clic", "Double click"))) {
            renamingTrack_ = track;
            focusRename_ = true;
            std::snprintf(renameBuffer_, sizeof(renameBuffer_), "%s", studio_.trackName(track).toRawUTF8());
        }
        if (ImGui::BeginMenu(L("Couleur", "Colour"))) {
            for (auto index = 0; index < 12; ++index) {
                ImGui::PushID(index);
                const auto colour = theme::trackColour(index);
                if (ui::colourChip("##c", colour, ImVec2(dp(18.0f), dp(18.0f)))) {
                    studio_.setTrackColour(track, theme::toArgb(colour));
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
                if (index % 6 != 5)
                    ImGui::SameLine(0.0f, dp(3.0f));
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(L("Monter", "Move up")))
            (void) studio_.moveTrack(track, -1);
        if (ImGui::MenuItem(L("Descendre", "Move down")))
            (void) studio_.moveTrack(track, 1);
        if (track.midi && ImGui::MenuItem(L("Nouveau clip à la tête de lecture", "New clip at the playhead")))
            createMidiClipAt(track, studio_.engine().position());
        if (!track.midi && !studio_.isBusTrack(track)) {
            if (ImGui::MenuItem(L("Nouveau clip MIDI à la tête de lecture", "New MIDI clip at the playhead")))
                createMidiClipAt(track, studio_.engine().position());
            ui::tooltip(L("La piste devient hybride : un instrument joue les notes, son son passe dans les effets de la piste.",
                          "The track becomes hybrid: an instrument plays the notes, its sound goes through the track's effects."));
        }
        if (!studio_.isBusTrack(track)) {
            if (ImGui::MenuItem(L("Nouveau clip audio à la tête de lecture", "New audio clip at the playhead")))
                createAudioClipAt(track, studio_.engine().position());
            if (track.midi)
                ui::tooltip(L("Un clip audio vide. La piste devient hybride : ses clips audio jouent dans ses effets, après l'instrument.",
                              "An empty audio clip. The track becomes hybrid: its audio clips play into its effects, after the instrument."));
        }
        if (ImGui::MenuItem(L("Automation du volume", "Volume automation"), nullptr, studio_.automationVisible(track)))
            studio_.setAutomationVisible(track, !studio_.automationVisible(track));
        clipboardMenu(false);
        ImGui::Separator();
        if (ImGui::MenuItem(L("Supprimer la piste", "Delete track")))
            state_.deleteTrackRequest = track;
    }
    ImGui::EndPopup();
}

} // namespace cydaw::v2
