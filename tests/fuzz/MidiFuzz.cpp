// The MIDI files' reader, then what the piano roll asks of a file read.

#include "FuzzFile.h"

#include <cydaw/midi/StandardMidiFile.h>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, const std::size_t size)
{
    static const cydaw::fuzz::FuzzFolder folder;
    const auto file = folder.write("input.mid", data, size);
    cyaudio::MidiFile midi;
    if (cydaw::midi::loadStandardFile(file, midi).failed())
        return 0;
    for (const auto& track : midi.tracks) {
        (void) cydaw::midi::trackName(track);
        (void) cydaw::midi::pairedNotes(track);
        for (const auto& event : track) {
            (void) cydaw::midi::tempo(event);
            (void) cydaw::midi::signature(event);
        }
    }
    return 0;
}
