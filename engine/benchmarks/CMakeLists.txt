cmake_minimum_required(VERSION 3.16)
if(NOT TARGET Platformator::platformator)
    project(PlatformatorBenchmarks LANGUAGES C CXX)
    option(BUILD_TESTING "Standalone component build option" OFF)
    option(PLATFORMATOR_BUILD_EDITOR "Standalone component build option" OFF)
    option(PLATFORMATOR_BUILD_BENCHMARKS "Standalone component build option" ON)
    option(PLATFORMATOR_INSTALL "Standalone component build option" OFF)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    enable_testing()
    add_subdirectory(../.. platformator)
    return()
endif()

add_library(platformator_benchmark_runner_support STATIC
    "${PLATFORMATOR_ENGINE_DIR}/src/benchmark/benchmark_runner.cpp"
    "${PLATFORMATOR_ENGINE_DIR}/src/benchmark/benchmark_scenarios.cpp")
target_link_libraries(platformator_benchmark_runner_support PRIVATE Platformator::platformator)
target_include_directories(platformator_benchmark_runner_support PRIVATE
    "${PLATFORMATOR_ENGINE_DIR}/src" "${PLATFORMATOR_ENGINE_GENERATED_DIR}")
add_executable(platformator_benchmark_runner
    "${PLATFORMATOR_ENGINE_DIR}/src/benchmark/benchmark_main.cpp")
target_link_libraries(platformator_benchmark_runner PRIVATE
    platformator_benchmark_runner_support Platformator::platformator)
target_include_directories(platformator_benchmark_runner PRIVATE
    "${PLATFORMATOR_ENGINE_DIR}/src" "${PLATFORMATOR_ENGINE_GENERATED_DIR}")
if(WIN32)
    target_link_libraries(platformator_benchmark_runner PRIVATE shell32)
    platformator_stage_windows_runtime(platformator_benchmark_runner)
endif()

if(PLATFORMATOR_BUILD_BOX2D_BENCHMARKS)
    add_subdirectory(box2d)
    add_custom_target(cross_engine_benchmarks ALL DEPENDS
        platformator_benchmark_runner
        box2d_v2_benchmark_runner
        box2d_v3_benchmark_runner
        box2d_upstream_reference_runner
        benchmark)
endif()

set(benchmark_runtime_directory "${CMAKE_CURRENT_BINARY_DIR}")
if(CMAKE_RUNTIME_OUTPUT_DIRECTORY)
    set(benchmark_runtime_directory "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
endif()
file(COPY "${PLATFORMATOR_ENGINE_DIR}/tests/fixtures/assets/" DESTINATION "${benchmark_runtime_directory}/assets")
include("${PLATFORMATOR_ROOT_DIR}/cmake/PlatformatorTests.cmake")
platformator_add_test(platformator_benchmark_contract_test tests/benchmark_contract_test.cpp INTERNAL LABELS benchmark)
set_tests_properties(platformator_benchmark_contract_test PROPERTIES SKIP_RETURN_CODE 77)
platformator_add_test(platformator_benchmark_render_culling_cli_test
    tests/benchmark_render_culling_cli_test.cpp INTERNAL LABELS benchmark rendering)
target_link_libraries(platformator_benchmark_render_culling_cli_test PRIVATE platformator_benchmark_runner_support)

add_test(NAME platformator_benchmark_persistent_zero_warmup
    COMMAND platformator_benchmark_runner --scenario persistent_contacts --contact-pair-count 10
        --scripted-endpoints 0 --workers 1 --warmup-frames 0 --measure-frames 2 --validate-invariants)
add_test(NAME platformator_benchmark_render_smoke
    COMMAND platformator_benchmark_runner --scenario render_culling --render-profile moving_both
        --sprite-count 20 --workers 1 --warmup-frames 0 --measure-frames 4 --validate-invariants)
set_tests_properties(platformator_benchmark_persistent_zero_warmup platformator_benchmark_render_smoke PROPERTIES
    LABELS "platformator;benchmark"
    ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy;SDL_RENDER_DRIVER=software")

find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME platformator_benchmark_sweep_test COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${CMAKE_CURRENT_SOURCE_DIR}/tests" -v)
set_tests_properties(platformator_benchmark_sweep_test PROPERTIES LABELS "platformator;benchmark")

set(broad_phase_test_runners $<TARGET_FILE:platformator_benchmark_runner>)
if(TARGET box2d_v3_benchmark_runner)
    list(APPEND broad_phase_test_runners $<TARGET_FILE:box2d_v3_benchmark_runner>)
endif()
add_test(NAME platformator_benchmark_broad_phase
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_broad_phase.py" ${broad_phase_test_runners})
set_tests_properties(platformator_benchmark_broad_phase PROPERTIES
    LABELS "platformator;benchmark" WORKING_DIRECTORY "$<TARGET_FILE_DIR:platformator_benchmark_runner>")
