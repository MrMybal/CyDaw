#pragma once

#include <cydaw/base/FileDialog.h>

#include <imgui.h>

#include <functional>
#include <memory>
#include <string>

#include "Icons.h"
#include "MissingFiles.h"
#include "Theme.h"
#include "Widgets.h"

// The « Fichiers manquants » window: what the open project names and could
// not be brought back, each with what can be done about it. Opened by
// itself after a project that lacks something, and from the menu.

namespace cydaw::v2 {

class MissingFilesView final {
public:
    using Notify = std::function<void(const cydaw::base::Text&, bool)>;

    MissingFilesView(MissingFiles& missing, Studio& studio, Notify notify)
        : missing_(missing), studio_(studio), notify_(std::move(notify))
    {
    }

    void open() noexcept { open_ = true; }
    void close() noexcept { open_ = false; }
    [[nodiscard]] bool isOpen() const noexcept { return open_; }

    void draw()
    {
        using ui::dp;
        using ui::L;
        if (!open_)
            return;
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(dp(820.0f), dp(520.0f)), ImGuiCond_Appearing);
        ImGui::SetNextWindowSizeConstraints(ImVec2(dp(560.0f), dp(300.0f)), ImVec2(FLT_MAX, FLT_MAX));
        const std::string title = std::string(L("Fichiers manquants", "Missing files")) + "###missingFiles";
        if (ImGui::Begin(title.c_str(), &open_, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
            content();
        ImGui::End();
    }

private:
    void content()
    {
        using ui::dp;
        using ui::L;
        const auto sounds = missing_.audio();
        const auto plugins = missing_.plugins();
        const auto servers = studio_.refusedHosts();
        if (sounds.empty() && plugins.empty() && servers.empty()) {
            ui::emptyState(L("Rien ne manque", "Nothing is missing"),
                           L("Tous les sons et plug-ins du projet sont chargés.", "Every sound and plug-in of the project is loaded."));
            return;
        }
        ImGui::TextWrapped("%s", L("Ces éléments restent à leur place dans le projet, avec leurs réglages. Ils sont silencieux tant qu'ils ne "
                                   "sont pas retrouvés, et le projet peut être enregistré sans les perdre.",
                                   "These stay in their place in the project, with their settings. They are silent until they are found, and "
                                   "the project can be saved without losing them."));
        ImGui::Spacing();
        ImGui::BeginDisabled(missing_.searching() || sounds.empty());
        if (ui::primaryButton(L("Chercher dans un dossier…", "Search in a folder…")))
            choose(L("Dossier où chercher les sons", "Folder to search for the sounds"), {}, {},
                   cydaw::base::FileDialogFlags::openMode | cydaw::base::FileDialogFlags::canSelectDirectories,
                   [this](const cydaw::base::File& folder) {
                       if (!missing_.search(folder))
                           notify_(ui::Ls("Dossier illisible : ", "Unreadable folder: ") + folder.getFullPathName(), true);
                   });
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(L("Réessayer", "Try again"))) {
            const auto back = missing_.retry();
            notify_(back != 0 ? cydaw::base::Text(static_cast<int>(back)) + ui::Ls(" élément(s) retrouvé(s)", " item(s) found")
                              : ui::Ls("Rien de plus n'a été retrouvé", "Nothing more was found"), false);
        }
        if (missing_.searching()) {
            ImGui::SameLine();
            if (ImGui::Button(L("Arrêter", "Stop")))
                missing_.stopSearch();
            ImGui::SameLine();
            ImGui::TextDisabled("%s %d", L("Fichiers parcourus :", "Files looked at:"), missing_.seen());
        }
        ImGui::Spacing();
        if (ImGui::BeginChild("##missingList")) {
            if (!servers.empty())
                serverRows(servers);
            if (!sounds.empty())
                soundRows(sounds);
            if (!plugins.empty())
                pluginRows(plugins);
        }
        ImGui::EndChild();
    }

    void serverRows(const std::vector<std::string>& servers)
    {
        using ui::L;
        ui::sectionTitle(L("Serveurs réseau", "Network servers"));
        ImGui::TextWrapped("%s", L("Le projet cite des fichiers sur ces serveurs. Les ouvrir leur envoie votre identité Windows : "
                                   "n'autorisez que ceux que vous connaissez.",
                                   "The project names files on these servers. Opening them sends your Windows identity: allow only those you know."));
        for (const auto& server : servers) {
            ImGui::PushID(server.c_str());
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(server.c_str());
            sameLineRight(1);
            if (ImGui::Button(L("Autoriser", "Allow"), buttonSize()))
                missing_.allowServer(server);
            ImGui::PopID();
        }
        ImGui::Spacing();
    }

    void soundRows(const std::vector<cydaw::base::File>& sounds)
    {
        using ui::L;
        ui::sectionTitle(L("Sons", "Sounds"));
        for (const auto& file : sounds) {
            const auto path = file.getFullPathName();
            ImGui::PushID(path.toRawUTF8());
            names(file.getFileName(), file.getParentDirectory().getFullPathName(), 1);
            sameLineRight(1);
            if (ImGui::Button(L("Localiser…", "Locate…"), buttonSize()))
                choose(L("Localiser le son", "Locate the sound"), file.getFileName(), "*.wav;*.wave;*.flac;*.aif;*.aiff;*.ogg;*.opus;*.mp3;*.w64;*.m4a;*.aac;*.caf;*.au",
                       cydaw::base::FileDialogFlags::openMode | cydaw::base::FileDialogFlags::canSelectFiles,
                       [this, file](const cydaw::base::File& found) {
                           const auto back = missing_.locate(file, found);
                           notify_(back != 0 ? cydaw::base::Text(static_cast<int>(back)) + ui::Ls(" son(s) retrouvé(s)", " sound(s) found")
                                             : ui::Ls("Ce fichier ne s'ouvre pas : ", "This file does not open: ") + found.getFileName(), back == 0);
                       });
            ImGui::PopID();
        }
        ImGui::Spacing();
    }

