#include <cydaw/midi/Devices.h>
#include <cydaw/midi/LiveInput.h>
#include <cydaw/midi/SimulatedPorts.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
namespace cydaw::midi {
namespace {
base::Text identifier(const cyaudio::MidiDevicePorts &ports,
                      const cyaudio::MidiPortInfo &port, bool input) {
  cyaudio::MidiPortSelector s{ports.backend,
                              port.persistentIdentity ? port.persistentId
                                                      : std::string{},
                              port.name, input, !port.persistentIdentity};
  std::string encoded;
  return cyaudio::serializeMidiPortSelector(s, encoded) == cyaudio::Status::ok
             ? base::Text(encoded)
             : base::Text{};
}
bool resolve(const base::Text &id, bool input, cyaudio::MidiDevicePorts &ports,
             std::uint32_t &index, DeviceInfo &info) {
  if (cyaudio::enumerateMidiPorts(ports) != cyaudio::Status::ok)
    return false;
  cyaudio::MidiPortSelector selector;
  if (cyaudio::parseMidiPortSelector(id.toStdString(), selector) !=
          cyaudio::Status::ok ||
      selector.input != input)
    return false;
  if (cyaudio::resolveMidiPort(ports, selector, index) != cyaudio::Status::ok)
    return false;
  for (const auto &port : input ? ports.inputs : ports.outputs)
    if (port.index == index) {
      info = {base::Text(port.name), identifier(ports, port, input)};
      return true;
    }
  return false;
}
constexpr const char *simulatedPrefix = "simulated:";
// The simulated port an identifier names, empty when it is a real one's.
std::string simulatedName(const base::Text &id) {
  return simulated::active() && id.startsWith(simulatedPrefix)
             ? id.substring(int(std::string_view(simulatedPrefix).size()))
                   .toStdString()
             : std::string{};
}
} // namespace
base::Array<DeviceInfo> enumerateDevices(bool input) {
  base::Array<DeviceInfo> out;
  if (simulated::active()) {
    for (const auto &name : simulated::ports())
      out.add({base::Text::fromUTF8(name.c_str()),
               simulatedPrefix + base::Text::fromUTF8(name.c_str())});
    return out;
  }
  cyaudio::MidiDevicePorts ports;
  if (cyaudio::enumerateMidiPorts(ports) != cyaudio::Status::ok)
    return out;
  for (const auto &port : input ? ports.inputs : ports.outputs) {
    auto id = identifier(ports, port, input);
    if (id.isNotEmpty())
      out.add({base::Text(port.name), std::move(id)});
  }
  return out;
}
std::unique_ptr<Input> Input::openDevice(const base::Text &id,
                                         InputCallback *cb) {
  if (!cb)
    return {};
  if (simulated::active()) {
    const auto name = simulatedName(id);
    if (!simulated::plugged(name))
      return {};
    auto result = std::unique_ptr<Input>(
        new Input({base::Text::fromUTF8(name.c_str()), id}, cb));
    result->simulated_ = true;
    return result;
  }
  cyaudio::MidiDevicePorts ports;
  std::uint32_t index{};
  DeviceInfo info;
  if (!resolve(id, true, ports, index, info))
    return {};
  auto result = std::unique_ptr<Input>(new Input(std::move(info), cb));
  cyaudio::MidiInputOptions options;
  options.queuedMessages = 512;
  options.maximumMessageBytes = 65536;
  if (result->device_.open(index, options) != cyaudio::Status::ok)
    return {};
  return result;
}
void Input::run() {
  if (simulated_) {
    const auto name = info_.name.toStdString();
    std::vector<std::uint8_t> said;
    while (!threadShouldExit() && simulated::plugged(name)) {
      if (simulated::read(name, said))
        callback_->handleIncomingMidiMessage(
            this, Message(said.data(), int(said.size()),
                          double(monotonicNanoseconds()) * 1e-9));
      else
        wait(1);
    }
    lost_.store(true, std::memory_order_release);
    return;
  }
  std::array<std::uint8_t, 65536> bytes;
  while (!threadShouldExit()) {
    std::size_t size{};
    cyaudio::MidiInputTimestamp stamp;
    const auto status = device_.readTimed(bytes, size, stamp);
    if (status == cyaudio::Status::ok) {
      callback_->handleIncomingMidiMessage(
          this, Message(bytes.data(), int(size),
                        double(stamp.arrivalNanoseconds) * 1e-9));
      continue;
    }
    if (status != cyaudio::Status::end_of_stream)
      break;
    wait(1);
  }
  lost_.store(true, std::memory_order_release);
}

// ---- Outputs ----------------------------------------------------------------

struct Output::Port {
  DeviceInfo info;
  std::string simulated;
  std::mutex lock;
  cyaudio::MidiOutput device;
  std::atomic<bool> open{};
  std::atomic<std::uint32_t> openings{};

