#include "SynthFiles.h"

#include "ControlProfiles.h"
#include "Locations.h"
#include "Widgets.h"

#include <cydaw/control/MidiReader.h>
#include <cydaw/engine/ExternalSynth.h>

#include <algorithm>
#include <charconv>
#include <cmath>

namespace cydaw::v2 {
namespace {

using cydaw::base::Text;
using cydaw::base::Value;

constexpr std::int64_t longest = 4 * 1024 * 1024;

Text word(const Value& value, const char* key) { return value.getProperty(key, {}).toString(); }

double number(const Value& value, const char* key, const double fallback)
{
    const auto said = value.getProperty(key, {});
    if (said.isVoid())
        return fallback;
    const auto got = static_cast<double>(said);
    return std::isfinite(got) ? got : fallback;
}

// "cc/74" is its kind and its number, "bend" its kind alone.
std::pair<std::string, int> partsOf(const std::string& address)
{
    const auto slash = address.find('/');
    if (slash == std::string::npos)
        return { address, -1 };
    auto place = -1;
    const auto* const end = address.data() + address.size();
    const auto [last, problem] = std::from_chars(address.data() + slash + 1, end, place);
    return { address.substr(0, slash), problem == std::errc {} && last == end ? place : -1 };
}

double fullOf(const std::string& address)
{
    if (address.starts_with("sysex/"))
        return address.find("hh") != std::string::npos ? 16'383.0 : address.find("nh") != std::string::npos ? 255.0 : 127.0;
    return address.starts_with("cc14/") || address.starts_with("nrpn/") || address.starts_with("rpn/") || address == "bend" ? 16'383.0 : 127.0;
}

std::optional<SynthParameter> parameterFrom(const Value& entry)
{
    SynthParameter parameter;
    if (static_cast<bool>(entry.getProperty("unused", false)))
        return parameter;
    parameter.address = word(entry, "address").trim().toLowerCase().toStdString();
    if (!synthAddressOk(parameter.address))
        return std::nullopt;
    parameter.name = word(entry, "name").trim();
    if (parameter.name.isEmpty())
        parameter.name = Text(parameter.address).toUpperCase();
    parameter.group = word(entry, "group").trim();
    parameter.unit = word(entry, "unit");
    const auto full = fullOf(parameter.address);
    parameter.minimum = std::clamp(number(entry, "minimum", 0.0), 0.0, full);
    parameter.step = std::clamp(number(entry, "step", 1.0), 1.0, full);
    // Written in steps (a bend range in semitones): the message says the
    // steps times their size.
    const auto most = full / parameter.step;
    parameter.maximum = std::clamp(number(entry, "maximum", std::floor(most)), parameter.minimum, most);
    if (parameter.maximum <= parameter.minimum)
        parameter.maximum = std::min(most, parameter.minimum + 1.0);
    parameter.channel = std::clamp(static_cast<int>(number(entry, "channel", 0.0)), 0, 16);
    if (const auto* values = entry.getProperty("values", {}).getArray()) {
        const auto count = values->size();
        for (int index = 0; index < count && index < 256; ++index) {
            const auto& item = values->getReference(index);
            // Spread over its course when only their names are given.
            const auto even = count > 1 ? parameter.minimum + (parameter.maximum - parameter.minimum) * index / (count - 1) : parameter.minimum;
            if (item.isObject())
                parameter.values.emplace_back(word(item, "name"), std::clamp(number(item, "value", even), 0.0, most));
            else
                parameter.values.emplace_back(item.toString(), std::round(even));
        }
    }
    parameter.fallback = std::clamp(number(entry, "default", parameter.minimum), parameter.minimum, parameter.maximum);
    return parameter;
}

std::optional<SynthFile> read(const cydaw::base::File& file, const bool shipped)
{
    if (file.getSize() > longest)
        return std::nullopt;
    auto synth = SynthFile::from(cydaw::base::JSON::parse(file.loadFileAsString()));
    if (synth) {
        synth->id = (shipped ? "" : "my/") + file.getFileNameWithoutExtension().toStdString();
        synth->file = file;
        synth->shipped = shipped;
    }
    return synth;
}

} // namespace

bool synthAddressOk(const std::string& address)
{
    if (address == "bend" || address == "pressure")
        return true;
    if (address.starts_with("sysex/"))
        return control::SysexPattern::parse(std::string_view(address).substr(6)).has_value();
    const auto [kind, place] = partsOf(address);
    if (place < 0)
        return false;
    // (The bank, a parameter's number and data, the notes off are messages of
    // their own.)
    if (kind == "cc")
        return place <= 119 && place != 0 && place != 32 && place != 6 && place != 38 && (place < 96 || place > 101);
    if (kind == "cc14")
        return place <= 31 && place != 0 && place != 6;
    return (kind == "nrpn" || kind == "rpn") && place <= 16'383;
}

double SynthParameter::full() const { return fullOf(address); }

double SynthParameter::valueAt(const double place) const
{
    const auto value = minimum + std::clamp(place / engine::external_synth::knobMaximum, 0.0, 1.0) * (maximum - minimum);
    if (values.empty())
        return std::round(value);
    return std::min_element(values.begin(), values.end(), [value](const auto& a, const auto& b) {
        return std::abs(a.second - value) < std::abs(b.second - value);
    })->second;
}

double SynthParameter::placeOf(const double value) const
{
    return std::clamp((value - minimum) / std::max(1.0e-9, maximum - minimum), 0.0, 1.0) * engine::external_synth::knobMaximum;
}

Text SynthParameter::text(const double place) const
{
    const auto value = valueAt(place);
    for (const auto& [named, at] : values)
        if (at == value)
            return named;
    return Text(static_cast<int>(std::lround(value))) + (unit.isNotEmpty() ? " " + unit : Text());
}

Text SynthFile::problemOf(const Value& content)
{
    if (!content.isObject() || word(content, "format") != format)
        return ui::Ls("Ce n'est pas un fichier de synth\xc3\xa9 externe CyDAW.", "Not a CyDAW external synth file.");
    if (static_cast<int>(content.getProperty("version", 0)) > 1)
        return ui::Ls("Fichier d'une version plus r\xc3\xa9""cente de CyDAW.", "File of a newer CyDAW.");
    if (!content.getProperty("parameters", {}).isArray())
        return ui::Ls("Ce fichier ne contient aucun r\xc3\xa9glage.", "The file holds no parameters.");
    return {};
}

std::optional<SynthFile> SynthFile::from(const Value& content)
{
    if (problemOf(content).isNotEmpty())
        return std::nullopt;
    SynthFile synth;
    synth.name = word(content, "name");
    synth.description = word(content, "description");
    const auto document = content.getProperty("document", {});
    synth.documentTitle = word(document, "title");
    synth.documentUrl = word(document, "url");
    const auto ports = content.getProperty("ports", {});
    if (const auto* list = ports.getArray())
        for (const auto& port : *list)
            if (const auto name = port.toString().trim(); name.isNotEmpty())
                synth.ports.push_back(name);
    synth.channel = std::clamp(static_cast<int>(number(content, "channel", 0.0)), 0, 16);
    const auto programs = content.getProperty("programs", {});
    synth.programChannel = std::clamp(static_cast<int>(number(programs, "channel", 0.0)), 0, 16);
    synth.programs = std::clamp(static_cast<int>(number(programs, "count", 128.0)), 0, 128);
    const auto names = programs.getProperty("names", {});
    if (const auto* list = names.getArray())
        for (const auto& name : *list)
            if (synth.programNames.size() < 128)
                synth.programNames.push_back(name.toString());
    synth.clock = static_cast<bool>(content.getProperty("clock", false));
    const auto parameters = content.getProperty("parameters", {});
    if (const auto* list = parameters.getArray())
        for (const auto& entry : *list)
            if (synth.parameters.size() < static_cast<std::size_t>(engine::external_synth::knobCount))
                if (auto parameter = parameterFrom(entry))
                    synth.parameters.push_back(std::move(*parameter));
    return synth;
}

Value SynthFile::toValue() const
{
    Value content(new cydaw::base::Object());
    auto& root = *content.getDynamicObject();
    root.setProperty("format", format);
    root.setProperty("version", 1);
    root.setProperty("name", name);
    if (description.isNotEmpty())
        root.setProperty("description", description);
    if (documentTitle.isNotEmpty() || documentUrl.isNotEmpty()) {
        Value document(new cydaw::base::Object());
        document.getDynamicObject()->setProperty("title", documentTitle);
        document.getDynamicObject()->setProperty("url", documentUrl);
        root.setProperty("document", document);
    }
    if (!ports.empty()) {
        cydaw::base::Array<Value> list;
        for (const auto& port : ports)
            list.add(port);
        root.setProperty("ports", list);
    }
    if (channel > 0)
        root.setProperty("channel", channel);
    if (programChannel > 0 || programs != 128 || !programNames.empty()) {
        Value said(new cydaw::base::Object());
        if (programChannel > 0)
            said.getDynamicObject()->setProperty("channel", programChannel);
        said.getDynamicObject()->setProperty("count", programs);
        if (!programNames.empty()) {
            cydaw::base::Array<Value> list;
            for (const auto& named : programNames)
                list.add(named);
            said.getDynamicObject()->setProperty("names", list);
        }
        root.setProperty("programs", said);
    }
    if (clock)
        root.setProperty("clock", true);
    cydaw::base::Array<Value> list;
    for (const auto& parameter : parameters) {
        Value entry(new cydaw::base::Object());
        auto& object = *entry.getDynamicObject();
        if (parameter.address.empty()) {
            object.setProperty("unused", true);
            list.add(entry);
            continue;
        }
        object.setProperty("name", parameter.name);
        if (parameter.group.isNotEmpty())
            object.setProperty("group", parameter.group);
        object.setProperty("address", Text(parameter.address));
        object.setProperty("default", parameter.fallback);
        if (parameter.minimum != 0.0)
            object.setProperty("minimum", parameter.minimum);
        if (parameter.maximum != std::floor(parameter.full() / parameter.step))
            object.setProperty("maximum", parameter.maximum);
        if (parameter.step != 1.0)
            object.setProperty("step", parameter.step);
        if (parameter.unit.isNotEmpty())
            object.setProperty("unit", parameter.unit);
        if (parameter.channel > 0)
            object.setProperty("channel", parameter.channel);
        if (!parameter.values.empty()) {
            cydaw::base::Array<Value> values;
            for (const auto& [named, at] : parameter.values) {
                Value value(new cydaw::base::Object());
                value.getDynamicObject()->setProperty("name", named);
                value.getDynamicObject()->setProperty("value", at);
                values.add(value);
            }
            object.setProperty("values", values);
        }
        list.add(entry);
    }
    root.setProperty("parameters", list);
    return content;
}

// ---- The files ----------------------------------------------------------------------------------

cydaw::base::File SynthFiles::shippedFolder()
{
    return ControlProfiles::shippedFolder().getSiblingFile("Synths");
}

cydaw::base::File SynthFiles::userFolder()
{
    return locations::folder(Location::controllers).getChildFile("Synths");
}

void SynthFiles::refresh()
{
    synths_.clear();
    for (const auto shipped : { true, false }) {
        const auto folder = shipped ? shippedFolder() : userFolder();
        if (!folder.isDirectory())
            continue;
        for (const auto& file : folder.findChildFiles(cydaw::base::File::findFiles, false, "*.json"))
            if (auto synth = read(file, shipped))
                synths_.push_back(std::move(*synth));
    }
    std::stable_sort(synths_.begin(), synths_.end(), [](const auto& a, const auto& b) {
        return a.shipped != b.shipped ? !a.shipped : a.name.compareNatural(b.name) < 0;
    });
}

const SynthFile* SynthFiles::find(const std::string& id) const
{
    const auto found = std::find_if(synths_.begin(), synths_.end(), [&id](const auto& synth) { return synth.id == id; });
    return found != synths_.end() ? &*found : nullptr;
}

const SynthFile* SynthFiles::forPort(const Text& port) const
{
    const SynthFile* best {};
    auto length = 0;
    for (const auto& synth : synths_)
        for (const auto& name : synth.ports)
            if (name.length() > length && port.containsIgnoreCase(name))
                best = &synth, length = name.length();
    return best;
}

std::string SynthFiles::save(const SynthFile& synth, Text& error)
{
    const auto stem = cydaw::base::File::createLegalFileName(synth.name).trim();
    if (stem.isEmpty()) {
        error = ui::Ls("Un nom est n\xc3\xa9""cessaire.", "A name is needed.");
        return {};
    }
    const auto file = userFolder().getChildFile(stem + ".json");
    if (!writeReadable(file, synth.toValue())) {
        error = ui::Ls("Fichier impossible \xc3\xa0 \xc3\xa9""crire : ", "The file cannot be written: ") + file.getFullPathName();
        return {};
    }
    refresh();
    return "my/" + stem.toStdString();
}

std::string SynthFiles::import(SynthFile& synth, Text& error)
{
    const auto name = freeName(userFolder(), synth.name, synth.toValue());
    if (name != synth.name.trim())
        synth.name = name;
    return save(synth, error);
}

bool SynthFiles::remove(const std::string& id)
{
    const auto* synth = find(id);
    if (synth == nullptr || synth->shipped)
        return false;
    const auto done = synth->file.moveToTrash() || !synth->file.existsAsFile();
    refresh();
    return done;
}

} // namespace cydaw::v2
