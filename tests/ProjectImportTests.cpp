// Another application's project is a file from somebody else: what it may not
// do when it is imported. Name a server and have it contacted, write outside
// its media folder or under a name Windows reads otherwise, leave half a file,
// fill the disk.

#include "ProjectImport.h"
#include "ProjectImportShared.h"

#include <cydaw/base/TextEncoding.h>

#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <miniz.h>

using namespace cydaw::base;
namespace importer = cydaw::app::project_import;

namespace {

void require(const bool okay, const char* message)
{
    if (!okay)
        throw std::runtime_error(message);
}

using Entries = std::vector<std::pair<std::string, std::string>>;

std::string archive(const Entries& entries)
{
    mz_zip_archive zip {};
    require(mz_zip_writer_init_heap(&zip, 0, 4096) != 0, "archive");
    for (const auto& [name, content] : entries)
        require(mz_zip_writer_add_mem(&zip, name.c_str(), content.data(), content.size(), MZ_BEST_SPEED) != 0, "archive entry");
    void* data = nullptr;
    std::size_t size = 0;
    require(mz_zip_writer_finalize_heap_archive(&zip, &data, &size) != 0, "archive end");
    std::string result(static_cast<const char*>(data), size);
    mz_free(data);
    mz_zip_writer_end(&zip);
    return result;
}

std::string project(const std::vector<std::string>& paths)
{
    std::string xml = R"(<?xml version="1.0"?><Project version="1.0"><Application name="Test" version="1"/>
<Structure><Track contentType="audio" id="a" name="Audio"/></Structure>
<Arrangement><Lanes timeUnit="beats"><Lanes track="a"><Clips>)";
    auto time = 0;
    for (const auto& path : paths)
        xml += "<Clip time=\"" + std::to_string(4 * time++) + "\" duration=\"4\" contentTimeUnit=\"seconds\"><Audio channels=\"1\" "
               "duration=\"1\" sampleRate=\"8000\"><File path=\"" + path + "\"/></Audio></Clip>";
    return xml + "</Clips></Lanes></Lanes></Arrangement></Project>";
}

importer::ImportedProject read(const File& folder, const std::string& bytes)
{
    const auto file = folder.getChildFile("Song.dawproject");
    require(file.replaceWithData(bytes.data(), bytes.size()), "project written");
    importer::ImportedProject result;
    const auto okay = importer::importProjectFile(file, result);
    require(okay.wasOk(), okay.getErrorMessage().toRawUTF8());
    return result;
}

