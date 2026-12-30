cmake_minimum_required(VERSION 3.21)
file(STRINGS src/common/version.h LUDOLENS_VERSION REGEX "define LUDOLENS_VERSION ")
string(REGEX REPLACE ".*\"(.*)\".*" "\\1" LUDOLENS_VERSION "${LUDOLENS_VERSION}")
if(NOT LUDOLENS_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
  message(FATAL_ERROR "The version in src/common/version.h has to be three numbers, such as 0.1.0")
endif()
project(LudoLens VERSION ${LUDOLENS_VERSION} LANGUAGES C CXX RC)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/common/version.h)
set_source_files_properties(src/common/version.rc PROPERTIES COMPILE_DEFINITIONS
  "LUDOLENS_MAJOR=${PROJECT_VERSION_MAJOR};LUDOLENS_MINOR=${PROJECT_VERSION_MINOR};LUDOLENS_PATCH=${PROJECT_VERSION_PATCH}")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static CRT: the agent must load into games that ship without our redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/W4> $<$<COMPILE_LANGUAGE:CXX>:/utf-8> $<$<COMPILE_LANGUAGE:CXX>:/MP>)
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(ARCH x64)
else()
  set(ARCH x86)
endif()

# Everything the user runs ends up in one folder, whichever architecture built it.
set(LUDOLENS_BIN ${CMAKE_SOURCE_DIR}/bin CACHE PATH "Folder for the finished programs")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY $<1:${LUDOLENS_BIN}>)

set(IMGUI ${CMAKE_SOURCE_DIR}/third_party/imgui)
if(NOT EXISTS ${IMGUI}/imgui.h)
  message(FATAL_ERROR "Dear ImGui is missing from third_party/imgui; see docs/development.md")
endif()
add_library(imgui STATIC
  ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
  ${IMGUI}/misc/cpp/imgui_stdlib.cpp
  ${IMGUI}/backends/imgui_impl_win32.cpp ${IMGUI}/backends/imgui_impl_dx11.cpp)
target_include_directories(imgui SYSTEM PUBLIC ${IMGUI})
target_link_libraries(imgui PUBLIC d3d11 dxgi d3dcompiler dwmapi)

set(GUM ${CMAKE_SOURCE_DIR}/third_party/gum/${ARCH})
if(NOT EXISTS ${GUM}/frida-gum.lib)
  message(FATAL_ERROR "The Frida Gum devkit is missing from third_party/gum/${ARCH}; see docs/development.md")
endif()
add_library(hook STATIC src/hook/hook.cpp src/hook/hub.cpp)
target_include_directories(hook PUBLIC src)
target_include_directories(hook SYSTEM PRIVATE ${GUM})
target_link_directories(hook PUBLIC ${GUM})  # the header names the libraries itself

set(LUA ${CMAKE_SOURCE_DIR}/third_party/lua/src)
if(NOT EXISTS ${LUA}/lua.h)
  message(FATAL_ERROR "Lua is missing from third_party/lua; see docs/development.md")
