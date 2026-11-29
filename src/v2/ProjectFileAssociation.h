#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#if defined(_WIN32)
#include <windows.h>
#else
#include <cstdint>
using LSTATUS = long;
inline constexpr LSTATUS ERROR_SUCCESS = 0;
#endif
#include <string>

namespace cydaw::v2::shell {
inline constexpr wchar_t projectProgId[] = L"CyDaw.Project";
inline constexpr int projectIconResource = 102;
struct AssociationResult {
    LSTATUS error { ERROR_SUCCESS };
    bool changed {};
    bool defaultAssigned {};
    explicit operator bool() const noexcept { return error == ERROR_SUCCESS; }
};
// The caller supplies a Classes root, allowing tests to use an isolated registry
// subtree. Existing handlers are preserved; Windows UserChoice is never changed.
#if defined(_WIN32)
AssociationResult registerProjectFilesAt(HKEY classesRoot, const std::wstring& executable,
                                         const std::wstring& inheritedHandler = {});
#endif
AssociationResult registerCurrentProjectFiles();
} // namespace cydaw::v2::shell
