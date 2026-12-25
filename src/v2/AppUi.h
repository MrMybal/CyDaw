#include <cydaw/midi/Devices.h>
#include <cydaw/midi/LiveInput.h>
#include <cydaw/audio/Devices.h>
#include <cydaw/base/FileDialog.h>
#include <cydaw/base/File.h>
#pragma once

#include "EditOrder.h"
#include "OfflineRender.h"
#include "RemoteCommands.h"
#include "Studio.h"
#include "UiState.h"

#include <cydaw/engine/SynthFamily.h>


#include <functional>
#include <memory>
#include <string>

// The whole interface of CyDAW 2, drawn every frame: the menu, the transport
// bar, the docked panels and the status line.

namespace cydaw::v2 {

class ImGuiHost;
class ArrangementView;
class GraphEditor;
class MixerView;
class RoutingView;
class SoundCardView;
class LocationsView;
class SemanticSearchView;
class DevicesView;
class SamplerView;
class PrismView;
class KickView;
class SynthView;
class BatterieView;
class RackView;
class ExternalSynthView;
class ClipEditorView;
class BrowserView;
class LibraryWindow;
class SampleCatalog;
class InspectorView;
class LauncherView;
class DeviceSignals;
class DeviceEditorView;
class WorkshopView;
class DjView;
class FoundryView;
class ProcessingView;
class PluginWindows;
class Vst3Build;
class ContextMenus;
class ComputerKeyboard;
class ThemesView;
class MissingFilesView;
class TransportSync;
class Controllers;
class JsfxView;
class HelpDocumentation;
class CyInstaller;
#if defined(CYDAW_HAS_ASSISTANT)
class Assistant;
struct AssistantOptions;
#endif

class AppUi final : public RemoteUi {
public:
    AppUi(Studio& studio, ImGuiHost& host);
    ~AppUi() override;
#if defined(CYDAW_HAS_ASSISTANT)
    void configureAssistant(const AssistantOptions&);
    Assistant* assistant() noexcept { return assistant_.get(); }
#endif

    // Called once the ImGui context exists: layout, settings.
    void initialise();
    // Draws one frame.
    void frame();
    // Files dropped from the system, at a point of the window.
    void filesDropped(const cydaw::base::TextList& files, float x, float y);

    // Asks the application to quit (menu, shortcut, window close); it asks
    // askBeforeQuit() first when there are unsaved changes.
    std::function<void()> onQuit;
    // Quits without asking (after the question, the control port).
    std::function<void()> onQuitNow;
    // "Save the changes?" before quitting, each workspace with work not
    // saved in turn; and whether there is any.
    void askBeforeQuit();
    [[nodiscard]] bool unsavedWork() const;
    // The window's title changed (project name, unsaved changes).
    std::function<void(const cydaw::base::Text&)> onTitle;

