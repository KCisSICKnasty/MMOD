# The UI lives in a library so the GUI tests can create a real MainWindow.
qt_add_library(mmod_app STATIC
    address_list.cpp
    address_list.hpp
    agent_activity.cpp
    analysis.cpp
    program_file.cpp
    user_types.cpp
    crash_report.cpp
    crash_report.hpp
    analysis.hpp
    program_file.hpp
    user_types.hpp
    agent_activity.hpp
    ai/assistant.cpp
    ai/assistant.hpp
    ai/credentials.cpp
    ai/credentials.hpp
    ai/toolbox.cpp
    ai/file_tools.cpp
    ai/file_tools.hpp
    ai/toolbox.hpp
    ai/transport.cpp
    ai/transport.hpp
    assistant_panel.cpp
    assistant_panel.hpp
    csharp_source.cpp
    csharp_source.hpp
    csharp_edit.cpp
    csharp_edit.hpp
    dump_dialog.cpp
    dump_dialog.hpp
    game_dump.cpp
    game_dump.hpp
    mod_manager.cpp
    mod_manager.hpp
    mods_dialog.cpp
    mods_dialog.hpp
    put_back_dialog.cpp
    put_back_dialog.hpp
    format.hpp
    export_trainer.cpp
    export_trainer.hpp
    function_notes.cpp
    godot_panel.cpp
    godot_panel.hpp
    function_notes.hpp
    class_outlines.cpp
    csharp_names.cpp
    csharp_names.hpp
    getting_started.cpp
    getting_started.hpp
    game_clock.cpp
    game_clock.hpp
    theme.cpp
    theme.hpp
    main_window.cpp
    main_window.hpp
    decompile_panel.cpp
    decompile_panel.hpp
    dissect_panel.cpp
    scripts_panel.cpp
    scripts_panel.hpp
    dissect_panel.hpp
    mono_link.cpp
    mono_link.hpp
    target_text.cpp
    target_text.hpp
    memory_panel.cpp
    memory_panel.hpp
    hex_view.cpp
    hex_view.hpp
    lua_runtime.cpp
    lua_runtime.hpp
    access_watch_dialog.cpp
    access_watch_dialog.hpp
    inject_dll_dialog.cpp
    cheat_table.cpp
    cheat_table.hpp
    debugger_dialog.cpp
    debugger_dialog.hpp
    value_graph.cpp
    value_graph.hpp
    update_check.cpp
    update_check.hpp
    updater.cpp
    updater.hpp
    save_container.cpp
    save_container.hpp
    save_editor.cpp
    save_editor.hpp
    save_fields.cpp
    save_fields.hpp
    usmap_file.cpp
    usmap_file.hpp
    player_prefs.cpp
    player_prefs.hpp
    unity_scene_view.cpp
    unity_scene_view.hpp
    unreal_call_dialog.cpp
    unreal_call_dialog.hpp
    map_dialog.cpp
    cheat_library.cpp
    cheat_library.hpp
    map_dialog.hpp
    teleport_dialog.cpp
    teleport_dialog.hpp
    save_backups.cpp
    save_backups.hpp
    inject_dll_dialog.hpp
    pointer_scan_dialog.cpp
    pointer_scan_dialog.hpp
    project_file.cpp
    project_file.hpp
    service/server.cpp
    service/server.hpp
    service/session.cpp
    service/session.hpp
    scan_panel.cpp
    scan_panel.hpp
    unity_panel.cpp
    unity_panel.hpp
    unreal_panel.cpp
    unreal_panel.hpp
)
target_include_directories(mmod_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(mmod_app PUBLIC mmod::core mmod::scripting mmod::decompiler Qt6::Widgets Qt6::Concurrent Qt6::Network advapi32 dbghelp)
# zlib (fetched for the decompiler): RPG Maker MZ saves (save_container.cpp).
include(FetchContent)
FetchContent_GetProperties(zlib)
target_link_libraries(mmod_app PRIVATE zlibstatic)
target_include_directories(mmod_app PRIVATE ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})

qt_add_executable(mmod WIN32
    main.cpp
    mmod.rc  # the program icon
)
# The logo: the window icon and the About box (made by scripts/make_logo.py from the design).
qt_add_resources(mmod "branding"
    PREFIX "/"
    BASE resources
    FILES resources/mmod-icon.png resources/mmod-logo.png
)
set_target_properties(mmod PROPERTIES OUTPUT_NAME MMOD)
mmod_version_info(mmod "MMOD: game modding tool for single-player games")
target_link_libraries(mmod PRIVATE mmod_app)
# MMOD-Helper.dll is loaded into games from next to MMOD.exe.
add_dependencies(mmod mmod_helper)

# Copy the Qt DLLs next to MMOD.exe after each build so it runs straight from the build folder.
get_target_property(_qmake Qt6::qmake IMPORTED_LOCATION)
get_filename_component(_qt_bin "${_qmake}" DIRECTORY)
find_program(WINDEPLOYQT windeployqt HINTS "${_qt_bin}" REQUIRED)
add_custom_command(TARGET mmod POST_BUILD
    COMMAND "${WINDEPLOYQT}" --no-translations --no-system-d3d-compiler --no-opengl-sw
            --no-compiler-runtime --verbose 0 "$<TARGET_FILE:mmod>"
    COMMENT "Copying Qt runtime next to MMOD.exe"
)