endif()
file(GLOB LUA_SOURCES ${LUA}/*.c)
list(REMOVE_ITEM LUA_SOURCES ${LUA}/lua.c ${LUA}/luac.c)
# As C++, so that errors are exceptions and pass through our code safely.
set_source_files_properties(${LUA_SOURCES} PROPERTIES LANGUAGE CXX)
set_source_files_properties(${LUA}/liolib.c PROPERTIES COMPILE_OPTIONS "/FI${CMAKE_SOURCE_DIR}/src/script/lua_files.h")
add_library(lua STATIC ${LUA_SOURCES} src/script/lua_files.cpp)
target_include_directories(lua SYSTEM PUBLIC ${LUA})
target_compile_definitions(lua PUBLIC LUA_COMPAT_5_2 PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(lua PRIVATE /W0)

# The half of the script interface that is written in Lua is built into the agent.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/script/prelude.lua)
file(READ src/script/prelude.lua LUDOLENS_LUA_PRELUDE)
configure_file(src/script/prelude.h.in generated/script/prelude.h @ONLY)
add_library(script STATIC
  src/script/host.cpp src/script/folders.cpp src/script/lua_imgui.cpp src/script/lua_memory.cpp src/script/lua_script.cpp src/script/mod_data.cpp src/script/mods.cpp src/script/script.cpp src/common/saves.cpp)
target_include_directories(script PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(script PUBLIC hook PRIVATE lua imgui)

add_library(runtime STATIC
  src/runtime/condition.cpp src/runtime/il2cpp_runtime.cpp src/runtime/managed_runtime.cpp src/runtime/mono_runtime.cpp src/runtime/monitor.cpp
  src/runtime/mono/detour_image.cpp src/runtime/unreal/layout.cpp src/runtime/unreal/relay.cpp src/runtime/unreal_runtime.cpp)
target_include_directories(runtime PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(runtime PUBLIC hook PRIVATE version)

add_library(agent SHARED
  src/agent/ai_chat.cpp src/agent/ai_claude.cpp src/agent/ai_codex.cpp src/agent/ai_link.cpp src/agent/ai_programs.cpp src/agent/ai_tools.cpp src/agent/asset_view.cpp src/agent/assets.cpp src/agent/borderless.cpp src/agent/chat_history.cpp src/agent/chat_view.cpp src/agent/click_hint.cpp src/agent/code_complete.cpp src/agent/code_hints.cpp src/agent/code_text.cpp src/agent/console_input.cpp src/agent/console_output.cpp src/agent/console_view.cpp src/agent/lua_docs.cpp src/agent/dllmain.cpp src/agent/early.cpp src/agent/editor_view.cpp src/agent/favorites.cpp src/agent/game_asset_view.cpp src/agent/game_assets.cpp src/agent/game_pause.cpp src/agent/game_volume.cpp src/agent/gamepad.cpp src/agent/log_file.cpp src/agent/saves_view.cpp src/agent/log_view.cpp src/agent/mod_view.cpp
  src/agent/main_thread.cpp src/agent/mouse.cpp src/agent/object_picker.cpp src/agent/pick.cpp src/agent/pins.cpp src/agent/pin_view.cpp src/agent/scene.cpp src/agent/actor_tree.cpp src/agent/actor_frame.cpp src/agent/script_view.cpp src/agent/sounds.cpp
  src/agent/selftest.cpp src/agent/ui.cpp src/agent/watch_memory.cpp src/common/version.rc)
target_include_directories(agent PRIVATE src)
target_link_libraries(agent PRIVATE imgui script runtime dcomp windowscodecs)
set_target_properties(agent PROPERTIES OUTPUT_NAME "ludolens-agent-${ARCH}")
# The scripts that come with it.
add_custom_target(scripts ALL COMMAND ${CMAKE_COMMAND} -DFROM=${CMAKE_SOURCE_DIR}/examples/scripts -DTO=$<TARGET_FILE_DIR:agent>/scripts -P ${CMAKE_SOURCE_DIR}/tools/install_scripts.cmake
  COMMAND ${CMAKE_COMMAND} -DFROM=${CMAKE_SOURCE_DIR}/examples/mods -DTO=$<TARGET_FILE_DIR:agent>/mods -P ${CMAKE_SOURCE_DIR}/tools/install_scripts.cmake
  COMMAND ${CMAKE_COMMAND} -DFROM=${CMAKE_SOURCE_DIR}/languages -DTO=$<TARGET_FILE_DIR:agent>/languages -P ${CMAKE_SOURCE_DIR}/tools/install_scripts.cmake
  COMMAND ${CMAKE_COMMAND} -DFROM=${CMAKE_SOURCE_DIR}/ai -DTO=$<TARGET_FILE_DIR:agent>/ai -P ${CMAKE_SOURCE_DIR}/tools/install_scripts.cmake
  COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:agent>/docs
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/docs/scripting.md ${CMAKE_SOURCE_DIR}/docs/scripting.zh-CN.md $<TARGET_FILE_DIR:agent>/docs
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/LICENSE ${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.txt $<TARGET_FILE_DIR:agent>)

set(UFBX ${CMAKE_SOURCE_DIR}/third_party/ufbx)
if(NOT EXISTS ${UFBX}/ufbx.h)
  message(FATAL_ERROR "ufbx is missing from third_party/ufbx; see docs/development.md")
endif()
add_library(fbx STATIC src/injector/fbx.cpp src/injector/pictures.cpp src/injector/zip.cpp ${UFBX}/ufbx.c)
set_source_files_properties(${UFBX}/ufbx.c PROPERTIES COMPILE_OPTIONS "/W0")
target_include_directories(fbx PUBLIC src)
target_include_directories(fbx SYSTEM PRIVATE ${UFBX})
target_link_libraries(fbx PUBLIC windowscodecs ole32)

add_executable(injector src/injector/main.cpp src/common/version.rc)
target_include_directories(injector PRIVATE src)
target_link_libraries(injector PRIVATE comdlg32 fbx)
set_target_properties(injector PROPERTIES OUTPUT_NAME "ludolens-inject-${ARCH}")

# A 64-bit launcher can inspect both kinds of games; it runs the injector that matches the target.
if(ARCH STREQUAL x64)
  add_executable(launcher WIN32 src/launcher/main.cpp src/launcher/games.cpp src/launcher/icons.cpp src/launcher/processes.cpp src/launcher/start.cpp src/launcher/launcher.rc src/common/version.rc)
  target_include_directories(launcher PRIVATE src)
  target_link_libraries(launcher PRIVATE imgui)
  set_target_properties(launcher PROPERTIES OUTPUT_NAME "LudoLens")
  # Started by the user's AI program; finds games of both kinds.
  add_executable(mcp src/mcp/main.cpp src/mcp/capture.cpp src/common/version.rc)
  target_include_directories(mcp PRIVATE src)
  set_target_properties(mcp PROPERTIES OUTPUT_NAME "ludolens-mcp")
endif()

option(LUDOLENS_TESTS "Build the tests" OFF)
if(LUDOLENS_TESTS)
  add_executable(hook_test tests/hook_test.cpp)
  target_link_libraries(hook_test PRIVATE hook)
  add_executable(script_test tests/script_test.cpp src/agent/ai_chat.cpp src/agent/ai_claude.cpp src/agent/ai_codex.cpp src/agent/ai_link.cpp src/agent/ai_programs.cpp src/agent/ai_tools.cpp src/agent/assets.cpp src/agent/chat_history.cpp src/agent/game_assets.cpp src/agent/gamepad.cpp src/agent/main_thread.cpp src/agent/mouse.cpp src/agent/pick.cpp src/agent/sounds.cpp)
  target_link_libraries(script_test PRIVATE imgui script windowscodecs fbx)
  target_compile_definitions(script_test PRIVATE LIBRARY="${CMAKE_SOURCE_DIR}/examples/scripts" MODS="${CMAKE_SOURCE_DIR}/examples/mods" PROMPTS="${CMAKE_SOURCE_DIR}/ai")
  # Loads the Mono of an installed Unity editor; see docs/development.md. The C# compiler comes with Windows.
  set(CSC $ENV{WINDIR}/Microsoft.NET/Framework/v4.0.30319/csc.exe CACHE FILEPATH "C# compiler")
  add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/generated/UnityEngine.MonoTest.dll
    COMMAND ${CSC} /nologo /optimize /nowarn:0649,0169,0414,1668 /target:library /out:${CMAKE_BINARY_DIR}/generated/UnityEngine.MonoTest.dll "$<SHELL_PATH:${CMAKE_SOURCE_DIR}/tests/mono/TestGame.cs>"
    DEPENDS tests/mono/TestGame.cs VERBATIM)
  add_executable(mono_test tests/mono_test.cpp src/agent/pins.cpp ${CMAKE_BINARY_DIR}/generated/UnityEngine.MonoTest.dll)
  target_link_libraries(mono_test PRIVATE runtime)
  target_compile_definitions(mono_test PRIVATE TEST_GAME="${CMAKE_BINARY_DIR}/generated/UnityEngine.MonoTest.dll")
  add_executable(editor_test tests/editor_test.cpp src/agent/assets.cpp src/agent/code_complete.cpp src/agent/code_hints.cpp src/agent/code_text.cpp src/agent/console_input.cpp src/agent/console_output.cpp src/agent/lua_docs.cpp src/agent/editor_view.cpp src/agent/favorites.cpp src/agent/log_file.cpp src/agent/watch_memory.cpp
    src/agent/pins.cpp src/runtime/condition.cpp src/script/folders.cpp)
  target_include_directories(editor_test PRIVATE src)
  target_link_libraries(editor_test PRIVATE imgui windowscodecs fbx)
endif()
