#pragma once

#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#include <cydaw/base/Value.h>

#include <optional>
#include <string>
#include <utility>
#include <vector>

// Hardware synths as files anybody can read, change and share (JSON): the
// names of its controls and the messages they answer to (a controller, a pair,
// a non-registered or registered parameter, a system exclusive message), its
// channel, how many programs it has. "document" says which public document of
// its maker they come from. Those shipped are in Controllers/Synths beside
// CyDAW, those saved or imported in the Controllers location (Synths). An
// External Synth card keeps the whole of its own with the project: opened
// elsewhere, it needs no file.

namespace cydaw::v2 {

struct SynthParameter {
    cydaw::base::Text name;
    cydaw::base::Text group;
    cydaw::base::Text unit;
    // "cc/74", "cc14/1", "nrpn/300", "rpn/0", "bend", "pressure", "sysex/f0…vv…f7";
    // empty: a place left by a knob taken away (the others keep theirs).
    std::string address;
    double minimum {};
    double maximum { 127.0 };
    double fallback {}; // where its knob is until it is set
    double step { 1.0 };
    int channel {}; // 0: the synth's
    // Named values, when it is a choice: each its name and its value.
    std::vector<std::pair<cydaw::base::Text, double>> values;

    // The last value its message can say (127, 16383…).
    [[nodiscard]] double full() const;
    // A knob's place (0..127) and the value it says.
    [[nodiscard]] double valueAt(double place) const;
    [[nodiscard]] double placeOf(double value) const;
    [[nodiscard]] cydaw::base::Text text(double place) const;
    bool operator==(const SynthParameter&) const = default;
};

struct SynthFile {
    std::string id;
    cydaw::base::File file;
    bool shipped {};
    cydaw::base::Text name;
    cydaw::base::Text description;
    cydaw::base::Text documentTitle;
    cydaw::base::Text documentUrl;
    std::vector<cydaw::base::Text> ports;
    int channel {}; // 0: not said
    int programChannel {};
    int programs { 128 };
    std::vector<cydaw::base::Text> programNames;
    bool clock {};
    std::vector<SynthParameter> parameters;

    static constexpr const char* format = "CyDAW external synth";
    // Whether it is such a file, and why not.
    [[nodiscard]] static cydaw::base::Text problemOf(const cydaw::base::Value& content);
    [[nodiscard]] static std::optional<SynthFile> from(const cydaw::base::Value& content);
    [[nodiscard]] cydaw::base::Value toValue() const;
};

// Whether that address can be a synth's knob.
[[nodiscard]] bool synthAddressOk(const std::string& address);

class SynthFiles final {
public:
    void refresh();
    [[nodiscard]] const std::vector<SynthFile>& all() const { return synths_; }
    [[nodiscard]] const SynthFile* find(const std::string& id) const;
    // The one made for a port of that name (the longest word it holds).
    [[nodiscard]] const SynthFile* forPort(const cydaw::base::Text& port) const;
    [[nodiscard]] static cydaw::base::File shippedFolder();
    [[nodiscard]] static cydaw::base::File userFolder();
    // Kept with the person's own; its id.
    [[nodiscard]] std::string save(const SynthFile& synth, cydaw::base::Text& error);
    // One from elsewhere: under a name of its own (which it takes) when the
    // person has another of that name.
    [[nodiscard]] std::string import(SynthFile& synth, cydaw::base::Text& error);
    bool remove(const std::string& id);

private:
    std::vector<SynthFile> synths_;
};

} // namespace cydaw::v2
