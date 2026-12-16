#include "cmint/scaffold.hpp"
#include "internal.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace cmint {
namespace {
std::string upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
    return text;
}

std::string preset_text(const Json& value) {
    nlohmann::ordered_json ordered = nlohmann::ordered_json::object();
    ordered["vendor"] = value.at("vendor");
    for (const auto& [key, content] : value.items())
        if (key != "vendor") ordered[key] = content;
    return ordered.dump(2) + "\n";
}

Json condition(const std::string& os) {
    return {{"type", "equals"}, {"lhs", "${hostSystemName}"}, {"rhs", os}};
}

std::string preset_family(const std::string& os, const std::string& family) {
    if (os == "Windows" && (family == "msvc" || family == "clang-cl"))
        return family == "msvc" ? "windows-msvc" : "windows-clang";
    if (os == "Linux" && (family == "gcc" || family == "clang")) return "linux-" + family;
    if (os == "Darwin" && (family == "gcc" || family == "clang")) return "macos-" + family;
    throw std::runtime_error("Unsupported host/compiler combination: " + os + "/" + family);
}

std::string os_label(const std::string& os) {
    if (os == "Darwin") return "macOS";
    return os;
}

std::string family_label(const std::string& family) {
    if (family == "msvc") return "MSVC";
    if (family == "clang-cl") return "Clang-CL";
    if (family == "clang") return "Clang";
    if (family == "gcc") return "GCC";
    return family;
}

std::string sanitizer_badge(const std::string& sanitizer) {
    if (sanitizer == "address") return "ASan + UBSan";
    if (sanitizer == "thread") return "TSan";
    return "No Sanitizer";
}

Json presets(const Json& c) {
    Json base{{"name", "base"}, {"hidden", true}, {"generator", "Ninja"},
        {"binaryDir", "${sourceDir}/build/${presetName}"},
        {"cacheVariables", {{"CMAKE_EXPORT_COMPILE_COMMANDS", true},
            {"BUILD_TESTING", c.at("tests")}, {"CMINT_SANITIZER", "none"}, {"CMINT_LTO", false}}}};
    if (c.at("vcpkg").get<bool>())
        base["toolchainFile"] = "$env{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake";
    Json result{{"version", 6}, {"cmakeMinimumRequired", {{"major", 3}, {"minor", 28}, {"patch", 0}}},
        {"configurePresets", Json::array({base})}, {"buildPresets", Json::array()},
        {"testPresets", Json::array()}};
    for (const auto& os : {"Windows", "Linux", "Darwin"}) {
        const auto families = std::string(os) == "Windows"
            ? std::vector<std::string>{"msvc", "clang-cl"}
            : std::vector<std::string>{"gcc", "clang"};
        for (const auto& family : families) {
            const auto prefix = preset_family(os, family);
            const auto compiler = family == "msvc" ? "cl" :
                family == "clang-cl" ? "clang-cl" : family == "gcc" ? "g++" : "clang++";
            Json compiler_base{{"name", prefix}, {"hidden", true}, {"inherits", "base"},
                {"condition", condition(os)}, {"cacheVariables", {{"CMAKE_CXX_COMPILER", compiler}}}};
            result["configurePresets"].push_back(compiler_base);
            struct ModeSpec {
                std::string suffix;
                std::string build_type;
                std::string sanitizer;
                std::string description;
            };
            std::vector<ModeSpec> modes{
                {"debug", "Debug", "none", "Debug build without runtime sanitizers"},
                {"release", "Release", "none", "Optimized Release build without runtime sanitizers"},
                {"relwithdebinfo", "RelWithDebInfo", "none", "Optimized build with debug info, without runtime sanitizers"}};
            if (std::string(os) != "Windows") {
                modes.push_back({"asan", "Debug", "address",
                                 "Debug build with AddressSanitizer + UndefinedBehaviorSanitizer"});
                modes.push_back({"tsan", "Debug", "thread",
                                 "Debug build with ThreadSanitizer"});
            }
            for (const auto& mode : modes) {
                const auto name = prefix + "-" + mode.suffix;
                const auto display = os_label(os) + " | " + family_label(family) + " | " +
                                     mode.build_type + " [" + sanitizer_badge(mode.sanitizer) + "]";
                Json preset{{"name", name}, {"inherits", prefix},
                    {"displayName", display},
                    {"description", mode.description},
                    {"cacheVariables", {{"CMAKE_BUILD_TYPE", mode.build_type}}}};
                if (mode.sanitizer != "none")
                    preset["cacheVariables"]["CMINT_SANITIZER"] = mode.sanitizer;
                result["configurePresets"].push_back(preset);
                result["buildPresets"].push_back({{"name", name}, {"displayName", display},
                    {"configurePreset", name}});
                result["testPresets"].push_back({{"name", name}, {"displayName", display},
                    {"configurePreset", name},
                    {"output", {{"outputOnFailure", true}}}, {"execution", {{"noTestsAction", "error"}}}});
            }
        }
    }
    return result;
}

const char* options_cmake = R"cmake(include(CheckIPOSupported)
set(CMINT_SANITIZER "none" CACHE STRING "none, address, or thread (Unix only)")
set_property(CACHE CMINT_SANITIZER PROPERTY STRINGS none address thread)
option(CMINT_LTO "Enable checked interprocedural optimization" OFF)
if(NOT CMINT_SANITIZER MATCHES "^(none|address|thread)$")
    message(FATAL_ERROR "Unsupported CMINT_SANITIZER=${CMINT_SANITIZER}")
