#include "ExternalSynthView.h"

#include "../app/ExternalSynthReturn.h"
#include "ExternalSynths.h"
#include "ControlProfiles.h"
#include "Icons.h"
#include "MidiDevices.h"
#include "Studio.h"
#include "Theme.h"
#include "UiState.h"
#include "Widgets.h"

#include <cydaw/base/FileDialog.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace cydaw::v2 {
namespace {

using cydaw::base::Text;
using ui::dp;
using ui::L;
namespace external = engine::external_synth;

constexpr int columns = 6;
constexpr int rows = 3;
constexpr int perPage = columns * rows;
constexpr float leftWidth = 238.0f;
constexpr float cell = 56.0f;
constexpr float labels = 54.0f;

struct Kind {
    const char* prefix;
    const char* name;
    int last; // -1: no number
};
constexpr std::array<Kind, 7> kinds { Kind { "cc/", "Controller (CC)", 119 },   Kind { "cc14/", "Fine controller (CC pair)", 31 },
                                      Kind { "nrpn/", "NRPN", 16'383 },          Kind { "rpn/", "RPN", 16'383 },
                                      Kind { "bend", "Pitch bend", -1 },         Kind { "pressure", "Channel pressure", -1 },
                                      Kind { "sysex/", "System exclusive", -1 } };

template <std::size_t Size>
void type(char (&into)[Size], const Text& text)
{
    std::snprintf(into, Size, "%s", text.toRawUTF8());
}

// "CC 74", "NRPN 300": how an address reads.
Text spoken(const std::string& address)
{
    if (address.starts_with("sysex/"))
        return "SysEx";
    const auto slash = address.find('/');
    auto kind = Text(address.substr(0, slash)).toUpperCase();
    if (kind == "BEND")
        kind = "Pitch bend";
    else if (kind == "PRESSURE")
        kind = "Pressure";
    return slash == std::string::npos ? kind : kind + " " + Text(address.substr(slash + 1));
}

void label(const char* text)
{
    const auto left = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(theme::vec(theme::palette().textDim), "%s", text);
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::SetCursorPosX(left + dp(labels));
}

} // namespace

ExternalSynthView::ExternalSynthView(Studio& studio, UiState& state)
    : studio_(studio), state_(state), synths_(studio.externalSynths())
{
}

ExternalSynthView::~ExternalSynthView() = default;

bool ExternalSynthView::handles(const Text& typeKey) { return typeKey == external::typeKey; }

float ExternalSynthView::paneWidth() { return dp(leftWidth + 14.0f + columns * cell); }

void ExternalSynthView::report(const Text& text, const bool error)
{
    state_.status = text;
    state_.statusIsError = error;
    state_.statusTime = ImGui::GetTime();
}

