# How CyDaw's own targets are compiled and linked, in one place: symbols,
# link-time optimisation, hardening, sanitizers and fuzzing.
include_guard(GLOBAL)

# (An exported plug-in builds these sources too, inside its own project: it
# ships neither CyDaw's symbols nor its protections.)
option(CYDAW_RELEASE_SYMBOLS "Debug information for the shipped configurations, in separate files" ${PROJECT_IS_TOP_LEVEL})
option(CYDAW_HARDENING "Control-flow guard, stack and library-loading protections" ${PROJECT_IS_TOP_LEVEL})
set(CYDAW_SANITIZE "" CACHE STRING "Sanitizer every target is built with: empty, or address")
set_property(CACHE CYDAW_SANITIZE PROPERTY STRINGS "" address)
option(CYDAW_FUZZ "Build the libFuzzer targets of tests/fuzz (with the address sanitizer)" OFF)
if(CYDAW_FUZZ AND NOT CYDAW_SANITIZE)
    set(CYDAW_SANITIZE address)
endif()
if(CYDAW_SANITIZE AND NOT CYDAW_SANITIZE STREQUAL "address")
    message(FATAL_ERROR "CYDAW_SANITIZE: only \"address\" is supported, not \"${CYDAW_SANITIZE}\"")
endif()
if(CYDAW_FUZZ AND NOT MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "CYDAW_FUZZ needs MSVC or Clang: libFuzzer comes with them")
endif()

if(CYDAW_SANITIZE)
    if(MSVC)
        add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/fsanitize=address;/Z7>")
        # Checked by the sanitizer itself, and incompatible with it.
        foreach(language IN ITEMS C CXX)
            string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_${language}_FLAGS_DEBUG "${CMAKE_${language}_FLAGS_DEBUG}")
        endforeach()
        add_link_options(/DEBUG /INCREMENTAL:NO)
        # libFuzzer's own runtime and every library must agree on these.
        add_compile_definitions(_DISABLE_VECTOR_ANNOTATION _DISABLE_STRING_ANNOTATION)
    else()
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer -g)
        add_link_options(-fsanitize=address)
    endif()
endif()
if(CYDAW_FUZZ)
    # Coverage for every library a fuzzer reaches; its main comes with the
    # fuzzer alone (cydaw_add_fuzzer).
    if(MSVC)
        add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/fsanitize-coverage=edge;/fsanitize-coverage=inline-8bit-counters;/fsanitize-coverage=trace-cmp;/fsanitize-coverage=trace-div>")
        # What it counts with, for the programs that are no fuzzer.
        add_link_options($<IF:$<CONFIG:Debug>,/DEFAULTLIB:sancovd,/DEFAULTLIB:sancov>)
    else()
        add_compile_options(-fsanitize=fuzzer-no-link)
    endif()
endif()

# A crash report names an address in CyDaw: only these files turn it into a
# function and a line. /Z7 keeps them in the objects (a static library needs
# no PDB of its own, and parallel compiles do not wait for one another);
# cydaw_separate_symbols has the linker write one PDB per shipped program.
if(CYDAW_RELEASE_SYMBOLS AND NOT CYDAW_SANITIZE)
    if(MSVC)
        add_compile_options("$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release,MinSizeRel>>:/Z7>")
    else()
        # Line tables only: a stack is what they are for.
        add_compile_options("$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release,MinSizeRel>>:-g1>")
    endif()
endif()

