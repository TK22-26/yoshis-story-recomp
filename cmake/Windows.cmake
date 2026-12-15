# Windows x64 host. Linux keeps its SDL Vulkan inspector and menu.
yoshi_patch_runtime(librecomp windows 0001-windows-rdram.patch recomp.cpp)
target_sources(librecomp PRIVATE src/windows/windows_memory.cpp)
target_include_directories(librecomp PRIVATE src/windows)
target_compile_definitions(librecomp PRIVATE YOSHI_WINDOWS_RDRAM)
target_link_libraries(librecomp PRIVATE synchronization onecore)

enable_language(RC)
set(YOSHI_ICON "${CMAKE_CURRENT_BINARY_DIR}/generated/yoshi.ico")
add_custom_command(OUTPUT "${YOSHI_ICON}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/make_windows_icon.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/icon.png" "${YOSHI_ICON}"
    DEPENDS tools/make_windows_icon.py assets/icon.png VERBATIM)
configure_file(src/windows/icon.rc.in generated/app_resources.rc @ONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/generated/app_resources.rc"
    PROPERTIES OBJECT_DEPENDS "${YOSHI_ICON}")

# Embed a fixed allowlist of approved UI artwork; no game assets are read here.
set(UI_IMAGES_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/ui_images_data.h")
add_custom_command(OUTPUT "${UI_IMAGES_HEADER}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_ui_images.py"
        --output "${UI_IMAGES_HEADER}"
    DEPENDS tools/embed_ui_images.py assets/icon.png assets/github-mark-white.svg
        assets/controller-xbox.svg assets/controller-playstation.svg
    VERBATIM)
set(windows_ui
    src/windows/platform.cpp
    src/windows/ui_style.cpp
    src/windows/settings_widgets.cpp
    src/windows/ui_images.cpp
    "${UI_IMAGES_HEADER}")
target_sources(yoshis_story_recomp PRIVATE ${windows_ui} src/windows/overlay.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/generated/app_resources.rc" "${YOSHI_ICON}")
target_include_directories(yoshis_story_recomp PRIVATE src src/windows
    "${CMAKE_CURRENT_BINARY_DIR}/generated" "${RT64_PATH}/src/contrib/dxc/inc")
set_target_properties(yoshis_story_recomp PROPERTIES WIN32_EXECUTABLE TRUE)
target_compile_options(yoshis_story_recomp PRIVATE /Zi $<$<NOT:$<CONFIG:Debug>>:/O2>)
target_link_options(yoshis_story_recomp PRIVATE /ENTRY:mainCRTStartup /DEBUG /OPT:REF /OPT:ICF)
target_link_libraries(yoshis_story_recomp PRIVATE dwmapi ole32 shell32 uuid)

add_custom_target(yoshi_build_identity
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/write_build_identity.py"
        --output "${CMAKE_CURRENT_BINARY_DIR}/generated/build_identity.h"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/generated/build_identity.h"
    VERBATIM)
add_dependencies(yoshis_story_recomp yoshi_build_identity)

# Both the game and the headless UI test load these DLLs.
set(windows_dlls
    "$<TARGET_FILE:SDL2::SDL2>"
    "${RT64_PATH}/src/contrib/dxc/bin/x64/dxcompiler.dll"
    "${RT64_PATH}/src/contrib/dxc/bin/x64/dxil.dll")
add_custom_target(yoshi_windows_dlls
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${windows_dlls}
        "$<TARGET_FILE_DIR:yoshis_story_recomp>"
    VERBATIM)
add_dependencies(yoshis_story_recomp yoshi_windows_dlls)

if(BUILD_TESTING)
    add_executable(settings_window_test tests/settings_window_test.cpp src/launcher.cpp
        src/controller_devices.cpp src/game_pause.cpp ${windows_ui}
        "${RT64_PATH}/src/contrib/imgui/backends/imgui_impl_sdlrenderer2.cpp")
    target_include_directories(settings_window_test PRIVATE
        $<TARGET_PROPERTY:yoshis_story_recomp,INCLUDE_DIRECTORIES>)
    target_compile_definitions(settings_window_test PRIVATE HLSL_CPU FFX_GCC IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
    target_link_libraries(settings_window_test PRIVATE rt64 SDL2::SDL2 Threads::Threads dwmapi ole32 shell32 uuid)
    add_dependencies(settings_window_test yoshi_windows_dlls)
    add_test(NAME settings_window COMMAND settings_window_test)
    add_test(NAME settings_window_reverse_ab COMMAND settings_window_test --reverse-ab)
    add_executable(windows_memory_test tests/windows_memory_test.cpp src/windows/windows_memory.cpp)
    target_include_directories(windows_memory_test PRIVATE src/windows)
    target_link_libraries(windows_memory_test PRIVATE onecore)
    add_test(NAME windows_rdram_alias COMMAND windows_memory_test)
    add_test(NAME windows_package COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/windows_package_test.py")
endif()

option(YOSHI_WINDOWS_PACKAGE "Build a portable Windows ZIP with CPack" OFF)
if(YOSHI_WINDOWS_PACKAGE)
    include("${CMAKE_CURRENT_LIST_DIR}/WindowsPackage.cmake")
endif()
