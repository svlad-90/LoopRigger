if(NOT DEFINED PROJECT_ROOT)
    message(FATAL_ERROR "PROJECT_ROOT is required")
endif()

file(GLOB component_paths LIST_DIRECTORIES true "${PROJECT_ROOT}/components/*")
file(READ "${PROJECT_ROOT}/CMakeLists.txt" root_cmake)

foreach(component_path IN LISTS component_paths)
    if(NOT IS_DIRECTORY "${component_path}")
        continue()
    endif()

    get_filename_component(component_name "${component_path}" NAME)
    foreach(required_dir IN ITEMS api src docs tests)
        if(NOT IS_DIRECTORY "${component_path}/${required_dir}")
            message(FATAL_ERROR "component '${component_name}' is missing ${required_dir}/")
        endif()
    endforeach()

    if(NOT EXISTS "${component_path}/docs/README.md")
        message(FATAL_ERROR "component '${component_name}' is missing docs/README.md")
    endif()

    file(GLOB_RECURSE public_headers
        "${component_path}/api/*.h"
        "${component_path}/api/*.hpp"
    )
    if(NOT public_headers)
        message(FATAL_ERROR "component '${component_name}' has no public header under api/")
    endif()

    string(FIND "${root_cmake}" "add_library(livelooping_${component_name}" target_position)
    if(target_position EQUAL -1)
        message(FATAL_ERROR "component '${component_name}' has no livelooping_${component_name} CMake target")
    endif()

    file(GLOB_RECURSE component_sources
        "${component_path}/*.c"
        "${component_path}/*.cc"
        "${component_path}/*.cpp"
        "${component_path}/*.cxx"
        "${component_path}/*.h"
        "${component_path}/*.hpp"
    )
    foreach(source_file IN LISTS component_sources)
        file(READ "${source_file}" source_text)
        if(source_text MATCHES "#[ \t]*include[ \t]*[<\"][^>\"]*components[/\\\\][^/\\\\]+[/\\\\]src[/\\\\]")
            file(RELATIVE_PATH relative_source "${PROJECT_ROOT}" "${source_file}")
            message(FATAL_ERROR "${relative_source} includes a component src/ implementation")
        endif()
        if(source_text MATCHES "#[ \t]*include[ \t]*[<\"][^>\"]*\\.\\.[/\\\\][^>\"]*src[/\\\\]")
            file(RELATIVE_PATH relative_source "${PROJECT_ROOT}" "${source_file}")
            message(FATAL_ERROR "${relative_source} reaches a src/ implementation through a relative include")
        endif()
    endforeach()
endforeach()

file(GLOB_RECURSE application_sources
    "${PROJECT_ROOT}/apps/*.c"
    "${PROJECT_ROOT}/apps/*.cc"
    "${PROJECT_ROOT}/apps/*.cpp"
    "${PROJECT_ROOT}/apps/*.cxx"
    "${PROJECT_ROOT}/apps/*.h"
    "${PROJECT_ROOT}/apps/*.hpp"
)
foreach(source_file IN LISTS application_sources)
    file(READ "${source_file}" source_text)
    if(source_text MATCHES "#[ \\t]*include[ \\t]*[<\\\"][^>\\\"]*components[/\\\\][^/\\\\]+[/\\\\]src[/\\\\]")
        file(RELATIVE_PATH relative_source "${PROJECT_ROOT}" "${source_file}")
        message(FATAL_ERROR "${relative_source} includes a component src/ implementation")
    endif()
    if(source_text MATCHES "#[ \\t]*include[ \\t]*[<\\\"][^>\\\"]*\\.\\.[/\\\\][^>\\\"]*src[/\\\\]")
        file(RELATIVE_PATH relative_source "${PROJECT_ROOT}" "${source_file}")
        message(FATAL_ERROR "${relative_source} reaches a src/ implementation through a relative include")
    endif()
endforeach()

if(root_cmake MATCHES "target_include_directories\\([^\\)]*components[/\\\\][^/\\\\]+[/\\\\]src")
    message(FATAL_ERROR "CMake exposes a component src/ directory as an include path")
endif()

message(STATUS "Component architecture contract passed")
