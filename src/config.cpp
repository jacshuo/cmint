#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <iostream>
#include <regex>
#include <set>
#include <stdexcept>

namespace cmint {
std::string trim(std::string text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "";
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

std::vector<std::string> split(const std::string& text, char delimiter) {
    std::vector<std::string> result;
    std::size_t offset = 0;
    while (offset < text.size()) {
        const auto end = text.find(delimiter, offset);
        auto item = trim(text.substr(offset, end == std::string::npos ? end : end - offset));
        if (!item.empty()) result.push_back(item);
        if (end == std::string::npos) break;
        offset = end + 1;
    }
    return result;
}

std::string json_text(const Json& value) { return value.dump(2) + "\n"; }

Json default_config(const std::string& name) {
    auto ns = name;
    std::replace(ns.begin(), ns.end(), '-', '_');
    return {{"schema", 2}, {"name", name}, {"namespace", ns}, {"version", "0.1.0"},
        {"layout", "workspace"}, {"standard", 23}, {"libraryType", "STATIC"},
        {"apps", Json::array({name})}, {"tests", false}, {"vcpkg", false},
        {"baseline", ""}, {"dependencies", Json::array()},
        {"headerExtension", "hxx"}, {"sourceExtension", "cxx"}, {"headerGuard", "guard"}};
}

namespace {
std::string extension(const Json& c, const char* key, const char* legacy,
                      const std::set<std::string>& supported) {
    auto value = c.value(key, std::string(legacy));
    if (value.starts_with('.')) value.erase(0, 1);
    if (!supported.contains(value))
        throw CmintError(ErrorCode::ValidationError, std::string("Unsupported ") + key + ": " + value);
    return "." + value;
}
}

std::string header_extension(const Json& c) {
    return extension(c, "headerExtension", "hpp", {"h", "hh", "hpp", "hxx"});
}

std::string source_extension(const Json& c) {
    return extension(c, "sourceExtension", "cpp", {"cc", "cpp", "cxx"});
}

std::string header_guard(const Json& c) {
    const auto value = c.value("headerGuard", std::string("guard"));
    if (value != "guard" && value != "pragma")
        throw CmintError(ErrorCode::ValidationError,
                         "Unsupported headerGuard: " + value + " (expected guard or pragma)");
    return value;
}

std::optional<std::pair<std::string, std::string>> known_dependency_mapping(const std::string& port) {
    static const std::map<std::string, std::pair<std::string, std::string>> known{
        {"fmt", {"fmt", "fmt::fmt"}},
        {"spdlog", {"spdlog", "spdlog::spdlog"}},
        {"nlohmann-json", {"nlohmann_json", "nlohmann_json::nlohmann_json"}},
        {"cli11", {"CLI11", "CLI11::CLI11"}},
        {"catch2", {"Catch2", "Catch2::Catch2WithMain"}},
        {"utfcpp", {"utf8cpp", "utf8cpp::utf8cpp"}},
        {"gtest", {"GTest", "GTest::gtest,GTest::gtest_main"}},
        {"benchmark", {"benchmark", "benchmark::benchmark"}},
        {"yaml-cpp", {"yaml-cpp", "yaml-cpp::yaml-cpp"}},
        {"tomlplusplus", {"tomlplusplus", "tomlplusplus::tomlplusplus"}},
        {"magic-enum", {"magic_enum", "magic_enum::magic_enum"}},
        {"asio", {"asio", "asio::asio"}},
        {"entt", {"EnTT", "EnTT::EnTT"}},
        {"glm", {"glm", "glm::glm"}},
        {"glfw3", {"glfw3", "glfw"}},
        {"sdl2", {"SDL2", "SDL2::SDL2"}},
        {"sdl3", {"SDL3", "SDL3::SDL3"}},
        {"imgui", {"imgui", "imgui::imgui"}},
        {"sqlite3", {"unofficial-sqlite3", "unofficial::sqlite3::sqlite3"}},
        {"curl", {"CURL", "CURL::libcurl"}},
        {"protobuf", {"protobuf", "protobuf::libprotobuf"}}
    };
    const auto found = known.find(port);
    if (found == known.end()) return std::nullopt;
    return found->second;
}

Json dependency(const std::string& port, const std::string& package,
                const std::string& targets, const std::string& scope, const std::string& mode) {
    std::string name = trim(port);
    std::vector<std::string> features;
    const auto open = name.find('[');
    if (open != std::string::npos) {
        if (name.back() != ']')
            throw CmintError(ErrorCode::ValidationError, "Expected port[feature1,feature2]");
        features = split(name.substr(open + 1, name.size() - open - 2), ',');
        name = trim(name.substr(0, open));
    }
    const auto known = known_dependency_mapping(name);
    auto cmake_package = trim(package);
    auto cmake_targets = targets;
    if (cmake_package.empty()) {
        if (!known) throw CmintError(ErrorCode::ValidationError,
            "Unknown CMake mapping for " + name +
            ". Supply --package and --targets from the port's usage file, or --package - for manifest-only.");
        cmake_package = known->first;
        if (cmake_targets.empty()) cmake_targets = known->second;
    }
    if (cmake_targets.empty()) {
        if (known && known->first == cmake_package)
            cmake_targets = known->second;
    }
    if (cmake_package == "-") cmake_package.clear();
    return {{"port", name}, {"features", features}, {"defaultFeatures", true},
        {"package", cmake_package}, {"targets", split(cmake_targets, ',')}, {"scope", scope}, {"mode", mode}};
}

void validate_config(const Json& c) {
    auto require = [](bool condition, const std::string& message) {
        if (!condition) throw CmintError(ErrorCode::ValidationError, message);
    };
    require(c.at("schema") == 2, "Unsupported project schema; create a project with this version of cmint");
    (void)header_extension(c);
    (void)source_extension(c);
    (void)header_guard(c);
    static const std::regex name_re("[a-z][a-z0-9]*([-_][a-z0-9]+)*");
    static const std::regex identifier_re("[a-z][a-z0-9_]*");
    static const std::regex port_name_re("[a-z0-9]+(-[a-z0-9]+)*");
    static const std::regex cmake_name_re("[A-Za-z][A-Za-z0-9_.+-]*");
    static const std::regex target_name_re("[A-Za-z_][A-Za-z0-9_.+-]*(::[A-Za-z0-9_.+-]+)*");
    static const std::regex version_re("[0-9]+\\.[0-9]+\\.[0-9]+");
    static const std::regex sha_re("[0-9a-f]{40}");

    const auto project = c.at("name").get<std::string>();
    const auto ns = c.at("namespace").get<std::string>();
    require(std::regex_match(project, name_re),
            "Project name: use lowercase letters, digits, '-' or '_'; start with a letter");
    require(std::regex_match(ns, identifier_re) && ns.find("__") == std::string::npos,
            "Namespace: use lowercase letters, digits and single underscores; start with a letter");
    require(!detail::cpp_keywords().contains(ns), "Namespace is a C++ keyword or reserved namespace");
    require(std::regex_match(c.at("version").get<std::string>(), version_re),
            "Version must be major.minor.patch");
    const auto layout = c.at("layout").get<std::string>();
    require(layout == "app" || layout == "workspace" || layout == "library",
            "Layout must be app, workspace or library");
    const auto standard = c.at("standard").get<int>();
    require(standard == 17 || standard == 20 || standard == 23, "Standard must be 17, 20 or 23");
    require(c.at("libraryType") == "STATIC" || c.at("libraryType") == "SHARED",
            "Library type must be STATIC or SHARED");
    require(c.at("apps").is_array(), "apps must be an array");
    if (!c.contains("targets")) {
        require(layout != "app" || c.at("apps").size() == 1, "App layout requires exactly one executable");
        require(layout != "library" || c.at("apps").empty(), "Library layout cannot contain executables");
        require(layout != "workspace" || !c.at("apps").empty(), "Workspace layout requires at least one executable");
    }
    std::set<std::string> app_names;
    const auto& reserved = detail::reserved_target_and_device_names();
    require(!reserved.contains(project) && !reserved.contains(ns), "Reserved project/namespace name");
    for (const auto& app : c.at("apps")) {
        const auto value = app.get<std::string>();
        require(std::regex_match(value, name_re) && !reserved.contains(value) &&
                (layout == "app" || value != "core") &&
                value != ns + "_core" && value != ns + "_tests" &&
                app_names.insert(value).second, "Invalid, duplicate or reserved executable name: " + value);
    }
    require(c.at("tests").is_boolean() && c.at("vcpkg").is_boolean(), "tests and vcpkg must be booleans");
    const auto baseline = c.at("baseline").get<std::string>();
    require(baseline.empty() || std::regex_match(baseline, sha_re),
            "vcpkg baseline must be a full lowercase 40-character Git commit SHA");
    require(c.at("dependencies").is_array(), "dependencies must be an array");
    require(c.at("vcpkg").get<bool>() || c.at("dependencies").empty(), "Dependencies require vcpkg=true");
    std::set<std::string> ports;
    std::set<std::string> all_imported_targets;
    std::map<std::string, std::string> package_modes;
    for (const auto& dep : c.at("dependencies")) {
        const auto port = dep.at("port").get<std::string>();
        require(std::regex_match(port, port_name_re) && ports.insert(port).second,
                "Invalid or duplicate vcpkg port: " + port);
        require(dep.at("features").is_array() && dep.at("targets").is_array(),
                "Dependency features and targets must be arrays");
        std::set<std::string> seen_features;
        for (const auto& feature : dep.at("features")) {
            const auto feat = feature.get<std::string>();
            require(std::regex_match(feat, port_name_re) && seen_features.insert(feat).second,
                    "Invalid or duplicate vcpkg feature: " + feat);
        }
        require(dep.at("defaultFeatures").is_boolean(), "defaultFeatures must be boolean");
        const auto package = dep.at("package").get<std::string>();
        const auto mode = dep.value("mode", "CONFIG");
        require(mode == "CONFIG" || mode == "MODULE", "Dependency mode must be CONFIG or MODULE");
        require(package.empty() || std::regex_match(package, cmake_name_re), "Invalid CMake package name");
        if (!package.empty()) {
            const auto [it, inserted] = package_modes.emplace(package, mode);
            require(inserted || it->second == mode,
                    "Conflicting find modes for CMake package: " + package);
        }
        require(!package.empty() || dep.at("targets").empty(), "Manifest-only dependencies cannot specify CMake targets");
        require(package.empty() || !dep.at("targets").empty(), "Supply at least one imported CMake target");
        std::set<std::string> seen_targets;
        for (const auto& target : dep.at("targets")) {
            const auto t = target.get<std::string>();
            require(std::regex_match(t, target_name_re) && !detail::is_cmake_link_keyword(t),
                    "Invalid CMake imported target: " + t);
            require(seen_targets.insert(t).second,
                    "Duplicate CMake imported target: " + t);
            if (!all_imported_targets.insert(t).second)
                throw CmintError(ErrorCode::Conflict,
                                 "Duplicate CMake imported target across dependencies: " + t);
        }
        const auto scope = dep.at("scope").get<std::string>();
        require(scope == "PUBLIC" || scope == "PRIVATE", "Dependency scope must be PUBLIC or PRIVATE");
    }
    if (c.contains("targets")) validate_structure(c);
}

std::string prompt(const std::string& label, const std::string& fallback,
                   const std::string& description) {
    if (is_json_mode())
        throw CmintError(ErrorCode::ValidationError,
                         "Interactive input is disabled in --json mode; pass --yes and required options.");
    if (terminal::use_tui()) {
        return tui::tui_prompt(label, fallback, {}, description);
    }
    if (!description.empty()) {
        std::cout << "  " << terminal::color(terminal::muted) << description
                  << terminal::color(terminal::reset) << '\n';
    }
    std::cout << "  " << label;
    if (!fallback.empty()) {
        std::cout << " " << terminal::color(terminal::accent) << '[' << fallback << ']'
                  << terminal::color(terminal::reset);
    }
    std::cout << ": " << std::flush;
    std::string answer;
    if (!std::getline(std::cin, answer)) throw InputCancelled("Input ended; operation cancelled");
    answer = trim(answer);
    if (answer == "q") throw InputCancelled("Cancelled; project unchanged");
    return answer.empty() ? fallback : answer;
}

bool confirm(const std::string& label, bool fallback,
             const std::string& description, bool danger) {
    if (is_json_mode())
        throw CmintError(ErrorCode::ValidationError,
                         "Interactive input is disabled in --json mode; pass --yes and required options.");
    if (terminal::use_tui()) {
        return tui::tui_confirm(label, fallback, description, danger);
    }
    if (!description.empty()) {
        if (danger) {
            std::cout << "  " << terminal::color(terminal::warning) << terminal::icon_warn() << " "
                      << description << terminal::color(terminal::reset) << '\n';
        } else {
            std::cout << "  " << terminal::color(terminal::muted) << description
                      << terminal::color(terminal::reset) << '\n';
        }
    }
    for (;;) {
        const auto raw = prompt(label + " (y/n; q cancels)", fallback ? "y" : "n");
        const auto answer = detail::to_lower_copy(raw);
        if (answer == "y" || answer == "yes") return true;
        if (answer == "n" || answer == "no") return false;
        std::cout << "  " << terminal::color(terminal::warning) << "Please enter y or n (case-insensitive)."
                  << terminal::color(terminal::reset) << '\n';
    }
}

namespace {
void unlink_all_vcpkg_dependencies(Json& c) {
    std::set<std::string> vendor_targets;
    for (const auto& v : c.value("vendors", Json::array())) {
        if (v.contains("cmakeTarget")) vendor_targets.insert(v.at("cmakeTarget").get<std::string>());
    }
    std::set<std::string> dep_targets;
    for (const auto& dep : c.value("dependencies", Json::array())) {
        for (const auto& imported : dep.value("targets", Json::array())) {
            const auto name = imported.get<std::string>();
            if (!vendor_targets.contains(name)) dep_targets.insert(name);
        }
    }
    if (c.contains("targets")) {
        for (auto& t : c["targets"]) {
            if (t.contains("links") && t.at("links").is_array()) {
                auto& links = t["links"];
                links.erase(std::remove_if(links.begin(), links.end(), [&](const Json& item) {
                    return dep_targets.contains(item.get<std::string>());
                }), links.end());
            }
            if (t.contains("linkScopes") && t.at("linkScopes").is_object()) {
                for (const auto& dt : dep_targets) t["linkScopes"].erase(dt);
            }
        }
    }
    if (c.contains("kits")) {
        for (auto& k : c["kits"]) k.erase("packages");
    }
    c["dependencies"] = Json::array();
}

Json wizard_once(Json c, bool editing) {
    const auto text_field = [&](const std::string& key, const std::string& title) {
        return input_value(title, c.at(key), {}, [&](const std::string& value) {
            auto next = default_config("probe");
            next[key] = value;
            validate_config(next);
        });
    };
    const auto section = [](const char* title) {
        std::cout << '\n' << terminal::color(terminal::heading) << title
                  << terminal::color(terminal::reset) << '\n';
    };
    section(editing ? "Edit project" : "Create project");
    std::cout << "  Enter accepts the default in [brackets]; q cancels at any prompt.\n";
    const auto level_name = input_value(
        "Wizard level", "Standard", {"Quick start", "Standard", "Advanced"}, {}, false, std::nullopt, false,
        {{"Quick start", "Project and executable names"},
         {"Standard", "Layout, extensions, header guard, C++ standard, tests and dependencies"},
         {"Advanced", "Also set the version and vcpkg baseline"}});
    const int level = level_name == "Quick start" ? 1 : (level_name == "Standard" ? 2 : 3);
    section("Project");
    const auto old_name = c.at("name").get<std::string>();
    c["name"] = text_field("name", "Project name (lowercase, digits, '-' or '_')");
    if (!editing) {
        if (c.at("namespace") == default_config(old_name).at("namespace"))
            c["namespace"] = default_config(c.at("name"))["namespace"];
        if (c.at("apps") == Json::array({old_name})) c["apps"] = Json::array({c.at("name")});
    }
    if (level >= 2 && !editing) {
        c["layout"] = input_value("Layout", c.at("layout"), {"workspace", "library", "app"},
                                  {}, false, std::nullopt, false,
                                  {{"workspace", "Workspace: libraries/core + apps/ + tests/ (best for multi-target apps)"},
                                   {"library", "Single library at repository root (include/ + src/ + tests/)"},
                                   {"app", "Single executable at repository root (src/main.* only)"}},
                                  "Choose how source directories and CMake targets are organized. Cannot be changed after creation.");
        if (c.at("layout") == "library") c["apps"] = Json::array();
        else if (c.at("apps").empty() || (c.at("layout") == "app" && c.at("apps").size() != 1))
            c["apps"] = Json::array({c.at("name")});
        c["namespace"] = text_field("namespace", "Public C++ namespace");
    }
    if (c.at("layout") != "library") {
        std::string apps;
        for (const auto& app : c.at("apps")) {
            if (!apps.empty()) apps += ',';
            apps += app.get<std::string>();
        }
        if (apps.empty()) apps = c.at("name");
        c["apps"] = split(input_value("Executable names (comma-separated; app layout accepts one)", apps, {},
            [&](const std::string& value) {
                auto next = editing ? c : default_config(c.at("name").get<std::string>());
                next["namespace"] = c.at("namespace");
                next["layout"] = c.at("layout");
                next["apps"] = split(value, ',');
                if (editing) reconcile_structure(next);
                validate_config(next);
            }), ',');
    } else {
        c["apps"] = Json::array();
    }
    bool prompted_header_guard = false;
    if (!editing) {
        for (const auto* key : {"headerExtension", "sourceExtension"}) {
            const bool header = std::string(key) == "headerExtension";
            if (c.contains(key)) {
                auto value = c.at(key).get<std::string>();
                if (value.starts_with('.')) value.erase(0, 1);
                c[key] = input_value(header ? "Header extension" : "Implementation extension",
                    header ? "hxx" : "cxx", header ? std::vector<std::string>{"h", "hh", "hpp", "hxx"} :
                                                    std::vector<std::string>{"cc", "cpp", "cxx"},
                    {}, false, value);
            }
        }
        if (level >= 2) {
            section("Source file extensions");
            const auto current = header_extension(c).substr(1) + "/" + source_extension(c).substr(1);
            auto pairs = std::vector<std::string>{"hxx/cxx", "hpp/cpp", "h/cc", "hh/cc", "custom"};
            if (std::find(pairs.begin(), pairs.end(), current) == pairs.end()) pairs.push_back(current);
            const auto pair = input_value("Extensions", current, pairs);
            if (pair == "custom") {
                c["headerExtension"] = input_value("Header extension", header_extension(c).substr(1),
                                                   {"h", "hh", "hpp", "hxx"});
                c["sourceExtension"] = input_value("Implementation extension", source_extension(c).substr(1),
                                                   {"cc", "cpp", "cxx"});
            } else {
                const auto parts = split(pair, '/');
                c["headerExtension"] = parts[0];
                c["sourceExtension"] = parts[1];
            }
        }
        (void)header_extension(c);
        (void)source_extension(c);
        if (c.contains("headerGuard")) {
            const auto value = c.at("headerGuard").get<std::string>();
            if (value != "guard" && value != "pragma") {
                c["headerGuard"] = input_value("Header guard style", "guard", {"guard", "pragma"},
                                               {}, false, value, false,
                                               {{"guard", "Standard #ifndef/#define include guards"},
                                                {"pragma", "#pragma once"}});
                prompted_header_guard = true;
            }
        }
        (void)header_guard(c);
    }
    if (level >= 2 && !prompted_header_guard) {
        c["headerGuard"] = input_value("Header guard style", header_guard(c), {"guard", "pragma"},
                                       {}, false, std::nullopt, false,
                                       {{"guard", "Standard #ifndef/#define include guards"},
                                        {"pragma", "#pragma once"}});
    }
    if (level >= 2) {
        section("Build and dependencies");
        const auto standard = input_value("C++ standard", std::to_string(c.at("standard").get<int>()),
                                          {"17", "20", "23"}, {}, false, std::nullopt, false,
                                          {{"17", "Broadest compiler compatibility (std::optional, std::string_view)"},
                                           {"20", "Concepts, ranges, std::span, std::format"},
                                           {"23", "Latest standard (std::expected, std::print, deducing this)"}},
                                          "Controls target_compile_features(cxx_std_XX) for all targets.");
        c["standard"] = std::stoi(standard);
        if (c.at("layout") != "app")
            c["libraryType"] = input_value("Core library type", c.at("libraryType"), {"STATIC", "SHARED"},
                                           {}, false, std::nullopt, false,
                                           {{"STATIC", "Linked directly into executables; simpler distribution"},
                                            {"SHARED", "Builds DLL/.dylib/.so with automatic export macros & runtime copy"}},
                                           "Determines how libraries/core is built and linked.");
        c["tests"] = confirm("Include optional CTest smoke test (no test framework)", c.at("tests"),
                             "Adds a minimal smoke test under tests/ wired into CTest so `cmint test` works immediately.");
        c["vcpkg"] = confirm("Enable vcpkg manifest dependencies", c.at("vcpkg"),
                             "Generates vcpkg.json and configures the CMake vcpkg toolchain (requires VCPKG_ROOT to build).");
        if (c.at("vcpkg").get<bool>()) {
            std::cout << "  Ports link to the core library (or the executable in app layout).\n"
                         "  CMake package/target names can differ from vcpkg port names.\n"
                         "  Use 'cmint deps --help' to manage dependencies later.\n";
            while (confirm("Add a dependency", false)) {
                for (;;) {
                    const auto port = prompt("vcpkg port, optionally with features, e.g. fmt or spdlog[fmt]", "");
                    const auto package = prompt("CMake package (auto = known mapping; '-' = manifest only)", "auto");
                    const auto targets = package == "-" ? "" :
                        prompt("Imported targets, comma-separated (empty = known mapping)", "");
                    const auto mode = package == "-" ? "CONFIG" :
                        input_value("CMake find mode (see the port's usage)", "CONFIG", {"CONFIG", "MODULE"});
                    const auto scope = input_value("Link visibility", "PRIVATE", {"PRIVATE", "PUBLIC"});
                    try {
                        auto next = c;
                        const auto dep = dependency(port, package == "auto" ? "" : package, targets, scope, mode);
                        next["dependencies"].push_back(dep);
                        if (editing) {
                            reconcile_structure(next);
                            if (!dep.at("targets").empty() && next.contains("targets") && !next.at("targets").empty()) {
                                auto& primary = next["targets"][0];
                                const auto effective_scope = primary.at("kind") == "EXECUTABLE" ? "PRIVATE" : scope;
                                for (const auto& imported : dep.at("targets")) {
                                    if (std::find(primary["links"].begin(), primary["links"].end(), imported) ==
                                        primary["links"].end()) {
                                        primary["links"].push_back(imported);
                                    }
                                    if (primary.at("kind") != "INTERFACE") {
                                        primary["linkScopes"][imported.get<std::string>()] = effective_scope;
                                    }
                                }
                            }
                        }
                        validate_config(next);
                        c = std::move(next);
                        break;
                    } catch (const std::runtime_error& error) {
                        std::cout << "  Error: " << error.what() << "\n  Re-enter the dependency; q cancels.\n";
                    }
                }
            }
        } else if (!c.at("dependencies").empty()) {
            if (!confirm("Disabling vcpkg requires removing all dependency mappings. Continue", false,
                         "All entries in vcpkg.json and their target/kit link references will be deleted. You can re-add them later or restore via Git.",
                         true))
                throw InputCancelled("Cancelled; project unchanged");
            unlink_all_vcpkg_dependencies(c);
        }
    }
    if (level == 3) {
        section("Version and reproducibility");
        c["version"] = text_field("version", "Project version (major.minor.patch)");
        if (c.at("vcpkg").get<bool>()) {
            const auto baseline = input_value("vcpkg baseline SHA (optional; '-' clears)", c.at("baseline"), {},
                [&](const std::string& value) {
                    auto next = default_config("probe");
                    next["baseline"] = value == "-" ? "" : value;
                    validate_config(next);
                });
            c["baseline"] = baseline == "-" ? "" : baseline;
        }
    }
    if (editing) reconcile_structure(c);
    validate_config(c);
    return c;
}
}

Json wizard(Json c, bool editing) {
    for (;;) {
        try {
            return wizard_once(c, editing);
        } catch (const InputCancelled&) {
            throw;
        } catch (const std::runtime_error& error) {
            std::cout << "  Error: " << error.what() << "\n  Re-enter project settings; q cancels.\n";
        }
    }
}
}
