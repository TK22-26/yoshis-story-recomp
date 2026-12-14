# Only packaging needs the redistributable DLLs. A normal development
# build can use the installed Visual C++ runtime.
find_path(YOSHI_VC_RUNTIME_DIR msvcp140.dll
    HINTS "$ENV{VCToolsRedistDir}/x64/Microsoft.VC143.CRT" NO_DEFAULT_PATH)
if(NOT YOSHI_VC_RUNTIME_DIR)
    message(FATAL_ERROR "Use a VS x64 developer shell or set YOSHI_VC_RUNTIME_DIR to the x64 Microsoft.VC143.CRT folder.")
endif()
set(YOSHI_VC_RUNTIME_FILES concrt140.dll msvcp140.dll msvcp140_1.dll msvcp140_2.dll
    msvcp140_atomic_wait.dll msvcp140_codecvt_ids.dll vccorlib140.dll
    vcruntime140.dll vcruntime140_1.dll vcruntime140_threads.dll)
set(YOSHI_VC_RUNTIME_PATHS)
foreach(_dll IN LISTS YOSHI_VC_RUNTIME_FILES)
    if(NOT EXISTS "${YOSHI_VC_RUNTIME_DIR}/${_dll}")
        message(FATAL_ERROR "Missing redistributable library: ${YOSHI_VC_RUNTIME_DIR}/${_dll}")
    endif()
    list(APPEND YOSHI_VC_RUNTIME_PATHS "${YOSHI_VC_RUNTIME_DIR}/${_dll}")
endforeach()

install(TARGETS yoshis_story_recomp RUNTIME DESTINATION . COMPONENT Runtime)
install(FILES ${windows_dlls} ${YOSHI_VC_RUNTIME_PATHS} DESTINATION . COMPONENT Runtime)
# Never install anything from the user's data directory.
install(DIRECTORY DESTINATION data COMPONENT Runtime)
install(FILES README.md LICENSE THIRD_PARTY_NOTICES.md DESTINATION . COMPONENT Runtime)
install(FILES docs/windows.md DESTINATION docs COMPONENT Runtime)
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/WindowsNotices.txt" notices)
install(FILES ${notices} DESTINATION licenses COMPONENT Runtime)
set(CPACK_GENERATOR ZIP)
set(CPACK_ARCHIVE_COMPONENT_INSTALL ON)
set(CPACK_COMPONENTS_ALL Runtime)
set(CPACK_COMPONENTS_GROUPING ALL_COMPONENTS_IN_ONE)
set(CPACK_PACKAGE_FILE_NAME "yoshis-story-recomp-windows-x64")
include(CPack)
