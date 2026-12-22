#pragma once

#include <cydaw/base/Text.h>

#include <cstddef>
#include <string>

namespace cydaw::base {

// Text written by another application, as UTF-8. An older one writes its
// computer's code page: "Batterie été.wav" in it is not UTF-8, and a file name
// made from it is refused by the system with an exception. The bytes that are
// no UTF-8 sequence are read as Windows-1252, the others are kept.
inline Text asUtf8(const Text &text) {
  const std::string &raw = text.toStdString();
  // The bytes of the sequence starting at `at`; 0 when it is not one.
  const auto sequence = [&raw](std::size_t at) -> std::size_t {
    const auto byte = [&raw](std::size_t i) {
      return i < raw.size() ? static_cast<unsigned char>(raw[i]) : 0u;
    };
    const unsigned first = byte(at);
    if (first < 0x80)
      return 1;
    const std::size_t length = first >= 0xC2 && first < 0xE0   ? 2
                               : first >= 0xE0 && first < 0xF0 ? 3
                               : first >= 0xF0 && first < 0xF5 ? 4
                                                               : 0;
    for (std::size_t i = 1; i < length; ++i)
      if ((byte(at + i) & 0xC0) != 0x80)
        return 0;
    const unsigned second = byte(at + 1);
    // Too long for their value, halves of a UTF-16 pair, above the last code.
    if ((first == 0xE0 && second < 0xA0) || (first == 0xED && second >= 0xA0) ||
        (first == 0xF0 && second < 0x90) || (first == 0xF4 && second >= 0x90))
      return 0;
    return length;
  };
  std::string out;
  for (std::size_t at = 0; at < raw.size();) {
    if (const auto length = sequence(at)) {
      out.append(raw, at, length);
      at += length;
      continue;
    }
    // 0x80 to 0x9F; the five codes it does not have stay control characters.
    static constexpr char16_t special[] = {
        0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
        0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D,   0x017D, 0x8F,
        0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
        0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178};
    const auto byte = static_cast<unsigned char>(raw[at++]);
    const unsigned code = byte < 0xA0 ? special[byte - 0x80] : byte;
    if (code < 0x800) {
      out += static_cast<char>(0xC0 | (code >> 6));
    } else {
      out += static_cast<char>(0xE0 | (code >> 12));
      out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
    }
    out += static_cast<char>(0x80 | (code & 0x3F));
  }
  return out == raw ? text : Text(out);
}

} // namespace cydaw::base
