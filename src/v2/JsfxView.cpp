#include <cydaw/base/Utilities.h>
#include <cydaw/base/Process.h>
#include <cydaw/base/FileDialog.h>
#include <cydaw/base/Thread.h>
#include <cydaw/base/File.h>
#include "JsfxView.h"
#include "PluginFiles.h"
#include "Theme.h"
#include "Widgets.h"
#include "WindowsPluginBridge.h"
#include <algorithm>
#include <imgui.h>
#include <imgui_internal.h>
namespace cydaw::v2
{
static std::vector<JsfxView *> &scriptEditors()
{
    static std::vector<JsfxView *> editors;
    return editors;
}

class JsfxView::Compiler final : public cydaw::base::Thread
{
  public:
    cydaw::base::File source, result;
    cydaw::base::Text message, compiled;
    bool success{};
    // Said by poll(), on the message thread: the translations are its own.
    enum class Failure { none, start, timeout, silent };
    Failure failure{};
    std::atomic<bool> done{};
    explicit Compiler(cydaw::base::File f)
        : cydaw::base::Thread("CyDAW JSFX compile"), source(std::move(f)),
          result(source.withFileExtension("diagnostics.json"))
    {
    }
    ~Compiler() override
    {
        signalThreadShouldExit();
        stopThread(3000);
        source.deleteFile();
        result.deleteFile();
    }
    void run() override
    {
        auto launch = app::WindowsPluginBridge::workerLaunchFor(source);
        auto args = launch.command;
        args.addArray({"--probe-plugin", source.getFullPathName(), "--output", result.getFullPathName()});
        cydaw::base::ChildProcess child;
        if (!launch.isValid() || !child.start(args, 0))
        {
            failure = Failure::start;
            message = launch.error;
            done = true;
            return;
        }
        double until = cydaw::base::Time::getMillisecondCounterHiRes() + 30000;
        while (child.isRunning() && !threadShouldExit() && cydaw::base::Time::getMillisecondCounterHiRes() < until)
            wait(20);
        if (child.isRunning())
        {
            child.kill();
            failure = Failure::timeout;
            done = true;
            return;
        }
        auto data = cydaw::base::JSON::parse(result);
        if (auto *list = data.getArray(); list && !list->isEmpty())
        {
            const auto &item = list->getFirst();
            if (item.hasProperty("error"))
                message = item.getProperty("error", {}).toString();
            else
            {
                success = true;
                message = item.getProperty("name", {}).toString() + " — " +
                          cydaw::base::Text(int(item.getProperty("inputs", 0))) + " → " +
                          cydaw::base::Text(int(item.getProperty("outputs", 0)));
            }
        }
        else
            failure = Failure::silent;
        done.store(true, std::memory_order_release);
    }
};
JsfxView::JsfxView(Studio &s, UiState &state) : studio_(s), state_(state)
{
    fresh();
    scriptEditors().push_back(this);
}
JsfxView::~JsfxView() { std::erase(scriptEditors(), this); }
bool JsfxView::askBeforeQuit(const std::function<void()> &next)
{
    for (auto *editor : scriptEditors())
        if (editor->changed_)
        {
            editor->state_.showJsfx = true;
            editor->quitting_ = true;
            editor->pending_ = [editor, next]
            {
                editor->changed_ = false;
                editor->quitting_ = false;
                if (!askBeforeQuit(next))
                    next();
            };
            return true;
        }
    return false;
}
bool JsfxView::askBeforeClosing(std::function<void()> next)
{
    if (!changed_)
        return false;
    state_.showJsfx = true;
    quitting_ = true;
    pending_ = [this, next = std::move(next)]
    {
        changed_ = false;
        quitting_ = false;
        next();
    };
    return true;
}
bool JsfxView::anyUnsaved()
{
    return std::any_of(scriptEditors().begin(), scriptEditors().end(), [](const auto *editor) { return editor->changed_; });
}
void JsfxView::drawQuitPrompts()
{
    for (auto *editor : scriptEditors())
        if (editor->quitting_)
            editor->draw();
}
void JsfxView::fresh()
{
    compiler_.reset();
    file_ = {};
    const char *text =
        "desc:CyDAW Gain\nauthor:CyDAW\n// Original template, MIT license.\nslider1:0<-60,12,0.1>Gain "
        "(dB)\nin_pin:Left\nin_pin:Right\nout_pin:Left\nout_pin:Right\n\n@slider\ngain = 10^(slider1 / "
        "20);\n\n@sample\nspl0 *= gain;\nspl1 *= gain;\n";
    code_.assign(text, text + std::strlen(text) + 1);
    code_.resize(std::max<size_t>(16384, code_.size()));
    changed_ = false;
    error_ = false;
    status_.clear();
}
void JsfxView::load(const cydaw::base::File &file)
{
    compiler_.reset();
    if (!file.existsAsFile() || file.getSize() > 8 * 1024 * 1024)
    {
        status_ = ui::Ls("Impossible d'ouvrir ce script (8 Mo au plus)", "Cannot open this script (8 MB at most)");
        error_ = true;
        return;
    }
    file_ = file;
    auto text = file.loadFileAsString().toStdString();
    code_.assign(text.begin(), text.end());
    code_.resize(std::max<size_t>(16384, text.size() + 4096));
    changed_ = false;
    status_ = file.getFullPathName();
    error_ = false;
}
bool JsfxView::save()
{
    if (file_ == cydaw::base::File())
    {
        choose(true);
        return false;
    }
    if (!file_.replaceWithText(cydaw::base::Text::fromUTF8(code_.data()), false, false, "\n"))
    {
        status_ = ui::Ls("Impossible d'écrire ", "Cannot write ") + file_.getFullPathName();
        error_ = true;
        return false;
    }
    changed_ = false;
    error_ = false;
    status_ = ui::Ls("Enregistré : ", "Saved: ") + file_.getFullPathName();
    return true;
}
void JsfxView::choose(bool saving)
{
    (void)plugin_files::scripts().createDirectory();
    chooser_ = std::make_unique<cydaw::base::FileDialog>(
        saving ? ui::Ls("Enregistrer le script JSFX", "Save the JSFX script")
               : ui::Ls("Ouvrir un script JSFX", "Open a JSFX script"),
        file_ == cydaw::base::File() ? plugin_files::scripts().getChildFile("CyDAW Gain.jsfx") : file_,
        saving ? "*.jsfx" : "*");
    chooser_->launchAsync(
        (saving ? cydaw::base::FileDialogFlags::saveMode | cydaw::base::FileDialogFlags::warnAboutOverwriting
                : cydaw::base::FileDialogFlags::openMode) |
            cydaw::base::FileDialogFlags::canSelectFiles,
        [this, saving](const cydaw::base::FileDialog &chooser)
        {
            auto file = chooser.getResult();
            if (file == cydaw::base::File())
                return;
            if (saving)
            {
                file_ = file.withAddedExtension("jsfx");
                if (save() && pending_)
                {
                    auto next = std::move(pending_);
                    pending_ = {};
                    next();
                }
            }
            else
                load(file);
        });
}
void JsfxView::request(std::function<void()> action)
{
    if (changed_)
        pending_ = std::move(action);
    else
        action();
}
void JsfxView::compile(bool apply, bool insert)
{
    if (compiler_ && !compiler_->done.load())
        return;
    if ((apply || insert) && file_ == cydaw::base::File())
    {
        status_ = ui::Ls("Enregistrez ce script avant de l'appliquer à une piste",
                         "Save this script before applying it to a track");
        error_ = true;
        choose(true);
        return;
    }
    auto folder = file_ == cydaw::base::File() ? plugin_files::scripts() : file_.getParentDirectory();
    if (!folder.createDirectory())
    {
        status_ = ui::Ls("Impossible de créer le dossier de compilation", "Cannot create the compiler's folder");
        error_ = true;
        return;
    }
    auto source = folder.getChildFile(".cydaw-jsfx-" + cydaw::base::Uuid().toString() + ".jsfx");
    if (!source.replaceWithText(cydaw::base::Text::fromUTF8(code_.data())))
    {
        status_ = ui::Ls("Impossible d'écrire la source à compiler", "Cannot write the source to compile");
        error_ = true;
        return;
    }
    compiler_ = std::make_unique<Compiler>(source);
    compiler_->compiled = cydaw::base::Text::fromUTF8(code_.data());
    applyAfterCompile_ = apply;
    insertAfterCompile_ = insert;
    status_ = ui::Ls("Compilation…", "Compiling…");
    error_ = false;
    compiler_->startThread();
}
void JsfxView::poll()
{
    if (!compiler_ || !compiler_->done.load(std::memory_order_acquire))
        return;
    auto &job = *compiler_;
    switch (job.failure)
    {
    case Compiler::Failure::start:
        status_ = ui::Ls("Le compilateur JSFX ne démarre pas : ", "Cannot start the JSFX compiler: ") + job.message;
        break;
    case Compiler::Failure::timeout:
        status_ = ui::Ls("La compilation JSFX a pris trop de temps", "The JSFX compilation timed out");
        break;
    case Compiler::Failure::silent:
        status_ = ui::Ls("Le compilateur JSFX n'a rien répondu", "The JSFX compiler returned no diagnostic");
        break;
    case Compiler::Failure::none:
        status_ = job.success ? job.message + ui::Ls(" canaux", " channels") : job.message;
        break;
    }
    error_ = !job.success;
    if (job.success && (applyAfterCompile_ || insertAfterCompile_))
    {
        if (job.compiled != cydaw::base::Text::fromUTF8(code_.data()))
        {
            status_ = ui::Ls("Le script a changé pendant la compilation : compilez-le de nouveau avant de l'appliquer",
                             "The source changed during compilation; compile again before applying");
            error_ = true;
        }
        else if (!file_.replaceWithText(job.compiled, false, false, "\n"))
        {
            status_ = ui::Ls("Impossible d'enregistrer le script compilé", "Cannot save the compiled source");
            error_ = true;
        }
        else
        {
            changed_ = false;
            auto track = state_.selectedTrack;
            if (!track || track->midi || track->master || track->isBus())
            {
                status_ = ui::Ls("Choisissez une piste audio où insérer ou recharger ce script",
                                 "Choose an audio track to insert or reload this JSFX");
                error_ = true;
            }
            else
            {
                bool found = false;
                auto plugins = studio_.engine().trackPlugins(track->audioIndex);
                for (size_t i = 0; i < plugins.size(); ++i)
                    if (plugins[i].file == file_)
                    {
                        found = true;
                        auto result = studio_.engine().reloadTrackPlugin(track->audioIndex, i);
                        if (result.failed())
                        {
                            status_ = result.getErrorMessage();
                            error_ = true;
                        }
                    }
                if (!found && insertAfterCompile_)
                {
                    auto result = studio_.engine().setTrackPlugin(track->audioIndex, file_);
                    if (result.failed())
                    {
                        status_ = result.getErrorMessage();
                        error_ = true;
                    }
                    else
                        found = true;
                }
                if (!found && !error_)
                    status_ = ui::Ls("Compilé et enregistré. Ajoutez le script depuis la bibliothèque ou avec Ajouter à la piste.",
                                     "Compiled and saved. Insert the script from the library or with Add to track.");
                if (found && !error_)
                {
                    status_ = ui::Ls("Script appliqué : ", "Script applied: ") + file_.getFileName();
                    studio_.markDirty();
                }
            }
        }
    }
    compiler_.reset();
}
void JsfxView::draw()
{
    const auto frame = ImGui::GetFrameCount();
    if (drawnFrame_ == frame)
        return;
    drawnFrame_ = frame;
    if (state_.jsfxFileToOpen != cydaw::base::File())
    {
        auto file = state_.jsfxFileToOpen;
        state_.jsfxFileToOpen = {};
        request([this, file] { load(file); });
    }
    poll();
    if (!state_.showJsfx)
        return;
    ImGui::SetNextWindowSize(ImVec2(ui::dp(1000), ui::dp(720)), ImGuiCond_FirstUseEver);
    const auto title =
        ui::Ls("Éditeur JSFX", "JSFX editor") + "###jsfxEditor" + cydaw::base::Text(state_.deviceWindowNamespace);
    auto open = true;
    if (ImGui::Begin(title.toRawUTF8(), &open, ImGuiWindowFlags_NoDocking))
    {
        if (ImGui::Button(ui::L("Nouveau", "New")))
            request([this] { fresh(); });
        ImGui::SameLine();
        if (ImGui::Button(ui::L("Ouvrir…", "Open…")))
            request([this] { choose(false); });
        ImGui::SameLine();
        if (ImGui::Button(ui::L("Enregistrer", "Save")))
            save();
        ImGui::SameLine();
        if (ImGui::Button(ui::L("Enregistrer sous…", "Save as…")))
            choose(true);
        ImGui::SameLine();
        ImGui::BeginDisabled(compiler_ != nullptr);
        if (ImGui::Button(ui::L("Compiler", "Compile")))
            compile(false);
        ImGui::SameLine();
        if (ImGui::Button(ui::L("Compiler et appliquer", "Compile and apply")))
            compile(true);
        ImGui::SameLine();
        if (ImGui::Button(ui::L("Ajouter à la piste", "Add to track")))
            compile(true, true);
        ImGui::EndDisabled();
        ImGui::TextDisabled(
            "%s%s",
            (file_ == cydaw::base::File() ? ui::Ls("Script non enregistré", "Script not saved") : file_.getFullPathName()).toRawUTF8(),
            changed_ ? " *" : "");
        if (pending_)
            ImGui::OpenPopup("jsfxUnsaved");
        if (ImGui::BeginPopupModal("jsfxUnsaved", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            if (!pending_)
            {
                ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            else
            {
                ImGui::TextUnformatted(
                    ui::L("Conserver les modifications du script ?", "Keep script changes?"));
                state_.ask(file_ == cydaw::base::File() ? cydaw::base::Text("JSFX") : file_.getFileName(),
                           {"save", "discard", "cancel"}, frame);
                if ((ImGui::Button(ui::L("Enregistrer", "Save")) || state_.answered("save")) && save())
                {
                    auto next = std::move(pending_);
                    pending_ = {};
                    ImGui::CloseCurrentPopup();
                    next();
                }
                ImGui::SameLine();
                if (ImGui::Button(ui::L("Ignorer", "Discard")) || state_.answered("discard"))
                {
                    auto next = std::move(pending_);
                    pending_ = {};
                    ImGui::CloseCurrentPopup();
                    next();
                }
                ImGui::SameLine();
                if (ImGui::Button(ui::L("Annuler", "Cancel")) || state_.answered("cancel"))
                {
                    pending_ = {};
                    quitting_ = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
        }
        const auto available = ImGui::GetContentRegionAvail();
        const auto height = std::max(ui::dp(140), available.y - ui::dp(150));
        if (sourceEditor_.draw("##jsfxSource", code_, ImVec2(-1, height), eelLanguage()))
            changed_ = true;
        ImGui::TextColored(theme::vec(error_ ? theme::palette().record : theme::palette().textDim), "%s",
                           ui::L("Diagnostics", "Diagnostics"));
        ImGui::BeginChild("jsfxDiagnostics", ImVec2(0, ui::dp(80)), ImGuiChildFlags_Borders);
        ImGui::TextWrapped("%s", status_.toRawUTF8());
        ImGui::EndChild();
        ImGui::TextDisabled("%s", ui::L("JSFX / EEL2 : @init · @slider · @block · @sample · @serialize · "
                                        "@gfx. Les imports sont résolus depuis le dossier du script.",
                                        "JSFX / EEL2: @init · @slider · @block · @sample · @serialize · "
                                        "@gfx. Imports resolve relative to the script folder."));
    }
    ImGui::End();
    // Its cross with work not saved: asked, the window still there.
    if (!open && !pending_)
        request([this] { hide(); });
}
void JsfxView::hide()
{
    if (changed_)
    {
        if (file_ != cydaw::base::File() && file_.existsAsFile())
            load(file_);
        else
            fresh();
    }
    state_.showJsfx = false;
}
cydaw::base::Value JsfxView::command(const cydaw::base::Value &request)
{
    poll();
    state_.showJsfx = true;
    auto action = request.getProperty("action", "info").toString();
    if (action == "open")
        load(cydaw::base::File(request.getProperty("file", {}).toString()));
    else if (action == "source")
    {
        auto text = request.getProperty("source", {}).toString().toStdString();
        code_.assign(text.begin(), text.end());
        code_.resize(text.size() + 4096);
        changed_ = true;
    }
    else if (action == "compile")
        compile(false);
    else if (action == "apply")
        compile(true, static_cast<bool>(request.getProperty("insert", false)));
    else if (action == "save")
        save();
    else if (action == "new")
        fresh();
    auto result = cydaw::base::Object::Ptr(new cydaw::base::Object());
    result->setProperty("file", file_.getFullPathName());
    result->setProperty("changed", changed_);
    result->setProperty("compiling", compiler_ != nullptr);
    result->setProperty("error", error_);
    result->setProperty("diagnostics", status_);
    return cydaw::base::Value(result.get());
}
} // namespace cydaw::v2
