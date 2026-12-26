#include <cydaw/midi/Devices.h>
#include <cydaw/midi/LiveInput.h>
#include <cydaw/midi/SimulatedPorts.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
namespace cydaw::midi {
namespace {
// Core's form, and ours: the same fields, but the name is without the number
// the system's list gives the port.
constexpr std::string_view coreForm = "CyDSP.MidiPort/1/";
constexpr std::string_view ownForm = "CyDaw.MidiPort/2/";

base::Text written(const cyaudio::MidiPortSelector &selector) {
  std::string encoded;
  if (cyaudio::serializeMidiPortSelector(selector, encoded) !=
          cyaudio::Status::ok ||
      !encoded.starts_with(coreForm))
    return {};
  return base::Text(std::string(ownForm) + encoded.substr(coreForm.size()));
}
bool readSelector(const base::Text &id, cyaudio::MidiPortSelector &selector) {
  auto text = id.toStdString();
  if (text.starts_with(ownForm))
    text = std::string(coreForm) + text.substr(ownForm.size());
  return cyaudio::parseMidiPortSelector(text, selector) == cyaudio::Status::ok;
}

struct Named {
  std::uint32_t index{};
  DeviceInfo info;
};
// The ports there are, each with a name and an identifier of its own (two of
// the same name: "Keys", "Keys #2").
std::vector<Named> named(const cyaudio::MidiDevicePorts &ports, bool input) {
  std::vector<Named> out;
  std::map<std::string, int> names;
  std::set<base::Text> taken;
  for (const auto &port : input ? ports.inputs : ports.outputs) {
    const auto name = steadyPortName(ports.backend, port.name);
    auto shown = name;
    if (const auto count = ++names[name]; count > 1)
      shown += " #" + std::to_string(count);
    cyaudio::MidiPortSelector selector{
        ports.backend, port.persistentIdentity ? port.persistentId : "",
        port.persistentIdentity ? name : shown, input,
        !port.persistentIdentity};
    auto id = written(selector);
    if (id.isNotEmpty() && taken.contains(id)) {
      selector.name = shown;
      id = written(selector);
    }
    if (id.isEmpty() || !taken.insert(id).second)
      continue;
    out.push_back({port.index, {base::Text(shown), std::move(id)}});
  }
  return out;
}
bool resolve(const base::Text &id, bool input, std::uint32_t &index,
             DeviceInfo &info) {
  cyaudio::MidiDevicePorts ports;
  if (cyaudio::enumerateMidiPorts(ports) != cyaudio::Status::ok)
    return false;
  const auto wanted = portIdentifier(id);
  for (auto &port : named(ports, input))
    if (port.info.identifier == wanted) {
      index = port.index;
      info = std::move(port.info);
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
std::string steadyPortName(const std::string_view backend,
                           const std::string_view name) {
  const auto digit = [](const char c) { return c >= '0' && c <= '9'; };
  auto end = name.size();
  const auto number = [&] {
    const auto from = end;
    while (end > 0 && digit(name[end - 1]))
      --end;
    return end < from;
  };
  // Windows: "name 3". ALSA: "client:port 20:0".
  const auto found =
      backend == "winmm" ? number()
      : backend == "alsa"
          ? number() && end > 0 && name[--end] == ':' && number()
          : false;
  if (!found || end < 2 || name[end - 1] != ' ')
    return std::string(name);
  return std::string(name.substr(0, end - 1));
}
base::Text steadyPortName(const base::Text &name) {
#if defined(_WIN32)
  constexpr std::string_view backend = "winmm";
#elif defined(__linux__)
  constexpr std::string_view backend = "alsa";
#else
  constexpr std::string_view backend{};
#endif
  return base::Text::fromUTF8(
      steadyPortName(backend, name.toStdString()).c_str());
}
base::Text portIdentifier(const base::Text &saved) {
  cyaudio::MidiPortSelector selector;
  if (!saved.startsWith(std::string(coreForm).c_str()) ||
      !readSelector(saved, selector))
    return saved;
  selector.name = steadyPortName(selector.backend, selector.name);
  const auto now = written(selector);
  return now.isNotEmpty() ? now : saved;
}
base::Text portNameIn(const base::Text &identifier) {
  cyaudio::MidiPortSelector selector;
  if (!readSelector(portIdentifier(identifier), selector))
    return {};
  return base::Text::fromUTF8(selector.name.c_str());
}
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
  for (auto &port : named(ports, input))
    out.add(std::move(port.info));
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
  std::uint32_t index{};
  DeviceInfo info;
  if (!resolve(id, true, index, info))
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
      std::uint32_t index{};
      if (!resolve(info.identifier, false, index, found))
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