    [[nodiscard]] cydaw::base::File layoutFile() const;
    void resetLayout();
    // Automated sessions (probes, the MCP check) read the user's layout but
    // never write it.
    void setLayoutSaving(bool enabled) noexcept { layoutSaving_ = enabled; }
    void notify(const cydaw::base::Text& message, bool error = false);
    void setUpdater(CyInstaller* updater) noexcept { updater_ = updater; }
    void showUpdates();
    // Sound matching: the notes to analyse, a model to load, and the result
    // followed from frame to frame.
    // `kind`: "auto" (what the companion finds best), "string" (a plucked
    // string), "partials" (the partials measured) or "synth" (a patch of
    // Opale or Quartz, found by CyDAW itself).
    void chooseSoundToRecreate(const cydaw::base::Text& kind = "auto");
    bool refineRecreated_ {};
    void chooseSoundModel();
    // The sampler: a new track from samples, from an SFZ; a factory instrument.
    void chooseSamplerFiles();
    // A new MIDI track playing Prisme, its window open.
    void newPrismTrack();
    void newKickTrack();
    // A new MIDI track playing a synth of the family (its model), its window open.
    void newSynthTrack(engine::synth::Model model);
    // A new MIDI track playing Batterie (the first kit), its window open.
    void newBatterieTrack();
    void chooseSamplerInstrument();
    void addFactoryInstrument(const cydaw::base::Text& key, bool model = false);
    void drawFactoryInstrumentsMenu();
    void loadSoundModelFile(const cydaw::base::File& file);
    void followSoundMatching();
    bool soundMatchingRunning_ {};
    // Probes: a panel in front (1 arrangement, 2 launcher, 3 devices, 4 graph,
    // 5 mixer, 6 editor) and the n-th track selected.
    void showPanel(int panel, int trackIndex);
    void showAudioSettings() { showAudioSettings_ = true; }
    bool showDialog(const cydaw::base::Text& name) override
    {
        if (name == "manual") { openManual(); return true; }
        if (name == "transport-sync")
            showTransportSync_ = true;
        else if (name == "audio")
            showAudioSettings_ = true;
        else if (name == "controllers" || name == "midi-inputs")
            openControllerInputs();
        else if (name == "computer-keyboard")
            openControllerInputs(true);
        else if (name == "soundcard")
            showAudioSettings_ = showSoundCard_ = true;
        else if (name == "companion")
            showCompanion_ = true;
#if defined(CYDAW_HAS_ASSISTANT)
        else if (name == "assistant")
            showAssistant_ = true;
#endif
        else if (name == "locations")
            state_.openLocations = true;
        else if (name == "banks")
            state_.showBanks = true;
        else if (name == "semantic")
            state_.showSemantic = true;
        else if (name == "library") {
            state_.showLibrary = true;
            state_.libraryFocus = true;
        }
        else if (name == "sampler" || name == "sampler-controls")
            return openSamplerEditor(name == "sampler-controls");
        else if (name == "prism" || name == "prism-here")
            return openPrismEditor(name == "prism-here");
        else if (name == "kick")
            return openKickEditor();
        else if (name == "batterie" || name == "batterie-mics")
            return openBatterieEditor(name == "batterie-mics");
        else if (engine::synth::modelForPrefix(name.toStdString()) != engine::synth::Model::none)
            return openSynthEditor(engine::synth::modelForPrefix(name.toStdString()));
        else
            return false;
        return true;
    }
    // The selected track's sampler card in its zone editor (`controls`: on
    // its controls' tab); false without one.
    bool openSamplerEditor(bool controls = false);
    // The selected track's Prisme in its window; false without one.
    bool openPrismEditor(bool here = false);
    // The selected track's Kick in its window; false without one.
    bool openKickEditor();
    // The selected track's synth of that model in its window; false without one.
    bool openSynthEditor(engine::synth::Model model);
    // The selected track's Batterie in its window (`mics`: on its kit's
    // controls); false without one.
    bool openBatterieEditor(bool mics = false);
    // A panel in a window of its own, beside the main one (probe:
    // --detach=<1..6>, the panel numbers of showPanel).
    void detachPanel(int panel);

    // File commands, also used by the command line.
    void newProject();
    void openProject(const cydaw::base::File& file);
    // At once, the interface waiting (the command line: what follows needs it open).
    void openProjectNow(const cydaw::base::File& file);
    void chooseOpenProject();
    void save();
    void chooseSaveAs();
    void chooseImportProject();
    void chooseExportMix();
    // What to render and how (format, rate, resolution) is asked, then where.
    void chooseOfflineRender(bool stems);
    void chooseCollectMedia();
    void chooseImportMidi();

