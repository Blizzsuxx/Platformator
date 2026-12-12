if(PLATFORMATOR_ENABLE_BENCHMARKS)
    execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE PLATFORMATOR_BENCH_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    execute_process(COMMAND git status --porcelain WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE platformator_git_changes ERROR_QUIET)
    set(PLATFORMATOR_BENCH_DIRTY 0)
    if(platformator_git_changes)
        set(PLATFORMATOR_BENCH_DIRTY 1)
    endif()
    file(GLOB_RECURSE platformator_fingerprint_inputs CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*" "${CMAKE_CURRENT_SOURCE_DIR}/include/platformator/*"
        "${PLATFORMATOR_ROOT_DIR}/cmake/*")
    list(APPEND platformator_fingerprint_inputs "${PLATFORMATOR_ROOT_DIR}/CMakeLists.txt"
        "${PLATFORMATOR_ROOT_DIR}/CMakePresets.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/CMakeLists.txt"
        "${PLATFORMATOR_ROOT_DIR}/vendored/SDL3_mixer-3.2.4/src/decoder_wav.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/benchmark_data.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/capture_limits.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/sweep_scaling.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/capture_engine.py")
    file(GLOB_RECURSE platformator_loaded_asset_inputs CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/assets/*")
    list(APPEND platformator_fingerprint_inputs ${platformator_loaded_asset_inputs})
    set(platformator_unique_fingerprint_inputs "")
    foreach(source_file IN LISTS platformator_fingerprint_inputs)
        list(FIND platformator_unique_fingerprint_inputs "${source_file}" duplicate_index)
        if(NOT duplicate_index EQUAL -1)
            message(FATAL_ERROR "Duplicate benchmark fingerprint input: ${source_file}")
        endif()
        list(APPEND platformator_unique_fingerprint_inputs "${source_file}")
    endforeach()
    set(platformator_fingerprint_inputs "${platformator_unique_fingerprint_inputs}")
    list(SORT platformator_fingerprint_inputs)
    set(platformator_source_hashes "")
    set(platformator_source_hash_manifest "${CMAKE_CURRENT_BINARY_DIR}/generated/platformator-source-hashes.manifest")
    file(WRITE "${platformator_source_hash_manifest}" "")
    foreach(source_file IN LISTS platformator_fingerprint_inputs)
        if(NOT IS_DIRECTORY "${source_file}")
            file(SHA256 "${source_file}" source_hash)
            file(RELATIVE_PATH source_name "${PLATFORMATOR_ROOT_DIR}" "${source_file}")
            string(APPEND platformator_source_hashes "${source_name}:${source_hash}\n")
            file(APPEND "${platformator_source_hash_manifest}" "${source_name}:${source_hash}\n")
        endif()
    endforeach()
    string(SHA256 PLATFORMATOR_BENCH_SOURCE_SHA256 "${platformator_source_hashes}")
    file(APPEND "${platformator_source_hash_manifest}"
        "aggregate:${PLATFORMATOR_BENCH_SOURCE_SHA256}\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${platformator_fingerprint_inputs})
    if(CMAKE_CONFIGURATION_TYPES)
        foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
            string(TOUPPER "${config}" config_upper)
            set(PLATFORMATOR_BENCH_FLAGS "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${config_upper}}")
            set(PLATFORMATOR_BENCH_CONFIGURATION "${config}")
            configure_file(src/benchmark/benchmarkbuildconfig.h.in
                "${CMAKE_CURRENT_BINARY_DIR}/generated/${config}/benchmarkbuildconfig.h" @ONLY)
        endforeach()
    else()
        string(TOUPPER "${CMAKE_BUILD_TYPE}" config_upper)
        set(PLATFORMATOR_BENCH_FLAGS "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${config_upper}}")
        set(PLATFORMATOR_BENCH_CONFIGURATION "${CMAKE_BUILD_TYPE}")
        configure_file(src/benchmark/benchmarkbuildconfig.h.in
            "${PLATFORMATOR_ENGINE_GENERATED_DIR}/benchmarkbuildconfig.h" @ONLY)
    endif()
endif()

