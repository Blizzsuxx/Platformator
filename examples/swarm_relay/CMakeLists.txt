cmake_minimum_required(VERSION 3.21)
project(swarm_relay LANGUAGES CXX)

if(NOT TARGET Platformator::platformator)
    find_package(Platformator CONFIG QUIET)
    if(NOT Platformator_FOUND)
        set(PLATFORMATOR_ENGINE_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../.." CACHE PATH
            "Platformator source tree to use when the SDK is unavailable")
        add_subdirectory("${PLATFORMATOR_ENGINE_SOURCE_DIR}" platformator EXCLUDE_FROM_ALL)
    endif()
endif()

add_executable(swarm_relay main.cpp game.cpp presentation.cpp)
target_link_libraries(swarm_relay PRIVATE Platformator::platformator)
set_target_properties(swarm_relay PROPERTIES CXX_EXTENSIONS OFF)

add_custom_target(swarm_relay_assets
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:swarm_relay>/assets"
    VERBATIM
)
add_dependencies(swarm_relay swarm_relay_assets)

if(WIN32)
    add_custom_command(TARGET swarm_relay POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            $<TARGET_RUNTIME_DLLS:swarm_relay>
            "$<TARGET_FILE_DIR:swarm_relay>"
        COMMAND_EXPAND_LISTS
    )
endif()
