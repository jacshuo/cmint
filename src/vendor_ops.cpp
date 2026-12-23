#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "terminal.hpp"
#include "vendor_internal.hpp"

#include <algorithm>
#include <iostream>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace cmint {
namespace vendor_detail {
using detail::find_target;
using detail::find_target_mut;
using detail::find_kit;
using detail::find_kit_mut;
using detail::require;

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
} // namespace vendor_detail

namespace {
using namespace vendor_detail;
using detail::find_kit;
using detail::find_kit_mut;
using detail::find_target;
using detail::find_target_mut;
using detail::join_json_csv;
using detail::require;
using detail::split_csv_quoted;
using detail::to_lower_copy;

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

bool unlink_vendor_from_target(Json& config, const Json& vendor, const std::string& target_name) {
    auto* t = find_target_mut(config, target_name);
    require(t != nullptr, "Unknown target: " + target_name, ErrorCode::NotFound);
    const auto ctarget = vendor.at("cmakeTarget").get<std::string>();
    bool changed = false;
    auto& links = (*t)["links"];
    const auto old_size = links.size();
    links.erase(std::remove(links.begin(), links.end(), ctarget), links.end());
    if (links.size() != old_size) changed = true;
    if (t->contains("linkScopes") && t->at("linkScopes").is_object()) {
        if ((*t)["linkScopes"].erase(ctarget) > 0) changed = true;
    }
    const auto vname = vendor.at("name").get<std::string>();
    for (auto& k : config["kits"]) {
        if (k.at("target") != target_name || !k.contains("vendors")) continue;
        auto& kvs = k["vendors"];
        const auto ko = kvs.size();
        kvs.erase(std::remove(kvs.begin(), kvs.end(), vname), kvs.end());
        if (kvs.size() != ko) changed = true;
        if (kvs.empty()) k.erase("vendors");
    }
    return changed;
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

bool unlink_vendor_from_kit(Json& config, const std::string& vname, const std::string& kit_name) {
    auto* k = find_kit_mut(config, kit_name);
    require(k != nullptr, "Unknown kit: " + kit_name, ErrorCode::NotFound);
    if (!k->contains("vendors")) return false;
    auto& kvs = (*k)["vendors"];
    const auto old_size = kvs.size();
    kvs.erase(std::remove(kvs.begin(), kvs.end(), vname), kvs.end());
    if (kvs.empty()) k->erase("vendors");
    return kvs.size() != old_size;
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
    const std::string eff = (fallback == "INTERFACE") ? "PUBLIC" : fallback;
    if (is_exe || yes) return is_exe ? "PRIVATE" : eff;
    return input_value("Link visibility for " + target_name, eff, {"PRIVATE", "PUBLIC"},
                       {}, false, std::nullopt, false,
                       {{"PRIVATE", "Used only in this target's implementation"},
                        {"PUBLIC", "Exposed in this target's public headers"}});
}

std::string default_link_target_name(const Json& config) {
    return detail::default_link_target_name(config);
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

bool matches_host_platform(const std::string& plat) {
    if (plat.empty()) return true;
    if (plat == "win") return host_os() == "Windows";
    if (plat == "macos") return host_os() == "macOS";
    if (plat == "linux") return host_os() == "Linux";
    if (plat == "unix") return host_os() != "Windows";
    return false;
}

bool should_skip_nonhost_copy(const ConditionedPath& cp, const fs::path& src) {
    if (matches_host_platform(cp.platform)) return false;
    std::error_code ec;
    const bool foreign_abs = detail::is_any_absolute_path(cp.path) && !fs::path(cp.path).is_absolute();
    return foreign_abs || !fs::exists(src, ec);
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

std::string render_vendor_graph_impl(const Json& config, const std::string& filter_name) {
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
    std::cout << '\n' << render_vendor_graph_impl(paged_config, "");
}

struct CopyTask {
    fs::path src;
    std::string dst_rel;
    bool expect_regular_file{};
};

void add_vendor_command(const fs::path& root, const std::string& name_arg, const Json& opts,
                        bool yes, bool dry_run) {
    auto config = project_config(root);
    const bool has_cli_spec = opts.contains("type");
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

    if (type != "PREFIX") {
        require(!opts.contains("package") && !opts.contains("mode") && !opts.contains("prefixDir"),
                type + " vendor cannot specify --package, --mode, or --prefix (PREFIX only)");
    }

    std::string prefix_dir, pkg_name, pkg_mode{"CONFIG"};
    std::string default_ctarget = (type == "CMAKE" ? name + "::" + name : "vendor::" + name);
    if (type == "PREFIX") {
        require(!opts.contains("include") && !opts.contains("lib") && !opts.contains("dll") && !opts.contains("sourceDir"),
                "PREFIX vendor cannot specify --include, --lib, --dll, or --source-dir (use --prefix and --package)");
        const auto pdir_raw = input_value("Installed SDK prefix directory (containing lib/cmake/<pkg>)",
            "third_party/" + name, {},
            [](const std::string& v) {
                const auto cp = parse_conditioned_path(v);
                require(cp.config.empty(), "PREFIX prefixDir cannot carry a build-config prefix: " + v);
            }, false,
            opts.contains("prefixDir") ? std::optional(opts.at("prefixDir").get<std::string>()) : std::nullopt, yes);
        auto pcp = parse_conditioned_path(pdir_raw);
        require(pcp.config.empty(), "PREFIX prefixDir cannot carry a build-config prefix: " + pdir_raw);
        prefix_dir = pcp.canonical();
        // Auto-detect package name from <prefix>/lib/cmake/*Config.cmake when available.
        std::string detected_pkg = name;
        std::replace(detected_pkg.begin(), detected_pkg.end(), '-', '_');
        if (matches_host_platform(pcp.platform)) {
            const fs::path probe = fs::path(pcp.path).is_absolute() ? fs::path(pcp.path) : root / pcp.path;
            std::error_code ec;
            bool found_pkg = false;
            for (const auto* libdir : {"lib/cmake", "lib64/cmake", "share/cmake"}) {
                const auto cdir = probe / libdir;
                if (!fs::is_directory(cdir, ec) || ec) continue;
                for (const auto& entry : fs::directory_iterator(cdir, ec)) {
                    if (!ec && entry.is_directory(ec) && !ec) {
                        detected_pkg = entry.path().filename().string();
                        found_pkg = true;
                        break;
                    }
                }
                if (found_pkg) break;
            }
        }
        pkg_name = input_value("CMake package name (for find_package)", detected_pkg, {},
            [](const std::string& v) {
                require(!v.empty() && std::regex_match(v, vendor_package_regex()),
                        "Invalid CMake package name: " + v);
            }, false,
            opts.contains("package") ? std::optional(opts.at("package").get<std::string>()) : std::nullopt, yes);
        pkg_mode = input_value("CMake find_package mode", "CONFIG", {"CONFIG", "MODULE"}, {}, false,
            opts.contains("mode") ? std::optional(opts.at("mode").get<std::string>()) : std::nullopt, yes || has_cli_spec);
        default_ctarget = pkg_name + "::core";
    }

    const auto ctarget = input_value("CMake target name", default_ctarget, {},
        [](const std::string& v) {
            require(is_valid_vendor_cmake_target(v), "Invalid CMake target name: " + v);
        }, false,
        opts.contains("cmakeTarget") ? std::optional(opts.at("cmakeTarget").get<std::string>()) : std::nullopt,
        yes || has_cli_spec);

    std::vector<std::string> includes, libs, runtimes, defines;
    std::string source_dir;

    auto read_paths_opt = [&](const char* key, const std::string& label, const std::string& fallback, bool required) {
        std::string raw;
        if (opts.contains(key)) {
            raw = opts.at(key).get<std::string>();
        } else if (!yes && !(has_cli_spec && !required)) {
            raw = prompt(label, fallback);
        } else {
            raw = fallback;
        }
        if (raw == "-") raw.clear();
        auto items = split_csv_quoted(raw, false);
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
            [](const std::string& v) {
                const auto cp = parse_conditioned_path(v);
                require(cp.config.empty(), "CMAKE sourceDir cannot carry a build-config prefix: " + v);
            }, false,
            opts.contains("sourceDir") ? std::optional(opts.at("sourceDir").get<std::string>()) : std::nullopt, yes);
        auto scp = parse_conditioned_path(sdir_raw);
        require(scp.config.empty(), "CMAKE sourceDir cannot carry a build-config prefix: " + sdir_raw);
        source_dir = scp.canonical();
        if (matches_host_platform(scp.platform)) {
            const fs::path abs_src = fs::path(scp.path).is_absolute() ? fs::path(scp.path) : root / scp.path;
            std::error_code ec;
            if (fs::is_directory(abs_src, ec) && !fs::is_regular_file(abs_src / "CMakeLists.txt", ec)) {
                record_warning("Source directory '" + scp.path + "' does not contain CMakeLists.txt.");
            }
        }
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
                                  has_cli_spec ? "" : ("third_party/" + name + "/include"), false);
        libs = read_paths_opt("lib", "Static library path(s) (.lib/.a; supports win:/macos:/linux:, debug:/release:)",
                              "", true);
    } else { // SHARED
        require(!opts.contains("sourceDir") && !opts.contains("prefixDir"),
                "SHARED vendor cannot specify --source-dir or --prefix");
        includes = read_paths_opt("include", "Include directory (optional, comma-separated)",
                                  has_cli_spec ? "" : ("third_party/" + name + "/include"), false);
        libs = read_paths_opt("lib", "Link/import library path(s) (.lib/.dylib/.so; supports win:/macos:/linux:, debug:/release:)",
                              "", false);
        runtimes = read_paths_opt("dll", "Runtime dynamic library path(s) (.dll/.dylib/.so; optional if same as --lib)",
                                  "", libs.empty());
    }

    if (opts.contains("defines")) {
        const auto raw = opts.at("defines").get<std::string>();
        if (raw != "-") defines = split_csv_quoted(raw);
    } else if (!yes && !has_cli_spec) {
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
        : (!yes && !has_cli_spec && any_external &&
           confirm("Copy external vendor files into third_party/" + name + "/", true,
                   "Vendoring copies the headers/libs into the repository so teammates and CI can build without external absolute paths."));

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
        const std::string base_rel = "third_party/" + name;
        (void)project_path(root, base_rel);
        fs::path copied_source_root;
        auto normalize_conditioned = [&](std::string& item) {
            auto cp = parse_conditioned_path(item);
            cp.path = normalize_stored_path(root, cp.path);
            item = cp.canonical();
        };

        if (!source_dir.empty()) {
            auto cp = parse_conditioned_path(source_dir);
            if (!path_is_inside_project(root, cp.path)) {
                const auto src = resolve_local_src(cp.path);
                if (should_skip_nonhost_copy(cp, src)) {
                    record_warning("Skipping --copy for non-host vendor sourceDir: " + source_dir);
                    normalize_conditioned(source_dir);
                } else {
                    copied_source_root = src;
                    copy_plan.push_back({copied_source_root, base_rel, false});
                    planned_dsts.insert(base_rel);
                    cp.path = base_rel;
                    source_dir = cp.canonical();
                }
            } else {
                normalize_conditioned(source_dir);
            }
        }
        if (!prefix_dir.empty()) {
            auto cp = parse_conditioned_path(prefix_dir);
            if (!path_is_inside_project(root, cp.path)) {
                const auto src = resolve_local_src(cp.path);
                if (should_skip_nonhost_copy(cp, src)) {
                    record_warning("Skipping --copy for non-host vendor prefixDir: " + prefix_dir);
                    normalize_conditioned(prefix_dir);
                } else {
                    copy_plan.push_back({src, base_rel, false});
                    planned_dsts.insert(base_rel);
                    cp.path = base_rel;
                    prefix_dir = cp.canonical();
                }
            } else {
                normalize_conditioned(prefix_dir);
            }
        }
        for (std::size_t i = 0; i < includes.size(); ++i) {
            auto cp = parse_conditioned_path(includes[i]);
            if (path_is_inside_project(root, cp.path)) {
                normalize_conditioned(includes[i]);
                continue;
            }
            const fs::path src = resolve_local_src(cp.path);
            if (should_skip_nonhost_copy(cp, src)) {
                record_warning("Skipping --copy for non-host vendor include: " + includes[i]);
                normalize_conditioned(includes[i]);
                continue;
            }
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
            if (path_is_inside_project(root, cp.path)) {
                normalize_conditioned(item);
                continue;
            }
            const fs::path raw_src = resolve_local_src(cp.path);
            if (should_skip_nonhost_copy(cp, raw_src)) {
                record_warning("Skipping --copy for non-host vendor library: " + item);
                normalize_conditioned(item);
                continue;
            }
            const auto [src, leaf] = extract_safe_leaf(raw_src, item);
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
            if (path_is_inside_project(root, cp.path)) {
                normalize_conditioned(item);
                continue;
            }
            const fs::path raw_src = resolve_local_src(cp.path);
            if (should_skip_nonhost_copy(cp, raw_src)) {
                record_warning("Skipping --copy for non-host vendor runtime: " + item);
                normalize_conditioned(item);
                continue;
            }
            const auto [src, leaf] = extract_safe_leaf(raw_src, item);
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
        auto normalize_conditioned = [&](std::string& item) {
            auto cp = parse_conditioned_path(item);
            cp.path = normalize_stored_path(root, cp.path);
            item = cp.canonical();
        };
        if (!source_dir.empty()) normalize_conditioned(source_dir);
        if (!prefix_dir.empty()) normalize_conditioned(prefix_dir);
        for (auto& item : includes) normalize_conditioned(item);
        for (auto& item : libs) normalize_conditioned(item);
        for (auto& item : runtimes) normalize_conditioned(item);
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
    if (!copy_plan.empty()) vendor["copied"] = true;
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
                const auto scope = pick_scope_for_target(config, tname, explicit_scope, yes || has_cli_spec);
                link_vendor_to_target(config, vendor, tname, scope);
            }
        }
        if (has_kit_opt) {
            for (const auto& kname : split(opts.at("kit").get<std::string>(), ',')) {
                const auto* k = find_kit(config, kname);
                require(k != nullptr, "Unknown kit: " + kname, ErrorCode::NotFound);
                const auto def_scope = k->at("visibility") == "public" ? "PUBLIC" : "PRIVATE";
                const auto scope = pick_scope_for_target(config, k->at("target").get<std::string>(),
                                                         explicit_scope, yes || has_cli_spec, def_scope);
                link_vendor_to_kit(config, vendor, kname, scope, explicit_scope.has_value() || !(yes || has_cli_spec));
            }
        }
    } else if (yes || has_cli_spec) {
        const auto tname = default_link_target_name(config);
        const auto scope = pick_scope_for_target(config, tname, explicit_scope, true);
        link_vendor_to_target(config, vendor, tname, scope);
    } else {
        std::map<std::string, std::string> details;
        auto choices = build_link_target_choices(config, details);
        choices.insert(choices.begin(), "-");
        details["-"] = "Register vendor without linking any target yet";
        const auto default_choice = "target:" + default_link_target_name(config);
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

    if (!copy_plan.empty()) {
        const auto vendor_base = project_path(root, "third_party/" + name);
        std::error_code exist_ec;
        const bool base_existed = fs::exists(vendor_base, exist_ec);
        if (base_existed) {
            std::error_code dir_ec;
            const bool is_empty_dir = fs::is_directory(vendor_base, dir_ec) && fs::is_empty(vendor_base, dir_ec);
            require(is_empty_dir,
                    "Destination directory third_party/" + name + " already exists and is not empty",
                    ErrorCode::Conflict);
        }
        try {
            std::optional<detail::ScopedHistoryBatch> batch;
            if (!dry_run) batch.emplace(root, "vendor add", "");
            for (const auto& task : copy_plan) {
                copy_into_project(root, task.src, task.dst_rel, task.expect_regular_file, dry_run);
            }
            save_project(root, config, local_config(root), false, dry_run);
            if (batch) {
                std::vector<detail::HistoryFileDelta> extra;
                std::vector<std::string> skipped;
                detail::collect_tree_file_snapshots(root, "third_party/" + name, false, extra, skipped);
                batch->add_deltas(extra);
                batch->add_skipped_external(skipped);
                batch->commit();
            }
        } catch (...) {
            if (!dry_run && !base_existed) {
                std::error_code ec;
                fs::remove_all(vendor_base, ec);
            }
            throw;
        }
        return;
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

    if (name_arg.empty() && !yes) std::cout << render_vendor_graph_impl(config, "");
    const auto vname = resolve_existing_vendor(config, name_arg, yes, "Select vendor to edit");
    const int idx = find_vendor_index(config, vname);
    require(idx >= 0, "Vendor not found: " + vname, ErrorCode::NotFound);

    if (has_direct_edits) {
        auto& v = config["vendors"][idx];
        const auto vtype = v.at("type").get<std::string>();
        if (vtype != "PREFIX") {
            require(!opts.contains("package") && !opts.contains("mode") && !opts.contains("prefixDir"),
                    vtype + " vendor cannot set --package, --mode, or --prefix");
        } else {
            require(!opts.contains("include") && !opts.contains("lib") && !opts.contains("dll") && !opts.contains("sourceDir"),
                    "PREFIX vendor cannot set --include, --lib, --dll, or --source-dir");
        }
        if (vtype != "CMAKE" && opts.contains("sourceDir"))
            throw CmintError(ErrorCode::ValidationError, vtype + " vendor cannot set --source-dir");
        if (vtype == "INTERFACE" && (opts.contains("lib") || opts.contains("dll")))
            throw CmintError(ErrorCode::ValidationError, "INTERFACE vendor cannot set --lib or --dll");
        if (vtype == "STATIC" && opts.contains("dll"))
            throw CmintError(ErrorCode::ValidationError, "STATIC vendor cannot set --dll");
        if (vtype == "CMAKE" && (opts.contains("lib") || opts.contains("dll")))
            throw CmintError(ErrorCode::ValidationError, "CMAKE vendor cannot set --lib or --dll");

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
            for (const auto& item : split_csv_quoted(raw, false)) {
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
            require(cp.config.empty(), "CMAKE sourceDir cannot carry a build-config prefix");
            cp.path = normalize_stored_path(root, cp.path);
            v["sourceDir"] = cp.canonical();
        }
        if (opts.contains("prefixDir")) {
            auto cp = parse_conditioned_path(opts.at("prefixDir").get<std::string>());
            require(cp.config.empty(), "PREFIX prefixDir cannot carry a build-config prefix");
            cp.path = normalize_stored_path(root, cp.path);
            v["prefixDir"] = cp.canonical();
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
                const auto& cur_v = config.at("vendors").at(idx);
                const auto ctarget = cur_v.at("cmakeTarget").get<std::string>();
                const auto* t = find_target(config, tname);
                const auto fallback = (t && target_links_vendor(*t, ctarget))
                    ? target_vendor_scope(*t, ctarget) : std::string("PRIVATE");
                const auto scope = pick_scope_for_target(config, tname, explicit_scope, yes || has_direct_edits, fallback);
                link_vendor_to_target(config, cur_v, tname, scope);
            }
        }
        if (opts.contains("addKit")) {
            for (const auto& kname : split(opts.at("addKit").get<std::string>(), ',')) {
                const auto* k = find_kit(config, kname);
                require(k != nullptr, "Unknown kit: " + kname, ErrorCode::NotFound);
                const auto& cur_v = config.at("vendors").at(idx);
                const auto ctarget = cur_v.at("cmakeTarget").get<std::string>();
                const auto owner = k->at("target").get<std::string>();
                const auto* t = find_target(config, owner);
                const std::string kit_def = k->at("visibility") == "public" ? "PUBLIC" : "PRIVATE";
                const auto fallback = (t && target_links_vendor(*t, ctarget))
                    ? target_vendor_scope(*t, ctarget) : kit_def;
                const auto scope = pick_scope_for_target(config, owner, explicit_scope, yes || has_direct_edits, fallback);
                link_vendor_to_kit(config, cur_v, kname, scope, explicit_scope.has_value());
            }
        }
        if (opts.contains("removeTarget")) {
            for (const auto& tname : split(opts.at("removeTarget").get<std::string>(), ',')) {
                if (!unlink_vendor_from_target(config, config.at("vendors").at(idx), tname))
                    record_warning("Target '" + tname + "' does not link vendor '" + vname + "'.");
            }
        }
        if (opts.contains("removeKit")) {
            for (const auto& kname : split(opts.at("removeKit").get<std::string>(), ',')) {
                if (!unlink_vendor_from_kit(config, vname, kname))
                    record_warning("Kit '" + kname + "' does not depend on vendor '" + vname + "'.");
            }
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
        std::cout << '\n' << render_vendor_graph_impl(config, vname);
        const int cur_idx = find_vendor_index(config, vname);
        if (cur_idx < 0) break;
        const auto& v = config.at("vendors").at(cur_idx);
        const auto ctarget = v.at("cmakeTarget").get<std::string>();
        std::vector<std::string> linked_targets, configurable_targets, linked_kits;
        for (const auto& t : config.at("targets")) {
            if (!target_links_vendor(t, ctarget)) continue;
            const auto tn = t.at("name").get<std::string>();
            linked_targets.push_back(tn);
            if (t.at("kind") != "INTERFACE") configurable_targets.push_back(tn);
        }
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
        if (!configurable_targets.empty()) {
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

        const auto snapshot = config;
        try {
            if (action == "remove-vendor") {
                if (!confirm("Remove vendor '" + vname + "' and unlink all targets/kits", false,
                             "Removes the vendor definition from .cmint/project.json and strips its link references from all targets/kits.",
                             true)) continue;
                const bool copied_flag = v.value("copied", false);
                const auto safe_dir = project_path(root, "third_party/" + vname);
                bool offer_delete = copied_flag && fs::is_directory(safe_dir) &&
                                    !vendor_dir_referenced_by_other_vendors(config, root, vname, "third_party/" + vname);
                const bool delete_files = !dry_run && offer_delete &&
                    confirm("Also delete copied files in third_party/" + vname + "/", false,
                            "Permanently removes the directory third_party/" + vname + "/ from disk. Cannot be undone unless tracked in Git.",
                            true);
                remove_vendor_completely(config, vname);
                validate_config(config);
                if (delete_files) {
                    detail::ScopedHistoryBatch batch(root, "vendor remove", "");
                    std::vector<detail::HistoryFileDelta> extra;
                    std::vector<std::string> skipped;
                    detail::collect_tree_file_snapshots(root, "third_party/" + vname, true, extra, skipped);
                    batch.add_deltas(extra);
                    batch.add_skipped_external(skipped);
                    save_project(root, config, local_config(root), false, dry_run);
                    record_changed_file("third_party/" + vname + "/");
                    fs::remove_all(safe_dir);
                    std::cout << "remove third_party/" << vname << "/\n";
                    batch.commit();
                } else {
                    save_project(root, config, local_config(root), false, dry_run);
                }
                return;
            }
            if (action == "add-link") {
                std::map<std::string, std::string> ldetails;
                const auto lchoices = build_link_target_choices(config, ldetails);
                const auto picked = pick(lchoices, "Select target or kit to link", "", "", true, {}, ldetails);
                for (const auto& tok : split(picked, ',')) {
                    if (tok.starts_with("target:")) {
                        const auto tname = tok.substr(7);
                        const auto* t = find_target(config, tname);
                        const auto fallback = (t && target_links_vendor(*t, ctarget))
                            ? target_vendor_scope(*t, ctarget) : std::string("PRIVATE");
                        const auto scope = pick_scope_for_target(config, tname, std::nullopt, false, fallback);
                        link_vendor_to_target(config, config.at("vendors").at(cur_idx), tname, scope);
                    } else if (tok.starts_with("kit:")) {
                        const auto kname = tok.substr(4);
                        const auto* k = find_kit(config, kname);
                        require(k != nullptr, "Unknown kit: " + kname, ErrorCode::NotFound);
                        const auto owner = k->at("target").get<std::string>();
                        const auto* t = find_target(config, owner);
                        const auto kit_def = k->at("visibility") == "public" ? "PUBLIC" : "PRIVATE";
                        const auto fallback = (t && target_links_vendor(*t, ctarget))
                            ? target_vendor_scope(*t, ctarget) : kit_def;
                        const auto scope = pick_scope_for_target(config, owner, std::nullopt, false, fallback);
                        link_vendor_to_kit(config, config.at("vendors").at(cur_idx), kname, scope, true);
                    }
                }
            } else if (action == "remove-link") {
                std::vector<std::string> rchoices;
                for (const auto& tname : linked_targets) rchoices.push_back("target:" + tname);
                for (const auto& kname : linked_kits) rchoices.push_back("kit:" + kname);
                const auto picked = pick(rchoices, "Select target or kit to unlink", "", "", true);
                for (const auto& tok : split(picked, ',')) {
                    if (tok.starts_with("target:"))
                        unlink_vendor_from_target(config, config.at("vendors").at(cur_idx), tok.substr(7));
                    else if (tok.starts_with("kit:"))
                        unlink_vendor_from_kit(config, vname, tok.substr(4));
                }
            } else if (action == "edit-visibility") {
                const auto tname = pick(configurable_targets, "Select target to change visibility");
                const auto* t = find_target(config, tname);
                const auto cur_scope = target_vendor_scope(*t, ctarget);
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
                        for (const auto& item : split_csv_quoted(raw, false)) {
                            auto cp = parse_conditioned_path(item);
                            cp.path = normalize_stored_path(root, cp.path);
                            arr.push_back(cp.canonical());
                        }
                        return arr;
                    };
                    if (vtype == "CMAKE") {
                        const auto next_src = prompt("Source directory", vm.value("sourceDir", ""));
                        auto cp = parse_conditioned_path(next_src);
                        require(cp.config.empty(), "CMAKE sourceDir cannot carry a build-config prefix");
                        cp.path = normalize_stored_path(root, cp.path);
                        vm["sourceDir"] = cp.canonical();
                    } else if (vtype == "PREFIX") {
                        const auto next_pdir = prompt("Installed SDK prefix directory", vm.value("prefixDir", ""));
                        auto cp = parse_conditioned_path(next_pdir);
                        require(cp.config.empty(), "PREFIX prefixDir cannot carry a build-config prefix");
                        cp.path = normalize_stored_path(root, cp.path);
                        vm["prefixDir"] = cp.canonical();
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
        } catch (const InputCancelled&) {
            config = snapshot;
            std::cout << "  Back to menu.\n";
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
    if (name_arg.empty() && !yes) std::cout << render_vendor_graph_impl(config, "");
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

    const bool explicit_delete_req = opts.contains("deleteFiles");
    const bool explicit_delete_val = opts.value("deleteFiles", false);
    std::vector<std::string> copied_dirs;
    for (const auto& vname : vnames) {
        const int vidx = find_vendor_index(config, vname);
        if (vidx < 0) continue;
        const auto& v = config.at("vendors").at(vidx);
        const auto safe_dir = project_path(root, "third_party/" + vname);
        if (!fs::is_directory(safe_dir)) continue;
        if (!v.value("copied", false)) {
            if (explicit_delete_req && explicit_delete_val) {
                record_warning("Vendor '" + vname + "' files were not copied by cmint; skipping deletion of third_party/" + vname + "/.");
            }
            continue;
        }
        if (vendor_dir_referenced_by_other_vendors(config, root, vname, "third_party/" + vname)) {
            record_warning("Skipping removal of third_party/" + vname + "/ because another vendor references files inside it.");
            continue;
        }
        copied_dirs.push_back(vname);
    }

    const bool delete_files = explicit_delete_req
        ? explicit_delete_val
        : (!yes && !dry_run && !copied_dirs.empty() &&
           confirm(copied_dirs.size() == 1
                       ? "Also delete local directory third_party/" + copied_dirs.front() + "/"
                       : "Also delete local directories under third_party/ for these vendors",
                   false));

    for (const auto& vname : vnames) remove_vendor_completely(config, vname);
    validate_config(config);
    if (delete_files && !dry_run && !copied_dirs.empty()) {
        detail::ScopedHistoryBatch batch(root, "vendor remove", "");
        std::vector<detail::HistoryFileDelta> extra;
        std::vector<std::string> skipped;
        for (const auto& vname : copied_dirs) {
            detail::collect_tree_file_snapshots(root, "third_party/" + vname, true, extra, skipped);
        }
        batch.add_deltas(extra);
        batch.add_skipped_external(skipped);
        save_project(root, config, local_config(root), false, dry_run);
        for (const auto& vname : copied_dirs) {
            const fs::path copied_dir = project_path(root, "third_party/" + vname);
            record_changed_file("third_party/" + vname + "/");
            fs::remove_all(copied_dir);
            std::cout << "remove third_party/" << vname << "/\n";
        }
        batch.commit();
    } else {
        save_project(root, config, local_config(root), false, dry_run);
        if (delete_files) {
            for (const auto& vname : copied_dirs) {
                record_changed_file("third_party/" + vname + "/");
                std::cout << "[dry-run] remove third_party/" << vname << "/\n";
            }
        }
    }
}
} // namespace

std::string render_vendor_graph(const Json& config, const std::string& filter_name) {
    return render_vendor_graph_impl(config, filter_name);
}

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
