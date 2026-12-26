#include <cydaw/base/Utilities.h>
#include <cydaw/base/Text.h>
#include "ClipEditorView.h"
#include "../app/ClipWindow.h"
#include "ClipReference.h"

#include "AudioEditorView.h"
#include "MasterClipEditor.h"

#include "Icons.h"
#include "ImGuiHost.h"
#include "Theme.h"
#include "Widgets.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace cydaw::v2 {

using ui::dp;
using ui::L;

void clip_reference::button(Studio& studio, UiState& state, const TrackRef& edited)
{
    const auto count = static_cast<int>(state.clipReferences.size());
    const auto label = ui::Ls("Superposition", "Overlay") + (count > 0 ? " (" + cydaw::base::Text(count) + ")" : cydaw::base::Text())
                       + "###clipReference";
    if (ImGui::Button(label.toRawUTF8()))
        ImGui::OpenPopup("##clipReferences");
    ui::recordSpot("clip-reference:toggle");
    if (!ImGui::BeginPopup("##clipReferences"))
        return;
    if (ImGui::MenuItem(L("Tout retirer", "Clear all"), nullptr, false, count > 0))
        state.clipReferences.clear();
    ImGui::Separator();
    if (ImGui::BeginChild("##referenceTracks", ImVec2(dp(260.0f), dp(210.0f)))) {
        for (const auto& track : studio.tracks()) {
            if (track == edited || track.master || track.isBus() || studio.isBusTrack(track))
                continue;
            const auto key = studio.routingKey(track);
            if (key == 0)
                continue;
            ImGui::PushID(cydaw::base::Text(static_cast<std::int64_t>(key)).toRawUTF8());
            const auto name = studio.trackName(track) + (track.midi ? "  ·  MIDI" : "  ·  Audio");
            auto on = state.clipReferences.contains(key);
            if (ImGui::Checkbox(name.toRawUTF8(), &on)) {
                if (on)
                    state.clipReferences.insert(key);
                else
                    state.clipReferences.erase(key);
            }
            ui::recordSpot("clip-reference:" + studio.trackName(track).toStdString());
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::EndPopup();
}

void clip_reference::draw(Studio& studio, const UiState& state, const TrackRef& edited, WaveformCache& waveforms,
                          ImGuiHost& host, ImDrawList& list, const ImVec2 minimum, const ImVec2 maximum,
                          const std::function<float(double)>& xOf, const std::function<float(int)>& yOf,
                          const float noteHeight)
{
    if (state.clipReferences.empty() || maximum.x <= minimum.x)
        return;
    auto& engine = studio.engine();
    // A beat of the song where it plays, its tempo changes followed.
    const auto xOfBeat = [&](const double beat) { return xOf(engine.timeAtBeat(beat)); };
    auto row = 0;
    list.PushClipRect(minimum, maximum, true);
    for (const auto key : state.clipReferences) {
        const auto track = studio.trackForKey(key);
        if (!track || *track == edited)
            continue;
        const auto color = theme::fromArgb(studio.trackColour(*track));
        const auto center = minimum.y + (maximum.y - minimum.y) * (0.23f + 0.18f * (row++ % 4));
        const auto waveHeight = std::min(dp(58.0f), (maximum.y - minimum.y) * 0.18f);
        const auto drawWave = [&](const cydaw::base::File& source, const double from, const double duration,
                                  const auto& sourceTime) {
            const auto left = xOf(from);
            const auto right = xOf(from + duration);
            if (left >= maximum.x || right <= minimum.x || right <= left)
                return;
            auto* waveform = waveforms.get(source);
            if (waveform == nullptr)
                return;
            if (!waveform->isFullyLoaded())
                host.wake(2);
            const auto colorWave = theme::alpha(color, 0.47f);
            const auto scale = duration / static_cast<double>(right - left);
            for (auto x = std::max(left, minimum.x); x < std::min(right, maximum.x); x += 1.0f) {
                const auto a = sourceTime((x - left) * scale);
                const auto b = sourceTime(std::min(duration, (x + 1.0f - left) * scale));
                float low = 0, high = 0;
                for (int channel = 0; channel < std::min(2, waveform->getNumChannels()); ++channel) {
                    float lo = 0, hi = 0;
                    waveform->getApproximateMinMax(std::min(a, b), std::max(a, b) + 1.0e-6, channel, lo, hi);
                    low = std::min(low, lo);
                    high = std::max(high, hi);
                }
                if (high - low > .002f)
                    list.AddLine(ImVec2(x, center - high * waveHeight), ImVec2(x, center - low * waveHeight), colorWave);
            }
        };
        const auto drawTrack = [&](const TrackRef& part) {
            if (part == edited)
                return;
            if (part.midi) {
                if (const auto* clips = engine.midiClipsView(part.midiId))
                    for (const auto& clip : *clips) {
                        if (clip.launcherScene >= 0 || xOfBeat(clip.startBeats + clip.lengthBeats) <= minimum.x
                            || xOfBeat(clip.startBeats) >= maximum.x)
                            continue;
                        clip.eachHeard([&](const auto& note, const double start, const double stop, double) {
                            const auto left = xOfBeat(clip.startBeats + start);
                            const auto right = xOfBeat(clip.startBeats + stop);
                            const auto y = yOf ? yOf(note.noteNumber) : center + (60 - note.noteNumber) * dp(.38f);
                            const auto height = yOf ? std::max(dp(2.0f), noteHeight * .52f) : dp(3.0f);
                            if (right >= minimum.x && left <= maximum.x && y + height >= minimum.y && y <= maximum.y)
                                list.AddRectFilled(ImVec2(left, y), ImVec2(std::max(left + 1.0f, right), y + height),
                                                   theme::alpha(color, .42f), dp(1.5f));
                        });
                    }
                return;
            }
            if (const auto* clips = engine.audioClipsView(part.audioIndex))
                for (const auto& clip : *clips)
                    if (clip.usesEventTimeline) {
                        // What each turn of its loop lets hear of each sound.
                        app::clip_window::loopOf(clip).each([&](const double contentFrom, const double contentTo, const double at) {
                            for (const auto& event : clip.events) {
                                const auto a = std::max(contentFrom, event.startSeconds);
                                const auto b = std::min(contentTo, event.startSeconds + event.durationSeconds);
                                if (b > a)
                                    drawWave(event.sourceFile, clip.startSeconds + at + a - contentFrom, b - a, [&event, a](const double seconds) {
                                        return app::AudioTrackController::eventSourceTime(event, a - event.startSeconds + seconds);
                                    });
                            }
                        });
                    } else {
                        drawWave(clip.sourceFile, clip.startSeconds, clip.durationSeconds,
                                 [&clip](double seconds) { return app::AudioTrackController::clipSourceTime(clip, seconds); });
                    }
        };
        drawTrack(*track);
        if (const auto companion = studio.companionOf(*track))
            drawTrack(*companion);
    }
    list.PopClipRect();
}

namespace {

bool isBlack(const int note)
{
    const auto pc = ((note % 12) + 12) % 12;
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
}

std::string noteName(const int note)
{
    static const char* namesFr[] = { "Do", "Do#", "Ré", "Ré#", "Mi", "Fa", "Fa#", "Sol", "Sol#", "La", "La#", "Si" };
    static const char* namesEn[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    const auto pc = ((note % 12) + 12) % 12;
    char text[16];
    std::snprintf(text, sizeof(text), "%s%d", ui::french() ? namesFr[pc] : namesEn[pc], note / 12 - 1);
    return text;
}

// How long a beat of the clip lasts there: the song's tempo where it plays, or
// for a launcher clip the project's.
double beatSeconds(const app::AudioTrackController& engine, const app::AudioTrackController::MidiClip& clip, const double beat = 0.0)
{
    if (clip.launcherScene >= 0)
        return 60.0 / std::max(1.0, engine.tempo());
    const auto at = std::max(0.0, clip.startBeats + beat);
    return std::max(1.0e-6, engine.timeAtBeat(at + 1.0) - engine.timeAtBeat(at));
}

const app::AudioTrackController::MidiClip* findMidiClip(const app::AudioTrackController& engine, const std::uint64_t trackId,
                                                       const std::uint64_t clipId)
{
    if (const auto* clips = engine.midiClipsView(trackId))
        for (const auto& clip : *clips)
            if (clip.id == clipId)
                return &clip;
    return nullptr;
}

const app::AudioTrackController::AudioClip* findAudioClip(const app::AudioTrackController& engine, const std::size_t index,
                                                         const std::uint64_t clipId)
{
    if (const auto* clips = engine.audioClipsView(index))
        for (const auto& clip : *clips)
            if (clip.id == clipId)
                return &clip;
    return nullptr;
}

// Where a note may start: in the arrangement a clip keeps those its left edge
// hides; the launcher's starts at its first beat.
double startIn(const app::AudioTrackController::MidiClip& clip, const double beat)
{
    return clip.launcherScene >= 0 ? std::max(0.0, beat) : beat;
}

// What Ctrl+C took: notes (their starts from the first's) and the room
// they take on the grid; velocities, in time order.
struct NoteClipboard {
    std::vector<app::AudioTrackController::MidiNote> notes;
    double span {};
};

NoteClipboard& noteClipboard()
{
    static NoteClipboard clipboard;
    return clipboard;
}

std::vector<float>& velocityClipboard()
{
    static std::vector<float> clipboard;
    return clipboard;
}

// The editing modes' pictures: notes on rows; a note's pitch bending up; a
// level rising (the gain).
void pictureNotes(ImDrawList* list, const ImVec2 min, const ImVec2 max, const ImU32 colour)
{
    const auto w = max.x - min.x;
    const auto h = max.y - min.y;
    const auto thick = std::max(2.0f, h * 0.24f);
    const struct {
        float from;
        float to;
        float y;
    } bars[] = { { 0.0f, 0.42f, 0.14f }, { 0.3f, 0.72f, 0.5f }, { 0.58f, 1.0f, 0.86f } };
    for (const auto& bar : bars)
        list->AddRectFilled(ImVec2(min.x + w * bar.from, min.y + h * bar.y - thick * 0.5f), ImVec2(min.x + w * bar.to, min.y + h * bar.y + thick * 0.5f),
                            colour, thick * 0.3f);
}

// A curve drawn by hand, the pencil at its end.
void picturePencil(ImDrawList* list, const ImVec2 min, const ImVec2 max, const ImU32 colour)
{
    const auto w = max.x - min.x;
    const auto h = max.y - min.y;
    const auto at = [&](const float x, const float y) { return ImVec2(min.x + w * x, min.y + h * y); };
    list->AddBezierCubic(at(0.0f, 0.72f), at(0.18f, 0.3f), at(0.28f, 1.15f), at(0.5f, 0.84f), theme::alpha(colour, 0.6f), std::max(1.2f, h * 0.1f), 14);
    const ImVec2 body[] = { at(0.58f, 0.62f), at(0.88f, 0.02f), at(1.04f, 0.14f), at(0.74f, 0.74f) };
    list->AddConvexPolyFilled(body, 4, colour);
    list->AddTriangleFilled(at(0.56f, 0.68f), at(0.72f, 0.8f), at(0.5f, 0.96f), colour);
}

void picturePitch(ImDrawList* list, const ImVec2 min, const ImVec2 max, const ImU32 colour)
{
    const auto w = max.x - min.x;
    const auto h = max.y - min.y;
    const auto thick = std::max(1.5f, h * 0.16f);
    // A held note, then a glide up, settling.
    std::vector<ImVec2> line { ImVec2(min.x, max.y - h * 0.12f), ImVec2(min.x + w * 0.38f, max.y - h * 0.12f) };
    for (auto step = 1; step <= 10; ++step) {
        const auto u = static_cast<float>(step) / 10.0f;
        const auto bent = 1.0f - std::pow(1.0f - u, 2.6f);
        line.emplace_back(min.x + w * (0.38f + 0.62f * u), max.y - h * 0.12f - h * 0.76f * bent);
    }
    list->AddPolyline(line.data(), static_cast<int>(line.size()), colour, thick);
    list->AddCircleFilled(line.back(), thick * 1.1f, colour);
}

void pictureGain(ImDrawList* list, const ImVec2 min, const ImVec2 max, const ImU32 colour)
{
    // A level rising from nothing to full: a wedge.
    list->AddTriangleFilled(ImVec2(min.x, max.y), ImVec2(max.x, max.y), ImVec2(max.x, min.y), colour);
}

// The lane's pictures: a velocity's stalk, a die, a wave, a press, a level,
// left and right.
void pictureVelocity(ImDrawList* list, const ImVec2 min, const ImVec2 max, const ImU32 colour)
{
    const auto x = (min.x + max.x) * 0.5f;
    const auto thick = std::max(1.5f, (max.y - min.y) * 0.16f);
    list->AddLine(ImVec2(x, max.y), ImVec2(x, min.y + (max.y - min.y) * 0.3f), colour, thick);
    list->AddCircleFilled(ImVec2(x, min.y + (max.y - min.y) * 0.25f), thick * 1.5f, colour);
}

void pictureChance(ImDrawList* list, const ImVec2 min, const ImVec2 max, const ImU32 colour)
{
    const auto size = std::min(max.x - min.x, max.y - min.y);
    const ImVec2 a((min.x + max.x - size) * 0.5f, (min.y + max.y - size) * 0.5f);
    const ImVec2 b(a.x + size, a.y + size);
    list->AddRect(a, b, colour, size * 0.2f, std::max(1.2f, size * 0.1f));
    const auto dot = std::max(1.2f, size * 0.1f);
    for (const auto& [u, v] : { std::pair { 0.3f, 0.3f }, std::pair { 0.5f, 0.5f }, std::pair { 0.7f, 0.7f } })
        list->AddCircleFilled(ImVec2(a.x + size * u, a.y + size * v), dot, colour);
}

void pictureTimbre(ImDrawList* list, const ImVec2 min, const ImVec2 max, const ImU32 colour)
{
    std::vector<ImVec2> line;
    for (auto step = 0; step <= 16; ++step) {
        const auto u = static_cast<float>(step) / 16.0f;
        line.emplace_back(min.x + (max.x - min.x) * u,
                          (min.y + max.y) * 0.5f - (max.y - min.y) * 0.42f * std::sin(u * 6.2832f) * (1.0f - 0.6f * u));
    }
    list->AddPolyline(line.data(), static_cast<int>(line.size()), colour, std::max(1.4f, (max.y - min.y) * 0.13f));
}

void picturePressure(ImDrawList* list, const ImVec2 min, const ImVec2 max, const ImU32 colour)
{
    const auto x = (min.x + max.x) * 0.5f;
    const auto h = max.y - min.y;
    const auto thick = std::max(1.4f, h * 0.13f);
    list->AddLine(ImVec2(x, min.y), ImVec2(x, max.y - h * 0.35f), colour, thick);
    list->AddTriangleFilled(ImVec2(x - h * 0.25f, max.y - h * 0.42f), ImVec2(x + h * 0.25f, max.y - h * 0.42f), ImVec2(x, max.y - h * 0.15f), colour);
    list->AddLine(ImVec2(min.x, max.y - thick * 0.5f), ImVec2(max.x, max.y - thick * 0.5f), colour, thick);
}

void picturePan(ImDrawList* list, const ImVec2 min, const ImVec2 max, const ImU32 colour)
{
    const auto y = (min.y + max.y) * 0.5f;
    const auto h = max.y - min.y;
    const auto thick = std::max(1.4f, h * 0.13f);
    list->AddLine(ImVec2(min.x + h * 0.3f, y), ImVec2(max.x - h * 0.3f, y), colour, thick);
    list->AddTriangleFilled(ImVec2(min.x, y), ImVec2(min.x + h * 0.4f, y - h * 0.3f), ImVec2(min.x + h * 0.4f, y + h * 0.3f), colour);
    list->AddTriangleFilled(ImVec2(max.x, y), ImVec2(max.x - h * 0.4f, y + h * 0.3f), ImVec2(max.x - h * 0.4f, y - h * 0.3f), colour);
}

// The picked notes in time order (a chord low to high).
std::vector<app::AudioTrackController::MidiNote> pickedInOrder(const app::AudioTrackController::MidiClip& clip,
                                                                const std::set<std::uint64_t>& selection)
{
    std::vector<app::AudioTrackController::MidiNote> picked;
    for (const auto& note : clip.notes)
        if (selection.contains(note.id))
            picked.push_back(note);
    std::sort(picked.begin(), picked.end(), [](const auto& a, const auto& b) {
        return a.startBeats < b.startBeats || (a.startBeats == b.startBeats && a.noteNumber < b.noteNumber);
    });
    return picked;
}

// A note's curve value at a place along it (0..1), between its points, as
// the engine plays it (each way bent as its first point says).
float curveAt(const std::vector<app::AudioTrackController::NoteExpressionPoint>& points, const float position)
{
    return app::AudioTrackController::NoteExpressionPoint::valueAt(points, position);
}

// Where to read a curve again when it is merged with another: its points,
// and inside its bent ways enough places to keep their shape.
void curvePlaces(const std::vector<app::AudioTrackController::NoteExpressionPoint>& points, std::vector<float>& places)
{
    for (std::size_t index = 0; index < points.size(); ++index) {
        places.push_back(points[index].position);
        if (index + 1 < points.size() && std::abs(points[index].bend) > 1.0e-4f)
            for (auto step = 1; step < 12; ++step)
                places.push_back(points[index].position
                                 + (points[index + 1].position - points[index].position) * static_cast<float>(step) / 12.0f);
    }
}

} // namespace

ClipEditorView::ClipEditorView(Studio& studio, UiState& state, WaveformCache& waveforms, ImGuiHost& host)
    : studio_(studio), state_(state), waveforms_(waveforms), host_(host), lanes_(studio, state)
{
}

ClipEditorView::~ClipEditorView() = default;

float ClipEditorView::beatToX(const double beat) const
{
    return gridMin_.x + static_cast<float>((beat - scrollBeats_) * pixelsPerBeat_ * ImGui::GetStyle().FontScaleDpi);
}

double ClipEditorView::xToBeat(const float x) const
{
    return scrollBeats_ + static_cast<double>(x - gridMin_.x) / (pixelsPerBeat_ * ImGui::GetStyle().FontScaleDpi);
}

float ClipEditorView::noteToY(const int note) const
{
    return gridMin_.y + static_cast<float>(127 - note) * dp(rowHeight_) - scrollY_;
}

int ClipEditorView::yToNote(const float y) const
{
    return std::clamp(127 - static_cast<int>(std::floor((y - gridMin_.y + scrollY_) / dp(rowHeight_))), 0, 127);
}

double ClipEditorView::snapBeat(const double beat) const
{
    if (!ui::snapping(state_.pianoRollSnap) || gridBeats_ <= 0.0)
        return beat;
    return gridOrigin_ + std::round((beat - gridOrigin_) / gridBeats_) * gridBeats_;
}

double ClipEditorView::gridStart(const double beat) const
{
    if (!ui::snapping(state_.pianoRollSnap) || gridBeats_ <= 0.0)
        return beat;
    return gridOrigin_ + std::floor((beat - gridOrigin_) / gridBeats_ + 1.0e-9) * gridBeats_;
}

double ClipEditorView::gridOrigin(const MidiClip& clip) const
{
    if (clip.launcherScene >= 0)
        return 0.0;
    const auto bar = std::max(1.0, static_cast<double>(studio_.engine().beatsPerBar()));
    const auto into = std::fmod(std::max(0.0, clip.startBeats), bar);
    return into < 1.0e-6 || bar - into < 1.0e-6 ? 0.0 : -into;
}

void ClipEditorView::drawBeats(ImDrawList* list, const ImVec2 min, const ImVec2 max) const
{
    const auto& p = theme::palette();
    const auto ppb = pixelsPerBeat_ * ImGui::GetStyle().FontScaleDpi;
    const auto bar = std::max(1.0, static_cast<double>(studio_.engine().beatsPerBar()));
    auto step = gridBeats_ > 0.0 ? gridBeats_ : 0.25;
    while (step * ppb < 6.0)
        step *= 2.0;
    const auto on = [](const double beat, const double unit) { return std::abs(std::remainder(beat, unit)) < 1.0e-6; };
    for (auto k = std::floor((xToBeat(min.x) - gridOrigin_) / step); gridOrigin_ + k * step < xToBeat(max.x); k += 1.0) {
        const auto beat = k * step;
        const auto x = beatToX(gridOrigin_ + beat);
        list->AddLine(ImVec2(x, min.y), ImVec2(x, max.y), on(beat, bar) ? p.lineStrong : on(beat, 1.0) ? p.gridStrong : p.grid);
    }
}

std::optional<double> ClipEditorView::playingBeat(const TrackRef& track, const MidiClip& clip) const
{
    // Where the launcher plays this clip (from its own start, as a stop and a
    // play start it again), or where the arrangement does, while it plays.
    auto& engine = studio_.engine();
    if (!engine.isPlaying())
        return std::nullopt;
    if (clip.launcherScene < 0) {
        const auto at = engine.beatAtTime(engine.position()) - clip.startBeats;
        if (!engine.arrangementPlaybackEnabled() || at < 0.0 || at > clip.lengthBeats)
            return std::nullopt;
        return clip.loop().contentAt(at);
    }
    if (studio_.playingScene(track) != clip.launcherScene)
        return std::nullopt;
    auto at = clip.playStartBeats + engine.midiLauncherClipPositionSeconds(track.midiId) * std::max(1.0, engine.tempoNow()) / 60.0;
    if (clip.looping && clip.loopEndBeats > clip.loopStartBeats && at > clip.loopEndBeats)
        at = clip.loopStartBeats + std::fmod(at - clip.loopStartBeats, clip.loopEndBeats - clip.loopStartBeats);
    return at >= 0.0 && at <= clip.lengthBeats ? std::optional(at) : std::nullopt;
}

MidiClipLanes::Timeline ClipEditorView::laneTimeline(const TrackRef& track, const MidiClip& clip) const
{
    const auto bounds = shownBounds(clip);
    MidiClipLanes::Timeline timeline;
    timeline.xOf = [this](const double beat) { return beatToX(beat); };
    timeline.beatAt = [this](const float x) { return xToBeat(x); };
    timeline.snap = [this](const double beat) { return snapBeat(beat); };
    timeline.drawGrid = [this](ImDrawList* list, const ImVec2 min, const ImVec2 max) { drawBeats(list, min, max); };
    timeline.gridStep = gridBeats_ > 0.0 ? gridBeats_ : 0.25;
    timeline.gridOrigin = gridOrigin_;
    timeline.beatSeconds = beatSeconds(studio_.engine(), clip);
    timeline.beatsPerBar = std::max(1, static_cast<int>(std::lround(studio_.engine().beatsPerBar())));
    timeline.playing = playingBeat(track, clip);
    timeline.from = bounds.playStart;
    timeline.to = bounds.playEnd;
    timeline.looping = bounds.looping;
    timeline.loopStart = bounds.loopStart;
    timeline.loopEnd = bounds.loopEnd;
    return timeline;
}

void ClipEditorView::playKey(const int note, const bool on)
{
    auto& engine = studio_.engine();
    if (on) {
        if (auditioning_ >= 0)
            engine.screenKeyboardNote(auditioning_, 0.0f, false);
        engine.screenKeyboardNote(note, defaultVelocity_, true);
        auditioning_ = note;
    } else if (auditioning_ >= 0) {
        engine.screenKeyboardNote(auditioning_, 0.0f, false);
        auditioning_ = -1;
    }
}

void ClipEditorView::draw()
{
    auto& engine = studio_.engine();
    // A track's clip opened after the master's: that one; else the master's.
    if (state_.editedClip) {
        state_.editedMasterScene.reset();
    } else if (state_.editedMasterScene) {
        if (master_ == nullptr)
            master_ = std::make_unique<MasterClipEditor>(studio_, state_);
        master_->draw(*state_.editedMasterScene);
        return;
    }
    if (!state_.editedClip) {
        ui::emptyState(L("Aucun clip ouvert", "No clip open"),
                       L("Double-cliquez un clip de l'arrangement ou du lanceur, ou une piste instrument vide pour en créer un.",
                         "Double click a clip of the arrangement or the launcher, or an empty instrument lane to create one."));
        return;
    }
    const auto ref = *state_.editedClip;
    if (ref.launcherAudio()) {
        const auto clip = engine.launcherClip(ref.track.audioIndex, ref.scene);
        if (!studio_.isValid(ref.track) || !clip) {
            state_.editedClip.reset();
            return;
        }
        drawLauncherAudio(ref.track, ref.scene, *clip);
    } else if (ref.track.midi) {
        const auto* clip = findMidiClip(engine, ref.track.midiId, ref.clipId);
        if (clip == nullptr) {
            state_.editedClip.reset();
            return;
        }
        drawMidi(ref.track, *clip);
    } else {
        const auto* clip = findAudioClip(engine, ref.track.audioIndex, ref.clipId);
        if (clip == nullptr) {
            state_.editedClip.reset();
            return;
        }
        drawAudio(ref.track, *clip);
    }
}

// ---- MIDI ------------------------------------------------------------------------------

void ClipEditorView::drawMidiToolbar(const TrackRef& track, const MidiClip& clip)
{
    const auto& p = theme::palette();
    auto& engine = studio_.engine();
    const auto chip = ImGui::GetCursorScreenPos();
    const auto height = ImGui::GetFrameHeight();
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(chip.x, chip.y + height * 0.2f), ImVec2(chip.x + dp(4.0f), chip.y + height * 0.8f),
                                              theme::fromArgb(clip.colour != 0 ? clip.colour : 0xff4fd3aeu), dp(2.0f));
    ImGui::Dummy(ImVec2(dp(6.0f), height));
    ImGui::SameLine(0.0f, dp(4.0f));
    char name[96];
    std::snprintf(name, sizeof(name), "%s", clip.name.toRawUTF8());
    ImGui::SetNextItemWidth(dp(150.0f));
    if (ImGui::InputText("##clipName", name, sizeof(name), ImGuiInputTextFlags_EnterReturnsTrue)
        && engine.setMidiClipPresentation(track.midiId, clip.id, cydaw::base::Text::fromUTF8(name), 0))
        studio_.markDirty();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", studio_.trackName(track).toRawUTF8());
    if (clip.launcherScene < 0) {
        ImGui::SameLine();
        clip_reference::button(studio_, state_, track);
    }

    ui::toolbarSeparator();
    ImGui::TextDisabled("%s", L("Longueur", "Length"));
    ImGui::SameLine();
    auto length = static_cast<float>(clip.lengthBeats);
    const auto longer = ui::dragNumber("##length", &length, 0.25f, 0.25f, 1024.0f, L("%.2f temps", "%.2f beats"), dp(96.0f));
    if (ImGui::IsItemActivated())
        lengthDrag_ = engine.beginMidiEdit(track.midiId, clip.id);
    if (longer) {
        const auto beats = std::max(0.25, static_cast<double>(length));
        const auto now = clipBounds(clip);
        if (clip.launcherScene < 0) {
            // Its right edge: further than its loop, it repeats.
            (void) engine.setMidiClipTimelineBounds(track.midiId, clip.id, beats, 0.0, beats, now.loopStart, now.loopEnd, now.looping);
        } else {
            const auto loopEnd = clip.loopEndBeats > 0.0 ? std::min(clip.loopEndBeats, beats) : beats;
            (void) engine.setMidiClipTimelineBounds(track.midiId, clip.id, beats, std::min(clip.playStartBeats, beats - 0.25), beats,
                                                    std::min(clip.loopStartBeats, loopEnd - 0.25), loopEnd, clip.looping);
        }
        studio_.markDirty();
    }
    if (lengthDrag_ && !ImGui::IsItemActive()) {
        lengthDrag_ = false;
        (void) engine.endMidiEdit();
    }
    ImGui::SameLine();
    auto looping = clip.looping;
    if (ui::loopToggle("midiClipLoop", &looping, L("Boucle : le clip boucle", "Loop: the clip loops"))) {
        const auto held = engine.beginMidiEdit(track.midiId, clip.id);
        (void) engine.setMidiClipLooping(track.midiId, clip.id, looping);
        if (held)
            (void) engine.endMidiEdit();
        studio_.markDirty();
    }

    ui::toolbarSeparator();
    (void) ui::snapToggle("pianoRollSnap", &state_.pianoRollSnap);
    ImGui::SameLine(0.0f, dp(4.0f));
    ImGui::TextDisabled("%s", L("Grille", "Grid"));
    ImGui::SameLine();
    static constexpr double grids[] = { 1.0, 0.5, 0.25, 0.125, 1.0 / 3.0, 1.0 / 6.0, 0.0 };
    const char* gridNames[] = { "1/4", "1/8", "1/16", "1/32", "1/8T", "1/16T", L("Libre", "Off") };
    auto current = 2;
    for (auto index = 0; index < 7; ++index)
        if (std::abs(gridBeats_ - grids[index]) < 1.0e-6)
            current = index;
    ImGui::SetNextItemWidth(dp(70.0f));
    if (ImGui::Combo("##grid", &current, gridNames, 7))
        gridBeats_ = grids[current];
    ImGui::SameLine();
    ImGui::TextDisabled("%s", L("Vél.", "Vel."));
    ImGui::SameLine();
    auto velocity = defaultVelocity_ * 127.0f;
    if (ui::dragNumber("##velocity", &velocity, 0.5f, 1.0f, 127.0f, "%.0f", dp(46.0f)))
        defaultVelocity_ = velocity / 127.0f;
    ui::tooltip(L("Vélocité des nouvelles notes et du clavier", "Velocity of new notes and of the keyboard"));

    ui::toolbarSeparator();
    {
        // The modes, as pictures (their names in their tooltips).
        const char* tips[] = {
            L("Notes : les placer, les déplacer, les allonger", "Notes: place, move and stretch them"),
            L("Hauteur : dessiner la hauteur sur les notes (un demi-ton par rangée). Clic : un point, glisser : sa hauteur au "
              "demi-ton (Maj : libre), Alt+glisser entre deux points : courber, double-clic : l'ôter ; clic droit : glisser vers "
              "la note suivante, vibrato, chute…",
              "Pitch: draw the pitch on the notes (a semitone a row). Click: a point, drag: its pitch by semitones (Shift: free), "
              "Alt+drag between two points: bend, double click: remove it; right click: glide to the next note, vibrato, fall…"),
            L("Volume : dessiner le volume des notes dans la bande du bas (dB) ; clic droit : formes (souffle, accent…)",
              "Gain: draw the notes' gain in the lane below (dB); right click: shapes (swell, accent…)")
        };
        const ui::Picture pictures[] = { pictureNotes, picturePitch };
        const char* ids[] = { "##exprNotes", "##exprPitch" };
        for (auto index = 0; index < 2; ++index) {
            if (index > 0)
                ImGui::SameLine(0.0f, dp(2.0f));
            auto on = static_cast<int>(expression_) == index;
            if (ui::pictureToggle(ids[index], &on, p.accent, pictures[index], tips[index], ImGui::GetFrameHeight(), ImGui::GetFrameHeight()))
                expression_ = static_cast<Expression>(index);
        }
    }
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ui::iconButton(icon::presets, L("Formes d'expression pour la sélection", "Expression shapes for the selection"))) {
        shapeTarget_ = 0;
        openShapes_ = true;
    }
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ui::iconButton(icon::shuffle, L("Humaniser : petites variations de placement, vélocité et longueur",
                                        "Humanise: small changes of timing, velocity and length")))
        ImGui::OpenPopup("##humanise");
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ImGui::Button(L("Traitement…", "Processing…")) && state_.editedClip)
        state_.processingRequest = *state_.editedClip;
    ui::tooltip(L("Appliquer un traitement MIDI (mode Traitements) : variations, décalages, swing… avant / après à l'écoute",
                  "Apply a MIDI processing (Processings mode): variations, offsets, swing… before / after by ear"));

    // The clip's automation, under the notes.
    ImGui::SameLine(0.0f, dp(2.0f));
    (void) ui::toggle(MidiClipLanes::automated(clip) ? L("Automation \xe2\x97\x8f###midiLanes", "Automation \xe2\x97\x8f###midiLanes")
                                                     : L("Automation###midiLanes", "Automation###midiLanes"),
                      &state_.midiClipLanes, p.modulation, ImVec2(0.0f, 0.0f),
                      L("Les courbes du clip, sous ses notes : contrôleurs MIDI (modulation, expression, pédale…), volume, panoramique, potards de "
                        "la piste (\xe2\x97\x8f : il en a)",
                        "The clip's curves, under its notes: MIDI controllers (modulation, expression, pedal…), volume, pan, the track's knobs "
                        "(\xe2\x97\x8f: it has some)"));
    if (state_.midiClipLanes) {
        ImGui::SameLine(0.0f, dp(2.0f));
        (void) ui::pictureToggle("##curvePencil", &state_.curvePencil, p.modulation, picturePencil,
                                 L("Crayon : glisser dans une courbe la dessine à main levée (Maj : en marches sur la grille)",
                                   "Pencil: a drag in a curve draws it freehand (Shift: in steps on the grid)"),
                                 ImGui::GetFrameHeight(), ImGui::GetFrameHeight());
    }

    ui::toolbarSeparator();
    ImGui::BeginDisabled(selection_.empty());
    if (ui::iconButton(icon::grid, L("Quantifier la sélection (Q)", "Quantise the selection (Q)"))) {
        (void) engine.beginMidiEdit(track.midiId, clip.id);
        for (const auto& note : clip.notes)
            if (selection_.contains(note.id))
                (void) engine.updateMidiNote(track.midiId, clip.id, note.id, note.noteNumber,
                                             startIn(clip, gridOrigin_ + std::round((note.startBeats - gridOrigin_) / std::max(1.0e-3, gridBeats_)) * gridBeats_),
                                             note.durationBeats, note.velocity);
        (void) engine.endMidiEdit();
        studio_.markDirty();
    }
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ui::iconButton(icon::trash, L("Supprimer la sélection (Suppr)", "Delete the selection (Del)"))) {
        (void) engine.beginMidiEdit(track.midiId, clip.id);
        for (const auto id : selection_)
            (void) engine.removeMidiNote(track.midiId, clip.id, id);
        (void) engine.endMidiEdit();
        selection_.clear();
        studio_.markDirty();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("%d %s", static_cast<int>(clip.notes.size()), L("notes", "notes"));
}

