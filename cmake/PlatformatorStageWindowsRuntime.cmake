# Several executables can finish linking into the same runtime directory in parallel.
string(SHA256 destination_hash "${destination}")
file(LOCK "${lock_directory}/platformator-runtime-${destination_hash}.lock" TIMEOUT 60)
execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${runtime_dlls} "${destination}"
    RESULT_VARIABLE copy_result)
if(NOT copy_result EQUAL 0)
    message(FATAL_ERROR "Could not stage Windows runtime DLLs in ${destination}")
endif()
