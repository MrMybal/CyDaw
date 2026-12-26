#include <cydaw/base/Text.h>
#include "PresetMenu.h"

#include "Icons.h"
#include "LibraryTaxonomy.h"
#include "Theme.h"
#include "Widgets.h"

#include <imgui.h>

#include <algorithm>
#include <cstring>

namespace cydaw::v2 {

using ui::dp;
using ui::L;

PresetMenu::PresetMenu(DeviceHost& studio, UiState& state) : studio_(studio), state_(state) {}

void PresetMenu::report(const cydaw::base::Text& text, const bool error)
{
    if (text.isEmpty())
        return;
    state_.status = text;
    state_.statusIsError = error;
    state_.statusTime = ImGui::GetTime();
}

void PresetMenu::open(const char* id, const PresetHolder& holder, const Capture& capture, const Programs* programs)
{
    refresh(holder, true);
    branch_.clear();
    favouritesOnly_ = false;
    before_ = capture ? capture() : cydaw::base::Value();
    beforeName_ = studio_.presetName(holder.key);
    tried_ = false;
    saving_ = false;
    scrollToCurrent_ = true;
    search_[0] = '\0';
    programNames_.clear();
    programCurrent_ = -1;
    if (programs != nullptr && programs->list)
        (void) programs->list(programNames_, programCurrent_);
    // One program without a name is no list.
    if (programNames_.size() == 1 && programNames_[0].trim().isEmpty())
        programNames_.clear();
    // The name field starts with the current preset's name.
    const auto current = studio_.presetName(holder.key);
    std::memset(name_, 0, sizeof(name_));
    current.copyToUTF8(name_, sizeof(name_));
    renaming_.clear();
    removing_.clear();
    ImGui::OpenPopup(id);
}

bool PresetMenu::load(const presets::Entry& entry, const PresetHolder& holder, const Apply& apply)
{
    cydaw::base::Text error;
    const auto state = presets::read(entry, holder.kind, error);
    if (!state.isObject() || !apply(state, error)) {
        report(error, true);
        return false;
    }
    studio_.setPresetName(holder.key, entry.name);
    loadedFactory_[holder.key] = entry.factory;
    tried_ = before_.isObject();
    report(ui::Ls("Préréglage : ", "Preset: ") + entry.name, false);
    return true;
}

void PresetMenu::step(const int direction, const PresetHolder& holder, const Apply& apply, const bool shown)
{
    refresh(holder, !shown);
    std::vector<presets::Entry> entries;
    for (std::size_t at = 0; at < entries_.size(); ++at)
        if (!shown || (shows(at) && (!favouritesOnly_ || state_.libraryHooks.favourite(favouriteId(entries_[at], holder)))))
            entries.push_back(entries_[at]);
    if (shown && entries.empty())
        return;
    scrollToCurrent_ = true;
    if (entries.empty()) {
        report(ui::Ls("Aucun préréglage pour l'instant", "No preset yet"), false);
        return;
    }
    const auto current = studio_.presetName(holder.key);
    // One of the person's may have the name of one of CyDAW's: the one loaded.
    const auto loaded = loadedFactory_.find(holder.key);
    const auto factory = loaded != loadedFactory_.end() && loaded->second;
    auto index = -1;
    for (std::size_t at = 0; at < entries.size(); ++at)
        if (entries[at].name == current && (index < 0 || entries[at].factory == factory))
            index = static_cast<int>(at);
    const auto count = static_cast<int>(entries.size());
    index = index < 0 ? (direction > 0 ? 0 : count - 1) : ((index + direction) % count + count) % count;
    (void) load(entries[static_cast<std::size_t>(index)], holder, apply);
}

void PresetMenu::button(const char* id, const PresetHolder& holder, const Capture& capture, const Apply& apply,
                        const ImVec2 size, const Programs* programs, const char* what)
{
    const auto current = studio_.presetName(holder.key);
    const auto tip = what != nullptr ? cydaw::base::Text::fromUTF8(what) + (current.isNotEmpty() ? cydaw::base::Text::fromUTF8(" \xe2\x80\x94 ") + current
                                                                                            : cydaw::base::Text())
                     : current.isNotEmpty() ? ui::Ls("Préréglages — ", "Presets — ") + current
                                            : ui::Ls("Préréglages : en charger, enregistrer celui-ci", "Presets: load one, save this one");
    ImGui::PushID(id);
    if (ui::iconButton(icon::presets, tip.toRawUTF8(), current.isNotEmpty(), theme::palette().accent, size))
        open("##presets", holder, capture, programs);
    ui::recordSpot("presets-open:" + holder.target.toStdString());
    popup("##presets", holder, capture, apply, programs);
    ImGui::PopID();
}

void PresetMenu::bar(const char* id, const PresetHolder& holder, const Capture& capture, const Apply& apply,
                     const float width, const Programs* programs)
{
    ImGui::PushID(id);
    const auto& p = theme::palette();
    const ImVec2 small(dp(22.0f), 0.0f);
    if (ImGui::Button(icon::chevronLeft, small))
        step(-1, holder, apply);
    ui::tooltip(L("Préréglage précédent", "Previous preset"));
    ImGui::SameLine(0.0f, dp(2.0f));
    const auto current = studio_.presetName(holder.key);
    const auto label = (current.isNotEmpty() ? current : cydaw::base::Text(ui::Ls("(aucun préréglage)", "(no preset)"))) + "##current";
    ImGui::PushStyleColor(ImGuiCol_Text, theme::vec(current.isNotEmpty() ? p.text : p.textFaint));
    if (ImGui::Button(label.toRawUTF8(), ImVec2(std::max(dp(80.0f), width - dp(76.0f)), 0.0f)))
        open("##presets", holder, capture, programs);
    ui::recordSpot("presets-open:" + holder.target.toStdString());
    ImGui::PopStyleColor();
    ui::tooltip(L("La liste des préréglages", "The presets' list"));
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ImGui::Button(icon::chevronRight, small))
        step(1, holder, apply);
    ui::tooltip(L("Préréglage suivant", "Next preset"));
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ImGui::Button(icon::save, small)) {
        open("##presets", holder, capture, programs);
        saving_ = true;
    }
    ui::tooltip(L("Enregistrer ces réglages comme préréglage", "Save these settings as a preset"));
    popup("##presets", holder, capture, apply, programs);
    ImGui::PopID();
}

