#include <cydaw/audio/SampleBuffer.h>
#include <cydaw/base/Utilities.h>
#include <cydaw/integration/AudioFiles.h>
#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#include <cydaw/integration/CyAudioCoreAudioFormats.h>
#include "ProjectImport.h"
#include "ProjectImportShared.h"
#include <cydaw/base/PathTrust.h>


#include <mutex>

namespace cydaw::app::project_import {
namespace {

std::mutex folderLock;
cydaw::base::File folder;

} // namespace

void setImportedAudioFolder(const cydaw::base::File& where)
{
    const std::scoped_lock lock(folderLock);
    folder = where;
}

cydaw::base::File importedAudioFolder()
{
    const std::scoped_lock lock(folderLock);
    return folder != cydaw::base::File() ? folder
                                  : cydaw::base::File::getSpecialLocation(cydaw::base::File::tempDirectory).getChildFile("CyDAW Imported Audio");
}

namespace shared {

cydaw::base::Text safeFileName(const cydaw::base::Text& written, const cydaw::base::Text& fallback)
{
    auto name = cydaw::base::File::createLegalFileName(fileNameOf(written)).trim();
    auto stem = name.upToLastOccurrenceOf(".", false, false);
    auto extension = name.fromLastOccurrenceOf(".", true, false);
    if (!name.containsChar('.')) {
        stem = name;
        extension = {};
    }
    stem = cydaw::base::File::createLegalFileName(stem.substring(0, 120)).trim();
    extension = extension.substring(0, 12);
    if (stem.isEmpty())
        stem = fallback;
    // "con.old.wav" is the console too: what counts is before the first dot.
    const auto device = stem.upToFirstOccurrenceOf(".", false, false).trim().toUpperCase();
    auto reserved = false;
    for (const auto* word : { "CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$", "CLOCK$" })
        reserved = reserved || device == word;
    for (const auto* port : { "COM", "LPT" })
        reserved = reserved || (device.startsWith(port) && device.length() == 4);
    return (reserved ? "_" + stem : stem) + extension;
}

ExtractionLimit::ExtractionLimit(const cydaw::base::File& archive)
{
    constexpr std::int64_t gigabyte = 1024LL * 1024 * 1024;
    // Audio itself shrinks by two or so; silence by a thousand. A small
    // archive keeps a wide margin for silent stems.
    left_ = std::min(256 * gigabyte, std::max(4 * gigabyte, std::min(gigabyte * 4, archive.getSize()) * 50));
}

bool ExtractionLimit::take(const std::int64_t bytes, const cydaw::base::File& folder)
{
    if (bytes < 0 || bytes > left_ || filesLeft_ <= 0)
        return false;
    if (const auto room = folder.getBytesFreeOnVolume(); room > 0 && bytes > room - roomKept)
        return false;
    left_ -= bytes;
    --filesLeft_;
    return true;
}

void reportMissing(ImportedProject& out, const cydaw::base::File& projectFolder, const cydaw::base::Text& path)
{
    out.missingFiles.addIfNotAlreadyThere(path);
    if (serverRefused(projectFolder, path)) {
        const auto warning = "The project names files on the server \"" + cydaw::base::path_trust::networkHost(path)
                             + "\": CyDAW does not open a server a project names. Copy these files next to the project, "
                               "then import it again.";
        out.warnings.addIfNotAlreadyThere(warning);
    }
}

cydaw::base::File joinChannels(const cydaw::base::File& left, const cydaw::base::File& right, const cydaw::base::Text& project, const cydaw::base::Text& name,
                        ImportedProject& out)
{
    auto safe = cydaw::base::File::createLegalFileName(name.isNotEmpty() ? name : left.getFileNameWithoutExtension());
    // Beside the project it comes from (it moves with it), else in CyDAW's
    // own folder for imported audio.
    auto where = out.source.getParentDirectory().getChildFile("CyDAW Imported Audio");
    if (out.source == cydaw::base::File() || where.createDirectory().failed())
        where = importedAudioFolder().getChildFile(cydaw::base::File::createLegalFileName(project));
    const auto target = where.getChildFile(safe + ".wav");
    if (!out.warnings.contains("Stereo files made from the left and right recordings: " + where.getFullPathName()))
        out.warnings.add("Stereo files made from the left and right recordings: " + where.getFullPathName());
    // Made once: the same two files make the same one.
    if (target.existsAsFile() && target.getLastModificationTime() >= left.getLastModificationTime()
        && target.getLastModificationTime() >= right.getLastModificationTime())
        return target;
    cydaw::audio::AudioFormatManager formats;
    cydaw::integration::registerCyAudioCoreReaders(formats);
    std::unique_ptr<cydaw::audio::AudioFormatReader> leftReader(formats.createReaderFor(left));
    std::unique_ptr<cydaw::audio::AudioFormatReader> rightReader(formats.createReaderFor(right));
    if (leftReader == nullptr || rightReader == nullptr) {
        out.warnings.add("\"" + name + "\": its two channels could not be read together; its left one plays.");
        return left;
    }
    if (target.getParentDirectory().createDirectory().failed()) {
        out.warnings.add("No folder for the imported audio at " + target.getParentDirectory().getFullPathName());
        return left;
    }
    const auto length = std::max(leftReader->lengthInSamples, rightReader->lengthInSamples);
    (void) target.deleteFile();
    cydaw::integration::WaveFormat wav;
    std::unique_ptr<cydaw::base::OutputStream> stream(target.createOutputStream());
    if (stream == nullptr)
        return left;
    const auto bits = std::max(16, std::min(24, static_cast<int>(leftReader->bitsPerSample)));
    std::unique_ptr<cydaw::audio::AudioFormatWriter> writer(
        wav.createWriterFor(stream.get(), leftReader->sampleRate, 2, bits, {}, 0));
    if (writer == nullptr)
        return left;
    (void) stream.release();
    cydaw::audio::SampleBuffer<float> block(2, 65'536);
    for (std::int64_t at = 0; at < length; at += block.getNumSamples()) {
        const auto count = static_cast<int>(std::min<std::int64_t>(block.getNumSamples(), length - at));
        block.clear();
        auto* channels = block.getArrayOfWritePointers();
        (void) leftReader->read(&channels[0], 1, at, count);
        (void) rightReader->read(&channels[1], 1, at, count);
        (void) writer->writeFromAudioSampleBuffer(block, 0, count);
    }
    return target;
}

} // namespace shared
} // namespace cydaw::app::project_import