endif()
if(NOT CMINT_SANITIZER STREQUAL "none")
    if(WIN32 OR NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "Generated sanitizer presets require GCC/Clang on Linux/macOS")
    endif()
    include(CheckCXXSourceCompiles)
    if(CMINT_SANITIZER STREQUAL "address")
        set(_sanitizer "-fsanitize=address,undefined")
    else()
        set(_sanitizer "-fsanitize=thread")
    endif()
    set(CMAKE_REQUIRED_FLAGS "${_sanitizer}")
    set(CMAKE_REQUIRED_LINK_OPTIONS "${_sanitizer}")
    unset(CMINT_SANITIZER_SUPPORTED CACHE)
    check_cxx_source_compiles("int main() { return 0; }" CMINT_SANITIZER_SUPPORTED)
    unset(CMAKE_REQUIRED_FLAGS)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)
    if(NOT CMINT_SANITIZER_SUPPORTED)
        message(FATAL_ERROR "This compiler/SDK cannot compile and link ${_sanitizer}")
    endif()
endif()
if(CMINT_LTO)
    check_ipo_supported(RESULT _ipo_ok OUTPUT _ipo_error LANGUAGES CXX)
    if(NOT _ipo_ok)
        message(FATAL_ERROR "LTO unavailable: ${_ipo_error}")
    endif()
endif()

function(cmint_options target)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(NOT CMINT_SANITIZER STREQUAL "none")
        target_compile_options(${target} PUBLIC "${_sanitizer}" -fno-omit-frame-pointer)
        target_link_options(${target} PUBLIC "${_sanitizer}")
    endif()
    if(CMINT_LTO)
        set_property(TARGET ${target} PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    endif()
endfunction()
)cmake";
}

Files render_shared(const Json& c) {
    validate_config(c);
    Files files;
    const auto name = c.at("name").get<std::string>();
    auto structure = c;
    initialize_structure(structure);
    structure["$comment"] = "cmint metadata. DO NOT EDIT OR DELETE. Commit this file and state.json together.";
    files = render_structure(structure);
    files["cmake/ProjectOptions.cmake"] = options_cmake;
    std::ostringstream deps;
    std::map<std::string, std::string> packages;
    std::map<std::string, bool> test_only_packages;
    for (const auto& dep : c.at("dependencies")) {
        const auto package = dep.at("package").get<std::string>();
        const auto mode = dep.value("mode", "CONFIG");
        if (!package.empty()) {
            const auto [it, inserted] = packages.emplace(package, mode);
            if (!inserted && it->second != mode)
                throw std::runtime_error("Conflicting find modes for CMake package: " + package);
            bool test_use = false, business_use = false;
            for (const auto& t : structure.at("targets"))
                for (const auto& imported : dep.at("targets"))
                    if (std::find(t.at("links").begin(), t.at("links").end(), imported) != t.at("links").end()) {
                        if (t.value("test", false)) test_use = true;
                        else business_use = true;
                    }
            const bool test_only = test_use && !business_use;
            test_only_packages[package] = inserted ? test_only : test_only_packages.at(package) && test_only;
        }
    }
    for (const auto& [package, mode] : packages) {
        const bool test_only = test_only_packages.at(package);
        if (test_only && c.at("tests") == false) continue;
        if (test_only) deps << "if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)\n    ";
        deps << "find_package(" << package << " " << mode << " REQUIRED)\n";
        if (test_only) deps << "endif()\n";
    }
    deps << "\nfunction(cmint_dependencies target)\n";
    for (const auto& dep : c.at("dependencies")) {
        if (dep.at("targets").empty()) continue;
        const auto pkg = dep.at("package").get<std::string>();
        const bool test_only = !pkg.empty() && test_only_packages.contains(pkg) && test_only_packages.at(pkg);
        if (test_only && c.at("tests") == false) continue;
        if (test_only) deps << "    if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)\n    ";
        deps << "    target_link_libraries(${target} " << dep.at("scope").get<std::string>();
        for (const auto& target : dep.at("targets")) deps << " " << target.get<std::string>();
        deps << ")\n";
        if (test_only) deps << "    endif()\n";
    }
    deps << "endfunction()\n";
    files["cmake/Dependencies.cmake"] = deps.str();
    if (!structure.value("vendors", Json::array()).empty()) {
        files["cmake/Vendors.cmake"] = render_vendors(structure);
    }

    if (c.at("vcpkg").get<bool>()) {
        auto port_name = name;
        std::replace(port_name.begin(), port_name.end(), '_', '-');
        Json manifest{
            {"$comment", "GENERATED BY cmint. DO NOT EDIT: changes will be overwritten."},
            {"name", port_name},
            {"version-string", c.at("version")},
            {"dependencies", Json::array()}
        };
        if (!c.at("baseline").get<std::string>().empty()) manifest["builtin-baseline"] = c.at("baseline");
        for (const auto& dep : c.at("dependencies")) {
            Json port{{"name", dep.at("port")}, {"default-features", dep.at("defaultFeatures")}};
            if (!dep.at("features").empty()) port["features"] = dep.at("features");
            manifest["dependencies"].push_back(port);
        }
        files["vcpkg.json"] = json_text(manifest);
    }
    auto shared_presets = presets(c);
    shared_presets["vendor"]["cmint/managed"] = "DO NOT EDIT: generated configuration is overwritten by cmint.";
    files["CMakePresets.json"] = preset_text(shared_presets);
    files[".cmint/project.json"] = json_text(structure);
    for (auto& [path, content] : files) {
        if (path.ends_with(".cmake") || path.ends_with(".cmake.in") || path.ends_with("CMakeLists.txt")) {
            if (!content.starts_with("# GENERATED BY"))
                content.insert(0, "# GENERATED BY cmint. DO NOT EDIT: changes will be overwritten.\n");
        }
    }
    files[".cmint/README.md"] =
        "# cmint project database\n\n"
        "DO NOT manually edit or delete these metadata or generated build files.\n"
        "Commit `project.json`, `state.json`, this file, and `cmake/` together with the project.\n"
        "Use `cmint add/edit/remove/set/deps/status` commands to manage the project.\n"
        "Registered business source files are tracked in `project.json`; edit their contents normally.\n"
        "If you add or delete source files outside cmint, run `cmint status --sync` to reconcile metadata.\n"
        "Manual changes to managed build files are overwritten on the next update with a warning.\n"
        "`local.json`, `local-state.json`, and `lock/` are machine-local and Git-ignored.\n";
    Files relocated;
    for (auto& [path, content] : files) {
        // Keep only the user extension point outside the metadata directory.
        auto output_path = path.starts_with("cmake/") ? ".cmint/" + path : path;
        relocated.emplace(std::move(output_path), std::move(content));
    }
    return relocated;
}

