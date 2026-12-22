// The SFZ instruments' reader, and the map it makes written as SFZ again.

#include "FuzzFile.h"
#include "SamplerMapFile.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, const std::size_t size)
{
    static const cydaw::fuzz::FuzzFolder folder;
    const auto file = folder.write("input.sfz", data, size);
    cydaw::base::Text error;
    const auto map = cydaw::app::samplerMapFromSfz(file, error);
    if (map.isObject())
        (void) cydaw::app::samplerMapToSfz(map, file);
    return 0;
}
