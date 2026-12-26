#pragma once

#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#include <cydaw/base/Value.h>

#include <string>
#include <vector>

// Ready-made controllers: files anybody can read, change and share (JSON).
// A profile holds one virtual device — its rules, the protocol it speaks, the
// assignments that are the same in every project — without any port: it is
// given one when it is applied. "ports" are words its port's name holds: a
// profile found that way is proposed, never applied by itself. "document"
// says which public document of the maker the addresses come from.
//
// Those shipped are in Controllers/Profiles beside CyDAW, those saved or
// imported in the Controllers location (Profiles).

namespace cydaw::v2 {

struct ControlProfile {
    std::string id;
    cydaw::base::File file;
    bool shipped {};
    cydaw::base::Text name;
    cydaw::base::Text description;
    cydaw::base::Text documentTitle;
    cydaw::base::Text documentUrl;
    std::vector<cydaw::base::Text> ports;
    std::string protocol;
    int controls {};
    cydaw::base::Value content;
};

class ControlProfiles final {
public:
    static constexpr const char* format = "CyDAW controller";

    // Read again from the folders.
    void refresh();
    [[nodiscard]] const std::vector<ControlProfile>& all() const { return profiles_; }
    [[nodiscard]] const ControlProfile* find(const std::string& id) const;
    // The one made for a port of that name (the longest word it holds).
    [[nodiscard]] const ControlProfile* forPort(const cydaw::base::Text& name) const;

    [[nodiscard]] static cydaw::base::File shippedFolder();
    [[nodiscard]] static cydaw::base::File userFolder();
    // Whether it is such a file, and why not.
    [[nodiscard]] static cydaw::base::Text problemOf(const cydaw::base::Value& content);
    // Kept with the person's own; its id.
    [[nodiscard]] std::string save(const cydaw::base::Text& name, const cydaw::base::Value& content, cydaw::base::Text& error);
    // One from elsewhere: under a name of its own when the person has another
    // of that name.
    [[nodiscard]] std::string import(const cydaw::base::Text& name, const cydaw::base::Value& content, cydaw::base::Text& error);
    bool remove(const std::string& id);

private:
    std::vector<ControlProfile> profiles_;
};

// A file's text: indented, readable.
bool writeReadable(const cydaw::base::File& file, const cydaw::base::Value& content);
// `name`, or "name 2", "name 3"…: the first whose file in the folder is not
// there, or holds that very content.
[[nodiscard]] cydaw::base::Text freeName(const cydaw::base::File& folder, const cydaw::base::Text& name, const cydaw::base::Value& content);

} // namespace cydaw::v2