    // ---- Control port (RemoteCommands) ----------------------------------------------
    void showView(int view) override;
    [[nodiscard]] int currentView() const override { return currentView_; }
    bool snapshot(const cydaw::base::File& png) override;
    void sessionReplaced() override;
    bool openProjectInSteps(const cydaw::base::File& file) override;
    // A project of another software, imported in steps (its bar shown), its
    // summary at the end.
    bool importProjectInSteps(const cydaw::base::File& file) override;
    bool importing_ {};
    void tracksChanged() override;
    void requestQuit() override;
    [[nodiscard]] std::optional<TrackRef> selectedTrack() const override { return state_.selectedTrack; }
    void selectTrack(const TrackRef& track) override { state_.selectTrack(track); }
    void selectSample(const cydaw::base::File& file) override;
    void browseSamples(const cydaw::base::Text& query, bool semantic, const cydaw::base::Text& family, const cydaw::base::Text& category,
                       const cydaw::base::Text& source) override;
    cydaw::base::Value library(const cydaw::base::Text& command, const cydaw::base::Value& request) override;
    cydaw::base::Value midiInputs(const cydaw::base::Text& command, const cydaw::base::Value& request) override;
    cydaw::base::Value themes(const cydaw::base::Value& request) override;
    cydaw::base::Value jsfx(const cydaw::base::Value&) override;
    cydaw::base::Value manual(const cydaw::base::Value&) override;
    void openManual(const cydaw::base::Text& topic = {}, const cydaw::base::Text& section = {});
    cydaw::base::Value transportSync(const cydaw::base::Value& request) override;
    cydaw::base::Value controllers(const cydaw::base::Value& request) override;
    cydaw::base::Value dj(const cydaw::base::Value& request) override;
    cydaw::base::Value foundry(const cydaw::base::Value& request) override;
    cydaw::base::Value processing(const cydaw::base::Value& request) override;
    bool openProcessing(const TrackRef& track, std::uint64_t clipId) override;
    cydaw::base::Value cinema(const cydaw::base::Value& request) override;
    cydaw::base::Text appMode(const cydaw::base::Text& mode) override;
    cydaw::base::Array<cydaw::base::File> modeTemplateFiles() const override;
    cydaw::base::Text loadModeTemplate(const cydaw::base::File& file) override;
    bool showDeviceEditor(std::uint64_t nodeId, int pane, bool detached = false) override;
    void showWorkshop() override { state_.bringToFront = Panel::workshop; }
    void showDeviceCatalogue() override { state_.openDeviceCatalogue = true; }
    void showModulationGraph(const bool modulation) override { state_.graphShowsModulation = modulation; }
    void openRackPad(const std::optional<std::pair<TrackRef, int>>& pad) override { state_.openRackPad = pad; }
    void editLauncherClip(const TrackRef& track, const int scene) override
    {
        state_.selectedTrack = track;
        state_.editedClip = ClipRef { track, 0, scene };
        state_.bringToFront = Panel::editor;
    }
    void editClip(const TrackRef& track, const std::uint64_t clipId, const int face) override
    {
        state_.selectedTrack = track;
        state_.editedClip = ClipRef { track, clipId };
        state_.audioEditorFace = face;
        state_.bringToFront = Panel::editor;
    }
    bool showValueList(const TrackRef& track, std::uint64_t nodeId, bool open) override
    {
        const auto key = std::make_pair(studio_.routingKey(track) + (track.pad >= 0 ? static_cast<std::uint64_t>(track.pad + 1) << 48 : 0),
                                        nodeId);
        if (open)
            state_.valueLists.insert(key);
        else
            state_.valueLists.erase(key);
        state_.selectedTrack = track;
        return true;
    }
    bool showPluginValueList(const TrackRef& track, std::size_t plugin, bool open) override
    {
        const auto key = std::make_pair(studio_.routingKey(track), plugin);
        if (open)
            state_.pluginValueLists.insert(key);
        else
            state_.pluginValueLists.erase(key);
        state_.selectedTrack = track;
        return true;
    }
    bool showModulators(const TrackRef& track, std::uint64_t nodeId, bool open, std::uint64_t shown) override
    {
        const auto key = std::make_pair(studio_.routingKey(track) + (track.pad >= 0 ? static_cast<std::uint64_t>(track.pad + 1) << 48 : 0),
                                        nodeId);
        if (open)
            state_.modulatorColumns.insert(key);
        else
            state_.modulatorColumns.erase(key);
        if (shown != 0)
            state_.shownModulator[key] = shown;
        state_.selectedTrack = track;
        return true;
    }
    bool openPadChain(const TrackRef& owner, int pad) override
    {
        if (pad < 0)
            state_.openRackPad.reset();
        else
            state_.openRackPad = std::make_pair(owner.owner(), pad);
        state_.selectedTrack = owner.owner();
        return true;
    }
    bool showContainerBranch(const TrackRef& track, std::uint64_t head, int branch) override
    {
        state_.containerBranch[{ studio_.routingKey(track) + (track.pad >= 0 ? static_cast<std::uint64_t>(track.pad + 1) << 48 : 0),
                                 head }] = branch;
        state_.selectedTrack = track;
        return true;
    }
    bool armModulator(const TrackRef& track, std::uint64_t modulator) override
    {
        if (modulator == 0)
            state_.armedModulator.reset();
        else
            state_.armedModulator = std::make_pair(
                studio_.routingKey(track) + (track.pad >= 0 ? static_cast<std::uint64_t>(track.pad + 1) << 48 : 0), modulator);
        state_.selectedTrack = track;
        return true;
    }
    bool showDeviceWindow(const TrackRef& track, std::uint64_t nodeId, bool open) override
    {
        const PluginWindow window { track, nodeId };
        if (state_.pluginWindowOpen(window) != open)
            state_.togglePluginWindow(window);
        return true;
    }
    Vst3Build* vst3Build() override { return vst3Build_.get(); }
    cydaw::base::Text injectInput(const cydaw::base::Value& events) override;
    cydaw::base::Value frameTimes() override;
    // The scripted mouse, between the system's input and the frame.
    void applyScriptedInput();
    // A scripted key pressed, let go on the next event.
    int pendingKeyUp_ {};
    // Named layouts, in CyDAW/Layouts beside the current one.
    [[nodiscard]] cydaw::base::TextList layoutNames() const override;
    cydaw::base::Result saveLayoutAs(const cydaw::base::Text& name) override;
    cydaw::base::Result loadLayout(const cydaw::base::Text& name) override;
    bool deleteLayout(const cydaw::base::Text& name) override;
    // For the control port: the last thing done in the studio taken back or
    // done again, whatever it was (EditOrder.h); the question on screen, read,
    // asked or answered.
    bool undoEdit(bool undo) override;
    void graphHistoryMoved(const TrackRef& track, bool redo) override;
    void editsDone() override;
    cydaw::base::Value question(const cydaw::base::Value& request);
    // The arrangement's clips cut, copied, pasted, split... as by hand.
    cydaw::base::Value arrangement(const cydaw::base::Value& request);

