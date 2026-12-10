if(check_clang_cl)
    set(CMAKE_CXX_COMPILER_ID Clang)
    set(MSVC ON)
    include("${PLATFORMATOR_SOURCE_DIR}/cmake/PlatformatorSanitizers.cmake")
    return()
endif()

execute_process(COMMAND "${CMAKE_COMMAND}"
    "-DPLATFORMATOR_SOURCE_DIR=${PLATFORMATOR_SOURCE_DIR}"
    -Dcheck_clang_cl=ON -DPLATFORMATOR_SANITIZER=address-undefined
    -P "${CMAKE_CURRENT_LIST_FILE}"
    RESULT_VARIABLE result ERROR_VARIABLE diagnostic)
if(result EQUAL 0 OR NOT diagnostic MATCHES "requires a GCC-compatible compiler frontend")
    message(FATAL_ERROR "Expected clang-cl to reject these sanitizer flags:\n${diagnostic}")
endif()
