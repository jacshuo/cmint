#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "vendor_internal.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <vector>

namespace cmint {
namespace vendor_detail {
using detail::cmake_config_name;
using detail::cmake_config_upper;
using detail::find_target;
using detail::normalize_config_prefix;
using detail::normalize_platform_prefix;
using detail::require;
using detail::to_lower_copy;

const std::regex& vendor_name_regex() {
    static const std::regex re("[a-z][a-z0-9]*([_-][a-z0-9]+)*");
    return re;
}

const std::regex& vendor_cmake_target_regex() {
    static const std::regex re("[A-Za-z_][A-Za-z0-9_.+-]*(::[A-Za-z0-9_.+-]+)*");
    return re;
}

const std::regex& vendor_package_regex() {
    static const std::regex re("[A-Za-z][A-Za-z0-9_.+-]*");
    return re;
}

bool is_valid_vendor_cmake_target(const std::string& s) {
    return std::regex_match(s, vendor_cmake_target_regex()) && !detail::is_cmake_link_keyword(s);
}

ConditionedPath parse_conditioned_path(const std::string& raw) {
    ConditionedPath out;
    std::string rest = trim(raw);
    require(!rest.empty(), "Empty vendor path");
    while (true) {
        const auto colon = rest.find(':');
        if (colon == std::string::npos) break;
        // Preserve Windows drive letters like C:/... or C:\...
        if (colon == 1 && std::isalpha(static_cast<unsigned char>(rest[0]))) break;
        const auto tok = rest.substr(0, colon);
        if (const auto plat = normalize_platform_prefix(tok); !plat.empty()) {
            require(out.platform.empty(), "Duplicate platform prefix in vendor path: " + raw);
            out.platform = plat;
            rest = rest.substr(colon + 1);
            continue;
        }
        if (const auto cfg = normalize_config_prefix(tok); !cfg.empty()) {
            require(out.config.empty(), "Duplicate config prefix in vendor path: " + raw);
            out.config = cfg;
            rest = rest.substr(colon + 1);
            continue;
        }
        break;
    }
    rest = trim(rest);
    std::replace(rest.begin(), rest.end(), '\\', '/');
    require(!rest.empty(), "Missing path after prefix in: " + raw);
    require(rest.find('\n') == std::string::npos && rest.find('\r') == std::string::npos &&
            rest.find('"') == std::string::npos && rest.find(';') == std::string::npos &&
            rest.find("$<") == std::string::npos,
            "Invalid characters in vendor path: " + raw);
    out.path = rest;
    return out;
}

ParsedVendorDefine parse_vendor_define(const std::string& raw) {
    const auto s = trim(raw);
    require(!s.empty() && s.find(';') == std::string::npos &&
            s.find('\n') == std::string::npos && s.find('\r') == std::string::npos &&
            s.find("$<") == std::string::npos,
            "Invalid vendor define: " + raw);
    ParsedVendorDefine out;
    const auto eq = s.find('=');
    std::string head = eq == std::string::npos ? s : s.substr(0, eq);
    out.tail = eq == std::string::npos ? std::string() : s.substr(eq);
    while (true) {
        const auto colon = head.find(':');
        if (colon == std::string::npos) break;
        const auto tok = head.substr(0, colon);
        if (const auto p = normalize_platform_prefix(tok); !p.empty()) {
            require(out.platform.empty(), "Duplicate platform prefix in vendor define: " + raw);
            out.platform = p;
            head = head.substr(colon + 1);
            continue;
        }
        if (const auto cf = normalize_config_prefix(tok); !cf.empty()) {
            require(out.config.empty(), "Duplicate config prefix in vendor define: " + raw);
            out.config = cf;
            head = head.substr(colon + 1);
            continue;
        }
        throw CmintError(ErrorCode::ValidationError,
                         "Unknown prefix '" + tok + "' in vendor define: " + raw);
    }
    static const std::regex def_ident_re(R"([A-Za-z_][A-Za-z0-9_]*)");
    require(std::regex_match(head, def_ident_re), "Invalid vendor define name: " + raw);
    out.name = head;
    return out;
}

void emit_platform_guard_begin(std::ostringstream& out, const std::string& platform) {
    if (platform == "win") out << "if(WIN32)\n";
    else if (platform == "macos") out << "if(APPLE)\n";
    else if (platform == "linux") out << "if(UNIX AND NOT APPLE)\n";
    else if (platform == "unix") out << "if(UNIX)\n";
}
} // namespace vendor_detail

namespace {
using namespace vendor_detail;
using detail::cmake_config_name;
using detail::cmake_config_upper;
using detail::find_target;
using detail::require;
using detail::to_lower_copy;

std::string cmake_path_expr(const std::string& path, bool inside_genex = false) {
    const auto escaped = inside_genex
        ? detail::escape_cmake_genex_payload(path)
        : detail::escape_cmake_literal(path);
    if (detail::is_any_absolute_path(path)) return escaped;
    return "${PROJECT_SOURCE_DIR}/" + escaped;
}

bool is_win_import_library(const ConditionedPath& cp) {
    const auto lower_name = to_lower_copy(fs::path(cp.path).filename().string());
    const auto ext = to_lower_copy(fs::path(cp.path).extension().string());
    return ext == ".lib" || lower_name.ends_with(".dll.a");
}

bool target_transitively_depends_on(const Json& config, const std::string& start_target,
                                    const std::string& ctarget) {
    std::set<std::string> visited;
    std::vector<std::string> stack{start_target};
    while (!stack.empty()) {
        const auto cur = stack.back();
        stack.pop_back();
        if (!visited.insert(cur).second) continue;
        const auto* t = find_target(config, cur);
        if (!t) continue;
        for (const auto& link : t->at("links")) {
            const auto lname = link.get<std::string>();
            if (lname == ctarget) return true;
            if (find_target(config, lname)) stack.push_back(lname);
        }
    }
    return false;
}

void emit_vendor_defines_for_target(std::ostringstream& out, const std::string& target_var,
                                    const Json& defines_arr, const std::string& base_indent) {
    for (const auto& def : defines_arr) {
        const auto parsed = parse_vendor_define(def.get<std::string>());
        const std::string raw_body = parsed.name + parsed.tail;
        std::string expr = parsed.config.empty()
            ? detail::escape_cmake_literal(raw_body)
            : "$<$<CONFIG:" + cmake_config_name(parsed.config) + ">:" +
                  detail::escape_cmake_genex_payload(raw_body) + ">";
        if (!parsed.platform.empty()) {
            out << base_indent;
            emit_platform_guard_begin(out, parsed.platform);
            out << base_indent << "    set_property(TARGET " << target_var
                << " APPEND PROPERTY INTERFACE_COMPILE_DEFINITIONS \"" << expr << "\")\n"
                << base_indent << "endif()\n";
        } else {
            out << base_indent << "set_property(TARGET " << target_var
                << " APPEND PROPERTY INTERFACE_COMPILE_DEFINITIONS \"" << expr << "\")\n";
        }
    }
}

void emit_vendor_includes_for_target(std::ostringstream& out, const std::string& target_var,
                                     const Json& includes_arr, const std::string& base_indent) {
    for (const auto& inc : includes_arr) {
        const auto cp = parse_conditioned_path(inc.get<std::string>());
        const std::string expr = cp.config.empty()
            ? cmake_path_expr(cp.path, false)
            : "$<$<CONFIG:" + cmake_config_name(cp.config) + ">:" + cmake_path_expr(cp.path, true) + ">";
        if (!cp.platform.empty()) {
            out << base_indent;
            emit_platform_guard_begin(out, cp.platform);
            out << base_indent << "    set_property(TARGET " << target_var
                << " APPEND PROPERTY INTERFACE_INCLUDE_DIRECTORIES \"" << expr << "\")\n"
                << base_indent << "endif()\n";
        } else {
            out << base_indent << "set_property(TARGET " << target_var
                << " APPEND PROPERTY INTERFACE_INCLUDE_DIRECTORIES \"" << expr << "\")\n";
        }
    }
}
} // namespace

void validate_vendors(const Json& c) {
    if (!c.contains("vendors")) return;
    require(c.at("vendors").is_array(), "Project vendors must be an array");
    std::set<std::string> reserved_targets;
    for (const auto& t : c.value("targets", Json::array())) {
        if (t.contains("name") && t.at("name").is_string())
            reserved_targets.insert(t.at("name").get<std::string>());
    }
    for (const auto& dep : c.value("dependencies", Json::array())) {
        for (const auto& imported : dep.value("targets", Json::array())) {
            if (imported.is_string()) reserved_targets.insert(imported.get<std::string>());
        }
    }

    std::set<std::string> names, ctargets;
    for (const auto& v : c.at("vendors")) {
        require(v.is_object(), "Vendor entry must be an object");
        const auto name = v.at("name").get<std::string>();
        require(std::regex_match(name, vendor_name_regex()) && names.insert(name).second,
                "Invalid or duplicate vendor name: " + name);
        const auto type = v.at("type").get<std::string>();
        require(type == "SHARED" || type == "STATIC" || type == "INTERFACE" || type == "CMAKE" || type == "PREFIX",
                "Vendor type must be SHARED, STATIC, INTERFACE, CMAKE or PREFIX: " + type);
        const auto ctarget = v.at("cmakeTarget").get<std::string>();
        require(is_valid_vendor_cmake_target(ctarget) && ctargets.insert(ctarget).second,
                "Invalid or duplicate vendor CMake target: " + ctarget);
        require(!reserved_targets.contains(ctarget),
                "Vendor CMake target collides with an existing project or vcpkg target: " + ctarget,
                ErrorCode::Conflict);
        if (v.contains("include")) {
            require(v.at("include").is_array(), "Vendor include must be an array");
            for (const auto& inc : v.at("include")) {
                require(inc.is_string(), "Vendor include entry must be a string");
                (void)parse_conditioned_path(inc.get<std::string>());
            }
        }
        if (v.contains("libs")) {
            require(v.at("libs").is_array(), "Vendor libs must be an array");
            for (const auto& lib : v.at("libs")) {
                require(lib.is_string(), "Vendor lib entry must be a string");
                (void)parse_conditioned_path(lib.get<std::string>());
            }
        }
        if (v.contains("runtime")) {
            require(v.at("runtime").is_array(), "Vendor runtime must be an array");
            for (const auto& rt : v.at("runtime")) {
                require(rt.is_string(), "Vendor runtime entry must be a string");
                (void)parse_conditioned_path(rt.get<std::string>());
            }
        }
        if (v.contains("defines")) {
            require(v.at("defines").is_array(), "Vendor defines must be an array");
            for (const auto& def : v.at("defines")) {
                require(def.is_string(), "Vendor define must be a string");
                (void)parse_vendor_define(def.get<std::string>());
            }
        }
        const auto has_nonempty_str = [&](const char* k) {
            return v.contains(k) && v.at(k).is_string() && !v.at(k).get<std::string>().empty();
        };
        if (type != "PREFIX") {
            require(!has_nonempty_str("package") && !v.contains("mode"),
                    type + " vendor cannot specify package or mode (--package/--mode apply only to PREFIX): " + name);
        }
        if (type == "INTERFACE") {
            require(v.contains("include") && !v.at("include").empty(),
                    "INTERFACE vendor requires at least one include directory: " + name);
            require(v.value("libs", Json::array()).empty() && v.value("runtime", Json::array()).empty() &&
                    !has_nonempty_str("sourceDir") && !has_nonempty_str("prefixDir"),
                    "INTERFACE vendor cannot specify binary libs/runtime/sourceDir/prefixDir: " + name);
        } else if (type == "STATIC") {
            require(!v.value("libs", Json::array()).empty(),
                    "STATIC vendor requires at least one library path (--lib): " + name);
            require(v.value("runtime", Json::array()).empty() &&
                    !has_nonempty_str("sourceDir") && !has_nonempty_str("prefixDir"),
                    "STATIC vendor cannot specify runtime DLLs, sourceDir, or prefixDir: " + name);
        } else if (type == "SHARED") {
            require(!v.value("libs", Json::array()).empty() || !v.value("runtime", Json::array()).empty(),
                    "SHARED vendor requires at least one --lib or --dll path: " + name);
            require(!has_nonempty_str("sourceDir") && !has_nonempty_str("prefixDir"),
                    "SHARED vendor cannot specify sourceDir or prefixDir: " + name);
        } else if (type == "CMAKE") {
            const auto src = v.value("sourceDir", std::string());
            require(!src.empty(), "CMAKE vendor requires a sourceDir containing CMakeLists.txt: " + name);
            const auto cp = parse_conditioned_path(src);
            require(cp.config.empty(), "CMAKE sourceDir cannot carry a build-config prefix: " + src);
            require(v.value("libs", Json::array()).empty() && v.value("runtime", Json::array()).empty() &&
                    !has_nonempty_str("prefixDir"),
                    "CMAKE vendor cannot specify binary libs/runtime or prefixDir: " + name);
        } else if (type == "PREFIX") {
            const auto pdir = v.value("prefixDir", std::string());
            const auto pkg = v.value("package", std::string());
            const auto mode = v.value("mode", std::string("CONFIG"));
            require(!pdir.empty(), "PREFIX vendor requires a prefixDir (--prefix): " + name);
            const auto cp = parse_conditioned_path(pdir);
            require(cp.config.empty(), "PREFIX prefixDir cannot carry a build-config prefix: " + pdir);
            require(!pkg.empty() && std::regex_match(pkg, vendor_package_regex()),
                    "PREFIX vendor requires a valid CMake package name (--package): " + name);
            require(mode == "CONFIG" || mode == "MODULE", "PREFIX vendor mode must be CONFIG or MODULE");
            require(v.value("include", Json::array()).empty() &&
                    v.value("libs", Json::array()).empty() &&
                    v.value("runtime", Json::array()).empty() &&
                    !has_nonempty_str("sourceDir"),
                    "PREFIX vendor cannot specify include/libs/runtime/sourceDir: " + name);
        }
    }
}

std::string render_vendors(const Json& c) {
    std::ostringstream out;
    out << "# GENERATED BY cmint. DO NOT EDIT: changes will be overwritten.\n";
    const auto vendors = c.value("vendors", Json::array());
    if (vendors.empty()) {
        out << "# No vendored local/prebuilt libraries configured.\n";
        return out.str();
    }

    for (const auto& v : vendors) {
        const auto name = v.at("name").get<std::string>();
        const auto type = v.at("type").get<std::string>();
        const auto ctarget = v.at("cmakeTarget").get<std::string>();
        const auto includes = v.value("include", Json::array());
        const auto defines = v.value("defines", Json::array());
        out << "\n# Vendor: " << name << " (" << type << " -> " << ctarget << ")\n";
        if (type == "CMAKE") {
            const auto src = parse_conditioned_path(v.at("sourceDir").get<std::string>());
            const std::string ind = src.platform.empty() ? "" : "    ";
            if (!src.platform.empty()) emit_platform_guard_begin(out, src.platform);
            out << ind << "add_subdirectory(\"" << cmake_path_expr(src.path)
                << "\" \"${CMAKE_BINARY_DIR}/_vendor/" << name << "\" EXCLUDE_FROM_ALL SYSTEM)\n";
            if (!includes.empty() || !defines.empty()) {
                out << ind << "if(TARGET " << ctarget << ")\n"
                    << ind << "    get_target_property(_cmint_vreal " << ctarget << " ALIASED_TARGET)\n"
                    << ind << "    if(NOT _cmint_vreal)\n"
                    << ind << "        set(_cmint_vreal " << ctarget << ")\n"
                    << ind << "    endif()\n";
                emit_vendor_includes_for_target(out, "${_cmint_vreal}", includes, ind + "    ");
                emit_vendor_defines_for_target(out, "${_cmint_vreal}", defines, ind + "    ");
                out << ind << "    unset(_cmint_vreal)\n"
                    << ind << "endif()\n";
            }
            if (!src.platform.empty()) out << "endif()\n";
            continue;
        }
        if (type == "PREFIX") {
            const auto pdir = parse_conditioned_path(v.at("prefixDir").get<std::string>());
            const auto pkg = v.at("package").get<std::string>();
            const auto mode = v.value("mode", std::string("CONFIG"));
            const std::string ind = pdir.platform.empty() ? "" : "    ";
            if (!pdir.platform.empty()) emit_platform_guard_begin(out, pdir.platform);
            out << ind << "list(PREPEND CMAKE_PREFIX_PATH \"" << cmake_path_expr(pdir.path) << "\")\n"
                << ind << "find_package(" << pkg << " " << mode << " REQUIRED)\n";
            if (!defines.empty()) {
                out << ind << "if(TARGET " << ctarget << ")\n"
                    << ind << "    get_target_property(_cmint_vreal " << ctarget << " ALIASED_TARGET)\n"
                    << ind << "    if(NOT _cmint_vreal)\n"
                    << ind << "        set(_cmint_vreal " << ctarget << ")\n"
                    << ind << "    endif()\n";
                emit_vendor_defines_for_target(out, "${_cmint_vreal}", defines, ind + "    ");
                out << ind << "    unset(_cmint_vreal)\n"
                    << ind << "endif()\n";
            }
            if (!pdir.platform.empty()) out << "endif()\n";
            continue;
        }

        out << "if(NOT TARGET " << ctarget << ")\n"
            << "    add_library(" << ctarget << " " << type << " IMPORTED GLOBAL)\n";

        emit_vendor_includes_for_target(out, ctarget, includes, "    ");
        emit_vendor_defines_for_target(out, ctarget, defines, "    ");

        const auto libs = v.value("libs", Json::array());
        const auto runtimes = v.value("runtime", Json::array());
        std::map<std::string, std::set<std::string>> configs_by_plat;
        for (const auto& item : libs) {
            const auto cp = parse_conditioned_path(item.get<std::string>());
            if (!cp.config.empty()) configs_by_plat[cp.platform].insert(cmake_config_upper(cp.config));
        }
        for (const auto& item : runtimes) {
            const auto cp = parse_conditioned_path(item.get<std::string>());
            if (!cp.config.empty()) configs_by_plat[cp.platform].insert(cmake_config_upper(cp.config));
        }
        for (const auto& [plat, cfg_set] : configs_by_plat) {
            std::vector<std::string> ordered;
            for (const char* preferred : {"RELEASE", "RELWITHDEBINFO", "MINSIZEREL", "DEBUG"}) {
                if (cfg_set.contains(preferred)) ordered.emplace_back(preferred);
            }
            const auto ind = plat.empty() ? std::string("    ") : std::string("        ");
            if (!plat.empty()) {
                out << "    ";
                emit_platform_guard_begin(out, plat);
            }
            out << ind << "set_property(TARGET " << ctarget << " PROPERTY IMPORTED_CONFIGURATIONS";
            for (const auto& cfg : ordered) out << " " << cfg;
            out << ")\n";
            if (cfg_set.contains("RELEASE")) {
                if (!cfg_set.contains("RELWITHDEBINFO"))
                    out << ind << "set_target_properties(" << ctarget
                        << " PROPERTIES MAP_IMPORTED_CONFIG_RELWITHDEBINFO RELEASE)\n";
                if (!cfg_set.contains("MINSIZEREL"))
                    out << ind << "set_target_properties(" << ctarget
                        << " PROPERTIES MAP_IMPORTED_CONFIG_MINSIZEREL RELEASE)\n";
            }
            if (!plat.empty()) out << "    endif()\n";
        }

        std::set<std::string> has_config_specific_prop;
        if (type == "STATIC") {
            for (const auto& item : libs) {
                const auto cp = parse_conditioned_path(item.get<std::string>());
                if (!cp.config.empty()) has_config_specific_prop.insert(cp.platform + "|IMPORTED_LOCATION");
            }
        } else if (type == "SHARED") {
            for (const auto& item : libs) {
                const auto cp = parse_conditioned_path(item.get<std::string>());
                const std::string base = is_win_import_library(cp) ? "IMPORTED_IMPLIB" : "IMPORTED_LOCATION";
                if (!cp.config.empty()) has_config_specific_prop.insert(cp.platform + "|" + base);
            }
            for (const auto& item : runtimes) {
                const auto cp = parse_conditioned_path(item.get<std::string>());
                if (!cp.config.empty()) has_config_specific_prop.insert(cp.platform + "|IMPORTED_LOCATION");
            }
        }

        std::set<std::string> assigned_primary_props;
        auto emit_prop_or_extra = [&](const ConditionedPath& cp, const std::string& prop_base, bool is_link_lib) {
            const auto prop = cp.config.empty() ? prop_base : prop_base + "_" + cmake_config_upper(cp.config);
            const auto bucket_key = cp.platform + "|" + prop;
            const auto ind = cp.platform.empty() ? std::string("    ") : std::string("        ");
            const bool shadowed_by_config =
                is_link_lib && cp.config.empty() &&
                has_config_specific_prop.contains(cp.platform + "|" + prop_base);
            if (!shadowed_by_config && assigned_primary_props.insert(bucket_key).second) {
                if (!cp.platform.empty()) {
                    out << "    ";
                    emit_platform_guard_begin(out, cp.platform);
                }
                out << ind << "set_target_properties(" << ctarget << " PROPERTIES " << prop
                    << " \"" << cmake_path_expr(cp.path) << "\")\n";
                if (!cp.platform.empty()) out << "    endif()\n";
            } else if (is_link_lib) {
                const std::string expr = cp.config.empty()
                    ? cmake_path_expr(cp.path, false)
                    : "$<$<CONFIG:" + cmake_config_name(cp.config) + ">:" + cmake_path_expr(cp.path, true) + ">";
                if (!cp.platform.empty()) {
                    out << "    ";
                    emit_platform_guard_begin(out, cp.platform);
                }
                out << ind << "set_property(TARGET " << ctarget
                    << " APPEND PROPERTY INTERFACE_LINK_LIBRARIES \"" << expr << "\")\n";
                if (!cp.platform.empty()) out << "    endif()\n";
            }
        };

        if (type == "STATIC") {
            for (const auto& item : libs)
                emit_prop_or_extra(parse_conditioned_path(item.get<std::string>()), "IMPORTED_LOCATION", true);
        } else if (type == "SHARED") {
            for (const auto& item : libs) {
                const auto cp = parse_conditioned_path(item.get<std::string>());
                emit_prop_or_extra(cp, is_win_import_library(cp) ? "IMPORTED_IMPLIB" : "IMPORTED_LOCATION", true);
            }
            for (const auto& item : runtimes) {
                const auto cp = parse_conditioned_path(item.get<std::string>());
                emit_prop_or_extra(cp, "IMPORTED_LOCATION", false);
            }
        }
        out << "endif()\n";
    }

    out << "\nfunction(cmint_vendor_runtime_setup)\n";
    auto emit_shared_target_runtime_copy = [&](const std::string& ctarget, const std::string& plat) {
        const std::string pind = plat.empty() ? "    " : "        ";
        if (!plat.empty()) {
            out << "    ";
            emit_platform_guard_begin(out, plat);
        }
        for (const auto& t : c.at("targets")) {
            if (t.at("kind") != "EXECUTABLE") continue;
            const auto exe_name = t.at("name").get<std::string>();
            if (!target_transitively_depends_on(c, exe_name, ctarget)) continue;
            const auto exe_cm_name = detail::cmake_target_name(c, t);
            out << pind << "if(TARGET " << exe_cm_name << " AND TARGET " << ctarget << ")\n"
                << pind << "    get_target_property(_cmint_vtype " << ctarget << " TYPE)\n"
                << pind << "    if(_cmint_vtype STREQUAL \"SHARED_LIBRARY\")\n"
                << pind << "        if(APPLE)\n"
                << pind << "            set_property(TARGET " << exe_cm_name << " APPEND PROPERTY BUILD_RPATH \"@loader_path\")\n"
                << pind << "        elseif(UNIX)\n"
                << pind << "            set_property(TARGET " << exe_cm_name << " APPEND PROPERTY BUILD_RPATH \"$ORIGIN\")\n"
                << pind << "        endif()\n"
                << pind << "        add_custom_command(TARGET " << exe_cm_name << " POST_BUILD\n"
                << pind << "            COMMAND ${CMAKE_COMMAND} -E copy_if_different\n"
                << pind << "                \"$<TARGET_FILE:" << ctarget << ">\"\n"
                << pind << "                \"$<TARGET_FILE_DIR:" << exe_cm_name << ">\"\n"
                << pind << "            VERBATIM)\n"
                << pind << "    endif()\n"
                << pind << "endif()\n";
        }
        if (!plat.empty()) out << "    endif()\n";
    };
    for (const auto& v : vendors) {
        const auto vtype = v.at("type").get<std::string>();
        const auto ctarget = v.at("cmakeTarget").get<std::string>();
        if (vtype == "PREFIX") {
            const auto pdir = parse_conditioned_path(v.at("prefixDir").get<std::string>());
            emit_shared_target_runtime_copy(ctarget, pdir.platform);
            continue;
        }
        if (vtype == "CMAKE") {
            const auto sdir = parse_conditioned_path(v.at("sourceDir").get<std::string>());
            emit_shared_target_runtime_copy(ctarget, sdir.platform);
            continue;
        }
        if (vtype != "SHARED") continue;
        const auto runtimes = v.value("runtime", Json::array());
        const auto libs = v.value("libs", Json::array());

        std::vector<std::string> runtime_items;
        std::set<std::string> seen_runtime;
        for (const auto& item : runtimes) {
            const auto s = item.get<std::string>();
            if (seen_runtime.insert(s).second) runtime_items.push_back(s);
        }
        for (const auto& item : libs) {
            const auto s = item.get<std::string>();
            if (detail::is_shared_library_filename(parse_conditioned_path(s).path) && seen_runtime.insert(s).second)
                runtime_items.push_back(s);
        }
        if (runtime_items.empty()) continue;

        std::set<std::string> runtime_platforms;
        std::set<std::string> seen_primary_rt_buckets;
        std::vector<ConditionedPath> extra_runtime_files;
        for (const auto& raw_rt : runtime_items) {
            const auto cp = parse_conditioned_path(raw_rt);
            runtime_platforms.insert(cp.platform);
            const auto bucket = cp.platform + "|" + cp.config;
            if (!seen_primary_rt_buckets.insert(bucket).second) {
                extra_runtime_files.push_back(cp);
            }
        }
        const std::string common_plat = (runtime_platforms.size() == 1) ? *runtime_platforms.begin() : "";

        for (const auto& t : c.at("targets")) {
            if (t.at("kind") != "EXECUTABLE") continue;
            const auto exe_name = t.at("name").get<std::string>();
            if (!target_transitively_depends_on(c, exe_name, ctarget)) continue;
            const std::string ind = common_plat.empty() ? "    " : "        ";
            if (!common_plat.empty()) {
                out << "    ";
                emit_platform_guard_begin(out, common_plat);
            }
            out << ind << "if(TARGET " << exe_name << " AND TARGET " << ctarget << ")\n"
                << ind << "    if(APPLE)\n"
                << ind << "        set_property(TARGET " << exe_name << " APPEND PROPERTY BUILD_RPATH \"@loader_path\")\n"
                << ind << "    elseif(UNIX)\n"
                << ind << "        set_property(TARGET " << exe_name << " APPEND PROPERTY BUILD_RPATH \"$ORIGIN\")\n"
                << ind << "    endif()\n"
                << ind << "    add_custom_command(TARGET " << exe_name << " POST_BUILD\n"
                << ind << "        COMMAND ${CMAKE_COMMAND} -E copy_if_different\n"
                << ind << "            \"$<TARGET_FILE:" << ctarget << ">\"\n"
                << ind << "            \"$<TARGET_FILE_DIR:" << exe_name << ">\"\n"
                << ind << "        VERBATIM)\n";
            for (const auto& extra_cp : extra_runtime_files) {
                const bool need_plat = extra_cp.platform != common_plat && !extra_cp.platform.empty();
                const std::string eind = need_plat ? ind + "        " : ind + "    ";
                if (need_plat) {
                    out << ind << "    ";
                    emit_platform_guard_begin(out, extra_cp.platform);
                }
                const std::string src_expr = extra_cp.config.empty()
                    ? cmake_path_expr(extra_cp.path, false)
                    : "$<$<CONFIG:" + cmake_config_name(extra_cp.config) + ">:" +
                          cmake_path_expr(extra_cp.path, true) + ">";
                if (!extra_cp.config.empty()) {
                    out << eind << "add_custom_command(TARGET " << exe_name << " POST_BUILD\n"
                        << eind << "    COMMAND $<$<CONFIG:" << cmake_config_name(extra_cp.config)
                        << ">:${CMAKE_COMMAND}> $<$<CONFIG:" << cmake_config_name(extra_cp.config)
                        << ">:-E> $<$<CONFIG:" << cmake_config_name(extra_cp.config)
                        << ">:copy_if_different> \"" << src_expr << "\" \"$<TARGET_FILE_DIR:" << exe_name << ">\"\n"
                        << eind << "    COMMAND_EXPAND_LISTS VERBATIM)\n";
                } else {
                    out << eind << "add_custom_command(TARGET " << exe_name << " POST_BUILD\n"
                        << eind << "    COMMAND ${CMAKE_COMMAND} -E copy_if_different\n"
                        << eind << "        \"" << src_expr << "\"\n"
                        << eind << "        \"$<TARGET_FILE_DIR:" << exe_name << ">\"\n"
                        << eind << "    VERBATIM)\n";
                }
                if (need_plat) out << ind << "    endif()\n";
            }
            out << ind << "endif()\n";
            if (!common_plat.empty()) out << "    endif()\n";
        }

        for (const auto& raw_item : runtime_items) {
            const auto cp = parse_conditioned_path(raw_item);
            const auto dest = (cp.platform == "win" || to_lower_copy(fs::path(cp.path).extension().string()) == ".dll")
                ? "${CMAKE_INSTALL_BINDIR}"
                : "${CMAKE_INSTALL_LIBDIR}";
            const auto ind = cp.platform.empty() ? std::string("    ") : std::string("        ");
            if (!cp.platform.empty()) {
                out << "    ";
                emit_platform_guard_begin(out, cp.platform);
            }
            out << ind << "if(EXISTS \"" << cmake_path_expr(cp.path) << "\")\n"
                << ind << "    install(FILES \"" << cmake_path_expr(cp.path)
                << "\" DESTINATION \"" << dest << "\""
                << (cp.config.empty() ? "" : " CONFIGURATIONS " + cmake_config_name(cp.config))
                << ")\n"
                << ind << "endif()\n";
            if (!cp.platform.empty()) out << "    endif()\n";
        }
    }
    out << "endfunction()\n";
    return out.str();
}
} // namespace cmint