void PresetMenu::refresh(const PresetHolder& holder, const bool force)
{
    const auto what = holder.kind + "/" + holder.target;
    if (!force && what == entriesOf_ && generation_ == presets::generation() && ImGui::GetTime() - readAt_ < 10.0)
        return;
    entriesOf_ = what;
    generation_ = presets::generation();
    readAt_ = ImGui::GetTime();
    entries_ = presets::list(holder.kind, holder.target);
    branches_.clear();
    // An effect's are all of one kind: no category to choose.
    const auto sorted = holder.kind == "device" && library::playsNotes(holder.target);
    for (const auto& entry : entries_)
        branches_.push_back(sorted ? library::presetBranch(holder.target, entry.name) : cydaw::base::Text());
}

std::string PresetMenu::favouriteId(const presets::Entry& entry, const PresetHolder& holder) const
{
    // The library's own names for them (LibraryCatalog).
    if (holder.kind == "device")
        return (entry.factory ? "preset:" : "mypreset:") + holder.target.toStdString() + "/" + entry.name.toStdString();
    if (holder.kind == "chain")
        return "mychain:" + holder.target.toStdString() + "/" + entry.name.toStdString();
    return {};
}

bool PresetMenu::shows(const std::size_t entry) const
{
    if (branch_.isNotEmpty() && branches_[entry] != branch_)
        return false;
    const auto filter = cydaw::base::Text::fromUTF8(search_).trim();
    return filter.isEmpty() || entries_[entry].name.containsIgnoreCase(filter);
}

