# Stage only the translation units touched by a runtime patch. A shared
# N64ModernRuntime checkout must stay usable by other games.
function(yoshi_patch_runtime target name patch)
    get_target_property(runtime_dir ${target} SOURCE_DIR)
    get_target_property(sources ${target} SOURCES)
    set(out "${CMAKE_CURRENT_BINARY_DIR}/runtime_${name}")
    set(patch "${CMAKE_CURRENT_SOURCE_DIR}/patches/runtime/${patch}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${patch}")
    foreach(file IN LISTS ARGN)
        configure_file("${runtime_dir}/src/${file}" "${out}/stage/${file}" COPYONLY)
    endforeach()

    # Stop Git at the staging directory, even for builds inside a checkout.
    # Both patches use a/<library>/src/ as the path prefix.
    set(apply "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${out}"
        "${GIT_EXECUTABLE}" apply -p3 --ignore-space-change)
    execute_process(COMMAND ${apply} --check "${patch}" WORKING_DIRECTORY "${out}/stage"
        RESULT_VARIABLE check ERROR_VARIABLE reason)
    if(check EQUAL 0)
        execute_process(COMMAND ${apply} "${patch}" WORKING_DIRECTORY "${out}/stage"
            COMMAND_ERROR_IS_FATAL ANY)
    else()
        # A checkout previously used to build the Windows fork may already
        # contain these changes. Verify that case before using the copied files.
        execute_process(COMMAND ${apply} --reverse --check "${patch}"
            WORKING_DIRECTORY "${out}/stage" RESULT_VARIABLE reverse ERROR_QUIET)
        if(NOT reverse EQUAL 0)
            message(FATAL_ERROR "Cannot apply ${patch} to ${runtime_dir}: ${reason}")
        endif()
    endif()

    foreach(file IN LISTS ARGN)
        if(NOT "${runtime_dir}/src/${file}" IN_LIST sources)
            message(FATAL_ERROR "Missing ${target} source ${file}. Check the runtime revision.")
        endif()
        configure_file("${out}/stage/${file}" "${out}/${file}" COPYONLY)
        list(REMOVE_ITEM sources "${runtime_dir}/src/${file}")
        list(APPEND sources "${out}/${file}")
    endforeach()
    set_property(TARGET ${target} PROPERTY SOURCES "${sources}")
endfunction()
