# MMOD-CSharp.exe (C# source for Unity Mono games, see Program.cs) and, for the tests, a sample
# "game" assembly. Both need the .NET SDK; without it MMOD builds as usual and C# source isn't
# available (MMOD says so). The helper is published framework-dependent: it runs on the installed
# .NET runtime (8 or newer).
find_program(MMOD_DOTNET dotnet)
if(NOT MMOD_DOTNET)
    message(STATUS "The .NET SDK wasn't found: MMOD-CSharp (C# source for Unity Mono games) won't be built.")
    return()
endif()

set(_out ${CMAKE_BINARY_DIR}/bin/csharp)
set(_obj ${CMAKE_BINARY_DIR}/dotnet)
add_custom_command(
    OUTPUT ${_out}/MMOD-CSharp.exe
    COMMAND ${MMOD_DOTNET} publish ${CMAKE_CURRENT_SOURCE_DIR}/MMOD.CSharp.csproj -c Release -o ${_out} --nologo -v q
            -p:BaseIntermediateOutputPath=${_obj}/csharp/obj/ -p:OutputPath=${_obj}/csharp/bin/
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Program.cs ${CMAKE_CURRENT_SOURCE_DIR}/Edit.cs ${CMAKE_CURRENT_SOURCE_DIR}/Publicize.cs
            ${CMAKE_CURRENT_SOURCE_DIR}/BaseCalls.cs
            ${CMAKE_CURRENT_SOURCE_DIR}/MMOD.CSharp.csproj
    COMMENT "Building MMOD-CSharp (.NET)"
    VERBATIM
)
add_custom_target(mmod_csharp ALL DEPENDS ${_out}/MMOD-CSharp.exe)

# MMOD-Dump.exe (Tools > Dump game files, see tools/dump/Program.cs), in its own folder.
set(_dump ${PROJECT_SOURCE_DIR}/tools/dump)
file(GLOB _dump_sources CONFIGURE_DEPENDS ${_dump}/*.cs)
add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/bin/dump/MMOD-Dump.exe
    COMMAND ${MMOD_DOTNET} publish ${_dump}/MMOD.Dump.csproj -c Release -o ${CMAKE_BINARY_DIR}/bin/dump --nologo -v q
            -p:BaseIntermediateOutputPath=${_obj}/dump/obj/ -p:OutputPath=${_obj}/dump/bin/
    DEPENDS ${_dump_sources} ${_dump}/MMOD.Dump.csproj ${_dump}/classdata.tpk ${_dump}/fsb-vorbis-setup.bin
    COMMENT "Building MMOD-Dump (.NET)"
    VERBATIM
)
add_custom_target(mmod_dump ALL DEPENDS ${CMAKE_BINARY_DIR}/bin/dump/MMOD-Dump.exe)

# For the tests: a fake Unity game's asset files (a texture, text, a mesh and a sound), and a fake
# Godot game's pack (a compiled script, textures, text, sounds and a model; in pack formats 3, 2 and 4).
set(_dump_sample ${PROJECT_SOURCE_DIR}/tools/dump_sample)
add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/bin/fake_unity/Fake_Data/sharedassets0.assets ${CMAKE_BINARY_DIR}/bin/fake_godot/Fake.pck
           ${CMAKE_BINARY_DIR}/bin/fake_godot/Fake.v2.pck ${CMAKE_BINARY_DIR}/bin/fake_godot/Fake.v4.pck
           ${CMAKE_BINARY_DIR}/bin/fake_godot/Fake.v1.pck
           ${CMAKE_BINARY_DIR}/bin/fake_unreal/Fake/Content/Paks/pakchunk0-Windows.pak
    COMMAND ${MMOD_DOTNET} build ${_dump_sample}/MMOD.DumpSample.csproj -c Release -o ${_obj}/dump_sample/out --nologo -v q
            -p:BaseIntermediateOutputPath=${_obj}/dump_sample/obj/
    COMMAND ${_obj}/dump_sample/out/MMOD-DumpSample.exe ${_dump}/classdata.tpk ${CMAKE_BINARY_DIR}/bin/fake_unity
            ${CMAKE_BINARY_DIR}/bin/fake_godot/Fake.pck ${CMAKE_BINARY_DIR}/bin/fake_unreal
    DEPENDS ${_dump_sample}/Program.cs ${_dump_sample}/GodotSample.cs ${_dump_sample}/UnrealSample.cs ${_dump_sample}/MMOD.DumpSample.csproj ${_dump}/classdata.tpk
    COMMENT "Making the fake Unity, Godot and Unreal games' files (.NET)"
    VERBATIM
)
add_custom_target(mmod_dump_sample ALL DEPENDS ${CMAKE_BINARY_DIR}/bin/fake_unity/Fake_Data/sharedassets0.assets)

set(_sample ${PROJECT_SOURCE_DIR}/tools/csharp_sample)
add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/bin/fake_mono/Assembly-CSharp.dll
    COMMAND ${MMOD_DOTNET} build ${_sample}/Assembly-CSharp.csproj -c Release -o ${_obj}/sample/out --nologo -v q
            -p:BaseIntermediateOutputPath=${_obj}/sample/obj/
    COMMAND ${CMAKE_COMMAND} -E copy ${_obj}/sample/out/Assembly-CSharp.dll ${CMAKE_BINARY_DIR}/bin/fake_mono/Assembly-CSharp.dll
    DEPENDS ${_sample}/Game.cs ${_sample}/Assembly-CSharp.csproj
    COMMENT "Building the sample game assembly (.NET)"
    VERBATIM
)
add_custom_target(mmod_csharp_sample ALL DEPENDS ${CMAKE_BINARY_DIR}/bin/fake_mono/Assembly-CSharp.dll)

# For the tests: stand-ins for BepInEx 5 and HarmonyX (only the names MMOD's plugins use), so
# Save as mod can be checked without them. bin/bepinex_stub/core, laid out like BepInEx\core.
set(_stub ${PROJECT_SOURCE_DIR}/tools/bepinex_stub)
set(_stubs ${CMAKE_BINARY_DIR}/bin/bepinex_stub/core)
add_custom_command(
    OUTPUT ${_stubs}/BepInEx.dll ${_stubs}/0Harmony.dll
    COMMAND ${MMOD_DOTNET} build ${_stub}/BepInEx/BepInEx.csproj -c Release -o ${_obj}/stub/bepinex --nologo -v q
            -p:BaseIntermediateOutputPath=${_obj}/stub/bepinex-obj/
    COMMAND ${MMOD_DOTNET} build ${_stub}/Harmony/Harmony.csproj -c Release -o ${_obj}/stub/harmony --nologo -v q
            -p:BaseIntermediateOutputPath=${_obj}/stub/harmony-obj/
    COMMAND ${CMAKE_COMMAND} -E copy ${_obj}/stub/bepinex/BepInEx.dll ${_stubs}/BepInEx.dll
    COMMAND ${CMAKE_COMMAND} -E copy ${_obj}/stub/harmony/0Harmony.dll ${_stubs}/0Harmony.dll
    DEPENDS ${_stub}/BepInEx/BepInEx.cs ${_stub}/BepInEx/BepInEx.csproj ${_stub}/Harmony/Harmony.cs ${_stub}/Harmony/Harmony.csproj
    COMMENT "Building BepInEx and Harmony stand-ins for the tests (.NET)"
    VERBATIM
)
add_custom_target(mmod_bepinex_stub ALL DEPENDS ${_stubs}/BepInEx.dll ${_stubs}/0Harmony.dll)
set(MMOD_HAVE_CSHARP ON PARENT_SCOPE)
