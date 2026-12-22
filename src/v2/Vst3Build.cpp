#include <cydaw/base/Process.h>
#include <cydaw/base/Thread.h>
#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#include "Vst3Build.h"

#include "Locations.h"
#include "WorkerText.h"

#if defined(_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
#endif

namespace cydaw::v2 {
namespace {



// What the compiler writes: UTF-8, else the console's code page (Visual
// Studio's French messages come in CP850). Control characters other than
// tabs are dropped.
cydaw::base::Text fromConsole(const char* data, const int size)
{
    cydaw::base::Text text;
    if (cydaw::base::Text::isValidUTF8(data, size)) {
        text = cydaw::base::Text::fromUTF8(data, size);
    } else {
#if defined(_WIN32)
        const auto wide = MultiByteToWideChar(CP_OEMCP, 0, data, size, nullptr, 0);
        std::wstring converted(static_cast<std::size_t>(std::max(0, wide)), L'\0');
        if (wide > 0)
            MultiByteToWideChar(CP_OEMCP, 0, data, size, converted.data(), wide);
        text = cydaw::base::Text(converted.c_str());
#else
        text = cydaw::base::Text::fromUTF8(data,size);
#endif
    }
    cydaw::base::Text clean;
    for (const auto character : text)
        if (character >= 0x20 || character == '\t' || character == '\n')
            clean += cydaw::base::Text::charToString(character);
    return clean;
}
constexpr auto kLogLines = 400;

cydaw::base::File cmakeOnPath()
{
    const auto path = cydaw::base::SystemStats::getEnvironmentVariable("PATH", {});
    for (const auto& folder : cydaw::base::TextList::fromTokens(path, ";", "\""))
        if (const auto candidate = cydaw::base::File(folder.trim()).getChildFile("cmake.exe"); folder.isNotEmpty() && candidate.existsAsFile())
            return candidate;
    return {};
}

cydaw::base::File executableOnPath(const cydaw::base::Text& name)
{
    for(const auto& folder:cydaw::base::TextList::fromTokens(cydaw::base::SystemStats::getEnvironmentVariable("PATH",{}),";","\""))
        if(folder.trim().isNotEmpty())
            if(auto file=cydaw::base::File(folder.trim()).getChildFile(name);file.existsAsFile()&&!file.getFullPathName().containsIgnoreCase("WindowsApps"))return file;
    return {};
}

cydaw::base::File visualStudioCmake()
{
    for (const auto* root : { "C:\\Program Files\\Microsoft Visual Studio\\2022", "C:\\Program Files (x86)\\Microsoft Visual Studio\\2022" })
        for (const auto* edition : { "Community", "Professional", "Enterprise", "BuildTools" }) {
            const auto candidate = cydaw::base::File(root).getChildFile(edition).getChildFile(
                "Common7\\IDE\\CommonExtensions\\Microsoft\\CMake\\CMake\\bin\\cmake.exe");
            if (candidate.existsAsFile())
                return candidate;
        }
    return {};
}

} // namespace

bool Vst3Build::isSourceRoot(const cydaw::base::File& folder)
{
    const auto lists = folder.getChildFile("CMakeLists.txt");
    return lists.existsAsFile() && lists.getSize() < 2 * 1024 * 1024
           && folder.getChildFile("src/native_plugin/NativePlugin.cmake").existsAsFile();
}

Vst3Build::Tools Vst3Build::findTools(const cydaw::base::File& sourceRootHint)
{
    Tools tools;
    tools.cmake = cmakeOnPath();
    if (!tools.cmake.existsAsFile())
        tools.cmake = visualStudioCmake();
    if (sourceRootHint != cydaw::base::File() && isSourceRoot(sourceRootHint)) {
        tools.sourceRoot = sourceRootHint;
    } else if (const auto fromEnvironment = cydaw::base::SystemStats::getEnvironmentVariable("CYDAW_SOURCE_ROOT", {});
               fromEnvironment.isNotEmpty() && isSourceRoot(cydaw::base::File(fromEnvironment))) {
        tools.sourceRoot = cydaw::base::File(fromEnvironment);
    } else {
        // Run from a build folder of the sources: they are a few levels up.
        auto folder = cydaw::base::File::getSpecialLocation(cydaw::base::File::currentExecutableFile).getParentDirectory();
        for (auto level = 0; level < 7 && folder.exists(); ++level, folder = folder.getParentDirectory()) {
            if (isSourceRoot(folder)) {
                tools.sourceRoot = folder;
                break;
            }
            if (folder.isRoot())
                break;
        }
    }
    tools.ninja=executableOnPath("ninja.exe");
    if(!tools.ninja.existsAsFile()&&tools.cmake.existsAsFile()) {
        auto candidate=tools.cmake.getParentDirectory().getParentDirectory().getSiblingFile("Ninja").getChildFile("ninja.exe");
        if(candidate.existsAsFile())tools.ninja=candidate;
    }
    tools.python=executableOnPath("python.exe");
    if(!tools.python.existsAsFile()) {
        const auto local=cydaw::base::File::getSpecialLocation(cydaw::base::File::userApplicationDataDirectory).getSiblingFile("Local").getChildFile("Programs/Python");
        for(const auto& folder:local.findChildFiles(cydaw::base::File::findDirectories,false,"Python*"))
            if(folder.getChildFile("python.exe").existsAsFile())tools.python=folder.getChildFile("python.exe");
    }
    const auto configured=cydaw::base::SystemStats::getEnvironmentVariable("CYDAW_PLUGIN_TOOLCHAINS",{});
    tools.linuxToolchain=(configured.isNotEmpty()?cydaw::base::File(configured):locations::folder(Location::cache).getChildFile("plugin-toolchains")).getChildFile("linux/linux-x86_64.cmake");
    if (tools.sourceRoot.isDirectory())
        tools.vst3Sdk = tools.sourceRoot.getChildFile("build/native-vst3-sdk");
    return tools;
}

cydaw::base::File Vst3Build::workFolder()
{
    return locations::folder(Location::cache).getChildFile("vst3-native");
}

Vst3Build::Vst3Build() : cydaw::base::Thread("CyDAW VST3 build") {}

Vst3Build::~Vst3Build()
{
    signalThreadShouldExit();
    stopThread(15'000);
}

bool Vst3Build::start(const cydaw::base::File& project, const cydaw::base::File& destination, const cydaw::base::Text& productName,
                      const Tools& tools, const cydaw::base::Text& format)
{
    return startBatch({Job{project,destination,productName,format,"Windows"}},tools);
}

bool Vst3Build::startBatch(const std::vector<Job>& jobs,const Tools& tools)
{
    if(running()||isThreadRunning()||!tools.ready()||jobs.empty())return false;
    for(const auto& job:jobs)
        if((job.format!="VST3"&&job.format!="CLAP"&&job.format!="LV2")||(job.platform!="Windows"&&job.platform!="Linux"))return false;
    {
        const std::scoped_lock lock(mutex_);
        jobs_=jobs;tools_=tools;results_.clear();log_.clear();bundle_=cydaw::base::File();failure_.clear();
        started_=cydaw::base::Time::getMillisecondCounterHiRes()*.001;finished_=0;
    }
    phase_=Phase::configuring;startThread(cydaw::base::Thread::Priority::low);return true;
}
std::vector<Vst3Build::JobResult> Vst3Build::results()const
{
    const std::scoped_lock lock(mutex_);return results_;
}

void Vst3Build::cancel()
{
    signalThreadShouldExit();
}

cydaw::base::TextList Vst3Build::log() const
{
    const std::scoped_lock lock(mutex_);
    return log_;
}

cydaw::base::File Vst3Build::bundle() const
{
    const std::scoped_lock lock(mutex_);
    return bundle_;
}

cydaw::base::Text Vst3Build::failure() const
{
    const std::scoped_lock lock(mutex_);
    return failure_;
}

double Vst3Build::elapsedSeconds() const
{
    const std::scoped_lock lock(mutex_);
    const auto end = finished_ > 0.0 ? finished_ : cydaw::base::Time::getMillisecondCounterHiRes() * 0.001;
    return started_ > 0.0 ? end - started_ : 0.0;
}

void Vst3Build::addLine(const cydaw::base::Text& line)
{
    const std::scoped_lock lock(mutex_);
    log_.add(line);
    (void)workFolder().getChildFile("build.log").appendText(line+"\n",false,false,"\n");
    if (log_.size() > kLogLines)
        log_.removeRange(0, log_.size() - kLogLines);
}

void Vst3Build::finish(const Phase phase, const cydaw::base::Text& failure)
{
    {
        const std::scoped_lock lock(mutex_);
        failure_ = failure;
        finished_ = cydaw::base::Time::getMillisecondCounterHiRes() * 0.001;
    }
    phase_ = phase;
}

bool Vst3Build::runStep(const cydaw::base::TextList& command)
{
    addLine("> " + command.joinIntoString(" "));
    cydaw::base::ChildProcess process;
    const auto windows=cydaw::base::SystemStats::getEnvironmentVariable("SystemRoot","C:/Windows");
    const auto path=windows+"/System32;"+windows+";"+cydaw::base::SystemStats::getEnvironmentVariable("PATH",{});
    cydaw::base::TextList clean {tools_.cmake.getFullPathName(), "-E", "env", "--unset=PATH", "--unset=Path", "Path="+path, "--"};
    // MSBuild uses the mixed-case Path property for post-build tools; an
    // uppercase PATH is replaced by an empty property in VC targets.
    // SDK post-build commands also contain paths relative to the build directory.
    if(command.size()>2 && command[1]=="--build")
        clean.addArray({command[0],"-E","chdir",command[2]});
    clean.addArray(command);
    if (!process.start(clean, cydaw::base::ChildProcess::wantStdOut | cydaw::base::ChildProcess::wantStdErr)) {
        addLine("could not start " + command[0]);
        return false;
    }
    cydaw::base::Text pending;
    char buffer[4096];
    for (;;) {
        if (threadShouldExit()) {
            process.kill();
            return false;
        }
        const auto read = process.readProcessOutput(buffer, sizeof(buffer));
        if (read > 0) {
            pending += fromConsole(buffer, read);
            for (auto newline = pending.indexOfChar('\n'); newline >= 0; newline = pending.indexOfChar('\n')) {
                addLine(pending.substring(0, newline).trimEnd());
                pending = pending.substring(newline + 1);
            }
            continue;
        }
        if (!process.isRunning())
            break;
        wait(50);
    }
    if (pending.trim().isNotEmpty())
        addLine(pending.trimEnd());
    const auto code = process.getExitCode();
    if (code != 0)
        addLine("exit code " + cydaw::base::Text(static_cast<int>(code)));
    return code == 0;
}

void Vst3Build::run()
{
    (void)workFolder().createDirectory();
    (void)workFolder().getChildFile("build.log").replaceWithText(cydaw::base::Text());
    bool failed=false;
    for(const auto& job:jobs_) {
        if(threadShouldExit()){finish(Phase::cancelled);return;}
        phase_=Phase::configuring;
        addLine("=== "+job.platform+" / "+job.format+" ===");
        const auto success=runJob(job);
        {
            const std::scoped_lock lock(mutex_);
            results_.push_back({job.format,job.platform,success?bundle_:cydaw::base::File(),success?cydaw::base::Text():failure_});
        }
        failed|=!success;
        if(threadShouldExit()){finish(Phase::cancelled);return;}
    }
    finish(failed?Phase::failed:Phase::done,failed?ui::workerText("Certaines cibles ont échoué ; voir les résultats et le journal.","Some targets failed; see the results and the log."):cydaw::base::Text());
}

bool Vst3Build::runJob(const Job& job)
{
    const auto jobFailed = [this](Phase, const cydaw::base::Text& message) {
        const std::scoped_lock lock(mutex_);
        failure_=message;
        for(auto i=log_.size()-1;i>=0;--i)
            if(log_[i].containsIgnoreCase("error:")||log_[i].containsIgnoreCase("fatal error")||log_[i].contains("CMake Error")) {
                failure_ += "\n" + log_[i].trim();
                break;
            }
    };
    const auto tools=tools_;
    const auto project=job.project;
    const auto destination=job.destination;
    const auto productName=job.productName;
    const auto format=job.format;
    const auto linuxTarget=job.platform=="Linux";
    if(linuxTarget) {
        if(!tools.python.existsAsFile()||!tools.ninja.existsAsFile()) {
            jobFailed(Phase::failed,"Linux needs Python 3 and Ninja (included with Visual Studio CMake)");return false;
        }
        if(!tools.linuxToolchain.existsAsFile()) {
            if(!runStep({tools.python.getFullPathName(),tools.sourceRoot.getChildFile("tools/setup_plugin_toolchains.py").getFullPathName(),
                         "--output",tools.linuxToolchain.getParentDirectory().getFullPathName()})) {
                jobFailed(Phase::failed,"Could not prepare the local Linux toolchain");return false;
            }
        }
    }
    (void)workFolder().createDirectory();
    // One working folder for every export: the sources compiled once are
    // reused by the next device.
    const auto work = linuxTarget ? workFolder().getSiblingFile(format.toLowerCase()+"-linux-native") : format == "VST3" ? workFolder() : workFolder().getSiblingFile(format.toLowerCase() + "-native");
    const auto source = work.getChildFile("project");
    const auto output = work.getChildFile("build");
    if (!work.createDirectory() || (source.exists() && !source.deleteRecursively()) || !project.copyDirectoryTo(source)) {
        jobFailed(Phase::failed, "could not prepare " + source.getFullPathName());
        return false;
    }
    cydaw::base::TextList configure { tools.cmake.getFullPathName(), "-S", source.getFullPathName(), "-B", output.getFullPathName(),
                                  "-DCYDAW_SOURCE_ROOT=" + tools.sourceRoot.getFullPathName().replaceCharacter('\\', '/'),
                                  "-DCYDAW_EXPORT_FORMAT=" + format,
                                  "-DCYDAW_BUILD_TESTS=OFF", "-DCYDAW_BUILD_GRAPH_EDITOR=OFF",
                                  "-DCYDAW_BUILD_GRAPH_RUNTIME_PLUGIN=OFF", "-DCYDAW_BUILD_V2=OFF", "-DCYDAW_ENABLE_LTO=OFF" };
    if(linuxTarget)configure.addArray({"-G","Ninja","-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_TOOLCHAIN_FILE="+tools.linuxToolchain.getFullPathName().replaceCharacter('\\','/'),
        "-DCMAKE_MAKE_PROGRAM="+tools.ninja.getFullPathName().replaceCharacter('\\','/'),
        "-DCYDAW_HOST_PYTHON="+tools.python.getFullPathName().replaceCharacter('\\','/')});
    else configure.addArray({"-G","Visual Studio 17 2022","-A","x64"});
    if (format == "VST3" && tools.vst3Sdk.getChildFile("CMakeLists.txt").existsAsFile())
        configure.add("-DCYDAW_VST3_SDK_DIR=" + tools.vst3Sdk.getFullPathName().replaceCharacter('\\', '/'));
    if (!runStep(configure)) {
        jobFailed(threadShouldExit() ? Phase::cancelled : Phase::failed, "CMake could not configure the project");
        return false;
    }
    phase_ = Phase::building;
    // The build folder is every export's: the bundles an earlier export left
    // there go first, so the one found next is this device's.
    const auto built = output.getChildFile(format).getChildFile("Release");
    const auto extension = "." + format.toLowerCase();
    const auto bundleType = format == "CLAP" ? cydaw::base::File::findFiles : cydaw::base::File::findDirectories;
    if(!(linuxTarget&&format=="LV2")) for (const auto& old : built.findChildFiles(bundleType, false, "*" + extension))
        (void) old.deleteRecursively();
    if (!runStep({ tools.cmake.getFullPathName(), "--build", output.getFullPathName(), "--config", "Release", "--target", "CyDAWGeneratedGraphPlugin_" + format,
                   "--parallel", "4" })) {
        jobFailed(threadShouldExit() ? Phase::cancelled : Phase::failed, "the build failed; the log says why");
        return false;
    }
    // The bundle, beside the project the person keeps: the one named after
    // the product, else the newest (a name the build wrote otherwise).
    auto bundles = built.findChildFiles(bundleType, false, "*" + extension);
    if (bundles.isEmpty()) {
        jobFailed(Phase::failed, "no " + extension + " in " + built.getFullPathName());
        return false;
    }
    auto made = bundles.getFirst();
    for (const auto& bundle : bundles)
        if (bundle.getFileNameWithoutExtension() == productName)
            made = bundle;
        else if (made.getFileNameWithoutExtension() != productName && bundle.getLastModificationTime() > made.getLastModificationTime())
            made = bundle;
    auto name = cydaw::base::File::createLegalFileName(productName).trim();
    if (name.isEmpty())
        name = made.getFileNameWithoutExtension();
    const auto target = destination.getChildFile(name + extension);
    if ((target.exists() && !target.deleteRecursively()) || !destination.createDirectory()
        || !(made.isDirectory() ? made.copyDirectoryTo(target) : made.copyFileTo(target))) {
        jobFailed(Phase::failed, "could not copy the plugin to " + target.getFullPathName());
        return false;
    }
    {
        const std::scoped_lock lock(mutex_);
        bundle_ = target;
    }
    if (format == "CLAP") {
        const auto licenses = made.getSiblingFile(made.getFileName() + ".Licenses");
        if (licenses.isDirectory() && !licenses.copyDirectoryTo(target.getSiblingFile(target.getFileName() + ".Licenses"))) {
            jobFailed(Phase::failed, "Cannot copy CLAP licenses"); return false;
        }
        // Its voice data (a sampler's samples), beside it under its new name.
        const auto resources = made.getSiblingFile(made.getFileName() + ".Resources");
        const auto placed = target.getSiblingFile(target.getFileName() + ".Resources");
        (void) placed.deleteRecursively();
        if (resources.isDirectory() && !resources.copyDirectoryTo(placed)) {
            jobFailed(Phase::failed, "Cannot copy the CLAP's voice data"); return false;
        }
    }
    addLine(format + ": " + target.getFullPathName());
    return true;
}

} // namespace cydaw::v2
