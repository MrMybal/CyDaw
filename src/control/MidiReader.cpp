#include <cydaw/control/MidiReader.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <utility>

namespace cydaw::control {
namespace {

// A second half follows its first at once; past that it is another control.
constexpr double pairMilliseconds = 30.0;
constexpr std::size_t recentMost = 24;

double unit(const double value) noexcept
{
    return std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : 0.0;
}
int whole(const double value, const int most) noexcept
{
    return static_cast<int>(std::lround(unit(value) * most));
}
std::string address(const char* kind, const int channel, const int number)
{
    return std::string(kind) + "/" + std::to_string(channel) + "/" + std::to_string(number);
}
std::optional<int> digits(const std::string_view text, const int low, const int high) noexcept
{
    int value {};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc {} || end != text.data() + text.size() || value < low || value > high)
        return std::nullopt;
    return value;
}
int hexDigit(const char letter) noexcept
{
    if (letter >= '0' && letter <= '9')
        return letter - '0';
    if (letter >= 'a' && letter <= 'f')
        return letter - 'a' + 10;
    if (letter >= 'A' && letter <= 'F')
        return letter - 'A' + 10;
    return -1;
}
// The checksum of the bytes from `from` to the last before it.
std::uint8_t checksum(const std::span<const std::uint8_t> bytes, const std::size_t from, const std::size_t to) noexcept
{
    int sum {};
    for (auto index = from; index < to; ++index)
        sum += bytes[index];
    return static_cast<std::uint8_t>((128 - sum % 128) % 128);
}

} // namespace

// ---- Addresses made of several messages -----------------------------------------------------

