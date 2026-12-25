#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

// MIDI ports made for tests, in place of the machine's: the ones
// CYDAW_TEST_MIDI_PORTS names ("Sim Surface;Sim Synth"), each an input and an
// output. What is sent is kept with its time, what the hardware would say is
// given by say(), and a port can be unplugged and plugged again. No driver is
// asked anything while they are in use.
//
// CYDAW_TEST_MIDI_SYNTH ("Sim Synth;7.5") puts a synth on one of them: each
// note makes a click that comes back, that many milliseconds later, in the
// inputs of the loopback sound card (LoopbackDevice). It is alone in them: the
// card's outputs, heard there again, would go round and round.
namespace cydaw::midi::simulated {
struct Sent {
  std::vector<std::uint8_t> bytes;
  std::uint64_t at{}; // the monotonic clock's
};
[[nodiscard]] bool active();
// The ports plugged in now.
[[nodiscard]] std::vector<std::string> ports();
[[nodiscard]] bool plugged(const std::string &port);
bool plug(const std::string &port, bool in);
// What was sent to it from the `from`-th message on.
[[nodiscard]] std::vector<Sent> sent(const std::string &port,
                                     std::size_t from = 0);
void forget(const std::string &port);
// Another program holds the port: opening it fails.
void hold(const std::string &port, bool held);
[[nodiscard]] bool busy(const std::string &port);

// The hardware says something.
bool say(const std::string &port, std::span<const std::uint8_t> bytes);

// ---- For the device layer ----
bool send(const std::string &port, std::span<const std::uint8_t> bytes);
// The next message for an open input; false with none waiting.
bool read(const std::string &port, std::vector<std::uint8_t> &bytes);
[[nodiscard]] bool synthPlugged() noexcept;
// For the loopback card, before each of its blocks: what the synth plays into
// the inputs, added to them.
void playSynth(float *const *inputs, int channels, int frames, double rate,
               int inputLatency) noexcept;
} // namespace cydaw::midi::simulated