  // Opened now if it can be (the watcher's thread, or the one that asks).
  bool tryOpen() {
    if (open.load(std::memory_order_acquire))
      return true;
    DeviceInfo found;
    std::lock_guard hold(lock);
    if (simulated::active()) {
      if (simulated.empty() || !simulated::plugged(simulated) ||
          simulated::busy(simulated))
        return false;
    } else {
      cyaudio::MidiDevicePorts ports;
      std::uint32_t index{};
      if (!resolve(info.identifier, false, ports, index, found))
        return false;
      cyaudio::MidiOutput fresh;
      if (fresh.open(index) != cyaudio::Status::ok)
        return false;
      device = std::move(fresh);
      info.name = found.name;
    }
    openings.fetch_add(1, std::memory_order_acq_rel);
    open.store(true, std::memory_order_release);
    return true;
  }
  void close() {
    std::lock_guard hold(lock);
    open.store(false, std::memory_order_release);
    if (!simulated::active())
      device.close();
  }
};

namespace {
// The ports in use, and the thread that opens again those that went.
class OutputPorts {
  std::mutex lock_;
  std::condition_variable wake_;
  std::map<base::Text, std::weak_ptr<Output::Port>> ports_;
  std::thread watcher_;
  bool stop_{};

  void watch() {
    std::unique_lock hold(lock_);
    auto waiting = false;
    while (!stop_) {
      wake_.wait_for(hold, std::chrono::milliseconds(waiting ? 1'000 : 2'000));
      if (stop_)
        return;
      std::vector<std::shared_ptr<Output::Port>> used;
      for (auto it = ports_.begin(); it != ports_.end();)
        if (auto port = it->second.lock()) {
          used.push_back(std::move(port));
          ++it;
        } else
          it = ports_.erase(it);
      if (used.empty())
        continue;
      hold.unlock();
      // Asked here, never where the interface or the notes would wait.
      const auto present = enumerateDevices(false);
      for (const auto &port : used) {
        const auto there =
            std::any_of(present.begin(), present.end(), [&](const auto &info) {
              return info.identifier == port->info.identifier;
            });
        if (!there && port->open.load(std::memory_order_acquire))
          port->close();
        else if (there)
          (void)port->tryOpen();
      }
      waiting = std::any_of(used.begin(), used.end(), [](const auto &port) {
        return !port->open.load(std::memory_order_acquire);
      });
      used.clear();
      hold.lock();
    }
  }

public:
  ~OutputPorts() {
    {
      std::lock_guard hold(lock_);
      stop_ = true;
    }
    wake_.notify_all();
    if (watcher_.joinable())
      watcher_.join();
  }
  std::shared_ptr<Output::Port> port(const base::Text &id,
                                     const base::Text &name) {
    std::lock_guard hold(lock_);
    auto &known = ports_[id];
    auto shared = known.lock();
    if (!shared) {
      shared = std::make_shared<Output::Port>();
      shared->info = {name, id};
      shared->simulated = simulatedName(id);
      if (!shared->simulated.empty())
        shared->info.name = base::Text::fromUTF8(shared->simulated.c_str());
      known = shared;
    }
    if (!watcher_.joinable())
      watcher_ = std::thread([this] { watch(); });
    return shared;
  }
};
OutputPorts &outputPorts() {
  static OutputPorts made;
  return made;
}
} // namespace

std::unique_ptr<Output> Output::openDevice(const base::Text &id) {
  if (id.isEmpty())
    return {};
  auto port = outputPorts().port(id, {});
  if (!port->tryOpen())
    return {};
  auto result = std::make_unique<Output>();
  result->port_ = std::move(port);
  return result;
}
std::unique_ptr<Output> Output::waitFor(const base::Text &id,
                                        const base::Text &name) {
  if (id.isEmpty())
    return {};
  auto result = std::make_unique<Output>();
  result->port_ = outputPorts().port(id, name);
  (void)result->port_->tryOpen();
  return result;
}
Output::~Output() = default;
const base::Text &Output::getIdentifier() const { return port_->info.identifier; }
base::Text Output::getName() const {
  std::lock_guard hold(port_->lock);
  return port_->info.name;
}
bool Output::isOpen() const noexcept {
  return port_->open.load(std::memory_order_acquire);
}
std::uint32_t Output::openings() const noexcept {
  return port_->openings.load(std::memory_order_acquire);
}
bool Output::send(std::span<const std::uint8_t> bytes) {
  if (bytes.empty() || !isOpen())
    return false;
  std::lock_guard hold(port_->lock);
  if (simulated::active()) {
    if (simulated::send(port_->simulated, bytes))
      return true;
  } else {
    const auto status = port_->device.send(bytes);
    if (status == cyaudio::Status::ok)
      return true;
    // A message the driver refuses (its form, its size) is no port that went.
    if (status == cyaudio::Status::invalid_argument)
      return false;
    port_->device.close();
  }
  port_->open.store(false, std::memory_order_release);
  return false;
}
} // namespace cydaw::midi
