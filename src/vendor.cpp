#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace cmint {
namespace {
using detail::require;
using detail::to_lower_copy;
using detail::join_json_csv;
using detail::split_csv_quoted;
using detail::normalize_platform_prefix;
using detail::normalize_config_prefix;
using detail::cmake_config_upper;
using detail::cmake_config_name;
using detail::find_target;
using detail::find_target_mut;
using detail::find_kit;
using detail::find_kit_mut;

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

struct ConditionedPath {
    std::string platform; // optional: win, macos, linux, unix
    std::string config;   // optional: debug, release, relwithdebinfo, minsizerel
    std::string path;

    std::string prefix() const {
        std::string p;
        if (!platform.empty()) p += platform + ":";
        if (!config.empty()) p += config + ":";
        return p;
    }
    std::string canonical() const { return prefix() + path; }
};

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
        if (const auto plat = normalize_platform_prefix(tok); !plat.empty() && out.platform.empty()) {
            out.platform = plat;
            rest = rest.substr(colon + 1);
            continue;
        }
        if (const auto cfg = normalize_config_prefix(tok); !cfg.empty() && out.config.empty()) {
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

struct ParsedVendorDefine {
    std::string platform;
    std::string config;
    std::string name;
    std::string tail; // empty or "=..."
};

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

int find_vendor_index(const Json& config, const std::string& name) {
    if (!config.contains("vendors") || !config.at("vendors").is_array()) return -1;
    const auto& vendors = config.at("vendors");
    for (std::size_t i = 0; i < vendors.size(); ++i)
        if (vendors.at(i).at("name") == name) return static_cast<int>(i);
    return -1;
}

bool kit_has_vendor(const Json& kit, const std::string& vname) {
    if (!kit.contains("vendors") || !kit.at("vendors").is_array()) return false;
    for (const auto& v : kit.at("vendors"))
        if (v == vname) return true;
    return false;
}

std::string target_vendor_scope(const Json& target, const std::string& cmake_target) {
    if (target.at("kind") == "INTERFACE") return "INTERFACE";
    if (target.contains("linkScopes") && target.at("linkScopes").contains(cmake_target))
        return target.at("linkScopes").at(cmake_target).get<std::string>();
    return target.at("kind") == "EXECUTABLE" ? "PRIVATE" : "PUBLIC";
}

bool target_links_vendor(const Json& target, const std::string& cmake_target) {
    const auto& links = target.at("links");
    return std::find(links.begin(), links.end(), cmake_target) != links.end();
}

void link_vendor_to_target(Json& config, const Json& vendor, const std::string& target_name,
                           const std::string& scope) {
    auto* t = find_target_mut(config, target_name);
    require(t != nullptr, "Unknown target: " + target_name, ErrorCode::NotFound);
    const auto ctarget = vendor.at("cmakeTarget").get<std::string>();
    const auto effective_scope = t->at("kind") == "INTERFACE" ? std::string("PUBLIC") : scope;
    auto& links = (*t)["links"];
    if (std::find(links.begin(), links.end(), ctarget) == links.end())
        links.push_back(ctarget);
    if (t->at("kind") != "INTERFACE")
        (*t)["linkScopes"][ctarget] = effective_scope;
}

void unlink_vendor_from_target(Json& config, const Json& vendor, const std::string& target_name) {
    auto* t = find_target_mut(config, target_name);
    require(t != nullptr, "Unknown target: " + target_name, ErrorCode::NotFound);
    const auto ctarget = vendor.at("cmakeTarget").get<std::string>();
    auto& links = (*t)["links"];
    links.erase(std::remove(links.begin(), links.end(), ctarget), links.end());
    if (t->contains("linkScopes") && t->at("linkScopes").is_object())
        (*t)["linkScopes"].erase(ctarget);
    const auto vname = vendor.at("name").get<std::string>();
    for (auto& k : config["kits"]) {
        if (k.at("target") != target_name || !k.contains("vendors")) continue;
        auto& kvs = k["vendors"];
        kvs.erase(std::remove(kvs.begin(), kvs.end(), vname), kvs.end());
        if (kvs.empty()) k.erase("vendors");
    }
}

void link_vendor_to_kit(Json& config, const Json& vendor, const std::string& kit_name,
                        const std::string& scope, bool update_existing_scope) {
    auto* k = find_kit_mut(config, kit_name);
    require(k != nullptr, "Unknown kit: " + kit_name, ErrorCode::NotFound);
    const auto vname = vendor.at("name").get<std::string>();
    if (!k->contains("vendors") || !k->at("vendors").is_array()) (*k)["vendors"] = Json::array();
    auto& kvs = (*k)["vendors"];
    if (std::find(kvs.begin(), kvs.end(), vname) == kvs.end()) kvs.push_back(vname);
    const auto owner = k->at("target").get<std::string>();
    const auto* t = find_target(config, owner);
    require(t != nullptr, "Kit owner target not found: " + owner, ErrorCode::NotFound);
    const auto ctarget = vendor.at("cmakeTarget").get<std::string>();
    if (!target_links_vendor(*t, ctarget) || update_existing_scope) {
        const auto effective_scope = update_existing_scope
            ? scope
            : (t->at("kind") == "EXECUTABLE" ? "PRIVATE"
               : (k->at("visibility") == "public" ? "PUBLIC" : "PRIVATE"));
        link_vendor_to_target(config, vendor, owner, effective_scope);
    }
}

void unlink_vendor_from_kit(Json& config, const std::string& vname, const std::string& kit_name) {
    auto* k = find_kit_mut(config, kit_name);
    require(k != nullptr, "Unknown kit: " + kit_name, ErrorCode::NotFound);
    if (!k->contains("vendors")) return;
    auto& kvs = (*k)["vendors"];
    kvs.erase(std::remove(kvs.begin(), kvs.end(), vname), kvs.end());
    if (kvs.empty()) k->erase("vendors");
}

void remove_vendor_completely(Json& config, const std::string& vname) {
    const int idx = find_vendor_index(config, vname);
    require(idx >= 0, "Vendor not found: " + vname, ErrorCode::NotFound);
    const auto vendor = config.at("vendors").at(idx);
    const auto ctarget = vendor.at("cmakeTarget").get<std::string>();
    for (auto& t : config["targets"]) {
        auto& links = t["links"];
        links.erase(std::remove(links.begin(), links.end(), ctarget), links.end());
        if (t.contains("linkScopes") && t.at("linkScopes").is_object())
            t["linkScopes"].erase(ctarget);
    }
    for (auto& k : config["kits"]) {
        if (!k.contains("vendors")) continue;
        auto& kvs = k["vendors"];
        kvs.erase(std::remove(kvs.begin(), kvs.end(), vname), kvs.end());
        if (kvs.empty()) k.erase("vendors");
    }
    config["vendors"].erase(config["vendors"].begin() + idx);
    if (config["vendors"].empty()) config.erase("vendors");
}

void rename_vendor_cmake_target(Json& config, const std::string& old_ctarget, const std::string& new_ctarget) {
    if (old_ctarget == new_ctarget) return;
    for (auto& t : config["targets"]) {
        for (auto& link : t["links"]) {
            if (link == old_ctarget) link = new_ctarget;
        }
        if (t.contains("linkScopes") && t.at("linkScopes").contains(old_ctarget)) {
            t["linkScopes"][new_ctarget] = t["linkScopes"].at(old_ctarget);
            t["linkScopes"].erase(old_ctarget);
        }
    }
}

std::string pick_scope_for_target(const Json& config, const std::string& target_name,
                                  const std::optional<std::string>& explicit_scope, bool yes,
                                  const std::string& fallback = "PRIVATE") {
    const auto* t = find_target(config, target_name);
    require(t != nullptr, "Unknown target: " + target_name, ErrorCode::NotFound);
    if (t->at("kind") == "INTERFACE") return "PUBLIC";
    if (explicit_scope) return *explicit_scope;
    const bool is_exe = t->at("kind") == "EXECUTABLE";
    if (is_exe || yes) return is_exe ? "PRIVATE" : fallback;
    return input_value("Link visibility for " + target_name, fallback, {"PRIVATE", "PUBLIC"},
                       {}, false, std::nullopt, false,
                       {{"PRIVATE", "Used only in this target's implementation"},
                        {"PUBLIC", "Exposed in this target's public headers"}});
}

std::vector<std::string> build_link_target_choices(const Json& config,
                                                   std::map<std::string, std::string>& details) {
    std::vector<std::string> choices;
    for (const auto& t : config.at("targets")) {
        const auto tname = t.at("name").get<std::string>();
        const auto id = "target:" + tname;
        choices.push_back(id);
        details[id] = "[" + t.at("kind").get<std::string>() +
                      (t.value("test", false) ? ", test" : "") + "]";
    }
    for (const auto& k : config.at("kits")) {
        const auto kname = k.at("name").get<std::string>();
        const auto id = "kit:" + kname;
        choices.push_back(id);
        details[id] = "[" + k.at("visibility").get<std::string>() +
                      ", target=" + k.at("target").get<std::string>() + "]";
    }
    return choices;
}

bool is_lexically_within(const fs::path& base, const fs::path& candidate) {
    std::error_code ec1, ec2;
    const auto cbase = fs::weakly_canonical(base, ec1);
    const auto ccand = fs::weakly_canonical(candidate, ec2);
    if (ec1 || ec2) return false;
    const auto rel = fs::relative(ccand, cbase, ec1);
    if (ec1) return false;
    const auto s = rel.generic_string();
    return !s.empty() && s != ".." && !s.starts_with("../");
}

bool path_is_inside_project(const fs::path& root, const std::string& raw_path) {
    if (!detail::is_any_absolute_path(raw_path)) {
        std::string norm = raw_path;
        std::replace(norm.begin(), norm.end(), '\\', '/');
        const auto s = fs::path(norm).lexically_normal().generic_string();
        return !s.empty() && s != ".." && !s.starts_with("../");
    }
    // Only consider paths using the current host's native absolute syntax relative to root.
    const fs::path p(raw_path);
    if (!p.is_absolute()) return false;
    std::error_code ec;
    const auto rel = fs::relative(p, root, ec);
    if (ec) return false;
    const auto s = rel.generic_string();
    return !s.empty() && s != ".." && !s.starts_with("../");
}

std::string normalize_stored_path(const fs::path& root, const std::string& raw_path) {
    std::string cleaned = raw_path;
    std::replace(cleaned.begin(), cleaned.end(), '\\', '/');
    if (!detail::is_any_absolute_path(cleaned)) {
        std::string s = fs::path(cleaned).lexically_normal().generic_string();
        while (s.size() > 1 && s.back() == '/') s.pop_back();
        if (s.starts_with("./")) s.erase(0, 2);
        return s;
    }
    const fs::path p(cleaned);
    if (p.is_absolute()) {
        std::error_code ec;
        const auto rel = fs::relative(p, root, ec);
        if (!ec) {
            const auto s = rel.generic_string();
            if (!s.empty() && s != ".." && !s.starts_with("../")) return s;
        }
        return p.lexically_normal().generic_string();
    }
    // Foreign-OS absolute path (e.g. C:/SDK/... on Unix or /opt/... on Windows): keep clean slashes.
    while (cleaned.size() > 3 && cleaned.back() == '/') cleaned.pop_back();
    return cleaned;
}

void copy_tree_safe(const fs::path& src_root, const fs::path& cur_src, const fs::path& cur_dst) {
    const auto st = fs::symlink_status(cur_src);
    if (fs::is_symlink(st)) {
        const auto target = fs::read_symlink(cur_src);
        const auto resolved = target.is_absolute() ? target : (cur_src.parent_path() / target);
        require(is_lexically_within(src_root, resolved),
                "Refusing external symlink inside vendor directory: " + cur_src.string(),
                ErrorCode::IoError);
        fs::create_directories(cur_dst.parent_path());
        std::error_code rm_ec;
        if (fs::exists(fs::symlink_status(cur_dst, rm_ec))) fs::remove_all(cur_dst, rm_ec);
        fs::copy_symlink(cur_src, cur_dst);
        return;
    }
    if (fs::is_directory(st)) {
        fs::create_directories(cur_dst);
        for (const auto& entry : fs::directory_iterator(cur_src)) {
            copy_tree_safe(src_root, entry.path(), cur_dst / entry.path().filename());
        }
        return;
    }
    if (fs::is_regular_file(st)) {
        fs::create_directories(cur_dst.parent_path());
        fs::copy_file(cur_src, cur_dst, fs::copy_options::overwrite_existing);
    }
}

void copy_into_project(const fs::path& root, const fs::path& src, const std::string& dst_rel,
                       bool expect_regular_file, bool dry_run) {
    const auto dst = project_path(root, dst_rel);
    require(fs::exists(src), "Cannot copy vendor path (does not exist): " + src.string(),
            ErrorCode::NotFound);
    if (expect_regular_file) {
        require(fs::is_regular_file(src),
                "Expected a regular library file (not a directory): " + src.string());
    } else {
        require(!is_lexically_within(src, dst),
                "Destination '" + dst_rel + "' is inside source directory: " + src.string());
    }
    if (dry_run) {
        std::cout << "[dry-run] copy   " << src.string() << " -> " << dst.string() << '\n';
        return;
    }
    if (fs::is_directory(src)) {
        copy_tree_safe(src, src, dst);
    } else {
        fs::create_directories(dst.parent_path());
        fs::copy_file(src, dst, fs::copy_options::overwrite_existing);
    }
}

std::string resolve_existing_vendor(const Json& config, const std::string& query, bool yes,
                                    const std::string& title) {
    const auto vendors = config.value("vendors", Json::array());
    require(!vendors.empty(), "No vendored libraries configured in this project.", ErrorCode::NotFound);
    std::vector<std::string> names;
    std::map<std::string, std::string> details;
    for (const auto& v : vendors) {
        const auto n = v.at("name").get<std::string>();
        names.push_back(n);
        details[n] = "[" + v.at("type").get<std::string>() + "] " + v.at("cmakeTarget").get<std::string>();
    }
    if (!query.empty()) {
        if (find_vendor_index(config, query) >= 0) return query;
        const auto matches = matching(names, query, true);
        if (matches.size() == 1) return matches.front();
        if (yes) {
            require(!matches.empty(), "Vendor not found: " + query, ErrorCode::NotFound);
            throw CmintError(ErrorCode::ValidationError,
                             "Ambiguous vendor: " + query + ". Specify the exact name.");
        }
    } else {
        require(!yes, "Supply a vendor name with --yes, or omit --yes to select interactively.");
    }
    return pick(names, title, query, names.front(), false, {}, details);
}

void emit_platform_guard_begin(std::ostringstream& out, const std::string& platform) {
    if (platform == "win") out << "if(WIN32)\n";
    else if (platform == "macos") out << "if(APPLE)\n";
    else if (platform == "linux") out << "if(UNIX AND NOT APPLE)\n";
    else if (platform == "unix") out << "if(UNIX)\n";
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
            (void)parse_conditioned_path(src);
            require(v.value("libs", Json::array()).empty() && v.value("runtime", Json::array()).empty() &&
                    !has_nonempty_str("prefixDir"),
                    "CMAKE vendor cannot specify binary libs/runtime or prefixDir: " + name);
        } else if (type == "PREFIX") {
            const auto pdir = v.value("prefixDir", std::string());
            const auto pkg = v.value("package", std::string());
            const auto mode = v.value("mode", std::string("CONFIG"));
            require(!pdir.empty(), "PREFIX vendor requires a prefixDir (--prefix): " + name);
            (void)parse_conditioned_path(pdir);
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
            out << "add_subdirectory(\"" << cmake_path_expr(src.path)
                << "\" \"${CMAKE_BINARY_DIR}/_vendor/" << name << "\" EXCLUDE_FROM_ALL)\n";
            if (!includes.empty() || !defines.empty()) {
                out << "if(TARGET " << ctarget << ")\n"
                    << "    get_target_property(_cmint_vreal " << ctarget << " ALIASED_TARGET)\n"
                    << "    if(NOT _cmint_vreal)\n"
                    << "        set(_cmint_vreal " << ctarget << ")\n"
                    << "    endif()\n";
                emit_vendor_includes_for_target(out, "${_cmint_vreal}", includes, "    ");
                emit_vendor_defines_for_target(out, "${_cmint_vreal}", defines, "    ");
                out << "    unset(_cmint_vreal)\n"
                    << "endif()\n";
            }
            continue;
        }
        if (type == "PREFIX") {
            const auto pdir = parse_conditioned_path(v.at("prefixDir").get<std::string>());
            const auto pkg = v.at("package").get<std::string>();
            const auto mode = v.value("mode", std::string("CONFIG"));
            out << "list(PREPEND CMAKE_PREFIX_PATH \"" << cmake_path_expr(pdir.path) << "\")\n"
                << "find_package(" << pkg << " " << mode << " REQUIRED)\n";
            if (!defines.empty()) {
                out << "if(TARGET " << ctarget << ")\n"
                    << "    get_target_property(_cmint_vreal " << ctarget << " ALIASED_TARGET)\n"
                    << "    if(NOT _cmint_vreal)\n"
                    << "        set(_cmint_vreal " << ctarget << ")\n"
                    << "    endif()\n";
                emit_vendor_defines_for_target(out, "${_cmint_vreal}", defines, "    ");
                out << "    unset(_cmint_vreal)\n"
                    << "endif()\n";
            }
            continue;
        }

        out << "if(NOT TARGET " << ctarget << ")\n"
            << "    add_library(" << ctarget << " " << type << " IMPORTED GLOBAL)\n";

        // Include directories (supporting platform and config conditions)
        emit_vendor_includes_for_target(out, ctarget, includes, "    ");

        // Compile definitions
        emit_vendor_defines_for_target(out, ctarget, defines, "    ");

        // Binary artifacts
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
            // Order RELEASE before DEBUG so RelWithDebInfo/MinSizeRel never fall back to Debug ABI.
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

    // Generate runtime library copy helper invoked after targets are defined.
    out << "\nfunction(cmint_vendor_runtime_setup)\n";
    for (const auto& v : vendors) {
        const auto vtype = v.at("type").get<std::string>();
        const auto ctarget = v.at("cmakeTarget").get<std::string>();
        if (vtype == "PREFIX") {
            for (const auto& t : c.at("targets")) {
                if (t.at("kind") != "EXECUTABLE") continue;
                const auto exe_name = t.at("name").get<std::string>();
                if (!target_transitively_depends_on(c, exe_name, ctarget)) continue;
                out << "    if(TARGET " << exe_name << " AND TARGET " << ctarget << ")\n"
                    << "        get_target_property(_cmint_vtype " << ctarget << " TYPE)\n"
                    << "        if(_cmint_vtype STREQUAL \"SHARED_LIBRARY\")\n"
                    << "            if(APPLE)\n"
                    << "                set_property(TARGET " << exe_name << " APPEND PROPERTY BUILD_RPATH \"@loader_path\")\n"
                    << "            elseif(UNIX)\n"
                    << "                set_property(TARGET " << exe_name << " APPEND PROPERTY BUILD_RPATH \"$ORIGIN\")\n"
                    << "            endif()\n"
                    << "            add_custom_command(TARGET " << exe_name << " POST_BUILD\n"
                    << "                COMMAND ${CMAKE_COMMAND} -E copy_if_different\n"
                    << "                    \"$<TARGET_FILE:" << ctarget << ">\"\n"
                    << "                    \"$<TARGET_FILE_DIR:" << exe_name << ">\"\n"
                    << "                VERBATIM)\n"
                    << "        endif()\n"
                    << "    endif()\n";
            }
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

        // Detect whether all runtime artifacts belong to a single platform (e.g. win-only DLLs)
        // so CMake does not evaluate $<TARGET_FILE:...> on other platforms lacking IMPORTED_LOCATION.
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

        // Install runtime dynamic libraries alongside project artifacts.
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

std::string render_vendor_graph(const Json& config, const std::string& filter_name) {
    const auto all_vendors = config.value("vendors", Json::array());
    const auto q = search_key(filter_name);
    std::vector<Json> vendors;
    for (const auto& v : all_vendors) {
        const auto name = v.at("name").get<std::string>();
        const auto type = v.at("type").get<std::string>();
        const auto ctarget = v.at("cmakeTarget").get<std::string>();
        if (!q.empty() && search_key(name + " " + ctarget + " " + type).find(q) == std::string::npos)
            continue;
        vendors.push_back(v);
    }

    std::ostringstream out;
    out << "Vendors (" << vendors.size() << "):\n";
    if (vendors.empty()) {
        out << "  (none)\n";
        return out.str();
    }
    for (std::size_t i = 0; i < vendors.size(); ++i) {
        const auto& v = vendors.at(i);
        const auto name = v.at("name").get<std::string>();
        const auto type = v.at("type").get<std::string>();
        const auto ctarget = v.at("cmakeTarget").get<std::string>();
        const bool is_last = (i + 1 == vendors.size());
        const std::string branch = is_last ? "`-- " : "+-- ";
        const std::string indent = is_last ? "    " : "|   ";
        out << branch << name << " [" << type << "] -> " << ctarget << '\n';
        if (type == "CMAKE") {
            out << indent << "sourceDir: " << v.value("sourceDir", "") << '\n';
        } else if (type == "PREFIX") {
            out << indent << "prefixDir: " << v.value("prefixDir", "")
                << "  package: " << v.value("package", "")
                << " (" << v.value("mode", "CONFIG") << ")\n";
        }
        if (!v.value("include", Json::array()).empty())
            out << indent << "include: " << join_json_csv(v.at("include")) << '\n';
        if (!v.value("libs", Json::array()).empty())
            out << indent << "libs: " << join_json_csv(v.at("libs")) << '\n';
        if (!v.value("runtime", Json::array()).empty())
            out << indent << "runtime: " << join_json_csv(v.at("runtime")) << '\n';
        if (!v.value("defines", Json::array()).empty())
            out << indent << "defines: " << join_json_csv(v.at("defines")) << '\n';

        std::vector<std::string> linked;
        for (const auto& t : config.at("targets")) {
            if (!target_links_vendor(t, ctarget)) continue;
            const auto tname = t.at("name").get<std::string>();
            const auto scope = target_vendor_scope(t, ctarget);
            linked.push_back("target: " + tname + " [" + t.at("kind").get<std::string>() + "] (" + scope + ")");
        }
        for (const auto& k : config.at("kits")) {
            if (!kit_has_vendor(k, name)) continue;
            linked.push_back("kit: " + k.at("name").get<std::string>() +
                             " [" + k.at("visibility").get<std::string>() +
                             ", target=" + k.at("target").get<std::string>() + "]");
        }
        if (linked.empty()) {
            out << indent << "`-- (unlinked)\n";
        } else {
            for (std::size_t j = 0; j < linked.size(); ++j)
                out << indent << (j + 1 == linked.size() ? "`-- " : "+-- ") << linked[j] << '\n';
        }
    }
    return out.str();
}

namespace {
void list_vendors_command(const Json& config, const Json& opts) {
    const auto filter = opts.value("filter", "");
    const auto filter_target = opts.value("target", "");
    const auto filter_kit = opts.value("kit", "");
    const auto q = search_key(filter);

    Json matched = Json::array();
    for (const auto& v : config.value("vendors", Json::array())) {
        const auto vname = v.at("name").get<std::string>();
        const auto ctarget = v.at("cmakeTarget").get<std::string>();
        if (!filter_target.empty()) {
            const auto* t = find_target(config, filter_target);
            if (!t || !target_links_vendor(*t, ctarget)) continue;
        }
        if (!filter_kit.empty()) {
            const auto* k = find_kit(config, filter_kit);
            if (!k || !kit_has_vendor(*k, vname)) continue;
        }
        if (!q.empty()) {
            const auto hay = search_key(vname + " " + ctarget + " " + v.at("type").get<std::string>());
            if (hay.find(q) == std::string::npos) continue;
        }
        matched.push_back(v);
    }

    if (opts.value("json", false)) {
        std::cout << json_text(matched);
        return;
    }

    const int page_size = opts.value("pageSize", 20);
    const int page = opts.value("page", 1);
    const bool all = opts.value("all", false);
    require(page_size >= 1 && page_size <= 100 && page >= 1, "Invalid page/page size");
    const std::size_t pages = std::max<std::size_t>(1, (matched.size() + page_size - 1) / page_size);
    require(all || static_cast<std::size_t>(page) <= pages,
            "Page out of range; last page is " + std::to_string(pages));
    const std::size_t start = all ? 0 : (static_cast<std::size_t>(page) - 1) * page_size;
    const std::size_t end = all ? matched.size() : std::min(matched.size(), start + page_size);

    Json paged_config = config;
    paged_config["vendors"] = Json::array();
    for (std::size_t i = start; i < end; ++i) paged_config["vendors"].push_back(matched.at(i));

    std::cout << terminal::color(terminal::heading) << "vendors - " << matched.size() << " matches"
              << terminal::color(terminal::reset);
    if (!all) std::cout << "; page " << page << '/' << pages;
    std::cout << '\n' << render_vendor_graph(paged_config);
}

struct CopyTask {
    fs::path src;
    std::string dst_rel;
    bool expect_regular_file{};
};

void add_vendor_command(const fs::path& root, const std::string& name_arg, const Json& opts,
                        bool yes, bool dry_run) {
    auto config = project_config(root);
    const auto name = input_value("Vendor name (lowercase, digits, '-' or '_')", name_arg, {},
        [&](const std::string& v) {
            require(std::regex_match(v, vendor_name_regex()), "Invalid vendor name: " + v);
            require(find_vendor_index(config, v) < 0,
                    "Vendor already exists: " + v + " (use 'cmint vendor edit')", ErrorCode::Conflict);
        }, false, name_arg.empty() ? std::nullopt : std::optional(name_arg), yes);

    const auto type = input_value("Vendor library type", "SHARED",
        {"SHARED", "STATIC", "INTERFACE", "CMAKE", "PREFIX"}, {}, false,
        opts.contains("type") ? std::optional(opts.at("type").get<std::string>()) : std::nullopt, yes,
        {{"SHARED", "Prebuilt shared library (.dll/.lib, .dylib, .so) + headers"},
         {"STATIC", "Prebuilt static library (.lib, .a) + headers"},
         {"INTERFACE", "Local header-only library (include directory only)"},
         {"CMAKE", "Local CMake source subdirectory (add_subdirectory)"},
         {"PREFIX", "Installed CMake SDK prefix directory (Config.cmake + find_package)"}});

    std::string prefix_dir, pkg_name, pkg_mode{"CONFIG"};
    std::string default_ctarget = (type == "CMAKE" ? name + "::" + name : "vendor::" + name);
    if (type == "PREFIX") {
        require(!opts.contains("include") && !opts.contains("lib") && !opts.contains("dll") && !opts.contains("sourceDir"),
                "PREFIX vendor cannot specify --include, --lib, --dll, or --source-dir (use --prefix and --package)");
        const auto pdir_raw = input_value("Installed SDK prefix directory (containing lib/cmake/<pkg>)",
            "third_party/" + name, {},
            [](const std::string& v) { (void)parse_conditioned_path(v); }, false,
            opts.contains("prefixDir") ? std::optional(opts.at("prefixDir").get<std::string>()) : std::nullopt, yes);
        prefix_dir = parse_conditioned_path(pdir_raw).path;
        // Auto-detect package name from <prefix>/lib/cmake/*Config.cmake when available.
        std::string detected_pkg = name;
        std::replace(detected_pkg.begin(), detected_pkg.end(), '-', '_');
        {
            const fs::path probe = fs::path(prefix_dir).is_absolute() ? fs::path(prefix_dir) : root / prefix_dir;
            std::error_code ec;
            for (const auto* libdir : {"lib/cmake", "lib64/cmake", "share/cmake"}) {
                const auto cdir = probe / libdir;
                if (!fs::is_directory(cdir, ec) || ec) continue;
                for (const auto& entry : fs::directory_iterator(cdir, ec)) {
                    if (!ec && entry.is_directory(ec) && !ec) {
                        detected_pkg = entry.path().filename().string();
                        break;
                    }
                }
            }
        }
        pkg_name = input_value("CMake package name (for find_package)", detected_pkg, {},
            [](const std::string& v) {
                require(!v.empty() && std::regex_match(v, vendor_package_regex()),
                        "Invalid CMake package name: " + v);
            }, false,
            opts.contains("package") ? std::optional(opts.at("package").get<std::string>()) : std::nullopt, yes);
        pkg_mode = input_value("CMake find_package mode", "CONFIG", {"CONFIG", "MODULE"}, {}, false,
            opts.contains("mode") ? std::optional(opts.at("mode").get<std::string>()) : std::nullopt, yes);
        default_ctarget = pkg_name + "::core";
    }

    const auto ctarget = input_value("CMake target name", default_ctarget, {},
        [](const std::string& v) {
            require(is_valid_vendor_cmake_target(v), "Invalid CMake target name: " + v);
        }, false,
        opts.contains("cmakeTarget") ? std::optional(opts.at("cmakeTarget").get<std::string>()) : std::nullopt, yes);

    std::vector<std::string> includes, libs, runtimes, defines;
    std::string source_dir;

    auto read_paths_opt = [&](const char* key, const std::string& label, const std::string& fallback, bool required) {
        std::string raw;
        if (opts.contains(key)) {
            raw = opts.at(key).get<std::string>();
        } else if (!yes) {
            raw = prompt(label, fallback);
        } else {
            raw = fallback;
        }
        if (raw == "-") raw.clear();
        auto items = split_csv_quoted(raw);
        if (required) require(!items.empty(), label + " is required for " + type + " vendor");
        for (auto& item : items) item = parse_conditioned_path(item).canonical();
        return items;
    };

    if (type == "PREFIX") {
        // prefix_dir / pkg_name / pkg_mode already collected above.
    } else if (type == "CMAKE") {
        require(!opts.contains("lib") && !opts.contains("dll") && !opts.contains("prefixDir"),
                "CMAKE vendor cannot specify --lib, --dll, or --prefix (use --source-dir)");
        const auto sdir_raw = input_value("Source directory containing CMakeLists.txt",
            "third_party/" + name, {},
            [](const std::string& v) { (void)parse_conditioned_path(v); }, false,
            opts.contains("sourceDir") ? std::optional(opts.at("sourceDir").get<std::string>()) : std::nullopt, yes);
        source_dir = parse_conditioned_path(sdir_raw).path;
        includes = read_paths_opt("include", "Extra include directories (optional, comma-separated)", "", false);
    } else if (type == "INTERFACE") {
        require(!opts.contains("lib") && !opts.contains("dll") && !opts.contains("sourceDir") && !opts.contains("prefixDir"),
                "INTERFACE vendor cannot specify --lib, --dll, --source-dir, or --prefix");
        includes = read_paths_opt("include", "Include directory (comma-separated)",
                                  "third_party/" + name + "/include", true);
    } else if (type == "STATIC") {
        require(!opts.contains("dll") && !opts.contains("sourceDir") && !opts.contains("prefixDir"),
                "STATIC vendor cannot specify --dll, --source-dir, or --prefix");
        includes = read_paths_opt("include", "Include directory (optional, comma-separated)",
                                  "third_party/" + name + "/include", false);
        libs = read_paths_opt("lib", "Static library path(s) (.lib/.a; supports win:/macos:/linux:, debug:/release:)",
                              "", true);
    } else { // SHARED
        require(!opts.contains("sourceDir") && !opts.contains("prefixDir"),
                "SHARED vendor cannot specify --source-dir or --prefix");
        includes = read_paths_opt("include", "Include directory (optional, comma-separated)",
                                  "third_party/" + name + "/include", false);
        libs = read_paths_opt("lib", "Link/import library path(s) (.lib/.dylib/.so; supports win:/macos:/linux:, debug:/release:)",
                              "", false);
        runtimes = read_paths_opt("dll", "Runtime dynamic library path(s) (.dll/.dylib/.so; optional if same as --lib)",
                                  "", libs.empty());
    }

    if (opts.contains("defines")) {
        const auto raw = opts.at("defines").get<std::string>();
        if (raw != "-") defines = split_csv_quoted(raw);
    } else if (!yes) {
        const auto raw = prompt("Extra INTERFACE compile macros (optional, comma-separated, e.g. FOO=1)", "");
        if (!raw.empty() && raw != "-") defines = split_csv_quoted(raw);
    }

    bool any_external = false;
    auto check_external = [&](const std::string& p) {
        if (!path_is_inside_project(root, parse_conditioned_path(p).path)) any_external = true;
    };
    if (!source_dir.empty()) check_external(source_dir);
    if (!prefix_dir.empty()) check_external(prefix_dir);
    for (const auto& p : includes) check_external(p);
    for (const auto& p : libs) check_external(p);
    for (const auto& p : runtimes) check_external(p);

    const bool do_copy = opts.contains("copy")
        ? opts.at("copy").get<bool>()
        : (!yes && any_external && confirm("Copy external vendor files into third_party/" + name + "/", true));

    if (opts.contains("target")) {
        for (const auto& tname : split(opts.at("target").get<std::string>(), ','))
            require(find_target(config, tname) != nullptr, "Unknown target: " + tname, ErrorCode::NotFound);
    }
    if (opts.contains("kit")) {
        for (const auto& kname : split(opts.at("kit").get<std::string>(), ','))
            require(find_kit(config, kname) != nullptr, "Unknown kit: " + kname, ErrorCode::NotFound);
    }

    std::vector<CopyTask> copy_plan;
    std::set<std::string> planned_dsts;
    auto resolve_local_src = [&](const std::string& p) {
        fs::path fp(p);
        return fp.is_absolute() ? fp : (root / fp);
    };
    auto extract_safe_leaf = [](const fs::path& src, const std::string& raw) {
        auto cleaned = src;
        while (cleaned.filename().empty() && cleaned.has_parent_path() && cleaned != cleaned.root_path()) {
            cleaned = cleaned.parent_path();
        }
        const auto leaf = cleaned.filename().generic_string();
        require(!leaf.empty() && leaf != "." && leaf != "..",
                "Invalid vendor artifact filename: " + raw);
        return std::make_pair(cleaned, leaf);
    };

    if (do_copy) {
        // Validate base destination against symlinks upfront.
        const std::string base_rel = "third_party/" + name;
        (void)project_path(root, base_rel);
        fs::path copied_source_root;
        if (!source_dir.empty()) {
            copied_source_root = resolve_local_src(source_dir);
            copy_plan.push_back({copied_source_root, base_rel, false});
            planned_dsts.insert(base_rel);
            source_dir = base_rel;
        }
        if (!prefix_dir.empty()) {
            const fs::path src = resolve_local_src(prefix_dir);
            copy_plan.push_back({src, base_rel, false});
            planned_dsts.insert(base_rel);
            prefix_dir = base_rel;
        }
        for (std::size_t i = 0; i < includes.size(); ++i) {
            auto cp = parse_conditioned_path(includes[i]);
            const fs::path src = resolve_local_src(cp.path);
            if (!copied_source_root.empty() && is_lexically_within(copied_source_root, src)) {
                std::error_code ec;
                const auto rel_in_src = fs::relative(fs::weakly_canonical(src, ec),
                                                     fs::weakly_canonical(copied_source_root, ec), ec);
                if (!ec && !rel_in_src.empty()) {
                    cp.path = base_rel + "/" + rel_in_src.generic_string();
                    includes[i] = cp.canonical();
                    continue;
                }
            }
            const std::string sub = (!copied_source_root.empty() || includes.size() > 1)
                ? ("extra_include_" + std::to_string(i + 1))
                : std::string("include");
            const std::string dst_rel = base_rel + "/" + (includes.size() == 1 && copied_source_root.empty() ? "include" : sub);
            require(planned_dsts.insert(dst_rel).second, "Duplicate copied vendor include destination: " + dst_rel,
                    ErrorCode::Conflict);
            copy_plan.push_back({src, dst_rel, false});
            cp.path = dst_rel;
            includes[i] = cp.canonical();
        }
        for (auto& item : libs) {
            auto cp = parse_conditioned_path(item);
            const auto [src, leaf] = extract_safe_leaf(resolve_local_src(cp.path), item);
            std::string sub = "lib";
            if (!cp.platform.empty()) sub += "/" + cp.platform;
            if (!cp.config.empty()) sub += "/" + cp.config;
            const std::string dst_rel = base_rel + "/" + sub + "/" + leaf;
            require(planned_dsts.insert(dst_rel).second,
                    "Duplicate copied vendor library filename in same platform/config bucket: " + dst_rel,
                    ErrorCode::Conflict);
            copy_plan.push_back({src, dst_rel, true});
            cp.path = dst_rel;
            item = cp.canonical();
        }
        for (auto& item : runtimes) {
            auto cp = parse_conditioned_path(item);
            const auto [src, leaf] = extract_safe_leaf(resolve_local_src(cp.path), item);
            std::string sub = "bin";
            if (!cp.platform.empty()) sub += "/" + cp.platform;
            if (!cp.config.empty()) sub += "/" + cp.config;
            const std::string dst_rel = base_rel + "/" + sub + "/" + leaf;
            require(planned_dsts.insert(dst_rel).second,
                    "Duplicate copied vendor runtime filename in same platform/config bucket: " + dst_rel,
                    ErrorCode::Conflict);
            copy_plan.push_back({src, dst_rel, true});
            cp.path = dst_rel;
            item = cp.canonical();
        }
    } else {
        if (!source_dir.empty()) source_dir = normalize_stored_path(root, source_dir);
        if (!prefix_dir.empty()) prefix_dir = normalize_stored_path(root, prefix_dir);
        for (auto& item : includes) {
            auto cp = parse_conditioned_path(item);
            cp.path = normalize_stored_path(root, cp.path);
            item = cp.canonical();
        }
        for (auto& item : libs) {
            auto cp = parse_conditioned_path(item);
            cp.path = normalize_stored_path(root, cp.path);
            item = cp.canonical();
        }
        for (auto& item : runtimes) {
            auto cp = parse_conditioned_path(item);
            cp.path = normalize_stored_path(root, cp.path);
            item = cp.canonical();
        }
    }

    Json vendor{
        {"name", name},
        {"type", type},
        {"cmakeTarget", ctarget},
        {"include", includes},
        {"libs", libs},
        {"runtime", runtimes},
        {"defines", defines}
    };
    if (!source_dir.empty()) vendor["sourceDir"] = source_dir;
    if (!prefix_dir.empty()) {
        vendor["prefixDir"] = prefix_dir;
        vendor["package"] = pkg_name;
        vendor["mode"] = pkg_mode;
    }

    if (!config.contains("vendors") || !config.at("vendors").is_array())
        config["vendors"] = Json::array();
    config["vendors"].push_back(vendor);

    const auto explicit_scope = opts.contains("scope")
        ? std::optional(opts.at("scope").get<std::string>()) : std::nullopt;
    const bool has_target_opt = opts.contains("target");
    const bool has_kit_opt = opts.contains("kit");

    if (has_target_opt || has_kit_opt) {
        if (has_target_opt) {
            for (const auto& tname : split(opts.at("target").get<std::string>(), ',')) {
                const auto scope = pick_scope_for_target(config, tname, explicit_scope, yes);
                link_vendor_to_target(config, vendor, tname, scope);
            }
        }
        if (has_kit_opt) {
            for (const auto& kname : split(opts.at("kit").get<std::string>(), ',')) {
                const auto* k = find_kit(config, kname);
                require(k != nullptr, "Unknown kit: " + kname, ErrorCode::NotFound);
                const auto def_scope = k->at("visibility") == "public" ? "PUBLIC" : "PRIVATE";
                const auto scope = pick_scope_for_target(config, k->at("target").get<std::string>(),
                                                         explicit_scope, yes, def_scope);
                link_vendor_to_kit(config, vendor, kname, scope, explicit_scope.has_value() || !yes);
            }
        }
    } else if (yes) {
        const auto& first_target = config.at("targets").at(0);
        const auto tname = first_target.at("name").get<std::string>();
        const auto scope = pick_scope_for_target(config, tname, explicit_scope, true);
        link_vendor_to_target(config, vendor, tname, scope);
    } else {
        std::map<std::string, std::string> details;
        auto choices = build_link_target_choices(config, details);
        choices.insert(choices.begin(), "-");
        details["-"] = "Register vendor without linking any target yet";
        const auto default_choice = "target:" + config.at("targets").at(0).at("name").get<std::string>();
        const auto picked = input_value("Link vendor to target(s)/kit(s) (comma-separated, '-' for none)",
            default_choice, choices, {}, true, std::nullopt, false, details);
        if (picked != "-") {
            for (const auto& tok : split(picked, ',')) {
                if (tok.starts_with("target:")) {
                    const auto tname = tok.substr(7);
                    const auto scope = pick_scope_for_target(config, tname, explicit_scope, false);
                    link_vendor_to_target(config, vendor, tname, scope);
                } else if (tok.starts_with("kit:")) {
                    const auto kname = tok.substr(4);
                    const auto* k = find_kit(config, kname);
                    require(k != nullptr, "Unknown kit: " + kname, ErrorCode::NotFound);
                    const auto def_scope = k->at("visibility") == "public" ? "PUBLIC" : "PRIVATE";
                    const auto scope = pick_scope_for_target(config, k->at("target").get<std::string>(),
                                                             explicit_scope, false, def_scope);
                    link_vendor_to_kit(config, vendor, kname, scope, true);
                } else {
                    throw CmintError(ErrorCode::ValidationError, "Unknown target/kit selection: " + tok);
                }
            }
        }
    }

    // Validate full configuration BEFORE touching disk with copied files.
    validate_config(config);

    if (do_copy) {
        const auto vendor_base = project_path(root, "third_party/" + name);
        const bool base_existed = fs::exists(vendor_base);
        try {
            for (const auto& task : copy_plan) {
                copy_into_project(root, task.src, task.dst_rel, task.expect_regular_file, dry_run);
            }
        } catch (...) {
            if (!dry_run && !base_existed) {
                std::error_code ec;
                fs::remove_all(vendor_base, ec);
            }
            throw;
        }
    }

    save_project(root, config, local_config(root), false, dry_run);
}

void edit_vendor_command(const fs::path& root, const std::string& name_arg, const Json& opts,
                         bool yes, bool dry_run) {
    auto config = project_config(root);
    const auto original = config;
    const bool has_direct_edits = opts.contains("cmakeTarget") || opts.contains("include") ||
                                  opts.contains("lib") || opts.contains("dll") ||
                                  opts.contains("sourceDir") || opts.contains("prefixDir") ||
                                  opts.contains("package") || opts.contains("mode") ||
                                  opts.contains("defines") ||
                                  opts.contains("addTarget") || opts.contains("addKit") ||
                                  opts.contains("removeTarget") || opts.contains("removeKit") ||
                                  opts.contains("scope");

    if (name_arg.empty() && !yes) std::cout << render_vendor_graph(config);
    const auto vname = resolve_existing_vendor(config, name_arg, yes, "Select vendor to edit");
    const int idx = find_vendor_index(config, vname);
    require(idx >= 0, "Vendor not found: " + vname, ErrorCode::NotFound);

    if (has_direct_edits) {
        auto& v = config["vendors"][idx];
        if (opts.contains("cmakeTarget")) {
            const auto old_ct = v.at("cmakeTarget").get<std::string>();
            const auto new_ct = opts.at("cmakeTarget").get<std::string>();
            v["cmakeTarget"] = new_ct;
            rename_vendor_cmake_target(config, old_ct, new_ct);
        }
        auto update_path_list = [&](const char* opt_key, const char* json_key) {
            if (!opts.contains(opt_key)) return;
            const auto raw = opts.at(opt_key).get<std::string>();
            if (raw == "-") {
                v[json_key] = Json::array();
                return;
            }
            Json arr = Json::array();
            for (const auto& item : split_csv_quoted(raw)) {
                auto cp = parse_conditioned_path(item);
                cp.path = normalize_stored_path(root, cp.path);
                arr.push_back(cp.canonical());
            }
            v[json_key] = arr;
        };
        update_path_list("include", "include");
        update_path_list("lib", "libs");
        update_path_list("dll", "runtime");
        if (opts.contains("sourceDir")) {
            auto cp = parse_conditioned_path(opts.at("sourceDir").get<std::string>());
            v["sourceDir"] = normalize_stored_path(root, cp.path);
        }
        if (opts.contains("prefixDir")) {
            auto cp = parse_conditioned_path(opts.at("prefixDir").get<std::string>());
            v["prefixDir"] = normalize_stored_path(root, cp.path);
        }
        if (opts.contains("package")) v["package"] = opts.at("package").get<std::string>();
        if (opts.contains("mode")) v["mode"] = opts.at("mode").get<std::string>();
        if (opts.contains("defines")) {
            const auto raw = opts.at("defines").get<std::string>();
            v["defines"] = raw == "-" ? Json::array() : Json(split_csv_quoted(raw));
        }

        const auto explicit_scope = opts.contains("scope")
            ? std::optional(opts.at("scope").get<std::string>()) : std::nullopt;
        if (opts.contains("addTarget")) {
            for (const auto& tname : split(opts.at("addTarget").get<std::string>(), ',')) {
                const auto scope = pick_scope_for_target(config, tname, explicit_scope, yes);
                link_vendor_to_target(config, config.at("vendors").at(idx), tname, scope);
            }
        }
        if (opts.contains("addKit")) {
            for (const auto& kname : split(opts.at("addKit").get<std::string>(), ',')) {
                const auto* k = find_kit(config, kname);
                require(k != nullptr, "Unknown kit: " + kname, ErrorCode::NotFound);
                const auto def_scope = k->at("visibility") == "public" ? "PUBLIC" : "PRIVATE";
                const auto scope = pick_scope_for_target(config, k->at("target").get<std::string>(),
                                                         explicit_scope, yes, def_scope);
                link_vendor_to_kit(config, config.at("vendors").at(idx), kname, scope,
                                   explicit_scope.has_value() || !yes);
            }
        }
        if (opts.contains("removeTarget")) {
            for (const auto& tname : split(opts.at("removeTarget").get<std::string>(), ','))
                unlink_vendor_from_target(config, config.at("vendors").at(idx), tname);
        }
        if (opts.contains("removeKit")) {
            for (const auto& kname : split(opts.at("removeKit").get<std::string>(), ','))
                unlink_vendor_from_kit(config, vname, kname);
        }
        if (explicit_scope && !opts.contains("addTarget") && !opts.contains("addKit")) {
            const auto ctarget = config.at("vendors").at(idx).at("cmakeTarget").get<std::string>();
            for (auto& t : config["targets"]) {
                if (target_links_vendor(t, ctarget) && t.at("kind") != "INTERFACE")
                    t["linkScopes"][ctarget] = *explicit_scope;
            }
        }
        validate_config(config);
        save_project(root, config, local_config(root), false, dry_run);
        return;
    }

    require(!yes, "Supply edit flags (e.g. --lib, --dll, --add-target) with --yes, or omit --yes for interactive editing.");

    for (;;) {
        std::cout << '\n' << render_vendor_graph(config, vname);
        const int cur_idx = find_vendor_index(config, vname);
        if (cur_idx < 0) break;
        const auto& v = config.at("vendors").at(cur_idx);
        const auto ctarget = v.at("cmakeTarget").get<std::string>();
        std::vector<std::string> linked_targets, linked_kits;
        for (const auto& t : config.at("targets"))
            if (target_links_vendor(t, ctarget)) linked_targets.push_back(t.at("name").get<std::string>());
        for (const auto& k : config.at("kits"))
            if (kit_has_vendor(k, vname)) linked_kits.push_back(k.at("name").get<std::string>());

        std::vector<std::string> actions{"add-link", "edit-paths"};
        std::map<std::string, std::string> details{
            {"add-link", "Link this vendor to a target or kit"},
            {"edit-paths", "Edit CMake target name, paths (include/lib/dll/sourceDir), or defines"}};
        if (!linked_targets.empty() || !linked_kits.empty()) {
            actions.push_back("remove-link");
            details["remove-link"] = "Unlink a target or kit";
        }
        if (!linked_targets.empty()) {
            actions.push_back("edit-visibility");
            details["edit-visibility"] = "Change PRIVATE/PUBLIC visibility on a linked target";
        }
        actions.push_back("remove-vendor");
        details["remove-vendor"] = "Remove this vendor and clean up all links";
        actions.push_back("save");
        details["save"] = "Save changes";
        actions.push_back("cancel");
        details["cancel"] = "Discard changes";

        const auto action = input_value("Action for vendor '" + vname + "'", "save",
                                        actions, {}, false, std::nullopt, false, details);
        if (action == "cancel") throw InputCancelled("Cancelled; project unchanged");
        if (action == "save") {
            if (config == original) {
                std::cout << "No changes made.\n";
                return;
            }
            validate_config(config);
            save_project(root, config, local_config(root), false, dry_run);
            return;
        }
        if (action == "remove-vendor") {
            if (!confirm("Remove vendor '" + vname + "' and unlink all targets/kits", false)) continue;
            remove_vendor_completely(config, vname);
            validate_config(config);
            save_project(root, config, local_config(root), false, dry_run);
            return;
        }
        if (action == "add-link") {
            std::map<std::string, std::string> ldetails;
            const auto lchoices = build_link_target_choices(config, ldetails);
            const auto picked = pick(lchoices, "Select target or kit to link", "", lchoices.front(), true, {}, ldetails);
            for (const auto& tok : split(picked, ',')) {
                if (tok.starts_with("target:")) {
                    const auto tname = tok.substr(7);
                    const auto scope = pick_scope_for_target(config, tname, std::nullopt, false);
                    link_vendor_to_target(config, config.at("vendors").at(cur_idx), tname, scope);
                } else if (tok.starts_with("kit:")) {
                    const auto kname = tok.substr(4);
                    const auto* k = find_kit(config, kname);
                    require(k != nullptr, "Unknown kit: " + kname, ErrorCode::NotFound);
                    const auto def_scope = k->at("visibility") == "public" ? "PUBLIC" : "PRIVATE";
                    const auto scope = pick_scope_for_target(config, k->at("target").get<std::string>(),
                                                             std::nullopt, false, def_scope);
                    link_vendor_to_kit(config, config.at("vendors").at(cur_idx), kname, scope, true);
                }
            }
        } else if (action == "remove-link") {
            std::vector<std::string> rchoices;
            for (const auto& tname : linked_targets) rchoices.push_back("target:" + tname);
            for (const auto& kname : linked_kits) rchoices.push_back("kit:" + kname);
            const auto picked = pick(rchoices, "Select target or kit to unlink", "", rchoices.front(), true);
            for (const auto& tok : split(picked, ',')) {
                if (tok.starts_with("target:"))
                    unlink_vendor_from_target(config, config.at("vendors").at(cur_idx), tok.substr(7));
                else if (tok.starts_with("kit:"))
                    unlink_vendor_from_kit(config, vname, tok.substr(4));
            }
        } else if (action == "edit-visibility") {
            const auto tname = pick(linked_targets, "Select target to change visibility");
            const auto* t = find_target(config, tname);
            const auto cur_scope = target_vendor_scope(*t, ctarget);
            if (t->at("kind") == "INTERFACE") {
                std::cout << "  INTERFACE targets always propagate visibility as INTERFACE.\n";
                continue;
            }
            const auto next_scope = input_value("Visibility for " + tname, cur_scope, {"PRIVATE", "PUBLIC"});
            link_vendor_to_target(config, config.at("vendors").at(cur_idx), tname, next_scope);
        } else if (action == "edit-paths") {
            try {
                auto probe = config;
                auto& vm = probe["vendors"][cur_idx];
                const auto vtype = vm.at("type").get<std::string>();
                const auto next_ct = input_value("CMake target name", vm.at("cmakeTarget").get<std::string>(), {},
                    [](const std::string& s) {
                        require(is_valid_vendor_cmake_target(s), "Invalid CMake target name: " + s);
                    });
                rename_vendor_cmake_target(probe, vm.at("cmakeTarget").get<std::string>(), next_ct);
                vm["cmakeTarget"] = next_ct;
                auto norm_list = [&](const std::string& raw) {
                    if (raw == "-" || raw.empty()) return Json::array();
                    Json arr = Json::array();
                    for (const auto& item : split_csv_quoted(raw)) {
                        auto cp = parse_conditioned_path(item);
                        cp.path = normalize_stored_path(root, cp.path);
                        arr.push_back(cp.canonical());
                    }
                    return arr;
                };
                if (vtype == "CMAKE") {
                    const auto next_src = prompt("Source directory", vm.value("sourceDir", ""));
                    vm["sourceDir"] = normalize_stored_path(root, parse_conditioned_path(next_src).path);
                } else if (vtype == "PREFIX") {
                    const auto next_pdir = prompt("Installed SDK prefix directory", vm.value("prefixDir", ""));
                    vm["prefixDir"] = normalize_stored_path(root, parse_conditioned_path(next_pdir).path);
                    vm["package"] = prompt("CMake package name", vm.value("package", ""));
                    vm["mode"] = input_value("CMake find_package mode", vm.value("mode", "CONFIG"), {"CONFIG", "MODULE"});
                }
                if (vtype != "PREFIX") {
                    const auto next_inc = prompt("Include directories (comma-separated; '-' clears)",
                                                 join_json_csv(vm.value("include", Json::array())));
                    vm["include"] = norm_list(next_inc);
                }
                if (vtype == "STATIC" || vtype == "SHARED") {
                    const auto next_libs = prompt("Link library paths (comma-separated; '-' clears)",
                                                  join_json_csv(vm.value("libs", Json::array())));
                    vm["libs"] = norm_list(next_libs);
                }
                if (vtype == "SHARED") {
                    const auto next_rt = prompt("Runtime DLL/dylib/so paths (comma-separated; '-' clears)",
                                                join_json_csv(vm.value("runtime", Json::array())));
                    vm["runtime"] = norm_list(next_rt);
                }
                const auto next_defs = prompt("INTERFACE compile macros (comma-separated; '-' clears)",
                                              join_json_csv(vm.value("defines", Json::array())));
                vm["defines"] = next_defs == "-" || next_defs.empty() ? Json::array() : Json(split_csv_quoted(next_defs));
                validate_config(probe);
                config = std::move(probe);
            } catch (const InputCancelled&) {
                throw;
            } catch (const std::runtime_error& error) {
                std::cout << "  " << terminal::color(terminal::error) << "Error: " << error.what()
                          << terminal::color(terminal::reset) << "\n  Vendor paths unchanged.\n";
            }
        }
    }
}

std::vector<std::string> resolve_existing_vendors(const Json& config, const std::string& query_csv, bool yes,
                                                  const std::string& title) {
    const auto vendors = config.value("vendors", Json::array());
    require(!vendors.empty(), "No vendored libraries configured in this project.", ErrorCode::NotFound);
    std::vector<std::string> names;
    std::map<std::string, std::string> details;
    for (const auto& v : vendors) {
        const auto n = v.at("name").get<std::string>();
        names.push_back(n);
        details[n] = "[" + v.at("type").get<std::string>() + "] " + v.at("cmakeTarget").get<std::string>();
    }
    const auto reject_clear = [](const std::string& v) {
        require(v != "-", "Select at least one vendor, or press q to cancel");
    };
    if (query_csv.empty()) {
        require(!yes, "Supply a vendor name with --yes, or omit --yes to select interactively.");
        return split(pick(names, title, "", "", true, reject_clear, details), ',');
    }
    std::vector<std::string> resolved;
    std::set<std::string> seen;
    for (const auto& raw : split(query_csv, ',')) {
        const auto q = trim(raw);
        if (q.empty()) continue;
        std::vector<std::string> picked;
        if (find_vendor_index(config, q) >= 0) {
            picked.push_back(q);
        } else {
            const auto matches = matching(names, q, true);
            if (matches.size() == 1) picked.push_back(matches.front());
            else if (yes) {
                require(!matches.empty(), "Vendor not found: " + q, ErrorCode::NotFound);
                throw CmintError(ErrorCode::ValidationError,
                                 "Ambiguous vendor: " + q + ". Specify the exact name.");
            } else {
                picked = split(pick(names, title, q, "", true, reject_clear, details), ',');
            }
        }
        for (const auto& item : picked)
            if (seen.insert(item).second) resolved.push_back(item);
    }
    return resolved;
}

void remove_vendor_command(const fs::path& root, const std::string& name_arg, const Json& opts,
                           bool yes, bool dry_run) {
    auto config = project_config(root);
    if (name_arg.empty() && !yes) std::cout << render_vendor_graph(config);
    const auto vnames = resolve_existing_vendors(config, name_arg, yes, "Select vendor(s) to remove");
    std::string summary;
    for (const auto& v : vnames) {
        if (!summary.empty()) summary += ", ";
        summary += v;
    }
    if (!yes && !dry_run) {
        const auto label = vnames.size() == 1
            ? "Remove vendor '" + vnames.front() + "' and unlink all targets/kits"
            : "Remove " + std::to_string(vnames.size()) + " vendors (" + summary + ") and unlink all targets/kits";
        if (!confirm(label, false))
            throw InputCancelled("Cancelled; project unchanged");
    }
    std::vector<std::string> copied_dirs;
    for (const auto& vname : vnames) {
        // Validate against symlink redirection before checking or deleting third_party/<vname>.
        const auto safe_dir = project_path(root, "third_party/" + vname);
        if (fs::is_directory(safe_dir)) copied_dirs.push_back(vname);
    }
    const bool delete_files = opts.contains("deleteFiles")
        ? opts.at("deleteFiles").get<bool>()
        : (!yes && !copied_dirs.empty() &&
           confirm(copied_dirs.size() == 1
                       ? "Also delete local directory third_party/" + copied_dirs.front() + "/"
                       : "Also delete local directories under third_party/ for these vendors",
                   false));

    for (const auto& vname : vnames) remove_vendor_completely(config, vname);
    validate_config(config);
    save_project(root, config, local_config(root), false, dry_run);
    if (delete_files) {
        for (const auto& vname : copied_dirs) {
            const fs::path copied_dir = project_path(root, "third_party/" + vname);
            record_changed_file("third_party/" + vname + "/");
            if (dry_run) {
                std::cout << "[dry-run] remove third_party/" << vname << "/\n";
            } else {
                fs::remove_all(copied_dir);
                std::cout << "remove third_party/" << vname << "/\n";
            }
        }
    }
}
} // namespace

void vendor_command(const fs::path& destination, const std::string& action,
                    const std::string& name, const Json& options, bool yes, bool dry_run) {
    const auto root = resolve_project_root(destination);
    if (action == "list") {
        auto config = project_config(root);
        validate_config(config);
        list_vendors_command(config, options);
    } else if (action == "add") {
        add_vendor_command(root, name, options, yes, dry_run);
    } else if (action == "edit") {
        edit_vendor_command(root, name, options, yes, dry_run);
    } else if (action == "remove") {
        remove_vendor_command(root, name, options, yes, dry_run);
    } else {
        throw CmintError(ErrorCode::ValidationError, "Unknown vendor action: " + action);
    }
}
} // namespace cmint