Files render_local(const Json& c, const Json& local) {
    if (local.empty()) return {};
    const auto os = local.at("host").get<std::string>();
    const auto family = local.at("family").get<std::string>();
    const auto type = local.at("buildType").get<std::string>();
    if (type != "Debug" && type != "Release" && type != "RelWithDebInfo" && type != "MinSizeRel")
        throw std::runtime_error("Build type must be Debug, Release, RelWithDebInfo or MinSizeRel");
    const auto sanitizer = local.at("sanitizer").get<std::string>();
    if (sanitizer != "none" && sanitizer != "address" && sanitizer != "thread")
        throw std::runtime_error("Sanitizer must be none, address or thread");
    if (os == "Windows" && sanitizer != "none")
        throw std::runtime_error("Windows sanitizer presets are intentionally unsupported; choose none");
    const auto arch = local.at("architecture").get<std::string>();
    if (arch != "x64" && arch != "arm64" && arch != "x86")
        throw std::runtime_error("Unsupported native architecture");
    Json cache{{"CMAKE_CXX_COMPILER", local.at("compiler")}, {"CMAKE_BUILD_TYPE", type},
        {"CMINT_SANITIZER", sanitizer}, {"CMINT_LTO", local.at("lto")}};
    if (!local.at("ninja").get<std::string>().empty()) cache["CMAKE_MAKE_PROGRAM"] = local.at("ninja");
    const auto launcher = local.value("launcher", "");
    if (!launcher.empty() && launcher != "off" && launcher != "none") {
        std::string resolved_launcher;
        if (launcher == "auto") {
            resolved_launcher = find_compiler_launcher();
        } else if (launcher == "ccache" || launcher == "sccache") {
            const auto found = find_program(launcher);
            if (found.empty())
                throw std::runtime_error("Requested compiler launcher not found on PATH: " + launcher);
            resolved_launcher = fs::weakly_canonical(found).generic_string();
        } else {
            throw std::runtime_error("Unsupported compiler launcher: " + launcher +
                                     " (use auto, ccache, sccache, or off)");
        }
        if (!resolved_launcher.empty()) cache["CMAKE_CXX_COMPILER_LAUNCHER"] = resolved_launcher;
    }
    auto env = local.at("environment");
    if (c.at("vcpkg").get<bool>()) {
        const auto vcpkg = local.at("vcpkgRoot").get<std::string>();
        if (!vcpkg.empty()) env["VCPKG_ROOT"] = vcpkg;
        const auto triplet = local.at("triplet").get<std::string>();
        const auto default_triplet = arch + (os == "Windows" ? "-windows" : os == "Darwin" ? "-osx" : "-linux");
        static const std::regex triplet_re("[a-z0-9]+(-[a-z0-9]+)*");
        if (!triplet.empty() && !std::regex_match(triplet, triplet_re))
            throw CmintError(ErrorCode::ValidationError, "Invalid vcpkg triplet");
        cache["VCPKG_TARGET_TRIPLET"] = triplet.empty() ? default_triplet : triplet;
        if (os == "Windows" && triplet.ends_with("-static"))
            cache["CMAKE_MSVC_RUNTIME_LIBRARY"] = "MultiThreaded$<$<CONFIG:Debug>:Debug>";
    }
    std::string local_flags = sanitizer_badge(sanitizer);
    if (local.at("lto").get<bool>()) local_flags += ", LTO";
    if (cache.contains("CMAKE_CXX_COMPILER_LAUNCHER")) {
        local_flags += ", " + fs::path(cache.at("CMAKE_CXX_COMPILER_LAUNCHER").get<std::string>()).stem().string();
    }
    const auto local_display = "Local | " + os_label(os) + " " + family_label(family) + " (" + arch + ") | " +
                               type + " [" + local_flags + "]";
    const auto local_desc = "Local detected toolchain (" + local.at("compiler").get<std::string>() + ")";
    Json configure{{"name", "local"}, {"displayName", local_display}, {"description", local_desc},
        {"inherits", preset_family(os, family)}, {"condition", condition(os)},
        {"cacheVariables", cache}, {"environment", env}};
    if (os == "Windows") configure["architecture"] = {{"value", arch}, {"strategy", "external"}};
    Json user{{"version", 6}, {"configurePresets", Json::array({configure})},
        {"buildPresets", Json::array({{{"name", "local"}, {"displayName", local_display}, {"configurePreset", "local"}}})},
        {"testPresets", Json::array({{{"name", "local"}, {"displayName", local_display}, {"configurePreset", "local"},
            {"output", {{"outputOnFailure", true}}}, {"execution", {{"noTestsAction", "error"}}}}})}};
    user["vendor"]["cmint/managed"] = "DO NOT EDIT: generated configuration is overwritten by cmint.";
    Json settings{{"cmake.useCMakePresets", "always"}, {"cmake.configureOnOpen", false},
        {"cmake.defaultConfigurePreset", "local"}, {"cmake.defaultBuildPreset", "local"},
        {"cmake.defaultTestPreset", "local"},
        {"cmake.copyCompileCommands", "${workspaceFolder}/compile_commands.json"},
        {"C_Cpp.default.configurationProvider", "ms-vscode.cmake-tools"},
        {"C_Cpp.default.compileCommands", "${workspaceFolder}/compile_commands.json"}};
    Json tasks{{"version", "2.0.0"}, {"tasks", Json::array({
        {{"label", "Configure active CMake preset"}, {"type", "cmake"}, {"command", "configure"},
            {"hide", true}, {"problemMatcher", Json::array()}},
        {{"label", "CMake configure"}, {"type", "process"}, {"command", "cmake"},
            {"args", {"-E", "copy_if_different", "${command:cmake.buildDirectory}/compile_commands.json",
                "${workspaceFolder}/compile_commands.json"}},
            {"dependsOn", "Configure active CMake preset"},
            {"problemMatcher", Json::array()}},
        {{"label", "CMake build"}, {"type", "cmake"}, {"command", "build"},
            {"dependsOn", "CMake configure"}, {"group", {{"kind", "build"}, {"isDefault", true}}},
            {"problemMatcher", os == "Windows" ? "$msCompile" : "$gcc"}}
    })}};
    Json launch{{"version", "0.2.0"}, {"configurations", Json::array()}};
    if (!c.at("apps").empty()) {
        Json debug{{"name", "Debug selected CMake executable"}, {"request", "launch"},
            {"program", "${command:cmake.launchTargetPath}"}, {"cwd", "${workspaceFolder}"},
            {"args", Json::array()}, {"preLaunchTask", "CMake build"}};
        if (os == "Windows") {
            debug["type"] = "cppvsdbg";
        } else if (os == "Darwin") {
            debug["type"] = "lldb";
            debug["env"] = {{"ASAN_OPTIONS", "detect_leaks=0"}};
        } else {
            debug["type"] = "cppdbg";
            debug["MIMode"] = "gdb";
            debug["environment"] = Json::array({{{"name", "ASAN_OPTIONS"}, {"value", "detect_leaks=0"}}});
            debug["setupCommands"] = Json::array({{{"text", "-enable-pretty-printing"}, {"ignoreFailures", true}}});
        }
        launch["configurations"].push_back(debug);
    }
    Json extensions{{"recommendations", {"ms-vscode.cmake-tools", "ms-vscode.cpptools"}}};
    if (os == "Darwin") extensions["recommendations"].push_back("vadimcn.vscode-lldb");
    const auto warning = "// GENERATED BY cmint. DO NOT EDIT: changes will be overwritten.\n";
    auto machine = local;
    machine["$comment"] = "cmint local metadata. DO NOT EDIT OR DELETE. Machine-specific; Git-ignored.";
    return {{"CMakeUserPresets.json", preset_text(user)}, {".cmint/local.json", json_text(machine)},
        {".vscode/settings.json", warning + json_text(settings)}, {".vscode/tasks.json", warning + json_text(tasks)},
        {".vscode/launch.json", warning + json_text(launch)}, {".vscode/extensions.json", warning + json_text(extensions)}};
}

