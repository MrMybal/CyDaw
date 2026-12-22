#pragma once
#include <cydaw/midi/EventBuffer.h>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace cydaw::midi {

// The channels of what is played live, for an instrument whose channels 2 to
// 16 are the notes' own (each with its bend, over two octaves, as MPE does).
//   A keyboard set to one of them is no such controller: it plays as on the
//   first, its wheel as wide as the instrument's.
//   One that plays on several gives each note a channel: they are kept, from
//   the second it uses on.
// Audio thread; allocates nothing.
class LiveChannels final {
public:
  // From here on as if nothing had been played yet; the notes and the pedals
  // held are still let go of where they began.
  void reset() noexcept {
    only_ = -1;
    several_ = false;
  }
  [[nodiscard]] bool several() const noexcept { return several_; }

  // The channel (0 to 15) this message is heard on. (Through add, the first
  // channel is also put back to rest when the notes leave it.)
  int heard(const std::uint8_t *data, int size) noexcept {
    const int channel = data[0] & 0x0F;
    if (size < 2 || data[0] < 0x80 || data[0] >= 0xF0 || channel == 0)
      return channel;
    const int kind = data[0] & 0xF0;
    // (A keyboard's panic lets go on all sixteen: no sign of anything.)
    if (kind != 0xB0 || data[1] < 120) {
      if (only_ < 0)
        only_ = channel;
      else if (channel != only_)
        several_ = true;
    }
    const auto note = std::size_t(data[1] & 0x7F);
    auto &broughtBack = broughtBack_[std::size_t(channel)];
    if (kind == 0x90 && size >= 3 && data[2] > 0) {
      broughtBack.set(note, !several_);
      return several_ ? channel : 0;
    }
    if (kind == 0x80 || kind == 0x90) {
      // Let go where it began.
      const bool first = broughtBack.test(note);
      broughtBack.reset(note);
      return first ? 0 : channel;
    }
    // A bend, a pressure: on the first channel they are every note's.
    if (kind == 0xE0 || kind == 0xD0) {
      if (several_)
        return channel;
      if (kind == 0xE0)
        bent_ = size >= 3 && (data[1] != 0 || data[2] != 0x40);
      else
        pressed_ = data[1] != 0;
      return 0;
    }
    // Its controllers go with the notes it holds; a pedal comes up where it
    // went down.
    bool first = !several_ || broughtBack.any();
    if (kind == 0xB0 && size >= 3 && data[1] >= 64 && data[1] <= 69) {
      const auto pedal = std::size_t(data[1] - 64);
      auto &pedals = pedalsBack_[std::size_t(channel)];
      if (data[2] < 64)
        first = !several_ || pedals.test(pedal);
      pedals.set(pedal, first && data[2] >= 64);
    }
    return first ? 0 : channel;
  }

  // `from`, added to `into` on the channels it is heard on.
  template <class Buffer>
  void add(const Buffer &from, Buffer &into) noexcept {
    for (const auto event : from) {
      if (event.numBytes < 1)
        continue;
      if (event.numBytes > 3) {
        into.addEvent(event.data, event.numBytes, event.samplePosition);
        continue;
      }
      std::array<std::uint8_t, 3> bytes{};
      for (int i = 0; i < event.numBytes; ++i)
        bytes[std::size_t(i)] = event.data[i];
      if (bytes[0] >= 0x80 && bytes[0] < 0xF0) {
        const bool before = several_;
        bytes[0] = std::uint8_t((bytes[0] & 0xF0) |
                                heard(event.data, event.numBytes));
        // The notes have channels of their own from now on: what the first
        // one was given would stay on every note.
        if (several_ && !before) {
          constexpr std::array<std::uint8_t, 3> centred{0xE0, 0x00, 0x40};
          constexpr std::array<std::uint8_t, 2> light{0xD0, 0x00};
          if (std::exchange(bent_, false))
            into.addEvent(centred.data(), 3, event.samplePosition);
          if (std::exchange(pressed_, false))
            into.addEvent(light.data(), 2, event.samplePosition);
        }
      }
      into.addEvent(bytes.data(), event.numBytes, event.samplePosition);
    }
  }

private:
  int only_{-1};
  bool several_{};
  std::array<std::bitset<128>, 16> broughtBack_{};
  std::array<std::bitset<6>, 16> pedalsBack_{};
  // What the first channel was given, not at rest.
  bool bent_{}, pressed_{};
};
} // namespace cydaw::midi
