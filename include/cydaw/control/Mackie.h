#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The Mackie Control protocol: what most motor fader surfaces speak, or can be
// set to speak. Eight strips (a touch-sensitive motor fader, a V-Pot with its
// ring of lights, REC, SOLO, MUTE and SELECT buttons, two lines of seven
// letters, a meter), a master fader, banks, transport and a jog wheel.
// The protocol only: what the strips are is the application's business.

namespace cydaw::control {

class MackieSurface {
public:
    static constexpr int strips = 8;
    static constexpr int faders = 9; // the master is the last
    static constexpr int lettersPerStrip = 7;
    static constexpr std::uint8_t mainUnit = 0x14;
    static constexpr std::uint8_t extender = 0x15;

    // ---- What the surface says ----
    enum class Button : std::uint8_t {
        // The strips' own (Event::strip says which).
        arm, solo, mute, select, turn, touch,
        // What the V-Pots turn.
        assignTrack, assignSend, assignPan, assignPlugin, assignEq, assignInstrument,
        bankLeft, bankRight, channelLeft, channelRight, flip,
        function1, function2, function3, function4, function5, function6, function7, function8,
        save, undo, cancel, enter, marker, cycle, click,
        rewind, forward, stop, play, record,
        up, down, left, right, zoom, scrub,
        // One the application has no use for: Event::value says its note.
        other
    };
    struct Event {
        enum class Kind : std::uint8_t { fader, turned, button, jog };
        Kind kind { Kind::button };
        int strip { -1 };
        // The fader's place, 0..1; the steps turned; a button's 1 or 0.
        double value {};
        Button button { Button::other };
        [[nodiscard]] bool down() const noexcept { return value > 0.5; }
    };
    [[nodiscard]] static std::optional<Event> read(std::span<const std::uint8_t> message) noexcept;

    // ---- What it shows ----
    enum class Ring : std::uint8_t { off, dot, centred, filled, spread };
    struct Strip {
        double fader {};
        Ring ring { Ring::off };
        double turned {};
        std::string top;
        std::string bottom;
        bool arm {};
        bool solo {};
        bool mute {};
        bool select {};
        // 0..1 over the meter's lights, over 1 once it clipped.
        double level {};
    };
    struct View {
        std::array<Strip, strips> strip;
        double master {};
        bool playing {};
        bool stopped {};
        bool recording {};
        bool looping {};
        // Which assignment button is lit.
        Button assign { Button::assignPan };
        // Ten digits, a dot after the ones asked ("  12.03.01.000").
        std::string time;
        bool meters { true };
    };
    using Sink = std::function<void(std::vector<std::uint8_t>)>;

    explicit MackieSurface(std::uint8_t unit = mainUnit) noexcept : unit_(unit) {}
    // Says what differs from what the surface shows already. A fader held by a
    // hand is left alone, and goes where it belongs once let go.
    void show(const View& view, const Sink& sink);
    // It was unplugged, or its power went: everything is to be said again.
    void forget() noexcept;
    // A hand on a fader (read() said so).
    void touched(int fader, bool down) noexcept;
    [[nodiscard]] bool held(int fader) const noexcept { return fader >= 0 && fader < faders && touched_[static_cast<std::size_t>(fader)]; }

    // The lights of a ring for a place; the letters a display can show.
    [[nodiscard]] static std::uint8_t ringLights(Ring ring, double value) noexcept;
    [[nodiscard]] static std::string displayText(std::string_view utf8, std::size_t length);
    [[nodiscard]] static std::uint8_t noteOf(Button button, int strip = 0) noexcept;

private:
    void light(std::uint8_t note, bool on, const Sink& sink);
    std::uint8_t unit_ { mainUnit };
    std::array<int, faders> fader_ {};
    std::array<int, strips> ring_ {};
    std::array<int, strips> level_ {};
    std::array<int, 128> lights_ {};
    std::string text_;
    std::array<int, 10> digits_ {};
    std::array<bool, faders> touched_ {};
    bool known_ {};
};

} // namespace cydaw::control