    // Between frames: a layout asked for is put in place (Dear ImGui reads
    // a layout only outside a frame), then the scripted mouse.
    void beforeNewFrame();

private:
#if defined(CYDAW_HAS_ASSISTANT)
    std::unique_ptr<Assistant> assistant_;
    bool showAssistant_ {};
#endif
    float midiBounceTailSeconds_ { 4.0f };
    // Runs the action once the unsaved changes are saved or dropped, or
    // at once when there are none.
    void whenSaved(std::function<void()> action);
    void drawUnsavedPrompt();
    void drawFoundryPrompt();
    void chooseSaveAsThen(std::function<void()> then);
    // Where to save, from a dialog: `extension` added to the name when it is
    // not there (the dots of "Song v1.2" are its own); a file that this names
    // and the dialog could not ask about is asked about here.
    void withSaveName(const cydaw::base::File& chosen, const char* extension, std::function<void(const cydaw::base::File&)> then);
    void drawOverwritePrompt();
    cydaw::base::File overwriting_;
    std::function<void(const cydaw::base::File&)> overwriteAction_;
    bool overwritePromptRequested_ {};
    // A track deleted, asked about first (its clips go with it).
    void drawTrackDeletionPrompt();
    void deleteTrack(const TrackRef& track);
    std::uint64_t deletingTrack_ {};
    cydaw::base::Text deletingContent_;
    bool deletionAsksNoMore_ {};
    // A render written in the background: followed in the status bar.
    struct RenderChoice {
        double from {};
        double to {};
        bool stems {};
        std::optional<TrackRef> onlyTrack;
        // As ArrangementRender's.
        std::string format { "wav" };
        int rate { 48'000 };
        int bits { 24 };
    };
    void drawRenderOptions();
    void chooseRenderDestination(const RenderChoice& choice);
    void startRender(const cydaw::base::File& destination, const RenderChoice& choice);
    std::optional<RenderChoice> renderAsked_;
    bool renderPromptRequested_ {};
    void followRender();
    void drawRenderProgress();
    std::shared_ptr<app::ArrangementRender> render_;
    // The session's order of edits: Ctrl+Z takes back the last one, whichever
    // editor made it.
    EditOrder edits_;
    bool editsFromNow_ { true };
    [[nodiscard]] EditOrder::Counts editCounts() const;
    bool takeBack(const EditOrder::Source& step, bool redo);
    [[nodiscard]] cydaw::base::Text editName(const EditOrder::Source& step) const;
    void undoOrRedo(bool redo);
    void drawMenuBar();
    void drawTransportBar();
    void drawStatusBar();
    // Left of the master in the top bar: MIDI and sync in and out (lights),
    // the devices plugged in, CPU, memory and audio load, ending at `endX`
    // (in the window).
    void drawSystemStatus(float endX);
    std::uint64_t lastTraffic_ {};
    // Studio::trackRefsSerial at the last frame: a track gone, and the
    // interface forgets the tracks it named by their place.
    std::uint64_t refsSerial_ {};
    void drawDockSpace();
    void drawWindows();
    void toggleBottomPanel();
    void toggleSidePanel(Panel panel);
    void resetUiState();
    void drawDialogs();
    void buildDefaultLayout(unsigned int dockspaceId);
    void handleShortcuts();
    void saveLayoutIfNeeded();
    void undo() { undoOrRedo(false); }
    void redo() { undoOrRedo(true); }
    void toggleRecording();
    void drawAudioSettings();
    // One entry point for physical inputs, virtual controllers and keyboard.
    void openControllerInputs(bool keyboard = false);
    // Its device tab: driver, devices, rate, buffer.
    void drawAudioDevice();
    // Options › Compagnon Python: which Python, what it has, and setting up
    // its own environment (numpy, PyTorch CPU or CUDA) on a click.
    void drawCompanionWindow();
    bool showCompanion_ {};
    cydaw::base::Text nvidiaGpu_;
    bool companionInfoAsked_ {};
    // The components whose licences were ticked as accepted (this opening only).
    cydaw::base::TextList companionAccepted_;
    char companionPython_[512] {};
    void drawLayoutNamePrompt();
    [[nodiscard]] cydaw::base::File layoutsFolder() const;
    [[nodiscard]] cydaw::base::File namedLayoutFile(const cydaw::base::Text& name) const;

