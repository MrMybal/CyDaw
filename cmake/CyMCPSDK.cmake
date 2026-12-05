include(FetchContent)

set(CYDAW_CYMCPSDK_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../../CyMCPSDK" CACHE PATH
    "Local CyMCPSDK source checkout used in preference to the published pin")
set(CYDAW_CYMCPSDK_SOURCE_REVISION "" CACHE STRING "Verified commit of a local source archive; empty uses Git discovery")
set(cydaw_mcp_revision 721df76c33e49d7d7b05bb55dc388e2b2207184b) # SDK 0.8.0 + parallel HTTP fix
option(CYMCP_BUILD_CODE_MODE "Build embedded JavaScript orchestration for CyDaw" ON)
option(CYMCP_ENABLE_INSIGHT "Instrument CyDaw and the SDK with the shared CyInsightLib runtime" OFF)
foreach(component IN ITEMS HTTP PLATFORM MCP AI CHAT_UI)
    set(CYMCP_BUILD_${component} ON)
endforeach()
foreach(component IN ITEMS LOCAL EXAMPLES TESTS BENCHMARKS CHAT_APP)
    set(CYMCP_BUILD_${component} OFF)
endforeach()
if(EXISTS "${CYDAW_CYMCPSDK_SOURCE_DIR}/CMakeLists.txt")
    file(REAL_PATH "${CYDAW_CYMCPSDK_SOURCE_DIR}" cydaw_mcp_source)
    find_package(Git QUIET)
    set(cydaw_mcp_revision "")
    if(Git_FOUND)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -c "safe.directory=${cydaw_mcp_source}"
            -C "${cydaw_mcp_source}" rev-parse --show-toplevel
            OUTPUT_VARIABLE cydaw_mcp_git_root OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(cydaw_mcp_git_root STREQUAL cydaw_mcp_source)
            execute_process(COMMAND "${GIT_EXECUTABLE}" -c "safe.directory=${cydaw_mcp_source}"
                -C "${cydaw_mcp_source}" rev-parse HEAD
                OUTPUT_VARIABLE cydaw_mcp_revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        endif()
    endif()
    if(CYDAW_CYMCPSDK_SOURCE_REVISION)
        string(LENGTH "${CYDAW_CYMCPSDK_SOURCE_REVISION}" cydaw_mcp_revision_length)
        if(NOT cydaw_mcp_revision_length EQUAL 40 OR NOT CYDAW_CYMCPSDK_SOURCE_REVISION MATCHES "^[0-9a-f]+$")
            message(FATAL_ERROR "CYDAW_CYMCPSDK_SOURCE_REVISION must be a verified 40-character commit")
        endif()
        set(cydaw_mcp_revision "${CYDAW_CYMCPSDK_SOURCE_REVISION}")
    endif()
    if(NOT cydaw_mcp_revision)
        set(cydaw_mcp_revision "local source snapshot")
    endif()
    add_subdirectory("${cydaw_mcp_source}" "${CMAKE_CURRENT_BINARY_DIR}/cymcp" EXCLUDE_FROM_ALL)
else()
    FetchContent_Declare(CyMCPSDK GIT_REPOSITORY https://github.com/MrMybal/CyMCPSDK.git
        GIT_TAG "${cydaw_mcp_revision}" GIT_SHALLOW FALSE)
    FetchContent_MakeAvailable(CyMCPSDK)
    set(cydaw_mcp_source "${cymcpsdk_SOURCE_DIR}")
endif()
message(STATUS "CyMCPSDK source: ${cydaw_mcp_source} (${cydaw_mcp_revision})")
file(STRINGS "${cydaw_mcp_source}/CMakeLists.txt" cydaw_sdk_project REGEX "^project\\(CyMCPSDK VERSION ")
if(NOT cydaw_sdk_project MATCHES "VERSION ([0-9]+\\.[0-9]+\\.[0-9]+)")
    message(FATAL_ERROR "Cannot determine CyMCPSDK version")
endif()
if(CMAKE_MATCH_1 VERSION_LESS 0.8.0)
    message(FATAL_ERROR "CyDaw requires CyMCPSDK 0.8.0 or newer")
endif()

function(cydaw_copy_cymcp_notices target)
    cymcp_insight_application(${target})
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target}>/Licenses/CyMCPSDK"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${cydaw_mcp_source}/LICENSE" "${cydaw_mcp_source}/THIRD_PARTY_NOTICES.md"
            "$<TARGET_FILE_DIR:${target}>/Licenses/CyMCPSDK" VERBATIM)
    if(CYMCP_BUILD_CODE_MODE)
        get_target_property(qjs_sources cymcp_js_engine SOURCES)
        list(GET qjs_sources 0 qjs_source)
        get_filename_component(qjs_directory "${qjs_source}" DIRECTORY)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${qjs_directory}/LICENSE"
                "$<TARGET_FILE_DIR:${target}>/Licenses/CyMCPSDK/QuickJS-NG-MIT.txt" VERBATIM)
    endif()
    if(CYMCP_ENABLE_INSIGHT)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${cydaw_mcp_source}/third_party/cyinsightlib/LICENSE"
                "$<TARGET_FILE_DIR:${target}>/Licenses/CyMCPSDK/CyInsightLib-MIT.txt" VERBATIM)
    endif()
endfunction()