void PresetMenu::popup(const char* id, const PresetHolder& holder, const Capture& capture, const Apply& apply,
                       const Programs* programs)
{
    ImGui::SetNextWindowSizeConstraints(ImVec2(dp(340.0f), 0.0f), ImVec2(dp(420.0f), dp(620.0f)));
    if (!ImGui::BeginPopup(id))
        return;
    const auto& p = theme::palette();
    refresh(holder, false);
    const auto current = studio_.presetName(holder.key);
    const auto& hooks = state_.libraryHooks;
    const auto stars = hooks.favourite != nullptr && !favouriteId({}, holder).empty();

    // ---- The search, the categories
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    const auto count = static_cast<int>(entries_.size());
    const auto hint = count > 0 ? ui::Ls("Chercher dans les ", "Search the ") + cydaw::base::Text(count) + ui::Ls(" préréglages", " presets")
                                : ui::Ls("Aucun préréglage pour l'instant", "No preset yet");
    ImGui::SetNextItemWidth(-dp(56.0f));
    if (ImGui::InputTextWithHint("##presetSearch", hint.toRawUTF8(), search_, sizeof(search_))) {
        renaming_.clear();
        removing_.clear();
    }
    const auto typing = ImGui::IsItemActive();
    if (typing)
        ImGui::SetNavCursorVisible(false);
    ui::recordSpot("presets:search");
    const ImVec2 small(dp(24.0f), 0.0f);
    ImGui::SameLine(0.0f, dp(4.0f));
    if (ImGui::Button(icon::chevronLeft, small))
        step(-1, holder, apply, true);
    ui::tooltip(L("Le précédent (flèche haut)", "The previous one (up arrow)"));
    ImGui::SameLine(0.0f, dp(4.0f));
    if (ImGui::Button(icon::chevronRight, small))
        step(1, holder, apply, true);
    ui::tooltip(L("Le suivant (flèche bas)", "The next one (down arrow)"));
    if (typing || !ImGui::GetIO().WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
            step(1, holder, apply, true);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))
            step(-1, holder, apply, true);
    }
    // One word each, on as many lines as it takes.
    std::vector<std::pair<const library::Branch*, int>> kinds;
    for (const auto& branch : library::branches(library::Kind::preset))
        if (const auto number = static_cast<int>(std::count(branches_.begin(), branches_.end(), cydaw::base::Text(branch.key))); number > 0)
            kinds.emplace_back(&branch, number);
    if (kinds.size() > 1 || stars) {
        const auto right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(dp(7.0f), dp(2.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(4.0f), dp(4.0f)));
        const auto chip = [&](const char* key, const cydaw::base::Text& label, const bool on) {
            auto lit = on;
            ImGui::PushID(key);
            const auto pressed = ui::toggle(label.toRawUTF8(), &lit, p.accent, ImVec2(0.0f, 0.0f));
            ImGui::PopID();
            ui::recordSpot(std::string("presets-kind:") + key);
            return pressed;
        };
        const auto next = [&](const cydaw::base::Text& label) {
            const auto width = ImGui::CalcTextSize(label.toRawUTF8()).x + dp(14.0f);
            if (ImGui::GetItemRectMax().x + dp(4.0f) + width < right)
                ImGui::SameLine();
        };
        if (chip("all", ui::Ls("Tous", "All"), branch_.isEmpty() && !favouritesOnly_)) {
            branch_.clear();
            favouritesOnly_ = false;
        }
        if (stars) {
            next(icon::starFill);
            if (chip("favourites", cydaw::base::Text::fromUTF8(icon::starFill), favouritesOnly_))
                favouritesOnly_ = !favouritesOnly_;
            ui::tooltip(L("Favoris", "Favourites"));
        }
        if (kinds.size() > 1)
            for (const auto& [branch, number] : kinds) {
                const auto label = ui::Ls(branch->french, branch->english) + "  " + cydaw::base::Text(number);
                next(label);
                if (chip(branch->key, label, branch_ == branch->key))
                    branch_ = branch_ == branch->key ? cydaw::base::Text() : cydaw::base::Text(branch->key);
            }
        ImGui::PopStyleVar(2);
    }
    ImGui::Separator();

    // The plug-in's own programs.
    if (!programNames_.isEmpty() && programs != nullptr && programs->select) {
        ImGui::TextColored(theme::vec(p.textFaint), "%s", programs->heading != nullptr ? programs->heading : L("DU PLUG-IN", "THE PLUG-IN'S"));
        const auto filter = cydaw::base::Text::fromUTF8(search_).trim();
        ImGui::BeginChild("##programList", ImVec2(0.0f, std::min(dp(200.0f), dp(24.0f) * static_cast<float>(programNames_.size())
                                                                                   + dp(8.0f))));
        for (int index = 0; index < programNames_.size(); ++index) {
            const auto name = programNames_[index].trim().isNotEmpty() ? programNames_[index]
                                                                        : ui::Ls("Programme ", "Program ") + cydaw::base::Text(index + 1);
            if (filter.isNotEmpty() && !name.containsIgnoreCase(filter))
                continue;
            ImGui::PushID(index);
            if (ImGui::Selectable(name.toRawUTF8(), index == programCurrent_, ImGuiSelectableFlags_NoAutoClosePopups)) {
                cydaw::base::Text error;
                if (programs->select(index, error)) {
                    programCurrent_ = index;
                    tried_ = true;
                    studio_.setPresetName(holder.key, name);
                    report((programs->heading != nullptr ? ui::Ls("Chargé : ", "Loaded: ") : ui::Ls("Programme : ", "Program: ")) + name,
                           false);
                } else {
                    report(error, true);
                }
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::Separator();
    }

    if (entries_.empty())
        ImGui::TextColored(theme::vec(p.textFaint), "%s",
                           L("Aucun préréglage : enregistrez ces réglages ci-dessous.",
                             "No preset: save these settings below."));
    ImGui::BeginChild("##presetList", ImVec2(0.0f, std::min(dp(330.0f), dp(25.0f) * static_cast<float>(entries_.size()) + dp(30.0f))));
    auto shownFactory = false;
    auto shownOwn = false;
    for (std::size_t at = 0; at < entries_.size(); ++at) {
        const auto entry = entries_[at];
        const auto star = stars && hooks.favourite(favouriteId(entry, holder));
        if (!shows(at) || (favouritesOnly_ && !star))
            continue;
        if (entry.factory && !shownFactory) {
            shownFactory = true;
            ImGui::TextColored(theme::vec(p.textFaint), "%s", L("DE CYDAW", "CYDAW'S"));
        }
        if (!entry.factory && !shownOwn) {
            shownOwn = true;
            ImGui::TextColored(theme::vec(p.textFaint), "%s", L("LES VÔTRES", "YOURS"));
        }
        ImGui::PushID(entry.file.getFullPathName().toRawUTF8());
        if (renaming_ == entry.file.getFullPathName()) {
            ImGui::SetNextItemWidth(-dp(60.0f));
            const auto done = ImGui::InputText("##rename", newName_, sizeof(newName_), ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            if (done || ImGui::Button("OK")) {
                cydaw::base::Text error;
                const auto name = cydaw::base::Text::fromUTF8(newName_).trim();
                if (presets::rename(entry, name, error)) {
                    if (current == entry.name)
                        studio_.setPresetName(holder.key, name);
                    renaming_.clear();
                } else {
                    report(error, true);
                }
            }
        } else if (removing_ == entry.file.getFullPathName()) {
            ImGui::TextColored(theme::vec(p.record), "%s", (ui::Ls("Supprimer « ", "Remove \"") + entry.name + ui::Ls(" » ?", "\"?")).toRawUTF8());
            ImGui::SameLine();
            if (ImGui::SmallButton(L("Supprimer", "Remove"))) {
                cydaw::base::Text error;
                if (!presets::remove(entry, error))
                    report(error, true);
                else if (current == entry.name)
                    studio_.setPresetName(holder.key, {});
                removing_.clear();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(L("Non", "No")))
                removing_.clear();
        } else {
            if (stars) {
                ImGui::PushStyleColor(ImGuiCol_Text, star ? p.accent : p.textFaint);
                ImGui::TextUnformatted(star ? icon::starFill : icon::star);
                ImGui::PopStyleColor();
                if (ImGui::IsItemClicked())
                    hooks.setFavourite(favouriteId(entry, holder), !star);
                ImGui::SameLine(dp(20.0f));
            }
            const auto chosen = entry.name == current;
            if (ImGui::Selectable(entry.name.toRawUTF8(), chosen, ImGuiSelectableFlags_NoAutoClosePopups | ImGuiSelectableFlags_AllowDoubleClick)) {
                // The second click of a double click: kept, the list closed.
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    ImGui::CloseCurrentPopup();
                else
                    (void) load(entry, holder, apply);
            }
            ui::recordSpot("preset:" + entry.name.toStdString());
            if (chosen && scrollToCurrent_) {
                ImGui::SetScrollHereY(0.4f);
                scrollToCurrent_ = false;
            }
            if (!entry.factory && ImGui::BeginPopupContextItem("##presetItem")) {
                if (ImGui::MenuItem(L("Renommer", "Rename"))) {
                    renaming_ = entry.file.getFullPathName();
                    std::memset(newName_, 0, sizeof(newName_));
                    entry.name.copyToUTF8(newName_, sizeof(newName_));
                }
                if (ImGui::MenuItem(L("Remplacer par les réglages actuels", "Replace with the current settings"))) {
                    cydaw::base::Text error;
                    if (presets::save(holder.kind, holder.target, entry.name, capture(), error))
                        studio_.setPresetName(holder.key, entry.name);
                    else
                        report(error, true);
                }
                if (ImGui::MenuItem(L("Supprimer…", "Remove…")))
                    removing_ = entry.file.getFullPathName();
                if (ImGui::MenuItem(L("Afficher dans le dossier", "Show in its folder")))
                    entry.file.revealToUser();
                ImGui::EndPopup();
            }
        }
        ImGui::PopID();
    }
    if (!shownFactory && !shownOwn && !entries_.empty()) {
        ImGui::TextColored(theme::vec(p.textFaint), "%s", L("Rien ne correspond.", "Nothing matches."));
        if (ImGui::Button(L("Tout montrer", "Show all"))) {
            search_[0] = '\0';
            branch_.clear();
            favouritesOnly_ = false;
        }
    }
    ImGui::EndChild();
    ImGui::Separator();

    // ---- What was there, kept until the list closes
    if (tried_) {
        const auto back = ui::Ls("Revenir à ", "Back to ") + (beforeName_.isNotEmpty() ? beforeName_ : ui::Ls("ce qu'il y avait", "what was there"))
                          + ui::Ls("  (Échap)", "  (Escape)");
        const auto escaped = ImGui::IsKeyPressed(ImGuiKey_Escape, false) && renaming_.isEmpty();
        if (ImGui::Button(back.toRawUTF8(), ImVec2(-1.0f, 0.0f)) || escaped) {
            cydaw::base::Text error;
            if (apply(before_, error)) {
                studio_.setPresetName(holder.key, beforeName_);
                report(ui::Ls("Réglages d'avant remis", "The settings before put back"), false);
            } else {
                report(error, true);
            }
            tried_ = false;
            if (escaped)
                ImGui::CloseCurrentPopup();
        }
        ui::recordSpot("presets:back");
    }
    // Saving the current settings: its field once asked.
    if (!saving_) {
        if (ImGui::Button(L("Enregistrer sous…", "Save as…"))) {
            saving_ = true;
            ImGui::SetKeyboardFocusHere();
        }
        ui::recordSpot("presets:save");
        if (hooks.showPresets && holder.kind == "device") {
            ImGui::SameLine();
            if (ImGui::Button(L("Voir dans la bibliothèque", "See in the library"))) {
                hooks.showPresets(holder.target);
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(L("Dossier", "Folder"))) {
            const auto folder = presets::userFolder(holder.kind, holder.target);
            (void) folder.createDirectory();
            (void) folder.startAsProcess();
        }
        ui::tooltip(L("Ouvrir le dossier des préréglages", "Open the presets' folder"));
    } else {
        ImGui::SetNextItemWidth(-dp(100.0f));
        const auto entered = ImGui::InputTextWithHint("##presetName", L("Nom du préréglage", "Preset name"), name_, sizeof(name_),
                                                      ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        const auto name = cydaw::base::Text::fromUTF8(name_).trim();
        // (Its file's name, not its own: "Warm pad" writes over "warm pad".)
        const auto replaces = presets::replaces(holder.kind, holder.target, name);
        ImGui::BeginDisabled(name.isEmpty());
        if (ui::primaryButton(replaces ? L("Remplacer", "Replace") : L("Enregistrer", "Save"), ImVec2(dp(92.0f), 0.0f)) || (entered && name.isNotEmpty())) {
            cydaw::base::Text error;
            if (presets::save(holder.kind, holder.target, name, capture(), error)) {
                studio_.setPresetName(holder.key, name);
                loadedFactory_[holder.key] = false;
                report(ui::Ls("Préréglage enregistré : ", "Preset saved: ") + name, false);
                saving_ = false;
                tried_ = false;
            } else {
                report(error, true);
            }
        }
        ImGui::EndDisabled();
    }
    ImGui::EndPopup();
}

} // namespace cydaw::v2
