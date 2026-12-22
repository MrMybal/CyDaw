#pragma once

// A folder of its own for what a reader of files is given: emptied after each
// input, removed at the end.

#include <cydaw/base/File.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>

namespace cydaw::fuzz {

class FuzzFolder {
public:
    FuzzFolder() : folder_(base::File::createTempFile(".fuzz")) { (void) folder_.createDirectory(); }
    ~FuzzFolder() { (void) folder_.deleteRecursively(); }
    FuzzFolder(const FuzzFolder&) = delete;
    FuzzFolder& operator=(const FuzzFolder&) = delete;

    [[nodiscard]] base::File write(const char* name, const std::uint8_t* data, const std::size_t size) const
    {
        const auto file = folder_.getChildFile(name);
        // Not replaceWithData, whose flush and rename take most of the time.
        std::ofstream out(std::filesystem::u8path(file.getFullPathName().toStdString()), std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        return file;
    }
    void empty() const
    {
        for (const auto& child : folder_.findChildFiles(base::File::findFilesAndDirectories, false))
            (void) child.deleteRecursively();
    }

private:
    base::File folder_;
};

} // namespace cydaw::fuzz
