// The controllers' window, its part about files and surfaces: the profiles
// (their list, the ones a port plugged in calls for), a device kept as a
// file, and the strips of a motor fader surface as it shows them.

#include <cydaw/base/File.h>
#include <cydaw/base/FileDialog.h>
#include "ControllersImpl.h"

#include "ImGuiHost.h"
#include "Studio.h"
#include "Theme.h"
#include "UiState.h"
#include "Widgets.h"

#include <cmath>

namespace cydaw::v2 {
namespace {

using ui::dp;
using ui::L;
using Text = cydaw::base::Text;

void wrapped(const Text& text, const ImU32 colour)
{
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(theme::vec(colour), "%s", text.toRawUTF8());
    ImGui::PopTextWrapPos();
}

// Text in the middle of a column, cut at its width.
void centred(ImDrawList* list, const float x, const float y, const float width, const ImU32 colour, const Text& text)
{
    const auto length = ImGui::CalcTextSize(text.toRawUTF8()).x;
    ui::clippedText(list, ImVec2(x + std::max(0.0f, (width - length) * 0.5f), y), width, colour, text.toRawUTF8());
}

} // namespace

// ---- Profiles ----------------------------------------------------------------------------------------

void Controllers::Impl::drawProposals()
{
    const auto& p = theme::palette();
    const auto all = proposals();
    if (all.empty())
        return;
    const auto proposal = all.front();
    const auto* profile = profiles.find(proposal.profile);
    if (profile == nullptr)
        return;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::vec(theme::mix(p.bg2, p.accent, 0.12f)));
    if (ImGui::BeginChild("##proposal", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
        wrapped(nameOf(proposal.input), p.text);
        wrapped(ui::Ls("est branch\xc3\xa9. Un profil est pr\xc3\xaat : ", "is plugged in. A profile is ready: ") + profile->name, p.textDim);
        if (ui::primaryButton(L("Utiliser", "Use it"), ImVec2(dp(96.0f), 0.0f))) {
            const auto made = applyProfile(profile->id, proposal.input, {});
            learnStatus = made.error;
        }
        ui::tooltip(profile->description.toRawUTF8());
        ImGui::SameLine();
        if (ImGui::Button(L("Non merci", "No thanks"))) {
            dismissedProposals.insert(proposal.input);
            changed(true, false);
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::Spacing();
}

void Controllers::Impl::drawProfileMenu(control::VirtualDevice* device)
{
    const auto& p = theme::palette();
    if (!ImGui::BeginPopup("##profiles"))
        return;
    if (ImGui::IsWindowAppearing())
        profiles.refresh();
    ui::sectionTitle(L("Profils", "Profiles"));
    ImGui::PushTextWrapPos(dp(430.0f));
    ImGui::TextDisabled("%s", L("Un contrôleur tout prêt : ses règles, et ce qu'elles pilotent dans tous les projets. Il se choisit d'après le nom de son port, et ne s'applique que si vous le demandez.",
                                "A ready-made controller: its rules, and what they move in every project. It is chosen by its port's name, and only applied when you ask."));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    std::string applied, removed;
    if (ImGui::BeginChild("##profileList", ImVec2(dp(430.0f), dp(320.0f)), ImGuiChildFlags_Borders)) {
        const auto line = ImGui::GetTextLineHeight();
        for (const auto& profile : profiles.all()) {
            ImGui::PushID(profile.id.c_str());
            const auto at = ImGui::GetCursorScreenPos();
            const auto width = ImGui::GetContentRegionAvail().x;
            if (ImGui::Selectable("##profile", false, ImGuiSelectableFlags_None, ImVec2(width, line * 2.0f + dp(8.0f))))
                applied = profile.id;
            auto tip = profile.description;
            if (profile.documentTitle.isNotEmpty())
                tip << "\n\n" << ui::Ls("D'apr\xc3\xa8s : ", "From: ") << profile.documentTitle << "\n" << profile.documentUrl;
            ui::tooltip(tip.toRawUTF8());
            if (ImGui::BeginPopupContextItem("##profileMenu")) {
                if (ImGui::MenuItem(L("Montrer le fichier", "Show the file")))
                    profile.file.revealToUser();
                if (!profile.shipped && ImGui::MenuItem(L("Mettre à la corbeille", "Move to the bin")))
                    removed = profile.id;
                ImGui::EndPopup();
            }
            auto* list = ImGui::GetWindowDrawList();
            ui::clippedText(list, ImVec2(at.x + dp(6.0f), at.y + dp(3.0f)), width - dp(10.0f), p.text, profile.name.toRawUTF8());
            auto detail = profile.shipped ? ui::Ls("Livr\xc3\xa9 avec CyDAW", "Shipped with CyDAW") : ui::Ls("\xc3\x80 vous", "Yours");
            detail << Text::fromUTF8(" \xc2\xb7 ");
            if (!profile.protocol.empty())
                detail << ui::Ls("surface \xc3\xa0 faders motoris\xc3\xa9s", "motor fader surface");
            else
                detail << Text(profile.controls) << ui::Ls(" contr\xc3\xb4les", " controls");
            ui::clippedText(list, ImVec2(at.x + dp(6.0f), at.y + dp(4.0f) + line), width - dp(10.0f), p.textDim, detail.toRawUTF8());
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    if (ImGui::Button(L("Importer un fichier…", "Import a file…"))) {
        chooser = std::make_unique<cydaw::base::FileDialog>(ui::Ls("Importer un contr\xc3\xb4leur", "Import a controller"),
                                                            ControlProfiles::userFolder(), "*.json");
        chooser->launchAsync(cydaw::base::FileDialogFlags::openMode | cydaw::base::FileDialogFlags::canSelectFiles,
                             [this](const cydaw::base::FileDialog& dialog) {
                                 const auto file = dialog.getResult();
                                 if (!file.existsAsFile())
                                     return;
                                 const auto made = importDevice(cydaw::base::JSON::parse(file.loadFileAsString()), {}, {});
                                 learnStatus = made.error.isNotEmpty() ? made.error
                                               : made.skipped > 0
                                                   ? Text(made.skipped) + ui::Ls(" assignation(s) vers des pistes absentes laiss\xc3\xa9(s) de c\xc3\xb4t\xc3\xa9.",
                                                                                 " assignment(s) to tracks this project lacks were left out.")
                                                   : ui::Ls("Import\xc3\xa9. Choisissez son entr\xc3\xa9""e.", "Imported. Pick its input.");
                                 host.wake(3);
                             });
        ImGui::CloseCurrentPopup();
    }
    ui::tooltip(L("Un profil ou un périphérique exporté, d'un autre projet ou d'une autre personne",
                  "A profile or an exported device, from another project or somebody else"));
    ImGui::SameLine();
    if (ImGui::Button(L("Ouvrir le dossier", "Open the folder"))) {
        (void) ControlProfiles::userFolder().createDirectory();
        ControlProfiles::userFolder().revealToUser();
    }
    if (!removed.empty())
        (void) profiles.remove(removed);
    if (!applied.empty()) {
        // On the picked device's hardware when nothing else uses it yet.
        const auto port = device != nullptr && device->controls.empty() && device->protocol.empty() ? device->input : std::string();
        const auto empty = !port.empty() ? device->id : std::string();
        const auto made = applyProfile(applied, port, {});
        learnStatus = made.error;
        if (!made.device.empty() && !empty.empty())
            removeVirtualDevice(empty);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void Controllers::Impl::drawFileMenu(control::VirtualDevice& device)
{
    if (!ImGui::BeginPopup("##deviceFile"))
        return;
    drawFileItems(device);
    ImGui::EndPopup();
}

void Controllers::Impl::drawFileItems(control::VirtualDevice& device)
{
    if (ImGui::MenuItem(L("Enregistrer comme profil", "Save as a profile"))) {
        auto content = portable(device);
        if (const auto* input = rawDevice(device.input)) {
            cydaw::base::Array<cydaw::base::Value> ports;
            ports.add(input->name);
            content.getDynamicObject()->setProperty("ports", ports);
        }
        Text error;
        const auto id = profiles.save(Text::fromUTF8(device.name.c_str()), content, error);
        learnStatus = id.empty() ? error : ui::Ls("Profil enregistr\xc3\xa9 : ", "Profile saved: ") + Text::fromUTF8(device.name.c_str());
    }
    ui::tooltip(L("Proposé quand un appareil du même nom est branché", "Proposed when hardware of the same name is plugged in"));
    if (ImGui::MenuItem(L("Exporter…", "Export…"))) {
        const auto id = device.id;
        chooser = std::make_unique<cydaw::base::FileDialog>(
            ui::Ls("Exporter le p\xc3\xa9riph\xc3\xa9rique", "Export the device"),
            cydaw::base::File::getSpecialLocation(cydaw::base::File::userDocumentsDirectory)
                .getChildFile(cydaw::base::File::createLegalFileName(Text::fromUTF8(device.name.c_str())) + ".json"),
            "*.json");
        chooser->launchAsync(cydaw::base::FileDialogFlags::saveMode | cydaw::base::FileDialogFlags::canSelectFiles
                                 | cydaw::base::FileDialogFlags::warnAboutOverwriting,
                             [this, id](const cydaw::base::FileDialog& dialog) {
                                 const auto file = dialog.getResult();
                                 const auto* found = router.findDevice(id);
                                 if (file == cydaw::base::File {} || found == nullptr)
                                     return;
                                 learnStatus = writeReadable(file.withFileExtension("json"), portable(*found))
                                                   ? ui::Ls("Export\xc3\xa9 : ", "Exported: ") + file.getFileName()
                                                   : ui::Ls("Fichier impossible \xc3\xa0 \xc3\xa9""crire.", "The file cannot be written.");
                                 host.wake(3);
                             });
    }
    ui::tooltip(L("Un fichier avec ses règles et ses assignations, pour un autre ordinateur ou une autre personne",
                  "A file with its rules and assignments, for another computer or somebody else"));
}

// ---- Surfaces -------------------------------------------------------------------------------------------

void Controllers::Impl::drawProtocol(control::VirtualDevice& device, const float label)
{
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(theme::vec(theme::palette().textDim), "%s", L("Protocole", "Protocol"));
    ImGui::SameLine(label);
    const char* names[] { L("Ses contrôles, un par un", "Its controls, one by one"), "Mackie Control",
                          L("Mackie Control, extension (8 tranches de plus)", "Mackie Control, extender (8 more strips)") };
    const char* keys[] { "", "mackie", "mackie-xt" };
    auto index = device.protocol == "mackie" ? 1 : device.protocol == "mackie-xt" ? 2 : 0;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + dp(14.0f));
    ImGui::SetNextItemWidth(dp(330.0f));
    if (ImGui::Combo("##protocol", &index, names, 3))
        setProtocol(device, keys[index]);
    ui::tooltip(L("Une surface à faders motorisés réglée sur Mackie Control montre et pilote les pistes toute seule",
                  "A motor fader surface set to Mackie Control shows and drives the tracks by itself"));
}

void Controllers::Impl::drawSurface(control::VirtualDevice& device)
{
    const auto& p = theme::palette();
    const auto strips = surfaces.strips(device.id);
    if (strips.empty())
        return;
    const auto state = surfaces.state();
    const auto line = ImGui::GetTextLineHeight();
    const auto at = ImGui::GetCursorScreenPos();
    const auto width = ImGui::GetContentRegionAvail().x;
    const auto height = line * 3.0f + dp(74.0f);
    auto* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(at, ImVec2(at.x + width, at.y + height), p.bg1, dp(6.0f));
    // The strips as the surface shows them: what the V-Pot turns, the track,
    // its fader.
    const auto column = std::min(dp(124.0f), (width - dp(16.0f)) / static_cast<float>(strips.size()));
    const auto left = at.x + (width - column * static_cast<float>(strips.size())) * 0.5f;
    for (std::size_t index = 0; index < strips.size(); ++index) {
        const auto& strip = strips[index];
        const auto x = left + column * static_cast<float>(index);
        const auto used = strip.track.isNotEmpty() || strip.turned.isNotEmpty();
        const auto centre = ImVec2(x + column * 0.5f, at.y + dp(24.0f));
        const auto radius = dp(14.0f);
        constexpr auto from = 2.356f, course = 4.712f;
        list->PathArcTo(centre, radius, from, from + course, 28);
        list->PathStroke(p.bg4, dp(3.0f));
        if (strip.turned.isNotEmpty()) {
            const auto place = from + course * static_cast<float>(std::clamp(strip.place, 0.0, 1.0));
            list->PathArcTo(centre, radius, from, std::max(from + 0.01f, place), 28);
            list->PathStroke(p.accent, dp(3.0f));
        }
        auto y = at.y + dp(44.0f);
        centred(list, x + dp(4.0f), y, column - dp(8.0f), p.textDim, strip.turned.isNotEmpty() ? strip.turned + " " + strip.value : Text());
        y += line + dp(4.0f);
        const auto top = y + dp(3.0f);
        list->AddRectFilled(ImVec2(x + dp(10.0f), top), ImVec2(x + column - dp(10.0f), top + dp(6.0f)), p.bg4, dp(3.0f));
        if (used)
            list->AddRectFilled(ImVec2(x + dp(10.0f), top),
                                ImVec2(x + dp(10.0f) + (column - dp(20.0f)) * static_cast<float>(std::clamp(strip.fader, 0.0, 1.0)), top + dp(6.0f)),
                                p.play, dp(3.0f));
        y += dp(13.0f);
        centred(list, x + dp(4.0f), y, column - dp(8.0f), used ? p.text : p.textDim, strip.track.isNotEmpty() ? strip.track : Text("-"));
    }
    auto what = state.turns == ControlSurfaces::Turns::devices
                    ? ui::Ls("V-Pots : r\xc3\xa9glages des modules de la piste s\xc3\xa9lectionn\xc3\xa9""e, page ", "V-Pots: the selected track's module settings, page ")
                          + Text(state.page + 1) + " / " + Text(state.pages)
                    : ui::Ls("V-Pots : panoramiques", "V-Pots: pans");
    if (state.flipped)
        what << Text::fromUTF8(" \xc2\xb7 FLIP");
    centred(list, at.x, at.y + height - line - dp(5.0f), width, p.textDim, what);
    ImGui::Dummy(ImVec2(width, height));
}

} // namespace cydaw::v2
