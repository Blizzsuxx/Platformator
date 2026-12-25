set(PLATFORMATOR_DEPS_PREFIX "" CACHE PATH
    "Optional prebuilt offline vendored dependency prefix (SDL3, SDL3_image, SDL3_mixer, Eigen3, TBB)")

if(NOT PLATFORMATOR_DEPS_PREFIX STREQUAL "")
    if(PLATFORMATOR_INSTALL)
        message(FATAL_ERROR
            "PLATFORMATOR_INSTALL=ON is not supported with PLATFORMATOR_DEPS_PREFIX. "
            "Unset PLATFORMATOR_DEPS_PREFIX for standalone SDK/editor installation.")
    endif()
    if(NOT EXISTS "${PLATFORMATOR_DEPS_PREFIX}")
        message(FATAL_ERROR
            "PLATFORMATOR_DEPS_PREFIX does not exist: ${PLATFORMATOR_DEPS_PREFIX}")
    endif()
    if(PLATFORMATOR_SANITIZER STREQUAL "thread" AND NOT EXISTS "${PLATFORMATOR_DEPS_PREFIX}/.tsan")
        message(FATAL_ERROR
            "PLATFORMATOR_SANITIZER=thread requires a TSan-instrumented TBB dependency prefix "
            "(missing '${PLATFORMATOR_DEPS_PREFIX}/.tsan'). "
            "Build one with: ./scripts/build_deps.sh --tsan")
    endif()
    if(NOT PLATFORMATOR_SANITIZER STREQUAL "thread" AND EXISTS "${PLATFORMATOR_DEPS_PREFIX}/.tsan")
        message(FATAL_ERROR
            "PLATFORMATOR_DEPS_PREFIX ('${PLATFORMATOR_DEPS_PREFIX}') contains a .tsan marker "
            "and cannot be used with PLATFORMATOR_SANITIZER=${PLATFORMATOR_SANITIZER}. "
            "Use a normal prefix built with ./scripts/build_deps.sh instead.")
    endif()

    find_package(SDL3 CONFIG REQUIRED NO_DEFAULT_PATH PATHS "${PLATFORMATOR_DEPS_PREFIX}")
    find_package(SDL3_mixer CONFIG REQUIRED NO_DEFAULT_PATH PATHS "${PLATFORMATOR_DEPS_PREFIX}")
    find_package(SDL3_image CONFIG REQUIRED NO_DEFAULT_PATH PATHS "${PLATFORMATOR_DEPS_PREFIX}")
    find_package(Eigen3 CONFIG REQUIRED NO_DEFAULT_PATH PATHS "${PLATFORMATOR_DEPS_PREFIX}")
    find_package(TBB CONFIG REQUIRED NO_DEFAULT_PATH PATHS "${PLATFORMATOR_DEPS_PREFIX}")
    file(REAL_PATH "${PLATFORMATOR_DEPS_PREFIX}" _platformator_deps_real)
    file(REAL_PATH "${TBB_DIR}" _platformator_tbb_real)
    string(FIND "${_platformator_tbb_real}/" "${_platformator_deps_real}/" _platformator_tbb_prefix_pos)
    if(NOT _platformator_tbb_prefix_pos EQUAL 0)
        message(FATAL_ERROR
            "Cached TBB_DIR ('${TBB_DIR}' -> '${_platformator_tbb_real}') resolves outside "
            "PLATFORMATOR_DEPS_PREFIX ('${PLATFORMATOR_DEPS_PREFIX}' -> '${_platformator_deps_real}'). "
            "Clear the CMake cache or reconfigure cleanly.")
    endif()
    unset(_platformator_deps_real)
    unset(_platformator_tbb_real)
    unset(_platformator_tbb_prefix_pos)

    set(_platformator_deps_rpaths)
    foreach(_deps_lib_dir "${PLATFORMATOR_DEPS_PREFIX}/lib" "${PLATFORMATOR_DEPS_PREFIX}/lib64")
        if(EXISTS "${_deps_lib_dir}")
            list(APPEND _platformator_deps_rpaths "${_deps_lib_dir}")
        endif()
    endforeach()
    if(_platformator_deps_rpaths)
        list(APPEND CMAKE_BUILD_RPATH ${_platformator_deps_rpaths})
    endif()
    unset(_platformator_deps_rpaths)
    unset(_deps_lib_dir)
else()
    # Only engine tests belong to an ordinary Platformator CTest run.
    foreach(dependency_test_option TBB_TEST TBB_EXAMPLES EIGEN_BUILD_TESTING
            SDL_TESTS SDL_TEST_LIBRARY SDL_EXAMPLES SDLMIXER_TESTS SDLMIXER_EXAMPLES SDLIMAGE_TESTS)
        set(${dependency_test_option} OFF CACHE BOOL "Disabled in Platformator builds" FORCE)
    endforeach()
    # CMake leaves old CTest files behind when vendor testing is switched off in an
    # existing build tree. Its parent traversal would still discover those tests.
    file(GLOB_RECURSE platformator_stale_vendor_tests
        "${CMAKE_CURRENT_BINARY_DIR}/vendored/*/CTestTestfile.cmake")
    if(platformator_stale_vendor_tests)
        file(REMOVE ${platformator_stale_vendor_tests})
    endif()

    # Use dependency-owned export/install rules for offline SDK consumption.
    # The checked-in SDL extensions omit their optional external codec trees.
    set(SDLIMAGE_VENDORED OFF CACHE BOOL "Build SDL_image's optional external codec sources")
    set(SDLMIXER_VENDORED OFF CACHE BOOL "Build SDL_mixer's optional external codec sources")
    foreach(install_option SDL_INSTALL SDLIMAGE_INSTALL SDLMIXER_INSTALL TBB_INSTALL EIGEN_BUILD_CMAKE_PACKAGE)
        set(${install_option} ${PLATFORMATOR_INSTALL} CACHE BOOL "Follow Platformator SDK installation" FORCE)
    endforeach()
    foreach(relocatable_option SDL_RELOCATABLE SDLIMAGE_RELOCATABLE SDLMIXER_RELOCATABLE)
        set(${relocatable_option} ON CACHE BOOL "Build relocatable bundled dependencies" FORCE)
    endforeach()
    set(CMAKE_EXPORT_PACKAGE_REGISTRY OFF)
    set(platformator_dependency_exclusion)
    if(NOT PLATFORMATOR_INSTALL)
        set(platformator_dependency_exclusion EXCLUDE_FROM_ALL)
    endif()
    add_subdirectory(vendored/SDL3-3.4.18 ${platformator_dependency_exclusion})
    add_subdirectory(vendored/SDL3_mixer-3.2.4 ${platformator_dependency_exclusion})
    add_subdirectory(vendored/SDL3_image-3.4.8 ${platformator_dependency_exclusion})
    add_subdirectory(vendored/eigen-5.0.1 ${platformator_dependency_exclusion})
    add_subdirectory(vendored/oneTBB-2022.3.0 ${platformator_dependency_exclusion})
    # Eigen's dependent option hides BUILD_TESTING in the shared cache. Restore our
    # public selector after configuring vendors; their test switches stay off.
    set(BUILD_TESTING ${PLATFORMATOR_BUILD_TESTS} CACHE BOOL
        "Build engine/editor correctness tests" FORCE)
endif()

add_library(platformator_json INTERFACE)
add_library(Platformator::json ALIAS platformator_json)
target_include_directories(platformator_json INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendored/json>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
