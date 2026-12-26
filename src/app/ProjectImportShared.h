#include <cydaw/base/Utilities.h>
#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#pragma once

#include "ProjectImport.h"

#include <cydaw/midi/StandardMidiFile.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

// What every project reader shares (ProjectImport*.cpp): levels, paths,
// colours, a clip's content repeated over its length.

namespace cydaw::app::project_import::shared {

// A document read whole from a compressed stream (a gzip'd set, a zip
// entry), up to a size: a small file can unpack to gigabytes. Empty when
// it is larger.
[[nodiscard]] inline cydaw::base::Text readBounded(cydaw::base::InputStream& input, const std::int64_t most = 512LL * 1024 * 1024)
{
    cydaw::base::MemoryOutputStream read;
    if (read.writeFromInputStream(input, most + 1) > most)
        return {};
    return read.toUTF8();
}

// A linear gain (1 = 0 dB) in decibels, -96 for silence.
[[nodiscard]] inline float linearToDb(const double gain)
{
    return gain > 0.0 ? cydaw::base::limit(-96.0f, 24.0f, static_cast<float>(20.0 * std::log10(gain))) : -96.0f;
}

// The last part of a path, whichever its separators.
[[nodiscard]] inline cydaw::base::Text fileNameOf(cydaw::base::Text path)
{
    path = path.replaceCharacter('\\', '/');
    return path.contains("/") ? path.fromLastOccurrenceOf("/", false, false) : path;
}

[[nodiscard]] inline std::uint32_t opaque(const std::uint8_t red, const std::uint8_t green, const std::uint8_t blue)
{
    return 0xff000000u | (static_cast<std::uint32_t>(red) << 16) | (static_cast<std::uint32_t>(green) << 8) | blue;
}

// The name a file taken out of a project gets on disk, from the one written in
// it: no folder, no character or device name Windows reads otherwise ("CON",
// "sound.wav:stream"), no more than 120 characters. Never empty.
[[nodiscard]] cydaw::base::Text safeFileName(const cydaw::base::Text& written, const cydaw::base::Text& fallback = "Audio");

// What a project may unpack on disk: a small archive can hold terabytes of
// silence. Far above any real project's size next to its archive's.
class ExtractionLimit {
public:
    explicit ExtractionLimit(const cydaw::base::File& archive);
    // False: one more file of this size (as the archive declares it) is
    // refused, for the limit or for the room left on the disk of `folder`.
    [[nodiscard]] bool take(std::int64_t bytes, const cydaw::base::File& folder);

    static constexpr int mostFiles = 20'000;
    static constexpr std::int64_t roomKept = 512LL * 1024 * 1024;

private:
    std::int64_t left_ {};
    int filesLeft_ { mostFiles };
};

// Written down as missing, with the reason when it is on a server.
void reportMissing(ImportedProject& out, const cydaw::base::File& projectFolder, const cydaw::base::Text& path);

// The audio file a project names: found where it says, or by its name
// under the project's folder; reported missing otherwise.
[[nodiscard]] inline cydaw::base::File audioFile(const cydaw::base::File& projectFolder, const cydaw::base::Text& path, ImportedProject& out)
{
    if (path.trim().isEmpty())
        return {};
    auto file = resolveProjectAudioFile(projectFolder, path);
    if (file == cydaw::base::File())
        reportMissing(out, projectFolder, path);
    return file;
}

// A clip's content of `contentLength` beats played over `length` beats,
// again and again when it loops: each pass (from, to in the content, and the
// beat it starts at in the clip).
inline void repeatContent(const double contentLength, const double length, const bool looping,
                          const std::function<void(double from, double to, double at)>& place)
{
    if (!looping || contentLength <= 1.0e-6 || contentLength >= length - 1.0e-6) {
        place(0.0, std::min(length, contentLength > 1.0e-6 ? contentLength : length), 0.0);
        return;
    }
    auto at = 0.0;
    for (auto pass = 0; at < length - 1.0e-6 && pass < 4'096; ++pass) {
        const auto to = std::min(contentLength, length - at);
        place(0.0, to, at);
        at += contentLength;
    }
}

// The notes of a stretch of content (from, to), moved to start at `at`;
// a note that runs past the stretch ends there.
inline void placeNotes(const std::vector<ImportedNote>& notes, const double from, const double to, const double at,
                       std::vector<ImportedNote>& into)
{
    // A clip's notes are bounded: a hostile file repeating a dense pattern
    // thousands of times would otherwise ask for gigabytes.
    constexpr std::size_t mostNotes = 1'000'000;
    for (const auto& note : notes) {
        if (into.size() >= mostNotes)
            return;
        if (note.startBeats < from - 1.0e-9 || note.startBeats >= to - 1.0e-9)
            continue;
        auto placed = note;
        placed.startBeats = note.startBeats - from + at;
        placed.lengthBeats = std::max(1.0e-3, std::min(note.lengthBeats, to - note.startBeats));
        into.push_back(placed);
    }
}

// What a MIDI file's track sends beside its notes, in beats.
[[nodiscard]] inline ImportedController controllerOf(const cydaw::midi::FileController& moved, const int ticksPerQuarter)
{
    ImportedController out { moved.what, {} };
    out.values.reserve(moved.values.size());
    for (const auto& value : moved.values)
        out.values.push_back({ static_cast<double>(value.tick) / ticksPerQuarter, midi::controllers::fromMessage(moved.what, value.value) });
    return out;
}

// The controllers of the same stretch, moved with it; each begins where it
// was by then.
inline void placeControllers(const std::vector<ImportedController>& moved, const double from, const double to, const double at,
                             std::vector<ImportedController>& into)
{
    constexpr std::size_t mostValues = 1'000'000;
    for (const auto& one : moved) {
        auto place = std::find_if(into.begin(), into.end(), [&one](const auto& known) { return known.what == one.what; });
        if (place == into.end())
            place = into.insert(into.end(), ImportedController { one.what, {} });
        const midi::controllers::Sample* before = nullptr;
        for (const auto& sample : one.values) {
            if (place->values.size() >= mostValues || sample.time >= to - 1.0e-9)
                break;
            if (sample.time <= from + 1.0e-9) {
                before = &sample;
                continue;
            }
            if (before != nullptr)
                place->values.push_back({ at, std::exchange(before, nullptr)->value });
            place->values.push_back({ sample.time - from + at, sample.value });
        }
        if (before != nullptr)
            place->values.push_back({ at, before->value });
    }
}

// Two mono files (a recording's left and right, as Ardour or an AAF keeps
// them) made into one stereo file in the folder for imported audio
// (importedAudioFolder()/<project>/<name>.wav); the left one when they cannot be.
[[nodiscard]] cydaw::base::File joinChannels(const cydaw::base::File& left, const cydaw::base::File& right, const cydaw::base::Text& project,
                                      const cydaw::base::Text& name, ImportedProject& out);

// A plug-in's name as hosts write it ("Serum (Xfer Records)"): its name and
// its maker.
inline void splitVendor(const cydaw::base::Text& written, cydaw::base::Text& name, cydaw::base::Text& vendor)
{
    auto text = written.trim();
    if (text.endsWithChar(')') && text.containsChar('(')) {
        const auto open = text.lastIndexOfChar('(');
        vendor = text.substring(open + 1, text.length() - 1).trim();
        name = text.substring(0, open).trim();
        // "(x64)", "(32 out)": not a maker.
        if (vendor.containsOnly("0123456789 xoutchanelsXOUT-") || vendor.isEmpty()) {
            name = text;
            vendor = {};
        }
        return;
    }
    name = text;
    vendor = {};
}

} // namespace cydaw::app::project_import::shared