    Studio& studio_;
    ImGuiHost& host_;
    UiState state_;
    WaveformCache waveforms_;
    std::unique_ptr<DeviceSignals> signals_;
    std::unique_ptr<ArrangementView> arrangement_;
    std::unique_ptr<GraphEditor> graph_;
    std::unique_ptr<MixerView> mixer_;
    std::unique_ptr<RoutingView> routing_;
    std::unique_ptr<SoundCardView> soundCard_;
    std::unique_ptr<LocationsView> locations_;
    std::unique_ptr<SemanticSearchView> semanticView_;
    std::unique_ptr<DevicesView> devices_;
    std::unique_ptr<SamplerView> sampler_;
    std::unique_ptr<PrismView> prism_;
    std::unique_ptr<KickView> kick_;
    std::unique_ptr<SynthView> synth_;
    std::unique_ptr<BatterieView> batterie_;
    std::unique_ptr<RackView> rack_;
    std::unique_ptr<ExternalSynthView> externalSynth_;
    std::unique_ptr<DeviceEditorView> deviceEditor_;
    std::unique_ptr<Vst3Build> vst3Build_;
    std::unique_ptr<ContextMenus> contextMenus_;
    // The Plugin workshop mode: the whole window is the workshop.
    void resolveMode();
    void openContextHelp();
    void drawWorkshopMode();
    void drawModeSwitch();
    std::unique_ptr<WorkshopView> workshop_;
    std::unique_ptr<DjView> dj_;
    std::unique_ptr<FoundryView> foundry_;
    std::unique_ptr<ProcessingView> processing_;
    std::unique_ptr<FoundryView> cinema_;
    std::unique_ptr<TransportSync> transportSync_;
    std::unique_ptr<Controllers> controllers_;
    bool showControllers_{};
    std::unique_ptr<JsfxView> jsfx_;
    std::unique_ptr<HelpDocumentation> help_;
    CyInstaller* updater_{};
    bool showUpdates_{};
    void drawUpdates();
    bool showTransportSync_{};
    // The devices' windows, as plugins' (their designed interfaces).
    std::unique_ptr<PluginWindows> pluginWindows_;
    std::unique_ptr<ClipEditorView> clipEditor_;
    std::unique_ptr<SampleCatalog> catalog_;
    std::unique_ptr<BrowserView> browser_;
    std::unique_ptr<LibraryWindow> library_;
    std::unique_ptr<InspectorView> inspector_;
    std::unique_ptr<LauncherView> launcher_;
    std::unique_ptr<cydaw::base::FileDialog> chooser_;

