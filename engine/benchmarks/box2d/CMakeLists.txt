cmake_minimum_required(VERSION 3.22)

include(CheckIPOSupported)
find_package(Threads REQUIRED)

set(box2d_v2_dir "${CMAKE_CURRENT_SOURCE_DIR}/box2d-2.4.2")
set(box2d_v3_dir "${CMAKE_CURRENT_SOURCE_DIR}/box2d-3.2.0")

# Build the 2.4.2 baseline under a unique target name so it can share this build with 3.2.0.
file(GLOB_RECURSE box2d_v2_sources CONFIGURE_DEPENDS "${box2d_v2_dir}/src/*.cpp")
add_library(box2d_v2 STATIC ${box2d_v2_sources})
target_include_directories(box2d_v2
    PUBLIC "${box2d_v2_dir}/include"
    PRIVATE "${box2d_v2_dir}/src")
add_executable(box2d_v2_benchmark_runner bench_box2d.cpp)
target_link_libraries(box2d_v2_benchmark_runner PRIVATE box2d_v2)

# Cross-engine and upstream workloads share one uninstrumented 3.2.0 library.
set(BUILD_SHARED_LIBS OFF)
set(BOX2D_VALIDATE OFF)
set(BOX2D_PROFILE OFF)
set(BOX2D_SANITIZE OFF)
set(BOX2D_DISABLE_SIMD OFF)
set(BOX2D_DOUBLE_PRECISION OFF)
add_subdirectory("${box2d_v3_dir}" upstream-library EXCLUDE_FROM_ALL)
add_subdirectory("${box2d_v3_dir}/shared" upstream-shared EXCLUDE_FROM_ALL)
add_subdirectory("${box2d_v3_dir}/benchmark" upstream-benchmark EXCLUDE_FROM_ALL)

add_executable(box2d_v3_benchmark_runner bench_box2d.cpp)
target_compile_definitions(box2d_v3_benchmark_runner PRIVATE BOX2D_BENCHMARK_V3)
target_link_libraries(box2d_v3_benchmark_runner PRIVATE box2d Threads::Threads)

add_executable(box2d_upstream_reference_runner upstream/box2d_runner.cpp)
target_include_directories(box2d_upstream_reference_runner PRIVATE "${PLATFORMATOR_ROOT_DIR}/vendored/json")
# Upstream commit of the vendored 3.2.0 release.
set(box2d_commit 178495ba35695aefe9c321e569d2277f06db3b90)
target_compile_definitions(box2d_upstream_reference_runner PRIVATE
    BOX2D_REFERENCE_COMMIT="${box2d_commit}"
    BOX2D_REFERENCE_CONFIGURATION="$<CONFIG>"
    BOX2D_REFERENCE_COMPILER="${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}")
target_link_libraries(box2d_upstream_reference_runner PRIVATE box2d shared)

check_ipo_supported(RESULT ipo_supported)
if(ipo_supported)
    set_property(TARGET box2d box2d_v2 box2d_v2_benchmark_runner box2d_v3_benchmark_runner
        box2d_upstream_reference_runner shared benchmark PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()