std::optional<double> ClipEditorView::noteField(const char* id, const int field, const std::uint64_t note, const double current,
                                                const float speed, const double minimum, const double maximum, const char* format,
                                                const float width)
{
    auto value = editField_ == field && editNote_ == note ? editBuffer_ : current;
    ImGui::SetNextItemWidth(width);
    ImGui::DragScalar(id, ImGuiDataType_Double, &value, speed, &minimum, &maximum, format);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        editField_ = -1;
        return std::clamp(value, minimum, maximum);
    }
    if (ImGui::IsItemActive()) {
        editField_ = field;
        editNote_ = note;
        editBuffer_ = value;
    } else if (editField_ == field && editNote_ == note) {
        editField_ = -1;
    }
    return std::nullopt;
}

// Under the toolbar, its row always there (the roll does not move when a
// note is picked): one note's values, typed or dragged; several, edited
// together, each change one step of the history.
void ClipEditorView::drawNoteBar(const TrackRef& track, const MidiClip& clip)
{
    const auto& p = theme::palette();
    auto& engine = studio_.engine();
    std::vector<MidiNote> picked;
    for (const auto& note : clip.notes)
        if (selection_.contains(note.id))
            picked.push_back(note);
    std::sort(picked.begin(), picked.end(), [](const MidiNote& a, const MidiNote& b) {
        return a.startBeats < b.startBeats || (a.startBeats == b.startBeats && a.noteNumber < b.noteNumber);
    });
    ImGui::AlignTextToFramePadding();
    if (picked.empty()) {
        ImGui::TextDisabled("%s", L("Notes : choisissez-en (clic, cadre, Ctrl+A) pour lire et modifier leurs valeurs, plusieurs à la fois.",
                                    "Notes: pick some (click, frame, Ctrl+A) to read and edit their values, several at once."));
        return;
    }
    // Each picked note changed by `change` (it, its rank in time), as one
    // step of the history.
    const auto apply = [&](auto&& change) {
        (void) engine.beginMidiEdit(track.midiId, clip.id);
        for (std::size_t index = 0; index < picked.size(); ++index) {
            auto note = picked[index];
            change(note, index);
            (void) engine.updateMidiNote(track.midiId, clip.id, note.id, std::clamp(note.noteNumber, 0, 127), startIn(clip, note.startBeats),
                                         std::max(1.0 / 64.0, note.durationBeats), std::clamp(note.velocity, 1.0f / 127.0f, 1.0f));
        }
        (void) engine.endMidiEdit();
        studio_.markDirty();
    };
    if (picked.size() == 1) {
        const auto note = picked.front();
        ImGui::TextColored(theme::vec(p.textDim), "%s", L("Note", "Note"));
        ImGui::SameLine();
        if (const auto key = noteField("##noteKey", 0, note.id, note.noteNumber, 0.15f, 0.0, 127.0, "%.0f", dp(54.0f)))
            apply([&](MidiNote& edited, std::size_t) { edited.noteNumber = static_cast<int>(std::lround(*key)); });
        ui::tooltip(L("Sa hauteur (numéro MIDI) : glisser, ou Ctrl+clic pour la taper", "Its pitch (MIDI number): drag, or Ctrl+click to type it"));
        ImGui::SameLine(0.0f, dp(4.0f));
        ImGui::TextDisabled("%s", noteName(editField_ == 0 && editNote_ == note.id ? static_cast<int>(std::lround(editBuffer_)) : note.noteNumber).c_str());
        ImGui::SameLine(0.0f, dp(12.0f));
        ImGui::TextColored(theme::vec(p.textDim), "%s", L("Début", "Start"));
        ImGui::SameLine();
        if (const auto start = noteField("##noteStart", 1, note.id, note.startBeats, 0.01f, 0.0, 65'536.0, L("%.3f temps", "%.3f beats"), dp(100.0f)))
            apply([&](MidiNote& edited, std::size_t) { edited.startBeats = *start; });
        ImGui::SameLine(0.0f, dp(12.0f));
        ImGui::TextColored(theme::vec(p.textDim), "%s", L("Durée", "Length"));
        ImGui::SameLine();
        if (const auto length = noteField("##noteLength", 2, note.id, note.durationBeats, 0.01f, 1.0 / 64.0, 4'096.0,
                                          L("%.3f temps", "%.3f beats"), dp(100.0f)))
            apply([&](MidiNote& edited, std::size_t) { edited.durationBeats = *length; });
        ImGui::SameLine(0.0f, dp(12.0f));
        ImGui::TextColored(theme::vec(p.textDim), "%s", L("Vélocité", "Velocity"));
        ImGui::SameLine();
        if (const auto velocity = noteField("##noteVelocity", 3, note.id, std::round(note.velocity * 127.0f), 0.5f, 1.0, 127.0, "%.0f", dp(60.0f)))
            apply([&](MidiNote& edited, std::size_t) { edited.velocity = static_cast<float>(*velocity / 127.0); });
        ui::tooltip(L("De 1 à 127 : glisser, ou Ctrl+clic pour la taper", "From 1 to 127: drag, or Ctrl+click to type it"));
        return;
    }

    // Several: Bitwig's multi-edit.
    ImGui::TextColored(theme::vec(p.textDim), "%d %s", static_cast<int>(picked.size()), L("notes", "notes"));
    auto lowest = 127;
    auto highest = 0;
    auto meanVelocity = 0.0f;
    for (const auto& note : picked) {
        lowest = std::min(lowest, note.noteNumber);
        highest = std::max(highest, note.noteNumber);
        meanVelocity += note.velocity;
    }
    meanVelocity /= static_cast<float>(picked.size());
    ImGui::SameLine();
    ImGui::TextDisabled("%s-%s", noteName(lowest).c_str(), noteName(highest).c_str());
    ImGui::SameLine(0.0f, dp(10.0f));
    // Moved together, applied when let go.
    ImGui::SetNextItemWidth(dp(78.0f));
    ImGui::DragInt("##pitchShift", &pitchShift_, 0.1f, -48, 48, L("hauteur %+d", "pitch %+d"));
    ui::tooltip(L("Transpose toutes les notes (demi-tons) ; appliqué en lâchant", "Transposes every note (semitones); applied when let go"));
    if (ImGui::IsItemDeactivatedAfterEdit() && pitchShift_ != 0) {
        const auto shift = pitchShift_;
        apply([shift](MidiNote& note, std::size_t) { note.noteNumber += shift; });
        pitchShift_ = 0;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(dp(86.0f));
    ImGui::DragFloat("##startShift", &startShift_, 0.01f, -64.0f, 64.0f, L("début %+.2f", "start %+.2f"));
    ui::tooltip(L("Déplace toutes les notes (temps) ; appliqué en lâchant", "Moves every note (beats); applied when let go"));
    if (ImGui::IsItemDeactivatedAfterEdit() && std::abs(startShift_) > 1.0e-6f) {
        const auto shift = static_cast<double>(startShift_);
        apply([shift](MidiNote& note, std::size_t) { note.startBeats += shift; });
        startShift_ = 0.0f;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(dp(78.0f));
    ImGui::DragFloat("##lengthScale", &lengthScale_, 0.005f, 0.05f, 8.0f, L("durée x%.2f", "length x%.2f"));
    ui::tooltip(L("Allonge ou raccourcit toutes les notes ; appliqué en lâchant", "Lengthens or shortens every note; applied when let go"));
    if (ImGui::IsItemDeactivatedAfterEdit() && std::abs(lengthScale_ - 1.0f) > 1.0e-4f) {
        const auto scale = static_cast<double>(lengthScale_);
        apply([scale](MidiNote& note, std::size_t) { note.durationBeats *= scale; });
        lengthScale_ = 1.0f;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(dp(70.0f));
    ImGui::DragFloat("##velocityShift", &velocityShift_, 0.25f, -127.0f, 127.0f, L("vél. %+.0f", "vel. %+.0f"));
    ui::tooltip(L("Monte ou baisse toutes les vélocités ; appliqué en lâchant", "Raises or lowers every velocity; applied when let go"));
    if (ImGui::IsItemDeactivatedAfterEdit() && std::abs(velocityShift_) > 0.01f) {
        const auto shift = velocityShift_ / 127.0f;
        apply([shift](MidiNote& note, std::size_t) { note.velocity += shift; });
        velocityShift_ = 0.0f;
    }
    ImGui::SameLine(0.0f, dp(10.0f));
    // The velocities' spread around their middle.
    ImGui::SetNextItemWidth(dp(56.0f));
    ImGui::DragFloat("##velocityScale", &velocityScale_, 0.01f, 0.0f, 4.0f, "x%.2f");
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ImGui::SmallButton(L("Écart vél.", "Vel. spread"))) {
        const auto scale = velocityScale_;
        apply([=](MidiNote& note, std::size_t) { note.velocity = meanVelocity + (note.velocity - meanVelocity) * scale; });
    }
    ui::tooltip(L("Écarte (x>1) ou resserre (x<1) les vélocités autour de leur milieu", "Spreads (x>1) or narrows (x<1) the velocities around their middle"));
    ImGui::SameLine(0.0f, dp(8.0f));
    ImGui::SetNextItemWidth(dp(48.0f));
    ImGui::DragFloat("##velocityRandom", &velocityRandom_, 0.25f, 0.0f, 127.0f, "%.0f");
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ImGui::SmallButton(L("Hasard vél.", "Random vel."))) {
        auto& random = cydaw::base::Random::getSystemRandom();
        const auto amount = velocityRandom_ / 127.0f;
        apply([&random, amount](MidiNote& note, std::size_t) { note.velocity += (random.nextFloat() * 2.0f - 1.0f) * amount; });
    }
    ui::tooltip(L("Ajoute à chaque vélocité un écart au hasard (sur 127)", "Adds a random offset to each velocity (out of 127)"));
    ImGui::SameLine(0.0f, dp(8.0f));
    ImGui::SetNextItemWidth(dp(56.0f));
    ImGui::DragFloat("##timingRandom", &timingRandom_, 0.25f, 0.0f, 200.0f, "%.0f ms");
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ImGui::SmallButton(L("Hasard temps", "Random time"))) {
        auto& random = cydaw::base::Random::getSystemRandom();
        const auto beats = timingRandom_ / 1'000.0 / beatSeconds(engine, clip);
        apply([&random, beats](MidiNote& note, std::size_t) { note.startBeats += (random.nextDouble() * 2.0 - 1.0) * beats; });
    }
    ui::tooltip(L("Décale chaque note d'un écart au hasard (millisecondes)", "Moves each note by a random offset (milliseconds)"));
    ImGui::SameLine(0.0f, dp(8.0f));
    ImGui::SetNextItemWidth(dp(48.0f));
    ImGui::DragFloat("##velocityTilt", &velocityTilt_, 0.25f, -127.0f, 127.0f, "%+.0f");
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ImGui::SmallButton(L("Rampe", "Ramp"))) {
        const auto first = picked.front().startBeats;
        const auto span = std::max(1.0e-9, picked.back().startBeats - first);
        const auto tilt = velocityTilt_ / 127.0f;
        apply([=](MidiNote& note, std::size_t) {
            note.velocity += tilt * static_cast<float>((note.startBeats - first) / span * 2.0 - 1.0);
        });
    }
    ui::tooltip(L("Incline les vélocités : le début baisse, la fin monte (crescendo), ou l'inverse",
                  "Tilts the velocities: the start goes down, the end up (crescendo), or the other way"));
    ImGui::SameLine(0.0f, dp(8.0f));
    if (ImGui::SmallButton(L("Inverser", "Flip")))
        apply([=](MidiNote& note, std::size_t) { note.velocity = 2.0f * meanVelocity - note.velocity; });
    ui::tooltip(L("Les fortes deviennent douces, autour de leur milieu", "Loud ones become soft, around their middle"));
    ImGui::SameLine(0.0f, dp(4.0f));
    if (ImGui::SmallButton("Legato")) {
        // Each note held to the next one's start (chords: to the next
        // start after theirs).
        apply([&picked](MidiNote& note, std::size_t) {
            for (const auto& other : picked)
                if (other.startBeats > note.startBeats + 1.0e-6) {
                    note.durationBeats = other.startBeats - note.startBeats;
                    return;
                }
        });
    }
    ui::tooltip(L("Chaque note tenue jusqu'au début de la suivante", "Each note held until the next one starts"));
}

void ClipEditorView::drawMidi(const TrackRef& track, const MidiClip& clip)
{
    const auto& p = theme::palette();
    auto& engine = studio_.engine();
    auto& io = ImGui::GetIO();
    if (shownClip_ != clip.id) {
        shownClip_ = clip.id;
        selection_.clear();
        scrollBeats_ = -0.25;
        scrollY_ = -1.0f;
        lanes_.forget();
        (void) engine.setLiveMidiTrack(track.midiId);
    }
    gridOrigin_ = gridOrigin(clip);
    drawMidiToolbar(track, clip);
    // The values picked, in one row: the notes', or the points' of the
    // automation lane clicked last.
    if (!state_.midiClipLanes)
        lanes_.release();
    if (!lanes_.focused() || !lanes_.drawBar(track, clip, laneTimeline(track, clip)))
        drawNoteBar(track, clip);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, p.bg0);
    const auto open = ImGui::BeginChild("##roll", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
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
    // Wide enough for every white key's name.
    const auto keyboardWidth = dp(72.0f);
    // Over the bars, the band to grab (moves, zooms); between the keys and
    // the notes, the one for their height, as the eye goes from one to the
    // other.
    const auto navigatorHeight = dp(14.0f);
    // Under the band, the clip's bar (its loop, its start and stop), then
    // the times.
    const auto clipBarHeight = dp(24.0f);
    const auto rulerHeight = navigatorHeight + clipBarHeight + dp(18.0f);
    const auto rowsBandWidth = dp(16.0f);
    const auto keysRight = origin.x + keyboardWidth;
    // The lane under the notes as tall as dragged, else its usual height.
    const auto splitter = dp(6.0f);
    // Room for its picker (three rows) at the least; a curve's lane taller.
    const auto usualLane = laneExpression() != Expression::none ? std::max(dp(72.0f), std::min(dp(150.0f), size.y * 0.36f))
                                                                : std::max(dp(72.0f), std::min(dp(80.0f), size.y * 0.24f));
    const auto velocityHeight = state_.velocityLaneHeight > 0.0f
                                    ? std::clamp(dp(state_.velocityLaneHeight), dp(72.0f), std::max(dp(72.0f), size.y * 0.6f))
                                    : usualLane;
    // Under it, the clip's automation: as tall as its rows need or as
    // dragged, the notes keeping their room.
    const auto rowsShown = state_.midiClipLanes ? lanes_.rows(clip).size() : 0;
    const auto roomForLanes = std::max(0.0f, size.y - rulerHeight - velocityHeight - splitter * 2.0f - dp(80.0f));
    const auto lanesHeight = rowsShown == 0 ? 0.0f
                             : state_.midiClipLanesHeight > 0.0f
                                 ? std::clamp(dp(state_.midiClipLanesHeight), std::min(dp(28.0f), roomForLanes), roomForLanes)
                                 : std::min(dp(52.0f) * static_cast<float>(rowsShown), std::min(roomForLanes, std::max(dp(52.0f), size.y * 0.32f)));
    const auto lanesTop = origin.y + size.y - lanesHeight;
    const auto noteLaneBottom = lanesHeight > 0.0f ? lanesTop - splitter : lanesTop;
    gridMin_ = ImVec2(keysRight + rowsBandWidth, origin.y + rulerHeight);
    gridMax_ = ImVec2(origin.x + size.x, noteLaneBottom - velocityHeight - splitter);
    const ImVec2 laneMin(gridMin_.x, gridMax_.y + splitter);
    const ImVec2 laneMax(gridMax_.x, noteLaneBottom);
    const auto rowH = dp(rowHeight_);
    const auto colour = theme::fromArgb(clip.colour != 0 ? clip.colour : 0xff4fd3aeu);

    // First view: the notes in the middle, or C4.
    if (scrollY_ < 0.0f) {
        auto centre = 60;
        if (!clip.notes.empty()) {
            auto low = 127;
            auto high = 0;
            for (const auto& note : clip.notes) {
                low = std::min(low, note.noteNumber);
                high = std::max(high, note.noteNumber);
            }
            centre = (low + high) / 2;
        }
        scrollY_ = std::max(0.0f, (127 - centre) * rowH - (gridMax_.y - gridMin_.y) * 0.5f);
        const auto visibleBeats = (gridMax_.x - gridMin_.x) / (pixelsPerBeat_ * ImGui::GetStyle().FontScaleDpi);
        if (clip.lengthBeats > visibleBeats * 0.95)
            pixelsPerBeat_ = std::clamp(static_cast<float>((gridMax_.x - gridMin_.x) / ImGui::GetStyle().FontScaleDpi
                                                           / (clip.lengthBeats + 0.5)),
                                        1.0e-6f, 600.0f);
    }
    scrollY_ = std::clamp(scrollY_, 0.0f, std::max(0.0f, 128.0f * rowH - (gridMax_.y - gridMin_.y)));

    // The row under the pointer (over the notes or the keys), shown along
    // both; the selected notes' keys.
    std::optional<int> pointedNote;
    if (io.MousePos.y >= gridMin_.y && io.MousePos.y < gridMax_.y && io.MousePos.x >= origin.x && io.MousePos.x < gridMax_.x
        && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
        pointedNote = yToNote(io.MousePos.y);
    std::set<int> selectedPitches;
    for (const auto& note : clip.notes)
        if (selection_.contains(note.id))
            selectedPitches.insert(note.noteNumber);

    // Rows: the black keys' darker, a line and the name at each C.
    list->PushClipRect(gridMin_, gridMax_, true);
    for (auto note = 0; note < 128; ++note) {
        const auto y = noteToY(note);
        if (y + rowH < gridMin_.y || y > gridMax_.y)
            continue;
        list->AddRectFilled(ImVec2(gridMin_.x, y), ImVec2(gridMax_.x, y + rowH), isBlack(note) ? theme::mix(p.bg0, p.bg1, 0.1f)
                                                                                                : theme::mix(p.bg0, p.bg2, 0.75f));
        if (pointedNote && *pointedNote == note)
            list->AddRectFilled(ImVec2(gridMin_.x, y), ImVec2(gridMax_.x, y + rowH), theme::alpha(p.accent, 0.12f));
        if (note % 12 == 0)
            list->AddLine(ImVec2(gridMin_.x, y + rowH), ImVec2(gridMax_.x, y + rowH), p.lineStrong, dp(1.5f));
        else if (note % 12 == 5)
            list->AddLine(ImVec2(gridMin_.x, y + rowH), ImVec2(gridMax_.x, y + rowH), p.grid);
    }
    // Columns.
    const auto ppb = pixelsPerBeat_ * ImGui::GetStyle().FontScaleDpi;
    drawBeats(list, gridMin_, gridMax_);
    // Each C's name at the grid's left edge, where the notes are.
    if (rowH >= dp(7.0f)) {
        ImGui::PushFont(theme::boldFont(), ui::currentFontBase() * 0.68f);
        for (auto note = 0; note < 128; note += 12) {
            const auto y = noteToY(note);
            if (y + rowH < gridMin_.y || y > gridMax_.y)
                continue;
            list->AddText(ImVec2(gridMin_.x + dp(4.0f), y + (rowH - ImGui::GetFontSize()) * 0.5f), theme::alpha(p.textDim, 0.7f),
                          noteName(note).c_str());
        }
        ImGui::PopFont();
    }
    // Outside the clip, shaded; the loop, marked.
    const auto bounds = shownBounds(clip);
    const auto clipEnd = beatToX(bounds.length);
    list->AddRectFilled(ImVec2(clipEnd, gridMin_.y), gridMax_, IM_COL32(0, 0, 0, 90));
    list->AddRectFilled(gridMin_, ImVec2(beatToX(0.0), gridMax_.y), IM_COL32(0, 0, 0, 90));
    list->AddLine(ImVec2(clipEnd, gridMin_.y), ImVec2(clipEnd, gridMax_.y), theme::alpha(colour, 0.9f), dp(1.5f));
    {
        // What it plays: before its start and after its stop dimmed, its
        // loop tinted.
        if (bounds.playStart > 0.0)
            list->AddRectFilled(ImVec2(beatToX(0.0), gridMin_.y), ImVec2(beatToX(bounds.playStart), gridMax_.y), IM_COL32(0, 0, 0, 55));
        if (bounds.playEnd < bounds.length)
            list->AddRectFilled(ImVec2(beatToX(bounds.playEnd), gridMin_.y), ImVec2(beatToX(bounds.length), gridMax_.y), IM_COL32(0, 0, 0, 55));
        if (bounds.looping)
            list->AddRectFilled(ImVec2(beatToX(bounds.loopStart), gridMin_.y), ImVec2(beatToX(bounds.loopEnd), gridMax_.y),
                                theme::alpha(p.accent, 0.045f));
    }

    // Input over the grid.
    if (clip.launcherScene < 0) {
        clip_reference::draw(studio_, state_, track, waveforms_, host_, *list, gridMin_, gridMax_,
                             [&](const double seconds) { return beatToX(engine.beatAtTime(seconds) - clip.startBeats); },
                             [&](const int note) { return noteToY(note) + rowH * .24f; }, rowH);
    }
    ImGui::SetCursorScreenPos(gridMin_);
    ImGui::InvisibleButton("##grid", ImVec2(std::max(1.0f, gridMax_.x - gridMin_.x), std::max(1.0f, gridMax_.y - gridMin_.y)),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const auto hovered = ImGui::IsItemHovered();
    const auto mouse = io.MousePos;
    const auto mouseBeat = xToBeat(mouse.x);
    const auto mouseNote = yToNote(mouse.y);
    gridHovered_ = hovered;
    mouseBeat_ = mouseBeat;
    const MidiNote* under = nullptr;
    auto onEdge = false;
    for (const auto& note : clip.notes) {
        const auto x0 = beatToX(note.startBeats);
        const auto x1 = std::max(x0 + 3.0f, beatToX(note.startBeats + note.durationBeats));
        const auto y0 = noteToY(note.noteNumber);
        if (mouse.x >= x0 && mouse.x < x1 && mouse.y >= y0 && mouse.y < y0 + rowH) {
            under = &note;
            onEdge = x1 - mouse.x < std::min(dp(7.0f), (x1 - x0) * 0.35f);
        }
    }

    const auto beginEdit = [&] { (void) engine.beginMidiEdit(track.midiId, clip.id); };
    const auto endEdit = [&] {
        (void) engine.endMidiEdit();
        studio_.markDirty();
    };

    // ---- Expressions: the curves on the notes ----
    // A pitch curve is drawn over its note, a semitone a row; a gain curve
    // in the lane below, -48..+12 dB.
    using Curve = app::AudioTrackController::NoteCurve;
    const auto curveKindOf = [](const Expression kind) {
        return kind == Expression::pitch    ? Curve::pitch
               : kind == Expression::timbre ? Curve::timbre
               : kind == Expression::pressure ? Curve::pressure
               : kind == Expression::pan    ? Curve::pan
                                            : Curve::gain;
    };
    const auto curveOf = [&curveKindOf](const MidiNote& note, const Expression kind) -> const std::vector<NotePoint>& {
        return app::AudioTrackController::noteCurveOf(note, curveKindOf(kind));
    };
    // A note without a curve of that kind: its rest (the timbre's middle).
    const auto restOf = [](const Expression kind) { return kind == Expression::timbre ? 0.5f : 0.0f; };
    const auto curveValue = [&](const MidiNote& note, const Expression kind, const float position) {
        const auto& points = curveOf(note, kind);
        return points.empty() ? restOf(kind) : curveAt(points, position);
    };
    const auto laneSpan = std::max(1.0f, laneMax.y - laneMin.y - dp(8.0f));
    const auto valueToY = [&](const MidiNote& note, const Expression kind, const float value) {
        if (kind == Expression::pitch)
            return noteToY(note.noteNumber) + rowH * 0.5f - value * rowH;
        const auto [low, high] = app::AudioTrackController::noteCurveRange(curveKindOf(kind));
        return laneMax.y - dp(3.0f) - (value - low) / (high - low) * laneSpan;
    };
    const auto yToValue = [&](const MidiNote& note, const Expression kind, const float y) {
        if (kind == Expression::pitch) {
            // On whole semitones, as Bitwig does (a glide lands on a key);
            // Shift: free; Ctrl: by twentieths.
            auto value = (noteToY(note.noteNumber) + rowH * 0.5f - y) / rowH;
            value = io.KeyShift ? value : io.KeyCtrl ? std::round(value * 20.0f) / 20.0f : std::round(value);
            return std::clamp(value, -24.0f, 24.0f);
        }
        const auto [low, high] = app::AudioTrackController::noteCurveRange(curveKindOf(kind));
        auto value = low + (laneMax.y - dp(3.0f) - y) / laneSpan * (high - low);
        if (kind == Expression::gain)
            value = io.KeyCtrl ? std::round(value / 3.0f) * 3.0f : io.KeyShift ? value : std::round(value * 2.0f) / 2.0f;
        else
            // By hundredths (Ctrl: tenths; Shift: free).
            value = io.KeyCtrl ? std::round(value * 10.0f) / 10.0f : io.KeyShift ? value : std::round(value * 100.0f) / 100.0f;
        return std::clamp(value, low, high);
    };
    const auto setCurve = [&](const MidiNote& note, const Expression kind, std::vector<NotePoint> points) {
        (void) engine.setMidiNoteCurve(track.midiId, clip.id, note.id, curveKindOf(kind), std::move(points));
    };
    const auto noteById = [&](const std::uint64_t id) -> const MidiNote* {
        if (const auto* now = findMidiClip(engine, track.midiId, clip.id))
            for (const auto& note : now->notes)
                if (note.id == id)
                    return &note;
        return nullptr;
    };
    struct CurveHit {
        const MidiNote* note {};
        int point { -1 };
    };
    // The point under the pointer, else the curve: of the selection first.
    const auto hitCurve = [&](const Expression kind) {
        CurveHit hit;
        auto best = dp(7.0f);
        for (const auto& note : clip.notes) {
            const auto x0 = beatToX(note.startBeats);
            const auto x1 = beatToX(note.startBeats + note.durationBeats);
            if (x1 < gridMin_.x || x0 > gridMax_.x)
                continue;
            const auto& points = curveOf(note, kind);
            for (auto index = 0; index < static_cast<int>(points.size()); ++index) {
                const auto& point = points[static_cast<std::size_t>(index)];
                const ImVec2 at(x0 + point.position * (x1 - x0), valueToY(note, kind, point.value));
                const auto distance = std::hypot(at.x - mouse.x, at.y - mouse.y) - (selection_.contains(note.id) ? 1.5f : 0.0f);
                if (distance < best) {
                    best = distance;
                    hit = { &note, index };
                }
            }
        }
        if (hit.note != nullptr)
            return hit;
        best = kind == Expression::pitch ? std::max(rowH * 0.9f, dp(7.0f)) : dp(12.0f);
        for (const auto& note : clip.notes) {
            if (mouseBeat < note.startBeats || mouseBeat > note.startBeats + note.durationBeats)
                continue;
            const auto position = static_cast<float>((mouseBeat - note.startBeats) / std::max(1.0e-6, note.durationBeats));
            const auto distance = std::abs(mouse.y - valueToY(note, kind, curveValue(note, kind, position)))
                                  - (selection_.contains(note.id) ? dp(4.0f) : 0.0f);
            if (distance < best) {
                best = distance;
                hit = { &note, -1 };
            }
        }
        return hit;
    };
    // A click on a point takes it, on a curve adds one there; a double click
    // on a point removes it.
    const auto pressCurve = [&](const Expression kind, const CurveHit& hit) {
        auto points = curveOf(*hit.note, kind);
        if (io.KeyAlt && hit.point < 0) {
            const auto position = static_cast<float>(
                std::clamp((mouseBeat - hit.note->startBeats) / std::max(1.0e-6, hit.note->durationBeats), 0.0, 1.0));
            for (std::size_t index = 0; index + 1 < points.size(); ++index)
                if (points[index].position <= position && position <= points[index + 1].position) {
                    beginEdit();
                    curveNote_ = hit.note->id;
                    curveKind_ = kind;
                    bendSegment_ = static_cast<int>(index);
                    bendFrom_ = points[index].bend;
                    bendY_ = mouse.y;
                    drag_ = Drag::bend;
                    break;
                }
            return;
        }
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            if (hit.point >= 0 && hit.point < static_cast<int>(points.size())) {
                beginEdit();
                points.erase(points.begin() + hit.point);
                setCurve(*hit.note, kind, std::move(points));
                endEdit();
            }
            return;
        }
        beginEdit();
        auto index = hit.point;
        if (index < 0) {
            const auto position = static_cast<float>(
                std::clamp((mouseBeat - hit.note->startBeats) / std::max(1.0e-6, hit.note->durationBeats), 0.0, 1.0));
            // A first point keeps the note where it is elsewhere.
            if (points.empty()) {
                points.push_back({ 0.0f, restOf(kind) });
                points.push_back({ 1.0f, restOf(kind) });
            }
            const auto at = std::upper_bound(points.begin(), points.end(), position,
                                             [](const float value, const NotePoint& point) { return value < point.position; });
            index = static_cast<int>(at - points.begin());
            points.insert(at, { position, yToValue(*hit.note, kind, mouse.y) });
            setCurve(*hit.note, kind, std::move(points));
        }
        curveNote_ = hit.note->id;
        curvePoint_ = index;
        curveKind_ = kind;
        drag_ = Drag::curve;
        if (!selection_.contains(hit.note->id) && !io.KeyShift)
            selection_ = { hit.note->id };
    };
    const auto dragCurve = [&] {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            endEdit();
            drag_ = Drag::none;
            return;
        }
        const auto* note = noteById(curveNote_);
        if (note == nullptr) {
            endEdit();
            drag_ = Drag::none;
            return;
        }
        auto points = curveOf(*note, curveKind_);
        if (curvePoint_ < 0 || curvePoint_ >= static_cast<int>(points.size()))
            return;
        const auto index = static_cast<std::size_t>(curvePoint_);
        const auto low = index > 0 ? points[index - 1].position + 0.001f : 0.0f;
        const auto high = index + 1 < points.size() ? points[index + 1].position - 0.001f : 1.0f;
        const auto position = static_cast<float>((xToBeat(mouse.x) - note->startBeats) / std::max(1.0e-6, note->durationBeats));
        points[index].position = std::clamp(position, std::min(low, high), std::max(low, high));
        points[index].value = yToValue(*note, curveKind_, mouse.y);
        if (points != curveOf(*note, curveKind_))
            setCurve(*note, curveKind_, std::move(points));
    };
    // A way's first point dragged with Alt: up bulges it up, whichever way
    // it goes.
    const auto dragBend = [&] {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            endEdit();
            drag_ = Drag::none;
            return;
        }
        const auto* note = noteById(curveNote_);
        if (note == nullptr) {
            endEdit();
            drag_ = Drag::none;
            return;
        }
        auto points = curveOf(*note, curveKind_);
        if (bendSegment_ < 0 || bendSegment_ + 1 >= static_cast<int>(points.size()))
            return;
        const auto index = static_cast<std::size_t>(bendSegment_);
        const auto rising = points[index + 1].value >= points[index].value ? 1.0f : -1.0f;
        points[index].bend = std::clamp(bendFrom_ + (bendY_ - mouse.y) / dp(70.0f) * rising, -1.0f, 1.0f);
        if (points != curveOf(*note, curveKind_))
            setCurve(*note, curveKind_, std::move(points));
    };
    const auto drawCurve = [&](const MidiNote& note, const Expression kind, const ImU32 lineColour, const float thickness,
                               const bool withPoints) {
        const auto& points = curveOf(note, kind);
        const auto x0 = beatToX(note.startBeats);
        const auto x1 = std::max(x0 + 2.0f, beatToX(note.startBeats + note.durationBeats));
        std::vector<ImVec2> line;
        line.reserve(points.size() + 2);
        line.emplace_back(x0, valueToY(note, kind, points.empty() ? restOf(kind) : points.front().value));
        for (std::size_t index = 0; index < points.size(); ++index) {
            const auto& point = points[index];
            line.emplace_back(x0 + point.position * (x1 - x0), valueToY(note, kind, point.value));
            // A bent way: drawn through its curve, as it plays.
            if (index + 1 < points.size() && std::abs(point.bend) > 1.0e-4f) {
                const auto& next = points[index + 1];
                for (auto step = 1; step < 16; ++step) {
                    const auto u = static_cast<float>(step) / 16.0f;
                    const auto position = point.position + (next.position - point.position) * u;
                    line.emplace_back(x0 + position * (x1 - x0),
                                      valueToY(note, kind, point.value + (next.value - point.value) * NotePoint::bent(u, point.bend)));
                }
            }
        }
        line.emplace_back(x1, valueToY(note, kind, points.empty() ? restOf(kind) : points.back().value));
        list->AddPolyline(line.data(), static_cast<int>(line.size()), lineColour, thickness);
        if (withPoints && points.size() < 64)
            for (std::size_t index = 0; index < points.size(); ++index) {
                const auto active = drag_ == Drag::curve && curveNote_ == note.id && curvePoint_ == static_cast<int>(index);
                const ImVec2 at(x0 + points[index].position * (x1 - x0), valueToY(note, kind, points[index].value));
                list->AddCircleFilled(at, active ? dp(4.5f) : dp(3.0f), active ? p.accent : lineColour);
            }
    };
    // While a point or a way is dragged: what it is, by the pointer (the
    // pitch in semitones and the key it lands on, the gain in dB, the bend).
    const auto dragLabel = [&] {
        if (drag_ != Drag::curve && drag_ != Drag::bend)
            return;
        const auto* note = noteById(curveNote_);
        if (note == nullptr)
            return;
        const auto& points = curveOf(*note, curveKind_);
        char text[48];
        if (drag_ == Drag::bend) {
            if (bendSegment_ < 0 || bendSegment_ >= static_cast<int>(points.size()))
                return;
            std::snprintf(text, sizeof(text), "%s %+.0f %%", L("Courbe", "Bend"), points[static_cast<std::size_t>(bendSegment_)].bend * 100.0f);
        } else {
            if (curvePoint_ < 0 || curvePoint_ >= static_cast<int>(points.size()))
                return;
            const auto value = points[static_cast<std::size_t>(curvePoint_)].value;
            if (curveKind_ == Expression::gain)
                std::snprintf(text, sizeof(text), "%+.1f dB", value);
            else if (curveKind_ == Expression::timbre || curveKind_ == Expression::pressure)
                std::snprintf(text, sizeof(text), "%.0f %%", value * 100.0f);
            else if (curveKind_ == Expression::pan)
                std::snprintf(text, sizeof(text), "%s %.0f", value < -0.005f ? L("G", "L") : value > 0.005f ? L("D", "R") : "C",
                              std::abs(value) * 100.0f);
            else if (std::abs(value - std::round(value)) < 1.0e-3f)
                std::snprintf(text, sizeof(text), "%+d  \xc2\xb7  %s", static_cast<int>(std::lround(value)),
                              noteName(note->noteNumber + static_cast<int>(std::lround(value))).c_str());
            else
                std::snprintf(text, sizeof(text), "%+.2f", value);
        }
        ImGui::PushFont(theme::boldFont(), ui::currentFontBase() * 0.85f);
        const auto size = ImGui::CalcTextSize(text);
        const ImVec2 at(mouse.x + dp(14.0f), mouse.y - size.y - dp(6.0f));
        auto* front = ImGui::GetForegroundDrawList();
        front->AddRectFilled(ImVec2(at.x - dp(4.0f), at.y - dp(2.0f)), ImVec2(at.x + size.x + dp(4.0f), at.y + size.y + dp(2.0f)), p.bg4, dp(3.0f));
        front->AddText(at, p.text, text);
        ImGui::PopFont();
    };
    const auto curveMode = expression_ == Expression::pitch;
    CurveHit pitchHit;
    if (curveMode && hovered && drag_ == Drag::none)
        pitchHit = hitCurve(Expression::pitch);

    // The wheel scrolls during a gesture too: a selection rectangle reaches
    // the notes out of view, notes are carried up or down.
    const auto gesture = drag_ == Drag::box || drag_ == Drag::move || drag_ == Drag::resize;
    if ((hovered || (gesture && ImGui::IsItemActive())) && io.MouseWheel != 0.0f) {
        if (io.KeyCtrl) {
            const auto before = xToBeat(mouse.x);
            pixelsPerBeat_ = std::clamp(pixelsPerBeat_ * (io.MouseWheel > 0.0f ? 1.15f : 1.0f / 1.15f), 1.0e-6f, 600.0f);
            scrollBeats_ = before - static_cast<double>(mouse.x - gridMin_.x) / (pixelsPerBeat_ * ImGui::GetStyle().FontScaleDpi);
        } else if (io.KeyShift) {
            scrollBeats_ -= io.MouseWheel * 40.0 / ppb;
        } else if (io.KeyAlt) {
            const auto noteAtMouse = yToNote(mouse.y);
            rowHeight_ = std::clamp(rowHeight_ + io.MouseWheel, 1.0f, 30.0f);
            scrollY_ = (127 - noteAtMouse) * dp(rowHeight_) - (mouse.y - gridMin_.y);
        } else {
            scrollY_ -= io.MouseWheel * rowH * 3.0f;
        }
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f)) {
        scrollBeats_ -= io.MouseDelta.x / ppb;
        scrollY_ -= io.MouseDelta.y;
    }
    // A gesture held near an edge (or past it) scrolls the roll that way,
    // faster the further it goes.
    if (gesture && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const auto edge = dp(18.0f);
        const auto step = std::min(io.DeltaTime, 0.05f) * 60.0f;
        if (mouse.y < gridMin_.y + edge)
            scrollY_ -= (gridMin_.y + edge - mouse.y) * 0.35f * step;
        else if (mouse.y > gridMax_.y - edge)
            scrollY_ += (mouse.y - (gridMax_.y - edge)) * 0.35f * step;
        if (mouse.x < gridMin_.x + edge)
            scrollBeats_ -= (gridMin_.x + edge - mouse.x) * 0.35f * step / ppb;
        else if (mouse.x > gridMax_.x - edge)
            scrollBeats_ += (mouse.x - (gridMax_.x - edge)) * 0.35f * step / ppb;
        scrollY_ = std::clamp(scrollY_, 0.0f, std::max(0.0f, 128.0f * rowH - (gridMax_.y - gridMin_.y)));
    }
    if (!curveMode && drag_ == Drag::none && hovered && under != nullptr && onEdge)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (curveMode && drag_ == Drag::none && hovered && pitchHit.note != nullptr)
        ImGui::SetMouseCursor(pitchHit.point >= 0 ? ImGuiMouseCursor_ResizeAll : ImGuiMouseCursor_Hand);
    if (drag_ == Drag::resize)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

    if (hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)))
        velocityFocus_ = false;
    if (curveMode && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        state_.focused = Panel::editor;
        dragStart_ = mouse;
        dragStartBeat_ = mouseBeat;
        dragStartY_ = mouse.y - gridMin_.y + scrollY_;
        if (pitchHit.note != nullptr && !io.KeyCtrl) {
            pressCurve(Expression::pitch, pitchHit);
        } else if (under != nullptr && io.KeyCtrl) {
            if (selection_.contains(under->id))
                selection_.erase(under->id);
            else
                selection_.insert(under->id);
        } else {
            if (!io.KeyCtrl && !io.KeyShift)
                selection_.clear();
            drag_ = Drag::box;
        }
    } else if (curveMode) {
        // The notes stay put while their curves are drawn.
    } else if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        if (under != nullptr) {
            const auto removed = under->id;
            beginEdit();
            (void) engine.removeMidiNote(track.midiId, clip.id, removed);
            endEdit();
            selection_.erase(removed);
            under = nullptr;
        } else {
            const auto start = mouseBeat >= 0.0 ? std::max(0.0, gridStart(mouseBeat)) : startIn(clip, gridStart(mouseBeat));
            beginEdit();
            const auto id = engine.addMidiNote(track.midiId, clip.id, mouseNote, start, lastLength_, defaultVelocity_);
            endEdit();
            if (id != 0)
                selection_ = { id };
            playKey(mouseNote, true);
        }
    } else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        state_.focused = Panel::editor;
        dragStart_ = mouse;
        dragStartBeat_ = mouseBeat;
        dragStartNote_ = mouseNote;
        dragStartY_ = mouse.y - gridMin_.y + scrollY_;
        if (under != nullptr) {
            if (io.KeyCtrl) {
                if (selection_.contains(under->id))
                    selection_.erase(under->id);
                else
                    selection_.insert(under->id);
            } else if (!selection_.contains(under->id)) {
                selection_ = { under->id };
            }
            dragNote_ = under->id;
            drag_ = onEdge ? Drag::resize : Drag::move;
            origins_.clear();
            for (const auto& note : clip.notes)
                if (selection_.contains(note.id))
                    origins_[note.id] = note;
            beginEdit();
            playKey(under->noteNumber, true);
        } else {
            if (!io.KeyCtrl && !io.KeyShift)
                selection_.clear();
            drag_ = Drag::box;
        }
    }
    // In an expression mode the right button offers the shapes; else it
    // erases what it passes over.
    if (expression_ != Expression::none && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        shapeTarget_ = under != nullptr ? under->id : pitchHit.note != nullptr ? pitchHit.note->id : 0;
        openShapes_ = true;
    }
    if (drag_ == Drag::curve && curveKind_ == Expression::pitch)
        dragCurve();
    if (drag_ == Drag::bend && curveKind_ == Expression::pitch)
        dragBend();
    if (curveKind_ == Expression::pitch)
        dragLabel();
    if (curveMode && hovered && drag_ == Drag::none && pitchHit.note != nullptr)
        ui::tooltip(L("Clic : un point (sur un point : le prendre) · glisser : sa hauteur, au demi-ton (Maj : libre) · Alt+glisser "
                      "entre deux points : courber · double-clic : retirer · clic droit : glisser vers la note suivante, vibrato…",
                      "Click: a point (on a point: take it) · drag: its pitch, by semitones (Shift: free) · Alt+drag between two "
                      "points: bend · double click: remove · right click: glide to the next note, vibrato…"));
    if (expression_ == Expression::none && hovered && ImGui::IsMouseDown(ImGuiMouseButton_Right) && under != nullptr) {
        const auto removed = under->id;
        beginEdit();
        (void) engine.removeMidiNote(track.midiId, clip.id, removed);
        endEdit();
        selection_.erase(removed);
        under = nullptr;
    }

    if (drag_ == Drag::move || drag_ == Drag::resize) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const auto lead = origins_.find(dragNote_);
            if (lead != origins_.end() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
                if (drag_ == Drag::move) {
                    auto deltaBeats = snapBeat(lead->second.startBeats + (mouseBeat - dragStartBeat_)) - lead->second.startBeats;
                    auto deltaNote = mouseNote - dragStartNote_;
                    for (const auto& [id, origin] : origins_) {
                        if (clip.launcherScene >= 0)
                            deltaBeats = std::max(deltaBeats, -origin.startBeats);
                        deltaNote = std::clamp(deltaNote, -origin.noteNumber, 127 - origin.noteNumber);
                    }
                    for (const auto& [id, origin] : origins_)
                        (void) engine.updateMidiNote(track.midiId, clip.id, id, origin.noteNumber + deltaNote,
                                                     origin.startBeats + deltaBeats, origin.durationBeats, origin.velocity);
                    if (auditioning_ != lead->second.noteNumber + deltaNote)
                        playKey(lead->second.noteNumber + deltaNote, true);
                } else {
                    const auto minimum = gridBeats_ > 0.0 ? gridBeats_ * 0.5 : 0.03;
                    const auto end = snapBeat(lead->second.startBeats + lead->second.durationBeats + (mouseBeat - dragStartBeat_));
                    const auto delta = end - (lead->second.startBeats + lead->second.durationBeats);
                    for (const auto& [id, origin] : origins_) {
                        const auto duration = std::max(minimum, origin.durationBeats + delta);
                        (void) engine.updateMidiNote(track.midiId, clip.id, id, origin.noteNumber, origin.startBeats, duration,
                                                     origin.velocity);
                        if (id == dragNote_)
                            lastLength_ = duration;
                    }
                }
            }
        } else {
            if (drag_ == Drag::move) {
                const auto lead = origins_.find(dragNote_);
                if (lead != origins_.end())
                    lastLength_ = lead->second.durationBeats;
            }
            endEdit();
            drag_ = Drag::none;
            playKey(0, false);
        }
    }
    if (drag_ == Drag::box) {
        // Its start where it was in the roll, however far it has scrolled.
        dragStart_ = ImVec2(beatToX(dragStartBeat_), gridMin_.y + dragStartY_ - scrollY_);
        const ImVec2 a(std::min(dragStart_.x, mouse.x), std::min(dragStart_.y, mouse.y));
        const ImVec2 b(std::max(dragStart_.x, mouse.x), std::max(dragStart_.y, mouse.y));
        if (b.x - a.x > 3.0f || b.y - a.y > 3.0f) {
            if (!io.KeyCtrl && !io.KeyShift)
                selection_.clear();
            for (const auto& note : clip.notes) {
                const auto x0 = beatToX(note.startBeats);
                const auto x1 = beatToX(note.startBeats + note.durationBeats);
                const auto y0 = noteToY(note.noteNumber);
                if (x1 >= a.x && x0 <= b.x && y0 + rowH >= a.y && y0 <= b.y)
                    selection_.insert(note.id);
            }
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            drag_ = Drag::none;
    }

    // Notes (read again: this frame may have changed them).
    const auto* current = findMidiClip(engine, track.midiId, clip.id);
    const auto& notes = current != nullptr ? current->notes : clip.notes;
    const auto heard = [&bounds](const MidiNote& note) {
        const auto stop = note.startBeats + note.durationBeats;
        const auto firstEnd = bounds.looping ? std::min(bounds.playEnd, bounds.loopEnd) : bounds.playEnd;
        return (note.startBeats < firstEnd - 1.0e-9 && stop > bounds.playStart + 1.0e-9)
               || (bounds.looping && bounds.loopEnd < bounds.playEnd - 1.0e-9 && note.startBeats < bounds.loopEnd - 1.0e-9
                   && stop > bounds.loopStart + 1.0e-9);
    };
    for (const auto& note : notes) {
        const auto x0 = beatToX(note.startBeats);
        const auto x1 = std::max(x0 + 3.0f, beatToX(note.startBeats + note.durationBeats));
        const auto y0 = noteToY(note.noteNumber);
        if (x1 < gridMin_.x || x0 > gridMax_.x || y0 + rowH < gridMin_.y || y0 > gridMax_.y)
            continue;
        const auto selected = selection_.contains(note.id);
        auto fill = theme::mix(theme::mix(colour, p.bg0 | 0xff000000u, 0.55f), colour, 0.35f + 0.65f * note.velocity);
        if (curveMode)
            fill = theme::alpha(fill, 0.45f);
        // Hidden by the clip's edges, or past its loop: there, not heard.
        if (!heard(note))
            fill = theme::alpha(fill, 0.3f);
        list->AddRectFilled(ImVec2(x0 + 0.5f, y0 + 1.0f), ImVec2(x1 - 0.5f, y0 + rowH - 1.0f), selected ? theme::brighter(fill, 0.25f) : fill,
                            dp(2.0f));
        // The note's gain along it, a thin line in its body.
        if (!note.gain.empty() && rowH > dp(8.0f)) {
            std::vector<ImVec2> line;
            const auto gainY = [&](const float db) { return y0 + rowH - 2.0f - (db + 48.0f) / 60.0f * (rowH - 4.0f); };
            line.emplace_back(x0, gainY(note.gain.front().value));
            for (const auto& point : note.gain)
                line.emplace_back(x0 + point.position * (x1 - x0), gainY(point.value));
            line.emplace_back(x1, gainY(note.gain.back().value));
            list->AddPolyline(line.data(), static_cast<int>(line.size()), theme::alpha(p.bg0, 0.55f), 1.0f);
        }
        list->AddRect(ImVec2(x0 + 0.5f, y0 + 1.0f), ImVec2(x1 - 0.5f, y0 + rowH - 1.0f), selected ? p.text : theme::alpha(p.bg0, 0.6f),
                      dp(2.0f), selected ? 1.5f : 1.0f);
        if (rowH > dp(9.0f) && x1 - x0 > dp(22.0f)) {
            ImGui::PushFont(theme::boldFont(), std::min(ui::currentFontBase() * 0.74f, rowH * 0.82f / ImGui::GetStyle().FontScaleDpi));
            list->PushClipRect(ImVec2(x0, y0), ImVec2(x1 - dp(2.0f), y0 + rowH), true);
            list->AddText(ImVec2(x0 + dp(3.0f), y0 + (rowH - ImGui::GetFontSize()) * 0.5f), IM_COL32(12, 12, 14, 225),
                          noteName(note.noteNumber).c_str());
            list->PopClipRect();
            ImGui::PopFont();
        }
    }
    // Pitch curves: drawn in pitch mode over every note; elsewhere only
    // where a note has one.
    for (const auto& note : notes) {
        const auto x0 = beatToX(note.startBeats);
        const auto x1 = beatToX(note.startBeats + note.durationBeats);
        if (x1 < gridMin_.x || x0 > gridMax_.x || (!curveMode && note.pitch.empty()))
            continue;
        const auto selected = selection_.contains(note.id);
        const auto hot = pitchHit.note != nullptr && pitchHit.note->id == note.id;
        if (curveMode)
            drawCurve(note, Expression::pitch, selected || hot ? p.text : theme::brighter(colour, 0.35f),
                      selected || hot ? dp(2.0f) : dp(1.4f), true);
        else
            drawCurve(note, Expression::pitch, theme::alpha(p.text, 0.55f), dp(1.2f), false);
    }
    // Moving notes: the lead one's name beside the pointer.
    if (drag_ == Drag::move && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f))
        for (const auto& note : notes)
            if (note.id == dragNote_) {
                ImGui::PushFont(theme::boldFont(), ui::currentFontBase() * 0.9f);
                const auto name = noteName(note.noteNumber);
                const auto size = ImGui::CalcTextSize(name.c_str());
                const ImVec2 at(mouse.x + dp(14.0f), mouse.y - size.y - dp(6.0f));
                list->AddRectFilled(ImVec2(at.x - dp(4.0f), at.y - dp(2.0f)), ImVec2(at.x + size.x + dp(4.0f), at.y + size.y + dp(2.0f)),
                                    p.bg4, dp(3.0f));
                list->AddText(at, p.text, name.c_str());
                ImGui::PopFont();
            }
    // Box.
    if (drag_ == Drag::box) {
        const ImVec2 a(std::min(dragStart_.x, mouse.x), std::min(dragStart_.y, mouse.y));
        const ImVec2 b(std::max(dragStart_.x, mouse.x), std::max(dragStart_.y, mouse.y));
        list->AddRectFilled(a, b, theme::alpha(p.accent, 0.08f));
        list->AddRect(a, b, theme::alpha(p.accent, 0.7f));
    }
    // Playhead: where it plays, in its content.
    if (const auto playing = playingBeat(track, clip))
        list->AddLine(ImVec2(beatToX(*playing), gridMin_.y), ImVec2(beatToX(*playing), gridMax_.y), p.play, dp(1.0f));
    // Hover hint: the note under the pointer.
    if (hovered && drag_ == Drag::none)
        list->AddRectFilled(ImVec2(gridMin_.x, noteToY(mouseNote)), ImVec2(gridMin_.x + dp(3.0f), noteToY(mouseNote) + rowH), p.accent);
    list->PopClipRect();

    // The bands: time over the ruler, the rows' height beside them.
    {
        auto position = scrollBeats_;
        auto zoom = static_cast<double>(ppb);
        if (ui::timelineBand("##timeBand", ImVec2(gridMin_.x, origin.y), ImVec2(gridMax_.x, origin.y + navigatorHeight), position, zoom,
                             1.0e-6 * ImGui::GetStyle().FontScaleDpi, 600.0 * ImGui::GetStyle().FontScaleDpi, 1.0,
                             studio_.engine().beatsPerBar(), -1.0e6)) {
            // Double click: the whole clip.
            zoom = std::clamp((gridMax_.x - gridMin_.x) / (clip.lengthBeats + 0.5), 1.0e-6 * ImGui::GetStyle().FontScaleDpi,
                              600.0 * ImGui::GetStyle().FontScaleDpi);
            position = -0.25;
        }
        scrollBeats_ = position;
        pixelsPerBeat_ = static_cast<float>(zoom / ImGui::GetStyle().FontScaleDpi);
        if (ui::rowsBand("##rowsBand", ImVec2(keysRight, gridMin_.y), ImVec2(gridMin_.x, gridMax_.y), scrollY_, rowHeight_, 1.0f, 30.0f,
                         true)) {
            rowHeight_ = 13.0f;
            scrollY_ = -1.0f;
        }
        if (ui::bandCorner("##bandCorner", ImVec2(keysRight, origin.y), ImVec2(gridMin_.x, origin.y + navigatorHeight))) {
            // The whole clip, the rows at their size round its notes.
            pixelsPerBeat_ = std::clamp(static_cast<float>((gridMax_.x - gridMin_.x) / (clip.lengthBeats + 0.5) / ImGui::GetStyle().FontScaleDpi),
                                        1.0e-6f, 600.0f);
            scrollBeats_ = -0.25;
            rowHeight_ = 13.0f;
            scrollY_ = -1.0f;
        }
        list->AddRectFilled(ImVec2(keysRight, origin.y + navigatorHeight), ImVec2(gridMin_.x, gridMin_.y), p.bg1);
    }
    // The clip's bar.
    drawClipBar(track, clip, ImVec2(gridMin_.x, origin.y + navigatorHeight), ImVec2(gridMax_.x, origin.y + navigatorHeight + clipBarHeight));
    // Ruler.
    const auto rulerTop = origin.y + navigatorHeight + clipBarHeight;
    list->AddRectFilled(ImVec2(gridMin_.x, rulerTop), ImVec2(gridMax_.x, gridMin_.y), p.bg1);
    ImGui::PushFont(nullptr, ui::currentFontBase() * 0.78f);
    list->PushClipRect(ImVec2(gridMin_.x, rulerTop), ImVec2(gridMax_.x, gridMin_.y), true);
    auto labelStep = 1.0;
    while (labelStep * ppb < 34.0)
        labelStep *= 2.0;
    for (auto beat = std::floor((xToBeat(gridMin_.x) - gridOrigin_) / labelStep) * labelStep; gridOrigin_ + beat < xToBeat(gridMax_.x);
         beat += labelStep) {
        const auto x = beatToX(gridOrigin_ + beat);
        char text[24];
        // Before the clip too, as the audio editor counts them: -1, -2…
        // (dimmer).
        const auto barBeats = std::max(1.0, static_cast<double>(studio_.engine().beatsPerBar()));
        const auto bar = static_cast<std::int64_t>(std::floor(beat / barBeats + 1.0e-9));
        std::snprintf(text, sizeof(text), "%lld.%d", static_cast<long long>(bar >= 0 ? bar + 1 : bar),
                      static_cast<int>(beat - static_cast<double>(bar) * barBeats + 1.0e-9) + 1);
        list->AddLine(ImVec2(x, gridMin_.y - dp(5.0f)), ImVec2(x, gridMin_.y), p.textFaint);
        list->AddText(ImVec2(x + dp(2.0f), rulerTop + dp(2.0f)), beat < 0.0 ? p.textFaint : p.textDim, text);
    }
    list->PopClipRect();
    ImGui::PopFont();

    // Keyboard.
    list->PushClipRect(ImVec2(origin.x, gridMin_.y), ImVec2(keysRight, gridMax_.y), true);
    for (auto note = 0; note < 128; ++note) {
        const auto y = noteToY(note);
        if (y + rowH < gridMin_.y || y > gridMax_.y)
            continue;
        const auto black = isBlack(note);
        const auto pressed = auditioning_ == note;
        const auto pointed = pointedNote && *pointedNote == note;
        const auto picked = selectedPitches.contains(note);
        auto key = black ? IM_COL32(28, 30, 34, 255) : IM_COL32(220, 224, 230, 255);
        if (picked)
            key = theme::mix(key, p.accent, black ? 0.55f : 0.4f);
        if (pointed)
            key = theme::mix(key, p.accent, 0.7f);
        if (pressed)
            key = p.accent;
        list->AddRectFilled(ImVec2(origin.x, y), ImVec2(keysRight - (black ? dp(26.0f) : 1.0f), y + rowH - 1.0f), key, dp(2.0f),
                            ImDrawFlags_RoundCornersRight);
        // C's name always (bold); the other white keys' when there is room;
        // the pointed key's, black or white.
        const auto named = note % 12 == 0 || pointed || (!black && rowH >= dp(11.0f));
        if (named) {
            ImGui::PushFont(note % 12 == 0 || pointed ? theme::boldFont() : nullptr,
                            std::min(ui::currentFontBase() * 0.74f, std::max(rowH, dp(9.0f)) * 0.85f / ImGui::GetStyle().FontScaleDpi));
            const auto name = noteName(note);
            const auto width = ImGui::CalcTextSize(name.c_str()).x;
            const auto onBlack = black && !pointed && !pressed;
            list->AddText(ImVec2(keysRight - width - dp(5.0f), y + (rowH - ImGui::GetFontSize()) * 0.5f),
                          onBlack ? IM_COL32(230, 232, 236, 255)
                          : note % 12 == 0 || pointed ? IM_COL32(20, 22, 26, 255)
                                                      : IM_COL32(90, 96, 106, 255),
                          name.c_str());
            ImGui::PopFont();
        }
    }
    list->PopClipRect();
    ImGui::SetCursorScreenPos(ImVec2(origin.x, gridMin_.y));
    ImGui::InvisibleButton("##keys", ImVec2(keyboardWidth, std::max(1.0f, gridMax_.y - gridMin_.y)));
    if (ImGui::IsItemActive()) {
        const auto note = yToNote(io.MousePos.y);
        if (note != auditioning_)
            playKey(note, true);
    } else if (ImGui::IsItemDeactivated()) {
        playKey(0, false);
    }
    if (ImGui::IsItemHovered() && io.MouseWheel != 0.0f)
        scrollY_ -= io.MouseWheel * rowH * 3.0f;

    // The bar between the notes and the lane: dragged, the lane taller or
    // shorter (a double click: its usual height).
    {
        const ImVec2 barMin(origin.x, gridMax_.y);
        ImGui::SetCursorScreenPos(barMin);
        ImGui::InvisibleButton("##laneSplitter", ImVec2(std::max(1.0f, size.x), splitter));
        const auto hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
        if (hot)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        if (ImGui::IsItemActive() && io.MouseDelta.y != 0.0f)
            state_.velocityLaneHeight = std::max(20.0f, (velocityHeight - io.MouseDelta.y) / dp(1.0f));
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            state_.velocityLaneHeight = 0.0f;
        ui::tooltip(L("Glisser : agrandir ou réduire le couloir du bas · double-clic : sa taille de base",
                      "Drag: make the lane below taller or shorter · double click: its usual size"));
        const auto y = barMin.y + splitter * 0.5f;
        list->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + size.x, y), hot ? p.accent : p.line, hot ? dp(2.0f) : dp(1.0f));
        for (auto dot = -2; dot <= 2; ++dot)
            list->AddCircleFilled(ImVec2(gridMin_.x + (gridMax_.x - gridMin_.x) * 0.5f + static_cast<float>(dot) * dp(6.0f), y), dp(1.5f),
                                  hot ? p.accent : p.textFaint);
    }

    // The clip's automation, under the lane; the bar between them dragged as
    // the one above.
    if (lanesHeight > 0.0f) {
        ImGui::SetCursorScreenPos(ImVec2(origin.x, noteLaneBottom));
        ImGui::InvisibleButton("##automationSplitter", ImVec2(std::max(1.0f, size.x), splitter));
        const auto hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
        if (hot)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        if (ImGui::IsItemActive() && io.MouseDelta.y != 0.0f)
            state_.midiClipLanesHeight = std::max(20.0f, (lanesHeight - io.MouseDelta.y) / dp(1.0f));
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            state_.midiClipLanesHeight = 0.0f;
        ui::tooltip(L("Glisser : agrandir ou réduire l'automation du clip · double-clic : sa taille de base",
                      "Drag: make the clip's automation taller or shorter · double click: its usual size"));
        const auto y = noteLaneBottom + splitter * 0.5f;
        list->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + size.x, y), hot ? p.accent : p.line, hot ? dp(2.0f) : dp(1.0f));
        if (const auto* now = findMidiClip(engine, track.midiId, clip.id))
            lanes_.draw(track, *now, laneTimeline(track, *now), ImVec2(origin.x, lanesTop), ImVec2(gridMin_.x, lanesTop),
                        ImVec2(gridMax_.x, origin.y + size.y));
        // The wheel there: along, or zoomed (Ctrl), as over the notes.
        if (io.MouseWheel != 0.0f && ImGui::IsMouseHoveringRect(ImVec2(gridMin_.x, lanesTop), ImVec2(gridMax_.x, origin.y + size.y))
            && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
            const auto before = xToBeat(io.MousePos.x);
            if (io.KeyCtrl) {
                pixelsPerBeat_ = std::clamp(pixelsPerBeat_ * (io.MouseWheel > 0.0f ? 1.15f : 1.0f / 1.15f), 1.0e-6f, 600.0f);
                scrollBeats_ = before - static_cast<double>(io.MousePos.x - gridMin_.x) / (pixelsPerBeat_ * ImGui::GetStyle().FontScaleDpi);
            } else {
                scrollBeats_ -= io.MouseWheel * 40.0 / ppb;
            }
        }
        // A click elsewhere gives the keys back to the notes.
        if (lanes_.focused() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)
            && ImGui::IsMouseHoveringRect(ImVec2(origin.x, origin.y), ImVec2(gridMax_.x, noteLaneBottom))
            && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
            lanes_.release();
    }

    // The lane under the notes: what it shows picked on its left (as
    // Bitwig's expressions), a value a note or a curve along each.
    list->AddRectFilled(ImVec2(origin.x, laneMin.y), laneMax, p.bg1);
    drawLanePicker(ImVec2(origin.x, laneMin.y), ImVec2(keysRight, laneMax.y));
    if (const auto laneKind = laneExpression(); laneKind != Expression::none) {
        // Its scale, read beside it.
        const auto [low, high] = app::AudioTrackController::noteCurveRange(curveKindOf(laneKind));
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.68f);
        const auto mark = [&](const float value, const char* text, const bool strong) {
            const auto y = std::round(laneMax.y - dp(3.0f) - (value - low) / (high - low) * laneSpan);
            list->AddText(ImVec2(laneMin.x - dp(4.0f) - ImGui::CalcTextSize(text).x, y - ImGui::GetFontSize() * 0.5f), p.textFaint, text);
            list->AddLine(ImVec2(laneMin.x, y), ImVec2(laneMax.x, y), strong ? p.gridStrong : p.grid);
        };
        if (laneKind == Expression::gain)
            for (const auto db : { 12.0f, 0.0f, -12.0f, -24.0f, -36.0f }) {
                char text[16];
                std::snprintf(text, sizeof(text), "%+.0f", db);
                mark(db, text, db == 0.0f);
            }
        else if (laneKind == Expression::pan) {
            mark(1.0f, L("D", "R"), false);
            mark(0.0f, "C", true);
            mark(-1.0f, L("G", "L"), false);
        } else {
            mark(1.0f, "100", false);
            mark(0.5f, "50", true);
            mark(0.0f, "0", false);
        }
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(laneMin);
        ImGui::InvisibleButton("##curveLane", ImVec2(std::max(1.0f, laneMax.x - laneMin.x), std::max(1.0f, laneMax.y - laneMin.y)),
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        const auto laneHovered = ImGui::IsItemHovered();
        CurveHit laneHit;
        if (laneHovered && drag_ == Drag::none)
            laneHit = hitCurve(laneKind);
        if (laneHovered && laneHit.note != nullptr)
            ImGui::SetMouseCursor(laneHit.point >= 0 ? ImGuiMouseCursor_ResizeAll : ImGuiMouseCursor_Hand);
        if (laneHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && laneHit.note != nullptr) {
            state_.focused = Panel::editor;
            pressCurve(laneKind, laneHit);
        }
        if (laneHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            shapeTarget_ = laneHit.note != nullptr ? laneHit.note->id : 0;
            openShapes_ = true;
        }
        if (laneHovered && laneHit.note == nullptr && drag_ == Drag::none)
            ui::tooltip(L("Clic sur la ligne d'une note : un point ; glisser : sa valeur ; Alt+glisser entre deux points : courber ; "
                          "double-clic : l'ôter ; clic droit : formes.",
                          "Click a note's line: a point; drag: its value; Alt+drag between two points: bend; double click: remove it; "
                          "right click: shapes."));
        if (drag_ == Drag::curve && curveKind_ == laneKind)
            dragCurve();
        if (drag_ == Drag::bend && curveKind_ == laneKind)
            dragBend();
        if (curveKind_ == laneKind)
            dragLabel();
        const auto* now = findMidiClip(engine, track.midiId, clip.id);
        list->PushClipRect(laneMin, laneMax, true);
        for (const auto& note : now != nullptr ? now->notes : notes) {
            const auto x0 = beatToX(note.startBeats);
            const auto x1 = beatToX(note.startBeats + note.durationBeats);
            if (x1 < laneMin.x || x0 > laneMax.x)
                continue;
            const auto selected = selection_.contains(note.id);
            const auto hot = laneHit.note != nullptr && laneHit.note->id == note.id;
            drawCurve(note, laneKind,
                      selected || hot ? p.text : curveOf(note, laneKind).empty() ? theme::alpha(colour, 0.45f) : theme::brighter(colour, 0.3f),
                      selected || hot ? dp(2.0f) : dp(1.3f), true);
        }
        list->PopClipRect();
        ImGui::EndChild();
        drawMidiPopups(track, clip);
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
            handleMidiKeys(track, clip);
        return;
    }
    drawVelocityLane(track, clip, laneMin, laneMax, colour);

    ImGui::EndChild();
    drawMidiPopups(track, clip);
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
        handleMidiKeys(track, clip);
}