void ExternalSynthView::drawPane(const TrackRef& track, const app::GraphDocument::EditorNode& node, const ImVec2 origin, const ImVec2 size,
                                 const ImU32 colour)
{
    const auto& p = theme::palette();
    auto* list = ImGui::GetWindowDrawList();
    if (!track.midi || track.pad >= 0 || track.master) {
        // Left there by a graph: nothing here plays notes to it.
        ImGui::SetCursorScreenPos(ImVec2(origin.x + dp(4.0f), origin.y + dp(6.0f)));
        ImGui::TextColored(theme::vec(p.textDim), "An external synth plays the notes of an instrument track:\nput this card on one.");
        return;
    }
    ImGui::PushID("externalSynth");
    ImGui::PushFont(nullptr, ui::currentFontBase() * 0.86f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(dp(5.0f), dp(2.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(4.0f), dp(4.0f)));

    const auto left = dp(leftWidth);
    list->AddRectFilled(origin, ImVec2(origin.x + left, origin.y + size.y), p.bg1, dp(4.0f));
    ImGui::SetCursorScreenPos(ImVec2(origin.x + dp(7.0f), origin.y + dp(6.0f)));
    ImGui::BeginGroup();
    const auto inside = left - dp(14.0f);
    drawSynth(track, inside);
    drawWiring(track, inside);
    drawReturn(track, node, inside, colour);
    ImGui::EndGroup();

    drawKnobs(track, node, ImVec2(origin.x + left + dp(10.0f), origin.y), ImVec2(size.x - left - dp(10.0f), size.y), colour);
    if (std::exchange(openEditor_, false))
        ImGui::OpenPopup("##knobEditor");
    drawKnobEditor(track);

    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    ImGui::PopID();
}

// ---- Which synth ------------------------------------------------------------------------------------

void ExternalSynthView::drawSynth(const TrackRef& track, const float width)
{
    const auto& p = theme::palette();
    const auto& settings = synths_.settings(track);
    const auto right = ImGui::GetCursorPosX() + width;
    label("Synth");
    const auto button = ImGui::GetFrameHeight();
    ImGui::SetNextItemWidth(right - ImGui::GetCursorPosX() - button - dp(4.0f));
    if (ImGui::BeginCombo("##synth", settings.synth.name.isNotEmpty() ? settings.synth.name.toRawUTF8() : "No synth file", ImGuiComboFlags_HeightLarge)) {
        if (ImGui::IsWindowAppearing())
            synths_.files().refresh();
        auto shipped = false;
        std::string chosen;
        for (const auto& synth : synths_.files().all()) {
            if (synth.shipped && !std::exchange(shipped, true))
                ImGui::SeparatorText("Shipped with CyDAW");
            if (ImGui::Selectable((synth.name + "##" + Text(synth.id)).toRawUTF8(), synth.id == settings.synth.id))
                chosen = synth.id;
            if (ImGui::IsItemHovered()) {
                auto about = synth.description;
                if (synth.documentTitle.isNotEmpty())
                    about << "\n\nFrom: " << synth.documentTitle << "\n" << synth.documentUrl;
                ui::tooltip(about.toRawUTF8());
            }
        }
        ImGui::EndCombo();
        if (!chosen.empty())
            if (const auto* synth = synths_.files().find(chosen)) {
                const auto copy = *synth;
                synths_.choose(track, copy);
                page_ = 0;
            }
    }
    ui::tooltip(settings.synth.description.isNotEmpty() ? settings.synth.description.toRawUTF8() : "The names and MIDI messages of its knobs");
    ImGui::SameLine();
    if (ui::iconButton(icon::more, "Save, import or export this synth's description", false, 0, ImVec2(button, button))) {
        type(saveName_, settings.synth.name);
        ImGui::OpenPopup("##synthFile");
    }
    if (!ImGui::BeginPopup("##synthFile"))
        return;
    ImGui::TextColored(theme::vec(p.textDim), "Its knobs, names and messages");
    ImGui::SetNextItemWidth(dp(190.0f));
    ImGui::InputTextWithHint("##name", "Name", saveName_, sizeof(saveName_));
    ImGui::SameLine();
    if (ImGui::Button("Save as mine")) {
        auto synth = settings.synth;
        synth.name = Text::fromUTF8(saveName_).trim();
        Text error;
        const auto id = synths_.files().save(synth, error);
        if (!id.empty()) {
            auto changed = settings;
            changed.synth.id = id;
            changed.synth.name = synth.name;
            synths_.change(track, std::move(changed));
            ImGui::CloseCurrentPopup();
        }
        report(error.isNotEmpty() ? error : ui::Ls("Synth\xc3\xa9 gard\xc3\xa9 : ", "Synth saved: ") + synth.name, error.isNotEmpty());
    }
    if (ImGui::MenuItem("Import a synth file...")) {
        chooser_ = std::make_unique<cydaw::base::FileDialog>(ui::Ls("Importer un synth\xc3\xa9 externe", "Import an external synth"),
                                                             SynthFiles::userFolder(), "*.json");
        chooser_->launchAsync(cydaw::base::FileDialogFlags::openMode | cydaw::base::FileDialogFlags::canSelectFiles,
                              [this, track, alive = std::weak_ptr(alive_)](const cydaw::base::FileDialog& dialog) {
                                  const auto file = dialog.getResult();
                                  if (alive.expired() || !file.existsAsFile())
                                      return;
                                  const auto content = cydaw::base::JSON::parse(file.loadFileAsString());
                                  if (const auto wrong = SynthFile::problemOf(content); wrong.isNotEmpty())
                                      return report(wrong, true);
                                  auto synth = *SynthFile::from(content);
                                  if (synth.name.trim().isEmpty())
                                      synth.name = file.getFileNameWithoutExtension();
                                  Text error;
                                  synth.id = synths_.files().import(synth, error);
                                  if (synth.id.empty())
                                      return report(error, true);
                                  if (studio_.isValid(track) && synths_.card(track) != 0)
                                      synths_.choose(track, synth);
                              });
    }
    if (ImGui::MenuItem("Export this synth file...")) {
        chooser_ = std::make_unique<cydaw::base::FileDialog>(
            ui::Ls("Exporter le synth\xc3\xa9 externe", "Export the external synth"),
            cydaw::base::File::getSpecialLocation(cydaw::base::File::userDocumentsDirectory)
                .getChildFile(cydaw::base::File::createLegalFileName(settings.synth.name) + ".json"),
            "*.json");
        chooser_->launchAsync(cydaw::base::FileDialogFlags::saveMode | cydaw::base::FileDialogFlags::canSelectFiles
                                  | cydaw::base::FileDialogFlags::warnAboutOverwriting,
                              [this, content = settings.synth.toValue(), alive = std::weak_ptr(alive_)](const cydaw::base::FileDialog& dialog) {
                                  const auto file = dialog.getResult();
                                  if (alive.expired() || file == cydaw::base::File {})
                                      return;
                                  if (!writeReadable(file.withFileExtension("json"), content))
                                      report(ui::Ls("Fichier impossible \xc3\xa0 \xc3\xa9""crire.", "The file cannot be written."), true);
                              });
    }
    if (const auto* mine = synths_.files().find(settings.synth.id); mine != nullptr && !mine->shipped)
        if (ImGui::MenuItem("Remove this file of mine"))
            (void) synths_.files().remove(mine->id);
    ImGui::EndPopup();
}

// ---- How it is wired --------------------------------------------------------------------------------

void ExternalSynthView::drawWiring(const TrackRef& track, const float width)
{
    const auto& p = theme::palette();
    auto* list = ImGui::GetWindowDrawList();
    const auto& settings = synths_.settings(track);
    const auto left = ImGui::GetCursorPosX();
    const auto right = left + width;
    const auto edit = [&](auto&& how) {
        auto changed = synths_.settings(track);
        how(changed);
        synths_.change(track, std::move(changed));
    };

    // Its port, and whether it answers.
    label("MIDI to");
    const auto current = studio_.engine().midiTrackOutput(track.midiId);
    const auto open = synths_.state(track).open;
    ImGui::SetNextItemWidth(right - ImGui::GetCursorPosX() - dp(14.0f));
    if (ImGui::BeginCombo("##port", current.isEmpty() ? "Choose a MIDI port" : midi_devices::outputName(current).toRawUTF8())) {
        if (ImGui::Selectable("None", current.isEmpty()))
            synths_.setPort(track, {});
        if (midi_devices::outputs().isEmpty())
            ImGui::TextDisabled("No MIDI output is plugged in");
        for (const auto& device : midi_devices::outputs())
            if (ImGui::Selectable((device.name + "##" + device.identifier).toRawUTF8(), device.identifier == current))
                synths_.setPort(track, device.identifier);
        ImGui::EndCombo();
    }
    ui::tooltip("The MIDI output the synth is plugged into. Unplugged, it comes back by itself, with its program and knobs.");
    ImGui::SameLine(0.0f, dp(4.0f));
    {
        const auto at = ImGui::GetCursorScreenPos();
        const auto height = ImGui::GetFrameHeight();
        const auto shade = current.isEmpty() ? p.textFaint : open ? p.play : p.warn;
        list->AddCircleFilled(ImVec2(at.x + dp(5.0f), at.y + height * 0.5f), dp(3.5f), shade);
        ImGui::Dummy(ImVec2(dp(10.0f), height));
        ui::tooltip(current.isEmpty() ? "No port chosen" : open ? "The port is open" : "The port is not there: plug the synth in");
    }

    // Its channel and its program.
    label("Channel");
    ImGui::SetNextItemWidth(dp(38.0f));
    auto channel = settings.channel;
    if (ImGui::DragInt("##channel", &channel, 0.08f, 1, 16, "%d", ImGuiSliderFlags_AlwaysClamp))
        edit([channel](auto& s) { s.channel = channel; });
    ui::tooltip("The MIDI channel its notes and knobs are sent on");
    ImGui::SameLine(0.0f, dp(8.0f));
    ImGui::TextColored(theme::vec(p.textDim), "Bank");
    ImGui::SameLine(0.0f, dp(4.0f));
    const auto bank = (right - ImGui::GetCursorPosX() - dp(4.0f)) * 0.5f;
    const auto number = [&](const char* id, const int value, const char* tip, auto&& apply) {
        auto shown = value;
        ImGui::SetNextItemWidth(bank);
        if (ImGui::DragInt(id, &shown, 0.15f, -1, 127, shown < 0 ? "\xe2\x80\x94" : "%d", ImGuiSliderFlags_AlwaysClamp))
            edit([&](auto& s) { apply(s, shown); });
        ui::tooltip(tip);
    };
    number("##bankHigh", settings.bankHigh, "Bank, its first number (CC 0). A dash sends none.", [](auto& s, const int value) { s.bankHigh = value; });
    ImGui::SameLine(0.0f, dp(4.0f));
    number("##bankLow", settings.bankLow, "Bank, its second number (CC 32). A dash sends none.", [](auto& s, const int value) { s.bankLow = value; });

    label("Program");
    const auto button = ImGui::GetFrameHeight();
    const auto last = std::max(1, settings.synth.programs) - 1;
    const auto choose = [&](const int program) { edit([&](auto& s) { s.program = std::clamp(program, -1, last); }); };
    const auto named = [&settings](const int program) {
        if (program < 0)
            return Text("As it is");
        auto text = Text(program + 1);
        if (static_cast<std::size_t>(program) < settings.synth.programNames.size())
            text << "  " << settings.synth.programNames[static_cast<std::size_t>(program)];
        return text;
    };
    if (ui::iconButton(icon::chevronLeft, "Previous program", false, 0, ImVec2(button, button)))
        choose(settings.program - 1);
    ImGui::SameLine(0.0f, dp(2.0f));
    ImGui::SetNextItemWidth(right - ImGui::GetCursorPosX() - button - dp(2.0f));
    if (ImGui::BeginCombo("##program", named(settings.program).toRawUTF8())) {
        auto chosen = -2;
        for (int program = -1; program <= last; ++program) {
            if (ImGui::Selectable(named(program).toRawUTF8(), program == settings.program))
                chosen = program;
            if (program == settings.program && ImGui::IsWindowAppearing())
                ImGui::SetScrollHereY();
        }
        ImGui::EndCombo();
        if (chosen != -2)
            choose(chosen);
    }
    ui::tooltip("Sent when the project opens, when it changes, and when the synth is plugged back in");
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ui::iconButton(icon::chevronRight, "Next program", false, 0, ImVec2(button, button)))
        choose(settings.program + 1);

    // What its port follows.
    label("Sync");
    auto clock = settings.clock;
    const auto half = (right - ImGui::GetCursorPosX() - dp(4.0f)) * 0.5f;
    if (ui::toggle("Clock", &clock, p.accent, ImVec2(half, button), "MIDI clock to its port: its arpeggiator, sequencer and delays follow the tempo"))
        edit([clock](auto& s) { s.clock = clock; });
    ImGui::SameLine(0.0f, dp(4.0f));
    auto transport = settings.transport;
    ImGui::BeginDisabled(!settings.clock);
    if (ui::toggle("Start / Stop", &transport, p.accent, ImVec2(half, button), "Start, stop and place in the song too: its own sequencer runs with CyDAW"))
        edit([transport](auto& s) { s.transport = transport; });
    ImGui::EndDisabled();
}

