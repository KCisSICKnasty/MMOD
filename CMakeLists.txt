cmake_minimum_required(VERSION 3.25)

project(MMOD VERSION 1.9.0 DESCRIPTION "Game modding and runtime-analysis tool" LANGUAGES CXX)
include(cmake/version.cmake)  # mmod_version_info(): version details in the programs

# Only the parts of MMOD that go into 32-bit games, built 32-bit (cmake/x86.cmake builds them this
# way, as a separate build). No Qt.
option(MMOD_X86_ONLY "Build only the 32-bit helper and the 32-bit practice program" OFF)
if(NOT WIN32 OR (NOT CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT MMOD_X86_ONLY))
    message(FATAL_ERROR "MMOD builds for Windows x64 only.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Put every executable in one folder so the app, tests and test target sit together.
if(NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)  # the trainer's own build is told where (see tools/trainer)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
endif()

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8 /Zc:__cplusplus)
endif()
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN MMOD_VERSION="${PROJECT_VERSION}")

option(MMOD_BUILD_TESTS "Build the MMOD unit tests" ON)
# Only MMOD-Trainer.exe, with the C runtime linked in (tools/trainer builds it this way, as a
# separate build, so exported trainers are a single file). No Qt.
option(MMOD_TRAINER_ONLY "Build only the standalone trainer program" OFF)
if(MMOD_X86_ONLY)
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
        message(FATAL_ERROR "MMOD_X86_ONLY needs the 32-bit compiler.")
    endif()
    add_subdirectory(helper)
    add_subdirectory(tools/fake_mono)
    add_subdirectory(tools/fake_il2cpp)
    add_subdirectory(tools/test_target)
    return()
endif()
if(MMOD_TRAINER_ONLY)
    add_subdirectory(core)
    add_subdirectory(scripting)
    add_subdirectory(tools/trainer)
    return()
endif()

# Found once here so every subdirectory (app, tests) sees the same Qt targets.
set(_mmod_qt_components Widgets Concurrent Network)
if(MMOD_BUILD_TESTS)
    list(APPEND _mmod_qt_components Test)
endif()
find_package(Qt6 6.5 REQUIRED COMPONENTS ${_mmod_qt_components})
qt_standard_project_setup()

add_subdirectory(core)
add_subdirectory(scripting)
add_subdirectory(decompiler)
add_subdirectory(helper)
include(cmake/x86.cmake)  # the 32-bit helper (before the trainer, which carries it)
add_subdirectory(app)
add_subdirectory(tools/csharp)
add_subdirectory(tools/fake_mono)
add_subdirectory(tools/fake_il2cpp)
add_subdirectory(tools/test_target)
add_subdirectory(tools/test_dll)
add_subdirectory(tools/trainer)
add_subdirectory(tools/ue_probe)
add_subdirectory(tools/cli)

if(MMOD_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# Releases: scripts\package.cmd (CPack zip).
include(cmake/package.cmake)