# The symbols of a shipped program go to <build>/symbols/<configuration>, away
# from the folder the packages are made from: they are archived beside a
# release (Linux: split from the program), never installed with it.
function(cydaw_separate_symbols)
    if(NOT CYDAW_RELEASE_SYMBOLS OR CYDAW_SANITIZE)
        return()
    endif()
    foreach(target IN LISTS ARGN)
        if(MSVC)
            set_target_properties(${target} PROPERTIES PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/symbols/$<CONFIG>")
            # /DEBUG alone would keep the code nothing calls.
            target_link_options(${target} PRIVATE "$<$<CONFIG:Release,MinSizeRel>:/DEBUG>"
                "$<$<CONFIG:Release,MinSizeRel>:/OPT:REF>" "$<$<CONFIG:Release,MinSizeRel>:/OPT:ICF>"
                "$<$<CONFIG:Release,MinSizeRel>:/INCREMENTAL:NO>")
            if(CYDAW_ENABLE_LTO)
                target_link_options(${target} PRIVATE "$<$<CONFIG:RelWithDebInfo>:/OPT:REF>"
                    "$<$<CONFIG:RelWithDebInfo>:/OPT:ICF>" "$<$<CONFIG:RelWithDebInfo>:/INCREMENTAL:NO>")
            endif()
        elseif(CMAKE_OBJCOPY AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # (What the debugger, and a crash report, find them by.)
            target_link_options(${target} PRIVATE LINKER:--build-id)
            set(symbols "${CMAKE_BINARY_DIR}/symbols/$<CONFIG>")
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "${symbols}"
                COMMAND ${CMAKE_OBJCOPY} --only-keep-debug "$<TARGET_FILE:${target}>" "${symbols}/$<TARGET_FILE_NAME:${target}>.debug"
                COMMAND ${CMAKE_OBJCOPY} --strip-debug "--add-gnu-debuglink=${symbols}/$<TARGET_FILE_NAME:${target}>.debug"
                    "$<TARGET_FILE:${target}>"
                VERBATIM)
        endif()
    endforeach()
endfunction()

# Link-time optimisation for the optimised configurations, libraries included:
# without theirs, the engine's code stays out of it.
function(cydaw_link_time_optimisation)
    if(NOT CYDAW_ENABLE_LTO OR CYDAW_SANITIZE)
        return()
    endif()
    foreach(configuration IN ITEMS RELEASE RELWITHDEBINFO MINSIZEREL)
        set_property(TARGET ${ARGN} PROPERTY INTERPROCEDURAL_OPTIMIZATION_${configuration} TRUE)
    endforeach()
endfunction()

# Protections against a corrupted memory taking over the program. Not for the
# libraries whose inner loops run per sample (cydaw_core, CyDSP): each call
# through a pointer is checked.
function(cydaw_harden)
    if(NOT CYDAW_HARDENING OR CYDAW_SANITIZE)
        return()
    endif()
    foreach(target IN LISTS ARGN)
        get_target_property(type ${target} TYPE)
        if(MSVC)
            target_compile_options(${target} PRIVATE /guard:cf)
            if(NOT type STREQUAL "STATIC_LIBRARY")
                target_link_options(${target} PRIVATE /GUARD:CF)
            endif()
        elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_compile_options(${target} PRIVATE -fstack-protector-strong
                "$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-U_FORTIFY_SOURCE>"
                "$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-D_FORTIFY_SOURCE=2>")
            if(NOT type STREQUAL "STATIC_LIBRARY")
                target_link_options(${target} PRIVATE LINKER:-z,relro LINKER:-z,now)
            endif()
        endif()
    endforeach()
endfunction()

# The hardware's shadow stack (Windows 11, recent processors). Not for the
# plug-in worker: copy protections of the plug-ins it loads rewrite returns.
function(cydaw_shadow_stack)
    if(CYDAW_HARDENING AND NOT CYDAW_SANITIZE AND MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8
            AND NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM")
        foreach(target IN LISTS ARGN)
            target_link_options(${target} PRIVATE /CETCOMPAT)
        endforeach()
    endif()
endfunction()

# /sdl: what reads files and answers from elsewhere. Its checks also make
# errors of the unsafe C functions.
function(cydaw_strict_checks)
    if(CYDAW_HARDENING AND MSVC)
        foreach(target IN LISTS ARGN)
            target_compile_options(${target} PRIVATE /sdl)
            # u8path, in the public File.h: deprecated by C++20, not unsafe.
            target_compile_definitions(${target} PRIVATE _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING)
        endforeach()
    endif()
endfunction()

# The application at the libraries' warning level, but for:
#   4456 to 4459  a name hiding another one: usual in the views' nested lambdas;
#   4996          u8path (deprecated by C++20) and getenv, both meant.
# Headers of the system and of third parties, included with <>, say nothing.
function(cydaw_application_warnings)
    if(MSVC)
        foreach(target IN LISTS ARGN)
            target_compile_options(${target} PRIVATE /W4 /external:anglebrackets /external:W0
                /wd4456 /wd4457 /wd4458 /wd4459)
            target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS
                _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING)
        endforeach()
    endif()
endfunction()

# One reader of files from elsewhere, tests/fuzz/<Name>Fuzz.cpp, twice: as a
# test of every build (its corpus and a few thousand changed copies of it,
# always the same ones), and with CYDAW_FUZZ as a libFuzzer program:
#   <name>_fuzzer tests/fuzz/corpus/<corpus> -max_total_time=600
function(cydaw_add_fuzzer name source corpus)
    set(folder "${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz")
    add_executable(${name}_corpus_tests "${folder}/${source}" "${folder}/CorpusMain.cpp")
    set(programs ${name}_corpus_tests)
    if(CYDAW_FUZZ)
        add_executable(${name}_fuzzer "${folder}/${source}")
        list(APPEND programs ${name}_fuzzer)
        if(MSVC)
            target_compile_options(${name}_fuzzer PRIVATE /fsanitize=fuzzer)
        else()
            target_link_options(${name}_fuzzer PRIVATE -fsanitize=fuzzer)
        endif()
    endif()
    foreach(program IN LISTS programs)
        target_link_libraries(${program} PRIVATE ${ARGN})
        target_compile_features(${program} PRIVATE cxx_std_20)
        if(MSVC)
            target_compile_options(${program} PRIVATE /utf-8 /EHsc)
        endif()
    endforeach()
    add_test(NAME ${name}_corpus_tests COMMAND ${name}_corpus_tests "${folder}/corpus/${corpus}")
endfunction()
