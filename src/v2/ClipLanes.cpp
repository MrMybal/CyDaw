#include "ClipLanes.h"

#include "Theme.h"
#include "Widgets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace cydaw::v2 {

using ui::dp;
using ui::L;

namespace clip_lanes {

cydaw::base::Text barsBeats(const double beats, const int numerator, const bool withBeat)
{
    const auto whole = static_cast<long long>(std::floor(beats + 1.0e-6));
    const auto bar = static_cast<long long>(std::floor(static_cast<double>(whole) / numerator));
    const auto beat = whole - bar * numerator + 1;
    const auto shown = bar >= 0 ? bar + 1 : bar;
    return withBeat ? cydaw::base::Text(shown) + "." + cydaw::base::Text(beat) : cydaw::base::Text(shown);
}

cydaw::base::Text panText(const double value)
{
    if (std::abs(value) < 0.005)
        return "C";
    char text[48];
    std::snprintf(text, sizeof(text), "%s %.0f %%", value < 0.0 ? L("G", "L") : L("D", "R"), std::abs(value) * 100.0);
    return cydaw::base::Text::fromUTF8(text);
}

cydaw::base::Text labelOf(const std::vector<Studio::MasterLaneChoice>& choices, const cydaw::base::Text& name)
{
    for (const auto& choice : choices)
        if (choice.binding == name)
            return choice.label;
    return name;
}

cydaw::base::Text fitted(const cydaw::base::Text& label, const float width)
{
    const auto own = label.fromLastOccurrenceOf(cydaw::base::Text::fromUTF8(" \xc2\xb7 "), false, false).trim();
    return own.isEmpty() || ImGui::CalcTextSize(label.toRawUTF8()).x <= width ? label : own;
}

curves::Lane describe(const std::vector<Studio::MasterLaneChoice>& choices, const cydaw::base::Text& name)
{
    curves::Lane lane;
    const Studio::MasterLaneChoice* choice = nullptr;
    for (const auto& option : choices)
        if (option.binding == name)
            choice = &option;
    lane.minimum = choice != nullptr ? choice->minimum : 0.0;
    lane.maximum = choice != nullptr ? std::max(choice->minimum + 1.0e-6, choice->maximum) : 1.0;
    lane.logarithmic = choice != nullptr && choice->logarithmic && lane.minimum > 0.0;
    lane.fallback = choice != nullptr ? choice->value : lane.minimum;
    lane.colour = theme::palette().modulation;
    if (name == Studio::clipPanLane) {
        lane.formatValue = panText;
        return lane;
    }
    lane.formatValue = [unit = choice != nullptr ? choice->unit : cydaw::base::Text()](const double value) {
        char text[48];
        if (unit.isNotEmpty())
            std::snprintf(text, sizeof(text), "%.3g %s", value, unit.toRawUTF8());
        else
            std::snprintf(text, sizeof(text), "%.3g", value);
        return cydaw::base::Text::fromUTF8(text);
    };
    return lane;
}

} // namespace clip_lanes

std::vector<cydaw::base::Text> MidiClipLanes::rows(const MidiClip& clip) const
{
    const auto kept = rows_.find(clip.id);
    auto shown = kept != rows_.end() && !kept->second.empty() ? kept->second : std::vector<cydaw::base::Text> { Studio::clipVolumeLane };
    for (const auto& [name, points] : clip.lanes)
        if (!points.empty() && std::find(shown.begin(), shown.end(), name) == shown.end())
            shown.push_back(name);
    return shown;
}

void MidiClipLanes::release()
{
    for (auto& [name, editor] : editors_)
        editor.setFocused(false);
    focused_.clear();
}

void MidiClipLanes::forget()
{
    editors_.clear();
    focused_.clear();
    cursor_ = 0.0;
}

std::vector<curves::Point> MidiClipLanes::pointsOf(const MidiClip& clip, const cydaw::base::Text& name)
{
    std::vector<curves::Point> points;
    if (const auto found = clip.lanes.find(name); found != clip.lanes.end())
        for (const auto& point : found->second)
            points.push_back({ point.id, point.timeSeconds, point.valueDb, static_cast<int>(point.curve), point.curveAmount, point.handles });
    return points;
}

bool MidiClipLanes::setPoints(const TrackRef& track, const MidiClip& clip, const cydaw::base::Text& name, const std::vector<curves::Point>& points)
{
    auto lanes = clip.lanes;
    if (points.empty()) {
        lanes.erase(name);
    } else {
        auto& lane = lanes[name];
        lane.clear();
        for (const auto& point : points)
            lane.push_back({ point.id, point.time, static_cast<float>(point.value),
                             static_cast<app::AudioTrackController::AutomationCurve>(engine::clampedCurveShape(point.shape)), point.bend,
                             point.handles });
    }
    if (!studio_.engine().setMidiClipLanes(track.midiId, clip.id, std::move(lanes)))
        return false;
    studio_.publishParameterAutomation(track);
    studio_.markDirty();
    return true;
}

