// The project files' reader: whatever the text, it answers a value or nothing,
// and what it writes back reads the same.

#include <cydaw/base/Value.h>

#include <cstdint>
#include <cstdlib>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, const std::size_t size)
{
    using namespace cydaw::base;
    Value value;
    if (JSON::parse(Text::fromUTF8(reinterpret_cast<const char*>(data), static_cast<int>(size)), value).failed())
        return 0;
    const auto once = JSON::toString(value, true);
    Value again;
    if (JSON::parse(once, again).failed() || JSON::toString(again, true) != once)
        std::abort();
    return 0;
}
