// The other applications' projects: which one, by the first bytes, as a
// damaged file still has them.

#include "FuzzFile.h"
#include "ProjectImport.h"

#include <cstring>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, const std::size_t size)
{
    namespace importer = cydaw::app::project_import;
    static const cydaw::fuzz::FuzzFolder folder;
    const auto starts = [&](const char* bytes, const std::size_t length) {
        return size >= length && std::memcmp(data, bytes, length) == 0;
    };
    const auto read = [&](const char* name) {
        importer::ImportedProject project;
        if (importer::importProjectFile(folder.write(name, data, size), project).wasOk())
            (void) importer::describeImportedProject(project);
    };
    if (starts("PK", 2)) {
        read("input.dawproject");
        read("input.song");
    } else if (starts("\x1f\x8b", 2)) {
        read("input.als");
    } else if (starts("FLhd", 4)) {
        read("input.flp");
    } else if (starts("\xd0\xcf\x11\xe0", 4)) {
        read("input.aaf");
    } else if (starts("\x28\xb5\x2f\xfd", 4) || starts("{", 1)) {
        read("input.zpj");
    } else if (starts("BtWg", 4)) {
        read("input.bwproject");
    } else if (starts("MThd", 4)) {
        read("input.mid");
    } else if (starts("<REAPER", 7)) {
        read("input.rpp");
    } else {
        read("input.ardour");
        read("input.mmp");
        read("input.als");
    }
    folder.empty();
    return 0;
}
