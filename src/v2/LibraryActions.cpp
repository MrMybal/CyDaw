#include "LibraryActions.h"

#include "Presets.h"
#include "Studio.h"
#include "Widgets.h"

#include <cydaw/engine/InstrumentContainers.h>

#include <algorithm>
#include <set>

namespace cydaw::v2 {

using cydaw::base::File;
using cydaw::base::Result;
using cydaw::base::Text;
using library::Kind;
using What = LibraryCatalog::What;

namespace {

Text quoted(const Text& name)
{
    return ui::Ls("« ", "\"") + name + ui::Ls(" »", "\"");
}

} // namespace

LibraryActions::LibraryActions(Studio& studio, UiState& state, LibraryCatalog& catalog)
    : studio_(studio), state_(state), catalog_(catalog)
{
}

void LibraryActions::report(const Text& text, const bool error)
{
    if (text.isEmpty())
        return;
    state_.status = text;
    state_.statusIsError = error;
    state_.statusTime = ImGui::GetTime();
}

void LibraryActions::setTarget(std::optional<Place> place)
{
    target_ = std::move(place);
    targetSerial_ = studio_.trackRefsSerial();
}

void LibraryActions::tick()
{
    if (target_ && targetSerial_ != studio_.trackRefsSerial())
        target_.reset();
}

std::optional<TrackRef> LibraryActions::track() const
{
    if (target_ && target_->track)
        return target_->track;
    if (target_ && target_->newTrack)
        return std::nullopt;
    if (state_.selectedTrack && (state_.selectedTrack->master || studio_.isValid(*state_.selectedTrack)))
        return state_.selectedTrack;
    return std::nullopt;
}

// An instrument that takes the place of another on a track, its effects kept.
// CyDAW's older modules are a card of their own: on a new track alone.
bool LibraryActions::awaitsInstrument(const TrackRef& track) const
{
    const auto* slot = track.midi ? studio_.graphFor(track) : nullptr;
    if (slot == nullptr)
        return false;
    const auto& nodes = slot->graph().editorNodes();
    return std::none_of(nodes.begin(), nodes.end(), [](const auto& node) { return node.typeKey != "midi-input" && node.typeKey != "master"; });
}

// Why it cannot go on that track; empty when it can.
Text LibraryActions::cannot(const Item& item, const TrackRef& track) const
{
    const auto pad = track.pad >= 0;
    if (item.instrument) {
        if (!track.midi && !studio_.isReplacerPad(track))
            return ui::Ls("Un instrument va sur une piste instrument", "An instrument goes on an instrument track");
        if (pad && (engine::instrument_container::isContainerType(item.key.toStdString()) || item.what == What::plugin
                    || item.what == What::myChain))
            return ui::Ls("Pas dans un pad ou une couche", "Not in a pad or a layer");
        return {};
    }
    if (item.what == What::plugin && (track.midi || track.master || pad))
        return ui::Ls("Les effets externes vont sur les pistes audio", "External effects go on audio tracks");
    if (item.notes && !track.midi)
        return ui::Ls("Un effet MIDI va sur une piste instrument", "A MIDI effect goes on an instrument track");
    if (!item.notes && awaitsInstrument(track))
        return ui::Ls("Mettez d'abord un instrument sur cette piste", "Put an instrument on this track first");
    return {};
}

std::vector<LibraryActions::Choice> LibraryActions::choices(const Item& item) const
{
    std::vector<Choice> list;
    const auto add = [&list](Choice choice) { list.push_back(std::move(choice)); };
    const auto onto = track();
    const auto name = onto ? studio_.trackName(onto->owner()) : Text();
    const auto fetch = item.missing && !item.generated
                           ? ui::Ls("Télécharger ", "Download ") + ui::sizeText(item.missingBytes) + ui::Ls(", puis charger", ", then load") : Text();
    if (item.kind == Kind::project) {
        add({ Verb::open, ui::Ls("Ouvrir un nouveau projet", "Open as a new project"), {}, {} });
        add({ Verb::reveal, ui::Ls("Montrer dans l'explorateur", "Show in the file explorer"), {}, {} });
        return list;
    }
    if (item.kind == Kind::bank) {
        const auto busy = studio_.banks().busy();
        if (item.missing)
            add({ Verb::download,
                  (item.generated ? ui::Ls("Fabriquer ses sons (", "Make its sounds (") : ui::Ls("Télécharger (", "Download ("))
                      + ui::sizeText(item.missingBytes) + ")",
                  {}, {} });
        if (item.branch != "absent")
            add({ Verb::showSounds, ui::Ls("Voir ses sons", "See its sounds"), {}, {} });
        if (item.branch != "absent")
            add({ Verb::remove, ui::Ls("Supprimer du disque…", "Remove from the disk…"), {},
                  busy ? ui::Ls("Un téléchargement est en cours", "A download is running") : Text() });
        return list;
    }
    if (target_ && (target_->pad || target_->newPad || target_->replacer != 0)) {
        Choice choice { Verb::load,
                        target_->replacer != 0 ? ui::Ls("Donner au Replacer", "Give to the Replacer")
                        : target_->pad         ? ui::Ls("Mettre sur ce pad", "Put on this pad")
                                               : ui::Ls("Ajouter", "Add"),
                        *target_, {} };
        if (!item.instrument)
            choice.refused = ui::Ls("Un instrument va ici", "An instrument goes here");
        if (fetch.isNotEmpty())
            choice.label = fetch;
        add(std::move(choice));
    } else if (item.instrument) {
        Place fresh;
        fresh.newTrack = true;
        const auto replacing = onto && cannot(item, *onto).isEmpty();
        if (replacing) {
            Place place = target_ && target_->track ? *target_ : Place {};
            place.track = onto;
            auto label = item.what == What::myChain
                             ? ui::Ls("Remplacer toute la chaîne de ", "Replace the whole chain of ") + quoted(name)
                             : ui::Ls("Remplacer l'instrument de ", "Replace the instrument of ") + quoted(name);
            if (fetch.isNotEmpty())
                label = fetch;
            add({ Verb::load, std::move(label), std::move(place), {} });
        }
        if (!onto || !onto->master)
            if (!(target_ && target_->track && target_->track->pad >= 0))
                add({ Verb::load, !replacing && fetch.isNotEmpty() ? fetch : ui::Ls("Sur une nouvelle piste", "On a new track"), fresh, {} });
        if (item.what == What::sampled && item.hasModel) {
            Place place = replacing ? list.front().place : fresh;
            add({ Verb::model, ui::Ls("En modèle de son (rien à télécharger)", "As a sound model (nothing to download)"), std::move(place), {} });
        }
        if (item.missing)
            add({ Verb::download, item.generated ? ui::Ls("Fabriquer ses sons", "Make its sounds") : ui::Ls("Seulement télécharger", "Only download"), {}, {} });
    } else {
        if (onto) {
            Place place = target_ && target_->track ? *target_ : Place {};
            place.track = onto;
            const auto ahead = place.before != 0 || place.branch.has_value();
            add({ Verb::load, ahead ? ui::Ls("Insérer ici, sur ", "Insert here, on ") + quoted(name) : ui::Ls("Ajouter à ", "Add to ") + quoted(name),
                  std::move(place), cannot(item, *onto) });
        } else {
            add({ Verb::load, ui::Ls("Ajouter à une piste", "Add to a track"), {}, ui::Ls("Choisissez d'abord une piste", "Choose a track first") });
        }
        if (!(onto && onto->isMaster()) && !target_ && !item.notes && item.what != What::plugin) {
            Place master;
            master.track = Studio::masterTrack();
            add({ Verb::load, ui::Ls("Sur le master", "On the master"), std::move(master), {} });
        }
    }
    if ((item.kind == Kind::instrument || item.kind == Kind::effect) && item.what == What::device)
        add({ Verb::showPresets, ui::Ls("Voir ses préréglages", "See its presets"), {}, {} });
    if (item.file != File() && item.what != What::plugin && item.personal) {
        if (item.what == What::preset || item.what == What::myChain)
            add({ Verb::rename, ui::Ls("Renommer…", "Rename…"), {}, {} });
        add({ Verb::erase, ui::Ls("Supprimer…", "Remove…"), {}, {} });
    }
    if (item.file != File())
        add({ Verb::reveal, ui::Ls("Montrer dans l'explorateur", "Show in the file explorer"), {}, {} });
    return list;
}

std::vector<LibraryActions::Choice> LibraryActions::soundChoices(const Text& path) const
{
    std::vector<Choice> list;
    const auto onto = track();
    if (target_ && (target_->pad || target_->newPad)) {
        list.push_back({ Verb::load, ui::Ls("Mettre sur ce pad", "Put on this pad"), *target_, {} });
    } else {
        if (onto && !onto->midi && !onto->master) {
            Place place;
            place.track = onto;
            list.push_back({ Verb::load, ui::Ls("Poser sur ", "Put on ") + quoted(studio_.trackName(*onto)), std::move(place), {} });
        }
        Place fresh;
        fresh.newTrack = true;
        list.push_back({ Verb::load, ui::Ls("Sur une nouvelle piste audio", "On a new audio track"), std::move(fresh), {} });
        list.push_back({ Verb::sampler, ui::Ls("En instrument (échantillonneur)", "As an instrument (sampler)"), {}, {} });
    }
    list.push_back({ Verb::similar, ui::Ls("Sons similaires", "Similar sounds"), {},
                     studio_.semantic().available() ? Text() : ui::Ls("La recherche par le sens n'est pas installée", "Search by meaning is not installed") });
    list.push_back({ Verb::foundry, ui::Ls("Ouvrir dans la Fonderie", "Open in the Foundry"), {}, {} });
    list.push_back({ Verb::deck, ui::Ls("Charger sur une platine", "Load on a deck"), {}, {} });
    list.push_back({ Verb::reveal, ui::Ls("Montrer dans l'explorateur", "Show in the file explorer"), {}, {} });
    list.push_back({ Verb::copyPath, ui::Ls("Copier le chemin", "Copy the path"), {}, {} });
    (void) path;
    return list;
}

Text LibraryActions::doubleClick(const Kind kind) const
{
    const auto onto = track();
    if (target_ && (target_->pad || target_->newPad || target_->replacer != 0))
        return ui::Ls("à la place choisie", "to the chosen place");
    switch (kind) {
    case Kind::sound:
        return onto && !onto->midi && !onto->master ? ui::Ls("sur ", "on ") + quoted(studio_.trackName(*onto))
                                                    : ui::Ls("nouvelle piste audio", "new audio track");
    case Kind::instrument:
    case Kind::model:
        return onto && onto->midi ? ui::Ls("remplace l'instrument de ", "replaces the instrument of ") + quoted(studio_.trackName(onto->owner()))
                                  : ui::Ls("nouvelle piste", "new track");
    case Kind::effect:
        return onto ? ui::Ls("ajoute à ", "adds to ") + quoted(studio_.trackName(onto->owner())) : ui::Ls("choisissez une piste", "choose a track");
    case Kind::preset:
        return onto ? ui::Ls("sur ", "on ") + quoted(studio_.trackName(onto->owner())) : ui::Ls("nouvelle piste", "new track");
    case Kind::project: return ui::Ls("ouvre le projet", "opens the project");
    case Kind::bank: return ui::Ls("montre ses sons", "shows its sounds");
    }
    return {};
}

bool LibraryActions::download(const Item& item)
{
    auto& banks = studio_.banks();
    Text error;
    if (item.kind == Kind::bank) {
        const auto missing = banks.missingOfBank(item.key);
        if (missing.empty()) {
            report(ui::Ls("Déjà là", "Already here"));
            return true;
        }
        banks.download(item.name, missing);
    } else if (!studio_.downloadFactoryInstrument(item.key, error)) {
        report(error, true);
        return false;
    }
    report((item.generated ? ui::Ls("Fabrication de ", "Making ") : ui::Ls("Téléchargement de ", "Downloading ")) + item.name);
    return true;
}

// On an instrument track (or a pad): in place of what it plays, its effects
// kept, or on one just made.
Result LibraryActions::putInstrument(const Item& item, const TrackRef track, const bool fresh)
{
    Text error;
    const auto cardOf = [this, &track](const Text& type) -> std::uint64_t {
        if (const auto* slot = studio_.graphFor(track))
            for (const auto& node : slot->graph().editorNodes())
                if (node.typeKey == type)
                    return node.id;
        return 0;
    };
    switch (item.what) {
    case What::device: {
        const auto instrument = Studio::instrumentOfCard(item.key);
        if (instrument.isNotEmpty())
            return studio_.replaceInstrument(track, instrument, item.name);
        return studio_.insertDevice(track, item.key);
    }
    case What::sampled:
        if (track.pad >= 0)
            return studio_.applyInstrument(track, "factory:" + item.key, error) ? Result::ok() : Result::fail(error);
        if (item.missing)
            (void) studio_.downloadFactoryInstrument(item.key, error);
        return studio_.addFactoryInstrument(item.key, error, false, track) ? Result::ok() : Result::fail(error);
    case What::mine:
        return studio_.insertLibraryDevice(track, item.file);
    case What::plugin:
        return studio_.engine().setMidiTrackPlugin(track.midiId, item.file);
    case What::model: {
        const auto shipped = !item.personal && item.key.isNotEmpty();
        if (shipped && track.pad < 0)
            return studio_.addFactoryInstrument(item.key, error, true, track) ? Result::ok() : Result::fail(error);
        if (const auto made = studio_.replaceInstrument(track, "sound-model-synth", item.name); made.failed())
            return made;
        return studio_.loadSoundModel(item.file, track, error) ? Result::ok() : Result::fail(error);
    }
    case What::preset: {
        const auto preset = presets::read({ item.name, item.file, !item.personal }, "device", error);
        if (!preset.isObject())
            return Result::fail(error);
        // The instrument it is a setting of: the one there, or put there.
        auto card = cardOf(item.key);
        if (card == 0) {
            const auto instrument = Studio::instrumentOfCard(item.key);
            const auto put = instrument.isNotEmpty() ? studio_.replaceInstrument(track, instrument, fresh ? Text() : item.device)
                                                     : studio_.insertDevice(track, item.key);
            if (put.failed())
                return put;
            card = cardOf(item.key);
        }
        if (card == 0 || !studio_.applyDevicePreset(track, card, preset, error))
            return Result::fail(error.isNotEmpty() ? error : ui::Ls("Préréglage non appliqué", "The preset could not be applied"));
        if (const auto holder = studio_.devicePresetHolder(track, card))
            studio_.setPresetName(holder->key, item.name);
        return Result::ok();
    }
    case What::chain:
        return fresh ? studio_.insertDevice(track, item.key) : studio_.replaceInstrument(track, item.key, item.name);
    case What::myChain: {
        const auto preset = presets::read({ item.name, item.file, !item.personal }, "chain", error);
        if (!preset.isObject() || !studio_.applyChainPreset(track, preset, error))
            return Result::fail(error);
        return Result::ok();
    }
    default:
        return Result::fail(ui::Ls("Pas un instrument", "Not an instrument"));
    }
}

Result LibraryActions::putEffect(const Item& item, const TrackRef& track, const Place& place)
{
    Text error;
    std::set<std::uint64_t> had;
    if (const auto* slot = studio_.graphFor(track))
        for (const auto& node : slot->graph().editorNodes())
            had.insert(node.id);
    switch (item.what) {
    case What::device:
        if (place.branch)
            return studio_.insertDeviceInBranch(track, item.key, place.branch->first, place.branch->second);
        return studio_.insertDeviceBefore(track, item.key, place.before);
    case What::mine:
        return studio_.insertLibraryDeviceBefore(track, item.file, place.before);
    case What::plugin:
        return studio_.engine().setTrackPlugin(track.audioIndex, item.file);
    case What::preset: {
        const auto preset = presets::read({ item.name, item.file, !item.personal }, "device", error);
        if (!preset.isObject())
            return Result::fail(error);
        if (place.branch) {
            if (const auto put = studio_.insertDeviceInBranch(track, item.key, place.branch->first, place.branch->second); put.failed())
                return put;
            if (const auto* slot = studio_.graphFor(track))
                for (const auto& node : slot->graph().editorNodes())
                    if (node.typeKey == item.key && !had.contains(node.id))
                        return studio_.applyDevicePreset(track, node.id, preset, error) ? Result::ok() : Result::fail(error);
            return Result::fail(ui::Ls("Préréglage non appliqué", "The preset could not be applied"));
        }
        if (const auto put = studio_.addDevicePreset(track, item.key, preset, place.before); put.failed())
            return put;
        if (const auto* slot = studio_.graphFor(track))
            for (const auto& node : slot->graph().editorNodes())
                if (node.typeKey == item.key && !had.contains(node.id))
                    if (const auto holder = studio_.devicePresetHolder(track, node.id))
                        studio_.setPresetName(holder->key, item.name);
        return Result::ok();
    }
    case What::chain:
        return studio_.addFactoryChain(track, item.key, place.before);
    case What::myChain: {
        const auto preset = presets::read({ item.name, item.file, !item.personal }, "chain", error);
        return preset.isObject() ? studio_.addEffectGraph(track, preset.getProperty("graph", {}), item.name, place.before) : Result::fail(error);
    }
    default:
        return Result::fail(ui::Ls("Pas un effet", "Not an effect"));
    }
}

bool LibraryActions::load(const Item& item, Place place)
{
    if (item.kind == Kind::project) {
        state_.templateToOpen = item.file;
        catalog_.addRecent(item.id);
        return true;
    }
    auto result = Result::ok();
    std::optional<TrackRef> onto = place.newTrack ? std::nullopt : place.track ? place.track : track();
    Text error;
    if (place.replacer != 0) {
        // The Replacer's own instrument: one put there, then the one asked for.
        const auto key = Studio::instrumentOfCard(item.key);
        if (!onto || !item.instrument) {
            report(ui::Ls("Un instrument va ici", "An instrument goes here"), true);
            return false;
        }
        if (item.what == What::device && key.isNotEmpty()) {
            result = studio_.setReplacerInstrument(*onto, place.replacer, key);
        } else if (item.what == What::sampled) {
            result = studio_.setReplacerInstrument(*onto, place.replacer, "factory:" + item.key);
        } else {
            if (studio_.replacerInstrumentName(*onto, place.replacer).isEmpty())
                result = studio_.setReplacerInstrument(*onto, place.replacer, "opale-instrument");
            const auto inside = result.wasOk() ? studio_.replacerInstrument(*onto, place.replacer) : std::nullopt;
            if (inside)
                result = cannot(item, *inside).isNotEmpty() ? Result::fail(cannot(item, *inside)) : putInstrument(item, *inside, false);
        }
    } else if (place.pad || place.newPad) {
        if (!onto || !item.instrument) {
            report(ui::Ls("Un pad joue un instrument", "A pad plays an instrument"), true);
            return false;
        }
        // Said before a pad or a layer is made for it.
        auto inside = onto->owner();
        inside.pad = static_cast<int>(place.pad.value_or(0));
        if (const auto why = cannot(item, inside); why.isNotEmpty()) {
            report(why, true);
            return false;
        }
        // A pad (its key), or a layer, more: made with the instrument asked
        // for when it is one of the list, else with a first one replaced.
        auto pad = place.pad;
        if (!pad) {
            const auto key = item.what == What::sampled ? "factory:" + item.key
                             : item.what == What::device && Studio::instrumentOfCard(item.key).isNotEmpty() ? Studio::instrumentOfCard(item.key)
                                                                                                           : Text("opale-instrument");
            pad = place.note >= 0 ? studio_.addRackPad(*onto, place.note, key, error) : studio_.addLayer(*onto, key, error);
            if (!pad) {
                report(error, true);
                return false;
            }
            if (item.what == What::sampled || key != "opale-instrument" || item.key == "opale-synth") {
                catalog_.addRecent(item.id);
                ++loaded_;
                report(item.name);
                return true;
            }
        }
        const auto key = item.what == What::sampled ? "factory:" + item.key
                         : item.what == What::device ? (Studio::instrumentOfCard(item.key).isNotEmpty() ? Studio::instrumentOfCard(item.key) : item.key)
                         : item.what == What::chain  ? item.key
                                                     : Text();
        if (key.isNotEmpty()) {
            if (!studio_.setRackPadInstrument(*onto, *pad, key, error))
                result = Result::fail(error);
        } else {
            inside.pad = static_cast<int>(*pad);
            result = putInstrument(item, inside, false);
        }
        if (result.failed() && !place.pad)
            (void) studio_.removeRackPad(*onto, *pad);
    } else if (item.instrument) {
        const auto fresh = !onto || cannot(item, *onto).isNotEmpty();
        if (fresh) {
            onto = studio_.addMidiTrack(item.name);
            if (!onto) {
                report(ui::Ls("La piste n'a pas pu être créée", "The track could not be made"), true);
                return false;
            }
        }
        result = putInstrument(item, *onto, fresh);
        if (result.failed() && fresh)
            (void) studio_.removeTrack(*onto, false);
        else if (fresh)
            studio_.setTrackName(*onto, item.name);
    } else {
        if (!onto) {
            report(ui::Ls("Choisissez d'abord une piste", "Choose a track first"), true);
            return false;
        }
        const auto why = cannot(item, *onto);
        result = why.isNotEmpty() ? Result::fail(why) : putEffect(item, *onto, place);
    }
    if (result.failed()) {
        report(result.getErrorMessage(), true);
        return false;
    }
    studio_.markDirty();
    if (onto && onto->pad < 0 && !(state_.selectedTrack && *state_.selectedTrack == *onto))
        state_.selectTrack(*onto);
    catalog_.addRecent(item.id);
    ++loaded_;
    const auto where = onto ? studio_.trackName(onto->owner()) : Text();
    report(where.isNotEmpty() && where != item.name ? item.name + Text::fromUTF8("  \xe2\x86\x92  ") + where : item.name);
    return true;
}

bool LibraryActions::run(const Item& item, const Choice& choice)
{
    if (choice.refused.isNotEmpty()) {
        report(choice.refused, true);
        return false;
    }
    switch (choice.verb) {
    case Verb::load:
    case Verb::open:
        return load(item, choice.place);
    case Verb::model: {
        // The same instrument, from its model.
        auto model = item;
        model.what = What::model;
        model.missing = false;
        return load(model, choice.place);
    }
    case Verb::download:
        return download(item);
    case Verb::reveal:
        item.file.revealToUser();
        return true;
    default:
        return false;
    }
}

bool LibraryActions::runSound(const Text& path, const Choice& choice)
{
    if (choice.refused.isNotEmpty()) {
        report(choice.refused, true);
        return false;
    }
    const File file(path);
    auto& engine = studio_.engine();
    Text error;
    switch (choice.verb) {
    case Verb::load: {
        if (choice.place.pad || choice.place.newPad) {
            const auto onto = choice.place.track ? choice.place.track : track();
            if (!onto)
                return false;
            const auto note = choice.place.note >= 0 ? choice.place.note
                              : choice.place.pad ? (studio_.rackPad(*onto, *choice.place.pad) != nullptr ? studio_.rackPad(*onto, *choice.place.pad)->note : -1) : -1;
            if (!studio_.loadRackPadSample(onto->owner(), note, file, error)) {
                report(error, true);
                return false;
            }
        } else if (choice.place.track && !choice.place.newTrack) {
            std::uint64_t clip {};
            if (const auto added = engine.addAudioClipFromFile(choice.place.track->audioIndex, file, engine.position(), &clip); added.failed()) {
                report(added.getErrorMessage(), true);
                return false;
            }
            studio_.markDirty();
        } else if (const auto made = studio_.addAudioTrack(file, engine.position())) {
            state_.selectTrack(*made);
        } else {
            report(ui::Ls("Ce son n'a pas pu être posé", "This sound could not be put down"), true);
            return false;
        }
        catalog_.addRecent("sound:" + path.toStdString());
        ++loaded_;
        report(file.getFileNameWithoutExtension());
        return true;
    }
    case Verb::sampler:
        if (const auto made = studio_.newSamplerTrack({ file }, error)) {
            state_.selectTrack(*made);
            catalog_.addRecent("sound:" + path.toStdString());
            ++loaded_;
            return true;
        }
        report(error, true);
        return false;
    case Verb::foundry:
        state_.foundryOpen = file;
        state_.mode = AppMode::foundry;
        return true;
    case Verb::deck:
        state_.djLoad = std::make_pair(-1, file);
        state_.mode = AppMode::dj;
        return true;
    case Verb::reveal:
        file.revealToUser();
        return true;
    case Verb::copyPath:
        ImGui::SetClipboardText(path.toRawUTF8());
        return true;
    default:
        return false;
    }
}

bool LibraryActions::drop(const std::string& id, const Place& place)
{
    const auto data = catalog_.data();
    const auto* item = data != nullptr ? data->find(id) : nullptr;
    if (item == nullptr)
        return false;
    // Dropped on a track that cannot take it: an instrument makes its own.
    if (item->instrument && place.track && cannot(*item, *place.track).isNotEmpty() && !place.pad && !place.newPad) {
        Place fresh;
        fresh.newTrack = true;
        return load(*item, fresh);
    }
    return load(*item, place);
}

} // namespace cydaw::v2