void ExternalSynthView::drawReturn(const TrackRef& track, const app::GraphDocument::EditorNode& node, const float width, const ImU32 colour)
{
    const auto& p = theme::palette();
    const auto& settings = synths_.settings(track);
    const auto left = ImGui::GetCursorPosX();
    const auto right = left + width;
    const auto edit = [&](auto&& how) {
        auto changed = synths_.settings(track);
        how(changed);
        synths_.change(track, std::move(changed));
    };

    // The input its sound comes back through.
    label("Audio in");
    ImGui::SetNextItemWidth(right - ImGui::GetCursorPosX());
    const auto buses = studio_.engine().virtualBuses();
    const auto* chosen = settings.returnName.isNotEmpty() ? settings.returnName.toRawUTF8() : "None: heard outside CyDAW";
    for (const auto& bus : buses)
        if (bus.id == settings.returnBus)
            chosen = bus.name.toRawUTF8();
    if (ImGui::BeginCombo("##return", chosen)) {
        if (ImGui::Selectable("None: heard outside CyDAW", settings.returnBus == 0))
            edit([](auto& s) { s.returnBus = 0, s.returnName = {}; });
        for (const auto& bus : buses)
            if (bus.direction == app::VirtualBusDirection::input
                && ImGui::Selectable((bus.name + "##" + Text(static_cast<std::int64_t>(bus.id))).toRawUTF8(), bus.id == settings.returnBus))
                edit([&bus](auto& s) { s.returnBus = bus.id, s.returnName = bus.name; });
        ImGui::Separator();
        if (ImGui::Selectable("New input..."))
            if (const auto made = studio_.addHardwareBus(app::VirtualBusDirection::input); made != 0)
                if (const auto bus = studio_.hardwareBus(made))
                    edit([&bus](auto& s) { s.returnBus = bus->id, s.returnName = bus->name; });
        ui::tooltip("Which inputs of the sound card it takes is set in its audio settings");
        ImGui::EndCombo();
    }
    ui::tooltip("The input the synth's sound comes back through: this track then carries it, with its effects, volume and sends");

    // How long the round trip takes.
    using Measure = app::ExternalSynthState::Measure;
    const auto now = synths_.state(track);
    label("Latency");
    auto milliseconds = static_cast<float>(settings.latencyMs);
    ImGui::SetNextItemWidth(dp(74.0f));
    if (ImGui::DragFloat("##latency", &milliseconds, 0.1f, 0.0f, 2'000.0f, "%.2f ms", ImGuiSliderFlags_AlwaysClamp))
        edit([milliseconds](auto& s) { s.latencyMs = milliseconds; });
    ui::tooltip("From a note being sent to its sound coming back: the rest of the project waits for it, so everything stays together. "
                "Type it, or measure it.");
    ImGui::SameLine(0.0f, dp(4.0f));
    ImGui::BeginDisabled(settings.returnBus == 0 || now.measure == Measure::running);
    if (ImGui::Button(now.measure == Measure::running ? "Listening..." : "Measure", ImVec2(right - ImGui::GetCursorPosX(), 0.0f)))
        if (const auto started = synths_.measure(track); started.failed())
            report(started.getErrorMessage(), true);
    ImGui::EndDisabled();
    ui::tooltip(now.measure == Measure::silent ? "Nothing came back. Choose a sound with a quick attack, check the port, the channel and the input, then try again."
                : now.measure == Measure::done ? (Text("Measured: ") + Text(now.measuredSeconds * 1'000.0, 2) + " ms, within "
                                                  + Text(now.spreadSeconds * 1'000.0, 2) + " ms")
                                                     .toRawUTF8()
                                               : "Plays five short notes on the synth, with playback stopped, and listens for them. "
                                                 "Choose a sound with a quick attack.");

    // What comes back.
    const auto returned = std::find_if(node.parameters.begin(), node.parameters.end(),
                                       [](const auto& parameter) { return parameter.binding.endsWith(".external.return"); });
    const auto at = ImGui::GetCursorScreenPos();
    if (returned != node.parameters.end()) {
        ui::KnobStyle style;
        style.diameter = 26.0f;
        style.flags = ui::knobNoLabel | ui::knobBipolar;
        style.colour = colour;
        auto level = static_cast<float>(returned->value);
        const ui::LearnParameterScope learn(returned->binding, "Return", studio_.learnPrefix(track), studio_.trackName(track));
        ImGui::SetCursorScreenPos(ImVec2(at.x + dp(8.0f), at.y + dp(2.0f)));
        if (ui::knob("##returnLevel", &level, static_cast<float>(returned->minimum), static_cast<float>(returned->maximum), 0.0f, style))
            if (auto* slot = studio_.graphFor(track)) {
                (void) slot->graph().editorSetParameter(returned->binding, level);
                studio_.markDirty();
            }
        ui::tooltip((Text("Level of what comes back: ") + Text(level, 1) + " dB").toRawUTF8());
        ImGui::SetCursorScreenPos(ImVec2(at.x + dp(labels), at.y + dp(4.0f)));
        ImGui::TextColored(theme::vec(settings.returnBus == 0 ? p.textFaint : p.textDim), "%s",
                           settings.returnBus == 0            ? "No input chosen"
                           : now.measure == Measure::silent   ? "Nothing came back"
                                                              : "Coming back");
        ImGui::SetCursorScreenPos(ImVec2(at.x + dp(labels), at.y + dp(20.0f)));
        ui::meter("##returnMeter", ImVec2(width - dp(labels), dp(7.0f)), now.level, now.level, now.level, now.level, false);
    }
}

// ---- Its knobs --------------------------------------------------------------------------------------

void ExternalSynthView::drawKnobs(const TrackRef& track, const app::GraphDocument::EditorNode& node, const ImVec2 origin, const ImVec2 size,
                                  const ImU32 colour)
{
    const auto& p = theme::palette();
    auto* list = ImGui::GetWindowDrawList();
    const auto& parameters = synths_.settings(track).synth.parameters;
    const auto count = static_cast<int>(parameters.size());
    const auto pages = std::max(1, (count + perPage - 1) / perPage);
    if (pageOf_ != node.id) {
        pageOf_ = node.id;
        page_ = 0;
    }
    page_ = std::clamp(page_, 0, pages - 1);

    // The page's groups, its number, one more knob.
    const auto button = dp(19.0f);
    Text groups;
    for (int knob = page_ * perPage; knob < std::min(count, (page_ + 1) * perPage); ++knob)
        if (const auto& group = parameters[static_cast<std::size_t>(knob)].group;
            group.isNotEmpty() && !(Text::fromUTF8(" \xc2\xb7 ") + groups + Text::fromUTF8(" \xc2\xb7 ")).contains(Text::fromUTF8(" \xc2\xb7 ") + group + Text::fromUTF8(" \xc2\xb7 ")))
            groups << (groups.isNotEmpty() ? Text::fromUTF8(" \xc2\xb7 ") : Text()) << group;
    const auto controls = pages > 1 ? button * 3.0f + dp(44.0f) : button + dp(4.0f);
    ui::clippedText(list, ImVec2(origin.x + dp(2.0f), origin.y + dp(4.0f)), size.x - controls - dp(8.0f), p.textDim,
                    groups.isNotEmpty() ? groups.toRawUTF8() : "Its controls");
    ImGui::SetCursorScreenPos(ImVec2(origin.x + size.x - controls, origin.y + dp(1.0f)));
    if (pages > 1) {
        ImGui::BeginDisabled(page_ == 0);
        if (ui::iconButton(icon::chevronLeft, "Previous controls", false, 0, ImVec2(button, button)))
            --page_;
        ImGui::EndDisabled();
        const auto text = Text(page_ + 1) + " / " + Text(pages);
        ui::centredText(list, ImVec2(origin.x + size.x - controls + button, origin.y + dp(1.0f)),
                        ImVec2(origin.x + size.x - button * 2.0f - dp(4.0f), origin.y + dp(1.0f) + button), p.textDim, text.toRawUTF8());
        ImGui::SetCursorScreenPos(ImVec2(origin.x + size.x - button * 2.0f - dp(4.0f), origin.y + dp(1.0f)));
        ImGui::BeginDisabled(page_ + 1 >= pages);
        if (ui::iconButton(icon::chevronRight, "More of its controls", false, 0, ImVec2(button, button)))
            ++page_;
        ImGui::EndDisabled();
        ImGui::SetCursorScreenPos(ImVec2(origin.x + size.x - button, origin.y + dp(1.0f)));
    }
    ImGui::BeginDisabled(count >= external::knobCount);
    if (ui::iconButton(icon::add, "Add a knob: a name and the message it sends", false, 0, ImVec2(button, button))) {
        edited_ = {};
        edited_.knob = count;
        type(edited_.name, "Knob " + Text(count + 1));
        edited_.number = 1;
        edited_.maximum = 127.0;
        openEditor_ = true;
    }
    ImGui::EndDisabled();

    if (count == 0) {
        ImGui::SetCursorScreenPos(ImVec2(origin.x + dp(2.0f), origin.y + dp(34.0f)));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + size.x - dp(8.0f));
        ImGui::TextColored(theme::vec(p.textDim), "Choose the synth on the left, or add its knobs one at a time.");
        ImGui::PopTextWrapPos();
        return;
    }
    std::array<float, external::knobCount> values {};
    for (const auto& parameter : node.parameters)
        if (const auto at = parameter.binding.lastIndexOf(".external.knob"); at >= 0)
            if (const auto knob = parameter.binding.substring(at + 14).getIntValue() - 1; knob >= 0 && knob < external::knobCount)
                values[static_cast<std::size_t>(knob)] = static_cast<float>(parameter.value);
    const auto top = origin.y + dp(25.0f);
    const auto line = std::min(dp(66.0f), (size.y - dp(25.0f)) / rows);
    for (int place = 0; place < perPage; ++place) {
        const auto knob = page_ * perPage + place;
        if (knob >= count)
            break;
        if (!parameters[static_cast<std::size_t>(knob)].address.empty())
            drawKnob(track, node, knob, values[static_cast<std::size_t>(knob)],
                     ImVec2(origin.x + static_cast<float>(place % columns) * dp(cell), top + static_cast<float>(place / columns) * line), colour);
    }
}

void ExternalSynthView::drawKnob(const TrackRef& track, const app::GraphDocument::EditorNode& node, const int knob, const float place,
                                 const ImVec2 at, const ImU32 colour)
{
    const auto& p = theme::palette();
    auto* list = ImGui::GetWindowDrawList();
    const auto& settings = synths_.settings(track);
    const auto parameter = settings.synth.parameters[static_cast<std::size_t>(knob)];
    const auto touched = settings.touched[static_cast<std::size_t>(knob)];
    const auto binding = ExternalSynths::binding(node.id, knob);
    const auto diameter = 31.0f;
    ImGui::PushID(knob);
    auto value = place;
    ui::KnobStyle style;
    style.diameter = diameter;
    style.flags = ui::knobNoLabel;
    // One never set is dim: the synth's program has its say.
    style.colour = touched ? colour : theme::alpha(colour, 0.45f);
    style.steps = static_cast<int>(parameter.values.size());
    ImGui::SetCursorScreenPos(ImVec2(at.x + dp((cell - diameter) * 0.5f), at.y));
    {
        const ui::LearnParameterScope learn(binding, parameter.name, studio_.learnPrefix(track), studio_.trackName(track));
        if (ui::knob("##knob", &value, 0.0f, external::knobMaximum, static_cast<float>(parameter.placeOf(parameter.fallback)), style))
            synths_.setKnob(track, knob, value);
    }
    const auto hovered = ImGui::IsItemHovered();
    const auto active = ImGui::IsItemActive();
    auto text = parameter.text(value);
    if (hovered && !active)
        ImGui::SetTooltip("%s%s%s: %s\n%s%s\nDouble click: default. Right click: automate, edit.", parameter.group.toRawUTF8(),
                          parameter.group.isNotEmpty() ? " / " : "", parameter.name.toRawUTF8(), text.toRawUTF8(), spoken(parameter.address).toRawUTF8(),
                          touched ? "" : ", not sent until you move it");
    if (ImGui::BeginPopupContextItem("##menu")) {
        ImGui::TextDisabled("%s  (%s)", parameter.name.toRawUTF8(), spoken(parameter.address).toRawUTF8());
        if (ImGui::MenuItem("Default value"))
            synths_.setKnob(track, knob, parameter.placeOf(parameter.fallback));
        if (!parameter.values.empty() && ImGui::BeginMenu("Values")) {
            for (std::size_t index = 0; index < parameter.values.size(); ++index) {
                ImGui::PushID(static_cast<int>(index));
                const auto& [named, stands] = parameter.values[index];
                if (ImGui::MenuItem(named.toRawUTF8(), nullptr, parameter.valueAt(value) == stands))
                    synths_.setKnob(track, knob, parameter.placeOf(stands));
                ImGui::PopID();
            }
            ImGui::EndMenu();
        }
        if (studio_.canAutomate(track, binding)) {
            const auto automated = studio_.hasLane(track, binding);
            if (ImGui::MenuItem(automated ? "Show the automation" : "Automate in the arrangement")) {
                studio_.setShownLane(track, binding);
                studio_.setAutomationVisible(track, true);
                state_.selectTrack(track);
                state_.bringToFront = Panel::arrangement;
            }
            if (automated && ImGui::MenuItem("Clear the automation"))
                studio_.clearLane(track, binding);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Edit this knob...")) {
            edited_ = {};
            edited_.knob = knob;
            type(edited_.name, parameter.name);
            type(edited_.group, parameter.group);
            type(edited_.unit, parameter.unit);
            for (std::size_t kind = 0; kind < kinds.size(); ++kind)
                if (parameter.address.starts_with(kinds[kind].prefix) && (kinds[kind].last >= 0 || kind + 1 == kinds.size() || parameter.address == kinds[kind].prefix))
                    edited_.kind = static_cast<int>(kind);
            const auto rest = Text(parameter.address).fromFirstOccurrenceOf("/", false, false);
            edited_.number = rest.getIntValue();
            type(edited_.sysex, parameter.address.starts_with("sysex/") ? rest : Text());
            edited_.channel = parameter.channel;
            edited_.minimum = parameter.minimum;
            edited_.maximum = parameter.maximum;
            openEditor_ = true;
        }
        if (ImGui::MenuItem("Remove this knob")) {
            // Its place stays empty: the others keep theirs, and their lanes.
            auto changed = settings;
            auto& all = changed.synth.parameters;
            all[static_cast<std::size_t>(knob)] = {};
            while (!all.empty() && all.back().address.empty())
                all.pop_back();
            changed.touched.reset(static_cast<std::size_t>(knob));
            synths_.change(track, std::move(changed));
        }
        ImGui::EndPopup();
    }
    // Its name, then its value: none while the synth's program has its own.
    ImGui::PushFont(nullptr, ui::currentFontBase() * 0.76f);
    const auto width = dp(cell - 4.0f);
    const auto height = ImGui::GetFontSize() + dp(1.0f);
    const auto centred = [&](const Text& shown, const float y, const ImU32 shade) {
        const auto length = std::min(width, ImGui::CalcTextSize(shown.toRawUTF8()).x);
        ui::clippedText(list, ImVec2(at.x + (dp(cell) - length) * 0.5f, y), width + 1.0f, shade, shown.toRawUTF8());
    };
    const auto y = at.y + dp(diameter) + dp(1.0f);
    centred(parameter.name, y, p.textDim);
    centred(touched || active ? text : Text("-"), y + height, touched || active ? p.text : p.textFaint);
    ImGui::PopFont();
    ImGui::SetCursorScreenPos(ImVec2(at.x + dp(2.0f), y + height));
    auto typed = parameter.valueAt(value);
    if (ui::valueEntryButton("##number", ImVec2(width, height), typed, parameter.minimum, parameter.maximum, 1.0, parameter.unit.toRawUTF8()))
        synths_.setKnob(track, knob, parameter.placeOf(typed));
    ImGui::PopID();
}

void ExternalSynthView::drawKnobEditor(const TrackRef& track)
{
    if (!ImGui::BeginPopup("##knobEditor"))
        return;
    const auto wide = dp(210.0f);
    const auto field = [wide](const char* name) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::vec(theme::palette().textDim), "%s", name);
        ImGui::SameLine(dp(74.0f));
        ImGui::SetNextItemWidth(wide);
    };
    field("Name");
    ImGui::InputText("##name", edited_.name, sizeof(edited_.name));
    field("Group");
    ImGui::InputText("##group", edited_.group, sizeof(edited_.group));
    field("Message");
    auto& kind = edited_.kind;
    if (ImGui::BeginCombo("##kind", kinds[static_cast<std::size_t>(kind)].name)) {
        for (std::size_t index = 0; index < kinds.size(); ++index)
            if (ImGui::Selectable(kinds[index].name, static_cast<int>(index) == kind)) {
                kind = static_cast<int>(index);
                edited_.minimum = 0.0;
                edited_.maximum = index == 0 || index == 5 || index == 6 ? 127.0 : 16'383.0;
            }
        ImGui::EndCombo();
    }
    const auto& chosen = kinds[static_cast<std::size_t>(kind)];
    auto address = std::string(chosen.prefix);
    if (chosen.last >= 0) {
        field("Number");
        ImGui::InputInt("##number", &edited_.number, 1, 8);
        edited_.number = std::clamp(edited_.number, 0, chosen.last);
        address += std::to_string(edited_.number);
    } else if (address == "sysex/") {
        field("Bytes");
        ImGui::InputTextWithHint("##sysex", "f0 43 10 vv f7", edited_.sysex, sizeof(edited_.sysex));
        ui::tooltip("The whole message in hexadecimal; vv is where the value goes (hh ll for a fine one)");
        address += Text::fromUTF8(edited_.sysex).trim().toLowerCase().toStdString();
    }
    field("From, to");
    std::array range { edited_.minimum, edited_.maximum };
    if (ImGui::InputScalarN("##range", ImGuiDataType_Double, range.data(), 2, nullptr, nullptr, "%.0f"))
        edited_.minimum = range[0], edited_.maximum = range[1];
    field("Unit");
    ImGui::InputText("##unit", edited_.unit, sizeof(edited_.unit));
    field("Channel");
    ImGui::SliderInt("##channel", &edited_.channel, 0, 16, edited_.channel == 0 ? "The synth's" : "%d", ImGuiSliderFlags_AlwaysClamp);
    const auto fine = synthAddressOk(address) && edited_.name[0] != 0 && edited_.maximum > edited_.minimum;
    if (!fine)
        ImGui::TextColored(theme::vec(theme::palette().warn), "%s", synthAddressOk(address) ? "A name, and a range that goes up" : "Not a message a knob can send");
    ImGui::BeginDisabled(!fine);
    if (ui::primaryButton("OK", ImVec2(dp(90.0f), 0.0f))) {
        auto changed = synths_.settings(track);
        auto& all = changed.synth.parameters;
        const auto index = static_cast<std::size_t>(std::clamp(edited_.knob, 0, external::knobCount - 1));
        if (index >= all.size())
            all.resize(index + 1);
        auto& parameter = all[index];
        if (parameter.address != address)
            parameter.values.clear(), parameter.step = 1.0;
        parameter.address = address;
        parameter.name = Text::fromUTF8(edited_.name).trim();
        parameter.group = Text::fromUTF8(edited_.group).trim();
        parameter.unit = Text::fromUTF8(edited_.unit).trim();
        parameter.channel = edited_.channel;
        parameter.minimum = std::clamp(edited_.minimum, 0.0, parameter.full());
        parameter.maximum = std::clamp(edited_.maximum, parameter.minimum + 1.0, parameter.full());
        parameter.fallback = std::clamp(parameter.fallback, parameter.minimum, parameter.maximum);
        synths_.change(track, std::move(changed));
        page_ = static_cast<int>(index) / perPage;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel"))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

} // namespace cydaw::v2
