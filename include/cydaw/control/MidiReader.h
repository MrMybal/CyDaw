#pragma once

#include "Control.h"

#include <array>
#include <bitset>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Fine MIDI. Some controls say their value in more than one message, or in a
// message of their own maker:
//   "cc14/<ch>/<0..31>"      a controller and its fine half (n and n + 32)
//   "nrpn/<ch>/<0..16383>"   a non-registered parameter (CC 99, 98, then 6, 38)
//   "rpn/<ch>/<0..16383>"    a registered one (CC 101, 100, then 6, 38)
//   "nrpnstep/…", "rpnstep/…"  the same parameters moved by steps (CC 96, 97):
//                            an encoder's ticks, two's complement
//   "sysex/<bytes>"          a system exclusive message, written in
//                            hexadecimal with a mark where its value is
// MidiReader puts the messages of one port together; toMidiMessages() says a
// value back the same way. Without JUCE and without a device, so it is tested
// as the engine is.

namespace cydaw::control {

// ---- Addresses made of several messages -----------------------------------------------------

struct FineAddress {
    enum class Kind : std::uint8_t { cc14, nrpn, rpn, nrpnStep, rpnStep };
    Kind kind { Kind::cc14 };
    int channel { 1 };
    int number {};
    bool operator==(const FineAddress&) const = default;
};
[[nodiscard]] std::optional<FineAddress> fineAddress(std::string_view address) noexcept;

// Whether an address is one of the messages another one is made of (a half of
// a pair, a parameter's number and its data), or the same parameter by steps.
[[nodiscard]] bool partOf(std::string_view part, std::string_view whole) noexcept;

// Every message that says it, in order (one for the addresses of Control.h);
// empty for an address that is not MIDI's.
[[nodiscard]] std::vector<std::vector<std::uint8_t>> toMidiMessages(const RawMessage& message);

// ---- System exclusive -----------------------------------------------------------------------

// A system exclusive message as an address: two characters a byte, from f0 to
// f7. In place of bytes: "vv" a value of 7 bits; "hh" and "ll" the high and
// low 7 bits of a value of 14; "nh" and "nl" the high and low half of a value
// of 8 bits, a half a byte; "xx" any byte (sent as 00); "k<n>" the checksum
// some makers put before f7, over the bytes from the n-th on (in hexadecimal,
// f0 being 0).
class SysexPattern {
public:
    static constexpr std::size_t longest = 64;
    [[nodiscard]] static std::optional<SysexPattern> parse(std::string_view text);
    // What two or more messages have in common, a mark where they differ; one
    // message alone: itself. None when they are not the same message with
    // another value.
    [[nodiscard]] static std::optional<SysexPattern> common(std::span<const std::vector<std::uint8_t>> messages);

    [[nodiscard]] std::string text() const;
    // The value a message says, 0..1 (1 for one without a value); none when it
    // is another message.
    [[nodiscard]] std::optional<double> read(std::span<const std::uint8_t> bytes) const noexcept;
    [[nodiscard]] std::vector<std::uint8_t> write(double value) const;
    [[nodiscard]] bool hasValue() const noexcept;
    bool operator==(const SysexPattern&) const = default;

private:
    enum class Kind : std::uint8_t { byte, value, high, low, highNibble, lowNibble, any, checksum };
    struct Part {
        Kind kind { Kind::byte };
        std::uint8_t byte {};
        bool operator==(const Part&) const = default;
    };
    std::vector<Part> parts_;
    [[nodiscard]] int course() const noexcept;
};

// ---- A port's messages, put together --------------------------------------------------------

class MidiReader {
public:
    using Sink = std::function<void(const RawMessage&)>;

    // The system exclusive messages controls listen to: those are said with
    // their value; the others under 32 bytes as they are.
    void watch(std::vector<SysexPattern> patterns);

    // A message as it came, and when (milliseconds). Says every address it
    // moves: a half of a pair under its own number too, as controls may
    // listen to it alone.
    void receive(const std::uint8_t* bytes, std::size_t size, double milliseconds, const Sink& sink);
    // What waited for a second half that did not come.
    void flush(double milliseconds, const Sink& sink);
    // The last system exclusive messages heard, for learning their value.
    [[nodiscard]] const std::vector<std::vector<std::uint8_t>>& recentSysex() const noexcept { return recent_; }
    void forgetSysex() { recent_.clear(); }

private:
    enum class Selected : std::uint8_t { none, nrpn, rpn };
    struct Half {
        int number { -1 };
        int value {};
        double at {};
    };
    struct Channel {
        std::array<int, 32> high {};
        std::bitset<32> pairs;
        // The last controller of the channel, when it may be a first half.
        Half before;
        // A first half of a known pair, waiting for the second.
        Half waiting;
        Selected selected { Selected::none };
        int parameterHigh { -1 };
        int parameterLow { -1 };
        Half data;
    };
    void controller(int channel, int number, int value, double at, const Sink& sink);
    void data(int channel, int coarse, int fine, const Sink& sink);
    void settle(int channel, const Sink& sink);
    [[nodiscard]] static std::string parameterAddress(const char* kind, int channel, const Channel& state);

    std::array<Channel, 16> channels_ {};
    // The parameters that say their fine half too.
    std::set<int> fine_;
    std::vector<SysexPattern> patterns_;
    std::vector<std::vector<std::uint8_t>> recent_;
};

// ---- Learning -------------------------------------------------------------------------------

// What a control moved now sends, from the messages it makes: a pair or a
// parameter rather than their halves, an encoder's ticks rather than a knob
// near its end, a fader on the bend rather than a wheel that springs back.
class AddressLearner {
public:
    struct Learnt {
        std::string address;
        ControlKind kind { ControlKind::knob };
        std::vector<Modifier> chain;
    };
    void reset() noexcept;
    // A message of the control that moves; the first one starts the listening.
    void hear(const RawMessage& message, double milliseconds);
    [[nodiscard]] bool listening() const noexcept { return !heard_.empty(); }
    // What it is, once enough was heard (or nothing more came for a while).
    [[nodiscard]] std::optional<Learnt> decide(double milliseconds, const MidiReader* reader = nullptr) const;

private:
    struct Heard {
        RawMessage message;
        double at {};
    };
    std::vector<Heard> heard_;
};

// The encoding an encoder's 7-bit values speak, from several of them (0 two's
// complement, 1 offset from 64, 2 sign bit, 3 found as it turns); none when
// they are a knob's.
[[nodiscard]] std::optional<int> encoderEncoding(std::span<const int> values) noexcept;

} // namespace cydaw::control
