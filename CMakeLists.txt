cmake_minimum_required(VERSION 3.20)
project(yoshis_story_recomp)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED True)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
if(WIN32)
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT MSVC)
        message(FATAL_ERROR "Use x64 clang-cl with the Windows SDK. See docs/windows.md.")
    endif()
    find_package(SDL2 2.26 REQUIRED CONFIG)
    add_compile_definitions(NOMINMAX SDL_MAIN_HANDLED _CRT_SECURE_NO_WARNINGS)
else()
    find_package(SDL2 2.24 REQUIRED)  # Device paths and SDL_JoystickAttachVirtualEx
endif()

set(N64MR_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../N64ModernRuntime" CACHE PATH "N64ModernRuntime checkout")
if(NOT EXISTS "${N64MR_PATH}/librecomp/CMakeLists.txt")
    message(FATAL_ERROR "Set N64MR_PATH to the N64ModernRuntime checkout. See README.md.")
endif()
set(RT64_PATH  "${CMAKE_CURRENT_SOURCE_DIR}/rt64")

if(NOT WIN32)
    include(cmake/LinuxX11.cmake)
endif()

set(RT64_STATIC ON CACHE BOOL "" FORCE)
if(WIN32)
    # RT64 needs the native HWND for D3D12. SDL still owns the window and input.
    set(RT64_SDL_WINDOW_VULKAN OFF CACHE BOOL "" FORCE)
else()
    set(RT64_SDL_WINDOW_VULKAN ON CACHE BOOL "" FORCE)
endif()
# Local RT64 fixes kept as patches (upstream RT64 lacks them), applied to the
# submodule at configure time unless already applied. See patches/rt64/.
file(GLOB RT64_PATCHES "${CMAKE_CURRENT_SOURCE_DIR}/patches/rt64/*.patch")
if(WIN32)
    list(APPEND RT64_PATCHES
        "${CMAKE_CURRENT_SOURCE_DIR}/patches/windows/rt64-dlls.patch"
        "${CMAKE_CURRENT_SOURCE_DIR}/patches/windows/rt64-sdl-target.patch")
endif()
list(SORT RT64_PATCHES)
# On a clean submodule every patch must apply, or configure fails. On a
# modified submodule, a patch that applies is applied; one that doesn't must
# reverse-apply to count as already applied. A reverse check can fail once a
# later patch edits nearby lines, so that case only warns.
# After changing a patch: git -C rt64 checkout -- . and re-run cmake.
find_package(Git REQUIRED)
if(NOT EXISTS "${RT64_PATH}/CMakeLists.txt")
    message(FATAL_ERROR "RT64 submodule is missing. Run: git submodule update --init --recursive")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" diff --quiet
    WORKING_DIRECTORY "${RT64_PATH}" RESULT_VARIABLE RT64_DIRTY)
if(RT64_DIRTY GREATER 1)
    message(FATAL_ERROR "git diff failed in ${RT64_PATH} (exit ${RT64_DIRTY})")
endif()
foreach(RT64_PATCH ${RT64_PATCHES})
    execute_process(COMMAND "${GIT_EXECUTABLE}" apply --ignore-space-change --check "${RT64_PATCH}"
        WORKING_DIRECTORY "${RT64_PATH}" RESULT_VARIABLE RT64_PATCH_APPLIES
        OUTPUT_QUIET ERROR_VARIABLE RT64_PATCH_ERR)
    if(RT64_PATCH_APPLIES EQUAL 0)
        execute_process(COMMAND "${GIT_EXECUTABLE}" apply --ignore-space-change "${RT64_PATCH}"
            WORKING_DIRECTORY "${RT64_PATH}" RESULT_VARIABLE RT64_PATCH_RESULT)
        if(NOT RT64_PATCH_RESULT EQUAL 0)
            message(FATAL_ERROR "Failed to apply ${RT64_PATCH} to ${RT64_PATH}")
        endif()
        message(STATUS "Applied RT64 patch ${RT64_PATCH}")
    elseif(RT64_DIRTY EQUAL 0)
        message(FATAL_ERROR "RT64 patch does not apply to a clean submodule: ${RT64_PATCH}\n"
            "Check the rt64 submodule is at the commit this repo pins "
            "(git submodule update --init --recursive).\n${RT64_PATCH_ERR}")
    else()
        execute_process(COMMAND "${GIT_EXECUTABLE}" apply --ignore-space-change -R --check "${RT64_PATCH}"
            WORKING_DIRECTORY "${RT64_PATH}" RESULT_VARIABLE RT64_PATCH_REVERSES OUTPUT_QUIET ERROR_QUIET)
        if(RT64_PATCH_REVERSES EQUAL 0)
            message(STATUS "RT64 patch already applied: ${RT64_PATCH}")
        else()
            message(WARNING "RT64 patch neither applies nor reverses cleanly; assuming it is "
                "applied with later edits on top: ${RT64_PATCH}\n"
                "If the build fails, reset with: git -C rt64 checkout -- . and re-run cmake.")
        endif()
    endif()