void names()
{
    using importer::shared::safeFileName;
    const std::pair<const char*, const char*> cases[] = {
        { "audio/Bass 1.wav", "Bass 1.wav" }, { "..\\..\\evil.wav", "evil.wav" }, { "con.wav", "_con.wav" },
        { "Com1.old.wav", "_Com1.old.wav" }, { "NUL", "_NUL" }, { "x.wav:stream.wav", "x.wavstream.wav" },
        { "C:evil.wav", "Cevil.wav" }, { "..", "Audio" }, { "", "Audio" }, { "name. .wav", "name.wav" }, { ".wav", "Audio.wav" }
    };
    for (const auto& [written, expected] : cases)
        if (const auto name = safeFileName(written); name != expected)
            throw std::runtime_error("safeFileName(\"" + std::string(written) + "\") gives \"" + name.toStdString() + "\"");
    require(safeFileName(Text::repeatedString("a", 4'000) + ".wav").length() == 124, "a name is not endless");
}

void servers(const File& folder)
{
#if defined(_WIN32)
    for (const auto* path : { "\\\\server\\share\\a.wav", "//server/share/a.wav", "\\\\?\\UNC\\server\\share\\a.wav",
                              "file:////server/share/a.wav", "\\\\server@SSL@8443\\share\\a.wav" }) {
        require(importer::serverRefused(folder, path), "a server's path is not followed");
        importer::ImportedProject result;
        require(importer::shared::audioFile(folder, path, result) == File(), "nothing found on a server");
        require(result.missingFiles.size() == 1 && result.warnings.size() == 1, "a server's file is reported, with the reason");
    }
    require(!importer::serverRefused(File("\\\\NAS\\music\\Song"), "\\\\nas\\samples\\a.wav"), "the project's own server is followed");
#endif
    for (const auto* path : { "C:/Music/a.wav", "Samples/a.wav", "file:///C:/Music/a.wav" })
        require(!importer::serverRefused(folder, path), "a path of this computer is followed");
    // Named on a server, there under the project's folder.
    const auto local = folder.getChildFile("Samples").getChildFile("Kick, dry.wav");
    require(local.getParentDirectory().createDirectory().wasOk() && local.replaceWithText("kick"), "a local sample");
    importer::ImportedProject result;
    require(read(folder, archive({ { "project.xml", project({ "//server/share/Kick, dry.wav", "gone/*.wav" }) } }))
                    .tracks.at(0).audioClips.at(0).file == local,
            "a file is found by its name under the project's folder, a comma in it");
    require(importer::resolveProjectAudioFile(folder, "gone/*.wav") == File(), "a name is not a pattern");
}

void extraction(const File& folder)
{
    const std::string sound(4'000, 's');
    const std::vector<std::string> paths { "audio/con.wav", "../../outside.wav", "a/same.wav", "b/SAME.wav", "run.lnk", "x.wav:y.wav" };
    Entries entries { { "project.xml", project(paths) } };
    for (const auto& path : paths)
        entries.emplace_back(path, sound);
    const auto bytes = archive(entries);
    const auto result = read(folder, bytes);
    const auto media = folder.getChildFile("Song-media");
    const auto& clips = result.tracks.at(0).audioClips;
    auto found = 0;
    for (const auto& clip : clips)
        if (clip.file != File()) {
            ++found;
            require(clip.file.isAChildOf(media) && clip.file.getSize() == static_cast<int64>(sound.size()), "a sound stays in the media folder");
        }
    require(found == 5 && media.findChildFiles(File::findFiles, true).size() == 5, "five sounds, each its own file");
    require(media.getChildFile("_con.wav").existsAsFile(), "a device's name is changed");
    require(!folder.getParentDirectory().getChildFile("outside.wav").exists() && !media.getChildFile("run.lnk").exists(),
            "nothing outside the folder, nothing but sounds");
    // The same project again: the same files.
    (void) read(folder, bytes);
    require(media.findChildFiles(File::findFiles, true).size() == 5, "imported again, no second copy");
    require(media.deleteRecursively(), "media removed");

    // An entry that says it is larger than what it holds: not kept.
    auto lying = archive({ { "project.xml", project({ "a.wav" }) }, { "a.wav", sound } });
    const auto directory = lying.rfind("PK\x01\x02");
    require(directory != std::string::npos, "the archive's directory");
    const std::uint32_t size = 5'000;
    std::memcpy(lying.data() + directory + 24, &size, 4);
    const auto cut = read(folder, lying);
    require(!media.getChildFile("a.wav").exists() && cut.missingFiles.size() == 1, "half a file is not kept");
    (void) media.deleteRecursively();
}

void limits(const File& folder)
{
    const auto small = folder.getChildFile("small.dawproject");
    require(small.replaceWithText("x"), "a small archive");
    importer::shared::ExtractionLimit limit(small);
    require(limit.take(1'000, folder), "a sound is unpacked");
    require(!limit.take(1LL << 40, folder), "a terabyte is not");
    require(!limit.take(-1, folder), "neither is less than nothing");
    auto taken = 1;
    while (taken <= importer::shared::ExtractionLimit::mostFiles && limit.take(0, folder))
        ++taken;
    require(taken == importer::shared::ExtractionLimit::mostFiles, "files are counted");
}

} // namespace

namespace {

// Text files of other applications, whatever their encoding: a name that is
// not UTF-8 made the system throw.
void encodings()
{
    using cydaw::base::asUtf8;
    require(asUtf8("Batterie \xc3\xa9t\xc3\xa9 \xf0\x9f\x8e\xb9.wav") == Text("Batterie \xc3\xa9t\xc3\xa9 \xf0\x9f\x8e\xb9.wav"), "UTF-8 is kept");
    require(asUtf8("\xe9t\xe9 \x80 \x92.wav") == Text("\xc3\xa9t\xc3\xa9 \xe2\x82\xac \xe2\x80\x99.wav"), "Windows-1252 is converted");
    // Too long, half a UTF-16 pair, too high, cut short.
    for (const auto* broken : { "\xc0\xaf", "\xe0\x80\xaf", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xff\x7f", "a\xe2\x82" })
        (void) File("folder").getChildFile(asUtf8(broken)).getFileName();
}

} // namespace

int main()
{
    const auto folder = File::createTempFile(".import");
    try {
        require(folder.createDirectory().wasOk(), "a folder");
        encodings();
        names();
        servers(folder);
        extraction(folder);
        limits(folder);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        (void) folder.deleteRecursively();
        return 1;
    }
    (void) folder.deleteRecursively();
    std::cout << "Imported projects: names, servers, extraction and its limits passed\n";
    return 0;
}
