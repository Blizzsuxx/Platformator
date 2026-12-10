function(platformator_find_mingw_runtime output)
    get_filename_component(compiler_directory "${CMAKE_CXX_COMPILER}" DIRECTORY)
    set(compiler_target "${CMAKE_CXX_COMPILER_TARGET}")
    if(NOT PLATFORMATOR_MINGW_RUNTIME_DIR AND NOT compiler_target)
        execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -dumpmachine
            OUTPUT_VARIABLE compiler_target OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    set(runtime_search_dirs "${compiler_directory}" ${CMAKE_SYSROOT} ${CMAKE_FIND_ROOT_PATH})
    if(compiler_target)
        # Cross and LLVM-MinGW toolchains may place their DLLs under <toolchain>/<target>/bin.
        list(APPEND runtime_search_dirs "${compiler_directory}/../${compiler_target}/bin")
    endif()
    set(runtime_dlls)
    foreach(dll libstdc++-6.dll libgcc_s_seh-1.dll libgcc_s_dw2-1.dll libgcc_s_sjlj-1.dll
            libwinpthread-1.dll libmcfgthread-1.dll libc++.dll libc++abi.dll libunwind.dll)
        if(PLATFORMATOR_MINGW_RUNTIME_DIR)
            set(runtime_dll "${PLATFORMATOR_MINGW_RUNTIME_DIR}/${dll}")
        else()
            execute_process(COMMAND "${CMAKE_CXX_COMPILER}" "-print-file-name=${dll}"
                OUTPUT_VARIABLE runtime_dll OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            if(NOT IS_ABSOLUTE "${runtime_dll}" OR NOT EXISTS "${runtime_dll}")
                unset(runtime_dll)
                unset(runtime_dll CACHE)
                find_file(runtime_dll NAMES "${dll}"
                    HINTS ${runtime_search_dirs}
                    PATH_SUFFIXES bin NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
                set(runtime_dll "${runtime_dll}")
                unset(runtime_dll CACHE)
            endif()
        endif()
        if(IS_ABSOLUTE "${runtime_dll}" AND EXISTS "${runtime_dll}")
            list(APPEND runtime_dlls "${runtime_dll}")
        endif()
    endforeach()
    set(${output} "${runtime_dlls}" PARENT_SCOPE)
endfunction()

function(platformator_stage_windows_runtime target)
    set(runtime_dlls ${PLATFORMATOR_MINGW_RUNTIME_DLLS})
    foreach(library IN LISTS PLATFORMATOR_RUNTIME_LIBRARY_TARGETS)
        get_target_property(library_type "${library}" TYPE)
        if(library_type STREQUAL "SHARED_LIBRARY")
            list(APPEND runtime_dlls "$<TARGET_FILE:${library}>")
        endif()
    endforeach()
    if(runtime_dlls)
        add_custom_command(TARGET "${target}" POST_BUILD
            COMMAND "${CMAKE_COMMAND}"
                "-Ddestination=$<TARGET_FILE_DIR:${target}>"
                "-Dlock_directory=${CMAKE_BINARY_DIR}/CMakeFiles"
                "-Druntime_dlls=${runtime_dlls}"
                -P "${PLATFORMATOR_ROOT_DIR}/cmake/PlatformatorStageWindowsRuntime.cmake"
            COMMENT "Staging Windows runtime DLLs"
            VERBATIM)
    endif()
endfunction()
