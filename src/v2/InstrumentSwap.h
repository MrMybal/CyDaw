#pragma once

#include "../app/GraphDocument.h"

#include <functional>

// Two sorts of instruments play a track: a voice section (Opale, a sampler…:
// GraphDocument::replaceInstrument swaps those), and one card of its own that
// takes the notes and gives the sound (Poly Bass, Ambient Glass…). Here either
// goes in place of the other, what feeds its notes and what follows its sound
// kept.
namespace cydaw::v2::instrument_swap {

// Whether this type is an instrument in one card.
[[nodiscard]] bool oneCard(const app::GraphDocument& graph, const cydaw::base::Text& type);
// The one the graph plays; 0 when it is not played by such a card.
[[nodiscard]] std::uint64_t playing(const app::GraphDocument& graph);
// This instrument (a card's type, or an instrument preset's key) in place of
// the one the graph plays, or as its first one.
cydaw::base::Result replace(app::GraphDocument& graph, const cydaw::base::Text& instrument);
// A whole saved instrument graph (`put` loads it) in place of this one: the
// MIDI cards before the instrument there and the effects after it are put
// back round the new one. False, and nothing changed (`undo` loads the graph
// as it was), when they could not be.
bool replaceWhole(app::GraphDocument& graph, const std::function<void()>& put, const std::function<void()>& undo);

} // namespace cydaw::v2::instrument_swap