endforeach()

# Share the game-specific edge rule with RT64 and the standalone regression test.
configure_file(src/yoshi_texture_bounds.h "${CMAKE_BINARY_DIR}/src/yoshi_texture_bounds.h" COPYONLY)
add_subdirectory("${RT64_PATH}" rt64_build)

add_subdirectory("${N64MR_PATH}/ultramodern" ultramodern_build)
include(CTest)
add_subdirectory("${N64MR_PATH}/librecomp" librecomp_build)
include(cmake/RuntimePause.cmake)

# Compile the recompiled game functions (C99, one translation unit per file).
# N64Recomp emits funcs_N.c files; the count scales with recompiled-function
# count (sweep sized ~2700 size-0 symbols → 31 files). Glob picks them all up.
file(GLOB GAME_FUNC_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/recomp_funcs/funcs_*.c")
if(NOT GAME_FUNC_SOURCES)
    message(FATAL_ERROR "recomp_funcs/ has no generated code. Build N64Recomp "
        "standalone and run it first (see README: Regenerating the recompiled code).")
endif()
add_library(game_funcs STATIC ${GAME_FUNC_SOURCES})
target_include_directories(game_funcs PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/recomp_funcs"
    "${N64MR_PATH}/N64Recomp/include"
    "${N64MR_PATH}/librecomp/include/librecomp"
)
set_target_properties(game_funcs PROPERTIES INTERPROCEDURAL_OPTIMIZATION FALSE)
# -fno-strict-aliasing is REQUIRED: N64Recomp emits MEM_W/MEM_HU/MEM_B as
# `*(int32_t*)` / `*(uint16_t*)` / `*(int8_t*)` casts to the same underlying
# rdram bytes. GCC/Clang under strict aliasing treat those pointer types as
# non-aliasing and may elide a MEM_HU reload after a MEM_W store — silently
# propagating stale register values across the generated function body
# (e.g. a1=0x40B9 stored as word, then read back as halfword returning 0).
if(MSVC)
    target_compile_options(game_funcs PRIVATE
        $<IF:$<CONFIG:Debug>,/Od,/O2> /clang:-fno-strict-aliasing
        "/FI${CMAKE_CURRENT_SOURCE_DIR}/src/ignored_funcs.h")
else()
    target_compile_options(game_funcs PRIVATE
        $<IF:$<CONFIG:Debug>,-O0,-O2> -fno-strict-aliasing
        -Wno-unused-variable -Wno-unused-but-set-variable
        -include "${CMAKE_CURRENT_SOURCE_DIR}/src/ignored_funcs.h")
endif()

# Main executable
add_executable(yoshis_story_recomp
    "${CMAKE_CURRENT_SOURCE_DIR}/src/controller_devices.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp"
    # Shared settings, window icon and in-game settings menu.
    "${CMAKE_CURRENT_SOURCE_DIR}/src/launcher.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/rom_file.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/rom_setup.cpp"
)
# librecomp already defines RSPRecomp. Generate the audio code at build time
# so separate build trees don't share ROM-derived files or stale output.
set(YOSHI_ROM "${CMAKE_CURRENT_SOURCE_DIR}/data/yoshis_story.z64" CACHE FILEPATH "User-supplied US ROM")
if(NOT EXISTS "${YOSHI_ROM}")
    message(FATAL_ERROR "Copy your US ROM to data/yoshis_story.z64 or set -DYOSHI_ROM=...")
endif()
set(ASP_MAIN_CPP "${CMAKE_CURRENT_BINARY_DIR}/rsp/aspMain.cpp")
add_custom_command(OUTPUT "${ASP_MAIN_CPP}"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/rsp/aspMain.toml"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_aspmain.py"
        --rom "${YOSHI_ROM}" --rsprecomp "$<TARGET_FILE:RSPRecomp>"
        --output-dir "${CMAKE_CURRENT_BINARY_DIR}/rsp"
    DEPENDS RSPRecomp "${YOSHI_ROM}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_aspmain.py"
    VERBATIM)
target_sources(yoshis_story_recomp PRIVATE "${ASP_MAIN_CPP}")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|i.86")
    if(MSVC)
        set_source_files_properties("${ASP_MAIN_CPP}" PROPERTIES COMPILE_OPTIONS "/clang:-msse4.1")
    else()
        set_source_files_properties("${ASP_MAIN_CPP}" PROPERTIES COMPILE_OPTIONS "-msse4.1")
    endif()
endif()

target_compile_definitions(yoshis_story_recomp PRIVATE YOSHI_HAVE_ASPMAIN)
target_include_directories(yoshis_story_recomp PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/recomp_funcs"
    "${N64MR_PATH}/N64Recomp/include"
    "${N64MR_PATH}/librecomp/include"
    "${N64MR_PATH}/ultramodern/include"
    "${N64MR_PATH}/thirdparty"
    # RT64 public headers
    "${RT64_PATH}/src"
    "${RT64_PATH}/src/contrib"
    "${RT64_PATH}/src/contrib/plume"
    "${RT64_PATH}/src/contrib/imgui"
    "${RT64_PATH}/src/contrib/hlslpp/include"
)
# RT64 requires C++17 but our project uses C++20 — that's fine.
# Definitions that RT64's CMake sets globally must also apply to our code
# since we include RT64's headers directly.
target_compile_definitions(yoshis_story_recomp PRIVATE
    # RT64 uses HLSL_CPU to enable CPU-side HLSL type definitions (interop namespace etc.)
    HLSL_CPU
    # RT64 uses FFX_GCC for the AMD FidelityFX math headers
    FFX_GCC
    # RT64 disables the Vulkan prototypes (loaded dynamically via volk)
    IMGUI_IMPL_VULKAN_NO_PROTOTYPES
)
target_link_libraries(yoshis_story_recomp PRIVATE
    game_funcs
    nfd
    librecomp
    ultramodern
    rt64
    SDL2::SDL2
    Threads::Threads
)
if(WIN32)
    include(cmake/Windows.cmake)
else()
    target_sources(yoshis_story_recomp PRIVATE src/overlay.cpp)
    target_compile_definitions(yoshis_story_recomp PRIVATE PLUME_SDL_VULKAN_ENABLED RT64_SDL_WINDOW_VULKAN)
    target_compile_options(yoshis_story_recomp PRIVATE -O2)
    # Export symbols (-rdynamic) so backtrace_symbols() can name recompiled
    # game functions in crash and Fault_HungUp reports.
    set_target_properties(yoshis_story_recomp PROPERTIES ENABLE_EXPORTS ON)
    # RT64 dlopen()s the Vulkan loader at runtime (volk) instead of linking it,
    # so put the loader's directory in the executable's RUNPATH: the game then
    # starts outside nix-shell too (desktop entry, file manager). GPU drivers are
    # still found through /run/opengl-driver as usual on NixOS.
    find_library(YOSHI_VULKAN_LOADER NAMES vulkan libvulkan.so.1)
    if(YOSHI_VULKAN_LOADER)
        get_filename_component(YOSHI_VULKAN_LOADER_DIR "${YOSHI_VULKAN_LOADER}" REALPATH)
        get_filename_component(YOSHI_VULKAN_LOADER_DIR "${YOSHI_VULKAN_LOADER_DIR}" DIRECTORY)
        set_property(TARGET yoshis_story_recomp APPEND PROPERTY BUILD_RPATH "${YOSHI_VULKAN_LOADER_DIR}")
    endif()
endif()

if(BUILD_TESTING)
    add_executable(rom_file_test tests/rom_file_test.cpp src/rom_file.cpp)
    target_include_directories(rom_file_test PRIVATE src)
    add_test(NAME rom_file COMMAND rom_file_test)

    add_executable(texture_bounds_test tests/texture_bounds_test.cpp)
    target_include_directories(texture_bounds_test PRIVATE src)
    add_test(NAME texture_bounds COMMAND texture_bounds_test)

    add_executable(settings_shortcut_test tests/settings_shortcut_test.cpp)
    target_include_directories(settings_shortcut_test PRIVATE src)
    add_test(NAME settings_shortcut COMMAND settings_shortcut_test)

    add_executable(input_bindings_test tests/input_bindings_test.cpp)
    target_include_directories(input_bindings_test PRIVATE src)
    add_test(NAME input_bindings COMMAND input_bindings_test)

    add_executable(controller_devices_test tests/controller_devices_test.cpp src/controller_devices.cpp)
    target_compile_definitions(controller_devices_test PRIVATE SDL_MAIN_HANDLED)
    target_include_directories(controller_devices_test PRIVATE src)
    target_link_libraries(controller_devices_test PRIVATE SDL2::SDL2)
    if(WIN32)
        add_dependencies(controller_devices_test yoshi_windows_dlls)
    endif()
    add_test(NAME controller_devices COMMAND controller_devices_test)
    if(WIN32)
        # Virtual-pad tests must not open the player's connected controllers.
        set_property(TEST controller_devices settings_window settings_window_remap
            APPEND PROPERTY ENVIRONMENT SDL_JOYSTICK_HIDAPI=0 SDL_JOYSTICK_RAWINPUT=0
                SDL_XINPUT_ENABLED=0 SDL_DIRECTINPUT_ENABLED=0 SDL_JOYSTICK_WGI=0)
    endif()
endif()