Files render_seeds(const Json& c) {
    const auto ns = c.at("namespace").get<std::string>();
    const auto layout = c.at("layout").get<std::string>();
    const auto h = header_extension(c), s = source_extension(c);
    const auto guard_label = header_guard(c) == "pragma" ? "#pragma once" : "#ifndef/#define include guards";
    Files seeds{
        {".gitignore", "/build/\n/dist/\n/out/\n/vcpkg_installed/\n/vcpkg/\n/CMakeUserPresets.json\n"
            "/compile_commands.json\n/.cmint/local.json\n/.cmint/local-state.json\n"
            "/.cmint/lock/\n/.vscode/\n/.vs/\n/.cache/\n.DS_Store\n*.user\n"},
        {".clang-format", "# C++ style: LLVM with four-space indentation.\n"
            "BasedOnStyle: LLVM\nLanguage: Cpp\nStandard: Latest\n"
            "IndentWidth: 4\nTabWidth: 4\nUseTab: Never\nColumnLimit: 100\n"
            "BreakBeforeBraces: Attach\nNamespaceIndentation: None\nAccessModifierOffset: -4\n"
            "PointerAlignment: Left\nReferenceAlignment: Pointer\nDerivePointerAlignment: false\n"
            "AllowShortFunctionsOnASingleLine: Empty\nAllowShortIfStatementsOnASingleLine: Never\n"
            "AllowShortLoopsOnASingleLine: false\nAllowShortBlocksOnASingleLine: Never\n"
            "BinPackArguments: false\nBinPackParameters: false\n"
            "SortIncludes: CaseSensitive\nIncludeBlocks: Regroup\n"
            "IncludeCategories:\n  - Regex: '^\"'\n    Priority: 1\n"
            "  - Regex: '^<'\n    Priority: 2\n"
            "SpaceBeforeParens: ControlStatements\nSpacesInAngles: Never\n"
            "FixNamespaceComments: true\nReflowComments: true\n"},
        {".clang-tidy", "Checks: >-\n  -*,\n  clang-analyzer-*,\n  bugprone-*,\n"
            "  -bugprone-exception-escape,\n  performance-*,\n"
            "  portability-*,\n  modernize-use-nullptr,\n  modernize-use-override,\n"
            "  modernize-use-equals-default,\n  readability-braces-around-statements\n"
            "WarningsAsErrors: ''\nHeaderFilterRegex: '.*'\nFormatStyle: file\n"
            "CheckOptions:\n  readability-braces-around-statements.ShortStatementLines: '0'\n"},
        {".clangd", "CompileFlags:\n  CompilationDatabase: .\n"},
        {"cmake/User.cmake", "# User-owned CMake extension point; cmint never overwrites this file.\n"
            "# Included after generated targets for custom compile flags, install rules, or extra CMake logic.\n"
            "# Prefer `cmint add file` to register regular project source files.\n"},
        {"AGENTS.md", "# AGENTS.md\n\n"
            "This C++ project is managed by `cmint` (standard CMake + Ninja + vcpkg).\n\n"
            "## Rules\n\n"
            "1. **Do not hand-edit managed build files**: never edit `CMakeLists.txt`, `CMakePresets.json`, "
            "`vcpkg.json`, or anything under `.cmint/`. Put custom CMake logic in `cmake/User.cmake`.\n"
            "2. **Inspect structure first**: run `cmint tree` (or `cmint tree --json`) before reading files.\n"
            "3. **Use CLI mutations**: add/edit/remove dependencies, vendors, targets, kits, classes, and tests with `--yes --json`:\n"
            "   - `cmint deps add <port> --target <target> --yes --json` (vcpkg packages)\n"
            "   - `cmint vendor add <name> --type SHARED|STATIC|INTERFACE|CMAKE|PREFIX ... --yes --json` (local/prebuilt/SDK libs)\n"
            "   - `cmint add target|kit|class|test <name> --yes --json` (`--template`, `--split-template`, `--framework catch2|gtest`)\n"
            "   - `cmint edit target <name> --add-define 'win:NOMINMAX' --assets assets --pch '<vector>' --unity-build true --yes --json`\n"
            "   - `cmint build` / `cmint test` / `cmint run` / `cmint ci init --yes --json`\n"
            "4. **Sync manual source edits**: after adding or deleting C++ files (including `.tpp`/`.inl`/`.ipp`) directly, run "
            "`cmint status --sync --yes --json`.\n"},
        {"README.md", "# " + c.at("name").get<std::string>() + "\n\n"
            "C++ project managed by **cmint** (CMake + Ninja + optional vcpkg).\n\n"
            "- **Layout**: `" + layout + "` | **Standard**: `C++" + std::to_string(c.at("standard").get<int>()) +
            "` | **Extensions**: `" + h + "` / `" + s + "` | **Header Guard**: `" + guard_label + "`\n\n"
            R"(## Quick start

Requires CMake 3.28+, Ninja, and a C++ compiler. Run commands from anywhere inside the
project directory (or pass `-C <path>`):

```sh
# 1. Detect and configure this machine's compiler, build type, and optional ccache/sccache.
cmint local
# 2. Configure, sync compile_commands.json, and build.
cmint build
# 3. Build and run an executable target (pass program arguments after --).
cmint run
cmint run -- --help
```

Executables are built under `build/local/bin`. Useful daily commands:

```sh
cmint test                  # Configure, build, and run enabled CTest cases
cmint status                # Check for untracked/missing files or unlinked dependencies
cmint status --sync         # Register manually added files and prune missing entries
cmint clean                 # Remove build/ and compile_commands.json (--all also cleans vcpkg_installed/)
cmint install               # Build and install artifacts to dist/<project> (or --prefix <dir>)
cmint eject --dry-run       # Preview detaching from cmint into a standalone CMake project
```

## Architecture and dependency inspection

```sh
# Print the UML architecture and dependency diagram from project metadata.
cmint tree
# Include registered source files, or focus on a specific target / kit / file.
cmint tree --files
cmint tree --target <target>
cmint tree --kit <kit>
cmint tree --file <file>
# Dump the ASCII diagram directly to a file, or export the relationship graph as JSON.
cmint tree -o architecture-depmap.txt
cmint tree --json
```

## Targets, kits, classes, and files

```sh
# Add a library (STATIC, SHARED, INTERFACE) or executable target interactively (with optional macro editor).
cmint add target networking
# Add a kit (module directory) or persistent template kit (--template: classes default to templates).
cmint add kit http
# Add a class (PascalCase name -> snake_case files); --template supports --template-params and --split-template (.tpp).
cmint add class HttpClient
# Convert a class between template and non-template, or rename it with its files/guards/references.
cmint edit class HttpClient --name Client --yes
# Rename a registered source file (.hxx/.cxx/.tpp/.inl/.ipp) and update CMake and direct #includes.
cmint edit file library)" + s + " --name greeting" + s + R"( --yes
# Preview structural removals before writing changes (supports batch names and --force).
cmint remove class Client --dry-run
cmint remove file old_a)" + h + " old_b" + s + R"( --yes --force
```

For scripted or AI agent use, pass `--yes`, `--dry-run`, `--force` (on `remove`, auto-unlinks
dependent targets/kits, removes dependent tests, and bypasses dangling `#include` checks after
printing diagnostics), and `--json`
(structured success/error JSON). Both `add` and `remove` accept multiple space- or
comma-separated names in one atomic transaction (`target`, `kit`, `class`, `file`, `test`,
plus `deps remove` and `vendor remove`). Options include `--type STATIC|SHARED|INTERFACE|EXECUTABLE`, `--target`, `--kit`,
`--visibility public|internal`, `--template`, `--split-template`, `--template-params`,
`--links`, `--add-link`, `--remove-link`, `--include-prefix`, `--export-macro`,
`--scope`, `--defines`, `--add-define`, `--remove-define`, `--define-scope`,
`--assets`, `--add-asset`, `--remove-asset`, `--pch`, `--unity-build`, `--gui`,
`--exceptions`, `--rtti`, `--compile-options`, `--link-options`, `--system-libs`,
`--warnings-as-errors`, or `add test --framework plain|catch2|gtest`. Macros support
platform/config prefixes (`win:`, `macos:`, `linux:`, `unix:`, `debug:`, `release:`),
per-macro visibility prefixes (`PUBLIC:`/`PRIVATE:`), and quoted string values (e.g.
`APP_CHANNEL="dev"`). Use `cmint ci init` to generate a GitHub Actions workflow.
Run `cmint <command> --help` for full option lists.

- **Browse & filter**: `cmint list target|kit|class|file|test` supports `--filter TEXT`,
  `--target NAME`, `--kit NAME`, `--page N`, `--all`, and `--json`.
- **Interactive prompts**: lists show up to 12 rows per page (`/text` filters, `/` resets,
  `n`/`p` pages, comma-separated items for multi-select, `-` clears, `q` cancels).
- **Generated headers**: each library target (`STATIC`/`SHARED`/`INTERFACE`) automatically
  generates and installs `<include_prefix>/version)" + h + R"(` (version macros + `constexpr` constants),
  and `STATIC`/`SHARED` targets also generate `<include_prefix>/export)" + h + R"(`.
- **Source style**: new headers inherit this project's `headerGuard` setting (`guard` for
  `#ifndef/#define` or `pragma` for `#pragma once`). Switch it anytime with
  `cmint set header-guard pragma` (add `--migrate` to convert existing tracked headers too).
- **Safe renames**: rename or remove registered files, classes, kits, and targets via
  `cmint edit` / `cmint remove` so CMake lists, `#include` paths, and `CMINT_*` include
  guards stay synchronized. Class/namespace renames operate on identifier tokens in
  registered sources (skipping comments, literals, and include paths); review `git diff`
  after large refactors.

## Managed tests

```sh
cmint set tests true        # Enable managed CTest targets
cmint add test              # Add a unit test (libraries) or command test (executables)
cmint list test             # List configured tests
cmint edit test <name> --enabled false --timeout 60 --yes
cmint edit test <name> --args '["--check","hello world"]' --yes
cmint edit test <name> --enabled true --yes
cmint test --name <name> --yes
cmint test --select         # Pick one enabled test interactively
cmint remove test <name> --dry-run
```

Libraries default to `--type unit` (a standalone runner executable in `tests/<name>/src`
linked to the tested library). Executables default to `--type command` (runs the built
binary and checks its exit status). Timeout is `1..86400` seconds (default `30`); `--args`
takes a JSON string array (`[]` clears). Unit test runners are never installed.

## Dependencies (vcpkg)

```sh
# Add a vcpkg port, link it to target(s)/kit(s), and install/configure automatically.
cmint deps add fmt
cmint deps add spdlog[fmt] --target <target> --scope PUBLIC
# Inspect the dependency graph (supports --filter, --target, --kit, --json).
cmint deps list
# Interactively or directly edit target/kit links, visibility, features, or CMake mapping.
cmint deps edit fmt
# Remove a port and unlink it from all targets and kits.
cmint deps remove fmt
# Configure this machine's vcpkg checkout and pin its commit as the team baseline.
cmint local --vcpkg-root /path/to/vcpkg
cmint baseline
```

Use `--no-install` on `deps add/edit/remove` to update metadata without running CMake/vcpkg
immediately. Use `--package` and `--targets` (plus `--mode CONFIG|MODULE`) for ports without
a built-in CMake mapping, or `--package -` for a manifest-only dependency.

## Local and prebuilt libraries (`vendor`)

Use `cmint vendor` (separate from `cmint deps` for vcpkg) to integrate non-vcpkg external
libraries — prebuilt binaries (`.dll`/`.lib`/`.so`/`.dylib`/`.a` + headers), local header-only
SDKs (`INTERFACE`), or local CMake subdirectories (`CMAKE` via `add_subdirectory`). Works with
or without vcpkg, and stays standalone after `cmint eject`:

```sh
# Guided interactive wizard (default CMake target: vendor::<name>, or <name>::<name> for CMAKE).
cmint vendor add
# Prebuilt Windows DLL + import lib (--copy organizes files into third_party/<name>/ and wires POST_BUILD DLL copy + install).
cmint vendor add foo --type SHARED --include ../foo/include \
  --lib win:../foo/lib/foo.lib --dll win:../foo/bin/foo.dll --copy --target <target> --yes
# Header-only SDK, local CMake subdir, or installed Config.cmake SDK prefix.
cmint vendor add hdrsdk --type INTERFACE --include third_party/hdrsdk/include --yes
cmint vendor add sublib --type CMAKE --source-dir third_party/sublib --cmake-target sublib::sublib --yes
cmint vendor add mysdk --type PREFIX --prefix ../dist/mysdk --package mysdk --cmake-target mysdk::core --copy --yes
# Inspect, interactively edit paths/links/visibility, or remove (--delete-files cleans third_party/<name>/).
cmint vendor list
cmint vendor edit foo
cmint vendor remove foo --delete-files --yes
```

## Formatting, linting, and local toolchain

```sh
cmint format                # Format registered sources with clang-format
cmint format --check        # Verify formatting without modifying files
cmint lint                  # Build local targets and analyze them with clang-tidy
```

Customize `.clang-format` and `.clang-tidy` as needed; `cmint lint` never modifies source
files. Local toolchain options in `cmint local`:

- `--build-type Debug|Release|RelWithDebInfo|MinSizeRel`
- `--launcher auto|ccache|sccache|off` (compiler cache)
- `--sanitizer none|address|thread` (Unix only, checked at configure time)
- `--lto on|off` (opt-in and compiler-checked)

## Metadata and ownership

Commit `.cmint/project.json`, `.cmint/state.json`, `.cmint/README.md`, and
`.cmint/cmake/` together. Do not manually edit or delete managed CMake, preset, or
metadata files; manual edits to managed build files are overwritten on the next update.

User-owned files (never overwritten by cmint): business source files, `README.md`, `AGENTS.md`,
`cmake/User.cmake`, `.clang-format`, `.clang-tidy`, and `.clangd`.
Machine-local files (`CMakeUserPresets.json`, `compile_commands.json`, `.cmint/local.json`,
`.vscode/`) remain Git-ignored.

To detach from cmint at any time, run `cmint eject --yes` (relocates `.cmint/cmake/` into
`cmake/`, strips generated banners, and removes `.cmint/` so standard `cmake --preset` builds
work standalone).

## Editor and debugging

Open the folder in VS Code, install the recommended extensions, and select the `local`
CMake preset (run `cmint local --yes` if local files were skipped after cloning).
F5 launches `cppvsdbg` on Windows, `CodeLLDB` on macOS, and `GDB` on Linux.
`cmint configure`, `cmint build`, `cmint test`, and VS Code tasks keep root
`compile_commands.json` synchronized for `.clangd` and IntelliSense. If using plain CMake
directly, run `cmint sync` after configuring.
)"}
    };
    if (layout == "app") {
        seeds["src/main" + s] = "#include <iostream>\n\nint main() {\n"
            "    std::cout << \"Hello from " + ns + "!\\n\";\n    return 0;\n}\n";
    } else {
        seeds["include/" + ns + "/library" + h] =
            "#include <string_view>\n#include <" + ns + "/export" + h + ">\n\nnamespace " + ns +
            " {\n" + upper(ns) + "_EXPORT std::string_view greeting() noexcept;\n}\n";
        seeds["src/internal/message" + h] = "#include <string_view>\n\nnamespace " +
            ns + "::detail {\ninline constexpr std::string_view message = \"Hello from " + ns + "!\";\n}\n";
        seeds["src/library" + s] = "#include <" + ns + "/library" + h + ">\n#include \"internal/message" + h + "\"\n\nnamespace " +
            ns + " {\nstd::string_view greeting() noexcept { return detail::message; }\n}\n";
        if (c.at("tests").get<bool>() && (!c.contains("files") ||
            std::any_of(c.at("files").begin(), c.at("files").end(), [&](const Json& f) {
                return f.at("path") == "tests/smoke" + s;
            })))
            seeds["tests/smoke" + s] = "#include <" + ns + "/library" + h + ">\n\nint main() {\n"
                "    return " + ns + "::greeting().empty() ? 1 : 0;\n}\n";
    }
    for (auto& [path, content] : seeds) {
        if (path.ends_with(h))
            content = guarded_header(c, path, content);
        else if (path.ends_with(s))
            content.insert(0, owned_source_banner());
    }
    if (c.contains("targets")) {
        for (const auto& t : c.at("targets")) {
            if (t.at("kind") != "EXECUTABLE" || t.value("test", false)) continue;
            const auto dir = t.at("root").get<std::string>();
            const auto path = (dir.empty() ? "" : dir + "/") + "src/main" + s;
            if (!seeds.contains(path)) {
                seeds[path] = owned_source_banner() +
                    "#include <iostream>\n\nint main() {\n    std::cout << \"Hello!\\n\";\n    return 0;\n}\n";
            }
        }
    }
    return seeds;
}

