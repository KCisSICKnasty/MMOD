# What goes into a release (scripts\package.cmd makes the zip with CPack):
#   MMOD.exe, mmod-cli.exe, MMOD-Helper.dll       the program, its command line, its in-game helper
#   x86\MMOD-Helper32.dll                        the helper for 32-bit games
#   MMOD-TestTarget.exe                            the practice program
#   MMOD-Trainer.exe                               what exported trainers are made from
#   csharp/, dump/                                 C# source and Tools > Dump game files (.NET)
#   ghidra/x86/                                    the decompiler's x86-64 and x86 language files
#   Qt DLLs and plugins (windeployqt), the Visual C++ runtime DLLs (app-local)
#   README.md, CHANGELOG.md, LICENSE, docs/CLI.md, docs/LUA.md, THIRD_PARTY_NOTICES.txt
# Tests, the test programs, the SLEIGH compiler and debug files are left out.

install(TARGETS mmod mmod_cli mmod_helper RUNTIME DESTINATION . COMPONENT mmod LIBRARY DESTINATION . COMPONENT mmod)
# The helper for 32-bit games (see cmake/x86.cmake), where MMOD looks for it: x86\MMOD-Helper32.dll.
install(FILES ${CMAKE_BINARY_DIR}/bin/x86/MMOD-Helper32.dll DESTINATION x86 COMPONENT mmod OPTIONAL)
# The practice program (Help > Open the practice program, and the Getting started guide).
install(TARGETS mmod_test_target RUNTIME DESTINATION . COMPONENT mmod)
# The standalone trainer program that File > Export trainer copies (built by tools/trainer).
install(PROGRAMS ${CMAKE_BINARY_DIR}/bin/MMOD-Trainer.exe DESTINATION . COMPONENT mmod OPTIONAL)

# C# source for Unity Mono games (built when the .NET SDK is there).
if(MMOD_HAVE_CSHARP)
    install(DIRECTORY ${CMAKE_BINARY_DIR}/bin/csharp/ DESTINATION csharp COMPONENT mmod
            PATTERN "*.pdb" EXCLUDE)
    # Tools > Dump game files.
    install(DIRECTORY ${CMAKE_BINARY_DIR}/bin/dump/ DESTINATION dump COMPONENT mmod
            PATTERN "*.pdb" EXCLUDE)
    install(FILES licenses/ILSpy-LICENSE.txt licenses/dotnet-runtime-LICENSE.txt licenses/AssetsTools.NET-LICENSE.txt
                  licenses/AssetRipper.TextureDecoder-LICENSE.txt licenses/UABEA-LICENSE.txt licenses/python-fsb5-LICENSE.txt
                  licenses/ZstdSharp-LICENSE.txt licenses/zstd-LICENSE.txt licenses/Godot-LICENSE.txt
                  licenses/Roslyn-LICENSE.txt licenses/Mono.Cecil-LICENSE.txt
            DESTINATION licenses COMPONENT mmod)
endif()

set(_lang ${CMAKE_BINARY_DIR}/bin/ghidra/x86)
install(CODE "
    file(GLOB _specs \"${_lang}/*.ldefs\" \"${_lang}/*.pspec\" \"${_lang}/*.cspec\")
    file(INSTALL \${_specs} \"${_lang}/x86-64.sla\" \"${_lang}/x86.sla\" DESTINATION \"\${CMAKE_INSTALL_PREFIX}/ghidra/x86\")
" COMPONENT mmod)

install(FILES README.md CHANGELOG.md LICENSE THIRD_PARTY_NOTICES.txt DESTINATION . COMPONENT mmod)
# Licence texts: Qt's (kept in the repository) and the fetched libraries' own.
install(FILES licenses/Qt-LGPL-3.0-only.txt licenses/Qt-GPL-3.0-only.txt licenses/Ghidra-NOTICE.txt DESTINATION licenses COMPONENT mmod)
set(_deps ${CMAKE_BINARY_DIR}/_deps)
install(FILES ${_deps}/ghidra_native-src/LICENSE DESTINATION licenses RENAME ghidra-native-LICENSE.txt COMPONENT mmod)
install(FILES ${_deps}/zlib-src/LICENSE DESTINATION licenses RENAME zlib-LICENSE.txt COMPONENT mmod)
install(FILES ${_deps}/zydis-src/LICENSE DESTINATION licenses RENAME Zydis-LICENSE.txt COMPONENT mmod)
install(FILES ${_deps}/zydis-src/dependencies/zycore/LICENSE DESTINATION licenses RENAME Zycore-LICENSE.txt COMPONENT mmod)
install(FILES ${_deps}/asmjit-src/LICENSE.md DESTINATION licenses RENAME AsmJit-LICENSE.md COMPONENT mmod)
install(FILES ${_deps}/asmtk-src/LICENSE.md DESTINATION licenses RENAME AsmTK-LICENSE.md COMPONENT mmod)
# Lua's licence is at the end of lua.h.
install(CODE "
    file(READ \"${_deps}/lua-src/src/lua.h\" _lua)
    string(FIND \"\${_lua}\" \"Copyright (C) 1994\" _at REVERSE)
    string(SUBSTRING \"\${_lua}\" \${_at} -1 _text)
    file(WRITE \"\${CMAKE_INSTALL_PREFIX}/licenses/Lua-LICENSE.txt\" \"\${_text}\")
" COMPONENT mmod)
install(FILES docs/CLI.md docs/LUA.md DESTINATION docs COMPONENT mmod)
install(FILES docs/images/mmod-logo.png DESTINATION docs/images COMPONENT mmod)

# Qt: windeployqt copies the DLLs and plugins MMOD.exe needs next to it.
get_target_property(_qmake Qt6::qmake IMPORTED_LOCATION)
get_filename_component(_qt_bin "${_qmake}" DIRECTORY)
find_program(MMOD_WINDEPLOYQT windeployqt HINTS "${_qt_bin}" REQUIRED)
install(CODE "
    execute_process(
        COMMAND \"${MMOD_WINDEPLOYQT}\" --no-translations --no-system-d3d-compiler --no-opengl-sw
                --no-compiler-runtime --verbose 0 \"\${CMAKE_INSTALL_PREFIX}/MMOD.exe\"
        RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR \"windeployqt failed (\${_result})\")
    endif()
" COMPONENT mmod)

# The Visual C++ runtime, next to the program (so nothing has to be installed first).
set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION .)
set(CMAKE_INSTALL_SYSTEM_RUNTIME_COMPONENT mmod)
set(CMAKE_INSTALL_UCRT_LIBRARIES OFF)
include(InstallRequiredSystemLibraries)

# Only MMOD's own files (the fetched libraries have install rules of their own).
set(CPACK_GENERATOR ZIP)
set(CPACK_COMPONENTS_ALL mmod)
set(CPACK_ARCHIVE_COMPONENT_INSTALL ON)
set(CPACK_ARCHIVE_MMOD_FILE_NAME "MMOD-${PROJECT_VERSION}-win64")
set(CPACK_PACKAGE_NAME MMOD)
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_FILE_NAME "MMOD-${PROJECT_VERSION}-win64")
set(CPACK_COMPONENT_INCLUDE_TOPLEVEL_DIRECTORY ON)
set(CPACK_OUTPUT_FILE_PREFIX ${CMAKE_BINARY_DIR}/package)
include(CPack)
