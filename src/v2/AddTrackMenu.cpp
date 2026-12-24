#include <cydaw/base/Text.h>
#include "AddTrackMenu.h"

#include "Icons.h"
#include "Theme.h"
#include "Widgets.h"

namespace cydaw::v2::add_track {

using ui::dp;
using ui::L;

namespace {

void made(UiState& state, const std::optional<TrackRef>& track)
{
    if (!track)
        return;
    state.selectTrack(*track);
}

} // namespace

void items(Studio& studio, UiState& state)
{
    if (ImGui::MenuItem(L("Piste instrument (Opale)", "Instrument track (Opale)")))
        made(state, studio.addMidiTrack({}, "opale-instrument"));
    ui::tooltip(L("Une piste qui joue des notes, avec Opale, le synthé polyphonique (+ dans ses périphériques pour en changer).",
                  "A track that plays notes, with Opale, the polysynth (+ in its devices to change it)."));
    if (ImGui::MenuItem(L("Piste audio", "Audio track")))
        made(state, studio.addAudioTrack());
    ui::tooltip(L("Une piste d'enregistrements et d'échantillons.", "A track of recordings and samples."));
    if (ImGui::MenuItem(L("Piste bus", "Bus track")))
        made(state, studio.addBusTrack());
    ui::tooltip(L("Une piste sans clips où router d'autres pistes : groupe, réverbération partagée…",
                  "A track without clips to route other tracks into: a group, a shared reverb…"));
    ImGui::Separator();
    if (ImGui::MenuItem(L("Piste instrument avec…", "Instrument track with…"))) {
        UiState::LibraryPick pick;
        pick.what = UiState::LibraryPick::For::instrument;
        state.libraryPick = pick;
    }
    ui::recordSpot("add-track-with");
    ui::tooltip(L("Un instrument, un préréglage ou un modèle de son de la bibliothèque, écouté avant d'être choisi.",
                  "An instrument, a preset or a sound model of the library, heard before it is chosen."));
}

void button(Studio& studio, UiState& state, const char* id, const ImVec2 size)
{
    const auto& p = theme::palette();
    ImGui::PushID(id);
    const auto at = ImGui::GetCursorScreenPos();
    if (ImGui::InvisibleButton("##add", size))
        ImGui::OpenPopup("##addTrack");
    const auto hovered = ImGui::IsItemHovered();
    auto* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), hovered ? p.bg3 : p.bg2, dp(3.0f));
    list->AddRect(at, ImVec2(at.x + size.x, at.y + size.y), hovered ? p.accent : p.line, dp(3.0f));
    ui::centredText(list, at, ImVec2(at.x + size.x, at.y + size.y), hovered ? p.text : p.textDim, icon::add);
    ui::tooltip(L("Ajouter une piste : instrument, audio, bus…", "Add a track: instrument, audio, bus…"));
    if (ImGui::BeginPopup("##addTrack")) {
        items(studio, state);
        ImGui::EndPopup();
    }
    ImGui::PopID();
}

} // namespace cydaw::v2::add_track
