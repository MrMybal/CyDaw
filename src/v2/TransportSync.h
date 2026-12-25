#include <cydaw/integration/CyAudioCoreDeviceManager.h>
#include <cydaw/midi/Devices.h>
#include <cydaw/midi/LiveInput.h>
#include <cydaw/audio/Devices.h>
#include <cydaw/base/Properties.h>
#include <cydaw/base/File.h>
#pragma once
#include <functional>


#include <memory>
namespace cydaw::v2 {
// Transport only: no audio device is opened or changed. Callbacks run on the message thread.
class TransportSync final {
public:
    struct State {
        bool playing {};
        double seconds {}, bpm { 120.0 };
        // The place in quarter notes, for a target with a tempo map (the
        // arrangement: `bpm` is only its first tempo). Negative: not told, one
        // tempo everywhere. In an Update, where to go: `seconds` otherwise.
        double beats { -1.0 };
        int numerator { 4 }, denominator { 4 };
        bool available { true };
    };
    struct Update {
        State state;
        bool play {}, position {}, tempo {};
    };
    using Read = std::function<State(int)>;
    using Apply = std::function<void(int, const Update&)>;
    TransportSync(cydaw::base::PropertiesFile&, cydaw::integration::DeviceManager&, bool saveSettings, Read, Apply);
    ~TransportSync();
    void draw(bool& visible);
    void drawButton(bool& visible);
    cydaw::base::Value command(const cydaw::base::Value&);
    [[nodiscard]] bool active() const;
    // Its traffic, for the lights: messages received and sent; what it
    // does, in a line (empty: off).
    [[nodiscard]] std::uint64_t receivedCount() const;
    [[nodiscard]] std::uint64_t sentCount() const;
    [[nodiscard]] cydaw::base::Text statusText() const;
    // The MIDI output it sends the clock to now (empty: none).
    [[nodiscard]] cydaw::base::Text clockPort() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}