void ci_init_command(const fs::path& destination, const Json& options, bool yes, bool dry_run) {
    const auto root = resolve_project_root(destination);
    const auto config = project_config(root);
    validate_config(config);

    const bool is_obj = options.is_object();
    const auto opt_has = [&](const char* k) { return is_obj && options.contains(k); };
    const std::vector<std::string> valid_platforms{"ubuntu", "macos", "windows"};
    const auto platforms_raw = input_value(
        "CI platforms (comma-separated)", "ubuntu,macos,windows", valid_platforms,
        [&](const std::string& val) {
            const auto items = split(val, ',');
            if (items.empty()) throw std::runtime_error("Select at least one CI platform");
            for (const auto& item : items) {
                if (std::find(valid_platforms.begin(), valid_platforms.end(), item) == valid_platforms.end())
                    throw std::runtime_error("Unsupported CI platform: " + item + " (expected ubuntu, macos, windows)");
            }
        }, true,
        opt_has("platforms") ? std::optional(options.at("platforms").get<std::string>()) : std::nullopt, yes);
    std::vector<std::string> platforms;
    std::set<std::string> seen_p;
    for (const auto& p : split(platforms_raw, ','))
        if (seen_p.insert(p).second) platforms.push_back(p);

    bool has_library = false;
    for (const auto& t : config.at("targets"))
        if (t.at("kind") != "EXECUTABLE") has_library = true;

    const bool format_check = opt_has("formatCheck")
        ? options.at("formatCheck").get<bool>()
        : (!yes && confirm("Include clang-format verification job on Linux", false));
    const bool install_check = opt_has("installCheck")
        ? options.at("installCheck").get<bool>()
        : (yes ? has_library : confirm("Include cmake --install verification step", has_library));
    const auto out_rel = opt_has("output")
        ? options.at("output").get<std::string>()
        : (yes ? std::string(".github/workflows/ci.yml")
               : prompt("Workflow output path (project-relative)", ".github/workflows/ci.yml"));

    const auto clean_out_rel = detail::normalize_clean_relative_path(out_rel);
    if (clean_out_rel.empty() || detail::has_parent_traversal_or_unsafe_segments(clean_out_rel))
        throw CmintError(ErrorCode::ValidationError,
                         "Workflow output path must be project-relative: " + out_rel);
    const auto out_path = project_path(root, clean_out_rel);
    const bool force = is_obj && options.value("force", false);
    if (fs::exists(out_path) && !force) {
        if (yes)
            throw CmintError(ErrorCode::Conflict,
                             "Workflow already exists: " + clean_out_rel + " (pass --force to overwrite)");
        if (!confirm("Overwrite existing workflow " + clean_out_rel, false))
            throw InputCancelled("Cancelled; workflow unchanged");
    }

    const bool use_vcpkg = config.at("vcpkg").get<bool>();
    const bool run_tests = config.at("tests").get<bool>();
    const auto proj_name = config.at("name").get<std::string>();

    std::ostringstream yml;
    yml << "# Generated by cmint ci init (user-owned; customize freely)\n"
        << "name: " << proj_name << " CI\n\n"
        << "on:\n"
        << "  push:\n"
        << "    branches: [main, master]\n"
        << "  pull_request:\n"
        << "  workflow_dispatch:\n\n"
        << "permissions:\n"
        << "  contents: read\n\n"
        << "jobs:\n"
        << "  build:\n"
        << "    name: Build & Test (${{ matrix.preset }})\n"
        << "    runs-on: ${{ matrix.os }}\n"
        << "    strategy:\n"
        << "      fail-fast: false\n"
        << "      matrix:\n"
        << "        include:\n";
    for (const auto& p : platforms) {
        if (p == "ubuntu") {
            yml << "          - os: ubuntu-24.04\n"
                << "            preset: linux-gcc-release\n"
                << "            triplet: x64-linux\n";
        } else if (p == "macos") {
            yml << "          - os: macos-15\n"
                << "            preset: macos-clang-release\n"
                << "            triplet: arm64-osx\n";
        } else if (p == "windows") {
            yml << "          - os: windows-2022\n"
                << "            preset: windows-msvc-release\n"
                << "            triplet: x64-windows\n";
        }
    }
    yml << "    steps:\n"
        << "      - uses: actions/checkout@v4\n"
        << "      - name: Install Ninja (Linux/macOS)\n"
        << "        if: runner.os != 'Windows'\n"
        << "        run: |\n"
        << "          if ! command -v ninja >/dev/null 2>&1; then\n"
        << "            if [ \"$RUNNER_OS\" = \"Linux\" ]; then sudo apt-get update && sudo apt-get install -y ninja-build; else brew install ninja; fi\n"
        << "          fi\n";
    if (std::find(platforms.begin(), platforms.end(), "windows") != platforms.end()) {
        yml << "      - uses: ilammy/msvc-dev-cmd@v1\n"
            << "        if: runner.os == 'Windows'\n"
            << "        with:\n"
            << "          arch: x64\n";
    }
    if (use_vcpkg) {
        yml << "      - name: Cache vcpkg binaries\n"
            << "        uses: actions/cache@v4\n"
            << "        with:\n"
            << "          path: ${{ runner.temp }}/vcpkg-cache\n"
            << "          key: vcpkg-${{ matrix.triplet }}-${{ hashFiles('vcpkg.json') }}\n"
            << "      - name: Setup vcpkg\n"
            << "        shell: bash\n"
            << "        run: |\n"
            << "          mkdir -p \"$RUNNER_TEMP/vcpkg-cache\"\n"
            << "          echo \"VCPKG_DEFAULT_BINARY_CACHE=$RUNNER_TEMP/vcpkg-cache\" >> \"$GITHUB_ENV\"\n"
            << "          if [ -z \"${VCPKG_ROOT:-}\" ] || [ ! -f \"$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake\" ]; then\n"
            << "            git clone --filter=blob:none https://github.com/microsoft/vcpkg \"$RUNNER_TEMP/vcpkg\"\n"
            << "            export VCPKG_ROOT=\"$RUNNER_TEMP/vcpkg\"\n"
            << "            echo \"VCPKG_ROOT=$RUNNER_TEMP/vcpkg\" >> \"$GITHUB_ENV\"\n"
            << "          fi\n"
            << "          if [ ! -x \"$VCPKG_ROOT/vcpkg\" ] && [ ! -f \"$VCPKG_ROOT/vcpkg.exe\" ]; then\n"
            << "            if [ \"$RUNNER_OS\" = \"Windows\" ]; then\n"
            << "              \"$VCPKG_ROOT/bootstrap-vcpkg.bat\" -disableMetrics\n"
            << "            else\n"
            << "              \"$VCPKG_ROOT/bootstrap-vcpkg.sh\" -disableMetrics\n"
            << "            fi\n"
            << "          fi\n";
    }
    yml << "      - name: Configure\n"
        << "        shell: bash\n"
        << "        run: cmake --preset ${{ matrix.preset }}"
        << (use_vcpkg ? " -DVCPKG_TARGET_TRIPLET=${{ matrix.triplet }}\n" : "\n")
        << "      - name: Build\n"
        << "        shell: bash\n"
        << "        run: cmake --build --preset ${{ matrix.preset }} --parallel\n";
    if (run_tests) {
        yml << "      - name: Test\n"
            << "        shell: bash\n"
            << "        run: ctest --preset ${{ matrix.preset }} --output-on-failure\n";
    }
    if (install_check) {
        yml << "      - name: Install check\n"
            << "        shell: bash\n"
            << "        run: cmake --install build/${{ matrix.preset }} --prefix dist/${{ matrix.preset }}\n";
    }
    if (format_check) {
        yml << "\n  format:\n"
            << "    name: clang-format check\n"
            << "    runs-on: ubuntu-24.04\n"
            << "    steps:\n"
            << "      - uses: actions/checkout@v4\n"
            << "      - name: Install clang-format\n"
            << "        run: sudo apt-get update && sudo apt-get install -y clang-format\n"
            << "      - name: Verify C++ formatting\n"
            << "        run: |\n"
            << "          dirs=()\n"
            << "          for d in src include apps libraries tests; do\n"
            << "            [ -d \"$d\" ] && dirs+=(\"$d\")\n"
            << "          done\n"
            << "          if [ \"${#dirs[@]}\" -gt 0 ]; then\n"
            << "            find \"${dirs[@]}\" -type f \\( -name '*.h' -o -name '*.hh' -o -name '*.hpp' -o -name '*.hxx' -o -name '*.tpp' -o -name '*.inl' -o -name '*.ipp' -o -name '*.c' -o -name '*.cc' -o -name '*.cpp' -o -name '*.cxx' \\) -print0 | xargs -0 -r clang-format --dry-run --Werror\n"
            << "          fi\n";
    }

    record_changed_file(clean_out_rel);
    std::cout << (dry_run ? "[dry-run] " : "") << "write  " << clean_out_rel << '\n';
    if (dry_run) return;
    if (out_path.has_parent_path()) fs::create_directories(out_path.parent_path());
    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
    if (!out) throw CmintError(ErrorCode::IoError, "Cannot write workflow file: " + out_path.string());
    out << yml.str();
    out.close();
    if (!out) throw CmintError(ErrorCode::IoError, "Write failed: " + out_path.string());
}
}