    bool inspectorVisible_ { true };
    bool browserVisible_ { true };
    bool layoutBuilt_ {};
    bool resetLayoutRequested_ {};
    bool showDemo_ {};
    bool showAbout_ {};
    // A project opening in steps (Studio::startOpeningProject): its window
    // takes the place of the panels until it is open.
    cydaw::base::File opening_;
    void continueOpening();
    void drawOpening();
    void projectOpened(const cydaw::base::File& file, const cydaw::base::Result& result);
    // The logo, at about `pixels` wide (0 until the graphics device exists).
    [[nodiscard]] unsigned long long logo(float pixels);
    bool showWarnings_ {};
    bool showAudioSettings_ {};
    // The computer's keys as a MIDI keyboard.
    std::unique_ptr<ComputerKeyboard> computerKeyboard_;
    // The colour themes.
    std::unique_ptr<ThemesView> themes_;
    // What the open project names and could not be brought back.
    std::unique_ptr<MissingFilesView> missingFiles_;
    // The audio settings open on the card's inputs and outputs.
    bool showSoundCard_ {};
    bool selectSoundCardTab_ {};
    bool recoveryChecked_ {};
    // Said once: another CyDAW keeps the recovery copy, this one keeps none.
    bool noRecoverySaid_ {};
    cydaw::base::Text recoveryWhen_;
    cydaw::base::TextList dialogLines_;
    cydaw::base::Text dialogTitle_;
    double lastLayoutSave_ {};
    int focusFrames_ {};
    std::optional<TrackRef> liveTrack_;
    cydaw::base::Text title_;
    int currentView_ { 1 };
    // A panel to take out of the dock into a window of its own, and for how
    // many more frames to insist (the dock places windows a frame late).
    Panel detaching_ { Panel::none };
    int detachFrames_ {};
    bool layoutSaving_ { true };
    // A layout to load before the next frame, and the name being typed for
    // one to save.
    cydaw::base::Text pendingLayout_;
    bool askLayoutName_ {};
    char layoutName_[64] {};
    Panel lastFocused_ { Panel::arrangement };
    std::function<void()> pendingAction_;
    // Quitting with the Foundry's files not saved: what follows once the
    // person chose.
    std::function<void()> foundryAction_;
    bool foundryPromptRequested_ {};
    bool unsavedPromptRequested_ {};
    // The control port's pointer (ui_input): in use, where, the event for
    // the next frame, whether Shift is held.
    bool scriptedMouse_ {};
    float scriptedX_ {};
    float scriptedY_ {};
    cydaw::base::Value scriptedEvent_;
    bool scriptedShift_ {};
    // The recording offset is being dragged: saved when it is let go.
    bool recordingOffsetMoved_ {};
};

} // namespace cydaw::v2
