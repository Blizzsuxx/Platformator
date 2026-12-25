cmake_minimum_required(VERSION 3.16)

project(PlatformatorDeps LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(PLATFORMATOR_DEPS_TSAN "Build oneTBB with ThreadSanitizer instrumentation" OFF)

set(PLATFORMATOR_VENDORED_DIR "${CMAKE_CURRENT_LIST_DIR}/../../vendored")

if(NOT DEFINED CMAKE_INSTALL_LIBDIR)
    set(CMAKE_INSTALL_LIBDIR "lib" CACHE STRING "Library install directory")
endif()

if(APPLE)
    set(CMAKE_INSTALL_RPATH "@loader_path")
elseif(UNIX)
    set(CMAKE_INSTALL_RPATH "$ORIGIN")
endif()

# Disable all vendor test/example suites.
foreach(dependency_test_option TBB_TEST TBB_EXAMPLES EIGEN_BUILD_TESTING
        SDL_TESTS SDL_TEST_LIBRARY SDL_EXAMPLES SDLMIXER_TESTS SDLMIXER_EXAMPLES SDLIMAGE_TESTS)
    set(${dependency_test_option} OFF CACHE BOOL "Disabled in Platformator dependency builds" FORCE)
endforeach()

set(SDLIMAGE_VENDORED OFF CACHE BOOL "Build SDL_image's optional external codec sources" FORCE)
set(SDLMIXER_VENDORED OFF CACHE BOOL "Build SDL_mixer's optional external codec sources" FORCE)

foreach(install_option SDL_INSTALL SDLIMAGE_INSTALL SDLMIXER_INSTALL TBB_INSTALL EIGEN_BUILD_CMAKE_PACKAGE)
    set(${install_option} ON CACHE BOOL "Install vendored dependency package" FORCE)
endforeach()

foreach(relocatable_option SDL_RELOCATABLE SDLIMAGE_RELOCATABLE SDLMIXER_RELOCATABLE)
    set(${relocatable_option} ON CACHE BOOL "Build relocatable bundled dependencies" FORCE)
endforeach()

set(CMAKE_EXPORT_PACKAGE_REGISTRY OFF)

# Build SDL3, SDL3_mixer, SDL3_image, and Eigen without TSan instrumentation.
add_subdirectory("${PLATFORMATOR_VENDORED_DIR}/SDL3-3.4.18" "${CMAKE_CURRENT_BINARY_DIR}/SDL3")
add_subdirectory("${PLATFORMATOR_VENDORED_DIR}/SDL3_mixer-3.2.4" "${CMAKE_CURRENT_BINARY_DIR}/SDL3_mixer")
add_subdirectory("${PLATFORMATOR_VENDORED_DIR}/SDL3_image-3.4.8" "${CMAKE_CURRENT_BINARY_DIR}/SDL3_image")
add_subdirectory("${PLATFORMATOR_VENDORED_DIR}/eigen-5.0.1" "${CMAKE_CURRENT_BINARY_DIR}/eigen")

if(PLATFORMATOR_DEPS_TSAN)
    set(TBB_SANITIZE thread CACHE STRING "Instrument TBB for ThreadSanitizer" FORCE)
    set(TBB_STRICT OFF CACHE BOOL "Allow visible compiler warnings in instrumented TBB" FORCE)
endif()
add_subdirectory("${PLATFORMATOR_VENDORED_DIR}/oneTBB-2022.3.0" "${CMAKE_CURRENT_BINARY_DIR}/oneTBB")