std::optional<FineAddress> fineAddress(const std::string_view text) noexcept
{
    using Kind = FineAddress::Kind;
    const auto slash = text.find('/');
    const auto second = slash == std::string_view::npos ? slash : text.find('/', slash + 1);
    if (second == std::string_view::npos)
        return std::nullopt;
    const auto word = text.substr(0, slash);
    const auto kind = word == "cc14"       ? std::optional(Kind::cc14)
                      : word == "nrpn"     ? std::optional(Kind::nrpn)
                      : word == "rpn"      ? std::optional(Kind::rpn)
                      : word == "nrpnstep" ? std::optional(Kind::nrpnStep)
                      : word == "rpnstep"  ? std::optional(Kind::rpnStep)
                                           : std::nullopt;
    if (!kind)
        return std::nullopt;
    const auto channel = digits(text.substr(slash + 1, second - slash - 1), 1, 16);
    const auto number = digits(text.substr(second + 1), 0, *kind == Kind::cc14 ? 31 : 16'383);
    if (!channel || !number)
        return std::nullopt;
    return FineAddress { *kind, *channel, *number };
}

bool partOf(const std::string_view part, const std::string_view whole) noexcept
{
    using Kind = FineAddress::Kind;
    const auto made = fineAddress(whole);
    if (!made)
        return false;
    if (const auto other = fineAddress(part)) {
        const auto registered = [](const Kind kind) { return kind == Kind::rpn || kind == Kind::rpnStep; };
        return made->kind != Kind::cc14 && other->kind != Kind::cc14 && registered(made->kind) == registered(other->kind)
               && made->channel == other->channel && made->number == other->number;
    }
    if (!part.starts_with("cc/"))
        return false;
    const auto slash = part.rfind('/');
    if (slash <= 3)
        return false;
    const auto channel = digits(part.substr(3, slash - 3), 1, 16);
    const auto number = digits(part.substr(slash + 1), 0, 127);
    if (!channel || !number || *channel != made->channel)
        return false;
    if (made->kind == Kind::cc14)
        return *number == made->number || *number == made->number + 32;
    return *number == 6 || *number == 38 || (*number >= 96 && *number <= 101);
}

std::vector<std::vector<std::uint8_t>> toMidiMessages(const RawMessage& message)
{
    using Kind = FineAddress::Kind;
    if (std::string_view(message.address).starts_with("sysex/")) {
        const auto pattern = SysexPattern::parse(std::string_view(message.address).substr(6));
        if (!pattern)
            return {};
        // A message without a value is said when pressed, not when let go.
        if (!pattern->hasValue() && message.value < 0.5)
            return {};
        return { pattern->write(message.value) };
    }
    const auto fine = fineAddress(message.address);
    if (!fine) {
        std::vector<std::vector<std::uint8_t>> one;
        if (auto bytes = toMidi(message); !bytes.empty())
            one.push_back(std::move(bytes));
        return one;
    }
    const auto status = static_cast<std::uint8_t>(0xb0 | (fine->channel - 1));
    const auto controller = [&](const int number, const int value) {
        return std::vector<std::uint8_t> { status, static_cast<std::uint8_t>(number), static_cast<std::uint8_t>(value & 0x7f) };
    };
    const auto value = whole(message.value, 16'383);
    if (fine->kind == Kind::cc14)
        return { controller(fine->number, value >> 7), controller(fine->number + 32, value) };
    const auto registered = fine->kind == Kind::rpn || fine->kind == Kind::rpnStep;
    std::vector<std::vector<std::uint8_t>> out { controller(registered ? 101 : 99, fine->number >> 7),
                                                 controller(registered ? 100 : 98, fine->number) };
    if (fine->kind == Kind::nrpn || fine->kind == Kind::rpn) {
        out.push_back(controller(6, value >> 7));
        out.push_back(controller(38, value));
        return out;
    }
    const auto raw = midi7(message.value);
    const auto ticks = raw < 64 ? raw : raw - 128;
    for (int tick = 0; tick < std::abs(ticks); ++tick)
        out.push_back(controller(ticks > 0 ? 96 : 97, 0));
    return ticks == 0 ? std::vector<std::vector<std::uint8_t>> {} : out;
}

// ---- System exclusive -----------------------------------------------------------------------

std::optional<SysexPattern> SysexPattern::parse(const std::string_view text)
{
    if (text.size() < 6 || text.size() % 2 != 0 || text.size() > longest * 2)
        return std::nullopt;
    SysexPattern pattern;
    for (std::size_t index = 0; index < text.size(); index += 2) {
        const auto pair = text.substr(index, 2);
        const auto high = hexDigit(pair[0]);
        const auto low = hexDigit(pair[1]);
        Part part;
        if (high >= 0 && low >= 0)
            part.byte = static_cast<std::uint8_t>(high * 16 + low);
        else if (pair == "vv")
            part.kind = Kind::value;
        else if (pair == "hh")
            part.kind = Kind::high;
        else if (pair == "ll")
            part.kind = Kind::low;
        else if (pair == "nh")
            part.kind = Kind::highNibble;
        else if (pair == "nl")
            part.kind = Kind::lowNibble;
        else if (pair == "xx")
            part.kind = Kind::any;
        else if (pair[0] == 'k' && low >= 0) {
            part.kind = Kind::checksum;
            part.byte = static_cast<std::uint8_t>(low);
        } else
            return std::nullopt;
        // Between f0 and f7, seven bits only.
        const auto first = index == 0;
        const auto last = index + 2 == text.size();
        if (part.kind == Kind::byte && (first ? part.byte != 0xf0 : last ? part.byte != 0xf7 : part.byte > 0x7f))
            return std::nullopt;
        if ((first || last) && part.kind != Kind::byte)
            return std::nullopt;
        pattern.parts_.push_back(part);
    }
    return pattern;
}

std::string SysexPattern::text() const
{
    static constexpr auto letters = "0123456789abcdef";
    std::string out;
    out.reserve(parts_.size() * 2);
    for (const auto& part : parts_)
        switch (part.kind) {
        case Kind::byte: out += letters[part.byte >> 4]; out += letters[part.byte & 15]; break;
        case Kind::value: out += "vv"; break;
        case Kind::high: out += "hh"; break;
        case Kind::low: out += "ll"; break;
        case Kind::highNibble: out += "nh"; break;
        case Kind::lowNibble: out += "nl"; break;
        case Kind::any: out += "xx"; break;
        case Kind::checksum: out += 'k'; out += letters[part.byte & 15]; break;
        }
    return out;
}

int SysexPattern::course() const noexcept
{
    auto fourteen = false;
    auto nibbles = false;
    auto seven = false;
    for (const auto& part : parts_) {
        fourteen = fourteen || part.kind == Kind::high || part.kind == Kind::low;
        nibbles = nibbles || part.kind == Kind::highNibble || part.kind == Kind::lowNibble;
        seven = seven || part.kind == Kind::value;
    }
    return fourteen ? 16'383 : nibbles ? 255 : seven ? 127 : 0;
}

bool SysexPattern::hasValue() const noexcept
{
    return course() > 0;
}

std::optional<double> SysexPattern::read(const std::span<const std::uint8_t> bytes) const noexcept
{
    if (bytes.size() != parts_.size())
        return std::nullopt;
    auto value = 0;
    for (std::size_t index = 0; index < parts_.size(); ++index) {
        const auto byte = bytes[index];
        const auto& part = parts_[index];
        switch (part.kind) {
        case Kind::byte:
            if (byte != part.byte)
                return std::nullopt;
            break;
        case Kind::value: value = byte; break;
        case Kind::high: value |= (byte & 0x7f) << 7; break;
        case Kind::low: value |= byte & 0x7f; break;
        case Kind::highNibble: value |= (byte & 0x0f) << 4; break;
        case Kind::lowNibble: value |= byte & 0x0f; break;
        case Kind::any:
        case Kind::checksum: break;
        }
    }
    const auto most = course();
    return most > 0 ? unit(static_cast<double>(value) / most) : 1.0;
}

std::vector<std::uint8_t> SysexPattern::write(const double value) const
{
    const auto most = course();
    const auto said = most > 0 ? whole(value, most) : 0;
    std::vector<std::uint8_t> out(parts_.size());
    for (std::size_t index = 0; index < parts_.size(); ++index) {
        const auto& part = parts_[index];
        switch (part.kind) {
        case Kind::byte: out[index] = part.byte; break;
        case Kind::value: out[index] = static_cast<std::uint8_t>(said & 0x7f); break;
        case Kind::high: out[index] = static_cast<std::uint8_t>((said >> 7) & 0x7f); break;
        case Kind::low: out[index] = static_cast<std::uint8_t>(said & 0x7f); break;
        case Kind::highNibble: out[index] = static_cast<std::uint8_t>((said >> 4) & 0x0f); break;
        case Kind::lowNibble: out[index] = static_cast<std::uint8_t>(said & 0x0f); break;
        case Kind::any: out[index] = 0; break;
        case Kind::checksum: out[index] = checksum(out, part.byte, index); break;
        }
    }
    return out;
}

std::optional<SysexPattern> SysexPattern::common(const std::span<const std::vector<std::uint8_t>> messages)
{
    if (messages.empty())
        return std::nullopt;
    const auto size = messages.front().size();
    if (size < 3 || size > longest || messages.front().front() != 0xf0 || messages.front().back() != 0xf7
        || std::ranges::any_of(messages, [size](const auto& message) { return message.size() != size; }))
        return std::nullopt;
    std::vector<std::size_t> moving;
    for (std::size_t index = 1; index + 1 < size; ++index)
        if (std::ranges::any_of(messages, [&](const auto& message) { return message[index] != messages.front()[index]; }))
            moving.push_back(index);
    SysexPattern pattern;
    for (const auto byte : messages.front())
        pattern.parts_.push_back({ Kind::byte, byte });
    // The last byte moving with the value: a checksum, when one explains it
    // in every message.
    if (moving.size() >= 2 && moving.back() == size - 2)
        for (std::size_t from = 3; from < std::min<std::size_t>(16, size - 2); ++from)
            if (from <= moving.front()
                && std::ranges::all_of(messages, [&](const auto& message) { return checksum(message, from, size - 2) == message[size - 2]; })) {
                pattern.parts_[size - 2] = { Kind::checksum, static_cast<std::uint8_t>(from) };
                moving.pop_back();
                break;
            }
    if (moving.empty())
        return pattern;
    if (moving.size() == 1) {
        // The low half of 14 bits alone, while its high half stays still,
        // looks the same as a value of 7: more of its course will tell.
        pattern.parts_[moving.front()] = { Kind::value, 0 };
        return pattern;
    }
    if (moving.size() != 2 || moving[1] != moving[0] + 1)
        return std::nullopt;
    const auto nibbles = std::ranges::all_of(messages, [&](const auto& message) { return message[moving[0]] < 16 && message[moving[1]] < 16; });
    pattern.parts_[moving[0]] = { nibbles ? Kind::highNibble : Kind::high, 0 };
    pattern.parts_[moving[1]] = { nibbles ? Kind::lowNibble : Kind::low, 0 };
    return pattern;
}

// ---- A port's messages, put together --------------------------------------------------------

void MidiReader::watch(std::vector<SysexPattern> patterns)
{
    patterns_ = std::move(patterns);
}

std::string MidiReader::parameterAddress(const char* kind, const int channel, const Channel& state)
{
    return address(kind, channel, (state.parameterHigh << 7) | state.parameterLow);
}

void MidiReader::receive(const std::uint8_t* bytes, const std::size_t size, const double at, const Sink& sink)
{
    if (bytes == nullptr || size == 0)
        return;
    if (bytes[0] == 0xf0) {
        const std::span<const std::uint8_t> message(bytes, size);
        auto known = false;
        for (const auto& pattern : patterns_)
            if (const auto value = pattern.read(message)) {
                known = true;
                const auto name = "sysex/" + pattern.text();
                sink({ name, *value });
                if (!pattern.hasValue())
                    sink({ name, 0.0 });
            }
        if (size > SysexPattern::longest)
            return;
        recent_.emplace_back(message.begin(), message.end());
        if (recent_.size() > recentMost)
            recent_.erase(recent_.begin());
        if (!known && size <= 32)
            if (const auto alone = SysexPattern::common(std::span(recent_).last(1))) {
                const auto name = "sysex/" + alone->text();
                sink({ name, 1.0 });
                sink({ name, 0.0 });
            }
        return;
    }
    const auto read = fromMidi(bytes, size);
    if (!read)
        return;
    const auto channel = (bytes[0] & 0x0f) + 1;
    if ((bytes[0] & 0xf0) == 0xb0 && size >= 3) {
        sink(*read);
        controller(channel, bytes[1] & 0x7f, bytes[2] & 0x7f, at, sink);
        return;
    }
    settle(channel, sink);
    sink(*read);
    // A program has no let go: the next one is a press again.
    if ((bytes[0] & 0xf0) == 0xc0)
        sink({ read->address, 0.0 });
}

void MidiReader::data(const int channel, const int coarse, const int fine, const Sink& sink)
{
    const auto& state = channels_[static_cast<std::size_t>(channel - 1)];
    sink({ parameterAddress(state.selected == Selected::nrpn ? "nrpn" : "rpn", channel, state), ((coarse << 7) | fine) / 16'383.0 });
}

void MidiReader::settle(const int channel, const Sink& sink)
{
    auto& state = channels_[static_cast<std::size_t>(channel - 1)];
    if (state.waiting.number >= 0) {
        // The high half alone: the low one is 0.
        const auto half = std::exchange(state.waiting, {});
        sink({ address("cc14", channel, half.number), (half.value << 7) / 16'383.0 });
    }
    if (state.data.number >= 0) {
        const auto half = std::exchange(state.data, {});
        data(channel, half.value, 0, sink);
    }
}

void MidiReader::flush(const double at, const Sink& sink)
{
    for (int channel = 1; channel <= 16; ++channel) {
        const auto& state = channels_[static_cast<std::size_t>(channel - 1)];
        if ((state.waiting.number >= 0 && at - state.waiting.at > pairMilliseconds)
            || (state.data.number >= 0 && at - state.data.at > pairMilliseconds))
            settle(channel, sink);
    }
}

void MidiReader::controller(const int channel, const int number, const int value, const double at, const Sink& sink)
{
    auto& state = channels_[static_cast<std::size_t>(channel - 1)];
    const auto before = std::exchange(state.before, {});
    const auto key = [&state] {
        return ((state.selected == Selected::rpn ? 1 : 0) << 14) | (state.parameterHigh << 7) | state.parameterLow;
    };
    const auto ready = [&state] {
        return state.selected != Selected::none && state.parameterHigh >= 0 && state.parameterLow >= 0;
    };
    // The parameter's number.
    if (number >= 98 && number <= 101) {
        settle(channel, sink);
        const auto kind = number >= 100 ? Selected::rpn : Selected::nrpn;
        if (state.selected != kind) {
            state.selected = kind;
            state.parameterHigh = state.parameterLow = -1;
        }
        (number % 2 == 1 ? state.parameterHigh : state.parameterLow) = value;
        // 127 and 127: no parameter any more.
        if (state.parameterHigh == 127 && state.parameterLow == 127)
            state.selected = Selected::none;
        return;
    }
    // Its value.
    if (ready() && (number == 6 || number == 38 || number == 96 || number == 97)) {
        if (number == 6) {
            settle(channel, sink);
            if (fine_.contains(key()))
                state.data = { 6, value, at };
            else
                // Its high half only, as far as it was heard: spread over the
                // whole course.
                data(channel, value, value, sink);
            state.high[6] = value;
            return;
        }
        if (number == 38) {
            fine_.insert(key());
            state.data = {};
            data(channel, state.high[6], value, sink);
            return;
        }
        settle(channel, sink);
        sink({ parameterAddress(state.selected == Selected::nrpn ? "nrpnstep" : "rpnstep", channel, state),
               number == 96 ? 1.0 / 127.0 : 1.0 });
        return;
    }
    if (number >= 32 && number < 64) {
        const auto first = static_cast<std::size_t>(number - 32);
        const auto follows = (before.number == static_cast<int>(first) && at - before.at <= pairMilliseconds)
                             || state.waiting.number == static_cast<int>(first);
        if (follows)
            state.pairs.set(first);
        if (state.waiting.number >= 0 && state.waiting.number != static_cast<int>(first))
            settle(channel, sink);
        // A pair may say its low half alone while the high one stays.
        if (state.pairs.test(first)) {
            state.waiting = {};
            sink({ address("cc14", channel, static_cast<int>(first)), ((state.high[first] << 7) | value) / 16'383.0 });
        }
        return;
    }
    settle(channel, sink);
    if (number < 32) {
        const auto index = static_cast<std::size_t>(number);
        state.high[index] = value;
        state.before = { number, value, at };
        if (state.pairs.test(index))
            state.waiting = { number, value, at };
    }
}

// ---- Learning -------------------------------------------------------------------------------

std::optional<int> encoderEncoding(const std::span<const int> values) noexcept
{
    // A knob does not say the same place twice in a row; an encoder says the
    // same step over and over.
    auto repeated = false;
    for (std::size_t index = 1; index < values.size(); ++index)
        repeated = repeated || values[index] == values[index - 1];
    if (!repeated)
        return std::nullopt;
    auto low = false, high = false, under = false, over = false;
    for (const auto value : values) {
        if (value >= 1 && value <= 15)
            low = true;
        else if (value >= 113 && value <= 127)
            high = true;
        else if (value >= 49 && value <= 63)
            under = true;
        else if (value >= 65 && value <= 79)
            over = true;
        else
            return std::nullopt;
    }
    if ((low || high) && under)
        return std::nullopt;
    if (high)
        return over ? std::nullopt : std::optional(0);
    if (under)
        return 1;
    if (low && over)
        return 2;
    return 3;
}

void AddressLearner::reset() noexcept
{
    heard_.clear();
}

void AddressLearner::hear(const RawMessage& message, const double at)
{
    // A key let go says nothing by itself.
    if (heard_.empty() && isPressAddress(message.address) && message.value <= 0.0)
        return;
    if (heard_.size() < 256)
        heard_.push_back({ message, at });
}

std::optional<AddressLearner::Learnt> AddressLearner::decide(const double at, const MidiReader* reader) const
{
    if (heard_.empty())
        return std::nullopt;
    const auto elapsed = at - heard_.front().at;
    const auto made = [](const std::string& found, const ControlKind kind) {
        return Learnt { found, kind, defaultChain(kind) };
    };
    // The most telling address heard: a parameter, then a pair, then what
    // came first.
    const auto first = [this](const auto& matches) -> const Heard* {
        for (const auto& item : heard_)
            if (matches(item.message))
                return &item;
        return nullptr;
    };
    if (const auto* parameter = first([](const RawMessage& message) {
            const auto fine = fineAddress(message.address);
            return fine && fine->kind != FineAddress::Kind::cc14;
        })) {
        const auto step = parameter->message.address.find("step/") != std::string::npos;
        return made(parameter->message.address, step ? ControlKind::encoder : ControlKind::knob);
    }
    const auto& leading = heard_.front().message;
    if (leading.address.starts_with("sysex/")) {
        // Several of them say where the value is.
        if (elapsed < 400.0)
            return std::nullopt;
        std::vector<std::vector<std::uint8_t>> messages;
        if (reader != nullptr)
            messages = reader->recentSysex();
        while (!messages.empty() && messages.front().size() != messages.back().size())
            messages.erase(messages.begin());
        if (const auto pattern = SysexPattern::common(messages); pattern && pattern->hasValue())
            return made("sysex/" + pattern->text(), ControlKind::knob);
        return made(leading.address, ControlKind::button);
    }
    if (leading.address.starts_with("pb/")) {
        // A wheel springs back to the middle; a fader stays where it is.
        if (elapsed < 400.0)
            return std::nullopt;
        const auto* last = &heard_.front();
        for (const auto& item : heard_)
            if (item.message.address == leading.address)
                last = &item;
        const auto springs = std::abs(last->message.value - 0.5) < 2.0 / 16'383.0;
        return made(leading.address, springs ? ControlKind::axis : ControlKind::fader);
    }
    if (!leading.address.starts_with("cc/"))
        return made(leading.address, kindForAddress(leading.address));
    const auto number = std::atoi(leading.address.c_str() + leading.address.rfind('/') + 1);
    std::vector<int> values;
    for (const auto& item : heard_)
        if (item.message.address == leading.address)
            values.push_back(midi7(item.message.value));
    const auto mayStep = [](const int value) {
        return (value >= 1 && value <= 15) || (value >= 49 && value <= 79 && value != 64) || value >= 113;
    };
    const auto encoder = std::ranges::all_of(values, mayStep);
    // A half of a pair or a parameter's number may be on its way; an encoder
    // needs a few of its steps.
    const auto halves = number < 64 || (number >= 96 && number <= 101);
    if (halves && elapsed < 2.0 * pairMilliseconds)
        return std::nullopt;
    if (encoder && values.size() < 4 && elapsed < 500.0)
        return std::nullopt;
    if (const auto* pair = first([](const RawMessage& message) { return message.address.starts_with("cc14/"); }))
        return made(pair->message.address, ControlKind::knob);
    if (encoder)
        if (const auto encoding = encoderEncoding(values)) {
            auto learnt = made(leading.address, ControlKind::encoder);
            learnt.chain.front().a = *encoding;
            return learnt;
        }
    return made(leading.address, ControlKind::knob);
}

} // namespace cydaw::control
