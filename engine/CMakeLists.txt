cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED PLATFORMATOR_ROOT_DIR)
    project(PlatformatorEngine LANGUAGES C CXX)
    option(PLATFORMATOR_BUILD_EDITOR "Build editor alongside the standalone engine" OFF)
    set(engine_default_install OFF)
    if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        set(engine_default_install ON)
    endif()
    option(PLATFORMATOR_INSTALL "Install engine SDK" ${engine_default_install})
    if(engine_default_install AND NOT DEFINED CMAKE_RUNTIME_OUTPUT_DIRECTORY)
        set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
    endif()
    add_subdirectory(.. platformator)
    return()
endif()

file(GLOB_RECURSE PLATFORMATOR_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
)

if(NOT PLATFORMATOR_ENABLE_BENCHMARKS)
    list(REMOVE_ITEM PLATFORMATOR_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/benchmark/benchmark.cpp")
endif()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/buildconfig.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/buildconfig.h.in"
    @ONLY
)
file(GENERATE OUTPUT "${PLATFORMATOR_ENGINE_GENERATED_DIR}/buildconfig.h"
    INPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/buildconfig.h.in")

include("${PLATFORMATOR_ROOT_DIR}/cmake/PlatformatorBenchmarkConfig.cmake")

set(PLATFORMATOR_MAIN_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/core/main.cpp")
list(REMOVE_ITEM PLATFORMATOR_SOURCES "${PLATFORMATOR_MAIN_SOURCE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/benchmark/benchmark_main.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/benchmark/benchmark_runner.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/benchmark/benchmark_scenarios.cpp")

add_library(platformator_engine STATIC ${PLATFORMATOR_SOURCES})
add_library(Platformator::platformator ALIAS platformator_engine)
target_compile_features(platformator_engine PUBLIC cxx_std_20)
# Consumers expand SERIALIZABLE_SCRIPT in their own translation units.
target_compile_options(platformator_engine PUBLIC "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/Zc:preprocessor>")
set_target_properties(platformator_engine PROPERTIES
    EXPORT_NAME platformator
    OUTPUT_NAME platformator
)
set_target_properties(platformator_json PROPERTIES EXPORT_NAME json)
target_compile_definitions(platformator_engine PUBLIC
    $<BUILD_INTERFACE:PLATFORMATOR_ENABLE_WORK_PROBES=$<BOOL:${PLATFORMATOR_ENABLE_WORK_PROBES}>>
    $<BUILD_INTERFACE:PLATFORMATOR_ENABLE_TEST_FAILPOINTS=$<BOOL:${PLATFORMATOR_BUILD_TESTS}>>)

target_include_directories(platformator_engine PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_include_directories(platformator_engine PRIVATE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
    $<BUILD_INTERFACE:${PLATFORMATOR_ENGINE_GENERATED_DIR}>
)

target_link_libraries(platformator_engine PUBLIC
    SDL3::SDL3
    SDL3_mixer::SDL3_mixer
    SDL3_image::SDL3_image
    Eigen3::Eigen
    TBB::tbb
    Platformator::json
)

if(PLATFORMATOR_BUILD_RUNNER)
    add_executable(main EXCLUDE_FROM_ALL "${PLATFORMATOR_MAIN_SOURCE}")
    target_link_libraries(main PRIVATE Platformator::platformator)
    if(WIN32)
        target_link_libraries(main PRIVATE shell32)
        platformator_stage_windows_runtime(main)
    endif()
endif()


if(PLATFORMATOR_BUILD_TESTS)
    add_subdirectory(tests)
endif()
if(PLATFORMATOR_ENABLE_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()

if(PLATFORMATOR_INSTALL)
    install(TARGETS platformator_engine platformator_json EXPORT PlatformatorTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    if(PLATFORMATOR_MINGW_RUNTIME_DLLS)
        install(FILES ${PLATFORMATOR_MINGW_RUNTIME_DLLS} DESTINATION "${CMAKE_INSTALL_BINDIR}")
    endif()
    install(EXPORT PlatformatorTargets NAMESPACE Platformator::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Platformator")
    # A shared dependency may depend on another library in this same directory.
    foreach(runtime_target IN LISTS PLATFORMATOR_RUNTIME_LIBRARY_TARGETS)
        if(UNIX AND NOT APPLE)
            set_target_properties(${runtime_target} PROPERTIES INSTALL_RPATH "$ORIGIN")
        elseif(APPLE)
            set_target_properties(${runtime_target} PROPERTIES INSTALL_RPATH "@loader_path")
        endif()
    endforeach()
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/platformator/"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/platformator" FILES_MATCHING PATTERN "*.h")
    install(FILES "${PLATFORMATOR_ROOT_DIR}/vendored/json/json.hpp" DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
    set(PLATFORMATOR_PACKAGE_CONFIG_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/Platformator")
    configure_package_config_file("${PLATFORMATOR_ROOT_DIR}/cmake/PlatformatorConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/PlatformatorConfig.cmake" INSTALL_DESTINATION "${PLATFORMATOR_PACKAGE_CONFIG_DIR}")
    write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/PlatformatorConfigVersion.cmake"
        VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/PlatformatorConfig.cmake" "${CMAKE_CURRENT_BINARY_DIR}/PlatformatorConfigVersion.cmake"
        DESTINATION "${PLATFORMATOR_PACKAGE_CONFIG_DIR}")
endif()