// ---- The lane's picker ----------------------------------------------------------------------

ClipEditorView::Expression ClipEditorView::laneExpression() const noexcept
{
    switch (laneKind_) {
    case LaneKind::gain: return Expression::gain;
    case LaneKind::timbre: return Expression::timbre;
    case LaneKind::pressure: return Expression::pressure;
    case LaneKind::pan: return Expression::pan;
    case LaneKind::velocity:
    case LaneKind::chance: break;
    }
    return Expression::none;
}

void ClipEditorView::drawLanePicker(const ImVec2 min, const ImVec2 max)
{
    const auto& p = theme::palette();
    // Two columns, three rows, as Bitwig's expressions.
    const struct {
        LaneKind kind;
        ui::Picture picture;
        const char* french;
        const char* english;
    } kinds[] = {
        { LaneKind::velocity, pictureVelocity, "Vélocité : la force de chaque note", "Velocity: each note's strength" },
        { LaneKind::chance, pictureChance, "Chance : la probabilité que chaque note joue à chaque passage",
          "Chance: how likely each note plays each time it comes" },
        { LaneKind::timbre, pictureTimbre, "Timbre : une courbe sur chaque note (MPE, CC 74 ; une source des modulateurs Expressions)",
          "Timbre: a curve on each note (MPE, CC 74; a source of the Expressions modulators)" },
        { LaneKind::pressure, picturePressure, "Pression : une courbe sur chaque note (la pression de son canal, l'aftertouch)",
          "Pressure: a curve on each note (its channel's pressure, the aftertouch)" },
        { LaneKind::gain, pictureGain, "Volume : une courbe sur chaque note (dB)", "Gain: a curve on each note (dB)" },
        { LaneKind::pan, picturePan, "Pan : une courbe sur chaque note, de gauche à droite", "Pan: a curve on each note, left to right" },
    };
    const auto gap = dp(3.0f);
    const auto width = std::min(dp(28.0f), (max.x - min.x - dp(8.0f) - gap) * 0.5f);
    const auto height = std::min(dp(19.0f), (max.y - min.y - dp(6.0f) - gap * 2.0f) / 3.0f);
    for (auto index = 0; index < 6; ++index) {
        const auto& item = kinds[index];
        const ImVec2 at(min.x + dp(4.0f) + static_cast<float>(index % 2) * (width + gap),
                        min.y + dp(4.0f) + static_cast<float>(index / 2) * (height + gap));
        ImGui::SetCursorScreenPos(at);
        auto on = laneKind_ == item.kind;
        ImGui::PushID(index);
        if (ui::pictureToggle("##laneKind", &on, p.accent, item.picture, L(item.french, item.english), width, height))
            laneKind_ = item.kind;
        ImGui::PopID();
    }
}

