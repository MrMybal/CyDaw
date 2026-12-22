#pragma once

#include <filesystem>

namespace cydaw::v2 {

// What a crash leaves behind, on this computer only (nothing is sent):
//   cydaw-<date>-<time>-<process>.txt  version, build id, thread, every frame
//                                      as module+offset, then with names when
//                                      the symbols are at hand;
//   the same name with .dmp            Windows: a minidump of the threads'
//                                      stacks and the modules.
// The offsets are enough to find the lines later, with the symbols archived
// beside each release.

// %LOCALAPPDATA%\CyDAW\crash, $XDG_DATA_HOME/CyDAW/crash; empty when unknown.
std::filesystem::path crashReportFolder();

// Catches the crashes of every thread from here on, and keeps the ten most
// recent reports of earlier ones.
void installCrashReport();

} // namespace cydaw::v2
