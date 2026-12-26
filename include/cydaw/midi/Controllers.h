#pragma once

#include "Message.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

// What a MIDI channel carries beside its notes: its 120 controllers, its
// pitch bend and its pressure, each by a number of its own.
namespace cydaw::midi::controllers {

inline constexpr int modulation = 1;
inline constexpr int expression = 11;
inline constexpr int sustain = 64;
// (120 to 127 are the channel's modes, not controllers.)
inline constexpr int numbered = 120;
inline constexpr int pitchBend = 128;
inline constexpr int pressure = 129;
inline constexpr int count = 130;

inline constexpr int bendCentre = 8'192;

[[nodiscard]] constexpr bool exists(const int what) noexcept
{
    return (what >= 0 && what < numbered) || what == pitchBend || what == pressure;
}
// The pedals: down or up, nothing between that a line could draw.
[[nodiscard]] constexpr bool isSwitch(const int what) noexcept { return what >= 64 && what <= 69; }
// Half of a longer message (a bank, a registered parameter): alone, or out
// of its order, it says something else than what it was sent for.
[[nodiscard]] constexpr bool isPartOfAnother(const int what) noexcept
{
    return what == 0 || what == 32 || what == 6 || what == 38 || (what >= 96 && what <= 101);
}
[[nodiscard]] constexpr int highest(const int what) noexcept { return what == pitchBend ? 16'383 : 127; }
// Where it goes back when nothing holds it any more (a pedal comes up, a bend
// back to the middle); -1: it stays where it was left, as a fader does.
[[nodiscard]] constexpr int restOf(const int what) noexcept
{
    return what == pitchBend ? bendCentre : what == pressure || isSwitch(what) ? 0 : -1;
}

// Its value as a lane has it: 0 to 127, the bend from -1 to 1.
[[nodiscard]] inline int toMessage(const int what, const double value) noexcept
{
    if (what == pitchBend)
        return std::clamp(bendCentre + static_cast<int>(std::lround(value * (value < 0.0 ? 8'192.0 : 8'191.0))), 0, 16'383);
    return std::clamp(static_cast<int>(std::lround(value)), 0, 127);
}
[[nodiscard]] constexpr double fromMessage(const int what, const int value) noexcept
{
    if (what == pitchBend)
        return static_cast<double>(value - bendCentre) / (value < bendCentre ? 8'192.0 : 8'191.0);
    return value;
}

// A value it was moved to, as a lane has it, at a time in the unit of the
// lane.
struct Sample {
    double time {};
    double value {};
};

// What a message moves, and where to; `what` -1: nothing of these.
struct Moved {
    int what { -1 };
    int channel { 1 };
    int value {};
};
[[nodiscard]] inline Moved movedBy(const std::uint8_t* const data, const int size) noexcept
{
    if (data == nullptr || size < 2)
        return {};
    const auto channel = (data[0] & 0x0f) + 1;
    switch (data[0] & 0xf0) {
    case 0xb0:
        return size >= 3 && data[1] < numbered ? Moved { data[1], channel, data[2] & 0x7f } : Moved {};
    case 0xd0:
        return { pressure, channel, data[1] & 0x7f };
    case 0xe0:
        return size >= 3 ? Moved { pitchBend, channel, (data[1] & 0x7f) | ((data[2] & 0x7f) << 7) } : Moved {};
    default:
        return {};
    }
}
[[nodiscard]] inline Message messageFor(const int what, const int channel, const int value)
{
    if (what == pitchBend)
        return Message::pitchWheel(channel, value);
    if (what == pressure)
        return Message::channelPressureChange(channel, value);
    return Message::controllerEvent(channel, what, value);
}

} // namespace cydaw::midi::controllers