// ---- The clip's bar --------------------------------------------------------------------------

ClipEditorView::ClipBounds ClipEditorView::clipBounds(const MidiClip& clip)
{
    // As the engine reads them: an end of 0 is the clip's length, the loop
    // inside where it plays.
    ClipBounds bounds;
    bounds.length = std::max(0.25, clip.lengthBeats);
    bounds.looping = clip.looping;
    if (clip.launcherScene < 0) {
        bounds.playEnd = bounds.length;
        const auto held = clip.loopEndBeats > clip.loopStartBeats;
        bounds.loopStart = held ? clip.loopStartBeats : 0.0;
        bounds.loopEnd = held ? clip.loopEndBeats : bounds.length;
        return bounds;
    }
    bounds.playStart = std::clamp(clip.playStartBeats, 0.0, std::max(0.0, bounds.length - 0.03125));
    bounds.playEnd = std::clamp(clip.playEndBeats > bounds.playStart ? clip.playEndBeats : bounds.length, bounds.playStart + 0.03125,
                                bounds.length);
    bounds.loopStart = std::clamp(clip.loopStartBeats, bounds.playStart, std::max(bounds.playStart, bounds.playEnd - 0.03125));
    bounds.loopEnd = std::clamp(clip.loopEndBeats > bounds.loopStart ? clip.loopEndBeats : bounds.playEnd, bounds.loopStart + 0.03125,
                                bounds.playEnd);
    return bounds;
}

