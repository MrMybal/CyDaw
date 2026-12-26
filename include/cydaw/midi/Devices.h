#pragma once
#include "EventBuffer.h"
#include <cyaudio/io/MidiDevice.h>
#include <cydaw/base/Thread.h>
#include <cydaw/base/Value.h>
#include <memory>
#include <span>
namespace cydaw::midi {
struct DeviceInfo {
  base::Text name, identifier;
};
class Input;
class InputCallback {
public:
  virtual ~InputCallback() = default;
  virtual void handleIncomingMidiMessage(Input *, const Message &) = 0;
};
// Enumeration identifiers encode Core selectors, never a transient port index:
// a port has the same one, and the same name, whatever else is plugged in.
base::Array<DeviceInfo> enumerateDevices(bool input);
// A port's name without the number the system's list gives it ("Keys 2" being
// the third port of Windows: "Keys").
std::string steadyPortName(std::string_view backend, std::string_view name);
// The same for a name of this computer's system.
base::Text steadyPortName(const base::Text &name);
// A saved identifier as they are written now (they held that number before);
// anything else as it is.
base::Text portIdentifier(const base::Text &saved);
// The name an identifier holds, for a port that is not there; empty when it
// holds none.
base::Text portNameIn(const base::Text &identifier);
class Input final : private base::Thread {
  cyaudio::MidiInput device_;
  DeviceInfo info_;
  bool simulated_{};
  std::atomic<bool> lost_{};
  InputCallback *callback_{};
  Input(DeviceInfo info, InputCallback *cb)
      : Thread("CyDaw MIDI input"), info_(std::move(info)), callback_(cb) {}
  void run() override;

public:
  ~Input() override { stop(); }
  static base::Array<DeviceInfo> getAvailableDevices() {
    return enumerateDevices(true);
  }
  static std::unique_ptr<Input> openDevice(const base::Text &, InputCallback *);
  void start() { startThread(); }
  void stop() {
    signalThreadShouldExit();
    notify();
    stopThread(-1);
  }
  // Its port went: nothing comes from it any more, it is to be opened again.
  bool lost() const { return lost_.load(std::memory_order_acquire); }
  const base::Text &getIdentifier() const { return info_.identifier; }
  const base::Text &getName() const { return info_.name; }
};
// A port to send to. Those who send to the same one share it (a driver lets a
// program open it once): the tracks' notes, a synth's clock, a surface's
// lights. A port that is unplugged is opened again by itself once it is back;
// what is sent meanwhile is lost.
class Output final {
public:
  struct Port;

private:
  std::shared_ptr<Port> port_;

public:
  static base::Array<DeviceInfo> getAvailableDevices() {
    return enumerateDevices(false);
  }
  // Open now; none when it is not there, or another program holds it.
  static std::unique_ptr<Output> openDevice(const base::Text &);
  // The same, opened as soon as it can be (`name`: how to call it meanwhile).
  static std::unique_ptr<Output> waitFor(const base::Text &,
                                         const base::Text &name = {});
  ~Output();
  const base::Text &getIdentifier() const;
  base::Text getName() const;
  bool isOpen() const noexcept;
  // How many times it was opened: once more, and the hardware may have
  // forgotten everything.
  std::uint32_t openings() const noexcept;
  // Whether it left. May wait for the driver: never on the audio thread.
  bool send(std::span<const std::uint8_t> bytes);
  void sendMessageNow(const Message &message) {
    (void)send({message.getRawData(), std::size_t(message.getRawDataSize())});
  }
  void sendBlockOfMessagesNow(const EventBuffer &events) {
    for (const auto event : events)
      sendMessageNow(event.getMessage());
  }
};
} // namespace cydaw::midi
