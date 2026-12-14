include("${CMAKE_CURRENT_LIST_DIR}/PatchRuntime.cmake")
yoshi_patch_runtime(ultramodern pause 0002-game-pause.patch
    events.cpp mesgqueue.cpp scheduling.cpp threads.cpp timer.cpp)
target_include_directories(ultramodern PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_sources(ultramodern PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/game_pause.cpp")

if(BUILD_TESTING)
    add_executable(game_pause_test tests/game_pause_test.cpp src/game_pause.cpp)
    target_include_directories(game_pause_test PRIVATE src)
    target_link_libraries(game_pause_test PRIVATE Threads::Threads)
    add_test(NAME game_pause COMMAND game_pause_test)
    set_tests_properties(game_pause PROPERTIES TIMEOUT 10)
endif()
