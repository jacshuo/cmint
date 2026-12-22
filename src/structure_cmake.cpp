#include "structure_internal.hpp"
#include "vendor_internal.hpp"

#include <algorithm>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace cmint {
namespace {

std::string target_sources(const Json& c, const std::string& name) {
    std::string result;
    for (const auto& file : c.at("files"))
        if (file.at("target") == name)
            result += "\n    \"${PROJECT_SOURCE_DIR}/" +
                      detail::escape_cmake_literal(file.at("path").get<std::string>()) + "\"";
    return result;
}

} // namespace

Files render_structure(const Json& c) {
    using namespace structure_detail;
    using detail::upper_copy;
    validate_structure(c);
    Files files;
    std::ostringstream root;
    root << managed_banner << "cmake_minimum_required(VERSION 3.28)\n"
         << "project(" << c.at("name").get<std::string>()
         << " VERSION " << c.at("version").get<std::string>() << " LANGUAGES CXX)\n\n"
         << "include(GNUInstallDirs)\n"
         << "include(CMakePackageConfigHelpers)\n"
         << "set(CMAKE_EXPORT_COMPILE_COMMANDS ON)\n\n"
         << "# --- Output directories & RPATH (top-level only to avoid clobbering parent projects) ---\n"
         << "if(PROJECT_IS_TOP_LEVEL)\n"
         << "    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY \"${CMAKE_BINARY_DIR}/bin\")\n"
         << "    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY \"${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR}\")\n"
         << "    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY \"${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR}\")\n"
         << "    if(APPLE)\n"
         << "        set(CMAKE_INSTALL_RPATH \"@loader_path/../${CMAKE_INSTALL_LIBDIR}\")\n"
         << "    elseif(UNIX)\n"
         << "        set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)\n"
         << "        set(CMAKE_INSTALL_RPATH \"$ORIGIN/../${CMAKE_INSTALL_LIBDIR}\")\n"
         << "    endif()\n"
         << "    option(BUILD_TESTING \"Build tests\" " << (c.at("tests").get<bool>() ? "ON" : "OFF") << ")\n"
         << "endif()\n\n"
         << "# --- Project options & dependencies ---\n"
         << "include(.cmint/cmake/ProjectOptions.cmake)\n"
         << "include(.cmint/cmake/Dependencies.cmake)\n";
    if (!c.value("vendors", Json::array()).empty()) {
        root << "include(.cmint/cmake/Vendors.cmake)\n";
    }
    root << "\n# --- Targets ---\n";

    const auto ns = c.at("namespace").get<std::string>();
    std::string package = std::string(managed_banner) + "@PACKAGE_INIT@\ninclude(CMakeFindDependencyMacro)\n";
    std::set<std::string> packages;
    for (const auto& dep : c.at("dependencies")) {
        const auto p = dep.at("package").get<std::string>();
        const auto exported = std::any_of(c.at("targets").begin(), c.at("targets").end(), [&](const Json& t) {
            if (t.at("kind") == "EXECUTABLE") return false;
            return std::any_of(dep.at("targets").begin(), dep.at("targets").end(), [&](const Json& imported) {
                if (std::find(t.at("links").begin(), t.at("links").end(), imported) == t.at("links").end()) return false;
                return t.at("kind") == "STATIC" || t.at("kind") == "INTERFACE" ||
                       t.at("linkScopes").value(imported.get<std::string>(), "PUBLIC") == "PUBLIC";
            });
        });
        if (exported && !p.empty() && packages.insert(p).second)
            package += "find_dependency(" + p + " " + dep.value("mode", "CONFIG") + ")\n";
    }
    std::set<std::string> cmake_vendor_targets;
    std::set<std::string> exported_vendor_pkgs;
    std::set<std::string> exported_vendor_imported;
    for (const auto& v : c.value("vendors", Json::array())) {
        const auto vtype = v.at("type").get<std::string>();
        const auto ctarget = v.at("cmakeTarget").get<std::string>();
        if (vtype == "CMAKE") cmake_vendor_targets.insert(ctarget);
        const bool exported = std::any_of(c.at("targets").begin(), c.at("targets").end(), [&](const Json& t) {
            if (t.at("kind") == "EXECUTABLE" || t.value("test", false)) return false;
            if (std::find(t.at("links").begin(), t.at("links").end(), ctarget) == t.at("links").end()) return false;
            return t.at("kind") == "STATIC" || t.at("kind") == "INTERFACE" ||
                   t.at("linkScopes").value(ctarget, "PUBLIC") == "PUBLIC";
        });
        if (!exported) continue;
        if (vtype == "PREFIX") {
            const auto p = v.value("package", std::string());
            if (!p.empty() && exported_vendor_pkgs.insert(p).second) {
                const auto cp = vendor_detail::parse_conditioned_path(v.value("prefixDir", std::string()));
                std::ostringstream guard;
                if (!cp.platform.empty()) vendor_detail::emit_platform_guard_begin(guard, cp.platform);
                guard << (cp.platform.empty() ? "" : "    ")
                      << "find_dependency(" << p << " " << v.value("mode", "CONFIG") << ")\n";
                if (!cp.platform.empty()) guard << "endif()\n";
                package += guard.str();
            }
        } else if (vtype == "SHARED" || vtype == "STATIC" || vtype == "INTERFACE") {
            if (exported_vendor_imported.insert(ctarget).second) {
                package += "if(NOT TARGET " + ctarget + ")\n"
                           "    add_library(" + ctarget + " INTERFACE IMPORTED)\n"
                           "endif()\n";
            }
        }
    }

    bool libraries = false;
    std::string test_targets;
    for (const auto& t : c.at("targets")) {
        const auto n = t.at("name").get<std::string>();
        const auto cm_name = detail::cmake_target_name(c, t);
        const auto kind = t.at("kind").get<std::string>();
        const auto library = kind != "EXECUTABLE";
        const auto header_only = kind == "INTERFACE";
        const auto alias = n;
        const auto location = "cmake/targets/" + n + ".cmake";
        if (t.value("test", false)) {
            test_targets += "include(.cmint/" + location + ")\n";
        } else {
            if (!library) root << "if(PROJECT_IS_TOP_LEVEL)\n    ";
            root << "include(.cmint/" << location << ")\n";
            if (!library) root << "endif()\n";
        }

        std::ostringstream out;
        out << managed_banner;
        out << "# Target: " << n << " (" << kind << ")";
        if (library) out << "  |  CMake: " << cm_name << "  |  Alias: " << ns << "::" << alias;
        out << "\n\n";
        if (header_only) {
            out << "add_library(" << cm_name << " INTERFACE)\n";
            out << "target_compile_features(" << cm_name << " INTERFACE cxx_std_"
                << c.at("standard").get<int>() << ")\n";
        } else {
            if (library)
                out << "add_library(" << cm_name << " " << kind;
            else
                out << "add_executable(" << cm_name;
            out << target_sources(c, n) << ")\n\n";
            out << "target_compile_features(" << cm_name << (library ? " PUBLIC" : " PRIVATE") << " cxx_std_"
                << c.at("standard").get<int>() << ")\ncmint_options(" << cm_name << ")\n";
        }

        for (const auto& link : t.at("links")) {
            const auto link_str = link.get<std::string>();
            const auto resolved_link = detail::cmake_target_name_by_logical(c, link_str);
            const auto scope = header_only
                ? std::string("INTERFACE")
                : t.at("linkScopes").value(link_str, library ? "PUBLIC" : "PRIVATE");
            const std::string link_expr = (library && !t.value("test", false) && cmake_vendor_targets.contains(link_str))
                ? ("$<BUILD_INTERFACE:" + resolved_link + ">")
                : resolved_link;
            out << "target_link_libraries(" << cm_name << " " << scope << " " << link_expr << ")\n";
        }

        const auto def_scopes = t.value("defineScopes", Json::object());
        for (const auto& def : t.value("defines", Json::array())) {
            const auto value = def.get<std::string>();
            const auto scope = header_only ? std::string("INTERFACE") : def_scopes.value(value, "PRIVATE");
            const auto parsed = parse_define(value, false);
            std::string expr = parsed.config.empty()
                ? detail::escape_cmake_literal(parsed.raw_def())
                : ("$<$<CONFIG:" + detail::cmake_config_name(parsed.config) + ">:" +
                   detail::escape_cmake_genex_payload(parsed.raw_def()) + ">");
            const auto emit_def = [&](const std::string& indent = "") {
                out << indent << "target_compile_definitions(" << cm_name << " " << scope << " \"" << expr << "\")\n";
            };
            if (parsed.platform.empty()) {
                emit_def();
            } else if (parsed.platform == "win") {
                out << "if(WIN32)\n";
                emit_def("    ");
                out << "endif()\n";
            } else if (parsed.platform == "macos") {
                out << "if(APPLE)\n";
                emit_def("    ");
                out << "endif()\n";
            } else if (parsed.platform == "linux") {
                out << "if(UNIX AND NOT APPLE)\n";
                emit_def("    ");
                out << "endif()\n";
            } else if (parsed.platform == "unix") {
                out << "if(UNIX)\n";
                emit_def("    ");
                out << "endif()\n";
            }
        }

        for (const auto& slib : t.value("systemLibs", Json::array())) {
            const auto raw = slib.get<std::string>();
            const auto scope = header_only ? std::string("INTERFACE") : std::string("PRIVATE");
            const auto colon = raw.find(':');
            const auto emit_link = [&](const std::string& lib_expr, const std::string& indent = "") {
                out << indent << "target_link_libraries(" << cm_name << " " << scope << " " << lib_expr << ")\n";
            };
            if (colon == std::string::npos) {
                emit_link(raw);
            } else {
                const auto plat = raw.substr(0, colon);
                const auto lib = raw.substr(colon + 1);
                if (plat == "win" || plat == "windows") {
                    out << "if(WIN32)\n";
                    emit_link(lib, "    ");
                    out << "endif()\n";
                } else if (plat == "macos" || plat == "darwin") {
                    out << "if(APPLE)\n";
                    emit_link(lib, "    ");
                    out << "endif()\n";
                } else if (plat == "framework") {
                    out << "if(APPLE)\n";
                    emit_link("\"-framework " + lib + "\"", "    ");
                    out << "endif()\n";
                } else if (plat == "linux") {
                    out << "if(UNIX AND NOT APPLE)\n";
                    emit_link(lib, "    ");
                    out << "endif()\n";
                } else if (plat == "unix") {
                    out << "if(UNIX)\n";
                    emit_link(lib, "    ");
                    out << "endif()\n";
                }
            }
        }

        if (!header_only && t.value("warningsAsErrors", false)) {
            out << "if(MSVC)\n    target_compile_options(" << cm_name << " PRIVATE /WX)\n"
                << "elseif(CMAKE_CXX_COMPILER_ID MATCHES \"GNU|Clang\")\n    target_compile_options("
                << cm_name << " PRIVATE -Werror)\nendif()\n";
        }
        if (!header_only && t.value("unityBuild", false)) {
            out << "set_target_properties(" << cm_name << " PROPERTIES UNITY_BUILD ON)\n";
        }
        if (kind == "EXECUTABLE" && t.value("gui", false)) {
            out << "set_target_properties(" << cm_name << " PROPERTIES WIN32_EXECUTABLE ON)\n";
        }
        if (!header_only && t.contains("exceptions") && !t.at("exceptions").get<bool>()) {
            out << "if(MSVC)\n"
                << "    target_compile_options(" << cm_name << " PRIVATE /EHs-c-)\n"
                << "    target_compile_definitions(" << cm_name << " PRIVATE _HAS_EXCEPTIONS=0)\n"
                << "elseif(CMAKE_CXX_COMPILER_ID MATCHES \"GNU|Clang\")\n"
                << "    target_compile_options(" << cm_name << " PRIVATE -fno-exceptions)\n"
                << "endif()\n";
        }
        if (!header_only && t.contains("rtti") && !t.at("rtti").get<bool>()) {
            out << "if(MSVC)\n"
                << "    target_compile_options(" << cm_name << " PRIVATE /GR-)\n"
                << "elseif(CMAKE_CXX_COMPILER_ID MATCHES \"GNU|Clang\")\n"
                << "    target_compile_options(" << cm_name << " PRIVATE -fno-rtti)\n"
                << "endif()\n";
        }
        if (!header_only && !t.value("pch", Json::array()).empty()) {
            out << "target_precompile_headers(" << cm_name << " PRIVATE";
            for (const auto& hdr : t.at("pch")) {
                const auto hval = trim(hdr.get<std::string>());
                if (hval.starts_with('<') && hval.ends_with('>')) {
                    out << "\n    \"" << detail::escape_cmake_literal(hval) << "\"";
                } else if (hval.size() >= 3 && hval.front() == '"' && hval.back() == '"') {
                    const auto inner = detail::normalize_clean_relative_path(hval.substr(1, hval.size() - 2));
                    out << "\n    \"${PROJECT_SOURCE_DIR}/" << detail::escape_cmake_literal(inner) << "\"";
                } else {
                    const auto clean = detail::normalize_clean_relative_path(hval);
                    out << "\n    \"${PROJECT_SOURCE_DIR}/" << detail::escape_cmake_literal(clean) << "\"";
                }
            }
            out << ")\n";
        }

        auto emit_conditioned_flag = [&](const std::string& cmake_cmd, const std::string& raw) {
            const auto scope = header_only ? std::string("INTERFACE") : std::string("PRIVATE");
            auto emit_line = [&](const std::string& flag, const std::string& indent = "") {
                out << indent << cmake_cmd << "(" << cm_name << " " << scope << " \""
                    << detail::escape_cmake_literal(flag) << "\")\n";
            };
            const auto colon = raw.find(':');
            if (colon == std::string::npos || raw.front() == '-' || raw.front() == '/') {
                emit_line(raw);
                return;
            }
            const auto cond = raw.substr(0, colon);
            const auto flag = raw.substr(colon + 1);
            if (cond == "win" || cond == "windows") {
                out << "if(WIN32)\n"; emit_line(flag, "    "); out << "endif()\n";
            } else if (cond == "macos" || cond == "darwin") {
                out << "if(APPLE)\n"; emit_line(flag, "    "); out << "endif()\n";
            } else if (cond == "linux") {
                out << "if(UNIX AND NOT APPLE)\n"; emit_line(flag, "    "); out << "endif()\n";
            } else if (cond == "unix") {
                out << "if(UNIX)\n"; emit_line(flag, "    "); out << "endif()\n";
            } else if (cond == "msvc") {
                out << "if(MSVC)\n"; emit_line(flag, "    "); out << "endif()\n";
            } else if (cond == "gcc") {
                out << "if(CMAKE_CXX_COMPILER_ID STREQUAL \"GNU\")\n"; emit_line(flag, "    "); out << "endif()\n";
            } else if (cond == "clang") {
                out << "if(CMAKE_CXX_COMPILER_ID MATCHES \"Clang\")\n"; emit_line(flag, "    "); out << "endif()\n";
            } else {
                emit_line(raw);
            }
        };
        for (const auto& opt : t.value("compileOptions", Json::array()))
            emit_conditioned_flag("target_compile_options", opt.get<std::string>());
        for (const auto& opt : t.value("linkOptions", Json::array()))
            emit_conditioned_flag("target_link_options", opt.get<std::string>());

        if (!header_only) {
            out << "target_include_directories(" << cm_name << " PRIVATE\n"
                << "    \"${PROJECT_SOURCE_DIR}/" << prefix(t) << "src\"";
            if (library) {
                out << "\n    \"${PROJECT_SOURCE_DIR}/" << prefix(t) << "src/internal\"";
            }
            out << ")\n";
        }
        if (library) {
            libraries = true;
            const auto version_rel = include_prefix(t) + "/version" + header_extension(c);
            const auto version_tmpl = "cmake/templates/" + n + "_version" + header_extension(c) + ".in";
            auto macro_prefix = include_prefix(t);
            std::replace(macro_prefix.begin(), macro_prefix.end(), '/', '_');
            macro_prefix = upper_copy(macro_prefix);
            const auto target_ns = t.at("namespace").get<std::string>();
            std::ostringstream ver_body;
            ver_body << "#define " << macro_prefix << "_VERSION_MAJOR @PROJECT_VERSION_MAJOR@\n"
                     << "#define " << macro_prefix << "_VERSION_MINOR @PROJECT_VERSION_MINOR@\n"
                     << "#define " << macro_prefix << "_VERSION_PATCH @PROJECT_VERSION_PATCH@\n"
                     << "#define " << macro_prefix << "_VERSION_STRING \"@PROJECT_VERSION@\"\n\n"
                     << "namespace " << target_ns << " {\n"
                     << "inline constexpr int version_major = @PROJECT_VERSION_MAJOR@;\n"
                     << "inline constexpr int version_minor = @PROJECT_VERSION_MINOR@;\n"
                     << "inline constexpr int version_patch = @PROJECT_VERSION_PATCH@;\n"
                     << "inline constexpr const char* version_string = \"@PROJECT_VERSION@\";\n"
                     << "}\n";
            std::string ver_header = "/* GENERATED BY cmint. DO NOT EDIT: changes will be overwritten. */\n";
            if (header_guard(c) == "pragma") {
                ver_header += "#pragma once\n\n" + ver_body.str();
            } else {
                const auto guard = source_guard("include/" + version_rel);
                ver_header += "#ifndef " + guard + "\n#define " + guard + "\n\n" + ver_body.str() +
                              "\n#endif // " + guard + "\n";
            }
            files[version_tmpl] = std::move(ver_header);

            out << "\nadd_library(" << ns << "::" << alias << " ALIAS " << cm_name << ")\n"
                << "configure_file(\n"
                << "    \"${PROJECT_SOURCE_DIR}/.cmint/" << version_tmpl << "\"\n"
                << "    \"${PROJECT_BINARY_DIR}/include/" << version_rel << "\"\n"
                << "    @ONLY)\n";
            if (header_only) {
                out << "set_target_properties(" << cm_name << " PROPERTIES EXPORT_NAME " << alias << ")\n"
                    << "target_include_directories(" << cm_name << " INTERFACE\n"
                    << "    \"$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/" << prefix(t) << "include>\"\n"
                    << "    \"$<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/include>\"\n"
                    << "    \"$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>\")\n"
                    << "install(TARGETS " << cm_name << " EXPORT " << ns << "Targets)\n";
            } else {
                out << "set_target_properties(" << cm_name << " PROPERTIES EXPORT_NAME " << alias
                    << " VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR} POSITION_INDEPENDENT_CODE "
                       "ON)\n"
                    << "include(GenerateExportHeader)\n"
                    << "generate_export_header(" << cm_name << " EXPORT_MACRO_NAME " << export_macro(t)
                    << " STATIC_DEFINE " << export_macro(t) << "_STATIC"
                    << " EXPORT_FILE_NAME \"${PROJECT_BINARY_DIR}/include/" << include_prefix(t)
                    << "/export" << header_extension(c) << "\")\n";
                if (kind == "STATIC")
                    out << "target_compile_definitions(" << cm_name << " PUBLIC " << export_macro(t) << "_STATIC)\n";
                out << "target_include_directories(" << cm_name << " PUBLIC\n"
                    << "    \"$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/" << prefix(t) << "include>\"\n"
                    << "    \"$<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/include>\"\n"
                    << "    \"$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>\")\n"
                    << "install(TARGETS " << cm_name << " EXPORT " << ns << "Targets\n"
                    << "    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}\n"
                    << "    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}\n"
                    << "    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})\n";
            }
            for (const auto& f : c.at("files")) {
                const auto p = f.at("path").get<std::string>();
                const auto include_root = prefix(t) + "include/";
                if (f.at("target") == n && f.at("visibility") == "public" && p.starts_with(include_root)) {
                    const auto parent =
                        fs::path(p.substr(include_root.size())).parent_path().generic_string();
                    out << "install(FILES \"${PROJECT_SOURCE_DIR}/" << detail::escape_cmake_literal(p)
                        << "\" DESTINATION \"${CMAKE_INSTALL_INCLUDEDIR}/" << detail::escape_cmake_literal(parent)
                        << "\")\n";
                }
            }
            if (!header_only) {
                out << "install(FILES \"${PROJECT_BINARY_DIR}/include/" << include_prefix(t)
                    << "/export" << header_extension(c) << "\" DESTINATION \"${CMAKE_INSTALL_INCLUDEDIR}/"
                    << include_prefix(t) << "\")\n";
            }
            out << "install(FILES \"${PROJECT_BINARY_DIR}/include/" << version_rel
                << "\" DESTINATION \"${CMAKE_INSTALL_INCLUDEDIR}/" << include_prefix(t) << "\")\n";
        } else if (!t.value("test", false)) {
            out << "install(TARGETS " << cm_name << " RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})\n";
        }
        files[location] = out.str();
    }

    if (libraries) {
        package += "include(\"${CMAKE_CURRENT_LIST_DIR}/" + ns + "Targets.cmake\")\n";
        files["cmake/PackageConfig.cmake.in"] = package;
        root << "\n# --- Install & Package Config ---\n"
             << "set(_package_dir \"${CMAKE_INSTALL_LIBDIR}/cmake/" << ns << "\")\n"
             << "configure_package_config_file(.cmint/cmake/PackageConfig.cmake.in \"${PROJECT_BINARY_DIR}/"
             << ns << "Config.cmake\" INSTALL_DESTINATION \"${_package_dir}\")\n"
             << "write_basic_package_version_file(\"${PROJECT_BINARY_DIR}/" << ns
             << "ConfigVersion.cmake\" VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)\n"
             << "install(EXPORT " << ns << "Targets NAMESPACE " << ns
             << ":: DESTINATION \"${_package_dir}\")\n"
             << "install(FILES \"${PROJECT_BINARY_DIR}/" << ns << "Config.cmake\" \"${PROJECT_BINARY_DIR}/"
             << ns << "ConfigVersion.cmake\" DESTINATION \"${_package_dir}\")\n";
    }

    root << "\n# --- Testing ---\n"
         << "if(PROJECT_IS_TOP_LEVEL)\n";
    if (c.at("tests") == true) {
        root << "    include(CTest)\n    if(BUILD_TESTING)\n        include(.cmint/cmake/Tests.cmake)\n    "
                "endif()\n";
        std::string tests = std::string(managed_banner) + test_targets;
        for (const auto& test : c.value("testCases", Json::array())) {
            const auto name = test.at("name").get<std::string>();
            const auto owner = test.at("target").get<std::string>();
            const auto runner = test.at("runner").get<std::string>();
            const auto cm_owner = detail::cmake_target_name_by_logical(c, owner);
            const auto cm_runner = runner.empty() ? std::string{} : detail::cmake_target_name_by_logical(c, runner);
            if (!cm_runner.empty()) tests += "add_dependencies(" + cm_runner + " " + cm_owner + ")\n";
            tests += "add_test(NAME " + name + " COMMAND " + (cm_runner.empty() ? cm_owner : cm_runner);
            for (const auto& argument : test.at("arguments")) {
                // A leading newline in a bracket argument is discarded by CMake.
                tests += " " + detail::cmake_bracket_argument(argument.get<std::string>());
            }
            tests += ")\nset_tests_properties(" + name + " PROPERTIES TIMEOUT " +
                     std::to_string(test.at("timeout").get<int>()) + " DISABLED " +
                     (test.at("enabled") == true ? "FALSE" : "TRUE") + ")\n";
        }
        files["cmake/Tests.cmake"] = tests;
    }
    root << "endif()\n";

    // Generate runtime asset staging & install rules when any target declares assets.
    bool has_any_assets = false;
    for (const auto& t : c.at("targets"))
        if (!t.value("assets", Json::array()).empty()) has_any_assets = true;
    if (has_any_assets) {
        auto exe_depends_on = [&](const std::string& exe_name, const std::string& owner_name) {
            if (exe_name == owner_name) return true;
            std::set<std::string> visited;
            std::vector<std::string> stack{exe_name};
            while (!stack.empty()) {
                const auto cur = stack.back();
                stack.pop_back();
                if (!visited.insert(cur).second) continue;
                for (const auto& cand : c.at("targets")) {
                    if (cand.at("name") != cur) continue;
                    for (const auto& link : cand.at("links")) {
                        const auto lname = link.get<std::string>();
                        if (lname == owner_name) return true;
                        stack.push_back(lname);
                    }
                }
            }
            return false;
        };
        std::ostringstream assets_cmake;
        assets_cmake << managed_banner;
        std::set<std::string> installed_assets;
        for (const auto& owner_t : c.at("targets")) {
            const auto owner_name = owner_t.at("name").get<std::string>();
            const auto assets = owner_t.value("assets", Json::array());
            if (assets.empty()) continue;
            for (const auto& entry : assets) {
                const auto raw = trim(entry.get<std::string>());
                const auto colon = raw.find(':');
                const auto src_rel = detail::normalize_clean_relative_path(
                    colon == std::string::npos ? raw : raw.substr(0, colon));
                const auto dst_rel = colon == std::string::npos
                    ? fs::path(src_rel).filename().generic_string()
                    : detail::normalize_clean_relative_path(raw.substr(colon + 1));
                const auto src_esc = detail::escape_cmake_literal(src_rel);
                const auto dst_esc = detail::escape_cmake_literal(dst_rel);
                const auto dst_parent = fs::path(dst_rel).has_parent_path()
                    ? detail::escape_cmake_literal(fs::path(dst_rel).parent_path().generic_string())
                    : std::string();
                const auto src_expr = "${PROJECT_SOURCE_DIR}/" + src_esc;
                for (const auto& exe_t : c.at("targets")) {
                    if (exe_t.at("kind") != "EXECUTABLE") continue;
                    const auto exe_name = exe_t.at("name").get<std::string>();
                    if (!exe_depends_on(exe_name, owner_name)) continue;
                    assets_cmake
                        << "if(TARGET " << exe_name << " AND EXISTS \"" << src_expr << "\")\n"
                        << "    if(IS_DIRECTORY \"" << src_expr << "\")\n"
                        << "        add_custom_command(TARGET " << exe_name << " POST_BUILD\n"
                        << "            COMMAND ${CMAKE_COMMAND} -E copy_directory\n"
                        << "                \"" << src_expr << "\"\n"
                        << "                \"$<TARGET_FILE_DIR:" << exe_name << ">/" << dst_esc << "\"\n"
                        << "            VERBATIM)\n"
                        << "    else()\n"
                        << "        add_custom_command(TARGET " << exe_name << " POST_BUILD\n"
                        << "            COMMAND ${CMAKE_COMMAND} -E make_directory \"$<TARGET_FILE_DIR:" << exe_name << ">"
                        << (dst_parent.empty() ? "" : "/" + dst_parent) << "\"\n"
                        << "            COMMAND ${CMAKE_COMMAND} -E copy_if_different\n"
                        << "                \"" << src_expr << "\"\n"
                        << "                \"$<TARGET_FILE_DIR:" << exe_name << ">/" << dst_esc << "\"\n"
                        << "            VERBATIM)\n"
                        << "    endif()\n"
                        << "endif()\n";
                }
                const auto install_key = src_rel + "->" + dst_rel;
                if (installed_assets.insert(install_key).second) {
                    const auto src_fname = fs::path(src_rel).filename().generic_string();
                    const auto dst_fname = fs::path(dst_rel).filename().generic_string();
                    const std::string rename_clause = (dst_fname != src_fname)
                        ? (" RENAME \"" + detail::escape_cmake_literal(dst_fname) + "\"")
                        : std::string();
                    assets_cmake
                        << "if(PROJECT_IS_TOP_LEVEL AND EXISTS \"" << src_expr << "\")\n"
                        << "    if(IS_DIRECTORY \"" << src_expr << "\")\n"
                        << "        install(DIRECTORY \"" << src_expr << "/\" DESTINATION \"${CMAKE_INSTALL_BINDIR}/"
                        << dst_esc << "\")\n"
                        << "    else()\n"
                        << "        install(FILES \"" << src_expr << "\" DESTINATION \"${CMAKE_INSTALL_BINDIR}"
                        << (dst_parent.empty() ? "" : "/" + dst_parent) << "\"" << rename_clause << ")\n"
                        << "    endif()\n"
                        << "endif()\n";
                }
            }
        }
        files["cmake/Assets.cmake"] = assets_cmake.str();
        root << "include(.cmint/cmake/Assets.cmake)\n";
    }
    if (!c.value("vendors", Json::array()).empty()) {
        root << "cmint_vendor_runtime_setup()\n";
    }
    root << "include(cmake/User.cmake OPTIONAL)\n";
    files["CMakeLists.txt"] = root.str();
    return files;
}

} // namespace cmint
