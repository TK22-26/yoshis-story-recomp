# Build the patched translation units privately. N64ModernRuntime is often a
# shared sibling checkout, so don't make other projects depend on game_pause.h.
set(pause_patch "${CMAKE_CURRENT_SOURCE_DIR}/patches/runtime/0002-game-pause.patch")
set(pause_dir "${CMAKE_CURRENT_BINARY_DIR}/runtime_pause")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${pause_patch}")
get_target_property(runtime_dir ultramodern SOURCE_DIR)
set(pause_files events.cpp mesgqueue.cpp scheduling.cpp threads.cpp timer.cpp)
foreach(file IN LISTS pause_files)
    configure_file("${runtime_dir}/src/${file}" "${pause_dir}/stage/${file}" COPYONLY)
endforeach()

# Prevent git from discovering the parent repo and silently skipping paths
# when the build lives inside the checkout. Strip a/ultramodern/src/.
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${pause_dir}"
        "${GIT_EXECUTABLE}" apply -p3 --ignore-space-change "${pause_patch}"
    WORKING_DIRECTORY "${pause_dir}/stage"
    COMMAND_ERROR_IS_FATAL ANY)

get_target_property(runtime_sources ultramodern SOURCES)
foreach(file IN LISTS pause_files)
    # Only touch the compilation inputs if the patched contents changed.
    configure_file("${pause_dir}/stage/${file}" "${pause_dir}/${file}" COPYONLY)
    if(NOT "${runtime_dir}/src/${file}" IN_LIST runtime_sources)
        message(FATAL_ERROR "Missing ultramodern source ${file}. Check the pinned runtime revision.")
    endif()
    list(REMOVE_ITEM runtime_sources "${runtime_dir}/src/${file}")
    list(APPEND runtime_sources "${pause_dir}/${file}")
endforeach()
set_property(TARGET ultramodern PROPERTY SOURCES "${runtime_sources}")
target_include_directories(ultramodern PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_sources(ultramodern PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/game_pause.cpp")

if(BUILD_TESTING)
    find_package(Threads REQUIRED)
    add_executable(game_pause_test tests/game_pause_test.cpp src/game_pause.cpp)
    target_include_directories(game_pause_test PRIVATE src)
    target_link_libraries(game_pause_test PRIVATE Threads::Threads)
    add_test(NAME game_pause COMMAND game_pause_test)
    set_tests_properties(game_pause PROPERTIES TIMEOUT 10)
endif()
