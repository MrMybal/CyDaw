#include <cydaw/base/File.h>
#include <cydaw/midi/LiveInput.h>
#include <cydaw/midi/SimulatedPorts.h>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <numbers>

namespace cydaw::midi::simulated {
namespace {
struct Port {
  bool plugged = true, held = false;
  std::vector<Sent> sent;
  std::size_t forgotten{};
  std::deque<std::vector<std::uint8_t>> said;
};
struct Ports {
  std::mutex lock;
  std::vector<std::string> order;
  std::map<std::string, Port> all;
  std::string synth;
  double synthMilliseconds{};
  // The notes the synth has to play.
  std::vector<std::pair<std::uint64_t, float>> notes;
  Ports() {
    const auto named = [](const char *name) {
      return base::SystemStats::getEnvironmentVariable(name, {}).toStdString();
    };
    std::string word;
    for (const auto letter : named("CYDAW_TEST_MIDI_PORTS") + ";") {
      if (letter != ';') {
        word += letter;
        continue;
      }
      if (!word.empty() && all.try_emplace(word).second)
        order.push_back(word);
      word.clear();
    }
    const auto synthText = named("CYDAW_TEST_MIDI_SYNTH");
    if (const auto split = synthText.find(';'); split != std::string::npos) {
      synth = synthText.substr(0, split);
      synthMilliseconds = std::atof(synthText.c_str() + split + 1);
    }
  }
  Port *find(const std::string &name) {
    const auto found = all.find(name);
    return found == all.end() ? nullptr : &found->second;
  }
};
Ports &ports_() {
  static Ports made;
  return made;
}
} // namespace

bool active() { return !ports_().order.empty(); }

std::vector<std::string> ports() {
  auto &all = ports_();
  std::lock_guard hold(all.lock);
  std::vector<std::string> out;
  for (const auto &name : all.order)
    if (all.all.at(name).plugged)
      out.push_back(name);
  return out;
}
bool plugged(const std::string &name) {
  auto &all = ports_();
  std::lock_guard hold(all.lock);
  const auto *port = all.find(name);
  return port && port->plugged;
}
bool busy(const std::string &name) {
  auto &all = ports_();
  std::lock_guard hold(all.lock);
  const auto *port = all.find(name);
  return !port || port->held;
}
bool plug(const std::string &name, bool in) {
  auto &all = ports_();
  std::lock_guard hold(all.lock);
  auto *port = all.find(name);
  if (!port)
    return false;
  port->plugged = in;
  port->said.clear();
  return true;
}
void hold(const std::string &name, bool held) {
  auto &all = ports_();
  std::lock_guard guard(all.lock);
  if (auto *port = all.find(name))
    port->held = held;
}
std::vector<Sent> sent(const std::string &name, std::size_t from) {
  auto &all = ports_();
  std::lock_guard hold(all.lock);
  const auto *port = all.find(name);
  if (!port || from >= port->sent.size())
    return {};
  return {port->sent.begin() + std::ptrdiff_t(from), port->sent.end()};
}
void forget(const std::string &name) {
  auto &all = ports_();
  std::lock_guard hold(all.lock);
  if (auto *port = all.find(name))
    port->sent.clear();
}
bool say(const std::string &name, std::span<const std::uint8_t> bytes) {
  auto &all = ports_();
  std::lock_guard hold(all.lock);
  auto *port = all.find(name);
  if (!port || !port->plugged || bytes.empty())
    return false;
  port->said.emplace_back(bytes.begin(), bytes.end());
  return true;
}
bool send(const std::string &name, std::span<const std::uint8_t> bytes) {
  const auto now = monotonicNanoseconds();
  auto &all = ports_();
  std::lock_guard hold(all.lock);
  auto *port = all.find(name);
  if (!port || !port->plugged || bytes.empty())
    return false;
  if (port->sent.size() < 200'000)
    port->sent.push_back({{bytes.begin(), bytes.end()}, now});
  if (name == all.synth && bytes.size() == 3 && (bytes[0] & 0xf0) == 0x90 &&
      bytes[2] > 0 && all.notes.size() < 4'096)
    all.notes.emplace_back(
        now + std::uint64_t(std::llround(all.synthMilliseconds * 1.0e6)),
        float(bytes[2]) / 127.f);
  return true;
}
bool read(const std::string &name, std::vector<std::uint8_t> &bytes) {
  auto &all = ports_();
  std::lock_guard hold(all.lock);
  auto *port = all.find(name);
  if (!port || port->said.empty())
    return false;
  bytes = std::move(port->said.front());
  port->said.pop_front();
  return true;
}

bool synthPlugged() noexcept { return !ports_().synth.empty(); }

void playSynth(float *const *inputs, int channels, int frames, double rate,
               int inputLatency) noexcept {
  auto &all = ports_();
  if (all.synth.empty() || rate <= 0)
    return;
  struct Click {
    std::int64_t from;
    float level;
  };
  static std::vector<Click> clicks;
  static std::int64_t frame{};
  static double startedAt{};
  // When this block is made, the callback's own jitter smoothed out.
  const auto now = double(monotonicNanoseconds()) * 1.0e-9;
  const auto expected = startedAt + double(frame) / rate;
  if (startedAt <= 0 || std::abs(now - expected) > 0.05)
    startedAt = now - double(frame) / rate;
  else
    startedAt += (now - expected) * 0.02;
  {
    std::lock_guard hold(all.lock);
    for (const auto &[at, level] : all.notes) {
      const auto place =
          std::llround((double(at) * 1.0e-9 - startedAt) * rate) + inputLatency;
      clicks.push_back({std::max<std::int64_t>(place, frame), level});
    }
    all.notes.clear();
  }
  const auto length = std::int64_t(rate * 0.02);
  for (const auto &click : clicks)
    for (auto at = std::max(click.from, frame);
         at < std::min(click.from + length, frame + frames); ++at) {
      const auto since = double(at - click.from) / rate;
      const auto value = float(click.level * 0.6 * std::exp(-since * 200.0) *
                               std::cos(2 * std::numbers::pi * 1'000 * since));
      for (int channel = 0; channel < channels; ++channel)
        inputs[channel][at - frame] += value;
    }
  std::erase_if(clicks, [&](const auto &click) {
    return click.from + length <= frame + frames;
  });
  frame += frames;
}
} // namespace cydaw::midi::simulated
