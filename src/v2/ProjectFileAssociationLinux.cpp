#include "ProjectFileAssociation.h"
#include <cydaw/base/File.h>
#include <cydaw/base/Process.h>
#include <cydaw/base/Utilities.h>

namespace cydaw::v2::shell {
AssociationResult registerCurrentProjectFiles() {
    using namespace cydaw::base;
    const auto executable=File::getSpecialLocation(File::currentExecutableFile);
    auto data=SystemStats::getEnvironmentVariable("XDG_DATA_HOME",{});
    if(data.isEmpty())data=File::getSpecialLocation(File::userHomeDirectory).getChildFile(".local/share").getFullPathName();
    const auto applications=File(data).getChildFile("applications");
    const auto mime=File(data).getChildFile("mime/packages");
    if(applications.createDirectory().failed()||mime.createDirectory().failed())return {1};
    auto command=executable.getFullPathName().replace("\\","\\\\").replace("\"","\\\"").replace("`","\\`").replace("$","\\$").replace("%","%%");
    const auto desktop="[Desktop Entry]\nType=Application\nName=CyDaw\nExec=\""+command+"\" %f\nTerminal=false\nCategories=AudioVideo;Audio;\nMimeType=application/x-cydaw;\n";
    const auto xml=Text("<?xml version=\"1.0\" encoding=\"UTF-8\"?><mime-info xmlns=\"http://www.freedesktop.org/standards/shared-mime-info\"><mime-type type=\"application/x-cydaw\"><comment>CyDaw project</comment><glob pattern=\"*.cydaw\"/></mime-type></mime-info>");
    if(!applications.getChildFile("mrmybal.cydaw.desktop").replaceWithText(desktop)||!mime.getChildFile("mrmybal.cydaw.xml").replaceWithText(xml))return {1};
    ChildProcess update;update.start(TextList{"update-mime-database",mime.getParentDirectory().getFullPathName()});update.waitForProcessToFinish(5000);
    ChildProcess refresh;refresh.start(TextList{"update-desktop-database",applications.getFullPathName()});refresh.waitForProcessToFinish(5000);
    // Registration adds an available handler, preserving the person's default.
    return {0,true,false};
}
} // namespace cydaw::v2::shell