curves::Lane MidiClipLanes::laneOf(const std::vector<Studio::MasterLaneChoice>& choices, const cydaw::base::Text& name,
                                   const Timeline& timeline) const
{
    auto lane = clip_lanes::describe(choices, name);
    lane.formatTime = [origin = timeline.gridOrigin, numerator = std::max(1, timeline.beatsPerBar)](const double beat) {
        const auto beats = beat - origin;
        const auto whole = std::floor(beats + 1.0e-6);
        const auto sixteenth = static_cast<int>(std::floor((beats - whole) * 4.0 + 1.0e-6)) + 1;
        return clip_lanes::barsBeats(beats, numerator, true) + "." + cydaw::base::Text(sixteenth);
    };
    return lane;
}

bool MidiClipLanes::drawBar(const TrackRef& track, const MidiClip& clip, const Timeline& timeline)
{
    const auto found = editors_.find(focused_);
    if (focused_.isEmpty() || found == editors_.end())
        return false;
    const auto choices = studio_.clipLaneChoices(track);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(theme::vec(theme::palette().modulation), "%s", clip_lanes::labelOf(choices, focused_).toRawUTF8());
    ImGui::SameLine(0.0f, dp(10.0f));
    auto points = pointsOf(clip, focused_);
    if (found->second.drawBar(points, laneOf(choices, focused_, timeline), timeline.gridStep))
        (void) setPoints(track, clip, focused_, points);
    return true;
}

