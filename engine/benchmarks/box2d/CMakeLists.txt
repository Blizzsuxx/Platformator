cmake_minimum_required(VERSION 3.22)

include(FetchContent)
include(CheckIPOSupported)
find_package(Git REQUIRED)
find_package(Threads REQUIRED)

# Build the 2.4.2 baseline under a unique target name so it can share this build with 3.2.0.
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(box2d_v2
    URL https://codeload.github.com/erincatto/box2d/tar.gz/refs/tags/v2.4.2
    URL_HASH SHA256=85b9b104d256c985e6e244b4227d447897fac429071cc114e5cc819dae848852
    SOURCE_SUBDIR unused)
FetchContent_MakeAvailable(box2d_v2)
file(GLOB_RECURSE box2d_v2_sources CONFIGURE_DEPENDS "${box2d_v2_SOURCE_DIR}/src/*.cpp")
add_library(box2d_v2 STATIC ${box2d_v2_sources})
target_include_directories(box2d_v2
    PUBLIC "${box2d_v2_SOURCE_DIR}/include"
    PRIVATE "${box2d_v2_SOURCE_DIR}/src")
add_executable(box2d_v2_benchmark_runner bench_box2d_v2.cpp)
target_link_libraries(box2d_v2_benchmark_runner PRIVATE box2d_v2)

# Cross-engine and upstream workloads share one uninstrumented 3.2.0 library.
set(BUILD_SHARED_LIBS OFF)
set(BOX2D_VALIDATE OFF)
set(BOX2D_PROFILE OFF)
set(BOX2D_SANITIZE OFF)
set(BOX2D_DISABLE_SIMD OFF)
set(BOX2D_DOUBLE_PRECISION OFF)
set(box2d_release_checkout "${PLATFORMATOR_ROOT_DIR}/build/box2d-v3.2.0-src")
if(NOT FETCHCONTENT_SOURCE_DIR_BOX2D_V3 AND EXISTS "${box2d_release_checkout}/.git")
    set(FETCHCONTENT_SOURCE_DIR_BOX2D_V3 "${box2d_release_checkout}")
endif()
set(box2d_commit 178495ba35695aefe9c321e569d2277f06db3b90)
FetchContent_Declare(box2d_v3
    GIT_REPOSITORY https://github.com/erincatto/box2d.git
    GIT_TAG v3.2.0
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR unused)
FetchContent_MakeAvailable(box2d_v3)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${box2d_v3_SOURCE_DIR}" rev-parse HEAD
    OUTPUT_VARIABLE checkout_commit OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT checkout_commit STREQUAL box2d_commit)
    message(FATAL_ERROR "Box2D must be the v3.2.0 checkout at ${box2d_commit}")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${box2d_v3_SOURCE_DIR}" diff --quiet HEAD
    RESULT_VARIABLE checkout_changed)
if(NOT checkout_changed EQUAL 0)
    message(FATAL_ERROR "The Box2D v3.2.0 checkout has tracked modifications")
endif()

add_subdirectory("${box2d_v3_SOURCE_DIR}" upstream-library EXCLUDE_FROM_ALL)
add_subdirectory("${box2d_v3_SOURCE_DIR}/shared" upstream-shared EXCLUDE_FROM_ALL)
add_subdirectory("${box2d_v3_SOURCE_DIR}/benchmark" upstream-benchmark EXCLUDE_FROM_ALL)

add_executable(box2d_v3_benchmark_runner bench_box2d_v3.cpp)
target_link_libraries(box2d_v3_benchmark_runner PRIVATE box2d Threads::Threads)

add_executable(box2d_upstream_reference_runner upstream/box2d_runner.cpp)
target_include_directories(box2d_upstream_reference_runner PRIVATE "${PLATFORMATOR_ROOT_DIR}/vendored/json")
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