ClipEditorView::ClipBounds ClipEditorView::shownBounds(const MidiClip& clip) const
{
    return boundsDrag_ != BoundsDrag::none ? boundsDraft_ : clipBounds(clip);
}

void ClipEditorView::commitBounds(const TrackRef& track, const MidiClip& clip, const ClipBounds& bounds)
{
    // One step of the history.
    auto& engine = studio_.engine();
    (void) engine.beginMidiEdit(track.midiId, clip.id);
    (void) engine.setMidiClipTimelineBounds(track.midiId, clip.id, bounds.length, bounds.playStart, bounds.playEnd, bounds.loopStart,
                                            bounds.loopEnd, bounds.looping);
    (void) engine.endMidiEdit();
    studio_.markDirty();
    if (clip.launcherScene >= 0)
        return;
    // Its left edge moved: the content's beats count from it, the view stays
    // on the music.
    if (const auto* now = findMidiClip(engine, track.midiId, clip.id)) {
        auto looped = clip;
        app::clip_window::setLoop(looped, bounds.looping, bounds.loopStart, bounds.loopEnd);
        scrollBeats_ += app::clip_window::shiftFor(looped, now->startBeats - clip.startBeats);
    }
}

void ClipEditorView::drawClipBar(const TrackRef& track, const MidiClip& clip, const ImVec2 min, const ImVec2 max)
{
    const auto& p = theme::palette();
    auto* list = ImGui::GetWindowDrawList();
    const auto& io = ImGui::GetIO();
    const auto loopBottom = min.y + std::round((max.y - min.y) * 0.42f);
    const auto shown = shownBounds(clip);
    list->PushClipRect(min, max, true);
    list->AddRectFilled(min, max, p.bg1);
    // The loop, on top: a bracket over its part (dim when off).
    const auto loopA = beatToX(shown.loopStart);
    const auto loopB = beatToX(shown.loopEnd);
    const auto loopColour = shown.looping ? p.accent : theme::alpha(p.textFaint, 0.5f);
    list->AddRectFilled(ImVec2(loopA, min.y + dp(2.0f)), ImVec2(loopB, loopBottom - dp(1.0f)), theme::alpha(loopColour, shown.looping ? 0.9f : 0.35f));
    list->AddRectFilled(ImVec2(loopA, min.y + dp(1.0f)), ImVec2(loopA + dp(3.0f), loopBottom), loopColour);
    list->AddRectFilled(ImVec2(loopB - dp(3.0f), min.y + dp(1.0f)), ImVec2(loopB, loopBottom), loopColour);
    // Below: the clip, where it plays, its flags (the start pointing in,
    // the stop).
    const auto colour = theme::fromArgb(clip.colour != 0 ? clip.colour : 0xff4fd3aeu);
    // (An arrangement clip's content goes on past its edges.)
    const auto launched = clip.launcherScene >= 0;
    auto contentFrom = 0.0;
    auto contentTo = shown.length;
    if (!launched)
        for (const auto& note : clip.notes) {
            contentFrom = std::min(contentFrom, note.startBeats);
            contentTo = std::max(contentTo, note.startBeats + note.durationBeats);
        }
    list->AddRectFilled(ImVec2(beatToX(contentFrom), loopBottom + dp(3.0f)), ImVec2(beatToX(contentTo), max.y - dp(3.0f)), p.bg3);
    const auto startX = beatToX(shown.playStart);
    const auto stopX = beatToX(shown.playEnd);
    list->AddRectFilled(ImVec2(startX, loopBottom + dp(4.0f)), ImVec2(stopX, max.y - dp(4.0f)), theme::alpha(colour, 0.65f));
    const auto flag = dp(8.0f);
    const auto middle = (loopBottom + max.y) * 0.5f;
    list->AddTriangleFilled(ImVec2(startX, loopBottom + dp(1.0f)), ImVec2(startX, max.y - dp(1.0f)), ImVec2(startX + flag, middle), p.text);
    list->AddTriangleFilled(ImVec2(stopX, loopBottom + dp(1.0f)), ImVec2(stopX - flag, middle), ImVec2(stopX, max.y - dp(1.0f)), p.text);
    list->PopClipRect();

    ImGui::SetCursorScreenPos(min);
    ImGui::InvisibleButton("##clipBar", ImVec2(std::max(1.0f, max.x - min.x), std::max(1.0f, max.y - min.y)),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const auto mouse = io.MousePos;
    const auto at = xToBeat(mouse.x);
    const auto near = [&](const float x) { return std::abs(mouse.x - x) <= dp(7.0f); };
    const auto onLoop = mouse.y < loopBottom;
    const auto dragging = boundsDrag_ != BoundsDrag::none;
    if (ImGui::IsItemHovered() && !dragging) {
        const char* tip = nullptr;
        if (onLoop)
            tip = near(loopA)                                    ? L("Début de la boucle : glissez", "Loop start: drag")
                  : near(loopB)                                  ? L("Fin de la boucle : glissez", "Loop end: drag")
                  : at > shown.loopStart && at < shown.loopEnd ? L("La boucle : glissez pour la déplacer ; clic droit : son menu",
                                                                   "The loop: drag to move it; right click: its menu")
                                                               : L("La boucle (clic droit : son menu)", "The loop (right click: its menu)");
        else if (!launched)
            tip = near(startX)  ? L("Bord gauche du clip : glissez-le, la musique reste à sa place",
                                    "The clip's left edge: drag it, the music stays in its place")
                  : near(stopX) ? L("Bord droit du clip : glissez-le ; plus loin que la boucle, elle se répète",
                                    "The clip's right edge: drag it; further than the loop, it repeats")
                                : L("Ce que le clip fait entendre, entre ses deux bords. Le reste est caché, pas effacé ; la boucle est au-dessus.",
                                    "What the clip plays, between its two edges. The rest is hidden, not erased; the loop is above.");
        else
            tip = near(startX)  ? L("Début : où le clip commence à jouer. Glissez-le.", "Start: where the clip starts playing. Drag it.")
                  : near(stopX) ? L("Fin : où le clip s'arrête (sans boucle). Glissez-la, au-delà : le clip s'allonge.",
                                    "Stop: where the clip stops (without its loop). Drag it; further: the clip gets longer.")
                                : L("Début et fin du clip (drapeaux) ; la boucle au-dessus. Clic droit : le menu.",
                                    "The clip's start and stop (flags); its loop above. Right click: the menu.");
        ui::tooltip(tip);
        if ((onLoop && (near(loopA) || near(loopB))) || (!onLoop && (near(startX) || near(stopX))))
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        else if (onLoop && at > shown.loopStart && at < shown.loopEnd)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    if (ImGui::IsItemActivated() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        boundsGrab_ = at;
        boundsDraft_ = clipBounds(clip);
        boundsOrigin_ = boundsDraft_.loopStart;
        boundsSpan_ = boundsDraft_.loopEnd - boundsDraft_.loopStart;
        if (onLoop && near(loopA) && !(near(loopB) && mouse.x > loopA + dp(3.0f)))
            boundsDrag_ = BoundsDrag::loopStart;
        else if (onLoop && near(loopB))
            boundsDrag_ = BoundsDrag::loopEnd;
        else if (onLoop && at > boundsDraft_.loopStart && at < boundsDraft_.loopEnd)
            boundsDrag_ = BoundsDrag::loopMove;
        else if (!onLoop && near(startX) && !(near(stopX) && mouse.x > startX + flag * 0.5f))
            boundsDrag_ = BoundsDrag::playStart;
        else if (!onLoop && near(stopX))
            boundsDrag_ = BoundsDrag::playEnd;
    }
    if (ImGui::IsItemActive() && boundsDrag_ != BoundsDrag::none) {
        // On the grid (Alt: free), never before the clip's own start; the
        // loop inside where it plays, as the engine keeps it.
        auto d = clipBounds(clip);
        const auto value = startIn(clip, snapBeat(at));
        const auto least = 0.03125;
        const auto shortest = app::clip_window::shortestMidi;
        switch (boundsDrag_) {
        case BoundsDrag::playStart:
            if (!launched) {
                // (Not before the song's start.)
                d.playStart = std::clamp(value, -clip.startBeats, std::max(-clip.startBeats, d.playEnd - shortest));
                break;
            }
            d.playStart = std::min(value, d.playEnd - least);
            d.loopStart = std::max(d.loopStart, d.playStart);
            if (d.loopEnd <= d.loopStart + least)
                d.loopEnd = d.playEnd;
            break;
        case BoundsDrag::playEnd:
            if (!launched) {
                d.playEnd = d.length = std::max(value, shortest);
                break;
            }
            d.playEnd = std::max(value, d.playStart + least);
            d.length = std::max(d.length, d.playEnd);
            d.loopEnd = std::min(d.loopEnd, d.playEnd);
            if (d.loopStart >= d.loopEnd - least)
                d.loopStart = d.playStart;
            break;
        case BoundsDrag::loopStart:
            d.loopStart = std::min(value, d.loopEnd - least);
            if (launched)
                d.playStart = std::min(d.playStart, d.loopStart);
            break;
        case BoundsDrag::loopEnd:
            d.loopEnd = std::max(value, d.loopStart + least);
            if (!launched)
                break;
            d.playEnd = std::max(d.playEnd, d.loopEnd);
            d.length = std::max(d.length, d.playEnd);
            break;
        case BoundsDrag::loopMove: {
            const auto start = startIn(clip, snapBeat(boundsOrigin_ + (at - boundsGrab_)));
            d.loopStart = start;
            d.loopEnd = start + boundsSpan_;
            if (!launched)
                break;
            d.playStart = std::min(d.playStart, d.loopStart);
            d.playEnd = std::max(d.playEnd, d.loopEnd);
            d.length = std::max(d.length, d.playEnd);
            break;
        }
        case BoundsDrag::none: break;
        }
        boundsDraft_ = d;
        // Where it is now, by the pointer.
        const auto beatsPerBar = std::max(1.0, static_cast<double>(studio_.engine().beatsPerBar()));
        const auto edge = boundsDrag_ == BoundsDrag::playStart ? d.playStart
                          : boundsDrag_ == BoundsDrag::playEnd ? d.playEnd
                          : boundsDrag_ == BoundsDrag::loopEnd ? d.loopEnd
                                                               : d.loopStart;
        char text[48];
        std::snprintf(text, sizeof(text), "%s  (%.2f)",
                      clip_lanes::barsBeats(edge - gridOrigin_, static_cast<int>(std::lround(beatsPerBar)), true).toRawUTF8(), edge);
        ImGui::SetTooltip("%s", text);
    }
    if (ImGui::IsItemDeactivated() && boundsDrag_ != BoundsDrag::none) {
        const auto draft = boundsDraft_;
        boundsDrag_ = BoundsDrag::none;
        commitBounds(track, clip, draft);
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
        ImGui::OpenPopup("##clipBarMenu");
    if (ImGui::BeginPopup("##clipBarMenu")) {
        auto now = clipBounds(clip);
        // The picked notes' span, on the grid.
        auto first = 1.0e18;
        auto last = -1.0e18;
        for (const auto& note : clip.notes)
            if (selection_.contains(note.id)) {
                first = std::min(first, note.startBeats);
                last = std::max(last, note.startBeats + note.durationBeats);
            }
        const auto picked = last > first;
        const auto grid = gridBeats_ > 0.0 ? gridBeats_ : 0.25;
        if (picked) {
            first = gridOrigin_ + std::floor((first - gridOrigin_) / grid + 1.0e-9) * grid;
            last = gridOrigin_ + std::ceil((last - gridOrigin_) / grid - 1.0e-9) * grid;
        }
        if (ImGui::MenuItem(L("Boucle", "Loop"), nullptr, now.looping)) {
            now.looping = !now.looping;
            commitBounds(track, clip, now);
        }
        if (ImGui::MenuItem(L("Boucle sur les notes choisies", "Loop the picked notes"), nullptr, false, picked)) {
            now.loopStart = startIn(clip, first);
            now.loopEnd = last;
            now.looping = true;
            if (launched) {
                now.playStart = std::min(now.playStart, now.loopStart);
                now.playEnd = std::max(now.playEnd, now.loopEnd);
                now.length = std::max(now.length, now.playEnd);
            }
            commitBounds(track, clip, now);
        }
        if (ImGui::MenuItem(L("Jouer les notes choisies seules", "Play the picked notes alone"), nullptr, false, picked)) {
            now.playStart = std::max(first, launched ? 0.0 : -clip.startBeats);
            now.playEnd = last;
            if (launched) {
                now.loopStart = now.playStart;
                now.loopEnd = now.playEnd;
                now.length = std::max(now.length, now.playEnd);
            }
            commitBounds(track, clip, now);
        }
        if (ImGui::MenuItem(L("Tout le clip joue", "The whole clip plays"))) {
            now.playStart = 0.0;
            now.playEnd = now.length;
            if (!launched) {
                // Out to all that its edges hide, by whole beats.
                now.playStart = std::max(std::floor(contentFrom + 1.0e-9), -clip.startBeats);
                now.playEnd = std::ceil(contentTo - 1.0e-9);
            } else if (!now.looping) {
                now.loopStart = 0.0;
                now.loopEnd = now.length;
            }
            commitBounds(track, clip, now);
        }
        if (ImGui::MenuItem(L("La boucle sur tout le clip", "The loop over the whole clip"))) {
            now.playStart = now.loopStart = 0.0;
            now.playEnd = now.loopEnd = now.length;
            commitBounds(track, clip, now);
        }
        ImGui::EndPopup();
    }
}

// ---- The velocity lane ----------------------------------------------------------------------

void ClipEditorView::report(const cydaw::base::Text& text)
{
    state_.status = text;
    state_.statusIsError = false;
    state_.statusTime = ImGui::GetTime();
}

void ClipEditorView::drawVelocityLane(const TrackRef& track, const MidiClip& clip, const ImVec2 laneMin, const ImVec2 laneMax,
                                      const ImU32 colour)
{
    const auto& p = theme::palette();
    auto& engine = studio_.engine();
    auto& io = ImGui::GetIO();
    auto* list = ImGui::GetWindowDrawList();
    const auto mouse = io.MousePos;
    // Each note's velocity, or its chance: full at the top, nothing at the
    // bottom.
    const auto chance = laneKind_ == LaneKind::chance;
    const auto top = laneMin.y + dp(8.0f);
    const auto bottom = laneMax.y - dp(2.0f);
    const auto span = std::max(1.0f, bottom - top);
    const auto yOf = [&](const float value) { return bottom - span * value; };
    const auto stalkX = [&](const MidiNote& note) { return beatToX(note.startBeats) + dp(1.5f); };
    const auto valueOf = [chance](const MidiNote& note) { return chance ? note.chance : note.velocity; };
    const auto least = chance ? 0.0f : 1.0f / 127.0f;
    // As read: 1..127, or a percent.
    const auto readable = [chance](const float value) { return static_cast<int>(std::lround(value * (chance ? 100.0f : 127.0f))); };
    const auto* current = findMidiClip(engine, track.midiId, clip.id);
    const auto notes = current != nullptr ? current->notes : clip.notes;

    // Its scale beside the lane.
    ImGui::PushFont(nullptr, ui::currentFontBase() * 0.68f);
    for (const auto part : { 1.0f, 0.75f, 0.5f, 0.25f }) {
        const auto y = std::round(yOf(part));
        list->AddLine(ImVec2(laneMin.x, y), ImVec2(laneMax.x, y), part == 0.5f ? p.gridStrong : p.grid);
        char text[8];
        std::snprintf(text, sizeof(text), "%d", static_cast<int>(std::lround(part * (chance ? 100.0f : 127.0f))));
        list->AddText(ImVec2(laneMin.x - dp(4.0f) - ImGui::CalcTextSize(text).x, y - ImGui::GetFontSize() * 0.5f), p.textFaint, text);
    }
    ImGui::PopFont();

    ImGui::SetCursorScreenPos(laneMin);
    ImGui::InvisibleButton("##velocity", ImVec2(std::max(1.0f, laneMax.x - laneMin.x), std::max(1.0f, laneMax.y - laneMin.y)),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const auto laneHovered = ImGui::IsItemHovered();
    // The point under the pointer: the stalk nearest it (of a chord's, the
    // head nearest the pointer, a picked one first).
    const MidiNote* hit = nullptr;
    if (laneHovered && velocityDrag_ == VelocityDrag::none) {
        auto best = 1.0e9f;
        for (const auto& note : notes) {
            const auto dx = std::abs(stalkX(note) - mouse.x);
            if (dx > dp(5.0f))
                continue;
            const auto score = dx + std::abs(yOf(valueOf(note)) - mouse.y) * 0.2f - (selection_.contains(note.id) ? 1.0f : 0.0f);
            if (score < best) {
                best = score;
                hit = &note;
            }
        }
    }
    const auto setValue = [&](const MidiNote& note, const float value) {
        if (chance)
            (void) engine.setMidiNoteChance(track.midiId, clip.id, note.id, std::clamp(value, 0.0f, 1.0f));
        else
            (void) engine.updateMidiNote(track.midiId, clip.id, note.id, note.noteNumber, note.startBeats, note.durationBeats,
                                         std::clamp(value, 1.0f / 127.0f, 1.0f));
    };
    // One step of the history, from the first change.
    const auto startChange = [&] {
        if (!velocityMoved_) {
            (void) engine.beginMidiEdit(track.midiId, clip.id);
            velocityMoved_ = true;
        }
    };
    const auto endChange = [&] {
        if (velocityMoved_) {
            (void) engine.endMidiEdit();
            studio_.markDirty();
        }
        velocityMoved_ = false;
        velocityDrag_ = VelocityDrag::none;
    };

    if (laneHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        state_.focused = Panel::editor;
        velocityFocus_ = true;
        velocityFrom_ = mouse;
        velocityLast_ = mouse;
        velocityFromBeat_ = xToBeat(mouse.x);
        velocityMoved_ = false;
        velocityDelta_ = 0.0f;
        velocityPressed_ = 0;
        if (io.KeyAlt) {
            velocityDrag_ = VelocityDrag::paint;
        } else if (hit != nullptr) {
            if (io.KeyCtrl) {
                if (selection_.contains(hit->id))
                    selection_.erase(hit->id);
                else
                    selection_.insert(hit->id);
            } else if (io.KeyShift) {
                selection_.insert(hit->id);
            } else if (!selection_.contains(hit->id)) {
                selection_ = { hit->id };
            }
            velocityPressed_ = hit->id;
            if (selection_.contains(hit->id)) {
                velocityDrag_ = VelocityDrag::move;
                velocityOrigins_.clear();
                for (const auto& note : notes)
                    if (selection_.contains(note.id))
                        velocityOrigins_[note.id] = note;
            }
        } else {
            if (!io.KeyCtrl && !io.KeyShift)
                selection_.clear();
            velocityBase_ = selection_;
            velocityDrag_ = VelocityDrag::frame;
        }
    }
    if (laneHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        state_.focused = Panel::editor;
        velocityFocus_ = true;
        if (hit != nullptr && !selection_.contains(hit->id))
            selection_ = { hit->id };
        ImGui::OpenPopup("##velocityMenu");
    }

    switch (velocityDrag_) {
    case VelocityDrag::move:
        // The picked go up or down together, each from where it was.
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            velocityDelta_ += -io.MouseDelta.y / span * (io.KeyShift ? 0.2f : 1.0f);
            if (velocityMoved_ || ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
                startChange();
                for (const auto& [id, origin] : velocityOrigins_)
                    setValue(origin, valueOf(origin) + velocityDelta_);
            }
        } else {
            // A click without a move on one of several picked: that one alone.
            if (!velocityMoved_ && !io.KeyCtrl && !io.KeyShift && velocityPressed_ != 0)
                selection_ = { velocityPressed_ };
            endChange();
        }
        break;
    case VelocityDrag::paint:
        // Alt: drawn over, each stalk the pointer passes takes its height
        // (only the picked ones when some are).
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const auto from = std::min(velocityLast_.x, mouse.x) - dp(3.0f);
            const auto to = std::max(velocityLast_.x, mouse.x) + dp(3.0f);
            for (const auto& note : notes) {
                const auto x = stalkX(note);
                if (x < from || x > to || (!selection_.empty() && !selection_.contains(note.id)))
                    continue;
                const auto along = std::abs(mouse.x - velocityLast_.x) > 0.5f
                                       ? std::clamp((x - velocityLast_.x) / (mouse.x - velocityLast_.x), 0.0f, 1.0f)
                                       : 1.0f;
                const auto value = std::clamp((bottom - (velocityLast_.y + (mouse.y - velocityLast_.y) * along)) / span, least, 1.0f);
                if (std::abs(value - valueOf(note)) > 1.0e-4f) {
                    startChange();
                    setValue(note, value);
                }
            }
            velocityLast_ = mouse;
        } else {
            endChange();
        }
        break;
    case VelocityDrag::frame: {
        // Its start where it was in time, however far the view has moved.
        const ImVec2 from(beatToX(velocityFromBeat_), velocityFrom_.y);
        const ImVec2 a(std::min(from.x, mouse.x), std::min(from.y, mouse.y));
        const ImVec2 b(std::max(from.x, mouse.x), std::max(from.y, mouse.y));
        if (b.x - a.x > 3.0f || b.y - a.y > 3.0f) {
            selection_ = velocityBase_;
            for (const auto& note : notes) {
                const auto x = stalkX(note);
                if (x >= a.x && x <= b.x && yOf(valueOf(note)) - dp(3.0f) <= b.y && bottom >= a.y)
                    selection_.insert(note.id);
            }
            list->AddRectFilled(a, b, theme::alpha(p.accent, 0.08f));
            list->AddRect(a, b, theme::alpha(p.accent, 0.7f));
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            velocityDrag_ = VelocityDrag::none;
        break;
    }
    case VelocityDrag::none: break;
    }
    if (hit != nullptr)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);

    // The points as they are now: the picked over the others.
    const auto* now = findMidiClip(engine, track.midiId, clip.id);
    const auto& shown = now != nullptr ? now->notes : notes;
    list->PushClipRect(laneMin, laneMax, true);
    struct Label {
        float x {};
        float head {};
        int value {};
        bool hot {};
    };
    std::vector<Label> labels;
    for (const auto pass : { false, true })
        for (const auto& note : shown) {
            const auto selected = selection_.contains(note.id);
            if (selected != pass)
                continue;
            const auto x = stalkX(note);
            if (x < laneMin.x - dp(6.0f) || x > laneMax.x + dp(6.0f))
                continue;
            const auto head = yOf(valueOf(note));
            const auto hot = hit != nullptr && hit->id == note.id;
            const auto ink = selected ? p.accent : hot ? theme::brighter(colour, 0.35f) : colour;
            list->AddLine(ImVec2(x, bottom), ImVec2(x, head), ink, selected ? dp(2.5f) : dp(2.0f));
            list->AddCircleFilled(ImVec2(x, head), selected || hot ? dp(4.0f) : dp(3.0f), ink);
            if (selected)
                list->AddCircle(ImVec2(x, head), dp(4.5f), p.text, 0, 1.2f);
            if (selected || hot)
                labels.push_back({ x, head, readable(valueOf(note)), hot });
        }
    // Their values over them, where there is room (the one under the pointer
    // always).
    std::sort(labels.begin(), labels.end(), [](const Label& a, const Label& b) { return a.x < b.x; });
    ImGui::PushFont(theme::boldFont(), ui::currentFontBase() * 0.68f);
    auto lastRight = -1.0e9f;
    for (const auto& label : labels) {
        char text[12];
        std::snprintf(text, sizeof(text), chance ? "%d%%" : "%d", label.value);
        const auto size = ImGui::CalcTextSize(text);
        auto at = ImVec2(label.x - size.x * 0.5f, label.head - size.y - dp(5.0f));
        if (at.y < laneMin.y + dp(1.0f))
            at = ImVec2(label.x + dp(7.0f), label.head - size.y * 0.5f);
        if (!label.hot && at.x < lastRight + dp(2.0f))
            continue;
        list->AddRectFilled(ImVec2(at.x - dp(2.0f), at.y - dp(1.0f)), ImVec2(at.x + size.x + dp(2.0f), at.y + size.y + dp(1.0f)),
                            theme::alpha(p.bg0, 0.85f), dp(2.0f));
        list->AddText(at, label.hot ? p.text : p.accent, text);
        lastRight = at.x + size.x;
    }
    ImGui::PopFont();
    list->PopClipRect();
    if (hit != nullptr && velocityDrag_ == VelocityDrag::none && !ImGui::IsPopupOpen("##velocityMenu"))
        ImGui::SetTooltip(chance ? "%s  \xc2\xb7  %s %d %%" : "%s  \xc2\xb7  %s %d", noteName(hit->noteNumber).c_str(),
                          chance ? L("chance", "chance") : L("vélocité", "velocity"), readable(valueOf(*hit)));
    else if (laneHovered && hit == nullptr)
        ui::tooltip(L("Clic : choisir un point (Ctrl, Maj : plusieurs ; cadre dans le vide). Glisser : monter ou baisser les choisis "
                      "(Maj : finement). Alt+glisser : dessiner. Ctrl+C / Ctrl+V : copier, coller leurs valeurs. Clic droit : menu.",
                      "Click: pick a point (Ctrl, Shift: several; a frame in the empty lane). Drag: raise or lower the picked "
                      "(Shift: finely). Alt+drag: draw. Ctrl+C / Ctrl+V: copy, paste their values. Right click: menu."));

    if (ImGui::BeginPopup("##velocityMenu")) {
        const auto picked = std::count_if(shown.begin(), shown.end(), [this](const MidiNote& note) { return selection_.contains(note.id); });
        ImGui::TextDisabled("%d %s", static_cast<int>(picked), L("point(s) choisi(s)", "point(s) picked"));
        if (ImGui::MenuItem(chance ? L("Copier les chances", "Copy the chances") : L("Copier les vélocités", "Copy the velocities"), "Ctrl+C",
                            false, picked > 0)
            && current != nullptr)
            copyVelocities(*current);
        if (ImGui::MenuItem(chance ? L("Coller les chances", "Paste the chances") : L("Coller les vélocités", "Paste the velocities"), "Ctrl+V",
                            false, picked > 0 && !velocityClipboard().empty())
            && current != nullptr)
            pasteVelocities(track, *current);
        if (ImGui::MenuItem(L("Tout choisir", "Pick all"), "Ctrl+A"))
            for (const auto& note : shown)
                selection_.insert(note.id);
        ImGui::Separator();
        if (ImGui::MenuItem(L("Monter de 10", "Raise by 10"), L("Maj+Haut", "Shift+Up"), false, picked > 0) && current != nullptr)
            nudgeVelocities(track, *current, 10.0f);
        if (ImGui::MenuItem(L("Baisser de 10", "Lower by 10"), L("Maj+Bas", "Shift+Down"), false, picked > 0) && current != nullptr)
            nudgeVelocities(track, *current, -10.0f);
        ImGui::EndPopup();
    }
}

void ClipEditorView::copyVelocities(const MidiClip& clip)
{
    const auto picked = pickedInOrder(clip, selection_);
    if (picked.empty())
        return;
    auto& values = velocityClipboard();
    values.clear();
    const auto chance = laneKind_ == LaneKind::chance;
    for (const auto& note : picked)
        values.push_back(chance ? note.chance : note.velocity);
    report(cydaw::base::Text(static_cast<int>(values.size())) + (chance ? ui::Ls(" chances copiées", " chances copied")
                                                                   : ui::Ls(" vélocités copiées", " velocities copied")));
}

void ClipEditorView::pasteVelocities(const TrackRef& track, const MidiClip& clip)
{
    const auto& values = velocityClipboard();
    const auto picked = pickedInOrder(clip, selection_);
    if (values.empty() || picked.empty())
        return;
    // In time order, the copied values again from the first when there are
    // fewer of them.
    auto& engine = studio_.engine();
    const auto chance = laneKind_ == LaneKind::chance;
    (void) engine.beginMidiEdit(track.midiId, clip.id);
    for (std::size_t index = 0; index < picked.size(); ++index) {
        const auto& note = picked[index];
        const auto value = values[index % values.size()];
        if (chance)
            (void) engine.setMidiNoteChance(track.midiId, clip.id, note.id, std::clamp(value, 0.0f, 1.0f));
        else
            (void) engine.updateMidiNote(track.midiId, clip.id, note.id, note.noteNumber, note.startBeats, note.durationBeats,
                                         std::clamp(value, 1.0f / 127.0f, 1.0f));
    }
    (void) engine.endMidiEdit();
    studio_.markDirty();
    report(cydaw::base::Text(static_cast<int>(picked.size())) + ui::Ls(" vélocités collées", " velocities pasted"));
}

void ClipEditorView::nudgeVelocities(const TrackRef& track, const MidiClip& clip, const float amount)
{
    const auto picked = pickedInOrder(clip, selection_);
    if (picked.empty())
        return;
    auto& engine = studio_.engine();
    // By what the lane counts: of 127, or percent.
    const auto chance = laneKind_ == LaneKind::chance;
    (void) engine.beginMidiEdit(track.midiId, clip.id);
    for (const auto& note : picked)
        if (chance)
            (void) engine.setMidiNoteChance(track.midiId, clip.id, note.id, std::clamp(note.chance + amount / 100.0f, 0.0f, 1.0f));
        else
            (void) engine.updateMidiNote(track.midiId, clip.id, note.id, note.noteNumber, note.startBeats, note.durationBeats,
                                         std::clamp(note.velocity + amount / 127.0f, 1.0f / 127.0f, 1.0f));
    (void) engine.endMidiEdit();
    studio_.markDirty();
}

void ClipEditorView::copyNotes(const MidiClip& clip)
{
    auto picked = pickedInOrder(clip, selection_);
    if (picked.empty())
        return;
    auto first = picked.front().startBeats;
    auto last = first;
    for (const auto& note : picked)
        last = std::max(last, note.startBeats + note.durationBeats);
    for (auto& note : picked)
        note.startBeats -= first;
    const auto grid = gridBeats_ > 0.0 ? gridBeats_ : 0.25;
    auto& copied = noteClipboard();
    copied.notes = std::move(picked);
    copied.span = std::max(grid, std::ceil((last - first) / grid - 1.0e-9) * grid);
    pasteNext_ = first + copied.span;
    report(cydaw::base::Text(static_cast<int>(copied.notes.size())) + ui::Ls(" notes copiées", " notes copied"));
}

void ClipEditorView::pasteNotes(const TrackRef& track, const MidiClip& clip)
{
    const auto& copied = noteClipboard();
    if (copied.notes.empty())
        return;
    // Under the pointer (on the grid's line before it), else after the
    // last ones copied or pasted.
    auto at = pasteNext_;
    if (gridHovered_)
        at = gridStart(mouseBeat_);
    at = startIn(clip, at);
    auto& engine = studio_.engine();
    std::set<std::uint64_t> pasted;
    (void) engine.beginMidiEdit(track.midiId, clip.id);
    for (const auto& note : copied.notes)
        if (const auto id = engine.copyMidiNote(track.midiId, clip.id, note, at + note.startBeats); id != 0)
            pasted.insert(id);
    (void) engine.endMidiEdit();
    selection_ = pasted;
    pasteNext_ = at + copied.span;
    studio_.markDirty();
    report(cydaw::base::Text(static_cast<int>(pasted.size())) + ui::Ls(" notes collées", " notes pasted"));
}

void ClipEditorView::drawMidiPopups(const TrackRef& track, const MidiClip& clip)
{
    if (openShapes_) {
        ImGui::OpenPopup("##shapes");
        openShapes_ = false;
    }
    if (ImGui::BeginPopup("##shapes")) {
        const auto count = shapeTarget_ != 0 && !selection_.contains(shapeTarget_) ? std::size_t { 1 } : selection_.size();
        if (count == 0) {
            ImGui::TextDisabled("%s", L("Sélectionnez des notes, ou faites un clic droit sur une note.",
                                        "Select notes, or right click a note."));
        } else {
            ImGui::TextDisabled(count == 1 ? L("Pour cette note", "For this note") : L("Pour %d notes", "For %d notes"),
                                static_cast<int>(count));
            ui::sectionTitle(L("HAUTEUR", "PITCH"));
            const struct {
                Shape shape;
                const char* french;
                const char* english;
            } pitchShapes[] = {
                { Shape::glideNext, "Glisser vers la note suivante", "Glide to the next note" },
                { Shape::glideFrom, "Glisser depuis la note précédente", "Glide from the previous note" },
                { Shape::scoop, "Scoop (attaque par en dessous)", "Scoop (attack from below)" },
                { Shape::slide, "Glissé depuis le bas", "Slide from below" },
                { Shape::vibrato, "Vibrato retardé", "Delayed vibrato" },
                { Shape::wideVibrato, "Vibrato large", "Wide vibrato" },
                { Shape::fall, "Chute (fall)", "Fall" },
                { Shape::doit, "Montée finale (doit)", "Doit (rise at the end)" },
                { Shape::clearPitch, "Effacer la hauteur", "Clear the pitch" },
            };
            for (const auto& item : pitchShapes)
                if (ImGui::MenuItem(L(item.french, item.english)))
                    applyShape(track, clip, item.shape);
            ui::sectionTitle(L("VOLUME", "GAIN"));
            const struct {
                Shape shape;
                const char* french;
                const char* english;
            } gainShapes[] = {
                { Shape::swell, "Souffle (monte puis retombe)", "Swell (rises then settles)" },
                { Shape::fade, "Decrescendo", "Decrescendo" },
                { Shape::accent, "Accent d'attaque", "Attack accent" },
                { Shape::clearGain, "Effacer le volume", "Clear the gain" },
            };
            for (const auto& item : gainShapes)
                if (ImGui::MenuItem(L(item.french, item.english)))
                    applyShape(track, clip, item.shape);
            // The lane's curve (timbre, pressure, pan): a rise, a fall, none.
            if (const auto kind = laneExpression(); kind == Expression::timbre || kind == Expression::pressure || kind == Expression::pan) {
                ui::sectionTitle(kind == Expression::timbre     ? L("TIMBRE", "TIMBRE")
                                 : kind == Expression::pressure ? L("PRESSION", "PRESSURE")
                                                                : "PAN");
                if (ImGui::MenuItem(kind == Expression::pan ? L("De gauche à droite", "Left to right") : L("Montée", "Rise")))
                    applyShape(track, clip, Shape::rampUp);
                if (ImGui::MenuItem(kind == Expression::pan ? L("De droite à gauche", "Right to left") : L("Descente", "Fall")))
                    applyShape(track, clip, Shape::rampDown);
                if (ImGui::MenuItem(L("Effacer la courbe", "Clear the curve")))
                    applyShape(track, clip, Shape::clearLane);
            }
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##humanise")) {
        ImGui::TextUnformatted(L("Humaniser", "Humanise"));
        ImGui::TextDisabled("%s", selection_.empty() ? L("Toutes les notes du clip", "Every note of the clip")
                                                     : L("Les notes sélectionnées", "The selected notes"));
        const auto row = [](const char* label, const char* id, float* value, const float maximum, const char* format) {
            ImGui::TextDisabled("%s", label);
            ImGui::SameLine(dp(92.0f));
            (void) ui::dragNumber(id, value, 0.2f, 0.0f, maximum, format, dp(90.0f));
        };
        row(L("Placement", "Timing"), "##humanTiming", &humanTiming_, 60.0f, "± %.0f ms");
        row(L("Vélocité", "Velocity"), "##humanVelocity", &humanVelocity_, 50.0f, "± %.0f %%");
        row(L("Longueur", "Length"), "##humanLength", &humanLength_, 50.0f, "± %.0f %%");
        if (ui::primaryButton(L("Appliquer", "Apply"))) {
            humanise(track, clip);
            ImGui::CloseCurrentPopup();
        }
        ui::tooltip(L("Chaque clic tire de nouvelles variations (Ctrl+Z pour revenir).",
                      "Each click draws new variations (Ctrl+Z to go back)."));
        ImGui::EndPopup();
    }
}

void ClipEditorView::applyShape(const TrackRef& track, const MidiClip& clip, const Shape shape)
{
    auto& engine = studio_.engine();
    const auto* current = findMidiClip(engine, track.midiId, clip.id);
    if (current == nullptr)
        return;
    const auto onlyOne = shapeTarget_ != 0 && !selection_.contains(shapeTarget_);
    const auto notes = current->notes;
    (void) engine.beginMidiEdit(track.midiId, clip.id);
    for (const auto& note : notes) {
        if (onlyOne ? note.id != shapeTarget_ : !selection_.contains(note.id))
            continue;
        const auto seconds = std::max(1.0e-3, note.durationBeats * beatSeconds(engine, *current, note.startBeats));
        const auto at = [seconds](const double time) { return static_cast<float>(std::clamp(time / seconds, 0.0, 1.0)); };
        std::vector<NotePoint> add;
        auto pitch = true;
        // The note before or after it: the nearest start, of a chord the
        // nearest key.
        const auto neighbour = [&](const bool after) -> const MidiNote* {
            const MidiNote* best = nullptr;
            for (const auto& other : notes) {
                if (other.id == note.id || (after ? other.startBeats <= note.startBeats + 1.0e-6 : other.startBeats >= note.startBeats - 1.0e-6))
                    continue;
                const auto closer = best == nullptr || (after ? other.startBeats < best->startBeats - 1.0e-9 : other.startBeats > best->startBeats + 1.0e-9);
                const auto tied = best != nullptr && std::abs(other.startBeats - best->startBeats) <= 1.0e-9
                                  && std::abs(other.noteNumber - note.noteNumber) < std::abs(best->noteNumber - note.noteNumber);
                if (closer || tied)
                    best = &other;
            }
            return best;
        };
        switch (shape) {
        case Shape::glideNext: {
            // Held, then gliding to where the next note starts (or to its own
            // end first): quick, then settling on the key.
            const auto* next = neighbour(true);
            if (next == nullptr)
                break;
            const auto offset = static_cast<float>(std::clamp(next->noteNumber - note.noteNumber, -24, 24));
            if (offset == 0.0f)
                break;
            const auto arrive = static_cast<float>(std::clamp((next->startBeats - note.startBeats) / std::max(1.0e-6, note.durationBeats), 0.05, 1.0));
            const auto span = std::min(static_cast<double>(arrive) * seconds * 0.5, 0.25);
            const auto leave = std::max(0.0f, arrive - at(span));
            add = { { 0.0f, 0.0f }, { leave, 0.0f, 0.55f }, { arrive, offset } };
            if (arrive < 1.0f)
                add.push_back({ 1.0f, offset });
            break;
        }
        case Shape::glideFrom: {
            // From the previous note's key into its own.
            const auto* previous = neighbour(false);
            if (previous == nullptr)
                break;
            const auto offset = static_cast<float>(std::clamp(previous->noteNumber - note.noteNumber, -24, 24));
            if (offset == 0.0f)
                break;
            const auto span = std::min(seconds * 0.5, 0.2);
            add = { { 0.0f, offset, 0.55f }, { at(span), 0.0f } };
            break;
        }
        case Shape::scoop: {
            const auto span = std::min(0.09, seconds * 0.3);
            add = { { 0.0f, -1.0f }, { at(span * 0.45), -0.3f }, { at(span), 0.0f } };
            break;
        }
        case Shape::slide: {
            const auto span = std::min(0.2, seconds * 0.4);
            add = { { 0.0f, -3.0f }, { at(span * 0.5), -0.9f }, { at(span), 0.0f } };
            break;
        }
        case Shape::vibrato:
        case Shape::wideVibrato: {
            const auto depth = shape == Shape::vibrato ? 0.22 : 0.45;
            const auto rate = shape == Shape::vibrato ? 5.4 : 4.8;
            const auto onset = std::min(0.3, seconds * 0.3);
            const auto rise = std::min(0.4, std::max(0.05, (seconds - onset) * 0.5));
            if (seconds - onset < 1.0 / rate)
                break;
            auto step = 1.0 / (8.0 * rate);
            if ((seconds - onset) / step > 200.0)
                step = 1.0 / (4.0 * rate);
            for (auto time = onset; time <= seconds + 1.0e-9; time += step) {
                const auto depthNow = depth * std::min(1.0, (time - onset) / rise);
                add.push_back({ at(time), static_cast<float>(depthNow * std::sin(2.0 * cydaw::base::MathConstants<double>::pi * rate * (time - onset))) });
            }
            break;
        }
        case Shape::fall: {
            const auto span = std::min(0.3, seconds * 0.35);
            add = { { at(seconds - span), 0.0f }, { at(seconds - span * 0.45), -0.7f }, { 1.0f, -4.0f } };
            break;
        }
        case Shape::doit: {
            const auto span = std::min(0.25, seconds * 0.3);
            add = { { at(seconds - span), 0.0f }, { at(seconds - span * 0.4), 0.5f }, { 1.0f, 2.5f } };
            break;
        }
        case Shape::swell:
            pitch = false;
            add = { { 0.0f, -10.0f }, { 0.5f, 0.0f }, { 1.0f, -4.0f } };
            break;
        case Shape::fade:
            pitch = false;
            add = { { 0.0f, 0.0f }, { 1.0f, -14.0f } };
            break;
        case Shape::accent: {
            pitch = false;
            const auto span = std::min(0.12, seconds * 0.3);
            add = { { 0.0f, 3.0f }, { at(span), -1.5f } };
            break;
        }
        case Shape::clearPitch:
            (void) engine.setMidiNoteExpression(track.midiId, clip.id, note.id, {}, note.gain);
            continue;
        case Shape::clearGain:
            (void) engine.setMidiNoteExpression(track.midiId, clip.id, note.id, note.pitch, {});
            continue;
        case Shape::rampUp:
        case Shape::rampDown:
        case Shape::clearLane: {
            // The lane's curve: from its low to its high (or back), or none.
            using Curve = app::AudioTrackController::NoteCurve;
            const auto kind = laneExpression();
            const auto curve = kind == Expression::timbre ? Curve::timbre : kind == Expression::pressure ? Curve::pressure : Curve::pan;
            if (kind != Expression::timbre && kind != Expression::pressure && kind != Expression::pan)
                continue;
            if (shape == Shape::clearLane) {
                (void) engine.setMidiNoteCurve(track.midiId, clip.id, note.id, curve, {});
                continue;
            }
            const auto [low, high] = app::AudioTrackController::noteCurveRange(curve);
            const auto up = shape == Shape::rampUp;
            (void) engine.setMidiNoteCurve(track.midiId, clip.id, note.id, curve,
                                           { { 0.0f, up ? low : high }, { 1.0f, up ? high : low } });
            continue;
        }
        }
        if (add.empty())
            continue;
        // Added to what the note has: a scoop and a vibrato and a fall (a
        // note without one takes the shape as it is, its bends kept).
        const auto& old = pitch ? note.pitch : note.gain;
        if (old.empty()) {
            if (pitch)
                (void) engine.setMidiNoteExpression(track.midiId, clip.id, note.id, add, note.gain);
            else
                (void) engine.setMidiNoteExpression(track.midiId, clip.id, note.id, note.pitch, add);
            continue;
        }
        std::vector<float> positions;
        curvePlaces(old, positions);
        curvePlaces(add, positions);
        std::sort(positions.begin(), positions.end());
        positions.erase(std::unique(positions.begin(), positions.end(), [](const float a, const float b) { return b - a < 1.0e-4f; }),
                        positions.end());
        std::vector<NotePoint> merged;
        for (const auto position : positions)
            merged.push_back({ position, curveAt(old, position) + curveAt(add, position) });
        if (pitch)
            (void) engine.setMidiNoteExpression(track.midiId, clip.id, note.id, std::move(merged), note.gain);
        else
            (void) engine.setMidiNoteExpression(track.midiId, clip.id, note.id, note.pitch, std::move(merged));
    }
    (void) engine.endMidiEdit();
    studio_.markDirty();
}

void ClipEditorView::humanise(const TrackRef& track, const MidiClip& clip)
{
    auto& engine = studio_.engine();
    const auto* current = findMidiClip(engine, track.midiId, clip.id);
    if (current == nullptr)
        return;
    const auto uniform = [this] {
        humanSeed_ ^= humanSeed_ << 13;
        humanSeed_ ^= humanSeed_ >> 17;
        humanSeed_ ^= humanSeed_ << 5;
        return static_cast<double>(humanSeed_ & 0xffffffu) / 16'777'215.0 * 2.0 - 1.0;
    };
    // Small moves more often than large ones.
    const auto soft = [&uniform] { return (uniform() + uniform()) * 0.5; };
    const auto notes = current->notes;
    (void) engine.beginMidiEdit(track.midiId, clip.id);
    for (const auto& note : notes) {
        if (!selection_.empty() && !selection_.contains(note.id))
            continue;
        const auto start = startIn(clip, note.startBeats + soft() * humanTiming_ / 1'000.0 / beatSeconds(engine, clip, note.startBeats));
        const auto velocity = std::clamp(note.velocity * static_cast<float>(1.0 + soft() * humanVelocity_ / 100.0), 0.05f, 1.0f);
        const auto length = std::max(0.03, note.durationBeats * (1.0 + soft() * humanLength_ / 100.0));
        (void) engine.updateMidiNote(track.midiId, clip.id, note.id, note.noteNumber, start, length, velocity);
    }
    (void) engine.endMidiEdit();
    studio_.markDirty();
}

void ClipEditorView::handleMidiKeys(const TrackRef& track, const MidiClip& clip)
{
    auto& io = ImGui::GetIO();
    // (An automation lane clicked last has the keys: its points.)
    if (io.WantTextInput || lanes_.focused())
        return;
    auto& engine = studio_.engine();
    const auto* current = findMidiClip(engine, track.midiId, clip.id);
    if (current == nullptr)
        return;
    const auto edit = [&](auto&& change) {
        (void) engine.beginMidiEdit(track.midiId, clip.id);
        for (const auto& note : current->notes)
            if (selection_.contains(note.id))
                change(note);
        (void) engine.endMidiEdit();
        studio_.markDirty();
    };
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) {
        const auto ids = selection_;
        (void) engine.beginMidiEdit(track.midiId, clip.id);
        for (const auto id : ids)
            (void) engine.removeMidiNote(track.midiId, clip.id, id);
        (void) engine.endMidiEdit();
        selection_.clear();
        studio_.markDirty();
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false))
        for (const auto& note : current->notes)
            selection_.insert(note.id);
    // Copy and paste: the velocities when the lane was clicked last, else
    // the notes.
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) {
        if (velocityFocus_)
            copyVelocities(*current);
        else
            copyNotes(*current);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_X, false) && !velocityFocus_ && !selection_.empty()) {
        copyNotes(*current);
        const auto ids = selection_;
        (void) engine.beginMidiEdit(track.midiId, clip.id);
        for (const auto id : ids)
            (void) engine.removeMidiNote(track.midiId, clip.id, id);
        (void) engine.endMidiEdit();
        selection_.clear();
        studio_.markDirty();
        return;
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) {
        if (velocityFocus_)
            pasteVelocities(track, *current);
        else
            pasteNotes(track, *current);
        return;
    }
    // Up and down in the lane: the velocities (Shift: by 10).
    if (velocityFocus_ && !selection_.empty()) {
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))
            nudgeVelocities(track, *current, io.KeyShift ? 10.0f : 1.0f);
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
            nudgeVelocities(track, *current, io.KeyShift ? -10.0f : -1.0f);
    }
    const auto transpose = [&](const int semitones) {
        edit([&](const MidiNote& note) {
            (void) engine.updateMidiNote(track.midiId, clip.id, note.id, std::clamp(note.noteNumber + semitones, 0, 127),
                                         note.startBeats, note.durationBeats, note.velocity);
        });
    };
    if (!velocityFocus_ && ImGui::IsKeyPressed(ImGuiKey_UpArrow, true) && !selection_.empty())
        transpose(io.KeyShift ? 12 : 1);
    if (!velocityFocus_ && ImGui::IsKeyPressed(ImGuiKey_DownArrow, true) && !selection_.empty())
        transpose(io.KeyShift ? -12 : -1);
    const auto nudge = gridBeats_ > 0.0 ? gridBeats_ : 0.25;
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true) && !selection_.empty())
        edit([&](const MidiNote& note) {
            (void) engine.updateMidiNote(track.midiId, clip.id, note.id, note.noteNumber, note.startBeats + nudge, note.durationBeats,
                                         note.velocity);
        });
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true) && !selection_.empty())
        edit([&](const MidiNote& note) {
            (void) engine.updateMidiNote(track.midiId, clip.id, note.id, note.noteNumber, startIn(clip, note.startBeats - nudge),
                                         note.durationBeats, note.velocity);
        });
    if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Q, false) && !selection_.empty())
        edit([&](const MidiNote& note) {
            (void) engine.updateMidiNote(track.midiId, clip.id, note.id, note.noteNumber,
                                         startIn(clip, gridOrigin_ + std::round((note.startBeats - gridOrigin_) / nudge) * nudge),
                                         note.durationBeats, note.velocity);
        });
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false) && !selection_.empty()) {
        auto first = 1.0e9;
        auto last = -1.0e9;
        for (const auto& note : current->notes)
            if (selection_.contains(note.id)) {
                first = std::min(first, note.startBeats);
                last = std::max(last, note.startBeats + note.durationBeats);
            }
        const auto shift = std::max(nudge, std::ceil((last - first) / nudge) * nudge);
        std::set<std::uint64_t> copies;
        const auto notes = current->notes;
        (void) engine.beginMidiEdit(track.midiId, clip.id);
        for (const auto& note : notes)
            if (selection_.contains(note.id)) {
                const auto id = engine.copyMidiNote(track.midiId, clip.id, note, note.startBeats + shift);
                if (id != 0)
                    copies.insert(id);
            }
        (void) engine.endMidiEdit();
        selection_ = copies;
        studio_.markDirty();
    }
}

// ---- Audio ------------------------------------------------------------------------------

void ClipEditorView::drawAudio(const TrackRef& track, const app::AudioTrackController::AudioClip& clip)
{
    if (audio_ == nullptr)
        audio_ = std::make_unique<AudioEditorView>(studio_, state_, waveforms_, host_);
    audio_->draw(track, clip);
}

bool ClipEditorView::undoMasterClip(const bool redo)
{
    return master_ != nullptr && master_->undo(redo);
}

bool ClipEditorView::undoLauncherAudio(const bool redo)
{
    return audio_ != nullptr && audio_->undoLauncher(redo);
}

std::uint64_t ClipEditorView::launcherAudioSteps() const noexcept { return audio_ != nullptr ? audio_->launcherSteps() : 0; }

std::uint64_t ClipEditorView::masterClipSteps() const noexcept { return master_ != nullptr ? master_->steps() : 0; }

void ClipEditorView::drawLauncherAudio(const TrackRef& track, const int scene, const app::AudioTrackController::LauncherClip& clip)
{
    if (audio_ == nullptr)
        audio_ = std::make_unique<AudioEditorView>(studio_, state_, waveforms_, host_);
    audio_->drawLauncher(track, scene, clip);
}

} // namespace cydaw::v2
