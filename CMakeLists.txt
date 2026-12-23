cmake_minimum_required(VERSION 3.28)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.json" CMINT_MANIFEST)
string(JSON CMINT_BASE_VERSION GET "${CMINT_MANIFEST}" version-string)
set(CMINT_VERSION "${CMINT_BASE_VERSION}" CACHE STRING "cmint release version")
if(NOT CMINT_VERSION MATCHES "^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)$")
    message(FATAL_ERROR "CMINT_VERSION must be a major.minor.patch version")
endif()
project(cmint VERSION "${CMINT_VERSION}" LANGUAGES CXX)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
find_package(nlohmann_json CONFIG REQUIRED)
find_package(CLI11 CONFIG REQUIRED)
find_package(ftxui CONFIG REQUIRED)
add_library(cmint_core STATIC
    src/build_runner.cpp
    src/ci_init.cpp
    src/config.cpp
    src/cpp_rewrite.cpp
    src/deps_ops.cpp
    src/eject.cpp
    src/generator.cpp
    src/history.cpp
    src/interaction.cpp
    src/platform_process.cpp
    src/seed_docs.cpp
    src/status.cpp
    src/storage.cpp
    src/structure_cmake.cpp
    src/structure_common.cpp
    src/structure_file_test.cpp
    src/structure_kit_class.cpp
    src/structure_target.cpp
    src/structure_validate.cpp
    src/toolchain.cpp
    src/tree.cpp
    src/tui_history.cpp
    src/tui_progress.cpp
    src/tui_prompts.cpp
    src/tui_tree.cpp
    src/upgrade.cpp
    src/vendor_cmake.cpp
    src/vendor_copy.cpp
    src/vendor_ops.cpp
)
target_include_directories(cmint_core PUBLIC include)
target_compile_features(cmint_core PUBLIC cxx_std_20)
set_target_properties(cmint_core PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(cmint_core PUBLIC nlohmann_json::nlohmann_json ftxui::component ftxui::dom ftxui::screen)
target_compile_definitions(cmint_core PUBLIC CMINT_VERSION="${PROJECT_VERSION}")
if(MSVC)
    target_compile_options(cmint_core PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(cmint_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(cmint
    src/main.cpp
    src/cli_helpers.cpp
    src/completions.cpp
)
target_link_libraries(cmint PRIVATE cmint_core CLI11::CLI11)
set_target_properties(cmint PROPERTIES CXX_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(cmint PRIVATE /W4 /permissive- /utf-8)
    target_sources(cmint PRIVATE src/cmint.manifest)
else()
    target_compile_options(cmint PRIVATE -Wall -Wextra -Wpedantic)
endif()
include(CTest)
if(BUILD_TESTING)
    add_executable(cmint_tests tests/tests.cpp)
    target_link_libraries(cmint_tests PRIVATE cmint_core)
    set_target_properties(cmint_tests PROPERTIES CXX_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(cmint_tests PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(cmint_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME cmint_tests COMMAND cmint_tests)
    add_test(NAME cmint_cli
        COMMAND ${CMAKE_COMMAND}
            "-DCLI=$<TARGET_FILE:cmint>"
            "-DVERSION=${PROJECT_VERSION}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli.cmake")
    if(CMAKE_GENERATOR STREQUAL "Ninja")
        add_test(NAME generated_project_integration
            COMMAND ${CMAKE_COMMAND}
                "-DCLI=$<TARGET_FILE:cmint>"
                "-DCOMPILER=${CMAKE_CXX_COMPILER}"
                "-DNINJA=${CMAKE_MAKE_PROGRAM}"
                "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/integration-$<CONFIG>"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration.cmake")
    endif()
endif()
install(TARGETS cmint RUNTIME DESTINATION bin)
install(FILES LICENSE third_party/CLI11-LICENSE.txt third_party/FTXUI-LICENSE.txt third_party/nlohmann-json-LICENSE.txt
    DESTINATION share/licenses/cmint)
install(FILES README.md README.zh-CN.md DESTINATION share/doc/cmint)
