include(FetchContent)

set(CYDAW_CYMODELHUB_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../CyModelHub" CACHE PATH
    "Local CyModelHub checkout, preferred over the published client pin")
set(cydaw_modelhub_revision bda477b76f563fef6b02213fe630a87530399c9f)
# An embedded consumer needs only the MIT client, never the service or desktop app.
set(CYMODELHUB_BUILD_SERVICE OFF)
set(CYMODELHUB_BUILD_APP OFF)
set(CYMODELHUB_BUILD_TESTS OFF)
if(EXISTS "${CYDAW_CYMODELHUB_SOURCE_DIR}/include/cymodelhub/client.hpp")
    file(REAL_PATH "${CYDAW_CYMODELHUB_SOURCE_DIR}" cydaw_modelhub_source)
    find_package(Git QUIET)
    set(cydaw_modelhub_revision "")
    if(Git_FOUND)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -c "safe.directory=${cydaw_modelhub_source}"
            -C "${cydaw_modelhub_source}" rev-parse --show-toplevel
            OUTPUT_VARIABLE cydaw_modelhub_git_root OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        # (Sources without their .git, inside CyDaw's folder: the commit found
        # would be CyDaw's own.)
        if(cydaw_modelhub_git_root STREQUAL cydaw_modelhub_source)
            execute_process(COMMAND "${GIT_EXECUTABLE}" -c "safe.directory=${cydaw_modelhub_source}"
                -C "${cydaw_modelhub_source}" rev-parse HEAD
                OUTPUT_VARIABLE cydaw_modelhub_revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        endif()
    endif()
    if(NOT cydaw_modelhub_revision)
        set(cydaw_modelhub_revision "local source snapshot")
    endif()
    add_subdirectory("${cydaw_modelhub_source}" "${CMAKE_CURRENT_BINARY_DIR}/cymodelhub" EXCLUDE_FROM_ALL)
else()
    FetchContent_Declare(CyModelHub GIT_REPOSITORY https://github.com/MrMybal/CyModelHub.git
        GIT_TAG "${cydaw_modelhub_revision}" GIT_SHALLOW FALSE)
    FetchContent_MakeAvailable(CyModelHub)
    set(cydaw_modelhub_source "${cymodelhub_SOURCE_DIR}")
endif()
message(STATUS "CyModelHub client source: ${cydaw_modelhub_source} (${cydaw_modelhub_revision})")

# Keep the client's public nlohmann/json ABI inside this adapter. The host's
# existing JSON release need not match the standalone client's bundled release.
add_library(cydaw_modelhub_client STATIC src/v2/ModelHubClient.cpp)
target_include_directories(cydaw_modelhub_client PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/v2")
target_compile_features(cydaw_modelhub_client PUBLIC cxx_std_20)
target_link_libraries(cydaw_modelhub_client PRIVATE CyModelHub::Client)
target_compile_options(cydaw_modelhub_client PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8;/EHsc>)

function(cydaw_copy_modelhub_notices target)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target}>/Licenses/CyModelHub"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${cydaw_modelhub_source}/LICENSE-MIT"
            "$<TARGET_FILE_DIR:${target}>/Licenses/CyModelHub/LICENSE-MIT"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${cydaw_modelhub_source}/third_party/nlohmann/LICENSE.MIT"
            "$<TARGET_FILE_DIR:${target}>/Licenses/CyModelHub/nlohmann-LICENSE.MIT" VERBATIM)
endfunction()