void MidiClipLanes::draw(const TrackRef& track, const MidiClip& clip, const Timeline& timeline, const ImVec2 headerMin, const ImVec2 laneMin,
                         const ImVec2 laneMax)
{
    const auto& p = theme::palette();
    auto* list = ImGui::GetWindowDrawList();
    const auto choices = studio_.clipLaneChoices(track);
    const auto shown = rows(clip);
    const auto rowHeight = (laneMax.y - laneMin.y) / static_cast<float>(std::max<std::size_t>(1, shown.size()));
    const auto headerWidth = laneMin.x - headerMin.x;
    const auto launched = clip.launcherScene >= 0;
    const auto hasPoints = [&clip](const cydaw::base::Text& name) {
        const auto found = clip.lanes.find(name);
        return found != clip.lanes.end() && !found->second.empty();
    };
    const auto marked = [&](const cydaw::base::Text& label, const cydaw::base::Text& name) {
        return hasPoints(name) ? label + cydaw::base::Text::fromUTF8("  \xe2\x97\x8f") : label;
    };
    std::optional<std::size_t> removeRow;
    std::optional<std::pair<std::size_t, cydaw::base::Text>> changeRow;
    std::optional<cydaw::base::Text> addRow;
    ImGui::PushID("##midiLanes");
    for (std::size_t row = 0; row < shown.size(); ++row) {
        const auto& name = shown[row];
        const auto lane = laneOf(choices, name, timeline);
        auto points = pointsOf(clip, name);
        const auto top = laneMin.y + rowHeight * static_cast<float>(row);
        const ImVec2 min(laneMin.x, top);
        const ImVec2 max(laneMax.x, top + rowHeight - dp(2.0f));

        // Its cell on the left: which value it automates, and what to do with it.
        ImGui::PushID(static_cast<int>(row));
        list->AddRectFilled(ImVec2(headerMin.x, top), ImVec2(laneMin.x - dp(2.0f), max.y), name == focused_ ? p.bg2 : p.bg1);
        ImGui::SetCursorScreenPos(ImVec2(headerMin.x + dp(3.0f), top + dp(2.0f)));
        ImGui::SetNextItemWidth(headerWidth - dp(8.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(dp(3.0f), dp(1.0f)));
        const auto called = clip_lanes::fitted(clip_lanes::labelOf(choices, name), headerWidth - dp(hasPoints(name) ? 28.0f : 14.0f));
        if (ImGui::BeginCombo("##laneParameter", marked(called, name).toRawUTF8(),
                              ImGuiComboFlags_HeightLarge | ImGuiComboFlags_NoArrowButton)) {
            for (const auto& option : choices)
                if (ImGui::Selectable((marked(option.label, option.binding) + "##" + option.binding).toRawUTF8(), option.binding == name))
                    changeRow = std::make_pair(row, option.binding);
            if (choices.size() <= 2)
                ImGui::TextDisabled("%s", L("(les potards des cartes de la piste viennent ici)", "(the knobs of the track's cards come here)"));
            ImGui::EndCombo();
        }
        ui::tooltip((clip_lanes::labelOf(choices, name) + "\n"
                     + ui::Ls("La valeur de la piste que ce couloir automatise dans le clip : sa courbe suit le clip et se répète avec lui",
                              "The track's value this lane automates in the clip: its curve goes with the clip and repeats with it"))
                        .toRawUTF8());
        if (rowHeight >= dp(38.0f)) {
            ImGui::SetCursorScreenPos(ImVec2(headerMin.x + dp(3.0f), ImGui::GetCursorScreenPos().y));
            if (ImGui::SmallButton("+"))
                ImGui::OpenPopup("##addLaneRow");
            ui::tooltip(L("Un autre couloir d'automation", "Another automation lane"));
            ImGui::SameLine(0.0f, dp(2.0f));
            if (ImGui::SmallButton(cydaw::base::Text::fromUTF8("\xc3\x97").toRawUTF8()))
                removeRow = row;
            ui::tooltip(L("Retirer ce couloir (ses points avec ; Ctrl+Z les rend)", "Remove this lane (its points too; Ctrl+Z gives them back)"));
            if (ImGui::BeginPopup("##addLaneRow")) {
                for (const auto& option : choices) {
                    const auto here = std::find(shown.begin(), shown.end(), option.binding) != shown.end();
                    if (ImGui::MenuItem((option.label + "##" + option.binding).toRawUTF8(), nullptr, here, !here))
                        addRow = option.binding;
                }
                ImGui::EndPopup();
            }
        }
        ImGui::PopStyleVar();

        // The lane: its background, then the curve editor over it.
        list->PushClipRect(min, max, true);
        list->AddRectFilled(min, max, p.bg0);
        list->AddRectFilled(ImVec2(timeline.xOf(timeline.from), min.y), ImVec2(timeline.xOf(timeline.to), max.y), theme::alpha(p.bg2, 0.45f));
        if (timeline.looping)
            list->AddRectFilled(ImVec2(timeline.xOf(timeline.loopStart), min.y), ImVec2(timeline.xOf(timeline.loopEnd), max.y),
                                theme::alpha(p.accent, 0.045f));
        timeline.drawGrid(list, min, max);
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.72f);
        const auto high = lane.formatValue(lane.maximum);
        const auto low = lane.formatValue(lane.minimum);
        list->AddText(ImVec2(max.x - ImGui::CalcTextSize(high.toRawUTF8()).x - dp(4.0f), min.y + dp(1.0f)), p.textFaint, high.toRawUTF8());
        list->AddText(ImVec2(max.x - ImGui::CalcTextSize(low.toRawUTF8()).x - dp(4.0f), max.y - dp(12.0f)), p.textFaint, low.toRawUTF8());
        ImGui::PopFont();
        if (timeline.playing)
            list->AddLine(ImVec2(timeline.xOf(*timeline.playing), min.y), ImVec2(timeline.xOf(*timeline.playing), max.y), p.play, dp(1.0f));
        list->PopClipRect();
        curves::View view;
        view.xOf = timeline.xOf;
        view.timeAt = timeline.beatAt;
        view.snap = timeline.snap;
        view.cursor = cursor_;
        view.secondsPerUnit = timeline.beatSeconds;
        if (launched)
            view.minimumTime = 0.0;
        auto& editor = editors_[name];
        const auto wasFocused = editor.focused();
        if (editor.draw("##curve", min, max, points, lane, view))
            (void) setPoints(track, clip, name, points);
        if (points.empty() && !ImGui::IsItemHovered() && rowHeight >= dp(30.0f))
            ui::centredText(list, min, max, p.textFaint,
                            L("Double-clic : un point d'automation, joué avec le clip", "Double click: an automation point, played with the clip"));
        // One lane takes the keys at a time: the one last clicked.
        if (editor.focused() && (!wasFocused || focused_ != name)) {
            for (auto& [other, otherEditor] : editors_)
                if (other != name)
                    otherEditor.setFocused(false);
            focused_ = name;
            state_.focused = Panel::editor;
        }
        if (ImGui::IsMouseHoveringRect(min, max) && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            cursor_ = timeline.snap(timeline.beatAt(ImGui::GetIO().MousePos.x));
        // The value under the pointer, beside it.
        if (ImGui::IsMouseHoveringRect(min, max) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && !points.empty()) {
            const auto at = timeline.beatAt(ImGui::GetIO().MousePos.x);
            const auto text = lane.formatValue(curves::Editor::valueAt(points, lane, at));
            list->AddText(ImVec2(min.x + dp(4.0f), min.y + dp(1.0f)), p.textDim, text.toRawUTF8());
        }
        ImGui::PopID();
    }
    ImGui::PopID();

    // A row's value changed, a row added or removed (after drawing them all).
    auto& kept = rows_[clip.id];
    if (changeRow || removeRow || addRow)
        kept = shown;
    if (changeRow) {
        const auto [row, binding] = *changeRow;
        if (const auto other = std::find(kept.begin(), kept.end(), binding); other != kept.end())
            *other = kept[row];
        kept[row] = binding;
    }
    if (addRow)
        kept.push_back(*addRow);
    if (removeRow) {
        const auto name = shown[*removeRow];
        std::erase(kept, name);
        editors_.erase(name);
        if (focused_ == name)
            focused_.clear();
        if (hasPoints(name))
            (void) setPoints(track, clip, name, {});
        if (kept.empty())
            kept.push_back(Studio::clipVolumeLane);
    }
}

} // namespace cydaw::v2