    void pluginRows(const std::vector<MissingFiles::Plugin>& plugins)
    {
        using ui::L;
        using Offline = MissingFiles::Offline;
        ui::sectionTitle(L("Plug-ins", "Plug-ins"));
        std::function<void()> then;
        for (std::size_t index = 0; index < plugins.size(); ++index) {
            const auto& plugin = plugins[index];
            ImGui::PushID(static_cast<int>(index));
            const auto refused = plugin.reason == Offline::stateRefused;
            const auto buttons = refused ? 2 : plugin.reason == Offline::notAllowed ? 1 : 2;
            names(plugin.name + " · " + studio_.trackName(plugin.track), plugin.status + "  " + plugin.file.getFullPathName(), buttons);
            sameLineRight(buttons);
            if (plugin.reason == Offline::notAllowed) {
                if (ImGui::Button(L("Autoriser", "Allow"), buttonSize()))
                    then = [this, plugin] { started(missing_.start(plugin), plugin); };
                ui::tooltip(L("Un plug-in est un programme : n'autorisez que ceux dont vous connaissez l'origine.",
                              "A plug-in is a program: allow only those whose origin you know."));
            } else {
                if (ImGui::Button(L("Réessayer", "Try again"), buttonSize()))
                    then = [this, plugin] { started(missing_.start(plugin), plugin); };
                ImGui::SameLine();
                if (refused) {
                    if (ImGui::Button(L("Sans réglages", "No settings"), buttonSize()))
                        ImGui::OpenPopup("##without");
                    ui::tooltip(L("Le charge avec ses réglages d'origine : ceux du projet sont perdus.",
                                  "Loads it with its default settings: the project's are lost."));
                } else if (ImGui::Button(L("Localiser…", "Locate…"), buttonSize())) {
                    choose(L("Localiser le plug-in", "Locate the plug-in"), plugin.file.getFileName(), "*.vst3;*.clap;*.lv2;*.jsfx;*.cyplugin",
                           cydaw::base::FileDialogFlags::openMode | cydaw::base::FileDialogFlags::canSelectFiles,
                           [this, plugin](const cydaw::base::File& found) { started(missing_.start(plugin, found), plugin); });
                }
            }
            if (ImGui::BeginPopup("##without")) {
                ImGui::TextUnformatted(L("Les réglages gardés par le projet seront perdus.", "The settings kept by the project will be lost."));
                if (ImGui::Button(L("Charger sans ses réglages", "Load without its settings"))) {
                    then = [this, plugin] { started(missing_.start(plugin, {}, false), plugin); };
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
        if (then)
            then();
    }

    void started(const cydaw::base::Result& result, const MissingFiles::Plugin& plugin)
    {
        notify_(result.wasOk() ? plugin.name + ui::Ls(" : chargé", ": loaded") : plugin.name + " : " + result.getErrorMessage(), result.failed());
    }

    [[nodiscard]] static ImVec2 buttonSize() { return ImVec2(ui::dp(116.0f), 0.0f); }

    [[nodiscard]] static float buttonsWidth(const int count)
    {
        return static_cast<float>(count) * buttonSize().x + static_cast<float>(count - 1) * ImGui::GetStyle().ItemSpacing.x;
    }

    static void sameLineRight(const int count)
    {
        ImGui::SameLine(ImGui::GetContentRegionMax().x - buttonsWidth(count));
    }

    // A name, and under it where it was, cut before the buttons; whole in a tooltip.
    static void names(const cydaw::base::Text& name, const cydaw::base::Text& detail, const int buttons)
    {
        const auto width = ImGui::GetContentRegionAvail().x - buttonsWidth(buttons) - ui::dp(12.0f);
        const auto origin = ImGui::GetCursorScreenPos();
        const auto line = ImGui::GetTextLineHeight();
        auto* list = ImGui::GetWindowDrawList();
        ui::clippedText(list, origin, width, ImGui::GetColorU32(ImGuiCol_Text), name.toRawUTF8());
        ui::clippedText(list, ImVec2(origin.x, origin.y + line), width, ImGui::GetColorU32(ImGuiCol_TextDisabled), detail.toRawUTF8());
        ImGui::Dummy(ImVec2(width, line * 2.0f + ui::dp(6.0f)));
        ui::tooltip(detail.toRawUTF8());
    }

    void choose(const char* title, const cydaw::base::Text& name, const cydaw::base::Text& filter, const int flags,
                std::function<void(const cydaw::base::File&)> then)
    {
        const auto folder = studio_.projectFile() == cydaw::base::File {} ? cydaw::base::File {} : studio_.projectFile().getParentDirectory();
        chooser_ = std::make_unique<cydaw::base::FileDialog>(title, name.isNotEmpty() && folder != cydaw::base::File {} ? folder.getChildFile(name) : folder,
                                                             filter);
        chooser_->launchAsync(flags, [then = std::move(then)](const cydaw::base::FileDialog& chooser) {
            if (const auto file = chooser.getResult(); file != cydaw::base::File {})
                then(file);
        });
    }

    MissingFiles& missing_;
    Studio& studio_;
    Notify notify_;
    std::unique_ptr<cydaw::base::FileDialog> chooser_;
    bool open_ {};
};

} // namespace cydaw::v2
