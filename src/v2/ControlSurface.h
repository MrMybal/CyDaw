#pragma once

#include "ControlTargets.h"

#include <cydaw/control/Control.h>
#include <cydaw/control/Mackie.h>

#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

// Motor fader surfaces: what the strips of the devices set to a protocol
// (VirtualDevice::protocol, "mackie" or "mackie-xt" for an extender) are in
// CyDAW. Every surface shows a part of the same row of tracks, eight strips
// each, in the order of the devices; the banks move them all. The faders are
// the volumes (the master its own), the V-Pots the pans or, with PLUG-IN or
// INSTRUMENT, the settings of the selected track's devices; FLIP exchanges the
// two. Runs on the message thread, thirty times a second.

namespace cydaw::v2 {

class Studio;
struct UiState;

[[nodiscard]] inline bool isSurfaceProtocol(const std::string& protocol) noexcept
{
    return protocol == "mackie" || protocol == "mackie-xt";
}

class ControlSurfaces final {
public:
    ControlSurfaces(Studio& studio, UiState& state, ControlTargets& targets);

    // The devices set to a protocol, in their order.
    void configure(const std::vector<control::VirtualDevice>& devices);
    [[nodiscard]] bool empty() const noexcept { return surfaces_.empty(); }
    [[nodiscard]] bool hears(std::string_view input) const noexcept;
    // A message of a surface's input: whether it meant something.
    bool receive(std::string_view input, const control::RawMessage& message);
    // Says to the surfaces what changed.
    using Send = std::function<void(const std::string& output, std::span<const std::uint8_t> bytes)>;
    void show(const Send& send);
    // An output was opened again: its surface knows nothing any more.
    void forget(std::string_view output);

    // How it is now, for the window and the control port.
    enum class Turns { pan, devices };
    struct State {
        int bank {};
        int page {};
        int pages { 1 };
        bool flipped {};
        Turns turns { Turns::pan };
    };
    [[nodiscard]] State state() const { return state_; }
    // What a strip shows: its track's name, what its V-Pot turns, both values.
    struct StripText {
        cydaw::base::Text track;
        cydaw::base::Text turned;
        cydaw::base::Text value;
        double fader {};
        double place {};
    };
    [[nodiscard]] std::vector<StripText> strips(std::string_view device) const;

private:
    struct Surface {
        std::string device;
        std::string input;
        std::string output;
        bool extender {};
        int first {};
        control::MackieSurface mackie;
        // What each fader last asked, not to fight the hand.
        std::array<double, control::MackieSurface::faders> asked {};
    };
    struct Turned {
        std::string target;
        cydaw::base::Text label;
        cydaw::base::Text value;
        double place {};
        double usual { 0.5 };
        bool centred {};
    };
    [[nodiscard]] std::vector<TrackRef> row() const;
    [[nodiscard]] std::optional<TrackRef> trackAt(int strip) const;
    // The settings of the selected track's devices, in their order.
    [[nodiscard]] std::vector<Turned> settings() const;
    [[nodiscard]] std::optional<Turned> turnedBy(int strip, const std::vector<Turned>& settings) const;
    [[nodiscard]] int stripCount() const noexcept;
    void move(int by);
    void turnPage(int by);
    void press(control::MackieSurface::Button button, int strip);
    void jog(double steps);

    Studio& studio_;
    UiState& ui_;
    ControlTargets& targets_;
    std::vector<Surface> surfaces_;
    State state_;
    bool scrubbing_ {};
};

} // namespace cydaw::v2
